/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 文档：D12-PVK-DEV
 * D12-X12-ISTAT（rk3588gpu-win/docs/d3d12/cmd-12x/indirect-state/）
 *
 * 设备后端表的命令一节：建、复位与拆一个 PanVK 命令池，从池里取用（含复用
 * 句柄）与结束一张命令缓冲，往里录一条全局内存屏障、一次缓冲拷贝、一次缓冲
 * 更新、一次缓冲填充、一次时间戳、一次查询结果复制、一次查询的开始与结束，绑
 * 一个计算着色器，一次直接派发与一次间接派发、一次改状态的间接派发、一次设或清
 * 谓词，绑四个变换反馈缓冲、开始与结束一次变换反馈，另建与拆一个查询池、在主机
 * 上复位查询池的一段。
 * 前端（命令池、命令列表与后续各命令模块）
 * 经这张表调 PanVK 一侧，本文件只做四件事：
 *
 * - 各函数转给 panvk_d3d12.h"命令"一节的同名入口，参数原样传递；池、
 *   命令缓冲、查询池、缓冲与着色器句柄按不透明指针传，本文件不读写它们的
 *   字段。查询类型与统计位是前端自己的常量（d3d12_device.h 的
 *   D3D12_QUERY_KIND_*），在这里换算成 VkQueryType 与
 *   VkQueryPipelineStatisticFlags 交下去，相等由下面的编译期断言核对。
 *   改状态的间接派发一项的补丁描述是例外：前端的结构经 d3d12_panvk_istat_desc
 *   （d3d12_panvk_backend.h）逐字段换成 PanVK 一侧的，两份不要求布局相同。
 * - VkResult 折算成 HRESULT 按 d3d12_device_backend.h"命令"一节的规则：内存不足折算成
 *   E_OUTOFMEMORY，其余失败折算成 E_FAIL。失败原因由 PanVK 一侧写出，本文件
 *   只在设备或内部逻辑设备不在时写一行原因（与内存一节同一道检查）。
 * - 阶段与访问掩码（cmd_barrier 的四个 64 位参数）是 d3d12_cmd_rules.h 的
 *   D3D12_CMD_STAGE_* 与 D3D12_CMD_ACCESS_*，取值与 Vulkan 的
 *   VkPipelineStageFlagBits2、VkAccessFlagBits2 逐位相同，按原样交给屏障入口；
 *   两处的相等由下面的编译期断言核对，Vulkan 一侧改位时这里编译失败。
 * - 同一个池的取用、结束与复位由前端串行化（D3D12 的分配器与录制中的列表由
 *   应用外部同步），本文件不加锁。
 *
 * 池建在内部逻辑设备上，拆池必须早于拆内部逻辑设备（模块文档
 * rk3588gpu-win/docs/d3d12/backend/device-mode/）。本文件只被 D3D12 驱动编译
 * （src/panfrost/d3d12/meson.build 的一份静态库），Vulkan 驱动那一档的编译
 * 单元与产物不因本文件改变。
 */

/* 后端各项的原型、返回码折算、设备检查、句柄与格式换算，以及 PanVK 一侧的接口头
 * panvk_d3d12.h（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）。定义与原型的签名
 * 不一致时编译失败。 */
#include "d3d12_panvk_backend.h"

/* 阶段与访问常量（D3D12_CMD_STAGE_*、D3D12_CMD_ACCESS_*）。这个头只依赖
 * d3d12umddi.h 的类型与 d3d12_queue_rules.h，不引 PanVK 的内部头。 */
#include "d3d12_cmd_rules.h"

/* 管线统计位（D3D12_QUERY_STAT_*）与结果结构的字段次序。这个头同样不引 Vulkan
 * 头，11 个位的数值与 Vulkan 的相等由下面的编译期断言核对。 */
#include "d3d12_query_rules.h"

