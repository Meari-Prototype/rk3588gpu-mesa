/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-TEX-INTOP
 *
 * 把 D3D12 的纹理建成 PanVK 的图像：修饰符（线性、u-interleaved、AFBC）、
 * 平面、大小与子资源布局都由 PanVK 的 panvk_image_init 决定，D3D12 前端经
 * panvk_d3d12.h（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）的六个入口使用
 * 本文件。声明、每个入口的返回值含义与两侧共用的约定在 panvk_d3d12.h 的
 * "纹理"一节；所有权与失败收尾在 rk3588gpu-win/docs/d3d12/textures/image-interop/。
 *
 * 查询与建立走同一套判定：先经 panvk_GetPhysicalDeviceImageFormatProperties2
 * 判可建，再由 panvk_image_init 建布局。查询按 panvk_GetDeviceImageSubresource
 * LayoutKHR 的写法建临时图像（不建 Vulkan 对象），另检查 panvk_image_init 的
 * 返回值——那一入口不检查。修饰符的选择随布局类别掩码
 * 走 panvk_image_get_mod 的路线：全允许按缺省路线（可以选中 AFBC；可变格式的
 * 格式列表与图像格式的压缩模式不同、或没有格式列表时改按去 AFBC 的列表），
 * 仅线性按线性 tiling，去 AFBC 按修饰符列表 {u-interleaved, 线性}——列表里的
 * 线性是作为最后的处理的一项，修饰符选择因此到不了 PanVK 只有 assert 的路
 * （panvk_image.c 的 panvk_image_get_mod_from_list）。两个可显示掩码由本文件
 * 指定修饰符（AFBC 16×16 的列表、显式线性加行距），显示控制器才能扫描；
 * 显式修饰符掩码按前端转交的一个修饰符建（线性带行距时是显式修饰符，其余是
 * 只含这一项的列表），跨 API 共享的纹理据此重建 PanVK 自己选出的布局。这三条
 * 路线的列表都只有一项、显式路线另有一组 assert，建之前先经
 * panvk_d3d12_image_*_bad 与 _unusable 判一遍，不能建时写原因返回失败。
 *
 * 查询交回的图像信息带修饰符原值与"布局是否与两个前端共用的布局函数
 * （lib/pan_wddm_shared_layout.h）相同"，建立之后按同一组比较核一次。
 *
 * 本文件只被 D3D12 驱动调用，编进 d3d12/meson.build 的 libd3d12_panvk_dev
 * （不进 libpanvk：Vulkan 驱动那一档的编译单元一个也不多）。Vulkan 驱动
 * 那一档没有调用方，行为不因本文件改变。
 */

#include <stdio.h>
#include <string.h>

#include "util/macros.h"
#include "util/u_atomic.h"

#include "vk_format.h"
#include "vk_image.h"
#include "vk_log.h"
#include "vk_util.h"

#include "panvk_d3d12.h"

#include "panvk_device.h"
#include "panvk_device_memory.h"
#include "panvk_image.h"
#include "panvk_physical_device.h"

#include "lib/pan_wddm_shared_layout.h"
#include "kmod/pan_wddm_shared_desc.h"

#include "pan_afbc.h"
#include "pan_props.h"

#include "drm-uapi/drm_fourcc.h"

#ifdef PAN_WDDM

/* 下面七个 ICD 入口的定义在 panvk_image.c 与 panvk_physical_device.c。PanVK
 * 的头文件只经 panvk_entrypoints 取它们的地址、不给原型；本文件直接调用，
 * 因此在此声明。签名不一致时链接期按同名符号解析，调用约定由 VKAPI_ATTR
 * 指定。
 *
 * 图像的大小、对齐与子资源布局只经 panvk_GetImageMemoryRequirements2 与
 * panvk_GetImageSubresourceLayout2 取得，本文件不另写这两组算式：PanVK 修改
 * 布局算法时 D3D12 的回答随之一起变。 */
VKAPI_ATTR VkResult VKAPI_CALL
panvk_CreateImage(VkDevice device, const VkImageCreateInfo *pCreateInfo,
                  const VkAllocationCallbacks *pAllocator, VkImage *pImage);

VKAPI_ATTR void VKAPI_CALL
panvk_DestroyImage(VkDevice _device, VkImage _image,
                   const VkAllocationCallbacks *pAllocator);

VKAPI_ATTR VkResult VKAPI_CALL
panvk_BindImageMemory2(VkDevice device, uint32_t bindInfoCount,
                       const VkBindImageMemoryInfo *pBindInfos);

VKAPI_ATTR void VKAPI_CALL
panvk_GetImageMemoryRequirements2(VkDevice device,
                                  const VkImageMemoryRequirementsInfo2 *pInfo,
                                  VkMemoryRequirements2 *pMemoryRequirements);

VKAPI_ATTR void VKAPI_CALL
panvk_GetImageSubresourceLayout2(VkDevice device, VkImage image,
                                 const VkImageSubresource2 *pSubresource,
                                 VkSubresourceLayout2 *pLayout);

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceImageFormatProperties2(
   VkPhysicalDevice physicalDevice,
   const VkPhysicalDeviceImageFormatInfo2 *pImageFormatInfo,
   VkImageFormatProperties2 *pImageFormatProperties);

VKAPI_ATTR void VKAPI_CALL
panvk_GetPhysicalDeviceFormatProperties2(VkPhysicalDevice physicalDevice,
                                         VkFormat format,
                                         VkFormatProperties2 *pFormatProperties);

/* 失败的日志各写第一次，之后只计数：同一原因重复出现时日志不被同样的行占满。
 * 计数走原子加：调用方可能从多个线程建纹理。
 *
 * 判可建的两类拒绝（格式查询失败、超出上限）按掩码分开计数：前端为 CPU 可见
 * 堆另查一次仅线性掩码，有些描述在线性 tiling 下无法创建（例如多重采样：线性
 * tiling 只回答 1 采样），这一失败在预期之中、前端跳过它；与其它掩码共用名额
 * 时，它占掉第一次，之后真正的拒绝就只计数、不写原因。 */
enum panvk_d3d12_image_log_reason {
   PANVK_D3D12_IMAGE_LOG_PARAMS = 0,
   PANVK_D3D12_IMAGE_LOG_FORMAT,
   PANVK_D3D12_IMAGE_LOG_LIMITS,
   PANVK_D3D12_IMAGE_LOG_LINEAR_FORMAT,
   PANVK_D3D12_IMAGE_LOG_LINEAR_LIMITS,
   PANVK_D3D12_IMAGE_LOG_INIT,
   PANVK_D3D12_IMAGE_LOG_RANGE,
   PANVK_D3D12_IMAGE_LOG_CREATE,
   PANVK_D3D12_IMAGE_LOG_BIND,
   PANVK_D3D12_IMAGE_LOG_SUBRESOURCE,
   PANVK_D3D12_IMAGE_LOG_FEATURES,
   PANVK_D3D12_IMAGE_LOG_LAYOUT,
   PANVK_D3D12_IMAGE_LOG_COUNT,
};

static uint32_t panvk_d3d12_image_log_counts[PANVK_D3D12_IMAGE_LOG_COUNT];

static bool
panvk_d3d12_image_log_once(enum panvk_d3d12_image_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_image_log_counts[reason]) == 1;
}

/* 可显示掩码的拒绝（显式修饰符参数不全、形状不合、AFBC 资格不成立）有十余种原因，
 * 按原因串登记：每个入口（查询、建立）每种原因各写第一次，之后只计数。原因串
 * 都是 panvk_d3d12_image_displayable_params_bad 与 _unusable 返回的字面量，按
 * 指针区分。登记表满时照写。 */
enum panvk_d3d12_image_entry {
   PANVK_D3D12_IMAGE_ENTRY_QUERY = 0,
   PANVK_D3D12_IMAGE_ENTRY_CREATE,
   PANVK_D3D12_IMAGE_ENTRY_COUNT,
};

#define PANVK_D3D12_IMAGE_REASON_SLOTS 16

struct panvk_d3d12_image_reason_slot {
   const char *reason;
   uint32_t count;
};

static struct panvk_d3d12_image_reason_slot
   panvk_d3d12_image_reason_slots[PANVK_D3D12_IMAGE_ENTRY_COUNT]
                                 [PANVK_D3D12_IMAGE_REASON_SLOTS];

static bool
panvk_d3d12_image_log_reason_once(enum panvk_d3d12_image_entry entry,
                                  const char *reason)
{
   for (unsigned i = 0; i < PANVK_D3D12_IMAGE_REASON_SLOTS; i++) {
      struct panvk_d3d12_image_reason_slot *slot =
         &panvk_d3d12_image_reason_slots[entry][i];
      const char *owner =
         p_atomic_cmpxchg_ptr(&slot->reason, (const char *)NULL, reason);

      if (owner == NULL || owner == reason)
         return p_atomic_inc_return(&slot->count) == 1;
   }
   return true;
}

void
panvk_d3d12_image_buildable_log_counts_for_test(
   struct panvk_d3d12_image_buildable_log_counts *out)
{
   out->format = p_atomic_read(
      &panvk_d3d12_image_log_counts[PANVK_D3D12_IMAGE_LOG_FORMAT]);
   out->limits = p_atomic_read(
      &panvk_d3d12_image_log_counts[PANVK_D3D12_IMAGE_LOG_LIMITS]);
   out->linear_format = p_atomic_read(
      &panvk_d3d12_image_log_counts[PANVK_D3D12_IMAGE_LOG_LINEAR_FORMAT]);
   out->linear_limits = p_atomic_read(
      &panvk_d3d12_image_log_counts[PANVK_D3D12_IMAGE_LOG_LINEAR_LIMITS]);
}

