/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Rotate.cpp --
 *    RotateResourceIdentities 真轮换（换身份、不拷内容）。
 *
 * 依据（下面 learn 都是转述）：
 *   - 方向：[SDK: um/dxgiddi.h 的注释「0 <= 1, 1 <= 2, etc.」]；[参考：
 *     DXGI_DDI_BASE_FUNCTIONS 的 pfnRotateResourceIdentities 段：X、Y、Z 轮换
 *     后依次指向 Y、Z、X]。
 *   - 换 kernel 句柄、不换 RT 句柄：[参考：同一段]。运行时把 RT 句柄关联的分配
 *     随轮换一起前移，按 RT 句柄的 Deallocate2 销毁的是该句柄当前关联的分配
 *     （开发板实测，见 RotateIdentity.h）。
 *   - 视图里可能嵌着资源地址，驱动要重建这样的视图；已绑定的视图要重新应用：
 *     [参考：同一段]。
 * 文档：D3D-PRES-FLIP
 */

#include "Rotate.h"
#include "RotateIdentity.h"
#include "State.h"
#include "Video.h"

#include "Debug.h"

#include "util/u_inlines.h"

#include <stdint.h>

/* 轮换身份之后按新槽重设分配日志的属主。panfrost 侧的口是
 * panfrost_resource_set_owner（pan_resource.c）；软件档的空实现与
 * /alternatename 作为最后的处理放在 Resource.cpp（同一符号只作为最后的处理一次），这里只声明和调。
 * 属主跟着槽走：分配（pipe_resource / BO）换了 D3D 资源句柄。 */
struct panfrost_resource;
extern "C" void panfrost_resource_set_owner(struct panfrost_resource *rsrc,
                                            uint64_t h_d3d);

static void
SetAllocationOwner(Device *pDevice, struct pipe_resource *pres, uint64_t h_d3d)
{
   /* 软件档（screen_cookie 为空）的资源不是 panfrost_resource，
    * 不设属主（同 Resource.cpp 的同名函数，理由见那里）。 */
   if (!pres || !pDevice->screen_cookie)
      return;

   panfrost_resource_set_owner(reinterpret_cast<struct panfrost_resource *>(pres),
                               h_d3d);
}

static void
SetSlotOwner(Device *pDevice, const Resource *slot, uint64_t h_d3d)
{
   SetAllocationOwner(pDevice, slot->resource, h_d3d);
   VideoResourceSetOwner(pDevice, slot->video, h_d3d);
}

/* 轮换之后改 BO 的销毁句柄（为什么见 RotateIdentity.h 的"销毁句柄跟着运行时的
 * 轮换走"）。panfrost 侧的口是 panfrost_resource_get_rt_resource /
 * panfrost_resource_set_rt_resource（pan_resource.c）；纯软件构建（panfrost 没
 * 编入）靠 /alternatename 落到下面的空实现，写法同 Resource.cpp 的
 * panfrost_resource_set_owner。软件档的槽不是共享槽，到不了调用点。视频格式资源
 * 的各个平面别名与 resource 是同一分配，kmod 按句柄去重为同一个 BO，改 resource
 * 那一个就够。 */
extern "C" bool panfrost_resource_set_rt_resource(struct panfrost_resource *rsrc,
                                                  void *h_rt_resource);
extern "C" void *panfrost_resource_get_rt_resource(struct panfrost_resource *rsrc);
extern "C" bool
d3d10umd_no_resource_set_rt_resource(struct panfrost_resource *rsrc,
                                     void *h_rt_resource)
{
   (void)rsrc;
   (void)h_rt_resource;
   return false;
}
extern "C" void *
d3d10umd_no_resource_get_rt_resource(struct panfrost_resource *rsrc)
{
   (void)rsrc;
   return NULL;
}
#pragma comment(linker, "/alternatename:panfrost_resource_set_rt_resource=d3d10umd_no_resource_set_rt_resource")
#pragma comment(linker, "/alternatename:panfrost_resource_get_rt_resource=d3d10umd_no_resource_get_rt_resource")

static bool RotateLogSlot(unsigned *counter);

