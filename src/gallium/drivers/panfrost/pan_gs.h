/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 几何着色器编译（poly 改写 + bifrost 编译各程序）与内部直通几何着色器。
 *
 * 这个头只依赖 NIR、poly 与 src/panfrost/compiler 的 pan_nir_poly.h（poly 胶水与直通
 * 生成器，与 PanVK 共用），d3d10umd 的离线单测（ShaderTGSI_test.c）也直接包含它，
 * 运行与驱动相同的 NIR 步骤；驱动侧的 CSO 胶水（create / bind / delete、绘制跳过）
 * 声明在 pan_context.h。
 */
// 文档：D3D-GSSO-GS、D3D-GSSO-SO、D11-TESS-TGSO

#ifndef PAN_GS_H
#define PAN_GS_H

#include <stddef.h>
#include <string.h>

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_xfb_info.h"
#include "pipe/p_state.h"
#include "util/log.h"
#include "util/u_atomic.h"
#include "poly/geometry.h"
#include "poly/nir/poly_nir.h"
#include "panfrost/compiler/pan_nir_poly.h"

struct pipe_draw_info;            /* gallium 的绘制参数（p_state.h），只作指针用 */
struct panfrost_shader_key;       /* 着色器变体的键（pan_context.h），只作指针用 */
struct panfrost_context;          /* 驱动侧的上下文（pan_context.h），只作指针用 */

/* 主 GS 与 count 程序编成计算程序时的工作组大小（同 Asahi 的 agx_workgroup(64, 1, 1)，
 * agx_state.c）。绘制接线单按 poly_geometry_params.grid[3..5] 用同一个值；panfrost 按
 * 整个工作组派发，多出来的线程由 panfrost_gs_lower_nir 加的越界判断丢掉。 */
#define PANFROST_GS_WORKGROUP_SIZE 64

/* poly 改写完的计算程序转换、越界线程、rast 输出补齐与写守卫在 pan_nir_poly.h，与
 * PanVK 共用：主 GS 与 count 的工作组宽度是 PANFROST_GS_WORKGROUP_SIZE，外壳是声明的
 * 输出控制点数（poly 把调用号落在组内线程号上，一个补丁一个工作组）。 */

/* 一个 GS 经 poly_nir_lower_gs 拆出的程序（NIR，还没进 bifrost）。
 * - main / count / pre_gs：stage = COMPUTE，交给 panfrost_shader_compile（它对计算程序
 *   自己运行 pan_preprocess_nir / pan_postprocess_nir）。count 只在输出数量不是常数时有。
 * - rast：stage = VERTEX（IDVS 硬件 VS，逐个输出顶点着色），已经 preprocess + postprocess，
 *   与 create_vs_state 交给 panfrost_shader_compile 的 NIR 同一形态。
 * 四个 nir_shader 都挂在 NULL 下，调用方负责 ralloc_free。 */
struct panfrost_gs_nir {
   struct poly_gs_info info;
   nir_shader *main;
   nir_shader *count;
   nir_shader *pre_gs;
   nir_shader *rast;
};

/* create_gs_state 的建时步骤：pan_preprocess_nir、早期纹理 lowering、nir_lower_io
 *（出 load_per_vertex_input / store_output，poly 要的形状）、重收 shader_info。 */
void panfrost_gs_prepare_nir(nir_shader *gs, unsigned gpu_id);

/* poly 改写 + 驱动侧 lowering（*_poly intrinsic、越界线程）。gs 被改写成 main（所有权
 * 转给 out->main）。 */
void panfrost_gs_lower_nir(nir_shader *gs, unsigned gpu_id,
                           struct panfrost_gs_nir *out);

/* 前置 VS 的软件变体：从 nir_lower_io 之后、pan_postprocess_nir 之前的 VS 克隆一份，
 * 输出改写成写全局顶点输出缓冲（poly_nir_lower_vs_before_gs）。调用方照普通 VS 再运行
 * pan_postprocess_nir，按 key.vs.sw_before_gs 或 key.vs.sw_before_tcs（都不用 IDVS）
 * 编译。 */
