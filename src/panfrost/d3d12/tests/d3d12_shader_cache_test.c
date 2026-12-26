/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器缓存的查与存单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码是 d3d12_shader_cache.c 与 d3d12_shader_cache.h（模块文档
 * docs/d3d12/cache/shader-cache/）。假的运行时（d3d12_fake_rt.c）给两个缓存回调
 * 与一份进程内缓存，按字节记键与值；着色器用真的 PanVK 逻辑设备编出（假 kmod 设备
 * 上的内部实例、物理设备与逻辑设备，与 d3d12_shader_compile_test 同一套），缓存键
 * 按 d3d12_cache_rules.h 拼——ShaderCodeHash 取开发板实测的一份哈希，字节码长度取
 * 语料里 cs_empty 的字节数，根签名布局的哈希取一份真建出的根签名（1_2 版、四个根参数、
 * 两个描述符范围、一个静态采样器）。
 *
 * 用例：
 *   1. 第一次查同一个键、再存：未命中（运行时的缓存里没有值，回调第一次只问长度，
 *      键长 1884、预置哈希等于 ShaderCodeHash）；存入一次，值长 = 1904 字节头 +
 *      序列化长度，存储项的值就是"条目头 + 序列化字节"（逐字节比对）；再查同一
 *      个键命中，读回的着色器再序列化，字节与第一次相同。
 *   2. 键的六段只改一段（ShaderCodeHash、码流长度、根签名哈希、图形变体键、构建
 *      串、dxil-spirv 版本号）：六次都未命中，存储项不增加；之后原键仍命中。
 *   3. 五类失败各写一行原因、都按未命中处理：取值回调返回失败（同一原因重复只写
 *      一次）、两次之间长度变了、值的条目头魔数被改坏、值被截短（反序列化失败）、
 *      存值回调返回失败（原有存储项不变）。
 *   4. 没有启用缓存：不调回调、未命中；存也不调回调。
 *   5. 参数为空（设备、键、出参）：写一行原因，不调回调。
 *   6. 计数与汇总：上面的活动累计进计数；d3d12_shader_cache_finish 写一行汇总，
 *      之后计数清零；没有缓存活动时再调一次不写行。
 *   7. 设备销毁路径：建一台真设备对象、启用缓存、查一次（未命中），再走
 *      d3d12_device_destroy：日志在未释放计数行之后出现一行缓存汇总，只写一次。
 *      这一组放在最后，因为它会把那台设备拆掉。
 *   8. 建管线时接入缓存（真后端）：同一计算管线建两次，第二次编译
 *      入口不进（计数器），两份管线状态的键、工作组、共享内存、二进制字节数与
 *      序列化字节相同，两次派发都录得进真的命令缓冲；同一图形管线建两次，第二次
 *      两段都不进编译入口；只把采样数从 1 改成 4 再建一次：顶点键不变、像素键变，
 *      两段重编并写一行"只命中一段"的原因；不启用缓存时建两次、两次都编译、缓存
 *      回调不调。
 *   9. 两段配对（端到端，真后端）：同一份顶点着色器按两个哈希建成 VS 与 VS2，
 *      依次建 (VS, PS 缺省)、(VS2, PS noperspective)、(VS, PS noperspective)：
 *      第三份两段都命中、判 NOPERSPECTIVE（0x0 对 0x2）、写一行原因并重编，
 *      汇总计一次配对不符；运行时回 ALREADY_EXISTS 时同一组合再建仍重编；
 *      (VS, PS 缺省) 再建两段命中且相容。0021 与 0118 两种值各走一遍。
 *  10. 反汇编开关经桥传参（真后端，模块文档 docs/d3d12/integration/capture-replay/）：
 *      d3d12_shader_comment_set_asm_capture(true) 之后经后端表的 shader_compile 编出
 *      的计算着色器，经 pipeline_describe 取回时带反汇编；置回 false 再编一次没有
 *      反汇编；用例结束时快照置回 false。段数超过 D3D12_SHADER_COMMENT_STAGES 的段表
 *      交给真后端表的 pipeline_describe：桥回 E_FAIL 并写一行原因，sink 不被调用。
 *
 * 日志走收集用的钩子，断言原因行的原文；末行 PASS (0 checks failed)，退出码非 0
 * 表示失败。
 * 文档：D12-CACH-SHC
 */

#include <stdio.h>
#include <string.h>

#include "d3d12_background.h"
#include "d3d12_asd.h"
#include "d3d12_cache_rules.h"
#include "d3d12_device.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_shader_backend.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_gfx_shader_key.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_shader_cache.h"
#include "d3d12_shader_comment.h"
#include "d3d12_shader_dxil.h"

#include "util/blob.h"
#include "util/u_atomic.h"

#include "d3d12_fake_kmod.h"

#include "panvk_d3d12.h"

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

static char cache_log[64 * 1024];
static size_t cache_log_len;

static void
cache_sink(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (cache_log_len + n + 1 <= sizeof(cache_log)) {
      memcpy(cache_log + cache_log_len, line, n + 1);
      cache_log_len += n;
   }
}

/* 清空日志收集与"只写一次"的登记，之后的用例从第一次写日志开始。 */
static void
cache_log_begin(void)
{
   d3d12_log_reset_for_test();
   d3d12_log_set_sink(cache_sink, NULL);
   cache_log[0] = '\0';
   cache_log_len = 0;
}

static void
cache_log_discard(void)
{
   d3d12_log_set_sink(NULL, NULL);
}

static int
cache_log_contains(const char *sub)
{
   return strstr(cache_log, sub) != NULL;
}

/* 同一段文字在收集到的日志里出现了几次，核对"同一原因只写第一次"。 */
static int
cache_log_times(const char *sub)
{
   const char *p = cache_log;
   size_t n = strlen(sub);
   int count = 0;

   while ((p = strstr(p, sub)) != NULL) {
      count++;
      p += n;
   }
   return count;
}

static void
log_discard(const char *line, void *user)
{
   (void)line;
   (void)user;
}

/* ---- 真的 PanVK 逻辑设备与着色器 -------------------------------------------- */

/* 假 kmod 设备有 1 MiB 的假映射区，放静态区不放栈上。 */
static struct d3d12_fake_kmod fk;

/* 开发板实测的一份 ShaderCodeHash（与翻译单测同一份），配 cs_empty 用。 */
static const unsigned char board_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
   0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
};

/* 根签名的私有内存与句柄：一次只建一个，用例结束时拆掉。 */
#define RSIG_PRIV_BYTES 8192

static union {
   unsigned char bytes[RSIG_PRIV_BYTES];
   void *p;
   long long ll;
   double d;
} rsig_priv;

/* 根签名带静态采样器时建立要用设备编码并经后端表建集合：用假运行时的设备
 * （d3d12_fake_rt_test_device，装着假后端表），与 PanVK 一侧的内部设备互不相干。 */
static D3D12DDI_HDEVICE
rsig_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = d3d12_fake_rt_test_device();
   return hDevice;
}

static D3D12DDI_HROOTSIGNATURE
rsig_handle(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature;

   memset(&hRootSignature, 0, sizeof(hRootSignature));
   hRootSignature.pDrvPrivate = rsig_priv.bytes;
   return hRootSignature;
}

/* 建一份 1_2 版的根签名：一个带两个范围的描述符表、一段根常量、一个根 CBV、
 * 一个根 UAV（带 DATA_VOLATILE）、一个静态采样器。字段取 d3d12_root_signature_test.c
 * 的典型签名与 d3d12_cache_rules_test.c 的 typical_rsig。 */
static const struct d3d12_root_signature *
rsig_create(void)
{
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];
   D3D12DDI_ROOT_PARAMETER_0013 params[4];
   D3D12DDI_STATIC_SAMPLER_0100 sampler;
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;

   memset(ranges, 0, sizeof(ranges));
   ranges[0].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   ranges[0].NumDescriptors = 8u;
   ranges[0].BaseShaderRegister = 0u;
   ranges[0].RegisterSpace = 0u;
   ranges[0].Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;
   ranges[0].OffsetInDescriptorsFromTableStart = 0u;
   ranges[1].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER;
   ranges[1].NumDescriptors = 2u;
   ranges[1].BaseShaderRegister = 0u;
   ranges[1].RegisterSpace = 0u;
   ranges[1].Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;
   ranges[1].OffsetInDescriptorsFromTableStart = 8u;

   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[0].DescriptorTable.NumDescriptorRanges = 2u;
   params[0].DescriptorTable.pDescriptorRanges = ranges;
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;
   params[1].Constants.ShaderRegister = 0u;
   params[1].Constants.RegisterSpace = 0u;
   params[1].Constants.Num32BitValues = 8u;
   params[2].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   params[2].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_VERTEX;
   params[2].Descriptor.ShaderRegister = 0u;
   params[2].Descriptor.RegisterSpace = 0u;
   params[2].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   params[3].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   params[3].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[3].Descriptor.ShaderRegister = 1u;
   params[3].Descriptor.RegisterSpace = 0u;
   params[3].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_DATA_VOLATILE;

   memset(&sampler, 0, sizeof(sampler));
   sampler.ShaderRegister = 0u;
   sampler.RegisterSpace = 0u;
   sampler.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = 4u;
   rs.pRootParameters = params;
   rs.NumStaticSamplers = 1u;
   rs.pStaticSamplers = &sampler;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1u;
   memset(rsig_priv.bytes, 0x5a, sizeof(rsig_priv.bytes));
   if (d3d12_root_signature_create(rsig_device(), &args, rsig_handle()) != S_OK)
      return NULL;
   return (const struct d3d12_root_signature *)rsig_priv.bytes;
}

static void
rsig_destroy(void)
{
   d3d12_root_signature_destroy(rsig_device(), rsig_handle());
}

/* 把真根签名的布局换算成 d3d12_cache_rules.h 的纯数据：六个摘要取
 * d3d12_root_signature_get_layout，参数、范围与静态采样器按声明次序逐项复制
 * （两个结构的字段逐个同宽，见 d3d12_cache_rules.h 的说明）。ranges 与 samplers
 * 指向调用方的表，个数由根签名给出。 */
static void
cache_rsig_from_signature(struct d3d12_cache_rsig_layout *out,
                          struct d3d12_cache_rsig_parameter *params,
                          struct d3d12_cache_rsig_range *ranges,
                          struct d3d12_cache_rsig_sampler *samplers,
                          const struct d3d12_root_signature *rs)
{
   struct d3d12_root_signature_layout layout;
   UINT i, r, n_ranges = 0;

   memset(out, 0, sizeof(*out));
   d3d12_root_signature_get_layout(rs, &layout);
   out->version = layout.version;
   out->node_mask = layout.node_mask;
   out->flags = (UINT)layout.flags;
   out->num_static_samplers = layout.num_static_samplers;
   out->push_constant_dwords = layout.push_constant_dwords;
   out->num_parameters = layout.num_parameters;

   for (i = 0; i < layout.num_parameters; i++) {
      const struct d3d12_rsig_parameter *p =
         d3d12_root_signature_parameter(rs, i);

      if (p == NULL)
         continue;
      params[i].type = (UINT)p->type;
      params[i].visibility = (UINT)p->visibility;
      params[i].push_constant_offset = p->push_constant_offset;
      params[i].dwords = p->dwords;
      params[i].u.table.num_ranges = p->u.table.num_ranges;
      params[i].u.table.first_range = p->u.table.first_range;
      params[i].u.table.num_descriptors = p->u.table.num_descriptors;
      params[i].u.constants.shader_register = p->u.constants.shader_register;
      params[i].u.constants.register_space = p->u.constants.register_space;
      params[i].u.constants.num_32bit_values =
         p->u.constants.num_32bit_values;
      params[i].u.descriptor.shader_register = p->u.descriptor.shader_register;
      params[i].u.descriptor.register_space = p->u.descriptor.register_space;
      params[i].u.descriptor.flags = (UINT)p->u.descriptor.flags;

      for (r = 0; r < p->u.table.num_ranges; r++) {
         const struct d3d12_rsig_range *range =
            d3d12_root_signature_parameter_range(rs, i, r);

         if (range == NULL)
            continue;
         ranges[n_ranges].type = (UINT)range->type;
         ranges[n_ranges].num_descriptors = range->num_descriptors;
         ranges[n_ranges].base_shader_register = range->base_shader_register;
         ranges[n_ranges].register_space = range->register_space;
         ranges[n_ranges].flags = (UINT)range->flags;
         ranges[n_ranges].table_offset = range->table_offset;
         n_ranges++;
      }
   }

   for (i = 0; i < layout.num_static_samplers; i++) {
      const D3D12DDI_STATIC_SAMPLER_0100 *s =
         d3d12_root_signature_static_sampler(rs, i);

      if (s == NULL)
         continue;
      samplers[i].shader_register = s->ShaderRegister;
      samplers[i].register_space = s->RegisterSpace;
      samplers[i].visibility = (UINT)s->ShaderVisibility;
   }

   out->parameters = params;
   out->num_ranges = n_ranges;
   out->ranges = ranges;
   out->samplers = samplers;
}

/* 把 cs_empty 用真的 PanVK 逻辑设备编出一个着色器对象（与 d3d12_shader_compile_test
 * 的编译路径相同）。 */
static struct panvk_shader *
cache_compile_shader(struct panvk_device *ldev,
                     const struct panvk_d3d12_binding_layouts *layouts)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   struct panvk_d3d12_shader_info info;
   struct panvk_shader *shader = NULL;
   const char *reason;
   VkResult result;

   memset(&out, 0, sizeof(out));
   memset(&info, 0, sizeof(info));
   reason = d3d12_dxil_program_read(cs->code, cs->size,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash, &prog);
   CHECK(reason == NULL, "cs_empty program header read");
   if (reason == NULL)
      reason = d3d12_shader_dxil_translate(&prog, NULL, &out);
   CHECK(reason == NULL && out.spirv != NULL, "cs_empty translated to SPIR-V");
   if (reason != NULL || out.spirv == NULL) {
      d3d12_shader_dxil_output_free(&out);
      return NULL;
   }
   result = panvk_d3d12_internal_shader_compile(
      ldev, VK_SHADER_STAGE_COMPUTE_BIT, out.spirv, out.spirv_size, "main",
      layouts, 0, false, &shader, &info);
   CHECK(result == VK_SUCCESS && shader != NULL,
         "cs_empty compiled to a PanVK shader object");
   d3d12_shader_dxil_output_free(&out);
   return result == VK_SUCCESS ? shader : NULL;
}

/* ---- 用例 ------------------------------------------------------------------ */

/* 假的运行时、计数绑定的设备对象与基准键的材料。 */
static struct d3d12_fake_rt rt;
static struct d3d12_device cache_dev;
static struct panvk_device *cache_ldev;
static struct panvk_shader *cache_shader;

static struct d3d12_cache_rsig_layout cache_rsig;
static struct d3d12_cache_rsig_parameter cache_rsig_params[4];
static struct d3d12_cache_rsig_range cache_rsig_ranges[2];
static struct d3d12_cache_rsig_sampler cache_rsig_samplers[1];
static struct d3d12_cache_key_input cache_key_input;
static struct d3d12_cache_key cache_key_base;

/* 组 7 建的那台设备：走 d3d12_device_create 与 d3d12_device_destroy（pfnCreateDevice
 * 与 pfnDestroyDevice 的实现），对象放在静态区（与 d3d12_device_test 的写法相同）。 */
static struct d3d12_device destroy_dev_mem;

/* 真的后端表（d3d12_device_panvk.c 定义，d3d12_device.c 以同一写法引用）。 */
extern const struct d3d12_device_backend d3d12_device_backend_panvk;

/* 把假运行时与回调表绑进设备对象：缓存模块读这五个字段（d3d12_shader_cache.h
 * 的说明）。hRTDevice 放 rt 自己，回调经它取回预设与存储项。序列化与读回经后端表
 * 的 shader_serialize / shader_deserialize（d3d12_shader_backend.h），这组用例要走真
 * PanVK，因此装真后端表。 */
static void
cache_device_bind(struct panvk_device *ldev)
{
   memset(&cache_dev, 0, sizeof(cache_dev));
   cache_dev.hRTDevice.handle = &rt;
   cache_dev.backend = &d3d12_device_backend_panvk;
   cache_dev.logical_device = ldev;
   cache_dev.shader_cache_enabled = true;
   d3d12_fake_rt_get_shader_cache_callbacks(&rt,
                                            &cache_dev.shader_cache_callbacks);
}

/* 直接调用查缓存与存缓存时交的运行时管线状态句柄（标记值）。0021 版的回调按空
 * 值收，这个取值在 0021 路径上看不到；0118 版按 {Handle, Type} 交给运行时的回
 * 调。 */
static const D3D12DDI_HRTPIPELINESTATE cache_pso = {(void *)0x1234};

static struct d3d12_shader_cache_counts
counts_now(void)
{
   struct d3d12_shader_cache_counts counts;

   d3d12_shader_cache_counts(&cache_dev, &counts);
   return counts;
}

/* 组 1：第一次查同一个键、再存、再查。 */
static void
case_miss_store_hit(void)
{
   struct d3d12_shader_cache_counts before = counts_now();
   struct d3d12_shader_cache_counts after;
   struct blob expect, again;
   unsigned char header[D3D12_CACHE_HEADER_BYTES];
   const struct d3d12_fake_rt_cache_call *call;
   const struct d3d12_fake_rt_cache_entry *entry;
   struct panvk_shader *read_back = NULL;
   void *shader_out = NULL;
   bool hit;

   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   /* 第一次查：运行时的缓存里没有这个值，回调第一次只问长度。 */
   CHECK(!d3d12_shader_cache_lookup(&cache_dev, cache_pso, &cache_key_base,
                                    &shader_out),
         "the first lookup of the key misses");
   CHECK(shader_out == NULL, "a miss hands out no shader object");
   after = counts_now();
   CHECK(after.lookups == before.lookups + 1u && after.misses == before.misses + 1u,
         "the miss is counted as one lookup and one miss");
   CHECK(d3d12_fake_rt_cache_call_count(&rt) == 1,
         "one get-value callback call is made");
   call = d3d12_fake_rt_cache_call(&rt, 0);
   CHECK(call != NULL && strcmp(call->name, "pfnShaderCacheGetValueCb") == 0,
         "the first call is the get-value callback");
   CHECK(call != NULL && call->probe_only,
         "the first call passes no buffer (it asks for the length only)");
   CHECK(call != NULL && call->key_len == D3D12_CACHE_KEY_BYTES,
         "the callback receives the whole 1884-byte key");
   CHECK(call != NULL &&
         memcmp(call->hash.Hash, board_hash, sizeof(board_hash)) == 0,
         "the precomputed hash is the shader code hash");
   CHECK(call != NULL && !call->found && call->hr == DXGI_ERROR_NOT_FOUND,
         "the callback answers DXGI_ERROR_NOT_FOUND with no entry");
   CHECK(call != NULL && call->rt_object == NULL,
         "the 0021 get-value callback receives a null pipeline state handle");

   /* 存：值 = 条目头 + 序列化字节。先单独序列化一次作为期望值。 */
   blob_init(&expect);
   CHECK(panvk_d3d12_shader_serialize(cache_ldev, cache_shader, &expect) ==
            VK_SUCCESS && expect.size > 0,
         "the compiled shader serializes to bytes");
   CHECK(d3d12_shader_cache_store(&cache_dev, cache_pso, &cache_key_base,
                                  cache_shader),
         "the shader is stored under the key");
   after = counts_now();
   CHECK(after.stores == before.stores + 1u && after.store_failures == 0,
         "the store is counted once and no failure is counted");
   call = d3d12_fake_rt_cache_call(&rt, 1);
   CHECK(call != NULL && strcmp(call->name, "pfnShaderCacheStoreValueCb") == 0,
         "the second call is the store-value callback");
   CHECK(call != NULL && call->key_len == D3D12_CACHE_KEY_BYTES,
         "the store receives the whole key");
   CHECK(call != NULL &&
         call->value_len == D3D12_CACHE_HEADER_BYTES + expect.size,
         "the stored value is the 1896-byte header plus the serialized shader");
   CHECK(call != NULL &&
         memcmp(call->hash.Hash, board_hash, sizeof(board_hash)) == 0,
         "the store passes the same precomputed hash");
   CHECK(call != NULL && call->rt_object == NULL,
         "the 0021 store-value callback receives a null pipeline state handle");

   /* 假运行时存下的值逐字节等于"头 + 序列化字节"。 */
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 1, "one entry is stored");
   entry = d3d12_fake_rt_cache_entry(&rt, 0);
   CHECK(entry != NULL && entry->key_len == D3D12_CACHE_KEY_BYTES &&
            memcmp(entry->key, cache_key_base.bytes, D3D12_CACHE_KEY_BYTES) == 0,
         "the stored key is the whole key that was passed in");
   CHECK(d3d12_cache_header_write(header, sizeof(header), &cache_key_base) ==
            D3D12_CACHE_HEADER_BYTES,
         "the expected entry header is writable");
   CHECK(entry != NULL &&
         entry->value_len == D3D12_CACHE_HEADER_BYTES + expect.size &&
         memcmp(entry->value, header, D3D12_CACHE_HEADER_BYTES) == 0 &&
         memcmp(entry->value + D3D12_CACHE_HEADER_BYTES, expect.data,
                expect.size) == 0,
         "the stored value is the entry header followed by the serialized bytes");

   /* 再查同一个键：命中，读回的着色器再序列化字节相同。 */
   blob_init(&again);
   hit = d3d12_shader_cache_lookup(&cache_dev, cache_pso, &cache_key_base,
                                   &shader_out);
   CHECK(hit && shader_out != NULL, "the second lookup of the key hits");
   after = counts_now();
   CHECK(after.hits == before.hits + 1u && after.lookup_failures == 0,
         "the hit is counted once and no failure is counted");
   CHECK(d3d12_fake_rt_cache_call_count(&rt) == 4,
         "the hit makes two more get-value calls (length, then value)");
   call = d3d12_fake_rt_cache_call(&rt, 2);
   CHECK(call != NULL && call->probe_only && call->found,
         "the probe finds the stored entry");
   call = d3d12_fake_rt_cache_call(&rt, 3);
   CHECK(call != NULL && !call->probe_only &&
            call->capacity == D3D12_CACHE_HEADER_BYTES + expect.size &&
            call->value_len == call->capacity,
         "the second call passes the probed length and gets the same length back");
   if (shader_out != NULL) {
      read_back = (struct panvk_shader *)shader_out;
      CHECK(panvk_d3d12_shader_serialize(cache_ldev, read_back, &again) ==
               VK_SUCCESS && again.size == expect.size &&
               memcmp(again.data, expect.data, expect.size) == 0,
            "the read-back shader serializes to the same bytes");
      printf("  info value %zu bytes = %u-byte header + %zu-byte shader\n",
             (size_t)(D3D12_CACHE_HEADER_BYTES + expect.size),
             (unsigned)D3D12_CACHE_HEADER_BYTES, expect.size);
      panvk_d3d12_internal_shader_destroy(cache_ldev, read_back);
      read_back = NULL;
   }
   CHECK(!cache_log_contains("treated as a miss") &&
         !cache_log_contains("failed"),
         "a plain miss and a hit write no failure reason line");
   blob_finish(&again);
   blob_finish(&expect);
   cache_log_discard();
}

/* 组 2：键的六段各改一段，六次都未命中；原键仍命中。 */
static void
case_key_parts(void)
{
   struct d3d12_shader_cache_counts before = counts_now();
   struct d3d12_shader_cache_counts after;
   struct d3d12_cache_key_input in;
   struct d3d12_cache_key key;
   struct d3d12_gfx_shader_key gfx;
   void *shader_out = NULL;
   int i;

   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   /* 先存一次基准键的值（原键已经存过，这里按清空后的空缓存重存一遍）。 */
   CHECK(d3d12_shader_cache_store(&cache_dev, cache_pso, &cache_key_base,
                                  cache_shader),
         "the base key stores again after the cache is cleared");

   d3d12_gfx_shader_key_init(&gfx, D3D12_GFX_SHADER_VERTEX, false);
   gfx.input_count = 1u;
   gfx.input[0].reg = 0u;
   gfx.input[0].mask = 0x7u;
   gfx.input[0].register_component_type = 3u; /* FLOAT32 */

   for (i = 0; i < 6; i++) {
      in = cache_key_input;
      switch (i) {
      case 0: /* ShaderCodeHash 的最后一个字节 */
         in.shader_code_hash[D3D12_CACHE_HASH_BYTES - 1] ^= 0x01u;
         break;
      case 1: /* 码流字节数 */
         in.bytecode_size++;
         break;
      case 2: /* 根签名布局的哈希 */
         in.root_signature_hash ^= 0x8000000000000000ull;
         break;
      case 3: /* 图形阶段的变体键（计算键没有这一项） */
         in.gfx_key = &gfx;
         break;
      case 4: /* 编译器标识的构建串 */
         in.compiler.build_id[0] ^= 0x01u;
         break;
      case 5: /* dxil-spirv 的版本号 */
         in.compiler.dxil_spirv_version[1] ^= 0x1u;
         break;
      }
      d3d12_cache_key_make(&key, &in);
      CHECK(!d3d12_shader_cache_lookup(&cache_dev, cache_pso, &key,
                                       &shader_out),
            "a key with one different part misses");
      CHECK(shader_out == NULL, "the differing key hands out no shader object");
      after = counts_now();
      CHECK(after.misses == before.misses + 1u + (uint64_t)i,
            "each differing key is counted as one miss");
      CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 1,
            "a differing key stores nothing");
   }
   CHECK(!cache_log_contains("failed"),
         "differing keys are plain misses with no failure reason line");

   /* 原键仍命中：说明六次未命中没有动已存的值。 */
   before = counts_now();
   d3d12_fake_rt_cache_clear(&rt);
   CHECK(d3d12_shader_cache_store(&cache_dev, cache_pso, &cache_key_base,
                                  cache_shader),
         "the base key is stored before the final hit");
   CHECK(d3d12_shader_cache_lookup(&cache_dev, cache_pso, &cache_key_base,
                                   &shader_out) &&
            shader_out != NULL,
         "the base key still hits after the six differing keys");
   if (shader_out != NULL) {
      panvk_d3d12_internal_shader_destroy(cache_ldev,
                                          (struct panvk_shader *)shader_out);
      shader_out = NULL;
   }
   after = counts_now();
   CHECK(after.hits == before.hits + 1u, "the final hit is counted");
   cache_log_discard();
}

