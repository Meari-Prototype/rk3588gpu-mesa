/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D11 互操作的 COM 调用。
 *
 * 只在 Windows 编：本文件包含 d3d11.h 与 dxgi.h，两端都是 COM。meson 只在 Windows 上
 * 把本文件编进 rusticl_c，Rust 侧经 rusticl_mesa_bindings.h 的声明调它。
 *
 * 这里做五件事：从 ID3D11Device 或 IDXGIAdapter 取适配器 LUID，加减 COM 引用，从
 * ID3D11Resource 取资源描述，取与关共享句柄，acquire 与 release 的同步，以及不带共享
 * 标志的资源的拷贝式影子（GPU 影子纹理与 CPU 暂存的建与拷，见文件末段）。判定仍写在
 * rusticl_d3d11.h 的纯函数里。
 */
// 文档：CMP-FEAT-D3D11

#include "rusticl_d3d11.h"

#include <stdlib.h>
#include <string.h>

/* 本文件用到的 IID（IID_IDXGIDevice、IID_IDXGIResource1、IID_ID3D11Device5、
 * IID_ID3D11Fence、IID_ID3D11DeviceContext4）直接取 SDK 头里的 DEFINE_GUID。
 * initguid.h 放在这些头之前，DEFINE_GUID 才展开成带初值的定义；不然它是一条外部声明，
 * 链接要 dxguid.lib。定义带 DECLSPEC_SELECTANY，别的翻译单元也这样包含时链接器只留一份
 * [SDK: shared/initguid.h；shared/guiddef.h 的 DEFINE_GUID]。不手抄副本：手抄的值与
 * SDK 不一致时 QueryInterface 恒返回 E_NOINTERFACE，编译期查不出来 */
#include <initguid.h>
#include <d3d11.h>
#include <dxgi.h>
/* IDXGIResource1、CreateSharedHandle 与 DXGI_SHARED_RESOURCE_READ / WRITE 在这个头里
 * [SDK: shared/dxgi1_2.h 的 IDXGIResource1::CreateSharedHandle、
 * DXGI_SHARED_RESOURCE_READ、DXGI_SHARED_RESOURCE_WRITE] */
#include <dxgi1_2.h>
/* ID3D11Device5、ID3D11Fence 与 ID3D11DeviceContext4：共享栅栏的建、导与排队
 * [SDK: um/d3d11_4.h 的 ID3D11Device5；um/d3d11_3.h 的 ID3D11Fence、
 * ID3D11DeviceContext4] */
#include <d3d11_4.h>

/* COM 调用按 C 的写法走 vtable，不用 IDXGIAdapter_GetDesc、ID3D11Device_QueryInterface
 * 这类方法名。原因：那批名字是 d3d11.h / dxgi.h 在 __cplusplus 之下才定义的宏（把调用转
 * 成 C++ 的 this->lpVtbl->…），本文件按 C 编，宏不存在，clang 报 implicit declaration 8 条。
 * C 里接口是 struct <名字> { struct <名字>Vtbl *lpVtbl; }，取表里的函数指针、第一个参数
 * 传接口自己即可。这样本文件仍按 C 编，meson 的源文件列表与后缀都不用动
 * [SDK: shared/dxgi.h 的 IDXGIAdapterVtbl、shared/d3d11.h 的 ID3D11DeviceVtbl] */

/* 把 LUID 的两半按小端写进 8 字节的辅助在 rusticl_d3d11.h 里（主机单测也用它，
 * 见 rusticl_d3d11_test.c 的 LUID 用例）。 */
const char *
rusticl_d3d11_adapter_luid(uint32_t source, void *object, uint8_t *luid)
{
   const char *reason = rusticl_d3d11_check_source(source);
   if (reason != NULL)
      return reason;

   reason = rusticl_d3d11_check_object((uint64_t)(uintptr_t)object);
   if (reason != NULL)
      return reason;

   LUID adapter_luid;

   if (source == RUSTICL_D3D11_SOURCE_DXGI_ADAPTER) {
      IDXGIAdapter *adapter = (IDXGIAdapter *)object;
      DXGI_ADAPTER_DESC desc;

      if (FAILED(adapter->lpVtbl->GetDesc(adapter, &desc)))
         return "IDXGIAdapter::GetDesc failed";

      adapter_luid = desc.AdapterLuid;
   } else {
      ID3D11Device *device = (ID3D11Device *)object;
      IDXGIDevice *dxgi_device = NULL;
      IDXGIAdapter *adapter = NULL;
      DXGI_ADAPTER_DESC desc;

      /* 适配器要从设备问出来：ID3D11Device 自己没有 LUID
       * [SDK: shared/dxgi.h 的 IID_IDXGIDevice] */
      if (FAILED(device->lpVtbl->QueryInterface(device, &IID_IDXGIDevice,
                                                (void **)&dxgi_device)) ||
          dxgi_device == NULL)
         return "ID3D11Device::QueryInterface(IDXGIDevice) failed";

      HRESULT hr = dxgi_device->lpVtbl->GetAdapter(dxgi_device, &adapter);
      dxgi_device->lpVtbl->Release(dxgi_device);
      if (FAILED(hr) || adapter == NULL)
         return "IDXGIDevice::GetAdapter failed";

      hr = adapter->lpVtbl->GetDesc(adapter, &desc);
      adapter->lpVtbl->Release(adapter);
      if (FAILED(hr))
         return "IDXGIAdapter::GetDesc failed";

      adapter_luid = desc.AdapterLuid;
   }

   reason = rusticl_d3d11_check_luid((uint32_t)adapter_luid.LowPart,
                                     (uint32_t)adapter_luid.HighPart);
   if (reason != NULL)
      return reason;

   rusticl_d3d11_luid_store((uint32_t)adapter_luid.LowPart,
                            (uint32_t)adapter_luid.HighPart, luid);

   return NULL;
}

void
rusticl_d3d11_retain_object(void *object)
{
   if (object != NULL) {
      IUnknown *unk = (IUnknown *)object;
      unk->lpVtbl->AddRef(unk);
   }
}

void
rusticl_d3d11_release_object(void *object)
{
   if (object != NULL) {
      IUnknown *unk = (IUnknown *)object;
      unk->lpVtbl->Release(unk);
   }
}

/* 取资源描述：GetType 定维度，再按维度调对应接口的 GetDesc。ID3D11Buffer 与
 * ID3D11Texture1D/2D/3D 都单继承自 ID3D11Resource（它继承自 ID3D11DeviceChild，
 * 后者继承自 IUnknown），同一个对象指针按维度转成对应的接口，经它自己的
 * lpVtbl->GetDesc 调用即可，不用 QueryInterface 与另外的 IID [SDK: shared/d3d11.h 的
 * ID3D11BufferVtbl、ID3D11Texture1DVtbl、ID3D11Texture2DVtbl、ID3D11Texture3DVtbl]。
 * 四个 GetDesc 填的描述结构各不相同，所以先按维度转接口再调。这四个 GetDesc 与
 * GetType 一样返回 void（描述总是能填出来），所以不看返回值 */
