/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ、VK-CMD-COND
 */

/* 光追的三种派发：vkCmdTraceRaysKHR、vkCmdTraceRaysIndirectKHR 与
 * vkCmdTraceRaysIndirect2KHR。
 *
 * 三种派发都走"命令缓冲内存里的一整份 VkTraceRaysIndirectCommand2KHR（四份着色器
 * 表的地址、大小、步长与三个维度）+ 一次计算派发"：
 *   - RADV 的 radv_upload_trace_rays_params、radv_CmdTraceRaysKHR 与
 *     radv_CmdTraceRaysIndirect2KHR（mesa:src/amd/vulkan/radv_cmd_buffer.c 第
 *     14051～14090、14153～14192 行）；
 *   - lavapipe 的 handle_trace_rays、handle_trace_rays_indirect 与
 *     handle_trace_rays_indirect2（mesa:src/gallium/frontends/lavapipe/lvp_execute.c
 *     第 4586～4668 行）。
 *
 * 与参考不同处：
 *   - 派发不是"一个工作组一条光线"：光线数折成 16 个线程一组的工作组网格，组数与
 *     线性下标在 panvk_rt_launch.h 的纯函数里算，着色器把线性下标折回三个维度
 *     （设计第 4、6 条）。RADV 直接把三个维度当组数发，是因为它的着色器一个工作组
 *     跑一条光线；
 *   - 两种间接派发的三个维度只在 GPU 上，录制时读不到：lavapipe 在 CPU 上把应用的
 *     结构拷进驱动表、RADV 让硬件按线程数派发，本驱动的命令流没有乘除与移位，因此
 *     由一份单线程的内部计算着色器读三个维度、算成组数写进命令缓冲内存，再走现有的
 *     间接计算派发（设计第 6 条，panvk_rt_build_groups_shader）；
 *   - 直接派发里三维之积超过 maxRayDispatchInvocationCount 时拒绝派发并写一行原因
 *     （两份参考都不检查，属应用的错误）。间接派发的三个维度只在 GPU 上，换算着色器
 *     把越限与为 0 一并按"组数为 0"处理，即不派发；
 *   - 绑定点的状态互换是本驱动独有（设计第 7 条）：派发期间把 state.compute 与
 *     state.rt 整份互换，现有的计算派发路径读到的就是光追一组；派发后换回，两组
 *     全标脏。
 *
 * 换算着色器用 nir_builder 写、经 vk_meta 建管线，照第一阶段
 * panvk_vX_acceleration_structure.c 建内部计算管线的写法（同一个 device->meta，
 * key 接在它的后面）；不进 libpan 预编译，不改 src/panfrost/lib/。
 *
 * 栈与每线程 TLS：循环调度路径的栈编在着色器的暂存区里（容量在建管线时定下，见
 * panvk_rt_stack.h），每线程 TLS 就是编出着色器的 info.tls_size，由现有的计算派发
 * 路径仍然写进 TLS 描述符，本文件不改动它。应用给的栈大小不决定任何分配，与
 * lavapipe 相同（lvp_execute.c 对 VK_CMD_SET_RAY_TRACING_PIPELINE_STACK_SIZE_KHR 不做
 * 任何事，lvp_ray_tracing_pipeline.c 第 1105 行的注释："We can not support dynamic
 * stack sizes, assume the worst."）：栈容量已按调用深度的上限与 31 层可调用着色器
 * 算足。栈大小在绑定时记进命令缓冲——管线不带动态状态时是建管线时按规范公式算好的
 * 缺省值，带 VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR 时是这条命令缓冲
 * 调用 vkCmdSetRayTracingPipelineStackSizeKHR 给的值（那个入口在本文件末尾）——只
 * 用于一项诊断：超过栈容量时仍然派发，写一次警告（管线、栈大小与容量），说明比
 * 编进去的栈更深的调用嵌套不受支持。
 *
 * 拒绝的原因按 tasks/process.md 第 4 节只写第一次，之后只计数（计数只用来决定是否
 * 已经写过，不再输出）。
 */

#include <inttypes.h>
#include <stddef.h>
#include <string.h>

/* nir_builder.h 的一处缩进在 clang 下报 -Wmisleading-indentation（上游的写法，与本
 * 文件无关）；其它包含它的文件同样在包含处关掉这一条。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

/* csf/panvk_cmd_buffer.h 里有两个本文件用不到的 static 函数（头文件的既有写法，与
 * 本文件无关），clang 按 -Wunused-function 为它们报警告。本文件只借这个头取命令
 * 缓冲与光追绑定点状态的定义，因此在包含处关掉这一类警告。panvk_cmd_alloc.h 自己
 * 也包含这个头，一并放在这两条 pragma 之间。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
/* 内部计算作业的开始与结束（保存并恢复计算状态），以及按设备地址的间接计算派发。 */
#include "panvk_cmd_dispatch.h"
#include "panvk_cmd_meta.h"
#pragma clang diagnostic pop

#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_meta.h"
#include "panvk_nir_rt_calls.h"
#include "panvk_rt_launch.h"
#include "panvk_rt_pipeline.h"
#include "panvk_shader.h"

#include "util/log.h"
#include "util/macros.h"
#include "util/ralloc.h"
#include "util/u_atomic.h"

#include "vk_alloc.h"
#include "vk_command_buffer.h"
#include "vk_meta.h"

/* 换算着色器在 vk_meta 里的 key：一份管线与一份推常量布局。PanVK 自己的三个 key
 * 在 VK_META_OBJECT_KEY_DRIVER_OFFSET 之后 0～2，视频的 b10 转换用 +0x40、+0x41，
 * 加速结构用 +0x42～+0x49，这里接在后面。vk_meta 按字节比较 key：布局按 type 缓存
 * 一次；管线另按 swizzle（启动下标是否按 4×4 小块排布，两份算式各一条管线）缓存，
 * 布局的 key 里 swizzle 恒为 0。两个字段都是 4 字节，结构里没有填充。 */
#define PANVK_RT_META_KEY_GROUPS                                               \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x4a))
#define PANVK_RT_META_KEY_GROUPS_LAYOUT                                       \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x4b))
/* 间接二（应用给整份 VkTraceRaysIndirectCommand2KHR）深递归管线把应用表拷进
 * 驱动扩展表（补上续跑状态地址为零）的拷贝着色器管线与布局。 */
#define PANVK_RT_META_KEY_COPY_TABLE                                          \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x52))
#define PANVK_RT_META_KEY_COPY_LAYOUT                                         \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x53))

struct panvk_rt_meta_key {
   enum vk_meta_object_key_type type;
   uint32_t swizzle;
};

