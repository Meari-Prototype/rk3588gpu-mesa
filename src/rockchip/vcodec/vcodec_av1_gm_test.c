/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VDPU981 写表库的主机单测之一（rkvcodec_av1_gm）：全局运动段
 * （vcodec_av1_gm.c）与后处理器输出段（vcodec_av1_pp.c）。期望值的来历与
 * 覆盖范围写在各节节首。共用的 failures、CHECK、取字段宏与底稿函数在
 * vcodec_av1_test.h；其余各节见 vcodec_av1_test.c 的文件头。
 * 文档：VID-REG-AV1
 */

#include "vcodec_av1_test.h"

/* ------------------------------------------------------------------ *
 * 全局运动段（vcodec_av1_gm.c）的主机单测。期望值按规范 7.11.3.6、7.11.3.7 的
 * 算式手算，覆盖恒等、平移、旋转缩放、仿射、shear 无效、Div_Lut 与原因码。
 * ------------------------------------------------------------------ */

/* 七个参考的运动方式寄存器：184～188，再到 257、262。 */
static const uint32_t GmReg[7] = {
   VDPU981_REG_MV_LAST, VDPU981_REG_MV_LAST2, VDPU981_REG_MV_LAST3,
   VDPU981_REG_MV_GOLDEN, VDPU981_REG_MV_BWDREF, VDPU981_REG_MV_ALTREF2,
   VDPU981_REG_MV_ALTREF,
};

/* 缓冲里第 Ref 项的偏移。 */
#define GM_ENTRY(Ref) ((uint32_t)(Ref) * VCODEC_AV1_GM_ENTRY_SIZE)

static int32_t
gm_get_s32 (const uint8_t *Src)
{
   int32_t V;

   memcpy(&V, Src, sizeof(V));
   return V;
}

static int16_t
gm_get_s16 (const uint8_t *Src)
{
   int16_t V;

   memcpy(&V, Src, sizeof(V));
   return V;
}

/* 一份帧间帧，七个参考的全局运动参数先写成恒等；各用例只改自己关心的字段。 */
static void
make_gm_pp (DXVA_PicParams_AV1 *Pp)
{
   uint32_t I;

   make_state_pp(Pp);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      Pp->frame_refs[I].wmmat[0] = 0;
      Pp->frame_refs[I].wmmat[1] = 0;
      Pp->frame_refs[I].wmmat[2] = 1 << 16;
      Pp->frame_refs[I].wmmat[3] = 0;
      Pp->frame_refs[I].wmmat[4] = 0;
      Pp->frame_refs[I].wmmat[5] = 1 << 16;
      Pp->frame_refs[I].wmtype = 0u;
   }
}

/* 运行一次全局运动段。Set 由调用方清 0，与入口的做法相同。 */
static uint32_t
run_gm (const DXVA_PicParams_AV1 *Pp, uint8_t *GlobalModel,
        VCODEC_AV1_REG_SET *Set, VCODEC_AV1_GM *Out,
        VCODEC_LAYOUT_ERROR *Err)
{
   memset(Set, 0, sizeof(*Set));
   return vcodec_av1_gm_params(Pp, GlobalModel, Set, Out, Err);
}

/* Div_Lut 的首尾项与规范 7.11.3.7 的表相同，257 项按算式生成且不增。 */
static void
test_gm_div_lut (void)
{
   static const uint16_t Spec[5] = { 16384u, 16320u, 16257u, 16194u, 16132u };
   uint32_t I;

   for (I = 0u; I < 5u; I++)
      CHECK(vcodec_av1_gm_div_lut(I) == Spec[I], "gm lut %u = %u", I,
            vcodec_av1_gm_div_lut(I));
   CHECK(vcodec_av1_gm_div_lut(253u) == 8240u, "gm lut 253");
   CHECK(vcodec_av1_gm_div_lut(254u) == 8224u, "gm lut 254");
   CHECK(vcodec_av1_gm_div_lut(255u) == 8208u, "gm lut 255");
   CHECK(vcodec_av1_gm_div_lut(256u) == 8192u, "gm lut 256");
   for (I = 1u; I < VCODEC_AV1_GM_DIV_LUT_NUM; I++)
      CHECK(vcodec_av1_gm_div_lut(I) <= vcodec_av1_gm_div_lut(I - 1u),
            "gm lut order %u", I);
}

/* 恒等：六个参数是 0、0、1<<16、0、0、1<<16，四个 shear 参数为 0，运动方式 0；
 * 七项之后到 2048 字节清 0；寄存器里原有的其它字段保留。 */
