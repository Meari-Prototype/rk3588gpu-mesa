/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备创建与销毁的实现（模块文档 rk3588gpu-win/docs/d3d12/loading/device/）。
 *
 * 三个适配器函数把设备对象建在运行时给的私有内存里：pfnCalcPrivateDeviceSize
 * 报告它的大小，pfnCreateDevice 就地构造，pfnDestroyDevice 释放保留地址范围的
 * 副本。建设备按次序建 PanVK 一侧的五个对象与一步内部绑定布局（模块文档
 * rk3588gpu-win/docs/d3d12/backend/device-mode/）：kmod 设备（经运行时回调与 D3D12 回调传输建）、
 * 内部 PanVK 实例、内部物理设备、内部逻辑设备、设备级零顶点缓冲、逻辑设备上的四套
 * 绑定布局；后端那六步经后端表调用，本文件只管次序、拆除与日志，另在内部逻辑设备
 * 与零顶点缓冲之间插一步预留地址范围。各步建成之后按内核报的 GPU 号选出
 * 一份架构函数表（模块文档 rk3588gpu-win/docs/d3d12/backend/static-link/），选不到时建设备失败。
 *
 * 校验与日志的取舍：
 * - 每个校验失败都写出对象、字段与取值，按"只写一次再计数"登记，便于上板时
 *   从一轮日志看出被拒绝的原因（模块文档 reference.md 的"日志行"）。
 * - 未知的 Flags 位只写一行，不拒绝：头文件之外新增的位以后可能由运行时传入，
 *   提前拒绝会使设备无法创建（模块文档 design.md 的"校验"）。
 * - 存活设备数是进程内的计数，创建成功加一、销毁减一；CloseAdapter 的关闭行
 *   写出它，用于核对建拆是否配平。
 * - 保留地址范围在内部逻辑设备建成之后、任何内部分配之前逐条在那个设备的地址
 *   分配器里预留：零顶点缓冲与绑定布局两步排在它之后，此后分出去的地址才不可能
 *   落进运行时要求留空的窗口。有一条占不住就建设备失败并返回 E_INVALIDARG，建成
 *   行里写出预留的条数（模块文档 reference.md 的"保留地址范围"）。
 * - 建成之后写一行 GPU 参数，销毁时写一行五类对象的未释放计数：前者给出内核报的
 *   GPU 号、核心掩码、L2 与地址位数，后者非 0 即为有对象没被释放。GPU 号另用来
 *   选架构函数表：后端交不出 GPU 参数、或 GPU 号换算出的架构没有编表时建设备
 *   失败，失败行写出 GPU 号与架构号；其余字段只进日志。
 * - 销毁时在五类对象的未释放计数行之后写一行着色器缓存的计数汇总（模块文档
 *   rk3588gpu-win/docs/d3d12/cache/shader-cache/）：这台设备有过缓存活动才写，没有活动不写，
 *   因此不用缓存的程序与现有单测的日志行不变。汇总由 d3d12_shader_cache_finish
 *   写，之后清掉这台设备的计数；设备对象此刻仍然有效，日志还能写。
 * - 设备的"已移除"状态（模块文档 rk3588gpu-win/docs/d3d12/integration/device-removed/）存在设备
 *   对象末尾的六个字段里：移除码第一次出现时置位并写一行，此后只置不清。拆设备时
 *   已移除的设备在关闭行之前再写一行汇总（丢了几批、几次报码没再报出），没有置位
 *   的设备不写。建设备的 memset 已把这六项清零，不另加清零代码。
 * - 选到架构表之后按后端表的 shader_caps 一项判一次着色器模型（模块文档
 *   rk3588gpu-win/docs/d3d12/sm6/sm-caps/），写一行建成信息；能力取不到时按 6.0 处理，与适配器
 *   按其硬件事实回答的着色器模型不同时各写一行原因。这两类原因都不使建设备失败。
 * - 七步（后端六步加预留那一步）中任一步失败时，失败行写出步号、步名、返回码与
 *   已建成的部分，随后按相反次序拆掉它们。步名与建立次序在 steps[] 表里，拆除
 *   次序在 d3d12_device_teardown_panvk 里，增删一步要同时改两处。
 *
 * 文档：D12-LOAD-DEV
 */

#include "d3d12_device.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_app_state.h"
#include "d3d12_background.h"
#include "d3d12_caps.h"
#include "d3d12_caps_rules.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_ddi_version.h"
#include "d3d12_internal_shader.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"
#include "d3d12_removed_rules.h"
#include "d3d12_reserved.h"
#include "d3d12_resource_rules.h"
#include "d3d12_shader_cache.h"
#include "kmod/pan_wddm_keylog.h" /* 设备移除时倾出关键通道的收尾与环形缓冲 */

/* 真的设备后端（d3d12_device_panvk.c）。只在链接 PanVK 时编：不带 Vulkan 驱动的
 * 档没有 PanVK 一侧，建设备返回失败并写一行原因。 */
#ifdef D3D12_WITH_PANVK_DEVICE
extern const struct d3d12_device_backend d3d12_device_backend_panvk;
#endif

/* 已知的 D3D12DDI_CREATE_DEVICE_FLAGS 位：NONE、DISABLE_IMPLICIT_MGPU、
 * DEBUGGABLE。其余位只写一行，不拒绝。 */
#define D3D12_DEVICE_KNOWN_FLAGS \
   ((unsigned)(D3D12DDI_CREATE_DEVICE_FLAG_DISABLE_IMPLICIT_MGPU | \
               D3D12DDI_CREATE_DEVICE_FLAG_DEBUGGABLE))

/* 0112、0116 两版核心层回调是 0062 加尾项：下面的偏移保证前缀逐项相同，因此
 * 按 0062 的前缀复制，尾项按档另记。 */
_Static_assert(offsetof(D3D12DDI_CORELAYER_DEVICECALLBACKS_0112,
                        pfnCreateNativeFenceCb) ==
                  sizeof(D3D12DDI_CORELAYER_DEVICECALLBACKS_0062),
               "the 0112 corelayer callbacks must keep the 0062 prefix");
_Static_assert(offsetof(D3D12DDI_CORELAYER_DEVICECALLBACKS_0116,
                        pfnOpenNativeFenceCb) ==
                  sizeof(D3D12DDI_CORELAYER_DEVICECALLBACKS_0112),
               "the 0116 corelayer callbacks must keep the 0112 prefix");

/* 版本档表 callbacks 字段的取值（回调表的修订号）。头文件没有为回调表另起版本
 * 宏，0112、0116 两版的修订号与同名的构建号相同。 */
#define D3D12_DEVICE_CALLBACKS_0112 112u
#define D3D12_DEVICE_CALLBACKS_0116 116u

/* 进程内存活的设备数。运行时可能从多个线程建删设备，用 Interlocked 计数；
 * 只在日志里使用。 */
static volatile LONG d3d12_device_live;

/* 当前用的设备后端表。单测经 d3d12_device_set_backend_for_test 换掉它。 */
static const struct d3d12_device_backend *d3d12_device_backend =
#ifdef D3D12_WITH_PANVK_DEVICE
   &d3d12_device_backend_panvk;
#else
   NULL;
#endif

void
d3d12_device_set_backend_for_test(const struct d3d12_device_backend *backend)
{
   d3d12_device_backend = backend;
}

bool
d3d12_device_backend_is_panvk(const struct d3d12_device *dev)
{
   if (dev == NULL)
      return false;
#ifdef D3D12_WITH_PANVK_DEVICE
   return dev->backend == &d3d12_device_backend_panvk;
#else
   return false;
#endif
}

/* 设备后端表有没有强制采样数的入口（cmd_set_forced_sample_count；声明在
 * d3d12_caps.h，能力回答的逐项判定调它）。能力回答在打开适配器时判断 11_1 的强制采样数路径（tir 一项），那一刻没有设备对象，能看的只有
 * 这张表；建设备之后的核对同样用它。单测经 d3d12_device_set_backend_for_test 换表
 * 时，回答随之改变。没有后端表（不带 PanVK 一侧的构建）时按没有入口回答。 */
int
d3d12_device_forced_sample_count_path(void)
{
   return d3d12_device_backend != NULL &&
          d3d12_device_backend->cmd->cmd_set_forced_sample_count != NULL;
}

/* 按与建立相反的次序拆：内部绑定布局、内部逻辑设备（连设备级零顶点缓冲）、内部物理
 * 设备、内部 PanVK 实例、kmod 设备。五项都无条件调用：各步的逆操作在对应对象不存在时
 * 什么也不做（布局的逆操作按设备对象查，没建过时找不到），因此失败路径与正常销毁可以
 * 共用本函数。步表把内部逻辑设备与零顶点缓冲拆成两步（零顶点缓冲排在预留之后），拆的
 * 时候仍按建立的反序：逻辑设备那一项的逆操作先拆 present kit、再拆零顶点缓冲、最后拆
 * 逻辑设备，与建立次序相反。步表里预留那一步没有逆操作：占住的地址归内部的地址分配器，
 * 随逻辑设备销毁一并归还。 */
static void
d3d12_device_teardown_panvk(struct d3d12_device *dev)
{
   const struct d3d12_device_backend *backend = dev->backend;

   if (backend == NULL)
      return;

   backend->binding_layouts_destroy(dev);
   backend->logical_device_destroy(dev);
   backend->physical_device_destroy(dev);
   backend->instance_destroy(dev);
   backend->kmod_device_destroy(dev);
}