/* 变换反馈的槽数：三个入口都按四个槽换算句柄数组。D3D12 的
 * D3D12_SO_BUFFER_SLOT_COUNT 与 D3D12_SO_STREAM_COUNT 都是 4。 */
#define D3D12_PANVK_XFB_SLOTS 4u

/*
 * 阶段与访问掩码的编译期断言。D3D12_CMD_STAGE_* 对 VkPipelineStageFlagBits2、
 * D3D12_CMD_ACCESS_* 对 VkAccessFlagBits2 逐个核对；光线追踪的构建与拷贝两个
 * 阶段、加速结构的读与写两个访问在 d3d12_cmd_rules.h 里也有定义，一并核对；
 * 视频等其余本驱动用不到的位没有定义，这里不核对。Vulkan 的 64 位标志位在
 * vulkan_core.h 里是 static const 常量对象，clang 按常量折叠进断言。
 */
_Static_assert(D3D12_CMD_STAGE_NONE == VK_PIPELINE_STAGE_2_NONE,
               "stage none equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_TOP_OF_PIPE == VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
               "stage top of pipe equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_DRAW_INDIRECT == VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
               "stage draw indirect equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_VERTEX_INPUT == VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT,
               "stage vertex input equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_VERTEX_SHADER == VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
               "stage vertex shader equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_TESSELLATION_CONTROL_SHADER ==
                  VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT,
               "stage tessellation control shader equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_TESSELLATION_EVALUATION_SHADER ==
                  VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT,
               "stage tessellation evaluation shader equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_GEOMETRY_SHADER == VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT,
               "stage geometry shader equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_FRAGMENT_SHADER == VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
               "stage fragment shader equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_EARLY_FRAGMENT_TESTS ==
                  VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT,
               "stage early fragment tests equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_LATE_FRAGMENT_TESTS == VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
               "stage late fragment tests equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT ==
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
               "stage color attachment output equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_COMPUTE_SHADER == VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
               "stage compute shader equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_ALL_TRANSFER == VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
               "stage all transfer equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_BOTTOM_OF_PIPE == VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
               "stage bottom of pipe equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_HOST == VK_PIPELINE_STAGE_2_HOST_BIT,
               "stage host equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_ALL_GRAPHICS == VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT,
               "stage all graphics equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_ALL_COMMANDS == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
               "stage all commands equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_CONDITIONAL_RENDERING ==
                  VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT,
               "stage conditional rendering equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_COPY == VK_PIPELINE_STAGE_2_COPY_BIT,
               "stage copy equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_RESOLVE == VK_PIPELINE_STAGE_2_RESOLVE_BIT,
               "stage resolve equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_BLIT == VK_PIPELINE_STAGE_2_BLIT_BIT,
               "stage blit equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_CLEAR == VK_PIPELINE_STAGE_2_CLEAR_BIT,
               "stage clear equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_INDEX_INPUT == VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT,
               "stage index input equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_VERTEX_ATTRIBUTE_INPUT ==
                  VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT,
               "stage vertex attribute input equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS ==
                  VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT,
               "stage pre-rasterization shaders equals VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_TRANSFORM_FEEDBACK ==
                  VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT,
               "stage transform feedback equals VkPipelineStageFlagBits2");

