/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-GSH-COMP、D12-GTS-SO
 *
 * 按 D3D12 前端交来的流输出表在 NIR 上建 nir_xfb_info（模块文档
 * rk3588gpu-win/docs/d3d12/gs-tess-so/stream-output/）。表的一项已经由前端换好槽号与分量：前端按
 * DDI 交来的寄存器与掩码、源阶段的输出签名算出"缓冲、字节偏移、流号、目标、位置号
 * 或系统值下标、第一个分量、分量个数"。本文件只做与 NIR 有关的四件事：
 *
 *   1. 核对表与 NIR 一致：裁剪与剔除距离的个数等于 NIR 声明的两个数组大小，普通
 *      输出的位置号落在通用槽里，标量系统值的分量个数为 1，表项的字段在 NIR 的
 *      范围内。
 *   2. 丢掉引用源阶段未写的输出的项，并写一行原因。D3D 规定未写的输出取值未定义，
 *      缓冲里这几个字节保持原值，因此只丢项、不失败。
 *   3. 按（缓冲，字节偏移）排序后填 nir_xfb_info：每项的分量掩码与分量起点、写到的
 *      缓冲与流、字节步长、缓冲的 varying 个数与缓冲到流的对应。
 *   4. 置 info.has_transform_feedback_varyings：PanVK 的编译按它走流输出的降低
 *      （pan_shader.c 的 nir_io_add_intrinsic_xfb_info 与 pan_nir_lower_xfb），
 *      顶点段也按它多编一份软件变体。
 *
 * 不走翻译库的流输出回调：回调只按语义名工作，而运行时交来的 DXIL 程序从程序头
 * 开始、不带签名部件（理由见模块文档，转接在前端的规则头）。裁剪与剔除距离按合并
 * 数组换槽：vk_spirv_to_nir 把两个数组并成 CLIP_DIST0 起的紧凑数组，PanVK 降低时再
 * 搬回 CULL_DIST0 并同时改流输出表里剔除距离的位置（panvk_clip_cull.c 的
 * restore_merged_cull_xfb），所以这里按合并下标填，跨槽的一项拆成两项。
 *
 * info.outputs_written 在 vk_spirv_to_nir 之后还没有收集（PanVK 在降低末尾才调
 * nir_shader_gather_info），本文件在核对之前先收集一次：丢项判定要用它，而它在降低
 * 之前与之后是同一组写出。裁剪与剔除距离的项也按槽判：vk_spirv_to_nir 把两个数组并
 * 成一个从 CLIP_DIST0 起的紧凑数组，下标 4 起的元素就落在 CLIP_DIST1 槽上。
 *
 * 没有流输出表（参数为空）时调用方不调本函数：那条路径逐条不变。
 *
 * 本文件只被 D3D12 驱动编译（src/panfrost/d3d12/meson.build 的同一份静态库，带
 * -DPAN_ARCH=10），不参与 Vulkan 驱动的编译单元，因此不加 PAN_WDDM 条件编译。
 */

#include <stdlib.h>
#include <string.h>

#include "util/macros.h"
#include "util/u_atomic.h"

#include "util/log.h"

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_xfb_info.h"

#include "panvk_d3d12.h"

/* 本头不引 nir 的内部头（前端也用这个头），四个上限与 nir_xfb_info.h 的取值在这里
 * 钉住。D3D12 每条流最多 128 个分量（D3D12_SO_OUTPUT_COMPONENT_COUNT），一项至少占
 * 一个分量。 */
_Static_assert(PANVK_D3D12_XFB_MAX_BUFFERS == NIR_MAX_XFB_BUFFERS,
               "the D3D12 stream output buffer count is NIR_MAX_XFB_BUFFERS");
_Static_assert(PANVK_D3D12_XFB_MAX_STREAMS == NIR_MAX_XFB_STREAMS,
               "the D3D12 stream output stream count is NIR_MAX_XFB_STREAMS");
_Static_assert(PANVK_D3D12_XFB_MAX_ITEMS ==
                  PANVK_D3D12_XFB_MAX_STREAMS * 128u,
               "four streams of 128 components hold 512 plan items");

/* 裁剪与剔除距离合起来最多占两个槽（八个分量）。 */
#define PANVK_D3D12_XFB_MAX_DISTANCES 8u

/* 拒绝与失败的原因：同一种原因只写第一次，之后只计数（与"着色器""图形着色器"两节
 * 相同）。 */
enum panvk_d3d12_xfb_log_reason {
   PANVK_D3D12_XFB_LOG_PARAMS,
   PANVK_D3D12_XFB_LOG_PRESENT,
   PANVK_D3D12_XFB_LOG_COUNT_MISMATCH,
   PANVK_D3D12_XFB_LOG_ITEM,
   PANVK_D3D12_XFB_LOG_LOCATION,
   PANVK_D3D12_XFB_LOG_SCALAR,
   PANVK_D3D12_XFB_LOG_DROPPED,
   PANVK_D3D12_XFB_LOG_ALLOC,
   PANVK_D3D12_XFB_LOG_REASONS,
};

