/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 计算语料：空计算着色器。没有资源，fxc 为计算着色器写出两组空的
// ISGN/OSGN 部件（条目数 0），DDI 形式的两组签名也都是 0 项。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

[numthreads(1, 1, 1)]
void main()
{
}
