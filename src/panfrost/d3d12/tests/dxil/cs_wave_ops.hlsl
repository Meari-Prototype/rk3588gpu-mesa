/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 波操作与四元组操作的全集语料（D3D12 的 Wave* 与 Quad* 内建函数）。
// 每个入口把每一项的结果写进 register(u0, space0) 的原始 UAV：结果不被写出时
// dxc 会把这项内建函数删掉，语料就覆盖不到它。每线程占 256 字节，线程号由
// 工作组位置算出，各线程的区间不重叠。
//
// 三个计算入口按元素类型分开（32 位、16 位、64 位）；两个四元组入口按 6.6 的
// 四元组语义，32 位与 16 位一组、64 位一组。16 位的三种元素类型（uint16_t、
// int16_t、half）只在按 -enable-16bit-types 编时认得出，用到它们的两个入口由
// 生成器加 -DSM6_WAVE_16BIT 才编。入口名与 gen_dxil_corpus.py 的条目一一对应。
// 文档：D12-DXIL-CONT

// 64 位结果写两个槽：低 32 位与高 32 位各一个。两半都用到，编译器不能把
// 运算窄化成 32 位。
void store64_u(RWByteAddressBuffer u, uint at, uint64_t value)
{
   u.Store(at, (uint)value);
   u.Store(at + 4, (uint)(value >> 32));
}

void store64_i(RWByteAddressBuffer u, uint at, int64_t value)
{
   u.Store(at, (uint)value);
   u.Store(at + 4, (uint)((uint64_t)value >> 32));
}

// 全部结果写进这一个原始 UAV。
RWByteAddressBuffer u : register(u0, space0);

// 32 位元素：uint、int、float 各一组，加前缀、读线程与多前缀的项。
[numthreads(8, 8, 1)]
void sm6_wave_ops32(uint3 id : SV_GroupThreadID)
{
   uint at = (id.y * 8u + id.x) * 256u;
   uint uv = id.x + id.y;
   int iv = (int)uv - 8;
   float fv = (float)uv * 0.5f;
   bool bv = uv < 32u;
   uint4 mask = WaveActiveBallot(bv);

   // uint：算术、位运算、表决、计数。
   u.Store(at + 0, WaveActiveSum(uv));
   u.Store(at + 4, WaveActiveProduct(uv));
   u.Store(at + 8, WaveActiveMin(uv));
   u.Store(at + 12, WaveActiveMax(uv));
   u.Store(at + 16, WaveActiveBitAnd(uv));
   u.Store(at + 20, WaveActiveBitOr(uv));
   u.Store(at + 24, WaveActiveBitXor(uv));
   u.Store(at + 28, (uint)WaveActiveAllEqual(uv));
   u.Store(at + 32, (uint)WaveActiveAnyTrue(bv));
   u.Store(at + 36, (uint)WaveActiveAllTrue(bv));
   u.Store(at + 40, mask.x);
   u.Store(at + 44, mask.y);
   u.Store(at + 48, mask.z);
   u.Store(at + 52, mask.w);
   u.Store(at + 56, WaveActiveCountBits(bv));

   // int：同一组运算与表决。位运算的内建只接受无符号类型，有符号的取值按
   // 无符号做（D3D 对这两类的位模式相同）。
   u.Store(at + 60, (uint)WaveActiveSum(iv));
   u.Store(at + 64, (uint)WaveActiveProduct(iv));
   u.Store(at + 68, (uint)WaveActiveMin(iv));
   u.Store(at + 72, (uint)WaveActiveMax(iv));
   u.Store(at + 76, WaveActiveBitAnd((uint)iv));
   u.Store(at + 80, WaveActiveBitOr((uint)iv));
   u.Store(at + 84, WaveActiveBitXor((uint)iv));
   u.Store(at + 88, (uint)WaveActiveAllEqual(iv));
   u.Store(at + 92, (uint)WaveActiveAnyTrue(iv > 0));
   u.Store(at + 96, (uint)WaveActiveAllTrue(iv >= 0));

   // float：算术与表决（位运算不适用于浮点）。
   u.Store(at + 100, (uint)WaveActiveSum(fv));
   u.Store(at + 104, (uint)WaveActiveProduct(fv));
   u.Store(at + 108, (uint)WaveActiveMin(fv));
   u.Store(at + 112, (uint)WaveActiveMax(fv));
   u.Store(at + 116, (uint)WaveActiveAllEqual(fv));
   u.Store(at + 120, (uint)WaveActiveAnyTrue(fv > 0.0f));
   u.Store(at + 124, (uint)WaveActiveAllTrue(fv >= 0.0f));

   // 前缀运算：Sum、Product 与计数。
   u.Store(at + 128, WavePrefixSum(uv));
   u.Store(at + 132, (uint)WavePrefixProduct(iv));
   u.Store(at + 136, (uint)WavePrefixSum(fv));
   u.Store(at + 140, WavePrefixCountBits(bv));

   // 读线程：首线程、常量下标的读、按线程号算出的变量下标的读、首线程判定。
   u.Store(at + 144, WaveReadLaneFirst(uv));
   u.Store(at + 148, WaveReadLaneAt(uv, 3u));
   u.Store(at + 152, WaveReadLaneAt(uv, (id.x + id.y) % 8u));
   u.Store(at + 156, (uint)WaveIsFirstLane());

   // 多前缀：六项各一次。
   u.Store(at + 160, WaveMultiPrefixSum(uv, mask));
   u.Store(at + 164, (uint)WaveMultiPrefixProduct(iv, mask));
   u.Store(at + 168, WaveMultiPrefixBitAnd(uv, mask));
   u.Store(at + 172, WaveMultiPrefixBitOr(uv, mask));
   u.Store(at + 176, WaveMultiPrefixBitXor(uv, mask));
   u.Store(at + 180, WaveMultiPrefixCountBits(bv, mask));
}

