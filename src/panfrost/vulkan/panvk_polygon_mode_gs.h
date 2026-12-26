/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-RAST-FILL

#pragma once

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "compiler/shader_enums.h"
#include "compiler/shader_info.h"
#include "compiler/nir/nir_xfb_info.h"
#include "util/format/u_format.h"
#include "util/macros.h"

#include "poly/prim.h"

#include "panvk_io16.h"

struct nir_builder;
struct nir_shader;

/* rk3588gpu-win：多边形模式几何着色器。
 *
 * Mali 没有填充模式：v10 的图元描述符与 DCD 里没有 polygon mode 字段。应用把
 * polygonMode 设成 VK_POLYGON_MODE_LINE 或 VK_POLYGON_MODE_POINT 时，按直通几何
 * 着色器同一套机制（rk3588gpu-win/docs/vulkan/gs-tess-so/README.md 第 4 节）生成一个内部几何
 * 着色器，走计算路径：
 *   1. 输入三角形，按裁剪坐标算屏幕空间的有向面积，视口缩放的正负按第一个顶点的
 *      视口号取；
 *   2. 按 cullMode 与 frontFace 剔除（这两个是动态状态，走图形 sysval，不进键）；
 *   3. LINE 输出三条边 v0 v1、v1 v2、v2 v0（缺省是线带 v0 v1 v2 v0，可改画线段
 *      列表作对照，见 panvk_polygon_mode_gs_output_prim；顶点序按应用给出的，见
 *      panvk_polygon_mode_odd_strip_vertex 与 panvk_polygon_mode_swapped_flags），POINT 输出 3 个点，点大小写 1.0（PanVK 报
 *      polygonModePointSize = false，点大小不取顶点段写的值）；
 *      输出顶点的深度加上原三角形的深度偏移（硬件只对三角形图元加深度偏移，
 *      见 panvk_polygon_mode_depth_bias）；
 *   4. 三角形的朝向（按 frontFace 定的正面标志）作为平面插值输出，片元着色器在
 *      多边形模式开关打开时用它当 gl_FrontFacing（panvk_nir_lower_fs_polygon_facing，
 *      见 panvk_nir_lower_fs_polygon_facing）；
 *   5. 片元着色器声明为平直插值的输出在每个输出顶点上都取原三角形 provoking 顶点
 *      的值（panvk_polygon_mode_flat_corner）；
 *   6. 顶点（或域）着色器带流输出时，这个几何着色器同时管捕获（绑了它就不再绑
 *      直通几何着色器）：流输出按原三角形捕获，每图元 3 个顶点，光栅化换出的线或
 *      点。规范：流输出在光栅化之前，多边形模式只影响最后的光栅化
 *      （primsrast.adoc:3642-3644）。做法与应用几何着色器的带流输出变体相同（见下面
 *      "应用几何着色器的多边形模式变体"）：被剔除的三角形照样发出、位置 w 写 NaN；
 *      三个顶点按流输出的次序（即读到的输入顶点次序，与直通几何着色器捕获的次序
 *      相同）发出；位置与点模式的点大小被捕获时另写原值槽；poly 按三角形记账与写
 *      （panvk_gs_lower_debug 的 polygon_mode_gs）。
 *
 * 键照直通几何着色器：输入图元（分解后）、顶点阶段的输出位、模式、裁剪与剔除
 * 距离个数、流输出信息。剔除是运行时的，输出顶点数编译时定不下来，poly 拆出的形状是动态
 * 索引（POLY_GS_SHAPE_DYNAMIC_INDEXED），绘制要走 count 与主 GS 两段，直通几何
 * 着色器的静态形状折空路径用不上。设备级缓存（照 panvk_passthrough_gs 的表与
 * 锁）与绑定时机：缓存在 panvk_vX_internal_gs.c 的
 * get_polygon_mode_gs，选路在 csf/panvk_vX_cmd_gs.c 的 cmd_gs_bind_polygon_mode。
 *
 * 本文件不依赖 PAN_ARCH，也不碰 Vulkan 对象：sysval 的字节偏移由调用方经 layout
 * 传入，离线单测直接调生成函数。
 */

/* 朝向输出的 varying 槽：VARYING_SLOT_FACE（槽号 24）。
 *
 * 选这个槽的理由：Vulkan 应用声明不了它——gl_FrontFacing 在片元阶段是系统值，
 * bifrost 用硬件的 PRIMITIVE_FLAGS 读（bifrost_compile.c 的 load_front_face 一支），
 * 不占 varying 缓冲；GL 也只在片元阶段有它，而且是系统值。PanVK 现有的固定槽
 * （视口号 23、CLIP_DIST0/1 17/18、CULL_DIST0/1 19/20）都不是它，应用的一般
 * varying 从 VARYING_SLOT_VAR0（32）起。片元着色器按平面插值读它，取本图元写的
 * 值（内部几何着色器给同一图元的每个输出顶点写同一个值）。
 *
 * 它必须进 varying 缓冲的固定槽掩码：编译器给特殊槽排的字节偏移是
 * 16 × 掩码里排在它前面的位数（bi_varying_base_bytes），不进掩码时槽 24 的偏移
 * 与 VARYING_SLOT_VAR0 相同。掩码在应用打开 fillModeNonSolid 时加上这一位
 * （panvk_polygon_mode_fixed_varying_mask），顶点、几何、片元三个阶段共用一份；
 * 能力没打开时掩码不变，各阶段二进制不变。
 */
#define PANVK_POLYGON_MODE_GS_FACING_SLOT VARYING_SLOT_FACE

/* 朝向输出的两个取值。片元着色器按自己的声明读成 float 或 uint 都行：缓冲里是
 * 32 位的 1.0f / 0.0f，按位不变。 */
#define PANVK_POLYGON_MODE_GS_FRONT 1.0f
#define PANVK_POLYGON_MODE_GS_BACK  0.0f

struct panvk_polygon_mode_gs_key {
   /* 顶点阶段写了的输出位（含位置）。多边形模式几何着色器把这些原样搬到输出
    * 顶点上；裁剪与剔除距离按四个 vec4 槽（17～20）搬。 */
   uint64_t outputs;

   /* 其中写 16 位向量的槽（storageInputOutput16）：生成器对这些槽按 16 位读、按
    * 16 位写，其余槽按 32 位。绘制时按顶点（或域）着色器硬件变体的 varying 输出表
    * 算出（panvk_io16.h）。 */
   struct panvk_io16_slots io16;

   /* 裁剪与剔除距离的个数，合计不超过 8（PanVK 报的上限）。 */
   uint8_t clip_distance_array_size;
   uint8_t cull_distance_array_size;

   /* true = VK_POLYGON_MODE_POINT，false = VK_POLYGON_MODE_LINE。 */
   bool point_mode;

   /* 只对线模式有意义，点模式恒为 false。false（缺省）时每个三角形输出一条线带
    * v0 v1 v2 v0 加图元重启，true 时输出三条独立的线段（线段列表，PANVK_DEBUG 含
    * polygon_mode_line_list 时的对照做法）。见 panvk_polygon_mode_gs_output_prim。 */
   bool line_list;

   /* 分解后的输入图元。填充模式只对三角形有意义，是 MESA_PRIM_TRIANGLES
    * （strip 与 fan 由 poly 的输入拓扑分流拆成逐图元的三个顶点）或
    * MESA_PRIM_TRIANGLES_ADJACENCY（两种带邻接的三角形拓扑，每图元 6 个输入
    * 顶点，只用第 0、2、4 个，见 panvk_polygon_mode_corner_input）。 */
   enum mesa_prim prim;

   /* 以下是流输出信息，取自顶点（或域）着色器，没有流输出时全 0。键随
    * xfb_info.output_count 变长，大小见 panvk_polygon_mode_gs_key_size。没有流输出
    * 时哈希与比较只算到 prim 为止，键的字节与没有这两项时相同。 */

   /* 流输出各缓冲的步长，单位是 dword。 */
   uint16_t xfb_stride[MAX_XFB_BUFFERS];

   /* 流输出信息，按 output_count 变长。 */
   nir_xfb_info xfb_info;
};

/* 键参与哈希与比较的字节数。output_count 是 xfb_info.output_count：为 0 时只算到
 * prim 为止（xfb_stride 之前），否则算到 outputs 数组的末尾。 */
static inline size_t
panvk_polygon_mode_gs_key_size(uint16_t output_count)
{
   if (output_count == 0)
      return offsetof(struct panvk_polygon_mode_gs_key, xfb_stride);

   return offsetof(struct panvk_polygon_mode_gs_key, xfb_info) +
          nir_xfb_info_size(output_count);
}

/* 存放一个键要分配的字节数：不小于整个结构体，比较时要读 xfb_info.output_count。 */
static inline size_t
panvk_polygon_mode_gs_key_alloc_size(uint16_t output_count)
{
   return MAX2(sizeof(struct panvk_polygon_mode_gs_key),
               panvk_polygon_mode_gs_key_size(output_count));
}

