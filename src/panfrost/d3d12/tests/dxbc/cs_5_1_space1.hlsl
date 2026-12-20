/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 资源空间 1 的原始 UAV 与常量缓冲，register(u0, space1) 与 register(b0, space1)。
// 工作组 1×1×1。SM 5.1 的资源空间号由 fxc 写进 dcl_* 指令的最后一个立即数，
// 不新增容器部件。配对根签名时按空间 1 的根 UAV 与根 CBV 使用。
// 文档：D12-GSH-DXBC
RWByteAddressBuffer u : register(u0, space1);

cbuffer SpaceOne : register(b0, space1)
{
   uint value;
};

[numthreads(1, 1, 1)]
void main()
{
   u.Store(0, value + 1u);
}
