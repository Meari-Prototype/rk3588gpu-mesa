/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_rga3_route.c -- 视频处理交给 RGA3 的判定与换算。
 *
 * 判定次序（第一个不符即返回）：
 *   1. 环境：开关、节点映射、停用标志；
 *   2. 层数：0 回 no-layer，大于 2 回 layers；
 *   3. 输出的格式、表面、色彩空间；
 *   4. 第 0 层的目标矩形与输出目标矩形的关系（要裁或背景可见）；
 *   5. 每一层：按场取行、滤镜、传输特性、原色、格式、表面、混合、色彩空间；
 *   6. 输出 alpha 的填充方式；
 *   7. 换算成写表库的请求，交 rga3_check 核对。
 *
 * 只做上面这些判断，不访问设备、不写日志。理由与字段名的含义见
 * rk3588gpu-win/docs/video/d3d11-video/rga-iep/design.md 的"分流判定"一节。
 */
// 文档：VID-D11V-RGA

#include <stdint.h>
#include <string.h>

#include "rga3.h"
#include "vcore_rga3_route.h"

/* 记下原因并返回它。job 在函数入口已清零，不通过时它不作数。 */
static uint32_t
reject(struct vcore_rga3_route_out *out, uint32_t reason, uint32_t stream,
       const char *field, uint32_t value)
{
   out->reason = reason;
   out->stream = stream;
   out->field = field;
   out->value = value;
   return reason;
}

/* 一幅表面能不能交给视频映射。回 0 表示可用，其余是原因：1 没有分配，
 * 2 不是线性排布，3 没有 32 位地址。 */
static uint32_t
surface_problem(const struct vcore_rga3_surf *surf, uint32_t format)
{
   if (!surf->valid)
      return 1u;
   if (!surf->linear)
      return 2u;
   if (surf->y_addr == 0u)
      return 3u;
   if (format == RGA3_FMT_NV12 && surf->c_addr == 0u)
      return 3u;
   return 0u;
}

/* 目标矩形超出输出目标矩形的边：1 左、2 上、4 右、8 下。 */
static uint32_t
outside_bits(const int32_t rect[4], const int32_t target[4])
{
   uint32_t bits = 0u;

   if (rect[0] < target[0])
      bits |= 1u;
   if (rect[1] < target[1])
      bits |= 2u;
   if (rect[2] > target[2])
      bits |= 4u;
   if (rect[3] > target[3])
      bits |= 8u;
   return bits;
}

/* 两个矩形不相等的边：1 左、2 上、4 右、8 下。 */
static uint32_t
edge_bits(const int32_t rect[4], const int32_t target[4])
{
   uint32_t bits = 0u;

   if (rect[0] != target[0])
      bits |= 1u;
   if (rect[1] != target[1])
      bits |= 2u;
   if (rect[2] != target[2])
      bits |= 4u;
   if (rect[3] != target[3])
      bits |= 8u;
   return bits;
}

/* 平面 alpha 换成 8 位；越界裁到 0～255。 */
static uint32_t
global_alpha_of(float alpha)
{
   float v = alpha * 255.0f + 0.5f;

   if (!(v >= 0.0f)) /* 非数按 0 */
      return 0u;
   if (v > 255.0f)
      return 255u;
   return (uint32_t)v;
}

/* 库的拒绝字段名在某一层时，由它取流号；其余（输出或整个作业）回
 * VCORE_RGA3_ROUTE_STREAM_OUTPUT。 */
static uint32_t
lib_stream_of(const struct vcore_rga3_route_in *in, const char *field)
{
   if (!field)
      return VCORE_RGA3_ROUTE_STREAM_OUTPUT;
   if (strncmp(field, "layer0", 6) == 0)
      return in->layer[0].index;
   if (strncmp(field, "layer1", 6) == 0 && in->layer_count > 1u)
      return in->layer[1].index;
   return VCORE_RGA3_ROUTE_STREAM_OUTPUT;
}

