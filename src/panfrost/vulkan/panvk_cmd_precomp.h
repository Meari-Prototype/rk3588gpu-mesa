/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_PRECOMP_H
#define PANVK_CMD_PRECOMP_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include "genxml/gen_macros.h"
#include "util/simple_mtx.h"
#include "libpan_dgc.h"
#include "libpan_shaders.h"
#include "panvk_macros.h"

#include <stdbool.h>

struct panvk_cmd_buffer;

struct panvk_precomp_ctx {
   struct panvk_cmd_buffer *cmdbuf;

   /* rk3588gpu-win：置 true 时内核发到顶点/分块命令流（几何各段之间用的
    * libpan 内核）；false 是计算子队列，原有的调用点行为不变。不用子队列的枚举
    * 是因为这个头文件在 JM 与 CSF 两个架构目录下都要能编。 */
   bool use_vt_stream;
};

static inline struct panvk_precomp_ctx
panvk_per_arch(precomp_cs)(struct panvk_cmd_buffer *cmdbuf)
{
   return (struct panvk_precomp_ctx){.cmdbuf = cmdbuf};
}

/* rk3588gpu-win：发到顶点/分块命令流上。 */
static inline struct panvk_precomp_ctx
panvk_per_arch(precomp_vt)(struct panvk_cmd_buffer *cmdbuf)
{
   return (struct panvk_precomp_ctx){
      .cmdbuf = cmdbuf,
      .use_vt_stream = true,
   };
}

enum libpan_shaders_program;
void panvk_per_arch(dispatch_precomp)(struct panvk_precomp_ctx *ctx,
                                      struct panlib_precomp_grid grid,
                                      enum panlib_barrier barrier,
                                      enum libpan_shaders_program idx,
                                      void *data, size_t data_size);

#define MESA_DISPATCH_PRECOMP panvk_per_arch(dispatch_precomp)

#endif
