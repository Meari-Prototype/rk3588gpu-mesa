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
 * WGL_NV_DX_interop 的暂存路线。
 *
 * 缓冲、一维与三维纹理没有共享句柄可交，D3D9 的缓冲与体积纹理也没有共享表
 * 面，因此 GL 一侧改用 GL 自己的存储，两侧的内容在 CPU 上搬运：
 *   - 注册时按 D3D 描述在 GL 名字上建同尺寸、同格式的存储；
 *   - 锁定时（access 不是 WRITE_DISCARD）先把 D3D 一侧复制到一份 STAGING 资
 *     源，Map 读出后写进 GL 存储；
 *   - 解锁时（access 不是 READ_ONLY）GL 把写入提交并完成，读回后写进另一份
 *     STAGING 资源，再复制回原资源。
 *
 * 两份 STAGING 资源在首次用到时建（读一份、写一份），之后按对象复用。
 * D3D11 与 D3D10 的暂存资源按 stw_dxinterop_staging_plan_make 给出的描述建；
 * D3D9 没有暂存资源，直接 Lock 或 LockBox 原资源，注册阶段已判过它锁得住。
 *
 * 同步的两个方向都在本文件里排 CPU 等待，不依赖 stw_dxinterop_sync.c 选出的路
 * 线：锁定时 GL 存储要整份换掉，解锁时要读回它的内容，两次都必须等 GL 一侧此
 * 前的命令做完。入口仍然照设备选定的路线排一次同步，那是给副本路线用的；暂存
 * 路线的读写都发生在 CPU 上，自己等的这一份不能省。
 *
 * 只在 D3D 一侧用 CopyResource、Map、Unmap、Lock、LockBox 与 Unlock，只在 GL
 * 一侧用 pipe_context 的 buffer_subdata、texture_subdata、buffer_map 与
 * texture_map。不改应用的管线状态，D3D 调用前后 Enter/Leave 成对。
 *
 * 结构只有本文件与入口用到，因此声明写在 stw_ext_dxinterop.c，本文件不另建头
 * 文件。
 */

#include "main/mtypes.h"
#include "state_tracker/st_cb_bitmap.h"
#include "state_tracker/st_context.h"

#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/format/u_format.h"
#include "util/log.h"
#include "util/macros.h"
#include "util/os_time.h"

#include <windows.h>

#include <initguid.h>
#include <d3d11_4.h>
#include <d3d10.h>
#include <d3d9.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stw_ext_dxinterop.h"
#include "stw_dxinterop_rules.h"

/* 判定头里的暂存取值与 SDK 相同：单测只编判定头，值在那边按原值写，这里当场
 * 对齐。D3D10 与 D3D11 的暂存用法与 CPU 访问位取值相同。 */
static_assert(STW_DXINTEROP_USAGE_STAGING == D3D11_USAGE_STAGING,
              "D3D11_USAGE_STAGING value must match d3d11.h");
static_assert(STW_DXINTEROP_CPU_ACCESS_READ == D3D11_CPU_ACCESS_READ,
              "D3D11_CPU_ACCESS_READ value must match d3d11.h");
static_assert(STW_DXINTEROP_CPU_ACCESS_WRITE == D3D11_CPU_ACCESS_WRITE,
              "D3D11_CPU_ACCESS_WRITE value must match d3d11.h");
static_assert(STW_DXINTEROP_USAGE_STAGING == D3D10_USAGE_STAGING,
              "D3D10_USAGE_STAGING value must match d3d10.h");
static_assert(STW_DXINTEROP_CPU_ACCESS_READ == D3D10_CPU_ACCESS_READ,
              "D3D10_CPU_ACCESS_READ value must match d3d10.h");
static_assert(STW_DXINTEROP_CPU_ACCESS_WRITE == D3D10_CPU_ACCESS_WRITE,
              "D3D10_CPU_ACCESS_WRITE value must match d3d10.h");

/* 一台互操作设备的立即上下文与多线程保护。副本路线与同步路线各有一份同样的
 * 状态，三份互不共享：各自用自己的临界区串行，持锁范围不跨越对方的调用。 */
struct stw_dxinterop_staging_device {
   struct stw_dxinterop_device *device;

   /* D3D11 的立即上下文；D3D10 的设备本身就是立即上下文；D3D9Ex 的设备接口。 */
   ID3D11DeviceContext *context11;
   ID3D10Device *device10;
   IDirect3DDevice9 *device9;

   /* 设备没有多线程接口时为 NULL，Enter/Leave 不成对调用。 */
   ID3D11Multithread *multithread11;
   ID3D10Multithread *multithread10;

   /* 让同一台设备上的两次搬运串行。 */
   CRITICAL_SECTION mutex;

   /* 每台设备第一次走暂存路线时写一行，此后只计数由注册行体现。 */
   bool logged;

   struct stw_dxinterop_staging_device *next;
};

/* 一个已注册对象的暂存路线状态。原资源与两份暂存资源按 api 与 kind 取一个成
 * 员；原资源在注册时取一份引用，暂存资源在首次锁定时建，注销时全部放掉。 */
struct stw_dxinterop_staging {
   enum stw_dxinterop_api api;
   enum stw_dxinterop_staging_kind kind;
   /* 原资源的类型，日志与 D3D9 的顶点、索引缓冲之分用它。 */
   enum stw_dxinterop_dx_kind dx_kind;
   enum pipe_format format;
   unsigned dx_format;
   unsigned width;
   unsigned height;
   unsigned depth;
   unsigned array_size;
   unsigned mip_levels;
   bool lock9;

   struct stw_dxinterop_staging_desc read_desc;
   struct stw_dxinterop_staging_desc write_desc;

   union {
      ID3D11Buffer *buffer11;
      ID3D11Texture1D *texture1d11;
      ID3D11Texture3D *texture3d11;
      ID3D10Buffer *buffer10;
      ID3D10Texture1D *texture1d10;
      ID3D10Texture3D *texture3d10;
      IDirect3DVertexBuffer9 *vertex9;
      IDirect3DIndexBuffer9 *index9;
      IDirect3DVolumeTexture9 *volume9;
   } src;

   union {
      ID3D11Buffer *buffer11;
      ID3D11Texture1D *texture1d11;
      ID3D11Texture3D *texture3d11;
      ID3D10Buffer *buffer10;
      ID3D10Texture1D *texture1d10;
      ID3D10Texture3D *texture3d10;
   } read, write;
   bool read_created;
   bool write_created;
};

static struct stw_dxinterop_staging_device *stw_dxinterop_staging_devices;

/* 本模块的拒绝：写原因枚举与一段带取值的说明，由入口写进日志并取错误码。 */
#define STW_DXINTEROP_STAGING_FAIL(why, ...)                                   \
   do {                                                                        \
      *reason = (why);                                                         \
      snprintf(detail, size, __VA_ARGS__);                                     \
      return false;                                                            \
   } while (0)

/* 取这台设备的暂存状态，没有时建一个。查表与建表只持进程级的锁，返回之后调用
 * 方自己取状态的临界区。 */
static bool
stw_dxinterop_staging_device_get(struct stw_dxinterop_device *device,
                                 struct stw_dxinterop_staging_device **out,
                                 enum stw_dxinterop_reason *reason, char *detail,
                                 size_t size)
{
   struct stw_dxinterop_staging_device *state;

   stw_dxinterop_lock();
   for (state = stw_dxinterop_staging_devices; state; state = state->next) {
      if (state->device == device)
         break;
   }

   if (state == NULL) {
      state = calloc(1, sizeof(*state));
      if (state != NULL) {
         InitializeCriticalSection(&state->mutex);
         state->device = device;
         state->next = stw_dxinterop_staging_devices;
         stw_dxinterop_staging_devices = state;
      }
   }
   stw_dxinterop_unlock();

   if (state == NULL) {
      STW_DXINTEROP_STAGING_FAIL(
         STW_DXINTEROP_REASON_STAGING_CREATE,
         "allocate %zu bytes for the staging state of device=%p", sizeof(*state),
         (void *)device);
   }

   *out = state;
   return true;
}

