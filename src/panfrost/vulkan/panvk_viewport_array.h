/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 多视口的视口参数数组。Mali 没有视口结构，视口变换在顶点着色器里做，读的是一组
 * scale 与 offset。程序只用 0 号视口时这两个值放在图形 sysval 里；写了视口号的
 * 程序改成按视口号从数组里取，数组由指令缓冲写进内存。记录的格式与一个视口的深
 * 度范围算式在这里，驱动与离线单测共用一份；记录格式与编译器的
 * PAN_NIR_VIEWPORT_RECORD_* 相同（panvk_viewport_array.c 里有静态断言）。按号取记录
 * 的下标规则是下面的 panvk_viewport_array_index；着色器里的同一条规则由编译器的
 * pan_nir_viewport_array_index 生成，驱动取号的三处都调它。
 */
// 文档：VK-RAST-VPORT

#ifndef PANVK_VIEWPORT_ARRAY_H
#define PANVK_VIEWPORT_ARRAY_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "compiler/shader_enums.h"
#include "util/bitscan.h"
#include "util/bitset.h"
#include "util/macros.h"
#include "vulkan/runtime/vk_graphics_state.h"

struct nir_shader;

/* 一个视口一条记录，32 字节：前 16 字节是 scale 与一个空分量，后 16 字节是
 * offset 与一个空分量，都是 32 位浮点。着色器按两个 16 字节的读取，所以记录按
 * 32 字节、两个半条按 16 字节对齐。
 */
#define PANVK_VIEWPORT_ARRAY_ENTRY_SIZE    32
#define PANVK_VIEWPORT_ARRAY_SCALE_OFFSET  0
#define PANVK_VIEWPORT_ARRAY_OFFSET_OFFSET 16

/* 数组地址与活动视口个数这两个 sysval 在图形 sysval 缓冲里的位置。降
 * load_viewport_scale/offset 时按这里的偏移取数。sysval_base 是驱动拼 sysval 用的
 * 基准（SYSVALS_PUSH_CONST_BASE），离线单测给同一个值即可。
 */
struct panvk_viewport_array_layout {
   uint32_t sysval_base;
   uint32_t addr_offset;
   uint32_t count_offset;
   uint32_t entry_stride;
};

/* Vulkan 规范：写到 gl_ViewportIndex 的值不小于 viewportCount 时，图元落在哪个
 * 视口由实现定义。这里取 0 号视口。 */
static inline uint32_t
panvk_viewport_array_index(uint32_t index, uint32_t count)
{
   return index < count ? index : 0;
}

/* 视口号这个 varying 在缓冲里的位置：固定槽 0。
 *
 * 编译器排 varying 缓冲的规则是“特殊槽在前、一般槽在后”，每个槽 16 字节：
 * 特殊槽的字节偏移是
 * 16 × popcount(mask & BITFIELD_MASK(location))，一般槽是
 * 16 × (popcount(mask) + location - VARYING_SLOT_VAR0)，mask 是
 * pan_compile_inputs.fixed_varying_mask。
 * mask 为 0 时 PanVK 从来没填过它，视口号（23）与 VARYING_SLOT_VAR0（32）都落到偏移 0，
 * 视口号与应用的第一个 varying 撞车。
 *
 * PanVK 把视口号这一条放进固定槽，且只在应用打开 multiViewport 时放：顶点着色器与
 * 片元着色器都用下面这一个判断给出的掩码，不看各阶段写了/读了什么——片元着色器可以与
 * 顶点着色器分开编（EXT_graphics_pipeline_library），按各阶段推导会让两边排出不同的
 * 布局。应用打开 shaderClipDistance 或 shaderCullDistance 时，裁剪与剔除距离的两个槽
 * 也进固定槽、排在视口号前面，掩码见 panvk_clip_cull.h。只开 multiViewport 时视口号
 * 占固定槽 0（第 0～15 字节），一般 varying 从 16 字节起，VARYING_SLOT_VAR0 是槽 1、
 * VAR1 是槽 2，依此类推。multiViewport 与裁剪、剔除能力都不打开时掩码是 0，槽号与
 * 算式不变，程序二进制与命令流都不变。
 *
 * 驱动排缓冲的三处都按这里的算式镜像编译器：编译着色器时填掩码，绘制时排 varying 的属性
 * 描述符，以及 Bifrost 的链接。
 */