/* 三角形的第 k 个顶点（k 为 0～2）是几何着色器的第几个输入顶点。
 *
 * 带邻接的三角形每图元 6 个输入顶点，规范："A triangle primitive is described by
 * the first, third, and fifth vertices of the total primitive, with the remaining
 * three vertices only accessible in a geometry shader."
 * [参考: ext-src/vulkan-docs/chapters/drawing.adoc:673-675、:729-731]
 * 多边形模式只画三角形本身的三条边，取第 0、2、4 个输入顶点（poly 交给几何着色器的
 * 次序已按规范的顶点表排好，见 src/poly/prim.h 的 poly_vertex_id_for_tri_strip_adj）。
 * provoking 顶点在这一次序里是第 0 个（取第一个时）或第 4 个（取最后一个时）
 * [参考: 同文件:687、:694、:746]。其余图元 k 不变。 */
static inline unsigned
panvk_polygon_mode_corner_input(enum mesa_prim prim, unsigned k)
{
   return prim == MESA_PRIM_TRIANGLES_ADJACENCY ? 2 * k : k;
}

/* 平直输出取三角形的第几个顶点（0～2）。规范："The output values assigned are
 * those of the provoking vertex of the primitive."
 * [参考: ext-src/vulkan-docs/chapters/vertexpostproc.adoc:735-738]
 * 平直着色按原三角形定，多边形模式只影响最后的光栅化（primsrast.adoc:3642-3644），
 * 所以换出的每条边、每个点的平直输出都取原三角形 provoking 顶点的值，而不是各条
 * 边自己的 provoking 顶点。三角形的 provoking 顶点在几何着色器的输入次序里是第一个
 * 或最后一个（poly 的输入映射保持它的位置，见 src/poly/prim.h 的
 * poly_map_vertex_in_tri_strip 与 poly_vertex_id_for_tri_fan）。
 *
 * 哪些槽是平直的由片元着色器的输入修饰决定，换法编译时不知道：绘制时片元着色器
 * 的平直输入槽掩码（panvk_fs_flat_input_slots）经 poly_geometry_params::flat_outputs
 * 交给几何着色器（nir_load_flat_mask），每个槽运行时选源顶点。flat 为假的槽取输出
 * 顶点自己的那个顶点 corner。
 *
 * 被流输出捕获的槽：流输出捕获每个顶点自己的输出值，光栅化要的是 provoking 顶点
 * 的值，一个槽装不下两种值。换法把流输出信息的这一项改指一个原值槽
 * （PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_FIRST 起），原值槽写各顶点自己的值，原槽
 * 仍按平直取值。原值槽分完时，余下被捕获的槽从平直掩码里去掉（流输出仍对，光栅化
 * 按换出的各条边自己的 provoking 顶点取值），并写一行原因。 */
static inline unsigned
panvk_polygon_mode_flat_corner(bool flat, bool provoking_last, unsigned corner)
{
   if (!flat)
      return corner;

   return provoking_last ? 2 : 0;
}

/* 片元着色器声明为平直插值（Flat）的输入槽，按 VARYING_SLOT 编号的位掩码。要在
 * 输入变量还在时调用（panvk_vX_shader_variants.c 的片元一支，nir_lower_io 之前）。数组
 * 输入按它占的全部槽算。绘制时经 poly_geometry_params::flat_outputs 交给几何链，
 * 多边形模式的换法按它选每个槽的源顶点（panvk_polygon_mode_flat_corner）。 */
uint64_t panvk_fs_flat_input_slots(const struct nir_shader *fs);

/* 多边形模式几何着色器的输出图元。
 *
 * - POINT：点（MESA_PRIM_POINTS），每个三角形 3 个点。
 * - LINE，缺省：线带（MESA_PRIM_LINE_STRIP）v0 v1 v2 v0，每个图元之后写一个重启值。
 * - LINE，line_list 为 true：线段列表（MESA_PRIM_LINES），每个三角形 6 个输出顶点
 *   v0 v1 | v1 v2 | v2 v0，三条边各是一条独立的线段。
 *
 * 线段列表只作对照：开发板实测，三角形带的线框在线段列表下与线带下画出的图像
 * 相同（同一次绘制里画过别的三角形时，后面一条边仍偏一列），缺省因此保持线带。
 * 两种做法的边、方向与每条边的 provoking 顶点都相同：线带第 i 段与线段列表第 i
 * 条线段都是 (第 i 个顶点, 第 i + 1 个顶点)，provoking 顶点取第一个时是起点，
 * 取最后一个时是终点。 */
static inline enum mesa_prim
panvk_polygon_mode_gs_output_prim(bool point_mode, bool line_list)
{
   if (point_mode)
      return MESA_PRIM_POINTS;

   return line_list ? MESA_PRIM_LINES : MESA_PRIM_LINE_STRIP;
}

/* 每个没被剔除的三角形的输出顶点数：点 3、线带 4、线段列表 6。 */
static inline unsigned
panvk_polygon_mode_gs_vertices_out(enum mesa_prim out)
{
   switch (out) {
   case MESA_PRIM_POINTS:
      return 3;
   case MESA_PRIM_LINE_STRIP:
      return 4;
   default:
      return 6;
   }
}

/* 第 i 个输出顶点取三角形的第几个顶点（0～2，按应用给出的顶点序）。
 * 线段列表 0 1 1 2 2 0，线带 0 1 2 0，点 0 1 2。 */
static inline unsigned
panvk_polygon_mode_gs_output_corner(enum mesa_prim out, unsigned i)
{
   switch (out) {
   case MESA_PRIM_LINES:
      return ((i + 1) / 2) % 3;
   case MESA_PRIM_LINE_STRIP:
      return i % 3;
   default:
      return i;
   }
}

/* 光栅化段每个输入图元占的顶点号个数：poly 的动态索引形状把主几何段写的索引排成
 * "图元号 × 步长 + 输出顶点号"，步长是输出顶点数取整到 2 的幂
 * （src/poly/nir/poly_nir_lower_gs.c 的 output_vertex_id_pot_stride）。点与线带 4，
 * 线段列表 8。 */
static inline unsigned
panvk_polygon_mode_gs_vertex_stride(enum mesa_prim out)
{
   const unsigned n = panvk_polygon_mode_gs_vertices_out(out);
   unsigned stride = 1;

   while (stride < n)
      stride *= 2;

   return stride;
}

/* 填一个不带流输出的键：先把整个结构体清零，字段之间的填隙不参与哈希与比较。
 * line_list 清成 false（线模式缺省画线带）；要画线段列表的调用方在填完之后
 * 改这一项。 */
void panvk_polygon_mode_gs_key_init(struct panvk_polygon_mode_gs_key *key,
                                    enum mesa_prim prim, uint64_t outputs,
                                    struct panvk_io16_slots io16,
                                    uint8_t clip_distance_array_size,
                                    uint8_t cull_distance_array_size,
                                    bool point_mode);

/* 在 panvk_polygon_mode_gs_key_init 之后填流输出信息。xfb_info 为 NULL 或没有输出
 * 时什么都不做；否则键的缓冲至少要有
 * panvk_polygon_mode_gs_key_alloc_size(xfb_info->output_count) 字节。各项逐项拷
 * （同 panvk_passthrough_gs_key_init），源结构的填隙不带进来。 */
void panvk_polygon_mode_gs_key_set_xfb(struct panvk_polygon_mode_gs_key *key,
                                       const nir_xfb_info *xfb_info,
                                       const uint16_t xfb_stride[MAX_XFB_BUFFERS]);

/* 设备级缓存用的哈希与比较，按 panvk_polygon_mode_gs_key_size 的字节数算。 */
uint32_t panvk_polygon_mode_gs_key_hash(const void *key);
bool panvk_polygon_mode_gs_key_equal(const void *a, const void *b);

/* fillModeNonSolid 打开时朝向槽进固定槽掩码；不打开时不加位，各阶段的槽号
 * 不变。调用点在 panvk_vX_shader.c 的编译入口，与视口号、裁剪与剔除距离的
 * 两个掩码并排；绘制时排描述符的那份掩码（csf/panvk_vX_cmd_draw.c 的
 * get_fixed_varying_mask）加同一位。 */
static inline uint32_t
panvk_polygon_mode_fixed_varying_mask(bool fill_mode_non_solid)
{
   return fill_mode_non_solid ? VARYING_BIT_FACE : 0;
}

/* 多边形模式 GS 已按原三角形的朝向剔除。它输出线或点后不能再让 DCD 按同一个
 * cullMode 剔除一次；其它绘制仍使用应用的硬件剔除状态。 */
static inline bool
panvk_polygon_mode_hw_cull_face(bool polygon_gs_bound, bool cull_face)
{
   return !polygon_gs_bound && cull_face;
}

