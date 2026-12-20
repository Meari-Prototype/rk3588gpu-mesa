/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 多视口的槽位、按号取值与硬件寄存器的并集，以及分层渲染的层数换算。
 *
 * Mali 没有视口结构：视口变换由编译器放进顶点着色器，硬件只有一组裁剪框
 * （SCISSOR_BOX）与一组深度夹取（LOW_DEPTH_CLAMP、HIGH_DEPTH_CLAMP）。绑定多个
 * 视口时，驱动对每个活动视口算"视口矩形 ∩ 该视口的裁剪框"，取所有视口的并集写进
 * 裁剪框；深度范围同样取所有视口的并集写进深度夹取。每个视口自己的框由片元着色器
 * 按视口号再判一次，本头只算硬件那一组值。
 *
 * 并集是外包络，不是每个视口自己的框：某个视口的图元落在别的视口的框里时硬件不裁它。
 * 各视口的深度范围不同又开了深度夹取时，图元按所有视口的并集夹，与 D3D 按所属视口
 * 夹的要求不同，这是已知限制；各视口范围相同时没有这个差别。
 *
 * 只有一个视口时，并集就是那一个视口的取值，写出的寄存器保持不变。活动个数为 0
 * （从未设过）时按 0 号槽的一组值算，同样保持不变。
 *
 * 顶点程序写视口号（SV_ViewportArrayIndex）时，0 号视口那一组 scale/offset 不够用：
 * 驱动在批次内存里放一张视口数组（16 个槽各一条 32 字节的记录，格式由下面的
 * pan_viewport_array_record 定义），顶点程序按视口号读自己那条；数组的设备地址与
 * 数组的条数作为两个系统值交给着色器。不写视口号的程序仍读 0 号视口那组系统值，
 * 命令流与着色器都与不支持视口数组时相同。
 *
 * 每个槽取各自那一套状态的同号槽，不按设过的个数夹（pan_viewport_slot_state）。没设过
 * 的槽保持 D3D 的缺省值：视口各项为 0（D3D11.3 功能规范第 15.6 节 "If a Viewport has
 * not been set, then the default is a Viewport with all extents 0"），裁剪框为空
 * {0, 0, 0, 0}（第 15.7 节 "The default Scissor Rectangle is an empty Scissor
 * Rectangle"）。上下文建时两套状态清零；前端把视口或裁剪框改少时，运行时按
 * ClearViewports / ClearScissorRects 把多出的槽清零（d3d10umd 的 Rasterizer.cpp）。两种
 * 槽都是这个缺省值：框为空，不参与硬件裁剪框的并集；视口号选到它时图元一个像素都不画
 * （视口的 x/y 范围总是隐含一次裁剪，第 15.6 节）。
 *
 * 本头只依赖 util/macros.h 与 pan_fb_size.h 的帧缓冲范围（另加标准库的 assert.h），
 * 用于主机单测直接包含，不需要创建屏幕。
 */
// 文档：D3D-PIPE-STATE、D11-OPT-VPRT

#ifndef PAN_VIEWPORT_ARRAY_H
#define PAN_VIEWPORT_ARRAY_H

#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

#include "util/macros.h"

#include "pan_fb_size.h"

/* 视口与裁剪框的槽数，与 gallium 的 PIPE_MAX_VIEWPORTS 相同。上下文按这个数存两套
 * 动态状态，set 入口把传入的区间夹到这个范围。 */
#define PAN_MAX_VIEWPORTS 16

/* 把 set_viewport_states / set_scissor_states 的区间夹到 0～15 号槽。返回实际要写的
 * 槽数，*first 是夹后的起始槽。个数为 0、或起始槽在 16 及以后时返回 0，一个槽也不写。
 *
 * 前端（D3D）给的起始槽恒为 0、个数不超过 16；gallium 的公共状态跟踪可以给别的
 * 起始槽，超出范围的槽丢掉而不是触发断言。 */
static inline unsigned
pan_viewport_array_clamp(unsigned start_slot, unsigned count, unsigned *first)
{
   if (start_slot >= PAN_MAX_VIEWPORTS || count == 0) {
      *first = 0;
      return 0;
   }

   *first = start_slot;
   return MIN2(count, PAN_MAX_VIEWPORTS - start_slot);
}

/* 硬件裁剪框与深度夹取的并集取几个槽，也是多视口变体的判据：视口与裁剪框两套状态的
 * 较大者，至少 1、至多 16。这些槽以外的槽都没设过，框为空，不影响并集。 */
