/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 * 文档：D12-CACH-PLUG
 */

/* 编译器插件与用户态驱动的端到端单测（meson test，只 x64 host）：插件把编出的
 * 值与键交进假编译运行时的会话，用户态驱动（假 kmod 设备、启用 0118 版着色器
 * 缓存）再用同样的输入建同样的管线状态，按同一个键取用插件存下的值。
 *
 * 覆盖：
 *   1. 全套语料：d3d12_shader_compile_test 的每个计算管线状态（每个计算语料配它
 *      的根签名）与 d3d12_gfx_shader_compile_test 的每组图形管线状态（顶点、
 *      顶点加常量颜色、点变体、静态采样器、两段写内存、几何三段、细分四段、实心
 *      与线框两种填充模式）。插件按 OBJECT_CODE | METADATA 收到一次编译请求，
 *      每个阶段存两份值，键各不相同；SetObjectValueKeys 调一次，键数等于阶段数、
 *      按阶段号升序（像素 0 在前、顶点 1 在后）。几何三段与细分四段两组例外：
 *      插件什么也不存，SetObjectValueKeys 仍调一次、键数为 0，第一组写一行带五项
 *      取值的原因。
 *   2. 用户态驱动命中：同样的输入建同一条管线状态时编译次数 0，缓存命中数按阶段
 *      增加；命中后各阶段序列化的字节与关掉缓存直接编出的那份逐字节相同（读回
 *      写法与两个编译单测的序列化往返相同）。驱动取用的键与插件交给会话的键
 *      逐字节相同。带几何段与带细分段的两组图形管线状态按驱动的设计不查、不存
 *      运行时缓存（d3d12_pipeline_gfx.c 的四行原因），这两组核对的是"驱动一次
 *      缓存也不查、仍然把各段一起编"，会话里没有驱动这两条管线状态任何一段键
 *      的值，序列化字节与关掉缓存直接编出的那份逐字节相同。
 *   3. 同一管线状态编两次：第二次查到已有值，不再存值；SetObjectValueKeys 仍调
 *      一次。
 *   4. ValueTypeFlags 五种：OBJECT_CODE 只存目标代码、METADATA 只存元数据；
 *      NONE 与 DEBUG_PDB、PERFORMANCE_DATA 不存值（NONE 在收尾行写出存储位
 *      0x0，另两种写一行忽略位的原因）；五种都仍调一次 SetObjectValueKeys。
 *   5. 编译失败的输入：结构化 SRV 的语料配空根签名（d3d12_pipeline_test 用过的
 *      一例非法管线状态），插件回 E_INVALIDARG、写原因、不存值、不交键。
 *   6. 状态对象五项：计算大小回 0、编译回 E_NOTIMPL、销毁空操作，前四个各写
 *      一行原因。
 *   7. 没有设缓存回调表时建编译器对象失败，原因行写明"缓存回调表未设"。
 *   8. 编译器版本不同：把会话里每份元数据值的最后 8 字节改成另一个版本，用户态
 *      驱动全部未命中、仍然编译，未用回调每个阶段一次。
 *   9. 带输入布局的图形管线状态：两份元素与对应的顶点输入签名，插件的
 *      pElementLayout 一路送到编译设备建出元素布局对象；驱动侧的管线状态报告
 *      两个属性，插件的键与驱动建出的键相同、目标代码与关缓存直接建出的那份
 *      逐字节相同。
 *  10. 配对记录：每组图形管线状态的顶点段元数据带与用户态驱动相同的配对记录
 *      （有像素段时种类 2、掩码等于后端从片元段取出的 noperspective 掩码，没有
 *      时种类 1、掩码 0），像素段种类 0；纹理坐标顶点段配 noperspective 像素段
 *      时掩码非 0、配缺省插值像素段时为 0；驱动命中时不写"没有配对记录"的原因
 *      行。同一会话里插件先存（纹理坐标顶点段，缺省插值）、再编（同一顶点段，
 *      noperspective），驱动建后一条时两段都命中、判 NOPERSPECTIVE、两段重编、
 *      配对不符计一次。
 *  11. 带几何段的管线状态之后建同一顶点段的"顶点加像素"管线状态：插件对前者
 *      不存值、交 0 个键；两条管线状态的顶点段键相同；驱动建后者时两段都未命中、
 *      编一次。
 *  12. 深度范围测试而没有像素着色器（DepthBoundsTestEnable=1、D32_FLOAT、不给像素
 *      着色器）：后端补只有序言的片元段，插件返回 S_OK、不存值、交 0 个键；驱动
 *      建同一条管线状态时不查缓存、仍然编一次。
 *
 * 输入取语料本身：cs_empty 的 ShaderCodeHash 用开发板实测的 16 字节
 * （29a4312707fb6d52260225ae95006af0），其余语料没有实测哈希，按两个编译单测的
 * 做法传全 0。语料的 IO 签名为空（语料的顶点着色器不声明输入），与
 * d3d12_compile_device_test 的建管线用例相同；带输入布局的那一例另给顶点着色器
 * 填两个输入签名条目。开关原文固定成空，两台机器上的
 * 能力回答一致。
 *
 * 日志走输出钩子，不写真实日志文件。末行
 * d3d12_plugin_e2e_test: PASS (0 checks failed)，退出码 0 表示通过。
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_asd.h"
#include "d3d12_cache_rules.h"
#include "d3d12_caps.h"
#include "d3d12_compile_device.h"
#include "d3d12_device.h"
#include "d3d12_shader_backend.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_dxil_program.h"
#include "d3d12_gfx_shader_key.h"
#include "d3d12_log.h"
#include "d3d12_panvk_backend.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_shader_caps.h"
#include "d3d12_shader_cache.h"
#include "d3d12_state_objects.h"

#include "plugin/d3d12_plugin.h"

#include "d3d12_fake_compiler_rt.h"
#include "d3d12_fake_kmod.h"

#include "panvk_d3d12.h"

#include "util/blob.h"

static int failures;

#define TEST_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define CHECK(cond, what)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   %s\n", what);                                          \
      } else {                                                                 \
         printf("  FAIL %s\n", what);                                          \
         failures++;                                                           \
      }                                                                        \
      fflush(stdout);                                                          \
   } while (0)

/* 状态里有 1 MiB 的假映射区，放静态区不放栈上。 */
static struct d3d12_fake_kmod fk;

/* 打开一次插件：本例的会话就是它的缓存表。 */
static struct d3d12_fake_compiler_rt rt;
static D3D12DDI_HCOMPILER h_compiler; /* 编译器对象的私有内存见 compiler_mem */
static _Alignas(16) unsigned char compiler_mem[256];

/* 用户态驱动一侧的编译次数与两个日志收集。 */
static unsigned umd_compiles;
static unsigned gfx_compiles;
static char umd_log[256 * 1024];
static size_t umd_log_len;
static char plugin_log[128 * 1024];
static size_t plugin_log_len;

/* 开发板实测的一份哈希（d3d12_shader_compile_test 的 board_hash），配
 * cs_empty；其余语料没有实测哈希，按两个编译单测的做法传全 0。 */
static const unsigned char board_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
   0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
};
static const unsigned char zero_hash[D3D12_DXIL_SHADER_HASH_BYTES] = { 0 };

static void
log_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (umd_log_len + n + 1 <= sizeof(umd_log)) {
      memcpy(umd_log + umd_log_len, line, n + 1);
      umd_log_len += n;
   }
}

static void
plugin_log_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (plugin_log_len + n + 1 <= sizeof(plugin_log)) {
      memcpy(plugin_log + plugin_log_len, line, n + 1);
      plugin_log_len += n;
   }
}

static void
log_begin(void)
{
   d3d12_log_reset_for_test();
   d3d12_log_set_sink(log_collect, NULL);
   umd_log[0] = '\0';
   umd_log_len = 0;
   d3d12_plugin_log_reset_for_test();
   d3d12_plugin_log_set_sink_for_test(plugin_log_collect, NULL);
   plugin_log[0] = '\0';
   plugin_log_len = 0;
}

static bool
umd_log_contains(const char *sub)
{
   return strstr(umd_log, sub) != NULL;
}

static bool
plugin_log_contains(const char *sub)
{
   return strstr(plugin_log, sub) != NULL;
}

/* ---- 用户态驱动一侧：假 kmod 设备上的设备与编译计数 ---------------------- */

struct e2e_device {
   struct d3d12_device dev;
   struct d3d12_device_backend backend;
   struct d3d12_shader_backend backend_shader;
   struct panvk_instance *instance;
   struct panvk_physical_device *physical_device;
   struct panvk_device *logical_device;
};

static struct e2e_device ref;

static HRESULT
counted_shader_compile(struct d3d12_device *dev, const void *spirv,
                       size_t spirv_size, const char *entry_point,
                       uint32_t push_constant_size, void **out_shader,
                       struct d3d12_device_shader_info *out_info)
{
   umd_compiles++;
   return d3d12_device_backend_panvk.shader->shader_compile(
      dev, spirv, spirv_size, entry_point, push_constant_size, out_shader,
      out_info);
}

static HRESULT
counted_gfx_shader_compile(
   struct d3d12_device *dev, const void *vertex_spirv, size_t vertex_spirv_size,
   const char *vertex_entry_point, const void *task_spirv,
   size_t task_spirv_size, const char *task_entry_point,
   const void *mesh_spirv, size_t mesh_spirv_size,
   const char *mesh_entry_point, const void *hull_spirv, size_t hull_spirv_size,
   const char *hull_entry_point, const void *domain_spirv,
   size_t domain_spirv_size, const char *domain_entry_point,
   const void *geometry_spirv, size_t geometry_spirv_size,
   const char *geometry_entry_point, const void *fragment_spirv,
   size_t fragment_spirv_size, const char *fragment_entry_point,
   uint32_t push_constant_size, uint32_t topology_type,
   uint32_t geometry_patch_vertices, const uint32_t *render_target_formats,
   uint32_t render_target_count, uint32_t sample_count,
   uint32_t forced_sample_count, bool alpha_to_coverage_enable, bool wireframe,
   const struct d3d12_so_plan *so,
   const struct d3d12_gfx_view_instancing *vi, bool depth_bounds,
   bool depth_write_enable, uint32_t depth_format,
   const struct panvk_d3d12_gfx_primitive_input *primitive_inputs,
   uint32_t primitive_input_count, void **out_vertex_shader,
   void **out_task_shader, void **out_mesh_shader, void **out_hull_shader,
   void **out_domain_shader, void **out_geometry_shader,
   void **out_fragment_shader, struct d3d12_device_gfx_shader_info *out_info)
{
   gfx_compiles++;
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

static unsigned error_calls;

static void
set_error_cb(D3D10DDI_HRTDEVICE hRTDevice, HRESULT hr)
{
   (void)hRTDevice;
   (void)hr;
   error_calls++;
}

static D3D12DDI_HDEVICE
device_handle(struct d3d12_device *dev)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = dev;
   return h;
}

/* 与建设备的建设备判定同一份：后端表取一次着色器能力，换成判定的输入判一次。 */
static void
resolve_shader_model(struct d3d12_device *dev)
{
   struct d3d12_shader_caps caps;
   struct d3d12_sm_inputs in;
   const char *unmet = NULL;

   memset(&caps, 0, sizeof(caps));
   if (dev->backend->shader_caps == NULL ||
       !dev->backend->shader_caps(dev, &caps)) {
      dev->shader_model = D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011;
      dev->shader_model_capped_by = NULL;
      return;
   }
   dev->shader_caps = caps;
   d3d12_shader_caps_sm_inputs(&caps, &in);
   dev->shader_model = d3d12_sm_rules_highest(&in, &unmet);
   dev->shader_model_capped_by = unmet;
}

static bool
e2e_device_build(struct e2e_device *d, struct d3d12_device *allocator_dev)
{
   struct pan_kmod_dev *preset;
   VkResult result;

   memset(d, 0, sizeof(*d));
   preset = d3d12_fake_kmod_build_dev(&fk, &fk.full_xport);
   if (preset == NULL)
      return false;

   result = panvk_d3d12_internal_instance_create(&d->instance);
   if (result != VK_SUCCESS || d->instance == NULL)
      return false;
   result = panvk_d3d12_internal_physical_device_create(d->instance, preset,
                                                        &d->physical_device);
   if (result != VK_SUCCESS || d->physical_device == NULL)
      return false;
   result = panvk_d3d12_internal_logical_device_create(d->physical_device,
                                                       &d->logical_device);
   if (result != VK_SUCCESS || d->logical_device == NULL)
      return false;

   /* 后端表与核心层的两项分配回调取编译设备那一份：静态采样器集合是一块内嵌
    * 堆，正常路径要 VidMm 的分配，这台设备没有运行时，与编译设备一样在主机内存
    * 里分配（假 GPU 地址），编译只读描述符的编码，不读它的内容。 */
   if (allocator_dev != NULL && allocator_dev->backend != NULL) {
      d->backend = *allocator_dev->backend;
      d->dev.um_callbacks = allocator_dev->um_callbacks;
   } else {
      d->backend = d3d12_device_backend_panvk;
   }
   d->backend_shader = *d->backend.shader;
   d->backend_shader.shader_compile = counted_shader_compile;
   d->backend_shader.gfx_shader_compile = counted_gfx_shader_compile;
   d->backend.shader = &d->backend_shader;
   d->dev.backend = &d->backend;
   d->dev.instance = d->instance;
   d->dev.physical_device = d->physical_device;
   d->dev.logical_device = d->logical_device;
   d->dev.um_callbacks.pfnSetErrorCb = set_error_cb;
   if (d->backend.binding_layouts_create(&d->dev) != S_OK)
      return false;
   d->dev.arch_funcs =
      d3d12_arch_get(d3d12_arch_from_gpu_id(preset->props.gpu_id));
   if (d->dev.arch_funcs == NULL)
      return false;
   resolve_shader_model(&d->dev);
   return true;
}

static void
e2e_device_destroy(struct e2e_device *d)
{
   if (d->dev.backend != NULL) {
      d->dev.backend->binding_layouts_destroy(&d->dev);
      d->dev.backend->logical_device_destroy(&d->dev);
      d->dev.backend->physical_device_destroy(&d->dev);
      d->dev.backend->instance_destroy(&d->dev);
      d->dev.backend = NULL;
   }
}

