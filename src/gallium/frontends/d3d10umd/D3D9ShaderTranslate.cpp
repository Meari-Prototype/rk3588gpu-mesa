/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026 Ake Rehnman
 */
/*
 * 源自 ref/virtio-win-mesa（mesa 26.1.0 分叉）同名文件；中文注释是本项目的。
 * D3D9 着色器字节码到 TGSI 的翻译入口。
 * $FF 注释识别与失败诊断在纯逻辑头 D3D9ShaderScan.h（单测
 * 直接传入字节码样本）；翻译出口（nine 出 TGSI 交 pipe 的 create_*_state，到
 * panfrost 的 tgsi_to_nir）失败时日志写出着色器版本与首个不支持的操作码，
 * NIR 一侧拒收时带上 tgsi_to_nir 的原因。
 * 识别出运行时代转的固定功能（$FF）着色器时写一行关键日志
 * （哈希、版本、前 16 个令牌，同一着色器只写一次），见本文件
 * D3D9LogRuntimeFixedFunctionShader。
 * 顶点着色器的翻译结果按翻译键（雾、POSITIONT、裁剪面）留
 * 多份（D3D9Private.h 的 D3D9TranslatedVsVariant），同一个着色器在两种顶点
 * 声明之间交替绘制时不再每次重翻、重删重编 CSO。键与槽的选择在纯判定头
 * D3D9StateConvert.h，单测 D3D9StateConvert_test.cpp。
 * 每新建一个着色器对象写一行关键行（D3D9LogNewShaderObject，
 * 开关同 RK_UMD_D3D9_TIMING），上板按 reason 分类计数。POSITIONT 辅助顶点
 * 着色器的缓存键与槽也在 D3D9StateConvert.h。
 * 文档：D9-SHD-XLAT
 */

#include "D3D9ShaderTranslate.h"

#include "D3D9NineShader.h"
#include "D3D9ShaderScan.h"
#include "D3D9StateConvert.h"
#include "D3D9Timing.h"

#include "util/u_memory.h"

#include <stdio.h>

/* 翻译出口在 pipe 层（panfrost 的 tgsi_to_nir）拒收 TGSI 时，原因从这里取。
 * 与 Shader.cpp 同一做法：不引 nir/tgsi_to_nir.h，直接声明这个 C 接口
 * （随 rk3588gpu-win 分支的 tgsi_to_nir.c 编进 DLL）。 */
extern "C" const char *tgsi_to_nir_last_error(void);

/* D3D9ShaderScan.h 写死的令牌值与 SDK 头对齐（做法同
 * D3D9Open.h；操作码表全表的对齐由单测抽查表内取值与版本段）。 */
static_assert(d3d10umd_d9shader::OPCODE_MASK == D3DSI_OPCODE_MASK,
              "OPCODE_MASK != D3DSI_OPCODE_MASK");
static_assert(d3d10umd_d9shader::INSTLENGTH_MASK == D3DSI_INSTLENGTH_MASK &&
              d3d10umd_d9shader::INSTLENGTH_SHIFT == D3DSI_INSTLENGTH_SHIFT,
              "INSTLENGTH != D3DSI_INSTLENGTH_*");
static_assert(d3d10umd_d9shader::COMMENT_SIZE_MASK == D3DSI_COMMENTSIZE_MASK &&
              d3d10umd_d9shader::COMMENT_SIZE_SHIFT == D3DSI_COMMENTSIZE_SHIFT,
              "COMMENT_SIZE != D3DSI_COMMENTSIZE_*");
static_assert(d3d10umd_d9shader::TOKEN_PHASE == D3DSIO_PHASE &&
              d3d10umd_d9shader::TOKEN_COMMENT == D3DSIO_COMMENT &&
              d3d10umd_d9shader::TOKEN_END == D3DSIO_END,
              "token values != D3DSIO_*");
static_assert(d3d10umd_d9shader::FOURCC_TEXT == D3D9FourCC('T', 'E', 'X', 'T') &&
              d3d10umd_d9shader::FOURCC_RUNTIME_FF ==
              D3D9FourCC('$', 'F', 'F', '\0'),
              "fourcc values mismatch");
namespace d3d10umd_d9shader_align {
using namespace d3d10umd_d9shader;
/* 行号按表序（SINCOS 与 TEXCOORD、TEX、EXPP 一码多行，行号不等于操作码）。 */
static_assert(ShaderOpcodeTable[0].opcode == D3DSIO_NOP, "row 0 != NOP");
static_assert(ShaderOpcodeTable[31].opcode == D3DSIO_DCL, "row 31 != DCL");
static_assert(ShaderOpcodeTable[48].opcode == D3DSIO_DEFB, "row 48 != DEFB");
static_assert(ShaderOpcodeTable[49].opcode == D3DSIO_DEFI, "row 49 != DEFI");
static_assert(ShaderOpcodeTable[50].opcode == D3DSIO_TEXCOORD,
              "row 50 != TEXCOORD");
static_assert(ShaderOpcodeTable[53].opcode == D3DSIO_TEX, "row 53 != TEX");
static_assert(ShaderOpcodeTable[70].opcode == D3DSIO_DEF, "row 70 != DEF");
static_assert(ShaderOpcodeTable[77].opcode == D3DSIO_CMP, "row 77 != CMP");
static_assert(ShaderOpcodeTable[79].opcode == D3DSIO_DP2ADD,
              "row 79 != DP2ADD");
static_assert(ShaderOpcodeTable[84].opcode == D3DSIO_TEXLDL,
              "row 84 != TEXLDL");
static_assert(ShaderOpcodeTable[85].opcode == D3DSIO_BREAKP,
              "row 85 != BREAKP");
static_assert(ShaderOpcodeCount == 86, "opcode table row count changed");
}

