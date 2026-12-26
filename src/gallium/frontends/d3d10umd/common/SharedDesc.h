/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * SharedDesc.h --
 *    D3D 用户态驱动打开 D3D12 用户态驱动建的共享资源时，资源级私有数据
 *    （RKG_SURF_PRIV 头部 56 字节 + D3D12 描述块）里描述块一段的换算与核对
 *    （纯逻辑，PC 单测见 SharedDesc_test.cpp；不依赖 windows.h、D3D DDI 头与
 *    gallium）。
 *
 *    判定次序固定（第一个不合格即返回，不看后面的字段）：
 *      1. 描述块自身的核对（魔数、版本、size、flags、堆与资源与布局各字段的
 *         范围，含 image_size 与 heap_byte_size 放得进打开的分配）；
 *      2～4. D3D11 能不能按描述块打开（kmod/pan_wddm_shared_desc.h 的
 *         pan_wddm_shared_desc_d3d11_check，PanVK 按 D3D11 纹理句柄导入调同一个
 *         函数）：带资源、二维纹理、单采样、单平面，CROSS_API 置位，资源标志不带
 *         深度模板、跨适配器与受保护内容；
 *      5. AFBC 一族且绑定带 UAV 的拒绝：显式修饰符建的 AFBC 资源绑成图像时
 *         UAV 写进影子副本，打开方读的是原 BO；
 *      6. 绑定与杂项标志换算（D3D12 资源标志 → D3D10 DDI 的 BindFlags）。
 *
 *    本头只做换算，不查设备：格式能否翻译由调用方经 FormatTranslate 判；描述块记的
 *    布局（修饰符、行距、层距、总长）能不能按本进程的布局打开，由 gallium 侧的
 *    pan_resource.c 用三个打开方共用的纯函数 pan_wddm_shared_layout_check 核
 *    （src/panfrost/lib/pan_wddm_shared_layout.h）。
 * 文档：D3D-RES-SHR
 */

#ifndef D3D10UMD_SHARED_DESC_H
#define D3D10UMD_SHARED_DESC_H

#include <stddef.h>
#include <stdint.h>

/* 描述块的结构与核对、头部的布局：两个 Windows 前端共用的那一份。相对路径
 * 包含，本头也被只给本目录作包含目录的纯逻辑单测包含（同 AfbcPrimary.h）。 */
#include "../../../../panfrost/lib/kmod/pan_wddm_shared_desc.h"