/* 第一次用到时取立即上下文与多线程接口。调用方已持状态的临界区。 */
static bool
stw_dxinterop_staging_ensure(struct stw_dxinterop_staging_device *state,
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
         STW_DXINTEROP_STAGING_FAIL(
            STW_DXINTEROP_REASON_STAGING_CREATE,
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

   STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_CREATE,
                              "device=%p api=%s cannot stage", (void *)device,
                              stw_dxinterop_api_name(device->api));
}

/* 调立即上下文前后进互斥。设备没有多线程保护时这两个调用没有作用，保留它们，
 * 代码路径只有一条。 */
static void
stw_dxinterop_staging_enter(struct stw_dxinterop_staging_device *state)
{
   if (state->multithread11 != NULL)
      state->multithread11->lpVtbl->Enter(state->multithread11);
   else if (state->multithread10 != NULL)
      state->multithread10->lpVtbl->Enter(state->multithread10);
}

static void
stw_dxinterop_staging_leave(struct stw_dxinterop_staging_device *state)
{
   if (state->multithread11 != NULL)
      state->multithread11->lpVtbl->Leave(state->multithread11);
   else if (state->multithread10 != NULL)
      state->multithread10->lpVtbl->Leave(state->multithread10);
}

/* 资源第一级的字节数，写进每台设备的第一行日志。缓冲就是字节数；纹理按第一
 * 级的行距乘行数、层数与层高。 */
static unsigned long long
stw_dxinterop_staging_bytes(const struct stw_dxinterop_staging *staging)
{
   if (staging->kind == STW_DXINTEROP_STAGING_BUFFER)
      return staging->width;

   return (unsigned long long)util_format_get_stride(staging->format,
                                                     staging->width) *
          staging->height *
          (staging->kind == STW_DXINTEROP_STAGING_TEXTURE3D ? staging->depth
                                                            : 1) *
          staging->array_size;
}

/* 原资源的 IUnknown 接口，注销时 Release。 */
static IUnknown *
stw_dxinterop_staging_src_unknown(const struct stw_dxinterop_staging *staging)
{
   switch (staging->api) {
   case STW_DXINTEROP_API_D3D11:
      switch (staging->kind) {
      case STW_DXINTEROP_STAGING_BUFFER:
         return (IUnknown *)staging->src.buffer11;
      case STW_DXINTEROP_STAGING_TEXTURE1D:
         return (IUnknown *)staging->src.texture1d11;
      case STW_DXINTEROP_STAGING_TEXTURE3D:
         return (IUnknown *)staging->src.texture3d11;
      default:
         return NULL;
      }
   case STW_DXINTEROP_API_D3D10:
      switch (staging->kind) {
      case STW_DXINTEROP_STAGING_BUFFER:
         return (IUnknown *)staging->src.buffer10;
      case STW_DXINTEROP_STAGING_TEXTURE1D:
         return (IUnknown *)staging->src.texture1d10;
      case STW_DXINTEROP_STAGING_TEXTURE3D:
         return (IUnknown *)staging->src.texture3d10;
      default:
         return NULL;
      }
   case STW_DXINTEROP_API_D3D9EX:
      switch (staging->dx_kind) {
      case STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER:
         return (IUnknown *)staging->src.vertex9;
      case STW_DXINTEROP_DX_D3D9_INDEX_BUFFER:
         return (IUnknown *)staging->src.index9;
      case STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE:
         return (IUnknown *)staging->src.volume9;
      default:
         return NULL;
      }
   case STW_DXINTEROP_API_NONE:
      break;
   }

   return NULL;
}

/* 建一份 D3D11 的暂存资源。读的一份 CPU 可读，写的一份 CPU 可写。 */
static bool
stw_dxinterop_staging_create_d3d11(
   struct stw_dxinterop_staging_device *state,
   struct stw_dxinterop_staging *staging,
   const struct stw_dxinterop_staging_desc *desc, bool read,
   enum stw_dxinterop_reason *reason, char *detail, size_t size)
{
   ID3D11Device *device = (ID3D11Device *)state->device->device;
   HRESULT hr = S_OK;

   switch (desc->kind) {
   case STW_DXINTEROP_STAGING_BUFFER: {
      const D3D11_BUFFER_DESC d = {
         .ByteWidth = desc->width,
         .Usage = (D3D11_USAGE)desc->usage,
         .BindFlags = desc->bind_flags,
         .CPUAccessFlags = desc->cpu_access_flags,
         .MiscFlags = desc->misc_flags,
         .StructureByteStride = 0,
      };
      ID3D11Buffer *buffer = NULL;

      hr = device->lpVtbl->CreateBuffer(device, &d, NULL, &buffer);
      if (FAILED(hr) || buffer == NULL)
         STW_DXINTEROP_STAGING_FAIL(
            STW_DXINTEROP_REASON_STAGING_CREATE,
            "ID3D11Device::CreateBuffer(staging ByteWidth=%u cpu=0x%X) failed "
            "(hr=0x%08lx)",
            desc->width, desc->cpu_access_flags, (unsigned long)hr);

      if (read)
         staging->read.buffer11 = buffer;
      else
         staging->write.buffer11 = buffer;
      break;
   }
   case STW_DXINTEROP_STAGING_TEXTURE1D: {
      const D3D11_TEXTURE1D_DESC d = {
         .Width = desc->width,
         .MipLevels = desc->mip_levels,
         .ArraySize = desc->array_size,
         .Format = (DXGI_FORMAT)desc->format,
         .Usage = (D3D11_USAGE)desc->usage,
         .BindFlags = desc->bind_flags,
         .CPUAccessFlags = desc->cpu_access_flags,
         .MiscFlags = desc->misc_flags,
      };
      ID3D11Texture1D *texture = NULL;

      hr = device->lpVtbl->CreateTexture1D(device, &d, NULL, &texture);
      if (FAILED(hr) || texture == NULL)
         STW_DXINTEROP_STAGING_FAIL(
            STW_DXINTEROP_REASON_STAGING_CREATE,
            "ID3D11Device::CreateTexture1D(staging %ux%u fmt=%u mip=%u "
            "array=%u cpu=0x%X) failed (hr=0x%08lx)",
            desc->width, desc->height, desc->format, desc->mip_levels,
            desc->array_size, desc->cpu_access_flags, (unsigned long)hr);

      if (read)
         staging->read.texture1d11 = texture;
      else
         staging->write.texture1d11 = texture;
      break;
   }
   case STW_DXINTEROP_STAGING_TEXTURE3D: {
      const D3D11_TEXTURE3D_DESC d = {
         .Width = desc->width,
         .Height = desc->height,
         .Depth = desc->depth,
         .MipLevels = desc->mip_levels,
         .Format = (DXGI_FORMAT)desc->format,
         .Usage = (D3D11_USAGE)desc->usage,
         .BindFlags = desc->bind_flags,
         .CPUAccessFlags = desc->cpu_access_flags,
         .MiscFlags = desc->misc_flags,
      };
      ID3D11Texture3D *texture = NULL;

      hr = device->lpVtbl->CreateTexture3D(device, &d, NULL, &texture);
      if (FAILED(hr) || texture == NULL)
         STW_DXINTEROP_STAGING_FAIL(
            STW_DXINTEROP_REASON_STAGING_CREATE,
            "ID3D11Device::CreateTexture3D(staging %ux%ux%u fmt=%u mip=%u "
            "cpu=0x%X) failed (hr=0x%08lx)",
            desc->width, desc->height, desc->depth, desc->format,
            desc->mip_levels, desc->cpu_access_flags, (unsigned long)hr);

      if (read)
         staging->read.texture3d11 = texture;
      else
         staging->write.texture3d11 = texture;
      break;
   }
   case STW_DXINTEROP_STAGING_NONE:
      STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_CREATE,
                                 "staging resource=%p has no dimension",
                                 (void *)staging);
   }

   return true;
}

/* 建一份 D3D10 的暂存资源。字段与 D3D11 同名，d3d10.h 的枚举取值相同。 */
static bool
stw_dxinterop_staging_create_d3d10(
   struct stw_dxinterop_staging_device *state,
   struct stw_dxinterop_staging *staging,
   const struct stw_dxinterop_staging_desc *desc, bool read,
   enum stw_dxinterop_reason *reason, char *detail, size_t size)
{
   ID3D10Device *device = state->device10;
   HRESULT hr = S_OK;