_Static_assert(D3D12_CMD_ACCESS_NONE == VK_ACCESS_2_NONE,
               "access none equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_INDIRECT_COMMAND_READ == VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
               "access indirect command read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_INDEX_READ == VK_ACCESS_2_INDEX_READ_BIT,
               "access index read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_VERTEX_ATTRIBUTE_READ == VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT,
               "access vertex attribute read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_UNIFORM_READ == VK_ACCESS_2_UNIFORM_READ_BIT,
               "access uniform read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_INPUT_ATTACHMENT_READ == VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT,
               "access input attachment read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_SHADER_READ == VK_ACCESS_2_SHADER_READ_BIT,
               "access shader read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_SHADER_WRITE == VK_ACCESS_2_SHADER_WRITE_BIT,
               "access shader write equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ == VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
               "access color attachment read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
               "access color attachment write equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ ==
                  VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
               "access depth stencil attachment read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE ==
                  VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
               "access depth stencil attachment write equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_TRANSFER_READ == VK_ACCESS_2_TRANSFER_READ_BIT,
               "access transfer read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_TRANSFER_WRITE == VK_ACCESS_2_TRANSFER_WRITE_BIT,
               "access transfer write equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_HOST_READ == VK_ACCESS_2_HOST_READ_BIT,
               "access host read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_HOST_WRITE == VK_ACCESS_2_HOST_WRITE_BIT,
               "access host write equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_MEMORY_READ == VK_ACCESS_2_MEMORY_READ_BIT,
               "access memory read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_MEMORY_WRITE == VK_ACCESS_2_MEMORY_WRITE_BIT,
               "access memory write equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_CONDITIONAL_RENDERING_READ ==
                  VK_ACCESS_2_CONDITIONAL_RENDERING_READ_BIT_EXT,
               "access conditional rendering read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_SHADER_SAMPLED_READ == VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
               "access shader sampled read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_SHADER_STORAGE_READ == VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
               "access shader storage read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_SHADER_STORAGE_WRITE == VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
               "access shader storage write equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_WRITE ==
                  VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT,
               "access transform feedback write equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ ==
                  VK_ACCESS_2_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT,
               "access transform feedback counter read equals "
               "VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE ==
                  VK_ACCESS_2_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT,
               "access transform feedback counter write equals "
               "VkAccessFlagBits2");
_Static_assert(D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_BUILD ==
                  VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
               "stage acceleration structure build equals "
               "VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_COPY ==
                  VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_COPY_BIT_KHR,
               "stage acceleration structure copy equals "
               "VkPipelineStageFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_READ ==
                  VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR,
               "access acceleration structure read equals VkAccessFlagBits2");
_Static_assert(D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_WRITE ==
                  VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
               "access acceleration structure write equals VkAccessFlagBits2");

/*
 * 查询类型的编译期断言。D3D12_QUERY_KIND_*（d3d12_device.h）对 VkQueryType
 * 逐个核对：前端传类型与统计位，本文件只做换算，Vulkan 一侧改枚举值时这里编译
 * 失败。
 */
_Static_assert(D3D12_QUERY_KIND_OCCLUSION == VK_QUERY_TYPE_OCCLUSION,
               "query kind occlusion equals VkQueryType");
_Static_assert(D3D12_QUERY_KIND_PIPELINE_STATISTICS ==
                  VK_QUERY_TYPE_PIPELINE_STATISTICS,
               "query kind pipeline statistics equals VkQueryType");
_Static_assert(D3D12_QUERY_KIND_TIMESTAMP == VK_QUERY_TYPE_TIMESTAMP,
               "query kind timestamp equals VkQueryType");
_Static_assert(D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM ==
                  VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT,
               "query kind transform feedback stream equals VkQueryType");

/*
 * 管线统计位的编译期断言。D3D12_QUERY_STAT_*（d3d12_query_rules.h）与
 * VkQueryPipelineStatisticFlagBits 的前 11 位在这里逐个核对；位 11、12（放大与
 * 网格调用数）与网格图元的查询类型由 d3d12_query_rules_test 核对。统计池按 13 位
 * 计数，复制结果时 Vulkan 从低位到高位把计数写进 D3D12 的 13 个 UINT64 字段。
 */
_Static_assert(D3D12_QUERY_STAT_INPUT_ASSEMBLY_VERTICES ==
                  VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT,
               "statistics input assembly vertices equals Vulkan");
_Static_assert(D3D12_QUERY_STAT_INPUT_ASSEMBLY_PRIMITIVES ==
                  VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT,
               "statistics input assembly primitives equals Vulkan");