/* 适配器回答的着色器模型（pfnGetCaps 的 0011 列表里最高的一档），why 写出这一档
 * 的来历，供"与适配器回答不同"的原因行使用。
 *
 * 输入是适配器的硬件事实（后端表的 adapter_hw 一项，读打开适配器时的快照），不是
 * 建设备时内核报的 GPU 号：能力回答在适配器上，那一刻不一定建过设备，用的只有
 * 这一份。规则与 pfnGetCaps 的能力回答是同一个函数 d3d12_sm_rules_for_adapter
 * （没有硬件事实或架构号没有表值时按 6.0，否则按架构号的表值判一次）；这里只
 * 按结果写 why。 */
static D3D12DDI_SHADER_MODEL
d3d12_device_adapter_shader_model(struct d3d12_device *dev, char *why,
                                  size_t why_size)
{
   struct d3d12_caps_adapter_hw hw;
   struct d3d12_sm_adapter_result res;

   memset(&hw, 0, sizeof(hw));
   if (dev->backend->adapter_hw != NULL)
      dev->backend->adapter_hw(dev, &hw);
   d3d12_sm_rules_for_adapter(&hw, &res);
   switch (res.basis) {
   case D3D12_SM_ADAPTER_NO_HW:
      snprintf(why, why_size,
               "adapter %p hw.valid=0: the adapter private info carries no GPU "
               "id, the adapter answers 6.0",
               dev->adapter);
      break;
   case D3D12_SM_ADAPTER_UNKNOWN_ARCH:
      snprintf(why, why_size,
               "adapter gpu_id=0x%08x is arch %u, which has no shader model "
               "table, the adapter answers 6.0",
               (unsigned)hw.gpu_id, res.arch);
      break;
   case D3D12_SM_ADAPTER_FROM_TABLE:
      snprintf(why, why_size,
               "adapter gpu_id=0x%08x is arch %u, the adapter table is capped "
               "by %s",
               (unsigned)hw.gpu_id, res.arch,
               res.first_unmet != NULL ? res.first_unmet : "no condition");
      break;
   }
   return res.highest;
}

/* 判定着色器模型（模块文档 rk3588gpu-win/docs/d3d12/sm6/sm-caps/）。两处输入：
 * - 设备上的判定：步表各步建成之后调一次后端表的 shader_caps 一项取内部逻辑设备的
 *   着色器能力，换成判定函数的输入（d3d12_shader_caps_sm_inputs）判一次，最高一档、
 *   第一个不满足的条件名与能力结构都存在设备对象上，翻译选项与 1004 的能力位读它。
 *   能力取不到时按 6.0 处理并写一行原因。
 * - 适配器的回答：按适配器的硬件事实算（d3d12_device_adapter_shader_model），与
 *   pfnGetCaps 报给运行时的是同一档。
 * 两者不同时写一行原因（设备上的一档、适配器的一档与适配器一档的来历）。以设备
 * 上的判定为准：它反映内部设备实际启用的特性。两类原因都不让建设备失败。
 */
static void
d3d12_device_resolve_shader_model(struct d3d12_device *dev)
{
   struct d3d12_shader_caps caps;
   struct d3d12_sm_inputs in;
   D3D12DDI_SHADER_MODEL adapter_model;
   const char *unmet = NULL;
   const char *entry;
   char why[160];

   memset(&caps, 0, sizeof(caps));
   if (dev->backend->shader_caps == NULL ||
       !dev->backend->shader_caps(dev, &caps)) {
      entry = dev->backend->shader_caps != NULL ? "returned false"
                                                : "is not set";
      memset(&dev->shader_caps, 0, sizeof(dev->shader_caps));
      dev->shader_model = D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011;
      dev->shader_model_capped_by = NULL;
      D3D12_LOG_ONCE("no shader caps",
                     "pfnCreateDevice: the backend did not report the shader "
                     "capabilities of the internal device (dev %p, logical "
                     "device %p, shader_caps entry %s), the device answers "
                     "shader model %s and the translation options keep their "
                     "defaults",
                     (void *)dev, (void *)dev->logical_device, entry,
                     d3d12_sm_rules_model_name_dotted(dev->shader_model));
   } else {
      dev->shader_caps = caps;
      d3d12_shader_caps_sm_inputs(&caps, &in);
      dev->shader_model = d3d12_sm_rules_highest(&in, &unmet);
      dev->shader_model_capped_by = unmet;
      if (unmet != NULL) {
         d3d12_log("pfnCreateDevice: shader model %s (capped by %s)",
                   d3d12_sm_rules_model_name_dotted(dev->shader_model), unmet);
      } else {
         d3d12_log("pfnCreateDevice: shader model %s (no condition unmet)",
                   d3d12_sm_rules_model_name_dotted(dev->shader_model));
      }
   }

   adapter_model = d3d12_device_adapter_shader_model(dev, why, sizeof(why));
   if (adapter_model != dev->shader_model) {
      D3D12_LOG_ONCE("shader model differs from adapter",
                     "pfnCreateDevice: the shader model on the device is %s, "
                     "the adapter answered %s (%s); the device keeps its own "
                     "answer",
                     d3d12_sm_rules_model_name_dotted(dev->shader_model),
                     d3d12_sm_rules_model_name_dotted(adapter_model), why);
   }
}

/* 核对视口号与层号的输出能力（1006 的
 * VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation）。
 * 适配器一侧的回答按与 pfnGetCaps 相同的纯函数算出（架构号 10 且 PanVK 的几何
 * 着色器开关打开，d3d12_caps_rules.h 的 d3d12_caps_vp_rt_index_for_adapter），
 * 设备一侧取后端表 gfx_caps 的 shader_output_viewport_index 与
 * shader_output_layer 两项。两侧不同时写一行原因，不改 1006 已经报给运行时的
 * 回答，也不让建设备失败；取不到设备一侧的能力时只写一行原因、不核对。 */
static void
d3d12_device_check_vp_rt_index(struct d3d12_device *dev)
{
   struct d3d12_caps_adapter_hw hw;
   struct d3d12_caps_vp_rt_result res;
   struct d3d12_gfx_caps caps;
   const char *entry;
   int device_answer;
   char why[160];

   memset(&hw, 0, sizeof(hw));
   if (dev->backend->adapter_hw != NULL)
      dev->backend->adapter_hw(dev, &hw);
   d3d12_caps_vp_rt_index_for_adapter(&hw, d3d12_caps_gs_switch_on(), &res);
   switch (res.basis) {
   case D3D12_CAPS_VP_RT_NO_HW:
      snprintf(why, sizeof(why),
               "adapter %p hw.valid=0: the adapter private info carries no GPU "
               "id",
               dev->adapter);
      break;
   case D3D12_CAPS_VP_RT_ARCH:
      snprintf(why, sizeof(why), "adapter gpu_id=0x%08x is arch %u",
               (unsigned)hw.gpu_id, res.arch);
      break;
   case D3D12_CAPS_VP_RT_GS_OFF:
      snprintf(why, sizeof(why),
               "RK_VK_GS=0 turns off geometry shaders in PanVK");
      break;
   case D3D12_CAPS_VP_RT_SUPPORTED:
      snprintf(why, sizeof(why),
               "adapter gpu_id=0x%08x is arch 10 and RK_VK_GS is not 0",
               (unsigned)hw.gpu_id);
      break;
   }

   memset(&caps, 0, sizeof(caps));
   if (dev->backend->gfx_caps == NULL ||
       !dev->backend->gfx_caps(dev, &caps)) {
      entry = dev->backend->gfx_caps != NULL ? "returned false" : "is not set";
      D3D12_LOG_ONCE("vp rt index no gfx caps",
                     "pfnCreateDevice: the backend did not report the "
                     "graphics capabilities of the internal device (%s), the "
                     "viewport and layer outputs of the device (dev %p) cannot "
                     "be checked against the adapter",
                     entry, (void *)dev);
      return;
   }
   device_answer = caps.shader_output_viewport_index &&
                   caps.shader_output_layer;
   if (device_answer != res.supported) {
      D3D12_LOG_ONCE("vp rt index differs from adapter",
                     "pfnCreateDevice: the device reports "
                     "shaderOutputViewportIndex=%d shaderOutputLayer=%d, the "
                     "adapter answered "
                     "VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation=%s "
                     "(%s)",
                     (int)caps.shader_output_viewport_index,
                     (int)caps.shader_output_layer,
                     res.supported ? "TRUE" : "FALSE", why);
   }
}

/* 核对视图实例化（1006 的 ViewInstancingTier）。适配器一侧按与 pfnGetCaps 相同
 * 的判定回答（d3d12_caps_rules.h 的 d3d12_caps_view_instancing_for_adapter：
 * 架构号 10、RK_VK_GS 打开、适配器的着色器模型不低于 6.1），设备一侧取后端表
 * gfx_caps 的 multiview、shader_output_viewport_index 与 multi_viewport 三项：
 * 三项都真才与适配器回答的 1 相符。不相符时写一行原因，写出三项与适配器的回答，
 * 不改 1006 已经报给运行时的回答，也不让建设备失败；取不到设备一侧的能力时只写
 * 一行原因、不核对。适配器的着色器模型取 d3d12_device_adapter_shader_model（不含
 * RK_D3D12_SM_MAX 的诊断截断）；该开关只影响 1006 报出的档，核对仍按适配器的
 * 完整档，开关生效时核对的档可能高于报出的档，日志里写明两侧的取值。 */
