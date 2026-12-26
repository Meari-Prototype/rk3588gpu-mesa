/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_IMAGE_H
#define PANVK_IMAGE_H

#include "util/format/u_format.h"

/* PAN_WDDM 不在编译命令行上：这个头在 Windows 上按 _WIN32 定义它（pan_kmod.h
 * 同样引入）。下面的稀疏身份 BO 字段据此判断，因此要在它之后写。 */
#include "lib/kmod/pan_wddm_abi.h"

#include "vk_format.h"
#include "vk_image.h"
#include "vk_internal_exts.h"
#include "vk_util.h"

#include "pan_image.h"

#define PANVK_MAX_PLANES 3

struct panvk_device_memory;
struct panvk_physical_device;
struct panvk_image;
struct pan_kmod_bo;

/* 视频图像的内存对齐：64 KiB（与 D3D12 的 D3D12_LAYOUT_ALIGNMENT_DEFAULT 同一取值）。
 * 理由同 D3D12：布局按 64 行取齐，色度起点与层距都是 64 KiB 的整数倍，4 KiB 的
 * 小资源对齐放不下这份布局；分配大小也按这个对齐向上取整。 */
#define PANVK_VIDEO_IMAGE_ALIGNMENT (UINT64_C(64) * 1024)

/* 视频图像的布局摘要：公共层 VideoFormatLayout.h 的 vfmtComputeD3d12Layout 算出的那一份
 * 布局里本模块要用的几项——平面数、对齐高度、各平面共用的行距、每平面在层内的
 * 起点、层大小、层距与总大小。视频单元只认这一种排法，建图像时算一次、建成后
 * 核对一侧记下，供绑定内存、取地址与写表面描述符读（只读）。解码写出的画面与编码
 * 输入（VIDEO_ENCODE_SRC）按这一份排；其余图像（含编码 DPB，它的摘要在下面另一
 * 张里）valid 为假，其余字段为 0。 */
struct panvk_video_image_layout {
   bool valid;
   uint8_t plane_count;
   uint32_t aligned_height_px;
   uint64_t row_pitch_B;
   uint64_t slice_size_B;
   uint64_t array_stride_B;
   uint64_t total_size_B;
   uint64_t plane_offset_B[PANVK_MAX_PLANES];
};

/* 编码 DPB 图像的布局摘要：每层是一份重建帧，层内依次是 FBC 头、FBC 体、缩略帧与
 * 同位运动矢量（panvk_video_image.c 的 panvk_video_enc_recon_layout）。valid 为真
 * 时 codec 是编码格式，取值与 panvk_video_enc_rules.h 的
 * enum panvk_video_enc_codec 相同（0 = H.264、1 = H.265）；layer_stride_B 是层距
 * （一份重建帧的合计按 64 KiB 取整），total_size_B 是层距乘层数。不带
 * VIDEO_ENCODE_DPB 用途的图像 valid 为假，其余字段为 0。 */
struct panvk_video_enc_image_layout {
   bool valid;
   uint32_t codec;
   uint64_t layer_stride_B;
   uint64_t total_size_B;
};

/* 编码 DPB 图像一层（一份重建帧）内的四块：偏移与字节数。算法与 D3D12 的
 * d3d12_video_enc_recon_layout 相同，常量取编码库的头（venc_h264.h、venc_h265.h）。
 * FBC 体紧接 FBC 头（编码库按"头的地址加 FbcHdrSize"算体的地址），缩略帧与同位
 * 运动矢量按 4 KiB 取整，末尾按同一对齐补到 total_B；H.264 没有同位运动矢量块
 * （字节数为 0，偏移等于 total_B）。 */
struct panvk_video_enc_recon_layout {
   uint64_t fbc_header_offset_B;
   uint64_t fbc_body_offset_B;
   uint64_t thumbnail_offset_B;
   uint64_t colocated_mv_offset_B;
   uint64_t total_B;
   uint64_t fbc_header_B;
   uint64_t fbc_body_B;
   uint64_t thumbnail_B;
   uint64_t colocated_mv_B;
};

