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
 * WGL_NV_DX_interop 的副本路线。
 *
 * 不可共享的资源在同一台 D3D 设备上建一份同描述的副本，副本带共享句柄，由入
 * 口按零拷贝路线导入并绑到应用的 GL 名字：不带共享标志的 D3D11/10 二维纹理
 * （含立方体、二维数组与交换链后备缓冲），以及 D3D9Ex 的渲染目标表面与渲染目
 * 标纹理。GL 一侧只看到副本，锁定时把原资源复制到副本，解锁时把副本复制回原
 * 资源。
 *
 * 两条方向都排在同步的外侧：锁定方向先复制再推栅栏点，解锁方向先等栅栏点再
 * 复制。因此 D3D 一侧要用的内容在它拿到资源之前已经就位，GL 一侧写的副本在 GL
 * 交出资源之前已经被复制回去。排法见 stw_ext_dxinterop.c 的
 * wglDXLockObjectsNV 与 wglDXUnlockObjectsNV。
 *
 * D3D11 与 D3D10 用 CopyResource 整份复制；立方体的副本是不带 TEXTURECUBE 的
 * 6×n 层二维数组，对每级每层用 CopySubresourceRegion 各复制一次。D3D9Ex 用
 * StretchRect(D3DTEXF_NONE) 每级复制一次，表面组合在注册阶段就按允许表判过，
 * 不等到锁定。
 *
 * D3D11 的副本同时带 SHARED 与 SHARED_NTHANDLE。两个位都要的原因有两处：电脑上
 * NVIDIA 驱动的实测是只带 SHARED_NTHANDLE 时 CreateTexture2D 返回 E_INVALIDARG
 * （0x80070057）；本项目 D3D UMD 的共享路径也要求 MiscFlags 带 SHARED
 * （UmdPolicy.h 的 SharedRejectFor 对不带 SHARED 与 SHARED_KEYEDMUTEX 的资源按
 * 非共享处理，SharedAllocShapeOk 再判二维、级数、层数与采样数）。D3D10 的头里
 * 没有 SHARED_NTHANDLE，副本只用 SHARED 取全局句柄；D3D9Ex 的副本在建资源时经
 * pSharedHandle 取全局句柄。
 *
 * 副本的结构只有本文件与入口用到，因此声明写在 stw_ext_dxinterop.c，本文件不
 * 另建头文件。
 */

#include "util/log.h"

#include <windows.h>

#include <initguid.h>
#include <d3d11_4.h>
#include <d3d10.h>
#include <d3d9.h>
#include <dxgi.h>
#include <dxgi1_2.h>

#include <stdio.h>
#include <stdlib.h>

#include "stw_ext_dxinterop.h"
#include "stw_dxinterop_rules.h"

/* 一台互操作设备的立即上下文与多线程保护。复制与同步用同一台设备的上下文，
 * 但两者的状态表分开：同步表在选路时建栅栏，本表不建任何会等待 GPU 的对象。
 * 多线程保护没打开时的警告在同步路线选路时写一行（同一台设备的同一条原因只写
 * 一次），本文件不重复写。 */
struct stw_dxinterop_copy_device {
   struct stw_dxinterop_device *device;

   /* D3D11 的立即上下文；D3D10 的设备本身就是立即上下文；D3D9Ex 的设备接口。 */
   ID3D11DeviceContext *context11;
   ID3D10Device *device10;
   IDirect3DDevice9 *device9;

   /* 设备没有多线程接口时为 NULL，Enter/Leave 不成对调用。 */
   ID3D11Multithread *multithread11;
   ID3D10Multithread *multithread10;

   /* 让同一台设备上的两次复制串行。 */
   CRITICAL_SECTION mutex;

   struct stw_dxinterop_copy_device *next;
};

/* 一个已注册对象的副本路线的状态。 */
struct stw_dxinterop_copy {
   enum stw_dxinterop_api api;
   enum stw_dxinterop_copy_op op;
   /* 副本的句柄种类：D3D11 为 NT，D3D10 与 D3D9Ex 为全局句柄。 */
   enum stw_dxinterop_handle handle_kind;
   bool cube;
   unsigned mip_levels;
   unsigned array_size;
   /* 副本的 D3D 绑定标志，导入时按它给 pipe 资源的用途。 */
   unsigned bind_flags;

   /* 原资源。建副本时取一份引用，注销时放掉。 */
   ID3D11Texture2D *src11;
   ID3D10Texture2D *src10;
   IDirect3DSurface9 *src9_surface;
   IDirect3DTexture9 *src9_texture;

   /* 副本。注销时放掉。 */
   ID3D11Texture2D *dst11;
   ID3D10Texture2D *dst10;
   IDirect3DSurface9 *dst9_surface;
   IDirect3DTexture9 *dst9_texture;
};