void
panvk_d3d12_image_reset_log_for_test(void)
{
   for (unsigned i = 0; i < PANVK_D3D12_IMAGE_LOG_COUNT; i++)
      p_atomic_set(&panvk_d3d12_image_log_counts[i], 0);
   memset(panvk_d3d12_image_reason_slots, 0,
          sizeof(panvk_d3d12_image_reason_slots));
}

unsigned
panvk_d3d12_image_reason_kinds_for_test(bool create)
{
   enum panvk_d3d12_image_entry entry =
      create ? PANVK_D3D12_IMAGE_ENTRY_CREATE : PANVK_D3D12_IMAGE_ENTRY_QUERY;
   unsigned kinds = 0;

   for (unsigned i = 0; i < PANVK_D3D12_IMAGE_REASON_SLOTS; i++) {
      if (p_atomic_read(&panvk_d3d12_image_reason_slots[entry][i].reason) !=
          NULL)
         kinds++;
   }
   return kinds;
}

/* 写一行图像入口的拒绝原因，同一原因每个入口只写第一次；把 result 交回调用方，
 * 入口据此回 VkResult。detail 是判定不合格那一项的字段与取值（如 "modifier 0x…"、
 * "usage 0x…"），与 layout mask、格式、尺寸、mip、层、采样、usage 与 create flags
 * 一起写进同一行，再写静态的判定原因。 */
static VkResult
panvk_d3d12_image_reject(enum panvk_d3d12_image_entry entry,
                         const char *entry_name,
                         const VkImageCreateInfo *create_info,
                         unsigned layout_mask, const char *detail,
                         const char *bad, VkResult result)
{
   if (panvk_d3d12_image_log_reason_once(entry, bad))
      mesa_loge("panvk_d3d12: image %s rejected: layout mask 0x%x, format %d, "
                "extent %ux%ux%u, mips %u, layers %u, samples 0x%x, usage 0x%x, "
                "flags 0x%x, %s: %s",
                entry_name, layout_mask, create_info->format,
                create_info->extent.width, create_info->extent.height,
                create_info->extent.depth, create_info->mipLevels,
                create_info->arrayLayers, create_info->samples,
                create_info->usage, create_info->flags, detail, bad);
   return result;
}

/* 掩码到 tiling 的映射：七个标准掩码各走一条，其余取值（含 0 与未知位）不是
 * 前端会交出的取值，按参数不合法拒绝。返回假时调用方写原因并回
 * VK_ERROR_INITIALIZATION_FAILED。tiling 只是建图像信息的一项：可显示的两个
 * 掩码都由本文件指定修饰符，tiling 一律是修饰符 tiling。 */
static bool
panvk_d3d12_image_tiling_for_mask(unsigned layout_mask, VkImageTiling *out_tiling)
{
   switch (layout_mask) {
   case PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL:
      /* 全允许：PanVK 按缺省修饰符路线挑，可以是 AFBC。fill_ci 在可变格式的格式
       * 列表不满足 AFBC 的条件时改写为去 AFBC 的列表。 */
      *out_tiling = VK_IMAGE_TILING_OPTIMAL;
      return true;
   case PANVK_D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY:
      /* 仅线性：CPU 可见堆与行主序描述用（texture-cpu-access/ 的规则）。 */
      *out_tiling = VK_IMAGE_TILING_LINEAR;
      return true;
   case PANVK_D3D12_IMAGE_LAYOUT_MASK_NO_AFBC:
      /* 不允许 AFBC：按修饰符列表建，列表里线性作为最后的处理。 */
      *out_tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
      return true;
   case PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC:
   case PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR:
   case PANVK_D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR:
   case PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER:
      /* 可显示资源、视频平面格式与显式修饰符：修饰符由本文件或调用方指定
       * （AFBC 的列表、显式线性、两个平面的显式线性、调用方给的那一个）。 */
      *out_tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
      return true;
   default:
      return false;
   }
}

/* 掩码去 AFBC 时按这份列表建。列表的次序无关紧要：
 * panvk_image_get_mod_from_list 按它自己支持的修饰符次序挑，列表只当白名单。 */
static const uint64_t panvk_d3d12_image_no_afbc_mods[2] = {
   DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED,
   DRM_FORMAT_MOD_LINEAR,
};

/* 可显示 AFBC 路线按这一份列表建：16×16、SPARSE、YTR 的 AFBC
 * （0x0800000000000051）。显示控制器的扫描格式与 D3D 用户态驱动打开的共享面
 * 都按这一种修饰符（主仓库 driver/rk3588gpu_wddm.h 的 RKG_SURF_PRIV，内核建
 * 分配时按 RkgSurfValidate 核）。列表只有一项，PanVK 选不中时进它只有 assert
 * 的路，因此建之前经 panvk_d3d12_image_displayable_unusable 判一遍。 */
static const uint64_t panvk_d3d12_image_displayable_afbc_mods[1] = {
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                           AFBC_FORMAT_MOD_YTR | AFBC_FORMAT_MOD_SPARSE),
};

/* 显示控制器能按 AFBC 扫描的格式：8 位的 B8G8R8A8 与 R8G8B8A8、10 位的
 * R10G10B10A2，连同它们的 sRGB 成员（sRGB 只换通道的解释，压缩的像素格式与
 * 位布局相同）。与内核建分配时的判定同口径（主仓库 driver/surfdesc.h 的
 * RkgSurfAfbcFormatOk，见 rk3588gpu-win/docs/d3d12/textures/layouts/ 的"可显示路线"）：其余
 * 格式 PanVK 也能压缩，但显示控制器扫不了，本侧不为它们建 AFBC 图像。
 * B8G8R8X8 在 Vulkan 里没有对应格式，前端换 VkFormat 时按 vkd3d-proton 映到
 * B8G8R8A8（d3d12_panvk_backend.h 的 d3d12_panvk_vk_format），到这里已是
 * B8G8R8A8，按上面一项判定。 */
static bool
panvk_d3d12_image_scanout_afbc_format(VkFormat format)
{
   switch (util_format_linear(vk_format_to_pipe_format(format))) {
   case PIPE_FORMAT_B8G8R8A8_UNORM:
   case PIPE_FORMAT_R8G8B8A8_UNORM:
   case PIPE_FORMAT_R10G10B10A2_UNORM:
      return true;
   default:
      return false;
   }
}

/* 可变格式的格式列表里每一项的 AFBC 压缩模式是否与图像格式相同。能压缩回 NULL，
 * 不能时回一句原因（英文，供拒绝行引用），detail 写出不合格那一项的 VkFormat 与
 * 两个压缩模式。
 *
 * 表里的每一项都可以按同一份 AFBC 面建视图，压缩模式不同时按另一种格式读写会把
 * 压缩数据解释成别的像素、或按错误的面载荷取地址（gallium panfrost 的
 * pan_legalize_format 以同一条件判定，不满足时就地转成 u-interleaved）。D3D12
 * 没有就地转换的时机，只能在建图像时决定不用 AFBC。
 *
 * 没有格式列表时同样不能用 AFBC：压缩模式只能从列表得知，按表外格式建的视图可能
 * 落在另一种模式上（前端装不下格式列表时只带 MUTABLE_FORMAT，d3d12_texture_panvk.c
 * 的 D3D12_TEXTURE_PANVK_MAX_FORMATS 一项）。
 *
 * 深度模板图像不在此列：前端不把深度族的格式列表交给 Vulkan，族内互转由前端的
 * 视图规则核对，这些图像的布局与没有这条判定时相同。 */
static const char *
panvk_d3d12_image_afbc_view_modes_bad(unsigned arch,
                                      const VkImageCreateInfo *create_info,
                                      char *detail, size_t detail_size)
{
   if ((create_info->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) == 0 ||
       vk_format_is_depth_or_stencil(create_info->format))
      return NULL;

   const VkImageFormatListCreateInfo *list = vk_find_struct_const(
      create_info->pNext, IMAGE_FORMAT_LIST_CREATE_INFO);

   if (list == NULL) {
      snprintf(detail, detail_size, "flags 0x%x", create_info->flags);
      return "a mutable-format image without a format list cannot use AFBC";
   }

   const enum pan_afbc_mode image_mode =
      pan_afbc_format(arch, vk_format_to_pipe_format(create_info->format), 0);

   for (uint32_t i = 0; i < list->viewFormatCount; i++) {
      const VkFormat view_format = list->pViewFormats[i];
      const enum pan_afbc_mode view_mode =
         pan_afbc_format(arch, vk_format_to_pipe_format(view_format), 0);

      if (view_mode != image_mode) {
         snprintf(detail, detail_size,
                  "view format %d has AFBC mode %d, the image format %d has %d",
                  (int)view_format, (int)view_mode, (int)create_info->format,
                  (int)image_mode);
         return "a view format does not have the image format's AFBC "
                "compression mode";
      }
   }

   return NULL;
}

/* AFBC 的资格。按 PanVK 的 panvk_image_can_use_afbc 逐条判（同一组条件与次序），
 * 能压缩回 NULL；不能时回一句静态原因，detail 写出不合格那一项的字段与取值。
 * panvk_image_can_use_afbc 另有一条"线性 tiling 不许 AFBC"：两个调用方都在修饰符
 * tiling 下判，这一条恒成立，不在此重复。
 *
 * 最后两条是可变格式的格式列表：列表的每一项都要与图像格式有同一个 AFBC 压缩
 * 模式，没有格式列表时不用 AFBC。判定的理由在
 * panvk_d3d12_image_afbc_view_modes_bad。 */
