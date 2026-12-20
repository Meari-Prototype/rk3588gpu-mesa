/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * OpenCL 设备标识的拼法（纯函数，只依赖标准头）。
 *
 * 三条标识要与 Vulkan 驱动给出的一致：应用靠它们判断 OpenCL 设备与 Vulkan
 * 设备、D3D 适配器是不是同一块 GPU。
 *
 *   设备 UUID 16 字节：Arm 厂商号 2 字节、结构体填充 2 字节、设备号 4 字节、
 *                      8 字节 0。与 PanVK 的匿名结构体同形。
 *   设备 LUID 8 字节： 适配器 LUID 按内存序原样拷，即小端 u64。
 *   节点掩码 32 位：   LUID 有效时为 1（单 GPU 节点），无效时为 0。
 *   驱动 UUID 16 字节：`版本号 提交号` 取摘要，取前 16 字节。
 *
 * 拼法与驱动共用一份，主机单测（pan_device_id_test.c）把开发板的真实 LUID 与
 * 设备号输入进来。
 *
 * 驱动 UUID 的串与取法只有一份实现，在 src/panfrost/lib/pan_driver_uuid.h：
 * OpenCL 一侧（pan_screen.c 的 panfrost_get_driver_uuid）与 PanVK 一侧
 * （panvk_vX_physical_device.c 填的 driverUUID）都调那里，两侧对同一棵树算出的
 * 16 字节相同。本头下面的 panfrost_driver_id_string 与 panfrost_driver_uuid_fill
 * 是那一份的薄包装，只为既有调用方与单测的写法不变。
 */
// 文档：CMP-FEAT、CMP-RCL-PROBE

#ifndef PAN_DEVICE_ID_H
#define PAN_DEVICE_ID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 驱动 UUID 的串与取法（OpenCL 与 PanVK 共用的那一份） */
#include "lib/pan_driver_uuid.h"

/* 与 pipe 的 PIPE_UUID_SIZE、PIPE_LUID_SIZE 同值（src/gallium/include/pipe/p_defines.h），
 * 这里自带一份，避免单测为两个常量去链 gallium 的头 */
#define PAN_DEVICE_UUID_SIZE 16
#define PAN_DEVICE_LUID_SIZE 8

/* Arm 在 PCI ID 里的厂商号，与 PanVK 用的 ARM_VENDOR_ID 同值
 * （src/panfrost/lib/pan_props.h） */
#define PAN_DEVICE_ARM_VENDOR_ID 0x13B5

/* 算驱动 UUID 用的串有多长：版本号与提交号都远短于这个长度。与
 * pan_driver_uuid.h 的 PAN_DRIVER_UUID_STRING_SIZE 同一个值（那一份是唯一的
 * 容量定义） */
#define PAN_DRIVER_ID_STRING_SIZE PAN_DRIVER_UUID_STRING_SIZE

/*
 * 设备 UUID。布局照 PanVK 的 { uint16_t vendor_id; uint32_t device_id;
 * uint8_t pad[8]; }（src/panfrost/vulkan/panvk_vX_physical_device.c 的
 * get_physical_device_properties）：
 * vendor_id 占 0~1 字节，device_id 按 4 字节对齐落在 4~7 字节，2~3 字节是
 * 结构体填充，8~15 字节全 0。填充字节按 0 写，这样两边的 16 字节逐字节相同。
 */
static inline void
panfrost_device_uuid_fill(uint16_t vendor_id, uint32_t device_id,
                          uint8_t uuid[PAN_DEVICE_UUID_SIZE])
{
   uuid[0] = (uint8_t)(vendor_id & 0xff);
   uuid[1] = (uint8_t)((vendor_id >> 8) & 0xff);
   uuid[2] = 0;
   uuid[3] = 0;
   uuid[4] = (uint8_t)(device_id & 0xff);
   uuid[5] = (uint8_t)((device_id >> 8) & 0xff);
   uuid[6] = (uint8_t)((device_id >> 16) & 0xff);
   uuid[7] = (uint8_t)((device_id >> 24) & 0xff);
   memset(uuid + 8, 0, PAN_DEVICE_UUID_SIZE - 8);
}

