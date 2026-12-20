/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VDPU381 的 HEVC 寄存器定义（vdpu381_hevc_regs.h）、缓冲布局
 * （vcodec_hevc_layout.c）与 SPS/PPS 格（vcodec_hevc_pps.c）的主机单测。
 *
 * 核对九件事：
 *   - 参数段（寄存器 64～112）的划分：寄存器常量与保留段首尾相接，恰好覆盖
 *     整段，不重叠、不遗漏。
 *   - 参考的 POC 与有效位：十六个参考的 POC 依次排到 reg082；十五个有效位
 *     每四位一组，组后留四位。
 *   - reg103 与 reg104 的字段：移位与宽度之和不超过 32 位，取值拼成寄存器字
 *     后与手算相同。
 *   - POC 高位：前十五个格落在 reg200 与 reg201，当前图的格在 reg204。
 *   - 地址标志集合：与 H.264 相同，reg160 与 reg162 不在集合里；格式号 0 与
 *     reg009 的 dec_mode 0 同号。
 *   - 缓冲布局：尺寸界、CTB 16/32/64 的 colmv、10 位字节宽的四种余数、行距与
 *     对齐高度的边界、私有表的四段偏移。
 *   - SPS/PPS 格：字段的位与宽度、无 tile、均匀与非均匀 tile、PCM 开与关、
 *     有符号字段与 log2 字段的两端、越界的拒绝。
 *   - 缩放表：1,360 字节布局的逐段核对、全 16、mesa 的缺省表、DC 项、
 *     4×4 与 8×8 的对角线扫描往返、关着时不写与使能而没有矩阵的拒绝。
 *   - 参考与 POC：有效与空参考、缺失表面与 colmv 无效的槽、错误参考的选法、
 *     缺失参考位图、POC 高位的 3、reg099 与 reg103 的位序、负值与大的 POC。
 * 文档：VID-REG-HEVC
 */

#include <stdio.h>
#include <string.h>

#include "vdpu381_hevc_regs.h"
#include "vcodec_hevc.h"
#include "vcodec_wtab.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

struct field {
   const char *name;
   uint32_t    reg;
   uint32_t    shift;
   uint32_t    width;
};

/* 本头里定义了移位与宽度的全部字段。 */
static const struct field fields[] = {
   { "reg103.ref_same_layer", VDPU381_REG_HEVC_REF_SAME_LAYER,
     VDPU381_REG103_HEVC_REF_SAME_LAYER_SHIFT,
     VDPU381_REG103_HEVC_REF_SAME_LAYER_WIDTH },
   { "reg104.poc_lsb_not_present", VDPU381_REG_HEVC_LAYER,
     VDPU381_REG104_HEVC_POC_LSB_NOT_PRESENT_SHIFT,
     VDPU381_REG104_HEVC_POC_LSB_NOT_PRESENT_WIDTH },
   { "reg104.num_direct_ref_layers", VDPU381_REG_HEVC_LAYER,
     VDPU381_REG104_HEVC_NUM_DIRECT_REF_LAYERS_SHIFT,
     VDPU381_REG104_HEVC_NUM_DIRECT_REF_LAYERS_WIDTH },
   { "reg104.num_reflayer_pics", VDPU381_REG_HEVC_LAYER,
     VDPU381_REG104_HEVC_NUM_REFLAYER_PICS_SHIFT,
     VDPU381_REG104_HEVC_NUM_REFLAYER_PICS_WIDTH },
   { "reg104.default_ref_layers_active", VDPU381_REG_HEVC_LAYER,
     VDPU381_REG104_HEVC_DEFAULT_REF_LAYERS_ACTIVE_SHIFT,
     VDPU381_REG104_HEVC_DEFAULT_REF_LAYERS_ACTIVE_WIDTH },
   { "reg104.max_one_active_ref_layer", VDPU381_REG_HEVC_LAYER,
     VDPU381_REG104_HEVC_MAX_ONE_ACTIVE_REF_LAYER_SHIFT,
     VDPU381_REG104_HEVC_MAX_ONE_ACTIVE_REF_LAYER_WIDTH },
   { "reg104.poc_reset_info_present", VDPU381_REG_HEVC_LAYER,
     VDPU381_REG104_HEVC_POC_RESET_INFO_PRESENT_SHIFT,
     VDPU381_REG104_HEVC_POC_RESET_INFO_PRESENT_WIDTH },
   { "reg104.vps_poc_lsb_aligned", VDPU381_REG_HEVC_LAYER,
     VDPU381_REG104_HEVC_VPS_POC_LSB_ALIGNED_SHIFT,
     VDPU381_REG104_HEVC_VPS_POC_LSB_ALIGNED_WIDTH },
   { "reg104.mvc_poc15_valid", VDPU381_REG_HEVC_LAYER,
     VDPU381_REG104_HEVC_MVC_POC15_VALID_SHIFT,
     VDPU381_REG104_HEVC_MVC_POC15_VALID_WIDTH },
};

/* 参数段的一段：首个寄存器偏移与占几个寄存器。段按升序排，首尾相接。 */
static const struct span {
   const char *name;
   uint32_t    reg;
   uint32_t    count;
} param_spans[] = {
   { "reg064",             VDPU381_REG_H26X_SET,          1u },
   { "reg065",             VDPU381_REG_CUR_TOP_POC,       1u },
   { "reg066",             VDPU381_REG_CUR_BOT_POC,       1u },
   { "reg067-082",         VDPU381_REG_HEVC_REF_POC,      VDPU381_HEVC_REF_POC_COUNT },
   { "reg083-098",         VDPU381_REG_HEVC_RSVD_83,      VDPU381_HEVC_RSVD_83_COUNT },
   { "reg099",             VDPU381_REG_HEVC_REF_VALID,    1u },
   { "reg100-102",         VDPU381_REG_HEVC_RSVD_100,     VDPU381_HEVC_RSVD_100_COUNT },
   { "reg103",             VDPU381_REG_HEVC_REF_SAME_LAYER, 1u },
   { "reg104",             VDPU381_REG_HEVC_LAYER,        1u },
   { "reg105-111",         VDPU381_REG_HEVC_RSVD_105,     VDPU381_HEVC_RSVD_105_COUNT },
   { "reg112",             VDPU381_REG_ERROR_REF_INFO,    1u },
};

/* 参数段的划分：首段从寄存器 64 起，段与段首尾相接，末段到寄存器 112 为止，
 * 每个偏移都是 4 字节的倍数。 */
static void
test_param_spans (void)
{
   uint32_t expect = VDPU381_SEG_PARAM_BASE;
   unsigned i;

   CHECK(param_spans[0].reg == VDPU381_SEG_PARAM_BASE,
         "first span 0x%x, segment starts at 0x%x", param_spans[0].reg,
         VDPU381_SEG_PARAM_BASE);

   for (i = 0u; i < sizeof(param_spans) / sizeof(param_spans[0]); i++) {
      const struct span *s = &param_spans[i];

      CHECK(s->reg == expect, "%s starts at 0x%x, expected 0x%x", s->name,
            s->reg, expect);
      CHECK(s->reg % 4u == 0u, "%s: 0x%x not 4-byte aligned", s->name,
            s->reg);
      CHECK(s->count > 0u, "%s: empty span", s->name);
      expect = s->reg + s->count * 4u;
   }

   CHECK(expect - 4u == VDPU381_SEG_PARAM_END,
         "last span ends at 0x%x, segment ends at 0x%x", expect - 4u,
         VDPU381_SEG_PARAM_END);

   /* 十六个参考的 POC 占十六个寄存器，最后一个在 0x148。 */
   CHECK(VDPU381_HEVC_REF_POC_COUNT == 16u, "ref POC count %u",
         VDPU381_HEVC_REF_POC_COUNT);
   CHECK(VDPU381_HEVC_REF_POC_REG(VDPU381_HEVC_REF_POC_COUNT - 1u) ==
         0x148u, "ref 15 POC reg 0x%x",
         VDPU381_HEVC_REF_POC_REG(VDPU381_HEVC_REF_POC_COUNT - 1u));
}

/* 参考的 POC：第 ref 个在 0x10C + 4 * ref。 */
static void
test_ref_poc (void)
{
   unsigned ref;

   for (ref = 0u; ref < VDPU381_HEVC_REF_POC_COUNT; ref++) {
      CHECK(VDPU381_HEVC_REF_POC_REG(ref) == 0x10Cu + 4u * ref,
            "ref %u: reg 0x%x", ref, VDPU381_HEVC_REF_POC_REG(ref));
      CHECK(VDPU381_HEVC_REF_POC_REG(ref) < VDPU381_REG_HEVC_RSVD_83,
            "ref %u: reg 0x%x runs into reg083", ref,
            VDPU381_HEVC_REF_POC_REG(ref));
   }
}

/* 参考有效位：十五位，每四位一组，组后留四位；最高位在 bit 26。 */
static void
test_ref_valid (void)
{
   static const uint32_t shifts[15] = {
      0u, 1u, 2u, 3u, 8u, 9u, 10u, 11u, 16u, 17u, 18u, 19u, 24u, 25u, 26u,
   };
   unsigned ref;

   CHECK(VDPU381_HEVC_REF_VALID_COUNT == 15u, "ref valid count %u",
         VDPU381_HEVC_REF_VALID_COUNT);
   CHECK(VDPU381_HEVC_REF_VALID_COUNT == VDPU381_HEVC_POC_HIGH_REFS,
         "valid bits %u, POC high slots %u", VDPU381_HEVC_REF_VALID_COUNT,
         VDPU381_HEVC_POC_HIGH_REFS);

   for (ref = 0u; ref < VDPU381_HEVC_REF_VALID_COUNT; ref++) {
      uint32_t shift = VDPU381_HEVC_REF_VALID_SHIFT(ref);

      CHECK(shift == shifts[ref], "ref %u: shift %u, expected %u", ref, shift,
            shifts[ref]);
      CHECK(shift + VDPU381_HEVC_REF_VALID_WIDTH <= 32u,
            "ref %u: bit %u past the register", ref, shift);
      CHECK(vdpu381_field_pack(1u, shift, VDPU381_HEVC_REF_VALID_WIDTH) ==
            (1u << shifts[ref]), "ref %u: pack 1 is not bit %u", ref, shift);
   }

   /* 组内四位是参考，组后四位留 0：一个满的 reg099 只有低四位与每组的前四位
    * 置 1，其余为 0。 */
   {
      uint32_t full = 0u;

      for (ref = 0u; ref < VDPU381_HEVC_REF_VALID_COUNT; ref++)
         full |= vdpu381_field_pack(1u, VDPU381_HEVC_REF_VALID_SHIFT(ref),
                                    VDPU381_HEVC_REF_VALID_WIDTH);
      CHECK(full == 0x070F0F0Fu, "all valid bits set to 0x%x, expected 0x070F0F0F",
            full);
   }
}

/* reg103 与 reg104：字段不越出寄存器、不重叠；取值拼成寄存器字与手算相同。 */
static void
test_layer_fields (void)
{
   uint32_t i;
   uint32_t w;

   for (i = 0u; i < sizeof(fields) / sizeof(fields[0]); i++) {
      const struct field *f = &fields[i];

      CHECK(f->reg == VDPU381_REG_HEVC_REF_SAME_LAYER ||
            f->reg == VDPU381_REG_HEVC_LAYER,
            "%s: reg 0x%x is not a layered register", f->name, f->reg);
      CHECK(f->width > 0u, "%s: zero width", f->name);
      CHECK(f->shift + f->width <= 32u, "%s: shift %u + width %u exceeds 32",
            f->name, f->shift, f->width);
   }

   /* reg104 的八个字段依次占 bit 0、1～6、8～13、14、15、16、17、18；位 7 与
    * 位 19～31 留 0。 */
   CHECK(VDPU381_REG104_HEVC_POC_LSB_NOT_PRESENT_SHIFT == 0u, "bit 0");
   CHECK(VDPU381_REG104_HEVC_NUM_DIRECT_REF_LAYERS_SHIFT == 1u, "bit 1");
   CHECK(VDPU381_REG104_HEVC_NUM_DIRECT_REF_LAYERS_WIDTH == 6u, "6 bits");
   CHECK(VDPU381_REG104_HEVC_NUM_REFLAYER_PICS_SHIFT == 8u, "bit 8");
   CHECK(VDPU381_REG104_HEVC_DEFAULT_REF_LAYERS_ACTIVE_SHIFT == 14u, "bit 14");
   CHECK(VDPU381_REG104_HEVC_MAX_ONE_ACTIVE_REF_LAYER_SHIFT == 15u, "bit 15");
   CHECK(VDPU381_REG104_HEVC_POC_RESET_INFO_PRESENT_SHIFT == 16u, "bit 16");
   CHECK(VDPU381_REG104_HEVC_VPS_POC_LSB_ALIGNED_SHIFT == 17u, "bit 17");
   CHECK(VDPU381_REG104_HEVC_MVC_POC15_VALID_SHIFT == 18u, "bit 18");
   CHECK(VDPU381_REG104_HEVC_MVC_POC15_VALID_SHIFT +
         VDPU381_REG104_HEVC_MVC_POC15_VALID_WIDTH == 19u,
         "reg104 fields end at bit 18");

   /* 全部写 0 时寄存器字为 0；当前图与参考在同一层写满十六位。 */
   w = 0u;
   for (i = 0u; i < sizeof(fields) / sizeof(fields[0]); i++) {
      if (fields[i].reg == VDPU381_REG_HEVC_LAYER)
         w |= vdpu381_field_pack(0u, fields[i].shift, fields[i].width);
   }
   CHECK(w == 0u, "reg104 with all zero fields is 0x%x", w);

   w = vdpu381_field_pack(0xFFFFu, VDPU381_REG103_HEVC_REF_SAME_LAYER_SHIFT,
                          VDPU381_REG103_HEVC_REF_SAME_LAYER_WIDTH);
   CHECK(w == 0x0000FFFFu, "reg103 full same-layer mask 0x%x", w);
   CHECK(vdpu381_field_pack(0x1FFFFu, VDPU381_REG103_HEVC_REF_SAME_LAYER_SHIFT,
                            VDPU381_REG103_HEVC_REF_SAME_LAYER_WIDTH) ==
         0x0000FFFFu, "reg103 keeps only 16 bits");
}

/* POC 高位：前十五个格落在 reg200 与 reg201，当前图的格在 reg204；缺失参考
 * 换成当前帧的格写 3。 */
static void
test_poc_high (void)
{
   uint32_t ref;
   uint32_t reg;
   uint32_t shift;
   uint32_t w;

   for (ref = 0u; ref < VDPU381_HEVC_POC_HIGH_REFS; ref++) {
      reg = VDPU381_POC_HIGH_REF_REG(ref);
      shift = VDPU381_POC_HIGH_REF_SHIFT(ref);

      CHECK(reg == 0x320u + (ref / 8u) * 4u, "ref %u: reg 0x%x", ref, reg);
      CHECK(shift == (ref % 8u) * 4u, "ref %u: shift %u", ref, shift);
      CHECK(reg <= 0x324u, "ref %u: reg 0x%x past the fifteenth slot", ref, reg);

      w = vdpu381_field_pack(VDPU381_HEVC_POC_HIGH_SELF, shift,
                             VDPU381_POC_HIGH_REF_BITS);
      CHECK(w == (VDPU381_HEVC_POC_HIGH_SELF << shift),
            "ref %u: pack 3 is 0x%x", ref, w);
   }

   /* 第 0 个参考的 3 在 reg200 的低 4 位，第 7 个在高 4 位，第 14 个在
    * reg201 的 bit 24～27。 */
   CHECK(vdpu381_field_pack(VDPU381_HEVC_POC_HIGH_SELF, 0u,
                            VDPU381_POC_HIGH_REF_BITS) == 0x00000003u,
         "ref 0 self marker");
   CHECK(vdpu381_field_pack(VDPU381_HEVC_POC_HIGH_SELF,
                            VDPU381_POC_HIGH_REF_SHIFT(7u),
                            VDPU381_POC_HIGH_REF_BITS) == 0x30000000u,
         "ref 7 self marker");
   CHECK(vdpu381_field_pack(VDPU381_HEVC_POC_HIGH_SELF,
                            VDPU381_POC_HIGH_REF_SHIFT(14u),
                            VDPU381_POC_HIGH_REF_BITS) == 0x03000000u,
         "ref 14 self marker");

   CHECK(VDPU381_POC_HIGH_REF_SHIFT(14u) + VDPU381_POC_HIGH_REF_BITS == 28u,
         "ref 14 ends at bit 27");
   CHECK(VDPU381_REG_CUR_POC_HIGH == 0x330u, "current POC high reg 0x%x",
         VDPU381_REG_CUR_POC_HIGH);
   CHECK(VDPU381_REG_CUR_POC_HIGH <= VDPU381_SEG_POC_HIGH_END,
         "current POC high reg 0x%x past the segment",
         VDPU381_REG_CUR_POC_HIGH);
}

/* 地址标志：码流、输出、colmv 与行缓冲（128～142），SPS/PPS 格与参考集表
 * （161、163），参考帧、缩放表、参考 colmv 与 CABAC 表（164～197）。 */
static void
test_addr_set (void)
{
   uint32_t reg;
   uint32_t count = 0u;

   for (reg = VDPU381_REG_RLC_BASE; reg <= VDPU381_REG_CABAC_TABLE_BASE;
        reg += 4u) {
      uint32_t n = reg / 4u;
      uint32_t want = 0u;

      if (n <= 142u)
         want = 1u;
      if (n == 161u || n == 163u)
         want = 1u;
      if (n >= 164u)
         want = 1u;

      CHECK(vdpu381_hevc_reg_is_addr(reg) == want,
            "reg %u (0x%x): addr flag %u, expected %u", n, reg,
            vdpu381_hevc_reg_is_addr(reg), want);
      count += want;
   }

   CHECK(count == 51u, "address-flagged registers %u, expected 51", count);
   CHECK(vdpu381_hevc_reg_is_addr(VDPU381_REG_DELTA_PROB_BASE) == 0u,
         "reg160 must not carry the address flag");
   CHECK(vdpu381_hevc_reg_is_addr(VDPU381_REG_LAST_PROB_BASE) == 0u,
         "reg162 must not carry the address flag");
   CHECK(vdpu381_hevc_reg_is_addr(VDPU381_REG_IN_OUT) == 0u,
         "common register 0x020 must not carry the address flag");
}

/* 格式号：HEVC 取 0，与 reg009 的 dec_mode 同号；写表核对收这个号。 */
static void
test_format (void)
{
   RKG_VID_SUB_PRIV Table;
   VCODEC_WTAB_ERROR Err;

   CHECK(VCODEC_WTAB_FMT_HEVC == 0u, "HEVC format number %u",
         VCODEC_WTAB_FMT_HEVC);
   CHECK(VDPU381_HEVC_DEC_MODE == 0u, "HEVC dec_mode %u",
         VDPU381_HEVC_DEC_MODE);
   CHECK(vdpu381_field_pack(VDPU381_HEVC_DEC_MODE,
                            VDPU381_REG009_DEC_MODE_SHIFT,
                            VDPU381_REG009_DEC_MODE_WIDTH) == 0u,
         "reg009 dec_mode word is not 0");

   vcodec_wtab_init(&Table, VCODEC_WTAB_FMT_HEVC);
   CHECK(Table.Format == VCODEC_WTAB_FMT_HEVC, "table format %u",
         Table.Format);
   /* 格式号 0 过了第 1 步的格式核对；空写表停在第 2 步的条目数（条目数 0 拒绝），
    * 不是 FORMAT。 */
   CHECK(vcodec_wtab_finish(&Table, 0u, 0u, &Err) == VCODEC_WTAB_REJ_COUNT &&
         Err.Field != NULL && strcmp(Err.Field, "header.count") == 0,
         "empty HEVC table rejected as %s (%s), expected COUNT",
         vcodec_wtab_reason_name(Err.Code),
         Err.Field != NULL ? Err.Field : "(null)");
}

/*
 * 布局（vcodec_hevc_layout.c）的用例。行缓冲与 colmv 用公共算式：同尺寸的行
 * 缓冲总量与 vcodec_layout_test、vcodec_vp9_test 的手算值相同，可互为对照。
 */

/* 算一份布局并检查成功。 */
static VCODEC_HEVC_LAYOUT
layout_ok (uint32_t Width, uint32_t Height, uint32_t BitDepth, uint32_t CtbSize,
           uint32_t Stride, uint32_t HeightAligned, uint32_t StreamLength)
{
   VCODEC_HEVC_LAYOUT  L;
   VCODEC_LAYOUT_ERROR E;

   memset(&L, 0, sizeof(L));
   CHECK(vcodec_hevc_layout(Width, Height, BitDepth, CtbSize, Stride,
                            HeightAligned, StreamLength, &L, &E) ==
         VCODEC_HEVC_LAYOUT_OK,
         "%ux%u depth %u ctb %u stride %u height %u: rejected with %s "
         "(field %s, value %u)", Width, Height, BitDepth, CtbSize, Stride,
         HeightAligned, vcodec_hevc_layout_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_HEVC_LAYOUT_OK, "out code %u", E.Code);
   return L;
}

/* 检查输出表面：字节宽、行距与 16 字节格数、对齐高度、亮度与色度平面的大小
 * 与起点。 */
static void
check_surface (const char *Name, const VCODEC_HEVC_LAYOUT *L,
               uint32_t ByteWidth, uint32_t Stride, uint32_t HeightAligned,
               uint64_t ChromaSize)
{
   CHECK(L->ByteWidth == ByteWidth, "%s: byte width %u", Name,
         L->ByteWidth);
   CHECK(L->Stride == Stride, "%s: stride %u", Name, L->Stride);
   CHECK(L->StrideUnits == Stride / 16u, "%s: stride units %u", Name,
         L->StrideUnits);
   CHECK(L->HeightAligned == HeightAligned, "%s: height %u", Name,
         L->HeightAligned);
   CHECK(L->YSize == (uint64_t)Stride * HeightAligned, "%s: y size %llu",
         Name, (unsigned long long)L->YSize);
   CHECK(L->YSizeUnits == (uint32_t)(L->YSize / 16u), "%s: y units %u", Name,
         L->YSizeUnits);
   CHECK(L->ChromaOffset == L->YSize, "%s: chroma offset %llu", Name,
         (unsigned long long)L->ChromaOffset);
   CHECK(L->ChromaSize == ChromaSize, "%s: chroma size %llu", Name,
         (unsigned long long)L->ChromaSize);
   CHECK(L->SurfaceSize == L->YSize + ChromaSize, "%s: surface size %llu",
         Name, (unsigned long long)L->SurfaceSize);
}

/* 检查一块行缓冲的总量与每类 64 字节对齐、偏移累加。 */
static void
check_rcb (const char *Name, const VCODEC_HEVC_LAYOUT *L, uint64_t Total)
{
   uint32_t Offset = 0u;
   uint32_t i;

   for (i = 0u; i < VCODEC_RCB_COUNT; i++) {
      CHECK(L->Rcb[i].Size % 64u == 0u, "%s: class %u size %u not aligned",
            Name, i, L->Rcb[i].Size);
      CHECK(L->Rcb[i].Offset == Offset, "%s: class %u offset %u, expected %u",
            Name, i, L->Rcb[i].Offset, Offset);
      Offset += L->Rcb[i].Size;
   }
   CHECK(L->RcbSize == Total, "%s: rcb %llu, expected %llu", Name,
         (unsigned long long)L->RcbSize, (unsigned long long)Total);
}

/* 检查 colmv 的大小与 128 字节对齐。 */
static void
check_colmv (const char *Name, const VCODEC_HEVC_LAYOUT *L, uint64_t Size)
{
   CHECK(L->ColmvSize == Size, "%s: colmv %llu, expected %llu", Name,
         (unsigned long long)L->ColmvSize, (unsigned long long)Size);
   CHECK(L->ColmvSize % 128u == 0u, "%s: colmv %llu not 128-aligned", Name,
         (unsigned long long)L->ColmvSize);
}

/* 宽高各档：尺寸界两端（64×64 与 8192×4352）、宽或高不是 16 的倍数、中间
 * 各档。对齐高度按 8 取整，1080 与 4352 都不再补到 64 的倍数。 */
static void
test_layout_sizes (void)
{
   VCODEC_HEVC_LAYOUT L;

   L = layout_ok(64u, 64u, 8u, 64u, 64u, 64u, 0u);
   check_surface("64x64", &L, 64u, 64u, 64u, 2048u);
   check_colmv("64x64", &L, 1152u);
   check_rcb("64x64", &L, 8064u);

   L = layout_ok(72u, 64u, 8u, 64u, 128u, 64u, 0u);
   check_surface("72x64", &L, 72u, 128u, 64u, 4096u);
   check_colmv("72x64", &L, 1152u);
   check_rcb("72x64", &L, 11584u);

   L = layout_ok(320u, 240u, 8u, 64u, 320u, 240u, 1000u);
   check_surface("320x240", &L, 320u, 320u, 240u, 38400u);
   check_colmv("320x240", &L, 8320u);
   check_rcb("320x240", &L, 35776u);
   CHECK(L.StreamSize == 1072u, "320x240 stream %llu",
         (unsigned long long)L.StreamSize);

   L = layout_ok(1280u, 720u, 8u, 64u, 1280u, 720u, 0u);
   check_surface("1280x720", &L, 1280u, 1280u, 720u, 460800u);
   check_colmv("1280x720", &L, 61696u);
   check_rcb("1280x720", &L, 124928u);

   L = layout_ok(1920u, 1080u, 8u, 64u, 1920u, 1080u, 0u);
   check_surface("1920x1080", &L, 1920u, 1920u, 1080u, 1036800u);
   check_colmv("1920x1080", &L, 139648u);
   check_rcb("1920x1080", &L, 182848u);

   L = layout_ok(3840u, 2160u, 8u, 64u, 3840u, 2160u, 0u);
   check_surface("3840x2160", &L, 3840u, 3840u, 2160u, 4147200u);
   check_colmv("3840x2160", &L, 522880u);
   check_rcb("3840x2160", &L, 365696u);

   L = layout_ok(8192u, 4352u, 8u, 64u, 8192u, 4352u, 0u);
   check_surface("8192x4352", &L, 8192u, 8192u, 4352u, 17825792u);
   check_colmv("8192x4352", &L, 2230400u);
   check_rcb("8192x4352", &L, 759552u);
}