#define PANVK_VARYING_SLOT_BYTES 16

static inline uint32_t
panvk_fixed_varying_mask(bool multi_viewport)
{
   return multi_viewport ? VARYING_BIT_VIEWPORT : 0;
}

/* 一个 varying 在缓冲里的槽号，算式与编译器的 bi_varying_base_bytes 相同。
 * 乘
 * PANVK_VARYING_SLOT_BYTES 就是字节偏移。 */
static inline uint32_t
panvk_varying_slot(gl_varying_slot location, uint32_t fixed_varying_mask)
{
   if (location >= VARYING_SLOT_VAR0) {
      return util_bitcount(fixed_varying_mask) +
             (uint32_t)(location - VARYING_SLOT_VAR0);
   }

   return util_bitcount(fixed_varying_mask & BITFIELD_MASK(location));
}

static inline uint32_t
panvk_varying_byte_offset(gl_varying_slot location, uint32_t fixed_varying_mask)
{
   return PANVK_VARYING_SLOT_BYTES *
          panvk_varying_slot(location, fixed_varying_mask);
}

/* v10 的 output_count/input_count 是一般 varying 的个数，固定槽不占这两项。
 * 没开固定槽时保留旧路径的取值；开了以后两边都要加上同一份固定槽数。 */
static inline uint32_t
panvk_varying_slot_count(uint32_t fixed_varying_mask, uint32_t vs_count,
                         uint32_t fs_count)
{
   uint32_t count = MAX2(vs_count, fs_count);

   return count + (fixed_varying_mask ?
                      util_bitcount(fixed_varying_mask) : 0);
}

/* 片元着色器能不能用 LD_VAR_BUF_IMM 读 varying。
 *
 * LD_VAR_BUF_IMM 的字节偏移是 8 位立即数（Valhall ISA.xml 里 LD_VAR_BUF_IMM 的
 * index 字段，0～255），编译器把槽的起始字节偏移原样放进去（bifrost_compile.c 的
 * bi_emit_load_vary 与 bi_varying_offset）。起始偏移大于 255 时高位被截掉，读到的
 * 是前面的槽。一般 varying 按 location 稀疏排在固定槽之后，所以要按"固定槽数 +
 * 读到的最高一般槽"判断，不能按输入个数判断：location 2 起的 float[8] 只有 8 个
 * 输入，固定槽打开 8 个时末两个元素排在第 256、272 字节。
 *
 * general_inputs 是片元着色器读的一般 varying，第 0 位是 VARYING_SLOT_VAR0。返回
 * 真时最后一个槽的起始偏移不大于 240；返回假时整段改用 LD_VAR 与属性描述符。 */
static inline bool
panvk_fs_ld_var_buf_imm_fits(uint32_t fixed_varying_mask,
                             uint64_t general_inputs)
{
   const uint32_t slots =
      util_bitcount(fixed_varying_mask) + util_last_bit64(general_inputs);

   return slots * PANVK_VARYING_SLOT_BYTES <= 256;
}

/* 这次绘制会运行的图形阶段，按 mesa_shader_stage 的位排。绑了网格着色器时硬件顶点
 * 阶段运行的是网格的光栅段，网格着色器写逐图元视口号时读者在光栅段，所以网格阶段也
 * 算在内。元操作的绘制只有顶点与片元两个阶段：应用绑着的外壳、域、几何、网格着色器
 * 留在命令缓冲状态里，但不参加这次绘制。 */
static inline uint32_t
panvk_viewport_array_draw_stages(bool vk_meta)
{
   const uint32_t vs_fs =
      BITFIELD_BIT(MESA_SHADER_VERTEX) | BITFIELD_BIT(MESA_SHADER_FRAGMENT);

   return vk_meta ? vs_fs
                  : vs_fs | BITFIELD_BIT(MESA_SHADER_TESS_CTRL) |
                       BITFIELD_BIT(MESA_SHADER_TESS_EVAL) |
                       BITFIELD_BIT(MESA_SHADER_GEOMETRY) |
                       BITFIELD_BIT(MESA_SHADER_MESH);
}

