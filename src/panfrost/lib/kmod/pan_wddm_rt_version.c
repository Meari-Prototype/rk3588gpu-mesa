/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-W32X

/*
 * D3D12Core.dll 的文件版本（接口与两种取法见 pan_wddm_rt_version.h）。
 */

#include "pan_wddm_rt_version.h"

#include <windows.h>

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "c11/threads.h"
#include "util/macros.h"

/* VerQueryValueW 的导入库。用链接指示而不在 meson 里加库：链接本库的单测只写
 * link_with，带不上 libpankmod_dep 的系统库 */
#pragma comment(lib, "version.lib")

#define N_SOURCES PAN_WDDM_RT_VERSION_SOURCE_COUNT

/* 缓存了的结果（cached_final[i] 为真之后不再改变）与没有缓存的失败结果（每个线程
 * 一份）。lock 保护 cached 与 cached_final 的写入 */
static struct pan_wddm_rt_version cached[N_SOURCES];
static bool cached_final[N_SOURCES];
static thread_local struct pan_wddm_rt_version transient[N_SOURCES];
static mtx_t lock;
static once_flag lock_once = ONCE_FLAG_INIT;

static struct pan_wddm_rt_version test_value[N_SOURCES];
static bool test_set[N_SOURCES];

static void
lock_init(void)
{
   mtx_init(&lock, mtx_plain);
}

static void
version_fail(struct pan_wddm_rt_version *v, const char *step)
{
   v->found = false;
   v->failed_step = step;
   v->error = GetLastError();
}

/* 宽字符路径换成 UTF-8 写进 v->path；换不了时留空串（日志另有失败步骤） */
static void
version_set_path(struct pan_wddm_rt_version *v, const wchar_t *path)
{
   if (WideCharToMultiByte(CP_UTF8, 0, path, -1, v->path, (int)sizeof(v->path),
                           NULL, NULL) <= 0)
      v->path[0] = '\0';
}

/* 版本块里取 VS_FIXEDFILEINFO。block 必须可写：VerQueryValueW 可能在块内做
 * 换算 */
static bool
version_from_block(struct pan_wddm_rt_version *v, void *block)
{
   VS_FIXEDFILEINFO *ffi = NULL;
   UINT len = 0;

   if (!VerQueryValueW(block, L"\\", (void **)&ffi, &len) || ffi == NULL ||
       len < sizeof(*ffi)) {
      version_fail(v, "VerQueryValueW");
      return false;
   }
   /* dwSignature 恒为 0xFEEF04BD [SDK: um/verrsrc.h 的 VS_FFI_SIGNATURE] */
   if (ffi->dwSignature != VS_FFI_SIGNATURE) {
      v->found = false;
      v->failed_step = "VS_FIXEDFILEINFO.dwSignature";
      v->error = ffi->dwSignature;
      return false;
   }
   v->found = true;
   v->ms = ffi->dwFileVersionMS;
   v->ls = ffi->dwFileVersionLS;
   v->failed_step = NULL;
   v->error = 0;
   return true;
}

/* 模块的版本资源里取 VS_FIXEDFILEINFO。版本资源的名字恒为 1（VS_VERSION_INFO），
 * 类型 RT_VERSION（16）[SDK: um/verrsrc.h、um/winuser.h]。映射的资源只读，复制
 * 一份交 VerQueryValueW。 */
static void
version_from_module(struct pan_wddm_rt_version *v, HMODULE mod)
{
   HRSRC res;
   HGLOBAL data;
   const void *src;
   DWORD size;
   void *block;

   res = FindResourceW(mod, MAKEINTRESOURCEW(VS_VERSION_INFO),
                       MAKEINTRESOURCEW(16));
   if (res == NULL) {
      version_fail(v, "FindResourceW");
      return;
   }
   size = SizeofResource(mod, res);
   data = LoadResource(mod, res);
   src = data != NULL ? LockResource(data) : NULL;
   if (size == 0 || src == NULL) {
      version_fail(v, "LoadResource");
      return;
   }
   block = malloc(size);
   if (block == NULL) {
      v->found = false;
      v->failed_step = "malloc";
      v->error = ERROR_NOT_ENOUGH_MEMORY;
      return;
   }
   memcpy(block, src, size);
   version_from_block(v, block);
   free(block);
}

