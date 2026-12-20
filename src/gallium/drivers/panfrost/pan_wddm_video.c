/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * rk3588gpu-win：d3d10umd 视频提交前段要的三个 panfrost 私有取数入口与视频处理器绘制
 * 前后的 pipe 状态保存与还原（接口与返回口径见 pan_wddm_video.h 的头注）。
 *
 * 三处取值都只在 WDDM（_WIN32）路径有意义：kmod 设备、3D 上下文的组句柄与 VM 栅栏
 * 都在 _WIN32 才存在的成员里（ctx->fence / ctx->point 见 pan_context.h）。整份实现
 * 因此置于 #ifdef _WIN32 下，与 pan_context.c 里 panfrost_wddm_context_sync、
 * panfrost_wddm_context_runtime_hcontext 的守卫方式一致。纯软件构建（panfrost 未编
 * 入）由前端 VideoFuncs.cpp 的 /alternatename 空实现作为最后的处理。
 */
// 文档：UMC-KMOD-SUB、VID-D11V-SUB

#include "pan_wddm_video.h"

#ifdef _WIN32

#include <errno.h>
#include <string.h>

#include "drm-uapi/drm_fourcc.h"
#include "pan_bo.h"
#include "pan_context.h"
#include "pan_device.h"
#include "pan_resource.h"
#include "pan_screen.h"

#include "lib/kmod/pan_wddm_kmod.h"                /* pan_wddm_kmod_vm_paging_point */
#include "lib/kmod/pan_wddm_kmod_video_paging.h"   /* pan_wddm_kmod_video_note_paging */

struct pan_kmod_dev *
panfrost_wddm_video_kmod_dev(struct pipe_screen *screen)
{
   if (!screen)
      return NULL;

   struct panfrost_device *dev = pan_device(screen);

   /* 只有 CSF（v10/12/13，arch >= 10）有 WDDM 的 kmod 视频路径；JM 路径下
    * dev->kmod.dev 虽存在但不是这套传输，交 NULL 让前端走拒绝分支。 */
   if (dev->arch < 10)
      return NULL;

   return dev->kmod.dev;
}

int
panfrost_wddm_video_resource_alloc(struct pipe_resource *pres,
                                   uint32_t *out_alloc_handle,
                                   uint64_t *out_alloc_size,
                                   uint64_t *out_plane_offset)
{
   struct panfrost_resource *rsc =
      pres ? pan_resource(pres) : NULL;
   struct panfrost_bo *bo = rsc ? rsc->bo : NULL;

   if (out_alloc_handle)
      *out_alloc_handle = 0;
   if (out_alloc_size)
      *out_alloc_size = 0;
   if (out_plane_offset)
      *out_plane_offset = 0;

   /* 别名没有后备 BO（平铺资源 gpu_va_only 时 bo 恒 NULL、或资源没建成）取不到
    * 分配句柄与偏移，按不成立拒绝。 */
   if (!bo || !bo->kmod_bo)
      return -EINVAL;

   /* 分配句柄与大小都来自这块 BO 的 kmod 表示；同一份分配导入的多个平面别名拿到
    * 同一 handle / size，只有下面的平面偏移不同。 */
   if (out_alloc_handle)
      *out_alloc_handle = (uint32_t)panfrost_bo_handle(bo);
   if (out_alloc_size)
      *out_alloc_size = (uint64_t)panfrost_bo_size(bo);

   /* 平面在分配内的偏移 = 显式层距导入时记进布局的第 0 层起点
    * （pan_resource.c 的 explicit_layout.offset_B = winsys_handle.offset，
    * pan_layout.c 断言它等于 slices[0].offset_B）。 */
   if (out_plane_offset)
      *out_plane_offset = rsc->plane.layout.slices[0].offset_B;

   return 0;
}

int
panfrost_wddm_video_resource_raster(struct pipe_context *pctx,
                                    struct pipe_resource *pres,
                                    bool make_linear,
                                    struct panfrost_wddm_raster *out)
{
   if (!out)
      return -EINVAL;

   memset(out, 0, sizeof *out);

   if (!pctx || !pres)
      return -EINVAL;

   struct panfrost_resource *rsrc = pan_resource(pres);

   /* 只收二维纹理：视频处理硬件的表面是二维的，三维、立方体与一维没有
    * 可供写表的布局。 */
   if (pres->target != PIPE_TEXTURE_2D && pres->target != PIPE_TEXTURE_2D_ARRAY)
      return -EINVAL;

