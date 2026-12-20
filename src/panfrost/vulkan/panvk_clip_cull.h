/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 裁剪与剔除距离。Mali 没有裁剪平面，顶点阶段仍然写 CLIP_DIST0/1，"小于 0 就丢弃"
 * 的判断由片元着色器做：按 sysval 给的个数逐个读插值后的裁剪距离。个数编译时不知
 * 道（片元着色器与顶点阶段分开编），运行时由 sysval 控制；这一步因此不用编译器的
 * nir_lower_clip_fs，它要求个数编译时已知、I/O 还没降低（nir_lower_clip.c:619）。
 *
 * 剔除距离走另一套，照 src/asahi/compiler/agx_nir_lower_cull_distance.c（MIT）：
 * 顶点、几何与域阶段仍然把剔除距离的原值写进 CULL_DIST0/1 槽（槽号 19/20），另外把
 * "距离 ≥ 0 ? 1 : 0"的插值量写进两个单独的槽（PANVK_CULL_INSIDE_SLOT0/1）；片元
 * 阶段按"插值量在像素内三个点上都为 0"丢弃（asahi 的片元一侧用屏幕空间导数，这里
 * 不用，原因见 panvk_nir_lower_fs_clip_distances）。规范说"所有顶点的剔除距离都
 * 为负才整块丢弃"，插值量全为 0 正好等价于这件事。原值留在 CULL_DIST0/1，片元着色器
 * 读 gl_CullDistance、几何着色器读 gl_in[].gl_CullDistance 拿到的都是应用写的值。
 */
// 文档：VK-RAST-CLIP

#ifndef PANVK_CLIP_CULL_H
#define PANVK_CLIP_CULL_H

#include <stdbool.h>
#include <stdint.h>

#include "compiler/shader_enums.h"

struct nir_shader;

/* 片元着色器读裁剪、剔除距离个数用的 sysval 在图形 sysval 缓冲里的位置。sysval_base
 * 是驱动拼 sysval 用的基准（SYSVALS_PUSH_CONST_BASE），离线单测给同一个值即可。
 */
struct panvk_fs_clip_cull_layout {
   uint32_t sysval_base;
   uint32_t clip_count_offset;
   uint32_t cull_count_offset;
};

/* 剔除插值量的两个 vec4 槽。用 VARYING_SLOT_CULL_PRIMITIVE（= BOUNDING_BOX0，槽号
 * 28）与下一槽（BOUNDING_BOX1，29），与 asahi 放这组插值量的槽相同
 * （agx_nir_lower_cull_distance.c 的 lower_write）。这两个槽在 Vulkan 里只出现在
 * 细分控制着色器的输出与网格着色器里，本驱动两样都不报，不会与应用的 varying
 * 撞车。第 i 个剔除距离的插值量在第 i / 4 个槽的第 i % 4 个分量。 */
#define PANVK_CULL_INSIDE_SLOT0 VARYING_SLOT_CULL_PRIMITIVE
#define PANVK_CULL_INSIDE_SLOT1 \
   ((gl_varying_slot)(VARYING_SLOT_CULL_PRIMITIVE + 1))
#define PANVK_CULL_INSIDE_BITS \
   (BITFIELD64_BIT(PANVK_CULL_INSIDE_SLOT0) | \
    BITFIELD64_BIT(PANVK_CULL_INSIDE_SLOT1))

/* 剔除插值量另外两个求值点相对像素中心的偏移（像素）。7/16 在设备报的
 * interpolateAtOffset 范围 [-0.5, 0.5] 之内，也是 1/256 像素的整数倍（硬件按 8 位
 * 小数的定点数取偏移）；取范围内尽量大的值，两点上的值差得最开。 */
#define PANVK_CULL_PROBE_OFFSET 0.4375f