static inline unsigned
pan_viewport_array_slot_count(unsigned viewport_count, unsigned scissor_count)
{
   return CLAMP(MAX2(viewport_count, scissor_count), 1, PAN_MAX_VIEWPORTS);
}

/* 第 slot 个槽的视口（或裁剪框）取那一套状态的第几个槽。count 是那一套设过的个数：
 * 为 0（从没设过）时都取 0 号槽，与只有一组状态时相同；否则取同号槽，不按 count 夹
 * ——不小于 count 的槽没设过（或被运行时清零），是 D3D 的缺省值（见文件头）。夹到
 * 0 号槽会把选到没设过的视口的图元画进 0 号视口。slot 由调用方保证小于 16。 */
static inline unsigned
pan_viewport_slot_state(unsigned slot, unsigned count)
{
   assert(slot < PAN_MAX_VIEWPORTS);

   return count ? slot : 0;
}

/* 视口数组（顶点阶段）与逐视口裁剪框数组（片元阶段）的条数：恒为 16，0～15 号视口号
 * 各有自己的一条，没设过的槽是缺省值。 */
#define PAN_VIEWPORT_ARRAY_SLOTS PAN_MAX_VIEWPORTS

/* 这次绘制的顶点与片元两个阶段要不要按多视口的变体编（着色器键的 multi_viewport）。
 * 多视口的变体里视口号占 vary 缓冲的固定槽：顶点一侧没写视口号时补一条常量 0 的输出，
 * 片元一侧读视口号做逐视口裁剪，读 varying 改经描述符，两侧的槽号由描述符对齐。
 *
 * 两种情况要按多视口编：
 *   - 绘制取的槽多于一个（slot_count，见 pan_viewport_array_slot_count）；
 *   - 光栅化前的最后一个阶段写视口号（writes_index）。编译器把视口号写进 vary 缓冲的
 *     固定槽，普通 varying 排在它之后、整体高一槽；单视口的片段着色器只读普通
 *     varying 时用 LD_VAR_BUF，偏移按自己不含视口号的输入掩码算，会读到低一槽。只有
 *     一个槽时任何视口号都落到 0 号视口，多视口变体的取值与单视口相同。
 *
 * 两者都不满足时按单视口编，着色器与命令流都与只有一个视口时相同。 */
static inline bool
pan_viewport_multi_variant(unsigned slot_count, bool writes_index)
{
   return slot_count > 1 || writes_index;
}

/* 编出来的顶点程序写不写视口号：应用写了，或者按多视口的变体编（键的 multi_viewport）
 * 且这个程序光栅化（idvs，走 IDVS）时补一条常量 0 的输出（pan_shader.c 的
 * panfrost_nir_init_viewport_index）。光栅化前的最后一个阶段——顶点着色器、几何链的
 * rast 段、域的硬件变体——都按这条编，键各自取 panfrost_multi_viewport。 */
static inline bool
pan_vs_variant_writes_viewport(bool app_writes, bool multi_viewport, bool idvs)
{
   return app_writes || (multi_viewport && idvs);
}

/* 片元阶段逐视口裁剪的框数组条数（片段着色器读的系统值
 * PAN_SYSVAL_FS_VIEWPORT_SCISSOR_COUNT）。这次光栅化的顶点程序写了视口号时取数组的
 * 条数 16（PAN_VIEWPORT_ARRAY_SLOTS）；没写时取 0，片段着色器整段跳过：槽里没有值，
 * 按它取框会取到别的视口的框。取 0 时硬件裁剪框是全部槽的并集，图元不按 0 号视口与
 * 0 号裁剪框裁，所以多视口的绘制里光栅化的程序必须写视口号
 *（pan_vs_variant_writes_viewport）。 */
static inline unsigned
pan_fs_viewport_scissor_slots(bool producer_writes_index)
{
   return producer_writes_index ? PAN_VIEWPORT_ARRAY_SLOTS : 0;
}

/* 视口号选第几条记录：不小于 count 时按 0 号取。着色器两侧的 count 是数组的条数 16
 *（pan_viewport_array_shader_count、pan_fs_viewport_scissor_slots），规则就是 D3D 的：
 * "Values outside [0..n-1] are treated as 0 for indexing viewports"，n 是视口的最大
 * 个数 16（D3D11.3 功能规范第 15.8.1 节）。0～15 之内、没设过的视口号取到的是缺省值的
 * 那一条，图元画不出来。count 为 0 时一律取 0 号。 */
static inline unsigned
pan_viewport_array_index(unsigned index, unsigned count)
{
   return index < count ? index : 0;
}