/* 组 3：五类失败各写一行原因、都按未命中处理。 */
static void
case_failures(void)
{
   struct d3d12_shader_cache_counts before, after;
   void *shader_out = NULL;

   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);

   /* 基准值重新存好，后面几类比的是"存着的值"与"回调失败"。 */
   CHECK(d3d12_shader_cache_store(&cache_dev, cache_pso, &cache_key_base,
                                  cache_shader),
         "the base key is stored for the failure cases");

   /* 3a. 取值回调返回失败：未命中，一行原因；同一原因重复只写一次。 */
   before = counts_now();
   d3d12_fake_rt_set_cache_get_hr(&rt, E_FAIL);
   CHECK(!d3d12_shader_cache_lookup(&cache_dev, cache_pso, &cache_key_base,
                                    &shader_out),
         "a failing get-value callback is treated as a miss");
   CHECK(shader_out == NULL, "the failed lookup hands out no shader object");
   CHECK(cache_log_contains("the runtime get-value callback failed") &&
         cache_log_contains("hr=0x80004005") &&
         cache_log_contains("1884 bytes"),
         "the get-value failure writes one reason line with the code and key length");
   CHECK(!d3d12_shader_cache_lookup(&cache_dev, cache_pso, &cache_key_base,
                                    &shader_out),
         "the second failing lookup is a miss too");
   CHECK(cache_log_times("the runtime get-value callback failed") == 1,
         "the same reason is written only the first time");
   after = counts_now();
   CHECK(after.lookup_failures == before.lookup_failures + 2u &&
         after.misses == before.misses,
         "the two failures are counted as lookup failures, not as misses");
   d3d12_fake_rt_set_cache_get_hr(&rt, S_OK);

   /* 3b. 两次之间大小变了：第一次问到的长度与第二次答出的不同。 */
   before = counts_now();
   d3d12_fake_rt_set_cache_len_shift(&rt, -8);
   CHECK(!d3d12_shader_cache_lookup(&cache_dev, cache_pso, &cache_key_base,
                                    &shader_out),
         "a value whose length changes between the two calls is a miss");
   CHECK(cache_log_contains("the value length changed between the two calls") &&
         cache_log_contains("second") && shader_out == NULL,
         "the length-change failure writes one reason line");
   CHECK(cache_log_times("the value length changed between the two calls") == 1,
         "the length-change reason is written once");
   after = counts_now();
   CHECK(after.lookup_failures == before.lookup_failures + 1u,
         "the length change is counted as a lookup failure");
   d3d12_fake_rt_set_cache_len_shift(&rt, 0);

   /* 3c. 值的条目头被改坏：魔数翻一位。 */
   before = counts_now();
   d3d12_fake_rt_cache_flip_value_byte(&rt, 0, D3D12_CACHE_HEADER_OFF_MAGIC);
   CHECK(!d3d12_shader_cache_lookup(&cache_dev, cache_pso, &cache_key_base,
                                    &shader_out),
         "a value whose entry magic is corrupted is a miss");
   CHECK(cache_log_contains("the entry header check failed") &&
         cache_log_contains("magic is not the driver's"),
         "the corrupted header writes one reason line with the failing field");
   after = counts_now();
   CHECK(after.lookup_failures == before.lookup_failures + 1u,
         "the corrupted header is counted as a lookup failure");
   d3d12_fake_rt_cache_flip_value_byte(&rt, 0, D3D12_CACHE_HEADER_OFF_MAGIC);

   /* 3d. 值被截短：头还在，后面的序列化字节少了一截，反序列化失败。 */
   before = counts_now();
   d3d12_fake_rt_cache_truncate_value(&rt, 0, 16u);
   CHECK(!d3d12_shader_cache_lookup(&cache_dev, cache_pso, &cache_key_base,
                                    &shader_out),
         "a truncated value is a miss");
   CHECK(cache_log_contains("did not deserialize") && shader_out == NULL,
         "the truncated value writes one deserialize reason line");
   CHECK(cache_log_times("did not deserialize") == 1,
         "the deserialize reason is written once");
   after = counts_now();
   CHECK(after.lookup_failures == before.lookup_failures + 1u,
         "the truncated value is counted as a lookup failure");

   /* 恢复：重存一次覆盖被截短的值，原键又命中。 */
   CHECK(d3d12_shader_cache_store(&cache_dev, cache_pso, &cache_key_base,
                                  cache_shader),
         "storing the key again restores the truncated value");
   CHECK(d3d12_shader_cache_lookup(&cache_dev, cache_pso, &cache_key_base,
                                   &shader_out) &&
            shader_out != NULL,
         "the key hits after the value is restored");
   if (shader_out != NULL) {
      panvk_d3d12_internal_shader_destroy(cache_ldev,
                                          (struct panvk_shader *)shader_out);
      shader_out = NULL;
   }

   /* 3e. 存值回调返回失败：不写进缓存，已存的值不变，不影响调用方。 */
   before = counts_now();
   d3d12_fake_rt_set_cache_store_hr(&rt, E_FAIL);
   CHECK(!d3d12_shader_cache_store(&cache_dev, cache_pso, &cache_key_base,
                                   cache_shader),
         "a failing store-value callback reports no store");
   CHECK(cache_log_contains("the runtime store-value callback failed") &&
         cache_log_contains("hr=0x80004005"),
         "the store failure writes one reason line with the code");
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 1,
         "a failed store leaves the stored entry alone");
   after = counts_now();
   CHECK(after.store_failures == before.store_failures + 1u &&
         after.stores == before.stores,
         "the failed store is counted as a store failure");
   d3d12_fake_rt_set_cache_store_hr(&rt, S_OK);

   cache_log_discard();
}

/* 组 3b：运行时对没有的键回 DXGI_ERROR_NOT_FOUND，对已有的键回
 * DXGI_ERROR_ALREADY_EXISTS。两者都不是失败：前者计进 misses，后者计进 stores，
 * 都不写原因行。开发板实测的两个取值是 0x887A0002 与 0x887A0036。 */
static void
case_not_found_and_already_exists(void)
{
   struct d3d12_shader_cache_counts before, after;
   const struct d3d12_fake_rt_cache_call *call;
   void *shader_out = NULL;

   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);

   /* 6a. 取值回调回 DXGI_ERROR_NOT_FOUND：未命中，不计查失败，不写原因行。 */
   before = counts_now();
   d3d12_fake_rt_set_cache_get_hr(&rt, DXGI_ERROR_NOT_FOUND);
   CHECK(!d3d12_shader_cache_lookup(&cache_dev, cache_pso, &cache_key_base,
                                    &shader_out),
         "a get-value callback answering DXGI_ERROR_NOT_FOUND misses");
   CHECK(shader_out == NULL, "the not-found lookup hands out no shader object");
   call = d3d12_fake_rt_cache_call(&rt,
                                   d3d12_fake_rt_cache_call_count(&rt) - 1);
   CHECK(call != NULL && call->hr == DXGI_ERROR_NOT_FOUND && call->probe_only &&
            call->key_len == D3D12_CACHE_KEY_BYTES &&
            !call->found,
         "the callback receives the whole key, asks for the length only and "
         "answers DXGI_ERROR_NOT_FOUND");
   after = counts_now();
   CHECK(after.lookups == before.lookups + 1u &&
            after.misses == before.misses + 1u &&
            after.lookup_failures == before.lookup_failures,
         "DXGI_ERROR_NOT_FOUND is one miss and not a lookup failure");
   CHECK(!cache_log_contains("d3d12_shader_cache_lookup"),
         "DXGI_ERROR_NOT_FOUND writes no reason line");
   d3d12_fake_rt_set_cache_get_hr(&rt, S_OK);

   /* 6b. 存入回调回 DXGI_ERROR_ALREADY_EXISTS：同键的条目已在缓存里，按条目
    * 已存在计进 stores，不计存失败，不写原因行，已有的条目不动。 */
   CHECK(d3d12_shader_cache_store(&cache_dev, cache_pso, &cache_key_base,
                                  cache_shader),
         "the base key is stored before the already-exists case");
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 1,
         "the base key leaves one entry in the fake cache");
   before = counts_now();
   d3d12_fake_rt_set_cache_store_hr(&rt, DXGI_ERROR_ALREADY_EXISTS);
   CHECK(d3d12_shader_cache_store(&cache_dev, cache_pso, &cache_key_base,
                                  cache_shader),
         "a store-value callback answering DXGI_ERROR_ALREADY_EXISTS reports "
         "the entry present");
   after = counts_now();
   CHECK(after.stores == before.stores + 1u &&
            after.store_failures == before.store_failures,
         "DXGI_ERROR_ALREADY_EXISTS is one store and not a store failure");
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 1,
         "an already-existing entry is not added a second time");
   CHECK(!cache_log_contains("the runtime store-value callback failed"),
         "DXGI_ERROR_ALREADY_EXISTS writes no reason line");
   d3d12_fake_rt_set_cache_store_hr(&rt, S_OK);

   /* 6c. 开发板实测的顺序：同一台设备里，取值回 DXGI_ERROR_NOT_FOUND，随后存入
    * 同一个键回 DXGI_ERROR_ALREADY_EXISTS（条目其实已在缓存里）。两侧都不算
    * 失败、都不写原因行。 */
   before = counts_now();
   d3d12_fake_rt_set_cache_get_hr(&rt, DXGI_ERROR_NOT_FOUND);
   CHECK(!d3d12_shader_cache_lookup(&cache_dev, cache_pso, &cache_key_base,
                                    &shader_out),
         "the lookup answers DXGI_ERROR_NOT_FOUND for the stored key");
   d3d12_fake_rt_set_cache_get_hr(&rt, S_OK);
   d3d12_fake_rt_set_cache_store_hr(&rt, DXGI_ERROR_ALREADY_EXISTS);
   CHECK(d3d12_shader_cache_store(&cache_dev, cache_pso, &cache_key_base,
                                  cache_shader),
         "the store of the same key reports the entry present");
   d3d12_fake_rt_set_cache_store_hr(&rt, S_OK);
   after = counts_now();
   CHECK(after.misses == before.misses + 1u &&
            after.lookup_failures == before.lookup_failures &&
            after.stores == before.stores + 1u &&
            after.store_failures == before.store_failures,
         "the miss-then-already-exists pair counts one miss and one store");
   CHECK(!cache_log_contains("failed"),
         "the miss-then-already-exists pair writes no reason line");

   cache_log_discard();
}

/* 组 4：没有启用缓存时不调回调、未命中。 */
static void
case_disabled(void)
{
   struct d3d12_shader_cache_counts before = counts_now();
   struct d3d12_shader_cache_counts after;
   void *shader_out = NULL;

   cache_log_begin();
   cache_device_bind(cache_ldev);
   cache_dev.shader_cache_enabled = false;
   d3d12_fake_rt_cache_clear(&rt);

   CHECK(!d3d12_shader_cache_lookup(&cache_dev, cache_pso, &cache_key_base,
                                    &shader_out),
         "a lookup with the cache disabled misses");
   CHECK(shader_out == NULL, "the disabled lookup hands out no shader object");
   CHECK(!d3d12_shader_cache_store(&cache_dev, cache_pso, &cache_key_base,
                                   cache_shader),
         "a store with the cache disabled reports no store");
   CHECK(d3d12_fake_rt_cache_call_count(&rt) == 0,
         "no callback is called when the cache is disabled");
   after = counts_now();
   CHECK(after.disabled == before.disabled + 2u && after.lookups == before.lookups,
         "both skipped calls are counted as disabled, not as lookups");
   cache_device_bind(cache_ldev);
   cache_log_discard();
}

/* 组 5：参数为空时写一行原因、不调回调。 */
static void
case_invalid_arguments(void)
{
   struct d3d12_cache_key key;
   void *shader_out = NULL;

   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   memcpy(&key, &cache_key_base, sizeof(key));
   CHECK(!d3d12_shader_cache_lookup(NULL, cache_pso, &key, &shader_out),
         "a lookup with no device misses");
   CHECK(!d3d12_shader_cache_lookup(&cache_dev, cache_pso, NULL, &shader_out),
         "a lookup with no key misses");
   CHECK(!d3d12_shader_cache_lookup(&cache_dev, cache_pso, &key, NULL),
         "a lookup with no output misses");
   CHECK(cache_log_contains("d3d12_shader_cache_lookup: invalid argument") &&
         cache_log_times("d3d12_shader_cache_lookup: invalid argument") == 1,
         "the invalid lookup arguments write one reason line");
   CHECK(!d3d12_shader_cache_store(&cache_dev, cache_pso, NULL, cache_shader),
         "a store with no key reports no store");
   CHECK(!d3d12_shader_cache_store(NULL, cache_pso, &key, cache_shader),
         "a store with no device reports no store");
   CHECK(!d3d12_shader_cache_store(&cache_dev, cache_pso, &key, NULL),
         "a store with no shader reports no store");
   CHECK(cache_log_contains("d3d12_shader_cache_store: invalid argument") &&
         cache_log_times("d3d12_shader_cache_store: invalid argument") == 1,
         "the invalid store arguments write one reason line");
   CHECK(d3d12_fake_rt_cache_call_count(&rt) == 0,
         "invalid arguments call no callback");
   cache_log_discard();
}

/* 组 6：计数汇总——有活动时写一行，之后清零；没有活动时不写。 */
static void
case_summary(void)
{
   struct d3d12_shader_cache_counts before = counts_now();
   struct d3d12_shader_cache_counts after;

   cache_log_begin();
   CHECK(before.lookups > 0u && before.hits > 0u && before.misses > 0u &&
         before.stores > 0u && before.lookup_failures > 0u &&
         before.store_failures > 0u,
         "the earlier cases left all six counters above zero");
   d3d12_shader_cache_finish(&cache_dev);
   CHECK(cache_log_contains("shader cache summary: device") &&
         cache_log_contains("hits=") && cache_log_contains("misses=") &&
         cache_log_contains("stores=") &&
         cache_log_contains("lookup failures=") &&
         cache_log_contains("store failures="),
         "the device teardown writes one summary line with the counters");
   CHECK(cache_log_times("shader cache summary: device") == 1,
         "the summary is a single line");
   printf("  info summary line: %.*s", (int)cache_log_len, cache_log);

   after = counts_now();
   CHECK(after.lookups == 0u && after.hits == 0u && after.misses == 0u &&
         after.stores == 0u && after.lookup_failures == 0u &&
         after.store_failures == 0u && after.disabled == 0u,
         "the counters are cleared after the summary");

   /* 没有缓存活动的设备再调一次：什么也不写。 */
   cache_log[0] = '\0';
   cache_log_len = 0;
   d3d12_shader_cache_finish(&cache_dev);
   CHECK(cache_log_len == 0, "a device with no cache activity writes no summary");
   cache_log_discard();
}

/* ---- 组 8～10：建管线状态时接入缓存 ------------------------
 *
 * 真的 PanVK 逻辑设备与真的后端表（与 d3d12_shader_compile_test 的建管线状态
 * 路径同一套）：设备对象就地构造、四套绑定布局经真的后端表入口建出；后端表拷
 * 一份，只在两个编译入口上套一层计数（数实际进了编译器的次数，不为此改假运行时
 * 与假 kmod）。缓存回调用假运行时（同一份进程内缓存，按字节记键与值）。
 *
 * 组 8：同一计算管线建两次（同一设备、启用缓存）。第一次未命中：编译入口进一
 * 次、存入一次；第二次命中：编译入口一次也不进，着色器由反序列化交回。两个管
 * 线状态的工作组、共享内存、二进制字节数与键逐项相同，两个着色器序列化出的字节
 * 逐字节相同；两份着色器各自经后端表绑定并派发同一组计数（1x1x1）都成功。假
 * kmod 不执行内核，"派发同一输入、读回逐字节相同"在 PC 上以两份序列化字节相同
 * 与两次派发都录成功为准（真 GPU 的离屏读回比较在探针 d3d12probe -cache）。
 *
 * 组 9：同一图形管线建两次：第二次两个阶段的编译入口都不进，两段的着色器与键
 * 相同。
 *
 * 组 10：不启用缓存时同一计算管线建两次：两次都进编译入口，缓存回调一次也不
 * 调；对象内容与启用缓存时相同（行为与接入缓存之前相同）。
 */

/* 组 8～10 的设备与套过计数的后端表。后端表按值拷一份，两个编译入口换成计数
 * 版本，其余项照真后端表（含两项读回摘要）。 */
static struct d3d12_device pipe_dev;
static struct d3d12_device_backend pipe_backend;
static struct d3d12_shader_backend pipe_shader;
static unsigned pipe_compute_compiles;
static unsigned pipe_gfx_compiles;
static int pipe_error_count;

static VOID APIENTRY CALLBACK
pipe_set_error_cb(D3D10DDI_HRTDEVICE hRTDevice, HRESULT hr)
{
   (void)hRTDevice;
   (void)hr;
   pipe_error_count++;
}

/* 语料 cs_root_constants、GFX_VS_POSITION 等没有开发板实测哈希；
 * 运行时总会交来 16 字节哈希，这里用全 0，只求与运行时的调用形状相同。 */
static const unsigned char pipe_zero_hash[D3D12_DXIL_SHADER_HASH_BYTES] = { 0 };

static D3D12DDI_HDEVICE
pipe_device_handle(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &pipe_dev;
   return h;
}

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
   size_t mesh_spirv_size, const char *mesh_entry_point,
   const void *hull_spirv, size_t hull_spirv_size, const char *hull_entry_point,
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
   pipe_gfx_compiles++;
   return d3d12_device_backend_panvk.shader->gfx_shader_compile(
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
}

static bool
pipe_device_build(bool cache_enabled)
{
   memset(&pipe_dev, 0, sizeof(pipe_dev));
   pipe_dev.hRTDevice.handle = &rt;
   pipe_dev.um_callbacks.pfnSetErrorCb = pipe_set_error_cb;
   pipe_backend = d3d12_device_backend_panvk;
   pipe_shader = *pipe_backend.shader;
   pipe_shader.shader_compile = pipe_counted_shader_compile;
   pipe_shader.gfx_shader_compile = pipe_counted_gfx_shader_compile;
   pipe_backend.shader = &pipe_shader;
   pipe_dev.backend = &pipe_backend;
   pipe_dev.logical_device = cache_ldev;
   pipe_dev.shader_cache_enabled = cache_enabled;
   if (cache_enabled)
      d3d12_fake_rt_get_shader_cache_callbacks(&rt,
                                              &pipe_dev.shader_cache_callbacks);
   return pipe_backend.binding_layouts_create(&pipe_dev) == S_OK;
}

/* 0118 版未用回调的一层桩：假运行时的调用记录不含 Flags，这里核对每次都是
 * D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAG_NONE（标志只有这一个取值），再原样转给
 * 假运行时的回调，键、句柄与次数仍由假运行时记录。 */
static PFND3D12DDI_SHADERCACHEUNUSEDVALUE_CB pipe_unused_forward;
static unsigned pipe_unused_flag_errors;

static HRESULT APIENTRY
pipe_unused_value_cb(D3D12DDI_HRTDEVICE hRTDevice,
                     D3D12DDI_HANDLE_AND_TYPE hRTObject, const void *pKey,
                     SIZE_T KeySize,
                     D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAGS Flags)
{
   if (Flags != D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAG_NONE)
      pipe_unused_flag_errors++;
   return pipe_unused_forward(hRTDevice, hRTObject, pKey, KeySize, Flags);
}

/* 0118 版（3）的设备：顶层标志、启用的版本与三项回调表都在设备对象上，与扩展
 * 特性表的启用与收表两个入口写进去的相同。未用回调经 pipe_unused_value_cb 转。 */
static bool
pipe_device_build_0118(void)
{
   if (!pipe_device_build(false))
      return false;
   pipe_dev.shader_cache_enabled = true;
   pipe_dev.ext_feature_version[4] = 3;
   d3d12_fake_rt_get_shader_cache_callbacks_0118(
      &rt, &pipe_dev.shader_cache_callbacks_0118);
   pipe_unused_forward =
      pipe_dev.shader_cache_callbacks_0118.pfnShaderCacheUnusedValueCb;
   pipe_dev.shader_cache_callbacks_0118.pfnShaderCacheUnusedValueCb =
      pipe_unused_value_cb;
   pipe_unused_flag_errors = 0;
   return true;
}

/* 核对一次建管线状态里"命中后被放弃"的值各调了一次未用回调：从第 first 次未用
 * 回调起的 n 次，键依次是 keys[0..n-1]，hRTObject 是这次建管线状态的运行时句柄
 * （handle）与 D3D12DDI_HT_PIPELINE_STATE，Flags 都是 NONE。 */
static void
pipe_check_unused_calls(int first, const struct d3d12_cache_key *const *keys,
                        int n, void *handle, const char *what)
{
   const struct d3d12_fake_rt_cache_call *call;
   char msg[256];
   int i;

   for (i = 0; i < n; i++) {
      call = d3d12_fake_rt_cache_unused_call(&rt, first + i);
      snprintf(msg, sizeof(msg),
               "%s: unused-value call %d carries the expected key, the "
               "pipeline state handle %p and type D3D12DDI_HT_PIPELINE_STATE",
               what, i, handle);
      CHECK(call != NULL && call->key_len == D3D12_CACHE_KEY_BYTES &&
               memcmp(call->key, keys[i]->bytes, D3D12_CACHE_KEY_BYTES) == 0 &&
               call->rt_object == handle &&
               call->rt_object_type == D3D12DDI_HT_PIPELINE_STATE,
            msg);
   }
   snprintf(msg, sizeof(msg),
            "%s: every unused-value call has Flags "
            "D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAG_NONE",
            what);
   CHECK(pipe_unused_flag_errors == 0, msg);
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
         "pipeline device");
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

/* 建一个着色器对象（kind 取 D3D12_DXIL_SHADER_*）。签名条目由调用方给：顶点段
 * 给一个 SV_Position 输出，像素段不给；几何段要输入与输出两份（输入取调用方给的
 * 上一段的输出表）。hash 是运行时交来的 ShaderCodeHash（16 字节）：同长的两份
 * 不同程序要给不同的哈希，否则两者的缓存键相同。 */
static D3D12DDI_HSHADER
pipe_create_shader_io_hash(unsigned kind,
                           const struct d3d12_dxil_corpus_entry *entry,
                           unsigned char *memory,
                           D3D12DDI_HROOTSIGNATURE hRootSignature,
                           D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs,
                           unsigned input_count,
                           D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs,
                           unsigned output_count, const unsigned char *hash)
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
   memcpy(args.ShaderCodeHash.Hash, hash, sizeof(pipe_zero_hash));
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
   CHECK(pipe_error_count == errors_before,
         "shader creation reported no error");
   return h;
}

