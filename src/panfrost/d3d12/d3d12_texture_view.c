/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 纹理对象的视图缓存（模块文档 rk3588gpu-win/docs/d3d12/textures/texture-views/ 的
 * "视图缓存"）。
 *
 * 每个纹理对象内嵌一张视图表。SRV、UAV、RTV、DSV 的入口把换算出的视图参数
 * （d3d12_texture_view_rules.h 的 struct d3d12_texture_view_params）交给本文件：
 * 命中时直接交出缓存的 PanVK 视图与两份 32 字节硬件描述，没有时经设备后端表
 * 的 image_view_create 建出、插入表里再交出。键逐项比较（含 SRV 的最小 LOD：
 * 它写在纹理描述里，最小 LOD 不同就是不同的 PanVK 视图）。
 *
 * 表的锁是每个纹理一把 SRWLOCK：查表、建视图、插入、扩容与拆视图都在锁内做，
 * 同一纹理上的视图建立与销毁串行。两个线程同时第一次取同一个视图时只建一个，
 * 后到的线程读到前一个插入的条目。纹理对象在运行时给的私有内存里，表本身随
 * 对象走，条目数组按需扩容。
 *
 * 失败收尾：后端建视图失败时不写表、不留对象；表扩容失败时把刚建出的视图拆掉
 * 再回。调用方拿到的 *out 在失败时是全零（视图为空、描述全零）。
 *
 * 销毁次序：纹理销毁时先拆全部视图，再拆图像。视图的描述指向图像的平面，图像
 * 拆掉之后视图不可再用（模块文档 texture-views/ 的"所有权与次序"）。
 *
 * 日志：视图建成与命中只在详细开关下写；参数为空、键指向别的资源或图像、后端
 * 缺席、后端失败与扩容失败各写一行原因（对象、字段与取值），同一原因只写第一次。
 *
 * 文档：D12-TEX-TVIEW
 */

#include "d3d12_texture_view.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_descriptor_heap.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"

/* 视图类别的名字，供日志用。 */
static const char *
d3d12_texture_view_class_name(unsigned view_class)
{
   switch (view_class) {
   case D3D12_TEXTURE_VIEW_CLASS_SRV:
      return "srv";
   case D3D12_TEXTURE_VIEW_CLASS_UAV:
      return "uav";
   case D3D12_TEXTURE_VIEW_CLASS_RTV:
      return "rtv";
   case D3D12_TEXTURE_VIEW_CLASS_DSV:
      return "dsv";
   default:
      return "unknown";
   }
}

/* 表里第一个与 key 相等的条目；没有时返回 NULL。调用方持锁。 */
static const struct d3d12_texture_view *
d3d12_texture_view_find(const struct d3d12_texture_view_table *table,
                        const struct d3d12_texture_view_params *key)
{
   unsigned i;

   for (i = 0; i < table->count; i++) {
      if (d3d12_texture_view_params_equal(&table->entries[i].params, key))
         return &table->entries[i];
   }
   return NULL;
}

void
d3d12_texture_view_table_init(struct d3d12_texture_view_table *table,
                              const void *owner, void *image)
{
   if (table == NULL)
      return;

   memset(table, 0, sizeof(*table));
   InitializeSRWLock(&table->lock);
   table->owner = owner;
   table->image = image;
}

void
d3d12_texture_view_table_destroy(struct d3d12_device *dev,
                                 struct d3d12_texture_view_table *table)
{
   unsigned i;

   if (table == NULL) {
      D3D12_LOG_ONCE("null view table",
                     "d3d12_texture_view_table_destroy: invalid argument: "
                     "table is NULL, no view is released");
      return;
   }

   AcquireSRWLockExclusive(&table->lock);
   if (table->count != 0) {
      if (dev == NULL || dev->backend == NULL ||
          dev->backend->image_view_destroy == NULL) {
         /* 这种构建里视图也无法创建来（取视图时后端缺席即拒绝），条目只可能是
          * 外部塞进来的；写原因、不动视图。 */
         D3D12_LOG_ONCE("no image view destroy",
                        "d3d12_texture_view_table_destroy: this build has no "
                        "image view destroy backend, texture %p has %u cached "
                        "view(s), they are not released",
                        table->owner, table->count);
      } else {
         for (i = 0; i < table->count; i++)
            dev->backend->image_view_destroy(dev, table->entries[i].view);
         d3d12_log_verbose("d3d12_texture_view_table_destroy: texture %p: "
                           "%u view(s) destroyed before the image",
                           table->owner, table->count);
      }
   }
   free(table->entries);
   ReleaseSRWLockExclusive(&table->lock);

   /* 锁的零值就是 SRWLOCK_INIT，清零即可；表随纹理对象走，这张表不再使用。 */
   memset(table, 0, sizeof(*table));
}

bool
d3d12_texture_view_get(struct d3d12_device *dev,
                       struct d3d12_texture_view_table *table,
                       const struct d3d12_texture_view_params *key,
                       const struct d3d12_image_view_params *image_params,
                       struct d3d12_texture_view *out)
{
   const struct d3d12_texture_view *found;
   struct d3d12_texture_view entry;
   struct d3d12_texture_view hit;
   struct d3d12_texture_view *grown;
   const void *owner;
   unsigned capacity;
   unsigned count;
   HRESULT hr;

   if (out == NULL) {
      D3D12_LOG_ONCE("null view output",
                     "d3d12_texture_view_get: invalid argument: out is NULL, "
                     "no view is returned");
      return false;
   }
   memset(out, 0, sizeof(*out));

   if (dev == NULL || table == NULL || key == NULL || image_params == NULL) {
      D3D12_LOG_ONCE("null view argument",
                     "d3d12_texture_view_get: invalid argument: device=%p, "
                     "table=%p, key=%p, image params=%p, no view is returned",
                     (void *)dev, (void *)table, (const void *)key,
                     (const void *)image_params);
      return false;
   }

