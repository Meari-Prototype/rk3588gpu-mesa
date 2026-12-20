/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 增强屏障的纯函数（模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/enhanced-barriers/）。
 *
 * 同步到阶段、访问到访问的换算，布局的归类与队列相容，拆分判定，子资源区间的
 * 核对，都只用参数算出结果，不做系统调用、不读模块状态，全收在本头文件
 * （header-only，static inline）。命令屏障的入口（d3d12_cmd_ebar.c）使用本头
 * 文件，单测直接 include 本文件逐个输入边界取值。
 *
 * 换算按 vkd3d-proton 的 vk_stage_flags_from_d3d12_barrier
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:22142-22259] 与
 * vk_access_flags_from_d3d12_barrier [参考: 同文件:22261-22330] 逐位写成，换成
 * d3d12_cmd_rules.h 的阶段与访问常量。状态位到布局、访问、同步的对应按规格
 * [参考: ext-src/DirectX-Specs/d3d/D3D12EnhancedBarriers.md:576-649] 的三张
 * "Equivalent ... for each D3D12_RESOURCE_STATES bit" 表；各队列类型可用的
 * 布局按同文件的"Command Queue Layout Compatibility"一节
 * [参考: 同文件:797-859]；内部布局见"Legacy layouts"一节
 * [参考: 同文件:555-574]；拆分屏障见"Split Barriers"一节
 * [参考: 同文件:715-741]；子资源区间的两种含义见"D3D12_BARRIER_SUBRESOURCE_RANGE"
 * [参考: 同文件:2185-2200]。枚举取值见 WDK 头
 * [SDK: um/d3d12umddi.h]。
 *
 * 与参考不同的每一处，原因都是本驱动没有对应的特性，或者用本驱动的常量更省：
 * - 光线追踪的四个同步位按本驱动的做法换算：RAYTRACING 换成计算着色器阶段
 *   （第一阶段没有光追着色器，内联光线查询在计算着色器里做；参考换成光追
 *   着色器阶段 [参考: 同文件:22222-22223]）；BUILD_... 与 COPY_... 照参考换成
 *   加速结构的构建与拷贝阶段 [参考: 同文件:22245-22248]；
 *   EMIT_..._POSTBUILD_INFO 换成加速结构拷贝阶段加传输的 COPY 阶段（构建后
 *   信息由 GPU 拷贝写；参考为配合传统 UAV 屏障的访问换成全部阶段
 *   [参考: 同文件:22249-22256]）。访问两位照参考换成加速结构的读与写
 *   [参考: 同文件:22322-22325]。
 * - 视频三位同步与视频六位访问换成 0，写一次原因：三类列表上不会有视频工作
 *   （d3d12_queue_rules.h 拒绝视频队列）。
 * - 同步与访问里表外的位：同步整项按全部阶段，访问按内存读写，写一次原因。
 *   参考对这些位没有分支，本驱动按最宽处理，宁可多等也不漏同步。
 * - COMMON（0）的访问按内存读写（与参考相同）；NO_ACCESS 换成 0，与别的位
 *   同置时按别的位换算并报告混置（参考按整值比较，混置时把 NO_ACCESS 位丢掉、
 *   不报告）。
 * - ALL_SHADING、NON_PIXEL_SHADING、VERTEX_SHADING 与 PIXEL_SHADING 换成列表
 *   所属队列的着色器阶段（d3d12_barrier_queue_shader_stages）；ALL_SHADING 与
 *   VERTEX_SHADING 在图形列表上另加顶点属性输入阶段，参考无条件加（本驱动在
 *   计算与复制列表上没有顶点输入）。参考把 ALL_SHADING 展开成非像素与像素
 *   着色再逐位加，本驱动直接按队列的着色器阶段取。
 * - CLEAR_UNORDERED_ACCESS_VIEW 的同步加上计算着色器（内部计算着色器清除）与
 *   全部传输阶段（cmd_fill_buffer 的传输填充）；参考加计算着色器与清除两位。
 *   纹理的 UAV 清除在起点里没有实现（d3d12_cmd_clear.c 的拒绝行写着
 *   "texture UAV clears are not implemented"），只有这两条写路径要覆盖。
 * - UNORDERED_ACCESS 的访问总带传输写：参考只在同步里有 CLEAR_UNORDERED_
 *   ACCESS_VIEW 时加这一位，本头的访问换算不看同步（入参里没有同步），与传统
 *   规则头的同一状态位一致。
 * - RESOLVE 的同步加上颜色附件输出阶段，RESOLVE_DEST 的访问加上颜色附件的读
 *   与写：本驱动一律在通道末解析，解析的目的视图挂成颜色附件的解析视图，解析
 *   的写发生在颜色附件输出阶段（与 d3d12_barrier_rules.h 的 RESOLVE_DEST 一
 *   支同一理由），因此解析的同步要等颜色附件的写完成、解析目标的访问要含颜色
 *   附件的读写。参考只在 d3d12_device_prefers_render_pass_resolves 为真时加这
 *   几项。
 * - EXECUTE_INDIRECT 的同步加上计算着色器：带计数缓冲时本驱动在内部计算着色
 *   器里按计数改写间接参数（见 d3d12_cmd_indirect.c 的文件头）。参考还按
 *   deviceGeneratedCommands 加预处理阶段，本驱动不报这一特性，不加。
 * - 同步里同时有 ALL_SHADING 与三个加速结构同步位（BUILD、COPY、EMIT）时补上
 *   清除阶段：UNORDERED_ACCESS 一行就是这个组合，运行时把
 *   传统 UAV 屏障换成增强屏障时也带这几位，本驱动的 UAV 清除与立即写入在清除
 *   阶段（与传统规则头的同一状态位一致）。三个加速结构位另各带自己的加速结构
 *   构建与拷贝阶段。
 * - 顶点与常量缓冲的访问加着色器读，深度写入的访问加深度的读：与传统规则头
 *   的同一状态位一致（根描述符与外部描述符集按存储缓冲绑定；深度与模板同一次
 *   屏障覆盖）。参考在这几处只按规格表。
 * - SHADING_RATE_SOURCE 的访问位在本驱动的访问常量里没有对应（没有着色率源的
 *   访问位），按内存读写。STREAM_OUTPUT 按参考换成变换反馈的三位访问；这三位
 *   要求的变换反馈阶段由 d3d12_barrier_stages_for_access 在合成屏障时补上，
 *   同步点了顶点着色时另加间接绘制阶段（本头的同步换算拿不到访问位：前端先换
 *   同步、再换访问，见 d3d12_cmd_ebar.c）。
 *
 * 不跟踪布局、不换算 VkImageLayout：本驱动不记子资源当前处在哪个布局，
 * LayoutBefore 只用来判定队列相容与丢弃的条件，不与"当前布局"比对，也不发按
 * 图像的屏障。理由：本驱动的图像在全部录制路径上都写 VK_IMAGE_LAYOUT_GENERAL
 * （d3d12_draw_panvk.c 文件头的布局说明）；PanVK 的布局变换处理函数
 * panvk_get_image_layout_transition_handler 对任何变换都回空（两支都 return
 * (struct panvk_image_layout_transition_handler){0}），它的阶段与访问换算因此
 * 为空，缓冲与图像的屏障在 PanVK 上与全局屏障走同一处。资源建立时的
 * InitialBarrierLayout 只写进建成行（d3d12_resource_rules.h 的
 * InitialBarrierLayout 注释）。
 *
 * 布局表每个枚举值一行：是否认识、是否内部布局（LEGACY_*）、哪些队列类型可用。
 * 视频布局在本驱动的三类列表上都算"与队列不符"。UNDEFINED 不在规格的队列表
 * 里，它表示不关心的初始布局（丢弃要求 LayoutBefore 为它），本头按任何队列都
 * 可用；VIDEO_QUEUE_COMMON 也不在规格的三张队列表里（视频队列只列 COMMON），
 * 按三种视频队列可用。LEGACY_* 五个是运行时内部换算的产物
 * [参考: 同文件:555-574]，任何队列类型都收下、不写原因。
 *
 * 只依赖 D3D12 DDI 头与三个规则头：d3d12_cmd_rules.h 经 d3d12_adapter.h 引入
 * windows.h 与 d3d12umddi.h。本文件不含 PanVK 与 kmod 的头文件。
 *
 * 文档：D12-X12-EBAR
 */

