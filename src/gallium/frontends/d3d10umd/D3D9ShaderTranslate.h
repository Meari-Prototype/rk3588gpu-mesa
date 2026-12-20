/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026 Ake Rehnman
 */
/*
 * 源自 ref/virtio-win-mesa（mesa 26.1.0 分叉）同名文件；中文注释是本项目的。
 * D3D9 着色器字节码到 TGSI 的翻译接口。
 * 文档：D9-SHD-XLAT
 */

#pragma once

#include "D3D9Private.h"

bool D3D9ShaderHasRuntimeFixedFunctionComment(const D3D9Object *shader);

/* 每新建一个着色器对象写一行关键行（开关同 RK_UMD_D3D9_TIMING）。stage 是
 * "VS"/"PS"/"GS"，object 是 CSO 或着色器对象，reason 是触发原因，key 与
 * old_key 是翻译键或辅助着色器缓存键的文本（old_key 为 NULL 时写 none）。
 * 前 64 次都写、之后每 256 次写一次，见 D3D9ShaderTranslate.cpp。 */
void D3D9LogNewShaderObject(const char *stage, const void *object,
                            const char *reason, const char *key,
                            const char *old_key);

HRESULT D3D9TranslateVertexShader(D3D9Device *device, D3D9Object *shader);
HRESULT D3D9TranslatePixelShader(D3D9Device *device, D3D9Object *shader);
/* varying_map 是当前像素着色器的 GENERIC 换槽表（D3D9Varying.h），输出按它取槽；
 * NULL 按空表。表与翻译键一起定变体。 */
HRESULT D3D9TranslateVertexShaderForState(D3D9Device *device,
                                          D3D9Object *shader,
                                          bool fog_enable,
                                          bool position_t,
                                          uint8_t clip_plane_mask,
                                          const struct d3d9_varying_map *varying_map);
HRESULT D3D9TranslatePixelShaderForState(D3D9Device *device,
                                         D3D9Object *shader,
                                         bool fog_enable,
                                         UINT fog_mode,
                                         bool zfog,
                                         uint8_t projected,
                                         uint32_t sampler_ps1xtypes,
                                         uint64_t sampler_type_overrides,
                                         uint16_t sampler_type_override_mask,
                                         uint16_t fetch4,
                                         uint16_t fetch4_ati1,
                                         uint16_t fetch4_projected_fallback,
                                         bool alpha_test_enable,
                                         UINT alpha_func);
