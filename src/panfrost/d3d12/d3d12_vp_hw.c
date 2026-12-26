/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频处理硬件（RGA3 与 IEP2）的可用性（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 只把 D3D12 侧已经读好的视频事实（节点映射、0xE08 与 VideoVpHw 开关）转成公共层
 * vcore_c_rga3_available / vcore_c_iep2_available 的入参，不另写判定门，使
 * D3D12、D3D11 与 D3D9 对 RGA3 与 IEP2 的可用性判定完全一致。
 *
 * 文档：VID-D12V
 */

#include "d3d12_vp_hw.h"

#include <string.h>
#include <windows.h>

#include "d3d12_cmd_list.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"
#include "d3d12_video_exec.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_queue_rules.h"
#include "d3d12_video_vp.h"
#include "rockchip/vcore/vcore_c.h"

struct d3d12_vp_hw_ops d3d12_vp_hw_table[D3D12_VP_HW_KIND_COUNT] = {
   [D3D12_VP_HW_RGA3] = {
      .run = d3d12_vp_rga3_run,
   },
#ifdef D3D12_WITH_PANVK_DEVICE
   [D3D12_VP_HW_IEP2] = {
      .run = d3d12_vp_iep2_run,
   },
#endif
};

void
d3d12_vp_hw_rga3_register(void)
{
   d3d12_vp_hw_table[D3D12_VP_HW_RGA3].run = d3d12_vp_rga3_run;
}

void
d3d12_vp_hw_iep2_register(void)
{
#ifdef D3D12_WITH_PANVK_DEVICE
   d3d12_vp_hw_table[D3D12_VP_HW_IEP2].run = d3d12_vp_iep2_run;
#endif
}

struct d3d12_vp_hw_gone_slot {
   d3d12_vp_hw_queue_gone_fn fn;
   void *user;
};

static SRWLOCK vp_hw_gone_lock = SRWLOCK_INIT;
static struct d3d12_vp_hw_gone_slot *vp_hw_gone_slots;
static uint32_t vp_hw_gone_count;
static uint32_t vp_hw_gone_capacity;

bool
d3d12_vp_hw_available(const struct d3d12_video_facts *f, uint32_t unit)
{
   struct VcoreCNodeMap map;
   uint32_t i;

   _Static_assert((uint32_t)VCORE_C_UNIT_COUNT ==
                  (uint32_t)D3D12_VIDEO_UNIT_COUNT,
                  "video unit count must match vcore_c");

   if (f == NULL)
      return false;

   memset(&map, 0, sizeof(map));
   for (i = 0; i < (uint32_t)D3D12_VIDEO_UNIT_COUNT; i++)
      map.ordinal[i] = f->node_ordinal[i];

   if (unit == D3D12_VIDEO_UNIT_RGA3) {
      return vcore_c_rga3_available(&map, (int)f->vp_hw.kind,
                                    f->vp_hw.value) != 0;
   }

   if (unit == D3D12_VIDEO_UNIT_IEP2) {
      struct VcoreCVideoState state;

      memset(&state, 0, sizeof(state));
      state.ok = f->e08_ok;
      state.nt = f->e08_nt;
      state.status = f->e08_status;
      state.backfill = f->e08_backfill;
      state.size = f->e08_size;
      state.version = f->e08_version;
      state.nodes = f->e08_nodes;
      state.video_enable = f->e08_video_enable;
      state.running = f->e08_running;
      return vcore_c_iep2_available(&state, &map, (int)f->vp_hw.kind,
                                    f->vp_hw.value) != 0;
   }

   return false;
}

HRESULT
d3d12_vp_hw_seg_begin(D3D12DDI_HCOMMANDLIST list, enum d3d12_vp_hw_kind kind,
                      const void *proc, const void *rec, size_t bytes,
                      void **out_cmdbuf)
{
   return d3d12_cmd_list_vp_hw_seg_begin(list, kind, proc, rec, bytes,
                                         out_cmdbuf);
}

HRESULT
d3d12_vp_hw_seg_end(D3D12DDI_HCOMMANDLIST list)
{
   return d3d12_cmd_list_vp_hw_seg_end(list);
}

HRESULT
d3d12_vp_hw_seg_run(struct d3d12_video_exec *ex,
                    const struct d3d12_vp_hw_seg *seg)
{
   if (ex == NULL || seg == NULL) {
      D3D12_LOG_ONCE("vp hw seg_run null",
                     "d3d12: video-hw seg_run rejected: ex=%p seg=%p",
                     (void *)ex, (const void *)seg);
      return S_FALSE;
   }
   if ((int)seg->kind <= 0 || (uint32_t)seg->kind >= D3D12_VP_HW_KIND_COUNT) {
      D3D12_LOG_ONCE("vp hw seg_run invalid kind",
                     "d3d12: video-hw seg_run: kind=%d out of range, fallback",
                     (int)seg->kind);
      return S_FALSE;
   }
   if (d3d12_vp_hw_table[seg->kind].run == NULL) {
      D3D12_LOG_ONCE("vp hw seg_run unregistered",
                     "d3d12: video-hw seg_run: kind=%d has no handler, "
                     "fallback",
                     (int)seg->kind);
      return S_FALSE;
   }
   return d3d12_vp_hw_table[seg->kind].run(ex, seg);
}