static_assert(sizeof(struct panvk_rt_meta_key) == 8, "");

/* 换算着色器的推常量：三个设备地址与一个开关。
 *
 *   - launch_addr：三个 32 位维度所在的地址。间接一种是应用的结构
 *     VkTraceRaysIndirectCommandKHR，间接二与直接一样在驱动表的 width 处；
 *   - groups_addr：三个组数写到哪里（命令缓冲内存里的三个 32 位字，紧接其后的读取
 *     是现有间接计算派发读的 JOB_SIZE 三个寄存器）；
 *   - table_addr：间接一种回写三个维度时驱动表里 **width** 的地址。着色器对它、
 *     它加 4、它加 8 各存一个维度，因此这里必须是 width，不能是表的基址：基址的
 *     0～7 字节是 raygenShaderRecordAddress、8～11 字节是 raygenShaderRecordSize
 *     的低 4 字节，从基址回写会把这两个字段覆盖掉。回写地址 = 基址 +
 *     offsetof(VkTraceRaysIndirectCommand2KHR, width)；派发用的 sysval
 *     rt_table_addr 用基址（panvk_nir_rt_load_table 在基址上加字段偏移）；
 *   - write_table：1 表示把三个维度回写进 table_addr。间接二整份结构是应用的内存，
 *     只读，不回写。 */
struct panvk_rt_groups_args {
   uint64_t launch_addr;
   uint64_t groups_addr;
   uint64_t table_addr;
   uint32_t write_table;
   uint32_t pad;
};

static_assert(offsetof(struct panvk_rt_groups_args, groups_addr) == 8, "");
static_assert(offsetof(struct panvk_rt_groups_args, table_addr) == 16, "");
static_assert(offsetof(struct panvk_rt_groups_args, write_table) == 24, "");

/* 驱动表里三个维度的偏移，与 VkTraceRaysIndirectCommand2KHR 的布局相同：十一个
 * 8 字节的表字段之后是三个 32 位维度。 */
static_assert(offsetof(VkTraceRaysIndirectCommand2KHR, width) == 88,
              "VkTraceRaysIndirectCommand2KHR 的 width 不在第 88 字节");

/* 间接一种的应用结构是三个 32 位维度，与驱动表的 width 之后的三个字同序。 */
static_assert(sizeof(VkTraceRaysIndirectCommandKHR) == 3 * sizeof(uint32_t),
              "VkTraceRaysIndirectCommandKHR 不是三个 32 位维度");

/* 拒绝原因的种类，每种只写第一次全文 */
enum panvk_rt_trace_rays_log_reason {
   PANVK_RT_TRACE_RAYS_LOG_TOO_LARGE,
   PANVK_RT_TRACE_RAYS_LOG_NO_SHADER,
   PANVK_RT_TRACE_RAYS_LOG_NO_SHADER_INDIRECT,
   PANVK_RT_TRACE_RAYS_LOG_ALLOC,
   PANVK_RT_TRACE_RAYS_LOG_GROUPS_ALLOC,
   PANVK_RT_TRACE_RAYS_LOG_GROUPS_PIPELINE,
   /* 间接二深递归的驱动扩展表拷贝着色器管线创建失败（独立于换算着色器） */
   PANVK_RT_TRACE_RAYS_LOG_COPY_TABLE_PIPELINE,
   /* 管线要求动态栈大小，命令缓冲没有调用 vkCmdSetRayTracingPipelineStackSizeKHR */
   PANVK_RT_TRACE_RAYS_LOG_STACK_UNSET,
   /* 应用给的栈大小超过管线编进着色器的栈容量（仍然派发，只是警告） */
   PANVK_RT_TRACE_RAYS_LOG_STACK_OVER_CAPACITY,
   PANVK_RT_TRACE_RAYS_LOG_COUNT,
};

static uint32_t panvk_rt_trace_rays_log_counts[PANVK_RT_TRACE_RAYS_LOG_COUNT];

static bool
panvk_rt_trace_rays_log_once(enum panvk_rt_trace_rays_log_reason reason)
{
   return p_atomic_inc_return(&panvk_rt_trace_rays_log_counts[reason]) == 1;
}

/* 已绑光追管线记下的启动下标排布（panvk_rt_pipeline.h 的 launch_swizzle）。没有绑
 * 管线时为假：这时派发入口写一行原因并跳过，组数不被用到。 */
static bool
panvk_rt_bound_swizzle(const struct panvk_cmd_buffer *cmdbuf)
{
   VK_FROM_HANDLE(panvk_rt_pipeline, pipeline, cmdbuf->state.rt_pipeline);

   return pipeline != NULL && pipeline->launch_swizzle;
}

/* ------------------------------------------------------- 换算着色器与它的管线 */

static nir_def *
panvk_rt_push_constant(nir_builder *b, unsigned bit_size, unsigned offset)
{
   return nir_load_push_constant(b, 1, bit_size, nir_imm_int(b, (int)offset));
}

/* 换算着色器：单线程，读三个维度、算成组数写到命令缓冲内存，间接一种另把三个维度
 * 回写进驱动表。算式与 panvk_rt_launch.h 的 panvk_rt_launch_groups_shader 逐句对应
 * （那份是它的 C 参照，单测按期望文件的 "workgroup counts" 十一例核对两者相同）。
 *
 * 只用 32 位整数：64 位乘法在 bifrost 上要展开成一串 32 位乘加，64 位除法更长，
 * 而三个维度最大只到 2^32 减 1，两级相乘用 umul_high 的高位判越限即可，越限按 0
 * 处理，下一级的因子因此不会溢出（见 panvk_rt_launch.h 的说明）。位域指令不出现：
 * bifrost 不设 has_bfe，ubfe 一类进后端即编译失败（背景知识第 4 条）。
 *
 * swizzle 为真时编另一份：w 与 h 都不小于 4 时组数是小块数
 * ((w + 3) >> 2) × ((h + 3) >> 2) × d（panvk_rt_launch.h 的小块排布）。为假时与起点
 * 逐句相同。 */