static const char *
panvk_d3d12_image_afbc_unusable(struct panvk_physical_device *phys_dev,
                                const VkImageCreateInfo *create_info,
                                char *detail, size_t detail_size)
{
   const unsigned arch = pan_arch(phys_dev->kmod.dev->props.gpu_id);
   const enum pipe_format pfmt = vk_format_to_pipe_format(create_info->format);

   if (PANVK_DEBUG(NO_AFBC)) {
      snprintf(detail, detail_size, "panvk debug flag NO_AFBC");
      return "AFBC is disabled by the debug flag";
   }

   if ((create_info->usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0) {
      snprintf(detail, detail_size, "usage 0x%x has VK_IMAGE_USAGE_STORAGE_BIT",
               create_info->usage);
      return "a storage image cannot use AFBC";
   }

   if ((create_info->usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT) != 0) {
      snprintf(detail, detail_size,
               "usage 0x%x has VK_IMAGE_USAGE_HOST_TRANSFER_BIT",
               create_info->usage);
      return "a host-transfer image cannot use AFBC";
   }

   if (!pan_query_afbc(&phys_dev->kmod.dev->props)) {
      snprintf(detail, detail_size, "gpu id 0x%x",
               phys_dev->kmod.dev->props.gpu_id);
      return "the GPU does not report AFBC";
   }

   if (!pan_afbc_supports_format(arch, pfmt)) {
      snprintf(detail, detail_size, "pipe format %d, arch %u", (int)pfmt, arch);
      return "the format has no AFBC mode";
   }

   if (create_info->imageType == VK_IMAGE_TYPE_1D) {
      snprintf(detail, detail_size, "image type %d", create_info->imageType);
      return "a 1D image cannot use AFBC";
   }

   if (create_info->imageType == VK_IMAGE_TYPE_3D && arch < 7) {
      snprintf(detail, detail_size, "image type %d, arch %u",
               create_info->imageType, arch);
      return "a 3D image below v7 cannot use AFBC";
   }

   if ((create_info->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) != 0 &&
       arch < 9) {
      snprintf(detail, detail_size, "flags 0x%x, arch %u", create_info->flags,
               arch);
      return "a mutable-format image below v9 cannot use AFBC";
   }

   if ((create_info->flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) != 0) {
      snprintf(detail, detail_size, "flags 0x%x", create_info->flags);
      return "a sparse image cannot use AFBC";
   }

   return panvk_d3d12_image_afbc_view_modes_bad(arch, create_info, detail,
                                               detail_size);
}

/* 单测用：直接判一遍 AFBC 的资格，供用例核对查询选出的修饰符与这条判定一致。
 * 回答与 panvk_d3d12_image_afbc_unusable 相同：能压缩回 NULL，不能时回一句原因，
 * detail 写出不合格那一项的字段与取值。头文件不声明这一项：只有 D3D12 的单测
 * 调用它（tests/d3d12_texture_panvk_cases.c 在文件内声明）。 */
const char *
panvk_d3d12_image_afbc_unusable_for_test(struct panvk_device *device,
                                         const VkImageCreateInfo *create_info,
                                         char *detail, size_t detail_size)
{
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(device->vk.physical);

   return panvk_d3d12_image_afbc_unusable(phys_dev, create_info, detail,
                                          detail_size);
}

/* 可显示掩码的参数能不能用。能用回 NULL，不能用回一句原因（英文，供拒绝行
 * 引用）。本函数只判参数本身：可显示线性路线的显式修饰符由前端挂在 pNext 链上
 * （d3d12_texture_panvk.c 从建图像参数的 row_pitch 转交），缺了它或修饰符不是
 * 线性时，PanVK 的显式修饰符路线在 assert 之前就读不到行距。 */
static const char *
panvk_d3d12_image_displayable_params_bad(
   const VkImageCreateInfo *create_info, unsigned layout_mask, char *detail,
   size_t detail_size)
{
   if (layout_mask != PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR)
      return NULL;

   const VkImageDrmFormatModifierExplicitCreateInfoEXT *explicit =
      vk_find_struct_const(create_info->pNext,
                           IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT);

   if (explicit == NULL) {
      snprintf(detail, detail_size, "no explicit modifier on the pNext chain");
      return "the create info carries no explicit DRM format modifier";
   }
   if (explicit->drmFormatModifier != DRM_FORMAT_MOD_LINEAR) {
      snprintf(detail, detail_size, "modifier 0x%" PRIx64,
               explicit->drmFormatModifier);
      return "the explicit DRM format modifier is not linear";
   }
   if (explicit->drmFormatModifierPlaneCount != 1 ||
       explicit->pPlaneLayouts == NULL) {
      snprintf(detail, detail_size, "plane count %u, plane layouts %s",
               explicit->drmFormatModifierPlaneCount,
               explicit->pPlaneLayouts == NULL ? "absent" : "present");
      return "the explicit DRM format modifier describes one plane";
   }
   if (explicit->pPlaneLayouts[0].rowPitch == 0) {
      snprintf(detail, detail_size, "plane 0 row pitch %" PRIu64,
               (uint64_t)explicit->pPlaneLayouts[0].rowPitch);
      return "the explicit DRM format modifier has no row pitch";
   }
   return NULL;
}

/* 这一描述能不能按可显示掩码的修饰符建。能用回 NULL，不能用回一句原因（英文，
 * 供拒绝行引用）。查询与建立都在建之前经本函数判一遍，使 PanVK 只有 assert 的
 * 两条修饰符路走不到：可显示 AFBC 走 panvk_image_get_mod_from_list 的列表路线
 * （列表只有一项），选不中时那一入口 assert；可显示线性走
 * panvk_image_get_explicit_mod 的显式路线，它对描述有一组 assert（不是深度模板、
 * 单采样、单层、不是三维）。
 *
 * 两个掩码共用的形状：扫描的面是二维、单 mip、单层、单采样——内核的可显示分配
 * 只描述这一形状（主仓库 driver/rk3588gpu_wddm.h 的 RKG_SURF_PRIV，mip、层与
 * 采样数都是 1）。AFBC 一侧另要求格式在显示控制器能扫的名单里，且 PanVK 的
 * AFBC 资格成立（格式可压缩、设备报 AFBC、没有存储与主机拷贝用途、可变格式在
 * v9 及以后、格式列表里没有压缩模式不同的项、不带稀疏位）；单平面颜色格式、单采样
 * 与不带别名位由上面的形状与前端给的标志位保证。 */
static const char *
panvk_d3d12_image_displayable_unusable(struct panvk_device *device,
                                       const VkImageCreateInfo *create_info,
                                       unsigned layout_mask, char *detail,
                                       size_t detail_size)
{
   /* 三个标准掩码的布局由 PanVK 自己挑，形状与格式的判定在可建查询处。 */
   if (layout_mask != PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC &&
       layout_mask != PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR)
      return NULL;

   if (create_info->imageType != VK_IMAGE_TYPE_2D) {
      snprintf(detail, detail_size, "image type %d", create_info->imageType);
      return "a displayable image is 2D";
   }
   if (create_info->mipLevels != 1) {
      snprintf(detail, detail_size, "mip levels %u", create_info->mipLevels);
      return "a displayable image has 1 mip level";
   }
   if (create_info->arrayLayers != 1) {
      snprintf(detail, detail_size, "array layers %u",
               create_info->arrayLayers);
      return "a displayable image has 1 array layer";
   }
   if (create_info->samples != VK_SAMPLE_COUNT_1_BIT) {
      snprintf(detail, detail_size, "samples 0x%x", create_info->samples);
      return "a displayable image is single-sampled";
   }
   if (vk_format_is_depth_or_stencil(create_info->format)) {
      snprintf(detail, detail_size, "format %d", create_info->format);
      return "a displayable image has a color format";
   }

   if (layout_mask != PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC)
      return NULL;

   if (!panvk_d3d12_image_scanout_afbc_format(create_info->format)) {
      snprintf(detail, detail_size, "format %d", create_info->format);
      return "the display controller scans AFBC only for the 8-bit and 10-bit "
             "RGB formats";
   }

   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(device->vk.physical);

   return panvk_d3d12_image_afbc_unusable(phys_dev, create_info, detail,
                                          detail_size);
}

/* 视频线性掩码的参数能不能用。能用回 NULL，不能用回一句原因（英文，供拒绝行
 * 引用）。本函数只判参数本身：两个平面的显式线性修饰符由前端挂在 pNext 链上
 * （d3d12_texture_panvk.c 从建图像参数的布局转交），缺了它或修饰符不合口径时，
 * PanVK 的显式修饰符路线在 assert 之前就读不到行距与层距。
 *
 * 多层（层数大于 1）时每个平面都必须给层距：pan_layout.c 只按
 * wsi_array_stride_B 非 0 认显式层距，为 0 时多层显式布局按不可信输入拒绝（
 * pan_image_layout_init 对"层数大于 1 而没有显式层距"直接回假）。 */
static const char *
panvk_d3d12_image_video_params_bad(const VkImageCreateInfo *create_info,
                                   unsigned layout_mask)
{
   if (layout_mask != PANVK_D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR)
      return NULL;

   const VkImageDrmFormatModifierExplicitCreateInfoEXT *explicit =
      vk_find_struct_const(create_info->pNext,
                           IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT);
   const uint32_t planes = vk_format_get_plane_count(create_info->format);

   if (explicit == NULL)
      return "the create info carries no explicit DRM format modifier";
   if (explicit->drmFormatModifier != DRM_FORMAT_MOD_LINEAR)
      return "the explicit DRM format modifier is not linear";
   if (explicit->drmFormatModifierPlaneCount != planes ||
       explicit->pPlaneLayouts == NULL)
      return "the explicit DRM format modifier describes one layout per plane";

   for (uint32_t plane = 0; plane < planes; plane++) {
      if (explicit->pPlaneLayouts[plane].rowPitch == 0)
         return "the explicit DRM format modifier has no row pitch";
      if (create_info->arrayLayers > 1 &&
          explicit->pPlaneLayouts[plane].arrayPitch == 0)
         return "an explicit multi-layer image has no layer pitch";
   }
   return NULL;
}

/* 这一描述能不能按视频线性掩码建。能用回 NULL，不能用回一句原因（英文，供拒绝
 * 行引用）。查询与建立都在建之前经本函数判一遍，两个理由：
 *   - 显式修饰符路线（panvk_image_get_explicit_mod）的 assert 只收二维、单采样、
 *     不是三维的图像，多层的另要求每个平面有层距；
 *   - PanVK 的多平面格式只收二维、1 级 mip（panvk_physical_device.c 的图像格式
 *     查询），而多平面图像的两个平面各是一张单平面的 pan_image，平面数与格式的
 *     平面数一致。单平面的颜色格式同样走这条路线（D3D12 的单平面打包视频格式
 *     YUY2 与 AYUV 建成显式线性的单平面图像），平面数与格式一致的要求对它们
 *     同样成立。
 * 深度模板格式不在此列：只有颜色格式走这条路线。 */
static const char *
panvk_d3d12_image_video_unusable(const VkImageCreateInfo *create_info,
                                unsigned layout_mask)
{
   if (layout_mask != PANVK_D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR)
      return NULL;

   if (create_info->imageType != VK_IMAGE_TYPE_2D)
      return "a video image is 2D";
   if (create_info->mipLevels != 1)
      return "a video image has 1 mip level";
   if (create_info->samples != VK_SAMPLE_COUNT_1_BIT)
      return "a video image is single-sampled";
   if (vk_format_is_depth_or_stencil(create_info->format))
      return "a video image has no color format";
   return NULL;
}

/* 视频线性掩码的两项核对（参数与形状）。能建回 VK_SUCCESS；不能建时按原因登记
 * 一次（同一原因只写第一次）并写一行，回参数不合法或格式不支持。entry_name 是
 * 行首的两个词（"query" 或 "create"），与可显示掩码的拒绝行同一写法。 */
static VkResult
panvk_d3d12_image_video_check(enum panvk_d3d12_image_entry entry,
                              const char *entry_name,
                              const VkImageCreateInfo *create_info,
                              unsigned layout_mask)
{
   const char *bad =
      panvk_d3d12_image_video_params_bad(create_info, layout_mask);
   VkResult result = VK_ERROR_INITIALIZATION_FAILED;

   if (bad == NULL) {
      bad = panvk_d3d12_image_video_unusable(create_info, layout_mask);
      result = VK_ERROR_FORMAT_NOT_SUPPORTED;
   }
   if (bad == NULL)
      return VK_SUCCESS;

   if (panvk_d3d12_image_log_reason_once(entry, bad))
      mesa_loge("panvk_d3d12: image %s rejected: layout mask 0x%x, format %d, "
                "extent %ux%ux%u, mips %u, layers %u, samples 0x%x, usage 0x%x, "
                "flags 0x%x: %s",
                entry_name, layout_mask, create_info->format,
                create_info->extent.width, create_info->extent.height,
                create_info->extent.depth, create_info->mipLevels,
                create_info->arrayLayers, create_info->samples,
                create_info->usage, create_info->flags, bad);
   return result;
}

/* 显式修饰符掩码在 pNext 链上带的修饰符信息：线性带行距时是显式修饰符
 * （VkImageDrmFormatModifierExplicitCreateInfoEXT），其余是只含一个修饰符的列表
 * （VkImageDrmFormatModifierListCreateInfoEXT）。两者都由前端按建图像参数的
 * modifier 与 row_pitch 装好（d3d12_texture_panvk.c）。链上没有这两种信息、或
 * 列表不是恰好一项时返回假，调用方按参数不合法拒绝。row_pitch 只在显式修饰符
 * 带一项平面布局时非 0。 */
static bool
panvk_d3d12_image_explicit_modifier(
   const VkImageCreateInfo *create_info, uint64_t *out_modifier,
   uint64_t *out_row_pitch)
{
   const VkImageDrmFormatModifierExplicitCreateInfoEXT *explicit =
      vk_find_struct_const(create_info->pNext,
                           IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT);
   const VkImageDrmFormatModifierListCreateInfoEXT *list =
      vk_find_struct_const(create_info->pNext,
                           IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT);

   if (out_row_pitch != NULL)
      *out_row_pitch = 0;

   if (explicit != NULL) {
      *out_modifier = explicit->drmFormatModifier;
      if (out_row_pitch != NULL && explicit->drmFormatModifierPlaneCount == 1 &&
          explicit->pPlaneLayouts != NULL)
         *out_row_pitch = explicit->pPlaneLayouts[0].rowPitch;
      return true;
   }

   if (list != NULL && list->drmFormatModifierCount == 1 &&
       list->pDrmFormatModifiers != NULL) {
      *out_modifier = list->pDrmFormatModifiers[0];
      return true;
   }

   return false;
}

/* 显式修饰符掩码的参数能不能用。能用回 NULL，不能用回一句原因（英文，供拒绝行
 * 引用）。本函数只判 pNext 链上的修饰符信息：调用方给的修饰符必须恰好一项，显式
 * 修饰符只能是线性且带一项平面布局与行距（PanVK 的显式路线一次只排一个平面的
 * 一层，见 panvk_image.c 的 panvk_image_get_explicit_mod 与 pan_layout.c 的显式
 * 布局），列表只能有一项。 */
static const char *
panvk_d3d12_image_explicit_params_bad(const VkImageCreateInfo *create_info,
                                      unsigned layout_mask, char *detail,
                                      size_t detail_size)
{
   if (layout_mask != PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER)
      return NULL;

   const VkImageDrmFormatModifierExplicitCreateInfoEXT *explicit =
      vk_find_struct_const(create_info->pNext,
                           IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT);
   const VkImageDrmFormatModifierListCreateInfoEXT *list =
      vk_find_struct_const(create_info->pNext,
                           IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT);

   if (explicit == NULL && list == NULL) {
      snprintf(detail, detail_size, "no modifier info on the pNext chain");
      return "the create info carries no DRM format modifier info";
   }

   /* 两者都在时 PanVK 取显式修饰符（panvk_image_get_mod），这里同一口径。 */
   if (explicit != NULL) {
      if (explicit->drmFormatModifier != DRM_FORMAT_MOD_LINEAR) {
         snprintf(detail, detail_size, "modifier 0x%" PRIx64,
                  explicit->drmFormatModifier);
         return "the explicit DRM format modifier is not linear";
      }
      if (explicit->drmFormatModifierPlaneCount != 1 ||
          explicit->pPlaneLayouts == NULL) {
         snprintf(detail, detail_size, "plane count %u, plane layouts %s",
                  explicit->drmFormatModifierPlaneCount,
                  explicit->pPlaneLayouts == NULL ? "absent" : "present");
         return "the explicit DRM format modifier describes one plane";
      }
      if (explicit->pPlaneLayouts[0].rowPitch == 0) {
         snprintf(detail, detail_size, "plane 0 row pitch %" PRIu64,
                  (uint64_t)explicit->pPlaneLayouts[0].rowPitch);
         return "the explicit DRM format modifier has no row pitch";
      }
      return NULL;
   }

   if (list->drmFormatModifierCount != 1 ||
       list->pDrmFormatModifiers == NULL) {
      snprintf(detail, detail_size, "modifier count %u, modifiers %s",
               list->drmFormatModifierCount,
               list->pDrmFormatModifiers == NULL ? "absent" : "present");
      return "the modifier list does not hold exactly one modifier";
   }

   return NULL;
}

/* 这一描述能不能按显式修饰符掩码建。能用回 NULL，不能用回一句原因（英文，供
 * 拒绝行引用）。查询与建立都在建之前经本函数判一遍，使 PanVK 只有 assert 的两条
 * 修饰符路走不到：
 *   - 显式修饰符路线（panvk_image_get_explicit_mod）的 assert 只收二维、单采样、
 *     颜色格式、不是三维的图像，多层的另要求每个平面有层距；
 *   - 列表路线（panvk_image_get_mod_from_list）选不中时 assert，因此本侧只收
 *     PanVK 的修饰符名单里、且本函数按 PanVK 的同一组资格判过的修饰符。
 *
 * 修饰符只收可共享布局表里的三种（线性、16x16 交错、AFBC 0x51，
 * pan_wddm_shared_desc.h 的 pan_wddm_shared_mod_find）：跨 API 的共享描述块与两个
 * 前端共用的布局函数查同一张表，AFBC 的其它变体在这里就按原因拒绝。
 *
 * AFBC 的资格按 PanVK 的 panvk_image_can_use_afbc 逐条判（与两个可显示掩码同一口径），
 * 不另按显示控制器的扫描格式收窄（见 AFBC 一支的注释）；16x16 交错不用于多平面格式
 * 与块文本视图兼容的图像（panvk_image_can_use_mod 的两条），别的修饰符一律拒。每个
 * 不合格项连同它的字段与取值经 detail 交给调用方写进拒绝行。 */
static const char *
panvk_d3d12_image_explicit_unusable(struct panvk_device *device,
                                    const VkImageCreateInfo *create_info,
                                    unsigned layout_mask, char *detail,
                                    size_t detail_size)
{
   const struct pan_wddm_shared_mod_row *mod_row;
   uint64_t modifier;
   uint64_t row_pitch;
   bool is_u_tiled;
   bool is_afbc;

   if (layout_mask != PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER)
      return NULL;

   if (!panvk_d3d12_image_explicit_modifier(create_info, &modifier, &row_pitch))
      return NULL; /* 参数那一步已经拒绝 */

   if (create_info->imageType != VK_IMAGE_TYPE_2D) {
      snprintf(detail, detail_size, "image type %d", create_info->imageType);
      return "an explicitly modified image is 2D";
   }
   if (create_info->samples != VK_SAMPLE_COUNT_1_BIT) {
      snprintf(detail, detail_size, "samples 0x%x", create_info->samples);
      return "an explicitly modified image is single-sampled";
   }
   if (vk_format_is_depth_or_stencil(create_info->format)) {
      snprintf(detail, detail_size, "format %d", create_info->format);
      return "an explicitly modified image has a color format";
   }

   mod_row = pan_wddm_shared_mod_find(modifier);
   if (mod_row == NULL) {
      snprintf(detail, detail_size, "modifier 0x%" PRIx64, modifier);
      return "the modifier is not in the shareable layout table";
   }
   is_u_tiled = mod_row->layout_class == PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED;
   is_afbc = mod_row->layout_class == PAN_WDDM_SHARED_LAYOUT_AFBC;

   if (is_afbc) {
      struct panvk_physical_device *phys_dev =
         to_panvk_physical_device(device->vk.physical);
      const char *bad = panvk_d3d12_image_afbc_unusable(
         phys_dev, create_info, detail, detail_size);

      if (bad != NULL)
         return bad;

      /* 不按显示控制器的扫描格式（panvk_d3d12_image_scanout_afbc_format，内核的
       * RkgSurfAfbcFormatOk）收窄：那七种格式只约束写进 RKG_SURF_PRIV 头部的
       * AFBC 面（driver/surfdesc.h 的 RkgSurfValidate），只在头部有效时由内核核。
       * 其余格式的 AFBC 0x51（例如 v10 上按 R16G16B16A16 模式压缩的 16 位浮点）
       * 由 D3D12 前端写全 0 头部（d3d12_shared_rules.h 的 d3d12_shared_head_plan），
       * 内核按"没有描述"照建分配，只由描述块记布局。在这里拒掉它们会让 D3D12
       * 共享计划放弃资源、描述块只写堆，D3D9 与 D3D11 按描述块打开时没有资源可
       * 还原（开发板 D9-RES-SHR:share-d3d12 的 sh_d12_f16，30.0.1207.147）。 */
   }

   if (is_u_tiled &&
       vk_format_get_plane_count(create_info->format) > 1) {
      snprintf(detail, detail_size, "format %d has %u planes",
               create_info->format,
               vk_format_get_plane_count(create_info->format));
      return "a multiplanar format cannot use the 16x16 block u-interleaved "
             "modifier";
   }

   if (is_u_tiled &&
       (create_info->flags &
        VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT) != 0) {
      snprintf(detail, detail_size, "flags 0x%x", create_info->flags);
      return "a block-texel-view-compatible image cannot use the 16x16 block "
             "u-interleaved modifier";
   }

   /* 多层的显式修饰符要求每个平面给层距：pan_layout.c 的显式布局对"层数大于 1
    * 而没有显式层距"回假，panvk_image_get_explicit_mod 另有一组 assert。 */
   if (row_pitch != 0 && create_info->arrayLayers > 1) {
      const VkImageDrmFormatModifierExplicitCreateInfoEXT *explicit =
         vk_find_struct_const(
            create_info->pNext,
            IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT);
      const uint64_t array_pitch =
         explicit != NULL && explicit->pPlaneLayouts != NULL
            ? (uint64_t)explicit->pPlaneLayouts[0].arrayPitch
            : 0;

      if (explicit == NULL || explicit->pPlaneLayouts == NULL ||
          array_pitch == 0) {
         snprintf(detail, detail_size,
                  "layers %u, plane 0 array pitch %" PRIu64,
                  create_info->arrayLayers, array_pitch);
         return "an explicit multi-layer image has no layer pitch";
      }
   }

   return NULL;
}

/* 显式修饰符掩码的两项核对合成一份：先判 pNext 链上的修饰符信息
 * （panvk_d3d12_image_explicit_params_bad，不合格回 VK_ERROR_INITIALIZATION_FAILED），
 * 再判形状与修饰符资格（panvk_d3d12_image_explicit_unusable，不合格回
 * VK_ERROR_FORMAT_NOT_SUPPORTED）。能用回 NULL，不能用回原因并经 out_result 交回
 * 对应的 VkResult。不写日志。查询、建立两个入口与"能否用显式修饰符"一项都只调用
 * 本函数，三处的拒绝条件因此是同一份。掩码不是显式修饰符时两项都不判。 */
static const char *
panvk_d3d12_image_explicit_bad(struct panvk_device *device,
                               const VkImageCreateInfo *create_info,
                               unsigned layout_mask, char *detail,
                               size_t detail_size, VkResult *out_result)
{
   const char *bad = panvk_d3d12_image_explicit_params_bad(
      create_info, layout_mask, detail, detail_size);

   if (bad != NULL) {
      *out_result = VK_ERROR_INITIALIZATION_FAILED;
      return bad;
   }

   bad = panvk_d3d12_image_explicit_unusable(device, create_info, layout_mask,
                                             detail, detail_size);
   *out_result = bad != NULL ? VK_ERROR_FORMAT_NOT_SUPPORTED : VK_SUCCESS;
   return bad;
}

/* 建图像信息的本地副本。tiling 按掩码改写（掩码挑选修饰符路线，调用方给的
 * tiling 只是占位）；掩码去 AFBC 与可显示 AFBC 时把修饰符列表挂进 pNext 链，
 * 可显示线性与视频线性时 pNext 链上的显式修饰符由调用方给，本文件只改 tiling。
 * 全允许掩码在可变格式的格式列表不满足 AFBC 的条件时改按去 AFBC 的列表建（见
 * panvk_d3d12_image_afbc_view_modes_bad），查询与建立因此选出同一个修饰符。
 * 调用方的 VkImageCreateInfo 不改，返回之后也不保留指向它的指针。 */
struct panvk_d3d12_image_ci {
   VkImageCreateInfo ci;
   VkImageDrmFormatModifierListCreateInfoEXT mod_list;
};

static void
panvk_d3d12_image_fill_ci(struct panvk_physical_device *phys_dev,
                          const VkImageCreateInfo *create_info,
                          unsigned layout_mask,
                          struct panvk_d3d12_image_ci *out)
{
   *out = (struct panvk_d3d12_image_ci){
      .ci = *create_info,
   };

   if (layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY) {
      out->ci.tiling = VK_IMAGE_TILING_LINEAR;
      return;
   }

   if (layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR ||
       layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR ||
       layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER) {
      /* 修饰符信息在前端挂的 pNext 链上：可显示线性与视频平面格式是显式线性修饰符
       * （行距、平面偏移与层距），显式修饰符路线是调用方给的那一个（线性带行距时
       * 为显式修饰符，其余为只含一项的列表）。本文件不改 pNext 链。 */
      out->ci.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
      return;
   }

   if (layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_NO_AFBC ||
       layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC) {
      const bool displayable =
         layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC;

      out->ci.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
      out->mod_list = (VkImageDrmFormatModifierListCreateInfoEXT){
         .sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT,
         .pNext = create_info->pNext,
         .drmFormatModifierCount =
            displayable ? ARRAY_SIZE(panvk_d3d12_image_displayable_afbc_mods)
                        : ARRAY_SIZE(panvk_d3d12_image_no_afbc_mods),
         .pDrmFormatModifiers = displayable
                                   ? panvk_d3d12_image_displayable_afbc_mods
                                   : panvk_d3d12_image_no_afbc_mods,
      };
      out->ci.pNext = &out->mod_list;
      return;
   }

   if (layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL) {
      /* 全允许：PanVK 按缺省修饰符路线挑，可以选中 AFBC。可变格式的格式列表里
       * 有压缩模式不同的格式、或没有格式列表时，AFBC 面不能按表内格式读写，
       * 改按去 AFBC 的修饰符列表建（与去 AFBC 掩码同一份）。 */
      char detail[160] = "";

      if (panvk_d3d12_image_afbc_view_modes_bad(
             pan_arch(phys_dev->kmod.dev->props.gpu_id), create_info, detail,
             sizeof(detail)) != NULL) {
         out->ci.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
         out->mod_list = (VkImageDrmFormatModifierListCreateInfoEXT){
            .sType =
               VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT,
            .pNext = create_info->pNext,
            .drmFormatModifierCount =
               ARRAY_SIZE(panvk_d3d12_image_no_afbc_mods),
            .pDrmFormatModifiers = panvk_d3d12_image_no_afbc_mods,
         };
         out->ci.pNext = &out->mod_list;
         return;
      }
   }

   out->ci.tiling = VK_IMAGE_TILING_OPTIMAL;
}

/* PanVK 判这一描述可不可以建。先经物理设备的图像格式查询（格式、用途位与
 * 上限），再逐项核对调用方给的尺寸、mip、层数与采样数。
 *
 * 掩码去 AFBC 的路线按最优 tiling 判：物理设备查询对修饰符 tiling 只回答
 * 线性（AFBC 要 WSI_AFBC 调试开关才回答，u-interleaved 不回答），而
 * u-interleaved 与线性是修饰符列表里的两项——最优 tiling 判可建时线性必可
 * 建（PanVK 两种 tiling 的格式特性回答相同），列表路线因此选得到修饰符，
 * 到不了只有 assert 的路。可显示 AFBC 的路线同理按最优 tiling 判；全允许掩码
 * 改按去 AFBC 的列表建时也按最优 tiling 判，理由同上。视频线性
 * 路线按线性 tiling 判：它建的显式线性图像与线性 tiling 是同一份布局，PanVK 对
 * 线性 tiling 回答的就是这一条。块文本视图兼容位前端从不设置。
 *
 * 本函数只判定、不写日志：能建回 NULL，不能建回一句原因（英文静态串）。
 * out_linear_probe 交回按哪种 tiling 问的，out_query_result 与 out_limits 交回物理
 * 设备查询的结果与上限，供写拒绝行的调用方引用。查询、建立两个入口经
 * panvk_d3d12_image_check_buildable 调用它并写拒绝行；"能否用显式修饰符"一项按
 * 显式修饰符掩码直接调用它，两处因此是同一份条件。 */
static const char *
panvk_d3d12_image_buildable_bad(struct panvk_device *device,
                                const VkImageCreateInfo *create_info,
                                unsigned layout_mask, bool *out_linear_probe,
                                VkResult *out_query_result,
                                VkImageFormatProperties *out_limits)
{
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(device->vk.physical);

   /* 显式修饰符路线按调用方给的修饰符查：线性与线性 tiling 是同一份布局，AFBC 与
    * 交错按最优 tiling 查（与可显示 AFBC 同一口径）。 */
   uint64_t explicit_modifier = 0;
   const bool explicit_linear =
      layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER &&
      panvk_d3d12_image_explicit_modifier(create_info, &explicit_modifier, NULL) &&
      explicit_modifier == DRM_FORMAT_MOD_LINEAR;

   /* 三条线性路线按线性 tiling 查（视频平面格式的线性修饰符与线性 tiling 是同一份
    * 布局），其余按最优 tiling 查。 */
   const bool linear_probe =
      layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY ||
      layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR ||
      layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR ||
      explicit_linear;
   const VkImageTiling tiling =
      linear_probe ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL;

   const VkPhysicalDeviceImageFormatInfo2 info = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
      .format = create_info->format,
      .type = create_info->imageType,
      .tiling = tiling,
      .usage = create_info->usage,
      .flags = create_info->flags,
   };
   VkImageFormatProperties2 props = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
   };

   VkResult result = panvk_GetPhysicalDeviceImageFormatProperties2(
      vk_physical_device_to_handle(&phys_dev->vk), &info, &props);
   const VkImageFormatProperties *limits = &props.imageFormatProperties;

   *out_linear_probe = linear_probe;
   *out_query_result = result;
   *out_limits = *limits;
   if (result != VK_SUCCESS)
      return "the image format query rejects the format, type, usage or flags";

   if (create_info->extent.width > limits->maxExtent.width ||
       create_info->extent.height > limits->maxExtent.height ||
       create_info->extent.depth > limits->maxExtent.depth ||
       create_info->mipLevels > limits->maxMipLevels ||
       create_info->arrayLayers > limits->maxArrayLayers ||
       (create_info->samples & ~limits->sampleCounts) != 0)
      return "the image exceeds the extent, mip, layer or sample limits of the "
             "image format query";

   return NULL;
}

