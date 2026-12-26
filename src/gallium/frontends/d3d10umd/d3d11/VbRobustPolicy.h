/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VbRobustPolicy.h --
 *    顶点缓冲越界取数的兜底口径：顶点缓冲后面挂多少零尾巴、一次绘制最远能取到
 *    第几个字节、这次取数落在哪个区间。
 *    纯逻辑：不依赖 WDK / D3D / gallium 头、不读全局状态。PC 单测直接
 *    #include（src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_vb_robust）。
 *
 *    D3D11 对越界取顶点是有定义的：功能规范 8.19.2 "Addressing Bounds" 说
 *    "Any calculated address that would fall out of bounds for a Buffer being
 *    accessed results in out-of-bounds behavior being invoked, where the return
 *    is 0"（原文 [SDK: ext-src\d3d11-functional-spec\
 *    D3D11_3_FunctionalSpec.htm 第 8.19.2 节]），缺的分量再按 19.1.3.3
 *    "Defaults for Missing Components" 补（A 或第 4 分量 = 1）。WebGL 1.0 的
 *    vertexAttribPointer + drawArrays/drawElements 同口径：越界取到的分量是 0
 *    （形如 0.2 的缓冲内容也接受，见 WebGL CTS 的
 *    sdk/tests/conformance/rendering/out-of-bounds-array-buffers.html 的顶点
 *    着色器）。
 *
 *    本栈上这条语义靠两段拼起来才成立：
 *      1. 描述符的边界（`Buffer` 描述符的 Size 取资源宽度减绑定偏移，见
 *         pan_cmdstream.c 的 panfrost_emit_vertex_buffers）；
 *      2. 缓冲尾部一段被映射的全零内存（本文件的 ZERO_TAIL_BYTES）。
 *    只有第 1 段不够：MalIG610 的 IA 不按描述符大小判越界（本单的板上读数：
 *    24 B 的属性缓冲、stride 16、顶点号到 1199 时，硬件直接读到缓冲之后
 *    19176 B 处，一次落在映射过的内存上返回垃圾（同一页判 fail，像素
 *    32,223,0,255），一次落在未映射页上打出页错误并杀掉组（page-klog.txt 的
 *    "E vm: unhandled page fault ... core 0 (shader) ... access READ"）。
 *    所以越界取数必须落在"确实映射着的、内容为 0 的"字节上。
 *
 *    零尾巴取 32 KiB 的来由：上面那一页的越界距离是 19176 B（= 16 × 1199 + 16
 *    − 24），取 32 KiB 盖住它，也给"越界一两个元素的常见情形"留足余量。这是
 *    有界的兜底，不是无界保证：越过零尾巴的取数（例如索引值上万而属性缓冲只有
 *    几十字节）仍然会读到别处，判定里单列一档，调用方按读数记一行。
 * 文档：D11-PIPE
 */

#ifndef D3D10UMD_VB_ROBUST_POLICY_H
#define D3D10UMD_VB_ROBUST_POLICY_H

#include <stdint.h>

