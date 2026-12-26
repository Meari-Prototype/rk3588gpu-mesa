/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 文档：D12-PVK-DEV、D12-DXIL-HOOK
 *
 * 后端表的着色器一节与图形着色器一节：把 PanVK 一侧的入口交给 D3D12 前端。计算路径
 * 有建布局、拆布局、编译与销毁，图形路径有各段一起编译与一起销毁（顶点
 * 与可选的外壳、域、几何、片元；模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/stage-compile/
 * 与 rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/），另有从缓存读回的着色器取摘要的两项
 * 与取一对图形着色器接口的一项（着色器缓存判两段能否配对）。
 * 建、拆布局两项在主表（d3d12_device_backend.h），其余各项在 shader 子表
 * （d3d12_shader_backend.h 的 struct d3d12_shader_backend），由 d3d12_device_panvk.c
 * 填进 d3d12_device_backend_panvk 与它的 shader 子表。本文件做四件事：
 *
 * - 把前端传来的不透明句柄（SPIR-V 码流、着色器对象）转成 PanVK 的类型，调用
 *   panvk_d3d12_internal_binding_layouts_create 等 PanVK 一侧的入口；
 * - 保存第五步建出的四套绑定布局，供编译入口取用；
 * - 把前端算好的流输出表（d3d12_so_rules.h 的 struct d3d12_so_plan）换成 PanVK
 *   一侧的表，逐字段复制，并核目标枚举的范围；
 * - 把 VkResult 折算成 HRESULT：成功 S_OK，内存不足 E_OUTOFMEMORY，其余 E_FAIL；
 *   两个编译入口另把 VK_ERROR_FEATURE_NOT_PRESENT（码流声明了设备不报告的
 *   SPIR-V 能力）折成 E_NOTIMPL，与前端"本驱动未报的能力"一类拒绝同一返回码。
 *   图形编译另把 D3D12 的拓扑类型、渲染目标格式与采样数换成 Vulkan 枚举。
 *
 * 四套布局由本文件保存，前端不持有句柄：设备对象（d3d12_device.h）不放 PanVK 的
 * 句柄，那一份头要能被不带 PanVK 的构建包含（单测、不带 Vulkan 驱动的档）。布局与
 * 它的登记项一起放在堆上，按设备对象指针查：建设备的第五步建出，拆设备的最前面
 * 收回，编译入口取用。登记表是一张单链表，用一把 SRWLOCK 保护：不同设备的建设备、
 * 编译与拆设备可以并发；同一台设备的这三个动作由运行时的设备生命周期串行化。
 *
 * 具体行为——四套布局的取值、SPIR-V 的检查、越界口径与所有权的转移——都在 PanVK
 * 一侧的 panvk_d3d12_shader.c，本文件不重复实现，不读 PanVK 对象的字段，也不扫描
 * 码流：入口名不在码流里时 PanVK 一侧的 vk_spirv_to_nir 返回空（调试版的中断由
 * skip_os_break_in_debug_build 关掉），编译入口返回 VK_ERROR_UNKNOWN，这里折算成
 * E_FAIL。
 *
 * 本文件与 d3d12_device_panvk.c 编在同一份静态库（src/panfrost/d3d12/meson.build），
 * 只给 D3D12 驱动用。Vulkan 驱动那一档没有调用方，行为不因本文件改变。
 */

/* 后端各项的原型、返回码折算、设备检查、句柄与格式换算，以及 PanVK 一侧的接口头
 * panvk_d3d12.h（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）。定义与原型的签名
 * 不一致时编译失败。 */
#include "d3d12_panvk_backend.h"

#include "d3d12_bind_layout.h"
#include "d3d12_format.h"
#include "d3d12_nir_lower_tiled.h"
#include "d3d12_root_signature.h"

/* 反汇编快照（RK_D3D12_SHADER_ASM，OpenAdapter12 读一次）：两个编译入口按它给
 * PanVK 的 capture_ir 参数。PanVK 一侧不读前端的状态，快照只在这里读。 */
#include "d3d12_shader_comment.h"

/* 流输出表（struct d3d12_so_plan 与 enum d3d12_so_target）：编译入口把前端算好的
 * 表换成 PanVK 一侧的表。规则头是纯函数头，不引 Vulkan 头。 */
#include "d3d12_so_rules.h"

/* 两段着色器的接口（struct d3d12_cache_stage_interface）：规则头只有结构与纯函数，
 * 不引 Vulkan 头。 */
#include "d3d12_cache_rules.h"

/* 读回着色器的摘要与两段的接口只经 panvk_d3d12.h 的
 * panvk_d3d12_internal_shader_summary 取：本文件编在未定义 PAN_ARCH 的那份库里，
 * 不包含 panvk_shader.h 与 panvk_device.h，也不读 PanVK 对象的字段。阶段号与
 * varying 槽号（mesa_shader_stage、gl_varying_slot）取编译器的公共枚举头。 */
#include "compiler/shader_enums.h"
#include "util/format/u_format.h"

#include <assert.h>

#include <stdio.h>
#include <string.h>

/* 一台设备的四套布局与它的登记项。next 串起同一进程里建出的各台设备。布局建在
 * 内部逻辑设备上，因此登记项只在逻辑设备拆掉之前存在。 */
struct d3d12_panvk_layouts_entry {
   struct d3d12_device *dev;
   struct d3d12_panvk_layouts_entry *next;
   struct panvk_d3d12_binding_layouts layouts;
};

static SRWLOCK d3d12_panvk_layouts_lock = SRWLOCK_INIT;
static struct d3d12_panvk_layouts_entry *d3d12_panvk_layouts;

/* 取一台设备的四套布局。声明在 d3d12_panvk_layouts.h。编译入口与外部描述符集
 * 都用它。找到时把四个句柄复制出来，调用方拿到副本之后不再持锁：编译期间别的
 * 设备可以仍然建设备或拆设备。同一台设备的拆设备由运行时排在这之后，副本与
 * 登记项里的是同一批句柄。dev 或 out 为空，或找不到时回假，不写 out。 */
bool
d3d12_panvk_layouts_get(struct d3d12_device *dev,
                        struct panvk_d3d12_binding_layouts *out)
{
   struct d3d12_panvk_layouts_entry *entry;
   bool found = false;

   if (dev == NULL || out == NULL)
      return false;

   AcquireSRWLockExclusive(&d3d12_panvk_layouts_lock);
   for (entry = d3d12_panvk_layouts; entry != NULL; entry = entry->next) {
      if (entry->dev == dev) {
         *out = entry->layouts;
         found = true;
         break;
      }
   }
   ReleaseSRWLockExclusive(&d3d12_panvk_layouts_lock);
   return found;
}