/* $FF 识别在 D3D9ShaderScan.h（单测直接传入字节码样本），
 * 这里只做对象字段到字节流的拆包。size 不是 4 的倍数时行为与移植前一致。 */
bool
D3D9ShaderHasRuntimeFixedFunctionComment(const D3D9Object *shader)
{
   if (!shader || shader->kind != D3D9_OBJECT_SHADER ||
       shader->size < 4 * sizeof(UINT) || (shader->size % sizeof(UINT)))
      return false;

   return d3d10umd_d9shader::IsRuntimeFixedFunctionComment(
      (const uint32_t *)shader->data, shader->size / sizeof(UINT));
}

/* 翻译失败的诊断日志。写对象（着色器句柄）、字段（阶段、
 * 版本、首个不支持的操作码）、取值与返回码；NIR 一侧拒收（翻译出口的
 * create_*_state 回空）时带 tgsi_to_nir 的原因。限频与 D3D10/11 前端的
 * ShaderCreateFailed 同口径：前 8 次都写、之后每 64 次写一次（同一着色器
 * 在绘制路径会按状态键反复重翻，逐次写会重复行占满）。 */
static void
D3D9LogShaderTranslateFailure(bool is_vs, const D3D9Object *shader,
                              HRESULT hr)
{
   static unsigned fail_cnt = 0;
   const unsigned n = ++fail_cnt;
   if (!(n <= 8 || (n % 64) == 0))
      return;

   char version_text[16] = "?";
   char unsupported_text[64] = "none";
   const UINT *tokens = shader ? (const UINT *)shader->data : NULL;
   const size_t token_count =
      shader ? shader->size / sizeof(UINT) : 0;

   d3d10umd_d9shader::ShaderVersion version = {};
   if (tokens && shader->kind == D3D9_OBJECT_SHADER &&
       shader->size >= sizeof(UINT) &&
       d3d10umd_d9shader::ParseShaderVersion(tokens, token_count, &version)) {
      snprintf(version_text, sizeof(version_text), "%u.%u",
               (unsigned)version.major, (unsigned)version.minor);

      uint32_t bad_opcode = 0;
      size_t bad_index = 0;
      if (d3d10umd_d9shader::FindFirstUnsupportedOpcode(tokens, token_count,
                                                        &version, &bad_opcode,
                                                        &bad_index)) {
         const char *name = d3d10umd_d9shader::OpcodeName(bad_opcode);
         snprintf(unsupported_text, sizeof(unsupported_text),
                  "opcode %lu%s at token %lu",
                  (unsigned long)bad_opcode,
                  name ? name : "",
                  (unsigned long)bad_index);
      }
   }

   const char *nir_reason =
      (hr == D3DERR_DRIVERINTERNALERROR) ? tgsi_to_nir_last_error() : NULL;

   D3D9Warnf("D3D9 shader translation failed #%u: stage=%s shader=%p "
             "version=%s hr=0x%08lx first_unsupported=%s tgsi2nir=%s\n",
             n, is_vs ? "VS" : "PS", shader, version_text, (unsigned long)hr,
             unsupported_text, nir_reason ? nir_reason : "n/a");
}

/* 每新建一个着色器对象写一行关键行。开关与绘制计时同一个
 * 变量（RK_UMD_D3D9_TIMING）：前 64 次都写、之后每 256 次写一次。行里带
 * 阶段、对象、触发原因与新旧两个键（键变化时），上板按 reason 分类计数即可
 * 看出稳态下新建的是哪条路径。 */
void
D3D9LogNewShaderObject(const char *stage, const void *object,
                       const char *reason, const char *key,
                       const char *old_key)
{
   if (!d3d10umd_d9timing::Enabled())
      return;

   static unsigned new_cnt = 0;
   const unsigned n = ++new_cnt;
   if (!(n <= 64 || (n % 256) == 0))
      return;

   DebugPrintf("d3d9 shader new #%u: stage=%s object=%p reason=%s key=%s "
               "old_key=%s\n",
               n, stage ? stage : "?", object, reason ? reason : "?",
               key ? key : "none", old_key ? old_key : "none");
}