/* 深度偏移同理：硬件只对三角形图元加深度偏移，多边形模式 GS 送去光栅化的是线与
 * 点，偏移由 GS 按原三角形算好加在输出顶点的深度上（见下面的
 * panvk_polygon_mode_depth_bias）。绑定后 DEPTH_STENCIL 描述符的 depth_bias_enable
 * 写 0，偏移只有 GS 这一处；其它绘制仍按应用状态开。 */
static inline bool
panvk_polygon_mode_hw_depth_bias(bool polygon_gs_bound, bool depth_bias_enable)
{
   return !polygon_gs_bound && depth_bias_enable;
}

/* 三角形带的奇数号三角形里，应用给出的第 k 个顶点（k 为 0～2，即带的第 i + k 个
 * 顶点）在几何着色器读到的三个输入顶点里的序号。
 *
 * poly 为了保持绕向，把奇数号三角形里 provoking 顶点以外的两个顶点对调
 * （src/poly/prim.h 的 poly_map_vertex_in_tri_strip；几何着色器读输入时的拓扑映射
 * 与图元重启的展开内核用的都是它）：provoking 顶点取第一个时读到
 * (i, i+2, i+1)，取最后一个时读到 (i+1, i, i+2)。对调两个顶点的映射与它的逆
 * 相同，所以换回去用的是同一个函数。线模式按应用的顶点序出线带时用它把顺序
 * 换回来（panvk_polygon_mode_gs.c 的 line_strip_input_order）。 */
static inline unsigned
panvk_polygon_mode_odd_strip_vertex(unsigned k, bool provoking_last)
{
   return poly_map_vertex_in_tri_strip(1, k, !provoking_last);
}

/* 这次绘制的展开内核要不要另存对调标志（src/poly/prim.h 的
 * poly_unrolled_swapped_flag_address），多边形模式几何着色器要不要读它。
 *
 * 图元重启打开的索引带在几何着色器之前由展开内核换成三角形列表，奇数号三角形
 * 在展开时已经对调，几何着色器读到的拓扑是列表，图元号是跨重启段连续计的，
 * 带的奇偶看不出来。线模式要把这些三角形的线带换回应用的顶点序，所以展开时为
 * 每个图元存一个字节的标志。只有下面四项同时成立才存、才读：绑的是多边形模式
 * 几何着色器；模式是线（点没有方向）；这次绘制要展开（索引绘制且图元重启
 * 打开，没有细分）；应用的拓扑是三角形带（列表与扇展开时不对调）。
 *
 * 写的一方（csf/panvk_vX_cmd_gs.c 发展开内核的地方）与读的一方（图形 sysval 的
 * polygon_mode_restart.swapped_flags）都按本函数取值：标志区不存在时几何着色器
 * 不能去读。 */
static inline bool
panvk_polygon_mode_swapped_flags(bool polygon_gs_bound, bool line_mode,
                                 bool restart_unrolled, enum mesa_prim topology)
{
   return polygon_gs_bound && line_mode && restart_unrolled &&
          topology == MESA_PRIM_TRIANGLE_STRIP;
}

/* 多边形模式 GS 读的深度偏移参数（图形 sysval 的 polygon_mode_depth_bias 组，四个
 * 32 位字，次序与本结构体相同）。偏移按规范的算式：
 *
 *    o = m × slope + r × depthBiasConstantFactor，再按 depthBiasClamp 夹
 *
 * m 是原三角形窗口深度对窗口 x、y 的斜率的较大者，r 是深度附件的最小可分辨差：
 * - 定点深度（16 或 24 位 UNORM）r = 2^-位数，是常数：constant 里放乘好的
 *   r × depthBiasConstantFactor，float_r 为 0；
 * - 浮点深度（D32F）r = 2^(e - 23)，e 是图元里最大窗口深度的指数，逐图元不同：
 *   constant 里放 depthBiasConstantFactor 原值，float_r 为 1，GS 按图元乘 r。
 * 没开深度偏移或没有深度附件时四个字全 0，GS 算出的偏移是 0，输出的深度按原样搬。
 * PanVK 只报 VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORMAT_EXT
 * 一种表示，r 只有按附件格式这一种取法。 */
struct panvk_polygon_mode_depth_bias {
   float constant;
   float slope;
   float clamp;
   uint32_t float_r;
};

static inline struct panvk_polygon_mode_depth_bias
panvk_polygon_mode_depth_bias_init(bool depth_bias_enable, float constant_factor,
                                   float slope_factor, float clamp,
                                   enum pipe_format zs_format)
{
   struct panvk_polygon_mode_depth_bias bias = {0};

   if (!depth_bias_enable || zs_format == PIPE_FORMAT_NONE)
      return bias;

   const struct util_format_description *desc =
      util_format_description(zs_format);

   if (!util_format_has_depth(desc))
      return bias;

   /* 深度通道总在 swizzle[0]（u_format 对 ZS 色彩空间的约定）。 */
   const struct util_format_channel_description *z =
      &desc->channel[desc->swizzle[0]];

   if (z->type == UTIL_FORMAT_TYPE_FLOAT) {
      bias.constant = constant_factor;
      bias.float_r = 1;
   } else {
      bias.constant = ldexpf(constant_factor, -(int)z->size);
   }

   bias.slope = slope_factor;
   bias.clamp = clamp;

   return bias;
}

/* 应用几何着色器的多边形模式变体。
 *
 * 规范："These modes affect only the final rasterization of polygons: in
 * particular, a polygon's vertices are shaded and the polygon is clipped and
 * possibly culled before these modes are applied."
 * [参考: ext-src/vulkan-docs/chapters/primsrast.adoc:3642-3644]
 * 有几何着色器时，多边形是几何着色器输出的三角形带拼成的三角形。多边形模式几何
 * 着色器的做法（在前一阶段之后再运行一个几何着色器）在这里接不上：几何段之后没有
 * 第二个几何段。所以把同一套换法并进应用几何着色器本身，另编一份变体：
 *
 *   - 应用每发一个顶点，先记下它的全部输出；同一条带里攒够三个顶点就得到一个
 *     三角形，按它的屏幕朝向剔除（与多边形模式几何着色器同一个算式、同一组
 *     sysval），没被剔除的三角形按 panvk_polygon_mode_gs_output_prim 换成线带
 *     v0 v1 v2 v0（或线段列表）或三个点，写朝向输出与深度偏移，点大小写 1.0；
 *   - 应用结束一条条带时清零计数；
 *   - 片元着色器声明为平直的输出取原三角形 provoking 顶点的值
 *     （panvk_polygon_mode_flat_corner；被流输出捕获的槽另写原值槽给流输出）；
 *   - 几何着色器带流输出时，流输出捕获换法之前的三角形：被剔除的三角形照样发出
 *     （位置的 w 写成 NaN，硬件不画它，与 poly 丢弃非光栅化流的顶点同一做法），
 *     三个顶点按流输出的次序发出（panvk_polygon_mode_xfb_strip_vertex），poly 按
 *     三角形记账与写；被流输出捕获的位置、点大小与其余单槽输出另写原值槽
 *     （PANVK_POLYGON_MODE_XFB_SHADOW_BITS）。
 *
 * 变体在编应用几何着色器时一起编（多边形模式是绘制时的动态状态，编译时不知道），
 * LINE 与 POINT 各一份，挂在应用几何着色器上；绘制时 cmd_gs_bind_polygon_mode 把
 * 绑定换成对应的变体，模式回到 FILL 时换回应用的那一个。
 *
 * 无参考：Asahi 的硬件有填充模式，直接写进光栅状态（src/asahi/vulkan/
 * hk_cmd_draw.c），没有这条路径；做法按上面的规范原文与 PanVK 现有的多边形模式
 * 几何着色器推出。 */
enum panvk_polygon_mode_app_gs_variant {
   PANVK_POLYGON_MODE_APP_GS_LINE,
   PANVK_POLYGON_MODE_APP_GS_POINT,
   PANVK_POLYGON_MODE_APP_GS_VARIANTS,
};

/* 换法并进带流输出的几何着色器、以及带流输出的内部多边形模式几何着色器另写的
 * 原值槽。流输出捕获的是换法之前、每个顶点自己的值，而换法改写了三类输出：
 *   - 位置的 z 加了深度偏移（panvk_polygon_mode_depth_bias），原值写 SHADOW_POS；
 *   - 点模式的点大小写成 1.0，原值写 SHADOW_PSIZ；
 *   - 片元着色器声明为平直的槽取原三角形 provoking 顶点的值
 *     （panvk_polygon_mode_flat_corner）。哪些槽平直要到绘制时才知道，所以被捕获的
 *     其余单槽输出一律按槽号从小到大各分一个原值槽（SHADOW_GENERIC_FIRST 起，共
 *     SHADOW_GENERIC_COUNT 个），原值槽写各顶点自己的值。裁剪与剔除距离（多槽数组，
 *     片元着色器不按平直读）与非点模式的点大小（片元着色器读不到）不分。
 * 流输出信息里捕获这些输出的项改指对应的原值槽，poly 的 rast 只把原值槽写进流输出、
 * 不交给光栅化（poly_gs_debug 的 xfb_only_outputs）。选 TEX0～TEX7 的理由：它们是 GL
 * 固定管线的纹理坐标槽，SPIR-V 的输出只落在 VARYING_SLOT_VAR0 起的一般槽与内置槽
 * 上，Vulkan 与 D3D12（经 DXIL 转 SPIR-V）的着色器写不到它们，PanVK 也不用它们。 */