static void
test_gm_identity (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   memset(Buf, 0xA5, sizeof(Buf));
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK, "gm id ok");

   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 0 && gm_get_s32(E + 4u) == 0,
            "gm id mat 0/1 ref %u", Ref);
      CHECK(gm_get_s32(E + 8u) == 0 && gm_get_s32(E + 12u) == 65536,
            "gm id mat 3/2 ref %u", Ref);
      CHECK(gm_get_s32(E + 16u) == 0 && gm_get_s32(E + 20u) == 65536,
            "gm id mat 4/5 ref %u", Ref);
      CHECK(gm_get_s16(E + 24u) == 0 && gm_get_s16(E + 26u) == 0 &&
            gm_get_s16(E + 28u) == 0 && gm_get_s16(E + 30u) == 0,
            "gm id shear ref %u", Ref);
      CHECK(Out.WmType[Ref] == 0u && Out.ShearValid[Ref] == 1u,
            "gm id out ref %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 0u, "gm id mode ref %u",
            Ref);
   }
   CHECK(Buf[GM_ENTRY(7)] == 0u && Buf[sizeof(Buf) - 1u] == 0u, "gm id tail");

   /* 寄存器 184 的 bit18 是第三组投影的偏移：本段只按位或 bit27～28。 */
   memset(&Set, 0, sizeof(Set));
   Set.Value[VDPU981_REG_MV_LAST >> 2] = 0x00040000u;
   CHECK(vcodec_av1_gm_params(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm keep ok");
   CHECK((Set.Value[VDPU981_REG_MV_LAST >> 2] & 0x00040000u) != 0u,
         "gm keeps mf3");
}

/*
 * 恒等方式归一为单位矩阵，不读 wmmat。输入是探针内置段第 0 帧（关键帧）的实测
 * 填法：七个参考 Index 为 0xFF、wmtype 为 0、wmmat 全 0（vdecprobe 的
 * VpaFillPicParams 对无效参考只写 Index）。期望与 MPP 写出的缓冲相同：每项第
 * 12～15、20～23 字节是 00 00 01 00，其余 24 字节为 0；shear 算出且为 0。
 * 另一例 wmtype 为 1、wmmat 全 0（设想值）：只对恒等归一，其余方式照原样写 0。
 */
static void
test_gm_identity_zero (void)
{
   static const uint8_t One[4] = { 0x00u, 0x00u, 0x01u, 0x00u };
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref, B;

   make_gm_pp(&Pp);
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_KEY;
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      memset(Pp.frame_refs[Ref].wmmat, 0, sizeof(Pp.frame_refs[Ref].wmmat));
      Pp.frame_refs[Ref].Index = VCODEC_AV1_INVALID_TEXTURE;
      Pp.frame_refs[Ref].wmtype = 0u;
   }
   memset(Buf, 0xA5, sizeof(Buf));
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm id zero ok");

   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(memcmp(E + 12u, One, sizeof(One)) == 0, "gm id zero byte 12 ref %u",
            Ref);
      CHECK(memcmp(E + 20u, One, sizeof(One)) == 0, "gm id zero byte 20 ref %u",
            Ref);
      for (B = 0u; B < VCODEC_AV1_GM_ENTRY_SIZE; B++) {
         if ((B >= 12u && B < 16u) || (B >= 20u && B < 24u))
            continue;
         CHECK(E[B] == 0u, "gm id zero ref %u byte %u = 0x%02X", Ref, B, E[B]);
      }
      CHECK(Out.WmMat[Ref][0] == 0 && Out.WmMat[Ref][1] == 0 &&
            Out.WmMat[Ref][2] == 0 && Out.WmMat[Ref][3] == 65536 &&
            Out.WmMat[Ref][4] == 0 && Out.WmMat[Ref][5] == 65536,
            "gm id zero out mat ref %u", Ref);
      CHECK(Out.ShearValid[Ref] == 1u && Out.Alpha[Ref] == 0 &&
            Out.Beta[Ref] == 0 && Out.Gamma[Ref] == 0 && Out.Delta[Ref] == 0,
            "gm id zero shear ref %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 0u, "gm id zero mode ref %u",
            Ref);
   }

   /* 平移方式、wmmat 全 0：不归一，六个参数照原样写 0，shear 不算。 */
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++)
      Pp.frame_refs[Ref].wmtype = 1u;
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm trans zero ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      for (B = 0u; B < VCODEC_AV1_GM_ENTRY_SIZE; B++)
         CHECK(E[B] == 0u, "gm trans zero ref %u byte %u = 0x%02X", Ref, B,
               E[B]);
      CHECK(Out.ShearValid[Ref] == 0u, "gm trans zero shear ref %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 1u,
            "gm trans zero mode ref %u", Ref);
   }
}

/* 平移：wmmat[0]、wmmat[1] 非 0，wmmat[2] 与 wmmat[5] 是 1<<16，四个 shear 参数
 * 仍为 0，运动方式 1。 */
static void
test_gm_translation (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[0] = 1000 + (int32_t)Ref * 16;
      Pp.frame_refs[Ref].wmmat[1] = -2000 - (int32_t)Ref * 16;
      Pp.frame_refs[Ref].wmtype = 1u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm trans ok");

   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 1000 + (int32_t)Ref * 16, "gm trans tx %u",
            Ref);
      CHECK(gm_get_s32(E + 4u) == -2000 - (int32_t)Ref * 16, "gm trans ty %u",
            Ref);
      CHECK(gm_get_s32(E + 8u) == 0 && gm_get_s32(E + 12u) == 65536,
            "gm trans mat 3/2 %u", Ref);
      CHECK(gm_get_s32(E + 16u) == 0 && gm_get_s32(E + 20u) == 65536,
            "gm trans mat 4/5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == 0 && gm_get_s16(E + 26u) == 0 &&
            gm_get_s16(E + 28u) == 0 && gm_get_s16(E + 30u) == 0,
            "gm trans shear %u", Ref);
      CHECK(Out.WmType[Ref] == 1u && Out.ShearValid[Ref] == 1u,
            "gm trans out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 1u, "gm trans mode %u",
            Ref);
   }
}

/* 旋转缩放：wmmat 为 0、0、73728、4096、-4096、73728，按规范 7.11.3.6 手算
 * alpha 8192、beta 4096、gamma -3648、delta 8448，运动方式 2。 */
static void
test_gm_rotzoom (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[2] = 73728;
      Pp.frame_refs[Ref].wmmat[3] = 4096;
      Pp.frame_refs[Ref].wmmat[4] = -4096;
      Pp.frame_refs[Ref].wmmat[5] = 73728;
      Pp.frame_refs[Ref].wmtype = 2u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm rotzoom ok");

   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 8u) == 4096 && gm_get_s32(E + 12u) == 73728,
            "gm rotzoom mat 3/2 %u", Ref);
      CHECK(gm_get_s32(E + 16u) == -4096 && gm_get_s32(E + 20u) == 73728,
            "gm rotzoom mat 4/5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == 8192, "gm rotzoom alpha %u", Ref);
      CHECK(gm_get_s16(E + 26u) == 4096, "gm rotzoom beta %u", Ref);
      CHECK(gm_get_s16(E + 28u) == -3648, "gm rotzoom gamma %u", Ref);
      CHECK(gm_get_s16(E + 30u) == 8448, "gm rotzoom delta %u", Ref);
      CHECK(Out.Alpha[Ref] == 8192 && Out.Beta[Ref] == 4096 &&
            Out.Gamma[Ref] == -3648 && Out.Delta[Ref] == 8448,
            "gm rotzoom out %u", Ref);
      CHECK(Out.WmType[Ref] == 2u && Out.ShearValid[Ref] == 1u,
            "gm rotzoom out type/valid %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u, "gm rotzoom mode %u",
            Ref);
   }
}

