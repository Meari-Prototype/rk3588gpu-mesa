/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D12-SHR-RES

/* WDDM 共享分配在两个前端共用的布局函数、布局事实与"能否按布局打开"的核对，
 * 接口与属性取值见同名头文件。 */

#include "pan_wddm_shared_layout.h"

#include <inttypes.h>

#include "pan_afbc.h"
#include "pan_format.h"
#include "pan_image.h"
#include "pan_mod.h"

#include "kmod/pan_wddm_shared_desc.h"

#include "util/log.h"
#include "util/u_math.h"

/* 每种拒绝原因各自限频：前 8 次与之后每 1000 次写一行，与 pan_resource.c 的拒绝
 * 行同口径。同一原因反复出现时不把日志占满。 */
static bool
pan_wddm_shared_layout_note(unsigned *count)
{
   const unsigned n = ++*count;

   return n <= 8 || (n % 1000) == 0;
}

/* 后端架构号必须在 pan_mod.c 的处理表里有对应的一份。别的值会落到那张表的
 * UNREACHABLE 上，进未定义行为，所以在调它之前先拒。 */
static bool
pan_wddm_shared_layout_arch_supported(unsigned arch)
{
   switch (arch) {
   case 4:
   case 5:
   case 6:
   case 7:
   case 9:
   case 10:
   case 12:
   case 13:
      return true;
   default:
      return false;
   }
}

bool
pan_wddm_shared_layout(unsigned arch, enum pipe_format format,
                       enum mali_texture_dimension dim, unsigned width,
                       unsigned height, unsigned depth_or_layers,
                       unsigned mip_levels, uint64_t modifier,
                       uint32_t explicit_row_pitch,
                       struct pan_image_layout *out)
{
   static unsigned out_count, arch_count, format_count, size_count;
   static unsigned mip_count, modifier_count, pair_count, layout_count;

   if (!out) {
      if (pan_wddm_shared_layout_note(&out_count))
         mesa_loge("pan_wddm_shared_layout: no output parameter");
      return false;
   }

   if (!pan_wddm_shared_layout_arch_supported(arch)) {
      if (pan_wddm_shared_layout_note(&arch_count))
         mesa_loge("pan_wddm_shared_layout: arch %u has no layout handler",
                   arch);
      return false;
   }

   /* 格式号越界时 util_format 的几个查询会断言，先拒。 */
   if (format >= PIPE_FORMAT_COUNT) {
      if (pan_wddm_shared_layout_note(&format_count))
         mesa_loge("pan_wddm_shared_layout: format %u is out of range",
                   (unsigned)format);
      return false;
   }

   if (!width || !height || !depth_or_layers) {
      if (pan_wddm_shared_layout_note(&size_count))
         mesa_loge("pan_wddm_shared_layout: extent %ux%u depth_or_layers %u "
                   "has a zero field",
                   width, height, depth_or_layers);
      return false;
   }

   /* 级数越界时布局结构装不下，且在 pan_image_layout_init 之前拒掉比让它断言好。 */
   if (!mip_levels || mip_levels > MAX_MIP_LEVELS) {
      if (pan_wddm_shared_layout_note(&mip_count))
         mesa_loge("pan_wddm_shared_layout: mip_levels %u is not in 1..%u",
                   mip_levels, MAX_MIP_LEVELS);
      return false;
   }

   /* 修饰符只收可共享布局表里的三种（描述块核对与两个创建方查同一张表）。AFBC
    * 其它变体、AFRC 与 MTK 平铺一律拒。 */
   const struct pan_wddm_shared_mod_row *mod_row =
      pan_wddm_shared_mod_find(modifier);

   if (!mod_row) {
      if (pan_wddm_shared_layout_note(&modifier_count))
         mesa_loge("pan_wddm_shared_layout: modifier 0x%016" PRIx64 " is not "
                   "in the shareable layout table",
                   modifier);
      return false;
   }

   const bool is_afbc = mod_row->layout_class == PAN_WDDM_SHARED_LAYOUT_AFBC;

   /* 格式与修饰符不配：AFBC 只压它有内部格式的格式，线性与交错不收只供 AFBC 的
    * 打包 YUV 格式。这一条在 pan_image_layout_init 之前拒，避免落到按块压缩算的
    * 分支上。 */
   const bool pair_ok =
      is_afbc ? pan_afbc_supports_format(arch, format)
              : pan_u_tiled_or_linear_supports_format(format);

