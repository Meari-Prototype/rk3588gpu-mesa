/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 管线库对象的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定
 * 见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码是 d3d12_pipeline_library.c 与 d3d12_pipeline_library.h（模块文档
 * docs/d3d12/cache/pipeline-library/）。管线状态用真的 PanVK 逻辑设备编出（假
 * kmod 设备上的内部实例、物理设备与逻辑设备，与 d3d12_shader_cache_test、
 * d3d12_shader_compile_test 同一套）：一个带根常量与根 UAV 的计算管线、一个顶点
 * 加像素的图形管线。键取自管线状态创建时存下的副本，
 * 序列化字节取自 PanVK 一侧的入口——用例不伪造键，也不伪造字节。
 *
 * 用例：
 *   1. 存一个计算管线（下标 0）与一个图形管线（下标 1）：库有两个条目；重复存
 *      同一个下标回 E_INVALIDARG 并写一行原因；序列化大小非 0，两次序列化的字节
 *      相同。
 *   2. 用这份数据建新库：新库有两个条目；每个条目的 PipelineIndex、阶段数与
 *      各阶段的阶段号、键、序列化字节与原库相同；各阶段的字节与直接序列化对应
 *      着色器得到的字节相同（真实输入）。
 *   3. 库头的魔数、格式版本、编译器标识、设备标识各改一处：建库失败；魔数、版本
 *      与编译器标识回 D3D12_ERROR_DRIVER_VERSION_MISMATCH（0x887e0002），设备标识
 *      回 D3D12_ERROR_ADAPTER_NOT_FOUND（0x887e0001）；各写一行原因，行里有数据
 *      里读到的取值与期望值。
 *   4. 第二个条目截断：建库成功，只有第一个条目，写一行原因；第一条的内容不变。
 *   5. 建管线时带 LibraryReference：计算下标 0 命中时编译入口一次
 *      也不进，交回的着色器与直接建的那份序列化字节相同、两份都经真后端绑定并派发
 *      1x1x1；不存在的下标写一行原因后回落编译一次并建成；图形下标 1 的两段都命中
 *      时图形编译入口一次也不进，两段字节与直接建的那份相同。
 *   5d.库里存一条只有顶点段的图形管线状态，再建一条同一顶点着色器、
 *      打开深度范围测试、没有像素着色器的管线状态并带该库引用：条目顶点键相同但
 *      不换用，走新编译路径，交回空片元着色器，摘要按有像素段建成，不写库命中行。
 *   6. 按段存取的管线状态（几何段、流输出、外壳与域段各一例）存入：返回 S_OK，
 *      条目存各段（阶段数、段组成与阶段表）与第 5 版链接块，序列化重建后逐项相同；
 *      以同一顶点与像素着色器、没有那几段的描述载入：两边顶点键相同，条目段组成
 *      与请求方的不同，仍然编译一次、返回 S_OK、没有库命中。
 *   7. 库数据里条目的段组成不合法（未定义位或网格与几何同在）、变体数不符或带
 *      未定义的位：丢弃这一条并写一行原因，其余条目仍然读。
 *   8. 视图实例化（ViewInstanceCount = 2）的管线状态存入：条目存顶点与像素两段、
 *      段组成 0x8、变体数与链接块的视图段；同描述带库引用再建命中、编译 0 次，
 *      去掉视图实例化再建、ViewInstanceCount = 4 而其余相同的描述带同一下标再建，
 *      仍然编译、返回 S_OK、没有库命中（后者写视图数不符）。D3D12DDI_VIEW_INSTANCING_FLAGS
 *      的两个取值（NONE 与 ENABLE_VIEW_INSTANCE_MASKING）各存入、载入一遍。
 *   9. 三类在管线状态一侧的取值：视图实例化的按份取段与
 *      第 5 版链接段（vinst_mask 的开发板实测位置表）、补空片元段的合成像素键
 *      （dbt_occlusion；深度写关 0x40、打开 0x60；DSVFormat UNKNOWN 时不补）与
 *      第 5 版链接记录、网格与放大段的库键（ms_tri / as_basic + ms_payload）、
 *      网格管线的七段摘要及两种拒绝（网格对象放在顶点位、只给放大不给网格）。
 *  10. 第 5 版条目：三类（视图实例化、补空片元段、网格与放大）按段存、按份存，
 *      条目头带变体数与 64 位校验和；序列化后建新库逐字节相同；读校验至少十二例
 *      （校验和、阶段 13、放大不在首段、合成像素键两例、变体号、变体数、段组成
 *      0x24、视图段四例、网格拓扑 3、顶点拓扑 0 接受）；旧库（版本 4）整份拒收，
 *      原因行带 4 与 5。
 *  11. 建管线时按用户态的 LibraryReference 换用三类（T11）：六个命中形状
 *      （vinst_mask 三份、同层两视图两份、ms_tri、as_basic+ms_payload、网格加视图
 *      实例化 0x28、dbt_occlusion）编译次数为 0，命中行带 with N variant(s)，摘要与
 *      直接建的逐字段相同，各份各段的序列化字节相同，建成行带 in N us；五类未命中
 *      （层号 (1,0) 对 (0,1)、网格请求不带放大段、补空片元段对应用像素段、第 2 份
 *      载荷改坏、网格摘要入口回 E_FAIL）按原因行回落编译、返回 S_OK，失败路径把已
 *      反序列化的各份全部交回。
 *
 * 日志走收集用的钩子，断言原因行的原文；末行 PASS (0 checks failed)，退出码非 0
 * 表示失败。
 * 文档：D12-CACH-PLIB
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_cache_rules.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_device.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_fake_backend.h"
#include "d3d12_gfx_shader_key.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_pipeline_library.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_shader_backend.h"
#include "d3d12_shader_dxil.h"

#include "util/blob.h"

#include "d3d12_fake_kmod.h"

#include "panvk_d3d12.h"

/* 两个返回码的取值（winerror.h 的 D3D12_ERROR_ADAPTER_NOT_FOUND 与
 * D3D12_ERROR_DRIVER_VERSION_MISMATCH；被测文件按同一组值写常量）。 */
#define EXPECT_ADAPTER_NOT_FOUND ((HRESULT)0x887E0001L)
#define EXPECT_DRIVER_VERSION_MISMATCH ((HRESULT)0x887E0002L)

static int failures;

#define CHECK(cond, what)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   %s\n", what);                                          \
      } else {                                                                 \
         printf("  FAIL %s\n", what);                                          \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* ---- 日志收集 -------------------------------------------------------------- */

static char lib_log[32 * 1024];
static size_t lib_log_len;

static void
lib_sink(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (lib_log_len + n + 1 <= sizeof(lib_log)) {
      memcpy(lib_log + lib_log_len, line, n + 1);
      lib_log_len += n;
   }
}

/* 清空收集与"只写一次"的登记：之后的用例从第一次写日志开始。 */
static void
log_begin(void)
{
   d3d12_log_reset_for_test();
   d3d12_log_set_sink(lib_sink, NULL);
   lib_log[0] = '\0';
   lib_log_len = 0;
}

static void
log_discard(const char *line, void *user)
{
   (void)line;
   (void)user;
}

/* 关掉收集用的钩子，之后的行按默认输出（单测里用在收尾阶段）。 */
static void
log_sink_off(void)
{
   d3d12_log_set_sink(NULL, NULL);
}

static bool
log_contains(const char *sub)
{
   return strstr(lib_log, sub) != NULL;
}

static int
log_times(const char *sub)
{
   const char *p = lib_log;
   size_t n = strlen(sub);
   int count = 0;

   while ((p = strstr(p, sub)) != NULL) {
      count++;
      p += n;
   }
   return count;
}

/* ---- 真的 PanVK 逻辑设备与管线状态 ------------------------------------------ */

/* 假 kmod 设备有 1 MiB 的假映射区，放静态区不放栈上。 */
static struct d3d12_fake_kmod fk;

/* 真的后端表（d3d12_device_panvk.c 定义）。两端按值拷一份放进被测设备。 */
extern const struct d3d12_device_backend d3d12_device_backend_panvk;

static struct d3d12_device pipe_dev;
static struct d3d12_device_backend pipe_backend;
static struct d3d12_shader_backend pipe_shader;
static struct panvk_device *lib_ldev;
static struct panvk_d3d12_binding_layouts lib_layouts;
static int pipe_error_count;
/* 真的后端表只在两个编译入口上套一层计数（数实际进了编译器的次数，
 * 与 d3d12_shader_cache_test 的缓存接入用例同一写法）。管线库命中时这两项应为 0。 */
static unsigned pipe_compute_compiles;
static unsigned pipe_gfx_compiles;
/* 图形后端销毁入口调用次数：库命中失败时已反序列化的各份要全部交回，用例按这个
 * 计数核对交回的份数（不只看最终没有对象留在设备上）。 */
static unsigned pipe_gfx_destroys;
/* 最近一次图形编译入口交回的摘要：多段条目的用例拿它和读回入口的摘要逐字段比对。 */
static struct d3d12_device_gfx_shader_info pipe_last_gfx_compile_info;
static bool pipe_last_gfx_compile_info_valid;

static VOID APIENTRY CALLBACK
pipe_set_error_cb(D3D10DDI_HRTDEVICE hRTDevice, HRESULT hr)
{
   (void)hRTDevice;
   (void)hr;
   pipe_error_count++;
}

static D3D12DDI_HDEVICE
pipe_device_handle(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &pipe_dev;
   return h;
}

/* 语料 cs_root_constants、GFX_VS_POSITION 等没有开发板实测的哈希；运行时总会交来
 * 16 字节哈希，这里用全 0，只求与运行时的调用形状相同。 */
static const unsigned char pipe_zero_hash[D3D12_DXIL_SHADER_HASH_BYTES] = { 0 };

static HRESULT
pipe_counted_shader_compile(struct d3d12_device *dev, const void *spirv,
                            size_t spirv_size, const char *entry_point,
                            uint32_t push_constant_size, void **out_shader,
                            struct d3d12_device_shader_info *out_info)
{
   pipe_compute_compiles++;
   return d3d12_device_backend_panvk.shader->shader_compile(
      dev, spirv, spirv_size, entry_point, push_constant_size, out_shader,
      out_info);
}

static HRESULT
pipe_counted_gfx_shader_compile(
   struct d3d12_device *dev, const void *vertex_spirv,
   size_t vertex_spirv_size, const char *vertex_entry_point,
   const void *task_spirv, size_t task_spirv_size,
   const char *task_entry_point, const void *mesh_spirv,
   size_t mesh_spirv_size, const char *mesh_entry_point, const void *hull_spirv,
   size_t hull_spirv_size, const char *hull_entry_point,
   const void *domain_spirv, size_t domain_spirv_size,
   const char *domain_entry_point, const void *geometry_spirv,
   size_t geometry_spirv_size, const char *geometry_entry_point,
   const void *fragment_spirv, size_t fragment_spirv_size,
   const char *fragment_entry_point, uint32_t push_constant_size,
   uint32_t topology_type, uint32_t geometry_patch_vertices,
   const uint32_t *render_target_formats,
   uint32_t render_target_count, uint32_t sample_count,
   uint32_t forced_sample_count, bool alpha_to_coverage_enable, bool wireframe,
   const struct d3d12_so_plan *so,
   const struct d3d12_gfx_view_instancing *vi,
   bool depth_bounds, bool depth_write_enable, uint32_t depth_format,
   const struct panvk_d3d12_gfx_primitive_input *primitive_inputs,
   uint32_t primitive_input_count, void **out_vertex_shader,
   void **out_task_shader, void **out_mesh_shader, void **out_hull_shader,
   void **out_domain_shader, void **out_geometry_shader,
   void **out_fragment_shader, struct d3d12_device_gfx_shader_info *out_info)
{
   HRESULT hr;

   pipe_gfx_compiles++;
   hr = d3d12_device_backend_panvk.shader->gfx_shader_compile(
      dev, vertex_spirv, vertex_spirv_size, vertex_entry_point, task_spirv,
      task_spirv_size, task_entry_point, mesh_spirv, mesh_spirv_size,
      mesh_entry_point, hull_spirv, hull_spirv_size, hull_entry_point,
      domain_spirv, domain_spirv_size, domain_entry_point, geometry_spirv,
      geometry_spirv_size, geometry_entry_point, fragment_spirv,
      fragment_spirv_size, fragment_entry_point, push_constant_size,
      topology_type, geometry_patch_vertices, render_target_formats,
      render_target_count, sample_count, forced_sample_count,
      alpha_to_coverage_enable, wireframe, so, vi, depth_bounds,
      depth_write_enable, depth_format, primitive_inputs,
      primitive_input_count, out_vertex_shader, out_task_shader,
      out_mesh_shader, out_hull_shader, out_domain_shader, out_geometry_shader,
      out_fragment_shader, out_info);
   if (hr == S_OK && out_info != NULL) {
      pipe_last_gfx_compile_info = *out_info;
      pipe_last_gfx_compile_info_valid = true;
   } else {
      pipe_last_gfx_compile_info_valid = false;
   }
   return hr;
}

/* 图形后端销毁入口套一层计数：库命中失败时已反序列化的各份都要经它交回。 */
static void
pipe_counted_gfx_shader_destroy(struct d3d12_device *dev, void *vertex_shader,
                                void *task_shader, void *mesh_shader,
                                void *hull_shader, void *domain_shader,
                                void *geometry_shader, void *fragment_shader)
{
   pipe_gfx_destroys++;
   d3d12_device_backend_panvk.shader->gfx_shader_destroy(
      dev, vertex_shader, task_shader, mesh_shader, hull_shader, domain_shader,
      geometry_shader, fragment_shader);
}

/* 取摘要的失败替身（建库命中的回退用例用）：第 10 步失败时已反序列化的各段要
 * 全部交回，管线状态仍然编译建成。 */
static HRESULT
pipe_failing_gfx_shader_cache_info(
   struct d3d12_device *dev, void *vertex_shader, void *task_shader,
   void *mesh_shader, void *hull_shader, void *domain_shader,
   void *geometry_shader, void *fragment_shader,
   struct d3d12_device_gfx_shader_info *out)
{
   (void)dev;
   (void)vertex_shader;
   (void)task_shader;
   (void)mesh_shader;
   (void)hull_shader;
   (void)domain_shader;
   (void)geometry_shader;
   (void)fragment_shader;
   (void)out;
   return E_FAIL;
}

/* 建被测设备：真的后端表、真的 PanVK 逻辑设备与物理设备（设备标识取物理设备的
 * GPU 参数），不启用着色器缓存（管线库的用例不经过缓存）。两个编译入口套一层
 * 计数。 */
static bool
pipe_device_build(struct panvk_physical_device *phys)
{
   memset(&pipe_dev, 0, sizeof(pipe_dev));
   pipe_dev.um_callbacks.pfnSetErrorCb = pipe_set_error_cb;
   pipe_backend = d3d12_device_backend_panvk;
   pipe_shader = *pipe_backend.shader;
   pipe_shader.shader_compile = pipe_counted_shader_compile;
   pipe_shader.gfx_shader_compile = pipe_counted_gfx_shader_compile;
   pipe_shader.gfx_shader_destroy = pipe_counted_gfx_shader_destroy;
   pipe_backend.shader = &pipe_shader;
   pipe_dev.backend = &pipe_backend;
   pipe_dev.logical_device = lib_ldev;
   pipe_dev.physical_device = phys;
   return pipe_backend.binding_layouts_create(&pipe_dev) == S_OK;
}

static void
pipe_device_teardown(void)
{
   struct d3d12_device_live_counts live;

   d3d12_device_live_objects(&pipe_dev, &live);
   CHECK(live.pipeline_states == 0 && live.shaders == 0 &&
            live.blend_states == 0 && live.depth_stencil_states == 0 &&
            live.rasterizer_states == 0,
         "no pipeline state, shader or graphics state object is left on the "
         "device");
   pipe_backend.binding_layouts_destroy(&pipe_dev);
}

/* 一份 1.2 版根签名，参数表由调用方给（个数可以为 0），没有静态采样器：建立
 * 不碰后端表的集合入口。 */
static D3D12DDI_HROOTSIGNATURE
pipe_create_root_signature(unsigned char *memory,
                           D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count)
{
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HROOTSIGNATURE h;
   SIZE_T size;

   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = count;
   desc.pRootParameters = params;
   desc.NumStaticSamplers = 0;
   desc.pStaticSamplers = NULL;
   desc.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   size = d3d12_root_signature_calc_private_size(pipe_device_handle(), &args);
   CHECK(size > 0, "root signature private size is known");
   memset(memory, 0, 8192);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   CHECK(d3d12_root_signature_create(pipe_device_handle(), &args, h) == S_OK,
         "the root signature is created");
   return h;
}

/* 建一个着色器对象（kind 取 D3D12_DXIL_SHADER_*）。 */
static D3D12DDI_HSHADER
pipe_create_shader_io(unsigned kind, const struct d3d12_dxil_corpus_entry *entry,
                      unsigned char *memory,
                      D3D12DDI_HROOTSIGNATURE hRootSignature,
                      D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs,
                      unsigned input_count,
                      D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs,
                      unsigned output_count)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDI_HSHADER h;
   SIZE_T size;
   int errors_before = pipe_error_count;

   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = inputs;
   sig.NumInputSignatureEntries = input_count;
   sig.pOutputSignature = outputs;
   sig.NumOutputSignatureEntries = output_count;
   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRootSignature;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Standard = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   memcpy(args.ShaderCodeHash.Hash, pipe_zero_hash, sizeof(pipe_zero_hash));
   size = d3d12_shader_calc_private_size(pipe_device_handle(), &args);
   CHECK(size > 0, "shader private size is known");
   memset(memory, 0, 4096);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   if (kind == D3D12_DXIL_SHADER_VERTEX)
      d3d12_shader_create_vertex(pipe_device_handle(), &args, h);
   else if (kind == D3D12_DXIL_SHADER_GEOMETRY)
      d3d12_shader_create_geometry(pipe_device_handle(), &args, h);
   else if (kind == D3D12_DXIL_SHADER_PIXEL)
      d3d12_shader_create_pixel(pipe_device_handle(), &args, h);
   else
      d3d12_shader_create_compute(pipe_device_handle(), &args, h);
   CHECK(pipe_error_count == errors_before, "shader creation reported no error");
   return h;
}

static D3D12DDI_HSHADER
pipe_create_shader(unsigned kind, const struct d3d12_dxil_corpus_entry *entry,
                   unsigned char *memory, D3D12DDI_HROOTSIGNATURE hRootSignature,
                   D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs,
                   unsigned output_count)
{
   return pipe_create_shader_io(kind, entry, memory, hRootSignature, NULL, 0,
                                outputs, output_count);
}

/* 放大段的着色器对象（种类 14）：放大段的输出是 payload，与 D3D12 的
 * pfnCreateAmplificationShader 同一调用形状，签名取 IOSignatures.Standard
 * 两组（这里都给 0 项）。对象按 8192 字节的私有内存清零。 */
static D3D12DDI_HSHADER
pipe_create_amplification_shader(const struct d3d12_dxil_corpus_entry *entry,
                                 unsigned char *memory,
                                 D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDI_HSHADER h;
   SIZE_T size;
   int errors_before = pipe_error_count;

   memset(&sig, 0, sizeof(sig));
   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRootSignature;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Standard = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   memcpy(args.ShaderCodeHash.Hash, pipe_zero_hash, sizeof(pipe_zero_hash));
   size = d3d12_shader_calc_private_size(pipe_device_handle(), &args);
   CHECK(size > 0 && size <= 8192, "amplification shader private size is known");
   memset(memory, 0, 8192);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   d3d12_shader_create_amplification(pipe_device_handle(), &args, h);
   CHECK(pipe_error_count == errors_before, "shader creation reported no error");
   return h;
}

/* 网格段的着色器对象（种类 13）：签名取 IOSignatures.Mesh 的顶点输出组与图元
 * 输出组，其余与顶点着色器相同。memset 是 8192 字节。 */
static D3D12DDI_HSHADER
pipe_create_mesh_shader(const struct d3d12_dxil_corpus_entry *entry,
                        unsigned char *memory,
                        D3D12DDI_HROOTSIGNATURE hRootSignature,
                        D3D12DDIARG_SIGNATURE_ENTRY_0012 *vertex_outputs,
                        unsigned vertex_output_count,
                        D3D12DDIARG_SIGNATURE_ENTRY_0012 *primitive_outputs,
                        unsigned primitive_output_count)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_MESH_IO_SIGNATURES sig;
   D3D12DDI_HSHADER h;
   SIZE_T size;
   int errors_before = pipe_error_count;

   memset(&sig, 0, sizeof(sig));
   sig.pVertexOutputSignature = vertex_outputs;
   sig.NumVertexOutputSignatureEntries = vertex_output_count;
   sig.pPrimitiveOutputSignature = primitive_outputs;
   sig.NumPrimitiveOutputSignatureEntries = primitive_output_count;
   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRootSignature;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Mesh = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   memcpy(args.ShaderCodeHash.Hash, pipe_zero_hash, sizeof(pipe_zero_hash));
   size = d3d12_shader_calc_private_mesh_size(pipe_device_handle(), &args);
   CHECK(size > 0 && size <= 8192, "mesh shader private size is known");
   memset(memory, 0, 8192);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   d3d12_shader_create_mesh(pipe_device_handle(), &args, h);
   CHECK(pipe_error_count == errors_before, "shader creation reported no error");
   return h;
}

/* 三种图形状态对象（缺省描述，与 d3d12_pipeline_gfx_test 的取值相同）。 */
static D3D12DDI_HBLENDSTATE
pipe_create_blend_state(unsigned char *memory, unsigned size)
{
   D3D12DDI_BLEND_DESC_0010 desc;
   D3D12DDI_HBLENDSTATE h;
   unsigned i;

   memset(&desc, 0, sizeof(desc));
   for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      desc.RenderTarget[i].SrcBlend = 2;
      desc.RenderTarget[i].DestBlend = 1;
      desc.RenderTarget[i].BlendOp = 1;
      desc.RenderTarget[i].SrcBlendAlpha = 2;
      desc.RenderTarget[i].DestBlendAlpha = 1;
      desc.RenderTarget[i].BlendOpAlpha = 1;
      desc.RenderTarget[i].LogicOp = 4;
      desc.RenderTarget[i].RenderTargetWriteMask = 0xf;
   }
   memset(memory, 0, size);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   CHECK(d3d12_blend_state_calc_private_size(pipe_device_handle(), &desc) > 0,
         "the blend state private size is known");
   d3d12_blend_state_create(pipe_device_handle(), &desc, h);
   return h;
}

static D3D12DDI_HDEPTHSTENCILSTATE
pipe_create_depth_stencil_state(unsigned char *memory, unsigned size)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc;
   D3D12DDI_HDEPTHSTENCILSTATE h;

   memset(&desc, 0, sizeof(desc));
   desc.DepthEnable = 1;
   desc.DepthWriteMask = 1;
   desc.DepthFunc = 2;
   desc.FrontFaceStencilReadMask = 0xff;
   desc.FrontFaceStencilWriteMask = 0xff;
   desc.FrontFace.StencilFailOp = 1;
   desc.FrontFace.StencilDepthFailOp = 1;
   desc.FrontFace.StencilPassOp = 1;
   desc.FrontFace.StencilFunc = 8;
   desc.BackFace.StencilFailOp = 1;
   desc.BackFace.StencilDepthFailOp = 1;
   desc.BackFace.StencilPassOp = 1;
   desc.BackFace.StencilFunc = 8;
   desc.BackFaceStencilReadMask = 0xff;
   desc.BackFaceStencilWriteMask = 0xff;
   memset(memory, 0, size);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   CHECK(d3d12_depth_stencil_state_calc_private_size(pipe_device_handle(),
                                                    &desc) > 0,
         "the depth stencil state private size is known");
   d3d12_depth_stencil_state_create(pipe_device_handle(), &desc, h);
   return h;
}

static D3D12DDI_HRASTERIZERSTATE
pipe_create_rasterizer_state_fill(unsigned char *memory, unsigned size,
                                  unsigned fill)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc;
   D3D12DDI_HRASTERIZERSTATE h;

   memset(&desc, 0, sizeof(desc));
   desc.FillMode = (D3D12DDI_FILL_MODE)fill;
   desc.CullMode = 3;
   desc.DepthClipEnable = 1;
   desc.LineRasterizationMode = 0;
   memset(memory, 0, size);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   CHECK(d3d12_rasterizer_state_calc_private_size(pipe_device_handle(), &desc) >
            0,
         "the rasterizer state private size is known");
   d3d12_rasterizer_state_create(pipe_device_handle(), &desc, h);
   return h;
}

static D3D12DDI_HRASTERIZERSTATE
pipe_create_rasterizer_state(unsigned char *memory, unsigned size)
{
   return pipe_create_rasterizer_state_fill(memory, size, 3);
}

/* 建计算管线状态；hLibrary 非空时带上 LibraryReference（库命中用例用），
 * 为空时调用形状保持不变。 */
static D3D12DDI_HPIPELINESTATE
pipe_create_compute_pso_ref(D3D12DDI_HROOTSIGNATURE hRootSignature,
                            D3D12DDI_HSHADER hShader,
                            D3D12DDI_HPIPELINELIBRARY hLibrary, UINT index,
                            unsigned char *memory)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE h;
   D3D12DDI_HRTPIPELINESTATE hrt;
   int errors_before = pipe_error_count;

   memset(&args, 0, sizeof(args));
   args.hComputeShader = hShader;
   args.hRootSignature = hRootSignature;
   args.SampleMask = 0xffffffff;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   args.LibraryReference.hLibrary = hLibrary;
   args.LibraryReference.PipelineIndex = index;
   CHECK(d3d12_pipeline_calc_private_size(pipe_device_handle(), &args) ==
            d3d12_pipeline_private_size(),
         "compute pipeline state private size is the object header");
   memset(memory, 0, 8192);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(pipe_device_handle(), &args, h, hrt) == S_OK,
         "the compute pipeline state is created");
   CHECK(pipe_error_count == errors_before,
         "compute pipeline state creation reported no error");
   return h;
}

static D3D12DDI_HPIPELINESTATE
pipe_create_compute_pso(D3D12DDI_HROOTSIGNATURE hRootSignature,
                        D3D12DDI_HSHADER hShader, unsigned char *memory)
{
   return pipe_create_compute_pso_ref(hRootSignature, hShader,
                                      (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0,
                                      memory);
}

/* 图形管线状态的描述：三角形拓扑、一个 R8G8B8A8_UNORM 渲染目标、没有深度附件、
 * 单采样。hLibrary 非空时带上顶层 LibraryReference；为空时与不经库建的调用形状
 * 相同。外壳、域段与拓扑由调用方在之后改。 */
static void
pipe_gfx_args_init(D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                   D3D12DDI_HROOTSIGNATURE hRootSignature,
                   D3D12DDI_HSHADER hVertexShader,
                   D3D12DDI_HSHADER hGeometryShader,
                   D3D12DDI_HSHADER hPixelShader, D3D12DDI_HBLENDSTATE hBlend,
                   D3D12DDI_HDEPTHSTENCILSTATE hDepthStencil,
                   D3D12DDI_HRASTERIZERSTATE hRasterizer,
                   D3D12DDI_HPIPELINELIBRARY hLibrary, UINT index)
{
   memset(args, 0, sizeof(*args));
   args->hVertexShader = hVertexShader;
   args->hGeometryShader = hGeometryShader;
   args->hPixelShader = hPixelShader;
   args->hRootSignature = hRootSignature;
   args->hBlendState = hBlend;
   args->hDepthStencilState = hDepthStencil;
   args->hRasterizerState = hRasterizer;
   args->SampleMask = 0xffffffff;
   args->IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args->PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args->NumRenderTargets = 1;
   args->RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args->DSVFormat = DXGI_FORMAT_UNKNOWN;
   args->SampleDesc.Count = 1;
   args->NodeMask = 0x1;
   args->Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   args->LibraryReference.hLibrary = hLibrary;
   args->LibraryReference.PipelineIndex = index;
}

/* 按描述建一条图形管线状态，期望 S_OK 且没有向运行时报错。 */
static D3D12DDI_HPIPELINESTATE
pipe_create_gfx_pso_args(const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                         unsigned char *memory)
{
   D3D12DDI_HPIPELINESTATE h;
   D3D12DDI_HRTPIPELINESTATE hrt;
   int errors_before = pipe_error_count;

   CHECK(d3d12_pipeline_calc_private_size(pipe_device_handle(), args) ==
            d3d12_pipeline_gfx_private_size(),
         "graphics pipeline state private size is the graphics object");
   memset(memory, 0, 16384);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)0x5678;
   CHECK(d3d12_pipeline_create(pipe_device_handle(), args, h, hrt) == S_OK,
         "the graphics pipeline state is created");
   CHECK(pipe_error_count == errors_before,
         "graphics pipeline state creation reported no error");
   return h;
}

static D3D12DDI_HPIPELINESTATE
pipe_create_gfx_pso_ref(D3D12DDI_HROOTSIGNATURE hRootSignature,
                        D3D12DDI_HSHADER hVertexShader,
                        D3D12DDI_HSHADER hGeometryShader,
                        D3D12DDI_HSHADER hPixelShader,
                        D3D12DDI_HBLENDSTATE hBlend,
                        D3D12DDI_HDEPTHSTENCILSTATE hDepthStencil,
                        D3D12DDI_HRASTERIZERSTATE hRasterizer,
                        D3D12DDI_HPIPELINELIBRARY hLibrary, UINT index,
                        unsigned char *memory)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;

   pipe_gfx_args_init(&args, hRootSignature, hVertexShader, hGeometryShader,
                      hPixelShader, hBlend, hDepthStencil, hRasterizer, hLibrary,
                      index);
   return pipe_create_gfx_pso_args(&args, memory);
}

static D3D12DDI_HPIPELINESTATE
pipe_create_gfx_pso(D3D12DDI_HROOTSIGNATURE hRootSignature,
                    D3D12DDI_HSHADER hVertexShader,
                    D3D12DDI_HSHADER hPixelShader,
                    D3D12DDI_HBLENDSTATE hBlend,
                    D3D12DDI_HDEPTHSTENCILSTATE hDepthStencil,
                    D3D12DDI_HRASTERIZERSTATE hRasterizer, unsigned char *memory)
{
   return pipe_create_gfx_pso_ref(hRootSignature, hVertexShader,
                                  (D3D12DDI_HSHADER){ 0 }, hPixelShader, hBlend,
                                  hDepthStencil, hRasterizer,
                                  (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0, memory);
}

/* 打开深度范围测试的深度模板状态：DepthEnable、DepthWriteMask 的 ALL 位与
 * DepthBoundsTestEnable 都为真，其余字段按默认。 */
static D3D12DDI_HDEPTHSTENCILSTATE
pipe_create_depth_bounds_state(unsigned char *memory, unsigned size)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc;
   D3D12DDI_HDEPTHSTENCILSTATE h;

   memset(&desc, 0, sizeof(desc));
   desc.DepthEnable = 1;
   desc.DepthWriteMask = 1;
   desc.DepthFunc = 2;
   desc.DepthBoundsTestEnable = 1;
   memset(memory, 0, size);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   CHECK(d3d12_depth_stencil_state_calc_private_size(pipe_device_handle(),
                                                     &desc) > 0,
         "the depth bounds state private size is known");
   d3d12_depth_stencil_state_create(pipe_device_handle(), &desc, h);
   return h;
}

/* 深度范围测试的深度模板状态，深度写按 write_mask 取（1 是 ALL、0 是 ZERO）：
 * 开发板实测的 dbt_occlusion 是 ZERO、DepthFunc 是 ALWAYS。其余字段同上一份。 */
static D3D12DDI_HDEPTHSTENCILSTATE
pipe_create_depth_bounds_state_write(unsigned char *memory, unsigned size,
                                     unsigned write_mask)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc;
   D3D12DDI_HDEPTHSTENCILSTATE h;

   memset(&desc, 0, sizeof(desc));
   desc.DepthEnable = 1;
   desc.DepthWriteMask = write_mask;
   desc.DepthFunc = D3D12DDI_COMPARISON_FUNC_ALWAYS;
   desc.DepthBoundsTestEnable = 1;
   memset(memory, 0, size);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   CHECK(d3d12_depth_stencil_state_calc_private_size(pipe_device_handle(),
                                                     &desc) > 0,
         "the depth bounds state private size is known");
   d3d12_depth_stencil_state_create(pipe_device_handle(), &desc, h);
   return h;
}