static HRESULT
vp_hw_flush_mainline(struct d3d12_device *dev, void *backend_queue,
                     void *const *cmdbufs, uint32_t count,
                     void *const *init_pools, uint32_t init_count,
                     uint64_t *out_init_point, uint64_t *out_last_point,
                     bool *out_any_point, bool *io_init_sent)
{
   void *const *pools = !(*io_init_sent) && init_count != 0u ? init_pools : NULL;
   uint32_t pool_count = !(*io_init_sent) && init_count != 0u ? init_count : 0u;
   uint64_t point = 0;
   HRESULT hr;

   hr = dev->backend->queue_submit(dev, backend_queue, pools, pool_count,
                                   cmdbufs, count, &point);
   if (FAILED(hr))
      return hr;

   *out_last_point = point;
   *out_any_point = true;
   if (pool_count != 0u) {
      *io_init_sent = true;
      *out_init_point = point;
   }
   return S_OK;
}

HRESULT
d3d12_vp_hw_execute_batch(struct d3d12_device *dev, struct d3d12_queue *queue,
                          void *backend_queue,
                          const D3D12DDI_HCOMMANDLIST *cmd_lists,
                          uint32_t list_count, void **scratch_cmdbufs,
                          void *const *init_pools, uint32_t init_count,
                          uint64_t *out_init_point, uint64_t *out_last_point,
                          bool *out_any_point, bool *out_init_sent)
{
   struct d3d12_video_exec ex;
   struct d3d12_vp_hw_totals *totals;
   uint32_t pending = 0;
   bool init_sent = false;
   uint32_t i;
   HRESULT hr = S_OK;

   *out_init_point = 0;
   *out_last_point = 0;
   *out_any_point = false;
   *out_init_sent = false;

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->queue_submit == NULL || queue == NULL ||
       cmd_lists == NULL) {
      return E_FAIL;
   }

   d3d12_video_exec_init(&ex, dev, queue, d3d12_queue_flags(queue),
                         D3D12_VIDEO_ROLE_COMPANION);
   totals = d3d12_queue_vp_hw_totals_rw(queue);

   for (i = 0; i < list_count; i++) {
      const struct d3d12_queue_submittable *list =
         (const struct d3d12_queue_submittable *)cmd_lists[i].pDrvPrivate;
      uint32_t seg_idx = 0;
      uint32_t m;

      for (m = 0; m < list->cmdbuf_count; m++) {
         while (seg_idx < list->vp_hw_seg_count &&
                list->vp_hw_segs[seg_idx]->before == m) {
            const struct d3d12_vp_hw_seg *seg = list->vp_hw_segs[seg_idx++];

            if (pending != 0u) {
               hr = vp_hw_flush_mainline(dev, backend_queue, scratch_cmdbufs,
                                         pending, init_pools, init_count,
                                         out_init_point, out_last_point,
                                         out_any_point, &init_sent);
               pending = 0u;
               if (FAILED(hr))
                  goto out;
            }
            hr = d3d12_vp_hw_seg_run(&ex, seg);
            if (hr == S_FALSE) {
               hr = vp_hw_flush_mainline(dev, backend_queue,
                                         &seg->fallback_cmdbuf, 1u, init_pools,
                                         init_count, out_init_point,
                                         out_last_point, out_any_point,
                                         &init_sent);
               if (FAILED(hr))
                  goto out;
               if (totals != NULL)
                  totals->fallback++;
            } else if (FAILED(hr)) {
               goto out;
            }
         }
         scratch_cmdbufs[pending++] = list->cmdbufs[m];
      }

      while (seg_idx < list->vp_hw_seg_count) {
         const struct d3d12_vp_hw_seg *seg = list->vp_hw_segs[seg_idx++];

         if (pending != 0u) {
            hr = vp_hw_flush_mainline(dev, backend_queue, scratch_cmdbufs,
                                      pending, init_pools, init_count,
                                      out_init_point, out_last_point,
                                      out_any_point, &init_sent);
            pending = 0u;
            if (FAILED(hr))
               goto out;
         }
         hr = d3d12_vp_hw_seg_run(&ex, seg);
         if (hr == S_FALSE) {
            hr = vp_hw_flush_mainline(dev, backend_queue,
                                      &seg->fallback_cmdbuf, 1u, init_pools,
                                      init_count, out_init_point,
                                      out_last_point, out_any_point,
                                      &init_sent);
            if (FAILED(hr))
               goto out;
            if (totals != NULL)
               totals->fallback++;
         } else if (FAILED(hr)) {
            goto out;
         }
      }
   }

   if (pending != 0u || (!init_sent && init_count != 0u)) {
      hr = vp_hw_flush_mainline(dev, backend_queue,
                                pending != 0u ? scratch_cmdbufs : NULL, pending,
                                init_pools, init_count, out_init_point,
                                out_last_point, out_any_point, &init_sent);
   }