static struct stw_dxinterop_copy_device *stw_dxinterop_copy_devices;

/* 本模块的拒绝：写原因枚举与一段带取值的说明，由入口写进日志并取错误码。 */
#define STW_DXINTEROP_COPY_FAIL(why, ...)                                      \
   do {                                                                        \
      *reason = (why);                                                         \
      snprintf(detail, size, __VA_ARGS__);                                     \
      return false;                                                            \
   } while (0)

/* 取这台设备的复制状态，没有时建一个。查表与建表只持进程级的锁，返回之后调用
 * 方自己取状态的临界区。 */
static bool
stw_dxinterop_copy_device_get(struct stw_dxinterop_device *device,
                              struct stw_dxinterop_copy_device **out,
                              enum stw_dxinterop_reason *reason, char *detail,
                              size_t size)
{
   struct stw_dxinterop_copy_device *state;

   stw_dxinterop_lock();
   for (state = stw_dxinterop_copy_devices; state; state = state->next) {
      if (state->device == device)
         break;
   }

   if (state == NULL) {
      state = calloc(1, sizeof(*state));
      if (state != NULL) {
         InitializeCriticalSection(&state->mutex);
         state->device = device;
         state->next = stw_dxinterop_copy_devices;
         stw_dxinterop_copy_devices = state;
      }
   }
   stw_dxinterop_unlock();

   if (state == NULL) {
      STW_DXINTEROP_COPY_FAIL(STW_DXINTEROP_REASON_COPY_CREATE,
                              "allocate %zu bytes for the copy state of device=%p",
                              sizeof(*state), (void *)device);
   }

   *out = state;
   return true;
}

/* 第一次用到时取立即上下文与多线程接口。调用方已持状态的临界区。 */
static bool
stw_dxinterop_copy_ensure(struct stw_dxinterop_copy_device *state,
                          enum stw_dxinterop_reason *reason, char *detail,
                          size_t size)
{
   struct stw_dxinterop_device *device = state->device;
   HRESULT hr = S_OK;

   if (state->context11 != NULL || state->device10 != NULL ||
       state->device9 != NULL)
      return true;

   switch (device->api) {
   case STW_DXINTEROP_API_D3D11: {
      ID3D11Device *device11 = (ID3D11Device *)device->device;

      device11->lpVtbl->GetImmediateContext(device11, &state->context11);
      if (state->context11 == NULL)
         STW_DXINTEROP_COPY_FAIL(
            STW_DXINTEROP_REASON_COPY_CREATE,
            "ID3D11Device::GetImmediateContext returned NULL (device=%p)",
            (void *)device);

      hr = device->device->lpVtbl->QueryInterface(
         device->device, &IID_ID3D11Multithread, (void **)&state->multithread11);
      if (FAILED(hr))
         state->multithread11 = NULL;
      return true;
   }
   case STW_DXINTEROP_API_D3D10:
      state->device10 = (ID3D10Device *)device->device;
      hr = device->device->lpVtbl->QueryInterface(
         device->device, &IID_ID3D10Multithread, (void **)&state->multithread10);
      if (FAILED(hr))
         state->multithread10 = NULL;
      return true;
   case STW_DXINTEROP_API_D3D9EX:
      state->device9 = (IDirect3DDevice9 *)device->device;
      return true;
   case STW_DXINTEROP_API_NONE:
      break;
   }

   STW_DXINTEROP_COPY_FAIL(STW_DXINTEROP_REASON_COPY_CREATE,
                           "device=%p api=%s cannot copy", (void *)device,
                           stw_dxinterop_api_name(device->api));
}

/* 调立即上下文前后进互斥。设备没有多线程保护时这两个调用没有作用，保留它们，
 * 代码路径只有一条。 */
static void
stw_dxinterop_copy_enter(struct stw_dxinterop_copy_device *state)
{
   if (state->multithread11 != NULL)
      state->multithread11->lpVtbl->Enter(state->multithread11);
   else if (state->multithread10 != NULL)
      state->multithread10->lpVtbl->Enter(state->multithread10);
}

static void
stw_dxinterop_copy_leave(struct stw_dxinterop_copy_device *state)
{
   if (state->multithread11 != NULL)
      state->multithread11->lpVtbl->Leave(state->multithread11);
   else if (state->multithread10 != NULL)
      state->multithread10->lpVtbl->Leave(state->multithread10);
}

/* D3DCAPS9 的读取结果。取失败时 read 为假、hr 说明原因；取到时 devcaps2 是
 * DevCaps2 的值。日志按这两种情况分别写取值。 */
struct stw_dxinterop_copy_caps {
   bool read;
   HRESULT hr;
   unsigned devcaps2;
};

