/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲与全局屏障的纯函数（模块文档
 * rk3588gpu-win/docs/d3d12/commands/buffer-barriers/）。
 *
 * 资源状态位到阶段与访问掩码的换算、四类屏障项的判定与拆分标志的处理都只
 * 用参数算出结果，不做系统调用、不读模块状态，全收在本头文件（header-only，
 * static inline）。命令屏障的实现（d3d12_cmd_barrier.c）使用本头文件，单测
 * 直接 include 本文件逐个输入边界取值。
 *
 * 换算按 vkd3d-proton 的 vk_access_and_stage_flags_from_d3d12_resource_state
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:6269-6446] 与
 * vk_queue_shader_stages [参考: 同文件:4593-4612] 整体写成：逐个状态位展开，
 * COMMON 视为全部阶段与内存读写；与着色器有关的状态位（顶点与常量缓冲、
 * UNORDERED_ACCESS、非像素着色器资源）的阶段取"列表所属队列的着色器阶段"——
 * 图形队列是光栅化前的着色器、片元着色器与计算着色器，计算队列只有计算着色器，
 * 复制队列没有着色器阶段。队列类型取列表 QueueFlags 的最高类型位
 * （d3d12_queue_rules.h 的 d3d12_queue_flags_type）：图形队列在 vkd3d-proton 里
 * 对应的队列族同时有图形与计算两位。UAV 屏障两侧都按 UNORDERED_ACCESS 换算
 * [参考: 同文件:14181-14217]，另加加速结构的构建与拷贝阶段与加速结构的读写
 * 访问（加速结构不能转换状态，读写只能经 UAV 屏障同步，见
 * d3d12_barrier_uav_masks）。
 *
 * 与参考不同的几处，原因都是本驱动的内部逻辑设备没有对应的特性或用法：
 * - 加速结构状态（RAYTRACING_ACCELERATION_STRUCTURE）是终身状态，缓冲建成后
 *   不再转换：本头不为它产生阶段与访问（参考在有光追时按构建阶段与光追着色器
 *   阶段换算）。两侧都是它的一项合成条数为 0、不录屏障。
 * - 视频与着色率源的状态位按全部阶段与内存读写：比精确换算宽的
 *   屏障只多等、多冲刷，不会漏同步。STREAM_OUT 按参考换成变换反馈的阶段与
 *   访问位，另外在 d3d12_barrier_stages_for_access 里按访问位补阶段（见该函数
 *   的注释）。
 * - DEPTH_WRITE 总带深度模板写，COPY_DEST 与 COPY_SOURCE 总带传输写与传输读，
 *   RESOLVE_DEST 总带颜色附件的读写：参考在这几处按图像布局与"是否走渲染通道
 *   解析"取舍；本驱动的图像总在 GENERAL 布局（PanVK 的布局转换不做动作），
 *   解析走渲染通道末尾，对应参考里带上这些位的分支。
 * - INDIRECT_ARGUMENT 不带预处理的阶段与访问：设备不启用
 *   deviceGeneratedCommands。
 *
 * 阶段与访问常量（D3D12_CMD_STAGE_*、D3D12_CMD_ACCESS_*）定义在
 * d3d12_cmd_rules.h，取值与 Vulkan 逐位相同，掩码按原样交给后端的
 * cmd_barrier，不经过换算。
 *
 * 只依赖 D3D12 DDI 头：经 d3d12_cmd_rules.h 一并引入（它经 d3d12_adapter.h
 * 引入 windows.h 与 d3d12umddi.h）。不含 PanVK 与 kmod 的头文件。
 *
 * 文档：D12-CMD-BBAR
 */

#ifndef D3D12_BARRIER_RULES_H
#define D3D12_BARRIER_RULES_H

#include "d3d12_cmd_rules.h"

#include <stdint.h>

/* D3D12DDI_RESOURCE_STATES 的全部状态位（DDI:406-432）。头文件里没有现成的
 * 组合宏，这里自己收一遍；位在此之外的转换状态按未知位拒绝。 */
