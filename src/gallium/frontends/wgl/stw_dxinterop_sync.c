/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 日志标记。mesa 的日志输出形如 "wgl dx interop: warning: ..." */
// 文档：GL-ZINK-DXI
#ifdef MESA_LOG_TAG
#undef MESA_LOG_TAG
#endif
#define MESA_LOG_TAG "wgl dx interop"

/*
 * WGL_NV_DX_interop 的两条同步路线。
 *
 * 应用锁定对象之后 GL 才能读写 D3D 的资源，解锁之后 D3D 才能再用它。两个方向的
 * 先后由本文件排。每台互操作设备在第一次锁定时选定一条路线，此后不再改变，选定
 * 时写一行；路线本身由 stw_dxinterop_rules.h 的纯函数按两侧的能力给出。
 *
 * 共享栅栏：D3D11 设备能取到 ID3D11Device5、立即上下文能取到
 * ID3D11DeviceContext4，CreateFence(D3D11_FENCE_FLAG_SHARED) 与
 * CreateSharedHandle 成功，且 GL 屏报 timeline_semaphore_import 时可用。一个
 * 栅栏、两侧交替推点，点值单调增加：锁定时 D3D 立即上下文 Signal(点 v)，GL 在
 * 队列里等 v；解锁时 GL 在队列末尾推点 v'（zink 的 fence_server_signal 在返回前
 * 同步提交），D3D 立即上下文 Wait(v')。两侧都在 GPU 上等，不阻塞 CPU。
 *
 * 事件查询：其余 D3D11/D3D10 设备与 D3D9Ex 只有这一条路。锁定时 D3D 一侧 Flush
 * 并插一个事件查询，CPU 轮询到完成，此后 GL 才开始写；解锁时 GL 一侧 flush 并在
 * CPU 上等 pipe 栅栏完成，此后 D3D 才接着用。这条路排空的是整条 D3D 上下文，
 * 每次锁定与解锁各阻塞 CPU 一次，因此退作后备。
 *
 * 应用的 D3D 设备多线程保护：调立即上下文与设备前后 Enter/Leave。设备没有打开
 * 保护时仍然执行，选路时写一行警告（规范要求应用打开）。D3D9Ex 没有这一接口。
 *
 * 状态按设备放在本文件的一张表里：第一次锁定时建，关设备时毁。同步状态只有本
 * 模块与锁定、解锁的入口用到，因此不扩充互操作设备的结构。同一设备的两次调用
 * 用各状态自己的临界区串行，点值的分配在临界区里完成，因此点按大小排进队列。
 * 进程级的表用 stw_dxinterop_lock 保护，持它只做查表与建表，不跨越 D3D 或 GL 的
 * 阻塞调用。
 */

#include "main/mtypes.h"
#include "state_tracker/st_cb_bitmap.h"
#include "state_tracker/st_context.h"

#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "util/log.h"
#include "util/os_time.h"

#include <windows.h>

#include <initguid.h>
#include <d3d11_4.h>
#include <d3d10.h>
#include <d3d9.h>
#include <dxgi.h>

#include <stdio.h>
#include <stdlib.h>

#include "stw_ext_dxinterop.h"
#include "stw_dxinterop_rules.h"
#include "stw_context.h"
#include "stw_device.h"

/* 事件查询的轮询上限。超时按 ERROR_LOCK_FAILED 拒绝并写原因：设备丢失或命令卡住
 * 时不能让调用方无限等下去。 */
#define STW_DXINTEROP_SYNC_TIMEOUT_MS 5000u

/* 一台互操作设备的同步状态。两条路线的字段分开：选定路线之后只用到其中一组。 */
struct stw_dxinterop_sync {
   struct stw_dxinterop_device *device;

   /* 选路只做一次。selected 为假时 path 无意义。 */
   bool selected;
   enum stw_dxinterop_sync_path path;

   /* 每个方向的第一次成功各写一行，此后不再写，避免每帧两行占满日志。 */
   bool lock_logged;
   bool unlock_logged;

   /* 保护点值、查询对象与 D3D 调用，并让同一设备的两次锁定或解锁串行。 */
   CRITICAL_SECTION mutex;

   /* 共享栅栏路线。 */
   ID3D11Device5 *device5;
   ID3D11DeviceContext4 *context4;
   ID3D11Fence *fence;
   struct pipe_fence_handle *pipe_fence;
   /* 最后分配的点值。下一个点是它加一，见 stw_dxinterop_point_next。 */
   uint64_t last_point;