/* 读 D3D9 设备的 D3DCAPS9，并回答它是否支持从纹理表面 StretchRect
 * （D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES）。取不到能力时按不支持处理，另
 * 有一项原因写进拒绝日志，不按"可能有"处理。 */
static bool
stw_dxinterop_copy_read_caps(struct stw_dxinterop_device *device,
                             struct stw_dxinterop_copy_caps *caps)
{
   IDirect3DDevice9 *device9 = (IDirect3DDevice9 *)device->device;
   D3DCAPS9 d3d_caps;

   caps->read = false;
   caps->hr = E_FAIL;
   caps->devcaps2 = 0;

   memset(&d3d_caps, 0, sizeof(d3d_caps));
   caps->hr = device9->lpVtbl->GetDeviceCaps(device9, &d3d_caps);
   if (FAILED(caps->hr))
      return false;

   caps->read = true;
   caps->devcaps2 = d3d_caps.DevCaps2;

   return (d3d_caps.DevCaps2 & D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES) != 0;
}

/* 取副本的 NT 句柄。句柄由 IDXGIResource1 交出，调用方导入之后自己关闭。 */
static bool
stw_dxinterop_copy_take_nt_handle(IUnknown *resource, HANDLE *handle,
                                  const char **what, HRESULT *hr_out)
{
   IDXGIResource1 *dxgi_resource1 = NULL;
   HRESULT hr;

   hr = resource->lpVtbl->QueryInterface(resource, &IID_IDXGIResource1,
                                         (void **)&dxgi_resource1);
   if (FAILED(hr) || dxgi_resource1 == NULL) {
      *what = "QueryInterface(IDXGIResource1)";
      *hr_out = hr;
      return false;
   }

   hr = dxgi_resource1->lpVtbl->CreateSharedHandle(
      dxgi_resource1, NULL,
      DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, NULL, handle);
   dxgi_resource1->lpVtbl->Release(dxgi_resource1);
   if (FAILED(hr) || *handle == NULL) {
      *what = "IDXGIResource1::CreateSharedHandle";
      *hr_out = FAILED(hr) ? hr : E_FAIL;
      return false;
   }

   return true;
}

/* 取副本的全局句柄。全局句柄不持引用、不能关闭也不能复制。 */
static bool
stw_dxinterop_copy_take_kmt_handle(IUnknown *resource, HANDLE *handle,
                                   const char **what, HRESULT *hr_out)
{
   IDXGIResource *dxgi_resource = NULL;
   HRESULT hr;

   hr = resource->lpVtbl->QueryInterface(resource, &IID_IDXGIResource,
                                         (void **)&dxgi_resource);
   if (FAILED(hr) || dxgi_resource == NULL) {
      *what = "QueryInterface(IDXGIResource)";
      *hr_out = hr;
      return false;
   }

   hr = dxgi_resource->lpVtbl->GetSharedHandle(dxgi_resource, handle);
   dxgi_resource->lpVtbl->Release(dxgi_resource);
   if (FAILED(hr) || *handle == NULL) {
      *what = "IDXGIResource::GetSharedHandle";
      *hr_out = FAILED(hr) ? hr : E_FAIL;
      return false;
   }

   return true;
}

/* 放掉副本结构里的全部 COM 引用。建副本失败与注销都经这里。 */
static void
stw_dxinterop_copy_release(struct stw_dxinterop_copy *copy)
{
   if (copy->src11 != NULL)
      copy->src11->lpVtbl->Release(copy->src11);
   if (copy->src10 != NULL)
      copy->src10->lpVtbl->Release(copy->src10);
   if (copy->src9_surface != NULL)
      copy->src9_surface->lpVtbl->Release(copy->src9_surface);
   if (copy->src9_texture != NULL)
      copy->src9_texture->lpVtbl->Release(copy->src9_texture);
   if (copy->dst11 != NULL)
      copy->dst11->lpVtbl->Release(copy->dst11);
   if (copy->dst10 != NULL)
      copy->dst10->lpVtbl->Release(copy->dst10);
   if (copy->dst9_surface != NULL)
      copy->dst9_surface->lpVtbl->Release(copy->dst9_surface);
   if (copy->dst9_texture != NULL)
      copy->dst9_texture->lpVtbl->Release(copy->dst9_texture);

   free(copy);
}