/* 这次绘制要不要分配视口数组并写 viewport_array.addr。
 *
 * viewport_count > 1：普通多视口绘制，视口号本来就是按号取的。
 * stage_readers：第 i 位（mesa_shader_stage）为 1 表示绑在阶段 i 的着色器有一个
 * 变体读了 viewport_array.addr。驱动对每个绑着的着色器的每个变体查它用到的 sysval
 * 位图，不区分哪个变体是这次绘制的硬件顶点阶段：读者由编译结果给出，不由绘制路径
 * 的形状推断。顶点着色器写非常量视口号时读者是它的硬件变体；有细分、没有几何
 * 着色器时是域着色器的硬件变体；几何着色器的读者不只 rast 段（直通着色器搬运的
 * 视口号槽在几何段里是逐顶点输入，多边形模式着色器在主段按布局偏移读视口缩放）。
 * vk_meta：这次绘制是元操作，只算顶点与片元两个阶段的读者。
 *
 * 漏掉任何一个读者时分配被跳过，地址留在 0，着色器按 0 地址读全局内存就是 GPU
 * 页错误（开发板实测：只看顶点变体时软件几何路径的绘制设备丢失；只看顶点变体与
 * 几何着色器时，细分管线、1 个视口、域着色器写视口号的绘制设备丢失）。多算一个
 * 读者只多分配一条 32 字节的记录。地址分配不出来时让绘制报错，不把 0 交给 GPU。 */
static inline bool
panvk_viewport_array_needed(uint32_t viewport_count, uint32_t stage_readers,
                            bool vk_meta)
{
   return viewport_count > 1 ||
          (stage_readers & panvk_viewport_array_draw_stages(vk_meta)) != 0;
}

/* 没写视口号的着色器在固定槽里写 0：放在 panvk_viewport_array.c。
 *
 * 应用没写 gl_ViewportIndex 时，规范把所有图元当视口 0。这个槽里若是缓冲里的旧值，
 * 片元着色器按号取到的就是别人的框，所以要在槽里真写一个 0。打开 multiViewport
 * （掩码里有视口号）时驱动对顶点着色器、域着色器与几何着色器各调一次，自己写了
 * 视口号的程序不动：
 *
 * - 顶点着色器：没有细分与几何着色器时，它的硬件变体写 varying；软件变体的输出经
 *   内部几何着色器原样移动到 varying。
 * - 域着色器：细分管线没有几何着色器时，它的硬件变体写 varying；软件变体同上。
 *   不补时这个槽没人写：片元着色器在多个视口的绘制上按旧值取裁剪框。
 * - 几何着色器：它的 rast 段写 varying，每个发射的顶点各写一次。
 *
 * 位置要排在 nir_assign_io_var_locations 与各阶段的 I/O 降低之前：这条输出要分配
 * 驱动位置，才算进 varyings.output 与缓冲的槽数；域与几何着色器还要排在 poly 降低
 * 之前，poly 按 outputs_written 排顶点输出缓冲与 rast 段的输出。
 *
 * 顶点与域着色器补的是常量 0，硬件变体的视口变换仍读 0 号视口的 sysval，不读视口
 * 数组。几何着色器的 rast 段从几何输出缓冲读回这个 0，值不再是常量，视口变换改读
 * 视口数组（按号取到 0 号视口），这种绘制要分配视口数组。
 */
bool panvk_nir_init_viewport_index(struct nir_shader *nir);

/* 视口变换在顶点着色器里做，之后按视口的深度范围裁剪。minDepth 与 maxDepth 相等
 * 时裁剪会完全失效，所以开深度裁剪时给深度范围一个下限。取值是为了让
 * dEQP-VK.draw.renderpass.inverted_depth_ranges.nodepthclamp_deltazero 通过。
 */
#define PANVK_MIN_DEPTH_CLIP_RANGE 37.7E-06f