#define PANVK_POLYGON_MODE_XFB_SHADOW_POS           VARYING_SLOT_TEX6
#define PANVK_POLYGON_MODE_XFB_SHADOW_PSIZ          VARYING_SLOT_TEX7
#define PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_FIRST VARYING_SLOT_TEX0
#define PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_COUNT 6u
#define PANVK_POLYGON_MODE_XFB_SHADOW_BITS                                     \
   BITFIELD64_RANGE(VARYING_SLOT_TEX0, 8)

/* 带流输出时换法发出的三角形的第 k 个输出顶点（k 为 0～2）取条带的哪个顶点
 * （0 前前一个、1 前一个、2 当前）。流输出按三角形带分解出的三角形写：第 i 个
 * 三角形取第一个顶点为 provoking 时是 (i, i+1+i%2, i+2-i%2)，取最后一个时是
 * (i+i%2, i+1-i%2, i+2)（drawing.adoc 的 Triangle Strips 一节），与 poly 写流输出
 * 时的映射相同（src/poly/prim.h 的 poly_map_vertex_in_tri_strip，它对 [0, 1, 2] 的
 * 映射是自身的逆）。换法按这个次序发出，poly 的 rast 按发出次序写流输出
 * （poly_gs_debug 的 xfb_polygon_mode_triangles）。odd 是三角形在条带里的序号的
 * 奇偶。 */
static inline unsigned
panvk_polygon_mode_xfb_strip_vertex(bool odd, bool provoking_last, unsigned k)
{
   return poly_map_vertex_in_tri_strip(odd ? 1 : 0, k, !provoking_last);
}

/* 应用几何着色器要不要编这两份变体。
 * - internal_gs：这是驱动内部生成的几何着色器（直通或多边形模式几何着色器）。
 *   绑它们的时候多边形模式已由内部多边形模式几何着色器处理（或这次按填充画），
 *   绑定槽里不会换成它们的变体，所以不编；
 * - fill_mode_non_solid：应用打开了 fillModeNonSolid（不打开时多边形模式恒为 FILL）；
 * - may_be_non_fill：调用方不能确定多边形模式是 FILL（Vulkan 恒为真；D3D12 的
 *   管线状态在编译时已知填充模式）；
 * - output_prim：几何着色器的输出图元，只有三角形带受多边形模式影响；
 * - stream_mask：写过的顶点流。只换 0 号流：写多条流的几何着色器不编（光栅化的流
 *   是动态状态，编译时不知道换哪一条）。
 * 带流输出的几何着色器同样编：流输出捕获换法之前的三角形，光栅化换出的线或点
 * （见上面的说明与 poly_gs_debug 的 xfb_polygon_mode_triangles）。 */
static inline bool
panvk_polygon_mode_app_gs_variants_needed(bool internal_gs,
                                          bool fill_mode_non_solid,
                                          bool may_be_non_fill,
                                          enum mesa_prim output_prim,
                                          unsigned stream_mask)
{
   return !internal_gs && fill_mode_non_solid && may_be_non_fill &&
          output_prim == MESA_PRIM_TRIANGLE_STRIP && stream_mask <= 1;
}

/* 并进应用几何着色器的换法要的参数。layout 与多边形模式几何着色器的是同一份
 * （panvk_vX_shader_variants.c 的 polygon_mode_gs_layout）。 */
struct panvk_polygon_mode_app_gs_options {
   bool point_mode;

   /* 线模式画线段列表（PANVK_DEBUG 含 polygon_mode_line_list），点模式恒为 false。
    * 几何着色器带流输出时也必须为 false：poly 按每条线带的前 3 个顶点认三角形。 */
   bool line_list;

   /* 几何着色器写的剔除距离个数（gl_CullDistance 的数组长度）。换法按三角形判剔除
    * 距离（见 panvk_polygon_mode_tri_cull_distance_culled），不为 0 时读剔除插值量槽。 */
   uint8_t cull_distance_array_size;

   const struct panvk_polygon_mode_gs_layout *layout;
};

/* 条带里第 tri 个三角形（从 0 计）按应用给出的顶点序是 (第 tri 个, 第 tri + 1 个,
 * 第 tri + 2 个) 顶点，记作 (前前一个, 前一个, 当前)。按绕向排的次序里第 k 个顶点
 * 是这三个里的哪一个：偶数号三角形不变；奇数号三角形的绕向与顶点序相反，取
 * (前一个, 前前一个, 当前)，与 poly 对调奇数号三角形的做法同一个绕向
 * （src/poly/prim.h 的 poly_map_vertex_in_tri_strip）。返回 0、1、2 分别是前前一个、
 * 前一个、当前。朝向与剔除按这个次序算；输出的线带仍按应用的顶点序。 */
static inline unsigned
panvk_polygon_mode_strip_winding_vertex(unsigned tri, unsigned k)
{
   if ((tri & 1) == 0 || k == 2)
      return k;

   return 1 - k;
}

/* 并进换法后，几何着色器每次调用最多发的顶点数：输出 vertices_out 个顶点的三角形
 * 带最多拼出 vertices_out - 2 个三角形，每个三角形换成
 * panvk_polygon_mode_gs_vertices_out 个顶点。不足 3 个顶点的几何着色器拼不出
 * 三角形，按 1 个三角形留位（poly 的索引槽数不能为 0）。 */
static inline unsigned
panvk_polygon_mode_app_gs_vertices_out(unsigned vertices_out,
                                       enum mesa_prim out)
{
   const unsigned tris = vertices_out > 2 ? vertices_out - 2 : 1;

   return tris * panvk_polygon_mode_gs_vertices_out(out);
}

/* 换法之后每条输出条带的顶点数，交给 poly 收紧每个输入图元的索引槽数
 * （poly_gs_debug::min_strip_vertices）：线带每个三角形恰好一条 4 个顶点的条带，
 * 每个三角形占 4 个索引加 1 个重启；线段列表与点按 poly 的缺省算（返回 0）。 */
static inline unsigned
panvk_polygon_mode_app_gs_strip_vertices(enum mesa_prim out)
{
   return out == MESA_PRIM_LINE_STRIP ? panvk_polygon_mode_gs_vertices_out(out)
                                      : 0;
}

/* 一个三角形按剔除距离要不要剔除。规范："If the cull distance for any enabled cull
 * half-space is negative for all of the vertices of the primitive under
 * consideration, the primitive is discarded."
 * [参考: ext-src/vulkan-docs/chapters/vertexpostproc.adoc:920-922]
 * 多边形模式在剔除之后生效（primsrast.adoc:3642-3644），所以按换法之前的三角形判；
 * 换成线或点之后各条边不再按自己的端点判，换法把输出的剔除插值量写成 1（不剔除）。
 * inside[v] 的第 i 位是第 v 个顶点的第 i 个剔除距离不小于 0（剔除插值量为 1，见
 * panvk_clip_cull.h），count 是剔除距离个数。着色器里的判断与这个函数同一算式。 */
static inline bool
panvk_polygon_mode_tri_cull_distance_culled(const uint8_t inside[3],
                                            unsigned count)
{
   const uint8_t mask = (uint8_t)((1u << count) - 1);

   return ((inside[0] | inside[1] | inside[2]) & mask) != mask;
}

/* 换法并不进应用几何着色器的原因（panvk_nir_lower_gs_polygon_mode 的返回值）。 */
enum panvk_polygon_mode_app_gs_lower {
   PANVK_PM_APP_GS_LOWER_OK,

   /* 几何着色器没写位置：没有可换的三角形。 */
   PANVK_PM_APP_GS_LOWER_NO_POSITION,

   /* 某条 store_output 的槽偏移不是常量：换法按槽记下每个顶点的输出。 */
   PANVK_PM_APP_GS_LOWER_INDIRECT_OFFSET,

   /* 某条 store_output 写的不是 32 位值：换法按 32 位的 vec4 记输出。 */
   PANVK_PM_APP_GS_LOWER_BIT_SIZE,

   /* 某个输出槽号（位置 + 偏移）不小于 64。 */
   PANVK_PM_APP_GS_LOWER_SLOT_RANGE,

   /* 某条 emit_vertex 或 end_primitive 用的不是 0 号流。 */
   PANVK_PM_APP_GS_LOWER_STREAM,

   /* 主机内存不足。 */
   PANVK_PM_APP_GS_LOWER_NO_MEMORY,
};

/* 并不进去时的字段与取值：slot 是那条 store_output 的槽号（位置 + 常量偏移；偏移
 * 不是常量时只是位置），value 是位宽（BIT_SIZE）、槽号（SLOT_RANGE）或流号
 * （STREAM），其余为 0。 */