nir_shader *panfrost_gs_vs_sw_nir(const nir_shader *vs, void *mem_ctx);

/* 内部直通几何着色器的 NIR（pan_nir_poly.h 的 pan_nir_passthrough_gs）。
 *  - prim：分解后的输入图元（顶点着色器来源是绘制拓扑分解后的图元，域着色器来源是
 *    细分输出的图元）；
 *  - outputs：源阶段软件变体写进顶点输出缓冲的输出位（顶点着色器取
 *    panfrost_uncompiled_shader::vs_sw_outputs，域着色器取域 NIR 的 outputs_written），
 *    顶点输出缓冲的行按它排，几何链按它取输入；
 *  - src：源阶段的 NIR，取裁剪与剔除距离个数与流输出信息（xfb_info，没有时为空）。
 * 源阶段不写位置时每个输出顶点写 NaN 位置；SV_PrimitiveID、
 * SV_RenderTargetArrayIndex、SV_ViewportArrayIndex 与其它输出一样逐顶点搬。
 * 返回的着色器挂在 NULL 下，调用方释放。驱动与单测（pan_gs_tess_so_test.c）共用。 */
static inline nir_shader *
panfrost_gs_passthrough_nir(const nir_shader_compiler_options *options,
                            enum mesa_prim prim, uint64_t outputs,
                            const nir_shader *src)
{
   const struct pan_nir_passthrough_gs_desc desc = {
      .prim = prim,
      .outputs = outputs,
      .io16 = NULL,
      .clip_distance_array_size = src->info.clip_distance_array_size,
      .cull_distance_array_size = src->info.cull_distance_array_size,
      .xfb_info = src->xfb_info,
      .xfb_stride = NULL,
   };
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, options, "panfrost passthrough GS");

   pan_nir_passthrough_gs(&b, &desc);
   return b.shader;
}

/* 由建时降级过的顶点着色器 NIR 生成直通几何着色器，输出位取 vs 的 outputs_written。
 * d3d10umd 的离线单测按这一入口核顶点着色器来源的形态；驱动按软件变体的输出位调
 * panfrost_gs_passthrough_nir。 */
nir_shader *panfrost_gs_passthrough_from_vs(const nir_shader *vs,
                                            const nir_shader_compiler_options *gs_options,
                                            enum mesa_prim mode);

/* 光栅化被丢弃时的判据要的两个输入（pan_tess_cull.h 的
 * pan_tess_cull_written_so_slots），不编译几何着色器就能算出来：
 *  - 声明用到的流输出缓冲槽位图，与几何链计划里的 so_used 同一条（程序带流输出时
 *    看未编译 CSO 上的声明）；
 *  - 绑着目标的流输出缓冲槽位图，与计划里的 so_bound 同一条（声明用到而没绑目标
 *    的槽按已满的缓冲处理）。
 * 细分接几何着色器的算数一遍不运行几何链的计划，拿不到 so_used，用这两个取值走同一个
 * 判据。实现在 pan_gs.c（要读 ctx 上的两个状态）。 */
uint32_t panfrost_gs_so_declared_slots(const struct panfrost_context *ctx);
uint32_t panfrost_gs_so_bound_slots(const struct panfrost_context *ctx);

/* 流输出缓冲步长的上限（dword）：D3D11 的 D3D11_SO_BUFFER_MAX_STRIDE_IN_BYTES =
 * 2048 字节（d3d11.h；D3D11 功能规范 14.1 节）。几何链（poly 的 rast）与顶点着色器的
 * 硬件 XFB 程序（pan_nir_lower_xfb.c）都按 nir_xfb_info 的 16 位字节步长算地址，不读
 * 8 位的 shader_info.xfb_stride，两路同一上限。 */
#define PANFROST_XFB_MAX_STRIDE_DWORDS 512