   if (!pair_ok) {
      if (pan_wddm_shared_layout_note(&pair_count))
         mesa_loge("pan_wddm_shared_layout: modifier 0x%016" PRIx64
                   " does not fit format %s",
                   modifier, util_format_name(format));
      return false;
   }

   const struct pan_mod_handler *mod_handler =
      pan_mod_get_handler(arch, modifier);

   if (!mod_handler) {
      if (pan_wddm_shared_layout_note(&modifier_count))
         mesa_loge("pan_wddm_shared_layout: no handler for modifier "
                   "0x%016" PRIx64,
                   modifier);
      return false;
   }

   const bool is_3d = dim == MALI_TEXTURE_DIMENSION_3D;
   struct pan_image_props props = {
      .modifier = modifier,
      .format = format,
      .extent_px = {
         .width = width,
         .height = height,
         .depth = is_3d ? depth_or_layers : 1,
      },
      .nr_samples = 1,
      .dim = dim,
      .nr_slices = mip_levels,
      .array_size = is_3d ? 1 : depth_or_layers,
      .crc = false,
   };

   /* 显式行距只对单级、单层、二维生效（pan_image_layout_init 的显式布局前提）。
    * 其余情况忽略它，走隐式布局。 */
   const bool use_explicit =
      explicit_row_pitch != 0 && mip_levels == 1 && props.array_size == 1 &&
      props.extent_px.depth == 1 && dim == MALI_TEXTURE_DIMENSION_2D;
   struct pan_image_layout_constraints constraints = {
      .wsi_row_pitch_B = use_explicit ? explicit_row_pitch : 0,
      /* 显式行距按调用方给的值落位，AFBC 不满足时拒绝，不按宽度重算。 */
      .strict = use_explicit,
   };

   struct pan_image_plane plane = { 0 };
   struct pan_image image = {
      .props = props,
      .mod_handler = mod_handler,
      .planes = { &plane },
   };

   if (!pan_image_layout_init(arch, &image, 0,
                              use_explicit ? &constraints : NULL)) {
      if (pan_wddm_shared_layout_note(&layout_count))
         mesa_loge("pan_wddm_shared_layout: layout init failed: %s %ux%u "
                   "layers %u depth %u mips %u modifier 0x%016" PRIx64
                   " row pitch %u",
                   util_format_name(format), width, height, props.array_size,
                   props.extent_px.depth, mip_levels, modifier,
                   explicit_row_pitch);
      return false;
   }

   *out = plane.layout;
   return true;
}

enum pipe_format
pan_wddm_shared_layout_plane_format(enum pipe_format format, uint64_t modifier,
                                    unsigned plane_count, unsigned plane)
{
   if (plane_count == 1)
      return plane == 0 ? format : PIPE_FORMAT_NONE;
   if (plane_count != 2 || plane >= 2 || drm_is_afbc(modifier))
      return PIPE_FORMAT_NONE;

   switch (format) {
   case PIPE_FORMAT_Z24_UNORM_S8_UINT:
      return plane == 0 ? PIPE_FORMAT_Z24X8_UNORM : PIPE_FORMAT_S8_UINT;
   case PIPE_FORMAT_Z32_FLOAT_S8X24_UINT:
      return plane == 0 ? PIPE_FORMAT_Z32_FLOAT : PIPE_FORMAT_S8_UINT;
   default:
      return PIPE_FORMAT_NONE;
   }
}