static nir_shader *
panvk_rt_build_groups_shader(bool swizzle)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, NULL,
                                                  "panvk-rt-trace-rays-groups");
   b.shader->info.workgroup_size[0] = 1;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   nir_def *launch = panvk_rt_push_constant(
      &b, 64, offsetof(struct panvk_rt_groups_args, launch_addr));
   nir_def *w = nir_load_global(&b, 1, 32, launch);
   nir_def *h = nir_load_global(&b, 1, 32, nir_iadd_imm(&b, launch, 4));
   nir_def *d = nir_load_global(&b, 1, 32, nir_iadd_imm(&b, launch, 8));

   nir_def *zero = nir_imm_int(&b, 0);

   /* 第一级：w × h。高位非 0（积不小于 2^32）或低位超过上限即越限。 */
   nir_def *wh_lo = nir_imul(&b, w, h);
   nir_def *wh_over =
      nir_ior(&b, nir_ine(&b, nir_umul_high(&b, w, h), zero),
              nir_ugt_imm(&b, wh_lo, PANVK_RT_MAX_DISPATCH_INVOCATIONS));
   nir_def *wh = nir_bcsel(&b, wh_over, zero, wh_lo);

   /* 第二级：× d。wh 不超过上限，积不超过 2^62。 */
   nir_def *total_lo = nir_imul(&b, wh, d);
   nir_def *total_over =
      nir_ior(&b, nir_ine(&b, nir_umul_high(&b, wh, d), zero),
              nir_ugt_imm(&b, total_lo, PANVK_RT_MAX_DISPATCH_INVOCATIONS));
   nir_def *total = nir_bcsel(&b, total_over, zero, total_lo);

   /* 积为 0（任一维度为 0 或任一级越限）：三个组数都写 0，这一段不派发 */
   nir_def *empty = nir_ieq(&b, total, zero);

   /* 组数：n = ceil(total / 16)，组数.x = min(n, 65535)，组数.y = ceil(n / 65535)，
    * 组数.z = 1。两处除法都写常数除数；total 不超过上限，两个加法的中间值都在
    * 32 位以内。 */
   nir_def *max_gx = nir_imm_int(&b, (int)PANVK_RT_LAUNCH_MAX_GROUPS_X);
   nir_def *n = nir_udiv(
      &b, nir_iadd_imm(&b, total, PANVK_RT_LAUNCH_WORKGROUP_SIZE - 1),
      nir_imm_int(&b, (int)PANVK_RT_LAUNCH_WORKGROUP_SIZE));

   /* 小块排布：total 不为 0 时 w × h × d 不超过上限，(w + 3) 不回绕，小块数放得进
    * 32 位；total 为 0 时这一项被下面的 empty 丢弃。 */
   if (swizzle) {
      nir_def *tiled =
         nir_iand(&b, nir_uge_imm(&b, w, PANVK_RT_LAUNCH_TILE),
                  nir_uge_imm(&b, h, PANVK_RT_LAUNCH_TILE));
      nir_def *tiles = nir_imul(
         &b,
         nir_imul(&b, nir_ushr_imm(&b, nir_iadd_imm(&b, w, 3), 2),
                  nir_ushr_imm(&b, nir_iadd_imm(&b, h, 3), 2)),
         d);

      n = nir_bcsel(&b, tiled, tiles, n);
   }
   nir_def *gx = nir_bcsel(&b, empty, zero, nir_umin(&b, n, max_gx));
   nir_def *gy = nir_bcsel(
      &b, empty, zero,
      nir_udiv(&b, nir_iadd_imm(&b, n, PANVK_RT_LAUNCH_MAX_GROUPS_X - 1), max_gx));
   nir_def *gz = nir_bcsel(&b, empty, zero, nir_imm_int(&b, 1));

   nir_def *groups = panvk_rt_push_constant(
      &b, 64, offsetof(struct panvk_rt_groups_args, groups_addr));
   nir_store_global(&b, gx, groups);
   nir_store_global(&b, gy, nir_iadd_imm(&b, groups, 4));
   nir_store_global(&b, gz, nir_iadd_imm(&b, groups, 8));

   /* 间接一种：驱动表的三个维度是驱动自己写的那份结构的空位，由这里从应用的结构
    * 拷过去（lavapipe 在 CPU 上拷，第 4625～4645 行）。间接二整份是应用的内存，
    * write_table 为 0，不写。 */
   nir_def *table = panvk_rt_push_constant(
      &b, 64, offsetof(struct panvk_rt_groups_args, table_addr));
   nir_def *write_table = panvk_rt_push_constant(
      &b, 32, offsetof(struct panvk_rt_groups_args, write_table));

   nir_push_if(&b, nir_ine(&b, write_table, zero));
   nir_store_global(&b, w, table);
   nir_store_global(&b, h, nir_iadd_imm(&b, table, 4));
   nir_store_global(&b, d, nir_iadd_imm(&b, table, 8));
   nir_pop_if(&b, NULL);

   return b.shader;
}

/* 取或建换算着色器的管线与推常量布局（经 device->meta 缓存）。写法照
 * panvk_vX_acceleration_structure.c 的 panvk_as_get_mem_pipeline。 */
static VkResult
panvk_rt_get_groups_pipeline(struct panvk_device *device, bool swizzle,
                             VkPipelineLayout *layout_out,
                             VkPipeline *pipeline_out)
{
   const struct panvk_rt_meta_key layout_key = {
      .type = PANVK_RT_META_KEY_GROUPS_LAYOUT,
   };
   const struct panvk_rt_meta_key pipeline_key = {
      .type = PANVK_RT_META_KEY_GROUPS,
      .swizzle = swizzle ? 1u : 0u,
   };
   struct vk_meta_device *meta = &device->meta;
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkResult result;

   layout = vk_meta_lookup_pipeline_layout(meta, &layout_key, sizeof(layout_key));
   if (layout == VK_NULL_HANDLE) {
      const VkPushConstantRange range = {
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
         .offset = 0,
         .size = sizeof(struct panvk_rt_groups_args),
      };

      result = vk_meta_get_pipeline_layout(&device->vk, meta, NULL, &range,
                                           &layout_key, sizeof(layout_key),
                                           &layout);
      if (result != VK_SUCCESS)
         return result;
   }

   pipeline = vk_meta_lookup_pipeline(meta, &pipeline_key, sizeof(pipeline_key));
   if (pipeline == VK_NULL_HANDLE) {
      VkPipelineShaderStageNirCreateInfoMESA nir_info = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA,
         .nir = panvk_rt_build_groups_shader(swizzle),
      };
      const VkComputePipelineCreateInfo info = {
         .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
         .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext = &nir_info,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .pName = "main",
         },
         .layout = layout,
      };

      result = vk_meta_create_compute_pipeline(&device->vk, meta, &info,
                                               &pipeline_key,
                                               sizeof(pipeline_key), &pipeline);
      ralloc_free(nir_info.nir);
      if (result != VK_SUCCESS)
         return result;
   }

   *layout_out = layout;
   *pipeline_out = pipeline;
   return VK_SUCCESS;
}