/* ---- 会话与用户态驱动之间的桥：0118 版的两个取值、存值与未用回调 ---------- */

static unsigned unused_calls;

static D3D12DDI_COMPILER_CACHE_VALUE_KEY
session_key(const void *pKey, SIZE_T key_len)
{
   D3D12DDI_COMPILER_CACHE_VALUE_KEY key;

   memset(&key, 0, sizeof(key));
   key.pKey = pKey;
   key.KeySize = (UINT)key_len;
   return key;
}

/* 0118 的取值回调：按目标代码与元数据两项问会话。第一次两份都传空指针只问长度，
 * 第二次带缓冲取回；两种调用都直接落到假编译运行时的查值回调上。 */
static HRESULT APIENTRY
bridge_get_value(D3D12DDI_HRTDEVICE hRTDevice, D3D12DDI_HANDLE_AND_TYPE hRTObject,
                 const void *pKey, SIZE_T KeyLen,
                 D3D12DDI_SHADER_CACHE_GET_VALUE_FLAGS Flags,
                 D3D12DDI_SHADER_CACHE_VALUE *pObjectCode,
                 D3D12DDI_SHADER_CACHE_VALUE *pCompilerMetadata,
                 PFND3D12DDI_SHADERCACHEALLOCATIONFUNC pCallbackFunc,
                 void *pContext)
{
   D3D12DDI_COMPILER_CACHE_TYPED_VALUE values[2];
   D3D12DDI_HRTCOMPILERCACHESESSION session;
   D3D12DDI_COMPILER_CACHE_VALUE_KEY key;
   HRESULT hr;

   (void)hRTDevice;
   (void)hRTObject;
   (void)Flags;
   (void)pCallbackFunc;
   (void)pContext;
   if (pObjectCode == NULL || pCompilerMetadata == NULL)
      return E_INVALIDARG;

   memset(&session, 0, sizeof(session));
   session.handle = &rt;
   key = session_key(pKey, KeyLen);
   memset(values, 0, sizeof(values));
   values[0].Type = D3D12DDI_COMPILER_CACHE_VALUE_TYPE_OBJECT_CODE;
   values[0].Value.pValue = pObjectCode->pValue;
   values[0].Value.ValueSize =
      pObjectCode->pValue != NULL ? pObjectCode->ValueSize : 0;
   values[1].Type = D3D12DDI_COMPILER_CACHE_VALUE_TYPE_METADATA;
   values[1].Value.pValue = pCompilerMetadata->pValue;
   values[1].Value.ValueSize =
      pCompilerMetadata->pValue != NULL ? pCompilerMetadata->ValueSize : 0;

   hr = rt.callbacks.pfnCompilerCacheFindValue(session, &key, values, 2, NULL,
                                               NULL);
   if (FAILED(hr))
      return hr;
   pObjectCode->ValueSize = values[0].Value.ValueSize;
   pCompilerMetadata->ValueSize = values[1].Value.ValueSize;
   return S_OK;
}

/* 0118 的存值回调：用户态驱动未命中时把新编出的两份值写回同一个会话。 */
static HRESULT APIENTRY
bridge_store_value(D3D12DDI_HRTDEVICE hRTDevice,
                   D3D12DDI_HANDLE_AND_TYPE hRTObject, const void *pKey,
                   SIZE_T KeyLen, const D3D12DDI_SHADER_CACHE_VALUE *pObjectCode,
                   const D3D12DDI_SHADER_CACHE_VALUE *pCompilerMetadata)
{
   D3D12DDI_COMPILER_CACHE_TYPED_CONST_VALUE values[2];
   D3D12DDI_HRTCOMPILERCACHESESSION session;
   D3D12DDI_COMPILER_CACHE_VALUE_KEY key;

   (void)hRTDevice;
   (void)hRTObject;
   if (pObjectCode == NULL || pCompilerMetadata == NULL)
      return E_INVALIDARG;

   memset(&session, 0, sizeof(session));
   session.handle = &rt;
   key = session_key(pKey, KeyLen);
   memset(values, 0, sizeof(values));
   values[0].Type = D3D12DDI_COMPILER_CACHE_VALUE_TYPE_OBJECT_CODE;
   values[0].Value.pValue = pObjectCode->pValue;
   values[0].Value.ValueSize = pObjectCode->ValueSize;
   values[1].Type = D3D12DDI_COMPILER_CACHE_VALUE_TYPE_METADATA;
   values[1].Value.pValue = pCompilerMetadata->pValue;
   values[1].Value.ValueSize = pCompilerMetadata->ValueSize;
   return rt.callbacks.pfnCompilerCacheStoreValue(session, &key, values, 2);
}

/* 0118 的未用回调：未命中时驱动按阶段交一次，这里只计数。 */
static HRESULT APIENTRY
bridge_unused_value(D3D12DDI_HRTDEVICE hRTDevice,
                    D3D12DDI_HANDLE_AND_TYPE hRTObject, const void *pKey,
                    SIZE_T KeySize,
                    D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAGS Flags)
{
   (void)hRTDevice;
   (void)hRTObject;
   (void)pKey;
   (void)KeySize;
   (void)Flags;
   unused_calls++;
   return S_OK;
}

/* 启用 0118 版着色器缓存：顶层标志、启用的版本与三项回调表按扩展特性表的启用与
 * 收表两个入口写进去的同一份取值填。 */
static void
e2e_device_enable_cache_0118(struct e2e_device *d)
{
   d->dev.shader_cache_enabled = true;
   d->dev.ext_feature_version[D3D12DDI_FEATURE_0021_SHADERCACHING] = 3;
   d->dev.shader_cache_callbacks_0118.pfnShaderCacheGetValueCb = bridge_get_value;
   d->dev.shader_cache_callbacks_0118.pfnShaderCacheStoreValueCb =
      bridge_store_value;
   d->dev.shader_cache_callbacks_0118.pfnShaderCacheUnusedValueCb =
      bridge_unused_value;
}

/* ---- 一份管线状态的输入：语料、根签名与图形状态 -------------------------- */

/* 根签名要覆盖的输入：与 d3d12_compile_device_test 的同一组（语料用到哪些资源，
 * 就配哪一张）。 */
enum rsig_kind {
   RSIG_NONE = 0,
   RSIG_ROOT_UAV,
   RSIG_ROOT_CBV_UAV,
   RSIG_ROOT_CONSTANTS_UAV,
   RSIG_TABLE_SRV_UAV_2,
   RSIG_TABLE_UAV,
   RSIG_TABLE_SRV_UAV_1_STATIC,
   RSIG_TABLE_UAV_SRV_SPACE1,
   RSIG_SM6,
   RSIG_ROOT_SRV_UAV,
   RSIG_GFX_SAMPLER,
   RSIG_HEAP,
};

/* 一份管线状态的输入。编译器的参数与用户态驱动的参数都从这里填：两侧拿到的是
 * 同一份值，只有结构的版本不同。 */
struct case_input {
   const char *name;
   int cs; /* 计算语料下标，-1 表示图形 */
   int vs, ps, gs, hs, ds;
   enum rsig_kind rsig;
   bool point_topology;
   unsigned topology_type;
   unsigned render_targets;
   bool wireframe;
   /* 带输入布局的图形管线状态：两份元素与对应的顶点输入签名。with_layout 为真
    * 时 case_fill 把它们填进交给编译器的参数与用户态驱动的参数。 */
   bool with_layout;
   /* 下面的缓冲由 case_fill 填好。 */
   D3D12DDI_COMPILER_SHADER_DESC desc[5]; /* 顶点、像素、几何、外壳、域 */
   D3D12DDI_COMPILER_GEOMETRY_SHADER geometry;
   D3D12DDI_BLEND_DESC blend;
   D3D12DDI_COMPILER_RASTERIZER_DESC rasterizer;
   D3D12DDI_COMPILER_DEPTH_STENCIL_DESC depth;
   D3D12DDI_ROOT_SIGNATURE_0100 root_desc;
   D3D12DDI_ROOT_PARAMETER_0013 params[3];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[3];
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 root_signature;
   D3D12DDI_COMPILER_ELEMENTLAYOUT_DESC elements;
   D3D12DDIARG_INPUT_ELEMENT_DESC vertex_elements[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_input[2];
   D3D12DDIARG_STAGE_IO_SIGNATURES vs_signature;
   D3D12DDIARG_COMPILER_COMPILE_PIPELINE_STATE args;
};

static const D3D12DDI_STATIC_SAMPLER_0100 static_samplers[2] = {
   {
      .Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR,
      .AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .MipLODBias = 0.0f,
      .MaxAnisotropy = 1,
      .ComparisonFunc = D3D12DDI_COMPARISON_FUNC_LESS_EQUAL,
      .BorderColor = D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK,
      .MinLOD = 0.0f,
      .MaxLOD = 3.402823466e+38f,
      .ShaderRegister = 0,
      .RegisterSpace = 0,
      .ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL,
      .Flags = D3D12DDI_SAMPLER_FLAG_NONE,
   },
   {
      .Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT,
      .AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .MipLODBias = 0.0f,
      .MaxAnisotropy = 1,
      .ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER,
      .BorderColor = D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK,
      .MinLOD = 0.0f,
      .MaxLOD = 3.402823466e+38f,
      .ShaderRegister = 1,
      .RegisterSpace = 0,
      .ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL,
      .Flags = D3D12DDI_SAMPLER_FLAG_NONE,
   },
};

static void
root_descriptor_param(D3D12DDI_ROOT_PARAMETER_0013 *param,
                      D3D12DDI_ROOT_PARAMETER_TYPE type, UINT reg, UINT space)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = type;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Descriptor.ShaderRegister = reg;
   param->Descriptor.RegisterSpace = space;
   param->Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
}

static void
root_constants_param(D3D12DDI_ROOT_PARAMETER_0013 *param, UINT reg, UINT space,
                     UINT dwords)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->Constants.ShaderRegister = reg;
   param->Constants.RegisterSpace = space;
   param->Constants.Num32BitValues = dwords;
}

static void
table_param(D3D12DDI_ROOT_PARAMETER_0013 *param,
            D3D12DDI_DESCRIPTOR_RANGE_0013 *ranges, UINT count)
{
   memset(param, 0, sizeof(*param));
   param->ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   param->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param->DescriptorTable.NumDescriptorRanges = count;
   param->DescriptorTable.pDescriptorRanges = ranges;
}

static void
range_init(D3D12DDI_DESCRIPTOR_RANGE_0013 *range,
           D3D12DDI_DESCRIPTOR_RANGE_TYPE type, UINT reg, UINT space, UINT count)
{
   memset(range, 0, sizeof(*range));
   range->RangeType = type;
   range->NumDescriptors = count;
   range->BaseShaderRegister = reg;
   range->RegisterSpace = space;
   range->Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;
   range->OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
}