   /* 事件查询路线。D3D11 用设备上的查询对象与立即上下文。 */
   ID3D11Device *device11;
   ID3D11DeviceContext *context11;
   ID3D11Query *query11;
   /* D3D10 的设备本身就是立即上下文，查询对象由设备建。 */
   ID3D10Device *device10;
   ID3D10Query *query10;
   /* D3D9Ex 的事件查询。 */
   IDirect3DDevice9 *device9;
   IDirect3DQuery9 *query9;

   /* 多线程保护。设备没有这一接口时为 NULL，两条路线仍然执行。 */
   ID3D11Multithread *multithread11;
   ID3D10Multithread *multithread10;

   struct stw_dxinterop_sync *next;
};

static struct stw_dxinterop_sync *stw_dxinterop_sync_list;

/* 本模块的拒绝：写原因枚举与一段带取值的说明，由入口写进日志并取错误码。 */
#define STW_DXINTEROP_SYNC_FAIL(why, ...)                                      \
   do {                                                                        \
      *reason = (why);                                                         \
      snprintf(detail, size, __VA_ARGS__);                                     \
      return false;                                                            \
   } while (0)

/* 取这台设备的同步状态，没有时建一个。查表与建表只持进程级的锁，返回之后调用
 * 方自己取状态的临界区。 */
static bool
stw_dxinterop_sync_get(struct stw_dxinterop_device *device,
                       struct stw_dxinterop_sync **out,
                       enum stw_dxinterop_reason *reason, char *detail,
                       size_t size)
{
   struct stw_dxinterop_sync *sync;

   stw_dxinterop_lock();
   for (sync = stw_dxinterop_sync_list; sync; sync = sync->next) {
      if (sync->device == device)
         break;
   }

   if (sync == NULL) {
      sync = calloc(1, sizeof(*sync));
      if (sync != NULL) {
         InitializeCriticalSection(&sync->mutex);
         sync->device = device;
         sync->next = stw_dxinterop_sync_list;
         stw_dxinterop_sync_list = sync;
      }
   }
   stw_dxinterop_unlock();

   if (sync == NULL) {
      STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_PATH,
                              "allocate %zu bytes for the sync state of device=%p",
                              sizeof(*sync), (void *)device);
   }

   *out = sync;
   return true;
}

/* 调 D3D 的设备或立即上下文之前进互斥。设备没有多线程保护时这两个调用没有作用，
 * 保留它们，代码路径只有一条。 */
static void
stw_dxinterop_sync_enter(struct stw_dxinterop_sync *sync)
{
   if (sync->multithread11 != NULL)
      sync->multithread11->lpVtbl->Enter(sync->multithread11);
   else if (sync->multithread10 != NULL)
      sync->multithread10->lpVtbl->Enter(sync->multithread10);
}

static void
stw_dxinterop_sync_leave(struct stw_dxinterop_sync *sync)
{
   if (sync->multithread11 != NULL)
      sync->multithread11->lpVtbl->Leave(sync->multithread11);
   else if (sync->multithread10 != NULL)
      sync->multithread10->lpVtbl->Leave(sync->multithread10);
}

/* 取设备的多线程接口。取不到时返回，不写日志：设备没有这一接口时 Enter/Leave
 * 无从调用，两条路线仍然执行。开了保护时什么都不写；没开时写一行警告，同一台
 * 设备只写一次。 */