#ifndef D3D12_EBAR_RULES_H
#define D3D12_EBAR_RULES_H

#include "d3d12_barrier_rules.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_queue_rules.h"

#include <stdbool.h>
#include <stdint.h>

/* ---- 同步掩码的已知位 ------------------------------------------------------- */

/* D3D12DDI_BARRIER_SYNC 的全部位（SDK:10638-10665）。INDEX_INPUT 与
 * INPUT_ASSEMBLER 同值、EXECUTE_INDIRECT 与 PREDICATION 同值，各位只列一次。
 * 表外的位整项按最宽处理，视频三位单独分类。 */
#define D3D12_EBAR_SYNC_KNOWN                                                 \
   ((uint32_t)(D3D12DDI_BARRIER_SYNC_ALL |                                    \
               D3D12DDI_BARRIER_SYNC_DRAW |                                   \
               D3D12DDI_BARRIER_SYNC_INDEX_INPUT |                            \
               D3D12DDI_BARRIER_SYNC_VERTEX_SHADING |                         \
               D3D12DDI_BARRIER_SYNC_PIXEL_SHADING |                          \
               D3D12DDI_BARRIER_SYNC_DEPTH_STENCIL |                          \
               D3D12DDI_BARRIER_SYNC_RENDER_TARGET |                          \
               D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING |                        \
               D3D12DDI_BARRIER_SYNC_RAYTRACING |                             \
               D3D12DDI_BARRIER_SYNC_COPY |                                   \
               D3D12DDI_BARRIER_SYNC_RESOLVE |                                \
               D3D12DDI_BARRIER_SYNC_EXECUTE_INDIRECT |                       \
               D3D12DDI_BARRIER_SYNC_ALL_SHADING |                            \
               D3D12DDI_BARRIER_SYNC_NON_PIXEL_SHADING |                      \
               D3D12DDI_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO | \
               D3D12DDI_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW |            \
               D3D12DDI_BARRIER_SYNC_VIDEO_DECODE |                           \
               D3D12DDI_BARRIER_SYNC_VIDEO_PROCESS |                          \
               D3D12DDI_BARRIER_SYNC_VIDEO_ENCODE |                           \
               D3D12DDI_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE | \
               D3D12DDI_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE | \
               D3D12DDI_BARRIER_SYNC_SPLIT))