/* 开发板实测的 dbt_occlusion 管线状态：没有渲染目标、没有像素着色器、深度写
 * ZERO、D32_FLOAT、单采样、深度范围测试打开。与探针 d3d12probe_dbt.h 的
 * d12p_dbt_pso 同一组取值（samples=1、with_rt=0、color_write=0、depth_enable=1、
 * DEPTH_WRITE_MASK_ZERO、ALWAYS、bounds=1、D32_FLOAT）。 */
static D3D12DDI_HPIPELINESTATE
pipe_create_gfx_pso_dbt_occlusion(D3D12DDI_HROOTSIGNATURE hRootSignature,
                                  D3D12DDI_HSHADER hVertexShader,
                                  D3D12DDI_HBLENDSTATE hBlend,
                                  D3D12DDI_HDEPTHSTENCILSTATE hDepthStencil,
                                  D3D12DDI_HRASTERIZERSTATE hRasterizer,
                                  unsigned char *memory)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;

   pipe_gfx_args_init(&args, hRootSignature, hVertexShader,
                      (D3D12DDI_HSHADER){ 0 }, (D3D12DDI_HSHADER){ 0 }, hBlend,
                      hDepthStencil, hRasterizer,
                      (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   args.NumRenderTargets = 0;
   args.DSVFormat = DXGI_FORMAT_D32_FLOAT;
   return pipe_create_gfx_pso_args(&args, memory);
}

/* 打开深度范围测试、没有像素着色器、DSV 为 D32_FLOAT 的图形管线状态。参数照
 * pipe_create_gfx_pso_ref，只去掉像素句柄与把 DSVFormat 换成 D32_FLOAT
 * （D12-ADV 的库用例）。 */
static D3D12DDI_HPIPELINESTATE
pipe_create_gfx_pso_depth_bounds(D3D12DDI_HROOTSIGNATURE hRootSignature,
                                 D3D12DDI_HSHADER hVertexShader,
                                 D3D12DDI_HBLENDSTATE hBlend,
                                 D3D12DDI_HDEPTHSTENCILSTATE hDepthStencil,
                                 D3D12DDI_HRASTERIZERSTATE hRasterizer,
                                 D3D12DDI_HPIPELINELIBRARY hLibrary, UINT index,
                                 unsigned char *memory)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE h;
   D3D12DDI_HRTPIPELINESTATE hrt;
   int errors_before = pipe_error_count;

   memset(&args, 0, sizeof(args));
   args.hVertexShader = hVertexShader;
   args.hRootSignature = hRootSignature;
   args.hBlendState = hBlend;
   args.hDepthStencilState = hDepthStencil;
   args.hRasterizerState = hRasterizer;
   args.SampleMask = 0xffffffff;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_D32_FLOAT;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   args.LibraryReference.hLibrary = hLibrary;
   args.LibraryReference.PipelineIndex = index;
   CHECK(d3d12_pipeline_calc_private_size(pipe_device_handle(), &args) ==
            d3d12_pipeline_gfx_private_size(),
         "the depth bounds pipeline state private size is the graphics object");
   memset(memory, 0, 16384);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)0x5678;
   CHECK(d3d12_pipeline_create(pipe_device_handle(), &args, h, hrt) == S_OK,
         "the depth bounds pipeline state is created");
   CHECK(pipe_error_count == errors_before,
         "depth bounds pipeline state creation reported no error");
   return h;
}

/* ---- 库对象 -------------------------------------------------------------- */

/* 按 pfnCalcPrivatePipelineLibrarySize 的回答在堆上给库对象的内存。 */
static void *
library_memory(void)
{
   D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 args;
   SIZE_T size;
   void *memory;

   memset(&args, 0, sizeof(args));
   size = d3d12_pipeline_library_calc_private_size(pipe_device_handle(), &args);
   CHECK(size > 0, "library private size is known");
   memory = malloc(size);
   CHECK(memory != NULL, "library private memory is allocated");
   if (memory != NULL)
      memset(memory, 0, size);
   return memory;
}

static D3D12DDI_HPIPELINELIBRARY
library_handle(void *memory)
{
   D3D12DDI_HPIPELINELIBRARY h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   return h;
}

static HRESULT
library_create(void *memory, const void *data, SIZE_T size,
               D3D12DDI_HPIPELINELIBRARY h)
{
   D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 args;

   memset(&args, 0, sizeof(args));
   args.InitialDataSize = size;
   args.pInitialData = data;
   return d3d12_pipeline_library_create(pipe_device_handle(), &args, h);
}

static const struct d3d12_pipeline_library *
library_view(D3D12DDI_HPIPELINELIBRARY h)
{
   return (const struct d3d12_pipeline_library *)h.pDrvPrivate;
}

/* 序列化一份库：大小取 pfnCalcSerializedLibrarySize，字节写进堆上的缓冲。 */
static unsigned char *
library_serialize(D3D12DDI_HPIPELINELIBRARY h, SIZE_T *out_size)
{
   unsigned char *data;
   SIZE_T size = d3d12_pipeline_library_calc_serialized_size(
      pipe_device_handle(), h);

   *out_size = size;
   CHECK(size > 0, "the serialized library size is known");
   if (size == 0)
      return NULL;
   data = malloc(size);
   CHECK(data != NULL, "the serialized library buffer is allocated");
   if (data == NULL)
      return NULL;
   memset(data, 0xa5, size);
   CHECK(d3d12_pipeline_library_serialize(pipe_device_handle(), h, data) ==
            S_OK,
         "the library serializes");
   return data;
}

/* 一条条目里一个阶段的键与直接序列化该着色器得到的字节相同（真实输入）。 */
static bool
stage_matches_shader(const struct d3d12_pipeline_library_stage_info *stage,
                     const struct d3d12_cache_key *expected_key, void *shader)
{
   struct blob payload;
   bool same;

   blob_init(&payload);
   same = d3d12_cache_key_equal(stage->key, expected_key) &&
          panvk_d3d12_shader_serialize(lib_ldev, (struct panvk_shader *)shader,
                                       &payload) == VK_SUCCESS &&
          payload.size == stage->size &&
          (payload.size == 0 ||
           memcmp(payload.data, stage->data, payload.size) == 0);
   blob_finish(&payload);
   return same;
}

/* 两个着色器对象序列化出的字节是否逐字节相同（相同的二进制与编译结果）。 */
static bool
pipe_shader_bytes_equal(void *a, void *b)
{
   struct blob first, second;
   bool same;

   blob_init(&first);
   blob_init(&second);
   same = a != NULL && b != NULL &&
          panvk_d3d12_shader_serialize(lib_ldev, (struct panvk_shader *)a,
                                       &first) == VK_SUCCESS &&
          panvk_d3d12_shader_serialize(lib_ldev, (struct panvk_shader *)b,
                                       &second) == VK_SUCCESS &&
          first.size == second.size &&
          memcmp(first.data, second.data, first.size) == 0;
   blob_finish(&first);
   blob_finish(&second);
   return same;
}

/* 经后端表绑定一个计算着色器并派发 1x1x1：假 kmod 不执行内核，这一步只证明两份
 * 管线状态交回的着色器都按同一组计数录得进真的命令缓冲（与着色器缓存测试同一替代；
 * 真 GPU 的离屏读回比较在探针 d3d12probe -cache）。 */
static bool
pipe_dispatch(void *shader)
{
   void *pool = NULL;
   void *cmdbuf = NULL;
   HRESULT hr;
   bool ok;

   hr = pipe_backend.cmd->cmd_pool_create(&pipe_dev, &pool);
   if (hr == S_OK)
      hr = pipe_backend.cmd->cmdbuf_acquire(&pipe_dev, pool, NULL, &cmdbuf);
   if (hr == S_OK)
      hr = pipe_backend.cmd->cmd_bind_compute_shader(&pipe_dev, cmdbuf, shader);
   if (hr == S_OK)
      hr = pipe_backend.cmd->cmd_dispatch(&pipe_dev, cmdbuf, 1, 1, 1);
   if (hr == S_OK)
      hr = pipe_backend.cmd->cmdbuf_end(&pipe_dev, cmdbuf);
   ok = hr == S_OK;
   if (pool != NULL)
      pipe_backend.cmd->cmd_pool_destroy(&pipe_dev, pool);
   return ok;
}

/* 两份条目视图逐项相同：下标、阶段数、段组成、各阶段的阶段号、键与序列化字节。 */
static bool
entry_equal(const struct d3d12_pipeline_library_entry_info *a,
            const struct d3d12_pipeline_library_entry_info *b)
{
   unsigned i;

   if (a->pipeline_index != b->pipeline_index ||
       a->stage_count != b->stage_count || a->composition != b->composition ||
       a->variant_count != b->variant_count)
      return false;
   for (i = 0; i < a->stage_count; i++) {
      if (a->stages[i].stage != b->stages[i].stage ||
          !d3d12_cache_key_equal(a->stages[i].key, b->stages[i].key) ||
          a->stages[i].size != b->stages[i].size ||
          (a->stages[i].size != 0 &&
           memcmp(a->stages[i].data, b->stages[i].data, a->stages[i].size) != 0))
         return false;
   }
   return true;
}

/* ---- 1 与 2：存两条、序列化、用这份数据建新库 ------------------------------- */

/* 两个用例之间共用的库与序列化数据（到收尾时一起释放）。 */
static D3D12DDI_HPIPELINELIBRARY library1;
static unsigned char *library1_data;
static SIZE_T library1_size;

static void
case_store_and_reload(D3D12DDI_HPIPELINESTATE compute_pso,
                      D3D12DDI_HPIPELINESTATE gfx_pso)
{
   D3D12DDI_HPIPELINELIBRARY library2;
   void *memory1, *memory2;
   unsigned char *second_copy;
   SIZE_T second_size;
   struct d3d12_pipeline_library_entry_info entry1, entry2;
   struct d3d12_cache_key vertex_key, pixel_key, compute_key;
   void *vertex_shader, *pixel_shader, *compute_shader;
   size_t compute_bytes = 0, vertex_bytes = 0, pixel_bytes = 0;

   printf("  -- case: store a compute and a graphics pipeline, serialize, "
          "reload\n");
   log_begin();
   pipe_error_count = 0;

   memory1 = library_memory();
   if (memory1 == NULL)
      return;
   library1 = library_handle(memory1);
   CHECK(library_create(memory1, NULL, 0, library1) == S_OK,
         "an empty library is created");
   CHECK(d3d12_pipeline_library_entry_count(library_view(library1)) == 0,
         "the empty library has no entry");

   CHECK(d3d12_pipeline_library_add_pipeline_state(
            pipe_device_handle(), library1, compute_pso, 0) == S_OK,
         "the compute pipeline state is stored as PipelineIndex 0");
   CHECK(d3d12_pipeline_library_add_pipeline_state(
            pipe_device_handle(), library1, gfx_pso, 1) == S_OK,
         "the graphics pipeline state is stored as PipelineIndex 1");
   CHECK(d3d12_pipeline_library_entry_count(library_view(library1)) == 2,
         "the library has two entries");
   CHECK(log_contains("pipeline state") && log_contains("stored as "
                                                        "PipelineIndex 0"),
         "the store writes the entry line");
   CHECK(log_times("stored as PipelineIndex") == 1,
         "the first store writes one entry line, the second is verbose only");

   /* 同一个下标再存一次：拒绝，已有条目不变。 */
   CHECK(d3d12_pipeline_library_add_pipeline_state(
            pipe_device_handle(), library1, compute_pso, 0) == E_INVALIDARG,
         "a repeated PipelineIndex is rejected with E_INVALIDARG");
   CHECK(log_contains("PipelineIndex 0 is already in the library"),
         "the repeated PipelineIndex writes its reason");
   CHECK(d3d12_pipeline_library_entry_count(library_view(library1)) == 2,
         "the repeated store leaves the two entries alone");

   /* 序列化两次：大小一致、字节一致。 */
   library1_data = library_serialize(library1, &library1_size);
   if (library1_data == NULL)
      return;
   second_copy = library_serialize(library1, &second_size);
   CHECK(second_copy != NULL && second_size == library1_size &&
            memcmp(library1_data, second_copy, library1_size) == 0,
         "two serializations produce the same bytes");
   free(second_copy);

   /* 用这份数据建新库。 */
   memory2 = library_memory();
   if (memory2 == NULL)
      return;
   library2 = library_handle(memory2);
   CHECK(library_create(memory2, library1_data, library1_size, library2) == S_OK,
         "a new library is created from the serialized data");
   CHECK(d3d12_pipeline_library_entry_count(library_view(library2)) == 2,
         "the new library has the two entries");

   CHECK(d3d12_pipeline_library_get_entry(library_view(library1), 0, &entry1) &&
            d3d12_pipeline_library_get_entry(library_view(library2), 0, &entry2) &&
            entry_equal(&entry1, &entry2),
         "PipelineIndex 0 is the same in both libraries");
   CHECK(d3d12_pipeline_library_get_entry(library_view(library1), 1, &entry1) &&
            d3d12_pipeline_library_get_entry(library_view(library2), 1, &entry2) &&
            entry_equal(&entry1, &entry2),
         "PipelineIndex 1 is the same in both libraries");

   /* 各阶段与管线状态里的真实取值对得上：键取建管线时存下的副本，字节是直接序列化
    * 该着色器得到的字节。 */
   CHECK(d3d12_pipeline_get_cache_key(
            (const struct d3d12_pipeline *)compute_pso.pDrvPrivate,
            &compute_key) &&
            d3d12_pipeline_gfx_get_cache_key(gfx_pso.pDrvPrivate,
                                             D3D12_GFX_SHADER_VERTEX,
                                             &vertex_key) &&
            d3d12_pipeline_gfx_get_cache_key(gfx_pso.pDrvPrivate,
                                             D3D12_GFX_SHADER_PIXEL, &pixel_key),
         "the pipeline states hand out their three cache keys");
   compute_shader = d3d12_pipeline_get_shader(
      (const struct d3d12_pipeline *)compute_pso.pDrvPrivate);
   vertex_shader = d3d12_pipeline_gfx_get_vertex_shader(gfx_pso.pDrvPrivate);
   pixel_shader = d3d12_pipeline_gfx_get_fragment_shader(gfx_pso.pDrvPrivate);
   CHECK(compute_shader != NULL && vertex_shader != NULL && pixel_shader != NULL,
         "the pipeline states hand out their stage shaders");

   CHECK(d3d12_pipeline_library_get_entry(library_view(library1), 0, &entry1) &&
            entry1.stage_count == 1 &&
            entry1.stages[0].stage == D3D12_CACHE_STAGE_NONE &&
            entry1.stages[0].size > 0 &&
            stage_matches_shader(&entry1.stages[0], &compute_key, compute_shader),
         "the compute entry keeps the compute key and the serialized shader");
   compute_bytes = entry1.stage_count > 0 ? entry1.stages[0].size : 0u;
   CHECK(d3d12_pipeline_library_get_entry(library_view(library1), 1, &entry1) &&
            entry1.stage_count == 2 &&
            entry1.stages[0].stage == D3D12_GFX_SHADER_VERTEX &&
            entry1.stages[1].stage == D3D12_GFX_SHADER_PIXEL &&
            entry1.stages[0].size > 0 && entry1.stages[1].size > 0 &&
            stage_matches_shader(&entry1.stages[0], &vertex_key, vertex_shader) &&
            stage_matches_shader(&entry1.stages[1], &pixel_key, pixel_shader),
         "the graphics entry keeps both keys and both serialized shaders");
   vertex_bytes = entry1.stage_count > 0 ? entry1.stages[0].size : 0u;
   pixel_bytes = entry1.stage_count > 1 ? entry1.stages[1].size : 0u;

   CHECK(d3d12_pipeline_library_get_entry(library_view(library2), 0x10, &entry2) ==
            false,
         "an unknown PipelineIndex is not found");

   printf("  info library: %llu serialized bytes, compute shader %llu, vertex "
          "%llu + pixel %llu\n",
          (unsigned long long)library1_size,
          (unsigned long long)compute_bytes,
          (unsigned long long)vertex_bytes,
          (unsigned long long)pixel_bytes);

   d3d12_pipeline_library_destroy(pipe_device_handle(), library2);
   free(memory2);
   CHECK(d3d12_pipeline_library_entry_count(library_view(library2)) == 0,
         "the destroyed library reports no entry");
   d3d12_pipeline_library_destroy(pipe_device_handle(), library2);
   CHECK(log_contains("nothing is released"),
         "destroying a destroyed library writes its reason once");
   log_sink_off();
}

/* ---- 2c：实心填充的条目不能换给线框填充的载入 ---------------------------- */

/* 库里存一条实心填充的图形管线状态（下标 0）。载入时建同一对着色器与状态、只把
 * 光栅化状态换成线框的：两段键都因填充模式不同而不符，写一行键不符的原因，照普通
 * 建管线译与编两段，不换用条目里的二进制。条目里存的仍是实心填充那一条的键。 */
static void
case_library_wireframe(D3D12DDI_HROOTSIGNATURE h_rs, D3D12DDI_HSHADER h_vs,
                       D3D12DDI_HSHADER h_ps, D3D12DDI_HBLENDSTATE h_blend,
                       D3D12DDI_HDEPTHSTENCILSTATE h_ds)
{
   static unsigned char direct_mem[16384];
   static unsigned char load_mem[16384];
   static unsigned char raster_solid_mem[1024];
   static unsigned char raster_wire_mem[1024];
   void *lib_memory;
   D3D12DDI_HPIPELINELIBRARY library;
   D3D12DDI_HPIPELINESTATE direct, load;
   D3D12DDI_HRASTERIZERSTATE h_raster_solid, h_raster_wire;
   struct d3d12_pipeline_library_entry_info entry;
   struct d3d12_cache_key solid_vertex, solid_pixel, wire_vertex, wire_pixel;
   int errors_before = pipe_error_count;

   printf("  -- case: a solid entry is not taken for a wireframe load\n");
   log_begin();
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;

   lib_memory = library_memory();
   if (lib_memory == NULL)
      return;
   library = library_handle(lib_memory);
   CHECK(library_create(lib_memory, NULL, 0, library) == S_OK,
         "an empty library is created for the wireframe case");

   h_raster_solid = pipe_create_rasterizer_state_fill(raster_solid_mem,
                                                     sizeof(raster_solid_mem),
                                                     3);
   h_raster_wire = pipe_create_rasterizer_state_fill(raster_wire_mem,
                                                    sizeof(raster_wire_mem), 2);

   direct = pipe_create_gfx_pso_ref(h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps,
                                    h_blend, h_ds, h_raster_solid,
                                    (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0,
                                    direct_mem);
   CHECK(pipe_gfx_compiles == 1,
         "the solid pipeline state enters the graphics compiler once");
   CHECK(d3d12_pipeline_library_add_pipeline_state(pipe_device_handle(), library,
                                                   direct, 0) == S_OK,
         "the solid pipeline state is stored as PipelineIndex 0");
   CHECK(d3d12_pipeline_gfx_get_cache_key(direct.pDrvPrivate,
                                          D3D12_GFX_SHADER_VERTEX,
                                          &solid_vertex) &&
         d3d12_pipeline_gfx_get_cache_key(direct.pDrvPrivate,
                                          D3D12_GFX_SHADER_PIXEL,
                                          &solid_pixel),
         "the solid pipeline state carries both stage keys");
   CHECK(solid_vertex.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u &&
         solid_pixel.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u,
         "the solid keys record the fill mode as 0");

   load = pipe_create_gfx_pso_ref(h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps,
                                  h_blend, h_ds, h_raster_wire, library, 0,
                                  load_mem);
   CHECK(pipe_gfx_compiles == 2,
         "the wireframe load compiles both stages again");
   CHECK(log_contains("does not match the entry key"),
         "the wireframe load writes the key mismatch reason");
   CHECK(!log_contains("pipeline library hit"),
         "the wireframe load takes no shader from the library");
   CHECK(d3d12_pipeline_gfx_get_cache_key(load.pDrvPrivate,
                                          D3D12_GFX_SHADER_VERTEX, &wire_vertex) &&
         d3d12_pipeline_gfx_get_cache_key(load.pDrvPrivate,
                                          D3D12_GFX_SHADER_PIXEL, &wire_pixel),
         "the loaded pipeline state carries both stage keys");
   CHECK(wire_vertex.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 1u &&
         wire_pixel.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 1u,
         "the wireframe keys record the fill mode as 1");
   CHECK(!d3d12_cache_key_equal(&solid_vertex, &wire_vertex) &&
         !d3d12_cache_key_equal(&solid_pixel, &wire_pixel),
         "the solid and the wireframe pipeline states have different stage "
         "keys");
   CHECK(d3d12_pipeline_library_get_entry(library_view(library), 0, &entry) &&
         entry.stage_count == 2 &&
         d3d12_cache_key_equal(entry.stages[0].key, &solid_vertex) &&
         d3d12_cache_key_equal(entry.stages[1].key, &solid_pixel),
         "the stored entry keeps the solid stage keys");
   CHECK(pipe_error_count == errors_before,
         "the wireframe library case reports no error to the runtime");

   d3d12_pipeline_destroy(pipe_device_handle(), load);
   d3d12_pipeline_destroy(pipe_device_handle(), direct);
   d3d12_pipeline_library_destroy(pipe_device_handle(), library);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster_wire);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster_solid);
   free(lib_memory);
   log_sink_off();
}

/* ---- 2d：深度范围测试补空片元着色器的管线状态不查库 ---------------------- */

/* 库里先存一条只有顶点段的图形管线状态（没有像素着色器、没有深度附件）。再以同一
 * 顶点着色器、DepthBoundsTestEnable=1、DSV 为 D32_FLOAT、没有像素着色器建一条
 * 带该库引用（下标 0）的管线状态：那条条目的顶点键与它相同，但条目里没有空片元
 * 着色器与序言。这条管线状态不换用条目，走新编译路径，交回一份空片元着色器，
 * 摘要按有像素段建成；不写"库命中"行，写一行"没有像素着色器、补序言"的原因。
 * 随后把这条管线状态存进库的下标 1：第 5 版按段存，顶点段加补出的空片元段，
 * 段组成 0x10。 */
static void
case_library_depth_bounds_empty_pixel(D3D12DDI_HROOTSIGNATURE h_rs,
                                      D3D12DDI_HSHADER h_vs,
                                      D3D12DDI_HBLENDSTATE h_blend,
                                      D3D12DDI_HDEPTHSTENCILSTATE h_ds)
{
   static unsigned char entry_mem[16384];
   static unsigned char load_mem[16384];
   static unsigned char raster_mem[1024];
   static unsigned char bounds_ds_mem[1024];
   void *lib_memory;
   D3D12DDI_HPIPELINELIBRARY library;
   D3D12DDI_HPIPELINESTATE entry, load;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   D3D12DDI_HDEPTHSTENCILSTATE h_bounds;
   struct d3d12_pipeline_library_entry_info info;
   struct d3d12_cache_key pixel_key;
   int errors_before = pipe_error_count;

   printf("  -- case: a depth bounds pipeline without a pixel shader does not "
          "take a vertex-only entry\n");
   log_begin();
   pipe_gfx_compiles = 0;

   lib_memory = library_memory();
   if (lib_memory == NULL)
      return;
   library = library_handle(lib_memory);
   CHECK(library_create(lib_memory, NULL, 0, library) == S_OK,
         "an empty library is created for the depth bounds case");
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));
   h_bounds = pipe_create_depth_bounds_state(bounds_ds_mem,
                                            sizeof(bounds_ds_mem));

   entry = pipe_create_gfx_pso(h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_blend, h_ds,
                               h_raster, entry_mem);
   CHECK(pipe_gfx_compiles == 1,
         "the vertex-only pipeline state compiles once");
   CHECK(d3d12_pipeline_library_add_pipeline_state(pipe_device_handle(), library,
                                                   entry, 0) == S_OK,
         "the vertex-only pipeline state is stored as PipelineIndex 0");
   CHECK(d3d12_pipeline_library_get_entry(library_view(library), 0, &info) &&
            info.stage_count == 1 &&
            info.stages[0].stage == D3D12_GFX_SHADER_VERTEX,
         "the entry has the vertex stage only");

   load = pipe_create_gfx_pso_depth_bounds(h_rs, h_vs, h_blend, h_bounds, h_raster,
                                           library, 0, load_mem);
   CHECK(pipe_gfx_compiles == 2,
         "the depth bounds load compiles instead of taking the entry");
   CHECK(!log_contains("pipeline library hit"),
         "the depth bounds load takes no shader from the library");
   CHECK(log_contains("DepthBoundsTestEnable=1 and DSVFormat=40 with no pixel "
                      "shader"),
         "the load writes the empty pixel shader reason");
   CHECK(d3d12_pipeline_gfx_has_pixel(load.pDrvPrivate),
         "the loaded pipeline state has a pixel stage");
   CHECK(d3d12_pipeline_gfx_get_fragment_shader(load.pDrvPrivate) != NULL,
         "the loaded pipeline state carries the empty pixel shader");
   CHECK(!d3d12_pipeline_gfx_get_cache_key(load.pDrvPrivate,
                                           D3D12_GFX_SHADER_PIXEL, &pixel_key),
         "the loaded pipeline state hands out no pixel cache key");

   /* 这条管线状态自己存进库（下标 1）：补出的空片元段与顶点段一起按段存，阶段表
    * 顶点加像素、段组成 0x10，链接块 112 字节，返回 S_OK。 */
   CHECK(d3d12_pipeline_library_add_pipeline_state(pipe_device_handle(), library,
                                                   load, 1) == S_OK,
         "the depth bounds pipeline state is stored as PipelineIndex 1 and S_OK "
         "is returned");
   CHECK(d3d12_pipeline_library_get_entry(library_view(library), 1, &info) &&
            info.stage_count == 2 && info.variant_count == 1 &&
            info.stages[0].stage == D3D12_GFX_SHADER_VERTEX &&
            info.stages[1].stage == D3D12_GFX_SHADER_PIXEL &&
            info.composition ==
               D3D12_PIPELINE_LIBRARY_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL,
         "the depth bounds entry stores the vertex and the synthetic pixel "
         "stage with stage composition 0x10");
   CHECK(info.stages[1].key != NULL &&
            d3d12_cache_read_u64(info.stages[1].key->bytes +
                                 D3D12_CACHE_KEY_OFF_CODE_SIZE) == 0u,
         "the synthetic pixel key records a zero code size");
   CHECK(log_contains("is stored by stage with stage composition 0x10") &&
            log_contains("2 stages (vertex+pixel)") &&
            log_contains("a 112-byte link block"),
         "the store writes the by-stage line with the link block size");
   CHECK(pipe_error_count == errors_before,
         "the depth bounds library case reports no error to the runtime");

   d3d12_pipeline_destroy(pipe_device_handle(), load);
   d3d12_pipeline_destroy(pipe_device_handle(), entry);
   d3d12_pipeline_library_destroy(pipe_device_handle(), library);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_bounds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
   free(lib_memory);
   log_sink_off();
}

/* ---- 3：库头的四项各改一处 ------------------------------------------------ */

/* 用一份已改坏的库数据建库，核建库失败、返回码与原因行的取值。extra 不为 NULL 时
 * 另核原因行含这一段。 */
static void
expect_header_reject_copy(unsigned char *copy, SIZE_T size, const char *check_text,
                          HRESULT expected_hr, const char *code_text,
                          const char *extra, const char *extra2)
{
   void *memory;
   D3D12DDI_HPIPELINELIBRARY h;
   HRESULT hr;

   log_begin();
   memory = library_memory();
   if (memory == NULL)
      return;
   h = library_handle(memory);
   hr = library_create(memory, copy, size, h);
   CHECK(hr == expected_hr, "the mutated header is rejected with the reference "
                            "code");
   CHECK(log_contains("the library header is rejected"),
         "the rejected header writes its reason");
   CHECK(log_contains(check_text), "the reason names the first field that "
                                  "differs");
   CHECK(log_contains(code_text), "the reason carries the reference code");
   CHECK(log_contains("return 0x"), "the reason carries the returned code");
   CHECK(log_contains("data magic") && log_contains("compiler build id") &&
            log_contains("expected version"),
         "the reason carries the values read from the data and the expected "
         "ones");
   if (extra != NULL)
      CHECK(log_contains(extra), "the reason carries the data version");
   if (extra2 != NULL)
      CHECK(log_contains(extra2), "the reason carries the expected version");

   d3d12_pipeline_library_destroy(pipe_device_handle(), h);
   CHECK(log_contains("not a built library"),
         "destroying a library that was not built writes its reason");
   free(memory);
}

static void
expect_header_reject(const unsigned char *data, SIZE_T size, size_t offset,
                     unsigned char delta, const char *check_text,
                     HRESULT expected_hr, const char *code_text)
{
   unsigned char *copy;

   copy = malloc(size);
   if (copy == NULL) {
      CHECK(false, "the mutated library data is allocated");
      return;
   }
   memcpy(copy, data, size);
   copy[offset] ^= delta;
   expect_header_reject_copy(copy, size, check_text, expected_hr, code_text,
                             NULL, NULL);
   free(copy);
}

static void
case_header_mutations(unsigned char *data, SIZE_T size)
{
   printf("  -- case: the four library header fields changed one at a time\n");

   expect_header_reject(data, size, D3D12_CACHE_LIBRARY_HEADER_OFF_MAGIC, 0x01,
                        "magic is not the driver's",
                        EXPECT_DRIVER_VERSION_MISMATCH, "0x887e0002");
   /* 旧库：库头版本 4（上一个版本）的数据整份拒绝，原因行带数据里的 4 与期望的
    * 5。 */
   {
      unsigned char *copy = malloc(size);

      if (copy == NULL) {
         CHECK(false, "the library data for the old version is allocated");
      } else {
         memcpy(copy, data, size);
         d3d12_cache_write_u32(copy + D3D12_CACHE_LIBRARY_HEADER_OFF_VERSION, 4u);
         expect_header_reject_copy(copy, size, "format version differs",
                                   EXPECT_DRIVER_VERSION_MISMATCH, "0x887e0002",
                                   "version 0x00000004",
                                   "expected version 0x00000005");
         free(copy);
      }
   }
   expect_header_reject(data, size, D3D12_CACHE_LIBRARY_HEADER_OFF_BUILD_ID,
                        0x01, "compiler identity differs",
                        EXPECT_DRIVER_VERSION_MISMATCH, "0x887e0002");
   expect_header_reject(data, size, D3D12_CACHE_LIBRARY_HEADER_OFF_GPU_ID, 0x01,
                        "device identity differs", EXPECT_ADAPTER_NOT_FOUND,
                        "0x887e0001");
}

/* ---- 4：第二个条目截断 ---------------------------------------------------- */

static void
case_truncated_entry(unsigned char *data, SIZE_T size)
{
   const size_t header = D3D12_CACHE_LIBRARY_HEADER_BYTES;
   uint64_t first_body;
   size_t truncated;
   unsigned char *copy;
   void *memory;
   D3D12DDI_HPIPELINELIBRARY h;
   struct d3d12_pipeline_library_entry_info entry;

   printf("  -- case: the second entry is truncated\n");
   CHECK(size > header + 8u, "the serialized library has at least two entries");

   /* 第一条的长度前缀之后就是第一条的内容；第二条的长度前缀留着，内容只留 2
    * 字节：条目长度大于剩余字节，按截断处理。 */
   first_body = d3d12_cache_read_u64(data + header);
   truncated = header + 8u + (size_t)first_body + 8u + 2u;
   CHECK(truncated < size, "the truncation sits inside the second entry");

   copy = malloc(truncated);
   if (copy == NULL) {
      CHECK(false, "the truncated library data is allocated");
      return;
   }
   memcpy(copy, data, truncated);

   log_begin();
   memory = library_memory();
   if (memory == NULL) {
      free(copy);
      return;
   }
   h = library_handle(memory);
   CHECK(library_create(memory, copy, truncated, h) == S_OK,
         "a library with a truncated entry is still created");
   CHECK(d3d12_pipeline_library_entry_count(library_view(h)) == 1,
         "only the first entry is kept");
   CHECK(d3d12_pipeline_library_get_entry(library_view(h), 0, &entry) &&
            entry.stage_count == 1 &&
            entry.stages[0].stage == D3D12_CACHE_STAGE_NONE,
         "the first entry is the intact one");
   CHECK(log_contains("entry 1 is truncated") &&
            log_contains("the length prefix says"),
         "the truncated entry writes its reason with the two lengths");

   free(copy);
   d3d12_pipeline_library_destroy(pipe_device_handle(), h);
   free(memory);
}

/* ---- 4b：两段条目的第二段损坏（保留字非 0） --------------------------------- */