/* 第 3 套的绑定号就是静态采样器在根签名里的序号，绑定个数必须等于根签名的
 * 静态采样器上限：两处的宏分属 PanVK 一侧与前端，在这里核对。 */
static_assert(PANVK_D3D12_STATIC_SAMPLER_BINDINGS ==
                 D3D12_RSIG_MAX_STATIC_SAMPLERS,
              "static sampler set bindings equal the root signature limit");

/* 第 0、1 套的描述符个数就是着色器可见堆的上限：PanVK 一侧建布局用
 * PANVK_D3D12_MAX_SHADER_VISIBLE_*（panvk_d3d12.h），前端建描述符堆与回答能力
 * 1082 用 D3D12_BIND_MAX_SHADER_VISIBLE_*（d3d12_bind_layout.h）。两侧不共用头文件，
 * 相等在这里核对。 */
static_assert(PANVK_D3D12_MAX_SHADER_VISIBLE_VIEWS ==
                 D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS,
              "PanVK heap set view count equals the shader visible view limit");
static_assert(PANVK_D3D12_MAX_SHADER_VISIBLE_SAMPLERS ==
                 D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS,
              "PanVK sampler set count equals the shader visible sampler limit");

/* 流输出表的目标枚举：前端的 enum d3d12_so_target 与 PanVK 一侧的
 * enum panvk_d3d12_xfb_target 逐项相等，转接按原值复制。两侧不共用头文件（前端
 * 不引 PanVK 的内部头），相等在这里核对。最后一项还要是 6：下面的转换按它判表项
 * 的目标是否越界，两侧的范围同为 0～6。 */
static_assert((int)D3D12_SO_TARGET_GENERIC ==
                 (int)PANVK_D3D12_XFB_TARGET_GENERIC,
              "stream output target generic matches PanVK");
static_assert((int)D3D12_SO_TARGET_POSITION ==
                 (int)PANVK_D3D12_XFB_TARGET_POSITION,
              "stream output target position matches PanVK");
static_assert((int)D3D12_SO_TARGET_CLIP_DISTANCE ==
                 (int)PANVK_D3D12_XFB_TARGET_CLIP_DISTANCE,
              "stream output target clip distance matches PanVK");
static_assert((int)D3D12_SO_TARGET_CULL_DISTANCE ==
                 (int)PANVK_D3D12_XFB_TARGET_CULL_DISTANCE,
              "stream output target cull distance matches PanVK");
static_assert((int)D3D12_SO_TARGET_LAYER == (int)PANVK_D3D12_XFB_TARGET_LAYER,
              "stream output target layer matches PanVK");
static_assert((int)D3D12_SO_TARGET_VIEWPORT ==
                 (int)PANVK_D3D12_XFB_TARGET_VIEWPORT,
              "stream output target viewport matches PanVK");
static_assert((int)D3D12_SO_TARGET_PRIMITIVE_ID ==
                 (int)PANVK_D3D12_XFB_TARGET_PRIMITIVE_ID,
              "stream output target primitive id matches PanVK");
static_assert(D3D12_SO_TARGET_PRIMITIVE_ID == 6u &&
                 PANVK_D3D12_XFB_TARGET_PRIMITIVE_ID == 6u,
              "the stream output target range is 0 to 6");

/* 平铺资源层级 2 的降级（d3d12_nir_lower_tiled.h）建辅助数组 SSBO 的描述符时写的
 * 描述符类型：降级一侧不包含 Vulkan 头，取值在这里与 Vulkan 的枚举核对。降级函数
 * 的签名由 panvk_d3d12_nir_lower_fn 在登记处按类型核对。 */
static_assert(D3D12_TILED_AUX_DESC_TYPE ==
                 (unsigned)VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
              "the auxiliary array is a storage buffer descriptor");

/* 两个编译入口的返回码：码流声明了设备不报告的 SPIR-V 能力时 PanVK 一侧回
 * VK_ERROR_FEATURE_NOT_PRESENT，折成 E_NOTIMPL；其余按 d3d12_panvk_hr。 */
static HRESULT
d3d12_panvk_compile_hr(VkResult result)
{
   return result == VK_ERROR_FEATURE_NOT_PRESENT ? E_NOTIMPL
                                                 : d3d12_panvk_hr(result);
}

HRESULT
d3d12_panvk_binding_layouts_create(struct d3d12_device *dev)
{
   struct d3d12_panvk_layouts_entry *entry;
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   entry = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*entry));
   if (entry == NULL) {
      d3d12_log_error("pfnCreateDevice: out of memory for the internal binding "
                      "layouts entry (%llu bytes), return E_OUTOFMEMORY "
                      "(0x8007000e)",
                      (unsigned long long)sizeof(*entry));
      return E_OUTOFMEMORY;
   }
   entry->dev = dev;

   /* 登记之前先建布局。建不成时 PanVK 一侧已经按相反次序收回它建出的套，并写出
    * 原因（套号、类型与个数）；这里补设备对象与返回值，再放掉登记项。 */
   result = panvk_d3d12_internal_binding_layouts_create(dev->logical_device,
                                                        &entry->layouts);
   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnCreateDevice: cannot create the %u internal "
                      "binding layouts on the internal PanVK device, "
                      "device %p, VkResult %d",
                      (unsigned)PANVK_D3D12_BINDING_LAYOUT_COUNT, (void *)dev,
                      (int)result);
      HeapFree(GetProcessHeap(), 0, entry);
      return d3d12_panvk_hr(result);
   }

   /* 声明前端做平铺资源层级 2 的着色器降级：这台设备的两个编译入口因此放行
    * SparseResidency 与 MinLod 并调用降级。登记表在 PanVK 一侧，撤销在拆布局一步
    * （d3d12_panvk_binding_layouts_destroy，拆逻辑设备之前）。登记失败时 PanVK 一侧
    * 已写原因，这里补设备对象，收回布局与登记项。 */
   result = panvk_d3d12_shader_nir_lowering_register(dev->logical_device,
                                                     d3d12_nir_lower_tiled);
   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnCreateDevice: cannot register the tiled resources "
                      "shader lowering on the internal PanVK device, device %p, "
                      "VkResult %d",
                      (void *)dev, (int)result);
      panvk_d3d12_internal_binding_layouts_destroy(dev->logical_device,
                                                   &entry->layouts);
      HeapFree(GetProcessHeap(), 0, entry);
      return d3d12_panvk_hr(result);
   }

   AcquireSRWLockExclusive(&d3d12_panvk_layouts_lock);
   entry->next = d3d12_panvk_layouts;
   d3d12_panvk_layouts = entry;
   ReleaseSRWLockExclusive(&d3d12_panvk_layouts_lock);

   d3d12_log("pfnCreateDevice: internal binding layouts created on device %p: "
             "%u descriptor set layouts (heap %u variable descriptors, "
             "samplers %u, offset buffer 1, static samplers %u)",
             (void *)dev, (unsigned)PANVK_D3D12_BINDING_LAYOUT_COUNT,
             D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS,
             D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS,
             (unsigned)PANVK_D3D12_STATIC_SAMPLER_BINDINGS);
   return S_OK;
}