static void
stw_dxinterop_sync_open_multithread(struct stw_dxinterop_sync *sync)
{
   struct stw_dxinterop_device *device = sync->device;
   BOOL protected = FALSE;

   if (device->api == STW_DXINTEROP_API_D3D11) {
      HRESULT hr = device->device->lpVtbl->QueryInterface(
         device->device, &IID_ID3D11Multithread, (void **)&sync->multithread11);

      if (FAILED(hr) || sync->multithread11 == NULL) {
         sync->multithread11 = NULL;
         return;
      }

      protected = sync->multithread11->lpVtbl->GetMultithreadProtected(
         sync->multithread11);
   } else if (device->api == STW_DXINTEROP_API_D3D10) {
      HRESULT hr = device->device->lpVtbl->QueryInterface(
         device->device, &IID_ID3D10Multithread, (void **)&sync->multithread10);

      if (FAILED(hr) || sync->multithread10 == NULL) {
         sync->multithread10 = NULL;
         return;
      }

      protected = sync->multithread10->lpVtbl->GetMultithreadProtected(
         sync->multithread10);
   } else if (device->api == STW_DXINTEROP_API_D3D9EX) {
      /* D3D9Ex 没有多线程接口，保护由创建设备时的 D3DCREATE_MULTITHREADED 决定。
       * 取不到创建设备的参数时无从判断，仍然执行，不写警告。 */
      IDirect3DDevice9 *device9 = (IDirect3DDevice9 *)device->device;
      D3DDEVICE_CREATION_PARAMETERS params;

      if (FAILED(device9->lpVtbl->GetCreationParameters(device9, &params)))
         return;

      if ((params.BehaviorFlags & D3DCREATE_MULTITHREADED) == 0) {
         mesa_logw("device=%p api=D3D9Ex BehaviorFlags=0x%08lx without "
                   "D3DCREATE_MULTITHREADED (the application did not enable "
                   "multithread protection on the D3D device; the specification "
                   "requires it, the calls still run on the calling thread)",
                   (void *)device, (unsigned long)params.BehaviorFlags);
      }
      return;
   } else {
      return;
   }

   if (!protected) {
      mesa_logw("device=%p api=%s GetMultithreadProtected=0 (the application did "
                "not enable multithread protection on the D3D device; the "
                "specification requires it, Enter and Leave are still called "
                "around the D3D calls)",
                (void *)device, stw_dxinterop_api_name(device->api));
   }
}

/* 放掉共享栅栏路线建起来的对象。选路失败与关设备时都经这里，各分支不再各自
 * Release；pipe 栅栏可能只导入了一半，按空指针安全的方式放。 */
static void
stw_dxinterop_sync_release_shared(struct stw_dxinterop_sync *sync)
{
   if (sync->pipe_fence != NULL && stw_dev != NULL && stw_dev->screen != NULL)
      stw_dev->screen->fence_reference(stw_dev->screen, &sync->pipe_fence, NULL);

   if (sync->fence != NULL) {
      sync->fence->lpVtbl->Release(sync->fence);
      sync->fence = NULL;
   }
   if (sync->context4 != NULL) {
      sync->context4->lpVtbl->Release(sync->context4);
      sync->context4 = NULL;
   }
   if (sync->device5 != NULL) {
      sync->device5->lpVtbl->Release(sync->device5);
      sync->device5 = NULL;
   }
}

/* 设备一侧：建一个可共享的监视栅栏并取 NT 句柄，*handle_out 归调用方关闭。失败
 * 时放掉已经建好的对象并写原因与 HRESULT。 */
static bool
stw_dxinterop_sync_create_fence(struct stw_dxinterop_sync *sync,
                                HANDLE *handle_out, char *reason, size_t size)
{
   struct stw_dxinterop_device *device = sync->device;
   HRESULT hr;

   *handle_out = NULL;

   hr = device->device->lpVtbl->QueryInterface(device->device, &IID_ID3D11Device5,
                                               (void **)&sync->device5);
   if (FAILED(hr) || sync->device5 == NULL) {
      sync->device5 = NULL;
      snprintf(reason, size,
               "ID3D11Device::QueryInterface(ID3D11Device5) failed (hr=0x%08lx)",
               (unsigned long)hr);
      return false;
   }

   hr = sync->context11->lpVtbl->QueryInterface(sync->context11,
                                                &IID_ID3D11DeviceContext4,
                                                (void **)&sync->context4);
   if (FAILED(hr) || sync->context4 == NULL) {
      sync->context4 = NULL;
      snprintf(reason, size,
               "ID3D11DeviceContext::QueryInterface(ID3D11DeviceContext4) failed "
               "(hr=0x%08lx)",
               (unsigned long)hr);
      goto fail;
   }

   hr = sync->device5->lpVtbl->CreateFence(sync->device5, 0,
                                           D3D11_FENCE_FLAG_SHARED,
                                           &IID_ID3D11Fence,
                                           (void **)&sync->fence);
   if (FAILED(hr) || sync->fence == NULL) {
      sync->fence = NULL;
      snprintf(reason, size,
               "ID3D11Device5::CreateFence(D3D11_FENCE_FLAG_SHARED) failed "
               "(hr=0x%08lx)",
               (unsigned long)hr);
      goto fail;
   }

   hr = sync->fence->lpVtbl->CreateSharedHandle(sync->fence, NULL, GENERIC_ALL, NULL,
                                                handle_out);
   if (FAILED(hr) || *handle_out == NULL) {
      snprintf(reason, size,
               "ID3D11Fence::CreateSharedHandle failed (hr=0x%08lx)",
               (unsigned long)hr);
      goto fail;
   }

   return true;

fail:
   stw_dxinterop_sync_release_shared(sync);
   return false;
}

