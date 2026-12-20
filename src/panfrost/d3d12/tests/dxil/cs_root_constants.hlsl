/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 常量缓冲 register(b0, space0)，四个 uint。工作组 1×1×1。
// 配对根签名时按 4 个双字的根常量使用。
// 加载结果写入 register(u0, space0) 的原始 UAV。
// 当加载结果没有写入 UAV 时，dxc 不保留这个常量缓冲。
// 文档：D12-DXIL-CONT
cbuffer RootConstants : register(b0, space0)
{
   uint c0;
   uint c1;
   uint c2;
   uint c3;
};

RWByteAddressBuffer u : register(u0, space0);

[numthreads(1, 1, 1)]
void main()
{
   u.Store(0, c0 + c1 + c2 + c3);
}