/* 顶点程序按视口号取记录时比较的上界（系统值 PAN_SYSVAL_VIEWPORT_ARRAY_COUNT）：视口
 * 数组的条数 16，与设过几个视口无关。视口号不小于它时取 0 号记录。 */
static inline unsigned
pan_viewport_array_shader_count(void)
{
   return PAN_VIEWPORT_ARRAY_SLOTS;
}

/* 一个视口一条记录，32 字节：前 16 字节放 scale 的三个分量，后 16 字节放 translate
 * 的三个分量，两个第 4 分量留空。顶点程序按视口号一次读半条 16 字节、取前三个分量，
 * 所以记录按 32 字节排，两个半条的地址都按 16 字节对齐。 */
#define PAN_VIEWPORT_ARRAY_ENTRY_SIZE    32
#define PAN_VIEWPORT_ARRAY_SCALE_OFFSET  0
#define PAN_VIEWPORT_ARRAY_OFFSET_OFFSET 16

/* 一条视口的记录内容。scale 与 translate 原样抄 pipe_viewport_state 的两组值，不在这里
 * 换算：只有 0 号视口时，顶点程序读到的数与 0 号视口那两个系统值给出的数逐值相同。
 *
 * 视口的深度范围不套 PanVK 的 37.7E-06 下限。那个下限是 Vulkan 一侧为了让深度裁剪在
 * 上下限相等时不失效而加的；D3D 的视口把 NDC 的 z 映射到 [MinDepth, MaxDepth]，两者
 * 相等时整片图元落在同一个深度上是合法结果，套下限反而改变了单视口时的取值。 */
static inline void
pan_viewport_array_record(const float scale[3], const float translate[3],
                          float *out)
{
   out[0] = scale[0];
   out[1] = scale[1];
   out[2] = scale[2];
   out[3] = 0.0f;
   out[4] = translate[0];
   out[5] = translate[1];
   out[6] = translate[2];
   out[7] = 0.0f;
}

/* 按视口号取一条记录的字节偏移。entry_size 是记录的大小：顶点阶段的视口记录 32
 * 字节，片元阶段逐视口裁剪的框记录 16 字节（pan_context.h 的
 * PAN_FS_VIEWPORT_SCISSOR_ENTRY_SIZE）。视口号不小于 count（数组条数）时按 0 号取
 * （pan_viewport_array_index），与两个阶段生成地址用的是同一条规则。 */
static inline unsigned
pan_viewport_array_entry_offset(unsigned index, unsigned count,
                                unsigned entry_size)
{
   assert(entry_size != 0);

   return pan_viewport_array_index(index, count) * entry_size;
}

/* 顶点程序按视口号取记录的字节偏移：视口号不小于 count（数组条数）时按 0 号取
 * （pan_viewport_array_index），half 是 scale 或 offset 半条在记录里的偏移。顶点阶段
 * 的后处理（pan_shader.c）按同一套取值生成地址，这一步在这里只用于单测逐值核对。 */
static inline unsigned
pan_viewport_array_record_offset(unsigned index, unsigned count, unsigned half)
{
   assert(half == PAN_VIEWPORT_ARRAY_SCALE_OFFSET ||
          half == PAN_VIEWPORT_ARRAY_OFFSET_OFFSET);

   return pan_viewport_array_entry_offset(index, count,
                                          PAN_VIEWPORT_ARRAY_ENTRY_SIZE) +
          half;
}

/* ---- 着色器一侧的取值 ---- */

/* 系统值 UBO 里每个系统值占一格 vec4，两个半条都从一格的起点开始放。 */
#define PAN_SYSVAL_UBO_STRIDE 16

/* 一条系统值读的范围。NIR 的 load_ubo 要求 range 非 0（nir_validate.c），range_base
 * 与 range 给出这条读一定落进的字节区间 [range_base, range_base + range]；
 * range_base 是这条读在系统值 UBO 里的字节偏移，range 是读的字节数。驱动新生成的
 * 四条读（视口数组地址、活动视口个数各两条，顶点阶段与片元阶段各一套）都带这一对
 * 取值。 */
struct pan_viewport_ubo_range {
   unsigned base; /* range_base */
   unsigned size; /* range */
};

static inline struct pan_viewport_ubo_range
pan_viewport_ubo_load_range(unsigned slot_offset, unsigned bytes)
{
   assert(bytes != 0 && bytes <= PAN_SYSVAL_UBO_STRIDE);

   return (struct pan_viewport_ubo_range){.base = slot_offset, .size = bytes};
}