/* 图像用途里有没有视频图像的那几位：解码写出的两位（VIDEO_DECODE_DST 与
 * VIDEO_DECODE_DPB）与编码的两位（VIDEO_ENCODE_SRC 与 VIDEO_ENCODE_DPB）。有的话
 * 图像不由普通图像的排法决定：解码那两位与编码输入按公共层的视频布局排
 * （panvk_video_image_fill_layout），编码 DPB 按编码库的重建帧布局排
 * （panvk_video_enc_recon_layout）。只带 VIDEO_DECODE_SRC 的图像不是解码写出的
 * 画面，不在解码之内；VIDEO_ENCODE_DST 保留给将来的用途，本驱动不收。 */
static inline bool
panvk_image_is_video_usage(VkImageUsageFlags usage)
{
   return (usage & (VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |
                    VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR |
                    VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR |
                    VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR)) != 0;
}

/* 图像用途里有没有编码 DPB 的一位。这种图像每层是一份重建帧，用途只有这一位
 * （带别的用途时建图像拒绝）。 */
static inline bool
panvk_image_is_encode_dpb_usage(VkImageUsageFlags usage)
{
   return (usage & VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR) != 0;
}

/* 建视图时应用通过 VkImageViewUsageCreateInfo 请求的用途；没有这个结构时为 0
 * （视图用途取图像用途，不会超出）。 */
static inline VkImageUsageFlags
panvk_image_view_requested_usage(const VkImageViewCreateInfo *info)
{
   const VkImageViewUsageCreateInfo *usage_info =
      vk_find_struct_const(info->pNext, IMAGE_VIEW_USAGE_CREATE_INFO);

   return usage_info != NULL ? usage_info->usage : 0;
}

/* 视图请求的用途里超出图像用途的那些位，0 表示合规。图像用途按公共层
 * vk_image_view_init 的同一算法取：先按 vk_image_expand_aspect_mask 展开视图的
 * aspect，再由 vk_image_usage 按深度模板的规则取（只选模板时取 stencilUsage，
 * 两者都选时取交集）。驱动内部建的视图不受这一条（公共层同样不核）。 */
static inline VkImageUsageFlags
panvk_image_view_usage_excess(const struct vk_image *image,
                              const VkImageViewCreateInfo *info)
{
   if (info->flags & VK_IMAGE_VIEW_CREATE_DRIVER_INTERNAL_BIT_MESA)
      return 0;

   const VkImageUsageFlags requested = panvk_image_view_requested_usage(info);
   const VkImageAspectFlags aspects =
      vk_image_expand_aspect_mask(image, info->subresourceRange.aspectMask);

   return requested & ~vk_image_usage(image, aspects);
}

/* 视频图像的布局换算与核对（定义在 panvk_video_image.c）：
 *   fill_layout    按格式、宽高与层数取公共层的布局，写进摘要；
 *   check_create   建图像入口的核对：不是视频用途时回 VK_SUCCESS 且摘要的 valid
 *                  为假（不参与）；是视频用途而形状不受理时写一行原因并回
 *                  VK_ERROR_FORMAT_NOT_SUPPORTED；
 *   check_layout   建成后逐平面核对偏移、行距与层距，不一致时写一行并回
 *                  VK_ERROR_INITIALIZATION_FAILED。 */
VkResult
panvk_video_image_fill_layout(VkFormat format, uint32_t width, uint32_t height,
                              uint32_t layers,
                              struct panvk_video_image_layout *out);

VkResult
panvk_video_image_check_create(const VkImageCreateInfo *pCreateInfo,
                               struct panvk_video_image_layout *layout);

VkResult
panvk_video_image_check_layout(const struct panvk_image *image);

/* 编码 DPB 图像（panvk_video_image.c）：
 *   panvk_video_enc_recon_layout 按编码格式、图像的像素宽高算一份重建帧的四块偏移
 *                  与合计。codec 取 enum panvk_video_enc_codec 的值，宽高须为编码
 *                  库的配置界内（64～4096 × 64～2304）的偶数；不受理时回
 *                  VK_ERROR_FORMAT_NOT_SUPPORTED 且不写 *out（全 0）。
 *   panvk_video_enc_image_check_create  建图像入口的核对：二维、1 级 mip、1 采样、
 *                  两种 4:2:0 视频格式、宽高为编码库界内的偶数、profile 列表恰有
 *                  一个编码 profile、用途只有 VIDEO_ENCODE_DPB；不合时写一行原因并
 *                  回 VK_ERROR_FORMAT_NOT_SUPPORTED，摘要写进 layout。
 *   panvk_video_enc_image_layout_get    读一张图像的编码摘要（只读）。是编码 DPB
 *                  图像时回 true 并写 *out；否则 *out 全 0、回 false。 */