#define D3D12_EBAR_SYNC_VIDEO                                                 \
   ((uint32_t)(D3D12DDI_BARRIER_SYNC_VIDEO_DECODE |                           \
               D3D12DDI_BARRIER_SYNC_VIDEO_PROCESS |                          \
               D3D12DDI_BARRIER_SYNC_VIDEO_ENCODE))

/* 三个加速结构的同步位：与 ALL_SHADING 同置时是传统 UAV 屏障的换算结果
 * （UNORDERED_ACCESS 一行），补上清除阶段。 */
#define D3D12_EBAR_SYNC_ACCELERATION_STRUCTURE                                \
   ((uint32_t)(D3D12DDI_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE | \
               D3D12DDI_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE | \
               D3D12DDI_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO))

/* ---- 访问掩码的已知位 ------------------------------------------------------- */

/* D3D12DDI_BARRIER_ACCESS 的全部位（SDK:10668-10696）。INDIRECT_ARGUMENT 与
 * PREDICATION 同值，只列一次。表外的位按内存读写处理。 */
#define D3D12_EBAR_ACCESS_KNOWN                                               \
   ((uint32_t)(D3D12DDI_BARRIER_ACCESS_VERTEX_BUFFER |                        \
               D3D12DDI_BARRIER_ACCESS_CONSTANT_BUFFER |                      \
               D3D12DDI_BARRIER_ACCESS_INDEX_BUFFER |                         \
               D3D12DDI_BARRIER_ACCESS_RENDER_TARGET |                        \
               D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS |                     \
               D3D12DDI_BARRIER_ACCESS_DEPTH_STENCIL_WRITE |                  \
               D3D12DDI_BARRIER_ACCESS_DEPTH_STENCIL_READ |                   \
               D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE |                      \
               D3D12DDI_BARRIER_ACCESS_STREAM_OUTPUT |                        \
               D3D12DDI_BARRIER_ACCESS_INDIRECT_ARGUMENT |                    \
               D3D12DDI_BARRIER_ACCESS_COPY_DEST |                            \
               D3D12DDI_BARRIER_ACCESS_COPY_SOURCE |                          \
               D3D12DDI_BARRIER_ACCESS_RESOLVE_DEST |                         \
               D3D12DDI_BARRIER_ACCESS_RESOLVE_SOURCE |                       \
               D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ | \
               D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE | \
               D3D12DDI_BARRIER_ACCESS_SHADING_RATE_SOURCE |                  \
               D3D12DDI_BARRIER_ACCESS_VIDEO_DECODE_READ |                    \
               D3D12DDI_BARRIER_ACCESS_VIDEO_DECODE_WRITE |                   \
               D3D12DDI_BARRIER_ACCESS_VIDEO_PROCESS_READ |                   \
               D3D12DDI_BARRIER_ACCESS_VIDEO_PROCESS_WRITE |                  \
               D3D12DDI_BARRIER_ACCESS_VIDEO_ENCODE_READ |                    \
               D3D12DDI_BARRIER_ACCESS_VIDEO_ENCODE_WRITE |                   \
               D3D12DDI_BARRIER_ACCESS_NO_ACCESS))

#define D3D12_EBAR_ACCESS_VIDEO                                               \
   ((uint32_t)(D3D12DDI_BARRIER_ACCESS_VIDEO_DECODE_READ |                    \
               D3D12DDI_BARRIER_ACCESS_VIDEO_DECODE_WRITE |                   \
               D3D12DDI_BARRIER_ACCESS_VIDEO_PROCESS_READ |                   \
               D3D12DDI_BARRIER_ACCESS_VIDEO_PROCESS_WRITE |                  \
               D3D12DDI_BARRIER_ACCESS_VIDEO_ENCODE_READ |                    \
               D3D12DDI_BARRIER_ACCESS_VIDEO_ENCODE_WRITE))

/* 内存的读写掩码：COMMON 访问、表外的位与没有对应常量的两个访问位都用它。 */
#define D3D12_EBAR_ACCESS_MEMORY                                              \
   ((uint64_t)(D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE))

/* ---- 同步到阶段 ------------------------------------------------------------- */

/* 同步掩码换成阶段掩码，queue_flags 是列表建立时收下的 QueueFlags（按
 * d3d12_queue_flags_type 定队列类型）。表外的位写进 out_unknown、视频三位写进
 * out_video（调用方各写一次原因），两者都可以为空。表外的位整项按全部阶段；
 * SPLIT 单独出现时按全部阶段（参考同样如此），与别的位同置时去掉这一位再换。 */