/* 条目格式的段宽照 d3d12_pipeline_library.h 的"序列化格式"一节：
 *   条目 = 8 字节长度前缀（u64）+ 内容
 *   内容 = 4 字节 PipelineIndex + 4 字节阶段数 + 4 字节段组成 + 各阶段
 *   阶段 = 4 字节阶段号 + 4 字节保留 + 8 字节序列化字节数 + 键 + 序列化字节
 * 本用例改的是第二条（图形）条目里第二个阶段（像素）的保留字：第一段读成功之后
 * 第二段才失败，已解析的第一段缓冲必须被交回（阶段数在范围校验后就记进
 * 条目）。 */
#define TEST_ENTRY_LENGTH_BYTES 8u
#define TEST_BODY_FIXED_BYTES 24u
#define TEST_BODY_OFF_VARIANT_COUNT 12u
#define TEST_BODY_OFF_CHECKSUM 16u
#define TEST_STAGE_OFF_STAGE 0u
#define TEST_STAGE_OFF_RESERVED 4u
#define TEST_STAGE_OFF_PAYLOAD_LENGTH 8u
#define TEST_STAGE_VARIANT0_FIXED_BYTES (16u + D3D12_CACHE_KEY_BYTES)
#define TEST_STAGE_VARIANT_FIXED_BYTES 16u

/* 定义在后面（第 5 版条目用例那一节）：改完条目内容后重算校验和。 */
static void
test_entry_checksum(unsigned char *data, size_t body_off, size_t body_size);

static void
case_corrupt_second_stage(unsigned char *data, SIZE_T size)
{
   const size_t header = D3D12_CACHE_LIBRARY_HEADER_BYTES;
   uint64_t first_body, second_body, stage0_size;
   size_t second, body_off, stage0_off, stage1_off;
   unsigned char *copy;
   void *memory;
   D3D12DDI_HPIPELINELIBRARY h;
   struct d3d12_pipeline_library_entry_info original, entry;

   printf("  -- case: the second stage of the graphics entry is corrupt\n");
   CHECK(size > header + TEST_ENTRY_LENGTH_BYTES,
         "the serialized library has at least two entries");

   /* 第二条条目的起点：跳过第一条的长度前缀与内容。 */
   first_body = d3d12_cache_read_u64(data + header);
   second = header + TEST_ENTRY_LENGTH_BYTES + (size_t)first_body;
   CHECK(second + TEST_ENTRY_LENGTH_BYTES <= size,
         "the second entry starts inside the data");
   second_body = d3d12_cache_read_u64(data + second);
   body_off = second + TEST_ENTRY_LENGTH_BYTES;
   stage0_off = body_off + TEST_BODY_FIXED_BYTES;
   stage0_size = TEST_STAGE_VARIANT0_FIXED_BYTES +
                 d3d12_cache_read_u64(
                    data + stage0_off + TEST_STAGE_OFF_PAYLOAD_LENGTH);
   stage1_off = stage0_off + (size_t)stage0_size;
   CHECK(TEST_BODY_FIXED_BYTES + stage0_size +
            TEST_STAGE_VARIANT0_FIXED_BYTES <= second_body,
         "the second stage fits into the second entry");
   CHECK(stage1_off + TEST_STAGE_VARIANT0_FIXED_BYTES <= size,
         "the second stage fits into the data");

   copy = malloc(size);
   if (copy == NULL) {
      CHECK(false, "the corrupt library data is allocated");
      return;
   }
   memcpy(copy, data, size);
   /* 保留字的低字节改成 1：两段条目里第一段已经读成功，第二段在这里失败。 */
   copy[stage1_off + TEST_STAGE_OFF_RESERVED] = 1;
   /* 改的是第二条的内容，按它重算校验和：否则第 5 步先按"entry checksum"丢弃，
    * 读不到保留字。 */
   test_entry_checksum(copy, body_off, (size_t)second_body);

   log_begin();
   memory = library_memory();
   if (memory == NULL) {
      free(copy);
      return;
   }
   h = library_handle(memory);
   CHECK(library_create(memory, copy, size, h) == S_OK,
         "a library with a corrupt graphics entry is still created");
   CHECK(d3d12_pipeline_library_entry_count(library_view(h)) == 1,
         "only the compute entry is kept");
   CHECK(log_contains("carries 1 in the reserved word") &&
            log_contains("expected 0"),
         "the corrupt stage writes its reason with the value and the expected "
         "one");
   CHECK(log_contains("entry 1 is dropped"),
         "the dropped entry writes one reason line");

   /* 剩下的一条与原来的第一条逐项相同：损坏的条目没有把别的条目带坏。 */
   CHECK(d3d12_pipeline_library_get_entry(library_view(library1), 0, &original) &&
            d3d12_pipeline_library_get_entry(library_view(h), 0, &entry) &&
            entry_equal(&original, &entry),
         "the kept entry is the same as the one in the original library");

   free(copy);
   d3d12_pipeline_library_destroy(pipe_device_handle(), h);
   free(memory);
}

/* ---- 5：建管线时从库取条目 --------------------------------- */

/* 计算管线带 LibraryReference 指向库里的下标 0（第 1 行建的库）：键与本管线
 * 相同，编译入口一次也不进；两份管线状态交回的着色器序列化字节相同，两份都经真
 * 后端绑定并派发 1x1x1（与着色器缓存测试的替代相同；真 GPU 读回在探针 d3d12probe -cache）。 */
static void
case_library_compute_hit(D3D12DDI_HROOTSIGNATURE h_rs, D3D12DDI_HSHADER h_shader,
                         D3D12DDI_HPIPELINESTATE direct)
{
   static unsigned char memory[8192];
   D3D12DDI_HPIPELINESTATE hit;
   struct d3d12_pipeline_info direct_info, hit_info;
   struct d3d12_cache_key direct_key, hit_key;
   void *direct_shader, *hit_shader;
   int errors_before = pipe_error_count;

   printf("  -- case: a compute pipeline state built from the library (hit)\n");
   log_begin();
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;

   hit = pipe_create_compute_pso_ref(h_rs, h_shader, library1, 0, memory);
   CHECK(pipe_compute_compiles == 0,
         "the library hit does not enter the compute compiler");
   CHECK(log_contains("pipeline library hit: stage compute key "),
         "the library hit writes its line");
   CHECK(!log_contains("pipeline library: "),
         "the library hit writes no fallback reason");

   CHECK(d3d12_pipeline_get_info((const struct d3d12_pipeline *)direct.pDrvPrivate,
                                 &direct_info) &&
            d3d12_pipeline_get_info((const struct d3d12_pipeline *)hit.pDrvPrivate,
                                    &hit_info),
         "both compute pipeline states report their summary");
   CHECK(hit_info.workgroup[0] == direct_info.workgroup[0] &&
            hit_info.workgroup[1] == direct_info.workgroup[1] &&
            hit_info.workgroup[2] == direct_info.workgroup[2] &&
            hit_info.shared_size == direct_info.shared_size &&
            hit_info.binary_size == direct_info.binary_size &&
            hit_info.push_constant_dwords == direct_info.push_constant_dwords,
         "the library summary matches the direct one");
   CHECK(d3d12_pipeline_get_cache_key(
            (const struct d3d12_pipeline *)direct.pDrvPrivate, &direct_key) &&
            d3d12_pipeline_get_cache_key(
               (const struct d3d12_pipeline *)hit.pDrvPrivate, &hit_key) &&
            d3d12_cache_key_equal(&direct_key, &hit_key),
         "the library pipeline state keeps the same cache key");
   direct_shader = d3d12_pipeline_get_shader(
      (const struct d3d12_pipeline *)direct.pDrvPrivate);
   hit_shader = d3d12_pipeline_get_shader(
      (const struct d3d12_pipeline *)hit.pDrvPrivate);
   CHECK(pipe_shader_bytes_equal(direct_shader, hit_shader),
         "the direct and the library shader serialize to the same bytes");
   CHECK(pipe_dispatch(direct_shader) && pipe_dispatch(hit_shader),
         "both shaders bind and dispatch the same 1x1x1 work through the "
         "backend command buffer");
   CHECK(pipe_error_count == errors_before,
         "the library hit reports no error to the runtime");

   d3d12_pipeline_destroy(pipe_device_handle(), hit);
   log_sink_off();
}

/* 计算管线带一个库里没有的下标：写一行原因（库句柄、下标、哪一段、键前 8 字节），
 * 照普通建管线编译一次，管线状态建成。 */
static void
case_library_compute_missing(D3D12DDI_HROOTSIGNATURE h_rs,
                             D3D12DDI_HSHADER h_shader)
{
   static unsigned char memory[8192];
   D3D12DDI_HPIPELINESTATE pso;
   int errors_before = pipe_error_count;

   printf("  -- case: a compute pipeline state with an unknown library index\n");
   log_begin();
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;

   pso = pipe_create_compute_pso_ref(h_rs, h_shader, library1, 0x10u, memory);
   CHECK(pipe_compute_compiles == 1,
         "the unknown library index falls back to the compiler once");
   CHECK(log_contains("PipelineIndex=16 has no entry"),
         "the missing entry writes its reason with the index");
   CHECK(log_contains("stage compute key "),
         "the missing entry writes the stage and the key prefix");
   CHECK(!log_contains("pipeline library hit"),
         "the missing entry is not reported as a hit");
   CHECK(pipe_error_count == errors_before,
         "the fallback reports no error to the runtime");

   d3d12_pipeline_destroy(pipe_device_handle(), pso);
   log_sink_off();
}

/* 图形管线带顶层 LibraryReference 指向库里的下标 1（一条含顶点与像素两段）：两段
 * 的键都与本管线相同，两个编译入口一次也不进；两段的着色器序列化字节与直接建的
 * 那份相同。 */
static void
case_library_gfx_hit(D3D12DDI_HROOTSIGNATURE h_rs, D3D12DDI_HSHADER h_vs,
                     D3D12DDI_HSHADER h_ps, D3D12DDI_HBLENDSTATE h_blend,
                     D3D12DDI_HDEPTHSTENCILSTATE h_ds,
                     D3D12DDI_HRASTERIZERSTATE h_raster,
                     D3D12DDI_HPIPELINESTATE direct)
{
   static unsigned char memory[16384];
   D3D12DDI_HPIPELINESTATE hit;
   void *direct_vs, *direct_ps, *hit_vs, *hit_ps;
   int errors_before = pipe_error_count;

   printf("  -- case: a graphics pipeline state built from the library (hit)\n");
   log_begin();
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;

   hit = pipe_create_gfx_pso_ref(h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps,
                                 h_blend, h_ds, h_raster, library1, 1, memory);
   CHECK(pipe_gfx_compiles == 0,
         "the library hit does not enter the graphics compiler");
   CHECK(log_contains("pipeline library hit: stage vertex key ") &&
            log_contains("stage pixel key "),
         "the graphics library hit writes both stage keys");
   CHECK(!log_contains("pipeline library: "),
         "the graphics library hit writes no fallback reason");

   direct_vs = d3d12_pipeline_gfx_get_vertex_shader(direct.pDrvPrivate);
   direct_ps = d3d12_pipeline_gfx_get_fragment_shader(direct.pDrvPrivate);
   hit_vs = d3d12_pipeline_gfx_get_vertex_shader(hit.pDrvPrivate);
   hit_ps = d3d12_pipeline_gfx_get_fragment_shader(hit.pDrvPrivate);
   CHECK(pipe_shader_bytes_equal(direct_vs, hit_vs),
         "the direct and the library vertex shaders serialize to the same "
         "bytes");
   CHECK(pipe_shader_bytes_equal(direct_ps, hit_ps),
         "the direct and the library pixel shaders serialize to the same bytes");
   CHECK(pipe_error_count == errors_before,
         "the graphics library hit reports no error to the runtime");

   d3d12_pipeline_destroy(pipe_device_handle(), hit);
   log_sink_off();
}

/* ---- 2b：按段存取的管线状态与第 5 版链接块 -------------------------------- */

/* 期望的链接块字节：布局与各用例的十六进制取自期望值脚本的输出（第 5 版链接块与
 * 条目长度两节）。gs_tri、tess_patch_consts 与 so_vs_position 用于按段存入的条目，
 * gs_patch3 与 tess_fxc 用于管线状态一侧的链接记录。第 5 版固定部分 112 字节，前
 * 68 字节只有长度字段与第 4 版不同，68～111 是视图实例化段（这几例全 0）。 */