_Static_assert(D3D12_QUERY_STAT_VERTEX_SHADER_INVOCATIONS ==
                  VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT,
               "statistics vertex shader invocations equals Vulkan");
_Static_assert(D3D12_QUERY_STAT_GEOMETRY_SHADER_INVOCATIONS ==
                  VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_INVOCATIONS_BIT,
               "statistics geometry shader invocations equals Vulkan");
_Static_assert(D3D12_QUERY_STAT_GEOMETRY_SHADER_PRIMITIVES ==
                  VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_PRIMITIVES_BIT,
               "statistics geometry shader primitives equals Vulkan");
_Static_assert(D3D12_QUERY_STAT_CLIPPING_INVOCATIONS ==
                  VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT,
               "statistics clipping invocations equals Vulkan");
_Static_assert(D3D12_QUERY_STAT_CLIPPING_PRIMITIVES ==
                  VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT,
               "statistics clipping primitives equals Vulkan");
_Static_assert(D3D12_QUERY_STAT_FRAGMENT_SHADER_INVOCATIONS ==
                  VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT,
               "statistics fragment shader invocations equals Vulkan");
_Static_assert(D3D12_QUERY_STAT_TESSELLATION_CONTROL_SHADER_PATCHES ==
                  VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_CONTROL_SHADER_PATCHES_BIT,
               "statistics tessellation control shader patches equals Vulkan");
_Static_assert(
   D3D12_QUERY_STAT_TESSELLATION_EVALUATION_SHADER_INVOCATIONS ==
      VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_EVALUATION_SHADER_INVOCATIONS_BIT,
   "statistics tessellation evaluation shader invocations equals Vulkan");
_Static_assert(D3D12_QUERY_STAT_COMPUTE_SHADER_INVOCATIONS ==
                  VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT,
               "statistics compute shader invocations equals Vulkan");
_Static_assert(D3D12_QUERY_STAT_ALL ==
                  (VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT |
                   VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT |
                   VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
                   VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_INVOCATIONS_BIT |
                   VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_PRIMITIVES_BIT |
                   VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT |
                   VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT |
                   VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT |
                   VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_CONTROL_SHADER_PATCHES_BIT |
                   VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_EVALUATION_SHADER_INVOCATIONS_BIT |
                   VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT),
               "all statistics bits equal the Vulkan bits");

/*
 * 间接执行改状态的两项（cmd_draw_indirect_state 与 cmd_dispatch_indirect_state，
 * 模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/indirect-state/）的补丁项：前端的取值与 PanVK 一侧
 * （panvk_d3d12.h）同值。前端建的补丁表由 PanVK 按它自己的上限核对。补丁项的布局
 * 与补丁描述的换算（d3d12_panvk_istat_desc）及其断言在 d3d12_panvk_backend.h。
 */
_Static_assert(D3D12_ISTAT_PUSH32 == PANVK_D3D12_ISTAT_PUSH32 &&
                  D3D12_ISTAT_INCR == PANVK_D3D12_ISTAT_INCR &&
                  D3D12_ISTAT_VB == PANVK_D3D12_ISTAT_VB &&
                  D3D12_ISTAT_IB == PANVK_D3D12_ISTAT_IB,
               "the istat op kinds match PanVK");
_Static_assert(D3D12_ISTAT_MAX_OPS == PANVK_D3D12_ISTAT_MAX_OPS,
               "the istat op limit matches PanVK");

HRESULT
d3d12_panvk_cmd_pool_create(struct d3d12_device *dev, void **out_pool)
{
   VkResult result;

   if (out_pool != NULL)
      *out_pool = NULL;
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   result = panvk_d3d12_internal_cmd_pool_create(dev->logical_device,
                                                 out_pool);
   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnCreateCommandPool: cannot create the PanVK command "
                      "pool (VkResult %d, HRESULT 0x%08lx)",
                      (int)result,
                      (unsigned long)d3d12_panvk_hr(result));
      return d3d12_panvk_hr(result);
   }
   return S_OK;
}

