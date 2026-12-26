/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * IndirectDrawPolicy.h --
 *    绘制入口的纯判定：间接参数缓冲的偏移与范围、带索引的绘制取哪一块索引
 *    缓冲、全零索引缓冲的大小。
 *    纯逻辑：不依赖 WDK / D3D / gallium 头、不读全局状态。PC 单测直接
 *    #include（src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_indir_draw）。
 *
 *    DrawInstancedIndirect / DrawIndexedInstancedIndirect 把参数缓冲与字节偏移
 *    原样交给 gallium 的间接绘制（pipe_draw_indirect_info 的 buffer / offset），
 *    前端不读参数；参数由驱动读，驱动在 GPU 上读或在 draw_vbo 开头退到
 *    util_draw_indirect。缓冲里的结构与 gallium 约定的排布逐字段相同：
 *      - 非索引：D3D11_DRAW_INSTANCED_INDIRECT_ARGS（VertexCountPerInstance、
 *        InstanceCount、StartVertexLocation、StartInstanceLocation），16 字节；
 *      - 索引：D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS，多一个有符号的
 *        BaseVertexLocation，20 字节。
 *
 *    参数缓冲的两条拒绝规则（void 入口返回不了错误，调用方记原因后不画）：
 *      1. 偏移必须是 4 的倍数（入口名里的 AlignedByteOffsetForArgs；
 *         pipe_draw_indirect_info.offset 同一要求）；
 *      2. 从偏移起到缓冲尾要放下整个参数结构，否则越界。
 *
 *    对齐先于范围判：一个既不对齐又越界的偏移按对齐拒绝，日志里给出的是最容易
 *    改的那条原因。判定只看数值，句柄是否活着、是不是缓冲资源由调用方（Draw.cpp）
 *    先核。
 * 文档：D11-PIPE-INDIR
 */

#ifndef D3D10UMD_INDIRECT_DRAW_POLICY_H
#define D3D10UMD_INDIRECT_DRAW_POLICY_H

#include <stdint.h>