static uint32_t panvk_d3d12_xfb_log_counts[PANVK_D3D12_XFB_LOG_REASONS];

static uint32_t
panvk_d3d12_xfb_log_once(enum panvk_d3d12_xfb_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_xfb_log_counts[reason]) == 1;
}

/* 表里的一项在 NIR 里换成的输出：槽、分量起点与掩码、字节偏移，以及它写进哪条流。
 * 一项跨合并数组的槽边界时拆成两项。排好序之后才填进 nir_xfb_info。 */
struct panvk_d3d12_xfb_output {
   nir_xfb_output_info info;
   uint8_t stream;
};

/* 按（缓冲，字节偏移）排序；同一位置的两项按槽号与分量起点定序，输出与调用次序
 * 无关。 */
static int
panvk_d3d12_xfb_compare(const void *_a, const void *_b)
{
   const struct panvk_d3d12_xfb_output *a = _a;
   const struct panvk_d3d12_xfb_output *b = _b;

   if (a->info.buffer != b->info.buffer)
      return (int)a->info.buffer - (int)b->info.buffer;
   if (a->info.offset != b->info.offset)
      return a->info.offset < b->info.offset ? -1 : 1;
   if (a->info.location != b->info.location)
      return (int)a->info.location - (int)b->info.location;
   return (int)a->info.component_offset - (int)b->info.component_offset;
}

/* 标量系统值（层号、视口号、图元号）的目标名，只用于原因行。 */
static const char *
panvk_d3d12_xfb_scalar_name(enum panvk_d3d12_xfb_target target)
{
   switch (target) {
   case PANVK_D3D12_XFB_TARGET_LAYER:
      return "layer";
   case PANVK_D3D12_XFB_TARGET_VIEWPORT:
      return "viewport index";
   case PANVK_D3D12_XFB_TARGET_PRIMITIVE_ID:
      return "primitive id";
   default:
      return "non-scalar";
   }
}