   switch (desc->kind) {
   case STW_DXINTEROP_STAGING_BUFFER: {
      const D3D10_BUFFER_DESC d = {
         .ByteWidth = desc->width,
         .Usage = (D3D10_USAGE)desc->usage,
         .BindFlags = desc->bind_flags,
         .CPUAccessFlags = desc->cpu_access_flags,
         .MiscFlags = desc->misc_flags,
      };
      ID3D10Buffer *buffer = NULL;

      hr = device->lpVtbl->CreateBuffer(device, &d, NULL, &buffer);
      if (FAILED(hr) || buffer == NULL)
         STW_DXINTEROP_STAGING_FAIL(
            STW_DXINTEROP_REASON_STAGING_CREATE,
            "ID3D10Device::CreateBuffer(staging ByteWidth=%u cpu=0x%X) failed "
            "(hr=0x%08lx)",
            desc->width, desc->cpu_access_flags, (unsigned long)hr);

      if (read)
         staging->read.buffer10 = buffer;
      else
         staging->write.buffer10 = buffer;
      break;
   }
   case STW_DXINTEROP_STAGING_TEXTURE1D: {
      const D3D10_TEXTURE1D_DESC d = {
         .Width = desc->width,
         .MipLevels = desc->mip_levels,
         .ArraySize = desc->array_size,
         .Format = (DXGI_FORMAT)desc->format,
         .Usage = (D3D10_USAGE)desc->usage,
         .BindFlags = desc->bind_flags,
         .CPUAccessFlags = desc->cpu_access_flags,
         .MiscFlags = desc->misc_flags,
      };
      ID3D10Texture1D *texture = NULL;

      hr = device->lpVtbl->CreateTexture1D(device, &d, NULL, &texture);
      if (FAILED(hr) || texture == NULL)
         STW_DXINTEROP_STAGING_FAIL(
            STW_DXINTEROP_REASON_STAGING_CREATE,
            "ID3D10Device::CreateTexture1D(staging %ux%u fmt=%u mip=%u "
            "array=%u cpu=0x%X) failed (hr=0x%08lx)",
            desc->width, desc->height, desc->format, desc->mip_levels,
            desc->array_size, desc->cpu_access_flags, (unsigned long)hr);

      if (read)
         staging->read.texture1d10 = texture;
      else
         staging->write.texture1d10 = texture;
      break;
   }
   case STW_DXINTEROP_STAGING_TEXTURE3D: {
      const D3D10_TEXTURE3D_DESC d = {
         .Width = desc->width,
         .Height = desc->height,
         .Depth = desc->depth,
         .MipLevels = desc->mip_levels,
         .Format = (DXGI_FORMAT)desc->format,
         .Usage = (D3D10_USAGE)desc->usage,
         .BindFlags = desc->bind_flags,
         .CPUAccessFlags = desc->cpu_access_flags,
         .MiscFlags = desc->misc_flags,
      };
      ID3D10Texture3D *texture = NULL;

      hr = device->lpVtbl->CreateTexture3D(device, &d, NULL, &texture);
      if (FAILED(hr) || texture == NULL)
         STW_DXINTEROP_STAGING_FAIL(
            STW_DXINTEROP_REASON_STAGING_CREATE,
            "ID3D10Device::CreateTexture3D(staging %ux%ux%u fmt=%u mip=%u "
            "cpu=0x%X) failed (hr=0x%08lx)",
            desc->width, desc->height, desc->depth, desc->format,
            desc->mip_levels, desc->cpu_access_flags, (unsigned long)hr);

      if (read)
         staging->read.texture3d10 = texture;
      else
         staging->write.texture3d10 = texture;
      break;
   }
   case STW_DXINTEROP_STAGING_NONE:
      STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_CREATE,
                                 "staging resource=%p has no dimension",
                                 (void *)staging);
   }

   return true;
}

/* 一份资源的第 level 级的宽、高与深。一维纹理的行数为 1；三维纹理的深度随级
 * 减半，最小为 1。 */
static void
stw_dxinterop_staging_extent(const struct stw_dxinterop_staging *staging,
                             unsigned level, unsigned *width, unsigned *height,
                             unsigned *depth)
{
   *width = MAX2(staging->width >> level, 1);
   if (staging->kind == STW_DXINTEROP_STAGING_TEXTURE3D) {
      *height = MAX2(staging->height >> level, 1);
      *depth = MAX2(staging->depth >> level, 1);
   } else {
      *height = 1;
      *depth = 1;
   }
}

/* 把 D3D 一侧读出的一块数据写进 GL 存储。缓冲一次写完整份；纹理按子资源写，
 * 一维纹理数组的层号进 box.z，三维纹理的整级进 box.depth。 */
static bool
stw_dxinterop_staging_upload(struct pipe_context *pipe,
                             struct pipe_resource *gl,
                             const struct stw_dxinterop_staging *staging,
                             unsigned level, unsigned slice, const void *data,
                             unsigned row_pitch, unsigned slice_pitch,
                             enum stw_dxinterop_reason *reason, char *detail,
                             size_t size)
{
   unsigned width, height, depth;

   if (staging->kind == STW_DXINTEROP_STAGING_BUFFER) {
      if (pipe->buffer_subdata == NULL)
         STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_GL,
                                    "the GL driver has no buffer_subdata "
                                    "(level=%u size=%u)",
                                    level, staging->width);
      pipe->buffer_subdata(pipe, gl, PIPE_MAP_WRITE, 0, staging->width, data);
      return true;
   }

   if (pipe->texture_subdata == NULL)
      STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_GL,
                                 "the GL driver has no texture_subdata "
                                 "(level=%u slice=%u)", level, slice);

   stw_dxinterop_staging_extent(staging, level, &width, &height, &depth);

   {
      const struct pipe_box box = {
         .x = 0,
         .y = 0,
         .z = staging->kind == STW_DXINTEROP_STAGING_TEXTURE1D ? (int)slice : 0,
         .width = (int)width,
         .height = (int)height,
         .depth = (int)depth,
      };

      pipe->texture_subdata(pipe, gl, level, PIPE_MAP_WRITE, &box, data,
                            row_pitch, depth > 1 ? slice_pitch : 0);
   }

   return true;
}

/* 从 GL 存储读出一块数据，交给调用方写进 D3D 的暂存资源。缓冲整份读；纹理按
 * 子资源读，行字节按格式算，调用方给的层距与传输的层距可以不同。 */
static bool
stw_dxinterop_staging_download(struct pipe_context *pipe,
                               struct pipe_resource *gl,
                               const struct stw_dxinterop_staging *staging,
                               unsigned level, unsigned slice, void *data,
                               unsigned row_pitch, unsigned slice_pitch,
                               enum stw_dxinterop_reason *reason, char *detail,
                               size_t size)
{
   if (staging->kind == STW_DXINTEROP_STAGING_BUFFER) {
      const struct pipe_box box = {
         .width = (int)staging->width,
         .height = 1,
         .depth = 1,
      };
      struct pipe_transfer *transfer = NULL;
      void *src;

      if (pipe->buffer_map == NULL || pipe->buffer_unmap == NULL)
         STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_GL,
                                    "the GL driver has no buffer_map "
                                    "(size=%u)", staging->width);

      src = pipe->buffer_map(pipe, gl, 0, PIPE_MAP_READ, &box, &transfer);
      if (src == NULL)
         STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_GL,
                                    "pipe_context::buffer_map returned NULL "
                                    "(resource=%p size=%u)",
                                    (void *)gl, staging->width);

      memcpy(data, src, staging->width);
      pipe->buffer_unmap(pipe, transfer);
      return true;
   }

   {
      unsigned width, height, depth;
      const unsigned row_bytes =
         util_format_get_stride(staging->format,
                                MAX2(staging->width >> level, 1));
      struct pipe_box region = {
         .x = 0,
         .y = 0,
         .z = staging->kind == STW_DXINTEROP_STAGING_TEXTURE1D ? (int)slice : 0,
         .width = 0,
         .height = 0,
         .depth = 0,
      };
      struct pipe_transfer *transfer = NULL;
      void *src;
      uintptr_t src_slice;

      if (pipe->texture_map == NULL || pipe->texture_unmap == NULL)
         STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_GL,
                                    "the GL driver has no texture_map "
                                    "(level=%u slice=%u)", level, slice);

      stw_dxinterop_staging_extent(staging, level, &width, &height, &depth);
      region.width = (int)width;
      region.height = (int)height;
      region.depth = (int)depth;

      src = pipe->texture_map(pipe, gl, level, PIPE_MAP_READ, &region,
                              &transfer);
      if (src == NULL)
         STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_GL,
                                    "pipe_context::texture_map returned NULL "
                                    "(resource=%p level=%u slice=%u)",
                                    (void *)gl, level, slice);

      src_slice = transfer->layer_stride != 0
                     ? transfer->layer_stride
                     : (uintptr_t)transfer->stride * height;

      for (unsigned z = 0; z < depth; z++) {
         for (unsigned y = 0; y < height; y++) {
            memcpy((char *)data + (uintptr_t)z * slice_pitch +
                      (uintptr_t)y * row_pitch,
                   (const char *)src + (uintptr_t)z * src_slice +
                      (uintptr_t)y * transfer->stride,
                   row_bytes);
         }
      }

      pipe->texture_unmap(pipe, transfer);
   }

   return true;
}

