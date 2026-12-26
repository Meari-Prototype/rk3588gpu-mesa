/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-TEX-INTOP、D12-PVK-DEV
 *
 * 在内部逻辑设备上核对纹理的 PanVK 一侧（panvk_d3d12_image.c 的五个入口）与
 * 前端适配（d3d12_texture_panvk.c 的后端表五项）。由 d3d12_panvk_device_test 在
 * 绑定用例之后、拆逻辑设备之前调用。
 *
 * 覆盖：导入一块内存，建一维、二维数组、三维、立方、15 级 mip、4 采样、8 采样、
 * D24S8、线性各一个，以及两张采样器反馈形状（35×35 与 19×19 两层的
 * R32G32_UINT，存储加采样用途、不用 AFBC），绑在偏移 0 与 64 KiB；每种先查询
 * 后建立，核大小、对齐、布局类别与平面数，查询与建立的大小相同；子资源偏移、
 * 行距与 AFBC 头部区间
 * 按层与 mip 核对，D24S8 另核模板平面；全允许掩码下查询交回的大小与对齐与
 * PanVK 的 panvk_GetDeviceImageMemoryRequirements 相同；禁用 AFBC 的掩码下建
 * 出的图像不是 AFBC。BC1 在本机无法创建：
 * 假 kmod 设备的 DEV_QUERY 应答里 texture_features 全 0，压缩格式全部不支持，
 * 用例核对的是"判不可建、写原因、返回 VK_ERROR_FORMAT_NOT_SUPPORTED"（真机
 * 能不能建由格式能力入口回答）。仅线性掩码下 BC1 与 4 采样判不可建，
 * 与其它掩码下的拒绝分开计数，之后 BC1 与超宽图像的拒绝仍写原因。参数为空、
 * 掩码不是标准取值、下标越界、偏移加大小超过内存对象各拒一次；拆完之后建与
 * 拆的次数相等。
 *
 * 可显示资源的两个路线（D12-PRES-DISP 的 PanVK 一侧）：1920×1080 的
 * B8G8R8A8 按 AFBC 掩码查询与建立，核修饰符是 0x0800000000000051、大小不小于
 * 内核的 AFBC 总长、AFBC 头部区间非 0；按显式线性修饰符建，核子资源行距是
 * 显式给的 7680；16 位浮点按线性建（行距 15360，按 256 字节对齐）、
 * 按 AFBC 掩码请求时判不可建；参数不全与形状不合各拒一次。真后端表另走一遍
 * 两条路线，核建图像参数的 row_pitch 到子资源行距的转交。
 *
 * 后端表五项经真的后端表（d3d12_device_backend_panvk）走一遍：建图像参数换成
 * VkImageCreateInfo、可转换格式表换成格式列表、三维的深度折进 extent、深度模板
 * 的平面数、PanVK 的两个信息结构复制进前端的结构，以及参数为空、格式没有
 * Vulkan 对应项、资源类型不是纹理、逻辑设备缺席四个拒绝；另核格式能力的三组
 * 特性位与二维最优图像的采样数掩码（本机是 v10，没有 2 采样）。另经假后端核对
 * 五项收下的参数与交回的取值，并注入一次建立失败。后端表的视图两项同样两路
 * 核对：真后端表上建拆一个视图并与分发表建的同参数视图对照两份描述，假后端
 * 上核参数、次序、描述字节与失败注入。
 *
 * 视图两项（panvk_d3d12_view.c）：二维、二维数组子范围、立方与立方数组、三维、
 * 一维与一维数组、深度平面与模板平面、分量映射与 AFBC 图像各建一个视图；每个
 * 视图经内部入口与分发表（PanVK 自己建视图的同一条路）各建一份，两份 32 字节
 * 描述（SRV 的纹理描述与 UAV 的存储描述）除指向各自视图描述表的数据地址外逐
 * 字节对照；图像没有存储用途时存储描述交全 0；只作渲染目标与只作传输的图像
 * 照样建出视图并交出纹理描述。参数为空、视图维度与图像类型不符（含头文件之
 * 外的维度值）、aspect 越界、mip 与层的范围越界、个数 0 各拒一次；建与拆的
 * 次数相等。对照要读分发表建出
 * 的视图的 descs，本文件为此按 v10 包含 panvk_image_view.h（文件尾的包含注释）。
 *
 * 分配信息的纹理分支另与建立结果对照：经真后端表查询并建一张
 * 256×256 的图像，再按同一描述取 pfnCheckResourceAllocationInfo；分配信息的大小
 * 不小于查询交回的大小，对齐与建立时用的一致。一维、三维、立方与 u-interleaved
 * 四种描述同样各对照一次，覆盖每种维度与布局类别。
 *
 * 显式修饰符路线（跨 API 共享的纹理按描述块记下的修饰符重建）：缺省路线取回的
 * 修饰符按只含一项的列表重建，修饰符、大小与"布局与共用布局函数相同"三项都相同；
 * 1920×1080 的显式线性（行距 7680）、AFBC 0x51 与 7 级 mip 的 16x16 交错各建
 * 一次；带存储用途的图像按 AFBC 0x51 判不可建，链上没有修饰符信息、修饰符不在
 * 三种之内、列表不是恰好一项、多层显式修饰符没有层距各拒一次。
 *
 * 可变格式的颜色图像按格式列表决定能否用 AFBC：表里是同族的格式（UNORM、sRGB、
 * UINT、SINT、SNORM）时仍是 AFBC；表里有压缩模式不同的格式或没有格式列表时不是
 * AFBC，按 u-interleaved 建，查询与建立的大小相同；深度模板图像不受这条判定影响；
 * 可显示 AFBC 掩码下表里有压缩模式不同的格式时写原因拒绝。每条输入另直接经 AFBC
 * 的判定入口判一次，回答与查询选出的修饰符一致；各格式的压缩模式由
 * pan_afbc_format 求出并打印。
 *
 * 内存一节的打开一项：经真后端表打开一块借来的分配，同一句柄在打开期间再导入
 * 一次命中同一块 BO（引用计数 2），释放之后再导入从 1 起（借来的 BO 已经放干净）；
 * 假后端核参数、交回的内存对象与地址，并注入一次打开失败。
 *
 * 返回失败数，0 表示全过。
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 视图描述的逐字节对照要读 PanVK 视图的 descs：panvk_image_view.h 要求先定义
 * PAN_ARCH。定义放在所有包含之前，与按架构的编译单元同一展开次序（先于它
 * 的头会把 genxml/gen_macros.h 按"未定义 PAN_ARCH"展开成 common_pack.h，
 * 守卫占住之后 v10_pack.h 就装不进来）。用例运行在假 kmod 设备上，它是 v10
 * （与开发板相同），这里的 panvk 头都按 v10 展开。descs 在 v10、v12、v13 上
 * 相同（panvk_d3d12_view.c 的文件头注释），对照读 tex[0] 与 storage_tex[0]。 */
#define PAN_ARCH 10

#include "util/macros.h"

#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_layout_rules.h"
#include "d3d12_resource.h"
#include "d3d12_texture_rules.h"

#include "panvk_device.h"

#include "panvk_image_view.h"

#include "panvk_d3d12.h"

/* 表中各格式的 AFBC 压缩模式由 pan_afbc_format 求出：PanVK 选修饰符（panvk_image.c
 * 的 panvk_image_can_use_afbc）与 gallium panfrost 的 pan_legalize_format 用的是
 * 同一个函数，用例因此与驱动的判定按同一份取值比较，不手写模式值。 */
#include "pan_afbc.h"

/* pipe 格式到 VkFormat 的换算 d3d12_panvk_vk_format（后端各项与本文件同一个
 * 函数）。 */
#include "d3d12_panvk_backend.h"

/* kmod 的借来导入：打开的分配在释放之后再导入同一个句柄时引用计数从 1 起，
 * 用例据此核对上一块借来的 BO 已经放干净。 */
#include "lib/kmod/pan_kmod.h"
#include "lib/kmod/pan_wddm_kmod.h"   /* pan_kmod_bo_import_wddm 的声明 */
#include "util/u_atomic.h"

#include "drm-uapi/drm_fourcc.h"

/* PanVK 的设备级内存要求入口，定义在 panvk_image.c。PanVK 的头文件只经
 * panvk_entrypoints 取它的地址、不给原型，用例直接调用，因此在此声明。 */
VKAPI_ATTR void VKAPI_CALL
panvk_GetDeviceImageMemoryRequirements(
   VkDevice device, const VkDeviceImageMemoryRequirements *pInfo,
   VkMemoryRequirements2 *pMemoryRequirements);

/* 已建图像的内存要求入口，同一份来源。用例用它核对查询交回的大小与建出的图像
 * 相同。 */
VKAPI_ATTR void VKAPI_CALL
panvk_GetImageMemoryRequirements2(VkDevice device,
                                  const VkImageMemoryRequirementsInfo2 *pInfo,
                                  VkMemoryRequirements2 *pMemoryRequirements);

/* AFBC 的判定入口，定义在 panvk_d3d12_image.c。头文件不声明这一项（只有本用例
 * 调用），用例在此声明；回答与查询、建立选出的修饰符按同一份判定。 */
const char *
panvk_d3d12_image_afbc_unusable_for_test(struct panvk_device *device,
                                         const VkImageCreateInfo *create_info,
                                         char *detail, size_t detail_size);

static int failures;
static int created;
static int destroyed;

#define CHECK(cond, what)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   %s\n", what);                                          \
      } else {                                                                 \
         printf("  FAIL %s\n", what);                                          \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 导入的内存对象：1 GiB，按 64 KiB 对齐，属性位 DEVICE_LOCAL（假设备的
 * 内存类型 0 就是它）。最大的图像是 16384² 的 15 级 mip 链，约 350 MiB。 */
#define TEXTURE_MEM_SIZE ((uint64_t)1 << 30)
#define TEXTURE_MEM_ALIGN ((uint64_t)64 * 1024)
#define TEXTURE_MEM_PROPS 1u /* VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT */

static VkDeviceMemory tex_mem = VK_NULL_HANDLE;
static uint64_t tex_mem_address;

static bool
import_memory(struct panvk_device *ldev)
{
   VkResult result = panvk_d3d12_internal_memory_import(
      ldev, 0x10, (void *)(uintptr_t)0x20, TEXTURE_MEM_SIZE,
      TEXTURE_MEM_ALIGN, TEXTURE_MEM_PROPS, false, &tex_mem, &tex_mem_address,
      NULL);
   return result == VK_SUCCESS && tex_mem != VK_NULL_HANDLE &&
          tex_mem_address != 0;
}

/* 一张要建的图像：create_info 与布局类别掩码。offset 是绑定偏移（0 或
 * 64 KiB）。 */
struct tex_image_case {
   const char *name;
   VkImageCreateInfo ci;
   unsigned layout_mask;
   uint64_t offset;
   uint32_t expect_planes;
   uint32_t expect_layout; /* 0 表示不限定单一类别 */
};

#define TEX_USAGE_SAMPLED                                                     \
   (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |       \
    VK_IMAGE_USAGE_SAMPLED_BIT)

static VkImage
make_image(struct panvk_device *ldev, const struct tex_image_case *c,
           struct panvk_d3d12_image_info *out_info)
{
   VkResult result = panvk_d3d12_internal_image_query(ldev, &c->ci,
                                                      c->layout_mask,
                                                      out_info);
   CHECK(result == VK_SUCCESS, c->name);
   if (result != VK_SUCCESS)
      return VK_NULL_HANDLE;

   CHECK(out_info->size > 0 && out_info->alignment == 4096 &&
            out_info->plane_count == c->expect_planes,
         "query answers a non-zero size, the 4096 alignment and the plane count");

   if (c->expect_layout != 0)
      CHECK(out_info->layout == c->expect_layout,
            "query answers the expected layout category");

   VkImage image = VK_NULL_HANDLE;
   uint64_t address = 0;
   result = panvk_d3d12_internal_image_create(ldev, &c->ci, c->layout_mask,
                                              tex_mem, c->offset, &image,
                                              &address);
   CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE && address != 0,
         "image created and bound at the offset");
   if (result != VK_SUCCESS)
      return VK_NULL_HANDLE;

   created++;
   CHECK(address == tex_mem_address + c->offset,
         "image address is the memory address plus the offset");
   return image;
}

/* 建出的一张图像连着查询交回的信息，供子资源核对。 */
struct tex_image {
   const char *name;
   VkImage image;
   struct panvk_d3d12_image_info info;
};

static void
check_subresource(struct panvk_device *ldev, const struct tex_image *t,
                  unsigned plane, unsigned mip, unsigned layer,
                  const char *what)
{
   struct panvk_d3d12_subresource_info sub;

   VkResult result = panvk_d3d12_internal_image_subresource(
      ldev, t->image, plane, mip, layer, &sub);
   CHECK(result == VK_SUCCESS, what);
   if (result != VK_SUCCESS)
      return;

   CHECK(sub.offset + sub.size <= t->info.size,
         "subresource lies inside the image size");
   CHECK(sub.row_pitch > 0, "subresource answers a non-zero row pitch");
   CHECK(sub.afbc_header_offset == 0 || sub.afbc_header_offset == sub.offset,
         "AFBC header starts at the subresource offset");
   if (t->info.layout == PANVK_D3D12_IMAGE_LAYOUT_AFBC)
      CHECK(sub.afbc_header_size > 0 && sub.afbc_header_size < sub.size,
            "AFBC header range is non-zero and smaller than the subresource");
   else
      CHECK(sub.afbc_header_offset == 0 && sub.afbc_header_size == 0,
            "non-AFBC subresource answers no header range");
}

static void
drop_image(struct panvk_device *ldev, VkImage image)
{
   if (image == VK_NULL_HANDLE)
      return;

   panvk_d3d12_internal_image_destroy(ldev, image);
   destroyed++;
}

/* 后端表的五项两张：先经真的后端表走一遍建拆与查询，再经假后端核对参数。
 * 真后端表的实现在 d3d12_texture_panvk.c。 */