const char *
rusticl_d3d11_resource_desc(void *resource,
                            struct rusticl_d3d11_resource_info *info)
{
   if (resource == NULL)
      return "D3D11 resource pointer is NULL";

   if (info == NULL)
      return "resource description output pointer is NULL";

   memset(info, 0, sizeof(*info));

   ID3D11Resource *res = (ID3D11Resource *)resource;
   D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;

   res->lpVtbl->GetType(res, &dimension);
   info->dimension = (uint32_t)dimension;

   switch (dimension) {
   case D3D11_RESOURCE_DIMENSION_BUFFER: {
      ID3D11Buffer *buffer = (ID3D11Buffer *)resource;
      D3D11_BUFFER_DESC desc;

      buffer->lpVtbl->GetDesc(buffer, &desc);

      info->misc_flags = desc.MiscFlags;
      info->usage = (uint32_t)desc.Usage;
      /* 缓冲没有格式与高度，宽度一栏写字节数，日志里看得出是多大的缓冲 */
      info->width = desc.ByteWidth;
      info->height = 1;
      info->depth = 1;
      info->mip_levels = 1;
      info->array_size = 1;
      info->sample_count = 1;
      return NULL;
   }
   case D3D11_RESOURCE_DIMENSION_TEXTURE1D: {
      ID3D11Texture1D *texture = (ID3D11Texture1D *)resource;
      D3D11_TEXTURE1D_DESC desc;

      texture->lpVtbl->GetDesc(texture, &desc);

      info->misc_flags = desc.MiscFlags;
      info->usage = (uint32_t)desc.Usage;
      info->dxgi_format = desc.Format;
      info->width = desc.Width;
      info->height = 1;
      info->depth = 1;
      info->mip_levels = desc.MipLevels;
      info->array_size = desc.ArraySize;
      info->sample_count = 1;
      return NULL;
   }
   case D3D11_RESOURCE_DIMENSION_TEXTURE2D: {
      ID3D11Texture2D *texture = (ID3D11Texture2D *)resource;
      D3D11_TEXTURE2D_DESC desc;

      texture->lpVtbl->GetDesc(texture, &desc);

      info->misc_flags = desc.MiscFlags;
      info->usage = (uint32_t)desc.Usage;
      info->dxgi_format = desc.Format;
      info->width = desc.Width;
      info->height = desc.Height;
      info->depth = 1;
      info->mip_levels = desc.MipLevels;
      info->array_size = desc.ArraySize;
      info->sample_count = desc.SampleDesc.Count;
      /* 建资源时 MipLevels 给 0 是取完整链。运行时的 GetDesc 一般已回实际层数，这里再兜一次，
       * 子资源号的上限与解码都要实际层数 */
      if (info->mip_levels == 0)
         info->mip_levels = rusticl_d3d11_full_mip_levels(info->width, info->height, 1);
      return NULL;
   }
   case D3D11_RESOURCE_DIMENSION_TEXTURE3D: {
      ID3D11Texture3D *texture = (ID3D11Texture3D *)resource;
      D3D11_TEXTURE3D_DESC desc;

      texture->lpVtbl->GetDesc(texture, &desc);

      info->misc_flags = desc.MiscFlags;
      info->usage = (uint32_t)desc.Usage;
      info->dxgi_format = desc.Format;
      info->width = desc.Width;
      info->height = desc.Height;
      info->depth = desc.Depth;
      info->mip_levels = desc.MipLevels;
      info->array_size = 1;
      info->sample_count = 1;
      if (info->mip_levels == 0)
         info->mip_levels =
            rusticl_d3d11_full_mip_levels(info->width, info->height, info->depth);
      return NULL;
   }
   default:
      return "ID3D11Resource::GetType did not return a D3D11 dimension";
   }
}

/* 取 NT 共享句柄。CreateSharedHandle 要求资源建时带
 * D3D11_RESOURCE_MISC_SHARED_NTHANDLE，没带时返回 E_INVALIDARG，HRESULT 写进 out 参数
 * 让日志能写出来 [SDK: shared/dxgi1_2.h 的 IDXGIResource1::CreateSharedHandle] */
const char *
rusticl_d3d11_shared_handle(void *resource, uint64_t *handle, uint32_t *hresult)
{
   if (resource == NULL)
      return "D3D11 resource pointer is NULL";

   if (handle == NULL)
      return "shared handle output pointer is NULL";

   if (hresult != NULL)
      *hresult = 0;

   ID3D11Resource *res = (ID3D11Resource *)resource;
   IDXGIResource1 *dxgi_res = NULL;

   /* [SDK: shared/dxgi1_2.h 的 IID_IDXGIResource1] */
   HRESULT hr = res->lpVtbl->QueryInterface(res, &IID_IDXGIResource1,
                                            (void **)&dxgi_res);
   if (FAILED(hr) || dxgi_res == NULL) {
      if (hresult != NULL)
         *hresult = (uint32_t)hr;
      return "ID3D11Resource::QueryInterface(IDXGIResource1) failed";
   }

   HANDLE shared = NULL;

   hr = dxgi_res->lpVtbl->CreateSharedHandle(
      dxgi_res, NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
      NULL, &shared);
   dxgi_res->lpVtbl->Release(dxgi_res);

   if (FAILED(hr) || shared == NULL) {
      if (hresult != NULL)
         *hresult = (uint32_t)hr;
      return "IDXGIResource1::CreateSharedHandle failed";
   }

   *handle = (uint64_t)(uintptr_t)shared;
   return NULL;
}

/* 取设备对象的 ID3D11Device 指针，用来比两个设备是不是同一个对象：应用交给
 * CL_CONTEXT_D3D11_DEVICE_KHR 的可以是 ID3D11Device 的任一代接口，指针值不一定与 GetDevice
 * 回的相同，两边按同一个 IID 再问一次才能比。不用 IID_IUnknown：它只在 uuid.lib 里有定义
 * [SDK: um/unknwnbase.h 中 IID_IUnknown 声明前的说明]，IID_ID3D11Device 由本文件经
 * initguid.h 定义 [SDK: um/d3d11.h 的 IID_ID3D11Device]。取到的指针加了一次引用，
 * 调用方放 */
static IUnknown *
rusticl_d3d11_identity(IUnknown *object)
{
   IUnknown *identity = NULL;

   if (FAILED(object->lpVtbl->QueryInterface(object, &IID_ID3D11Device,
                                             (void **)&identity)))
      return NULL;
   return identity;
}

