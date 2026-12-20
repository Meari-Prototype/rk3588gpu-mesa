/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9 互操作的 C 入口。
 *
 * 只在 Windows 编：D3D9 的设备是 COM 对象，其余平台没有。本文件只做三件事：从
 * IDirect3DDevice9 或 IDirect3DDevice9Ex 取适配器 LUID、加减 COM 引用。判定写在
 * rusticl_dx9.h 的纯函数里。
 *
 * IID_IDirect3D9Ex 取 SDK 头里的 DEFINE_GUID，不手抄：手抄的值与 SDK 不一致时
 * QueryInterface 恒返回 E_NOINTERFACE，编译期查不出来。initguid.h 放在 d3d9.h 之前。
 */
// 文档：CMP-FEAT-DX9

#include "rusticl_dx9.h"

#include <windows.h>
/* NTSTATUS 的 typedef 在 winternl.h 里（本机 SDK 放在 um 目录，第 51 行），d3dkmthk.h 依赖
 * 它；不先包含时 clang 把 "NTSTATUS (APIENTRY *…)" 当成返回函数的函数指针，整份头报错
 * [SDK: um\winternl.h 的 NTSTATUS；shared\d3dkmthk.h] */
#include <winternl.h>
#include <initguid.h>
#include <d3d9.h>
/* D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME 与 D3DKMT_CLOSEADAPTER 在 Windows SDK 的
 * shared\d3dkmthk.h 里（与 WDK 的同名头一致），不需要 WDK 的 um 目录
 * [SDK: shared/d3dkmthk.h]。两个函数的原型也在那里，但本文件按名字从
 * gdi32.dll 取，不用它们
 * [SDK: shared/d3dkmthk.h] */
#include <d3dkmthk.h>

#include <stdlib.h>
#include <string.h>

/* gdi32.dll 的两个入口。签名按 shared\d3dkmthk.h 的函数指针类型，第一个参数是指向结构的指针 */
typedef NTSTATUS(APIENTRY *dx9_open_adapter_fn)(
   D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME *);
typedef NTSTATUS(APIENTRY *dx9_close_adapter_fn)(const D3DKMT_CLOSEADAPTER *);

/* D3D9 设备取 LUID 的第二支：非 Ex 设备。
 *
 * 电脑实测：Direct3DCreate9 得到的 IDirect3D9 对 IID_IDirect3D9Ex 返回 E_NOINTERFACE
 * （0x80004002），非 Ex 设备的 GetDirect3D 返回的是同一个对象，也返回 E_NOINTERFACE，所以这一支
 * 走 GetAdapterIdentifier 的 DeviceName。
 *
 * D3DADAPTER_IDENTIFIER9::DeviceName 是 char[32]（ANSI），
 * D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME::DeviceName 是 WCHAR[32]，必须转一次；直接 memcpy
 * 得到的是字符间距为 0 的名字，函数返回 STATUS_UNSUCCESSFUL。电脑实测："\\.\DISPLAY1" 经这一支
 * 取到的 LUID 与 IDirect3D9Ex::GetAdapterLUID 相同。 */
static const char *
rusticl_dx9_luid_from_display_name(IDirect3D9 *d3d, uint32_t ordinal, LUID *out)
{
   D3DADAPTER_IDENTIFIER9 ident;
   WCHAR name[32];
   HMODULE gdi;
   dx9_open_adapter_fn open_adapter;
   dx9_close_adapter_fn close_adapter;
   D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME open;
   D3DKMT_CLOSEADAPTER close;
   NTSTATUS status;

   memset(&ident, 0, sizeof(ident));
   if (FAILED(d3d->lpVtbl->GetAdapterIdentifier(d3d, ordinal, 0, &ident)))
      return "IDirect3D9::GetAdapterIdentifier failed";

   if (MultiByteToWideChar(CP_ACP, 0, ident.DeviceName, -1, name,
                           (int)(sizeof(name) / sizeof(name[0]))) <= 0)
      return "MultiByteToWideChar failed on the adapter device name";

   /* gdi32 由 D3D9 已经带进进程；仍按名字查一次，取不到时写原因，不静态导入 */
   gdi = GetModuleHandleA("gdi32.dll");
   if (gdi == NULL)
      gdi = LoadLibraryA("gdi32.dll");
   if (gdi == NULL)
      return "gdi32.dll is not loaded";

   open_adapter =
      (dx9_open_adapter_fn)(void *)GetProcAddress(gdi,
                                                  "D3DKMTOpenAdapterFromGdiDisplayName");
   close_adapter = (dx9_close_adapter_fn)(void *)GetProcAddress(gdi,
                                                               "D3DKMTCloseAdapter");
   if (open_adapter == NULL || close_adapter == NULL)
      return "gdi32.dll does not export D3DKMTOpenAdapterFromGdiDisplayName and "
             "D3DKMTCloseAdapter";

   memset(&open, 0, sizeof(open));
   memcpy(open.DeviceName, name, sizeof(name));
   status = open_adapter(&open);
   if (status != 0)
      return "D3DKMTOpenAdapterFromGdiDisplayName failed";

   *out = open.AdapterLuid;

   /* 适配器句柄只为取 LUID 打开，取到就关。关闭失败不影响 LUID，返回值不判 */
   memset(&close, 0, sizeof(close));
   close.hAdapter = open.hAdapter;
   close_adapter(&close);

   return NULL;
}