/* 等 GL 一侧此前的命令做完。GL 存储没有配自己的栅栏，读回与整份换掉之前都要
 * 先在 CPU 上等 pipe 栅栏完成，否则读到的是还没执行的写入。 */
static bool
stw_dxinterop_staging_wait_gl(struct gl_context *gl,
                              enum stw_dxinterop_reason *reason, char *detail,
                              size_t size)
{
   struct st_context *st = gl->st;
   struct pipe_context *pipe = st->pipe;
   struct pipe_screen *screen = pipe->screen;
   struct pipe_fence_handle *fence = NULL;

   if (pipe->flush == NULL || screen->fence_finish == NULL)
      STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_GL,
                                 "the GL driver has no flush or fence_finish "
                                 "(screen=%s)", screen->get_name(screen));

   st_flush_bitmap_cache(st);
   pipe->flush(pipe, &fence, 0);
   if (fence == NULL)
      STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_GL,
                                 "the GL driver returned no fence from flush "
                                 "(screen=%s)", screen->get_name(screen));

   if (!screen->fence_finish(screen, pipe, fence, OS_TIMEOUT_INFINITE)) {
      screen->fence_reference(screen, &fence, NULL);
      STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_GL,
                                 "the GL fence did not complete (screen=%s)",
                                 screen->get_name(screen));
   }

   screen->fence_reference(screen, &fence, NULL);
   return true;
}

/* 锁定方向的一次搬运：原资源复制到读暂存，Map 读出后写进 GL 存储。 */
static bool
stw_dxinterop_staging_to_gl_d3d11(
   struct stw_dxinterop_staging_device *state,
   struct stw_dxinterop_staging *staging, struct pipe_context *pipe,
   struct pipe_resource *gl, enum stw_dxinterop_reason *reason, char *detail,
   size_t size)
{
   ID3D11DeviceContext *context = state->context11;
   ID3D11Resource *src = NULL;
   ID3D11Resource *dst = NULL;

   switch (staging->kind) {
   case STW_DXINTEROP_STAGING_BUFFER:
      if (!staging->read_created) {
         if (!stw_dxinterop_staging_create_d3d11(state, staging,
                                                 &staging->read_desc, true,
                                                 reason, detail, size))
            return false;
         staging->read_created = true;
      }
      src = (ID3D11Resource *)staging->src.buffer11;
      dst = (ID3D11Resource *)staging->read.buffer11;
      break;
   case STW_DXINTEROP_STAGING_TEXTURE1D:
      if (!staging->read_created) {
         if (!stw_dxinterop_staging_create_d3d11(state, staging,
                                                 &staging->read_desc, true,
                                                 reason, detail, size))
            return false;
         staging->read_created = true;
      }
      src = (ID3D11Resource *)staging->src.texture1d11;
      dst = (ID3D11Resource *)staging->read.texture1d11;
      break;
   case STW_DXINTEROP_STAGING_TEXTURE3D:
      if (!staging->read_created) {
         if (!stw_dxinterop_staging_create_d3d11(state, staging,
                                                 &staging->read_desc, true,
                                                 reason, detail, size))
            return false;
         staging->read_created = true;
      }
      src = (ID3D11Resource *)staging->src.texture3d11;
      dst = (ID3D11Resource *)staging->read.texture3d11;
      break;
   case STW_DXINTEROP_STAGING_NONE:
      STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_D3D,
                                 "staging resource=%p has no dimension",
                                 (void *)staging);
   }

   stw_dxinterop_staging_enter(state);
   context->lpVtbl->CopyResource(context, dst, src);
   stw_dxinterop_staging_leave(state);

   for (unsigned sub = 0; sub < staging->read_desc.mip_levels *
                                    staging->read_desc.array_size;
        sub++) {
      const unsigned level = sub % staging->read_desc.mip_levels;
      const unsigned slice = sub / staging->read_desc.mip_levels;
      D3D11_MAPPED_SUBRESOURCE mapped;
      HRESULT hr;
      bool ok;

      memset(&mapped, 0, sizeof(mapped));
      stw_dxinterop_staging_enter(state);
      hr = context->lpVtbl->Map(context, dst, sub, D3D11_MAP_READ, 0, &mapped);
      stw_dxinterop_staging_leave(state);
      if (FAILED(hr))
         STW_DXINTEROP_STAGING_FAIL(
            STW_DXINTEROP_REASON_STAGING_D3D,
            "ID3D11DeviceContext::Map(resource=%p subresource=%u "
            "D3D11_MAP_READ) failed (hr=0x%08lx)",
            (void *)dst, sub, (unsigned long)hr);

      ok = stw_dxinterop_staging_upload(pipe, gl, staging, level, slice,
                                        mapped.pData, mapped.RowPitch,
                                        mapped.DepthPitch, reason, detail,
                                        size);

      stw_dxinterop_staging_enter(state);
      context->lpVtbl->Unmap(context, dst, sub);
      stw_dxinterop_staging_leave(state);

      if (!ok)
         return false;
   }

   return true;
}

/* 解锁方向的一次搬运：从 GL 存储读出，写进写暂存，再复制回原资源。 */
static bool
stw_dxinterop_staging_from_gl_d3d11(
   struct stw_dxinterop_staging_device *state,
   struct stw_dxinterop_staging *staging, struct pipe_context *pipe,
   struct pipe_resource *gl, enum stw_dxinterop_reason *reason, char *detail,
   size_t size)
{
   ID3D11DeviceContext *context = state->context11;
   ID3D11Resource *src = NULL;
   ID3D11Resource *dst = NULL;

   switch (staging->kind) {
   case STW_DXINTEROP_STAGING_BUFFER:
      if (!staging->write_created) {
         if (!stw_dxinterop_staging_create_d3d11(state, staging,
                                                 &staging->write_desc, false,
                                                 reason, detail, size))
            return false;
         staging->write_created = true;
      }
      src = (ID3D11Resource *)staging->src.buffer11;
      dst = (ID3D11Resource *)staging->write.buffer11;
      break;
   case STW_DXINTEROP_STAGING_TEXTURE1D:
      if (!staging->write_created) {
         if (!stw_dxinterop_staging_create_d3d11(state, staging,
                                                 &staging->write_desc, false,
                                                 reason, detail, size))
            return false;
         staging->write_created = true;
      }
      src = (ID3D11Resource *)staging->src.texture1d11;
      dst = (ID3D11Resource *)staging->write.texture1d11;
      break;
   case STW_DXINTEROP_STAGING_TEXTURE3D:
      if (!staging->write_created) {
         if (!stw_dxinterop_staging_create_d3d11(state, staging,
                                                 &staging->write_desc, false,
                                                 reason, detail, size))
            return false;
         staging->write_created = true;
      }
      src = (ID3D11Resource *)staging->src.texture3d11;
      dst = (ID3D11Resource *)staging->write.texture3d11;
      break;
   case STW_DXINTEROP_STAGING_NONE:
      STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_D3D,
                                 "staging resource=%p has no dimension",
                                 (void *)staging);
   }

   for (unsigned sub = 0; sub < staging->write_desc.mip_levels *
                                    staging->write_desc.array_size;
        sub++) {
      const unsigned level = sub % staging->write_desc.mip_levels;
      const unsigned slice = sub / staging->write_desc.mip_levels;
      D3D11_MAPPED_SUBRESOURCE mapped;
      HRESULT hr;
      bool ok;

      memset(&mapped, 0, sizeof(mapped));
      stw_dxinterop_staging_enter(state);
      hr = context->lpVtbl->Map(context, dst, sub, D3D11_MAP_WRITE, 0, &mapped);
      stw_dxinterop_staging_leave(state);
      if (FAILED(hr))
         STW_DXINTEROP_STAGING_FAIL(
            STW_DXINTEROP_REASON_STAGING_D3D,
            "ID3D11DeviceContext::Map(resource=%p subresource=%u "
            "D3D11_MAP_WRITE) failed (hr=0x%08lx)",
            (void *)dst, sub, (unsigned long)hr);

      ok = stw_dxinterop_staging_download(pipe, gl, staging, level, slice,
                                          mapped.pData, mapped.RowPitch,
                                          mapped.DepthPitch, reason, detail,
                                          size);

      stw_dxinterop_staging_enter(state);
      context->lpVtbl->Unmap(context, dst, sub);
      stw_dxinterop_staging_leave(state);

      if (!ok)
         return false;
   }

   stw_dxinterop_staging_enter(state);
   context->lpVtbl->CopyResource(context, src, dst);
   stw_dxinterop_staging_leave(state);

   return true;
}