/* 识别出运行时代转的固定功能着色器时写一行关键日志。行内带字面 $FF
 * （探针按它扫用户态日志）、字节码哈希、版本与前 16 个令牌，单测按这一行
 * 回填 D3D9ShaderScan_test。同一着色器对象只写一次（重翻译不重写），
 * 写在识别处而不是绘制处：创建时即可记录，不依赖后续状态键命中。 */
static void
D3D9LogRuntimeFixedFunctionShader(D3D9Object *shader)
{
   if (!shader || shader->kind != D3D9_OBJECT_SHADER ||
       shader->size < 4 * sizeof(UINT) || (shader->size % sizeof(UINT)) ||
       shader->logged_runtime_ff)
      return;
   shader->logged_runtime_ff = true;

   const uint32_t *tokens = (const uint32_t *)shader->data;
   const size_t token_count = shader->size / sizeof(UINT);

   char version_text[16] = "?";
   d3d10umd_d9shader::ShaderVersion version = {};
   if (d3d10umd_d9shader::ParseShaderVersion(tokens, token_count, &version)) {
      snprintf(version_text, sizeof(version_text), "%u.%u %s",
               (unsigned)version.major, (unsigned)version.minor,
               version.kind == d3d10umd_d9shader::SHADER_VERTEX ? "vs" : "ps");
   }

   /* 前 16 个令牌的十六进制（不足 16 个照实写），每个形如 0xfffe0200。 */
   char first16_text[16 * 11 + 8] = "none";
   {
      const size_t shown = token_count < 16 ? token_count : 16;
      char *p = first16_text;
      char *end = first16_text + sizeof(first16_text);
      for (size_t i = 0; i < shown; ++i)
         p += snprintf(p, (size_t)(end - p), "%s0x%08x", i ? " " : "",
                       (unsigned)tokens[i]);
      if (p >= end)
         p = end - 1;
      *p = '\0';
   }

   DebugPrintf("d3d9ddi: runtime fixed-function shader ($FF): shader=%p "
               "hash=0x%08x version=%s tokens=%zu first16=%s\n",
               shader,
               d3d10umd_d9shader::HashShaderTokens(tokens, token_count),
               version_text, token_count, first16_text);
}

/* 变体缓存——D3D9Object 上的 translated_vs_* 字段装的是当前在
 * 用的那一份，下面两个函数把它与 D3D9TranslatedVsVariant 互相搬运。字段一一
 * 对应，加字段时两处一起改。 */
static void
D3D9VsVariantCapture(const D3D9Object *shader,
                     D3D9TranslatedVsVariant *variant)
{
   variant->key = shader->translated_vs_key;
   variant->cso = shader->translated_vs_cso;
   variant->const_used_size = shader->translated_vs_const_used_size;
   variant->const_ranges = shader->translated_vs_const_ranges;
   variant->lconstf_ranges = shader->translated_vs_lconstf_ranges;
   variant->lconstf_data = shader->translated_vs_lconstf_data;
   variant->outputs_point_size = shader->translated_vs_outputs_point_size;
   memcpy(variant->input_map, shader->translated_vs_input_map,
          sizeof(variant->input_map));
   variant->num_inputs = shader->translated_vs_num_inputs;
   variant->sampler_mask = shader->translated_vs_sampler_mask;
   memcpy(variant->sampler_targets, shader->translated_vs_sampler_targets,
          sizeof(variant->sampler_targets));
   memcpy(&variant->varying_map, &shader->translated_vs_varying_map,
          sizeof(variant->varying_map));
}

static void
D3D9VsVariantApply(D3D9Object *shader, const D3D9TranslatedVsVariant *variant)
{
   shader->translated_vs_key = variant->key;
   shader->translated_vs_cso = variant->cso;
   shader->translated_vs_const_used_size = variant->const_used_size;
   shader->translated_vs_const_ranges = variant->const_ranges;
   shader->translated_vs_lconstf_ranges = variant->lconstf_ranges;
   shader->translated_vs_lconstf_data = variant->lconstf_data;
   shader->translated_vs_outputs_point_size = variant->outputs_point_size;
   memcpy(shader->translated_vs_input_map, variant->input_map,
          sizeof(variant->input_map));
   shader->translated_vs_num_inputs = variant->num_inputs;
   shader->translated_vs_sampler_mask = variant->sampler_mask;
   memcpy(shader->translated_vs_sampler_targets, variant->sampler_targets,
          sizeof(variant->sampler_targets));
   memcpy(&shader->translated_vs_varying_map, &variant->varying_map,
          sizeof(variant->varying_map));
}

/* 释放一份缓存变体。上下文可能还绑着上一帧换下来的这一份（变体互换后它曾
 * 是当前的那份），先解绑再删。 */