/* 查询与建立两个入口的可建核对：判定在 panvk_d3d12_image_buildable_bad，本函数
 * 只在不能建时写一行拒绝原因并回 VK_ERROR_FORMAT_NOT_SUPPORTED。计数只按 CPU
 * 可见堆那一条（仅线性掩码）分开：它的失败在预期之中，前端会跳过它。 */
static VkResult
panvk_d3d12_image_check_buildable(struct panvk_device *device,
                                  const VkImageCreateInfo *create_info,
                                  unsigned layout_mask)
{
   VkImageFormatProperties limits_value;
   const VkImageFormatProperties *const limits = &limits_value;
   VkResult result = VK_SUCCESS;
   bool linear_probe = false;

   memset(&limits_value, 0, sizeof(limits_value));
   if (panvk_d3d12_image_buildable_bad(device, create_info, layout_mask,
                                       &linear_probe, &result,
                                       &limits_value) == NULL)
      return VK_SUCCESS;

   const bool linear_only =
      layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY;
   const char *tiling_name = linear_probe ? "linear" : "optimal";

   if (result != VK_SUCCESS) {
      if (panvk_d3d12_image_log_once(linear_only
                                        ? PANVK_D3D12_IMAGE_LOG_LINEAR_FORMAT
                                        : PANVK_D3D12_IMAGE_LOG_FORMAT))
         mesa_loge("panvk_d3d12: image not buildable: layout mask 0x%x "
                   "(%s tiling), format %d, type %d, usage 0x%x, flags 0x%x: "
                   "panvk_GetPhysicalDeviceImageFormatProperties2 returned "
                   "VkResult %d",
                   layout_mask, tiling_name, create_info->format,
                   create_info->imageType, create_info->usage,
                   create_info->flags, (int)result);
      return VK_ERROR_FORMAT_NOT_SUPPORTED;
   }

   if (panvk_d3d12_image_log_once(linear_only
                                     ? PANVK_D3D12_IMAGE_LOG_LINEAR_LIMITS
                                     : PANVK_D3D12_IMAGE_LOG_LIMITS))
      mesa_loge("panvk_d3d12: image not buildable: layout mask 0x%x "
                "(%s tiling), extent %ux%ux%u, mips %u, layers %u, samples "
                "0x%x: the image exceeds PanVK's answer extent %ux%ux%u, "
                "mips %u, layers %u, samples 0x%x",
                layout_mask, tiling_name,
                create_info->extent.width, create_info->extent.height,
                create_info->extent.depth, create_info->mipLevels,
                create_info->arrayLayers, create_info->samples,
                limits->maxExtent.width, limits->maxExtent.height,
                limits->maxExtent.depth, limits->maxMipLevels,
                limits->maxArrayLayers, limits->sampleCounts);
   return VK_ERROR_FORMAT_NOT_SUPPORTED;
}