/* 第 6 步：输出 alpha 的取法。通过时写 out_alpha，不通过时返回非 0。 */
static uint32_t
resolve_alpha(const struct vcore_rga3_route_in *in, uint32_t *out_alpha,
              uint32_t *stream, uint32_t *value)
{
   if (!in->out_has_alpha) {
      *out_alpha = RGA3_ALPHA_OPAQUE;
      return 0u;
   }

   switch (in->alpha_fill) {
   case VCORE_RGA3_ROUTE_ALPHA_OPAQUE:
      *out_alpha = RGA3_ALPHA_OPAQUE;
      return 0u;
   case VCORE_RGA3_ROUTE_ALPHA_BACKGROUND:
      if (in->background_alpha_one) {
         *out_alpha = RGA3_ALPHA_OPAQUE;
         return 0u;
      }
      *stream = VCORE_RGA3_ROUTE_STREAM_OUTPUT;
      *value = VCORE_RGA3_ROUTE_ALPHA_BACKGROUND;
      return VCORE_RGA3_ROUTE_ALPHA_FILL;
   case VCORE_RGA3_ROUTE_ALPHA_DESTINATION:
      *stream = VCORE_RGA3_ROUTE_STREAM_OUTPUT;
      *value = VCORE_RGA3_ROUTE_ALPHA_DESTINATION;
      return VCORE_RGA3_ROUTE_ALPHA_FILL;
   case VCORE_RGA3_ROUTE_ALPHA_SOURCE_STREAM: {
      const struct vcore_rga3_route_layer *pick = NULL;

      /* alpha_stream 是流号，不是 layer[] 的下标：在本次的层里按层的流号
       * 找它指定的那一层。 */
      for (uint32_t i = 0; i < in->layer_count; i++) {
         if (in->layer[i].index == in->alpha_stream) {
            pick = &in->layer[i];
            break;
         }
      }
      if (pick && in->alpha_stream == 0u && in->layer_count == 1u &&
          pick->has_alpha) {
         *out_alpha = RGA3_ALPHA_SOURCE;
         return 0u;
      }
      if (pick && !pick->has_alpha) {
         /* 指定的一路没有 alpha 数据：输出目标矩形里的 alpha 置为不透明。 */
         *out_alpha = RGA3_ALPHA_OPAQUE;
         return 0u;
      }
      /* 其余：指定的不是第 0 流、层数不是一、或流号不在本次的层里。 */
      *stream = in->alpha_stream;
      *value = in->alpha_stream;
      return VCORE_RGA3_ROUTE_ALPHA_FILL;
   }
   default:
      *stream = VCORE_RGA3_ROUTE_STREAM_OUTPUT;
      *value = in->alpha_fill;
      return VCORE_RGA3_ROUTE_ALPHA_FILL;
   }
}

/* 第 7 步的换算：一份中立描述换成库的请求。调用前已核对过各项。 */
static void
build_job(const struct vcore_rga3_route_in *in, uint32_t out_alpha,
          struct rga3_job *job)
{
   const int32_t tw = in->target[2] - in->target[0];
   const int32_t th = in->target[3] - in->target[1];

   memset(job, 0, sizeof(*job));
   job->layer_count = in->layer_count;

   for (uint32_t i = 0; i < in->layer_count; i++) {
      const struct vcore_rga3_route_layer *l = &in->layer[i];
      struct rga3_layer *jl = &job->layer[i];

      jl->src.format = rga3_format_from_dxgi(l->dxgi_format);
      jl->src.y_addr = l->surf.y_addr;
      jl->src.c_addr = l->surf.c_addr;
      jl->src.pitch = l->surf.pitch;
      jl->src.width = l->surf.width;
      jl->src.height = l->surf.height;

      jl->crop.x = (uint32_t)l->src[0];
      jl->crop.y = (uint32_t)l->src[1];
      jl->crop.w = (uint32_t)(l->src[2] - l->src[0]);
      jl->crop.h = (uint32_t)(l->src[3] - l->src[1]);

      /* 第 0 层是整幅输出，目标矩形已核对过等于输出目标矩形；第 1 层的
       * 目标矩形减去输出目标矩形的左上角。 */
      if (i == 0u) {
         jl->dst.x = 0u;
         jl->dst.y = 0u;
      } else {
         jl->dst.x = (uint32_t)(l->dst[0] - in->target[0]);
         jl->dst.y = (uint32_t)(l->dst[1] - in->target[1]);
      }
      jl->dst.w = (uint32_t)(l->dst[2] - l->dst[0]);
      jl->dst.h = (uint32_t)(l->dst[3] - l->dst[1]);

      jl->rotation = l->rotation;
      jl->hflip = l->hflip;
      jl->vflip = l->vflip;
      jl->cs = l->cs;
      jl->global_alpha = global_alpha_of(l->plane_alpha);
      jl->pixel_alpha = l->pixel_alpha ? 1u : 0u;
   }