/* 换算着色器跑一遍：读三个维度、算组数写到命令缓冲内存，间接一种另把三个维度写进
 * 驱动表。返回组数所在的设备地址，失败时写一行原因、记在命令缓冲上并返回 0。
 *
 * 计算状态的保存与恢复照 panvk_vX_acceleration_structure.c 的各拷贝入口：内部作业会
 * 改掉命令缓冲里的计算管线、描述符与推常量，录完恢复，应用随后接着录它的命令。
 *
 * swizzle 是已绑光追管线记下的排布（panvk_rt_bound_swizzle），按它选换算着色器。 */
static VkDeviceAddress
panvk_rt_write_groups(VkCommandBuffer commandBuffer, VkDeviceAddress launch_addr,
                      VkDeviceAddress table_addr, bool write_table, bool swizzle)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   /* 三个 32 位字：现有间接计算派发把它们装进 JOB_SIZE 三个寄存器，
    * cs_load_to 按 4 字节对齐读（csf/panvk_vX_cmd_dispatch.c）。 */
   struct pan_ptr groups =
      panvk_cmd_alloc_dev_mem(cmdbuf, desc, 3 * sizeof(uint32_t), 4);
   struct panvk_cmd_meta_compute_save_ctx save = {0};
   struct panvk_cmd_meta_cond_render_save cond_save = {0};
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkResult result;

   if (!groups.gpu) {
      if (panvk_rt_trace_rays_log_once(PANVK_RT_TRACE_RAYS_LOG_GROUPS_ALLOC))
         mesa_loge("panvk: indirect trace rays skipped: %zu bytes for the "
                   "workgroup counts could not be allocated (command buffer "
                   "%p, launch size at device address 0x%" PRIx64 ")",
                   3 * sizeof(uint32_t), commandBuffer, (uint64_t)launch_addr);

      return 0;
   }

   result = panvk_rt_get_groups_pipeline(device, swizzle, &layout, &pipeline);
   if (result != VK_SUCCESS) {
      if (panvk_rt_trace_rays_log_once(PANVK_RT_TRACE_RAYS_LOG_GROUPS_PIPELINE))
         mesa_loge("panvk: indirect trace rays skipped: the launch size "
                   "conversion pipeline could not be created (object=command "
                   "buffer %p, field=pipeline, value=%d)",
                   commandBuffer, (int)result);

      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return 0;
   }

   panvk_per_arch(cmd_meta_compute_save)(cmdbuf, &save, &cond_save);

   /* 换算着色器是为这次光追命令算组数的内部作业，光追命令不受条件渲染控制，
    * 这一次派发因此同样不套条件跳过。抑制放在保存与恢复之间：meta 的恢复会把
    * 保存下来的整份状态写回，放在它外面会随之被改写回去。 */
   const bool cond_suppress_prev = panvk_cond_render_suppress_begin(cmdbuf);

   device->vk.dispatch_table.CmdBindPipeline(commandBuffer,
                                             VK_PIPELINE_BIND_POINT_COMPUTE,
                                             pipeline);

   const struct panvk_rt_groups_args args = {
      .launch_addr = launch_addr,
      .groups_addr = groups.gpu,
      .table_addr = table_addr,
      .write_table = write_table ? 1u : 0u,
   };

   device->vk.dispatch_table.CmdPushConstants(
      commandBuffer, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(args),
      &args);
   device->vk.dispatch_table.CmdDispatch(commandBuffer, 1, 1, 1);

   panvk_cond_render_suppress_end(cmdbuf, cond_suppress_prev);

   panvk_per_arch(cmd_meta_compute_restore)(cmdbuf, &save, &cond_save);

   return groups.gpu;
}

/* 换算着色器写组数（间接一种还有驱动表的三个维度）之后、读取它们之前：计算写着色器
 * 到间接命令读与光追着色器读。
 *
 * 间接命令读发生在 DRAW_INDIRECT 阶段（VKS chapters/synchronization.adoc 第 994～
 * 1001 行：INDIRECT_COMMAND_READ 的读 access 在处理间接绘制、派发或光追命令时出现，
 * 落在 DRAW_INDIRECT 阶段）；驱动表的三个维度由光追着色器读。两者都在计算子队列上，
 * 这条屏障的两个阶段因此都换算到计算子队列（csf/panvk_vX_cmd_buffer.c 的
 * barrier_subqueue_stages）。 */
static void
panvk_rt_barrier_groups_to_read(VkCommandBuffer commandBuffer)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);

   const VkMemoryBarrier2 barrier = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
      .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
      .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT |
                      VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,
      .dstAccessMask =
         VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT,
   };
   const VkDependencyInfo info = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .memoryBarrierCount = 1,
      .pMemoryBarriers = &barrier,
   };

   device->vk.dispatch_table.CmdPipelineBarrier2(commandBuffer, &info);
}

/* 间接二的驱动扩展表拷贝着色器：深递归管线的着色器在入口会读表基址 +104 的续跑
 * 状态地址；应用给的 VkTraceRaysIndirectCommand2KHR 只有 104 字节，不能越过它读。
 * 拷贝这 104 字节到驱动的 struct panvk_rt_trace_table 并把续跑状态地址写成 0
 * （间接派发录制时不知道维度，不分配续跑状态，按一趟直跑）。 */
struct panvk_rt_copy_table_args {
   uint64_t src_addr;
   uint64_t dst_addr;
};

static_assert(offsetof(struct panvk_rt_copy_table_args, dst_addr) == 8, "");

static nir_shader *
panvk_rt_build_copy_table_shader(void)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, NULL,
                                                  "panvk-rt-copy-trace-table");
   b.shader->info.workgroup_size[0] = 32;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   nir_def *src = panvk_rt_push_constant(
      &b, 64, offsetof(struct panvk_rt_copy_table_args, src_addr));
   nir_def *dst = panvk_rt_push_constant(
      &b, 64, offsetof(struct panvk_rt_copy_table_args, dst_addr));
   nir_def *id = nir_load_local_invocation_index(&b);
   const uint32_t words =
      (uint32_t)(sizeof(VkTraceRaysIndirectCommand2KHR) / sizeof(uint32_t));

   nir_push_if(&b, nir_ult_imm(&b, id, (int)words));
   {
      nir_def *offset = nir_u2u64(&b, nir_ishl_imm(&b, id, 2));
      nir_def *word =
         nir_load_global(&b, 1, 32, nir_iadd(&b, src, offset), .align_mul = 4);
      nir_store_global(&b, word, nir_iadd(&b, dst, offset), .align_mul = 4);
   }
   nir_pop_if(&b, NULL);

   nir_push_if(&b, nir_ieq_imm(&b, id, (int)words));
   {
      nir_store_global(
         &b, nir_vec2(&b, nir_imm_int(&b, 0), nir_imm_int(&b, 0)),
         nir_iadd_imm(&b, dst, PANVK_RT_CONTINUATION_TABLE_STATE_OFFSET),
         .align_mul = 8, .align_offset = 0);
   }
   nir_pop_if(&b, NULL);

   return b.shader;
}