static D3D12DDI_HSHADER
pipe_create_shader_io(unsigned kind, const struct d3d12_dxil_corpus_entry *entry,
                      unsigned char *memory,
                      D3D12DDI_HROOTSIGNATURE hRootSignature,
                      D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs,
                      unsigned input_count,
                      D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs,
                      unsigned output_count)
{
   return pipe_create_shader_io_hash(kind, entry, memory, hRootSignature,
                                     inputs, input_count, outputs, output_count,
                                     pipe_zero_hash);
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

/* 三种图形状态对象（缺省描述，与 d3d12_pipeline_gfx_test 的取值相同）。 */
static D3D12DDI_HBLENDSTATE
pipe_create_blend_state_a2c(unsigned char *memory, unsigned size, BOOL a2c)
{
   D3D12DDI_BLEND_DESC_0010 desc;
   D3D12DDI_HBLENDSTATE h;
   unsigned i;

   memset(&desc, 0, sizeof(desc));
   desc.AlphaToCoverageEnable = a2c;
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

static D3D12DDI_HBLENDSTATE
pipe_create_blend_state(unsigned char *memory, unsigned size)
{
   return pipe_create_blend_state_a2c(memory, size, 0);
}

static D3D12DDI_HDEPTHSTENCILSTATE
pipe_create_depth_stencil_state_ex(unsigned char *memory, unsigned size,
                                   BOOL depth_bounds)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc;
   D3D12DDI_HDEPTHSTENCILSTATE h;

   memset(&desc, 0, sizeof(desc));
   desc.DepthEnable = 1;
   desc.DepthWriteMask = 1;
   desc.DepthFunc = 2;
   desc.DepthBoundsTestEnable = depth_bounds;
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

static D3D12DDI_HDEPTHSTENCILSTATE
pipe_create_depth_stencil_state(unsigned char *memory, unsigned size)
{
   return pipe_create_depth_stencil_state_ex(memory, size, 0);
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
   CHECK(d3d12_rasterizer_state_calc_private_size(pipe_device_handle(),
                                                  &desc) > 0,
         "the rasterizer state private size is known");
   d3d12_rasterizer_state_create(pipe_device_handle(), &desc, h);
   return h;
}

static D3D12DDI_HRASTERIZERSTATE
pipe_create_rasterizer_state(unsigned char *memory, unsigned size)
{
   return pipe_create_rasterizer_state_fill(memory, size, 3);
}

static D3D12DDI_HPIPELINESTATE
pipe_create_compute_pso(D3D12DDI_HROOTSIGNATURE hRootSignature,
                        D3D12DDI_HSHADER hShader, unsigned char *memory)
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
   CHECK(d3d12_pipeline_calc_private_size(pipe_device_handle(), &args) ==
            d3d12_pipeline_private_size(),
         "compute pipeline state private size is the object header");
   memset(memory, 0, 8192);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(pipe_device_handle(), &args, h, hrt) == S_OK,
         "the pipeline state is created");
   CHECK(pipe_error_count == errors_before,
         "compute pipeline state creation reported no error");
   return h;
}

static D3D12DDI_HPIPELINESTATE
pipe_create_gfx_pso_opts_dsv(D3D12DDI_HROOTSIGNATURE hRootSignature,
                             D3D12DDI_HSHADER hVertexShader,
                             D3D12DDI_HSHADER hGeometryShader,
                             D3D12DDI_HSHADER hPixelShader,
                             D3D12DDI_HBLENDSTATE hBlend,
                             D3D12DDI_HDEPTHSTENCILSTATE hDepthStencil,
                             D3D12DDI_HRASTERIZERSTATE hRasterizer,
                             unsigned sample_count, unsigned topology_type,
                             unsigned num_render_targets, unsigned dsv_format,
                             unsigned char *memory)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE h;
   D3D12DDI_HRTPIPELINESTATE hrt;
   int errors_before = pipe_error_count;

   memset(&args, 0, sizeof(args));
   args.hVertexShader = hVertexShader;
   args.hGeometryShader = hGeometryShader;
   args.hPixelShader = hPixelShader;
   args.hRootSignature = hRootSignature;
   args.hBlendState = hBlend;
   args.hDepthStencilState = hDepthStencil;
   args.hRasterizerState = hRasterizer;
   args.SampleMask = 0xffffffff;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType =
      (D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE)topology_type;
   args.NumRenderTargets = num_render_targets;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = (DXGI_FORMAT)dsv_format;
   args.SampleDesc.Count = sample_count;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   CHECK(d3d12_pipeline_calc_private_size(pipe_device_handle(), &args) ==
            d3d12_pipeline_gfx_private_size(),
         "graphics pipeline state private size is the graphics object");
   memset(memory, 0, 16384);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = memory;
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)0x5678;
   CHECK(d3d12_pipeline_create(pipe_device_handle(), &args, h, hrt) == S_OK,
         "the pipeline state is created");
   CHECK(pipe_error_count == errors_before,
         "graphics pipeline state creation reported no error");
   return h;
}

static D3D12DDI_HPIPELINESTATE
pipe_create_gfx_pso_opts(D3D12DDI_HROOTSIGNATURE hRootSignature,
                         D3D12DDI_HSHADER hVertexShader,
                         D3D12DDI_HSHADER hGeometryShader,
                         D3D12DDI_HSHADER hPixelShader,
                         D3D12DDI_HBLENDSTATE hBlend,
                         D3D12DDI_HDEPTHSTENCILSTATE hDepthStencil,
                         D3D12DDI_HRASTERIZERSTATE hRasterizer,
                         unsigned sample_count, unsigned topology_type,
                         unsigned num_render_targets, unsigned char *memory)
{
   return pipe_create_gfx_pso_opts_dsv(
      hRootSignature, hVertexShader, hGeometryShader, hPixelShader, hBlend,
      hDepthStencil, hRasterizer, sample_count, topology_type,
      num_render_targets, DXGI_FORMAT_UNKNOWN, memory);
}

static D3D12DDI_HPIPELINESTATE
pipe_create_gfx_pso(D3D12DDI_HROOTSIGNATURE hRootSignature,
                    D3D12DDI_HSHADER hVertexShader,
                    D3D12DDI_HSHADER hGeometryShader,
                    D3D12DDI_HSHADER hPixelShader,
                    D3D12DDI_HBLENDSTATE hBlend,
                    D3D12DDI_HDEPTHSTENCILSTATE hDepthStencil,
                    D3D12DDI_HRASTERIZERSTATE hRasterizer,
                    unsigned sample_count, unsigned char *memory)
{
   return pipe_create_gfx_pso_opts(hRootSignature, hVertexShader,
                                   hGeometryShader, hPixelShader, hBlend,
                                   hDepthStencil, hRasterizer, sample_count,
                                   D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
                                   1, memory);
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
          panvk_d3d12_shader_serialize(cache_ldev, (struct panvk_shader *)a,
                                       &first) == VK_SUCCESS &&
          panvk_d3d12_shader_serialize(cache_ldev, (struct panvk_shader *)b,
                                       &second) == VK_SUCCESS &&
          first.size == second.size &&
          memcmp(first.data, second.data, first.size) == 0;
   blob_finish(&first);
   blob_finish(&second);
   return same;
}

/* 经后端表绑定一个计算着色器并派发 1x1x1：假 kmod 不执行内核，这一步只证明
 * 两份管线状态交回的着色器都按同一组计数录得进真的命令缓冲。 */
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

/* 组 8：同一计算管线建两次，第二次不进编译入口。 */
static void
case_pipeline_compute(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso1_mem[8192];
   static unsigned char pso2_mem[8192];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso1, h_pso2;
   struct d3d12_pipeline_info info1, info2;
   struct d3d12_cache_key key1, key2;
   void *shader1, *shader2;

   printf("  -- case: a compute pipeline state built twice with the cache\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build(true),
         "pipeline device built on the real backend with the cache enabled");
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[0].Constants.ShaderRegister = 0;
   params[0].Constants.RegisterSpace = 0;
   params[0].Constants.Num32BitValues = 4;
   memset(&params[1], 0, sizeof(params[1]));
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].Descriptor.ShaderRegister = 0;
   params[1].Descriptor.RegisterSpace = 0;
   params[1].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   h_rs = pipe_create_root_signature(rsig_mem, params, 2);
   h_shader = pipe_create_shader(
      D3D12_DXIL_SHADER_COMPUTE,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS], shader_mem, h_rs,
      NULL, 0);

   /* 第一次：未命中，编译一次并存一次。 */
   h_pso1 = pipe_create_compute_pso(h_rs, h_shader, pso1_mem);
   CHECK(pipe_compute_compiles == 1,
         "the first compute pipeline state enters the compiler once");
   CHECK(cache_log_contains("shader cache miss: stage compute key "),
         "the first creation writes the compute miss line");
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 1,
         "the first creation stores one cache entry");
   CHECK(d3d12_pipeline_get_cache_key(
            (const struct d3d12_pipeline *)pso1_mem, &key1),
         "the first pipeline state carries a cache key");
   CHECK(key1.bytes[D3D12_CACHE_KEY_OFF_STAGE] == D3D12_CACHE_STAGE_NONE,
         "the compute key has no graphics stage");

   /* 第二次：命中，编译入口一次也不进。 */
   h_pso2 = pipe_create_compute_pso(h_rs, h_shader, pso2_mem);
   CHECK(pipe_compute_compiles == 1,
         "the second compute pipeline state enters no compiler");
   CHECK(cache_log_contains("shader cache hit: stage compute key "),
         "the second creation writes the compute hit line");
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 1,
         "a cache hit stores nothing");

   CHECK(d3d12_pipeline_get_cache_key(
            (const struct d3d12_pipeline *)pso2_mem, &key2) &&
         d3d12_cache_key_equal(&key1, &key2),
         "both pipeline states carry the same cache key");
   CHECK(d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso1_mem,
                                 &info1) &&
         d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso2_mem,
                                 &info2),
         "both pipeline state summaries are readable");
   CHECK(info1.program_version == info2.program_version &&
         info1.workgroup[0] == info2.workgroup[0] &&
         info1.workgroup[1] == info2.workgroup[1] &&
         info1.workgroup[2] == info2.workgroup[2] &&
         info1.shared_size == info2.shared_size &&
         info1.binary_size == info2.binary_size &&
         info1.push_constant_dwords == info2.push_constant_dwords &&
         memcmp(info1.hash.Hash, info2.hash.Hash, sizeof(info1.hash.Hash)) == 0,
         "the hit fills the workgroup, shared, binary, push and hash back");
   CHECK(info1.binary_size > 0,
         "the resource shader keeps a non-empty binary through the cache");

   shader1 = d3d12_pipeline_get_shader(
      (const struct d3d12_pipeline *)pso1_mem);
   shader2 = d3d12_pipeline_get_shader(
      (const struct d3d12_pipeline *)pso2_mem);
   CHECK(shader1 != NULL && shader2 != NULL,
         "both pipeline states hand out their compiled shader");
   CHECK(pipe_shader_bytes_equal(shader1, shader2),
         "the compiled and the read-back shaders serialize to the same bytes");
   CHECK(cache_log_times("resources srv=") == 1,
         "only the miss created line prints the resource counts (the hit line "
         "omits the four numbers it cannot know)");
   CHECK(cache_log_contains(", shader cache hit"),
         "the hit created line carries the cache hit suffix");
   CHECK(pipe_dispatch(shader1) && pipe_dispatch(shader2),
         "both shaders bind and dispatch the same 1x1x1 work through the "
         "backend");
   printf("  info compute: binary %u bytes, workgroup %ux%ux%u, shared %u, "
          "push %u dwords, compiles %u\n",
          info1.binary_size, info1.workgroup[0], info1.workgroup[1],
          info1.workgroup[2], info1.shared_size, info1.push_constant_dwords,
          pipe_compute_compiles);

   d3d12_pipeline_destroy(pipe_device_handle(), h_pso2);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso1);
   d3d12_shader_destroy(pipe_device_handle(), h_shader);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 8b：0118 版（3）的两份值。同一计算管线建两次：第一次未命中、编译、存目标
 * 代码与编译器元数据两份值；第二次两次取值都命中，编译入口不进。派发仍录得进
 * 真的命令缓冲。 */
static void
case_pipeline_compute_0118(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso1_mem[8192];
   static unsigned char pso2_mem[8192];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso1, h_pso2;
   struct d3d12_pipeline_info info1, info2;
   struct d3d12_cache_key key1;
   const struct d3d12_fake_rt_cache_entry *entry;
   const struct d3d12_fake_rt_cache_call *call;
   struct blob payload;
   void *shader1, *shader2;
   int calls_before, calls_after;

   printf("  -- case: a compute pipeline state built twice with the 0118 cache\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   pipe_compute_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build_0118(),
         "pipeline device built with the 0118 cache enabled");
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[0].Constants.ShaderRegister = 0;
   params[0].Constants.RegisterSpace = 0;
   params[0].Constants.Num32BitValues = 4;
   memset(&params[1], 0, sizeof(params[1]));
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].Descriptor.ShaderRegister = 0;
   params[1].Descriptor.RegisterSpace = 0;
   params[1].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   h_rs = pipe_create_root_signature(rsig_mem, params, 2);
   h_shader = pipe_create_shader(
      D3D12_DXIL_SHADER_COMPUTE,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS], shader_mem, h_rs,
      NULL, 0);

   /* 第一次：未命中，编译一次，存两份值。 */
   calls_before = d3d12_fake_rt_cache_call_count(&rt);
   h_pso1 = pipe_create_compute_pso(h_rs, h_shader, pso1_mem);
   CHECK(pipe_compute_compiles == 1,
         "the first 0118 compute pipeline state enters the compiler once");
   CHECK(cache_log_contains("shader cache miss: stage compute key "),
         "the first 0118 creation writes the compute miss line");
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 1,
         "the first 0118 creation stores one cache entry");
   CHECK(d3d12_pipeline_get_cache_key(
            (const struct d3d12_pipeline *)pso1_mem, &key1),
         "the first 0118 pipeline state carries a cache key");
   entry = d3d12_fake_rt_cache_entry(&rt, 0);
   CHECK(entry != NULL && entry->value_len > 0,
         "the stored object code is not empty");
   CHECK(entry != NULL &&
            entry->value2_len == D3D12_CACHE_METADATA_BYTES,
         "the stored metadata is the entry header plus 8 bytes");
   CHECK(entry != NULL && entry->key_len == D3D12_CACHE_KEY_BYTES &&
            memcmp(entry->key, key1.bytes, D3D12_CACHE_KEY_BYTES) == 0,
         "both values are stored under the pipeline key");
   CHECK(entry != NULL &&
            d3d12_cache_metadata_check(entry->value2, entry->value2_len, &key1,
                                       d3d12_asd_compiler_version()) ==
               D3D12_CACHE_CHECK_OK,
         "the metadata is the header and the built compiler version");
   shader1 = d3d12_pipeline_get_shader(
      (const struct d3d12_pipeline *)pso1_mem);
   blob_init(&payload);
   CHECK(shader1 != NULL &&
            panvk_d3d12_shader_serialize(cache_ldev, shader1, &payload) ==
               VK_SUCCESS,
         "the first 0118 pipeline state hands out its compiled shader");
   CHECK(entry != NULL && payload.size == entry->value_len &&
            memcmp(payload.data, entry->value, payload.size) == 0,
         "the object code is exactly the serialized shader bytes");
   blob_finish(&payload);

   calls_after = d3d12_fake_rt_cache_call_count(&rt);
   CHECK(calls_after - calls_before == 3,
         "the first 0118 build asks once (no value), reports it unused and "
         "stores once");
   call = d3d12_fake_rt_cache_call(&rt, calls_after - 1);
   CHECK(call != NULL &&
            strcmp(call->name, "pfnShaderCacheStoreValueCb") == 0 &&
            call->value_len == entry->value_len &&
            call->metadata_len == D3D12_CACHE_METADATA_BYTES,
         "the store call carries both values");

   /* 0118 的三个回调都收到该次 pfnCreatePipelineState 的句柄参数：建管线用例交
    * 0x1234，类型是管线状态。 */
   call = d3d12_fake_rt_cache_call(&rt, calls_before);
   CHECK(call != NULL && call->rt_object == (void *)0x1234 &&
            call->rt_object_type == D3D12DDI_HT_PIPELINE_STATE,
         "the 0118 get-value callback receives the pipeline state handle");
   call = d3d12_fake_rt_cache_unused_call(&rt, 0);
   CHECK(call != NULL && call->rt_object == (void *)0x1234 &&
            call->rt_object_type == D3D12DDI_HT_PIPELINE_STATE,
         "the 0118 unused-value callback receives the pipeline state handle");
   call = d3d12_fake_rt_cache_call(&rt, calls_after - 1);
   CHECK(call != NULL && call->rt_object == (void *)0x1234 &&
            call->rt_object_type == D3D12DDI_HT_PIPELINE_STATE,
         "the 0118 store-value callback receives the pipeline state handle");

   /* 第二次：两次取值命中，编译入口一次也不进。 */
   h_pso2 = pipe_create_compute_pso(h_rs, h_shader, pso2_mem);
   CHECK(pipe_compute_compiles == 1,
         "the second 0118 compute pipeline state enters no compiler");
   CHECK(cache_log_contains("shader cache hit: stage compute key "),
         "the second 0118 creation writes the compute hit line");
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 1,
         "a 0118 cache hit stores nothing");
   calls_after = d3d12_fake_rt_cache_call_count(&rt);
   call = d3d12_fake_rt_cache_call(&rt, calls_after - 2);
   CHECK(call != NULL && strcmp(call->name, "pfnShaderCacheGetValueCb") == 0 &&
            call->probe_only && call->value_len > 0 &&
            call->metadata_len == D3D12_CACHE_METADATA_BYTES,
         "the hit first asks both sizes with no buffers");
   call = d3d12_fake_rt_cache_call(&rt, calls_after - 1);
   CHECK(call != NULL && strcmp(call->name, "pfnShaderCacheGetValueCb") == 0 &&
            !call->probe_only &&
            call->value_len == entry->value_len &&
            call->metadata_len == D3D12_CACHE_METADATA_BYTES,
         "the hit then fetches both values");
   call = d3d12_fake_rt_cache_call(&rt, calls_after - 2);
   CHECK(call != NULL && call->rt_object == (void *)0x1234 &&
            call->rt_object_type == D3D12DDI_HT_PIPELINE_STATE,
         "the hit also receives the pipeline state handle");

   CHECK(d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso1_mem,
                                  &info1) &&
            d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso2_mem,
                                    &info2),
         "both 0118 pipeline state summaries are readable");
   CHECK(info1.program_version == info2.program_version &&
            info1.workgroup[0] == info2.workgroup[0] &&
            info1.workgroup[1] == info2.workgroup[1] &&
            info1.workgroup[2] == info2.workgroup[2] &&
            info1.shared_size == info2.shared_size &&
            info1.binary_size == info2.binary_size &&
            info1.push_constant_dwords == info2.push_constant_dwords &&
            memcmp(info1.hash.Hash, info2.hash.Hash,
                   sizeof(info1.hash.Hash)) == 0,
         "the 0118 hit fills the workgroup, shared, binary, push and hash back");
   shader2 = d3d12_pipeline_get_shader(
      (const struct d3d12_pipeline *)pso2_mem);
   CHECK(pipe_shader_bytes_equal(shader1, shader2),
         "the compiled and the 0118 read-back shaders serialize to the same "
         "bytes");
   CHECK(pipe_dispatch(shader1) && pipe_dispatch(shader2),
         "both 0118 shaders bind and dispatch the same 1x1x1 work");
   printf("  info 0118 compute: object %llu bytes, metadata %llu bytes, "
          "compiles %u\n",
          entry != NULL ? (unsigned long long)entry->value_len : 0ull,
          entry != NULL ? (unsigned long long)entry->value2_len : 0ull,
          pipe_compute_compiles);

   d3d12_pipeline_destroy(pipe_device_handle(), h_pso2);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso1);
   d3d12_shader_destroy(pipe_device_handle(), h_shader);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 8c：0118 版值的四种坏法。每一种先存入一份好值，再改坏，第三次建管线按
 * 未命中处理：仍然编译、写一行原因、未用回调调一次且键相同。 */
static void
case_pipeline_compute_0118_bad(void)
{
   static const char *const names[] = {
      "the runtime reports no value on the fetch",
      "the object code is truncated",
      "the metadata is corrupted",
      "the compiler version differs",
   };
   unsigned mode;

   for (mode = 0; mode < 4; mode++) {
      static unsigned char rsig_mem[8192];
      static unsigned char shader_mem[4096];
      static unsigned char pso1_mem[8192];
      static unsigned char pso2_mem[8192];
      static unsigned char pso3_mem[8192];
      D3D12DDI_ROOT_PARAMETER_0013 params[2];
      D3D12DDI_HROOTSIGNATURE h_rs;
      D3D12DDI_HSHADER h_shader;
      D3D12DDI_HPIPELINESTATE h_pso1, h_pso2, h_pso3;
      struct d3d12_cache_key key1;
      const struct d3d12_fake_rt_cache_entry *entry;
      const struct d3d12_fake_rt_cache_call *unused;
      int unused_before;
      char what[160];

      printf("  -- case: 0118 bad value %u: %s\n", mode, names[mode]);
      cache_log_begin();
      d3d12_fake_rt_cache_clear(&rt);
      d3d12_fake_rt_set_cache_get_hr(&rt, S_OK);
      d3d12_fake_rt_set_cache_get_fetch_hr(&rt, S_OK);
      pipe_compute_compiles = 0;
      pipe_error_count = 0;
      CHECK(pipe_device_build_0118(),
            "pipeline device built with the 0118 cache enabled");
      memset(params, 0, sizeof(params));
      params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
      params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
      params[0].Constants.ShaderRegister = 0;
      params[0].Constants.RegisterSpace = 0;
      params[0].Constants.Num32BitValues = 4;
      memset(&params[1], 0, sizeof(params[1]));
      params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
      params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
      params[1].Descriptor.ShaderRegister = 0;
      params[1].Descriptor.RegisterSpace = 0;
      params[1].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
      h_rs = pipe_create_root_signature(rsig_mem, params, 2);
      h_shader = pipe_create_shader(
         D3D12_DXIL_SHADER_COMPUTE,
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS], shader_mem,
         h_rs, NULL, 0);

      h_pso1 = pipe_create_compute_pso(h_rs, h_shader, pso1_mem);
      h_pso2 = pipe_create_compute_pso(h_rs, h_shader, pso2_mem);
      CHECK(pipe_compute_compiles == 1,
            "the good value compiles once and then hits");
      entry = d3d12_fake_rt_cache_entry(&rt, 0);
      CHECK(entry != NULL && entry->value2_len == D3D12_CACHE_METADATA_BYTES,
            "the good value has both parts");
      CHECK(d3d12_pipeline_get_cache_key(
               (const struct d3d12_pipeline *)pso1_mem, &key1),
            "the good pipeline state carries a cache key");
      unused_before = d3d12_fake_rt_cache_unused_count(&rt);

      switch (mode) {
      case 0:
         d3d12_fake_rt_set_cache_get_fetch_hr(&rt, DXGI_ERROR_NOT_FOUND);
         break;
      case 1:
         d3d12_fake_rt_cache_truncate_value(&rt, 0, 8);
         break;
      case 2:
         d3d12_fake_rt_cache_flip_metadata_byte(
            &rt, 0, D3D12_CACHE_HEADER_OFF_VERSION);
         break;
      default:
         d3d12_fake_rt_cache_flip_metadata_byte(&rt, 0, entry->value2_len - 1);
         break;
      }

      cache_log_begin();
      h_pso3 = pipe_create_compute_pso(h_rs, h_shader, pso3_mem);
      snprintf(what, sizeof(what), "%s: the shader is compiled again",
               names[mode]);
      CHECK(pipe_compute_compiles == 2, what);
      snprintf(what, sizeof(what),
               "%s: the unused-value callback runs once", names[mode]);
      CHECK(d3d12_fake_rt_cache_unused_count(&rt) == unused_before + 1, what);
      unused = d3d12_fake_rt_cache_unused_call(&rt, unused_before);
      snprintf(what, sizeof(what),
               "%s: the unused callback carries the same key", names[mode]);
      CHECK(unused != NULL && unused->key_len == D3D12_CACHE_KEY_BYTES &&
               memcmp(unused->key, key1.bytes, D3D12_CACHE_KEY_BYTES) == 0,
            what);
      snprintf(what, sizeof(what), "%s: one reason line names 0118",
               names[mode]);
      CHECK(cache_log_contains("d3d12_shader_cache_lookup: shader cache 0118:"),
            what);

      d3d12_fake_rt_set_cache_get_fetch_hr(&rt, S_OK);
      d3d12_pipeline_destroy(pipe_device_handle(), h_pso3);
      d3d12_pipeline_destroy(pipe_device_handle(), h_pso2);
      d3d12_pipeline_destroy(pipe_device_handle(), h_pso1);
      d3d12_shader_destroy(pipe_device_handle(), h_shader);
      d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
      pipe_device_teardown();
      cache_log_discard();
   }
}

/* 组 8d：0118 回调表的未用回调为空。按未启用处理：写一行原因，取值与存值都不
 * 调，管线仍然建、仍然编译。 */