/* CTB 16、32、64：colmv 的段宽随 CTB 变，段高等于 CTB。 */
static void
test_layout_ctb (void)
{
   VCODEC_HEVC_LAYOUT L;

   L = layout_ok(64u, 64u, 8u, 16u, 64u, 64u, 0u);
   check_colmv("64x64 ctb16", &L, 4224u);

   L = layout_ok(64u, 64u, 8u, 32u, 64u, 64u, 0u);
   check_colmv("64x64 ctb32", &L, 2176u);

   L = layout_ok(64u, 64u, 8u, 64u, 64u, 64u, 0u);
   check_colmv("64x64 ctb64", &L, 1152u);

   L = layout_ok(320u, 240u, 8u, 16u, 320u, 240u, 0u);
   check_colmv("320x240 ctb16", &L, 15616u);

   L = layout_ok(320u, 240u, 8u, 32u, 320u, 240u, 0u);
   check_colmv("320x240 ctb32", &L, 8320u);

   L = layout_ok(320u, 240u, 8u, 64u, 320u, 240u, 0u);
   check_colmv("320x240 ctb64", &L, 8320u);

   L = layout_ok(1280u, 720u, 8u, 32u, 1280u, 720u, 0u);
   check_colmv("1280x720 ctb32", &L, 71040u);

   L = layout_ok(1280u, 720u, 8u, 64u, 1280u, 720u, 0u);
   check_colmv("1280x720 ctb64", &L, 61696u);
}

/* 10 位：字节宽是 ceil(宽 × 10 / 8)，宽除以 4 的四种余数各有一档，行距的
 * 下界跟着字节宽走。 */
static void
test_layout_10bit (void)
{
   VCODEC_HEVC_LAYOUT L;

   /* 宽除以 4 余 0：64 的字节宽为 80。 */
   L = layout_ok(64u, 64u, 10u, 64u, 128u, 64u, 0u);
   check_surface("64x64 10bit", &L, 80u, 128u, 64u, 4096u);

   /* 余 1：65 → 82；余 2：66 → 83；余 3：67 → 84。 */
   L = layout_ok(65u, 64u, 10u, 64u, 128u, 64u, 0u);
   check_surface("65x64 10bit", &L, 82u, 128u, 64u, 4096u);

   L = layout_ok(66u, 64u, 10u, 64u, 128u, 64u, 0u);
   check_surface("66x64 10bit", &L, 83u, 128u, 64u, 4096u);

   L = layout_ok(67u, 64u, 10u, 64u, 128u, 64u, 0u);
   check_surface("67x64 10bit", &L, 84u, 128u, 64u, 4096u);

   /* 320 宽的字节宽恰为整数 400，行距下界是 align(400, 64) = 448。 */
   L = layout_ok(320u, 240u, 10u, 64u, 448u, 240u, 0u);
   check_surface("320x240 10bit", &L, 400u, 448u, 240u, 53760u);

   /* 8192 宽是 10 位字节宽的上界。 */
   L = layout_ok(8192u, 64u, 10u, 64u, 10240u, 64u, 0u);
   check_surface("8192x64 10bit", &L, 10240u, 10240u, 64u, 327680u);
}

/* 码流长度：按 16 字节对齐再加 64。 */
static void
test_layout_stream (void)
{
   VCODEC_HEVC_LAYOUT L;

   L = layout_ok(320u, 240u, 8u, 64u, 320u, 240u, 0u);
   CHECK(L.StreamSize == 64u, "stream 0 %llu",
         (unsigned long long)L.StreamSize);
   L = layout_ok(320u, 240u, 8u, 64u, 320u, 240u, 16u);
   CHECK(L.StreamSize == 80u, "stream 16 %llu",
         (unsigned long long)L.StreamSize);
   L = layout_ok(320u, 240u, 8u, 64u, 320u, 240u, 17u);
   CHECK(L.StreamSize == 96u, "stream 17 %llu",
         (unsigned long long)L.StreamSize);
   L = layout_ok(320u, 240u, 8u, 64u, 320u, 240u, 240u);
   CHECK(L.StreamSize == 304u, "stream 240 %llu",
         (unsigned long long)L.StreamSize);

   /* Out 可省：只做核对也返回 OK。 */
   CHECK(vcodec_hevc_layout(320u, 240u, 8u, 64u, 320u, 240u, 0u, NULL,
                            NULL) == VCODEC_HEVC_LAYOUT_OK, "out null");
}

/* 私有表的四段：偏移按 4 KiB 对齐、段大小与取整后的总长。 */
static void
test_layout_private (void)
{
   VCODEC_HEVC_LAYOUT L;

   L = layout_ok(320u, 240u, 8u, 64u, 320u, 240u, 0u);

   CHECK(L.Priv.CabacOffset == 0u, "cabac offset %u",
         L.Priv.CabacOffset);
   CHECK(L.Priv.CabacSize == 27456u, "cabac size %u", L.Priv.CabacSize);
   CHECK(L.Priv.SpsPpsOffset == 28672u, "sps/pps offset %u",
         L.Priv.SpsPpsOffset);
   CHECK(L.Priv.SpsPpsSize == 7168u, "sps/pps size %u", L.Priv.SpsPpsSize);
   CHECK(L.Priv.RpsOffset == 36864u, "rps offset %u", L.Priv.RpsOffset);
   CHECK(L.Priv.RpsSize == 3200u, "rps size %u", L.Priv.RpsSize);
   CHECK(L.Priv.ScalingOffset == 40960u, "scaling offset %u",
         L.Priv.ScalingOffset);
   CHECK(L.Priv.ScalingSize == 1360u, "scaling size %u",
         L.Priv.ScalingSize);
   CHECK(L.Priv.Size == 45056u, "priv size %u", L.Priv.Size);

   CHECK(L.Priv.SpsPpsOffset == (uint32_t)((L.Priv.CabacSize + 4095u) &
                                           ~4095u),
         "sps/pps offset does not follow the cabac segment");
   CHECK(L.Priv.RpsOffset == (uint32_t)((L.Priv.SpsPpsOffset +
                                        L.Priv.SpsPpsSize + 4095u) & ~4095u),
         "rps offset does not follow the sps/pps segment");
   CHECK(L.Priv.ScalingOffset == (uint32_t)((L.Priv.RpsOffset +
                                            L.Priv.RpsSize + 4095u) & ~4095u),
         "scaling offset does not follow the rps segment");
   CHECK(L.Priv.Size == (uint32_t)((L.Priv.ScalingOffset +
                                    L.Priv.ScalingSize + 4095u) & ~4095u),
         "priv size does not follow the scaling segment");
   CHECK(L.Priv.Size == VCODEC_HEVC_PRIV_SIZE, "priv total %u",
         L.Priv.Size);
}

/* 检查一个拒绝：返回码、字段名与取值。 */
static void
check_reject (const char *Name, uint32_t Width, uint32_t Height,
              uint32_t BitDepth, uint32_t CtbSize, uint32_t Stride,
              uint32_t HeightAligned, uint32_t Code, const char *Field,
              uint32_t Value)
{
   VCODEC_HEVC_LAYOUT  L;
   VCODEC_LAYOUT_ERROR E;
   uint32_t            Got;

   memset(&L, 0, sizeof(L));
   memset(&E, 0, sizeof(E));
   Got = vcodec_hevc_layout(Width, Height, BitDepth, CtbSize, Stride,
                            HeightAligned, 0u, &L, &E);
   CHECK(Got == Code, "%s: code %u (%s), expected %u (%s)", Name, Got,
         vcodec_hevc_layout_reason_name(Got), Code,
         vcodec_hevc_layout_reason_name(Code));
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)",
         Field != NULL ? Field : "(null)");
   CHECK(E.Value == Value, "%s: value %u, expected %u", Name, E.Value, Value);
}

/* 尺寸、位深、CTB、行距与对齐高度的边界逐值；超上限一档。 */
static void
test_layout_reject (void)
{
   check_reject("width 63", 63u, 64u, 8u, 64u, 64u, 64u,
                VCODEC_HEVC_LAYOUT_REJ_SIZE_MIN, "width", 63u);
   check_reject("height 63", 64u, 63u, 8u, 64u, 64u, 64u,
                VCODEC_HEVC_LAYOUT_REJ_SIZE_MIN, "height", 63u);
   check_reject("width 8193", 8193u, 64u, 8u, 64u, 8256u, 64u,
                VCODEC_HEVC_LAYOUT_REJ_SIZE_MAX, "width", 8193u);
   check_reject("height 4353", 64u, 4353u, 8u, 64u, 64u, 4416u,
                VCODEC_HEVC_LAYOUT_REJ_SIZE_MAX, "height", 4353u);
   check_reject("depth 0", 320u, 240u, 0u, 64u, 320u, 240u,
                VCODEC_HEVC_LAYOUT_REJ_BIT_DEPTH, "bit_depth", 0u);
   check_reject("depth 12", 320u, 240u, 12u, 64u, 320u, 240u,
                VCODEC_HEVC_LAYOUT_REJ_BIT_DEPTH, "bit_depth", 12u);
   check_reject("ctb 8", 320u, 240u, 8u, 8u, 320u, 240u,
                VCODEC_HEVC_LAYOUT_REJ_CTB, "ctb_size", 8u);
   check_reject("ctb 128", 320u, 240u, 8u, 128u, 320u, 240u,
                VCODEC_HEVC_LAYOUT_REJ_CTB, "ctb_size", 128u);
   check_reject("stride 100", 320u, 240u, 8u, 64u, 100u, 240u,
                VCODEC_HEVC_LAYOUT_REJ_STRIDE, "stride", 100u);
   check_reject("stride small", 65u, 64u, 8u, 64u, 16u, 64u,
                VCODEC_HEVC_LAYOUT_REJ_STRIDE_SMALL, "stride", 16u);
   check_reject("stride small 10bit", 320u, 240u, 10u, 64u, 416u, 240u,
                VCODEC_HEVC_LAYOUT_REJ_STRIDE_SMALL, "stride", 416u);
   check_reject("height 236", 320u, 240u, 8u, 64u, 320u, 236u,
                VCODEC_HEVC_LAYOUT_REJ_HEIGHT_ALIGN, "aligned_height", 236u);
   check_reject("height small", 320u, 240u, 8u, 64u, 320u, 232u,
                VCODEC_HEVC_LAYOUT_REJ_HEIGHT_SMALL, "aligned_height", 232u);

   /* 寄存器字段的上界：行距 / 16 写 reg018、reg019 的 16 位，亮度平面 / 16
    * 写 reg020 的 28 位。行距 16 × 0x10000 超出前者；行距 16 × 0xFFFF、对齐
    * 高度 4352 时亮度平面 / 16 = 0xFFFF × 4352，超出后者。 */
   check_reject("stride 16x0x10000", 320u, 240u, 8u, 64u, 16u * 0x10000u, 240u,
                VCODEC_HEVC_LAYOUT_REJ_STRIDE, "stride", 16u * 0x10000u);
   check_reject("ysize 2^28", 8192u, 4352u, 8u, 64u, 16u * 0xFFFFu, 4352u,
                VCODEC_HEVC_LAYOUT_REJ_HEIGHT_ALIGN, "aligned_height", 4352u);

   /* 原因码的短名。 */
   CHECK(strcmp(vcodec_hevc_layout_reason_name(VCODEC_HEVC_LAYOUT_OK),
                "OK") == 0, "OK name");
   CHECK(strcmp(vcodec_hevc_layout_reason_name(VCODEC_HEVC_LAYOUT_REJ_CTB),
                "CTB") == 0, "CTB name");
   CHECK(strcmp(vcodec_hevc_layout_reason_name(
                   VCODEC_HEVC_LAYOUT_REJ_STRIDE_SMALL),
                "STRIDE_SMALL") == 0, "STRIDE_SMALL name");
   CHECK(strcmp(vcodec_hevc_layout_reason_name(
                   VCODEC_HEVC_LAYOUT_REJ_HEIGHT_SMALL),
                "HEIGHT_SMALL") == 0, "HEIGHT_SMALL name");
   CHECK(vcodec_hevc_layout_reason_name(VCODEC_HEVC_LAYOUT_REJ_TOTAL)[0] ==
         '?', "unknown name");
}

/* CABAC 初始化表（vcodec_hevc_cabac.c）的用例：总长、整表 CRC32、三种
 * initType 的 QP 0、26、51 的若干字节（与手算相同）、行末 11 字节为 0、其余
 * 三段清 0，以及两个参数原因。
 *
 * 手算一例：I 类（initType 0）QP 0 的第 0 项 initValue 为 153，slopeIdx = 9、
 * offsetIdx = 9，m = 0、n = 56，preCtxState = 56，valMps = 0，
 * pStateIdx = 63 - 56 = 7，字节为 0x07。
 */

/* 一位一位算的 CRC32（多项式 0xEDB88320）；初值与终值同 zlib。 */
static uint32_t
crc32_bytes (const uint8_t *Data, uint32_t Size)
{
   uint32_t Crc = 0xFFFFFFFFu;
   uint32_t i;
   uint32_t Bit;

   for (i = 0u; i < Size; i++) {
      Crc ^= Data[i];
      for (Bit = 0u; Bit < 8u; Bit++)
         Crc = (Crc & 1u) ? (Crc >> 1) ^ 0xEDB88320u : Crc >> 1;
   }
   return Crc ^ 0xFFFFFFFFu;
}

/* 一行里的一个抽样：Type 为 0（I）、1（P）、2（B），Offset 是行内字节位置。 */
struct cabac_row {
   uint32_t Type;
   uint32_t Qp;
   uint32_t Offset;
   uint32_t Count;
   uint8_t  Bytes[6];
};

static const struct cabac_row cabac_rows[] = {
   { 0u,  0u,   0u, 5u, { 0x07, 0x0F, 0x48, 0x58, 0x58 } },
   { 0u, 26u,   0u, 5u, { 0x07, 0x48, 0x00, 0x4F, 0x58 } },
   { 0u, 51u,   0u, 5u, { 0x07, 0x5F, 0x07, 0x48, 0x58 } },
   { 1u,  0u,   0u, 5u, { 0x07, 0x07, 0x48, 0x48, 0x60 } },
   { 1u, 26u,   0u, 5u, { 0x07, 0x48, 0x10, 0x00, 0x4F } },
   { 1u, 51u,   0u, 5u, { 0x07, 0x57, 0x27, 0x07, 0x40 } },
   { 2u,  0u,   0u, 5u, { 0x07, 0x3E, 0x48, 0x48, 0x60 } },
   { 2u, 26u,   0u, 5u, { 0x07, 0x3E, 0x10, 0x00, 0x4F } },
   { 2u, 51u,   0u, 5u, { 0x07, 0x3E, 0x27, 0x07, 0x40 } },
   { 0u,  0u,  84u, 4u, { 0x68, 0x68, 0x58, 0x60 } },
   { 0u, 26u,  84u, 4u, { 0x4F, 0x4F, 0x47, 0x47 } },
   { 0u, 51u,  84u, 4u, { 0x07, 0x07, 0x07, 0x0F } },
   { 0u,  0u, 152u, 6u, { 0x40, 0x07, 0x0F, 0x17, 0x0F, 0x0F } },
   { 0u, 26u, 152u, 6u, { 0x08, 0x07, 0x18, 0x0F, 0x0F, 0x0F } },
   { 0u, 51u, 152u, 6u, { 0x0F, 0x07, 0x1F, 0x08, 0x0F, 0x0F } },
   { 1u,  0u, 152u, 6u, { 0x48, 0x17, 0x48, 0x40, 0x48, 0x17 } },
   { 2u,  0u, 152u, 6u, { 0x48, 0x17, 0x48, 0x48, 0x48, 0x17 } },
};

static void
test_cabac_init (void)
{
   static uint8_t     Priv[VCODEC_HEVC_PRIV_SIZE];
   VCODEC_HEVC_ERROR  E;
   uint32_t           Type;
   uint32_t           Qp;
   uint32_t           Pos;
   uint32_t           Base;
   uint32_t           Crc;
   uint32_t           i;
   uint32_t           Row;

   memset(&E, 0, sizeof(E));
   CHECK(vcodec_hevc_priv_init(NULL, VCODEC_HEVC_PRIV_SIZE, &E) ==
         VCODEC_HEVC_REJ_PRIV_NULL, "null cpu accepted (code %u)", E.Code);
   CHECK(E.Code == VCODEC_HEVC_REJ_PRIV_NULL && E.Field != NULL &&
         strcmp(E.Field, "priv.cpu") == 0 && E.Value == 0u,
         "null cpu reason '%s' value %u", E.Field != NULL ? E.Field : "(null)",
         E.Value);

   memset(&E, 0, sizeof(E));
   CHECK(vcodec_hevc_priv_init(Priv, VCODEC_HEVC_PRIV_SIZE - 1u, &E) ==
         VCODEC_HEVC_REJ_PRIV_SIZE, "short buffer accepted (code %u)", E.Code);
   CHECK(E.Code == VCODEC_HEVC_REJ_PRIV_SIZE && E.Field != NULL &&
         strcmp(E.Field, "priv.size") == 0 &&
         E.Value == VCODEC_HEVC_PRIV_SIZE - 1u,
         "short buffer reason '%s' value %u",
         E.Field != NULL ? E.Field : "(null)", E.Value);

   memset(&E, 0xFF, sizeof(E));
   CHECK(vcodec_hevc_priv_init(Priv, VCODEC_HEVC_PRIV_SIZE, &E) ==
         VCODEC_HEVC_OK, "priv_init failed: %s = %u",
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_HEVC_OK && E.Field == NULL && E.Value == 0u,
         "success reason code %u field %s value %u", E.Code,
         E.Field != NULL ? E.Field : "(null)", E.Value);

   CHECK(VCODEC_HEVC_PRIV_CABAC_SIZE == 3u * 52u * 176u,
         "cabac size %u", VCODEC_HEVC_PRIV_CABAC_SIZE);
   Crc = crc32_bytes(Priv + VCODEC_HEVC_PRIV_CABAC_OFFSET,
                     VCODEC_HEVC_PRIV_CABAC_SIZE);
   CHECK(Crc == 0x39E9C9CEu, "cabac table crc32 0x%08X", Crc);

   for (Row = 0u; Row < sizeof(cabac_rows) / sizeof(cabac_rows[0]); Row++) {
      const struct cabac_row *R = &cabac_rows[Row];

      Base = (R->Type * 52u + R->Qp) * 176u + R->Offset;
      for (i = 0u; i < R->Count; i++)
         CHECK(Priv[Base + i] == R->Bytes[i],
               "type %u qp %u offset %u byte %u: 0x%02X, expected 0x%02X",
               R->Type, R->Qp, R->Offset, i, Priv[Base + i], R->Bytes[i]);
   }

   /* 每行末尾 11 字节为 0。 */
   for (Type = 0u; Type < 3u; Type++) {
      for (Qp = 0u; Qp < 52u; Qp++) {
         Base = (Type * 52u + Qp) * 176u;
         for (Pos = 165u; Pos < 176u; Pos++)
            CHECK(Priv[Base + Pos] == 0u,
                  "type %u qp %u tail byte %u is 0x%02X", Type, Qp, Pos,
                  Priv[Base + Pos]);
      }
   }

   /* 其余三段与 CABAC 段取整后的尾部都清 0。 */
   for (i = VCODEC_HEVC_PRIV_CABAC_SIZE; i < VCODEC_HEVC_PRIV_SIZE; i++)
      CHECK(Priv[i] == 0u, "priv byte %u is 0x%02X", i, Priv[i]);
}

/*
 * SPS/PPS 格（vcodec_hevc_pps.c）的用例。
 *
 * 字段表用字面位序号与宽度，不取本头的常量：本头常量逐项与这张表相同，由
 * test_spspps_layout 核对，避免常量写错时用例跟着错。value 一列是无 tile、
 * 无 PCM 的 320×240 Main 用例的期望值。前 69 行是 SPS 与 PPS 的字段，末三行
 * 是 tile 之后的格尾（tile 的 42 项另按项核对）。
 */
struct spspps_field {
   const char *name;
   uint32_t    pos;
   uint32_t    width;
   uint32_t    mac_pos;
   uint32_t    mac_width;
   uint32_t    value;
};