/* 仿射：wmmat 为 0、0、57344、-2048、3072、66560，手算 alpha -8192、
 * beta -2048、gamma 3520、delta 1152，运动方式 3。 */
static void
test_gm_affine (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[2] = 57344;
      Pp.frame_refs[Ref].wmmat[3] = -2048;
      Pp.frame_refs[Ref].wmmat[4] = 3072;
      Pp.frame_refs[Ref].wmmat[5] = 66560;
      Pp.frame_refs[Ref].wmtype = 3u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm affine ok");

   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 8u) == -2048 && gm_get_s32(E + 12u) == 57344,
            "gm affine mat 3/2 %u", Ref);
      CHECK(gm_get_s32(E + 16u) == 3072 && gm_get_s32(E + 20u) == 66560,
            "gm affine mat 4/5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == -8192, "gm affine alpha %u", Ref);
      CHECK(gm_get_s16(E + 26u) == -2048, "gm affine beta %u", Ref);
      CHECK(gm_get_s16(E + 28u) == 3520, "gm affine gamma %u", Ref);
      CHECK(gm_get_s16(E + 30u) == 1152, "gm affine delta %u", Ref);
      CHECK(Out.Alpha[Ref] == -8192 && Out.Beta[Ref] == -2048 &&
            Out.Gamma[Ref] == 3520 && Out.Delta[Ref] == 1152,
            "gm affine out %u", Ref);
      CHECK(Out.WmType[Ref] == 3u && Out.ShearValid[Ref] == 1u,
            "gm affine out type/valid %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 3u, "gm affine mode %u",
            Ref);
   }
}

/* wmmat[2] 为 0 与负数各一例：shear 算不出，旋转缩放与仿射保留方式（2/3）与
 * GlobalModel 原 wmmat[0..5]，四个 shear 参数写 -32768（0x8000）哨兵，
 * ShearValid 置 0；Mode 绝不降级为 0。 */
static void
test_gm_shear_invalid (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[2] = 0;
      Pp.frame_refs[Ref].wmmat[3] = 4096;
      Pp.frame_refs[Ref].wmmat[4] = -4096;
      Pp.frame_refs[Ref].wmmat[5] = 65536;
      Pp.frame_refs[Ref].wmtype = 2u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm shear zero ok");

   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 0 && gm_get_s32(E + 4u) == 0,
            "gm shear zero mat 0/1 %u", Ref);
      CHECK(gm_get_s32(E + 8u) == 4096 && gm_get_s32(E + 12u) == 0,
            "gm shear zero mat 3/2 %u", Ref);
      CHECK(gm_get_s32(E + 16u) == -4096 && gm_get_s32(E + 20u) == 65536,
            "gm shear zero mat 4/5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == -32768 && gm_get_s16(E + 26u) == -32768 &&
            gm_get_s16(E + 28u) == -32768 && gm_get_s16(E + 30u) == -32768,
            "gm shear zero sentinel %u", Ref);
      CHECK(E[24] == 0x00u && E[25] == 0x80u && E[26] == 0x00u &&
            E[27] == 0x80u && E[28] == 0x00u && E[29] == 0x80u &&
            E[30] == 0x00u && E[31] == 0x80u,
            "gm shear zero sentinel bytes %u", Ref);
      CHECK(Out.Alpha[Ref] == -32768 && Out.Beta[Ref] == -32768 &&
            Out.Gamma[Ref] == -32768 && Out.Delta[Ref] == -32768,
            "gm shear zero out sentinel %u", Ref);
      CHECK(Out.ShearValid[Ref] == 0u, "gm shear zero valid %u", Ref);
      CHECK(Out.WmType[Ref] == 2u, "gm shear zero out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u,
            "gm shear zero mode %u", Ref);
   }

   /* wmmat[2] 为负：同样写哨兵，方式 3 保持，GlobalModel 保留原 wmmat。 */
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[2] = -65536;
      Pp.frame_refs[Ref].wmtype = 3u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm shear neg ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 0 && gm_get_s32(E + 4u) == 0,
            "gm shear neg mat 0/1 %u", Ref);
      CHECK(gm_get_s32(E + 8u) == 4096 && gm_get_s32(E + 12u) == -65536,
            "gm shear neg mat 3/2 %u", Ref);
      CHECK(gm_get_s32(E + 16u) == -4096 && gm_get_s32(E + 20u) == 65536,
            "gm shear neg mat 4/5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == -32768 && gm_get_s16(E + 26u) == -32768 &&
            gm_get_s16(E + 28u) == -32768 && gm_get_s16(E + 30u) == -32768,
            "gm shear neg sentinel %u", Ref);
      CHECK(Out.Alpha[Ref] == -32768 && Out.Beta[Ref] == -32768 &&
            Out.Gamma[Ref] == -32768 && Out.Delta[Ref] == -32768,
            "gm shear neg out sentinel %u", Ref);
      CHECK(Out.ShearValid[Ref] == 0u, "gm shear neg valid %u", Ref);
      CHECK(Out.WmType[Ref] == 3u, "gm shear neg out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 3u,
            "gm shear neg mode %u", Ref);
   }
}

/* shear 的四个参数超出范围：wmmat 仍是可算的模型（wmmat[2] 大于 0），但
 * 4|α| + 7|β| >= 2^16，规范 5.9.24 的 is_shear_params_valid 不成立。旋转缩放与
 * 仿射保留方式 2 与原 wmmat[0..5]，四个 shear 参数改写为 -32768 哨兵、
 * ShearValid 置 0；同一帧里平移的参考保持方式 1 与算出的 0 shear。
 * wmmat[2] = 1 << 16 + 8192 时 alpha0 为 8192，wmmat[3] = 8192 给出 beta0 8192：
 * 4 × 8192 + 7 × 8192 = 90112 >= 65536。 */