uint32_t
pan_wddm_shared_wsi_row_pitch(unsigned arch, enum pipe_format format,
                              uint64_t modifier,
                              const struct pan_image_layout *layout,
                              unsigned mip_level)
{
   static unsigned layout_count, arch_count, format_count, mip_count;
   static unsigned modifier_count, handler_count, pitch_count;

   if (!layout) {
      if (pan_wddm_shared_layout_note(&layout_count))
         mesa_loge("pan_wddm_shared_wsi_row_pitch: no layout");
      return 0;
   }

   if (!pan_wddm_shared_layout_arch_supported(arch)) {
      if (pan_wddm_shared_layout_note(&arch_count))
         mesa_loge("pan_wddm_shared_wsi_row_pitch: arch %u has no layout "
                   "handler",
                   arch);
      return 0;
   }

   if (format >= PIPE_FORMAT_COUNT) {
      if (pan_wddm_shared_layout_note(&format_count))
         mesa_loge("pan_wddm_shared_wsi_row_pitch: format %u is out of range",
                   (unsigned)format);
      return 0;
   }

   if (mip_level >= MAX_MIP_LEVELS) {
      if (pan_wddm_shared_layout_note(&mip_count))
         mesa_loge("pan_wddm_shared_wsi_row_pitch: mip level %u is not below "
                   "%u",
                   mip_level, MAX_MIP_LEVELS);
      return 0;
   }

   /* 表外的修饰符不写进描述块，也就没有描述块口径的行距。 */
   if (!pan_wddm_shared_mod_find(modifier)) {
      if (pan_wddm_shared_layout_note(&modifier_count))
         mesa_loge("pan_wddm_shared_wsi_row_pitch: modifier 0x%016" PRIx64
                   " is not in the shareable layout table",
                   modifier);
      return 0;
   }

   const struct pan_mod_handler *mod_handler =
      pan_mod_get_handler(arch, modifier);

   if (!mod_handler || !mod_handler->get_wsi_row_pitch) {
      if (pan_wddm_shared_layout_note(&handler_count))
         mesa_loge("pan_wddm_shared_wsi_row_pitch: no WSI row pitch handler "
                   "for modifier 0x%016" PRIx64,
                   modifier);
      return 0;
   }

   /* 各修饰符的 get_wsi_row_pitch 只读格式、修饰符与平面 0 的布局。 */
   struct pan_image_plane plane = { .layout = *layout };
   struct pan_image image = {
      .props = {
         .modifier = modifier,
         .format = format,
         .nr_slices = mip_level + 1,
      },
      .mod_handler = mod_handler,
      .planes = { &plane },
   };
   const uint32_t pitch = pan_image_get_wsi_row_pitch(&image, 0, mip_level);

   if (!pitch) {
      if (pan_wddm_shared_layout_note(&pitch_count))
         mesa_loge("pan_wddm_shared_wsi_row_pitch: %s modifier 0x%016" PRIx64
                   " mip %u has a zero WSI row pitch",
                   util_format_name(format), modifier, mip_level);
   }
   return pitch;
}

bool
pan_wddm_shared_layout_facts_of(unsigned arch, enum pipe_format plane0_format,
                                uint64_t modifier, unsigned depth_or_layers,
                                unsigned plane_count,
                                const struct pan_image_layout *plane0,
                                const struct pan_image_layout *plane1,
                                struct pan_wddm_shared_layout_facts *out)
{
   if (!out)
      return false;

   *out = (struct pan_wddm_shared_layout_facts){
      .modifier = modifier,
      .plane_count = plane_count,
   };

   if (!plane0 || (plane_count != 1 && plane_count != 2) ||
       (plane_count == 2 && !plane1))
      return false;

   out->slice_pitch = depth_or_layers > 1 ? plane0->array_stride_B : 0;
   out->plane1_offset = plane_count == 2 ? plane0->data_size_B : 0;
   out->image_size =
      plane0->data_size_B + (plane_count == 2 ? plane1->data_size_B : 0);

   /* 表外修饰符没有描述块口径的行距；核对先比修饰符，这里不调行距函数，避免它为
    * 一份注定被拒的布局再写一行"表外"。 */
   if (!pan_wddm_shared_mod_find(modifier))
      return true;

   out->row_pitch =
      pan_wddm_shared_wsi_row_pitch(arch, plane0_format, modifier, plane0, 0);
   return out->row_pitch != 0;
}

bool
pan_wddm_shared_layout_recompute(unsigned arch, enum pipe_format format,
                                 enum mali_texture_dimension dim,
                                 unsigned width, unsigned height,
                                 unsigned depth_or_layers, unsigned mip_levels,
                                 uint64_t modifier, unsigned plane_count,
                                 uint32_t explicit_row_pitch,
                                 struct pan_wddm_shared_layout_facts *out)
{
   struct pan_image_layout planes[2];
   enum pipe_format plane_format[2] = { PIPE_FORMAT_NONE, PIPE_FORMAT_NONE };

   if (!out)
      return false;

