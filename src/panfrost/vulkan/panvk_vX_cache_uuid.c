/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-CC-DISK

/*
 * 本架构的着色器序列化布局快照。panvk_CreateInstance 把五个架构的快照都计入
 * driver_build_sha。快照的内容与维护要求见 panvk_cache_uuid.h。
 */

#include "panvk_cache_uuid.h"

const struct panvk_shader_layout_snapshot *
panvk_per_arch(shader_layout_snapshot)(void)
{
   return panvk_shader_layout_compiled();
}