void
RotateFollowRuntime(Resource *const *slots, unsigned n, bool copied)
{
   /* 非共享的槽（三者皆无，RotateCheckSlots 保证不混用）与借来的共享槽的 BO
    * 不按运行时资源句柄销毁，没有句柄可改 */
   if (n < 2 || n > ROTATE_MAX_SLOTS || !slots[0] || !slots[0]->shared ||
       !slots[0]->hRTResource)
      return;

   static unsigned fail_log = 0;
   static bool first_logged = false;
   static bool copy_logged = false;
   const unsigned failed = d3d10umd_rot::FollowRuntimeRotation(
      slots, n,
      [](struct pipe_resource *pres) {
         return panfrost_resource_get_rt_resource(
            reinterpret_cast<struct panfrost_resource *>(pres));
      },
      [](struct pipe_resource *pres, void *h_rt) {
         return panfrost_resource_set_rt_resource(
            reinterpret_cast<struct panfrost_resource *>(pres), h_rt);
      });

   if (copied && !copy_logged) {
      /* 拷贝式轮换时驱动不换身份，运行时照样前移句柄与分配的关联：BO 改按别的
       * 槽的句柄销毁。那个槽先销毁时这次 Deallocate2 打在已回收的句柄上（kmod 写
       * 原因），分配不由本驱动销毁 */
      copy_logged = true;
      DebugPrintf("RotateDestroyHandle: copy rotation of %u owned shared slot(s) "
                  "(slot 0 resource %p hAllocation=0x%x hRTResource=%p): the "
                  "runtime still moves the allocation of each runtime resource "
                  "handle, each allocation is now destroyed through the handle of "
                  "the previous slot\n", n, (void *)slots[0],
                  (unsigned)slots[0]->hAllocation, slots[0]->hRTResource);
   }

   if (failed) {
      /* 没改成的 BO 仍按原句柄销毁：它所在的槽销毁时运行时可能销毁另一块分配。
       * 只写没改成的槽，供上板核对 */
      if (RotateLogSlot(&fail_log)) {
         for (unsigned i = 0; i < n; ++i) {
            if (!(failed & (1u << i)))
               continue;
            DebugPrintf("RotateDestroyHandle FAILED #%u: slot %u/%u resource %p "
                        "hAllocation=0x%x hRTResource=%p (%s rotation): its "
                        "allocation is not an owned import whose destroy handle "
                        "belongs to this group, the destroy handle stays "
                        "unchanged\n", fail_log, i, n, (void *)slots[i],
                        (unsigned)slots[i]->hAllocation, slots[i]->hRTResource,
                        copied ? "copy" : "identity");
         }
      }
   } else if (!copied && !first_logged) {
      first_logged = true;
      DebugPrintf("RotateDestroyHandle: after the rotation each allocation is "
                  "destroyed through the runtime resource handle of the slot that "
                  "holds it (first rotation: slot 0 resource %p hAllocation=0x%x "
                  "hRTResource=%p, %u slot(s))\n", (void *)slots[0],
                  (unsigned)slots[0]->hAllocation, slots[0]->hRTResource, n);
   }
}

static struct pipe_resource *
MatchShiftedPlane(const struct pipe_resource *old_res,
                  const struct VideoResource *old_vid,
                  const struct pipe_resource *new_res,
                  const struct VideoResource *new_vid,
                  const struct pipe_resource *tex)
{
   if (tex == old_res)
      return const_cast<struct pipe_resource *>(new_res);
   if (old_vid && !old_vid->is_buffer && new_vid && !new_vid->is_buffer) {
      if (old_vid->alias[1] && tex == old_vid->alias[1])
         return new_vid->alias[1];
      if (old_vid->packed422 && tex == old_vid->packed422)
         return new_vid->packed422;
   }
   return NULL;
}

/* 日志限频：前 8 次全打，之后每 256 次一行（口径同 Resource.cpp SharedLogSlot；
 * 计数器竞争无害）。 */
static bool
RotateLogSlot(unsigned *counter)
{
   unsigned n = ++*counter;
   return n <= 8 || (n % 256) == 0;
}


/*
 * ----------------------------------------------------------------------
 *
 * ViewRef 登记
 *
 * ----------------------------------------------------------------------
 */

void
ViewRefLink(struct ViewRef *ref, struct Resource *owner, enum ViewKind kind,
            void *view)
{
   ref->owner = NULL;
   ref->next = NULL;
   ref->pprev = NULL;
   ref->kind = kind;
   ref->view = view;
   if (!owner) {
      return;
   }
   ref->owner = owner;
   ref->next = owner->views;
   ref->pprev = &owner->views;
   if (owner->views) {
      owner->views->pprev = &ref->next;
   }
   owner->views = ref;
}