/* 资源是不是 device 建的。ID3D11Resource 继承 ID3D11DeviceChild，GetDevice 回建它的设备并
 * 加一次引用，没有失败返回 [SDK: um/d3d11.h 的 ID3D11DeviceChildVtbl] */
const char *
rusticl_d3d11_check_resource_device(void *resource, void *device)
{
   if (resource == NULL)
      return "D3D11 resource pointer is NULL";

   if (device == NULL)
      return "D3D11 device of the context is NULL";

   ID3D11Resource *res = (ID3D11Resource *)resource;
   ID3D11Device *owner = NULL;

   res->lpVtbl->GetDevice(res, &owner);
   if (owner == NULL)
      return "ID3D11DeviceChild::GetDevice returned no device";

   IUnknown *a = rusticl_d3d11_identity((IUnknown *)owner);
   IUnknown *b = rusticl_d3d11_identity((IUnknown *)device);
   owner->lpVtbl->Release(owner);

   const char *reason = NULL;
   if (a == NULL || b == NULL)
      reason = "QueryInterface(ID3D11Device) failed on the resource device "
               "or the context device";
   else if (a != b)
      reason = "the resource was created by another D3D11 device than "
               "CL_CONTEXT_D3D11_DEVICE_KHR of the context";

   if (a != NULL)
      a->lpVtbl->Release(a);
   if (b != NULL)
      b->lpVtbl->Release(b);
   return reason;
}

void
rusticl_d3d11_close_handle(uint64_t handle)
{
   if (handle != 0)
      CloseHandle((HANDLE)(uintptr_t)handle);
}

/* ---- acquire 与 release 的同步 ------------------------------------------------ */

/* 一个监视栅栏与它上面最后分配的点（0 = 还没分配过）。last_point 只在持同步状态的锁时读写，
 * 规则见 rusticl_d3d11.h 的 rusticl_d3d11_sync_lock */
struct rusticl_d3d11_fence {
   ID3D11Fence *fence;
   uint64_t last_point;
};

/* 一个 CL 上下文的同步状态。
 *
 * 共享栅栏路径（理由见 rusticl_d3d11.h 的同步一节）：acquire 由 context4 Signal、CL 等；
 * release 栅栏每个 CL 队列一个，归调用方，这里只留建栅栏用的 device5。acquire.fence、
 * context4 与 device5 都非空 = 共享栅栏路径；都为空 = 事件查询路径，这一路只用 context 与
 * event_query。
 *
 * context 两条路都要（事件查询用它 Flush 与 GetData，4 代上下文继承自它）；device 是
 * 建查询对象要用的，与 context 一起持有一份引用：状态比 CL 上下文里的那份设备引用活得
 * 久也照样能用。
 *
 * lock 保护各栅栏的 last_point、event_query 与设备、立即上下文上的调用，规则见
 * rusticl_d3d11.h 的 rusticl_d3d11_sync_lock。其余字段只在 init 与 destroy 里写，
 * 这两个函数由调用方保证没有别的线程同时在用这份状态。calloc 清零的 SRWLOCK 即 SRWLOCK_INIT
 * [SDK: um/synchapi.h 的 SRWLOCK_INIT；um/winnt.h 的 RTL_SRWLOCK_INIT] */
struct rusticl_d3d11_sync {
   SRWLOCK lock;
   struct rusticl_d3d11_fence acquire;
   ID3D11DeviceContext4 *context4;
   ID3D11Device5 *device5;
   ID3D11DeviceContext *context;
   ID3D11Device *device;
   ID3D11Query *event_query;
};

/* 放掉共享栅栏路径独有的三份引用（acquire 栅栏、4 代上下文与 5 代设备），状态退成事件查询
 * 路径。init 的失败分支与 destroy 都经这里放，各分支不再各自 Release */