static void
case_backend_table(struct panvk_device *ldev)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   struct d3d12_device dev = {0};
   struct d3d12_image_params params;
   struct d3d12_texture_info info;
   struct d3d12_texture_subresource_info sub;
   struct d3d12_format_family_info family;
   void *image;
   uint64_t address;
   HRESULT hr;

   printf("D12-TEX-INTOP: backend table\n");
   dev.logical_device = ldev;

   /* 二维颜色图：查询、建立、子资源、销毁四项各一次。 */
   memset(&params, 0, sizeof(params));
   params.type = D3D12DDI_RT_TEXTURE2D;
   params.format = PIPE_FORMAT_R8G8B8A8_UNORM;
   params.width = 256;
   params.height = 256;
   params.depth_or_layers = 1;
   params.mip_levels = 1;
   params.sample_count = 1;
   params.usage = D3D12_IMAGE_USAGE_TRANSFER_SRC |
                  D3D12_IMAGE_USAGE_TRANSFER_DST | D3D12_IMAGE_USAGE_SAMPLED;
   params.layout_mask = D3D12_IMAGE_LAYOUT_MASK_ALL;

   hr = backend->image_query(&dev, &params, &info);
   CHECK(hr == S_OK && info.size > 0 && info.alignment == 4096 &&
            info.plane_count == 1,
         "backend query answers the PanVK image info");

   image = NULL;
   address = 0;
   hr = backend->image_create(&dev, &params, D3D12_PANVK_FROM_VK(tex_mem), 0, &image, &address);
   CHECK(hr == S_OK && image != NULL && address == tex_mem_address,
         "backend create binds the image at the offset");
   if (hr == S_OK) {
      created++;
      hr = backend->image_subresource(&dev, image, 0, 0, 0, &sub);
      CHECK(hr == S_OK && sub.offset == 0 && sub.size > 0 && sub.row_pitch > 0,
            "backend subresource answers the layout");
      backend->image_destroy(&dev, image);
      destroyed++;
   }

   /* 参数在换算之前拒绝：为空、格式没有 Vulkan 对应项、资源类型不是纹理、
    * 逻辑设备缺席。 */
   CHECK(backend->image_query(&dev, NULL, &info) == E_FAIL,
         "backend query rejects null image params");
   {
      struct d3d12_image_params bad = params;

      bad.format = PIPE_FORMAT_NONE;
      CHECK(backend->image_query(&dev, &bad, &info) == E_FAIL,
            "backend query rejects a format with no Vulkan counterpart");
      bad = params;
      bad.type = D3D12DDI_RT_BUFFER;
      CHECK(backend->image_query(&dev, &bad, &info) == E_FAIL,
            "backend query rejects a buffer resource type");
   }
   {
      struct d3d12_device none = {0};

      CHECK(backend->image_query(&none, &params, &info) == E_FAIL,
            "backend query rejects a device without the internal PanVK device");
   }

   /* 无类型格式：可转换格式表换成 Vulkan 的格式列表，图像按族内代表建。 */
   d3d12_format_family(DXGI_FORMAT_R8G8B8A8_TYPELESS, &family);
   params.format = d3d12_format_resource_pipe(DXGI_FORMAT_R8G8B8A8_TYPELESS,
                                              false);
   params.create_flags = D3D12_IMAGE_CREATE_MUTABLE_FORMAT;
   params.castable_formats = family.members;
   params.castable_format_count = family.member_count;
   image = NULL;
   address = 0;
   hr = backend->image_create(&dev, &params, D3D12_PANVK_FROM_VK(tex_mem),
                              64 * 1024, &image,
                              &address);
   CHECK(hr == S_OK && image != NULL && address == tex_mem_address + 64 * 1024,
         "backend creates a mutable-format image from its family table");
   if (hr == S_OK) {
      created++;
      backend->image_destroy(&dev, image);
      destroyed++;
   }

   /* 已定型格式按前端的视图格式换算（R8G8B8A8_UNORM 的转换表一行）建出；可
    * 转换格式超过格式列表上限 10 时不挂列表，图像照样建出（不拒绝）。 */
   {
      static const DXGI_FORMAT many[] = {
         DXGI_FORMAT_R8G8B8A8_UINT,     DXGI_FORMAT_R8G8B8A8_SINT,
         DXGI_FORMAT_R8G8B8A8_SNORM,    DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
         DXGI_FORMAT_B8G8R8A8_UNORM,    DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
         DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R10G10B10A2_UINT,
         DXGI_FORMAT_R16G16_FLOAT,      DXGI_FORMAT_R16G16_UNORM,
         DXGI_FORMAT_R32_UINT,          DXGI_FORMAT_R32_FLOAT,
      };
      D3D12DDIARG_CREATERESOURCE_0109 typed;
      struct d3d12_image_params typed_params;

      memset(&typed, 0, sizeof(typed));
      typed.ResourceType = D3D12DDI_RT_TEXTURE2D;
      typed.Width = 256;
      typed.Height = 256;
      typed.DepthOrArraySize = 1;
      typed.MipLevels = 1;
      typed.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      typed.SampleDesc.Count = 1;
      typed.Flags = D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;
      d3d12_layout_rules_image_params(&typed, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                      &typed_params);
      image = NULL;
      hr = backend->image_create(&dev, &typed_params, D3D12_PANVK_FROM_VK(tex_mem), 0, &image,
                                 &address);
      CHECK(hr == S_OK && image != NULL,
            "backend creates a typed R8G8B8A8_UNORM image with its cast list");
      if (hr == S_OK) {
         created++;
         backend->image_destroy(&dev, image);
         destroyed++;
      }

      typed.pCastableFormats = many;
      typed.NumCastableFormats = ARRAY_SIZE(many);
      d3d12_layout_rules_image_params(&typed, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                      &typed_params);
      CHECK(typed_params.castable_format_count == ARRAY_SIZE(many),
            "the front end passes all 12 castable formats");
      image = NULL;
      hr = backend->image_create(&dev, &typed_params, D3D12_PANVK_FROM_VK(tex_mem), 0, &image,
                                 &address);
      CHECK(hr == S_OK && image != NULL,
            "backend creates an image whose castable formats overflow the "
            "format list");
      if (hr == S_OK) {
         created++;
         backend->image_destroy(&dev, image);
         destroyed++;
      }

      /* R8G8B8A8_UNORM_SRGB 资源带 UAV、可转换格式表给 UNORM：可变格式图像带存储
       * 用途，查询与建立都成功。PanVK 对 SRGB 与 UNORM 两个格式都报存储特性
       * （src/panfrost/lib/pan_format.c 的格式表两项都带 PAN_BIND_STORAGE_IMAGE），
       * 资源格式本身满足用途，前端不加 EXTENDED_USAGE；资源格式缺用途所需特性时才
       * 加（d3d12_panvk_image_fill_ci）。 */
      {
         static const DXGI_FORMAT unorm[] = {DXGI_FORMAT_R8G8B8A8_UNORM};
         struct panvk_d3d12_format_features srgb_features, unorm_features;

         CHECK(panvk_d3d12_internal_format_features(
                  ldev, VK_FORMAT_R8G8B8A8_SRGB, &srgb_features) ==
                     VK_SUCCESS &&
                  panvk_d3d12_internal_format_features(
                     ldev, VK_FORMAT_R8G8B8A8_UNORM, &unorm_features) ==
                     VK_SUCCESS,
               "format features of R8G8B8A8 SRGB and UNORM are answered");
         CHECK((srgb_features.optimal_tiling &
                VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) != 0 &&
                  (unorm_features.optimal_tiling &
                   VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) != 0,
               "SRGB and UNORM both report the storage feature");
         typed.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
         typed.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
         typed.pCastableFormats = unorm;
         typed.NumCastableFormats = ARRAY_SIZE(unorm);
         d3d12_layout_rules_image_params(&typed, D3D12_IMAGE_LAYOUT_MASK_ALL,
                                         &typed_params);
         CHECK((typed_params.create_flags &
                D3D12_IMAGE_CREATE_MUTABLE_FORMAT) != 0 &&
                  (typed_params.usage & D3D12_IMAGE_USAGE_STORAGE) != 0,
               "the SRGB UAV resource is mutable with storage usage");
         hr = backend->image_query(&dev, &typed_params, &info);
         CHECK(hr == S_OK,
               "backend query accepts the SRGB UAV image with a UNORM view "
               "format");
         image = NULL;
         hr = backend->image_create(&dev, &typed_params, D3D12_PANVK_FROM_VK(tex_mem), 0, &image,
                                    &address);
         CHECK(hr == S_OK && image != NULL,
               "backend creates the SRGB UAV image with a UNORM view format");
         if (hr == S_OK) {
            created++;
            backend->image_destroy(&dev, image);
            destroyed++;
         }
      }
   }

   /* 4 采样、8×8、R32_UINT、UAV：带存储用途的查询与建立都成功（PAN_ARCH >= 10
    * 的存储采样数回答），其上建一张二维存储视图。 */
   {
      struct d3d12_image_view_params view_params;
      struct d3d12_image_view_descs descs;
      void *view = NULL;

      memset(&params, 0, sizeof(params));
      params.type = D3D12DDI_RT_TEXTURE2D;
      params.format = PIPE_FORMAT_R32_UINT;
      params.width = 8;
      params.height = 8;
      params.depth_or_layers = 1;
      params.mip_levels = 1;
      params.sample_count = 4;
      params.usage = D3D12_IMAGE_USAGE_TRANSFER_SRC |
                     D3D12_IMAGE_USAGE_TRANSFER_DST |
                     D3D12_IMAGE_USAGE_SAMPLED | D3D12_IMAGE_USAGE_STORAGE;
      params.layout_mask = D3D12_IMAGE_LAYOUT_MASK_ALL;

      hr = backend->image_query(&dev, &params, &info);
      CHECK(hr == S_OK && info.size > 0,
            "backend query accepts a 4-sample R32_UINT storage image");
      image = NULL;
      address = 0;
      hr = backend->image_create(&dev, &params, D3D12_PANVK_FROM_VK(tex_mem), 0,
                                 &image, &address);
      CHECK(hr == S_OK && image != NULL,
            "backend creates a 4-sample R32_UINT storage image");
      if (hr == S_OK) {
         created++;
         memset(&view_params, 0, sizeof(view_params));
         view_params.image = image;
         view_params.format = (uint32_t)PIPE_FORMAT_R32_UINT;
         view_params.type = D3D12_IMAGE_VIEW_TYPE_2D;
         view_params.aspects = D3D12_IMAGE_ASPECT_COLOR;
         view_params.base_mip_level = 0;
         view_params.level_count = 1;
         view_params.base_array_layer = 0;
         view_params.layer_count = 1;
         view_params.usage = D3D12_IMAGE_USAGE_STORAGE;
         hr = backend->image_view_create(&dev, &view_params, &view, &descs);
         CHECK(hr == S_OK && view != NULL,
               "backend creates a storage view on the 4-sample image");
         if (view != NULL)
            backend->image_view_destroy(&dev, view);
         backend->image_destroy(&dev, image);
         destroyed++;
      }
   }

   /* 三维：换算把深度放进 extent.depth、层数写 1。按同一描述直接查询一次，
    * 两次的大小相同（层数写错会大出深度倍）。 */
   {
      VkImageCreateInfo direct = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
         .imageType = VK_IMAGE_TYPE_3D,
         .format = VK_FORMAT_R8_UNORM,
         .extent = {64, 64, 32},
         .mipLevels = 1,
         .arrayLayers = 1,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = TEX_USAGE_SAMPLED,
      };
      struct panvk_d3d12_image_info direct_info;

      memset(&params, 0, sizeof(params));
      params.type = D3D12DDI_RT_TEXTURE3D;
      params.format = PIPE_FORMAT_R8_UNORM;
      params.width = 64;
      params.height = 64;
      params.depth_or_layers = 32;
      params.mip_levels = 1;
      params.sample_count = 1;
      params.usage = TEX_USAGE_SAMPLED;
      params.layout_mask = D3D12_IMAGE_LAYOUT_MASK_ALL;

      CHECK(panvk_d3d12_internal_image_query(
               ldev, &direct, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
               &direct_info) == VK_SUCCESS,
            "the directly built 3D create info is queryable");
      hr = backend->image_query(&dev, &params, &info);
      CHECK(hr == S_OK && info.size == direct_info.size,
            "backend folds the 3D depth into the extent and keeps one layer");
   }

   /* 深度模板：平面数是 2，模板平面的子资源可读。 */
   memset(&params, 0, sizeof(params));
   params.type = D3D12DDI_RT_TEXTURE2D;
   params.format =
      d3d12_format_resource_pipe(DXGI_FORMAT_D24_UNORM_S8_UINT, true);
   params.width = 256;
   params.height = 256;
   params.depth_or_layers = 1;
   params.mip_levels = 1;
   params.sample_count = 1;
   params.usage = D3D12_IMAGE_USAGE_TRANSFER_SRC |
                  D3D12_IMAGE_USAGE_TRANSFER_DST | D3D12_IMAGE_USAGE_SAMPLED |
                  D3D12_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT;
   params.layout_mask = D3D12_IMAGE_LAYOUT_MASK_ALL;

   hr = backend->image_query(&dev, &params, &info);
   CHECK(hr == S_OK && info.plane_count == 2,
         "backend query answers two planes for the depth-stencil image");
   image = NULL;
   address = 0;
   hr = backend->image_create(&dev, &params, D3D12_PANVK_FROM_VK(tex_mem), 0, &image, &address);
   CHECK(hr == S_OK && image != NULL && address == tex_mem_address,
         "backend creates the depth-stencil image from its typed format");
   if (hr == S_OK) {
      created++;
      CHECK(backend->image_subresource(&dev, image, 1, 0, 0, &sub) == S_OK &&
               sub.size > 0,
            "backend reads the stencil-plane subresource");
      backend->image_destroy(&dev, image);
      destroyed++;
   }

   /* 格式能力：三组特性位与二维最优图像的采样数掩码。假 kmod 设备按 v10 回答，
    * 采样档没有 2 采样（PanVK 从 v12 起才有）。 */
   {
      struct d3d12_format_features ff;
      struct panvk_d3d12_format_features panvk_ff;
      const uint64_t sampled =
         VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT |
         VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT |
         VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT;

      hr = backend->format_features(&dev, PIPE_FORMAT_R8G8B8A8_UNORM, &ff);
      CHECK(hr == S_OK && (ff.optimal_tiling & sampled) == sampled &&
               (ff.optimal_tiling & VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT) &&
               (ff.optimal_tiling & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) &&
               ff.linear_tiling == ff.optimal_tiling &&
               (ff.buffer & VK_FORMAT_FEATURE_2_UNIFORM_TEXEL_BUFFER_BIT) &&
               (ff.sample_counts & VK_SAMPLE_COUNT_1_BIT) &&
               (ff.sample_counts & VK_SAMPLE_COUNT_4_BIT) &&
               (ff.sample_counts & VK_SAMPLE_COUNT_2_BIT) == 0,
            "R8G8B8A8_UNORM answers image, buffer and sample-count features");

      hr = backend->format_features(&dev, PIPE_FORMAT_Z24_UNORM_S8_UINT, &ff);
      CHECK(hr == S_OK &&
               (ff.optimal_tiling & VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT) &&
               (ff.optimal_tiling &
                VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT) &&
               (ff.optimal_tiling & VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT) ==
                  0 &&
               (ff.sample_counts & VK_SAMPLE_COUNT_4_BIT) &&
               (ff.sample_counts & VK_SAMPLE_COUNT_2_BIT) == 0,
            "D24_UNORM_S8_UINT answers depth-stencil features and 4 samples");

      hr = backend->format_features(&dev, PIPE_FORMAT_R32_UINT, &ff);
      CHECK(hr == S_OK &&
               (ff.optimal_tiling & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) &&
               (ff.optimal_tiling &
                VK_FORMAT_FEATURE_2_STORAGE_IMAGE_ATOMIC_BIT) &&
               (ff.buffer & VK_FORMAT_FEATURE_2_STORAGE_TEXEL_BUFFER_BIT) &&
               (ff.sample_counts & VK_SAMPLE_COUNT_1_BIT) &&
               (ff.sample_counts & VK_SAMPLE_COUNT_2_BIT) == 0,
            "R32_UINT answers storage and atomic features");

      hr = backend->format_features(&dev, PIPE_FORMAT_R32G32B32A32_FLOAT, &ff);
      CHECK(hr == S_OK &&
               (ff.optimal_tiling & VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT) &&
               (ff.optimal_tiling & VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT) &&
               (ff.sample_counts & VK_SAMPLE_COUNT_4_BIT) &&
               (ff.sample_counts & VK_SAMPLE_COUNT_2_BIT) == 0,
            "R32G32B32A32_FLOAT answers sampled and color features");

      /* 假 kmod 设备的 texture_features 全 0，BC1 在压缩格式名单里：三项为 0，
       * 二维最优图像也建不了，采样数掩码为 0。 */
      hr = backend->format_features(&dev, PIPE_FORMAT_DXT1_RGB, &ff);
      CHECK(hr == S_OK && ff.optimal_tiling == 0 && ff.linear_tiling == 0 &&
               ff.buffer == 0 && ff.sample_counts == 0,
            "BC1_UNORM answers no features on this device");

      /* 没有 Vulkan 对应项不是拒绝：四组量都为 0。 */
      hr = backend->format_features(&dev, PIPE_FORMAT_NONE, &ff);
      CHECK(hr == S_OK && ff.optimal_tiling == 0 && ff.linear_tiling == 0 &&
               ff.buffer == 0 && ff.sample_counts == 0,
            "a pipe format with no Vulkan counterpart answers zeros");

      CHECK(backend->format_features(&dev, PIPE_FORMAT_R8G8B8A8_UNORM, NULL) ==
               E_FAIL,
            "backend format features reject a null output");
      ff.optimal_tiling = 0x5a;
      CHECK(backend->format_features(&dev, PIPE_FORMAT_COUNT, &ff) == E_FAIL &&
               ff.optimal_tiling == 0x5a,
            "backend format features reject a pipe format outside the enum");

      CHECK(panvk_d3d12_internal_format_features(
               NULL, VK_FORMAT_R8G8B8A8_UNORM, &panvk_ff) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "format features reject a null device");
      CHECK(panvk_d3d12_internal_format_features(
               ldev, VK_FORMAT_R8G8B8A8_UNORM, NULL) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "format features reject a null output");
   }

   /* B8G8R8X8 族：DXGI 87（TYPELESS）、88（UNORM）、93（UNORM_SRGB）按资源
    * 格式表换成 PIPE_FORMAT_B8G8R8X8_UNORM 与 _SRGB，mesa 的 pipe 到 Vulkan 表
    * 没有这两项；d3d12_panvk_vk_format 按 vkd3d-proton 换成 B8G8R8A8。三项各
    * 核一次换出的 VkFormat、格式能力与 B8G8R8A8 的相同且非 0，再按渲染目标加
    * 采样的用途建一张 64×64 的图像。 */
   {
      static const struct {
         DXGI_FORMAT dxgi;
         enum pipe_format same_as;
         VkFormat vk;
         const char *what;
      } bgrx[] = {
         {DXGI_FORMAT_B8G8R8X8_TYPELESS, PIPE_FORMAT_B8G8R8A8_UNORM,
          VK_FORMAT_B8G8R8A8_UNORM, "B8G8R8X8_TYPELESS (87)"},
         {DXGI_FORMAT_B8G8R8X8_UNORM, PIPE_FORMAT_B8G8R8A8_UNORM,
          VK_FORMAT_B8G8R8A8_UNORM, "B8G8R8X8_UNORM (88)"},
         {DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, PIPE_FORMAT_B8G8R8A8_SRGB,
          VK_FORMAT_B8G8R8A8_SRGB, "B8G8R8X8_UNORM_SRGB (93)"},
      };
      char what[160];

      for (unsigned i = 0; i < ARRAY_SIZE(bgrx); i++) {
         enum pipe_format pipe = d3d12_format_resource_pipe(bgrx[i].dxgi, false);
         struct d3d12_format_features ff, ref;

         snprintf(what, sizeof(what),
                  "%s takes the B8G8R8A8 Vulkan format", bgrx[i].what);
         CHECK(d3d12_panvk_vk_format(pipe) == bgrx[i].vk, what);

         memset(&ff, 0, sizeof(ff));
         memset(&ref, 0, sizeof(ref));
         hr = backend->format_features(&dev, pipe, &ff);
         CHECK(hr == S_OK &&
                  backend->format_features(&dev, bgrx[i].same_as, &ref) ==
                     S_OK &&
                  ff.optimal_tiling != 0 &&
                  (ff.optimal_tiling &
                   VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT) != 0 &&
                  ff.optimal_tiling == ref.optimal_tiling &&
                  ff.linear_tiling == ref.linear_tiling &&
                  ff.buffer == ref.buffer &&
                  ff.sample_counts == ref.sample_counts,
               bgrx[i].what);

         memset(&params, 0, sizeof(params));
         params.type = D3D12DDI_RT_TEXTURE2D;
         params.format = pipe;
         params.width = 64;
         params.height = 64;
         params.depth_or_layers = 1;
         params.mip_levels = 1;
         params.sample_count = 1;
         params.usage = D3D12_IMAGE_USAGE_TRANSFER_SRC |
                        D3D12_IMAGE_USAGE_TRANSFER_DST |
                        D3D12_IMAGE_USAGE_SAMPLED |
                        D3D12_IMAGE_USAGE_COLOR_ATTACHMENT;
         params.layout_mask = D3D12_IMAGE_LAYOUT_MASK_ALL;
         image = NULL;
         address = 0;
         hr = backend->image_create(&dev, &params, D3D12_PANVK_FROM_VK(tex_mem), 0, &image,
                                    &address);
         snprintf(what, sizeof(what),
                  "backend creates a 64x64 %s render target", bgrx[i].what);
         CHECK(hr == S_OK && image != NULL && address == tex_mem_address,
               what);
         if (hr == S_OK) {
            created++;
            backend->image_destroy(&dev, image);
            destroyed++;
         }
      }
   }
}

