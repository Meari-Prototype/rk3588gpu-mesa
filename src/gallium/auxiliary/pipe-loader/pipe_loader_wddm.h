/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pipe-loader 的 WDDM 后端里能脱离 Windows 的那几部分。
 *
 * 放在头文件里、写成 static inline，是为了单测能在 x64 host 档编：那一档既没有
 * panthor-win，也没有 panfrost 的 winsys 与 lib/kmod，包含本头的测试只靠标准库。
 * 探测、建屏这些真正碰 D3DKMT 的部分在 pipe_loader_wddm.c。
 */
// 文档：CMP-RCL-PROBE

#ifndef PIPE_LOADER_WDDM_H
#define PIPE_LOADER_WDDM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/*
 * 本后端报的驱动名，也是 rusticl 查 RUSTICL_ENABLE 名单用的键（device.rs 的
 * get_enabled_devs 与 default_devs）。名单在 Rust 侧另写了一份同一个串：
 * 改名要同时改这里与那里，否则探测出来的设备一个也不会被启用。
 */
#define PIPE_LOADER_WDDM_DRIVER_NAME "panfrost"

/* 探测失败在哪一步。顺序就是建屏的次序；日志按这张表写步骤名。 */
enum pipe_loader_wddm_step {
   PIPE_LOADER_WDDM_STEP_KMOD_DEV = 0, /* pan_wddm_kmod_dev_create */
   PIPE_LOADER_WDDM_STEP_DRICONF,      /* 选项信息没解析出来（config->options_info） */
   PIPE_LOADER_WDDM_STEP_SCREEN_CREATE,/* panfrost_wddm_screen_create */
   PIPE_LOADER_WDDM_STEP_COUNT,
};

static inline const char *
pipe_loader_wddm_step_name(enum pipe_loader_wddm_step step)
{
   switch (step) {
   case PIPE_LOADER_WDDM_STEP_KMOD_DEV:
      return "kmod_dev";
   case PIPE_LOADER_WDDM_STEP_DRICONF:
      return "driconf";
   case PIPE_LOADER_WDDM_STEP_SCREEN_CREATE:
      return "screen_create";
   default:
      return "unknown";
   }
}

/*
 * 本后端为哪些驱动名出设备（今天只有 panfrost）。名字不在表里就一个设备也不出：
 * 调用方按 driver_name 查名单，名字对不上等于没探测到。
 */
static inline bool
pipe_loader_wddm_driver_supported(const char *driver_name)
{
   static const char *const supported[] = {
      PIPE_LOADER_WDDM_DRIVER_NAME,
   };

   if (!driver_name)
      return false;
   for (unsigned i = 0; i < sizeof(supported) / sizeof(supported[0]); i++) {
      if (strcmp(driver_name, supported[i]) == 0)
         return true;
   }
   return false;
}

/*
 * 失败日志行的正文（不含换行）。rc 是该步自己的结果折算成 int：kmod_dev 与
 * screen_create 返回 NULL 记 -1；driconf 的选项信息为空记 0。返回 snprintf 的值
 * （截断时大于等于 size）。
 */
static inline int
pipe_loader_wddm_format_failure(char *buf, size_t size, uint64_t luid,
                                enum pipe_loader_wddm_step step, int rc)
{
   return snprintf(buf, size,
                   "pipe_loader_wddm: probe failed: luid=0x%016llx step=%s rc=%d "
                   "(logged once per step; later ones are only counted)",
                   (unsigned long long)luid, pipe_loader_wddm_step_name(step), rc);
}

#endif /* PIPE_LOADER_WDDM_H */
