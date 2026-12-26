/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 共享堆与资源的创建一侧（模块文档
 * rk3588gpu-win/docs/d3d12/sharing/shared-resources/）。
 *
 * 本文件把"每个运行时建的堆与提交资源都带资源级私有数据"接到建堆与建图像的入口
 * 上，并把打开方的判定接到两个打开表项上。两段私有数据与各自的读者见
 * pan_wddm_shared_desc.h；判定与描述块的格式在 d3d12_shared_rules.h。这里只做四
 * 件事：
 *
 *   1. 算计划（d3d12_shared_plan_create）：按堆与资源描述得出堆字段、资源字段、
 *      布局字段、头部与跨 API 位，拼成 56 字节头部加 152 字节描述块；
 *   2. 把计划接到可显示资源的头部之后（d3d12_shared_plan_displayable）：交换链
 *      缓冲的头部由可显示计划给出，描述块接在其后；
 *   3. 建成之后核对（d3d12_shared_verify_image）：按后端交回的子资源布局核修饰符
 *      类别与 mip 0 行距、行主序描述的片距、图像大小与计划按同一口径相同；布局
 *      类别 4（D3D12 之间按同一组建图参数重建的深度模板、一维、三维与多采样纹理）
 *      改比计划记的修饰符、平面数与整幅大小三项；不符或核不了时把堆对象的共享记录
 *      标成不可按布局打开，
 *      资源照建。核对先比记录里的资源形状：同一堆里另放的资源没有自己的描述块，
 *      不用这一份记录核对；
 *   4. 打开一份分配（d3d12_shared_open）：按不可信输入还原描述块、由借来的分配
 *      建堆，再按资源类型建缓冲（偏移 0）或按计划的布局路线建纹理（描述块的来源
 *      与只有 56 字节头部的来源都走纹理模块）。
 *
 * 不算计划的调用（active 为假）：堆描述为空（放置资源）、运行时堆资源句柄为空
 * （驱动自建的堆）、堆带 D3D12DDI_HEAP_FLAG_PRIMARY（交换链缓冲走两步建法，描述
 * 块在可显示资源入口里接）。这三种调用交下的两级私有数据与分配大小。
 *
 * 布局字段从两个来源取：非视频纹理用两个前端共用的 pan_wddm_shared_layout 按同一
 * 组属性算（修饰符取 PanVK 查询交回的那一个），所以创建方记下的就是两个前端按
 * 描述块再算一次会得到的那一份；视频平面格式用前端的
 * d3d12_layout_rules_video_params（与建立入口同一份公共层布局）。修饰符必须在
 * 可共享布局表内（pan_wddm_shared_desc.h），行距取唯一的
 * pan_wddm_shared_wsi_row_pitch（与 PanVK 导出同一口径），打开方按同一个数还原。
 * 深度模板、一维、三维与多采样纹理，以及 PanVK 选了表外修饰符的二维颜色纹理
 * （例如 R8 的 AFBC 16x16 SPARSE）是例外：它们记布局类别 4
 * （PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD），只记查询交回的修饰符、平面数与整幅
 * 大小，三个布局字段记 0，打开方按同一组建图参数重建而不是按记下的布局重建。
 *
 * 头部只在线性或 AFBC 0x51 的二维、单 mip、单层、单采样表面上有效；其余头部 56
 * 字节全写 0（内核按"没有描述"记一行限频日志后仍然建分配），由描述块承担。
 *
 * 文档：D12-SHR-RES
 */

#include "d3d12_shared.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_device.h"
#include "d3d12_format.h"
#include "d3d12_heap.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_shared_rules.h"
#include "d3d12_texture_rules.h"
#include "d3d12_video_enc_layout.h"

#include "util/u_math.h"

#include "../lib/pan_format.h"
#include "../lib/pan_layout.h"
#include "../lib/pan_wddm_shared_layout.h"
#include "../lib/kmod/pan_wddm_rt_priv.h"
#include "../lib/kmod/pan_wddm_rt_version.h"

/* 一次查询交回的量是否可用，与 d3d12_texture.c 的同一口径：大小与平面数非 0，
 * 布局落在三类之内。 */
static bool
d3d12_shared_query_valid(const struct d3d12_texture_info *info)
{
   unsigned categories = D3D12_IMAGE_LAYOUT_LINEAR |
                         D3D12_IMAGE_LAYOUT_U_INTERLEAVED |
                         D3D12_IMAGE_LAYOUT_AFBC;

   return info->size != 0 && info->plane_count != 0 && info->layout != 0 &&
          (info->layout & ~categories) == 0;
}

/* 纹理的 pan 维度与层数：二维数组按层数，三维按深度。 */
static enum mali_texture_dimension
d3d12_shared_texture_dim(D3D12DDI_RESOURCE_TYPE type)
{
   switch (type) {
   case D3D12DDI_RT_TEXTURE1D:
      return MALI_TEXTURE_DIMENSION_1D;
   case D3D12DDI_RT_TEXTURE3D:
      return MALI_TEXTURE_DIMENSION_3D;
   default:
      return MALI_TEXTURE_DIMENSION_2D;
   }
}

static unsigned
d3d12_shared_texture_depth_or_layers(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   return desc->ResourceType == D3D12DDI_RT_TEXTURE3D
             ? (unsigned)desc->DepthOrArraySize
             : d3d12_texture_rules_layer_count(desc);
}

/* 日志里的资源类型名与"深"：一维与二维的深是 1（层数另记），三维是
 * DepthOrArraySize。 */
static const char *
d3d12_shared_texture_type_name(D3D12DDI_RESOURCE_TYPE type)
{
   switch (type) {
   case D3D12DDI_RT_TEXTURE1D:
      return "1D";
   case D3D12DDI_RT_TEXTURE2D:
      return "2D";
   case D3D12DDI_RT_TEXTURE3D:
      return "3D";
   default:
      return "unknown";
   }
}

static unsigned
d3d12_shared_texture_depth(const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   return desc->ResourceType == D3D12DDI_RT_TEXTURE3D
             ? (unsigned)desc->DepthOrArraySize
             : 1u;
}

/* 堆字段：D3D12DDIARG_CREATEHEAP_0001 的原值，节点掩码不记（本驱动单节点）。 */
static void
d3d12_shared_desc_fill_heap(struct pan_wddm_shared_desc *desc,
                            const D3D12DDIARG_CREATEHEAP_0001 *heap_desc)
{
   desc->heap_byte_size = heap_desc->ByteSize;
   desc->heap_alignment = heap_desc->Alignment;
   desc->heap_memory_pool = (unsigned)heap_desc->MemoryPool;
   desc->heap_cpu_page_property = (unsigned)heap_desc->CPUPageProperty;
   desc->heap_flags = (unsigned)heap_desc->Flags;
}

/* 资源字段：D3D12DDIARG_CREATERESOURCE_0109 的原值。MipLevels 记解析成完整链之后
 * 的值，DepthOrArraySize 对二维数组记层数、三维记深度（原值）。缓冲的真实字节数
 * 记在 64 位的 buffer_byte_size，32 位的 width 记它截到 UINT32_MAX 的值。 */
static void
d3d12_shared_desc_fill_resource(struct pan_wddm_shared_desc *desc,
                                const D3D12DDIARG_CREATERESOURCE_0109 *res_desc)
{
   desc->resource_type = (unsigned)res_desc->ResourceType;
   desc->format = (unsigned)res_desc->Format;
   if (desc->resource_type == PAN_WDDM_SHARED_RT_BUFFER) {
      desc->width = pan_wddm_shared_buffer_width(res_desc->Width);
      desc->buffer_byte_size = res_desc->Width;
   } else {
      desc->width = (uint32_t)res_desc->Width;
      desc->buffer_byte_size = 0;
   }
   desc->height = res_desc->Height;
   desc->depth_or_array_size = (unsigned)res_desc->DepthOrArraySize;
   desc->mip_levels = d3d12_texture_rules_mip_levels(res_desc);
   desc->sample_count = res_desc->SampleDesc.Count;
   desc->sample_quality = res_desc->SampleDesc.Quality;
   desc->layout = (unsigned)res_desc->Layout;
   desc->resource_flags = (unsigned)res_desc->Flags;
}

/* 布局字段与修饰符。facts 由调用方按查询交回的量算好。 */
static void
d3d12_shared_desc_fill_layout(struct pan_wddm_shared_desc *desc,
                              const struct d3d12_shared_layout_facts *facts)
{
   desc->plane_count = facts->plane_count;
   desc->layout_class = facts->layout_class;
   desc->modifier = facts->modifier;
   desc->image_size = facts->image_size;
   desc->row_pitch = facts->row_pitch;
   desc->slice_pitch = facts->slice_pitch;
   desc->plane1_offset = facts->plane1_offset;
}

/* 按查询交回的布局类别位归类：真实后端与修饰符一致，单测的假后端可以不一致。 */
static unsigned
d3d12_shared_class_from_query(unsigned layout)
{
   if ((layout & D3D12_IMAGE_LAYOUT_AFBC) != 0)
      return PAN_WDDM_SHARED_LAYOUT_AFBC;
   if ((layout & D3D12_IMAGE_LAYOUT_U_INTERLEAVED) != 0)
      return PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED;
   return PAN_WDDM_SHARED_LAYOUT_LINEAR;
}

/* 布局类别 4 的布局事实：只记建图那一次查询交回的修饰符、平面数与整幅大小，行距、
 * 层距与平面 1 起点记 0（打开方按同一组建图参数重建，不按记下的布局放置）。 */
