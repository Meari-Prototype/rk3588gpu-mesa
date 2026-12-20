/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * HEVC 编码的配置检查与布局的单测：配置按头文件的上下限、边界两侧与表外值逐个
 * 输入，核原因码、字段名与取值，并核判定的次序；两个短名函数逐码核对，含表外的
 * 码。布局按九组尺寸逐字段核对，期望值按厂商驱动的算式另行算出（另写的参考实现，
 * 不调本库）；行距与配置的拒绝逐个核对。全部在进程内运行，不访问硬件。
 * 文档：VID-ENC-HEVC
 */

#include <stdio.h>
#include <string.h>

#include "venc_h265.h"

static int failures;

#define CHECK(cond) do {                                              \
   if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                     \
   }                                                                  \
} while (0)

/* ===================== 配置检查 ===================== */

typedef struct CONFIG_CASE {
   uint32_t     Width;
   uint32_t     Height;
   uint32_t     Profile;
   uint32_t     Code;
   const char  *Field;          /* NULL 表示通过 */
   uint32_t     Value;
} CONFIG_CASE;

/* 前 4 行通过：上下限两端、176×144 与带裁剪的 1918×1078。第 19 行是 Main 10
 * （general_profile_idc 2），本库不收。最后 3 行同时违反两项，核判定次序：宽的下
 * 限先于高、高的上下限先于奇偶、奇偶先于 profile。 */
static const CONFIG_CASE config_cases[] = {
   {   64u,   64u, 1u, 0u, NULL,      0u },
   { 4096u, 2304u, 1u, 0u, NULL,      0u },
   {  176u,  144u, 1u, 0u, NULL,      0u },
   { 1918u, 1078u, 1u, 0u, NULL,      0u },
   {    0u,   64u, 1u, 1u, "width",   0u },
   {   62u,   64u, 1u, 1u, "width",   62u },
   {   63u,   64u, 1u, 1u, "width",   63u },
   { 4097u,   64u, 1u, 2u, "width",   4097u },
   { 4098u,   64u, 1u, 2u, "width",   4098u },
   { 0xFFFFFFFFu, 64u, 1u, 2u, "width", 4294967295u },
   {   64u,    0u, 1u, 3u, "height",  0u },
   {   64u,   63u, 1u, 3u, "height",  63u },
   {   64u, 2305u, 1u, 4u, "height",  2305u },
   {   64u, 2306u, 1u, 4u, "height",  2306u },
   {   65u,   64u, 1u, 5u, "width",   65u },
   { 4095u,   64u, 1u, 5u, "width",   4095u },
   {   64u,   65u, 1u, 6u, "height",  65u },
   {   64u,   64u, 0u, 7u, "profile", 0u },
   {   64u,   64u, 2u, 7u, "profile", 2u },
   {   64u,   64u, 3u, 7u, "profile", 3u },
   {   64u,   64u, 0xFFFFFFFFu, 7u, "profile", 4294967295u },
   {   63u, 2305u, 0u, 1u, "width",   63u },
   {   65u,   63u, 2u, 3u, "height",  63u },
   {   65u,   65u, 0u, 5u, "width",   65u },
};

static void
test_check_config (void)
{
   size_t i;

   for (i = 0; i < sizeof(config_cases) / sizeof(config_cases[0]); i++) {
      const CONFIG_CASE *c = &config_cases[i];
      /* 先放非空的初值，核通过时出参也被清零。 */
      const char *Field = "unset";
      uint32_t Value = 0xDEADu;
      uint32_t Code;

      Code = venc_h265_check_config(c->Width, c->Height, c->Profile,
                                    &Field, &Value);
      if (Code != c->Code || (c->Field == NULL ?
          (Field != NULL || Value != 0u) :
          (Field == NULL || strcmp(Field, c->Field) != 0 || Value != c->Value)))
         printf("case %u: %ux%u profile %u -> code %u field %s value %u\n",
                (unsigned)(i + 1u), c->Width, c->Height, c->Profile, Code,
                Field != NULL ? Field : "(null)", Value);
      CHECK(Code == c->Code);
      if (c->Code == 0u) {
         CHECK(Field == NULL && Value == 0u);
      } else {
         CHECK(Field != NULL && strcmp(Field, c->Field) == 0 &&
               Value == c->Value);
      }
   }
}

