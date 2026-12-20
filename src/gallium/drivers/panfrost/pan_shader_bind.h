/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_shader_bind.h -- 删除着色器 CSO 前判断某个阶段是否还绑着它。
 *
 * D3D9 前端的绘制失败路径与效果框架的释放次序不能保证
 * "先解绑再删"。删掉还绑着的 CSO 会把 panfrost_context 的 uncompiled[] /
 * prog[] 留成悬空指针：下一次绘制按 prog[st]->info 发描述符或取纹理数，
 * 读的是已释放的变体（开发板 Instancing / SkinnedMesh 的 c0000005 落在
 * panfrost_update_shader_state 与 panfrost_emit_texture_descriptors 的 info
 * 读取上）。判定收在这里，panfrost_delete_shader_state 与单测
 * pan_shader_forget_test.c 调同一份。
 *
 * 只收不依赖 gallium / Windows 头的判定，测试直接 include 本文件。
 */
// 文档：D3D-GAL-PANF

#ifndef PAN_SHADER_BIND_H
#define PAN_SHADER_BIND_H

#include <stdbool.h>
#include <stddef.h>

/* uncompiled 是该阶段当前绑定的 CSO；prog 是该阶段编译好的变体，落在被删
 * CSO 的变体数组 [variants_data, variants_data + variants_bytes) 里也算还
 * 绑着（变体数组随 CSO 一起释放，留着指针就是释放后使用）。variants_bytes
 * 为 0 表示 CSO 没有变体数组（几何着色器走 so->gs，不在这里）。 */
static inline bool
panfrost_shader_slot_bound_to(const void *uncompiled, const void *prog,
                              const void *cso, const void *variants_data,
                              size_t variants_bytes)
{
   if (cso && uncompiled == cso)
      return true;

   if (prog && variants_data && variants_bytes) {
      const char *p = (const char *)prog;
      const char *begin = (const char *)variants_data;
      const char *end = begin + variants_bytes;
      if (p >= begin && p < end)
         return true;
   }

   return false;
}

#endif /* PAN_SHADER_BIND_H */