struct panvk_polygon_mode_app_gs_refusal {
   enum panvk_polygon_mode_app_gs_lower reason;
   unsigned slot;
   unsigned value;
};

/* 每种原因一句英文。程序输出不用中文，避免经 ssh 传回后乱码。 */
static inline const char *
panvk_polygon_mode_app_gs_lower_str(enum panvk_polygon_mode_app_gs_lower reason)
{
   switch (reason) {
   case PANVK_PM_APP_GS_LOWER_OK:
      return "ok";
   case PANVK_PM_APP_GS_LOWER_NO_POSITION:
      return "it writes no position";
   case PANVK_PM_APP_GS_LOWER_INDIRECT_OFFSET:
      return "it writes an output with a non-constant slot offset";
   case PANVK_PM_APP_GS_LOWER_BIT_SIZE:
      return "it writes an output that is not 32 bits wide";
   case PANVK_PM_APP_GS_LOWER_SLOT_RANGE:
      return "it writes an output slot beyond 63";
   case PANVK_PM_APP_GS_LOWER_STREAM:
      return "it emits on a vertex stream other than 0";
   case PANVK_PM_APP_GS_LOWER_NO_MEMORY:
      return "out of host memory";
   default:
      return "unknown reason";
   }
}

/* 把多边形模式的换法并进应用几何着色器（说明见上）。gs 是 panvk_nir_lower_gs_io
 * 降过 I/O 的几何着色器（输出是 store_output，16 位输出已放宽成 32 位）。要求
 * panvk_polygon_mode_app_gs_variants_needed 成立。并不进去时返回原因、着色器不变，
 * refusal 不为 NULL 时另写字段与取值。 */
enum panvk_polygon_mode_app_gs_lower panvk_nir_lower_gs_polygon_mode(
   struct nir_shader *gs, const struct panvk_polygon_mode_app_gs_options *opts,
   struct panvk_polygon_mode_app_gs_refusal *refusal);

/* 绘制时应用几何着色器一侧的状态，选路按它分支。 */
enum panvk_polygon_mode_app_gs {
   /* 没绑应用几何着色器。 */
   PANVK_PM_APP_GS_NONE,

   /* 绑了，输出是点或线：多边形模式对它们不起作用。 */
   PANVK_PM_APP_GS_NOT_TRIANGLES,

   /* 绑了，输出三角形带，但没有多边形模式变体（多条流，或换法并不进去，见
    * panvk_nir_lower_gs_polygon_mode）。 */
   PANVK_PM_APP_GS_NO_VARIANT,

   /* 绑了，输出三角形带，有这两份变体。 */
   PANVK_PM_APP_GS_VARIANT,
};

/* 多边形模式选路的结论。选路本体在
 * csf/panvk_vX_cmd_gs.c 的 cmd_gs_bind_polygon_mode，要建设备与查绑定状态，
 * 离线单测核对的结论抽成这个纯函数。 */
enum panvk_polygon_mode_source {
   /* 不进多边形模式选路：模式不是 LINE/POINT，或图元不是三角形（细分输出为
    * 点或线时按原样画，等值线域与点模式细分不受填充模式影响；应用几何着色器
    * 输出点或线时同理）。 */
   PANVK_PM_SOURCE_NONE,

   /* 键取顶点着色器：输入图元是分解后的拓扑（三角形或带邻接的三角形）。顶点
    * 着色器带流输出时键里带流输出信息，多边形模式几何着色器按原三角形捕获。 */
   PANVK_PM_SOURCE_VS,

   /* 键取域着色器：细分接几何链，输入图元是细分器生成的三角形，逐顶点输入
    * 是域着色器软件变体写出的输出。域着色器带流输出时同顶点着色器一支。 */
   PANVK_PM_SOURCE_TES,

   /* 绑应用几何着色器的多边形模式变体（有无细分相同：变体接在几何链的末尾，
    * 输入是什么不影响换法）。 */
   PANVK_PM_SOURCE_APP_GS,

   /* 按填充画的两类原因，与 cmd_gs_bind_polygon_mode 的日志一一对应。 */
   PANVK_PM_SOURCE_SKIP_APP_GS,
   PANVK_PM_SOURCE_SKIP_MULTIVIEW,
};

/* 多边形模式选路的纯函数。输入：
 * - line_or_point：polygonMode 是 VK_POLYGON_MODE_LINE 或 VK_POLYGON_MODE_POINT
 *   （多边形模式只对三角形起作用，FILL 不进选路）；
 * - prim：这次绘制传入给几何链的输入图元——没有细分时是分解后的拓扑，有细分时
 *   是细分输出图元（点、线或三角形）。绑了应用几何着色器时不看它：光栅化的是
 *   几何着色器的输出；
 * - tes_bound：域着色器绑了没有；
 * - app_gs：应用几何着色器一侧的状态（enum panvk_polygon_mode_app_gs）；
 * - multiview：渲染通道是不是多视图。
 * 次序：应用的几何着色器先看输出图元，多视图次之，最后看有没有变体（带流输出的
 * 变体捕获换法之前的三角形，见 panvk_polygon_mode_app_gs_variants_needed）。流输出
 * 不影响选路：应用几何着色器的变体与内部多边形模式几何着色器都按原三角形捕获，
 * 光栅化换出的线或点。带邻接的三角形走内部多边形模式几何着色器，只画三角形本身
 * 的三条边（panvk_polygon_mode_corner_input）。间接与带计数的间接绘制
 * 不在这里区分：细分接几何链同样由间接路径运行（间接细分的输出绘制参数是几何链
 * 的输入绘制命令），应用几何着色器的变体也是普通的几何链，选路与直接绘制相同。 */
static inline enum panvk_polygon_mode_source
panvk_polygon_mode_route(bool line_or_point, enum mesa_prim prim, bool tes_bound,
                         enum panvk_polygon_mode_app_gs app_gs, bool multiview)
{
   if (!line_or_point)
      return PANVK_PM_SOURCE_NONE;

   if (app_gs != PANVK_PM_APP_GS_NONE) {
      if (app_gs == PANVK_PM_APP_GS_NOT_TRIANGLES)
         return PANVK_PM_SOURCE_NONE;
      if (multiview)
         return PANVK_PM_SOURCE_SKIP_MULTIVIEW;
      if (app_gs == PANVK_PM_APP_GS_NO_VARIANT)
         return PANVK_PM_SOURCE_SKIP_APP_GS;
      return PANVK_PM_SOURCE_APP_GS;
   }

   if (u_reduced_prim(prim) != MESA_PRIM_TRIANGLES)
      return PANVK_PM_SOURCE_NONE;

   if (multiview)
      return PANVK_PM_SOURCE_SKIP_MULTIVIEW;

   return tes_bound ? PANVK_PM_SOURCE_TES : PANVK_PM_SOURCE_VS;
}

/* 生成时读的图形 sysval 在推常量区里的位置。驱动按结构体的 offsetof 填
 * （sysval_base 取 SYSVALS_PUSH_CONST_BASE）；离线单测给同形的标签值即可
 * （同 panvk_clip_cull.h 的用法）。 */
struct panvk_polygon_mode_gs_layout {
   uint32_t sysval_base;

   /* cullMode（VkCullModeFlags）与正面方向（VK_FRONT_FACE_COUNTER_CLOCKWISE
    * 时 1，VK_FRONT_FACE_CLOCKWISE 时 0）。绘制准备在绑了多边形模式几何着色器
    * 的绘制上填；其它绘制不写，也没有
    * 程序读。 */
   uint32_t cull_mode_offset;
   uint32_t front_ccw_offset;

   /* 视口数组的地址与活动视口个数（panvk_viewport_array.h 的同两个字）。应用
    * 打开 multiViewport 时，朝向按第一个顶点的视口号从数组里取该视口的缩放。 */
   uint32_t viewport_addr_offset;
   uint32_t viewport_count_offset;

   /* 视口 0 的缩放与偏移（各是 x、y、z 三个 float）。没打开 multiViewport 时
    * 朝向取缩放 x、y 的正负，深度偏移取缩放的三个分量与偏移的 z。 */
   uint32_t viewport_scale_offset;
   uint32_t viewport_offset_offset;

   /* 视口数组一条记录的字节数（PANVK_VIEWPORT_ARRAY_ENTRY_SIZE）。 */
   uint32_t viewport_entry_stride;

   /* 深度偏移的四个字（struct panvk_polygon_mode_depth_bias 的次序）与裁剪空间
    * 深度的下界（depthClipNegativeOneToOne 时 -1.0，否则 0.0，一个 float）。
    * 与 cull_mode 一样只在绑了多边形模式几何着色器的绘制上填。 */
   uint32_t depth_bias_offset;
   uint32_t depth_ndc_min_offset;

   /* 展开内核为这次绘制存了对调标志时为 1，否则为 0（一个 32 位字，取值见
    * panvk_polygon_mode_swapped_flags）。只有线模式的生成器读。 */
   uint32_t swapped_flags_offset;
};