namespace d3d10umd_shared_desc {

/* 这一段资源级私有数据的来源（判定见 SourceOf）：头部一路是 OpenResource 的现有
 * 路径，描述块一路是 OpenResourceWithSharedDesc。 */
enum Source {
   SOURCE_HEAD = 0,
   SOURCE_DESCRIPTION,
};

/* D3D12 资源标志（D3D12DDI_RESOURCE_FLAG_*）的位值：取共用描述块头的那一份
 * （它按 WDK 28000 的 um/d3d12umddi.h 抄写，D3D12 前端用编译期断言与 DDI 头核
 * 成相同）。换算口径与 D3D12 前端 d3d12_shared_rules.h 的
 * d3d12_shared_bind_flags 同一组。 */
static const unsigned RES_FLAG_RENDER_TARGET = PAN_WDDM_SHARED_RF_RENDER_TARGET;
static const unsigned RES_FLAG_DEPTH_STENCIL = PAN_WDDM_SHARED_RF_DEPTH_STENCIL;
static const unsigned RES_FLAG_CROSS_ADAPTER = PAN_WDDM_SHARED_RF_CROSS_ADAPTER;
static const unsigned RES_FLAG_SIMULTANEOUS_ACCESS =
   PAN_WDDM_SHARED_RF_SIMULTANEOUS_ACCESS;
static const unsigned RES_FLAG_SHADER_RESOURCE =
   PAN_WDDM_SHARED_RF_SHADER_RESOURCE;
static const unsigned RES_FLAG_VIDEO_DECODE_REFERENCE_ONLY =
   PAN_WDDM_SHARED_RF_VIDEO_DECODE_REFERENCE_ONLY;
static const unsigned RES_FLAG_CONTENT_PROTECTION =
   PAN_WDDM_SHARED_RF_CONTENT_PROTECTION;
static const unsigned RES_FLAG_UNORDERED_ACCESS =
   PAN_WDDM_SHARED_RF_UNORDERED_ACCESS;

/* 一个打开的 D3D12 资源共享资源的模板：字段即是 OpenResource 建模板与
 * winsys_handle 要写的值。 */
struct Plan {
   unsigned format;        /* DXGI_FORMAT */
   unsigned width;
   unsigned height;
   unsigned layers;       /* ArraySize */
   unsigned mip_levels;
   unsigned bind_flags;   /* D3D10_DDI_BIND_* */
   unsigned misc_flags;   /* D3D10_DDI_RESOURCE_MISC_* */
   unsigned resource_flags;   /* D3D12 资源标志原值 */
   unsigned layout_class;     /* PAN_WDDM_SHARED_LAYOUT_* */
   uint64_t modifier;
   uint64_t row_pitch;
   uint64_t image_size;
   /* 资源是缓冲时置位：format、layers、mip_levels 与布局字段没有意义，字节数看
    * buffer_byte_size（缓冲没有图像布局，跨 API 位也不置）。 */
   bool buffer;
   uint64_t buffer_byte_size;
};

/* 第一处不合格的字段、原值与英文原因短语。三者总是写满：field 指向本头里的
 * 常量串，reason 是英文短语，调用方直接拼日志。 */
struct Reject {
   const char *field;
   uint64_t value;
   const char *reason;
};

/* 资源级私有数据的来源。priv_size 是运行时交来的 PrivateDriverDataSize。
 *
 * 长度够"头部 + 描述块"且描述块的魔数是 'D12S' 时按描述块判，头部有效与否都一样
 * （头部只给内核核对分配）：PanVK 导出的单级线性图像同时写有效头部与描述块，D3D12
 * 打开方按描述块还原，这里取同一段，两侧还原出同一个资源。
 *
 * 例外是头部有效且标着呈现用途的表面：BindFlags 带 PRESENT、MiscFlags 带
 * DISPLAYABLE_SURFACE，或头部 flags 非 0（立体主表面）。D3D12 建的交换链缓冲属于
 * 这一类，它的呈现属性、立体右眼偏移与 AFBC 主表面的核对只记在头部，描述块不记，
 * 这类表面照旧走头部一路。
 *
 * 其余（56 字节头部的 dwm 共享面与 D3D11 建的资源、长度不够或魔数不是 'D12S'
 * 的）走头部一路。描述块不合格而头部有效时退回头部一路的判定见 SourceOfOpen。 */
inline Source
SourceOf(const void *priv, size_t priv_size)
{
   const unsigned char *bytes = (const unsigned char *)priv;
   const struct pan_wddm_shared_head *head =
      (const struct pan_wddm_shared_head *)priv;
   const struct pan_wddm_shared_desc *desc;

   if (priv == NULL || priv_size < PAN_WDDM_SHARED_PRIV_BYTES)
      return SOURCE_HEAD;
   desc = (const struct pan_wddm_shared_desc *)(bytes +
                                                PAN_WDDM_SHARED_HEAD_BYTES);
   if (desc->magic != PAN_WDDM_SHARED_DESC_MAGIC)
      return SOURCE_HEAD;
   if (head->magic == PAN_WDDM_SHARED_HEAD_MAGIC &&
       (head->flags != 0 ||
        (head->bind_flags & PAN_WDDM_SHARED_BIND_PRESENT) != 0 ||
        (head->misc_flags & PAN_WDDM_SHARED_MISC_DISPLAYABLE_SURFACE) != 0))
      return SOURCE_HEAD;
   return SOURCE_DESCRIPTION;
}

/* 描述块到模板的换算与核对。alloc_size 是打开分配的分配级私有数据
 * （RKG_ALLOC_PRIV2）里记的 Size，堆与图像都要放得进它；拿不到时由调用方按
 * 自己的口径先拒，不在这里传 0 蒙混过去。
 *
 * 成功返回 true 并写 Plan。失败返回 false 并写 Reject（判定次序见文件头）。 */
inline bool
PlanOf(const void *priv, size_t priv_size, uint64_t alloc_size, Plan *plan,
       Reject *reject)
{
   const unsigned char *bytes = (const unsigned char *)priv;
   const struct pan_wddm_shared_desc *desc;
   unsigned resource_flags;
   unsigned mapped;

   reject->field = NULL;
   reject->value = 0;
   reject->reason = NULL;
   if (plan != NULL) {
      plan->buffer = false;
      plan->buffer_byte_size = 0;
   }

   if (priv == NULL || plan == NULL ||
       priv_size < PAN_WDDM_SHARED_PRIV_BYTES) {
      reject->field = "PrivateDriverDataSize";
      reject->value = priv_size;
      reject->reason = "does not hold a description block";
      return false;
   }

   /* 1. 描述块自身按不可信输入逐字段核（pan_wddm_shared_desc.h 的
    * pan_wddm_shared_desc_check）。 */
   desc = (const struct pan_wddm_shared_desc *)(bytes +
                                                PAN_WDDM_SHARED_HEAD_BYTES);   if (!pan_wddm_shared_desc_check(desc,
                                   priv_size - PAN_WDDM_SHARED_HEAD_BYTES,
                                   alloc_size, &reject->field, &reject->value,
                                   &reject->reason))
      return false;

   /* 2～4. 带资源、形状、单采样、单平面、CROSS_API、不带 D3D11 共享不了的资源
    * 标志：纹理与缓冲两条判定，与 PanVK 按 D3D11 纹理句柄导入同一个口径
    * （pan_wddm_shared_desc_d3d11_check 与 _buffer_check）。 */
   if (desc->resource_type == PAN_WDDM_SHARED_RT_BUFFER) {
      if (pan_wddm_shared_desc_d3d11_buffer_check(
             desc, &reject->field, &reject->value, &reject->reason) !=
          PAN_WDDM_SHARED_D3D11_OK)
         return false;
      plan->buffer = true;
      plan->buffer_byte_size = desc->buffer_byte_size;
   } else if (pan_wddm_shared_desc_d3d11_check(desc, &reject->field,
                                               &reject->value,
                                               &reject->reason) !=
              PAN_WDDM_SHARED_D3D11_OK) {
      return false;
   }

   resource_flags = desc->resource_flags;

   /* 5. AFBC 一族且绑定带 UAV：UAV 写进影子副本，打开方读原 BO。按描述块自己记
    * 的布局类别判，不按修饰符的高位——16x16 交错与 AFBC 的厂商号相同，区别在类
    * 别位（DRM_FORMAT_MOD_ARM_TYPE_MISC 与 _AFBC）。 */
   mapped = pan_wddm_shared_desc_bind_flags(desc);

   if (desc->layout_class == PAN_WDDM_SHARED_LAYOUT_AFBC &&
       (mapped & PAN_WDDM_SHARED_BIND_UNORDERED_ACCESS) != 0) {
      reject->field = "modifier";
      reject->value = desc->modifier;
      reject->reason = "an AFBC texture bound for UAV writes into the shadow "
                       "copy the opener does not read";
      return false;
   }

   /* 6. 换算结果。MiscFlags 只写 SHARED：D3D11 一侧的共享资源一律带这一位。 */
   plan->format = desc->format;
   plan->width = desc->width;
   plan->height = desc->height;
   plan->layers = desc->depth_or_array_size;
   plan->mip_levels = desc->mip_levels;
   plan->bind_flags = mapped;
   plan->misc_flags = PAN_WDDM_SHARED_MISC_SHARED;
   plan->resource_flags = resource_flags;
   plan->layout_class = desc->layout_class;
   plan->modifier = desc->modifier;
   plan->row_pitch = desc->row_pitch;
   plan->image_size = desc->image_size;
   return true;
}

/* OpenResource 用的来源判定：先按 SourceOf，再在"描述块一路、头部魔数有效、
 * 取得了打开分配的 Size"时核一次描述块（PlanOf）。描述块不合格时退回头部一路，
 * reject 写描述块第一处不合格（调用方写一行退回的原因）；其余情形 reject 的
 * field 为 NULL。
 *
 * 原因：D3D12 用户态驱动给线性与 AFBC 0x51 的颜色纹理写有效头部，而跨 API 位
 * 另按"布局与共用布局函数逐项相同"判，两者可以一个成立一个不成立。这类分配在
 * 描述块优先之前按头部打开；描述块不合格时仍按头部打开，不因来源次序改变而
 * 变成拒绝。头部魔数无效、或无法获得分配 Size 时照旧按描述块一路，由那一路写
 * 拒绝原因。 */
inline Source
SourceOfOpen(const void *priv, size_t priv_size, bool have_alloc_size,
             uint64_t alloc_size, Reject *reject)
{
   const struct pan_wddm_shared_head *head =
      (const struct pan_wddm_shared_head *)priv;
   Plan plan;

   reject->field = NULL;
   reject->value = 0;
   reject->reason = NULL;
   if (SourceOf(priv, priv_size) != SOURCE_DESCRIPTION)
      return SOURCE_HEAD;
   if (!have_alloc_size || head->magic != PAN_WDDM_SHARED_HEAD_MAGIC)
      return SOURCE_DESCRIPTION;
   if (PlanOf(priv, priv_size, alloc_size, &plan, reject))
      return SOURCE_DESCRIPTION;
   return SOURCE_HEAD;
}

/* ------------------------------------------------------------------------
 * 同进程共享分配句柄的引用与归属（D3D-RES-SHR 的 A6.1）
 *
 * 打开自己建的共享资源时，运行时可能回同一个 KMT 分配句柄。kmod 按分配句柄去重、
 * 以首次的归属为准（pan_wddm_bo.c 的 pan_kmod_bo_import_wddm）：这个句柄已经被本进程
 * 以自有导入过，打开方那次导入命中同一块 BO 并加引用，归属仍是自有、销毁句柄仍是
 * 创建方的 hRTResource。创建方先销毁时，最后一次放落在打开方手上，会拿已被运行时
 * 回收的 hRTResource 发 Deallocate2。
 *
 * 前端按分配句柄记一份引用（下面这一小组纯逻辑），两个决定：
 *   OwnOfOpen     打开时这个句柄是不是本进程建的（自有分配）；
 *   OwnReleaseOf  销毁时这一次引用的放怎么落（按 hRTResource 销毁 / 放弃归属 / 只
 *                 放引用）。
 *
 * 建、开、毁三处各调一次登记 / 判定；表定长、无分配，满了按"没登记过"处理（只
 * 少认出一次自有，不会把别的进程的分配当自有）。与 SharedSync.h 的纯逻辑同款：
 * 不依赖 windows.h、D3D DDI 头与 gallium，PC 单测在 SharedDesc_test.cpp。
 * ------------------------------------------------------------------------ */

/* 表里的槽数。本进程同时活着的共享分配句柄数：投屏宿主几份暂存资源、IddCx 交出的
 * 几帧、应用自己的几份共享纹理，实测远小于这个数。 */
static const unsigned OWN_HANDLE_SLOTS = 32;

/* 打开时的归属判定 */
enum OwnOpen {
   /* 本进程没建过这个分配（另一台进程建的，或非共享路径）：按打开方借来导入 */
   OWN_OPEN_FOREIGN = 0,
   /* 这个分配是本进程建的：识别为自有，不再按"别人的分配"打开 */
   OWN_OPEN_SELF,
};

/* 销毁时这一次引用怎么放 */
enum OwnRelease {
   /* 创建方、本进程对这份分配再没有别的引用：按 hRTResource 发 Deallocate2（现状） */
   OWN_RELEASE_OWNED = 0,
   /* 创建方，但本进程还有打开来的别名活着：最后一次放会落在它手上，不能再用即将
    * 回收的 hRTResource 销毁 → 放弃归属（改为借来），之后最后一次放只 Unlock2 */
   OWN_RELEASE_DISOWN,
   /* 打开来的别名：只放引用（Unlock2），分配与 GPU 地址归运行时与创建方 */
   OWN_RELEASE_BORROWED,
};

struct OwnHandle {
   unsigned handle;   /* D3DKMT 分配句柄；0 = 空槽 */
   unsigned refs;     /* 本进程活着的资源对这个句柄的引用数 */
   unsigned creators; /* 其中创建方（自有导入）的个数 */
};

struct OwnHandles {
   struct OwnHandle slot[OWN_HANDLE_SLOTS];
   unsigned overflow;   /* 表满没登记上的次数（诊断） */
};

/* 登记一次引用：creator = 创建方（自有导入），否则打开来的。句柄 0 不登记。
 * 回 false = 表满（或句柄 0），这一次引用没记上。 */
inline bool
OwnRefAdd(OwnHandles *t, unsigned handle, bool creator)
{
   struct OwnHandle *free_slot = NULL;

   if (handle == 0)
      return false;

   for (unsigned i = 0; i < OWN_HANDLE_SLOTS; ++i) {
      if (t->slot[i].handle == handle) {
         t->slot[i].refs++;
         if (creator)
            t->slot[i].creators++;
         return true;
      }
      if (t->slot[i].handle == 0 && free_slot == NULL)
         free_slot = &t->slot[i];
   }

   if (free_slot == NULL) {
      t->overflow++;
      return false;
   }

   free_slot->handle = handle;
   free_slot->refs = 1;
   free_slot->creators = creator ? 1 : 0;
   return true;
}

/* 放一次引用（销毁资源时，放在 kmod 的引用之后调）。回 false = 表里没有这个句柄
 * 或引用数已经是 0（没登记上、或已经放完了），不改表。 */
inline bool
OwnRefDrop(OwnHandles *t, unsigned handle, bool creator)
{
   if (handle == 0)
      return false;

   for (unsigned i = 0; i < OWN_HANDLE_SLOTS; ++i) {
      if (t->slot[i].handle != handle)
         continue;

      if (t->slot[i].refs == 0)
         return false;

      t->slot[i].refs--;
      if (creator && t->slot[i].creators > 0)
         t->slot[i].creators--;
      if (t->slot[i].refs == 0)
         t->slot[i] = OwnHandle();
      return true;
   }

   return false;
}

/* 打开时：这个分配句柄是不是本进程建的 */
inline enum OwnOpen
OwnOfOpen(const OwnHandles *t, unsigned handle)
{
   if (handle == 0)
      return OWN_OPEN_FOREIGN;

   for (unsigned i = 0; i < OWN_HANDLE_SLOTS; ++i) {
      if (t->slot[i].handle == handle && t->slot[i].creators > 0)
         return OWN_OPEN_SELF;
   }

   return OWN_OPEN_FOREIGN;
}

/* 销毁时：这一次引用的放怎么落。在 OwnRefDrop 之前调。 */
inline enum OwnRelease
OwnReleaseOf(const OwnHandles *t, unsigned handle, bool creator)
{
   unsigned remaining = 0;
   bool recorded = false;

   for (unsigned i = 0; i < OWN_HANDLE_SLOTS && handle != 0; ++i) {
      if (t->slot[i].handle != handle)
         continue;
      recorded = true;
      remaining = t->slot[i].refs > 0 ? t->slot[i].refs - 1 : 0;
      break;
   }

   if (!creator) {
      /* 打开来的：本进程还有别的引用也好、是最后一次也好，都不发 Deallocate2 */
      (void)recorded;
      return OWN_RELEASE_BORROWED;
   }

   /* 创建方：本进程还有别处引用同一份分配（打开来的别名）时，最后一次放不在
    * 这一次，hRTResource 在这之后就被运行时回收 → 放弃归属 */
   if (recorded && remaining > 0)
      return OWN_RELEASE_DISOWN;

   return OWN_RELEASE_OWNED;
}

} /* namespace d3d10umd_shared_desc */

#endif /* D3D10UMD_SHARED_DESC_H */