static void
case_pipeline_compute_0118_incomplete(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso1_mem[8192];
   static unsigned char pso2_mem[8192];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso1, h_pso2;
   int calls_before;

   printf("  -- case: the 0118 callback table has no unused-value callback\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   pipe_compute_compiles = 0;
   pipe_error_count = 0;
   CHECK(pipe_device_build_0118(),
         "pipeline device built with the 0118 cache enabled");
   pipe_dev.shader_cache_callbacks_0118.pfnShaderCacheUnusedValueCb = NULL;
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[0].Constants.ShaderRegister = 0;
   params[0].Constants.RegisterSpace = 0;
   params[0].Constants.Num32BitValues = 4;
   memset(&params[1], 0, sizeof(params[1]));
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].Descriptor.ShaderRegister = 0;
   params[1].Descriptor.RegisterSpace = 0;
   params[1].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   h_rs = pipe_create_root_signature(rsig_mem, params, 2);
   h_shader = pipe_create_shader(
      D3D12_DXIL_SHADER_COMPUTE,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS], shader_mem, h_rs,
      NULL, 0);

   calls_before = d3d12_fake_rt_cache_call_count(&rt);
   h_pso1 = pipe_create_compute_pso(h_rs, h_shader, pso1_mem);
   h_pso2 = pipe_create_compute_pso(h_rs, h_shader, pso2_mem);
   CHECK(pipe_compute_compiles == 2,
         "both creations compile when the 0118 table is incomplete");
   CHECK(d3d12_fake_rt_cache_call_count(&rt) == calls_before,
         "no cache callback is called when the 0118 table is incomplete");
   CHECK(cache_log_contains("enabled shader cache version 3 (0118) but its "
                            "callback table is incomplete"),
         "the incomplete table writes one reason line");

   d3d12_pipeline_destroy(pipe_device_handle(), h_pso2);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso1);
   d3d12_shader_destroy(pipe_device_handle(), h_shader);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 9：同一图形管线建两次，第二次两段的编译入口都不进。 */
static void
case_pipeline_gfx(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char vs_mem[4096];
   static unsigned char ps_mem[4096];
   static unsigned char pso1_mem[16384];
   static unsigned char pso2_mem[16384];
   static unsigned char blend_mem[1024];
   static unsigned char ds_mem[1024];
   static unsigned char raster_mem[1024];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_vs, h_ps, h_none;
   D3D12DDI_HBLENDSTATE h_blend;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   D3D12DDI_HPIPELINESTATE h_pso1, h_pso2;
   struct d3d12_pipeline_gfx_info info1, info2;
   struct d3d12_cache_key key1, key2;
   void *vs1, *vs2, *ps1, *ps2;

   memset(&h_none, 0, sizeof(h_none));

   printf("  -- case: a graphics pipeline state built twice with the cache\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build(true),
         "pipeline device built on the real backend with the cache enabled");
   h_rs = pipe_create_root_signature(rsig_mem, NULL, 0);
   memset(vs_out, 0, sizeof(vs_out));
   vs_out[0].SystemValue = (D3D10_SB_NAME)1; /* SV_Position */
   vs_out[0].Register = 0;
   vs_out[0].Mask = 0xf;
   vs_out[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   vs_out[0].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   h_vs = pipe_create_shader(D3D12_DXIL_SHADER_VERTEX,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                             vs_mem, h_rs, vs_out, 1);
   h_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                             ps_mem, h_rs, NULL, 0);
   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_ds = pipe_create_depth_stencil_state(ds_mem, sizeof(ds_mem));
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));

   h_pso1 = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps, h_blend, h_ds,
                                h_raster, 1, pso1_mem);
   CHECK(pipe_gfx_compiles == 1,
         "the first graphics pipeline state enters the graphics compiler once");
   CHECK(cache_log_contains("shader cache miss: stage vertex key ") &&
         cache_log_contains("shader cache miss: stage pixel key "),
         "the first creation writes the miss line of both stages");
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 2,
         "the first creation stores one entry per stage");

   h_pso2 = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps, h_blend, h_ds,
                                h_raster, 1, pso2_mem);
   CHECK(pipe_gfx_compiles == 1,
         "the second graphics pipeline state enters no graphics compiler");
   CHECK(cache_log_contains("shader cache hit: stage vertex key ") &&
         cache_log_contains("shader cache hit: stage pixel key "),
         "the second creation writes the hit line of both stages");
   CHECK(d3d12_pipeline_gfx_has_pixel(pso2_mem),
         "the hit pipeline state still has its pixel stage");
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso1_mem, D3D12_GFX_SHADER_VERTEX,
                                          &key1) &&
         d3d12_pipeline_gfx_get_cache_key(pso2_mem, D3D12_GFX_SHADER_VERTEX,
                                          &key2) &&
         d3d12_cache_key_equal(&key1, &key2),
         "both pipeline states carry the same vertex key");
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso1_mem, D3D12_GFX_SHADER_PIXEL,
                                          &key1) &&
         d3d12_pipeline_gfx_get_cache_key(pso2_mem, D3D12_GFX_SHADER_PIXEL,
                                          &key2) &&
         d3d12_cache_key_equal(&key1, &key2),
         "both pipeline states carry the same pixel key");
   CHECK(d3d12_pipeline_gfx_get_info(pso1_mem, &info1) &&
         d3d12_pipeline_gfx_get_info(pso2_mem, &info2) &&
         info1.has_pixel == info2.has_pixel &&
         info1.vertex_binary_size == info2.vertex_binary_size &&
         info1.fragment_binary_size == info2.fragment_binary_size &&
         info1.vertex_shared_size == info2.vertex_shared_size &&
         info1.fragment_shared_size == info2.fragment_shared_size &&
         info1.vertex_writes_memory == info2.vertex_writes_memory &&
         info1.fragment_writes_depth == info2.fragment_writes_depth &&
         info1.vertex_key_digest == info2.vertex_key_digest,
         "the hit fills both stage summaries back");
   vs1 = d3d12_pipeline_gfx_get_vertex_shader(pso1_mem);
   vs2 = d3d12_pipeline_gfx_get_vertex_shader(pso2_mem);
   ps1 = d3d12_pipeline_gfx_get_fragment_shader(pso1_mem);
   ps2 = d3d12_pipeline_gfx_get_fragment_shader(pso2_mem);
   CHECK(vs1 != NULL && vs2 != NULL && ps1 != NULL && ps2 != NULL,
         "both pipeline states hand out both stage shaders");
   CHECK(pipe_shader_bytes_equal(vs1, vs2) && pipe_shader_bytes_equal(ps1, ps2),
         "the compiled and the read-back stages serialize to the same bytes");
   printf("  info graphics: vertex binary %u + fragment binary %u bytes, "
          "shared %u/%u, gfx compiles %u\n",
          info1.vertex_binary_size, info1.fragment_binary_size,
          info1.vertex_shared_size, info1.fragment_shared_size,
          pipe_gfx_compiles);

   d3d12_pipeline_destroy(pipe_device_handle(), h_pso2);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso1);
   d3d12_shader_destroy(pipe_device_handle(), h_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 9b：深度范围测试进缓存键的端到端用例（真后端加假运行时的缓存）。同一组
 * 着色器、只改 DepthBoundsTestEnable 的两条管线状态（DSVFormat 为 D32、深度写
 * 打开）：第一条未命中、编一次并存下两段条目；第二条的顶点与像素键都因偏移 35
 * 的两位不同而未命中，再编一次，不会换用第一条的条目；第三条用第一条的描述再建，
 * 两段都命中、不再编译。两条的键相同，第二条直接命中第一条的条目。 */
static void
case_pipeline_gfx_depth_bounds(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char vs_mem[4096];
   static unsigned char ps_mem[4096];
   static unsigned char pso1_mem[16384];
   static unsigned char pso2_mem[16384];
   static unsigned char pso3_mem[16384];
   static unsigned char blend_mem[1024];
   static unsigned char ds_mem[1024];
   static unsigned char bounds_mem[1024];
   static unsigned char raster_mem[1024];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_vs, h_ps;
   D3D12DDI_HBLENDSTATE h_blend;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds, h_bounds;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   D3D12DDI_HPIPELINESTATE h_pso1, h_pso2, h_pso3;
   struct d3d12_cache_key key1, key2;

   printf("  -- case: the depth bounds test is part of the cache key\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build(true),
         "pipeline device built on the real backend with the cache enabled");
   h_rs = pipe_create_root_signature(rsig_mem, NULL, 0);
   memset(vs_out, 0, sizeof(vs_out));
   vs_out[0].SystemValue = (D3D10_SB_NAME)1; /* SV_Position */
   vs_out[0].Register = 0;
   vs_out[0].Mask = 0xf;
   vs_out[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   vs_out[0].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   h_vs = pipe_create_shader(D3D12_DXIL_SHADER_VERTEX,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                             vs_mem, h_rs, vs_out, 1);
   h_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                             ps_mem, h_rs, NULL, 0);
   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_ds = pipe_create_depth_stencil_state(ds_mem, sizeof(ds_mem));
   h_bounds = pipe_create_depth_stencil_state_ex(bounds_mem,
                                                 sizeof(bounds_mem), 1);
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));

   /* 1. 没有深度范围测试：未命中，编一次，存下两段条目。 */
   h_pso1 = pipe_create_gfx_pso_opts_dsv(
      h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps, h_blend, h_ds, h_raster, 1,
      D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 1,
      (unsigned)DXGI_FORMAT_D32_FLOAT, pso1_mem);
   CHECK(pipe_gfx_compiles == 1,
         "the first pipeline state enters the graphics compiler once");
   CHECK(cache_log_contains("shader cache miss: stage vertex key ") &&
            cache_log_contains("shader cache miss: stage pixel key "),
         "the first creation misses both stages");
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso1_mem, D3D12_GFX_SHADER_VERTEX,
                                          &key1) &&
            key1.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u,
         "the first vertex key carries the depth bounds bits as 0");
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso1_mem, D3D12_GFX_SHADER_PIXEL,
                                          &key1) &&
            key1.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u,
         "the first pixel key carries the depth bounds bits as 0");
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 2,
         "the first creation stores one entry per stage");

   /* 2. 只把深度范围测试打开：两段的键都不同，未命中，再编一次。 */
   cache_log_begin();
   h_pso2 = pipe_create_gfx_pso_opts_dsv(
      h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps, h_blend, h_bounds, h_raster, 1,
      D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 1,
      (unsigned)DXGI_FORMAT_D32_FLOAT, pso2_mem);
   CHECK(pipe_gfx_compiles == 2,
         "the second pipeline state misses and enters the graphics compiler");
   CHECK(cache_log_contains("shader cache miss: stage vertex key ") &&
            cache_log_contains("shader cache miss: stage pixel key ") &&
            !cache_log_contains("shader cache hit: stage vertex key ") &&
            !cache_log_contains("shader cache hit: stage pixel key "),
         "the second creation misses both stages");
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso1_mem, D3D12_GFX_SHADER_VERTEX,
                                          &key1) &&
            d3d12_pipeline_gfx_get_cache_key(pso2_mem, D3D12_GFX_SHADER_VERTEX,
                                             &key2) &&
            !d3d12_cache_key_equal(&key1, &key2) &&
            key2.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] ==
               (uint8_t)(D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS |
                         D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS_WRITE),
         "the vertex keys differ and the second one carries 0x40 and 0x20");
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso1_mem, D3D12_GFX_SHADER_PIXEL,
                                          &key1) &&
            d3d12_pipeline_gfx_get_cache_key(pso2_mem, D3D12_GFX_SHADER_PIXEL,
                                             &key2) &&
            !d3d12_cache_key_equal(&key1, &key2) &&
            key2.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] ==
               (uint8_t)(D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS |
                         D3D12_CACHE_KEY_FLAG_DEPTH_BOUNDS_WRITE),
         "the pixel keys differ and the second one carries 0x40 and 0x20");
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 4,
         "the second creation stores two more entries");

   /* 3. 回到第一条的描述：两段都命中，不再编译。 */
   cache_log_begin();
   h_pso3 = pipe_create_gfx_pso_opts_dsv(
      h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps, h_blend, h_ds, h_raster, 1,
      D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 1,
      (unsigned)DXGI_FORMAT_D32_FLOAT, pso3_mem);
   CHECK(pipe_gfx_compiles == 2,
         "the third pipeline state hits and enters no graphics compiler");
   CHECK(cache_log_contains("shader cache hit: stage vertex key ") &&
            cache_log_contains("shader cache hit: stage pixel key "),
         "the third creation hits both stages");

   d3d12_pipeline_destroy(pipe_device_handle(), h_pso3);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso2);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso1);
   d3d12_shader_destroy(pipe_device_handle(), h_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_bounds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 9c：两段配对的端到端用例（真后端加假运行时的缓存）。顶点段 VS 与 VS2 是
 * 同一份 gfx_vs_uv_vertexid、按不同的 ShaderCodeHash 建（运行时把它们当两份
 * 着色器），像素段 gfx_ps_uv_linear（缺省插值）与 gfx_ps_uv_noperspective 的输入
 * 签名相同、哈希不同。依次建
 *   1. (VS, PS 缺省)：两段未命中，编一次，顶点段的条目头记种类 2、掩码 0x0；
 *   2. (VS2, PS noperspective)：两段未命中，编一次，VS2 的条目头记掩码 0x2；
 *   3. (VS, PS noperspective)：两段都命中，判 NOPERSPECTIVE（顶点 0x0、像素
 *      0x2），写一行原因、两段重编，汇总计一次配对不符，两段的命中改计成未命中；
 *      运行时对已有的键回 DXGI_ERROR_ALREADY_EXISTS（真实运行时的行为），VS 的
 *      条目不被覆盖；
 *   4. 再建一次 (VS, PS noperspective)：同样判不相容、重编（模块文档"代价"一条）；
 *   5. 再建一次 (VS, PS 缺省)：两段命中且相容，不编；
 *   6. 把 VS 条目里配对记录的种类改成越界值（0021 版 0x01000002，0118 版
 *      0xff000002）再建 (VS, PS 缺省)：
 *      判 BAD_RECORD，原因行写出这个种类，两段重编，两段的命中改计成未命中，
 *      不计配对不符（没能判定，不是两段不配）；
 *   7. 后端表去掉 gfx_shader_pair_interface 再建 (VS, PS 缺省)：取不到接口，
 *      两段重编，计数与第 6 步同一种计法。
 * use_0118 为真时同一组在 0118 版的两份值上走一遍：配对记录在元数据值里。 */
static void
case_pipeline_gfx_pairing(bool use_0118)
{
   static unsigned char rsig_mem[8192];
   static unsigned char vs_mem[4096];
   static unsigned char vs2_mem[4096];
   static unsigned char ps_lin_mem[4096];
   static unsigned char ps_nop_mem[4096];
   static unsigned char pso_mem[7][16384];
   static unsigned char blend_mem[1024];
   static unsigned char ds_mem[1024];
   static unsigned char raster_mem[1024];
   static const unsigned char hash_vs[D3D12_DXIL_SHADER_HASH_BYTES] = { 0x11 };
   static const unsigned char hash_vs2[D3D12_DXIL_SHADER_HASH_BYTES] = { 0x22 };
   static const unsigned char hash_lin[D3D12_DXIL_SHADER_HASH_BYTES] = { 0x33 };
   static const unsigned char hash_nop[D3D12_DXIL_SHADER_HASH_BYTES] = { 0x44 };
   const char *tag = use_0118 ? "0118" : "0021";
   D3D12DDIARG_SIGNATURE_ENTRY_0012 io[2];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_vs, h_vs2, h_ps_lin, h_ps_nop, h_none;
   D3D12DDI_HBLENDSTATE h_blend;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   D3D12DDI_HPIPELINESTATE h_pso[7];
   struct d3d12_shader_cache_counts before, after;
   struct d3d12_cache_key vs_key, vs2_key;
   const struct d3d12_fake_rt_cache_entry *entry;
   unsigned i, n, kind_vs = 0, mask_vs = 0xffu, kind_vs2 = 0, mask_vs2 = 0xffu;
   unsigned slot_vs = ~0u, bad_kind;
   /* 未用回调：0118 版每份命中后被放弃的值调一次，0021 版没有这项回调。 */
   const int unused_per_discard = use_0118 ? 2 : 0;
   struct d3d12_cache_key ps_nop_key, ps_lin_key;
   const struct d3d12_cache_key *keys[2];
   int unused_before;
   char what[192];

   memset(&h_none, 0, sizeof(h_none));
   printf("  -- case: graphics stage pairing through the cache (%s)\n", tag);
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   d3d12_fake_rt_set_cache_store_hr(&rt, S_OK);
   pipe_gfx_compiles = 0;
   pipe_error_count = 0;
   if (use_0118)
      CHECK(pipe_device_build_0118(),
            "pairing: pipeline device built with the 0118 cache enabled");
   else
      CHECK(pipe_device_build(true),
            "pairing: pipeline device built with the 0021 cache enabled");

   h_rs = pipe_create_root_signature(rsig_mem, NULL, 0);
   /* 两段的签名：SV_Position 在寄存器 0（掩码 0xf），TEXCOORD0 在寄存器 1
    * （掩码 0x3），与 dxc 为三份语料分的寄存器相同。 */
   memset(io, 0, sizeof(io));
   io[0].SystemValue = (D3D10_SB_NAME)1; /* SV_Position */
   io[0].Register = 0;
   io[0].Mask = 0xf;
   io[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   io[0].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   io[1].SystemValue = (D3D10_SB_NAME)0; /* TEXCOORD0 */
   io[1].Register = 1;
   io[1].Mask = 0x3;
   io[1].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   io[1].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   h_vs = pipe_create_shader_io_hash(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_UV_VERTEXID], vs_mem, h_rs,
      NULL, 0, io, 2, hash_vs);
   h_vs2 = pipe_create_shader_io_hash(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_UV_VERTEXID], vs2_mem, h_rs,
      NULL, 0, io, 2, hash_vs2);
   h_ps_lin = pipe_create_shader_io_hash(
      D3D12_DXIL_SHADER_PIXEL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_UV_LINEAR], ps_lin_mem, h_rs,
      io, 2, NULL, 0, hash_lin);
   h_ps_nop = pipe_create_shader_io_hash(
      D3D12_DXIL_SHADER_PIXEL,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_UV_NOPERSPECTIVE], ps_nop_mem,
      h_rs, io, 2, NULL, 0, hash_nop);
   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_ds = pipe_create_depth_stencil_state(ds_mem, sizeof(ds_mem));
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));

   /* 1 与 2：各编一次、各存两份。 */
   h_pso[0] = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps_lin, h_blend, h_ds,
                                  h_raster, 1, pso_mem[0]);
   h_pso[1] = pipe_create_gfx_pso(h_rs, h_vs2, h_none, h_ps_nop, h_blend, h_ds,
                                  h_raster, 1, pso_mem[1]);
   snprintf(what, sizeof(what),
            "pairing %s: the two first pipeline states compile once each and "
            "store four entries",
            tag);
   CHECK(pipe_gfx_compiles == 2 && d3d12_fake_rt_cache_entry_count(&rt) == 4,
         what);
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso_mem[0], D3D12_GFX_SHADER_VERTEX,
                                          &vs_key) &&
            d3d12_pipeline_gfx_get_cache_key(pso_mem[1],
                                             D3D12_GFX_SHADER_VERTEX, &vs2_key) &&
            !d3d12_cache_key_equal(&vs_key, &vs2_key),
         "pairing: VS and VS2 have different vertex keys (only the hash differs)");

   /* 两份顶点段条目的配对记录：0021 版在值的条目头里，0118 版在元数据值里。 */
   n = d3d12_fake_rt_cache_entry_count(&rt);
   for (i = 0; i < n; i++) {
      const unsigned char *hdr;
      size_t len;

      entry = d3d12_fake_rt_cache_entry(&rt, i);
      if (entry == NULL)
         continue;
      hdr = use_0118 ? entry->value2 : entry->value;
      len = use_0118 ? (size_t)entry->value2_len : (size_t)entry->value_len;
      if (len < D3D12_CACHE_HEADER_BYTES)
         continue;
      if (entry->key_len == D3D12_CACHE_KEY_BYTES &&
          memcmp(entry->key, vs_key.bytes, D3D12_CACHE_KEY_BYTES) == 0) {
         slot_vs = i;
         kind_vs = d3d12_cache_read_u32(hdr + D3D12_CACHE_HEADER_OFF_PAIR_KIND);
         mask_vs = d3d12_cache_read_u32(
            hdr + D3D12_CACHE_HEADER_OFF_PAIR_NOPERSPECTIVE);
      } else if (entry->key_len == D3D12_CACHE_KEY_BYTES &&
                 memcmp(entry->key, vs2_key.bytes, D3D12_CACHE_KEY_BYTES) == 0) {
         kind_vs2 = d3d12_cache_read_u32(hdr + D3D12_CACHE_HEADER_OFF_PAIR_KIND);
         mask_vs2 = d3d12_cache_read_u32(
            hdr + D3D12_CACHE_HEADER_OFF_PAIR_NOPERSPECTIVE);
      }
   }
   printf("  info pairing %s: VS entry kind %u mask 0x%x, VS2 entry kind %u "
          "mask 0x%x\n",
          tag, kind_vs, mask_vs, kind_vs2, mask_vs2);
   CHECK(kind_vs == D3D12_CACHE_PAIR_VERTEX_FIXED && mask_vs == 0x0u,
         "pairing: the VS entry records kind 2 with the default pixel mask 0x0");
   CHECK(kind_vs2 == D3D12_CACHE_PAIR_VERTEX_FIXED && mask_vs2 == 0x2u,
         "pairing: the VS2 entry records kind 2 with the noperspective mask 0x2");

   /* 3：两段都命中、判不相容、重编；运行时对已有的键回 ALREADY_EXISTS。 */
   d3d12_fake_rt_set_cache_store_hr(&rt, DXGI_ERROR_ALREADY_EXISTS);
   d3d12_shader_cache_counts(&pipe_dev, &before);
   cache_log_begin();
   unused_before = d3d12_fake_rt_cache_unused_count(&rt);
   h_pso[2] = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps_nop, h_blend, h_ds,
                                  h_raster, 1, pso_mem[2]);
   d3d12_shader_cache_counts(&pipe_dev, &after);
   printf("  info pairing %s (NOPERSPECTIVE): unused-value calls +%d\n", tag,
          d3d12_fake_rt_cache_unused_count(&rt) - unused_before);
   snprintf(what, sizeof(what),
            "pairing %s: the mismatched pair reports %d unused values", tag,
            unused_per_discard);
   CHECK(d3d12_fake_rt_cache_unused_count(&rt) ==
            unused_before + unused_per_discard,
         what);
   if (use_0118) {
      CHECK(d3d12_pipeline_gfx_get_cache_key(pso_mem[2], D3D12_GFX_SHADER_PIXEL,
                                             &ps_nop_key),
            "pairing: the (VS, PS noperspective) pipeline state carries a "
            "pixel key");
      keys[0] = &vs_key;
      keys[1] = &ps_nop_key;
      pipe_check_unused_calls(unused_before, keys, 2, (void *)0x5678,
                              "pairing 0118 (NOPERSPECTIVE)");
   }
   CHECK(cache_log_contains("shader cache hit: stage vertex key ") &&
            cache_log_contains("shader cache hit: stage pixel key "),
         "pairing: (VS, PS noperspective) hits both stages");
   CHECK(cache_log_contains("do not pair: NOPERSPECTIVE, noperspective vertex "
                            "0x0 pixel 0x2"),
         "pairing: the reason line names NOPERSPECTIVE with both masks");
   CHECK(pipe_gfx_compiles == 3,
         "pairing: the mismatched pair is translated and compiled again");
   CHECK(after.pair_mismatches == before.pair_mismatches + 1 &&
            after.hits == before.hits && after.misses == before.misses + 2,
         "pairing: one pair mismatch is counted and the two stage hits are "
         "counted as misses");
   CHECK(d3d12_pipeline_gfx_get_vertex_shader(pso_mem[2]) != NULL &&
            d3d12_pipeline_gfx_get_fragment_shader(pso_mem[2]) != NULL,
         "pairing: the recompiled pipeline state has both stages");

   /* 4：同一组合再建一次，仍不相容、仍重编（VS 的条目没有被覆盖）。 */
   h_pso[3] = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps_nop, h_blend, h_ds,
                                  h_raster, 1, pso_mem[3]);
   d3d12_shader_cache_counts(&pipe_dev, &after);
   CHECK(pipe_gfx_compiles == 4 &&
            after.pair_mismatches == before.pair_mismatches + 2,
         "pairing: the same combination mismatches and compiles again while "
         "the runtime keeps the first VS entry");
   CHECK(cache_log_times("do not pair: NOPERSPECTIVE") == 1,
         "pairing: the reason line is written only once");

   /* 5：(VS, PS 缺省) 两段命中且相容，不编。 */
   d3d12_fake_rt_set_cache_store_hr(&rt, S_OK);
   unused_before = d3d12_fake_rt_cache_unused_count(&rt);
   h_pso[4] = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps_lin, h_blend, h_ds,
                                  h_raster, 1, pso_mem[4]);
   CHECK(pipe_gfx_compiles == 4,
         "pairing: (VS, PS default) hits a compatible pair and compiles nothing");
   printf("  info pairing %s (compatible hit): unused-value calls +%d\n", tag,
          d3d12_fake_rt_cache_unused_count(&rt) - unused_before);
   CHECK(d3d12_fake_rt_cache_unused_count(&rt) == unused_before,
         "pairing: a compatible pair that is used reports no unused value");
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso_mem[4], D3D12_GFX_SHADER_PIXEL,
                                          &ps_lin_key),
         "pairing: the (VS, PS default) pipeline state carries a pixel key");
   keys[0] = &vs_key;
   keys[1] = &ps_lin_key;
   CHECK(pipe_shader_bytes_equal(d3d12_pipeline_gfx_get_vertex_shader(pso_mem[0]),
                                 d3d12_pipeline_gfx_get_vertex_shader(pso_mem[4])),
         "pairing: the compatible hit returns the VS compiled with PS default");
   /* 6：改 VS 条目种类字段的最高字节，头校验只核键，仍然读出；配对判定报
    * BAD_RECORD。假运行时改元数据值按 0xff 异或（2 → 0xff000002），改值按
    * 0x01 异或（2 → 0x01000002），两者都在种类 0～2 之外。 */
   bad_kind = use_0118 ? 0xff000002u : 0x01000002u;
   CHECK(slot_vs != ~0u, "pairing: the VS entry was found in the runtime cache");
   if (use_0118)
      d3d12_fake_rt_cache_flip_metadata_byte(
         &rt, slot_vs, D3D12_CACHE_HEADER_OFF_PAIR_KIND + 3u);
   else
      d3d12_fake_rt_cache_flip_value_byte(
         &rt, slot_vs, D3D12_CACHE_HEADER_OFF_PAIR_KIND + 3u);
   d3d12_shader_cache_counts(&pipe_dev, &before);
   cache_log_begin();
   unused_before = d3d12_fake_rt_cache_unused_count(&rt);
   h_pso[5] = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps_lin, h_blend, h_ds,
                                  h_raster, 1, pso_mem[5]);
   d3d12_shader_cache_counts(&pipe_dev, &after);
   snprintf(what, sizeof(what),
            "pairing %s: the BAD_RECORD pair reports %d unused values", tag,
            unused_per_discard);
   CHECK(d3d12_fake_rt_cache_unused_count(&rt) ==
            unused_before + unused_per_discard,
         what);
   if (use_0118)
      pipe_check_unused_calls(unused_before, keys, 2, (void *)0x5678,
                              "pairing 0118 (BAD_RECORD)");
   CHECK(cache_log_contains("shader cache hit: stage vertex key ") &&
            cache_log_contains("shader cache hit: stage pixel key "),
         "pairing: the damaged VS entry and PS default both hit");
   snprintf(what, sizeof(what), "has pairing kind %u (0x%x), not one of 0",
            bad_kind, bad_kind);
   CHECK(cache_log_contains(what),
         "pairing: the BAD_RECORD reason line names the pairing kind read from "
         "the entry");
   CHECK(pipe_gfx_compiles == 5,
         "pairing: the BAD_RECORD pair is translated and compiled again");
   CHECK(after.hits == before.hits && after.misses == before.misses + 2 &&
            after.pair_mismatches == before.pair_mismatches,
         "pairing: BAD_RECORD moves the two stage hits to misses and counts no "
         "pair mismatch");
   CHECK(d3d12_pipeline_gfx_get_vertex_shader(pso_mem[5]) != NULL &&
            d3d12_pipeline_gfx_get_fragment_shader(pso_mem[5]) != NULL,
         "pairing: the pipeline state recompiled after BAD_RECORD has both "
         "stages");

   /* 7：后端表没有 gfx_shader_pair_interface：两段命中后取不到接口，仍然重编；
    * 存缓存时同样取不到记录，两段不存。 */
   pipe_shader = *pipe_backend.shader;
   pipe_shader.gfx_shader_pair_interface = NULL;
   pipe_backend.shader = &pipe_shader;
   d3d12_shader_cache_counts(&pipe_dev, &before);
   cache_log_begin();
   unused_before = d3d12_fake_rt_cache_unused_count(&rt);
   h_pso[6] = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps_lin, h_blend, h_ds,
                                  h_raster, 1, pso_mem[6]);
   d3d12_shader_cache_counts(&pipe_dev, &after);
   pipe_shader = *pipe_backend.shader;
   pipe_shader.gfx_shader_pair_interface =
      d3d12_device_backend_panvk.shader->gfx_shader_pair_interface;
   pipe_backend.shader = &pipe_shader;
   snprintf(what, sizeof(what),
            "pairing %s: the pair without an interface entry reports %d unused "
            "values",
            tag, unused_per_discard);
   CHECK(d3d12_fake_rt_cache_unused_count(&rt) ==
            unused_before + unused_per_discard,
         what);
   if (use_0118)
      pipe_check_unused_calls(unused_before, keys, 2, (void *)0x5678,
                              "pairing 0118 (no interface entry)");
   CHECK(cache_log_contains("shader cache hit: stage vertex key ") &&
            cache_log_contains("shader cache hit: stage pixel key "),
         "pairing: without the interface entry both stages still hit");
   CHECK(cache_log_contains("gfx_shader_pair_interface entry missing"),
         "pairing: the reason line names the missing interface entry");
   CHECK(pipe_gfx_compiles == 6,
         "pairing: without the interface entry both stages are compiled again");
   CHECK(after.hits == before.hits && after.misses == before.misses + 2 &&
            after.pair_mismatches == before.pair_mismatches,
         "pairing: a missing interface entry moves the two stage hits to "
         "misses and counts no pair mismatch");
   CHECK(d3d12_pipeline_gfx_get_vertex_shader(pso_mem[6]) != NULL &&
            d3d12_pipeline_gfx_get_fragment_shader(pso_mem[6]) != NULL,
         "pairing: the pipeline state recompiled without the interface entry "
         "has both stages");
   printf("  info pairing %s: gfx compiles %u, pair mismatches %llu\n", tag,
          pipe_gfx_compiles, (unsigned long long)after.pair_mismatches);

   for (i = 7; i-- > 0;)
      d3d12_pipeline_destroy(pipe_device_handle(), h_pso[i]);
   d3d12_shader_destroy(pipe_device_handle(), h_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_vs2);
   d3d12_shader_destroy(pipe_device_handle(), h_ps_lin);
   d3d12_shader_destroy(pipe_device_handle(), h_ps_nop);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   cache_log_begin();
   d3d12_shader_cache_finish(&pipe_dev);
   CHECK(cache_log_contains("pair mismatches=2"),
         "pairing: the summary line reports the two pair mismatches");
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 9d 与 8c 的桩：读回摘要的两项一律回 E_FAIL（真后端在设备、着色器或阶段
 * 不对时回的同一个码），并记调用次数，核对确实走到了取摘要这一步。 */