HRESULT
d3d12_panvk_cmd_pool_reset(struct d3d12_device *dev, void *pool)
{
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   result = panvk_d3d12_internal_cmd_pool_reset(dev->logical_device, pool);
   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnResetCommandPool: cannot reset the PanVK command "
                      "pool %p (VkResult %d, HRESULT 0x%08lx)",
                      pool, (int)result,
                      (unsigned long)d3d12_panvk_hr(result));
      return d3d12_panvk_hr(result);
   }
   return S_OK;
}

void
d3d12_panvk_cmd_pool_destroy(struct d3d12_device *dev, void *pool)
{
   /* 池对象记下建池时的逻辑设备，PanVK 一侧拆它时用记下的那一个；设备不在时
    * 没有可转交的入口，什么也不做（拆逻辑设备已经连带收回全部池）。 */
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return;

   panvk_d3d12_internal_cmd_pool_destroy(dev->logical_device, pool);
}

HRESULT
d3d12_panvk_cmdbuf_acquire(struct d3d12_device *dev, void *pool, void *reuse,
                           void **out_cmdbuf)
{
   VkResult result;

   if (out_cmdbuf != NULL)
      *out_cmdbuf = NULL;
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   result = panvk_d3d12_internal_cmdbuf_acquire(dev->logical_device, pool,
                                                reuse, out_cmdbuf);
   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnResetCommandList: cannot acquire a command buffer "
                      "from the PanVK command pool %p (VkResult %d, HRESULT "
                      "0x%08lx)",
                      pool, (int)result,
                      (unsigned long)d3d12_panvk_hr(result));
      return d3d12_panvk_hr(result);
   }
   return S_OK;
}

HRESULT
d3d12_panvk_cmdbuf_end(struct d3d12_device *dev, void *cmdbuf)
{
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   result = panvk_d3d12_internal_cmdbuf_end(dev->logical_device, cmdbuf);
   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnCloseCommandList: cannot end the command buffer %p "
                      "(VkResult %d, HRESULT 0x%08lx)",
                      cmdbuf, (int)result,
                      (unsigned long)d3d12_panvk_hr(result));
      return d3d12_panvk_hr(result);
   }
   return S_OK;
}

HRESULT
d3d12_panvk_cmd_barrier(struct d3d12_device *dev, void *cmdbuf,
                        uint64_t src_stages, uint64_t src_access,
                        uint64_t dst_stages, uint64_t dst_access)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* 掩码与 Vulkan 的位逐位相同（上面的编译期断言核对），按原样转交。 */
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_barrier(
      dev->logical_device, cmdbuf, src_stages, src_access, dst_stages,
      dst_access));
}

HRESULT
d3d12_panvk_cmd_copy_buffer(struct d3d12_device *dev, void *cmdbuf,
                            void *dst_buffer, uint64_t dst_offset,
                            void *src_buffer, uint64_t src_offset,
                            uint64_t size)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* 缓冲句柄是内存一节建缓冲交回的 VkBuffer，按不透明指针存与传，交给 PanVK
    * 之前经 D3D12_PANVK_TO_VK 换回句柄（32 位目标上句柄是 uint64_t）。 */
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_copy_buffer(
      dev->logical_device, cmdbuf, D3D12_PANVK_TO_VK(VkBuffer, dst_buffer),
      dst_offset, D3D12_PANVK_TO_VK(VkBuffer, src_buffer), src_offset, size));
}

HRESULT
d3d12_panvk_cmd_update_buffer(struct d3d12_device *dev, void *cmdbuf,
                              void *buffer, uint64_t offset, uint64_t size,
                              const void *data)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_update_buffer(
      dev->logical_device, cmdbuf, D3D12_PANVK_TO_VK(VkBuffer, buffer), offset,
      size, data));
}