void
d3d12_panvk_binding_layouts_destroy(struct d3d12_device *dev)
{
   struct d3d12_panvk_layouts_entry **link;
   struct d3d12_panvk_layouts_entry *entry = NULL;

   if (dev == NULL)
      return;

   AcquireSRWLockExclusive(&d3d12_panvk_layouts_lock);
   for (link = &d3d12_panvk_layouts; *link != NULL; link = &(*link)->next) {
      if ((*link)->dev == dev) {
         entry = *link;
         *link = entry->next;
         break;
      }
   }
   ReleaseSRWLockExclusive(&d3d12_panvk_layouts_lock);

   /* 没建过时什么也不做：失败路径上拆设备会无条件调本入口。 */
   if (entry == NULL)
      return;

   /* 降级回调的登记与布局同建同拆：拆逻辑设备之前撤销，PanVK 一侧的登记表不留
    * 指向已拆设备的项。 */
   panvk_d3d12_shader_nir_lowering_unregister(dev->logical_device);

   panvk_d3d12_internal_binding_layouts_destroy(dev->logical_device,
                                                &entry->layouts);
   HeapFree(GetProcessHeap(), 0, entry);
}

HRESULT
d3d12_panvk_shader_compile(struct d3d12_device *dev, const void *spirv,
                           size_t spirv_size, const char *entry_point,
                           uint32_t push_constant_size, void **out_shader,
                           struct d3d12_device_shader_info *out_info)
{
   struct panvk_d3d12_binding_layouts layouts;
   struct panvk_d3d12_shader_info info;
   struct panvk_shader *shader = NULL;
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (!d3d12_panvk_layouts_get(dev, &layouts)) {
      D3D12_LOG_ONCE("no binding layouts",
                     "%s: the %u internal binding layouts are not built on "
                     "device %p, return E_FAIL (0x80004005)",
                     __func__, (unsigned)PANVK_D3D12_BINDING_LAYOUT_COUNT,
                     (void *)dev);
      return E_FAIL;
   }

   memset(&info, 0, sizeof(info));
   /* 阶段固定为计算：这一档只建计算着色器（模块文档 compute-pso/）。四套布局只读，
    * 编译成功之后调用方即可释放 SPIR-V 码流。要不要留反汇编按前端的快照给
    * （着色器注释，模块文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/）。 */
   result = panvk_d3d12_internal_shader_compile(
      dev->logical_device, VK_SHADER_STAGE_COMPUTE_BIT, spirv, spirv_size,
      entry_point, &layouts, push_constant_size,
      d3d12_shader_comment_asm_capture_enabled(), &shader, &info);
   if (result != VK_SUCCESS)
      return d3d12_panvk_compile_hr(result);

   if (out_shader != NULL)
      *out_shader = shader;
   if (out_info != NULL) {
      *out_info = (struct d3d12_device_shader_info){
         .binary_size = info.binary_size,
         .workgroup_x = info.workgroup_x,
         .workgroup_y = info.workgroup_y,
         .workgroup_z = info.workgroup_z,
         .shared_size = info.shared_size,
      };
   }
   return S_OK;
}

void
d3d12_panvk_shader_destroy(struct d3d12_device *dev, void *shader)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return;

   panvk_d3d12_internal_shader_destroy(dev->logical_device,
                                       (struct panvk_shader *)shader);
}

/* ---- 着色器序列化两项 ------------------------------------------------------
 *
 * 着色器缓存与管线库（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/ 与
 * rk3588gpu-win/docs/d3d12/cache/pipeline-library/）存与取的字节：把前端的不透明
 * 着色器指针换成 PanVK 的类型，转给 panvk_d3d12.h 着色器缓存一节的两个入口，
 * VkResult 经 d3d12_panvk_hr 折算。PanVK 一侧失败时不打印，原因由前端的调用方按
 * 自己的对象与字段写（只有设备检查这一类由本文件写）。
 */

HRESULT
d3d12_panvk_shader_serialize(struct d3d12_device *dev, void *shader,
                             struct blob *out)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_shader_serialize(
      dev->logical_device, (struct panvk_shader *)shader, out));
}

HRESULT
d3d12_panvk_shader_deserialize(struct d3d12_device *dev, const void *data,
                               size_t size, void **out_shader)
{
   struct panvk_shader *shader = NULL;
   VkResult result;

   if (out_shader != NULL)
      *out_shader = NULL;
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* out_shader 为空时照样交空给 PanVK，由它按参数不合法拒绝，不建出没人收的
    * 对象。 */
   result = panvk_d3d12_shader_deserialize(dev->logical_device, data, size,
                                           out_shader != NULL ? &shader : NULL);
   if (out_shader != NULL && result == VK_SUCCESS)
      *out_shader = shader;
   return d3d12_panvk_hr(result);
}

/* ---- 图形着色器两项 --------------------------------------------------------
 *
 * 各段一起编译（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/stage-compile/ 与
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）。与计算路径共用四套内部绑定布局与
 * 同一套返回码折算；后面的换算把 D3D12 的取值换成 PanVK 编译入口收的 Vulkan
 * 枚举：拓扑类型在这里换，渲染目标格式与采样数经 d3d12_panvk_backend.h 的
 * d3d12_panvk_rtv_vk_format 与 d3d12_panvk_sample_count（设图形状态一项用同样
 * 两个函数）。空附件（UNKNOWN）换成 VK_FORMAT_UNDEFINED 交给编译入口。
 */