/* 在设备上建 D3D11 的副本并取 NT 句柄。 */
static bool
stw_dxinterop_copy_create_d3d11(struct stw_dxinterop_device *device,
                                IUnknown *resource,
                                const struct stw_dxinterop_copy_plan *plan,
                                struct stw_dxinterop_copy *copy, HANDLE *handle,
                                enum stw_dxinterop_reason *reason, char *detail,
                                size_t size)
{
   ID3D11Device *device11 = (ID3D11Device *)device->device;
   D3D11_TEXTURE2D_DESC desc;
   const char *what = NULL;
   HRESULT hr;

   copy->handle_kind = STW_DXINTEROP_HANDLE_NT;

   memset(&desc, 0, sizeof(desc));
   desc.Width = plan->width;
   desc.Height = plan->height;
   desc.MipLevels = plan->mip_levels;
   desc.ArraySize = plan->array_size;
   desc.Format = (DXGI_FORMAT)plan->format;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Usage = (D3D11_USAGE)plan->usage;
   desc.BindFlags = plan->bind_flags;
   desc.CPUAccessFlags = 0;
   desc.MiscFlags = plan->misc_flags;

   hr = device11->lpVtbl->CreateTexture2D(device11, &desc, NULL, &copy->dst11);
   if (FAILED(hr) || copy->dst11 == NULL) {
      copy->dst11 = NULL;
      STW_DXINTEROP_COPY_FAIL(
         STW_DXINTEROP_REASON_COPY_CREATE,
         "ID3D11Device::CreateTexture2D(%ux%u fmt=%u mip=%u array=%u bind=0x%X "
         "misc=0x%X) failed (hr=0x%08lx)",
         plan->width, plan->height, plan->format, plan->mip_levels,
         plan->array_size, plan->bind_flags, plan->misc_flags,
         (unsigned long)hr);
   }

   if (!stw_dxinterop_copy_take_nt_handle((IUnknown *)copy->dst11, handle, &what,
                                          &hr))
      STW_DXINTEROP_COPY_FAIL(
         STW_DXINTEROP_REASON_COPY_CREATE,
         "copy texture=%p %s failed (hr=0x%08lx)", (void *)copy->dst11, what,
         (unsigned long)hr);

   hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D11Texture2D,
                                         (void **)&copy->src11);
   if (FAILED(hr) || copy->src11 == NULL) {
      copy->src11 = NULL;
      STW_DXINTEROP_COPY_FAIL(STW_DXINTEROP_REASON_COPY_CREATE,
                              "QueryInterface(ID3D11Texture2D) on resource=%p "
                              "failed (hr=0x%08lx)",
                              (void *)resource, (unsigned long)hr);
   }

   return true;
}

/* 在设备上建 D3D10 的副本并取全局句柄。d3d10.h 没有 SHARED_NTHANDLE，副本只能
 * 用 SHARED 的全局句柄。 */
static bool
stw_dxinterop_copy_create_d3d10(struct stw_dxinterop_device *device,
                                IUnknown *resource,
                                const struct stw_dxinterop_copy_plan *plan,
                                struct stw_dxinterop_copy *copy, HANDLE *handle,
                                enum stw_dxinterop_reason *reason, char *detail,
                                size_t size)
{
   ID3D10Device *device10 = (ID3D10Device *)device->device;
   D3D10_TEXTURE2D_DESC desc;
   const char *what = NULL;
   HRESULT hr;

   copy->handle_kind = STW_DXINTEROP_HANDLE_KMT;

   memset(&desc, 0, sizeof(desc));
   desc.Width = plan->width;
   desc.Height = plan->height;
   desc.MipLevels = plan->mip_levels;
   desc.ArraySize = plan->array_size;
   desc.Format = (DXGI_FORMAT)plan->format;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Usage = (D3D10_USAGE)plan->usage;
   desc.BindFlags = plan->bind_flags;
   desc.CPUAccessFlags = 0;
   desc.MiscFlags = plan->misc_flags;

   hr = device10->lpVtbl->CreateTexture2D(device10, &desc, NULL, &copy->dst10);
   if (FAILED(hr) || copy->dst10 == NULL) {
      copy->dst10 = NULL;
      STW_DXINTEROP_COPY_FAIL(
         STW_DXINTEROP_REASON_COPY_CREATE,
         "ID3D10Device::CreateTexture2D(%ux%u fmt=%u mip=%u array=%u bind=0x%X "
         "misc=0x%X) failed (hr=0x%08lx)",
         plan->width, plan->height, plan->format, plan->mip_levels,
         plan->array_size, plan->bind_flags, plan->misc_flags,
         (unsigned long)hr);
   }

   if (!stw_dxinterop_copy_take_kmt_handle((IUnknown *)copy->dst10, handle, &what,
                                           &hr))
      STW_DXINTEROP_COPY_FAIL(
         STW_DXINTEROP_REASON_COPY_CREATE,
         "copy texture=%p %s failed (hr=0x%08lx)", (void *)copy->dst10, what,
         (unsigned long)hr);

   hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D10Texture2D,
                                         (void **)&copy->src10);
   if (FAILED(hr) || copy->src10 == NULL) {
      copy->src10 = NULL;
      STW_DXINTEROP_COPY_FAIL(STW_DXINTEROP_REASON_COPY_CREATE,
                              "QueryInterface(ID3D10Texture2D) on resource=%p "
                              "failed (hr=0x%08lx)",
                              (void *)resource, (unsigned long)hr);
   }

   return true;
}