VkResult
panvk_video_enc_recon_layout(uint32_t codec, uint32_t width, uint32_t height,
                             struct panvk_video_enc_recon_layout *out);

VkResult
panvk_video_enc_image_check_create(const VkImageCreateInfo *pCreateInfo,
                                   struct panvk_video_enc_image_layout *layout);

bool
panvk_video_enc_image_layout_get(const struct panvk_image *image,
                                 struct panvk_video_enc_image_layout *out);

/* Right now, planar YUV images are treated as N different images, hence the 1:1
 * association between pan_image and pan_image_plane, but this can be optimized
 * once planar YUV support is hooked up. */
struct panvk_image_plane {
   struct pan_image image;
   struct pan_image_plane plane;

   struct panvk_device_memory *mem;

   /* Plane offset inside the memory object. */
   uint64_t mem_offset;
};

struct panvk_image {
   struct vk_image vk;

   struct {
      VkDeviceAddress device_address;
#ifdef PAN_WDDM
      /* 稀疏图像的身份 BO：建立时向 VidMm 预留一段 GPU 地址，这块分配只承载
       * 身份，device_address 是该段的起点。销毁时 pan_kmod_bo_put 放掉它，段里的
       * 页表映射随之消失。非稀疏图像为 NULL。 */
      struct pan_kmod_bo *bo;
#endif
   } sparse;

   uint8_t plane_count;
   struct panvk_image_plane planes[PANVK_MAX_PLANES];

   /* 视频图像的布局摘要（见上）。只读：建图像时由 panvk_video_image.c 填入并核对，
    * 之后不改。 */
   struct panvk_video_image_layout video;

   /* 编码 DPB 图像的布局摘要（见上）。只读：建图像时由 panvk_video_image.c 填入，
    * 之后不改。同一张图像只会填两张摘要之一。 */
   struct panvk_video_enc_image_layout video_enc;

   /* 应用在 VkImageCreateInfo 里给的用途（usage 与 stencil usage），不含
    * panvk_image_init 为元操作补的位。导出给 D3D 时资源标志按它换算：补的位
    * （传输目的补颜色附件与存储、颜色附件补采样）是本驱动内部拷贝用的，写进
    * 描述块会让打开方要求它不需要的用途。 */
   VkImageUsageFlags app_usage;
   VkImageUsageFlags app_stencil_usage;

   /* 选修饰符时的用途：补过元操作的前置位、还没按选出的修饰符补后置位。绑定
    * 导入内存时换修饰符，按这一份与建图时同一组条件重判（panvk_image_mod_rules.h），
    * 换成之后由它重新补后置位。mod_iusage 是同一时刻交给修饰符处理表的用途。 */
   VkImageUsageFlags mod_usage;
   VkImageUsageFlags mod_stencil_usage;
   struct pan_image_usage mod_iusage;

   /* 建图时显式给的第一个平面行距（VkImageDrmFormatModifierExplicitCreateInfoEXT）；
    * 带 D3D 纹理句柄的单级单层 LINEAR 图像取建侧的共享线性行距
    * （panvk_image_mod_rules_import_linear_pitch）；都没有时为 0。绑定导入内存
    * 按描述换布局后取描述交给共用布局函数的那个值。
    * 与共用布局函数比较布局时原样交给它（只有建图给了显式行距才按显式布局比）。 */
   uint32_t explicit_row_pitch;

   /* One image each for 2x 4x 8x 16x. We don't support more than 16x. */
   VkImage ms_imgs[4];
};

VK_DEFINE_NONDISP_HANDLE_CASTS(panvk_image, vk.base, VkImage,
                               VK_OBJECT_TYPE_IMAGE)

/* Check whether it is possible that images in a given configuration may use
 * AFBC tiling. This function does not have access to all of the relevant
 * image configuration, and returns true if any images with the specified
 * configuration subset may use AFBC. */
bool panvk_image_can_use_afbc(
   struct panvk_physical_device *phys_dev, VkFormat fmt,
   VkImageUsageFlags usage, VkImageType type, VkImageTiling tiling,
   VkImageCreateFlags flags);