   /* 一张纹理的视图表只装它自己的视图：键与后端参数都是调用方换算的，指向别的
    * 资源或另一张图像时写原因，不建视图。 */
   if (key->resource != table->owner) {
      D3D12_LOG_ONCE("view key for another resource",
                     "d3d12_texture_view_get: texture %p: the view key names "
                     "resource %p, which is not this texture, class %s, format "
                     "%u, no view is returned",
                     table->owner, key->resource,
                     d3d12_texture_view_class_name(key->view_class),
                     key->format);
      return false;
   }
   if (image_params->image != table->image) {
      D3D12_LOG_ONCE("view image param for another image",
                     "d3d12_texture_view_get: texture %p: the image params "
                     "name image %p, this texture has image %p, class %s, "
                     "format %u, no view is returned",
                     table->owner, image_params->image, table->image,
                     d3d12_texture_view_class_name(key->view_class),
                     key->format);
      return false;
   }

   AcquireSRWLockExclusive(&table->lock);

   found = d3d12_texture_view_find(table, key);
   if (found != NULL) {
      /* 条目数组可能被另一线程的扩容搬走，锁外不读表里的条目：先复制成局部
       * 副本。副本的键换成这次调用给的键（与表里的键逐项相等）。 */
      hit = *found;
      hit.params = *key;
      *out = hit;
      owner = table->owner;
      ReleaseSRWLockExclusive(&table->lock);
      d3d12_log_verbose("d3d12_texture_view_get: texture %p: view hit: class "
                        "%s, format %u, dimension %u, mips %u+%u, layers %u+%u, "
                        "plane %u, mapping 0x%x, flags 0x%x",
                        owner,
                        d3d12_texture_view_class_name(hit.params.view_class),
                        hit.params.format, hit.params.dimension,
                        hit.params.base_mip, hit.params.mip_count,
                        hit.params.base_layer, hit.params.layer_count,
                        hit.params.plane, hit.params.component_mapping,
                        hit.params.dsv_flags);
      return true;
   }

   /* 建视图另要销毁一项：扩容失败与溢出时要拆掉刚建出的视图。两项都缺席的
    * 构建不建视图。 */
   if (dev->backend == NULL || dev->backend->image_view_create == NULL ||
       dev->backend->image_view_destroy == NULL) {
      ReleaseSRWLockExclusive(&table->lock);
      D3D12_LOG_ONCE("no image view backend",
                     "d3d12_texture_view_get: this build has no image view "
                     "create and destroy backends, texture %p, class %s, "
                     "format %u, dimension %u, no view is returned",
                     table->owner,
                     d3d12_texture_view_class_name(key->view_class),
                     key->format, key->dimension);
      return false;
   }

   /* 建视图在锁内做：同一纹理上的两个线程同时第一次取同一个视图时，只有一个
    * 调后端，后到的线程读到插入的条目。 */
   memset(&entry, 0, sizeof(entry));
   hr = dev->backend->image_view_create(dev, image_params, &entry.view,
                                        &entry.descs);
   if (FAILED(hr) || entry.view == NULL) {
      ReleaseSRWLockExclusive(&table->lock);
      D3D12_LOG_ONCE("view create failed",
                     "d3d12_texture_view_get: creating a view failed: texture "
                     "%p, class %s, format %u (DXGI) / %u (pipe), image %p, "
                     "dimension %u, base mip %u, mip count %u, base layer %u, "
                     "layer count %u, HRESULT 0x%08x, the view is %s, no view "
                     "is cached",
                     table->owner,
                     d3d12_texture_view_class_name(key->view_class),
                     key->format, image_params->format, image_params->image,
                     key->dimension, key->base_mip, key->mip_count,
                     key->base_layer, key->layer_count,
                     (unsigned)(FAILED(hr) ? hr : E_FAIL),
                     entry.view == NULL ? "NULL" : "valid");
      return false;
   }

   if (table->count == table->capacity) {
      capacity = table->capacity == 0 ? 8u : table->capacity;
      /* 先核无符号翻倍，再按翻倍后的容量核 size_t 与分配字节数的乘积。 */
      if (capacity > UINT_MAX / 2u ||
          (size_t)(capacity * 2u) > SIZE_MAX / sizeof(*table->entries)) {
         dev->backend->image_view_destroy(dev, entry.view);
         ReleaseSRWLockExclusive(&table->lock);
         D3D12_LOG_ONCE("view cache overflow",
                        "d3d12_texture_view_get: texture %p: the view cache "
                        "cannot grow beyond %u entries, class %s, format %u, "
                        "the just created view is destroyed, no view is "
                        "returned",
                        table->owner, table->capacity,
                        d3d12_texture_view_class_name(key->view_class),
                        key->format);
         return false;
      }
      capacity *= 2u;
      grown = (struct d3d12_texture_view *)realloc(
         table->entries, sizeof(*table->entries) * capacity);
      if (grown == NULL) {
         dev->backend->image_view_destroy(dev, entry.view);
         ReleaseSRWLockExclusive(&table->lock);
         D3D12_LOG_ONCE("view cache growth failed",
                        "d3d12_texture_view_get: texture %p: the view cache "
                        "cannot grow from %u to %u entries, class %s, format "
                        "%u, the just created view is destroyed, no view is "
                        "returned",
                        table->owner, table->capacity, capacity,
                        d3d12_texture_view_class_name(key->view_class),
                        key->format);
         return false;
      }
      table->entries = grown;
      table->capacity = capacity;
   }

   entry.params = *key;
   table->entries[table->count] = entry;
   table->count++;
   count = table->count;
   owner = table->owner;
   *out = entry;
   ReleaseSRWLockExclusive(&table->lock);

