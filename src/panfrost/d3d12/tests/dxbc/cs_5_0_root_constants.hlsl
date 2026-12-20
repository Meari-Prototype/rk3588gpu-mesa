/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 常量缓冲 register(b0)，四个 uint。工作组 1×1×1。
// 配对根签名时按 4 个双字的根常量使用；加载结果写入 register(u0) 的原始 UAV。
// 与 DXIL 的 cs_root_constants 同形。
// 文档：D12-GSH-DXBC
cbuffer RootConstants : register(b0)
{
   uint c0;
   uint c1;
   uint c2;
   uint c3;
};

RWByteAddressBuffer u : register(u0);

[numthreads(1, 1, 1)]
void main()
{
   u.Store(0, c0 + c1 + c2 + c3);
}
