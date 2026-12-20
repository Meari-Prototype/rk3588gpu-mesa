/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 常量缓冲 register(b0)，一个 uint。工作组 1×1×1。
// 配对根签名时按根 CBV 使用；加载结果写入 register(u0) 的原始 UAV。
// 与 DXIL 的 cs_root_cbv 同形。
// 文档：D12-GSH-DXBC
cbuffer RootCbv : register(b0)
{
   uint value;
};

RWByteAddressBuffer u : register(u0);

[numthreads(1, 1, 1)]
void main()
{
   u.Store(0, value);
}