   d3d12_log_verbose("d3d12_texture_view_get: texture %p: view created: class "
                     "%s, format %u, dimension %u, mips %u+%u, layers %u+%u, "
                     "plane %u, mapping 0x%x, flags 0x%x, image type %u, "
                     "aspects 0x%x, usage 0x%x, view layers %u+%u, z slices "
                     "%u+%u, %u cached view(s)",
                     owner,
                     d3d12_texture_view_class_name(key->view_class),
                     key->format, key->dimension, key->base_mip,
                     key->mip_count, key->base_layer, key->layer_count,
                     key->plane, key->component_mapping, key->dsv_flags,
                     image_params->type, image_params->aspects,
                     image_params->usage, image_params->base_array_layer,
                     image_params->layer_count, image_params->z_slice_offset,
                     image_params->z_slice_count, count);
   return true;
}

unsigned
d3d12_texture_view_count(struct d3d12_texture_view_table *table)
{
   unsigned count;

   if (table == NULL)
      return 0;
   AcquireSRWLockExclusive(&table->lock);
   count = table->count;
   ReleaseSRWLockExclusive(&table->lock);
   return count;
}

/* 视图维度、层范围与三维存储视图的 z 片范围，按视图类别 × 维度换算（参考
 * vkd3d-proton 的四个建视图入口 [参考: ext-src/vkd3d-proton/libs/vkd3d/
 * resource.c:6949-7028、7041-7128、8846-8936]）：
 *   - 一维与二维：单层与数组共用一个维度，层数区分；
 *   - 三维：SRV 与 UAV 建三维视图，层范围恒为 0 与 1（Vulkan 的三维视图只有
 *     一层）；UAV 的 FirstWSlice/WSize 作 z 片范围交给存储描述；RTV 建二维数组
 *     视图，层取 FirstWSlice/WSize（图像在三维带 RT 时有 2D_ARRAY_COMPATIBLE）；
 *   - 立方：SRV 按面数分单个立方与立方数组；RTV 与 DSV 没有立方视图，按面范围
 *     建二维或二维数组视图（ArraySize 不必是 6 的倍数）。
 * 表外的维度与类别组合回假（视图规则已拒绝 UAV 的立方与 DSV 的三维）。 */
static int
d3d12_texture_view_type(const struct d3d12_texture_view_params *key,
                        struct d3d12_image_view_params *params)
{
   params->base_array_layer = key->base_layer;
   params->layer_count = key->layer_count;
   params->z_slice_offset = 0;
   params->z_slice_count = 0;

   switch (key->dimension) {
   case D3D12DDI_RD_TEXTURE1D:
      params->type = key->layer_count > 1 ? D3D12_IMAGE_VIEW_TYPE_1D_ARRAY
                                          : D3D12_IMAGE_VIEW_TYPE_1D;
      return 1;
   case D3D12DDI_RD_TEXTURE2D:
      params->type = key->layer_count > 1 ? D3D12_IMAGE_VIEW_TYPE_2D_ARRAY
                                          : D3D12_IMAGE_VIEW_TYPE_2D;
      return 1;
   case D3D12DDI_RD_TEXTURE3D:
      switch (key->view_class) {
      case D3D12_TEXTURE_VIEW_CLASS_SRV:
         params->type = D3D12_IMAGE_VIEW_TYPE_3D;
         params->base_array_layer = 0;
         params->layer_count = 1;
         return 1;
      case D3D12_TEXTURE_VIEW_CLASS_UAV:
         params->type = D3D12_IMAGE_VIEW_TYPE_3D;
         params->base_array_layer = 0;
         params->layer_count = 1;
         params->z_slice_offset = key->base_layer;
         params->z_slice_count = key->layer_count;
         return 1;
      case D3D12_TEXTURE_VIEW_CLASS_RTV:
         params->type = D3D12_IMAGE_VIEW_TYPE_2D_ARRAY;
         return 1;
      default:
         return 0;
      }
   case D3D12DDI_RD_TEXTURECUBE:
      switch (key->view_class) {
      case D3D12_TEXTURE_VIEW_CLASS_SRV:
         params->type = key->layer_count > 6 ? D3D12_IMAGE_VIEW_TYPE_CUBE_ARRAY
                                             : D3D12_IMAGE_VIEW_TYPE_CUBE;
         return 1;
      case D3D12_TEXTURE_VIEW_CLASS_RTV:
      case D3D12_TEXTURE_VIEW_CLASS_DSV:
         params->type = key->layer_count > 1 ? D3D12_IMAGE_VIEW_TYPE_2D_ARRAY
                                             : D3D12_IMAGE_VIEW_TYPE_2D;
         return 1;
      default:
         return 0;
      }
   default:
      return 0;
   }
}

/* 视图看哪些平面，由视图格式决定（vkd3d-proton 取视图格式的 aspect
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:5721]）：
 *   - 两个平面的视频格式（NV12、P010）：按平面切片取平面 0、1 两位，不看视图
 *     类别。Vulkan 的多平面图像只按平面位取单个平面的数据，采样、存储与颜色附件
 *     视图都一样；视图规则已核对 PlaneSlice 与视图格式读的平面一致；
 *   - RTV 看颜色；
 *   - DSV：两平面的视图格式看深度与模板，单平面格式只看深度；
 *   - SRV 与 UAV：不是深度模板资源时看颜色；深度模板资源上，模板视图格式看
 *     模板、只看深度的视图格式看深度（d3d12_format_view_plane），两平面
 *     的格式（D24_UNORM_S8_UINT 一类）按平面切片取：平面 1 看模板，其余看深度。
 *     视图规则已核对二维的 PlaneSlice 与视图格式一致。 */