static const struct spspps_field main_fields[] = {
   { "sps.vps_id", 0u, 4u, VCODEC_HEVC_SPS_VPS_ID_BIT,
     VCODEC_HEVC_SPS_VPS_ID_WIDTH, 0u },
   { "sps.sps_id", 4u, 4u, VCODEC_HEVC_SPS_SPS_ID_BIT,
     VCODEC_HEVC_SPS_SPS_ID_WIDTH, 0u },
   { "sps.chroma_format_idc", 8u, 2u, VCODEC_HEVC_SPS_CHROMA_FORMAT_IDC_BIT,
     VCODEC_HEVC_SPS_CHROMA_FORMAT_IDC_WIDTH, 1u },
   { "sps.width", 10u, 16u, VCODEC_HEVC_SPS_WIDTH_BIT,
     VCODEC_HEVC_SPS_WIDTH_WIDTH, 320u },
   { "sps.height", 26u, 16u, VCODEC_HEVC_SPS_HEIGHT_BIT,
     VCODEC_HEVC_SPS_HEIGHT_WIDTH, 240u },
   { "sps.bit_depth_luma", 42u, 4u, VCODEC_HEVC_SPS_BIT_DEPTH_LUMA_BIT,
     VCODEC_HEVC_SPS_BIT_DEPTH_LUMA_WIDTH, 8u },
   { "sps.bit_depth_chroma", 46u, 4u, VCODEC_HEVC_SPS_BIT_DEPTH_CHROMA_BIT,
     VCODEC_HEVC_SPS_BIT_DEPTH_CHROMA_WIDTH, 8u },
   { "sps.log2_max_poc_lsb", 50u, 5u, VCODEC_HEVC_SPS_LOG2_MAX_POC_LSB_BIT,
     VCODEC_HEVC_SPS_LOG2_MAX_POC_LSB_WIDTH, 8u },
   { "sps.log2_diff_max_min_cb", 55u, 2u,
     VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_CB_BIT,
     VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_CB_WIDTH, 2u },
   { "sps.log2_min_cb", 57u, 3u, VCODEC_HEVC_SPS_LOG2_MIN_CB_BIT,
     VCODEC_HEVC_SPS_LOG2_MIN_CB_WIDTH, 4u },
   { "sps.log2_min_tb", 60u, 3u, VCODEC_HEVC_SPS_LOG2_MIN_TB_BIT,
     VCODEC_HEVC_SPS_LOG2_MIN_TB_WIDTH, 2u },
   { "sps.log2_diff_max_min_tb", 63u, 2u,
     VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_TB_BIT,
     VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_TB_WIDTH, 2u },
   { "sps.max_tb_depth_inter", 65u, 3u,
     VCODEC_HEVC_SPS_MAX_TB_DEPTH_INTER_BIT,
     VCODEC_HEVC_SPS_MAX_TB_DEPTH_INTER_WIDTH, 0u },
   { "sps.max_tb_depth_intra", 68u, 3u,
     VCODEC_HEVC_SPS_MAX_TB_DEPTH_INTRA_BIT,
     VCODEC_HEVC_SPS_MAX_TB_DEPTH_INTRA_WIDTH, 0u },
   { "sps.scaling_list_flag", 71u, 1u, VCODEC_HEVC_SPS_SCALING_LIST_FLAG_BIT,
     VCODEC_HEVC_SPS_SCALING_LIST_FLAG_WIDTH, 0u },
   { "sps.amp_flag", 72u, 1u, VCODEC_HEVC_SPS_AMP_FLAG_BIT,
     VCODEC_HEVC_SPS_AMP_FLAG_WIDTH, 1u },
   { "sps.sao_flag", 73u, 1u, VCODEC_HEVC_SPS_SAO_FLAG_BIT,
     VCODEC_HEVC_SPS_SAO_FLAG_WIDTH, 1u },
   { "sps.pcm_flag", 74u, 1u, VCODEC_HEVC_SPS_PCM_FLAG_BIT,
     VCODEC_HEVC_SPS_PCM_FLAG_WIDTH, 0u },
   { "sps.pcm_luma_depth", 75u, 4u, VCODEC_HEVC_SPS_PCM_LUMA_DEPTH_BIT,
     VCODEC_HEVC_SPS_PCM_LUMA_DEPTH_WIDTH, 0u },
   { "sps.pcm_chroma_depth", 79u, 4u, VCODEC_HEVC_SPS_PCM_CHROMA_DEPTH_BIT,
     VCODEC_HEVC_SPS_PCM_CHROMA_DEPTH_WIDTH, 0u },
   { "sps.pcm_loop_filter_flag", 83u, 1u,
     VCODEC_HEVC_SPS_PCM_LOOP_FILTER_FLAG_BIT,
     VCODEC_HEVC_SPS_PCM_LOOP_FILTER_FLAG_WIDTH, 1u },
   { "sps.log2_diff_max_min_pcm_cb", 84u, 3u,
     VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_PCM_CB_BIT,
     VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_PCM_CB_WIDTH, 3u },
   { "sps.log2_min_pcm_cb", 87u, 3u, VCODEC_HEVC_SPS_LOG2_MIN_PCM_CB_BIT,
     VCODEC_HEVC_SPS_LOG2_MIN_PCM_CB_WIDTH, 0u },
   { "sps.num_st_rps", 90u, 7u, VCODEC_HEVC_SPS_NUM_ST_RPS_BIT,
     VCODEC_HEVC_SPS_NUM_ST_RPS_WIDTH, 2u },
   { "sps.long_term_flag", 97u, 1u, VCODEC_HEVC_SPS_LONG_TERM_FLAG_BIT,
     VCODEC_HEVC_SPS_LONG_TERM_FLAG_WIDTH, 0u },
   { "sps.num_lt_rps", 98u, 6u, VCODEC_HEVC_SPS_NUM_LT_RPS_BIT,
     VCODEC_HEVC_SPS_NUM_LT_RPS_WIDTH, 0u },
   { "sps.temporal_mvp_flag", 104u, 1u,
     VCODEC_HEVC_SPS_TEMPORAL_MVP_FLAG_BIT,
     VCODEC_HEVC_SPS_TEMPORAL_MVP_FLAG_WIDTH, 1u },
   { "sps.strong_smoothing_flag", 105u, 1u,
     VCODEC_HEVC_SPS_STRONG_SMOOTHING_FLAG_BIT,
     VCODEC_HEVC_SPS_STRONG_SMOOTHING_FLAG_WIDTH, 1u },
   { "sps.reserved_0", 106u, 7u, VCODEC_HEVC_SPS_RESERVED_0_BIT,
     VCODEC_HEVC_SPS_RESERVED_0_WIDTH, 0u },
   { "sps.max_dpb_minus1", 113u, 4u, VCODEC_HEVC_SPS_MAX_DPB_MINUS1_BIT,
     VCODEC_HEVC_SPS_MAX_DPB_MINUS1_WIDTH, 4u },
   { "sps.reserved_0_2", 117u, 3u, VCODEC_HEVC_SPS_RESERVED_0_2_BIT,
     VCODEC_HEVC_SPS_RESERVED_0_2_WIDTH, 0u },
   { "sps.reserved_f", 120u, 8u, VCODEC_HEVC_SPS_RESERVED_F_BIT,
     VCODEC_HEVC_SPS_RESERVED_F_WIDTH, 0xFFu },
   { "pps.pps_id", 128u, 6u, VCODEC_HEVC_PPS_PPS_ID_BIT,
     VCODEC_HEVC_PPS_PPS_ID_WIDTH, 7u },
   { "pps.sps_id", 134u, 4u, VCODEC_HEVC_PPS_SPS_ID_BIT,
     VCODEC_HEVC_PPS_SPS_ID_WIDTH, 0u },
   { "pps.dependent_slices_flag", 138u, 1u,
     VCODEC_HEVC_PPS_DEPENDENT_SLICES_FLAG_BIT,
     VCODEC_HEVC_PPS_DEPENDENT_SLICES_FLAG_WIDTH, 1u },
   { "pps.output_flag_present_flag", 139u, 1u,
     VCODEC_HEVC_PPS_OUTPUT_FLAG_PRESENT_FLAG_BIT,
     VCODEC_HEVC_PPS_OUTPUT_FLAG_PRESENT_FLAG_WIDTH, 0u },
   { "pps.num_extra_slice_bits", 140u, 13u,
     VCODEC_HEVC_PPS_NUM_EXTRA_SLICE_BITS_BIT,
     VCODEC_HEVC_PPS_NUM_EXTRA_SLICE_BITS_WIDTH, 2u },
   { "pps.sign_data_hiding_flag", 153u, 1u,
     VCODEC_HEVC_PPS_SIGN_DATA_HIDING_FLAG_BIT,
     VCODEC_HEVC_PPS_SIGN_DATA_HIDING_FLAG_WIDTH, 1u },
   { "pps.cabac_init_flag", 154u, 1u, VCODEC_HEVC_PPS_CABAC_INIT_FLAG_BIT,
     VCODEC_HEVC_PPS_CABAC_INIT_FLAG_WIDTH, 0u },
   { "pps.num_ref_l0", 155u, 4u, VCODEC_HEVC_PPS_NUM_REF_L0_BIT,
     VCODEC_HEVC_PPS_NUM_REF_L0_WIDTH, 2u },
   { "pps.num_ref_l1", 159u, 4u, VCODEC_HEVC_PPS_NUM_REF_L1_BIT,
     VCODEC_HEVC_PPS_NUM_REF_L1_WIDTH, 1u },
   { "pps.init_qp_minus26", 163u, 7u, VCODEC_HEVC_PPS_INIT_QP_MINUS26_BIT,
     VCODEC_HEVC_PPS_INIT_QP_MINUS26_WIDTH, 0u },
   { "pps.constrained_intra_flag", 170u, 1u,
     VCODEC_HEVC_PPS_CONSTRAINED_INTRA_FLAG_BIT,
     VCODEC_HEVC_PPS_CONSTRAINED_INTRA_FLAG_WIDTH, 0u },
   { "pps.transform_skip_flag", 171u, 1u,
     VCODEC_HEVC_PPS_TRANSFORM_SKIP_FLAG_BIT,
     VCODEC_HEVC_PPS_TRANSFORM_SKIP_FLAG_WIDTH, 0u },
   { "pps.cu_qp_delta_flag", 172u, 1u, VCODEC_HEVC_PPS_CU_QP_DELTA_FLAG_BIT,
     VCODEC_HEVC_PPS_CU_QP_DELTA_FLAG_WIDTH, 1u },
   { "pps.log2_min_cb", 173u, 3u, VCODEC_HEVC_PPS_LOG2_MIN_CB_BIT,
     VCODEC_HEVC_PPS_LOG2_MIN_CB_WIDTH, 5u },
   { "pps.cb_qp_offset", 176u, 5u, VCODEC_HEVC_PPS_CB_QP_OFFSET_BIT,
     VCODEC_HEVC_PPS_CB_QP_OFFSET_WIDTH, 0u },
   { "pps.cr_qp_offset", 181u, 5u, VCODEC_HEVC_PPS_CR_QP_OFFSET_BIT,
     VCODEC_HEVC_PPS_CR_QP_OFFSET_WIDTH, 0u },
   { "pps.slice_chroma_qp_flag", 186u, 1u,
     VCODEC_HEVC_PPS_SLICE_CHROMA_QP_FLAG_BIT,
     VCODEC_HEVC_PPS_SLICE_CHROMA_QP_FLAG_WIDTH, 0u },
   { "pps.weighted_pred_flag", 187u, 1u,
     VCODEC_HEVC_PPS_WEIGHTED_PRED_FLAG_BIT,
     VCODEC_HEVC_PPS_WEIGHTED_PRED_FLAG_WIDTH, 0u },
   { "pps.weighted_bipred_flag", 188u, 1u,
     VCODEC_HEVC_PPS_WEIGHTED_BIPRED_FLAG_BIT,
     VCODEC_HEVC_PPS_WEIGHTED_BIPRED_FLAG_WIDTH, 0u },
   { "pps.transquant_flag", 189u, 1u, VCODEC_HEVC_PPS_TRANSQUANT_FLAG_BIT,
     VCODEC_HEVC_PPS_TRANSQUANT_FLAG_WIDTH, 0u },
   { "pps.tiles_flag", 190u, 1u, VCODEC_HEVC_PPS_TILES_FLAG_BIT,
     VCODEC_HEVC_PPS_TILES_FLAG_WIDTH, 0u },
   { "pps.entropy_sync_flag", 191u, 1u,
     VCODEC_HEVC_PPS_ENTROPY_SYNC_FLAG_BIT,
     VCODEC_HEVC_PPS_ENTROPY_SYNC_FLAG_WIDTH, 0u },
   { "pps.lf_across_slices_flag", 192u, 1u,
     VCODEC_HEVC_PPS_LF_ACROSS_SLICES_FLAG_BIT,
     VCODEC_HEVC_PPS_LF_ACROSS_SLICES_FLAG_WIDTH, 1u },
   { "pps.lf_across_tiles_flag", 193u, 1u,
     VCODEC_HEVC_PPS_LF_ACROSS_TILES_FLAG_BIT,
     VCODEC_HEVC_PPS_LF_ACROSS_TILES_FLAG_WIDTH, 0u },
   { "pps.deblocking_override_flag", 194u, 1u,
     VCODEC_HEVC_PPS_DEBLOCKING_OVERRIDE_FLAG_BIT,
     VCODEC_HEVC_PPS_DEBLOCKING_OVERRIDE_FLAG_WIDTH, 0u },
   { "pps.deblocking_disabled_flag", 195u, 1u,
     VCODEC_HEVC_PPS_DEBLOCKING_DISABLED_FLAG_BIT,
     VCODEC_HEVC_PPS_DEBLOCKING_DISABLED_FLAG_WIDTH, 0u },
   { "pps.beta_offset", 196u, 4u, VCODEC_HEVC_PPS_BETA_OFFSET_BIT,
     VCODEC_HEVC_PPS_BETA_OFFSET_WIDTH, 0u },
   { "pps.tc_offset", 200u, 4u, VCODEC_HEVC_PPS_TC_OFFSET_BIT,
     VCODEC_HEVC_PPS_TC_OFFSET_WIDTH, 0u },
   { "pps.lists_modification_flag", 204u, 1u,
     VCODEC_HEVC_PPS_LISTS_MODIFICATION_FLAG_BIT,
     VCODEC_HEVC_PPS_LISTS_MODIFICATION_FLAG_WIDTH, 0u },
   { "pps.log2_parallel_merge", 205u, 3u,
     VCODEC_HEVC_PPS_LOG2_PARALLEL_MERGE_BIT,
     VCODEC_HEVC_PPS_LOG2_PARALLEL_MERGE_WIDTH, 3u },
   { "pps.slice_ext_flag", 208u, 1u, VCODEC_HEVC_PPS_SLICE_EXT_FLAG_BIT,
     VCODEC_HEVC_PPS_SLICE_EXT_FLAG_WIDTH, 0u },
   { "pps.reserved_0", 209u, 3u, VCODEC_HEVC_PPS_RESERVED_0_BIT,
     VCODEC_HEVC_PPS_RESERVED_0_WIDTH, 0u },
   { "pps.num_tile_columns", 212u, 5u, VCODEC_HEVC_PPS_NUM_TILE_COLUMNS_BIT,
     VCODEC_HEVC_PPS_NUM_TILE_COLUMNS_WIDTH, 0u },
   { "pps.num_tile_rows", 217u, 5u, VCODEC_HEVC_PPS_NUM_TILE_ROWS_BIT,
     VCODEC_HEVC_PPS_NUM_TILE_ROWS_WIDTH, 0u },
   { "pps.sps_pps_mode", 222u, 4u, VCODEC_HEVC_PPS_SPS_PPS_MODE_BIT,
     VCODEC_HEVC_PPS_SPS_PPS_MODE_WIDTH, 0u },
   { "pps.reserved_bits", 226u, 14u, VCODEC_HEVC_PPS_RESERVED_BITS_BIT,
     VCODEC_HEVC_PPS_RESERVED_BITS_WIDTH, 0x3FFFu },
   { "pps.reserved", 240u, 16u, VCODEC_HEVC_PPS_RESERVED_BIT,
     VCODEC_HEVC_PPS_RESERVED_WIDTH, 0xFFFFu },
   { "tail.zeroes", 760u, 102u, VCODEC_HEVC_SPSPPS_ZEROES_BIT,
     VCODEC_HEVC_SPSPPS_ZEROES_WIDTH, 0u },
   { "tail.padding_bits", 862u, 2u, VCODEC_HEVC_SPSPPS_PADDING_BITS_BIT,
     VCODEC_HEVC_SPSPPS_PADDING_BITS_WIDTH, 3u },
   { "tail.padding", 864u, 32u, VCODEC_HEVC_SPSPPS_PADDING_BIT,
     VCODEC_HEVC_SPSPPS_PADDING_WIDTH, 0xFFFFFFFFu },
};

#define SPSPPS_FIELD_COUNT (sizeof(main_fields) / sizeof(main_fields[0]))

static struct spspps_field case_fields[SPSPPS_FIELD_COUNT];
static uint8_t           spspps_buf[VCODEC_HEVC_PRIV_SPSPPS_SIZE];
static uint8_t           spspps_ref[VCODEC_HEVC_PRIV_SPSPPS_SIZE];

/* 按字段表算出的期望格：无 tile 的 320×240 Main 用例（14 个 64 位字）。 */
static const uint64_t cell_main[VCODEC_HEVC_SPSPPS_CELL_SIZE / 8] = {
   0x29222003C0050100ull, 0xFF08030008380301ull,
   0x0000B00092002407ull, 0xFFFFFFFC00006001ull,
   0x0000000000000004ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0x0003000000000000ull,
   0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0xFFFFFFFFC0000000ull,
};

/* 按字段表算出的期望格：各字段取上端。 */
static const uint64_t cell_max[VCODEC_HEVC_SPSPPS_CELL_SIZE / 8] = {
   0x5C42A80B00140100ull, 0xFF1E0383003803FEull,
   0x3D8CDCCFFE007C3Full, 0xFFFFFFFC0001D66Dull,
   0x0000000000000013ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0x000A000000000000ull,
   0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0xFFFFFFFFC0000000ull,
};

/* 按字段表算出的期望格：各字段取下端，有符号字段为负值。 */
static const uint64_t cell_min[VCODEC_HEVC_SPSPPS_CELL_SIZE / 8] = {
   0xA792200100010000ull, 0xFF00000000000001ull,
   0x0294C33088000000ull, 0xFFFFFFFC00004AA0ull,
   0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0xFFFFFFFFC0000000ull,
};

/* 按字段表算出的期望格：PCM 打开，两个采样位深 10、最小 PCM 块 3 + 3。 */
static const uint64_t cell_pcm[VCODEC_HEVC_SPSPPS_CELL_SIZE / 8] = {
   0x2922A803C0050100ull, 0xFF0803000B3D5701ull,
   0x0000B00092002407ull, 0xFFFFFFFC00006001ull,
   0x0000000000000004ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0x0003000000000000ull,
   0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0xFFFFFFFFC0000000ull,
};

/* 按字段表算出的期望格：2 × 2 均匀 tile，5 × 4 个 CTB。 */
static const uint64_t cell_tiles_uniform[VCODEC_HEVC_SPSPPS_CELL_SIZE / 8] = {
   0x29222003C0050100ull, 0xFF08030008380301ull,
   0xC000B00092002407ull, 0xFFFFFFFC04206001ull,
   0x0000000000002001ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0x1001000000000000ull,
   0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0xFFFFFFFFC0000000ull,
};

/* 按字段表算出的期望格：20 × 22 非均匀 tile，8192 × 4352 的 512 × 272 个 CTB。 */
static const uint64_t cell_tiles_nonuniform[VCODEC_HEVC_SPSPPS_CELL_SIZE / 8] = {
   0x26A2204400800100ull, 0xFF08030008380301ull,
   0x4000900092002407ull, 0xFFFFFFFC2D406001ull,
   0x2001000002001000ull, 0x0100000200100000ull,
   0x0000020010000020ull, 0x10001DA000002001ull,
   0x0000100000100000ull, 0x0010000010000010ull,
   0x1000001000001000ull, 0x000F000000100000ull,
   0x0000000000000000ull, 0xFFFFFFFFC0000000ull,
};

/* 取格的 Pos 位起 Width 位的值，低位在前。 */
static uint32_t
cell_bits (const uint8_t *Cell, uint32_t Pos, uint32_t Width)
{
   uint32_t Value = 0u;
   uint32_t i;

   for (i = 0u; i < Width; i++) {
      uint32_t Bit = Pos + i;

      Value |= (uint32_t)((Cell[Bit / 8u] >> (Bit % 8u)) & 1u) << i;
   }
   return Value;
}

/* 把字段表恢复为 main 用例的期望值。 */
static void
fields_reset (void)
{
   memcpy(case_fields, main_fields, sizeof(main_fields));
}

/* 改一个字段的期望值；位序号不在表里时记一条失败。 */
static void
fields_set (uint32_t Pos, uint32_t Value)
{
   uint32_t i;

   for (i = 0u; i < SPSPPS_FIELD_COUNT; i++) {
      if (case_fields[i].pos == Pos) {
         case_fields[i].value = Value;
         return;
      }
   }
   CHECK(0, "no field at bit %u", Pos);
}

/* main 用例的图像参数：320×240、CTB 64、无 tile、PCM 关。PCM 的四个取值都不
 * 为 0，用来核对 PCM 关时格里的这四个字段写 0。 */
static void
pic_main (DXVA_PicParams_HEVC *Pic)
{
   memset(Pic, 0, sizeof(*Pic));
   Pic->PicWidthInMinCbsY = 20u;
   Pic->PicHeightInMinCbsY = 15u;
   Pic->chroma_format_idc = 1u;
   Pic->bit_depth_luma_minus8 = 0u;
   Pic->bit_depth_chroma_minus8 = 0u;
   Pic->log2_max_pic_order_cnt_lsb_minus4 = 4u;
   Pic->log2_min_luma_coding_block_size_minus3 = 1u;
   Pic->log2_diff_max_min_luma_coding_block_size = 2u;
   Pic->log2_min_transform_block_size_minus2 = 0u;
   Pic->log2_diff_max_min_transform_block_size = 2u;
   Pic->max_transform_hierarchy_depth_inter = 0u;
   Pic->max_transform_hierarchy_depth_intra = 0u;
   Pic->scaling_list_enabled_flag = 0u;
   Pic->amp_enabled_flag = 1u;
   Pic->sample_adaptive_offset_enabled_flag = 1u;
   Pic->pcm_enabled_flag = 0u;
   Pic->pcm_sample_bit_depth_luma_minus1 = 3u;
   Pic->pcm_sample_bit_depth_chroma_minus1 = 3u;
   Pic->pcm_loop_filter_disabled_flag = 1u;
   Pic->log2_diff_max_min_pcm_luma_coding_block_size = 3u;
   Pic->log2_min_pcm_luma_coding_block_size_minus3 = 2u;
   Pic->num_short_term_ref_pic_sets = 2u;
   Pic->long_term_ref_pics_present_flag = 0u;
   Pic->num_long_term_ref_pics_sps = 0u;
   Pic->sps_temporal_mvp_enabled_flag = 1u;
   Pic->strong_intra_smoothing_enabled_flag = 1u;
   Pic->sps_max_dec_pic_buffering_minus1 = 4u;
   Pic->dependent_slice_segments_enabled_flag = 1u;
   Pic->output_flag_present_flag = 0u;
   Pic->num_extra_slice_header_bits = 2u;
   Pic->sign_data_hiding_enabled_flag = 1u;
   Pic->cabac_init_present_flag = 0u;
   Pic->num_ref_idx_l0_default_active_minus1 = 1u;
   Pic->num_ref_idx_l1_default_active_minus1 = 0u;
   Pic->init_qp_minus26 = 0;
   Pic->constrained_intra_pred_flag = 0u;
   Pic->transform_skip_enabled_flag = 0u;
   Pic->cu_qp_delta_enabled_flag = 1u;
   Pic->diff_cu_qp_delta_depth = 1u;
   Pic->pps_cb_qp_offset = 0;
   Pic->pps_cr_qp_offset = 0;
   Pic->pps_slice_chroma_qp_offsets_present_flag = 0u;
   Pic->weighted_pred_flag = 0u;
   Pic->weighted_bipred_flag = 0u;
   Pic->transquant_bypass_enabled_flag = 0u;
   Pic->tiles_enabled_flag = 0u;
   Pic->entropy_coding_sync_enabled_flag = 0u;
   Pic->pps_loop_filter_across_slices_enabled_flag = 1u;
   Pic->loop_filter_across_tiles_enabled_flag = 0u;
   Pic->deblocking_filter_override_enabled_flag = 0u;
   Pic->pps_deblocking_filter_disabled_flag = 0u;
   Pic->pps_beta_offset_div2 = 0;
   Pic->pps_tc_offset_div2 = 0;
   Pic->lists_modification_present_flag = 0u;
   Pic->log2_parallel_merge_level_minus2 = 1u;
   Pic->slice_segment_header_extension_present_flag = 0u;
}

/* 写一次并核对：64 格逐字节相同、第一格与手算的 14 个字相同、字段表逐项相同。 */
static void
spspps_check (const char *Case, const DXVA_PicParams_HEVC *Pic,
              uint32_t PpsId, const uint64_t *Words)
{
   VCODEC_HEVC_ERROR E;
   uint32_t          i;

   memset(&E, 0xFF, sizeof(E));
   CHECK(vcodec_hevc_spspps_write(Pic, PpsId, spspps_buf, sizeof(spspps_buf),
                                  &E) == VCODEC_HEVC_OK,
         "%s: rejected: %s = %u", Case,
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_HEVC_OK && E.Field == NULL && E.Value == 0u,
         "%s: success reason %u field %s value %u", Case, E.Code,
         E.Field != NULL ? E.Field : "(null)", E.Value);

   CHECK(memcmp(spspps_buf, Words, VCODEC_HEVC_SPSPPS_CELL_SIZE) == 0,
         "%s: first cell differs from the expected words", Case);
   for (i = 1u; i < VCODEC_HEVC_SPSPPS_CELLS; i++)
      CHECK(memcmp(spspps_buf, spspps_buf + i * VCODEC_HEVC_SPSPPS_CELL_SIZE,
                   VCODEC_HEVC_SPSPPS_CELL_SIZE) == 0,
            "%s: cell %u differs from cell 0", Case, i);

   for (i = 0u; i < SPSPPS_FIELD_COUNT; i++) {
      const struct spspps_field *F = &case_fields[i];
      uint32_t Got = cell_bits(spspps_buf, F->pos, F->width);

      CHECK(Got == F->value,
            "%s: %s (bit %u, %u bits) = 0x%x, expected 0x%x", Case, F->name,
            F->pos, F->width, Got, F->value);
   }
}

/* 字段的位与宽度：本头常量与字面表逐项相同，SPS 与 PPS 的字段首尾相接、不
 * 重叠，PPS 段到 bit 255 为止；tile 与格尾的位置与字面值相同。 */
static void
test_spspps_layout (void)
{
   uint32_t expect = 0u;
   uint32_t i;

   CHECK(SPSPPS_FIELD_COUNT == 72u, "field rows %u",
         (unsigned)SPSPPS_FIELD_COUNT);
   CHECK(VCODEC_HEVC_SPSPPS_CELL_SIZE == 112u, "cell bytes %u",
         VCODEC_HEVC_SPSPPS_CELL_SIZE);
   CHECK(VCODEC_HEVC_SPSPPS_CELL_SIZE * 8u ==
         VCODEC_HEVC_SPSPPS_CELL_BITS, "cell bits %u",
         VCODEC_HEVC_SPSPPS_CELL_BITS);
   CHECK(VCODEC_HEVC_SPSPPS_CELLS == 64u, "cell count %u",
         VCODEC_HEVC_SPSPPS_CELLS);
   CHECK(VCODEC_HEVC_SPSPPS_CELLS * VCODEC_HEVC_SPSPPS_CELL_SIZE ==
         VCODEC_HEVC_PRIV_SPSPPS_SIZE, "segment bytes %u",
         VCODEC_HEVC_PRIV_SPSPPS_SIZE);
   CHECK(VCODEC_HEVC_SPSPPS_TILE_COLUMNS == 20u, "tile columns %u",
         VCODEC_HEVC_SPSPPS_TILE_COLUMNS);
   CHECK(VCODEC_HEVC_SPSPPS_TILE_ROWS == 22u, "tile rows %u",
         VCODEC_HEVC_SPSPPS_TILE_ROWS);
   CHECK(VCODEC_HEVC_SPSPPS_TILE_BITS == 12u, "tile bits %u",
         VCODEC_HEVC_SPSPPS_TILE_BITS);

   /* 前 69 行是 SPS 与 PPS 的字段，从 bit 0 起到 bit 255。 */
   for (i = 0u; i < 69u; i++) {
      CHECK(main_fields[i].pos == expect, "%s starts at bit %u, expected %u",
            main_fields[i].name, main_fields[i].pos, expect);
      CHECK(main_fields[i].width > 0u, "%s: zero width",
            main_fields[i].name);
      CHECK(main_fields[i].mac_pos == main_fields[i].pos,
            "%s: header bit %u, table %u", main_fields[i].name,
            main_fields[i].mac_pos, main_fields[i].pos);
      CHECK(main_fields[i].mac_width == main_fields[i].width,
            "%s: header width %u, table %u", main_fields[i].name,
            main_fields[i].mac_width, main_fields[i].width);
      expect = main_fields[i].pos + main_fields[i].width;
   }
   CHECK(expect == 256u, "SPS and PPS end at bit %u", expect);
   CHECK(main_fields[68].pos + main_fields[68].width ==
         VCODEC_HEVC_SPSPPS_TILE_COLUMNS_BIT,
         "PPS does not end at the tile columns");
   CHECK(VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT ==
         VCODEC_HEVC_SPSPPS_TILE_COLUMNS_BIT +
         VCODEC_HEVC_SPSPPS_TILE_COLUMNS * VCODEC_HEVC_SPSPPS_TILE_BITS,
         "tile rows start at %u", VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT);

   /* 末三行是格尾：tile 之后 102 位 0、2 位 1、32 位 1，到 bit 895 为止。 */
   CHECK(main_fields[69].pos == VCODEC_HEVC_SPSPPS_ZEROES_BIT,
         "zeroes at %u", main_fields[69].pos);
   CHECK(main_fields[69].pos == VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT +
         VCODEC_HEVC_SPSPPS_TILE_ROWS * VCODEC_HEVC_SPSPPS_TILE_BITS,
         "zeroes do not follow the tile rows");
   CHECK(main_fields[70].pos == main_fields[69].pos +
         main_fields[69].width, "padding bits at %u", main_fields[70].pos);
   CHECK(main_fields[71].pos == main_fields[70].pos +
         main_fields[70].width, "padding at %u", main_fields[71].pos);
   CHECK(main_fields[71].pos + main_fields[71].width ==
         VCODEC_HEVC_SPSPPS_CELL_BITS, "cell ends at bit %u",
         main_fields[71].pos + main_fields[71].width);

   for (i = 69u; i < SPSPPS_FIELD_COUNT; i++) {
      CHECK(main_fields[i].mac_pos == main_fields[i].pos,
            "%s: header bit %u, table %u", main_fields[i].name,
            main_fields[i].mac_pos, main_fields[i].pos);
      CHECK(main_fields[i].mac_width == main_fields[i].width,
            "%s: header width %u, table %u", main_fields[i].name,
            main_fields[i].mac_width, main_fields[i].width);
   }
}

/* 无 tile：列宽写整幅的 CTB 列数减 1，行高写行数减 1，其余项为 0。 */
static void
test_spspps_main (void)
{
   DXVA_PicParams_HEVC Pic;
   uint32_t             i;

   fields_reset();
   pic_main(&Pic);
   spspps_check("main", &Pic, 7u, cell_main);

   CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_COLUMNS_BIT, 12u) ==
         4u, "no tile: column 0 stores 4");
   CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT, 12u) == 3u,
         "no tile: row 0 stores 3");
   for (i = 1u; i < VCODEC_HEVC_SPSPPS_TILE_COLUMNS; i++)
      CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_COLUMNS_BIT +
                      12u * i, 12u) == 0u, "no tile: column %u not 0", i);
   for (i = 1u; i < VCODEC_HEVC_SPSPPS_TILE_ROWS; i++)
      CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT +
                      12u * i, 12u) == 0u, "no tile: row %u not 0", i);
}

/* 各字段的上端：位深 10、POC 的 log2 16、CTB 64 的最小块 64、变换块 32、
 * 层级深度 7、短期集合 64、长期参考 32、参考数 15、QP 25、QP 偏移 12、
 * 去块偏移 6、并行合并 6、附加片头 7、DPB 15。 */
