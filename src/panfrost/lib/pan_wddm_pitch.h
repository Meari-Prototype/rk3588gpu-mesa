/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * WDDM 共享的单级线性表面的行距与大小（pan_wddm_shared_linear_pitch）。
 * D3D 用户态驱动建共享线性纹理（Gallium 的 pan_resource_wddm.c，经 pan_resource_layout.h）
 * 与 PanVK 导入共享线性图像（panvk_image_mod_rules.h）用同一份规则。
 *
 * 纯函数，只依赖标准头，C 与 C++ 都能包含；Linux 来宾档的 PanVK 也编它。
 */
// 文档：D3D-GAL-PANF

#ifndef PAN_WDDM_PITCH_H
#define PAN_WDDM_PITCH_H

#include <stdbool.h>
#include <stdint.h>

/* ---- WDDM 共享的单级线性表面 ----------------------------------------------
 *
 * D3D 用户态驱动建单级、单层的共享线性纹理时，第 0 级的行距与分配大小按这一条
 * 规则定（Gallium 的 panfrost_wddm_shared_linear_layout 调它，再交显式布局核对；
 * PanVK 的 panvk_image_mod_rules_import_linear_pitch 导入共享线性图像时调同一份）：行距是一行块的字节数（util_format_get_stride）按 row_pitch_align 向上
 * 取整，行数是块行数（util_format_get_nblocksy），分配大小是两者之积。块压缩格式
 * 一行块覆盖 4 个像素行，按像素宽乘块字节、乘像素高会把行距与行数各多算 4 倍。
 * 对齐值由调用方给：显示路径要求扫描缓冲的行距是 256 字节的倍数，这个对齐属于
 * 内核与用户态的共享约定。
 * 返回 false 表示对齐值为 0 或结果超出 32 位行距。 */
static inline bool
pan_wddm_shared_linear_pitch(uint64_t row_bytes, uint32_t block_rows,
                             uint32_t row_pitch_align, uint32_t *out_pitch,
                             uint64_t *out_size)
{
   uint64_t pitch;

   if (row_pitch_align == 0)
      return false;
   pitch = (row_bytes + row_pitch_align - 1) / row_pitch_align * row_pitch_align;
   if (pitch == 0 || pitch > UINT32_MAX)
      return false;
   *out_pitch = (uint32_t)pitch;
   *out_size = pitch * block_rows;
   return true;
}

#endif /* PAN_WDDM_PITCH_H */