/* 流输出声明（TGSI 的 pipe_stream_output_info，D3D11 的每条带流号）→ nir->xfb_info，
 * 顶点着色器、几何着色器与域字节码建的流输出对象共用这一份。register_index 是 TGSI
 * 输出号 = ttn 输出变量的 driver_location，据此找到 varying 槽。
 *  - 输出可以是 32 位的标量或向量、location_frac 可以非 0：声明的分量
 *    [start_component, start_component + num_components) 要落在变量占的分量里；
 *  - 分量的占用按 (流号, 输出) 记：不同流写同一个输出放行（两个流各把自己的位置写进
 *    各自的缓冲），同一流内写两次是冲突；
 *  - 同一缓冲收两条流是坏声明；元素不能超出步长；步长不超过
 *    PANFROST_XFB_MAX_STRIDE_DWORDS；
 *  - buffer_to_stream 与 streams_written 按声明填（全是流 0 时每缓冲记流 0）。
 * 转不了的声明写原因（条目号、字段与取值）并返回 false，调用方让建状态失败（前端记
 * 日志，不写流输出），不会写错数据。 */
/* 拒绝的原因：出问题的条目号、字段名与取值。循环停在出问题的那一条；步长那条拒绝
 * 出在缓冲上，条目号改记缓冲槽。放头文件内联：驱动与单测（pan_gs_tess_so_test.c）
 * 用同一份，那份单测不链 pan_gs.c。 */
struct panfrost_xfb_decl_reject {
   const char *why;
   const char *field;
   unsigned entry;
   unsigned value;
};

/* 转换本体：成功时挂上 nir->xfb_info 并返回 true；失败时填 rej、不留 xfb_info、回
 * false，不写日志（日志由 panfrost_xfb_from_decl 写，单测直接核 rej） */
static inline bool
panfrost_xfb_decl_convert(struct nir_shader *nir,
                          const struct pipe_stream_output_info *so,
                          struct panfrost_xfb_decl_reject *rej)
{
   uint8_t used[NIR_MAX_XFB_STREAMS][VARYING_SLOT_MAX];
   uint32_t assigned = 0;
   const char *why = NULL;
   const char *field = "";
   unsigned why_entry = 0, why_value = 0;
   unsigned i;

   memset(used, 0, sizeof used);

   nir_xfb_info *xfb = rzalloc_size(nir, nir_xfb_info_size(so->num_outputs));

   for (i = 0; i < so->num_outputs; i++) {
      const struct pipe_stream_output *o = &so->output[i];
      nir_variable *found = NULL;

      nir_foreach_shader_out_variable(var, nir) {
         if (var->data.driver_location == o->register_index) {
            found = var;
            break;
         }
      }

      /* 输出变量占的分量：标量或向量，32 位，从 location_frac 起。TGSI 输出号对应
       * 的寄存器分量 x..w 就是 varying 槽里的分量 0..3，声明的分量要落在变量占的
       * 范围里 */
      const unsigned comps =
         found && glsl_type_is_vector_or_scalar(found->type)
            ? glsl_get_vector_elements(found->type)
            : 0;
      const unsigned frac = found ? found->data.location_frac : 0;

      if (!found) {
         why = "register is not an output of the shader";
         field = "register_index";
         why_value = o->register_index;
      } else if (!comps || glsl_get_bit_size(found->type) != 32 ||
                 found->data.location >= VARYING_SLOT_MAX) {
         why = "the output is not a 32-bit scalar or vector";
         field = "varying slot";
         why_value = found->data.location;
      } else if (o->output_buffer >= NIR_MAX_XFB_BUFFERS) {
         why = "malformed declaration";
         field = "output_buffer";
         why_value = o->output_buffer;
      } else if (o->stream >= NIR_MAX_XFB_STREAMS) {
         why = "malformed declaration";
         field = "stream";
         why_value = o->stream;
      } else if (o->num_components == 0 ||
                 o->start_component + o->num_components > 4) {
         why = "malformed declaration";
         field = "start_component + num_components";
         why_value = o->start_component + o->num_components;
      } else if (o->start_component < frac ||
                 o->start_component + o->num_components > frac + comps) {
         why = "the declared components are outside the output";
         field = "start_component";
         why_value = o->start_component;
      } else if (o->dst_offset + o->num_components > 256) {
         /* nir_io_xfb 的偏移是 8 位 dword；D3D 每个缓冲每顶点的输出窗口不超过
          * 512 字节（D3D11 功能规范 14.1 节），合法声明到不了这里 */
         why = "element offset beyond 1 KiB";
         field = "dst_offset + num_components";
         why_value = o->dst_offset + o->num_components;
      } else if (o->dst_offset + o->num_components >
                 so->stride[o->output_buffer]) {
         why = "element extends past the buffer stride";
         field = "stride";
         why_value = so->stride[o->output_buffer];
      } else if (assigned & BITFIELD_BIT(o->output_buffer) &&
                 xfb->buffer_to_stream[o->output_buffer] != o->stream) {
         why = "a buffer is fed by two streams";
         field = "stream";
         why_value = o->stream;
      } else if (used[o->stream][found->data.location] &
                 BITFIELD_RANGE(o->start_component, o->num_components)) {
         why = "the same output component is streamed twice in one stream";
         field = "varying slot";
         why_value = found->data.location;
      }

      /* 停在出问题的这一条，why_entry 记它的条目号 */
      if (why) {
         why_entry = i;
         break;
      }

      const unsigned loc = found->data.location;
      const unsigned mask = BITFIELD_RANGE(o->start_component,
                                           o->num_components);

      used[o->stream][loc] |= mask;

      nir_xfb_output_info *out = &xfb->outputs[xfb->output_count++];
      out->buffer = o->output_buffer;
      out->offset = o->dst_offset * 4;
      out->location = loc;
      out->component_mask = mask;
      out->component_offset = o->start_component;
      xfb->buffers_written |= BITFIELD_BIT(o->output_buffer);
      xfb->buffers[o->output_buffer].varying_count++;
      xfb->buffer_to_stream[o->output_buffer] = o->stream;
      xfb->streams_written |= BITFIELD_BIT(o->stream);
      assigned |= BITFIELD_BIT(o->output_buffer);
   }