static inline uint64_t
d3d12_ebar_sync_stages(uint32_t sync, D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags,
                       uint32_t *out_unknown, uint32_t *out_video)
{
   const uint64_t queue_shader_stages =
      d3d12_barrier_queue_shader_stages(queue_flags);
   const int graphics = (unsigned)d3d12_queue_flags_type(queue_flags) ==
                        (unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   const uint32_t unknown = sync & ~(uint32_t)D3D12_EBAR_SYNC_KNOWN;
   const uint32_t video = sync & D3D12_EBAR_SYNC_VIDEO;
   uint32_t bits = sync & ~(unknown | video);
   uint64_t stages = D3D12_CMD_STAGE_NONE;

   if (out_unknown != NULL)
      *out_unknown = unknown;
   if (out_video != NULL)
      *out_video = video;

   if (unknown != 0)
      return D3D12_CMD_STAGE_ALL_COMMANDS;
   if ((bits & D3D12DDI_BARRIER_SYNC_ALL) != 0)
      return D3D12_CMD_STAGE_ALL_COMMANDS;
   if (sync == D3D12DDI_BARRIER_SYNC_SPLIT)
      return D3D12_CMD_STAGE_ALL_COMMANDS;
   bits &= ~(uint32_t)D3D12DDI_BARRIER_SYNC_SPLIT;

   /* DRAW 是输入装配、顶点、像素、深度模板与渲染目标五位的并（参考同样先
    * 展开再逐位加）。 */
   if ((bits & D3D12DDI_BARRIER_SYNC_DRAW) != 0) {
      bits |= D3D12DDI_BARRIER_SYNC_INDEX_INPUT |
              D3D12DDI_BARRIER_SYNC_VERTEX_SHADING |
              D3D12DDI_BARRIER_SYNC_PIXEL_SHADING |
              D3D12DDI_BARRIER_SYNC_DEPTH_STENCIL |
              D3D12DDI_BARRIER_SYNC_RENDER_TARGET;
   }

   if ((bits & D3D12DDI_BARRIER_SYNC_ALL_SHADING) != 0)
      stages |= queue_shader_stages |
                (graphics ? D3D12_CMD_STAGE_VERTEX_ATTRIBUTE_INPUT : 0);
   if ((bits & D3D12DDI_BARRIER_SYNC_NON_PIXEL_SHADING) != 0)
      stages |= queue_shader_stages & ~D3D12_CMD_STAGE_FRAGMENT_SHADER;
   if ((bits & D3D12DDI_BARRIER_SYNC_PIXEL_SHADING) != 0)
      stages |= D3D12_CMD_STAGE_FRAGMENT_SHADER;
   if ((bits & D3D12DDI_BARRIER_SYNC_VERTEX_SHADING) != 0)
      stages |= D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS |
                (graphics ? D3D12_CMD_STAGE_VERTEX_ATTRIBUTE_INPUT : 0);
   if ((bits & D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING) != 0)
      stages |= D3D12_CMD_STAGE_COMPUTE_SHADER;
   if ((bits & D3D12DDI_BARRIER_SYNC_INDEX_INPUT) != 0)
      stages |= D3D12_CMD_STAGE_INDEX_INPUT;
   if ((bits & D3D12DDI_BARRIER_SYNC_DEPTH_STENCIL) != 0)
      stages |= D3D12_CMD_STAGE_EARLY_FRAGMENT_TESTS |
                D3D12_CMD_STAGE_LATE_FRAGMENT_TESTS;
   if ((bits & D3D12DDI_BARRIER_SYNC_RENDER_TARGET) != 0)
      stages |= D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT;
   if ((bits & D3D12DDI_BARRIER_SYNC_COPY) != 0)
      stages |= D3D12_CMD_STAGE_COPY;
   /* 本驱动一律在通道末解析，解析的写发生在颜色附件输出阶段，同步要等这一步
    * 的写完成（与 d3d12_barrier_rules.h 的 RESOLVE_DEST 一支同一理由）；参考
    * 只在 d3d12_device_prefers_render_pass_resolves 为真时加这一位。 */
   if ((bits & D3D12DDI_BARRIER_SYNC_RESOLVE) != 0)
      stages |= D3D12_CMD_STAGE_RESOLVE | D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT;
   /* 间接参数在间接阶段读取；带计数缓冲时本驱动在内部计算着色器里改写参数
    * （见 d3d12_cmd_indirect.c 的文件头），同步因此也要等计算着色器。参考还
    * 按 deviceGeneratedCommands 加预处理阶段，本驱动不报这一特性，不加。 */
   if ((bits & D3D12DDI_BARRIER_SYNC_EXECUTE_INDIRECT) != 0)
      stages |= D3D12_CMD_STAGE_DRAW_INDIRECT | D3D12_CMD_STAGE_COMPUTE_SHADER;
   if ((bits & D3D12DDI_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW) != 0)
      stages |= D3D12_CMD_STAGE_COMPUTE_SHADER | D3D12_CMD_STAGE_ALL_TRANSFER;

   /* 光线追踪的四位（文件头）：RAYTRACING 由计算着色器上的内联光线查询做；
    * 构建与拷贝各用加速结构的两个阶段；构建后信息由 GPU 拷贝写，另等传输的
    * COPY 阶段。 */
   if ((bits & D3D12DDI_BARRIER_SYNC_RAYTRACING) != 0)
      stages |= D3D12_CMD_STAGE_COMPUTE_SHADER;
   if ((bits & D3D12DDI_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE) != 0)
      stages |= D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_BUILD;
   if ((bits & D3D12DDI_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE) != 0)
      stages |= D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_COPY;
   if ((bits & D3D12DDI_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO) != 0)
      stages |= D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_COPY |
                D3D12_CMD_STAGE_COPY;

   /* 传统 UAV 屏障换来的同步组合：再等 UAV 清除与立即写入的清除阶段
    * （文件头）。 */
   if ((bits & D3D12DDI_BARRIER_SYNC_ALL_SHADING) != 0 &&
       (bits & D3D12_EBAR_SYNC_ACCELERATION_STRUCTURE) != 0)
      stages |= D3D12_CMD_STAGE_CLEAR;

   return stages;
}

/* ---- 访问到访问 ------------------------------------------------------------- */

/* 访问掩码换成访问掩码。表外的位写进 out_unknown、视频六位写进 out_video
 * （调用方各写一次原因），两者都可以为空；NO_ACCESS 与别的位同置时
 * out_no_access_mixed 为真（调用方写一次原因，按别的位换算）。表外的位按内存
 * 读写，与已知位的换算一起并入。 */
static inline uint64_t
d3d12_ebar_access_flags(uint32_t access, uint32_t *out_unknown,
                        uint32_t *out_video, bool *out_no_access_mixed)
{
   const uint32_t unknown = access & ~(uint32_t)D3D12_EBAR_ACCESS_KNOWN;
   const uint32_t video = access & D3D12_EBAR_ACCESS_VIDEO;
   uint32_t bits = access & ~(unknown | video);
   uint64_t flags = D3D12_CMD_ACCESS_NONE;
   bool mixed = false;

   if (out_unknown != NULL)
      *out_unknown = unknown;
   if (out_video != NULL)
      *out_video = video;

   /* COMMON（0）按内存读写；只有它一个时才这样，与别的位同置时逐位换算。 */
   if (access == D3D12DDI_BARRIER_ACCESS_COMMON) {
      if (out_no_access_mixed != NULL)
         *out_no_access_mixed = false;
      return D3D12_EBAR_ACCESS_MEMORY;
   }

   /* 只有 NO_ACCESS 一个：换成 0，不算混置。 */
   if (access == D3D12DDI_BARRIER_ACCESS_NO_ACCESS) {
      if (out_no_access_mixed != NULL)
         *out_no_access_mixed = false;
      return D3D12_CMD_ACCESS_NONE;
   }

   if (bits & D3D12DDI_BARRIER_ACCESS_NO_ACCESS) {
      mixed = true;
      bits &= ~(uint32_t)D3D12DDI_BARRIER_ACCESS_NO_ACCESS;
   }
   if (out_no_access_mixed != NULL)
      *out_no_access_mixed = mixed;

   if (unknown != 0)
      flags |= D3D12_EBAR_ACCESS_MEMORY;

   if ((bits & D3D12DDI_BARRIER_ACCESS_VERTEX_BUFFER) != 0)
      flags |= D3D12_CMD_ACCESS_VERTEX_ATTRIBUTE_READ |
               D3D12_CMD_ACCESS_SHADER_READ;
   if ((bits & D3D12DDI_BARRIER_ACCESS_CONSTANT_BUFFER) != 0)
      flags |= D3D12_CMD_ACCESS_UNIFORM_READ | D3D12_CMD_ACCESS_SHADER_READ;
   if ((bits & D3D12DDI_BARRIER_ACCESS_INDEX_BUFFER) != 0)
      flags |= D3D12_CMD_ACCESS_INDEX_READ;
   if ((bits & D3D12DDI_BARRIER_ACCESS_RENDER_TARGET) != 0)
      flags |= D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ |
               D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE;
   if ((bits & D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS) != 0)
      flags |= D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE |
               D3D12_CMD_ACCESS_TRANSFER_WRITE;
   if ((bits & D3D12DDI_BARRIER_ACCESS_DEPTH_STENCIL_WRITE) != 0)
      flags |= D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ |
               D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE;
   if ((bits & D3D12DDI_BARRIER_ACCESS_DEPTH_STENCIL_READ) != 0)
      flags |= D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ;
   if ((bits & D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE) != 0)
      flags |= D3D12_CMD_ACCESS_SHADER_READ;
   if ((bits & D3D12DDI_BARRIER_ACCESS_STREAM_OUTPUT) != 0)
      flags |= D3D12_BARRIER_ACCESS_TRANSFORM_FEEDBACK;
   if ((bits & D3D12DDI_BARRIER_ACCESS_INDIRECT_ARGUMENT) != 0)
      flags |= D3D12_CMD_ACCESS_INDIRECT_COMMAND_READ |
               D3D12_CMD_ACCESS_SHADER_READ;
   if ((bits & D3D12DDI_BARRIER_ACCESS_COPY_DEST) != 0)
      flags |= D3D12_CMD_ACCESS_TRANSFER_WRITE;
   if ((bits & D3D12DDI_BARRIER_ACCESS_COPY_SOURCE) != 0)
      flags |= D3D12_CMD_ACCESS_TRANSFER_READ;
   /* 解析目标按颜色附件的读与写加传输写：本驱动一律在通道末解析，目的视图是
    * 颜色附件的解析视图，读写发生在颜色附件输出阶段（与
    * d3d12_barrier_rules.h 的 RESOLVE_DEST 一支同一理由）；参考只在
    * d3d12_device_prefers_render_pass_resolves 为真时加这两位。 */
   if ((bits & D3D12DDI_BARRIER_ACCESS_RESOLVE_DEST) != 0)
      flags |= D3D12_CMD_ACCESS_TRANSFER_WRITE |
               D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ |
               D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE;
   if ((bits & D3D12DDI_BARRIER_ACCESS_RESOLVE_SOURCE) != 0)
      flags |= D3D12_CMD_ACCESS_TRANSFER_READ;
   /* 加速结构的读与写照参考换成本头的两位访问（文件头）。 */
   if ((bits & D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ) != 0)
      flags |= D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_READ;
   if ((bits & D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE) != 0)
      flags |= D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_WRITE;
   if ((bits & D3D12DDI_BARRIER_ACCESS_SHADING_RATE_SOURCE) != 0)
      flags |= D3D12_EBAR_ACCESS_MEMORY;

   return flags;
}

/* ---- 布局的归类与队列相容 --------------------------------------------------- */

/* 布局可用的队列类型位。三类列表按 d3d12_queue_flags_type 各取一位，三种视频
 * 队列在本驱动没有列表，只用来照规格的队列表写布局表。 */
#define D3D12_EBAR_LAYOUT_QUEUE_DIRECT        0x01u
#define D3D12_EBAR_LAYOUT_QUEUE_COMPUTE       0x02u
#define D3D12_EBAR_LAYOUT_QUEUE_COPY          0x04u
#define D3D12_EBAR_LAYOUT_QUEUE_VIDEO_DECODE  0x08u
#define D3D12_EBAR_LAYOUT_QUEUE_VIDEO_PROCESS 0x10u
#define D3D12_EBAR_LAYOUT_QUEUE_VIDEO_ENCODE  0x20u
#define D3D12_EBAR_LAYOUT_QUEUE_ALL           0x3Fu

/* 一个布局的归类。known 为假时其余两项没有意义；legacy 是运行时内部换算才用
 * 的 LEGACY_* 五个；queue_mask 是 D3D12_EBAR_LAYOUT_QUEUE_* 的位。 */
struct d3d12_ebar_layout_info {
   bool known;
   bool legacy;
   uint8_t queue_mask;
};

/* 布局的归类，按规范的队列表逐行写；表外的取值 known 为假。out 不能
 * 为空。PRESENT 与 COMMON 同值（0），按 COMMON 一行处理。 */
static inline void
d3d12_ebar_layout_info(uint32_t layout,
                       struct d3d12_ebar_layout_info *out)
{
   struct d3d12_ebar_layout_info info = { false, false, 0 };

   switch (layout) {
   case D3D12DDI_BARRIER_LAYOUT_UNDEFINED:
      /* 不关心的初始布局，不在规格的队列表里，任何队列都可用（文件头）。 */
      info.known = true;
      info.queue_mask = D3D12_EBAR_LAYOUT_QUEUE_ALL;
      break;
   case D3D12DDI_BARRIER_LAYOUT_COMMON: /* 与 PRESENT 同值 */
      info.known = true;
      info.queue_mask = D3D12_EBAR_LAYOUT_QUEUE_ALL;
      break;
   case D3D12DDI_BARRIER_LAYOUT_GENERIC_READ:
      info.known = true;
      info.queue_mask = D3D12_EBAR_LAYOUT_QUEUE_DIRECT |
                        D3D12_EBAR_LAYOUT_QUEUE_COMPUTE;
      break;
   case D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET:
   case D3D12DDI_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE:
   case D3D12DDI_BARRIER_LAYOUT_DEPTH_STENCIL_READ:
   case D3D12DDI_BARRIER_LAYOUT_RESOLVE_SOURCE:
   case D3D12DDI_BARRIER_LAYOUT_RESOLVE_DEST:
   case D3D12DDI_BARRIER_LAYOUT_SHADING_RATE_SOURCE:
      info.known = true;
      info.queue_mask = D3D12_EBAR_LAYOUT_QUEUE_DIRECT;
      break;
   case D3D12DDI_BARRIER_LAYOUT_UNORDERED_ACCESS:
   case D3D12DDI_BARRIER_LAYOUT_SHADER_RESOURCE:
   case D3D12DDI_BARRIER_LAYOUT_COPY_SOURCE:
   case D3D12DDI_BARRIER_LAYOUT_COPY_DEST:
      info.known = true;
      info.queue_mask = D3D12_EBAR_LAYOUT_QUEUE_DIRECT |
                        D3D12_EBAR_LAYOUT_QUEUE_COMPUTE;
      break;
   case D3D12DDI_BARRIER_LAYOUT_VIDEO_DECODE_READ:
   case D3D12DDI_BARRIER_LAYOUT_VIDEO_DECODE_WRITE:
      info.known = true;
      info.queue_mask = D3D12_EBAR_LAYOUT_QUEUE_VIDEO_DECODE;
      break;
   case D3D12DDI_BARRIER_LAYOUT_VIDEO_PROCESS_READ:
   case D3D12DDI_BARRIER_LAYOUT_VIDEO_PROCESS_WRITE:
      info.known = true;
      info.queue_mask = D3D12_EBAR_LAYOUT_QUEUE_VIDEO_PROCESS;
      break;
   case D3D12DDI_BARRIER_LAYOUT_VIDEO_ENCODE_READ:
   case D3D12DDI_BARRIER_LAYOUT_VIDEO_ENCODE_WRITE:
      info.known = true;
      info.queue_mask = D3D12_EBAR_LAYOUT_QUEUE_VIDEO_ENCODE;
      break;
   case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COMMON:
   case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ:
   case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_UNORDERED_ACCESS:
   case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_SHADER_RESOURCE:
   case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_SOURCE:
   case D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_DEST:
      info.known = true;
      info.queue_mask = D3D12_EBAR_LAYOUT_QUEUE_DIRECT;
      break;
   case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COMMON:
   case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_GENERIC_READ:
   case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_UNORDERED_ACCESS:
   case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_SHADER_RESOURCE:
   case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_SOURCE:
   case D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_DEST:
      info.known = true;
      info.queue_mask = D3D12_EBAR_LAYOUT_QUEUE_COMPUTE;
      break;
   case D3D12DDI_BARRIER_LAYOUT_VIDEO_QUEUE_COMMON:
      /* 规格的三张队列表没有这一行；按三种视频队列的通用布局记（文件头）。 */
      info.known = true;
      info.queue_mask = D3D12_EBAR_LAYOUT_QUEUE_VIDEO_DECODE |
                        D3D12_EBAR_LAYOUT_QUEUE_VIDEO_PROCESS |
                        D3D12_EBAR_LAYOUT_QUEUE_VIDEO_ENCODE;
      break;
   case D3D12DDI_BARRIER_LAYOUT_LEGACY_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE:
      /* 内部布局：任何队列类型都收下（文件头）。 */
      info.known = true;
      info.legacy = true;
      info.queue_mask = D3D12_EBAR_LAYOUT_QUEUE_ALL;
      break;
   case D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_SOURCE:
   case D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_DEST:
   case D3D12DDI_BARRIER_LAYOUT_LEGACY_SHADER_RESOURCE:
   case D3D12DDI_BARRIER_LAYOUT_LEGACY_PIXEL_SHADER_RESOURCE:
      info.known = true;
      info.legacy = true;
      info.queue_mask = D3D12_EBAR_LAYOUT_QUEUE_ALL;
      break;
   default:
      break;
      /* 表外的取值：known 为假、legacy 为假、没有队列位。 */
   }

   if (out != NULL)
      *out = info;
}

/* 布局能否用在列表所属的队列上：认识的布局、并且它的队列位含列表的类型位。
 * 三类列表之外的队列（视频、没有类型位）回假。 */
static inline bool
d3d12_ebar_layout_queue_ok(uint32_t layout,
                           D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   struct d3d12_ebar_layout_info info;
   uint8_t bit;

   switch ((unsigned)d3d12_queue_flags_type(queue_flags)) {
   case D3D12DDI_COMMAND_QUEUE_FLAG_3D:
      bit = D3D12_EBAR_LAYOUT_QUEUE_DIRECT;
      break;
   case D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE:
      bit = D3D12_EBAR_LAYOUT_QUEUE_COMPUTE;
      break;
   case D3D12DDI_COMMAND_QUEUE_FLAG_COPY:
      bit = D3D12_EBAR_LAYOUT_QUEUE_COPY;
      break;
   default:
      return false;
   }

   d3d12_ebar_layout_info(layout, &info);
   return info.known && (info.queue_mask & bit) != 0;
}

/* ---- 拆分屏障 --------------------------------------------------------------- */

/* 一个屏障项在拆分对里的位置：BEGIN 是开头一半（SyncAfter 为 SPLIT，源一侧仍然
 * 换算、不录）；END 是结束一半（SyncBefore 为 SPLIT，源阶段按全部阶段）；INVALID
 * 是两侧都是 SPLIT（调用方写原因、整项跳过）；NONE 不是拆分。 */
enum d3d12_ebar_split {
   D3D12_EBAR_SPLIT_NONE = 0,
   D3D12_EBAR_SPLIT_BEGIN,
   D3D12_EBAR_SPLIT_END,
   D3D12_EBAR_SPLIT_INVALID,
};

static inline enum d3d12_ebar_split
d3d12_ebar_split_plan(uint32_t sync_before, uint32_t sync_after)
{
   const uint32_t split = (uint32_t)D3D12DDI_BARRIER_SYNC_SPLIT;
   const bool begin = (sync_after & split) != 0;
   const bool end = (sync_before & split) != 0;

   if (begin && end)
      return D3D12_EBAR_SPLIT_INVALID;
   if (begin)
      return D3D12_EBAR_SPLIT_BEGIN;
   if (end)
      return D3D12_EBAR_SPLIT_END;
   return D3D12_EBAR_SPLIT_NONE;
}

/* ---- 子资源区间 ------------------------------------------------------------- */

/* 展开后的子资源区间。single 为真时 index 是单个子资源的下标；all 为真时是全部
 * 子资源；其余情况按 first_* 与 *_count 三段展开（丢弃逐个取下标用）。 */
struct d3d12_ebar_range {
   unsigned first_mip;
   unsigned mip_count;
   unsigned first_layer;
   unsigned layer_count;
   unsigned first_plane;
   unsigned plane_count;
   bool single;
   uint32_t index;
   bool all;
};

/* 核对纹理屏障的子资源区间。mips、layers、planes 是纹理的总数（三维纹理的层数
 * 是 1，由调用方给）。NumMipLevels 为 0 时 IndexOrFirstMipLevel 是单个子资源
 * 下标或 0xffffffff（全部），其余四个字段忽略；否则 mip、层、平面三段各核
 * first + count 不越过总数，count 为 0 也算越界。合法返回 1；越界返回 0，并把第一
 * 个越界的字段名写进 out_field（可为空）。r 为空按区间字段越界处理。 */
static inline int
d3d12_ebar_subresource_range(
   const D3D12DDI_BARRIER_SUBRESOURCE_RANGE_0088 *r,
   unsigned mips, unsigned layers, unsigned planes,
   struct d3d12_ebar_range *out, const char **out_field)
{
   struct d3d12_ebar_range range = { 0 };
   const uint64_t total = (uint64_t)mips * layers * planes;

   if (out != NULL)
      *out = range;
   if (out_field != NULL)
      *out_field = NULL;
   if (r == NULL) {
      if (out_field != NULL)
         *out_field = "Subresources";
      return 0;
   }

   if (r->NumMipLevels == 0) {
      if (r->IndexOrFirstMipLevel == D3D12_BARRIER_ALL_SUBRESOURCES) {
         range.all = true;
         range.mip_count = mips;
         range.layer_count = layers;
         range.plane_count = planes;
      } else {
         if ((uint64_t)r->IndexOrFirstMipLevel >= total) {
            if (out_field != NULL)
               *out_field = "IndexOrFirstMipLevel";
            return 0;
         }
         range.single = true;
         range.index = r->IndexOrFirstMipLevel;
         /* 单个下标按本驱动的子资源公式分解（d3d12_layout_rules.h 的
          * d3d12_layout_rules_subresource_index：mip 最快、平面最慢，
          * 下标 = mip + 层 × mip 数 + 平面 × mip 数 × 层数）；mip 数或层数为 0
          * 时 total 为 0，上面的越界判断已经返回 0，不会除零。 */
         range.first_mip = (unsigned)(r->IndexOrFirstMipLevel % mips);
         range.first_layer =
            (unsigned)((r->IndexOrFirstMipLevel / mips) % layers);
         range.first_plane =
            (unsigned)(r->IndexOrFirstMipLevel / (mips * layers));
         range.mip_count = 1;
         range.layer_count = 1;
         range.plane_count = 1;
      }
   } else {
      if ((uint64_t)r->IndexOrFirstMipLevel + r->NumMipLevels > mips) {
         if (out_field != NULL)
            *out_field = "NumMipLevels";
         return 0;
      }
      if ((uint64_t)r->FirstArraySlice + r->NumArraySlices > layers ||
          r->NumArraySlices == 0) {
         if (out_field != NULL)
            *out_field = "NumArraySlices";
         return 0;
      }
      if ((uint64_t)r->FirstPlane + r->NumPlanes > planes ||
          r->NumPlanes == 0) {
         if (out_field != NULL)
            *out_field = "NumPlanes";
         return 0;
      }

      range.first_mip = r->IndexOrFirstMipLevel;
      range.mip_count = r->NumMipLevels;
      range.first_layer = r->FirstArraySlice;
      range.layer_count = r->NumArraySlices;
      range.first_plane = r->FirstPlane;
      range.plane_count = r->NumPlanes;
      range.all = range.first_mip == 0 && range.mip_count == mips &&
                  range.first_layer == 0 && range.layer_count == layers &&
                  range.first_plane == 0 && range.plane_count == planes;
   }

   if (out != NULL)
      *out = range;
   return 1;
}

#endif /* D3D12_EBAR_RULES_H */
