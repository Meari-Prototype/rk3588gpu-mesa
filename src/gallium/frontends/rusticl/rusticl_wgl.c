/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * cl_khr_gl_sharing 在 Windows 上取 WGL 与 GL 同步入口的实现。
 *
 * 模块句柄用 GetModuleHandleW(L"opengl32.dll")，不 LoadLibrary：应用交得出 HGLRC 时
 * opengl32.dll 已经装载。wglGetProcAddress 本身也经 GetProcAddress 取，这样在链接期不
 * 依赖 opengl32.lib。做法照 OpenCLOn12 的 WGLInteropManager
 * [参考: OpenCLOn12 的 context.cpp]。
 *
 * wglGetProcAddress 只在调用线程有当前 WGL 上下文时给出 mesa 的扩展入口。第一次取入口
 * 时要求当前上下文（clCreateContext 就是在有当前上下文时取的），取到之后把入口记下来：
 * 取得与释放 OpenCL 对象不要求 GL 上下文是当前的，规范只说有当前上下文时 GL 命令要排在
 * 取得之前完成。记录用一把 SRWLOCK 保护，并发调用时只取一次。
 */
// 文档：CMP-FEAT-GLSH、CMP-RCL-POSIX

#include "rusticl_wgl.h"

#ifdef _WIN32

#include <windows.h>

typedef PROC(WINAPI *rusticl_wgl_get_proc_address_proc)(LPCSTR);
typedef HGLRC(WINAPI *rusticl_wgl_get_current_context_proc)(void);
typedef HDC(WINAPI *rusticl_wgl_get_current_dc_proc)(void);
typedef unsigned(APIENTRY *rusticl_wgl_client_wait_sync_proc)(
   void *sync, unsigned flags, unsigned long long timeout);
typedef void(APIENTRY *rusticl_wgl_delete_sync_proc)(void *sync);
typedef unsigned(APIENTRY *rusticl_wgl_get_error_proc)(void);

struct rusticl_wgl_entries {
   PFNWGLMESAGLINTEROPQUERYDEVICEINFOPROC query_device_info;
   PFNWGLMESAGLINTEROPEXPORTOBJECTPROC export_object;
   PFNWGLMESAGLINTEROPFLUSHOBJECTSPROC flush_objects;
   rusticl_wgl_client_wait_sync_proc client_wait_sync;
   rusticl_wgl_delete_sync_proc delete_sync;
   rusticl_wgl_get_error_proc get_error;
};

/* 第一次取到的入口。成功后一直有效（pfn 属于进程里的 GL ICD，与当前上下文无关），
 * 没有当前上下文时也照样能取到。 */
static struct rusticl_wgl_entries rusticl_wgl_cached;
static bool rusticl_wgl_cached_valid;
static SRWLOCK rusticl_wgl_cache_lock = SRWLOCK_INIT;

/* 取入口。三个互操作入口与两个同步入口都取到时返回 true 并写 entries；否则返回 false，
 * load_reason 指向一句静态英文原因（含"没有当前上下文"或缺失的入口名）。glGetError 只
 * 用于日志，取不到时不失败。成功之后不再重复取。 */
static bool
rusticl_wgl_load_locked(struct rusticl_wgl_entries *entries,
                        const char **load_reason)
{
   struct rusticl_wgl_entries loaded = { 0 };
   rusticl_wgl_get_proc_address_proc get_proc_address;
   rusticl_wgl_get_current_context_proc get_current_context;
   HMODULE module;
   FARPROC proc;

   *load_reason = NULL;

   module = GetModuleHandleW(L"opengl32.dll");
   if (module == NULL) {
      *load_reason = "opengl32.dll is not loaded in the process";
      return false;
   }

   proc = GetProcAddress(module, "wglGetProcAddress");
   if (proc == NULL) {
      *load_reason = "opengl32.dll does not export wglGetProcAddress";
      return false;
   }
   get_proc_address = (rusticl_wgl_get_proc_address_proc)(void *)proc;

   proc = GetProcAddress(module, "wglGetCurrentContext");
   if (proc == NULL) {
      *load_reason = "opengl32.dll does not export wglGetCurrentContext";
      return false;
   }
   get_current_context = (rusticl_wgl_get_current_context_proc)(void *)proc;

   if (get_current_context() == NULL) {
      *load_reason = "no current WGL context on the calling thread";
      return false;
   }

   loaded.query_device_info =
      (PFNWGLMESAGLINTEROPQUERYDEVICEINFOPROC)(void *)
         get_proc_address("wglMesaGLInteropQueryDeviceInfo");
   if (loaded.query_device_info == NULL) {
      *load_reason =
         "wglGetProcAddress did not return wglMesaGLInteropQueryDeviceInfo";
      return false;
   }

   loaded.export_object = (PFNWGLMESAGLINTEROPEXPORTOBJECTPROC)(void *)
      get_proc_address("wglMesaGLInteropExportObject");
   if (loaded.export_object == NULL) {
      *load_reason =
         "wglGetProcAddress did not return wglMesaGLInteropExportObject";
      return false;
   }

   loaded.flush_objects = (PFNWGLMESAGLINTEROPFLUSHOBJECTSPROC)(void *)
      get_proc_address("wglMesaGLInteropFlushObjects");
   if (loaded.flush_objects == NULL) {
      *load_reason =
         "wglGetProcAddress did not return wglMesaGLInteropFlushObjects";
      return false;
   }

   loaded.client_wait_sync = (rusticl_wgl_client_wait_sync_proc)(void *)
      get_proc_address("glClientWaitSync");
   if (loaded.client_wait_sync == NULL) {
      *load_reason = "wglGetProcAddress did not return glClientWaitSync";
      return false;
   }

   loaded.delete_sync =
      (rusticl_wgl_delete_sync_proc)(void *)get_proc_address("glDeleteSync");
   if (loaded.delete_sync == NULL) {
      *load_reason = "wglGetProcAddress did not return glDeleteSync";
      return false;
   }

   loaded.get_error =
      (rusticl_wgl_get_error_proc)(void *)get_proc_address("glGetError");

   rusticl_wgl_cached = loaded;
   rusticl_wgl_cached_valid = true;
   *entries = loaded;
   return true;
}