/* 在 b 上生成多边形模式几何着色器。着色器形如：
 *
 *   if (不剔除) {
 *      for (每个输出顶点) {
 *         把对应输入顶点的输出原样搬过来（POINT 模式点大小固定 1.0）;
 *         写朝向（正面 1.0 / 背面 0.0，按 frontFace 定）;
 *         emit_vertex;
 *      }
 *   }
 *
 * 输出顶点数运行时才知道，poly 拆成动态索引形状。要经 panvk_nir_lower_gs 拆四段
 * 后编译，与应用的几何着色器同一条路径。
 *
 * 键带流输出信息时没有外面的 if：每个三角形都发出，被剔除的位置 w 写 NaN，另写
 * 原值槽；输出数量是静态的。拆段时 panvk_gs_lower_debug 的 polygon_mode_gs 要为真，
 * poly 才按三角形记账与写流输出。
 */
void panvk_nir_polygon_mode_gs(struct nir_builder *b, const void *key,
                               const struct panvk_polygon_mode_gs_layout *layout);

/* 线带是否按应用给出的顶点序输出（带的奇数号三角形把 poly 对调的两个顶点换回）。
 * 线模式是，点模式的点没有方向、按读到的顶点序输出。生成器按它分支，选路的
 * 诊断行按它写，两处因此一致。 */
static inline bool
panvk_polygon_mode_line_app_order(bool point_mode)
{
   return !point_mode;
}

/* 选路的诊断行（环境变量 PANVK_DEBUG 含 polygon_mode 时才写）：一次绘制绑上多边形
 * 模式几何着色器时的状态。这些状态决定线框的生成方式：键里只有模式，输入拓扑、
 * provoking 顶点约定与图元重启都是运行时读的，同一份着色器服务各种取值，所以
 * 诊断行写在绑定处，不写在编译处。 */
struct panvk_polygon_mode_diag {
   /* 应用的输入拓扑；有细分时是细分器输出的图元。 */
   enum mesa_prim topology;

   bool point_mode;
   bool provoking_last;

   /* 输入来自域着色器（细分接几何链）还是顶点着色器。 */
   bool from_tes;

   /* 图元重启的动态状态。打开时索引绘制先由展开内核换成列表，线模式画三角形带
    * 按展开内核存的对调标志换回顶点序（panvk_polygon_mode_swapped_flags）。 */
   bool primitive_restart;
};

/* 诊断行按状态组合限次：每台设备每种组合只写一次。返回这种组合的序号，小于
 * PANVK_POLYGON_MODE_DIAG_SLOTS。 */
#define PANVK_POLYGON_MODE_DIAG_SLOTS 64

unsigned
panvk_polygon_mode_diag_slot(const struct panvk_polygon_mode_diag *diag);

/* 把诊断行写进 buf（不含换行），返回值同 snprintf。 */
int panvk_polygon_mode_diag_format(char *buf, size_t size,
                                   const struct panvk_polygon_mode_diag *diag);

/* 位置记录（环境变量 PANVK_DEBUG 含 polygon_mode_positions 时才有）。
 *
 * 用途：线框的像素取决于光栅化段交给硬件的位置。离线单测只能在电脑上求值；
 * 这份记录把 GPU 上实际算出的位置取回来，与顶点着色器的输出逐位比较。
 *
 * 做法：打开开关后，多边形模式几何着色器的光栅化段在写位置输出之前，把同一个
 * 值另写一份到记录缓冲（panvk_nir_lower_gs.h 的 panvk_nir_trace_rast_positions）。
 * 记录缓冲按光栅化段的顶点号分槽，每槽 PANVK_POLYGON_MODE_TRACE_SLOT_WORDS 个
 * 32 位字：位置的 x、y、z、w 位形，标记 PANVK_POLYGON_MODE_TRACE_MAGIC，顶点号，
 * 实例号，保留。槽的位置只由顶点号决定：硬件为同一个顶点号运行几次，写的都是
 * 同一槽、同一组值。没有运行过的顶点号，槽里没有标记。
 *
 * 地址与槽数放在几何参数缓冲的 xfb_trace、xfb_trace_records 两个字段里。这两个
 * 字段本来给流输出的写记录（RK_GS_XFB_TRACE）用：多边形模式几何着色器不带流输出
 * 时它的绘制上没有别的读者；带流输出（顶点或域着色器带流输出）且写记录开关打开
 * 时，这次绘制不记位置并写一行原因（csf/panvk_vX_cmd_gs.c 的
 * gs_params_set_polygon_mode_trace）。不记录的绘制槽数是 0，光栅化段不写。
 *
 * 编译入口按编译入参的种类（panvk_shader.h 的 PANVK_INTERNAL_GS_POLYGON_MODE，由
 * panvk_vX_internal_gs.c 的 get_polygon_mode_gs 传入）认出多边形模式几何着色器：开关打开
 * 时只给它加记录写，应用的几何着色器与直通几何着色器不加。着色器的名字只用于调试
 * 输出。 */
#define PANVK_POLYGON_MODE_GS_NAME            "panvk polygon mode GS"
#define PANVK_POLYGON_MODE_TRACE_MAGIC        0x504d5452u
#define PANVK_POLYGON_MODE_TRACE_SLOT_WORDS   8u
/* 槽数：每个输入图元占 panvk_polygon_mode_gs_vertex_stride 个顶点号，线带与点 4 个、
 * 线段列表 8 个，64 槽覆盖前 16 或前 8 个输入图元。 */
#define PANVK_POLYGON_MODE_TRACE_SLOTS        64u

/* 把一个输入图元的记录写成一行（不含换行），返回值同 snprintf。slots 指向这个
 * 图元第一个顶点号的槽，vertices 是输出顶点数（线段列表 6、线带 4、点 3）。每个顶点写 x、y、
 * z、w 四个位形；槽里没有标记的顶点写 "not shaded"（被剔除的图元不进索引缓冲，
 * 硬件不为它的顶点号运行光栅化段）。 */
int panvk_polygon_mode_positions_format(char *buf, size_t size, unsigned serial,
                                        enum mesa_prim topology,
                                        unsigned primitive,
                                        const uint32_t *slots,
                                        unsigned vertices);

/* 对照变体（环境变量 PANVK_DEBUG 含 polygon_mode_keep_last、polygon_mode_shift_last、
 * polygon_mode_keep、polygon_mode_last_first 或 polygon_mode_far_edge 时才有）。
 *
 * 用途：同一个三角形的线框，硬件收到的位置逐位相同时，看画出的像素随同一次绘制
 * 里的哪项内容变化：其他图元、某一个图元、图元的先后、绘制的包围范围或索引值。
 * 只改光栅化段那次绘制读的索引缓冲与顶点偏移（FAR_EDGE 另关剔除），着色器、几何
 * 参数与各段计算都不变。下文的"图元"都指实例 0 的输入图元，"原索引"指主几何段
 * 写的索引。
 *
 * - KEEP_LAST：除最后一个图元以外，每个图元的索引全部写成重启值 0xffffffff，最后
 *   一个图元保持原索引。这次绘制只剩一个图元的边。
 * - SHIFT_LAST：先照 KEEP_LAST 处理，再把最后一个图元的线带索引写成
 *   "图元号 × 4 + 第几个顶点 + 8"，其后的槽写重启值，顶点偏移写 -8。硬件的顶点号
 *   是索引值加顶点偏移，光栅化段仍按原有的顶点号算位置；硬件读到的索引值比原来
 *   大 8。例：两个三角形的列表，第 1 个三角形的索引 4～7 变成 0x0c～0x0f，与六个
 *   顶点的三角形带里第 3 个三角形的索引相同。按没有被剔除的线带写，最后一个图元
 *   被剔除时写出的线带位置没有意义；只用于线带（缺省做法）。
 * - KEEP_SET：保留集合（环境变量 PANVK_POLYGON_MODE_KEEP，见
 *   panvk_polygon_mode_keep_parse）里的图元保持原索引，其余图元的索引全部写成
 *   重启值。只保留最后一个图元时与 KEEP_LAST 相同。
 * - LAST_FIRST：最后一个图元的原索引移到索引缓冲最前，其余图元的原索引按原次序
 *   依次后移一个图元。例：四个图元 0 1 2 3 的绘制按 3 0 1 2 的次序画；被剔除的
 *   图元仍全是重启值。索引的值不变，只改先后。
 * - FAR_EDGE：线模式的绘制不剔除（图形 sysval 的 cullMode 写 VK_CULL_MODE_NONE），
 *   索引按 LAST_FIRST 的次序改写。两个三角形的列表里，原本被剔除的第 0 个三角形
 *   画在第 1 个之后，这次绘制的包围范围与六个顶点的三角形带相同，而第 1 个三角形
 *   之前没有画过别的图元。
 * - INDICES：实例 0 的全部索引槽按环境变量 PANVK_POLYGON_MODE_INDICES 给出的值
 *   依次改写（见 panvk_polygon_mode_indices_parse），给出的值少于槽数时其余的槽
 *   写重启值。可以写出任意的先后与组合，例如同一个图元画两遍、只画一条两个端点
 *   相同的退化线。值只能是重启值或这次绘制里光栅化段有的顶点号。
 *
 * 除 SHIFT_LAST 以外都对线带与线段列表适用。开关同时打开时按 INDICES、
 * SHIFT_LAST、KEEP_LAST、KEEP_SET、FAR_EDGE、LAST_FIRST 的次序取第一个
 * （panvk_polygon_mode_variant_pick）。 */