/* 裁剪距离（CLIP_DIST0/1，槽号 17/18）、剔除距离（CULL_DIST0/1，槽号 19/20）与剔除
 * 插值量（槽号 28/29）这六个 vec4 槽在 varying 缓冲里占的固定槽掩码。
 *
 * 编译器排 varying 缓冲时，特殊槽的字节偏移是 16 × popcount(掩码里排在它前面的特殊
 * 槽)（bi_varying_base_bytes，bifrost_compile.c:575-595）。掩码为 0 时 CLIP_DIST0、
 * CLIP_DIST1、CULL_DIST0/1 与 VARYING_SLOT_VAR0 都落到偏移 0，顶点阶段写的距离会与
 * 应用的第一个 varying 撞车（视口号占固定槽的理由相同，见 panvk_viewport_array.h）。
 * 所以按能力位把槽排进固定槽：打开 shaderClipDistance 排 CLIP_DIST0/1，打开
 * shaderCullDistance 排 CULL_DIST0/1 与两个插值量槽。顶点阶段与片元阶段都用这一个
 * 判断给出的掩码，不看各阶段写了/读了什么——片元着色器可能与顶点阶段分开编
 * （EXT_graphics_pipeline_library），按各阶段推导会让两边排出不同的布局。
 *
 * CULL_DIST0/1 必须跟着 shaderCullDistance 进掩码，不然它们与 VAR0 同偏移：掩码只有
 * CLIP_DIST0/1 两位时，槽 19 的偏移是 16 × popcount({17,18}) = 32 字节，与 VAR0 一样。
 * 插值量槽同理。特殊槽按槽号从小到大排：17、18、19、20 在视口号（23）与朝向槽（24）
 * 之前，28、29 在它们之后，所以加插值量槽不改变视口号与朝向槽的位置，只把一般
 * varying 往后推两个槽。不打开时掩码不加位，槽号不变，程序二进制与命令流都
 * 不变。
 */
static inline uint32_t
panvk_clip_cull_fixed_varying_mask(bool clip_enabled, bool cull_enabled)
{
   uint32_t mask = 0;

   if (clip_enabled)
      mask |= VARYING_BIT_CLIP_DIST0 | VARYING_BIT_CLIP_DIST1;
   if (cull_enabled) {
      mask |= VARYING_BIT_CULL_DIST0 | VARYING_BIT_CULL_DIST1 |
              (uint32_t)PANVK_CULL_INSIDE_BITS;
   }

   return mask;
}

/* 片元着色器判裁剪与剔除距离时，个数取自哪一个阶段：最后一个几何前端阶段，即
 * 几何、域、顶点着色器中绑定了的第一个（Vulkan 规范 Primitive Clipping：裁剪
 * 距离取光栅化之前最后一个阶段的输出）。有细分、没有几何着色器时硬件顶点阶段运行
 * 的是域着色器的硬件变体，写距离的是它，顶点着色器写不写、声明几个都不算数。
 * 三个参数是这次绘制各阶段是否绑定（元操作的绘制传入时已把几何与细分阶段当作
 * 没有绑定）。 */
static inline mesa_shader_stage
panvk_clip_cull_count_stage(bool gs_bound, bool tes_bound)
{
   if (gs_bound)
      return MESA_SHADER_GEOMETRY;
   return tes_bound ? MESA_SHADER_TESS_EVAL : MESA_SHADER_VERTEX;
}

/* vk_nir 在 PanVK 前调用 nir_merge_clip_cull_distance_vars，把剔除输入/输出挪到
 * CLIP_DIST0 + clip_size / 4，并设置 location_frac。这里按阶段与 variable mode 恢复
 * CULL_DIST0、location_frac=0，再复用 nir_lower_clip_cull_distance_to_vec4s 分别降低
 * clip 与 cull，最终得到两组独立的 vec4 槽：
 *   - VS/GS/TES 输出与 TCS 输出：CLIP_DIST0/1 与 CULL_DIST0/1；
 *   - GS/TCS/TES 输入：合法的二维 vec4 数组，两组位置同样独立；
 *   - FS 输入：应用对 clip/cull 的读取仍读原值，cull 与生产者的 CULL 槽一致。
 *
 * 要排在 nir_assign_io_var_locations 与各阶段 I/O lowering 之前；GS 还必须排在 poly
 * 拆段之前，避免把紧凑标量输入克隆进改成 VERTEX 的 rast 程序。外壳与域着色器同理
 * 要排在 poly 降低之前：poly 把阶段改成计算或顶点之后，紧凑的二维数组不再被
 * nir_is_arrayed_io 认作逐调用或逐顶点数组，NIR 校验失败（见 panvk_vX_shader.c 的
 * 两个细分阶段）。
 */
bool panvk_nir_lower_clip_cull_distance_to_vec4s(struct nir_shader *nir);

/* 顶点/几何/域输出：每条写 CULL_DIST0/1 的语句旁边，再把同一组分量的插值量
 * "距离 ≥ 0 ? 1 : 0" 写进 PANVK_CULL_INSIDE_SLOT0/1（照
 * agx_nir_lower_cull_distance.c 的 lower_write）。CULL_DIST0/1 里仍是原值：片元
 * 着色器与几何着色器可以读 gl_CullDistance，读到的必须是应用写的距离。输入不做
 * 这个转换，应用的 FS 读取也不加任何比较或类型转换。
 *
 * 外壳着色器不调：它的输出是逐调用数组，剔除距离只经外壳输出缓冲传给域着色器，
 * 插值量由域着色器写（细分管线里最后一个写 varying 的阶段）。
 *
 * 要排在 panvk_nir_lower_clip_cull_distance_to_vec4s 之后、各变体的
 * nir_assign_io_var_locations 之前。没有剔除输出的程序返回"没有改动"。
 */