HRESULT
d3d12_panvk_cmd_fill_buffer(struct d3d12_device *dev, void *cmdbuf,
                            void *buffer, uint64_t offset, uint64_t size,
                            uint32_t value)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_fill_buffer(
      dev->logical_device, cmdbuf, D3D12_PANVK_TO_VK(VkBuffer, buffer), offset,
      size, value));
}

HRESULT
d3d12_panvk_query_pool_create(struct d3d12_device *dev, uint32_t kind,
                              uint32_t count, uint32_t statistics,
                              void **out_pool)
{
   VkResult result;

   if (out_pool != NULL)
      *out_pool = NULL;
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* 类型与统计位按前端给的取值交下去：TIMESTAMP 与 COPY_QUEUE_TIMESTAMP 两类
    * 查询堆用 D3D12_QUERY_KIND_TIMESTAMP 与统计位 0，遮挡堆与命令池的遮挡查询槽
    * 用 D3D12_QUERY_KIND_OCCLUSION 与 0，流输出统计与命令池的变换反馈查询槽用
    * D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM 与 0，两类管线统计堆用
    * D3D12_QUERY_KIND_PIPELINE_STATISTICS 与非 0 的统计位，管线统计 1 的网格图元
    * 池用 D3D12_QUERY_KIND_MESH_PRIMITIVES_GENERATED 与 0。取值不在五类类型里、
    * 统计位与类型不配、内部设备没有启用 pipelineStatisticsQuery、变换反馈或
    * meshShaderQueries（统计位 11、12 与网格图元池都要最后一项）时，由 PanVK
    * 一侧写原因并回失败。 */
   result = panvk_d3d12_internal_query_pool_create(
      dev->logical_device, (VkQueryType)kind, count,
      (VkQueryPipelineStatisticFlags)statistics, out_pool);
   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnCreateQueryHeap: cannot create the PanVK query "
                      "pool (VkResult %d, HRESULT 0x%08lx, query kind %u, "
                      "count %u, statistics 0x%x)",
                      (int)result,
                      (unsigned long)d3d12_panvk_hr(result), (unsigned)kind,
                      (unsigned)count, (unsigned)statistics);
      return d3d12_panvk_hr(result);
   }
   return S_OK;
}

void
d3d12_panvk_query_pool_destroy(struct d3d12_device *dev, void *pool)
{
   /* 同 cmd_pool_destroy：池对象记下建它时的逻辑设备；设备不在时没有可转交
    * 的入口，什么也不做（拆逻辑设备已经连带收回全部查询池）。 */
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return;

   panvk_d3d12_internal_query_pool_destroy(dev->logical_device, pool);
}

HRESULT
d3d12_panvk_query_pool_reset(struct d3d12_device *dev, void *pool,
                             uint32_t first, uint32_t count)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* 主机上的复位（vkResetQueryPool），要求内部逻辑设备启用 hostQueryReset：
    * 建内部逻辑设备时按物理设备的报告启用，不报告时这一项不启用、复位不合法，
    * 因此上游按同一份报告决定是否用到本项。first 加 count 越过池的下标范围由
    * 调用方按堆的查询个数核对。 */
   return d3d12_panvk_hr(
      panvk_d3d12_internal_query_pool_reset(dev->logical_device, pool, first,
                                           count));
}

HRESULT
d3d12_panvk_cmd_write_timestamp(struct d3d12_device *dev, void *cmdbuf,
                                void *pool, uint32_t index)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_write_timestamp(
      dev->logical_device, cmdbuf, pool, index));
}

HRESULT
d3d12_panvk_cmd_begin_query(struct d3d12_device *dev, void *cmdbuf, void *pool,
                            uint32_t index, bool precise, bool reset,
                            uint32_t stream)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* precise 置精确位（遮挡查询逐个样本计数）；reset 为真时交下去的那一侧先
    * 复位这一个槽再开始。遮挡的段在渲染通道内开始，那时命令缓冲里的复位不合法，
    * 调用方传假，复位靠查询池在主机上做过。stream 是流输出统计的流号，其余池传
    * 0；池的种类与流号的搭配由 PanVK 一侧核对，不为 0 时写原因回失败。 */
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_begin_query(
      dev->logical_device, cmdbuf, pool, index, precise, reset, stream));
}

