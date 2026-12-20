/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 放大着色器：一个工作组 1 个线程，把 4 字节的 payload（组号乘 4 加 7）交给
// DispatchMesh(2, 1, 1)。配对的网格段是 ms_payload。
// 文档：D12-DXIL-CONT
struct Payload {
   uint value;
};

groupshared Payload payload;

[numthreads(1, 1, 1)]
void main(uint gid : SV_GroupID)
{
   payload.value = gid * 4 + 7;
   DispatchMesh(2, 1, 1, payload);
}
