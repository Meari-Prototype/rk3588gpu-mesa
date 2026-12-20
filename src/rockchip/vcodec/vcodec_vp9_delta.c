/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-VP9

/*
 * VP9 差分表（每帧块偏移 0，VCODEC_VP9_DELTA_SIZE 字节）：把压缩头解析结
 * 果（vcodec_vp9_hdr.c 的 VCODEC_VP9_HDR）与调用方给的段概率按硬件布局装
 * 配进本帧的差分表。硬件在帧后按这张表把概率更新落在当前帧上下文里；本
 * 层只装配差分表，不写计数区，也不读计数。
 *
 * 表分两半，各自以 128 位（16 字节）为一行，行尾补 0：
 *   - 前半是每项 1 位的更新标志，按字节内从低位到高位的位序装配。次序：
 *     分割 16×3、段预测 3、段树 7、skip 3、变换 32×32 的 2×3、16×16 的
 *     2×2、8×8 的 2×1、帧内/帧间 4、保留 3 位（头部 80 位，到 10 字节）；
 *     其后是系数标志块，紧跟头部不另对齐，先帧内参考八块后帧间参考八块
 *     （块次序变换 4×4→32×32、块内先亮度后色度），每块 108 位按 27 位一
 *     段、段尾补 5 位（恰为 16 字节一块）。
 *   - 后半是每项 8 位的差分值，字节直写。次序：关键帧分割概率 48 字节、
 *     段预测 3、段树 7、skip 3、变换 6/4/2、帧内/帧间 4（补齐到行界），
 *     其后系数差分块（先帧内参考后帧间参考，每块 108 字节按 27 字节一
 *     段）、关键帧 y/uv 模式十段（每段 128 字节）、系数帧间差分块。
 *
 * 同一项的标志位与差分字节一一对应：一块系数的第 n 项，标志在前半同一块
 * 的第 n 位、差分在后半同一块的第 n 字节；两半的段长（27 一段）相同。差
 * 分值取解析结果的 Raw（映射前的原始值，硬件按当前帧上下文自己换算）；
 * 未更新项的标志为 0、差分字节为 0。
 *
 * 帧内布局的取值来源：
 *   - 分割与帧内/帧间的标志在帧内帧全 0：码流的压缩头在这两组上不读（读
 *     到它们的只有帧间帧），直写的分割概率是关键帧固定表。
 *   - skip、变换、系数（两个参考都算）的标志与差分取解析结果：压缩头在
 *     帧内帧同样带这三组的更新。
 *   - 段预测与段树的差分直写调用方的逐帧值，标志全 0：段概率不走差分更
 *     新，标准 DXVA 的 DXVA_segmentation_VP9 自带这两组。
 *   - 关键帧三张表固定直写：分割 48 字节在差分半区开头；y/uv 模式十段，
 *     每段 128 字节 = y 模式一行 90 字节（27、27、27、9 四段）加 uv 模式
 *     切片——十行 uv 模式按展平次序切片分给前四段，前三段各 23 字节、第
 *     四段 21 字节加 2 个 0，其余段全 0。这张表与缺省表是两张表，uv 模式
 *     的排法不同（缺省表按三行一段，见 vcodec_vp9_ctx.c）。
 *
 * 排布、行长与各项次序对照 MPP 的差分表写函数逐段核对（ext-src/rockchip-
 * mpp/mpp/hal/rkdec/vp9d/hal_vp9d_com.c 的 hal_vp9d_prob_flag_delta，帧内
 * 分支；语义参照，实现与字段名自写）；系数的段长与缺省表共用
 * VCODEC_VP9_DEF_COEF_CHUNK_*。段偏移常量 VCODEC_VP9_DELTA_* 在
 * vcodec_vp9.h，各段的位次与依据见 rk3588gpu-win/docs/video/decode-regs/vp9/reference.md
 * 第 5 节。
 *
 * 帧间布局（vcodec_vp9_delta_inter，非关键帧、非 intra_only）与帧内的差
 * 异：压缩头在帧间帧多带帧间各组的更新，因此——
 *   - 前半头部 80 位同位，但分割与帧内/帧间两位组写解析结果的标志（帧内
 *     帧全 0 跳过）；80 位之后接 y 模式 36 位、复合运动 5、复合参考 5、单
 *     参考 10、帧间模式 21、插值滤波 8 位（各组位次与缺省表同名段的字节
 *     偏移相同），保留 11 位补到字节 22；系数标志块从字节 22 与 150 起
 *     （帧内参考、帧间参考），比帧内的 10 与 138 靠后 12 字节；
 *   - 前半系数标志之后是 uv 模式标志 16 字节（压缩头不更新 uv 模式，恒
 *     0）、运动矢量标志 69 项、补齐 11 位与保留 8×16 位，整半区补到 20 行
 *     （320 字节）结束，没有帧内的行界对齐步（帧内的系数标志半区补齐到
 *     17 行就换差分半区）；
 *   - 后半从 320 起与缺省表的段偏移同构（缺省表偏移加 320）：分割直写解
 *     析结果的差分（关键帧固定表没有位置），帧间各组差分接在段槽之后，
 *     系数两组相邻（帧内参考 496、帧间参考 1520，帧内布局被 y/uv 十段隔
 *     开：352 与 2656），其后 uv 模式差分 128 字节（前 105 字节写 0、尾部 23 个保留
 *     字节写 0xFF）与运动矢量差分
 *     69 字节（写解出的绝对概率，未更新项 0），数据结束在 2768。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "vcodec_vp9.h"

static const char *const vp9_delta_reason[] = {
   "OK",
   "POINTER",
   "SIZE",
};

const char *
vcodec_vp9_delta_reason_name (uint32_t Code)
{
   if (Code < VCODEC_VP9_DELTA_REJ_TOTAL)
      return vp9_delta_reason[Code];
   return "?";
}

static uint32_t
reject (VCODEC_LAYOUT_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/*
 * 标志半区的位装配器。表先整块清 0，写 0 的位不必落笔，只推进位号；位序
 * 按字节内从低位到高位。
 */
