/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_resource.c 里文件作用域的 _WIN32 代码与收成一行调用的钩子。第一期：共享线性布局、
 * 导入辅助与拒绝日志、属主 / RT / 可显示标记、AFBC 主表面；第二期（W3-10）：平铺资源的
 * GPU VA 段（panfrost_resource_create_gpu_va 一组）、映射等待的读数与读回分段等待，以及
 * panfrost_resource_from_handle、panfrost_ptr_map 两个函数体内的 8 个钩子（一个钩子一个
 * 函数，在文件末尾）。资源级让出与收回在 pan_resource_wddm_offer.c；这两个函数之外的
 * 函数体内钩子仍在 pan_resource.c 的 _WIN32 里。
 *
 * 本文件只由 meson 在 with_panthor_win 档编入（本目录 meson.build），所以不写平台
 * 条件。代码从 pan_resource.c 原样搬来，只去掉了三个导入辅助（第一期）与
 * panfrost_map_wait_sink、panfrost_map_wait_note_fill（第二期）的 static：pan_resource.c
 * 的钩子跨文件用它们，原型在 pan_resource_wddm.h。钩子正文只按机械规则改写了按指针传的
 * 宿主局部、状态结构 struct panfrost_from_handle_wddm 的成员与出口（返回 true = 宿主照
 * 原出口走）。搬来的代码与钩子调的 pan_resource.c 上游 static 经下面的别名宏换成
 * pan_resource.c 末尾的 _shim 垫片（上游函数不去 static、不改名）。include 段照抄
 * pan_resource.c，让搬来的代码与原处的编译上下文（宏与内联函数）相同。
 */
// 文档：D3D-RES-SHR、D3D-PRES-AFBC、D11-OPT-TGVA、D3D-GAL-FLUSH

#include <errno.h>
#include <fcntl.h>
#include <xf86drm.h>
#include "drm-uapi/drm_fourcc.h"
#include "nir/pipe_nir.h"
#include "nir_builder.h"

#include "frontend/winsys_handle.h"
#include "util/format/u_format.h"
#include "util/u_debug_image.h"
#include "util/u_drm.h"
#include "util/u_gen_mipmap.h"
#include "util/u_memory.h"
#include "util/u_resource.h"
#include "util/u_surface.h"
#include "util/u_transfer.h"
#include "util/u_transfer_helper.h"
#include "util/u_string.h"
#include "util/perf/cpu_trace.h"
#include "util/ralloc.h"
#include "util/simple_mtx.h"
#include "util/streaming-load-memcpy.h"

#include "decode.h"
#include "pan_afbc.h"
#include "pan_afrc.h"
#include "pan_bo.h"
#include "pan_clear_layers.h"
#include "pan_compiler.h"
#include "pan_context.h"
#include "pan_resource.h"
#include "pan_resource_access.h"
#include "pan_resource_ext_mem_win32.h"
#include "pan_resource_layout.h"
#include "pan_resource_map_fail.h"
#include "pan_screen.h"
#include "pan_tiling.h"
#include "pan_util.h"
/* 分配日志的属主与重命名位（WDDM 分配句柄 = BO 的 handle） */
#include "lib/kmod/pan_wddm_kmod.h"
/* 按 NT 句柄打开共享资源拿回的核对过的表面描述 */
#include "lib/kmod/pan_wddm_shared_import.h"
/* 两个前端共用的 WDDM 共享布局函数（打开 D3D12 建的资源时按它重算，与
 * 创建方同一份）。 */
#include "lib/pan_wddm_shared_layout.h"
/* panfrost_wait_context_fence 的无限超时取 OS_TIMEOUT_INFINITE */
#include "util/os_time.h"
#include "pan_resource_wddm.h"

/* 上游 static 的垫片：搬来的代码照写原名，由这几个别名换成 pan_resource.c 末尾的 _shim */
#define panfrost_resource_init_image panfrost_resource_init_image_shim
#define panfrost_resource_destroy panfrost_resource_destroy_shim
#define panfrost_resource_new_label panfrost_resource_new_label_shim
#define panfrost_resource_setup panfrost_resource_setup_shim
#define panfrost_resource_import_bo panfrost_resource_import_bo_shim

/* D3D 用户态驱动建共享线性纹理时的布局（d3d10umd 的 CreateSharedResource 调，单
 * mip 与多 mip 都经这里）。
 *
 * 单 mip、单层：第 0 级行距 = 一行块的字节数按 row_pitch_align 向上取整，行数是
 * 块行数（pan_resource_layout.h 的 pan_wddm_shared_linear_pitch），再以这个行距作
 * 显式布局（wsi_row_pitch_B）交 pan_image_layout_init 核对，总大小取它给出的数据
 * 大小（行距 × 块行数）。这是可扫描的一档：内核显示路径要求扫描缓冲的行距是
 * 256 字节的倍数（driver/dispout_calc.c 的 RkgDispCalcPrimaryPitch），对齐值由
 * 调用方给。打开方（panfrost_resource_from_handle）按私有数据里的行距走显式布局，
 * pan_mod.c 对块压缩格式按块行解释行距。
 *
 * 多 mip 或多层：隐式路线，pan_image_layout_init 不给显式约束（显式布局只收单级
 * 单层，pan_layout.c）：逐级累加各 mip 的 offset/stride，array_stride 按 64 B 取整
 * 乘层数，总大小再按 4096 取整；row_pitch_align 不参与（内核的 RkgSurfValidate 只
 * 描述单级单层的表面，这类分配不会被扫描）。这段只看 arch、format、modifier 与
 * 尺寸，不查硬件状态，同一份驱动在两个进程对同一模板算出的布局逐字节相同，打开方
 * （WDDM 模板路线）按同一模板重算后核"总大小不超过分配大小"，不信任私有数据里的
 * 行距。
 *
 * screen 只用来取 arch，调用点在共享分流之后（panfrost 屏）。mip 上限
 * MAX_MIP_LEVELS 作为最后的处理：d3d10umd 侧的形状判定（SharedAllocShapeOk）收 15 级。
 * 返回 false 时 *out_* 不写；单 mip 时 row_pitch_align 为 0 也返回 false。
 * 声明在 pan_wddm_frontend.h（前端与本文件共用一份）。 */
bool
panfrost_wddm_shared_linear_layout(struct pipe_screen *pscreen,
                                   enum pipe_format format, unsigned width,
                                   unsigned height, unsigned last_level,
                                   unsigned array_size,
                                   uint32_t row_pitch_align,
                                   uint32_t *out_row_stride0,
                                   uint64_t *out_size)
{
   struct panfrost_device *dev = pan_device(pscreen);
   struct pan_image_layout_constraints explicit_layout = { 0 };
   const bool single = last_level == 0 && array_size == 1;

   if (last_level + 1 > MAX_MIP_LEVELS)
      return false;

   if (single) {
      uint64_t unused_size;

      if (!pan_wddm_shared_linear_pitch(
             util_format_get_stride(format, width),
             util_format_get_nblocksy(format, height), row_pitch_align,
             &explicit_layout.wsi_row_pitch_B, &unused_size))
         return false;
   }

   struct pan_image_plane plane;
   struct pan_image img = {
      .props = {
         .modifier = DRM_FORMAT_MOD_LINEAR,
         .format = format,
         .extent_px = { .width = width, .height = height, .depth = 1 },
         .nr_samples = 1,
         .dim = MALI_TEXTURE_DIMENSION_2D,
         .nr_slices = last_level + 1,
         .array_size = array_size,
      },
      .mod_handler = pan_mod_get_handler(dev->arch, DRM_FORMAT_MOD_LINEAR),
   };
   img.planes[0] = &plane;

   if (!pan_image_layout_init(dev->arch, &img, 0,
                              single ? &explicit_layout : NULL))
      return false;

   *out_row_stride0 = plane.layout.slices[0].tiled_or_linear.row_stride_B;
   *out_size = plane.layout.data_size_B;
   return true;
}

/* winsys_handle.type == WINSYS_HANDLE_TYPE_WDDM_ALLOCATION 的导入（d3d10umd 共享
 * 资源：创建方自有 + 打开方借来，都走这里）。size 与归属经 winsys_handle 带下来
 * （回调传输没有查分配大小的入口）。模板带 PIPE_RESOURCE_FLAG_UNMAPPABLE 时这块
 * 分配 CPU 映射不了（前端从分配的私有数据得知），BO 置 NO_MMAP，映射经暂存资源。
 * scanout_only 由打开方按分配的私有数据判定：只能放在扫描段的分配进驻留管理时
 * 固定取 1 s 宽限期，与 NO_MMAP 分开带下来。 */
int
panfrost_resource_import_bo_wddm(struct panfrost_resource *rsc,
                                 struct panfrost_device *dev,
                                 const struct winsys_handle *whandle)
{
   if (!rsc)
      return -1;

   rsc->owns_label = false;

   rsc->bo = panfrost_bo_import_wddm(
      dev, (uint32_t)(uintptr_t)whandle->handle, whandle->size,
      whandle->wddm_owned != 0, whandle->wddm_hrt_resource,
      (rsc->base.flags & PIPE_RESOURCE_FLAG_UNMAPPABLE) != 0,
      whandle->wddm_scanout_only != 0);
   if (!rsc->bo)
      return -1;

   return 0;
}

/* WINSYS_HANDLE_TYPE_WIN32_HANDLE 的导入——按 NT 句柄打开共享分配。两种来源共用
 * 这一条：D3D11 建的共享纹理带表面描述（RKG_SURF_PRIV），建缓冲或线性二维纹理；
 * GL 互操作导出的分配没有表面描述（PanVK 导出），按句柄给出的布局导入。
 * 回来的 BO 不拥有底层分配：最后一次放只关本进程这次打开得到的句柄，对方的分配
 * 归建侧（与 Vulkan 驱动导入交换链纹理相同）。import 回填打开结果，调用方按
 * head_valid 分路。 */
int
panfrost_resource_import_bo_shared_nt(struct panfrost_resource *rsc,
                                      struct panfrost_device *dev,
                                      const struct winsys_handle *whandle,
                                      struct pan_wddm_shared_import *import)
{
   if (!rsc)
      return -1;

   rsc->owns_label = false;

   rsc->bo = panfrost_bo_import_shared_nt(
      dev, whandle->handle, import,
      (rsc->base.flags & PIPE_RESOURCE_FLAG_UNMAPPABLE) != 0);
   if (!rsc->bo)
      return -1;

   return 0;
}

