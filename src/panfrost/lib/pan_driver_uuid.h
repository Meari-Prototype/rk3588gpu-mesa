/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：CMP-FEAT、CMP-RCL-PROBE

/*
 * 驱动 UUID 的串与取法：OpenCL 一侧（gallium 的
 * src/gallium/drivers/panfrost/pan_screen.c 的 panfrost_get_driver_uuid，rusticl
 * 原样报成 CL_DRIVER_UUID_KHR）与 Vulkan 一侧（PanVK 的
 * src/panfrost/vulkan/panvk_vX_physical_device.c 填的
 * VkPhysicalDeviceProperties::driverUUID）共用这一份。
 *
 * 一、为什么两侧必须是同一串、同一取法
 *   两个 DLL 在同一个驱动包里、指向同一块 GPU。应用拿驱动 UUID 判断"这两个设备
 *   是不是同一个驱动版本"，也用它把 OpenCL 设备与 Vulkan 设备配成一对。两侧各按
 *   自己的构建编号派生时永远不相等：PanVK 的 driverUUID 只取
 *   instance->driver_build_sha 的前 16 字节，而 driver_build_sha 由
 *   PANVK_WIN_BUILD_ID_SEED 与五个架构的着色器布局快照派生
 *   （src/panfrost/vulkan/panvk_cache_uuid.h、panvk_instance.c 的
 *   panvk_CreateInstance），OpenCL 一侧没有任何一份这样的输入。
 *
 * 二、串的组成
 *   只有两段，直接相接：meson 的 PACKAGE_VERSION 与 MESA_GIT_SHA1（构建时生成的
 *   git_sha1.h，形如 " (git-2c4da98134)"；取不到提交号时是空串）。不含编译时刻、
 *   构建目录、驱动文件名，也不含 PanVK 的着色器布局快照：同一棵树算出的值恒相同，
 *   源码一提交 UUID 就变。串的容量 PAN_DRIVER_UUID_STRING_SIZE 远大于两段之和。
 *
 * 三、取法
 *   串的字节取摘要，取前 16 字节。本版 mesa 的 _mesa_sha1 / SHA1Init 一族算的是
 *   BLAKE3，共 32 字节（SHA1_DIGEST_LENGTH 等于 BLAKE3_KEY_LEN，见
 *   src/util/sha1/sha1.h），名字仍叫 sha1 是历史原因。取前 16 字节的取法与
 *   freedreno 的 fd_get_driver_uuid（src/freedreno/common/freedreno_uuid.c）
 *   相同。驱动 UUID 只要求同一棵树算出同一个值、源码变了才变，不要求与外部工具
 *   算出的值一致。
 *
 * 四、不改三样东西
 *   PanVK 的 pipelineCacheUUID、shaderBinaryUUID 与 optimalTilingLayoutUUID 仍由
 *   driver_build_sha 派生（panvk_vX_physical_device.c）：它们要跟着着色器序列化
 *   布局与格式版本走，与本头无关。本头只决定 driverUUID。
 *
 * 五、依赖
 *   只依赖标准头与 util 的静态内联散列函数（SHA1Init / SHA1Update / SHA1Final
 *   都是 static inline），不链接 mesautil：gallium 一侧、panvk 一侧与两个主机单测
 *   （pan_device_id_test.c、panvk_ext_mem_win32_test.c）都能直接包含。
 */

#ifndef PAN_DRIVER_UUID_H
#define PAN_DRIVER_UUID_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "util/sha1/sha1.h"

/* 驱动 UUID 的字节数：与 VK_UUID_SIZE、PIPE_UUID_SIZE 同值（都是 16） */
#define PAN_DRIVER_UUID_SIZE 16

/* 算驱动 UUID 用的串有多长：版本号与提交号都远短于这个长度 */
#define PAN_DRIVER_UUID_STRING_SIZE 64

/*
 * 拼串：PACKAGE_VERSION 与 MESA_GIT_SHA1 直接相接，见上面第二节。
 * git_sha 传入空串时串里只有版本号，同一版本的构建仍得到同一个 UUID。
 * out 不足 out_size 时 snprintf 截断（容量按 PAN_DRIVER_UUID_STRING_SIZE 取，
 * 实际不会截断）。
 */
static inline void
pan_driver_uuid_string(char *out, size_t out_size, const char *version,
                       const char *git_sha)
{
   snprintf(out, out_size, "%s%s", version, git_sha);
}

/*
 * 串的摘要：SHA1_CTX 一族在本版 mesa 里是 BLAKE3，digest 要
 * SHA1_DIGEST_LENGTH 字节（32）。调用方只用前 PAN_DRIVER_UUID_SIZE 字节。
 */
static inline void
pan_driver_uuid_digest(const char *id,
                       uint8_t digest[SHA1_DIGEST_LENGTH])
{
   SHA1_CTX ctx;

   SHA1Init(&ctx);
   SHA1Update(&ctx, (const uint8_t *)id, strlen(id));
   SHA1Final(digest, &ctx);
}

/* 摘要的前 16 字节就是驱动 UUID */
static inline void
pan_driver_uuid_fill(const uint8_t digest[SHA1_DIGEST_LENGTH],
                     uint8_t uuid[PAN_DRIVER_UUID_SIZE])
{
   memcpy(uuid, digest, PAN_DRIVER_UUID_SIZE);
}

/*
 * 一次算完：拼串 → 取摘要 → 取前 16 字节。两侧都调这一个函数，串与取法只有这
 * 一份实现。id 可为空（不交回串时）。
 */
static inline void
pan_driver_uuid(char *id, size_t id_size, const char *version,
                const char *git_sha, uint8_t uuid[PAN_DRIVER_UUID_SIZE])
{
   char local[PAN_DRIVER_UUID_STRING_SIZE];
   uint8_t digest[SHA1_DIGEST_LENGTH];

   if (id == NULL) {
      id = local;
      id_size = sizeof(local);
   }
   pan_driver_uuid_string(id, id_size, version, git_sha);
   pan_driver_uuid_digest(id, digest);
   pan_driver_uuid_fill(digest, uuid);
}

#endif /* PAN_DRIVER_UUID_H */