void
ViewRefUnlink(struct ViewRef *ref)
{
   if (!ref->owner) {
      return;
   }
   *ref->pprev = ref->next;
   if (ref->next) {
      ref->next->pprev = ref->pprev;
   }
   ref->owner = NULL;
   ref->next = NULL;
   ref->pprev = NULL;
}


void
ResourceDetachViews(Resource *res)
{
   if (!res->views) {
      return;
   }
   static unsigned log = 0;
   if (RotateLogSlot(&log)) {
      DebugPrintf("ResourceDetachViews #%u: resource %p destroyed with views "
                  "still alive (DDI violation), detaching\n", log, (void *)res);
   }
   while (res->views) {
      ViewRefUnlink(res->views);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * RotateCheckSlots --
 *
 *    身份轮换的前提。任何一条不满足就返回原因（调用方退回拷贝式）：
 *    - 软件档（screen_cookie == NULL）：保持原行为，不碰；
 *    - 个数超过 ROTATE_MAX_SLOTS、有空句柄 / 空 pipe_resource / 重复句柄；
 *    - 有 buffer、有 stream-output 目标、有未解除的映射（transfers[] 里的
 *      transfer 属于旧身份，换了身份会错位）；
 *    - 各槽描述不一致（Format / MipLevels / pipe_resource 的目标、格式、尺寸、
 *      采样数、bind、usage、flags）——换过去的身份得配得上该槽现有的视图；
 *    - 共享类别不一致：要么全是"自有共享"（shared + hRTResource + hAllocation，
 *      CreateSharedResource 建的），要么全是非共享（三者皆无）。借来的
 *      （OpenResource：shared 但无 hRTResource）不轮换——交换链缓冲从来不是
 *      打开出来的，没把握的一律退回。
 *
 * ----------------------------------------------------------------------
 */

static bool
SameResourceDesc(const struct pipe_resource *a, const struct pipe_resource *b)
{
   return a->target == b->target && a->format == b->format &&
          a->width0 == b->width0 && a->height0 == b->height0 &&
          a->depth0 == b->depth0 && a->array_size == b->array_size &&
          a->last_level == b->last_level && a->nr_samples == b->nr_samples &&
          a->nr_storage_samples == b->nr_storage_samples &&
          a->usage == b->usage && a->bind == b->bind && a->flags == b->flags;
}


static bool
SameVideoDesc(const struct VideoResource *a, const struct VideoResource *b)
{
   if (a->dxgi_format != b->dxgi_format || a->width != b->width ||
       a->height != b->height || a->array_size != b->array_size ||
       a->is_decoder != b->is_decoder ||
       a->info.num_planes != b->info.num_planes ||
       a->layout.row_pitch != b->layout.row_pitch ||
       a->layout.total_size != b->layout.total_size) {
      return false;
   }
   if (a->info.num_planes == 2) {
      if (!a->alias[1] || !b->alias[1] || !SameResourceDesc(a->alias[1], b->alias[1])) {
         return false;
      }
   }
   if ((a->packed422 != NULL) != (b->packed422 != NULL)) {
      return false;
   }
   if (a->packed422 && !SameResourceDesc(a->packed422, b->packed422)) {
      return false;
   }
   return true;
}


static d3d10umd_rot::RotateRefusal
RotateCheckSlots(Device *device, Resource *const *slots, unsigned n)
{
   if (!device->screen_cookie) {
      return d3d10umd_rot::ROT_SOFTWARE_SCREEN;
   }
   if (n > ROTATE_MAX_SLOTS) {
      return d3d10umd_rot::ROT_TOO_MANY;
   }

   const Resource *first = slots[0];
   for (unsigned i = 0; i < n; ++i) {
      const Resource *r = slots[i];

      if (!r || !r->resource) {
         return d3d10umd_rot::ROT_NULL_RESOURCE;
      }
      for (unsigned j = 0; j < i; ++j) {
         if (slots[j] == r) {
            return d3d10umd_rot::ROT_DUPLICATE;
         }
      }
      if (r->buffer || r->resource->target == PIPE_BUFFER ||
          (r->video && r->video->is_buffer)) {
         return d3d10umd_rot::ROT_BUFFER;
      }
      if (r->so_target) {
         return d3d10umd_rot::ROT_SO_TARGET;
      }
      if (!r->transfers) {
         return d3d10umd_rot::ROT_NO_TRANSFERS;
      }
      for (UINT sub = 0; sub < r->NumSubResources; ++sub) {
         if (r->transfers[sub]) {
            return d3d10umd_rot::ROT_MAPPED;
         }
      }

      if (r->Format != first->Format || r->MipLevels != first->MipLevels ||
          r->NumSubResources != first->NumSubResources ||
          (r->video != NULL) != (first->video != NULL) ||
          !SameResourceDesc(r->resource, first->resource)) {
         return d3d10umd_rot::ROT_DESC_DIFFER;
      }
      if (r->video) {
         if (r->video->alias[0] != r->resource ||
             r->video->hAllocation != r->hAllocation) {
            return d3d10umd_rot::ROT_SHARED_INCONSISTENT;
         }
         if (!SameVideoDesc(r->video, first->video)) {
            return d3d10umd_rot::ROT_DESC_DIFFER;
         }
      }

      if (r->shared) {
         if (!r->hRTResource || !r->hAllocation) {
            return d3d10umd_rot::ROT_BORROWED_SHARED;
         }
      } else if (r->hRTResource || r->hAllocation) {
         return d3d10umd_rot::ROT_SHARED_INCONSISTENT;
      }
      if (r->shared != first->shared) {
         return d3d10umd_rot::ROT_MIXED_SHARED;
      }
   }
   return d3d10umd_rot::ROT_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * ApplyShift --
 *
 *    把 slots[0..n) 的身份循环前移，并让视图和设备已绑定的状态跟上。
 *    顺序：先建好所有新 SRV（唯一可能失败的一步），再提交；这样失败时
 *    什么都没改。
 *
 *    - Resource::resource 的引用数：每个 pipe_resource 恒被恰好一个槽持有
 *      一份引用，身份换手不增减引用。
 *    - RTV / DSV：视图里的 pipe_surface 是描述符（texture 带一份引用），把
 *      texture 重指到槽的新身份即可。
 *    - SRV：pipe_sampler_view 不能换 texture，只能按旧视图为模板在新身份上
 *      重建，换进 ShaderResourceView::handle 和设备的 sampler_views[][]，
 *      受影响的阶段重新 set_sampler_views，最后放旧视图（驱动对已绑定视图
 *      持有自己的引用，set_sampler_views 之后才放，次序不能反）。
 *    - UAV：pipe_image_view 是值，把图像模板的 resource 重指到槽的新身份；设备
 *      上绑着它的图像槽（device->uav_views）逐槽重新 set_shader_images。
 *    - 设备已绑定的帧缓冲：device->fb 里存的是 SetRenderTargets 时拷出来的
 *      pipe_surface，texture 等于某个槽的旧身份的，改指到那个槽的新身份，再
 *      set_framebuffer_state（panfrost 借此把当前批次与新 fb 脱钩，下一次
 *      绘制写的就是新身份）。深度模板同理。
 *    - 共享槽的 BO 销毁句柄随运行时的前移改成新所在槽的 hRTResource
 *      （RotateFollowRuntime）。
 *    - 普通纹理的 RGA3 映射（Resource::vp_hw）是身份的一部分，随 ShiftIdentities
 *      前移，不等作业、不重新映射。
 *
 * ----------------------------------------------------------------------
 */

struct SrvSwap
{
   ShaderResourceView *srv;
   struct pipe_sampler_view *old_view;
   struct pipe_sampler_view *new_view;   /* 新身份上的视图；无法创建时整个轮换放弃 */
};


struct RotateShiftStats
{
   unsigned rtv;
   unsigned dsv;
   unsigned srv;
   unsigned uav;
};


static bool
ApplyShift(Device *device, Resource *const *slots, unsigned n,
           RotateShiftStats *stats)
{
   if (stats)
      stats->rtv = stats->dsv = stats->srv = stats->uav = 0;
   struct pipe_context *pipe = device->pipe;
   struct pipe_resource *old_res[ROTATE_MAX_SLOTS];
   struct VideoResource *old_vid[ROTATE_MAX_SLOTS];
   unsigned num_srv = 0;
   unsigned built = 0;
   SrvSwap *swaps = NULL;

   for (unsigned i = 0; i < n; ++i) {
      old_res[i] = slots[i]->resource;
      old_vid[i] = slots[i]->video;
      for (ViewRef *v = slots[i]->views; v; v = v->next) {
         if (v->kind == VIEW_SRV && ((ShaderResourceView *)v->view)->handle) {
            ++num_srv;
         }
      }
   }

   if (num_srv) {
      swaps = (SrvSwap *)calloc(num_srv, sizeof *swaps);
      if (!swaps) {
         return false;
      }
   }

   /* 1. 新身份上建 SRV（slots[i] 的新身份 = 原 slots[i+1] 的；平面视图按对应平面别名重建） */
   for (unsigned i = 0; i < n; ++i) {
      const unsigned next = (i + 1) % n;
      for (ViewRef *v = slots[i]->views; v; v = v->next) {
         if (v->kind != VIEW_SRV) {
            continue;
         }
         ShaderResourceView *srv = (ShaderResourceView *)v->view;
         if (!srv->handle) {
            continue;
         }
         struct pipe_resource *new_res =
            MatchShiftedPlane(old_res[i], old_vid[i], old_res[next],
                              old_vid[next], srv->handle->texture);
         if (!new_res) {
            continue;
         }

         struct pipe_sampler_view tmpl = *srv->handle;
         tmpl.reference.count = 0;
         tmpl.texture = NULL;
         tmpl.context = NULL;

         SrvSwap *sw = &swaps[built++];
         sw->srv = srv;
         sw->old_view = srv->handle;
         sw->new_view = pipe->create_sampler_view(pipe, new_res, &tmpl);
         if (!sw->new_view) {
            static unsigned log = 0;
            if (RotateLogSlot(&log)) {
               DebugPrintf("Rotate #%u: create_sampler_view failed\n", log);
            }
            for (unsigned k = 0; k < built; ++k) {
               if (swaps[k].new_view) {
                  pipe->sampler_view_release(pipe, swaps[k].new_view);
               }
            }
            free(swaps);
            return false;
         }
      }
   }

   /* 2. 提交：身份换手 */
   d3d10umd_rot::ShiftIdentities(slots, n);

   /* 2b. 属主跟着槽走。分配换了 D3D 资源句柄，按新槽重设
    * hD3DAllocation——登记表对每条打"解除旧值 + 建立新值"一对。只动属主，
    * 引用计数与 BO 生命周期不变。 */
   for (unsigned i = 0; i < n; ++i)
      SetSlotOwner(device, slots[i], (uint64_t)(uintptr_t)slots[i]);

   /* 2c. 销毁句柄跟着运行时的前移走：运行时把各槽句柄关联的分配随这次轮换一起
    * 前移，本槽销毁时运行时按本槽句柄销毁的就是本槽现在持有的分配
    * （RotateIdentity.h）。 */
   RotateFollowRuntime(slots, n, false);

   /* 3. RTV / DSV 重指 */
   for (unsigned i = 0; i < n; ++i) {
      for (ViewRef *v = slots[i]->views; v; v = v->next) {
         if (v->kind == VIEW_RTV) {
            RenderTargetView *rtv = (RenderTargetView *)v->view;
            struct pipe_resource *target =
               MatchShiftedPlane(old_res[i], old_vid[i], slots[i]->resource,
                                 slots[i]->video, rtv->surface.texture);
            if (!target)
               target = slots[i]->resource;
            pipe_resource_reference(&rtv->surface.texture, target);
            if (stats)
               ++stats->rtv;
         } else if (v->kind == VIEW_DSV) {
            DepthStencilView *dsv = (DepthStencilView *)v->view;
            pipe_resource_reference(&dsv->surface.texture, slots[i]->resource);
            if (stats)
               ++stats->dsv;
         }
      }
   }

   /* 4. SRV 换手（含设备上绑定的指针） */
   bool stage_dirty[MESA_SHADER_STAGES] = {};
   for (unsigned k = 0; k < built; ++k) {
      for (unsigned st = 0; st < MESA_SHADER_STAGES; ++st) {
         for (unsigned s = 0; s < PIPE_MAX_SHADER_SAMPLER_VIEWS; ++s) {
            if (device->sampler_views[st][s] == swaps[k].old_view) {
               device->sampler_views[st][s] = swaps[k].new_view;
               stage_dirty[st] = true;
            }
         }
      }
      swaps[k].srv->handle = swaps[k].new_view;
      if (stats)
         ++stats->srv;
   }

   /* 4b. UAV 重指：图像模板里的 resource 换成槽的新身份（视频格式的平面别名
    * 同样按对应平面重指）；设备上绑着它的槽记下来，第 6 步重绑。 */
   bool uav_dirty[MESA_SHADER_STAGES][UAV_COUNTER_MAP_SIZE] = {};
   bool any_uav = false;
   for (unsigned i = 0; i < n; ++i) {
      for (ViewRef *v = slots[i]->views; v; v = v->next) {
         if (v->kind != VIEW_UAV) {
            continue;
         }
         UnorderedAccessView *uav = (UnorderedAccessView *)v->view;
         struct pipe_resource *target =
            MatchShiftedPlane(old_res[i], old_vid[i], slots[i]->resource,
                              slots[i]->video, uav->image.resource);
         if (!target) {
            continue;
         }
         pipe_resource_reference(&uav->image.resource, target);
         if (stats)
            ++stats->uav;
         for (unsigned st = 0; st < MESA_SHADER_STAGES; ++st) {
            for (unsigned s = 0; s < UAV_COUNTER_MAP_SIZE; ++s) {
               if (device->uav_views[st][s] == uav) {
                  uav_dirty[st][s] = true;
                  any_uav = true;
               }
            }
         }
      }
   }

   /* 5. 已绑定的帧缓冲（color + zs）跟着新身份 */
   bool fb_changed = false;
   for (unsigned c = 0; c <= PIPE_MAX_COLOR_BUFS; ++c) {
      struct pipe_surface *surf =
         c < PIPE_MAX_COLOR_BUFS ? &device->fb.cbufs[c] : &device->fb.zsbuf;
      if (!surf->texture) {
         continue;
      }
      for (unsigned i = 0; i < n; ++i) {
         struct pipe_resource *target =
            MatchShiftedPlane(old_res[i], old_vid[i], slots[i]->resource,
                              slots[i]->video, surf->texture);
         if (target) {
            pipe_resource_reference(&surf->texture, target);
            fb_changed = true;
            break;
         }
      }
   }
   if (fb_changed) {
      pipe->set_framebuffer_state(pipe, &device->fb);
   }

   /* 6. 受影响阶段重绑 SRV 与绑着被重指 UAV 的图像槽，7. 放旧视图 */
   if (any_uav) {
      for (unsigned st = 0; st < MESA_SHADER_STAGES; ++st) {
         for (unsigned s = 0; s < UAV_COUNTER_MAP_SIZE; ++s) {
            if (uav_dirty[st][s]) {
               pipe->set_shader_images(pipe, (mesa_shader_stage)st, s, 1, 0,
                                       &device->uav_views[st][s]->image);
            }
         }
      }
   }
   for (unsigned st = 0; st < MESA_SHADER_STAGES; ++st) {
      if (stage_dirty[st]) {
         pipe->set_sampler_views(pipe, (mesa_shader_stage)st, 0,
                                 PIPE_MAX_SHADER_SAMPLER_VIEWS, 0,
                                 device->sampler_views[st]);
      }
   }
   for (unsigned k = 0; k < built; ++k)
      pipe->sampler_view_release(pipe, swaps[k].old_view);

   free(swaps);
   return true;
}


d3d10umd_rot::RotateRefusal
RotateIdentitiesTry(Device *device, Resource *const *slots, unsigned n)
{
   const d3d10umd_rot::RotateRefusal why = RotateCheckSlots(device, slots, n);
   if (why != d3d10umd_rot::ROT_OK) {
      return why;
   }
   RotateShiftStats stats;
   if (!ApplyShift(device, slots, n, &stats)) {
      return d3d10umd_rot::ROT_SRV_FAILED;
   }
   DebugPrintfV("Rotate identities slots=%u rtv=%u dsv=%u srv=%u uav=%u\n",
                n, stats.rtv, stats.dsv, stats.srv, stats.uav);
   return d3d10umd_rot::ROT_OK;
}