static const unsigned char cpso_link_gs_tri[112] = {
   0x70, 0, 0, 0, 0x03, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static const unsigned char cpso_link_gs_patch3[112] = {
   0x70, 0, 0, 0, 0x04, 0, 0, 0, 0x03, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static const unsigned char cpso_link_tess_patch_consts[112] = {
   0x70, 0, 0, 0, 0x04, 0, 0, 0, 0, 0, 0, 0, 0x03, 0, 0, 0,
   0x03, 0, 0, 0, 0x01, 0, 0, 0, 0x01, 0, 0, 0, 0x03, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static const unsigned char cpso_link_tess_fxc[112] = {
   0x70, 0, 0, 0, 0x04, 0, 0, 0, 0, 0, 0, 0, 0x04, 0, 0, 0,
   0x04, 0, 0, 0, 0x02, 0, 0, 0, 0x01, 0, 0, 0, 0x03, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static const unsigned char cpso_link_so_vs_position[124] = {
   0x7c, 0, 0, 0, 0x03, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0x01, 0, 0, 0, 0, 0, 0, 0, 0x01, 0, 0, 0, 0x10, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   /* 表项从 112 起的一项：offset 0、index 0、buffer 0、stream 0、target 1
    * （POSITION）、first_component 0、count 4、保留 0。 */
   0, 0, 0, 0, 0, 0, 0, 0, 0x01, 0, 0x04, 0,
};

/* 第 5 版链接块的期望字节（112 字节固定部分）：视图实例化、网格与补空片元段三种
 * 形状，取自期望值脚本输出的"第 5 版链接块"一节。vinst_mask 的 68～111 字节是
 * 视图数 2、掩码标志 1、层掩码 0x3、视图号表 0x4、写视口号 1、层号 0/1/0/0；
 * 网格的拓扑类型写 0，补空片元段的拓扑类型是三角形的 3。 */
static const unsigned char cpso_link_v5_vinst_mask[112] = {
   0x70, 0, 0, 0, 0x03, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0x02, 0, 0, 0, 0x01, 0, 0, 0, 0, 0, 0, 0,
   0x03, 0, 0, 0, 0x04, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static const unsigned char cpso_link_v5_ms_tri[112] = {
   0x70, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static const unsigned char cpso_link_v5_as_ms[112] = {
   0x70, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static const unsigned char cpso_link_v5_dbt_occlusion[112] = {
   0x70, 0, 0, 0, 0x03, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

/* 库数据里一条多段条目的链接块起点：库头 72 字节 + 条目长度前缀 8 字节 + 条目的
 * 固定部分（PipelineIndex、阶段数、段组成、变体数与校验和）24 字节。用例各建一份
 * 只有一个条目的库。 */
#define TEST_LINK_OFFSET (D3D12_CACHE_LIBRARY_HEADER_BYTES + 8u + 24u)

static const unsigned char cpso_link_v5_vinst_two[112] = {
   0x70, 0, 0, 0, 0x03, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   /* 64～67 剔除距离个数 0；68 视图数 2；72 掩码标志 0；76 逐视图展开 0。 */
   0, 0, 0, 0, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   /* 80 层掩码 0x3；84 视图号表 0x4；88 视口表 0；92 写视口号 0。 */
   0x03, 0, 0, 0, 0x04, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   /* 96～111 四个层号 0、1、0、0。 */
   0, 0, 0, 0, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

/* 第 5 版的视图实例化条目按段存（视图实例化按份）：条目存全部各段的键与字节、
 * 一块 112 字节的链接块与变体数。本用例只有一个变体（不带掩码标志，编一份）。
 *   - 存入返回 S_OK，条目 2 段（顶点、像素）、段组成 0x8、变体数 1，写一行
 *     "is stored by stage" 的行（含变体数）；
 *   - 序列化后重建的库保留这一条，各段字节逐字节相同；
 *   - 按 store 描述载入：第 5 版按段换用，命中、编译 0 次；
 *   - 按 load 描述载入（没有视图实例化）：段组成与条目的不同，仍然编译一次、返回
 *     S_OK，写一行段组成不符的原因。 */
static void
case_library_not_cacheable(const char *what, unsigned expect,
                           unsigned expect_variants,
                           const unsigned char *want_link, unsigned link_size,
                           D3D12DDIARG_CREATE_PIPELINE_STATE_0099 store,
                           D3D12DDIARG_CREATE_PIPELINE_STATE_0099 load)
{
   static unsigned char direct_mem[16384];
   static unsigned char same_mem[16384];
   static unsigned char load_mem[16384];
   void *lib_memory, *copy_memory;
   D3D12DDI_HPIPELINELIBRARY library, copy;
   D3D12DDI_HPIPELINESTATE direct, same, loaded;
   struct d3d12_pipeline_library_entry_info entry, rebuilt;
   struct d3d12_cache_key direct_key, load_key;
   unsigned char link_bytes[D3D12_CACHE_LINK_V5_FIXED_BYTES +
                            D3D12_CACHE_LINK_ITEM_BYTES *
                               D3D12_CACHE_LINK_MAX_ITEMS];
   unsigned char *data;
   SIZE_T size = 0;
   char line[128];
   int errors_before = pipe_error_count;

   printf("  -- case: a pipeline state with %s is stored by stage\n", what);
   log_begin();
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;

   lib_memory = library_memory();
   if (lib_memory == NULL)
      return;
   library = library_handle(lib_memory);
   CHECK(library_create(lib_memory, NULL, 0, library) == S_OK,
         "an empty library is created for the stage composition case");

   direct = pipe_create_gfx_pso_args(&store, direct_mem);
   CHECK(pipe_gfx_compiles == expect_variants,
         "the stored pipeline state enters the graphics compiler once per "
         "variant");
   CHECK(d3d12_pipeline_library_add_pipeline_state(pipe_device_handle(), library,
                                                   direct, 0) == S_OK,
         "the pipeline state is stored as PipelineIndex 0 and S_OK is returned");
   snprintf(line, sizeof(line),
            "is stored by stage with stage composition 0x%x", expect);
   CHECK(log_contains(line),
         "the store writes the by-stage line with the stage composition");
   CHECK(d3d12_pipeline_library_get_entry(library_view(library), 0, &entry) &&
            entry.stage_count == 2 && entry.composition == expect &&
            entry.variant_count == expect_variants &&
            entry.stages[0].stage == D3D12_GFX_SHADER_VERTEX &&
            entry.stages[1].stage == D3D12_GFX_SHADER_PIXEL,
         "the entry stores the vertex and pixel stages with the variant count");
   CHECK(entry.link != NULL &&
            link_size <= sizeof(link_bytes) &&
            d3d12_cache_link_write_v5(entry.link, link_bytes,
                                      sizeof(link_bytes)) == link_size &&
            memcmp(link_bytes, want_link, link_size) == 0,
         "the entry carries the version 5 link block of calc_expect.out "
         "section 3");

   /* 条目经序列化与建库保留下来，各段与变体逐项相同。 */
   data = library_serialize(library, &size);
   copy_memory = library_memory();
   if (data != NULL && copy_memory != NULL) {
      copy = library_handle(copy_memory);
      CHECK(library_create(copy_memory, data, size, copy) == S_OK &&
               d3d12_pipeline_library_entry_count(library_view(copy)) == 1 &&
               d3d12_pipeline_library_get_entry(library_view(copy), 0,
                                                &rebuilt) &&
               entry_equal(&entry, &rebuilt),
            "the entry is kept by a library built from the serialized data");
      d3d12_pipeline_library_destroy(pipe_device_handle(), copy);
   }
   free(copy_memory);
   free(data);

   /* 按存入时的描述载入：第 5 版按段换用，命中、编译 0 次。 */
   store.LibraryReference.hLibrary = library;
   store.LibraryReference.PipelineIndex = 0;
   same = pipe_create_gfx_pso_args(&store, same_mem);
   CHECK(pipe_gfx_compiles == expect_variants,
         "the load with the stored description takes the entry without "
         "entering the compiler");
   CHECK(log_contains("pipeline library hit: stage composition 0x8") &&
            log_contains("variant(s)"),
         "the load with the stored description writes the hit line with the "
         "variant count");

   /* 按没有视图实例化的描述载入：条目记的段组成与请求方的不同，仍然编译。
    * 上一次载入命中的行留在收集里，这里清空再判这一条的原因行与没有命中。 */
   log_begin();
   load.LibraryReference.hLibrary = library;
   load.LibraryReference.PipelineIndex = 0;
   loaded = pipe_create_gfx_pso_args(&load, load_mem);
   CHECK(pipe_gfx_compiles == expect_variants + 1,
         "the load without view instancing compiles once (one more compile)");
   CHECK(log_contains("stage composition differs"),
         "the load writes the stage composition mismatch reason");
   CHECK(!log_contains("pipeline library hit"),
         "the load without view instancing takes no shader from the library");
   CHECK(d3d12_pipeline_gfx_get_cache_key(direct.pDrvPrivate,
                                          D3D12_GFX_SHADER_VERTEX,
                                          &direct_key) &&
            d3d12_pipeline_gfx_get_cache_key(loaded.pDrvPrivate,
                                             D3D12_GFX_SHADER_VERTEX,
                                             &load_key) &&
            d3d12_cache_key_equal(&direct_key, &load_key),
         "the two vertex keys are the same, so only the stage composition "
         "keeps the load from taking the stored vertex stage");
   CHECK(pipe_error_count == errors_before,
         "the stage composition case reports no error to the runtime");

   d3d12_pipeline_destroy(pipe_device_handle(), loaded);
   d3d12_pipeline_destroy(pipe_device_handle(), same);
   d3d12_pipeline_destroy(pipe_device_handle(), direct);
   d3d12_pipeline_library_destroy(pipe_device_handle(), library);
   free(lib_memory);
   log_sink_off();
}

/* 一条能按段存取的多段图形管线状态（带几何段、外壳与域段或流输出）：存入、核条目
 * （阶段数、段组成、阶段表与序列化数据里的链接块字节），再序列化后建新库、重新
 * 序列化，两份数据逐字节相同。返回的序列化数据归调用方释放，读校验用例按下一节
 * 写入坏值再建库。 */
static unsigned char *
case_library_stores_stages(const char *what,
                           D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                           unsigned expect_stages, unsigned expect_composition,
                           const unsigned *stage_table,
                           const unsigned char *want_link, unsigned link_size,
                           SIZE_T *out_size)
{
   static unsigned char store_mem[32768];
   void *lib_memory, *copy_memory = NULL;
   D3D12DDI_HPIPELINELIBRARY library, copy;
   D3D12DDI_HPIPELINESTATE pso;
   struct d3d12_pipeline_library_entry_info entry, rebuilt;
   unsigned char *first, *second;
   unsigned char link_bytes[D3D12_CACHE_LINK_V5_FIXED_BYTES +
                            D3D12_CACHE_LINK_ITEM_BYTES *
                               D3D12_CACHE_LINK_MAX_ITEMS];
   SIZE_T first_size = 0, second_size = 0;
   char line[128];
   unsigned i;

   *out_size = 0;
   printf("  -- case: a pipeline state with %s is stored by stage\n", what);
   log_begin();
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;

   lib_memory = library_memory();
   if (lib_memory == NULL)
      return NULL;
   library = library_handle(lib_memory);
   CHECK(library_create(lib_memory, NULL, 0, library) == S_OK,
         "an empty library is created for the stage storing case");

   pso = pipe_create_gfx_pso_args(args, store_mem);
   CHECK(pipe_gfx_compiles == 1,
         "the stored pipeline state enters the graphics compiler once");
   CHECK(d3d12_pipeline_library_add_pipeline_state(pipe_device_handle(), library,
                                                   pso, 0) == S_OK,
         "the multi stage pipeline state is stored and S_OK is returned");
   snprintf(line, sizeof(line),
            "is stored by stage with stage composition 0x%x", expect_composition);
   CHECK(log_contains(line),
         "the store writes the by-stage line with the stage composition");
   snprintf(line, sizeof(line), "a %u-byte link block", link_size);
   CHECK(log_contains(line), "the store line names the link block size");
   CHECK(d3d12_pipeline_library_get_entry(library_view(library), 0, &entry) &&
            entry.stage_count == expect_stages &&
            entry.composition == expect_composition,
         "the entry stores the stages with the expected stage composition");
   for (i = 0; i < expect_stages && i < D3D12_PIPELINE_LIBRARY_MAX_STAGES; i++)
      CHECK(entry.stages[i].stage == stage_table[i],
            "the stage table matches calc_expect.out section 1");
   CHECK(entry.composition != 0u && entry.link != NULL &&
            d3d12_cache_link_write_v5(entry.link, link_bytes,
                                      sizeof(link_bytes)) == link_size &&
            memcmp(link_bytes, want_link, link_size) == 0,
         "the entry hands out the version 5 link block as a read-only view");

   first = library_serialize(library, &first_size);
   CHECK(first != NULL && first_size >= TEST_LINK_OFFSET + link_size &&
            memcmp(first + TEST_LINK_OFFSET, want_link, link_size) == 0,
         "the link block in the serialized data matches calc_expect.out section "
         "3");

   if (first != NULL) {
      copy_memory = library_memory();
      if (copy_memory != NULL) {
         copy = library_handle(copy_memory);
         CHECK(library_create(copy_memory, first, first_size, copy) == S_OK &&
                  d3d12_pipeline_library_entry_count(library_view(copy)) == 1 &&
                  d3d12_pipeline_library_get_entry(library_view(copy), 0,
                                                   &rebuilt) &&
                  entry_equal(&entry, &rebuilt),
               "a library built from the serialized data keeps the entry");
         second = library_serialize(copy, &second_size);
         CHECK(second != NULL && first_size == second_size &&
                  memcmp(first, second, first_size) == 0,
               "the serialized data of the rebuilt library is byte identical");
         free(second);
         d3d12_pipeline_library_destroy(pipe_device_handle(), copy);
      }
      free(copy_memory);
   }

   d3d12_pipeline_destroy(pipe_device_handle(), pso);
   d3d12_pipeline_library_destroy(pipe_device_handle(), library);
   free(lib_memory);
   *out_size = first_size;
   return first;
}

/* 改完条目内容之后重算第 5 版的条目校验和并写回：单测改字节时先改值、再按新内容
 * 算一遍，否则会先撞上"entry checksum"，测不到要测的那一处。body_off 是内容在库
 * 数据里的起点，body_size 是长度前缀声明的字节数。 */
static void
test_entry_checksum(unsigned char *data, size_t body_off, size_t body_size)
{
   d3d12_cache_write_u64(data + body_off + TEST_BODY_OFF_CHECKSUM,
                         d3d12_cache_link_entry_checksum(data + body_off,
                                                          body_size));
}

/* 一条库数据里第 entry 条（0 起）的长度前缀位置：前几条的长度前缀与内容累加。 */
static size_t
test_entry_offset(const unsigned char *data, unsigned entry)
{
   size_t pos = D3D12_CACHE_LIBRARY_HEADER_BYTES;
   unsigned i;

   for (i = 0; i < entry; i++)
      pos += 8u + (size_t)d3d12_cache_read_u64(data + pos);
   return pos;
}

/* 用一份已经改坏的库数据建库：这一条被丢弃，写一行原因，原因里有 expect 字段名
 * （按参数推得）。数据归调用方，本函数只读。 */
static void
library_expect_link_dropped(const unsigned char *data, SIZE_T size,
                            const char *expect, const char *what)
{
   void *memory;
   D3D12DDI_HPIPELINELIBRARY h;

   printf("  -- case: %s\n", what);
   log_begin();
   memory = library_memory();
   if (memory == NULL)
      return;
   h = library_handle(memory);
   CHECK(library_create(memory, data, size, h) == S_OK,
         "the library is still created");
   CHECK(d3d12_pipeline_library_entry_count(library_view(h)) == 0,
         "the entry with the bad link field is dropped");
   CHECK(log_contains("entry 0 is dropped") && log_contains(expect),
         "the dropped entry writes the link field name");
   d3d12_pipeline_library_destroy(pipe_device_handle(), h);
   free(memory);
}

/* 复制一份库数据、把链接块里 offset 处的 32 位字写成 value，重算校验和，再按
 * 上一条核。 */
static void
case_link_word(const unsigned char *data, SIZE_T size, unsigned offset,
               uint32_t value, const char *expect, const char *what)
{
   const size_t body_off = D3D12_CACHE_LIBRARY_HEADER_BYTES + 8u;
   const size_t body_size = (size_t)d3d12_cache_read_u64(
      data + D3D12_CACHE_LIBRARY_HEADER_BYTES);
   unsigned char *copy;

   if (size < TEST_LINK_OFFSET + offset + 4u || body_size < 24u) {
      CHECK(false, "the library data holds the link word to change");
      return;
   }
   copy = malloc(size);
   if (copy == NULL) {
      CHECK(false, "the library data copy is allocated");
      return;
   }
   memcpy(copy, data, size);
   d3d12_cache_write_u32(copy + TEST_LINK_OFFSET + offset, value);
   test_entry_checksum(copy, body_off, body_size);
   library_expect_link_dropped(copy, size, expect, what);
   free(copy);
}

/* 同上，改一处链接块里的字、重算校验和，条目应被保留（第 5 版接受顶点管线的
 * 拓扑类型 UNDEFINED）。 */
static void
case_link_word_kept(const unsigned char *data, SIZE_T size, unsigned offset,
                    uint32_t value, const char *what)
{
   const size_t body_off = D3D12_CACHE_LIBRARY_HEADER_BYTES + 8u;
   const size_t body_size = (size_t)d3d12_cache_read_u64(
      data + D3D12_CACHE_LIBRARY_HEADER_BYTES);
   unsigned char *copy;
   void *memory;
   D3D12DDI_HPIPELINELIBRARY h;

   printf("  -- case: %s\n", what);
   copy = malloc(size);
   if (copy == NULL) {
      CHECK(false, "the library data copy is allocated");
      return;
   }
   memcpy(copy, data, size);
   d3d12_cache_write_u32(copy + TEST_LINK_OFFSET + offset, value);
   test_entry_checksum(copy, body_off, body_size);

   log_begin();
   memory = library_memory();
   if (memory == NULL) {
      free(copy);
      return;
   }
   h = library_handle(memory);
   CHECK(library_create(memory, copy, size, h) == S_OK &&
            d3d12_pipeline_library_entry_count(library_view(h)) == 1,
         "the entry with the accepted topology type is kept");
   d3d12_pipeline_library_destroy(pipe_device_handle(), h);
   free(memory);
   free(copy);
}

/* 同上，改的是链接块里的一个字节（流输出表项的字段）。 */
static void
case_link_byte(const unsigned char *data, SIZE_T size, unsigned offset,
               uint8_t value, const char *expect, const char *what)
{
   const size_t body_off = D3D12_CACHE_LIBRARY_HEADER_BYTES + 8u;
   const size_t body_size = (size_t)d3d12_cache_read_u64(
      data + D3D12_CACHE_LIBRARY_HEADER_BYTES);
   unsigned char *copy;

   if (size <= TEST_LINK_OFFSET + offset || body_size < 24u) {
      CHECK(false, "the library data holds the link byte to change");
      return;
   }
   copy = malloc(size);
   if (copy == NULL) {
      CHECK(false, "the library data copy is allocated");
      return;
   }
   memcpy(copy, data, size);
   copy[TEST_LINK_OFFSET + offset] = value;
   test_entry_checksum(copy, body_off, body_size);
   library_expect_link_dropped(copy, size, expect, what);
   free(copy);
}

/* 同上，同时改链接块里的两个 32 位字：裁剪与剔除距离个数。两个取值都接近
 * UINT32_MAX 时 32 位之和会回绕到上限以内，读校验按两项各自的上限拒绝，原因行除
 * 字段名外写出这两个取值。 */
static void
case_link_clip_cull(const unsigned char *data, SIZE_T size)
{
   const size_t body_off = D3D12_CACHE_LIBRARY_HEADER_BYTES + 8u;
   const size_t body_size = (size_t)d3d12_cache_read_u64(
      data + D3D12_CACHE_LIBRARY_HEADER_BYTES);
   unsigned char *copy;
   void *memory;
   D3D12DDI_HPIPELINELIBRARY h;

   printf("  -- case: the clip and cull distance counts wrap to one\n");
   if (size < TEST_LINK_OFFSET + D3D12_CACHE_LINK_OFF_CULL_COUNT + 4u ||
       body_size < 24u) {
      CHECK(false, "the library data holds the clip and cull counts to change");
      return;
   }
   copy = malloc(size);
   if (copy == NULL) {
      CHECK(false, "the library data copy is allocated");
      return;
   }
   memcpy(copy, data, size);
   d3d12_cache_write_u32(
      copy + TEST_LINK_OFFSET + D3D12_CACHE_LINK_OFF_CLIP_COUNT, 0xFFFFFFFFu);
   d3d12_cache_write_u32(
      copy + TEST_LINK_OFFSET + D3D12_CACHE_LINK_OFF_CULL_COUNT, 2u);
   test_entry_checksum(copy, body_off, body_size);

   log_begin();
   memory = library_memory();
   if (memory == NULL) {
      free(copy);
      return;
   }
   h = library_handle(memory);
   CHECK(library_create(memory, copy, size, h) == S_OK,
         "the library is still created");
   CHECK(d3d12_pipeline_library_entry_count(library_view(h)) == 0,
         "the entry with the wrapped clip and cull counts is dropped");
   CHECK(log_contains("entry 0 is dropped (PipelineIndex 0 link block is "
                      "rejected: clip and cull count"),
         "the dropped entry names the clip and cull count field");
   CHECK(log_contains("4294967295 clip distance(s) and 2 cull distance(s)"),
         "the dropped entry writes both counts");
   d3d12_pipeline_library_destroy(pipe_device_handle(), h);
   free(memory);
   free(copy);
}

/* 同上，把条目的内容截成 body_bytes 字节（条目长度前缀与数据总长同步改，并按截短
 * 后的内容重算校验和）：读链接块或它后面的阶段时剩余字节不足，这一条被丢弃。 */
static void
case_link_body_bytes(const unsigned char *data, SIZE_T size, SIZE_T body_bytes,
                     const char *expect, const char *what)
{
   const SIZE_T total = D3D12_CACHE_LIBRARY_HEADER_BYTES + 8u + body_bytes;
   const size_t body_off = D3D12_CACHE_LIBRARY_HEADER_BYTES + 8u;
   unsigned char *copy;
   void *memory;
   D3D12DDI_HPIPELINELIBRARY h;

   printf("  -- case: %s\n", what);
   /* 条目的固定部分 24 字节（PipelineIndex、阶段数、段组成、变体数与校验和）。 */
   if (body_bytes < TEST_BODY_FIXED_BYTES || total > size) {
      CHECK(false, "the shortened entry fits into the library data");
      return;
   }
   copy = malloc(total);
   if (copy == NULL) {
      CHECK(false, "the library data copy is allocated");
      return;
   }
   memcpy(copy, data, total);
   d3d12_cache_write_u64(copy + D3D12_CACHE_LIBRARY_HEADER_BYTES, body_bytes);
   test_entry_checksum(copy, body_off, body_bytes);

   log_begin();
   memory = library_memory();
   if (memory == NULL) {
      free(copy);
      return;
   }
   h = library_handle(memory);
   CHECK(library_create(memory, copy, total, h) == S_OK,
         "the library is still created");
   CHECK(d3d12_pipeline_library_entry_count(library_view(h)) == 0,
         "the entry with the short link block is dropped");
   CHECK(log_contains("entry 0 is dropped") && log_contains(expect),
         "the dropped entry writes the link field name");
   d3d12_pipeline_library_destroy(pipe_device_handle(), h);
   free(memory);
   free(copy);
}

/* 同一份序列化数据里两条多段条目分别坏在不同的链接块字段：两条都要写原因，不能
 * 因"只写一次"的键相同而把第二条的原因吞掉。取一个条目的库数据复制成两条（第二条
 * 的 PipelineIndex 为 1），第一条的链接块长度字段为 1，第二条的几何补丁控制点数为
 * 3；两条都因各自的字段被丢，两条原因行里的字段名都出现。 */
static void
case_link_two_entries(const unsigned char *data, SIZE_T size)
{
   const size_t header = D3D12_CACHE_LIBRARY_HEADER_BYTES;
   size_t entry_size, total;
   unsigned char *copy;
   void *memory;
   D3D12DDI_HPIPELINELIBRARY h;

   printf("  -- case: two entries are dropped for different link fields\n");
   if (size <= header || size - header < 8u + 24u) {
      CHECK(false, "the library data holds one entry");
      return;
   }
   entry_size = size - header;
   total = header + 2u * entry_size;
   copy = malloc(total);
   if (copy == NULL) {
      CHECK(false, "the two-entry library data is allocated");
      return;
   }
   memcpy(copy, data, header);
   memcpy(copy + header, data + header, entry_size);
   memcpy(copy + header + entry_size, data + header, entry_size);
   d3d12_cache_write_u32(copy + D3D12_CACHE_LIBRARY_HEADER_OFF_ENTRY_COUNT, 2u);
   /* 第二条的 PipelineIndex 与第一条不同（第一条是 0）。 */
   d3d12_cache_write_u32(copy + header + entry_size + 8u, 1u);
   /* 第一条：链接块长度字段为 1，与表项数不符。 */
   d3d12_cache_write_u32(copy + TEST_LINK_OFFSET + 0u, 1u);
   /* 第二条：几何补丁控制点数 3，与三角形拓扑不符。 */
   d3d12_cache_write_u32(copy + TEST_LINK_OFFSET + entry_size + 8u, 3u);
   /* 两条内容都改过，各按自己的内容重算校验和：条目长度前缀相同，内容都在
    * 长度前缀之后。 */
   test_entry_checksum(copy, header + 8u, entry_size - 8u);
   test_entry_checksum(copy, header + entry_size + 8u, entry_size - 8u);

   log_begin();
   memory = library_memory();
   if (memory == NULL) {
      free(copy);
      return;
   }
   h = library_handle(memory);
   CHECK(library_create(memory, copy, total, h) == S_OK,
         "the library with two bad link fields is still created");
   CHECK(d3d12_pipeline_library_entry_count(library_view(h)) == 0,
         "both entries with a bad link field are dropped");
   CHECK(log_contains("entry 0 is dropped") &&
            log_contains("link block length"),
         "the first entry writes its link field name");
   CHECK(log_contains("entry 1 is dropped") &&
            log_contains("geometry patch control points"),
         "the second entry writes its own link field name");
   d3d12_pipeline_library_destroy(pipe_device_handle(), h);
   free(memory);
   free(copy);
}

/* 几何段：顶点、几何（原样转发 SV_Position）与像素三段存入，链接块只有拓扑类型
 * （三角形）。读校验：拓扑取"未定"（第 5 版接受）、补丁控制点数与三角形拓扑
 * 不符各一例。 */
static void
case_library_geometry(D3D12DDI_HROOTSIGNATURE h_rs, D3D12DDI_HSHADER h_vs,
                      D3D12DDI_HSHADER h_gs, D3D12DDI_HSHADER h_ps,
                      D3D12DDI_HBLENDSTATE h_blend,
                      D3D12DDI_HDEPTHSTENCILSTATE h_ds,
                      D3D12DDI_HRASTERIZERSTATE h_raster)
{
   static const unsigned stage_table[3] = { D3D12_GFX_SHADER_VERTEX,
                                            D3D12_GFX_SHADER_GEOMETRY,
                                            D3D12_GFX_SHADER_PIXEL };
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   unsigned char *data;
   SIZE_T size = 0;

   pipe_gfx_args_init(&args, h_rs, h_vs, h_gs, h_ps, h_blend, h_ds, h_raster,
                      (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   data = case_library_stores_stages("a geometry stage", &args, 3,
                                     D3D12_PIPELINE_LIBRARY_COMPOSITION_GEOMETRY,
                                     stage_table, cpso_link_gs_tri,
                                     sizeof(cpso_link_gs_tri), &size);
   if (data != NULL) {
      case_link_word_kept(data, size, 4, 0,
                          "a geometry entry accepts the undefined topology "
                          "type");
      case_link_word(data, size, 8, 3, "geometry patch control points",
                     "a triangle geometry entry carries three patch control "
                     "points");
      case_link_two_entries(data, size);
      free(data);
   }
}

/* 流输出：顶点段的 SV_Position（寄存器 0 的 xyzw）写进缓冲 0、步长 16，光栅化流
 * 0；带流输出的对象放在几何句柄里（种类是顶点，运行时的放法之一）。条目存顶点与
 * 像素两段，链接块是那四项流输出字段与一个表项。读校验：光栅化流越界、源阶段重复
 * 一项、表项数越界、步长越界、表项保留字节非 0、表项数为 0、长度字段不符、条目
 * 内容截短各一例。 */
static void
case_library_stream_output(D3D12DDI_HROOTSIGNATURE h_rs, D3D12DDI_HSHADER h_vs,
                           D3D12DDI_HSHADER h_ps, D3D12DDI_HBLENDSTATE h_blend,
                           D3D12DDI_HDEPTHSTENCILSTATE h_ds,
                           D3D12DDI_HRASTERIZERSTATE h_raster,
                           D3D12DDIARG_SIGNATURE_ENTRY_0012 *vs_out)
{
   static const unsigned stage_table[2] = { D3D12_GFX_SHADER_VERTEX,
                                            D3D12_GFX_SHADER_PIXEL };
   static unsigned char so_mem[8192];
   D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[1];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 store;
   D3D12DDI_HSHADER h_so;
   const UINT strides[1] = { 16 };
   unsigned char *data;
   SIZE_T size = 0;
   int errors_before = pipe_error_count;

   memset(&sig, 0, sizeof(sig));
   sig.pOutputSignature = vs_out;
   sig.NumOutputSignatureEntries = 1;
   memset(decl, 0, sizeof(decl));
   decl[0].Stream = 0;
   decl[0].OutputSlot = 0;
   decl[0].RegisterIndex = 0;
   decl[0].RegisterMask = 0xf;
   memset(&args, 0, sizeof(args));
   args.CreateShader.hRootSignature = h_rs;
   args.CreateShader.pShaderCode =
      (const UINT *)d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION].code;
   args.CreateShader.IOSignatures.Standard = &sig;
   args.CreateShader.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.CreateShader.LibraryReference.hLibrary.pDrvPrivate = NULL;
   memcpy(args.CreateShader.ShaderCodeHash.Hash, pipe_zero_hash,
          sizeof(pipe_zero_hash));
   args.pOutputStreamDecl = decl;
   args.NumEntries = 1;
   args.BufferStridesInBytes = strides;
   args.NumStrides = 1;
   args.RasterizedStream = 0;
   size = d3d12_shader_calc_private_stream_output_size(pipe_device_handle(),
                                                       &args);
   CHECK(size > 0 && size <= sizeof(so_mem),
         "the stream output shader private size is known");
   if (size == 0 || size > sizeof(so_mem))
      return;
   memset(so_mem, 0, sizeof(so_mem));
   memset(&h_so, 0, sizeof(h_so));
   h_so.pDrvPrivate = so_mem;
   d3d12_shader_create_stream_output(pipe_device_handle(), &args, h_so);
   CHECK(pipe_error_count == errors_before,
         "the stream output shader is created without error");

   pipe_gfx_args_init(&store, h_rs, h_vs, h_so, h_ps, h_blend, h_ds, h_raster,
                      (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   data = case_library_stores_stages(
      "stream output", &store, 2,
      D3D12_PIPELINE_LIBRARY_COMPOSITION_STREAM_OUTPUT, stage_table,
      cpso_link_so_vs_position, sizeof(cpso_link_so_vs_position), &size);
   if (data != NULL) {
      unsigned char *copy;

      case_link_word(data, size, 36, 4, "rasterized stream",
                     "a stream output entry carries rasterized stream 4");
      case_link_word(data, size, 32, 2, "stream output source stage",
                     "a stream output entry without geometry names the geometry "
                     "source stage");
      case_link_word(data, size, 40, 513, "stream output item count",
                     "a stream output entry declares 513 items");
      case_link_word(data, size, 44, 2049, "stream output stride",
                     "a stream output entry carries a stride above 2048");
      case_link_clip_cull(data, size);
      case_link_byte(data, size, D3D12_CACHE_LINK_V5_FIXED_BYTES + 11, 1,
                     "stream output item",
                     "a stream output item carries a non-zero reserved byte");
      /* 表项数为 0 时长度字段同步写成 112（只改一处时先撞上长度不符）。 */
      copy = malloc(size);
      if (copy != NULL) {
         memcpy(copy, data, size);
         d3d12_cache_write_u32(copy + TEST_LINK_OFFSET + 40, 0);
         d3d12_cache_write_u32(copy + TEST_LINK_OFFSET + 0, 112);
         test_entry_checksum(
            copy, D3D12_CACHE_LIBRARY_HEADER_BYTES + 8u,
            (size_t)d3d12_cache_read_u64(
               copy + D3D12_CACHE_LIBRARY_HEADER_BYTES));
         library_expect_link_dropped(copy, size, "stream output item count",
                                     "a stream output entry declares no item");
         free(copy);
      }
      case_link_word(data, size, 0, 81, "link block length",
                     "the link block length does not match the item count");
      case_link_word(data, size, 0, 79, "link block length",
                     "the link block length is one byte short of its item "
                     "count");
      case_link_body_bytes(data, size, 67, "link block length",
                           "the entry is shorter than the link block fixed "
                           "size");
      free(data);
   }
   d3d12_shader_destroy(pipe_device_handle(), h_so);
}

/* 建一个外壳或域着色器对象（kind 取 D3D12_DXIL_SHADER_HULL 或 _DOMAIN）：签名三组
 * （输入、输出与补丁常量）经 DDI 的 IOSignatures.Tessellation 交给对象。 */
static D3D12DDI_HSHADER
pipe_create_tess_shader(unsigned kind, const struct d3d12_dxil_corpus_entry *entry,
                        unsigned char *memory, unsigned memory_size,
                        D3D12DDI_HROOTSIGNATURE hRootSignature,
                        D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs,
                        unsigned input_count,
                        D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs,
                        unsigned output_count,
                        D3D12DDIARG_SIGNATURE_ENTRY_0012 *patch,
                        unsigned patch_count)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_TESSELLATION_IO_SIGNATURES tess;
   D3D12DDI_HSHADER h;
   SIZE_T size;
   int errors_before = pipe_error_count;

   memset(&tess, 0, sizeof(tess));
   tess.pInputSignature = inputs;
   tess.NumInputSignatureEntries = input_count;
   tess.pOutputSignature = outputs;
   tess.NumOutputSignatureEntries = output_count;
   tess.pPatchConstantSignature = patch;
   tess.NumPatchConstantSignatureEntries = patch_count;
   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRootSignature;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Tessellation = &tess;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   memcpy(args.ShaderCodeHash.Hash, pipe_zero_hash, sizeof(pipe_zero_hash));
   size = d3d12_shader_calc_private_tessellation_size(pipe_device_handle(),
                                                      &args);
   CHECK(size > 0 && size <= memory_size,
         "the tessellation shader private size is known");
   memset(memory, 0, memory_size);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   if (size == 0 || size > memory_size)
      return h;
   if (kind == D3D12_DXIL_SHADER_HULL)
      d3d12_shader_create_hull(pipe_device_handle(), &args, h);
   else
      d3d12_shader_create_domain(pipe_device_handle(), &args, h);
   CHECK(pipe_error_count == errors_before,
         "the tessellation shader is created without error");
   return h;
}

/* 签名条目：系统值、寄存器与掩码，其余按 32 位浮点、缺省精度。 */
static void
pipe_signature_entry(D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry,
                     unsigned system_value, unsigned reg, unsigned mask)
{
   memset(entry, 0, sizeof(*entry));
   entry->SystemValue = (D3D10_SB_NAME)system_value;
   entry->Register = reg;
   entry->Mask = (BYTE)mask;
   entry->RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   entry->MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
}

/* 外壳与域段：语料 GFX_VS_PATCH、GFX_HS_PATCH_CONSTS、GFX_DS_PATCH_CONSTS 与
 * GFX_PS_READ_ONE（签名与 d3d12_pipeline_gfx_test 的细分用例相同：控制点
 * SV_Position 在寄存器 0 的 xyzw、TEXCOORD0 在寄存器 1 的 xy，外壳输出多一个
 * TEXCOORD1 在寄存器 2；三角域的补丁常量六条；域段输出 SV_Position、TEXCOORD0
 * 与寄存器 2 的 SV_ViewportArrayIndex）。条目存顶点、外壳、域与像素四段，链接块
 * 是三角域、整数划分、顺时针、3 进 3 出。读校验：域"未定"、划分越界、输出拓扑
 * "未定"、输出拓扑与三角域不相容、输入控制点数为 0、输出控制点数 33、拓扑不是
 * 补片各一例。 */
static void
case_library_tessellation(D3D12DDI_HROOTSIGNATURE h_rs,
                          D3D12DDI_HBLENDSTATE h_blend,
                          D3D12DDI_HDEPTHSTENCILSTATE h_ds,
                          D3D12DDI_HRASTERIZERSTATE h_raster)
{
   static const unsigned stage_table[4] = { D3D12_GFX_SHADER_VERTEX,
                                            D3D12_GFX_SHADER_HULL,
                                            D3D12_GFX_SHADER_DOMAIN,
                                            D3D12_GFX_SHADER_PIXEL };
   static unsigned char vs_mem[8192];
   static unsigned char hs_mem[8192];
   static unsigned char dsh_mem[8192];
   static unsigned char ps_mem[8192];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 cp_two[2], cp_three[3], patch_tri[6];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ds_out[3];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 store;
   D3D12DDI_HSHADER h_vs, h_hs, h_dsh, h_ps;
   unsigned char *data;
   SIZE_T size = 0;

   pipe_signature_entry(&cp_two[0], 1 /* SV_Position */, 0, 0xf);
   pipe_signature_entry(&cp_two[1], 0 /* TEXCOORD0 */, 1, 0x3);
   cp_three[0] = cp_two[0];
   cp_three[1] = cp_two[1];
   pipe_signature_entry(&cp_three[2], 0 /* TEXCOORD1 */, 2, 0xf);
   pipe_signature_entry(&patch_tri[0], 13 /* SV_TessFactor */, 0, 0x8);
   pipe_signature_entry(&patch_tri[1], 0 /* USER0 */, 0, 0x1);
   pipe_signature_entry(&patch_tri[2], 0 /* USER1 */, 0, 0x2);
   pipe_signature_entry(&patch_tri[3], 13 /* SV_TessFactor */, 1, 0x8);
   pipe_signature_entry(&patch_tri[4], 13 /* SV_TessFactor */, 2, 0x8);
   pipe_signature_entry(&patch_tri[5], 14 /* SV_InsideTessFactor */, 3, 0x1);
   ds_out[0] = cp_two[0];
   ds_out[1] = cp_two[1];
   pipe_signature_entry(&ds_out[2], 5 /* SV_ViewportArrayIndex */, 2, 0x1);

   h_vs = pipe_create_shader_io(D3D12_DXIL_SHADER_VERTEX,
                                &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH],
                                vs_mem, h_rs, NULL, 0, cp_two, 2);
   h_hs = pipe_create_tess_shader(
      D3D12_DXIL_SHADER_HULL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_PATCH_CONSTS], hs_mem,
      sizeof(hs_mem), h_rs, cp_two, 2, cp_three, 3, patch_tri, 6);
   h_dsh = pipe_create_tess_shader(
      D3D12_DXIL_SHADER_DOMAIN,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_PATCH_CONSTS], dsh_mem,
      sizeof(dsh_mem), h_rs, cp_three, 3, ds_out, 3, patch_tri, 6);
   h_ps = pipe_create_shader_io(D3D12_DXIL_SHADER_PIXEL,
                                &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE],
                                ps_mem, h_rs, cp_two, 2, NULL, 0);

   pipe_gfx_args_init(&store, h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps, h_blend,
                      h_ds, h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   store.hHullShader = h_hs;
   store.hDomainShader = h_dsh;
   store.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   data = case_library_stores_stages(
      "hull and domain stages", &store, 4,
      D3D12_PIPELINE_LIBRARY_COMPOSITION_TESSELLATION, stage_table,
      cpso_link_tess_patch_consts, sizeof(cpso_link_tess_patch_consts), &size);
   if (data != NULL) {
      case_link_word(data, size, 4, 3, "topology type",
                     "a tessellation entry carries the triangle topology type");
      case_link_word(data, size, 20, 0, "tess domain",
                     "a tessellation entry carries the unspecified domain");
      case_link_word(data, size, 24, 4, "tess partitioning",
                     "a tessellation entry carries partitioning 4");
      case_link_word(data, size, 28, 0, "tess output topology",
                     "a tessellation entry carries the unspecified output "
                     "topology");
      case_link_word(data, size, 28, 2, "tess output topology",
                     "a tessellation entry carries a line output topology with "
                     "the triangle domain");
      case_link_word(data, size, 12, 0, "hull input control points",
                     "a tessellation entry carries zero input control points");
      case_link_word(data, size, 16, 33, "tess output control points",
                     "a tessellation entry carries 33 output control points");
      free(data);
   }

   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_shader_destroy(pipe_device_handle(), h_dsh);
   d3d12_shader_destroy(pipe_device_handle(), h_hs);
   d3d12_shader_destroy(pipe_device_handle(), h_vs);
}

/* 视图实例化的位置表：视图 i 到渲染目标数组的层 i，视口号都是 0（前两项与
 * d3d12_pipeline_gfx_test 视图实例化 a 例相同）。描述只引用前 count 项。 */
static const D3D12DDI_VIEW_INSTANCE_LOCATION pipe_vinst_locations[4] = {
   { 0, 0 },
   { 0, 1 },
   { 0, 2 },
   { 0, 3 },
};

static void
pipe_gfx_args_view_instancing(D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                              UINT count, D3D12DDI_VIEW_INSTANCING_FLAGS flags)
{
   args->ViewInstancingDesc.ViewInstanceCount = count;
   args->ViewInstancingDesc.pViewInstanceLocations = pipe_vinst_locations;
   args->ViewInstancingDesc.Flags = flags;
}

/* 视图实例化：同一顶点着色器在视图数或掩码标志不同时编出的代码不同，键里没有
 * 层掩码与两张表，第 5 版把这些比对字段放进 44 字节的视图段并按份存段。存入
 * ViewInstanceCount = 2、不带掩码标志；载入去掉视图实例化（与几何段一例同一
 * 写法）。 */
static void
case_library_view_instancing(D3D12DDI_HROOTSIGNATURE h_rs, D3D12DDI_HSHADER h_vs,
                             D3D12DDI_HSHADER h_ps, D3D12DDI_HBLENDSTATE h_blend,
                             D3D12DDI_HDEPTHSTENCILSTATE h_ds,
                             D3D12DDI_HRASTERIZERSTATE h_raster)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 store, load;

   pipe_gfx_args_init(&store, h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps,
                      h_blend, h_ds, h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 },
                      0);
   pipe_gfx_args_view_instancing(&store, 2, D3D12DDI_VIEW_INSTANCING_FLAG_NONE);
   pipe_gfx_args_init(&load, h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps, h_blend,
                      h_ds, h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   case_library_not_cacheable("view instancing",
                              D3D12_PIPELINE_LIBRARY_COMPOSITION_VIEW_INSTANCING,
                              1, cpso_link_v5_vinst_two,
                              sizeof(cpso_link_v5_vinst_two), store, load);
}

/* 存一条视图实例化管线状态，核对条目 2 段（顶点、像素）、段组成 0x8 与变体数。 */
static void
vinst_store(D3D12DDI_HPIPELINELIBRARY library,
            const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
            unsigned char *memory, UINT index, unsigned expect_variants,
            D3D12DDI_HPIPELINESTATE *out)
{
   struct d3d12_pipeline_library_entry_info entry;

   *out = pipe_create_gfx_pso_args(args, memory);
   CHECK(d3d12_pipeline_library_add_pipeline_state(pipe_device_handle(), library,
                                                   *out, index) == S_OK,
         "the view instancing pipeline state is stored and S_OK is returned");
   CHECK(d3d12_pipeline_library_get_entry(library_view(library), index,
                                          &entry) &&
            entry.stage_count == 2 &&
            entry.variant_count == expect_variants &&
            entry.stages[0].stage == D3D12_GFX_SHADER_VERTEX &&
            entry.stages[1].stage == D3D12_GFX_SHADER_PIXEL &&
            entry.composition ==
               D3D12_PIPELINE_LIBRARY_COMPOSITION_VIEW_INSTANCING,
         "the view instancing entry stores both stages and the variant count");
}

/* 运行时认定描述相符、驱动内部的视图实例化描述不同的载入，以及掩码标志的两个
 * 取值：
 *   - 下标 0 存 ViewInstanceCount = 2、NONE；下标 1 存 ViewInstanceCount = 2、
 *     ENABLE_VIEW_INSTANCE_MASKING（按层掩码 0x3 的非空子集编三份）。
 *   - ViewInstanceCount = 4、NONE、其余相同的描述带下标 0 载入：第 5 版查库，
 *     视图段的视图数不符，按未命中编译一次；管线状态按四个视图建成。
 *   - 下标 1 原描述（带掩码标志）载入：第 5 版按段换用，命中、编译 0 次，命中行
 *     带 with 3 variant(s)。 */
static void
case_library_view_instancing_requests(D3D12DDI_HROOTSIGNATURE h_rs,
                                      D3D12DDI_HSHADER h_vs,
                                      D3D12DDI_HSHADER h_ps,
                                      D3D12DDI_HBLENDSTATE h_blend,
                                      D3D12DDI_HDEPTHSTENCILSTATE h_ds,
                                      D3D12DDI_HRASTERIZERSTATE h_raster)
{
   static unsigned char none_mem[16384];
   static unsigned char mask_mem[16384];
   static unsigned char four_mem[16384];
   static unsigned char mask_load_mem[16384];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 none, mask, four;
   D3D12DDI_HPIPELINESTATE none_pso, mask_pso, four_pso, mask_load_pso;
   D3D12DDI_HPIPELINELIBRARY library;
   struct d3d12_pipeline_gfx_info info;
   void *lib_memory;
   int errors_before = pipe_error_count;

   printf("  -- case: view instancing requests through a library entry\n");
   log_begin();
   lib_memory = library_memory();
   if (lib_memory == NULL)
      return;
   library = library_handle(lib_memory);
   CHECK(library_create(lib_memory, NULL, 0, library) == S_OK,
         "an empty library is created for the view instancing requests");

   pipe_gfx_args_init(&none, h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps, h_blend,
                      h_ds, h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   pipe_gfx_args_view_instancing(&none, 2, D3D12DDI_VIEW_INSTANCING_FLAG_NONE);
   mask = none;
   mask.ViewInstancingDesc.Flags =
      D3D12DDI_VIEW_INSTANCING_FLAG_ENABLE_VIEW_INSTANCE_MASKING;

   vinst_store(library, &none, none_mem, 0, 1, &none_pso);
   vinst_store(library, &mask, mask_mem, 1, 3, &mask_pso);
   CHECK(d3d12_pipeline_gfx_get_info(mask_pso.pDrvPrivate, &info) &&
            info.view_instancing.mask_enabled &&
            info.view_instancing_variants == 3u,
         "the masking pipeline state holds three variants");

   /* 四个视图、其余相同，带下标 0：模拟运行时已认定描述相符而驱动内部的视图数
    * 不同。 */
   log_begin();
   pipe_gfx_compiles = 0;
   four = none;
   four.ViewInstancingDesc.ViewInstanceCount = 4;
   four.LibraryReference.hLibrary = library;
   four.LibraryReference.PipelineIndex = 0;
   four_pso = pipe_create_gfx_pso_args(&four, four_mem);
   CHECK(pipe_gfx_compiles == 1,
         "the four view load compiles once (one variant)");
   CHECK(log_times("view instancing present (4 views") == 1,
         "the four view load writes the view instancing reason line once");
   CHECK(!log_contains("pipeline library hit") &&
            log_contains("view count differs (entry 2, request 4)"),
         "the four view load finds the view count differs and takes no stage "
         "from the library");
   CHECK(d3d12_pipeline_gfx_get_info(four_pso.pDrvPrivate, &info) &&
            info.view_instancing.view_count == 4u &&
            info.view_instancing.layer_mask == 0xfu,
         "the four view pipeline state is built with four views and layer "
         "mask 0xf");

   /* 带掩码标志的原描述带下标 1 载入：三份都从条目换用。 */
   log_begin();
   pipe_gfx_compiles = 0;
   mask.LibraryReference.hLibrary = library;
   mask.LibraryReference.PipelineIndex = 1;
   mask_load_pso = pipe_create_gfx_pso_args(&mask, mask_load_mem);
   CHECK(pipe_gfx_compiles == 0,
         "the masking load takes its three variants without compiling");
   CHECK(log_contains("pipeline library hit: stage composition 0x8, topology "
                      "type 3, stages vertex+pixel with 3 variant(s)") &&
            !log_contains("not used:"),
         "the masking load writes the hit line with three variants");
   CHECK(!log_contains("PipelineIndex=1 has"),
         "the masking load reports no missing entry");
   CHECK(pipe_error_count == errors_before,
         "the view instancing requests report no error to the runtime");

   d3d12_pipeline_destroy(pipe_device_handle(), mask_load_pso);
   d3d12_pipeline_destroy(pipe_device_handle(), four_pso);
   d3d12_pipeline_destroy(pipe_device_handle(), mask_pso);
   d3d12_pipeline_destroy(pipe_device_handle(), none_pso);
   d3d12_pipeline_library_destroy(pipe_device_handle(), library);
   free(lib_memory);
   log_sink_off();
}

/* 库数据里一条条目的段组成与阶段数不一致、或段组成带未定义的位：这一条丢弃并写
 * 一行原因，其余条目仍然读。改的是 library1 第一条（计算，1 段）的段组成字：
 * 网格位 0x20 的段组成不存段，1 段与它不符；以及未定义的第 7 位 0x40（段组成掩码
 * 是 0x3F）。 */
#define TEST_BODY_OFF_COMPOSITION 8u

static void
case_bad_composition(const unsigned char *data, SIZE_T size, uint32_t value,
                     const char *expect_reason, const char *what)
{
   const size_t header = D3D12_CACHE_LIBRARY_HEADER_BYTES;
   const size_t body_off = header + 8u;
   const size_t body_size = (size_t)d3d12_cache_read_u64(data + header);
   unsigned char *copy;
   void *memory;
   D3D12DDI_HPIPELINELIBRARY h;
   struct d3d12_pipeline_library_entry_info entry;

   printf("  -- case: %s\n", what);
   copy = malloc(size);
   if (copy == NULL) {
      CHECK(false, "the library data copy is allocated");
      return;
   }
   memcpy(copy, data, size);
   d3d12_cache_write_u32(copy + body_off + TEST_BODY_OFF_COMPOSITION, value);
   test_entry_checksum(copy, body_off, body_size);

   log_begin();
   memory = library_memory();
   if (memory == NULL) {
      free(copy);
      return;
   }
   h = library_handle(memory);
   CHECK(library_create(memory, copy, size, h) == S_OK,
         "the library is still created");
   CHECK(d3d12_pipeline_library_entry_count(library_view(h)) == 1 &&
            !d3d12_pipeline_library_get_entry(library_view(h), 0, &entry) &&
            d3d12_pipeline_library_get_entry(library_view(h), 1, &entry) &&
            entry.stage_count == 2 && entry.composition == 0,
         "only the first entry is dropped, the graphics entry is kept");
   CHECK(log_contains("entry 0 is dropped") && log_contains(expect_reason),
         "the dropped entry writes its reason with the values");

   free(copy);
   d3d12_pipeline_library_destroy(pipe_device_handle(), h);
   free(memory);
}

/* ---- 多段条目的各段键与链接记录 -------------------------------------------- */

/* 链接记录按第 5 版写出后与期望的字节逐字节相同（112 字节固定部分含视图实例化
 * 段，表项从 112 起）。 */
static void
cpso_check_link_v5(const void *pso_memory, const unsigned char *want,
                   unsigned size, const char *what)
{
   struct d3d12_cache_link link;
   unsigned char bytes[D3D12_CACHE_LINK_V5_FIXED_BYTES +
                      D3D12_CACHE_LINK_ITEM_BYTES * D3D12_CACHE_LINK_MAX_ITEMS];
   unsigned written = 0;
   bool got;

   memset(&link, 0, sizeof(link));
   got = d3d12_pipeline_gfx_get_link(pso_memory, &link);
   CHECK(got, what);
   if (got)
      written = d3d12_cache_link_write_v5(&link, bytes, sizeof(bytes));
   CHECK(written == size && memcmp(bytes, want, size) == 0,
         "the version 5 link block bytes match calc_expect.out section 3");
}

/* 摘要的两份逐字段相同（fragment_early_fragment_tests_dropped 除外：编译入口按本次
 * 编译写，读回入口按"没有去掉"写）。 */
static bool
cpso_gfx_info_equal(const struct d3d12_device_gfx_shader_info *a,
                    const struct d3d12_device_gfx_shader_info *b)
{
   return a->vertex_binary_size == b->vertex_binary_size &&
          a->fragment_binary_size == b->fragment_binary_size &&
          a->vertex_shared_size == b->vertex_shared_size &&
          a->fragment_shared_size == b->fragment_shared_size &&
          a->stage_mask == b->stage_mask &&
          a->has_fragment == b->has_fragment &&
          a->vertex_writes_point_size == b->vertex_writes_point_size &&
          a->vertex_writes_memory == b->vertex_writes_memory &&
          a->vertex_software_variant == b->vertex_software_variant &&
          a->vertex_stores_and_atomics == b->vertex_stores_and_atomics &&
          a->fragment_writes_depth == b->fragment_writes_depth &&
          a->fragment_writes_stencil == b->fragment_writes_stencil &&
          a->fragment_writes_coverage == b->fragment_writes_coverage &&
          a->fragment_sample_shading == b->fragment_sample_shading &&
          a->fragment_early_fragment_tests == b->fragment_early_fragment_tests &&
          a->fragment_writes_memory == b->fragment_writes_memory;
}

/* 读回入口对这条管线状态的五段取摘要，与编译入口交回的摘要逐字段比对。 */
static void
cpso_check_summary(const void *pso_memory, const char *what)
{
   struct d3d12_device_gfx_shader_info readback;
   void *vertex = d3d12_pipeline_gfx_get_stage_shader(pso_memory,
                                                      D3D12_GFX_SHADER_VERTEX);
   void *task = d3d12_pipeline_gfx_get_stage_shader(pso_memory,
                                                    D3D12_GFX_SHADER_TASK);
   void *mesh = d3d12_pipeline_gfx_get_stage_shader(pso_memory,
                                                    D3D12_GFX_SHADER_MESH);
   void *hull = d3d12_pipeline_gfx_get_stage_shader(pso_memory,
                                                    D3D12_GFX_SHADER_HULL);
   void *domain = d3d12_pipeline_gfx_get_stage_shader(pso_memory,
                                                      D3D12_GFX_SHADER_DOMAIN);
   void *geometry = d3d12_pipeline_gfx_get_stage_shader(
      pso_memory, D3D12_GFX_SHADER_GEOMETRY);
   void *fragment = d3d12_pipeline_gfx_get_stage_shader(pso_memory,
                                                        D3D12_GFX_SHADER_PIXEL);

   memset(&readback, 0, sizeof(readback));
   CHECK((vertex != NULL || mesh != NULL) && pipe_last_gfx_compile_info_valid,
         what);
   CHECK(pipe_backend.shader->gfx_shader_cache_info(&pipe_dev, vertex, task, mesh, hull,
                                            domain, geometry, fragment,
                                            &readback) == S_OK,
         "the stage objects are read back");
   CHECK(cpso_gfx_info_equal(&pipe_last_gfx_compile_info, &readback),
         "the summary of the compile entry and of the read-back entry are the "
         "same field by field");
}

/* 一条管线状态的各段键：在场的段回真、缺席的段回假。stage 填五个图形的阶段号。 */
static void
cpso_check_stage_keys(const void *pso_memory, bool has_hull, bool has_domain,
                      bool has_geometry, bool has_pixel)
{
   struct d3d12_cache_key key;
   const struct {
      unsigned stage;
      bool present;
      const char *name;
   } stages[] = {
      { D3D12_GFX_SHADER_VERTEX, true, "vertex" },
      { D3D12_GFX_SHADER_PIXEL, has_pixel, "pixel" },
      { D3D12_GFX_SHADER_HULL, has_hull, "hull" },
      { D3D12_GFX_SHADER_DOMAIN, has_domain, "domain" },
      { D3D12_GFX_SHADER_GEOMETRY, has_geometry, "geometry" },
   };
   unsigned i;

   for (i = 0; i < sizeof(stages) / sizeof(stages[0]); i++) {
      const bool got = d3d12_pipeline_gfx_get_cache_key(
         pso_memory, stages[i].stage, &key);
      const bool shader =
         d3d12_pipeline_gfx_get_stage_shader(pso_memory, stages[i].stage) != NULL;

      CHECK(got == stages[i].present, stages[i].present
                                         ? "a present stage has a cache key"
                                         : "an absent stage has no cache key");
      CHECK(shader == stages[i].present, stages[i].present
                                            ? "a present stage has its shader "
                                              "object"
                                            : "an absent stage has no shader "
                                              "object");
   }
}

/* ---- 三类：库键、按份取段、第 5 版链接记录与七段摘要 --------------------- */

/* 一份库键的阶段字节与码流字节数：阶段在偏移 32，字节数在偏移 16。 */
static bool
cpso_key_shape(const struct d3d12_cache_key *key, unsigned stage,
               uint64_t code_size)
{
   return key->bytes[D3D12_CACHE_KEY_OFF_STAGE] == (uint8_t)stage &&
          d3d12_cache_read_u64(key->bytes + D3D12_CACHE_KEY_OFF_CODE_SIZE) ==
             code_size;
}

/* 网格与放大段的键、补空片元段的合成键、视图实例化的按份取段与第 5 版链接段、
 * 网格管线的七段摘要与两种拒绝。管线状态用真的 PanVK 后端编出，输入取自开发板
 * 实测的 dbt_occlusion 与 vinst_mask；网格语料的两组与 d3d12_gfx_shader_compile_test
 * 的网格用例相同。需 d3d12_pipeline_gfx_get_library_key 与
 * d3d12_pipeline_gfx_get_stage_shader_variant 两个入口，否则这些用例编不过。 */
static void
case_cpso_library_keys(D3D12DDI_HROOTSIGNATURE h_rs, D3D12DDI_HSHADER h_vs,
                       D3D12DDI_HSHADER h_ps, D3D12DDI_HBLENDSTATE h_blend,
                       D3D12DDI_HDEPTHSTENCILSTATE h_ds,
                       D3D12DDI_HRASTERIZERSTATE h_raster)
{
   static unsigned char zero_ds_mem[1024], all_ds_mem[1024];
   static unsigned char mask_pso_mem[16384], dbt_pso_mem[16384];
   static unsigned char all_pso_mem[16384], unknown_pso_mem[16384];
   static unsigned char tri_pso_mem[16384], amp_pso_mem[16384];
   static unsigned char mesh_mem[8192], mesh2_mem[8192], amp_mem[8192];
   static unsigned char ps_mesh_mem[8192];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE mask_pso, dbt_pso, all_pso, unknown_pso;
   D3D12DDI_HPIPELINESTATE tri_pso, amp_pso;
   D3D12DDI_HDEPTHSTENCILSTATE h_zero, h_all;
   D3D12DDI_HSHADER h_mesh, h_mesh2, h_amp, h_ps_mesh;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vtx_out[2], ps_in[1];
   struct d3d12_cache_key key;
   struct d3d12_device_gfx_shader_info readback;
   struct d3d12_pipeline_gfx_info gfx_info;
   struct d3d12_cache_link link;
   const struct d3d12_dxil_corpus_entry *ms_tri =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_TRI];
   const struct d3d12_dxil_corpus_entry *ms_payload =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_PAYLOAD];
   const struct d3d12_dxil_corpus_entry *as_basic =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_AS_BASIC];
   const struct d3d12_dxil_corpus_entry *ps_mesh_color =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_PS_MESH_COLOR];
   unsigned i;
   bool got;

   /* 视角实例化：两个视图、掩码标志打开，层掩码 0x3 编三份。按份取段对 0～2
    * 非空、3 为空；第 0 份与不带下标的那份相同；链接记录的 68～111 字节与
    * 视图实例化掩码相同。 */
   printf("  -- case: view instancing variants and the version 5 view segment\n");
   pipe_gfx_args_init(&args, h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps, h_blend,
                      h_ds, h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   pipe_gfx_args_view_instancing(
      &args, 2, D3D12DDI_VIEW_INSTANCING_FLAG_ENABLE_VIEW_INSTANCE_MASKING);
   mask_pso = pipe_create_gfx_pso_args(&args, mask_pso_mem);
   for (i = 0; i < 3; i++) {
      CHECK(d3d12_pipeline_gfx_get_stage_shader_variant(
               mask_pso.pDrvPrivate, i, D3D12_GFX_SHADER_VERTEX) != NULL &&
               d3d12_pipeline_gfx_get_stage_shader_variant(
                  mask_pso.pDrvPrivate, i, D3D12_GFX_SHADER_PIXEL) != NULL,
            "each of the three masking variants has a vertex and a pixel "
            "object");
   }
   CHECK(d3d12_pipeline_gfx_get_stage_shader_variant(
            mask_pso.pDrvPrivate, 3, D3D12_GFX_SHADER_VERTEX) == NULL,
         "a variant past the three the pipeline state holds has no stage "
         "object");
   CHECK(d3d12_pipeline_gfx_get_stage_shader(mask_pso.pDrvPrivate,
                                             D3D12_GFX_SHADER_VERTEX) ==
            d3d12_pipeline_gfx_get_stage_shader_variant(
               mask_pso.pDrvPrivate, 0, D3D12_GFX_SHADER_VERTEX),
         "the stage getter at variant 0 is the variant getter at 0");
   cpso_check_link_v5(mask_pso.pDrvPrivate, cpso_link_v5_vinst_mask,
                      sizeof(cpso_link_v5_vinst_mask),
                      "the view instancing pipeline state has a link record");
   CHECK(d3d12_pipeline_gfx_get_library_key(mask_pso.pDrvPrivate,
                                            D3D12_GFX_SHADER_VERTEX, &key) &&
            key.bytes[D3D12_CACHE_KEY_OFF_STAGE] == D3D12_GFX_SHADER_VERTEX,
         "the view instancing pipeline state hands out the vertex library key");

   /* 开发板实测的 dbt_occlusion：深度写 ZERO、没有渲染目标、没有像素着色器。
    * 补出的像素段用合成键：ShaderCodeHash 全 0、码流字节数 0、阶段 0，偏移 35
    * 是 0x40（深度范围测试、深度写关）。运行时的缓存键仍不给（程序版本 0）。 */
   printf("  -- case: the synthetic pixel key of the depth bounds empty pixel "
          "stage\n");
   h_zero = pipe_create_depth_bounds_state_write(zero_ds_mem, sizeof(zero_ds_mem),
                                                0);
   dbt_pso = pipe_create_gfx_pso_dbt_occlusion(h_rs, h_vs, h_blend, h_zero,
                                               h_raster, dbt_pso_mem);
   CHECK(d3d12_pipeline_gfx_get_info(dbt_pso.pDrvPrivate, &gfx_info) &&
            gfx_info.has_pixel && gfx_info.pixel_program_version == 0,
         "the depth bounds pipeline state holds the empty pixel stage");
   got = d3d12_pipeline_gfx_get_library_key(dbt_pso.pDrvPrivate,
                                            D3D12_GFX_SHADER_PIXEL, &key);
   CHECK(got, "the depth bounds pipeline state hands out the synthetic pixel "
              "library key");
   if (got) {
      unsigned zeros = 0;

      for (i = 0; i < D3D12_CACHE_HASH_BYTES; i++)
         zeros += key.bytes[D3D12_CACHE_KEY_OFF_HASH + i] != 0;
      CHECK(zeros == 0, "the synthetic pixel key has an all-zero shader hash");
      CHECK(cpso_key_shape(&key, D3D12_GFX_SHADER_PIXEL, 0),
            "the synthetic pixel key has stage 0 and a zero-byte stream");
      CHECK(key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] ==
               (uint8_t)D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS,
            "the synthetic pixel key carries the depth bounds flag and no "
            "depth write flag (0x40)");
   }
   CHECK(!d3d12_pipeline_gfx_get_cache_key(dbt_pso.pDrvPrivate,
                                           D3D12_GFX_SHADER_PIXEL, &key),
         "the depth bounds pipeline state hands out no runtime pixel cache key");
   cpso_check_link_v5(dbt_pso.pDrvPrivate, cpso_link_v5_dbt_occlusion,
                      sizeof(cpso_link_v5_dbt_occlusion),
                      "the depth bounds pipeline state has a link record");

   /* 其余相同、深度写打开：合成键的偏移 35 是 0x40 | 0x20 = 0x60。 */
   h_all = pipe_create_depth_bounds_state_write(all_ds_mem, sizeof(all_ds_mem), 1);
   all_pso = pipe_create_gfx_pso_dbt_occlusion(h_rs, h_vs, h_blend, h_all,
                                               h_raster, all_pso_mem);
   CHECK(d3d12_pipeline_gfx_get_library_key(all_pso.pDrvPrivate,
                                            D3D12_GFX_SHADER_PIXEL, &key) &&
            key.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] ==
               (uint8_t)(D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS |
                         D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS_WRITE),
         "depth write adds the 0x20 flag to the synthetic pixel key (0x60)");

   /* DSVFormat 为 UNKNOWN（未定）：深度范围测试不进管线，没有空片元段，没有
    * 合成键、没有缓存键、没有链接记录。 */
   pipe_gfx_args_init(&args, h_rs, h_vs, (D3D12DDI_HSHADER){ 0 },
                      (D3D12DDI_HSHADER){ 0 }, h_blend, h_zero, h_raster,
                      (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   args.NumRenderTargets = 0;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   unknown_pso = pipe_create_gfx_pso_args(&args, unknown_pso_mem);
   CHECK(!d3d12_pipeline_gfx_get_library_key(unknown_pso.pDrvPrivate,
                                             D3D12_GFX_SHADER_PIXEL, &key) &&
            !d3d12_pipeline_gfx_get_cache_key(unknown_pso.pDrvPrivate,
                                              D3D12_GFX_SHADER_PIXEL, &key) &&
            !d3d12_pipeline_gfx_get_link(unknown_pso.pDrvPrivate, &link),
         "DSVFormat UNKNOWN leaves no empty pixel stage, no synthetic key and "
         "no link record");

   /* 网格：ms_tri 配 ps_mesh_color、as_basic 加 ms_payload 配 ps_mesh_color。
    * 网格与放大键的阶段字节是 13、14，码流字节数是语料长度；顶点位的键不给，
    * 运行时的缓存键两段都不给；链接记录的拓扑类型写 0。 */
   printf("  -- case: mesh and amplification library keys and the seven stage "
          "summary\n");
   pipe_signature_entry(&vtx_out[0], 1 /* SV_Position */, 0, 0xf);
   pipe_signature_entry(&vtx_out[1], 0 /* COLOR0 */, 1, 0xf);
   pipe_signature_entry(&ps_in[0], 0 /* COLOR0 */, 1, 0xf);
   h_mesh = pipe_create_mesh_shader(ms_tri, mesh_mem, h_rs, vtx_out, 2, NULL, 0);
   h_mesh2 = pipe_create_mesh_shader(ms_payload, mesh2_mem, h_rs, vtx_out, 2,
                                    NULL, 0);
   h_amp = pipe_create_amplification_shader(as_basic, amp_mem, h_rs);
   h_ps_mesh = pipe_create_shader_io(D3D12_DXIL_SHADER_PIXEL, ps_mesh_color,
                                     ps_mesh_mem, h_rs, ps_in, 1, NULL, 0);
   pipe_gfx_args_init(&args, h_rs, (D3D12DDI_HSHADER){ 0 },
                      (D3D12DDI_HSHADER){ 0 }, h_ps_mesh, h_blend, h_ds,
                      h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   args.hMeshShader = h_mesh;
   tri_pso = pipe_create_gfx_pso_args(&args, tri_pso_mem);
   CHECK(d3d12_pipeline_gfx_get_library_key(tri_pso.pDrvPrivate,
                                            D3D12_GFX_SHADER_MESH, &key) &&
            cpso_key_shape(&key, D3D12_GFX_SHADER_MESH,
                           (uint64_t)ms_tri->size),
         "the mesh key has stage 13 and the ms_tri bytecode size");
   CHECK(!d3d12_pipeline_gfx_get_library_key(tri_pso.pDrvPrivate,
                                             D3D12_GFX_SHADER_TASK, &key) &&
            !d3d12_pipeline_gfx_get_library_key(tri_pso.pDrvPrivate,
                                                D3D12_GFX_SHADER_VERTEX, &key) &&
            !d3d12_pipeline_gfx_get_cache_key(tri_pso.pDrvPrivate,
                                              D3D12_GFX_SHADER_VERTEX, &key) &&
            !d3d12_pipeline_gfx_get_cache_key(tri_pso.pDrvPrivate,
                                              D3D12_GFX_SHADER_PIXEL, &key),
         "a mesh pipeline state has no task or vertex key and no runtime "
         "cache key");
   CHECK(d3d12_pipeline_gfx_get_stage_shader(tri_pso.pDrvPrivate,
                                             D3D12_GFX_SHADER_MESH) != NULL &&
            d3d12_pipeline_gfx_get_stage_shader(tri_pso.pDrvPrivate,
                                                D3D12_GFX_SHADER_PIXEL) != NULL &&
            d3d12_pipeline_gfx_get_stage_shader(tri_pso.pDrvPrivate,
                                                D3D12_GFX_SHADER_VERTEX) == NULL,
         "the mesh pipeline state takes its mesh and pixel objects by stage");
   cpso_check_link_v5(tri_pso.pDrvPrivate, cpso_link_v5_ms_tri,
                      sizeof(cpso_link_v5_ms_tri),
                      "the ms_tri pipeline state has a link record");
   cpso_check_summary(tri_pso.pDrvPrivate,
                      "the ms_tri pipeline state compiled");
   CHECK(d3d12_pipeline_gfx_get_info(tri_pso.pDrvPrivate, &gfx_info) &&
            gfx_info.has_mesh && !gfx_info.has_amplification,
         "the ms_tri pipeline state has the mesh stage only");

   args.hMeshShader = h_mesh2;
   args.hAmplificationShader = h_amp;
   amp_pso = pipe_create_gfx_pso_args(&args, amp_pso_mem);
   CHECK(d3d12_pipeline_gfx_get_library_key(amp_pso.pDrvPrivate,
                                            D3D12_GFX_SHADER_MESH, &key) &&
            cpso_key_shape(&key, D3D12_GFX_SHADER_MESH,
                           (uint64_t)ms_payload->size),
         "the mesh key of the amplification pipeline state has stage 13 and "
         "the ms_payload bytecode size");
   CHECK(d3d12_pipeline_gfx_get_library_key(amp_pso.pDrvPrivate,
                                            D3D12_GFX_SHADER_TASK, &key) &&
            cpso_key_shape(&key, D3D12_GFX_SHADER_TASK,
                           (uint64_t)as_basic->size),
         "the task key has stage 14 and the as_basic bytecode size");
   cpso_check_link_v5(amp_pso.pDrvPrivate, cpso_link_v5_as_ms,
                      sizeof(cpso_link_v5_as_ms),
                      "the amplification pipeline state has a link record");
   cpso_check_summary(amp_pso.pDrvPrivate,
                      "the amplification pipeline state compiled");
   CHECK(d3d12_pipeline_gfx_get_info(amp_pso.pDrvPrivate, &gfx_info) &&
            gfx_info.has_mesh && gfx_info.has_amplification,
         "the amplification pipeline state has the mesh and task stages");

   /* 七段摘要的两条拒绝：网格对象放在顶点位、只给放大段不给网格段。两者都回
    * E_FAIL 并写一行原因。 */
   log_begin();
   CHECK(pipe_backend.shader->gfx_shader_cache_info(
            &pipe_dev, h_mesh.pDrvPrivate, NULL, NULL, NULL, NULL, NULL,
            h_ps_mesh.pDrvPrivate, &readback) == E_FAIL,
         "a mesh object in the vertex position is rejected");
   CHECK(log_contains("object 0 (vertex)"),
         "the stage mismatch reason names the object and the stage");
   log_begin();
   CHECK(pipe_backend.shader->gfx_shader_cache_info(
            &pipe_dev, NULL, h_amp.pDrvPrivate, NULL, NULL, NULL, NULL,
            h_ps_mesh.pDrvPrivate, &readback) == E_FAIL,
         "an amplification object without a mesh object is rejected");
   CHECK(log_contains("the task stage exists only with the mesh stage"),
         "the task without mesh reason names the two objects");

   d3d12_pipeline_destroy(pipe_device_handle(), amp_pso);
   d3d12_pipeline_destroy(pipe_device_handle(), tri_pso);
   d3d12_pipeline_destroy(pipe_device_handle(), unknown_pso);
   d3d12_pipeline_destroy(pipe_device_handle(), all_pso);
   d3d12_pipeline_destroy(pipe_device_handle(), dbt_pso);
   d3d12_pipeline_destroy(pipe_device_handle(), mask_pso);
   d3d12_shader_destroy(pipe_device_handle(), h_ps_mesh);
   d3d12_shader_destroy(pipe_device_handle(), h_amp);
   d3d12_shader_destroy(pipe_device_handle(), h_mesh2);
   d3d12_shader_destroy(pipe_device_handle(), h_mesh);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_all);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_zero);
}

/* 多段条目的用例：四条多段管线状态（几何、细分、开发板实测的 fxc 外壳、流输出）的
 * 链接记录字节、各段键与读回摘要，以及读回入口的两种拒绝。 */
static void
case_cpso_multistage(D3D12DDI_HROOTSIGNATURE h_rs)
{
   static unsigned char gs_vs_mem[4096], gs_gs_mem[4096], ps_mem[4096];
   static unsigned char so_mem[8192];
   static unsigned char tess_vs_mem[4096], hs_mem[4096], dsh_mem[4096],
      tess_ps_mem[4096];
   static unsigned char fxc_hs_mem[4096], fxc_dsh_mem[4096], fxc_ps_mem[4096];
   static unsigned char fxc_vs_mem[4096];
   static unsigned char gs_pso_mem[32768], tess_pso_mem[32768],
      fxc_pso_mem[32768], so_pso_mem[32768];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 io[3], cp_two[2], cp_three[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 patch_tri[6], patch_quad[8], ds_out[3];
   D3D12DDI_HBLENDSTATE h_blend;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   static unsigned char blend_mem[1024], ds_state_mem[1024], raster_mem[1024];
   D3D12DDI_HSHADER h_gs_vs, h_gs_gs, h_ps, h_so;
   D3D12DDI_HSHADER h_tess_vs, h_hs, h_dsh, h_tess_ps;
   D3D12DDI_HSHADER h_fxc_hs, h_fxc_dsh, h_fxc_ps, h_fxc_vs;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE pso;
   struct d3d12_pipeline_gfx_info info;
   struct d3d12_cache_link link;
   struct d3d12_device_gfx_shader_info readback;
   int errors_before;

   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_ds = pipe_create_depth_stencil_state(ds_state_mem, sizeof(ds_state_mem));
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));
   pipe_signature_entry(&cp_two[0], 1 /* SV_Position */, 0, 0xf);
   pipe_signature_entry(&cp_two[1], 0 /* TEXCOORD0 */, 1, 0x3);
   cp_three[0] = cp_two[0];
   cp_three[1] = cp_two[1];
   pipe_signature_entry(&cp_three[2], 0 /* TEXCOORD1 */, 2, 0xf);
   pipe_signature_entry(&patch_tri[0], 13 /* SV_TessFactor */, 0, 0x8);
   pipe_signature_entry(&patch_tri[1], 0 /* USER0 */, 0, 0x1);
   pipe_signature_entry(&patch_tri[2], 0 /* USER1 */, 0, 0x2);
   pipe_signature_entry(&patch_tri[3], 13 /* SV_TessFactor */, 1, 0x8);
   pipe_signature_entry(&patch_tri[4], 13 /* SV_TessFactor */, 2, 0x8);
   pipe_signature_entry(&patch_tri[5], 14 /* SV_InsideTessFactor */, 3, 0x1);
   pipe_signature_entry(&patch_quad[0], 13 /* SV_TessFactor */, 0, 0x8);
   pipe_signature_entry(&patch_quad[1], 0 /* USER0 */, 0, 0x1);
   pipe_signature_entry(&patch_quad[2], 0 /* USER1 */, 0, 0x2);
   pipe_signature_entry(&patch_quad[3], 13 /* SV_TessFactor */, 1, 0x8);
   pipe_signature_entry(&patch_quad[4], 13 /* SV_TessFactor */, 2, 0x8);
   pipe_signature_entry(&patch_quad[5], 13 /* SV_TessFactor */, 3, 0x8);
   pipe_signature_entry(&patch_quad[6], 14 /* SV_InsideTessFactor */, 4, 0x1);
   pipe_signature_entry(&patch_quad[7], 14 /* SV_InsideTessFactor */, 5, 0x1);
   ds_out[0] = cp_two[0];
   ds_out[1] = cp_two[1];
   pipe_signature_entry(&ds_out[2], 5 /* SV_ViewportArrayIndex */, 2, 0x1);

   printf("  -- case: five stage keys and the link record (geometry)\n");
   io[0] = cp_two[0];
   io[1] = cp_two[1];
   pipe_signature_entry(&io[2], 0 /* TEXCOORD1 */, 1, 0xc);
   h_gs_vs = pipe_create_shader_io(D3D12_DXIL_SHADER_VERTEX,
                                   &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO],
                                   gs_vs_mem, h_rs, NULL, 0, io, 3);
   h_gs_gs = pipe_create_shader_io(D3D12_DXIL_SHADER_GEOMETRY,
                                   &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PATCH3],
                                   gs_gs_mem, h_rs, io, 3, io, 3);
   h_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                             ps_mem, h_rs, NULL, 0);
   pipe_gfx_args_init(&args, h_rs, h_gs_vs, h_gs_gs, h_ps, h_blend, h_ds, h_raster,
                      (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   pso = pipe_create_gfx_pso_args(&args, gs_pso_mem);
   cpso_check_link_v5(pso.pDrvPrivate, cpso_link_gs_patch3,
                      sizeof(cpso_link_gs_patch3),
                      "the geometry link record exists");
   CHECK(d3d12_pipeline_gfx_get_info(pso.pDrvPrivate, &info),
          "the pipeline state summary is readable");
   CHECK(d3d12_pipeline_gfx_get_link(pso.pDrvPrivate, &link) &&
            link.geometry_patch_vertices == info.geometry_patch_vertices &&
            link.hull_input_control_points == info.hull_input_control_points &&
            link.tess_output_control_points == info.tess_output_control_points &&
            link.tess_domain == (uint32_t)info.tess_domain &&
            link.tess_partitioning == (uint32_t)info.tess_partitioning &&
            link.tess_output_topology == (uint32_t)info.tess_output_topology,
         "the derived link fields come from the same values as the summary");
   CHECK(info.geometry_patch_vertices == 3 &&
            info.topology_type == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH,
         "the geometry input patch has three control points");
   cpso_check_stage_keys(pso.pDrvPrivate, false, false, true, true);
   cpso_check_summary(pso.pDrvPrivate, "the geometry pipeline state compiled");
   d3d12_pipeline_destroy(pipe_device_handle(), pso);
   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_shader_destroy(pipe_device_handle(), h_gs_gs);
   d3d12_shader_destroy(pipe_device_handle(), h_gs_vs);

   printf("  -- case: five stage keys and the link record (tessellation)\n");
   h_tess_vs = pipe_create_shader_io(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH], tess_vs_mem, h_rs,
      NULL, 0, cp_two, 2);
   h_hs = pipe_create_tess_shader(
      D3D12_DXIL_SHADER_HULL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_PATCH_CONSTS], hs_mem,
      sizeof(hs_mem), h_rs, cp_two, 2, cp_three, 3, patch_tri, 6);
   h_dsh = pipe_create_tess_shader(
      D3D12_DXIL_SHADER_DOMAIN,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_PATCH_CONSTS], dsh_mem,
      sizeof(dsh_mem), h_rs, cp_three, 3, ds_out, 3, patch_tri, 6);
   h_tess_ps = pipe_create_shader_io(
      D3D12_DXIL_SHADER_PIXEL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE], tess_ps_mem, h_rs,
      cp_two, 2, NULL, 0);
   pipe_gfx_args_init(&args, h_rs, h_tess_vs, (D3D12DDI_HSHADER){ 0 }, h_tess_ps,
                      h_blend, h_ds, h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 },
                      0);
   args.hHullShader = h_hs;
   args.hDomainShader = h_dsh;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   pso = pipe_create_gfx_pso_args(&args, tess_pso_mem);
   cpso_check_link_v5(pso.pDrvPrivate, cpso_link_tess_patch_consts,
                      sizeof(cpso_link_tess_patch_consts),
                   "the tessellation link record exists");
   CHECK(d3d12_pipeline_gfx_get_info(pso.pDrvPrivate, &info),
          "the pipeline state summary is readable");
   CHECK(info.has_tessellation && info.hull_input_control_points == 3 &&
            info.tess_output_control_points == 3 &&
            info.tess_domain == D3D12_TESS_DOMAIN_TRI &&
            info.tess_partitioning == D3D12_TESS_PARTITIONING_INTEGER &&
            info.tess_output_topology == D3D12_TESS_OUTPUT_TRIANGLE_CW,
         "the hull and domain properties are the ones of the patch constants "
         "program");
   cpso_check_stage_keys(pso.pDrvPrivate, true, true, false, true);
   cpso_check_summary(pso.pDrvPrivate, "the tessellation pipeline state compiled");
   d3d12_pipeline_destroy(pipe_device_handle(), pso);
   d3d12_shader_destroy(pipe_device_handle(), h_tess_ps);
   d3d12_shader_destroy(pipe_device_handle(), h_dsh);
   d3d12_shader_destroy(pipe_device_handle(), h_hs);
   d3d12_shader_destroy(pipe_device_handle(), h_tess_vs);

   /* 开发板实测的 fxc 外壳（四边形、整数、顺时针、4 进 4 出）配直角坐标的四边形
    * 域段。fxc 的外壳没有控制点函数、入口名为空串，翻译库为它生成直通的控制点
    * 阶段；补丁常量接口按 DDI 的签名交给两个对象。 */
   printf("  -- case: five stage keys and the link record (fxc hull)\n");
   h_fxc_vs = pipe_create_shader_io(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH], fxc_vs_mem, h_rs,
      NULL, 0, cp_two, 2);
   h_fxc_hs = pipe_create_tess_shader(
      D3D12_DXIL_SHADER_HULL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_FXC_PASSTHROUGH], fxc_hs_mem,
      sizeof(fxc_hs_mem), h_rs, cp_two, 2, cp_two, 2, patch_quad, 8);
   h_fxc_dsh = pipe_create_tess_shader(
      D3D12_DXIL_SHADER_DOMAIN,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_QUAD_FODD_CCW], fxc_dsh_mem,
      sizeof(fxc_dsh_mem), h_rs, cp_two, 2, ds_out, 3, patch_quad, 8);
   h_fxc_ps = pipe_create_shader_io(
      D3D12_DXIL_SHADER_PIXEL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE], fxc_ps_mem, h_rs,
      cp_two, 2, NULL, 0);
   pipe_gfx_args_init(&args, h_rs, h_fxc_vs, (D3D12DDI_HSHADER){ 0 }, h_fxc_ps,
                      h_blend, h_ds, h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 },
                      0);
   args.hHullShader = h_fxc_hs;
   args.hDomainShader = h_fxc_dsh;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   errors_before = pipe_error_count;
   log_begin();
   {
      D3D12DDI_HPIPELINESTATE h_fxc_pso;
      D3D12DDI_HRTPIPELINESTATE hrt;

      memset(&h_fxc_pso, 0, sizeof(h_fxc_pso));
      h_fxc_pso.pDrvPrivate = fxc_pso_mem;
      memset(&hrt, 0, sizeof(hrt));
      hrt.handle = (void *)0x5678;
      CHECK(d3d12_pipeline_create(pipe_device_handle(), &args, h_fxc_pso,
                                  hrt) == S_OK,
            "the pipeline state with the fxc hull is created");
      pso = h_fxc_pso;
   }
   CHECK(pipe_error_count == errors_before,
         "the fxc hull pipeline state reports no error to the runtime");
   pso.pDrvPrivate = fxc_pso_mem;
   cpso_check_link_v5(pso.pDrvPrivate, cpso_link_tess_fxc,
                      sizeof(cpso_link_tess_fxc),
                      "the fxc hull link record exists");
   cpso_check_stage_keys(pso.pDrvPrivate, true, true, false, true);
   cpso_check_summary(pso.pDrvPrivate, "the fxc hull pipeline state compiled");
   d3d12_pipeline_destroy(pipe_device_handle(), pso);
   d3d12_shader_destroy(pipe_device_handle(), h_fxc_ps);
   d3d12_shader_destroy(pipe_device_handle(), h_fxc_dsh);
   d3d12_shader_destroy(pipe_device_handle(), h_fxc_hs);
   d3d12_shader_destroy(pipe_device_handle(), h_fxc_vs);

   printf("  -- case: five stage keys and the link record (stream output)\n");
   memset(&args, 0, sizeof(args));
   {
      D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 so_args;
      D3D12DDIARG_STAGE_IO_SIGNATURES sig;
      D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[1];
      const UINT strides[1] = { 16 };
      SIZE_T size;

      memset(&sig, 0, sizeof(sig));
      sig.pOutputSignature = cp_two;
      sig.NumOutputSignatureEntries = 1;
      memset(decl, 0, sizeof(decl));
      decl[0].Stream = 0;
      decl[0].OutputSlot = 0;
      decl[0].RegisterIndex = 0;
      decl[0].RegisterMask = 0xf;
      memset(&so_args, 0, sizeof(so_args));
      so_args.CreateShader.hRootSignature = h_rs;
      so_args.CreateShader.pShaderCode =
         (const UINT *)d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION].code;
      so_args.CreateShader.IOSignatures.Standard = &sig;
      so_args.CreateShader.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
      so_args.CreateShader.LibraryReference.hLibrary.pDrvPrivate = NULL;
      memcpy(so_args.CreateShader.ShaderCodeHash.Hash, pipe_zero_hash,
             sizeof(pipe_zero_hash));
      so_args.pOutputStreamDecl = decl;
      so_args.NumEntries = 1;
      so_args.BufferStridesInBytes = strides;
      so_args.NumStrides = 1;
      so_args.RasterizedStream = 0;
      size = d3d12_shader_calc_private_stream_output_size(pipe_device_handle(),
                                                          &so_args);
      CHECK(size > 0 && size <= sizeof(so_mem),
            "the stream output shader private size is known");
      memset(so_mem, 0, sizeof(so_mem));
      memset(&h_so, 0, sizeof(h_so));
      h_so.pDrvPrivate = so_mem;
      d3d12_shader_create_stream_output(pipe_device_handle(), &so_args, h_so);
   }
   h_tess_vs = pipe_create_shader_io(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], tess_vs_mem, h_rs,
      NULL, 0, cp_two, 1);
   h_tess_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                                  &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                                  tess_ps_mem, h_rs, NULL, 0);
   pipe_gfx_args_init(&args, h_rs, h_tess_vs, h_so, h_tess_ps, h_blend, h_ds,
                      h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   pso = pipe_create_gfx_pso_args(&args, so_pso_mem);
   cpso_check_link_v5(pso.pDrvPrivate, cpso_link_so_vs_position,
                      sizeof(cpso_link_so_vs_position),
                   "the stream output link record exists");
   CHECK(d3d12_pipeline_gfx_get_info(pso.pDrvPrivate, &info),
          "the pipeline state summary is readable");
   CHECK(info.stream_output_items == 1 &&
            info.stream_output_stage == D3D12_SO_STAGE_VERTEX &&
            info.stream_output_strides[0] == 16,
         "the stream output table has one item with stride 16");
   cpso_check_stage_keys(pso.pDrvPrivate, false, false, false, true);
   cpso_check_summary(pso.pDrvPrivate, "the stream output pipeline state compiled");

   /* 读回入口的两种拒绝：外壳对象放在几何的位置、只给外壳不给域。各回 E_FAIL
    * 并写一行原因。用这条仍建成的管线状态的顶点段作必填的那一份。 */
   printf("  -- case: the read-back entry rejects the wrong stage layout\n");
   {
      static unsigned char bad_hull_mem[4096];
      D3D12DDI_HSHADER h_bad_hull;

      h_bad_hull = pipe_create_tess_shader(
         D3D12_DXIL_SHADER_HULL,
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_PATCH_CONSTS],
         bad_hull_mem, sizeof(bad_hull_mem), h_rs, cp_two, 2, cp_three, 3,
         patch_tri, 6);
      memset(&readback, 0, sizeof(readback));
      log_begin();
      CHECK(pipe_backend.shader->gfx_shader_cache_info(
               &pipe_dev,
               d3d12_pipeline_gfx_get_stage_shader(pso.pDrvPrivate,
                                                   D3D12_GFX_SHADER_VERTEX),
               NULL, NULL, NULL, NULL, h_bad_hull.pDrvPrivate, NULL,
               &readback) == E_FAIL,
            "a hull object in the geometry position is rejected");
      CHECK(log_contains("object 5 (geometry)") &&
               log_contains("stage") && log_contains("E_FAIL"),
            "the rejection names the object, the stages and the return code");
      log_begin();
      CHECK(pipe_backend.shader->gfx_shader_cache_info(
               &pipe_dev, d3d12_pipeline_gfx_get_stage_shader(
                              pso.pDrvPrivate, D3D12_GFX_SHADER_VERTEX),
               NULL, NULL, h_bad_hull.pDrvPrivate, NULL, NULL, NULL,
               &readback) == E_FAIL,
            "a hull object without a domain object is rejected");
      CHECK(log_contains("hull shader") && log_contains("domain shader"),
            "the rejection names the missing partner");
      d3d12_shader_destroy(pipe_device_handle(), h_bad_hull);
   }

   d3d12_pipeline_destroy(pipe_device_handle(), pso);
   d3d12_shader_destroy(pipe_device_handle(), h_so);
   d3d12_shader_destroy(pipe_device_handle(), h_tess_ps);
   d3d12_shader_destroy(pipe_device_handle(), h_tess_vs);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
}

