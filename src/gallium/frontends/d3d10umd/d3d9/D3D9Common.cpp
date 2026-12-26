/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026 Ake Rehnman
 */
/*
 * 源自 ref/virtio-win-mesa（mesa 26.1.0 分叉）同名文件；中文注释是本项目的。
 * D3D9 前端的公共日志接法与本进程的线程记录。
 * 日志接本项目 Debug.h（Tracef 走详细开关与关键行，Warnf /
 * WarnOncef 走详细行加关键行警告；调试开关经 util 的 debug_get_bool_option）。
 * 平台垫片的转发名删掉，调用点直接用 DebugPrintf /
 * DebugPrintfV / debug_get_bool_option。
 * 文档：D9
 */
#include "D3D9Private.h"

void
D3D9PipeThreadLog(D3D9Device *device, const char *entry)
{
   static int enabled = -1;

   if (enabled < 0)
      enabled = debug_get_bool_option("RK_UMD_THREADLOG", false) ? 1 : 0;
   if (!enabled || !device || !entry)
      return;

   const DWORD tid = GetCurrentThreadId();
   if (device->pipe_thread_id == tid)
      return;

   device->pipe_thread_id = tid;
   ++device->pipe_thread_switches;
   DebugPrintf("d3d9ddi: pipe entry %s runs on thread %lu (%u thread switch(es) "
               "so far; every line is one entry on a different thread than the "
               "previous one)\n",
               entry, (unsigned long)tid, device->pipe_thread_switches);
}

void
D3D9Tracef(const char *format, ...)
{
   char message[512];
   va_list ap;

   /* 两个开关：进程环境变量 D3D10UMD_D3D9_TRACE=1 照关键行写（1 MiB 上限）；
    * 用户态日志的详细开关（RK_UMD_VERBOSE=1 或开关文件，Debug.cpp）打开时
    * 照详细行写（64 MiB 上限）。D3D9 前端的逐入口日志都走本函数，所以详细
    * 开关对 D3D9 进程同样生效。 */
   const bool trace = debug_get_bool_option("D3D10UMD_D3D9_TRACE", false);
   if (!trace && !d3d10umd_log_verbose())
      return;

   va_start(ap, format);
   vsnprintf(message, sizeof(message), format, ap);
   va_end(ap);
   message[sizeof(message) - 1] = '\0';
   if (trace)
      DebugPrintf("d3d9ddi: %s", message);
   else
      DebugPrintfV("d3d9ddi: %s", message);
}

void
D3D9Warnf(const char *format, ...)
{
   char message[512];
   va_list ap;

   va_start(ap, format);
   vsnprintf(message, sizeof(message), format, ap);
   va_end(ap);
   message[sizeof(message) - 1] = '\0';
   DebugPrintfV("d3d9ddi: %s", message);
   DebugPrintf("WARNING: d3d9ddi: %s", message);
}

void
D3D9WarnOncef(volatile LONG *logged, const char *format, ...)
{
   char message[512];
   va_list ap;

   if (InterlockedCompareExchange(logged, 1, 0) != 0)
      return;

   va_start(ap, format);
   vsnprintf(message, sizeof(message), format, ap);
   va_end(ap);
   message[sizeof(message) - 1] = '\0';
   DebugPrintfV("d3d9ddi: %s", message);
   DebugPrintf("WARNING: d3d9ddi: %s", message);
}

D3D9SubResource *
D3D9GetSubResource(HANDLE resource_handle, UINT subresource_index)
{
   if (!resource_handle)
      return NULL;

   D3D9Resource *resource = D3D9CastResource(resource_handle);
   if (subresource_index >= resource->surf_count)
      return NULL;
   return &resource->surfaces[subresource_index];
}

D3D9Resource *
D3D9CastResource(HANDLE resource)
{
   return (D3D9Resource *)resource;
}

D3D9Object *
D3D9CreateObject(D3D9ObjectKind kind, size_t payload_size,
                 const void *payload)
{
   D3D9Object *object = (D3D9Object *)calloc(1, sizeof(*object) +
                                             payload_size);
   if (!object)
      return NULL;

   object->kind = kind;
   object->size = payload_size;
   /* 顶点着色器的变体槽从空开始。空槽的键要写 VS_KEY_EMPTY：0 是合法键
    *（无雾、无 POSITIONT、无裁剪面），calloc 的 0 不能当空槽用。 */
   for (unsigned i = 0; i < d3d10umd_d9state::VS_KEY_SLOTS; ++i)
      object->vs_variant_keys[i] = d3d10umd_d9state::VS_KEY_EMPTY;
   if (payload_size && payload)
      memcpy(object->data, payload, payload_size);
   return object;
}

bool
D3D9CheckConstantRange(UINT reg, UINT count, UINT max_count)
{
   return reg <= max_count && count <= max_count - reg;
}

void
D3D9SetIdentityMatrix(D3DMATRIX *matrix)
{
   memset(matrix, 0, sizeof(*matrix));
   matrix->m[0][0] = 1.0f;
   matrix->m[1][1] = 1.0f;
   matrix->m[2][2] = 1.0f;
   matrix->m[3][3] = 1.0f;
}

void
D3D9MatrixMultiply(D3DMATRIX *dst, const D3DMATRIX *a, const D3DMATRIX *b)
{
   D3DMATRIX out;
   for (UINT row = 0; row < 4; ++row) {
      for (UINT col = 0; col < 4; ++col) {
         out.m[row][col] =
            a->m[row][0] * b->m[0][col] +
            a->m[row][1] * b->m[1][col] +
            a->m[row][2] * b->m[2][col] +
            a->m[row][3] * b->m[3][col];
      }
   }
   *dst = out;
}