   /* 写到的缓冲步长不为 0（0 的缓冲写不进任何元素）且不超过上限 */
   u_foreach_bit(b, xfb->buffers_written) {
      if (!why && (so->stride[b] == 0 ||
                   so->stride[b] > PANFROST_XFB_MAX_STRIDE_DWORDS)) {
         why = "buffer stride is 0 or above the limit";
         field = "stride";
         why_entry = b;
         why_value = so->stride[b];
      }
   }

   if (why) {
      rej->why = why;
      rej->field = field;
      rej->entry = why_entry;
      rej->value = why_value;
      ralloc_free(xfb);
      return false;
   }

   /* 字节步长在 xfb_info 里（poly 的 rast 与硬件 XFB 程序都按它算地址） */
   for (unsigned b = 0; b < NIR_MAX_XFB_BUFFERS; b++)
      xfb->buffers[b].stride = so->stride[b] * 4;

   nir->xfb_info = xfb;
   nir->info.has_transform_feedback_varyings = true;
   return true;
}

/* 转不了的声明写原因（条目号、字段与取值）并返回 false */
static inline bool
panfrost_xfb_from_decl(struct nir_shader *nir,
                       const struct pipe_stream_output_info *so)
{
   struct panfrost_xfb_decl_reject rej;

   if (panfrost_xfb_decl_convert(nir, so, &rej))
      return true;

   static unsigned log_cnt;
   unsigned n = p_atomic_inc_return(&log_cnt);
   if (n <= 8 || (n % 64) == 0)
      mesa_logw("panfrost: stream output declaration rejected (%u outputs, "
                "stride limit %u dwords): %s (entry %u, %s %u) (#%u)",
                so->num_outputs, PANFROST_XFB_MAX_STRIDE_DWORDS, rej.why,
                rej.entry, rej.field, rej.value, n);
   return false;
}

const char *panfrost_gs_shape_name(enum poly_gs_shape shape);

/* 还剩下驱动不认的 intrinsic（*_poly、emit_vertex 等）时返回它的名字，否则 NULL。
 * 三个参数缓冲（vertex / geometry / tess；都交给
 * panfrost_nir_lower_sysvals）不算。 */
const char *panfrost_gs_unsupported_intrinsic(nir_shader *s);