/* 图像的内存要求：大小与对齐取 PanVK 的 panvk_GetImageMemoryRequirements2。
 * image 可以是 panvk_image_init 建好布局的临时图像（查询路线，不是 Vulkan
 * 对象），做法同 panvk_GetDeviceImageMemoryRequirements：把临时图像的地址当
 * 句柄传入。本侧建的图像不带稀疏位、不带 DISJOINT 位、不带
 * MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED 位，回答因此是全部平面合起来的字节数与
 * 非稀疏图像的对齐。 */
static VkMemoryRequirements
panvk_d3d12_image_memory_requirements(struct panvk_device *device,
                                      struct panvk_image *image)
{
   const VkImageMemoryRequirementsInfo2 info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
      .image = panvk_image_to_handle(image),
   };
   VkMemoryRequirements2 reqs = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
   };

   panvk_GetImageMemoryRequirements2(panvk_device_to_handle(device), &info,
                                     &reqs);
   return reqs.memoryRequirements;
}

/* 修饰符归类的布局类别。修饰符从缺省、线性、列表与显式修饰符四条路线来，
 * 缺省与列表挑出的修饰符都在 PanVK 支持的名单里；显式修饰符路线也会经过
 * 本节，AFBC 归为 AFBC 类别；作为最后的处理归线性。 */