static void
test_gm_shear_range (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[2] = (1 << 16) + 8192;
      Pp.frame_refs[Ref].wmmat[3] = 8192;
      Pp.frame_refs[Ref].wmtype = 2u;
   }
   /* 参考 4 是平移：不看 shear，照原样写。 */
   Pp.frame_refs[4].wmmat[2] = 1 << 16;
   Pp.frame_refs[4].wmmat[3] = 0;
   Pp.frame_refs[4].wmmat[0] = 1234;
   Pp.frame_refs[4].wmtype = 1u;

   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm shear range ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      if (Ref == 4u) {
         CHECK(gm_get_s32(E + 0u) == 1234, "gm shear range trans tx");
         CHECK(gm_get_s16(E + 24u) == 0 && gm_get_s16(E + 26u) == 0 &&
               gm_get_s16(E + 28u) == 0 && gm_get_s16(E + 30u) == 0,
               "gm shear range trans params");
         CHECK(REGVAL_AT(Set, GmReg[4], GM_MODE) == 1u,
               "gm shear range trans mode");
         CHECK(Out.ShearValid[4] == 1u, "gm shear range trans valid");
         continue;
      }
      CHECK(gm_get_s32(E + 0u) == 0 && gm_get_s32(E + 4u) == 0,
            "gm shear range mat 0/1 %u", Ref);
      CHECK(gm_get_s32(E + 12u) == 73728, "gm shear range mat 2 %u", Ref);
      CHECK(gm_get_s32(E + 8u) == 8192 && gm_get_s32(E + 16u) == 0 &&
            gm_get_s32(E + 20u) == 65536,
            "gm shear range mat 3/4/5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == -32768 && gm_get_s16(E + 26u) == -32768 &&
            gm_get_s16(E + 28u) == -32768 && gm_get_s16(E + 30u) == -32768,
            "gm shear range sentinel %u", Ref);
      CHECK(Out.Alpha[Ref] == -32768 && Out.Beta[Ref] == -32768 &&
            Out.Gamma[Ref] == -32768 && Out.Delta[Ref] == -32768,
            "gm shear range out sentinel %u", Ref);
      CHECK(Out.ShearValid[Ref] == 0u, "gm shear range valid %u", Ref);
      CHECK(Out.WmType[Ref] == 2u, "gm shear range out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u,
            "gm shear range mode %u", Ref);
   }
}

/* DXVA 的 wminvalid 为 1：规范说这个参考的全局运动参数无效，参考解码因此不用
 * warped prediction；硬件没有对应的位，旋转缩放与仿射保留方式（2）与原
 * wmmat[0..5]，把四个 shear 参数写 -32768 哨兵、ShearValid 置 0。平移（方式 1）
 * 绝不置哨兵：wminvalid 为 1 时方式与缓冲都保持 1 与原 wmmat。 */
static void
test_gm_wminvalid (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[2] = 73728;
      Pp.frame_refs[Ref].wmmat[3] = 4096;
      Pp.frame_refs[Ref].wmmat[4] = -4096;
      Pp.frame_refs[Ref].wmmat[5] = 73728;
      Pp.frame_refs[Ref].wmtype = 2u;
      Pp.frame_refs[Ref].wminvalid = 1u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm invalid ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 0 && gm_get_s32(E + 4u) == 0 &&
            gm_get_s32(E + 8u) == 4096 && gm_get_s32(E + 12u) == 73728 &&
            gm_get_s32(E + 16u) == -4096 && gm_get_s32(E + 20u) == 73728,
            "gm invalid mat %u", Ref);
      CHECK(gm_get_s16(E + 24u) == -32768 && gm_get_s16(E + 26u) == -32768 &&
            gm_get_s16(E + 28u) == -32768 && gm_get_s16(E + 30u) == -32768,
            "gm invalid sentinel %u", Ref);
      CHECK(Out.Alpha[Ref] == -32768 && Out.Beta[Ref] == -32768 &&
            Out.Gamma[Ref] == -32768 && Out.Delta[Ref] == -32768,
            "gm invalid out sentinel %u", Ref);
      CHECK(Out.WmType[Ref] == 2u && Out.ShearValid[Ref] == 0u,
            "gm invalid out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u, "gm invalid mode %u",
            Ref);
   }

   /* 平移（1）在 wminvalid 为 1 时保持 1u，GlobalModel 保留原平移 wmmat，
    * shear 仍按算出的 0 写。 */
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[0] = 1000 + (int32_t)Ref * 16;
      Pp.frame_refs[Ref].wmmat[1] = -2000 - (int32_t)Ref * 16;
      Pp.frame_refs[Ref].wmmat[2] = 1 << 16;
      Pp.frame_refs[Ref].wmmat[3] = 0;
      Pp.frame_refs[Ref].wmmat[4] = 0;
      Pp.frame_refs[Ref].wmmat[5] = 1 << 16;
      Pp.frame_refs[Ref].wmtype = 1u;
      Pp.frame_refs[Ref].wminvalid = 1u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm invalid trans ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 1000 + (int32_t)Ref * 16 &&
            gm_get_s32(E + 4u) == -2000 - (int32_t)Ref * 16,
            "gm invalid trans mat 0/1 %u", Ref);
      CHECK(gm_get_s32(E + 8u) == 0 && gm_get_s32(E + 12u) == 65536 &&
            gm_get_s32(E + 16u) == 0 && gm_get_s32(E + 20u) == 65536,
            "gm invalid trans mat 2..5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == 0 && gm_get_s16(E + 26u) == 0 &&
            gm_get_s16(E + 28u) == 0 && gm_get_s16(E + 30u) == 0,
            "gm invalid trans params %u", Ref);
      CHECK(Out.WmType[Ref] == 1u && Out.ShearValid[Ref] == 1u,
            "gm invalid trans out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 1u,
            "gm invalid trans mode %u", Ref);
   }
}

/* 参考被缩放（规范 5.9.8 的 is_scaled）：DXVA 的 frame_refs[].width 是参考放大后
 * 的宽，本帧取缩小后的编码宽。旋转缩放与仿射在参考被缩放时保留方式 2 与原
 * wmmat[0..5]，把四个 shear 参数写 -32768 哨兵、ShearValid 置 0；同尺寸的参考
 * 保持方式 2 与按规范算出的 shear。宽高为 0 视为前端未填、不缩放，只有高不同仍
 * 判被缩放；平移（方式 1）在参考被缩放下保持 1u 且 shear 不受影响。 */