   /* 线性的判据是布局的修饰符：模拟出来的修饰符（MTK 平铺）按线性排布，
    * 其余按 image.props.modifier 报。 */
   out->linear = rsrc->image.props.modifier == DRM_FORMAT_MOD_LINEAR;
   if (!out->linear) {
      /* 不是线性：调用方要求转、且 panfrost 控制着布局（缺省选的修饰符，不是
       * 显式指定的、也不是常量的）时转一次；转换会换 BO，converted 带出一行。 */
      if (!make_linear || rsrc->modifier_constant)
         return -EINVAL;

      pan_resource_modifier_convert(pan_context(pctx), rsrc,
                                    DRM_FORMAT_MOD_LINEAR, true,
                                    "video processing on RGA3");
      out->converted = true;
      out->linear = rsrc->image.props.modifier == DRM_FORMAT_MOD_LINEAR;
      if (!out->linear)
         return -EINVAL;
   }

   struct panfrost_bo *bo = rsrc->bo;
   if (!bo || !bo->kmod_bo)
      return -EINVAL;

   const struct pan_image_slice_layout *slice =
      &rsrc->plane.layout.slices[0];

   out->alloc_handle = (uint32_t)panfrost_bo_handle(bo);
   out->alloc_size = (uint64_t)panfrost_bo_size(bo);
   out->offset = slice->offset_B;
   out->layer_stride = rsrc->plane.layout.array_stride_B;
   out->row_stride = slice->tiled_or_linear.row_stride_B;

   return 0;
}

void
panfrost_wddm_video_resource_written(struct pipe_resource *pres, unsigned level)
{
   if (!pres || level >= PAN_MAX_MIP_LEVELS)
      return;

   struct panfrost_resource *rsrc = pan_resource(pres);

   BITSET_SET(rsrc->valid.data, level);
   rsrc->valid.crc = false;
}

int
panfrost_wddm_video_context_sync(struct pipe_context *pctx,
                                 uint32_t *out_group_handle,
                                 struct pan_wddm_fence **out_vm_fence)
{
   if (out_group_handle)
      *out_group_handle = 0;
   if (out_vm_fence)
      *out_vm_fence = NULL;

   if (!pctx)
      return -ENOSYS;

   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_device *dev = pan_device(pctx->screen);

   if (dev->arch < 10)
      return -ENOSYS;

   /* 分页 → 视频：进程 VM 尚未完成的分页点（建 BO 时的驻留与映射）交给 kmod 视频
    * 层，此后本设备的视频提交在视频上下文上 GPU 等它。kmod 设备不知道自己的 VM，
    * 只有这里拿得到；前端每一帧提交之前都经本函数取 3D 上下文的同步点，所以在这里
    * 交。没有待等的点时 pan_wddm_kmod_vm_paging_point 返回 false。 */
   struct pan_wddm_fence paging_fence;
   uint64_t paging_point = 0;

   if (pan_wddm_kmod_vm_paging_point(dev->kmod.vm, &paging_fence, &paging_point))
      pan_wddm_kmod_video_note_paging(dev->kmod.dev, &paging_fence, paging_point);

   /* 与 panfrost_wddm_context_sync 同一门槛：组未建 / 已丢失（reinit 失败把
    * group_handle 清零）时没有可用的 3D 上下文与 VM 栅栏。 */
   if (!ctx->csf.group_handle)
      return -ENOSYS;

   if (out_group_handle)
      *out_group_handle = ctx->csf.group_handle;
   if (out_vm_fence)
      *out_vm_fence = &ctx->fence;

   return 0;
}

/* 视频处理与 10 位转换绘制前后的 pipe 状态保存与还原。
 *
 * 应用的绑定存进 ctx->video_saver：一个只用保存槽与还原入口的 u_blitter 实例，
 * 与 ctx->blitter 分开。u_blitter 自己的清除、blit、格式合法化与暂存回写都经
 * ctx->blitter 另存一份绑定，用同一组保存槽时会把这里的快照覆盖，绘制窗口内因此
 * 不能清除与 blit；分开之后没有这条约束。保存项与 panfrost_blitter_save 相同
 * （下面的保存位与 panfrost_blitter_op 逐位相同）：纹理（片元采样器状态与视图）、
 * 帧缓冲、片元状态（混合、深度模板、模板参考、片元着色器、采样数、裁剪框）与
 * 片元常量缓冲；顶点缓冲、顶点元素、VS/TCS/TES/GS、光栅化器、视口、流输出目标、
 * 渲染条件无条件保存。 */
#define PANFROST_WDDM_VIDEO_SAVE_MASK                                       \
   (PAN_SAVE_TEXTURES | PAN_SAVE_FRAMEBUFFER | PAN_SAVE_FRAGMENT_STATE |    \
    PAN_SAVE_FRAGMENT_CONSTANT)