/* ---- 第 5 版条目：三类按段存、往返、读校验 -------------------------------- */

/* 第 variant 份、阶段表第 stage_index 段的字节与直接建的第 variant 份同一段相同。 */
static bool
v5_variant_stage_matches(const struct d3d12_pipeline_library *library,
                         UINT index, unsigned variant, unsigned stage_index,
                         unsigned stage, const void *pso)
{
   struct d3d12_pipeline_library_variant_stage stage_view;
   struct blob payload;
   bool same;

   memset(&stage_view, 0, sizeof(stage_view));
   blob_init(&payload);
   same = d3d12_pipeline_library_get_variant_stage(library, index, variant,
                                                  stage_index, &stage_view) &&
          stage_view.stage == stage &&
          panvk_d3d12_shader_serialize(
             lib_ldev,
             d3d12_pipeline_gfx_get_stage_shader_variant(pso, variant, stage),
             &payload) == VK_SUCCESS &&
          payload.size == stage_view.size &&
          (payload.size == 0 ||
           memcmp(payload.data, stage_view.data, payload.size) == 0);
   blob_finish(&payload);
   return same;
}

/* 第 5 版一条图形条目里各段与各份的字节总数：24 + 链接块 + Σ第 0 份(1900 + P) +
 * Σ其余份(16 + P)。字节总数按库交出的视图数推得。 */