typedef struct VCODEC_VP9_DELTA_BITPUT {
   uint8_t *Buf;   /* 表的首地址 */
   uint32_t Pos;   /* 下一个空闲位的位号（表内） */
} VCODEC_VP9_DELTA_BITPUT;

static void
bit_skip (VCODEC_VP9_DELTA_BITPUT *W, uint32_t Bits)
{
   W->Pos += Bits;
}

static void
bit_put (VCODEC_VP9_DELTA_BITPUT *W, uint32_t Value, uint32_t Bits)
{
   uint32_t i;

   for (i = 0u; i < Bits; i++) {
      if (((Value >> i) & 1u) != 0u)
         W->Buf[(W->Pos >> 3)] |= (uint8_t)(1u << (W->Pos & 7u));
      W->Pos++;
   }
}

/* 推进到下一个 128 位行界（补齐位为 0，已清 0）。 */
static void
bit_align128 (VCODEC_VP9_DELTA_BITPUT *W)
{
   W->Pos = (W->Pos + 127u) & ~127u;
}

/* 一块系数的标志块（108 位加补齐共 128 位 = 16 字节）的字节步长；块紧跟
 * 头部（10 字节）起排，不另对齐。 */
#define VP9_DELTA_FLAG_BLOCK_BYTES 16u

/* 写一块系数的标志：108 项按展平次序（频带 × 上下文 × 节点）排，27 位
 * 一段、段尾补 5 位；补齐位已清 0，只推进位号。 */
static void
coef_put_items (VCODEC_VP9_DELTA_BITPUT *W, const VCODEC_VP9_HDR_PROB *Items)
{
   uint32_t Chunk, m;

   for (Chunk = 0u; Chunk < 4u; Chunk++) {
      for (m = 0u; m < VCODEC_VP9_DEF_COEF_CHUNK_DATA; m++) {
         uint32_t Idx = Chunk * VCODEC_VP9_DEF_COEF_CHUNK_DATA + m;

         bit_put(W, Items[Idx].Update, 1u);
      }
      bit_skip(W, VCODEC_VP9_DEF_COEF_CHUNK_SIZE -
                     VCODEC_VP9_DEF_COEF_CHUNK_DATA);
   }
}

/* 写一块系数的差分字节：108 项按同一次序排，27 字节一段（段尾的 5 个补
 * 齐字节已清 0），段的起点与标志块的段一一对应。 */