static VkResult
panvk_rt_get_copy_table_pipeline(struct panvk_device *device,
                                 VkPipelineLayout *layout_out,
                                 VkPipeline *pipeline_out)
{
   const struct panvk_rt_meta_key layout_key = {
      .type = PANVK_RT_META_KEY_COPY_LAYOUT,
   };
   const struct panvk_rt_meta_key pipeline_key = {
      .type = PANVK_RT_META_KEY_COPY_TABLE,
   };
   struct vk_meta_device *meta = &device->meta;
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkResult result;

   layout = vk_meta_lookup_pipeline_layout(meta, &layout_key, sizeof(layout_key));
   if (layout == VK_NULL_HANDLE) {
      const VkPushConstantRange range = {
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
         .offset = 0,
         .size = sizeof(struct panvk_rt_copy_table_args),
      };

      result = vk_meta_get_pipeline_layout(&device->vk, meta, NULL, &range,
                                           &layout_key, sizeof(layout_key),
                                           &layout);
      if (result != VK_SUCCESS)
         return result;
   }

   pipeline = vk_meta_lookup_pipeline(meta, &pipeline_key, sizeof(pipeline_key));
   if (pipeline == VK_NULL_HANDLE) {
      VkPipelineShaderStageNirCreateInfoMESA nir_info = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA,
         .nir = panvk_rt_build_copy_table_shader(),
      };
      const VkComputePipelineCreateInfo info = {
         .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
         .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext = &nir_info,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .pName = "main",
         },
         .layout = layout,
      };

      result = vk_meta_create_compute_pipeline(&device->vk, meta, &info,
                                               &pipeline_key,
                                               sizeof(pipeline_key), &pipeline);
      ralloc_free(nir_info.nir);
      if (result != VK_SUCCESS)
         return result;
   }

   *layout_out = layout;
   *pipeline_out = pipeline;
   return VK_SUCCESS;
}

static VkDeviceAddress
panvk_rt_copy_indirect_table(VkCommandBuffer commandBuffer,
                             VkDeviceAddress src_addr)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   struct pan_ptr table = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(struct panvk_rt_trace_table), 8);
   struct panvk_cmd_meta_compute_save_ctx save = {0};
   struct panvk_cmd_meta_cond_render_save cond_save = {0};
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkResult result;

   if (!table.gpu) {
      if (panvk_rt_trace_rays_log_once(PANVK_RT_TRACE_RAYS_LOG_ALLOC))
         mesa_loge("panvk: indirect trace rays skipped: %zu bytes for the "
                   "driver trace table could not be allocated (command buffer "
                   "%p, application table 0x%" PRIx64 ")",
                   sizeof(struct panvk_rt_trace_table), commandBuffer,
                   (uint64_t)src_addr);
      return 0;
   }

   result = panvk_rt_get_copy_table_pipeline(device, &layout, &pipeline);
   if (result != VK_SUCCESS) {
      if (panvk_rt_trace_rays_log_once(
             PANVK_RT_TRACE_RAYS_LOG_COPY_TABLE_PIPELINE))
         mesa_loge("panvk: indirect trace rays skipped: the trace table copy "
                   "pipeline could not be created (object=command buffer %p, "
                   "field=pipeline, value=%d)",
                   commandBuffer, (int)result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return 0;
   }

   panvk_per_arch(cmd_meta_compute_save)(cmdbuf, &save, &cond_save);
   const bool cond_suppress_prev = panvk_cond_render_suppress_begin(cmdbuf);

   device->vk.dispatch_table.CmdBindPipeline(commandBuffer,
                                             VK_PIPELINE_BIND_POINT_COMPUTE,
                                             pipeline);
   const struct panvk_rt_copy_table_args args = {
      .src_addr = src_addr,
      .dst_addr = table.gpu,
   };
   device->vk.dispatch_table.CmdPushConstants(
      commandBuffer, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(args),
      &args);
   device->vk.dispatch_table.CmdDispatch(commandBuffer, 1, 1, 1);

   panvk_cond_render_suppress_end(cmdbuf, cond_suppress_prev);
   panvk_per_arch(cmd_meta_compute_restore)(cmdbuf, &save, &cond_save);

   return table.gpu;
}

/* 本次派发用的栈大小。
 *
 *   - 管线不带动态状态：绑定时已把缺省值写进 rt_stack_size；
 *   - 管线要求动态状态且这条命令缓冲调用过
 *     vkCmdSetRayTracingPipelineStackSizeKHR：用记下的值（动态状态跨绑定保留）；
 *   - 要求动态状态但没有调用过：规范要求应用在光追命令之前设置
 *     （chapters/pipelines.adoc 第 6255 行与第 7952～7962 行），属应用的错误。写一行
 *     原因并按缺省值，同一原因只写第一次。 */
static uint32_t
panvk_rt_effective_stack_size(VkCommandBuffer commandBuffer,
                              const struct panvk_cmd_buffer *cmdbuf)
{
   if (!cmdbuf->state.rt_stack_size_dynamic || cmdbuf->state.rt_stack_size_set)
      return cmdbuf->state.rt_stack_size;

   if (panvk_rt_trace_rays_log_once(PANVK_RT_TRACE_RAYS_LOG_STACK_UNSET))
      mesa_loge("panvk: trace rays: ray tracing pipeline %p was created with "
                "VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR but "
                "vkCmdSetRayTracingPipelineStackSizeKHR was not called on "
                "command buffer %p before the trace command; using the default "
                "stack size %u bytes",
                (const void *)(uintptr_t)cmdbuf->state.rt_pipeline,
                commandBuffer,
                cmdbuf->state.rt_default_stack_size);

   return cmdbuf->state.rt_default_stack_size;
}

/* 派发期间把两组状态整份互换：计算派发路径读 state.compute 这一组（着色器、描述符
 * 状态、sysval 与脏位），换过来之后读到的就是光追一组（设计第 7 条）。推常量不在
 * state 里，不参与互换，两组共用同一份。
 *
 * 本次的栈大小超过管线编进着色器的栈容量时仍然派发，写一次警告（见文件头）。单体
 * 路径的栈大小与容量都是 0。
 *
 * groups 为 NULL 时按 groups_addr 间接派发，否则按三个组数直接派发。 */