/* 在设备上建 D3D9Ex 的副本并取全局句柄。渲染目标表面与渲染目标纹理两种，
 * 句柄都在建资源时经 pSharedHandle 交出。 */
static bool
stw_dxinterop_copy_create_d3d9(struct stw_dxinterop_device *device,
                               IUnknown *resource,
                               const struct stw_dxinterop_desc *desc,
                               const struct stw_dxinterop_copy_plan *plan,
                               struct stw_dxinterop_copy *copy, HANDLE *handle,
                               enum stw_dxinterop_reason *reason, char *detail,
                               size_t size)
{
   IDirect3DDevice9 *device9 = (IDirect3DDevice9 *)device->device;
   HRESULT hr;

   if (desc->kind == STW_DXINTEROP_DX_D3D9_SURFACE) {
      hr = device9->lpVtbl->CreateRenderTarget(
         device9, plan->width, plan->height, (D3DFORMAT)plan->format,
         D3DMULTISAMPLE_NONE, 0, FALSE, &copy->dst9_surface, handle);
      if (FAILED(hr) || copy->dst9_surface == NULL) {
         copy->dst9_surface = NULL;
         STW_DXINTEROP_COPY_FAIL(
            STW_DXINTEROP_REASON_COPY_CREATE,
            "IDirect3DDevice9::CreateRenderTarget(%ux%u fmt=%u) failed "
            "(hr=0x%08lx)",
            plan->width, plan->height, plan->format, (unsigned long)hr);
      }

      hr = resource->lpVtbl->QueryInterface(resource, &IID_IDirect3DSurface9,
                                            (void **)&copy->src9_surface);
      if (FAILED(hr) || copy->src9_surface == NULL) {
         copy->src9_surface = NULL;
         STW_DXINTEROP_COPY_FAIL(STW_DXINTEROP_REASON_COPY_CREATE,
                                 "QueryInterface(IDirect3DSurface9) on "
                                 "resource=%p failed (hr=0x%08lx)",
                                 (void *)resource, (unsigned long)hr);
      }
   } else {
      hr = device9->lpVtbl->CreateTexture(
         device9, plan->width, plan->height, plan->mip_levels,
         D3DUSAGE_RENDERTARGET, (D3DFORMAT)plan->format, D3DPOOL_DEFAULT,
         &copy->dst9_texture, handle);
      if (FAILED(hr) || copy->dst9_texture == NULL) {
         copy->dst9_texture = NULL;
         STW_DXINTEROP_COPY_FAIL(
            STW_DXINTEROP_REASON_COPY_CREATE,
            "IDirect3DDevice9::CreateTexture(%ux%u fmt=%u levels=%u "
            "D3DUSAGE_RENDERTARGET) failed (hr=0x%08lx)",
            plan->width, plan->height, plan->format, plan->mip_levels,
            (unsigned long)hr);
      }

      hr = resource->lpVtbl->QueryInterface(resource, &IID_IDirect3DTexture9,
                                            (void **)&copy->src9_texture);
      if (FAILED(hr) || copy->src9_texture == NULL) {
         copy->src9_texture = NULL;
         STW_DXINTEROP_COPY_FAIL(STW_DXINTEROP_REASON_COPY_CREATE,
                                 "QueryInterface(IDirect3DTexture9) on "
                                 "resource=%p failed (hr=0x%08lx)",
                                 (void *)resource, (unsigned long)hr);
      }
   }

   return true;
}