const char *
rusticl_dx9_adapter_luid(uint32_t adapter_type, void *object, uint8_t *luid)
{
   const char *reason = rusticl_dx9_check_adapter_type_supported(adapter_type);
   if (reason != NULL)
      return reason;

   reason = rusticl_dx9_check_adapter_object((uint64_t)(uintptr_t)object);
   if (reason != NULL)
      return reason;

   IDirect3DDevice9 *device = (IDirect3DDevice9 *)object;
   IDirect3D9 *d3d = NULL;
   IDirect3D9Ex *d3d_ex = NULL;
   D3DDEVICE_CREATION_PARAMETERS params;
   LUID adapter_luid;
   HRESULT hr;

   /* 适配器序号从设备问：GetCreationParameters 不依赖 IDirect3D9Ex，两支共用
    * [参考: IDirect3DDevice9::GetCreationParameters 文档] */
   hr = device->lpVtbl->GetCreationParameters(device, &params);
   if (FAILED(hr))
      return "IDirect3DDevice9::GetCreationParameters failed";

   hr = device->lpVtbl->GetDirect3D(device, &d3d);
   if (FAILED(hr) || d3d == NULL)
      return "IDirect3DDevice9::GetDirect3D failed";

   /* 第一支：Ex 对象。电脑实测 Direct3DCreate9Ex 的 IDirect3D9Ex 对它返回 S_OK
    * [参考: IDirect3D9Ex::GetAdapterLUID 文档] */
   hr = d3d->lpVtbl->QueryInterface(d3d, &IID_IDirect3D9Ex, (void **)&d3d_ex);
   if (SUCCEEDED(hr) && d3d_ex != NULL) {
      hr = d3d_ex->lpVtbl->GetAdapterLUID(d3d_ex, params.AdapterOrdinal,
                                         &adapter_luid);
      d3d_ex->lpVtbl->Release(d3d_ex);
      d3d->lpVtbl->Release(d3d);
      if (FAILED(hr))
         return "IDirect3D9Ex::GetAdapterLUID failed";
   } else {
      /* 第二支：非 Ex 对象。设备名从同一 ordinal 的 GetAdapterIdentifier 取 */
      reason =
         rusticl_dx9_luid_from_display_name(d3d, params.AdapterOrdinal, &adapter_luid);
      d3d->lpVtbl->Release(d3d);
      if (reason != NULL)
         return reason;
   }

   reason = rusticl_dx9_check_luid((uint32_t)adapter_luid.LowPart,
                                   (uint32_t)adapter_luid.HighPart);
   if (reason != NULL)
      return reason;

   rusticl_dx9_luid_store((uint32_t)adapter_luid.LowPart,
                          (uint32_t)adapter_luid.HighPart, luid);

   return NULL;
}

void
rusticl_dx9_retain_object(void *object)
{
   if (object != NULL) {
      IUnknown *unk = (IUnknown *)object;
      unk->lpVtbl->AddRef(unk);
   }
}

void
rusticl_dx9_release_object(void *object)
{
   if (object != NULL) {
      IUnknown *unk = (IUnknown *)object;
      unk->lpVtbl->Release(unk);
   }
}

/* 取表面描述。D3DSURFACE_DESC 的 Format、Pool、Width、Height 与多重采样类型、
 * 用途原样抄进结构；日志与判定只读这几个 */