/* 假后端的五项：核对前端交下来的参数与交回的取值，并注入一次建立失败。 */
static void
case_fake_backend(void)
{
   const struct d3d12_device_backend *backend = d3d12_fake_backend_table();
   struct d3d12_device dev = {0};
   struct d3d12_image_params params;
   struct d3d12_texture_info info;
   struct d3d12_texture_subresource_info sub;
   const struct d3d12_fake_backend_image_call *rec;
   DXGI_FORMAT castable[2] = {
      DXGI_FORMAT_R8G8B8A8_UNORM,
      DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
   };
   char memory[4];
   void *image;
   void *built;
   uint64_t address;
   HRESULT hr;

   printf("D12-TEX-INTOP: fake backend\n");
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_image_query_result(131072, 65536,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 2);

   memset(&params, 0, sizeof(params));
   params.type = D3D12DDI_RT_TEXTURE2D;
   params.format = PIPE_FORMAT_R8G8B8A8_UNORM;
   params.width = 128;
   params.height = 64;
   params.depth_or_layers = 4;
   params.mip_levels = 3;
   params.sample_count = 4;
   params.usage = D3D12_IMAGE_USAGE_TRANSFER_SRC |
                  D3D12_IMAGE_USAGE_TRANSFER_DST | D3D12_IMAGE_USAGE_SAMPLED;
   params.create_flags = D3D12_IMAGE_CREATE_MUTABLE_FORMAT;
   params.layout_mask = D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER;
   params.modifier = 0x0800000000000051ull;
   params.castable_formats = castable;
   params.castable_format_count = ARRAY_SIZE(castable);

   /* 显式修饰符掩码按调用方给的修饰符建，交回的就是它（与 PanVK 相同）。 */
   hr = backend->image_query(&dev, &params, &info);
   CHECK(hr == S_OK && info.size == 131072 && info.alignment == 65536 &&
            info.layout == D3D12_IMAGE_LAYOUT_LINEAR && info.plane_count == 2 &&
            info.modifier == params.modifier &&
            info.shared_layout_match && info.shared_layout_diff == NULL,
         "fake query answer reaches the front-end info struct");

   rec = d3d12_fake_backend_image_call(0);
   CHECK(rec != NULL && rec->name != NULL &&
            strcmp(rec->name, "image:query") == 0 &&
            rec->type == (uint32_t)params.type &&
            rec->format == (uint32_t)params.format &&
            rec->width == params.width && rec->height == params.height &&
            rec->depth_or_layers == params.depth_or_layers &&
            rec->mip_levels == params.mip_levels &&
            rec->sample_count == params.sample_count &&
            rec->usage == params.usage &&
            rec->create_flags == params.create_flags &&
            rec->layout_mask == params.layout_mask &&
            rec->modifier == params.modifier &&
            rec->castable_formats == params.castable_formats &&
            rec->castable_format_count == params.castable_format_count,
         "fake query records the image params");

   image = NULL;
   address = 0;
   hr = backend->image_create(&dev, &params, memory, 64 * 1024, &image,
                              &address);
   built = image;
   rec = d3d12_fake_backend_image_call(1);
   CHECK(hr == S_OK && image != NULL && address != 0 && rec != NULL &&
            rec->memory == (void *)memory && rec->offset == 64 * 1024 &&
            rec->handle == image && rec->address == address,
         "fake create records the memory and the offset and returns the image");

   d3d12_fake_backend_fail_image_create(E_OUTOFMEMORY);
   image = (void *)(uintptr_t)0x11;
   address = 0x11;
   hr = backend->image_create(&dev, &params, memory, 0, &image, &address);
   CHECK(hr == E_OUTOFMEMORY && image == (void *)(uintptr_t)0x11 &&
            address == 0x11,
         "fake create failure reaches the caller with the outputs untouched");
   d3d12_fake_backend_fail_image_create(S_OK);

   backend->image_destroy(&dev, built);
   rec = d3d12_fake_backend_image_call(3);
   CHECK(rec != NULL && rec->name != NULL &&
            strcmp(rec->name, "image:destroy") == 0 && rec->handle == built,
         "fake destroy records the image it is given");

   hr = backend->image_subresource(&dev, built, 1, 2, 3, &sub);
   CHECK(hr == S_OK && sub.offset == D3D12_FAKE_BACKEND_IMAGE_SUB_OFFSET &&
            sub.size == D3D12_FAKE_BACKEND_IMAGE_SUB_SIZE &&
            sub.row_pitch == D3D12_FAKE_BACKEND_IMAGE_SUB_ROW_PITCH &&
            sub.depth_pitch == D3D12_FAKE_BACKEND_IMAGE_SUB_DEPTH_PITCH &&
            sub.array_pitch == D3D12_FAKE_BACKEND_IMAGE_SUB_ARRAY_PITCH &&
            sub.afbc_header_offset == 0 && sub.afbc_header_size == 0,
         "fake subresource answer reaches the front-end info struct");

   rec = d3d12_fake_backend_image_call(4);
   CHECK(rec != NULL && rec->name != NULL &&
            strcmp(rec->name, "image:subresource") == 0 &&
            rec->handle == built && rec->plane == 1 && rec->mip_level == 2 &&
            rec->array_layer == 3,
         "fake subresource records the image and the three indices");

   /* 格式能力一项：被问的 pipe 格式与交回的四组量。 */
   {
      struct d3d12_format_features ff;
      const struct d3d12_fake_backend_format_call *frec;

      d3d12_fake_backend_set_format_features(0x11, 0x22, 0x40, 0x5);
      hr = backend->format_features(&dev, PIPE_FORMAT_R32G32B32A32_FLOAT, &ff);
      frec = d3d12_fake_backend_format_call(0);
      CHECK(hr == S_OK && ff.optimal_tiling == 0x11 &&
               ff.linear_tiling == 0x22 && ff.buffer == 0x40 &&
               ff.sample_counts == 0x5 && frec != NULL &&
               frec->name != NULL &&
               strcmp(frec->name, "format:features") == 0 &&
               frec->pipe_format == (uint32_t)PIPE_FORMAT_R32G32B32A32_FLOAT,
            "fake format features answer reaches the front-end struct");

      CHECK(backend->format_features(&dev, PIPE_FORMAT_R8G8B8A8_UNORM, NULL) ==
               E_FAIL,
            "fake format features reject a null output");
      CHECK(d3d12_fake_backend_format_call_count() == 2,
            "fake format features record each call");
   }

   /* 查询交回的两个新字段（修饰符、布局与共用布局函数相同）：预设值进前端的结构，
    * 换成"不同"时交回第一处不同的字段名。 */
   {
      struct d3d12_texture_info other;

      d3d12_fake_backend_set_image_query_layout(0x11ull, false);
      hr = backend->image_query(&dev, &params, &other);
      CHECK(hr == S_OK && other.modifier == 0x11ull &&
               !other.shared_layout_match && other.shared_layout_diff != NULL,
            "the fake query answers the modifier and the layout difference");
      d3d12_fake_backend_set_image_query_layout(
         D3D12_FAKE_BACKEND_IMAGE_MODIFIER, D3D12_FAKE_BACKEND_IMAGE_LAYOUT_MATCH);
   }

   /* 内存一节的打开一项：参数原样交到后端，交回的内存对象与地址进调用方；注入
    * 失败时回 E_OUTOFMEMORY 且不动输出。 */
   {
      const struct d3d12_fake_backend_memory_call *mrec;
      void *open_memory = NULL;
      uint64_t open_address = 0;
      int before = d3d12_fake_backend_memory_call_count();

      hr = backend->memory_open(&dev, 0x66, 8192, 65536, 1u, true, &open_memory,
                                &open_address);
      mrec = d3d12_fake_backend_memory_call(before);
      CHECK(hr == S_OK && open_memory != NULL && open_address != 0 &&
               mrec != NULL && mrec->name != NULL &&
               strcmp(mrec->name, "memory:open") == 0 &&
               mrec->h_allocation == 0x66 && mrec->size == 8192 &&
               mrec->alignment == 65536 && mrec->vk_memory_properties == 1u &&
               mrec->no_mmap && mrec->handle == open_memory &&
               mrec->address == open_address,
            "fake open records the allocation parameters and returns the "
            "memory object and the address");

      d3d12_fake_backend_fail_memory_open(E_OUTOFMEMORY);
      open_memory = (void *)(uintptr_t)0x11;
      open_address = 0x11;
      hr = backend->memory_open(&dev, 0x66, 8192, 65536, 1u, true, &open_memory,
                                &open_address);
      CHECK(hr == E_OUTOFMEMORY && open_memory == NULL && open_address == 0,
            "a failed open returns E_OUTOFMEMORY with no outputs");
      d3d12_fake_backend_fail_memory_open(S_OK);
   }
}

/* 分配信息与建立结果的对照：对一条描述先按 layout_mask 查询后端并在偏移 0
 * 建出图像，再按同一描述取 pfnCheckResourceAllocationInfo。分配信息的大小
 * 不小于建立时后端交回的大小按放置对齐取整后的值，对齐与放置规则算出的
 * 相同且不小于后端交回的对齐。每种维度与布局类别各调用一次（一维、三维、
 * 立方与 u-interleaved 由调用方分别给出）。 */
static void
check_allocation_against_create(const struct d3d12_device_backend *backend,
                                struct d3d12_device *dev,
                                const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                                unsigned layout_mask,
                                unsigned alignment_restriction,
                                const char *what)
{
   struct d3d12_image_params params;
   struct d3d12_texture_info info;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 alloc;
   D3D12DDI_HDEVICE hDevice;
   bool depth_stencil =
      ((unsigned)desc->Flags &
       (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0;
   void *image = NULL;
   uint64_t address = 0;
   uint64_t mip0_bytes;
   uint64_t rounded;
   unsigned alignment;
   HRESULT hr;

   d3d12_layout_rules_image_params(desc, layout_mask, &params);
   hr = backend->image_query(dev, &params, &info);
   CHECK(hr == S_OK && info.size > 0, what);
   if (hr != S_OK)
      return;

   hr = backend->image_create(dev, &params, D3D12_PANVK_FROM_VK(tex_mem), 0, &image, &address);
   CHECK(hr == S_OK && image != NULL, what);
   if (hr != S_OK)
      return;
   created++;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   memset(&alloc, 0xa5, sizeof(alloc));
   d3d12_resource_check_allocation_info(
      hDevice, desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE,
      alignment_restriction, 1, &alloc);

   mip0_bytes = d3d12_texture_rules_mip0_bytes(desc->Format, depth_stencil,
                                               desc->Width, desc->Height);
   alignment =
      d3d12_layout_rules_alignment(desc, mip0_bytes, alignment_restriction);
   rounded = (info.size + alignment - 1) / alignment * alignment;
   CHECK(alloc.ResourceDataSize >= rounded,
         "allocation info covers the created image for each dimension and "
         "layout category");
   CHECK(alloc.ResourceDataAlignment == alignment &&
            alloc.ResourceDataAlignment >= info.alignment,
         "allocation info keeps the placement alignment and covers the "
         "backend alignment");

   backend->image_destroy(dev, image);
   destroyed++;
}

/* 分配信息与建立时后端交回的大小对照：经真的后端表查询并建
 * 一张二维图像，再按同一描述取 pfnCheckResourceAllocationInfo 的纹理分支。分配
 * 信息的大小不小于查询与建立时后端交回的大小，对齐与建立时用的一致。 */
static void
case_allocation_info(struct panvk_device *ldev)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   struct d3d12_device dev = {0};
   struct d3d12_image_params params;
   struct d3d12_texture_info info;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 alloc;
   D3D12DDI_HDEVICE hDevice;
   void *image = NULL;
   uint64_t address = 0;
   uint64_t mip0_bytes;
   unsigned alignment;
   HRESULT hr;

   printf("D12-TEX-LAYT: allocation info against the real backend\n");
   dev.logical_device = ldev;
   dev.backend = backend;

   memset(&params, 0, sizeof(params));
   params.type = D3D12DDI_RT_TEXTURE2D;
   params.format = PIPE_FORMAT_R8G8B8A8_UNORM;
   params.width = 256;
   params.height = 256;
   params.depth_or_layers = 1;
   params.mip_levels = 1;
   params.sample_count = 1;
   params.usage = D3D12_IMAGE_USAGE_TRANSFER_SRC |
                  D3D12_IMAGE_USAGE_TRANSFER_DST | D3D12_IMAGE_USAGE_SAMPLED;
   params.layout_mask = D3D12_IMAGE_LAYOUT_MASK_ALL;

   hr = backend->image_query(&dev, &params, &info);
   CHECK(hr == S_OK && info.size > 0,
         "query answers the image size for the allocation check");
   if (hr != S_OK)
      return;

   hr = backend->image_create(&dev, &params, D3D12_PANVK_FROM_VK(tex_mem),
                              131072, &image, &address);
   CHECK(hr == S_OK && image != NULL,
         "image created for the allocation check");
   if (hr == S_OK)
      created++;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = 256;
   desc.Height = 256;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev;
   memset(&alloc, 0xa5, sizeof(alloc));
   d3d12_resource_check_allocation_info(
      hDevice, &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 4096, 1,
      &alloc);
   mip0_bytes = d3d12_texture_rules_mip0_bytes(desc.Format, false, 256, 256);
   alignment = d3d12_layout_rules_alignment(&desc, mip0_bytes, 4096);
   CHECK(alloc.ResourceDataSize >= info.size,
         "allocation info is not smaller than the image the backend returned");
   CHECK(alloc.ResourceDataAlignment == alignment,
         "allocation info keeps the alignment used when the image is created");
   CHECK(alloc.Layout == D3D12DDI_TL_ROW_MAJOR,
         "allocation info answers ROW_MAJOR for a texture that a CPU-mappable heap holds as linear");

   if (image != NULL) {
      backend->image_destroy(&dev, image);
      destroyed++;
   }

   /* 每种维度与布局类别各对照一次：一维、三维、立方按提交纹理的掩码建，
    * u-interleaved 按放置纹理的掩码建（不带 RT、DS，去 AFBC）。 */
   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE1D;
   desc.Width = 256;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   check_allocation_against_create(
      backend, &dev, &desc, D3D12_IMAGE_LAYOUT_MASK_ALL, 4096,
      "1D allocation info against the created image");

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE3D;
   desc.Width = 64;
   desc.Height = 64;
   desc.DepthOrArraySize = 32;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_R8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   check_allocation_against_create(
      backend, &dev, &desc, D3D12_IMAGE_LAYOUT_MASK_ALL, 4096,
      "3D allocation info against the created image");

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = 64;
   desc.Height = 64;
   desc.DepthOrArraySize = 6;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   check_allocation_against_create(
      backend, &dev, &desc, D3D12_IMAGE_LAYOUT_MASK_ALL, 4096,
      "cube-compatible allocation info against the created image");

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = 256;
   desc.Height = 256;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   {
      struct d3d12_image_params params;
      struct d3d12_texture_info info;

      d3d12_layout_rules_image_params(&desc,
                                      D3D12_IMAGE_LAYOUT_MASK_NO_AFBC,
                                      &params);
      hr = backend->image_query(&dev, &params, &info);
      CHECK(hr == S_OK && info.layout == D3D12_IMAGE_LAYOUT_U_INTERLEAVED,
            "the placement mask selects u-interleaved for the 2D image");
   }
   check_allocation_against_create(
      backend, &dev, &desc, D3D12_IMAGE_LAYOUT_MASK_NO_AFBC, 65536,
      "u-interleaved allocation info against the created image");
}

/* PanVK 导出的专用分配被 D3D12 按资源打开时，运行时以运行时私有数据资源块里的
 * 描述调 pfnCheckResourceAllocationInfo，再把资源放进按堆块建的堆（堆大小是分配
 * 的字节数）。开发板实测 vk_export_image_to_d3d12 的两项：bc1_unorm 64x64、单级、
 * 分配 4096 字节；r8g8b8a8_srgb 64x64、单级、分配 20480 字节。资源块的布局是
 * UNKNOWN（DDI 的 UNDEFINED），资源标志只有 SHADER_RESOURCE，Alignment 是 4096
 * （小资源对齐），运行时以它作 AlignmentRestriction。查到的大小放不进分配时，打开
 * 后建出的纹理会越出分配。对齐限制 0（缺省 64 KiB）的大小只记录：按 64 KiB 取整，
 * 大于 PanVK 的分配，资源块因此写 4096。
 * 本机的 PanVK 设备不支持块压缩格式时（后端查询回失败）BC1 一项写 INFO 跳过，
 * 开发板上 BC1 的采样与导出都支持 */
static void
shared_export_alloc_case(struct d3d12_device *dev, DXGI_FORMAT format,
                         uint64_t alloc_bytes, const char *what)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 alloc;
   D3D12DDI_HDEVICE hDevice;
   struct d3d12_image_params params;
   struct d3d12_texture_info info;
   static const unsigned restrictions[] = {4096, 0};

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = 64;
   desc.Height = 64;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = format;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&info, 0, sizeof(info));
   d3d12_layout_rules_image_params(&desc, D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY,
                                   &params);
   if (dev->backend->image_query(dev, &params, &info) != S_OK) {
      printf("  INFO %s: the host PanVK device does not query this format, "
             "skipped\n", what);
      return;
   }

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   for (unsigned i = 0; i < sizeof(restrictions) / sizeof(restrictions[0]); i++) {
      memset(&alloc, 0xa5, sizeof(alloc));
      d3d12_resource_check_allocation_info(
         hDevice, &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE,
         restrictions[i], 1, &alloc);
      printf("    %s restriction=%u ResourceDataSize=%llu alignment=%llu\n",
             what, restrictions[i], (unsigned long long)alloc.ResourceDataSize,
             (unsigned long long)alloc.ResourceDataAlignment);
      if (restrictions[i] == 0)
         continue;
      CHECK(alloc.ResourceDataSize != UINT64_MAX &&
               alloc.ResourceDataSize <= alloc_bytes,
            "the exported 64x64 texture fits in the allocation PanVK made for it");
   }
}

static void
case_shared_export_allocation_info(struct panvk_device *ldev)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   struct d3d12_device dev = {0};

   printf("VK-DEV-W32X: allocation info of exported 64x64 textures\n");
   dev.logical_device = ldev;
   dev.backend = &d3d12_device_backend_panvk;
   shared_export_alloc_case(&dev, DXGI_FORMAT_BC1_UNORM, 4096, "bc1_unorm");
   shared_export_alloc_case(&dev, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 20480,
                            "r8g8b8a8_srgb");
}

/* 存储描述的第一个面（genxml 的 Generic Plane）的 Pointer：描述的 Surfaces 字段
 * 是视图载荷的 GPU 地址，载荷在视图自己的私有内存（iview->mem）里，按这块内存的
 * GPU 地址与 CPU 映射换算出 CPU 指针再解包。必须在建视图之后、建下一个对象之前
 * 读：假 kmod 把每个 BO 都映射到同一块内存，之后的写会盖掉这里。Surfaces 不落在
 * 视图内存里、或内存没有 CPU 映射时回 0。 */
static uint64_t
storage_first_plane_pointer(VkImageView view,
                            const struct panvk_d3d12_image_view_descs *descs)
{
   struct panvk_image_view *iview = panvk_image_view_from_handle(view);
   const uint64_t mem_dev = panvk_priv_mem_dev_addr(iview->mem);
   const uint8_t *mem_host = panvk_priv_mem_host_addr(iview->mem);

   pan_unpack((const struct mali_texture_packed *)descs->storage, TEXTURE,
              tex);
   if (mem_host == NULL || mem_dev == 0 || tex.surfaces < mem_dev)
      return 0;
   pan_unpack((const struct mali_generic_plane_packed *)(mem_host +
                                                         (tex.surfaces -
                                                          mem_dev)),
              GENERIC_PLANE, plane);
   return plane.pointer;
}

/* 对照视图的扩展结构：视图用途、z 片范围与最小 LOD，与内部入口挂的同构。 */
struct view_ci_chain {
   VkImageViewUsageCreateInfo usage;
   VkImageViewSlicedCreateInfoEXT sliced;
   VkImageViewMinLodCreateInfoEXT min_lod;
};

/* 按视图参数拼出对照视图的建立信息：与内部入口内部拼的同构（usage 非 0 时挂
 * 用途结构，z 片个数非 0 时挂 z 片结构）。对照的判据是两个视图由 PanVK 的同一
 * 条建视图路径（vk_image_view_init 加 prepare_tex_descs）写出的 descs 逐字节
 * 相同。 */
static void
fill_view_ci(const struct panvk_d3d12_image_view_params *params,
             struct view_ci_chain *chain, VkImageViewCreateInfo *ci)
{
   const void *next = NULL;

   chain->min_lod = (VkImageViewMinLodCreateInfoEXT){
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_MIN_LOD_CREATE_INFO_EXT,
      .minLod = params->min_lod,
   };
   if (params->min_lod > 0.0f)
      next = &chain->min_lod;
   chain->sliced = (VkImageViewSlicedCreateInfoEXT){
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_SLICED_CREATE_INFO_EXT,
      .pNext = next,
      .sliceOffset = params->z_slice_offset,
      .sliceCount = params->z_slice_count,
   };
   if (params->z_slice_count != 0)
      next = &chain->sliced;
   chain->usage = (VkImageViewUsageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
      .pNext = next,
      .usage = params->usage,
   };
   if (params->usage != 0)
      next = &chain->usage;