/* GL 一侧：把 NT 句柄导入成时间线信号量。句柄由调用方关，前端不持有它。 */
static bool
stw_dxinterop_sync_import_fence(struct stw_dxinterop_sync *sync, HANDLE handle,
                                char *reason, size_t size)
{
   struct pipe_screen *screen = stw_dev != NULL ? stw_dev->screen : NULL;

   if (screen == NULL || screen->create_fence_win32 == NULL) {
      snprintf(reason, size,
               "the GL screen cannot import a Win32 fence (screen=%s)",
               screen != NULL ? screen->get_name(screen) : "none");
      return false;
   }

   /* zink 在第一次建屏时查过一次并把结果写进屏能力：D3D 栅栏只有按时间线信号
    * 量导入才能带点值，导入不了时这条路线不可用。 */
   if (!screen->caps.timeline_semaphore_import) {
      snprintf(reason, size,
               "the GL screen reports timeline_semaphore_import=false");
      return false;
   }

   screen->create_fence_win32(screen, &sync->pipe_fence, handle, NULL,
                              PIPE_FD_TYPE_TIMELINE_SEMAPHORE_D3D12);
   if (sync->pipe_fence == NULL) {
      snprintf(reason, size,
               "the GL screen failed to import the D3D fence as a timeline "
               "semaphore");
      return false;
   }

   return true;
}

/* 选路一次。失败一律退到事件查询，原因写进日志的那一行。事件查询也建不起来时
 * （取不到立即上下文）返回 false，这台设备无法同步，锁定与解锁一律拒绝。 */
static bool
stw_dxinterop_sync_select(struct stw_dxinterop_sync *sync,
                          enum stw_dxinterop_reason *reason, char *detail,
                          size_t size)
{
   struct stw_dxinterop_device *device = sync->device;
   bool fence_available = false;
   bool gl_import_available = false;
   char why[256];

   why[0] = '\0';

   if (device->api == STW_DXINTEROP_API_D3D11) {
      sync->device11 = (ID3D11Device *)device->device;
      sync->device11->lpVtbl->GetImmediateContext(sync->device11, &sync->context11);
      if (sync->context11 == NULL) {
         STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_PATH,
                                 "ID3D11Device::GetImmediateContext returned NULL "
                                 "(device=%p)",
                                 (void *)device);
      }
   } else if (device->api == STW_DXINTEROP_API_D3D10) {
      sync->device10 = (ID3D10Device *)device->device;
   } else if (device->api == STW_DXINTEROP_API_D3D9EX) {
      sync->device9 = (IDirect3DDevice9 *)device->device;
   } else {
      STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_PATH,
                              "device=%p api=%s has no immediate context",
                              (void *)device,
                              stw_dxinterop_api_name(device->api));
   }

   stw_dxinterop_sync_open_multithread(sync);

   /* 选路的两个输入：设备一侧建成了可共享的栅栏，GL 一侧把它导入成了时间线信号
    * 量。两个条件都由 stw_dxinterop_sync_path_pick 判，本文件不再重复一遍。 */
   if (device->api == STW_DXINTEROP_API_D3D11) {
      HANDLE handle = NULL;

      fence_available =
         stw_dxinterop_sync_create_fence(sync, &handle, why, sizeof(why));
      if (fence_available)
         gl_import_available =
            stw_dxinterop_sync_import_fence(sync, handle, why, sizeof(why));
      if (handle != NULL)
         CloseHandle(handle);
   }

   sync->path = stw_dxinterop_sync_path_pick(fence_available, gl_import_available);

   if (sync->path == STW_DXINTEROP_SYNC_PATH_SHARED_FENCE) {
      snprintf(why, sizeof(why),
               "ID3D11Device5 and ID3D11DeviceContext4 with a shared fence, the "
               "GL imported it as a timeline semaphore");
   } else {
      /* 不到共享栅栏时设备一侧的栅栏不再需要，导入成功的一半也一并放掉。 */
      stw_dxinterop_sync_release_shared(sync);

      if (why[0] == '\0') {
         snprintf(why, sizeof(why), "%s has no shared monitored fence",
                  stw_dxinterop_api_name(device->api));
      }
   }

   sync->selected = true;

   mesa_logi("device %p api=%s sync path %s (%s)", (void *)device,
             stw_dxinterop_api_name(device->api),
             stw_dxinterop_sync_path_name(sync->path), why);

   return true;
}