/* WINSYS_HANDLE_TYPE_SHARED 的导入——按 32 位全局共享句柄打开 D3D 用户态驱动
 * 建的共享分配（D3D10 的 MISC_SHARED 与 D3D9Ex 的 pSharedHandle 都是这一种）。
 *
 * 步骤与 NT 句柄一路相同：kmod 用 QueryResourceInfo + OpenResource2 打开、核对两
 * 级私有数据，回来的 BO 不拥有底层分配，最后一次放只关本进程这次打开的资源句柄。
 *
 * kmod 的入口交回的是 kmod 层的 BO（按分配句柄登记在句柄表里），gallium 层的 BO
 * 要经 panfrost_bo_import_wddm 建立。同一份分配已导入过时（同一 NV12 表面的第二个
 * 平面），kmod 的打开发现句柄表命中，立即关掉这次多余打开、复用同一块 BO；
 * gallium 层按句柄去重，所以两个平面资源引用同一块 BO，引用计数由 BO 自己管。
 * 这次调用从 kmod 拿到的引用在挂上 gallium 之后放掉，与 NT 句柄一路相同。 */
int
panfrost_resource_import_bo_shared_global(struct panfrost_resource *rsc,
                                          struct panfrost_device *dev,
                                          const struct winsys_handle *whandle,
                                          struct pan_wddm_shared_surf *surf)
{
   struct pan_kmod_bo *kmod_bo;
   uint32_t h_allocation;

   if (!rsc)
      return -1;

   rsc->owns_label = false;

   kmod_bo = pan_wddm_kmod_bo_import_shared_global_handle(
      dev->kmod.dev, (uint32_t)(uintptr_t)whandle->handle, surf);
   if (!kmod_bo)
      return -1;

   h_allocation = pan_kmod_bo_handle(kmod_bo);
   rsc->bo = panfrost_bo_import_wddm(
      dev, h_allocation, surf->size, false, NULL,
      (rsc->base.flags & PIPE_RESOURCE_FLAG_UNMAPPABLE) != 0, false);
   /* 挂上 gallium 之后放掉这次打开拿到的引用；失败时也同样放掉 */
   pan_kmod_bo_put(kmod_bo);
   if (!rsc->bo)
      return -1;

   return 0;
}

/* 导入被拒时的原因行。写对象、句柄类型与句柄值、平面号、格式、模板的目标与格式、
 * 宽高、描述的行距、句柄给出的行距、偏移与修饰符、描述的修饰符、要的字节数与
 * 分配字节数；同一个原因第一次写全，之后只计数（每 1000 次补一行计数），避免
 * 重复行占满日志。 */
void
pan_resource_ext_mem_win32_log_reject(
   const struct pan_resource_ext_mem_win32_reject *reject)
{
   static simple_mtx_t lock = SIMPLE_MTX_INITIALIZER;
   static unsigned counts[PAN_RESOURCE_EXT_MEM_WIN32_STATUS_COUNT];
   const unsigned reason = (unsigned)reject->status;
   unsigned count;

   if (reason >= ARRAY_SIZE(counts))
      return;

   simple_mtx_lock(&lock);
   count = ++counts[reason];
   simple_mtx_unlock(&lock);

   if (count == 1) {
      mesa_loge("panfrost: shared handle import refused, object=%s "
                "handle_type=%s handle=0x%" PRIx64 " plane=%u dxgi_format=%u "
                "template=%ux%u target=%s format=%s imported=%ux%u "
                "pitch=%u handle_stride=%u handle_offset=%" PRIu64
                " handle_modifier=0x%016" PRIx64 " surface_modifier=0x%016"
                PRIx64 " wanted=%" PRIu64 " shared=%" PRIu64 ": %s",
                reject->object,
                pan_resource_ext_mem_win32_handle_type_name(reject->handle_type),
                reject->handle, reject->plane, reject->dxgi_format,
                reject->width, reject->height,
                pan_resource_ext_mem_win32_target_name(reject->target),
                util_format_name((enum pipe_format)reject->pipe_format),
                reject->imported_width, reject->imported_height, reject->pitch,
                reject->handle_stride, reject->handle_offset,
                reject->handle_modifier, reject->surface_modifier,
                reject->wanted, reject->shared,
                pan_resource_ext_mem_win32_status_name(reject->status));
   } else if ((count % 1000) == 0) {
      mesa_loge("panfrost: shared handle import refused for the same reason "
                "%u times, last object=%s handle_type=%s: %s",
                count, reject->object,
                pan_resource_ext_mem_win32_handle_type_name(reject->handle_type),
                pan_resource_ext_mem_win32_status_name(reject->status));
   }
}

/* 没有表面描述时的原因行。写对象、句柄与修饰符、目标、模板格式与采样数、宽高深、
 * 层数、级数、行距、偏移、要的字节数与分配字节数；同一个原因第一次写全，之后每
 * 1000 次补一行计数（与上面同口径）。 */
void
pan_resource_ext_mem_win32_log_reject_gl(
   const struct pan_resource_ext_mem_win32_gl_reject *reject)
{
   static simple_mtx_t lock = SIMPLE_MTX_INITIALIZER;
   static unsigned counts[PAN_RESOURCE_EXT_MEM_WIN32_STATUS_COUNT];
   const unsigned reason = (unsigned)reject->status;
   unsigned count;

   if (reason >= ARRAY_SIZE(counts))
      return;

   simple_mtx_lock(&lock);
   count = ++counts[reason];
   simple_mtx_unlock(&lock);

   if (count == 1) {
      mesa_loge("panfrost: shared handle layout import refused, object=%s "
                "handle=0x%" PRIx64 " modifier=0x%016" PRIx64
                " target=%s format=%s samples=%u %ux%ux%u array=%u mips=%u "
                "stride=%u offset=%" PRIu64 " wanted=%" PRIu64
                " shared=%" PRIu64 ": %s",
                reject->object, reject->handle, reject->modifier,
                pan_resource_ext_mem_win32_gl_target_name(reject->target),
                util_format_name((enum pipe_format)reject->pipe_format),
                reject->nr_samples, reject->width, reject->height,
                reject->depth, reject->array_size, reject->mip_levels,
                reject->pitch, reject->offset, reject->wanted, reject->shared,
                pan_resource_ext_mem_win32_status_name(reject->status));
   } else if ((count % 1000) == 0) {
      mesa_loge("panfrost: shared handle layout import refused for the same "
                "reason %u times, last object=%s handle=0x%" PRIx64 ": %s",
                count, reject->object, reject->handle,
                pan_resource_ext_mem_win32_status_name(reject->status));
   }
}

/* 头部无效、描述块带 VK_EXPORT 时的原因行。写对象、句柄与句柄类型、模板（目标、
 * 格式、采样数、宽高深、层数、级数）、描述块一侧（格式、宽高、层数、级数、采样数、
 * 布局类别、修饰符、行距、层距、起点、布局总长或缓冲字节数）、分配字节数，以及
 * 描述块核不过时它交回的字段名、原值与原因短语；同一个原因第一次写全，之后每 1000
 * 次补一行计数（与上面两支同口径）。 */
void
pan_resource_ext_mem_win32_log_reject_vk(
   const struct pan_resource_ext_mem_win32_vk_reject *reject)
{
   static simple_mtx_t lock = SIMPLE_MTX_INITIALIZER;
   static unsigned counts[PAN_RESOURCE_EXT_MEM_WIN32_STATUS_COUNT];
   const unsigned reason = (unsigned)reject->status;
   unsigned count;

   if (reason >= ARRAY_SIZE(counts))
      return;

   simple_mtx_lock(&lock);
   count = ++counts[reason];
   simple_mtx_unlock(&lock);

   if (count == 1) {
      mesa_loge("panfrost: shared handle vulkan layout import refused, "
                "object=%s handle_type=%s handle=0x%" PRIx64 " "
                "template=%s %s %ux%ux%u samples=%u array=%u mips=%u "
                "desc=%ux%u layers=%u mips=%u samples=%u dxgi_format=%u "
                "layout_class=%u modifier=0x%016" PRIx64
                " row_pitch=%" PRIu64 " slice_pitch=%" PRIu64
                " offset=%" PRIu64 " wanted=%" PRIu64
                " buffer_byte_size=%" PRIu64 " shared=%" PRIu64
                " desc_field=%s desc_value=%" PRIu64 " desc_reason=%s: %s",
                reject->object,
                pan_resource_ext_mem_win32_handle_type_name(reject->handle_type),
                reject->handle,
                pan_resource_ext_mem_win32_gl_target_name(reject->target),
                util_format_name((enum pipe_format)reject->pipe_format),
                reject->width, reject->height, reject->depth,
                reject->nr_samples, reject->array_size, reject->mip_levels,
                reject->desc_width, reject->desc_height, reject->desc_layers,
                reject->desc_mip_levels, reject->desc_sample_count,
                reject->dxgi_format, reject->layout_class, reject->modifier,
                reject->row_pitch, reject->slice_pitch, reject->offset,
                reject->wanted, reject->buffer_byte_size, reject->shared,
                reject->field != NULL ? reject->field : "none", reject->value,
                reject->reason != NULL ? reject->reason : "none",
                pan_resource_ext_mem_win32_status_name(reject->status));
   } else if ((count % 1000) == 0) {
      mesa_loge("panfrost: shared handle vulkan layout import refused for the "
                "same reason %u times, last object=%s handle=0x%" PRIx64 ": %s",
                count, reject->object, reject->handle,
                pan_resource_ext_mem_win32_status_name(reject->status));
   }
}

/* 设资源属主（分配日志的 hD3DAllocation = D3D 资源的
 * hResource.pDrvPrivate）。属主记在 kmod 的登记记录里，跟着 BO 走：资源换 BO
 * （带丢弃的映射、改修饰符不建影子）时新 BO 靠 pan_wddm_kmod_bo_owner / _set_owner
 * 继承它。前端在建设备、建 / 开 / 毁资源与轮换身份时调；BO 还没建好
 * （rsrc->bo 为空）时什么都不做。 */
void
panfrost_resource_set_owner(struct panfrost_resource *rsrc, uint64_t h_d3d)
{
   if (!rsrc || !rsrc->bo)
      return;

   pan_wddm_kmod_bo_set_owner(rsrc->bo->dev->kmod.dev, rsrc->bo->kmod_bo, h_d3d,
                              false);
}

/* 改资源 BO 销毁时交给 Deallocate2 的运行时资源句柄（D3D10/11 前端轮换交换链
 * 缓冲身份之后调，理由见 pan_wddm_kmod.h 的 pan_wddm_kmod_bo_set_rt_resource）。
 * 同一分配的各个平面别名按句柄去重为同一个 kmod BO，改一次即可。返回 false：
 * BO 还没建好，或 BO 不是带运行时资源句柄的自有导入。 */