static unsigned pipe_summary_failures;

static HRESULT
pipe_failing_gfx_shader_cache_info(struct d3d12_device *dev,
                                   void *vertex_shader, void *task_shader,
                                   void *mesh_shader, void *hull_shader,
                                   void *domain_shader, void *geometry_shader,
                                   void *fragment_shader,
                                   struct d3d12_device_gfx_shader_info *out_info)
{
   (void)dev;
   (void)vertex_shader;
   (void)task_shader;
   (void)mesh_shader;
   (void)hull_shader;
   (void)domain_shader;
   (void)geometry_shader;
   (void)fragment_shader;
   (void)out_info;
   pipe_summary_failures++;
   return E_FAIL;
}

static HRESULT
pipe_failing_shader_cache_info(struct d3d12_device *dev, void *shader,
                               struct d3d12_device_shader_info *out_info)
{
   (void)dev;
   (void)shader;
   (void)out_info;
   pipe_summary_failures++;
   return E_FAIL;
}

/* 组 9d：两段都命中、配对通过、但取不到摘要。先建 (VS, PS) 与只有顶点段的
 * (VS_ONLY) 各一次（各编一次、存下条目），再把后端表的 gfx_shader_cache_info
 * 换成回 E_FAIL 的桩，各建一次：
 *   - (VS, PS)：两段命中、配对相容，取摘要失败，两段重编；计数相对建之前
 *     lookups +2、hits +0、misses +2、pair_mismatches +0；
 *   - (VS_ONLY)：顶点段命中，没有像素段时配对相容，取摘要失败，重编；
 *     lookups +1、hits +0、misses +1、pair_mismatches +0。
 * 最后换回真后端的一项再建 (VS, PS)：两段命中且换用，hits +2，不编，说明前两次
 * 的条目仍可用、计数只因取不到摘要而移。use_0118 为真时在 0118 版上同样走一遍。 */
static void
case_pipeline_gfx_summary_unavailable(bool use_0118)
{
   static unsigned char rsig_mem[8192];
   static unsigned char vs_mem[4096];
   static unsigned char vs_only_mem[4096];
   static unsigned char ps_mem[4096];
   static unsigned char pso_mem[5][16384];
   static unsigned char blend_mem[1024];
   static unsigned char ds_mem[1024];
   static unsigned char raster_mem[1024];
   static const unsigned char hash_vs[D3D12_DXIL_SHADER_HASH_BYTES] = { 0x55 };
   static const unsigned char hash_vs_only[D3D12_DXIL_SHADER_HASH_BYTES] = {
      0x66
   };
   const char *tag = use_0118 ? "0118" : "0021";
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_vs, h_vs_only, h_ps, h_none;
   D3D12DDI_HBLENDSTATE h_blend;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   D3D12DDI_HPIPELINESTATE h_pso[5];
   struct d3d12_shader_cache_counts before, after;
   struct d3d12_cache_key vs_key, ps_key, vs_only_key;
   const struct d3d12_cache_key *keys[2];
   int unused_before;
   unsigned i;
   char what[192];

   memset(&h_none, 0, sizeof(h_none));
   printf("  -- case: graphics cache hits whose summary is unavailable (%s)\n",
          tag);
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   d3d12_fake_rt_set_cache_store_hr(&rt, S_OK);
   pipe_gfx_compiles = 0;
   pipe_error_count = 0;
   pipe_summary_failures = 0;
   if (use_0118)
      CHECK(pipe_device_build_0118(),
            "summary unavailable: pipeline device built with the 0118 cache "
            "enabled");
   else
      CHECK(pipe_device_build(true),
            "summary unavailable: pipeline device built with the 0021 cache "
            "enabled");

   h_rs = pipe_create_root_signature(rsig_mem, NULL, 0);
   memset(vs_out, 0, sizeof(vs_out));
   vs_out[0].SystemValue = (D3D10_SB_NAME)1; /* SV_Position */
   vs_out[0].Register = 0;
   vs_out[0].Mask = 0xf;
   vs_out[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   vs_out[0].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   /* 两份顶点段是同一份语料、按不同的 ShaderCodeHash 建，两者的键不同：只有
    * 顶点段的管线状态不会命中与像素段一起编出的那份条目。 */
   h_vs = pipe_create_shader_io_hash(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], vs_mem, h_rs,
      NULL, 0, vs_out, 1, hash_vs);
   h_vs_only = pipe_create_shader_io_hash(
      D3D12_DXIL_SHADER_VERTEX,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], vs_only_mem,
      h_rs, NULL, 0, vs_out, 1, hash_vs_only);
   h_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                             ps_mem, h_rs, NULL, 0);
   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_ds = pipe_create_depth_stencil_state(ds_mem, sizeof(ds_mem));
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));

   /* 先各编一次、存下条目：(VS, PS) 两条，(VS_ONLY) 一条。 */
   h_pso[0] = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps, h_blend, h_ds,
                                  h_raster, 1, pso_mem[0]);
   h_pso[1] = pipe_create_gfx_pso_opts(
      h_rs, h_vs_only, h_none, h_none, h_blend, h_ds, h_raster, 1,
      D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 0, pso_mem[1]);
   snprintf(what, sizeof(what),
            "summary unavailable %s: the two first pipeline states compile "
            "once each and store three entries",
            tag);
   CHECK(pipe_gfx_compiles == 2 && d3d12_fake_rt_cache_entry_count(&rt) == 3,
         what);
   CHECK(!d3d12_pipeline_gfx_has_pixel(pso_mem[1]),
         "summary unavailable: the vertex-only pipeline state has no pixel "
         "stage");

   /* 重编之后再存时运行时对已有的键回 ALREADY_EXISTS（真实运行时的行为）。 */
   d3d12_fake_rt_set_cache_store_hr(&rt, DXGI_ERROR_ALREADY_EXISTS);
   pipe_shader = *pipe_backend.shader;
   pipe_shader.gfx_shader_cache_info = pipe_failing_gfx_shader_cache_info;
   pipe_backend.shader = &pipe_shader;

   CHECK(d3d12_pipeline_gfx_get_cache_key(pso_mem[0], D3D12_GFX_SHADER_VERTEX,
                                          &vs_key) &&
            d3d12_pipeline_gfx_get_cache_key(pso_mem[0], D3D12_GFX_SHADER_PIXEL,
                                             &ps_key) &&
            d3d12_pipeline_gfx_get_cache_key(pso_mem[1],
                                             D3D12_GFX_SHADER_VERTEX,
                                             &vs_only_key),
         "summary unavailable: the first pipeline states carry their keys");

   /* (VS, PS)：两段命中、配对相容、取摘要失败。 */
   d3d12_shader_cache_counts(&pipe_dev, &before);
   cache_log_begin();
   unused_before = d3d12_fake_rt_cache_unused_count(&rt);
   h_pso[2] = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps, h_blend, h_ds,
                                  h_raster, 1, pso_mem[2]);
   d3d12_shader_cache_counts(&pipe_dev, &after);
   printf("  info summary unavailable %s (vertex+pixel): unused-value calls "
          "+%d\n",
          tag, d3d12_fake_rt_cache_unused_count(&rt) - unused_before);
   snprintf(what, sizeof(what),
            "summary unavailable %s: (VS, PS) reports %d unused values", tag,
            use_0118 ? 2 : 0);
   CHECK(d3d12_fake_rt_cache_unused_count(&rt) ==
            unused_before + (use_0118 ? 2 : 0),
         what);
   if (use_0118) {
      keys[0] = &vs_key;
      keys[1] = &ps_key;
      pipe_check_unused_calls(unused_before, keys, 2, (void *)0x5678,
                              "summary unavailable 0118 (vertex+pixel)");
   }
   printf("  info summary unavailable %s (vertex+pixel): lookups +%llu hits "
          "+%llu misses +%llu pair mismatches +%llu\n",
          tag, (unsigned long long)(after.lookups - before.lookups),
          (unsigned long long)(after.hits - before.hits),
          (unsigned long long)(after.misses - before.misses),
          (unsigned long long)(after.pair_mismatches -
                               before.pair_mismatches));
   CHECK(cache_log_contains("shader cache hit: stage vertex key ") &&
            cache_log_contains("shader cache hit: stage pixel key "),
         "summary unavailable: (VS, PS) hits both stages");
   CHECK(!cache_log_contains("do not pair"),
         "summary unavailable: the (VS, PS) hits pair (no mismatch line)");
   CHECK(pipe_summary_failures == 1,
         "summary unavailable: the summary is asked once after the pairing "
         "check passes");
   CHECK(pipe_gfx_compiles == 3,
         "summary unavailable: (VS, PS) is translated and compiled again");
   CHECK(after.lookups == before.lookups + 2 && after.hits == before.hits &&
            after.misses == before.misses + 2 &&
            after.pair_mismatches == before.pair_mismatches,
         "summary unavailable: the two stage hits are counted as misses and "
         "no pair mismatch is counted");
   CHECK(d3d12_pipeline_gfx_get_vertex_shader(pso_mem[2]) != NULL &&
            d3d12_pipeline_gfx_get_fragment_shader(pso_mem[2]) != NULL,
         "summary unavailable: the recompiled (VS, PS) has both stages");

   /* (VS_ONLY)：一次查询命中、没有像素段时配对相容、取摘要失败。 */
   d3d12_shader_cache_counts(&pipe_dev, &before);
   cache_log_begin();
   unused_before = d3d12_fake_rt_cache_unused_count(&rt);
   h_pso[3] = pipe_create_gfx_pso_opts(
      h_rs, h_vs_only, h_none, h_none, h_blend, h_ds, h_raster, 1,
      D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 0, pso_mem[3]);
   d3d12_shader_cache_counts(&pipe_dev, &after);
   printf("  info summary unavailable %s (vertex only): unused-value calls "
          "+%d\n",
          tag, d3d12_fake_rt_cache_unused_count(&rt) - unused_before);
   snprintf(what, sizeof(what),
            "summary unavailable %s: (VS_ONLY) reports %d unused values", tag,
            use_0118 ? 1 : 0);
   CHECK(d3d12_fake_rt_cache_unused_count(&rt) ==
            unused_before + (use_0118 ? 1 : 0),
         what);
   if (use_0118) {
      keys[0] = &vs_only_key;
      pipe_check_unused_calls(unused_before, keys, 1, (void *)0x5678,
                              "summary unavailable 0118 (vertex only)");
   }
   printf("  info summary unavailable %s (vertex only): lookups +%llu hits "
          "+%llu misses +%llu pair mismatches +%llu\n",
          tag, (unsigned long long)(after.lookups - before.lookups),
          (unsigned long long)(after.hits - before.hits),
          (unsigned long long)(after.misses - before.misses),
          (unsigned long long)(after.pair_mismatches -
                               before.pair_mismatches));
   CHECK(cache_log_contains("shader cache hit: stage vertex key ") &&
            !cache_log_contains("stage pixel key "),
         "summary unavailable: the vertex-only pipeline state looks up and "
         "hits the vertex stage only");
   CHECK(pipe_summary_failures == 2,
         "summary unavailable: the vertex-only summary is asked once");
   CHECK(pipe_gfx_compiles == 4,
         "summary unavailable: the vertex-only pipeline state is compiled "
         "again");
   CHECK(after.lookups == before.lookups + 1 && after.hits == before.hits &&
            after.misses == before.misses + 1 &&
            after.pair_mismatches == before.pair_mismatches,
         "summary unavailable: the one vertex hit is counted as a miss and no "
         "pair mismatch is counted");
   CHECK(d3d12_pipeline_gfx_get_vertex_shader(pso_mem[3]) != NULL,
         "summary unavailable: the recompiled vertex-only pipeline state has "
         "its vertex stage");

   /* 换回真后端的一项：同一对条目仍然换用，命中照计。 */
   pipe_shader = *pipe_backend.shader;
   pipe_shader.gfx_shader_cache_info =
      d3d12_device_backend_panvk.shader->gfx_shader_cache_info;
   pipe_backend.shader = &pipe_shader;
   d3d12_fake_rt_set_cache_store_hr(&rt, S_OK);
   d3d12_shader_cache_counts(&pipe_dev, &before);
   unused_before = d3d12_fake_rt_cache_unused_count(&rt);
   h_pso[4] = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps, h_blend, h_ds,
                                  h_raster, 1, pso_mem[4]);
   d3d12_shader_cache_counts(&pipe_dev, &after);
   CHECK(pipe_gfx_compiles == 4 && after.hits == before.hits + 2 &&
            after.misses == before.misses,
         "summary unavailable: with the real summary entry (VS, PS) hits "
         "and compiles nothing");
   printf("  info summary unavailable %s (hit and used): unused-value calls "
          "+%d\n",
          tag, d3d12_fake_rt_cache_unused_count(&rt) - unused_before);
   CHECK(d3d12_fake_rt_cache_unused_count(&rt) == unused_before,
         "summary unavailable: the two stages that are used report no unused "
         "value");

   for (i = 5; i-- > 0;)
      d3d12_pipeline_destroy(pipe_device_handle(), h_pso[i]);
   d3d12_shader_destroy(pipe_device_handle(), h_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_vs_only);
   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   d3d12_shader_cache_finish(&pipe_dev);
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 9e：只命中一段。同一组 VS/PS 先按 1 采样建一次（两段都编、存两条），再按
 * 4 采样建一次：顶点键不受采样数影响而命中，像素键随采样数改变而未命中（组 9b
 * 的做法）。命中的顶点段交回、两段重编，查询时计的那一次命中移到未命中：计数
 * 相对第二次建之前 lookups +2、hits +0、misses +2、pair_mismatches +0，管线
 * 状态仍然建成、两段都在。use_0118 为真时在 0118 版上同样走一遍。 */
