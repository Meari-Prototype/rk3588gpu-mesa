/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 入口函数名是 cs 的空函数：工作组 1×1×1，没有资源，与 cs_empty 只差入口名。
// DXIL 一侧的入口名 cs 与翻译库写进 SPIR-V 的 main 不同。
// 文档：D12-DXIL-CONT
[numthreads(1, 1, 1)]
void cs()
{
}