static void
test_spspps_max (void)
{
   DXVA_PicParams_HEVC Pic;

   fields_reset();
   pic_main(&Pic);
   Pic.PicWidthInMinCbsY = 20u;
   Pic.PicHeightInMinCbsY = 11u;
   Pic.bit_depth_luma_minus8 = 2u;
   Pic.bit_depth_chroma_minus8 = 2u;
   Pic.log2_max_pic_order_cnt_lsb_minus4 = 12u;
   Pic.log2_min_luma_coding_block_size_minus3 = 3u;
   Pic.log2_diff_max_min_luma_coding_block_size = 0u;
   Pic.log2_min_transform_block_size_minus2 = 3u;
   Pic.log2_diff_max_min_transform_block_size = 0u;
   Pic.max_transform_hierarchy_depth_inter = 7u;
   Pic.max_transform_hierarchy_depth_intra = 7u;
   Pic.scaling_list_enabled_flag = 1u;
   Pic.pcm_enabled_flag = 0u;
   Pic.num_short_term_ref_pic_sets = 64u;
   Pic.long_term_ref_pics_present_flag = 1u;
   Pic.num_long_term_ref_pics_sps = 32u;
   Pic.sps_max_dec_pic_buffering_minus1 = 15u;
   Pic.output_flag_present_flag = 1u;
   Pic.num_extra_slice_header_bits = 7u;
   Pic.cabac_init_present_flag = 1u;
   Pic.num_ref_idx_l0_default_active_minus1 = 14u;
   Pic.num_ref_idx_l1_default_active_minus1 = 14u;
   Pic.init_qp_minus26 = 25;
   Pic.constrained_intra_pred_flag = 1u;
   Pic.transform_skip_enabled_flag = 1u;
   Pic.diff_cu_qp_delta_depth = 0u;
   Pic.pps_cb_qp_offset = 12;
   Pic.pps_cr_qp_offset = 12;
   Pic.pps_slice_chroma_qp_offsets_present_flag = 1u;
   Pic.weighted_pred_flag = 1u;
   Pic.weighted_bipred_flag = 1u;
   Pic.transquant_bypass_enabled_flag = 1u;
   Pic.deblocking_filter_override_enabled_flag = 1u;
   Pic.pps_deblocking_filter_disabled_flag = 1u;
   Pic.pps_beta_offset_div2 = 6;
   Pic.pps_tc_offset_div2 = 6;
   Pic.lists_modification_present_flag = 1u;
   Pic.log2_parallel_merge_level_minus2 = 4u;
   Pic.slice_segment_header_extension_present_flag = 1u;

   fields_set(10u, 1280u);
   fields_set(26u, 704u);
   fields_set(42u, 10u);
   fields_set(46u, 10u);
   fields_set(50u, 16u);
   fields_set(55u, 0u);
   fields_set(57u, 6u);
   fields_set(60u, 5u);
   fields_set(63u, 0u);
   fields_set(65u, 7u);
   fields_set(68u, 7u);
   fields_set(71u, 1u);
   fields_set(90u, 64u);
   fields_set(97u, 1u);
   fields_set(98u, 32u);
   fields_set(113u, 15u);
   fields_set(128u, 63u);
   fields_set(139u, 1u);
   fields_set(140u, 7u);
   fields_set(154u, 1u);
   fields_set(155u, 15u);
   fields_set(159u, 15u);
   fields_set(163u, 25u);
   fields_set(170u, 1u);
   fields_set(171u, 1u);
   fields_set(173u, 6u);
   fields_set(176u, 12u);
   fields_set(181u, 12u);
   fields_set(186u, 1u);
   fields_set(187u, 1u);
   fields_set(188u, 1u);
   fields_set(189u, 1u);
   fields_set(194u, 1u);
   fields_set(195u, 1u);
   fields_set(196u, 6u);
   fields_set(200u, 6u);
   fields_set(204u, 1u);
   fields_set(205u, 6u);
   fields_set(208u, 1u);

   spspps_check("max", &Pic, 63u, cell_max);
   CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_COLUMNS_BIT, 12u) ==
         19u, "max: column 0 stores 19");
   CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT, 12u) == 10u,
         "max: row 0 stores 10");
}

/* 各字段的下端：色度 0、位深 8、POC 的 log2 4、最小块 8 与 CTB 64、变换块
 * 4 与 16、层级 0、短期与长期参考 0；有符号字段为 -26、-12、-6，按补码写入
 * 字段宽度。64×64 只有 1 个 CTB，列宽与行高都写 0。 */
static void
test_spspps_min (void)
{
   DXVA_PicParams_HEVC Pic;

   fields_reset();
   pic_main(&Pic);
   Pic.PicWidthInMinCbsY = 8u;
   Pic.PicHeightInMinCbsY = 8u;
   Pic.chroma_format_idc = 0u;
   Pic.log2_max_pic_order_cnt_lsb_minus4 = 0u;
   Pic.log2_min_luma_coding_block_size_minus3 = 0u;
   Pic.log2_diff_max_min_luma_coding_block_size = 3u;
   Pic.log2_min_transform_block_size_minus2 = 0u;
   Pic.log2_diff_max_min_transform_block_size = 3u;
   Pic.max_transform_hierarchy_depth_inter = 0u;
   Pic.max_transform_hierarchy_depth_intra = 0u;
   Pic.scaling_list_enabled_flag = 0u;
   Pic.amp_enabled_flag = 0u;
   Pic.sample_adaptive_offset_enabled_flag = 0u;
   Pic.pcm_loop_filter_disabled_flag = 0u;
   Pic.log2_diff_max_min_pcm_luma_coding_block_size = 0u;
   Pic.num_short_term_ref_pic_sets = 0u;
   Pic.long_term_ref_pics_present_flag = 0u;
   Pic.num_long_term_ref_pics_sps = 0u;
   Pic.sps_temporal_mvp_enabled_flag = 0u;
   Pic.strong_intra_smoothing_enabled_flag = 0u;
   Pic.sps_max_dec_pic_buffering_minus1 = 0u;
   Pic.dependent_slice_segments_enabled_flag = 0u;
   Pic.output_flag_present_flag = 0u;
   Pic.num_extra_slice_header_bits = 0u;
   Pic.sign_data_hiding_enabled_flag = 0u;
   Pic.cabac_init_present_flag = 0u;
   Pic.num_ref_idx_l0_default_active_minus1 = 0u;
   Pic.num_ref_idx_l1_default_active_minus1 = 0u;
   Pic.init_qp_minus26 = -26;
   Pic.constrained_intra_pred_flag = 0u;
   Pic.transform_skip_enabled_flag = 0u;
   Pic.cu_qp_delta_enabled_flag = 0u;
   Pic.diff_cu_qp_delta_depth = 0u;
   Pic.pps_cb_qp_offset = -12;
   Pic.pps_cr_qp_offset = -12;
   Pic.pps_slice_chroma_qp_offsets_present_flag = 0u;
   Pic.weighted_pred_flag = 0u;
   Pic.weighted_bipred_flag = 0u;
   Pic.transquant_bypass_enabled_flag = 0u;
   Pic.tiles_enabled_flag = 0u;
   Pic.entropy_coding_sync_enabled_flag = 0u;
   Pic.pps_loop_filter_across_slices_enabled_flag = 0u;
   Pic.loop_filter_across_tiles_enabled_flag = 0u;
   Pic.deblocking_filter_override_enabled_flag = 0u;
   Pic.pps_deblocking_filter_disabled_flag = 0u;
   Pic.pps_beta_offset_div2 = -6;
   Pic.pps_tc_offset_div2 = -6;
   Pic.lists_modification_present_flag = 0u;
   Pic.log2_parallel_merge_level_minus2 = 0u;
   Pic.slice_segment_header_extension_present_flag = 0u;

   fields_set(8u, 0u);
   fields_set(10u, 64u);
   fields_set(26u, 64u);
   fields_set(50u, 4u);
   fields_set(55u, 3u);
   fields_set(57u, 3u);
   fields_set(63u, 3u);
   fields_set(71u, 0u);
   fields_set(72u, 0u);
   fields_set(73u, 0u);
   fields_set(83u, 0u);
   fields_set(84u, 0u);
   fields_set(90u, 0u);
   fields_set(104u, 0u);
   fields_set(105u, 0u);
   fields_set(113u, 0u);
   fields_set(128u, 0u);
   fields_set(138u, 0u);
   fields_set(140u, 0u);
   fields_set(153u, 0u);
   fields_set(155u, 1u);
   fields_set(159u, 1u);
   fields_set(163u, 102u);           /* -26 的 7 位补码 */
   fields_set(172u, 0u);
   fields_set(173u, 6u);
   fields_set(176u, 20u);            /* -12 的 5 位补码 */
   fields_set(181u, 20u);
   fields_set(192u, 0u);
   fields_set(196u, 10u);            /* -6 的 4 位补码 */
   fields_set(200u, 10u);
   fields_set(205u, 2u);

   spspps_check("min", &Pic, 0u, cell_min);
   CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_COLUMNS_BIT, 12u) ==
         0u, "min: column 0 stores 0");
   CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT, 12u) == 0u,
         "min: row 0 stores 0");
}

/* PCM 打开：两个采样位深写 10、最小 PCM 块写 3 + 3、PCM 的差分写 3、去块
 * 关闭位写 1。PCM 关时这四个字段写 0，由 main 用例核对。 */
static void
test_spspps_pcm (void)
{
   DXVA_PicParams_HEVC Pic;

   fields_reset();
   pic_main(&Pic);
   Pic.bit_depth_luma_minus8 = 2u;
   Pic.bit_depth_chroma_minus8 = 2u;
   Pic.pcm_enabled_flag = 1u;
   Pic.pcm_sample_bit_depth_luma_minus1 = 9u;
   Pic.pcm_sample_bit_depth_chroma_minus1 = 9u;
   Pic.pcm_loop_filter_disabled_flag = 1u;
   Pic.log2_diff_max_min_pcm_luma_coding_block_size = 3u;
   Pic.log2_min_pcm_luma_coding_block_size_minus3 = 3u;

   fields_set(42u, 10u);
   fields_set(46u, 10u);
   fields_set(74u, 1u);
   fields_set(75u, 10u);
   fields_set(79u, 10u);
   fields_set(83u, 1u);
   fields_set(84u, 3u);
   fields_set(87u, 6u);

   spspps_check("pcm", &Pic, 7u, cell_pcm);
}

/* 2 × 2 均匀 tile：5 个 CTB 列分成 2、3，4 行分成 2、2，格里的项是减 1。 */
static void
test_spspps_tiles_uniform (void)
{
   DXVA_PicParams_HEVC Pic;
   uint32_t             i;

   fields_reset();
   pic_main(&Pic);
   Pic.tiles_enabled_flag = 1u;
   Pic.uniform_spacing_flag = 1u;
   Pic.num_tile_columns_minus1 = 1u;
   Pic.num_tile_rows_minus1 = 1u;
   Pic.entropy_coding_sync_enabled_flag = 1u;

   fields_set(190u, 1u);
   fields_set(191u, 1u);
   fields_set(212u, 2u);
   fields_set(217u, 2u);

   spspps_check("tiles-uniform", &Pic, 7u, cell_tiles_uniform);

   CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_COLUMNS_BIT, 12u) ==
         1u, "uniform: column 0 stores 1");
   CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_COLUMNS_BIT + 12u, 12u)
         == 2u, "uniform: column 1 stores 2");
   CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT, 12u) == 1u,
         "uniform: row 0 stores 1");
   CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT + 12u, 12u) ==
         1u, "uniform: row 1 stores 1");
   for (i = 2u; i < VCODEC_HEVC_SPSPPS_TILE_COLUMNS; i++)
      CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_COLUMNS_BIT +
                      12u * i, 12u) == 0u, "uniform: column %u not 0", i);
   for (i = 2u; i < VCODEC_HEVC_SPSPPS_TILE_ROWS; i++)
      CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT +
                      12u * i, 12u) == 0u, "uniform: row %u not 0", i);
}

/* 20 × 22 非均匀 tile：8192 × 4352、CTB 16，512 × 272 个 CTB。前 19 列宽
 * 1、2、3 循环，末列 475；前 21 行高 1、2 交替，末行 241。格里的项减 1。 */
static void
test_spspps_tiles_nonuniform (void)
{
   DXVA_PicParams_HEVC Pic;
   uint32_t             i;

   fields_reset();
   pic_main(&Pic);
   Pic.PicWidthInMinCbsY = 1024u;
   Pic.PicHeightInMinCbsY = 544u;
   Pic.log2_min_luma_coding_block_size_minus3 = 0u;
   Pic.log2_diff_max_min_luma_coding_block_size = 1u;
   Pic.tiles_enabled_flag = 1u;
   Pic.uniform_spacing_flag = 0u;
   Pic.num_tile_columns_minus1 = 19u;
   Pic.num_tile_rows_minus1 = 21u;
   Pic.diff_cu_qp_delta_depth = 0u;
   for (i = 0u; i < 19u; i++)
      Pic.column_width_minus1[i] = (USHORT)(i % 3u);
   for (i = 0u; i < 21u; i++)
      Pic.row_height_minus1[i] = (USHORT)(i % 2u);

   fields_set(8u, 1u);
   fields_set(10u, 8192u);
   fields_set(26u, 4352u);
   fields_set(42u, 8u);
   fields_set(46u, 8u);
   fields_set(55u, 1u);
   fields_set(57u, 3u);
   fields_set(173u, 4u);
   fields_set(190u, 1u);
   fields_set(212u, 20u);
   fields_set(217u, 22u);

   spspps_check("tiles-nonuniform", &Pic, 7u, cell_tiles_nonuniform);

   for (i = 0u; i < 19u; i++)
      CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_COLUMNS_BIT +
                      12u * i, 12u) == i % 3u,
            "nonuniform: column %u stores %u", i,
            cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_COLUMNS_BIT +
                      12u * i, 12u));
   CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_COLUMNS_BIT +
                   12u * 19u, 12u) == 474u,
         "nonuniform: last column stores 474");
   for (i = 0u; i < 21u; i++)
      CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT +
                      12u * i, 12u) == i % 2u,
            "nonuniform: row %u stores %u", i,
            cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT +
                      12u * i, 12u));
   CHECK(cell_bits(spspps_buf, VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT +
                   12u * 21u, 12u) == 240u,
         "nonuniform: last row stores 240");
}

/* 核对一个拒绝：返回码、字段名与取值。 */
static void
check_spspps_reject (const char *Name, const DXVA_PicParams_HEVC *Pic,
                     uint32_t PpsId, uint32_t Size, uint32_t Code,
                     const char *Field, uint32_t Value)
{
   VCODEC_HEVC_ERROR E;
   uint32_t          Got;

   memset(&E, 0, sizeof(E));
   Got = vcodec_hevc_spspps_write(Pic, PpsId, spspps_buf, Size, &E);
   CHECK(Got == Code, "%s: code %u, expected %u", Name, Got, Code);
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)",
         Field != NULL ? Field : "(null)");
   CHECK(E.Value == Value, "%s: value %u, expected %u", Name, E.Value, Value);
}

/* 越界的拒绝：空指针、段大小、pps_id 与 tile 的列数、行数、非均匀宽度。 */
static void
test_spspps_reject (void)
{
   DXVA_PicParams_HEVC Pic;
   uint32_t             i;

   fields_reset();
   pic_main(&Pic);

   check_spspps_reject("null pic", NULL, 0u, sizeof(spspps_buf),
                       VCODEC_HEVC_REJ_PIC_NULL, "pic", 0u);
   {
      VCODEC_HEVC_ERROR E;

      memset(&E, 0, sizeof(E));
      CHECK(vcodec_hevc_spspps_write(&Pic, 0u, NULL, sizeof(spspps_buf),
                                     &E) == VCODEC_HEVC_REJ_PRIV_NULL,
            "null cpu: code %u, expected %u", E.Code,
            VCODEC_HEVC_REJ_PRIV_NULL);
      CHECK(E.Field != NULL && strcmp(E.Field, "spspps.cpu") == 0 &&
            E.Value == 0u, "null cpu: field %s value %u",
            E.Field != NULL ? E.Field : "(null)", E.Value);
   }
   check_spspps_reject("short segment", &Pic, 0u,
                       VCODEC_HEVC_PRIV_SPSPPS_SIZE - 1u,
                       VCODEC_HEVC_REJ_PRIV_SIZE, "spspps.size",
                       VCODEC_HEVC_PRIV_SPSPPS_SIZE - 1u);
   check_spspps_reject("pps id 64", &Pic, 64u, sizeof(spspps_buf),
                       VCODEC_HEVC_REJ_PPS_ID, "pps_id", 64u);

   /* Cpu 为空的那一次也是空指针：Err 可省。 */
   CHECK(vcodec_hevc_spspps_write(NULL, 0u, spspps_buf, sizeof(spspps_buf),
                                  NULL) == VCODEC_HEVC_REJ_PIC_NULL,
         "null pic without an out structure");

   Pic.tiles_enabled_flag = 1u;
   Pic.uniform_spacing_flag = 1u;
   Pic.num_tile_columns_minus1 = 20u;
   Pic.num_tile_rows_minus1 = 0u;
   check_spspps_reject("21 columns", &Pic, 0u, sizeof(spspps_buf),
                       VCODEC_HEVC_REJ_TILE, "num_tile_columns_minus1", 20u);

   Pic.num_tile_columns_minus1 = 0u;
   Pic.num_tile_rows_minus1 = 22u;
   check_spspps_reject("23 rows", &Pic, 0u, sizeof(spspps_buf),
                       VCODEC_HEVC_REJ_TILE, "num_tile_rows_minus1", 22u);

   /* 非均匀：64×64、CTB 16，整幅 4 × 4 个 CTB。4 列的宽度各 4 个 CTB，
    * 和为 12，大于整幅的 4，末列算成负值。 */
   Pic.PicWidthInMinCbsY = 8u;
   Pic.PicHeightInMinCbsY = 8u;
   Pic.log2_min_luma_coding_block_size_minus3 = 0u;
   Pic.log2_diff_max_min_luma_coding_block_size = 1u;
   Pic.uniform_spacing_flag = 0u;
   Pic.num_tile_columns_minus1 = 3u;
   Pic.num_tile_rows_minus1 = 0u;
   for (i = 0u; i < 3u; i++)
      Pic.column_width_minus1[i] = 3u;
   check_spspps_reject("column widths", &Pic, 0u, sizeof(spspps_buf),
                       VCODEC_HEVC_REJ_TILE, "tile.columns", 12u);

   /* 反过来，列正常、4 行的高度各 4 个 CTB。 */
   Pic.num_tile_columns_minus1 = 0u;
   Pic.num_tile_rows_minus1 = 3u;
   for (i = 0u; i < 3u; i++)
      Pic.row_height_minus1[i] = 3u;
   check_spspps_reject("row heights", &Pic, 0u, sizeof(spspps_buf),
                       VCODEC_HEVC_REJ_TILE, "tile.rows", 12u);
}

/* 本函数不读的字段：保留位、反馈号与参考列表取满值后，格的内容不变。 */
static void
test_spspps_ignored (void)
{
   DXVA_PicParams_HEVC Pic;
   uint32_t             i;
   VCODEC_HEVC_ERROR    E;

   fields_reset();
   pic_main(&Pic);
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_hevc_spspps_write(&Pic, 7u, spspps_ref, sizeof(spspps_ref),
                                  &E) == VCODEC_HEVC_OK,
         "base write rejected: %s = %u",
         E.Field != NULL ? E.Field : "(null)", E.Value);

   Pic.NoPicReorderingFlag = 1u;
   Pic.NoBiPredFlag = 1u;
   Pic.ReservedBits1 = 1u;
   Pic.ReservedBits2 = 0xFFFFu;
   Pic.ReservedBits3 = 0x1Fu;
   Pic.ReservedBits4 = 0x1FFFu;
   Pic.ReservedBits5 = 0xFFu;
   Pic.ReservedBits6 = 0xFFFFu;
   Pic.ReservedBits7 = 0xFFFFu;
   Pic.StatusReportFeedbackNumber = 0x12345678u;
   Pic.CurrPic.bPicEntry = 0xFFu;
   Pic.ucNumDeltaPocsOfRefRpsIdx = 0xFFu;
   Pic.wNumBitsForShortTermRPSInSlice = 0xFFFFu;
   for (i = 0u; i < 15u; i++) {
      Pic.RefPicList[i].bPicEntry = 0xFFu;
      Pic.PicOrderCntValList[i] = -1;
   }
   for (i = 0u; i < 8u; i++) {
      Pic.RefPicSetStCurrBefore[i] = 0xFFu;
      Pic.RefPicSetStCurrAfter[i] = 0xFFu;
      Pic.RefPicSetLtCurr[i] = 0xFFu;
   }
   Pic.IrapPicFlag = 1u;
   Pic.IdrPicFlag = 1u;
   Pic.IntraPicFlag = 1u;
   Pic.CurrPicOrderCntVal = -1;

   memset(&E, 0, sizeof(E));
   CHECK(vcodec_hevc_spspps_write(&Pic, 7u, spspps_buf, sizeof(spspps_buf),
                                  &E) == VCODEC_HEVC_OK,
         "ignored fields rejected: %s = %u",
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(memcmp(spspps_buf, spspps_ref, sizeof(spspps_ref)) == 0,
         "ignored fields changed the cell");
}

/*
 * 缩放表（vcodec_hevc_scl.c）的用例。
 *
 * 缺省表取 mesa 的 src/vulkan/runtime/vk_video.c 里 h265_scaling_list_default 的
 * 值（编码次序），全 16 的用例用 ucScalingLists0～3 全写 16。
 */

/* 规范 6.5.3 的扫描次序：扫描位置 j 到光栅位置（行 × 边长 + 列）。 */
static const uint8_t scl_scan4[VCODEC_HEVC_SCL_4X4_ELEMENTS] = {
   0,  4,  1,  8,  5,  2, 12,  9,  6,  3, 13, 10,  7, 14, 11, 15,
};

static const uint8_t scl_scan8[VCODEC_HEVC_SCL_8X8_ELEMENTS] = {
   0,  8,  1, 16,  9,  2, 24, 17, 10,  3, 32, 25, 18, 11,  4, 40,
  33, 26, 19, 12,  5, 48, 41, 34, 27, 20, 13,  6, 56, 49, 42, 35,
  28, 21, 14,  7, 57, 50, 43, 36, 29, 22, 15, 58, 51, 44, 37, 30,
  23, 59, 52, 45, 38, 31, 60, 53, 46, 39, 61, 54, 47, 62, 55, 63,
};

static const uint8_t scl_default_4x4[6][VCODEC_HEVC_SCL_4X4_ELEMENTS] = {
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16 },
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16 },
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16 },
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16 },
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16 },
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16 },
};

static const uint8_t scl_default_8x8[6][VCODEC_HEVC_SCL_8X8_ELEMENTS] = {
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 16, 17, 16, 17, 18,
     17, 18, 18, 17, 18, 21, 19, 20, 21, 20, 19, 21, 24, 22, 22, 24,
     24, 22, 22, 24, 25, 25, 27, 30, 27, 25, 25, 29, 31, 35, 35, 31,
     29, 36, 41, 44, 41, 36, 47, 54, 54, 47, 65, 70, 65, 88, 88, 115 },
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 16, 17, 16, 17, 18,
     17, 18, 18, 17, 18, 21, 19, 20, 21, 20, 19, 21, 24, 22, 22, 24,
     24, 22, 22, 24, 25, 25, 27, 30, 27, 25, 25, 29, 31, 35, 35, 31,
     29, 36, 41, 44, 41, 36, 47, 54, 54, 47, 65, 70, 65, 88, 88, 115 },
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 16, 17, 16, 17, 18,
     17, 18, 18, 17, 18, 21, 19, 20, 21, 20, 19, 21, 24, 22, 22, 24,
     24, 22, 22, 24, 25, 25, 27, 30, 27, 25, 25, 29, 31, 35, 35, 31,
     29, 36, 41, 44, 41, 36, 47, 54, 54, 47, 65, 70, 65, 88, 88, 115 },
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 18,
     18, 18, 18, 18, 18, 20, 20, 20, 20, 20, 20, 20, 24, 24, 24, 24,
     24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 28, 28, 28, 28, 28,
     28, 33, 33, 33, 33, 33, 41, 41, 41, 41, 54, 54, 54, 71, 71, 91 },
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 18,
     18, 18, 18, 18, 18, 20, 20, 20, 20, 20, 20, 20, 24, 24, 24, 24,
     24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 28, 28, 28, 28, 28,
     28, 33, 33, 33, 33, 33, 41, 41, 41, 41, 54, 54, 54, 71, 71, 91 },
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 18,
     18, 18, 18, 18, 18, 20, 20, 20, 20, 20, 20, 20, 24, 24, 24, 24,
     24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 28, 28, 28, 28, 28,
     28, 33, 33, 33, 33, 33, 41, 41, 41, 41, 54, 54, 54, 71, 71, 91 },
};

static const uint8_t scl_default_32x32[2][VCODEC_HEVC_SCL_8X8_ELEMENTS] = {
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 16, 17, 16, 17, 18,
     17, 18, 18, 17, 18, 21, 19, 20, 21, 20, 19, 21, 24, 22, 22, 24,
     24, 22, 22, 24, 25, 25, 27, 30, 27, 25, 25, 29, 31, 35, 35, 31,
     29, 36, 41, 44, 41, 36, 47, 54, 54, 47, 65, 70, 65, 88, 88, 115 },
   { 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 18,
     18, 18, 18, 18, 18, 20, 20, 20, 20, 20, 20, 20, 24, 24, 24, 24,
     24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 28, 28, 28, 28, 28,
     28, 33, 33, 33, 33, 33, 41, 41, 41, 41, 54, 54, 54, 71, 71, 91 },
};

static uint8_t scaling_buf[4096];

/* 缺省表作输入：各矩阵与 DC 项原样填进 DXVA 结构。 */
static void
qmatrix_default (DXVA_Qmatrix_HEVC *Qm)
{
   uint32_t i;

   memset(Qm, 0, sizeof(*Qm));
   for (i = 0u; i < VCODEC_HEVC_SCL_4X4_COUNT; i++)
      memcpy(Qm->ucScalingLists0[i], scl_default_4x4[i],
             VCODEC_HEVC_SCL_4X4_ELEMENTS);
   for (i = 0u; i < VCODEC_HEVC_SCL_8X8_COUNT; i++) {
      memcpy(Qm->ucScalingLists1[i], scl_default_8x8[i],
             VCODEC_HEVC_SCL_8X8_ELEMENTS);
      memcpy(Qm->ucScalingLists2[i], scl_default_8x8[i],
             VCODEC_HEVC_SCL_8X8_ELEMENTS);
      Qm->ucScalingListDCCoefSizeID2[i] = 16u;
   }
   for (i = 0u; i < VCODEC_HEVC_SCL_32X32_COUNT; i++) {
      memcpy(Qm->ucScalingLists3[i], scl_default_32x32[i],
             VCODEC_HEVC_SCL_8X8_ELEMENTS);
      Qm->ucScalingListDCCoefSizeID3[i] = 16u;
   }
}

/* 全部矩阵与 DC 写同一个值。 */
static void
qmatrix_fill (DXVA_Qmatrix_HEVC *Qm, uint8_t Value)
{
   memset(Qm, Value, sizeof(*Qm));
}

/* 核对一个拒绝：返回码、字段名与取值。 */
static void
check_scaling_reject (const char *Name, const DXVA_PicParams_HEVC *Pic,
                      const DXVA_Qmatrix_HEVC *Qm, uint8_t *Cpu,
                      uint32_t Size, uint32_t Code, const char *Field,
                      uint32_t Value)
{
   VCODEC_HEVC_ERROR E;
   uint32_t          Present = 0xFFFFFFFFu;
   uint32_t          Got;

   memset(&E, 0, sizeof(E));
   Got = vcodec_hevc_scaling_write(Pic, Qm, Cpu, Size, &Present, &E);
   CHECK(Got == Code, "%s: code %u, expected %u", Name, Got, Code);
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)",
         Field != NULL ? Field : "(null)");
   CHECK(E.Value == Value, "%s: value %u, expected %u", Name, E.Value, Value);
   CHECK(Present == 0u, "%s: present %u, expected 0", Name, Present);
}