   *ci = (VkImageViewCreateInfo){
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .pNext = next,
      .image = params->image,
      .viewType = params->type,
      .format = params->format,
      .components = params->components,
      .subresourceRange = {
         .aspectMask = params->aspects,
         .baseMipLevel = params->base_mip_level,
         .levelCount = params->level_count,
         .baseArrayLayer = params->base_array_layer,
         .layerCount = params->layer_count,
      },
   };
}

/* 描述里的 Surfaces 字段（genxml 的 Texture 结构，从第 4 个字起，64 位地址）
 * 指向视图自己描述表的 GPU 地址（pan_sampled_texture_emit 写 payload->gpu）。
 * 两个视图各有各的描述表，这个字段必然不同；其余 24 字节应逐字节相同。 */
#define VIEW_DESC_SURFACES_OFFSET 16
#define VIEW_DESC_SURFACES_BYTES 8

static bool
view_desc_matches(const uint8_t *ours, const uint8_t *theirs)
{
   for (unsigned i = 0; i < PANVK_D3D12_IMAGE_VIEW_DESC_BYTES; i++) {
      if (i >= VIEW_DESC_SURFACES_OFFSET &&
          i < VIEW_DESC_SURFACES_OFFSET + VIEW_DESC_SURFACES_BYTES)
         continue;
      if (ours[i] != theirs[i])
         return false;
   }
   return true;
}

static uint64_t
view_desc_surfaces(const uint8_t *desc)
{
   uint64_t address;

   memcpy(&address, desc + VIEW_DESC_SURFACES_OFFSET, sizeof(address));
   return address;
}

/* 经内部入口建一个视图，经分发表建同参数的对照视图，两份 32 字节描述对照
 *（指向各自视图描述表的数据地址除外）；两份都拆掉。expect_storage 为假时
 * 图像没有存储用途，存储描述应为全 0。 */
static void
check_view(struct panvk_device *ldev,
           const struct panvk_d3d12_image_view_params *params,
           bool expect_storage, const char *what)
{
   struct view_ci_chain chain;
   VkImageViewCreateInfo ci;
   fill_view_ci(params, &chain, &ci);

   VkImageView view = VK_NULL_HANDLE;
   struct panvk_d3d12_image_view_descs descs;
   memset(&descs, 0xa5, sizeof(descs));

   VkResult result = panvk_d3d12_internal_image_view_create(ldev, params,
                                                            &view, &descs);
   CHECK(result == VK_SUCCESS && view != VK_NULL_HANDLE, what);
   if (result != VK_SUCCESS)
      return;
   created++;

   struct panvk_image_view *iours = panvk_image_view_from_handle(view);

   VkImageView ref = VK_NULL_HANDLE;
   result = ldev->vk.dispatch_table.CreateImageView(
      panvk_device_to_handle(ldev), &ci, NULL, &ref);
   CHECK(result == VK_SUCCESS && ref != VK_NULL_HANDLE,
         "the reference view is built through the dispatch table");
   if (result == VK_SUCCESS) {
      created++;

      struct panvk_image_view *iref = panvk_image_view_from_handle(ref);

      CHECK(view_desc_matches(descs.texture,
                             (const uint8_t *)&iref->descs.tex[0]),
            "the texture descriptor matches PanVK's own view apart from the "
            "payload address");
      CHECK(view_desc_surfaces(descs.texture) ==
               panvk_priv_mem_dev_addr(iours->mem),
            "the texture descriptor points at the view's own payload");
      if (expect_storage) {
         CHECK(view_desc_matches(descs.storage,
                                 (const uint8_t *)&iref->descs.storage_tex[0]),
               "the storage descriptor matches PanVK's own view apart from the "
               "payload address");
      } else {
         bool zeroed = true;
         for (unsigned i = 0; i < PANVK_D3D12_IMAGE_VIEW_DESC_BYTES; i++)
            zeroed = zeroed && descs.storage[i] == 0;
         CHECK(zeroed,
               "the storage descriptor is all zero without the storage usage");
      }

      ldev->vk.dispatch_table.DestroyImageView(
         panvk_device_to_handle(ldev), ref, NULL);
      destroyed++;
   }

   panvk_d3d12_internal_image_view_destroy(ldev, view);
   destroyed++;
}