out:
   *out_init_sent = init_sent;
   return hr;
}

void
d3d12_vp_hw_note_rga3_seg(struct d3d12_video_exec *ex)
{
   struct d3d12_vp_hw_totals *t;

   if (ex == NULL || ex->queue == NULL)
      return;
   t = d3d12_queue_vp_hw_totals_rw(ex->queue);
   if (t != NULL)
      t->rga3_segs++;
}

void
d3d12_vp_hw_note_iep2_run(struct d3d12_video_exec *ex)
{
   struct d3d12_vp_hw_totals *t;

   if (ex == NULL || ex->queue == NULL)
      return;
   t = d3d12_queue_vp_hw_totals_rw(ex->queue);
   if (t != NULL)
      t->iep2_runs++;
}

void
d3d12_vp_hw_note_iep2_reuse(struct d3d12_video_exec *ex)
{
   struct d3d12_vp_hw_totals *t;

   if (ex == NULL || ex->queue == NULL)
      return;
   t = d3d12_queue_vp_hw_totals_rw(ex->queue);
   if (t != NULL)
      t->iep2_reuse++;
}

uint64_t
d3d12_vp_hw_next_iep2_user_seq(struct d3d12_video_exec *ex)
{
   struct d3d12_vp_hw_totals *t;

   if (ex == NULL || ex->queue == NULL)
      return 0u;
   t = d3d12_queue_vp_hw_totals_rw(ex->queue);
   if (t == NULL)
      return 0u;
   return ++t->iep2_user_seq;
}

bool
d3d12_vp_hw_queue_gone_register(d3d12_vp_hw_queue_gone_fn fn, void *user)
{
   uint32_t i;
   bool ok = false;

   if (fn == NULL)
      return false;

   AcquireSRWLockExclusive(&vp_hw_gone_lock);
   for (i = 0; i < vp_hw_gone_count; i++) {
      if (vp_hw_gone_slots[i].fn == fn && vp_hw_gone_slots[i].user == user) {
         ok = true;
         goto unlock;
      }
   }
   if (vp_hw_gone_count == vp_hw_gone_capacity) {
      uint32_t new_cap =
         vp_hw_gone_capacity == 0u ? 8u : vp_hw_gone_capacity * 2u;
      struct d3d12_vp_hw_gone_slot *grown;
      SIZE_T bytes;

      if (new_cap <= vp_hw_gone_capacity ||
          (size_t)new_cap > SIZE_MAX / sizeof(*grown)) {
         goto unlock;
      }
      bytes = (SIZE_T)new_cap * sizeof(*grown);
      grown = vp_hw_gone_slots != NULL
                 ? (struct d3d12_vp_hw_gone_slot *)HeapReAlloc(
                      GetProcessHeap(), 0, vp_hw_gone_slots, bytes)
                 : (struct d3d12_vp_hw_gone_slot *)HeapAlloc(
                      GetProcessHeap(), 0, bytes);
      if (grown == NULL)
         goto unlock;
      vp_hw_gone_slots = grown;
      vp_hw_gone_capacity = new_cap;
   }
   vp_hw_gone_slots[vp_hw_gone_count].fn = fn;
   vp_hw_gone_slots[vp_hw_gone_count].user = user;
   vp_hw_gone_count++;
   ok = true;

unlock:
   ReleaseSRWLockExclusive(&vp_hw_gone_lock);
   return ok;
}

void
d3d12_vp_hw_queue_gone_unregister(d3d12_vp_hw_queue_gone_fn fn, void *user)
{
   uint32_t i;

   if (fn == NULL)
      return;

   AcquireSRWLockExclusive(&vp_hw_gone_lock);
   for (i = 0; i < vp_hw_gone_count; i++) {
      if (vp_hw_gone_slots[i].fn == fn && vp_hw_gone_slots[i].user == user) {
         vp_hw_gone_count--;
         if (i < vp_hw_gone_count)
            vp_hw_gone_slots[i] = vp_hw_gone_slots[vp_hw_gone_count];
         break;
      }
   }
   if (vp_hw_gone_count == 0u && vp_hw_gone_slots != NULL) {
      HeapFree(GetProcessHeap(), 0, vp_hw_gone_slots);
      vp_hw_gone_slots = NULL;
      vp_hw_gone_capacity = 0u;
   }
   ReleaseSRWLockExclusive(&vp_hw_gone_lock);
}

void
d3d12_vp_hw_queue_gone(void *group)
{
   uint32_t i;

   if (group == NULL)
      return;

   AcquireSRWLockExclusive(&vp_hw_gone_lock);
   for (i = 0; i < vp_hw_gone_count; i++)
      vp_hw_gone_slots[i].fn(group, vp_hw_gone_slots[i].user);
   ReleaseSRWLockExclusive(&vp_hw_gone_lock);
}