static void
rusticl_d3d11_sync_release_fence(struct rusticl_d3d11_sync *sync)
{
   if (sync->acquire.fence != NULL) {
      sync->acquire.fence->lpVtbl->Release(sync->acquire.fence);
      sync->acquire.fence = NULL;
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

static bool
rusticl_d3d11_sync_shared(const struct rusticl_d3d11_sync *sync)
{
   return sync->context4 != NULL && sync->device5 != NULL && sync->acquire.fence != NULL;
}

/* 建一个可共享的栅栏并取 NT 句柄。D3D11_FENCE_FLAG_SHARED 才能导出 NT 句柄；初值 0，
 * 第一个点是 1 [SDK: um/d3d11_3.h 的 D3D11_FENCE_FLAG_SHARED；um/d3d11_4.h 的
 * ID3D11Device5::CreateFence]。句柄归调用方，导入完自己关
 * [SDK: um/d3d11_3.h 的 ID3D11Fence::CreateSharedHandle]。失败时返回原因并往 out_hr 写
 * HRESULT，*fence 与 *handle 为空 */
static const char *
rusticl_d3d11_create_shared_fence(ID3D11Device5 *device5, ID3D11Fence **fence,
                                  HANDLE *handle, HRESULT *out_hr)
{
   HRESULT hr;

   *fence = NULL;
   *handle = NULL;

   hr = device5->lpVtbl->CreateFence(device5, 0, D3D11_FENCE_FLAG_SHARED, &IID_ID3D11Fence,
                                     (void **)fence);
   if (FAILED(hr) || *fence == NULL) {
      /* 失败时出参不保证为空，置空，避免调用方 Release 一个无效指针 */
      *fence = NULL;
      *out_hr = hr;
      return "ID3D11Device5::CreateFence(D3D11_FENCE_FLAG_SHARED) failed";
   }

   hr = (*fence)->lpVtbl->CreateSharedHandle(*fence, NULL, GENERIC_ALL, NULL, handle);
   if (FAILED(hr) || *handle == NULL) {
      (*fence)->lpVtbl->Release(*fence);
      *fence = NULL;
      *handle = NULL;
      *out_hr = hr;
      return "ID3D11Fence::CreateSharedHandle failed";
   }

   *out_hr = S_OK;
   return NULL;
}

int
rusticl_d3d11_sync_init(void *device_ptr, struct rusticl_d3d11_sync **out_sync,
                        void **out_nt_handle, const char **out_reason,
                        uint32_t *out_hresult)
{
   ID3D11Device *device = (ID3D11Device *)device_ptr;
   ID3D11DeviceContext *context = NULL;
   struct rusticl_d3d11_sync *sync;
   HANDLE handle = NULL;
   const char *reason;
   HRESULT hr = S_OK;

   if (out_sync == NULL || out_nt_handle == NULL)
      return -1;

   *out_sync = NULL;
   *out_nt_handle = NULL;
   if (out_reason != NULL)
      *out_reason = NULL;
   if (out_hresult != NULL)
      *out_hresult = 0;

   if (device == NULL) {
      if (out_reason != NULL)
         *out_reason = "D3D11 device pointer is NULL";
      return -1;
   }

   sync = (struct rusticl_d3d11_sync *)calloc(1, sizeof(*sync));
   if (sync == NULL) {
      if (out_reason != NULL)
         *out_reason = "out of memory for the interop sync state";
      return -1;
   }

   /* 两条路都要立即上下文：拿不到就没有可用的同步做法。GetImmediateContext 返回 void，
    * 只看出参是不是空 [SDK: um/d3d11.h 的 ID3D11DeviceVtbl::GetImmediateContext] */
   device->lpVtbl->GetImmediateContext(device, &context);
   if (context == NULL) {
      if (out_reason != NULL)
         *out_reason = "ID3D11Device::GetImmediateContext returned NULL";
      if (out_hresult != NULL)
         *out_hresult = 0u;
      free(sync);
      return -1;
   }

   sync->context = context;
   device->lpVtbl->AddRef(device);
   sync->device = device;
   /* 此后各分支（含退回事件查询）都返回 0 并交出 sync */
   *out_sync = sync;

   /* 4 代上下文才能把栅栏排进 D3D11 的队列（Signal / Wait）。取到的引用直接存进 sync，
    * 下面每个失败分支都由 rusticl_d3d11_sync_release_fence 放 */
   hr = context->lpVtbl->QueryInterface(context, &IID_ID3D11DeviceContext4,
                                        (void **)&sync->context4);
   if (FAILED(hr) || sync->context4 == NULL) {
      sync->context4 = NULL;
      reason = "ID3D11DeviceContext::QueryInterface(ID3D11DeviceContext4) failed";
      goto fallback;
   }

   /* 5 代设备才能建栅栏。release 栅栏要在之后各队列第一次 release 时建，引用留在 sync 里 */
   hr = device->lpVtbl->QueryInterface(device, &IID_ID3D11Device5, (void **)&sync->device5);
   if (FAILED(hr) || sync->device5 == NULL) {
      sync->device5 = NULL;
      reason = "ID3D11Device::QueryInterface(ID3D11Device5) failed";
      goto fallback;
   }

   reason = rusticl_d3d11_create_shared_fence(sync->device5, &sync->acquire.fence, &handle, &hr);
   if (reason != NULL)
      goto fallback;

   *out_nt_handle = (void *)handle;
   return 0;

fallback:
   rusticl_d3d11_sync_release_fence(sync);
   if (out_reason != NULL)
      *out_reason = reason;
   if (out_hresult != NULL)
      *out_hresult = (uint32_t)hr;
   return 0;
}

int
rusticl_d3d11_sync_init_context(void *device_ptr, struct rusticl_d3d11_sync **out_sync,
                                const char **out_reason)
{
   ID3D11Device *device = (ID3D11Device *)device_ptr;
   ID3D11DeviceContext *context = NULL;
   struct rusticl_d3d11_sync *sync;

   if (out_reason != NULL)
      *out_reason = NULL;
   if (out_sync == NULL)
      return -1;
   *out_sync = NULL;

   if (device == NULL) {
      if (out_reason != NULL)
         *out_reason = "D3D11 device pointer is NULL";
      return -1;
   }

   sync = (struct rusticl_d3d11_sync *)calloc(1, sizeof(*sync));
   if (sync == NULL) {
      if (out_reason != NULL)
         *out_reason = "out of memory for the interop sync state";
      return -1;
   }

   device->lpVtbl->GetImmediateContext(device, &context);
   if (context == NULL) {
      if (out_reason != NULL)
         *out_reason = "ID3D11Device::GetImmediateContext returned NULL";
      free(sync);
      return -1;
   }

   /* 只有立即上下文与设备：acquire 栅栏、4 代上下文与 5 代设备都为空，各栅栏函数按"不是
    * 共享栅栏路径"回；drain 与拷贝只要这两样 */
   sync->context = context;
   device->lpVtbl->AddRef(device);
   sync->device = device;
   *out_sync = sync;
   return 0;
}

void
rusticl_d3d11_sync_destroy(struct rusticl_d3d11_sync *sync)
{
   if (sync == NULL)
      return;

   rusticl_d3d11_sync_release_fence(sync);

   if (sync->event_query != NULL)
      sync->event_query->lpVtbl->Release(sync->event_query);

   if (sync->context != NULL)
      sync->context->lpVtbl->Release(sync->context);

   if (sync->device != NULL)
      sync->device->lpVtbl->Release(sync->device);

   free(sync);
}

void
rusticl_d3d11_sync_lock(struct rusticl_d3d11_sync *sync)
{
   if (sync != NULL)
      AcquireSRWLockExclusive(&sync->lock);
}

void
rusticl_d3d11_sync_unlock(struct rusticl_d3d11_sync *sync)
{
   if (sync != NULL)
      ReleaseSRWLockExclusive(&sync->lock);
}

struct rusticl_d3d11_fence *
rusticl_d3d11_sync_acquire_fence(struct rusticl_d3d11_sync *sync)
{
   if (sync == NULL || !rusticl_d3d11_sync_shared(sync))
      return NULL;

   return &sync->acquire;
}

const char *
rusticl_d3d11_sync_acquire_handle(struct rusticl_d3d11_sync *sync, void **out_nt_handle,
                                  uint32_t *out_hresult)
{
   HANDLE handle = NULL;
   HRESULT hr;

   if (out_hresult != NULL)
      *out_hresult = 0;

   if (out_nt_handle == NULL)
      return "acquire fence handle output pointer is NULL";

   *out_nt_handle = NULL;

   if (sync == NULL || !rusticl_d3d11_sync_shared(sync))
      return "the D3D11 interop sync state is not on the shared fence path";

   /* 同一个栅栏可以多次 CreateSharedHandle，每次得到一个独立的 NT 句柄，各自关（WARP 上由
    * rusticl_d3d11_sync_test.c 核对：第二份句柄由另一台设备打开后看到同一个栅栏的值） */
   hr = sync->acquire.fence->lpVtbl->CreateSharedHandle(sync->acquire.fence, NULL, GENERIC_ALL,
                                                        NULL, &handle);
   if (FAILED(hr) || handle == NULL) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "ID3D11Fence::CreateSharedHandle failed for the acquire fence";
   }

   *out_nt_handle = (void *)handle;
   return NULL;
}

const char *
rusticl_d3d11_sync_create_release_fence(struct rusticl_d3d11_sync *sync,
                                        struct rusticl_d3d11_fence **out_fence,
                                        void **out_nt_handle, uint32_t *out_hresult)
{
   struct rusticl_d3d11_fence *fence;
   HANDLE handle = NULL;
   const char *reason;
   HRESULT hr = S_OK;

   if (out_hresult != NULL)
      *out_hresult = 0;

   if (out_fence == NULL || out_nt_handle == NULL)
      return "release fence output pointer is NULL";

   *out_fence = NULL;
   *out_nt_handle = NULL;

   if (sync == NULL || !rusticl_d3d11_sync_shared(sync))
      return "the D3D11 interop sync state is not on the shared fence path";

   fence = (struct rusticl_d3d11_fence *)calloc(1, sizeof(*fence));
   if (fence == NULL)
      return "out of memory for the D3D11 interop release fence";

   reason = rusticl_d3d11_create_shared_fence(sync->device5, &fence->fence, &handle, &hr);
   if (reason != NULL) {
      free(fence);
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return reason;
   }

   *out_fence = fence;
   *out_nt_handle = (void *)handle;
   return NULL;
}

int
rusticl_d3d11_fence_destroy(struct rusticl_d3d11_fence *fence, uint32_t timeout_ms)
{
   int rc = 0;

   if (fence == NULL)
      return 0;

   /* 毁栅栏的线程不持锁：调用方保证此时已没有别人在这个栅栏上取点，last_point 不再变。
    * GetCompletedValue 与 SetEventOnCompletion 是栅栏自己的方法，不经立即上下文，任意线程
    * 可调 [SDK: um/d3d11_3.h 的 ID3D11Fence::GetCompletedValue、SetEventOnCompletion]。
    * 设备丢失时完成值是 UINT64_MAX，不会等满超时 */
   if (fence->fence->lpVtbl->GetCompletedValue(fence->fence) < fence->last_point) {
      HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);

      rc = -1;
      if (event != NULL) {
         if (SUCCEEDED(fence->fence->lpVtbl->SetEventOnCompletion(fence->fence,
                                                                  fence->last_point, event)) &&
             WaitForSingleObject(event, timeout_ms) == WAIT_OBJECT_0)
            rc = 0;
         CloseHandle(event);
      }
   }

   fence->fence->lpVtbl->Release(fence->fence);
   free(fence);
   return rc;
}