#define D3D12_BARRIER_STATES_KNOWN                                             \
   ((uint32_t)(D3D12DDI_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER |            \
               D3D12DDI_RESOURCE_STATE_INDEX_BUFFER |                          \
               D3D12DDI_RESOURCE_STATE_RENDER_TARGET |                         \
               D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS |                      \
               D3D12DDI_RESOURCE_STATE_DEPTH_WRITE |                           \
               D3D12DDI_RESOURCE_STATE_DEPTH_READ |                            \
               D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |             \
               D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |                 \
               D3D12DDI_RESOURCE_STATE_STREAM_OUT |                            \
               D3D12DDI_RESOURCE_STATE_INDIRECT_ARGUMENT |                     \
               D3D12DDI_RESOURCE_STATE_COPY_DEST |                             \
               D3D12DDI_RESOURCE_STATE_COPY_SOURCE |                           \
               D3D12DDI_RESOURCE_STATE_RESOLVE_DEST |                          \
               D3D12DDI_RESOURCE_STATE_RESOLVE_SOURCE |                        \
               D3D12DDI_RESOURCE_STATE_0020_VIDEO_DECODE_READ |                \
               D3D12DDI_RESOURCE_STATE_0020_VIDEO_DECODE_WRITE |               \
               D3D12DDI_RESOURCE_STATE_0020_VIDEO_PROCESS_READ |               \
               D3D12DDI_RESOURCE_STATE_0020_VIDEO_PROCESS_WRITE |              \
               D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_READ |                \
               D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_WRITE |               \
               D3D12DDI_RESOURCE_STATE_0062_SHADING_RATE_SOURCE |              \
               D3D12DDI_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE))

/* 只读状态的组合 GENERIC_READ：SDK 头的取值（0x1 | 0x2 | 0x40 | 0x80 | 0x200
 * | 0x800），DDI 头没有这个宏
 * [SDK: um/d3d12.h]。单测按它输入整组。 */
#define D3D12_BARRIER_STATE_GENERIC_READ                                       \
   ((uint32_t)(D3D12DDI_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER |            \
               D3D12DDI_RESOURCE_STATE_INDEX_BUFFER |                          \
               D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |             \
               D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |                 \
               D3D12DDI_RESOURCE_STATE_INDIRECT_ARGUMENT |                     \
               D3D12DDI_RESOURCE_STATE_COPY_SOURCE))

/* D3D12DDI_RESOURCE_BARRIER_FLAGS 的已知标志（DDI:1505-1513）：NONE、拆分
 * 两位与 0030 起的两个语义位。位在此之外的屏障项按未知标志拒绝。 */
#define D3D12_BARRIER_FLAGS_KNOWN                                              \
   ((uint32_t)(D3D12DDI_RESOURCE_BARRIER_FLAG_NONE |                           \
               D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY |                     \
               D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY |                       \
               D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY |               \
               D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ALIASING))

/* ---- 固定的掩码（别名与区间两类屏障） --------------------------------------- */

/* 别名与区间屏障：全部阶段的内存写到读写。别名之后旧堆与新堆的内容、区间
 * 之内与之外的访问都按整机内存处理，不按资源细分。 */
#define D3D12_BARRIER_ALL_SRC_STAGES   (D3D12_CMD_STAGE_ALL_COMMANDS)
#define D3D12_BARRIER_ALL_SRC_ACCESS   (D3D12_CMD_ACCESS_MEMORY_WRITE)
#define D3D12_BARRIER_ALL_DST_STAGES   (D3D12_CMD_STAGE_ALL_COMMANDS)
#define D3D12_BARRIER_ALL_DST_ACCESS                                          \
   ((uint64_t)(D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE))

/* 变换反馈的三位访问：写流输出缓冲、读与写计数缓冲（STREAM_OUT 与
 * ACCESS_STREAM_OUTPUT 的换算结果）。这三位要求阶段掩码里有变换反馈，由
 * d3d12_barrier_stages_for_access 补。 */
#define D3D12_BARRIER_ACCESS_TRANSFORM_FEEDBACK                                \
   ((uint64_t)(D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_WRITE |                     \
               D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ |              \
               D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE))

/* ---- 屏障项的判定结果 ------------------------------------------------------- */

/* 一次 ResourceBarrier 里一个屏障项的三种去向：
 * - FULL：按完整屏障计入合成（Flags 没有 BEGIN_ONLY 的项）。
 * - SKIP：合法的输入但不计入（BEGIN_ONLY 的拆分前半；不是错误，不写原因行）。
 * - REJECT：参数不合法，调用方按错误结构写一行原因、不计入；同一次调用里
 *   其余屏障项仍然处理。 */