bool
panfrost_resource_set_rt_resource(struct panfrost_resource *rsrc,
                                  void *h_rt_resource)
{
   if (!rsrc || !rsrc->bo)
      return false;

   return pan_wddm_kmod_bo_set_rt_resource(rsrc->bo->kmod_bo, h_rt_resource);
}

/* 运行时即将回收 h_rt_resource：仍以它为销毁句柄的自有 BO 改为按句柄表销毁
 * （pan_wddm_kmod.h 的 pan_wddm_kmod_dev_forget_rt_resource）。回改了的块数。 */
unsigned
panfrost_wddm_forget_rt_resource(struct pipe_screen *pscreen, void *h_rt_resource)
{
   if (!pscreen)
      return 0;

   return pan_wddm_kmod_dev_forget_rt_resource(pan_device(pscreen)->kmod.dev,
                                               h_rt_resource);
}

/* 读资源 BO 当前的销毁句柄；BO 还没建好或不是带句柄的自有导入时返回 NULL。 */
void *
panfrost_resource_get_rt_resource(struct panfrost_resource *rsrc)
{
   if (!rsrc || !rsrc->bo)
      return NULL;

   return pan_wddm_kmod_bo_rt_resource(rsrc->bo->kmod_bo);
}

/* 把资源的 BO 标为可显示分配（翻页模型交换链的后备缓冲与主表面）。D3D10/11 前端
 * 建带 MISC_DISPLAYABLE_SURFACE 的资源时调一次；写这块 BO 的批在提交时把分配句柄
 * 填进 WrittenPrimaries（pan_csf_wddm.c 的 csf_collect_written_primaries）。标记在分配
 * 上，运行时轮换资源身份不影响；同一分配的各个平面别名是同一个 kmod BO。BO 还没
 * 建好时不做。 */
void
panfrost_wddm_mark_displayable(struct pipe_resource *pres)
{
   struct panfrost_resource *rsrc = pan_resource(pres);

   if (!rsrc || !rsrc->bo)
      return;

   pan_wddm_kmod_bo_set_displayable(rsrc->bo->kmod_bo);
}

/* AFBC 主表面的 WSI 行距、头长、数据区偏移与总长都由 panfrost 自己
 * 的布局初始化算（arch 从 screen 取，G610 是 v10），前端只取值。修饰符只认
 * 16x16 | YTR | SPARSE 这一种（0x0800000000000051）：panfrost 自选修饰符时
 * 宽高不小于 128 会加 TILED 与 SC，那样的分配不能交给 VOP2 扫描，所以这里
 * 不把修饰符交给它自选。每个拒绝分支给出第一条不满足的条件与取值，调用方
 * 用它写带对象、字段与取值的日志（同一原因只在第一次写出，之后计数）。 */
#define PANFROST_AFBC_PRIMARY_MODIFIER                                          \
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |                  \
                           AFBC_FORMAT_MOD_YTR | AFBC_FORMAT_MOD_SPARSE)

const char *
panfrost_afbc_primary_status_name(enum panfrost_afbc_primary_status status)
{
   switch (status) {
   case PANFROST_AFBC_PRIMARY_OK:
      return "ok";
   case PANFROST_AFBC_PRIMARY_REJECT_SCREEN:
      return "no panfrost screen";
   case PANFROST_AFBC_PRIMARY_REJECT_SIZE:
      return "width or height is zero";
   case PANFROST_AFBC_PRIMARY_REJECT_MODIFIER:
      return "modifier is not 0x0800000000000051";
   case PANFROST_AFBC_PRIMARY_REJECT_FORMAT:
      return "format is not AFBC-capable";
   case PANFROST_AFBC_PRIMARY_REJECT_LAYOUT:
      return "panfrost AFBC layout init failed";
   default:
      return "unknown status";
   }
}

enum panfrost_afbc_primary_status
panfrost_afbc_primary_layout(struct pipe_screen *screen,
                             enum pipe_format format,
                             unsigned width, unsigned height,
                             uint64_t modifier,
                             struct panfrost_afbc_primary_layout *out)
{
   if (!screen || !out)
      return PANFROST_AFBC_PRIMARY_REJECT_SCREEN;
   if (!width || !height)
      return PANFROST_AFBC_PRIMARY_REJECT_SIZE;
   if (modifier != PANFROST_AFBC_PRIMARY_MODIFIER)
      return PANFROST_AFBC_PRIMARY_REJECT_MODIFIER;

   struct panfrost_device *dev = pan_device(screen);
   if (!pan_afbc_supports_format(dev->arch, format))
      return PANFROST_AFBC_PRIMARY_REJECT_FORMAT;

   struct pan_image_plane plane = {0};
   struct pan_image img = {
      .props = {
         .modifier = modifier,
         .format = format,
         .extent_px = { .width = width, .height = height, .depth = 1 },
         .nr_samples = 1,
         .dim = MALI_TEXTURE_DIMENSION_2D,
         .nr_slices = 1,
         .array_size = 1,
      },
      .mod_handler = pan_mod_get_handler(dev->arch, modifier),
   };
   img.planes[0] = &plane;

   if (!img.mod_handler ||
       !pan_image_layout_init(dev->arch, &img, 0, NULL))
      return PANFROST_AFBC_PRIMARY_REJECT_LAYOUT;

   const struct pan_image_slice_layout *slice = &plane.layout.slices[0];
   out->wsi_row_pitch_B = pan_image_get_wsi_row_pitch(&img, 0, 0);
   out->header_size_B = slice->afbc.header.surface_size_B;
   out->body_offset_B = pan_afbc_body_offset(dev->arch, modifier,
                                             out->header_size_B);
   out->total_size_B = slice->size_B;
   return PANFROST_AFBC_PRIMARY_OK;
}

/* 平铺缓冲的身份分配：线性布局，一个 64 KiB 块是一段连续地址，不用
 * row_align_B 与 array_align_B，也不用 AFBC 与 CRC。GPU 地址在建立时预留，
 * 预留长度是线性布局的字节数向上取整到 64 KiB（等于块数 × 64 KiB），不建
 * CPU 映射。 */
static struct pipe_resource *
panfrost_resource_create_gpu_va_buffer(struct pipe_screen *screen,
                                       const struct pipe_resource *template,
                                       const struct panfrost_gpu_va_layout *layout,
                                       uint64_t *out_va)
{
   struct panfrost_device *dev = pan_device(screen);
   struct panfrost_resource *rsc;
   char *res_label;
   uint64_t bytes, aligned, va = 0;

   (void)layout;
   if (template->width0 == 0) {
      mesa_loge("panfrost: tiled buffer refused, size=0");
      return NULL;
   }

   /* 平铺资源不允许常量缓冲绑定 [参考:
    * D3D11.3 功能规范
    * 5.9.2.3 "Supported Bind Flags ... (not _CONSTANT_BUFFER ...)"]。推送常量要从
    * 常量缓冲的 CPU 映射取字，这种缓冲没有 CPU 映射（pan_push_const.h）。 */
   if (template->bind & PIPE_BIND_CONSTANT_BUFFER) {
      mesa_loge("panfrost: tiled buffer refused, bind=0x%x includes "
                "PIPE_BIND_CONSTANT_BUFFER (%u bytes)",
                template->bind, template->width0);
      return NULL;
   }

   rsc = CALLOC_STRUCT(panfrost_resource);
   if (!rsc)
      return NULL;

   rsc->base = *template;
   rsc->base.screen = screen;
   pipe_reference_init(&rsc->base.reference, 1);
   util_range_init(&rsc->valid_buffer_range);

   /* 线性布局：缓冲没有 U 形交错与数组步长，panfrost 按 width0 给出
    * row_stride 与 data_size_B，最后按 64 KiB 对齐成预留段长。 */
   panfrost_resource_setup(screen, rsc, DRM_FORMAT_MOD_LINEAR,
                           template->format, 0);

   bytes = rsc->plane.layout.data_size_B;
   aligned = ALIGN_POT(bytes, 65536);

   res_label = panfrost_resource_new_label(rsc, DRM_FORMAT_MOD_LINEAR, NULL);
   rsc->gpu_va_bo = panfrost_bo_create_gpu_va(dev, aligned, PAN_BO_INVISIBLE,
                                              res_label, &va);
   if (!rsc->gpu_va_bo) {
      free(res_label);
      panfrost_resource_destroy(screen, &rsc->base);
      return NULL;
   }

   rsc->gpu_va = va;
   rsc->gpu_va_only = true;
   rsc->owns_label = true;
   rsc->modifier = DRM_FORMAT_MOD_LINEAR;
   rsc->modifier_constant = true;
   rsc->base.compression_rate = PIPE_COMPRESSION_FIXED_RATE_NONE;
   rsc->constant_stencil = true;
   rsc->plane.base = va;

   /* 块在 GPU 地址上的位置由后续的页表更新路径写，这里不映射 */

   panfrost_resource_set_damage_region(screen, &rsc->base, 0, NULL);

   *out_va = va;
   return &rsc->base;
}

/* 平铺资源的身份分配：固定 U 形交错、row_align_B = 4096、数组步长 64 KiB
 * 对齐，不用 AFBC 与 CRC；GPU 地址在建立时预留，预留长度取本入口排出的布局
 * 字节数向上取整到 64 KiB，不建 CPU 映射。见 pan_resource.h 的声明注与
 * tiled-objects/design.md。 */
