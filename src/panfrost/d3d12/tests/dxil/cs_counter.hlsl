/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 包含计数器的结构化 UAV，register(u0, space0)。工作组 1×1×1。
// 文档：D12-DXIL-CONT
struct Rec
{
   uint v;
};

RWStructuredBuffer<Rec> buf : register(u0, space0);

[numthreads(1, 1, 1)]
void main()
{
   uint i;

   i = buf.IncrementCounter();
   buf[i].v = 1u;
}