/* 填一张根签名（参数表按 kind 填，静态采样器取上面两份里的前 count 份）。 */
static void
case_fill_root_signature(struct case_input *in)
{
   UINT param_count = 0;
   UINT sampler_count = 0;

   memset(in->params, 0, sizeof(in->params));
   memset(in->ranges, 0, sizeof(in->ranges));
   switch (in->rsig) {
   case RSIG_NONE:
   case RSIG_HEAP:
      break;
   case RSIG_ROOT_UAV:
      root_descriptor_param(&in->params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0,
                            0);
      param_count = 1;
      break;
   case RSIG_ROOT_CBV_UAV:
      root_descriptor_param(&in->params[0], D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 0,
                            0);
      root_descriptor_param(&in->params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0,
                            0);
      param_count = 2;
      break;
   case RSIG_ROOT_CONSTANTS_UAV:
      root_constants_param(&in->params[0], 0, 0, 4);
      root_descriptor_param(&in->params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0,
                            0);
      param_count = 2;
      break;
   case RSIG_TABLE_SRV_UAV_2:
      range_init(&in->ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 4);
      range_init(&in->ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
      table_param(&in->params[0], in->ranges, 2);
      param_count = 1;
      break;
   case RSIG_TABLE_UAV:
      range_init(&in->ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
      table_param(&in->params[0], in->ranges, 1);
      param_count = 1;
      break;
   case RSIG_TABLE_SRV_UAV_1_STATIC:
      range_init(&in->ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 1);
      range_init(&in->ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 1);
      table_param(&in->params[0], in->ranges, 2);
      param_count = 1;
      sampler_count = 1;
      break;
   case RSIG_TABLE_UAV_SRV_SPACE1:
      range_init(&in->ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
      range_init(&in->ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 1,
                 D3D12_RSIG_APPEND);
      table_param(&in->params[0], in->ranges, 2);
      param_count = 1;
      break;
   case RSIG_SM6:
      range_init(&in->ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 2);
      range_init(&in->ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 2);
      range_init(&in->ranges[2], D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV, 0, 0, 1);
      table_param(&in->params[0], in->ranges, 3);
      param_count = 1;
      sampler_count = 2;
      break;
   case RSIG_ROOT_SRV_UAV:
      root_descriptor_param(&in->params[0], D3D12DDI_ROOT_PARAMETER_TYPE_SRV, 0,
                            0);
      root_descriptor_param(&in->params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0,
                            0);
      param_count = 2;
      break;
   case RSIG_GFX_SAMPLER:
      range_init(&in->ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 1);
      table_param(&in->params[0], in->ranges, 1);
      param_count = 1;
      sampler_count = 1;
      break;
   }

   memset(&in->root_desc, 0, sizeof(in->root_desc));
   in->root_desc.NumParameters = param_count;
   in->root_desc.pRootParameters = param_count != 0 ? in->params : NULL;
   in->root_desc.NumStaticSamplers = sampler_count;
   in->root_desc.pStaticSamplers = sampler_count != 0 ? static_samplers : NULL;
   if (in->rsig == RSIG_HEAP)
      in->root_desc.Flags =
         D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
         D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;

   memset(&in->root_signature, 0, sizeof(in->root_signature));
   in->root_signature.Version = D3D12_RSIG_VERSION_1_2;
   in->root_signature.pRootSignature_1_2 = &in->root_desc;
   in->root_signature.NodeMask = 1;
}

/* 一个阶段的着色器描述：语料、开发板实测的哈希（只配 cs_empty）与空 IO 签名。 */
static void
case_fill_shader(D3D12DDI_COMPILER_SHADER_DESC *desc, int corpus)
{
   const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[corpus];

   memset(desc, 0, sizeof(*desc));
   desc->pShaderCode = (const UINT *)e->code;
   desc->IOSignatures.Standard = NULL;
   desc->Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   memcpy(desc->ShaderCodeHash.Hash,
          corpus == D3D12_DXIL_CORPUS_CS_EMPTY ? board_hash : zero_hash,
          D3D12_DXIL_SHADER_HASH_BYTES);
}

/* 一条用户语义的签名条目：SystemValue 0，按寄存器与掩码给，浮点分量（与
 * d3d12_pipeline_gfx_test 的签名条目同一组取值）。 */
static void
case_signature_entry(D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry, unsigned reg,
                     unsigned mask)
{
   memset(entry, 0, sizeof(*entry));
   entry->SystemValue = (D3D10_SB_NAME)0;
   entry->Register = reg;
   entry->Mask = (BYTE)mask;
   entry->RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   entry->MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
}

/* 两份元素的输入布局与对应的顶点输入签名：POSITION R32G32B32_FLOAT 在槽 0
 * 偏移 0、寄存器 0；TEXCOORD R32G32_FLOAT 在同一槽偏移 12、寄存器 1。签名的
 * 两个条目都在元素表里有对应元素，两份元素都被读取（与 d3d12_pipeline_gfx_test
 * 的两元素布局同形）。 */
static void
case_fill_layout(struct case_input *in)
{
   in->vertex_elements[0].InputSlot = 0;
   in->vertex_elements[0].AlignedByteOffset = 0;
   in->vertex_elements[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
   in->vertex_elements[0].InputSlotClass =
      D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   in->vertex_elements[0].InstanceDataStepRate = 0;
   in->vertex_elements[0].InputRegister = 0;
   in->vertex_elements[1].InputSlot = 0;
   in->vertex_elements[1].AlignedByteOffset = 12;
   in->vertex_elements[1].Format = DXGI_FORMAT_R32G32_FLOAT;
   in->vertex_elements[1].InputSlotClass =
      D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   in->vertex_elements[1].InstanceDataStepRate = 0;
   in->vertex_elements[1].InputRegister = 1;
   in->elements.pVertexElements = in->vertex_elements;
   in->elements.NumElements = 2;
   memset(in->vs_input, 0, sizeof(in->vs_input));
   case_signature_entry(&in->vs_input[0], 0, 0x7);
   case_signature_entry(&in->vs_input[1], 1, 0x3);
   memset(&in->vs_signature, 0, sizeof(in->vs_signature));
   in->vs_signature.pInputSignature = in->vs_input;
   in->vs_signature.NumInputSignatureEntries = 2;
}

/* 把一份输入填成编译器的参数与用户态驱动要的值。图形状态取 d3d12_shader_cache_test
 * 的典型取值：深度开、写全、比较函数 2，剔除背面、深度裁剪开，实心或线框。 */
static void
case_fill(struct case_input *in)
{
   memset(&in->desc, 0, sizeof(in->desc));
   memset(&in->geometry, 0, sizeof(in->geometry));
   memset(&in->blend, 0, sizeof(in->blend));
   memset(&in->rasterizer, 0, sizeof(in->rasterizer));
   memset(&in->depth, 0, sizeof(in->depth));
   memset(&in->elements, 0, sizeof(in->elements));
   memset(&in->args, 0, sizeof(in->args));
   case_fill_root_signature(in);

   if (in->cs >= 0) {
      case_fill_shader(&in->desc[0], in->cs);
   } else {
      case_fill_shader(&in->desc[0], in->vs);
      if (in->with_layout) {
         case_fill_layout(in);
         in->desc[0].IOSignatures.Standard = &in->vs_signature;
      }
      if (in->ps >= 0)
         case_fill_shader(&in->desc[1], in->ps);
      if (in->gs >= 0) {
         case_fill_shader(&in->geometry.Shader, in->gs);
         in->geometry.RasterizedStream = 0xffffffffu; /* D3D12_SO_NO_RASTERIZED_STREAM */
      }
      if (in->hs >= 0)
         case_fill_shader(&in->desc[3], in->hs);
      if (in->ds >= 0)
         case_fill_shader(&in->desc[4], in->ds);

      in->blend.AlphaToCoverageEnable = FALSE;
      in->blend.IndependentBlendEnable = FALSE;
      in->depth.DepthEnable = TRUE;
      in->depth.DepthWriteMask = D3D12DDI_DEPTH_WRITE_MASK_ALL;
      in->depth.DepthFunc = D3D12DDI_COMPARISON_FUNC_LESS;
      in->depth.FrontFaceStencilReadMask = 0xff;
      in->depth.FrontFaceStencilWriteMask = 0xff;
      in->depth.FrontFace.StencilFailOp = D3D12DDI_STENCIL_OP_KEEP;
      in->depth.FrontFace.StencilDepthFailOp = D3D12DDI_STENCIL_OP_KEEP;
      in->depth.FrontFace.StencilPassOp = D3D12DDI_STENCIL_OP_KEEP;
      in->depth.FrontFace.StencilFunc = D3D12DDI_COMPARISON_FUNC_ALWAYS;
      in->depth.BackFace = in->depth.FrontFace;
      in->depth.BackFaceStencilReadMask = 0xff;
      in->depth.BackFaceStencilWriteMask = 0xff;
      in->rasterizer.FillMode = in->wireframe ? D3D12DDI_FILL_MODE_WIREFRAME
                                              : D3D12DDI_FILL_MODE_SOLID;
      in->rasterizer.CullMode = D3D12DDI_CULL_MODE_BACK;
      in->rasterizer.DepthClipEnable = TRUE;
   }

   in->args.pComputeShader = in->cs >= 0 ? &in->desc[0] : NULL;
   in->args.pVertexShader = in->cs >= 0 ? NULL : &in->desc[0];
   in->args.pPixelShader =
      in->cs < 0 && in->ps >= 0 ? &in->desc[1] : NULL;
   in->args.pHullShader = in->cs < 0 && in->hs >= 0 ? &in->desc[3] : NULL;
   in->args.pDomainShader = in->cs < 0 && in->ds >= 0 ? &in->desc[4] : NULL;
   in->args.pGeometryShader =
      in->cs < 0 && in->gs >= 0 ? &in->geometry : NULL;
   in->args.pRootSignature = &in->root_signature;
   in->args.pBlendState = in->cs < 0 ? &in->blend : NULL;
   in->args.pRasterizerState = in->cs < 0 ? &in->rasterizer : NULL;
   in->args.pDepthStencilState = in->cs < 0 ? &in->depth : NULL;
   /* 语料本身不声明顶点输入；只有带布局的用例把元素表交给编译器与用户态驱动。 */
   in->args.pElementLayout = in->with_layout ? &in->elements : NULL;
   in->args.SampleMask = 0xffffffff;
   in->args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   in->args.PrimitiveTopologyType =
      (D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE)in->topology_type;
   in->args.NumRenderTargets = in->render_targets;
   if (in->render_targets != 0)
      in->args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   in->args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   in->args.SampleDesc.Count = 1;
   in->args.SampleDesc.Quality = 0;
}

/* ---- 全套语料 ------------------------------------------------------------ */

struct compute_case {
   const char *name;
   int corpus;
   enum rsig_kind rsig;
};

/* 与 d3d12_compile_device_test 的计算语料同一张表，另加形态、浮点与 6.9 的三份。 */
static const struct compute_case compute_cases[] = {
   { "cs_empty", D3D12_DXIL_CORPUS_CS_EMPTY, RSIG_NONE },
   /* DXIL 入口名是 cs：管线状态交给编译入口的是 SPIR-V 的 main。 */
   { "cs_entry_cs", D3D12_DXIL_CORPUS_CS_ENTRY_CS, RSIG_NONE },
   { "cs_root_uav_raw", D3D12_DXIL_CORPUS_CS_ROOT_UAV_RAW, RSIG_ROOT_UAV },
   { "cs_root_cbv", D3D12_DXIL_CORPUS_CS_ROOT_CBV, RSIG_ROOT_CBV_UAV },
   { "cs_root_constants", D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS,
     RSIG_ROOT_CONSTANTS_UAV },
   { "cs_table_structured", D3D12_DXIL_CORPUS_CS_TABLE_STRUCTURED,
     RSIG_TABLE_SRV_UAV_2 },
   { "cs_table_raw", D3D12_DXIL_CORPUS_CS_TABLE_RAW, RSIG_TABLE_UAV },
   { "cs_table_typed", D3D12_DXIL_CORPUS_CS_TABLE_TYPED, RSIG_TABLE_UAV },
   { "cs_counter", D3D12_DXIL_CORPUS_CS_COUNTER, RSIG_TABLE_UAV },
   { "cs_table_unbounded", D3D12_DXIL_CORPUS_CS_TABLE_UNBOUNDED,
     RSIG_TABLE_UAV_SRV_SPACE1 },
   { "cs_wave", D3D12_DXIL_CORPUS_CS_WAVE, RSIG_ROOT_UAV },
   { "cs_int64", D3D12_DXIL_CORPUS_CS_INT64, RSIG_ROOT_UAV },
   { "cs_static_sample", D3D12_DXIL_CORPUS_CS_STATIC_SAMPLE,
     RSIG_TABLE_SRV_UAV_1_STATIC },
   { "sm6_wave_match", D3D12_DXIL_CORPUS_SM6_WAVE_MATCH, RSIG_SM6 },
   { "sm6_wave_multiprefix", D3D12_DXIL_CORPUS_SM6_WAVE_MULTIPREFIX, RSIG_SM6 },
   { "sm6_fp16", D3D12_DXIL_CORPUS_SM6_FP16, RSIG_SM6 },
   { "sm6_dot4add", D3D12_DXIL_CORPUS_SM6_DOT4ADD, RSIG_SM6 },
   { "sm6_int64_atomic", D3D12_DXIL_CORPUS_SM6_INT64_ATOMIC, RSIG_SM6 },
   { "sm6_wavesize16", D3D12_DXIL_CORPUS_SM6_WAVESIZE16, RSIG_SM6 },
   { "sm66_deriv_1d", D3D12_DXIL_CORPUS_SM66_DERIV_1D, RSIG_SM6 },
   { "sm66_deriv_2d", D3D12_DXIL_CORPUS_SM66_DERIV_2D, RSIG_SM6 },
   { "sm66_pack", D3D12_DXIL_CORPUS_SM66_PACK, RSIG_SM6 },
   { "sm66_helper_cs", D3D12_DXIL_CORPUS_SM66_HELPER_CS, RSIG_SM6 },
   { "sm67_quad_vote", D3D12_DXIL_CORPUS_SM67_QUAD_VOTE, RSIG_SM6 },
   { "sm67_texops", D3D12_DXIL_CORPUS_SM67_TEXOPS, RSIG_SM6 },
   { "sm67_msaa_uav", D3D12_DXIL_CORPUS_SM67_MSAA_UAV, RSIG_SM6 },
   { "sm68_cmp", D3D12_DXIL_CORPUS_SM68_CMP, RSIG_SM6 },
   { "sm66_heap_srv_uav", D3D12_DXIL_CORPUS_SM66_HEAP_SRV_UAV, RSIG_HEAP },
   { "sm66_heap_cbv_typed", D3D12_DXIL_CORPUS_SM66_HEAP_CBV_TYPED, RSIG_HEAP },
   { "sm66_heap_sampler", D3D12_DXIL_CORPUS_SM66_HEAP_SAMPLER, RSIG_HEAP },
   { "sm66_heap_counter", D3D12_DXIL_CORPUS_SM66_HEAP_COUNTER, RSIG_HEAP },
   { "sm69_isspecial_f16", D3D12_DXIL_CORPUS_SM69_ISSPECIAL_F16,
     RSIG_ROOT_SRV_UAV },
   { "sm69_vec4_native", D3D12_DXIL_CORPUS_SM69_VEC4_NATIVE, RSIG_ROOT_SRV_UAV },
   { "sm69_long_vector8", D3D12_DXIL_CORPUS_SM69_LONG_VECTOR8,
     RSIG_ROOT_SRV_UAV },
};

/* 图形语料：前九组与 d3d12_gfx_shader_compile_test 的九组同形，几何、外壳与域取
 * 语料里的 DXIL（那九组用 SPIR-V，插件的参数只能带 DXIL）；后两组是同一个输出
 * 纹理坐标的顶点段分别配缺省插值与 noperspective 读的像素段，核对插件写的顶点段
 * 配对记录带上片元段的 noperspective 掩码。 */
struct gfx_case {
   const char *name;
   int vs, ps, gs, hs, ds;
   enum rsig_kind rsig;
   bool point;
   unsigned topology;
   unsigned render_targets;
   bool wireframe;
};

static const struct gfx_case gfx_cases[] = {
   { "vertex only (point topology)", D3D12_DXIL_CORPUS_GFX_VS_POSITION, -1, -1,
     -1, -1, RSIG_NONE, true, D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT, 0, false },
   { "vertex and constant-color fragment", D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_CONSTANT, -1, -1, -1, RSIG_NONE, false,
     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 1, false },
   { "point variant of the same pair", D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_CONSTANT, -1, -1, -1, RSIG_NONE, true,
     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT, 1, false },
   { "fragment with a static sampler", D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_SAMPLER, -1, -1, -1, RSIG_GFX_SAMPLER, false,
     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 1, false },
   { "two stages writing memory", D3D12_DXIL_CORPUS_GFX_VS_UAV,
     D3D12_DXIL_CORPUS_GFX_PS_UAV, -1, -1, -1, RSIG_TABLE_UAV, false,
     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 1, false },
   { "vertex, geometry and fragment", D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_CONSTANT, D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH, -1,
     -1, RSIG_NONE, false, D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 1, false },
   { "vertex, hull, domain and fragment", D3D12_DXIL_CORPUS_GFX_VS_PATCH,
     D3D12_DXIL_CORPUS_GFX_PS_CONSTANT, -1,
     D3D12_DXIL_CORPUS_GFX_HS_TRI_INTEGER_CW,
     D3D12_DXIL_CORPUS_GFX_DS_TRI_INTEGER_CW, RSIG_NONE, false,
     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH, 1, false },
   { "constant-color pair, solid fill", D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_CONSTANT, -1, -1, -1, RSIG_NONE, false,
     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 1, false },
   { "the same pair, wireframe fill", D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_CONSTANT, -1, -1, -1, RSIG_NONE, false,
     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 1, true },
   { "texture coordinate, default interpolation",
     D3D12_DXIL_CORPUS_GFX_VS_UV_VERTEXID, D3D12_DXIL_CORPUS_GFX_PS_UV_LINEAR, -1,
     -1, -1, RSIG_NONE, false, D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 1,
     false },
   { "texture coordinate, noperspective", D3D12_DXIL_CORPUS_GFX_VS_UV_VERTEXID,
     D3D12_DXIL_CORPUS_GFX_PS_UV_NOPERSPECTIVE, -1, -1, -1, RSIG_NONE, false,
     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 1, false },
};

/* ---- 用户态驱动一侧：按同一份输入建管线状态 ------------------------------ */

/* 前端对象就地建在这些静态缓冲里（与 d3d12_shader_cache_test 的写法相同）。 */
static _Alignas(8) unsigned char drv_rsig_mem[16384];
static _Alignas(8) unsigned char drv_shader_mem[5][16384];
static _Alignas(8) unsigned char drv_blend_mem[4096];
static _Alignas(8) unsigned char drv_depth_mem[4096];
static _Alignas(8) unsigned char drv_raster_mem[4096];
static _Alignas(8) unsigned char drv_layout_mem[4096];
static _Alignas(8) unsigned char drv_pso_mem[32768];

/* 编译器的三类状态描述与输入布局换到用户态驱动的版本：用户态驱动的结构只是多了
 * 一项库引用（WDK 的 0010、0095 与 0102 版），逐字段复制、库引用写 0。 */
static void
driver_blend_desc(D3D12DDI_BLEND_DESC_0010 *out, const D3D12DDI_BLEND_DESC *in)
{
   memset(out, 0, sizeof(*out));
   out->AlphaToCoverageEnable = in->AlphaToCoverageEnable;
   out->IndependentBlendEnable = in->IndependentBlendEnable;
   memcpy(out->RenderTarget, in->RenderTarget, sizeof(out->RenderTarget));
}

static void
driver_depth_desc(D3D12DDI_DEPTH_STENCIL_DESC_0095 *out,
                  const D3D12DDI_COMPILER_DEPTH_STENCIL_DESC *in)
{
   memset(out, 0, sizeof(*out));
   out->DepthEnable = in->DepthEnable;
   out->DepthWriteMask = in->DepthWriteMask;
   out->DepthFunc = in->DepthFunc;
   out->StencilEnable = in->StencilEnable;
   out->FrontEnable = in->FrontEnable;
   out->BackEnable = in->BackEnable;
   out->FrontFaceStencilReadMask = in->FrontFaceStencilReadMask;
   out->FrontFaceStencilWriteMask = in->FrontFaceStencilWriteMask;
   out->FrontFace = in->FrontFace;
   out->BackFace = in->BackFace;
   out->DepthBoundsTestEnable = in->DepthBoundsTestEnable;
   out->BackFaceStencilReadMask = in->BackFaceStencilReadMask;
   out->BackFaceStencilWriteMask = in->BackFaceStencilWriteMask;
}

static void
driver_raster_desc(D3D12DDI_RASTERIZER_DESC_0102 *out,
                   const D3D12DDI_COMPILER_RASTERIZER_DESC *in)
{
   memset(out, 0, sizeof(*out));
   out->FillMode = in->FillMode;
   out->CullMode = in->CullMode;
   out->FrontCounterClockwise = in->FrontCounterClockwise;
   out->DepthBias = in->DepthBias;
   out->DepthBiasClamp = in->DepthBiasClamp;
   out->SlopeScaledDepthBias = in->SlopeScaledDepthBias;
   out->DepthClipEnable = in->DepthClipEnable;
   out->ScissorEnable = in->ScissorEnable;
   out->LineRasterizationMode = in->LineRasterizationMode;
   out->ForcedSampleCount = in->ForcedSampleCount;
   out->ConservativeRasterizationMode = in->ConservativeRasterizationMode;
}

static D3D12DDI_HSHADER
driver_shader_handle(unsigned stage)
{
   D3D12DDI_HSHADER h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = drv_shader_mem[stage];
   return h;
}

/* 建一个阶段的着色器：参数与插件那条路径上的同一份（根签名句柄、代码、IO 签名、
 * Flags 与哈希）。 */
static bool
driver_make_shader(struct d3d12_device *dev, D3D12DDI_HROOTSIGNATURE h_rsig,
                   const D3D12DDI_COMPILER_SHADER_DESC *desc, unsigned stage,
                   unsigned kind, D3D12DDI_HSHADER *out)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   struct d3d12_shader_info info;
   D3D12DDI_HDEVICE hdev = device_handle(dev);
   D3D12DDI_HSHADER h = driver_shader_handle(stage);
   SIZE_T size;

   memset(&args, 0, sizeof(args));
   args.hRootSignature = h_rsig;
   args.pShaderCode = desc->pShaderCode;
   memcpy(&args.IOSignatures, &desc->IOSignatures, sizeof(args.IOSignatures));
   args.Flags = desc->Flags;
   args.ShaderCodeHash = desc->ShaderCodeHash;
   size = kind == D3D12_DXIL_SHADER_HULL || kind == D3D12_DXIL_SHADER_DOMAIN
             ? d3d12_shader_calc_private_tessellation_size(hdev, &args)
             : d3d12_shader_calc_private_size(hdev, &args);
   if (size == 0 || size > sizeof(drv_shader_mem[0]))
      return false;
   memset(drv_shader_mem[stage], 0, sizeof(drv_shader_mem[0]));
   switch (kind) {
   case D3D12_DXIL_SHADER_VERTEX:
      d3d12_shader_create_vertex(hdev, &args, h);
      break;
   case D3D12_DXIL_SHADER_PIXEL:
      d3d12_shader_create_pixel(hdev, &args, h);
      break;
   case D3D12_DXIL_SHADER_GEOMETRY:
      d3d12_shader_create_geometry(hdev, &args, h);
      break;
   case D3D12_DXIL_SHADER_HULL:
      d3d12_shader_create_hull(hdev, &args, h);
      break;
   case D3D12_DXIL_SHADER_DOMAIN:
      d3d12_shader_create_domain(hdev, &args, h);
      break;
   case D3D12_DXIL_SHADER_COMPUTE:
      d3d12_shader_create_compute(hdev, &args, h);
      break;
   default:
      return false;
   }
   if (!d3d12_shader_get_info((const struct d3d12_shader *)h.pDrvPrivate, &info))
      return false;
   *out = h;
   return info.kind == kind;
}

/* 建几何段的着色器（带流输出表时用带流输出的入口），与插件那条路径同一份参数。 */
static bool
driver_make_geometry_shader(struct d3d12_device *dev, D3D12DDI_HROOTSIGNATURE h_rsig,
                            const D3D12DDI_COMPILER_GEOMETRY_SHADER *gs)
{
   D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 args;
   struct d3d12_shader_info info;
   D3D12DDI_HDEVICE hdev = device_handle(dev);
   D3D12DDI_HSHADER h = driver_shader_handle(2);
   SIZE_T size;

   memset(&args, 0, sizeof(args));
   args.CreateShader.hRootSignature = h_rsig;
   args.CreateShader.pShaderCode = gs->Shader.pShaderCode;
   memcpy(&args.CreateShader.IOSignatures, &gs->Shader.IOSignatures,
          sizeof(args.CreateShader.IOSignatures));
   args.CreateShader.Flags = gs->Shader.Flags;
   args.CreateShader.ShaderCodeHash = gs->Shader.ShaderCodeHash;
   args.pOutputStreamDecl = gs->pOutputStreamDecl;
   args.NumEntries = gs->NumEntries;
   args.BufferStridesInBytes = gs->BufferStridesInBytes;
   args.NumStrides = gs->NumStrides;
   args.RasterizedStream = gs->RasterizedStream;
   size = d3d12_shader_calc_private_stream_output_size(hdev, &args);
   if (size == 0 || size > sizeof(drv_shader_mem[2]))
      return false;
   memset(drv_shader_mem[2], 0, sizeof(drv_shader_mem[2]));
   d3d12_shader_create_stream_output(hdev, &args, h);
   if (!d3d12_shader_get_info((const struct d3d12_shader *)h.pDrvPrivate, &info))
      return false;
   return info.kind == D3D12_DXIL_SHADER_GEOMETRY;
}

/* 一次建出的用户态对象，拆的时候按相反次序。 */
struct driver_objects {
   D3D12DDI_HROOTSIGNATURE rsig;
   D3D12DDI_HSHADER shader[5];
   int shader_built[5];
   D3D12DDI_HBLENDSTATE blend;
   D3D12DDI_HDEPTHSTENCILSTATE depth;
   D3D12DDI_HRASTERIZERSTATE raster;
   int state_built[3];
   D3D12DDI_HELEMENTLAYOUT layout;
   int layout_built;
   D3D12DDI_HPIPELINESTATE pso;
   int pso_built;
};

static void
driver_objects_destroy(struct d3d12_device *dev, struct driver_objects *o)
{
   D3D12DDI_HDEVICE hdev = device_handle(dev);
   unsigned i;

   if (o->pso_built)
      d3d12_pipeline_destroy(hdev, o->pso);
   if (o->layout_built)
      d3d12_element_layout_destroy(hdev, o->layout);
   if (o->state_built[2])
      d3d12_rasterizer_state_destroy(hdev, o->raster);
   if (o->state_built[1])
      d3d12_depth_stencil_state_destroy(hdev, o->depth);
   if (o->state_built[0])
      d3d12_blend_state_destroy(hdev, o->blend);
   for (i = 0; i < 5; i++) {
      if (o->shader_built[i])
         d3d12_shader_destroy(hdev, o->shader[i]);
   }
   if (o->rsig.pDrvPrivate != NULL)
      d3d12_root_signature_destroy(hdev, o->rsig);
   memset(o, 0, sizeof(*o));
}

/* 按同一份输入建一条管线状态。cache 开关由设备上的 shader_cache_enabled 决定，
 * 两边都走 pfnCreatePipelineState 的真实路径。 */
static bool
driver_build(struct d3d12_device *dev, const struct case_input *in, bool graphics,
             struct driver_objects *o)
{
   D3D12DDI_HDEVICE hdev = device_handle(dev);
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HRTPIPELINESTATE rt_pso;
   D3D12DDI_HSHADER h;
   SIZE_T size;

   memset(o, 0, sizeof(*o));
   size = d3d12_root_signature_calc_private_size(hdev, &in->root_signature);
   if (size == 0 || size > sizeof(drv_rsig_mem))
      return false;
   memset(drv_rsig_mem, 0, sizeof(drv_rsig_mem));
   memset(&o->rsig, 0, sizeof(o->rsig));
   o->rsig.pDrvPrivate = drv_rsig_mem;
   if (d3d12_root_signature_create(hdev, &in->root_signature, o->rsig) != S_OK)
      return false;

   if (graphics) {
      static const unsigned kinds[5] = {
         D3D12_DXIL_SHADER_VERTEX, D3D12_DXIL_SHADER_PIXEL,
         D3D12_DXIL_SHADER_GEOMETRY, D3D12_DXIL_SHADER_HULL,
         D3D12_DXIL_SHADER_DOMAIN,
      };
      unsigned stage;

      for (stage = 0; stage < 5; stage++) {
         const D3D12DDI_COMPILER_SHADER_DESC *desc =
            stage == 2 ? &in->geometry.Shader : &in->desc[stage];

         if (desc->pShaderCode == NULL)
            continue;
         if (stage == 2 && (in->geometry.pOutputStreamDecl != NULL ||
                            in->geometry.NumEntries != 0 ||
                            in->geometry.NumStrides != 0)) {
            if (!driver_make_geometry_shader(dev, o->rsig, &in->geometry))
               return false;
            h = driver_shader_handle(2);
         } else if (!driver_make_shader(dev, o->rsig, desc, stage, kinds[stage],
                                        &h)) {
            return false;
         }
         o->shader[stage] = h;
         o->shader_built[stage] = 1;
      }
   } else {
      if (!driver_make_shader(dev, o->rsig, &in->desc[0], 0,
                              D3D12_DXIL_SHADER_COMPUTE, &h))
         return false;
      o->shader[0] = h;
      o->shader_built[0] = 1;
   }

   memset(&args, 0, sizeof(args));
   args.hRootSignature = o->rsig;
   args.SampleMask = in->args.SampleMask;
   args.IBStripCutValue = in->args.IBStripCutValue;
   args.PrimitiveTopologyType = in->args.PrimitiveTopologyType;
   args.NumRenderTargets = in->args.NumRenderTargets;
   memcpy(args.RTVFormats, in->args.RTVFormats, sizeof(args.RTVFormats));
   args.DSVFormat = in->args.DSVFormat;
   args.SampleDesc = in->args.SampleDesc;
   args.NodeMask = in->root_signature.NodeMask;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   if (graphics) {
      D3D12DDI_BLEND_DESC_0010 blend;
      D3D12DDI_DEPTH_STENCIL_DESC_0095 depth;
      D3D12DDI_RASTERIZER_DESC_0102 raster;
      SIZE_T state_size;

      driver_blend_desc(&blend, &in->blend);
      driver_depth_desc(&depth, &in->depth);
      driver_raster_desc(&raster, &in->rasterizer);
      state_size = d3d12_blend_state_calc_private_size(hdev, &blend);
      if (state_size == 0 || state_size > sizeof(drv_blend_mem))
         return false;
      memset(drv_blend_mem, 0, sizeof(drv_blend_mem));
      memset(&o->blend, 0, sizeof(o->blend));
      o->blend.pDrvPrivate = drv_blend_mem;
      d3d12_blend_state_create(hdev, &blend, o->blend);
      o->state_built[0] = 1;

      state_size = d3d12_depth_stencil_state_calc_private_size(hdev, &depth);
      if (state_size == 0 || state_size > sizeof(drv_depth_mem))
         return false;
      memset(drv_depth_mem, 0, sizeof(drv_depth_mem));
      memset(&o->depth, 0, sizeof(o->depth));
      o->depth.pDrvPrivate = drv_depth_mem;
      d3d12_depth_stencil_state_create(hdev, &depth, o->depth);
      o->state_built[1] = 1;

      state_size = d3d12_rasterizer_state_calc_private_size(hdev, &raster);
      if (state_size == 0 || state_size > sizeof(drv_raster_mem))
         return false;
      memset(drv_raster_mem, 0, sizeof(drv_raster_mem));
      memset(&o->raster, 0, sizeof(o->raster));
      o->raster.pDrvPrivate = drv_raster_mem;
      d3d12_rasterizer_state_create(hdev, &raster, o->raster);
      o->state_built[2] = 1;

      if (in->with_layout) {
         D3D12DDIARG_CREATEELEMENTLAYOUT_0010 layout_args;

         memset(&layout_args, 0, sizeof(layout_args));
         layout_args.pVertexElements = in->elements.pVertexElements;
         layout_args.NumElements = in->elements.NumElements;
         state_size = d3d12_element_layout_calc_private_size(hdev, &layout_args);
         if (state_size == 0 || state_size > sizeof(drv_layout_mem))
            return false;
         memset(drv_layout_mem, 0, sizeof(drv_layout_mem));
         memset(&o->layout, 0, sizeof(o->layout));
         o->layout.pDrvPrivate = drv_layout_mem;
         d3d12_element_layout_create(hdev, &layout_args, o->layout);
         o->layout_built = 1;
      }

      args.hVertexShader = o->shader[0];
      args.hPixelShader = o->shader[1];
      args.hGeometryShader = o->shader[2];
      args.hHullShader = o->shader[3];
      args.hDomainShader = o->shader[4];
      args.hBlendState = o->blend;
      args.hDepthStencilState = o->depth;
      args.hRasterizerState = o->raster;
      args.hElementLayout = o->layout;
   } else {
      args.hComputeShader = o->shader[0];
   }

   size = d3d12_pipeline_calc_private_size(hdev, &args);
   if (size == 0 || size > sizeof(drv_pso_mem))
      return false;
   memset(drv_pso_mem, 0, sizeof(drv_pso_mem));
   memset(&o->pso, 0, sizeof(o->pso));
   o->pso.pDrvPrivate = drv_pso_mem;
   memset(&rt_pso, 0, sizeof(rt_pso));
   rt_pso.handle = (void *)0x2020;
   if (d3d12_pipeline_create(hdev, &args, o->pso, rt_pso) != S_OK)
      return false;
   o->pso_built = 1;
   return true;
}

/* 一条管线状态各阶段的序列化字节。计算一份；图形顶点一份，有像素时再一份（次序
 * 与缓存键相同：先像素后顶点）。返回份数。 */
static unsigned
driver_serialize_stages(struct d3d12_device *dev, void *pso_mem, bool graphics,
                        struct blob *out)
{
   void *shaders[2];
   unsigned count = 0;
   unsigned i;

   if (graphics) {
      if (d3d12_pipeline_gfx_has_pixel(pso_mem))
         shaders[count++] = d3d12_pipeline_gfx_get_fragment_shader(pso_mem);
      shaders[count++] = d3d12_pipeline_gfx_get_vertex_shader(pso_mem);
   } else {
      shaders[count++] = d3d12_pipeline_get_shader(
         (const struct d3d12_pipeline *)pso_mem);
   }
   for (i = 0; i < count; i++) {
      blob_init(&out[i]);
      if (shaders[i] == NULL ||
          panvk_d3d12_shader_serialize(dev->logical_device, shaders[i],
                                       &out[i]) != VK_SUCCESS)
         return 0;
   }
   return count;
}

/* 用户态驱动建出的管线状态各阶段的键。stage 为 NULL 时按计算取。 */
static bool
driver_cache_key(void *pso_mem, bool graphics, unsigned stage,
                 struct d3d12_cache_key *out)
{
   if (!graphics)
      return d3d12_pipeline_get_cache_key(
         (const struct d3d12_pipeline *)pso_mem, out);
   return d3d12_pipeline_gfx_get_cache_key(pso_mem, stage, out);
}

/* ---- 会话里记下的对象键 -------------------------------------------------- */

static unsigned
session_object_key_count(void)
{
   const struct d3d12_fake_compiler_cache_key *k;
   unsigned n = 0;

   for (k = rt.object_keys; k != NULL; k = k->next)
      n++;
   return n;
}

static const struct d3d12_fake_compiler_cache_key *
session_object_key(unsigned index)
{
   const struct d3d12_fake_compiler_cache_key *k = rt.object_keys;

   while (k != NULL && index != 0) {
      k = k->next;
      index--;
   }
   return k;
}

/* 会话里某个键是否只有某一份值（另一份的类型查不到）。 */
static bool
session_value_type_present(const struct d3d12_cache_key *key,
                           D3D12DDI_COMPILER_CACHE_VALUE_TYPE type)
{
   D3D12DDI_COMPILER_CACHE_TYPED_VALUE values[1];
   D3D12DDI_HRTCOMPILERCACHESESSION session;
   D3D12DDI_COMPILER_CACHE_VALUE_KEY k;
   HRESULT hr;

   memset(&session, 0, sizeof(session));
   session.handle = &rt;
   k = session_key(key->bytes, D3D12_CACHE_KEY_BYTES);
   memset(values, 0, sizeof(values));
   values[0].Type = type;
   hr = rt.callbacks.pfnCompilerCacheFindValue(session, &k, values, 1, NULL,
                                               NULL);
   return hr == S_OK;
}

/* ---- 用例：全套语料 ------------------------------------------------------ */

/* 编译一次，核对会话里每个阶段存了两份值与交回的键；返回阶段数。 */
static unsigned
plugin_compile(struct case_input *in, struct d3d12_cache_key *keys,
               unsigned max_keys)
{
   D3D12DDI_HRTCOMPILERCACHESESSION session;
   unsigned stores_before = rt.store_calls;
   unsigned values_before = rt.stored_values;
   unsigned keys_before = rt.set_keys_calls;
   unsigned i;
   HRESULT hr;

   (void)stores_before;
   (void)values_before;
   memset(&session, 0, sizeof(session));
   session.handle = &rt;
   hr = rt.compiler.pfnCompilePipelineState(h_compiler, session,
                                            D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE |
                                               D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA,
                                            &in->args);
   CHECK(hr == S_OK, "the plugin compiles the pipeline state and stores values");
   if (hr != S_OK)
      return 0;

   CHECK(rt.set_keys_calls == keys_before + 1,
         "SetObjectValueKeys is called once for the pipeline state");
   if (session_object_key_count() > max_keys)
      return 0;
   for (i = 0; i < session_object_key_count(); i++) {
      const struct d3d12_fake_compiler_cache_key *k = session_object_key(i);

      CHECK(k->key_size == D3D12_CACHE_KEY_BYTES,
            "every reported key is one cache key long");
      memcpy(keys[i].bytes, k->key, D3D12_CACHE_KEY_BYTES);
   }
   return session_object_key_count();
}

/* 会话里某个键的某一份值；没有时返回假。指针指向会话内部的副本。 */
static bool
session_value(const struct d3d12_cache_key *key,
              D3D12DDI_COMPILER_CACHE_VALUE_TYPE type, const void **data,
              SIZE_T *size)
{
   const struct d3d12_fake_compiler_cache_value *v;

   for (v = rt.values; v != NULL; v = v->next) {
      if (v->type == type && v->key_size == D3D12_CACHE_KEY_BYTES &&
          memcmp(v->key, key->bytes, D3D12_CACHE_KEY_BYTES) == 0) {
         *data = v->value;
         *size = v->value_size;
         return true;
      }
   }
   return false;
}

/* 一条管线状态：插件编一遍、驱动按同一份输入建两遍（先命中、后关缓存直接编），
 * 三处的键与字节逐项对照。 */
static void
case_pipeline(struct case_input *in, bool graphics)
{
   struct d3d12_cache_key keys[2];
   struct d3d12_shader_cache_counts counts;
   struct driver_objects o;
   struct blob hit[2], direct[2];
   unsigned stage_count;
   unsigned key_count;
   unsigned hit_count, direct_count;
   unsigned stores_before, values_before;
   unsigned compiles_before, gfx_before, finds_before;
   unsigned hits_before;
   unsigned i;
   bool ok;
   bool cache_expected;
   char what[256];

   case_fill(in);
   /* 几何、细分、流输出与视图实例化的图形管线状态按设计不查、不存运行时缓存
    * （d3d12_pipeline_gfx.c 的四行原因），插件同样不存值、交 0 个键
    * （d3d12_cache_pso_stages_cacheable）；驱动一侧不查。 */
   cache_expected = !graphics || (in->gs < 0 && in->hs < 0 && in->ds < 0);
   stage_count = graphics ? (in->ps >= 0 ? 2u : 1u) : 1u;
   key_count = cache_expected ? stage_count : 0u;
   stores_before = rt.store_calls;
   values_before = rt.stored_values;

   memset(keys, 0, sizeof(keys));
   snprintf(what, sizeof(what), "%s: %u value key(s) reported", in->name,
            key_count);
   CHECK(plugin_compile(in, keys, TEST_ARRAY_SIZE(keys)) == key_count, what);
   snprintf(what, sizeof(what), "%s: %u store call(s) with two values each",
            in->name, key_count);
   CHECK(rt.store_calls == stores_before + key_count &&
            rt.stored_values == values_before + 2 * key_count,
         what);
   /* 不按段存取的原因行同一原因只写第一次：全套语料里第一组这类管线状态是带几何
    * 段的那一组，原因行写出五项的取值。 */
   if (!cache_expected && in->gs >= 0)
      CHECK(plugin_log_contains("geometry=1 tessellation=0 stream_output=0 "
                                "view_instancing=0 depth_bounds_empty_pixel=0") &&
               plugin_log_contains("no value key is reported"),
            "the plugin names the five flags when it stores nothing");
   if (key_count == 2)
      CHECK(memcmp(keys[0].bytes, keys[1].bytes, D3D12_CACHE_KEY_BYTES) != 0,
            "the two stage keys differ");

   /* 用户态驱动：先启用缓存建一遍，必须全部命中、一次编译也没有。 */
   d3d12_shader_cache_counts(&ref.dev, &counts);
   hits_before = (unsigned)counts.hits;
   compiles_before = umd_compiles;
   gfx_before = gfx_compiles;
   finds_before = rt.find_calls;
   memset(hit, 0, sizeof(hit));
   memset(direct, 0, sizeof(direct));
   ok = driver_build(&ref.dev, in, graphics, &o);
   CHECK(ok, "the user-mode driver builds the same pipeline state");
   if (!ok) {
      printf("  info %s: %s", in->name, umd_log);
      driver_objects_destroy(&ref.dev, &o);
      return;
   }

   /* 元素布局确实参与了这一份的建管线：两个元素各用一个寄存器，驱动侧建成的
    * 管线状态报告两个属性、一条 20 字节的绑定（槽 0，偏移 0 与 12）。 */
   if (in->with_layout) {
      struct d3d12_pipeline_gfx_info info;

      CHECK(d3d12_pipeline_gfx_get_info(o.pso.pDrvPrivate, &info) &&
               info.vertex_input.binding_count == 1 &&
               info.vertex_input.attribute_count == 2 &&
               info.vertex_input.bindings[0].stride == 20 &&
               info.vertex_input.attributes[0].location == 0 &&
               info.vertex_input.attributes[1].location == 1,
            "the element layout reaches the pipeline state: two attributes on "
            "one 20-byte binding");
   }
   if (cache_expected) {
      if (umd_compiles != compiles_before || gfx_compiles != gfx_before)
         printf("  info %s: unexpected compile, driver log follows\n%s\n",
                in->name, umd_log);
      CHECK(umd_compiles == compiles_before && gfx_compiles == gfx_before,
            "the user-mode driver compiles nothing: every stage hit the cache");
      d3d12_shader_cache_counts(&ref.dev, &counts);
      CHECK(counts.hits == hits_before + stage_count,
            "the shader cache counts one hit per stage");
   } else {
      CHECK(rt.find_calls == finds_before,
            "the driver does not look up the cache for this pipeline state");
      CHECK(graphics ? gfx_compiles == gfx_before + 1
                     : umd_compiles == compiles_before + 1,
            "the stages are compiled together as the driver documents");
   }

   /* 驱动取用的键与插件交给会话的键逐字节相同（图形先像素后顶点）。插件不存
    * 的管线状态：驱动这条管线状态的各段键在会话里一份值也没有。 */
   if (!cache_expected) {
      struct d3d12_cache_key key;
      unsigned stage;

      for (stage = 0; stage < 2; stage++) {
         if (!driver_cache_key(o.pso.pDrvPrivate, true, stage, &key))
            continue;
         snprintf(what, sizeof(what),
                  "%s: the session holds no value for the driver's %s key",
                  in->name, stage == D3D12_GFX_SHADER_VERTEX ? "vertex" : "pixel");
         CHECK(!session_value_type_present(
                  &key, D3D12DDI_COMPILER_CACHE_VALUE_TYPE_OBJECT_CODE) &&
                  !session_value_type_present(
                     &key, D3D12DDI_COMPILER_CACHE_VALUE_TYPE_METADATA),
               what);
      }
   } else if (graphics) {
      struct d3d12_cache_key key;

      if (in->ps >= 0) {
         CHECK(driver_cache_key(o.pso.pDrvPrivate, true, D3D12_GFX_SHADER_PIXEL,
                                &key) &&
                  memcmp(key.bytes, keys[0].bytes, D3D12_CACHE_KEY_BYTES) == 0,
               "the driver's pixel key equals the key the plugin reported");
         CHECK(driver_cache_key(o.pso.pDrvPrivate, true, D3D12_GFX_SHADER_VERTEX,
                                &key) &&
                  memcmp(key.bytes, keys[1].bytes, D3D12_CACHE_KEY_BYTES) == 0,
               "the driver's vertex key equals the key the plugin reported");
      } else {
         CHECK(driver_cache_key(o.pso.pDrvPrivate, true, D3D12_GFX_SHADER_VERTEX,
                                &key) &&
                  memcmp(key.bytes, keys[0].bytes, D3D12_CACHE_KEY_BYTES) == 0,
               "the driver's vertex key equals the key the plugin reported");
      }
   } else {
      struct d3d12_cache_key key;

      CHECK(driver_cache_key(o.pso.pDrvPrivate, false, 0, &key) &&
               memcmp(key.bytes, keys[0].bytes, D3D12_CACHE_KEY_BYTES) == 0,
            "the driver's compute key equals the key the plugin reported");
   }

   /* 插件写的配对记录：像素段种类 NONE；顶点段与用户态驱动存缓存时写的相同，有
    * 像素段时种类 FIXED、掩码等于后端从这条管线状态的片元段取出的掩码，没有时
    * 种类 DYNAMIC、掩码 0。两段都命中时驱动因此不写"没有配对记录"的原因行。 */
   if (graphics && cache_expected) {
      struct d3d12_cache_pair_record record;
      struct d3d12_cache_stage_interface iface;
      const void *data = NULL;
      SIZE_T size = 0;
      void *fragment = in->ps >= 0
                          ? d3d12_pipeline_gfx_get_fragment_shader(o.pso.pDrvPrivate)
                          : NULL;

      memset(&iface, 0, sizeof(iface));
      memset(&record, 0xff, sizeof(record));
      CHECK(ref.dev.backend->shader->gfx_shader_pair_interface(
               &ref.dev, d3d12_pipeline_gfx_get_vertex_shader(o.pso.pDrvPrivate),
               fragment, &iface) == S_OK,
            "the backend reads the interface of the driver's pair");
      CHECK(session_value(&keys[stage_count - 1],
                          D3D12DDI_COMPILER_CACHE_VALUE_TYPE_METADATA, &data,
                          &size) &&
               d3d12_cache_header_read_pair(data, (size_t)size, &record),
            "the vertex metadata stored by the plugin holds a pairing record");
      snprintf(what, sizeof(what),
               "%s: the plugin's vertex record is kind %u mask 0x%x (expected "
               "kind %u mask 0x%x)",
               in->name, record.kind, record.noperspective,
               in->ps >= 0 ? D3D12_CACHE_PAIR_VERTEX_FIXED
                           : D3D12_CACHE_PAIR_VERTEX_DYNAMIC,
               in->ps >= 0 ? iface.pixel_noperspective : 0u);
      CHECK(in->ps >= 0 ? record.kind == D3D12_CACHE_PAIR_VERTEX_FIXED &&
                             record.noperspective == iface.pixel_noperspective
                        : record.kind == D3D12_CACHE_PAIR_VERTEX_DYNAMIC &&
                             record.noperspective == 0u,
            what);
      if (in->ps == D3D12_DXIL_CORPUS_GFX_PS_UV_NOPERSPECTIVE)
         CHECK(record.noperspective != 0u,
               "the noperspective pixel stage gives a nonzero mask in the "
               "plugin's vertex record");
      if (in->ps == D3D12_DXIL_CORPUS_GFX_PS_UV_LINEAR)
         CHECK(record.noperspective == 0u,
               "the default-interpolation pixel stage gives mask 0 in the "
               "plugin's vertex record");
      if (in->ps >= 0) {
         memset(&record, 0xff, sizeof(record));
         CHECK(session_value(&keys[0],
                             D3D12DDI_COMPILER_CACHE_VALUE_TYPE_METADATA, &data,
                             &size) &&
                  d3d12_cache_header_read_pair(data, (size_t)size, &record) &&
                  record.kind == D3D12_CACHE_PAIR_NONE &&
                  record.noperspective == 0u,
               "the pixel metadata stored by the plugin has pairing kind 0");
      }
      CHECK(!umd_log_contains("carries no pairing record"),
            "the driver finds a pairing record in every plugin vertex entry");
   }

   /* 命中那一份各阶段序列化的字节：与关掉缓存直接编出的那一份逐字节相同。不为
    * 缓存所用的管线状态（几何、细分）是仍然编出的一份，同样与直接编出的对照。 */
   hit_count = driver_serialize_stages(&ref.dev, o.pso.pDrvPrivate, graphics, hit);
   CHECK(hit_count == stage_count, "the cache-hit pipeline serializes every stage");
   driver_objects_destroy(&ref.dev, &o);

   ref.dev.shader_cache_enabled = false;
   ok = driver_build(&ref.dev, in, graphics, &o);
   CHECK(ok, "the same pipeline state builds with the shader cache disabled");
   if (ok) {
      direct_count =
         driver_serialize_stages(&ref.dev, o.pso.pDrvPrivate, graphics, direct);
      CHECK(direct_count == hit_count, "the direct build serializes the same stages");
      for (i = 0; i < hit_count && i < direct_count; i++) {
         snprintf(what, sizeof(what),
                  "%s: stage %u of the cache hit is byte-identical to the direct "
                  "build (%llu bytes)",
                  in->name, i, (unsigned long long)hit[i].size);
         CHECK(hit[i].size > 0 && hit[i].size == direct[i].size &&
                  memcmp(hit[i].data, direct[i].data, hit[i].size) == 0,
               what);
      }

      /* 插件存下的目标代码就是关缓存直接建出的这一份字节：元素布局经插件与经
       * 驱动两条路建出的阶段字节相同。 */
      if (in->with_layout) {
         for (i = 0; i < hit_count && i < direct_count; i++) {
            const void *data = NULL;
            SIZE_T size = 0;

            snprintf(what, sizeof(what),
                     "%s: stage %u of the direct build equals the object code "
                     "the plugin stored",
                     in->name, i);
            CHECK(direct[i].size > 0 &&
                     session_value(&keys[i],
                                   D3D12DDI_COMPILER_CACHE_VALUE_TYPE_OBJECT_CODE,
                                   &data, &size) &&
                     size == direct[i].size &&
                     memcmp(data, direct[i].data, direct[i].size) == 0,
                  what);
         }
      }
   }
   ref.dev.shader_cache_enabled = true;

   for (i = 0; i < TEST_ARRAY_SIZE(hit); i++) {
      blob_finish(&hit[i]);
      blob_finish(&direct[i]);
   }
   driver_objects_destroy(&ref.dev, &o);
}

static void
case_full_corpus(void)
{
   struct case_input in;
   unsigned i;

   printf("-- the whole compute corpus through the plugin and the driver\n");
   for (i = 0; i < TEST_ARRAY_SIZE(compute_cases); i++) {
      const struct compute_case *c = &compute_cases[i];

      log_begin();
      /* 每条管线状态从空会话开始：插件的"已有值不再存"按管线状态计数，同一会话
       * 里前一条的键不与这一条比较。 */
      d3d12_fake_compiler_rt_reset_cache(&rt);
      memset(&in, 0, sizeof(in));
      in.name = c->name;
      in.cs = c->corpus;
      in.vs = in.ps = in.gs = in.hs = in.ds = -1;
      in.rsig = c->rsig;
      in.topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
      case_pipeline(&in, false);
   }

   printf("-- the eleven graphics groups through the plugin and the driver\n");
   for (i = 0; i < TEST_ARRAY_SIZE(gfx_cases); i++) {
      const struct gfx_case *g = &gfx_cases[i];

      log_begin();
      d3d12_fake_compiler_rt_reset_cache(&rt);
      memset(&in, 0, sizeof(in));
      in.name = g->name;
      in.cs = -1;
      in.vs = g->vs;
      in.ps = g->ps;
      in.gs = g->gs;
      in.hs = g->hs;
      in.ds = g->ds;
      in.rsig = g->rsig;
      in.point_topology = g->point;
      in.topology_type = g->topology;
      in.render_targets = g->render_targets;
      in.wireframe = g->wireframe;
      case_pipeline(&in, true);
   }
}

/* ---- 用例：带输入布局的图形管线状态 -------------------------------------- */

/* 图形语料本身不声明顶点输入；这一例给同一对语料加一份最小输入布局与对应的
 * 顶点输入签名，插件的 pElementLayout 因此非空：编译设备要建成元素布局对象，
 * 才能与驱动侧按同一份元素表建出同一条管线状态。键与存储的目标代码跟驱动关掉
 * 缓存直接建出的那一份逐字节相同；元素布局在驱动侧的表现是两个属性、一条绑定。 */
static void
case_input_layout(void)
{
   struct case_input in;

   printf("-- a graphics pipeline state with an input layout\n");
   log_begin();
   d3d12_fake_compiler_rt_reset_cache(&rt);
   memset(&in, 0, sizeof(in));
   in.name = "vertex and constant-color fragment with an input layout";
   in.cs = -1;
   in.vs = D3D12_DXIL_CORPUS_GFX_VS_POSITION;
   in.ps = D3D12_DXIL_CORPUS_GFX_PS_CONSTANT;
   in.gs = in.hs = in.ds = -1;
   in.rsig = RSIG_NONE;
   in.topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   in.render_targets = 1;
   in.with_layout = true;
   case_pipeline(&in, true);
}

/* ---- 用例：插件存下的顶点段配另一个像素段 -------------------------------- */

/* 同一个会话里插件先编（纹理坐标顶点段，缺省插值像素段），再编（同一顶点段，
 * noperspective 像素段）。顶点段的键只含它自己的签名表，两次相同，第二次查到已有
 * 值不再存：会话里的顶点段是按掩码 0 固化的那一份。用户态驱动再建第二条管线
 * 状态时两段都命中，按插件写的配对记录判 NOPERSPECTIVE（顶点 0x0、像素为非 0
 * 的掩码），两段按未命中一起重编，计一次配对不符。插件条目没有配对记录时这一对
 * 只判位宽，会被当作相容换用。 */
static void
case_plugin_cross_pair(void)
{
   struct case_input lin, nop;
   struct d3d12_cache_key lin_keys[2], nop_keys[2];
   struct d3d12_shader_cache_counts before, after;
   struct driver_objects o;
   unsigned gfx_before;
   bool ok;

   printf("-- a plugin vertex entry paired with another pixel stage\n");
   log_begin();
   d3d12_fake_compiler_rt_reset_cache(&rt);
   memset(&lin, 0, sizeof(lin));
   lin.name = "texture coordinate, default interpolation";
   lin.cs = -1;
   lin.vs = D3D12_DXIL_CORPUS_GFX_VS_UV_VERTEXID;
   lin.ps = D3D12_DXIL_CORPUS_GFX_PS_UV_LINEAR;
   lin.gs = lin.hs = lin.ds = -1;
   lin.rsig = RSIG_NONE;
   lin.topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   lin.render_targets = 1;
   nop = lin;
   nop.name = "texture coordinate, noperspective";
   nop.ps = D3D12_DXIL_CORPUS_GFX_PS_UV_NOPERSPECTIVE;
   case_fill(&lin);
   case_fill(&nop);
   /* 两个像素段的码流一样长、签名都为空，哈希都为 0 时两段的键相同。按运行时的
    * 做法给每份着色器一个不同的 ShaderCodeHash（取值只要互不相同），顶点段两次
    * 用同一个。 */
   lin.desc[0].ShaderCodeHash.Hash[0] = 0x11;
   nop.desc[0].ShaderCodeHash.Hash[0] = 0x11;
   lin.desc[1].ShaderCodeHash.Hash[0] = 0x33;
   nop.desc[1].ShaderCodeHash.Hash[0] = 0x44;

   memset(lin_keys, 0, sizeof(lin_keys));
   memset(nop_keys, 0, sizeof(nop_keys));
   CHECK(plugin_compile(&lin, lin_keys, TEST_ARRAY_SIZE(lin_keys)) == 2u,
         "the plugin stores the default-interpolation pair");
   CHECK(plugin_compile(&nop, nop_keys, TEST_ARRAY_SIZE(nop_keys)) == 2u,
         "the plugin compiles the noperspective pair in the same session");
   CHECK(memcmp(lin_keys[1].bytes, nop_keys[1].bytes, D3D12_CACHE_KEY_BYTES) ==
               0 &&
            memcmp(lin_keys[0].bytes, nop_keys[0].bytes,
                   D3D12_CACHE_KEY_BYTES) != 0,
         "the two pipeline states share the vertex key and differ in the pixel "
         "key");

   d3d12_shader_cache_counts(&ref.dev, &before);
   gfx_before = gfx_compiles;
   ok = driver_build(&ref.dev, &nop, true, &o);
   CHECK(ok, "the driver builds the noperspective pipeline state");
   d3d12_shader_cache_counts(&ref.dev, &after);
   CHECK(after.pair_mismatches == before.pair_mismatches + 1u &&
            after.hits == before.hits && after.misses == before.misses + 2u,
         "both hits are counted as misses and one pair mismatch is counted");
   CHECK(gfx_compiles == gfx_before + 1u,
         "the two stages are compiled together again");
   CHECK(umd_log_contains("do not pair: NOPERSPECTIVE, noperspective vertex "
                          "0x0 pixel 0x"),
         "the driver names the noperspective mismatch with both masks");
   CHECK(!umd_log_contains("carries no pairing record"),
         "the plugin vertex entry carries a pairing record");
   if (!ok || gfx_compiles != gfx_before + 1u)
      printf("  info: driver log follows\n%s\n", umd_log);
   driver_objects_destroy(&ref.dev, &o);
}

/* ---- 用例：带几何段的管线状态之后建同一顶点段的顶点加像素管线状态 ---------- */

/* 顶点段的键不记后面接着几何段：带几何段的管线状态与同一顶点段的"顶点加像素"
 * 管线状态，顶点段的键相同。插件此前为带几何段的那一条仍然存顶点段的条目，
 * 驱动建后一条时顶点段会命中与几何段一起编出的二进制。现在插件对带几何段的
 * 管线状态什么也不存、交 0 个键；同一会话里驱动再建"顶点加像素"那一条，两段都
 * 未命中，仍然编一次。 */
static void
case_geometry_then_pair(void)
{
   struct case_input gs, pair;
   struct d3d12_cache_key keys[2];
   struct d3d12_cache_key gs_vertex, pair_vertex;
   struct d3d12_shader_cache_counts before, after;
   struct driver_objects o;
   unsigned stores_before, values_before, gfx_before;
   bool ok;

   printf("-- a geometry pipeline state through the plugin, then the vertex and "
          "pixel pipeline state with the same vertex stage\n");
   log_begin();
   d3d12_fake_compiler_rt_reset_cache(&rt);
   memset(&gs, 0, sizeof(gs));
   gs.name = "vertex, geometry and fragment";
   gs.cs = -1;
   gs.vs = D3D12_DXIL_CORPUS_GFX_VS_POSITION;
   gs.ps = D3D12_DXIL_CORPUS_GFX_PS_CONSTANT;
   gs.gs = D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH;
   gs.hs = gs.ds = -1;
   gs.rsig = RSIG_NONE;
   gs.topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   gs.render_targets = 1;
   pair = gs;
   pair.name = "vertex and constant-color fragment";
   pair.gs = -1;
   case_fill(&gs);
   case_fill(&pair);

   stores_before = rt.store_calls;
   values_before = rt.stored_values;
   memset(keys, 0, sizeof(keys));
   CHECK(plugin_compile(&gs, keys, TEST_ARRAY_SIZE(keys)) == 0u,
         "the plugin reports no value key for the geometry pipeline state");
   CHECK(rt.store_calls == stores_before && rt.stored_values == values_before &&
            rt.values == NULL,
         "the cache session holds no value after the geometry pipeline state");

   /* 先关缓存在驱动上建带几何段的那一条，读出它的顶点段键：与"顶点加像素"那一条
    * 的顶点段键相同，说明没有这一改动时后者的顶点段会命中插件的条目。 */
   memset(&gs_vertex, 0, sizeof(gs_vertex));
   memset(&pair_vertex, 0, sizeof(pair_vertex));
   ref.dev.shader_cache_enabled = false;
   ok = driver_build(&ref.dev, &gs, true, &o);
   CHECK(ok && driver_cache_key(o.pso.pDrvPrivate, true, D3D12_GFX_SHADER_VERTEX,
                                &gs_vertex),
         "the driver builds the geometry pipeline state and keeps its vertex key");
   driver_objects_destroy(&ref.dev, &o);
   ref.dev.shader_cache_enabled = true;

   d3d12_shader_cache_counts(&ref.dev, &before);
   gfx_before = gfx_compiles;
   ok = driver_build(&ref.dev, &pair, true, &o);
   CHECK(ok, "the driver builds the vertex and pixel pipeline state");
   d3d12_shader_cache_counts(&ref.dev, &after);
   CHECK(ok && driver_cache_key(o.pso.pDrvPrivate, true, D3D12_GFX_SHADER_VERTEX,
                                &pair_vertex) &&
            memcmp(gs_vertex.bytes, pair_vertex.bytes, D3D12_CACHE_KEY_BYTES) == 0,
         "the two pipeline states have the same vertex key");
   CHECK(after.hits == before.hits && after.misses == before.misses + 2u,
         "neither stage of the vertex and pixel pipeline state hits the cache");
   CHECK(gfx_compiles == gfx_before + 1u,
         "the vertex and pixel pipeline state is compiled");
   if (!ok || gfx_compiles != gfx_before + 1u)
      printf("  info: driver log follows\n%s\n", umd_log);
   driver_objects_destroy(&ref.dev, &o);
}

/* ---- 用例：深度范围测试而没有像素着色器 ---------------------------------- */

/* DepthBoundsTestEnable=1、深度格式 D32_FLOAT、不给像素着色器：后端补一份只有
 * 序言的片元段。编译设备按"应用没给像素着色器、建成的管线状态却有像素段"判出
 * 这一项，不取像素段，插件不存值、交 0 个键、返回 S_OK。用户态驱动建同一条管线
 * 状态时不查缓存、仍然编一次。插件的原因行只写第一条（全套语料里的几何一组），
 * 这一例核补片元段的驱动原因行与计数。 */
static void
case_depth_bounds_no_pixel(void)
{
   struct case_input in;
   struct d3d12_cache_key vertex;
   struct d3d12_shader_cache_counts before, after;
   struct driver_objects o;
   D3D12DDI_HRTCOMPILERCACHESESSION session;
   unsigned stores_before, values_before, keys_before, finds_before;
   unsigned gfx_before;
   HRESULT hr;
   bool ok;

   printf("-- depth bounds test without a pixel shader\n");
   log_begin();
   d3d12_fake_compiler_rt_reset_cache(&rt);
   memset(&in, 0, sizeof(in));
   in.name = "vertex only, depth bounds test";
   in.cs = -1;
   in.vs = D3D12_DXIL_CORPUS_GFX_VS_POSITION;
   in.ps = in.gs = in.hs = in.ds = -1;
   in.rsig = RSIG_NONE;
   in.topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   in.render_targets = 0;
   case_fill(&in);
   in.depth.DepthBoundsTestEnable = TRUE;
   in.args.DSVFormat = DXGI_FORMAT_D32_FLOAT;

   stores_before = rt.store_calls;
   values_before = rt.stored_values;
   keys_before = rt.set_keys_calls;
   memset(&session, 0, sizeof(session));
   session.handle = &rt;
   hr = rt.compiler.pfnCompilePipelineState(
      h_compiler, session,
      D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE |
         D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA,
      &in.args);
   CHECK(hr == S_OK, "the plugin compiles the depth bounds pipeline state");
   CHECK(rt.set_keys_calls == keys_before + 1 && session_object_key_count() == 0,
         "SetObjectValueKeys is called once with no key");
   CHECK(rt.store_calls == stores_before && rt.stored_values == values_before &&
            rt.values == NULL,
         "the plugin stores no value for the depth bounds pipeline state");
   CHECK(umd_log_contains("DepthBoundsTestEnable=1 and DSVFormat=40 with no "
                          "pixel shader"),
         "the compile device pads the pixel stage for the depth bounds test");

   d3d12_shader_cache_counts(&ref.dev, &before);
   gfx_before = gfx_compiles;
   finds_before = rt.find_calls;
   ok = driver_build(&ref.dev, &in, true, &o);
   CHECK(ok, "the driver builds the depth bounds pipeline state");
   d3d12_shader_cache_counts(&ref.dev, &after);
   CHECK(rt.find_calls == finds_before && after.hits == before.hits &&
            after.lookups == before.lookups,
         "the driver does not look up the cache for this pipeline state");
   CHECK(gfx_compiles == gfx_before + 1u,
         "the depth bounds pipeline state is compiled");
   CHECK(ok && d3d12_pipeline_gfx_has_pixel(o.pso.pDrvPrivate),
         "the driver's pipeline state carries the padded pixel stage");
   CHECK(ok && driver_cache_key(o.pso.pDrvPrivate, true, D3D12_GFX_SHADER_VERTEX,
                                &vertex) &&
            !session_value_type_present(
               &vertex, D3D12DDI_COMPILER_CACHE_VALUE_TYPE_OBJECT_CODE),
         "the session holds no value for the driver's vertex key");
   if (!ok || gfx_compiles != gfx_before + 1u)
      printf("  info: driver log follows\n%s\n", umd_log);
   driver_objects_destroy(&ref.dev, &o);
}

/* ---- 用例：同一管线状态编两次 -------------------------------------------- */

static void
case_second_compile(void)
{
   struct case_input in;
   struct d3d12_cache_key keys[2];
   D3D12DDI_HRTCOMPILERCACHESESSION session;
   unsigned stores_before, values_before, keys_before;
   HRESULT hr;

   printf("-- the same pipeline state compiled twice\n");
   log_begin();
   memset(&in, 0, sizeof(in));
   in.name = "cs_empty";
   in.cs = D3D12_DXIL_CORPUS_CS_EMPTY;
   in.vs = in.ps = in.gs = in.hs = in.ds = -1;
   in.rsig = RSIG_NONE;
   in.topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   case_fill(&in);
   CHECK(plugin_compile(&in, keys, TEST_ARRAY_SIZE(keys)) == 1,
         "the first compile stores the compute stage");

   memset(&session, 0, sizeof(session));
   session.handle = &rt;
   stores_before = rt.store_calls;
   values_before = rt.stored_values;
   keys_before = rt.set_keys_calls;
   log_begin();
   hr = rt.compiler.pfnCompilePipelineState(
      h_compiler, session,
      D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE |
         D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA,
      &in.args);
   CHECK(hr == S_OK, "the second compile of the same pipeline state succeeds");
   CHECK(rt.store_calls == stores_before && rt.stored_values == values_before,
         "the second compile finds the stored values and stores nothing");
   CHECK(rt.set_keys_calls == keys_before + 1,
         "the second compile still reports the object value keys once");

   /* 两次编译都在同一个编译器对象上（同一台编译设备）：第二次之后所建的对象
    * 全部拆掉，主机的分配登记表与离线传输的未归还分配数都为 0。 */
   {
      uint32_t entries = 1;
      uint64_t bytes = 1;

      d3d12_compile_device_host_allocations_for_test(&entries, &bytes);
      CHECK(entries == 0 && bytes == 0,
            "two compiles on one compile device leave the host allocation table "
            "empty");
      CHECK(d3d12_compile_device_last_outstanding_for_test() == 0,
            "two compiles on one compile device leave no offline allocation "
            "outstanding");
   }
}

/* 五种 ValueTypeFlags。OBJECT_CODE 与 METADATA 各存一份值；NONE（0）没有要存的
 * 值类型，调试 PDB 与性能数据两位也没有可存的内容，这三种只交键、不存值。log 是
 * 这些取值在插件日志里的那一句：NONE 写在编译完成的收尾行（存储位 0x0），另两种
 * 写忽略位的原因行。 */
struct flags_case {
   const char *name;
   unsigned flags;
   bool want_object_code;
   bool want_metadata;
   const char *log;
};

static const struct flags_case flags_cases[] = {
   { "NONE", D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_NONE, false, false,
     "value type flags 0x0 (stored bits 0x0)" },
   { "OBJECT_CODE", D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE, true,
     false, NULL },
   { "METADATA", D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA, false, true,
     NULL },
   { "DEBUG_PDB", D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_DEBUG_PDB, false,
     false, "outside object code (0x1) and metadata (0x2)" },
   { "PERFORMANCE_DATA",
     D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_PERFORMANCE_DATA, false, false,
     "outside object code (0x1) and metadata (0x2)" },
};

static void
case_value_type_flags(void)
{
   struct case_input in;
   struct d3d12_cache_key keys[2];
   D3D12DDI_HRTCOMPILERCACHESESSION session;
   unsigned i;

   printf("-- the five value type flag settings\n");
   for (i = 0; i < TEST_ARRAY_SIZE(flags_cases); i++) {
      const struct flags_case *f = &flags_cases[i];
      unsigned stores_before, values_before, keys_before;
      HRESULT hr;

      memset(&in, 0, sizeof(in));
      in.name = f->name;
      in.cs = D3D12_DXIL_CORPUS_CS_EMPTY;
      in.vs = in.ps = in.gs = in.hs = in.ds = -1;
      in.rsig = RSIG_NONE;
      in.topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
      case_fill(&in);
      memset(&session, 0, sizeof(session));
      session.handle = &rt;
      memset(keys, 0, sizeof(keys));
      keys[0].bytes[0] = 0; /* 键由驱动的拼法给出，这里只核对会话里的键数 */
      /* 三种 flags 各自从空会话开始：只按本次要求的类型存值。基线在清空之后取。 */
      d3d12_fake_compiler_rt_reset_cache(&rt);
      stores_before = rt.store_calls;
      values_before = rt.stored_values;
      keys_before = rt.set_keys_calls;
      log_begin();
      hr = rt.compiler.pfnCompilePipelineState(h_compiler, session, f->flags,
                                              &in.args);
      CHECK(hr == S_OK, "the compile succeeds with the requested value type");
      CHECK(rt.set_keys_calls == keys_before + 1,
            "the object value keys are reported for every value type setting");
      if (!f->want_object_code && !f->want_metadata) {
         CHECK(rt.store_calls == stores_before &&
                  rt.stored_values == values_before,
               "no value is stored for a value type this driver does not make");
         CHECK(f->log != NULL && plugin_log_contains(f->log),
               f->flags == D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_NONE
                  ? "NONE writes a line saying that no value type bit is stored"
                  : "the ignored value type bits are named with their values");
         continue;
      }
      CHECK(rt.store_calls == stores_before + 1 &&
               rt.stored_values == values_before + 1,
            "exactly one value is stored for the requested type");
      {
         const struct d3d12_fake_compiler_cache_key *k =
            session_object_key(0);
         struct d3d12_cache_key key;

         memset(&key, 0, sizeof(key));
         CHECK(k != NULL && k->key_size == D3D12_CACHE_KEY_BYTES,
               "the stored value is keyed by one cache key");
         if (k != NULL && k->key_size == D3D12_CACHE_KEY_BYTES) {
            memcpy(key.bytes, k->key, D3D12_CACHE_KEY_BYTES);
            CHECK(session_value_type_present(
                     &key, D3D12DDI_COMPILER_CACHE_VALUE_TYPE_OBJECT_CODE) ==
                     f->want_object_code,
                  "the object code value is stored exactly when it is requested");
            CHECK(session_value_type_present(
                     &key, D3D12DDI_COMPILER_CACHE_VALUE_TYPE_METADATA) ==
                     f->want_metadata,
                  "the metadata value is stored exactly when it is requested");
         }
      }
   }
}

/* ---- 用例：编译失败的输入 ------------------------------------------------ */

static void
case_compile_failure(void)
{
   struct case_input in;
   D3D12DDI_HRTCOMPILERCACHESESSION session;
   unsigned stores_before, keys_before;
   HRESULT hr;

   printf("-- an invalid pipeline state\n");
   /* 结构化 SRV 的语料配空根签名：翻译时 t0 没有根参数覆盖，与
    * d3d12_pipeline_test 的同一例非法管线状态相同。 */
   log_begin();
   memset(&in, 0, sizeof(in));
   in.name = "cs_table_structured with an empty root signature";
   in.cs = D3D12_DXIL_CORPUS_CS_TABLE_STRUCTURED;
   in.vs = in.ps = in.gs = in.hs = in.ds = -1;
   in.rsig = RSIG_NONE;
   in.topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   case_fill(&in);
   memset(&session, 0, sizeof(session));
   session.handle = &rt;
   stores_before = rt.store_calls;
   keys_before = rt.set_keys_calls;
   hr = rt.compiler.pfnCompilePipelineState(
      h_compiler, session,
      D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE |
         D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA,
      &in.args);
   CHECK(hr == E_INVALIDARG, "the plugin returns E_INVALIDARG");
   CHECK(rt.store_calls == stores_before && rt.set_keys_calls == keys_before,
         "nothing is stored and no key is reported");
   CHECK(plugin_log_contains("the pipeline state was not built"),
         "the plugin writes the failure with its return code");
   CHECK(umd_log_contains("no root parameter covers it"),
         "the compile device names the resource that no root parameter covers");
}

/* ---- 用例：状态对象五项 -------------------------------------------------- */

static void
case_state_objects(void)
{
   D3D12DDIARG_CREATE_STATE_OBJECT_0054 so;
   D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 add;
   D3D12DDI_HCOMPILERSTATEOBJECT h_state;
   D3D12DDI_HRTCOMPILERCACHESESSION session;

   printf("-- the five state object entries\n");
   memset(&so, 0, sizeof(so));
   memset(&add, 0, sizeof(add));
   memset(&h_state, 0, sizeof(h_state));
   memset(&session, 0, sizeof(session));
   session.handle = &rt;

   log_begin();
   CHECK(rt.compiler.pfnCalcPrivateStateObjectSize(h_compiler, &so) == 0,
         "pfnCalcPrivateStateObjectSize returns 0");
   CHECK(rt.compiler.pfnCompileCreateStateObject(
            h_compiler, session,
            D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE, &so, h_state) ==
            E_NOTIMPL,
         "pfnCompileCreateStateObject returns E_NOTIMPL");
   CHECK(rt.compiler.pfnCalcPrivateAddToStateObjectSize(h_compiler, &add) == 0,
         "pfnCalcPrivateAddToStateObjectSize returns 0");
   CHECK(rt.compiler.pfnCompileAddToStateObject(
            h_compiler, session,
            D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE, &add,
            h_state) == E_NOTIMPL,
         "pfnCompileAddToStateObject returns E_NOTIMPL");
   rt.compiler.pfnDestroyStateObject(h_compiler, h_state);
   CHECK(plugin_log_contains("pfnCalcPrivateStateObjectSize") &&
            plugin_log_contains("pfnCompileCreateStateObject") &&
            plugin_log_contains("pfnCalcPrivateAddToStateObjectSize") &&
            plugin_log_contains("pfnCompileAddToStateObject"),
         "the four entries write one reason each");
}

/* ---- 用例：缓存回调表未设 ------------------------------------------------ */

static void
case_cache_not_set(void)
{
   D3D12DDI_COMPILER_DDI_FUNCS funcs;
   D3D12DDI_COMPILER_FUNCS compiler;
   D3D12DDIARG_COMPILER_OPEN_DDI open_args;
   D3D12DDI_HCOMPILERDDI h_plugin;
   D3D12DDI_HCOMPILER h;
   D3D12DDI_HRTCOMPILER h_rt;
   D3D12DDI_COMPILER_TARGET target;
   UINT64 versions[2];
   UINT32 count = 2;
   HRESULT hr;

   printf("-- a compiler object without the cache callback table\n");
   memset(&funcs, 0, sizeof(funcs));
   memset(&open_args, 0, sizeof(open_args));
   open_args.hRTCompilerDDI.handle = (void *)0x1357;
   open_args.pDDIFuncs = &funcs;
   log_begin();
   hr = D3D12OpenCompilerDDI(&open_args);
   CHECK(hr == S_OK, "a second plugin object opens");
   if (hr != S_OK)
      return;
   h_plugin = open_args.hCompilerDDI;
   count = 2;
   CHECK(funcs.pfnGetSupportedVersions(h_plugin, &count, versions) == S_OK &&
            count == 1,
         "the second plugin reports one version");
   CHECK(funcs.pfnSetSelectedVersion(h_plugin, versions[0], 0x000c0002ull) ==
            S_OK,
         "a version is selected on the second plugin");
   memset(&compiler, 0, sizeof(compiler));
   CHECK(funcs.pfnFillDDITable(h_plugin, D3D12DDI_COMPILER_TABLE_TYPE_COMPILER,
                               &compiler, sizeof(compiler)) == S_OK,
         "the compiler table is filled on the second plugin");

   target.AdapterFamilyIndex = 0;
   target.ABIVersion = d3d12_asd_abi_version();
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = compiler_mem;
   memset(&h_rt, 0, sizeof(h_rt));
   log_begin();
   hr = compiler.pfnCreateCompiler(h_plugin, &target, NULL, h, h_rt);
   CHECK(hr == E_FAIL, "creating a compiler object fails with E_FAIL");
   CHECK(plugin_log_contains("the cache callback table is not set"),
         "the reason names the missing cache callback table");
   CHECK(compiler.pfnCalcPrivateCompilerSize(h_plugin, &target, NULL) ==
            sizeof(struct d3d12_plugin_compiler),
         "the private size is still the compiler object");
   compiler.pfnDestroyCompiler(h_plugin, h);
   funcs.pfnDestroyCompilerDDI(h_plugin);
}

/* ---- 用例：编译器版本不同 ------------------------------------------------ */

static void
case_compiler_version_mismatch(void)
{
   struct case_input in;
   struct d3d12_fake_compiler_cache_value *v;
   D3D12DDI_HRTCOMPILERCACHESESSION session;
   unsigned mismatched = 0;
   unsigned unused_before;
   unsigned compiles_before;
   unsigned stage_count;
   HRESULT hr;
   bool ok;
   struct driver_objects o;

   printf("-- the compiler version in the stored metadata differs\n");
   /* 先让插件把两条管线状态编一遍，会话里每阶段的键都有两份值。 */
   memset(&session, 0, sizeof(session));
   session.handle = &rt;
   memset(&in, 0, sizeof(in));
   in.name = "cs_empty";
   in.cs = D3D12_DXIL_CORPUS_CS_EMPTY;
   in.vs = in.ps = in.gs = in.hs = in.ds = -1;
   in.rsig = RSIG_NONE;
   in.topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   case_fill(&in);
   log_begin();
   hr = rt.compiler.pfnCompilePipelineState(
      h_compiler, session,
      D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE |
         D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA,
      &in.args);
   CHECK(hr == S_OK && rt.stored_values >= 2,
         "the plugin stores both values for the compute stage");

   memset(&in, 0, sizeof(in));
   in.name = "vertex and fragment";
   in.cs = -1;
   in.vs = D3D12_DXIL_CORPUS_GFX_VS_POSITION;
   in.ps = D3D12_DXIL_CORPUS_GFX_PS_CONSTANT;
   in.gs = in.hs = in.ds = -1;
   in.rsig = RSIG_NONE;
   in.topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   in.render_targets = 1;
   case_fill(&in);
   log_begin();
   hr = rt.compiler.pfnCompilePipelineState(
      h_compiler, session,
      D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE |
         D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA,
      &in.args);
   CHECK(hr == S_OK && rt.stored_values >= 6,
         "the plugin stores both values for each graphics stage");

   /* 会话里每份元数据值的最后 8 字节是编译器版本，改成另一个版本。 */
   for (v = rt.values; v != NULL; v = v->next) {
      if (v->type != D3D12DDI_COMPILER_CACHE_VALUE_TYPE_METADATA ||
          v->value_size != D3D12_CACHE_METADATA_BYTES)
         continue;
      d3d12_cache_write_u64((uint8_t *)v->value + D3D12_CACHE_METADATA_OFF_COMPILER,
                            d3d12_asd_compiler_version() ^ 1ull);
      mismatched++;
   }
   CHECK(mismatched >= 3,
         "the session holds the metadata values of the three stages");

   /* cs_empty：一份值，未命中一次、未用回调一次、仍然编译。 */
   memset(&in, 0, sizeof(in));
   in.name = "cs_empty with another compiler version";
   in.cs = D3D12_DXIL_CORPUS_CS_EMPTY;
   in.vs = in.ps = in.gs = in.hs = in.ds = -1;
   in.rsig = RSIG_NONE;
   in.topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   case_fill(&in);
   stage_count = 1;
   unused_before = unused_calls;
   compiles_before = umd_compiles;
   log_begin();
   ok = driver_build(&ref.dev, &in, false, &o);
   CHECK(ok, "the compute pipeline state still builds");
   CHECK(umd_compiles == compiles_before + 1,
         "the compute pipeline state is compiled again");
   CHECK(unused_calls == unused_before + stage_count,
         "the unused-value callback is called once for the compute stage");
   CHECK(umd_log_contains("the compiler metadata check failed"),
         "the driver names the failed compiler metadata check");
   driver_objects_destroy(&ref.dev, &o);

   /* 顶点加像素：两阶段，未命中两次、未用回调两次。 */
   memset(&in, 0, sizeof(in));
   in.name = "vertex and fragment with another compiler version";
   in.cs = -1;
   in.vs = D3D12_DXIL_CORPUS_GFX_VS_POSITION;
   in.ps = D3D12_DXIL_CORPUS_GFX_PS_CONSTANT;
   in.gs = in.hs = in.ds = -1;
   in.rsig = RSIG_NONE;
   in.topology_type = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   in.render_targets = 1;
   case_fill(&in);
   stage_count = 2;
   unused_before = unused_calls;
   compiles_before = gfx_compiles;
   log_begin();
   ok = driver_build(&ref.dev, &in, true, &o);
   CHECK(ok, "the graphics pipeline state still builds");
   CHECK(gfx_compiles == compiles_before + 1,
         "the graphics pipeline state is compiled again");
   CHECK(unused_calls == unused_before + stage_count,
         "the unused-value callback is called once per graphics stage");
   driver_objects_destroy(&ref.dev, &o);
}

/* ---- main ---------------------------------------------------------------- */

int
main(void)
{
   struct d3d12_caps_switches empty_switches;
   struct d3d12_compile_device *allocator_device = NULL;
   D3D12DDI_COMPILER_TARGET target;
   D3D12DDI_HRTCOMPILER h_rt;
   SIZE_T private_size;
   HRESULT hr;
   bool ok;

   memset(&empty_switches, 0, sizeof(empty_switches));
   d3d12_caps_set_test_switches(&empty_switches);
   d3d12_fake_kmod_init(&fk);
   fk.props = true;

   printf("D12-CACH: compiler plugin and user-mode driver end to end\n");

   /* 用户态驱动一侧没有 VidMm：根签名的静态采样器集合要一块内嵌堆，分配回调与
    * 后端表的内存四项取编译设备那一份（与 d3d12_compile_device_test 的对照基准
    * 同一做法）。这台设备只为分配器而建，拆在用户态设备之后。 */
   hr = d3d12_compile_device_create(NULL, &allocator_device);
   CHECK(hr == S_OK && allocator_device != NULL,
         "a compile device supplies the host allocator for static sampler sets");
   ok = e2e_device_build(&ref, allocator_device != NULL
                                  ? d3d12_compile_device_device(allocator_device)
                                  : NULL);
   CHECK(ok, "the user-mode device builds on the fake kmod device");

   log_begin();
   hr = d3d12_fake_compiler_rt_open(&rt, D3D12OpenCompilerDDI, 0x000c0002ull);
   CHECK(hr == S_OK && rt.hCompilerDDI.pDrvPrivate != NULL,
         "the fake compiler runtime opens the plugin and sets the cache "
         "callbacks");

   private_size = rt.compiler.pfnCalcPrivateCompilerSize(rt.hCompilerDDI, NULL,
                                                        NULL);
   CHECK(private_size == sizeof(struct d3d12_plugin_compiler) &&
            private_size <= sizeof(compiler_mem),
         "the compiler object fits the reported private size");
   target.AdapterFamilyIndex = 0;
   target.ABIVersion = d3d12_asd_abi_version();
   memset(&h_compiler, 0, sizeof(h_compiler));
   h_compiler.pDrvPrivate = compiler_mem;
   memset(&h_rt, 0, sizeof(h_rt));
   hr = rt.compiler.pfnCreateCompiler(rt.hCompilerDDI, &target, NULL, h_compiler,
                                     h_rt);
   CHECK(hr == S_OK, "the compiler object builds its compile device");
   CHECK(plugin_log_contains("compile device") &&
            plugin_log_contains("built on the offline transport"),
         "the compile device is built on the offline transport");

   if (ok && hr == S_OK) {
      e2e_device_enable_cache_0118(&ref);
      case_full_corpus();
      case_input_layout();
      case_plugin_cross_pair();
      case_geometry_then_pair();
      case_depth_bounds_no_pixel();

      d3d12_fake_compiler_rt_reset_cache(&rt);
      case_second_compile();
      d3d12_fake_compiler_rt_reset_cache(&rt);
      case_value_type_flags();
      d3d12_fake_compiler_rt_reset_cache(&rt);
      case_compile_failure();
      case_state_objects();
      d3d12_fake_compiler_rt_reset_cache(&rt);
      case_compiler_version_mismatch();
   }

   log_begin();
   rt.compiler.pfnDestroyCompiler(rt.hCompilerDDI, h_compiler);
   d3d12_fake_compiler_rt_close(&rt);
   case_cache_not_set();
   if (ok)
      e2e_device_destroy(&ref);
   if (allocator_device != NULL)
      d3d12_compile_device_destroy(allocator_device);
   d3d12_caps_set_test_switches(NULL);

   printf("d3d12_plugin_e2e_test: %s (%d checks failed)\n",
          failures == 0 ? "PASS" : "FAIL", failures);
   fflush(stdout);
   return failures == 0 ? 0 : 1;
}