   job->out.format = rga3_format_from_dxgi(in->out_dxgi_format);
   job->out.y_addr = in->out_surf.y_addr;
   job->out.c_addr = in->out_surf.c_addr;
   job->out.pitch = in->out_surf.pitch;
   job->out.width = in->out_surf.width;
   job->out.height = in->out_surf.height;

   job->out_rect.x = (uint32_t)in->target[0];
   job->out_rect.y = (uint32_t)in->target[1];
   job->out_rect.w = (uint32_t)tw;
   job->out_rect.h = (uint32_t)th;
   job->out_cs = in->out_cs;
   job->out_alpha = out_alpha;
}

uint32_t
vcore_rga3_route(const struct vcore_rga3_route_in *in,
                 struct vcore_rga3_route_out *out)
{
   uint32_t out_alpha = RGA3_ALPHA_OPAQUE;
   uint32_t stream = 0u;
   uint32_t value = 0u;
   uint32_t format;

   if (!in || !out)
      return VCORE_RGA3_ROUTE_SWITCH;

   memset(out, 0, sizeof(*out));
   out->reason = VCORE_RGA3_ROUTE_OK;
   out->stream = VCORE_RGA3_ROUTE_STREAM_OUTPUT;

   /* 1. 环境。 */
   if (!in->allowed)
      return reject(out, VCORE_RGA3_ROUTE_SWITCH, VCORE_RGA3_ROUTE_STREAM_OUTPUT,
                    "allowed", 0u);
   if (!in->node)
      return reject(out, VCORE_RGA3_ROUTE_NO_NODE, VCORE_RGA3_ROUTE_STREAM_OUTPUT,
                    "node", 0u);
   if (in->disabled)
      return reject(out, VCORE_RGA3_ROUTE_DISABLED, VCORE_RGA3_ROUTE_STREAM_OUTPUT,
                    "disabled", 1u);

   /* 2. 层数。 */
   if (in->layer_count == 0u)
      return reject(out, VCORE_RGA3_ROUTE_NO_LAYER, VCORE_RGA3_ROUTE_STREAM_OUTPUT,
                    "layer_count", 0u);
   if (in->layer_count > 2u)
      return reject(out, VCORE_RGA3_ROUTE_LAYERS, VCORE_RGA3_ROUTE_STREAM_OUTPUT,
                    "layer_count", in->layer_count);

   /* 3. 输出。 */
   format = rga3_format_from_dxgi(in->out_dxgi_format);
   if (format == RGA3_FMT_NONE || format == RGA3_FMT_YUY2)
      return reject(out, VCORE_RGA3_ROUTE_OUT_FORMAT,
                    VCORE_RGA3_ROUTE_STREAM_OUTPUT, "output.format",
                    in->out_dxgi_format);
   value = surface_problem(&in->out_surf, format);
   if (value)
      return reject(out, VCORE_RGA3_ROUTE_OUT_SURFACE,
                    VCORE_RGA3_ROUTE_STREAM_OUTPUT, "output.surface", value);
   if (in->out_cs >= VCORE_RGA3_CS_NONE)
      return reject(out, VCORE_RGA3_ROUTE_CS, VCORE_RGA3_ROUTE_STREAM_OUTPUT,
                    "output.cs", in->out_cs);

   /* 4. 背景：第 0 层的目标矩形与输出目标矩形的关系。 */
   {
      const struct vcore_rga3_route_layer *l0 = &in->layer[0];

      value = outside_bits(l0->dst, in->target);
      if (value)
         return reject(out, VCORE_RGA3_ROUTE_CLIP, l0->index, "layer.dst",
                       value);
      value = edge_bits(l0->dst, in->target);
      if (value)
         return reject(out, VCORE_RGA3_ROUTE_BACKGROUND, l0->index,
                       "layer.dst", value);
   }