/* 布局：各段的偏移首尾相接，恰好 1,360 字节；reg180 与地址标志。 */
static void
test_scaling_layout (void)
{
   CHECK(VCODEC_HEVC_SCL_SIZE == VCODEC_HEVC_PRIV_SCALING_SIZE,
         "scaling size %u, priv segment %u", VCODEC_HEVC_SCL_SIZE,
         VCODEC_HEVC_PRIV_SCALING_SIZE);
   CHECK(VCODEC_HEVC_SCL_SIZE == 1360u, "scaling size %u",
         VCODEC_HEVC_SCL_SIZE);
   CHECK(VCODEC_HEVC_SCL_4X4_OFFSET + 96u == VCODEC_HEVC_SCL_8X8_OFFSET,
         "4x4 end %u", VCODEC_HEVC_SCL_4X4_OFFSET + 96u);
   CHECK(VCODEC_HEVC_SCL_8X8_OFFSET +
         VCODEC_HEVC_SCL_8X8_COUNT * VCODEC_HEVC_SCL_8X8_ELEMENTS ==
         VCODEC_HEVC_SCL_16X16_OFFSET, "8x8 end");
   CHECK(VCODEC_HEVC_SCL_16X16_OFFSET +
         VCODEC_HEVC_SCL_16X16_COUNT * VCODEC_HEVC_SCL_8X8_ELEMENTS ==
         VCODEC_HEVC_SCL_32X32_OFFSET, "16x16 end");
   CHECK(VCODEC_HEVC_SCL_32X32_OFFSET +
         VCODEC_HEVC_SCL_32X32_COUNT * VCODEC_HEVC_SCL_32X32_STRIDE ==
         VCODEC_HEVC_SCL_FACTOR0_SIZE, "factor0 end %u",
         VCODEC_HEVC_SCL_32X32_OFFSET +
         VCODEC_HEVC_SCL_32X32_COUNT * VCODEC_HEVC_SCL_32X32_STRIDE);
   CHECK(VCODEC_HEVC_SCL_32X32_STRIDE ==
         VCODEC_HEVC_SCL_8X8_ELEMENTS + VCODEC_HEVC_SCL_ZERO_SIZE,
         "32x32 stride %u", VCODEC_HEVC_SCL_32X32_STRIDE);
   CHECK(VCODEC_HEVC_SCL_FACTOR0_SIZE == VCODEC_HEVC_SCL_FACTOR1_OFFSET,
         "factor1 offset %u", VCODEC_HEVC_SCL_FACTOR1_OFFSET);
   CHECK(VCODEC_HEVC_SCL_FACTOR1_OFFSET + VCODEC_HEVC_SCL_FACTOR1_SIZE ==
         VCODEC_HEVC_SCL_DC_OFFSET, "dc offset %u",
         VCODEC_HEVC_SCL_DC_OFFSET);
   CHECK(VCODEC_HEVC_SCL_DC_OFFSET + VCODEC_HEVC_SCL_DC_SIZE ==
         VCODEC_HEVC_SCL_RESERVED_OFFSET, "reserved offset %u",
         VCODEC_HEVC_SCL_RESERVED_OFFSET);
   CHECK(VCODEC_HEVC_SCL_RESERVED_OFFSET + VCODEC_HEVC_SCL_RESERVED_SIZE ==
         VCODEC_HEVC_SCL_SIZE, "scaling end %u", VCODEC_HEVC_SCL_SIZE);

   CHECK(VDPU381_REG_HEVC_SCANLIST == 0x2D0u, "reg180 0x%x",
         VDPU381_REG_HEVC_SCANLIST);
   CHECK(VDPU381_REG_HEVC_SCANLIST == VDPU381_REG_SCANLIST_BASE,
         "reg180 alias");
   CHECK(VDPU381_REG012_HEVC_SCANLIST_ADDR_VALID_EN_SHIFT == 8u &&
         VDPU381_REG012_HEVC_SCANLIST_ADDR_VALID_EN_WIDTH == 1u,
         "scanlist_addr_valid_en shift %u width %u",
         VDPU381_REG012_HEVC_SCANLIST_ADDR_VALID_EN_SHIFT,
         VDPU381_REG012_HEVC_SCANLIST_ADDR_VALID_EN_WIDTH);
   CHECK(vdpu381_hevc_reg_is_addr(VDPU381_REG_HEVC_SCANLIST) == 1u,
         "reg180 must carry the address flag");
}

/* 全 16：布局的每段逐字节核对；段外的字节不动。 */
static void
test_scaling_all16 (void)
{
   DXVA_PicParams_HEVC Pic;
   DXVA_Qmatrix_HEVC   Qm;
   VCODEC_HEVC_ERROR   E;
   uint32_t            Present = 0u;
   uint32_t            i;

   memset(&Pic, 0, sizeof(Pic));
   Pic.scaling_list_enabled_flag = 1u;
   qmatrix_fill(&Qm, 16u);

   memset(scaling_buf, 0xA5, sizeof(scaling_buf));
   memset(&E, 0xFF, sizeof(E));
   CHECK(vcodec_hevc_scaling_write(&Pic, &Qm, scaling_buf,
                                   sizeof(scaling_buf), &Present,
                                   &E) == VCODEC_HEVC_OK,
         "all 16 rejected: %s = %u",
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_HEVC_OK && E.Field == NULL && E.Value == 0u,
         "all 16 reason code %u field %s value %u", E.Code,
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(Present == 1u, "all 16 present %u", Present);

   /* 4×4、8×8、16×16 与第一张 32×32 是全 16；32×32 的两张各自后跟 128 字节
    * 0，所以 scalingfactor0 的 928～1,055 与 1,120～1,247 是 0。 */
   for (i = 0u; i < VCODEC_HEVC_SCL_32X32_OFFSET + 64u; i++)
      CHECK(scaling_buf[i] == 16u, "factor0 byte %u = %u", i,
            scaling_buf[i]);
   for (i = VCODEC_HEVC_SCL_32X32_OFFSET + 64u;
        i < VCODEC_HEVC_SCL_32X32_OFFSET + VCODEC_HEVC_SCL_32X32_STRIDE; i++)
      CHECK(scaling_buf[i] == 0u, "32x32 tail byte %u = %u", i,
            scaling_buf[i]);
   for (i = VCODEC_HEVC_SCL_32X32_OFFSET + VCODEC_HEVC_SCL_32X32_STRIDE;
        i < VCODEC_HEVC_SCL_32X32_OFFSET +
            VCODEC_HEVC_SCL_32X32_STRIDE + 64u; i++)
      CHECK(scaling_buf[i] == 16u, "32x32 second byte %u = %u", i,
            scaling_buf[i]);
   for (i = VCODEC_HEVC_SCL_32X32_OFFSET + VCODEC_HEVC_SCL_32X32_STRIDE + 64u;
        i < VCODEC_HEVC_SCL_FACTOR0_SIZE; i++)
      CHECK(scaling_buf[i] == 0u, "32x32 second tail byte %u = %u", i,
            scaling_buf[i]);
   for (i = 0u; i < VCODEC_HEVC_SCL_FACTOR1_SIZE; i++)
      CHECK(scaling_buf[VCODEC_HEVC_SCL_FACTOR1_OFFSET + i] == 16u,
            "factor1 byte %u = %u", i,
            scaling_buf[VCODEC_HEVC_SCL_FACTOR1_OFFSET + i]);
   for (i = 0u; i < 6u; i++)
      CHECK(scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + i] == 16u,
            "dc2 byte %u = %u", i,
            scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + i]);
   CHECK(scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 6u] == 16u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 7u] == 0u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 8u] == 0u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 9u] == 16u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 10u] == 0u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 11u] == 0u,
         "dc3 bytes %u %u %u %u %u %u",
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 6u],
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 7u],
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 8u],
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 9u],
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 10u],
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 11u]);
   for (i = 0u; i < VCODEC_HEVC_SCL_RESERVED_SIZE; i++)
      CHECK(scaling_buf[VCODEC_HEVC_SCL_RESERVED_OFFSET + i] == 0u,
            "reserved byte %u = %u", i,
            scaling_buf[VCODEC_HEVC_SCL_RESERVED_OFFSET + i]);

   /* 段外的字节不动。 */
   for (i = VCODEC_HEVC_SCL_SIZE; i < sizeof(scaling_buf); i++)
      CHECK(scaling_buf[i] == 0xA5u, "all 16: byte %u past the segment = "
            "0x%02X", i, scaling_buf[i]);
}

/* mesa 的缺省表：整段的 CRC32 与各段的抽样值；段外的字节不动。 */
static void
test_scaling_default (void)
{
   DXVA_PicParams_HEVC Pic;
   DXVA_Qmatrix_HEVC   Qm;
   VCODEC_HEVC_ERROR   E;
   uint32_t            Present = 0u;
   uint32_t            Crc;
   uint32_t            i;

   memset(&Pic, 0, sizeof(Pic));
   Pic.scaling_list_enabled_flag = 1u;
   qmatrix_default(&Qm);

   memset(scaling_buf, 0xA5, sizeof(scaling_buf));
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_hevc_scaling_write(&Pic, &Qm, scaling_buf,
                                   sizeof(scaling_buf), &Present,
                                   &E) == VCODEC_HEVC_OK,
         "default rejected: %s = %u",
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(Present == 1u, "default present %u", Present);

   Crc = crc32_bytes(scaling_buf, VCODEC_HEVC_SCL_SIZE);
   CHECK(Crc == 0x20B2A8DBu, "default scaling crc32 0x%08X", Crc);

   /* 4×4 六张全 16；8×8 的第一张在矩阵内位置 6（列 6、行 0）上是 21、末字节
    * 是 115；16×16 与 32×32 的第一张相同。 */
   CHECK(scaling_buf[0] == 16u && scaling_buf[95] == 16u,
         "4x4 bytes %u %u", scaling_buf[0], scaling_buf[95]);
   CHECK(scaling_buf[VCODEC_HEVC_SCL_8X8_OFFSET + 6u] == 21u,
         "8x8 byte 6 = %u, expected 21",
         scaling_buf[VCODEC_HEVC_SCL_8X8_OFFSET + 6u]);
   CHECK(scaling_buf[VCODEC_HEVC_SCL_8X8_OFFSET + 63u] == 115u,
         "8x8 last = %u, expected 115",
         scaling_buf[VCODEC_HEVC_SCL_8X8_OFFSET + 63u]);
   CHECK(scaling_buf[VCODEC_HEVC_SCL_16X16_OFFSET + 6u] == 21u,
         "16x16 byte 6 = %u, expected 21",
         scaling_buf[VCODEC_HEVC_SCL_16X16_OFFSET + 6u]);
   CHECK(scaling_buf[VCODEC_HEVC_SCL_32X32_OFFSET + 6u] == 21u,
         "32x32 byte 6 = %u, expected 21",
         scaling_buf[VCODEC_HEVC_SCL_32X32_OFFSET + 6u]);
   CHECK(scaling_buf[VCODEC_HEVC_SCL_32X32_OFFSET +
                     VCODEC_HEVC_SCL_8X8_ELEMENTS +
                     VCODEC_HEVC_SCL_ZERO_SIZE + 6u] == 20u,
         "32x32 second matrix byte 6 = %u, expected 20",
         scaling_buf[VCODEC_HEVC_SCL_32X32_OFFSET +
                     VCODEC_HEVC_SCL_8X8_ELEMENTS +
                     VCODEC_HEVC_SCL_ZERO_SIZE + 6u]);
   CHECK(scaling_buf[VCODEC_HEVC_SCL_32X32_OFFSET +
                     VCODEC_HEVC_SCL_8X8_ELEMENTS +
                     VCODEC_HEVC_SCL_ZERO_SIZE + 63u] == 91u,
         "32x32 second matrix last = %u, expected 91",
         scaling_buf[VCODEC_HEVC_SCL_32X32_OFFSET +
                     VCODEC_HEVC_SCL_8X8_ELEMENTS +
                     VCODEC_HEVC_SCL_ZERO_SIZE + 63u]);
   for (i = 0u; i < VCODEC_HEVC_SCL_ZERO_SIZE; i++)
      CHECK(scaling_buf[VCODEC_HEVC_SCL_32X32_OFFSET +
                        VCODEC_HEVC_SCL_8X8_ELEMENTS + i] == 0u,
            "32x32 tail byte %u = %u", i,
            scaling_buf[VCODEC_HEVC_SCL_32X32_OFFSET +
                        VCODEC_HEVC_SCL_8X8_ELEMENTS + i]);

   /* 六张 4×4 的光栅副本仍是 16。DC 全是 16，32×32 的两项后跟 0。 */
   for (i = 0u; i < VCODEC_HEVC_SCL_FACTOR1_SIZE; i++)
      CHECK(scaling_buf[VCODEC_HEVC_SCL_FACTOR1_OFFSET + i] == 16u,
            "default factor1 byte %u = %u", i,
            scaling_buf[VCODEC_HEVC_SCL_FACTOR1_OFFSET + i]);
   CHECK(scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 5u] == 16u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 6u] == 16u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 7u] == 0u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 8u] == 0u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 9u] == 16u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 10u] == 0u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 11u] == 0u,
         "default dc bytes");

   /* 段外的字节不动。 */
   for (i = VCODEC_HEVC_SCL_SIZE; i < sizeof(scaling_buf); i++)
      CHECK(scaling_buf[i] == 0xA5u, "default: byte %u past the segment = "
            "0x%02X", i, scaling_buf[i]);
}

/* DC 项：16×16 的六项与 32×32 的两项（各后跟两个 0），矩阵仍是全 16。 */
static void
test_scaling_dc (void)
{
   DXVA_PicParams_HEVC Pic;
   DXVA_Qmatrix_HEVC   Qm;
   VCODEC_HEVC_ERROR   E;
   uint32_t            Present = 0u;
   uint32_t            i;

   memset(&Pic, 0, sizeof(Pic));
   Pic.scaling_list_enabled_flag = 1u;
   qmatrix_fill(&Qm, 16u);
   for (i = 0u; i < VCODEC_HEVC_SCL_16X16_COUNT; i++)
      Qm.ucScalingListDCCoefSizeID2[i] = (uint8_t)(20u + i);
   Qm.ucScalingListDCCoefSizeID3[0] = 26u;
   Qm.ucScalingListDCCoefSizeID3[1] = 27u;

   memset(scaling_buf, 0xA5, sizeof(scaling_buf));
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_hevc_scaling_write(&Pic, &Qm, scaling_buf,
                                   sizeof(scaling_buf), &Present,
                                   &E) == VCODEC_HEVC_OK,
         "dc rejected: %s = %u",
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(Present == 1u, "dc present %u", Present);

   for (i = 0u; i < VCODEC_HEVC_SCL_16X16_COUNT; i++)
      CHECK(scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + i] == 20u + i,
            "dc2 %u = %u", i, scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + i]);
   CHECK(scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 6u] == 26u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 7u] == 0u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 8u] == 0u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 9u] == 27u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 10u] == 0u &&
         scaling_buf[VCODEC_HEVC_SCL_DC_OFFSET + 11u] == 0u,
         "dc3 bytes");
   CHECK(scaling_buf[VCODEC_HEVC_SCL_4X4_OFFSET] == 16u &&
         scaling_buf[VCODEC_HEVC_SCL_FACTOR1_OFFSET] == 16u,
         "dc changed a matrix");
}

/*
 * 4×4 与 8×8 的扫描往返：把一张光栅矩阵按规范 6.5.3 的次序排成 DXVA 的输入，
 * 写出来的 4×4 副本（scalingfactor1）与原矩阵相同，scalingfactor0 是它的转置；
 * 8×8 的 scalingfactor0 也是转置后的原矩阵。
 */
static void
test_scaling_scan (void)
{
   DXVA_PicParams_HEVC Pic;
   DXVA_Qmatrix_HEVC   Qm;
   VCODEC_HEVC_ERROR   E;
   uint32_t            Present = 0u;
   uint32_t            List;
   uint32_t            j;
   uint32_t            r;
   uint32_t            c;
   uint8_t             Raster[VCODEC_HEVC_SCL_8X8_ELEMENTS];

   memset(&Pic, 0, sizeof(Pic));
   Pic.scaling_list_enabled_flag = 1u;
   qmatrix_fill(&Qm, 16u);

   /* 4×4：第 List 张的光栅值是 List × 16 + 元素号 + 1，按扫描次序填入。 */
   for (List = 0u; List < VCODEC_HEVC_SCL_4X4_COUNT; List++) {
      for (j = 0u; j < VCODEC_HEVC_SCL_4X4_ELEMENTS; j++)
         Qm.ucScalingLists0[List][j] =
            (uint8_t)(List * VCODEC_HEVC_SCL_4X4_ELEMENTS +
                      scl_scan4[j] + 1u);
   }
   /* 8×8：第 List 张的光栅值是 List × 10 + 元素号 + 1，按扫描次序填入。 */
   for (List = 0u; List < VCODEC_HEVC_SCL_8X8_COUNT; List++) {
      for (j = 0u; j < VCODEC_HEVC_SCL_8X8_ELEMENTS; j++) {
         uint8_t Value = (uint8_t)(List * 10u + scl_scan8[j] + 1u);

         Qm.ucScalingLists1[List][j] = Value;
         Qm.ucScalingLists2[List][j] = Value;
      }
   }
   Qm.ucScalingLists3[0][0] = 200u;
   Qm.ucScalingLists3[1][0] = 201u;

   memset(scaling_buf, 0xA5, sizeof(scaling_buf));
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_hevc_scaling_write(&Pic, &Qm, scaling_buf,
                                   sizeof(scaling_buf), &Present,
                                   &E) == VCODEC_HEVC_OK,
         "scan rejected: %s = %u",
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(Present == 1u, "scan present %u", Present);

   /* 4×4：原矩阵在 scalingfactor1，转置在 scalingfactor0。 */
   for (List = 0u; List < VCODEC_HEVC_SCL_4X4_COUNT; List++) {
      for (j = 0u; j < VCODEC_HEVC_SCL_4X4_ELEMENTS; j++)
         Raster[j] = (uint8_t)(List * VCODEC_HEVC_SCL_4X4_ELEMENTS + j + 1u);

      for (j = 0u; j < VCODEC_HEVC_SCL_4X4_ELEMENTS; j++)
         CHECK(scaling_buf[VCODEC_HEVC_SCL_FACTOR1_OFFSET +
                           List * VCODEC_HEVC_SCL_4X4_ELEMENTS + j] ==
               Raster[j], "4x4 list %u raster byte %u", List, j);

      for (r = 0u; r < 4u; r++) {
         for (c = 0u; c < 4u; c++)
            CHECK(scaling_buf[VCODEC_HEVC_SCL_4X4_OFFSET +
                              List * VCODEC_HEVC_SCL_4X4_ELEMENTS +
                              c * 4u + r] == Raster[r * 4u + c],
                  "4x4 list %u transpose (%u,%u)", List, r, c);
      }
   }

   /* 8×8：scalingfactor0 的转置与原矩阵相同。 */
   for (List = 0u; List < VCODEC_HEVC_SCL_8X8_COUNT; List++) {
      for (j = 0u; j < VCODEC_HEVC_SCL_8X8_ELEMENTS; j++)
         Raster[j] = (uint8_t)(List * 10u + j + 1u);

      for (r = 0u; r < 8u; r++) {
         for (c = 0u; c < 8u; c++) {
            CHECK(scaling_buf[VCODEC_HEVC_SCL_8X8_OFFSET +
                              List * VCODEC_HEVC_SCL_8X8_ELEMENTS +
                              c * 8u + r] == Raster[r * 8u + c],
                  "8x8 list %u transpose (%u,%u)", List, r, c);
            CHECK(scaling_buf[VCODEC_HEVC_SCL_16X16_OFFSET +
                              List * VCODEC_HEVC_SCL_8X8_ELEMENTS +
                              c * 8u + r] == Raster[r * 8u + c],
                  "16x16 list %u transpose (%u,%u)", List, r, c);
         }
      }
   }

   /* 32×32 的两张：第 0 项是 200、201，其余是 16。 */
   CHECK(scaling_buf[VCODEC_HEVC_SCL_32X32_OFFSET] == 200u,
         "32x32 first byte %u, expected 200",
         scaling_buf[VCODEC_HEVC_SCL_32X32_OFFSET]);
   CHECK(scaling_buf[VCODEC_HEVC_SCL_32X32_OFFSET +
                     VCODEC_HEVC_SCL_32X32_STRIDE] == 201u,
         "32x32 second first byte %u, expected 201",
         scaling_buf[VCODEC_HEVC_SCL_32X32_OFFSET +
                     VCODEC_HEVC_SCL_32X32_STRIDE]);
}