static void
D3D9VsVariantFree(D3D9Device *device, D3D9Object *shader,
                  D3D9TranslatedVsVariant *variant)
{
   if (!variant)
      return;

   if (variant->cso) {
      if (device->vertex_shader_func == (HANDLE)shader)
         device->pipe->bind_vs_state(device->pipe, NULL);
      device->pipe->delete_vs_state(device->pipe, variant->cso);
   }
   free(variant->const_ranges);
   free(variant->lconstf_ranges);
   free(variant->lconstf_data);
   free(variant);
}

/* 把一份翻译结果放进槽（槽里旧的先释放）。装不进内存时返回 false，槽留空：
 * 调用方按没有缓存处理，只是少一次复用。 */
static bool
D3D9VsVariantStore(D3D9Device *device, D3D9Object *shader, unsigned slot,
                   const D3D9TranslatedVsVariant *variant)
{
   D3D9VsVariantFree(device, shader, shader->vs_variants[slot]);
   shader->vs_variants[slot] = NULL;
   shader->vs_variant_keys[slot] = d3d10umd_d9state::VS_KEY_EMPTY;

   D3D9TranslatedVsVariant *stored = (D3D9TranslatedVsVariant *)
      calloc(1, sizeof(*stored));
   if (!stored)
      return false;

   *stored = *variant;
   shader->vs_variants[slot] = stored;
   shader->vs_variant_keys[slot] = variant->key;
   return true;
}

/* 像素着色器变体缓存——D3D9Object 上的 translated_ps_* 字段
 * 装当前在用的那一份，下面两个函数把它与 D3D9TranslatedPsVariant 互相搬运。
 * 字段一一对应，加字段时两处一起改。 */
static void
D3D9PsVariantCapture(const D3D9Object *shader,
                     D3D9TranslatedPsVariant *variant)
{
   variant->key = d3d10umd_d9state::PixelShaderTranslateKeyBuild(
      shader->translated_ps_key, shader->translated_ps_alpha_key,
      shader->translated_ps_sampler_type_overrides,
      shader->translated_ps_sampler_type_override_mask,
      shader->translated_ps_fetch4, shader->translated_ps_fetch4_ati1,
      shader->translated_ps_fetch4_projected_fallback);
   variant->cso = shader->translated_ps_cso;
   variant->const_used_size = shader->translated_ps_const_used_size;
   variant->const_ranges = shader->translated_ps_const_ranges;
   variant->lconstf_ranges = shader->translated_ps_lconstf_ranges;
   variant->lconstf_data = shader->translated_ps_lconstf_data;
   variant->uses_face = shader->translated_ps_uses_face;
   memcpy(variant->input_map, shader->translated_ps_input_map,
          sizeof(variant->input_map));
   variant->num_inputs = shader->translated_ps_num_inputs;
   variant->input_texcoord_mask = shader->translated_ps_input_texcoord_mask;
   variant->input_color_mask = shader->translated_ps_input_color_mask;
   variant->sampler_mask = shader->translated_ps_sampler_mask;
   memcpy(variant->sampler_targets, shader->translated_ps_sampler_targets,
          sizeof(variant->sampler_targets));
   memcpy(&variant->varying_map, &shader->translated_ps_varying_map,
          sizeof(variant->varying_map));
}

static void
D3D9PsVariantApply(D3D9Object *shader,
                   const D3D9TranslatedPsVariant *variant)
{
   shader->translated_ps_key = variant->key.main;
   shader->translated_ps_alpha_key = variant->key.alpha;
   shader->translated_ps_sampler_type_overrides =
      variant->key.sampler_type_overrides;
   shader->translated_ps_sampler_type_override_mask =
      variant->key.sampler_type_override_mask;
   shader->translated_ps_fetch4 = variant->key.fetch4;
   shader->translated_ps_fetch4_ati1 = variant->key.fetch4_ati1;
   shader->translated_ps_fetch4_projected_fallback =
      variant->key.fetch4_projected_fallback;
   shader->translated_ps_cso = variant->cso;
   shader->translated_ps_const_used_size = variant->const_used_size;
   shader->translated_ps_const_ranges = variant->const_ranges;
   shader->translated_ps_lconstf_ranges = variant->lconstf_ranges;
   shader->translated_ps_lconstf_data = variant->lconstf_data;
   shader->translated_ps_uses_face = variant->uses_face;
   memcpy(shader->translated_ps_input_map, variant->input_map,
          sizeof(variant->input_map));
   shader->translated_ps_num_inputs = variant->num_inputs;
   shader->translated_ps_input_texcoord_mask = variant->input_texcoord_mask;
   shader->translated_ps_input_color_mask = variant->input_color_mask;
   shader->translated_ps_sampler_mask = variant->sampler_mask;
   memcpy(shader->translated_ps_sampler_targets, variant->sampler_targets,
          sizeof(variant->sampler_targets));
   memcpy(&shader->translated_ps_varying_map, &variant->varying_map,
          sizeof(variant->varying_map));
}

/* 释放一份缓存变体。上下文可能还绑着它（互换后它曾是当前的那份），先解绑
 * 再删。 */