enum d3d12_barrier_item_action {
   D3D12_BARRIER_ITEM_FULL = 1,
   D3D12_BARRIER_ITEM_SKIP = 2,
   D3D12_BARRIER_ITEM_REJECT = 3,
};

/* ---- 一次 ResourceBarrier 的合成 -------------------------------------------- */

/* 一次调用里全部完整屏障项的并：四个掩码按位或（阶段一侧先按访问位补上变换
 * 反馈要求的阶段，见 d3d12_barrier_stages_for_access），full_count 记计入的
 * 项数。四个掩码都为空的一项（例如终身状态的转换）不产生屏障，不计入条数。
 * 一次调用最后只交一条全局屏障（后端表的 cmd_barrier 一次调用），掩码取
 * 四个字段的或。full_count 为 0 时什么也不做。 */
struct d3d12_barrier_combine {
   uint64_t src_stages;
   uint64_t src_access;
   uint64_t dst_stages;
   uint64_t dst_access;
   unsigned full_count;
};

static inline void
d3d12_barrier_combine_init(struct d3d12_barrier_combine *combine)
{
   combine->src_stages = D3D12_CMD_STAGE_NONE;
   combine->src_access = D3D12_CMD_ACCESS_NONE;
   combine->dst_stages = D3D12_CMD_STAGE_NONE;
   combine->dst_access = D3D12_CMD_ACCESS_NONE;
   combine->full_count = 0;
}

/* 一侧访问掩码要求的阶段（参考的 vk_sanitize_stage_flags_for_access 对变换
 * 反馈的同一组合加这一阶段）。变换反馈的三位访问要求这一侧等变换反馈阶段；
 * 这一侧的同步已经点了顶点着色（阶段掩码里有光栅化前的着色器）时，另加间接
 * 绘制阶段——变换反馈的绘制由间接参数里的计数启动，与参考的
 * D3D12_BARRIER_SYNC_VERTEX_SHADING 一支相同。没有这三位访问时原样返回：其余
 * 访问位的阶段由各自的换算带上（传统屏障的状态位、增强屏障的同步）。 */
static inline uint64_t
d3d12_barrier_stages_for_access(uint64_t stages, uint64_t access)
{
   if ((access & D3D12_BARRIER_ACCESS_TRANSFORM_FEEDBACK) == 0)
      return stages;
   /* 全部阶段已经含变换反馈。 */
   if ((stages & D3D12_CMD_STAGE_ALL_COMMANDS) != 0)
      return stages;

   stages |= D3D12_CMD_STAGE_TRANSFORM_FEEDBACK;
   if ((stages & D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS) != 0)
      stages |= D3D12_CMD_STAGE_DRAW_INDIRECT;

   return stages;
}

static inline void
d3d12_barrier_combine_add(struct d3d12_barrier_combine *combine,
                          uint64_t src_stages, uint64_t src_access,
                          uint64_t dst_stages, uint64_t dst_access)
{
   /* 四个掩码都为空的一项不产生屏障，不计入条数（例如加速结构状态这种终身
    * 状态的转换）：全空的全局屏障在 Vulkan 上也是空操作，录它只是多一次调用。
    * 项数因此只数真正有同步需求的项。 */
   if (src_stages == D3D12_CMD_STAGE_NONE &&
       src_access == D3D12_CMD_ACCESS_NONE &&
       dst_stages == D3D12_CMD_STAGE_NONE &&
       dst_access == D3D12_CMD_ACCESS_NONE)
      return;

   combine->src_stages |=
      d3d12_barrier_stages_for_access(src_stages, src_access);
   combine->src_access |= src_access;
   combine->dst_stages |=
      d3d12_barrier_stages_for_access(dst_stages, dst_access);
   combine->dst_access |= dst_access;
   combine->full_count++;
}

/* ---- 拆分标志的处理 ------------------------------------------ */

/* 屏障标志的判定。先查未知位，再查 BEGIN_ONLY 与 END_ONLY 同置（两位同置
 * 的语义互相矛盾，D3D12 的运行时校验也拒绝这一组合 [推断]），然后 BEGIN_ONLY
 * 返回 SKIP；其余（NONE、END_ONLY、带 ATOMIC_COPY 或 ALIASING）按完整屏障，
 * 0030 起的两个语义位记在 flags 里由调用方写进详细行。 */