static uint32_t
panvk_d3d12_image_layout_of(const struct panvk_image *image)
{
   const uint64_t mod = image->vk.drm_format_mod;

   if (drm_is_afbc(mod))
      return PANVK_D3D12_IMAGE_LAYOUT_AFBC;
   if (mod == DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED)
      return PANVK_D3D12_IMAGE_LAYOUT_U_INTERLEAVED;
   return PANVK_D3D12_IMAGE_LAYOUT_LINEAR;
}

/* 把 PanVK 为一张图像建出的布局与两个前端共用的布局函数（pan_wddm_shared_layout）
 * 按同一组属性算出的布局比较：比较本身是 panvk_image.c 的
 * panvk_image_shared_layout_diff（本驱动导出分配时置 CROSS_API 用的同一份），
 * 相同时返回 NULL，不同时返回第一处不同的项。out_modifier 交回图像实际的修饰符
 * 原值：比较不涉及修饰符本身，两侧各自核对修饰符。显式行距只对单 mip 单层的
 * 图像生效（共用函数的规则）。 */
static const char *
panvk_d3d12_image_shared_layout_diff(const struct panvk_image *image,
                                     uint32_t explicit_row_pitch,
                                     uint64_t *out_modifier)
{
   *out_modifier = image->vk.drm_format_mod;
   return panvk_image_shared_layout_diff(image, explicit_row_pitch);
}

/* 建图像信息里的显式行距：pNext 链上的显式修饰符给的第一个平面行距，没有时为 0。
 * 查询与建立都把同一值交给布局比较，两侧比较的就是同一组属性。 */
static uint32_t
panvk_d3d12_image_explicit_row_pitch(const VkImageCreateInfo *create_info)
{
   const VkImageDrmFormatModifierExplicitCreateInfoEXT *explicit =
      vk_find_struct_const(create_info->pNext,
                           IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT);

   if (explicit == NULL || explicit->pPlaneLayouts == NULL ||
       explicit->drmFormatModifierPlaneCount == 0)
      return 0;

   return (uint32_t)explicit->pPlaneLayouts[0].rowPitch;
}

/* 建临时图像并交出大小、对齐、布局类别与平面数。查询与建立判定共用的
 * 后半段：panvk_image_init 的返回值在这里检查（PanVK 的
 * GetDeviceImageMemoryRequirements 不检查），成功之后才向 PanVK 取内存要求。 */
static VkResult
panvk_d3d12_image_fill_info(struct panvk_device *device,
                            const VkImageCreateInfo *create_info,
                            unsigned layout_mask,
                            struct panvk_d3d12_image_info *out_info)
{
   struct panvk_d3d12_image_ci local;
   panvk_d3d12_image_fill_ci(
      to_panvk_physical_device(device->vk.physical), create_info, layout_mask,
      &local);

