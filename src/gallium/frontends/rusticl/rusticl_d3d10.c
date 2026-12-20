/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D10 互操作的 C 入口。
 *
 * 只在 Windows 编：D3D10 的设备是 COM 对象，其余平台没有。取 LUID 的 COM 调用与 D3D11 的
 * rusticl_d3d11_adapter_luid 完全相同（设备经 IDXGIDevice、适配器经 GetDesc），这里按 D3D10
 * 的两个设备源换算成 D3D11 的源类型后调它，不复制一份。COM 的头文件在 rusticl_d3d11.c
 * 与本文件里包含。
 *
 * 另外三件事：从 ID3D10Resource 取资源描述、取 IDXGIResource 的全局共享句柄、核对资源
 * 所属设备，以及 acquire 与 release 用的事件查询（建、End 与轮询 GetData）。判定仍写在
 * rusticl_d3d10.h 的纯函数里。
 */
// 文档：CMP-FEAT-DX9

#include "rusticl_d3d10.h"
#include "rusticl_d3d11.h"

#include <stdlib.h>
#include <string.h>

/* 本文件用到的 IID（IID_IDXGIResource、IID_ID3D10Device）直接取 SDK 头里的 DEFINE_GUID。
 * initguid.h 放在这些头之前，DEFINE_GUID 才展开成带初值的定义；不然它是一条外部声明，
 * 链接要 dxguid.lib。定义带 DECLSPEC_SELECTANY，别的翻译单元也这样包含时链接器只留一份
 * [SDK: shared/initguid.h；shared/guiddef.h 的 DEFINE_GUID]。不手抄副本：手抄的值与
 * SDK 不一致时 QueryInterface 恒返回 E_NOINTERFACE，编译期查不出来 */
#include <initguid.h>
#include <d3d10.h>
#include <dxgi.h>

/* COM 调用按 C 的写法走 vtable，不用 IDXGIResource_GetSharedHandle、
 * ID3D10Device_QueryInterface 这类方法名。原因与 rusticl_d3d11.c 相同：那批名字是
 * d3d10.h / dxgi.h 在 __cplusplus 之下才定义的宏，本文件按 C 编，宏不存在 */

const char *
rusticl_d3d10_adapter_luid(uint32_t source, void *object, uint8_t *luid)
{
   const char *reason = rusticl_d3d10_check_source(source);
   if (reason != NULL)
      return reason;

   reason = rusticl_d3d10_check_object((uint64_t)(uintptr_t)object);
   if (reason != NULL)
      return reason;

   /* 设备源与适配器源的取法两边各有一支，按同一分支换算即可。对象非空已在上面判过，
    * 全 0 的 LUID 那一句两边也一样 */
   const uint32_t source_d3d11 = source == RUSTICL_D3D10_SOURCE_DEVICE
                                    ? RUSTICL_D3D11_SOURCE_DEVICE
                                    : RUSTICL_D3D11_SOURCE_DXGI_ADAPTER;

   return rusticl_d3d11_adapter_luid(source_d3d11, object, luid);
}

void
rusticl_d3d10_retain_object(void *object)
{
   rusticl_d3d11_retain_object(object);
}

void
rusticl_d3d10_release_object(void *object)
{
   rusticl_d3d11_release_object(object);
}

/* 取资源描述：GetType 定维度，再按维度调对应接口的 GetDesc。ID3D10Buffer 与
 * ID3D10Texture1D/2D/3D 都单继承自 ID3D10Resource，同一个对象指针按维度转成对应的接口，
 * 经它自己的 lpVtbl->GetDesc 调用即可，不用 QueryInterface 与另外的 IID
 * [SDK: shared/d3d10.h 的 ID3D10BufferVtbl、ID3D10Texture1DVtbl、ID3D10Texture2DVtbl、
 * ID3D10Texture3DVtbl]。四个 GetDesc 填的描述结构各不相同，所以先按维度转接口再调 */
const char *
rusticl_d3d10_resource_desc(void *resource,
                            struct rusticl_d3d10_resource_info *info)
{
   if (resource == NULL)
      return "D3D10 resource pointer is NULL";

   if (info == NULL)
      return "resource description output pointer is NULL";

   memset(info, 0, sizeof(*info));

   ID3D10Resource *res = (ID3D10Resource *)resource;
   D3D10_RESOURCE_DIMENSION dimension = D3D10_RESOURCE_DIMENSION_UNKNOWN;