bool
stw_dxinterop_copy_create(struct stw_dxinterop_device *device, IUnknown *resource,
                          const struct stw_dxinterop_desc *desc,
                          struct stw_dxinterop_copy **copy_out,
                          enum stw_dxinterop_handle *handle_kind,
                          HANDLE *handle_out, enum stw_dxinterop_reason *reason,
                          char *detail, size_t size)
{
   struct stw_dxinterop_copy_plan plan;
   struct stw_dxinterop_copy *copy;
   struct stw_dxinterop_copy_caps caps;
   bool stretch_from_textures;
   bool ok;

   *copy_out = NULL;
   *handle_kind = STW_DXINTEROP_HANDLE_NONE;
   *handle_out = NULL;

   /* D3D9 的能力位只对纹理表面有意义。取不到时按不支持处理，纹理表面在下面
    * 的判定里拒绝，表面不经过这一位。 */
   memset(&caps, 0, sizeof(caps));
   stretch_from_textures =
      desc->api == STW_DXINTEROP_API_D3D9EX
         ? stw_dxinterop_copy_read_caps(device, &caps)
         : true;

   if (!stw_dxinterop_copy_plan_make(desc, stretch_from_textures, &plan)) {
      if (plan.reason == STW_DXINTEROP_REASON_CAPS_FAILED) {
         /* 取不到 D3DCAPS9 与取到但没有纹理位是两件事，分别写取值。 */
         if (!caps.read) {
            snprintf(detail, size,
                     "kind=%s %ux%u fmt=%u (IDirect3DDevice9::GetDeviceCaps "
                     "failed, hr=0x%08lx) (%s)",
                     stw_dxinterop_dx_kind_name(desc->kind), desc->width,
                     desc->height, desc->format, (unsigned long)caps.hr,
                     stw_dxinterop_reason_name(plan.reason));
         } else {
            snprintf(detail, size,
                     "kind=%s %ux%u fmt=%u (DevCaps2=0x%08lx without "
                     "D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES) (%s)",
                     stw_dxinterop_dx_kind_name(desc->kind), desc->width,
                     desc->height, desc->format, (unsigned long)caps.devcaps2,
                     stw_dxinterop_reason_name(plan.reason));
         }
         *reason = plan.reason;
         return false;
      }

      snprintf(detail, size,
               "kind=%s %ux%u fmt=%u mip=%u array=%u samples=%u bind=0x%X "
               "misc=0x%X usage=%u (%s)",
               stw_dxinterop_dx_kind_name(desc->kind), desc->width, desc->height,
               desc->format, desc->mip_levels, desc->array_size,
               desc->sample_count, desc->bind_flags, desc->misc_flags,
               desc->usage, stw_dxinterop_reason_name(plan.reason));
      *reason = plan.reason;
      return false;
   }

   /* 立即上下文与多线程接口在注册时取一次。取不到属于注册失败（拒绝码
    * ERROR_OPEN_FAILED）；锁定与解锁时不再建表，也就没有这一项失败。 */
   {
      struct stw_dxinterop_copy_device *state;

      if (!stw_dxinterop_copy_device_get(device, &state, reason, detail, size))
         return false;

      EnterCriticalSection(&state->mutex);
      ok = stw_dxinterop_copy_ensure(state, reason, detail, size);
      LeaveCriticalSection(&state->mutex);

      if (!ok)
         return false;
   }

   copy = calloc(1, sizeof(*copy));
   if (copy == NULL) {
      STW_DXINTEROP_COPY_FAIL(STW_DXINTEROP_REASON_COPY_CREATE,
                              "allocate %zu bytes for the copy of resource=%p",
                              sizeof(*copy), (void *)resource);
   }

   copy->api = desc->api;
   copy->op = plan.op;
   copy->cube = plan.cube;
   copy->mip_levels = plan.mip_levels;
   copy->array_size = plan.array_size;
   copy->bind_flags = plan.bind_flags;

   switch (desc->api) {
   case STW_DXINTEROP_API_D3D11:
      ok = stw_dxinterop_copy_create_d3d11(device, resource, &plan, copy,
                                           handle_out, reason, detail, size);
      break;
   case STW_DXINTEROP_API_D3D10:
      ok = stw_dxinterop_copy_create_d3d10(device, resource, &plan, copy,
                                           handle_out, reason, detail, size);
      break;
   case STW_DXINTEROP_API_D3D9EX:
      ok = stw_dxinterop_copy_create_d3d9(device, resource, desc, &plan, copy,
                                          handle_out, reason, detail, size);
      break;
   case STW_DXINTEROP_API_NONE:
      ok = false;
      *reason = STW_DXINTEROP_REASON_COPY_CREATE;
      snprintf(detail, size, "device=%p api=none cannot hold a copy",
               (void *)device);
      break;
   }

   if (!ok) {
      /* NT 句柄由本文件取，建副本失败时在这里关掉，不留到导入方。全局句柄不持
       * 引用、不能关闭。 */
      if (copy->handle_kind == STW_DXINTEROP_HANDLE_NT && *handle_out != NULL) {
         CloseHandle(*handle_out);
         *handle_out = NULL;
      }
      *handle_kind = STW_DXINTEROP_HANDLE_NONE;
      stw_dxinterop_copy_release(copy);
      return false;
   }

   *copy_out = copy;
   *handle_kind = copy->handle_kind;
   return true;
}

void
stw_dxinterop_copy_destroy(struct stw_dxinterop_copy *copy)
{
   if (copy == NULL)
      return;

   stw_dxinterop_copy_release(copy);
}

unsigned
stw_dxinterop_copy_bind_flags(const struct stw_dxinterop_copy *copy)
{
   return copy != NULL ? copy->bind_flags : 0;
}