static void
D3D9PsVariantFree(D3D9Device *device, D3D9Object *shader,
                  D3D9TranslatedPsVariant *variant)
{
   if (!variant)
      return;

   if (variant->cso) {
      if (device->pixel_shader == (HANDLE)shader)
         device->pipe->bind_fs_state(device->pipe, NULL);
      device->pipe->delete_fs_state(device->pipe, variant->cso);
   }
   free(variant->const_ranges);
   free(variant->lconstf_ranges);
   free(variant->lconstf_data);
   free(variant);
}

/* 把一份翻译结果放进槽（槽里旧的先释放）。装不进内存时返回 false，槽留空。 */
static bool
D3D9PsVariantStore(D3D9Device *device, D3D9Object *shader, unsigned slot,
                   const D3D9TranslatedPsVariant *variant)
{
   D3D9PsVariantFree(device, shader, shader->ps_variants[slot]);
   shader->ps_variants[slot] = NULL;
   d3d10umd_d9state::PixelShaderTranslateKeyInit(&shader->ps_variant_keys[slot]);

   D3D9TranslatedPsVariant *stored = (D3D9TranslatedPsVariant *)
      calloc(1, sizeof(*stored));
   if (!stored)
      return false;

   *stored = *variant;
   shader->ps_variants[slot] = stored;
   shader->ps_variant_keys[slot] = variant->key;
   return true;
}