static void
case_image_views(struct panvk_device *ldev)
{
   printf("D12-TEX-TVIEW: image views and their descriptors\n");

   /* 视图用例的图像。带存储用途的二维图像核两份描述；AFBC 图像不带存储用途
    *（有存储用途的图像 PanVK 不选 AFBC），存储描述核全 0。 */
   struct tex_image_case vcases[] = {
      {
         .name = "2D image for views queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {256, 256, 1},
               .mipLevels = 1,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED | VK_IMAGE_USAGE_STORAGE_BIT,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 0,
         .expect_planes = 1,
         .expect_layout = 0,
      },
      {
         .name = "2D array image for the subrange view queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {128, 128, 1},
               .mipLevels = 4,
               .arrayLayers = 4,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 64 * 1024,
         .expect_planes = 1,
         .expect_layout = 0,
      },
      {
         .name = "cube image for the cube view queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {256, 256, 1},
               .mipLevels = 1,
               .arrayLayers = 6,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED,
               .flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 0,
         .expect_planes = 1,
         .expect_layout = 0,
      },
      {
         .name = "3D image for the 3D view queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_3D,
               .format = VK_FORMAT_R8_UNORM,
               .extent = {64, 64, 8},
               .mipLevels = 1,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 64 * 1024,
         .expect_planes = 1,
         .expect_layout = 0,
      },
      {
         .name = "D24S8 image for the plane views queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_D24_UNORM_S8_UINT,
               .extent = {256, 256, 1},
               .mipLevels = 1,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED |
                        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 0,
         .expect_planes = 2,
         .expect_layout = 0,
      },
      {
         .name = "AFBC image for its view queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {256, 256, 1},
               .mipLevels = 1,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 64 * 1024,
         .expect_planes = 1,
         /* 有存储用途的图像 PanVK 不选 AFBC；这一张没有存储用途，按缺省
          * 修饰符路线选中 AFBC。 */
         .expect_layout = PANVK_D3D12_IMAGE_LAYOUT_AFBC,
      },
      {
         .name = "1D array image for the 1D views queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_1D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {256, 1, 1},
               .mipLevels = 1,
               .arrayLayers = 2,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 0,
         .expect_planes = 1,
         /* 一维图像 PanVK 一律按线性建。 */
         .expect_layout = PANVK_D3D12_IMAGE_LAYOUT_LINEAR,
      },
   };

   struct tex_image images[ARRAY_SIZE(vcases)];
   memset(images, 0, sizeof(images));
   for (size_t i = 0; i < ARRAY_SIZE(vcases); i++) {
      images[i].name = vcases[i].name;
      images[i].image = make_image(ldev, &vcases[i], &images[i].info);
   }

   /* 二维：整幅的采样视图与存储描述、分量映射视图各一个。 */
   if (images[0].image != VK_NULL_HANDLE) {
      check_view(ldev,
                 &(struct panvk_d3d12_image_view_params){
                    .image = images[0].image,
                    .format = VK_FORMAT_R8G8B8A8_UNORM,
                    .type = VK_IMAGE_VIEW_TYPE_2D,
                    .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
                    .level_count = 1,
                    .layer_count = 1,
                    .components =
                       {
                          .r = VK_COMPONENT_SWIZZLE_IDENTITY,
                          .g = VK_COMPONENT_SWIZZLE_IDENTITY,
                          .b = VK_COMPONENT_SWIZZLE_IDENTITY,
                          .a = VK_COMPONENT_SWIZZLE_IDENTITY,
                       },
                 },
                 true, "2D view with both descriptors built");
      check_view(ldev,
                 &(struct panvk_d3d12_image_view_params){
                    .image = images[0].image,
                    .format = VK_FORMAT_R8G8B8A8_UNORM,
                    .type = VK_IMAGE_VIEW_TYPE_2D,
                    .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
                    .level_count = 1,
                    .layer_count = 1,
                    .components =
                       {
                          .r = VK_COMPONENT_SWIZZLE_B,
                          .g = VK_COMPONENT_SWIZZLE_G,
                          .b = VK_COMPONENT_SWIZZLE_R,
                          .a = VK_COMPONENT_SWIZZLE_A,
                       },
                 },
                 true, "2D view with a component mapping built");
   }

   /* 二维数组子范围：mip 1 起 2 级、层 1 起 2 层。 */
   if (images[1].image != VK_NULL_HANDLE) {
      check_view(ldev,
                 &(struct panvk_d3d12_image_view_params){
                    .image = images[1].image,
                    .format = VK_FORMAT_R8G8B8A8_UNORM,
                    .type = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                    .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
                    .base_mip_level = 1,
                    .level_count = 2,
                    .base_array_layer = 1,
                    .layer_count = 2,
                 },
                 false, "2D array subrange view built");

      /* 最小 LOD（ResourceMinLODClamp 1.5，按图像的 mip 号计）：整链视图的
       * 纹理描述 Minimum LOD 是 1.5；从第 1 级起的视图换成视图空间 0.5；高过
       * 视图最后一级时拒绝。 */
      struct panvk_d3d12_image_view_params lod = {
         .image = images[1].image,
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .type = VK_IMAGE_VIEW_TYPE_2D,
         .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
         .base_mip_level = 0,
         .level_count = 4,
         .layer_count = 1,
         .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
         .min_lod = 1.5f,
      };
      check_view(ldev, &lod, false, "SRV view with a min LOD of 1.5 built");
      {
         struct panvk_d3d12_image_view_descs descs;
         VkImageView view = VK_NULL_HANDLE;

         CHECK(panvk_d3d12_internal_image_view_create(ldev, &lod, &view,
                                                      &descs) == VK_SUCCESS,
               "SRV view with a min LOD created");
         if (view != VK_NULL_HANDLE) {
            created++;
            pan_unpack((const struct mali_texture_packed *)descs.texture,
                       TEXTURE, tex);
            CHECK(tex.minimum_lod == 1.5f,
                  "the texture descriptor's Minimum LOD is 1.5 (384 in 8 "
                  "fractional bits)");
            panvk_d3d12_internal_image_view_destroy(ldev, view);
            destroyed++;
         }

         lod.base_mip_level = 1;
         lod.level_count = 3;
         view = VK_NULL_HANDLE;
         CHECK(panvk_d3d12_internal_image_view_create(ldev, &lod, &view,
                                                      &descs) == VK_SUCCESS,
               "SRV view from mip 1 with a min LOD created");
         if (view != VK_NULL_HANDLE) {
            created++;
            pan_unpack((const struct mali_texture_packed *)descs.texture,
                       TEXTURE, tex1);
            CHECK(tex1.minimum_lod == 0.5f,
                  "min LOD 1.5 on a view from mip 1 is 0.5 in view space");
            panvk_d3d12_internal_image_view_destroy(ldev, view);
            destroyed++;
         }

         lod.base_mip_level = 0;
         lod.level_count = 2;
         CHECK(panvk_d3d12_internal_image_view_create(ldev, &lod, &view,
                                                      &descs) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "view create rejects a min LOD above the view's last mip");
      }
   }

   /* 立方：六个面；立方数组同样六个层。 */
   if (images[2].image != VK_NULL_HANDLE) {
      check_view(ldev,
                 &(struct panvk_d3d12_image_view_params){
                    .image = images[2].image,
                    .format = VK_FORMAT_R8G8B8A8_UNORM,
                    .type = VK_IMAGE_VIEW_TYPE_CUBE,
                    .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
                    .level_count = 1,
                    .layer_count = 6,
                 },
                 false, "cube view built");
      check_view(ldev,
                 &(struct panvk_d3d12_image_view_params){
                    .image = images[2].image,
                    .format = VK_FORMAT_R8G8B8A8_UNORM,
                    .type = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY,
                    .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
                    .level_count = 1,
                    .layer_count = 6,
                 },
                 false, "cube array view built");
   }

   /* 三维：第一个 z 片。三维图像用不了 AFBC，PanVK 给可传输的彩色图像补
    * 存储用途（vk_meta 的拷贝路径），因此两份描述都写。 */
   if (images[3].image != VK_NULL_HANDLE) {
      check_view(ldev,
                 &(struct panvk_d3d12_image_view_params){
                    .image = images[3].image,
                    .format = VK_FORMAT_R8_UNORM,
                    .type = VK_IMAGE_VIEW_TYPE_3D,
                    .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
                    .level_count = 1,
                    .layer_count = 1,
                 },
                 true, "3D view built");

      /* 三维 UAV 的 z 片（FirstWSlice=2、WSize=3）：存储描述的深度是 3，整级
       * 视图的深度是 8；z 片越过这一级的深度、二维视图带 z 片时拒绝。 */
      const struct panvk_d3d12_image_view_params sliced = {
         .image = images[3].image,
         .format = VK_FORMAT_R8_UNORM,
         .type = VK_IMAGE_VIEW_TYPE_3D,
         .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
         .level_count = 1,
         .layer_count = 1,
         .usage = VK_IMAGE_USAGE_STORAGE_BIT,
         .z_slice_offset = 2,
         .z_slice_count = 3,
      };
      check_view(ldev, &sliced, true, "3D UAV view with a z slice range built");
      {
         struct panvk_d3d12_image_view_descs descs;
         VkImageView view = VK_NULL_HANDLE;
         /* 面地址：z 片视图的第一个面从第 FirstWSlice 片起，与整级视图的面地址
          * 差 2 个片距（mip 0 的 surface_stride_B，pan_texture.c 的
          * get_linear_or_u_tiled_plane_props 按 z 片号乘片距）。 */
         const struct panvk_image *pimage =
            panvk_image_from_handle(images[3].image);
         const uint64_t slice_stride =
            pimage->planes[0].plane.layout.slices[0]
               .tiled_or_linear.surface_stride_B;
         uint64_t sliced_pointer = 0, full_pointer = 0;

         CHECK(panvk_d3d12_internal_image_view_create(ldev, &sliced, &view,
                                                      &descs) == VK_SUCCESS,
               "3D UAV view with a z slice range created");
         if (view != VK_NULL_HANDLE) {
            created++;
            pan_unpack((const struct mali_texture_packed *)descs.storage,
                       TEXTURE, storage);
            CHECK(storage.dimension == MALI_TEXTURE_DIMENSION_3D &&
                     storage.depth == 3,
                  "the storage descriptor of FirstWSlice=2, WSize=3 is 3 "
                  "slices deep");
            sliced_pointer = storage_first_plane_pointer(view, &descs);
            panvk_d3d12_internal_image_view_destroy(ldev, view);
            destroyed++;
         }

         struct panvk_d3d12_image_view_params full = sliced;
         full.z_slice_offset = 0;
         full.z_slice_count = 0;
         view = VK_NULL_HANDLE;
         CHECK(panvk_d3d12_internal_image_view_create(ldev, &full, &view,
                                                      &descs) == VK_SUCCESS,
               "3D UAV view without a z slice range created");
         if (view != VK_NULL_HANDLE) {
            created++;
            pan_unpack((const struct mali_texture_packed *)descs.storage,
                       TEXTURE, storage_full);
            CHECK(storage_full.depth == 8,
                  "the storage descriptor without a z slice range covers the "
                  "8 slices of mip 0");
            full_pointer = storage_first_plane_pointer(view, &descs);
            panvk_d3d12_internal_image_view_destroy(ldev, view);
            destroyed++;
         }
         CHECK(slice_stride != 0 && full_pointer != 0 &&
                  sliced_pointer == full_pointer + 2 * slice_stride,
               "z = 0 of the FirstWSlice=2 storage view is slice 2 of the "
               "image: its first plane starts two slice strides after the "
               "full view's");
         if (slice_stride == 0 || full_pointer == 0 ||
             sliced_pointer != full_pointer + 2 * slice_stride)
            printf("    sliced plane 0x%llx, full plane 0x%llx, slice "
                   "stride %llu\n",
                   (unsigned long long)sliced_pointer,
                   (unsigned long long)full_pointer,
                   (unsigned long long)slice_stride);

         struct panvk_d3d12_image_view_params bad = sliced;
         bad.z_slice_offset = 6;
         CHECK(panvk_d3d12_internal_image_view_create(ldev, &bad, &view,
                                                      &descs) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "view create rejects z slices 6+3 on an 8-slice mip");
         bad = sliced;
         bad.type = VK_IMAGE_VIEW_TYPE_2D;
         CHECK(panvk_d3d12_internal_image_view_create(ldev, &bad, &view,
                                                      &descs) ==
                  VK_ERROR_INITIALIZATION_FAILED,
               "view create rejects a z slice range on a 2D view");
      }
   }

   /* 视图用途：带存储用途的二维图像上的 SRV（采样用途）不写存储描述；深度模板
    * 附件用途不在彩色图像的用途里，拒绝。 */
   if (images[0].image != VK_NULL_HANDLE) {
      struct panvk_d3d12_image_view_params srv = {
         .image = images[0].image,
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .type = VK_IMAGE_VIEW_TYPE_2D,
         .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
         .level_count = 1,
         .layer_count = 1,
         .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
      };
      struct panvk_d3d12_image_view_descs descs;
      VkImageView view = VK_NULL_HANDLE;

      check_view(ldev, &srv, false,
                 "SRV view on a storage image built without the storage "
                 "descriptor");
      srv.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
      CHECK(panvk_d3d12_internal_image_view_create(ldev, &srv, &view,
                                                   &descs) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects a usage outside the image's usage");
   }

   /* 深度平面与模板平面：格式交图像自己的深度模板格式，单平面格式由
    * PanVK 的建视图路径改写（深度模板图像建时不挂格式列表）。 */
   if (images[4].image != VK_NULL_HANDLE) {
      check_view(ldev,
                 &(struct panvk_d3d12_image_view_params){
                    .image = images[4].image,
                    .format = VK_FORMAT_D24_UNORM_S8_UINT,
                    .type = VK_IMAGE_VIEW_TYPE_2D,
                    .aspects = VK_IMAGE_ASPECT_DEPTH_BIT,
                    .level_count = 1,
                    .layer_count = 1,
                 },
                 false, "depth plane view built");
      check_view(ldev,
                 &(struct panvk_d3d12_image_view_params){
                    .image = images[4].image,
                    .format = VK_FORMAT_D24_UNORM_S8_UINT,
                    .type = VK_IMAGE_VIEW_TYPE_2D,
                    .aspects = VK_IMAGE_ASPECT_STENCIL_BIT,
                    .level_count = 1,
                    .layer_count = 1,
                 },
                 false, "stencil plane view built");
   }

   /* AFBC 图像：视图建在压缩的存储上，描述与 PanVK 自己的视图相同。 */
   if (images[5].image != VK_NULL_HANDLE) {
      check_view(ldev,
                 &(struct panvk_d3d12_image_view_params){
                    .image = images[5].image,
                    .format = VK_FORMAT_R8G8B8A8_UNORM,
                    .type = VK_IMAGE_VIEW_TYPE_2D,
                    .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
                    .level_count = 1,
                    .layer_count = 1,
                 },
                 false, "AFBC image view built");
   }

   /* 一维图像：一维视图与一维数组视图（图像两层）。 */
   if (images[6].image != VK_NULL_HANDLE) {
      check_view(ldev,
                 &(struct panvk_d3d12_image_view_params){
                    .image = images[6].image,
                    .format = VK_FORMAT_R8G8B8A8_UNORM,
                    .type = VK_IMAGE_VIEW_TYPE_1D,
                    .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
                    .level_count = 1,
                    .layer_count = 1,
                 },
                 true, "1D view built");
      check_view(ldev,
                 &(struct panvk_d3d12_image_view_params){
                    .image = images[6].image,
                    .format = VK_FORMAT_R8G8B8A8_UNORM,
                    .type = VK_IMAGE_VIEW_TYPE_1D_ARRAY,
                    .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
                    .level_count = 1,
                    .layer_count = 2,
                 },
                 true, "1D array view built");
   }

   /* 参数不合法：各拒一次，不留对象。 */
   if (images[0].image != VK_NULL_HANDLE) {
      struct panvk_d3d12_image_view_descs descs;
      VkImageView view = (VkImageView)(uintptr_t)0x8;
      struct panvk_d3d12_image_view_params bad = {
         .image = images[0].image,
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .type = VK_IMAGE_VIEW_TYPE_2D,
         .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
         .level_count = 1,
         .layer_count = 1,
      };

      CHECK(panvk_d3d12_internal_image_view_create(
               NULL, &bad, &view, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects a null device");
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, NULL, &view, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects null params");
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, &bad, NULL, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects a null view output");
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, &bad, &view, NULL) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects a null descriptors output");
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, &(struct panvk_d3d12_image_view_params){.type =
                                                                bad.type},
               &view, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects a null image");

      bad.type = VK_IMAGE_VIEW_TYPE_1D;
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, &bad, &view, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects a 1D view of a 2D image");
      bad.type = VK_IMAGE_VIEW_TYPE_CUBE;
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, &bad, &view, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects a cube view without the cube flag");
      bad.type = (VkImageViewType)0x7fffffff;
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, &bad, &view, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects a view type outside the header");
      bad.type = VK_IMAGE_VIEW_TYPE_2D;

      bad.aspects = 0;
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, &bad, &view, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects empty aspects");
      bad.aspects = VK_IMAGE_ASPECT_DEPTH_BIT;
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, &bad, &view, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects aspects outside the image");
      bad.aspects = VK_IMAGE_ASPECT_COLOR_BIT;

      bad.format = VK_FORMAT_UNDEFINED;
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, &bad, &view, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects an undefined format");
      bad.format = VK_FORMAT_R8G8B8A8_UNORM;

      bad.level_count = 0;
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, &bad, &view, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects a zero level count");
      bad.level_count = 1;
      bad.layer_count = 0;
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, &bad, &view, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects a zero layer count");
      bad.layer_count = 1;

      bad.base_mip_level = 1;
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, &bad, &view, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects mip 1 on a single-mip image");
      bad.base_mip_level = 0;
      bad.base_array_layer = 1;
      CHECK(panvk_d3d12_internal_image_view_create(
               ldev, &bad, &view, &descs) == VK_ERROR_INITIALIZATION_FAILED,
            "view create rejects layer 1 on a single-layer image");
      bad.base_array_layer = 0;
   }

   /* 只作渲染目标的图像也写纹理描述（PanVK 给附件写描述供预载逻辑用），
    * 存储描述为全 0：视图照样建出，两份描述与 PanVK 自己的视图逐字节相同。 */
   {
      struct tex_image_case rt_case = {
         .name = "RT-only image for its view created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {256, 256, 1},
               .mipLevels = 1,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 0,
         .expect_planes = 1,
         .expect_layout = 0,
      };
      struct panvk_d3d12_image_info info;
      VkImage rt_image = make_image(ldev, &rt_case, &info);
      if (rt_image != VK_NULL_HANDLE) {
         check_view(ldev,
                    &(struct panvk_d3d12_image_view_params){
                       .image = rt_image,
                       .format = VK_FORMAT_R8G8B8A8_UNORM,
                       .type = VK_IMAGE_VIEW_TYPE_2D,
                       .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
                       .level_count = 1,
                       .layer_count = 1,
                    },
                    false,
                    "RT-only image view built with the texture descriptor");

         panvk_d3d12_internal_image_destroy(ldev, rt_image);
         destroyed++;
      }
   }

   /* 只作传输的图像：PanVK 建图像时给来源与去向补采样与附件用途，因此仍写
    * 纹理描述（这一张按缺省修饰符路线选中 AFBC，没有存储用途）。 */
   {
      struct tex_image_case copy_case = {
         .name = "transfer-only image for its view created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {256, 256, 1},
               .mipLevels = 1,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 0,
         .expect_planes = 1,
         .expect_layout = 0,
      };
      struct panvk_d3d12_image_info info;
      VkImage copy_image = make_image(ldev, &copy_case, &info);
      if (copy_image != VK_NULL_HANDLE) {
         check_view(ldev,
                    &(struct panvk_d3d12_image_view_params){
                       .image = copy_image,
                       .format = VK_FORMAT_R8G8B8A8_UNORM,
                       .type = VK_IMAGE_VIEW_TYPE_2D,
                       .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
                       .level_count = 1,
                       .layer_count = 1,
                    },
                    false,
                    "transfer-only image view built with the texture "
                    "descriptor");

         panvk_d3d12_internal_image_destroy(ldev, copy_image);
         destroyed++;
      }
   }

   for (size_t i = 0; i < ARRAY_SIZE(images); i++)
      drop_image(ldev, images[i].image);

   CHECK(created == destroyed,
         "image and view create counts equal destroy counts after teardown");
}

/* 视图两项经后端表：真后端表上建一张二维图形像、建拆一个视图，并与 PanVK
 * 分发表建的同参数视图逐字节对照两份描述（指向各自描述表的数据地址除外）；
 * 参数拒绝与视图规则拒绝各走一遍，确认失败时两个输出不动。假后端上核对视图
 * 参数、调用次序、两份描述字节与失败注入，注入一次失败后建与拆的次数相等。 */
static void
case_view_backend(struct panvk_device *ldev)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *real = &d3d12_device_backend_panvk;
   const struct d3d12_device_backend *fake = d3d12_fake_backend_table();
   struct d3d12_device dev = {0};
   struct d3d12_image_params image_params;
   struct d3d12_image_view_params params;
   struct d3d12_image_view_descs descs;
   const struct d3d12_fake_backend_view_call *rec;
   void *image = NULL;
   void *view = NULL;
   void *built = NULL;
   uint64_t address = 0;
   unsigned create_handles = 0;
   unsigned destroy_handles = 0;
   HRESULT hr;

   printf("D12-TEX-TVIEW: backend table views\n");
   dev.logical_device = ldev;

   /* 真后端表：二维、带存储用途的图像，视图格式与图像格式相同。 */
   memset(&image_params, 0, sizeof(image_params));
   image_params.type = D3D12DDI_RT_TEXTURE2D;
   image_params.format = PIPE_FORMAT_R8G8B8A8_UNORM;
   image_params.width = 256;
   image_params.height = 256;
   image_params.depth_or_layers = 1;
   image_params.mip_levels = 1;
   image_params.sample_count = 1;
   image_params.usage = D3D12_IMAGE_USAGE_TRANSFER_SRC |
                        D3D12_IMAGE_USAGE_TRANSFER_DST |
                        D3D12_IMAGE_USAGE_SAMPLED |
                        D3D12_IMAGE_USAGE_STORAGE;
   image_params.layout_mask = D3D12_IMAGE_LAYOUT_MASK_ALL;

   hr = real->image_create(&dev, &image_params, D3D12_PANVK_FROM_VK(tex_mem),
                           0, &image, &address);
   CHECK(hr == S_OK && image != NULL && address == tex_mem_address,
         "the image for the view cases is created");
   if (image != NULL) {
      created++;

      memset(&params, 0, sizeof(params));
      params.image = image;
      params.format = PIPE_FORMAT_R8G8B8A8_UNORM;
      params.type = D3D12_IMAGE_VIEW_TYPE_2D;
      params.aspects = D3D12_IMAGE_ASPECT_COLOR;
      params.level_count = 1;
      params.layer_count = 1;
      params.components[0] = D3D12_IMAGE_VIEW_SWIZZLE_IDENTITY;
      params.components[1] = D3D12_IMAGE_VIEW_SWIZZLE_IDENTITY;
      params.components[2] = D3D12_IMAGE_VIEW_SWIZZLE_IDENTITY;
      params.components[3] = D3D12_IMAGE_VIEW_SWIZZLE_IDENTITY;

      memset(&descs, 0xa5, sizeof(descs));
      hr = real->image_view_create(&dev, &params, &view, &descs);
      CHECK(hr == S_OK && view != NULL,
            "the backend builds a view on the fake kmod device");
      if (hr == S_OK) {
         built = view;
         created++;

         /* 与分发表建的同参数视图对照：两份描述除数据地址外逐字节相同，证明
          * 前端换算没有改动字节。 */
         struct panvk_d3d12_image_view_params ref_params = {
            .image = (VkImage)(uintptr_t)image,
            .format = VK_FORMAT_R8G8B8A8_UNORM,
            .type = VK_IMAGE_VIEW_TYPE_2D,
            .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
            .level_count = 1,
            .layer_count = 1,
         };
         struct view_ci_chain chain;
         VkImageViewCreateInfo ci;
         VkImageView ref = VK_NULL_HANDLE;

         fill_view_ci(&ref_params, &chain, &ci);
         CHECK(ldev->vk.dispatch_table.CreateImageView(
                  panvk_device_to_handle(ldev), &ci, NULL, &ref) == VK_SUCCESS &&
                  ref != VK_NULL_HANDLE,
               "the reference view for the backend view is built");
         if (ref != VK_NULL_HANDLE) {
            struct panvk_image_view *iref = panvk_image_view_from_handle(ref);

            created++;
            CHECK(view_desc_matches(descs.texture,
                                    (const uint8_t *)&iref->descs.tex[0]),
                  "the backend texture descriptor matches PanVK's own view");
            CHECK(view_desc_matches(descs.storage,
                                    (const uint8_t *)&iref->descs.storage_tex[0]),
                  "the backend storage descriptor matches PanVK's own view");
            ldev->vk.dispatch_table.DestroyImageView(
               panvk_device_to_handle(ldev), ref, NULL);
            destroyed++;
         }

         /* 前端在换算之前拒绝的四种参数：两个输出不动。 */
         view = (void *)(uintptr_t)0x11;
         memset(&descs, 0xa5, sizeof(descs));
         CHECK(real->image_view_create(&dev, NULL, &view, &descs) == E_FAIL &&
                  view == (void *)(uintptr_t)0x11 && descs.texture[0] == 0xa5,
               "backend view create rejects null params with the outputs "
               "untouched");

         struct d3d12_image_view_params bad = params;

         bad.image = NULL;
         CHECK(real->image_view_create(&dev, &bad, &view, &descs) == E_FAIL,
               "backend view create rejects a null image");
         bad = params;
         bad.format = PIPE_FORMAT_NONE;
         CHECK(real->image_view_create(&dev, &bad, &view, &descs) == E_FAIL,
               "backend view create rejects a format with no Vulkan "
               "counterpart");
         bad = params;
         bad.format = PIPE_FORMAT_COUNT;
         CHECK(real->image_view_create(&dev, &bad, &view, &descs) == E_FAIL,
               "backend view create rejects a format outside enum pipe_format");
         bad = params;
         bad.components[2] = D3D12_IMAGE_VIEW_SWIZZLE_A + 1;
         CHECK(real->image_view_create(&dev, &bad, &view, &descs) == E_FAIL,
               "backend view create rejects a component outside the header");

         CHECK(real->image_view_create(&dev, &params, NULL, &descs) == E_FAIL,
               "backend view create rejects a null view output");
         CHECK(real->image_view_create(&dev, &params, &view, NULL) == E_FAIL,
               "backend view create rejects a null descriptors output");
         {
            struct d3d12_device none = {0};

            CHECK(real->image_view_create(&none, &params, &view, &descs) ==
                     E_FAIL,
                  "backend view create rejects a device without the internal "
                  "PanVK device");
         }

         /* PanVK 一侧的规则拒绝：一维视图看二维图像、mip 范围越界。失败时
          * 两个输出不动。 */
         bad = params;
         bad.type = D3D12_IMAGE_VIEW_TYPE_1D;
         CHECK(real->image_view_create(&dev, &bad, &view, &descs) == E_FAIL &&
                  view == (void *)(uintptr_t)0x11 && descs.texture[0] == 0xa5,
               "backend view create rejects a 1D view of a 2D image");
         bad = params;
         bad.level_count = 2;
         CHECK(real->image_view_create(&dev, &bad, &view, &descs) == E_FAIL &&
                  view == (void *)(uintptr_t)0x11 && descs.texture[0] == 0xa5,
               "backend view create rejects a mip range past the image");

         real->image_view_destroy(&dev, built);
         destroyed++;
      }

      real->image_destroy(&dev, image);
      destroyed++;
   }

   /* 假后端：视图参数、次序、两份描述字节与失败注入。 */
   d3d12_fake_backend_reset();
   memset(&params, 0, sizeof(params));
   params.image = (void *)(uintptr_t)0x30;
   params.format = PIPE_FORMAT_R32_UINT;
   params.type = D3D12_IMAGE_VIEW_TYPE_2D_ARRAY;
   params.aspects = D3D12_IMAGE_ASPECT_COLOR;
   params.base_mip_level = 1;
   params.level_count = 2;
   params.base_array_layer = 1;
   params.layer_count = 3;
   params.components[0] = D3D12_IMAGE_VIEW_SWIZZLE_B;
   params.components[1] = D3D12_IMAGE_VIEW_SWIZZLE_G;
   params.components[2] = D3D12_IMAGE_VIEW_SWIZZLE_R;
   params.components[3] = D3D12_IMAGE_VIEW_SWIZZLE_A;

   view = NULL;
   memset(&descs, 0, sizeof(descs));
   hr = fake->image_view_create(&dev, &params, &view, &descs);
   built = view;
   rec = d3d12_fake_backend_view_call(0);
   CHECK(hr == S_OK && view != NULL && rec != NULL && rec->name != NULL &&
            strcmp(rec->name, "view:create") == 0 &&
            rec->image == params.image && rec->format == params.format &&
            rec->type == params.type && rec->aspects == params.aspects &&
            rec->base_mip_level == params.base_mip_level &&
            rec->level_count == params.level_count &&
            rec->base_array_layer == params.base_array_layer &&
            rec->layer_count == params.layer_count &&
            rec->components[0] == params.components[0] &&
            rec->components[1] == params.components[1] &&
            rec->components[2] == params.components[2] &&
            rec->components[3] == params.components[3] && rec->handle == view,
         "fake view create records the view params and returns the view");

   {
      bool texture_pattern = true;
      bool storage_pattern = true;

      for (unsigned i = 0; i < D3D12_FAKE_BACKEND_VIEW_DESC_BYTES; i++) {
         texture_pattern = texture_pattern &&
                           descs.texture[i] ==
                              (uint8_t)(D3D12_FAKE_BACKEND_VIEW_TEXTURE_BASE + i);
         storage_pattern = storage_pattern &&
                           descs.storage[i] ==
                              (uint8_t)(D3D12_FAKE_BACKEND_VIEW_STORAGE_BASE + i);
      }
      CHECK(texture_pattern && storage_pattern,
            "fake view create answers both 32-byte descriptor patterns");
   }

   d3d12_fake_backend_fail_image_view_create(E_OUTOFMEMORY);
   view = (void *)(uintptr_t)0x11;
   memset(&descs, 0, sizeof(descs));
   descs.texture[0] = 0x77;
   hr = fake->image_view_create(&dev, &params, &view, &descs);
   rec = d3d12_fake_backend_view_call(1);
   CHECK(hr == E_OUTOFMEMORY && view == (void *)(uintptr_t)0x11 &&
            descs.texture[0] == 0x77 && rec != NULL && rec->handle == NULL,
         "fake view create failure reaches the caller with the outputs "
         "untouched");
   d3d12_fake_backend_fail_image_view_create(S_OK);

   fake->image_view_destroy(&dev, built);
   rec = d3d12_fake_backend_view_call(2);
   CHECK(rec != NULL && rec->name != NULL &&
            strcmp(rec->name, "view:destroy") == 0 && rec->handle == built,
         "fake view destroy records the view it is given");

   for (int i = 0; i < d3d12_fake_backend_view_call_count(); i++) {
      rec = d3d12_fake_backend_view_call(i);
      if (rec == NULL)
         continue;
      if (rec->name != NULL && strcmp(rec->name, "view:create") == 0 &&
          rec->handle != NULL)
         create_handles++;
      if (rec->name != NULL && strcmp(rec->name, "view:destroy") == 0)
         destroy_handles++;
   }
   CHECK(create_handles == 1 && destroy_handles == 1,
         "view build and destroy counts match after one injected failure");
}

/* 可显示资源的两个路线（D12-PRES-DISP 的 PanVK 一侧，模块文档
 * docs/d3d12/textures/layouts/ 的"可显示路线"）：修饰符由 PanVK 一侧指定，
 * 显示控制器才能扫描。
 *
 * 形状取交换链缓冲的开发板实测描述：1920×1080 的 B8G8R8A8，行距 7680，资源
 * 标志 0x11（渲染目标与着色器读），与模块文档 docs/d3d-umd/present/flip-swapchain/
 * README.md 的可显示路线一致。AFBC 路线按 0x0800000000000051
 * 建，交回的修饰符就是它、大小不小于内核的 AFBC 总长；线性路线按显式行距
 * 7680 建，子资源交回的行距就是它。R16G16B16A16_FLOAT 不按 AFBC 扫描（行距
 * 按 256 字节对齐的线性建），它按 AFBC 掩码请求时写原因返回失败，不进 PanVK
 * 只有 assert 的修饰符选择路。参数不全（没有显式修饰符、行距为 0、显式修饰符
 * 不是线性）按参数不合法拒绝，形状不合（多 mip、多重采样、三维）按不可建拒绝。
 * 真后端表另走一遍行距的转交：建图像参数的 row_pitch 到子资源的行距。 */

/* 可显示 AFBC 的修饰符：16×16、SPARSE、YTR（主仓库 driver/rk3588gpu_wddm.h 的
 * RKG_SURF_PRIV 与内核的扫描口径）。 */
#define DISPLAYABLE_AFBC_MOD 0x0800000000000051ull

/* 内核的 AFBC 16×16 总长（主仓库 driver/surfdesc.h 的 RkgSurfAfbcSize 同一
 * 算式）：Wb = ⌈宽 ÷ 16⌉、Hb = ⌈高 ÷ 16⌉；头长 Wb × Hb × 16 B 向 128 B 对齐
 * 后是数据区起点，数据区 Wb × Hb × 1024 B。 */
static uint64_t
afbc_16x16_total(uint32_t width, uint32_t height)
{
   const uint64_t blocks_x = ((uint64_t)width + 15) / 16;
   const uint64_t blocks_y = ((uint64_t)height + 15) / 16;
   const uint64_t header = blocks_x * blocks_y * 16;

   return ((header + 127) & ~(uint64_t)127) + blocks_x * blocks_y * 1024;
}

/* 可显示资源的建图像信息：1920×1080、单 mip、单层、单采样。用途位取开发板
 * 实测的资源标志 0x11 的两项（渲染目标、着色器读）与固定有的两个传输位。 */
static VkImageCreateInfo
displayable_ci(VkFormat format)
{
   return (VkImageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = {1920, 1080, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = TEX_USAGE_SAMPLED | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
   };
}

/* 可显示线性路线的建图像信息：同一形状，pNext 链上挂显式线性修饰符与行距。 */
struct displayable_linear_ci {
   VkImageCreateInfo ci;
   VkImageDrmFormatModifierExplicitCreateInfoEXT explicit_mod;
   VkSubresourceLayout plane;
};

static void
displayable_linear_ci_init(struct displayable_linear_ci *out, VkFormat format,
                           uint64_t row_pitch)
{
   out->ci = displayable_ci(format);
   out->plane = (VkSubresourceLayout){
      .offset = 0,
      .rowPitch = row_pitch,
   };
   out->explicit_mod = (VkImageDrmFormatModifierExplicitCreateInfoEXT){
      .sType =
         VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
      .pNext = out->ci.pNext,
      .drmFormatModifier = DRM_FORMAT_MOD_LINEAR,
      .drmFormatModifierPlaneCount = 1,
      .pPlaneLayouts = &out->plane,
   };
   out->ci.pNext = &out->explicit_mod;
}

static void
case_displayable(struct panvk_device *ldev)
{
   struct panvk_d3d12_image_info info;
   struct panvk_d3d12_subresource_info sub;
   VkImage image;
   uint64_t address;
   VkResult result;

   printf("D12-PRES-DISP: displayable image routes\n");

   /* 1920×1080 的 B8G8R8A8 按 AFBC 掩码：查询与建立各一次。 */
   {
      VkImageCreateInfo ci = displayable_ci(VK_FORMAT_B8G8R8A8_UNORM);

      memset(&info, 0, sizeof(info));
      result = panvk_d3d12_internal_image_query(
         ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC, &info);
      CHECK(result == VK_SUCCESS, "displayable-AFBC query succeeds");
      if (result == VK_SUCCESS) {
         CHECK(info.layout == PANVK_D3D12_IMAGE_LAYOUT_AFBC,
               "the displayable-AFBC query answers the AFBC layout");
         CHECK(info.size >= afbc_16x16_total(1920, 1080),
               "the AFBC size covers the kernel's 16x16 total");
      }

      image = VK_NULL_HANDLE;
      address = 0;
      result = panvk_d3d12_internal_image_create(
         ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC, tex_mem,
         0, &image, &address);
      CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE && address != 0,
            "the displayable-AFBC image is created and bound");
      if (result == VK_SUCCESS) {
         created++;
         VK_FROM_HANDLE(panvk_image, img, image);
         CHECK(img->vk.drm_format_mod == DISPLAYABLE_AFBC_MOD,
               "the modifier is AFBC 16x16 SPARSE YTR (0x0800000000000051)");
         CHECK(panvk_d3d12_internal_image_subresource(ldev, image, 0, 0, 0,
                                                      &sub) == VK_SUCCESS &&
                  sub.row_pitch > 0 && sub.afbc_header_size > 0,
               "the AFBC subresource answers a row pitch and a header range");
         drop_image(ldev, image);
      }
   }

   /* 同一描述按显式线性修饰符建，行距 7680（开发板实测的 1920 宽 B8G8R8A8）。 */
   {
      struct displayable_linear_ci lin;

      displayable_linear_ci_init(&lin, VK_FORMAT_B8G8R8A8_UNORM, 7680);
      memset(&info, 0, sizeof(info));
      result = panvk_d3d12_internal_image_query(
         ldev, &lin.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR, &info);
      CHECK(result == VK_SUCCESS &&
               info.layout == PANVK_D3D12_IMAGE_LAYOUT_LINEAR,
            "the displayable-linear query answers the linear layout");

      image = VK_NULL_HANDLE;
      address = 0;
      result = panvk_d3d12_internal_image_create(
         ldev, &lin.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR,
         tex_mem, 0, &image, &address);
      CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE,
            "the displayable-linear image is created and bound");
      if (result == VK_SUCCESS) {
         created++;
         CHECK(panvk_d3d12_internal_image_subresource(ldev, image, 0, 0, 0,
                                                      &sub) == VK_SUCCESS &&
                  sub.row_pitch == 7680,
               "the subresource row pitch is the explicit 7680");
         drop_image(ldev, image);
      }
   }

   /* R16G16B16A16_FLOAT 按显式线性建：1920 × 8 字节 = 15360，已是 256 的倍数
    * （内核与 D3D 用户态驱动的行距按 256 字节对齐）。 */
   {
      struct displayable_linear_ci lin;

      displayable_linear_ci_init(&lin, VK_FORMAT_R16G16B16A16_SFLOAT, 15360);
      image = VK_NULL_HANDLE;
      address = 0;
      result = panvk_d3d12_internal_image_create(
         ldev, &lin.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR,
         tex_mem, 0, &image, &address);
      CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE,
            "the 16-bit float displayable-linear image is created");
      if (result == VK_SUCCESS) {
         created++;
         CHECK(panvk_d3d12_internal_image_subresource(ldev, image, 0, 0, 0,
                                                      &sub) == VK_SUCCESS &&
                  sub.row_pitch == 15360 && (sub.row_pitch % 256) == 0,
               "the 16-bit float row pitch is 15360 and 256-byte aligned");
         drop_image(ldev, image);
      }
   }

   /* R16G16B16A16_FLOAT 按 AFBC 掩码：显示控制器不按 AFBC 扫 16 位浮点，写原因
    * 返回失败，不进 PanVK 只有 assert 的修饰符选择路。 */
   {
      VkImageCreateInfo ci = displayable_ci(VK_FORMAT_R16G16B16A16_SFLOAT);

      memset(&info, 0, sizeof(info));
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC,
               &info) == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "a 16-bit float displayable-AFBC query is rejected as not "
            "supported");

      image = (VkImage)(uintptr_t)0x8;
      address = 0x8;
      CHECK(panvk_d3d12_internal_image_create(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC,
               tex_mem, 0, &image, &address) ==
               VK_ERROR_FORMAT_NOT_SUPPORTED,
            "a 16-bit float displayable-AFBC create is rejected as not "
            "supported");
      CHECK(image == (VkImage)(uintptr_t)0x8 && address == 0x8,
            "the rejected displayable-AFBC create leaves the outputs untouched");
   }

   /* 参数不全：可显示线性路线要求 pNext 链上有线性修饰符、一个平面、行距非 0。 */
   {
      VkImageCreateInfo ci = displayable_ci(VK_FORMAT_B8G8R8A8_UNORM);
      struct displayable_linear_ci lin;

      /* 四种原因各登记一次，各写一行：同一入口的不同原因不共用名额。 */
      panvk_d3d12_image_reset_log_for_test();
      memset(&info, 0, sizeof(info));
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR,
               &info) == VK_ERROR_INITIALIZATION_FAILED,
            "the linear route without the explicit modifier is rejected");

      displayable_linear_ci_init(&lin, VK_FORMAT_B8G8R8A8_UNORM, 0);
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &lin.ci,
               PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR,
               &info) == VK_ERROR_INITIALIZATION_FAILED,
            "the linear route with a zero row pitch is rejected");

      displayable_linear_ci_init(&lin, VK_FORMAT_B8G8R8A8_UNORM, 7680);
      lin.explicit_mod.drmFormatModifier = DISPLAYABLE_AFBC_MOD;
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &lin.ci,
               PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR,
               &info) == VK_ERROR_INITIALIZATION_FAILED,
            "the linear route with a non-linear explicit modifier is rejected");

      displayable_linear_ci_init(&lin, VK_FORMAT_B8G8R8A8_UNORM, 7680);
      lin.explicit_mod.drmFormatModifierPlaneCount = 2;
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &lin.ci,
               PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR,
               &info) == VK_ERROR_INITIALIZATION_FAILED,
            "the linear route with two planes in the explicit modifier is "
            "rejected");
      CHECK(panvk_d3d12_image_reason_kinds_for_test(false) == 4,
            "the four parameter reasons of the query entry are each logged "
            "once");
      CHECK(panvk_d3d12_image_reason_kinds_for_test(true) == 0,
            "the create entry has its own reason table");
   }

   /* 形状不合：扫描的面是二维、单 mip、单层、单采样。 */
   {
      struct displayable_linear_ci lin;

      displayable_linear_ci_init(&lin, VK_FORMAT_B8G8R8A8_UNORM, 7680);
      lin.ci.mipLevels = 2;
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &lin.ci,
               PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR,
               &info) == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "a displayable image with two mip levels is rejected");

      lin.ci.mipLevels = 1;
      lin.ci.samples = VK_SAMPLE_COUNT_4_BIT;
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &lin.ci,
               PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR,
               &info) == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "a multisampled displayable image is rejected");

      lin.ci.samples = VK_SAMPLE_COUNT_1_BIT;
      lin.ci.imageType = VK_IMAGE_TYPE_3D;
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &lin.ci,
               PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR,
               &info) == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "a 3D displayable image is rejected");

      lin.ci.imageType = VK_IMAGE_TYPE_2D;
      lin.ci.arrayLayers = 2;
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &lin.ci,
               PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR,
               &info) == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "a displayable image with two array layers is rejected");
   }

   /* 真后端表：建图像参数的 row_pitch 经前端适配转交成显式修饰符的行距，建出
    * 的图像的子资源行距等于它；AFBC 路线同样经后端表建一次。 */
   {
      extern const struct d3d12_device_backend d3d12_device_backend_panvk;
      const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
      struct d3d12_device dev = {0};
      struct d3d12_image_params params;
      struct d3d12_texture_info tinfo;
      struct d3d12_texture_subresource_info tsub;
      void *bimage;
      uint64_t baddress;
      HRESULT hr;

      dev.logical_device = ldev;
      memset(&params, 0, sizeof(params));
      params.type = D3D12DDI_RT_TEXTURE2D;
      params.format = PIPE_FORMAT_B8G8R8A8_UNORM;
      params.width = 1920;
      params.height = 1080;
      params.depth_or_layers = 1;
      params.mip_levels = 1;
      params.sample_count = 1;
      params.usage = D3D12_IMAGE_USAGE_TRANSFER_SRC |
                     D3D12_IMAGE_USAGE_TRANSFER_DST |
                     D3D12_IMAGE_USAGE_SAMPLED |
                     D3D12_IMAGE_USAGE_COLOR_ATTACHMENT;

      params.layout_mask = D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR;
      params.row_pitch = 7680;
      hr = backend->image_query(&dev, &params, &tinfo);
      CHECK(hr == S_OK && tinfo.layout == D3D12_IMAGE_LAYOUT_LINEAR,
            "the backend query answers the linear layout for the "
            "displayable-linear route");

      bimage = NULL;
      baddress = 0;
      hr = backend->image_create(&dev, &params, (void *)(uintptr_t)tex_mem, 0,
                                 &bimage, &baddress);
      CHECK(hr == S_OK && bimage != NULL && baddress == tex_mem_address,
            "the backend create builds the displayable-linear image at the "
            "memory address");
      if (hr == S_OK) {
         CHECK(backend->image_subresource(&dev, bimage, 0, 0, 0, &tsub) ==
                     S_OK &&
                  tsub.row_pitch == 7680,
               "the create params' row pitch reaches the subresource layout");
         backend->image_destroy(&dev, bimage);
      }

      params.layout_mask = D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC;
      params.row_pitch = 0;
      bimage = NULL;
      baddress = 0;
      hr = backend->image_create(&dev, &params, (void *)(uintptr_t)tex_mem, 0,
                                 &bimage, &baddress);
      CHECK(hr == S_OK && bimage != NULL,
            "the backend create builds the displayable-AFBC image");
      if (hr == S_OK) {
         CHECK(backend->image_subresource(&dev, bimage, 0, 0, 0, &tsub) ==
                     S_OK &&
                  tsub.afbc_header_size > 0,
               "the AFBC image built through the backend carries a header "
               "range");
         backend->image_destroy(&dev, bimage);
      }
   }
}