static inline enum d3d12_barrier_item_action
d3d12_barrier_flags_plan(D3D12DDI_RESOURCE_BARRIER_FLAGS flags,
                         struct d3d12_cmd_rules_error *err)
{
   uint32_t bits = (uint32_t)flags;

   if ((bits & ~D3D12_BARRIER_FLAGS_KNOWN) != 0) {
      d3d12_cmd_rules_reject(err, "Flags", bits, "has unknown bits",
                             D3D12_CMD_RULES_INVALID_ARG);
      return D3D12_BARRIER_ITEM_REJECT;
   }
   if ((bits & (D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY |
                D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY)) ==
       (D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY |
        D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY)) {
      d3d12_cmd_rules_reject(err, "Flags", bits,
                             "combines BEGIN_ONLY and END_ONLY",
                             D3D12_CMD_RULES_INVALID_ARG);
      return D3D12_BARRIER_ITEM_REJECT;
   }
   if ((bits & D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY) != 0)
      return D3D12_BARRIER_ITEM_SKIP;

   return D3D12_BARRIER_ITEM_FULL;
}

/* ---- 状态位到阶段与访问的换算 ------------------------------------------------ */

/* 列表所属队列的着色器阶段（vkd3d-proton 的 vk_queue_shader_stages）。
 * queue_flags 是列表建立时收下的 QueueFlags，按最高类型位定队列类型：3D 是图形
 * 队列（光栅化前的着色器、片元着色器与计算着色器），COMPUTE 是计算队列（计算
 * 着色器），COPY 与没有类型位时没有着色器阶段。 */
static inline uint64_t
d3d12_barrier_queue_shader_stages(D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   switch ((unsigned)d3d12_queue_flags_type(queue_flags)) {
   case D3D12DDI_COMMAND_QUEUE_FLAG_3D:
      return D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |
             D3D12_CMD_STAGE_FRAGMENT_SHADER | D3D12_CMD_STAGE_COMPUTE_SHADER;
   case D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE:
      return D3D12_CMD_STAGE_COMPUTE_SHADER;
   default:
      return D3D12_CMD_STAGE_NONE;
   }
}