static_assert(PANFROST_WDDM_VIDEO_SAVE_MASK ==
              (PAN_RENDER_BLIT | PAN_SAVE_FRAGMENT_CONSTANT),
              "video draw save bits match the blitter operations");

int
panfrost_wddm_video_state_save(struct pipe_context *pctx)
{
   if (!pctx)
      return -ENOSYS;

   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_device *dev = pan_device(pctx->screen);

   if (dev->arch < 10 || !pctx->render_condition)
      return -ENOSYS;

   /* 快照在第一次保存时建：只建 u_blitter 的状态对象，不改绑定。 */
   if (!ctx->video_saver) {
      ctx->video_saver = util_blitter_create(pctx);
      if (!ctx->video_saver)
         return -ENOMEM;
   }

   panfrost_blitter_save_to(ctx, ctx->video_saver, PANFROST_WDDM_VIDEO_SAVE_MASK);

   /* 应用的谓词查询不能约束本模块的绘制；保存段已记下它，还原段重新绑定。 */
   pctx->render_condition(pctx, NULL, false, 0);

   /* 保存到还原之间的绘制都是本模块的内部绘制，不能记进应用的遮挡查询与管线
    * 统计。 */
   panfrost_internal_draw_begin(ctx);

   return 0;
}

int
panfrost_wddm_video_state_restore(struct pipe_context *pctx)
{
   if (!pctx)
      return -ENOSYS;

   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_device *dev = pan_device(pctx->screen);

   if (dev->arch < 10 || !ctx->video_saver)
      return -ENOSYS;

   struct blitter_context *saver = ctx->video_saver;

   /* 采样器的保存个数在 util_blitter_restore_textures 之后被置成无效，先取下来，
    * 给尾部槽位的解绑用；顶点缓冲的保存个数同理。 */
   const unsigned saved_states = saver->saved_num_sampler_states;
   const unsigned saved_views = saver->saved_num_sampler_views;
   const unsigned saved_vbs = saver->saved_num_vb;

   /* 保存时应用一个顶点缓冲都没绑：u_blitter 的还原只在保存个数非 0（或它自己
    * 画过）时重设顶点缓冲，这一份快照从不绘制，本模块上传的那块会留在 0 号槽。
    * 这里先清空，应用下一次绘制（前端只在顶点缓冲变了时才重设）读到的是空槽。 */
   if (saved_vbs == 0)
      pctx->set_vertex_buffers(pctx, 0, NULL);

   /* 次序与 u_blitter 自己的收尾相同：顶点状态（含着色器阶段、流输出与光栅化器）、
    * 片元状态（含视口）、纹理、帧缓冲、裁剪框、片元常量缓冲、渲染条件。 */
   util_blitter_restore_vertex_states(saver);
   util_blitter_restore_fragment_states(saver);
   util_blitter_restore_textures(saver);
   util_blitter_restore_fb_state(saver);

   /* util_blitter_restore_textures 只写回 0 号槽到保存个数-1 的槽位，尾部留着本
    * 模块绑的采样器状态与视图：应用声明了但没绑定的槽位会读到视频帧（D3D11 语义
    * 应为 0），并多持有输入纹理。panfrost_set_sampler_views 在当前个数大于
    * start_slot + num_views + unbind 时提前返回，所以尾部按 unbind 个数一次清到
    * 上限，个数由剩下的非空槽重算。 */
   if (saved_views < PIPE_MAX_SHADER_SAMPLER_VIEWS) {
      pctx->set_sampler_views(pctx, MESA_SHADER_FRAGMENT, saved_views, 0,
                              PIPE_MAX_SHADER_SAMPLER_VIEWS - saved_views,
                              NULL);
   }
   if (saved_states < PIPE_MAX_SAMPLERS) {
      pctx->bind_sampler_states(pctx, MESA_SHADER_FRAGMENT, saved_states,
                                PIPE_MAX_SAMPLERS - saved_states, NULL);
   }

   /* 裁剪框：u_blitter 的通用还原函数不写它（只有它自己设过裁剪框的拷贝与清除
    * 入口在收尾时还），本模块每次绘制都设，所以在还原段末尾用保存值还回 0 号槽。 */
   pctx->set_scissor_states(pctx, 0, 1, &saver->saved_scissor);

   util_blitter_restore_constant_buffer_state(saver);
   util_blitter_restore_render_cond(saver);

   /* 与保存段的 panfrost_internal_draw_begin 成对；下一次应用绘制重新接上查询。 */
   panfrost_internal_draw_end(ctx);

   return 0;
}

#endif /* _WIN32 */