const char *
rusticl_dx9_surface_desc(void *surface, struct rusticl_dx9_surface_info *info)
{
   IDirect3DSurface9 *surf = (IDirect3DSurface9 *)surface;
   D3DSURFACE_DESC desc;
   HRESULT hr;

   if (surface == NULL)
      return "D3D9 media surface pointer is NULL";

   if (info == NULL)
      return "surface description output pointer is NULL";

   memset(info, 0, sizeof(*info));
   memset(&desc, 0, sizeof(desc));

   hr = surf->lpVtbl->GetDesc(surf, &desc);
   if (FAILED(hr))
      return "IDirect3DSurface9::GetDesc failed";

   info->format = (uint32_t)desc.Format;
   info->pool = (uint32_t)desc.Pool;
   info->width = desc.Width;
   info->height = desc.Height;
   info->multisample_type = (uint32_t)desc.MultiSampleType;
   info->usage = desc.Usage;
   return NULL;
}

/* 取设备对象的 IDirect3DDevice9 指针，用来比两个设备是不是同一个对象：应用交给
 * CL_CONTEXT_ADAPTER_D3D9EX_KHR 的可以是 IDirect3DDevice9Ex，指针值不一定与
 * GetDevice 回的一样，两边按同一个 IID 再问一次才能比。IDirect3DDevice9Ex 继承
 * IDirect3DDevice9，对一个 Ex 对象问 IID_IDirect3DDevice9 也成功
 * [SDK: shared/d3d9.h 的 IDirect3DDevice9] */
static IUnknown *
rusticl_dx9_device_identity(IUnknown *object)
{
   IUnknown *identity = NULL;

   if (FAILED(object->lpVtbl->QueryInterface(object, &IID_IDirect3DDevice9,
                                             (void **)&identity)))
      return NULL;
   return identity;
}

/* 表面是不是 device 建的。IDirect3DSurface9 继承 IDirect3DResource9，GetDevice 回建它的
 * 设备并加一次引用；没有失败返回 [SDK: shared/d3d9.h 的 IDirect3DResource9] */
const char *
rusticl_dx9_check_surface_device(void *surface, void *device)
{
   IDirect3DResource9 *res = (IDirect3DResource9 *)surface;
   IDirect3DDevice9 *owner = NULL;
   IUnknown *a;
   IUnknown *b;
   const char *reason = NULL;

   if (surface == NULL)
      return "D3D9 media surface pointer is NULL";

   if (device == NULL)
      return "D3D9 device of the context is NULL";

   res->lpVtbl->GetDevice(res, &owner);
   if (owner == NULL)
      return "IDirect3DResource9::GetDevice returned no device";

   a = rusticl_dx9_device_identity((IUnknown *)owner);
   b = rusticl_dx9_device_identity((IUnknown *)device);
   owner->lpVtbl->Release(owner);

   if (a == NULL || b == NULL)
      reason = "QueryInterface(IDirect3DDevice9) failed on the surface device "
               "or the context device";
   else if (a != b)
      reason = "the surface was created by another D3D9 device than the "
               "adapter of the context";

   if (a != NULL)
      a->lpVtbl->Release(a);
   if (b != NULL)
      b->lpVtbl->Release(b);
   return reason;
}

/* ---- acquire 与 release 的同步 ------------------------------------------------ */

/* 一个 CL 上下文的同步状态：上下文那台 IDirect3DDevice9 与一个惰性建的事件查询对象。
 * calloc 清零的 SRWLOCK 即 SRWLOCK_INIT [SDK: um/synchapi.h 的 SRWLOCK_INIT] */
struct rusticl_dx9_sync {
   SRWLOCK lock;
   IDirect3DDevice9 *device;
   IDirect3DQuery9 *event_query;
};

int
rusticl_dx9_sync_init(void *device_ptr, struct rusticl_dx9_sync **out_sync,
                      const char **out_reason, uint32_t *out_hresult)
{
   IDirect3DDevice9 *device = (IDirect3DDevice9 *)device_ptr;
   struct rusticl_dx9_sync *sync;

   if (out_sync == NULL)
      return -1;

   *out_sync = NULL;
   if (out_reason != NULL)
      *out_reason = NULL;
   if (out_hresult != NULL)
      *out_hresult = 0;

   if (device == NULL) {
      if (out_reason != NULL)
         *out_reason = "D3D9 device pointer is NULL";
      return -1;
   }

   sync = (struct rusticl_dx9_sync *)calloc(1, sizeof(*sync));
   if (sync == NULL) {
      if (out_reason != NULL)
         *out_reason = "out of memory for the interop sync state";
      return -1;
   }

   /* 状态比 CL 上下文里的那份设备引用活得久也照样能用：这里自己持一份 */
   device->lpVtbl->AddRef(device);
   sync->device = device;
   *out_sync = sync;
   return 0;
}