static void
d3d12_device_check_view_instancing(struct d3d12_device *dev)
{
   struct d3d12_caps_adapter_hw hw;
   struct d3d12_caps_vi_result res;
   struct d3d12_gfx_caps caps;
   const char *entry;
   int device_answer;
   char why[160];

   memset(&hw, 0, sizeof(hw));
   if (dev->backend->adapter_hw != NULL)
      dev->backend->adapter_hw(dev, &hw);
   d3d12_caps_view_instancing_for_adapter(
      &hw, d3d12_caps_gs_switch_on(),
      (unsigned)d3d12_device_adapter_shader_model(dev, why, sizeof(why)), &res);

   memset(&caps, 0, sizeof(caps));
   if (dev->backend->gfx_caps == NULL ||
       !dev->backend->gfx_caps(dev, &caps)) {
      entry = dev->backend->gfx_caps != NULL ? "returned false" : "is not set";
      D3D12_LOG_ONCE("view instancing no gfx caps",
                     "pfnCreateDevice: the backend did not report the "
                     "graphics capabilities of the internal device (%s), the "
                     "view instancing capabilities of the device (dev %p) "
                     "cannot be checked against the adapter",
                     entry, (void *)dev);
      return;
   }
   device_answer = caps.multiview && caps.shader_output_viewport_index &&
                   caps.multi_viewport;
   if (device_answer != (res.tier != 0)) {
      D3D12_LOG_ONCE("view instancing differs from adapter",
                     "pfnCreateDevice: the device reports multiview=%d "
                     "shaderOutputViewportIndex=%d multiViewport=%d, the "
                     "adapter answered ViewInstancingTier=%d (%s)",
                     (int)caps.multiview,
                     (int)caps.shader_output_viewport_index,
                     (int)caps.multi_viewport, res.tier, why);
   }
}

/* 核对重心坐标（1006 的 BarycentricsSupported）。适配器一侧按与 pfnGetCaps
 * 相同的判定回答（d3d12_caps_rules.h 的 d3d12_caps_barycentrics_for_adapter：
 * 架构号 10、12、13 且 RK_VK_GS 打开），设备一侧取后端表 gfx_caps 的
 * fragment_shader_barycentric 一项：两项相符即可。不相符时写一行原因，写出
 * 设备一侧的取值与适配器的回答，不改 1006 已经报给运行时的回答，也不让建设备
 * 失败；取不到设备一侧的能力时只写一行原因、不核对。 */
static void
d3d12_device_check_barycentrics(struct d3d12_device *dev)
{
   struct d3d12_caps_adapter_hw hw;
   struct d3d12_caps_barycentrics_result res;
   struct d3d12_gfx_caps caps;
   const char *entry;
   char why[160];

   memset(&hw, 0, sizeof(hw));
   if (dev->backend->adapter_hw != NULL)
      dev->backend->adapter_hw(dev, &hw);
   d3d12_caps_barycentrics_for_adapter(
      &hw, d3d12_caps_gs_switch_on(),
      (unsigned)d3d12_device_adapter_shader_model(dev, why, sizeof(why)), &res);

   memset(&caps, 0, sizeof(caps));
   if (dev->backend->gfx_caps == NULL ||
       !dev->backend->gfx_caps(dev, &caps)) {
      entry = dev->backend->gfx_caps != NULL ? "returned false" : "is not set";
      D3D12_LOG_ONCE("barycentrics no gfx caps",
                     "pfnCreateDevice: the backend did not report the "
                     "graphics capabilities of the internal device (%s), the "
                     "barycentrics capability of the device (dev %p) cannot be "
                     "checked against the adapter",
                     entry, (void *)dev);
      return;
   }
   if ((caps.fragment_shader_barycentric ? 1 : 0) !=
       (res.supported ? 1 : 0)) {
      D3D12_LOG_ONCE("barycentrics differs from adapter",
                     "pfnCreateDevice: the device reports "
                     "fragmentShaderBarycentric=%d, the adapter answered "
                     "BarycentricsSupported=%d (arch %u, %s); the runtime already "
                     "uses the adapter answer",
                     caps.fragment_shader_barycentric ? 1 : 0,
                     res.supported ? 1 : 0, res.arch, why);
   }
}

/* 适配器一侧的最终等级。能力判定在打开适配器时算一次并写回快照，设备对象不存这
 * 一份：核对不一致的原因行要写出运行时已经采用的等级，这里按与 OpenAdapter12 相同
 * 的次序再算一次（读开关、填硬件事实、按同一组纯函数判两遍，第二遍按写回的等级重
 * 取输入）。只在要写原因行时调用。开关设了 RK_D3D12_LEVEL 时读开关会再写一行上限
 * 说明，这一行与不一致的原因行相邻，看得出当时的开关取值。
 *
 * 等级上限始终由 d3d12_caps_read_switches 给出：缺省 11_0，环境变量取 core、
 * generic、11_0，两处等级关闭文件取最低；未认出的开关值已按不设处理、上限仍是
 * 缺省 11_0。因此 switch_level 取这个上限，传给 d3d12_fl_final_level 的
 * switch_known 与 switch_set 都传 1——与 d3d12_caps.c 的 caps_level_passes 同一
 * 口径，不再用环境变量原文的 known/set 语义（那会把缺省与未认出的值算成不设上限
 * 或截到 1_0_CORE）。 */
static unsigned
d3d12_device_adapter_level(const struct d3d12_caps_adapter_hw *hw)
{
   struct d3d12_caps_switch_state sw;
   struct d3d12_fl_inputs in;
   struct d3d12_fl_result res;
   unsigned switch_level;

   d3d12_caps_read_switches(&sw);
   sw.hw = *hw;
   switch_level = (unsigned)sw.level;

   d3d12_caps_fl_inputs(&sw, &in);
   d3d12_fl_decide(&in, &res);
   sw.level = (enum d3d12_caps_level)d3d12_fl_final_level(
      res.highest, switch_level, 1, 1, sw.compute_only);

   d3d12_caps_fl_inputs(&sw, &in);
   d3d12_fl_decide(&in, &res);
   return d3d12_fl_final_level(res.highest, switch_level, 1, 1,
                               sw.compute_only);
}

/* 逐项判定的规则值与设备实际能力的一项。adapter 是适配器上判定用的规则值，
 * device 是后端表报出的设备值。at_least 为 1 时按"设备不少于要求值"比较（视口数
 * 一项：做法要求 16 个，设备报更多不算不一致），为 0 时两侧必须相等。 */
struct d3d12_device_fl_field {
   const char *name;
   unsigned adapter;
   unsigned device;
   int at_least;
};

/* 一项是否与适配器的判定不一致。 */
static int
d3d12_device_fl_field_differs(const struct d3d12_device_fl_field *field)
{
   if (field->at_least)
      return field->device < field->adapter;
   return field->adapter != field->device;
}

/* 核对逐项判定用的几项能力与设备实际的图形能力。适配器一侧按与 pfnGetCaps 相同的
 * 纯函数算出（d3d12_caps_rules.h），设备一侧取后端表 gfx_caps 的同名字段与强制采样
 * 数入口：
 * - logic_op：1006 的 OutputMergerLogicOp（d3d12_caps_logic_op_for_adapter）。
 * - geometry_shader 与 tessellation_shader：11_0 的几何、外壳、域三个阶段
 *   （d3d12_caps_vp_rt_index_for_adapter，PanVK 的两项都随几何着色器开关）。
 * - max_viewports：该判定为真时要求 16 个视口，设备报 16 个以上都不算不一致；
 *   该判定为假时要求 1 个（逐项判定的同一取值）。
 * - cmd_set_forced_sample_count：11_1 的强制采样数路径（架构号 10 且后端表有入口）。
 *
 * 不一致时每项写一行原因（同一项每进程只写一次），写出字段、两侧取值与运行时已经
 * 采用的等级：运行时按 1074 的回答建好了设备，等级不能再改。取不到设备一侧的能力
 * 时只写一行原因、不核对（与视口号、视图实例化两处核对相同）。 */