static bool
rusticl_wgl_load(struct rusticl_wgl_entries *entries, const char **load_reason)
{
   bool ret;

   AcquireSRWLockExclusive(&rusticl_wgl_cache_lock);
   if (rusticl_wgl_cached_valid) {
      *entries = rusticl_wgl_cached;
      *load_reason = NULL;
      ret = true;
   } else {
      ret = rusticl_wgl_load_locked(entries, load_reason);
   }
   ReleaseSRWLockExclusive(&rusticl_wgl_cache_lock);

   return ret;
}

void *
rusticl_wgl_current_dc(void)
{
   rusticl_wgl_get_current_dc_proc get_current_dc;
   HMODULE module;
   FARPROC proc;

   module = GetModuleHandleW(L"opengl32.dll");
   if (module == NULL)
      return NULL;

   proc = GetProcAddress(module, "wglGetCurrentDC");
   if (proc == NULL)
      return NULL;

   get_current_dc = (rusticl_wgl_get_current_dc_proc)(void *)proc;
   return (void *)get_current_dc();
}

int
rusticl_wgl_query_device_info(void *dc, void *hglrc, void *out,
                              const char **load_reason)
{
   struct rusticl_wgl_entries entries;
   int error;

   if (!rusticl_wgl_load(&entries, load_reason))
      return RUSTICL_WGL_CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR;

   error = entries.query_device_info(
      (HDC)dc, (HGLRC)hglrc, (struct mesa_glinterop_device_info *)out);
   return rusticl_wgl_interop_to_cl(error);
}

int
rusticl_wgl_export_object(void *dc, void *hglrc, void *in, void *out,
                          const char **load_reason)
{
   struct rusticl_wgl_entries entries;
   int error;

   if (!rusticl_wgl_load(&entries, load_reason))
      return RUSTICL_WGL_CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR;

   error = entries.export_object((HDC)dc, (HGLRC)hglrc,
                                 (struct mesa_glinterop_export_in *)in,
                                 (struct mesa_glinterop_export_out *)out);
   return rusticl_wgl_interop_to_cl(error);
}

int
rusticl_wgl_flush_objects(void *dc, void *hglrc, unsigned count,
                          void *resources, void *out,
                          const char **load_reason)
{
   struct rusticl_wgl_entries entries;
   int error;

   if (!rusticl_wgl_load(&entries, load_reason))
      return RUSTICL_WGL_CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR;

   error = entries.flush_objects(
      (HDC)dc, (HGLRC)hglrc, count,
      (struct mesa_glinterop_export_in *)resources,
      (struct mesa_glinterop_flush_out *)out);
   return rusticl_wgl_interop_to_cl(error);
}

unsigned
rusticl_wgl_client_wait_sync(void *sync, unsigned flags,
                             unsigned long long timeout,
                             const char **load_reason)
{
   struct rusticl_wgl_entries entries;

   if (!rusticl_wgl_load(&entries, load_reason))
      return RUSTICL_WGL_GL_WAIT_FAILED;

   *load_reason = NULL;
   return entries.client_wait_sync(sync, flags, timeout);
}

void
rusticl_wgl_delete_sync(void *sync)
{
   struct rusticl_wgl_entries entries;
   const char *load_reason;

   if (!rusticl_wgl_load(&entries, &load_reason))
      return;

   entries.delete_sync(sync);
}

unsigned
rusticl_wgl_get_error(void)
{
   struct rusticl_wgl_entries entries;
   const char *load_reason;

   if (!rusticl_wgl_load(&entries, &load_reason))
      return 0;

   if (entries.get_error == NULL)
      return 0;

   return entries.get_error();
}

void
rusticl_wgl_close_handle(uint64_t handle)
{
   if (handle != 0)
      CloseHandle((HANDLE)(uintptr_t)handle);
}

/* 进程里有没有可用的 WGL 互操作。只看三件事：opengl32.dll 是否已装载，以及那两个
 * 与上下文无关的导出在不在。三个 wglMesaGLInterop* 入口只能在有当前上下文时经
 * wglGetProcAddress 取到，所以这里不判它们；设备枚举时判的就是"这个进程有没有 WGL"。 */
int
rusticl_wgl_interop_loaded(void)
{
   HMODULE module = GetModuleHandleW(L"opengl32.dll");

   if (module == NULL)
      return 0;
   if (GetProcAddress(module, "wglGetProcAddress") == NULL)
      return 0;
   if (GetProcAddress(module, "wglGetCurrentContext") == NULL)
      return 0;
   return 1;
}

#endif /* _WIN32 */