/* ===================== 短名 ===================== */

static void
test_reason_names (void)
{
   static const char *const names[] = {
      "OK", "WIDTH_MIN", "WIDTH_MAX", "HEIGHT_MIN", "HEIGHT_MAX",
      "WIDTH_ODD", "HEIGHT_ODD", "PROFILE",
   };
   uint32_t Code;

   for (Code = 0u; Code < 8u; Code++) {
      const char *Name = venc_h265_config_reason_name(Code);

      CHECK(Name != NULL && strcmp(Name, names[Code]) == 0);
   }
   CHECK(venc_h265_config_reason_name(8u) == NULL);
   CHECK(venc_h265_config_reason_name(0xFFFFFFFFu) == NULL);

   for (Code = 0u; Code < 8u; Code++)
      CHECK(strcmp(venc_h265_layout_reason_name(Code), names[Code]) == 0);
   CHECK(strcmp(venc_h265_layout_reason_name(8u), "STRIDE_MIN") == 0);
   CHECK(strcmp(venc_h265_layout_reason_name(9u), "STRIDE_ALIGN") == 0);
   CHECK(strcmp(venc_h265_layout_reason_name(10u), "STRIDE_MAX") == 0);
   CHECK(strcmp(venc_h265_layout_reason_name(11u), "?") == 0);
   CHECK(strcmp(venc_h265_layout_reason_name(0xFFFFFFFFu), "?") == 0);

   /* 码值与 H.264 一侧相同，调用方按码值写拒绝原因。 */
   CHECK(VENC_H265_CFG_REJ_WIDTH_MIN == 1u);
   CHECK(VENC_H265_CFG_REJ_WIDTH_MAX == 2u);
   CHECK(VENC_H265_CFG_REJ_HEIGHT_MIN == 3u);
   CHECK(VENC_H265_CFG_REJ_HEIGHT_MAX == 4u);
   CHECK(VENC_H265_CFG_REJ_WIDTH_ODD == 5u);
   CHECK(VENC_H265_CFG_REJ_HEIGHT_ODD == 6u);
   CHECK(VENC_H265_CFG_REJ_PROFILE == 7u);
   CHECK(VENC_H265_CFG_REJ_TOTAL == 8u);
   CHECK(VENC_H265_LAYOUT_REJ_STRIDE_MIN == 8u);
   CHECK(VENC_H265_LAYOUT_REJ_STRIDE_ALIGN == 9u);
   CHECK(VENC_H265_LAYOUT_REJ_STRIDE_MAX == 10u);
   CHECK(VENC_H265_LAYOUT_REJ_TOTAL == 11u);
}

/* ===================== 布局 ===================== */

typedef struct LAYOUT_CASE {
   uint32_t Width, Height, StrideY;
   uint32_t AlignW, AlignH, CodedW, CodedH, CtbW, CtbH, FbcH;
   uint64_t ChromaStart, InputSize, FbcHdrSize, FbcBdySize, RecnSize;
   uint64_t ThumbSize, CmvSize, StreamMin;
} LAYOUT_CASE;

/* 上下限两端、两向都不齐的 66×66、带裁剪的 1918×1078、行距大于宽的 1280×720 与
 * 能收的最大行距 65520。1920×1080 的编码高是 1080（8 的倍数），输入的对齐高是
 * 1088。 */