static void
coef_put_bytes (uint8_t *Base, uint32_t Offset,
                const VCODEC_VP9_HDR_PROB *Items)
{
   uint32_t Chunk;

   for (Chunk = 0u; Chunk < 4u; Chunk++) {
      uint32_t m;

      for (m = 0u; m < VCODEC_VP9_DEF_COEF_CHUNK_DATA; m++) {
         Base[Offset + Chunk * VCODEC_VP9_DEF_COEF_CHUNK_SIZE + m] =
            Items[Chunk * VCODEC_VP9_DEF_COEF_CHUNK_DATA + m].Raw;
      }
   }
}

/* 一块系数（变换 × 平面 × 参考）在差分半区的起点：每块 128 字节。标志半
 * 区的块只有 16 字节（108 个标志位加补齐），由 coef_put_items 前的定位单
 * 算。 */
static uint32_t
coef_block_offset (uint32_t Base, uint32_t Tx, uint32_t Plane)
{
   return Base + (Tx * 2u + Plane) * VCODEC_VP9_DEF_COEF_BLOCK_SIZE;
}

/* 运动矢量段的标志位：69 项按硬件排布走——同字段两分量相邻（垂直在
 * 前），不是解析结果里按分量成组的次序：联合 3、符号 2、类别树 2×10、类
 * 别 0 共 2 项、高位逐位 2×10、类别 0 小数位 2×2×3、小数位 2×3、两个高
 * 精度位各 2。缺省表与帧间差分表的运动矢量段是同一排法（vcodec_vp9.h 的
 * VCODEC_VP9_DEF_MV_OFFSET 与 VCODEC_VP9_DELTA_INTER_MV_OFFSET）。 */
static void
mv_put_items (VCODEC_VP9_DELTA_BITPUT *W, const VCODEC_VP9_HDR_MV *Mv)
{
   uint32_t k, I, J;

   for (k = 0u; k < 3u; k++)
      bit_put(W, Mv->Joint[k].Update, 1u);
   for (I = 0u; I < 2u; I++)
      bit_put(W, Mv->Comp[I].Sign.Update, 1u);
   for (I = 0u; I < 2u; I++)
      for (J = 0u; J < 10u; J++)
         bit_put(W, Mv->Comp[I].Classes[J].Update, 1u);
   for (I = 0u; I < 2u; I++)
      bit_put(W, Mv->Comp[I].Class0.Update, 1u);
   for (I = 0u; I < 2u; I++)
      for (J = 0u; J < 10u; J++)
         bit_put(W, Mv->Comp[I].Bits[J].Update, 1u);
   for (I = 0u; I < 2u; I++)
      for (J = 0u; J < 2u; J++)
         for (k = 0u; k < 3u; k++)
            bit_put(W, Mv->Comp[I].Class0Fp[J][k].Update, 1u);
   for (I = 0u; I < 2u; I++)
      for (k = 0u; k < 3u; k++)
         bit_put(W, Mv->Comp[I].Fp[k].Update, 1u);
   for (I = 0u; I < 2u; I++)
      bit_put(W, Mv->Comp[I].Class0Hp.Update, 1u);
   for (I = 0u; I < 2u; I++)
      bit_put(W, Mv->Comp[I].Hp.Update, 1u);
}

/* 运动矢量段的差分字节：与标志位同一排法。运动矢量概率不走映射，更新项
 * 写解析解出的绝对概率（(7 位 << 1) | 1，Raw 恒 0）；未更新项写 0，硬件
 * 只按标志位落更新。 */
static void
mv_one_byte (uint8_t *Base, uint32_t Offset, uint32_t *N,
             const VCODEC_VP9_HDR_PROB *Item)
{
   Base[Offset + *N] = Item->Update ? Item->Prob : 0u;
   (*N)++;
}