struct pipe_resource *
panfrost_resource_create_gpu_va(struct pipe_screen *screen,
                                const struct pipe_resource *template,
                                const struct panfrost_gpu_va_layout *layout,
                                uint64_t *out_va)
{
   struct panfrost_device *dev = pan_device(screen);
   struct panfrost_resource *rsc;
   struct pan_image_props iprops;
   struct pan_image_layout_constraints constraints;
   enum mali_texture_dimension dim;
   char *res_label;
   uint64_t bytes, aligned, va = 0;
   enum pipe_format format;

   if (!out_va) {
      mesa_loge("panfrost: tiled resource refused (out_va=NULL, %ux%u %s)",
                template ? template->width0 : 0,
                template ? template->height0 : 0,
                template ? util_format_short_name(template->format) : "?");
      return NULL;
   }
   *out_va = 0;

   if (!template || !layout) {
      mesa_loge("panfrost: tiled resource refused (template=%p layout=%p)",
                (const void *)template, (const void *)layout);
      return NULL;
   }

   /* 平铺缓冲走线性布局，没有 U 形交错与数组步长。 */
   if (template->target == PIPE_BUFFER)
      return panfrost_resource_create_gpu_va_buffer(screen, template, layout,
                                                    out_va);

   /* 固定布局的三项由前端按 TileLayout.h 给；不是这一组就不属于平铺资源 */
   if (layout->row_align_B != 4096 || layout->array_align_B != 65536) {
      mesa_loge("panfrost: tiled resource refused, row_align_B=%u "
                "array_align_B=%u (expected 4096 and 65536)",
                layout->row_align_B, layout->array_align_B);
      return NULL;
   }

   /* Tier 1 只有 Texture2D[Array]（含立方），1 与 4 个采样 */
   dim = panfrost_translate_texture_dimension(template->target);
   if ((dim != MALI_TEXTURE_DIMENSION_2D && dim != MALI_TEXTURE_DIMENSION_CUBE) ||
       template->depth0 != 1) {
      mesa_loge("panfrost: tiled resource refused, target=%u dim=%u depth0=%u "
                "(only 2D textures, arrays and cubes are supported)",
                (unsigned)template->target, (unsigned)dim, template->depth0);
      return NULL;
   }
   if (template->nr_samples != 1 && template->nr_samples != 4) {
      mesa_loge("panfrost: tiled resource refused, samples=%u (Tier 1 allows "
                "1 or 4)", template->nr_samples);
      return NULL;
   }
   if (template->bind & PAN_BIND_SHARED_MASK) {
      mesa_loge("panfrost: tiled resource refused, bind=0x%x includes a shared "
                "or scanout bit", template->bind);
      return NULL;
   }

   format = template->format;
   if (util_format_has_stencil(util_format_description(format)) ||
       util_format_is_yuv(format) || util_format_get_blocksize(format) == 12) {
      mesa_loge("panfrost: tiled resource refused, format=%s (Tier 1 excludes "
                "stencil, video and 96-bit formats)",
                util_format_short_name(format));
      return NULL;
   }

   rsc = CALLOC_STRUCT(panfrost_resource);
   if (!rsc)
      return NULL;

   rsc->base = *template;
   rsc->base.screen = screen;
   pipe_reference_init(&rsc->base.reference, 1);
   util_range_init(&rsc->valid_buffer_range);

   /* 固定布局：U 形交错、不用 CRC，数组步长按 64 KiB */
   iprops = (struct pan_image_props){
      .modifier = DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED,
      .format = format,
      .dim = dim,
      .extent_px = {
         .width = template->width0,
         .height = template->height0,
         .depth = 1,
      },
      .array_size = template->array_size,
      .nr_samples = MAX2(template->nr_samples, 1),
      .nr_slices = template->last_level + 1,
      .crc = false,
   };
   constraints = (struct pan_image_layout_constraints){
      .array_align_B = layout->array_align_B,
      .u_tiled.row_align_B = layout->row_align_B,
   };

   if (!panfrost_resource_init_image(screen, rsc, &iprops, 0, &constraints)) {
      mesa_loge("panfrost: tiled resource refused, panfrost layout rejected "
                "%ux%u %s array_size=%u mip_count=%u samples=%u",
                template->width0, template->height0,
                util_format_short_name(format), template->array_size,
                template->last_level, template->nr_samples);
      panfrost_resource_destroy(screen, &rsc->base);
      return NULL;
   }

   bytes = rsc->plane.layout.data_size_B;
   aligned = ALIGN_POT(bytes, 65536);

   /* 前端按 panfrost 给出的每级偏移、行距与层距把块拆成地址段，前提是各级逐级
    * 相接、行距按 row_align_B 对齐、层距按 array_align_B 对齐（pan_resource_layout.h）。
    * 逐级核对，不只核总字节数：不符时块会落到错误的地址上而建立时不报错。 */
   {
      struct pan_resource_level_layout levels[MAX_MIP_LEVELS];
      uint32_t tile_rows[MAX_MIP_LEVELS];
      const unsigned tile_h_el = pan_u_interleaved_tile_size_el(format).height;
      unsigned bad_level = 0;

      for (unsigned l = 0; l < iprops.nr_slices; l++) {
         levels[l] = panfrost_resource_level_layout(rsc, 0, l);
         tile_rows[l] = DIV_ROUND_UP(
            util_format_get_nblocksy(format, u_minify(template->height0, l)),
            tile_h_el);
      }

      enum pan_gpu_va_layout_status st = pan_gpu_va_layout_check(
         levels, tile_rows, iprops.nr_slices, iprops.nr_samples,
         rsc->plane.layout.array_stride_B, template->array_size,
         layout->row_align_B, layout->array_align_B, aligned, &bad_level);

      if (st != PAN_GPU_VA_LAYOUT_OK) {
         const unsigned l = MIN2(bad_level, iprops.nr_slices - 1);

         mesa_loge("panfrost: tiled resource refused, panfrost layout does not "
                   "match the tile addressing (%s) at %s %u: offset=%" PRIu64
                   " size=%" PRIu64 " row_stride=%u surface_stride=%" PRIu64
                   " tile_rows=%u array_stride=%" PRIu64 " reserved=%" PRIu64
                   " (%ux%u %s array_size=%u mip_count=%u samples=%u)",
                   pan_gpu_va_layout_status_name(st),
                   bad_level < iprops.nr_slices ? "mip" : "after mip", l,
                   levels[l].offset_B, levels[l].size_B, levels[l].row_stride_B,
                   levels[l].surface_stride_B, tile_rows[l],
                   (uint64_t)rsc->plane.layout.array_stride_B, aligned,
                   template->width0, template->height0,
                   util_format_short_name(format), template->array_size,
                   iprops.nr_slices, iprops.nr_samples);
         panfrost_resource_destroy(screen, &rsc->base);
         return NULL;
      }
   }

   res_label = panfrost_resource_new_label(rsc, iprops.modifier, NULL);
   rsc->gpu_va_bo = panfrost_bo_create_gpu_va(dev, aligned, PAN_BO_INVISIBLE,
                                              res_label, &va);
   if (!rsc->gpu_va_bo) {
      free(res_label);
      panfrost_resource_destroy(screen, &rsc->base);
      return NULL;
   }

   rsc->gpu_va = va;
   rsc->gpu_va_only = true;
   rsc->owns_label = true;
   rsc->modifier = iprops.modifier;
   rsc->modifier_constant = true;
   rsc->base.compression_rate = PIPE_COMPRESSION_FIXED_RATE_NONE;
   rsc->constant_stencil = true;
   rsc->plane.base = va;

   /* 块在 GPU 地址上的位置由后续的页表更新路径写，这里不映射 */

   panfrost_resource_set_damage_region(screen, &rsc->base, 0, NULL);

   *out_va = va;
   return &rsc->base;
}

bool
panfrost_resource_gpu_va_sample_stride(struct pipe_resource *prsc,
                                       unsigned level, uint64_t *out_stride_B)
{
   struct panfrost_resource *rsrc = pan_resource(prsc);

   if (!rsrc || !out_stride_B || !rsrc->gpu_va_only ||
       prsc->target == PIPE_BUFFER || level >= rsrc->image.props.nr_slices)
      return false;

   *out_stride_B = panfrost_resource_level_layout(rsrc, 0, level).surface_stride_B;
   return true;
}

/* 读回分段等待的日志口：前端（d3d10umd）经 panfrost_set_map_wait_sink 交一个写进
 * 用户态驱动日志的函数（行不含换行）；没交时走 mesa_loge（Windows 上只到 stderr
 * 与调试器，录屏的 capprobe 的 stderr 不进开发板转出的日志）。进程级。 */
void (*panfrost_map_wait_sink)(const char *line);

/* 读数：本上下文已交出的最后一个点与提交栅栏的当前值、bo 的访问记录里没到点的
 * 项（bo 为 NULL 时不读记录）、本上下文里还用着 bo 的未交出批数，以及最近一次
 * 提交排在前面的 GPU 等待（分页栅栏的快照只读值，SEH 包裹，见 pan_wddm_fence.h） */
void
panfrost_map_wait_note_fill(struct panfrost_context *ctx,
                            const struct panfrost_bo *bo,
                            enum pan_map_busy_why why, bool wait_readers,
                            struct pan_map_wait_note *n)
{
   memset(n, 0, sizeof(*n));
   n->why = why;
   if (bo)
      panfrost_bo_sync_pending_note((struct panfrost_bo *)bo, ctx->fence_holder,
                                    wait_readers, n);
   n->ctx_point = ctx->point;
   n->ctx_value = pan_wddm_fence_read(&ctx->fence);
   n->unsubmitted = panfrost_count_batches_using_bo(ctx, bo);
   n->gpu_waits = ctx->last_submit_gpu_waits;
   n->paging_point = ctx->last_submit_paging_point;
   n->paging_value = ctx->last_submit_paging_point
                        ? pan_wddm_fence_read(&ctx->last_submit_paging_fence)
                        : 0;
}

/* 等待表（pan_server_wait.h）的 CPU 等待失败：映射不交出。细节行写剩下的点数、
 * 第一个未到的句柄与点、读到的值，同一原因只写第一次；标准原因行由
 * panfrost_ptr_map_fail 按 PAN_MAP_FAIL_SERVER_WAIT 写（同一原因，只写第一次） */
static void *
panfrost_ptr_map_server_wait_fail(struct panfrost_context *ctx,
                                  struct panfrost_resource *rsrc,
                                  struct pipe_transfer **out_transfer,
                                  unsigned level, const struct pipe_box *box,
                                  int ret)
{
   static uint32_t logged;

   if (p_atomic_inc_return(&logged) == 1) {
      const struct pan_server_wait_table *t = &ctx->server_wait;
      uint64_t value = 0;

      if (t->count != 0 && ctx->server_wait_refs[0]) {
         const struct pipe_fence_handle *e = ctx->server_wait_refs[0];

         value = pan_wddm_fence_read(&e->fence);
      }
      mesa_loge("panfrost: map waits on %u queued semaphore point(s), first "
                "hSyncObject=%u point=%llu value=%llu (ret=%d); map returns "
                "NULL",
                t->count, t->count ? (unsigned)t->entries[0].handle : 0u,
                t->count ? (unsigned long long)t->entries[0].point : 0ull,
                (unsigned long long)value, ret);
   }
   return panfrost_ptr_map_fail(ctx, rsrc, NULL, out_transfer, level, box,
                                PAN_MAP_FAIL_SERVER_WAIT, 0, ret);
}