HRESULT
D3D9TranslateVertexShaderForState(D3D9Device *device, D3D9Object *shader,
                                  bool fog_enable, bool position_t,
                                  uint8_t clip_plane_mask,
                                  const struct d3d9_varying_map *varying_map)
{
   if (!device || !device->pipe || !device->screen || !shader ||
       shader->kind != D3D9_OBJECT_SHADER ||
       shader->size < sizeof(UINT) || (shader->size % sizeof(UINT)))
      return E_INVALIDARG;

   const UINT *tokens = (const UINT *)shader->data;
   const UINT version = tokens[0];
   if ((version >> 16) != 0xfffe)
      return E_INVALIDARG;

   const unsigned key = d3d10umd_d9state::VertexShaderTranslateKey(
      fog_enable, position_t, clip_plane_mask);
   struct d3d9_varying_map map;
   if (varying_map)
      memcpy(&map, varying_map, sizeof(map));
   else
      d3d9_varying_map_init(&map);

   /* 1. 命中已缓存的变体：两份互换，不碰 pipe、不重建 CSO。开发板一帧里
    * 同一个顶点着色器在 POSITIONT 与 POSITION 两种声明之间来回用 11 次，
    * 每次都重翻重编是每秒 2～4 帧的原因。键相同而换槽表不同的槽不算命中：
    * 先把这些槽的键当作不等，再按同一规则选槽。 */
   unsigned keys[d3d10umd_d9state::VS_KEY_SLOTS];
   for (unsigned i = 0; i < d3d10umd_d9state::VS_KEY_SLOTS; ++i) {
      keys[i] = shader->vs_variant_keys[i];
      if (keys[i] == key && shader->vs_variants[i] &&
          !d3d9_varying_map_equal(&shader->vs_variants[i]->varying_map, &map))
         keys[i] = key ^ 0x80000000u;
   }
   bool hit = false;
   const unsigned slot = d3d10umd_d9state::VertexShaderVariantSlot(
      keys, d3d10umd_d9state::VS_KEY_SLOTS, key,
      &shader->vs_variant_recycle, &hit);
   if (hit) {
      D3D9TranslatedVsVariant *cached = shader->vs_variants[slot];
      D3D9TranslatedVsVariant swapped;
      D3D9VsVariantCapture(shader, &swapped);
      D3D9VsVariantApply(shader, cached);
      *cached = swapped;
      shader->vs_variant_keys[slot] = swapped.key;
      D3D9Tracef("reused translated D3D9 VS with Nine shader=%p key=0x%x "
                 "cso=%p\n", shader, key, shader->translated_vs_cso);
      return S_OK;
   }

   /* 2. 未命中：先记下当前这份。翻译失败时对象不动，成功后才换进槽位。 */
   D3D9TranslatedVsVariant previous;
   const bool has_previous = shader->translated_vs_cso != NULL;
   const UINT old_key = shader->translated_vs_key;
   if (has_previous)
      D3D9VsVariantCapture(shader, &previous);

   NineDevice9 nine = {};
   nine.screen = device->screen;
   nine.screen_sw = device->screen;
   nine.max_vs_const_f = NINE_MAX_CONST_F;

   nine_shader_info info = {};
   info.type = PIPE_SHADER_VERTEX;
   info.byte_code = (const DWORD *)tokens;
   /* 翻译器按它核令牌的读取不越过运行时交来的缓冲（截断的字节码回错）。 */
   info.byte_size = (DWORD)shader->size;
   info.const_i_base = NINE_CONST_I_BASE(nine.max_vs_const_f) / 16;
   info.const_b_base = NINE_CONST_B_BASE(nine.max_vs_const_f) / 16;
   info.fog_enable = fog_enable ? 1 : 0;
   const bool runtime_fixed_function =
      D3D9ShaderHasRuntimeFixedFunctionComment(shader);
   info.runtime_fixed_function = runtime_fixed_function ? 1 : 0;
   if (runtime_fixed_function)
      D3D9LogRuntimeFixedFunctionShader(shader);
   info.force_position_t = position_t;
   info.clip_plane_emulation = clip_plane_mask;
   info.point_size_min = 0.0f;
   info.point_size_max = 8192.0f;
   memcpy(&info.varying_map, &map, sizeof(map));

   const HRESULT hr = nine_translate_shader(&nine, &info, device->pipe);
   if (FAILED(hr)) {
      D3D9LogShaderTranslateFailure(true, shader, hr);
      return hr;
   }

   /* 3. 旧的那份换进槽位，新的装进当前字段。旧 CSO 与它的常量数组不删：
    * 它们随这份变体一起进了槽，下次键回到这里时直接复用。 */
   if (has_previous) {
      if (!D3D9VsVariantStore(device, shader, slot, &previous)) {
         /* 缓存装不下：按没有缓存处理，把旧的一份丢掉（只是少一次复用）。 */
         if (previous.cso) {
            if (device->vertex_shader_func == (HANDLE)shader)
               device->pipe->bind_vs_state(device->pipe, NULL);
            device->pipe->delete_vs_state(device->pipe, previous.cso);
         }
         free(previous.const_ranges);
         free(previous.lconstf_ranges);
         free(previous.lconstf_data);
      }
   } else {
      D3D9VsVariantFree(device, shader, shader->vs_variants[slot]);
      shader->vs_variants[slot] = NULL;
      shader->vs_variant_keys[slot] = d3d10umd_d9state::VS_KEY_EMPTY;
   }

   shader->translated_vs_cso = info.cso;
   shader->translated_vs_key = key;
   shader->translated_vs_const_used_size = info.const_used_size;
   shader->translated_vs_const_ranges = info.const_ranges;
   shader->translated_vs_lconstf_ranges = info.lconstf.ranges;
   shader->translated_vs_lconstf_data = info.lconstf.data;
   shader->translated_vs_outputs_point_size = info.point_size;
   memcpy(shader->translated_vs_input_map, info.input_map,
          sizeof(shader->translated_vs_input_map));
   shader->translated_vs_num_inputs = info.num_inputs;
   shader->translated_vs_sampler_mask =
      info.sampler_mask & ((1u << NINE_MAX_SAMPLERS_VS) - 1u);
   memcpy(shader->translated_vs_sampler_targets, info.sampler_targets,
          sizeof(shader->translated_vs_sampler_targets));
   memcpy(&shader->translated_vs_varying_map, &map, sizeof(map));
   info.const_ranges = NULL;
   info.lconstf.data = NULL;
   info.lconstf.ranges = NULL;

   {
      char key_text[16];
      char old_key_text[16];
      snprintf(key_text, sizeof(key_text), "0x%08x", key);
      if (has_previous)
         snprintf(old_key_text, sizeof(old_key_text), "0x%08x", old_key);
      D3D9LogNewShaderObject("VS", shader,
                             has_previous ? "vs-key-change" : "vs-create",
                             key_text, has_previous ? old_key_text : NULL);
   }

   D3D9Tracef("translated D3D9 VS with Nine shader=%p version=%u.%u "
              "size=%zu byte_size=%u fog=%u position_t=%u clip_planes=0x%02x "
              "point_size=%u cso=%p\n",
              shader, (version >> 8) & 0xff, version & 0xff, shader->size,
              info.byte_size, fog_enable ? 1u : 0u, position_t ? 1u : 0u,
              clip_plane_mask, info.point_size ? 1u : 0u,
              shader->translated_vs_cso);
   return S_OK;
}

HRESULT
D3D9TranslateVertexShader(D3D9Device *device, D3D9Object *shader)
{
   return D3D9TranslateVertexShaderForState(device, shader, false, false, 0,
                                            NULL);
}