/*
 * 设备 LUID。kmod 把 LUID {DWORD LowPart; LONG HighPart} 按内存序读成 u64
 * （src/panfrost/lib/kmod/pan_wddm_kmod.c 的 luid_to_u64），PanVK 把这 8 字节原样
 * 拷进 deviceLUID（src/panfrost/vulkan/panvk_physical_device.c 的
 * panvk_physical_device_init）。
 * 这里按小端逐字节写，得到的 8 字节与 PanVK 的 deviceLUID 相同。
 */
static inline void
panfrost_luid_fill(uint64_t luid, uint8_t out[PAN_DEVICE_LUID_SIZE])
{
   for (unsigned i = 0; i < PAN_DEVICE_LUID_SIZE; i++)
      out[i] = (uint8_t)((luid >> (8 * i)) & 0xff);
}

/*
 * LUID 是否有效。0 表示这个内核设备对象不走 WDDM 后端，没有适配器 LUID 可报；
 * 真正的适配器 LUID 不会是全零（src/panfrost/lib/kmod/pan_wddm_kmod.h 的
 * pan_wddm_kmod_dev_create）。
 * 屏是否报 LUID、节点掩码取几，都只按这一个判定，两者不会不一致。
 */
static inline bool
panfrost_luid_valid(uint64_t luid)
{
   return luid != 0;
}

/*
 * 设备节点掩码（CL_DEVICE_NODE_MASK_KHR，对应 Vulkan 的 deviceNodeMask）。
 * LUID 有效时掩码必须恰有一位为 1，这一位是设备在适配器里的节点号；OpenCL
 * 一致性测试按这一条判 [参考: OpenCL-CTS
 * test_conformance/computeinfo/device_uuid.cpp]。LUID 无效时掩码没有
 * 意义，按 0 报。本适配器只有一个 GPU 节点（节点 0），所以有效时是 1，与 PanVK
 * 写的 deviceNodeMask 同值
 * （src/panfrost/vulkan/panvk_physical_device.c 的 panvk_physical_device_init）。
 */
static inline uint32_t
panfrost_device_node_mask(uint64_t luid)
{
   return panfrost_luid_valid(luid) ? 1u : 0u;
}

/*
 * 算驱动 UUID 的串：mesa 版本号与提交号直接相接。提交号取不到时
 * （MESA_GIT_SHA1 为空串）串里只剩版本号，同一版本的构建仍得到同一个 UUID。
 *
 * 串的组成、为什么不含编译时刻、两侧为什么必须同一串，见
 * src/panfrost/lib/pan_driver_uuid.h 的文件头。实现也只有一个：那里是
 * pan_driver_uuid_string，这里转调它。
 */
static inline void
panfrost_driver_id_string(char *out, size_t out_size, const char *version,
                          const char *git_sha)
{
   pan_driver_uuid_string(out, out_size, version, git_sha);
}

/* 驱动 UUID 取摘要的前 16 字节，与 freedreno 的取法相同
 * （src/freedreno/common/freedreno_uuid.c 的 fd_get_driver_uuid）。
 *
 * 摘要由调用方用 mesa 的 _mesa_sha1_compute 算出。这个 API 在本版 mesa 里算的
 * 是 BLAKE3，共 32 字节（SHA1_DIGEST_LENGTH 等于 BLAKE3_KEY_LEN）
 * （src/util/sha1/sha1.h）。名字仍叫 sha1 是历史原因。这里只取前 16
 * 字节，因此参数不写数组长度，避免本头文件依赖 mesa 的头。
 * 改算法不影响用途：驱动 UUID 只要求同一棵树算出同一个值，不要求与外部工具一致。
 *
 * 实现在 src/panfrost/lib/pan_driver_uuid.h 的 pan_driver_uuid_fill，PanVK 一侧
 * 调同一个。 */
static inline void
panfrost_driver_uuid_fill(const uint8_t *digest,
                          uint8_t uuid[PAN_DEVICE_UUID_SIZE])
{
   pan_driver_uuid_fill(digest, uuid);
}

#endif /* PAN_DEVICE_ID_H */