/* 缩放表关着时不写；开着而没有量化矩阵时拒绝；参数原因与越界。 */
static void
test_scaling_reject (void)
{
   DXVA_PicParams_HEVC Pic;
   DXVA_Qmatrix_HEVC   Qm;
   VCODEC_HEVC_ERROR   E;
   uint32_t            Present = 0xFFFFFFFFu;
   uint8_t             Sent[VCODEC_HEVC_PRIV_SCALING_SIZE];

   memset(&Pic, 0, sizeof(Pic));
   memset(&Qm, 0, sizeof(Qm));
   memset(Sent, 0xA5, sizeof(Sent));

   check_scaling_reject("null pic", NULL, &Qm, scaling_buf,
                        sizeof(scaling_buf), VCODEC_HEVC_REJ_PIC_NULL,
                        "pic", 0u);

   /* 关着：整段不写，Present 为 0。 */
   Pic.scaling_list_enabled_flag = 0u;
   memset(scaling_buf, 0xA5, sizeof(Sent));
   memset(&E, 0xFF, sizeof(E));
   CHECK(vcodec_hevc_scaling_write(&Pic, NULL, scaling_buf,
                                   sizeof(scaling_buf), &Present,
                                   &E) == VCODEC_HEVC_OK,
         "disabled with no matrix: code %u", E.Code);
   CHECK(E.Code == VCODEC_HEVC_OK && E.Field == NULL && E.Value == 0u,
         "disabled reason code %u field %s value %u", E.Code,
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(Present == 0u, "disabled present %u", Present);
   CHECK(memcmp(Sent, scaling_buf, sizeof(Sent)) == 0,
         "disabled changed the segment");
   CHECK(vcodec_hevc_scaling_write(&Pic, NULL, NULL, 0u, NULL, NULL) ==
         VCODEC_HEVC_OK, "disabled with null cpu and size");

   /* 关着时即使给了矩阵也不写。 */
   qmatrix_fill(&Qm, 16u);
   memset(scaling_buf, 0xA5, sizeof(Sent));
   Present = 0xFFFFFFFFu;
   CHECK(vcodec_hevc_scaling_write(&Pic, &Qm, scaling_buf,
                                   sizeof(scaling_buf), &Present,
                                   NULL) == VCODEC_HEVC_OK,
         "disabled with a matrix");
   CHECK(Present == 0u, "disabled with a matrix: present %u", Present);
   CHECK(memcmp(Sent, scaling_buf, sizeof(Sent)) == 0,
         "disabled with a matrix changed the segment");

   /* 开着而没有量化矩阵：拒绝，段不动。 */
   Pic.scaling_list_enabled_flag = 1u;
   check_scaling_reject("enabled without matrix", &Pic, NULL, scaling_buf,
                        sizeof(scaling_buf), VCODEC_HEVC_REJ_SCALING,
                        "scaling.qm", 0u);
   CHECK(vcodec_hevc_scaling_write(&Pic, NULL, scaling_buf,
                                   sizeof(scaling_buf), NULL,
                                   NULL) == VCODEC_HEVC_REJ_SCALING,
         "enabled without matrix and without an out structure");

   /* 有了矩阵之后的空指针与短段。 */
   qmatrix_fill(&Qm, 16u);
   check_scaling_reject("null cpu", &Pic, &Qm, NULL, sizeof(scaling_buf),
                        VCODEC_HEVC_REJ_PRIV_NULL, "scaling.cpu", 0u);
   check_scaling_reject("short segment", &Pic, &Qm, scaling_buf,
                        VCODEC_HEVC_SCL_SIZE - 1u,
                        VCODEC_HEVC_REJ_PRIV_SIZE, "scaling.size",
                        VCODEC_HEVC_SCL_SIZE - 1u);
}

/*
 * 参考与 POC（vcodec_hevc_refs.c）：按寄存器号找写表里的一条。
 * 未写时记一次失败并返回 0xFFFFFFFF，后续比较仍会报出差异。
 */
static uint32_t
refs_value (const char *Name, const RKG_VID_SUB_PRIV *Table, uint32_t Reg)
{
   uint32_t i;

   for (i = 0u; i < Table->Count; i++) {
      if (Table->Entry[i].Reg == Reg)
         return Table->Entry[i].Value;
   }
   CHECK(0, "%s: register 0x%x not written", Name, Reg);
   return 0xFFFFFFFFu;
}

/* 同上的地址标志。 */
static uint32_t
refs_flags (const char *Name, const RKG_VID_SUB_PRIV *Table, uint32_t Reg)
{
   uint32_t i;

   for (i = 0u; i < Table->Count; i++) {
      if (Table->Entry[i].Reg == Reg)
         return Table->Entry[i].Flags;
   }
   CHECK(0, "%s: register 0x%x not written", Name, Reg);
   return 0xFFFFFFFFu;
}

/* 表面表：128 项都分配好、colmv 有效；用例再按需要清掉其中几项。 */
static void
refs_surfaces_init (VCODEC_HEVC_SURFACE *Surfaces)
{
   uint32_t i;

   memset(Surfaces, 0, sizeof(VCODEC_HEVC_SURFACE) *
                        VCODEC_HEVC_SURFACE_COUNT);
   for (i = 0u; i < VCODEC_HEVC_SURFACE_COUNT; i++) {
      Surfaces[i].LumaGpu = 0x10000000u + i * 0x1000u;
      Surfaces[i].ColmvGpu = 0x20000000u + i * 0x40u;
      Surfaces[i].Stride = 256u;
      Surfaces[i].HeightAligned = 240u;
      Surfaces[i].BitDepth = 8u;
      Surfaces[i].ColmvValid = 1u;
   }
}

/* 一帧的图像参数：当前图的号与 POC，十五个参考槽先都置空。 */
static void
refs_pic_init (DXVA_PicParams_HEVC *Pic, uint32_t Curr, int32_t CurrPoc)
{
   uint32_t i;

   memset(Pic, 0, sizeof(*Pic));
   Pic->CurrPic.bPicEntry = (UCHAR)Curr;
   Pic->CurrPicOrderCntVal = CurrPoc;
   for (i = 0u; i < VCODEC_HEVC_REF_LIST_COUNT; i++)
      Pic->RefPicList[i].bPicEntry = 0xFFu;
}

/* 把一个参考槽指向表面 Index，POC 为 Poc；AssociatedFlag 为 0。 */
static void
refs_set (DXVA_PicParams_HEVC *Pic, uint32_t Slot, uint32_t Index, int32_t Poc)
{
   Pic->RefPicList[Slot].bPicEntry = (UCHAR)Index;
   Pic->PicOrderCntValList[Slot] = Poc;
}

/* 检查一条参考帧地址与一条参考 colmv 地址。 */
static void
check_ref_addr (const RKG_VID_SUB_PRIV *Table, uint32_t Slot, uint32_t Luma,
                uint32_t Colmv)
{
   CHECK(refs_value("ref luma", Table,
                    VDPU381_REG_REF_BASE + 4u * Slot) == Luma,
         "ref %u luma 0x%x, expected 0x%x", Slot,
         refs_value("ref luma", Table, VDPU381_REG_REF_BASE + 4u * Slot),
         Luma);
   CHECK(refs_flags("ref luma", Table,
                    VDPU381_REG_REF_BASE + 4u * Slot) == RKG_VID_REG_F_IOVA,
         "ref %u luma is not flagged as an address", Slot);
   CHECK(refs_value("ref colmv", Table,
                    VDPU381_REG_REF_COLMV_BASE + 4u * Slot) == Colmv,
         "ref %u colmv 0x%x, expected 0x%x", Slot,
         refs_value("ref colmv", Table,
                    VDPU381_REG_REF_COLMV_BASE + 4u * Slot), Colmv);
   CHECK(refs_flags("ref colmv", Table,
                    VDPU381_REG_REF_COLMV_BASE + 4u * Slot) ==
         RKG_VID_REG_F_IOVA, "ref %u colmv is not flagged as an address",
         Slot);
}

/* 十五个参考都有效、表面都在：POC、有效位、错误参考与 POC 高位。 */
static void
test_refs_valid (void)
{
   DXVA_PicParams_HEVC  Pic;
   VCODEC_HEVC_SURFACE  Surfaces[VCODEC_HEVC_SURFACE_COUNT];
   RKG_VID_SUB_PRIV     Table;
   VCODEC_HEVC_REFS     Refs;
   VCODEC_HEVC_ERROR    E;
   uint32_t             i;

   refs_pic_init(&Pic, 40u, 10);
   refs_surfaces_init(Surfaces);
   for (i = 0u; i < VCODEC_HEVC_REF_LIST_COUNT; i++)
      refs_set(&Pic, i, i + 1u, (int32_t)(i * 3u));

   vcodec_wtab_init(&Table, VCODEC_WTAB_FMT_HEVC);
   memset(&E, 0xFF, sizeof(E));
   CHECK(vcodec_hevc_refs_write(&Pic, Surfaces, NULL, &Table, &Refs, &E) ==
         VCODEC_HEVC_OK, "all valid: code %u field %s value %u", E.Code,
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_HEVC_OK && E.Field == NULL && E.Value == 0u,
         "all valid: reason code %u field %s value %u", E.Code,
         E.Field != NULL ? E.Field : "(null)", E.Value);

   CHECK(refs_value("reg065", &Table, VDPU381_REG_CUR_TOP_POC) == 10u,
         "current POC %u", refs_value("reg065", &Table,
                                      VDPU381_REG_CUR_TOP_POC));
   for (i = 0u; i < VDPU381_HEVC_REF_POC_COUNT; i++) {
      uint32_t Want = i < VCODEC_HEVC_REF_LIST_COUNT ? i * 3u : 0u;

      CHECK(refs_value("ref POC", &Table, VDPU381_HEVC_REF_POC_REG(i)) == Want,
            "ref %u POC %u, expected %u", i,
            refs_value("ref POC", &Table, VDPU381_HEVC_REF_POC_REG(i)), Want);
   }

   /* 十五个有效位：每四位一组，组后四位 0。 */
   CHECK(refs_value("reg099", &Table, VDPU381_REG_HEVC_REF_VALID) ==
         0x070F0F0Fu, "reg099 0x%x",
         refs_value("reg099", &Table, VDPU381_REG_HEVC_REF_VALID));
   CHECK(refs_value("reg103", &Table, VDPU381_REG_HEVC_REF_SAME_LAYER) ==
         0x0000FFFFu, "reg103 0x%x",
         refs_value("reg103", &Table, VDPU381_REG_HEVC_REF_SAME_LAYER));

   /* POC 9 在槽 3（表面 4），离当前帧的 10 最近；槽 15 填错误参考。 */
   CHECK(refs_value("reg132", &Table, VDPU381_REG_ERROR_REF_BASE) ==
         Surfaces[4].LumaGpu, "error ref luma 0x%x",
         refs_value("reg132", &Table, VDPU381_REG_ERROR_REF_BASE));
   CHECK(refs_flags("reg132", &Table, VDPU381_REG_ERROR_REF_BASE) ==
         RKG_VID_REG_F_IOVA, "reg132 is not flagged as an address");
   for (i = 0u; i < 16u; i++) {
      uint32_t Index = i < VCODEC_HEVC_REF_LIST_COUNT ? i + 1u : 4u;

      check_ref_addr(&Table, i, Surfaces[Index].LumaGpu,
                     Surfaces[Index].ColmvGpu);
   }

   /* 有可用参考：error_intra_mode 为 0；POC 高位全 0。 */
   CHECK(refs_value("reg021", &Table, VDPU381_REG_ERROR_CTRL) == 0x00000004u,
         "reg021 0x%x", refs_value("reg021", &Table, VDPU381_REG_ERROR_CTRL));
   for (i = 0u; i < 5u; i++)
      CHECK(refs_value("POC high", &Table,
                       VDPU381_REG_REF_POC_HIGH + 4u * i) == 0u,
            "POC high reg %u is not 0", i);

   CHECK(Refs.MissingRefs == 0u, "missing refs 0x%x", Refs.MissingRefs);
   CHECK(Refs.ValidRefs == 0x070F0F0Fu, "valid refs 0x%x", Refs.ValidRefs);
   CHECK(Refs.ErrorRef == 4u, "error ref %u", Refs.ErrorRef);
   CHECK(Refs.ErrorIsCurrent == 0u, "error ref is current");
   CHECK(Refs.ErrorIntraMode == 0u, "error intra mode %u",
         Refs.ErrorIntraMode);
   CHECK(Table.Count == 58u, "entries %u, expected 58", Table.Count);
}

/* 空槽、缺失参考与 colmv 无效的槽：有效位、地址、位图与错误参考的选法。 */
static void
test_refs_mixed (void)
{
   DXVA_PicParams_HEVC  Pic;
   VCODEC_HEVC_SURFACE  Surfaces[VCODEC_HEVC_SURFACE_COUNT];
   RKG_VID_SUB_PRIV     Table;
   VCODEC_HEVC_REFS     Refs;
   VCODEC_HEVC_ERROR    E;
   uint32_t             i;

   refs_pic_init(&Pic, 10u, 100);
   refs_surfaces_init(Surfaces);
   Surfaces[21].LumaGpu = 0u;        /* 槽 3：表面缺失 */
   Surfaces[22].ColmvValid = 0u;     /* 槽 4：colmv 无效 */
   refs_set(&Pic, 1, 20u, 95);       /* 离当前帧 5 */
   refs_set(&Pic, 3, 21u, 97);       /* 缺失 */
   refs_set(&Pic, 4, 22u, 130);      /* colmv 无效 */
   refs_set(&Pic, 5, 23u, 90);       /* 离当前帧 10 */
   Pic.RefPicList[0].bPicEntry = 0xFFu;
   Pic.RefPicList[2].bPicEntry = 0x7Fu;

   vcodec_wtab_init(&Table, VCODEC_WTAB_FMT_HEVC);
   memset(&E, 0xFF, sizeof(E));
   CHECK(vcodec_hevc_refs_write(&Pic, Surfaces, NULL, &Table, &Refs, &E) ==
         VCODEC_HEVC_OK, "mixed: code %u field %s value %u", E.Code,
         E.Field != NULL ? E.Field : "(null)", E.Value);

   CHECK(refs_value("ref 1 POC", &Table, VDPU381_HEVC_REF_POC_REG(1u)) == 95u,
         "ref 1 POC %u", refs_value("ref 1 POC", &Table,
                                    VDPU381_HEVC_REF_POC_REG(1u)));
   CHECK(refs_value("ref 3 POC", &Table, VDPU381_HEVC_REF_POC_REG(3u)) == 97u,
         "ref 3 POC %u", refs_value("ref 3 POC", &Table,
                                    VDPU381_HEVC_REF_POC_REG(3u)));
   CHECK(refs_value("ref 4 POC", &Table, VDPU381_HEVC_REF_POC_REG(4u)) == 130u,
         "ref 4 POC %u", refs_value("ref 4 POC", &Table,
                                    VDPU381_HEVC_REF_POC_REG(4u)));
   CHECK(refs_value("ref 5 POC", &Table, VDPU381_HEVC_REF_POC_REG(5u)) == 90u,
         "ref 5 POC %u", refs_value("ref 5 POC", &Table,
                                    VDPU381_HEVC_REF_POC_REG(5u)));
   CHECK(refs_value("ref 0 POC", &Table, VDPU381_HEVC_REF_POC_REG(0u)) == 0u,
         "empty slot 0 POC is not 0");

   /* 有效位按槽 1、3、4、5 置：1 → bit1、3 → bit3、4、5 在下一组。 */
   CHECK(refs_value("reg099", &Table, VDPU381_REG_HEVC_REF_VALID) == 0x30Au,
         "reg099 0x%x", refs_value("reg099", &Table,
                                   VDPU381_REG_HEVC_REF_VALID));

   /* 错误参考取表面 20（槽 1）；槽 0、2、3、4 与槽 6～15 都换成它。 */
   CHECK(refs_value("reg132", &Table, VDPU381_REG_ERROR_REF_BASE) ==
         Surfaces[20].LumaGpu, "error ref luma 0x%x",
         refs_value("reg132", &Table, VDPU381_REG_ERROR_REF_BASE));
   for (i = 0u; i < 16u; i++) {
      uint32_t Index = 20u;

      if (i == 5u)
         Index = 23u;
      check_ref_addr(&Table, i, Surfaces[Index].LumaGpu,
                     Surfaces[Index].ColmvGpu);
   }

   /* 有可用参考：reg021 的 error_intra_mode 为 0，POC 高位全 0。 */
   CHECK(refs_value("reg021", &Table, VDPU381_REG_ERROR_CTRL) == 0x00000004u,
         "reg021 0x%x", refs_value("reg021", &Table, VDPU381_REG_ERROR_CTRL));
   for (i = 0u; i < 5u; i++)
      CHECK(refs_value("POC high", &Table,
                       VDPU381_REG_REF_POC_HIGH + 4u * i) == 0u,
            "POC high reg %u is not 0", i);

   CHECK(Refs.MissingRefs == 0x18u, "missing refs 0x%x", Refs.MissingRefs);
   CHECK(Refs.ValidRefs == 0x30Au, "valid refs 0x%x", Refs.ValidRefs);
   CHECK(Refs.ErrorRef == 20u, "error ref %u", Refs.ErrorRef);
   CHECK(Refs.ErrorIsCurrent == 0u, "error ref is current");
   CHECK(Refs.ErrorIntraMode == 0u, "error intra mode %u",
         Refs.ErrorIntraMode);
}

/*
 * 参考表面的布局与当前表面不同：按缺失处理，记进 MissingRefs，换成错误参考。
 * 取值用真实向量的段头（vcodec_hevc_vectors_data.h）：hevc-main-320x240 的行距
 * 768、对齐高度 256、8 位作当前表面；hevc-main-1280x720 的行距 1280 与对齐
 * 高度 768、hevc-main10-320x240 的 10 位作三个布局不同的参考。
 */
static void
test_refs_layout (void)
{
   DXVA_PicParams_HEVC  Pic;
   VCODEC_HEVC_SURFACE  Surfaces[VCODEC_HEVC_SURFACE_COUNT];
   RKG_VID_SUB_PRIV     Table;
   VCODEC_HEVC_REFS     Refs;
   VCODEC_HEVC_ERROR    E;
   uint32_t             i;

   refs_pic_init(&Pic, 10u, 100);
   refs_surfaces_init(Surfaces);
   for (i = 0u; i < VCODEC_HEVC_SURFACE_COUNT; i++) {
      Surfaces[i].Stride = 768u;
      Surfaces[i].HeightAligned = 256u;
      Surfaces[i].BitDepth = 8u;
   }
   Surfaces[20].Stride = 1280u;      /* 槽 1：行距不同 */
   Surfaces[21].HeightAligned = 768u; /* 槽 2：对齐高度不同 */
   Surfaces[22].BitDepth = 10u;      /* 槽 3：位深不同 */
   refs_set(&Pic, 1, 20u, 99);
   refs_set(&Pic, 2, 21u, 98);
   refs_set(&Pic, 3, 22u, 101);
   refs_set(&Pic, 4, 23u, 90);       /* 唯一可用的参考，离当前帧 10 */

   vcodec_wtab_init(&Table, VCODEC_WTAB_FMT_HEVC);
   memset(&E, 0xFF, sizeof(E));
   CHECK(vcodec_hevc_refs_write(&Pic, Surfaces, NULL, &Table, &Refs, &E) ==
         VCODEC_HEVC_OK, "layout: code %u field %s value %u", E.Code,
         E.Field != NULL ? E.Field : "(null)", E.Value);

   CHECK(Refs.MissingRefs == 0x0Eu, "layout: missing refs 0x%x",
         Refs.MissingRefs);
   CHECK(Refs.ErrorRef == 23u, "layout: error ref %u", Refs.ErrorRef);
   CHECK(Refs.ErrorIntraMode == 0u, "layout: error intra mode %u",
         Refs.ErrorIntraMode);
   /* 有 bPicEntry 的槽 1～4 正常置有效位：1、2、3 → bit1～3，4 → bit8。 */
   CHECK(Refs.ValidRefs == 0x10Eu, "layout: valid refs 0x%x", Refs.ValidRefs);
   for (i = 0u; i < 16u; i++)
      check_ref_addr(&Table, i, Surfaces[23].LumaGpu, Surfaces[23].ColmvGpu);
   CHECK(refs_value("ref 3 POC", &Table, VDPU381_HEVC_REF_POC_REG(3u)) == 101u,
         "layout: ref 3 POC %u",
         refs_value("ref 3 POC", &Table, VDPU381_HEVC_REF_POC_REG(3u)));

   /* 三个参考的布局都与当前表面不同：没有可用参考，错误参考取当前帧。 */
   Surfaces[23].Stride = 1280u;
   vcodec_wtab_init(&Table, VCODEC_WTAB_FMT_HEVC);
   CHECK(vcodec_hevc_refs_write(&Pic, Surfaces, NULL, &Table, &Refs, &E) ==
         VCODEC_HEVC_OK, "layout all: code %u", E.Code);
   CHECK(Refs.MissingRefs == 0x1Eu && Refs.ErrorRef == 10u &&
         Refs.ErrorIntraMode == 1u,
         "layout all: missing 0x%x error %u intra %u", Refs.MissingRefs,
         Refs.ErrorRef, Refs.ErrorIntraMode);
}

/* 没有可用参考：错误参考取当前帧，换成它的槽 POC 高位写 3。 */
static void
test_refs_current (void)
{
   DXVA_PicParams_HEVC  Pic;
   VCODEC_HEVC_SURFACE  Surfaces[VCODEC_HEVC_SURFACE_COUNT];
   RKG_VID_SUB_PRIV     Table;
   VCODEC_HEVC_REFS     Refs;
   VCODEC_HEVC_ERROR    E;
   uint32_t             i;

   refs_pic_init(&Pic, 30u, 50);
   refs_surfaces_init(Surfaces);
   Surfaces[31].LumaGpu = 0u;        /* 槽 0：表面缺失 */
   Surfaces[32].ColmvValid = 0u;     /* 槽 2：colmv 无效 */
   refs_set(&Pic, 0, 31u, 10);
   refs_set(&Pic, 2, 32u, 15);

   vcodec_wtab_init(&Table, VCODEC_WTAB_FMT_HEVC);
   memset(&E, 0xFF, sizeof(E));
   CHECK(vcodec_hevc_refs_write(&Pic, Surfaces, NULL, &Table, &Refs, &E) ==
         VCODEC_HEVC_OK, "current: code %u field %s value %u", E.Code,
         E.Field != NULL ? E.Field : "(null)", E.Value);

   CHECK(refs_value("reg132", &Table, VDPU381_REG_ERROR_REF_BASE) ==
         Surfaces[30].LumaGpu, "error ref luma 0x%x",
         refs_value("reg132", &Table, VDPU381_REG_ERROR_REF_BASE));
   for (i = 0u; i < 16u; i++)
      check_ref_addr(&Table, i, Surfaces[30].LumaGpu, Surfaces[30].ColmvGpu);

   /* 十五个槽都换成当前帧：POC 高位每格 3，reg202～204 为 0。 */
   CHECK(refs_value("reg200", &Table, VDPU381_REG_REF_POC_HIGH) ==
         0x33333333u, "reg200 0x%x",
         refs_value("reg200", &Table, VDPU381_REG_REF_POC_HIGH));
   CHECK(refs_value("reg201", &Table, VDPU381_REG_REF_POC_HIGH + 4u) ==
         0x03333333u, "reg201 0x%x",
         refs_value("reg201", &Table, VDPU381_REG_REF_POC_HIGH + 4u));
   for (i = 2u; i < 5u; i++)
      CHECK(refs_value("POC high", &Table,
                       VDPU381_REG_REF_POC_HIGH + 4u * i) == 0u,
            "POC high reg %u is not 0", i);

   /* 空槽的 POC 为 0，缺失槽保留自己的 POC。 */
   CHECK(refs_value("ref 0 POC", &Table, VDPU381_HEVC_REF_POC_REG(0u)) == 10u,
         "ref 0 POC %u", refs_value("ref 0 POC", &Table,
                                    VDPU381_HEVC_REF_POC_REG(0u)));
   CHECK(refs_value("ref 2 POC", &Table, VDPU381_HEVC_REF_POC_REG(2u)) == 15u,
         "ref 2 POC %u", refs_value("ref 2 POC", &Table,
                                    VDPU381_HEVC_REF_POC_REG(2u)));

   CHECK(refs_value("reg099", &Table, VDPU381_REG_HEVC_REF_VALID) == 0x5u,
         "reg099 0x%x", refs_value("reg099", &Table,
                                   VDPU381_REG_HEVC_REF_VALID));
   CHECK(refs_value("reg021", &Table, VDPU381_REG_ERROR_CTRL) == 0x00000006u,
         "reg021 0x%x", refs_value("reg021", &Table, VDPU381_REG_ERROR_CTRL));

   CHECK(Refs.MissingRefs == 0x5u, "missing refs 0x%x", Refs.MissingRefs);
   CHECK(Refs.ValidRefs == 0x5u, "valid refs 0x%x", Refs.ValidRefs);
   CHECK(Refs.ErrorRef == 30u, "error ref %u", Refs.ErrorRef);
   CHECK(Refs.ErrorIsCurrent == 1u, "error ref is not current");
   CHECK(Refs.ErrorIntraMode == 1u, "error intra mode %u",
         Refs.ErrorIntraMode);
}

/*
 * 没有可用参考、给了灰色表面：reg132 与十六个槽的地址都是灰色表面，POC 高位
 * 不写 3（错误参考不是当前帧），reg021 的 error_intra_mode 为 0。有可用参考时
 * 给了灰色表面也仍取最接近 POC 的那一个（改前的选法）。
 */
static void
test_refs_gray (void)
{
   DXVA_PicParams_HEVC  Pic;
   VCODEC_HEVC_SURFACE  Surfaces[VCODEC_HEVC_SURFACE_COUNT];
   VCODEC_HEVC_SURFACE  Gray;
   RKG_VID_SUB_PRIV     Table;
   VCODEC_HEVC_REFS     Refs;
   VCODEC_HEVC_ERROR    E;
   uint32_t             i;

   /* 灰色表面：解码器自有的一块，亮度与 colmv 地址非 0。 */
   memset(&Gray, 0, sizeof(Gray));
   Gray.LumaGpu = 0x50000000u;
   Gray.ColmvGpu = 0x51000000u;

   /* 与 test_refs_current 同底：槽 0 表面缺失、槽 2 colmv 无效，没有可用参考。 */
   refs_pic_init(&Pic, 30u, 50);
   refs_surfaces_init(Surfaces);
   Surfaces[31].LumaGpu = 0u;
   Surfaces[32].ColmvValid = 0u;
   refs_set(&Pic, 0, 31u, 10);
   refs_set(&Pic, 2, 32u, 15);

   vcodec_wtab_init(&Table, VCODEC_WTAB_FMT_HEVC);
   memset(&E, 0xFF, sizeof(E));
   CHECK(vcodec_hevc_refs_write(&Pic, Surfaces, &Gray, &Table, &Refs, &E) ==
         VCODEC_HEVC_OK, "gray: code %u field %s value %u", E.Code,
         E.Field != NULL ? E.Field : "(null)", E.Value);

   CHECK(Refs.ErrorGray == 1u, "gray: error gray %u", Refs.ErrorGray);
   CHECK(Refs.ErrorIsCurrent == 0u, "gray: error is current");
   CHECK(Refs.ErrorIntraMode == 0u, "gray: error intra mode %u",
         Refs.ErrorIntraMode);
   CHECK(refs_value("reg132", &Table, VDPU381_REG_ERROR_REF_BASE) ==
         Gray.LumaGpu, "gray: error ref luma 0x%x",
         refs_value("reg132", &Table, VDPU381_REG_ERROR_REF_BASE));
   for (i = 0u; i < 16u; i++)
      check_ref_addr(&Table, i, Gray.LumaGpu, Gray.ColmvGpu);

   /* POC 高位：错误参考不是当前帧，没有一格写 3，reg204 也写 0。 */
   for (i = 0u; i < 5u; i++)
      CHECK(refs_value("POC high", &Table,
                       VDPU381_REG_REF_POC_HIGH + 4u * i) == 0u,
            "gray: POC high reg %u is not 0", i);

   /* error_intra_mode 为 0：reg021 只剩去块位，值为 0x4。 */
   CHECK(refs_value("reg021", &Table, VDPU381_REG_ERROR_CTRL) == 0x00000004u,
         "gray: reg021 0x%x",
         refs_value("reg021", &Table, VDPU381_REG_ERROR_CTRL));

   /* 有可用参考时给了灰色表面：仍取最接近 POC 的参考，不看灰色表面。 */
   Surfaces[31].LumaGpu = 0x10000000u + 31u * 0x1000u;
   refs_set(&Pic, 1, 31u, 45);
   vcodec_wtab_init(&Table, VCODEC_WTAB_FMT_HEVC);
   CHECK(vcodec_hevc_refs_write(&Pic, Surfaces, &Gray, &Table, &Refs, &E) ==
         VCODEC_HEVC_OK, "gray nearest: code %u", E.Code);
   CHECK(Refs.ErrorGray == 0u && Refs.ErrorIsCurrent == 0u &&
         Refs.ErrorRef == 31u,
         "gray nearest: gray %u current %u ref %u", Refs.ErrorGray,
         Refs.ErrorIsCurrent, Refs.ErrorRef);
   CHECK(refs_value("reg132", &Table, VDPU381_REG_ERROR_REF_BASE) ==
         Surfaces[31].LumaGpu, "gray nearest: error ref luma 0x%x",
         refs_value("reg132", &Table, VDPU381_REG_ERROR_REF_BASE));
}

/* 负 POC、大的 POC 与距离相同的两项：距离按 64 位算，相同取靠前的一项。 */
static void
test_refs_poc_range (void)
{
   DXVA_PicParams_HEVC  Pic;
   VCODEC_HEVC_SURFACE  Surfaces[VCODEC_HEVC_SURFACE_COUNT];
   RKG_VID_SUB_PRIV     Table;
   VCODEC_HEVC_REFS     Refs;
   VCODEC_HEVC_ERROR    E;

   refs_surfaces_init(Surfaces);

   /* 负的 POC：当前 -100000，最近的是表面 51 的 -100003。 */
   refs_pic_init(&Pic, 50u, -100000);
   refs_set(&Pic, 0, 51u, -100003);
   refs_set(&Pic, 1, 52u, -100010);
   refs_set(&Pic, 2, 53u, 2147483647);
   vcodec_wtab_init(&Table, VCODEC_WTAB_FMT_HEVC);
   memset(&E, 0xFF, sizeof(E));
   CHECK(vcodec_hevc_refs_write(&Pic, Surfaces, NULL, &Table, &Refs, &E) ==
         VCODEC_HEVC_OK, "negative: code %u field %s value %u", E.Code,
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(refs_value("reg065", &Table, VDPU381_REG_CUR_TOP_POC) ==
         (uint32_t)(int32_t)-100000, "reg065 0x%x",
         refs_value("reg065", &Table, VDPU381_REG_CUR_TOP_POC));
   CHECK(refs_value("ref 0 POC", &Table, VDPU381_HEVC_REF_POC_REG(0u)) ==
         (uint32_t)(int32_t)-100003, "ref 0 POC 0x%x",
         refs_value("ref 0 POC", &Table, VDPU381_HEVC_REF_POC_REG(0u)));
   CHECK(refs_value("ref 1 POC", &Table, VDPU381_HEVC_REF_POC_REG(1u)) ==
         (uint32_t)(int32_t)-100010, "ref 1 POC 0x%x",
         refs_value("ref 1 POC", &Table, VDPU381_HEVC_REF_POC_REG(1u)));
   CHECK(refs_value("ref 2 POC", &Table, VDPU381_HEVC_REF_POC_REG(2u)) ==
         0x7FFFFFFFu, "ref 2 POC 0x%x",
         refs_value("ref 2 POC", &Table, VDPU381_HEVC_REF_POC_REG(2u)));
   CHECK(Refs.ErrorRef == 51u, "negative: error ref %u", Refs.ErrorRef);

   /* 大的 POC：当前 0x7FFFFFFF，最近的是 0x7FFFFFF8；0x80000000 差得最远。 */
   refs_pic_init(&Pic, 60u, 2147483647);
   refs_set(&Pic, 0, 61u, -2147483647 - 1);
   refs_set(&Pic, 1, 62u, 2147483640);
   memset(&Table, 0, sizeof(Table));
   vcodec_wtab_init(&Table, VCODEC_WTAB_FMT_HEVC);
   memset(&E, 0xFF, sizeof(E));
   CHECK(vcodec_hevc_refs_write(&Pic, Surfaces, NULL, &Table, &Refs, &E) ==
         VCODEC_HEVC_OK, "large: code %u field %s value %u", E.Code,
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(refs_value("ref 0 POC", &Table, VDPU381_HEVC_REF_POC_REG(0u)) ==
         0x80000000u, "large ref 0 POC 0x%x",
         refs_value("ref 0 POC", &Table, VDPU381_HEVC_REF_POC_REG(0u)));
   CHECK(refs_value("ref 1 POC", &Table, VDPU381_HEVC_REF_POC_REG(1u)) ==
         0x7FFFFFF8u, "large ref 1 POC 0x%x",
         refs_value("ref 1 POC", &Table, VDPU381_HEVC_REF_POC_REG(1u)));
   CHECK(Refs.ErrorRef == 62u, "large: error ref %u", Refs.ErrorRef);

   /* 距离相同：-5 与 +5 都离 0 五步，取列表里靠前的表面 71。 */
   refs_pic_init(&Pic, 70u, 0);
   refs_set(&Pic, 0, 71u, -5);
   refs_set(&Pic, 1, 72u, 5);
   memset(&Table, 0, sizeof(Table));
   vcodec_wtab_init(&Table, VCODEC_WTAB_FMT_HEVC);
   CHECK(vcodec_hevc_refs_write(&Pic, Surfaces, NULL, &Table, &Refs, NULL) ==
         VCODEC_HEVC_OK, "tie: not written");
   CHECK(Refs.ErrorRef == 71u, "tie: error ref %u", Refs.ErrorRef);
}

/* 入参的拒绝：空指针、CurrPic 的两种无效写法与当前表面缺失、写表已满。 */
static void
test_refs_reject (void)
{
   DXVA_PicParams_HEVC  Pic;
   VCODEC_HEVC_SURFACE  Surfaces[VCODEC_HEVC_SURFACE_COUNT];
   RKG_VID_SUB_PRIV     Table;
   VCODEC_HEVC_REFS     Refs;
   VCODEC_HEVC_ERROR    E;
   uint32_t             i;

   refs_pic_init(&Pic, 0u, 0);
   refs_surfaces_init(Surfaces);
   vcodec_wtab_init(&Table, VCODEC_WTAB_FMT_HEVC);

#define CHECK_REFS_REJECT(name, pic, surfaces, table, code, field, value)      \
   do {                                                                        \
      memset(&E, 0xFF, sizeof(E));                                             \
      CHECK(vcodec_hevc_refs_write((pic), (surfaces), NULL, (table), &Refs, &E) ==   \
            (code), "%s: code %u", (name), E.Code);                            \
      CHECK(E.Field != NULL && strcmp(E.Field, (field)) == 0,                  \
            "%s: field %s, expected %s", (name),                               \
            E.Field != NULL ? E.Field : "(null)", (field));                    \
      CHECK(E.Value == (value), "%s: value %u, expected %u", (name), E.Value,  \
            (value));                                                          \
   } while (0)

   CHECK_REFS_REJECT("null pic", NULL, Surfaces, &Table,
                     VCODEC_HEVC_REJ_PIC_NULL, "pic", 0u);
   CHECK_REFS_REJECT("null table", &Pic, Surfaces, NULL,
                     VCODEC_HEVC_REJ_TABLE_NULL, "refs.table", 0u);
   CHECK_REFS_REJECT("null surfaces", &Pic, NULL, &Table,
                     VCODEC_HEVC_REJ_SURFACE_NULL, "refs.surfaces", 0u);

   /* CurrPic 的 bPicEntry 全 1 是"未指定"。 */
   Pic.CurrPic.bPicEntry = 0xFFu;
   CHECK_REFS_REJECT("unspecified curr", &Pic, Surfaces, &Table,
                     VCODEC_HEVC_REJ_CUR_PIC, "CurrPic", 0xFFu);

   /* Index7Bits 为 0x7F 是"无效"。 */
   Pic.CurrPic.bPicEntry = 0x7Fu;
   CHECK_REFS_REJECT("invalid curr", &Pic, Surfaces, &Table,
                     VCODEC_HEVC_REJ_CUR_PIC, "CurrPic.Index7Bits", 0x7Fu);

   /* 当前图的表面没有分配。 */
   Pic.CurrPic.bPicEntry = 0x05u;
   Surfaces[5].LumaGpu = 0u;
   CHECK_REFS_REJECT("missing current surface", &Pic, Surfaces, &Table,
                     VCODEC_HEVC_REJ_CUR_PIC, "CurrPic.Index7Bits", 5u);
   Surfaces[5].LumaGpu = 0x10005000u;

   /* 写表放不下：条目数 383，本函数要追加 58 条，失败后条目数回到 383。 */
   for (i = 0u; i < 383u; i++)
      CHECK(vcodec_wtab_add(&Table, (uint16_t)(0x1000u + 4u * i), i, NULL) ==
            VCODEC_WTAB_OK, "prefill entry %u", i);
   CHECK(Table.Count == 383u, "prefilled entries %u", Table.Count);
   memset(&E, 0xFF, sizeof(E));
   CHECK(vcodec_hevc_refs_write(&Pic, Surfaces, NULL, &Table, &Refs, &E) ==
         VCODEC_HEVC_REJ_WTAB, "full table: code %u", E.Code);
   CHECK(E.Field != NULL && strcmp(E.Field, "header.count") == 0,
         "full table: field %s", E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == 384u, "full table: value %u", E.Value);
   /* 第 384 条（reg021）还装得下，第 385 条 reg065 追加失败。 */
   CHECK(E.Reg == VDPU381_REG_CUR_TOP_POC, "full table: reg 0x%X", E.Reg);
   CHECK(E.SubCode == VCODEC_WTAB_REJ_COUNT, "full table: subcode %u",
         E.SubCode);
   CHECK(Table.Count == 383u, "full table: entries %u", Table.Count);

#undef CHECK_REFS_REJECT
}

/*
 * 入口 vcodec_hevc_build 的用例。
 *
 * 期望值按 hevc/reference.md 第 9 节手算：320×240 的 IDR 与第一个 P 帧，CTB
 * 64，行距 320，对齐高度 240，码流 6 与 7 字节，私有表 0x10700000、行缓冲
 * 0x10800000、当前表面 0x10300000 与 colmv 0x10310000、参考表面 0x10400000 与
 * colmv 0x10410000，预留区取开发板实测的 [0x200000, 0x10200000)。两帧都不带
 * 缩放表：写表 163 条，地址条目 50 条。另有一帧带缩放表：164 条，地址 51 条。
 */
typedef struct BUILD_ENTRY {
   uint16_t     Reg;
   uint16_t     Flags;
   uint32_t     Value;
} BUILD_ENTRY;

#define BENV(reg, value) { (reg), 0u, (value) }
#define BEVA(reg, value) { (reg), RKG_VID_REG_F_IOVA, (value) }

#define BUILD_STREAM_GPU   0x10200000u
#define BUILD_CURR_LUMA    0x10300000u
#define BUILD_CURR_COLMV   0x10310000u
#define BUILD_REF_LUMA     0x10400000u
#define BUILD_REF_COLMV    0x10410000u
#define BUILD_PRIV_GPU     0x10700000u
#define BUILD_RCB_GPU      0x10800000u

static const BUILD_ENTRY build_idr_expected[] = {
   /* 公共段：reg008～032，内核自管的 0x028 与 0x02C 不出现。 */
   BENV(0x020, 0u), BENV(0x024, 0u), BENV(0x030, 0x83u),
   BENV(0x034, 0x01048201u), BENV(0x038, 0u), BENV(0x03C, 0u),
   BENV(0x040, 80u), BENV(0x044, 1u), BENV(0x048, 20u), BENV(0x04C, 20u),
   BENV(0x050, 4800u), BENV(0x054, 6u), BENV(0x058, 0u), BENV(0x05C, 0u),
   BENV(0x060, 0u), BENV(0x064, 0u), BENV(0x068, 0x800FFFEFu),
   BENV(0x06C, 0u), BENV(0x070, 0u), BENV(0x074, 0u), BENV(0x078, 0u),
   BENV(0x07C, 0u), BENV(0x080, 0xEFFFFFu),

   /* 参数段：当前 POC 为 0，十六个参考 POC、保留段与参考有效位为 0。 */
   BENV(0x100, 0u), BENV(0x104, 0u), BENV(0x108, 0u),
   BENV(0x10C, 0u), BENV(0x110, 0u), BENV(0x114, 0u), BENV(0x118, 0u),
   BENV(0x11C, 0u), BENV(0x120, 0u), BENV(0x124, 0u), BENV(0x128, 0u),
   BENV(0x12C, 0u), BENV(0x130, 0u), BENV(0x134, 0u), BENV(0x138, 0u),
   BENV(0x13C, 0u), BENV(0x140, 0u), BENV(0x144, 0u), BENV(0x148, 0u),
   BENV(0x14C, 0u), BENV(0x150, 0u), BENV(0x154, 0u), BENV(0x158, 0u),
   BENV(0x15C, 0u), BENV(0x160, 0u), BENV(0x164, 0u), BENV(0x168, 0u),
   BENV(0x16C, 0u), BENV(0x170, 0u), BENV(0x174, 0u), BENV(0x178, 0u),
   BENV(0x17C, 0u), BENV(0x180, 0u), BENV(0x184, 0u), BENV(0x188, 0u),
   BENV(0x18C, 0u), BENV(0x190, 0u), BENV(0x194, 0u), BENV(0x198, 0u),
   BENV(0x19C, 0xFFFFu), BENV(0x1A0, 0u), BENV(0x1A4, 0u), BENV(0x1A8, 0u),
   BENV(0x1AC, 0u), BENV(0x1B0, 0u), BENV(0x1B4, 0u), BENV(0x1B8, 0u),
   BENV(0x1BC, 0u), BENV(0x1C0, 0u),

   /* 地址段：码流、输出、colmv、十类行缓冲、私有表三段与参考槽。没有缩放表，
    * 不写 reg180。 */
   BEVA(0x200, BUILD_STREAM_GPU), BEVA(0x204, BUILD_STREAM_GPU),
   BEVA(0x208, BUILD_CURR_LUMA), BEVA(0x20C, BUILD_CURR_COLMV),
   BEVA(0x210, BUILD_CURR_LUMA),
   BEVA(0x214, BUILD_RCB_GPU + 0x1B80u), BEVA(0x218, BUILD_RCB_GPU + 0x2300u),
   BEVA(0x21C, BUILD_RCB_GPU + 0x44C0u), BEVA(0x220, BUILD_RCB_GPU + 0x2440u),
   BEVA(0x224, BUILD_RCB_GPU + 0x2800u), BEVA(0x228, BUILD_RCB_GPU + 0x45C0u),
   BEVA(0x22C, BUILD_RCB_GPU + 0x0000u), BEVA(0x230, BUILD_RCB_GPU + 0x2F80u),
   BEVA(0x234, BUILD_RCB_GPU + 0x3700u), BEVA(0x238, BUILD_RCB_GPU + 0x48C0u),
   BENV(0x23C, 0u), BENV(0x240, 0u), BENV(0x244, 0u), BENV(0x248, 0u),
   BENV(0x24C, 0u), BENV(0x250, 0u), BENV(0x254, 0u), BENV(0x258, 0u),
   BENV(0x25C, 0u), BENV(0x260, 0u), BENV(0x264, 0u), BENV(0x268, 0u),
   BENV(0x26C, 0u), BENV(0x270, 0u), BENV(0x274, 0u), BENV(0x278, 0u),
   BENV(0x27C, 0u), BENV(0x280, 0u),
   BEVA(0x284, BUILD_PRIV_GPU + 28672u), BENV(0x288, 0u),
   BEVA(0x28C, BUILD_PRIV_GPU + 36864u),
   BEVA(0x290, BUILD_CURR_LUMA), BEVA(0x294, BUILD_CURR_LUMA),
   BEVA(0x298, BUILD_CURR_LUMA), BEVA(0x29C, BUILD_CURR_LUMA),
   BEVA(0x2A0, BUILD_CURR_LUMA), BEVA(0x2A4, BUILD_CURR_LUMA),
   BEVA(0x2A8, BUILD_CURR_LUMA), BEVA(0x2AC, BUILD_CURR_LUMA),
   BEVA(0x2B0, BUILD_CURR_LUMA), BEVA(0x2B4, BUILD_CURR_LUMA),
   BEVA(0x2B8, BUILD_CURR_LUMA), BEVA(0x2BC, BUILD_CURR_LUMA),
   BEVA(0x2C0, BUILD_CURR_LUMA), BEVA(0x2C4, BUILD_CURR_LUMA),
   BEVA(0x2C8, BUILD_CURR_LUMA), BEVA(0x2CC, BUILD_CURR_LUMA),
   BEVA(0x2D4, BUILD_CURR_COLMV), BEVA(0x2D8, BUILD_CURR_COLMV),
   BEVA(0x2DC, BUILD_CURR_COLMV), BEVA(0x2E0, BUILD_CURR_COLMV),
   BEVA(0x2E4, BUILD_CURR_COLMV), BEVA(0x2E8, BUILD_CURR_COLMV),
   BEVA(0x2EC, BUILD_CURR_COLMV), BEVA(0x2F0, BUILD_CURR_COLMV),
   BEVA(0x2F4, BUILD_CURR_COLMV), BEVA(0x2F8, BUILD_CURR_COLMV),
   BEVA(0x2FC, BUILD_CURR_COLMV), BEVA(0x300, BUILD_CURR_COLMV),
   BEVA(0x304, BUILD_CURR_COLMV), BEVA(0x308, BUILD_CURR_COLMV),
   BEVA(0x30C, BUILD_CURR_COLMV), BEVA(0x310, BUILD_CURR_COLMV),
   BEVA(0x314, BUILD_PRIV_GPU),

   /* POC 高位：十五个参考格都换成当前帧，各写 3；当前图写 0。 */
   BENV(0x320, 0x33333333u), BENV(0x324, 0x03333333u), BENV(0x328, 0u),
   BENV(0x32C, 0u), BENV(0x330, 0u),

   /* 统计段：性能计数与 QoS，内核自管的 0x41C 与 0x424～0x430 不出现。 */
   BENV(0x400, 0x0Bu), BENV(0x404, 1u), BENV(0x408, 0u), BENV(0x40C, 0u),
   BENV(0x410, 0u), BENV(0x414, 0u), BENV(0x418, 0u), BENV(0x420, 0u),
   BENV(0x434, 0u), BENV(0x438, 0x311300FFu), BENV(0x43C, 0u),
   BENV(0x440, 0u), BENV(0x444, 0u), BENV(0x448, 0u), BENV(0x44C, 0u),
   BENV(0x450, 0u), BENV(0x454, 0u),
};

#undef BENV
#undef BEVA

typedef struct BUILD_FIXTURE {
   DXVA_PicParams_HEVC     Pic;
   DXVA_Qmatrix_HEVC       Qm;
   DXVA_Slice_HEVC_Short   Slices[4];
   uint8_t                 Stream[128];
   VCODEC_HEVC_SURFACE     Surfaces[VCODEC_HEVC_SURFACE_COUNT];
   uint8_t                 Priv[VCODEC_HEVC_PRIV_SIZE];
   VCODEC_HEVC_BUILD_IN    In;
} BUILD_FIXTURE;

/* 一帧的公共参数：320×240、CTB 64、8 位、无 tile 与缩放表。 */
static void
build_pic_base (DXVA_PicParams_HEVC *Pic)
{
   uint32_t i;

   memset(Pic, 0, sizeof(*Pic));
   Pic->PicWidthInMinCbsY = 40u;                     /* 40 × 8 = 320 */
   Pic->PicHeightInMinCbsY = 30u;                    /* 30 × 8 = 240 */
   Pic->chroma_format_idc = 1u;
   Pic->bit_depth_luma_minus8 = 0u;
   Pic->bit_depth_chroma_minus8 = 0u;
   Pic->log2_min_luma_coding_block_size_minus3 = 0u;
   Pic->log2_diff_max_min_luma_coding_block_size = 3u;   /* CTB 64 */
   Pic->log2_max_pic_order_cnt_lsb_minus4 = 0u;      /* POC 4 位 */
   Pic->CurrPic.Index7Bits = 0u;
   Pic->CurrPic.AssociatedFlag = 0u;
   Pic->IdrPicFlag = 1u;
   Pic->IrapPicFlag = 1u;
   Pic->IntraPicFlag = 1u;
   Pic->scaling_list_enabled_flag = 0u;
   Pic->tiles_enabled_flag = 0u;
   Pic->num_short_term_ref_pic_sets = 0u;
   Pic->num_long_term_ref_pics_sps = 0u;

   for (i = 0u; i < VCODEC_HEVC_REF_LIST_COUNT; i++)
      Pic->RefPicList[i].bPicEntry = 0xFFu;
   for (i = 0u; i < 8u; i++) {
      Pic->RefPicSetStCurrBefore[i] = 0xFFu;
      Pic->RefPicSetStCurrAfter[i] = 0xFFu;
      Pic->RefPicSetLtCurr[i] = 0xFFu;
   }
}

static void
qmatrix_all16 (DXVA_Qmatrix_HEVC *Qm)
{
   uint32_t i, j;

   memset(Qm, 0, sizeof(*Qm));
   for (i = 0u; i < 6u; i++) {
      for (j = 0u; j < 16u; j++)
         Qm->ucScalingLists0[i][j] = 16u;
      for (j = 0u; j < 64u; j++) {
         Qm->ucScalingLists1[i][j] = 16u;
         Qm->ucScalingLists2[i][j] = 16u;
      }
      Qm->ucScalingListDCCoefSizeID2[i] = 16u;
   }
   for (i = 0u; i < 2u; i++) {
      for (j = 0u; j < 64u; j++)
         Qm->ucScalingLists3[i][j] = 16u;
      Qm->ucScalingListDCCoefSizeID3[i] = 16u;
   }
}

/*
 * 320×240 的 IDR 与第一个 P 帧。IDR 的片段是 NAL 类型 19、first_slice 为 1、
 * pps_id 0、slice_type 2；P 帧是 NAL 类型 1、POC 1、用 SPS 的第 0 个短期集合。
 * 码流之外的字节先填 0xA5，入口应清零到补齐后的长度。表面 0 在 IDR 是当前帧，
 * 在 P 帧是参考；P 帧的当前表面是 1。
 */
static void
build_fixture (BUILD_FIXTURE *F, uint32_t Idr)
{
   VCODEC_HEVC_ERROR E;

   memset(F, 0, sizeof(*F));
   build_pic_base(&F->Pic);

   memset(F->Stream, 0xA5, sizeof(F->Stream));
   F->Stream[0] = 0x00u;
   F->Stream[1] = 0x00u;
   F->Stream[2] = 0x01u;

   F->Slices[0].BSNALunitDataLocation = 0u;
   F->Slices[0].wBadSliceChopping = 0u;

   if (Idr != 0u) {
      F->Stream[3] = 0x26u;                          /* NAL 类型 19 */
      F->Stream[4] = 0x01u;
      F->Stream[5] = 0xECu;
      F->Slices[0].SliceBytesInBuffer = 6u;
      F->In.StreamLength = 6u;
      F->Surfaces[0].LumaGpu = BUILD_CURR_LUMA;
      F->Surfaces[0].ColmvGpu = BUILD_CURR_COLMV;
   } else {
      F->Pic.IdrPicFlag = 0u;
      F->Pic.IrapPicFlag = 0u;
      F->Pic.IntraPicFlag = 0u;
      F->Pic.CurrPic.Index7Bits = 1u;
      F->Pic.CurrPicOrderCntVal = 1;
      F->Pic.num_short_term_ref_pic_sets = 1u;
      F->Pic.wNumBitsForShortTermRPSInSlice = 0u;    /* 只有集合下标，无位数 */
      F->Pic.RefPicList[0].bPicEntry = 0x00u;
      F->Pic.PicOrderCntValList[0] = 0;
      F->Pic.RefPicSetStCurrBefore[0] = 0u;

      F->Stream[3] = 0x02u;                          /* NAL 类型 1 */
      F->Stream[4] = 0x01u;
      F->Stream[5] = 0xD0u;
      F->Stream[6] = 0xC0u;
      F->Slices[0].SliceBytesInBuffer = 7u;
      F->In.StreamLength = 7u;

      F->Surfaces[0].LumaGpu = BUILD_REF_LUMA;
      F->Surfaces[0].ColmvGpu = BUILD_REF_COLMV;
      F->Surfaces[0].ColmvValid = 1u;
      F->Surfaces[1].LumaGpu = BUILD_CURR_LUMA;
      F->Surfaces[1].ColmvGpu = BUILD_CURR_COLMV;
   }

   F->Surfaces[0].Stride = 320u;
   F->Surfaces[0].HeightAligned = 240u;
   F->Surfaces[0].BitDepth = VCODEC_HEVC_BIT_DEPTH_8;
   F->Surfaces[1].Stride = 320u;
   F->Surfaces[1].HeightAligned = 240u;
   F->Surfaces[1].BitDepth = VCODEC_HEVC_BIT_DEPTH_8;

   memset(&E, 0, sizeof(E));
   CHECK(vcodec_hevc_priv_init(F->Priv, sizeof(F->Priv), &E) ==
         VCODEC_HEVC_OK, "fixture: priv init rejected (%s)",
         vcodec_hevc_reason_name(E.Code));

   F->In.Pic = &F->Pic;
   F->In.Qm = NULL;
   F->In.Slices = F->Slices;
   F->In.SliceCount = 1u;
   F->In.StreamGpu = BUILD_STREAM_GPU;
   F->In.StreamCpu = F->Stream;
   F->In.StreamCapacity = (uint32_t)sizeof(F->Stream);
   F->In.Surfaces = F->Surfaces;
   F->In.OutputStride = 320u;
   F->In.OutputHeight = 240u;
   F->In.PrivGpu = BUILD_PRIV_GPU;
   F->In.PrivCpu = F->Priv;
   F->In.RcbGpu = BUILD_RCB_GPU;
   F->In.ResvStart = 0x200000u;
   F->In.ResvSize = 0x10000000u;                     /* [0x200000, 0x10200000) */
}

/* 换一套输出布局：入口要求当前表面与参考表面的行距、对齐高度与输出相同，
 * 因此表面 0、1 一起改。 */
static void
build_set_output (BUILD_FIXTURE *F, uint32_t Stride, uint32_t HeightAligned)
{
   uint32_t i;

   F->In.OutputStride = Stride;
   F->In.OutputHeight = HeightAligned;
   for (i = 0u; i < 2u; i++) {
      F->Surfaces[i].Stride = Stride;
      F->Surfaces[i].HeightAligned = HeightAligned;
   }
}

static void
expect_reject (const char *Name, const VCODEC_HEVC_BUILD_IN *In,
               RKG_VID_SUB_PRIV *Priv, uint32_t Code, const char *Field,
               uint32_t Value)
{
   static RKG_VID_SUB_PRIV table;
   VCODEC_HEVC_ERROR         E;
   uint32_t                  Got;

   memset(&E, 0, sizeof(E));
   if (Priv == NULL)
      Priv = &table;
   memset(Priv, 0xA5, sizeof(*Priv));
   Got = vcodec_hevc_build(In, Priv, NULL, &E);
   CHECK(Got == Code, "%s: code %u (%s), expected %u (%s)", Name, Got,
         vcodec_hevc_reason_name(Got), Code, vcodec_hevc_reason_name(Code));
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)",
         Field != NULL ? Field : "(null)");
   CHECK(E.Value == Value, "%s: value %u, expected %u", Name, E.Value, Value);
}

static void
check_entries (const char *Name, const RKG_VID_SUB_PRIV *Table,
               const BUILD_ENTRY *Exp, uint32_t Count)
{
   uint32_t i;
   uint32_t AddrCount = 0u;
   uint32_t ExpAddr = 0u;

   CHECK(Table->Magic == RKG_VID_SUB_PRIV_MAGIC, "%s: magic 0x%08X", Name,
         Table->Magic);
   CHECK(Table->Version == RKG_VID_SUB_PRIV_VERSION, "%s: version %u", Name,
         Table->Version);
   CHECK(Table->Unit == RKG_VID_SUB_UNIT_VDPU381, "%s: unit %u", Name,
         Table->Unit);
   CHECK(Table->Format == VCODEC_WTAB_FMT_HEVC, "%s: format %u", Name,
         Table->Format);
   CHECK(Table->Flags == 0u, "%s: flags %u", Name, Table->Flags);
   CHECK(Table->Count == Count, "%s: count %u, expected %u", Name, Table->Count,
         Count);

   for (i = 0u; i < Count; i++) {
      CHECK(Table->Entry[i].Reg == Exp[i].Reg,
            "%s: entry %u reg 0x%03X, expected 0x%03X", Name, i,
            Table->Entry[i].Reg, Exp[i].Reg);
      CHECK(Table->Entry[i].Flags == Exp[i].Flags,
            "%s: entry %u reg 0x%03X flags 0x%04X, expected 0x%04X", Name, i,
            Table->Entry[i].Reg, Table->Entry[i].Flags, Exp[i].Flags);
      CHECK(Table->Entry[i].Value == Exp[i].Value,
            "%s: entry %u reg 0x%03X value 0x%08X, expected 0x%08X", Name, i,
            Table->Entry[i].Reg, Table->Entry[i].Value, Exp[i].Value);
      if ((Table->Entry[i].Flags & RKG_VID_REG_F_IOVA) != 0u)
         AddrCount++;
      if ((Exp[i].Flags & RKG_VID_REG_F_IOVA) != 0u)
         ExpAddr++;
      if (i != 0u)
         CHECK(Table->Entry[i].Reg > Table->Entry[i - 1u].Reg,
               "%s: entry %u reg 0x%03X not ascending", Name, i,
               Table->Entry[i].Reg);
   }

   CHECK(AddrCount == ExpAddr, "%s: address entries %u, expected %u", Name,
         AddrCount, ExpAddr);
}

static const RKG_VID_REG_ENTRY *
build_find (const RKG_VID_SUB_PRIV *Table, uint16_t Reg)
{
   uint32_t i;

   for (i = 0u; i < Table->Count; i++) {
      if (Table->Entry[i].Reg == Reg)
         return &Table->Entry[i];
   }
   return NULL;
}

/* 把期望表里的一条改成另一组值。P 帧的期望表从 IDR 的表复制后改这几条。 */
static void
set_expected (BUILD_ENTRY *Exp, uint32_t Count, uint16_t Reg, uint16_t Flags,
              uint32_t Value)
{
   uint32_t i;

   for (i = 0u; i < Count; i++) {
      if (Exp[i].Reg == Reg) {
         Exp[i].Flags = Flags;
         Exp[i].Value = Value;
         return;
      }
   }
   CHECK(0, "expected entry 0x%03X not found", Reg);
}

static void
test_build_idr (void)
{
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;
   VCODEC_HEVC_BUILD_OUT   O;
   uint32_t                Count = (uint32_t)(sizeof(build_idr_expected) /
                                              sizeof(build_idr_expected[0]));
   uint32_t                i;
   uint32_t                Common = 0u, Param = 0u, Addr = 0u, Poc = 0u;
   uint32_t                Stat = 0u;

   CHECK(Count == 163u, "expected table size %u", Count);

   build_fixture(&F, 1u);
   memset(&O, 0, sizeof(O));
   CHECK(vcodec_hevc_build(&F.In, &table, &O, NULL) == VCODEC_HEVC_OK,
         "idr: build rejected");
   check_entries("idr", &table, build_idr_expected, Count);

   CHECK(O.PpsId == 0u, "idr: pps id %u", O.PpsId);
   CHECK(O.StWritten == VCODEC_HEVC_RPS_NO_INDEX, "idr: st %u", O.StWritten);
   CHECK(O.LtWritten == 0u, "idr: lt %u", O.LtWritten);
   CHECK(O.RefRpsIdx == VCODEC_HEVC_RPS_NO_INDEX, "idr: ref rps %u",
         O.RefRpsIdx);
   CHECK(O.MissingRefs == 0u, "idr: missing refs 0x%X", O.MissingRefs);
   CHECK(O.SliceCount == 1u, "idr: slices %u", O.SliceCount);

   /* 补齐的字节清 0，补齐之后不动。 */
   for (i = 6u; i < 80u; i++)
      CHECK(F.Stream[i] == 0u, "idr: stream[%u] 0x%02X not zeroed", i,
            F.Stream[i]);
   for (i = 80u; i < sizeof(F.Stream); i++)
      CHECK(F.Stream[i] == 0xA5u, "idr: padding ran past reg016 at %u", i);

   for (i = 0u; i < table.Count; i++) {
      uint32_t Reg = table.Entry[i].Reg;

      if (Reg >= VDPU381_SEG_COMMON_BASE && Reg <= VDPU381_SEG_COMMON_END)
         Common++;
      else if (Reg >= VDPU381_SEG_PARAM_BASE && Reg <= VDPU381_SEG_PARAM_END)
         Param++;
      else if (Reg >= VDPU381_SEG_ADDR_BASE && Reg <= VDPU381_SEG_ADDR_END)
         Addr++;
      else if (Reg >= VDPU381_SEG_POC_HIGH_BASE &&
               Reg <= VDPU381_SEG_POC_HIGH_END)
         Poc++;
      else if (Reg >= VDPU381_SEG_STAT_BASE && Reg <= VDPU381_SEG_STAT_END)
         Stat++;
   }
   CHECK(Common == 23u, "idr: common %u", Common);
   CHECK(Param == 49u, "idr: param %u", Param);
   CHECK(Addr == 69u, "idr: addr %u", Addr);
   CHECK(Poc == 5u, "idr: poc high %u", Poc);
   CHECK(Stat == 17u, "idr: stat %u", Stat);

   /* 内核自管的偏移不出现，缩放表关闭时不写 reg180。 */
   CHECK(build_find(&table, 0x028u) == NULL, "idr: reg028 present");
   CHECK(build_find(&table, 0x02Cu) == NULL, "idr: reg02C present");
   CHECK(build_find(&table, 0x380u) == NULL, "idr: reg380 present");
   CHECK(build_find(&table, 0x41Cu) == NULL, "idr: reg41C present");
   CHECK(build_find(&table, 0x424u) == NULL, "idr: reg424 present");
   CHECK(build_find(&table, 0x430u) == NULL, "idr: reg430 present");
   CHECK(build_find(&table, 0x2D0u) == NULL, "idr: reg180 present");

   /* 补偿后的码流长度 = align(6, 16) + 64。 */
   E = build_find(&table, 0x040u);
   CHECK(E != NULL && E->Value == 80u, "idr: reg016 %u",
         E != NULL ? E->Value : 0u);
}

static void
test_build_p (void)
{
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   static BUILD_ENTRY     expected[sizeof(build_idr_expected) /
                                    sizeof(build_idr_expected[0])];
   const RKG_VID_REG_ENTRY *E;
   VCODEC_HEVC_BUILD_OUT   O;
   VCODEC_HEVC_ERROR       Err;
   uint32_t                Count = (uint32_t)(sizeof(expected) /
                                              sizeof(expected[0]));
   uint32_t                i;

   build_fixture(&F, 0u);
   memcpy(expected, build_idr_expected, sizeof(expected));
   set_expected(expected, Count, 0x034u, 0u, 0x00048201u);
   set_expected(expected, Count, 0x054u, 0u, 0x4u);
   set_expected(expected, Count, 0x104u, 0u, 1u);
   set_expected(expected, Count, 0x18Cu, 0u, 1u);
   for (i = 0u; i < 16u; i++)
      set_expected(expected, Count, (uint16_t)(0x290u + 4u * i),
                   RKG_VID_REG_F_IOVA, BUILD_REF_LUMA);
   for (i = 0u; i < 16u; i++)
      set_expected(expected, Count, (uint16_t)(0x2D4u + 4u * i),
                   RKG_VID_REG_F_IOVA, BUILD_REF_COLMV);
   set_expected(expected, Count, 0x210u, RKG_VID_REG_F_IOVA, BUILD_REF_LUMA);
   for (i = 0u; i < 5u; i++)
      set_expected(expected, Count, (uint16_t)(0x320u + 4u * i), 0u, 0u);

   memset(&O, 0, sizeof(O));
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_hevc_build(&F.In, &table, &O, &Err) == VCODEC_HEVC_OK,
         "p: build rejected with %s (field %s, value %u)",
         vcodec_hevc_reason_name(Err.Code),
         Err.Field != NULL ? Err.Field : "(null)", Err.Value);
   check_entries("p", &table, expected, Count);

   CHECK(O.PpsId == 0u, "p: pps id %u", O.PpsId);
   CHECK(O.StWritten == 0u, "p: st %u", O.StWritten);
   CHECK(O.LtWritten == 0u, "p: lt %u", O.LtWritten);
   CHECK(O.RefRpsIdx == VCODEC_HEVC_RPS_NO_INDEX, "p: ref rps %u",
         O.RefRpsIdx);
   CHECK(O.MissingRefs == 0u, "p: missing refs 0x%X", O.MissingRefs);
   CHECK(O.SliceCount == 1u, "p: slices %u", O.SliceCount);

   /* 参考地址都不为 0，当前表面与参考表面各是各的。 */
   E = build_find(&table, 0x208u);
   CHECK(E != NULL && E->Value == BUILD_CURR_LUMA, "p: current luma 0x%08X",
         E != NULL ? E->Value : 0u);
   for (i = 0u; i < 16u; i++) {
      E = build_find(&table, (uint16_t)(0x290u + 4u * i));
      CHECK(E != NULL && E->Value == BUILD_REF_LUMA, "p: ref%u luma 0x%08X",
            i, E != NULL ? E->Value : 0u);
   }

   /* 参考表面的行距（336）与当前表面（320）不同：按缺失处理，出参的
    * MissingRefs 置 bit 0，错误参考退到当前帧。 */
   build_fixture(&F, 0u);
   F.Surfaces[0].Stride = 336u;
   memset(&O, 0, sizeof(O));
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_hevc_build(&F.In, &table, &O, &Err) == VCODEC_HEVC_OK,
         "p ref layout: build rejected with %s (field %s, value %u)",
         vcodec_hevc_reason_name(Err.Code),
         Err.Field != NULL ? Err.Field : "(null)", Err.Value);
   CHECK(O.MissingRefs == 0x1u, "p ref layout: missing refs 0x%X",
         O.MissingRefs);
   E = build_find(&table, 0x210u);
   CHECK(E != NULL && E->Value == BUILD_CURR_LUMA,
         "p ref layout: error ref luma 0x%08X", E != NULL ? E->Value : 0u);
}