static void
case_pipeline_gfx_one_stage_hit(bool use_0118)
{
   static unsigned char rsig_mem[8192];
   static unsigned char vs_mem[4096];
   static unsigned char ps_mem[4096];
   static unsigned char pso1_mem[16384];
   static unsigned char pso4_mem[16384];
   static unsigned char blend_mem[1024];
   static unsigned char ds_mem[1024];
   static unsigned char raster_mem[1024];
   const char *tag = use_0118 ? "0118" : "0021";
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_vs, h_ps, h_none;
   D3D12DDI_HBLENDSTATE h_blend;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   D3D12DDI_HPIPELINESTATE h_pso1, h_pso4;
   struct d3d12_shader_cache_counts before, after;
   struct d3d12_cache_key vs_key, ps4_key;
   const struct d3d12_cache_key *keys[2];
   int unused_before;

   memset(&h_none, 0, sizeof(h_none));
   printf("  -- case: graphics cache hit on one stage only (%s)\n", tag);
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   d3d12_fake_rt_set_cache_store_hr(&rt, S_OK);
   pipe_gfx_compiles = 0;
   pipe_error_count = 0;
   if (use_0118)
      CHECK(pipe_device_build_0118(),
            "one stage hit: pipeline device built with the 0118 cache enabled");
   else
      CHECK(pipe_device_build(true),
            "one stage hit: pipeline device built with the 0021 cache enabled");

   h_rs = pipe_create_root_signature(rsig_mem, NULL, 0);
   memset(vs_out, 0, sizeof(vs_out));
   vs_out[0].SystemValue = (D3D10_SB_NAME)1; /* SV_Position */
   vs_out[0].Register = 0;
   vs_out[0].Mask = 0xf;
   vs_out[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   vs_out[0].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   h_vs = pipe_create_shader(D3D12_DXIL_SHADER_VERTEX,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                             vs_mem, h_rs, vs_out, 1);
   h_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                             ps_mem, h_rs, NULL, 0);
   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_ds = pipe_create_depth_stencil_state(ds_mem, sizeof(ds_mem));
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));

   h_pso1 = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps, h_blend, h_ds,
                                h_raster, 1, pso1_mem);
   CHECK(pipe_gfx_compiles == 1 && d3d12_fake_rt_cache_entry_count(&rt) == 2,
         "one stage hit: the 1x pipeline state compiles once and stores two "
         "entries");

   d3d12_shader_cache_counts(&pipe_dev, &before);
   cache_log_begin();
   unused_before = d3d12_fake_rt_cache_unused_count(&rt);
   h_pso4 = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps, h_blend, h_ds,
                                h_raster, 4, pso4_mem);
   d3d12_shader_cache_counts(&pipe_dev, &after);
   /* 0118 版上这一次有两次未用回调：像素段查询时运行时回 DXGI_ERROR_NOT_FOUND，
    * 查缓存一侧照"没有这个键"调一次（键是像素段的）；随后顶点段的命中被放弃，
    * 判定处再调一次（键是顶点段的）。0021 版没有这项回调。 */
   printf("  info one stage hit %s: unused-value calls +%d\n", tag,
          d3d12_fake_rt_cache_unused_count(&rt) - unused_before);
   CHECK(d3d12_fake_rt_cache_unused_count(&rt) ==
            unused_before + (use_0118 ? 2 : 0),
         use_0118 ? "one stage hit 0118: the pixel miss and the discarded "
                    "vertex hit report two unused values"
                  : "one stage hit 0021: no unused-value callback exists");
   if (use_0118) {
      CHECK(d3d12_pipeline_gfx_get_cache_key(pso4_mem, D3D12_GFX_SHADER_VERTEX,
                                             &vs_key) &&
               d3d12_pipeline_gfx_get_cache_key(pso4_mem,
                                                D3D12_GFX_SHADER_PIXEL,
                                                &ps4_key),
            "one stage hit: the 4x pipeline state carries both keys");
      keys[0] = &ps4_key;
      keys[1] = &vs_key;
      pipe_check_unused_calls(unused_before, keys, 2, (void *)0x5678,
                              "one stage hit 0118");
   }
   printf("  info one stage hit %s: lookups +%llu hits +%llu misses +%llu "
          "pair mismatches +%llu\n",
          tag, (unsigned long long)(after.lookups - before.lookups),
          (unsigned long long)(after.hits - before.hits),
          (unsigned long long)(after.misses - before.misses),
          (unsigned long long)(after.pair_mismatches -
                               before.pair_mismatches));
   CHECK(cache_log_contains("shader cache hit: stage vertex key ") &&
            cache_log_contains("shader cache miss: stage pixel key "),
         "one stage hit: the 4x creation hits the vertex stage and misses the "
         "pixel stage");
   CHECK(cache_log_contains(
            "only the vertex stage of the two stages was a cache hit"),
         "one stage hit: the one-stage reason line is written");
   CHECK(!cache_log_contains("do not pair"),
         "one stage hit: no pair mismatch line is written");
   CHECK(pipe_gfx_compiles == 2,
         "one stage hit: both stages are translated and compiled again");
   CHECK(after.lookups == before.lookups + 2 && after.hits == before.hits &&
            after.misses == before.misses + 2 &&
            after.pair_mismatches == before.pair_mismatches,
         "one stage hit: the vertex hit is counted as a miss and no pair "
         "mismatch is counted");
   CHECK(d3d12_pipeline_gfx_get_vertex_shader(pso4_mem) != NULL &&
            d3d12_pipeline_gfx_get_fragment_shader(pso4_mem) != NULL,
         "one stage hit: the recompiled 4x pipeline state has both stages");

   d3d12_pipeline_destroy(pipe_device_handle(), h_pso4);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso1);
   d3d12_shader_destroy(pipe_device_handle(), h_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   d3d12_shader_cache_finish(&pipe_dev);
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 8c：计算管线命中而取不到摘要。同一计算管线先建一次（编一次、存一条），
 * 再把后端表的 shader_cache_info 换成回 E_FAIL 的桩建一次：查询命中、取摘要
 * 失败、写未命中行并重编；计数相对建之前 lookups +1、hits +0、misses +1。
 * use_0118 为真时在 0118 版上同样走一遍，另核被放弃的那份值调一次未用回调。 */
static void
case_pipeline_compute_summary_unavailable(bool use_0118)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso1_mem[8192];
   static unsigned char pso2_mem[8192];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso1, h_pso2;
   struct d3d12_shader_cache_counts before, after;
   struct d3d12_cache_key key;
   const struct d3d12_cache_key *keys[1];
   const char *tag = use_0118 ? "0118" : "0021";
   int unused_before;

   printf("  -- case: a compute cache hit whose summary is unavailable (%s)\n",
          tag);
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   d3d12_fake_rt_set_cache_store_hr(&rt, S_OK);
   pipe_compute_compiles = 0;
   pipe_error_count = 0;
   pipe_summary_failures = 0;

   if (use_0118)
      CHECK(pipe_device_build_0118(),
            "compute summary unavailable: pipeline device built with the 0118 "
            "cache enabled");
   else
      CHECK(pipe_device_build(true),
            "compute summary unavailable: pipeline device built with the cache "
            "enabled");
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[0].Constants.Num32BitValues = 4;
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   h_rs = pipe_create_root_signature(rsig_mem, params, 2);
   h_shader = pipe_create_shader(
      D3D12_DXIL_SHADER_COMPUTE,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS], shader_mem, h_rs,
      NULL, 0);

   h_pso1 = pipe_create_compute_pso(h_rs, h_shader, pso1_mem);
   CHECK(pipe_compute_compiles == 1 && d3d12_fake_rt_cache_entry_count(&rt) == 1,
         "compute summary unavailable: the first creation compiles once and "
         "stores one entry");

   d3d12_fake_rt_set_cache_store_hr(&rt, DXGI_ERROR_ALREADY_EXISTS);
   pipe_shader = *pipe_backend.shader;
   pipe_shader.shader_cache_info = pipe_failing_shader_cache_info;
   pipe_backend.shader = &pipe_shader;
   d3d12_shader_cache_counts(&pipe_dev, &before);
   cache_log_begin();
   unused_before = d3d12_fake_rt_cache_unused_count(&rt);
   h_pso2 = pipe_create_compute_pso(h_rs, h_shader, pso2_mem);
   d3d12_shader_cache_counts(&pipe_dev, &after);
   pipe_shader = *pipe_backend.shader;
   pipe_shader.shader_cache_info = d3d12_device_backend_panvk.shader->shader_cache_info;
   pipe_backend.shader = &pipe_shader;
   d3d12_fake_rt_set_cache_store_hr(&rt, S_OK);
   printf("  info compute summary unavailable %s: unused-value calls +%d\n",
          tag, d3d12_fake_rt_cache_unused_count(&rt) - unused_before);
   CHECK(d3d12_fake_rt_cache_unused_count(&rt) ==
            unused_before + (use_0118 ? 1 : 0),
         use_0118 ? "compute summary unavailable 0118: the discarded hit "
                    "reports one unused value"
                  : "compute summary unavailable 0021: no unused-value "
                    "callback exists");
   if (use_0118) {
      CHECK(d3d12_pipeline_get_cache_key(
               (const struct d3d12_pipeline *)pso1_mem, &key),
            "compute summary unavailable: the pipeline state carries a key");
      keys[0] = &key;
      pipe_check_unused_calls(unused_before, keys, 1, (void *)0x1234,
                              "compute summary unavailable 0118");
   }
   printf("  info compute summary unavailable: lookups +%llu hits +%llu "
          "misses +%llu\n",
          (unsigned long long)(after.lookups - before.lookups),
          (unsigned long long)(after.hits - before.hits),
          (unsigned long long)(after.misses - before.misses));
   CHECK(pipe_summary_failures == 1,
         "compute summary unavailable: the summary is asked once after the "
         "hit");
   CHECK(cache_log_contains("shader cache miss: stage compute key ") &&
            !cache_log_contains("shader cache hit: stage compute key "),
         "compute summary unavailable: the miss line is written, no hit line");
   CHECK(pipe_compute_compiles == 2,
         "compute summary unavailable: the shader is compiled again");
   CHECK(after.lookups == before.lookups + 1 && after.hits == before.hits &&
            after.misses == before.misses + 1,
         "compute summary unavailable: the hit is counted as a miss");
   CHECK(d3d12_pipeline_get_shader((const struct d3d12_pipeline *)pso2_mem) !=
            NULL,
         "compute summary unavailable: the recompiled pipeline state has its "
         "shader");

   d3d12_pipeline_destroy(pipe_device_handle(), h_pso2);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso1);
   d3d12_shader_destroy(pipe_device_handle(), h_shader);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   d3d12_shader_cache_finish(&pipe_dev);
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 9b：像素键必须带上两个输出选项（回归断言）。同一组
 * VS/PS 与状态，只把 SampleDesc.Count 从 1 改成 4 再建一次：顶点键必须不变
 * （顶点段按 0 译，不受采样数影响），像素键必须变（变体键的偏移 36 是采样数），
 * 因此这次是顶点命中、像素未命中：两段必须重编（计数 +1），并写一行"只命中
 * 一段"的原因。改键之前的实现在变体键定稿之前就拼像素键，采样数恒写 0，这里
 * 会误命中而编译次数不增。 */
static void
case_pipeline_gfx_sample_count(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char vs_mem[4096];
   static unsigned char ps_mem[4096];
   static unsigned char pso1_mem[16384];
   static unsigned char pso4_mem[16384];
   static unsigned char blend_mem[1024];
   static unsigned char ds_mem[1024];
   static unsigned char raster_mem[1024];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_vs, h_ps, h_none;
   D3D12DDI_HBLENDSTATE h_blend;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   D3D12DDI_HPIPELINESTATE h_pso1, h_pso4;
   struct d3d12_pipeline_gfx_info info1, info4;
   struct d3d12_cache_key vertex1, pixel1, vertex4, pixel4;
   unsigned compiles_after_first;

   memset(&h_none, 0, sizeof(h_none));

   printf("  -- case: the pixel key follows the sample count\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build(true),
         "pipeline device built on the real backend with the cache enabled");
   h_rs = pipe_create_root_signature(rsig_mem, NULL, 0);
   memset(vs_out, 0, sizeof(vs_out));
   vs_out[0].SystemValue = (D3D10_SB_NAME)1; /* SV_Position */
   vs_out[0].Register = 0;
   vs_out[0].Mask = 0xf;
   vs_out[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   vs_out[0].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   h_vs = pipe_create_shader(D3D12_DXIL_SHADER_VERTEX,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                             vs_mem, h_rs, vs_out, 1);
   h_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                             ps_mem, h_rs, NULL, 0);
   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_ds = pipe_create_depth_stencil_state(ds_mem, sizeof(ds_mem));
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));

   /* 1 采样：两段都未命中、两段都编，两份键存下来作基准。 */
   h_pso1 = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps, h_blend, h_ds,
                                h_raster, 1, pso1_mem);
   CHECK(pipe_gfx_compiles == 1,
         "the 1x pipeline state compiles once");
   compiles_after_first = pipe_gfx_compiles;
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso1_mem, D3D12_GFX_SHADER_VERTEX,
                                          &vertex1) &&
         d3d12_pipeline_gfx_get_cache_key(pso1_mem, D3D12_GFX_SHADER_PIXEL,
                                          &pixel1),
         "the 1x pipeline state carries both stage keys");

   /* 4 采样：顶点键不变（命中），像素键变（未命中），两段必须重编。 */
   h_pso4 = pipe_create_gfx_pso(h_rs, h_vs, h_none, h_ps, h_blend, h_ds,
                                h_raster, 4, pso4_mem);
   CHECK(pipe_gfx_compiles == compiles_after_first + 1,
         "the 4x pipeline state compiles both stages again (the sample count "
         "made the pixel key differ)");
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso4_mem, D3D12_GFX_SHADER_VERTEX,
                                          &vertex4) &&
         d3d12_cache_key_equal(&vertex1, &vertex4),
         "the sample count leaves the vertex key unchanged");
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso4_mem, D3D12_GFX_SHADER_PIXEL,
                                          &pixel4) &&
         !d3d12_cache_key_equal(&pixel1, &pixel4),
         "the sample count changes the pixel key");
   CHECK(pixel4.bytes[D3D12_CACHE_KEY_OFF_SAMPLE_COUNT] == 4u,
         "the pixel key records the 4-sample count in its variant section");
   CHECK(cache_log_contains("shader cache hit: stage vertex key ") &&
         cache_log_contains("shader cache miss: stage pixel key "),
         "the 4x creation hits the vertex stage and misses the pixel stage");
   CHECK(cache_log_contains(
            "only the vertex stage of the two stages was a cache hit") &&
         cache_log_times("only the vertex stage of the two stages was a "
                         "cache hit") == 1,
         "one hit stage writes one reason line, once");
   CHECK(d3d12_pipeline_gfx_get_info(pso4_mem, &info4) &&
         info4.sample_count == 4u && info4.has_pixel &&
         d3d12_pipeline_gfx_get_info(pso1_mem, &info1) &&
         info1.sample_count == 1u,
         "the two pipeline states keep their own sample counts");

   d3d12_pipeline_destroy(pipe_device_handle(), h_pso4);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso1);
   d3d12_shader_destroy(pipe_device_handle(), h_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 9c：有几何段的管线状态不查、不存运行时着色器缓存，也不从管线库换用。缓存
 * 可用、假运行时的缓存空着：同一组三段管线状态建两次，两次都走三段编译，查询与
 * 存入回调一次也不调，对象记下几何句柄，建成行带 gs= 而不带缓存命中后缀；第一次
 * 遇到时写一行原因，同一原因只写一次。 */
static void
case_pipeline_gfx_geometry(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char vs_mem[4096];
   static unsigned char gs_mem[4096];
   static unsigned char ps_mem[4096];
   static unsigned char pso1_mem[16384];
   static unsigned char pso2_mem[16384];
   static unsigned char blend_mem[1024];
   static unsigned char ds_mem[1024];
   static unsigned char raster_mem[1024];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_vs, h_gs, h_ps;
   D3D12DDI_HBLENDSTATE h_blend;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   D3D12DDI_HPIPELINESTATE h_pso1, h_pso2;
   struct d3d12_pipeline_gfx_info info1, info2;
   int cache_calls;

   printf("  -- case: a geometry pipeline state skips the shader cache\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build(true),
         "pipeline device built on the real backend with the cache enabled");
   h_rs = pipe_create_root_signature(rsig_mem, NULL, 0);
   memset(vs_out, 0, sizeof(vs_out));
   vs_out[0].SystemValue = (D3D10_SB_NAME)1; /* SV_Position */
   vs_out[0].Register = 0;
   vs_out[0].Mask = 0xf;
   vs_out[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   vs_out[0].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   h_vs = pipe_create_shader(D3D12_DXIL_SHADER_VERTEX,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                             vs_mem, h_rs, vs_out, 1);
   /* 几何段：输入接上一段的 SV_Position，输出原样交像素段；像素段不收输入。 */
   h_gs = pipe_create_shader_io(
      D3D12_DXIL_SHADER_GEOMETRY,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH], gs_mem, h_rs,
      vs_out, 1, vs_out, 1);
   h_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                             ps_mem, h_rs, NULL, 0);
   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_ds = pipe_create_depth_stencil_state(ds_mem, sizeof(ds_mem));
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));

   cache_calls = d3d12_fake_rt_cache_call_count(&rt);
   h_pso1 = pipe_create_gfx_pso(h_rs, h_vs, h_gs, h_ps, h_blend, h_ds,
                                h_raster, 1, pso1_mem);
   CHECK(pipe_gfx_compiles == 1,
         "the geometry pipeline state enters the graphics compiler once");
   CHECK(d3d12_fake_rt_cache_call_count(&rt) == cache_calls,
         "no runtime cache callback is called for a geometry pipeline state");
   CHECK(!cache_log_contains("shader cache miss") &&
         !cache_log_contains("shader cache hit"),
         "no cache hit or miss line is written for a geometry pipeline state");
   CHECK(cache_log_contains("geometry stage present") &&
         cache_log_times("the shader cache is not used") == 1,
         "one reason line names the geometry stage (written once)");
   CHECK(d3d12_pipeline_gfx_get_info(pso1_mem, &info1) && info1.has_geometry,
         "the object records the geometry stage");
   CHECK(d3d12_pipeline_gfx_get_geometry_shader(pso1_mem) != NULL,
         "the object hands out the geometry shader");
   CHECK(cache_log_contains(", gs=") && !cache_log_contains(", gs=none"),
         "the created line carries the geometry hash instead of gs=none");
   CHECK(!cache_log_contains(", shader cache hit") &&
         !cache_log_contains(", pipeline library hit"),
         "the created line carries no cache hit suffix");

   h_pso2 = pipe_create_gfx_pso(h_rs, h_vs, h_gs, h_ps, h_blend, h_ds,
                                h_raster, 1, pso2_mem);
   CHECK(pipe_gfx_compiles == 2,
         "the second geometry pipeline state compiles again (nothing was "
         "stored by the first one)");
   CHECK(d3d12_fake_rt_cache_call_count(&rt) == cache_calls,
         "the second creation calls no runtime cache callback either");
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 0,
         "the cache of the runtime stays empty");
   CHECK(cache_log_times("geometry stage present") == 1,
         "the reason line is written once for both creations");
   CHECK(d3d12_pipeline_gfx_get_info(pso2_mem, &info2) && info2.has_geometry &&
         memcmp(info1.geometry_hash.Hash, info2.geometry_hash.Hash,
                sizeof(info2.geometry_hash.Hash)) == 0,
         "both pipeline states carry the same geometry hash");

   d3d12_pipeline_destroy(pipe_device_handle(), h_pso2);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso1);
   d3d12_shader_destroy(pipe_device_handle(), h_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_gs);
   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 9d：填充模式进两段键。同一组着色器与状态，先建实心填充的管线状态（两段各存
 * 一条），再建线框填充的：两段查询都未命中（两段键都不同），两段重编一次。再建一次
 * 线框：两段都命中。顶点段的二进制是否因填充模式改变取决于设备有没有启用
 * geometryShader（见正文的断言）。 */
static void
case_pipeline_gfx_wireframe(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char vs_mem[4096];
   static unsigned char ps_mem[4096];
   static unsigned char pso_solid_mem[16384];
   static unsigned char pso_wire_mem[16384];
   static unsigned char pso_wire2_mem[16384];
   static unsigned char blend_mem[1024];
   static unsigned char ds_mem[1024];
   static unsigned char raster_solid_mem[1024];
   static unsigned char raster_wire_mem[1024];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_vs, h_ps;
   D3D12DDI_HBLENDSTATE h_blend;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds;
   D3D12DDI_HRASTERIZERSTATE h_raster_solid, h_raster_wire;
   D3D12DDI_HPIPELINESTATE h_pso_solid, h_pso_wire, h_pso_wire2;
   struct d3d12_cache_key vsolid, psolid, vwire, pwire;
   void *vs_solid, *vs_wire, *ps_solid, *ps_wire;
   unsigned compiles_after_solid;

   printf("  -- case: the fill mode changes both stage keys\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build(true),
         "pipeline device built on the real backend with the cache enabled");
   h_rs = pipe_create_root_signature(rsig_mem, NULL, 0);
   memset(vs_out, 0, sizeof(vs_out));
   vs_out[0].SystemValue = (D3D10_SB_NAME)1; /* SV_Position */
   vs_out[0].Register = 0;
   vs_out[0].Mask = 0xf;
   vs_out[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   vs_out[0].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   h_vs = pipe_create_shader(D3D12_DXIL_SHADER_VERTEX,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                             vs_mem, h_rs, vs_out, 1);
   h_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                             ps_mem, h_rs, NULL, 0);
   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_ds = pipe_create_depth_stencil_state(ds_mem, sizeof(ds_mem));
   h_raster_solid = pipe_create_rasterizer_state_fill(raster_solid_mem,
                                                     sizeof(raster_solid_mem), 3);
   h_raster_wire = pipe_create_rasterizer_state_fill(raster_wire_mem,
                                                    sizeof(raster_wire_mem), 2);

   /* 实心填充：两段未命中，各存一条。 */
   h_pso_solid = pipe_create_gfx_pso(h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps,
                                     h_blend, h_ds, h_raster_solid, 1,
                                     pso_solid_mem);
   CHECK(pipe_gfx_compiles == 1,
         "the solid pipeline state compiles the two stages once");
   compiles_after_solid = pipe_gfx_compiles;
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 2,
         "the solid pipeline state stores one entry per stage");
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso_solid_mem, D3D12_GFX_SHADER_VERTEX,
                                           &vsolid) &&
         d3d12_pipeline_gfx_get_cache_key(pso_solid_mem, D3D12_GFX_SHADER_PIXEL,
                                           &psolid),
         "the solid pipeline state carries both stage keys");
   CHECK(vsolid.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u &&
         psolid.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 0u,
         "the solid keys record the fill mode as 0");

   /* 线框：两段键都变，两段查询都未命中，重编一次。 */
   h_pso_wire = pipe_create_gfx_pso(h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps,
                                    h_blend, h_ds, h_raster_wire, 1,
                                    pso_wire_mem);
   CHECK(pipe_gfx_compiles == compiles_after_solid + 1,
         "the wireframe pipeline state compiles both stages again");
   CHECK(cache_log_times("shader cache miss: stage vertex key ") == 2 &&
         cache_log_times("shader cache miss: stage pixel key ") == 2,
         "both stage lookups miss for the solid and the wireframe pipeline "
         "states");
   CHECK(!cache_log_contains("shader cache hit") &&
         !cache_log_contains("only the vertex stage of the two stages was a "
                             "cache hit"),
         "neither the solid nor the wireframe pipeline state hits a stage");
   CHECK(d3d12_fake_rt_cache_entry_count(&rt) == 4,
         "the wireframe pipeline state stores one more entry per stage");
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso_wire_mem, D3D12_GFX_SHADER_VERTEX,
                                          &vwire) &&
         d3d12_pipeline_gfx_get_cache_key(pso_wire_mem, D3D12_GFX_SHADER_PIXEL,
                                          &pwire),
         "the wireframe pipeline state carries both stage keys");
   CHECK(!d3d12_cache_key_equal(&vsolid, &vwire) &&
         !d3d12_cache_key_equal(&psolid, &pwire),
         "the two fill modes give different vertex and pixel keys");
   CHECK(vwire.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 1u &&
         pwire.bytes[D3D12_CACHE_KEY_OFF_WIREFRAME] == 1u,
         "the wireframe keys record the fill mode as 1");

   /* 填充模式是否改变顶点段的二进制取决于设备：内部设备启用 geometryShader 时，
    * 软件变体在两种填充模式下都编（邻接拓扑这一种用途恒在），两份字节相同；只启用
    * fillModeNonSolid 而没有启用 geometryShader 时，只有线框的顶点段多编这份软件
    * 变体。这台电脑上的假设备启用 geometryShader，因此这里核对两份字节相同；键仍
    * 按填充模式分开（见上面的断言）。像素段本来就不看填充模式。 */
   vs_solid = d3d12_pipeline_gfx_get_vertex_shader(pso_solid_mem);
   vs_wire = d3d12_pipeline_gfx_get_vertex_shader(pso_wire_mem);
   ps_solid = d3d12_pipeline_gfx_get_fragment_shader(pso_solid_mem);
   ps_wire = d3d12_pipeline_gfx_get_fragment_shader(pso_wire_mem);
   CHECK(vs_solid != NULL && vs_wire != NULL && ps_solid != NULL &&
         ps_wire != NULL && pipe_shader_bytes_equal(vs_solid, vs_wire) &&
         pipe_shader_bytes_equal(ps_solid, ps_wire),
         "the fill mode leaves the shader bytes of this device unchanged (the "
         "vertex software variant is compiled in both fill modes)");

   /* 同一组线框状态再建一次：两段都命中。 */
   h_pso_wire2 = pipe_create_gfx_pso(h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps,
                                     h_blend, h_ds, h_raster_wire, 1,
                                     pso_wire2_mem);
   CHECK(pipe_gfx_compiles == compiles_after_solid + 1,
         "the second wireframe pipeline state enters no graphics compiler");
   CHECK(cache_log_times("shader cache hit: stage vertex key ") == 1 &&
         cache_log_times("shader cache hit: stage pixel key ") == 1,
         "the second wireframe pipeline state hits both stages");

   d3d12_pipeline_destroy(pipe_device_handle(), h_pso_wire2);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso_wire);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso_solid);
   d3d12_shader_destroy(pipe_device_handle(), h_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster_wire);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster_solid);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 9e：只做合法性检查、不改变编出二进制的几项不进键。alpha 转覆盖、拓扑类型
 * （不涉及点拓扑）与渲染目标个数各改一处再建一次：两段的键都不变，第二次两段都
 * 命中，编译入口不再进。 */
static void
case_pipeline_gfx_binary_neutral(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char vs_mem[4096];
   static unsigned char ps_mem[4096];
   static unsigned char pso1_mem[16384];
   static unsigned char pso2_mem[16384];
   static unsigned char blend_mem[1024];
   static unsigned char blend_a2c_mem[1024];
   static unsigned char ds_mem[1024];
   static unsigned char raster_mem[1024];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_vs, h_ps;
   D3D12DDI_HBLENDSTATE h_blend, h_blend_a2c;
   D3D12DDI_HDEPTHSTENCILSTATE h_ds;
   D3D12DDI_HRASTERIZERSTATE h_raster;
   D3D12DDI_HPIPELINESTATE h_pso1, h_pso2;
   struct d3d12_cache_key vertex1, pixel1, vertex2, pixel2;
   unsigned compiles_after_first;

   printf("  -- case: parameters that do not change the binary leave the keys "
          "unchanged\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build(true),
         "pipeline device built on the real backend with the cache enabled");
   h_rs = pipe_create_root_signature(rsig_mem, NULL, 0);
   memset(vs_out, 0, sizeof(vs_out));
   vs_out[0].SystemValue = (D3D10_SB_NAME)1; /* SV_Position */
   vs_out[0].Register = 0;
   vs_out[0].Mask = 0xf;
   vs_out[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   vs_out[0].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   h_vs = pipe_create_shader(D3D12_DXIL_SHADER_VERTEX,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                             vs_mem, h_rs, vs_out, 1);
   h_ps = pipe_create_shader(D3D12_DXIL_SHADER_PIXEL,
                             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                             ps_mem, h_rs, NULL, 0);
   h_blend = pipe_create_blend_state(blend_mem, sizeof(blend_mem));
   h_blend_a2c = pipe_create_blend_state_a2c(blend_a2c_mem,
                                             sizeof(blend_a2c_mem), 1);
   h_ds = pipe_create_depth_stencil_state(ds_mem, sizeof(ds_mem));
   h_raster = pipe_create_rasterizer_state(raster_mem, sizeof(raster_mem));

   h_pso1 = pipe_create_gfx_pso_opts(h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps,
                                     h_blend, h_ds, h_raster, 1,
                                     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
                                     1, pso1_mem);
   CHECK(pipe_gfx_compiles == 1, "the first pipeline state compiles once");
   compiles_after_first = pipe_gfx_compiles;
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso1_mem, D3D12_GFX_SHADER_VERTEX,
                                          &vertex1) &&
         d3d12_pipeline_gfx_get_cache_key(pso1_mem, D3D12_GFX_SHADER_PIXEL,
                                          &pixel1),
         "the first pipeline state carries both stage keys");

   h_pso2 = pipe_create_gfx_pso_opts(h_rs, h_vs, (D3D12DDI_HSHADER){ 0 }, h_ps,
                                     h_blend_a2c, h_ds, h_raster, 1,
                                     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE, 2,
                                     pso2_mem);
   CHECK(pipe_gfx_compiles == compiles_after_first,
         "alpha to coverage, the topology type and the render target count do "
         "not change the binary, so the second pipeline state hits both stages");
   CHECK(d3d12_pipeline_gfx_get_cache_key(pso2_mem, D3D12_GFX_SHADER_VERTEX,
                                          &vertex2) &&
         d3d12_pipeline_gfx_get_cache_key(pso2_mem, D3D12_GFX_SHADER_PIXEL,
                                          &pixel2),
         "the second pipeline state carries both stage keys");
   CHECK(d3d12_cache_key_equal(&vertex1, &vertex2) &&
         d3d12_cache_key_equal(&pixel1, &pixel2),
         "the two pipeline states keep the same vertex and pixel keys");
   CHECK(cache_log_contains("shader cache hit: stage vertex key ") &&
         cache_log_contains("shader cache hit: stage pixel key "),
         "the second pipeline state hits both stages");

   d3d12_pipeline_destroy(pipe_device_handle(), h_pso2);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso1);
   d3d12_shader_destroy(pipe_device_handle(), h_vs);
   d3d12_shader_destroy(pipe_device_handle(), h_ps);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend_a2c);
   d3d12_blend_state_destroy(pipe_device_handle(), h_blend);
   d3d12_depth_stencil_state_destroy(pipe_device_handle(), h_ds);
   d3d12_rasterizer_state_destroy(pipe_device_handle(), h_raster);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 10：不启用缓存时建两次，两次都编译、缓存回调一次也不调。 */