// 16 位元素：uint16_t、int16_t、half 各一组。这三种类型只在按
// -enable-16bit-types 编时认得出，用到它们的两个入口（这份与 sm6_quad_ops）
// 由生成器加 -DSM6_WAVE_16BIT 才编；其余三份不加这个宏，也不加该选项。
#ifdef SM6_WAVE_16BIT
[numthreads(8, 8, 1)]
void sm6_wave_ops16(uint3 id : SV_GroupThreadID)
{
   uint at = (id.y * 8u + id.x) * 256u;
   uint16_t wv = (uint16_t)(id.x + id.y);
   int16_t sv = (int16_t)((int)(id.x + id.y) - 8);
   half hv = (half)((float)(id.x + id.y) * 0.5f);
   bool bv = id.x + id.y < 32u;
   uint4 mask = WaveActiveBallot(bv);

   // uint16_t：算术与表决、计数。位运算的内建没有 16 位重载（只有 32 位与
   // 64 位的无符号重载），这一组的位运算按加宽后的 uint 做。
   u.Store(at + 0, WaveActiveSum(wv));
   u.Store(at + 4, WaveActiveProduct(wv));
   u.Store(at + 8, WaveActiveMin(wv));
   u.Store(at + 12, WaveActiveMax(wv));
   u.Store(at + 16, WaveActiveBitAnd((uint)wv));
   u.Store(at + 20, WaveActiveBitOr((uint)wv));
   u.Store(at + 24, WaveActiveBitXor((uint)wv));
   u.Store(at + 28, (uint)WaveActiveAllEqual(wv));
   u.Store(at + 32, (uint)WaveActiveAnyTrue(bv));
   u.Store(at + 36, (uint)WaveActiveAllTrue(bv));
   u.Store(at + 40, WaveActiveCountBits(bv));

   // int16_t：同一组运算与表决。位运算同样按加宽后的 uint 做。
   u.Store(at + 44, (uint)WaveActiveSum(sv));
   u.Store(at + 48, (uint)WaveActiveProduct(sv));
   u.Store(at + 52, (uint)WaveActiveMin(sv));
   u.Store(at + 56, (uint)WaveActiveMax(sv));
   u.Store(at + 60, WaveActiveBitAnd((uint)sv));
   u.Store(at + 64, WaveActiveBitOr((uint)sv));
   u.Store(at + 68, WaveActiveBitXor((uint)sv));
   u.Store(at + 72, (uint)WaveActiveAllEqual(sv));
   u.Store(at + 76, (uint)WaveActiveAnyTrue(sv > 0));
   u.Store(at + 80, (uint)WaveActiveAllTrue(sv >= 0));

   // half：算术与表决（位运算不适用于浮点）。
   u.Store(at + 84, (uint)WaveActiveSum(hv));
   u.Store(at + 88, (uint)WaveActiveProduct(hv));
   u.Store(at + 92, (uint)WaveActiveMin(hv));
   u.Store(at + 96, (uint)WaveActiveMax(hv));
   u.Store(at + 100, (uint)WaveActiveAllEqual(hv));
   u.Store(at + 104, (uint)WaveActiveAnyTrue(hv > 0.0h));
   u.Store(at + 108, (uint)WaveActiveAllTrue(hv >= 0.0h));

   // 前缀运算：Sum、Product 与计数。
   u.Store(at + 112, WavePrefixSum(wv));
   u.Store(at + 116, (uint)WavePrefixProduct(sv));
   u.Store(at + 120, (uint)WavePrefixSum(hv));
   u.Store(at + 124, WavePrefixCountBits(bv));

   // 读线程：首线程、常量下标的读、变量下标的读、首线程判定。
   u.Store(at + 128, WaveReadLaneFirst(wv));
   u.Store(at + 132, WaveReadLaneAt(wv, 3u));
   u.Store(at + 136, WaveReadLaneAt(wv, (id.x + id.y) % 8u));
   u.Store(at + 140, (uint)WaveIsFirstLane());

   // 多前缀：六项各一次。位运算同样没有 16 位重载，按加宽后的 uint 做。
   u.Store(at + 144, WaveMultiPrefixSum(wv, mask));
   u.Store(at + 148, (uint)WaveMultiPrefixProduct(sv, mask));
   u.Store(at + 152, WaveMultiPrefixBitAnd((uint)wv, mask));
   u.Store(at + 156, WaveMultiPrefixBitOr((uint)wv, mask));
   u.Store(at + 160, WaveMultiPrefixBitXor((uint)wv, mask));
   u.Store(at + 164, WaveMultiPrefixCountBits(bv, mask));
}
#endif /* SM6_WAVE_16BIT */