static void
test_gm_ref_scaled (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   /* 参考 0～3 与当前帧同尺寸，参考 4～6 宽高不同（1920 × 1080 对 352 × 288）。 */
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].width = 352u;
      Pp.frame_refs[Ref].height = 288u;
      Pp.frame_refs[Ref].wmmat[2] = 73728;
      Pp.frame_refs[Ref].wmmat[3] = 4096;
      Pp.frame_refs[Ref].wmmat[4] = -4096;
      Pp.frame_refs[Ref].wmmat[5] = 73728;
      Pp.frame_refs[Ref].wmtype = 2u;
   }
   for (Ref = 4u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].width = 1920u;
      Pp.frame_refs[Ref].height = 1080u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm scaled ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 0 && gm_get_s32(E + 4u) == 0,
            "gm scaled mat 0/1 %u", Ref);
      CHECK(gm_get_s32(E + 8u) == 4096 && gm_get_s32(E + 12u) == 73728 &&
            gm_get_s32(E + 16u) == -4096 && gm_get_s32(E + 20u) == 73728,
            "gm scaled mat %u", Ref);
      if (Ref < 4u) {
         CHECK(gm_get_s16(E + 24u) == 8192 && gm_get_s16(E + 26u) == 4096 &&
               gm_get_s16(E + 28u) == -3648 && gm_get_s16(E + 30u) == 8448,
               "gm scaled params %u", Ref);
         CHECK(Out.WmType[Ref] == 2u && Out.ShearValid[Ref] == 1u,
               "gm scaled out %u", Ref);
         CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u,
               "gm scaled mode %u", Ref);
      } else {
         CHECK(gm_get_s16(E + 24u) == -32768 && gm_get_s16(E + 26u) == -32768 &&
               gm_get_s16(E + 28u) == -32768 && gm_get_s16(E + 30u) == -32768,
               "gm scaled sentinel %u", Ref);
         CHECK(Out.Alpha[Ref] == -32768 && Out.Beta[Ref] == -32768 &&
               Out.Gamma[Ref] == -32768 && Out.Delta[Ref] == -32768,
               "gm scaled out sentinel %u", Ref);
         CHECK(Out.WmType[Ref] == 2u && Out.ShearValid[Ref] == 0u,
               "gm scaled out %u", Ref);
         CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u,
               "gm scaled mode %u", Ref);
      }
   }

   /* 宽高都是 0 视为前端未填、按未缩放处理（方式 2 与正常 shear）；只有高度不同
    * （289 对 288）仍判被缩放，方式 2 不变但 shear 写哨兵。 */
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].width = 0u;
      Pp.frame_refs[Ref].height = 0u;
   }
   Pp.frame_refs[1].height = 289u;
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm scaled zero ok");
   CHECK(REGVAL_AT(Set, GmReg[1], GM_MODE) == 2u, "gm scaled height only");
   CHECK(Out.WmType[1] == 2u && Out.ShearValid[1] == 0u &&
         gm_get_s16(Buf + GM_ENTRY(1) + 24u) == -32768,
         "gm scaled height only sentinel");
   CHECK(REGVAL_AT(Set, GmReg[0], GM_MODE) == 2u, "gm scaled unknown size");
   CHECK(Out.WmType[0] == 2u && Out.ShearValid[0] == 1u &&
         gm_get_s16(Buf + GM_ENTRY(0) + 24u) == 8192,
         "gm scaled unknown size shear");

   /* 本帧超分时 DXVA 的 width 是放大宽（704），编码宽是 469，参考宽 704 与编码宽
    * 不同，按 gm_ref_scaled 判被缩放：方式 2 保持，原 wmmat 保留，四个 shear 参数
    * 写 -32768 哨兵。 */
   make_gm_pp(&Pp);
   Pp.width = 704u;
   Pp.height = 288u;
   Pp.coding.superres = 1u;
   Pp.superres_denom = 12u;
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].width = 704u;
      Pp.frame_refs[Ref].height = 288u;
      Pp.frame_refs[Ref].wmmat[2] = 73728;
      Pp.frame_refs[Ref].wmmat[3] = 4096;
      Pp.frame_refs[Ref].wmmat[4] = -4096;
      Pp.frame_refs[Ref].wmmat[5] = 73728;
      Pp.frame_refs[Ref].wmtype = 2u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm scaled superres ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 8u) == 4096 && gm_get_s32(E + 12u) == 73728 &&
            gm_get_s32(E + 16u) == -4096 && gm_get_s32(E + 20u) == 73728,
            "gm scaled superres mat %u", Ref);
      CHECK(gm_get_s16(E + 24u) == -32768 && gm_get_s16(E + 26u) == -32768 &&
            gm_get_s16(E + 28u) == -32768 && gm_get_s16(E + 30u) == -32768,
            "gm scaled superres sentinel %u", Ref);
      CHECK(Out.WmType[Ref] == 2u && Out.ShearValid[Ref] == 0u,
            "gm scaled superres out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u,
            "gm scaled superres mode %u", Ref);
   }

   /* 平移（方式 1）在参考被缩放下保持 1u、原平移 wmmat 与算出的 0 shear。 */
   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].width = 352u;
      Pp.frame_refs[Ref].height = 288u;
      Pp.frame_refs[Ref].wmmat[0] = 1000 + (int32_t)Ref * 16;
      Pp.frame_refs[Ref].wmmat[1] = -2000 - (int32_t)Ref * 16;
      Pp.frame_refs[Ref].wmtype = 1u;
   }
   for (Ref = 4u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].width = 1920u;
      Pp.frame_refs[Ref].height = 1080u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm scaled trans ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 1000 + (int32_t)Ref * 16 &&
            gm_get_s32(E + 4u) == -2000 - (int32_t)Ref * 16 &&
            gm_get_s32(E + 12u) == 65536 && gm_get_s32(E + 20u) == 65536,
            "gm scaled trans mat %u", Ref);
      CHECK(gm_get_s16(E + 24u) == 0 && gm_get_s16(E + 26u) == 0 &&
            gm_get_s16(E + 28u) == 0 && gm_get_s16(E + 30u) == 0,
            "gm scaled trans params %u", Ref);
      CHECK(Out.WmType[Ref] == 1u && Out.ShearValid[Ref] == 1u,
            "gm scaled trans out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 1u,
            "gm scaled trans mode %u", Ref);
   }
}