/* 只含一个修饰符的列表路线的建图像信息：PanVK 在查询时交回的修饰符按列表重建。 */
struct explicit_modifier_ci {
   VkImageCreateInfo ci;
   VkImageDrmFormatModifierListCreateInfoEXT list;
   uint64_t modifier;
};

static void
explicit_modifier_ci_init(struct explicit_modifier_ci *out,
                          const VkImageCreateInfo *base, uint64_t modifier)
{
   out->ci = *base;
   out->modifier = modifier;
   out->list = (VkImageDrmFormatModifierListCreateInfoEXT){
      .sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT,
      .pNext = out->ci.pNext,
      .drmFormatModifierCount = 1,
      .pDrmFormatModifiers = &out->modifier,
   };
   out->ci.pNext = &out->list;
}

/* 一张 256×256 的二维颜色图的建图像信息，供显式修饰符路线的几个用例当底。 */
static VkImageCreateInfo
explicit_modifier_base_ci(VkFormat format)
{
   return (VkImageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = {256, 256, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = TEX_USAGE_SAMPLED,
   };
}

/* 显式修饰符路线（跨 API 共享的纹理按描述块记下的修饰符重建）：PanVK 在查询时
 * 交回的修饰符经只含一项的列表重建，核修饰符、大小与"布局与共用布局函数相同"；
 * 显式线性（行距 7680）与 AFBC 0x51 各建一次；7 级 mip 的 16x16 交错一次；
 * 16 位浮点渲染目标按 AFBC 0x51 建一次；不能按 AFBC 建（存储用途）时写原因拒绝，
 * 不进只有 assert 的修饰符路。参数与修饰符不在三种之内的拒绝各一例。 */
static void
case_explicit_modifier(struct panvk_device *ldev)
{
   struct panvk_d3d12_image_info all_info;
   struct panvk_d3d12_image_info info;
   struct panvk_d3d12_subresource_info sub;
   VkImageCreateInfo base;
   VkImage image;
   uint64_t address;
   VkResult result;

   printf("D12-SHR-RES: explicit modifier route\n");

   base = explicit_modifier_base_ci(VK_FORMAT_R8G8B8A8_UNORM);

   /* 缺省路线：PanVK 自选修饰符，布局与共用布局函数逐级相同。 */
   memset(&all_info, 0, sizeof(all_info));
   result = panvk_d3d12_internal_image_query(
      ldev, &base, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, &all_info);
   CHECK(result == VK_SUCCESS, "the default route's query succeeds");
   if (result != VK_SUCCESS)
      return;

   CHECK(all_info.modifier == DRM_FORMAT_MOD_LINEAR ||
            all_info.modifier == DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED ||
            all_info.modifier == DISPLAYABLE_AFBC_MOD,
         "the query answers a modifier the shared layout function handles");
   CHECK(all_info.shared_layout_match && all_info.shared_layout_diff == NULL,
         "the default route's layout matches the shared layout function");

   /* 同一描述按查询交回的修饰符重建：修饰符与大小相同，布局仍与共用函数相同。 */
   {
      struct explicit_modifier_ci reuse;

      explicit_modifier_ci_init(&reuse, &base, all_info.modifier);
      memset(&info, 0, sizeof(info));
      result = panvk_d3d12_internal_image_query(
         ldev, &reuse.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER,
         &info);
      CHECK(result == VK_SUCCESS && info.modifier == all_info.modifier,
            "the explicit-modifier query rebuilds the answered modifier");
      CHECK(result == VK_SUCCESS && info.size == all_info.size &&
               info.shared_layout_match,
            "the rebuilt image has the same size and layout");

      image = VK_NULL_HANDLE;
      address = 0;
      result = panvk_d3d12_internal_image_create(
         ldev, &reuse.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER,
         tex_mem, 0, &image, &address);
      CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE && address != 0,
            "the rebuilt image is created and bound");
      if (result == VK_SUCCESS) {
         created++;
         VK_FROM_HANDLE(panvk_image, img, image);
         CHECK(img->vk.drm_format_mod == all_info.modifier,
               "the created image carries the requested modifier");
         drop_image(ldev, image);
      }
   }

   /* 1920×1080 的 B8G8R8A8 按显式线性建，行距 7680（开发板实测）。 */
   {
      struct displayable_linear_ci lin;

      displayable_linear_ci_init(&lin, VK_FORMAT_B8G8R8A8_UNORM, 7680);
      memset(&info, 0, sizeof(info));
      result = panvk_d3d12_internal_image_query(
         ldev, &lin.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER, &info);
      CHECK(result == VK_SUCCESS && info.modifier == DRM_FORMAT_MOD_LINEAR &&
               info.layout == PANVK_D3D12_IMAGE_LAYOUT_LINEAR &&
               info.shared_layout_match,
            "the explicit linear route answers linear and matches the shared "
            "layout");

      image = VK_NULL_HANDLE;
      address = 0;
      result = panvk_d3d12_internal_image_create(
         ldev, &lin.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER,
         tex_mem, 0, &image, &address);
      CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE,
            "the explicit linear image is created");
      if (result == VK_SUCCESS) {
         created++;
         CHECK(panvk_d3d12_internal_image_subresource(ldev, image, 0, 0, 0,
                                                      &sub) == VK_SUCCESS &&
                  sub.row_pitch == 7680,
               "the explicit row pitch reaches the subresource layout");
         drop_image(ldev, image);
      }
   }

   /* 1920×1080 的 B8G8R8A8 按 AFBC 0x51 建（跨 API 共享的 AFBC 面）。 */
   {
      struct explicit_modifier_ci afbc;
      VkImageCreateInfo ci = displayable_ci(VK_FORMAT_B8G8R8A8_UNORM);

      explicit_modifier_ci_init(&afbc, &ci, DISPLAYABLE_AFBC_MOD);
      memset(&info, 0, sizeof(info));
      result = panvk_d3d12_internal_image_query(
         ldev, &afbc.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER, &info);
      CHECK(result == VK_SUCCESS && info.modifier == DISPLAYABLE_AFBC_MOD &&
               info.layout == PANVK_D3D12_IMAGE_LAYOUT_AFBC &&
               info.shared_layout_match,
            "the AFBC 0x51 route answers AFBC and matches the shared layout");

      image = VK_NULL_HANDLE;
      address = 0;
      result = panvk_d3d12_internal_image_create(
         ldev, &afbc.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER,
         tex_mem, 0, &image, &address);
      CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE,
            "the AFBC 0x51 image is created");
      if (result == VK_SUCCESS) {
         created++;
         CHECK(panvk_d3d12_internal_image_subresource(ldev, image, 0, 0, 0,
                                                      &sub) == VK_SUCCESS &&
                  sub.afbc_header_size > 0,
               "the AFBC 0x51 image carries a header range");
         drop_image(ldev, image);
      }
   }

   /* 7 级 mip 的 16x16 交错：隐式布局与共用函数相同，修饰符按列表重建。 */
   {
      struct explicit_modifier_ci ut;
      VkImageCreateInfo ci = explicit_modifier_base_ci(VK_FORMAT_R8G8B8A8_UNORM);

      ci.mipLevels = 7;
      explicit_modifier_ci_init(
         &ut, &ci, DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED);
      memset(&info, 0, sizeof(info));
      result = panvk_d3d12_internal_image_query(
         ldev, &ut.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER, &info);
      CHECK(result == VK_SUCCESS &&
               info.modifier == DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED &&
               info.layout == PANVK_D3D12_IMAGE_LAYOUT_U_INTERLEAVED &&
               info.shared_layout_match,
            "the 7-mip u-interleaved route matches the shared layout");

      image = VK_NULL_HANDLE;
      address = 0;
      result = panvk_d3d12_internal_image_create(
         ldev, &ut.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER, tex_mem,
         0, &image, &address);
      CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE,
            "the 7-mip u-interleaved image is created");
      if (result == VK_SUCCESS) {
         created++;
         drop_image(ldev, image);
      }
   }

   /* 以下存储用途的拒绝与末尾的四个参数拒绝各是一个不合格项：拒绝行写出该项的
    * 字段与取值，入口按原因串登记。查询入口因此登记五种原因，建立入口一种（存储
    * 用途在两个入口各拒一次）；中间的 16 位浮点 AFBC 0x51 一例两个入口都放行。 */
   panvk_d3d12_image_reset_log_for_test();

   /* AFBC 不用于带存储用途的图像（PanVK 的 AFBC 资格一条）：写原因拒绝，不是
    * PanVK 的 assert。 */
   {
      struct explicit_modifier_ci bad;
      VkImageCreateInfo ci = explicit_modifier_base_ci(VK_FORMAT_R8G8B8A8_UNORM);

      ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
      explicit_modifier_ci_init(&bad, &ci, DISPLAYABLE_AFBC_MOD);
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &bad.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER,
               &info) == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "a storage image is rejected for AFBC 0x51");
      image = VK_NULL_HANDLE;
      address = 0;
      CHECK(panvk_d3d12_internal_image_create(
               ldev, &bad.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER,
               tex_mem, 0, &image, &address) ==
               VK_ERROR_FORMAT_NOT_SUPPORTED,
            "the create entry rejects it without reaching the modifier assert");
   }

   /* R16G16B16A16_FLOAT 的渲染目标配 AFBC 0x51：v10 上
    * pan_afbc_format 先把 16 位浮点换成 UNORM，按 R16G16B16A16 模式压缩，缺省路线
    * 就选 0x51（开发板 D3D11On12 建的共享 F16 纹理即如此）。显式修饰符路线要能按
    * 同一个修饰符重建：D3D12 共享计划只在这一问答"能用"时给描述块记资源（头部按
    * 格式写全 0），D3D9 与 D3D11 才有资源可按描述块还原；答"不能用"时描述块只写
    * 堆，D3D9 打开回 E_OUTOFMEMORY（sh_d12_f16）。 */
   {
      struct explicit_modifier_ci f16;
      struct panvk_d3d12_image_info f16_all;
      VkImageCreateInfo ci =
         explicit_modifier_base_ci(VK_FORMAT_R16G16B16A16_SFLOAT);

      ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      memset(&f16_all, 0, sizeof(f16_all));
      result = panvk_d3d12_internal_image_query(
         ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, &f16_all);
      CHECK(result == VK_SUCCESS && f16_all.modifier == DISPLAYABLE_AFBC_MOD,
            "the default route picks AFBC 0x51 for a 16-bit float target");

      explicit_modifier_ci_init(&f16, &ci, DISPLAYABLE_AFBC_MOD);
      {
         /* 共享计划问的就是这一项（d3d12_panvk_image_explicit_usable）。 */
         const char *why = "unset";

         CHECK(panvk_d3d12_internal_image_explicit_usable(ldev, &f16.ci,
                                                          &why) == VK_SUCCESS &&
                  why == NULL,
               "the shared plan may use AFBC 0x51 for a 16-bit float target");
      }
      memset(&info, 0, sizeof(info));
      result = panvk_d3d12_internal_image_query(
         ldev, &f16.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER, &info);
      CHECK(result == VK_SUCCESS && info.modifier == DISPLAYABLE_AFBC_MOD &&
               info.layout == PANVK_D3D12_IMAGE_LAYOUT_AFBC &&
               info.shared_layout_match && info.size == f16_all.size,
            "the 16-bit float AFBC 0x51 route rebuilds the default image and "
            "matches the shared layout");

      image = VK_NULL_HANDLE;
      address = 0;
      result = panvk_d3d12_internal_image_create(
         ldev, &f16.ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER,
         tex_mem, 0, &image, &address);
      CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE,
            "the 16-bit float AFBC 0x51 image is created");
      if (result == VK_SUCCESS) {
         created++;
         VK_FROM_HANDLE(panvk_image, img, image);
         CHECK(img->vk.drm_format_mod == DISPLAYABLE_AFBC_MOD,
               "the 16-bit float image carries AFBC 0x51");
         drop_image(ldev, image);
      }
   }

   /* 参数与修饰符的拒绝：链上没有修饰符信息、修饰符不在三种之内、列表不是恰好
    * 一项、多层显式修饰符没有层距。 */
   {
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &base, PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER,
               &info) == VK_ERROR_INITIALIZATION_FAILED,
            "the explicit route rejects a create info with no modifier info");

      {
         struct explicit_modifier_ci odd;

         explicit_modifier_ci_init(&odd, &base, 0x1234ull);
         CHECK(panvk_d3d12_internal_image_query(
                  ldev, &odd.ci,
                  PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER,
                  &info) == VK_ERROR_FORMAT_NOT_SUPPORTED,
               "a modifier outside linear, AFBC and u-interleaved is rejected");
      }

      {
         struct explicit_modifier_ci two;
         uint64_t two_mods[2] = {DRM_FORMAT_MOD_LINEAR,
                                 DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED};

         explicit_modifier_ci_init(&two, &base, DRM_FORMAT_MOD_LINEAR);
         two.list.drmFormatModifierCount = 2;
         two.list.pDrmFormatModifiers = two_mods;
         CHECK(panvk_d3d12_internal_image_query(
                  ldev, &two.ci,
                  PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER,
                  &info) == VK_ERROR_INITIALIZATION_FAILED,
               "a modifier list with two entries is rejected");
      }

      {
         struct displayable_linear_ci layers;

         displayable_linear_ci_init(&layers, VK_FORMAT_B8G8R8A8_UNORM, 7680);
         layers.ci.arrayLayers = 2;
         CHECK(panvk_d3d12_internal_image_query(
                  ldev, &layers.ci,
                  PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER,
                  &info) == VK_ERROR_FORMAT_NOT_SUPPORTED,
               "an explicit multi-layer image without a layer pitch is "
               "rejected");
      }
   }

   CHECK(panvk_d3d12_image_reason_kinds_for_test(false) == 5,
         "the query entry logs five distinct explicit-route reasons");
   CHECK(panvk_d3d12_image_reason_kinds_for_test(true) == 1,
         "the create entry logs the storage rejection");
}

