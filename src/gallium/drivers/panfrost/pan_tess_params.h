/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 细分器参数换算的纯逻辑：把外壳与域的声明落成 poly_tess_params 的静态字段，并
 * 选出细分内核（等值线、三角、四边形）。
 *
 * 细分器是 src/poly 里微软的参考实现，同一份内核也给 Vulkan 细分用，由 libpan 的
 * 预编译程序在 GPU 上运行。poly_tess_params 里的字段分两类：一类由两个阶段的声明
 * 定死（本文件算），另一类每笔绘制才定（缓冲地址、补丁数、因子，由派发链填）。
 *
 * 换算写成头文件里的静态函数，驱动与主机单测调用同一份。电脑上没有能执行细分的
 * 设备，本机唯一能核这条换算的途径是单测：换出来的参数交给 CPU 上的同一份参考
 * 细分器（gallium 的 auxiliary/tessellator），按开发板实测的索引数核对。
 */
// 文档：D11-TESS-CHAIN、D11-TESS

#ifndef PAN_TESS_PARAMS_H
#define PAN_TESS_PARAMS_H

#include <stdbool.h>
#include <stdint.h>

#include "compiler/shader_enums.h"
#include "pan_tess_caps.h"
#include "panfrost/lib/pan_tess_draw.h"
#include "poly/tessellator.h"

/* 细分内核。三个域各一份预编译程序（libpan 的 panlib_tess_isoline、panlib_tess_tri
 * 与 panlib_tess_quad）：域决定用哪一个，补丁的控制点数与细分因子都不参与选择。 */
enum pan_tess_kernel {
   PAN_TESS_KERNEL_ISOLINE,
   PAN_TESS_KERNEL_TRI,
   PAN_TESS_KERNEL_QUAD,
};

/* 换算失败的原因。每个原因对应声明里的一个字段，调用方把它与取值一起写进日志：
 * 日志只写结论时，开发板上要多执行一轮才能查到是哪一个声明不合法。 */
enum pan_tess_params_status {
   PAN_TESS_PARAMS_OK = 0,

   /* 域是未指定或保留值，没有对应的内核 */
   PAN_TESS_PARAMS_DOMAIN,

   /* 划分是枚举之外的保留值，没有对应的间隔方式 */
   PAN_TESS_PARAMS_SPACING,

   /* 输出控制点数超过 32（0 合法，D3D11 允许外壳不输出控制点） */
   PAN_TESS_PARAMS_OUTPUT_CP_COUNT,

   /* 补丁常量槽数超过 32 */
   PAN_TESS_PARAMS_PATCH_CONSTANTS,
};

/* 每种原因一句英文。日志按 ssh 传回，程序输出的字符串不用中文。 */
static inline const char *
pan_tess_params_status_str(enum pan_tess_params_status status)
{
   switch (status) {
   case PAN_TESS_PARAMS_OK:
      return "ok";
   case PAN_TESS_PARAMS_DOMAIN:
      return "the declared tessellation domain has no kernel";
   case PAN_TESS_PARAMS_SPACING:
      return "the declared partitioning is out of range";
   case PAN_TESS_PARAMS_OUTPUT_CP_COUNT:
      return "the output control point count is out of range";
   case PAN_TESS_PARAMS_PATCH_CONSTANTS:
      return "the patch constant count is out of range";
   default:
      return "unknown reason";
   }
}

/* 绕向：细分器写出的三角形要不要换后两个顶点（`poly_tess_params::ccw`）。
 *
 * poly 那一侧的注释写明这一位是"送进几何着色器时三角形应为逆时针"：细分器固定产出
 * 顺时针三角形，由域变体的 `poly_load_tes_index` 按这一位换第 2、3 个索引。D3D 没有
 * 这一条约定：它要求细分输出保持外壳声明的次序（TRIANGLE_CW 不换、TRIANGLE_CCW
 * 换），接不接几何着色器都一样——几何着色器按输入行号取到的三个顶点就是声明次序的
 * 那三个，几何着色器自己发射的图元再按光栅化状态判正反面。
 *
 * 这一位因此一律取外壳声明的输出拓扑（decl.ccw），两种用法同值：
 *  - 后面没有几何着色器：决定细分输出的三角形是顺时针还是逆时针，域绘制按它与光栅化
 *    状态换面朝向位（pan_tess_rast_state）；
 *  - 后面接几何着色器：光栅化的是几何链的输出图元，声明的输出拓扑不进面朝向位的
 *    换算，这一位只剩"域软件变体换不换索引"一个作用，次序因此与声明一致。
 *
 * 不要把这一位取成与声明无关的逆时针：声明 TRIANGLE_CW（D3D 与 fxc 的缺省）又接了
 * 几何着色器的绘制会把后两个顶点换过来，几何着色器按行号取到的次序与 D3D 相反，
 * 按输入次序发射的图元绕向跟着反，流输出的记录内容也跟着变（开发板实测）。
 *
 * 点与等值线域没有面朝向，落位由 pan_tess_fill_static_params 挡（winding_applies）。 */

/* 一次补丁绘制要用到的声明值。两个阶段各声明一部分：
 * - 四个细分声明落在外壳与域的 nir->info.tess 的 _primitive_mode、spacing、
 *   point_mode 与 ccw。hs_emit_tes_properties（ShaderTGSI_hs.c）在翻译末尾按
 *   各自的声明发 TGSI_PROPERTY_TES_* 属性，tgsi_to_nir 对两个阶段都收；
 * - 输出控制点数与补丁常量数来自外壳（nir->info.tess.tcs_vertices_out，与编译外壳的
 *   计算变体时记下的 util_last_bit(nir->info.patch_outputs_written)，见 pan_tess.h 的
 *   panfrost_tcs_layout）。
 *
 * 真实的 ds_5_0 只声明域：划分与输出拓扑只在外壳里声明，所以 spacing、
 * point_mode 与 ccw 从外壳的 NIR 取；域两边同值。*/