/* 一个视口的深度范围，含上面的下限处理。depth_clip_enable 为假时不套下限。 */
static inline void
panvk_viewport_depth_range(bool depth_clip_enable, float min_depth,
                           float max_depth, float *z_min, float *z_max)
{
   float z0 = min_depth;
   float z1 = max_depth;

   if (depth_clip_enable && fabsf(z1 - z0) < PANVK_MIN_DEPTH_CLIP_RANGE) {
      float z_sign = z0 <= z1 ? 1.0f : -1.0f;

      /* 中心按规范夹在 [0, 1] 内，留出半个下限，避免加了下限之后越界 */
      float z_center = 0.5f * (z1 + z0);
      float z_low = 0.5f * PANVK_MIN_DEPTH_CLIP_RANGE;
      float z_high = 1.0f - z_low;

      if (z_center < z_low)
         z_center = z_low;
      if (z_center > z_high)
         z_center = z_high;

      z0 = z_center - 0.5f * z_sign * PANVK_MIN_DEPTH_CLIP_RANGE;
      z1 = z_center + 0.5f * z_sign * PANVK_MIN_DEPTH_CLIP_RANGE;
   }

   *z_min = z0;
   *z_max = z1;
}

/* 把 load_viewport_scale/offset 换成"按视口号从数组取"，做法在编译器的
 * pan_nir_lower_viewport_index（视口号的写由后处理排在位置的写之前，视口号怎样算出
 * 都先于两条读）。这里只给出数组地址与活动视口个数两项 sysval 的位置。没写视口号或
 * 视口号恒为 0 的程序一条指令都不改，返回 false。
 */
bool panvk_nir_lower_viewport_index(
   struct nir_shader *nir, const struct panvk_viewport_array_layout *layout,
   bool per_view);

/* per_view：多视图渲染里按视图取视口号。nir_lower_multiview 之后每个视图各写一份位置，
 * 为真时每条位置的写按同一个视图写下的视口号取视口记录；为假时全部位置写按全程序的
 * 那一个视口号取，按视图写的视口号不认（各视图都按 0 号视口变换位置）。
 *
 * 取值是设备的 per_view_viewport_index（panvk_device.h）。只有明确要求按视图的设备
 * 打开：D3D12 的内部设备由 panvk_d3d12 建逻辑设备的入口打开（视图实例化让每个视图
 * 带自己的视口号）；Vulkan 驱动建的设备不打开，多视图顶点程序的编译不变。
 *
 * 编译结果随这一位不同。编译环境（panvk_shader_compile_env.h）不含这一位：带视图实例
 * 化的管线状态不查、不存按着色器二进制做键的缓存，现在没有影响；以后给别的设备打开
 * 时，要把这一位加进编译环境并递增 PANVK_SHADER_BINARY_FORMAT_VERSION。 */

/* 驱动一次绘制最多处理的视口个数，等于运行时视口动态状态数组的长度
 * （MESA_VK_MAX_VIEWPORTS）。 */
#define PANVK_MAX_VIEWPORTS MESA_VK_MAX_VIEWPORTS

/* 活动视口变了没有。dirty 是运行时动态状态的脏位图
 * （vk_dynamic_graphics_state::dirty）。
 *
 * 视口个数与视口数组是两个脏位，都要看。运行时设置视口时只比较新数组覆盖的那几项
 * （vk_graphics_state.c 的 SET_DYN_ARRAY 按 count 项 memcmp），个数变了而这几项的
 * 内容与数组里留着的旧值相同时，只有个数的脏位置上：先设两个视口、换成一个、再
 * 换回原有的两个，第二、三次设置都不置数组的脏位。只看数组脏位的代码这时沿用上
 * 一次绘制的视口个数：硬件裁剪框的并集、视口数组、逐视口裁剪框都不重算。 */
static inline bool
panvk_viewports_dirty(const BITSET_WORD *dirty)
{
   return BITSET_TEST(dirty, MESA_VK_DYNAMIC_VP_VIEWPORT_COUNT) ||
          BITSET_TEST(dirty, MESA_VK_DYNAMIC_VP_VIEWPORTS);
}