   *out = (struct pan_wddm_shared_layout_facts){
      .modifier = modifier,
      .plane_count = plane_count,
   };

   if (plane_count != 1 && plane_count != 2)
      return false;

   for (unsigned p = 0; p < plane_count; p++) {
      plane_format[p] =
         pan_wddm_shared_layout_plane_format(format, modifier, plane_count, p);
      if (plane_format[p] == PIPE_FORMAT_NONE)
         return false;
      /* 平面 1 只走隐式布局：PanVK 只给平面 0 交显式行距。 */
      if (!pan_wddm_shared_layout(arch, plane_format[p], dim, width, height,
                                  depth_or_layers, mip_levels, modifier,
                                  p == 0 ? explicit_row_pitch : 0, &planes[p]))
         return false;
   }

   if (!pan_wddm_shared_layout_facts_of(arch, plane_format[0], modifier,
                                        depth_or_layers, plane_count, &planes[0],
                                        plane_count == 2 ? &planes[1] : NULL,
                                        out)) {
      *out = (struct pan_wddm_shared_layout_facts){
         .modifier = modifier,
         .plane_count = plane_count,
      };
      return false;
   }
   return true;
}

/* 记第一处差异并回假。diff 可以为空。 */
static bool
pan_wddm_shared_diff_set(struct pan_wddm_shared_diff *diff,
                         enum pan_wddm_shared_diff_item item, const char *field,
                         uint64_t recorded, uint64_t local, const char *reason)
{
   if (diff) {
      diff->item = item;
      diff->field = field;
      diff->recorded = recorded;
      diff->local = local;
      diff->reason = reason;
   }
   return false;
}

static void
pan_wddm_shared_diff_clear(struct pan_wddm_shared_diff *diff)
{
   if (diff)
      *diff = (struct pan_wddm_shared_diff){ .item = PAN_WDDM_SHARED_DIFF_NONE };
}

bool
pan_wddm_shared_layout_check(const struct pan_wddm_shared_desc *desc,
                             const struct pan_wddm_shared_layout_facts *facts,
                             struct pan_wddm_shared_diff *diff)
{
   pan_wddm_shared_diff_clear(diff);

   if (!desc || !facts)
      return pan_wddm_shared_diff_set(diff, PAN_WDDM_SHARED_DIFF_LAYOUT_CLASS,
                                      "description block", 0, 0,
                                      "no description block or no layout facts "
                                      "were given");

   if (desc->layout_class == PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR)
      return pan_wddm_shared_diff_set(
         diff, PAN_WDDM_SHARED_DIFF_LAYOUT_CLASS, "layout_class",
         desc->layout_class, desc->layout_class,
         "a video layout is placed from the recorded values and is not "
         "recomputed by the shared layout function");

   if (!pan_wddm_shared_mod_find(desc->modifier))
      return pan_wddm_shared_diff_set(diff, PAN_WDDM_SHARED_DIFF_MODIFIER,
                                      "modifier", desc->modifier,
                                      facts->modifier,
                                      "is not in the shareable layout table");

   if (facts->modifier != desc->modifier)
      return pan_wddm_shared_diff_set(
         diff, PAN_WDDM_SHARED_DIFF_MODIFIER, "modifier", desc->modifier,
         facts->modifier,
         "differs from the modifier of the layout this process uses");

   if (facts->plane_count != desc->plane_count)
      return pan_wddm_shared_diff_set(
         diff, PAN_WDDM_SHARED_DIFF_PLANE_COUNT, "plane_count",
         desc->plane_count, facts->plane_count,
         "differs from the plane count of the layout this process uses");

   if (facts->row_pitch != desc->row_pitch)
      return pan_wddm_shared_diff_set(
         diff, PAN_WDDM_SHARED_DIFF_ROW_PITCH, "row_pitch", desc->row_pitch,
         facts->row_pitch,
         "differs from the mip 0 WSI row pitch of the layout this process uses");

   if (facts->slice_pitch != desc->slice_pitch)
      return pan_wddm_shared_diff_set(
         diff, PAN_WDDM_SHARED_DIFF_SLICE_PITCH, "slice_pitch",
         desc->slice_pitch, facts->slice_pitch,
         "differs from the layer pitch of the layout this process uses");