static const LAYOUT_CASE layout_cases[] = {
   {   64u,   64u,    64u,   64u,   64u,   64u,   64u,  1u,  1u,  128u,
       4096u,    6144u,   8192u,    12288u,    20480u,    512u,    256u,
      71680u },
   {   66u,   66u,    80u,  128u,   80u,   72u,   72u,  2u,  2u,  192u,
       6400u,    9600u,   8192u,    36864u,    45056u,   1536u,    768u,
      72070u },
   {  176u,  144u,   176u,  192u,  144u,  176u,  144u,  3u,  3u,  256u,
      25344u,   38016u,   8192u,    73728u,    81920u,   3072u,   1280u,
      103552u },
   { 1280u,  720u,  1280u, 1280u,  720u, 1280u,  720u, 20u, 12u,  832u,
      921600u,  1382400u,  24576u,  1597440u,  1622016u,  66560u,  25088u,
      1447936u },
   { 1280u,  720u,  2048u, 1280u,  720u, 1280u,  720u, 20u, 12u,  832u,
      1474560u, 2211840u,  24576u,  1597440u,  1622016u,  66560u,  25088u,
      1447936u },
   { 1920u, 1080u,  1920u, 1920u, 1088u, 1920u, 1080u, 30u, 17u, 1152u,
      2088960u, 3133440u,  40960u,  3317760u,  3358720u, 138240u,  51968u,
      3175936u },
   { 1918u, 1078u,  1920u, 1920u, 1088u, 1920u, 1080u, 30u, 17u, 1152u,
      2088960u, 3133440u,  40960u,  3317760u,  3358720u, 138240u,  51968u,
      3166942u },
   { 4096u, 2304u,  4096u, 4096u, 2304u, 4096u, 2304u, 64u, 36u, 2368u,
      9437184u, 14155776u, 155648u, 14548992u, 14704640u, 606208u, 227328u,
      14221312u },
   { 4096u,   64u, 65520u, 4096u,   64u, 4096u,   64u, 64u,  1u,  128u,
      4193280u, 6289920u,   8192u,   786432u,   794624u,  32768u,  12288u,
      458752u },
};

static void
test_layout (void)
{
   size_t i;

   for (i = 0; i < sizeof(layout_cases) / sizeof(layout_cases[0]); i++) {
      const LAYOUT_CASE *c = &layout_cases[i];
      VENC_H265_LAYOUT Out;
      VENC_H265_LAYOUT_ERROR Err;
      uint32_t Code;

      /* 先填满非零的值，核通过时出参全部改写。 */
      memset(&Out, 0xA5, sizeof(Out));
      Err.Code = 0xDEADu;
      Err.Field = "unset";
      Err.Value = 0xDEADu;

      Code = venc_h265_layout(c->Width, c->Height, VENC_H265_PROFILE_MAIN,
                              c->StrideY, &Out, &Err);
      if (Code != 0u)
         printf("case %u: %ux%u stride %u -> code %u\n", (unsigned)(i + 1u),
                c->Width, c->Height, c->StrideY, Code);
      CHECK(Code == 0u);
      CHECK(Err.Code == 0u && Err.Field == NULL && Err.Value == 0u);

      CHECK(Out.Width == c->Width);
      CHECK(Out.Height == c->Height);
      CHECK(Out.Profile == 1u);
      CHECK(Out.StrideY == c->StrideY);
      CHECK(Out.StrideC == c->StrideY);
      CHECK(Out.AlignW == c->AlignW);
      CHECK(Out.AlignH == c->AlignH);
      CHECK(Out.CodedW == c->CodedW);
      CHECK(Out.CodedH == c->CodedH);
      CHECK(Out.CtbW == c->CtbW);
      CHECK(Out.CtbH == c->CtbH);
      CHECK(Out.FbcH == c->FbcH);
      CHECK(Out.ChromaStart == c->ChromaStart);
      CHECK(Out.InputSize == c->InputSize);
      CHECK(Out.FbcHdrSize == c->FbcHdrSize);
      CHECK(Out.FbcBdySize == c->FbcBdySize);
      CHECK(Out.RecnSize == c->RecnSize);
      CHECK(Out.ThumbSize == c->ThumbSize);
      CHECK(Out.CmvSize == c->CmvSize);
      CHECK(Out.StreamMin == c->StreamMin);
   }
}