/* 拓扑类型换成 Vulkan 拓扑，照 vkd3d-proton 的 vk_topology_from_d3d12_topology_type
 * （libs/vkd3d/state.c）取列表形式。补丁（4）换成 VK_PRIMITIVE_TOPOLOGY_PATCH_
 * LIST：PanVK 的编译入口只在编译状态带外壳与域两段时接受它，两段为空时按非法值
 * 写原因拒绝；表外取值换成 VK_PRIMITIVE_TOPOLOGY_MAX_ENUM，PanVK 一侧按这个值
 * 写原因拒绝，不静默换成别的拓扑（图形管线状态的校验已先把表外的类型挡下，
 * 正常路径上收不到）。拓扑类型没有带邻接的一类：带邻接的拓扑是绘制时的动态
 * 状态，按类型配 LINE 或 TRIANGLE（d3d12_draw_rules.h）。0（未指定）换成三角形列表，与图形管线状态把 0 按三角形
 * 处理的口径一致；拓扑不改变编出的二进制，这一项只进合法性检查。 */
static VkPrimitiveTopology
d3d12_panvk_gfx_topology(uint32_t topology_type)
{
   switch (topology_type) {
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT:
      return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE:
      return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED:
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE:
      return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH:
      return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
   default:
      return VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
   }
}

/* 把前端算好的流输出表换成 PanVK 一侧的表，逐字段复制。表项数超过 PanVK 一侧的
 * 上限、某个表项的目标越出 enum d3d12_so_target 的范围（0～6）时写一行原因（对象是
 * 表项号，字段是 target、buffer、stream 与 offset，取值是目标的原值）并回假，调用
 * 方返回 E_INVALIDARG。其余字段（缓冲槽、流号、位置号或裁剪剔除的下标、分量段与
 * 偏移）按前端算好的值原样复制：规则头在算表时已判过这些字段的范围，这里只按两个
 * 结构的字段一一对应搬运。dst 由调用方提供，只在这一次编译期间使用。 */
static bool
d3d12_panvk_gfx_xfb_plan(struct panvk_d3d12_xfb_plan *dst,
                         const struct d3d12_so_plan *so)
{
   uint32_t i;

   if (so->count > PANVK_D3D12_XFB_MAX_ITEMS) {
      D3D12_LOG_ONCE("graphics xfb plan entries",
                     "%s: the stream output plan has %u entries, the PanVK "
                     "plan holds at most %u, return E_INVALIDARG (0x80070057)",
                     __func__, so->count,
                     (uint32_t)PANVK_D3D12_XFB_MAX_ITEMS);
      return false;
   }

   memset(dst, 0, sizeof(*dst));
   dst->count = so->count;
   for (i = 0; i < so->count; i++) {
      const struct d3d12_so_plan_item *src = &so->items[i];
      struct panvk_d3d12_xfb_item *item = &dst->items[i];
      const uint32_t target = (uint32_t)src->target;

      if (target > (uint32_t)D3D12_SO_TARGET_PRIMITIVE_ID) {
         D3D12_LOG_ONCE("graphics xfb plan target",
                        "%s: stream output plan item %u (buffer %u, stream %u, "
                        "offset %u) has target %u, the range is 0 to %u, return "
                        "E_INVALIDARG (0x80070057)",
                        __func__, i, (unsigned)src->buffer,
                        (unsigned)src->stream, src->offset, target,
                        (uint32_t)D3D12_SO_TARGET_PRIMITIVE_ID);
         return false;
      }

      item->offset = src->offset;
      item->index = src->index;
      item->buffer = src->buffer;
      item->stream = src->stream;
      item->target = (enum panvk_d3d12_xfb_target)target;
      item->first_component = src->first_component;
      item->count = src->count;
   }
   memcpy(dst->strides, so->strides, sizeof(dst->strides));
   dst->clip_count = so->clip_count;
   dst->cull_count = so->cull_count;
   return true;
}

HRESULT
d3d12_panvk_gfx_shader_compile(struct d3d12_device *dev,
                               const void *vertex_spirv,
                               size_t vertex_spirv_size,
                               const char *vertex_entry_point,
                               const void *task_spirv, size_t task_spirv_size,
                               const char *task_entry_point,
                               const void *mesh_spirv, size_t mesh_spirv_size,
                               const char *mesh_entry_point,
                               const void *hull_spirv, size_t hull_spirv_size,
                               const char *hull_entry_point,
                               const void *domain_spirv,
                               size_t domain_spirv_size,
                               const char *domain_entry_point,
                               const void *geometry_spirv,
                               size_t geometry_spirv_size,
                               const char *geometry_entry_point,
                               const void *fragment_spirv,
                               size_t fragment_spirv_size,
                               const char *fragment_entry_point,
                               uint32_t push_constant_size,
                               uint32_t topology_type,
                               uint32_t geometry_patch_vertices,
                               const uint32_t *render_target_formats,
                               uint32_t render_target_count,
                               uint32_t sample_count,
                               uint32_t forced_sample_count,
                               bool alpha_to_coverage_enable,
                               bool wireframe,
                               const struct d3d12_so_plan *so,
                               const struct d3d12_gfx_view_instancing *vi,
                               bool depth_bounds, bool depth_write_enable,
                               uint32_t depth_format,
                               const struct panvk_d3d12_gfx_primitive_input *
                                  primitive_inputs,
                               uint32_t primitive_input_count,
                               void **out_vertex_shader,
                               void **out_task_shader,
                               void **out_mesh_shader,
                               void **out_hull_shader,
                               void **out_domain_shader,
                               void **out_geometry_shader,
                               void **out_fragment_shader,
                               struct d3d12_device_gfx_shader_info *out_info)
{
   struct panvk_d3d12_binding_layouts layouts;
   struct panvk_d3d12_gfx_state state;
   struct panvk_d3d12_gfx_shader_info info;
   struct panvk_d3d12_xfb_plan xfb_plan;
   const struct panvk_d3d12_xfb_plan *xfb = NULL;
   /* 视图实例化的两张表走特化常量：常量的取值与映射表都放栈上，PanVK 一侧只
    * 在编译调用期间读它们。掩码为 0 时不交特化信息。 */
   struct d3d12_panvk_vinst_values {
      uint32_t view_index_to_view_id;
      uint32_t view_id_to_viewport;
   } vinst_values;
   VkSpecializationMapEntry vinst_entries[2];
   VkSpecializationInfo vinst_spec;
   const VkSpecializationInfo *spec_info = NULL;
   uint32_t view_mask = 0;
   struct panvk_shader *vertex_shader = NULL;
   struct panvk_shader *task_shader = NULL;
   struct panvk_shader *mesh_shader = NULL;
   struct panvk_shader *hull_shader = NULL;
   struct panvk_shader *domain_shader = NULL;
   struct panvk_shader *geometry_shader = NULL;
   struct panvk_shader *fragment_shader = NULL;
   VkResult result;
   uint32_t i;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* 顶点管线与网格管线互斥：顶点段与网格段恰好给出一个，各自的三项同时给出
    * 或同时为空。都不给或都给时写出四组指针的取值，返回 E_FAIL。 */
   if ((vertex_spirv == NULL) == (mesh_spirv == NULL) ||
       (vertex_spirv != NULL && vertex_entry_point == NULL) ||
       (mesh_spirv != NULL && mesh_entry_point == NULL)) {
      D3D12_LOG_ONCE("graphics vertex or mesh stream",
                     "%s: cannot compile the graphics pipeline: vertex SPIR-V "
                     "is %p with entry point %p, mesh SPIR-V is %p with entry "
                     "point %p; a vertex pipeline needs the vertex stream and a "
                     "mesh pipeline the mesh stream, exactly one of the two, "
                     "return E_FAIL (0x80004005)",
                     __func__, vertex_spirv, (const void *)vertex_entry_point,
                     mesh_spirv, (const void *)mesh_entry_point);
      return E_FAIL;
   }
   if (!d3d12_panvk_layouts_get(dev, &layouts)) {
      D3D12_LOG_ONCE("no binding layouts",
                     "%s: the %u internal binding layouts are not built on "
                     "device %p, return E_FAIL (0x80004005)",
                     __func__, (unsigned)PANVK_D3D12_BINDING_LAYOUT_COUNT,
                     (void *)dev);
      return E_FAIL;
   }