/* 读回之前的等待。
 *
 * 等写这块 BO 的提交：panfrost_bo_wait 按 BO 的访问记录逐个上下文等（pan_bo_sync.h），
 * 本上下文与别的上下文写过的都在记录里。本上下文记过提交失败时结果不可读：失败
 * 的那一批没有记进访问记录，等待会当场返回而缓冲没有写入，所以直接返回 false，
 * 调用方按映射失败收尾，前端据此把事件报成 CL_OUT_OF_RESOURCES 或设备移除，不读
 * 未写入的缓冲。返回 false 时原因由这里与 panfrost_ptr_map_fail 写。
 *
 * 等待不设上限，按 2 s 分段（pan_map_wait_segmented）：段满接着等，第 1、2、4、
 * 8… 段等满写一行"还在等"（等的 BO、访问记录里没到点的第一项、本上下文已交出的
 * 点与栅栏读数、还用着这块 BO 的未交出批数），写过之后到点再写一行。开发板上录屏
 * 的进程停在一次读映射里 30 s、日志末尾没有任何说明；
 * 有了这几行，看得出停在哪个点、那个点交没交出去、栅栏有没有在走。 */
struct panfrost_readback_wait {
   struct panfrost_context *ctx;
   struct panfrost_resource *rsrc;
   struct panfrost_bo *bo;
};

static bool
panfrost_readback_wait_segment(void *p, uint64_t segment_ns)
{
   struct panfrost_readback_wait *w = p;

   return panfrost_bo_wait(w->bo, (int64_t)segment_ns, false);
}

static uint64_t
panfrost_readback_wait_now(void *p)
{
   (void)p;
   return (uint64_t)os_time_get_nano();
}

static void
panfrost_readback_wait_report(void *p, bool reached, uint32_t segment,
                              uint64_t waited_ns)
{
   struct panfrost_readback_wait *w = p;
   struct pan_map_wait_note n;
   char line[PAN_MAP_WAIT_LINE_MAX];
   void (*sink)(const char *) = p_atomic_read(&panfrost_map_wait_sink);

   panfrost_map_wait_note_fill(w->ctx, w->bo, PAN_MAP_BUSY_SUBMITTED, false, &n);
   pan_map_wait_line(line, sizeof(line), reached, segment,
                     waited_ns / 1000000u, w->rsrc,
                     (uint32_t)panfrost_bo_handle(w->bo),
                     (uint64_t)panfrost_bo_size(w->bo),
                     util_format_short_name(w->rsrc->base.format), &n);
   if (sink)
      sink(line);
   else
      mesa_loge("%s", line);
}

static const struct pan_map_wait_ops panfrost_readback_wait_ops = {
   .wait = panfrost_readback_wait_segment,
   .now_ns = panfrost_readback_wait_now,
   .report = panfrost_readback_wait_report,
};

static bool
panfrost_ptr_map_wait_readback(struct panfrost_context *ctx,
                               struct panfrost_resource *rsrc,
                               struct panfrost_bo *bo)
{
   if (ctx->csf.submit_failed) {
      /* 原因写对象与取值：资源、分配、字节数、本上下文等待点与同一栅栏的当前值 */
      static uint32_t logged;

      if (p_atomic_inc_return(&logged) <= 8)
         mesa_loge("panfrost: resource read-back refused (rsc=%p alloc=0x%x "
                   "size=%zu, context point %llu fence value %llu, submit "
                   "failed: %s); map returns NULL",
                   (void *)rsrc, (unsigned)panfrost_bo_handle(bo),
                   panfrost_bo_size(bo), (unsigned long long)ctx->point,
                   (unsigned long long)pan_wddm_fence_read(&ctx->fence),
                   ctx->csf.last_submit_failure ? ctx->csf.last_submit_failure
                                                : "?");
      return false;
   }

   struct panfrost_readback_wait w = {ctx, rsrc, bo};

   return pan_map_wait_segmented(&panfrost_readback_wait_ops, &w);
}

/* ---- panfrost_resource_from_handle 的钩子（W3-10 第二期） ---- */

/* panfrost_resource_from_handle 的第 3 个钩子（F3）：共享句柄（NT 句柄与全局句柄）打开、按
 * 描述块还原与 GL 一路的判定。返回 true = 宿主照原出口走 */
bool
panfrost_from_handle_wddm_open(struct pipe_screen *pscreen,
                               const struct pipe_resource *templat,
                               struct winsys_handle *whandle,
                               struct panfrost_device *dev,
                               struct panfrost_resource *rsc, uint64_t *mod,
                               uint32_t *wsi_row_pitch, uint64_t *wsi_offset,
                               bool *gl_layout_import, bool *vk_desc_import,
                               struct panfrost_from_handle_wddm *wst)
{
   enum pan_resource_ext_mem_win32_status vk_plan_status =
      PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_DESC;
   /* WINSYS_HANDLE_TYPE_WIN32_HANDLE 是 NT 句柄，WINSYS_HANDLE_TYPE_SHARED 在
    * Windows 上是 32 位全局共享句柄：两者导入 D3D 用户态驱动建的共享分配，建缓冲、
    * 线性二维纹理或 NV12 的一个平面。判定次序：句柄类型 → 句柄非空（NT 句柄与
    * 全局句柄各按自己的位宽判）→ 两种来源都不收的目标（在打开分配之前拒）→
    * 打开分配 → 按打开结果分路。有表面描述的一路在打开之后按目标、级数与层数判
    * （GL 一路收的目标比这里多，所以不能在打开前按描述口径拒），再核句柄与描述
    * 一致、格式、行距与大小；没有表面描述的一路按目标、采样数、级数与层数、
    * 修饰符、格式、行距、布局、偏移与大小判。每步拒绝都写对象、字段与取值。
    *
    * d3d10umd 的源码里没有 WINSYS_HANDLE_TYPE_SHARED 的写法，它传 WDDM 分配句柄
    * （另有一处按 WIN32 句柄传内核资源句柄），所以全局共享句柄这一支对它不可达。 */
   wst->shared_nt = whandle->type == WINSYS_HANDLE_TYPE_WIN32_HANDLE;
   wst->shared_global = whandle->type == WINSYS_HANDLE_TYPE_SHARED;
   struct pan_resource_ext_mem_win32_reject reject = {
      .object = "resource_from_handle",
      .handle = (uint64_t)(uintptr_t)whandle->handle,
      .handle_type = whandle->type,
      .plane = whandle->plane,
      .pipe_format = templat->format,
      .target = templat->target,
      .width = templat->width0,
      .height = templat->height0,
      .handle_stride = whandle->stride,
      .handle_offset = whandle->offset,
      .handle_modifier = whandle->modifier,
   };

