/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-TESS-TLS

#include "panvk_tls_layout.h"

#include <string.h>

#include "util/log.h"
#include "util/os_misc.h"
#include "util/u_call_once.h"

/* rk3588gpu-win：TLS 诊断与实例数覆盖的两个环境变量，第一次用到时各读一次，进程内
 * 复用。两者缺省都不起作用；设了才各写一行，说明取到的值。 */
static struct panvk_tls_env tls_env;

static util_once_flag tls_env_once = UTIL_ONCE_FLAG_INIT;

static void
panvk_tls_env_init(void)
{
   const char *diag = os_get_option("RK_VK_TESS_DIAG");
   const char *inst = os_get_option("RK_VK_TLS_INSTANCES_PER_CORE");
   const char *diag_all = os_get_option("RK_VK_TLS_DIAG_ALL");

   tls_env.tess_diag = panvk_tls_parse_diag_env(diag);
   tls_env.diag_all = panvk_tls_parse_diag_all_env(diag_all);
   if (tls_env.diag_all) {
      mesa_logi("panvk: RK_VK_TLS_DIAG_ALL=1: every handed-out TLS and WLS block "
                "and every GPU VA allocation is logged, without the first-16 "
                "and every-1024th sampling; a page fault address can then be "
                "matched against the block that was handed out%s",
                tls_env.tess_diag ? "" : " (RK_VK_TESS_DIAG is not set, so the "
                                          "TLS/WLS block lines are still off)");
   }
   if (tls_env.tess_diag) {
      mesa_logi("panvk: RK_VK_TESS_DIAG=%u: each command buffer that uses TLS "
                "logs its TLS address, size and per-core regions at "
                "vkEndCommandBuffer, and each direct tessellation draw logs "
                "its buffer addresses and sizes%s",
                tls_env.tess_diag,
                tls_env.tess_diag >= 2
                   ? "; each direct tessellation draw also copies the "
                     "tessellator output (heap descriptor, output draw, "
                     "counts, coordinate allocations, poly_tess_params, "
                     "first 2 KiB of the heap) before rasterization and logs "
                     "it when the command buffer is reset or destroyed"
                   : "");
   } else if (diag != NULL && diag[0] != '\0' && strcmp(diag, "0") != 0) {
      mesa_logw("panvk: RK_VK_TESS_DIAG=\"%s\" ignored: only 0, 1 and 2 are "
                "accepted", diag);
   }

   switch (panvk_tls_parse_instances_env(inst, &tls_env.instances_override)) {
   case PANVK_TLS_INSTANCES_ENV_OK:
      mesa_logi("panvk: RK_VK_TLS_INSTANCES_PER_CORE=%u overrides the TLS "
                "instances per core used to size the shared TLS",
                tls_env.instances_override);
      break;
   case PANVK_TLS_INSTANCES_ENV_INVALID:
      mesa_logw("panvk: RK_VK_TLS_INSTANCES_PER_CORE=\"%s\" ignored: not a "
                "decimal integer in [1, %u]; the shared TLS keeps the default "
                "instances per core",
                inst, PANVK_TLS_INSTANCES_ENV_MAX);
      break;
   case PANVK_TLS_INSTANCES_ENV_UNSET:
   default:
      break;
   }
}

const struct panvk_tls_env *
panvk_tls_env(void)
{
   util_call_once(&tls_env_once, panvk_tls_env_init);
   return &tls_env;
}