/* 各视口的裁剪框（视口矩形与该视口的裁剪框的交集）变了没有。硬件 SCISSOR_BOX、片元
 * 着色器读的逐视口数组、"全部为空就两面剔除"三处都按这一个条件重算：三处取自同
 * 一份 panvk_viewport_scissor_state，判脏不一致时会各自停在不同绘制的框上。 */
static inline bool
panvk_viewport_scissors_dirty(const BITSET_WORD *dirty)
{
   return panvk_viewports_dirty(dirty) ||
          BITSET_TEST(dirty, MESA_VK_DYNAMIC_VP_SCISSOR_COUNT) ||
          BITSET_TEST(dirty, MESA_VK_DYNAMIC_VP_SCISSORS);
}

/* 一个视口的裁剪框：视口矩形与这个视口的裁剪框求交，再夹到硬件 SCISSOR_BOX 的 16 位
 * 无符号范围。交集里有像素时返回真，box 是闭区间（min_x、min_y、max_x、max_y，最大值
 * 是框内最后一个像素，与硬件 SCISSOR_BOX 的写法相同）。
 *
 * 交集为空时返回假，box 写成 min 为 1、max 为 0 的反向框：片元着色器按"像素小于 min
 * 或大于 max 就丢弃"判，反向框丢弃全部片元。空交集不能收成一个像素宽的闭区间：
 * 两个矩形只共一条边（左半视口配右半裁剪框）、视口的宽或高为 0、裁剪框的宽或高为 0
 * 时，规范要求一个片元都不产生，收成一个像素会在公共边上画出一列或一行。反向框只
 * 写进片元着色器读的数组，不写硬件寄存器（见 panvk_viewport_scissor_state）。
 *
 * vp_* 是视口矩形的两个角，两者都是右开、下开（x + width 与 y + height 不减 1；视口
 * 的高可以为负，调用方先取 y 与 y + height 的最小值与最大值）。sc_* 是这个视口的
 * 裁剪框，同样是右开、下开。
 */
static inline bool
panvk_viewport_scissor_box(int32_t vp_min_x, int32_t vp_min_y, int32_t vp_max_x,
                           int32_t vp_max_y, int32_t sc_min_x,
                           int32_t sc_min_y, int32_t sc_max_x,
                           int32_t sc_max_y, int32_t box[4])
{
   /* 右开的上界最大是 65536，减 1 之后是寄存器能写的最大值 65535 */
   const int32_t limit = UINT16_MAX + 1;
   const int32_t min_x = CLAMP(MAX2(vp_min_x, sc_min_x), 0, limit);
   const int32_t min_y = CLAMP(MAX2(vp_min_y, sc_min_y), 0, limit);
   const int32_t max_x = CLAMP(MIN2(vp_max_x, sc_max_x), 0, limit);
   const int32_t max_y = CLAMP(MIN2(vp_max_y, sc_max_y), 0, limit);

   if (max_x <= min_x || max_y <= min_y) {
      box[0] = 1;
      box[1] = 1;
      box[2] = 0;
      box[3] = 0;
      return false;
   }

   box[0] = min_x;
   box[1] = min_y;
   box[2] = max_x - 1;
   box[3] = max_y - 1;
   return true;
}

/* 一次绘制的全部活动视口的裁剪框。驱动用到裁剪框的三处都从这一份取：硬件
 * SCISSOR_BOX、片元着色器读的逐视口数组、"这次绘制一个片元都不产生"的判定。
 *
 * boxes：每个活动视口一条，panvk_viewport_scissor_box 的结果，空的是反向框。
 * nonempty_mask：第 i 位为 1 表示第 i 个视口的框里有像素。
 * hw_box：写硬件 SCISSOR_BOX 的闭区间，是有像素的那些框的并集。空的框不参加并集：
 *   它不该放进任何像素，参加并集会把硬件框扩到它的角上。全部为空时收成 (0, 0) 一格：
 *   硬件寄存器不能写反向框（开发板实测：反向框送进 RUN_IDVS 时位置段里的流输出一条
 *   都不写），这一格里的覆盖由调用方按 panvk_viewport_scissor_culls_all 剔除。
 */