/* 共享栅栏：锁定方向。D3D 把点推到队列里，GL 在队列里等这一点。 */
static bool
stw_dxinterop_sync_lock_shared(struct stw_dxinterop_sync *sync,
                               struct gl_context *gl,
                               enum stw_dxinterop_reason *reason, char *detail,
                               size_t size)
{
   struct st_context *st = gl->st;
   struct pipe_context *pipe = st->pipe;
   uint64_t point;
   HRESULT hr;

   if (pipe->fence_server_sync == NULL) {
      STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_GL,
                              "the GL driver has no fence_server_sync (screen=%s)",
                              pipe->screen->get_name(pipe->screen));
   }

   if (!stw_dxinterop_point_next(sync->last_point, &point)) {
      STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_POINT,
                              "shared fence last_point=%llu, the next point would "
                              "reach UINT64_MAX and is refused",
                              (unsigned long long)sync->last_point);
   }

   stw_dxinterop_sync_enter(sync);
   hr = sync->context4->lpVtbl->Signal(sync->context4, sync->fence, point);
   if (SUCCEEDED(hr)) {
      /* 立即上下文可能把信号留在命令缓冲里。应用锁定之后不再调 D3D、只在 GL
       * 一侧阻塞时，GL 等的这一点永远不到。Flush 不等待，只提前交出已排的命令。 */
      sync->context4->lpVtbl->Flush(sync->context4);
   }
   stw_dxinterop_sync_leave(sync);

   if (FAILED(hr)) {
      STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_D3D,
                              "ID3D11DeviceContext4::Signal(fence=%p, point=%llu) "
                              "failed (hr=0x%08lx)",
                              (void *)sync->fence, (unsigned long long)point,
                              (unsigned long)hr);
   }

   sync->last_point = point;

   st_flush_bitmap_cache(st);
   pipe->fence_server_sync(pipe, sync->pipe_fence, point);

   return true;
}

/* 共享栅栏：解锁方向。GL 把点推到队列末尾并同步提交，D3D 在队列里等这一点。 */
static bool
stw_dxinterop_sync_unlock_shared(struct stw_dxinterop_sync *sync,
                                 struct gl_context *gl,
                                 enum stw_dxinterop_reason *reason, char *detail,
                                 size_t size)
{
   struct st_context *st = gl->st;
   struct pipe_context *pipe = st->pipe;
   uint64_t point;
   HRESULT hr;

   if (pipe->fence_server_signal == NULL) {
      STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_GL,
                              "the GL driver has no fence_server_signal (screen=%s)",
                              pipe->screen->get_name(pipe->screen));
   }

   if (!stw_dxinterop_point_next(sync->last_point, &point)) {
      STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_POINT,
                              "shared fence last_point=%llu, the next point would "
                              "reach UINT64_MAX and is refused",
                              (unsigned long long)sync->last_point);
   }

   /* fence_server_signal 在返回前同步提交，GL 此前的写入随信号交出。 */
   st_flush_bitmap_cache(st);
   pipe->fence_server_signal(pipe, sync->pipe_fence, point);
   sync->last_point = point;

   stw_dxinterop_sync_enter(sync);
   hr = sync->context4->lpVtbl->Wait(sync->context4, sync->fence, point);
   if (SUCCEEDED(hr)) {
      /* 与锁定方向同理：把排进去的等待交出去，应用此后在 D3D 一侧阻塞时不必
       * 依赖它自己再调一次 D3D。Flush 不等待。 */
      sync->context4->lpVtbl->Flush(sync->context4);
   }
   stw_dxinterop_sync_leave(sync);

   if (FAILED(hr)) {
      /* GL 一侧的点已经推上去，对象仍算锁定：应用可以再解锁一次，下一次的点
       * 更大，顺序不变。 */
      STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_D3D,
                              "ID3D11DeviceContext4::Wait(fence=%p, point=%llu) "
                              "failed (hr=0x%08lx); the GL already signaled this "
                              "point",
                              (void *)sync->fence, (unsigned long long)point,
                              (unsigned long)hr);
   }

   return true;
}