/* 打开缩放表：多写 reg180，reg012 的 scanlist_addr_valid_en 置 1，写表 164
 * 条、地址 51 条，其余各条与 P 帧相同。 */
static void
test_build_scaling (void)
{
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   static BUILD_ENTRY     expected[sizeof(build_idr_expected) /
                                    sizeof(build_idr_expected[0]) + 1u];
   static BUILD_ENTRY     base[sizeof(build_idr_expected) /
                                 sizeof(build_idr_expected[0])];
   const RKG_VID_REG_ENTRY *E;
   uint32_t                BaseCount = (uint32_t)(sizeof(base) / sizeof(base[0]));
   uint32_t                Count = 0u;
   uint32_t                i;

   build_fixture(&F, 0u);
   F.Pic.scaling_list_enabled_flag = 1u;
   qmatrix_all16(&F.Qm);
   F.In.Qm = &F.Qm;

   memcpy(base, build_idr_expected, sizeof(base));
   set_expected(base, BaseCount, 0x030u, 0u, 0x183u);
   set_expected(base, BaseCount, 0x034u, 0u, 0x00048201u);
   set_expected(base, BaseCount, 0x054u, 0u, 0x4u);
   set_expected(base, BaseCount, 0x104u, 0u, 1u);
   set_expected(base, BaseCount, 0x18Cu, 0u, 1u);
   for (i = 0u; i < 16u; i++) {
      set_expected(base, BaseCount, (uint16_t)(0x290u + 4u * i),
                   RKG_VID_REG_F_IOVA, BUILD_REF_LUMA);
      set_expected(base, BaseCount, (uint16_t)(0x2D4u + 4u * i),
                   RKG_VID_REG_F_IOVA, BUILD_REF_COLMV);
   }
   set_expected(base, BaseCount, 0x210u, RKG_VID_REG_F_IOVA, BUILD_REF_LUMA);
   for (i = 0u; i < 5u; i++)
      set_expected(base, BaseCount, (uint16_t)(0x320u + 4u * i), 0u, 0u);

   /* 在 reg180 的位置插入缩放表地址，其余按序复制。 */
   for (i = 0u; i < BaseCount; i++) {
      if (base[i].Reg == 0x2D4u) {
         expected[Count].Reg = 0x2D0u;
         expected[Count].Flags = RKG_VID_REG_F_IOVA;
         expected[Count].Value = BUILD_PRIV_GPU + 40960u;
         Count++;
      }
      expected[Count++] = base[i];
   }

   CHECK(vcodec_hevc_build(&F.In, &table, NULL, NULL) == VCODEC_HEVC_OK,
         "scaling: build rejected");
   check_entries("scaling", &table, expected, Count);
   CHECK(table.Count == 164u, "scaling: count %u", table.Count);

   E = build_find(&table, 0x030u);
   CHECK(E != NULL && E->Value == 0x183u, "scaling: reg012 0x%08X",
         E != NULL ? E->Value : 0u);
   E = build_find(&table, 0x2D0u);
   CHECK(E != NULL && E->Value == BUILD_PRIV_GPU + 40960u,
         "scaling: reg180 0x%08X", E != NULL ? E->Value : 0u);
}