static uint32_t
d3d12_texture_view_aspects(const struct d3d12_texture_view_params *key,
                           int depth_stencil, int video_planar)
{
   int format_plane;

   if (video_planar)
      return key->plane == 0 ? D3D12_IMAGE_ASPECT_PLANE_0
                             : D3D12_IMAGE_ASPECT_PLANE_1;

   if (key->view_class == D3D12_TEXTURE_VIEW_CLASS_RTV)
      return D3D12_IMAGE_ASPECT_COLOR;

   if (key->view_class == D3D12_TEXTURE_VIEW_CLASS_DSV) {
      uint32_t aspects = D3D12_IMAGE_ASPECT_DEPTH;

      if (d3d12_format_plane_count((DXGI_FORMAT)key->format) >= 2)
         aspects |= D3D12_IMAGE_ASPECT_STENCIL;
      return aspects;
   }

   if (!depth_stencil)
      return D3D12_IMAGE_ASPECT_COLOR;
   format_plane = d3d12_format_view_plane((DXGI_FORMAT)key->format);
   if (format_plane < 0)
      format_plane = key->plane != 0 ? 1 : 0;
   return format_plane == 1 ? D3D12_IMAGE_ASPECT_STENCIL
                            : D3D12_IMAGE_ASPECT_DEPTH;
}

/* 分量映射：SRV 取视图格式固有的重排与应用映射的合成
 * （d3d12_texture_view_srv_swizzle），0～3 换成 Vulkan 的 R～A，强制 0 与 1 换成
 * ZERO 与 ONE。UAV、RTV、DSV 的分量映射按 Vulkan 的要求为恒等。映射不合法时
 * 回假。 */
static int
d3d12_texture_view_components(const struct d3d12_texture_view_params *key,
                              uint32_t components[4])
{
   static const uint32_t swizzle[6] = {
      D3D12_IMAGE_VIEW_SWIZZLE_R,
      D3D12_IMAGE_VIEW_SWIZZLE_G,
      D3D12_IMAGE_VIEW_SWIZZLE_B,
      D3D12_IMAGE_VIEW_SWIZZLE_A,
      D3D12_IMAGE_VIEW_SWIZZLE_ZERO,
      D3D12_IMAGE_VIEW_SWIZZLE_ONE,
   };
   unsigned composed[4];
   unsigned i;

   for (i = 0; i < 4; i++)
      components[i] = D3D12_IMAGE_VIEW_SWIZZLE_IDENTITY;
   if (key->view_class != D3D12_TEXTURE_VIEW_CLASS_SRV)
      return 1;
   if (!d3d12_texture_view_srv_swizzle((DXGI_FORMAT)key->format,
                                       key->component_mapping, composed))
      return 0;
   for (i = 0; i < 4; i++)
      components[i] = swizzle[composed[i]];
   return 1;
}

/* 视图用途，按视图类别给出一位（参考 vkd3d-proton 的 image_usage
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:5814-5816、6956、7050、
 * 8872、8988]）：PanVK 只在带存储用途的视图上写存储描述，采样与附件视图不再按图像的
 * 存储用途写一份。 */
static uint32_t
d3d12_texture_view_usage(unsigned view_class)
{
   switch (view_class) {
   case D3D12_TEXTURE_VIEW_CLASS_SRV:
      return D3D12_IMAGE_USAGE_SAMPLED;
   case D3D12_TEXTURE_VIEW_CLASS_UAV:
      return D3D12_IMAGE_USAGE_STORAGE;
   case D3D12_TEXTURE_VIEW_CLASS_RTV:
      return D3D12_IMAGE_USAGE_COLOR_ATTACHMENT;
   case D3D12_TEXTURE_VIEW_CLASS_DSV:
      return D3D12_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT;
   default:
      return 0;
   }
}

bool
d3d12_texture_view_image_params(const struct d3d12_texture_view_params *key,
                                const struct d3d12_resource *resource,
                                struct d3d12_image_view_params *out)
{
   struct d3d12_image_view_params params;
   enum pipe_format pipe;
   int depth_stencil;
   int video_planar;

   if (out == NULL) {
      D3D12_LOG_ONCE("view image params output",
                     "d3d12_texture_view_image_params: invalid argument: out "
                     "is NULL, no view parameter is written");
      return false;
   }
   memset(out, 0, sizeof(*out));

   if (key == NULL || resource == NULL) {
      D3D12_LOG_ONCE("view image params argument",
                     "d3d12_texture_view_image_params: invalid argument: key="
                     "%p, resource=%p, no view parameter is written",
                     (const void *)key, (const void *)resource);
      return false;
   }
   if (key->resource != (const void *)resource) {
      D3D12_LOG_ONCE("view image params resource",
                     "d3d12_texture_view_image_params: resource %p: the view "
                     "key names resource %p, class %s, format %u, no view "
                     "parameter is written",
                     (const void *)resource, key->resource,
                     d3d12_texture_view_class_name(key->view_class),
                     key->format);
      return false;
   }
   if (resource->texture.image == NULL) {
      D3D12_LOG_ONCE("view image params image",
                     "d3d12_texture_view_image_params: resource %p has no "
                     "image, class %s, format %u, no view parameter is "
                     "written",
                     (const void *)resource,
                     d3d12_texture_view_class_name(key->view_class),
                     key->format);
      return false;
   }

   depth_stencil = d3d12_layout_rules_depth_stencil_resource(&resource->desc);
   /* 两个平面的视频格式：平面视图的 aspect 取平面 0、1 两位，视图格式是平面的
    * 格式（R8、R8G8 一类），图像的 pipe 格式按视图格式回答。 */
   video_planar = d3d12_format_is_video_planar((DXGI_FORMAT)resource->desc.Format);
   /* 深度模板图像的 pipe 格式由资源格式定：无类型资源配 R32_FLOAT 一类的有
    * 类型视图时，视图格式不是图像的格式；彩色资源仍取视图格式。R24G8 与
    * R32G8X24 两族不带标志时，格式表的颜色与深度两列相同，换算结果与建图像时
    * 相同。 */
   pipe = d3d12_format_resource_pipe(
      (DXGI_FORMAT)(depth_stencil ? resource->desc.Format : key->format),
      depth_stencil);
   if (pipe == PIPE_FORMAT_NONE) {
      D3D12_LOG_ONCE("view image params format",
                     "d3d12_texture_view_image_params: resource %p: view "
                     "format %u on resource format %u has no pipe format, "
                     "class %s, dimension %u, no view parameter is written",
                     (const void *)resource, key->format,
                     (unsigned)resource->desc.Format,
                     d3d12_texture_view_class_name(key->view_class),
                     key->dimension);
      return false;
   }
   memset(&params, 0, sizeof(params));
   if (!d3d12_texture_view_type(key, &params)) {
      D3D12_LOG_ONCE("view image params dimension",
                     "d3d12_texture_view_image_params: resource %p: "
                     "ResourceDimension=%u is not a texture dimension for "
                     "class %s, format %u, no view parameter is written",
                     (const void *)resource, key->dimension,
                     d3d12_texture_view_class_name(key->view_class),
                     key->format);
      return false;
   }