void *
rusticl_d3d11_sync_acquire_fence_object(struct rusticl_d3d11_sync *sync)
{
   if (sync == NULL || !rusticl_d3d11_sync_shared(sync))
      return NULL;

   /* 多加一份引用：调用方在队列工作线程上用它，可能晚于同步状态的销毁 */
   sync->acquire.fence->lpVtbl->AddRef(sync->acquire.fence);
   return sync->acquire.fence;
}

const char *
rusticl_d3d11_fence_cpu_wait(void *d3d11_fence, uint64_t point, uint32_t *out_hresult)
{
   ID3D11Fence *fence = (ID3D11Fence *)d3d11_fence;
   const char *reason = NULL;
   HANDLE event;
   HRESULT hr;

   if (out_hresult != NULL)
      *out_hresult = 0;

   if (fence == NULL)
      return "the D3D11 fence to wait on is NULL";

   /* 只用栅栏自己的方法，不经立即上下文，任意线程可调，不取同步状态的锁
    * [SDK: um/d3d11_3.h 的 ID3D11Fence::GetCompletedValue]。设备丢失时完成值是
    * UINT64_MAX，下面立即返回 */
   if (fence->lpVtbl->GetCompletedValue(fence) >= point)
      return NULL;

   event = CreateEventW(NULL, FALSE, FALSE, NULL);
   if (event == NULL) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)HRESULT_FROM_WIN32(GetLastError());
      return "CreateEventW failed for the D3D11 fence CPU wait";
   }

   hr = fence->lpVtbl->SetEventOnCompletion(fence, point, event);
   if (FAILED(hr)) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      reason = "ID3D11Fence::SetEventOnCompletion failed";
   } else if (WaitForSingleObject(event, INFINITE) != WAIT_OBJECT_0) {
      /* 不限时：这一点排在 D3D11 此前的命令之后，D3D11 做完它们就到；设备丢失时也到 */
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)HRESULT_FROM_WIN32(GetLastError());
      reason = "WaitForSingleObject on the D3D11 fence completion event failed";
   }

   CloseHandle(event);
   return reason;
}

bool
rusticl_d3d11_fence_idle(struct rusticl_d3d11_fence *fence)
{
   if (fence == NULL)
      return false;

   return fence->fence->lpVtbl->GetCompletedValue(fence->fence) >= fence->last_point;
}

uint64_t
rusticl_d3d11_fence_completed(struct rusticl_d3d11_fence *fence)
{
   /* 只读完成值，不碰 last_point：队列工作线程上调时，应用线程可能正持锁在同一个栅栏上取点
    * [SDK: um/d3d11_3.h 的 ID3D11Fence::GetCompletedValue] */
   if (fence == NULL || fence->fence == NULL)
      return 0;

   return fence->fence->lpVtbl->GetCompletedValue(fence->fence);
}

double
rusticl_d3d11_now_ms(void)
{
   LARGE_INTEGER freq, now;

   /* 取频率失败或频率为 0 时返回 0，避免除零；只用于日志 */
   if (!QueryPerformanceFrequency(&freq) || freq.QuadPart == 0)
      return 0.0;
   QueryPerformanceCounter(&now);
   return (double)now.QuadPart * 1000.0 / (double)freq.QuadPart;
}

const char *
rusticl_d3d11_fence_take_point(struct rusticl_d3d11_fence *fence, uint64_t *point)
{
   uint64_t next = 0;

   if (fence == NULL)
      return "the D3D11 interop fence is NULL";

   if (point == NULL)
      return "fence point output pointer is NULL";

   const char *reason = rusticl_d3d11_next_point(fence->last_point, &next);
   if (reason != NULL) {
      /* 失败时写最后分配的点，日志的取值一栏用它 */
      *point = fence->last_point;
      return reason;
   }

   fence->last_point = next;
   *point = next;
   return NULL;
}

int
rusticl_d3d11_fence_return_point(struct rusticl_d3d11_fence *fence, uint64_t point)
{
   /* 只退最后一个点：持锁期间没有别人在这个栅栏上取点，退的必然是本次刚取的那一个。不是
    * 时不改，由调用方写日志 */
   if (fence == NULL || point == 0 || fence->last_point != point)
      return -1;

   fence->last_point = point - 1;
   return 0;
}