/* 入口的拒绝路径与码流的四种覆盖错误。 */
static void
test_build_reject (void)
{
   static BUILD_FIXTURE F;

   /* 输入、图像参数、私有表、表面表、片表与码流指针。 */
   build_fixture(&F, 1u);
   expect_reject("in null", NULL, NULL, VCODEC_HEVC_REJ_INPUT_NULL, "in", 0u);

   build_fixture(&F, 1u);
   F.In.Pic = NULL;
   expect_reject("pic null", &F.In, NULL, VCODEC_HEVC_REJ_PIC_NULL, "pic", 0u);

   build_fixture(&F, 1u);
   {
      VCODEC_HEVC_ERROR E;
      uint32_t          Got;

      memset(&E, 0, sizeof(E));
      Got = vcodec_hevc_build(&F.In, NULL, NULL, &E);
      CHECK(Got == VCODEC_HEVC_REJ_TABLE_NULL,
            "table null: code %u (%s)", Got, vcodec_hevc_reason_name(Got));
      CHECK(E.Code == VCODEC_HEVC_REJ_TABLE_NULL, "table null: out code %u",
            E.Code);
      CHECK(E.Field != NULL && strcmp(E.Field, "table") == 0,
            "table null: field '%s'", E.Field != NULL ? E.Field : "(null)");
      CHECK(E.Value == 0u, "table null: value %u", E.Value);
   }

   build_fixture(&F, 1u);
   F.In.PrivCpu = NULL;
   expect_reject("priv cpu null", &F.In, NULL, VCODEC_HEVC_REJ_PRIV_NULL,
                 "priv.cpu", 0u);

   build_fixture(&F, 1u);
   F.In.Surfaces = NULL;
   expect_reject("surfaces null", &F.In, NULL, VCODEC_HEVC_REJ_SURFACE_NULL,
                 "surfaces", 0u);

   build_fixture(&F, 1u);
   F.In.Slices = NULL;
   expect_reject("slices null", &F.In, NULL, VCODEC_HEVC_REJ_SLICE_NULL,
                 "slices", 0u);

   build_fixture(&F, 1u);
   F.In.SliceCount = 0u;
   expect_reject("slice count 0", &F.In, NULL, VCODEC_HEVC_REJ_SLICE_NULL,
                 "slices", 0u);

   build_fixture(&F, 1u);
   F.In.StreamCpu = NULL;
   expect_reject("stream cpu null", &F.In, NULL, VCODEC_HEVC_REJ_STREAM_NULL,
                 "stream.cpu", 0u);

   build_fixture(&F, 1u);
   F.In.StreamCapacity = 79u;
   expect_reject("capacity 79", &F.In, NULL, VCODEC_HEVC_REJ_STREAM_CAP,
                 "stream.capacity", 79u);

   /* 4:2:0 与两个位深。 */
   build_fixture(&F, 1u);
   F.Pic.chroma_format_idc = 0u;
   expect_reject("chroma 0", &F.In, NULL, VCODEC_HEVC_REJ_CHROMA,
                 "chroma_format_idc", 0u);

   build_fixture(&F, 1u);
   F.Pic.chroma_format_idc = 2u;
   expect_reject("chroma 2", &F.In, NULL, VCODEC_HEVC_REJ_CHROMA,
                 "chroma_format_idc", 2u);

   build_fixture(&F, 1u);
   F.Pic.chroma_format_idc = 3u;
   expect_reject("chroma 3", &F.In, NULL, VCODEC_HEVC_REJ_CHROMA,
                 "chroma_format_idc", 3u);

   build_fixture(&F, 1u);
   F.Pic.separate_colour_plane_flag = 1u;
   expect_reject("separate colour plane", &F.In, NULL, VCODEC_HEVC_REJ_CHROMA,
                 "separate_colour_plane_flag", 1u);

   build_fixture(&F, 1u);
   F.Pic.bit_depth_chroma_minus8 = 2u;
   expect_reject("bit depths differ", &F.In, NULL, VCODEC_HEVC_REJ_BIT_DEPTH,
                 "bit_depth_chroma_minus8", 2u);

   build_fixture(&F, 1u);
   F.Pic.bit_depth_luma_minus8 = 1u;
   F.Pic.bit_depth_chroma_minus8 = 1u;
   expect_reject("bit depth 9", &F.In, NULL, VCODEC_HEVC_REJ_BIT_DEPTH,
                 "bit_depth_luma_minus8", 1u);

   /* 当前图。 */
   build_fixture(&F, 1u);
   F.Pic.CurrPic.bPicEntry = 0xFFu;
   expect_reject("cur pic 0xFF", &F.In, NULL, VCODEC_HEVC_REJ_CUR_PIC,
                 "CurrPic", 0xFFu);

   build_fixture(&F, 1u);
   F.Pic.CurrPic.bPicEntry = 0x7Fu;
   expect_reject("cur pic 0x7F", &F.In, NULL, VCODEC_HEVC_REJ_CUR_PIC,
                 "CurrPic.Index7Bits", 0x7Fu);

   /* 当前表面的布局须等于写进 reg018～020 的输出布局：行距 320、对齐高度
    * 240、8 位。表面没有分配、行距 336、对齐高度 248、位深 10 各拒绝一次。 */
   build_fixture(&F, 0u);
   F.Surfaces[1].LumaGpu = 0u;
   expect_reject("cur surface missing", &F.In, NULL, VCODEC_HEVC_REJ_CUR_PIC,
                 "CurrPic.Index7Bits", 1u);

   build_fixture(&F, 0u);
   F.Surfaces[1].Stride = 336u;
   expect_reject("cur surface stride", &F.In, NULL, VCODEC_HEVC_REJ_CUR_PIC,
                 "CurrPic.Stride", 336u);

   build_fixture(&F, 0u);
   F.Surfaces[1].HeightAligned = 248u;
   expect_reject("cur surface height", &F.In, NULL, VCODEC_HEVC_REJ_CUR_PIC,
                 "CurrPic.HeightAligned", 248u);

   build_fixture(&F, 0u);
   F.Surfaces[1].BitDepth = VCODEC_HEVC_BIT_DEPTH_10;
   expect_reject("cur surface bit depth", &F.In, NULL,
                 VCODEC_HEVC_REJ_CUR_PIC, "CurrPic.BitDepth", 10u);

   /* 片控制、范围与码流覆盖。 */
   build_fixture(&F, 1u);
   F.Slices[0].wBadSliceChopping = 1u;
   expect_reject("slice chopped", &F.In, NULL, VCODEC_HEVC_REJ_SLICE_CHOP,
                 "wBadSliceChopping", 1u);

   build_fixture(&F, 1u);
   F.Slices[0].SliceBytesInBuffer = 100u;
   expect_reject("slice past stream", &F.In, NULL, VCODEC_HEVC_REJ_SLICE_COUNT,
                 "SliceBytesInBuffer", 100u);

   build_fixture(&F, 1u);
   F.Stream[2] = 0x00u;
   expect_reject("no start code", &F.In, NULL, VCODEC_HEVC_REJ_SLICE_START,
                 "start_code", 0u);

   build_fixture(&F, 1u);
   F.Stream[3] = 0x40u;
   expect_reject("vps nal", &F.In, NULL, VCODEC_HEVC_REJ_SLICE_NAL,
                 "nal_unit_type", 32u);

   build_fixture(&F, 1u);
   F.Stream[5] = 0x6Cu;
   expect_reject("first flag 0", &F.In, NULL, VCODEC_HEVC_REJ_SLICE_FIRST,
                 "first_slice_segment_in_pic_flag", 0u);

   build_fixture(&F, 0u);
   F.Pic.wNumBitsForShortTermRPSInSlice = 2u;
   expect_reject("rps bits mismatch", &F.In, NULL, VCODEC_HEVC_REJ_SLICE_BITS,
                 "wNumBitsForShortTermRPSInSlice", 2u);

   /* 片段之外有字节、片段之间有间隙与重叠。 */
   build_fixture(&F, 1u);
   F.Slices[0].SliceBytesInBuffer = 5u;
   expect_reject("extra tail", &F.In, NULL, VCODEC_HEVC_REJ_STREAM_EXTRA,
                 "stream.extra", 5u);

   build_fixture(&F, 1u);
   F.Slices[0].BSNALunitDataLocation = 2u;
   F.Slices[0].SliceBytesInBuffer = 4u;
   expect_reject("extra head", &F.In, NULL, VCODEC_HEVC_REJ_STREAM_EXTRA,
                 "stream.extra", 2u);

   build_fixture(&F, 1u);
   F.In.StreamLength = 12u;
   F.Stream[8] = 0x00u;
   F.Stream[9] = 0x00u;
   F.Stream[10] = 0x01u;
   F.Stream[11] = 0x26u;
   F.Slices[1].BSNALunitDataLocation = 8u;
   F.Slices[1].SliceBytesInBuffer = 4u;
   F.Slices[1].wBadSliceChopping = 0u;
   F.In.SliceCount = 2u;
   expect_reject("slice gap", &F.In, NULL, VCODEC_HEVC_REJ_SLICE_ORDER,
                 "slice.location", 8u);

   build_fixture(&F, 1u);
   F.In.StreamLength = 12u;
   F.Slices[1].BSNALunitDataLocation = 4u;
   F.Slices[1].SliceBytesInBuffer = 8u;
   F.Slices[1].wBadSliceChopping = 0u;
   F.In.SliceCount = 2u;
   expect_reject("slice overlap", &F.In, NULL, VCODEC_HEVC_REJ_SLICE_ORDER,
                 "slice.location", 4u);

   /* 缩放表、tile 与尺寸。 */
   build_fixture(&F, 1u);
   F.Pic.scaling_list_enabled_flag = 1u;
   expect_reject("scaling without matrix", &F.In, NULL,
                 VCODEC_HEVC_REJ_SCALING, "scaling.qm", 0u);

   build_fixture(&F, 0u);
   F.Pic.tiles_enabled_flag = 1u;
   F.Pic.num_tile_columns_minus1 = 20u;
   expect_reject("tile columns", &F.In, NULL, VCODEC_HEVC_REJ_TILE,
                 "num_tile_columns_minus1", 20u);

   build_fixture(&F, 0u);
   F.Pic.tiles_enabled_flag = 1u;
   F.Pic.num_tile_rows_minus1 = 22u;
   expect_reject("tile rows", &F.In, NULL, VCODEC_HEVC_REJ_TILE,
                 "num_tile_rows_minus1", 22u);

   build_fixture(&F, 1u);
   F.Pic.PicWidthInMinCbsY = 7u;                     /* 7 × 8 = 56 */
   expect_reject("width 56", &F.In, NULL, VCODEC_HEVC_REJ_LAYOUT, "width",
                 56u);

   build_fixture(&F, 1u);
   F.Pic.PicWidthInMinCbsY = 1025u;                  /* 1025 × 8 = 8200 */
   F.In.OutputStride = 8256u;
   expect_reject("width 8200", &F.In, NULL, VCODEC_HEVC_REJ_LAYOUT, "width",
                 8200u);

   build_fixture(&F, 1u);
   F.Pic.log2_diff_max_min_luma_coding_block_size = 4u;   /* CTB 128 */
   expect_reject("ctb 128", &F.In, NULL, VCODEC_HEVC_REJ_LAYOUT, "ctb_size",
                 128u);

   build_fixture(&F, 1u);
   F.In.OutputStride = 310u;
   expect_reject("stride 310", &F.In, NULL, VCODEC_HEVC_REJ_LAYOUT, "stride",
                 310u);

   build_fixture(&F, 1u);
   F.In.OutputStride = 16u * 0x10000u;
   expect_reject("stride 16x0x10000", &F.In, NULL, VCODEC_HEVC_REJ_LAYOUT,
                 "stride", 16u * 0x10000u);

   build_fixture(&F, 1u);
   F.In.OutputHeight = 230u;
   expect_reject("height 230", &F.In, NULL, VCODEC_HEVC_REJ_LAYOUT,
                 "aligned_height", 230u);

   /* 写表核对失败：预留区里的地址。 */
   build_fixture(&F, 1u);
   F.In.StreamGpu = 0x00300000u;                     /* 落在预留区 */
   expect_reject("stream in reserved area", &F.In, NULL,
                 VCODEC_HEVC_REJ_WTAB, "entry.value", 0x00300000u);

   CHECK(vcodec_hevc_reason_name(VCODEC_HEVC_REJ_TOTAL)[0] == '?',
         "reason name past the table");
   CHECK(strcmp(vcodec_hevc_reason_name(VCODEC_HEVC_REJ_CHROMA), "CHROMA") == 0,
         "reason name CHROMA");
}

/* 超时阈值按宽 64、高 16 对齐的像素数分四档；输入非 0 时原样写。 */
/* 运行一次入口并核对 reg032；Name 说明尺寸与档位。 */
static void
build_timeout_ok (const char *Name, const VCODEC_HEVC_BUILD_IN *In,
                  uint32_t Expect)
{
   static RKG_VID_SUB_PRIV table;
   VCODEC_HEVC_ERROR         E;
   const RKG_VID_REG_ENTRY  *Entry;

   memset(&E, 0, sizeof(E));
   CHECK(vcodec_hevc_build(In, &table, NULL, &E) == VCODEC_HEVC_OK,
         "%s: rejected with %s (field %s, value %u)", Name,
         vcodec_hevc_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   Entry = build_find(&table, 0x080u);
   CHECK(Entry != NULL && Entry->Value == Expect,
         "%s: reg032 0x%08X, expected 0x%08X", Name,
         Entry != NULL ? Entry->Value : 0u, Expect);
}

static void
test_build_timeout (void)
{
   static BUILD_FIXTURE F;

   /* 320×240 → 320×240（宽已是 64 的倍数、高已是 16 的倍数），落在 1080P 档。 */
   build_fixture(&F, 0u);
   build_timeout_ok("timeout 320x240", &F.In, 0xEFFFFFu);

   /* 1920×1024：对齐后不变，小于 1920×1088，落在 1080P 档。 */
   build_fixture(&F, 0u);
   F.Pic.PicWidthInMinCbsY = 240u;
   F.Pic.PicHeightInMinCbsY = 128u;
   build_set_output(&F, 1920u, 1024u);
   build_timeout_ok("timeout 1920x1024", &F.In, 0xEFFFFFu);

   /* 1920×1040、CTB 64：高按 16 对齐不变，落在 1080P 档；按 CTB 对齐会是
    * 1920×1088，落到 4K 档。 */
   build_fixture(&F, 0u);
   F.Pic.PicWidthInMinCbsY = 240u;
   F.Pic.PicHeightInMinCbsY = 130u;
   build_set_output(&F, 1920u, 1040u);
   build_timeout_ok("timeout 1920x1040", &F.In, 0xEFFFFFu);

   /* 1920×1080 → 1920×1088，恰等于 1080P 档的上界，按主线的"小于"落到
    * 4K 档。 */
   build_fixture(&F, 0u);
   F.Pic.PicWidthInMinCbsY = 240u;
   F.Pic.PicHeightInMinCbsY = 135u;
   build_set_output(&F, 1920u, 1080u);
   build_timeout_ok("timeout 1920x1080", &F.In, 0x2CFFFFFu);

   /* 4096×2160：对齐后不变，落在 4K 档。 */
   build_fixture(&F, 0u);
   F.Pic.PicWidthInMinCbsY = 512u;
   F.Pic.PicHeightInMinCbsY = 270u;
   build_set_output(&F, 4096u, 2160u);
   build_timeout_ok("timeout 4096x2160", &F.In, 0x2CFFFFFu);

   /* 4096×2304 正好等于 4K 档的上界，落到 8K 档。 */
   build_fixture(&F, 0u);
   F.Pic.PicWidthInMinCbsY = 512u;
   F.Pic.PicHeightInMinCbsY = 288u;
   build_set_output(&F, 4096u, 2304u);
   build_timeout_ok("timeout 4096x2304", &F.In, 0x4FFFFFFu);

   /* 8192×4352 超过 8K 档，写最大值。 */
   build_fixture(&F, 0u);
   F.Pic.PicWidthInMinCbsY = 1024u;
   F.Pic.PicHeightInMinCbsY = 544u;
   build_set_output(&F, 8192u, 4352u);
   build_timeout_ok("timeout 8192x4352", &F.In, 0xFFFFFFFFu);

   /* 故障用例：给 1 就写 1。 */
   build_fixture(&F, 0u);
   F.In.TimeoutThreshold = 1u;
   build_timeout_ok("timeout fault", &F.In, 1u);
}

int
main (void)
{
   test_param_spans();
   test_ref_poc();
   test_ref_valid();
   test_layer_fields();
   test_poc_high();
   test_addr_set();
   test_format();
   test_layout_sizes();
   test_layout_ctb();
   test_layout_10bit();
   test_layout_stream();
   test_layout_private();
   test_layout_reject();
   test_cabac_init();
   test_spspps_layout();
   test_spspps_main();
   test_spspps_max();
   test_spspps_min();
   test_spspps_pcm();
   test_spspps_tiles_uniform();
   test_spspps_tiles_nonuniform();
   test_spspps_reject();
   test_spspps_ignored();
   test_scaling_layout();
   test_scaling_all16();
   test_scaling_default();
   test_scaling_dc();
   test_scaling_scan();
   test_scaling_reject();
   test_refs_valid();
   test_refs_mixed();
   test_refs_layout();
   test_refs_current();
   test_refs_gray();
   test_refs_poc_range();
   test_refs_reject();
   test_build_idr();
   test_build_p();
   test_build_scaling();
   test_build_reject();
   test_build_timeout();

   if (failures) {
      printf("vcodec_hevc: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_hevc: all passed\n");
   return 0;
}