/* 表中各格式的 AFBC 压缩模式，按 pan_afbc_format 求出（用例的 PAN_ARCH 就是假
 * kmod 报的 GPU 的架构，即 v10）。 */
static int
afbc_mode(VkFormat format)
{
   return (int)pan_afbc_format(PAN_ARCH, vk_format_to_pipe_format(format), 0);
}

/* 可变格式的输入：二维 256×256、1 级 mip、单层、单采样，用途 RT 与 SRV。 */
static VkImageCreateInfo
mutable_afbc_ci(VkFormat format, VkImageUsageFlags usage)
{
   return (VkImageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = {256, 256, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
   };
}

/* 可变格式的颜色图像按格式列表决定能否用 AFBC：格式列表里有压缩模式不同的格式、
 * 或没有格式列表时，图像不是 AFBC，按 u-interleaved 建；同族的格式（UNORM、sRGB、
 * UINT、SINT、SNORM）压缩模式相同，仍可用 AFBC；深度模板图像不带格式列表，布局
 * 与没有这条判定时相同。每条输入另直接经 AFBC 的判定入口判一次：判为可压缩时
 * 查询必须选中 AFBC，判为不可压缩时查询必须不选，回答与修饰符的选择一致。
 *
 * 修饰符的取值取自 PanVK 的修饰符名单：u-interleaved 是
 * DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED，可显示 AFBC 是
 * 0x0800000000000051（16×16、SPARSE、YTR）。 */
static void
case_mutable_format_afbc(struct panvk_device *ldev)
{
   const VkImageUsageFlags color_usage =
      TEX_USAGE_SAMPLED | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
   const int mode_unorm = afbc_mode(VK_FORMAT_R8G8B8A8_UNORM);

   printf("D12-TEX-CAST: AFBC of mutable-format colour images\n");

   printf("  AFBC modes: R8G8B8A8_UNORM=%d SRGB=%d UINT=%d SINT=%d SNORM=%d, "
          "R32_UINT=%d, D32_SFLOAT=%d, B8G8R8A8_UNORM=%d SRGB=%d, INVALID=%d\n",
          mode_unorm, afbc_mode(VK_FORMAT_R8G8B8A8_SRGB),
          afbc_mode(VK_FORMAT_R8G8B8A8_UINT),
          afbc_mode(VK_FORMAT_R8G8B8A8_SINT),
          afbc_mode(VK_FORMAT_R8G8B8A8_SNORM),
          afbc_mode(VK_FORMAT_R32_UINT), afbc_mode(VK_FORMAT_D32_SFLOAT),
          afbc_mode(VK_FORMAT_B8G8R8A8_UNORM),
          afbc_mode(VK_FORMAT_B8G8R8A8_SRGB), (int)PAN_AFBC_MODE_INVALID);

   CHECK(afbc_mode(VK_FORMAT_R8G8B8A8_SRGB) == mode_unorm &&
            afbc_mode(VK_FORMAT_R8G8B8A8_UINT) == mode_unorm &&
            afbc_mode(VK_FORMAT_R8G8B8A8_SINT) == mode_unorm &&
            afbc_mode(VK_FORMAT_R8G8B8A8_SNORM) == mode_unorm,
         "the sRGB, UINT, SINT and SNORM members share the UNORM8 AFBC mode");
   CHECK(afbc_mode(VK_FORMAT_R32_UINT) == (int)PAN_AFBC_MODE_INVALID,
         "R32_UINT has no AFBC compression mode");
   CHECK(afbc_mode(VK_FORMAT_B8G8R8A8_SRGB) ==
            afbc_mode(VK_FORMAT_B8G8R8A8_UNORM),
         "the BGRA sRGB member shares the BGRA AFBC mode");

   /* 不可变：AFBC 的判定与起点相同（能压缩），查询选中 AFBC。 */
   {
      VkImageCreateInfo ci =
         mutable_afbc_ci(VK_FORMAT_R8G8B8A8_UNORM, color_usage);
      struct panvk_d3d12_image_info info;
      char detail[160] = "";

      CHECK(panvk_d3d12_image_afbc_unusable_for_test(ldev, &ci, detail,
                                                     sizeof(detail)) == NULL,
            "an immutable colour image passes the AFBC check");
      memset(&info, 0, sizeof(info));
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, &info) ==
                  VK_SUCCESS &&
               info.layout == PANVK_D3D12_IMAGE_LAYOUT_AFBC,
            "an immutable colour image selects AFBC as before");
   }

   /* 表里是同族的格式：压缩模式相同，仍用 AFBC。 */
   {
      static const VkFormat views[] = {
         VK_FORMAT_R8G8B8A8_UNORM,      VK_FORMAT_R8G8B8A8_SRGB,
         VK_FORMAT_R8G8B8A8_UINT,       VK_FORMAT_R8G8B8A8_SINT,
         VK_FORMAT_R8G8B8A8_SNORM,
      };
      VkImageFormatListCreateInfo list = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
         .viewFormatCount = ARRAY_SIZE(views),
         .pViewFormats = views,
      };
      VkImageCreateInfo ci =
         mutable_afbc_ci(VK_FORMAT_R8G8B8A8_UNORM, color_usage);
      struct panvk_d3d12_image_info info;
      char detail[160] = "";

      ci.pNext = &list;
      ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;

      CHECK(panvk_d3d12_image_afbc_unusable_for_test(ldev, &ci, detail,
                                                     sizeof(detail)) == NULL,
            "a family format list passes the AFBC check");
      memset(&info, 0, sizeof(info));
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, &info) ==
                  VK_SUCCESS &&
               info.layout == PANVK_D3D12_IMAGE_LAYOUT_AFBC,
            "a family format list keeps AFBC");
   }

   /* 表里有 R32_UINT：压缩模式不同，不用 AFBC，按 u-interleaved 建。查询交回的
    * 修饰符与建出的图像相同，查询与建立的大小相同。 */
   {
      static const VkFormat views[] = {VK_FORMAT_R8G8B8A8_UNORM,
                                       VK_FORMAT_R32_UINT};
      VkImageFormatListCreateInfo list = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
         .viewFormatCount = ARRAY_SIZE(views),
         .pViewFormats = views,
      };
      VkImageCreateInfo ci =
         mutable_afbc_ci(VK_FORMAT_R8G8B8A8_UNORM, color_usage);
      struct panvk_d3d12_image_info info;
      char detail[160] = "";
      VkImage image = VK_NULL_HANDLE;
      uint64_t address = 0;
      VkResult result;

      ci.pNext = &list;
      ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;

      CHECK(panvk_d3d12_image_afbc_unusable_for_test(ldev, &ci, detail,
                                                     sizeof(detail)) != NULL,
            "a table with R32_UINT fails the AFBC check");
      memset(&info, 0, sizeof(info));
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, &info) ==
                  VK_SUCCESS &&
               info.layout == PANVK_D3D12_IMAGE_LAYOUT_U_INTERLEAVED,
            "a table with R32_UINT answers the u-interleaved layout");

      result = panvk_d3d12_internal_image_create(
         ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, tex_mem, 0, &image,
         &address);
      CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE,
            "the u-interleaved image is created");
      if (result == VK_SUCCESS) {
         VK_FROM_HANDLE(panvk_image, img, image);
         const VkImageMemoryRequirementsInfo2 req_info = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
            .image = image,
         };
         VkMemoryRequirements2 reqs = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
         };

         created++;
         panvk_GetImageMemoryRequirements2(panvk_device_to_handle(ldev),
                                           &req_info, &reqs);
         CHECK(img->vk.drm_format_mod ==
                  DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED,
               "the created image carries the u-interleaved modifier");
         CHECK(reqs.memoryRequirements.size == info.size,
               "the query and the created image answer the same size");
         drop_image(ldev, image);
      }
   }

   /* 没有格式列表：压缩模式无从得知，不用 AFBC。 */
   {
      VkImageCreateInfo ci =
         mutable_afbc_ci(VK_FORMAT_R8G8B8A8_UNORM, color_usage);
      struct panvk_d3d12_image_info info;
      char detail[160] = "";

      ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;

      CHECK(panvk_d3d12_image_afbc_unusable_for_test(ldev, &ci, detail,
                                                     sizeof(detail)) != NULL,
            "a mutable image without a format list fails the AFBC check");
      memset(&info, 0, sizeof(info));
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, &info) ==
                  VK_SUCCESS &&
               info.layout == PANVK_D3D12_IMAGE_LAYOUT_U_INTERLEAVED,
            "a mutable image without a format list is not AFBC");
   }

   /* 深度模板图像（R32_TYPELESS 资源按 D32_FLOAT 建）：可变但没有格式列表，
    * 不受这条判定影响，与起点相同仍用 AFBC。 */
   {
      VkImageCreateInfo ci = mutable_afbc_ci(
         VK_FORMAT_D32_SFLOAT,
         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
      struct panvk_d3d12_image_info info;
      char detail[160] = "";

      ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;

      CHECK(panvk_d3d12_image_afbc_unusable_for_test(ldev, &ci, detail,
                                                     sizeof(detail)) == NULL,
            "a depth image is not limited by the format list");
      memset(&info, 0, sizeof(info));
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, &info) ==
                  VK_SUCCESS &&
               info.layout == PANVK_D3D12_IMAGE_LAYOUT_AFBC,
            "a mutable depth image keeps its layout");
   }

   /* 可显示 AFBC 掩码，表里是同一压缩模式的 sRGB 成员：查询成功，修饰符是
    * 0x0800000000000051。 */
   {
      static const VkFormat views[] = {VK_FORMAT_B8G8R8A8_UNORM,
                                       VK_FORMAT_B8G8R8A8_SRGB};
      VkImageFormatListCreateInfo list = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
         .viewFormatCount = ARRAY_SIZE(views),
         .pViewFormats = views,
      };
      VkImageCreateInfo ci =
         mutable_afbc_ci(VK_FORMAT_B8G8R8A8_UNORM, color_usage);
      struct panvk_d3d12_image_info info;
      char detail[160] = "";

      ci.pNext = &list;
      ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;

      CHECK(panvk_d3d12_image_afbc_unusable_for_test(ldev, &ci, detail,
                                                     sizeof(detail)) == NULL,
            "a displayable table with the sRGB member passes the AFBC check");
      memset(&info, 0, sizeof(info));
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC,
               &info) == VK_SUCCESS &&
               info.modifier == DISPLAYABLE_AFBC_MOD,
            "the displayable route keeps the AFBC 0x51 modifier");
   }

   /* 可显示 AFBC 掩码，表里有 R32_UINT：判定回压缩模式不同的原因，查询拒绝。 */
   {
      static const VkFormat views[] = {VK_FORMAT_B8G8R8A8_UNORM,
                                       VK_FORMAT_R32_UINT};
      VkImageFormatListCreateInfo list = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
         .viewFormatCount = ARRAY_SIZE(views),
         .pViewFormats = views,
      };
      VkImageCreateInfo ci =
         mutable_afbc_ci(VK_FORMAT_B8G8R8A8_UNORM, color_usage);
      struct panvk_d3d12_image_info info;
      char detail[160] = "";
      char expected[160];
      const char *bad;

      ci.pNext = &list;
      ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;

      snprintf(expected, sizeof(expected),
               "view format %d has AFBC mode %d, the image format %d has %d",
               (int)VK_FORMAT_R32_UINT, afbc_mode(VK_FORMAT_R32_UINT),
               (int)VK_FORMAT_B8G8R8A8_UNORM,
               afbc_mode(VK_FORMAT_B8G8R8A8_UNORM));

      bad = panvk_d3d12_image_afbc_unusable_for_test(ldev, &ci, detail,
                                                     sizeof(detail));
      CHECK(bad != NULL &&
               strcmp(bad, "a view format does not have the image format's AFBC "
                           "compression mode") == 0,
            "a displayable table with R32_UINT fails the AFBC check for the "
            "compression mode");
      CHECK(strstr(detail, expected) != NULL,
            "the AFBC check names the view format and both compression modes");
      memset(&info, 0, sizeof(info));
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC,
               &info) == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "the displayable AFBC query is rejected for the compression mode");
   }
}

/* 打开的分配（借来的 BO）：经真后端表调 memory_open 一次。判据是调用成功、交回
 * 内存对象与地址；打开期间同一个句柄再导入一次命中同一块 BO（引用计数 2，说明
 * 打开确实按借来的 BO 导入了分配）；释放之后再导入时引用计数从 1 起（上一块借来
 * 的 BO 已经放干净），内核分配没有被拆。 */