   struct panvk_image image = {0};
   vk_image_init(&device->vk, &image.vk, &local.ci);
   VkResult result = panvk_image_init(&image, &local.ci);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_image_log_once(PANVK_D3D12_IMAGE_LOG_INIT))
         mesa_loge("panvk_d3d12: image init failed: format %d, extent "
                   "%ux%ux%u, mips %u: panvk_image_init returned VkResult %d",
                   create_info->format, create_info->extent.width,
                   create_info->extent.height, create_info->extent.depth,
                   create_info->mipLevels, (int)result);
      vk_image_finish(&image.vk);
      return result;
   }

   const VkMemoryRequirements reqs =
      panvk_d3d12_image_memory_requirements(device, &image);

   out_info->size = reqs.size;
   out_info->alignment = reqs.alignment;
   out_info->layout = panvk_d3d12_image_layout_of(&image);
   out_info->plane_count = image.plane_count;
   out_info->shared_layout_diff = panvk_d3d12_image_shared_layout_diff(
      &image, panvk_d3d12_image_explicit_row_pitch(create_info),
      &out_info->modifier);
   out_info->shared_layout_match = out_info->shared_layout_diff == NULL;
   vk_image_finish(&image.vk);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_image_query(struct panvk_device *device,
                                 const VkImageCreateInfo *create_info,
                                 unsigned layout_mask,
                                 struct panvk_d3d12_image_info *out_info)
{
   VkImageTiling tiling;