HRESULT
d3d12_panvk_cmd_end_query(struct d3d12_device *dev, void *cmdbuf, void *pool,
                          uint32_t index, uint32_t stream)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* stream 与开始入口的同一参数相同。 */
   return d3d12_panvk_hr(
      panvk_d3d12_internal_cmd_end_query(dev->logical_device, cmdbuf, pool,
                                         index, stream));
}

HRESULT
d3d12_panvk_cmd_copy_query_results(struct d3d12_device *dev, void *cmdbuf,
                                   void *pool, uint32_t first, uint32_t count,
                                   void *buffer, uint64_t offset,
                                   uint64_t stride)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* 步长是一项结果占的字节数，按调用方给的取值交下去：时间戳与遮挡堆传 8，
    * 管线统计传 88，管线统计 1 传 112。步长不是 8 的倍数或小于该池一项结果时
    * PanVK 一侧写原因并回失败。 */
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_copy_query_results(
      dev->logical_device, cmdbuf, pool, first, count,
      D3D12_PANVK_TO_VK(VkBuffer, buffer), offset, stride));
}

HRESULT
d3d12_panvk_cmd_bind_compute_shader(struct d3d12_device *dev, void *cmdbuf,
                                    void *shader)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* 着色器句柄是编译入口交出的 panvk_shader 对象，按不透明指针转回它的类型；
    * 绑定入口只记下指针，不增减引用。 */
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_bind_compute_shader(
      dev->logical_device, cmdbuf, (struct panvk_shader *)shader));
}

HRESULT
d3d12_panvk_cmd_dispatch(struct d3d12_device *dev, void *cmdbuf, uint32_t x,
                         uint32_t y, uint32_t z)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_dispatch(
      dev->logical_device, cmdbuf, x, y, z));
}

HRESULT
d3d12_panvk_cmd_dispatch_indirect(struct d3d12_device *dev, void *cmdbuf,
                                  void *buffer, uint64_t offset)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_dispatch_indirect(
      dev->logical_device, cmdbuf, D3D12_PANVK_TO_VK(VkBuffer, buffer), offset));
}

/* 间接执行改状态的派发：补丁描述经 d3d12_panvk_istat_desc 换成 PanVK 一侧的一份，
 * 与 d3d12_draw_panvk.c 的绘制一项同一个函数。desc 与它指向的表只在本次调用期间
 * 读取；desc 为空时按空指针交下去，由 PanVK 一侧写原因拒绝。 */
HRESULT
d3d12_panvk_cmd_dispatch_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, void *args_buffer,
   uint64_t args_offset, uint32_t args_stride, void *buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count, const struct d3d12_istat_desc *desc)
{
   struct panvk_d3d12_istat_desc vk_desc;
   const struct panvk_d3d12_istat_desc *vk_desc_ptr = NULL;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (desc != NULL) {
      vk_desc = d3d12_panvk_istat_desc(desc);
      vk_desc_ptr = &vk_desc;
   }

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_dispatch_indirect_state(
      dev->logical_device, cmdbuf, D3D12_PANVK_TO_VK(VkBuffer, args_buffer),
      args_offset, args_stride, D3D12_PANVK_TO_VK(VkBuffer, buffer), offset,
      stride, max_count, vk_desc_ptr));
}

HRESULT
d3d12_panvk_cmd_set_predicate(struct d3d12_device *dev, void *cmdbuf,
                              void *buffer, uint64_t offset, bool cover_meta)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* 谓词缓冲按不透明指针传：空句柄表示清掉谓词，此时 PanVK 一侧不看偏移与
    * 覆盖位。快照由调用方在设之前解析进这块缓冲（d3d12_device_backend.h 的"命令"
    * 一节）。 */
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_predicate(
      dev->logical_device, cmdbuf, D3D12_PANVK_TO_VK(VkBuffer, buffer), offset,
      cover_meta));
}