   if (render_target_count > PANVK_D3D12_GFX_RENDER_TARGET_COUNT) {
      D3D12_LOG_ONCE("graphics render targets",
                     "%s: render_target_count=%u exceeds %u, return E_FAIL "
                     "(0x80004005)",
                     __func__, render_target_count,
                     (uint32_t)PANVK_D3D12_GFX_RENDER_TARGET_COUNT);
      return E_FAIL;
   }

   /* 编译的状态子集：拓扑、渲染目标格式、采样数、强制采样数、alpha 转覆盖与填充
    * 模式。渲染通道的视图掩码由调用参数另交（没有视图实例化时为 0），片元阶段的
    * sample shading 由 PanVK 一侧按零值构造。 */
   memset(&state, 0, sizeof(state));
   state.topology = d3d12_panvk_gfx_topology(topology_type);
   /* 未细分的补丁作几何段输入：控制点数交编译入口，由它把几何段的 NIR 改成补丁
    * 输入（翻译库不写补丁输入的执行模式）。 */
   state.geometry_input_patch_vertices = geometry_patch_vertices;
   state.render_target_count = render_target_count;
   for (i = 0; i < render_target_count; i++)
      state.render_target_formats[i] =
         d3d12_panvk_rtv_vk_format(render_target_formats[i]);
   state.rasterization_samples = d3d12_panvk_sample_count(sample_count);
   state.alpha_to_coverage_enable = alpha_to_coverage_enable;
   state.wireframe = wireframe;
   /* 强制采样数（前端按 d3d12_fsc_rules.h 的规则定下，只收 0、1、4、8、16）：PanVK
    * 的编译入口在它大于 1 且有一个以上非空颜色渲染目标时把片元段的覆盖掩码加宽到
    * 全部采样（单采样渲染目标只在覆盖掩码的第 0 号采样位被置上时写入），取值 0 与 1
    * 时编出的程序不变。 */
   state.forced_sample_count = forced_sample_count;
   /* 深度范围测试的三项：是否打开（且 DSVFormat 不是 UNKNOWN）、深度写是否打开、
    * DSV 的 D3D12 格式号。后端按它们给片元段加序言或补一份空片元着色器；三者
    * 为假与 0 时编译路径与没有它们时逐条相同。 */
   state.depth_bounds = depth_bounds;
   state.depth_write_enable = depth_write_enable;
   state.depth_format = depth_format;
   /* 换算不出的两项交给编译入口按非法值拒绝；这里先写出 D3D12 的原值，编译入口
    * 的原因行只看得到换算后的 Vulkan 值。去重键带上原值：每个原值各写一行，
    * 先出现的取值不会挡住后出现的另一个取值（日志模块复制键的内容）。 */
   if (state.topology == VK_PRIMITIVE_TOPOLOGY_MAX_ENUM) {
      char key[48];

      snprintf(key, sizeof(key), "graphics topology %u", topology_type);
      D3D12_LOG_ONCE(key,
                     "%s: PrimitiveTopologyType=%u has no Vulkan topology "
                     "(patch or outside D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE), the "
                     "compile entry rejects it",
                     __func__, topology_type);
   }
   if (state.rasterization_samples == 0) {
      char key[48];

      snprintf(key, sizeof(key), "graphics samples %u", sample_count);
      D3D12_LOG_ONCE(key,
                     "%s: SampleDesc.Count=%u is not 1, 2, 4, 8 or 16, the "
                     "compile entry rejects it",
                     __func__, sample_count);
   }

   memset(&info, 0, sizeof(info));
   /* 流输出表由建管线状态的一侧按声明与源阶段的签名填好交来；空表与空的指针都
    * 表示这条管线没有流输出，编译路径与没有这个参数时逐条相同。表非空时先在
    * 前端一侧核目标枚举的范围，再换成 PanVK 一侧的表。 */
   if (so != NULL && so->count > 0) {
      if (!d3d12_panvk_gfx_xfb_plan(&xfb_plan, so))
         return E_INVALIDARG;
      xfb = &xfb_plan;
   }
   /* 视图实例化：把两张表填成特化常量，视图掩码与渲染通道、图形状态两处的掩码
    * 相同（逐视图展开的一份为 0，单视图编译）。没有视口表（viewport_output 为假）
    * 时不加号 2 那一条，翻译库按 UINT32_MAX 不写视口号。逐视图展开的一份另交层号，
    * 编译入口让最后一个光栅化前的阶段写它。 */
   if (vi != NULL) {
      view_mask = vi->view_mask;
      state.layer = vi->layer;
      vinst_values.view_index_to_view_id = vi->view_index_to_view_id;
      vinst_values.view_id_to_viewport = vi->view_id_to_viewport;
      vinst_entries[0] = (VkSpecializationMapEntry){
         .constantID = D3D12_VINST_SPEC_ID_VIEW_INDEX_TO_VIEW_ID,
         .offset = offsetof(struct d3d12_panvk_vinst_values,
                            view_index_to_view_id),
         .size = sizeof(vinst_values.view_index_to_view_id),
      };
      vinst_entries[1] = (VkSpecializationMapEntry){
         .constantID = D3D12_VINST_SPEC_ID_VIEW_ID_TO_VIEWPORT,
         .offset = offsetof(struct d3d12_panvk_vinst_values,
                            view_id_to_viewport),
         .size = sizeof(vinst_values.view_id_to_viewport),
      };
      vinst_spec = (VkSpecializationInfo){
         .mapEntryCount = vi->viewport_output ? 2u : 1u,
         .pMapEntries = vinst_entries,
         .dataSize = sizeof(vinst_values),
         .pData = &vinst_values,
      };
      spec_info = &vinst_spec;
   }