// 64 位元素：uint64_t、int64_t 各一组。64 位的算术与位运算结果写两个槽。
[numthreads(8, 8, 1)]
void sm6_wave_ops64(uint3 id : SV_GroupThreadID)
{
   uint at = (id.y * 8u + id.x) * 256u;
   uint64_t qv = (uint64_t)(id.x + id.y) * 3u;
   int64_t qs = (int64_t)((int)(id.x + id.y) - 8);
   bool bv = id.x + id.y < 32u;
   uint4 mask = WaveActiveBallot(bv);

   // uint64_t：算术、位运算与表决。
   store64_u(u, at + 0, WaveActiveSum(qv));
   store64_u(u, at + 8, WaveActiveProduct(qv));
   store64_u(u, at + 16, WaveActiveMin(qv));
   store64_u(u, at + 24, WaveActiveMax(qv));
   store64_u(u, at + 32, WaveActiveBitAnd(qv));
   store64_u(u, at + 40, WaveActiveBitOr(qv));
   store64_u(u, at + 48, WaveActiveBitXor(qv));
   u.Store(at + 56, (uint)WaveActiveAllEqual(qv));
   u.Store(at + 60, (uint)WaveActiveAnyTrue(bv));
   u.Store(at + 64, (uint)WaveActiveAllTrue(bv));
   u.Store(at + 68, WaveActiveCountBits(bv));

   // int64_t：同一组运算与表决。位运算按无符号做，与上面 uint64_t 一组相同。
   store64_i(u, at + 72, WaveActiveSum(qs));
   store64_i(u, at + 80, WaveActiveProduct(qs));
   store64_i(u, at + 88, WaveActiveMin(qs));
   store64_i(u, at + 96, WaveActiveMax(qs));
   store64_u(u, at + 104, WaveActiveBitAnd((uint64_t)qs));
   store64_u(u, at + 112, WaveActiveBitOr((uint64_t)qs));
   store64_u(u, at + 120, WaveActiveBitXor((uint64_t)qs));
   u.Store(at + 128, (uint)WaveActiveAllEqual(qs));
   u.Store(at + 132, (uint)WaveActiveAnyTrue(qs > 0));
   u.Store(at + 136, (uint)WaveActiveAllTrue(qs >= 0));

   // 前缀运算：Sum、Product 与计数。
   store64_u(u, at + 140, WavePrefixSum(qv));
   store64_i(u, at + 148, WavePrefixProduct(qs));
   u.Store(at + 156, WavePrefixCountBits(bv));

   // 读线程：首线程、常量下标的读、变量下标的读、首线程判定。
   store64_u(u, at + 160, WaveReadLaneFirst(qv));
   store64_u(u, at + 168, WaveReadLaneAt(qv, 3u));
   store64_u(u, at + 176, WaveReadLaneAt(qv, (id.x + id.y) % 8u));
   u.Store(at + 184, (uint)WaveIsFirstLane());

   // 多前缀：六项各一次。
   store64_u(u, at + 188, WaveMultiPrefixSum(qv, mask));
   store64_i(u, at + 196, WaveMultiPrefixProduct(qs, mask));
   store64_u(u, at + 204, WaveMultiPrefixBitAnd(qv, mask));
   store64_u(u, at + 212, WaveMultiPrefixBitOr(qv, mask));
   store64_u(u, at + 220, WaveMultiPrefixBitXor(qv, mask));
   u.Store(at + 228, WaveMultiPrefixCountBits(bv, mask));
}