/* 绑四个变换反馈缓冲：四个句柄逐个换算到局部的 VkBuffer 数组（32 位目标上句柄
 * 是 8 字节，不能整块强转）。空句柄原样交下去，PanVK 一侧把它换成内部设备的
 * 16 字节空缓冲、偏移 0、大小 0，按"不捕获"处理。偏移与大小的越界核算在调用方
 * （四个槽与流输出表项一一对应）。三个数组都必须给出：为空时写原因回失败，
 * 因为换算要先读它们。 */
HRESULT
d3d12_panvk_cmd_bind_xfb_buffers(struct d3d12_device *dev, void *cmdbuf,
                                 void *const buffers[4],
                                 const uint64_t offsets[4],
                                 const uint64_t sizes[4])
{
   VkBuffer vk_buffers[D3D12_PANVK_XFB_SLOTS];
   uint32_t i;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (buffers == NULL || offsets == NULL || sizes == NULL) {
      D3D12_LOG_ONCE("xfb buffers arguments",
                     "%s: cannot bind the four stream output slots: buffers is "
                     "%p, offsets is %p, sizes is %p, all three are required, "
                     "return E_FAIL (0x80004005)",
                     __func__, (const void *)buffers, (const void *)offsets,
                     (const void *)sizes);
      return E_FAIL;
   }

   for (i = 0; i < D3D12_PANVK_XFB_SLOTS; i++)
      vk_buffers[i] = D3D12_PANVK_TO_VK(VkBuffer, buffers[i]);
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_bind_xfb_buffers(
      dev->logical_device, cmdbuf, vk_buffers, offsets, sizes));
}

/* 开始与结束一次变换反馈：四个计数缓冲的句柄逐个换算（空句柄表示这一路从 0
 * 字节开始计数，PanVK 一侧照空句柄交下去）。计数偏移可以为空，为空时每项按 0
 * 算；不为空的偏移是 4 的倍数，不是时由 PanVK 一侧写原因回失败。 */
static HRESULT
d3d12_panvk_cmd_xfb(struct d3d12_device *dev, void *cmdbuf,
                    void *const counters[4],
                    const uint64_t counter_offsets[4], bool begin)
{
   VkBuffer vk_counters[D3D12_PANVK_XFB_SLOTS];
   uint32_t i;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (counters == NULL) {
      D3D12_LOG_ONCE("xfb counters arguments",
                     "%s: cannot %s transform feedback: counters is NULL, "
                     "return E_FAIL (0x80004005)",
                     __func__, begin ? "begin" : "end");
      return E_FAIL;
   }

   for (i = 0; i < D3D12_PANVK_XFB_SLOTS; i++)
      vk_counters[i] = D3D12_PANVK_TO_VK(VkBuffer, counters[i]);
   return begin
             ? d3d12_panvk_hr(panvk_d3d12_internal_cmd_begin_xfb(
                  dev->logical_device, cmdbuf, vk_counters, counter_offsets))
             : d3d12_panvk_hr(panvk_d3d12_internal_cmd_end_xfb(
                  dev->logical_device, cmdbuf, vk_counters, counter_offsets));
}

HRESULT
d3d12_panvk_cmd_begin_xfb(struct d3d12_device *dev, void *cmdbuf,
                          void *const counters[4],
                          const uint64_t counter_offsets[4])
{
   return d3d12_panvk_cmd_xfb(dev, cmdbuf, counters, counter_offsets, true);
}

HRESULT
d3d12_panvk_cmd_end_xfb(struct d3d12_device *dev, void *cmdbuf,
                        void *const counters[4],
                        const uint64_t counter_offsets[4])
{
   return d3d12_panvk_cmd_xfb(dev, cmdbuf, counters, counter_offsets, false);
}