namespace d3d10umd_vb {

/* 顶点缓冲后面的全零尾巴的字节数。见文件头"零尾巴取 32 KiB 的来由"。 */
enum { ZERO_TAIL_BYTES = 32u * 1024u };

/* 建资源时交给屏的宽度：D3D 的字节数加上零尾巴。D3D11 的缓冲最多 32 位
 * [SDK: um/d3d10umddi.h 的 D3D10DDIARG_CREATERESOURCE.pMipInfoList[0].TexelWidth]，
 * 加上尾巴越过 32 位时饱和到 UINT32_MAX：屏按这个宽度建不出来就按建资源失败
 * 走（E_OUTOFMEMORY），不会给出一个比请求小的资源。 */
static inline unsigned
DescriptorBytes(uint64_t d3d_bytes, unsigned tail_bytes)
{
   const uint64_t want = d3d_bytes + (uint64_t)tail_bytes;

   if (want > 0xFFFFFFFFull)
      return 0xFFFFFFFFu;
   return (unsigned)want;
}

/* DescriptorBytes 的反推：资源里挂了多少零尾巴，D3D 那一侧的字节数就是资源
 * 宽度减多少（tail_bytes 传 0 时原样返回）。极少数到 0。
 * 这条反推支撑"尾巴对 D3D 不可见"这个不变式：D3D10UMD 建缓冲时把结果存进
 * Resource 的 d3d_bytes，Map、UpdateSubresource（无 box 的整资源）、
 * ResourceCopyRegion（无源 box）、索引范围校验一律读那一份，别处不再出现
 * `width0` 当应用可见字节数的用法。 */
static inline unsigned
D3dBytesFromResourceBytes(unsigned resource_bytes, unsigned tail_bytes)
{
   if (tail_bytes == 0)
      return resource_bytes;
   if (resource_bytes <= tail_bytes)
      return 0;
   return resource_bytes - tail_bytes;
}

/* 流输出目标（SO）在绑定偏移 offset 处的逻辑可写长度：按 D3D 可见字节数
 * d3d_bytes 扣掉偏移，零尾巴不算；偏移到达或越过末尾时为 0，不让减法下溢。
 * Shader.cpp 的 SoSetTargets 用它当 pipe_stream_output_target 的 buffer_size
 * （不在 0 偏移处建目标时再传非零 offset）。 */
static inline unsigned
SoTargetBufferSize(uint32_t d3d_bytes, uint32_t offset)
{
   if (offset >= d3d_bytes)
      return 0;
   return d3d_bytes - offset;
}

/* 一次绘制在这个顶点缓冲上最远的取数位置（不含，即最后一个字节的下一字节）：
 *     offset + (first + count - 1) * stride + element_bytes
 * offset/stride/element_bytes 取自绑定与输入布局，first/count 是本次绘制的顶点
 * 范围。带索引的绘制里顶点号来自索引值：前端拿不到索引内容时按"索引值最大"
 * 传（2^32−1 会饱和），拿得到时传 max_index + 1。
 * 全部按 64 位算：32 位输入的乘积可以超出 32 位，溢出时饱和到 UINT64_MAX。 */
static inline uint64_t
FarthestFetch(uint32_t offset, uint32_t stride, uint64_t first, uint64_t count,
              uint32_t element_bytes)
{
   if (count == 0)
      return (uint64_t)offset + (uint64_t)element_bytes;

   const uint64_t last = first + count - 1;

   /* last * stride 与加法都按饱和算，不靠 64 位回绕 */
   if (stride != 0 && last > (UINT64_MAX / stride))
      return UINT64_MAX;

   const uint64_t span = last * stride;

   if (span > UINT64_MAX - (uint64_t)offset - (uint64_t)element_bytes)
      return UINT64_MAX;
   return span + (uint64_t)offset + (uint64_t)element_bytes;
}

/* 一次取数落在哪里。 */
enum FetchVerdict {
   /* 全部落在 D3D 缓冲之内：正常路径，不动任何东西。 */
   FETCH_IN_BOUNDS = 0,
   /* 越过缓冲末尾，但落在零尾巴里：硬件读到的是映射过的 0，满足"越界返回 0"
    * 且不产生页错误。 */
   FETCH_TAIL_COVERS = 1,
   /* 越过零尾巴：硬件会读到这块缓冲之外别的东西（可能是未映射页 → 页错误杀
    * 组）。调用方按读数记一行，并可按需收紧绘制范围。 */
   FETCH_BEYOND_TAIL = 2,
};

/* 判一次取数。d3d_bytes 是 D3D 那一侧的缓冲字节数（不含尾巴），tail_bytes 是
 * 这块资源实际带的尾巴（没挂尾巴时传 0），其余同 FarthestFetch。 */
static inline FetchVerdict
Judge(uint64_t d3d_bytes, unsigned tail_bytes, uint32_t offset, uint32_t stride,
      uint64_t first, uint64_t count, uint32_t element_bytes)
{
   const uint64_t farthest =
      FarthestFetch(offset, stride, first, count, element_bytes);

   if (farthest <= d3d_bytes)
      return FETCH_IN_BOUNDS;
   if (farthest <= d3d_bytes + (uint64_t)tail_bytes)
      return FETCH_TAIL_COVERS;
   return FETCH_BEYOND_TAIL;
}

/* 判定名（日志与单测用）。 */
static inline const char *
FetchVerdictName(FetchVerdict verdict)
{
   switch (verdict) {
   case FETCH_IN_BOUNDS:
      return "in bounds";
   case FETCH_TAIL_COVERS:
      return "tail covers";
   case FETCH_BEYOND_TAIL:
      return "beyond tail";
   }
   return "?";
}

} /* namespace d3d10umd_vb */

#endif /* D3D10UMD_VB_ROBUST_POLICY_H */