/* 子资源的序号。D3D11CalcSubresource 只在 C++ 下由 d3d11.h 给出，这里按它的
 * 定义算：mip + slice × mip 级数。副本与原资源的级数、层数相同，两边的序号
 * 一致。 */
static unsigned
stw_dxinterop_subresource(unsigned level, unsigned slice, unsigned mip_levels)
{
   return level + slice * mip_levels;
}

/* D3D11 一侧的复制。立方体逐级逐层复制，其余整份复制。 */
static bool
stw_dxinterop_copy_run_d3d11(struct stw_dxinterop_copy_device *state,
                             struct stw_dxinterop_copy *copy, bool to_original,
                             enum stw_dxinterop_reason *reason, char *detail,
                             size_t size)
{
   ID3D11Texture2D *src = to_original ? copy->dst11 : copy->src11;
   ID3D11Texture2D *dst = to_original ? copy->src11 : copy->dst11;

   stw_dxinterop_copy_enter(state);

   if (copy->op == STW_DXINTEROP_COPY_OP_SUBRESOURCE) {
      for (unsigned slice = 0; slice < copy->array_size; slice++) {
         for (unsigned level = 0; level < copy->mip_levels; level++) {
            const unsigned subresource =
               stw_dxinterop_subresource(level, slice, copy->mip_levels);

            state->context11->lpVtbl->CopySubresourceRegion(
               state->context11, (ID3D11Resource *)dst, subresource, 0, 0, 0,
               (ID3D11Resource *)src, subresource, NULL);
         }
      }
   } else {
      state->context11->lpVtbl->CopyResource(state->context11,
                                             (ID3D11Resource *)dst,
                                             (ID3D11Resource *)src);
   }

   stw_dxinterop_copy_leave(state);

   /* CopyResource 与 CopySubresourceRegion 没有返回值；同设备、同描述的两个资源
    * 之间不产生错误。设备丢失时由后面的同步路线报错。 */
   (void)reason;
   (void)detail;
   (void)size;
   return true;
}

/* D3D10 一侧的复制。 */
static bool
stw_dxinterop_copy_run_d3d10(struct stw_dxinterop_copy_device *state,
                             struct stw_dxinterop_copy *copy, bool to_original,
                             enum stw_dxinterop_reason *reason, char *detail,
                             size_t size)
{
   ID3D10Texture2D *src = to_original ? copy->dst10 : copy->src10;
   ID3D10Texture2D *dst = to_original ? copy->src10 : copy->dst10;

   stw_dxinterop_copy_enter(state);

   if (copy->op == STW_DXINTEROP_COPY_OP_SUBRESOURCE) {
      for (unsigned slice = 0; slice < copy->array_size; slice++) {
         for (unsigned level = 0; level < copy->mip_levels; level++) {
            const unsigned subresource =
               stw_dxinterop_subresource(level, slice, copy->mip_levels);

            state->device10->lpVtbl->CopySubresourceRegion(
               state->device10, (ID3D10Resource *)dst, subresource, 0, 0, 0,
               (ID3D10Resource *)src, subresource, NULL);
         }
      }
   } else {
      state->device10->lpVtbl->CopyResource(state->device10,
                                            (ID3D10Resource *)dst,
                                            (ID3D10Resource *)src);
   }

   stw_dxinterop_copy_leave(state);

   (void)reason;
   (void)detail;
   (void)size;
   return true;
}

/* D3D9Ex 一侧的复制。表面一级一次；纹理逐级取两边的表面各一次。StretchRect
 * 不在 BeginScene/EndScene 之间调用，规范要求应用在锁定之前结束对资源的使
 * 用。 */