/* D3D11 一侧的两个方向由同一个函数分派。 */
static bool
stw_dxinterop_staging_run_d3d11(
   struct stw_dxinterop_staging_device *state,
   struct stw_dxinterop_staging *staging, struct pipe_context *pipe,
   struct pipe_resource *gl, bool to_gl, enum stw_dxinterop_reason *reason,
   char *detail, size_t size)
{
   if (to_gl)
      return stw_dxinterop_staging_to_gl_d3d11(state, staging, pipe, gl, reason,
                                               detail, size);
   return stw_dxinterop_staging_from_gl_d3d11(state, staging, pipe, gl, reason,
                                              detail, size);
}

/* 锁定方向：D3D10 的 Map/Unmap 在资源接口上，不在设备上。ID3D10Buffer::Map 与
 * ID3D10Texture1D::Map 只回一个 void *（没有行距），三维纹理回
 * D3D10_MAPPED_TEXTURE3D。D3D10_MAPPED_TEXTURE2D 只用于 ID3D10Texture2D，暂存
 * 路线用不到。 */
static bool
stw_dxinterop_staging_to_gl_d3d10(
   struct stw_dxinterop_staging_device *state,
   struct stw_dxinterop_staging *staging, struct pipe_context *pipe,
   struct pipe_resource *gl, enum stw_dxinterop_reason *reason, char *detail,
   size_t size)
{
   ID3D10Device *device = state->device10;

   switch (staging->kind) {
   case STW_DXINTEROP_STAGING_BUFFER: {
      if (!staging->read_created) {
         if (!stw_dxinterop_staging_create_d3d10(state, staging,
                                                 &staging->read_desc, true,
                                                 reason, detail, size))
            return false;
         staging->read_created = true;
      }

      stw_dxinterop_staging_enter(state);
      device->lpVtbl->CopyResource(device,
                                   (ID3D10Resource *)staging->read.buffer10,
                                   (ID3D10Resource *)staging->src.buffer10);
      stw_dxinterop_staging_leave(state);

      {
         void *data = NULL;
         HRESULT hr;
         bool ok;

         stw_dxinterop_staging_enter(state);
         hr = staging->read.buffer10->lpVtbl->Map(staging->read.buffer10,
                                                  D3D10_MAP_READ, 0, &data);
         stw_dxinterop_staging_leave(state);
         if (FAILED(hr) || data == NULL)
            STW_DXINTEROP_STAGING_FAIL(
               STW_DXINTEROP_REASON_STAGING_D3D,
               "ID3D10Buffer::Map(staging resource=%p D3D10_MAP_READ) failed "
               "(hr=0x%08lx)",
               (void *)staging->read.buffer10, (unsigned long)hr);

         ok = stw_dxinterop_staging_upload(pipe, gl, staging, 0, 0, data,
                                           staging->width, staging->width,
                                           reason, detail, size);
         stw_dxinterop_staging_enter(state);
         staging->read.buffer10->lpVtbl->Unmap(staging->read.buffer10);
         stw_dxinterop_staging_leave(state);
         return ok;
      }
   }
   case STW_DXINTEROP_STAGING_TEXTURE1D: {
      if (!staging->read_created) {
         if (!stw_dxinterop_staging_create_d3d10(state, staging,
                                                 &staging->read_desc, true,
                                                 reason, detail, size))
            return false;
         staging->read_created = true;
      }

      stw_dxinterop_staging_enter(state);
      device->lpVtbl->CopyResource(
         device, (ID3D10Resource *)staging->read.texture1d10,
         (ID3D10Resource *)staging->src.texture1d10);
      stw_dxinterop_staging_leave(state);

      for (unsigned sub = 0;
           sub < staging->read_desc.mip_levels * staging->read_desc.array_size;
           sub++) {
         const unsigned level = sub % staging->read_desc.mip_levels;
         const unsigned slice = sub / staging->read_desc.mip_levels;
         const unsigned width = MAX2(staging->width >> level, 1);
         void *data = NULL;
         HRESULT hr;
         bool ok;

         stw_dxinterop_staging_enter(state);
         hr = staging->read.texture1d10->lpVtbl->Map(
            staging->read.texture1d10, sub, D3D10_MAP_READ, 0, &data);
         stw_dxinterop_staging_leave(state);
         if (FAILED(hr) || data == NULL)
            STW_DXINTEROP_STAGING_FAIL(
               STW_DXINTEROP_REASON_STAGING_D3D,
               "ID3D10Texture1D::Map(staging resource=%p subresource=%u "
               "D3D10_MAP_READ) failed (hr=0x%08lx)",
               (void *)staging->read.texture1d10, sub, (unsigned long)hr);

         ok = stw_dxinterop_staging_upload(
            pipe, gl, staging, level, slice, data,
            util_format_get_stride(staging->format, width),
            util_format_get_stride(staging->format, width), reason, detail,
            size);
         stw_dxinterop_staging_enter(state);
         staging->read.texture1d10->lpVtbl->Unmap(staging->read.texture1d10,
                                                  sub);
         stw_dxinterop_staging_leave(state);
         if (!ok)
            return false;
      }

      return true;
   }
   case STW_DXINTEROP_STAGING_TEXTURE3D: {
      if (!staging->read_created) {
         if (!stw_dxinterop_staging_create_d3d10(state, staging,
                                                 &staging->read_desc, true,
                                                 reason, detail, size))
            return false;
         staging->read_created = true;
      }

      stw_dxinterop_staging_enter(state);
      device->lpVtbl->CopyResource(
         device, (ID3D10Resource *)staging->read.texture3d10,
         (ID3D10Resource *)staging->src.texture3d10);
      stw_dxinterop_staging_leave(state);

      for (unsigned level = 0; level < staging->read_desc.mip_levels; level++) {
         D3D10_MAPPED_TEXTURE3D mapped;
         HRESULT hr;
         bool ok;

         memset(&mapped, 0, sizeof(mapped));
         stw_dxinterop_staging_enter(state);
         hr = staging->read.texture3d10->lpVtbl->Map(
            staging->read.texture3d10, level, D3D10_MAP_READ, 0, &mapped);
         stw_dxinterop_staging_leave(state);
         if (FAILED(hr))
            STW_DXINTEROP_STAGING_FAIL(
               STW_DXINTEROP_REASON_STAGING_D3D,
               "ID3D10Texture3D::Map(staging resource=%p level=%u "
               "D3D10_MAP_READ) failed (hr=0x%08lx)",
               (void *)staging->read.texture3d10, level, (unsigned long)hr);

         ok = stw_dxinterop_staging_upload(pipe, gl, staging, level, 0,
                                           mapped.pData, mapped.RowPitch,
                                           mapped.DepthPitch, reason, detail,
                                           size);
         stw_dxinterop_staging_enter(state);
         staging->read.texture3d10->lpVtbl->Unmap(staging->read.texture3d10,
                                                  level);
         stw_dxinterop_staging_leave(state);
         if (!ok)
            return false;
      }

      return true;
   }
   case STW_DXINTEROP_STAGING_NONE:
      break;
   }

   STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_D3D,
                              "staging resource=%p has no dimension",
                              (void *)staging);
}