struct panvk_viewport_scissor_state {
   int32_t boxes[PANVK_MAX_VIEWPORTS][4];
   int32_t hw_box[4];
   uint32_t nonempty_mask;
};

/* viewports 与 scissors 取运行时动态状态里的两个数组，count 是活动视口个数（至少按
 * 1 个算，不超过 PANVK_MAX_VIEWPORTS）。视口矩形的四个角取整数部分，高为负时上下
 * 换过来。 */
static inline void
panvk_viewport_scissor_state_init(struct panvk_viewport_scissor_state *state,
                                  const VkViewport *viewports,
                                  const VkRect2D *scissors, unsigned count)
{
   state->nonempty_mask = 0;
   state->hw_box[0] = state->hw_box[1] = 0;
   state->hw_box[2] = state->hw_box[3] = 0;

   for (unsigned i = 0; i < count; i++) {
      const VkViewport *v = &viewports[i];
      const VkRect2D *sc = &scissors[i];
      const int32_t vp_min_x = (int32_t)v->x;
      const int32_t vp_max_x = (int32_t)(v->x + v->width);
      const int32_t vp_min_y = MIN2((int32_t)v->y, (int32_t)(v->y + v->height));
      const int32_t vp_max_y = MAX2((int32_t)v->y, (int32_t)(v->y + v->height));
      int32_t *box = state->boxes[i];

      if (!panvk_viewport_scissor_box(
             vp_min_x, vp_min_y, vp_max_x, vp_max_y, sc->offset.x, sc->offset.y,
             (int32_t)(sc->offset.x + sc->extent.width),
             (int32_t)(sc->offset.y + sc->extent.height), box))
         continue;

      if (state->nonempty_mask == 0) {
         memcpy(state->hw_box, box, sizeof(state->hw_box));
      } else {
         state->hw_box[0] = MIN2(state->hw_box[0], box[0]);
         state->hw_box[1] = MIN2(state->hw_box[1], box[1]);
         state->hw_box[2] = MAX2(state->hw_box[2], box[2]);
         state->hw_box[3] = MAX2(state->hw_box[3], box[3]);
      }

      state->nonempty_mask |= BITFIELD_BIT(i);
   }
}

/* 这次绘制的全部活动视口的框都是空的：规范要求一个片元都不产生。硬件框这时是 (0, 0)
 * 一格，调用方把正反两面都剔除，这一格里也不留覆盖（硬件的面剔除不区分图元类型，
 * 点与线同样被剔除）。位置段仍然执行，流输出与顶点阶段的内存写不受影响。 */
static inline bool
panvk_viewport_scissor_culls_all(const struct panvk_viewport_scissor_state *state)
{
   return state->nonempty_mask == 0;
}

/* 片元着色器要不要按视口号判逐视口的框（fs_viewport_scissor.count 写不写成非 0）。
 *
 * uses_viewport_array：这次绘制用视口数组（panvk_viewport_array_needed），图元可能
 * 落在 0 号以外的视口，硬件的并集裁不掉别的视口的框。
 * 有空的框时也要判：空的框不在硬件并集里，全部为空时硬件框还留着一格。count 是活动
 * 视口个数，与 panvk_viewport_scissor_state_init 的 count 相同。 */
static inline bool
panvk_fs_viewport_scissor_needed(const struct panvk_viewport_scissor_state *state,
                                 unsigned count, bool uses_viewport_array)
{
   return uses_viewport_array || state->nonempty_mask != BITFIELD_MASK(count);
}

/* 片元着色器按视口号丢弃用的数组：每个活动视口一条记录，16 字节，四个 32 位整数，
 * 依次是 min_x、min_y、max_x、max_y，闭区间。内容是 panvk_viewport_scissor_state 的
 * boxes：有像素的框夹在 SCISSOR_BOX 的 16 位无符号范围内，空的框是 min 为 1、max 为
 * 0 的反向框。
 */