/* 深递归直接派发的临时续跑状态缓冲：按本次实际启动的调用者数（派发组数 × 16，
 * 含 swizzle=1 的小块边界越界调用者）分配记录，每条记录头部加活栈（步长由
 * panvk_rt_continuation_stride 算出），CPU 清零后由各连续计算包在全局内存里读写。
 * 浅递归、非递归管线以及记录数超过上限时返回 0，着色器退回一趟直跑；分配失败时
 * panvk_cmd_alloc_dev_mem 已给命令缓冲置 OOM 错，这里同样返回 0（错误语义不变）。 */
static VkDeviceAddress
panvk_rt_trace_continuation_alloc(struct panvk_cmd_buffer *cmdbuf,
                                  uint32_t width, uint32_t height,
                                  uint32_t depth)
{
   VK_FROM_HANDLE(panvk_rt_pipeline, pipeline, cmdbuf->state.rt_pipeline);

   /* 切段（连续计算包之间的边界）只支持主命令缓冲；次级命令缓冲的流由主命令缓冲
    * 的 cs_call 执行，切不开，继续按一趟直跑。 */
   if (cmdbuf->vk.level != VK_COMMAND_BUFFER_LEVEL_PRIMARY)
      return 0;

   if (pipeline == NULL || !pipeline->is_recursive ||
       pipeline->max_ray_recursion_depth < PANVK_RT_CONTINUATION_MIN_DEPTH)
      return 0;

   const uint64_t bytes = panvk_rt_continuation_state_bytes(
      width, height, depth, panvk_rt_bound_swizzle(cmdbuf),
      pipeline->stack_capacity);

   if (bytes == 0)
      return 0;

   struct pan_ptr state =
      panvk_cmd_alloc_dev_mem(cmdbuf, desc, (size_t)bytes, 16);

   if (!state.gpu)
      return 0;

   memset(state.cpu, 0, (size_t)bytes);

   return state.gpu;
}

static void
panvk_rt_dispatch(VkCommandBuffer commandBuffer, VkDeviceAddress table_addr,
                  const uint32_t groups[3], VkDeviceAddress groups_addr,
                  bool continuation)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   const struct panvk_shader *rt_shader = cmdbuf->state.rt.shader;
   struct panvk_cmd_compute_state compute_state = cmdbuf->state.compute;

   if (rt_shader == NULL)
      return;

   const uint32_t stack_size =
      panvk_rt_effective_stack_size(commandBuffer, cmdbuf);

   if (stack_size > cmdbuf->state.rt_stack_capacity &&
       panvk_rt_trace_rays_log_once(PANVK_RT_TRACE_RAYS_LOG_STACK_OVER_CAPACITY))
      mesa_logw("panvk: trace rays: stack size %u bytes set on command buffer %p "
                "exceeds the %u-byte ray tracing stack compiled into pipeline "
                "%p; dispatching anyway, shader calls nested deeper than the "
                "compiled stack are not supported",
                stack_size, commandBuffer, cmdbuf->state.rt_stack_capacity,
                (const void *)(uintptr_t)cmdbuf->state.rt_pipeline);

   cmdbuf->state.compute = cmdbuf->state.rt;
   cmdbuf->state.rt = compute_state;

   /* 派发表的地址进计算 sysval，由 cmd_prepare_dispatch_sysvals 推进推常量区
    * （panvk_vX_cmd_dispatch.c）。 */
   cmdbuf->state.compute.sysvals.rt_table_addr = table_addr;

   /* 光追命令不受条件渲染控制：受控命令只有绘制、派发与清除附件，三条
    * vkCmdTraceRays* 都不在其中 [参考: ext-src/vulkan-docs/chapters/drawing.adoc
    * 第 2102、2104 行]。本命令借道计算派发落地，因此在派发期间抑制包装：谓词为零
    * 时这次作业照常发出，与应用的记录一致。 */
   const bool cond_suppress_prev = panvk_cond_render_suppress_begin(cmdbuf);

   if (groups) {
      struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
      VK_FROM_HANDLE(panvk_rt_pipeline, rt_pipeline, cmdbuf->state.rt_pipeline);
      const uint64_t wg = (uint64_t)groups[0] * groups[1] * groups[2];

      uint32_t force_pieces = 0;

      if (rt_pipeline != NULL)
         force_pieces = panvk_rt_recursive_split_pieces(
            rt_pipeline->is_recursive, rt_pipeline->max_ray_recursion_depth,
            wg, dev->split.cfg.max_pieces);

      if (continuation)
         force_pieces |= PANVK_RT_DISPATCH_CONTINUATION_FLAG;

      cmdbuf->state.rt_dispatch_force_pieces = force_pieces;
      panvk_per_arch(CmdDispatchBase)(commandBuffer, 0, 0, 0, groups[0],
                                      groups[1], groups[2]);
      cmdbuf->state.rt_dispatch_force_pieces = 0;
   } else {
      /* 间接派发：组数在命令缓冲内存里，与 vkCmdDispatchIndirect 走同一条路 */
      panvk_per_arch(cmd_dispatch_indirect_addr)(cmdbuf, groups_addr);
   }

   panvk_cond_render_suppress_end(cmdbuf, cond_suppress_prev);

   /* 换回。GPU 上此刻是光追一组的状态，两份记录都不再与它对应，因此两组全标脏：
    * 下一次派发无论走计算还是光追，都重建资源表、SPD 与推常量。 */
   compute_state = cmdbuf->state.compute;

   cmdbuf->state.compute = cmdbuf->state.rt;
   cmdbuf->state.rt = compute_state;

   panvk_cmd_compute_state_set_all_dirty(&cmdbuf->state.compute);
   panvk_cmd_compute_state_set_all_dirty(&cmdbuf->state.rt);
}

/* 两种间接派发的公共部分：换算着色器算组数 → 屏障 → 互换后间接派发 → 换回。
 *
 * launch_addr 是三个维度的地址，table_addr 是光追着色器读的整份结构的基址：间接一种
 * 是驱动写的驱动表，间接二是应用给的地址。回写地址 = 基址 +
 * offsetof(VkTraceRaysIndirectCommand2KHR, width)；派发 sysval rt_table_addr 用基址。
 * 两者不能混用：换算着色器从回写地址起连写三个 32 位字，从基址写会覆盖
 * raygenShaderRecordAddress 与 raygenShaderRecordSize；派发侧的
 * panvk_nir_rt_load_table 则在基址上加各字段的偏移取值。 */