// 四元组操作（6.6）：32 位与 16 位各一组，另加 32 位与 16 位浮点。
#ifdef SM6_WAVE_16BIT
[numthreads(8, 8, 1)]
void sm6_quad_ops(uint3 id : SV_GroupThreadID)
{
   uint at = (id.y * 8u + id.x) * 256u;
   uint uv = id.x + id.y;
   uint16_t wv = (uint16_t)uv;
   float fv = (float)uv * 0.5f;
   half hv = (half)((float)uv * 0.5f);
   uint lane = (id.x + id.y) % 4u;

   // 32 位：三向读、常量下标与变量下标的按号读。
   u.Store(at + 0, QuadReadAcrossX(uv));
   u.Store(at + 4, QuadReadAcrossY(uv));
   u.Store(at + 8, QuadReadAcrossDiagonal(uv));
   u.Store(at + 12, QuadReadLaneAt(uv, 2u));
   u.Store(at + 16, QuadReadLaneAt(uv, lane));

   // 16 位：同一组读。
   u.Store(at + 20, (uint)QuadReadAcrossX(wv));
   u.Store(at + 24, (uint)QuadReadAcrossY(wv));
   u.Store(at + 28, (uint)QuadReadAcrossDiagonal(wv));
   u.Store(at + 32, (uint)QuadReadLaneAt(wv, 2u));
   u.Store(at + 36, (uint)QuadReadLaneAt(wv, lane));

   // 浮点的三向读各一次（32 位与 16 位）。
   u.Store(at + 40, (uint)QuadReadAcrossX(fv));
   u.Store(at + 44, (uint)QuadReadAcrossY(fv));
   u.Store(at + 48, (uint)QuadReadAcrossDiagonal(fv));
   u.Store(at + 52, (uint)QuadReadAcrossX(hv));
   u.Store(at + 56, (uint)QuadReadAcrossY(hv));
   u.Store(at + 60, (uint)QuadReadAcrossDiagonal(hv));
}
#endif /* SM6_WAVE_16BIT */

// 64 位四元组操作（6.6）。
[numthreads(8, 8, 1)]
void sm6_quad_ops64(uint3 id : SV_GroupThreadID)
{
   uint at = (id.y * 8u + id.x) * 256u;
   uint64_t qv = (uint64_t)(id.x + id.y) * 3u;
   uint lane = (id.x + id.y) % 4u;

   store64_u(u, at + 0, QuadReadAcrossX(qv));
   store64_u(u, at + 8, QuadReadAcrossY(qv));
   store64_u(u, at + 16, QuadReadAcrossDiagonal(qv));
   store64_u(u, at + 24, QuadReadLaneAt(qv, 2u));
   store64_u(u, at + 32, QuadReadLaneAt(qv, lane));
}