/* 解锁方向：D3D10 同上，读回后写进写暂存，再复制回原资源。 */
static bool
stw_dxinterop_staging_from_gl_d3d10(
   struct stw_dxinterop_staging_device *state,
   struct stw_dxinterop_staging *staging, struct pipe_context *pipe,
   struct pipe_resource *gl, enum stw_dxinterop_reason *reason, char *detail,
   size_t size)
{
   ID3D10Device *device = state->device10;

   switch (staging->kind) {
   case STW_DXINTEROP_STAGING_BUFFER: {
      if (!staging->write_created) {
         if (!stw_dxinterop_staging_create_d3d10(state, staging,
                                                 &staging->write_desc, false,
                                                 reason, detail, size))
            return false;
         staging->write_created = true;
      }

      {
         void *data = NULL;
         HRESULT hr;
         bool ok;

         stw_dxinterop_staging_enter(state);
         hr = staging->write.buffer10->lpVtbl->Map(
            staging->write.buffer10, D3D10_MAP_WRITE, 0, &data);
         stw_dxinterop_staging_leave(state);
         if (FAILED(hr) || data == NULL)
            STW_DXINTEROP_STAGING_FAIL(
               STW_DXINTEROP_REASON_STAGING_D3D,
               "ID3D10Buffer::Map(staging resource=%p D3D10_MAP_WRITE) failed "
               "(hr=0x%08lx)",
               (void *)staging->write.buffer10, (unsigned long)hr);

         ok = stw_dxinterop_staging_download(pipe, gl, staging, 0, 0, data,
                                             staging->width, staging->width,
                                             reason, detail, size);
         stw_dxinterop_staging_enter(state);
         staging->write.buffer10->lpVtbl->Unmap(staging->write.buffer10);
         stw_dxinterop_staging_leave(state);
         if (!ok)
            return false;
      }

      stw_dxinterop_staging_enter(state);
      device->lpVtbl->CopyResource(device,
                                   (ID3D10Resource *)staging->src.buffer10,
                                   (ID3D10Resource *)staging->write.buffer10);
      stw_dxinterop_staging_leave(state);
      return true;
   }
   case STW_DXINTEROP_STAGING_TEXTURE1D: {
      if (!staging->write_created) {
         if (!stw_dxinterop_staging_create_d3d10(state, staging,
                                                 &staging->write_desc, false,
                                                 reason, detail, size))
            return false;
         staging->write_created = true;
      }

      for (unsigned sub = 0;
           sub < staging->write_desc.mip_levels * staging->write_desc.array_size;
           sub++) {
         const unsigned level = sub % staging->write_desc.mip_levels;
         const unsigned slice = sub / staging->write_desc.mip_levels;
         const unsigned width = MAX2(staging->width >> level, 1);
         const unsigned stride =
            util_format_get_stride(staging->format, width);
         void *data = NULL;
         HRESULT hr;
         bool ok;

         stw_dxinterop_staging_enter(state);
         hr = staging->write.texture1d10->lpVtbl->Map(
            staging->write.texture1d10, sub, D3D10_MAP_WRITE, 0, &data);
         stw_dxinterop_staging_leave(state);
         if (FAILED(hr) || data == NULL)
            STW_DXINTEROP_STAGING_FAIL(
               STW_DXINTEROP_REASON_STAGING_D3D,
               "ID3D10Texture1D::Map(staging resource=%p subresource=%u "
               "D3D10_MAP_WRITE) failed (hr=0x%08lx)",
               (void *)staging->write.texture1d10, sub, (unsigned long)hr);

         ok = stw_dxinterop_staging_download(pipe, gl, staging, level, slice,
                                             data, stride, stride, reason,
                                             detail, size);
         stw_dxinterop_staging_enter(state);
         staging->write.texture1d10->lpVtbl->Unmap(staging->write.texture1d10,
                                                   sub);
         stw_dxinterop_staging_leave(state);
         if (!ok)
            return false;
      }

      stw_dxinterop_staging_enter(state);
      device->lpVtbl->CopyResource(
         device, (ID3D10Resource *)staging->src.texture1d10,
         (ID3D10Resource *)staging->write.texture1d10);
      stw_dxinterop_staging_leave(state);
      return true;
   }
   case STW_DXINTEROP_STAGING_TEXTURE3D: {
      if (!staging->write_created) {
         if (!stw_dxinterop_staging_create_d3d10(state, staging,
                                                 &staging->write_desc, false,
                                                 reason, detail, size))
            return false;
         staging->write_created = true;
      }

      for (unsigned level = 0; level < staging->write_desc.mip_levels; level++) {
         D3D10_MAPPED_TEXTURE3D mapped;
         HRESULT hr;
         bool ok;

         memset(&mapped, 0, sizeof(mapped));
         stw_dxinterop_staging_enter(state);
         hr = staging->write.texture3d10->lpVtbl->Map(
            staging->write.texture3d10, level, D3D10_MAP_WRITE, 0, &mapped);
         stw_dxinterop_staging_leave(state);
         if (FAILED(hr))
            STW_DXINTEROP_STAGING_FAIL(
               STW_DXINTEROP_REASON_STAGING_D3D,
               "ID3D10Texture3D::Map(staging resource=%p level=%u "
               "D3D10_MAP_WRITE) failed (hr=0x%08lx)",
               (void *)staging->write.texture3d10, level, (unsigned long)hr);

         ok = stw_dxinterop_staging_download(pipe, gl, staging, level, 0,
                                             mapped.pData, mapped.RowPitch,
                                             mapped.DepthPitch, reason, detail,
                                             size);
         stw_dxinterop_staging_enter(state);
         staging->write.texture3d10->lpVtbl->Unmap(staging->write.texture3d10,
                                                   level);
         stw_dxinterop_staging_leave(state);
         if (!ok)
            return false;
      }

      stw_dxinterop_staging_enter(state);
      device->lpVtbl->CopyResource(
         device, (ID3D10Resource *)staging->src.texture3d10,
         (ID3D10Resource *)staging->write.texture3d10);
      stw_dxinterop_staging_leave(state);
      return true;
   }
   case STW_DXINTEROP_STAGING_NONE:
      break;
   }

   STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_D3D,
                              "staging resource=%p has no dimension",
                              (void *)staging);
}

static bool
stw_dxinterop_staging_run_d3d10(
   struct stw_dxinterop_staging_device *state,
   struct stw_dxinterop_staging *staging, struct pipe_context *pipe,
   struct pipe_resource *gl, bool to_gl, enum stw_dxinterop_reason *reason,
   char *detail, size_t size)
{
   if (to_gl)
      return stw_dxinterop_staging_to_gl_d3d10(state, staging, pipe, gl, reason,
                                               detail, size);
   return stw_dxinterop_staging_from_gl_d3d10(state, staging, pipe, gl, reason,
                                              detail, size);
}

/* D3D9 的缓冲：Lock 读出或 DISCARD 写回。 */
static bool
stw_dxinterop_staging_d3d9_buffer(struct stw_dxinterop_staging *staging,
                                  struct pipe_context *pipe,
                                  struct pipe_resource *gl, bool to_gl,
                                  enum stw_dxinterop_reason *reason,
                                  char *detail, size_t size)
{
   void *data = NULL;
   const DWORD flags = to_gl ? D3DLOCK_READONLY : D3DLOCK_DISCARD;
   HRESULT hr;
   bool ok;

   if (staging->dx_kind == STW_DXINTEROP_DX_D3D9_INDEX_BUFFER) {
      hr = staging->src.index9->lpVtbl->Lock(staging->src.index9, 0, 0, &data,
                                             flags);
   } else {
      hr = staging->src.vertex9->lpVtbl->Lock(staging->src.vertex9, 0, 0, &data,
                                              flags);
   }
   if (FAILED(hr) || data == NULL)
      STW_DXINTEROP_STAGING_FAIL(
         STW_DXINTEROP_REASON_STAGING_D3D,
         "IDirect3D%sBuffer9::Lock(size=%u flags=0x%lX) failed (hr=0x%08lx)",
         staging->dx_kind == STW_DXINTEROP_DX_D3D9_INDEX_BUFFER ? "Index" : "Vertex",
         staging->width, (unsigned long)flags, (unsigned long)hr);

   if (to_gl) {
      ok = stw_dxinterop_staging_upload(pipe, gl, staging, 0, 0, data,
                                        staging->width, staging->width, reason,
                                        detail, size);
   } else {
      ok = stw_dxinterop_staging_download(pipe, gl, staging, 0, 0, data,
                                          staging->width, staging->width,
                                          reason, detail, size);
   }

   if (staging->dx_kind == STW_DXINTEROP_DX_D3D9_INDEX_BUFFER)
      staging->src.index9->lpVtbl->Unlock(staging->src.index9);
   else
      staging->src.vertex9->lpVtbl->Unlock(staging->src.vertex9);

   return ok;
}