   if (facts->plane1_offset != desc->plane1_offset)
      return pan_wddm_shared_diff_set(
         diff, PAN_WDDM_SHARED_DIFF_PLANE1_OFFSET, "plane1_offset",
         desc->plane1_offset, facts->plane1_offset,
         "differs from the plane 1 start of the layout this process uses");

   if (ALIGN_POT(facts->image_size, 4096) != ALIGN_POT(desc->image_size, 4096))
      return pan_wddm_shared_diff_set(
         diff, PAN_WDDM_SHARED_DIFF_IMAGE_SIZE, "image_size", desc->image_size,
         facts->image_size,
         "differs from the size of the layout this process uses (both "
         "rounded up to 4 KiB)");

   return true;
}

bool
pan_wddm_shared_layout_check_head(uint64_t head_modifier, uint64_t head_pitch,
                                  uint64_t alloc_size,
                                  const struct pan_wddm_shared_layout_facts *facts,
                                  struct pan_wddm_shared_diff *diff)
{
   pan_wddm_shared_diff_clear(diff);

   if (!facts)
      return pan_wddm_shared_diff_set(diff, PAN_WDDM_SHARED_DIFF_LAYOUT_CLASS,
                                      "RKG_SURF_PRIV", 0, 0,
                                      "no layout facts were given");

   if (facts->modifier != head_modifier)
      return pan_wddm_shared_diff_set(
         diff, PAN_WDDM_SHARED_DIFF_MODIFIER, "Modifier", head_modifier,
         facts->modifier,
         "differs from the modifier of the layout this process uses");

   if (facts->row_pitch != head_pitch)
      return pan_wddm_shared_diff_set(
         diff, PAN_WDDM_SHARED_DIFF_ROW_PITCH, "Pitch", head_pitch,
         facts->row_pitch,
         "differs from the mip 0 WSI row pitch of the layout this process uses");

   if (facts->image_size > alloc_size)
      return pan_wddm_shared_diff_set(
         diff, PAN_WDDM_SHARED_DIFF_IMAGE_SIZE, "Size", alloc_size,
         facts->image_size,
         "the layout this process uses is larger than the shared allocation");

   return true;
}

const char *
pan_wddm_shared_layout_compare(const struct pan_image_layout *built,
                               const struct pan_image_layout *shared,
                               unsigned nr_slices, uint64_t modifier,
                               unsigned *level, uint64_t *built_value,
                               uint64_t *shared_value)
{
   const bool afbc = drm_is_afbc(modifier);
   unsigned l = 0;
   uint64_t a = 0;
   uint64_t b = 0;
   const char *what = NULL;

   if (!built || !shared || nr_slices == 0 || nr_slices > MAX_MIP_LEVELS) {
      what = "layout";
      goto out;
   }

   if (built->data_size_B != shared->data_size_B) {
      what = "data size";
      a = built->data_size_B;
      b = shared->data_size_B;
      goto out;
   }
   if (built->array_stride_B != shared->array_stride_B) {
      what = "layer pitch";
      a = built->array_stride_B;
      b = shared->array_stride_B;
      goto out;
   }

   for (l = 0; l < nr_slices; l++) {
      const struct pan_image_slice_layout *x = &built->slices[l];
      const struct pan_image_slice_layout *y = &shared->slices[l];

      a = x->offset_B - built->slices[0].offset_B;
      b = y->offset_B - shared->slices[0].offset_B;
      if (a != b) {
         what = "mip offset";
         goto out;
      }
      if (x->size_B != y->size_B) {
         what = "mip size";
         a = x->size_B;
         b = y->size_B;
         goto out;
      }
      a = afbc ? x->afbc.header.row_stride_B : x->tiled_or_linear.row_stride_B;
      b = afbc ? y->afbc.header.row_stride_B : y->tiled_or_linear.row_stride_B;
      if (a != b) {
         what = "row pitch";
         goto out;
      }
      a = afbc ? x->afbc.surface_stride_B : x->tiled_or_linear.surface_stride_B;
      b = afbc ? y->afbc.surface_stride_B : y->tiled_or_linear.surface_stride_B;
      if (a != b) {
         what = "slice stride";
         goto out;
      }
   }
   return NULL;

out:
   if (level)
      *level = l;
   if (built_value)
      *built_value = a;
   if (shared_value)
      *shared_value = b;
   return what;
}