   /* 视图掩码与特化信息由视图实例化那一侧交：没有视图实例化时取 0 与空。要不要
    * 留反汇编按前端的快照给，与计算一项相同。 */
   result = panvk_d3d12_internal_gfx_shader_compile(
      dev->logical_device, vertex_spirv, vertex_spirv_size, vertex_entry_point,
      task_spirv, task_spirv_size, task_entry_point, mesh_spirv,
      mesh_spirv_size, mesh_entry_point, hull_spirv, hull_spirv_size,
      hull_entry_point, domain_spirv, domain_spirv_size, domain_entry_point,
      geometry_spirv, geometry_spirv_size, geometry_entry_point, fragment_spirv,
      fragment_spirv_size, fragment_entry_point, &layouts, push_constant_size,
      &state, xfb, view_mask, primitive_inputs, primitive_input_count, spec_info,
      d3d12_shader_comment_asm_capture_enabled(), &vertex_shader, &task_shader,
      &mesh_shader, &hull_shader, &domain_shader, &geometry_shader,
      &fragment_shader, &info);
   if (result != VK_SUCCESS)
      return d3d12_panvk_compile_hr(result);

   if (out_vertex_shader != NULL)
      *out_vertex_shader = vertex_shader;
   if (out_task_shader != NULL)
      *out_task_shader = task_shader;
   if (out_mesh_shader != NULL)
      *out_mesh_shader = mesh_shader;
   if (out_hull_shader != NULL)
      *out_hull_shader = hull_shader;
   if (out_domain_shader != NULL)
      *out_domain_shader = domain_shader;
   if (out_geometry_shader != NULL)
      *out_geometry_shader = geometry_shader;
   if (out_fragment_shader != NULL)
      *out_fragment_shader = fragment_shader;
   if (out_info != NULL) {
      *out_info = (struct d3d12_device_gfx_shader_info){
         .vertex_binary_size = info.vertex_binary_size,
         .fragment_binary_size = info.fragment_binary_size,
         .vertex_shared_size = info.vertex_shared_size,
         .fragment_shared_size = info.fragment_shared_size,
         .stage_mask = info.stage_mask,
         .has_fragment = info.has_fragment,
         .vertex_writes_point_size = info.vertex_writes_point_size,
         .vertex_writes_memory = info.vertex_writes_memory,
         .vertex_software_variant = info.vertex_software_variant,
         .vertex_stores_and_atomics = info.vertex_stores_and_atomics,
         .fragment_writes_depth = info.fragment_writes_depth,
         .fragment_writes_stencil = info.fragment_writes_stencil,
         .fragment_writes_coverage = info.fragment_writes_coverage,
         .fragment_sample_shading = info.fragment_sample_shading,
         .fragment_early_fragment_tests = info.fragment_early_fragment_tests,
         .fragment_early_fragment_tests_dropped =
            info.fragment_early_fragment_tests_dropped,
         .fragment_writes_memory = info.fragment_writes_memory,
      };
   }
   return S_OK;
}

void
d3d12_panvk_gfx_shader_destroy(struct d3d12_device *dev, void *vertex_shader,
                               void *task_shader, void *mesh_shader,
                               void *hull_shader, void *domain_shader,
                               void *geometry_shader, void *fragment_shader)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return;

   panvk_d3d12_internal_gfx_shader_destroy(
      dev->logical_device, (struct panvk_shader *)vertex_shader,
      (struct panvk_shader *)task_shader, (struct panvk_shader *)mesh_shader,
      (struct panvk_shader *)hull_shader, (struct panvk_shader *)domain_shader,
      (struct panvk_shader *)geometry_shader,
      (struct panvk_shader *)fragment_shader);
}

/* ---- 读回着色器的摘要 --------------------------------------
 *
 * 缓存命中时前端拿到的是反序列化交回的 PanVK 着色器对象（d3d12_shader_cache.c
 * 经 panvk_d3d12_internal_shader_deserialize）。编译摘要的两处来源在序列化时都
 * 写了进去：变体的 bin_size 与 info（pan_shader_info），计算变体的 cs.local_size，
 * 读回时逐项写回（panvk_vX_shader.c 的 panvk_deserialize_shader_variant）。因此
 * 下面两项按编译入口（d3d12_panvk_shader_compile 与
 * d3d12_panvk_gfx_shader_compile）的同一读法取同一份摘要，不另存副本。字段一律经
 * panvk_d3d12_internal_shader_summary（panvk_d3d12.h）取：它在 PanVK 一侧按编译入口
 * 的同一读法（硬件变体、计算阶段的唯一变体、顶点段的软件变体）复制。
 *
 * 图形一项的 vertex_stores_and_atomics 不在着色器里：编译入口取的是编译所用设备
 * 的启用特性。读回时 PanVK 已按编译环境核对过每一项启用特性（
 * panvk_deserialize_shader 的 panvk_shader_compile_env_first_diff），与这台设备
 * 不同即返回 VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT，因此命中时读设备当前的取值
 * （panvk_d3d12_internal_vertex_stores_and_atomics）与编译那一刻相同。
 */

HRESULT
d3d12_panvk_shader_cache_info(struct d3d12_device *dev, void *shader,
                              struct d3d12_device_shader_info *out_info)
{
   struct panvk_d3d12_shader_summary summary;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (shader == NULL || out_info == NULL) {
      D3D12_LOG_ONCE("cached shader summary arguments",
                     "%s: cannot read the cached shader summary: shader is %p, "
                     "out_info is %p, both are required, return E_FAIL "
                     "(0x80004005)",
                     __func__, shader, (void *)out_info);
      return E_FAIL;
   }
   panvk_d3d12_internal_shader_summary(shader, &summary);
   if (summary.stage != MESA_SHADER_COMPUTE) {
      D3D12_LOG_ONCE("cached shader summary stage",
                     "%s: cannot read the cached shader summary: the object "
                     "%p has stage %u, a compute shader is required, return E_FAIL "
                     "(0x80004005)",
                     __func__, shader, (unsigned)summary.stage);
      return E_FAIL;
   }