bool panvk_nir_lower_vs_cull_distances(struct nir_shader *nir);

/* 片元着色器里加两组判断，运行时各由 sysval 的个数开关：
 *
 * 裁剪距离（clip_enabled 时）：按 sysval 的个数逐个判插值后的裁剪距离，小于 0 就丢
 * 弃。每个距离各自的判断还要过"距离序号小于个数"这一条——个数以外的槽里是缓冲里的
 * 旧值，不是顶点阶段写的，不能拿去判。新加的两个输入排在 VARYING_SLOT_CLIP_DIST0/1，
 * 按位置插值（与 nir_lower_clip_fs 的读法相同）。
 *
 * 剔除距离（cull_enabled 时）：读 PANVK_CULL_INSIDE_SLOT0/1（槽号 28/29）的插值量，
 * 在像素中心、中心右移 7/16 像素、中心下移 7/16 像素三个点上各求一次值，三处都为 0
 * 才丢弃。插值量在图元上处处为 0 等价于"所有顶点都在剔除平面外侧"；它在屏幕上是
 * 仿射函数（或两个仿射函数的比值），三个不共线的点上都为 0 即处处为 0。只看一个点
 * 不够：图元边上的片元，对面顶点的权重是 0。后两个点用 interpolateAtOffset 的读法
 * （nir_interp_deref_at_offset），硬件按图元的平面方程求值。插值量用线性（不透视）
 * 插值。每个距离同样要过"距离序号小于剔除个数"这一条。
 *
 * 不用屏幕空间导数（agx_nir_lower_cull_distance.c 片元一侧的判法"某处为 0 且导数
 * 为 0"）：有导数的片元着色器要硬件启动辅助线程，2x2 像素块里没被图元覆盖的像素
 * 也执行一遍。能力一打开每个应用片元着色器都加这段判断，都会带上辅助线程：多出
 * 执行开销，按片元坐标算地址读内存的着色器还会在图元之外的像素上读到没有映射的
 * 地址。加了这段判断的片元着色器，自己不用导数、不做隐式 LOD 采样时不要求辅助线程。
 * 诊断开关 RK_VK_CULL_DERIV=1 改回导数的判法，只用于在开发板上对照。
 *
 * Vulkan 的片元阶段可以读取裁剪与剔除距离这两个内建输入。裁剪距离的已有输入可以是
 * 独立 vec4、紧凑标量数组或 vec4 数组，驱动注入按数组元素或 vec4 分量读取，不对整个
 * 数组 nir_load_var。应用读 gl_CullDistance 走 CULL_DIST0/1 上应用自己的输入，驱动
 * 不改它的值与插值方式。要排在 nir_assign_io_var_locations 之前：新加的输入要分配
 * 驱动位置。
 */
bool panvk_nir_lower_fs_clip_distances(
   struct nir_shader *nir, const struct panvk_fs_clip_cull_layout *layout,
   bool clip_enabled, bool cull_enabled);

/* 这份片元着色器要不要加上面那两组判断。驱动内部建的着色器（vk_meta 的拷贝、清除与
 * 位块传送，帧缓冲预载；nir->info.internal 为真）不加：
 *
 * - 它们配的顶点着色器不写裁剪与剔除距离，两个个数 sysval 恒为 0，判断永远不执行。
 * - 内部着色器不能有辅助线程（2x2 像素块里没被图元覆盖的像素也执行一遍）。vk_meta
 *   把缓冲拷到图像的片元着色器按像素坐标减去区域原点算缓冲偏移再读内存：辅助线程
 *   的坐标在区域之外，算出的偏移是负数（按 32 位无符号回绕成约 4 GiB）或越过缓冲
 *   末尾，读到没有映射的地址即 GPU 页错误、设备丢失。剔除距离的判断缺省不带导数、
 *   不引入辅助线程，诊断开关 RK_VK_CULL_DERIV=1 打开时带；内部着色器在两种情形下
 *   都不加。
 *
 * 固定 varying 槽的掩码（panvk_clip_cull_fixed_varying_mask）不受影响：它只看能力位，
 * 各阶段排出的布局相同。
 */
bool panvk_fs_wants_clip_cull_checks(const struct nir_shader *nir,
                                     bool clip_enabled, bool cull_enabled);

#endif /* PANVK_CLIP_CULL_H */