static void
case_memory_open(struct panvk_device *ldev)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   const uint32_t h_allocation = 0x7401;
   const uint64_t size = 64 * 1024;
   struct d3d12_device dev = {0};
   struct pan_kmod_bo *bo;
   void *memory = NULL;
   uint64_t address = 0;
   HRESULT hr;

   printf("D12-MEM-INTOP: opened (borrowed) allocation\n");
   dev.logical_device = ldev;

   CHECK(backend->memory_open != NULL,
         "the backend table carries the memory open item");
   if (backend->memory_open == NULL)
      return;

   hr = backend->memory_open(&dev, h_allocation, size, 64 * 1024,
                             TEXTURE_MEM_PROPS, true, &memory, &address);
   CHECK(hr == S_OK && memory != NULL && address != 0,
         "the borrowed allocation is opened and gets a GPU address");
   if (hr != S_OK || memory == NULL)
      return;

   bo = pan_kmod_bo_import_wddm(ldev->kmod.dev, h_allocation, size, false, NULL,
                                0);
   CHECK(bo != NULL && p_atomic_read(&bo->refcnt) == 2,
         "the opened allocation holds the borrowed BO (the second import joins "
         "it)");
   if (bo != NULL)
      pan_kmod_bo_put(bo);

   backend->memory_free(&dev, memory);

   bo = pan_kmod_bo_import_wddm(ldev->kmod.dev, h_allocation, size, false, NULL,
                                0);
   CHECK(bo != NULL && p_atomic_read(&bo->refcnt) == 1,
         "freeing the memory object releases the borrowed BO, a new import "
         "starts at one reference");
   if (bo != NULL)
      pan_kmod_bo_put(bo);
}

int
d3d12_texture_panvk_cases(struct panvk_device *ldev)
{
   failures = 0;
   created = 0;
   destroyed = 0;
   tex_mem = VK_NULL_HANDLE;
   tex_mem_address = 0;

   printf("D12-TEX-INTOP: images on D3D12 heap memory\n");

   case_fake_backend();

   CHECK(import_memory(ldev), "heap memory imported for the image cases");
   if (tex_mem == VK_NULL_HANDLE)
      return failures;

   case_backend_table(ldev);
   case_allocation_info(ldev);
   case_shared_export_allocation_info(ldev);
   case_image_views(ldev);
   case_view_backend(ldev);
   case_displayable(ldev);
   case_explicit_modifier(ldev);
   case_mutable_format_afbc(ldev);
   case_memory_open(ldev);

   /* 参数不合法：查询入口。 */
   {
      struct panvk_d3d12_image_info info;
      VkImageCreateInfo ci = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
         .imageType = VK_IMAGE_TYPE_2D,
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .extent = {256, 256, 1},
         .mipLevels = 1,
         .arrayLayers = 1,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = TEX_USAGE_SAMPLED,
      };

      CHECK(panvk_d3d12_internal_image_query(NULL, &ci,
                                             PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
                                             &info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "image query rejects a null device");
      CHECK(panvk_d3d12_internal_image_query(ldev, NULL,
                                             PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
                                             &info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "image query rejects a null create info");
      CHECK(panvk_d3d12_internal_image_query(ldev, &ci,
                                             PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
                                             NULL) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "image query rejects a null output");
      CHECK(panvk_d3d12_internal_image_query(ldev, &ci, 0, &info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "image query rejects layout mask 0");
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci,
               PANVK_D3D12_IMAGE_LAYOUT_LINEAR |
                  PANVK_D3D12_IMAGE_LAYOUT_AFBC,
               &info) == VK_ERROR_INITIALIZATION_FAILED,
            "image query rejects a mask that is not one of the five standards");
   }

   /* 参数不合法：建立入口。 */
   {
      VkImageCreateInfo ci = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
         .imageType = VK_IMAGE_TYPE_2D,
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .extent = {256, 256, 1},
         .mipLevels = 1,
         .arrayLayers = 1,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = TEX_USAGE_SAMPLED,
      };
      VkImage image = (VkImage)(uintptr_t)0x8;
      uint64_t address = 0x8;

      CHECK(panvk_d3d12_internal_image_create(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, tex_mem, 0, NULL,
               &address) == VK_ERROR_INITIALIZATION_FAILED,
            "image create rejects a null image output");
      CHECK(panvk_d3d12_internal_image_create(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, tex_mem, 0,
               &image, NULL) == VK_ERROR_INITIALIZATION_FAILED,
            "image create rejects a null address output");
      CHECK(panvk_d3d12_internal_image_create(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, VK_NULL_HANDLE, 0,
               &image, &address) == VK_ERROR_INITIALIZATION_FAILED,
            "image create rejects a null memory object");
      CHECK(image == (VkImage)(uintptr_t)0x8 &&
               address == 0x8,
            "rejected create calls leave the outputs untouched");

      /* 偏移在内存对象末尾：任何图像都放不下。 */
      CHECK(panvk_d3d12_internal_image_create(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, tex_mem,
               TEXTURE_MEM_SIZE, &image,
               &address) == VK_ERROR_INITIALIZATION_FAILED,
            "image create rejects an offset at the end of the memory object");
      CHECK(image == (VkImage)(uintptr_t)0x8,
            "the out-of-range create leaves the image output untouched");
   }

   /* 九种图像：查询、建立、绑定，查询与建立的大小相同。 */
   struct tex_image_case cases[] = {
      {
         .name = "1D image queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_1D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {256, 1, 1},
               .mipLevels = 1,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 0,
         .expect_planes = 1,
         /* 一维图像 PanVK 一律按线性建。 */
         .expect_layout = PANVK_D3D12_IMAGE_LAYOUT_LINEAR,
      },
      {
         .name = "2D array image queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {128, 128, 1},
               .mipLevels = 1,
               .arrayLayers = 4,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 64 * 1024,
         .expect_planes = 1,
         .expect_layout = 0,
      },
      {
         .name = "3D image queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_3D,
               .format = VK_FORMAT_R8_UNORM,
               .extent = {64, 64, 64},
               .mipLevels = 7,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 0,
         .expect_planes = 1,
         .expect_layout = 0,
      },
      {
         .name = "cube-compatible image queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {256, 256, 1},
               .mipLevels = 9,
               .arrayLayers = 6,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED,
               .flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 64 * 1024,
         .expect_planes = 1,
         .expect_layout = 0,
      },
      {
         .name = "15-mip image queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R8_UNORM,
               .extent = {16384, 16384, 1},
               .mipLevels = 15,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 0,
         .expect_planes = 1,
         .expect_layout = 0,
      },
      {
         .name = "4-sample image queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {64, 64, 1},
               .mipLevels = 1,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_4_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED |
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 64 * 1024,
         .expect_planes = 1,
         .expect_layout = 0,
      },
      {
         .name = "D24S8 image queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_D24_UNORM_S8_UINT,
               .extent = {256, 256, 1},
               .mipLevels = 1,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED |
                        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 0,
         /* 带模板的深度格式在 v10 拆成深度与模板两个平面。 */
         .expect_planes = 2,
         .expect_layout = 0,
      },
      {
         .name = "linear-mask image queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {256, 256, 1},
               .mipLevels = 1,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY,
         .offset = 0,
         .expect_planes = 1,
         .expect_layout = PANVK_D3D12_IMAGE_LAYOUT_LINEAR,
      },
      {
         .name = "no-AFBC mask image queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {128, 128, 1},
               .mipLevels = 1,
               .arrayLayers = 4,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_NO_AFBC,
         .offset = 64 * 1024,
         .expect_planes = 1,
         .expect_layout = 0,
      },
      {
         .name = "8-sample image queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R8G8B8A8_UNORM,
               .extent = {128, 128, 1},
               .mipLevels = 1,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_8_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = TEX_USAGE_SAMPLED |
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
         .offset = 0,
         .expect_planes = 1,
         .expect_layout = 0,
      },
      {
         /* 采样器反馈图的私有图像（填充尺寸 35×35，按 d3d12_feedback_padded_
          * extent() 的公式：256÷8 的区域数 32，低 4 位清 0 后或上 log2(8)=3，
          * 得 35）：35×35 的 R32G32_UINT、1 级 mip、存储加采样用途，不用 AFBC。
          * PanVK 对这一形状
          * 的查询与建立都成功，停止条件的两条由此核实：不拒绝存储加采样图像，
          * 大小是 PanVK 按填充尺寸算出的图像大小（不是 9800 字节的纹素数）。 */
         .name = "sampler feedback image queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R32G32_UINT,
               .extent = {35, 35, 1},
               .mipLevels = 1,
               .arrayLayers = 1,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                        VK_IMAGE_USAGE_SAMPLED_BIT |
                        VK_IMAGE_USAGE_STORAGE_BIT,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_NO_AFBC,
         .offset = 0,
         .expect_planes = 1,
         .expect_layout = 0,
      },
      {
         /* 100×100、区域 8×8 的 MipRegionUsed（填充尺寸 19×19：解码区域数 13，
          * 低 4 位清 0 后或上 log2(8)=3 小于 13，再加 16 得 19）：19×19、
          * 2 个数组层。 */
         .name = "sampler feedback image 19x19 two layers queried and created",
         .ci =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
               .imageType = VK_IMAGE_TYPE_2D,
               .format = VK_FORMAT_R32G32_UINT,
               .extent = {19, 19, 1},
               .mipLevels = 1,
               .arrayLayers = 2,
               .samples = VK_SAMPLE_COUNT_1_BIT,
               .tiling = VK_IMAGE_TILING_OPTIMAL,
               .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                        VK_IMAGE_USAGE_SAMPLED_BIT |
                        VK_IMAGE_USAGE_STORAGE_BIT,
            },
         .layout_mask = PANVK_D3D12_IMAGE_LAYOUT_MASK_NO_AFBC,
         .offset = 64 * 1024,
         .expect_planes = 1,
         .expect_layout = 0,
      },
   };

   struct tex_image images[ARRAY_SIZE(cases)];
   memset(images, 0, sizeof(images));

   for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
      images[i].name = cases[i].name;
      images[i].image =
         make_image(ldev, &cases[i], &images[i].info);
      if (images[i].image == VK_NULL_HANDLE)
         continue;

      CHECK(images[i].info.layout != PANVK_D3D12_IMAGE_LAYOUT_AFBC ||
               cases[i].layout_mask == PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
            "AFBC only under the all-categories mask");
   }

   /* BC1：假 kmod 设备的 texture_features 全 0，压缩格式判不可建。 */
   {
      VkImageCreateInfo ci = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
         .imageType = VK_IMAGE_TYPE_2D,
         .format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
         .extent = {256, 256, 1},
         .mipLevels = 1,
         .arrayLayers = 1,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = TEX_USAGE_SAMPLED,
      };
      struct panvk_d3d12_image_info info;
      VkImage image = (VkImage)(uintptr_t)0x8;
      uint64_t address = 0x8;

      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, &info) ==
               VK_ERROR_FORMAT_NOT_SUPPORTED,
            "BC1 query is rejected as not supported on this device");
      CHECK(panvk_d3d12_internal_image_create(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, tex_mem, 0,
               &image, &address) == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "BC1 create is rejected as not supported on this device");
      CHECK(image == (VkImage)(uintptr_t)0x8,
            "the rejected BC1 create leaves the image output untouched");
   }

   /* 仅线性掩码的查询失败先发生（前端为 CPU 可见堆另查的那一次）：BC1 走格式
    * 查询失败，4 采样走超出上限（线性 tiling 只回答 1 采样）。其它掩码下真正的
    * 拒绝（BC1 的格式、超出上限的宽度）后发生：两类计数各为 1，即仍写出原因
    * 行。 */
   {
      VkImageCreateInfo ci = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
         .imageType = VK_IMAGE_TYPE_2D,
         .format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
         .extent = {256, 256, 1},
         .mipLevels = 1,
         .arrayLayers = 1,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = TEX_USAGE_SAMPLED,
      };
      struct panvk_d3d12_image_buildable_log_counts counts;
      struct panvk_d3d12_image_info info;

      panvk_d3d12_image_reset_log_for_test();
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY, &info) ==
               VK_ERROR_FORMAT_NOT_SUPPORTED,
            "linear-only BC1 query is not buildable");
      ci.format = VK_FORMAT_R8G8B8A8_UNORM;
      ci.samples = VK_SAMPLE_COUNT_4_BIT;
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY, &info) ==
               VK_ERROR_FORMAT_NOT_SUPPORTED,
            "linear-only 4-sample query is not buildable");
      panvk_d3d12_image_buildable_log_counts_for_test(&counts);
      CHECK(counts.format == 0 && counts.limits == 0 &&
               counts.linear_format == 1 && counts.linear_limits == 1,
            "linear-only failures are counted apart from other masks");

      ci.format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
      ci.samples = VK_SAMPLE_COUNT_1_BIT;
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, &info) ==
               VK_ERROR_FORMAT_NOT_SUPPORTED,
            "BC1 query after the linear-only failures is rejected");
      ci.format = VK_FORMAT_R8G8B8A8_UNORM;
      ci.extent.width = 1u << 20;
      CHECK(panvk_d3d12_internal_image_query(
               ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, &info) ==
               VK_ERROR_FORMAT_NOT_SUPPORTED,
            "over-wide query after the linear-only failures is rejected");
      panvk_d3d12_image_buildable_log_counts_for_test(&counts);
      CHECK(counts.format == 1 && counts.limits == 1,
            "the real rejections after linear-only failures still write "
            "their reason lines");
   }

   /* 子资源：每种建出的图像各核一个起点与一个末尾；二维数组核最后一层，
    * D24S8 核模板平面，三维核最后一级 mip。 */
   for (size_t i = 0; i < ARRAY_SIZE(images); i++) {
      if (images[i].image == VK_NULL_HANDLE)
         continue;

      struct panvk_d3d12_subresource_info first;

      CHECK(panvk_d3d12_internal_image_subresource(
               ldev, images[i].image, 0, 0, 0, &first) == VK_SUCCESS,
            "first subresource of the image is readable");
      CHECK(first.offset == 0,
            "the first subresource starts at the image origin");

      const unsigned last_mip = cases[i].ci.mipLevels - 1;
      const unsigned last_layer = cases[i].ci.arrayLayers - 1;
      check_subresource(ldev, &images[i], 0, last_mip, last_layer,
                        "last subresource of the image is inside the size");
   }

   /* 二维数组的层距：最后一层的偏移是层距乘层数。 */
   if (images[1].image != VK_NULL_HANDLE) {
      struct panvk_d3d12_subresource_info sub;

      CHECK(panvk_d3d12_internal_image_subresource(
               ldev, images[1].image, 0, 0, 3, &sub) == VK_SUCCESS,
            "layer 3 of the 2D array is readable");
      CHECK(sub.array_pitch > 0 && sub.offset == 3 * sub.array_pitch,
            "layer offsets advance by the array pitch");
   }

   /* D24S8 的模板平面：末位平面，子资源落在深度平面之后。 */
   if (images[6].image != VK_NULL_HANDLE) {
      struct panvk_d3d12_subresource_info depth;
      struct panvk_d3d12_subresource_info stencil;

      CHECK(panvk_d3d12_internal_image_subresource(
               ldev, images[6].image, 0, 0, 0, &depth) == VK_SUCCESS,
            "depth plane of D24S8 is readable");
      CHECK(panvk_d3d12_internal_image_subresource(
               ldev, images[6].image, 1, 0, 0, &stencil) == VK_SUCCESS,
            "stencil plane of D24S8 is readable");
      CHECK(stencil.offset >= depth.offset + depth.size,
            "the stencil plane starts after the depth plane");
      /* 模板平面（S8_UINT）的行距、AFBC 头部区间与大小同样经 PanVK 的子资源
       * 布局入口回答；AFBC 时那一入口按逐平面图像的平面 0 取行距。先核这张图像
       * 确实选中 AFBC（查询与建立用同一份建图像信息，修饰符相同），这一例因此
       * 走到 PanVK 子资源布局里"AFBC 且平面号大于 0"的一支。 */
      CHECK(images[6].info.layout == PANVK_D3D12_IMAGE_LAYOUT_AFBC,
            "the D24S8 image is AFBC, so its stencil plane takes the AFBC "
            "plane > 0 branch");
      check_subresource(ldev, &images[6], 1, 0, 0,
                        "stencil plane of D24S8 lies inside the image size");
   }

   /* 查询交回的大小与对齐就是 PanVK 设备级内存要求入口的回答：本侧不另算。
    * 只核全允许掩码的几种（掩码不改建图像信息的 tiling 与 pNext）。 */
   for (size_t i = 0; i < ARRAY_SIZE(images); i++) {
      if (images[i].image == VK_NULL_HANDLE ||
          cases[i].layout_mask != PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL)
         continue;

      const VkDeviceImageMemoryRequirements dev_info = {
         .sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS,
         .pCreateInfo = &cases[i].ci,
      };
      VkMemoryRequirements2 reqs = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
      };

      panvk_GetDeviceImageMemoryRequirements(panvk_device_to_handle(ldev),
                                             &dev_info, &reqs);
      CHECK(reqs.memoryRequirements.size == images[i].info.size &&
               reqs.memoryRequirements.alignment == images[i].info.alignment,
            "query size and alignment equal PanVK's device image memory "
            "requirements");
   }

   /* 参数不合法：子资源入口。 */
   if (images[0].image != VK_NULL_HANDLE) {
      struct panvk_d3d12_subresource_info sub;

      CHECK(panvk_d3d12_internal_image_subresource(
               ldev, VK_NULL_HANDLE, 0, 0, 0, &sub) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "subresource query rejects a null image");
      CHECK(panvk_d3d12_internal_image_subresource(
               ldev, images[0].image, 0, 0, 0, NULL) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "subresource query rejects a null output");
      CHECK(panvk_d3d12_internal_image_subresource(
               ldev, images[0].image, 1, 0, 0, &sub) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "subresource query rejects plane 1 on a single-plane image");
      CHECK(panvk_d3d12_internal_image_subresource(
               ldev, images[0].image, 0, 1, 0, &sub) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "subresource query rejects mip 1 on a single-mip image");
      CHECK(panvk_d3d12_internal_image_subresource(
               ldev, images[0].image, 0, 0, 1, &sub) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "subresource query rejects layer 1 on a single-layer image");
   }
   if (images[2].image != VK_NULL_HANDLE) {
      struct panvk_d3d12_subresource_info sub;

      CHECK(panvk_d3d12_internal_image_subresource(
               ldev, images[2].image, 0, 0, 1, &sub) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "subresource query rejects layer 1 on a 3D image");
   }

   /* 拆完之后建与拆的次数相等。 */
   for (size_t i = 0; i < ARRAY_SIZE(images); i++)
      drop_image(ldev, images[i].image);

   panvk_d3d12_internal_image_destroy(ldev, VK_NULL_HANDLE);
   CHECK(created == destroyed,
         "image create count equals destroy count after teardown");

   panvk_d3d12_internal_memory_free(ldev, tex_mem);
   tex_mem = VK_NULL_HANDLE;
   return failures;
}