int
rusticl_d3d11_sync_signal(struct rusticl_d3d11_sync *sync, uint64_t point,
                          uint32_t *hresult)
{
   HRESULT hr;

   if (hresult != NULL)
      *hresult = 0;

   if (sync == NULL)
      return -1;

   if (!rusticl_d3d11_sync_shared(sync)) {
      /* 走到这一路说明选的是共享栅栏却没建成，是内部的矛盾 */
      if (hresult != NULL)
         *hresult = 0x80004005u; /* E_FAIL：本实现自己的状态不对，不是 D3D11 回的 */
      return -1;
   }

   /* Signal 之前先 Flush 一次：此前排在立即上下文里的命令（应用的写、GPU 影子的拷入）先交给
    * 内核，Signal 才排进去。运行时排 Signal 之前是否自己冲刷用户态驱动的命令缓冲，D3D11 的
    * 文档没有写；先冲刷时，CL 一侧等到这一点，这些命令一定已经排在它前面 */
   sync->context4->lpVtbl->Flush(sync->context4);

   hr = sync->context4->lpVtbl->Signal(sync->context4, sync->acquire.fence, point);
   if (FAILED(hr)) {
      if (hresult != NULL)
         *hresult = (uint32_t)hr;
      return -1;
   }

   /* Signal 之后立即 Flush 一次立即上下文，作为最后的保障。电脑实测 WARP 与 NVIDIA 硬件设备上，
    * D3D11 运行时不经 Flush 已自行交出 Signal（D3D11 用户态驱动的 DDI 里没有栅栏信号
    * 这一项，d3d10umddi.h 里无 Signal 与 Fence 的条目）。但 D3D11 的文档不保证这一点：
    * 某个驱动若把信号留在立即上下文的命令缓冲里，而应用在 acquire 之后不再调 D3D11、
    * 只在 CL 一侧阻塞，CL 一侧在 GPU 上等的这一点永远不满足。本函数只在应用调用 acquire
    * 的线程上持锁调，在这里调立即上下文是安全的；Flush 不等待，代价是提前交出已排的命令 */
   sync->context4->lpVtbl->Flush(sync->context4);
   return 0;
}

int
rusticl_d3d11_sync_wait(struct rusticl_d3d11_sync *sync, struct rusticl_d3d11_fence *fence,
                        uint64_t point, uint32_t *hresult)
{
   HRESULT hr;

   if (hresult != NULL)
      *hresult = 0;

   if (sync == NULL || fence == NULL)
      return -1;

   if (!rusticl_d3d11_sync_shared(sync)) {
      if (hresult != NULL)
         *hresult = 0x80004005u;
      return -1;
   }

   hr = sync->context4->lpVtbl->Wait(sync->context4, fence->fence, point);
   if (FAILED(hr)) {
      if (hresult != NULL)
         *hresult = (uint32_t)hr;
      return -1;
   }

   return 0;
}

/* 事件查询：Flush 把此前的命令交给 GPU，再插一个 D3D11_QUERY_EVENT，读到 S_OK 就是
 * 那些命令都做完了。GetData 返回 S_FALSE 表示还没到，隔 1 毫秒再问
 * [SDK: um/d3d11.h 的 D3D11_QUERY_EVENT、ID3D11DeviceContext::Flush] */
