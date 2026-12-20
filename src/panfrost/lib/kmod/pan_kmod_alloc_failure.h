/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD-DEV

/*
 * 建缓冲对象（BO）失败的原因。后端在失败的出口填写，经 pan_kmod_bo_alloc_why()
 * 交给调用方；调用方据此选错误码与日志文字，不看 errno，也不解析后端的日志。
 * 只依赖标准头，主机单测直接包含本文件。
 */

#ifndef PAN_KMOD_ALLOC_FAILURE_H
#define PAN_KMOD_ALLOC_FAILURE_H

#include <stdint.h>

enum pan_kmod_alloc_fail_reason {
   /* 后端没有填写原因 */
   PAN_KMOD_ALLOC_FAIL_UNKNOWN = 0,
   /* 设备分配器（主机内存）分不出后端自己的对象；没有调用内核 */
   PAN_KMOD_ALLOC_FAIL_HOST_MEMORY,
   /* 内核调用返回失败，或没有给出句柄 */
   PAN_KMOD_ALLOC_FAIL_OS_STATUS,
   /* 请求的参数后端不支持；没有调用内核 */
   PAN_KMOD_ALLOC_FAIL_UNSUPPORTED,
};

struct pan_kmod_alloc_failure {
   enum pan_kmod_alloc_fail_reason reason;

   /* 静态字符串。HOST_MEMORY：分不出的对象的名称；OS_STATUS：失败的内核调用的
    * 名称；UNSUPPORTED：不支持的是什么；UNKNOWN：NULL。 */
   const char *what;

   /* HOST_MEMORY：向设备分配器要的字节数 */
   uint64_t host_size;

   /* OS_STATUS：内核调用的返回值（Windows 上是 NTSTATUS）。为 0 表示调用返回
    * 成功但没有给出句柄。 */
   uint32_t os_status;
};

#endif