/* 事件查询：等到 D3D 此前的命令做完。三个 D3D 版本各有自己的查询对象。 */
static bool
stw_dxinterop_sync_wait_d3d(struct stw_dxinterop_sync *sync,
                            enum stw_dxinterop_reason *reason, char *detail,
                            size_t size)
{
   uint64_t start = GetTickCount64();
   HRESULT hr;

   switch (sync->device->api) {
   case STW_DXINTEROP_API_D3D11: {
      const D3D11_QUERY_DESC desc = { D3D11_QUERY_EVENT, 0 };

      if (sync->query11 == NULL) {
         stw_dxinterop_sync_enter(sync);
         hr = sync->device11->lpVtbl->CreateQuery(sync->device11, &desc,
                                                  &sync->query11);
         stw_dxinterop_sync_leave(sync);
         if (FAILED(hr) || sync->query11 == NULL) {
            sync->query11 = NULL;
            STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_D3D,
                                    "ID3D11Device::CreateQuery(D3D11_QUERY_EVENT) "
                                    "failed (hr=0x%08lx)",
                                    (unsigned long)hr);
         }
      }

      stw_dxinterop_sync_enter(sync);
      sync->context11->lpVtbl->Flush(sync->context11);
      sync->context11->lpVtbl->End(sync->context11,
                                   (ID3D11Asynchronous *)sync->query11);
      stw_dxinterop_sync_leave(sync);

      for (;;) {
         stw_dxinterop_sync_enter(sync);
         hr = sync->context11->lpVtbl->GetData(sync->context11,
                                               (ID3D11Asynchronous *)sync->query11,
                                               NULL, 0, 0);
         stw_dxinterop_sync_leave(sync);

         if (hr == S_OK)
            return true;
         if (hr != S_FALSE) {
            STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_D3D,
                                    "ID3D11DeviceContext::GetData(query=%p) "
                                    "returned hr=0x%08lx",
                                    (void *)sync->query11, (unsigned long)hr);
         }
         if (GetTickCount64() - start >= STW_DXINTEROP_SYNC_TIMEOUT_MS) {
            STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_TIMEOUT,
                                    "D3D11_QUERY_EVENT query=%p did not complete in "
                                    "%u ms",
                                    (void *)sync->query11,
                                    STW_DXINTEROP_SYNC_TIMEOUT_MS);
         }
         Sleep(1);
      }
   }
   case STW_DXINTEROP_API_D3D10: {
      const D3D10_QUERY_DESC desc = { D3D10_QUERY_EVENT, 0 };

      if (sync->query10 == NULL) {
         stw_dxinterop_sync_enter(sync);
         hr = sync->device10->lpVtbl->CreateQuery(sync->device10, &desc,
                                                  &sync->query10);
         stw_dxinterop_sync_leave(sync);
         if (FAILED(hr) || sync->query10 == NULL) {
            sync->query10 = NULL;
            STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_D3D,
                                    "ID3D10Device::CreateQuery(D3D10_QUERY_EVENT) "
                                    "failed (hr=0x%08lx)",
                                    (unsigned long)hr);
         }
      }

      stw_dxinterop_sync_enter(sync);
      sync->device10->lpVtbl->Flush(sync->device10);
      sync->query10->lpVtbl->End(sync->query10);
      stw_dxinterop_sync_leave(sync);

      for (;;) {
         stw_dxinterop_sync_enter(sync);
         hr = sync->query10->lpVtbl->GetData(sync->query10, NULL, 0, 0);
         stw_dxinterop_sync_leave(sync);

         if (hr == S_OK)
            return true;
         if (hr != S_FALSE) {
            STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_D3D,
                                    "ID3D10Query::GetData(query=%p) returned "
                                    "hr=0x%08lx",
                                    (void *)sync->query10, (unsigned long)hr);
         }
         if (GetTickCount64() - start >= STW_DXINTEROP_SYNC_TIMEOUT_MS) {
            STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_TIMEOUT,
                                    "D3D10_QUERY_EVENT query=%p did not complete in "
                                    "%u ms",
                                    (void *)sync->query10,
                                    STW_DXINTEROP_SYNC_TIMEOUT_MS);
         }
         Sleep(1);
      }
   }
   case STW_DXINTEROP_API_D3D9EX:
      if (sync->query9 == NULL) {
         hr = sync->device9->lpVtbl->CreateQuery(sync->device9, D3DQUERYTYPE_EVENT,
                                                 &sync->query9);
         if (FAILED(hr) || sync->query9 == NULL) {
            sync->query9 = NULL;
            STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_D3D,
                                    "IDirect3DDevice9::CreateQuery"
                                    "(D3DQUERYTYPE_EVENT) failed (hr=0x%08lx)",
                                    (unsigned long)hr);
         }
      }

      hr = sync->query9->lpVtbl->Issue(sync->query9, D3DISSUE_END);
      if (FAILED(hr)) {
         STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_D3D,
                                 "IDirect3DQuery9::Issue(D3DISSUE_END) failed "
                                 "(hr=0x%08lx)",
                                 (unsigned long)hr);
      }

      for (;;) {
         hr = sync->query9->lpVtbl->GetData(sync->query9, NULL, 0,
                                            D3DGETDATA_FLUSH);
         if (hr == S_OK)
            return true;
         if (hr != S_FALSE) {
            STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_D3D,
                                    "IDirect3DQuery9::GetData(query=%p) returned "
                                    "hr=0x%08lx",
                                    (void *)sync->query9, (unsigned long)hr);
         }
         if (GetTickCount64() - start >= STW_DXINTEROP_SYNC_TIMEOUT_MS) {
            STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_TIMEOUT,
                                    "D3DQUERYTYPE_EVENT query=%p did not complete "
                                    "in %u ms",
                                    (void *)sync->query9,
                                    STW_DXINTEROP_SYNC_TIMEOUT_MS);
         }
         Sleep(1);
      }
   case STW_DXINTEROP_API_NONE:
      break;
   }

   STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_PATH,
                           "device=%p api=%s has no event query",
                           (void *)sync->device,
                           stw_dxinterop_api_name(sync->device->api));
}