static void
d3d12_device_check_fl_caps(struct d3d12_device *dev)
{
   struct d3d12_caps_adapter_hw hw;
   struct d3d12_caps_vp_rt_result stages;
   struct d3d12_caps_logic_op_result logic_op;
   struct d3d12_gfx_caps caps;
   struct d3d12_device_fl_field fields[5];
   unsigned level;
   const char *entry;
   unsigned i;
   int differ = 0;

   memset(&hw, 0, sizeof(hw));
   if (dev->backend->adapter_hw != NULL)
      dev->backend->adapter_hw(dev, &hw);
   d3d12_caps_vp_rt_index_for_adapter(&hw, d3d12_caps_gs_switch_on(), &stages);
   d3d12_caps_logic_op_for_adapter(&hw, &logic_op);

   memset(&caps, 0, sizeof(caps));
   if (dev->backend->gfx_caps == NULL ||
       !dev->backend->gfx_caps(dev, &caps)) {
      entry = dev->backend->gfx_caps != NULL ? "returned false" : "is not set";
      D3D12_LOG_ONCE("fl caps no gfx caps",
                     "pfnCreateDevice: the backend did not report the graphics "
                     "capabilities of the internal device (%s), the device "
                     "capabilities (dev %p) cannot be checked against the "
                     "adapter verdict",
                     entry, (void *)dev);
      return;
   }

   fields[0] = (struct d3d12_device_fl_field){
      "logic_op", (unsigned)logic_op.supported, (unsigned)caps.logic_op, 0,
   };
   fields[1] = (struct d3d12_device_fl_field){
      "geometry_shader", (unsigned)stages.supported,
      (unsigned)caps.geometry_shader, 0,
   };
   fields[2] = (struct d3d12_device_fl_field){
      "tessellation_shader", (unsigned)stages.supported,
      (unsigned)caps.tessellation_shader, 0,
   };
   /* 视口数只要求"不少于"：设备报 16 个以上与判定一致。 */
   fields[3] = (struct d3d12_device_fl_field){
      "max_viewports", stages.supported ? D3D12_FL_VIEWPORTS : 1u,
      caps.max_viewports, 1,
   };
   fields[4] = (struct d3d12_device_fl_field){
      "cmd_set_forced_sample_count",
      (unsigned)(stages.arch == D3D12_ARCH_V10 &&
                 d3d12_device_forced_sample_count_path()),
      (unsigned)(dev->backend->cmd->cmd_set_forced_sample_count != NULL), 0,
   };

   for (i = 0; i < ARRAY_SIZE(fields); i++)
      differ |= d3d12_device_fl_field_differs(&fields[i]);
   if (!differ)
      return;

   level = d3d12_device_adapter_level(&hw);
   for (i = 0; i < ARRAY_SIZE(fields); i++) {
      char key[64];

      if (!d3d12_device_fl_field_differs(&fields[i]))
         continue;
      snprintf(key, sizeof(key), "fl caps differ %s", fields[i].name);
      D3D12_LOG_ONCE(key,
                     "fl check: device caps differ from the adapter verdict: "
                     "%s adapter=%u device=%u; the runtime already uses level %s",
                     fields[i].name, fields[i].adapter, fields[i].device,
                     d3d12_caps_level_name(level));
   }
}

/* 后端能不能按地址开数据窗：address_stats 回真且 data_window_size 非 0 时返回一个
 * 数据窗的字节数（*st 是这次取到的统计），否则返回 0（表项为空、回假或退路单窗）。 */
static uint64_t
d3d12_device_data_window_size(struct d3d12_device *dev,
                              struct d3d12_address_stats *st)
{
   memset(st, 0, sizeof(*st));
   if (dev->backend->address_stats == NULL ||
       !dev->backend->address_stats(dev, false, st))
      return 0;
   return st->data_window_size;
}

/* 把运行时交下的保留地址范围（pReserveRanges）落到内部逻辑设备的地址分配器上。
 * 步表里排在内部逻辑设备之后、零顶点缓冲与内部绑定布局之前：地址分配器在内部
 * 逻辑设备建成的那一步存在，此后任何内部分配都从它取地址（先是零顶点缓冲、再是
 * 四套绑定布局），预留必须排在它们前面，否则之后分出去的地址可能落在运行时要求
 * 留空的这一段里，重放类工具按原地址放资源时撞上
 * （[参考: ext-src/DirectX-Specs/d3d/RecreateAtGpuva-public.md:185]：运行时要求
 * 驱动"must immediately reserve them"）。
 *
 * 预留之前先合并：运行时交下的范围可能不对齐、重叠或落在地址堆外 [参考:
 * ext-src/DirectX-Specs/d3d/RecreateAtGpuva-public.md:185]。每条先按 64 KiB 向外
 * 取整，再与逻辑设备的 GPU 地址堆求交集，然后按起点排序并合并重叠与相邻的。地址
 * 堆区间由后端的 address_range 读内部逻辑设备的地址堆：它在内部逻辑设备建成之后
 * 才取得到，本步正排在它后面。后端的这一项为空或不回答时按整个 64 位地址空间合
 * 并，裁剪留给 PanVK 一侧的预留，并写一行原因。
 *
 * 数据窗口径（后端的 address_stats 回真且 data_window_size 非 0）：应用堆的地址在
 * 数据窗里，抓帧时记下的地址可以在首窗外，同样按整个 64 位地址空间合并，逐条交给
 * address_reserve，由 PanVK 按 4 GiB 窗切段：首窗那一段裁到首窗地址堆，别的窗按
 * 地址开数据窗，开不了的段写原因后丢弃（模块文档 memory/gpu-va/ 的"回放：首窗外
 * 按地址开数据窗"）。这一支写一行 K 说明口径，不写"读不到区间"那一行。
 *
 * 有一条预留不成即建设备失败，返回 E_INVALIDARG：占不住说明这一段在主地址堆里
 * 已经被分出去（逻辑设备那一步里分配的那些，或地址分配器的账目与内核不符），
 * 运行时要求的留空没有生效，照旧建成只会让之后的资源落进这段地址。
 * 返回码按"这段地址给不了"的性质取 E_INVALIDARG，与建堆取不到地址时同一取法；
 * 主机或设备内存不足不在这里（那是 E_OUTOFMEMORY）。 */
static HRESULT
d3d12_device_reserve_ranges(struct d3d12_device *dev)
{
   struct d3d12_resource_merge_drop drop;
   struct d3d12_address_stats st;
   uint64_t as_start = 0;
   uint64_t as_size = ~(uint64_t)0;
   const UINT requested = dev->num_reserve_ranges;
   uint32_t dropped = 0;
   UINT reserved = 0;
   UINT failed = 0;
   UINT i;

   if (requested == 0)
      return S_OK;

   if (dev->backend->address_range == NULL ||
       !dev->backend->address_range(dev, &as_start, &as_size)) {
      as_start = 0;
      as_size = ~(uint64_t)0;
      D3D12_LOG_ONCE(
         "reserve ranges no address heap",
         "pfnCreateDevice: the backend did not report the GPU address heap "
         "before reserving %u range(s); they are only rounded, sorted and "
         "merged, and the backend clips each to its own heap when it "
         "reserves it",
         (unsigned)requested);
   } else if (d3d12_device_data_window_size(dev, &st) != 0) {
      d3d12_log("pfnCreateDevice: reserve ranges: %u range(s) are rounded, "
                "sorted and merged over the whole GPU address space "
                "(data-window mode: the backend opens data windows of "
                "0x%016llx bytes at given addresses); the first-window GPU "
                "address heap is 0x%016llx + 0x%016llx, the backend clips "
                "each range to the first window or a data window when it "
                "reserves it",
                (unsigned)requested, (unsigned long long)st.data_window_size,
                (unsigned long long)as_start, (unsigned long long)as_size);
      as_start = 0;
      as_size = ~(uint64_t)0;
   }

   d3d12_resource_merge_reserved_ranges(
      dev->reserve_ranges, dev->num_reserve_ranges, as_start, as_size,
      dev->merged_reserve_ranges, &dev->num_merged_reserve_ranges, &drop,
      &dropped);
   if (dropped > 0) {
      /* 条数每次都写；第一条的原因带原范围写一次，同一原因此后只计数。 */
      d3d12_log("pfnCreateDevice: %u of %u reserve range(s) dropped after "
                "rounding and clipping to the GPU address heap 0x%016llx + "
                "0x%016llx",
                (unsigned)dropped, (unsigned)requested,
                (unsigned long long)as_start, (unsigned long long)as_size);
      D3D12_LOG_ONCE(
         drop.reason,
         "pfnCreateDevice: reserve range[%u] StartAddress=0x%016llx "
         "SizeInBytes=0x%016llx dropped: %s",
         (unsigned)drop.index,
         (unsigned long long)dev->reserve_ranges[drop.index].StartAddress,
         (unsigned long long)dev->reserve_ranges[drop.index].SizeInBytes,
         drop.reason);
   }

   for (i = 0; i < dev->num_merged_reserve_ranges; i++) {
      const uint64_t start = dev->merged_reserve_ranges[i].start;
      const uint64_t size = dev->merged_reserve_ranges[i].end - start;

      if (dev->backend->address_reserve(dev, start, size)) {
         reserved++;
         continue;
      }
      /* 每条失败的范围都写：日志要能看出是哪一段没占住，同一段只写第一次。 */
      failed++;
      D3D12_LOG_ONCE(
         "reserve range not free",
         "pfnCreateDevice: the backend could not reserve "
         "StartAddress=0x%016llx SizeInBytes=0x%016llx (it is not free in the "
         "GPU address allocator), the runtime asked this range to be kept "
         "free for a replay tool, return E_INVALIDARG (0x80070057)",
         (unsigned long long)start, (unsigned long long)size);
   }

   if (failed > 0) {
      d3d12_log("pfnCreateDevice: reserve ranges: %u requested, %u after "
                "merging, %u reserved, %u failed, return E_INVALIDARG "
                "(0x80070057)",
                (unsigned)requested, (unsigned)dev->num_merged_reserve_ranges,
                (unsigned)reserved, (unsigned)failed);
      return E_INVALIDARG;
   }

   d3d12_log("pfnCreateDevice: reserve ranges: %u requested, %u after "
             "merging, %u reserved",
             (unsigned)requested, (unsigned)dev->num_merged_reserve_ranges,
             (unsigned)reserved);
   return S_OK;
}