static inline unsigned
panvk_plane_index(const struct panvk_image *image,
                  VkImageAspectFlags aspect_mask)
{
   switch (aspect_mask) {
   default:
      return 0;
   case VK_IMAGE_ASPECT_PLANE_1_BIT:
      return 1;
   case VK_IMAGE_ASPECT_PLANE_2_BIT:
      return 2;
   case VK_IMAGE_ASPECT_STENCIL_BIT:
      assert(image->plane_count > 0);
      return image->plane_count - 1;
   }
}

static inline bool
panvk_image_is_interleaved_depth_stencil(const struct panvk_image *image){
   return image->plane_count == 1 &&
          vk_format_aspects(image->vk.format) ==
             (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
}

static inline bool
panvk_image_is_planar_depth_stencil(const struct panvk_image *image){
   return image->plane_count > 1 &&
          vk_format_aspects(image->vk.format) ==
             (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
}

static inline enum pipe_format
panvk_image_depth_only_pfmt(const struct panvk_image *image)
{
   assert(vk_format_has_depth(image->vk.format));

   return util_format_get_depth_only(image->planes[0].image.props.format);
}

static inline enum pipe_format
panvk_image_stencil_only_pfmt(const struct panvk_image *image)
{
   assert(vk_format_has_stencil(image->vk.format));

   return util_format_stencil_only(
      image->planes[image->plane_count - 1].image.props.format);
}

VkResult panvk_image_init(struct panvk_image *image,
                          const VkImageCreateInfo *pCreateInfo);

#ifdef _WIN32
/* 把图像各平面已建出的布局与两个前端共用的布局函数（pan_wddm_shared_layout）按
 * 同一组属性算出的布局比较，相同时返回 NULL，不同时返回第一处不同的项（英文
 * 静态字符串，写日志用）。比较口径：总长与层距；每级相对第 0 级的偏移与字节数；
 * 各级的行距与片距（AFBC 比头部行距与面距，线性与交错比载荷行距与片距）；比较
 * 本身是 pan_wddm_shared_layout_compare，gallium 打开描述块来源时用同一个。
 * explicit_row_pitch 交给共用函数，共用函数只对单级、单层、二维生效，其余忽略；
 * 调用方只在建图时显式给了行距时传它，否则传 0（PanVK 的隐式布局对应共用函数的
 * 隐式布局，单级时两者总长差 4 KiB 取整）。
 * 本驱动导出分配时据此置描述块的 CROSS_API，D3D12 前端据此判定图像能否与 D3D
 * 用户态驱动共享；两处用同一份比较、同一个传参约定。 */
const char *panvk_image_shared_layout_diff(const struct panvk_image *image,
                                           uint32_t explicit_row_pitch);

/* 图像已建出的布局的六项事实（pan_wddm_shared_layout_facts_of：修饰符、平面数、
 * 平面 0 第 0 级的 WSI 行距、层距、平面 1 起点、总长），口径与描述块的同名字段
 * 相同。导出写描述块与绑定导入的内存时核描述块都取它。成功回真；修饰符不在可共享
 * 布局表内时行距记 0 并回真（核对在修饰符一项拒绝），表内修饰符算不出行距时回假
 * （行距函数写日志）。 */
struct pan_wddm_shared_layout_facts;
bool panvk_image_shared_layout_facts(const struct panvk_image *image,
                                     struct pan_wddm_shared_layout_facts *out);

/* 外部内存判定入口（panvk_ext_mem_win32.h 的 panvk_ext_mem_win32_plan）的图像
 * 输入：类型、格式、平铺、应用给的用途、建图标志、采样数与平面数取这张图像的；
 * modifier_known 为假时（建图核对时修饰符还没选）不交修饰符。建图核对、专用导出
 * 与绑定导入的内存三处都取它，与物理设备查询按同一组字段判 */
struct panvk_ext_mem_win32_facts;
void panvk_image_ext_mem_win32_facts(const struct panvk_image *image,
                                     bool modifier_known,
                                     struct panvk_ext_mem_win32_facts *out);
#endif

struct panvk_sparse_block_desc {
   struct VkExtent3D extent;
   uint64_t size_B;

   /* Whether this is a standard (as defined by Vulkan) sparse block size, for
    * the given arguments */
   bool standard;
};

struct panvk_sparse_block_desc panvk_get_sparse_block_desc(VkImageType type, VkFormat format);

static inline bool
panvk_sparse_block_is_valid(struct panvk_sparse_block_desc desc) { return desc.size_B > 0; }

VkSparseImageFormatProperties panvk_get_sparse_image_fmt_props(VkImageType type, VkFormat format);

#endif