static void
mv_put_bytes (uint8_t *Base, uint32_t Offset, const VCODEC_VP9_HDR_MV *Mv)
{
   uint32_t k, I, J, n = 0u;

   for (k = 0u; k < 3u; k++)
      mv_one_byte(Base, Offset, &n, &Mv->Joint[k]);
   for (I = 0u; I < 2u; I++)
      mv_one_byte(Base, Offset, &n, &Mv->Comp[I].Sign);
   for (I = 0u; I < 2u; I++)
      for (J = 0u; J < 10u; J++)
         mv_one_byte(Base, Offset, &n, &Mv->Comp[I].Classes[J]);
   for (I = 0u; I < 2u; I++)
      mv_one_byte(Base, Offset, &n, &Mv->Comp[I].Class0);
   for (I = 0u; I < 2u; I++)
      for (J = 0u; J < 10u; J++)
         mv_one_byte(Base, Offset, &n, &Mv->Comp[I].Bits[J]);
   for (I = 0u; I < 2u; I++)
      for (J = 0u; J < 2u; J++)
         for (k = 0u; k < 3u; k++)
            mv_one_byte(Base, Offset, &n, &Mv->Comp[I].Class0Fp[J][k]);
   for (I = 0u; I < 2u; I++)
      for (k = 0u; k < 3u; k++)
         mv_one_byte(Base, Offset, &n, &Mv->Comp[I].Fp[k]);
   for (I = 0u; I < 2u; I++)
      mv_one_byte(Base, Offset, &n, &Mv->Comp[I].Class0Hp);
   for (I = 0u; I < 2u; I++)
      mv_one_byte(Base, Offset, &n, &Mv->Comp[I].Hp);
}