static bool
stw_dxinterop_copy_run_d3d9(struct stw_dxinterop_copy_device *state,
                            struct stw_dxinterop_copy *copy, bool to_original,
                            enum stw_dxinterop_reason *reason, char *detail,
                            size_t size)
{
   IDirect3DTexture9 *src_texture =
      to_original ? copy->dst9_texture : copy->src9_texture;
   IDirect3DTexture9 *dst_texture =
      to_original ? copy->src9_texture : copy->dst9_texture;
   IDirect3DSurface9 *src_surface =
      to_original ? copy->dst9_surface : copy->src9_surface;
   IDirect3DSurface9 *dst_surface =
      to_original ? copy->src9_surface : copy->dst9_surface;
   const unsigned levels =
      src_texture != NULL || dst_texture != NULL ? copy->mip_levels : 1;

   for (unsigned level = 0; level < levels; level++) {
      IDirect3DSurface9 *src = src_surface;
      IDirect3DSurface9 *dst = dst_surface;
      HRESULT hr;

      if (src_texture != NULL) {
         hr = src_texture->lpVtbl->GetSurfaceLevel(src_texture, level, &src);
         if (FAILED(hr) || src == NULL)
            STW_DXINTEROP_COPY_FAIL(
               STW_DXINTEROP_REASON_COPY_D3D,
               "IDirect3DTexture9::GetSurfaceLevel(texture=%p, level=%u) failed "
               "(hr=0x%08lx)",
               (void *)src_texture, level, (unsigned long)hr);
      }

      if (dst_texture != NULL) {
         hr = dst_texture->lpVtbl->GetSurfaceLevel(dst_texture, level, &dst);
         if (FAILED(hr) || dst == NULL) {
            if (src_texture != NULL)
               src->lpVtbl->Release(src);
            STW_DXINTEROP_COPY_FAIL(
               STW_DXINTEROP_REASON_COPY_D3D,
               "IDirect3DTexture9::GetSurfaceLevel(texture=%p, level=%u) failed "
               "(hr=0x%08lx)",
               (void *)dst_texture, level, (unsigned long)hr);
         }
      }

      hr = state->device9->lpVtbl->StretchRect(state->device9, src, NULL, dst,
                                               NULL, D3DTEXF_NONE);

      if (src_texture != NULL)
         src->lpVtbl->Release(src);
      if (dst_texture != NULL)
         dst->lpVtbl->Release(dst);

      if (FAILED(hr))
         STW_DXINTEROP_COPY_FAIL(
            STW_DXINTEROP_REASON_COPY_D3D,
            "IDirect3DDevice9::StretchRect(level=%u src=%p dst=%p "
            "D3DTEXF_NONE) failed (hr=0x%08lx)",
            level, (void *)src, (void *)dst, (unsigned long)hr);
   }

   return true;
}

/* 按方向复制一次。原资源与副本在同一台设备上，复制排在调用方给的同步位置。 */
static bool
stw_dxinterop_copy_run(struct stw_dxinterop_device *device,
                       struct stw_dxinterop_copy *copy, bool to_original,
                       enum stw_dxinterop_reason *reason, char *detail,
                       size_t size)
{
   struct stw_dxinterop_copy_device *state;
   bool ok;

   if (!stw_dxinterop_copy_device_get(device, &state, reason, detail, size))
      return false;

   EnterCriticalSection(&state->mutex);

   if (!stw_dxinterop_copy_ensure(state, reason, detail, size)) {
      LeaveCriticalSection(&state->mutex);
      return false;
   }

   switch (device->api) {
   case STW_DXINTEROP_API_D3D11:
      ok = stw_dxinterop_copy_run_d3d11(state, copy, to_original, reason, detail,
                                        size);
      break;
   case STW_DXINTEROP_API_D3D10:
      ok = stw_dxinterop_copy_run_d3d10(state, copy, to_original, reason, detail,
                                        size);
      break;
   case STW_DXINTEROP_API_D3D9EX:
      ok = stw_dxinterop_copy_run_d3d9(state, copy, to_original, reason, detail,
                                       size);
      break;
   case STW_DXINTEROP_API_NONE:
      *reason = STW_DXINTEROP_REASON_COPY_D3D;
      snprintf(detail, size, "device=%p api=%s cannot copy", (void *)device,
               stw_dxinterop_api_name(device->api));
      ok = false;
      break;
   }

   LeaveCriticalSection(&state->mutex);
   return ok;
}

bool
stw_dxinterop_copy_to_copy(struct stw_dxinterop_device *device,
                           struct stw_dxinterop_copy *copy,
                           enum stw_dxinterop_reason *reason, char *detail,
                           size_t size)
{
   return stw_dxinterop_copy_run(device, copy, false, reason, detail, size);
}

bool
stw_dxinterop_copy_to_original(struct stw_dxinterop_device *device,
                               struct stw_dxinterop_copy *copy,
                               enum stw_dxinterop_reason *reason, char *detail,
                               size_t size)
{
   return stw_dxinterop_copy_run(device, copy, true, reason, detail, size);
}

void
stw_dxinterop_copy_forget(struct stw_dxinterop_device *device)
{
   struct stw_dxinterop_copy_device **link, *state;

   stw_dxinterop_lock();
   for (link = &stw_dxinterop_copy_devices; *link; link = &(*link)->next) {
      if ((*link)->device == device)
         break;
   }
   state = *link;
   if (state != NULL)
      *link = state->next;
   stw_dxinterop_unlock();

   if (state == NULL)
      return;

   if (state->multithread11 != NULL)
      state->multithread11->lpVtbl->Release(state->multithread11);
   if (state->multithread10 != NULL)
      state->multithread10->lpVtbl->Release(state->multithread10);
   if (state->context11 != NULL)
      state->context11->lpVtbl->Release(state->context11);

   DeleteCriticalSection(&state->mutex);
   free(state);
}