   *out_info = (struct d3d12_device_shader_info){
      .binary_size = summary.binary_size,
      .workgroup_x = summary.workgroup_x,
      .workgroup_y = summary.workgroup_y,
      .workgroup_z = summary.workgroup_z,
      .shared_size = summary.shared_size,
   };
   return S_OK;
}

HRESULT
d3d12_panvk_gfx_shader_cache_info(
   struct d3d12_device *dev, void *vertex_shader, void *task_shader,
   void *mesh_shader, void *hull_shader, void *domain_shader,
   void *geometry_shader, void *fragment_shader,
   struct d3d12_device_gfx_shader_info *out_info)
{
   void *vertex = vertex_shader;
   void *task = task_shader;
   void *mesh = mesh_shader;
   void *hull = hull_shader;
   void *domain = domain_shader;
   void *geometry = geometry_shader;
   void *fragment = fragment_shader;
   /* 顶点段与片元段的摘要（硬件变体的各项与顶点段的软件变体）；没有那一段时整份
    * 为 0，下面的取值按编译入口的写法全为 0 与假。 */
   struct panvk_d3d12_shader_summary vertex_summary;
   struct panvk_d3d12_shader_summary fragment_summary;
   struct panvk_d3d12_shader_summary summary;
   /* 读回入口按七个对象的位置写原因（第几个对象、期望与实际的阶段）。阶段次序
    * 与 backend 表的同名项一致：顶点、任务、网格、外壳、域、几何、片元。 */
   struct {
      const char *name;
      void *shader;
      mesa_shader_stage stage;
   } objects[] = {
      { "vertex", NULL, MESA_SHADER_VERTEX },
      { "task", NULL, MESA_SHADER_TASK },
      { "mesh", NULL, MESA_SHADER_MESH },
      { "hull", NULL, MESA_SHADER_TESS_CTRL },
      { "domain", NULL, MESA_SHADER_TESS_EVAL },
      { "geometry", NULL, MESA_SHADER_GEOMETRY },
      { "fragment", NULL, MESA_SHADER_FRAGMENT },
   };
   unsigned i;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (out_info == NULL) {
      D3D12_LOG_ONCE("cached graphics summary arguments",
                     "%s: cannot read the cached graphics summary: vertex "
                     "shader is %p, mesh shader is %p, out_info is %p, return "
                     "E_FAIL (0x80004005)",
                     __func__, vertex_shader, mesh_shader, (void *)out_info);
      return E_FAIL;
   }
   /* 放大段只与网格段同在：只给放大段的多段条目不存在，按参数不符处理。 */
   if (task != NULL && mesh == NULL) {
      D3D12_LOG_ONCE("cached graphics summary task without mesh",
                     "%s: cannot read the cached graphics summary: task shader "
                     "is %p and mesh shader is %p, the task stage exists only "
                     "with the mesh stage, return E_FAIL (0x80004005)",
                     __func__, task_shader, mesh_shader);
      return E_FAIL;
   }
   /* 顶点段与网格段恰好给一个：两者都不给或都给时写出顶点与网格两个指针的取值。 */
   if ((vertex == NULL) == (mesh == NULL)) {
      D3D12_LOG_ONCE("cached graphics summary vertex or mesh",
                     "%s: cannot read the cached graphics summary: vertex "
                     "shader is %p and mesh shader is %p, exactly one of the "
                     "two is required, return E_FAIL (0x80004005)",
                     __func__, vertex_shader, mesh_shader);
      return E_FAIL;
   }
   /* 外壳与域同在或同缺：只给一段的多段条目不存在，按阶段不符处理。 */
   if ((hull == NULL) != (domain == NULL)) {
      D3D12_LOG_ONCE("cached graphics summary tessellation pair",
                     "%s: cannot read the cached graphics summary: hull shader "
                     "is %p and domain shader is %p, the two stages exist "
                     "together or not at all, return E_FAIL (0x80004005)",
                     __func__, hull_shader, domain_shader);
      return E_FAIL;
   }
   objects[0].shader = vertex;
   objects[1].shader = task;
   objects[2].shader = mesh;
   objects[3].shader = hull;
   objects[4].shader = domain;
   objects[5].shader = geometry;
   objects[6].shader = fragment;
   for (i = 0; i < sizeof(objects) / sizeof(objects[0]); i++) {
      if (objects[i].shader == NULL)
         continue;
      panvk_d3d12_internal_shader_summary(objects[i].shader, &summary);
      if (summary.stage != (uint32_t)objects[i].stage) {
         D3D12_LOG_ONCE("cached graphics summary stage",
                        "%s: cannot read the cached graphics summary: object %u "
                        "(%s) is %p and has stage %u, stage %u is required, "
                        "return E_FAIL (0x80004005)",
                        __func__, i, objects[i].name, objects[i].shader,
                        (unsigned)summary.stage, (unsigned)objects[i].stage);
         return E_FAIL;
      }
   }

   /* 顶点段取实际绘制的硬件变体（variants[0]），软件变体一位看
    * variants[PANVK_VS_VARIANT_SW] 的二进制，与编译入口同一读法（都在摘要里）。
    * 网格管线没有顶点段，摘要整份为 0，顶点几项按编译入口的写法全为 0 与假。 */
   panvk_d3d12_internal_shader_summary(vertex, &vertex_summary);
   panvk_d3d12_internal_shader_summary(fragment, &fragment_summary);