static uint64_t
v5_entry_body_size(const struct d3d12_pipeline_library *library, UINT index)
{
   struct d3d12_pipeline_library_entry_info info;
   uint64_t total = 24u;
   unsigned v, s;

   if (!d3d12_pipeline_library_get_entry(library, index, &info))
      return 0;
   if (info.link != NULL)
      total += d3d12_cache_link_bytes_v5(info.link);
   for (s = 0; s < info.stage_count; s++)
      total += D3D12_CACHE_KEY_BYTES + 16u + info.stages[s].size;
   for (v = 1; v < info.variant_count; v++) {
      for (s = 0; s < info.stage_count; s++) {
         struct d3d12_pipeline_library_variant_stage stage_view;

         memset(&stage_view, 0, sizeof(stage_view));
         if (!d3d12_pipeline_library_get_variant_stage(library, index, v, s,
                                                       &stage_view))
            return 0;
         total += 16u + stage_view.size;
      }
   }
   return total;
}

/* 一条单条目库数据里各记录的位置（绝对字节偏移），存条目时记下，供读校验用例改写
 * 特定字段。 */
struct v5_layout {
   size_t body_off;
   size_t body_size;
   size_t link_off;
   unsigned link_size;
   size_t stage_off[D3D12_PIPELINE_LIBRARY_MAX_STAGES];
   size_t extra_off;
   unsigned stage_count;
};

/* 存一条图形管线状态、核第 5 版条目的头与各段/各份、序列化往返，返回序列化数据。
 * 期望的阶段表、段组成、变体数与链接块字节由调用方给出；各段与各份的字节与直接建
 * 的那一份逐字节比对；条目长度按上面的公式核；重建的库再序列化与第一份相同。
 * pso_mem 由调用方提供；返回前直接建的对象已销毁，layout 里的偏移用于读校验。 */
static unsigned char *
v5_store_case(const char *what, D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
              const unsigned *table, unsigned stages, unsigned composition,
              unsigned variants, const unsigned char *want_link,
              unsigned link_size, unsigned char *pso_mem, SIZE_T *out_size,
              struct v5_layout *layout)
{
   void *lib_memory, *copy_memory = NULL;
   D3D12DDI_HPIPELINELIBRARY library, copy;
   D3D12DDI_HPIPELINESTATE pso;
   struct d3d12_pipeline_library_entry_info entry, rebuilt;
   unsigned char link_bytes[D3D12_CACHE_LINK_V5_FIXED_BYTES +
                            D3D12_CACHE_LINK_ITEM_BYTES *
                               D3D12_CACHE_LINK_MAX_ITEMS];
   unsigned char *data = NULL, *second;
   SIZE_T size = 0, second_size = 0;
   uint64_t body_size;
   size_t offset;
   unsigned v, s;
   char line[128];

   *out_size = 0;
   memset(layout, 0, sizeof(*layout));
   printf("  -- case: the version 5 entry of %s\n", what);
   log_begin();
   pipe_gfx_compiles = 0;

   lib_memory = library_memory();
   if (lib_memory == NULL)
      return NULL;
   library = library_handle(lib_memory);
   CHECK(library_create(lib_memory, NULL, 0, library) == S_OK,
         "an empty library is created for the version 5 case");

   pso = pipe_create_gfx_pso_args(args, pso_mem);
   CHECK(pipe_gfx_compiles == variants,
         "the stored pipeline state compiles once per variant");
   CHECK(d3d12_pipeline_library_add_pipeline_state(pipe_device_handle(), library,
                                                   pso, 0) == S_OK,
         "the pipeline state is stored and S_OK is returned");
   snprintf(line, sizeof(line),
            "is stored by stage with stage composition 0x%x", composition);
   CHECK(log_contains(line),
         "the store writes the by-stage line with the stage composition");
   snprintf(line, sizeof(line), "%u variant(s)", variants);
   CHECK(log_contains(line), "the store line names the variant count");

   CHECK(d3d12_pipeline_library_get_entry(library_view(library), 0, &entry) &&
            entry.stage_count == stages && entry.composition == composition &&
            entry.variant_count == variants,
         "the entry has the expected stages, composition and variant count");
   for (s = 0; s < stages && s < D3D12_PIPELINE_LIBRARY_MAX_STAGES; s++)
      CHECK(entry.stages[s].stage == table[s],
            "the stage table matches calc_expect.out section 1");
   if (composition != 0u) {
      CHECK(entry.link != NULL &&
               d3d12_cache_link_write_v5(entry.link, link_bytes,
                                         sizeof(link_bytes)) == link_size &&
               memcmp(link_bytes, want_link, link_size) == 0,
            "the stored link block matches calc_expect.out section 3");
   }

   /* 记录各记录的偏移：内容 + 链接块 + 第 0 份各段，第 1 份起紧随其后。 */
   layout->body_off = D3D12_CACHE_LIBRARY_HEADER_BYTES + 8u;
   layout->stage_count = stages;
   layout->link_off = TEST_BODY_FIXED_BYTES;
   layout->link_size = composition != 0u ? link_size : 0u;
   offset = TEST_BODY_FIXED_BYTES + layout->link_size;
   for (s = 0; s < stages; s++) {
      layout->stage_off[s] = offset;
      offset += TEST_STAGE_VARIANT0_FIXED_BYTES + entry.stages[s].size;
   }
   layout->extra_off = offset;

   /* 各段与各份的字节：第 0 份用 stages，第 1 份起用 get_variant_stage。 */
   for (v = 0; v < variants; v++) {
      for (s = 0; s < stages; s++)
         CHECK(v5_variant_stage_matches(library_view(library), 0, v, s,
                                        table[s], pso.pDrvPrivate),
               "a stored stage serializes to the same bytes as the direct one");
   }

   data = library_serialize(library, &size);
   if (data != NULL) {
      body_size = d3d12_cache_read_u64(data + D3D12_CACHE_LIBRARY_HEADER_BYTES);
      layout->body_size = (size_t)body_size;
      CHECK(body_size == v5_entry_body_size(library_view(library), 0),
            "the entry body length is 24 + link + sum of the stage records");
      CHECK(d3d12_cache_read_u64(data + layout->body_off +
                                 TEST_BODY_OFF_CHECKSUM) ==
               d3d12_cache_link_entry_checksum(
                  data + layout->body_off, (size_t)body_size),
            "the serialized entry carries the FNV-1a checksum of its content");

      copy_memory = library_memory();
      if (copy_memory != NULL) {
         copy = library_handle(copy_memory);
         CHECK(library_create(copy_memory, data, size, copy) == S_OK &&
                  d3d12_pipeline_library_entry_count(library_view(copy)) == 1 &&
                  d3d12_pipeline_library_get_entry(library_view(copy), 0,
                                                   &rebuilt) &&
                  entry_equal(&entry, &rebuilt),
               "a library built from the serialized data keeps the entry");
         for (v = 1; v < variants; v++) {
            for (s = 0; s < stages; s++)
               CHECK(v5_variant_stage_matches(library_view(copy), 0, v, s,
                                              table[s], pso.pDrvPrivate),
                     "the rebuilt library keeps the variant stages");
         }
         second = library_serialize(copy, &second_size);
         CHECK(second != NULL && second_size == size &&
                  memcmp(data, second, size) == 0,
               "the serialized data of the rebuilt library is byte identical");
         free(second);
         d3d12_pipeline_library_destroy(pipe_device_handle(), copy);
      }
      free(copy_memory);
   }

   d3d12_pipeline_destroy(pipe_device_handle(), pso);
   d3d12_pipeline_library_destroy(pipe_device_handle(), library);
   free(lib_memory);
   *out_size = size;
   return data;
}

/* 改一条单条目库数据里内容的一个 32 位字（body_off 是内容起点），重算校验和，再
 * 建库：这一条被丢弃并写 expect 字段名。 */
static void
v5_expect_dropped(const unsigned char *data, SIZE_T size, size_t body_off,
                  uint32_t offset, uint32_t value, const char *expect,
                  const char *what)
{
   unsigned char *copy;
   void *memory;
   D3D12DDI_HPIPELINELIBRARY h;
   size_t body_size = (size_t)d3d12_cache_read_u64(data + body_off - 8u);

   printf("  -- case: %s\n", what);
   copy = malloc(size);
   if (copy == NULL) {
      CHECK(false, "the library data copy is allocated");
      return;
   }
   memcpy(copy, data, size);
   d3d12_cache_write_u32(copy + body_off + offset, value);
   test_entry_checksum(copy, body_off, body_size);

   log_begin();
   memory = library_memory();
   if (memory == NULL) {
      free(copy);
      return;
   }
   h = library_handle(memory);
   CHECK(library_create(memory, copy, size, h) == S_OK,
         "the library is still created");
   CHECK(d3d12_pipeline_library_entry_count(library_view(h)) == 0,
         "the entry with the bad field is dropped");
   CHECK(log_contains("entry 0 is dropped") && log_contains(expect),
         "the dropped entry writes the field name");
   d3d12_pipeline_library_destroy(pipe_device_handle(), h);
   free(memory);
   free(copy);
}

/* 同上，改一处但不重算校验和：这一条按 entry checksum 丢弃。 */
static void
v5_expect_checksum(const unsigned char *data, SIZE_T size, size_t body_off,
                   size_t body_size, const char *what)
{
   unsigned char *copy;
   void *memory;
   D3D12DDI_HPIPELINELIBRARY h;

   printf("  -- case: %s\n", what);
   copy = malloc(size);
   if (copy == NULL) {
      CHECK(false, "the library data copy is allocated");
      return;
   }
   memcpy(copy, data, size);
   copy[body_off + body_size - 1u] ^= 0xffu;

   log_begin();
   memory = library_memory();
   if (memory == NULL) {
      free(copy);
      return;
   }
   h = library_handle(memory);
   CHECK(library_create(memory, copy, size, h) == S_OK,
         "the library is still created");
   CHECK(d3d12_pipeline_library_entry_count(library_view(h)) == 0,
         "the entry with the changed byte is dropped");
   CHECK(log_contains("entry 0 is dropped") && log_contains("entry checksum"),
         "the dropped entry writes the entry checksum field");
   d3d12_pipeline_library_destroy(pipe_device_handle(), h);
   free(memory);
   free(copy);
}

/* 改一处、重算校验和，条目应被保留（拓扑类型 UNDEFINED 的一例）。 */
static void
v5_expect_kept(const unsigned char *data, SIZE_T size, size_t body_off,
               uint32_t offset, uint32_t value, const char *what)
{
   unsigned char *copy;
   void *memory;
   D3D12DDI_HPIPELINELIBRARY h;
   size_t body_size = (size_t)d3d12_cache_read_u64(data + body_off - 8u);

   printf("  -- case: %s\n", what);
   copy = malloc(size);
   if (copy == NULL) {
      CHECK(false, "the library data copy is allocated");
      return;
   }
   memcpy(copy, data, size);
   d3d12_cache_write_u32(copy + body_off + offset, value);
   test_entry_checksum(copy, body_off, body_size);

   log_begin();
   memory = library_memory();
   if (memory == NULL) {
      free(copy);
      return;
   }
   h = library_handle(memory);
   CHECK(library_create(memory, copy, size, h) == S_OK &&
            d3d12_pipeline_library_entry_count(library_view(h)) == 1,
         "the entry with the undefined topology type is kept");
   d3d12_pipeline_library_destroy(pipe_device_handle(), h);
   free(memory);
   free(copy);
}

/* 第 0 份第 index 段的记录起点：内容 + 链接块 + 前面各段的字节。不再需要：偏移由
 * v5_store_case 记在 struct v5_layout 里。 */

/* 主用例的库有两条（计算与图形）：改图形条目（序号 1）的一处并重算校验和。丢弃时
 * 只剩计算条目；保留下来的两例见下一条。 */
static void
v5_expect_entry1_dropped(const unsigned char *data, SIZE_T size,
                         size_t body_off, uint32_t offset, uint32_t value,
                         const char *expect, const char *what)
{
   unsigned char *copy;
   void *memory;
   D3D12DDI_HPIPELINELIBRARY h;
   size_t body_size = (size_t)d3d12_cache_read_u64(data + body_off - 8u);

   printf("  -- case: %s\n", what);
   copy = malloc(size);
   if (copy == NULL) {
      CHECK(false, "the library data copy is allocated");
      return;
   }
   memcpy(copy, data, size);
   d3d12_cache_write_u32(copy + body_off + offset, value);
   test_entry_checksum(copy, body_off, body_size);

   log_begin();
   memory = library_memory();
   if (memory == NULL) {
      free(copy);
      return;
   }
   h = library_handle(memory);
   CHECK(library_create(memory, copy, size, h) == S_OK,
         "the library is still created");
   CHECK(d3d12_pipeline_library_entry_count(library_view(h)) == 1,
         "the graphics entry with the bad field is dropped");
   CHECK(log_contains("entry 1 is dropped") && log_contains(expect),
         "the dropped graphics entry writes the field name");
   d3d12_pipeline_library_destroy(pipe_device_handle(), h);
   free(memory);
   free(copy);
}

/* 三类（视图实例化、补空片元段、网格与放大）存入第 5 版条目、序列化往返，以及
 * 读校验的十二例以上：载荷末字节取反（entry checksum）、顶点系出现阶段 13、放大段
 * 不在首段、0x10 而像素键码流非 0、段组成 0 而像素键码流 0、第 1 份的变体号错、
 * 不带 0x8 而变体数 2、段组成 0x24、视图段四例、网格拓扑 3、顶点拓扑 0 接受。
 * 改字节的用例都按新内容重算校验和；只有校验和一例不重算。 */