typedef struct REJECT_CASE {
   uint32_t     Width;
   uint32_t     Height;
   uint32_t     Profile;
   uint32_t     StrideY;
   int          OutNull;        /* 1：Out 传 NULL */
   int          ErrNull;        /* 1：Err 传 NULL */
   uint32_t     Code;
   const char  *Field;          /* NULL 表示通过 */
   uint32_t     Value;
} REJECT_CASE;

/* 第 2 行核"小于宽"先于"不齐"；第 7～9 行是配置的拒绝原样带出；第 10、11 行 Out
 * 传 NULL 只做检查；第 12 行 Err 传 NULL。 */
static const REJECT_CASE reject_cases[] = {
   {  176u,  144u, 1u,   160u,        0, 0,  8u, "stride",  160u },
   {  176u,  144u, 1u,     8u,        0, 0,  8u, "stride",  8u },
   {  176u,  144u, 1u,   184u,        0, 0,  9u, "stride",  184u },
   { 4096u,   64u, 1u,  4100u,        0, 0,  9u, "stride",  4100u },
   { 4096u,   64u, 1u, 65536u,        0, 0, 10u, "stride",  65536u },
   { 4096u,   64u, 1u, 0xFFFFFFF0u,   0, 0, 10u, "stride",  4294967280u },
   {   63u,   64u, 1u,    64u,        0, 0,  1u, "width",   63u },
   {   64u, 2305u, 1u,    64u,        0, 0,  4u, "height",  2305u },
   {   64u,   64u, 2u,    64u,        0, 0,  7u, "profile", 2u },
   {  176u,  144u, 1u,   176u,        1, 0,  0u, NULL,      0u },
   {  176u,  144u, 1u,   160u,        1, 0,  8u, "stride",  160u },
   {  176u,  144u, 1u,   160u,        0, 1,  8u, "stride",  160u },
};

static void
test_layout_rejects (void)
{
   size_t i;

   for (i = 0; i < sizeof(reject_cases) / sizeof(reject_cases[0]); i++) {
      const REJECT_CASE *c = &reject_cases[i];
      VENC_H265_LAYOUT Out;
      VENC_H265_LAYOUT_ERROR Err;
      uint32_t Code;

      memset(&Out, 0xA5, sizeof(Out));
      Err.Code = 0xDEADu;
      Err.Field = "unset";
      Err.Value = 0xDEADu;

      Code = venc_h265_layout(c->Width, c->Height, c->Profile, c->StrideY,
                              c->OutNull ? NULL : &Out,
                              c->ErrNull ? NULL : &Err);
      if (Code != c->Code)
         printf("reject case %u: %ux%u profile %u stride %u -> code %u\n",
                (unsigned)(i + 1u), c->Width, c->Height, c->Profile,
                c->StrideY, Code);
      CHECK(Code == c->Code);

      if (!c->ErrNull) {
         CHECK(Err.Code == c->Code);
         if (c->Field == NULL) {
            CHECK(Err.Field == NULL && Err.Value == 0u);
         } else {
            CHECK(Err.Field != NULL && strcmp(Err.Field, c->Field) == 0 &&
                  Err.Value == c->Value);
         }
      }

      /* 拒绝时 Out 已清零。 */
      if (!c->OutNull) {
         CHECK(Out.Width == 0u);
         CHECK(Out.RecnSize == 0u);
         CHECK(Out.StreamMin == 0u);
      }
   }
}

int
main (void)
{
   test_check_config();
   test_reason_names();
   test_layout();
   test_layout_rejects();

   if (failures != 0) {
      printf("venc_h265_layout: %d failure(s)\n", failures);
      return 1;
   }
   printf("venc_h265_layout: all passed\n");
   return 0;
}