   if (wst->shared_nt || wst->shared_global) {
      enum pan_resource_ext_mem_win32_status status =
         pan_resource_ext_mem_win32_check_handle_type(whandle->type);

      if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
         status = wst->shared_nt
                     ? pan_resource_ext_mem_win32_check_handle(
                          (uint64_t)(uintptr_t)whandle->handle)
                     : pan_resource_ext_mem_win32_check_global_handle(
                          (uint64_t)(uintptr_t)whandle->handle);
      }
      /* 两种来源都不收的目标：打开分配之前按"有表面描述"一路的原因拒，不为一条
       * 没有可能导入的请求打开分配。其余目标要等打开回来的 head_valid 决定走哪
       * 一路（GL 互操作导出的分配没有表面描述）。 */
      if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
          pan_resource_ext_mem_win32_check_gl_target(templat->target) !=
             PAN_RESOURCE_EXT_MEM_WIN32_OK) {
         status = pan_resource_ext_mem_win32_check_target(templat->target);
      }

      if (status != PAN_RESOURCE_EXT_MEM_WIN32_OK) {
         reject.status = status;
         pan_resource_ext_mem_win32_log_reject(&reject);
         panfrost_resource_destroy(pscreen, &rsc->base);
         return true;
      }

      /* 有表面描述的一路先按目标、级数与层数判。失败时先不拒：
       * 这块分配可能没有表面描述（GL 一路收二维多级 mip 与数组、三维、立方体），
       * 打开回来的 head_valid 才是分流的依据。 */
      enum pan_resource_ext_mem_win32_status desc_status =
         pan_resource_ext_mem_win32_check_target(templat->target);
      if (desc_status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
         desc_status = pan_resource_ext_mem_win32_check_layers(
            templat->last_level, templat->array_size, templat->nr_samples,
            templat->depth0);
      }

      /* 打开失败时 kmod 侧已写出句柄、哪次调用与返回码，这里不重复 */
      struct pan_wddm_shared_surf global_surf = { 0 };
      struct pan_wddm_shared_import import = { 0 };
      const int ret = wst->shared_nt
                         ? panfrost_resource_import_bo_shared_nt(rsc, dev,
                                                                whandle, &import)
                         : panfrost_resource_import_bo_shared_global(
                              rsc, dev, whandle, &global_surf);
      if (ret) {
         panfrost_resource_destroy(pscreen, &rsc->base);
         return true;
      }

      const struct pan_wddm_shared_surf *surf =
         wst->shared_nt ? &import.surf : &global_surf;
      /* GL 互操作导出的分配没有 RKG_SURF_PRIV（PanVK 导出）；全局共享句柄的
       * 两路都来自 D3D 用户态驱动，一定有表面描述。 */
      const bool has_desc = !wst->shared_nt || import.head_valid;

      if (has_desc) {
         if (desc_status != PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            reject.status = desc_status;
            pan_resource_ext_mem_win32_log_reject(&reject);
            panfrost_resource_destroy(pscreen, &rsc->base);
            return true;
         }

         reject.dxgi_format = surf->format;
         reject.imported_width = surf->width;
         reject.imported_height = surf->height;
         reject.pitch = surf->pitch;
         reject.surface_modifier = surf->modifier;
         reject.shared = surf->size;

         /* 句柄给出的布局要与描述一致：有描述的一路布局以描述为准。调用方不给
          * 这些字段时（外部内存与 D3D11 共享一路传 0）照旧。 */
         status = pan_resource_ext_mem_win32_check_desc_layout(
            whandle->stride, whandle->offset, whandle->modifier, surf->pitch,
            surf->modifier);
         if (status != PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            reject.status = status;
            pan_resource_ext_mem_win32_log_reject(&reject);
            panfrost_resource_destroy(pscreen, &rsc->base);
            return true;
         }

         if (surf->format == PAN_RESOURCE_EXT_MEM_WIN32_DXGI_NV12) {
            /* NV12 按平面导入：一张表面分两次导入（plane 0 亮度、plane 1 色度），
             * 两个资源引用同一块 BO。模板的格式、宽高按该平面核。 */
            uint64_t plane_offset_B = 0;
            uint32_t plane_width = 0;
            uint32_t plane_height = 0;
            uint32_t plane_format = 0;

            status = templat->target == PIPE_TEXTURE_2D
                        ? PAN_RESOURCE_EXT_MEM_WIN32_OK
                        : PAN_RESOURCE_EXT_MEM_WIN32_NV12_TARGET_UNSUPPORTED;
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK)
               status = pan_resource_ext_mem_win32_nv12_plane(
                  surf->width, surf->height, surf->pitch, surf->bind_flags,
                  whandle->plane, &plane_offset_B, &plane_width, &plane_height,
                  &plane_format);
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
               reject.imported_width = plane_width;
               reject.imported_height = plane_height;
               status = pan_resource_ext_mem_win32_check_plane_format(
                  templat->format, plane_format);
            }
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK)
               status = pan_resource_ext_mem_win32_check_extent(
                  templat->width0, templat->height0, plane_width, plane_height);
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
               reject.wanted = pan_resource_ext_mem_win32_nv12_plane_end(
                  surf->height, surf->pitch, surf->bind_flags, whandle->plane);
               status = pan_resource_ext_mem_win32_check_plane_size(
                  reject.wanted, surf->size);
            }
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
               /* 行距照表面的 Pitch，起点写色度平面的偏移：布局从它开始算，
                * 不另开一份 BO */
               (*wsi_row_pitch) = (uint32_t)surf->pitch;
               (*wsi_offset) = plane_offset_B;
               (*mod) = DRM_FORMAT_MOD_LINEAR;
            }
         } else {
            /* 8 种线性格式只有平面 0：plane 非 0 时按拒绝处理，不按半宽半高重算 */
            status =
               pan_resource_ext_mem_win32_check_plane(surf->format, whandle->plane);
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
                templat->target == PIPE_BUFFER) {
               /* 缓冲不看行距与格式：对象大小就是资源的宽度 */
               reject.wanted = templat->width0;
               status = pan_resource_ext_mem_win32_check_size(templat->width0,
                                                              surf->size);
            } else if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
               status = pan_resource_ext_mem_win32_check_texture(
                  surf->format, surf->width, surf->pitch);
               if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK)
                  status = pan_resource_ext_mem_win32_check_extent(
                     templat->width0, templat->height0, surf->width, surf->height);
               if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
                  reject.wanted = (uint64_t)surf->pitch * surf->height;
                  status = pan_resource_ext_mem_win32_check_size(reject.wanted,
                                                                 surf->size);
               }
            }
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
               /* 行距与大小以导入侧核过的描述为准；缓冲让布局按宽度自己算行距 */
               (*wsi_row_pitch) =
                  (templat->target == PIPE_BUFFER) ? 0 : (uint32_t)surf->pitch;
               (*mod) = DRM_FORMAT_MOD_LINEAR;
            }
         }

         if (status != PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            reject.status = status;
            pan_resource_ext_mem_win32_log_reject(&reject);
            panfrost_resource_destroy(pscreen, &rsc->base);
            return true;
         }
      } else if ((vk_plan_status = pan_resource_ext_mem_win32_plan_vk_export(
                     wst->shared_nt ? import.res_priv : NULL,
                     wst->shared_nt ? import.res_priv_size : 0, surf->size,
                     &wst->vk_plan)) != PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_DESC) {
         /* 头部无效、资源级私有数据里带本驱动（PanVK）导出的描述块（flags 带
          * VK_EXPORT）：按描述块还原资源与布局（A6.11）。
          *
          * 次序：描述块算还原计划（纯函数，判定见
          * pan_resource_ext_mem_win32.h 的 plan_vk_export）→ 与模板逐项核（目标、
          * 级数、层数、采样数、宽高、格式块几何）→ 大小 → 按创建方同一份
          * pan_wddm_shared_layout 重算布局、与描述块记的行距、层距、起点与总长
          * 逐值核对（pan_wddm_shared_layout_check，三个打开方共用的那一份）。
          * 描述块在就是这份分配的真实布局来源，任何一处不符都拒绝整次导入，不
          * 退回 GL 一路：退回后按句柄给的行距重算会读错布局。
          *
          * 描述块记的修饰符真的用上（线性、16x16 交错、AFBC 0x51），不再一律
          * 写成 DRM_FORMAT_MOD_LINEAR；表外的类别与修饰符在计划里已经被拒绝。 */
         struct pan_resource_ext_mem_win32_vk_reject vk_reject = {
            .object = "resource_from_handle",
            .handle = (uint64_t)(uintptr_t)whandle->handle,
            .handle_type = whandle->type,
            .target = templat->target,
            .pipe_format = templat->format,
            .width = templat->width0,
            .height = templat->height0,
            .depth = templat->depth0,
            .array_size = templat->array_size,
            .mip_levels = templat->last_level + 1,
            .nr_samples = templat->nr_samples,
            .dxgi_format = wst->vk_plan.dxgi_format,
            .desc_width = wst->vk_plan.width,
            .desc_height = wst->vk_plan.height,
            .desc_layers = wst->vk_plan.depth_or_layers,
            .desc_mip_levels = wst->vk_plan.mip_levels,
            .desc_sample_count = wst->vk_plan.sample_count,
            .layout_class = wst->vk_plan.layout_class,
            .modifier = wst->vk_plan.modifier,
            .row_pitch = wst->vk_plan.row_pitch,
            .slice_pitch = wst->vk_plan.slice_pitch,
            .offset = wst->vk_plan.offset_B,
            .wanted = wst->vk_plan.image_size,
            .buffer_byte_size = wst->vk_plan.buffer_byte_size,
            .shared = surf->size,
            .field = wst->vk_plan.field,
            .value = wst->vk_plan.value,
            .reason = wst->vk_plan.reason,
         };
         /* 显式行距只对单级、单层、单平面的二维图像生效，与共用布局函数的
          * use_explicit 条件相同；多级 mip 与多层走隐式布局（创建方按同一组属性
          * 排的层距，重算后与描述块逐值核对）。缓冲不给行距，按宽度算。 */
         const uint32_t vk_explicit_stride =
            wst->vk_plan.kind == PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_TEXTURE_2D &&
                  wst->vk_plan.mip_levels == 1 && wst->vk_plan.depth_or_layers == 1
               ? (uint32_t)wst->vk_plan.row_pitch
               : 0;

         if (vk_plan_status == PAN_RESOURCE_EXT_MEM_WIN32_OK)
            vk_plan_status = pan_resource_ext_mem_win32_check_vk_template(
               &wst->vk_plan, templat->target, templat->width0, templat->height0,
               templat->depth0, templat->array_size, templat->last_level,
               templat->nr_samples,
               util_format_get_blockwidth(templat->format),
               util_format_get_blockheight(templat->format),
               util_format_get_blocksize(templat->format));
         if (vk_plan_status == PAN_RESOURCE_EXT_MEM_WIN32_OK)
            vk_plan_status = pan_resource_ext_mem_win32_check_vk_size(
               &wst->vk_plan, templat->width0, surf->size);

         if (vk_plan_status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
             wst->vk_plan.kind == PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_TEXTURE_2D) {
            const struct pan_wddm_shared_desc *vk_desc =
               (const struct pan_wddm_shared_desc *)((const uint8_t *)
                                                        import.res_priv +
                                                     PAN_WDDM_SHARED_HEAD_BYTES);
            struct pan_wddm_shared_layout_facts vk_facts;
            struct pan_wddm_shared_diff vk_diff;

            if (!pan_wddm_shared_layout(
                   dev->arch, templat->format, MALI_TEXTURE_DIMENSION_2D,
                   templat->width0, templat->height0, templat->array_size,
                   templat->last_level + 1, wst->vk_plan.modifier,
                   vk_explicit_stride, &wst->vk_desc_layout)) {
               /* 共用布局函数自己写了原因行（架构、格式、修饰符与格式不配） */
               vk_plan_status =
                  PAN_RESOURCE_EXT_MEM_WIN32_VK_LAYOUT_UNSUPPORTED;
            } else {
               (void)pan_wddm_shared_layout_facts_of(
                  dev->arch, templat->format, wst->vk_plan.modifier,
                  templat->array_size, 1, &wst->vk_desc_layout, NULL, &vk_facts);
               if (!pan_wddm_shared_layout_check(vk_desc, &vk_facts,
                                                 &vk_diff)) {
                  /* 描述块记的布局与本进程重算的不是逐值相同：写第一处差异
                   * 的字段、描述块的值与原因短语 */
                  vk_plan_status =
                     PAN_RESOURCE_EXT_MEM_WIN32_VK_LAYOUT_MISMATCH;
                  vk_reject.field = vk_diff.field;
                  vk_reject.value = vk_diff.recorded;
                  vk_reject.reason = vk_diff.reason;
               }
            }
         }

         if (vk_plan_status != PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            vk_reject.status = vk_plan_status;
            pan_resource_ext_mem_win32_log_reject_vk(&vk_reject);
            panfrost_resource_destroy(pscreen, &rsc->base);
            return true;
         }

         (*vk_desc_import) = true;
         wst->vk_desc_image =
            wst->vk_plan.kind == PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_TEXTURE_2D;
         (*wsi_row_pitch) = vk_explicit_stride;
         (*wsi_offset) = wst->vk_plan.offset_B;
         (*mod) = wst->vk_plan.modifier;
      } else {
         /* 没有本驱动导出的描述块（GL 互操作导出的分配，以及只有 56 字节头部的
          * D3D11 共享纹理）：按 winsys_handle 给出的行距、偏移、修饰符与模板算
          * 布局。判定次序：目标 → 采样数、级数与层数 → 修饰符 → 格式（平面数与
          * 屏能否建）→ 线性行距 → 布局 → 偏移 → 大小；打开分配是分流的依据，
          * 已在上一步完成。这一路的行为与加描述块还原路之前逐字节相同。 */
         struct pan_resource_ext_mem_win32_gl_reject gl_reject = {
            .object = "resource_from_handle",
            .handle = (uint64_t)(uintptr_t)whandle->handle,
            .modifier = whandle->modifier,
            .target = templat->target,
            .pipe_format = templat->format,
            .width = templat->width0,
            .height = templat->height0,
            .depth = templat->depth0,
            .array_size = templat->array_size,
            .mip_levels = templat->last_level + 1,
            .nr_samples = templat->nr_samples,
            .pitch = whandle->stride,
            .offset = whandle->offset,
            .shared = surf->size,
         };
         const enum mali_texture_dimension gl_dim =
            panfrost_translate_texture_dimension(templat->target);
         const uint32_t gl_depth_or_layers =
            templat->target == PIPE_TEXTURE_3D ? templat->depth0
                                               : templat->array_size;
         /* 显式行距只对单级、单层、单采样二维（含矩形）生效，与共用布局函数的
          * use_explicit 条件相同；其余形状走隐式布局，从分配起点排。 */
         const bool gl_explicit_2d =
            (templat->target == PIPE_TEXTURE_2D ||
             templat->target == PIPE_TEXTURE_RECT) &&
            templat->last_level == 0 && templat->array_size == 1 &&
            templat->depth0 == 1 && templat->nr_samples <= 1;
         const uint32_t gl_explicit_stride =
            gl_explicit_2d ? whandle->stride : 0;

         status = pan_resource_ext_mem_win32_check_gl_target(templat->target);
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            status = pan_resource_ext_mem_win32_check_gl_levels(
               templat->target, templat->last_level + 1, gl_depth_or_layers,
               templat->array_size, templat->nr_samples);
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK)
            status = pan_resource_ext_mem_win32_check_gl_modifier((*mod));
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
             util_format_get_num_planes(templat->format) != 1) {
            status = PAN_RESOURCE_EXT_MEM_WIN32_GL_FORMAT_PLANES;
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
             templat->target != PIPE_BUFFER &&
             !pscreen->is_format_supported(
                pscreen, templat->format, templat->target,
                MAX2(templat->nr_samples, 1), MAX2(templat->nr_samples, 1),
                templat->bind)) {
            status = PAN_RESOURCE_EXT_MEM_WIN32_GL_FORMAT_NOT_SUPPORTED;
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
             (*mod) == DRM_FORMAT_MOD_LINEAR && templat->target != PIPE_BUFFER) {
            /* 线性图像的导出行距要装得下一行像素（脚本第 3 节）。 */
            status = pan_resource_ext_mem_win32_check_gl_linear_pitch(
               whandle->stride,
               util_format_get_stride(templat->format, templat->width0));
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            if (!pan_wddm_shared_layout(
                   dev->arch, templat->format, gl_dim, templat->width0,
                   templat->height0, gl_depth_or_layers,
                   templat->last_level + 1, (*mod), gl_explicit_stride,
                   &wst->gl_layout)) {
               status = PAN_RESOURCE_EXT_MEM_WIN32_GL_LAYOUT_UNSUPPORTED;
            }
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK &&
             whandle->offset != 0 && gl_explicit_stride == 0) {
            status = PAN_RESOURCE_EXT_MEM_WIN32_GL_OFFSET_UNSUPPORTED;
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            gl_reject.wanted = wst->gl_layout.data_size_B;
            status = pan_resource_ext_mem_win32_check_gl_size(
               wst->gl_layout.data_size_B, whandle->offset, surf->size);
         }
         if (status == PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            status = pan_resource_ext_mem_win32_check_gl_single_mip_allocation(
               gl_depth_or_layers, templat->array_size, wst->gl_layout.data_size_B,
               whandle->offset, surf->size);
         }

         if (status != PAN_RESOURCE_EXT_MEM_WIN32_OK) {
            /* 分配比一级 mip 的布局大：没报出的 mip 级数未知，日志写 0 */
            if (status == PAN_RESOURCE_EXT_MEM_WIN32_GL_MIP_LEVELS_UNKNOWN)
               gl_reject.mip_levels = 0;
            gl_reject.status = status;
            pan_resource_ext_mem_win32_log_reject_gl(&gl_reject);
            panfrost_resource_destroy(pscreen, &rsc->base);
            return true;
         }

         (*gl_layout_import) = true;
         (*wsi_row_pitch) = gl_explicit_stride;
         (*wsi_offset) = whandle->offset;
      }
   }
   return false;
}