/* 写入之后的活动个数（循环取槽的上界）。只延长，不缩短。
 *
 * 缩短会丢掉别的调用写过的槽：u_blitter 的存/取按 gallium 的单价视口约定调这个入口
 * （起始槽 0、个数 1），若起始槽为 0 时就缩短，多视口的绘制在中间插入一次清除或拷贝
 * 之后只剩 0 号槽。前端复位成较少的视口时，高号槽由运行时按 ClearViewports 清零，
 * 清过的槽的框为空、不参与并集（见 pan_viewport_box_union_add），不需要靠缩短个数来
 * 失效。 */
static inline unsigned
pan_viewport_array_count_after_update(unsigned old_count, unsigned start_slot,
                                      unsigned count)
{
   return MIN2(MAX2(old_count, start_slot + count), PAN_MAX_VIEWPORTS);
}

/* 硬件裁剪框的并集。空的框（下界不小于上界）不参与：pan_fb_clip_range 用
 * {1, 1, 1, 1} 表示"与帧缓冲或裁剪框无交"，它参与并集会把并集的下界压到 1。 */
struct pan_viewport_box_union {
   struct pan_fb_range range;
   bool has_range;
};

static inline struct pan_viewport_box_union
pan_viewport_box_union_begin(void)
{
   return (struct pan_viewport_box_union){
      .range = {.minx = 1, .miny = 1, .maxx = 1, .maxy = 1},
      .has_range = false,
   };
}

static inline void
pan_viewport_box_union_add(struct pan_viewport_box_union *u,
                           struct pan_fb_range box)
{
   if (pan_fb_range_empty(box))
      return;

   if (!u->has_range) {
      u->range = box;
      u->has_range = true;
      return;
   }

   u->range = pan_fb_union_range(u->range, box);
}

/* 并集结果。所有槽都空时返回空范围 {1, 1, 1, 1}，与 pan_fb_clip_range 的表示相同，
 * 调用方据此判"整次绘制不产生像素"。 */
static inline struct pan_fb_range
pan_viewport_box_union_result(const struct pan_viewport_box_union *u)
{
   return u->has_range ? u->range
                       : (struct pan_fb_range){.minx = 1,
                                              .miny = 1,
                                              .maxx = 1,
                                              .maxy = 1};
}

/* 硬件深度夹取的并集。倒置的范围按小到大换过来，与只有 0 号视口时写夹取寄存器的
 * 取法一致。 */
struct pan_viewport_depth {
   float min;
   float max;
};

struct pan_viewport_depth_union {
   struct pan_viewport_depth range;
   bool has_range;
};

static inline struct pan_viewport_depth_union
pan_viewport_depth_union_begin(void)
{
   return (struct pan_viewport_depth_union){0};
}

static inline void
pan_viewport_depth_union_add(struct pan_viewport_depth_union *u, float min,
                             float max)
{
   if (min > max) {
      float tmp = min;

      min = max;
      max = tmp;
   }

   if (!u->has_range) {
      u->range = (struct pan_viewport_depth){.min = min, .max = max};
      u->has_range = true;
      return;
   }

   u->range.min = MIN2(u->range.min, min);
   u->range.max = MAX2(u->range.max, max);
}

static inline struct pan_viewport_depth
pan_viewport_depth_union_result(const struct pan_viewport_depth_union *u)
{
   return u->range;
}

/* 分层渲染的层数换算。
 *
 * 帧缓冲层数取绑定的所有颜色与深度/模板视图覆盖层数的最小值：某个附件的层数比
 * 别的附件少时，多出来的层在那个附件上没有对应的层可写。一个附件都没绑时为 1 层。
 *
 * 每层一个帧缓冲描述符；tiler 描述符每 8 层一个（v10 的 tiler 描述符最多管 8 层）。
 * 层数为 1 时两者都是 1，命令流保持不变。一个批最多 256 层（pan_layer_count_cap），
 * 超过时只绑前 256 层。 */

/* 一个 tiler 描述符最多管的层数，与 PanVK 的 MAX_LAYERS_PER_TILER_DESC 相同。 */
#define PAN_LAYERS_PER_TILER_DESC 8

/* 一个绑定视图覆盖的层数。last 小于 first（没绑或占位）时按 1 层。 */
static inline unsigned
pan_layer_range_count(unsigned first_layer, unsigned last_layer)
{
   return last_layer >= first_layer ? last_layer - first_layer + 1 : 1;
}

