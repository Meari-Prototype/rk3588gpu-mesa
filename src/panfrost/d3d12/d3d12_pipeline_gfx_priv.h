/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 图形管线状态两份实现文件（d3d12_pipeline_gfx.c 与 d3d12_pipeline_gfx_check.c）之间
 * 的内部接口（模块文档 rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）。只给
 * 这两份 .c 包含；对外的对象内容、所有权与返回码见 d3d12_pipeline_gfx.h。
 *
 * 文档：D12-PSO-GPSO
 */

#ifndef D3D12_PIPELINE_GFX_PRIV_H
#define D3D12_PIPELINE_GFX_PRIV_H

#include <stdbool.h>

#include "d3d12_device.h"

/* 取内部逻辑设备的图形能力：后端不在、没有 gfx_caps 入口或它回假时为假。两个
 * 入口（校验与建立）用同一份。 */
static inline bool
gfx_caps_read(struct d3d12_device *dev, struct d3d12_gfx_caps *out)
{
   return dev != NULL && dev->backend != NULL &&
          dev->backend->gfx_caps != NULL && dev->backend->gfx_caps(dev, out);
}

#endif /* D3D12_PIPELINE_GFX_PRIV_H */