#define PANVK_FS_VIEWPORT_SCISSOR_ENTRY_SIZE 16

/* 数组地址与活动视口个数两个 sysval 在图形 sysval 缓冲里的位置，含义同上面的
 * panvk_viewport_array_layout。count 为 0 表示这次绘制不做逐视口的裁剪框判断。
 */
struct panvk_fs_viewport_scissor_layout {
   uint32_t sysval_base;
   uint32_t addr_offset;
   uint32_t count_offset;
   uint32_t entry_stride;
};

/* 片元着色器里加"按视口号从数组取该视口的裁剪框，框外丢弃"，做法在编译器的
 * pan_nir_lower_fs_viewport_scissor，这里给出视口号输入与两项 sysval 的读法。
 *
 * 只在应用打开 multiViewport 时由驱动调用，运行时由 sysval 里的活动视口个数控制：
 * 个数为 0 时整段跳过，命令流里没写这两个 sysval 的绘制也读不到值时不会丢弃。
 * 片元着色器可能与顶点着色器分开编，所以只看视口号这个 varying 的槽号，不问顶点
 * 着色器写了什么。槽里总有值：v10 上顶点、域、几何着色器没写视口号时由
 * panvk_nir_init_viewport_index 补写 0，于是按 0 号视口的框判。"槽里没值时链接把
 * 这一项留成 PIPE_FORMAT_NONE、描述符是汇点、读回 0"那一支只在 v6/v7 的
 * link_shaders 里（panvk_vX_shader.c），那一档不报多视口，走不到这段。
 */
bool panvk_nir_lower_fs_viewport_scissor(
   struct nir_shader *nir, const struct panvk_fs_viewport_scissor_layout *layout);

/* 一次绘制的逐视口深度范围与它们的并集。
 *
 * 硬件只有一组 LOW_DEPTH_CLAMP/HIGH_DEPTH_CLAMP（genxml/v10.xml），写的是所有活动视口
 * 深度范围的并集：并集不比任何一个视口自己的范围更紧，既不会把深度夹进本视口的范围，
 * 也不会把本视口范围外的图元裁掉。各视口自己的范围因此由片元着色器按视口号再判一次
 * （panvk_nir_lower_fs_viewport_depth_clamp）：开深度夹取时夹，开深度裁剪时丢弃。视口
 * 只有一个、或各视口范围相同时它的结果与并集相同，不需要那一道，per_viewport 为假。
 *
 * lo[i] 与 hi[i] 是第 i 个视口的深度范围，按规范取 z_min = min(n,f)、z_max = max(n,f)
 * （倒置的范围换过来），并套 panvk_viewport_depth_range 的同一个下限，与视口变换读到的
 * 深度范围一致。count 是活动视口个数（至少按 1 个算，不超过 PANVK_MAX_VIEWPORTS）。
 */
struct panvk_viewport_depth_state {
   float lo[PANVK_MAX_VIEWPORTS];
   float hi[PANVK_MAX_VIEWPORTS];
   float union_lo;
   float union_hi;
   bool per_viewport;
};

static inline void
panvk_viewport_depth_state_init(struct panvk_viewport_depth_state *state,
                                bool depth_clip_enable,
                                const VkViewport *viewports, unsigned count)
{
   state->per_viewport = false;
   state->union_lo = 0.0f;
   state->union_hi = 0.0f;

   for (unsigned i = 0; i < count; i++) {
      float z0, z1;

      panvk_viewport_depth_range(depth_clip_enable, viewports[i].minDepth,
                                 viewports[i].maxDepth, &z0, &z1);

      const float lo = MIN2(z0, z1);
      const float hi = MAX2(z0, z1);

      state->lo[i] = lo;
      state->hi[i] = hi;

      if (i == 0) {
         state->union_lo = lo;
         state->union_hi = hi;
      } else {
         if (lo != state->lo[0] || hi != state->hi[0])
            state->per_viewport = true;

         state->union_lo = MIN2(state->union_lo, lo);
         state->union_hi = MAX2(state->union_hi, hi);
      }
   }
}