   res->lpVtbl->GetType(res, &dimension);
   info->dimension = (uint32_t)dimension;

   switch (dimension) {
   case D3D10_RESOURCE_DIMENSION_BUFFER: {
      ID3D10Buffer *buffer = (ID3D10Buffer *)resource;
      D3D10_BUFFER_DESC desc;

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
   case D3D10_RESOURCE_DIMENSION_TEXTURE1D: {
      ID3D10Texture1D *texture = (ID3D10Texture1D *)resource;
      D3D10_TEXTURE1D_DESC desc;

      texture->lpVtbl->GetDesc(texture, &desc);

      info->misc_flags = desc.MiscFlags;
      info->usage = (uint32_t)desc.Usage;
      info->dxgi_format = (uint32_t)desc.Format;
      info->width = desc.Width;
      info->height = 1;
      info->depth = 1;
      info->mip_levels = desc.MipLevels;
      info->array_size = desc.ArraySize;
      info->sample_count = 1;
      return NULL;
   }
   case D3D10_RESOURCE_DIMENSION_TEXTURE2D: {
      ID3D10Texture2D *texture = (ID3D10Texture2D *)resource;
      D3D10_TEXTURE2D_DESC desc;

      texture->lpVtbl->GetDesc(texture, &desc);

      info->misc_flags = desc.MiscFlags;
      info->usage = (uint32_t)desc.Usage;
      info->dxgi_format = (uint32_t)desc.Format;
      info->width = desc.Width;
      info->height = desc.Height;
      info->depth = 1;
      info->mip_levels = desc.MipLevels;
      info->array_size = desc.ArraySize;
      info->sample_count = desc.SampleDesc.Count;
      return NULL;
   }
   case D3D10_RESOURCE_DIMENSION_TEXTURE3D: {
      ID3D10Texture3D *texture = (ID3D10Texture3D *)resource;
      D3D10_TEXTURE3D_DESC desc;

      texture->lpVtbl->GetDesc(texture, &desc);

      info->misc_flags = desc.MiscFlags;
      info->usage = (uint32_t)desc.Usage;
      info->dxgi_format = (uint32_t)desc.Format;
      info->width = desc.Width;
      info->height = desc.Height;
      info->depth = desc.Depth;
      info->mip_levels = desc.MipLevels;
      info->array_size = 1;
      info->sample_count = 1;
      return NULL;
   }
   default:
      return "ID3D10Resource::GetType did not return a D3D10 dimension";
   }
}

/* 取全局共享句柄。D3D10 的资源实现 IDXGIResource，GetSharedHandle 对按
 * D3D10_RESOURCE_MISC_SHARED（或带键控互斥那一位）建的资源回一个 32 位的 D3DKMT 句柄；
 * 资源不是共享的时这一步失败，HRESULT 写进 out 参数让日志能写出来
 * [参考: IDXGIResource::GetSharedHandle 文档]。
 * 这个句柄不是 NT 句柄，不 CloseHandle，也不 DuplicateHandle [同上:76] */
const char *
rusticl_d3d10_shared_handle(void *resource, uint64_t *handle,
                            uint32_t *hresult)
{
   if (resource == NULL)
      return "D3D10 resource pointer is NULL";

   if (handle == NULL)
      return "shared handle output pointer is NULL";

   if (hresult != NULL)
      *hresult = 0;

   ID3D10Resource *res = (ID3D10Resource *)resource;
   IDXGIResource *dxgi_res = NULL;

   /* [SDK: shared/dxgi.h 的 IID_IDXGIResource] */
   HRESULT hr = res->lpVtbl->QueryInterface(res, &IID_IDXGIResource,
                                            (void **)&dxgi_res);
   if (FAILED(hr) || dxgi_res == NULL) {
      if (hresult != NULL)
         *hresult = (uint32_t)hr;
      return "ID3D10Resource::QueryInterface(IDXGIResource) failed";
   }

   HANDLE shared = NULL;

   hr = dxgi_res->lpVtbl->GetSharedHandle(dxgi_res, &shared);
   dxgi_res->lpVtbl->Release(dxgi_res);

   /* 非共享资源实测返回 S_OK 但句柄为空，与调用失败分开写：调用失败时 HRESULT 非 0，
    * 调用成功而句柄为空时 HRESULT 是 S_OK */
   if (FAILED(hr)) {
      if (hresult != NULL)
         *hresult = (uint32_t)hr;
      return "IDXGIResource::GetSharedHandle failed";
   }

   if (shared == NULL) {
      if (hresult != NULL)
         *hresult = (uint32_t)hr;
      return "IDXGIResource::GetSharedHandle returned S_OK with a NULL handle";
   }

   *handle = (uint64_t)(uintptr_t)shared;
   return NULL;
}

/* 取设备对象的 ID3D10Device 指针，用来比两个设备是不是同一个对象：应用交给
 * CL_CONTEXT_D3D10_DEVICE_KHR 的可以是 ID3D10Device1，指针值不一定与 GetDevice 回
 * 的相同，两边按同一个 IID 再问一次才能比。IID_ID3D10Device 由本文件经 initguid.h
 * 定义 [SDK: um/d3d10.h 的 IID_ID3D10Device]。取到的指针加了一次引用，调用方放 */
static IUnknown *
rusticl_d3d10_identity(IUnknown *object)
{
   IUnknown *identity = NULL;

   if (FAILED(object->lpVtbl->QueryInterface(object, &IID_ID3D10Device,
                                             (void **)&identity)))
      return NULL;
   return identity;
}

/* 资源是不是 device 建的。ID3D10Resource 继承 ID3D10DeviceChild，GetDevice 回建它的设备
 * 并加一次引用，没有失败返回 [SDK: um/d3d10.h 的 ID3D10DeviceChildVtbl] */
const char *
rusticl_d3d10_check_resource_device(void *resource, void *device)
{
   if (resource == NULL)
      return "D3D10 resource pointer is NULL";

   if (device == NULL)
      return "D3D10 device of the context is NULL";

   ID3D10Resource *res = (ID3D10Resource *)resource;
   ID3D10Device *owner = NULL;

   res->lpVtbl->GetDevice(res, &owner);
   if (owner == NULL)
      return "ID3D10DeviceChild::GetDevice returned no device";

   IUnknown *a = rusticl_d3d10_identity((IUnknown *)owner);
   IUnknown *b = rusticl_d3d10_identity((IUnknown *)device);
   owner->lpVtbl->Release(owner);

   const char *reason = NULL;
   if (a == NULL || b == NULL)
      reason = "QueryInterface(ID3D10Device) failed on the resource device "
               "or the context device";
   else if (a != b)
      reason = "the resource was created by another D3D10 device than "
               "CL_CONTEXT_D3D10_DEVICE_KHR of the context";

   if (a != NULL)
      a->lpVtbl->Release(a);
   if (b != NULL)
      b->lpVtbl->Release(b);
   return reason;
}

/* ---- acquire 与 release 的同步 ------------------------------------------------ */

/* 一个 CL 上下文的同步状态：上下文那台 ID3D10Device 与一个惰性建的事件查询对象。D3D10
 * 没有立即上下文，命令直接交给设备，所以这里只需要设备。calloc 清零的 SRWLOCK 即
 * SRWLOCK_INIT [SDK: um/synchapi.h 的 SRWLOCK_INIT] */
struct rusticl_d3d10_sync {
   SRWLOCK lock;
   ID3D10Device *device;
   ID3D10Query *event_query;
};

int
rusticl_d3d10_sync_init(void *device_ptr, struct rusticl_d3d10_sync **out_sync,
                        const char **out_reason, uint32_t *out_hresult)
{
   ID3D10Device *device = (ID3D10Device *)device_ptr;
   struct rusticl_d3d10_sync *sync;

   if (out_sync == NULL)
      return -1;

   *out_sync = NULL;
   if (out_reason != NULL)
      *out_reason = NULL;
   if (out_hresult != NULL)
      *out_hresult = 0;

   if (device == NULL) {
      if (out_reason != NULL)
         *out_reason = "D3D10 device pointer is NULL";
      return -1;
   }

   sync = (struct rusticl_d3d10_sync *)calloc(1, sizeof(*sync));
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
rusticl_d3d10_sync_destroy(struct rusticl_d3d10_sync *sync)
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
rusticl_d3d10_sync_lock(struct rusticl_d3d10_sync *sync)
{
   if (sync != NULL)
      AcquireSRWLockExclusive(&sync->lock);
}

void
rusticl_d3d10_sync_unlock(struct rusticl_d3d10_sync *sync)
{
   if (sync != NULL)
      ReleaseSRWLockExclusive(&sync->lock);
}

/* 事件查询：Flush 把此前的命令交给 GPU，再 End 一个 D3D10_QUERY_EVENT，读到 S_OK 就是
 * 那些命令都做完了。D3D10 的 End 与 GetData 是查询对象自己的方法，不在设备上
 * [SDK: um/d3d10.h 的 ID3D10Asynchronous::End、GetData；D3D10_QUERY_EVENT]。GetData 回
 * S_FALSE 表示还没到，隔 1 毫秒再问；D3D10_ASYNC_GETDATA_DONOTFLUSH 不设，让 GetData 自己
 * 冲刷。设备丢失时返回 DXGI_ERROR_DEVICE_REMOVED，按失败返回 */
int
rusticl_d3d10_sync_drain(struct rusticl_d3d10_sync *sync, uint32_t *hresult)
{
   HRESULT hr;

   if (hresult != NULL)
      *hresult = 0;

   if (sync == NULL || sync->device == NULL)
      return -1;

   if (sync->event_query == NULL) {
      D3D10_QUERY_DESC desc;

      desc.Query = D3D10_QUERY_EVENT;
      desc.MiscFlags = 0;

      hr = sync->device->lpVtbl->CreateQuery(sync->device, &desc,
                                             &sync->event_query);
      if (FAILED(hr) || sync->event_query == NULL) {
         sync->event_query = NULL;
         if (hresult != NULL)
            *hresult = (uint32_t)hr;
         return -1;
      }
   }

   sync->device->lpVtbl->Flush(sync->device);

   ID3D10Asynchronous *async = (ID3D10Asynchronous *)sync->event_query;

   async->lpVtbl->End(async);

   for (;;) {
      hr = async->lpVtbl->GetData(async, NULL, 0, 0);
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

/* 一个拷贝式对象。app 是应用的资源（一份引用），staging 是 STAGING 资源（本结构建，一份
 * 引用）。width、height、depth 是子资源的大小，缓冲的 width 是字节数 */
struct rusticl_d3d10_copy {
   uint32_t dimension;
   ID3D10Resource *app;
   uint32_t subresource;
   ID3D10Resource *staging;
   uint32_t width;
   uint32_t height;
   uint32_t depth;
   uint32_t bytes_per_element;
};

const char *
rusticl_d3d10_copy_create_staging(
   void *device_ptr, void *resource, uint32_t subresource,
   const struct rusticl_d3d10_resource_info *info,
   const struct rusticl_d3d11_subresource_geom *geom, uint32_t bytes_per_element,
   struct rusticl_d3d10_copy **out_copy, uint32_t *out_hresult)
{
   ID3D10Device *device = (ID3D10Device *)device_ptr;
   ID3D10Resource *staging = NULL;
   struct rusticl_d3d10_copy *copy;
   HRESULT hr = E_FAIL;

   if (out_hresult != NULL)
      *out_hresult = 0;
   if (out_copy == NULL)
      return "staging output pointer is NULL";
   *out_copy = NULL;

   if (device == NULL || resource == NULL || info == NULL || geom == NULL)
      return "D3D10 device, resource or description is NULL";

   if (bytes_per_element == 0)
      return "bytes per element is 0";

   /* STAGING 资源按子资源的大小与格式建：单 mip、单层，格式照应用资源，缓冲照字节数。
    * 绑定标志为 0：D3D10 的 STAGING 资源不能再绑到管线上
    * [SDK: um/d3d10.h 的 D3D10_BUFFER_DESC、D3D10_TEXTURE2D_DESC、D3D10_TEXTURE3D_DESC] */
   switch (info->dimension) {
   case RUSTICL_D3D10_DIMENSION_BUFFER: {
      D3D10_BUFFER_DESC desc;
      ID3D10Buffer *buffer = NULL;

      memset(&desc, 0, sizeof(desc));
      desc.ByteWidth = geom->width;
      desc.Usage = D3D10_USAGE_STAGING;
      desc.BindFlags = 0;
      desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ | D3D10_CPU_ACCESS_WRITE;
      desc.MiscFlags = 0;

      hr = device->lpVtbl->CreateBuffer(device, &desc, NULL, &buffer);
      staging = (ID3D10Resource *)buffer;
      break;
   }
   case RUSTICL_D3D10_DIMENSION_TEXTURE2D: {
      D3D10_TEXTURE2D_DESC desc;
      ID3D10Texture2D *texture = NULL;

      memset(&desc, 0, sizeof(desc));
      desc.Width = geom->width;
      desc.Height = geom->height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = (DXGI_FORMAT)info->dxgi_format;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D10_USAGE_STAGING;
      desc.BindFlags = 0;
      desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ | D3D10_CPU_ACCESS_WRITE;
      desc.MiscFlags = 0;

      hr = device->lpVtbl->CreateTexture2D(device, &desc, NULL, &texture);
      staging = (ID3D10Resource *)texture;
      break;
   }
   case RUSTICL_D3D10_DIMENSION_TEXTURE3D: {
      D3D10_TEXTURE3D_DESC desc;
      ID3D10Texture3D *texture = NULL;

      memset(&desc, 0, sizeof(desc));
      desc.Width = geom->width;
      desc.Height = geom->height;
      desc.Depth = geom->depth;
      desc.MipLevels = 1;
      desc.Format = (DXGI_FORMAT)info->dxgi_format;
      desc.Usage = D3D10_USAGE_STAGING;
      desc.BindFlags = 0;
      desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ | D3D10_CPU_ACCESS_WRITE;
      desc.MiscFlags = 0;

      hr = device->lpVtbl->CreateTexture3D(device, &desc, NULL, &texture);
      staging = (ID3D10Resource *)texture;
      break;
   }
   default:
      return "resource dimension has no STAGING copy";
   }

   if (FAILED(hr) || staging == NULL) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "ID3D10Device refused the STAGING resource for the CPU copy";
   }

   copy = (struct rusticl_d3d10_copy *)calloc(1, sizeof(*copy));
   if (copy == NULL) {
      staging->lpVtbl->Release(staging);
      return "out of memory for the STAGING copy state";
   }

   copy->dimension = info->dimension;
   ((ID3D10Resource *)resource)->lpVtbl->AddRef((ID3D10Resource *)resource);
   copy->app = (ID3D10Resource *)resource;
   copy->subresource = subresource;
   copy->staging = staging;
   copy->width = geom->width;
   copy->height = geom->height;
   copy->depth = geom->depth;
   copy->bytes_per_element = bytes_per_element;

   *out_copy = copy;
   return NULL;
}

void
rusticl_d3d10_copy_destroy(struct rusticl_d3d10_copy *copy)
{
   if (copy == NULL)
      return;
   if (copy->staging != NULL)
      copy->staging->lpVtbl->Release(copy->staging);
   if (copy->app != NULL)
      copy->app->lpVtbl->Release(copy->app);
   free(copy);
}

/* 计划算 host_size：维度不是三种可拷贝的之一时回 0 */
uint64_t
rusticl_d3d10_copy_host_size(const struct rusticl_d3d10_copy *copy)
{
   struct rusticl_d3d10_copy_plan plan;

   if (copy == NULL)
      return 0;
   if (rusticl_d3d10_copy_plan(copy->dimension, copy->width, copy->height,
                               copy->depth, copy->bytes_per_element,
                               &plan) != NULL)
      return 0;
   return plan.total_bytes;
}

/* 拷贝都排在同步状态的设备上。上下文与资源是同一台设备的：资源已核过由上下文属性给的那台
 * 设备建，STAGING 也建在那台设备上 */
static const char *
rusticl_d3d10_copy_check(struct rusticl_d3d10_sync *sync,
                         struct rusticl_d3d10_copy *copy)
{
   if (sync == NULL || sync->device == NULL)
      return "the D3D10 interop sync state has no device to copy on";
   if (copy == NULL || copy->staging == NULL || copy->app == NULL)
      return "the D3D10 copy state is NULL";
   return NULL;
}

static const char *
rusticl_d3d10_copy_plan_of(const struct rusticl_d3d10_copy *copy,
                           struct rusticl_d3d10_copy_plan *plan)
{
   return rusticl_d3d10_copy_plan(copy->dimension, copy->width, copy->height,
                                  copy->depth, copy->bytes_per_element, plan);
}

/* 一块一块地搬：一层之内按 chunk_rows 分行块。主机缓冲一侧的行距是行字节、层距是
 * 行字节 x 行数；Map 出来那一侧用它的行距与层距 */
static void
rusticl_d3d10_copy_chunk(uint8_t *dst, uint64_t dst_row_pitch,
                         uint64_t dst_slice_pitch, const uint8_t *src,
                         uint64_t src_row_pitch, uint64_t src_slice_pitch,
                         const struct rusticl_d3d10_copy_plan *plan)
{
   uint32_t chunks_per_slice =
      (plan->rows + plan->chunk_rows - 1) / plan->chunk_rows;

   for (uint32_t slice = 0; slice < plan->slices; slice++) {
      for (uint32_t chunk = 0; chunk < chunks_per_slice; chunk++) {
         uint32_t first_row = chunk * plan->chunk_rows;
         uint32_t rows_here = plan->rows - first_row;
         uint64_t src_offset, dst_offset;

         if (rows_here > plan->chunk_rows)
            rows_here = plan->chunk_rows;

         src_offset = (uint64_t)slice * src_slice_pitch +
                      (uint64_t)first_row * src_row_pitch;
         dst_offset = (uint64_t)slice * dst_slice_pitch +
                      (uint64_t)first_row * dst_row_pitch;

         rusticl_d3d11_repack(dst + dst_offset, dst_row_pitch,
                              dst_row_pitch * plan->chunk_rows,
                              src + src_offset, src_row_pitch,
                              src_row_pitch * plan->chunk_rows, plan->row_bytes,
                              rows_here, 1);
      }
   }
}

/* STAGING 资源的 Map：三种维度各有自己的 Map 与 Unmap，行距与层距也各在自己的结构里
 * （D3D10_MAPPED_TEXTURE2D 只有行距，三维的还有层距，缓冲的只有一段连续内存）
 * [SDK: um/d3d10.h 的 ID3D10Buffer::Map、ID3D10Texture2D::Map、ID3D10Texture3D::Map] */
static HRESULT
rusticl_d3d10_copy_map(struct rusticl_d3d10_copy *copy, D3D10_MAP type,
                       void **data, uint64_t *row_pitch, uint64_t *depth_pitch)
{
   switch (copy->dimension) {
   case RUSTICL_D3D10_DIMENSION_BUFFER: {
      ID3D10Buffer *buffer = (ID3D10Buffer *)copy->staging;
      HRESULT hr = buffer->lpVtbl->Map(buffer, type, 0, data);

      /* 缓冲没有行距与层距，按紧排看待：整个字节数就是一段连续内存 */
      *row_pitch = rusticl_d3d10_copy_host_size(copy);
      *depth_pitch = *row_pitch;
      return hr;
   }
   case RUSTICL_D3D10_DIMENSION_TEXTURE2D: {
      ID3D10Texture2D *texture = (ID3D10Texture2D *)copy->staging;
      D3D10_MAPPED_TEXTURE2D mapped;
      HRESULT hr;

      memset(&mapped, 0, sizeof(mapped));
      hr = texture->lpVtbl->Map(texture, 0, type, 0, &mapped);
      *data = mapped.pData;
      *row_pitch = mapped.RowPitch;
      *depth_pitch = (uint64_t)mapped.RowPitch * copy->height;
      return hr;
   }
   case RUSTICL_D3D10_DIMENSION_TEXTURE3D: {
      ID3D10Texture3D *texture = (ID3D10Texture3D *)copy->staging;
      D3D10_MAPPED_TEXTURE3D mapped;
      HRESULT hr;

      memset(&mapped, 0, sizeof(mapped));
      hr = texture->lpVtbl->Map(texture, 0, type, 0, &mapped);
      *data = mapped.pData;
      *row_pitch = mapped.RowPitch;
      *depth_pitch = mapped.DepthPitch;
      return hr;
   }
   default:
      return E_FAIL;
   }
}

static void
rusticl_d3d10_copy_unmap(struct rusticl_d3d10_copy *copy)
{
   switch (copy->dimension) {
   case RUSTICL_D3D10_DIMENSION_BUFFER: {
      ID3D10Buffer *buffer = (ID3D10Buffer *)copy->staging;
      buffer->lpVtbl->Unmap(buffer);
      break;
   }
   case RUSTICL_D3D10_DIMENSION_TEXTURE2D: {
      ID3D10Texture2D *texture = (ID3D10Texture2D *)copy->staging;
      texture->lpVtbl->Unmap(texture, 0);
      break;
   }
   case RUSTICL_D3D10_DIMENSION_TEXTURE3D: {
      ID3D10Texture3D *texture = (ID3D10Texture3D *)copy->staging;
      texture->lpVtbl->Unmap(texture, 0);
      break;
   }
   default:
      break;
   }
}

const char *
rusticl_d3d10_copy_download(struct rusticl_d3d10_sync *sync,
                            struct rusticl_d3d10_copy *copy, void *host,
                            uint64_t host_size, uint32_t *out_hresult)
{
   struct rusticl_d3d10_copy_plan plan;
   uint64_t row_pitch = 0, depth_pitch = 0;
   const char *reason;
   void *data = NULL;
   HRESULT hr;

   if (out_hresult != NULL)
      *out_hresult = 0;

   reason = rusticl_d3d10_copy_check(sync, copy);
   if (reason != NULL)
      return reason;

   reason = rusticl_d3d10_copy_plan_of(copy, &plan);
   if (reason != NULL)
      return reason;

   if (host == NULL || host_size < plan.total_bytes)
      return "host buffer is smaller than the subresource";

   /* pSrcBox 为空：拷整个子资源。CopySubresourceRegion 返回 void，参数不对时运行时丢掉
    * 这次拷贝 [SDK: um/d3d10.h 的 ID3D10Device::CopySubresourceRegion] */
   sync->device->lpVtbl->CopySubresourceRegion(sync->device, copy->staging, 0, 0, 0,
                                               0, copy->app, copy->subresource,
                                               NULL);

   /* MapFlags 为 0：阻塞到上面的拷贝做完，STAGING 资源的 Map(READ) 会等 GPU
    * [SDK: um/d3d10.h 的 D3D10_MAP、ID3D10Texture2D::Map] */
   hr = rusticl_d3d10_copy_map(copy, D3D10_MAP_READ, &data, &row_pitch,
                               &depth_pitch);
   if (FAILED(hr) || data == NULL) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "Map(D3D10_MAP_READ) failed on the STAGING copy";
   }

   reason = rusticl_d3d11_check_mapped_pitch(plan.row_bytes, plan.rows,
                                             plan.slices, row_pitch,
                                             depth_pitch);
   if (reason == NULL)
      rusticl_d3d10_copy_chunk((uint8_t *)host, plan.row_bytes, plan.slice_bytes,
                               (const uint8_t *)data, row_pitch, depth_pitch,
                               &plan);

   rusticl_d3d10_copy_unmap(copy);
   return reason;
}

const char *
rusticl_d3d10_copy_upload(struct rusticl_d3d10_sync *sync,
                          struct rusticl_d3d10_copy *copy, const void *host,
                          uint64_t host_size, uint32_t *out_hresult)
{
   struct rusticl_d3d10_copy_plan plan;
   uint64_t row_pitch = 0, depth_pitch = 0;
   const char *reason;
   void *data = NULL;
   HRESULT hr;

   if (out_hresult != NULL)
      *out_hresult = 0;

   reason = rusticl_d3d10_copy_check(sync, copy);
   if (reason != NULL)
      return reason;

   reason = rusticl_d3d10_copy_plan_of(copy, &plan);
   if (reason != NULL)
      return reason;

   if (host == NULL || host_size < plan.total_bytes)
      return "host buffer is smaller than the subresource";

   /* STAGING 只由本结构用：上一次用它是 acquire 的下载，那时 Map(READ) 已等它做完，这里
    * 不会等别人的 GPU 工作 */
   hr = rusticl_d3d10_copy_map(copy, D3D10_MAP_WRITE, &data, &row_pitch,
                               &depth_pitch);
   if (FAILED(hr) || data == NULL) {
      if (out_hresult != NULL)
         *out_hresult = (uint32_t)hr;
      return "Map(D3D10_MAP_WRITE) failed on the STAGING copy";
   }

   reason = rusticl_d3d11_check_mapped_pitch(plan.row_bytes, plan.rows,
                                             plan.slices, row_pitch,
                                             depth_pitch);
   if (reason == NULL)
      rusticl_d3d10_copy_chunk((uint8_t *)data, row_pitch, depth_pitch,
                               (const uint8_t *)host, plan.row_bytes,
                               plan.slice_bytes, &plan);

   rusticl_d3d10_copy_unmap(copy);
   if (reason != NULL)
      return reason;

   sync->device->lpVtbl->CopySubresourceRegion(sync->device, copy->app,
                                               copy->subresource, 0, 0, 0,
                                               copy->staging, 0, NULL);
   return NULL;
}
