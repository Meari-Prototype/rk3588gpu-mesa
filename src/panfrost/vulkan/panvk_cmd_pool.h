/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_POOL_H
#define PANVK_CMD_POOL_H

#include "vk_command_pool.h"

#include "panvk_mempool.h"

struct panvk_cmd_pool {
   struct vk_command_pool vk;
   struct panvk_bo_pool cs_bo_pool;
   struct panvk_bo_pool desc_bo_pool;
   struct panvk_bo_pool varying_bo_pool;
   struct panvk_bo_pool tls_bo_pool;
   struct panvk_bo_pool tls_big_bo_pool;
   /* rk3588gpu-win：命令流池与描述符池超过 64 KiB slab 的大块缓存（原先
    * big_bo_pool 传 NULL、每次 reset 逐块 unref 销毁）。同样带栅栏快照判定。 */
   struct panvk_bo_pool cs_big_bo_pool;
   struct panvk_bo_pool desc_big_bo_pool;
   struct list_head push_sets;

   /* rk3588gpu-win：本池各命令缓冲共用的 TLS（线程栈）块，只增不减。CSF 才用，
    * 理由见 csf/panvk_vX_cmd_buffer.c 的 get_shared_tls() */
   struct panvk_priv_bo *shared_tls;
};

VK_DEFINE_NONDISP_HANDLE_CASTS(panvk_cmd_pool, vk.base, VkCommandPool,
                               VK_OBJECT_TYPE_COMMAND_POOL)

struct panvk_cmd_pool_obj {
   struct list_head node;
};

#endif