void
rusticl_dx9_sync_destroy(struct rusticl_dx9_sync *sync)
{
   if (sync == NULL)
      return;

   if (sync->event_query != NULL)
      sync->event_query->lpVtbl->Release(sync->event_query);

   if (sync->device != NULL)
      sync->device->lpVtbl->Release(sync->device);

   free(sync);
}

void
rusticl_dx9_sync_lock(struct rusticl_dx9_sync *sync)
{
   if (sync != NULL)
      AcquireSRWLockExclusive(&sync->lock);
}

void
rusticl_dx9_sync_unlock(struct rusticl_dx9_sync *sync)
{
   if (sync != NULL)
      ReleaseSRWLockExclusive(&sync->lock);
}

/* 事件查询：Issue(D3DISSUE_END) 之后，此前的 D3D9 命令排在这个查询点之前；
 * GetData 带 D3DGETDATA_FLUSH，S_OK 就是都做完了。S_FALSE 表示还没到，隔 1 毫秒再问；
 * 设备丢失时返回 D3DERR_DEVICELOST，按失败返回。查询对象第一次调用时建一次，随状态一起毁
 * [SDK: shared/d3d9.h 的 IDirect3DQuery9、D3DQUERYTYPE_EVENT、D3DGETDATA_FLUSH]. */
int
rusticl_dx9_sync_drain(struct rusticl_dx9_sync *sync, uint32_t *hresult)
{
   HRESULT hr;

   if (hresult != NULL)
      *hresult = 0;

   if (sync == NULL || sync->device == NULL)
      return -1;

   if (sync->event_query == NULL) {
      hr = sync->device->lpVtbl->CreateQuery(sync->device, D3DQUERYTYPE_EVENT,
                                             &sync->event_query);
      if (FAILED(hr) || sync->event_query == NULL) {
         sync->event_query = NULL;
         if (hresult != NULL)
            *hresult = (uint32_t)hr;
         return -1;
      }
   }

   hr = sync->event_query->lpVtbl->Issue(sync->event_query, D3DISSUE_END);
   if (FAILED(hr)) {
      if (hresult != NULL)
         *hresult = (uint32_t)hr;
      return -1;
   }

   for (;;) {
      hr = sync->event_query->lpVtbl->GetData(sync->event_query, NULL, 0,
                                              D3DGETDATA_FLUSH);
      if (hr == S_OK)
         return 0;

      if (hr != S_FALSE) {
         /* 设备丢了或查询坏了：再等也没有结果 */
         if (hresult != NULL)
            *hresult = (uint32_t)hr;
         return -1;
      }

      Sleep(1);
   }
}

/* ---- CPU 暂存的拷贝（第二期） ------------------------------------------------ */

/* 一个拷贝式对象。app 是应用的表面（一份引用），staging 是 SYSTEMMEM 的暂存表面（本结构
 * 建，一份引用）。width、height 是表面的宽高，bytes_per_pixel 与 plan 用到的那一行相同 */
struct rusticl_dx9_copy {
   IDirect3DSurface9 *app;
   IDirect3DSurface9 *staging;
   uint32_t format;
   uint32_t plane;
   uint32_t width;
   uint32_t height;
   uint32_t bytes_per_pixel;
   uint32_t pool;
};