/* D3D9 的体积纹理：逐级 LockBox 读出或写回。写回不带 D3DLOCK_DISCARD：D3D9 的
 * 丢弃位只对动态的缓冲与纹理有定义，体积纹理按普通写回处理。 */
static bool
stw_dxinterop_staging_d3d9_volume(struct stw_dxinterop_staging *staging,
                                  struct pipe_context *pipe,
                                  struct pipe_resource *gl, bool to_gl,
                                  enum stw_dxinterop_reason *reason,
                                  char *detail, size_t size)
{
   const DWORD flags = to_gl ? D3DLOCK_READONLY : 0;

   for (unsigned level = 0; level < staging->mip_levels; level++) {
      const unsigned width = MAX2(staging->width >> level, 1);
      const unsigned height = MAX2(staging->height >> level, 1);
      const unsigned depth = MAX2(staging->depth >> level, 1);
      const D3DBOX box = {
         .Left = 0,
         .Top = 0,
         .Right = width,
         .Bottom = height,
         .Front = 0,
         .Back = depth,
      };
      D3DLOCKED_BOX locked;
      HRESULT hr;
      bool ok;

      memset(&locked, 0, sizeof(locked));
      hr = staging->src.volume9->lpVtbl->LockBox(
         staging->src.volume9, level, &locked, &box, flags);
      if (FAILED(hr) || locked.pBits == NULL)
         STW_DXINTEROP_STAGING_FAIL(
            STW_DXINTEROP_REASON_STAGING_D3D,
            "IDirect3DVolumeTexture9::LockBox(level=%u %ux%ux%u flags=0x%lX) "
            "failed (hr=0x%08lx)",
            level, width, height, depth, (unsigned long)flags,
            (unsigned long)hr);

      if (to_gl) {
         ok = stw_dxinterop_staging_upload(pipe, gl, staging, level, 0,
                                           locked.pBits, locked.RowPitch,
                                           locked.SlicePitch, reason, detail,
                                           size);
      } else {
         ok = stw_dxinterop_staging_download(pipe, gl, staging, level, 0,
                                             locked.pBits, locked.RowPitch,
                                             locked.SlicePitch, reason, detail,
                                             size);
      }

      staging->src.volume9->lpVtbl->UnlockBox(staging->src.volume9, level);

      if (!ok)
         return false;
   }

   return true;
}

static bool
stw_dxinterop_staging_run_d3d9(struct stw_dxinterop_staging *staging,
                               struct pipe_context *pipe,
                               struct pipe_resource *gl, bool to_gl,
                               enum stw_dxinterop_reason *reason, char *detail,
                               size_t size)
{
   if (staging->kind == STW_DXINTEROP_STAGING_BUFFER)
      return stw_dxinterop_staging_d3d9_buffer(staging, pipe, gl, to_gl, reason,
                                               detail, size);

   if (staging->kind == STW_DXINTEROP_STAGING_TEXTURE3D)
      return stw_dxinterop_staging_d3d9_volume(staging, pipe, gl, to_gl, reason,
                                               detail, size);

   STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_D3D,
                              "staging resource=%p has no D3D9 form",
                              (void *)staging);
}

/* 一个方向的一次搬运。调用方已持设备的临界区。 */
static bool
stw_dxinterop_staging_run(struct stw_dxinterop_staging_device *state,
                          struct stw_dxinterop_staging *staging, bool to_gl,
                          struct pipe_context *pipe, struct pipe_resource *gl,
                          enum stw_dxinterop_reason *reason, char *detail,
                          size_t size)
{
   switch (staging->api) {
   case STW_DXINTEROP_API_D3D11:
      return stw_dxinterop_staging_run_d3d11(state, staging, pipe, gl, to_gl,
                                             reason, detail, size);
   case STW_DXINTEROP_API_D3D10:
      return stw_dxinterop_staging_run_d3d10(state, staging, pipe, gl, to_gl,
                                             reason, detail, size);
   case STW_DXINTEROP_API_D3D9EX:
      return stw_dxinterop_staging_run_d3d9(staging, pipe, gl, to_gl, reason,
                                            detail, size);
   case STW_DXINTEROP_API_NONE:
      break;
   }

   STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_D3D,
                              "staging resource=%p api=%s cannot move data",
                              (void *)staging,
                              stw_dxinterop_api_name(staging->api));
}

/* 两个方向共用的外壳：先等 GL 完成，再按方向搬运。锁定方向要等 GL 写完上一轮
 * 的内容才能整份换掉 GL 存储；解锁方向要等 GL 的写入完成才能在 CPU 上读回。 */
static bool
stw_dxinterop_staging_move(struct stw_dxinterop_device *device,
                           struct stw_dxinterop_staging *staging,
                           struct gl_context *gl,
                           struct pipe_resource *gl_storage, bool to_gl,
                           enum stw_dxinterop_reason *reason, char *detail,
                           size_t size)
{
   struct stw_dxinterop_staging_device *state;
   struct st_context *st = gl->st;
   struct pipe_context *pipe = st->pipe;
   bool ok;

   if (!stw_dxinterop_staging_wait_gl(gl, reason, detail, size))
      return false;

   if (!stw_dxinterop_staging_device_get(device, &state, reason, detail, size))
      return false;

   EnterCriticalSection(&state->mutex);
   if (!stw_dxinterop_staging_ensure(state, reason, detail, size)) {
      LeaveCriticalSection(&state->mutex);
      return false;
   }

   ok = stw_dxinterop_staging_run(state, staging, to_gl, pipe, gl_storage,
                                  reason, detail, size);
   LeaveCriticalSection(&state->mutex);
   return ok;
}

bool
stw_dxinterop_staging_to_gl(struct stw_dxinterop_device *device,
                            struct stw_dxinterop_staging *staging,
                            struct gl_context *gl,
                            struct pipe_resource *gl_storage,
                            enum stw_dxinterop_reason *reason, char *detail,
                            size_t size)
{
   return stw_dxinterop_staging_move(device, staging, gl, gl_storage, true,
                                     reason, detail, size);
}

bool
stw_dxinterop_staging_from_gl(struct stw_dxinterop_device *device,
                              struct stw_dxinterop_staging *staging,
                              struct gl_context *gl,
                              struct pipe_resource *gl_storage,
                              enum stw_dxinterop_reason *reason, char *detail,
                              size_t size)
{
   return stw_dxinterop_staging_move(device, staging, gl, gl_storage, false,
                                     reason, detail, size);
}