   params.image = resource->texture.image;
   params.format = (uint32_t)pipe;
   params.aspects = d3d12_texture_view_aspects(key, depth_stencil, video_planar);
   params.base_mip_level = key->base_mip;
   params.level_count = key->mip_count;
   params.usage = d3d12_texture_view_usage(key->view_class);
   /* 最小 LOD：键里是按资源 mip 号计的 24.8 定点值（视图规则已核对它不高过
    * 视图最后一级），这里换回浮点交给后端；PanVK 换成视图空间写进纹理描述的
    * Minimum LOD（同为 8 位小数，减去视图第一级之后数值不变）。 */
   if (key->view_class == D3D12_TEXTURE_VIEW_CLASS_SRV &&
       key->min_lod_fixed != 0) {
      params.min_lod = (float)key->min_lod_fixed /
                       (float)D3D12_TEXTURE_VIEW_MIN_LOD_ONE;
      d3d12_log_verbose("d3d12_texture_view_image_params: resource %p: SRV "
                        "format %u, mips %u+%u: ResourceMinLODClamp %g, "
                        "Minimum LOD %g written as %u (view space, 8 "
                        "fractional bits)",
                        (const void *)resource, key->format, key->base_mip,
                        key->mip_count, (double)params.min_lod,
                        (double)params.min_lod - (double)key->base_mip,
                        key->min_lod_fixed -
                           key->base_mip * D3D12_TEXTURE_VIEW_MIN_LOD_ONE);
   }
   if (!d3d12_texture_view_components(key, params.components)) {
      D3D12_LOG_ONCE("view image params mapping",
                     "d3d12_texture_view_image_params: resource %p: "
                     "Shader4ComponentMapping=0x%x has a component value "
                     "other than 0..5 (memory 0-3, force 0/1), class %s, "
                     "format %u, no view parameter is written",
                     (const void *)resource, key->component_mapping,
                     d3d12_texture_view_class_name(key->view_class),
                     key->format);
      return false;
   }

   /* 多重采样 UAV：DDI 的 Tex2D 一支同时表达 API 的 TEXTURE2D 与 TEXTURE2DMS
    * （数组同理），采样数只在资源上。建这类视图时写一行详细日志，逐项写出运行时
    * 交来的取值，供开发板核对。 */
   if (key->view_class == D3D12_TEXTURE_VIEW_CLASS_UAV &&
       resource->desc.SampleDesc.Count > 1) {
      d3d12_log_verbose("d3d12_texture_view_image_params: resource %p: "
                        "multisampled UAV view: ResourceDimension=%u, "
                        "MipSlice=%u, FirstArraySlice=%u, ArraySize=%u, "
                        "PlaneSlice=%u, samples %u, image view type %u, "
                        "view layers %u+%u",
                        (const void *)resource, key->dimension, key->base_mip,
                        key->base_layer, key->layer_count, key->plane,
                        (unsigned)resource->desc.SampleDesc.Count,
                        params.type, params.base_array_layer,
                        params.layer_count);
   }

   *out = params;
   return true;
}

/* ---- 渲染目标视图与深度模板视图的记录 ------------------------------------- */

/* 目的句柄：不合法时写原因、返回 NULL，不碰记录。dest 为 0 时没有记录可写；
 * 句柄不在 type 类型的堆里时只写原因，不改那条记录。 */
static struct d3d12_descriptor_heap *
d3d12_texture_target_dest(const char *entry,
                          D3D12DDI_CPU_DESCRIPTOR_HANDLE dest,
                          D3D12DDI_DESCRIPTOR_HEAP_TYPE type, uint32_t *index)
{
   struct d3d12_descriptor_heap *heap;

   if (dest.ptr == 0) {
      d3d12_log_once(entry, "null dest",
                     "%s: DestDescriptor.ptr=0, the target view record is not "
                     "written",
                     entry);
      return NULL;
   }
   heap = d3d12_descriptor_heap_from_cpu_handle(dest, type, index);
   if (heap == NULL) {
      d3d12_log_once(entry, "dest heap",
                     "%s: DestDescriptor.ptr=%p is not in a %s heap, the "
                     "target view record is not written",
                     entry, (void *)(uintptr_t)dest.ptr,
                     d3d12_descriptor_heap_type_name((unsigned)type));
      return NULL;
   }
   return heap;
}

/* 描述的资源：没有建出、是缓冲或不是纹理时写原因、返回 NULL。缓冲的 RTV 按
 * 元素窗口绑定，归渲染目标的绑定模块；DSV 没有缓冲维度，同样在这里拒绝。 */