static void
case_library_v5_entries(D3D12DDI_HROOTSIGNATURE h_rs, D3D12DDI_HSHADER h_vs,
                        D3D12DDI_HSHADER h_ps, D3D12DDI_HBLENDSTATE h_blend,
                        D3D12DDI_HDEPTHSTENCILSTATE h_ds,
                        D3D12DDI_HRASTERIZERSTATE h_raster)
{
   static unsigned char mask_pso_mem[16384], dbt_pso_mem[16384];
   static unsigned char tri_pso_mem[16384], amp_pso_mem[16384];
   static unsigned char mesh_mem[8192], mesh2_mem[8192], amp_mem[8192];
   static unsigned char ps_mesh_mem[4096], bounds_mem[1024], raster_mem[1024];
   static const unsigned vp_table[2] = { D3D12_GFX_SHADER_VERTEX,
                                         D3D12_GFX_SHADER_PIXEL };
   static const unsigned mesh_table[2] = { D3D12_GFX_SHADER_MESH,
                                           D3D12_GFX_SHADER_PIXEL };
   static const unsigned amp_table[3] = { D3D12_GFX_SHADER_TASK,
                                          D3D12_GFX_SHADER_MESH,
                                          D3D12_GFX_SHADER_PIXEL };
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args, dbt_args;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vtx_out[2], ps_in[1];
   D3D12DDI_HSHADER h_mesh, h_mesh2, h_amp, h_ps_mesh;
   D3D12DDI_HDEPTHSTENCILSTATE h_bounds;
   D3D12DDI_HRASTERIZERSTATE h_raster2;
   struct d3d12_pipeline_library_entry_info info;
   struct v5_layout layout;
   unsigned char *data;
   SIZE_T size = 0;

   pipe_signature_entry(&vtx_out[0], 1 /* SV_Position */, 0, 0xf);
   pipe_signature_entry(&vtx_out[1], 0 /* COLOR0 */, 1, 0xf);
   pipe_signature_entry(&ps_in[0], 0 /* COLOR0 */, 1, 0xf);
   h_mesh = pipe_create_mesh_shader(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_TRI], mesh_mem, h_rs, vtx_out, 2,
      NULL, 0);
   h_mesh2 = pipe_create_mesh_shader(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_PAYLOAD], mesh2_mem, h_rs,
      vtx_out, 2, NULL, 0);
   h_amp = pipe_create_amplification_shader(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_AS_BASIC], amp_mem, h_rs);
   h_ps_mesh = pipe_create_shader_io(
      D3D12_DXIL_SHADER_PIXEL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_PS_MESH_COLOR], ps_mesh_mem, h_rs,
      ps_in, 1, NULL, 0);
   h_bounds = pipe_create_depth_bounds_state_write(bounds_mem,
                                                   sizeof(bounds_mem), 0);
   h_raster2 = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));

   /* 补空片元段：开发板实测的 dbt_occlusion（ZERO、D32_FLOAT、没有渲染目标、
    * 没有像素着色器）。 */
   pipe_gfx_args_init(&dbt_args, h_rs, h_vs, (D3D12DDI_HSHADER){ 0 },
                      (D3D12DDI_HSHADER){ 0 }, h_blend, h_bounds, h_raster2,
                      (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   dbt_args.NumRenderTargets = 0;
   dbt_args.DSVFormat = DXGI_FORMAT_D32_FLOAT;
   data = v5_store_case("the depth bounds empty pixel stage", &dbt_args,
                        vp_table, 2,
                        D3D12_PIPELINE_LIBRARY_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL,
                        1, cpso_link_v5_dbt_occlusion,
                        sizeof(cpso_link_v5_dbt_occlusion), dbt_pso_mem, &size,
                        &layout);
   if (data != NULL) {
      v5_expect_checksum(data, size, layout.body_off, layout.body_size,
                         "a changed payload byte fails the entry checksum");
      v5_expect_dropped(data, size, layout.body_off, layout.stage_off[0],
                        D3D12_GFX_SHADER_MESH, "stage table",
                        "a vertex entry carries stage 13");
      v5_expect_dropped(data, size, layout.body_off,
                        TEST_BODY_OFF_VARIANT_COUNT, 2, "variant count",
                        "an entry without view instancing declares two "
                        "variants");
      v5_expect_dropped(data, size, layout.body_off,
                        (uint32_t)(layout.stage_off[1] + 16u +
                                   D3D12_CACHE_KEY_OFF_CODE_SIZE),
                        123, "synthetic pixel key",
                        "a depth bounds entry carries a non-zero pixel code "
                        "size");
      v5_expect_kept(data, size, layout.body_off, layout.link_off + 4u, 0,
                     "a vertex entry accepts topology type UNDEFINED");
      free(data);
   }

   /* 视图实例化（两个视图、带掩码标志，三份）。 */
   pipe_gfx_args_init(&args, h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps, h_blend,
                      h_ds, h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   pipe_gfx_args_view_instancing(
      &args, 2, D3D12DDI_VIEW_INSTANCING_FLAG_ENABLE_VIEW_INSTANCE_MASKING);
   data = v5_store_case(
      "a view instancing entry with three variants", &args, vp_table, 2,
      D3D12_PIPELINE_LIBRARY_COMPOSITION_VIEW_INSTANCING, 3,
      cpso_link_v5_vinst_mask, sizeof(cpso_link_v5_vinst_mask), mask_pso_mem,
      &size, &layout);
   if (data != NULL) {
      v5_expect_dropped(data, size, layout.body_off, layout.link_off + 68u, 0,
                        "view count", "a view entry carries no view");
      v5_expect_dropped(data, size, layout.body_off, layout.link_off + 100u, 8,
                        "view layer", "a view layer sits above the limit");
      v5_expect_dropped(data, size, layout.body_off, layout.link_off + 84u, 0x1,
                        "view index table",
                        "a view entry carries a bad view index table");
      v5_expect_dropped(data, size, layout.body_off, layout.link_off + 92u, 1,
                        "viewport output",
                        "a view entry writes viewport output without a "
                        "viewport table");
      v5_expect_dropped(data, size, layout.body_off,
                        (uint32_t)(layout.extra_off + 4u), 2, "variant table",
                        "the first extra variant records the wrong variant");
      free(data);
   }

   /* 网格：网格与像素两段，链接块的拓扑类型写 0。 */
   pipe_gfx_args_init(&args, h_rs, (D3D12DDI_HSHADER){ 0 },
                      (D3D12DDI_HSHADER){ 0 }, h_ps_mesh, h_blend, h_ds,
                      h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   args.hMeshShader = h_mesh;
   data = v5_store_case("a mesh entry", &args, mesh_table, 2,
                        D3D12_PIPELINE_LIBRARY_COMPOSITION_MESH, 1,
                        cpso_link_v5_ms_tri, sizeof(cpso_link_v5_ms_tri),
                        tri_pso_mem, &size, &layout);
   if (data != NULL) {
      CHECK(log_contains("2 stages (mesh+pixel)"),
            "the mesh entry store line names the mesh stage");
      v5_expect_dropped(data, size, layout.body_off, layout.link_off + 4u, 3,
                        "topology type",
                        "a mesh entry carries topology type triangle");
      free(data);
   }

   /* 放大加网格：放大段必须在首段。 */
   pipe_gfx_args_init(&args, h_rs, (D3D12DDI_HSHADER){ 0 },
                      (D3D12DDI_HSHADER){ 0 }, h_ps_mesh, h_blend, h_ds,
                      h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   args.hMeshShader = h_mesh2;
   args.hAmplificationShader = h_amp;
   data = v5_store_case("an amplification and mesh entry", &args, amp_table, 3,
                        D3D12_PIPELINE_LIBRARY_COMPOSITION_MESH, 1,
                        cpso_link_v5_as_ms, sizeof(cpso_link_v5_as_ms),
                        amp_pso_mem, &size, &layout);
   if (data != NULL) {
      CHECK(log_contains("3 stages (amplification+mesh+pixel)"),
            "the amplification entry store line names the amplification and "
            "mesh stages");
      v5_expect_dropped(data, size, layout.body_off, layout.stage_off[1],
                        D3D12_GFX_SHADER_TASK, "stage table",
                        "a task stage sits after the mesh stage");
      free(data);
   }

   /* 段组成 0 的两段条目（主用例的图形条目）：像素键的码流字节数为 0 与段组成
    * 0x10 互斥。 */
   if (library1_data != NULL) {
      const size_t entry1 = test_entry_offset(library1_data, 1) + 8u;
      size_t pixel_off = entry1 + TEST_BODY_FIXED_BYTES;

      if (d3d12_pipeline_library_get_entry(library_view(library1), 1, &info) &&
          info.stage_count == 2) {
         pixel_off += TEST_STAGE_VARIANT0_FIXED_BYTES + info.stages[0].size;
         v5_expect_entry1_dropped(
            library1_data, library1_size, entry1,
            (uint32_t)(pixel_off - entry1 + 16u +
                       D3D12_CACHE_KEY_OFF_CODE_SIZE),
            0, "synthetic pixel key",
            "an entry without 0x10 carries a zero pixel code size");
         v5_expect_entry1_dropped(library1_data, library1_size, entry1,
                                  TEST_BODY_OFF_VARIANT_COUNT, 2,
                                  "variant count",
                                  "a two stage entry without 0x8 declares two "
                                  "variants");
      }
   }

   d3d12_shader_destroy(pipe_device_handle(), h_ps_mesh);
   d3d12_shader_destroy(pipe_device_handle(), h_amp);
   d3d12_shader_destroy(pipe_device_handle(), h_mesh2);
   d3d12_shader_destroy(pipe_device_handle(), h_mesh);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_bounds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster2);
}


/* ---- 5：带几何、细分或流输出的条目按 LibraryReference 换用 ------------------ */

/* 还原的派生字段的六项。 */
struct gts_derived {
   unsigned geometry_patch_vertices;
   unsigned hull_input_control_points;
   unsigned tess_output_control_points;
   unsigned tess_domain;
   unsigned tess_partitioning;
   unsigned tess_output_topology;
};

static const struct gts_derived gts_derived_none = { 0, 0, 0, 0, 0, 0 };
static const struct gts_derived gts_derived_gs_patch3 = { 3, 0, 0, 0, 0, 0 };
static const struct gts_derived gts_derived_tess_patch_consts = { 0, 3, 3, 1, 1, 3 };
static const struct gts_derived gts_derived_tess_fxc = { 0, 4, 4, 2, 1, 3 };

/* 存一条多段管线状态、序列化、建新库，再以同一描述带 LibraryReference 建管线状态：
 * 编译入口一次也不进，命中行、链接块、摘要的六项派生字段与直接建的那份相符，
 * 各段的序列化字节与直接建的那份相同。 */
static void
gts_hit_case(const char *what, D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *store,
             unsigned expect_composition, unsigned expect_stages,
             const unsigned *stage_table, const unsigned char *want_link,
             unsigned link_size, const struct gts_derived *derived,
             const char *want_hit_line)
{
   static unsigned char direct_mem[32768];
   static unsigned char load_mem[32768];
   static unsigned char link_bytes[D3D12_CACHE_LINK_V5_FIXED_BYTES +
                                    D3D12_CACHE_LINK_ITEM_BYTES *
                                       D3D12_CACHE_LINK_MAX_ITEMS];
   void *lib_memory, *copy_memory = NULL;
   D3D12DDI_HPIPELINELIBRARY library, copy;
   D3D12DDI_HPIPELINESTATE direct, hit;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 load;
   struct d3d12_pipeline_library_entry_info entry;
   struct d3d12_pipeline_gfx_info direct_info, hit_info;
   struct d3d12_cache_link link;
   unsigned char *data;
   SIZE_T size = 0;
   unsigned i;

   printf("  -- case: a pipeline state with %s is taken from the library\n", what);
   log_begin();
   pipe_gfx_compiles = 0;

   lib_memory = library_memory();
   if (lib_memory == NULL)
      return;
   library = library_handle(lib_memory);
   CHECK(library_create(lib_memory, NULL, 0, library) == S_OK,
         "an empty library is created for the hit case");

   direct = pipe_create_gfx_pso_args(store, direct_mem);
   CHECK(pipe_gfx_compiles == 1,
         "the stored pipeline state enters the graphics compiler once");
   CHECK(d3d12_pipeline_library_add_pipeline_state(pipe_device_handle(), library,
                                                   direct, 0) == S_OK,
         "the multi stage pipeline state is stored and S_OK is returned");
   CHECK(d3d12_pipeline_library_get_entry(library_view(library), 0, &entry) &&
            entry.stage_count == expect_stages &&
            entry.composition == expect_composition && entry.link != NULL,
         "the entry stores the stages and the link block");
   for (i = 0; i < expect_stages && i < D3D12_PIPELINE_LIBRARY_MAX_STAGES; i++)
      CHECK(entry.stages[i].stage == stage_table[i],
            "the entry stage table matches calc_expect.out section 1");
   memset(link_bytes, 0, sizeof(link_bytes));
   CHECK(entry.link != NULL &&
            d3d12_cache_link_write_v5(entry.link, link_bytes,
                                      sizeof(link_bytes)) == link_size &&
            memcmp(link_bytes, want_link, link_size) == 0,
         "the stored link block matches calc_expect.out section 3");

   data = library_serialize(library, &size);
   copy_memory = library_memory();
   if (data != NULL && copy_memory != NULL) {
      copy = library_handle(copy_memory);
      CHECK(library_create(copy_memory, data, size, copy) == S_OK,
            "a new library is built from the serialized data");

      load = *store;
      load.LibraryReference.hLibrary = copy;
      load.LibraryReference.PipelineIndex = 0;
      pipe_gfx_compiles = 0;
      hit = pipe_create_gfx_pso_args(&load, load_mem);
      CHECK(pipe_gfx_compiles == 0,
            "the library hit does not enter the graphics compiler");
      CHECK(log_contains(want_hit_line),
            "the hit line names the stage composition, the topology type and "
            "the stages");
      CHECK(!log_contains("not used:"),
            "the library hit writes no fallback reason");

      memset(&link, 0, sizeof(link));
      memset(link_bytes, 0, sizeof(link_bytes));
      CHECK(d3d12_pipeline_gfx_get_link(hit.pDrvPrivate, &link) &&
               d3d12_cache_link_write_v5(&link, link_bytes,
                                        sizeof(link_bytes)) == link_size &&
               memcmp(link_bytes, want_link, link_size) == 0,
            "the hit pipeline state carries the entry link block");

      CHECK(d3d12_pipeline_gfx_get_info(direct.pDrvPrivate, &direct_info) &&
               d3d12_pipeline_gfx_get_info(hit.pDrvPrivate, &hit_info),
            "both graphics pipeline states report their summary");
      CHECK(memcmp(&direct_info, &hit_info, sizeof(direct_info)) == 0,
            "the library summary equals the direct one byte for byte");
      CHECK(hit_info.geometry_patch_vertices ==
               derived->geometry_patch_vertices &&
               hit_info.hull_input_control_points ==
                  derived->hull_input_control_points &&
               hit_info.tess_output_control_points ==
                  derived->tess_output_control_points &&
               (uint32_t)hit_info.tess_domain == derived->tess_domain &&
               (uint32_t)hit_info.tess_partitioning ==
                  derived->tess_partitioning &&
               (uint32_t)hit_info.tess_output_topology ==
                  derived->tess_output_topology,
            "the six derived fields are restored from the link block");

      for (i = 0; i < expect_stages; i++)
         CHECK(pipe_shader_bytes_equal(
                  d3d12_pipeline_gfx_get_stage_shader(direct.pDrvPrivate,
                                                      stage_table[i]),
                  d3d12_pipeline_gfx_get_stage_shader(hit.pDrvPrivate,
                                                      stage_table[i])),
               "a library stage serializes to the same bytes as the direct one");

      d3d12_pipeline_destroy(pipe_device_handle(), hit);
      d3d12_pipeline_library_destroy(pipe_device_handle(), copy);
   }
   free(copy_memory);
   free(data);

   d3d12_pipeline_destroy(pipe_device_handle(), direct);
   d3d12_pipeline_library_destroy(pipe_device_handle(), library);
   free(lib_memory);
   log_sink_off();
}

/* 存一条多段条目、序列化，按 load 描述载入：条目在这一点上不符（链接块、键或
 * 反序列化），仍然编译一次、返回 S_OK，写一行原因并带字段名。link_offset 不小于 0
 * 时先把库数据里链接块的一个 32 位字写成 link_value；corrupt_payload_at 不小于 0
 * 时把该处起 4 字节写成 0xffffffff（反序列化用例）。 */
static void
gts_miss_case(const char *what,
              const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *store,
              D3D12DDIARG_CREATE_PIPELINE_STATE_0099 load, const char *want_field,
              int link_offset, uint32_t link_value, long corrupt_payload_at)
{
   static unsigned char store_mem[32768];
   static unsigned char load_mem[32768];
   void *lib_memory, *copy_memory = NULL;
   D3D12DDI_HPIPELINELIBRARY library, copy;
   D3D12DDI_HPIPELINESTATE stored, hit;
   struct d3d12_pipeline_library_entry_info entry;
   unsigned char *data, *modified = NULL;
   SIZE_T size = 0;
   int errors_before;

   printf("  -- case: %s\n", what);
   lib_memory = library_memory();
   if (lib_memory == NULL)
      return;
   library = library_handle(lib_memory);
   CHECK(library_create(lib_memory, NULL, 0, library) == S_OK,
         "an empty library is created for the miss case");
   stored = pipe_create_gfx_pso_args(store, store_mem);
   CHECK(d3d12_pipeline_library_add_pipeline_state(pipe_device_handle(), library,
                                                   stored, 0) == S_OK,
         "the multi stage pipeline state is stored for the miss case");
   CHECK(d3d12_pipeline_library_get_entry(library_view(library), 0, &entry) &&
            entry.composition != 0 && entry.link != NULL,
         "the stored entry carries a link block");

   data = library_serialize(library, &size);
   copy_memory = library_memory();
   if (data == NULL || copy_memory == NULL) {
      free(data);
      free(copy_memory);
      d3d12_pipeline_destroy(pipe_device_handle(), stored);
      d3d12_pipeline_library_destroy(pipe_device_handle(), library);
      free(lib_memory);
      return;
   }
   if (link_offset >= 0 || corrupt_payload_at >= 0) {
      modified = malloc(size);
      CHECK(modified != NULL, "the modified library data is allocated");
      if (modified == NULL) {
         free(copy_memory);
         free(data);
         d3d12_pipeline_destroy(pipe_device_handle(), stored);
         d3d12_pipeline_library_destroy(pipe_device_handle(), library);
         free(lib_memory);
         return;
      }
      memcpy(modified, data, size);
      if (link_offset >= 0)
         d3d12_cache_write_u32(modified + TEST_LINK_OFFSET + (unsigned)link_offset,
                               link_value);
      if (corrupt_payload_at >= 0 &&
          (size_t)corrupt_payload_at + 4u <= size)
         d3d12_cache_write_u32(modified + corrupt_payload_at, 0xffffffffu);
      /* 改的是条目内容，按新内容重算校验和：读库第 5 步才核校验和，改一处不同步
       * 重算时这一条在链接块或反序列化之前就被丢弃，测不到要测的字段。 */
      test_entry_checksum(
         modified, D3D12_CACHE_LIBRARY_HEADER_BYTES + 8u,
         (size_t)d3d12_cache_read_u64(
            modified + D3D12_CACHE_LIBRARY_HEADER_BYTES));
   }
   d3d12_pipeline_destroy(pipe_device_handle(), stored);
   d3d12_pipeline_library_destroy(pipe_device_handle(), library);

   copy = library_handle(copy_memory);
   CHECK(library_create(copy_memory, modified != NULL ? modified : data, size,
                        copy) == S_OK,
         "the library is built from the serialized data");
   CHECK(d3d12_pipeline_library_entry_count(library_view(copy)) == 1,
         "the entry is kept by the library built from the data");

   load.LibraryReference.hLibrary = copy;
   load.LibraryReference.PipelineIndex = 0;
   log_begin();
   pipe_gfx_compiles = 0;
   errors_before = pipe_error_count;
   hit = pipe_create_gfx_pso_args(&load, load_mem);
   CHECK(pipe_gfx_compiles == 1,
         "the library miss compiles the stages once");
   CHECK(!log_contains("pipeline library hit"),
         "the library miss writes no hit line");
   CHECK(log_contains("not used: ") && log_contains(want_field),
         "the library miss names the field that differs");
   CHECK(pipe_error_count == errors_before,
         "the library miss reports no error to the runtime");

   d3d12_pipeline_destroy(pipe_device_handle(), hit);
   d3d12_pipeline_library_destroy(pipe_device_handle(), copy);
   free(copy_memory);
   free(modified);
   free(data);
   log_sink_off();
}

/* 五种形状的命中与未命中用例。着色器与根签名由本函数建、本函数毁。 */
static void
case_cpso_library_stages(D3D12DDI_HROOTSIGNATURE h_rs)
{
   static unsigned char gs_vs_mem[4096], gs_gs_mem[4096], ps_mem[4096];
   static unsigned char ps_two_mem[4096];
   static unsigned char tri_vs_mem[4096], tri_gs_mem[4096];
   static unsigned char tess_vs_mem[4096], hs_mem[4096], dsh_mem[4096];
   static unsigned char so_vs_mem[4096];
   static unsigned char fxc_vs_mem[4096], fxc_hs_mem[4096], fxc_dsh_mem[4096];
   static unsigned char so16_mem[8192], so20_mem[8192];
   static unsigned char blend_mem[1024], ds_state_mem[1024], raster_mem[1024];
   static const unsigned gs_table[3] = { D3D12_GFX_SHADER_VERTEX,
                                         D3D12_GFX_SHADER_GEOMETRY,
                                         D3D12_GFX_SHADER_PIXEL };
   static const unsigned so_table[2] = { D3D12_GFX_SHADER_VERTEX,
                                         D3D12_GFX_SHADER_PIXEL };
   static const unsigned tess_table[4] = {
      D3D12_GFX_SHADER_VERTEX, D3D12_GFX_SHADER_HULL, D3D12_GFX_SHADER_DOMAIN,
      D3D12_GFX_SHADER_PIXEL
   };
   D3D12DDIARG_SIGNATURE_ENTRY_0012 io[3], cp_two[2], cp_three[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 patch_tri[6], patch_quad[8], ds_out[3];
   D3D12DDI_HBLENDSTATE h_blend;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   D3D12DDI_HSHADER h_gs_vs, h_gs_gs, h_ps, h_ps_two;
   D3D12DDI_HSHADER h_tri_vs, h_tri_gs;
   D3D12DDI_HSHADER h_tess_vs, h_hs, h_dsh;
   D3D12DDI_HSHADER h_so_vs;
   D3D12DDI_HSHADER h_fxc_vs, h_fxc_hs, h_fxc_dsh;
   D3D12DDI_HSHADER h_so16, h_so20;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 store, load;

   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_ds = pipe_create_depth_stencil_state(ds_state_mem, sizeof(ds_state_mem));
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));
   pipe_signature_entry(&cp_two[0], 1 /* SV_Position */, 0, 0xf);
   pipe_signature_entry(&cp_two[1], 0 /* TEXCOORD0 */, 1, 0x3);
   cp_three[0] = cp_two[0];
   cp_three[1] = cp_two[1];
   pipe_signature_entry(&cp_three[2], 0 /* TEXCOORD1 */, 2, 0xf);
   pipe_signature_entry(&patch_tri[0], 13 /* SV_TessFactor */, 0, 0x8);
   pipe_signature_entry(&patch_tri[1], 0 /* USER0 */, 0, 0x1);
   pipe_signature_entry(&patch_tri[2], 0 /* USER1 */, 0, 0x2);
   pipe_signature_entry(&patch_tri[3], 13 /* SV_TessFactor */, 1, 0x8);
   pipe_signature_entry(&patch_tri[4], 13 /* SV_TessFactor */, 2, 0x8);
   pipe_signature_entry(&patch_tri[5], 14 /* SV_InsideTessFactor */, 3, 0x1);
   pipe_signature_entry(&patch_quad[0], 13 /* SV_TessFactor */, 0, 0x8);
   pipe_signature_entry(&patch_quad[1], 0 /* USER0 */, 0, 0x1);
   pipe_signature_entry(&patch_quad[2], 0 /* USER1 */, 0, 0x2);
   pipe_signature_entry(&patch_quad[3], 13 /* SV_TessFactor */, 1, 0x8);
   pipe_signature_entry(&patch_quad[4], 13 /* SV_TessFactor */, 2, 0x8);
   pipe_signature_entry(&patch_quad[5], 13 /* SV_TessFactor */, 3, 0x8);
   pipe_signature_entry(&patch_quad[6], 14 /* SV_InsideTessFactor */, 4, 0x1);
   pipe_signature_entry(&patch_quad[7], 14 /* SV_InsideTessFactor */, 5, 0x1);
   ds_out[0] = cp_two[0];
   ds_out[1] = cp_two[1];
   pipe_signature_entry(&ds_out[2], 5 /* SV_ViewportArrayIndex */, 2, 0x1);

   /* 只有几何段（三角形）：GEOMETRY 的语料原样转发 SV_Position。 */
   io[0] = cp_two[0];
   io[1] = cp_two[1];
   pipe_signature_entry(&io[2], 0 /* TEXCOORD1 */, 1, 0xc);
   h_gs_vs = pipe_create_shader_io(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO], gs_vs_mem, h_rs,
      NULL, 0, io, 3);
   h_gs_gs = pipe_create_shader_io(
      D3D12_DXIL_SHADER_GEOMETRY,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PATCH3], gs_gs_mem, h_rs, io,
      3, io, 3);
   h_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                             ps_mem, h_rs, NULL, 0);
   h_ps_two = pipe_create_shader_io(
      D3D12_DXIL_SHADER_PIXEL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE], ps_two_mem, h_rs,
      cp_two, 2, NULL, 0);
   /* 简单的几何段（三角形、输入不是补丁）：拓扑为 POINT 的未命中用例回退编译
    * 后仍能建成。 */
   h_tri_vs = pipe_create_shader(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], tri_vs_mem, h_rs,
      NULL, 0);
   h_tri_gs = pipe_create_shader_io(
      D3D12_DXIL_SHADER_GEOMETRY,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH], tri_gs_mem, h_rs,
      cp_two, 1, cp_two, 1);

   /* 只有几何段（三角形）：GEOMETRY 的语料原样转发 SV_Position，补丁控制点数为
    * 0，链接块只有拓扑类型。 */
   {
      D3D12DDIARG_CREATE_PIPELINE_STATE_0099 tri_hit;

      pipe_gfx_args_init(&tri_hit, h_rs, h_tri_vs, h_tri_gs, h_ps, h_blend, h_ds,
                         h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
      gts_hit_case("a geometry stage", &tri_hit,
                   D3D12_PIPELINE_LIBRARY_COMPOSITION_GEOMETRY, 3, gs_table,
                   cpso_link_gs_tri, sizeof(cpso_link_gs_tri),
                   &gts_derived_none,
                   "pipeline library hit: stage composition 0x1, topology type "
                   "3, stages vertex+geometry+pixel");
   }

   pipe_gfx_args_init(&store, h_rs, h_gs_vs, h_gs_gs, h_ps, h_blend, h_ds,
                      h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   store.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   gts_hit_case("a patch geometry stage", &store,
                D3D12_PIPELINE_LIBRARY_COMPOSITION_GEOMETRY, 3, gs_table,
                cpso_link_gs_patch3, sizeof(cpso_link_gs_patch3),
                &gts_derived_gs_patch3,
                "pipeline library hit: stage composition 0x1, topology type 4, "
                "stages vertex+geometry+pixel");

   /* 补丁几何段的未命中用例：段组成去掉几何段、像素段换一份。 */
   load = store;
   load.hGeometryShader = (D3D12DDI_HSHADER){ 0 };
   load.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   gts_miss_case("a load without the geometry stage does not take the entry",
                 &store, load, "stage composition", -1, 0, -1);

   load = store;
   load.hPixelShader = h_ps_two;
   gts_miss_case("a load with another pixel shader does not take the entry",
                 &store, load, "pixel key", -1, 0, -1);

   /* 拓扑类型的未命中用例：三角形条目的拓扑取 POINT。 */
   {
      D3D12DDIARG_CREATE_PIPELINE_STATE_0099 tri_store;

      pipe_gfx_args_init(&tri_store, h_rs, h_tri_vs, h_tri_gs, h_ps, h_blend,
                         h_ds, h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
      load = tri_store;
      load.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT;
      gts_miss_case("a point topology load does not take the triangle entry",
                    &tri_store, load, "topology type", -1, 0, -1);
   }

   /* 反序列化失败：把几何段的序列化字节改坏。第 5 版链接块 112 字节，其后第一段
    * 是顶点段（1900 字节固定部分加它的字节），第二段是几何段。 */
   {
      static unsigned char corrupt_store_mem[32768];
      void *lib_memory;
      D3D12DDI_HPIPELINELIBRARY library;
      D3D12DDI_HPIPELINESTATE pso;
      struct d3d12_pipeline_library_entry_info entry;
      long geometry_payload = -1;

      lib_memory = library_memory();
      if (lib_memory != NULL) {
         library = library_handle(lib_memory);
         CHECK(library_create(lib_memory, NULL, 0, library) == S_OK,
               "an empty library is created for the deserialize case");
         pso = pipe_create_gfx_pso_args(&store, corrupt_store_mem);
         CHECK(d3d12_pipeline_library_add_pipeline_state(
                  pipe_device_handle(), library, pso, 0) == S_OK,
               "the patch geometry pipeline state is stored");
         if (d3d12_pipeline_library_get_entry(library_view(library), 0, &entry) &&
             entry.stage_count == 3)
            geometry_payload = (long)(TEST_LINK_OFFSET +
                                      d3d12_cache_link_bytes_v5(entry.link) +
                                      16u + D3D12_CACHE_KEY_BYTES +
                                      entry.stages[0].size + 16u +
                                      D3D12_CACHE_KEY_BYTES);
         d3d12_pipeline_destroy(pipe_device_handle(), pso);
         d3d12_pipeline_library_destroy(pipe_device_handle(), library);
         free(lib_memory);
         CHECK(geometry_payload >= 0,
               "the geometry payload offset is known");

         load = store;
         gts_miss_case("a broken geometry payload does not deserialize", &store,
                       load, "did not deserialize", -1, 0, geometry_payload);
      }
   }

   /* 细分：三角域、整数划分、顺时针、3 进 3 出。 */
   h_tess_vs = pipe_create_shader_io(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH], tess_vs_mem, h_rs,
      NULL, 0, cp_two, 2);
   h_hs = pipe_create_tess_shader(
      D3D12_DXIL_SHADER_HULL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_PATCH_CONSTS], hs_mem,
      sizeof(hs_mem), h_rs, cp_two, 2, cp_three, 3, patch_tri, 6);
   h_dsh = pipe_create_tess_shader(
      D3D12_DXIL_SHADER_DOMAIN,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_PATCH_CONSTS], dsh_mem,
      sizeof(dsh_mem), h_rs, cp_three, 3, ds_out, 3, patch_tri, 6);
   pipe_gfx_args_init(&store, h_rs, h_tess_vs, (D3D12DDI_HSHADER){ 0 }, h_ps,
                      h_blend, h_ds, h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 },
                      0);
   store.hHullShader = h_hs;
   store.hDomainShader = h_dsh;
   store.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   gts_hit_case("hull and domain stages", &store,
                D3D12_PIPELINE_LIBRARY_COMPOSITION_TESSELLATION, 4, tess_table,
                cpso_link_tess_patch_consts, sizeof(cpso_link_tess_patch_consts),
                &gts_derived_tess_patch_consts,
                "pipeline library hit: stage composition 0x2, topology type 4, "
                "stages vertex+hull+domain+pixel");

   /* 开发板实测的 fxc 外壳（四边形、整数、顺时针、4 进 4 出）配四边形域段。 */
   h_fxc_vs = pipe_create_shader_io(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH], fxc_vs_mem, h_rs,
      NULL, 0, cp_two, 2);
   h_fxc_hs = pipe_create_tess_shader(
      D3D12_DXIL_SHADER_HULL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_FXC_PASSTHROUGH], fxc_hs_mem,
      sizeof(fxc_hs_mem), h_rs, cp_two, 2, cp_two, 2, patch_quad, 8);
   h_fxc_dsh = pipe_create_tess_shader(
      D3D12_DXIL_SHADER_DOMAIN,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_QUAD_FODD_CCW], fxc_dsh_mem,
      sizeof(fxc_dsh_mem), h_rs, cp_two, 2, ds_out, 3, patch_quad, 8);
   pipe_gfx_args_init(&store, h_rs, h_fxc_vs, (D3D12DDI_HSHADER){ 0 }, h_ps,
                      h_blend, h_ds, h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 },
                      0);
   store.hHullShader = h_fxc_hs;
   store.hDomainShader = h_fxc_dsh;
   store.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   gts_hit_case("the fxc hull with a quad domain", &store,
                D3D12_PIPELINE_LIBRARY_COMPOSITION_TESSELLATION, 4, tess_table,
                cpso_link_tess_fxc, sizeof(cpso_link_tess_fxc),
                &gts_derived_tess_fxc,
                "pipeline library hit: stage composition 0x2, topology type 4, "
                "stages vertex+hull+domain+pixel");

   /* 流输出：SV_Position 的 xyzw 写进缓冲 0、步长 16；第二份同样声明、步长 20 的
    * 对象用作未命中用例的请求侧。 */
   {
      D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 so_args;
      D3D12DDIARG_STAGE_IO_SIGNATURES sig;
      D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[1];
      const UINT strides16[1] = { 16 };
      const UINT strides20[1] = { 20 };
      SIZE_T size;

      memset(&sig, 0, sizeof(sig));
      sig.pOutputSignature = cp_two;
      sig.NumOutputSignatureEntries = 1;
      memset(decl, 0, sizeof(decl));
      decl[0].Stream = 0;
      decl[0].OutputSlot = 0;
      decl[0].RegisterIndex = 0;
      decl[0].RegisterMask = 0xf;
      memset(&so_args, 0, sizeof(so_args));
      so_args.CreateShader.hRootSignature = h_rs;
      so_args.CreateShader.pShaderCode =
         (const UINT *)d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION].code;
      so_args.CreateShader.IOSignatures.Standard = &sig;
      so_args.CreateShader.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
      so_args.CreateShader.LibraryReference.hLibrary.pDrvPrivate = NULL;
      memcpy(so_args.CreateShader.ShaderCodeHash.Hash, pipe_zero_hash,
             sizeof(pipe_zero_hash));
      so_args.pOutputStreamDecl = decl;
      so_args.NumEntries = 1;
      so_args.RasterizedStream = 0;

      so_args.BufferStridesInBytes = strides16;
      so_args.NumStrides = 1;
      size = d3d12_shader_calc_private_stream_output_size(pipe_device_handle(),
                                                          &so_args);
      CHECK(size > 0 && size <= sizeof(so16_mem),
            "the stride 16 stream output shader private size is known");
      memset(so16_mem, 0, sizeof(so16_mem));
      memset(&h_so16, 0, sizeof(h_so16));
      h_so16.pDrvPrivate = so16_mem;
      if (size > 0 && size <= sizeof(so16_mem))
         d3d12_shader_create_stream_output(pipe_device_handle(), &so_args,
                                           h_so16);

      so_args.BufferStridesInBytes = strides20;
      size = d3d12_shader_calc_private_stream_output_size(pipe_device_handle(),
                                                          &so_args);
      CHECK(size > 0 && size <= sizeof(so20_mem),
            "the stride 20 stream output shader private size is known");
      memset(so20_mem, 0, sizeof(so20_mem));
      memset(&h_so20, 0, sizeof(h_so20));
      h_so20.pDrvPrivate = so20_mem;
      if (size > 0 && size <= sizeof(so20_mem))
         d3d12_shader_create_stream_output(pipe_device_handle(), &so_args,
                                           h_so20);
   }
   h_so_vs = pipe_create_shader_io(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], so_vs_mem, h_rs,
      NULL, 0, cp_two, 1);
   pipe_gfx_args_init(&store, h_rs, h_so_vs, h_so16, h_ps, h_blend, h_ds,
                      h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   gts_hit_case("a stream output table", &store,
                D3D12_PIPELINE_LIBRARY_COMPOSITION_STREAM_OUTPUT, 2, so_table,
                cpso_link_so_vs_position, sizeof(cpso_link_so_vs_position),
                &gts_derived_none,
                "pipeline library hit: stage composition 0x4, topology type 3, "
                "stages vertex+pixel");

   /* 流输出的未命中用例：请求侧的步长为 20；条目的 RasterizedStream 为
    * "未指定光栅化流"（0xFFFFFFFF）。 */
   load = store;
   load.hGeometryShader = h_so20;
   gts_miss_case("a stride 20 load does not take the stride 16 entry", &store,
                 load, "stream output stride", -1, 0, -1);
   load = store;
   gts_miss_case("a rasterized stream 0xffffffff entry does not match the request",
                 &store, load, "rasterized stream", 36, 0xffffffffu, -1);

   d3d12_shader_destroy(pipe_device_handle(), h_so20);
   d3d12_shader_destroy(pipe_device_handle(), h_so16);
   d3d12_shader_destroy(pipe_device_handle(), h_so_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_fxc_dsh);
   d3d12_shader_destroy(pipe_device_handle(), h_fxc_hs);
   d3d12_shader_destroy(pipe_device_handle(), h_fxc_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_dsh);
   d3d12_shader_destroy(pipe_device_handle(), h_hs);
   d3d12_shader_destroy(pipe_device_handle(), h_tess_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_ps_two);
   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_shader_destroy(pipe_device_handle(), h_tri_gs);
   d3d12_shader_destroy(pipe_device_handle(), h_tri_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_gs_gs);
   d3d12_shader_destroy(pipe_device_handle(), h_gs_vs);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
}

/* ---- 按用户态的 LibraryReference 换用三类（T11） ---------------------------- */

/* 一条按段存的条目换成编译结果：同一描述先直接建、存库、序列化、建新库，再以
 * LibraryReference 载入。命中时编译入口一次也不进，命中行带变体数、建成行带
 * in N us，摘要与直接建的逐字段相同，各份各段的序列化字节也相同。 */
static void
cpso_swap_hit_case(const char *what,
                   const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *store,
                   unsigned expect_composition, unsigned expect_variants,
                   const unsigned *stage_table, unsigned stage_count,
                   const char *want_hit_line)
{
   static unsigned char direct_mem[32768];
   static unsigned char load_mem[32768];
   void *lib_memory, *copy_memory = NULL;
   D3D12DDI_HPIPELINELIBRARY library, copy;
   D3D12DDI_HPIPELINESTATE direct, hit;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 load;
   struct d3d12_pipeline_gfx_info direct_info, hit_info;
   struct d3d12_pipeline_library_entry_info entry;
   unsigned char *data;
   SIZE_T size = 0;
   unsigned v, i;

   printf("  -- case: %s is taken from the library\n", what);
   log_begin();
   pipe_gfx_compiles = 0;

   lib_memory = library_memory();
   if (lib_memory == NULL)
      return;
   library = library_handle(lib_memory);
   CHECK(library_create(lib_memory, NULL, 0, library) == S_OK,
         "an empty library is created for the swap case");

   direct = pipe_create_gfx_pso_args(store, direct_mem);
   CHECK(pipe_gfx_compiles == expect_variants,
         "the stored pipeline state enters the graphics compiler once per "
         "variant");
   CHECK(d3d12_pipeline_library_add_pipeline_state(pipe_device_handle(), library,
                                                   direct, 0) == S_OK,
         "the pipeline state is stored and S_OK is returned");
   CHECK(d3d12_pipeline_library_get_entry(library_view(library), 0, &entry) &&
            entry.composition == expect_composition &&
            entry.variant_count == expect_variants &&
            entry.stage_count == stage_count,
         "the entry stores the stage composition and the variant count");
   for (i = 0; i < stage_count && i < D3D12_PIPELINE_LIBRARY_MAX_STAGES; i++)
      CHECK(entry.stages[i].stage == stage_table[i],
            "the entry stage table matches the request one");

   data = library_serialize(library, &size);
   copy_memory = library_memory();
   if (data != NULL && copy_memory != NULL) {
      copy = library_handle(copy_memory);
      CHECK(library_create(copy_memory, data, size, copy) == S_OK,
            "a new library is built from the serialized data");

      load = *store;
      load.LibraryReference.hLibrary = copy;
      load.LibraryReference.PipelineIndex = 0;
      pipe_gfx_compiles = 0;
      hit = pipe_create_gfx_pso_args(&load, load_mem);
      CHECK(pipe_gfx_compiles == 0,
            "the library hit does not enter the graphics compiler");
      CHECK(log_contains(want_hit_line),
            "the hit line names the stage composition, the topology type, the "
            "stages and the variant count");
      CHECK(!log_contains("not used:"),
            "the library hit writes no fallback reason");
      CHECK(log_contains(", pipeline library hit in ") &&
            log_contains(" us"),
            "the built line records the library lookup time");

      CHECK(d3d12_pipeline_gfx_get_info(direct.pDrvPrivate, &direct_info) &&
               d3d12_pipeline_gfx_get_info(hit.pDrvPrivate, &hit_info),
            "both graphics pipeline states report their summary");
      CHECK(memcmp(&direct_info, &hit_info, sizeof(direct_info)) == 0,
            "the library summary equals the direct one byte for byte");

      for (v = 0; v < expect_variants; v++) {
         for (i = 0; i < stage_count; i++) {
            CHECK(d3d12_pipeline_gfx_get_stage_shader_variant(
                     hit.pDrvPrivate, v, stage_table[i]) != NULL &&
                     pipe_shader_bytes_equal(
                        d3d12_pipeline_gfx_get_stage_shader_variant(
                           direct.pDrvPrivate, v, stage_table[i]),
                        d3d12_pipeline_gfx_get_stage_shader_variant(
                           hit.pDrvPrivate, v, stage_table[i])),
                  "each library variant stage serializes to the same bytes as "
                  "the direct one");
         }
      }
      d3d12_pipeline_destroy(pipe_device_handle(), hit);
      d3d12_pipeline_library_destroy(pipe_device_handle(), copy);
   }
   free(copy_memory);
   free(data);

   d3d12_pipeline_destroy(pipe_device_handle(), direct);
   d3d12_pipeline_library_destroy(pipe_device_handle(), library);
   free(lib_memory);
   log_sink_off();
}

/* 一条按段存的条目与请求方不符：按未命中编译 expect_compiles 次、返回 S_OK，
 * 写一行 not used 的原因并带 want_field。corrupt_variant 不小于 0 时先把这一份
 * 这一段的序列化字节改坏四个字节并重算校验和（反序列化失败用例）；此时
 * expect_release 是已反序列化的各份在失败时经后端交回的调用次数。 */
