/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * GsStreamPolicy.h --
 *    11.0 建带流输出的几何着色器（CreateGeometryShaderWithStreamOutput11_1）
 *    的多流声明判定。
 *    纯逻辑：不依赖 WDK / D3D / gallium 头、不读全局状态。PC 单测直接
 *    #include（src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_gs_stream）。
 *
 *    D3D11 的声明（D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT）比 10.x
 *    的多三样 [SDK: um/d3d10umddi.h 的 D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT]：
 *      - 每条输出声明一个流号（0..3）；
 *      - 每个流输出缓冲一个步长（BufferStridesInBytes[NumStrides]，字节）；
 *      - RasterizedStream：哪条流送去光栅化（0..3），或 ~0u = 都不光栅化
 *       （D3D11_SO_NO_RASTERIZED_STREAM）。
 *
 *    本驱动的上限：
 *      - 流与缓冲各 4 个，与 gallium 的 PIPE_MAX_SO_BUFFERS、NIR 的
 *        NIR_MAX_XFB_STREAMS 相同；
 *      - 被声明写到的缓冲槽必须有步长（槽号小于 NumStrides）：没有步长的
 *        缓冲按步长 0 算，写不进任何元素，与其他形状违规一样在这里拒；
 *      - 声明的缓冲槽号是 0..3，先核再作下标（空洞条目同样按槽累计分量，
 *        一并核）；
 *      - 步长不超过 2048 字节（D3D11_SO_BUFFER_MAX_STRIDE_IN_BYTES，功能规范
 *        14.1 节："Vertex stride to a given Buffer can be up to 2048 bytes"
 *        [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:12921-12922]），
 *        且按字节 4 对齐（D3D 的元素都是 dword 整数倍）。panfrost 的流输出
 *        降低按 nir_xfb_info 的 16 位字节步长寻址，收得下 2048 字节；
 *      - 同一个缓冲只收一条流。违反时两个流都按自己的偏移写同一个缓冲，
 *        写入互相覆盖，D3D 的运行时规则也是这样禁的。同一个缓冲收同一流
 *        的多条声明是正常写法（一条流的一个顶点写多个元素）。
 *      - RegisterIndex = 0xffffffff 的空洞条目不占输出、不写缓冲，不参与
 *        "同一缓冲只收一条流"的判定（与 10.x 填 pipe_stream_output_info 时
 *        跳过空洞一致）。
 *
 *    拒绝只写判定与取值；日志行与错误码（D3D10 的建着色器入口只能报
 *    E_OUTOFMEMORY）由调用方（Shader.cpp）给出。
 * 文档：D11-PIPE-GSIS
 */

#ifndef D3D10UMD_GS_STREAM_POLICY_H
#define D3D10UMD_GS_STREAM_POLICY_H

namespace d3d10umd_gsstream {

enum Constants : unsigned {
   MAX_STREAMS = 4u,            /* 0..3，与 gallium / NIR 一致 */
   MAX_BUFFERS = 4u,            /* 流输出缓冲槽 0..3（PIPE_MAX_SO_BUFFERS） */
   NO_RASTERIZED_STREAM = 0xFFFFFFFFu,   /* D3D11_SO_NO_RASTERIZED_STREAM */
   HOLE_REGISTER_INDEX = 0xFFFFFFFFu,    /* 声明的空洞条目 */
   MAX_STRIDE_DWORDS = 512u,    /* 2048 字节（D3D11_SO_BUFFER_MAX_STRIDE_IN_BYTES），按 dword */
};

enum Verdict {
   GS_DECL_OK = 0,
   GS_DECL_REJECT_STREAM,        /* 条目的流号超出 0..3 */
   GS_DECL_REJECT_BUFFER_SHARED, /* 两条不同的流写同一个缓冲槽 */
   GS_DECL_REJECT_RASTERIZED,    /* RasterizedStream 不是 0..3 也不是 ~0u */
   GS_DECL_REJECT_NUM_STRIDES,   /* 步长条数超过 4 */
   GS_DECL_REJECT_NO_STRIDE,     /* 被写的缓冲槽没有步长（槽号 ≥ NumStrides） */
   GS_DECL_REJECT_STRIDE,        /* 被写缓冲的步长 0 / 非 4 倍数 / 超 2048 字节 */
   GS_DECL_REJECT_SLOT,          /* 条目的缓冲槽号超出 0..3 */
};

/* 一条输出声明里参与判定的三个字段，取值与
 * D3D11DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY 的同名成员一致；Shader.cpp 的
 * 共用建着色器实现也从它按条读流号（只读 stream 成员）。 */
struct DeclEntry {
   unsigned stream;
   unsigned output_slot;
   unsigned register_index;
};

struct DeclVerdict {
   Verdict verdict;