static struct d3d12_resource *
d3d12_texture_target_resource(const char *entry,
                              struct d3d12_descriptor_heap *heap,
                              uint32_t index, D3D12DDI_HRESOURCE handle,
                              unsigned dimension, const char *class_name)
{
   struct d3d12_resource *resource = handle.pDrvPrivate;

   if (!d3d12_resource_is_created(resource)) {
      d3d12_log_once(entry, "target resource",
                     "%s: descriptor heap %p index %u resource %p is not a "
                     "created resource, ResourceDimension=%u (%s view), the "
                     "target view record is written empty",
                     entry, (void *)heap, index, (void *)resource, dimension,
                     class_name);
      return NULL;
   }
   if (resource->type == D3D12DDI_RT_BUFFER) {
      d3d12_log_once(entry, "target buffer",
                     "%s: descriptor heap %p index %u resource %p is a buffer "
                     "(ResourceType=%u), ResourceDimension=%u (%s view): "
                     "buffer render target views are not handled by this "
                     "entry, the target view record is written empty",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned)resource->type, dimension, class_name);
      return NULL;
   }
   if (resource->type != D3D12DDI_RT_TEXTURE1D &&
       resource->type != D3D12DDI_RT_TEXTURE2D &&
       resource->type != D3D12DDI_RT_TEXTURE3D) {
      d3d12_log_once(entry, "target resource type",
                     "%s: descriptor heap %p index %u resource %p "
                     "ResourceType=%u is not a texture, ResourceDimension=%u "
                     "(%s view), the target view record is written empty",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned)resource->type, dimension, class_name);
      return NULL;
   }
   return resource;
}

/* 视图规则的拒绝：写出第一个不合格的字段、原值与原因短语。 */
static void
d3d12_texture_target_reject(const char *entry,
                            struct d3d12_descriptor_heap *heap, uint32_t index,
                            const void *resource, const char *class_name,
                            const struct d3d12_texture_rules_error *err)
{
   d3d12_log_once(entry, err->reason,
                  "%s: descriptor heap %p index %u resource %p: %s view "
                  "rejected: %s=%llu %s, the target view record is written "
                  "empty",
                  entry, (void *)heap, index, resource, class_name, err->field,
                  err->value, err->reason);
}

/* 把一条渲染目标视图或深度模板视图写成空记录：56 字节全零。视图参数那一份
 * 不写（这两类堆的 16 字节视图参数自建堆起就是空的，命令一侧读载荷）。 */
static void
d3d12_texture_target_write_null(const char *entry,
                                struct d3d12_descriptor_heap *heap,
                                uint32_t index)
{
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];

   memset(payload, 0, sizeof(payload));
   if (!d3d12_descriptor_write(heap, index, payload))
      return;
   d3d12_log_verbose("%s: descriptor heap %p index %u: target view record "
                     "written empty",
                     entry, (void *)heap, index);
}

/* 一个 mip 的宽或高：mip 0 的虚拟尺寸逐级减半，最少 1（DDI 描述的 Width 与
 * Height 是 mip 0 的虚拟尺寸）。mip 是 RTV、DSV 的单级 MipSlice，规则一侧已
 * 核对它小于 mip 总数；移位位数超过位宽按 0 处理再归 1。 */
static uint32_t
d3d12_texture_target_mip_extent(uint64_t dim, unsigned mip)
{
   uint64_t shrunk = mip < 64 ? dim >> mip : 0;

   return (uint32_t)(shrunk != 0 ? shrunk : 1);
}

/* 记录里的宽高：先取该 mip 的尺寸，视频平面格式再换成平面的尺寸
 * （d3d12_texture_view_plane_extent，色度平面半宽半高）。命令一侧按记录的宽高
 * 算清除与绘制的区域，平面视图的区域因此落在平面自己的坐标系里。 */
static void
d3d12_texture_target_extent(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                            unsigned plane, unsigned mip, uint32_t *out_width,
                            uint32_t *out_height)
{
   uint32_t width = d3d12_texture_target_mip_extent(desc->Width, mip);
   uint32_t height = d3d12_texture_target_mip_extent(desc->Height, mip);

   d3d12_texture_view_plane_extent((DXGI_FORMAT)desc->Format, plane, width,
                                   height, &width, &height);
   *out_width = width;
   *out_height = height;
}

/* 换算建视图参数、取视图、写 56 字节载荷。任何一步失败都写空记录：理由由那
 * 一步自己写出（对象、字段与取值），这里不重复。 */
static void
d3d12_texture_target_write(const char *entry, struct d3d12_device *dev,
                           struct d3d12_descriptor_heap *heap, uint32_t index,
                           const struct d3d12_texture_view_params *key,
                           struct d3d12_resource *resource)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc = d3d12_resource_desc(resource);
   struct d3d12_image_view_params image_params;
   struct d3d12_texture_view view;
   struct d3d12_texture_target_record record;
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];

   if (!d3d12_texture_view_image_params(key, resource, &image_params))
      goto empty;
   if (!d3d12_texture_view_get(dev, &resource->texture.views, key,
                               &image_params, &view))
      goto empty;

   memset(&record, 0, sizeof(record));
   record.view = (uint64_t)(uintptr_t)view.view;
   record.format = key->format;
   record.mip = key->base_mip;
   record.base_layer = key->base_layer;
   record.layer_count = key->layer_count;
   record.plane = key->plane;
   record.flags = key->dsv_flags;
   record.resource = (uint64_t)(uintptr_t)resource;
   d3d12_texture_target_extent(desc, key->plane, key->base_mip, &record.width,
                               &record.height);

   memset(payload, 0, sizeof(payload));
   memcpy(payload, &record, sizeof(record));
   if (!d3d12_descriptor_write(heap, index, payload))
      return;

   d3d12_log_verbose("%s: descriptor heap %p index %u: target view written: "
                     "class %s, format %u, mip %u, layers %u+%u, plane %u, "
                     "flags 0x%x, view %p, resource %p, mip %ux%u",
                     entry, (void *)heap, index,
                     d3d12_texture_view_class_name(key->view_class),
                     key->format, key->base_mip, key->base_layer,
                     key->layer_count, key->plane, key->dsv_flags, view.view,
                     resource, (unsigned)record.width,
                     (unsigned)record.height);
   return;

empty:
   d3d12_texture_target_write_null(entry, heap, index);
}