bool
panvk_d3d12_xfb_apply(struct nir_shader *nir,
                      const struct panvk_d3d12_xfb_plan *plan,
                      unsigned *out_item_count)
{
   struct panvk_d3d12_xfb_output *outputs;
   nir_xfb_info *xfb;
   unsigned count = 0, dropped = 0, first_dropped = 0;
   unsigned i;

   if (out_item_count == NULL) {
      if (panvk_d3d12_xfb_log_once(PANVK_D3D12_XFB_LOG_PARAMS))
         mesa_loge("panvk_d3d12: stream output rejected: the item count output "
                   "is NULL, the plan (%u item(s)) is not applied",
                   plan != NULL ? plan->count : 0);
      return false;
   }
   *out_item_count = 0;

   /* 表为空或项数为 0：这条管线没有流输出，什么也不做。 */
   if (plan == NULL || plan->count == 0)
      return true;

   if (nir == NULL ||
       (nir->info.stage != MESA_SHADER_VERTEX &&
        nir->info.stage != MESA_SHADER_TESS_EVAL &&
        nir->info.stage != MESA_SHADER_GEOMETRY)) {
      if (panvk_d3d12_xfb_log_once(PANVK_D3D12_XFB_LOG_PARAMS))
         mesa_loge("panvk_d3d12: stream output rejected: the shader is %s, the "
                   "plan has %u item(s); stream output is applied to a vertex, a "
                   "tessellation evaluation or a geometry shader",
                   nir != NULL
                      ? _mesa_shader_stage_to_string(nir->info.stage)
                      : "absent",
                   plan->count);
      return false;
   }

   /* 翻译库不写流输出装饰：NIR 已带流输出信息时两边的来源冲突，不覆盖。 */
   if (nir->xfb_info != NULL) {
      if (panvk_d3d12_xfb_log_once(PANVK_D3D12_XFB_LOG_PRESENT))
         mesa_loge("panvk_d3d12: stream output rejected: the %s shader already "
                   "carries transform feedback information (%u output(s)) while "
                   "the plan has %u item(s); the translation library is not "
                   "expected to write stream output decorations",
                   _mesa_shader_stage_to_string(nir->info.stage),
                   nir->xfb_info->output_count, plan->count);
      return false;
   }

   /* 丢项判定要用 outputs_written：先按当前 NIR 收集一次（见文件头）。 */
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

   /* 裁剪与剔除距离的个数：表里的下标是按源阶段声明的次序编的，NIR 的两个数组大小
    * 与之不同时表与 NIR 不是同一份声明，不猜。 */
   if ((plan->clip_count != 0 || plan->cull_count != 0) &&
       (plan->clip_count != nir->info.clip_distance_array_size ||
        plan->cull_count != nir->info.cull_distance_array_size)) {
      if (panvk_d3d12_xfb_log_once(PANVK_D3D12_XFB_LOG_COUNT_MISMATCH))
         mesa_loge("panvk_d3d12: stream output rejected: the plan captures %u "
                   "clip and %u cull distances, the %s shader declares %u and "
                   "%u; the plan and the shader do not come from the same stage "
                   "signature",
                   plan->clip_count, plan->cull_count,
                   _mesa_shader_stage_to_string(nir->info.stage),
                   nir->info.clip_distance_array_size,
                   nir->info.cull_distance_array_size);
      return false;
   }

   /* 一项最多拆成两项（四个分量跨一个槽边界），按项数留两倍。 */
   outputs = rzalloc_array(nir, struct panvk_d3d12_xfb_output, plan->count * 2);
   if (outputs == NULL) {
      if (panvk_d3d12_xfb_log_once(PANVK_D3D12_XFB_LOG_ALLOC))
         mesa_loge("panvk_d3d12: stream output rejected: unable to allocate "
                   "space for %u stream output item(s) on the %s shader",
                   plan->count, _mesa_shader_stage_to_string(nir->info.stage));
      return false;
   }

   for (i = 0; i < plan->count; i++) {
      const struct panvk_d3d12_xfb_item *item = &plan->items[i];
      const bool is_distance =
         item->target == PANVK_D3D12_XFB_TARGET_CLIP_DISTANCE ||
         item->target == PANVK_D3D12_XFB_TARGET_CULL_DISTANCE;
      struct panvk_d3d12_xfb_output parts[2];
      unsigned parts_count = 0;
      unsigned location = 0;

      /* 表项的字段超出 NIR 的容量：前端校验过的表到不了这里，仍不越界。 */
      if (item->buffer >= NIR_MAX_XFB_BUFFERS ||
          item->stream >= NIR_MAX_XFB_STREAMS || item->count == 0 ||
          item->count > 4 || item->first_component >= 4 ||
          item->first_component + item->count > 4 ||
          item->offset + 4u * (item->count - 1u) > 0xFFFFu ||
          plan->strides[item->buffer] > 0xFFFFu ||
          (is_distance &&
           item->index + item->count > PANVK_D3D12_XFB_MAX_DISTANCES)) {
         if (panvk_d3d12_xfb_log_once(PANVK_D3D12_XFB_LOG_ITEM))
            mesa_loge("panvk_d3d12: stream output rejected: item %u of the plan "
                      "is outside the NIR limits (buffer %u, stream %u, offset "
                      "%u, target %u, index %u, first component %u, count %u, "
                      "stride %u); at most %u buffers, %u streams and %u "
                      "distances are accepted",
                      i, item->buffer, item->stream, item->offset,
                      (unsigned)item->target, item->index, item->first_component,
                      item->count, plan->strides[item->buffer],
                      (unsigned)NIR_MAX_XFB_BUFFERS,
                      (unsigned)NIR_MAX_XFB_STREAMS,
                      PANVK_D3D12_XFB_MAX_DISTANCES);
         ralloc_free(outputs);
         return false;
      }

      if (is_distance) {
         /* 合并数组的槽：裁剪与剔除从 CLIP_DIST0 起排，剔除接在裁剪之后。一个槽
          * 只放四项，跨边界的项拆成两项（与 nir_shader_gather_xfb_info 相同）。 */
         unsigned c = 0;

         while (c < item->count) {
            const unsigned merged = item->index + c;
            const unsigned slot = merged / 4u;
            unsigned run = 1;
            struct panvk_d3d12_xfb_output *part;

            while (c + run < item->count &&
                   (merged + run) / 4u == slot)
               run++;

            part = &parts[parts_count++];
            part->stream = item->stream;
            part->info.buffer = item->buffer;
            part->info.offset = (uint16_t)(item->offset + 4u * c);
            part->info.location = (uint8_t)(VARYING_SLOT_CLIP_DIST0 + slot);
            part->info.component_offset = (uint8_t)(merged % 4u);
            part->info.component_mask =
               (uint8_t)BITFIELD_RANGE(merged % 4u, run);
            c += run;
         }
      } else {
         if (item->target == PANVK_D3D12_XFB_TARGET_GENERIC) {
            if (item->index >= 32u) {
               if (panvk_d3d12_xfb_log_once(PANVK_D3D12_XFB_LOG_LOCATION))
                  mesa_loge("panvk_d3d12: stream output rejected: item %u of the "
                            "plan captures generic location %u (offset %u, buffer "
                            "%u); a stream output location is 0 to 31",
                            i, item->index, item->offset, item->buffer);
               ralloc_free(outputs);
               return false;
            }
            location = VARYING_SLOT_VAR0 + item->index;
         } else if (item->target == PANVK_D3D12_XFB_TARGET_POSITION) {
            location = VARYING_SLOT_POS;
         } else {
            if (item->count != 1) {
               if (panvk_d3d12_xfb_log_once(PANVK_D3D12_XFB_LOG_SCALAR))
                  mesa_loge("panvk_d3d12: stream output rejected: item %u of the "
                            "plan captures the %s with %u components (offset %u, "
                            "buffer %u); exactly one component is accepted",
                            i, panvk_d3d12_xfb_scalar_name(item->target),
                            item->count, item->offset, item->buffer);
               ralloc_free(outputs);
               return false;
            }
            location = item->target == PANVK_D3D12_XFB_TARGET_LAYER
                          ? VARYING_SLOT_LAYER
                          : item->target == PANVK_D3D12_XFB_TARGET_VIEWPORT
                               ? VARYING_SLOT_VIEWPORT
                               : VARYING_SLOT_PRIMITIVE_ID;
         }

         parts_count = 1;
         parts[0].stream = item->stream;
         parts[0].info.buffer = item->buffer;
         parts[0].info.offset = (uint16_t)item->offset;
         parts[0].info.location = (uint8_t)location;
         parts[0].info.component_offset = item->first_component;
         /* 标量系统值的分量个数已核到 1，RANGE 与单个位相同。 */
         parts[0].info.component_mask =
            (uint8_t)BITFIELD_RANGE(item->first_component, item->count);
      }

      /* 源阶段没有写这一项的槽：丢掉这一项，缓冲里这几个字节保持原值。跨槽拆开的
       * 项按两项一起判，任一项的槽没写就整项丢掉。 */
      {
         bool written = true;
         unsigned j;

         for (j = 0; j < parts_count; j++)
            written = written &&
                      (nir->info.outputs_written &
                       BITFIELD64_BIT(parts[j].info.location)) != 0;

         if (!written) {
            if (dropped == 0)
               first_dropped = i;
            dropped++;
            continue;
         }
      }

      memcpy(&outputs[count], parts, parts_count * sizeof(parts[0]));
      count += parts_count;
   }

   /* 同一原因只写一行：写出被丢掉的项数与第一项的位置。 */
   if (dropped != 0 && panvk_d3d12_xfb_log_once(PANVK_D3D12_XFB_LOG_DROPPED)) {
      const struct panvk_d3d12_xfb_item *item = &plan->items[first_dropped];

      mesa_loge("panvk_d3d12: stream output: %u item(s) of the plan capture "
                "outputs the %s shader does not write and are not captured; the "
                "first is item %u (buffer %u, offset %u, stream %u, target %u); "
                "those bytes in the buffer keep their prior contents",
                dropped, _mesa_shader_stage_to_string(nir->info.stage),
                first_dropped, item->buffer, item->offset, item->stream,
                (unsigned)item->target);
   }

   /* 每一项都引用未写的输出：不挂流输出信息，编译仍然继续。 */
   if (count == 0) {
      ralloc_free(outputs);
      return true;
   }

   qsort(outputs, count, sizeof(outputs[0]), panvk_d3d12_xfb_compare);

   xfb = rzalloc_size(nir, nir_xfb_info_size((uint16_t)count));
   if (xfb == NULL) {
      if (panvk_d3d12_xfb_log_once(PANVK_D3D12_XFB_LOG_ALLOC))
         mesa_loge("panvk_d3d12: stream output rejected: unable to allocate the "
                   "%u-output transform feedback information on the %s shader",
                   count, _mesa_shader_stage_to_string(nir->info.stage));
      ralloc_free(outputs);
      return false;
   }

   for (i = 0; i < count; i++) {
      const struct panvk_d3d12_xfb_output *out = &outputs[i];
      const unsigned buffer = out->info.buffer;

      xfb->outputs[i] = out->info;
      if (!(xfb->buffers_written & BITFIELD_BIT(buffer))) {
         xfb->buffers_written |= (uint8_t)BITFIELD_BIT(buffer);
         xfb->buffer_to_stream[buffer] = out->stream;
         xfb->buffers[buffer].stride = (uint16_t)plan->strides[buffer];
      }
      xfb->buffers[buffer].varying_count++;
      xfb->streams_written |= (uint8_t)BITFIELD_BIT(out->stream);
   }
   xfb->output_count = (uint16_t)count;

   ralloc_free(outputs);

   nir->xfb_info = xfb;
   nir->info.has_transform_feedback_varyings = true;
   *out_item_count = count;
   return true;
}