/* 按步表建 PanVK 一侧的对象：kmod 设备、内部 PanVK 实例、内部物理设备、内部逻辑设备，
 * 紧接着预留保留地址范围，再建设备级零顶点缓冲与四套内部绑定布局，共七步。任一步失败
 * 时写一行（步号、步名、返回码与已建成的部分），按相反次序拆掉已建成的部分并返回该步
 * 的结果；预留有一条占不住时同样按步失败处理（返回 E_INVALIDARG），见
 * d3d12_device_reserve_ranges。各步都建成之后写一行 GPU 参数，再按 GPU 号选架构函数表；
 * 取不到 GPU 参数或选不到表时拆掉已建成的步并返回 E_FAIL。 */
static HRESULT
d3d12_device_build_panvk(struct d3d12_device *dev)
{
   const struct {
      const char *name;
      HRESULT (*create)(struct d3d12_device *dev);
   } steps[] = {
      { "kmod device", dev->backend->kmod_device_create },
      { "internal PanVK instance", dev->backend->instance_create },
      { "internal physical device", dev->backend->physical_device_create },
      { "internal logical device", dev->backend->logical_device_create },
      /* 预留紧跟逻辑设备，排在零顶点缓冲与绑定布局之前：地址分配器在逻辑设备那
       * 一步才存在，这两步是它之后的内部分配，排在预留之后才不会落进运行时要求
       * 留空的窗口。 */
      { "reserved GPU address ranges", d3d12_device_reserve_ranges },
      { "internal zero vertex buffer",
        dev->backend->zero_vertex_buffer_create },
      { "internal binding layouts", dev->backend->binding_layouts_create },
   };
   struct d3d12_device_gpu_info gpu;
   /* 七步的名字连起来最长不到 160 字节（"kmod device, internal PanVK instance,
    * internal physical device, internal logical device, reserved GPU address
    * ranges, internal zero vertex buffer"），缓冲留到 192 使最长的失败行不被截
    * 断；超出时仍然截断，这一行只用于定位失败点。 */
   char built[192];
   size_t used;
   unsigned arch;
   HRESULT hr;
   UINT i;
   UINT j;
   int n;

   for (i = 0; i < ARRAY_SIZE(steps); i++) {
      hr = steps[i].create(dev);
      if (SUCCEEDED(hr))
         continue;

      /* 已建成的部分按建立次序列成一行；一步也没建成时写 none。名字总长超过缓冲
       * 时截断：这一行用于定位失败点，不参与返回值。 */
      built[0] = '\0';
      if (i == 0) {
         snprintf(built, sizeof(built), "none");
      } else {
         used = 0;
         for (j = 0; j < i; j++) {
            n = snprintf(built + used, sizeof(built) - used, "%s%s",
                         j == 0 ? "" : ", ", steps[j].name);
            if (n < 0 || (size_t)n >= sizeof(built) - used)
               break;
            used += (size_t)n;
         }
      }
      d3d12_log("pfnCreateDevice: step %u of %u (%s) failed (HRESULT "
                "0x%08x), tearing down the %u built step(s) in reverse order: "
                "%s",
                (unsigned)i + 1, (unsigned)ARRAY_SIZE(steps), steps[i].name,
                (unsigned)hr, (unsigned)i, built);
      d3d12_device_teardown_panvk(dev);
      return hr;
   }

   /* GPU 参数与架构函数表：GPU 号取内核报的 gpu_id（后端的 gpu_info 项，PanVK
    * 判架构用的同一个值），换成架构号后取表。表决定缓冲描述符、采样器描述符的
    * 编码与 2 倍采样的判定，选不到表时描述符无从编码，建设备失败：写出 GPU 号
    * 与架构号，拆掉已建成的步。 */
   if (dev->backend->gpu_info == NULL || !dev->backend->gpu_info(dev, &gpu)) {
      D3D12_LOG_ONCE("no gpu parameters",
                     "pfnCreateDevice: the internal PanVK device did not report "
                     "the GPU parameters (gpu id, core mask, L2 slices, "
                     "address bits), the per-arch function table cannot be "
                     "selected, return E_FAIL (0x80004005)");
      d3d12_device_teardown_panvk(dev);
      return E_FAIL;
   }
   d3d12_log("pfnCreateDevice: GPU id 0x%08x variant 0x%08x, compute "
             "core mask 0x%016llx, L2 %u slice(s), %u-bit GPU addresses",
             (unsigned)gpu.gpu_id, (unsigned)gpu.variant,
             (unsigned long long)gpu.core_mask, (unsigned)gpu.l2_slices,
             (unsigned)gpu.address_bits);
   arch = d3d12_arch_from_gpu_id(gpu.gpu_id);
   dev->arch_funcs = d3d12_arch_get(arch);
   if (dev->arch_funcs == NULL) {
      D3D12_LOG_ONCE("unsupported arch",
                     "pfnCreateDevice: gpu_id=0x%08x is arch %u, this driver "
                     "only builds function tables for the CSF architectures "
                     "10, 12 and 13, return E_FAIL (0x80004005)",
                     (unsigned)gpu.gpu_id, arch);
      d3d12_device_teardown_panvk(dev);
      return E_FAIL;
   }
   d3d12_log("pfnCreateDevice: gpu_id=0x%08x is arch %u (%s), per-arch "
             "function table selected",
             (unsigned)gpu.gpu_id, arch, dev->arch_funcs->name());

   /* 着色器模型：内部逻辑设备已建成，取一次能力判一次（模块文档
    * rk3588gpu-win/docs/d3d12/sm6/sm-caps/）。判定不成不使建设备失败。 */
   d3d12_device_resolve_shader_model(dev);
   /* 视口号与层号的输出能力：适配器按硬件事实与 PanVK 的几何着色器开关回答，
    * 与设备上的 gfx_caps 两项核对一次。不同只写一行原因，不使建设备失败。 */
   d3d12_device_check_vp_rt_index(dev);
   /* 视图实例化：适配器按架构号、几何着色器开关与着色器模型回答
    * ViewInstancingTier，与设备上的多视图三项核对一次。同一写法。 */
   d3d12_device_check_view_instancing(dev);
   /* 重心坐标：适配器按架构号与几何着色器开关回答 BarycentricsSupported，与
    * 设备上的 fragment_shader_barycentric 核对一次。同一写法。 */
   d3d12_device_check_barycentrics(dev);
   /* 逐项判定用的几项能力：逻辑运算、几何与细分两段、视口数、强制采样数路径，
    * 与设备上的 gfx_caps 各核一次。不一致的每项写一行原因，不使建设备失败。 */
   d3d12_device_check_fl_caps(dev);

   /* rk3588gpu-win（UMC-KMOD.T564）：把本设备的提交点提供者注册给内部 PanVK 逻辑
    * 设备，私有 BO 延迟释放表与 BO 缓存据此按各队列已提交的最大点等完成。 */
   d3d12_queue_install_points_provider(dev);

   return S_OK;
}

/* 建设备时取回放工具交来的应用特定驱动状态数据块（模块文档
 * rk3588gpu-win/docs/d3d12/integration/capture-replay/）。运行时经适配器回调
 * pfnQueryAdapterInfoCb2 的查询类型 D3DDDI_QUERYADAPTERTYPE_APPLICATIONSPECIFICDRIVERBLOB
 * 交出数据块 [参考: ext-src/DirectX-Specs/d3d/Application_Specific_Driver_State_v0_07.md:154-173]，
 * 判定在 d3d12_app_state.h。缓冲比本驱动的数据块大 16 字节：大小不是 48 的数据块
 * 不是本驱动生成的，读进来只为写出它的大小与前 32 字节的判定。 */
void
d3d12_device_fetch_app_state(struct d3d12_device *dev, HANDLE hRTAdapter,
                             PFND3DDDI_QUERYADAPTERINFOCB2 query)
{
   unsigned char blob[D3D12_APP_STATE_BLOB_SIZE + 16];
   D3DDDICB_QUERYADAPTERINFO2 qai;
   D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS ident;
   HRESULT hr;

   if (dev == NULL)
      return;
   if (query == NULL) {
      dev->app_state_status =
         D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_NOT_SPECIFIED;
      D3D12_LOG_ONCE("app state no callback",
                     "pfnCreateDevice: device %p: the adapter callbacks have "
                     "no pfnQueryAdapterInfoCb2, application specific driver "
                     "blob status 4 (NOT_SPECIFIED)",
                     (void *)dev);
      return;
   }

   memset(blob, 0, sizeof(blob));
   memset(&qai, 0, sizeof(qai));
   qai.QueryType = D3DDDI_QUERYADAPTERTYPE_APPLICATIONSPECIFICDRIVERBLOB;
   qai.pPrivateDriverData = blob;
   qai.PrivateDriverDataSize = (UINT)sizeof(blob);
   hr = query(hRTAdapter, &qai);
   dev->app_state_status = d3d12_app_state_status_from_query(
      hr, blob, SUCCEEDED(hr) ? qai.PrivateDriverDataSize : 0);

   /* IGNORED 时写出匹配标识的判定，读日志的人据此分清是别的驱动的数据块（GUID 不同）
    * 还是本驱动另一格式版本的数据块。数据块不足 32 字节时没有完整的标识。 */
   ident = SUCCEEDED(hr) && qai.PrivateDriverDataSize >= D3D12_APP_STATE_IDENTIFIER_SIZE
              ? d3d12_app_state_check_identifier(
                   (const D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054 *)
                      blob)
              : D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED;
   d3d12_log("pfnCreateDevice: device %p: QueryAdapterInfoCb2 "
             "(APPLICATIONSPECIFICDRIVERBLOB) hr=0x%08x size=%u identifier=%u, "
             "application specific driver blob status %u (%s)",
             (void *)dev, (unsigned)hr, (unsigned)qai.PrivateDriverDataSize,
             (unsigned)ident, (unsigned)dev->app_state_status,
             d3d12_app_state_status_name(dev->app_state_status));
}