void APIENTRY
d3d12_render_target_view_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 *desc,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
   const char *entry = "pfnCreateRenderTargetView";
   struct d3d12_device *dev;
   struct d3d12_descriptor_heap *heap;
   struct d3d12_resource *resource;
   struct d3d12_texture_view_params key;
   struct d3d12_texture_rules_error err;
   uint32_t index = 0;

   if (hDevice.pDrvPrivate == NULL) {
      d3d12_log_once(entry, "null device",
                     "%s: hDevice is NULL, the target view record is not "
                     "written",
                     entry);
      return;
   }
   dev = hDevice.pDrvPrivate;
   if (desc == NULL) {
      d3d12_log_once(entry, "null desc",
                     "%s: desc is NULL, DestDescriptor.ptr=%p, the target "
                     "view record is not written",
                     entry, (void *)(uintptr_t)dest.ptr);
      return;
   }
   heap = d3d12_texture_target_dest(entry, dest,
                                    D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV,
                                    &index);
   if (heap == NULL)
      return;

   if (desc->hDrvResource.pDrvPrivate == NULL) {
      d3d12_texture_target_write_null(entry, heap, index);
      return;
   }
   resource = d3d12_texture_target_resource(
      entry, heap, index, desc->hDrvResource, (unsigned)desc->ResourceDimension,
      "RTV");
   if (resource == NULL) {
      d3d12_texture_target_write_null(entry, heap, index);
      return;
   }

   memset(&err, 0, sizeof(err));
   if (!d3d12_texture_view_rtv_params(desc, d3d12_resource_desc(resource), &key,
                                      &err)) {
      d3d12_texture_target_reject(entry, heap, index, resource, "RTV", &err);
      d3d12_texture_target_write_null(entry, heap, index);
      return;
   }
   d3d12_texture_target_write(entry, dev, heap, index, &key, resource);
}

void APIENTRY
d3d12_depth_stencil_view_create(
   D3D12DDI_HDEVICE hDevice, const D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW *desc,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
   const char *entry = "pfnCreateDepthStencilView";
   struct d3d12_device *dev;
   struct d3d12_descriptor_heap *heap;
   struct d3d12_resource *resource;
   struct d3d12_texture_view_params key;
   struct d3d12_texture_rules_error err;
   uint32_t index = 0;

   if (hDevice.pDrvPrivate == NULL) {
      d3d12_log_once(entry, "null device",
                     "%s: hDevice is NULL, the target view record is not "
                     "written",
                     entry);
      return;
   }
   dev = hDevice.pDrvPrivate;
   if (desc == NULL) {
      d3d12_log_once(entry, "null desc",
                     "%s: desc is NULL, DestDescriptor.ptr=%p, the target "
                     "view record is not written",
                     entry, (void *)(uintptr_t)dest.ptr);
      return;
   }
   heap = d3d12_texture_target_dest(entry, dest,
                                    D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV,
                                    &index);
   if (heap == NULL)
      return;

   if (desc->hDrvResource.pDrvPrivate == NULL) {
      d3d12_texture_target_write_null(entry, heap, index);
      return;
   }
   resource = d3d12_texture_target_resource(
      entry, heap, index, desc->hDrvResource, (unsigned)desc->ResourceDimension,
      "DSV");
   if (resource == NULL) {
      d3d12_texture_target_write_null(entry, heap, index);
      return;
   }

   memset(&err, 0, sizeof(err));
   if (!d3d12_texture_view_dsv_params(desc, d3d12_resource_desc(resource), &key,
                                      &err)) {
      d3d12_texture_target_reject(entry, heap, index, resource, "DSV", &err);
      d3d12_texture_target_write_null(entry, heap, index);
      return;
   }
   d3d12_texture_target_write(entry, dev, heap, index, &key, resource);
}

bool
d3d12_texture_target_record_read(D3D12DDI_CPU_DESCRIPTOR_HANDLE handle,
                                 D3D12DDI_DESCRIPTOR_HEAP_TYPE type,
                                 struct d3d12_texture_target_record *out)
{
   struct d3d12_descriptor_heap *heap;
   uint32_t index = 0;

   if (out == NULL)
      return false;
   heap = d3d12_descriptor_heap_from_cpu_handle(handle, type, &index);
   if (heap == NULL)
      return false;
   /* 句柄的值就是记录的起点（from_cpu_handle 核对过它在堆的记录区内且与
    * 记录起点相差 64 的整数倍），载荷是它的第 0～55 字节。 */
   memcpy(out, (const void *)(uintptr_t)handle.ptr, sizeof(*out));
   return true;
}

/* ---- 采样器反馈的无序访问视图 --------------------------------------------- */

/* 目的句柄：须在 CBV/SRV/UAV 堆里。ptr 为 0 或不在这类堆里时写原因、返回
 * NULL，不碰记录（句柄指向别的堆，写下去会破坏那条记录）。 */
static struct d3d12_descriptor_heap *
d3d12_feedback_dest(const char *entry, D3D12DDI_CPU_DESCRIPTOR_HANDLE dest,
                    uint32_t *index)
{
   struct d3d12_descriptor_heap *heap;

   if (dest.ptr == 0) {
      d3d12_log_once(entry, "null dest",
                     "%s: DestDescriptor.ptr=0, the descriptor is not written",
                     entry);
      return NULL;
   }
   heap = d3d12_descriptor_heap_from_cpu_handle(
      dest, D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, index);
   if (heap == NULL) {
      d3d12_log_once(entry, "dest heap",
                     "%s: DestDescriptor.ptr=%p is not in a CBV/SRV/UAV heap, "
                     "the descriptor is not written",
                     entry, (void *)(uintptr_t)dest.ptr);
      return NULL;
   }
   return heap;
}

/* 空 UAV 描述符：硬件描述符是这条架构的 Null 描述符（32 字节），辅助 24 字节
 * 与视图参数全 0，与纹理 UAV 的空描述符逐字节相同。 */