const char *
rusticl_dx9_copy_create_staging(void *device_ptr, void *surface,
                                uint32_t format, uint32_t plane, uint32_t width,
                                uint32_t height,
                                struct rusticl_dx9_copy **out_copy,
                                uint32_t *out_hresult)
{
   IDirect3DDevice9 *device = (IDirect3DDevice9 *)device_ptr;
   IDirect3DSurface9 *surf = (IDirect3DSurface9 *)surface;
   D3DSURFACE_DESC desc;
   IDirect3DSurface9 *staging = NULL;
   struct rusticl_dx9_copy *copy;
   HRESULT hr;

   if (out_hresult != NULL)
      *out_hresult = 0;
   if (out_copy == NULL)
      return "staging output pointer is NULL";
   *out_copy = NULL;

   if (device == NULL || surf == NULL)
      return "D3D9 device or surface is NULL";

   memset(&desc, 0, sizeof(desc));
   hr = surf->lpVtbl->GetDesc(surf, &desc);
   if (FAILED(hr)) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "IDirect3DSurface9::GetDesc failed on the media surface";
   }

   /* 色度平面排在亮度之后，偏移由 D3D9 运行时按它自己的对齐摆放，主机侧拿不到这个值：
    * NV12 的平面 1 不走拷贝式路径，只收共享句柄那条（零拷贝）。原因里写清楚，上板看日志
    * 就知道是哪一种被拒 */
   if (format == RUSTICL_DX9_FMT_NV12 && plane != 0)
      return "the chroma plane of an NV12 surface starts at an offset the "
             "system-memory staging surface does not expose, only luma (plane "
             "0) is copied through it";

   if (rusticl_dx9_plane_bytes_per_pixel(format, plane) == 0)
      return "the D3D9 format has no known pixel size";

   /* 暂存表面用 SYSTEMMEM 的离屏表面：可锁，也能当 GetRenderTargetData 的目标。大小与格式
    * 照应用表面（不是照平面），这样 UpdateSurface 的同格式、同大小两条前提恒成立
    * [SDK: shared/d3d9.h 的 IDirect3DDevice9::CreateOffscreenPlainSurface、
    * IDirect3DDevice9::UpdateSurface] */
   hr = device->lpVtbl->CreateOffscreenPlainSurface(device, desc.Width,
                                                    desc.Height, desc.Format,
                                                    D3DPOOL_SYSTEMMEM, &staging,
                                                    NULL);
   if (FAILED(hr) || staging == NULL) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "IDirect3DDevice9::CreateOffscreenPlainSurface refused the "
             "system-memory staging surface";
   }

   copy = (struct rusticl_dx9_copy *)calloc(1, sizeof(*copy));
   if (copy == NULL) {
      staging->lpVtbl->Release(staging);
      return "out of memory for the staging copy state";
   }

   surf->lpVtbl->AddRef(surf);
   copy->app = surf;
   copy->staging = staging;
   copy->format = format;
   copy->plane = plane;
   copy->width = width;
   copy->height = height;
   copy->bytes_per_pixel = rusticl_dx9_plane_bytes_per_pixel(format, plane);
   copy->pool = (uint32_t)desc.Pool;

   *out_copy = copy;
   return NULL;
}

void
rusticl_dx9_copy_destroy(struct rusticl_dx9_copy *copy)
{
   if (copy == NULL)
      return;
   if (copy->staging != NULL)
      copy->staging->lpVtbl->Release(copy->staging);
   if (copy->app != NULL)
      copy->app->lpVtbl->Release(copy->app);
   free(copy);
}

uint64_t
rusticl_dx9_copy_host_size(const struct rusticl_dx9_copy *copy)
{
   struct rusticl_dx9_copy_plan plan;

   if (copy == NULL)
      return 0;
   if (rusticl_dx9_copy_plan(copy->format, copy->plane, copy->width,
                             copy->height, &plan) != NULL)
      return 0;
   return plan.total_bytes;
}

static const char *
rusticl_dx9_copy_check(struct rusticl_dx9_sync *sync,
                       struct rusticl_dx9_copy *copy)
{
   if (sync == NULL || sync->device == NULL)
      return "the D3D9 interop sync state has no device to copy on";
   if (copy == NULL || copy->staging == NULL || copy->app == NULL)
      return "the D3D9 copy state is NULL";
   return NULL;
}

/* 按行分块地搬：src/dst 各自的行距，一块最多 plan->chunk_rows 行，块内逐行 memcpy。
 * 分块的用处是一次只碰一块内存，主机缓冲不必整份常驻缓存 */
static void
rusticl_dx9_copy_rows(uint8_t *dst, uint64_t dst_pitch, const uint8_t *src,
                      uint64_t src_pitch,
                      const struct rusticl_dx9_copy_plan *plan)
{
   for (uint32_t chunk = 0; chunk < plan->chunks; chunk++) {
      uint32_t first_row = chunk * plan->chunk_rows;
      uint32_t rows_here = plan->rows - first_row;

      if (rows_here > plan->chunk_rows)
         rows_here = plan->chunk_rows;

      for (uint32_t row = 0; row < rows_here; row++) {
         uint32_t at = first_row + row;

         memcpy(dst + (uint64_t)at * dst_pitch, src + (uint64_t)at * src_pitch,
                (size_t)plan->row_bytes);
      }
   }
}