static void
panvk_rt_trace_rays_indirect(VkCommandBuffer commandBuffer,
                             VkDeviceAddress table_addr,
                             VkDeviceAddress launch_addr, bool write_table)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   /* 回写给换算着色器的地址是 width，不是表基址：基址的头两个字段是 raygen 记录的
    * 地址与大小。write_table 为 0（间接二）时这个地址不被读取，加上偏移无副作用。 */
   const VkDeviceAddress groups_addr = panvk_rt_write_groups(
      commandBuffer, launch_addr,
      table_addr + offsetof(VkTraceRaysIndirectCommand2KHR, width), write_table,
      panvk_rt_bound_swizzle(cmdbuf));

   if (!groups_addr)
      return;

   panvk_rt_barrier_groups_to_read(commandBuffer);

   panvk_rt_dispatch(commandBuffer, table_addr, NULL, groups_addr, false);
}

/* --------------------------------------------------------------- 三种派发入口 */

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdTraceRaysKHR)(
   VkCommandBuffer commandBuffer,
   const VkStridedDeviceAddressRegionKHR *pRaygenShaderBindingTable,
   const VkStridedDeviceAddressRegionKHR *pMissShaderBindingTable,
   const VkStridedDeviceAddressRegionKHR *pHitShaderBindingTable,
   const VkStridedDeviceAddressRegionKHR *pCallableShaderBindingTable,
   uint32_t width, uint32_t height, uint32_t depth)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   uint32_t groups_x, groups_y, groups_z;

   /* 三维之积超过 maxRayDispatchInvocationCount：写出对象、三个维度、积与上限，
    * 不派发。上限宏的类型是 unsigned long long，Linux aarch64 上 uint64_t 是
    * unsigned long，与 PRIu64 不符，因此实参先转 uint64_t。按逐级乘法判是否回绕，
    * 避免 (uint64_t)width * height * depth 在 64 位里回绕后误通过或打印假总数。 */
   if (!panvk_rt_launch_groups(width, height, depth,
                               panvk_rt_bound_swizzle(cmdbuf), &groups_x,
                               &groups_y, &groups_z)) {
      if (panvk_rt_trace_rays_log_once(PANVK_RT_TRACE_RAYS_LOG_TOO_LARGE)) {
         const uint64_t wh = (uint64_t)width * height;
         if (depth != 0 && wh <= UINT64_MAX / depth) {
            mesa_loge("panvk: trace rays rejected: launch size %" PRIu32
                      "x%" PRIu32 "x%" PRIu32 " = %" PRIu64
                      " invocations exceeds maxRayDispatchInvocationCount %" PRIu64
                      " (command buffer %p)",
                      width, height, depth, wh * depth,
                      (uint64_t)PANVK_RT_MAX_DISPATCH_INVOCATIONS,
                      commandBuffer);
         } else {
            mesa_loge("panvk: trace rays rejected: launch size %" PRIu32
                      "x%" PRIu32 "x%" PRIu32
                      " overflows 64-bit count and exceeds "
                      "maxRayDispatchInvocationCount %" PRIu64
                      " (command buffer %p)",
                      width, height, depth,
                      (uint64_t)PANVK_RT_MAX_DISPATCH_INVOCATIONS,
                      commandBuffer);
         }
      }

      return;
   }

   /* 网格里没有调用者（三维之一为 0）：不派发，也不写原因。规范要求三个维度都
    * 大于 0，违反属应用的错误，但派发 0 个工作组与不派发是同一结果。 */
   if (groups_x == 0)
      return;

   /* 没有绑光追管线，或管线的整管线编译还没接入（pipeline->shader 为 NULL）：派发
    * 路径读 state.compute.shader，空指针会崩，因此写一行原因并跳过这次派发。 */
   if (cmdbuf->state.rt.shader == NULL) {
      if (panvk_rt_trace_rays_log_once(PANVK_RT_TRACE_RAYS_LOG_NO_SHADER))
         mesa_loge("panvk: trace rays skipped: no ray tracing pipeline with a "
                   "compiled shader is bound (command buffer %p, launch %" PRIu32
                   "x%" PRIu32 "x%" PRIu32 ", groups %" PRIu32 "x%" PRIu32
                   "x%" PRIu32 ")",
                   commandBuffer, width, height, depth, groups_x, groups_y,
                   groups_z);

      return;
   }

   /* 派发表：整份 VkTraceRaysIndirectCommand2KHR 写进命令缓冲内存，后面紧跟续跑
    * 状态缓冲地址（结构见 panvk_nir_rt_calls.h）。8 字节对齐：着色器按 64 位读其中
    * 的地址与大小（panvk_nir_rt_load_table）。 */
   struct pan_ptr tables = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(struct panvk_rt_trace_table), 8);

   if (!tables.gpu) {
      if (panvk_rt_trace_rays_log_once(PANVK_RT_TRACE_RAYS_LOG_ALLOC))
         mesa_loge("panvk: trace rays skipped: %zu bytes for the trace rays "
                   "command structure could not be allocated (command buffer "
                   "%p, launch %" PRIu32 "x%" PRIu32 "x%" PRIu32 ")",
                   sizeof(struct panvk_rt_trace_table), commandBuffer, width,
                   height, depth);

      return;
   }

   const VkDeviceAddress continuation_state =
      panvk_rt_trace_continuation_alloc(cmdbuf, width, height, depth);

   struct panvk_rt_trace_table *table = tables.cpu;
   table->cmd = (VkTraceRaysIndirectCommand2KHR){
      .raygenShaderRecordAddress = pRaygenShaderBindingTable->deviceAddress,
      .raygenShaderRecordSize = pRaygenShaderBindingTable->size,
      .missShaderBindingTableAddress = pMissShaderBindingTable->deviceAddress,
      .missShaderBindingTableSize = pMissShaderBindingTable->size,
      .missShaderBindingTableStride = pMissShaderBindingTable->stride,
      .hitShaderBindingTableAddress = pHitShaderBindingTable->deviceAddress,
      .hitShaderBindingTableSize = pHitShaderBindingTable->size,
      .hitShaderBindingTableStride = pHitShaderBindingTable->stride,
      .callableShaderBindingTableAddress =
         pCallableShaderBindingTable->deviceAddress,
      .callableShaderBindingTableSize = pCallableShaderBindingTable->size,
      .callableShaderBindingTableStride = pCallableShaderBindingTable->stride,
      .width = width,
      .height = height,
      .depth = depth,
   };
   table->continuation_state = continuation_state;

   const uint32_t groups[3] = {groups_x, groups_y, groups_z};

   panvk_rt_dispatch(commandBuffer, tables.gpu, groups, 0,
                     continuation_state != 0);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdTraceRaysIndirectKHR)(
   VkCommandBuffer commandBuffer,
   const VkStridedDeviceAddressRegionKHR *pRaygenShaderBindingTable,
   const VkStridedDeviceAddressRegionKHR *pMissShaderBindingTable,
   const VkStridedDeviceAddressRegionKHR *pHitShaderBindingTable,
   const VkStridedDeviceAddressRegionKHR *pCallableShaderBindingTable,
   VkDeviceAddress indirectDeviceAddress)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   /* 三个维度在 GPU 上，录制时判不出有没有调用者，也判不出三维之积是否越限；这里
    * 只核有没有可用的计算着色器（与直接派发同一条原因）。 */
   if (cmdbuf->state.rt.shader == NULL) {
      if (panvk_rt_trace_rays_log_once(PANVK_RT_TRACE_RAYS_LOG_NO_SHADER_INDIRECT))
         mesa_loge("panvk: indirect trace rays skipped: no ray tracing pipeline "
                   "with a compiled shader is bound (command buffer %p, launch "
                   "size at device address 0x%" PRIx64 ")",
                   commandBuffer, (uint64_t)indirectDeviceAddress);

      return;
   }

   /* 驱动表：四份着色器表的地址、大小与步长由应用给出，三个维度由换算着色器从
    * 应用的 VkTraceRaysIndirectCommandKHR 拷进来（RADV 的
    * radv_CmdTraceRaysIndirectKHR 在第 14153 行把四份表装进结构，三个维度由硬件
    * 按线程数读；lavapipe 在 CPU 上把三个维度拷进来，第 4625～4645 行）。 */
   struct pan_ptr tables = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(struct panvk_rt_trace_table), 8);

   if (!tables.gpu) {
      if (panvk_rt_trace_rays_log_once(PANVK_RT_TRACE_RAYS_LOG_ALLOC))
         mesa_loge("panvk: indirect trace rays skipped: %zu bytes for the trace "
                   "rays command structure could not be allocated (command "
                   "buffer %p, launch size at device address 0x%" PRIx64 ")",
                   sizeof(struct panvk_rt_trace_table), commandBuffer,
                   (uint64_t)indirectDeviceAddress);

      return;
   }

   struct panvk_rt_trace_table *table = tables.cpu;
   table->cmd = (VkTraceRaysIndirectCommand2KHR){
      .raygenShaderRecordAddress = pRaygenShaderBindingTable->deviceAddress,
      .raygenShaderRecordSize = pRaygenShaderBindingTable->size,
      .missShaderBindingTableAddress = pMissShaderBindingTable->deviceAddress,
      .missShaderBindingTableSize = pMissShaderBindingTable->size,
      .missShaderBindingTableStride = pMissShaderBindingTable->stride,
      .hitShaderBindingTableAddress = pHitShaderBindingTable->deviceAddress,
      .hitShaderBindingTableSize = pHitShaderBindingTable->size,
      .hitShaderBindingTableStride = pHitShaderBindingTable->stride,
      .callableShaderBindingTableAddress =
         pCallableShaderBindingTable->deviceAddress,
      .callableShaderBindingTableSize = pCallableShaderBindingTable->size,
      .callableShaderBindingTableStride = pCallableShaderBindingTable->stride,
   };
   /* 间接派的三个维度在 GPU 上，录制时不知道应用调用数，无法分配续跑状态缓冲；
    * 状态地址置 0，着色器按一趟直跑（结果仍正确）。 */
   table->continuation_state = 0;

   panvk_rt_trace_rays_indirect(commandBuffer, tables.gpu,
                                indirectDeviceAddress, true);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdTraceRaysIndirect2KHR)(VkCommandBuffer commandBuffer,
                                         VkDeviceAddress indirectDeviceAddress)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   if (cmdbuf->state.rt.shader == NULL) {
      if (panvk_rt_trace_rays_log_once(PANVK_RT_TRACE_RAYS_LOG_NO_SHADER_INDIRECT))
         mesa_loge("panvk: indirect trace rays skipped: no ray tracing pipeline "
                   "with a compiled shader is bound (command buffer %p, launch "
                   "size at device address 0x%" PRIx64 " + %zu)",
                   commandBuffer, (uint64_t)indirectDeviceAddress,
                   (size_t)offsetof(VkTraceRaysIndirectCommand2KHR, width));

      return;
   }

   /* 地址就是应用给的整份 VkTraceRaysIndirectCommand2KHR：四份表与三个维度都在
    * 里面，驱动既不另写一份也不回写（RADV 的 radv_CmdTraceRaysIndirect2KHR
    * 第 14184～14192 行同，整份结构交给硬件）。三个维度在 width 处。深递归管线的
    * 着色器会读表基址 +104 的续跑状态地址，应用结构没有这 8 字节，因此先用内部
    * 拷贝着色器把它拷进驱动扩展表（续跑状态地址置 0），再过屏障派发。 */
   VkDeviceAddress table_addr = indirectDeviceAddress;
   VK_FROM_HANDLE(panvk_rt_pipeline, pipeline, cmdbuf->state.rt_pipeline);

   if (pipeline != NULL && pipeline->is_recursive &&
       pipeline->max_ray_recursion_depth >= PANVK_RT_CONTINUATION_MIN_DEPTH) {
      const VkDeviceAddress copied = panvk_rt_copy_indirect_table(
         commandBuffer, indirectDeviceAddress);

      if (!copied)
         return;

      table_addr = copied;
      panvk_rt_barrier_groups_to_read(commandBuffer);
   }

   panvk_rt_trace_rays_indirect(
      commandBuffer, table_addr,
      indirectDeviceAddress + offsetof(VkTraceRaysIndirectCommand2KHR, width),
      false);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdSetRayTracingPipelineStackSizeKHR)(
   VkCommandBuffer commandBuffer, uint32_t pipelineStackSize)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   /* 记下取值与"设置过"一位，派发时按绑定的管线取：记录这一刻判不出后面绑哪条
    * 管线，规范只规定它对带 VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR
    * 的管线生效（RADV 的 radv_CmdSetRayTracingPipelineStackSizeKHR 同样只记下取值，
    * radv_cmd_buffer.c 第 14195～14200 行）。
    *
    * 规范要求应用给的值覆盖任何动态执行路径的栈用量（pipelineStackSize-03610）。
    * 本驱动的栈容量编在着色器里、不随这个值变（见文件头）；它只用于派发时的一项
    * 诊断：超过栈容量时写一次警告。 */
   cmdbuf->state.rt_stack_size = pipelineStackSize;
   cmdbuf->state.rt_stack_size_set = true;
}