/* 驱动侧的 GS CSO 附加数据（panfrost_uncompiled_shader::gs）。各程序都是一个独立的
 * panfrost_uncompiled_shader：计算程序只有一个变体，rast 与普通 VS 一样按 key 取变体。 */
struct panfrost_uncompiled_shader;
struct panfrost_gs_programs {
   struct poly_gs_info info;
   unsigned serial;
   /* 内部直通几何着色器（应用没有几何着色器、顶点着色器又写外部内存时由驱动生成，
    * 见 panfrost_gs_passthrough_state）。它的程序与应用的几何着色器一样拆；绘制时
    * 按这一位区分两者（例如流输出声明还没有交给它）。 */
   bool passthrough;
   struct panfrost_uncompiled_shader *main;
   struct panfrost_uncompiled_shader *count;
   struct panfrost_uncompiled_shader *pre_gs;
   struct panfrost_uncompiled_shader *rast;

   /* 输入图元：应用的几何着色器是建对象时声明的图元，内部直通几何着色器是生成时
    * 给的图元（每种图元一份，缓存在来源 CSO 上，见 pan_gs.c 的
    * pan_gs_passthrough_cache） */
   enum mesa_prim in_prim;
};

/* 内部直通几何着色器：按（顶点着色器、分解后的图元）建一份几何着色器 CSO，缓存在
 * 顶点着色器的 CSO 上（随它释放）。第一次需要时建，之后直接取。无法创建（格式不
 * 支持、编译失败）或这笔绘制走不了几何链时返回 NULL，并已按几何着色器的口径限次写
 * 原因；调用方丢弃这笔绘制，不改回硬件顶点着色器。
 *
 * count 只用于原因行里的顶点数。 */
struct panfrost_uncompiled_shader *
panfrost_gs_passthrough_state(struct panfrost_context *ctx,
                              const struct pipe_draw_info *info,
                              unsigned count);

/* 多边形模式几何着色器与线框几何着色器写的原三角形朝向所在的固定槽
 *（pan_polygon_mode_gs.c）：正面 1、背面 0，同一图元的每个输出顶点写同一个值，片段
 * 着色器按平面读。
 *
 * D3D11.3 功能规范 15.12 节：线与点的 IsFrontFace 恒为 0xFFFFFFFF，按线框画的
 * 三角形的线例外，按实心光栅化这个三角形时的朝向给。硬件对线图元恒给正面，于是
 * 朝向经这个槽从几何着色器传给片段着色器。
 * 做法照 PanVK 的多边形模式几何着色器（src/panfrost/vulkan/panvk_polygon_mode_gs.c
 * 的朝向输出与 panvk_nir_lower_fs_polygon_facing），槽号也同取 VARYING_SLOT_FACE：
 * D3D 的着色器声明不了它（正反面在片元阶段是系统值），bifrost 编译器把它当普通
 * 固定槽写进 vary 缓冲，它在两侧的固定槽掩码里（同 pan_tess.h 的 PAN_LAYER_COPY_SLOT）。 */
#define PAN_POLYGON_FACING_SLOT VARYING_SLOT_FACE

/* 线框与点填充展开（多边形模式几何着色器与线框几何着色器，pan_polygon_mode_gs.c 生成
 * NIR）的键：光栅化状态里由绘制定的几项，编进程序（几何链没有专给它的 sysval）。整个
 * 结构先清零再填，按 memcmp 比较。
 *  - point_mode：填充模式是 POINT（pan_sidefx.h 的 pan_polygon_fill_mode），每个三角形
 *    输出三个点；否则是 LINE，输出三条边；
 *  - cull_face：PIPE_FACE_* 的剔除方式；front_ccw：FrontCounterClockwise；
 *  - clip_halfz：裁剪空间的深度下限是 0（D3D）还是 −1，偏移后的深度按它夹；
 *  - facing：片段着色器读正反面，输出顶点另写原三角形的朝向（PAN_POLYGON_FACING_SLOT）；
 *  - bias：要加深度偏移（光栅化状态开了三角形的偏移且绑着深度附件）。constant 是
 *    DepthBias 乘好 r 的值（定点深度），float_r 为真时是 DepthBias 原值、程序按图元
 *    算 r（浮点深度）；slope 是 SlopeScaledDepthBias，clamp 是 DepthBiasClamp。 */