   /* 5. 每一层。 */
   for (uint32_t i = 0; i < in->layer_count; i++) {
      const struct vcore_rga3_route_layer *l = &in->layer[i];

      if (!l->progressive)
         return reject(out, VCORE_RGA3_ROUTE_DEINTERLACE, l->index,
                       "layer.progressive", 0u);
      if (l->filters)
         return reject(out, VCORE_RGA3_ROUTE_FILTER, l->index, "layer.filters",
                       l->filters);
      if (l->transfer)
         return reject(out, VCORE_RGA3_ROUTE_TRANSFER, l->index,
                       "layer.transfer", 1u);
      if (l->primaries_differ)
         return reject(out, VCORE_RGA3_ROUTE_PRIMARIES, l->index,
                       "layer.primaries", 1u);
      format = rga3_format_from_dxgi(l->dxgi_format);
      if (format == RGA3_FMT_NONE)
         return reject(out, VCORE_RGA3_ROUTE_IN_FORMAT, l->index,
                       "layer.format", l->dxgi_format);
      value = surface_problem(&l->surf, format);
      if (value)
         return reject(out, VCORE_RGA3_ROUTE_IN_SURFACE, l->index,
                       "layer.surface", value);
      if (i == 0u) {
         if (!(l->plane_alpha >= 1.0f))
            return reject(out, VCORE_RGA3_ROUTE_BLEND, l->index,
                          "layer.alpha", global_alpha_of(l->plane_alpha));
         if (l->pixel_alpha)
            return reject(out, VCORE_RGA3_ROUTE_BLEND, l->index,
                          "layer.alpha", 1u);
      }
      if (l->cs >= VCORE_RGA3_CS_NONE)
         return reject(out, VCORE_RGA3_ROUTE_CS, l->index, "layer.cs", l->cs);
   }

   /* 6. alpha 填充。 */
   {
      uint32_t reason = resolve_alpha(in, &out_alpha, &stream, &value);

      if (reason)
         return reject(out, reason, stream,
                       stream == in->alpha_stream &&
                             in->alpha_fill == VCORE_RGA3_ROUTE_ALPHA_SOURCE_STREAM
                          ? "alpha_stream"
                          : "alpha_fill",
                       value);
   }

   /* 7. 换算，8. 交库。 */
   build_job(in, out_alpha, &out->job);
   {
      struct rga3_reject why;
      uint32_t reason;

      memset(&why, 0, sizeof(why));
      reason = rga3_check(&out->job, &why);
      if (reason != RGA3_OK) {
         out->reason = VCORE_RGA3_ROUTE_LIB;
         out->lib_reason = reason;
         out->stream = lib_stream_of(in, why.field);
         out->field = why.field;
         out->value = why.value;
         return out->reason;
      }
   }

   out->reason = VCORE_RGA3_ROUTE_OK;
   out->stream = VCORE_RGA3_ROUTE_STREAM_OUTPUT;
   out->field = NULL;
   out->value = 0u;
   return VCORE_RGA3_ROUTE_OK;
}

const char *
vcore_rga3_route_text(uint32_t reason)
{
   switch (reason) {
   case VCORE_RGA3_ROUTE_OK:          return "ok";
   case VCORE_RGA3_ROUTE_SWITCH:      return "switch";
   case VCORE_RGA3_ROUTE_NO_NODE:     return "no-node";
   case VCORE_RGA3_ROUTE_DISABLED:    return "disabled";
   case VCORE_RGA3_ROUTE_NO_LAYER:    return "no-layer";
   case VCORE_RGA3_ROUTE_LAYERS:      return "layers";
   case VCORE_RGA3_ROUTE_OUT_FORMAT:  return "out-format";
   case VCORE_RGA3_ROUTE_OUT_SURFACE: return "out-surface";
   case VCORE_RGA3_ROUTE_CS:          return "cs";
   case VCORE_RGA3_ROUTE_CLIP:        return "clip";
   case VCORE_RGA3_ROUTE_BACKGROUND:  return "background";
   case VCORE_RGA3_ROUTE_DEINTERLACE: return "deinterlace";
   case VCORE_RGA3_ROUTE_FILTER:      return "filter";
   case VCORE_RGA3_ROUTE_TRANSFER:    return "transfer";
   case VCORE_RGA3_ROUTE_PRIMARIES:   return "primaries";
   case VCORE_RGA3_ROUTE_IN_FORMAT:   return "in-format";
   case VCORE_RGA3_ROUTE_IN_SURFACE:  return "in-surface";
   case VCORE_RGA3_ROUTE_BLEND:       return "blend";
   case VCORE_RGA3_ROUTE_ALPHA_FILL:  return "alpha-fill";
   case VCORE_RGA3_ROUTE_LIB:         return "lib";
   default:                           return "unknown";
   }
}