enum panvk_polygon_mode_variant {
   PANVK_POLYGON_MODE_VARIANT_NONE = 0,
   PANVK_POLYGON_MODE_VARIANT_KEEP_LAST,
   PANVK_POLYGON_MODE_VARIANT_SHIFT_LAST,
   PANVK_POLYGON_MODE_VARIANT_KEEP_SET,
   PANVK_POLYGON_MODE_VARIANT_LAST_FIRST,
   PANVK_POLYGON_MODE_VARIANT_FAR_EDGE,
   PANVK_POLYGON_MODE_VARIANT_INDICES,
};

/* SHIFT_LAST 加到索引值上的数：两个图元的索引槽（每个图元 4 个顶点号）。 */
#define PANVK_POLYGON_MODE_VARIANT_SHIFT 8u

/* 对照变体最多改写的索引字数：位置记录覆盖的 16 个输入图元，每个图元 6 个索引槽
 * （线带）；线段列表每个图元 9 个槽，最多 10 个图元。 */
#define PANVK_POLYGON_MODE_VARIANT_MAX_WORDS 96u

/* KEEP_SET 的保留集合放在环境变量里，值是逗号分开的图元号，例如 "0,3"。 */
#define PANVK_POLYGON_MODE_KEEP_ENV "PANVK_POLYGON_MODE_KEEP"

/* INDICES 的索引值放在环境变量里，值是逗号分开的十六进制数，例如
 * "0000000c,0000000d,0000000e,0000000f"。 */
#define PANVK_POLYGON_MODE_INDICES_ENV "PANVK_POLYGON_MODE_INDICES"

/* 按打开的开关取变体，次序见上。 */
enum panvk_polygon_mode_variant
panvk_polygon_mode_variant_pick(bool indices, bool shift_last, bool keep_last,
                                bool keep_set, bool far_edge, bool last_first);

const char *
panvk_polygon_mode_variant_name(enum panvk_polygon_mode_variant variant);

/* 解析保留集合：逗号或空格分开的十进制图元号，每个 0～31，至少一个。成功时把
 * 集合写成位掩码 *mask（第 i 位是图元 i）并返回 NULL；失败时 *mask 写 0，返回
 * 原因（英文，写进日志）。text 为 NULL 表示环境变量没有设。 */
const char *panvk_polygon_mode_keep_parse(const char *text, uint32_t *mask);

/* 这次绘制能不能用对照变体：能用返回 NULL，不能用返回原因（英文，写进日志）。
 * output_prim 是几何着色器的输出图元（panvk_polygon_mode_gs_output_prim）；
 * keep_mask 是 KEEP_SET 的保留集合（其余变体不读）；primitives 是每个实例的输入
 * 图元数，max_indices 是每个图元的索引槽数，dynamic_indexed 为真表示光栅化段读
 * 主几何段写的 32 位索引。 */
const char *panvk_polygon_mode_variant_reject(
   enum panvk_polygon_mode_variant variant, enum mesa_prim output_prim,
   uint32_t keep_mask, uint32_t instance_count, uint32_t primitives,
   uint32_t max_indices, bool dynamic_indexed);

/* 索引缓冲第 word 个字在变体下要不要写成定值：要写返回 true，新值写进 *value；
 * 保持原值或由 panvk_polygon_mode_variant_copy_source 重排时返回 false。
 * keep_mask、primitives 与 max_indices 同上，只对实例 0 的
 * primitives × max_indices 个字有意义。 */
bool panvk_polygon_mode_variant_index(enum panvk_polygon_mode_variant variant,
                                      uint32_t keep_mask, uint32_t primitives,
                                      uint32_t max_indices, uint32_t word,
                                      uint32_t *value);

/* 变体是否重排原索引（LAST_FIRST 与 FAR_EDGE）。重排时命令流先把原索引整段拷到
 * 一块暂存内存，再按 panvk_polygon_mode_variant_copy_source 取回。 */
bool panvk_polygon_mode_variant_copies(enum panvk_polygon_mode_variant variant);

/* 重排变体下，改写后索引缓冲第 word 个字取原索引的第几个字：要取返回 true，
 * 下标写进 *src；不改返回 false。 */
bool panvk_polygon_mode_variant_copy_source(
   enum panvk_polygon_mode_variant variant, uint32_t primitives,
   uint32_t max_indices, uint32_t word, uint32_t *src);

/* 变体下光栅化段那次绘制的 IDVS 顶点偏移（VERTEX_OFFSET），不改时为 0。 */
int32_t
panvk_polygon_mode_variant_vertex_offset(enum panvk_polygon_mode_variant variant);

/* 把变体写成一段说明（不含换行），供日志与绘制转储的 variant 一行：名称，KEEP_SET
 * 加保留的图元号，LAST_FIRST 与 FAR_EDGE 加画图元的次序，FAR_EDGE 另写剔除已关。
 * 例："keep (primitives 0,3 of 4)"、"last_first (primitive order 3 0 1 2)"。
 * 返回值同 snprintf。 */
int panvk_polygon_mode_variant_describe(char *buf, size_t size,
                                        enum panvk_polygon_mode_variant variant,
                                        uint32_t keep_mask,
                                        uint32_t primitives);

/* 解析 INDICES 的索引值：逗号或空格分开的十六进制数，每个 1～8 位，不带 "0x"，
 * 至少一个、至多 max 个。成功时把值依次写进 values、个数写进 *count 并返回
 * NULL；失败时 *count 写 0，返回原因（英文，写进日志）。text 为 NULL 表示环境
 * 变量没有设。 */
const char *panvk_polygon_mode_indices_parse(const char *text, uint32_t *values,
                                             uint32_t max, uint32_t *count);

/* INDICES 的值能不能用在这次绘制上：能用返回 NULL，不能用返回原因（英文）。
 * 绘制本身的条件由 panvk_polygon_mode_variant_reject 核，这里只核值：个数不超过
 * primitives × max_indices 个槽；每个值是重启值，或小于
 * primitives × panvk_polygon_mode_gs_vertex_stride(output_prim)（实例 0 的光栅化段
 * 顶点号）。被剔除的图元的顶点号也在这个范围里，光栅化段为它算出的位置没有意义。 */
const char *panvk_polygon_mode_indices_reject(const uint32_t *values,
                                              uint32_t count,
                                              enum mesa_prim output_prim,
                                              uint32_t primitives,
                                              uint32_t max_indices);

/* INDICES 改写后的全部槽值写成一段说明（不含换行），供日志与绘制转储的 variant
 * 一行。例："indices (8 slots: 0000000c 0000000d 0000000e 0000000f ffffffff ffffffff
 * ffffffff ffffffff)"。返回值同 snprintf。 */
int panvk_polygon_mode_indices_describe(char *buf, size_t size,
                                        const uint32_t *values, uint32_t count,
                                        uint32_t slots);

/* 改写一次绘制的索引用到的全部参数。indices 与 index_count 只对 INDICES 有意义，
 * keep_mask 只对 KEEP_SET 有意义。 */
struct panvk_polygon_mode_variant_args {
   enum panvk_polygon_mode_variant variant;
   uint32_t keep_mask;
   const uint32_t *indices;
   uint32_t index_count;
   uint32_t primitives;
   uint32_t max_indices;
};

/* 改写后第 word 个字：要改返回 true。重排变体（panvk_polygon_mode_variant_copies）
 * 写进 *value 的是原索引的下标，其余变体写进的是新值。 */
bool panvk_polygon_mode_variant_word(
   const struct panvk_polygon_mode_variant_args *args, uint32_t word,
   uint32_t *value);

/* 命令流按组改写索引，每组最多这么多个字（装进同样多个暂存寄存器）。 */
#define PANVK_POLYGON_MODE_VARIANT_GROUP 12u

/* 从第 base 个字起的一组里要改的字：返回位掩码（第 j 位是第 base + j 个字），
 * values[j] 写 panvk_polygon_mode_variant_word 给出的值。 */
uint32_t panvk_polygon_mode_variant_group(
   const struct panvk_polygon_mode_variant_args *args, uint32_t base,
   uint32_t values[PANVK_POLYGON_MODE_VARIANT_GROUP]);

/* 一次 STORE_MULTIPLE 写的一段：一组里第 first 个字起的 count 个字。 */
struct panvk_polygon_mode_store_run {
   uint8_t first;
   uint8_t count;
};