namespace d3d10umd_indir {

/* 参数结构的字数与字节偏移的粒度。两个结构分别与
 * D3D11_DRAW_INSTANCED_INDIRECT_ARGS / D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS
 * 的成员个数一致。 */
enum IndirectArgsGeometry {
   ARGS_WORDS_NONINDEXED = 4u,   /* 非索引：count, instance_count, start, start_instance */
   ARGS_WORDS_INDEXED = 5u,      /* 索引：多一个有符号的 BaseVertexLocation */
   ARGS_ALIGNMENT = 4u,          /* AlignedByteOffsetForArgs 的粒度 */
};

enum IndirVerdict {
   INDIR_OK = 0,
   INDIR_REJECT_ALIGN,   /* 偏移不是 4 的倍数 */
   INDIR_REJECT_RANGE,   /* 从偏移起放不下整个参数结构 */
};

inline const char *
IndirVerdictText(IndirVerdict v)
{
   switch (v) {
   case INDIR_REJECT_ALIGN:
      return "the byte offset is not a multiple of 4";
   case INDIR_REJECT_RANGE:
      return "the args structure does not fit between the offset and the end "
             "of the buffer";
   default:
      return "ok";
   }
}

/* 索引绘制读 5 个字，非索引读 4 个字。调用方按入口选。 */
inline unsigned
ArgsWordsFor(bool indexed)
{
   return indexed ? (unsigned)ARGS_WORDS_INDEXED : (unsigned)ARGS_WORDS_NONINDEXED;
}

/* buffer_bytes 是参数缓冲的字节数（pipe_resource 的 width0），offset 是 DDI 的
 * AlignedByteOffsetForArgs，indexed 选参数结构的字数。 */
inline IndirVerdict
CheckArgsRange(unsigned buffer_bytes, unsigned offset, bool indexed)
{
   if ((offset & (unsigned)(ARGS_ALIGNMENT - 1u)) != 0)
      return INDIR_REJECT_ALIGN;

   const unsigned need = ArgsWordsFor(indexed) * (unsigned)ARGS_ALIGNMENT;

   /* 先比 offset 再相减：offset 接近 0xFFFFFFFF 时相加会回绕，减法不会。 */
   if (offset > buffer_bytes || buffer_bytes - offset < need)
      return INDIR_REJECT_RANGE;

   return INDIR_OK;
}

/*
 * 全零索引缓冲。
 *
 * 带索引的绘制没绑索引缓冲时，每个索引读作 0：功能规范第 8.19 节规定越界的
 * 索引读返回 0，没绑缓冲时每次读都越界。gallium 的带索引绘制要一块真实的
 * 索引缓冲，前端造一块全零的 32 位索引缓冲交给 draw_vbo。全部索引都是 0，结果
 * 与起始索引无关，所以 draw.start 取 0，缓冲只按索引个数分配。
 *
 *   - 直接绘制：按 IndexCount 分配（ZeroIndexBufferBytes）。字节数按 64 位算，
 *     IndexCount 最大是 0xFFFFFFFF（D3D11_REQ_DRAWINDEXED_INDEX_COUNT_2_TO_EXP
 *     为 32），乘 4 在 32 位上会回绕。超过 ZERO_IB_MAX_BYTES 时不分配，调用方
 *     写原因后不画。上限取 D3D11_REQ_RESOURCE_SIZE_IN_MEGABYTES_EXPRESSION_A_TERM
 *     （128 MiB，每个设备都必须能建的最大资源），再大的全零缓冲多半分配失败，
 *     失败前还要先在主机上申请同样大的一块。
 *   - 间接绘制：索引个数在参数缓冲里，前端不读，按固定的 ZERO_IB_INDIRECT_BYTES
 *     分配。超出这块的索引读按第 8.19 节的越界规则返回 0，与绑着的索引缓冲越界
 *     时同一条规则，由驱动按缓冲大小处理（panfrost 把 width0 装进 IDVS 的
 *     INDEX_BUFFER_SIZE）。大小取一页：缓冲只需非空，取多大都同样依赖越界规则。
 */
enum ZeroIndexBufferGeometry {
   ZERO_IB_INDEX_BYTES = 4u,                      /* 32 位索引 */
   ZERO_IB_INDIRECT_BYTES = 4096u,                /* 间接绘制用的固定大小 */
};

/* 128 MiB，单位字节。放在 enum 外，避免依赖 enum 的底层类型宽度。 */
static const uint64_t ZERO_IB_MAX_BYTES = 128ull * 1024ull * 1024ull;

enum ZeroIbVerdict {
   ZERO_IB_OK = 0,
   ZERO_IB_EMPTY,       /* IndexCount 为 0：没有图元，不用分配也不画 */
   ZERO_IB_TOO_LARGE,   /* 字节数超过 ZERO_IB_MAX_BYTES */
};

inline const char *
ZeroIbVerdictText(ZeroIbVerdict v)
{
   switch (v) {
   case ZERO_IB_EMPTY:
      return "the index count is 0";
   case ZERO_IB_TOO_LARGE:
      return "the zero index buffer would exceed the 128 MiB resource size "
             "every device supports";
   default:
      return "ok";
   }
}

struct ZeroIbPlan {
   ZeroIbVerdict verdict;
   uint64_t bytes;      /* 要分配的字节数；verdict 不是 ZERO_IB_OK 时也填，供日志用 */
};

/* 直接绘制的全零索引缓冲：index_count 是 DDI 的 IndexCount /
 * IndexCountPerInstance。 */
inline ZeroIbPlan
ZeroIndexBufferBytes(uint32_t index_count)
{
   ZeroIbPlan p;
   p.bytes = (uint64_t)index_count * (uint64_t)ZERO_IB_INDEX_BYTES;
   if (index_count == 0)
      p.verdict = ZERO_IB_EMPTY;
   else if (p.bytes > ZERO_IB_MAX_BYTES)
      p.verdict = ZERO_IB_TOO_LARGE;
   else
      p.verdict = ZERO_IB_OK;
   return p;
}

/*
 * 带索引的间接绘制取哪一块索引缓冲。
 *
 * IaSetIndexBuffer 的字节偏移在直接绘制里换算成起始索引加到 draw.start 上；
 * 间接绘制的起始索引在参数缓冲里，gallium 的间接绘制没有地方放这个偏移：
 * pipe_draw_info 的索引缓冲只有资源、没有字节偏移，draw.start 被参数覆盖
 *（util_draw_indirect 用参数的第 3 字覆盖 draw.start，panfrost 的 GPU 路径把
 * 参数字装进 IDVS 的 INDEX_OFFSET）。所以偏移非 0 时，前端把索引缓冲从偏移起
 * 到尾的一段用 resource_copy_region 拷到一块新缓冲，再把新缓冲交给 draw_vbo：
 * 拷贝在 GPU 命令流里排在绘制之前，前端不读参数也不等 GPU；新缓冲的大小等于
 * 偏移之后剩下的字节数，驱动按它判越界，与原缓冲的越界边界相同。
 * [推断] 无参考：gallium 的其他前端没有"索引缓冲字节偏移 + 间接绘制"的
 * 组合（GL 的间接绘制没有这个偏移，Vulkan 在 vkCmdBindIndexBuffer 里带偏移），
 * 依据是上述两处对 draw.start 的处理。
 *
 * 四种结论：
 *   - 没绑索引缓冲：全零索引缓冲（大小见上一节）；
 *   - 偏移为 0：绑着的缓冲原样交；
 *   - 偏移小于缓冲字节数：拷贝偏移之后的 copy_bytes 字节；
 *   - 偏移不小于缓冲字节数：每次读都越界，按第 8.19 节读作 0，与没绑缓冲相同。
 */
enum IndirectIndexSource {
   INDEX_SRC_BOUND = 0,   /* 绑着的索引缓冲原样交 */
   INDEX_SRC_TAIL_COPY,   /* 拷贝偏移之后的一段 */
   INDEX_SRC_ZERO,        /* 全零索引缓冲 */
};

struct IndirectIndexPlan {
   IndirectIndexSource source;
   unsigned copy_bytes;   /* 仅 INDEX_SRC_TAIL_COPY：要拷贝的字节数 */
};

/* has_ib：设备上绑着索引缓冲；ib_bytes：它的 width0；ib_offset：
 * IaSetIndexBuffer 给的字节偏移。 */
inline IndirectIndexPlan
ChooseIndirectIndexSource(bool has_ib, unsigned ib_bytes, unsigned ib_offset)
{
   IndirectIndexPlan p;
   p.copy_bytes = 0;
   if (!has_ib || ib_offset >= ib_bytes) {
      p.source = INDEX_SRC_ZERO;
   } else if (ib_offset == 0) {
      p.source = INDEX_SRC_BOUND;
   } else {
      p.source = INDEX_SRC_TAIL_COPY;
      p.copy_bytes = ib_bytes - ib_offset;
   }
   return p;
}

} /* namespace d3d10umd_indir */

#endif /* D3D10UMD_INDIRECT_DRAW_POLICY_H */