static void
d3d12_shared_rebuild_facts(const struct d3d12_texture_info *info,
                           struct d3d12_shared_layout_facts *facts)
{
   facts->modifier = info->modifier;
   facts->image_size = info->size;
   facts->plane_count = info->plane_count;
   facts->layout_class = PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD;
   facts->row_pitch = 0;
   facts->slice_pitch = 0;
   facts->plane1_offset = 0;
}

/* 行主序纹理 mip 0、平面 0 的行距与片距，接口见同名头文件的说明。 */
bool
d3d12_shared_row_major_pitch(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                             uint64_t *row_pitch, uint64_t *slice_pitch)
{
   struct d3d12_texture_rules_block block;
   uint64_t blocks_y, pitch;

   if (desc == NULL)
      return false;
   d3d12_texture_rules_block_geometry(
      desc->Format,
      ((unsigned)desc->Flags &
       (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0, &block);
   if (block.bytes == 0)
      return false;

   if (desc->pRowMajorLayout != NULL) {
      pitch = desc->pRowMajorLayout->RowPitch;
   } else {
      /* 一行的字节数按 64 向上对齐：PanVK 的隐式线性布局按同一对齐选行距
       * （D3D12_LAYOUT_ROW_MAJOR_PITCH_ALIGNMENT 的取值就是 PanVK 的线性行距
       * 对齐，见 d3d12_layout_rules.h）。 */
      uint64_t row_bytes =
         ((desc->Width + block.width - 1) / block.width) * block.bytes;

      pitch = (row_bytes + D3D12_LAYOUT_ROW_MAJOR_PITCH_ALIGNMENT - 1) /
              D3D12_LAYOUT_ROW_MAJOR_PITCH_ALIGNMENT *
              D3D12_LAYOUT_ROW_MAJOR_PITCH_ALIGNMENT;
   }

   blocks_y = ((uint64_t)desc->Height + block.height - 1) / block.height;
   if (row_pitch != NULL)
      *row_pitch = pitch;
   if (slice_pitch != NULL)
      *slice_pitch = pitch * blocks_y;
   return true;
}

/* 堆上的共享记录描述的资源是不是 desc 这一个，规则见同名头文件的说明。 */
bool
d3d12_shared_record_is_resource(const struct d3d12_heap_shared *shared,
                                const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                                bool committed)
{
   uint64_t row_pitch, slice_pitch;

   /* 记录只描述与堆同一次调用建的那个资源；放置资源形状相同也不是它。 */
   if (!committed || shared == NULL || desc == NULL)
      return false;
   if (shared->resource_type != (unsigned)desc->ResourceType ||
       shared->format != (unsigned)desc->Format ||
       shared->width != desc->Width || shared->height != desc->Height)
      return false;
   /* 缓冲没有布局一段，层数与级数在计划里为 0；纹理按资源描述的解析值记。 */
   if (desc->ResourceType == D3D12DDI_RT_BUFFER)
      return false;
   if (shared->layers != d3d12_shared_texture_depth_or_layers(desc) ||
       shared->mip_levels != d3d12_texture_rules_mip_levels(desc))
      return false;
   /* 只有应用显式要的行主序描述（带布局表）记行距与片距；不带表的同一 `Layout`
    * 值是运行时按分配信息回答填回的，按普通描述的身份核对。 */
   if (!d3d12_layout_rules_explicit_row_major(desc))
      return true;
   /* 行主序：记录的行距与片距就是这个描述的建成值；不同说明记录描述的是另一个
    * 行主序资源，两份描述块的内容不同，不能互作核对。 */
   if (!d3d12_shared_row_major_pitch(desc, &row_pitch, &slice_pitch))
      return false;
   return shared->row_pitch == row_pitch && shared->slice_pitch == slice_pitch;
}

/* 收尾：定头部、跨 API 位与 flags，拼两段私有数据，填分配附加项，写详细行。
 * head 为空表示头部全 0；head_valid 只在调用方算出的头部确实有效时为真。 */
static void
d3d12_shared_plan_finish(const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                         const D3D12DDIARG_CREATERESOURCE_0109 *res_desc,
                         const struct d3d12_shared_layout_facts *facts,
                         const struct pan_wddm_shared_head *head,
                         bool head_valid, bool shared_layout_match,
                         const char *diff, const void *heap_key,
                         struct d3d12_shared_plan *plan,
                         struct pan_wddm_shared_desc *desc)
{
   struct pan_wddm_shared_head zero_head;
   const char *field = NULL;
   const char *reason = NULL;
   uint64_t value = 0;
   uint64_t alloc_size;
   int shape;
   bool cross;

   memset(desc, 0, sizeof(*desc));
   desc->magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc->version = PAN_WDDM_SHARED_DESC_VERSION;
   desc->size = (uint16_t)sizeof(*desc);
   desc->compat_flags = 0;
   d3d12_shared_desc_fill_heap(desc, heap_desc);
   if (res_desc != NULL) {
      desc->flags |= PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
      d3d12_shared_desc_fill_resource(desc, res_desc);
      if (facts != NULL && res_desc->ResourceType != D3D12DDI_RT_BUFFER)
         d3d12_shared_desc_fill_layout(desc, facts);
      /* 绑定与杂项位由写的一侧算好交过去：缓冲的四个槽位、可显示纹理的解码与编码
       * 两位都在内，头部与描述块两处写的是同一组位。 */
      desc->bind_flags =
         d3d12_shared_bind_flags_possible(heap_desc, res_desc, facts);
   }

   /* 跨 API 位：形状可共享（UmdPolicy.h 的同一组规则）、布局与共用函数逐项相同、
    * 修饰符在可共享布局表内。头部有效与否则另按布局写。 */
   shape = res_desc != NULL && res_desc->ResourceType == D3D12DDI_RT_TEXTURE2D &&
           d3d12_shared_d3d11_shape(desc, NULL);
   cross = shape && shared_layout_match &&
           pan_wddm_shared_mod_find(desc->modifier) != NULL;
   if (cross)
      desc->flags |= PAN_WDDM_SHARED_DESC_F_CROSS_API;
   else if (shape && !shared_layout_match)
      D3D12_LOG_ONCE(diff != NULL ? diff : "shared layout differs",
                     "shared desc: heap %p resource desc %p: the image layout "
                     "differs from the layout the two frontends share (%s), "
                     "modifier=0x%016llx, the description block is written "
                     "without the cross-API bit",
                     heap_key, (const void *)res_desc,
                     diff != NULL ? diff : "no first difference reported",
                     (unsigned long long)desc->modifier);

   if (head_valid) {
      desc->flags |= PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
      memcpy(&zero_head, head, sizeof(zero_head));
   } else {
      memset(&zero_head, 0, sizeof(zero_head));
   }

   /* 跨 API 位还要求描述块自己能过打开方的逐字段核对：堆与图像都要放得进分配，
    * 修饰符在可共享布局表内。不过时清掉这一位并写出第一处原因。 */
   alloc_size = d3d12_heap_size_rounded(heap_desc->ByteSize);
   if ((desc->flags & PAN_WDDM_SHARED_DESC_F_CROSS_API) != 0) {
      unsigned char packed[PAN_WDDM_SHARED_PRIV_BYTES];

      pan_wddm_shared_priv_pack(&zero_head, desc, packed, sizeof(packed));
      if (!pan_wddm_shared_desc_check(
             packed + PAN_WDDM_SHARED_HEAD_BYTES,
             PAN_WDDM_SHARED_PRIV_BYTES - PAN_WDDM_SHARED_HEAD_BYTES, alloc_size,
             &field, &value, &reason)) {
         desc->flags &= ~PAN_WDDM_SHARED_DESC_F_CROSS_API;
         D3D12_LOG_ONCE(field != NULL ? field : "shared desc",
                        "shared desc: heap %p resource desc %p: the "
                        "description block fails the open check: %s=%llu (%s), "
                        "the cross-API bit is cleared",
                        heap_key, (const void *)res_desc,
                        field != NULL ? field : "description block",
                        (unsigned long long)value,
                        reason != NULL ? reason : "not checked");
      }
   }

   memset(plan->priv, 0, sizeof(plan->priv));
   pan_wddm_shared_priv_pack(&zero_head, desc, plan->priv,
                             sizeof(plan->priv));
   memset(&plan->extras, 0, sizeof(plan->extras));
   plan->extras.resource_private_data = plan->priv;
   plan->extras.resource_private_data_size = PAN_WDDM_SHARED_PRIV_BYTES;

   plan->active = true;
   plan->has_resource = res_desc != NULL;
   plan->head_valid = head_valid;
   plan->cross_api = (desc->flags & PAN_WDDM_SHARED_DESC_F_CROSS_API) != 0;
   plan->layout_class = desc->layout_class;
   plan->query_layout_class = desc->layout_class;
   plan->representable = pan_wddm_shared_mod_find(desc->modifier) != NULL;
   plan->modifier = desc->modifier;
   plan->image_size = desc->image_size;
   plan->plane_count = desc->plane_count;
   plan->row_pitch = desc->row_pitch;
   /* 应用显式要的行主序描述（带布局表）的片距与行距同取
    * d3d12_shared_row_major_pitch 交出的值（建出图像的子资源片距就是它）；其余
    * 描述为 0，描述块记的 slice_pitch 另是层距，两者不同。 */
   plan->slice_pitch = 0;
   if (res_desc != NULL && res_desc->ResourceType != D3D12DDI_RT_BUFFER &&
       d3d12_layout_rules_explicit_row_major(res_desc))
      (void)d3d12_shared_row_major_pitch(res_desc, NULL, &plan->slice_pitch);
   /* 这份记录描述的资源形状（建成后核对先比这一组）。 */
   plan->resource_type = desc->resource_type;
   plan->format = desc->format;
   plan->width = desc->width;
   plan->height = desc->height;
   /* 后端交回的行距除以它才是描述块的行距口径：u-interleaved 的后端按交错块的
    * 内部 tile 行距回答，其余布局与描述块同一口径。 */
   plan->pitch_tile_rows = 1;
   if (res_desc != NULL && res_desc->ResourceType != D3D12DDI_RT_BUFFER &&
       desc->layout_class == PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED) {
      const enum pipe_format pipe_format = d3d12_format_resource_pipe(
         (DXGI_FORMAT)res_desc->Format,
         ((unsigned)res_desc->Flags &
          (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0);

      plan->pitch_tile_rows = pan_u_interleaved_tile_size_el(pipe_format).height;
   }
   plan->mip_levels = desc->mip_levels;
   plan->layers = res_desc != NULL
                     ? d3d12_shared_texture_depth_or_layers(res_desc)
                     : 0;
   /* 整幅核对用的真实层数（建图像的 arrayLayers）：三维纹理的层数是 1（深度
    * 已计进 miptree），其余按 DepthOrArraySize。 */
   plan->array_layers = res_desc != NULL
                           ? d3d12_texture_rules_layer_count(res_desc)
                           : 0;

   d3d12_log_verbose(
      "shared desc: heap %p resource %p modifier=0x%016llx head=%s "
      "cross_api=%s (ByteSize=%llu, ResourceType=%u, %ux%u, mip %u)",
      heap_key, (const void *)res_desc,
      (unsigned long long)desc->modifier, head_valid ? "valid" : "zero",
      plan->cross_api ? "yes" : "no",
      (unsigned long long)desc->heap_byte_size, desc->resource_type,
      desc->width, desc->height, desc->mip_levels);
}

/* 纹理的布局事实：查询交回的大小、修饰符与布局比较回答，加上共用布局函数算出的
 * 行距、层距与平面 1 起点。out_explicit_usable 只在后端对这一形状与修饰符回答
 * "能用显式修饰符"时置真（视频与行主序不问，留假）。 */
static HRESULT
d3d12_shared_plan_texture(struct d3d12_device *dev,
                          const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                          const D3D12DDIARG_CREATERESOURCE_0109 *res_desc,
                          struct pan_wddm_shared_desc *desc,
                          struct d3d12_shared_layout_facts *facts,
                          struct d3d12_texture_info *out_info,
                          bool *out_explicit_usable)
{
   struct d3d12_image_params params;
   struct d3d12_texture_info info;
   struct pan_wddm_shared_layout_facts shared_facts;
   const char *shape_reason = NULL;
   enum mali_texture_dimension dim;
   enum pipe_format pipe_format;
   uint64_t recon_slice_bytes = 0;
   uint64_t arch;
   unsigned mask;
   unsigned layers;
   unsigned mips;
   uint32_t explicit_row_pitch = 0;
   bool is_video;
   bool row_major;
   bool depth_stencil;
   /* 按同一组建图参数重建（布局类别 4）：深度模板、一维、三维与多采样纹理。判定见
    * 下面算 is_video、dim 与 depth_stencil 之后的注释。 */
   bool rebuild;
   bool have_layout;
   HRESULT hr;

   memset(facts, 0, sizeof(*facts));
   memset(&info, 0, sizeof(info));
   *out_explicit_usable = false;

   /* 采样器反馈图（格式 189、190）不进共享描述：它的图像是本驱动私有的
    * R32G32_UINT 编码图（填充宽高、1 级 mip），描述块按 D3D 格式记布局、打开方
    * 按 D3D 格式重建图像，而这两种不透明格式没有 Vulkan 对应格式，打开方无法创建
    * 同一张图。这里不做普通纹理的图像查询（那一步会按格式 0 查询失败），写一行
    * 说明后按"不带资源"处理：调用方只写堆一段，资源照建，打开方拿到这样的描述块
    * 按"不带资源"拒绝。这是固定的设计结论，不是失败，写详细行；应用会建多张
    * 反馈图，同一原因只写第一次，之后只计数（计数返回 0 表示登记失败，仍然写
    * 出）。 */
   if (d3d12_feedback_is_format(res_desc->Format)) {
      if (d3d12_log_count(__func__, "sampler feedback map") <= 1)
         d3d12_log_verbose(
            "shared desc: resource desc %p: sampler feedback map (format %u, "
            "%llux%u, mips %u, array size %u) is not shared by layout; the "
            "normal image query is skipped and the shared description carries "
            "no resource",
            (const void *)res_desc, (unsigned)res_desc->Format,
            (unsigned long long)res_desc->Width, res_desc->Height,
            (unsigned)res_desc->MipLevels,
            (unsigned)res_desc->DepthOrArraySize);
      return E_FAIL;
   }

   /* CPU 可见堆上建立入口拒绝的描述（深度模板、多重采样）不做计划查询：线性
    * 图像无法创建这两类图像，建立入口随后按 E_NOTIMPL 拒绝并写出原因
    * （d3d12_layout_rules_cpu_visible_unsupported），这里先查一次后端只会多一次
    * 注定失败的查询。按"不带资源"交回，原因行由建立入口写。 */
   if (d3d12_heap_cpu_visible(heap_desc) &&
       d3d12_layout_rules_cpu_visible_unsupported(res_desc) != NULL)
      return E_FAIL;

   if (dev->backend == NULL || dev->backend->image_query == NULL) {
      D3D12_LOG_ONCE("no shared image backend",
                     "shared desc: this build has no image query backend, "
                     "resource desc %p (ResourceType=%u, %ux%u, format %u): "
                     "the shared description carries no resource",
                     (const void *)res_desc, (unsigned)res_desc->ResourceType,
                     (unsigned long long)res_desc->Width, res_desc->Height,
                     (unsigned)res_desc->Format);
      return E_FAIL;
   }

   is_video = d3d12_format_is_video(res_desc->Format);
   dim = d3d12_shared_texture_dim(res_desc->ResourceType);
   layers = d3d12_shared_texture_depth_or_layers(res_desc);
   mips = d3d12_texture_rules_mip_levels(res_desc);
   /* 只看应用显式要的行主序描述：运行时按分配信息回答填回的 `ROW_MAJOR`
    * 不带 `pRowMajorLayout`（见 d3d12_layout_rules.h 的说明），这类描述与普通
    * 描述一样按放置方式选布局。 */
   row_major = d3d12_layout_rules_explicit_row_major(res_desc);
   depth_stencil = ((unsigned)res_desc->Flags &
                    (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0;
   /* 可共享布局表只表达二维单采样的颜色布局，显式修饰符路线也只收二维单采样；
    * 其余形状（深度模板、一维、三维、多采样）写布局类别 4，由打开方按同一组
    * 建图参数重建。视频描述有自己的路线，不在此列。
    * 行主序路线只收应用显式要的行主序描述（带 `pRowMajorLayout`）；运行时按
    * 分配信息回答填回的 `ROW_MAJOR` 不带布局表，一维、三维颜色纹理因此与普通
    * 描述一样写类别 4（开发板实测：ResourceType=2 Width=256 Flags=0x10
    * Layout=1、ResourceType=4 32x32x4 同样）。二维单采样的颜色纹理走下面的
    * 普通路线：共享计划与建立入口按同一组掩码查询，建出同一张图像。 */
   rebuild = !is_video && !row_major &&
             (depth_stencil || res_desc->ResourceType != D3D12DDI_RT_TEXTURE2D ||
              res_desc->SampleDesc.Count > 1);
   pipe_format = d3d12_format_resource_pipe((DXGI_FORMAT)res_desc->Format,
                                            depth_stencil);

   /* 深度模板、一维、三维与多采样纹理按同一组建图参数重建：计划按普通掩码查询一次
    * （与不共享时同一次查询、同一组参数），把交回的修饰符、平面数与整幅大小记进
    * 描述块，布局类别记 4。打开方不按记下的布局重建，而是按还原的资源描述与堆的
    * CPUPageProperty 用同一组属性重算一遍，建成后要求这三项逐值相等（见
    * d3d12_shared_rules.h 的 d3d12_shared_open_plan 与 d3d12_texture.c 的
    * d3d12_texture_open）。
    *
    * 收这四种形状的原因：可共享布局表里的三种修饰符只表达二维单采样的颜色布局，
    * 显式修饰符路线也只收二维单采样（PanVK 的 panvk_d3d12_image_explicit_bad），
    * 而 D3D11 一侧本来就不共享深度模板、一维、三维与多采样纹理，跨 API 位对这四种
    * 形状本来就置不上。二维单采样颜色纹理仍按表里的修饰符记：它们要留给 D3D 用户态
    * 驱动按跨 API 位打开；PanVK 给它选了表外修饰符时同样写类别 4（见 0x51 一条之后
    * 的说明）。
    *
    * 查询只做一次，且用普通掩码；类别 4 也不按记下的布局打开。原因有两条。
    * 其一，可共享布局表不含深度格式的 AFBC 修饰符（开发板上是
    * 0x0800000000000041，按记录下来的布局打开，要先让每张深度纹理放弃 AFBC，才能
    * 把修饰符记成表内的布局，不共享的深度缓冲同样失去 AFBC。其二，
    * PanVK 的显式修饰符路线只收颜色格式，深度模板不能按显式修饰符建。
    * 按同一组参数重建不涉及这两条：查询与建图是同一组参数，
    * 查询的回答就是建成图像的布局，因此深度模板保留 AFBC，查询交回的三项只记入
    * 描述块供核对。AFBC 0x51 一条与显式修饰符查询都跳过：
    * 0x51 是给 D3D11 一侧扫描用的，深度模板不是 D3D11 可共享形状。
    *
    * 格式没有资源格式（DXGI_FORMAT_UNKNOWN 一类的取值）时不记资源：类别 4 的含义是
    * "打开方按同一组参数必能创建同一张图"，格式认不出时两侧都无法创建同一张图。
    * 这时写一行原因，描述块只写堆一段、资源按普通布局照建，打开方按"不带资源"
    * 拒绝。 */
   if (rebuild) {
      if (pipe_format == PIPE_FORMAT_NONE) {
         D3D12_LOG_ONCE("shared rebuild format",
                        "pfnCreateHeapAndResource: texture %s %llux%ux%u, mips "
                        "%u, samples %u, format %u: a texture is shared by "
                        "rebuilding the same image parameters only when its "
                        "format has a resource format; the texture uses the "
                        "normal layout and the shared description carries no "
                        "resource",
                        d3d12_shared_texture_type_name(res_desc->ResourceType),
                        (unsigned long long)res_desc->Width, res_desc->Height,
                        d3d12_shared_texture_depth(res_desc), mips,
                        res_desc->SampleDesc.Count, (unsigned)res_desc->Format);
         return E_FAIL;
      }
      mask = d3d12_layout_rules_layout_mask(
         res_desc, true, d3d12_heap_cpu_visible(heap_desc));
      d3d12_layout_rules_image_params(res_desc, mask, &params);
   } else if (is_video) {
      /* 视频只供参考的编码参考帧另按编码库算重建帧字节数，与建立入口同一条拒绝
       * 口径：库拒绝这个宽高时写原因并返回 E_INVALIDARG。 */
      if (((unsigned)res_desc->Flags &
           (unsigned)D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY) !=
          0) {
         int code = d3d12_video_enc_recon_slice_bytes(
            (unsigned)res_desc->Width, res_desc->Height, &recon_slice_bytes);

         if (code != 0) {
            D3D12_LOG_ONCE("shared video recon layout",
                           "shared desc: heap %p resource desc %p: the encoder "
                           "library rejects this size for the recon frame: "
                           "format %u, %llux%u (code %d), the shared "
                           "description carries no resource; the texture "
                           "entry's own check still rejects the resource",
                           NULL, (const void *)res_desc,
                           (unsigned)res_desc->Format,
                           (unsigned long long)res_desc->Width, res_desc->Height,
                           code);
            return E_INVALIDARG;
         }
      }
      d3d12_layout_rules_video_params(res_desc, recon_slice_bytes, &params);
   } else if (row_major) {
      /* 应用显式要的行主序描述建成的是线性图像，与建立入口走同一条路线：按
       * 显式线性修饰符查询，行距取 RowPitch。计划的行距与片距由
       * d3d12_shared_row_major_pitch 求出，与建成图像同一个值。 */
      uint64_t row_pitch;

      /* 行距与建图、核对取同一个函数交出的值，不直接读 RowPitch。 */
      (void)d3d12_shared_row_major_pitch(res_desc, &row_pitch, NULL);
      explicit_row_pitch = (uint32_t)row_pitch;
      d3d12_layout_rules_image_params(
         res_desc, D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER, &params);
      params.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
      params.row_pitch = explicit_row_pitch;
   } else {
      mask = d3d12_layout_rules_layout_mask(
         res_desc, true, d3d12_heap_cpu_visible(heap_desc));
      d3d12_layout_rules_image_params(res_desc, mask, &params);
   }

   hr = dev->backend->image_query(dev, &params, &info);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("shared image query failed",
                     "shared desc: heap %p resource desc %p: the image query "
                     "failed before the allocation was made (format %u, %llux%u, "
                     "mip %u, layout mask 0x%x, HRESULT 0x%08x), the shared "
                     "description carries no resource",
                     NULL, (const void *)res_desc, (unsigned)res_desc->Format,
                     (unsigned long long)res_desc->Width, res_desc->Height, mips,
                     params.layout_mask, (unsigned)hr);
      return hr;
   }
   if (!d3d12_shared_query_valid(&info)) {
      D3D12_LOG_ONCE("shared image query result",
                     "shared desc: heap %p resource desc %p: the backend "
                     "returned size=%llu, planes=%u, layout=0x%x for format %u, "
                     "the shared description carries no resource",
                     NULL, (const void *)res_desc, (unsigned long long)info.size,
                     info.plane_count, info.layout, (unsigned)res_desc->Format);
      return E_FAIL;
   }

   /* 按同一组建图参数重建的形状：记查询交回的三项（修饰符、平面数、整幅大小）与
    * 布局类别 4，三个布局字段记 0。0x51 一条与显式修饰符一问都不走（见本函数开头
    * 的说明），查询与建图是同一组参数，这一份就是建成图像的布局。 */
   if (rebuild) {
      d3d12_shared_rebuild_facts(&info, facts);
      *out_info = info;
      return S_OK;
   }

   /* 0x51 一条：PanVK 本来会按 AFBC 建、且满足可显示 AFBC 的条件（单 mip、单层、
    * 单采样、格式在内核能按 AFBC 建的七种里、D3D11 可共享形状，判定在
    * d3d12_shared_afbc_displayable，打开方选路线用同一个函数）时，按可显示 AFBC
    * 掩码再查一次，按交回的 0x51 建。查询失败时不强求，按未指定 0x51 的那次查询
    * 走（跨 API 位由布局比较回答决定）。这里填进 desc 的堆与资源两段只供判定，
    * 写描述块时整份重填。 */
   if (!is_video && info.layout == D3D12_IMAGE_LAYOUT_AFBC) {
      d3d12_shared_desc_fill_heap(desc, heap_desc);
      d3d12_shared_desc_fill_resource(desc, res_desc);
      desc->flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
      if (d3d12_shared_afbc_displayable(desc, &shape_reason)) {
         struct d3d12_image_params params_afbc = params;
         struct d3d12_texture_info info_afbc;

         params_afbc.layout_mask = D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC;
         params_afbc.row_pitch = 0;
         memset(&info_afbc, 0, sizeof(info_afbc));
         hr = dev->backend->image_query(dev, &params_afbc, &info_afbc);
         if (SUCCEEDED(hr) && d3d12_shared_query_valid(&info_afbc) &&
             info_afbc.layout == D3D12_IMAGE_LAYOUT_AFBC) {
            info = info_afbc;
         } else {
            d3d12_log_verbose(
               "shared desc: resource desc %p: the AFBC 0x51 query did not "
               "answer (HRESULT 0x%08x, layout=0x%x), the modifier PanVK chose "
               "is kept",
               (const void *)res_desc, (unsigned)hr, info_afbc.layout);
         }
      }
   }

   /* 二维单采样颜色纹理的修饰符不在可共享布局表内：PanVK 按普通掩码给不做 YTR 的
    * 格式（单、双通道与 sRGB，pan_afbc_can_ytr）选 AFBC 16x16 SPARSE
    * 0x0800000000000041，给立方纹理选 AFBC 的其它变体。表与显式修饰符路线都表达
    * 不了这张图，跨 API 位按表也置不上（D3D 用户态驱动本来打不开它），与深度模板
    * 同一理由写布局类别 4：查询与建图是同一组普通掩码参数，打开方按还原的资源描述
    * 重建出同一张图，不为共享让每张不共享的这类纹理放弃 AFBC。若这一支改用显式
    * 修饰符，后端按"不在表内"拒绝，描述块不带资源，D3D12 打开方返回 E_OUTOFMEMORY
    * （开发板实测 share_tex_fmt r8：64x64 R8_UNORM、
    * 0x0800000000000041；同一修饰符的深度纹理按类别 4 打开通过）。
    * 描述块写完由调用方按 D3D12 核对自核，核不过（例如修饰符不是线性也不是 ARM
    * 厂商号）时仍退回只写堆一段。 */
   if (!is_video && !row_major &&
       pan_wddm_shared_mod_find(info.modifier) == NULL) {
      D3D12_LOG_ONCE("shared rebuild off-table modifier",
                     "pfnCreateHeapAndResource: texture %s %llux%ux%u, mips %u, "
                     "samples %u, format %u (%s): modifier 0x%016llx is not in "
                     "the shareable layout table; the shared description uses "
                     "the D3D12 rebuild layout (opened by rebuilding the same "
                     "image parameters, the D3D11 side cannot open it)",
                     d3d12_shared_texture_type_name(res_desc->ResourceType),
                     (unsigned long long)res_desc->Width, res_desc->Height,
                     d3d12_shared_texture_depth(res_desc), mips,
                     res_desc->SampleDesc.Count, (unsigned)res_desc->Format,
                     util_format_name(pipe_format),
                     (unsigned long long)info.modifier);
      d3d12_shared_rebuild_facts(&info, facts);
      *out_info = info;
      return S_OK;
   }

   /* 其余提交纹理先问后端：这个形状能不能按显式修饰符建。不能用时描述块不带
    * 资源（不置 HAS_RESOURCE），资源按普通布局照建；打开方拿到这样的描述块按
    * "不带资源"拒绝。判定条件全部在后端（PanVK 一侧的显式修饰符资格与图像格式
    * 查询），这里只看回答与原因，不另写条件表。形状与原因写一条关键行，同一原因
    * 只写第一次；原因取后端交回的串，因此同一原因（例如一维与三维都是"显式修饰
    * 符图像是二维"）只有第一次写出。
    *
    * 应用显式要的行主序描述不问这一项：它的路线由描述本身定死（线性，见上
    * 一条），修饰符不是后端选的。走到这里的显式行主序描述是二维纹理（一维、
    * 三维在这上面写类别 4；运行时按分配信息填回的 `ROW_MAJOR` 不算 `row_major`，
    * 也按这一支问后端），显式线性对二维单子资源是有效路线；多 mip 或数组的二维
    * 行主序描述由打开方按隐式线性还原。 */
   if (!is_video && !row_major) {
      struct d3d12_image_params explicit_params = params;
      const char *reason = NULL;
      const char *why;

      explicit_params.layout_mask = D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER;
      explicit_params.modifier = info.modifier;
      explicit_params.row_pitch = (uint64_t)params.row_pitch;
      if (dev->backend->image_explicit_usable == NULL ||
          !dev->backend->image_explicit_usable(dev, &explicit_params, &reason)) {
         why = reason != NULL ? reason
                              : "the backend has no explicit modifier answer";
         D3D12_LOG_ONCE(why,
                        "pfnCreateHeapAndResource: texture %s "
                        "%llux%ux%u, mips %u, samples %u, format %u (%s): the "
                        "shared plan does not use an explicit modifier (%s); "
                        "the texture uses the normal layout and the shared "
                        "description carries no resource",
                        d3d12_shared_texture_type_name(res_desc->ResourceType),
                        (unsigned long long)res_desc->Width, res_desc->Height,
                        d3d12_shared_texture_depth(res_desc), mips,
                        res_desc->SampleDesc.Count, (unsigned)res_desc->Format,
                        util_format_name(pipe_format), why);
         return E_FAIL;
      }
      *out_explicit_usable = true;
   }

   facts->modifier = info.modifier;
   facts->image_size = info.size;
   facts->plane_count = info.plane_count;
   if (is_video) {
      facts->row_pitch = params.row_pitch;
      facts->slice_pitch = params.array_pitch;
      facts->plane1_offset =
         facts->plane_count > 1 ? params.plane_offset[1] : 0;
      facts->layout_class = PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR;
   } else {
      facts->layout_class = pan_wddm_shared_layout_class_of(info.modifier);
      arch = dev->arch_funcs != NULL ? dev->arch_funcs->arch : 0;
      if (arch == 0) {
         D3D12_LOG_ONCE("shared layout arch",
                        "shared desc: heap %p resource desc %p: the device has "
                        "no architecture for the shared layout function, the "
                        "shared description carries no resource",
                        NULL, (const void *)res_desc);
         return E_FAIL;
      }
      /* 共用布局函数按同一组属性算（pan_wddm_shared_layout_recompute，三个打开方
       * 重算时调同一个函数）：行主序描述带运行时交来的行距（查询与建图都按它
       * 落位，布局比较才是同一份），其余按自然布局。表外修饰符在上面已改写类别
       * 4；这里它仍拒绝时（这种格式没有布局），描述块不带资源，打开
       * 方按"不带资源"拒绝。两平面时共用布局函数逐平面按各平面自己的格式算，与
       * PanVK 的逐平面布局同一走法（深度模板在上面已退出，这里只作防线）。 */
      have_layout = pan_wddm_shared_layout_recompute(
         (unsigned)arch, pipe_format, dim, (unsigned)res_desc->Width,
         res_desc->Height, layers, mips, info.modifier, info.plane_count,
         explicit_row_pitch, &shared_facts);
      if (have_layout && row_major) {
         /* 行主序描述的行距与片距取建成图像所用的同一个值（运行时交了行主序布局
          * 时就是 RowPitch，例如 16 宽的 R8G8B8A8 要 256 而不是 64；没交时是按
          * 64 字节对齐的自然行距），与共用布局函数按同一显式行距算出的相同。 */
         (void)d3d12_shared_row_major_pitch(res_desc, &facts->row_pitch, NULL);
      } else if (have_layout) {
         facts->row_pitch = shared_facts.row_pitch;
      }
      if (!have_layout || facts->row_pitch == 0) {
         D3D12_LOG_ONCE("shared layout rejects",
                        "shared desc: heap %p resource desc %p: the shared "
                        "layout function rejects format %u, %llux%u, mip %u, "
                        "modifier 0x%016llx, planes %u (not in the shareable "
                        "layout table or no layout for this format), the shared "
                        "description carries no resource",
                        NULL, (const void *)res_desc,
                        (unsigned)res_desc->Format,
                        (unsigned long long)res_desc->Width,
                        res_desc->Height, mips,
                        (unsigned long long)info.modifier, info.plane_count);
         return E_FAIL;
      }
      /* 两平面的合计必须装进后端交回的整幅大小：平面 1 接在平面 0 之后。 */
      if (info.plane_count > 1 && shared_facts.image_size > info.size) {
         D3D12_LOG_ONCE("shared two-plane size",
                        "shared desc: heap %p resource desc %p: format %u, "
                        "%llux%u: plane 1 starts at %llu and the two planes take "
                        "%llu bytes, more than the image size %llu the backend "
                        "returned; the shared description carries no resource",
                        NULL, (const void *)res_desc,
                        (unsigned)res_desc->Format,
                        (unsigned long long)res_desc->Width, res_desc->Height,
                        (unsigned long long)shared_facts.plane1_offset,
                        (unsigned long long)shared_facts.image_size,
                        (unsigned long long)info.size);
         return E_FAIL;
      }
      facts->slice_pitch = shared_facts.slice_pitch;
      facts->plane1_offset = shared_facts.plane1_offset;
   }

   *out_info = info;
   return S_OK;
}

HRESULT
d3d12_shared_plan_create(struct d3d12_device *dev,
                         const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                         D3D12DDI_HRTRESOURCE hRTHeap,
                         const D3D12DDIARG_CREATERESOURCE_0109 *res_desc,
                         struct d3d12_shared_plan *out)
{
   struct pan_wddm_shared_desc desc;
   struct d3d12_shared_layout_facts facts;
   struct d3d12_texture_info info;
   struct pan_wddm_shared_head head;
   const char *field = NULL;
   const char *reason = NULL;
   uint64_t value = 0;
   bool head_valid = false;
   bool explicit_usable = false;
   HRESULT hr;

   memset(out, 0, sizeof(*out));
   memset(&desc, 0, sizeof(desc));
   memset(&facts, 0, sizeof(facts));
   memset(&info, 0, sizeof(info));

   if (heap_desc == NULL || hRTHeap.handle == NULL)
      return S_OK;
   if (((unsigned)heap_desc->Flags & (unsigned)D3D12DDI_HEAP_FLAG_PRIMARY) != 0)
      return S_OK;
   if (dev == NULL) {
      D3D12_LOG_ONCE("shared desc null device",
                     "shared desc: heap desc %p with hRTHeap=%p, the device is "
                     "NULL, no description block is written, return E_INVALIDARG "
                     "(0x80070057)",
                     (const void *)heap_desc, hRTHeap.handle);
      return E_INVALIDARG;
   }

   if (res_desc == NULL) {
      /* 只建堆：描述块只有堆一段，头部全 0。 */
      d3d12_shared_plan_finish(heap_desc, NULL, NULL, NULL, false, true, NULL,
                               hRTHeap.handle, out, &desc);
      return S_OK;
   }

   if (res_desc->ResourceType == D3D12DDI_RT_BUFFER) {
      /* 提交缓冲：描述块带缓冲描述，头部全 0。 */
      d3d12_shared_plan_finish(heap_desc, res_desc, NULL, NULL, false, true,
                               NULL, hRTHeap.handle, out, &desc);
      return S_OK;
   }

   hr = d3d12_shared_plan_texture(dev, heap_desc, res_desc, &desc, &facts,
                                  &info, &explicit_usable);
   if (FAILED(hr)) {
      /* 计划算不出（原因行已在上面写过）：不让一个可能永远不打开的描述块把
       * 普通纹理挡在创建外——描述块只写堆一段（不置 HAS_RESOURCE），资源照
       * 原样建；打开方拿到这样的描述块按"不带资源"拒绝。 */
      memset(&desc, 0, sizeof(desc));
      d3d12_shared_plan_finish(heap_desc, NULL, NULL, NULL, false, true,
                               NULL, hRTHeap.handle, out, &desc);
      return S_OK;
   }

   /* 按同一组建图参数重建（布局类别 4）：不写头部（内核读的 RKG_SURF_PRIV 只描述
    * 线性与 AFBC 0x51 的二维表面），描述块写完自核一遍——这份块只由 D3D12 用户态
    * 驱动写与读，写坏了当场退回只写堆一段，资源照建。跨 API 位由
    * d3d12_shared_plan_finish 仍然判：深度模板、一维、三维与多采样纹理都不是 D3D11
    * 可共享形状，修饰符也不在可共享布局表内，这一位置不上。 */
   if (facts.layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD) {
      d3d12_shared_plan_finish(heap_desc, res_desc, &facts, NULL, false,
                               info.shared_layout_match, info.shared_layout_diff,
                               hRTHeap.handle, out, &desc);
      if (!pan_wddm_shared_desc_check_d3d12(
             out->priv + PAN_WDDM_SHARED_HEAD_BYTES,
             PAN_WDDM_SHARED_PRIV_BYTES - PAN_WDDM_SHARED_HEAD_BYTES,
             d3d12_heap_size_rounded(heap_desc->ByteSize), &field, &value,
             &reason)) {
         D3D12_LOG_ONCE(field != NULL ? field : "shared rebuild",
                        "shared desc: heap %p resource desc %p: the rebuild "
                        "description fails its own check: "
                        "%s=%llu (%s), the shared description carries no resource",
                        hRTHeap.handle, (const void *)res_desc,
                        field != NULL ? field : "description block",
                        (unsigned long long)value,
                        reason != NULL ? reason : "not checked");
         memset(&desc, 0, sizeof(desc));
         d3d12_shared_plan_finish(heap_desc, NULL, NULL, NULL, false, true, NULL,
                                  hRTHeap.handle, out, &desc);
         return S_OK;
      }
      out->query_layout_class = PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD;
      out->explicit_route = false;
      out->representable = false;
      return S_OK;
   }

   head_valid = d3d12_shared_head_plan(heap_desc, res_desc, &facts, &head) != 0;
   d3d12_shared_plan_finish(heap_desc, res_desc, &facts, &head, head_valid,
                            info.shared_layout_match, info.shared_layout_diff,
                            hRTHeap.handle, out, &desc);
   out->query_layout_class = d3d12_shared_class_from_query(info.layout);
   /* 显式修饰符路线只给后端答过"能用"的纹理：缓冲与只建堆的记录修饰符为 0，与
    * 线性同值，representable 为真，但它们没有问过后端，不能让放进同一堆的纹理
    * 按这份记录发显式修饰符查询。 */
   out->explicit_route = explicit_usable && out->representable;
   return S_OK;
}

void
d3d12_shared_plan_displayable(
   const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
   const D3D12DDIARG_CREATERESOURCE_0109 *res_desc,
   const struct pan_wddm_shared_head *head, uint64_t modifier,
   uint64_t image_size, uint64_t row_pitch, unsigned plane_count,
   bool shared_layout_match, const char *diff, const void *heap_key,
   struct d3d12_shared_plan *out)
{
   struct pan_wddm_shared_desc desc;
   struct d3d12_shared_layout_facts facts;
   struct pan_wddm_shared_head head_copy;

   memset(out, 0, sizeof(*out));
   memset(&desc, 0, sizeof(desc));
   memset(&facts, 0, sizeof(facts));
   memset(&head_copy, 0, sizeof(head_copy));
   if (head != NULL)
      memcpy(&head_copy, head, sizeof(head_copy));

   facts.modifier = modifier;
   facts.image_size = image_size;
   facts.row_pitch = row_pitch;
   facts.plane_count = plane_count;
   /* 可显示资源只用线性与 AFBC 0x51，两者都在可共享布局表内。 */
   facts.layout_class = pan_wddm_shared_layout_class_of(modifier);

   d3d12_shared_plan_finish(
      heap_desc, res_desc, &facts, &head_copy,
      head != NULL && head->magic == PAN_WDDM_SHARED_HEAD_MAGIC &&
         head->version == PAN_WDDM_SHARED_HEAD_VERSION,
      shared_layout_match, diff, heap_key, out, &desc);
}

void
d3d12_shared_plan_to_heap_shared(const struct d3d12_shared_plan *plan,
                                 struct d3d12_heap_shared *out)
{
   memset(out, 0, sizeof(*out));
   if (plan == NULL || !plan->active)
      return;
   out->has_resource = plan->has_resource;
   out->head_valid = plan->head_valid;
   out->representable = plan->representable;
   out->explicit_route = plan->explicit_route;
   out->layout_class = plan->query_layout_class;
   out->modifier = plan->modifier;
   out->image_size = plan->image_size;
   out->plane_count = plan->plane_count;
   out->row_pitch = plan->row_pitch;
   out->slice_pitch = plan->slice_pitch;
   out->pitch_tile_rows = plan->pitch_tile_rows;
   out->mip_levels = plan->mip_levels;
   out->layers = plan->layers;
   out->array_layers = plan->array_layers;
   out->resource_type = plan->resource_type;
   out->format = plan->format;
   out->width = plan->width;
   out->height = plan->height;
}

/* 核对不符或核不了时把堆对象的共享记录标成"不按布局打开"：描述块在建分配时
 * 已随资源级私有数据交给运行时，那一份不能重写；这一份是本驱动建纹理与同
 * 设备打开时读的记录，has_resource 清 0 后 d3d12_heap_shared 返回空，与
 * "描述块不带资源"同一语义。shared 指向堆对象自己的字段，对象本身可变，
 * const 只是 d3d12_heap_shared 读接口的约定。 */
void
d3d12_shared_mark_not_openable(const struct d3d12_heap_shared *shared)
{
   if (shared == NULL)
      return;
   ((struct d3d12_heap_shared *)shared)->has_resource = false;
}

HRESULT
d3d12_shared_verify_image(struct d3d12_device *dev, void *image,
                          const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                          bool committed,
                          const struct d3d12_heap_shared *shared,
                          const struct d3d12_texture_info *built)
{
   struct d3d12_texture_subresource_info sub;
   struct d3d12_texture_info no_built;
   uint64_t actual_size;
   uint64_t plane_size;
   unsigned plane;
   unsigned plane_count;
   unsigned last_mip;
   unsigned last_layer;
   bool row_major;
   bool expected_afbc;
   bool actual_afbc;
   HRESULT hr;

   if (shared == NULL || !shared->has_resource)
      return S_OK;
   /* 这份记录只描述与堆一起建的那个资源：同一堆里另放的资源没有自己的资源级
    * 私有数据，它的行距与大小不是这一份记录里的值。记录与本次建的资源不符时
    * 不核也不改记录（核不符会把那个资源的记录错误地标成不可打开）。 */
   if (!d3d12_shared_record_is_resource(shared, desc, committed))
      return S_OK;
   /* 布局类别 4（深度模板、一维、三维与多采样按同一组参数重建）只比建图像所用那
    * 一次查询的回答与记录的三项：修饰符、平面数与整幅大小。打开方按同一组参数重建
    * 之后也按这三项与描述块比（d3d12_texture_open），两侧同一组比较。后面的 AFBC
    * 类别、mip 0 行距与整幅重算三段都不适用：类别 4 行距记 0，整幅大小取的就是查询
    * 的回答。 */
   if (shared->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD) {
      if (built == NULL) {
         /* 调用方总把建图像那一次的查询回答传进来；没有回答时核不了，按三项都
          * 比不上处理（写出的实际值是 0）。 */
         memset(&no_built, 0, sizeof(no_built));
         built = &no_built;
      }
      plane_count = shared->plane_count != 0 ? shared->plane_count : 1;
      if (built->modifier != shared->modifier ||
          (built->plane_count != 0 ? built->plane_count : 1) != plane_count ||
          built->size != shared->image_size) {
         D3D12_LOG_ONCE(
            "shared verify rebuild",
            "pfnCreateHeapAndResource: image %p: the built image has modifier "
            "0x%016llx, %u planes, %llu bytes; the shared plan records "
            "0x%016llx, %u planes, %llu bytes; the shared description is marked "
            "not openable and the resource stays created",
            image, (unsigned long long)built->modifier,
            built->plane_count != 0 ? built->plane_count : 1,
            (unsigned long long)built->size,
            (unsigned long long)shared->modifier, plane_count,
            (unsigned long long)shared->image_size);
         d3d12_shared_mark_not_openable(shared);
      }
      return S_OK;
   }
   row_major = d3d12_layout_rules_explicit_row_major(desc);
   if (dev == NULL || dev->backend == NULL ||
       dev->backend->image_subresource == NULL) {
      D3D12_LOG_ONCE("shared verify no subresource",
                     "pfnCreateHeapAndResource: the shared description of image "
                     "%p cannot be checked: the backend has no image subresource "
                     "entry; the shared description is marked not openable and "
                     "the resource stays created",
                     image);
      d3d12_shared_mark_not_openable(shared);
      return S_OK;
   }

   hr = dev->backend->image_subresource(dev, image, 0, 0, 0, &sub);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("shared verify subresource failed",
                     "pfnCreateHeapAndResource: querying the layout of image %p "
                     "failed (HRESULT 0x%08x), the shared description cannot be "
                     "checked; it is marked not openable and the resource "
                     "stays created",
                     image, (unsigned)hr);
      d3d12_shared_mark_not_openable(shared);
      return S_OK;
   }

   expected_afbc = shared->layout_class == PAN_WDDM_SHARED_LAYOUT_AFBC;
   actual_afbc = sub.afbc_header_size != 0;
   if (expected_afbc != actual_afbc) {
      D3D12_LOG_ONCE("shared verify afbc",
                     "pfnCreateHeapAndResource: image %p: the built image has "
                     "AFBC header size=%llu, the shared plan modifier=0x%016llx "
                     "asks %s; the shared description is marked not openable "
                     "and the resource stays created",
                     image, (unsigned long long)sub.afbc_header_size,
                     (unsigned long long)shared->modifier,
                     expected_afbc ? "AFBC" : "no AFBC header");
      d3d12_shared_mark_not_openable(shared);
      return S_OK;
   }

   plane_count = shared->plane_count != 0 ? shared->plane_count : 1;
   if (!expected_afbc && shared->representable) {
      if (plane_count > 1) {
         /* 两平面（只有视频：深度模板的描述块不带资源）：行距与平面偏移由视频
          * 布局定（建立入口按同一份布局建），这里不核行距。改核平面 0 的起点与
          * 大小（合计的一部分），各平面的整幅末尾由下面的合计核对一起核。 */
         if (sub.offset != 0 || sub.size == 0 ||
             sub.offset + sub.size > shared->image_size) {
            D3D12_LOG_ONCE("shared verify plane 0",
                           "pfnCreateHeapAndResource: image %p: plane 0 starts "
                           "at %llu with %llu bytes, the shared plan asks an "
                           "image of %llu bytes; the shared description is "
                           "marked not openable and the resource stays created",
                           image, (unsigned long long)sub.offset,
                           (unsigned long long)sub.size,
                           (unsigned long long)shared->image_size);
            d3d12_shared_mark_not_openable(shared);
            return S_OK;
         }
      } else {
         /* 后端交回的行距按布局类别换到描述块口径：u-interleaved 交的是 16x16
          * 交错块的内部 tile 行距，除以一块的元素行数得到描述块记的 WSI 行距
          * （256 宽的 R8G8B8A8 是 16384 / 16 = 1024）；线性与 AFBC 同一口径，
          * 除数为 1。 */
         uint64_t actual_pitch = sub.row_pitch;

         if (shared->pitch_tile_rows > 1) {
            /* 截断后可能正好等于计划值：不是块高的整数倍时直接按行距不符拒。 */
            if ((sub.row_pitch % shared->pitch_tile_rows) != 0) {
               D3D12_LOG_ONCE("shared verify row pitch",
                              "pfnCreateHeapAndResource: image %p: the built image "
                              "has row pitch %llu, which is not a multiple of the "
                              "u-interleaved tile height %u (modifier=0x%016llx); "
                              "the shared description is marked not openable and "
                              "the resource stays created",
                              image, (unsigned long long)sub.row_pitch,
                              shared->pitch_tile_rows,
                              (unsigned long long)shared->modifier);
               d3d12_shared_mark_not_openable(shared);
               return S_OK;
            }
            actual_pitch = sub.row_pitch / shared->pitch_tile_rows;
         }
         if (actual_pitch != shared->row_pitch) {
            D3D12_LOG_ONCE("shared verify row pitch",
                           "pfnCreateHeapAndResource: image %p: the built image "
                           "has row pitch %llu (WSI %llu), the shared plan asks "
                           "%llu (modifier=0x%016llx); the shared description is "
                           "marked not openable and the resource stays created",
                           image, (unsigned long long)sub.row_pitch,
                           (unsigned long long)actual_pitch,
                           (unsigned long long)shared->row_pitch,
                           (unsigned long long)shared->modifier);
            d3d12_shared_mark_not_openable(shared);
            return S_OK;
         }
         /* 行主序描述另核片距：计划与建图用同一个函数求出的那个值（mip 0 的子
          * 资源字节跨度）。其余布局的片距不核：多 mip 与多层的层距里含各级与
          * 各层的自然字节，与 mip 0 的片距不是同一个量。 */
         if (row_major && sub.depth_pitch != shared->slice_pitch) {
            D3D12_LOG_ONCE("shared verify slice pitch",
                           "pfnCreateHeapAndResource: image %p: the built image "
                           "has slice pitch %llu, the shared plan asks %llu "
                           "(modifier=0x%016llx); the shared description is "
                           "marked not openable and the resource stays created",
                           image, (unsigned long long)sub.depth_pitch,
                           (unsigned long long)shared->slice_pitch,
                           (unsigned long long)shared->modifier);
            d3d12_shared_mark_not_openable(shared);
            return S_OK;
         }
      }
   }

   /* 描述块带不了的修饰符只核 AFBC 类别：这一份描述块打开方会按原因拒绝，行距与
    * 大小没有可比的对象。 */
   if (!shared->representable)
      return S_OK;

   /* 图像大小两边取同一个口径：后端交回的整幅大小。计划的 image_size 是
    * image_query 按整幅内存要求交回的各平面合计（PanVK 即
    * panvk_GetImageMemoryRequirements2 的求法：各平面"切片起点 + 层距 × 层数"
    * 再按 4 KiB 页对齐，取最大）；这里把各平面子资源查询交回的平面起点与层距
    * 按同一求法重算——层距里已经含本层全部 mip 的自然字节，4 KiB 对齐就是每
    * 平面的页尾，所以 mip 与层不缺项、页尾对齐不计两遍。视频线性是显式布局，
    * 它的整幅大小没有页尾对齐（按"末级末层子资源的自然末尾"取）。 */
   last_mip = shared->mip_levels != 0 ? shared->mip_levels - 1 : 0;
   last_layer = shared->array_layers != 0 ? shared->array_layers - 1 : 0;
   actual_size = 0;
   for (plane = 0; plane < plane_count; plane++) {
      if (shared->layout_class == PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR) {
         hr = dev->backend->image_subresource(dev, image, plane, last_mip,
                                              last_layer, &sub);
      } else if (plane != 0) {
         hr = dev->backend->image_subresource(dev, image, plane, 0, 0, &sub);
      } else {
         hr = S_OK;
      }
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("shared verify subresource failed",
                        "pfnCreateHeapAndResource: querying the layout of image %p "
                        "plane %u failed (HRESULT 0x%08x), the shared description "
                        "cannot be checked; it is marked not openable and the "
                        "resource stays created",
                        image, plane, (unsigned)hr);
         d3d12_shared_mark_not_openable(shared);
         return S_OK;
      }
      if (shared->layout_class == PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR)
         plane_size = sub.offset + sub.size;
      else
         plane_size =
            sub.offset + ALIGN_POT((uint64_t)sub.array_pitch *
                                      (uint64_t)shared->array_layers,
                                   4096);
      if (plane_size > actual_size)
         actual_size = plane_size;
   }

   if (actual_size != shared->image_size) {
      D3D12_LOG_ONCE("shared verify image size",
                     "pfnCreateHeapAndResource: image %p: the built image "
                     "occupies %llu bytes across %u planes (mips=%u, "
                     "layers=%u), the shared plan asks %llu; the shared "
                     "description is marked not openable and the resource "
                     "stays created",
                     image, (unsigned long long)actual_size, plane_count,
                     shared->mip_levels, shared->layers,
                     (unsigned long long)shared->image_size);
      d3d12_shared_mark_not_openable(shared);
      return S_OK;
   }

   return S_OK;
}

/* ---- 打开方 ----------------------------------------------------------------- */

/* 打开方的拒绝行：对象（两个句柄）、字段、取值与原因，一行写全。同一原因只写
 * 第一次，key 取原因短语（不同原因各写一次）。 */
static void
d3d12_shared_open_reject(const char *key, const D3D12DDIARG_OPENHEAP_0003 *args,
                         const char *field, unsigned long long value,
                         const char *reason)
{
   D3DKMT_HANDLE h_allocation = 0;
   D3DKMT_HANDLE h_km = 0;
   unsigned alloc_priv_size = 0;
   unsigned alloc_magic = 0;

   if (args != NULL) {
      h_km = args->hKMResource.handle;
      if (args->pOpenAllocationInfo != NULL && args->NumAllocations != 0) {
         h_allocation = args->pOpenAllocationInfo[0].hAllocation;
         alloc_priv_size = args->pOpenAllocationInfo[0].PrivateDriverDataSize;
         /* 第一项分配私有数据的首 4 字节（'AKGR' 是本驱动的分配私有数据），
          * 用来区分来源；不够 4 字节时写 0。 */
         if (args->pOpenAllocationInfo[0].pPrivateDriverData != NULL &&
             alloc_priv_size >= sizeof(uint32_t))
            memcpy(&alloc_magic,
                   args->pOpenAllocationInfo[0].pPrivateDriverData,
                   sizeof(uint32_t));
      }
   }
   D3D12_LOG_ONCE(key,
                  "pfnOpenHeapAndResource: opened heap rejected: "
                  "hAllocation=0x%08x hKMResource=0x%08x: %s=%llu (%s), "
                  "NumAllocations=%u PrivateDriverDataSize=%u, allocation "
                  "PrivateDriverDataSize=%u magic=0x%08x, return "
                  "E_OUTOFMEMORY (0x8007000e)",
                  (unsigned)h_allocation, (unsigned)h_km,
                  field != NULL ? field : "pOpenHeap", value,
                  reason != NULL ? reason : "the open arguments are not usable",
                  args != NULL ? args->NumAllocations : 0,
                  args != NULL ? args->PrivateDriverDataSize : 0,
                  alloc_priv_size, alloc_magic);
}

/*
 * 打开 Vulkan 导出的分配时核运行时一侧：
 *   1. 第一次写一行本进程装载的 D3D12Core.dll（路径、版本、在运行时私有数据的
 *      版本表里属于哪一档：核实、同族未核实修订号、表外，见
 *      pan_wddm_rt_priv_runtime_class）。导出方按自己的系统运行时写那份数据，
 *      打开方装载的可以是另一份（例如应用带的 Agility 运行时），这一行用来对照。
 *   2. 运行时交来的形态与描述块不符（pan_wddm_rt_priv_open_shape_mismatch）时写
 *      一行原因：字段、两边的取值与本进程运行时的版本。打开仍然进行，不改返回值。
 * 版本第一次取时读已映射模块的版本资源，不读文件（pan_wddm_rt_version.h）。
 */
static void
d3d12_shared_open_check_runtime(const D3D12DDIARG_OPENHEAP_0003 *args,
                                const struct pan_wddm_shared_desc *desc,
                                bool has_resource)
{
   const struct pan_wddm_rt_version *v =
      pan_wddm_rt_version_get(PAN_WDDM_RT_VERSION_LOADED);
   const struct pan_wddm_rt_known_runtime *ref = NULL;
   const char *field = NULL;
   const char *reason;
   char version[64];

   if (v->found) {
      /* 三档：核实写 "in … : <名>"；同族写 "not in …, same family as <名>
       * (only the revision differs)"；表外写 "not in …" */
      const enum pan_wddm_rt_runtime_class cls =
         pan_wddm_rt_priv_runtime_class(v->ms, v->ls, &ref);
      const bool verified = cls == PAN_WDDM_RT_RUNTIME_VERIFIED;
      const bool family = cls == PAN_WDDM_RT_RUNTIME_SAME_FAMILY;

      snprintf(version, sizeof(version), "%u.%u.%u.%u",
               PAN_WDDM_RT_VERSION_PARTS(v->ms, v->ls));
      d3d12_log_first(
         "pfnOpenHeapAndResource", "D3D12Core version",
         "pfnOpenHeapAndResource: memory exported by Vulkan is opened by "
         "D3D12Core.dll \"%s\" %s (ms=0x%08x ls=0x%08x), %s the verified table "
         "of the runtime private data format%s%s%s",
         v->path, version, (unsigned)v->ms, (unsigned)v->ls,
         verified ? "in" : "not in",
         verified ? ": " : family ? ", same family as " : "",
         ref != NULL ? ref->name : "",
         family ? " (only the revision differs)" : "");
   } else {
      snprintf(version, sizeof(version), "unknown");
      d3d12_log_first(
         "pfnOpenHeapAndResource", "D3D12Core version",
         "pfnOpenHeapAndResource: memory exported by Vulkan is opened, the "
         "version of this process's D3D12Core.dll \"%s\" cannot be read (%s "
         "failed, error=%lu)",
         v->path, v->failed_step != NULL ? v->failed_step : "?", v->error);
   }

   reason = pan_wddm_rt_priv_open_shape_mismatch(desc, has_resource, &field);
   if (reason == NULL)
      return;
   D3D12_LOG_ONCE(
      reason,
      "pfnOpenHeapAndResource: hAllocation=0x%08x hKMResource=0x%08x: "
      "description %s=%u, runtime hResource=NULL: %s; runtime private data "
      "format may differ (D3D12Core %s)",
      args->pOpenAllocationInfo != NULL && args->NumAllocations != 0
         ? (unsigned)args->pOpenAllocationInfo[0].hAllocation
         : 0u,
      (unsigned)args->hKMResource.handle, field, desc->resource_type, reason,
      version);
}

HRESULT
d3d12_shared_open(struct d3d12_device *dev,
                  const D3D12DDIARG_OPENHEAP_0003 *args,
                  D3D12DDI_HHEAP hHeap,
                  D3D12DDI_HRESOURCE hResource)
{
   struct d3d12_shared_open_input in;
   struct d3d12_shared_open_plan plan;
   struct d3d12_shared_error err;
   const RKG_ALLOC_PRIV2 *alloc_priv;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HDEVICE hDevice;
   struct d3d12_heap *heap;
   struct d3d12_resource *resource = NULL;
   D3DKMT_HANDLE h_allocation = 0;
   D3DKMT_HANDLE h_km = 0;
   unsigned alloc_flags;
   bool no_mmap;
   HRESULT hr;

   if (args == NULL) {
      D3D12_LOG_ONCE("open args NULL",
                     "pfnOpenHeapAndResource: opened heap rejected: pOpenHeap "
                     "is NULL, return E_OUTOFMEMORY (0x8007000e)");
      return E_OUTOFMEMORY;
   }
   h_km = args->hKMResource.handle;
   if (args->pOpenAllocationInfo != NULL && args->NumAllocations != 0)
      h_allocation = args->pOpenAllocationInfo[0].hAllocation;

   memset(&in, 0, sizeof(in));
   in.num_allocations = args->NumAllocations;
   in.allocation_info_present = args->pOpenAllocationInfo != NULL;
   in.first_allocation = (unsigned long long)h_allocation;
   in.priv = args->pPrivateDriverData;
   in.priv_size = args->PrivateDriverDataSize;
   if (args->pOpenAllocationInfo != NULL && args->NumAllocations != 0) {
      in.alloc_priv = args->pOpenAllocationInfo[0].pPrivateDriverData;
      in.alloc_priv_size = args->pOpenAllocationInfo[0].PrivateDriverDataSize;
   }

   if (!d3d12_shared_open_plan(&in, &plan, &err)) {
      d3d12_shared_open_reject(err.reason != NULL ? err.reason : err.field,
                               args, err.field, err.value, err.reason);
      return err.hr;
   }

   if (plan.from_desc &&
       (plan.desc.flags & PAN_WDDM_SHARED_DESC_F_VK_EXPORT) != 0)
      d3d12_shared_open_check_runtime(args, &plan.desc,
                                      hResource.pDrvPrivate != NULL);

   if (hResource.pDrvPrivate != NULL && !plan.has_resource) {
      d3d12_shared_open_reject(
         "open resource without description", args, "PrivateDriverDataSize",
         in.priv_size,
         "the open gave resource private memory but the description block "
         "carries no resource");
      return E_OUTOFMEMORY;
   }

   /* 堆描述取计划里的原值（节点掩码本驱动只有一个节点，写 1）。 */
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = plan.heap.byte_size;
   heap_desc.Alignment = plan.heap.alignment;
   heap_desc.MemoryPool = (D3D12DDI_MEMORY_POOL)plan.heap.memory_pool;
   heap_desc.CPUPageProperty =
      (D3D12DDI_CPU_PAGE_PROPERTY)plan.heap.cpu_page_property;
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)plan.heap.flags;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   /* 借来的分配的大小取 RKG_ALLOC_PRIV2.Size（分配的真实字节数），不取描述块的
    * ByteSize。no_mmap 按分配私有标志：带 NO_CPU_VISIBLE 或 SCANOUT 的分配不给
    * 它建 CPU 映射。
    *
    * 这是别的进程或另一种 API 建的分配，本进程不拆它。运行时堆资源句柄由打开
    * 入口在整个打开成功之后交给堆对象（d3d12_heap_adopt_open），堆销毁时只按它
    * 关本进程的这次打开。 */
   alloc_priv = (const RKG_ALLOC_PRIV2 *)in.alloc_priv;
   alloc_flags = (unsigned)alloc_priv->Base.Flags;
   no_mmap = (alloc_flags &
              (unsigned)(RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE |
                         RKG_ALLOC_PRIV_F_SCANOUT)) != 0;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   hr = d3d12_heap_open(hDevice, hHeap, &heap_desc, h_allocation, h_km,
                        plan.alloc_size, alloc_flags, no_mmap);
   if (FAILED(hr))
      return E_OUTOFMEMORY;

   heap = (struct d3d12_heap *)hHeap.pDrvPrivate;
   if (hResource.pDrvPrivate != NULL) {
      /* 缓冲走资源模块的打开入口（偏移 0、宽度取描述块）；纹理按计划的布局
       * 路线在打开的堆上建图像（描述块的来源与只有头部的来源都走这条路）。 */
      if (plan.resource.type == D3D12DDI_RT_BUFFER)
         hr = d3d12_resource_open(hDevice, hHeap, &plan, h_km, hResource);
      else
         hr = d3d12_texture_open(dev, heap, &plan, h_km,
                                 (struct d3d12_resource *)hResource.pDrvPrivate);
      if (FAILED(hr)) {
         /* 相反次序：资源失败拆掉刚打开的堆（只放内存对象，这次打开还没交给
          * 堆对象，仍归运行时）。 */
         d3d12_heap_destroy(hDevice, hHeap);
         return E_OUTOFMEMORY;
      }
      resource = (struct d3d12_resource *)hResource.pDrvPrivate;
   }

   d3d12_log_first(
      "pfnOpenHeapAndResource", "opened",
      "pfnOpenHeapAndResource: opened: hAllocation=0x%08x hKMResource=0x%08x "
      "source=%s heap(ByteSize=%llu Flags=0x%08x MemoryPool=%u "
      "CPUPageProperty=%u GPU address=0x%016llx) resource=%s(ResourceType=%u "
      "Width=%llu Format=%u Flags=0x%08x) InitialResourceState=%u",
      (unsigned)h_allocation, (unsigned)h_km,
      d3d12_shared_open_source_name(&plan),
      (unsigned long long)plan.heap.byte_size, plan.heap.flags,
      plan.heap.memory_pool, plan.heap.cpu_page_property,
      (unsigned long long)d3d12_heap_address(heap),
      resource != NULL
         ? (plan.resource.type == D3D12DDI_RT_BUFFER ? "buffer" : "texture")
         : "none",
      resource != NULL ? plan.resource.type : 0u,
      resource != NULL ? (unsigned long long)plan.resource.width : 0ull,
      resource != NULL ? plan.resource.format : 0u,
      resource != NULL ? plan.resource.flags : 0u,
      (unsigned)args->InitialResourceState);
   d3d12_log_verbose(
      "pfnOpenHeapAndResource: opened detail: heap %p memory %p buffer %p "
      "size=%llu; resource %p type=%u Width=%llu; allocation private "
      "flags=0x%04x no CPU mapping=%s",
      (void *)heap, d3d12_heap_memory(heap), d3d12_heap_backend_buffer(heap),
      (unsigned long long)d3d12_heap_byte_size(heap), (void *)resource,
      resource != NULL ? plan.resource.type : 0u,
      resource != NULL ? (unsigned long long)plan.resource.width : 0ull,
      alloc_flags, no_mmap ? "yes" : "no");
   return S_OK;
}