/* 层数取最小值：按 pan_batch_layer_count_add 逐个绑定累计，最后用
 * pan_batch_layer_count_result 取值。一个绑定都没加时结果是 1 层。 */
static inline unsigned
pan_batch_layer_count_begin(void)
{
   return UINT_MAX;
}

static inline unsigned
pan_batch_layer_count_add(unsigned count, unsigned first_layer,
                          unsigned last_layer)
{
   return MIN2(count, pan_layer_range_count(first_layer, last_layer));
}

static inline unsigned
pan_batch_layer_count_result(unsigned count)
{
   return count == UINT_MAX ? 1 : MAX2(count, 1);
}

/* 帧缓冲描述符的个数：每层一个。 */
static inline unsigned
pan_layer_fbd_count(unsigned layer_count)
{
   return MAX2(layer_count, 1);
}

/* tiler 描述符的个数：层数除以 8 向上取整，最少 1 个。 */
static inline unsigned
pan_layer_td_count(unsigned layer_count)
{
   return DIV_ROUND_UP(pan_layer_fbd_count(layer_count),
                       PAN_LAYERS_PER_TILER_DESC);
}

/* 层数上限：帧缓冲描述符的层号字段（Internal layer index 与 frame_argument）只有
 * 8 位，tiler 描述符的 Layer count 也是 8 位（存层数减一），一个批最多 256 层。
 * 绑定的视图超过这个数时只绑前 256 层，原因由 pan_cmdstream.c 的 emit_fbd 每进程
 * 写一行。 */
#define PAN_MAX_LAYERS 256

static inline unsigned
pan_layer_count_cap(unsigned count)
{
   return MIN2(count, PAN_MAX_LAYERS);
}

/* 层范围的分段：把 [first_layer, last_layer] 按顺序切成每段不超过 PAN_MAX_LAYERS
 * 层的段，各段相接、不重叠、合起来正好是原范围。
 *
 * 用途：清除一类对每层做同一件事的内部操作，目标的层数超过一个批能绑的层数时，
 * 每段绑一次、画一次，每层都被写到。应用自己的绘制不能这样分（各层的内容由
 * 应用的着色器决定），仍只绑前 PAN_MAX_LAYERS 层。
 *
 * 层数不超过 PAN_MAX_LAYERS 时只有一段，起止层就是传入的原值（last 小于 first
 * 的占位范围也原样返回），调用方的路径与不分段时相同。 */
struct pan_layer_range {
   unsigned first_layer;
   unsigned last_layer;
};

static inline unsigned
pan_layer_chunk_count(unsigned first_layer, unsigned last_layer)
{
   return DIV_ROUND_UP(pan_layer_range_count(first_layer, last_layer),
                       PAN_MAX_LAYERS);
}

/* 第 chunk 段的起止层，chunk 小于 pan_layer_chunk_count。 */
static inline struct pan_layer_range
pan_layer_chunk(unsigned first_layer, unsigned last_layer, unsigned chunk)
{
   if (pan_layer_chunk_count(first_layer, last_layer) == 1)
      return (struct pan_layer_range){first_layer, last_layer};

   const unsigned first = first_layer + chunk * PAN_MAX_LAYERS;

   return (struct pan_layer_range){
      .first_layer = first,
      .last_layer = MIN2(last_layer, first + PAN_MAX_LAYERS - 1),
   };
}

/* 第 layer 层用第几个 tiler 描述符。描述符按层号每 8 层一个，与
 * pan_layer_td_count 一致。 */
static inline unsigned
pan_layer_td_index(unsigned layer)
{
   return layer / PAN_LAYERS_PER_TILER_DESC;
}

/* 第 td_index 个 tiler 描述符覆盖的起始层。帧缓冲描述符的层偏移按这个值填，
 * 用来算 internal_layer_index（层号减起始层）。 */
static inline unsigned
pan_layer_td_first_layer(unsigned td_index)
{
   return td_index * PAN_LAYERS_PER_TILER_DESC;
}

/* 第 td_index 个 tiler 描述符覆盖的层数：前面的描述符都管满 8 层，最后一个按余数。
 * td_index 超出层数范围时返回 0。 */
static inline unsigned
pan_layer_td_layer_count(unsigned layer_count, unsigned td_index)
{
   unsigned first_layer = pan_layer_td_first_layer(td_index);

   return first_layer < layer_count
             ? MIN2(layer_count - first_layer, PAN_LAYERS_PER_TILER_DESC)
             : 0;
}

#endif /* PAN_VIEWPORT_ARRAY_H */