int
rusticl_d3d11_sync_drain(struct rusticl_d3d11_sync *sync, uint32_t *hresult)
{
   HRESULT hr;

   if (hresult != NULL)
      *hresult = 0;

   if (sync == NULL || sync->context == NULL || sync->device == NULL)
      return -1;

   if (sync->event_query == NULL) {
      D3D11_QUERY_DESC desc;

      desc.Query = D3D11_QUERY_EVENT;
      desc.MiscFlags = 0;

      hr = sync->device->lpVtbl->CreateQuery(sync->device, &desc, &sync->event_query);
      if (FAILED(hr) || sync->event_query == NULL) {
         sync->event_query = NULL;
         if (hresult != NULL)
            *hresult = (uint32_t)hr;
         return -1;
      }
   }

   sync->context->lpVtbl->Flush(sync->context);
   sync->context->lpVtbl->End(sync->context, (ID3D11Asynchronous *)sync->event_query);

   for (;;) {
      hr = sync->context->lpVtbl->GetData(sync->context,
                                          (ID3D11Asynchronous *)sync->event_query,
                                          NULL, 0, 0);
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

/* ---- GPU 影子与 CPU 暂存的拷贝 ------------------------------------------------ */

/* 一个拷贝式对象。app 是应用的资源（一份引用），copy 是影子纹理或 STAGING 资源（本结构
 * 建，一份引用）。width、height、depth 是子资源的大小，缓冲的 width 是字节数 */
struct rusticl_d3d11_copy {
   uint32_t route;
   uint32_t dimension;
   ID3D11Resource *app;
   uint32_t subresource;
   ID3D11Resource *copy;
   uint32_t width;
   uint32_t height;
   uint32_t depth;
   uint32_t bytes_per_element;
};

static struct rusticl_d3d11_copy *
rusticl_d3d11_copy_new(uint32_t route, ID3D11Resource *app, uint32_t subresource,
                       const struct rusticl_d3d11_resource_info *info,
                       const struct rusticl_d3d11_subresource_geom *geom,
                       uint32_t bytes_per_element, ID3D11Resource *copy)
{
   struct rusticl_d3d11_copy *c =
      (struct rusticl_d3d11_copy *)calloc(1, sizeof(*c));
   if (c == NULL)
      return NULL;

   c->route = route;
   c->dimension = info->dimension;
   app->lpVtbl->AddRef(app);
   c->app = app;
   c->subresource = subresource;
   c->copy = copy;
   c->width = geom->width;
   c->height = geom->height;
   c->depth = geom->depth;
   c->bytes_per_element = bytes_per_element;
   return c;
}

const char *
rusticl_d3d11_copy_create_shadow(void *device_ptr, void *resource, uint32_t subresource,
                                 const struct rusticl_d3d11_resource_info *info,
                                 const struct rusticl_d3d11_subresource_geom *geom,
                                 struct rusticl_d3d11_copy **out_copy, uint64_t *out_nt_handle,
                                 uint32_t *out_hresult)
{
   ID3D11Device *device = (ID3D11Device *)device_ptr;
   static const UINT bind_tries[] = {
      D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET,
      D3D11_BIND_SHADER_RESOURCE,
      0,
   };
   ID3D11Texture2D *texture = NULL;
   IDXGIResource1 *dxgi_res = NULL;
   HANDLE handle = NULL;
   HRESULT hr = E_FAIL;

   if (out_hresult != NULL)
      *out_hresult = 0;
   if (out_copy == NULL || out_nt_handle == NULL)
      return "shadow output pointer is NULL";
   *out_copy = NULL;
   *out_nt_handle = 0;

   if (device == NULL || resource == NULL || info == NULL || geom == NULL)
      return "D3D11 device, resource or description is NULL";

   if (info->dimension != RUSTICL_D3D11_DIMENSION_TEXTURE2D)
      return "only 2D textures get a shared shadow texture";

   for (unsigned i = 0; i < sizeof(bind_tries) / sizeof(bind_tries[0]); i++) {
      D3D11_TEXTURE2D_DESC desc;

      memset(&desc, 0, sizeof(desc));
      desc.Width = geom->width;
      desc.Height = geom->height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = (DXGI_FORMAT)info->dxgi_format;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = bind_tries[i];
      desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

      texture = NULL;
      hr = device->lpVtbl->CreateTexture2D(device, &desc, NULL, &texture);
      if (SUCCEEDED(hr) && texture != NULL)
         break;
      texture = NULL;
   }

   if (texture == NULL) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "ID3D11Device::CreateTexture2D refused the shared shadow texture "
             "(D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE)";
   }

   hr = texture->lpVtbl->QueryInterface(texture, &IID_IDXGIResource1, (void **)&dxgi_res);
   if (SUCCEEDED(hr) && dxgi_res != NULL) {
      hr = dxgi_res->lpVtbl->CreateSharedHandle(
         dxgi_res, NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, NULL, &handle);
      dxgi_res->lpVtbl->Release(dxgi_res);
   }
   if (FAILED(hr) || handle == NULL) {
      texture->lpVtbl->Release(texture);
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "IDXGIResource1::CreateSharedHandle failed on the shadow texture";
   }

   *out_copy = rusticl_d3d11_copy_new(RUSTICL_D3D11_ROUTE_GPU_SHADOW, (ID3D11Resource *)resource,
                                      subresource, info, geom, 0, (ID3D11Resource *)texture);
   if (*out_copy == NULL) {
      CloseHandle(handle);
      texture->lpVtbl->Release(texture);
      return "out of memory for the shadow texture state";
   }

   *out_nt_handle = (uint64_t)(uintptr_t)handle;
   return NULL;
}

const char *
rusticl_d3d11_copy_create_staging(void *device_ptr, void *resource, uint32_t subresource,
                                  const struct rusticl_d3d11_resource_info *info,
                                  const struct rusticl_d3d11_subresource_geom *geom,
                                  uint32_t bytes_per_element, struct rusticl_d3d11_copy **out_copy,
                                  uint32_t *out_hresult)
{
   ID3D11Device *device = (ID3D11Device *)device_ptr;
   ID3D11Resource *staging = NULL;
   HRESULT hr;

   if (out_hresult != NULL)
      *out_hresult = 0;
   if (out_copy == NULL)
      return "staging output pointer is NULL";
   *out_copy = NULL;

   if (device == NULL || resource == NULL || info == NULL || geom == NULL)
      return "D3D11 device, resource or description is NULL";

   if (bytes_per_element == 0)
      return "bytes per element is 0";

   switch (info->dimension) {
   case RUSTICL_D3D11_DIMENSION_BUFFER: {
      ID3D11Buffer *app = (ID3D11Buffer *)resource;
      D3D11_BUFFER_DESC app_desc;
      D3D11_BUFFER_DESC desc;
      ID3D11Buffer *buffer = NULL;

      /* 结构化缓冲照抄标志与步长：读回结构化缓冲的通常做法就是这样建 STAGING，别的杂项位
       * （共享、绘制参数、原始视图）STAGING 不收，去掉 */
      app->lpVtbl->GetDesc(app, &app_desc);
      memset(&desc, 0, sizeof(desc));
      desc.ByteWidth = geom->width;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
      desc.MiscFlags = app_desc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      desc.StructureByteStride = desc.MiscFlags != 0 ? app_desc.StructureByteStride : 0;
      hr = device->lpVtbl->CreateBuffer(device, &desc, NULL, &buffer);
      staging = (ID3D11Resource *)buffer;
      break;
   }
   case RUSTICL_D3D11_DIMENSION_TEXTURE2D: {
      D3D11_TEXTURE2D_DESC desc;
      ID3D11Texture2D *texture = NULL;

      memset(&desc, 0, sizeof(desc));
      desc.Width = geom->width;
      desc.Height = geom->height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = (DXGI_FORMAT)info->dxgi_format;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
      hr = device->lpVtbl->CreateTexture2D(device, &desc, NULL, &texture);
      staging = (ID3D11Resource *)texture;
      break;
   }
   case RUSTICL_D3D11_DIMENSION_TEXTURE3D: {
      D3D11_TEXTURE3D_DESC desc;
      ID3D11Texture3D *texture = NULL;

      memset(&desc, 0, sizeof(desc));
      desc.Width = geom->width;
      desc.Height = geom->height;
      desc.Depth = geom->depth;
      desc.MipLevels = 1;
      desc.Format = (DXGI_FORMAT)info->dxgi_format;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
      hr = device->lpVtbl->CreateTexture3D(device, &desc, NULL, &texture);
      staging = (ID3D11Resource *)texture;
      break;
   }
   default:
      return "resource dimension has no STAGING copy";
   }

   if (FAILED(hr) || staging == NULL) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "ID3D11Device refused the STAGING resource for the CPU copy";
   }

   *out_copy = rusticl_d3d11_copy_new(RUSTICL_D3D11_ROUTE_CPU_STAGING, (ID3D11Resource *)resource,
                                      subresource, info, geom, bytes_per_element, staging);
   if (*out_copy == NULL) {
      staging->lpVtbl->Release(staging);
      return "out of memory for the STAGING copy state";
   }
   return NULL;
}

void
rusticl_d3d11_copy_destroy(struct rusticl_d3d11_copy *copy)
{
   if (copy == NULL)
      return;
   if (copy->copy != NULL)
      copy->copy->lpVtbl->Release(copy->copy);
   if (copy->app != NULL)
      copy->app->lpVtbl->Release(copy->app);
   free(copy);
}

/* 紧排布局的行字节：缓冲是整个字节数，纹理是宽 x 每像素字节 */
static uint64_t
rusticl_d3d11_copy_row_bytes(const struct rusticl_d3d11_copy *copy)
{
   if (copy->dimension == RUSTICL_D3D11_DIMENSION_BUFFER)
      return copy->width;
   return (uint64_t)copy->width * copy->bytes_per_element;
}

uint64_t
rusticl_d3d11_copy_host_size(const struct rusticl_d3d11_copy *copy)
{
   uint64_t size = 0;

   if (copy == NULL || copy->route != RUSTICL_D3D11_ROUTE_CPU_STAGING)
      return 0;
   if (rusticl_d3d11_packed_size(rusticl_d3d11_copy_row_bytes(copy), copy->height, copy->depth,
                                 &size) != NULL)
      return 0;
   return size;
}

/* 拷贝都排在同步状态的立即上下文上。上下文与资源是同一台设备的：资源已核过由上下文属性
 * 给的那台设备建，影子与 STAGING 也建在那台设备上 */
static const char *
rusticl_d3d11_copy_check(struct rusticl_d3d11_sync *sync, struct rusticl_d3d11_copy *copy,
                         uint32_t route)
{
   if (sync == NULL || sync->context == NULL)
      return "the D3D11 interop sync state has no immediate context to copy on";
   if (copy == NULL || copy->copy == NULL || copy->app == NULL)
      return "the D3D11 copy state is NULL";
   if (copy->route != route)
      return route == RUSTICL_D3D11_ROUTE_GPU_SHADOW
                ? "the D3D11 copy state is not a GPU shadow"
                : "the D3D11 copy state is not a CPU staging copy";
   return NULL;
}