/* 单个状态位的换算，queue_flags 同上。与参考不同的几处见文件头。 */
static inline void
d3d12_barrier_state_bit_convert(uint32_t bit,
                                D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags,
                                uint64_t *stages, uint64_t *access)
{
   const uint64_t queue_shader_stages =
      d3d12_barrier_queue_shader_stages(queue_flags);
   const int graphics = (unsigned)d3d12_queue_flags_type(queue_flags) ==
                        (unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_3D;

   switch (bit) {
   case D3D12DDI_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER:
      /* 常量缓冲由队列的着色器阶段按统一缓冲读；根描述符与外部描述符集按
       * 存储缓冲绑定，因此还要 SHADER_READ（参考在 CBV 按存储缓冲绑定时同样
       * 加这一位）。顶点缓冲只在图形队列上按顶点属性输入读。 */
      *stages |= queue_shader_stages;
      *access |= D3D12_CMD_ACCESS_UNIFORM_READ | D3D12_CMD_ACCESS_SHADER_READ;
      if (graphics) {
         *stages |= D3D12_CMD_STAGE_VERTEX_ATTRIBUTE_INPUT;
         *access |= D3D12_CMD_ACCESS_VERTEX_ATTRIBUTE_READ;
      }
      break;
   case D3D12DDI_RESOURCE_STATE_INDEX_BUFFER:
      *stages |= D3D12_CMD_STAGE_INDEX_INPUT;
      *access |= D3D12_CMD_ACCESS_INDEX_READ;
      break;
   case D3D12DDI_RESOURCE_STATE_RENDER_TARGET:
      *stages |= D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT;
      *access |= D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ |
                 D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE;
      break;
   case D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS:
      /* 队列的着色器阶段都可能写 UAV（图形队列上含顶点与像素着色器）；CLEAR
       * 与 TRANSFER_WRITE 覆盖清除（cmd_fill_buffer）与立即写入
       * （cmd_update_buffer）的传输写。 */
      *stages |= queue_shader_stages | D3D12_CMD_STAGE_CLEAR;
      *access |= D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE |
                 D3D12_CMD_ACCESS_TRANSFER_WRITE;
      break;
   case D3D12DDI_RESOURCE_STATE_DEPTH_WRITE:
      *stages |= D3D12_CMD_STAGE_EARLY_FRAGMENT_TESTS |
                 D3D12_CMD_STAGE_LATE_FRAGMENT_TESTS;
      *access |= D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ |
                 D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE;
      break;
   case D3D12DDI_RESOURCE_STATE_DEPTH_READ:
      *stages |= D3D12_CMD_STAGE_EARLY_FRAGMENT_TESTS |
                 D3D12_CMD_STAGE_LATE_FRAGMENT_TESTS;
      *access |= D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ;
      break;
   case D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE:
      /* 队列的着色器阶段去掉片元着色器（像素着色器读的资源是
       * PIXEL_SHADER_RESOURCE）。 */
      *stages |= queue_shader_stages & ~D3D12_CMD_STAGE_FRAGMENT_SHADER;
      *access |= D3D12_CMD_ACCESS_SHADER_READ;
      break;
   case D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE:
      *stages |= D3D12_CMD_STAGE_FRAGMENT_SHADER;
      *access |= D3D12_CMD_ACCESS_SHADER_READ;
      break;
   case D3D12DDI_RESOURCE_STATE_INDIRECT_ARGUMENT:
      /* 间接参数的读取，加上带计数缓冲时在计算着色器里改写参数的读取（参考
       * 同样总把计算着色器算上；PREDICATION 是这一位的别名）。 */
      *stages |= D3D12_CMD_STAGE_DRAW_INDIRECT | D3D12_CMD_STAGE_COMPUTE_SHADER;
      *access |= D3D12_CMD_ACCESS_INDIRECT_COMMAND_READ |
                 D3D12_CMD_ACCESS_SHADER_READ;
      break;
   case D3D12DDI_RESOURCE_STATE_COPY_DEST:
      *stages |= D3D12_CMD_STAGE_COPY;
      *access |= D3D12_CMD_ACCESS_TRANSFER_WRITE;
      break;
   case D3D12DDI_RESOURCE_STATE_COPY_SOURCE:
      *stages |= D3D12_CMD_STAGE_COPY;
      *access |= D3D12_CMD_ACCESS_TRANSFER_READ;
      break;
   case D3D12DDI_RESOURCE_STATE_RESOLVE_DEST:
      /* 解析的写在解析阶段；通道末的解析把目的视图挂成颜色附件的解析视图，
       * 写发生在颜色附件输出阶段（参考走渲染通道解析时加的同一对）。 */
      *stages |= D3D12_CMD_STAGE_RESOLVE |
                 D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT;
      *access |= D3D12_CMD_ACCESS_TRANSFER_WRITE |
                 D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ |
                 D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE;
      break;
   case D3D12DDI_RESOURCE_STATE_RESOLVE_SOURCE:
      *stages |= D3D12_CMD_STAGE_RESOLVE;
      *access |= D3D12_CMD_ACCESS_TRANSFER_READ;
      break;
   case D3D12DDI_RESOURCE_STATE_STREAM_OUT:
      /* 流输出缓冲与计数缓冲：变换反馈写缓冲、读改写计数（参考的
       * D3D12_RESOURCE_STATE_STREAM_OUT 一支），另加间接绘制阶段（计数缓冲
       * 常作间接参数读，参考同样带上）。 */
      *stages |= D3D12_CMD_STAGE_DRAW_INDIRECT |
                 D3D12_CMD_STAGE_TRANSFORM_FEEDBACK;
      *access |= D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_WRITE |
                 D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ |
                 D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE;
      break;
   case D3D12DDI_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE:
      /* 加速结构缓冲终身处在这个状态、不再转换，本头不为它产生阶段与访问
       * （文件头）；两侧都是这一状态的一项因此什么都不录。 */
      break;
   default:
      /* 视频与着色率源：全部阶段与内存读写（文件头）。 */
      *stages |= D3D12_CMD_STAGE_ALL_COMMANDS;
      *access |= D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE;
      break;
   }
}

/* 一组状态的换算：COMMON（0）按全部阶段与内存读写，组合按位展开逐位并入；
 * queue_flags 是列表的 QueueFlags。位组合在 D3D12_BARRIER_STATES_KNOWN 之外时
 * 返回 0（err 非空时填 field 与原值），调用方写一行原因、不计入。 */
static inline int
d3d12_barrier_states_convert(D3D12DDI_RESOURCE_STATES states,
                             D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags,
                             const char *field,
                             struct d3d12_cmd_rules_error *err,
                             uint64_t *stages, uint64_t *access)
{
   uint32_t bits = (uint32_t)states;

   if ((bits & ~D3D12_BARRIER_STATES_KNOWN) != 0) {
      d3d12_cmd_rules_reject(err, field, bits, "has unknown state bits",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   if (bits == D3D12DDI_RESOURCE_STATE_COMMON) {
      *stages |= D3D12_CMD_STAGE_ALL_COMMANDS;
      *access |= D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE;
      return 1;
   }
   while (bits != 0) {
      uint32_t bit = bits & (uint32_t)-(int32_t)bits;

      d3d12_barrier_state_bit_convert(bit, queue_flags, stages, access);
      bits &= ~bit;
   }
   return 1;
}

/* UAV 屏障的源与目的：两侧都按 UNORDERED_ACCESS 换算（参考的 UAVBarrier 同样
 * 把两侧都交给状态换算）。资源可为空：空资源的 UAV 屏障冲刷全部 UAV 写；本
 * 驱动对非空资源也不细分，一条全局屏障覆盖全部 UAV 写。两侧另加加速结构的
 * 构建与拷贝阶段与加速结构的读写访问：加速结构不能转换状态，构建、拷贝与
 * 着色器读之间只能用 UAV 屏障同步（参考为加速结构单独发一条这条屏障
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:21352-21355]；本驱动把两位
 * 阶段与两位访问加到每条 UAV 屏障上，多等不会漏同步）。 */
static inline void
d3d12_barrier_uav_masks(D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags,
                        uint64_t *src_stages, uint64_t *src_access,
                        uint64_t *dst_stages, uint64_t *dst_access)
{
   const uint64_t acceleration_structure_stages =
      D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_BUILD |
      D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_COPY;
   const uint64_t acceleration_structure_access =
      D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_READ |
      D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_WRITE;

   d3d12_barrier_state_bit_convert(D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS,
                                   queue_flags, src_stages, src_access);
   d3d12_barrier_state_bit_convert(D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS,
                                   queue_flags, dst_stages, dst_access);
   *src_stages |= acceleration_structure_stages;
   *src_access |= acceleration_structure_access;
   *dst_stages |= acceleration_structure_stages;
   *dst_access |= acceleration_structure_access;
}

/* ---- 转换屏障的子资源下标 --------------------------------------------------- */

/* 转换屏障里表示"全部子资源"的下标。DDI 头的同名常量在守卫
 * _D3D12DDI_CONSTANTS 之内，本前端为免重复符号整体关掉了那组常量（见
 * d3d12_adapter.h），因此在这里写值 [SDK: um/d3d12umddi.h]。 */
#define D3D12_BARRIER_ALL_SUBRESOURCES 0xFFFFFFFFu

/* 纹理的转换屏障收两个取值：0xFFFFFFFF（全部子资源）与小于子资源个数的下标。
 * 其余取值写一行原因、跳过该项。缓冲只有一个子资源，调用方不查这一项：缓冲的
 * 转换不看子资源，一次屏障覆盖整段内存。subresource_count 由调用方按资源的
 * 描述算出（d3d12_texture_rules_subresource_count），本函数只比对。 */
static inline int
d3d12_barrier_subresource_plan(uint32_t subresource, uint64_t subresource_count,
                               struct d3d12_cmd_rules_error *err)
{
   if (subresource == D3D12_BARRIER_ALL_SUBRESOURCES)
      return 1;
   if ((uint64_t)subresource < subresource_count)
      return 1;

   d3d12_cmd_rules_reject(err, "Subresource", subresource,
                          "is not 0xffffffff and not below the subresource "
                          "count",
                          D3D12_CMD_RULES_INVALID_ARG);
   return 0;
}

#endif /* D3D12_BARRIER_RULES_H */