/* panfrost_resource_from_handle 的第 5 个钩子（F5）：带描述块的 WDDM 分配按创建方同一份
 * pan_wddm_shared_layout 重算并核对。返回 true = 宿主照原出口走 */
bool
panfrost_from_handle_wddm_shared_layout(struct pipe_screen *pscreen,
                                        const struct pipe_resource *templat,
                                        struct winsys_handle *whandle,
                                        struct panfrost_device *dev,
                                        struct panfrost_resource *rsc,
                                        enum mali_texture_dimension dim,
                                        uint64_t mod,
                                        struct pan_image_layout_constraints *explicit_layout,
                                        struct panfrost_from_handle_wddm *wst)
{
   /* winsys_handle 带描述块的 WDDM 分配（D3D 用户态驱动按描述块打开 D3D12 建的资源
    * 或 PanVK 导出的内存），按创建方同一份 pan_wddm_shared_layout 重算。显式行距
    * 按 strict 口径落位——AFBC 也按创建方给的行距，pan_mod.c 在非 strict 时按
    * 宽度重算、忽略它（pan_mod_afbc_init_slice_layout 的 use_explicit_layout 分支）。
    * 算不出来、或描述块记的布局与重算的布局有一项不同（三个打开方共用的
    * pan_wddm_shared_layout_check：修饰符、平面数、行距、层距、平面 1 起点、按
    * 4 KiB 取整后的总长）时按不可信输入拒，写对象、模板、修饰符、行距与第一处
    * 差异。导入出来的布局与这次算的逐字段相同由下面的建成后核对管。不带描述块的
    * 路径（D3D11 建的资源、dwm 的交换链缓冲、NT 句柄导入）行为逐字节不变。 */
   const struct pan_wddm_shared_desc *wddm_shared_desc =
      whandle->type == WINSYS_HANDLE_TYPE_WDDM_ALLOCATION
         ? whandle->wddm_shared_desc
         : NULL;
   wst->wddm_shared_layout = wddm_shared_desc != NULL;

   if (wst->wddm_shared_layout) {
      struct pan_wddm_shared_layout_facts facts;
      struct pan_wddm_shared_diff diff;

      if (!pan_wddm_shared_layout(dev->arch, templat->format, dim,
                                  templat->width0, templat->height0,
                                  templat->array_size, templat->last_level + 1,
                                  mod, whandle->stride, &wst->shared_layout)) {
         static unsigned shared_shape_refuse_count;
         const unsigned n = ++shared_shape_refuse_count;

         if (n <= 8 || (n % 1000) == 0) {
            mesa_loge("panfrost: resource_from_handle refused WDDM_ALLOCATION "
                      "shared layout (#%u): %ux%u mips %u array %u fmt %s "
                      "modifier 0x%" PRIx64 " row_pitch %u: the shared layout "
                      "function rejected the shape",
                      n, templat->width0, templat->height0,
                      templat->last_level + 1, templat->array_size,
                      util_format_name(templat->format), mod, whandle->stride);
         }
         panfrost_resource_destroy(pscreen, &rsc->base);
         return true;
      }
      (void)pan_wddm_shared_layout_facts_of(dev->arch, templat->format, mod,
                                            templat->array_size, 1,
                                            &wst->shared_layout, NULL, &facts);
      if (!pan_wddm_shared_layout_check(wddm_shared_desc, &facts, &diff)) {
         static unsigned shared_desc_refuse_count;
         const unsigned n = ++shared_desc_refuse_count;

         if (n <= 8 || (n % 1000) == 0) {
            mesa_loge("panfrost: resource_from_handle refused WDDM_ALLOCATION "
                      "shared layout (#%u): %ux%u mips %u array %u fmt %s "
                      "modifier 0x%" PRIx64 " row_pitch %u: description block "
                      "%s=%" PRIu64 ", recomputed %" PRIu64 " (%s)",
                      n, templat->width0, templat->height0,
                      templat->last_level + 1, templat->array_size,
                      util_format_name(templat->format), mod, whandle->stride,
                      diff.field, diff.recorded, diff.local, diff.reason);
         }
         panfrost_resource_destroy(pscreen, &rsc->base);
         return true;
      }
      /* 显式行距按创建方给的值落位：AFBC 也按它，不按宽度重算——与
       * pan_wddm_shared_layout 的 strict 口径同一组前提。 */
      explicit_layout->strict = true;
   }
   return false;
}

/* panfrost_resource_from_handle 的第 7 个钩子（F7）：建成后的布局与共用布局函数算的逐项核对，
 * 不同时把 valid 置 false */
void
panfrost_from_handle_wddm_check_layout(const struct pipe_resource *templat,
                                       struct winsys_handle *whandle,
                                       struct panfrost_resource *rsc,
                                       uint64_t mod, bool gl_layout_import,
                                       bool *valid,
                                       const struct panfrost_from_handle_wddm *wst)
{
   if ((*valid) && wst->wddm_shared_layout) {
      /* 同一个布局函数在两侧算出不同结果：导入方复现不了创建方那份（各级偏移、
       * 级大小、行距、层距或总长有一项不同），按不可信输入拒。写对象、模板、
       * 修饰符、行距与第一处不同的字段和两个值；前 8 次全打，之后每 1000 次一条，
       * 与上面两条同口径。 */
      unsigned level = 0;
      uint64_t imported_value = 0;
      uint64_t shared_value = 0;
      const char *field = pan_wddm_shared_layout_compare(
         &rsc->plane.layout, &wst->shared_layout, templat->last_level + 1, mod,
         &level, &imported_value, &shared_value);

      if (field != NULL) {
         static unsigned shared_import_refuse_count;
         const unsigned n = ++shared_import_refuse_count;

         if (n <= 8 || (n % 1000) == 0) {
            mesa_loge("panfrost: resource_from_handle refused WDDM_ALLOCATION "
                      "shared layout import (#%u): %ux%u mips %u array %u fmt %s "
                      "modifier 0x%" PRIx64 " row_pitch %u: imported %s "
                      "(level %u) %" PRIu64 " != shared layout %" PRIu64,
                      n, templat->width0, templat->height0,
                      templat->last_level + 1, templat->array_size,
                      util_format_name(templat->format), mod, whandle->stride,
                      field, level, imported_value, shared_value);
         }
         (*valid) = false;
      }
   }
   if ((*valid) && gl_layout_import) {
      /* 本进程按句柄给的行距、偏移与模板建出的布局，要与共用布局函数对同一组
       * 属性算出的布局逐项相同（各级偏移与大小、行距、层距、总长）；不同时按
       * 不可信输入拒，写模板、修饰符、行距与第一处不同的字段和两个值。 */
      unsigned level = 0;
      uint64_t imported_value = 0;
      uint64_t shared_value = 0;
      const char *field = pan_wddm_shared_layout_compare(
         &rsc->plane.layout, &wst->gl_layout, templat->last_level + 1, mod, &level,
         &imported_value, &shared_value);

      if (field != NULL) {
         static unsigned gl_import_refuse_count;
         const unsigned n = ++gl_import_refuse_count;

         if (n <= 8 || (n % 1000) == 0) {
            mesa_loge("panfrost: resource_from_handle refused GL layout import "
                      "(#%u): %ux%u mips %u array %u fmt %s samples=%u "
                      "modifier 0x%" PRIx64
                      " row_pitch %u: built %s (level %u) %" PRIu64
                      " != shared layout %" PRIu64,
                      n, templat->width0, templat->height0,
                      templat->last_level + 1, templat->array_size,
                      util_format_name(templat->format), templat->nr_samples,
                      mod, whandle->stride,
                      field, level, imported_value, shared_value);
         }
         (*valid) = false;
      }
   }
   if ((*valid) && wst->vk_desc_image) {
      /* 描述块还原路：本进程按描述块的格式、尺寸、级数、层数与修饰符建出的布局，
       * 要与共用布局函数对同一组属性算出的布局逐项相同（各级偏移与大小、行距、
       * 层距、总长）；不同时按不可信输入拒，写模板、修饰符、行距、缓冲字节数与
       * 第一处不同的字段和两个值。缓冲没有布局可核，不进这一段。 */
      unsigned level = 0;
      uint64_t imported_value = 0;
      uint64_t shared_value = 0;
      const char *field = pan_wddm_shared_layout_compare(
         &rsc->plane.layout, &wst->vk_desc_layout, templat->last_level + 1,
         wst->vk_plan.modifier, &level, &imported_value, &shared_value);

      if (field != NULL) {
         static unsigned vk_import_refuse_count;
         const unsigned n = ++vk_import_refuse_count;

         if (n <= 8 || (n % 1000) == 0) {
            mesa_loge("panfrost: resource_from_handle refused Vulkan layout "
                      "import (#%u): %ux%u mips %u array %u fmt %s samples=%u "
                      "modifier 0x%016" PRIx64
                      " row_pitch %" PRIu64 " buffer_byte_size %" PRIu64
                      ": built %s (level %u) %" PRIu64
                      " != shared layout %" PRIu64,
                      n, templat->width0, templat->height0,
                      templat->last_level + 1, templat->array_size,
                      util_format_name(templat->format), templat->nr_samples,
                      wst->vk_plan.modifier, wst->vk_plan.row_pitch,
                      wst->vk_plan.buffer_byte_size, field, level, imported_value,
                      shared_value);
         }
         (*valid) = false;
      }
   }
}