   /* 出问题的取值（拒绝要写原因：写对象、字段与取值） */
   unsigned value;    /* 越界的流号 / RasterizedStream / 步长字节数 / 步长条数 / NumStrides */
   unsigned entry;    /* 越界流号、越界槽号与同缓冲两流时的条目号 */
   unsigned slot;     /* 同缓冲两流 / 槽无步长 / 步长坏 / 槽号越界时：缓冲槽 */
   unsigned stream_a; /* 同缓冲两流时：先到的一条 */
   unsigned stream_b; /* 同缓冲两流时：后到的一条 */
};

inline DeclVerdict
DeclOk(void)
{
   DeclVerdict v = {};
   v.verdict = GS_DECL_OK;
   return v;
}

/* 判定一条 11.x 声明。strides_bytes / num_strides 是
 * BufferStridesInBytes / NumStrides 原样传进来；条目数先由调用方按 API 的
 * 上限（512 条）核过再进来。判定的次序：逐条的流号、槽号与同缓冲单流，
 * 再 RasterizedStream，最后步长。 */
inline DeclVerdict
CheckDeclaration(const DeclEntry *entries, unsigned num_entries,
                 const unsigned *strides_bytes, unsigned num_strides,
                 unsigned rasterized_stream)
{
   DeclVerdict v = {};

   bool buffer_used[MAX_BUFFERS] = {};
   unsigned buffer_stream[MAX_BUFFERS] = {};

   for (unsigned i = 0; i < num_entries; ++i) {
      const DeclEntry *e = &entries[i];

      /* 条目的流号：D3D 只有 4 条流。越界不夹（夹小了顶点会写到别的流）。 */
      if (e->stream >= MAX_STREAMS) {
         v.verdict = GS_DECL_REJECT_STREAM;
         v.value = e->stream;
         v.entry = i;
         return v;
      }

      /* 缓冲槽号先于作下标核：下面两张表只有 4 项。空洞条目也核（调用方按槽
       * 累计空洞的分量）。 */
      if (e->output_slot >= MAX_BUFFERS) {
         v.verdict = GS_DECL_REJECT_SLOT;
         v.entry = i;
         v.slot = e->output_slot;
         return v;
      }

      if (e->register_index == HOLE_REGISTER_INDEX)
         continue;

      /* 同一缓冲只收一条流；同一条流的同缓冲多条声明放行。 */
      if (buffer_used[e->output_slot]) {
         if (buffer_stream[e->output_slot] != e->stream) {
            v.verdict = GS_DECL_REJECT_BUFFER_SHARED;
            v.entry = i;
            v.slot = e->output_slot;
            v.stream_a = buffer_stream[e->output_slot];
            v.stream_b = e->stream;
            return v;
         }
      } else {
         buffer_used[e->output_slot] = true;
         buffer_stream[e->output_slot] = e->stream;
      }
   }

   /* RasterizedStream：0..3 或 ~0u，越界回错写取值，不夹到合法值。 */
   if (rasterized_stream != NO_RASTERIZED_STREAM &&
       rasterized_stream >= MAX_STREAMS) {
      v.verdict = GS_DECL_REJECT_RASTERIZED;
      v.value = rasterized_stream;
      return v;
   }

   /* 步长数组：缓冲槽最多 4 个；被声明写到的缓冲必须有步长（槽号小于
    * NumStrides，没有就是步长 0，写不进任何元素——panfrost 的转换同样按
    * stride 0 拒，这里提前到与其他形状违规同层），步长非 0、4 的倍数、不超过
    * 2048 字节。没被写到的缓冲的步长不核（没人读它）。 */
   if (num_strides > MAX_BUFFERS) {
      v.verdict = GS_DECL_REJECT_NUM_STRIDES;
      v.value = num_strides;
      return v;
   }
   for (unsigned b = 0; b < MAX_BUFFERS; ++b) {
      if (!buffer_used[b])
         continue;
      if (b >= num_strides) {
         v.verdict = GS_DECL_REJECT_NO_STRIDE;
         v.slot = b;
         v.value = num_strides;
         return v;
      }
      if (strides_bytes[b] == 0 || (strides_bytes[b] & 3) != 0 ||
          strides_bytes[b] > MAX_STRIDE_DWORDS * 4) {
         v.verdict = GS_DECL_REJECT_STRIDE;
         v.slot = b;
         v.value = strides_bytes[b];
         return v;
      }
   }

   return DeclOk();
}

} /* namespace d3d10umd_gsstream */

#endif /* D3D10UMD_GS_STREAM_POLICY_H */