/* 事件查询：等到 GL 此前的命令做完。 */
static bool
stw_dxinterop_sync_wait_gl(struct stw_dxinterop_sync *sync, struct gl_context *gl,
                           enum stw_dxinterop_reason *reason, char *detail,
                           size_t size)
{
   struct st_context *st = gl->st;
   struct pipe_context *pipe = st->pipe;
   struct pipe_screen *screen = pipe->screen;
   struct pipe_fence_handle *fence = NULL;

   if (pipe->flush == NULL || screen->fence_finish == NULL) {
      STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_GL,
                              "the GL driver has no flush or fence_finish "
                              "(device=%p screen=%s)",
                              (void *)sync->device, screen->get_name(screen));
   }

   st_flush_bitmap_cache(st);
   pipe->flush(pipe, &fence, 0);
   if (fence == NULL) {
      STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_GL,
                              "the GL driver returned no fence from flush "
                              "(device=%p screen=%s)",
                              (void *)sync->device, screen->get_name(screen));
   }

   if (!screen->fence_finish(screen, pipe, fence, OS_TIMEOUT_INFINITE)) {
      screen->fence_reference(screen, &fence, NULL);
      STW_DXINTEROP_SYNC_FAIL(STW_DXINTEROP_REASON_SYNC_GL,
                              "the GL fence did not complete (screen=%s)",
                              screen->get_name(screen));
   }

   screen->fence_reference(screen, &fence, NULL);
   return true;
}

/* 第一次调用时建状态并选路，此后只返回。调用方已持状态的临界区。 */
static bool
stw_dxinterop_sync_ready(struct stw_dxinterop_sync *sync,
                         enum stw_dxinterop_reason *reason, char *detail,
                         size_t size)
{
   if (sync->selected)
      return sync->path != STW_DXINTEROP_SYNC_PATH_NONE;

   return stw_dxinterop_sync_select(sync, reason, detail, size);
}