/*
 * 系统目录下的 D3D12Core.dll：按数据文件映射后读它自己的版本资源。不用
 * GetFileVersionInfoW 与 GetFileVersionInfoExW：清单里没有声明支持 Windows 10 的
 * 进程调它们读系统文件时，交回的 dwFileVersionMS 是 6.2（电脑上实测：同一个
 * System32\D3D12Core.dll，未声明清单的进程经 GetFileVersionInfoExW 读到
 * 6.2.26100.9818，读映射模块的版本资源与 PowerShell 的 FileVersionRaw 都是
 * 10.0.26100.9818），版本表按 10.0 记，读成 6.2 会把认得的运行时当作不认识。
 * 32 位进程打开 System32 下的文件时经文件系统重定向读到 SysWOW64 的那一份。
 * dir 是目录（不带结尾的反斜杠），step 是取目录那一步的名字（失败时写进日志）。
 */
static void
read_file(struct pan_wddm_rt_version *v, const wchar_t *dir, const char *step)
{
   static const wchar_t name[] = L"\\D3D12Core.dll";
   wchar_t path[MAX_PATH + 16];
   size_t n = dir != NULL ? wcslen(dir) : 0;
   HMODULE mod;

   if (n == 0 || n >= MAX_PATH) {
      version_fail(v, step);
      return;
   }
   memcpy(path, dir, n * sizeof(wchar_t));
   memcpy(path + n, name, sizeof(name));
   version_set_path(v, path);

   mod = LoadLibraryExW(path, NULL,
                        LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
   if (mod == NULL) {
      version_fail(v, "LoadLibraryExW");
      return;
   }
   version_from_module(v, mod);
   FreeLibrary(mod);
}

static void
read_system(struct pan_wddm_rt_version *v)
{
   wchar_t dir[MAX_PATH];
   UINT n = GetSystemDirectoryW(dir, MAX_PATH);

   if (n == 0 || n >= MAX_PATH) {
      version_fail(v, "GetSystemDirectoryW");
      return;
   }
   read_file(v, dir, "GetSystemDirectoryW");
}

/* 另一种位数的系统目录：64 位进程为 SysWOW64（GetSystemWow64DirectoryW），WOW64
 * 下的 32 位进程为 Windows 目录下的 Sysnative（文件系统重定向留给 32 位进程访问
 * 真正 System32 的别名）[SDK: um/wow64apiset.h 的 GetSystemWow64DirectoryW；
 * 网页: https://learn.microsoft.com/windows/win32/winprog64/file-system-redirector] */
static void
read_system_other(struct pan_wddm_rt_version *v)
{
   wchar_t dir[MAX_PATH];
   UINT n;

#if defined(_WIN64)
   n = GetSystemWow64DirectoryW(dir, MAX_PATH);
   if (n == 0 || n >= MAX_PATH) {
      version_fail(v, "GetSystemWow64DirectoryW");
      return;
   }
#else
   static const wchar_t sysnative[] = L"\\Sysnative";
   BOOL wow64 = FALSE;

   if (!IsWow64Process(GetCurrentProcess(), &wow64)) {
      version_fail(v, "IsWow64Process");
      return;
   }
   if (!wow64) {
      /* 32 位系统：没有另一种位数的运行时 */
      v->found = false;
      v->failed_step = "IsWow64Process";
      v->error = ERROR_NOT_SUPPORTED;
      return;
   }
   n = GetWindowsDirectoryW(dir, MAX_PATH);
   if (n == 0 || n + ARRAY_SIZE(sysnative) > MAX_PATH) {
      version_fail(v, "GetWindowsDirectoryW");
      return;
   }
   memcpy(dir + n, sysnative, sizeof(sysnative));
#endif
   read_file(v, dir, "GetSystemWow64DirectoryW");
}

/* 本进程装载的 D3D12Core.dll：读已映射模块的版本资源，不读文件 */
static void
read_loaded(struct pan_wddm_rt_version *v)
{
   wchar_t path[MAX_PATH];
   HMODULE mod;
   DWORD n;

   memset(v, 0, sizeof(*v));
   mod = GetModuleHandleW(L"D3D12Core.dll");
   if (mod == NULL) {
      version_fail(v, "GetModuleHandleW");
      return;
   }
   n = GetModuleFileNameW(mod, path, MAX_PATH);
   if (n == 0 || n >= MAX_PATH) {
      version_fail(v, "GetModuleFileNameW");
      return;
   }
   version_set_path(v, path);
   version_from_module(v, mod);
}

/* 结果是否不会随时间改变（可以缓存）读到了版本；文件不存在；文件没有版本
 * 资源；版本资源的签名不对；没有另一种位数的系统。其余失败可能是瞬时的 */
static bool
version_is_final(const struct pan_wddm_rt_version *v)
{
   if (v->found)
      return true;
   if (v->failed_step == NULL)
      return false;
   if (strcmp(v->failed_step, "LoadLibraryExW") == 0)
      return v->error == ERROR_FILE_NOT_FOUND || v->error == ERROR_PATH_NOT_FOUND;
   if (strcmp(v->failed_step, "FindResourceW") == 0 ||
       strcmp(v->failed_step, "VS_FIXEDFILEINFO.dwSignature") == 0)
      return true;
   if (strcmp(v->failed_step, "IsWow64Process") == 0)
      return v->error == ERROR_NOT_SUPPORTED;
   /* GetSystemWow64DirectoryW 只交回系统配置里的目录、不读文件，失败（系统
    * 没有 WOW64）不会随时间改变 */
   if (strcmp(v->failed_step, "GetSystemWow64DirectoryW") == 0)
      return true;
   return false;
}

static unsigned
source_index(enum pan_wddm_rt_version_source source)
{
   return (unsigned)source < N_SOURCES ? (unsigned)source : 0u;
}

const struct pan_wddm_rt_version *
pan_wddm_rt_version_get(enum pan_wddm_rt_version_source source)
{
   const unsigned i = source_index(source);
   struct pan_wddm_rt_version v;

   if (test_set[i])
      return &test_value[i];

   call_once(&lock_once, lock_init);
   mtx_lock(&lock);
   if (cached_final[i]) {
      mtx_unlock(&lock);
      return &cached[i];
   }

   /* 读文件期间持锁：几个线程同时第一次调用时只读一次；调用方不在别的锁里 */
   memset(&v, 0, sizeof(v));
   if (i == PAN_WDDM_RT_VERSION_LOADED)
      read_loaded(&v);
   else if (i == PAN_WDDM_RT_VERSION_SYSTEM_OTHER)
      read_system_other(&v);
   else
      read_system(&v);

   if (version_is_final(&v)) {
      cached[i] = v;
      cached_final[i] = true;
      mtx_unlock(&lock);
      return &cached[i];
   }
   mtx_unlock(&lock);

   transient[i] = v;
   return &transient[i];
}

void
pan_wddm_rt_version_set_for_test(enum pan_wddm_rt_version_source source,
                                 const struct pan_wddm_rt_version *v)
{
   const unsigned i = source_index(source);

   if (v == NULL) {
      test_set[i] = false;
      return;
   }
   test_value[i] = *v;
   test_set[i] = true;
}

/* ---- 本进程的比对结论（接口与规则见 pan_wddm_rt_version.h） ---------------- */

/* 记与取都在 lock 下：导入线程与导出线程可以同时到 */
static struct pan_wddm_rt_family_note family;

bool
pan_wddm_rt_family_record(const struct pan_wddm_rt_family_note *note)
{
   bool recorded = false;

   if (note == NULL || note->verdict == PAN_WDDM_RT_FAMILY_PENDING)
      return false;
   call_once(&lock_once, lock_init);
   mtx_lock(&lock);
   if (family.verdict == PAN_WDDM_RT_FAMILY_PENDING) {
      family = *note;
      family.object[sizeof(family.object) - 1] = '\0';
      recorded = true;
   }
   mtx_unlock(&lock);
   return recorded;
}

struct pan_wddm_rt_family_note
pan_wddm_rt_family_get(void)
{
   struct pan_wddm_rt_family_note copy;

   call_once(&lock_once, lock_init);
   mtx_lock(&lock);
   copy = family;
   mtx_unlock(&lock);
   return copy;
}

void
pan_wddm_rt_family_reset_for_test(void)
{
   call_once(&lock_once, lock_init);
   mtx_lock(&lock);
   memset(&family, 0, sizeof(family));
   mtx_unlock(&lock);
}