uint32_t
vcodec_vp9_delta_intra (void *Cpu, uint32_t Size, const VCODEC_VP9_HDR *Hdr,
                        const VCODEC_VP9_DELTA_SEG *Seg,
                        VCODEC_LAYOUT_ERROR *Err)
{
   uint8_t *Base = (uint8_t *)Cpu;
   VCODEC_VP9_DELTA_BITPUT W;
   const uint8_t *UvFlat;
   uint32_t Ctx, Node, k, Tx, Plane, Ref, Mode;

   if (Err != NULL) {
      Err->Code = VCODEC_VP9_DELTA_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   if (Base == NULL)
      return reject(Err, VCODEC_VP9_DELTA_REJ_POINTER, "cpu", 0u);
   if (Hdr == NULL)
      return reject(Err, VCODEC_VP9_DELTA_REJ_POINTER, "header", 0u);
   if (Seg == NULL)
      return reject(Err, VCODEC_VP9_DELTA_REJ_POINTER, "seg", 0u);
   if (Size < VCODEC_VP9_DELTA_SIZE)
      return reject(Err, VCODEC_VP9_DELTA_REJ_SIZE, "size", Size);

   /* 整块清 0：两半的行尾补齐、未用到的段与表尾。 */
   memset(Base, 0, VCODEC_VP9_DELTA_SIZE);

   /*
    * 前半：更新标志，每项 1 位。
    */
   W.Buf = Base;
   W.Pos = 0u;

   /* 分割、段预测、段树：帧内帧不读这三组的更新（分割只在帧间帧带更
    * 新，段概率是直写值），48 + 3 + 7 位全 0。 */
   bit_skip(&W, 48u + 3u + 7u);

   /* skip：3 个上下文。 */
   for (k = 0u; k < 3u; k++)
      bit_put(&W, Hdr->Skip[k].Update, 1u);

   /* 变换三档：32×32 的 2×3、16×16 的 2×2、8×8 的 2×1，上下文在外层。 */
   for (Ctx = 0u; Ctx < 2u; Ctx++)
      for (Node = 0u; Node < 3u; Node++)
         bit_put(&W, Hdr->Tx32x32[Ctx][Node].Update, 1u);
   for (Ctx = 0u; Ctx < 2u; Ctx++)
      for (Node = 0u; Node < 2u; Node++)
         bit_put(&W, Hdr->Tx16x16[Ctx][Node].Update, 1u);
   for (Ctx = 0u; Ctx < 2u; Ctx++)
      bit_put(&W, Hdr->Tx8x8[Ctx][0].Update, 1u);

   /* 帧内/帧间 4 位（帧内帧不读）加保留 3 位，全 0。 */
   bit_skip(&W, 4u + 3u);

   /* 系数标志：先帧内参考八块、后帧间参考八块。 */
   for (Ref = 0u; Ref < 2u; Ref++) {
      uint32_t FlagBase = (Ref == 0u) ? VCODEC_VP9_DELTA_FLAG_COEF_OFFSET
                                      : VCODEC_VP9_DELTA_FLAG_COEF_INTER_OFFSET;

      for (Tx = 0u; Tx < 4u; Tx++) {
         for (Plane = 0u; Plane < 2u; Plane++) {
            W.Pos = (FlagBase + (Tx * 2u + Plane) *
                               VP9_DELTA_FLAG_BLOCK_BYTES) * 8u;
            coef_put_items(&W,
                           &Hdr->Coef[Tx][Plane][Ref][0][0][0]);
         }
      }
   }

   /* 标志半区到 17 行（VCODEC_VP9_DELTA_FLAG_END 字节）结束。 */
   bit_align128(&W);

   /*
    * 后半：差分值，每项 8 位，字节直写。
    */

   /* 关键帧分割概率：16 个上下文各 3 个树节点，直写固定表。 */
   memcpy(Base + VCODEC_VP9_DELTA_PART_OFFSET, vcodec_vp9_kf_partition_probs,
          sizeof(vcodec_vp9_kf_partition_probs));

   /* 段概率：调用方的逐帧值（标准 DXVA 的 DXVA_segmentation_VP9 自带）。 */
   memcpy(Base + VCODEC_VP9_DELTA_SEGPRED_OFFSET, Seg->Pred,
          sizeof(Seg->Pred));
   memcpy(Base + VCODEC_VP9_DELTA_SEGTREE_OFFSET, Seg->Tree,
          sizeof(Seg->Tree));

   /* skip、变换三档、帧内/帧间：取解析结果的差分（帧内帧的帧内/帧间一
    * 组没有更新，差分为 0）。 */
   for (k = 0u; k < 3u; k++)
      Base[VCODEC_VP9_DELTA_SKIP_OFFSET + k] = Hdr->Skip[k].Raw;
   for (Ctx = 0u; Ctx < 2u; Ctx++)
      for (Node = 0u; Node < 3u; Node++)
         Base[VCODEC_VP9_DELTA_TX32_OFFSET + Ctx * 3u + Node] =
            Hdr->Tx32x32[Ctx][Node].Raw;
   for (Ctx = 0u; Ctx < 2u; Ctx++)
      for (Node = 0u; Node < 2u; Node++)
         Base[VCODEC_VP9_DELTA_TX16_OFFSET + Ctx * 2u + Node] =
            Hdr->Tx16x16[Ctx][Node].Raw;
   for (Ctx = 0u; Ctx < 2u; Ctx++)
      Base[VCODEC_VP9_DELTA_TX8_OFFSET + Ctx] = Hdr->Tx8x8[Ctx][0].Raw;
   for (k = 0u; k < 4u; k++)
      Base[VCODEC_VP9_DELTA_INTRA_INTER_OFFSET + k] = Hdr->IntraInter[k].Raw;

   /* 系数差分块：先帧内参考八块、后帧间参考八块，与标志半区同块次序。
    * 三个节点都取压缩头的更新结果；第 0 频带只读前 3 个上下文。 */
   for (Ref = 0u; Ref < 2u; Ref++) {
      uint32_t CoefBase = (Ref == 0u) ? VCODEC_VP9_DELTA_COEF_OFFSET
                                      : VCODEC_VP9_DELTA_COEF_INTER_OFFSET;

      for (Tx = 0u; Tx < 4u; Tx++) {
         for (Plane = 0u; Plane < 2u; Plane++) {
            coef_put_bytes(Base, coef_block_offset(CoefBase, Tx, Plane),
                           &Hdr->Coef[Tx][Plane][Ref][0][0][0]);
         }
      }
   }

   /* 关键帧 y/uv 模式十段：y 模式一行 90 字节按 27、27、27、9 四段排，
    * 段尾补齐；uv 模式切片接在第 9 字节之后（段内偏移 105）。 */
   UvFlat = (const uint8_t *)vcodec_vp9_kf_uv_mode_probs;
   for (Mode = 0u; Mode < 10u; Mode++) {
      uint8_t *S = Base + VCODEC_VP9_DELTA_YUVMODE_OFFSET +
                   Mode * VCODEC_VP9_DELTA_YUV_SECTION_SIZE;
      const uint8_t *Y = vcodec_vp9_kf_y_mode_probs[Mode][0];

      memcpy(S, Y, VCODEC_VP9_DEF_COEF_CHUNK_DATA);
      memcpy(S + VCODEC_VP9_DEF_COEF_CHUNK_SIZE, Y + 27u,
             VCODEC_VP9_DEF_COEF_CHUNK_DATA);
      memcpy(S + VCODEC_VP9_DEF_COEF_CHUNK_SIZE * 2u, Y + 54u,
             VCODEC_VP9_DEF_COEF_CHUNK_DATA);
      memcpy(S + VCODEC_VP9_DEF_COEF_CHUNK_SIZE * 3u, Y + 81u, 9u);

      /* 前四段带 uv 切片：前三段各 23 字节，第四段 21 字节（2 个 0 由清
       * 0 覆盖）；其余段的切片位置全 0。 */
      if (Mode < 3u)
         memcpy(S + VCODEC_VP9_DEF_COEF_CHUNK_SIZE * 3u + 9u,
                UvFlat + Mode * VCODEC_VP9_DELTA_UV_SLICE,
                VCODEC_VP9_DELTA_UV_SLICE);
      else if (Mode == 3u)
         memcpy(S + VCODEC_VP9_DEF_COEF_CHUNK_SIZE * 3u + 9u,
                UvFlat + Mode * VCODEC_VP9_DELTA_UV_SLICE,
                10u * 9u - Mode * VCODEC_VP9_DELTA_UV_SLICE);
   }

   return VCODEC_VP9_DELTA_OK;
}

/*
 * 帧间布局（本文件头注释的"帧间布局"一段）：前半头部 80 位与帧内同位，
 * 其后接帧间各组的标志，系数标志块在字节 22 与 150；前半补到 20 行（320
 * 字节）后换差分半区，后半各段的偏移与缺省表同构（缺省表偏移加 320），
 * 系数两组相邻，运动矢量差分写绝对概率。
 */
uint32_t
vcodec_vp9_delta_inter (void *Cpu, uint32_t Size, const VCODEC_VP9_HDR *Hdr,
                        const VCODEC_VP9_DELTA_SEG *Seg,
                        VCODEC_LAYOUT_ERROR *Err)
{
   uint8_t *Base = (uint8_t *)Cpu;
   VCODEC_VP9_DELTA_BITPUT W;
   uint32_t Ctx, Node, k, Tx, Plane, Ref, I, J;

   if (Err != NULL) {
      Err->Code = VCODEC_VP9_DELTA_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   if (Base == NULL)
      return reject(Err, VCODEC_VP9_DELTA_REJ_POINTER, "cpu", 0u);
   if (Hdr == NULL)
      return reject(Err, VCODEC_VP9_DELTA_REJ_POINTER, "header", 0u);
   if (Seg == NULL)
      return reject(Err, VCODEC_VP9_DELTA_REJ_POINTER, "seg", 0u);
   if (Size < VCODEC_VP9_DELTA_SIZE)
      return reject(Err, VCODEC_VP9_DELTA_REJ_SIZE, "size", Size);

   /* 整块清 0：行尾补齐、uv 模式槽、保留段与表尾。 */
   memset(Base, 0, VCODEC_VP9_DELTA_SIZE);

   /*
    * 前半：更新标志，每项 1 位。
    */
   W.Buf = Base;
   W.Pos = 0u;

   /* 头部 80 位：分割（帧间帧的压缩头带分割更新）、段预测与段树（直写
    * 值，恒 0）、skip、变换三档、帧内/帧间（帧间帧读）、保留 3 位。 */
   for (I = 0u; I < 16u; I++)
      for (J = 0u; J < 3u; J++)
         bit_put(&W, Hdr->Partition[I][J].Update, 1u);
   bit_skip(&W, 3u + 7u);
   for (k = 0u; k < 3u; k++)
      bit_put(&W, Hdr->Skip[k].Update, 1u);
   for (Ctx = 0u; Ctx < 2u; Ctx++)
      for (Node = 0u; Node < 3u; Node++)
         bit_put(&W, Hdr->Tx32x32[Ctx][Node].Update, 1u);
   for (Ctx = 0u; Ctx < 2u; Ctx++)
      for (Node = 0u; Node < 2u; Node++)
         bit_put(&W, Hdr->Tx16x16[Ctx][Node].Update, 1u);
   for (Ctx = 0u; Ctx < 2u; Ctx++)
      bit_put(&W, Hdr->Tx8x8[Ctx][0].Update, 1u);
   for (k = 0u; k < 4u; k++)
      bit_put(&W, Hdr->IntraInter[k].Update, 1u);
   bit_skip(&W, 3u);

   /* 帧间各组：y 模式 4×9、复合运动 5、复合参考 5、单参考 5×2、帧间模式
    * 7×3、插值滤波 4×2，保留 11 位补到字节 22。 */
   for (I = 0u; I < 4u; I++)
      for (J = 0u; J < 9u; J++)
         bit_put(&W, Hdr->YMode[I][J].Update, 1u);
   for (I = 0u; I < 5u; I++)
      bit_put(&W, Hdr->CompInter[I].Update, 1u);
   for (I = 0u; I < 5u; I++)
      bit_put(&W, Hdr->CompRef[I].Update, 1u);
   for (I = 0u; I < 5u; I++)
      for (J = 0u; J < 2u; J++)
         bit_put(&W, Hdr->SingleRef[I][J].Update, 1u);
   for (I = 0u; I < 7u; I++)
      for (J = 0u; J < 3u; J++)
         bit_put(&W, Hdr->InterMode[I][J].Update, 1u);
   for (I = 0u; I < 4u; I++)
      for (J = 0u; J < 2u; J++)
         bit_put(&W, Hdr->InterpFilter[I][J].Update, 1u);
   bit_skip(&W, 11u);

   /* 系数标志：帧间帧两组相邻，帧内参考从字节 22 起、帧间参考从字节 150
    * 起，块次序与帧内布局相同。 */
   for (Ref = 0u; Ref < 2u; Ref++) {
      uint32_t FlagBase = (Ref == 0u)
                             ? VCODEC_VP9_DELTA_INTER_FLAG_COEF_OFFSET
                             : VCODEC_VP9_DELTA_INTER_FLAG_COEF_INTER_OFFSET;

      for (Tx = 0u; Tx < 4u; Tx++) {
         for (Plane = 0u; Plane < 2u; Plane++) {
            W.Pos = (FlagBase + (Tx * 2u + Plane) *
                               VP9_DELTA_FLAG_BLOCK_BYTES) * 8u;
            coef_put_items(&W, &Hdr->Coef[Tx][Plane][Ref][0][0][0]);
         }
      }
   }

   /* uv 模式标志 16 字节恒 0（四段各 32 位：三段各 27 位加 5 位补齐，末段
    * 9 位加 23 位补齐）：压缩头不更新 uv 模式，解析器没有这一组。 */
   bit_skip(&W, 4u * 32u);

   /* 运动矢量标志 69 项（同字段两分量相邻），其后补齐 11 位与保留 8×16
    * 位，补到前半的行界（2560 位 = 320 字节），差分半区从这里起。 */
   mv_put_items(&W, &Hdr->Mv);
   bit_skip(&W, 11u + 8u * 16u);

   /*
    * 后半：差分值，每项 8 位，字节直写。
    */

   /* 分割：帧间帧的压缩头带分割差分，取解析结果的 Raw（关键帧固定表帧间
    * 不写）。 */
   for (I = 0u; I < 16u; I++)
      for (J = 0u; J < 3u; J++)
         Base[VCODEC_VP9_DELTA_INTER_PART_OFFSET + I * 3u + J] =
            Hdr->Partition[I][J].Raw;

   /* 段概率：调用方的逐帧值，槽位与帧内同来源（标准 DXVA 的
    * DXVA_segmentation_VP9 自带）。 */
   memcpy(Base + VCODEC_VP9_DELTA_INTER_SEGPRED_OFFSET, Seg->Pred,
          sizeof(Seg->Pred));
   memcpy(Base + VCODEC_VP9_DELTA_INTER_SEGTREE_OFFSET, Seg->Tree,
          sizeof(Seg->Tree));

   /* skip、变换三档、帧内/帧间：取解析结果的差分，槽位同帧内布局。 */
   for (k = 0u; k < 3u; k++)
      Base[VCODEC_VP9_DELTA_INTER_SKIP_OFFSET + k] = Hdr->Skip[k].Raw;
   for (Ctx = 0u; Ctx < 2u; Ctx++)
      for (Node = 0u; Node < 3u; Node++)
         Base[VCODEC_VP9_DELTA_INTER_TX32_OFFSET + Ctx * 3u + Node] =
            Hdr->Tx32x32[Ctx][Node].Raw;
   for (Ctx = 0u; Ctx < 2u; Ctx++)
      for (Node = 0u; Node < 2u; Node++)
         Base[VCODEC_VP9_DELTA_INTER_TX16_OFFSET + Ctx * 2u + Node] =
            Hdr->Tx16x16[Ctx][Node].Raw;
   for (Ctx = 0u; Ctx < 2u; Ctx++)
      Base[VCODEC_VP9_DELTA_INTER_TX8_OFFSET + Ctx] = Hdr->Tx8x8[Ctx][0].Raw;
   for (k = 0u; k < 4u; k++)
      Base[VCODEC_VP9_DELTA_INTER_INTRA_INTER_OFFSET + k] =
         Hdr->IntraInter[k].Raw;

   /* 帧间各组：y 模式、复合运动、复合参考、单参考、帧间模式、插值滤波。
    * 未读的组（参考方式取舍、可切换滤波未给）解析结果停在基准，标志与差
    * 分为 0。 */
   for (I = 0u; I < 4u; I++)
      for (J = 0u; J < 9u; J++)
         Base[VCODEC_VP9_DELTA_INTER_YMODE_OFFSET + I * 9u + J] =
            Hdr->YMode[I][J].Raw;
   for (I = 0u; I < 5u; I++) {
      Base[VCODEC_VP9_DELTA_INTER_COMP_INTER_OFFSET + I] =
         Hdr->CompInter[I].Raw;
      Base[VCODEC_VP9_DELTA_INTER_COMP_REF_OFFSET + I] =
         Hdr->CompRef[I].Raw;
   }
   for (I = 0u; I < 5u; I++)
      for (J = 0u; J < 2u; J++)
         Base[VCODEC_VP9_DELTA_INTER_SINGLE_REF_OFFSET + I * 2u + J] =
            Hdr->SingleRef[I][J].Raw;
   for (I = 0u; I < 7u; I++)
      for (J = 0u; J < 3u; J++)
         Base[VCODEC_VP9_DELTA_INTER_INTER_MODE_OFFSET + I * 3u + J] =
            Hdr->InterMode[I][J].Raw;
   for (I = 0u; I < 4u; I++)
      for (J = 0u; J < 2u; J++)
         Base[VCODEC_VP9_DELTA_INTER_INTERP_OFFSET + I * 2u + J] =
            Hdr->InterpFilter[I][J].Raw;

   /* 系数差分块：帧间帧两组相邻（帧内参考 496 起、帧间参考 1520 起），
    * 与帧内布局（352 与 2656，隔关键帧 y/uv 十段）的对应是帧内参考同块次
    * 序、帧间参考提前到紧跟帧内参考。三个节点都取压缩头的更新结果。 */
   for (Ref = 0u; Ref < 2u; Ref++) {
      uint32_t CoefBase = (Ref == 0u)
                             ? VCODEC_VP9_DELTA_INTER_COEF_OFFSET
                             : VCODEC_VP9_DELTA_INTER_COEF_INTER_OFFSET;

      for (Tx = 0u; Tx < 4u; Tx++) {
         for (Plane = 0u; Plane < 2u; Plane++) {
            coef_put_bytes(Base, coef_block_offset(CoefBase, Tx, Plane),
                           &Hdr->Coef[Tx][Plane][Ref][0][0][0]);
         }
      }
   }

   /* uv 模式差分槽的前 105 字节写 0；最后一项之后、运动矢量段之前的 23 个
    * 保留字节按 MPP 写 0xff。运动矢量差分 69 字节写绝对概率。 */
   memset(Base + VCODEC_VP9_DELTA_INTER_MV_OFFSET - 23u, 0xff, 23u);
   mv_put_bytes(Base, VCODEC_VP9_DELTA_INTER_MV_OFFSET, &Hdr->Mv);

   return VCODEC_VP9_DELTA_OK;
}