static void
case_pipeline_cache_disabled(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso1_mem[8192];
   static unsigned char pso2_mem[8192];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso1, h_pso2;
   struct d3d12_pipeline_info info1, info2;

   printf("  -- case: the cache disabled builds both pipeline states\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build(false),
         "pipeline device built on the real backend with the cache disabled");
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
   h_rs = pipe_create_root_signature(rsig_mem, params, 2);
   h_shader = pipe_create_shader(
      D3D12_DXIL_SHADER_COMPUTE,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS], shader_mem, h_rs,
      NULL, 0);

   h_pso1 = pipe_create_compute_pso(h_rs, h_shader, pso1_mem);
   CHECK(pipe_compute_compiles == 1,
         "the first pipeline state compiles with the cache disabled");
   h_pso2 = pipe_create_compute_pso(h_rs, h_shader, pso2_mem);
   CHECK(pipe_compute_compiles == 2,
         "the second pipeline state compiles again with the cache disabled");
   CHECK(d3d12_fake_rt_cache_call_count(&rt) == 0,
         "no cache callback is called when the cache is disabled");
   CHECK(!cache_log_contains("shader cache hit") &&
         !cache_log_contains("shader cache miss"),
         "no hit or miss line is written when the cache is disabled");
   CHECK(d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso1_mem,
                                 &info1) &&
         d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso2_mem,
                                 &info2) &&
         info1.workgroup[0] == info2.workgroup[0] &&
         info1.shared_size == info2.shared_size &&
         info1.binary_size == info2.binary_size,
         "both pipeline states are built as before the cache was added");

   d3d12_pipeline_destroy(pipe_device_handle(), h_pso2);
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso1);
   d3d12_shader_destroy(pipe_device_handle(), h_shader);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   pipe_device_teardown();
   cache_log_discard();
}

/* 组 10 的记录型 sink：数三个回调各被调了几次，记 assembly 收到空的次数与文本的
 * 总字节数。 */
struct bridge_comment_record {
   unsigned stages;
   unsigned stats;
   unsigned assemblies;
   unsigned assembly_null;
   size_t assembly_bytes;
};

static void
bridge_comment_stage(void *context, const char *name, uint64_t hash)
{
   (void)name;
   (void)hash;
   ((struct bridge_comment_record *)context)->stages++;
}

static void
bridge_comment_stat(void *context, const char *name, const char *value)
{
   (void)name;
   (void)value;
   ((struct bridge_comment_record *)context)->stats++;
}

static void
bridge_comment_assembly(void *context, const char *text)
{
   struct bridge_comment_record *rec = context;

   rec->assemblies++;
   if (text == NULL)
      rec->assembly_null++;
   else
      rec->assembly_bytes += strlen(text);
}

/* 经后端表编一份 cs_root_constants（根常量 4 个加根 UAV u0，二进制非空），再经
 * pipeline_describe 取回这一段的统计与反汇编，交回记录。快照由调用方先置好。 */
static bool
bridge_compile_describe(const struct d3d12_root_signature *rs,
                        struct bridge_comment_record *rec)
{
   const struct d3d12_dxil_corpus_entry *e =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS];
   struct d3d12_root_signature_layout layout;
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   struct d3d12_device_shader_info info;
   struct d3d12_shader_comment_stage stage;
   struct d3d12_shader_comment_pipeline pipeline;
   struct d3d12_shader_comment_sink sink;
   void *shader = NULL;
   const char *reason;
   HRESULT hr;

   memset(rec, 0, sizeof(*rec));
   memset(&out, 0, sizeof(out));
   memset(&info, 0, sizeof(info));
   memset(&layout, 0, sizeof(layout));
   d3d12_root_signature_get_layout(rs, &layout);
   reason = d3d12_dxil_program_read(e->code, e->size, D3D12_DXIL_SHADER_COMPUTE,
                                    pipe_zero_hash, &prog);
   if (reason == NULL)
      reason = d3d12_shader_dxil_translate(&prog, rs, &out);
   CHECK(reason == NULL && out.spirv != NULL,
         "cs_root_constants translated to SPIR-V for the bridge case");
   if (reason != NULL || out.spirv == NULL) {
      d3d12_shader_dxil_output_free(&out);
      return false;
   }
   hr = pipe_backend.shader->shader_compile(&pipe_dev, out.spirv, out.spirv_size,
                                    "main", layout.push_constant_dwords * 4u,
                                    &shader, &info);
   d3d12_shader_dxil_output_free(&out);
   CHECK(hr == S_OK && shader != NULL && info.binary_size > 0,
         "the bridge compiles cs_root_constants to a non-empty Mali binary");
   if (hr != S_OK || shader == NULL)
      return false;

   stage.name = "compute";
   stage.hash = 0x0123456789abcdefull;
   stage.shader = shader;
   pipeline.stage_count = 1;
   pipeline.stages = &stage;
   sink.context = rec;
   sink.stage = bridge_comment_stage;
   sink.stat = bridge_comment_stat;
   sink.assembly = bridge_comment_assembly;
   hr = pipe_backend.shader->pipeline_describe(&pipe_dev, &pipeline, &sink);
   CHECK(hr == S_OK && rec->stages == 1 && rec->assemblies == 1 &&
            rec->stats > 0,
         "the bridge describes the stage: one stage line, statistics and one "
         "assembly callback");
   pipe_backend.shader->shader_destroy(&pipe_dev, shader);
   return hr == S_OK;
}

/* 组 10：反汇编开关经桥传参，以及桥对段数的核对。 */
static void
case_bridge_capture_ir(void)
{
   static unsigned char rsig_mem[8192];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_HROOTSIGNATURE h_rs;
   const struct d3d12_root_signature *rs;
   struct bridge_comment_record rec;
   struct d3d12_shader_comment_stage stages[D3D12_SHADER_COMMENT_STAGES + 1u];
   struct d3d12_shader_comment_pipeline pipeline;
   struct d3d12_shader_comment_sink sink;
   unsigned i;
   HRESULT hr;

   printf("  -- case: the bridge hands the disassembly snapshot to PanVK as "
          "capture_ir\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   pipe_compute_compiles = 0;
   pipe_gfx_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build(false),
         "pipeline device built on the real backend for the capture_ir case");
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
   h_rs = pipe_create_root_signature(rsig_mem, params, 2);
   rs = (const struct d3d12_root_signature *)h_rs.pDrvPrivate;

   /* 快照为真：桥给 PanVK 的 capture_ir 为真，取回时带反汇编。 */
   d3d12_shader_comment_set_asm_capture(true);
   if (bridge_compile_describe(rs, &rec)) {
      CHECK(rec.assembly_null == 0 && rec.assembly_bytes > 0,
            "with the snapshot set the described stage carries disassembly "
            "text");
   }
   printf("  info capture_ir on: %u statistics, %u assembly bytes\n", rec.stats,
          (unsigned)rec.assembly_bytes);

   /* 快照置回假：再编一次，取回时 assembly 收到空。 */
   d3d12_shader_comment_set_asm_capture(false);
   if (bridge_compile_describe(rs, &rec)) {
      CHECK(rec.assembly_null == 1 && rec.assembly_bytes == 0,
            "with the snapshot cleared the described stage has no "
            "disassembly");
   }
   CHECK(pipe_compute_compiles == 2,
         "both compiles went through the backend table");

   /* 段数超过 D3D12_SHADER_COMMENT_STAGES：桥在换算之前拒绝，不调 PanVK、不调
    * sink。段表里的着色器对象只占位，桥不会读到它们。 */
   memset(&rec, 0, sizeof(rec));
   for (i = 0; i < D3D12_SHADER_COMMENT_STAGES + 1u; i++) {
      stages[i].name = "compute";
      stages[i].hash = i;
      stages[i].shader = cache_shader;
   }
   pipeline.stage_count = D3D12_SHADER_COMMENT_STAGES + 1u;
   pipeline.stages = stages;
   sink.context = &rec;
   sink.stage = bridge_comment_stage;
   sink.stat = bridge_comment_stat;
   sink.assembly = bridge_comment_assembly;
   hr = d3d12_device_backend_panvk.shader->pipeline_describe(&pipe_dev, &pipeline,
                                                     &sink);
   CHECK(hr == E_FAIL && rec.stages == 0 && rec.stats == 0 &&
            rec.assemblies == 0,
         "a stage table longer than D3D12_SHADER_COMMENT_STAGES is rejected "
         "with E_FAIL before PanVK is called");
   CHECK(cache_log_times("stage table holds at most 5") == 1,
         "the bridge writes one reason line for the over-long stage table");

   d3d12_shader_comment_set_asm_capture(false);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
   pipe_device_teardown();
   cache_log_discard();
}


/* ---- 后台排队存入着色器缓存用例（覆盖回退开关、5 种回调行为、禁用模式与
 *      64 管线并发重复 20 遍）----------------------------------------------- */

struct bgp_store_baseline {
   bool valid;
   D3D12DDI_SHADERCACHE_HASH hash;
   SIZE_T key_len;
   unsigned char key[D3D12_CACHE_KEY_BYTES];
   SIZE_T val_len;
   unsigned char val[D3D12_FAKE_RT_CACHE_VALUE_BYTES];
};

static struct bgp_store_baseline bgp_baseline;

static void
bgp_env_save_and_set(const char *name, const char *val, char *saved,
                     size_t saved_sz, int *had_saved)
{
   DWORD n = GetEnvironmentVariableA(name, saved, (DWORD)saved_sz);

   *had_saved = (n > 0 && n < (DWORD)saved_sz) ? 1 : 0;
   SetEnvironmentVariableA(name, val);
}

static void
bgp_env_restore(const char *name, const char *saved, int had_saved)
{
   SetEnvironmentVariableA(name, had_saved ? saved : NULL);
}

/* 挂上后台排队回调并初始化后台处理状态，用于验证管线建拆路径上的排队存入。 */
static bool
pipe_device_build_bgp(bool cache_enabled)
{
   memset(&pipe_dev, 0, sizeof(pipe_dev));
   pipe_dev.hRTDevice.handle = &rt;
   pipe_dev.um_callbacks = rt.um_cbs;
   pipe_dev.um_callbacks.pfnSetErrorCb = pipe_set_error_cb;
   pipe_backend = d3d12_device_backend_panvk;
   pipe_shader = *pipe_backend.shader;
   pipe_shader.shader_compile = pipe_counted_shader_compile;
   pipe_shader.gfx_shader_compile = pipe_counted_gfx_shader_compile;
   pipe_backend.shader = &pipe_shader;
   pipe_dev.backend = &pipe_backend;
   pipe_dev.logical_device = cache_ldev;
   pipe_dev.shader_cache_enabled = cache_enabled;
   if (cache_enabled)
      d3d12_fake_rt_get_shader_cache_callbacks(&rt,
                                              &pipe_dev.shader_cache_callbacks);
   d3d12_bgp_init(&pipe_dev);
   return pipe_backend.binding_layouts_create(&pipe_dev) == S_OK;
}

static void
pipe_device_teardown_bgp(void)
{
   struct d3d12_device_live_counts live;

   d3d12_device_live_objects(&pipe_dev, &live);
   CHECK(live.pipeline_states == 0 && live.shaders == 0 &&
         live.blend_states == 0 && live.depth_stencil_states == 0 &&
         live.rasterizer_states == 0,
         "no pipeline state, shader or graphics state object is left on the "
         "bgp pipeline device");
   d3d12_bgp_finish(&pipe_dev);
   d3d12_shader_cache_finish(&pipe_dev);
   pipe_backend.binding_layouts_destroy(&pipe_dev);
}

static int
pipe_store_call_count(const struct d3d12_fake_rt *r)
{
   int total = d3d12_fake_rt_cache_call_count(r);
   int count = 0;
   int i;

   for (i = 0; i < total; i++) {
      const struct d3d12_fake_rt_cache_call *c = d3d12_fake_rt_cache_call(r, i);

      if (c != NULL && c->name != NULL &&
          strcmp(c->name, "pfnShaderCacheStoreValueCb") == 0) {
         count++;
      }
   }
   return count;
}

static const struct d3d12_fake_rt_cache_call *
pipe_last_store_call(const struct d3d12_fake_rt *r)
{
   int total = d3d12_fake_rt_cache_call_count(r);
   int i;

   for (i = total - 1; i >= 0; i--) {
      const struct d3d12_fake_rt_cache_call *c = d3d12_fake_rt_cache_call(r, i);

      if (c != NULL && c->name != NULL &&
          strcmp(c->name, "pfnShaderCacheStoreValueCb") == 0) {
         return c;
      }
   }
   return NULL;
}

static void
pipe_build_base_compute_pso(unsigned char *rsig_mem, unsigned char *shader_mem,
                            unsigned char *pso_mem,
                            D3D12DDI_HROOTSIGNATURE *out_rs,
                            D3D12DDI_HSHADER *out_shader,
                            D3D12DDI_HPIPELINESTATE *out_pso)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[2];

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
   *out_rs = pipe_create_root_signature(rsig_mem, params, 2);
   *out_shader = pipe_create_shader(
      D3D12_DXIL_SHADER_COMPUTE,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS], shader_mem,
      *out_rs, NULL, 0);
   *out_pso = pipe_create_compute_pso(*out_rs, *out_shader, pso_mem);
}

static void
pipe_destroy_base_compute_pso(D3D12DDI_HROOTSIGNATURE h_rs,
                              D3D12DDI_HSHADER h_shader,
                              D3D12DDI_HPIPELINESTATE h_pso)
{
   d3d12_pipeline_destroy(pipe_device_handle(), h_pso);
   d3d12_shader_destroy(pipe_device_handle(), h_shader);
   d3d12_root_signature_destroy(pipe_device_handle(), h_rs);
}

static void
pipe_check_matches_baseline(const struct d3d12_fake_rt *r, const char *label)
{
   const struct d3d12_fake_rt_cache_call *call;
   const struct d3d12_fake_rt_cache_entry *entry;
   char msg[160];

   snprintf(msg, sizeof(msg), "%s: store callback called once", label);
   CHECK(pipe_store_call_count(r) == 1, msg);
   call = pipe_last_store_call(r);
   snprintf(msg, sizeof(msg),
            "%s: store callback hash, key_len and value_len match baseline",
            label);
   CHECK(bgp_baseline.valid && call != NULL &&
            memcmp(call->hash.Hash, bgp_baseline.hash.Hash,
                   sizeof(bgp_baseline.hash.Hash)) == 0 &&
            call->key_len == bgp_baseline.key_len &&
            call->value_len == bgp_baseline.val_len,
         msg);
   snprintf(msg, sizeof(msg), "%s: stored cache entry matches baseline bytes",
            label);
   entry = d3d12_fake_rt_cache_entry(r, 0);
   CHECK(d3d12_fake_rt_cache_entry_count(r) == 1 && entry != NULL &&
            entry->key_len == bgp_baseline.key_len &&
            memcmp(entry->key, bgp_baseline.key, bgp_baseline.key_len) == 0 &&
            entry->value_len == bgp_baseline.val_len &&
            memcmp(entry->value, bgp_baseline.val, bgp_baseline.val_len) == 0,
         msg);
}