struct pan_tess_declaration {
   /* 域，取值是 enum tess_primitive_mode：未指定 0、三角 1、四边形 2、等值线 3 */
   unsigned domain;

   /* 划分，取值是 enum gl_tess_spacing：未指定 0、等值 1、奇分数 2、偶分数 3 */
   unsigned spacing;

   /* 输出拓扑是点（D3D11_SB_TESSELLATOR_OUTPUT_POINT）时为真 */
   bool point_mode;

   /* 输出拓扑是逆时针三角形（D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CCW）时为真 */
   bool ccw;

   /* 外壳声明的输出控制点数（0～32） */
   unsigned output_cp_count;

   /* 外壳写出的补丁常量槽数（0～32），按 util_last_bit 从补丁输出的位图取 */
   unsigned patch_constants;
};

/* 取声明里与原因对应的字段值，供调用方写日志。日志要写出不合法声明的取值：
 * 只写结论时，开发板上要多执行一轮才能查到是哪一个字段的哪一个值。 */
static inline unsigned
pan_tess_params_fail_value(const struct pan_tess_declaration *decl,
                           enum pan_tess_params_status status)
{
   switch (status) {
   case PAN_TESS_PARAMS_DOMAIN:
      return decl->domain;
   case PAN_TESS_PARAMS_SPACING:
      return decl->spacing;
   case PAN_TESS_PARAMS_OUTPUT_CP_COUNT:
      return decl->output_cp_count;
   case PAN_TESS_PARAMS_PATCH_CONSTANTS:
      return decl->patch_constants;
   default:
      return 0;
   }
}

/* 填 *params 的静态字段，并把选出的内核写进 *kernel。返回 PAN_TESS_PARAMS_OK 时
 * 两个出参都已写好；失败时两个出参都不改动，调用方丢弃这次绘制并写原因与取值。
 *
 * 只填由声明定死的字段：partitioning、points_mode、isolines、ccw、
 * output_patch_size 与 tcs_patch_constants。输入补丁顶点数（input_patch_size）、
 * 补丁数与各类缓冲地址属于每笔绘制的计划，由派发链填。
 *
 * 调用方传进来的 *params 要先清零：细分器读的是整份结构，本函数之外的字段留旧值
 * 会让内核按上一笔的地址取数。 */
static inline enum pan_tess_params_status
pan_tess_fill_static_params(const struct pan_tess_declaration *decl,
                            struct poly_tess_params *params,
                            enum pan_tess_kernel *kernel)
{
   enum pan_tess_kernel selected;

   switch (decl->domain) {
   case TESS_PRIMITIVE_ISOLINES:
      selected = PAN_TESS_KERNEL_ISOLINE;
      break;
   case TESS_PRIMITIVE_TRIANGLES:
      selected = PAN_TESS_KERNEL_TRI;
      break;
   case TESS_PRIMITIVE_QUADS:
      selected = PAN_TESS_KERNEL_QUAD;
      break;
   default:
      /* 未指定与保留值没有内核。不按三角域回退：内核选错时画出的图元与声明的域
       * 不符，比不画更难查。 */
      return PAN_TESS_PARAMS_DOMAIN;
   }

   /* 划分只判合法性，换算在共用的纯函数里（pan_tess_draw.h 的 pan_tess_partitioning）。
    * 未指定按整数划分：与 GLSL 的缺省 equal_spacing 相同；D3D 的外壳必须声明划分，
    * d3d10umd 来的着色器总有一个，这一条只在别的前端没声明时用到。等值线域不看间隔
    * 方式。 */
   if (decl->spacing > TESS_SPACING_FRACTIONAL_EVEN)
      return PAN_TESS_PARAMS_SPACING;

   /* 输出控制点数 0～32（pan_tess_caps.h 的 pan_tess_output_cp_count_ok）：0 是 D3D11
    * 允许的"不输出控制点" */
   if (!pan_tess_output_cp_count_ok(decl->output_cp_count))
      return PAN_TESS_PARAMS_OUTPUT_CP_COUNT;

   if (decl->patch_constants > PAN_TESS_MAX_SHADER_PATCH_VARYINGS)
      return PAN_TESS_PARAMS_PATCH_CONSTANTS;

   /* 绕向只对三角图元有意义：点与等值线没有面朝向，这一位置 1 会让域着色器按三角形
    * 交换顶点。D3D 没有域原点，按 UPPER_LEFT（假）传。 */
   const struct pan_tess_decl shared = {
      .mode = (enum tess_primitive_mode)decl->domain,
      .spacing = (enum gl_tess_spacing)decl->spacing,
      .points = decl->point_mode,
      .ccw = decl->ccw,
      .domain_origin_lower_left = false,
      .unspecified_partitioning = POLY_TESS_PARTITIONING_INTEGER,
      .output_patch_size = decl->output_cp_count,
      .tcs_patch_constants = decl->patch_constants,
   };

   pan_tess_fill_static_fields(params, &shared);

   *kernel = selected;
   return PAN_TESS_PARAMS_OK;
}

#endif /* PAN_TESS_PARAMS_H */