/* 把一组的位掩码拆成连续的段，返回段数（不超过 max_runs 个）。
 *
 * 命令流的 STORE_MULTIPLE 带掩码时，不能用掩码跳过中间的字：开发板实测，掩码的
 * 低位为 0 时，选出的寄存器写到了从偏移量起的连续地址上，不在掩码位对应的字上
 * （掩码 0xfc0 的 6 个值写进了第 0～5 个字）[推断：按"选出的寄存器依次写到连续
 * 地址"解释开发板的结果]。所以每一段单独存一次，寄存器从段的第一个字对应的那个
 * 起，掩码从第 0 位起连续，偏移量指向段的第一个字。这样写的结果与按哪种解释都
 * 相同。 */
unsigned panvk_polygon_mode_store_runs(uint32_t mask,
                                       struct panvk_polygon_mode_store_run *runs,
                                       unsigned max_runs);

/* 候选修法：逐图元分次绘制（PANVK_DEBUG 含 polygon_mode_split 时）。
 *
 * 用途：开发板实测，同一次绘制里一条边的像素随它前面画过的图元变化。光栅化段
 * 按图元拆成多次 RUN_IDVS 时，每次只有一个图元，看是不是每次绘制都从同一个状态
 * 开始。第 i 次的 INDEX_OFFSET 是 i × max_indices、INDEX_COUNT 是 max_indices，
 * 索引缓冲、顶点偏移与其余状态都不变。代价：每次绘制多发 primitives - 1 次
 * RUN_IDVS，硬件逐次建绘制、取状态，绘制次数随图元数增长。
 *
 * 只用于线模式、读主几何段写的 32 位索引、CPU 知道数量（直接绘制）、只有一个
 * tiler 描述符（层数不超过一个描述符的容量，且主命令缓冲知道层数）、光栅化段
 * 实例数为 1、索引数是 max_indices 的整数倍的绘制。能拆时返回拆出的次数，写进
 * *why 的是 NULL；不能拆时返回 0，*why 写原因（英文）。 */
uint32_t panvk_polygon_mode_split_count(bool point_mode, bool dynamic_indexed,
                                        bool gpu_counts, bool multi_tiler_desc,
                                        uint32_t rast_instance_count,
                                        uint32_t rast_index_count,
                                        uint32_t max_indices, const char **why);

/* 候选修法：图元屏障（PANVK_DEBUG 含 polygon_mode_barrier 时）。
 *
 * 绑了线模式的多边形模式几何着色器的绘制，DCD 的第 0 个标志字设 Primitive Barrier
 * （genxml/v10.xml 的 DCD Flags 0 第 10 位），其余位不变。公开资料只有这个位名；
 * 上游 PanVK 只在帧缓冲屏障（csf/panvk_vX_cmd_draw.c 的 cmd_fb_barrier，读帧缓冲
 * 之前插入的一次全屏绘制）里设它。按位名与这处用法，它要求这次绘制的图元等前面
 * 的图元处理完再进入 [推断]。 */
static inline bool
panvk_polygon_mode_hw_primitive_barrier(bool polygon_line_bound, bool debug_on)
{
   return polygon_line_bound && debug_on;
}

/* 位置 FIFO 格式：返回 PRIMITIVE_FLAGS 的 Position FIFO format 是否写 Extended
 * （genxml/v10.xml 的 FIFO format：Auto 0、Basic 1、Extended 2），否则写 Basic。
 *
 * - shader_needs_extended：着色器本身要扩展格式，即点模式下写点大小，或写层号、
 *   图元号（上游 PanVK 与 gallium 的判法，bifrost_compile.h 的
 *   valhal_writes_extended_fifo）。这类绘制不论开关都写 Extended。
 * - polygon_line_bound：这次绘制绑了线模式（LINE）的多边形模式几何着色器。这类
 *   绘制缺省写 Extended：开发板实测，Basic 下三角形带的线框里一条边的像素随同一次
 *   绘制里前面画过的顶点偏一列，拆成多次绘制也不消失；Extended 下这条边正确。
 *   Basic 与 Extended 的记录内容没有公开资料，偏差的机理未查明。光栅化段只写一份
 *   位置（多视图绘制按视图拆开，不按视图写位置），扩展格式多出的字段（点大小、
 *   层号、图元号）没有着色器写。
 * - fifo_basic：PANVK_DEBUG 含 polygon_mode_fifo_basic，线模式退回 Basic，供上板
 *   对照。
 *
 * 点模式（POINT）的多边形模式绘制、三角形与应用直接画的线和点不在第二条之列，
 * 取值与上游相同。 */
static inline bool
panvk_polygon_mode_extended_fifo(bool shader_needs_extended,
                                 bool polygon_line_bound, bool fifo_basic)
{
   return shader_needs_extended || (polygon_line_bound && !fifo_basic);
}

/* 读回位置 FIFO（环境变量 PANVK_DEBUG 含 polygon_mode_readback 时才有）。
 *
 * 用途：位置记录写的是光栅化段算出的值；硬件把位置存进哪里、存成什么样，记录看
 * 不到。v10 的 tiler 描述符有一块几何缓冲（genxml/v10.xml 的 Tiler Context 的
 * Geometry buffer）；gallium 给它分的缓冲叫位置 FIFO（pan_csf.c 的
 * POSITION_FIFO_SIZE），PanVK 把它放在 tiler heap 描述符之后 4 KB 处，大小
 * PANVK_CSF_GEOM_BUF_SIZE。位置段把位置存进这块缓冲、再交给分块器 [推断]。
 *
 * 做法：光栅化段那次 RUN_IDVS 之后，命令流等它完成、清理并失效缓存，再把 tiler
 * 描述符里的几何缓冲字段、heap 描述符的 8 个字与几何缓冲的全部内容拷进命令缓冲
 * 内存（布局见下）。命令缓冲重置或销毁时按顶点查找：对每个顶点着色器输出的顶点，
 * 按驱动的视口 sysval 算出窗口坐标，在拷贝里找相邻两个字按 float 读与窗口坐标的
 * x、y 都相差不到 PANVK_POLYGON_MODE_FIFO_TOLERANCE 像素的位置；另找与裁剪坐标的
 * x、y 位形逐位相同的位置。缓冲的格式没有公开资料，查不到时只能按原始字离线看。 */
#define PANVK_POLYGON_MODE_FIFO_HEADER_WORDS 16u
/* 头部：第 0、1 个字是 tiler 描述符的几何缓冲字段原值（地址与大小编码在一起），
 * 第 2、3 个字是 heap 描述符的地址，第 4～11 个字是 heap 描述符的 8 个字。 */
#define PANVK_POLYGON_MODE_FIFO_HEAP_DESC_WORD 4u
#define PANVK_POLYGON_MODE_FIFO_TOLERANCE 1.0f
/* 每个顶点最多列出几处。 */
#define PANVK_POLYGON_MODE_FIFO_MAX_HITS 8u

/* 在 count 个字里找相邻两个字 (words[i], words[i + 1]) 按 float 读、与 (x, y) 都
 * 相差不到 tolerance 的位置 i；exact 为真时改为按位形逐位相同（x、y 是位形转成的
 * float）。返回找到的个数（全部），前 max_hits 个下标写进 hits。 */
unsigned panvk_polygon_mode_fifo_find(const uint32_t *words, unsigned count,
                                      float x, float y, float tolerance,
                                      bool exact, unsigned *hits,
                                      unsigned max_hits);

/* 片元着色器读朝向开关用的 sysval 在图形 sysval 缓冲里的位置。sysval_base 是驱动
 * 拼 sysval 用的基准（SYSVALS_PUSH_CONST_BASE）。
 */
struct panvk_fs_polygon_facing_layout {
   uint32_t sysval_base;
   uint32_t facing_offset;
};

/* 片元着色器的 gl_FrontFacing 朝向开关。
 *
 * 线与点上硬件算出的朝向没有意义（这正是朝向要自己算的原因），所以绑了多边形
 * 模式几何着色器的绘制上，gl_FrontFacing 要改成读朝向槽（槽 24）的值。片元着色器
 * 与顶点阶段分开编，编译时不知道绘制会不会绑它，做成运行时开关：
 *
 *   gl_FrontFacing = 开关 ? （朝向槽里的值 != 0）: 硬件的 gl_FrontFacing
 *
 * 开关是图形 sysval 里的 fs_polygon_mode.facing，绘制准备按绑的几何着色器填。
 * 硬件的取法保留：没绑多边形模式几何着色器的绘制（开关为 0）仍走硬件。
 *
 * 只在应用打开 fillModeNonSolid 时由驱动调用（panvk_vX_shader_variants.c 的 FRAGMENT 一支）；
 * 没用 gl_FrontFacing 的程序一条指令不加，二进制不变。要排在
 * nir_assign_io_var_locations 之前：新加的朝向槽输入要分配驱动位置。
 */
bool panvk_nir_lower_fs_polygon_facing(
   struct nir_shader *nir, const struct panvk_fs_polygon_facing_layout *layout);