SIZE_T
d3d12_device_calc_private_size(const D3D12DDIARG_CALCPRIVATEDEVICESIZE *pArgs)
{
   if (!pArgs) {
      D3D12_LOG_ONCE("null args",
                     "pfnCalcPrivateDeviceSize: invalid argument: pArgs is "
                     "NULL, return 0");
      return 0;
   }
   if (d3d12_ddi_version_find(pArgs->Interface, pArgs->Version) == NULL) {
      D3D12_LOG_ONCE("version",
                     "pfnCalcPrivateDeviceSize: Interface=0x%08x "
                     "Version=0x%08x is not in the reported version table, "
                     "continuing, Flags=0x%08x",
                     (unsigned)pArgs->Interface, (unsigned)pArgs->Version,
                     (unsigned)pArgs->Flags);
   }
   return sizeof(struct d3d12_device);
}

HRESULT
d3d12_device_create(D3D12DDI_HADAPTER hAdapter,
                    const D3D12DDIARG_CREATEDEVICE_0109 *pArgs)
{
   const struct d3d12_ddi_build_row *ddi_row;
   struct d3d12_device *dev;
   SIZE_T bytes;
   LONG live;
   UINT i;
   HRESULT hr;

   if (!pArgs) {
      D3D12_LOG_ONCE("null args",
                     "pfnCreateDevice: invalid argument: pArgs is NULL, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (!pArgs->hDrvDevice.pDrvPrivate) {
      D3D12_LOG_ONCE("null hDrvDevice",
                     "pfnCreateDevice: invalid argument: "
                     "pArgs->hDrvDevice.pDrvPrivate is NULL, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   ddi_row = d3d12_ddi_version_find(pArgs->Interface, pArgs->Version);
   if (ddi_row == NULL) {
      D3D12_LOG_ONCE("version",
                     "pfnCreateDevice: invalid argument: Interface=0x%08x "
                     "Version=0x%08x is not in the reported version table, "
                     "return E_INVALIDARG (0x80070057)",
                     (unsigned)pArgs->Interface, (unsigned)pArgs->Version);
      return E_INVALIDARG;
   }
   if (!pArgs->pKTCallbacks) {
      D3D12_LOG_ONCE("null pKTCallbacks",
                     "pfnCreateDevice: invalid argument: pArgs->pKTCallbacks "
                     "is NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (!pArgs->p12UMCallbacks_0062) {
      D3D12_LOG_ONCE("null p12UMCallbacks_0062",
                     "pfnCreateDevice: invalid argument: "
                     "pArgs->p12UMCallbacks_0062 is NULL, return E_INVALIDARG "
                     "(0x80070057)");
      return E_INVALIDARG;
   }
   if (pArgs->NumReserveRanges > 0 && !pArgs->pReserveRanges) {
      D3D12_LOG_ONCE("null pReserveRanges",
                     "pfnCreateDevice: invalid argument: "
                     "pArgs->pReserveRanges is NULL but "
                     "pArgs->NumReserveRanges=%u, return E_INVALIDARG "
                     "(0x80070057)",
                     (unsigned)pArgs->NumReserveRanges);
      return E_INVALIDARG;
   }
   if ((unsigned)pArgs->Flags & ~D3D12_DEVICE_KNOWN_FLAGS) {
      D3D12_LOG_ONCE("unknown flags",
                     "pfnCreateDevice: unknown flags 0x%08x (known 0x%08x), "
                     "continuing",
                     (unsigned)pArgs->Flags, D3D12_DEVICE_KNOWN_FLAGS);
   }

   dev = (struct d3d12_device *)pArgs->hDrvDevice.pDrvPrivate;
   memset(dev, 0, sizeof(*dev));
   InitializeConditionVariable(&dev->queue_list_cv);
   dev->hRTDevice = pArgs->hRTDevice;
   dev->interface = pArgs->Interface;
   dev->version = pArgs->Version;
   dev->ddi_build = ddi_row->build;
   dev->flags = pArgs->Flags;
   /* 应用特定驱动状态：真后端在建 kmod 设备那一步按运行时交来的数据块改写
    * （d3d12_device_fetch_app_state）；没有走到那一步时按"没有交来"回答。 */
   dev->app_state_status =
      D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_NOT_SPECIFIED;
   /* 适配器对象的引用由适配器入口管：pfnCreateDevice 在本函数成功后加一个，
    * pfnDestroyDevice 在 d3d12_device_destroy 之后放掉它（d3d12_adapter.c）。
    * 设备存活期间对象一直在，建命令列表经它取命令列表表的运行时句柄。 */
   dev->adapter = hAdapter.pDrvPrivate;
   dev->kt_callbacks = *pArgs->pKTCallbacks;
   /* 核心层回调按表里该档的回调版本取：0112、0116 两版是 _0062 加尾项，所以
    * 一律按 _0062 的前缀复制；档不低于 0112 时另记 pfnCreateNativeFenceCb，
    * 不低于 0116 时另记 pfnOpenNativeFenceCb。 */
   dev->um_callbacks = *pArgs->p12UMCallbacks_0062;
   if (ddi_row->callbacks >= D3D12_DEVICE_CALLBACKS_0112)
      dev->create_native_fence_cb =
         pArgs->p12UMCallbacks_0112->pfnCreateNativeFenceCb;
   if (ddi_row->callbacks >= D3D12_DEVICE_CALLBACKS_0116)
      dev->open_native_fence_cb =
         pArgs->p12UMCallbacks_0116->pfnOpenNativeFenceCb;
   /* 地址查找表随设备建拆（模块文档 rk3588gpu-win/docs/d3d12/memory/gpu-va/）：初始化在任何
    * 缓冲能建出来之前，销毁在拆 PanVK 一侧之后。 */
   d3d12_va_map_init(&dev->va_map);

   if (pArgs->NumReserveRanges > 0) {
      bytes = (SIZE_T)pArgs->NumReserveRanges *
              sizeof(*dev->reserve_ranges);
      dev->reserve_ranges = (D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE *)HeapAlloc(
         GetProcessHeap(), 0, bytes);
      if (!dev->reserve_ranges) {
         D3D12_LOG_ONCE("reserve ranges oom",
                        "pfnCreateDevice: out of memory for %u reserve ranges "
                        "(%llu bytes), return E_OUTOFMEMORY (0x8007000e)",
                        (unsigned)pArgs->NumReserveRanges,
                        (unsigned long long)bytes);
         return E_OUTOFMEMORY;
      }
      memcpy(dev->reserve_ranges, pArgs->pReserveRanges, bytes);
      dev->num_reserve_ranges = pArgs->NumReserveRanges;
      /* 合并后的范围至多与输入同条数，一次按输入条数分配。合并本身要在内部逻辑
       * 设备建成之后进行：设备地址堆的区间由它报出，见 d3d12_device_build_panvk。 */
      dev->merged_reserve_ranges = (struct d3d12_resource_va_range *)HeapAlloc(
         GetProcessHeap(), 0,
         (SIZE_T)pArgs->NumReserveRanges *
            sizeof(*dev->merged_reserve_ranges));
      if (!dev->merged_reserve_ranges) {
         HeapFree(GetProcessHeap(), 0, dev->reserve_ranges);
         dev->reserve_ranges = NULL;
         dev->num_reserve_ranges = 0;
         D3D12_LOG_ONCE(
            "merged reserve ranges oom",
            "pfnCreateDevice: out of memory for the %u merged reserve ranges "
            "(%llu bytes), return E_OUTOFMEMORY (0x8007000e)",
            (unsigned)pArgs->NumReserveRanges,
            (unsigned long long)((SIZE_T)pArgs->NumReserveRanges *
                                 sizeof(*dev->merged_reserve_ranges)));
         return E_OUTOFMEMORY;
      }
      for (i = 0; i < dev->num_reserve_ranges; i++) {
         d3d12_log("pfnCreateDevice: reserve range[%u] StartAddress=0x%016llx "
                   "SizeInBytes=0x%016llx",
                   (unsigned)i,
                   (unsigned long long)dev->reserve_ranges[i].StartAddress,
                   (unsigned long long)dev->reserve_ranges[i].SizeInBytes);
      }
   }

   /* 按步表建 PanVK 一侧的对象、预留地址范围与内部绑定布局（七步）。后端表为空
    * 说明这一档没有编 PanVK：设备建不成，写出原因（对象、字段与取值）后返回失败。 */
   dev->backend = d3d12_device_backend;
   if (dev->backend == NULL) {
      D3D12_LOG_ONCE("no backend",
                     "pfnCreateDevice: this build has no PanVK device backend, "
                     "the kmod device and the internal PanVK devices cannot be "
                     "created, return E_FAIL (0x80004005)");
      hr = E_FAIL;
   } else {
      hr = d3d12_device_build_panvk(dev);
   }
   if (FAILED(hr)) {
      /* 已建成的步由 build 拆掉了。保留地址范围的副本与合并后的数组在私有内存
       * 之外，这里要自己释放；设备对象所在的私有内存由运行时收回。 */
      if (dev->merged_reserve_ranges)
         HeapFree(GetProcessHeap(), 0, dev->merged_reserve_ranges);
      dev->merged_reserve_ranges = NULL;
      dev->num_merged_reserve_ranges = 0;
      if (dev->reserve_ranges)
         HeapFree(GetProcessHeap(), 0, dev->reserve_ranges);
      dev->reserve_ranges = NULL;
      dev->num_reserve_ranges = 0;
      return hr;
   }

   live = InterlockedIncrement(&d3d12_device_live);
   d3d12_bgp_init(dev);
   d3d12_log("pfnCreateDevice: device %p created, hRTDevice=%p, "
             "Interface=0x%08x Version=0x%08x Flags=0x%08x, reserve=%u, "
             "kmod device %p, instance %p, physical device %p, logical device "
             "%p, live=%ld, corelayer callbacks %u, create native fence cb %p, "
             "open native fence cb %p",
             (void *)dev, dev->hRTDevice.handle, (unsigned)dev->interface,
             (unsigned)dev->version, (unsigned)dev->flags,
             (unsigned)dev->num_reserve_ranges, (void *)dev->kmod_device,
             (void *)dev->instance, (void *)dev->physical_device,
             (void *)dev->logical_device, live, ddi_row->callbacks,
             (void *)dev->create_native_fence_cb,
             (void *)dev->open_native_fence_cb);
   return S_OK;
}

void
d3d12_device_destroy(D3D12DDI_HDEVICE hDevice)
{
   struct d3d12_device *dev =
      (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_device_live_counts unreleased;
   LONG dropped;
   LONG suppressed;
   LONG live;

   if (!dev) {
      D3D12_LOG_ONCE("null device handle",
                     "pfnDestroyDevice: invalid argument: hDevice is NULL");
      return;
   }
   /* 拆除次序与建立相反：内部绑定布局 → 逻辑设备 → 物理设备 → 实例 → kmod 设备
    * 与它的传输上下文（模块文档 rk3588gpu-win/docs/d3d12/backend/device-mode/ 的"建拆次序"）。
    * 布局要早于逻辑设备：四个句柄是在那块逻辑设备上建的。 */
   d3d12_log("pfnDestroyDevice: device %p tearing down: logical device %p, "
             "physical device %p, instance %p, kmod device %p",
             (void *)dev, (void *)dev->logical_device,
             (void *)dev->physical_device, (void *)dev->instance,
             (void *)dev->kmod_device);
   /* 内部计算着色器（模块文档 rk3588gpu-win/docs/d3d12/commands/dispatch/ 的微模块
    * "D12-CMD-DISP-ISH 内部计算着色器"）建在内部逻辑设备上：先于 PanVK 一侧
    * 拆除销毁，不计入设备销毁行的五类未释放计数。 */
   d3d12_internal_shaders_destroy(dev);
   /* 命令列表的 ETW 标记用的分页队列（d3d12_marker.h）：建过才有，
    * 在拆 PanVK 一侧之前销毁，此刻核心层的设备回调仍然有效。 */
   d3d12_marker_device_finish(dev);
   /* 保留资源待做的零页绑定链表：正常路径上资源都已在各自的
    * pfnDestroyHeapAndResource 里摘下；仍有残留时摘下、不绑定（此后没有队列，
    * 也不该再有 GPU 工作），写一行个数。放在拆 PanVK 一侧之前：日志行与设备锁
    * 此刻都还有效。 */
   d3d12_reserved_device_finish(dev);
   d3d12_device_teardown_panvk(dev);
   /* 地址查找表按与建立相反的次序拆：正常路径上缓冲都已在各自的
    * pfnDestroyHeapAndResource 里注销，这里有残留即是有缓冲没走正常路径。 */
   d3d12_va_map_destroy(&dev->va_map);
   /* 五类对象应由创建它们的模块在拆除过程中全部释放。残留的条数写在这里：
    * 非 0 表示有对象没被释放（模块文档 design.md 的"未释放计数"）。三种图形
    * 状态对象的计数不在这一行，只经 d3d12_device_live_objects 交出。 */
   d3d12_device_live_objects(dev, &unreleased);
   d3d12_log("pfnDestroyDevice: device %p unreleased after teardown: "
             "allocations=%u, contexts=%u, sync objects=%u, shaders=%u, "
             "pipeline states=%u",
             (void *)dev, (unsigned)unreleased.allocations,
             (unsigned)unreleased.contexts, (unsigned)unreleased.sync_objects,
             (unsigned)unreleased.shaders,
             (unsigned)unreleased.pipeline_states);
   d3d12_bgp_finish(dev);
   /* 着色器缓存的计数汇总（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/）：这台设备
    * 有过缓存活动才写一行，没有活动什么也不写。放在未释放计数行之后、释放保留
    * 地址之前：设备对象与日志此刻都还有效；缓存计数与设备上的对象无关，放在拆除
    * 之后不影响其它行。 */
   d3d12_shader_cache_finish(dev);
   /* 描述符堆的 GPU 句柄序号的回收表（模块文档
    * rk3588gpu-win/docs/d3d12/binding/descriptor-heaps/ 的"GPU 句柄"）：序号随堆对象，正常路径
    * 上每块着色器可见堆都已在自己的 pfnDestroyDescriptorHeap 里归还，这里只释放
    * 回收表本身。设备对象此刻仍然有效。 */
   free(dev->descriptor_serial_free);
   dev->descriptor_serial_free = NULL;
   dev->descriptor_serial_free_count = 0u;
   dev->descriptor_serial_free_capacity = 0u;
   if (dev->merged_reserve_ranges)
      HeapFree(GetProcessHeap(), 0, dev->merged_reserve_ranges);
   if (dev->reserve_ranges)
      HeapFree(GetProcessHeap(), 0, dev->reserve_ranges);
   /* 已移除设备的汇总（模块文档 rk3588gpu-win/docs/d3d12/integration/device-removed/）：只在移除
    * 标志置位过时写一行，说明第一次置位的地方与返回码、丢弃的批数与没再报出的次数。
    * 放在释放保留地址之后、关闭行之前：设备对象与日志此刻都还有效。 */
   if (InterlockedCompareExchange(&dev->removed, 0, 0) != 0) {
      dropped = InterlockedCompareExchange(&dev->removed_dropped, 0, 0);
      suppressed = InterlockedCompareExchange(&dev->removed_suppressed, 0, 0);
      d3d12_log("pfnDestroyDevice: device %p was removed (first at %s, "
                "HRESULT 0x%08lx): %ld batch(es) dropped, %ld error report(s) "
                "suppressed",
                (void *)dev,
                dev->removed_where != NULL ? dev->removed_where : "(none)",
                (unsigned long)dev->removed_hr, dropped, suppressed);
   }
   live = InterlockedDecrement(&d3d12_device_live);
   d3d12_log("pfnDestroyDevice: device %p destroyed, live=%ld", (void *)dev,
             live);
}

long
d3d12_device_live_count(void)
{
   return (long)InterlockedCompareExchange(&d3d12_device_live, 0, 0);
}

const struct d3d12_shader_caps *
d3d12_device_shader_caps(struct d3d12_device *dev)
{
   return dev != NULL ? &dev->shader_caps : NULL;
}

void
d3d12_device_live_add(struct d3d12_device *dev, enum d3d12_device_live_kind kind,
                      unsigned count)
{
   if (dev == NULL || (unsigned)kind >= D3D12_DEVICE_LIVE_KIND_COUNT) {
      D3D12_LOG_ONCE("invalid live add",
                     "d3d12_device_live_add: invalid argument: dev is %s, kind "
                     "is %u, the count is not changed",
                     dev == NULL ? "NULL" : "valid", (unsigned)kind);
      return;
   }
   InterlockedExchangeAdd(&dev->live[kind], (LONG)count);
}

void
d3d12_device_live_remove(struct d3d12_device *dev,
                         enum d3d12_device_live_kind kind, unsigned count)
{
   LONG left;

   if (dev == NULL || (unsigned)kind >= D3D12_DEVICE_LIVE_KIND_COUNT) {
      D3D12_LOG_ONCE("invalid live remove",
                     "d3d12_device_live_remove: invalid argument: dev is %s, "
                     "kind is %u, the count is not changed",
                     dev == NULL ? "NULL" : "valid", (unsigned)kind);
      return;
   }
   left = InterlockedExchangeAdd(&dev->live[kind], -(LONG)count) - (LONG)count;
   if (left < 0) {
      D3D12_LOG_ONCE("live count underflow",
                     "d3d12_device_live_remove: %u object(s) of kind %u released "
                     "while %ld were recorded, the count is now %ld",
                     (unsigned)count, (unsigned)kind, left + (LONG)count, left);
   }
}

void
d3d12_device_live_objects(struct d3d12_device *dev,
                          struct d3d12_device_live_counts *out)
{
   if (out == NULL)
      return;
   if (dev == NULL) {
      memset(out, 0, sizeof(*out));
      return;
   }
   out->allocations =
      (uint32_t)InterlockedCompareExchange(&dev->live[D3D12_DEVICE_LIVE_ALLOCATION],
                                           0, 0);
   out->contexts =
      (uint32_t)InterlockedCompareExchange(&dev->live[D3D12_DEVICE_LIVE_CONTEXT],
                                           0, 0);
   out->sync_objects = (uint32_t)InterlockedCompareExchange(
      &dev->live[D3D12_DEVICE_LIVE_SYNC_OBJECT], 0, 0);
   out->shaders = (uint32_t)InterlockedCompareExchange(
      &dev->live[D3D12_DEVICE_LIVE_SHADER], 0, 0);
   out->pipeline_states = (uint32_t)InterlockedCompareExchange(
      &dev->live[D3D12_DEVICE_LIVE_PIPELINE_STATE], 0, 0);
   out->blend_states = (uint32_t)InterlockedCompareExchange(
      &dev->live[D3D12_DEVICE_LIVE_BLEND_STATE], 0, 0);
   out->depth_stencil_states = (uint32_t)InterlockedCompareExchange(
      &dev->live[D3D12_DEVICE_LIVE_DEPTH_STENCIL_STATE], 0, 0);
   out->rasterizer_states = (uint32_t)InterlockedCompareExchange(
      &dev->live[D3D12_DEVICE_LIVE_RASTERIZER_STATE], 0, 0);
   out->element_layouts = (uint32_t)InterlockedCompareExchange(
      &dev->live[D3D12_DEVICE_LIVE_ELEMENT_LAYOUT], 0, 0);
}

/* ---- 描述符堆的 GPU 句柄序号
 * （模块文档 rk3588gpu-win/docs/d3d12/binding/descriptor-heaps/ 的"GPU 句柄"） ---- */

/* 回收表的容量从 8 项起、不够时加倍。第一块堆拆掉时它的序号进表，之后建的堆
 * 优先用它，因此反复建拆同一块堆不会让序号一直增长。分配与回收都只在这把锁里
 * 改四项；建堆与拆堆的其余步骤在锁外：序号只是句柄的高 32 位，改它不影响堆内存
 * 与描述符集。 */
#define D3D12_DESCRIPTOR_SERIAL_FREE_MIN 8u

bool
d3d12_device_descriptor_serial_alloc(struct d3d12_device *dev,
                                     uint32_t *out_serial)
{
   uint32_t serial;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "d3d12_device_descriptor_serial_alloc: invalid argument: "
                     "device is NULL, no serial is allocated");
      return false;
   }
   if (out_serial == NULL) {
      D3D12_LOG_ONCE("null out",
                     "d3d12_device_descriptor_serial_alloc: invalid argument: "
                     "device %p, out_serial is NULL, no serial is allocated",
                     (void *)dev);
      return false;
   }

   AcquireSRWLockExclusive(&dev->descriptor_serial_lock);
   if (dev->descriptor_serial_free_count != 0u) {
      serial =
         dev->descriptor_serial_free[--dev->descriptor_serial_free_count];
      ReleaseSRWLockExclusive(&dev->descriptor_serial_lock);
      *out_serial = serial;
      return true;
   }
   /* 序号 0 不发出（CPU 侧堆用 0 表示没有 GPU 句柄），用尽即 32 位全发过。 */
   if (dev->descriptor_serial_next == UINT32_MAX) {
      ReleaseSRWLockExclusive(&dev->descriptor_serial_lock);
      D3D12_LOG_ONCE("serial exhausted",
                     "d3d12_device_descriptor_serial_alloc: device %p: the "
                     "last serial %u is issued and the free list is empty, no "
                     "serial is allocated",
                     (void *)dev, dev->descriptor_serial_next);
      return false;
   }
   *out_serial = ++dev->descriptor_serial_next;
   ReleaseSRWLockExclusive(&dev->descriptor_serial_lock);
   return true;
}

void
d3d12_device_descriptor_serial_free(struct d3d12_device *dev,
                                    uint32_t serial)
{
   uint32_t *grown;
   uint32_t capacity;
   uint32_t count;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "d3d12_device_descriptor_serial_free: invalid argument: "
                     "device is NULL, serial %u is not returned",
                     serial);
      return;
   }
   if (serial == 0) {
      D3D12_LOG_ONCE("serial zero",
                     "d3d12_device_descriptor_serial_free: device %p: serial 0 "
                     "is the CPU side heap (no GPU handle), it is not returned",
                     (void *)dev);
      return;
   }

   AcquireSRWLockExclusive(&dev->descriptor_serial_lock);
   if (dev->descriptor_serial_free_count ==
       dev->descriptor_serial_free_capacity) {
      capacity = dev->descriptor_serial_free_capacity != 0u
                    ? dev->descriptor_serial_free_capacity * 2u
                    : D3D12_DESCRIPTOR_SERIAL_FREE_MIN;
      grown = realloc(dev->descriptor_serial_free,
                      (size_t)capacity * sizeof(*grown));
      if (grown == NULL) {
         count = dev->descriptor_serial_free_count;
         ReleaseSRWLockExclusive(&dev->descriptor_serial_lock);
         D3D12_LOG_ONCE("free list growth",
                        "d3d12_device_descriptor_serial_free: device %p: "
                        "serial %u is dropped, the free list of %u entries "
                        "cannot grow to %u entries, later heaps take a new "
                        "serial",
                        (void *)dev, serial, count, capacity);
         return;
      }
      dev->descriptor_serial_free = grown;
      dev->descriptor_serial_free_capacity = capacity;
   }
   dev->descriptor_serial_free[dev->descriptor_serial_free_count++] = serial;
   ReleaseSRWLockExclusive(&dev->descriptor_serial_lock);
}

/* ---- 设备移除（模块文档 rk3588gpu-win/docs/d3d12/integration/device-removed/） --------------- */

bool
d3d12_device_mark_removed(struct d3d12_device *dev, const char *where,
                          HRESULT hr)
{
   const char *where_text;
   const char *name;

   if (dev == NULL)
      return false;
   if (!d3d12_removed_claim(&dev->removed))
      return false;

   /* 两项记录由认领成功的这一次写：其余线程置位失败时读到的是这里写下的值。 */
   where_text = where != NULL ? where : "(none)";
   dev->removed_where = where_text;
   dev->removed_hr = hr;
   name = d3d12_removed_hr_name(hr);
   d3d12_log("device %p removed: first seen at %s, HRESULT 0x%08lx (%s); "
             "later submissions are dropped and reported at most once",
             (void *)dev, where_text, (unsigned long)hr,
             name != NULL ? name : "other");
   /* rk3588gpu-win（UMC-KMOD.T564）：设备移除是崩溃窗口的开头，主日志可能已被
    * 64 MiB 上限拦死，这里把关键通道的各类 totals 与环形缓冲（每类最后 64 条
    * 明细）倾出去，进程随后被杀也留下故障前最后一段的建堆/BO 账。 */
   pan_wddm_keylog_summary("device-removed", 1);
   return true;
}

bool
d3d12_device_is_removed(struct d3d12_device *dev)
{
   if (dev == NULL)
      return false;
   if (InterlockedCompareExchange(&dev->removed, 0, 0) != 0)
      return true;
   if (dev->backend == NULL || dev->backend->device_lost == NULL)
      return false;
   if (!dev->backend->device_lost(dev))
      return false;
   /* 后端报丢失：置位并写一行，置位的认领失败与否都不影响这里回真。 */
   d3d12_device_mark_removed(dev, "backend device_lost",
                             DXGI_ERROR_DEVICE_REMOVED);
   return true;
}

bool
d3d12_device_claim_removed_report(struct d3d12_device *dev)
{
   if (dev == NULL)
      return false;
   if (d3d12_removed_claim(&dev->removed_reported))
      return true;
   InterlockedIncrement(&dev->removed_suppressed);
   return false;
}

void
d3d12_device_note_removed_drop(struct d3d12_device *dev)
{
   if (dev == NULL)
      return;
   InterlockedIncrement(&dev->removed_dropped);
}

void
d3d12_device_note_callback_hr(struct d3d12_device *dev, const char *callback,
                              HRESULT hr)
{
   if (dev == NULL)
      return;
   if (!d3d12_removed_hr_means_removed(hr))
      return;
   d3d12_device_mark_removed(dev, callback != NULL ? callback : "(none)", hr);
}

void
d3d12_device_clear_removed_for_test(struct d3d12_device *dev)
{
   if (dev == NULL)
      return;
   InterlockedExchange(&dev->removed, 0);
   InterlockedExchange(&dev->removed_reported, 0);
   InterlockedExchange(&dev->removed_dropped, 0);
   InterlockedExchange(&dev->removed_suppressed, 0);
   InterlockedExchange(&dev->removed_drop_logged, 0);
   dev->removed_where = NULL;
   dev->removed_hr = S_OK;
}

bool
d3d12_device_claim_removed_drop_log(struct d3d12_device *dev)
{
   if (dev == NULL)
      return false;
   return d3d12_removed_claim(&dev->removed_drop_logged);
}