bool
stw_dxinterop_staging_create(struct stw_dxinterop_device *device,
                             IUnknown *resource,
                             const struct stw_dxinterop_desc *desc,
                             const struct stw_dxinterop_staging_plan *plan,
                             struct stw_dxinterop_staging **out,
                             enum stw_dxinterop_reason *reason, char *detail,
                             size_t size)
{
   struct stw_dxinterop_staging_device *state;
   struct stw_dxinterop_staging *staging;
   HRESULT hr = E_FAIL;
   const char *what = NULL;
   bool ok;

   *out = NULL;

   if (!stw_dxinterop_staging_device_get(device, &state, reason, detail, size))
      return false;

   /* 立即上下文与多线程接口在注册时取一次。取不到属于注册失败，锁定与解锁时
    * 不再建表，也就没有这一项失败。 */
   EnterCriticalSection(&state->mutex);
   ok = stw_dxinterop_staging_ensure(state, reason, detail, size);
   LeaveCriticalSection(&state->mutex);
   if (!ok)
      return false;

   staging = calloc(1, sizeof(*staging));
   if (staging == NULL)
      STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_CREATE,
                                 "allocate %zu bytes for resource=%p",
                                 sizeof(*staging), (void *)resource);

   staging->api = desc->api;
   staging->kind = plan->kind;
   staging->dx_kind = desc->kind;
   staging->format = (enum pipe_format)plan->format;
   staging->dx_format = plan->dx_format;
   staging->width = plan->width;
   staging->height = plan->height;
   staging->depth = plan->depth;
   staging->array_size = plan->array_size;
   staging->mip_levels = plan->mip_levels;
   staging->lock9 = plan->lock9;
   staging->read_desc = plan->read;
   staging->write_desc = plan->write;

   /* 原资源取一份引用，注销时放掉。按资源类型取对应的接口，之后的所有调用都
    * 走它。 */
   switch (desc->kind) {
   case STW_DXINTEROP_DX_D3D11_BUFFER:
      hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D11Buffer,
                                            (void **)&staging->src.buffer11);
      what = "QueryInterface(ID3D11Buffer)";
      break;
   case STW_DXINTEROP_DX_D3D11_TEXTURE1D:
      hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D11Texture1D,
                                            (void **)&staging->src.texture1d11);
      what = "QueryInterface(ID3D11Texture1D)";
      break;
   case STW_DXINTEROP_DX_D3D11_TEXTURE3D:
      hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D11Texture3D,
                                            (void **)&staging->src.texture3d11);
      what = "QueryInterface(ID3D11Texture3D)";
      break;
   case STW_DXINTEROP_DX_D3D10_BUFFER:
      hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D10Buffer,
                                            (void **)&staging->src.buffer10);
      what = "QueryInterface(ID3D10Buffer)";
      break;
   case STW_DXINTEROP_DX_D3D10_TEXTURE1D:
      hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D10Texture1D,
                                            (void **)&staging->src.texture1d10);
      what = "QueryInterface(ID3D10Texture1D)";
      break;
   case STW_DXINTEROP_DX_D3D10_TEXTURE3D:
      hr = resource->lpVtbl->QueryInterface(resource, &IID_ID3D10Texture3D,
                                            (void **)&staging->src.texture3d10);
      what = "QueryInterface(ID3D10Texture3D)";
      break;
   case STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER:
      hr = resource->lpVtbl->QueryInterface(resource,
                                            &IID_IDirect3DVertexBuffer9,
                                            (void **)&staging->src.vertex9);
      what = "QueryInterface(IDirect3DVertexBuffer9)";
      break;
   case STW_DXINTEROP_DX_D3D9_INDEX_BUFFER:
      hr = resource->lpVtbl->QueryInterface(resource, &IID_IDirect3DIndexBuffer9,
                                            (void **)&staging->src.index9);
      what = "QueryInterface(IDirect3DIndexBuffer9)";
      break;
   case STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE:
      hr = resource->lpVtbl->QueryInterface(resource,
                                            &IID_IDirect3DVolumeTexture9,
                                            (void **)&staging->src.volume9);
      what = "QueryInterface(IDirect3DVolumeTexture9)";
      break;
   default:
      free(staging);
      STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_D3D,
                                 "resource=%p kind=%s has no staging interface",
                                 (void *)resource,
                                 stw_dxinterop_dx_kind_name(desc->kind));
   }

   if (FAILED(hr) || stw_dxinterop_staging_src_unknown(staging) == NULL) {
      free(staging);
      STW_DXINTEROP_STAGING_FAIL(STW_DXINTEROP_REASON_STAGING_D3D,
                                 "resource=%p %s failed (hr=0x%08lx)",
                                 (void *)resource, what, (unsigned long)hr);
   }

   /* 每台设备第一次走暂存路线时写一行：这条路线的每一次锁定与解锁都在 CPU 上
    * 搬整份资源，日志里给出大小，便于判断开销。 */
   EnterCriticalSection(&state->mutex);
   if (!state->logged) {
      state->logged = true;
      mesa_logi("device %p path=staging resource=%p %ux%ux%u fmt=%u mip=%u "
                "array=%u bytes=%llu: every lock and unlock moves the resource "
                "between the GL storage and the D3D resource through CPU "
                "staging memory",
                (void *)device, (void *)resource, staging->width,
                staging->height,
                staging->kind == STW_DXINTEROP_STAGING_TEXTURE3D
                   ? staging->depth
                   : staging->array_size,
                staging->dx_format, staging->mip_levels, staging->array_size,
                stw_dxinterop_staging_bytes(staging));
   }
   LeaveCriticalSection(&state->mutex);

   *out = staging;
   return true;
}

/* 读一份或写一份暂存资源的 IUnknown 接口，注销时 Release。暂存资源按 api 与
 * kind 只建其中一个成员，三个成员在同一个 union 里。 */
static IUnknown *
stw_dxinterop_staging_stage_unknown(const struct stw_dxinterop_staging *staging,
                                    bool read)
{
   switch (staging->api) {
   case STW_DXINTEROP_API_D3D11:
      switch (staging->kind) {
      case STW_DXINTEROP_STAGING_BUFFER:
         return (IUnknown *)(read ? staging->read.buffer11
                                  : staging->write.buffer11);
      case STW_DXINTEROP_STAGING_TEXTURE1D:
         return (IUnknown *)(read ? staging->read.texture1d11
                                  : staging->write.texture1d11);
      case STW_DXINTEROP_STAGING_TEXTURE3D:
         return (IUnknown *)(read ? staging->read.texture3d11
                                  : staging->write.texture3d11);
      default:
         return NULL;
      }
   case STW_DXINTEROP_API_D3D10:
      switch (staging->kind) {
      case STW_DXINTEROP_STAGING_BUFFER:
         return (IUnknown *)(read ? staging->read.buffer10
                                  : staging->write.buffer10);
      case STW_DXINTEROP_STAGING_TEXTURE1D:
         return (IUnknown *)(read ? staging->read.texture1d10
                                  : staging->write.texture1d10);
      case STW_DXINTEROP_STAGING_TEXTURE3D:
         return (IUnknown *)(read ? staging->read.texture3d10
                                  : staging->write.texture3d10);
      default:
         return NULL;
      }
   case STW_DXINTEROP_API_D3D9EX:
      /* D3D9 直接锁原资源，没有暂存资源。 */
      return NULL;
   case STW_DXINTEROP_API_NONE:
      break;
   }

   return NULL;
}

void
stw_dxinterop_staging_destroy(struct stw_dxinterop_staging *staging)
{
   IUnknown *unknown;

   if (staging == NULL)
      return;

   /* 三个 union 各只建了一个成员，按 api 与 kind 取它，不能按成员逐个 Release：
    * union 的地址相同，逐个 Release 会把同一个指针放多次。 */
   unknown = stw_dxinterop_staging_src_unknown(staging);
   if (unknown != NULL)
      unknown->lpVtbl->Release(unknown);

   unknown = stw_dxinterop_staging_stage_unknown(staging, true);
   if (unknown != NULL)
      unknown->lpVtbl->Release(unknown);

   unknown = stw_dxinterop_staging_stage_unknown(staging, false);
   if (unknown != NULL)
      unknown->lpVtbl->Release(unknown);

   free(staging);
}

void
stw_dxinterop_staging_forget(struct stw_dxinterop_device *device)
{
   struct stw_dxinterop_staging_device **link, *state;

   stw_dxinterop_lock();
   for (link = &stw_dxinterop_staging_devices; *link; link = &(*link)->next) {
      if ((*link)->device == device)
         break;
   }
   state = *link;
   if (state != NULL)
      *link = state->next;
   stw_dxinterop_unlock();

   if (state == NULL)
      return;

   /* 暂存资源挂在对象上，注销时已经放掉；这里只放本模块自己的上下文与多线程
    * 接口。应用未解锁就关设备按规范属未定义行为，前端仍把引用放干净。 */
   if (state->multithread11 != NULL)
      state->multithread11->lpVtbl->Release(state->multithread11);
   if (state->multithread10 != NULL)
      state->multithread10->lpVtbl->Release(state->multithread10);
   if (state->context11 != NULL)
      state->context11->lpVtbl->Release(state->context11);

   DeleteCriticalSection(&state->mutex);
   free(state);
}