static void
cpso_swap_miss_case(const char *what,
                    const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *store,
                    const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *request,
                    const char *want_field, unsigned expect_compiles,
                    int corrupt_variant, int corrupt_index,
                    unsigned expect_release)
{
   static unsigned char store_mem[32768];
   static unsigned char load_mem[32768];
   void *lib_memory, *copy_memory = NULL;
   D3D12DDI_HPIPELINELIBRARY library, copy;
   D3D12DDI_HPIPELINESTATE stored, hit;
   struct d3d12_pipeline_library_entry_info entry;
   struct d3d12_pipeline_library_variant_stage variant_stage;
   unsigned char *data, *modified = NULL;
   SIZE_T size = 0;
   long corrupt_at = -1;
   unsigned destroys_before;
   unsigned v, i;
   int errors_before;

   printf("  -- case: %s\n", what);
   log_begin();
   pipe_gfx_compiles = 0;
   errors_before = pipe_error_count;

   lib_memory = library_memory();
   if (lib_memory == NULL)
      return;
   library = library_handle(lib_memory);
   CHECK(library_create(lib_memory, NULL, 0, library) == S_OK,
         "an empty library is created for the miss case");
   stored = pipe_create_gfx_pso_args(store, store_mem);
   CHECK(d3d12_pipeline_library_add_pipeline_state(pipe_device_handle(), library,
                                                   stored, 0) == S_OK,
         "the pipeline state is stored for the miss case");
   CHECK(d3d12_pipeline_library_get_entry(library_view(library), 0, &entry),
         "the stored entry is found");

   /* 第 corrupt_variant 份第 corrupt_index 段的序列化字节在数据里的偏移：条目
    * 头 24 字节、链接块、第 0 份各段（16 + 键 + 字节），其后各份（16 + 字节）。 */
   if (corrupt_variant >= 0) {
      long base = (long)TEST_LINK_OFFSET;

      if (entry.link != NULL)
         base += (long)d3d12_cache_link_bytes_v5(entry.link);
      for (i = 0; i < entry.stage_count; i++)
         base += (long)(16u + D3D12_CACHE_KEY_BYTES + entry.stages[i].size);
      for (v = 1; v <= (unsigned)corrupt_variant; v++) {
         for (i = 0; i < entry.stage_count; i++) {
            if (!d3d12_pipeline_library_get_variant_stage(
                   library_view(library), 0, v, i, &variant_stage))
               break;
            if (v == (unsigned)corrupt_variant &&
                i == (unsigned)corrupt_index)
               corrupt_at = base + 16;
            base += (long)(16u + variant_stage.size);
         }
      }
   }

   data = library_serialize(library, &size);
   copy_memory = library_memory();
   if (data == NULL || copy_memory == NULL) {
      free(copy_memory);
      free(data);
      d3d12_pipeline_destroy(pipe_device_handle(), stored);
      d3d12_pipeline_library_destroy(pipe_device_handle(), library);
      free(lib_memory);
      return;
   }
   if (corrupt_at >= 0 && (size_t)corrupt_at + 4u <= size) {
      modified = malloc(size);
      CHECK(modified != NULL, "the modified library data is allocated");
      if (modified == NULL) {
         free(copy_memory);
         free(data);
         d3d12_pipeline_destroy(pipe_device_handle(), stored);
         d3d12_pipeline_library_destroy(pipe_device_handle(), library);
         free(lib_memory);
         return;
      }
      memcpy(modified, data, size);
      d3d12_cache_write_u32(modified + corrupt_at, 0xffffffffu);
      test_entry_checksum(
         modified, D3D12_CACHE_LIBRARY_HEADER_BYTES + 8u,
         (size_t)d3d12_cache_read_u64(modified + D3D12_CACHE_LIBRARY_HEADER_BYTES));
   }
   d3d12_pipeline_destroy(pipe_device_handle(), stored);
   d3d12_pipeline_library_destroy(pipe_device_handle(), library);
   free(lib_memory);
   destroys_before = pipe_gfx_destroys;

   copy = library_handle(copy_memory);
   CHECK(library_create(copy_memory, modified != NULL ? modified : data, size,
                        copy) == S_OK,
         "the library is built from the serialized data");
   CHECK(d3d12_pipeline_library_entry_count(library_view(copy)) == 1,
         "the entry is kept by the library built from the data");

   pipe_gfx_compiles = 0;
   {
      D3D12DDIARG_CREATE_PIPELINE_STATE_0099 load = *request;

      load.LibraryReference.hLibrary = copy;
      load.LibraryReference.PipelineIndex = 0;
      hit = pipe_create_gfx_pso_args(&load, load_mem);
   }
   CHECK(pipe_gfx_compiles == expect_compiles,
         "the library miss compiles the stages as expected");
   CHECK(!log_contains("pipeline library hit"),
         "the library miss writes no hit line");
   CHECK(log_contains("not used: ") && log_contains(want_field),
         "the library miss names the field that differs with both values");
   CHECK(pipe_error_count == errors_before,
         "the library miss reports no error to the runtime");
   CHECK(pipe_gfx_destroys == destroys_before + expect_release,
         "every stage deserialized before the failure is handed back");

   d3d12_pipeline_destroy(pipe_device_handle(), hit);
   d3d12_pipeline_library_destroy(pipe_device_handle(), copy);
   free(copy_memory);
   free(modified);
   free(data);
   log_sink_off();
}

/* 网格条目的摘要入口回 E_FAIL：已反序列化的各份全部交回，按未命中编译、返回
 * S_OK，写一行原因、不写命中行。 */
static void
cpso_swap_summary_failure(const char *what,
                          const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *store,
                          unsigned expect_compiles)
{
   static unsigned char store_mem[32768];
   static unsigned char load_mem[32768];
   void *lib_memory, *copy_memory = NULL;
   D3D12DDI_HPIPELINELIBRARY library, copy;
   D3D12DDI_HPIPELINESTATE stored, load_pso;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 load;
   unsigned char *data;
   SIZE_T size = 0;
   unsigned destroys_before;
   int errors_before;

   printf("  -- case: %s\n", what);
   log_begin();
   pipe_gfx_compiles = 0;
   errors_before = pipe_error_count;

   lib_memory = library_memory();
   if (lib_memory == NULL)
      return;
   library = library_handle(lib_memory);
   CHECK(library_create(lib_memory, NULL, 0, library) == S_OK,
         "an empty library is created for the summary failure case");
   stored = pipe_create_gfx_pso_args(store, store_mem);
   CHECK(d3d12_pipeline_library_add_pipeline_state(pipe_device_handle(), library,
                                                   stored, 0) == S_OK,
         "the pipeline state is stored for the summary failure case");
   data = library_serialize(library, &size);
   copy_memory = library_memory();
   if (data == NULL || copy_memory == NULL) {
      free(copy_memory);
      free(data);
      d3d12_pipeline_destroy(pipe_device_handle(), stored);
      d3d12_pipeline_library_destroy(pipe_device_handle(), library);
      free(lib_memory);
      return;
   }
   d3d12_pipeline_destroy(pipe_device_handle(), stored);
   d3d12_pipeline_library_destroy(pipe_device_handle(), library);
   free(lib_memory);
   destroys_before = pipe_gfx_destroys;

   copy = library_handle(copy_memory);
   CHECK(library_create(copy_memory, data, size, copy) == S_OK,
         "the library is built from the serialized data");
   pipe_shader = *pipe_backend.shader;
   pipe_shader.gfx_shader_cache_info = pipe_failing_gfx_shader_cache_info;
   pipe_backend.shader = &pipe_shader;
   load = *store;
   load.LibraryReference.hLibrary = copy;
   load.LibraryReference.PipelineIndex = 0;
   pipe_gfx_compiles = 0;
   load_pso = pipe_create_gfx_pso_args(&load, load_mem);
   pipe_shader = *pipe_backend.shader;
   pipe_shader.gfx_shader_cache_info =
      d3d12_device_backend_panvk.shader->gfx_shader_cache_info;
   pipe_backend.shader = &pipe_shader;
   CHECK(pipe_gfx_compiles == expect_compiles,
         "the failing summary falls back to compiling every variant");
   CHECK(!log_contains("pipeline library hit"),
         "the failing summary writes no hit line");
   CHECK(log_contains("not used: ") && log_contains("summary"),
         "the failing summary names the field that failed");
   CHECK(pipe_error_count == errors_before,
         "the summary fallback reports no error to the runtime");
   CHECK(pipe_gfx_destroys == destroys_before + expect_compiles,
         "every stage deserialized before the summary failure is handed back");

   d3d12_pipeline_destroy(pipe_device_handle(), load_pso);
   d3d12_pipeline_library_destroy(pipe_device_handle(), copy);
   free(copy_memory);
   free(data);
   log_sink_off();
}

/* 六例命中与五类未命中。着色器、状态对象与语料与本文件其余用例同一份；位置表
 * 取开发板实测的 vinst_mask 与同层两视图，网格语料取 ms_tri 与 as_basic +
 * ms_payload，补空片元段取 dbt_occlusion。建管线对这三类查库（段组成与设备
 * 条件在查库之后判）：六例命中都成立，编译次数为 0，带份数的命中行出现；五类
 * 未命中里视图段、阶段表、段组成与反序列化的原因行都出现。 */
static void
case_cpso_library_swap(D3D12DDI_HROOTSIGNATURE h_rs)
{
   static unsigned char vs_mem[4096], ps_mem[4096];
   static unsigned char mesh_mem[8192], mesh2_mem[8192], amp_mem[8192];
   static unsigned char ps_mesh_mem[8192];
   static unsigned char blend_mem[1024], ds_mem[1024], raster_mem[1024];
   static unsigned char bounds_zero_mem[1024];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1], vtx_out[2], ps_in[1];
   D3D12DDI_VIEW_INSTANCE_LOCATION same_layer[2], swapped[2];
   D3D12DDI_HBLENDSTATE h_blend;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds, h_bounds_zero;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   D3D12DDI_HSHADER h_vs, h_ps, h_mesh, h_mesh2, h_amp, h_ps_mesh;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 base, store, load;
   static const unsigned vp_table[2] = { D3D12_GFX_SHADER_VERTEX,
                                         D3D12_GFX_SHADER_PIXEL };
   static const unsigned mesh_table[2] = { D3D12_GFX_SHADER_MESH,
                                           D3D12_GFX_SHADER_PIXEL };
   static const unsigned amp_table[3] = { D3D12_GFX_SHADER_TASK,
                                          D3D12_GFX_SHADER_MESH,
                                          D3D12_GFX_SHADER_PIXEL };

   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_ds = pipe_create_depth_stencil_state(ds_mem, sizeof(ds_mem));
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));
   h_bounds_zero = pipe_create_depth_bounds_state_write(
      bounds_zero_mem, sizeof(bounds_zero_mem), 0);
   pipe_signature_entry(&vs_out[0], 1 /* SV_Position */, 0, 0xf);
   h_vs = pipe_create_shader(D3D12_DXIL_SHADER_VERTEX,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                             vs_mem, h_rs, vs_out, 1);
   h_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                             ps_mem, h_rs, NULL, 0);
   pipe_signature_entry(&vtx_out[0], 1 /* SV_Position */, 0, 0xf);
   pipe_signature_entry(&vtx_out[1], 0 /* COLOR0 */, 1, 0xf);
   pipe_signature_entry(&ps_in[0], 0 /* COLOR0 */, 1, 0xf);
   h_mesh = pipe_create_mesh_shader(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_TRI],
                                    mesh_mem, h_rs, vtx_out, 2, NULL, 0);
   h_mesh2 = pipe_create_mesh_shader(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_PAYLOAD], mesh2_mem, h_rs,
      vtx_out, 2, NULL, 0);
   h_amp = pipe_create_amplification_shader(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_AS_BASIC], amp_mem, h_rs);
   h_ps_mesh = pipe_create_shader_io(
      D3D12_DXIL_SHADER_PIXEL, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_PS_MESH_COLOR],
      ps_mesh_mem, h_rs, ps_in, 1, NULL, 0);

   /* 1. vinst_mask：两个视图、层 0/1、带掩码标志，编三份。 */
   pipe_gfx_args_init(&base, h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps, h_blend,
                      h_ds, h_raster, (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);
   store = base;
   pipe_gfx_args_view_instancing(
      &store, 2, D3D12DDI_VIEW_INSTANCING_FLAG_ENABLE_VIEW_INSTANCE_MASKING);
   cpso_swap_hit_case("the vinst_mask pipeline state", &store,
                      D3D12_PIPELINE_LIBRARY_COMPOSITION_VIEW_INSTANCING, 3,
                      vp_table, 2,
                      "pipeline library hit: stage composition 0x8, topology "
                      "type 3, stages vertex+pixel with 3 variant(s)");

   /* 2. 同层两视图：层 0/0，逐视图展开编两份。 */
   same_layer[0].ViewportArrayIndex = 0;
   same_layer[0].RenderTargetArrayIndex = 0;
   same_layer[1].ViewportArrayIndex = 0;
   same_layer[1].RenderTargetArrayIndex = 0;
   store = base;
   store.ViewInstancingDesc.ViewInstanceCount = 2;
   store.ViewInstancingDesc.pViewInstanceLocations = same_layer;
   store.ViewInstancingDesc.Flags = D3D12DDI_VIEW_INSTANCING_FLAG_NONE;
   cpso_swap_hit_case("the same layer pipeline state", &store,
                      D3D12_PIPELINE_LIBRARY_COMPOSITION_VIEW_INSTANCING, 2,
                      vp_table, 2,
                      "pipeline library hit: stage composition 0x8, topology "
                      "type 3, stages vertex+pixel with 2 variant(s)");

   /* 3. ms_tri：网格加像素，没有放大段。 */
   store = base;
   store.hVertexShader = (D3D12DDI_HSHADER){ 0 };
   store.hPixelShader = h_ps_mesh;
   store.hMeshShader = h_mesh;
   cpso_swap_hit_case("the ms_tri pipeline state", &store,
                      D3D12_PIPELINE_LIBRARY_COMPOSITION_MESH, 1,
                      mesh_table, 2,
                      "pipeline library hit: stage composition 0x20, topology "
                      "type 0, stages mesh+pixel");

   /* 4. as_basic + ms_payload：放大、网格与像素三段。 */
   store.hMeshShader = h_mesh2;
   store.hAmplificationShader = h_amp;
   cpso_swap_hit_case("the as_basic+ms_payload pipeline state", &store,
                      D3D12_PIPELINE_LIBRARY_COMPOSITION_MESH, 1,
                      amp_table, 3,
                      "pipeline library hit: stage composition 0x20, topology "
                      "type 0, stages amplification+mesh+pixel");

   /* 5. 网格加视图实例化：段组成 0x28，两个视图层 0/1，编一份。 */
   store = base;
   store.hVertexShader = (D3D12DDI_HSHADER){ 0 };
   store.hPixelShader = h_ps_mesh;
   store.hMeshShader = h_mesh;
   store.ViewInstancingDesc.ViewInstanceCount = 2;
   store.ViewInstancingDesc.pViewInstanceLocations = pipe_vinst_locations;
   store.ViewInstancingDesc.Flags = D3D12DDI_VIEW_INSTANCING_FLAG_NONE;
   cpso_swap_hit_case("the mesh pipeline state with view instancing", &store,
                      D3D12_PIPELINE_LIBRARY_COMPOSITION_MESH |
                         D3D12_PIPELINE_LIBRARY_COMPOSITION_VIEW_INSTANCING, 1,
                      mesh_table, 2,
                      "pipeline library hit: stage composition 0x28, topology "
                      "type 0, stages mesh+pixel with 1 variant(s)");

   /* 6. dbt_occlusion：没有像素着色器、深度范围测试补出的空片元段。 */
   store = base;
   store.NumRenderTargets = 0;
   store.DSVFormat = DXGI_FORMAT_D32_FLOAT;
   store.hPixelShader = (D3D12DDI_HSHADER){ 0 };
   store.hDepthStencilState = h_bounds_zero;
   cpso_swap_hit_case("the dbt_occlusion pipeline state", &store,
                      D3D12_PIPELINE_LIBRARY_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL,
                      1, vp_table, 2,
                      "pipeline library hit: stage composition 0x10, topology "
                      "type 3, stages vertex+pixel");

   /* 未命中 1：条目层号 (0,1)、请求层号 (1,0)，视图号表 0x4 对 0x1。 */
   store = base;
   pipe_gfx_args_view_instancing(&store, 2, D3D12DDI_VIEW_INSTANCING_FLAG_NONE);
   swapped[0].ViewportArrayIndex = 0;
   swapped[0].RenderTargetArrayIndex = 1;
   swapped[1].ViewportArrayIndex = 0;
   swapped[1].RenderTargetArrayIndex = 0;
   load = store;
   load.ViewInstancingDesc.pViewInstanceLocations = swapped;
   cpso_swap_miss_case("a swapped layer request does not take the entry", &store,
                       &load,
                       "view index table differs (entry 0x4, request 0x1)", 1,
                       -1, -1, 0);

   /* 未命中 2：网格请求不带放大段，条目带。 */
   store = base;
   store.hVertexShader = (D3D12DDI_HSHADER){ 0 };
   store.hPixelShader = h_ps_mesh;
   store.hMeshShader = h_mesh2;
   store.hAmplificationShader = h_amp;
   load = store;
   load.hAmplificationShader = (D3D12DDI_HSHADER){ 0 };
   cpso_swap_miss_case("a mesh request without amplification does not take the "
                       "entry", &store, &load, "stage table", 1, -1, -1, 0);

   /* 未命中 3：补空片元段的请求对应用像素段（段组成 0x10）的条目。 */
   store = base;
   load = store;
   load.hPixelShader = (D3D12DDI_HSHADER){ 0 };
   load.NumRenderTargets = 0;
   load.DSVFormat = DXGI_FORMAT_D32_FLOAT;
   load.hDepthStencilState = h_bounds_zero;
   cpso_swap_miss_case("a depth bounds request does not take the two stage entry",
                       &store, &load,
                       "stage composition differs (entry 0x0, request 0x10)", 1,
                       -1, -1, 0);

   /* 未命中 4：vinst_mask 条目的第 2 份像素段载荷改坏：反序列化失败，已建出的
    * 两份交回，仍然编译三份、返回 S_OK。 */
   store = base;
   pipe_gfx_args_view_instancing(
      &store, 2, D3D12DDI_VIEW_INSTANCING_FLAG_ENABLE_VIEW_INSTANCE_MASKING);
   cpso_swap_miss_case("a broken second variant payload does not deserialize",
                       &store, &store, "did not deserialize", 3, 1, 1, 2);

   /* 未命中 5：网格条目的摘要入口回 E_FAIL，三份都已建出时交回（这里一份）。 */
   store = base;
   store.hVertexShader = (D3D12DDI_HSHADER){ 0 };
   store.hPixelShader = h_ps_mesh;
   store.hMeshShader = h_mesh;
   cpso_swap_summary_failure("a failing mesh summary falls back to compiling",
                             &store, 1);

   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_bounds_zero);
   d3d12_shader_destroy(pipe_device_handle(), h_ps_mesh);
   d3d12_shader_destroy(pipe_device_handle(), h_amp);
   d3d12_shader_destroy(pipe_device_handle(), h_mesh2);
   d3d12_shader_destroy(pipe_device_handle(), h_mesh);
   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_shader_destroy(pipe_device_handle(), h_vs);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
}
static void
case_cpso_library_summary_fallback(D3D12DDI_HROOTSIGNATURE h_rs)
{
   static unsigned char vs_mem[4096], ps_mem[4096], so_mem[8192];
   static unsigned char blend_mem[1024], ds_state_mem[1024], raster_mem[1024];
   static unsigned char store_mem[32768], load_mem[32768];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 store, load;
   D3D12DDI_HSHADER h_vs, h_ps, h_so;
   D3D12DDI_HBLENDSTATE h_blend;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   D3D12DDI_HPIPELINESTATE stored, hit;
   D3D12DDI_HPIPELINELIBRARY library, copy;
   void *lib_memory, *copy_memory;
   unsigned char *data;
   SIZE_T size = 0;
   int errors_before;

   printf("  -- case: a failing summary entry falls back to compiling\n");
   pipe_signature_entry(&vs_out[0], 1 /* SV_Position */, 0, 0xf);
   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_ds = pipe_create_depth_stencil_state(ds_state_mem, sizeof(ds_state_mem));
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));
   h_vs = pipe_create_shader(D3D12_DXIL_SHADER_VERTEX,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                             vs_mem, h_rs, vs_out, 1);
   h_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                             ps_mem, h_rs, NULL, 0);
   {
      D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 so_args;
      D3D12DDIARG_STAGE_IO_SIGNATURES sig;
      D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[1];
      const UINT strides[1] = { 16 };
      SIZE_T so_size;

      memset(&sig, 0, sizeof(sig));
      sig.pOutputSignature = vs_out;
      sig.NumOutputSignatureEntries = 1;
      memset(decl, 0, sizeof(decl));
      decl[0].RegisterMask = 0xf;
      memset(&so_args, 0, sizeof(so_args));
      so_args.CreateShader.hRootSignature = h_rs;
      so_args.CreateShader.pShaderCode =
         (const UINT *)d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION].code;
      so_args.CreateShader.IOSignatures.Standard = &sig;
      so_args.CreateShader.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
      so_args.CreateShader.LibraryReference.hLibrary.pDrvPrivate = NULL;
      memcpy(so_args.CreateShader.ShaderCodeHash.Hash, pipe_zero_hash,
             sizeof(pipe_zero_hash));
      so_args.pOutputStreamDecl = decl;
      so_args.NumEntries = 1;
      so_args.BufferStridesInBytes = strides;
      so_args.NumStrides = 1;
      so_args.RasterizedStream = 0;
      so_size = d3d12_shader_calc_private_stream_output_size(
         pipe_device_handle(), &so_args);
      CHECK(so_size > 0 && so_size <= sizeof(so_mem),
            "the stream output shader private size is known");
      memset(so_mem, 0, sizeof(so_mem));
      memset(&h_so, 0, sizeof(h_so));
      h_so.pDrvPrivate = so_mem;
      if (so_size > 0 && so_size <= sizeof(so_mem))
         d3d12_shader_create_stream_output(pipe_device_handle(), &so_args, h_so);
   }
   pipe_gfx_args_init(&store, h_rs, h_vs, h_so, h_ps, h_blend, h_ds, h_raster,
                      (D3D12DDI_HPIPELINELIBRARY){ 0 }, 0);

   lib_memory = library_memory();
   copy_memory = library_memory();
   if (lib_memory == NULL || copy_memory == NULL) {
      free(lib_memory);
      free(copy_memory);
      goto out;
   }
   library = library_handle(lib_memory);
   CHECK(library_create(lib_memory, NULL, 0, library) == S_OK,
         "an empty library is created for the summary fallback case");
   log_begin();
   pipe_gfx_compiles = 0;
   stored = pipe_create_gfx_pso_args(&store, store_mem);
   CHECK(pipe_gfx_compiles == 1,
         "the stream output pipeline state compiles once");
   CHECK(d3d12_pipeline_library_add_pipeline_state(pipe_device_handle(), library,
                                                   stored, 0) == S_OK,
         "the stream output pipeline state is stored");
   data = library_serialize(library, &size);
   if (data != NULL) {
      copy = library_handle(copy_memory);
      CHECK(library_create(copy_memory, data, size, copy) == S_OK,
            "a new library is built from the serialized data");
      load = store;
      load.LibraryReference.hLibrary = copy;
      load.LibraryReference.PipelineIndex = 0;
      log_begin();
      pipe_gfx_compiles = 0;
      errors_before = pipe_error_count;
      pipe_shader = *pipe_backend.shader;
      pipe_shader.gfx_shader_cache_info = pipe_failing_gfx_shader_cache_info;
      hit = pipe_create_gfx_pso_args(&load, load_mem);
      pipe_shader.gfx_shader_cache_info = d3d12_device_backend_panvk.shader->gfx_shader_cache_info;
      pipe_backend.shader = &pipe_shader;
      CHECK(pipe_gfx_compiles == 1,
            "the failing summary falls back to compiling once");
      CHECK(!log_contains("pipeline library hit"),
            "the failing summary writes no hit line");
      CHECK(log_contains("not used: ") && log_contains("summary"),
            "the failing summary names the field that failed");
      CHECK(pipe_error_count == errors_before,
            "the fallback reports no error to the runtime");
      cpso_check_summary(hit.pDrvPrivate, "the fallback pipeline state compiled");
      d3d12_pipeline_destroy(pipe_device_handle(), hit);
      d3d12_pipeline_library_destroy(pipe_device_handle(), copy);
      free(data);
   }
   d3d12_pipeline_destroy(pipe_device_handle(), stored);
   d3d12_pipeline_library_destroy(pipe_device_handle(), library);
   free(lib_memory);
   free(copy_memory);

out:
   d3d12_shader_destroy(pipe_device_handle(), h_so);
   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_shader_destroy(pipe_device_handle(), h_vs);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
}

/* ---- 收尾 ------------------------------------------------------------------ */

static void
teardown_psos(D3D12DDI_HPIPELINESTATE compute_pso,
              D3D12DDI_HPIPELINESTATE gfx_pso, D3D12DDI_HSHADER h_compute,
              D3D12DDI_HSHADER h_vs, D3D12DDI_HSHADER h_gs,
              D3D12DDI_HSHADER h_ps,
              D3D12DDI_HBLENDSTATE h_blend,
              D3D12DDI_HDEPTHSTENCILSTATE h_ds,
              D3D12DDI_HRASTERIZERSTATE h_raster,
              D3D12DDI_HROOTSIGNATURE h_rs_compute,
              D3D12DDI_HROOTSIGNATURE h_rs_gfx)
{
   d3d12_pipeline_destroy(pipe_device_handle(), gfx_pso);
   d3d12_pipeline_destroy(pipe_device_handle(), compute_pso);
   d3d12_shader_destroy(pipe_device_handle(), h_compute);
   d3d12_shader_destroy(pipe_device_handle(), h_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_gs);
   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs_compute);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs_gfx);
   pipe_device_teardown();
}

int
main(void)
{
   struct panvk_instance *instance = NULL;
   struct panvk_physical_device *phys = NULL;
   struct pan_kmod_dev *preset;
   static unsigned char rsig_compute_mem[8192];
   static unsigned char rsig_gfx_mem[8192];
   static unsigned char shader_compute_mem[4096];
   static unsigned char vs_mem[4096];
   static unsigned char gs_mem[4096];
   static unsigned char ps_mem[4096];
   static unsigned char blend_mem[1024];
   static unsigned char ds_mem[1024];
   static unsigned char raster_mem[1024];
   static unsigned char compute_pso_mem[8192];
   static unsigned char gfx_pso_mem[16384];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
   D3D12DDI_HROOTSIGNATURE h_rs_compute, h_rs_gfx;
   D3D12DDI_HSHADER h_compute, h_vs, h_gs, h_ps;
   D3D12DDI_HBLENDSTATE h_blend;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   D3D12DDI_HPIPELINESTATE compute_pso, gfx_pso;
   VkResult result;
   bool device_built = false;
   bool psos_built = false;

   memset(&lib_layouts, 0, sizeof(lib_layouts));
   d3d12_log_set_sink(log_discard, NULL);
   d3d12_fake_backend_install();
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_fake_kmod_init(&fk);
   fk.props = true;

   printf("D12-CACH-PLIB: the pipeline library object on the real backend\n");

   preset = d3d12_fake_kmod_build_dev(&fk, &fk.full_xport);
   CHECK(preset != NULL, "preset kmod device with real DEV_QUERY replies");
   if (preset == NULL)
      goto out;

   result = panvk_d3d12_internal_instance_create(&instance);
   CHECK(result == VK_SUCCESS && instance != NULL, "internal instance created");
   if (instance == NULL)
      goto out;

   result = panvk_d3d12_internal_physical_device_create(instance, preset, &phys);
   CHECK(result == VK_SUCCESS && phys != NULL, "internal physical device built");
   if (phys == NULL)
      goto out;

   result = panvk_d3d12_internal_logical_device_create(phys, &lib_ldev);
   CHECK(result == VK_SUCCESS && lib_ldev != NULL, "internal logical device "
                                                   "built");
   if (lib_ldev == NULL)
      goto out;

   result = panvk_d3d12_internal_binding_layouts_create(lib_ldev, &lib_layouts);
   CHECK(result == VK_SUCCESS, "four binding layouts created");
   if (result != VK_SUCCESS)
      goto out;

   CHECK(pipe_device_build(phys),
         "pipeline device built on the real backend");
   device_built = true;

   /* 计算管线：一段根常量加一个根 UAV（与着色器缓存的用例同一个语料）。 */
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[0].Constants.ShaderRegister = 0;
   params[0].Constants.RegisterSpace = 0;
   params[0].Constants.Num32BitValues = 4;
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].Descriptor.ShaderRegister = 0;
   params[1].Descriptor.RegisterSpace = 0;
   params[1].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   h_rs_compute = pipe_create_root_signature(rsig_compute_mem, params, 2);
   h_compute = pipe_create_shader(
      D3D12_DXIL_SHADER_COMPUTE,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS],
      shader_compute_mem, h_rs_compute, NULL, 0);
   compute_pso = pipe_create_compute_pso(h_rs_compute, h_compute,
                                         compute_pso_mem);

   /* 图形管线：顶点与像素两段，没有根参数。 */
   h_rs_gfx = pipe_create_root_signature(rsig_gfx_mem, NULL, 0);
   memset(vs_out, 0, sizeof(vs_out));
   vs_out[0].SystemValue = (D3D10_SB_NAME)1; /* SV_Position */
   vs_out[0].Register = 0;
   vs_out[0].Mask = 0xf;
   vs_out[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   vs_out[0].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   h_vs = pipe_create_shader(D3D12_DXIL_SHADER_VERTEX,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                             vs_mem, h_rs_gfx, vs_out, 1);
   h_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                             ps_mem, h_rs_gfx, NULL, 0);
   /* 几何段：输入接顶点段的 SV_Position，输出原样交像素段。 */
   h_gs = pipe_create_shader_io(
      D3D12_DXIL_SHADER_GEOMETRY,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH], gs_mem,
      h_rs_gfx, vs_out, 1, vs_out, 1);
   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_ds = pipe_create_depth_stencil_state(ds_mem, sizeof(ds_mem));
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));
   gfx_pso = pipe_create_gfx_pso(h_rs_gfx, h_vs, h_ps, h_blend, h_ds, h_raster,
                                 gfx_pso_mem);
   psos_built = true;

   case_store_and_reload(compute_pso, gfx_pso);
   /* 用同一份库建管线：计算下标 0 命中（编译 0 次）、不存在的下标
    * 回落编译、图形下标 1 两段都命中（编译 0 次）。 */
   case_library_compute_hit(h_rs_compute, h_compute, compute_pso);
   case_library_compute_missing(h_rs_compute, h_compute);
   case_library_gfx_hit(h_rs_gfx, h_vs, h_ps, h_blend, h_ds, h_raster, gfx_pso);
   case_library_geometry(h_rs_gfx, h_vs, h_gs, h_ps, h_blend, h_ds, h_raster);
   case_library_stream_output(h_rs_gfx, h_vs, h_ps, h_blend, h_ds, h_raster,
                              vs_out);
   case_library_tessellation(h_rs_gfx, h_blend, h_ds, h_raster);
   case_library_view_instancing(h_rs_gfx, h_vs, h_ps, h_blend, h_ds, h_raster);
   case_library_view_instancing_requests(h_rs_gfx, h_vs, h_ps, h_blend, h_ds,
                                         h_raster);
   case_library_wireframe(h_rs_gfx, h_vs, h_ps, h_blend, h_ds);
   case_library_depth_bounds_empty_pixel(h_rs_gfx, h_vs, h_blend, h_ds);
   /* 第 5 版条目：三类按段存、序列化往返与读校验的十二例以上。 */
   case_library_v5_entries(h_rs_gfx, h_vs, h_ps, h_blend, h_ds, h_raster);
   /* 三类各自的库键、按份取段、第 5 版链接记录与七段摘要（管线状态一侧）。 */
   case_cpso_library_keys(h_rs_gfx, h_vs, h_ps, h_blend, h_ds, h_raster);
   /* 五段键与链接记录（不改库条目，只核管线状态这一侧）。 */
   case_cpso_multistage(h_rs_gfx);
   /* 多段条目按 LibraryReference 换用：五种形状的命中、五类不符与第 10 步失败。 */
   case_cpso_library_stages(h_rs_gfx);
   /* 第 5 版三类按段换用：六个命中形状、五类未命中与失败路径的回收。 */
   case_cpso_library_swap(h_rs_gfx);
   case_cpso_library_summary_fallback(h_rs_gfx);
   if (library1_data != NULL) {
      case_header_mutations(library1_data, library1_size);
      case_truncated_entry(library1_data, library1_size);
      case_corrupt_second_stage(library1_data, library1_size);
      case_bad_composition(library1_data, library1_size, 0x24u,
                           "stage composition combination",
                           "an entry carries mesh with geometry");
      case_bad_composition(library1_data, library1_size, 0x40u,
                           "carries stage composition 0x40",
                           "an entry carries an undefined composition bit");
   }

out:
   if (library1.pDrvPrivate != NULL) {
      d3d12_pipeline_library_destroy(pipe_device_handle(), library1);
      free(library1.pDrvPrivate);
   }
   free(library1_data);
   if (psos_built)
      teardown_psos(compute_pso, gfx_pso, h_compute, h_vs, h_gs, h_ps, h_blend,
                    h_ds, h_raster, h_rs_compute, h_rs_gfx);
   else if (device_built)
      pipe_device_teardown();

   if (instance != NULL && lib_ldev != NULL)
      panvk_d3d12_internal_binding_layouts_destroy(lib_ldev, &lib_layouts);
   if (lib_ldev != NULL)
      panvk_d3d12_internal_logical_device_destroy(lib_ldev);
   if (phys != NULL)
      panvk_d3d12_internal_physical_device_destroy(phys);
   if (instance != NULL)
      panvk_d3d12_internal_instance_destroy(instance);

   printf("d3d12_pipeline_library_test: %s (%d checks failed)\n",
          failures ? "FAIL" : "PASS", failures);
   return failures ? 1 : 0;
}