/* 片元着色器按视口号判深度的那一道要做什么（fs_viewport_depth_clamp.count 与
 * .clip_mode 怎么写）。
 *
 * NONE：不需要这一道。硬件那组寄存器就是答案——视口只有一个时并集就是它自己的范围，
 * 各视口范围相同时并集与每一条都相同。
 *
 * CLAMP：深度夹取开着（depthClampEnable 为真）。硬件按并集夹，片元着色器按视口号把
 * 深度值夹进本视口的 [lo, hi]。
 *
 * DISCARD：深度裁剪开着（深度夹取关着）。规范（Vulkan "Primitive Clipping" 与
 * "Depth Clamping and Range Adjustment"）按本视口的 [minDepth, maxDepth] 裁，硬件按
 * 并集裁，落在本视口范围之外、却还在并集里的图元没被裁掉，片元着色器按视口号把这些
 * 片元丢弃。
 *
 * 两种情形共用同一份逐视口数组、同一个视口号 varying 与同一组 sysval，只在命令流里的
 * 模式字上分开；判定的输入只有活动视口个数、各视口范围是否相同与深度裁剪开关三项。
 */
enum panvk_fs_viewport_depth_mode {
   PANVK_FS_VIEWPORT_DEPTH_MODE_NONE = 0,
   PANVK_FS_VIEWPORT_DEPTH_MODE_CLAMP = 1,
   PANVK_FS_VIEWPORT_DEPTH_MODE_DISCARD = 2,
};

static inline enum panvk_fs_viewport_depth_mode
panvk_fs_viewport_depth_mode(const struct panvk_viewport_depth_state *state,
                             unsigned count, bool depth_clip_enable)
{
   if (count <= 1 || !state->per_viewport)
      return PANVK_FS_VIEWPORT_DEPTH_MODE_NONE;

   return depth_clip_enable ? PANVK_FS_VIEWPORT_DEPTH_MODE_DISCARD
                            : PANVK_FS_VIEWPORT_DEPTH_MODE_CLAMP;
}

/* 片元着色器按视口号夹深度用的数组：每个活动视口一条记录，8 字节，两个 32 位浮点，
 * 依次是 lo 与 hi（闭区间），内容就是 panvk_viewport_depth_state 的 lo、hi。
 */
#define PANVK_FS_VIEWPORT_DEPTH_ENTRY_SIZE 8

/* 数组地址、活动视口个数与模式字三个 sysval 在图形 sysval 缓冲里的位置，含义同上
 * 面的 panvk_viewport_array_layout。count 为 0 表示这次绘制不按视口号判深度；模式字
 * 为 0 按视口号夹（深度夹取），非 0 按视口号丢弃范围外的片元（深度裁剪）。
 */
struct panvk_fs_viewport_depth_clamp_layout {
   uint32_t sysval_base;
   uint32_t addr_offset;
   uint32_t count_offset;
   uint32_t mode_offset;
   uint32_t entry_stride;
};

/* 片元着色器里加"按视口号从数组取所属视口的深度范围，把深度值夹进去，或把范围外的
 * 片元丢弃"，做法在编译器的 pan_nir_lower_fs_viewport_depth_clamp，这里给出视口号输入
 * 与三项 sysval 的读法。夹取与丢弃只在模式字上分开，共用同一份数组与同一个视口号。
 *
 * 只在应用打开 multiViewport 时由驱动调用，运行时由 sysval 里的活动视口个数控制：个数
 * 为 0 时整段跳过，深度值原样写回，命令流里没写这几个 sysval 的绘制也不改结果。程序
 * 没写深度时补一条"深度 = 插值深度"，它让 writes_depth 置上：按本项目的流程，打开
 * multiViewport 的片元着色器已因逐视口裁剪带上丢弃（uses_discard），提前深度测试与
 * FPK 本来就用不了，多这一条输出的代价见 design.md 的"性能代价"一节。
 */
bool panvk_nir_lower_fs_viewport_depth_clamp(
   struct nir_shader *nir, const struct panvk_fs_viewport_depth_clamp_layout *layout);

#endif /* PANVK_VIEWPORT_ARRAY_H */