/* panfrost_resource_from_handle 的第 8 个钩子（F8）：按句柄类型导入 BO，返回导入的返回码 */
int
panfrost_from_handle_wddm_import_bo(struct panfrost_resource *rsc,
                                    struct panfrost_device *dev,
                                    struct winsys_handle *whandle,
                                    const struct panfrost_from_handle_wddm *wst)
{
   /* _WIN32 + FD 型：winsys_handle.handle 是 HANDLE，import_bo 收 dmabuf fd，
    * 强转只让 Windows 编过（真 fd 导入路径在 Windows 上不存在）。
    * NT 句柄与全局句柄两条路要在布局之前拿到行距与大小，已经在上面导入过 BO，
    * 这里不重复。 */
   int ret;
   if (wst->shared_nt || wst->shared_global)
      ret = 0;
   else if (whandle->type == WINSYS_HANDLE_TYPE_WDDM_ALLOCATION)
      ret = panfrost_resource_import_bo_wddm(rsc, dev, whandle);
   else
      ret = panfrost_resource_import_bo(rsc, dev, (int)(uintptr_t)whandle->handle);
   return ret;
}

/* ---- panfrost_ptr_map 的钩子（W3-10 第二期） ---- */

/* panfrost_ptr_map 的第 1 个钩子（P1）：报忙说明清零，fence_server_sync 排进的等待在 CPU 上
 * 等完。返回 true = 宿主照原出口走 */
bool
panfrost_ptr_map_wddm_server_wait(struct panfrost_context *ctx,
                                  struct panfrost_device *dev,
                                  struct panfrost_resource *rsrc,
                                  unsigned level, unsigned usage,
                                  const struct pipe_box *box,
                                  struct pipe_transfer **out_transfer)
{
   /* 报忙说明只留给这一次 DONTBLOCK 映射：返回 NULL 而不是报忙（映射失败）时前端
    * 取到的是"没有说明"，不是上一次的读数 */
   if (usage & PIPE_MAP_DONTBLOCK)
      ctx->map_busy.why = PAN_MAP_BUSY_NONE;

   /* fence_server_sync 排进 GPU 的等待只挡本上下文后面的提交，CPU 路径的命令
    * （clear_buffer 的 CPU 填充、读映射、写映射）不经过它们：映射前把还没到点的
    * 等待在 CPU 上等完（pan_server_wait.h 的判定）。表空时只有一次 count 判断：
    * fence_server_sync 由 rusticl 调用，D3D 前端不调用，D3D 上下文的表恒空，热
    * 路径不变。表只在上下文自己的线程上读写（rusticl 每条命令队列一个上下文，
    * fence_server_sync 与命令执行里的映射都在该队列的线程上），不加锁 */
   if (ctx->server_wait.count != 0) {
      uint64_t current[PAN_SERVER_WAIT_CAPACITY];
      bool saturated = false;

      /* 读各项当前值，去掉已到点的项并放掉引用；读到 TDR 饱和值的项按已到点
       * 去掉，交给 CPU 等待返回 -ENODEV 的同一分支处理 */
      for (uint32_t i = 0; i < ctx->server_wait.count; i++) {
         const struct pipe_fence_handle *e = ctx->server_wait_refs[i];

         current[i] = pan_wddm_fence_read(&e->fence);
      }
      panfrost_server_wait_prune(ctx, current, &saturated);

      if (!(usage & PIPE_MAP_UNSYNCHRONIZED)) {
         if (saturated)
            return (panfrost_ptr_map_server_wait_fail(ctx, rsrc, out_transfer,
                                                     level, box, -ENODEV), true);

         if (ctx->server_wait.count != 0) {
            /* DONTBLOCK：与 panfrost_map_would_block 同一语义，会等就返回 NULL */
            if (usage & PIPE_MAP_DONTBLOCK) {
               panfrost_map_busy_record(ctx, NULL, PAN_MAP_BUSY_SERVER_WAIT,
                                        false);
               return true;
            }

            struct pan_wddm_fence fences[PAN_SERVER_WAIT_CAPACITY];
            uint64_t values[PAN_SERVER_WAIT_CAPACITY];
            const uint32_t n = ctx->server_wait.count;
            int ret;

            for (uint32_t i = 0; i < n; i++) {
               const struct pipe_fence_handle *e = ctx->server_wait_refs[i];

               fences[i] = e->fence;
               values[i] = ctx->server_wait.entries[i].point;
            }
            ret = pan_wddm_fence_wait_from_cpu(dev->kmod.dev, n, fences, values,
                                               false, OS_TIMEOUT_INFINITE);
            if (ret)
               return (panfrost_ptr_map_server_wait_fail(ctx, rsrc,
                                                        out_transfer, level,
                                                        box, ret), true);
            /* 全部到点：清表放引用，照旧映射 */
            panfrost_server_wait_clear(ctx);
         }
      }
   }
   return false;
}

/* panfrost_ptr_map 的第 2 个钩子（P2）：暂存读映射的读回判定。返回 true = 宿主照原出口走 */
bool
panfrost_ptr_map_wddm_staged_readback(struct panfrost_context *ctx,
                                      struct panfrost_resource *rsrc,
                                      struct panfrost_resource *staging,
                                      struct panfrost_transfer *transfer,
                                      struct pipe_transfer **out_transfer,
                                      unsigned level,
                                      const struct pipe_box *box)
{
   /* 与直接映射的读回同一判定：本上下文记过提交失败（拷贝那一批没有交出）
    * 或等待失败时暂存资源里不是结果，不交出映射，按设备复位上报 */
   if (!panfrost_ptr_map_wait_readback(ctx, rsrc, staging->bo)) {
      if (ctx->csf.reset_status == PIPE_NO_RESET) {
         ctx->csf.reset_status = PIPE_UNKNOWN_CONTEXT_RESET;
         ctx->csf.reset_source = "read-back-refused";
      }
      return (panfrost_ptr_map_fail(
         ctx, rsrc, transfer, out_transfer, level, box,
         PAN_MAP_FAIL_READBACK_WAIT, panfrost_bo_size(staging->bo), -1), true);
   }
   return false;
}

/* panfrost_ptr_map 的第 5 个钩子（P5）：直接读映射的读回判定。返回 true = 宿主照原出口走 */
bool
panfrost_ptr_map_wddm_direct_readback(struct panfrost_context *ctx,
                                      struct panfrost_resource *rsrc,
                                      struct panfrost_bo *bo,
                                      struct panfrost_transfer *transfer,
                                      struct pipe_transfer **out_transfer,
                                      unsigned level,
                                      const struct pipe_box *box)
{
   if (!panfrost_ptr_map_wait_readback(ctx, rsrc, bo)) {
      /* 结果不可读：按设备复位上报，不交出映射。D3D 前端按移除上报，
       * OpenCL 一侧的映射事件转 CL_OUT_OF_RESOURCES。来源记成读回被拒，
       * 内核没有复位；拒绝多半由本上下文先前的提交失败引起，那次的原因
       * 在 csf.last_submit_failure */
      if (ctx->csf.reset_status == PIPE_NO_RESET) {
         ctx->csf.reset_status = PIPE_UNKNOWN_CONTEXT_RESET;
         ctx->csf.reset_source = "read-back-refused";
      }
      return (panfrost_ptr_map_fail(
         ctx, rsrc, transfer, out_transfer, level, box,
         PAN_MAP_FAIL_READBACK_WAIT, panfrost_bo_size(bo), -1), true);
   }
   return false;
}

/* panfrost_ptr_map 的第 6 个钩子（P6）：读映射的一次性跟踪行 */
void
panfrost_ptr_map_wddm_trace_read(struct panfrost_context *ctx,
                                 struct panfrost_bo *bo, unsigned usage,
                                 const struct pipe_box *box)
{
   if (usage & PIPE_MAP_READ) {
      static uint32_t traced;
      if (p_atomic_cmpxchg(&traced, 0, 1) == 0)
         mesa_logi("panfrost: read-back map trace (ctx=%p group=%u "
                   "fence=0x%x point=%llu current=%llu bo=%p alloc=0x%zx "
                   "va=0x%llx usage=0x%x x=%d width=%d)",
                   (void *)ctx, ctx->csf.group_handle, ctx->fence.handle,
                   (unsigned long long)ctx->point,
                   (unsigned long long)pan_wddm_fence_read(&ctx->fence),
                   (void *)bo, panfrost_bo_handle(bo),
                   (unsigned long long)bo->ptr.gpu, usage, box->x, box->width);
   }
}