   *out_info = (struct d3d12_device_gfx_shader_info){
      .vertex_binary_size = vertex_summary.binary_size,
      .fragment_binary_size = fragment_summary.binary_size,
      .vertex_shared_size = vertex_summary.shared_size,
      .fragment_shared_size = fragment_summary.shared_size,
      .has_fragment = fragment != NULL,
      /* 顶点管线读写描述符集与推送常量覆盖全部图形阶段；网格管线另含任务与网格
       * 两位（0xdf）。 */
      .stage_mask =
         mesh != NULL ? (VK_SHADER_STAGE_ALL_GRAPHICS |
                         VK_SHADER_STAGE_TASK_BIT_EXT |
                         VK_SHADER_STAGE_MESH_BIT_EXT)
                      : VK_SHADER_STAGE_ALL_GRAPHICS,
      .vertex_writes_point_size = vertex_summary.vertex_writes_point_size,
      .vertex_writes_memory = vertex_summary.writes_global,
      .vertex_software_variant =
         vertex_summary.vertex_software_binary_size != 0,
      .vertex_stores_and_atomics =
         panvk_d3d12_internal_vertex_stores_and_atomics(dev->logical_device),
      .fragment_writes_depth = fragment_summary.fragment_writes_depth,
      .fragment_writes_stencil = fragment_summary.fragment_writes_stencil,
      .fragment_writes_coverage = fragment_summary.fragment_writes_coverage,
      .fragment_sample_shading = fragment_summary.fragment_sample_shading,
      .fragment_early_fragment_tests =
         fragment_summary.fragment_early_fragment_tests,
      /* 缓存命中时不重编，也没有管线状态：这一位只驱动建管线状态时的一行原因，
       * 读回时按假（没有去掉）写。 */
      .fragment_early_fragment_tests_dropped = false,
      .fragment_writes_memory = fragment_summary.writes_global,
   };
   return S_OK;
}

/* ---- 两段着色器的接口 ------------------------------------------------------
 *
 * 着色器缓存的两段各按自己的键存取，两段都命中时前端要判它们能否配成一对
 * （d3d12_cache_rules.h 的 d3d12_cache_pair_check）。这里从 PanVK 的着色器对象
 * 取判定要的三样：顶点段硬件变体的 info.varyings.output、片元段的
 * info.varyings.input 与 info.varyings.noperspective。三样都由后端编译时收集
 * （pan_nir_collect_varyings），序列化时随 pan_shader_info 整份写出、读回时整份
 * 读回（panvk_vX_shader.c 的 panvk_deserialize_shader_variant），所以刚编出的
 * 对象与读回的对象取法相同。三样经 panvk_d3d12_internal_shader_summary 整表复制
 * 到摘要（struct panvk_d3d12_shader_summary 的 varyings_output、varyings_input 与
 * varyings_noperspective），这里只扫摘要。
 *
 * 表里每一项是一个槽：location 是 gl_varying_slot，format 是 pipe 格式，
 * PIPE_FORMAT_NONE 的项没有用到。编译入口先把 pan_shader_info 整份清零
 * （pan_compiler.c），因此按 PAN_MAX_VARYINGS（摘要里的
 * PANVK_D3D12_SHADER_SUMMARY_VARYINGS）整表扫，不按 output_count：第 9 代
 * 起 output_count 改记一般 varying 的个数，表的下标另有含义。只取
 * VARYING_SLOT_VAR0 起的 32 个一般槽；位置、点大小与视口号一类专用槽由硬件或
 * 驱动按固定格式处理，两段的程序不决定它们的位宽。
 *
 * 顶点段的格式位宽就是硬件变体实际写出的位宽：收集按存储的源类型取位宽，
 * 仍带 mediump 标记的输出按 32 位记（PAN_MEDIUMP_VARY_32BIT），也按 32 位写
 * （bifrost_compile.c 的 bi_emit_load_vary 里的注释）。单独编译顶点段时 mediump
 * 输出都是这种情况。第 10 代起顶点段与片元段在同一批里编时，两段约定的 mediump
 * 浮点槽改按 16 位写（pan_nir.h 的 pan_nir_lower_mediump_vary16_vs），降低时清掉
 * mediump 标记，info.varyings.output 里的格式随之记成 16 位。两种情况下记下的
 * 格式都等于写出的位宽；改动顶点段的 16 位输出时须保持这一点。 */

static void
d3d12_panvk_collect_general_varyings(
   const struct panvk_d3d12_shader_varying *varyings, uint32_t *out_mask,
   uint8_t *out_bits)
{
   unsigned i;

   for (i = 0; i < PANVK_D3D12_SHADER_SUMMARY_VARYINGS; i++) {
      const struct panvk_d3d12_shader_varying *v = &varyings[i];
      unsigned slot;

      if (v->format == PIPE_FORMAT_NONE || v->location < VARYING_SLOT_VAR0 ||
          v->location >= VARYING_SLOT_VAR0 + D3D12_CACHE_PAIR_SLOTS)
         continue;
      slot = v->location - VARYING_SLOT_VAR0;
      *out_mask |= 1u << slot;
      out_bits[slot] = (uint8_t)util_format_get_component_bits(
         (enum pipe_format)v->format, UTIL_FORMAT_COLORSPACE_RGB, 0);
   }
}

HRESULT
d3d12_panvk_gfx_shader_pair_interface(
   struct d3d12_device *dev, void *vertex_shader, void *fragment_shader,
   struct d3d12_cache_stage_interface *out)
{
   struct panvk_d3d12_shader_summary vertex;
   struct panvk_d3d12_shader_summary fragment;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (vertex_shader == NULL || out == NULL) {
      D3D12_LOG_ONCE("graphics pair interface arguments",
                     "%s: cannot read the interface of the graphics shader "
                     "pair: vertex shader is %p, out is %p, both are required, "
                     "return E_FAIL (0x80004005)",
                     __func__, vertex_shader, (void *)out);
      return E_FAIL;
   }
   /* 没有片元段时它的摘要整份为 0，下面只按指针判有无。 */
   panvk_d3d12_internal_shader_summary(vertex_shader, &vertex);
   panvk_d3d12_internal_shader_summary(fragment_shader, &fragment);
   if (vertex.stage != MESA_SHADER_VERTEX ||
       (fragment_shader != NULL && fragment.stage != MESA_SHADER_FRAGMENT)) {
      D3D12_LOG_ONCE("graphics pair interface stage",
                     "%s: cannot read the interface of the graphics shader "
                     "pair: the objects %p/%p have stages %u/%u, a vertex and a "
                     "fragment shader are required, return E_FAIL (0x80004005)",
                     __func__, vertex_shader, fragment_shader,
                     (unsigned)vertex.stage,
                     fragment_shader != NULL ? (unsigned)fragment.stage : 0u);
      return E_FAIL;
   }

   memset(out, 0, sizeof(*out));
   d3d12_panvk_collect_general_varyings(vertex.varyings_output,
                                        &out->vertex_written,
                                        out->vertex_bits);
   if (fragment_shader != NULL) {
      out->has_pixel = true;
      d3d12_panvk_collect_general_varyings(fragment.varyings_input,
                                           &out->pixel_read, out->pixel_bits);
      out->pixel_noperspective = fragment.varyings_noperspective;
   }
   return S_OK;
}
