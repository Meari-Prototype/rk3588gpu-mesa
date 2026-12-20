/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC

/*
 * 用户态驱动的日志目录（先用于 PanVK 的跟踪日志）。
 *
 * 根目录由系统接口给出（GetTempPathW，即进程的系统临时目录），下面接一个 RK3588
 * 子目录，不写死盘符与用户名。目录由开发板安装脚本或调试者按需创建，本文件不创建；
 * 目录不在时调用方不写日志文件（目录须事先存在）。
 *
 * 拼接是纯函数（rk_user_join_path），主机单测 u_rk_user_dir_test.c 直接喂目录与
 * 文件名；取目录这一步要 Windows，非 Windows 档只提供拼接、取目录恒回 false。
 */

#ifndef U_RK_USER_DIR_H
#define U_RK_USER_DIR_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 日志根目录：<系统临时目录>\RK3588。结果不带结尾的分隔符。返回 false = 取不到
 * 临时目录或 buf 放不下。 */
bool rk_user_log_dir(char *buf, size_t size);

/* 把 leaf（例如 "d3d10umd-1234.log"）接到日志根目录后面。leaf 为空也回 false，
 * 避免调用方以为拿到了一个只含目录的路径。 */
bool rk_user_log_path(char *buf, size_t size, const char *leaf);

/* 把 dir 与 leaf 拼成一条路径：去掉 dir 末尾的分隔符，中间放一个 '\\'。dir 或 leaf
 * 为空、或者放不下时回 false，buf 不被部分写入。 */
bool rk_user_join_path(char *buf, size_t size, const char *dir, const char *leaf);

#ifdef __cplusplus
}
#endif

#endif /* U_RK_USER_DIR_H */