struct panfrost_polygon_mode_key {
   bool point_mode;
   unsigned cull_face;
   bool front_ccw;
   bool clip_halfz;
   bool facing;
   bool bias;
   bool float_r;
   float constant;
   float slope;
   float clamp;
};

struct panfrost_polygon_mode_key
panfrost_polygon_mode_key_init(const struct pipe_rasterizer_state *rast,
                               enum pipe_format zs_format);

/* 生成多边形模式几何着色器：输入 in_prim（三角形，或带邻接的三角形，只取第 0、2、4
 * 个顶点；outputs 是来源软件变体写进顶点输出缓冲的输出位），按键剔除，输出线带
 * v0 v1 v2 v0（点填充时输出点 v0、v1、v2）并加深度偏移。见 pan_polygon_mode_gs.c。 */
nir_shader *
panfrost_polygon_mode_gs_nir(const nir_shader_compiler_options *options,
                             const struct panfrost_polygon_mode_key *key,
                             enum mesa_prim in_prim, uint64_t outputs,
                             uint8_t clip_distance_array_size,
                             uint8_t cull_distance_array_size);

/* 由输出三角形带的应用几何着色器 gs（panfrost_gs_prepare_nir 之后的 NIR）改写出
 * 线框几何着色器：只留 stream 一条流的输出，每凑满一个三角形就按键剔除、输出它的
 * 三条边（线带；点填充时是三个点）并加深度偏移，与多边形模式几何着色器逐项同一
 * 做法；去掉流输出声明
 * 与结果不被读的外部内存写。改写不了时返回 NULL 并在 *why 写原因。见
 * pan_polygon_mode_gs.c。 */
nir_shader *
panfrost_gs_wireframe_nir(const nir_shader *gs,
                          const struct panfrost_polygon_mode_key *key,
                          unsigned stream, const char **why);

/* 填充模式为 LINE 或 POINT 的三角形绘制光栅遍要绑的几何着色器 CSO（遍数见
 * pan_sidefx.h 的 pan_wireframe_passes）。src 是来源：
 *  - 顶点着色器（普通绘制，outputs 取软件变体的 vs_sw_outputs，in_prim 是绘制拓扑
 *    分解后的三角形或带邻接的三角形）或域着色器（细分输出三角形的补丁绘制，outputs
 *    取域 NIR 的 outputs_written，in_prim 为三角形，照 PanVK 的 PANVK_PM_SOURCE_TES）：
 *    多边形模式几何着色器；
 *  - 应用的几何着色器（输出三角形带）：由它改写出来的线框几何着色器
 *   （panfrost_gs_wireframe_nir，outputs 与 in_prim 不用）。
 * 按（来源，键，输入图元，流）缓存在来源的 CSO 上（与内部直通几何着色器同一份缓存，
 * 随它释放）。无法创建时写原因并返回 NULL，调用方按实心画。count 只用于原因行里的
 * 顶点数。 */
struct panfrost_uncompiled_shader *
panfrost_gs_polygon_mode_state(struct panfrost_context *ctx,
                               struct panfrost_uncompiled_shader *src,
                               uint64_t outputs, enum mesa_prim in_prim,
                               const struct pipe_draw_info *info,
                               unsigned count);

/* 驱动现改出来的程序编成只有一个变体的 CSO（照 panfrost_create_compute_state）：
 * panfrost_alloc_shader 挂 NIR、panfrost_shader_get 按 key 编一个变体（key 为 NULL 时
 * 用全零的键），NIR 用完即丢。几何链的主 GS / count / pre-GS、外壳的计算变体与域的
 * 两种变体（硬件变体传顶点程序键、按 IDVS 编；软件变体传 sw_before_gs 的键）共用这
 * 一份。编译产物是返回值 variants 的第一个。 */
struct panfrost_uncompiled_shader *
panfrost_compile_one_variant(struct panfrost_context *ctx, nir_shader *nir,
                             const struct panfrost_shader_key *key);

#endif