/* 用例 1：RK_D3D12_BGP=0 回退到调用线程，记录字节逐项基准。 */
static void
case_bgp_store_switch_baseline(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso_mem[8192];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso;
   struct d3d12_shader_cache_counts counts;
   struct d3d12_cache_key pso_key;
   struct blob serialized;
   unsigned char expect_hdr[D3D12_CACHE_HEADER_BYTES];
   const struct d3d12_fake_rt_cache_call *call;
   const struct d3d12_fake_rt_cache_entry *entry;
   void *shader_ptr;
   char saved_bgp[32];
   int had_bgp = 0;

   printf("  -- case: RK_D3D12_BGP=0 inline store baseline\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_RUN_NOW);
   pipe_compute_compiles = 0;
   pipe_error_count = 0;

   bgp_env_save_and_set("RK_D3D12_BGP", "0", saved_bgp, sizeof(saved_bgp),
                        &had_bgp);
   CHECK(pipe_device_build_bgp(true),
         "RK_D3D12_BGP=0: pipeline device built with bgp callbacks");
   pipe_build_base_compute_pso(rsig_mem, shader_mem, pso_mem, &h_rs, &h_shader,
                               &h_pso);

   CHECK(pipe_store_call_count(&rt) == 1,
         "RK_D3D12_BGP=0: store callback called once");
   CHECK(d3d12_fake_rt_bgp_queue_count(&rt) == 0,
         "RK_D3D12_BGP=0: no background work queued");
   CHECK(p_atomic_read(&pipe_dev.bgp.inline_switch) == 1,
         "RK_D3D12_BGP=0: inline_switch counted once");
   CHECK(cache_log_contains("background processing disabled by RK_D3D12_BGP=0"),
         "RK_D3D12_BGP=0: switch reason logged");
   d3d12_shader_cache_counts(&pipe_dev, &counts);
   CHECK(counts.stores == 1 && counts.deferred_stores == 0 &&
            counts.store_failures == 0,
         "RK_D3D12_BGP=0: stores=1 and deferred_stores=0");

   /* 对照独立序列化结果，核实基准值逐字节相同。 */
   shader_ptr = d3d12_pipeline_get_shader((const struct d3d12_pipeline *)pso_mem);
   CHECK(d3d12_pipeline_get_cache_key((const struct d3d12_pipeline *)pso_mem,
                                      &pso_key),
         "RK_D3D12_BGP=0: pso has cache key");
   blob_init(&serialized);
   CHECK(shader_ptr != NULL &&
            panvk_d3d12_shader_serialize(cache_ldev,
                                         (struct panvk_shader *)shader_ptr,
                                         &serialized) == VK_SUCCESS &&
            serialized.size > 0,
         "RK_D3D12_BGP=0: shader serializes independently");
   CHECK(d3d12_cache_header_write(expect_hdr, sizeof(expect_hdr), &pso_key) ==
            D3D12_CACHE_HEADER_BYTES,
         "RK_D3D12_BGP=0: expected header built");

   call = pipe_last_store_call(&rt);
   entry = d3d12_fake_rt_cache_entry(&rt, 0);
   CHECK(call != NULL && entry != NULL &&
            entry->key_len == D3D12_CACHE_KEY_BYTES &&
            memcmp(entry->key, pso_key.bytes, D3D12_CACHE_KEY_BYTES) == 0 &&
            entry->value_len == D3D12_CACHE_HEADER_BYTES + serialized.size &&
            memcmp(entry->value, expect_hdr, D3D12_CACHE_HEADER_BYTES) == 0 &&
            memcmp(entry->value + D3D12_CACHE_HEADER_BYTES, serialized.data,
                   serialized.size) == 0 &&
            entry->value_len <= sizeof(bgp_baseline.val),
         "RK_D3D12_BGP=0: stored entry matches header + serialized shader "
         "byte-for-byte");

   if (call != NULL && entry != NULL &&
       entry->key_len <= sizeof(bgp_baseline.key) &&
       entry->value_len <= sizeof(bgp_baseline.val)) {
      bgp_baseline.hash = call->hash;
      bgp_baseline.key_len = entry->key_len;
      memcpy(bgp_baseline.key, entry->key, entry->key_len);
      bgp_baseline.val_len = entry->value_len;
      memcpy(bgp_baseline.val, entry->value, entry->value_len);
      bgp_baseline.valid = true;
   }
   blob_finish(&serialized);

   pipe_destroy_base_compute_pso(h_rs, h_shader, h_pso);
   pipe_device_teardown_bgp();
   bgp_env_restore("RK_D3D12_BGP", saved_bgp, had_bgp);
   CHECK(d3d12_bgp_live_items_for_test() == 0 &&
            d3d12_shader_cache_live_items_for_test() == 0,
         "RK_D3D12_BGP=0: zero live items or allocations");
   cache_log_discard();
}

/* 用例 2：RUN_NOW 档，参数逐字节与基准一致，stores=1 且 deferred_stores=1。 */
static void
case_bgp_store_run_now(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso_mem[8192];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso;
   struct d3d12_shader_cache_counts counts;

   printf("  -- case: RUN_NOW deferred store\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_RUN_NOW);
   pipe_compute_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build_bgp(true), "RUN_NOW: pipeline device built");
   pipe_build_base_compute_pso(rsig_mem, shader_mem, pso_mem, &h_rs, &h_shader,
                               &h_pso);

   pipe_check_matches_baseline(&rt, "RUN_NOW");
   CHECK(d3d12_fake_rt_bgp_queue_count(&rt) == 1,
         "RUN_NOW: one background work item queued");
   d3d12_shader_cache_counts(&pipe_dev, &counts);
   CHECK(counts.stores == 1 && counts.deferred_stores == 1 &&
            counts.store_failures == 0,
         "RUN_NOW: stores=1 and deferred_stores=1");
   CHECK(d3d12_bgp_live_items_for_test() == 0 &&
            d3d12_shader_cache_live_items_for_test() == 0,
         "RUN_NOW: zero live items or allocations");

   pipe_destroy_base_compute_pso(h_rs, h_shader, h_pso);
   pipe_device_teardown_bgp();
   CHECK(cache_log_contains("deferred stores=1"),
         "RUN_NOW: destroy summary contains deferred stores=1");
   cache_log_discard();
}

/* 用例 3：DEFER 档，执行前未命中，执行全部之后逐字节一致且查命中。 */
static void
case_bgp_store_defer_run(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso_mem[8192];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso;
   struct d3d12_shader_cache_counts counts;
   struct d3d12_cache_key pso_key;
   void *shader_out = NULL;

   printf("  -- case: DEFER store then run_all\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_DEFER);
   pipe_compute_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build_bgp(true), "DEFER run: pipeline device built");
   pipe_build_base_compute_pso(rsig_mem, shader_mem, pso_mem, &h_rs, &h_shader,
                               &h_pso);
   CHECK(d3d12_pipeline_get_cache_key((const struct d3d12_pipeline *)pso_mem,
                                      &pso_key),
         "DEFER run: pso has cache key");

   CHECK(pipe_store_call_count(&rt) == 0 &&
            d3d12_fake_rt_cache_entry_count(&rt) == 0,
         "DEFER run: zero store callbacks before run_all");
   CHECK(d3d12_fake_rt_bgp_pending_count(&rt) == 1,
         "DEFER run: one pending work item");
   d3d12_shader_cache_counts(&pipe_dev, &counts);
   CHECK(counts.stores == 0 && counts.deferred_stores == 1,
         "DEFER run: stores=0 and deferred_stores=1 before execution");
   CHECK(!d3d12_shader_cache_lookup(&pipe_dev, cache_pso, &pso_key,
                                    &shader_out) &&
            shader_out == NULL,
         "DEFER run: lookup before execution misses");

   d3d12_fake_rt_bgp_run_all(&rt);
   pipe_check_matches_baseline(&rt, "DEFER run");
   d3d12_shader_cache_counts(&pipe_dev, &counts);
   CHECK(counts.stores == 1 && counts.deferred_stores == 1 &&
            counts.store_failures == 0,
         "DEFER run: stores=1 and deferred_stores=1 after run_all");
   CHECK(d3d12_bgp_live_items_for_test() == 0 &&
            d3d12_shader_cache_live_items_for_test() == 0,
         "DEFER run: zero live items or allocations after run_all");

   CHECK(d3d12_shader_cache_lookup(&pipe_dev, cache_pso, &pso_key,
                                   &shader_out) &&
            shader_out != NULL,
         "DEFER run: lookup after run_all hits");
   if (shader_out != NULL) {
      panvk_d3d12_internal_shader_destroy(cache_ldev,
                                          (struct panvk_shader *)shader_out);
      shader_out = NULL;
   }

   pipe_destroy_base_compute_pso(h_rs, h_shader, h_pso);
   pipe_device_teardown_bgp();
   cache_log_discard();
}

/* 用例 4：DEFER 后再取消全部，存值回调 0 次，stores=0，未归还块数 0。 */
static void
case_bgp_store_defer_cancel(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso_mem[8192];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso;
   struct d3d12_shader_cache_counts counts;

   printf("  -- case: DEFER store then cancel_all\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_DEFER);
   pipe_compute_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build_bgp(true), "DEFER cancel: pipeline device built");
   pipe_build_base_compute_pso(rsig_mem, shader_mem, pso_mem, &h_rs, &h_shader,
                               &h_pso);
   CHECK(d3d12_fake_rt_bgp_pending_count(&rt) == 1,
         "DEFER cancel: one pending work item");

   d3d12_fake_rt_bgp_cancel_all(&rt);
   CHECK(pipe_store_call_count(&rt) == 0 &&
            d3d12_fake_rt_cache_entry_count(&rt) == 0,
         "DEFER cancel: zero store callbacks");
   d3d12_shader_cache_counts(&pipe_dev, &counts);
   CHECK(counts.stores == 0 && counts.deferred_stores == 1 &&
            counts.store_failures == 0,
         "DEFER cancel: stores=0 and deferred_stores=1");
   CHECK(p_atomic_read(&pipe_dev.bgp.cancelled) == 1,
         "DEFER cancel: bgp cancelled=1");
   CHECK(d3d12_bgp_live_items_for_test() == 0 &&
            d3d12_shader_cache_live_items_for_test() == 0,
         "DEFER cancel: zero live items or allocations");

   pipe_destroy_base_compute_pso(h_rs, h_shader, h_pso);
   pipe_device_teardown_bgp();
   CHECK(cache_log_contains("stores=0") &&
            cache_log_contains("deferred stores=1"),
         "DEFER cancel: destroy summary reports stores=0 and deferred stores=1");
   cache_log_discard();
}

/* 用例 5：CANCEL_NOW 档，同步取消后在调用线程补做，参数逐字节一致。 */
static void
case_bgp_store_cancel_now(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso_mem[8192];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso;
   struct d3d12_shader_cache_counts counts;

   printf("  -- case: CANCEL_NOW inline fallback\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_CANCEL_NOW);
   pipe_compute_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build_bgp(true), "CANCEL_NOW: pipeline device built");
   pipe_build_base_compute_pso(rsig_mem, shader_mem, pso_mem, &h_rs, &h_shader,
                               &h_pso);

   pipe_check_matches_baseline(&rt, "CANCEL_NOW");
   d3d12_shader_cache_counts(&pipe_dev, &counts);
   CHECK(counts.stores == 1 && counts.deferred_stores == 0 &&
            counts.store_failures == 0,
         "CANCEL_NOW: stores=1 and deferred_stores=0");
   CHECK(p_atomic_read(&pipe_dev.bgp.cancelled) == 1 &&
            p_atomic_read(&pipe_dev.bgp.inline_cancelled_while_queuing) == 1,
         "CANCEL_NOW: cancelled=1 and cancelled_while_queuing=1");
   CHECK(d3d12_bgp_live_items_for_test() == 0 &&
            d3d12_shader_cache_live_items_for_test() == 0,
         "CANCEL_NOW: zero live items or allocations");

   pipe_destroy_base_compute_pso(h_rs, h_shader, h_pso);
   pipe_device_teardown_bgp();
   cache_log_discard();
}

/* 用例 6：FAIL 档，排队回调失败后退回调用线程，queue failed 计 1。 */
static void
case_bgp_store_fail(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso_mem[8192];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso;
   struct d3d12_shader_cache_counts counts;

   printf("  -- case: FAIL inline fallback\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_FAIL);
   d3d12_fake_rt_set_bgp_fail_hr(&rt, E_OUTOFMEMORY);
   pipe_compute_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build_bgp(true), "FAIL: pipeline device built");
   pipe_build_base_compute_pso(rsig_mem, shader_mem, pso_mem, &h_rs, &h_shader,
                               &h_pso);

   pipe_check_matches_baseline(&rt, "FAIL");
   d3d12_shader_cache_counts(&pipe_dev, &counts);
   CHECK(counts.stores == 1 && counts.deferred_stores == 0 &&
            counts.store_failures == 0,
         "FAIL: stores=1 and deferred_stores=0");
   CHECK(p_atomic_read(&pipe_dev.bgp.inline_queue_failed) == 1,
         "FAIL: bgp inline_queue_failed=1");
   CHECK(d3d12_bgp_live_items_for_test() == 0 &&
            d3d12_shader_cache_live_items_for_test() == 0,
         "FAIL: zero live items or allocations");

   pipe_destroy_base_compute_pso(h_rs, h_shader, h_pso);
   pipe_device_teardown_bgp();
   CHECK(cache_log_contains("queue failed 1"),
         "FAIL: destroy summary contains queue failed 1");
   cache_log_discard();
}

/* 用例 7：DISABLE_BACKGROUND_WORK 模式，不调用排队回调，在调用线程存入。 */
static void
case_bgp_store_disabled_mode(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso_mem[8192];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso;
   struct d3d12_shader_cache_counts counts;
   BOOL further = TRUE;

   printf("  -- case: DISABLE_BACKGROUND_WORK inline store\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_RUN_NOW);
   pipe_compute_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build_bgp(true),
         "DISABLE_BACKGROUND_WORK: pipeline device built");
   d3d12_bgp_set_mode(
      pipe_device_handle(),
      D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_DISABLE_BACKGROUND_WORK,
      D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL, &further);
   CHECK(further == FALSE, "DISABLE_BACKGROUND_WORK: further is FALSE");
   d3d12_fake_rt_reset_records(&rt);

   pipe_build_base_compute_pso(rsig_mem, shader_mem, pso_mem, &h_rs, &h_shader,
                               &h_pso);

   CHECK(d3d12_fake_rt_bgp_queue_count(&rt) == 0,
         "DISABLE_BACKGROUND_WORK: zero queue callback calls");
   pipe_check_matches_baseline(&rt, "DISABLE_BACKGROUND_WORK");
   d3d12_shader_cache_counts(&pipe_dev, &counts);
   CHECK(counts.stores == 1 && counts.deferred_stores == 0 &&
            counts.store_failures == 0,
         "DISABLE_BACKGROUND_WORK: stores=1 and deferred_stores=0");
   CHECK(p_atomic_read(&pipe_dev.bgp.inline_disabled_mode) == 1,
         "DISABLE_BACKGROUND_WORK: bgp inline_disabled_mode=1");
   CHECK(d3d12_bgp_live_items_for_test() == 0 &&
            d3d12_shader_cache_live_items_for_test() == 0,
         "DISABLE_BACKGROUND_WORK: zero live items or allocations");

   pipe_destroy_base_compute_pso(h_rs, h_shader, h_pso);
   pipe_device_teardown_bgp();
   cache_log_discard();
}

/* 用例 8：RUN_NOW 下存值回调返回 DXGI_ERROR_ALREADY_EXISTS，计入 stores 且无原因行。 */
static void
case_bgp_store_already_exists(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso_mem[8192];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso;
   struct d3d12_shader_cache_counts counts;
   const struct d3d12_fake_rt_cache_call *call;

   printf("  -- case: RUN_NOW store DXGI_ERROR_ALREADY_EXISTS\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_RUN_NOW);
   d3d12_fake_rt_set_cache_store_hr(&rt, DXGI_ERROR_ALREADY_EXISTS);
   pipe_compute_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build_bgp(true),
         "ALREADY_EXISTS: pipeline device built");
   pipe_build_base_compute_pso(rsig_mem, shader_mem, pso_mem, &h_rs, &h_shader,
                               &h_pso);

   CHECK(pipe_store_call_count(&rt) == 1,
         "ALREADY_EXISTS: store callback called once");
   call = pipe_last_store_call(&rt);
   CHECK(call != NULL && call->hr == DXGI_ERROR_ALREADY_EXISTS,
         "ALREADY_EXISTS: store callback returned DXGI_ERROR_ALREADY_EXISTS");
   d3d12_shader_cache_counts(&pipe_dev, &counts);
   CHECK(counts.stores == 1 && counts.deferred_stores == 1 &&
            counts.store_failures == 0,
         "ALREADY_EXISTS: counted as store without failure");
   CHECK(!cache_log_contains("the runtime store-value callback failed"),
         "ALREADY_EXISTS: writes no failure reason line");
   CHECK(d3d12_bgp_live_items_for_test() == 0 &&
            d3d12_shader_cache_live_items_for_test() == 0,
         "ALREADY_EXISTS: zero live items or allocations");

   d3d12_fake_rt_set_cache_store_hr(&rt, S_OK);
   pipe_destroy_base_compute_pso(h_rs, h_shader, h_pso);
   pipe_device_teardown_bgp();
   cache_log_discard();
}

/* 用例 9：RUN_NOW 下存值回调返回 E_FAIL，计入 store_failures，原因行含
 * hr=0x80004005 与 "on the background thread"；另核与 "inline" 失败行互不屏蔽。 */
static void
case_bgp_store_e_fail(void)
{
   static unsigned char rsig_mem[8192];
   static unsigned char shader_mem[4096];
   static unsigned char pso_mem[8192];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDI_HPIPELINESTATE h_pso;
   struct d3d12_shader_cache_counts counts;

   printf("  -- case: RUN_NOW store E_FAIL\n");
   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_RUN_NOW);
   d3d12_fake_rt_set_cache_store_hr(&rt, E_FAIL);
   pipe_compute_compiles = 0;
   pipe_error_count = 0;

   CHECK(pipe_device_build_bgp(true), "E_FAIL: pipeline device built");
   pipe_build_base_compute_pso(rsig_mem, shader_mem, pso_mem, &h_rs, &h_shader,
                               &h_pso);

   CHECK(pipe_store_call_count(&rt) == 1, "E_FAIL: store callback called once");
   d3d12_shader_cache_counts(&pipe_dev, &counts);
   CHECK(counts.store_failures == 1 && counts.stores == 0 &&
            counts.deferred_stores == 1,
         "E_FAIL: counted as store failure");
   CHECK(cache_log_contains("the runtime store-value callback failed") &&
            cache_log_contains("hr=0x80004005") &&
            cache_log_contains("on the background thread"),
         "E_FAIL: reason line has hr=0x80004005 and on the background thread");
   CHECK(d3d12_bgp_live_items_for_test() == 0 &&
            d3d12_shader_cache_live_items_for_test() == 0,
         "E_FAIL: zero live items or allocations");

   /* 不清空 log_once 登记表再触发一次调用线程上的 E_FAIL，核对两类原因键不会
    * 互相屏蔽。 */
   CHECK(!d3d12_shader_cache_store(&cache_dev, cache_pso, &cache_key_base,
                                   cache_shader),
         "E_FAIL inline: inline store reports failure");
   CHECK(cache_log_contains("inline") &&
            cache_log_times("the runtime store-value callback failed") == 2,
         "E_FAIL inline: inline reason line is not suppressed by background "
         "key");

   d3d12_fake_rt_set_cache_store_hr(&rt, S_OK);
   pipe_destroy_base_compute_pso(h_rs, h_shader, h_pso);
   pipe_device_teardown_bgp();
   cache_log_discard();
}

/* 用例 10：THREAD 档，连续建 64 个不同根签名的计算管线，等工作线程清空并重复 20 遍。 */
static void
case_bgp_store_thread_64_x20(void)
{
   enum { N_VARIANTS = 64, N_REPEATS = 20 };
   static unsigned char rsig_mems[N_VARIANTS][8192];
   static unsigned char shader_mems[N_VARIANTS][4096];
   static unsigned char pso_mems[N_VARIANTS][8192];
   D3D12DDI_HROOTSIGNATURE h_rs[N_VARIANTS];
   D3D12DDI_HSHADER h_shaders[N_VARIANTS];
   D3D12DDI_HPIPELINESTATE h_psos[N_VARIANTS];
   D3D12DDI_ROOT_PARAMETER_0013 params[3];
   int iter;
   int i;
   int all_repeats_ok = 1;

   printf("  -- case: THREAD 64 distinct compute pipelines x 20 repeats\n");
   for (iter = 0; iter < N_REPEATS; iter++) {
      struct d3d12_shader_cache_counts counts;
      int store_calls;
      int entry_count;
      bool keys_distinct = true;
      bool iter_ok;
      int a, b;

      cache_log_begin();
      d3d12_fake_rt_cache_clear(&rt);
      d3d12_fake_rt_reset_records(&rt);
      d3d12_fake_rt_set_bgp_mode(&rt, D3D12_FAKE_RT_BGP_THREAD);
      pipe_compute_compiles = 0;
      pipe_error_count = 0;

      if (!pipe_device_build_bgp(true)) {
         all_repeats_ok = 0;
         break;
      }

      for (i = 0; i < N_VARIANTS; i++) {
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
         params[2].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
         params[2].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
         params[2].Constants.ShaderRegister = 0;
         params[2].Constants.RegisterSpace = 1u + (UINT)i;
         params[2].Constants.Num32BitValues = 1;
         h_rs[i] = pipe_create_root_signature(rsig_mems[i], params, 3);
         h_shaders[i] = pipe_create_shader(
            D3D12_DXIL_SHADER_COMPUTE,
            &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS],
            shader_mems[i], h_rs[i], NULL, 0);
         h_psos[i] = pipe_create_compute_pso(h_rs[i], h_shaders[i], pso_mems[i]);
      }

      d3d12_fake_rt_bgp_drain(&rt);

      store_calls = pipe_store_call_count(&rt);
      entry_count = d3d12_fake_rt_cache_entry_count(&rt);
      for (a = 0; a < N_VARIANTS && keys_distinct; a++) {
         const struct d3d12_fake_rt_cache_entry *ea =
            d3d12_fake_rt_cache_entry(&rt, (unsigned)a);

         if (ea == NULL || ea->key_len != D3D12_CACHE_KEY_BYTES) {
            keys_distinct = false;
            break;
         }
         for (b = a + 1; b < N_VARIANTS; b++) {
            const struct d3d12_fake_rt_cache_entry *eb =
               d3d12_fake_rt_cache_entry(&rt, (unsigned)b);

            if (eb == NULL || eb->key_len != D3D12_CACHE_KEY_BYTES ||
                memcmp(ea->key, eb->key, D3D12_CACHE_KEY_BYTES) == 0) {
               keys_distinct = false;
               break;
            }
         }
      }

      d3d12_shader_cache_counts(&pipe_dev, &counts);
      iter_ok = (store_calls == N_VARIANTS) && (entry_count == N_VARIANTS) &&
                keys_distinct && (counts.stores == N_VARIANTS) &&
                (counts.deferred_stores == N_VARIANTS) &&
                (counts.store_failures == 0) &&
                (d3d12_bgp_live_items_for_test() == 0) &&
                (d3d12_shader_cache_live_items_for_test() == 0);
      if (!iter_ok) {
         printf("  FAIL iter=%d store_calls=%d entry_count=%d distinct=%d "
                "stores=%llu deferred=%llu failures=%llu bgp_live=%d "
                "sc_live=%d\n",
                iter, store_calls, entry_count, (int)keys_distinct,
                (unsigned long long)counts.stores,
                (unsigned long long)counts.deferred_stores,
                (unsigned long long)counts.store_failures,
                (int)d3d12_bgp_live_items_for_test(),
                (int)d3d12_shader_cache_live_items_for_test());
         all_repeats_ok = 0;
      }

      for (i = N_VARIANTS - 1; i >= 0; i--)
         pipe_destroy_base_compute_pso(h_rs[i], h_shaders[i], h_psos[i]);
      cache_log[0] = '\0';
      cache_log_len = 0;
      pipe_device_teardown_bgp();
      if (!cache_log_contains("stores=64") ||
          !cache_log_contains("deferred stores=64")) {
         printf("  FAIL iter=%d summary missing stores=64/deferred stores=64 "
                "(log_len=%zu): %s\n",
                iter, cache_log_len, cache_log);
         all_repeats_ok = 0;
      }
      cache_log_discard();
   }

   CHECK(all_repeats_ok,
         "THREAD: 64 distinct compute pipelines drained with 64 unique keys, "
         "stores=64, zero live blocks across all 20 repeats");

   d3d12_fake_rt_cleanup(&rt);
   d3d12_fake_rt_init(&rt);
}

/* 组 7：设备销毁路径的缓存汇总（模块文档 docs/d3d12/cache/shader-cache/）：按
 * 运行时的做法建一台设备（d3d12_device_create，即 pfnCreateDevice 的实现），把
 * 运行时在建出设备之后本会做的两件事手工做一遍（启用 SHADERCACHING、交来表类型
 * 10 的回调表），查一次（未命中，缓存里没有值），再走销毁（d3d12_device_destroy，
 * 即 pfnDestroyDevice 的实现）：日志在未释放计数行之后写一行缓存汇总，只写一次。
 * 设备上的后端是假后端（PC 上没有真适配器），缓存回调用假运行时；查一次未命中
 * 就算有缓存活动，够判"销毁时写汇总"。放在所有用例之后：销毁会拆掉这台设备，
 * 前面用到的 PanVK 对象都已在 teardown 里收完。 */
static void
case_destroy_summary(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter;
   D3D12DDI_HDEVICE hDevice;
   struct d3d12_device *dev;
   const char *summary;
   const char *destroyed;
   void *shader_out = NULL;

   cache_log_begin();
   d3d12_fake_rt_cache_clear(&rt);
   memset(&destroy_dev_mem, 0, sizeof(destroy_dev_mem));
   memset(&hAdapter, 0, sizeof(hAdapter));
   hAdapter.pDrvPrivate = (void *)0x55667788;
   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;         /* 运行时设备句柄借放 rt */
   args.Interface = 0x000C0050;         /* 开发板实测 */
   args.Version = 0x006E0000;           /* 开发板实测 */
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &destroy_dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   CHECK(d3d12_device_create(hAdapter, &args) == S_OK,
         "the device is created on the fake backend");

   dev = &destroy_dev_mem;
   dev->shader_cache_enabled = true;
   d3d12_fake_rt_get_shader_cache_callbacks(&rt, &dev->shader_cache_callbacks);
   CHECK(!d3d12_shader_cache_lookup(dev, cache_pso,
                                    &cache_key_base, &shader_out) &&
            shader_out == NULL,
         "the lookup on the new device misses and counts as cache activity");

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &destroy_dev_mem;
   d3d12_device_destroy(hDevice);
   CHECK(cache_log_times("shader cache summary: device") == 1,
         "the device destroy path writes one cache summary line");
   CHECK(cache_log_contains("lookups=1 hits=0 misses=1 stores=0"),
         "the summary carries the counters of that device");
   summary = strstr(cache_log, "shader cache summary: device");
   destroyed = strstr(cache_log, "destroyed, live=");
   CHECK(summary != NULL && destroyed != NULL && summary < destroyed,
         "the cache summary is written before the destroyed line");
   cache_log_discard();
}

int
main(void)
{
   struct panvk_instance *instance = NULL;
   struct panvk_physical_device *phys = NULL;
   struct panvk_device *ldev = NULL;
   struct panvk_d3d12_binding_layouts layouts;
   struct pan_kmod_dev *preset;
   const struct d3d12_root_signature *rs;
   uint64_t rsig_hash;
   bool rsig_created = false;
   bool cases_ran = false;
   VkResult result;

   memset(&layouts, 0, sizeof(layouts));
   d3d12_log_set_sink(log_discard, NULL);
   d3d12_fake_backend_install();
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_fake_kmod_init(&fk);
   fk.props = true;
   d3d12_fake_rt_init(&rt);

   printf("D12-CACH-SHC: shader cache lookup and store on the runtime callbacks\n");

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

   result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   CHECK(result == VK_SUCCESS && ldev != NULL, "internal logical device built");
   if (ldev == NULL)
      goto out;
   cache_ldev = ldev;

   result = panvk_d3d12_internal_binding_layouts_create(ldev, &layouts);
   CHECK(result == VK_SUCCESS, "four binding layouts created");
   if (result != VK_SUCCESS)
      goto out;

   cache_shader = cache_compile_shader(ldev, &layouts);
   if (cache_shader == NULL)
      goto out;

   /* 基准键的材料：真根签名的布局哈希、开发板实测的哈希、cs_empty 的字节数、编译器
    * 标识。计算着色器没有图形变体键。 */
   rs = rsig_create();
   CHECK(rs != NULL, "the typical 1.2 root signature is created");
   if (rs == NULL)
      goto out;
   rsig_created = true;
   cache_rsig_from_signature(&cache_rsig, cache_rsig_params, cache_rsig_ranges,
                             cache_rsig_samplers, rs);
   CHECK(cache_rsig.num_parameters == 4u && cache_rsig.num_ranges == 2u &&
         cache_rsig.num_static_samplers == 1u,
         "the root signature layout carries four parameters, two ranges and "
         "one static sampler");
   rsig_hash = d3d12_cache_rsig_hash(&cache_rsig);
   CHECK(rsig_hash != 0u, "the root signature layout hash is not 0");

   memset(&cache_key_input, 0, sizeof(cache_key_input));
   memcpy(cache_key_input.shader_code_hash, board_hash, sizeof(board_hash));
   cache_key_input.bytecode_size =
      d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY].size;
   CHECK(cache_key_input.bytecode_size == 888u,
         "the cs_empty bytecode is 888 bytes");
   cache_key_input.root_signature_hash = rsig_hash;
   cache_key_input.gfx_key = NULL;
   d3d12_cache_compiler_id_init(&cache_key_input.compiler);
   d3d12_cache_key_make(&cache_key_base, &cache_key_input);
   CHECK(cache_key_base.bytes[D3D12_CACHE_KEY_OFF_STAGE] ==
            D3D12_CACHE_STAGE_NONE,
         "a compute key carries no graphics stage");

   cache_device_bind(ldev);
   CHECK(cache_dev.shader_cache_enabled &&
         cache_dev.shader_cache_callbacks.pfnShaderCacheGetValueCb != NULL &&
         cache_dev.shader_cache_callbacks.pfnShaderCacheStoreValueCb != NULL,
         "the fake runtime callbacks are bound to the device");

   cases_ran = true;
   case_miss_store_hit();
   case_key_parts();
   case_failures();
   case_not_found_and_already_exists();
   case_disabled();
   case_invalid_arguments();
   case_summary();
   case_pipeline_compute();
   case_pipeline_compute_0118();
   case_pipeline_compute_0118_bad();
   case_pipeline_compute_0118_incomplete();
   case_pipeline_gfx();
   case_pipeline_gfx_depth_bounds();
   case_pipeline_gfx_pairing(false);
   case_pipeline_gfx_pairing(true);
   case_pipeline_gfx_summary_unavailable(false);
   case_pipeline_gfx_summary_unavailable(true);
   case_pipeline_gfx_one_stage_hit(false);
   case_pipeline_gfx_one_stage_hit(true);
   case_pipeline_compute_summary_unavailable(false);
   case_pipeline_compute_summary_unavailable(true);
   case_pipeline_gfx_sample_count();
   case_pipeline_gfx_geometry();
   case_pipeline_gfx_wireframe();
   case_pipeline_gfx_binary_neutral();
   case_pipeline_cache_disabled();
   case_bridge_capture_ir();

   d3d12_shader_cache_finish(&pipe_dev);
   case_bgp_store_switch_baseline();
   case_bgp_store_run_now();
   case_bgp_store_defer_run();
   case_bgp_store_defer_cancel();
   case_bgp_store_cancel_now();
   case_bgp_store_fail();
   case_bgp_store_disabled_mode();
   case_bgp_store_already_exists();
   case_bgp_store_e_fail();
   case_bgp_store_thread_64_x20();

out:
   if (cache_shader != NULL) {
      panvk_d3d12_internal_shader_destroy(ldev, cache_shader);
      cache_shader = NULL;
   }
   if (instance != NULL && ldev != NULL)
      panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
   if (ldev != NULL)
      panvk_d3d12_internal_logical_device_destroy(ldev);
   if (phys != NULL)
      panvk_d3d12_internal_physical_device_destroy(phys);
   if (instance != NULL)
      panvk_d3d12_internal_instance_destroy(instance);
   if (rsig_created)
      rsig_destroy();
   d3d12_fake_rt_test_device_release();

   /* 组 7 放在最后：它建一台设备再销毁，销毁路径会把那台设备拆掉；本用例自己的
    * PanVK 对象与根签名、假运行时的设备都已经收完，这里不再使用它们。 */
   if (cases_ran)
      case_destroy_summary();

   d3d12_fake_rt_cleanup(&rt);

   printf("d3d12_shader_cache_test: %s (%d checks failed)\n",
          failures ? "FAIL" : "PASS", failures);
   return failures ? 1 : 0;
}