bool
stw_dxinterop_sync_lock(struct stw_dxinterop_device *device, struct gl_context *gl,
                        int count, enum stw_dxinterop_reason *reason,
                        char *detail, size_t size)
{
   struct stw_dxinterop_sync *sync;
   bool ok;

   *reason = STW_DXINTEROP_REASON_NONE;
   detail[0] = '\0';

   if (!stw_dxinterop_sync_get(device, &sync, reason, detail, size))
      return false;

   EnterCriticalSection(&sync->mutex);
   if (!stw_dxinterop_sync_ready(sync, reason, detail, size)) {
      LeaveCriticalSection(&sync->mutex);
      return false;
   }

   if (sync->path == STW_DXINTEROP_SYNC_PATH_SHARED_FENCE)
      ok = stw_dxinterop_sync_lock_shared(sync, gl, reason, detail, size);
   else
      ok = stw_dxinterop_sync_wait_d3d(sync, reason, detail, size);

   if (ok && !sync->lock_logged) {
      if (sync->path == STW_DXINTEROP_SYNC_PATH_SHARED_FENCE)
         mesa_logi("lock: device=%p api=%s count=%d path=%s point=%llu",
                   (void *)device, stw_dxinterop_api_name(device->api), count,
                   stw_dxinterop_sync_path_name(sync->path),
                   (unsigned long long)sync->last_point);
      else
         mesa_logi("lock: device=%p api=%s count=%d path=%s", (void *)device,
                   stw_dxinterop_api_name(device->api), count,
                   stw_dxinterop_sync_path_name(sync->path));
      sync->lock_logged = true;
   }

   LeaveCriticalSection(&sync->mutex);
   return ok;
}

bool
stw_dxinterop_sync_unlock(struct stw_dxinterop_device *device, struct gl_context *gl,
                          int count, enum stw_dxinterop_reason *reason,
                          char *detail, size_t size)
{
   struct stw_dxinterop_sync *sync;
   bool ok;

   *reason = STW_DXINTEROP_REASON_NONE;
   detail[0] = '\0';

   if (!stw_dxinterop_sync_get(device, &sync, reason, detail, size))
      return false;

   EnterCriticalSection(&sync->mutex);
   if (!stw_dxinterop_sync_ready(sync, reason, detail, size)) {
      LeaveCriticalSection(&sync->mutex);
      return false;
   }

   if (sync->path == STW_DXINTEROP_SYNC_PATH_SHARED_FENCE)
      ok = stw_dxinterop_sync_unlock_shared(sync, gl, reason, detail, size);
   else
      ok = stw_dxinterop_sync_wait_gl(sync, gl, reason, detail, size);

   if (ok && !sync->unlock_logged) {
      if (sync->path == STW_DXINTEROP_SYNC_PATH_SHARED_FENCE)
         mesa_logi("unlock: device=%p api=%s count=%d path=%s point=%llu",
                   (void *)device, stw_dxinterop_api_name(device->api), count,
                   stw_dxinterop_sync_path_name(sync->path),
                   (unsigned long long)sync->last_point);
      else
         mesa_logi("unlock: device=%p api=%s count=%d path=%s", (void *)device,
                   stw_dxinterop_api_name(device->api), count,
                   stw_dxinterop_sync_path_name(sync->path));
      sync->unlock_logged = true;
   }

   LeaveCriticalSection(&sync->mutex);
   return ok;
}

void
stw_dxinterop_sync_forget(struct stw_dxinterop_device *device)
{
   struct stw_dxinterop_sync **link, *sync;

   stw_dxinterop_lock();
   for (link = &stw_dxinterop_sync_list; *link; link = &(*link)->next) {
      if ((*link)->device == device)
         break;
   }
   sync = *link;
   if (sync != NULL)
      *link = sync->next;
   stw_dxinterop_unlock();

   if (sync == NULL)
      return;

   /* 栅栏上的点与 D3D 一侧排着的 Wait 属于两边的设备。应用在关设备之前应当已经
    * 全部解锁并把两侧的队列排空；规范把未解锁就关设备列为未定义行为。这里只放
    * 本前端持有的引用。 */
   stw_dxinterop_sync_release_shared(sync);

   if (sync->query11 != NULL)
      sync->query11->lpVtbl->Release(sync->query11);
   if (sync->context11 != NULL)
      sync->context11->lpVtbl->Release(sync->context11);
   if (sync->query10 != NULL)
      sync->query10->lpVtbl->Release(sync->query10);
   if (sync->query9 != NULL)
      sync->query9->lpVtbl->Release(sync->query9);
   if (sync->multithread11 != NULL)
      sync->multithread11->lpVtbl->Release(sync->multithread11);
   if (sync->multithread10 != NULL)
      sync->multithread10->lpVtbl->Release(sync->multithread10);

   DeleteCriticalSection(&sync->mutex);
   free(sync);
}