HRESULT
D3D9TranslatePixelShaderForState(D3D9Device *device, D3D9Object *shader,
                                 bool fog_enable, UINT fog_mode, bool zfog,
                                 uint8_t projected,
                                 uint32_t sampler_ps1xtypes,
                                 uint64_t sampler_type_overrides,
                                 uint16_t sampler_type_override_mask,
                                 uint16_t fetch4,
                                 uint16_t fetch4_ati1,
                                 uint16_t fetch4_projected_fallback,
                                 bool alpha_test_enable, UINT alpha_func)
{
   if (!device || !device->pipe || !device->screen || !shader ||
       shader->kind != D3D9_OBJECT_SHADER ||
       shader->size < sizeof(UINT) || (shader->size % sizeof(UINT)))
      return E_INVALIDARG;

   const UINT *tokens = (const UINT *)shader->data;
   const UINT version = tokens[0];
   if ((version >> 16) != 0xffff)
      return E_INVALIDARG;

   const UINT color_flatshade =
      device->render_states[D3DRS_SHADEMODE] == D3DSHADE_FLAT ? 1u : 0u;
   const UINT main_key =
      (fog_enable ? 1u : 0u) |
      ((fog_enable ? fog_mode : D3DFOG_NONE) << 1) |
      ((fog_enable && zfog ? 1u : 0u) << 3) |
      ((UINT)projected << 4) |
      (color_flatshade << 12) |
      (sampler_ps1xtypes << 13);
   const UINT alpha_key =
      d3d10umd_d9state::AlphaTestKeyBits(alpha_test_enable, alpha_func);
   const d3d10umd_d9state::PixelShaderTranslateKey key =
      d3d10umd_d9state::PixelShaderTranslateKeyBuild(
         main_key, alpha_key, sampler_type_overrides,
         sampler_type_override_mask, fetch4, fetch4_ati1,
         fetch4_projected_fallback);

   /* 1. 命中已缓存的变体：两份互换，不碰 pipe、不重建 CSO。开发板实测同一个
    * 场景像素着色器按 alpha 测试开关每帧切换一次，没有变体槽时每次切换都
    * 重翻、删建 CSO。 */
   bool hit = false;
   const unsigned slot = d3d10umd_d9state::PixelShaderVariantSlot(
      shader->ps_variant_keys, d3d10umd_d9state::PS_KEY_SLOTS, &key,
      &shader->ps_variant_recycle, &hit);
   if (hit) {
      D3D9TranslatedPsVariant *cached = shader->ps_variants[slot];
      D3D9TranslatedPsVariant swapped;
      D3D9PsVariantCapture(shader, &swapped);
      D3D9PsVariantApply(shader, cached);
      *cached = swapped;
      shader->ps_variant_keys[slot] = swapped.key;
      D3D9Tracef("reused translated D3D9 PS with Nine shader=%p "
                 "key=0x%08x/0x%08x cso=%p\n", shader, main_key, alpha_key,
                 shader->translated_ps_cso);
      return S_OK;
   }

   /* 2. 未命中：先记下当前这份。翻译失败时对象不动，成功后才换进槽位。 */
   D3D9TranslatedPsVariant previous;
   const bool has_previous = shader->translated_ps_cso != NULL;
   const UINT old_ps_key = shader->translated_ps_key;
   const UINT old_ps_alpha_key = shader->translated_ps_alpha_key;
   const uint64_t old_ps_overrides =
      shader->translated_ps_sampler_type_overrides;
   const uint16_t old_ps_mask = shader->translated_ps_sampler_type_override_mask;
   const uint16_t old_ps_fetch4 = shader->translated_ps_fetch4;
   if (has_previous)
      D3D9PsVariantCapture(shader, &previous);

   NineDevice9 nine = {};
   nine.screen = device->screen;
   nine.screen_sw = device->screen;
   nine.max_vs_const_f = NINE_MAX_CONST_F;

   nine_shader_info info = {};
   info.type = PIPE_SHADER_FRAGMENT;
   info.byte_code = (const DWORD *)tokens;
   /* 翻译器按它核令牌的读取不越过运行时交来的缓冲（截断的字节码回错）。 */
   info.byte_size = (DWORD)shader->size;
   info.const_i_base = NINE_CONST_I_BASE(NINE_MAX_CONST_F_PS3) / 16;
   info.const_b_base = NINE_CONST_B_BASE(NINE_MAX_CONST_F_PS3) / 16;
   info.fog_enable = fog_enable ? 1 : 0;
   info.fog_mode = fog_enable ? (uint8_t)fog_mode : D3DFOG_NONE;
   info.zfog = zfog ? 1 : 0;
   info.projected = projected;
   info.color_flatshade = color_flatshade ? 1 : 0;
   info.sampler_ps1xtypes = sampler_ps1xtypes;
   info.sampler_type_overrides = sampler_type_overrides;
   info.sampler_type_override_mask = sampler_type_override_mask;
   info.fetch4 = fetch4;
   info.fetch4_ati1 = fetch4_ati1;
   info.fetch4_projected_fallback = fetch4_projected_fallback;
   /* alpha 测试按设备状态进尾段。换算与键位段在纯判定头
    * （D3D9StateConvert.h），参考值走特殊常量槽 14，不进翻译键。 */
   info.alpha_test_emulation =
      d3d10umd_d9state::AlphaTestEmulation(alpha_test_enable, alpha_func);
   /* runtime_fixed_function 只在 VS 侧被翻译器使用（nine 的 IS_VS 分支），
    * PS 侧不进翻译信息，只写识别日志。 */
   if (D3D9ShaderHasRuntimeFixedFunctionComment(shader))
      D3D9LogRuntimeFixedFunctionShader(shader);

   const HRESULT hr = nine_translate_shader(&nine, &info, device->pipe);
   if (FAILED(hr)) {
      D3D9LogShaderTranslateFailure(false, shader, hr);
      return hr;
   }

   /* 3. 旧的那份换进槽位，新的装进当前字段。旧 CSO 与它的常量数组不删：
    * 它们随这份变体一起进了槽，下次键回到这里时直接复用。 */
   if (has_previous) {
      if (!D3D9PsVariantStore(device, shader, slot, &previous)) {
         /* 缓存装不下：按没有缓存处理，把旧的一份丢掉（只是少一次复用）。 */
         if (previous.cso) {
            if (device->pixel_shader == (HANDLE)shader)
               device->pipe->bind_fs_state(device->pipe, NULL);
            device->pipe->delete_fs_state(device->pipe, previous.cso);
         }
         free(previous.const_ranges);
         free(previous.lconstf_ranges);
         free(previous.lconstf_data);
      }
   } else {
      D3D9PsVariantFree(device, shader, shader->ps_variants[slot]);
      shader->ps_variants[slot] = NULL;
      d3d10umd_d9state::PixelShaderTranslateKeyInit(
         &shader->ps_variant_keys[slot]);
   }

   shader->translated_ps_cso = info.cso;
   shader->translated_ps_key = main_key;
   shader->translated_ps_alpha_key = alpha_key;
   shader->translated_ps_sampler_type_overrides = sampler_type_overrides;
   shader->translated_ps_sampler_type_override_mask = sampler_type_override_mask;
   shader->translated_ps_fetch4 = fetch4;
   shader->translated_ps_fetch4_ati1 = fetch4_ati1;
   shader->translated_ps_fetch4_projected_fallback = fetch4_projected_fallback;
   shader->translated_ps_const_used_size = info.const_used_size;
   shader->translated_ps_const_ranges = info.const_ranges;
   shader->translated_ps_lconstf_ranges = info.lconstf.ranges;
   shader->translated_ps_lconstf_data = info.lconstf.data;
   shader->translated_ps_uses_face = info.uses_face;
   memcpy(shader->translated_ps_input_map, info.input_map,
          sizeof(shader->translated_ps_input_map));
   shader->translated_ps_num_inputs = info.num_inputs;
   shader->translated_ps_input_texcoord_mask = info.input_texcoord_mask;
   shader->translated_ps_input_color_mask = info.input_color_mask;
   shader->translated_ps_sampler_mask = info.sampler_mask;
   memcpy(shader->translated_ps_sampler_targets, info.sampler_targets,
          sizeof(shader->translated_ps_sampler_targets));
   memcpy(&shader->translated_ps_varying_map, &info.varying_map,
          sizeof(shader->translated_ps_varying_map));
   info.const_ranges = NULL;
   info.lconstf.data = NULL;
   info.lconstf.ranges = NULL;

   {
      char key_text[96];
      char old_key_text[96];
      snprintf(key_text, sizeof(key_text),
               "0x%08x/0x%08x/0x%016llx/0x%04x/0x%04x",
               shader->translated_ps_key, shader->translated_ps_alpha_key,
               (unsigned long long)shader->translated_ps_sampler_type_overrides,
               shader->translated_ps_sampler_type_override_mask,
               shader->translated_ps_fetch4);
      if (has_previous)
         snprintf(old_key_text, sizeof(old_key_text),
                  "0x%08x/0x%08x/0x%016llx/0x%04x/0x%04x", old_ps_key,
                  old_ps_alpha_key, (unsigned long long)old_ps_overrides,
                  old_ps_mask, old_ps_fetch4);
      D3D9LogNewShaderObject("PS", shader,
                             has_previous ? "ps-key-change" : "ps-create",
                             key_text, has_previous ? old_key_text : NULL);
   }

   D3D9Tracef("translated D3D9 PS with Nine shader=%p version=%u.%u "
              "size=%zu byte_size=%u fog=%u mode=%u zfog=%u "
              "projected=0x%02x flatshade=%u ps1x_samplers=0x%04x "
              "sampler_overrides=0x%016llx/0x%04x fetch4=0x%04x "
              "ati1=0x%04x projected_fallback=0x%04x alpha_test=%u "
              "alpha_func=%u cso=%p\n",
              shader, (version >> 8) & 0xff, version & 0xff, shader->size,
              info.byte_size, fog_enable ? 1u : 0u, fog_mode,
              zfog ? 1u : 0u, projected, info.color_flatshade ? 1u : 0u,
              sampler_ps1xtypes,
              (unsigned long long)sampler_type_overrides,
              sampler_type_override_mask, fetch4, fetch4_ati1,
              fetch4_projected_fallback, alpha_test_enable ? 1u : 0u,
              alpha_func, shader->translated_ps_cso);
   return S_OK;
}

HRESULT
D3D9TranslatePixelShader(D3D9Device *device, D3D9Object *shader)
{
   return D3D9TranslatePixelShaderForState(device, shader, false,
                                          D3DFOG_NONE, true, 0, 0, 0, 0, 0,
                                          0, 0, false, D3DCMP_ALWAYS);
}