const char *
rusticl_dx9_copy_download(struct rusticl_dx9_sync *sync,
                          struct rusticl_dx9_copy *copy, void *host,
                          uint64_t host_size, uint32_t *out_hresult)
{
   struct rusticl_dx9_copy_plan plan;
   D3DLOCKED_RECT locked;
   IDirect3DSurface9 *source;
   const char *reason;
   HRESULT hr;

   if (out_hresult != NULL)
      *out_hresult = 0;

   reason = rusticl_dx9_copy_check(sync, copy);
   if (reason != NULL)
      return reason;

   reason = rusticl_dx9_copy_plan(copy->format, copy->plane, copy->width,
                                  copy->height, &plan);
   if (reason != NULL)
      return reason;

   if (host == NULL || host_size < plan.total_bytes)
      return "host buffer is smaller than the plane";

   /* 读回：DEFAULT 池的渲染目标只能用 GetRenderTargetData 拿到 SYSTEMMEM 的暂存表面
    * [参考: IDirect3DDevice9::GetRenderTargetData 文档]；SYSTEMMEM 的表面本来就能锁，
    * 直接锁它，不再绕一次 */
   if (copy->pool == RUSTICL_DX9_POOL_SYSTEMMEM) {
      source = copy->app;
   } else {
      hr = sync->device->lpVtbl->GetRenderTargetData(sync->device, copy->app,
                                                     copy->staging);
      if (FAILED(hr)) {
         if (out_hresult != NULL)
            *out_hresult = (uint32_t)hr;
         return "IDirect3DDevice9::GetRenderTargetData failed on the media "
                "surface";
      }
      source = copy->staging;
   }

   memset(&locked, 0, sizeof(locked));
   hr = source->lpVtbl->LockRect(source, &locked, NULL, D3DLOCK_READONLY);
   if (FAILED(hr) || locked.pBits == NULL) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "IDirect3DSurface9::LockRect(D3DLOCK_READONLY) failed on the "
             "staging surface";
   }

   if ((uint64_t)locked.Pitch < plan.row_bytes) {
      source->lpVtbl->UnlockRect(source);
      return "locked row pitch is smaller than one row of the plane";
   }

   rusticl_dx9_copy_rows((uint8_t *)host, plan.row_bytes,
                         (const uint8_t *)locked.pBits, (uint64_t)locked.Pitch,
                         &plan);

   source->lpVtbl->UnlockRect(source);
   return NULL;
}

const char *
rusticl_dx9_copy_upload(struct rusticl_dx9_sync *sync,
                        struct rusticl_dx9_copy *copy, const void *host,
                        uint64_t host_size, uint32_t *out_hresult)
{
   struct rusticl_dx9_copy_plan plan;
   D3DLOCKED_RECT locked;
   IDirect3DSurface9 *target;
   const char *reason;
   HRESULT hr;

   if (out_hresult != NULL)
      *out_hresult = 0;

   reason = rusticl_dx9_copy_check(sync, copy);
   if (reason != NULL)
      return reason;

   reason = rusticl_dx9_copy_plan(copy->format, copy->plane, copy->width,
                                  copy->height, &plan);
   if (reason != NULL)
      return reason;

   if (host == NULL || host_size < plan.total_bytes)
      return "host buffer is smaller than the plane";

   /* 写回：SYSTEMMEM 的表面直接写自己；DEFAULT 池的表面写暂存表面再 UpdateSurface
    * [SDK: shared/d3d9.h 的 IDirect3DDevice9::UpdateSurface] */
   target = copy->pool == RUSTICL_DX9_POOL_SYSTEMMEM ? copy->app : copy->staging;

   memset(&locked, 0, sizeof(locked));
   hr = target->lpVtbl->LockRect(target, &locked, NULL, 0);
   if (FAILED(hr) || locked.pBits == NULL) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "IDirect3DSurface9::LockRect failed on the staging surface";
   }

   if ((uint64_t)locked.Pitch < plan.row_bytes) {
      target->lpVtbl->UnlockRect(target);
      return "locked row pitch is smaller than one row of the plane";
   }

   rusticl_dx9_copy_rows((uint8_t *)locked.pBits, (uint64_t)locked.Pitch,
                         (const uint8_t *)host, plan.row_bytes, &plan);

   target->lpVtbl->UnlockRect(target);

   if (copy->pool == RUSTICL_DX9_POOL_SYSTEMMEM)
      return NULL;

   hr = sync->device->lpVtbl->UpdateSurface(sync->device, copy->staging, NULL,
                                            copy->app, NULL);
   if (FAILED(hr)) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "IDirect3DDevice9::UpdateSurface failed on the media surface";
   }

   return NULL;
}