/* 空指针、可省的出参、返回原因码时清 0，以及原因码的短名。 */
static void
test_gm_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   VCODEC_LAYOUT_ERROR E;

   make_gm_pp(&Pp);

   CHECK(vcodec_av1_gm_params(NULL, Buf, &Set, &Out, &E) ==
         VCODEC_AV1_GM_REJ_POINTER, "gm null pp");
   CHECK(strcmp(E.Field, "pp") == 0, "gm null pp field %s", E.Field);
   CHECK(vcodec_av1_gm_params(&Pp, NULL, &Set, &Out, &E) ==
         VCODEC_AV1_GM_REJ_POINTER, "gm null buf");
   CHECK(strcmp(E.Field, "global_model") == 0, "gm null buf field %s",
         E.Field);
   CHECK(vcodec_av1_gm_params(&Pp, Buf, NULL, &Out, &E) ==
         VCODEC_AV1_GM_REJ_POINTER, "gm null set");
   CHECK(strcmp(E.Field, "set") == 0, "gm null set field %s", E.Field);

   CHECK(run_gm(&Pp, Buf, &Set, NULL, NULL) == VCODEC_AV1_GM_OK,
         "gm null out");
   memset(&Out, 0xFF, sizeof(Out));
   CHECK(vcodec_av1_gm_params(NULL, Buf, &Set, &Out, NULL) ==
         VCODEC_AV1_GM_REJ_POINTER, "gm out cleared");
   CHECK(Out.WmType[0] == 0u && Out.Alpha[6] == 0, "gm out cleared fields");

   CHECK(strcmp(vcodec_av1_gm_reason_name(VCODEC_AV1_GM_OK), "OK") == 0,
         "gm reason name ok");
   CHECK(strcmp(vcodec_av1_gm_reason_name(VCODEC_AV1_GM_REJ_POINTER),
                "POINTER") == 0, "gm reason name pointer");
   CHECK(strcmp(vcodec_av1_gm_reason_name(99u), "?") == 0,
         "gm reason name unknown");
}

/* ------------------------------------------------------------------ *
 * 后处理器输出段（vcodec_av1_pp.c）的主机单测。期望值按主线的写法手算：
 * 寄存器 322 的输出格式（P010 1、NV12 3）与输入格式 0，寄存器 329 的两个
 * 行距，寄存器 331 的输入宽高（图像宽高的一半，向上取整），寄存器 332 的输出
 * 宽高（输入的两倍），寄存器
 * 394 的重复次数，以及色度地址 = 输出起点 + 行距 × 对齐高度。
 * ------------------------------------------------------------------ */

/* 运行一次后处理器输出段。Set 由调用方清 0，与入口的做法相同。 */
static uint32_t
run_pp (const DXVA_PicParams_AV1 *Pp, const VCODEC_AV1_PP_OUT *PpLayout,
        uint64_t Addr, VCODEC_AV1_REG_SET *Set, VCODEC_AV1_PP *Out,
        VCODEC_LAYOUT_ERROR *Err)
{
   memset(Set, 0, sizeof(*Set));
   return vcodec_av1_pp_params(Pp, PpLayout, Addr, Set, Out, Err);
}

/* 后处理器寄存器的字段：输出开关、两个格式、两个行距、两个尺寸与重复次数。 */
static void
check_pp_regs (const char *Name, const VCODEC_AV1_REG_SET *Set,
               uint32_t Format, uint32_t Stride, uint32_t InW, uint32_t InH,
               uint32_t OutW, uint32_t OutH)
{
   CHECK(REGVAL(*Set, REG_PP_OUT, PP_OUT_ENABLE) == 1u, "%s: out enable",
         Name);
   CHECK(REGVAL(*Set, REG_PP_FORMAT, PP_OUT_FORMAT) == Format,
         "%s: out format %u", Name,
         REGVAL(*Set, REG_PP_FORMAT, PP_OUT_FORMAT));
   CHECK(REGVAL(*Set, REG_PP_FORMAT, PP_IN_FORMAT) == 0u, "%s: in format",
         Name);
   CHECK(REGVAL(*Set, REG_PP_STRIDE, PP_Y_STRIDE) == Stride,
         "%s: y stride %u", Name, REGVAL(*Set, REG_PP_STRIDE, PP_Y_STRIDE));
   CHECK(REGVAL(*Set, REG_PP_STRIDE, PP_C_STRIDE) == Stride,
         "%s: c stride %u", Name, REGVAL(*Set, REG_PP_STRIDE, PP_C_STRIDE));
   CHECK(REGVAL(*Set, REG_PP_IN_DIM, PP_IN_WIDTH) == InW,
         "%s: in width %u", Name, REGVAL(*Set, REG_PP_IN_DIM, PP_IN_WIDTH));
   CHECK(REGVAL(*Set, REG_PP_IN_DIM, PP_IN_HEIGHT) == InH,
         "%s: in height %u", Name, REGVAL(*Set, REG_PP_IN_DIM, PP_IN_HEIGHT));
   CHECK(REGVAL(*Set, REG_PP_OUT_DIM, PP_OUT_WIDTH) == OutW,
         "%s: out width %u", Name, REGVAL(*Set, REG_PP_OUT_DIM, PP_OUT_WIDTH));
   CHECK(REGVAL(*Set, REG_PP_OUT_DIM, PP_OUT_HEIGHT) == OutH,
         "%s: out height %u", Name,
         REGVAL(*Set, REG_PP_OUT_DIM, PP_OUT_HEIGHT));
   CHECK(REGVAL(*Set, REG_PP_DUP, PP0_DUP_HOR) == 1u, "%s: pp0 dup hor",
         Name);
   CHECK(REGVAL(*Set, REG_PP_DUP, PP0_DUP_VER) == 1u, "%s: pp0 dup ver",
         Name);
   CHECK(REGVAL(*Set, REG_PP_DUP, PP1_DUP_HOR) == 0u, "%s: pp1 dup hor",
         Name);
   CHECK(REGVAL(*Set, REG_PP_DUP, PP1_DUP_VER) == 0u, "%s: pp1 dup ver",
         Name);
   /* 寄存器 260 的九个字段全部为 0：总开关、上下变换、裁剪、混合、抖动与 P010
    * 格式位。 */
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_ENABLE) == 0u, "%s: pp enable", Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_DOWN_LEVEL) == 0u, "%s: pp down level",
         Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_UP_LEVEL) == 0u, "%s: pp up level", Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_CROP) == 0u, "%s: pp crop", Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_FORMAT_CUSTOM1) == 0u,
         "%s: pp format custom1", Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_FORMAT_P010) == 0u, "%s: pp p010", Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_ABLEND_CROP) == 0u, "%s: pp ablend crop",
         Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_DITHER) == 0u, "%s: pp dither", Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_BLEND) == 0u, "%s: pp blend", Name);
   CHECK(Set->Value[VDPU981_REG_PP_CTRL >> 2] == 0u, "%s: pp ctrl zero", Name);
}