static void
d3d12_feedback_write_null(const char *entry, struct d3d12_device *dev,
                          struct d3d12_descriptor_heap *heap, uint32_t index)
{
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];
   uint8_t hw[D3D12_DESCRIPTOR_HW_BYTES];

   memset(hw, 0, sizeof(hw));
   if (dev->arch_funcs != NULL && dev->arch_funcs->pack_null != NULL)
      dev->arch_funcs->pack_null(hw);
   memset(payload, 0, sizeof(payload));
   memcpy(payload, hw, D3D12_DESCRIPTOR_HW_BYTES);
   if (!d3d12_descriptor_write(heap, index, payload))
      return;
   (void)d3d12_descriptor_view_write(heap, index, NULL);

   d3d12_log_verbose("%s: descriptor heap %p index %u: null feedback UAV "
                     "descriptor written",
                     entry, (void *)heap, index);
}

/* 反馈图的视图键：格式固定 R32G32_UINT、mip 0 一级；层从 0 起，层数取反馈图的
 * DepthOrArraySize。配对资源的尺寸与 mip 数不进键：图像是驱动的私有编码图，
 * 运行时给的 D3D 描述只用于判空。 */
static void
d3d12_feedback_view_key(const struct d3d12_resource *resource,
                        struct d3d12_texture_view_params *key)
{
   memset(key, 0, sizeof(*key));
   key->resource = resource;
   key->view_class = D3D12_TEXTURE_VIEW_CLASS_UAV;
   key->format = (unsigned)DXGI_FORMAT_R32G32_UINT;
   key->dimension = D3D12DDI_RD_TEXTURE2D;
   key->base_mip = 0;
   key->mip_count = 1;
   key->base_layer = 0;
   key->layer_count = resource->desc.DepthOrArraySize;
}

/* 把视图的存储描述与视图参数写进记录：0～31 字节是存储描述，辅助 24 字节全
 * 0；视图参数的格式、mip 与层范围与键一致，类别是 UAV_TEXTURE。 */
static void
d3d12_feedback_write_view(const char *entry,
                          struct d3d12_descriptor_heap *heap, uint32_t index,
                          const struct d3d12_texture_view *view,
                          const struct d3d12_texture_view_params *key)
{
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];
   struct d3d12_descriptor_view params;

   memset(payload, 0, sizeof(payload));
   memcpy(payload, view->descs.storage, D3D12_IMAGE_VIEW_DESC_BYTES);
   if (!d3d12_descriptor_write(heap, index, payload))
      return;

   d3d12_descriptor_view_empty(&params);
   params.format = key->format;
   params.kind = D3D12_DESCRIPTOR_VIEW_UAV_TEXTURE;
   params.flags = 0;
   params.element_bytes =
      (uint16_t)((key->base_mip & D3D12_DESCRIPTOR_VIEW_MIP_BASE_MASK) |
                 ((key->mip_count << D3D12_DESCRIPTOR_VIEW_MIP_COUNT_SHIFT) &
                  D3D12_DESCRIPTOR_VIEW_MIP_COUNT_MASK));
   params.first_element = key->base_layer;
   params.element_count = key->layer_count;
   (void)d3d12_descriptor_view_write(heap, index, &params);

   d3d12_log_verbose("%s: descriptor heap %p index %u: feedback UAV written: "
                     "format %u, layers %u, view %p",
                     entry, (void *)heap, index, key->format, key->layer_count,
                     view->view);
}

void APIENTRY
d3d12_sampler_feedback_unordered_access_view_create(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_HRESOURCE hDrvTargetedResource,
   D3D12DDI_HRESOURCE hDrvFeedbackResource,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
   const char *entry = "pfnCreateSamplerFeedbackUnorderedAccessView";
   struct d3d12_device *dev;
   struct d3d12_descriptor_heap *heap;
   struct d3d12_resource *resource;
   struct d3d12_texture_view_params key;
   struct d3d12_image_view_params image_params;
   struct d3d12_texture_view view;
   uint32_t index = 0;

   if (hDevice.pDrvPrivate == NULL) {
      d3d12_log_once(entry, "null device",
                     "%s: hDevice is NULL, the descriptor is not written",
                     entry);
      return;
   }
   dev = hDevice.pDrvPrivate;
   heap = d3d12_feedback_dest(entry, dest, &index);
   if (heap == NULL)
      return;

   /* 配对资源为空：规范允许，写空 UAV 描述符后返回，不写原因。 */
   if (hDrvTargetedResource.pDrvPrivate == NULL) {
      d3d12_feedback_write_null(entry, dev, heap, index);
      return;
   }

   resource = hDrvFeedbackResource.pDrvPrivate;
   if (resource == NULL) {
      d3d12_log_once(entry, "null feedback resource",
                     "%s: descriptor heap %p index %u: feedback resource handle "
                     "is NULL, the descriptor is written null",
                     entry, (void *)heap, index);
      d3d12_feedback_write_null(entry, dev, heap, index);
      return;
   }
   if (!d3d12_resource_is_created(resource)) {
      d3d12_log_once(entry, "feedback resource not created",
                     "%s: descriptor heap %p index %u: feedback resource %p is "
                     "not a created resource, the descriptor is written null",
                     entry, (void *)heap, index, (void *)resource);
      d3d12_feedback_write_null(entry, dev, heap, index);
      return;
   }
   if (!d3d12_texture_is_feedback(resource)) {
      d3d12_log_once(entry, "feedback resource format",
                     "%s: descriptor heap %p index %u: feedback resource %p "
                     "format %u is not a sampler feedback texture, the "
                     "descriptor is written null",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned)d3d12_resource_desc(resource)->Format);
      d3d12_feedback_write_null(entry, dev, heap, index);
      return;
   }

   d3d12_feedback_view_key(resource, &key);
   memset(&image_params, 0, sizeof(image_params));
   if (!d3d12_texture_view_image_params(&key, resource, &image_params)) {
      d3d12_feedback_write_null(entry, dev, heap, index);
      return;
   }
   if (!d3d12_texture_view_get(dev, &resource->texture.views, &key,
                               &image_params, &view)) {
      d3d12_feedback_write_null(entry, dev, heap, index);
      return;
   }
   d3d12_feedback_write_view(entry, heap, index, &view, &key);
}