   if (device == NULL || create_info == NULL || out_info == NULL ||
       !panvk_d3d12_image_tiling_for_mask(layout_mask, &tiling)) {
      if (panvk_d3d12_image_log_once(PANVK_D3D12_IMAGE_LOG_PARAMS))
         mesa_loge("panvk_d3d12: image query rejected: device is %s, "
                   "create_info is %s, out_info is %s, layout mask 0x%x: the "
                   "call needs a valid device, a create info, an output "
                   "pointer and one of the seven standard layout masks",
                   device == NULL ? "NULL" : "valid",
                   create_info == NULL ? "NULL" : "valid",
                   out_info == NULL ? "NULL" : "valid", layout_mask);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   char detail[160] = "";

   const char *bad = panvk_d3d12_image_displayable_params_bad(
      create_info, layout_mask, detail, sizeof(detail));
   if (bad != NULL)
      return panvk_d3d12_image_reject(PANVK_D3D12_IMAGE_ENTRY_QUERY, "query",
                                      create_info, layout_mask, detail, bad,
                                      VK_ERROR_INITIALIZATION_FAILED);

   bad = panvk_d3d12_image_displayable_unusable(
      device, create_info, layout_mask, detail, sizeof(detail));
   if (bad != NULL)
      return panvk_d3d12_image_reject(PANVK_D3D12_IMAGE_ENTRY_QUERY, "query",
                                      create_info, layout_mask, detail, bad,
                                      VK_ERROR_FORMAT_NOT_SUPPORTED);

   VkResult explicit_result;
   bad = panvk_d3d12_image_explicit_bad(device, create_info, layout_mask,
                                        detail, sizeof(detail),
                                        &explicit_result);
   if (bad != NULL)
      return panvk_d3d12_image_reject(PANVK_D3D12_IMAGE_ENTRY_QUERY, "query",
                                      create_info, layout_mask, detail, bad,
                                      explicit_result);

   VkResult video_result =
      panvk_d3d12_image_video_check(PANVK_D3D12_IMAGE_ENTRY_QUERY, "query",
                                    create_info, layout_mask);
   if (video_result != VK_SUCCESS)
      return video_result;

   VkResult result =
      panvk_d3d12_image_check_buildable(device, create_info, layout_mask);
   if (result != VK_SUCCESS)
      return result;

   return panvk_d3d12_image_fill_info(device, create_info, layout_mask,
                                      out_info);
}

VkResult
panvk_d3d12_internal_image_create(struct panvk_device *device,
                                  const VkImageCreateInfo *create_info,
                                  unsigned layout_mask, VkDeviceMemory memory,
                                  uint64_t offset, VkImage *out_image,
                                  uint64_t *out_address)
{
   VkImageTiling tiling;

   if (device == NULL || create_info == NULL || out_image == NULL ||
       out_address == NULL || memory == VK_NULL_HANDLE ||
       !panvk_d3d12_image_tiling_for_mask(layout_mask, &tiling)) {
      if (panvk_d3d12_image_log_once(PANVK_D3D12_IMAGE_LOG_PARAMS))
         mesa_loge("panvk_d3d12: image create rejected: device is %s, "
                   "create_info is %s, out_image is %s, out_address is %s, "
                   "memory is 0x%" PRIx64 ", layout mask 0x%x: the call needs "
                   "a valid device, a create info, both output pointers, a "
                   "memory object and one of the seven standard layout masks",
                   device == NULL ? "NULL" : "valid",
                   create_info == NULL ? "NULL" : "valid",
                   out_image == NULL ? "NULL" : "valid",
                   out_address == NULL ? "NULL" : "valid",
                   (uint64_t)memory, layout_mask);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   char detail[160] = "";

   const char *bad = panvk_d3d12_image_displayable_params_bad(
      create_info, layout_mask, detail, sizeof(detail));
   if (bad != NULL)
      return panvk_d3d12_image_reject(PANVK_D3D12_IMAGE_ENTRY_CREATE, "create",
                                      create_info, layout_mask, detail, bad,
                                      VK_ERROR_INITIALIZATION_FAILED);

   bad = panvk_d3d12_image_displayable_unusable(
      device, create_info, layout_mask, detail, sizeof(detail));
   if (bad != NULL)
      return panvk_d3d12_image_reject(PANVK_D3D12_IMAGE_ENTRY_CREATE, "create",
                                      create_info, layout_mask, detail, bad,
                                      VK_ERROR_FORMAT_NOT_SUPPORTED);

   VkResult explicit_result;
   bad = panvk_d3d12_image_explicit_bad(device, create_info, layout_mask,
                                        detail, sizeof(detail),
                                        &explicit_result);
   if (bad != NULL)
      return panvk_d3d12_image_reject(PANVK_D3D12_IMAGE_ENTRY_CREATE, "create",
                                      create_info, layout_mask, detail, bad,
                                      explicit_result);

   VkResult video_result =
      panvk_d3d12_image_video_check(PANVK_D3D12_IMAGE_ENTRY_CREATE, "create",
                                    create_info, layout_mask);
   if (video_result != VK_SUCCESS)
      return video_result;

   VkResult result =
      panvk_d3d12_image_check_buildable(device, create_info, layout_mask);
   if (result != VK_SUCCESS)
      return result;

   struct panvk_d3d12_image_ci local;
   panvk_d3d12_image_fill_ci(
      to_panvk_physical_device(device->vk.physical), create_info, layout_mask,
      &local);

   VkImage vk_image = VK_NULL_HANDLE;
   result = panvk_CreateImage(panvk_device_to_handle(device), &local.ci, NULL,
                              &vk_image);
   if (result != VK_SUCCESS) {
      /* 建图像失败：panvk_CreateImage 超过 UINT32_MAX 字节回
       * VK_ERROR_OUT_OF_DEVICE_MEMORY，其余照它的
       * VkResult 交回。 */
      if (panvk_d3d12_image_log_once(PANVK_D3D12_IMAGE_LOG_CREATE))
         mesa_loge("panvk_d3d12: image create rejected: format %d, extent "
                   "%ux%ux%u, mips %u: panvk_CreateImage failed (VkResult %d)",
                   create_info->format, create_info->extent.width,
                   create_info->extent.height, create_info->extent.depth,
                   create_info->mipLevels, (int)result);
      return result;
   }

   VK_FROM_HANDLE(panvk_image, image, vk_image);
   VK_FROM_HANDLE(panvk_device_memory, mem, memory);

   const uint64_t size =
      panvk_d3d12_image_memory_requirements(device, image).size;
   if (offset > mem->vk.size || size > mem->vk.size - offset) {
      if (panvk_d3d12_image_log_once(PANVK_D3D12_IMAGE_LOG_RANGE))
         mesa_loge("panvk_d3d12: image create rejected: memory is 0x%" PRIx64
                   ", offset %" PRIu64 ", image size %" PRIu64
                   ", the memory object is %" PRIu64
                   " bytes: the offset plus the image size exceeds the "
                   "memory object",
                   (uint64_t)memory, offset, size, mem->vk.size);
      panvk_DestroyImage(panvk_device_to_handle(device), vk_image, NULL);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const VkBindImageMemoryInfo bind_info = {
      .sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO,
      .image = vk_image,
      .memory = memory,
      .memoryOffset = offset,
   };

   result = panvk_BindImageMemory2(panvk_device_to_handle(device), 1,
                                   &bind_info);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_image_log_once(PANVK_D3D12_IMAGE_LOG_BIND))
         mesa_loge("panvk_d3d12: image create rejected: memory is 0x%" PRIx64
                   ", offset %" PRIu64 ", image size %" PRIu64
                   ": panvk_BindImageMemory2 failed (VkResult %d), destroying "
                   "the image",
                   (uint64_t)memory, offset, size, (int)result);
      panvk_DestroyImage(panvk_device_to_handle(device), vk_image, NULL);
      return result;
   }

   *out_image = vk_image;
   /* GPU 地址在绑定时算出，等于内存对象的地址加偏移（平面 0 的起点）。 */
   *out_address = image->planes[0].plane.base;

   /* 建出之后按查询入口的同一组属性核一次布局。共享的描述块由调用方按查询入口的
    * 回答填（D3D12 前端先查询再建堆），这里只把第一处不同写进日志：布局与共用函数
    * 不同只说明这块分配不能按描述块跨 API 打开，图像本身照样可用，因此不失败。 */
   uint64_t modifier = 0;
   const char *diff = panvk_d3d12_image_shared_layout_diff(
      image, panvk_d3d12_image_explicit_row_pitch(create_info),
      &modifier);

   if (diff != NULL && panvk_d3d12_image_log_once(PANVK_D3D12_IMAGE_LOG_LAYOUT))
      mesa_loge("panvk_d3d12: image create: modifier 0x%016" PRIx64
                ", format %d, extent %ux%ux%u, mips %u, layers %u: the layout "
                "differs from the shared layout in %s",
                modifier, create_info->format, create_info->extent.width,
                create_info->extent.height, create_info->extent.depth,
                create_info->mipLevels, create_info->arrayLayers, diff);

   return VK_SUCCESS;
}

void
panvk_d3d12_internal_image_destroy(struct panvk_device *device, VkImage image)
{
   if (device == NULL || image == VK_NULL_HANDLE)
      return;

   panvk_DestroyImage(panvk_device_to_handle(device), image, NULL);
}

/* 前端的平面编号换成 Vulkan 的 aspect，使 panvk_image.h 的 panvk_plane_index
 * 换回同一个平面下标：深度与颜色平面是 0；带模板的深度格式的模板平面在末位，
 * 按 STENCIL 位（panvk_plane_index 对它回答末位）；多平面颜色格式按
 * PLANE_n 位。调用方已核过 plane 小于图像的平面数。 */
static VkImageAspectFlags
panvk_d3d12_image_plane_aspect(const struct panvk_image *img, unsigned plane)
{
   const VkImageAspectFlags aspects = vk_format_aspects(img->vk.format);

   if (aspects & VK_IMAGE_ASPECT_DEPTH_BIT)
      return plane == 0 ? VK_IMAGE_ASPECT_DEPTH_BIT
                        : VK_IMAGE_ASPECT_STENCIL_BIT;
   if (aspects & VK_IMAGE_ASPECT_STENCIL_BIT)
      return VK_IMAGE_ASPECT_STENCIL_BIT;
   if (img->plane_count > 1)
      return VK_IMAGE_ASPECT_PLANE_0_BIT << plane;
   return VK_IMAGE_ASPECT_COLOR_BIT;
}

VkResult
panvk_d3d12_internal_image_subresource(
   struct panvk_device *device, VkImage image, unsigned plane,
   unsigned mip_level, unsigned array_layer,
   struct panvk_d3d12_subresource_info *out_info)
{
   if (device == NULL || image == VK_NULL_HANDLE || out_info == NULL) {
      if (panvk_d3d12_image_log_once(PANVK_D3D12_IMAGE_LOG_SUBRESOURCE))
         mesa_loge("panvk_d3d12: image subresource rejected: device is %s, "
                   "image is 0x%" PRIx64 ", out_info is %s",
                   device == NULL ? "NULL" : "valid", (uint64_t)image,
                   out_info == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   VK_FROM_HANDLE(panvk_image, img, image);

   if (plane >= img->plane_count || mip_level >= img->vk.mip_levels ||
       array_layer >= img->vk.array_layers) {
      if (panvk_d3d12_image_log_once(PANVK_D3D12_IMAGE_LOG_SUBRESOURCE))
         mesa_loge("panvk_d3d12: image subresource rejected: plane %u, mip "
                   "%u, layer %u: the image has %u planes, %u mips and %u "
                   "layers",
                   plane, mip_level, array_layer, img->plane_count,
                   img->vk.mip_levels, img->vk.array_layers);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 偏移、大小、行距、片距与层距取 PanVK 的 panvk_GetImageSubresourceLayout2：
    * 层距进偏移，三维的层数是 1，AFBC 的行距按超级块行的载荷折算。 */
   const VkImageSubresource2 subres = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2,
      .imageSubresource =
         {
            .aspectMask = panvk_d3d12_image_plane_aspect(img, plane),
            .mipLevel = mip_level,
            .arrayLayer = array_layer,
         },
   };
   VkSubresourceLayout2 layout = {
      .sType = VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2,
   };

   panvk_GetImageSubresourceLayout2(panvk_device_to_handle(device), image,
                                    &subres, &layout);

   memset(out_info, 0, sizeof(*out_info));
   out_info->offset = layout.subresourceLayout.offset;
   out_info->size = layout.subresourceLayout.size;
   out_info->row_pitch = layout.subresourceLayout.rowPitch;
   out_info->depth_pitch = layout.subresourceLayout.depthPitch;
   out_info->array_pitch = layout.subresourceLayout.arrayPitch;

   /* AFBC 头部区间是 D3D12 一侧的量（清除与拷贝要知道头部在哪里），Vulkan 的
    * 子资源布局里没有它：头部从子资源的起点到载荷起点（头部之后为满足载荷对齐
    * 的垫）；全零的头部是合法的纯色编码，清掉这一段即整个子资源变成颜色 0。 */
   if (drm_is_afbc(img->vk.drm_format_mod)) {
      struct panvk_physical_device *phys_dev =
         to_panvk_physical_device(device->vk.physical);
      const unsigned arch = pan_arch(phys_dev->kmod.dev->props.gpu_id);
      const struct pan_image_slice_layout *slice =
         &img->planes[plane].plane.layout.slices[mip_level];

      out_info->afbc_header_offset = out_info->offset;
      out_info->afbc_header_size = pan_afbc_body_offset(
         arch, img->vk.drm_format_mod, slice->afbc.header.surface_size_B);
   }

   return VK_SUCCESS;
}

/* 一个格式的能力。两组 tiling 的特性位经格式属性查询取得（VkFormatProperties3
 * 挂进 pNext 链，取 64 位的位）；采样数掩码经图像格式查询取得，问的是"二维、
 * 最优 tiling、用途位与建立标志位为空"的描述——PanVK 在带存储用途时把采样数压
 * 到 1，因此不能带用途位。PanVK 只在格式带颜色或深度模板附件位时并入 4 以上的
 * 采样档，所以只作采样视图的格式掩码只有 1。
 *
 * 格式不受支持时三组特性位为 0，二维最优图像也建不了时采样数掩码为 0；两者都
 * 照实交回，不算失败，也不写日志。 */
VkResult
panvk_d3d12_internal_format_features(struct panvk_device *device,
                                     VkFormat format,
                                     struct panvk_d3d12_format_features *out)
{
   if (device == NULL || out == NULL) {
      if (panvk_d3d12_image_log_once(PANVK_D3D12_IMAGE_LOG_FEATURES))
         mesa_loge("panvk_d3d12: format features rejected: device is %s, "
                   "out is %s: the call needs a valid device and an output "
                   "pointer",
                   device == NULL ? "NULL" : "valid",
                   out == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(device->vk.physical);
   VkPhysicalDevice handle = vk_physical_device_to_handle(&phys_dev->vk);

   VkFormatProperties3 props3 = {
      .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3,
   };
   VkFormatProperties2 props = {
      .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2,
      .pNext = &props3,
   };

   panvk_GetPhysicalDeviceFormatProperties2(handle, format, &props);

   memset(out, 0, sizeof(*out));
   out->optimal_tiling = props3.optimalTilingFeatures;
   out->linear_tiling = props3.linearTilingFeatures;
   out->buffer = props3.bufferFeatures;

   const VkPhysicalDeviceImageFormatInfo2 info = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
      .format = format,
      .type = VK_IMAGE_TYPE_2D,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
   };
   VkImageFormatProperties2 img_props = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
   };

   VkResult result =
      panvk_GetPhysicalDeviceImageFormatProperties2(handle, &info, &img_props);
   if (result == VK_SUCCESS)
      out->sample_counts = img_props.imageFormatProperties.sampleCounts;

   return VK_SUCCESS;
}

/* 回答"这个建图像参数能不能按显式修饰符掩码建"，供后端表"能否用显式修饰符"一项
 * 调用。本函数不另写条件，判定与查询、建立两个入口在显式修饰符掩码上的拒绝条件
 * 是同一份函数：
 *   - panvk_d3d12_image_explicit_bad：pNext 链上的修饰符信息（修饰符恰好一项、
 *     线性显式修饰符带一项平面布局与行距），图像二维、单采样、颜色格式，修饰符是
 *     线性/AFBC/16x16 交错，AFBC 的资格（不按扫描格式收窄），交错的两条限制，
 *     多层显式布局的层距；
 *   - panvk_d3d12_image_buildable_bad：按显式修饰符掩码的 tiling 问物理设备的图像
 *     格式查询，核 extent、mip、层数与采样数的上限。
 * 两个入口在显式修饰符掩码上另经的可显示与视频两组核对只对各自的掩码判，在这里
 * 不起作用。因此本项回答"能用"时，同一建图像信息的显式修饰符查询不会因这些条件
 * 被拒绝。
 *
 * 本入口不写日志，拒绝的原因经 out_reason 交回一句英文静态串，由调用方按原因写
 * 一次。逻辑设备不在或参数为空时回 VK_ERROR_INITIALIZATION_FAILED，原因串为空。
 *
 * 所有权：不建 Vulkan 对象，create_info 只在调用期间读取。 */
VkResult
panvk_d3d12_internal_image_explicit_usable(
   struct panvk_device *device, const VkImageCreateInfo *create_info,
   const char **out_reason)
{
   const unsigned mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER;
   VkImageFormatProperties limits;
   VkResult result = VK_SUCCESS;
   char detail[160] = "";
   bool linear_probe = false;
   const char *bad;

   if (out_reason != NULL)
      *out_reason = NULL;
   if (device == NULL || create_info == NULL || out_reason == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;

   bad = panvk_d3d12_image_explicit_bad(device, create_info, mask, detail,
                                        sizeof(detail), &result);
   if (bad == NULL)
      bad = panvk_d3d12_image_buildable_bad(device, create_info, mask,
                                            &linear_probe, &result, &limits);
   if (bad != NULL) {
      *out_reason = bad;
      return VK_ERROR_FORMAT_NOT_SUPPORTED;
   }

   return VK_SUCCESS;
}

#endif /* PAN_WDDM */
