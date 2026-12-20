/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD-DEV

/*
 * 把 Win32 命名对象的名字换成对象管理器的完整路径。
 *
 * D3DKMTShareObjects、D3DKMTOpenNtHandleFromName 与
 * D3DKMTOpenSyncObjectNtHandleFromName 都按 OBJECT_ATTRIBUTES 收名字（SDK
 * shared/d3dkmthk.h 的 D3DKMT_OPENNTHANDLEFROMNAME 与
 * D3DKMT_OPENSYNCOBJECTNTHANDLEFROMNAME）。OBJECT_ATTRIBUTES 的 RootDirectory 为
 * NULL 时，ObjectName 必须是从对象管理器根目录起的完整路径（以 "\" 开头）
 * 交相对名字时系统回 STATUS_OBJECT_PATH_SYNTAX_BAD（0xC000003B）。
 *
 * Vulkan 的 VkExportMemoryWin32HandleInfoKHR、VkImportMemoryWin32HandleInfoKHR 与
 * 信号量、栅栏的同类结构里的 name 是 Win32 名字，与 CreateEvent 等 Win32 API 的
 * lpName 同一写法："Local\xxx"、"Global\xxx" 或不带前缀的 "xxx"。Win32 API 把这种
 * 名字放在本会话的命名对象目录之下打开：
 *
 *   - 会话 0（服务与 ssh 登录的进程）\BaseNamedObjects
 *   - 会话 n（n > 0，交互登录）\Sessions\<n>\BaseNamedObjects
 *
 * 目录里的 "Local" 与 "Global" 是系统建的符号链接（"Local" 指回本会话的目录，
 * "Global" 指 \BaseNamedObjects），因此本函数只在名字前加目录前缀，不解析前缀。
 * 不带前缀的名字等同 "Local\"。
 *
 * 参考：DXVK 的 D3D11Resource::CreateSharedHandle（src/d3d11/d3d11_resource.cpp）与
 * vkd3d-proton 的 d3d12_device_CreateSharedHandle（libs/vkd3d/device.c）在调
 * D3DKMTShareObjects 前同样加 "\Sessions\<n>\BaseNamedObjects\" 前缀。与两者的不同：
 * 会话 0 的目录是 \BaseNamedObjects，不是 \Sessions\0\BaseNamedObjects，本函数按
 * 会话号区分（Win32 API 在会话 0 也按这个目录打开）。
 *
 * AppContainer 进程的命名对象目录另在 AppContainerNamedObjects 之下，本函数不处理。
 *
 * 本头只收整数与 UTF-16 码元，不含 Windows 类型；会话号由调用方用
 * ProcessIdToSessionId 取。x64 主机单测 pan_wddm_nt_name_test 直接核对输出。
 */

#ifndef PAN_WDDM_NT_NAME_H
#define PAN_WDDM_NT_NAME_H

#include <stddef.h>
#include <stdint.h>

/* Win32 命名对象的名字上限（CreateEvent 等的 lpName 限 MAX_PATH 个字符） */
#define PAN_WDDM_NT_NAME_WIN32_MAX 260u

/* 输出缓冲的字符数：最长前缀 "\Sessions\4294967295\BaseNamedObjects\"（38 个
 * 字符）加名字上限，再加结束符 */
#define PAN_WDDM_NT_NAME_CHARS 320u

/*
 * 按会话号 session_id 把 Win32 名字 name 换成完整的对象路径，写进 out（含结束符）。
 * 返回路径的字符数（不含结束符）name 为 NULL、为空、长于
 * PAN_WDDM_NT_NAME_WIN32_MAX，或 out 装不下时返回 0，out 不保证有内容。
 */
static inline size_t
pan_wddm_nt_name_build(const uint16_t *name, uint32_t session_id,
                       uint16_t *out, size_t out_chars)
{
   static const char sessions[] = "\\Sessions\\";
   static const char bno[] = "\\BaseNamedObjects\\";
   char digits[10];
   size_t name_len = 0, ndigits = 0, len = 0, need;

   if (name == NULL || out == NULL || name[0] == 0)
      return 0;
   while (name[name_len] != 0) {
      if (++name_len > PAN_WDDM_NT_NAME_WIN32_MAX)
         return 0;
   }

   if (session_id != 0) {
      uint32_t v = session_id;

      while (v != 0) {
         digits[ndigits++] = (char)('0' + v % 10u);
         v /= 10u;
      }
   }

   need = (session_id != 0 ? sizeof(sessions) - 1 + ndigits : 0) +
          sizeof(bno) - 1 + name_len + 1;
   if (need > out_chars)
      return 0;

   if (session_id != 0) {
      for (size_t i = 0; i < sizeof(sessions) - 1; i++)
         out[len++] = (uint16_t)sessions[i];
      while (ndigits != 0)
         out[len++] = (uint16_t)digits[--ndigits];
   }
   for (size_t i = 0; i < sizeof(bno) - 1; i++)
      out[len++] = (uint16_t)bno[i];
   for (size_t i = 0; i < name_len; i++)
      out[len++] = name[i];
   out[len] = 0;
   return len;
}

#endif /* PAN_WDDM_NT_NAME_H */