/* 352×288 的 NV12：行距 352、对齐高度 288，色度起点是 352 × 288 = 101,376。 */
static void
test_pp_nv12 (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   L = layout_ok(352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u,
                 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x10000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp nv12 ok");
   check_pp_regs("pp nv12", &Set, VCODEC_AV1_PP_FORMAT_NV12, 352u, 176u, 144u,
                 352u, 288u);
   CHECK(Out.LumaAddr == 0x10000000u, "pp nv12 luma %llx",
         (unsigned long long)Out.LumaAddr);
   CHECK(Out.ChromaAddr == 0x10018C00u, "pp nv12 chroma %llx",
         (unsigned long long)Out.ChromaAddr);
}

/* 66×66 的 P010：行距 144、对齐高度 72，色度起点是 144 × 72 = 10,368；
 * 输出起点取 4 GiB 以上，核对地址按 64 位原样带回。 */
static void
test_pp_p010 (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   Pp.width = 66u;
   Pp.height = 66u;
   L = layout_ok(66u, 66u, 10u, 1u, VCODEC_AV1_PP_FORMAT_P010, 144u, 72u, 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x123456789ull, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp p010 ok");
   check_pp_regs("pp p010", &Set, VCODEC_AV1_PP_FORMAT_P010, 144u, 33u, 33u,
                 66u, 66u);
   CHECK(Out.LumaAddr == 0x123456789ull, "pp p010 luma %llx",
         (unsigned long long)Out.LumaAddr);
   CHECK(Out.ChromaAddr == 0x123459009ull, "pp p010 chroma %llx",
         (unsigned long long)Out.ChromaAddr);
}

/* 1920×1080 的 P010：行距 3840、对齐高度 1088，色度起点是 3840 × 1088 =
 * 4,177,920，不用可见高度 1080。 */
static void
test_pp_1080 (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   Pp.width = 1920u;
   Pp.height = 1080u;
   L = layout_ok(1920u, 1080u, 10u, 1u, VCODEC_AV1_PP_FORMAT_P010, 3840u,
                 1088u, 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x20000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp 1080 ok");
   check_pp_regs("pp 1080", &Set, VCODEC_AV1_PP_FORMAT_P010, 3840u, 960u, 540u,
                 1920u, 1080u);
   CHECK(Out.ChromaAddr == 0x203FC000u, "pp 1080 chroma %llx",
         (unsigned long long)Out.ChromaAddr);
}

/* 64×64 的 NV12：尺寸下限。行距 64、对齐高度 64，色度起点是 64 × 64 = 4096；
 * 输入宽高是 32 × 32，四个 16 位字段都不溢出。 */
static void
test_pp_min (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   Pp.width = 64u;
   Pp.height = 64u;
   L = layout_ok(64u, 64u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 64u, 64u, 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x10000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp min ok");
   check_pp_regs("pp min", &Set, VCODEC_AV1_PP_FORMAT_NV12, 64u, 32u, 32u,
                 64u, 64u);
   CHECK(Out.LumaAddr == 0x10000000u, "pp min luma %llx",
         (unsigned long long)Out.LumaAddr);
   CHECK(Out.ChromaAddr == 0x10001000u, "pp min chroma %llx",
         (unsigned long long)Out.ChromaAddr);
}

/* 4096×2304 的 P010：尺寸上限。行距 8192、对齐高度 2304，色度起点是
 * 8192 × 2304 = 18,874,368；输入宽高是 2048 × 1152，输出宽高 4096 × 2304 都
 * 落在 16 位字段内。 */
static void
test_pp_max (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   Pp.width = 4096u;
   Pp.height = 2304u;
   L = layout_ok(4096u, 2304u, 10u, 1u, VCODEC_AV1_PP_FORMAT_P010, 8192u,
                 2304u, 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x30000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp max ok");
   check_pp_regs("pp max", &Set, VCODEC_AV1_PP_FORMAT_P010, 8192u, 2048u,
                 1152u, 4096u, 2304u);
   CHECK(Out.LumaAddr == 0x30000000u, "pp max luma %llx",
         (unsigned long long)Out.LumaAddr);
   CHECK(Out.ChromaAddr == 0x31200000u, "pp max chroma %llx",
         (unsigned long long)Out.ChromaAddr);
}

/* 奇数宽高：后处理器只输出输入宽高两倍的像素，输入
 * 宽高向上取整，输出宽高是它的两倍。Argon test1115 的 142×67 P010（行距 288、
 * 对齐高度 72）按向下取整写 71 × 33、142 × 66 时，开发板输出的第 66 行亮度与
 * 第 33 行色度是填充值；应写 71 × 34、142 × 68。165×123 的 NV12（行距 176、
 * 对齐高度 128）宽高都是奇数，应写 83 × 62、166 × 124。多出的一列一行落在
 * 行距与对齐高度之内，色度起点仍是行距 × 对齐高度。 */
static void
test_pp_odd (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   Pp.width = 142u;
   Pp.height = 67u;
   L = layout_ok(142u, 67u, 10u, 1u, VCODEC_AV1_PP_FORMAT_P010, 288u, 72u, 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x10000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp odd height ok");
   check_pp_regs("pp odd height", &Set, VCODEC_AV1_PP_FORMAT_P010, 288u, 71u,
                 34u, 142u, 68u);
   CHECK(68u <= L.Pp.HeightAligned, "pp odd height: rows %u",
         L.Pp.HeightAligned);
   CHECK(Out.LumaAddr == 0x10000000u, "pp odd height luma %llx",
         (unsigned long long)Out.LumaAddr);
   CHECK(Out.ChromaAddr == 0x10005100u, "pp odd height chroma %llx",
         (unsigned long long)Out.ChromaAddr);

   make_state_pp(&Pp);
   Pp.width = 165u;
   Pp.height = 123u;
   L = layout_ok(165u, 123u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 176u, 128u, 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x10000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp odd both ok");
   check_pp_regs("pp odd both", &Set, VCODEC_AV1_PP_FORMAT_NV12, 176u, 83u,
                 62u, 166u, 124u);
   CHECK(166u <= L.Pp.Stride && 124u <= L.Pp.HeightAligned,
         "pp odd both: stride %u rows %u", L.Pp.Stride, L.Pp.HeightAligned);
   CHECK(Out.ChromaAddr == 0x10005800u, "pp odd both chroma %llx",
         (unsigned long long)Out.ChromaAddr);
}

/* 只按位或：寄存器 322 的水平缩放比与寄存器 260 的混合位由别的用途预先写入，
 * 本段不动它们。 */
static void
test_pp_keep (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   L = layout_ok(352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u,
                 0u);
   memset(&Set, 0, sizeof(Set));
   Set.Value[VDPU981_REG_PP_FORMAT >> 2] = 0x00012345u;
   Set.Value[VDPU981_REG_PP_CTRL >> 2] = 0x00200000u;
   CHECK(vcodec_av1_pp_params(&Pp, &L.Pp, 0x10000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp keep ok");
   CHECK((Set.Value[VDPU981_REG_PP_FORMAT >> 2] & 0x0003FFFFu) == 0x00012345u,
         "pp keep hratio");
   CHECK((Set.Value[VDPU981_REG_PP_CTRL >> 2] & 0x00200000u) != 0u,
         "pp keep blend");
}

/* 空指针、地址为 0、格式不在范围、可省的出参、返回原因码时 Out 清 0 而 Set
 * 不动，以及原因码的短名。 */
static void
test_pp_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;
   VCODEC_LAYOUT_ERROR E;
   uint32_t Bad;

   make_state_pp(&Pp);
   L = layout_ok(352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u,
                 0u);

   CHECK(vcodec_av1_pp_params(NULL, &L.Pp, 0x10000000u, &Set, &Out, &E) ==
         VCODEC_AV1_PP_REJ_POINTER, "pp null pp");
   CHECK(strcmp(E.Field, "pp") == 0, "pp null pp field %s", E.Field);
   CHECK(vcodec_av1_pp_params(&Pp, NULL, 0x10000000u, &Set, &Out, &E) ==
         VCODEC_AV1_PP_REJ_POINTER, "pp null layout");
   CHECK(strcmp(E.Field, "pp_layout") == 0, "pp null layout field %s", E.Field);
   CHECK(vcodec_av1_pp_params(&Pp, &L.Pp, 0x10000000u, NULL, &Out, &E) ==
         VCODEC_AV1_PP_REJ_POINTER, "pp null set");
   CHECK(strcmp(E.Field, "set") == 0, "pp null set field %s", E.Field);

   CHECK(run_pp(&Pp, &L.Pp, 0u, &Set, &Out, &E) == VCODEC_AV1_PP_REJ_ADDR,
         "pp addr zero");
   CHECK(strcmp(E.Field, "output_addr") == 0 && E.Value == 0u,
         "pp addr zero reason");

   /* 格式不在范围：0、2、10（NV15）与 0xFFFF 各一例。 */
   for (Bad = 0u; Bad < 4u; Bad++) {
      VCODEC_AV1_PP_OUT PpLayout = L.Pp;
      uint32_t Format = (Bad == 0u) ? 0u : (Bad == 1u) ? 2u
                        : (Bad == 2u) ? 10u : 0xFFFFu;

      PpLayout.Format = Format;
      memset(&Set, 0, sizeof(Set));
      Set.Value[VDPU981_REG_PP_OUT >> 2] = 0x000000FFu;
      memset(&Out, 0xFF, sizeof(Out));
      CHECK(vcodec_av1_pp_params(&Pp, &PpLayout, 0x10000000u, &Set, &Out,
                                 &E) == VCODEC_AV1_PP_REJ_FORMAT,
            "pp format %u", Format);
      CHECK(E.Field != NULL && strcmp(E.Field, "pp_format") == 0 &&
            E.Value == Format, "pp format %u reason", Format);
      CHECK(Set.Value[VDPU981_REG_PP_OUT >> 2] == 0x000000FFu,
            "pp format %u set untouched", Format);
      CHECK(Out.LumaAddr == 0u && Out.ChromaAddr == 0u,
            "pp format %u out cleared", Format);
   }

   CHECK(run_pp(&Pp, &L.Pp, 0x10000000u, &Set, NULL, NULL) ==
         VCODEC_AV1_PP_OK, "pp null out");

   CHECK(strcmp(vcodec_av1_pp_reason_name(VCODEC_AV1_PP_OK), "OK") == 0,
         "pp reason name ok");
   CHECK(strcmp(vcodec_av1_pp_reason_name(VCODEC_AV1_PP_REJ_POINTER),
                "POINTER") == 0, "pp reason name pointer");
   CHECK(strcmp(vcodec_av1_pp_reason_name(VCODEC_AV1_PP_REJ_ADDR), "ADDR") == 0,
         "pp reason name addr");
   CHECK(strcmp(vcodec_av1_pp_reason_name(VCODEC_AV1_PP_REJ_FORMAT),
                "FORMAT") == 0, "pp reason name format");
   CHECK(strcmp(vcodec_av1_pp_reason_name(99u), "?") == 0,
         "pp reason name unknown");
}

int
main (void)
{
   test_gm_div_lut();
   test_gm_identity();
   test_gm_identity_zero();
   test_gm_translation();
   test_gm_rotzoom();
   test_gm_affine();
   test_gm_shear_invalid();
   test_gm_shear_range();
   test_gm_wminvalid();
   test_gm_ref_scaled();
   test_gm_reason();
   test_pp_nv12();
   test_pp_p010();
   test_pp_1080();
   test_pp_min();
   test_pp_max();
   test_pp_odd();
   test_pp_keep();
   test_pp_reason();

   if (failures) {
      printf("vcodec_av1_gm: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_av1_gm: all passed\n");
   return 0;
}
