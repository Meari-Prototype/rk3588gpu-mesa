/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * RUSTICL_FEATURES 里三项 D3D 共享扩展的缺省值与开关。
 *
 * 判定是纯函数（只依赖标准头），主机单测 rusticl_sharing_defaults_test.c 直接包含；
 * Rust 侧经 bindgen 的 inline wrapper 调用，平台代码只负责读环境变量与写日志。
 *
 * 缺省：Windows 上报全三项（cl_khr_d3d9_media_sharing 的项名是 dx9、cl_khr_d3d10_sharing
 * 与 cl_khr_d3d11_sharing），环境变量作恢复手段。三项都缺省报出的理由：三项各有上板结论与
 * 主机单测，零拷贝打不开的资源都由各自的拷贝式路径接住（D3D11 走 CPU 暂存或 GPU 影子，
 * D3D10 与 D3D9 走 CPU 暂存），程序看到的不再是一个"报出来但建对象全失败"的扩展；
 * 缺省报出之后，遇到问题的程序写 =0 关掉即可。非 Windows 平台三项都不报：D3D 的 COM 与
 * 句柄只在 Windows 上有。gl 一项不在本头里，缺省同样报出，写法在 core/platform.rs。
 *
 * 环境变量仍作恢复手段：项名后面写 =0 把对应的扩展关掉（例如
 * RUSTICL_FEATURES=d3d11=0），不写或写 =1 与原有的写法相同。
 */
// 文档：CMP-FEAT-D3D11

#ifndef RUSTICL_SHARING_DEFAULTS_H
#define RUSTICL_SHARING_DEFAULTS_H

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* 三项共享扩展的开关状态。不受 RUSTICL_FEATURES 里 fp64、intel 两项影响。 */
struct rusticl_sharing_flags {
   bool d3d9;
   bool d3d10;
   bool d3d11;
};

/* 缺省状态：Windows 上三项都报；非 Windows 三项都不报。 */
static inline struct rusticl_sharing_flags
rusticl_sharing_flags_default(bool windows)
{
   struct rusticl_sharing_flags f = { false, false, false };
   if (windows) {
      f.d3d9 = true;
      f.d3d10 = true;
      f.d3d11 = true;
   }
   return f;
}

/* 一项 RUSTICL_FEATURES 是否属于本头管的三项共享扩展。属于时写 *flags 并返回真，
 * 不属于时 *flags 不动、返回假（fp64、intel 与未知项由调用方处理）。
 *
 * item 是逗号分隔后的一项、item_len 是它的长度（不要求 NUL 结尾）。项名后可跟
 * =0 或 =1：只有恰为 =0 关掉这一项；其余写法与不写相同（打开）。非 Windows 上
 * 三项一律不打开，调用方据此写"只在 Windows 上可用"的说明。 */
static inline bool
rusticl_sharing_flags_apply(const char *item, size_t item_len, bool windows,
                            struct rusticl_sharing_flags *flags)
{
   const char *eq;
   size_t name_len;
   bool on = true;
   bool *slot = NULL;

   if (item == NULL || item_len == 0)
      return false;

   eq = (const char *)memchr(item, '=', item_len);
   name_len = eq != NULL ? (size_t)(eq - item) : item_len;
   if (eq != NULL && item_len - name_len - 1 == 1 && eq[1] == '0')
      on = false;

   if (name_len == 3 && memcmp(item, "dx9", 3) == 0) {
      slot = &flags->d3d9;
   } else if (name_len == 5 && memcmp(item, "d3d10", 5) == 0) {
      slot = &flags->d3d10;
   } else if (name_len == 5 && memcmp(item, "d3d11", 5) == 0) {
      slot = &flags->d3d11;
   } else {
      return false;
   }

   *slot = windows && on;
   return true;
}

#endif /* RUSTICL_SHARING_DEFAULTS_H */