const char *
rusticl_d3d11_copy_shadow_in(struct rusticl_d3d11_sync *sync, struct rusticl_d3d11_copy *copy)
{
   const char *reason = rusticl_d3d11_copy_check(sync, copy, RUSTICL_D3D11_ROUTE_GPU_SHADOW);
   if (reason != NULL)
      return reason;

   /* pSrcBox 为空：拷整个子资源。CopySubresourceRegion 返回 void，参数不对时运行时丢掉这次
    * 拷贝 [SDK: um/d3d11.h 的 ID3D11DeviceContext::CopySubresourceRegion] */
   sync->context->lpVtbl->CopySubresourceRegion(sync->context, copy->copy, 0, 0, 0, 0, copy->app,
                                                copy->subresource, NULL);
   return NULL;
}

const char *
rusticl_d3d11_copy_shadow_out(struct rusticl_d3d11_sync *sync, struct rusticl_d3d11_copy *copy)
{
   const char *reason = rusticl_d3d11_copy_check(sync, copy, RUSTICL_D3D11_ROUTE_GPU_SHADOW);
   if (reason != NULL)
      return reason;

   sync->context->lpVtbl->CopySubresourceRegion(sync->context, copy->app, copy->subresource, 0, 0,
                                                0, copy->copy, 0, NULL);
   return NULL;
}

/* 缓冲 Map 出来的行距与层距不一定填（缓冲没有行），按紧排看待 */
static void
rusticl_d3d11_copy_mapped_pitch(const struct rusticl_d3d11_copy *copy,
                                const D3D11_MAPPED_SUBRESOURCE *mapped, uint64_t *row_pitch,
                                uint64_t *depth_pitch)
{
   uint64_t row_bytes = rusticl_d3d11_copy_row_bytes(copy);

   if (copy->dimension == RUSTICL_D3D11_DIMENSION_BUFFER) {
      *row_pitch = row_bytes;
      *depth_pitch = row_bytes;
   } else {
      *row_pitch = mapped->RowPitch;
      *depth_pitch = copy->dimension == RUSTICL_D3D11_DIMENSION_TEXTURE3D
                        ? (uint64_t)mapped->DepthPitch
                        : (uint64_t)mapped->RowPitch * copy->height;
   }
}

const char *
rusticl_d3d11_copy_download(struct rusticl_d3d11_sync *sync, struct rusticl_d3d11_copy *copy,
                            void *host, uint64_t host_size, uint32_t *out_hresult)
{
   D3D11_MAPPED_SUBRESOURCE mapped;
   uint64_t row_pitch, depth_pitch, row_bytes;
   const char *reason;
   HRESULT hr;

   if (out_hresult != NULL)
      *out_hresult = 0;

   reason = rusticl_d3d11_copy_check(sync, copy, RUSTICL_D3D11_ROUTE_CPU_STAGING);
   if (reason != NULL)
      return reason;
   if (host == NULL || host_size < rusticl_d3d11_copy_host_size(copy) ||
       rusticl_d3d11_copy_host_size(copy) == 0)
      return "host buffer is smaller than the subresource";

   sync->context->lpVtbl->CopySubresourceRegion(sync->context, copy->copy, 0, 0, 0, 0, copy->app,
                                                copy->subresource, NULL);

   /* MapFlags 为 0：阻塞到上面的拷贝做完 [SDK: um/d3d11.h 的 ID3D11DeviceContext::Map] */
   memset(&mapped, 0, sizeof(mapped));
   hr = sync->context->lpVtbl->Map(sync->context, copy->copy, 0, D3D11_MAP_READ, 0, &mapped);
   if (FAILED(hr) || mapped.pData == NULL) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "ID3D11DeviceContext::Map(D3D11_MAP_READ) failed on the STAGING copy";
   }

   row_bytes = rusticl_d3d11_copy_row_bytes(copy);
   rusticl_d3d11_copy_mapped_pitch(copy, &mapped, &row_pitch, &depth_pitch);
   reason = rusticl_d3d11_check_mapped_pitch(row_bytes, copy->height, copy->depth, row_pitch,
                                             depth_pitch);
   if (reason == NULL)
      rusticl_d3d11_repack((uint8_t *)host, row_bytes, row_bytes * copy->height,
                           (const uint8_t *)mapped.pData, row_pitch, depth_pitch, row_bytes,
                           copy->height, copy->depth);

   sync->context->lpVtbl->Unmap(sync->context, copy->copy, 0);
   return reason;
}

const char *
rusticl_d3d11_copy_upload(struct rusticl_d3d11_sync *sync, struct rusticl_d3d11_copy *copy,
                          const void *host, uint64_t host_size, uint32_t *out_hresult)
{
   D3D11_MAPPED_SUBRESOURCE mapped;
   uint64_t row_pitch, depth_pitch, row_bytes;
   const char *reason;
   HRESULT hr;

   if (out_hresult != NULL)
      *out_hresult = 0;

   reason = rusticl_d3d11_copy_check(sync, copy, RUSTICL_D3D11_ROUTE_CPU_STAGING);
   if (reason != NULL)
      return reason;
   if (host == NULL || host_size < rusticl_d3d11_copy_host_size(copy) ||
       rusticl_d3d11_copy_host_size(copy) == 0)
      return "host buffer is smaller than the subresource";

   /* STAGING 只由本结构用：上一次用它是 acquire 的下载，那时 Map(READ) 已等它做完，这里
    * 不会等别人的 GPU 工作 */
   memset(&mapped, 0, sizeof(mapped));
   hr = sync->context->lpVtbl->Map(sync->context, copy->copy, 0, D3D11_MAP_WRITE, 0, &mapped);
   if (FAILED(hr) || mapped.pData == NULL) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "ID3D11DeviceContext::Map(D3D11_MAP_WRITE) failed on the STAGING copy";
   }

   row_bytes = rusticl_d3d11_copy_row_bytes(copy);
   rusticl_d3d11_copy_mapped_pitch(copy, &mapped, &row_pitch, &depth_pitch);
   reason = rusticl_d3d11_check_mapped_pitch(row_bytes, copy->height, copy->depth, row_pitch,
                                             depth_pitch);
   if (reason == NULL)
      rusticl_d3d11_repack((uint8_t *)mapped.pData, row_pitch, depth_pitch,
                           (const uint8_t *)host, row_bytes, row_bytes * copy->height, row_bytes,
                           copy->height, copy->depth);

   sync->context->lpVtbl->Unmap(sync->context, copy->copy, 0);
   if (reason != NULL)
      return reason;

   sync->context->lpVtbl->CopySubresourceRegion(sync->context, copy->app, copy->subresource, 0, 0,
                                                0, copy->copy, 0, NULL);
   return NULL;
}
