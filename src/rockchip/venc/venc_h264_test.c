/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 参数集、位写入器与每帧写表的单测：三种 profile 的 SPS 与 PPS 与手算的字节逐
 * 字节比较；带裁剪、最小与最大尺寸、恰好落在 level 档位上的尺寸；把写出的字节
 * 解析回来，每个语法元素与 VENC_H264_PS 的字段、与 0x3B4、0x3B8 的字段比较；
 * 位写入器的防竞争字节、指数哥伦布码与容量不足的处理；每帧的控制段与基础段按
 * 176×144 的 IDR 与第一个 P 帧、66×66 的 level 1.0、1920×1080 带裁剪、2048×1080
 * 的 100 毫秒档与 4096×2304 六个用例逐字段核手算的偏移、值与地址标记；两个去块
 * 偏移的补码；每帧写表与调优段两层的入参拒绝。调优段一案取 IDR 与 P 帧各一帧，
 * 逐字段核 I 片与 P 片不同的六组取值，另一案核五段的覆盖、升序与不重复，第三案
 * 核缩放段整段等于导入的表。码率出参：固定 QP 的出参与不给出参逐字节相同，码率
 * 控制开时 0x0300 与 0x0350～0x0358 取码率的决定，三类拒绝，结果换成码率的入参。
 * 全部在进程内运行，不访问硬件。
 *
 * 手算的依据是 7.3.2.1.1、7.3.2.2、7.4 与 Table A-1：每一串期望的字节都按位写
 * 在下面的 EXPECTED 表里，注释给出一帧的宏块数、level 与裁剪的来源。
 * 文档：VID-ENC-H264
 */

#include <stdio.h>
#include <string.h>

#include "venc_bits.h"
#include "venc_h264.h"
#include "vepu580_regs.h"

static int failures;

#define CHECK(cond) do {                                              \
   if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                     \
   }                                                                  \
} while (0)

/* ===================== 位写入器 ===================== */

/* 把一个字节串原样写进 RBSP（每个字节 8 位），用来核对防竞争字节。 */
static void
put_bytes (VENC_BITS *Bits, const uint8_t *Data, size_t Len)
{
   size_t I;

   for (I = 0; I < Len; I++)
      venc_bits_put_bits(Bits, Data[I], 8u);
}

/* 把写出的字节展开成位串（'0' 与 '1'），末尾补零。Out 至少 8 × Len + 1 字节。 */
static void
bits_to_text (const uint8_t *Data, size_t Len, char *Out)
{
   size_t I, J, K = 0u;

   for (I = 0; I < Len; I++) {
      for (J = 0u; J < 8u; J++)
         Out[K++] = ((Data[I] >> (7u - J)) & 1u) != 0u ? '1' : '0';
   }
   Out[K] = '\0';
}

/* 写一个 ue(v) 再写 RBSP 尾，把结果展开成位串。 */
static void
ue_text (uint32_t Value, char *Out)
{
   uint8_t Buf[8];
   VENC_BITS Bits;

   memset(Buf, 0, sizeof(Buf));
   venc_bits_init(&Bits, Buf, sizeof(Buf));
   venc_bits_put_ue(&Bits, Value);
   venc_bits_rbsp_trailing(&Bits);
   CHECK(venc_bits_ok(&Bits) == 1);
   bits_to_text(Buf, venc_bits_len(&Bits), Out);
}

/* 写一个 se(v) 再写 RBSP 尾。 */
static void
se_text (int32_t Value, char *Out)
{
   uint8_t Buf[8];
   VENC_BITS Bits;

   memset(Buf, 0, sizeof(Buf));
   venc_bits_init(&Bits, Buf, sizeof(Buf));
   venc_bits_put_se(&Bits, Value);
   venc_bits_rbsp_trailing(&Bits);
   CHECK(venc_bits_ok(&Bits) == 1);
   bits_to_text(Buf, venc_bits_len(&Bits), Out);
}

/*
 * 防竞争字节：字节流里 00 00 后跟 00 至 03 时插一个 0x03，04 与 05 不插。插入之后
 * 从下一个字节起重新数零（7.3.1 nal_unit() 的解析），所以 RBSP 的五个零字节加 02
 * 写成 00 00 03 00 00 03 00 02。期望值另由 test_bits_escape_roundtrip 解回 RBSP 核对。
 */
static const uint8_t EscapeRaw[] = {
   0x00, 0x00, 0x01,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x02,
   0x00, 0x00, 0x03,
   0x00, 0x00, 0x04,
   0x00, 0x00, 0x05,
   0x00, 0x00, 0x00, 0x01,
};

static void
test_bits_escape (void)
{
   const uint8_t *Raw = EscapeRaw;
   static const uint8_t Want[] = {
      0x00, 0x00, 0x03, 0x01,
      0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x02,
      0x00, 0x00, 0x03, 0x03,
      0x00, 0x00, 0x04,
      0x00, 0x00, 0x05,
      0x00, 0x00, 0x03, 0x00, 0x01,
      0x80,                            /* 最后一个字节装 RBSP 尾的停止位 */
   };
   uint8_t Buf[64];
   VENC_BITS Bits;

   memset(Buf, 0, sizeof(Buf));
   venc_bits_init(&Bits, Buf, sizeof(Buf));
   put_bytes(&Bits, Raw, sizeof(EscapeRaw));
   venc_bits_rbsp_trailing(&Bits);
   CHECK(venc_bits_ok(&Bits) == 1);
   CHECK(venc_bits_len(&Bits) == sizeof(Want));
   CHECK(memcmp(Buf, Want, sizeof(Want)) == 0);

   /* 起始码本身不插防竞争字节；起始码之后的 00 00 01 要插。 */
   memset(Buf, 0xAA, sizeof(Buf));
   venc_bits_init(&Bits, Buf, sizeof(Buf));
   venc_bits_start_nal(&Bits);
   put_bytes(&Bits, Raw, 3u);
   venc_bits_rbsp_trailing(&Bits);
   CHECK(venc_bits_ok(&Bits) == 1);
   CHECK(venc_bits_len(&Bits) == 9u);
   CHECK(Buf[0] == 0x00u && Buf[1] == 0x00u && Buf[2] == 0x00u && Buf[3] == 0x01u);
   CHECK(Buf[4] == 0x00u && Buf[5] == 0x00u && Buf[6] == 0x03u && Buf[7] == 0x01u);
   CHECK(Buf[8] == 0x80u);
}

/* 指数哥伦布码与定长位：逐值核写出的位串（尾位与补齐的零位一起核）。 */
static void
test_bits_codes (void)
{
   char Text[64];
   uint8_t Buf[8];
   VENC_BITS Bits;

   /* ue(v)：码号 v + 1 的位数减一个零前缀。 */
   ue_text(0u, Text);
   CHECK(strcmp(Text, "11000000") == 0);
   ue_text(1u, Text);
   CHECK(strcmp(Text, "01010000") == 0);
   ue_text(2u, Text);
   CHECK(strcmp(Text, "01110000") == 0);
   ue_text(3u, Text);
   CHECK(strcmp(Text, "00100100") == 0);
   ue_text(12u, Text);
   CHECK(strcmp(Text, "00011011") == 0);
   ue_text(119u, Text);
   CHECK(strcmp(Text, "0000001111000100") == 0);

   /* se(v)：0、1、-1、2、-2 依次对应码号 0 至 4。 */
   se_text(0, Text);
   CHECK(strcmp(Text, "11000000") == 0);
   se_text(1, Text);
   CHECK(strcmp(Text, "01010000") == 0);
   se_text(-1, Text);
   CHECK(strcmp(Text, "01110000") == 0);
   se_text(2, Text);
   CHECK(strcmp(Text, "00100100") == 0);
   se_text(-2, Text);
   CHECK(strcmp(Text, "00101100") == 0);
   se_text(-12, Text);
   CHECK(strcmp(Text, "0000110011000000") == 0);

   /* 定长位：高位在前，跨字节时先写满一个字节。 */
   memset(Buf, 0, sizeof(Buf));
   venc_bits_init(&Bits, Buf, sizeof(Buf));
   venc_bits_put_bits(&Bits, 0x5u, 3u);
   venc_bits_put_bits(&Bits, 0xFFu, 8u);
   venc_bits_rbsp_trailing(&Bits);
   CHECK(venc_bits_ok(&Bits) == 1);
   CHECK(venc_bits_len(&Bits) == 2u);
   CHECK(Buf[0] == 0xBFu && Buf[1] == 0xF0u);

   /* 只量容量：Data 为 NULL 时只计数。 */
   venc_bits_init(&Bits, NULL, 0u);
   venc_bits_put_ue(&Bits, 12u);
   venc_bits_rbsp_trailing(&Bits);
   CHECK(venc_bits_len(&Bits) == 1u);
   CHECK(venc_bits_ok(&Bits) == 0);

   /* 容量少一个字节：置 Failed，Len 给出真实需要的长度，超出的字节不再写。 */
   memset(Buf, 0xAA, sizeof(Buf));
   venc_bits_init(&Bits, Buf, 2u);
   venc_bits_put_bits(&Bits, 0xFFFFu, 16u);
   venc_bits_rbsp_trailing(&Bits);
   CHECK(venc_bits_ok(&Bits) == 0);
   CHECK(venc_bits_len(&Bits) == 3u);
   CHECK(Buf[0] == 0xFFu && Buf[1] == 0xFFu);

   /* 位数越界与 ue 的上限都按出错处理，不写坏缓冲。 */
   venc_bits_init(&Bits, Buf, sizeof(Buf));
   venc_bits_put_bits(&Bits, 0u, 33u);
   CHECK(venc_bits_ok(&Bits) == 0);
   venc_bits_init(&Bits, Buf, sizeof(Buf));
   venc_bits_put_ue(&Bits, 0xFFFFFFFEu);
   CHECK(venc_bits_ok(&Bits) == 0);
}

/* ===================== level ===================== */

/* Table A-1 的档位边界：一帧的宏块数恰在档位上下（帧率按 30 计）。这里的宽、高
 * 方向宏块数都取方正的组合，只让 MaxFS 与 MaxMBPS 卡边界；A.3.1 的 g) 另起一段
 * 用窄高的帧测。 */
static void
test_levels (void)
{
   /* MaxMBPS 先卡住 1 档（1485 / 30 = 49.5）。 */
   CHECK(venc_h264_level_for_mbs(4u, 4u) == 10u);        /* 16 个宏块 */
   CHECK(venc_h264_level_for_mbs(7u, 7u) == 10u);        /* 49 个 */
   CHECK(venc_h264_level_for_mbs(10u, 5u) == 11u);       /* 50 个 */
   /* 1.1 档 3000 / 30 = 100。 */
   CHECK(venc_h264_level_for_mbs(10u, 10u) == 11u);      /* 100 个 */
   CHECK(venc_h264_level_for_mbs(13u, 8u) == 12u);       /* 104 个 */
   /* 1.2 档 6000 / 30 = 200，1.3 档 11880 / 30 = 396。 */
   CHECK(venc_h264_level_for_mbs(20u, 10u) == 12u);      /* 200 个 */
   CHECK(venc_h264_level_for_mbs(17u, 12u) == 13u);      /* 204 个 */
   CHECK(venc_h264_level_for_mbs(33u, 12u) == 13u);      /* 396 个 */
   /* 400 个超过 1.3 档的 MaxFS，2.1 档 19800 / 30 = 660。 */
   CHECK(venc_h264_level_for_mbs(25u, 16u) == 21u);      /* 400 个 */
   CHECK(venc_h264_level_for_mbs(30u, 22u) == 21u);      /* 660 个 */
   CHECK(venc_h264_level_for_mbs(39u, 17u) == 22u);      /* 663 个 */
   /* 2.2 档 MaxFS 1620、MaxMBPS 20250 / 30 = 675。 */
   CHECK(venc_h264_level_for_mbs(27u, 25u) == 22u);      /* 675 个 */
   CHECK(venc_h264_level_for_mbs(45u, 30u) == 30u);      /* 1350 个 */
   CHECK(venc_h264_level_for_mbs(40u, 34u) == 31u);      /* 1360 个 */
   /* 3.1 档 108000 / 30 = 3600，正好是 1280×720。 */
   CHECK(venc_h264_level_for_mbs(60u, 60u) == 31u);      /* 3600 个 */
   CHECK(venc_h264_level_for_mbs(61u, 60u) == 32u);      /* 3660 个 */
   /* 3.2 档 MaxFS 5120，4 档 245760 / 30 = 8192，正好是 1920×1088。 */
   CHECK(venc_h264_level_for_mbs(72u, 72u) == 40u);      /* 5184 个 */
   CHECK(venc_h264_level_for_mbs(128u, 64u) == 40u);     /* 8192 个 */
   CHECK(venc_h264_level_for_mbs(91u, 91u) == 42u);      /* 8281 个 */
   CHECK(venc_h264_level_for_mbs(128u, 68u) == 42u);     /* 8704 个 */
   CHECK(venc_h264_level_for_mbs(94u, 93u) == 50u);      /* 8742 个 */
   CHECK(venc_h264_level_for_mbs(144u, 137u) == 51u);    /* 19728 个 */
   CHECK(venc_h264_level_for_mbs(183u, 180u) == 52u);    /* 32940 个 */
   /* 5.2 档 MaxFS 36864 正好是 4096×2304。 */
   CHECK(venc_h264_level_for_mbs(256u, 144u) == 52u);    /* 36864 个 */
   CHECK(venc_h264_level_for_mbs(193u, 192u) == 60u);    /* 37056 个 */

   /* A.3.1 的 g)：宽、高方向的宏块数都不超过 Sqrt(MaxFS × 8)。窄高的帧宏块数
    * 不多，但宽度超限，要选更高的档。 */
   /* 4096×64 是 256×4 个宏块：4 档的 Sqrt(8192 × 8) 正好是 256。 */
   CHECK(venc_h264_level_for_mbs(256u, 4u) == 40u);
   /* 2304×64 是 144×4 个宏块：2.1、2.2、3 档的 792、1620 都容不下 144 宽。 */
   CHECK(venc_h264_level_for_mbs(144u, 4u) == 31u);
   /* 1280×80 是 80×5 个宏块：2.1 档的 Sqrt(792 × 8) 是 79.6，差一点。 */
   CHECK(venc_h264_level_for_mbs(80u, 5u) == 22u);
}

/* ===================== 参数集的字节 ===================== */

/* 手算的一组期望：SPS、PPS 的字节，以及 level 与裁剪的来历。 */
typedef struct EXPECTED {
   const char   *Name;
   uint32_t      Width;
   uint32_t      Height;
   uint32_t      Profile;
   uint32_t      LevelIdc;
   uint32_t      CropRight;
   uint32_t      CropBottom;
   const uint8_t *Sps;
   size_t        SpsLen;
   const uint8_t *Pps;
   size_t        PpsLen;
} EXPECTED;

/* 176×144：11×9 个宏块、99 个，1 档 1485 宏块/秒装不下 99 × 30 = 2970，1.1 档
 * 的 3000 装得下；宽高正好是 16 的倍数，不写裁剪。 */
static const uint8_t sps_176x144_baseline[] = {
   0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x40, 0x0B, 0x8D, 0x8D, 0x41, 0x62, 0x72
};
static const uint8_t sps_176x144_main[] = {
   0x00, 0x00, 0x00, 0x01, 0x67, 0x4D, 0x00, 0x0B, 0x8D, 0x8D, 0x41, 0x62, 0x72
};
static const uint8_t sps_176x144_high[] = {
   0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x0B, 0xAC, 0x1B, 0x1A, 0x82, 0xC4, 0xE4
};

/* PPS 的字节与尺寸无关：只有熵编码、8x8 变换那段与 profile 有关。 */
static const uint8_t pps_baseline[] = {
   0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80
};
static const uint8_t pps_main[] = {
   0x00, 0x00, 0x00, 0x01, 0x68, 0xEE, 0x3C, 0x80
};
static const uint8_t pps_high[] = {
   0x00, 0x00, 0x00, 0x01, 0x68, 0xEE, 0x3C, 0xB0
};

/* 64×64：4×4 个宏块，16 个，一档装得下（480 宏块/秒）。 */
static const uint8_t sps_64x64_baseline[] = {
   0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x40, 0x0A, 0x8D, 0x8D, 0x42, 0x13, 0x20
};

/* 66×66：5×5 个宏块（80 × 80），右、下各裁 7 个 2 像素单位。 */
static const uint8_t sps_66x66_baseline[] = {
   0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x40, 0x0A, 0x8D, 0x8D, 0x42, 0x97, 0xC4,
   0x44, 0x20
};

/* 352×288：22×18 个宏块、396 个，1.3 档的 11880 正好装下 396 × 30。 */
static const uint8_t sps_352x288_main[] = {
   0x00, 0x00, 0x00, 0x01, 0x67, 0x4D, 0x00, 0x0D, 0x8D, 0x8D, 0x40, 0xB0, 0x4B,
   0x20
};

/* 1280×720：80×45 个宏块、3600 个，3.1 档的 108000 正好装下 3600 × 30。 */
static const uint8_t sps_1280x720_high[] = {
   0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x1F, 0xAC, 0x1B, 0x1A, 0x80, 0x50,
   0x05, 0xB9
};

/* 1920×1080：120×68 个宏块、8160 个，4 档的 245760 装得下 8160 × 30；高比
 * 1088 少 8 行，下边裁 4 个 2 像素单位。 */
static const uint8_t sps_1920x1080_high[] = {
   0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x28, 0xAC, 0x1B, 0x1A, 0x80, 0x78,
   0x02, 0x27, 0xE5, 0x40
};

/* 4096×2304：256×144 个宏块、36864 个，5.2 档的 2073600 装得下 36864 × 30。 */
static const uint8_t sps_4096x2304_high[] = {
   0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x34, 0xAC, 0x1B, 0x1A, 0x80, 0x10,
   0x00, 0x12, 0x19
};

/* 4094×2302：仍是 256×144 个宏块，右、下各裁 1 个 2 像素单位。 */
static const uint8_t sps_4094x2302_baseline[] = {
   0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x40, 0x34, 0x8D, 0x8D, 0x40, 0x08, 0x00,
   0x09, 0x0F, 0x54, 0x80
};

static const EXPECTED expected[] = {
   { "176x144/66",  176u, 144u, 66u,  11u, 0u, 0u, sps_176x144_baseline, 13u,
     pps_baseline, 8u },
   { "176x144/77",  176u, 144u, 77u,  11u, 0u, 0u, sps_176x144_main, 13u,
     pps_main, 8u },
   { "176x144/100", 176u, 144u, 100u, 11u, 0u, 0u, sps_176x144_high, 14u,
     pps_high, 8u },
   { "64x64/66",    64u,  64u,  66u,  10u, 0u, 0u, sps_64x64_baseline, 13u,
     pps_baseline, 8u },
   { "66x66/66",    66u,  66u,  66u,  10u, 7u, 7u, sps_66x66_baseline, 15u,
     pps_baseline, 8u },
   { "352x288/77",  352u, 288u, 77u,  13u, 0u, 0u, sps_352x288_main, 14u,
     pps_main, 8u },
   { "1280x720/100", 1280u, 720u, 100u, 31u, 0u, 0u, sps_1280x720_high, 15u,
     pps_high, 8u },
   { "1920x1080/100", 1920u, 1080u, 100u, 40u, 0u, 4u, sps_1920x1080_high, 17u,
     pps_high, 8u },
   { "4096x2304/100", 4096u, 2304u, 100u, 52u, 0u, 0u, sps_4096x2304_high, 16u,
     pps_high, 8u },
   { "4094x2302/66", 4094u, 2302u, 66u, 52u, 1u, 1u, sps_4094x2302_baseline, 17u,
     pps_baseline, 8u },
};

/* 打印两份字节的差异，便于核对。 */
static void
check_bytes (const char *Name, const char *What, const uint8_t *Got,
             const uint8_t *Want, size_t Len)
{
   size_t I;

   if (memcmp(Got, Want, Len) == 0)
      return;

   printf("FAIL %s %s:\n  got :", Name, What);
   for (I = 0; I < Len; I++)
      printf(" %02X", Got[I]);
   printf("\n  want:");
   for (I = 0; I < Len; I++)
      printf(" %02X", Want[I]);
   printf("\n");
   failures++;
}

/* ===================== 解析回来的语法元素 ===================== */

typedef struct TEST_BITS {
   const uint8_t *Data;
   uint32_t       Bits;
   uint32_t       Pos;
   int            Fail;
} TEST_BITS;

static uint32_t
tb_get (TEST_BITS *Bits, uint32_t Count)
{
   uint32_t Value = 0u;
   uint32_t I;

   if (Bits->Pos + Count > Bits->Bits) {
      Bits->Fail = 1;
      Bits->Pos = Bits->Bits;
      return 0u;
   }
   for (I = 0u; I < Count; I++) {
      uint32_t Pos = Bits->Pos + I;

      Value = (Value << 1) | ((Bits->Data[Pos / 8u] >> (7u - Pos % 8u)) & 1u);
   }
   Bits->Pos += Count;
   return Value;
}

static uint32_t
tb_ue (TEST_BITS *Bits)
{
   uint32_t Zeros = 0u;

   while (tb_get(Bits, 1u) == 0u) {
      Zeros++;
      if (Zeros > 31u || Bits->Fail != 0) {
         Bits->Fail = 1;
         return 0u;
      }
   }
   if (Zeros == 0u)
      return 0u;
   return ((1u << Zeros) | tb_get(Bits, Zeros)) - 1u;
}

static int32_t
tb_se (TEST_BITS *Bits)
{
   uint32_t Code = tb_ue(Bits);

   if ((Code & 1u) != 0u)
      return (int32_t)((Code + 1u) / 2u);
   return -(int32_t)(Code / 2u);
}

/* 校验 RBSP 尾：一个停止位，其余为零，且正好用完缓冲。 */
static void
tb_expect_trailing (TEST_BITS *Bits)
{
   CHECK(Bits->Fail == 0);
   CHECK(tb_get(Bits, 1u) == 1u);
   while (Bits->Pos < Bits->Bits)
      CHECK(tb_get(Bits, 1u) == 0u);
}

typedef struct TEST_NAL {
   uint8_t Rbsp[64];
   size_t  Len;
} TEST_NAL;

/*
 * 去掉防竞争字节得到 RBSP。遇到该插 0x03 而没插的 00 00 00 至 00 00 02 时返回 0。
 */
static int
nal_unescape (const uint8_t *Ebsp, size_t EbspLen, TEST_NAL *Out)
{
   size_t I = 0u;
   size_t K = 0u;

   while (I < EbspLen) {
      if (I + 2u < EbspLen && Ebsp[I] == 0x00u && Ebsp[I + 1u] == 0x00u &&
          Ebsp[I + 2u] == 0x03u) {
         if (K + 2u > sizeof(Out->Rbsp))
            return 0;
         Out->Rbsp[K++] = 0x00u;
         Out->Rbsp[K++] = 0x00u;
         I += 3u;
         continue;
      }
      if (I + 2u < EbspLen && Ebsp[I] == 0x00u && Ebsp[I + 1u] == 0x00u &&
          Ebsp[I + 2u] <= 0x02u)
         return 0;
      if (K >= sizeof(Out->Rbsp))
         return 0;
      Out->Rbsp[K++] = Ebsp[I++];
   }
   Out->Len = K;
   return 1;
}

/* 取出一个 NAL 单元的 RBSP：先核四字节起始码，再去掉防竞争字节。 */
static int
nal_open (const uint8_t *Ebsp, size_t EbspLen, TEST_NAL *Out)
{
   if (EbspLen <= VENC_BITS_START_CODE_LEN)
      return 0;
   if (Ebsp[0] != 0x00u || Ebsp[1] != 0x00u || Ebsp[2] != 0x00u ||
       Ebsp[3] != 0x01u)
      return 0;
   return nal_unescape(Ebsp + VENC_BITS_START_CODE_LEN,
                       EbspLen - VENC_BITS_START_CODE_LEN, Out);
}

/*
 * 防竞争字节的往返：写出的字节按 7.3.1 解回，必须逐字节等于写进去的 RBSP（加尾字节
 * 0x80）。另核一段 1 至 12 个零字节后跟 00 至 03 的各种组合。
 */
static void
test_bits_escape_roundtrip (void)
{
   uint8_t Buf[64];
   uint8_t Raw[16];
   VENC_BITS Bits;
   TEST_NAL Nal;
   uint32_t Zeros;
   uint32_t Tail;

   memset(Buf, 0, sizeof(Buf));
   venc_bits_init(&Bits, Buf, sizeof(Buf));
   put_bytes(&Bits, EscapeRaw, sizeof(EscapeRaw));
   venc_bits_rbsp_trailing(&Bits);
   CHECK(venc_bits_ok(&Bits) == 1);
   CHECK(nal_unescape(Buf, venc_bits_len(&Bits), &Nal) == 1);
   CHECK(Nal.Len == sizeof(EscapeRaw) + 1u);
   CHECK(memcmp(Nal.Rbsp, EscapeRaw, sizeof(EscapeRaw)) == 0);
   CHECK(Nal.Rbsp[sizeof(EscapeRaw)] == 0x80u);

   for (Zeros = 1u; Zeros <= 12u; Zeros++) {
      for (Tail = 0u; Tail <= 3u; Tail++) {
         memset(Raw, 0, sizeof(Raw));
         Raw[Zeros] = (uint8_t)Tail;
         memset(Buf, 0, sizeof(Buf));
         venc_bits_init(&Bits, Buf, sizeof(Buf));
         put_bytes(&Bits, Raw, Zeros + 1u);
         venc_bits_rbsp_trailing(&Bits);
         CHECK(venc_bits_ok(&Bits) == 1);
         CHECK(nal_unescape(Buf, venc_bits_len(&Bits), &Nal) == 1);
         CHECK(Nal.Len == Zeros + 2u);
         CHECK(memcmp(Nal.Rbsp, Raw, Zeros + 1u) == 0);
         /* 每两个零字节之后插一个 0x03；只有一个零字节时后跟的字节不触发插入。 */
         CHECK(venc_bits_len(&Bits) == Zeros + 2u + Zeros / 2u);
      }
   }
}

typedef struct TEST_SPS {
   uint32_t Profile;
   uint32_t Constraint[6];
   uint32_t LevelIdc;
   uint32_t SpsId;
   uint32_t ChromaFormatIdc;
   uint32_t BitDepthLumaMinus8;
   uint32_t BitDepthChromaMinus8;
   uint32_t QpPrimeBypass;
   uint32_t ScalingMatrix;
   uint32_t Log2MaxFrameNumMinus4;
   uint32_t PocType;
   uint32_t Log2MaxPocLsbMinus4;
   uint32_t MaxNumRefFrames;
   uint32_t Gaps;
   uint32_t PicWidthInMbsMinus1;
   uint32_t PicHeightInMapUnitsMinus1;
   uint32_t FrameMbsOnly;
   uint32_t Direct8x8;
   uint32_t Cropping;
   uint32_t CropLeft;
   uint32_t CropRight;
   uint32_t CropTop;
   uint32_t CropBottom;
   uint32_t VuiPresent;
} TEST_SPS;

/* 解析 SPS 的 NAL 单元（含 NAL 头字节）。返回 1 表示解析到底且尾位正确。 */
static int
parse_sps (const uint8_t *Ebsp, size_t EbspLen, TEST_SPS *Sps)
{
   TEST_NAL Nal;
   TEST_BITS Bits;
   uint32_t I;

   memset(Sps, 0, sizeof(*Sps));
   if (!nal_open(Ebsp, EbspLen, &Nal))
      return 0;

   Bits.Data = Nal.Rbsp;
   Bits.Bits = (uint32_t)Nal.Len * 8u;
   Bits.Pos = 0u;
   Bits.Fail = 0;

   CHECK(tb_get(&Bits, 1u) == 0u);                /* forbidden_zero_bit */
   CHECK(tb_get(&Bits, 2u) == VENC_H264_NAL_REF_IDC);
   CHECK(tb_get(&Bits, 5u) == VENC_H264_NAL_TYPE_SPS);

   Sps->Profile = tb_get(&Bits, 8u);
   for (I = 0u; I < 6u; I++)
      Sps->Constraint[I] = tb_get(&Bits, 1u);
   CHECK(tb_get(&Bits, 2u) == 0u);                /* reserved_zero_2bits */
   Sps->LevelIdc = tb_get(&Bits, 8u);
   Sps->SpsId = tb_ue(&Bits);

   /* 不在 100 等 profile 里的 SPS 没有这一段，chroma_format_idc 按 1 推断。 */
   Sps->ChromaFormatIdc = 1u;
   if (Sps->Profile == VENC_H264_PROFILE_HIGH) {
      Sps->ChromaFormatIdc = tb_ue(&Bits);
      Sps->BitDepthLumaMinus8 = tb_ue(&Bits);
      Sps->BitDepthChromaMinus8 = tb_ue(&Bits);
      Sps->QpPrimeBypass = tb_get(&Bits, 1u);
      Sps->ScalingMatrix = tb_get(&Bits, 1u);
   }

   Sps->Log2MaxFrameNumMinus4 = tb_ue(&Bits);
   Sps->PocType = tb_ue(&Bits);
   if (Sps->PocType == 0u)
      Sps->Log2MaxPocLsbMinus4 = tb_ue(&Bits);
   Sps->MaxNumRefFrames = tb_ue(&Bits);
   Sps->Gaps = tb_get(&Bits, 1u);
   Sps->PicWidthInMbsMinus1 = tb_ue(&Bits);
   Sps->PicHeightInMapUnitsMinus1 = tb_ue(&Bits);
   Sps->FrameMbsOnly = tb_get(&Bits, 1u);
   CHECK(Sps->FrameMbsOnly == 1u);
   Sps->Direct8x8 = tb_get(&Bits, 1u);
   Sps->Cropping = tb_get(&Bits, 1u);
   if (Sps->Cropping != 0u) {
      Sps->CropLeft = tb_ue(&Bits);
      Sps->CropRight = tb_ue(&Bits);
      Sps->CropTop = tb_ue(&Bits);
      Sps->CropBottom = tb_ue(&Bits);
   }
   Sps->VuiPresent = tb_get(&Bits, 1u);
   tb_expect_trailing(&Bits);

   return Bits.Fail == 0;
}

typedef struct TEST_PPS {
   uint32_t PpsId;
   uint32_t SpsId;
   uint32_t EntropyMode;
   uint32_t BottomField;
   uint32_t NumSliceGroupsMinus1;
   uint32_t NumRefIdxL0Minus1;
   uint32_t NumRefIdxL1Minus1;
   uint32_t WeightedPred;
   uint32_t WeightedBipredIdc;
   int32_t  PicInitQpMinus26;
   int32_t  PicInitQsMinus26;
   int32_t  ChromaQpOffset;
   uint32_t DeblockPresent;
   uint32_t ConstrainedIntra;
   uint32_t RedundantPicCnt;
   uint32_t Transform8x8;
   uint32_t PicScalingMatrix;
   int32_t  SecondChromaQpOffset;
} TEST_PPS;

/* 解析 PPS 的 NAL 单元。Profile 决定是否有 8x8 变换那一小段。 */
static int
parse_pps (const uint8_t *Ebsp, size_t EbspLen, uint32_t Profile,
           TEST_PPS *Pps)
{
   TEST_NAL Nal;
   TEST_BITS Bits;

   memset(Pps, 0, sizeof(*Pps));
   if (!nal_open(Ebsp, EbspLen, &Nal))
      return 0;

   Bits.Data = Nal.Rbsp;
   Bits.Bits = (uint32_t)Nal.Len * 8u;
   Bits.Pos = 0u;
   Bits.Fail = 0;

   CHECK(tb_get(&Bits, 1u) == 0u);
   CHECK(tb_get(&Bits, 2u) == VENC_H264_NAL_REF_IDC);
   CHECK(tb_get(&Bits, 5u) == VENC_H264_NAL_TYPE_PPS);

   Pps->PpsId = tb_ue(&Bits);
   Pps->SpsId = tb_ue(&Bits);
   Pps->EntropyMode = tb_get(&Bits, 1u);
   Pps->BottomField = tb_get(&Bits, 1u);
   Pps->NumSliceGroupsMinus1 = tb_ue(&Bits);
   Pps->NumRefIdxL0Minus1 = tb_ue(&Bits);
   Pps->NumRefIdxL1Minus1 = tb_ue(&Bits);
   Pps->WeightedPred = tb_get(&Bits, 1u);
   Pps->WeightedBipredIdc = tb_get(&Bits, 2u);
   Pps->PicInitQpMinus26 = tb_se(&Bits);
   Pps->PicInitQsMinus26 = tb_se(&Bits);
   Pps->ChromaQpOffset = tb_se(&Bits);
   Pps->DeblockPresent = tb_get(&Bits, 1u);
   Pps->ConstrainedIntra = tb_get(&Bits, 1u);
   Pps->RedundantPicCnt = tb_get(&Bits, 1u);

   /* 4:2:0 且没有附加段时，这两个偏移按 chroma_qp_index_offset 推断。 */
   Pps->SecondChromaQpOffset = Pps->ChromaQpOffset;
   if (Profile == VENC_H264_PROFILE_HIGH) {
      Pps->Transform8x8 = tb_get(&Bits, 1u);
      Pps->PicScalingMatrix = tb_get(&Bits, 1u);
      CHECK(Pps->PicScalingMatrix == 0u);
      Pps->SecondChromaQpOffset = tb_se(&Bits);
   }
   tb_expect_trailing(&Bits);

   return Bits.Fail == 0;
}

/* 把解析出来的 SPS 与 VENC_H264_PS 的字段、与 0x3B4 的字段逐项比较。 */
static void
check_sps_vs_ps (const TEST_SPS *Sps, const VENC_H264_PS *Ps,
                 const VENC_H264_PS_REGS *Regs)
{
   CHECK(Sps->Profile == Ps->Profile);
   CHECK(Sps->Constraint[0] == 0u);
   CHECK(Sps->Constraint[1] ==
         ((Ps->Profile == VENC_H264_PROFILE_BASELINE) ? 1u : 0u));
   CHECK(Sps->Constraint[2] == 0u && Sps->Constraint[3] == 0u &&
         Sps->Constraint[4] == 0u && Sps->Constraint[5] == 0u);
   CHECK(Sps->LevelIdc == Ps->LevelIdc);
   CHECK(Sps->LevelIdc == venc_h264_level_for_mbs(Ps->PicWidthInMbs,
                                                  Ps->PicHeightInMbs));
   CHECK(Sps->SpsId == VENC_H264_SPS_ID);
   CHECK(Sps->ChromaFormatIdc == VENC_H264_CHROMA_FORMAT_IDC);
   CHECK(Sps->BitDepthLumaMinus8 == 0u && Sps->BitDepthChromaMinus8 == 0u);
   CHECK(Sps->QpPrimeBypass == 0u && Sps->ScalingMatrix == 0u);
   CHECK(Sps->Log2MaxFrameNumMinus4 == Ps->Log2MaxFrameNumMinus4);
   CHECK(Sps->PocType == 0u);
   CHECK(Sps->Log2MaxPocLsbMinus4 == Ps->Log2MaxPocLsbMinus4);
   CHECK(Sps->MaxNumRefFrames == Ps->MaxNumRefFrames);
   CHECK(Sps->Gaps == 0u);
   CHECK(Sps->PicWidthInMbsMinus1 + 1u == Ps->PicWidthInMbs);
   CHECK(Sps->PicHeightInMapUnitsMinus1 + 1u == Ps->PicHeightInMbs);
   CHECK(Sps->Direct8x8 == Ps->Direct8x8);
   CHECK(Sps->VuiPresent == 0u);

   if ((Ps->CropLeft | Ps->CropRight | Ps->CropTop | Ps->CropBottom) != 0u) {
      CHECK(Sps->Cropping == 1u);
   } else {
      CHECK(Sps->Cropping == 0u);
   }
   CHECK(Sps->CropLeft == Ps->CropLeft);
   CHECK(Sps->CropRight == Ps->CropRight);
   CHECK(Sps->CropTop == Ps->CropTop);
   CHECK(Sps->CropBottom == Ps->CropBottom);
   /* 裁剪之后回到配置的尺寸：编码的像素数减去裁剪的像素数。 */
   CHECK(Ps->PicWidthInMbs * 16u - Sps->CropRight * VENC_H264_SUB_WIDTH_C ==
         Ps->Width);
   CHECK(Ps->PicHeightInMbs * 16u - Sps->CropBottom * VENC_H264_SUB_HEIGHT_C ==
         Ps->Height);

   /* 同一个 0x3B4：三个字段分别与解析出来的一致。 */
   CHECK(venc_reg_field_get(Regs->Sps,
                            VENC_580_SPS_LOG2_MAX_FRAME_NUM_MINUS4_SHIFT,
                            VENC_580_SPS_LOG2_MAX_FRAME_NUM_MINUS4_MASK) ==
         Sps->Log2MaxFrameNumMinus4);
   CHECK(venc_reg_field_get(Regs->Sps, VENC_580_SPS_DIRECT_8X8_SHIFT,
                            VENC_580_SPS_DIRECT_8X8_MASK) == Sps->Direct8x8);
   CHECK(venc_reg_field_get(Regs->Sps, VENC_580_SPS_POC_LSB_MINUS4_SHIFT,
                            VENC_580_SPS_POC_LSB_MINUS4_MASK) ==
         Sps->Log2MaxPocLsbMinus4);
   CHECK(Regs->Sps == 0x0000019Cu);
}

/* 把解析出来的 PPS 与 VENC_H264_PS 的字段、与 0x3B8 的字段逐项比较。 */
static void
check_pps_vs_ps (const TEST_PPS *Pps, const VENC_H264_PS *Ps,
                 const VENC_H264_PS_REGS *Regs)
{
   CHECK(Pps->PpsId == VENC_H264_PPS_ID);
   CHECK(Pps->SpsId == VENC_H264_SPS_ID);
   CHECK(Pps->EntropyMode == Ps->EntropyMode);
   CHECK(Pps->BottomField == 0u);
   CHECK(Pps->NumSliceGroupsMinus1 == 0u);
   CHECK(Pps->NumRefIdxL0Minus1 + 1u == Ps->NumRefIdxL0);
   CHECK(Pps->NumRefIdxL1Minus1 + 1u == Ps->NumRefIdxL1);
   CHECK(Pps->WeightedPred == Ps->WeightedPred);
   CHECK(Pps->WeightedBipredIdc == 0u);
   CHECK(Pps->PicInitQpMinus26 == (int32_t)Ps->PicInitQp - 26);
   CHECK(Pps->PicInitQpMinus26 == 0);
   CHECK(Pps->PicInitQsMinus26 == 0);
   CHECK(Pps->ChromaQpOffset == 0);
   CHECK(Pps->DeblockPresent == Ps->DeblockPresent);
   CHECK(Pps->DeblockPresent == 1u);
   CHECK(Pps->ConstrainedIntra == 0u);
   CHECK(Pps->RedundantPicCnt == 0u);
   CHECK(Pps->Transform8x8 == Ps->Transform8x8);
   CHECK(Pps->SecondChromaQpOffset == 0);

   /* 同一个 0x3B8：各字段与解析出来的一致，csip_flag 固定 0。 */
   CHECK(venc_reg_field_get(Regs->Pps, VENC_580_PPS_ENTROPY_MODE_SHIFT,
                            VENC_580_PPS_ENTROPY_MODE_MASK) ==
         Pps->EntropyMode);
   CHECK(venc_reg_field_get(Regs->Pps, VENC_580_PPS_TRANSFORM_8X8_SHIFT,
                            VENC_580_PPS_TRANSFORM_8X8_MASK) ==
         Pps->Transform8x8);
   CHECK(venc_reg_field_get(Regs->Pps, VENC_580_PPS_CONSTRAIN_INTRA_SHIFT,
                            VENC_580_PPS_CONSTRAIN_INTRA_MASK) == 0u);
   CHECK(venc_reg_field_get(Regs->Pps, VENC_580_PPS_REF0_NUM_M1_SHIFT,
                            VENC_580_PPS_REF0_NUM_M1_MASK) ==
         Pps->NumRefIdxL0Minus1);
   CHECK(venc_reg_field_get(Regs->Pps, VENC_580_PPS_REF1_NUM_M1_SHIFT,
                            VENC_580_PPS_REF1_NUM_M1_MASK) ==
         Pps->NumRefIdxL1Minus1);
   CHECK(venc_reg_field_get(Regs->Pps, VENC_580_PPS_INIT_QP_SHIFT,
                            VENC_580_PPS_INIT_QP_MASK) ==
         (uint32_t)(Pps->PicInitQpMinus26 + 26));
   CHECK(venc_reg_field_get(Regs->Pps, VENC_580_PPS_CB_OFFSET_SHIFT,
                            VENC_580_PPS_CB_OFFSET_MASK) == 0u);
   CHECK(venc_reg_field_get(Regs->Pps, VENC_580_PPS_CR_OFFSET_SHIFT,
                            VENC_580_PPS_CR_OFFSET_MASK) == 0u);
   CHECK(venc_reg_field_get(Regs->Pps, VENC_580_PPS_WEIGHTED_PRED_SHIFT,
                            VENC_580_PPS_WEIGHTED_PRED_MASK) ==
         Pps->WeightedPred);
   CHECK(venc_reg_field_get(Regs->Pps, VENC_580_PPS_DEBLOCK_PRESENT_SHIFT,
                            VENC_580_PPS_DEBLOCK_PRESENT_MASK) ==
         Pps->DeblockPresent);

   /* 三种 profile 的 0x3B8：只有熵编码与 8x8 变换不同，QP 26 与去块位固定。 */
   if (Ps->Profile == VENC_H264_PROFILE_BASELINE)
      CHECK(Regs->Pps == 0x01000D00u);
   else if (Ps->Profile == VENC_H264_PROFILE_MAIN)
      CHECK(Regs->Pps == 0x01000D01u);
   else
      CHECK(Regs->Pps == 0x01000D03u);
}

/* ===================== 逐字节与解析回来 ===================== */

/* 写完两份参数集再解析回来，核对字节、字段与寄存器。 */
static void
run_case (const EXPECTED *Case, int CompareBytes)
{
   uint8_t Buf[128];
   VENC_H264_PS Ps;
   VENC_H264_PS_REGS Regs;
   VENC_H264_PS_ERROR Err;
   TEST_SPS Sps;
   TEST_PPS Pps;
   uint32_t Ret;

   memset(Buf, 0xAA, sizeof(Buf));
   memset(&Ps, 0xAA, sizeof(Ps));
   memset(&Err, 0xAA, sizeof(Err));

   Ret = venc_h264_write_headers(Case->Width, Case->Height, Case->Profile,
                                 VENC_H264_LEVEL_NONE, Buf, sizeof(Buf), &Ps, &Err);
   CHECK(Ret == VENC_H264_PS_OK);
   CHECK(Err.Code == VENC_H264_PS_OK);
   CHECK(Err.Field == NULL);

   CHECK(Ps.Width == Case->Width);
   CHECK(Ps.Height == Case->Height);
   CHECK(Ps.Profile == Case->Profile);
   CHECK(Ps.LevelIdc == Case->LevelIdc);
   CHECK(Ps.CropRight == Case->CropRight);
   CHECK(Ps.CropBottom == Case->CropBottom);
   CHECK(Ps.CropLeft == 0u && Ps.CropTop == 0u);
   CHECK(Ps.PpsLen == Case->PpsLen);
   CHECK(Ps.SpsLen == Case->SpsLen);
   CHECK(Ps.SpsLen + Ps.PpsLen <= sizeof(Buf));

   if (CompareBytes != 0) {
      check_bytes(Case->Name, "SPS", Buf, Case->Sps, Case->SpsLen);
      check_bytes(Case->Name, "PPS", Buf + Ps.SpsLen, Case->Pps,
                  Case->PpsLen);
   }

   CHECK(parse_sps(Buf, Ps.SpsLen, &Sps) == 1);
   CHECK(parse_pps(Buf + Ps.SpsLen, Ps.PpsLen, Ps.Profile, &Pps) == 1);

   venc_h264_ps_regs(&Ps, &Regs);
   check_sps_vs_ps(&Sps, &Ps, &Regs);
   check_pps_vs_ps(&Pps, &Ps, &Regs);
}

static void
test_bytes (void)
{
   size_t I;

   for (I = 0; I < sizeof(expected) / sizeof(expected[0]); I++)
      run_case(&expected[I], 1);
}

/*
 * 其它尺寸只解析回来核对字段与寄存器：等间距地扫过宽度与高度，覆盖各种裁剪
 * 的组合与三种 profile。
 */
static void
test_roundtrip (void)
{
   static const uint32_t Profiles[3] = {
      VENC_H264_PROFILE_BASELINE, VENC_H264_PROFILE_MAIN,
      VENC_H264_PROFILE_HIGH
   };
   static const uint32_t Widths[] = { 64u, 66u, 78u, 80u, 96u, 176u, 178u,
                                      320u, 352u, 640u, 1278u, 1280u, 1918u,
                                      1920u, 2048u, 3840u, 4094u, 4096u };
   static const uint32_t Heights[] = { 64u, 66u, 144u, 288u, 720u, 1080u, 1088u,
                                       1440u, 2304u };
   size_t W, H, P;
   uint8_t Buf[128];
   VENC_H264_PS Ps;
   VENC_H264_PS_ERROR Err;

   for (P = 0u; P < 3u; P++) {
      for (W = 0u; W < sizeof(Widths) / sizeof(Widths[0]); W++) {
         for (H = 0u; H < sizeof(Heights) / sizeof(Heights[0]); H++) {
            EXPECTED Case;

            if (Widths[W] > VENC_H264_MAX_WIDTH ||
                Heights[H] > VENC_H264_MAX_HEIGHT)
               continue;
            memset(&Case, 0, sizeof(Case));
            Case.Name = "scan";
            Case.Width = Widths[W];
            Case.Height = Heights[H];
            Case.Profile = Profiles[P];
            /* 先把 Ps 填成要比较的 level 与裁剪，再由 run_case 逐个核对。 */
            CHECK(venc_h264_write_headers(Case.Width, Case.Height, Case.Profile,
                                          VENC_H264_LEVEL_NONE, Buf, sizeof(Buf), &Ps, &Err) ==
                  VENC_H264_PS_OK);
            Case.LevelIdc = Ps.LevelIdc;
            Case.CropRight = Ps.CropRight;
            Case.CropBottom = Ps.CropBottom;
            Case.SpsLen = Ps.SpsLen;
            Case.PpsLen = Ps.PpsLen;
            run_case(&Case, 0);
         }
      }
   }
}

/*
 * 写出的字节流里，起始码之后不该再有 00 00 00 至 00 00 02：出现的话说明该插的
 * 防竞争字节没插。解析时 nal_unescape 也核这一条，这里对两段的整段内容再扫一遍。
 */
static void
scan_nal (const uint8_t *Data, size_t Start, size_t Len, const char *Name)
{
   size_t J;

   /* 起始码本身是 00 00 00 01，从它之后扫。 */
   for (J = Start + VENC_BITS_START_CODE_LEN; J + 2u < Start + Len; J++) {
      if (Data[J] == 0x00u && Data[J + 1u] == 0x00u && Data[J + 2u] <= 0x02u) {
         printf("FAIL %s: unescaped %02X %02X %02X at %u\n", Name, Data[J],
                Data[J + 1u], Data[J + 2u], (uint32_t)J);
         failures++;
      }
   }
}

static void
test_escape_scan (void)
{
   static const uint32_t Sizes[][2] = {
      { 64u, 64u }, { 4096u, 2304u }, { 4094u, 2302u }, { 1920u, 1080u },
      { 66u, 66u }, { 1280u, 720u }
   };
   size_t I;
   uint8_t Buf[128];
   VENC_H264_PS Ps;

   for (I = 0u; I < sizeof(Sizes) / sizeof(Sizes[0]); I++) {
      CHECK(venc_h264_write_headers(Sizes[I][0], Sizes[I][1],
                                    VENC_H264_PROFILE_HIGH,
                                    VENC_H264_LEVEL_NONE, Buf, sizeof(Buf),
                                    &Ps, NULL) == VENC_H264_PS_OK);
      scan_nal(Buf, 0u, Ps.SpsLen, "SPS");
      scan_nal(Buf, Ps.SpsLen, Ps.PpsLen, "PPS");
   }
}

/* ===================== 拒绝 ===================== */

static uint32_t
expect_reject (uint32_t Width, uint32_t Height, uint32_t Profile, size_t Cap,
               uint32_t Code, const char *Field, uint32_t Value)
{
   uint8_t Buf[128];
   VENC_H264_PS Ps;
   VENC_H264_PS_ERROR Err;
   uint32_t Ret;

   memset(Buf, 0xAA, sizeof(Buf));
   memset(&Ps, 0xAA, sizeof(Ps));
   memset(&Err, 0xAA, sizeof(Err));
   Ret = venc_h264_write_headers(Width, Height, Profile, VENC_H264_LEVEL_NONE,
                                 Buf, Cap, &Ps, &Err);
   if (Ret != Code) {
      printf("FAIL expect %s got %s (%u)\n", venc_h264_ps_reason_name(Code),
             venc_h264_ps_reason_name(Ret), Ret);
      failures++;
   }
   CHECK(Err.Code == Ret);
   CHECK(Err.Field != NULL);
   CHECK(Err.Field != NULL && strcmp(Err.Field, Field) == 0);
   CHECK(Err.Value == Value);
   /* 拒绝之后 Ps 全为 0，调用方不会读到半份字段。 */
   CHECK(Ps.SpsLen == 0u && Ps.PpsLen == 0u && Ps.LevelIdc == 0u);
   return Ret;
}

static void
test_rejects (void)
{
   uint8_t Buf[128];
   VENC_H264_PS Ps;
   VENC_H264_PS_ERROR Err;

   expect_reject(0u, 144u, 66u, sizeof(Buf), VENC_H264_CFG_REJ_WIDTH_MIN,
                 "width", 0u);
   expect_reject(62u, 144u, 66u, sizeof(Buf), VENC_H264_CFG_REJ_WIDTH_MIN,
                 "width", 62u);
   expect_reject(63u, 144u, 66u, sizeof(Buf), VENC_H264_CFG_REJ_WIDTH_MIN,
                 "width", 63u);
   expect_reject(4097u, 144u, 66u, sizeof(Buf), VENC_H264_CFG_REJ_WIDTH_MAX,
                 "width", 4097u);
   expect_reject(176u, 0u, 66u, sizeof(Buf), VENC_H264_CFG_REJ_HEIGHT_MIN,
                 "height", 0u);
   expect_reject(176u, 63u, 66u, sizeof(Buf), VENC_H264_CFG_REJ_HEIGHT_MIN,
                 "height", 63u);
   expect_reject(176u, 2305u, 66u, sizeof(Buf), VENC_H264_CFG_REJ_HEIGHT_MAX,
                 "height", 2305u);
   expect_reject(65u, 144u, 66u, sizeof(Buf), VENC_H264_CFG_REJ_WIDTH_ODD,
                 "width", 65u);
   expect_reject(4095u, 144u, 66u, sizeof(Buf), VENC_H264_CFG_REJ_WIDTH_ODD,
                 "width", 4095u);
   expect_reject(176u, 65u, 66u, sizeof(Buf), VENC_H264_CFG_REJ_HEIGHT_ODD,
                 "height", 65u);
   expect_reject(176u, 144u, 0u, sizeof(Buf), VENC_H264_CFG_REJ_PROFILE,
                 "profile", 0u);
   expect_reject(176u, 144u, 65u, sizeof(Buf), VENC_H264_CFG_REJ_PROFILE,
                 "profile", 65u);
   expect_reject(176u, 144u, 78u, sizeof(Buf), VENC_H264_CFG_REJ_PROFILE,
                 "profile", 78u);
   expect_reject(176u, 144u, 101u, sizeof(Buf), VENC_H264_CFG_REJ_PROFILE,
                 "profile", 101u);

   /* 容量少一个字节：报出真实需要的字节数（176×144 的 66 是 13 + 8）。 */
   expect_reject(176u, 144u, 66u, 20u, VENC_H264_PS_REJ_BUFFER, "buffer", 21u);
   expect_reject(176u, 144u, 66u, 0u, VENC_H264_PS_REJ_BUFFER, "buffer", 21u);
   /* profile 100 的 SPS 多两个字节。 */
   expect_reject(176u, 144u, 100u, 21u, VENC_H264_PS_REJ_BUFFER, "buffer", 22u);

   /* 缓冲不写坏：失败时前面的字节留着，Len 报的是需要的长度。 */
   memset(Buf, 0xAA, sizeof(Buf));
   CHECK(venc_h264_write_headers(176u, 144u, 66u, VENC_H264_LEVEL_NONE, Buf,
                                 20u, &Ps, &Err) ==
         VENC_H264_PS_REJ_BUFFER);
   CHECK(Buf[19] != 0xAAu);
   CHECK(Buf[20] == 0xAAu);

   /* Ps、Err 都可以省：只写字节。 */
   memset(Buf, 0, sizeof(Buf));
   CHECK(venc_h264_write_headers(176u, 144u, 66u, VENC_H264_LEVEL_NONE, Buf,
                                 sizeof(Buf), NULL, NULL) == VENC_H264_PS_OK);
   CHECK(memcmp(Buf, sps_176x144_baseline, sizeof(sps_176x144_baseline)) == 0);

   /* 原因码的短名。 */
   CHECK(strcmp(venc_h264_ps_reason_name(VENC_H264_PS_OK), "OK") == 0);
   CHECK(strcmp(venc_h264_ps_reason_name(VENC_H264_CFG_REJ_WIDTH_MAX),
                "WIDTH_MAX") == 0);
   CHECK(strcmp(venc_h264_ps_reason_name(VENC_H264_PS_REJ_BUFFER), "BUFFER") ==
         0);
   CHECK(strcmp(venc_h264_ps_reason_name(VENC_H264_PS_REJ_TOTAL), "?") == 0);
   CHECK(strcmp(venc_h264_ps_reason_name(99u), "?") == 0);
}

/* ===================== 每帧的控制段与基础段 ===================== */

/*
 * 一帧的公共准备：布局、参数集、序列状态与各块缓冲的地址。地址取开发板上的
 * 第一块分配 0x10200000 与它之后的四块；预留区 [0x200000, 0x10200000) 在核对
 * 写表时传入，所以这些地址都在预留区之外。
 */
typedef struct TEST_FRAME {
   VENC_H264_LAYOUT  Layout;
   VENC_H264_PS      Ps;
   VENC_H264_SEQ     Seq;
   VENC_H264_FRAME   In;
   VENC_WTAB_PRIV    Priv;
   uint8_t           PsBuf[128];
} TEST_FRAME;

#define TEST_RESV_START  0x00200000ull
#define TEST_RESV_SIZE   0x10000000ull

static void
frame_setup (TEST_FRAME *T, uint32_t Width, uint32_t Height, uint32_t Profile,
             uint32_t Qp, uint32_t Type, uint32_t FrameNum, uint32_t PocLsb,
             uint32_t RecnIndex, uint32_t HeaderLen)
{
   memset(T, 0, sizeof(*T));

   /* 行距取按 16 对齐的宽：布局要求行距是 16 的倍数，66 这类宽度按 80 计。 */
   CHECK(venc_h264_layout(Width, Height, Profile,
                          (Width + 15u) & ~15u, &T->Layout, NULL) ==
         VENC_H264_LAYOUT_OK);
   CHECK(venc_h264_write_headers(Width, Height, Profile, VENC_H264_LEVEL_NONE,
                                 T->PsBuf,
                                 sizeof(T->PsBuf), &T->Ps, NULL) ==
         VENC_H264_PS_OK);

   T->Seq.FrameNum = FrameNum;
   T->Seq.PocLsb = PocLsb;
   T->Seq.IdrPicId = 1u;
   T->Seq.RecnIndex = RecnIndex;

   T->In.FrameType = Type;
   T->In.Qp = Qp;
   T->In.DeblockIdc = 0u;
   T->In.Layout = &T->Layout;
   T->In.Ps = &T->Ps;
   T->In.Seq = &T->Seq;
   T->In.SrcLuma = 0x10200000u;
   T->In.SrcChroma = 0x10200000u + (uint32_t)T->Layout.ChromaStart;
   T->In.Recn[0] = 0x11000000u;
   T->In.Recn[1] = 0x12000000u;
   T->In.Thumb[0] = 0x13000000u;
   T->In.Thumb[1] = 0x13800000u;
   T->In.Stream = 0x14000000u;
   T->In.StreamCap = (uint32_t)T->Layout.StreamMin;
   T->In.HeaderLen = HeaderLen;

   venc_wtab_init(&T->Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&T->In, &T->Priv, NULL) == VENC_H264_FRAME_OK);
}

/* 按偏移找一条条目；找不到时返回 NULL。 */
static const RKG_VID_REG_ENTRY *
frame_entry (const VENC_WTAB_PRIV *Priv, uint32_t Reg)
{
   uint32_t I;

   for (I = 0u; I < Priv->Count; I++) {
      if (Priv->Entry[I].Reg == Reg)
         return &Priv->Entry[I];
   }
   return NULL;
}

/*
 * 核一条普通条目的值与标志。Flags 必须是 0：不用的地址也按普通值写，不带地址
 * 标志，内核不会把它当地址检查。
 */
static void
check_value (const VENC_WTAB_PRIV *Priv, uint32_t Reg, uint32_t Want,
             const char *Name)
{
   const RKG_VID_REG_ENTRY *E = frame_entry(Priv, Reg);

   if (E == NULL) {
      printf("FAIL %s: 0x%04X missing\n", Name, Reg);
      failures++;
      return;
   }
   if (E->Value != Want || E->Flags != 0u) {
      printf("FAIL %s: 0x%04X = 0x%08X flags %u, want 0x%08X flags 0\n",
             Name, Reg, E->Value, E->Flags, Want);
      failures++;
   }
}

/* 核一条地址条目的值与标志。 */
static void
check_addr (const VENC_WTAB_PRIV *Priv, uint32_t Reg, uint32_t Want,
            const char *Name)
{
   const RKG_VID_REG_ENTRY *E = frame_entry(Priv, Reg);

   if (E == NULL) {
      printf("FAIL %s: 0x%04X missing\n", Name, Reg);
      failures++;
      return;
   }
   if (E->Value != Want || E->Flags != RKG_VID_REG_F_IOVA) {
      printf("FAIL %s: 0x%04X = 0x%08X flags %u, want 0x%08X flags 1\n",
             Name, Reg, E->Value, E->Flags, Want);
      failures++;
   }
}

/* 核一个 32 位寄存器里的一段字段。 */
static void
check_field (const VENC_WTAB_PRIV *Priv, uint32_t Reg, uint32_t Want,
             uint32_t Shift, uint32_t Mask, const char *Field)
{
   const RKG_VID_REG_ENTRY *E = frame_entry(Priv, Reg);
   uint32_t Got;

   if (E == NULL) {
      printf("FAIL %s: 0x%04X missing\n", Field, Reg);
      failures++;
      return;
   }
   Got = venc_reg_field_get(E->Value, Shift, Mask);
   if (Got != Want) {
      printf("FAIL %s: 0x%04X field %u = %u, want %u (reg 0x%08X)\n",
             Field, Reg, Shift, Got, Want, E->Value);
      failures++;
   }
}

/* 条目按偏移严格升序（因此也不重复）。 */
static void
check_sorted (const VENC_WTAB_PRIV *Priv, const char *Name)
{
   uint32_t I;

   for (I = 1u; I < Priv->Count; I++) {
      if (Priv->Entry[I - 1u].Reg >= Priv->Entry[I].Reg) {
         printf("FAIL %s: 0x%04X before 0x%04X\n", Name,
                Priv->Entry[I - 1u].Reg, Priv->Entry[I].Reg);
         failures++;
      }
   }
}

/* 带地址标志的条目没有 0：没用的地址按普通值写，所以不会出现 0 地址。 */
static void
check_no_zero_addr (const VENC_WTAB_PRIV *Priv, const char *Name)
{
   uint32_t I;

   for (I = 0u; I < Priv->Count; I++) {
      if ((Priv->Entry[I].Flags & RKG_VID_REG_F_IOVA) == 0u)
         continue;
      if (Priv->Entry[I].Value == 0u) {
         printf("FAIL %s: 0x%04X has zero address\n", Name,
                Priv->Entry[I].Reg);
         failures++;
      }
   }
}

/* 本帧的控制段与基础段加上 OSD 的八个地址，共 83 条；调优段的五段合计 1258 条
 * （分段见下文的调优段一节）。两半加起来是整张可写表 1341 条，内核的整表齐备一步
 * 要求整张都在。 */
#define TEST_FRAME_COUNT  83u
#define TEST_TUNE_COUNT   1258u

static void
test_frame_176x144_idr (void)
{
   TEST_FRAME T;
   VENC_WTAB_ERROR Err;
   uint32_t Header;

   frame_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE, 30u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   /* IDR 帧的码流开头已经写了 SPS 与 PPS：176×144 的 Baseline 是 13 + 8 字节。 */
   Header = T.Ps.SpsLen + T.Ps.PpsLen;
   CHECK(Header == 21u);
   frame_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE, 30u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, Header);

   CHECK(T.Priv.Count == TEST_FRAME_COUNT);
   check_sorted(&T.Priv, "176x144 IDR");
   check_no_zero_addr(&T.Priv, "176x144 IDR");

   /* 控制段：总线映射、读通道判定位、看门狗 50 毫秒 × 2320、功能使能。 */
   check_value(&T.Priv, 0x0030u, 0x08007000u, "bus.map");
   check_value(&T.Priv, 0x0034u, 0x00000080u, "bus.cfg");
   check_value(&T.Priv, 0x0038u, 50u * 2320u, "watchdog");
   check_value(&T.Priv, 0x003Cu, 0u, "qos");
   check_value(&T.Priv, 0x0040u, 0u, "qos.period");
   check_value(&T.Priv, 0x0044u, 0u, "qos.low");
   check_value(&T.Priv, 0x0048u, 0u, "qos.mid");
   check_value(&T.Priv, 0x004Cu, 0u, "qos.high");
   check_value(&T.Priv, 0x0050u, 0u, "idle");
   check_value(&T.Priv, 0x0054u, 0x00000007u, "func");
   check_value(&T.Priv, 0x0058u, 0u, "rdo.cg");
   check_value(&T.Priv, 0x005Cu, 0u, "core");

   /* 地址：输入三笔、重建写两份、参考读两份（IDR 指本帧）、缩略帧两份、
    * 码流的四笔。体 = 头 + 8192（176×144 的 FBC 头）。 */
   check_addr(&T.Priv, 0x0280u, 0x10200000u, "src.luma");
   check_addr(&T.Priv, 0x0284u, 0x10200000u + 25344u, "src.chroma");
   check_addr(&T.Priv, 0x0288u, 0x10200000u + 25344u, "src.chroma2");
   check_addr(&T.Priv, 0x028Cu, 0x11000000u, "rec.write.hdr");
   check_addr(&T.Priv, 0x0290u, 0x11002000u, "rec.write.body");
   check_addr(&T.Priv, 0x0294u, 0x11000000u, "ref.read.hdr");
   check_addr(&T.Priv, 0x0298u, 0x11002000u, "ref.read.body");
   check_value(&T.Priv, 0x029Cu, 0u, "cmv.write");
   check_value(&T.Priv, 0x02A0u, 0u, "cmv.read");
   check_addr(&T.Priv, 0x02A4u, 0x13000000u, "thumb.write");
   check_addr(&T.Priv, 0x02A8u, 0x13000000u, "thumb.read");
   check_value(&T.Priv, 0x02ACu, 0u, "mei.write");
   check_addr(&T.Priv, 0x02B0u, 0x14000000u + 103552u - 1u, "stream.top");
   check_addr(&T.Priv, 0x02B4u, 0x14000000u, "stream.bottom");
   check_addr(&T.Priv, 0x02B8u, 0x14000000u, "stream.read");
   check_addr(&T.Priv, 0x02BCu, 0x14000000u + 21u, "stream.start");
   check_value(&T.Priv, 0x02C0u, 0u, "lpf.write");
   check_value(&T.Priv, 0x02C4u, 0u, "lpf.read");
   check_value(&T.Priv, 0x02C8u, 0u, "roi");
   check_value(&T.Priv, 0x02CCu, 0u, "roi.qp");
   check_value(&T.Priv, 0x02D0u, 0u, "roi.amv");
   check_value(&T.Priv, 0x02D4u, 0u, "roi.mv");
   check_value(&T.Priv, 0x02D8u, 0u, "ebuf.top");
   check_value(&T.Priv, 0x02DCu, 0u, "ebuf.bottom");

   /* 语法、尺寸与填充、输入格式、行距。 */
   check_value(&T.Priv, 0x0300u, 0x00001E14u, "syn");
   check_value(&T.Priv, 0x0310u, 0x00110015u, "size");
   check_value(&T.Priv, 0x0314u, 0u, "fill");
   check_value(&T.Priv, 0x0318u, 0x000000D8u, "src.fmt");
   check_value(&T.Priv, 0x031Cu, 0u, "csc.y");
   check_value(&T.Priv, 0x0320u, 0u, "csc.u");
   check_value(&T.Priv, 0x0324u, 0u, "csc.v");
   check_value(&T.Priv, 0x0328u, 0u, "csc.offset");
   check_value(&T.Priv, 0x032Cu, 0u, "src.proc");
   check_value(&T.Priv, 0x0330u, 0u, "pic.offset");
   check_value(&T.Priv, 0x0334u, 176u, "stride.y");
   check_value(&T.Priv, 0x0338u, 176u, "stride.c");

   /* 固定 QP：码率控制不开，QP 的上下限都是 30，目标位数 0；一片。 */
   check_value(&T.Priv, 0x0350u, 0u, "rc");
   check_value(&T.Priv, 0x0354u, 0x79E00000u, "rc.qp");
   check_value(&T.Priv, 0x0358u, 0u, "rc.target");
   check_value(&T.Priv, 0x0360u, 0u, "slice.split");
   check_value(&T.Priv, 0x0364u, 0u, "slice.bytes");
   check_value(&T.Priv, 0x0368u, 0u, "slice.ctus");

   /* 运动搜索：5 × 4 个 4 像素块、细搜索 7 × 5；level 1.1 的矢量上限 1；
    * I 帧的预测范围 0；缓存 3 列 × 9 行，首行窗口 3 列。 */
   check_value(&T.Priv, 0x0370u, 0x00002F45u, "me.range");
   check_value(&T.Priv, 0x0374u, 0x00090000u, "me.cfg");
   check_field(&T.Priv, 0x0378u, 27u, VENC_580_ME_CACHE_RAMA_MAX_SHIFT,
               VENC_580_ME_CACHE_RAMA_MAX_MASK, "me.rama.max");
   check_field(&T.Priv, 0x0378u, 9u, VENC_580_ME_CACHE_RAMA_H_SHIFT,
               VENC_580_ME_CACHE_RAMA_H_MASK, "me.rama.h");
   check_field(&T.Priv, 0x0378u, 3u, VENC_580_ME_CACHE_LINEBUF_W_SHIFT,
               VENC_580_ME_CACHE_LINEBUF_W_MASK, "me.linebuf");
   check_field(&T.Priv, 0x0378u, 0u, VENC_580_ME_CACHE_L2_TAG_SHIFT,
               VENC_580_ME_CACHE_L2_TAG_MASK, "me.l2.tag");
   check_value(&T.Priv, 0x0380u, 0u, "gmv");
   check_value(&T.Priv, 0x0390u, 0u, "roi.en");

   /* Baseline：矩形块与 CAVLC 的限制置 1；帧内代价 9 与 63。 */
   check_value(&T.Priv, 0x03A0u, 0x0008A01Bu, "rdo");
   check_value(&T.Priv, 0x03A4u, 0x003F0009u, "intra.cost");

   /* 片头：参考标志 3、类型 5（IDR）；0x3B4、0x3B8 取自参数集；片类型 2（I）；
    * 帧号 0、idr_pic_id 1、POC 0；去块全开；厂商的 sli_crs_en 置 1。 */
   check_value(&T.Priv, 0x03B0u, 0x00000017u, "nal");
   check_value(&T.Priv, 0x03B4u, 0x0000019Cu, "sps");
   check_value(&T.Priv, 0x03B8u, 0x01000D00u, "pps");
   check_value(&T.Priv, 0x03BCu, 0x00000002u, "slice");
   check_value(&T.Priv, 0x03C0u, 0x00000001u, "slice.id");
   check_value(&T.Priv, 0x03C4u, 0u, "slice.ref");
   check_value(&T.Priv, 0x03C8u, 0u, "mark0");
   check_value(&T.Priv, 0x03CCu, 0u, "mark1");
   check_value(&T.Priv, 0x03D0u, 0u, "mark2");
   check_value(&T.Priv, 0x03D4u, 0u, "mark.hevc");
   check_value(&T.Priv, 0x03D8u, 0u, "long.ref0");
   check_value(&T.Priv, 0x03DCu, 0u, "long.ref1");
   check_value(&T.Priv, 0x03F0u, 0x80000000u, "slice.cfg");
   check_value(&T.Priv, 0x03F4u, 0u, "tile");

   /* OSD 的八个地址不用，按普通值 0 写。 */
   check_value(&T.Priv, 0x3050u, 0u, "osd0");
   check_value(&T.Priv, 0x3054u, 0u, "osd1");
   check_value(&T.Priv, 0x3058u, 0u, "osd2");
   check_value(&T.Priv, 0x305Cu, 0u, "osd3");
   check_value(&T.Priv, 0x3060u, 0u, "osd4");
   check_value(&T.Priv, 0x3064u, 0u, "osd5");
   check_value(&T.Priv, 0x3068u, 0u, "osd6");
   check_value(&T.Priv, 0x306Cu, 0u, "osd7");

   /* 控制段与基础段只有 83 条，离整表还差码率、参数、RDO、缩放与 OSD 的其余偏移
    * （共 1258 条）：内核的整表齐备一步按原因码 3 拒绝，报第一个缺的 0x1000。 */
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_wtab_finish(&T.Priv, TEST_RESV_START, TEST_RESV_SIZE, &Err) ==
         VENC_WTAB_REJ_FORMAT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "entry.full_table") == 0);
   CHECK(Err.Reg == 0x1000u);
   CHECK(Err.Value == 0xFFFFFFFFu);

   /* 接上调优段凑成整表（1341 条）：整份表过内核的规则，排序之后核对，预留区
    * 之外。 */
   CHECK(venc_h264_tune_wtab(&T.In, &T.Priv, NULL) == VENC_H264_TUNE_OK);
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_wtab_finish(&T.Priv, TEST_RESV_START, TEST_RESV_SIZE, &Err) ==
         VENC_WTAB_OK);
   CHECK(T.Priv.Count == TEST_FRAME_COUNT + TEST_TUNE_COUNT);

   /* 原因码的短名。 */
   CHECK(strcmp(venc_h264_frame_reason_name(VENC_H264_FRAME_OK), "OK") == 0);
   CHECK(strcmp(venc_h264_frame_reason_name(VENC_H264_FRAME_REJ_QP), "QP") ==
         0);
   CHECK(strcmp(venc_h264_frame_reason_name(VENC_H264_FRAME_REJ_TOTAL), "?") ==
         0);
   CHECK(strcmp(venc_h264_frame_reason_name(99u), "?") == 0);
}

static void
test_frame_176x144_p (void)
{
   TEST_FRAME T;

   /* 第一个 P 帧：帧号 1、POC 2，写第二份重建帧、读第一份；码流开头没有参数集。 */
   frame_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE, 30u,
               VENC_H264_FRAME_P, 1u, 2u, 1u, 0u);

   CHECK(T.Priv.Count == TEST_FRAME_COUNT);
   check_sorted(&T.Priv, "176x144 P");
   check_no_zero_addr(&T.Priv, "176x144 P");

   /* 重建写第二份、参考读第一份；缩略帧同样交换。 */
   check_addr(&T.Priv, 0x028Cu, 0x12000000u, "rec.write.hdr");
   check_addr(&T.Priv, 0x0290u, 0x12002000u, "rec.write.body");
   check_addr(&T.Priv, 0x0294u, 0x11000000u, "ref.read.hdr");
   check_addr(&T.Priv, 0x0298u, 0x11002000u, "ref.read.body");
   check_addr(&T.Priv, 0x02A4u, 0x13800000u, "thumb.write");
   check_addr(&T.Priv, 0x02A8u, 0x13000000u, "thumb.read");
   check_addr(&T.Priv, 0x02BCu, 0x14000000u, "stream.start");

   /* 片头：类型 1（P 片）、帧号 1、POC 2；P 片的 idr_pic_id 写全 1。 */
   check_value(&T.Priv, 0x03B0u, 0x00000007u, "nal");
   check_value(&T.Priv, 0x03BCu, 0x00010000u, "slice");
   check_value(&T.Priv, 0x03C0u, 0x0002FFFFu, "slice.id");

   /* P 帧的预测运动矢量范围 5 × 5，其余与 IDR 相同。 */
   check_value(&T.Priv, 0x0374u, 0x00090505u, "me.cfg");
   check_value(&T.Priv, 0x0300u, 0x00001E14u, "syn");
   check_value(&T.Priv, 0x0354u, 0x79E00000u, "rc.qp");
   check_value(&T.Priv, 0x03B8u, 0x01000D00u, "pps");
   check_value(&T.Priv, 0x03A0u, 0x0008A01Bu, "rdo");
}

static void
test_frame_1920x1080_crop (void)
{
   TEST_FRAME T;
   uint32_t Header;

   frame_setup(&T, 1920u, 1080u, VENC_H264_PROFILE_HIGH, 26u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   /* 1080 按 16 对齐成 1088，裁剪的单位是 2 像素，所以下边裁 4。 */
   CHECK(T.Ps.CropBottom == 4u);
   CHECK(T.Ps.CropRight == 0u);
   Header = T.Ps.SpsLen + T.Ps.PpsLen;
   frame_setup(&T, 1920u, 1080u, VENC_H264_PROFILE_HIGH, 26u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, Header);

   CHECK(T.Priv.Count == TEST_FRAME_COUNT);
   check_sorted(&T.Priv, "1920x1080 IDR");
   check_no_zero_addr(&T.Priv, "1920x1080 IDR");

   /* 尺寸 240 × 136 个 8 像素块减一，填充 8 行；QP 26。 */
   check_value(&T.Priv, 0x0310u, 0x008700EFu, "size");
   check_value(&T.Priv, 0x0314u, 0x00080000u, "fill");
   check_value(&T.Priv, 0x0300u, 0x00001A14u, "syn");
   check_value(&T.Priv, 0x0334u, 1920u, "stride.y");
   check_value(&T.Priv, 0x0338u, 1920u, "stride.c");
   check_value(&T.Priv, 0x0354u, 0x69A00000u, "rc.qp");

   /* 运动搜索：11 × 7 个 4 像素块；level 4.0 的矢量上限 2；缓存 30 列 × 15 行。 */
   check_value(&T.Priv, 0x0370u, 0x00002F7Bu, "me.range");
   check_value(&T.Priv, 0x0374u, 0x000A0000u, "me.cfg");
   check_field(&T.Priv, 0x0378u, 427u, VENC_580_ME_CACHE_RAMA_MAX_SHIFT,
               VENC_580_ME_CACHE_RAMA_MAX_MASK, "me.rama.max");
   check_field(&T.Priv, 0x0378u, 15u, VENC_580_ME_CACHE_RAMA_H_SHIFT,
               VENC_580_ME_CACHE_RAMA_H_MASK, "me.rama.h");
   check_field(&T.Priv, 0x0378u, 30u, VENC_580_ME_CACHE_LINEBUF_W_SHIFT,
               VENC_580_ME_CACHE_LINEBUF_W_MASK, "me.linebuf");

   /* High：不用矩形块、不用 VLC 限制；参数集的 0x3B8 带 8x8 变换。 */
   check_value(&T.Priv, 0x03A0u, 0x0008A012u, "rdo");
   check_value(&T.Priv, 0x03B8u, 0x01000D03u, "pps");
   check_value(&T.Priv, 0x03B4u, 0x0000019Cu, "sps");

   /* 重建写的体 = 头 + 40960（1920×1080 的 FBC 头）。 */
   check_addr(&T.Priv, 0x0290u, 0x1100A000u, "rec.write.body");
   check_addr(&T.Priv, 0x0298u, 0x1100A000u, "ref.read.body");
}

static void
test_frame_4096x2304 (void)
{
   TEST_FRAME T;

   /* 尺寸的上限：看门狗的时限升到 200 毫秒；去块号 1 落在片头的 11:13 位。 */
   frame_setup(&T, 4096u, 2304u, VENC_H264_PROFILE_HIGH, 51u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   T.In.HeaderLen = T.Ps.SpsLen + T.Ps.PpsLen;
   T.In.DeblockIdc = 1u;
   venc_wtab_init(&T.Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&T.In, &T.Priv, NULL) == VENC_H264_FRAME_OK);

   CHECK(T.Priv.Count == TEST_FRAME_COUNT);
   check_value(&T.Priv, 0x0038u, 200u * 2320u, "watchdog");
   check_value(&T.Priv, 0x0310u, 0x011F01FFu, "size");
   check_value(&T.Priv, 0x0314u, 0u, "fill");
   check_value(&T.Priv, 0x0354u, 0xCF300000u, "rc.qp");
   check_field(&T.Priv, 0x03C4u, 1u, VENC_580_SLICE_REF_DEBLOCK_IDC_SHIFT,
               VENC_580_SLICE_REF_DEBLOCK_IDC_MASK, "deblock.idc");
   check_field(&T.Priv, 0x03C4u, 0u, VENC_580_SLICE_REF_BETA_OFFSET_SHIFT,
               VENC_580_SLICE_REF_BETA_OFFSET_MASK, "deblock.beta");
   check_field(&T.Priv, 0x03C4u, 0u, VENC_580_SLICE_REF_ALPHA_OFFSET_SHIFT,
               VENC_580_SLICE_REF_ALPHA_OFFSET_MASK, "deblock.alpha");
   check_value(&T.Priv, 0x03BCu, 0x00000002u, "slice");
}

/* 66×66：5×5 个宏块，一档的 49 个宏块与 99 个都装得下，选到 level 1.0；行距按 16
 * 对齐成 80，右、下各裁 7 个 2 像素单位；垂直的搜索上限只有 12 个 4 像素块。 */
static void
test_frame_66x66_level10 (void)
{
   TEST_FRAME T;
   uint32_t Header;

   frame_setup(&T, 66u, 66u, VENC_H264_PROFILE_BASELINE, 20u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   CHECK(T.Ps.LevelIdc == 10u);
   CHECK(T.Ps.CropRight == 7u);
   CHECK(T.Ps.CropBottom == 7u);
   CHECK(T.Ps.SpsLen == 15u);
   Header = T.Ps.SpsLen + T.Ps.PpsLen;
   frame_setup(&T, 66u, 66u, VENC_H264_PROFILE_BASELINE, 20u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, Header);

   CHECK(T.Priv.Count == TEST_FRAME_COUNT);
   check_sorted(&T.Priv, "66x66 IDR");
   check_no_zero_addr(&T.Priv, "66x66 IDR");

   /* 控制段：80 × 80 的对齐像素数落在 50 毫秒档。 */
   check_value(&T.Priv, 0x0038u, 50u * 2320u, "watchdog");

   /* 尺寸 10 × 10 个 8 像素块减一，裁掉的 14 行与列进填充；QP 20。 */
   check_value(&T.Priv, 0x0310u, 0x00090009u, "size");
   check_value(&T.Priv, 0x0314u, 0x000E000Eu, "fill");
   check_value(&T.Priv, 0x0300u, 0x00001414u, "syn");
   check_value(&T.Priv, 0x0334u, 80u, "stride.y");
   check_value(&T.Priv, 0x0338u, 80u, "stride.c");
   check_value(&T.Priv, 0x0354u, 0x51400000u, "rc.qp");

   /* 运动搜索：垂直按 level 1.0 的上限取 12 个 4 像素块，再按图像收缩成 2 × 3；
    * level 1.0 的矢量上限 0；缓存 14 列 × 7 行、行缓冲宽 2 列。 */
   check_value(&T.Priv, 0x0370u, 0x00002F32u, "me.range");
   check_value(&T.Priv, 0x0374u, 0x00080000u, "me.cfg");
   check_field(&T.Priv, 0x0378u, 14u, VENC_580_ME_CACHE_RAMA_MAX_SHIFT,
               VENC_580_ME_CACHE_RAMA_MAX_MASK, "me.rama.max");
   check_field(&T.Priv, 0x0378u, 7u, VENC_580_ME_CACHE_RAMA_H_SHIFT,
               VENC_580_ME_CACHE_RAMA_H_MASK, "me.rama.h");
   check_field(&T.Priv, 0x0378u, 2u, VENC_580_ME_CACHE_LINEBUF_W_SHIFT,
               VENC_580_ME_CACHE_LINEBUF_W_MASK, "me.linebuf");

   /* 色度起点按对齐后的 80 行算；FBC 头按 8 KiB 对齐；码流从参数集之后写。 */
   check_addr(&T.Priv, 0x0284u, 0x10200000u + 6400u, "src.chroma");
   check_addr(&T.Priv, 0x0290u, 0x11002000u, "rec.write.body");
   check_addr(&T.Priv, 0x02BCu, 0x14000000u + Header, "stream.start");

   /* Baseline 的模式判决与 176×144 相同，与尺寸无关。 */
   check_value(&T.Priv, 0x03A0u, 0x0008A01Bu, "rdo");
   check_value(&T.Priv, 0x03A4u, 0x003F0009u, "intra.cost");
}

/* 2048×1080：对齐后 2048 × 1088 超过 1920 × 1088、不超过 2560 × 1440，看门狗是
 * 100 毫秒档；4.2 档；去块号 2 只在片边界关。 */
static void
test_frame_2048x1080_100ms (void)
{
   TEST_FRAME T;
   uint32_t Header;

   frame_setup(&T, 2048u, 1080u, VENC_H264_PROFILE_HIGH, 26u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   CHECK(T.Ps.LevelIdc == 42u);
   Header = T.Ps.SpsLen + T.Ps.PpsLen;
   frame_setup(&T, 2048u, 1080u, VENC_H264_PROFILE_HIGH, 26u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, Header);
   T.In.DeblockIdc = 2u;
   venc_wtab_init(&T.Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&T.In, &T.Priv, NULL) == VENC_H264_FRAME_OK);

   CHECK(T.Priv.Count == TEST_FRAME_COUNT);
   check_sorted(&T.Priv, "2048x1080 IDR");
   check_no_zero_addr(&T.Priv, "2048x1080 IDR");

   check_value(&T.Priv, 0x0038u, 100u * 2320u, "watchdog");
   check_value(&T.Priv, 0x0310u, 0x008700FFu, "size");
   check_value(&T.Priv, 0x0314u, 0x00080000u, "fill");
   check_value(&T.Priv, 0x0334u, 2048u, "stride.y");
   check_field(&T.Priv, 0x03C4u, 2u, VENC_580_SLICE_REF_DEBLOCK_IDC_SHIFT,
               VENC_580_SLICE_REF_DEBLOCK_IDC_MASK, "deblock.idc");

   /* 运动搜索的范围与 1920×1080 相同（11 × 7 块）；行缓冲宽 32 列，缓存 455 项。 */
   check_value(&T.Priv, 0x0370u, 0x00002F7Bu, "me.range");
   check_value(&T.Priv, 0x0374u, 0x000A0000u, "me.cfg");
   check_field(&T.Priv, 0x0378u, 455u, VENC_580_ME_CACHE_RAMA_MAX_SHIFT,
               VENC_580_ME_CACHE_RAMA_MAX_MASK, "me.rama.max");
   check_field(&T.Priv, 0x0378u, 15u, VENC_580_ME_CACHE_RAMA_H_SHIFT,
               VENC_580_ME_CACHE_RAMA_H_MASK, "me.rama.h");
   check_field(&T.Priv, 0x0378u, 32u, VENC_580_ME_CACHE_LINEBUF_W_SHIFT,
               VENC_580_ME_CACHE_LINEBUF_W_MASK, "me.linebuf");

   /* High：不用矩形块与 VLC 限制，0x3B8 带 8x8 变换；重建帧的体在 40 KiB 之后。 */
   check_value(&T.Priv, 0x03A0u, 0x0008A012u, "rdo");
   check_value(&T.Priv, 0x03B8u, 0x01000D03u, "pps");
   check_addr(&T.Priv, 0x0290u, 0x1100A000u, "rec.write.body");
   check_addr(&T.Priv, 0x02BCu, 0x14000000u + Header, "stream.start");
}

/* 去块的两个偏移：0 是缺省，-6 与 6 是补码的 0xA 与 0x6，落在 6:3 与 10:7。 */
static void
test_frame_deblock_offsets (void)
{
   TEST_FRAME T;

   frame_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE, 30u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, 21u);
   check_value(&T.Priv, 0x03C4u, 0u, "slice.ref");

   T.In.DeblockBeta = -6;
   T.In.DeblockAlpha = 6;
   venc_wtab_init(&T.Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&T.In, &T.Priv, NULL) == VENC_H264_FRAME_OK);
   check_value(&T.Priv, 0x03C4u, 0x00000350u, "slice.ref");
}

/* 入参的拒绝：原因码、字段名与取值。 */
static void
expect_frame_reject (TEST_FRAME *T, uint32_t Code, const char *Field,
                     uint32_t Value)
{
   VENC_H264_FRAME_ERROR Err;
   uint32_t Ret;

   memset(&Err, 0xAA, sizeof(Err));
   Ret = venc_h264_frame_wtab(&T->In, &T->Priv, &Err);
   if (Ret != Code) {
      printf("FAIL expect %s got %s (%u)\n", venc_h264_frame_reason_name(Code),
             venc_h264_frame_reason_name(Ret), Ret);
      failures++;
   }
   CHECK(Err.Code == Ret);
   CHECK(Err.Field != NULL);
   if ((Err.Field != NULL) && (Field != NULL))
      CHECK(strcmp(Err.Field, Field) == 0);
   CHECK(Err.Value == Value);
}

static void
test_frame_rejects (void)
{
   TEST_FRAME T;

   frame_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE, 30u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, 21u);

   /* 帧类型、QP、去块号与重建帧的编号越界。 */
   T.In.FrameType = 3u;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_TYPE, "frame.type", 3u);
   T.In.FrameType = VENC_H264_FRAME_IDR;

   T.In.Qp = 52u;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_QP, "qp", 52u);
   T.In.Qp = 63u;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_QP, "qp", 63u);

   /* QP 0 是合法的下界：0x300 与 0x354 的 QP 字段都是 0。 */
   T.In.Qp = 0u;
   venc_wtab_init(&T.Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&T.In, &T.Priv, NULL) == VENC_H264_FRAME_OK);
   check_field(&T.Priv, 0x0300u, 0u, VENC_580_SYN_QP_SHIFT,
               VENC_580_SYN_QP_MASK, "syn.qp");
   check_value(&T.Priv, 0x0354u, 0u, "rc.qp");
   T.In.Qp = 30u;

   T.In.DeblockIdc = 3u;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_DEBLOCK, "deblock.idc", 3u);
   T.In.DeblockIdc = 0u;

   /* 两个偏移的四位补码只到 -6～6：-7 与 7 越界。 */
   T.In.DeblockBeta = -7;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_DEBLOCK, "deblock.beta",
                       (uint32_t)-7);
   T.In.DeblockBeta = 0;
   T.In.DeblockAlpha = 7;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_DEBLOCK, "deblock.alpha", 7u);
   T.In.DeblockAlpha = 0;

   T.Seq.RecnIndex = 2u;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_RECN, "seq.recn", 2u);
   T.Seq.RecnIndex = 0u;

   /* 16 位的序列字段装不下。 */
   T.Seq.FrameNum = 0x10000u;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_SEQ, "seq.frame_num", 0x10000u);
   T.Seq.FrameNum = 0u;

   T.Seq.PocLsb = 0x10000u;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_SEQ, "seq.poc_lsb", 0x10000u);
   T.Seq.PocLsb = 0u;

   T.Seq.IdrPicId = 0x10000u;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_SEQ, "seq.idr_pic_id",
                       0x10000u);
   T.Seq.IdrPicId = 1u;

   /* 码流：容量为 0、上界越过 4 GiB。 */
   T.In.StreamCap = 0u;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_STREAM, "stream.cap", 0u);
   T.In.StreamCap = 103552u;

   T.In.Stream = 0xFFFFFF00u;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_STREAM, "stream.cap", 103552u);
   T.In.Stream = 0x14000000u;

   /* 地址加上一段长度越过 4 GiB：重建帧的体与码流的写起点。 */
   T.In.Recn[0] = 0xFFFFFFF0u;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_ADDRESS, "recn.write",
                       0xFFFFFFF0u);
   T.In.Recn[0] = 0x11000000u;

   T.In.Stream = 0xFFFFFFF0u;
   T.In.StreamCap = 16u;
   T.In.HeaderLen = 0x20u;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_ADDRESS, "stream.start",
                       0xFFFFFFF0u);
   T.In.Stream = 0x14000000u;
   T.In.StreamCap = 103552u;
   T.In.HeaderLen = 21u;

   /* 入参的指针为空：布局、参数集与序列状态三份都不能省。 */
   T.In.Layout = NULL;
   expect_frame_reject(&T, VENC_H264_FRAME_REJ_INPUT, "layout", 0u);
   T.In.Layout = &T.Layout;

   {
      const VENC_H264_PS *Ps = T.In.Ps;

      T.In.Ps = NULL;
      expect_frame_reject(&T, VENC_H264_FRAME_REJ_INPUT, "ps", 0u);
      T.In.Ps = Ps;
   }

   /* 表满：先塞满到 2048 条，再追加一条。 */
   {
      VENC_H264_FRAME_ERROR Err;
      uint32_t I;

      for (I = 0u; I < VENC_WTAB_MAX_ENTRIES; I++)
         venc_wtab_add(&T.Priv, (uint16_t)(0x280u + (I % 24u) * 4u), 0u, NULL);
      T.Priv.Count = VENC_WTAB_MAX_ENTRIES;
      memset(&Err, 0, sizeof(Err));
      CHECK(venc_h264_frame_wtab(&T.In, &T.Priv, &Err) ==
            VENC_H264_FRAME_REJ_BUFFER);
      CHECK(Err.Field != NULL && strcmp(Err.Field, "table") == 0);
      CHECK(Err.Value == VENC_WTAB_MAX_ENTRIES);
   }
}

/*
 * 0x03C4、0x03C8、0x03CC、0x03D0 参考列表 0 修改与参考标记（MMCO）：
 * - RefMark 为 NULL 与全 0 产生逐字节相同的写表；
 * - L1T1 IDR（long_term_reference_flag = 1）写 0x03C8 bit1；
 * - L1T1 P（{idc=2, pic_num=0} + MMCO [4:1, 6:0]）写 0x03C4 与 0x03C8；
 * - 3 条 MMCO [2:1, 4:2, 6:1] + {idc=2, pic_num=1} 写 0x03C4、0x03C8 与 0x03CC；
 * - MMCO 3 带 LtIdx 写 0x03D0 的三个 4 位字段；
 * - L1T2 T1 非参考 P（NonRef=1 + L0 修改，Adaptive=0）只写 0x03C4、0x03C8 为 0；
 * - 非法组合（IDR 带 L0 修改、IDR 带 Adaptive、非参考带 Adaptive、超 3 条、非法 op、
 *   MMCO 3 的 LtIdx 越界、Param 超 16 位）按 VENC_H264_FRAME_REJ_REFMARK 拒绝。
 */
static void
test_frame_refmark (void)
{
   TEST_FRAME A, B;
   VENC_H264_REFMARK Rm;

   CHECK(strcmp(venc_h264_frame_reason_name(VENC_H264_FRAME_REJ_REFMARK),
                "REFMARK") == 0);

   /* RefMark == NULL 与全 0 RefMark：IDR 与 P 帧写表逐字节相同。 */
   memset(&Rm, 0, sizeof(Rm));
   frame_setup(&A, 176u, 144u, VENC_H264_PROFILE_HIGH, 26u,
               VENC_H264_FRAME_P, 1u, 2u, 0u, 0u);
   frame_setup(&B, 176u, 144u, VENC_H264_PROFILE_HIGH, 26u,
               VENC_H264_FRAME_P, 1u, 2u, 0u, 0u);
   B.In.RefMark = &Rm;
   venc_wtab_init(&B.Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&B.In, &B.Priv, NULL) == VENC_H264_FRAME_OK);
   CHECK(memcmp(&A.Priv, &B.Priv, sizeof(A.Priv)) == 0);

   /* L1T1 IDR：no_output_of_prior_pics_flag=0，long_term_reference_flag=1。 */
   memset(&Rm, 0, sizeof(Rm));
   Rm.LongTermReferenceFlag = 1u;
   frame_setup(&A, 176u, 144u, VENC_H264_PROFILE_HIGH, 26u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, 21u);
   A.In.RefMark = &Rm;
   venc_wtab_init(&A.Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&A.In, &A.Priv, NULL) == VENC_H264_FRAME_OK);
   check_value(&A.Priv, 0x03C4u, 0x00000000u, "rm.idr.sli2");
   check_value(&A.Priv, 0x03C8u, 0x00000002u, "rm.idr.mark0");
   check_value(&A.Priv, 0x03CCu, 0x00000000u, "rm.idr.mark1");
   check_value(&A.Priv, 0x03D0u, 0x00000000u, "rm.idr.mark2");

   /* L1T1 P（Chromium h264d.cc 常见 2 条 MMCO：[4:1, 6:0] + L0 mod {idc=2, num=0}）：
    * 0x03C4: rodr_pic_idx=2([1:0]), ref_list0_rodr=1([2]), rodr_pic_num=0([31:16]) = 0x00000006；
    * 0x03C8: arpm=1([2]), mmco4_pre=0([3]), op0=4([6:4]), arg0=1([22:7]), op1=6([25:23])
    *       = (1<<2) | (4<<4) | (1<<7) | (6<<23) = 0x030000C4；
    * 0x03CC: arg1=0([15:0]), arg2=0([31:16]) = 0；0x03D0 = 0。 */
   memset(&Rm, 0, sizeof(Rm));
   Rm.L0Mod.Flag = 1u;
   Rm.L0Mod.Idc = 2u;
   Rm.L0Mod.Num = 0u;
   Rm.Adaptive = 1u;
   Rm.MmcoCount = 2u;
   Rm.Mmco[0].Op = 4u;
   Rm.Mmco[0].Param = 1u;
   Rm.Mmco[1].Op = 6u;
   Rm.Mmco[1].Param = 0u;
   frame_setup(&A, 176u, 144u, VENC_H264_PROFILE_HIGH, 26u,
               VENC_H264_FRAME_P, 1u, 2u, 0u, 0u);
   A.In.RefMark = &Rm;
   venc_wtab_init(&A.Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&A.In, &A.Priv, NULL) == VENC_H264_FRAME_OK);
   check_value(&A.Priv, 0x03C4u, 0x00000006u, "rm.l1t1p.sli2");
   check_value(&A.Priv, 0x03C8u, 0x030000C4u, "rm.l1t1p.mark0");
   check_value(&A.Priv, 0x03CCu, 0x00000000u, "rm.l1t1p.mark1");
   check_value(&A.Priv, 0x03D0u, 0x00000000u, "rm.l1t1p.mark2");

   /* 合并去块偏移与 L0 修改：beta=-6(0xA<<3=0x50)、alpha=6(0x6<<7=0x300)、
    * deblock_idc=2(2<<11=0x1000)、rodr={idc=2, num=5} -> 0x00051356。 */
   A.In.DeblockIdc = 2u;
   A.In.DeblockBeta = -6;
   A.In.DeblockAlpha = 6;
   Rm.L0Mod.Num = 5u;
   venc_wtab_init(&A.Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&A.In, &A.Priv, NULL) == VENC_H264_FRAME_OK);
   check_value(&A.Priv, 0x03C4u, 0x00051356u, "rm.deblock.sli2");

   /* 3 条 MMCO（Chromium quirk：[2:1, 4:2, 6:1]）+ {idc=2, num=1}：
    * 0x03C4: (1<<16) | (1<<2) | 2 = 0x00010006；
    * 0x03C8: (1<<2) | (2<<4) | (1<<7) | (4<<23) | (6<<26) = 0x1A0000A4；
    * 0x03CC: (2<<0) | (1<<16) = 0x00010002。 */
   memset(&Rm, 0, sizeof(Rm));
   Rm.L0Mod.Flag = 1u;
   Rm.L0Mod.Idc = 2u;
   Rm.L0Mod.Num = 1u;
   Rm.Adaptive = 1u;
   Rm.MmcoCount = 3u;
   Rm.Mmco[0].Op = 2u;
   Rm.Mmco[0].Param = 1u;
   Rm.Mmco[1].Op = 4u;
   Rm.Mmco[1].Param = 2u;
   Rm.Mmco[2].Op = 6u;
   Rm.Mmco[2].Param = 1u;
   frame_setup(&A, 176u, 144u, VENC_H264_PROFILE_HIGH, 26u,
               VENC_H264_FRAME_P, 3u, 6u, 0u, 0u);
   A.In.RefMark = &Rm;
   venc_wtab_init(&A.Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&A.In, &A.Priv, NULL) == VENC_H264_FRAME_OK);
   check_value(&A.Priv, 0x03C4u, 0x00010006u, "rm.3mmco.sli2");
   check_value(&A.Priv, 0x03C8u, 0x1A0000A4u, "rm.3mmco.mark0");
   check_value(&A.Priv, 0x03CCu, 0x00010002u, "rm.3mmco.mark1");
   check_value(&A.Priv, 0x03D0u, 0x00000000u, "rm.3mmco.mark2");

   /* MMCO 3 填 0x03D0 三个 4 位槽（LtIdx 0x5、0xA、0xF -> 0x00000FA5）。 */
   memset(&Rm, 0, sizeof(Rm));
   Rm.Adaptive = 1u;
   Rm.MmcoCount = 3u;
   Rm.Mmco[0].Op = 3u; Rm.Mmco[0].Param = 0x12u; Rm.Mmco[0].LtIdx = 0x5u;
   Rm.Mmco[1].Op = 3u; Rm.Mmco[1].Param = 0x34u; Rm.Mmco[1].LtIdx = 0xAu;
   Rm.Mmco[2].Op = 3u; Rm.Mmco[2].Param = 0x56u; Rm.Mmco[2].LtIdx = 0xFu;
   frame_setup(&A, 176u, 144u, VENC_H264_PROFILE_HIGH, 26u,
               VENC_H264_FRAME_P, 4u, 8u, 0u, 0u);
   A.In.RefMark = &Rm;
   venc_wtab_init(&A.Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&A.In, &A.Priv, NULL) == VENC_H264_FRAME_OK);
   check_value(&A.Priv, 0x03C8u,
               (1u << 2) | (3u << 4) | (0x12u << 7) | (3u << 23) | (3u << 26),
               "rm.mmco3.mark0");
   check_value(&A.Priv, 0x03CCu, 0x00560034u, "rm.mmco3.mark1");
   check_value(&A.Priv, 0x03D0u, 0x00000FA5u, "rm.mmco3.mark2");

   /* L1T2 T1 非参考 P 帧：NonRef=1 带 L0 修改，Adaptive=0、0x03C8=0。 */
   memset(&Rm, 0, sizeof(Rm));
   Rm.L0Mod.Flag = 1u;
   Rm.L0Mod.Idc = 2u;
   Rm.L0Mod.Num = 0u;
   frame_setup(&A, 176u, 144u, VENC_H264_PROFILE_HIGH, 26u,
               VENC_H264_FRAME_P, 2u, 4u, 0u, 0u);
   A.In.NonRef = 1u;
   A.In.RefMark = &Rm;
   venc_wtab_init(&A.Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&A.In, &A.Priv, NULL) == VENC_H264_FRAME_OK);
   check_value(&A.Priv, 0x03C4u, 0x00000006u, "rm.t1nonref.sli2");
   check_value(&A.Priv, 0x03C8u, 0x00000000u, "rm.t1nonref.mark0");

   /* 拒绝路径：逐项验证 VENC_H264_FRAME_REJ_REFMARK。 */
   frame_setup(&A, 176u, 144u, VENC_H264_PROFILE_HIGH, 26u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, 21u);
   memset(&Rm, 0, sizeof(Rm));
   Rm.L0Mod.Flag = 1u;
   Rm.L0Mod.Idc = 2u;
   A.In.RefMark = &Rm;
   venc_wtab_init(&A.Priv, VENC_WTAB_FMT_H264E);
   expect_frame_reject(&A, VENC_H264_FRAME_REJ_REFMARK, "refmark.l0_mod.flag",
                       1u);

   memset(&Rm, 0, sizeof(Rm));
   Rm.Adaptive = 1u;
   A.In.RefMark = &Rm;
   venc_wtab_init(&A.Priv, VENC_WTAB_FMT_H264E);
   expect_frame_reject(&A, VENC_H264_FRAME_REJ_REFMARK, "refmark.adaptive", 1u);

   frame_setup(&A, 176u, 144u, VENC_H264_PROFILE_HIGH, 26u,
               VENC_H264_FRAME_P, 1u, 2u, 0u, 0u);
   A.In.NonRef = 1u;
   memset(&Rm, 0, sizeof(Rm));
   Rm.Adaptive = 1u;
   A.In.RefMark = &Rm;
   venc_wtab_init(&A.Priv, VENC_WTAB_FMT_H264E);
   expect_frame_reject(&A, VENC_H264_FRAME_REJ_REFMARK, "refmark.adaptive", 1u);

   A.In.NonRef = 0u;
   memset(&Rm, 0, sizeof(Rm));
   Rm.Adaptive = 1u;
   Rm.MmcoCount = 4u;
   A.In.RefMark = &Rm;
   venc_wtab_init(&A.Priv, VENC_WTAB_FMT_H264E);
   expect_frame_reject(&A, VENC_H264_FRAME_REJ_REFMARK, "refmark.mmco_count", 4u);

   memset(&Rm, 0, sizeof(Rm));
   Rm.Adaptive = 1u;
   Rm.MmcoCount = 1u;
   Rm.Mmco[0].Op = 7u;
   A.In.RefMark = &Rm;
   venc_wtab_init(&A.Priv, VENC_WTAB_FMT_H264E);
   expect_frame_reject(&A, VENC_H264_FRAME_REJ_REFMARK, "refmark.mmco.op", 7u);

   memset(&Rm, 0, sizeof(Rm));
   Rm.Adaptive = 1u;
   Rm.MmcoCount = 1u;
   Rm.Mmco[0].Op = 3u;
   Rm.Mmco[0].LtIdx = 16u;
   A.In.RefMark = &Rm;
   venc_wtab_init(&A.Priv, VENC_WTAB_FMT_H264E);
   expect_frame_reject(&A, VENC_H264_FRAME_REJ_REFMARK, "refmark.mmco.lt_idx", 16u);

   memset(&Rm, 0, sizeof(Rm));
   Rm.Adaptive = 1u;
   Rm.MmcoCount = 1u;
   Rm.Mmco[0].Op = 4u;
   Rm.Mmco[0].Param = 0x10000u;
   A.In.RefMark = &Rm;
   venc_wtab_init(&A.Priv, VENC_WTAB_FMT_H264E);
   expect_frame_reject(&A, VENC_H264_FRAME_REJ_REFMARK, "refmark.mmco.param",
                       0x10000u);
}

/* ===================== 调优段 ===================== */

/*
 * 调优段五段合计 1258 条：码率 51、参数 131、RDO 122、缩放 679、OSD 275。OSD 的
 * 八个区域地址（0x3050～0x306C）与看门狗 0x038 由控制段与基础段那份写，这里不写。
 * 期望值按偏移手算，字段的移位与掩码取自 vepu580_regs.h；QP 取 30（0x1E）。
 */

/* 一帧的控制段与基础段写完之后，把五段调优段接在后面。调优段的偏移比控制段的
 * OSD 地址低，出表前照 venc_wtab_finish 的做法先排序。 */
static void
tune_setup (TEST_FRAME *T, uint32_t Type, uint32_t Qp)
{
   frame_setup(T, 176u, 144u, VENC_H264_PROFILE_MAIN, Qp, Type, 1u, 2u, 0u, 0u);

   CHECK(venc_h264_tune_wtab(&T->In, &T->Priv, NULL) == VENC_H264_TUNE_OK);
   CHECK(T->Priv.Count == TEST_FRAME_COUNT + TEST_TUNE_COUNT);
   venc_wtab_sort(&T->Priv);
}

/* 五段的偏移范围。 */
static int
tune_range (uint32_t Reg)
{
   return ((Reg >= 0x1000u && Reg <= 0x10E0u) ||
           (Reg >= 0x1700u && Reg <= 0x19CCu) ||
           (Reg >= 0x2000u && Reg <= 0x21E4u) ||
           (Reg >= 0x2200u && Reg <= 0x2C98u) ||
           (Reg >= 0x3000u && Reg <= 0x347Cu)) ? 1 : 0;
}

static void
test_tune_idr (void)
{
   TEST_FRAME T;
   const uint32_t *Klut = venc_h264_klut_weight(1u);
   const uint32_t *Lambda = venc_h264_lambda_qp();
   uint32_t I;

   tune_setup(&T, VENC_H264_FRAME_IDR, 30u);
   check_sorted(&T.Priv, "tune IDR");

   /* 码率段：固定 QP 不按块、不按偏差调整 QP。 */
   check_value(&T.Priv, 0x1000u, 0u, "tune.rc_adj0");
   check_value(&T.Priv, 0x1004u, 0u, "tune.rc_adj1");
   for (I = 0u; I < 9u; I++)
      check_value(&T.Priv, 0x1008u + 4u * I, 0u, "tune.rc_bias");

   /* 八个区的 QP 下限与上限都是 30，QP 图的模式 1。 */
   check_value(&T.Priv, 0x1030u, 0x1E79E79Eu, "tune.rc_roi_qp0");
   check_value(&T.Priv, 0x1034u, 0x1E79E79Eu, "tune.rc_roi_qp1");
   check_value(&T.Priv, 0x1038u, 0x1E79E79Eu, "tune.rc_roi_qp2");
   check_value(&T.Priv, 0x103Cu, 0x4000001Eu, "tune.rc_roi_qp3");
   check_field(&T.Priv, 0x1030u, 30u, VENC_580_RC_ROI_MIN0_SHIFT,
               VENC_580_RC_ROI_MIN0_MASK, "roi.min0");
   check_field(&T.Priv, 0x103Cu, 30u, VENC_580_RC_ROI_MAX7_SHIFT,
               VENC_580_RC_ROI_MAX7_MASK, "roi.max7");
   check_field(&T.Priv, 0x103Cu, 1u, VENC_580_RC_ROI_QPMAP_MODE_SHIFT,
               VENC_580_RC_ROI_QPMAP_MODE_MASK, "roi.qpmap_mode");

   /* 活动度的模式 0、阈值 25。 */
   check_value(&T.Priv, 0x1040u, 0x00190000u, "tune.rc_madi");

   /* AQ 的十六档阈值两片相同；步长取 I 片的表，负值按六位补码。 */
   check_value(&T.Priv, 0x1044u, 0x00000000u, "tune.aq_thd0");
   check_value(&T.Priv, 0x1048u, 0x05050303u, "tune.aq_thd1");
   check_value(&T.Priv, 0x104Cu, 0x0F080808u, "tune.aq_thd2");
   check_value(&T.Priv, 0x1050u, 0x2319140Fu, "tune.aq_thd3");
   check_value(&T.Priv, 0x1054u, 0x3B3A3938u, "tune.aq_step0");
   check_value(&T.Priv, 0x1058u, 0x3F3E3D3Cu, "tune.aq_step1");
   check_value(&T.Priv, 0x105Cu, 0x03020100u, "tune.aq_step2");
   check_value(&T.Priv, 0x1060u, 0x08060504u, "tune.aq_step3");
   check_field(&T.Priv, 0x1054u, 0x38u, VENC_580_RC_AQ_STEP0_B0_SHIFT,
               VENC_580_RC_AQ_STEP0_B0_MASK, "aq.step_i0");

   /* 模式判决的 SAD 阈值与活动度阈值：调优补丁两片都写 4、9、15。 */
   check_value(&T.Priv, 0x1070u, 0x000F0904u, "tune.rc_md_sad");
   check_value(&T.Priv, 0x1074u, 0x000F0904u, "tune.rc_md_madi");
   check_field(&T.Priv, 0x1070u, 15u, VENC_580_RC_MD_SAD_THD2_SHIFT,
               VENC_580_RC_MD_SAD_THD2_MASK, "md_sad.thd2");
   check_field(&T.Priv, 0x1074u, 9u, VENC_580_RC_MD_MADI_THD1_SHIFT,
               VENC_580_RC_MD_MADI_THD1_MASK, "md_madi.thd1");

   /* 色度 KLUT：I 片偏移 0，权重取表头起的二十四个字。 */
   check_value(&T.Priv, 0x1080u, 0u, "tune.klut_ofs");
   check_value(&T.Priv, 0x1084u, 0x0A000010u, "tune.klut_wgt0");
   check_value(&T.Priv, 0x10E0u, 0x32CBC050u, "tune.klut_wgt23");
   for (I = 0u; I < VENC_H264_KLUT_WORDS; I++)
      check_value(&T.Priv, 0x1084u + 4u * I, Klut[I], "tune.klut_wgt");

   /* 参数段：帧内代价的阈值与权重、量化偏置、自适应变换的阈值与权重。 */
   check_value(&T.Priv, 0x1700u, 0x00040001u, "tune.intra4_thd0");
   check_value(&T.Priv, 0x1704u, 0x00240009u, "tune.intra4_thd2");
   check_value(&T.Priv, 0x1708u, 0x00040001u, "tune.chroma_thd0");
   check_value(&T.Priv, 0x170Cu, 0x00240009u, "tune.chroma_thd2");
   check_value(&T.Priv, 0x1710u, 0x00040001u, "tune.intra8_thd0");
   check_value(&T.Priv, 0x1714u, 0x00240009u, "tune.intra8_thd2");
   check_value(&T.Priv, 0x1718u, 0u, "tune.intra16_up_thd");
   check_value(&T.Priv, 0x171Cu, 0x30283C30u, "tune.intra8_wgt");
   check_value(&T.Priv, 0x1720u, 0x30283C30u, "tune.intra4_wgt");
   check_value(&T.Priv, 0x1724u, 0x30283C30u, "tune.intra16_wgt");
   check_value(&T.Priv, 0x1728u, 0x201C2A24u, "tune.chroma_wgt");
   check_value(&T.Priv, 0x1730u, 0x0002AEABu, "tune.quant_bias");
   check_field(&T.Priv, 0x1730u, 683u, VENC_580_PARAM_QUANT_BIAS_I_SHIFT,
               VENC_580_PARAM_QUANT_BIAS_I_MASK, "quant.bias_i");
   check_field(&T.Priv, 0x1730u, 171u, VENC_580_PARAM_QUANT_BIAS_P_SHIFT,
               VENC_580_PARAM_QUANT_BIAS_P_MASK, "quant.bias_p");
   check_value(&T.Priv, 0x1740u, 0x00040001u, "tune.atr_thd0");
   check_value(&T.Priv, 0x1744u, 0x002D0024u, "tune.atr_thd2");
   check_field(&T.Priv, 0x1744u, 45u, VENC_580_PARAM_ATR_THD_QP_SHIFT,
               VENC_580_PARAM_ATR_THD_QP_MASK, "atr.thd_qp");
   check_value(&T.Priv, 0x1748u, 0u, "tune.atr1_thd0");
   check_value(&T.Priv, 0x174Cu, 0u, "tune.atr1_thd2");
   check_value(&T.Priv, 0x1750u, 0x00101010u, "tune.atr_wgt16");
   check_value(&T.Priv, 0x1754u, 0x00141516u, "tune.atr_wgt8");
   check_value(&T.Priv, 0x1758u, 0x00101214u, "tune.atr_wgt4");

   /* 参数段：运动搜索的 SQI 阈值与权重；两组 multi 权重是调优补丁场景标志 2 的
    * 4、7、20、20 与 4、16、64。 */
   check_value(&T.Priv, 0x1760u, 0x00000306u, "tune.mei_cfg");
   check_value(&T.Priv, 0x1764u, 0x08014020u, "tune.mei_mvd_thd");
   check_value(&T.Priv, 0x1768u, 0x00070004u, "tune.mei_multi0");
   check_value(&T.Priv, 0x176Cu, 0x00140014u, "tune.mei_multi1");
   check_value(&T.Priv, 0x1770u, 0x08030032u, "tune.me_sad_thd");
   check_value(&T.Priv, 0x1774u, 0x04004004u, "tune.rime_multi");
   check_field(&T.Priv, 0x1768u, 7u, VENC_580_PARAM_MEI_MULTI1_SHIFT,
               VENC_580_PARAM_MEI_MULTI1_MASK, "mei.multi1");
   check_field(&T.Priv, 0x1774u, 64u, VENC_580_PARAM_RIME_MULTI2_SHIFT,
               VENC_580_PARAM_RIME_MULTI2_MASK, "rime.multi2");
   check_value(&T.Priv, 0x1778u, 0x00000002u, "tune.me_sad_pu16");
   check_value(&T.Priv, 0x177Cu, 0x00010000u, "tune.me_sad_pu64");

   /* 帧内预测的逐 QP 权重都写 0；λ 的第 q 个字是 λ 表的第 q 加 6 项。 */
   for (I = 0u; I < 52u; I++) {
      check_value(&T.Priv, 0x1800u + 4u * I, 0u, "tune.iprd_wgt");
      check_value(&T.Priv, 0x1900u + 4u * I, Lambda[6u + I], "tune.lambda");
   }

   /* RDO 段：自适应变换的帧内一套；权重是调优补丁场景标志 2 的一行。 */
   check_value(&T.Priv, 0x2000u, 1u, "tune.rdo_atf_pskip");
   check_value(&T.Priv, 0x20CCu, 0x002C001Cu, "tune.rdo_intra_cime_thd0");
   check_value(&T.Priv, 0x20D0u, 0x00000048u, "tune.rdo_intra_cime_thd1");
   check_value(&T.Priv, 0x20D4u, 0x00400019u, "tune.rdo_intra_var_thd0");
   check_value(&T.Priv, 0x20D8u, 0x00400019u, "tune.rdo_intra_var_thd1");
   check_value(&T.Priv, 0x20DCu, 0x00640046u, "tune.rdo_intra_var_thd2");
   check_value(&T.Priv, 0x20E0u, 0x00640046u, "tune.rdo_intra_var_thd3");
   check_value(&T.Priv, 0x20E4u, 0x00141516u, "tune.rdo_intra_wgt0");
   check_value(&T.Priv, 0x20E8u, 0x00131415u, "tune.rdo_intra_wgt1");
   check_value(&T.Priv, 0x20ECu, 0x00121314u, "tune.rdo_intra_wgt2");
   check_value(&T.Priv, 0x20F0u, 0x00101010u, "tune.rdo_intra_wgt3");

   /* RDO 段：跳过的一套；十三个权重都是 16。 */
   check_value(&T.Priv, 0x211Cu, 0x0008000Au, "tune.rdo_skip_cime_thd0");
   check_value(&T.Priv, 0x2120u, 0x0019000Fu, "tune.rdo_skip_cime_thd1");
   check_value(&T.Priv, 0x2124u, 0x00280019u, "tune.rdo_skip_var_thd0");
   check_value(&T.Priv, 0x2128u, 0x00280019u, "tune.rdo_skip_var_thd1");
   check_value(&T.Priv, 0x212Cu, 0x00640046u, "tune.rdo_skip_var_thd2");
   check_value(&T.Priv, 0x2130u, 0x00640046u, "tune.rdo_skip_var_thd3");
   check_value(&T.Priv, 0x2134u, 0x10101010u, "tune.rdo_skip_wgt0");
   check_value(&T.Priv, 0x2138u, 0x00101010u, "tune.rdo_skip_wgt1");
   check_value(&T.Priv, 0x213Cu, 0x00101010u, "tune.rdo_skip_wgt2");
   check_value(&T.Priv, 0x2140u, 0x00101010u, "tune.rdo_skip_wgt3");

   /* 厂商没设值的偏移写 0：抽段首、段中与段末。 */
   check_value(&T.Priv, 0x2004u, 0u, "tune.rdo_zero0");
   check_value(&T.Priv, 0x2054u, 0u, "tune.rdo_zero1");
   check_value(&T.Priv, 0x20C8u, 0u, "tune.rdo_zero2");
   check_value(&T.Priv, 0x20F4u, 0u, "tune.rdo_zero3");
   check_value(&T.Priv, 0x2144u, 0u, "tune.rdo_zero4");
   check_value(&T.Priv, 0x21E4u, 0u, "tune.rdo_zero5");

   /* OSD 段：不叠加，反色与区域开关、区域位置、调色板都写 0。 */
   check_value(&T.Priv, 0x3000u, 0u, "tune.osd_inv_cfg");
   check_value(&T.Priv, 0x3004u, 0u, "tune.osd_inv_thd");
   check_value(&T.Priv, 0x3008u, 0u, "tune.osd_cfg");
   check_value(&T.Priv, 0x3010u, 0u, "tune.osd_left0");
   check_value(&T.Priv, 0x304Cu, 0u, "tune.osd_right7");
   check_value(&T.Priv, 0x3080u, 0u, "tune.osd_palette0");
   check_value(&T.Priv, 0x347Cu, 0u, "tune.osd_palette255");
}

static void
test_tune_p (void)
{
   TEST_FRAME T;
   const uint32_t *Klut = venc_h264_klut_weight(0u);
   const uint32_t *Lambda = venc_h264_lambda_qp();
   uint32_t I;

   tune_setup(&T, VENC_H264_FRAME_P, 30u);
   check_sorted(&T.Priv, "tune P");

   /* 色度 KLUT：P 片偏移 3，权重取表从第 4 项起的二十四个字。 */
   check_value(&T.Priv, 0x1080u, 3u, "tune.klut_ofs");
   check_value(&T.Priv, 0x1084u, 0x28000040u, "tune.klut_wgt0");
   check_value(&T.Priv, 0x10E0u, 0xCC000142u, "tune.klut_wgt23");
   for (I = 0u; I < VENC_H264_KLUT_WORDS; I++)
      check_value(&T.Priv, 0x1084u + 4u * I, Klut[I], "tune.klut_wgt");

   /* AQ 的阈值两片相同，步长取 P 片的表（第 14 档 7、末档 8）。 */
   check_value(&T.Priv, 0x1044u, 0x00000000u, "tune.aq_thd0");
   check_value(&T.Priv, 0x1050u, 0x2319140Fu, "tune.aq_thd3");
   check_value(&T.Priv, 0x1054u, 0x3B3A3938u, "tune.aq_step0");
   check_value(&T.Priv, 0x1058u, 0x3F3E3D3Cu, "tune.aq_step1");
   check_value(&T.Priv, 0x105Cu, 0x03020100u, "tune.aq_step2");
   check_value(&T.Priv, 0x1060u, 0x08070504u, "tune.aq_step3");

   /* 量化偏置：I 片的偏置 P 片是 583，P 片的偏置仍是 171。 */
   check_value(&T.Priv, 0x1730u, 0x0002AE47u, "tune.quant_bias");

   /* 自适应变换的三个阈值与三档权重；P 片的权重是调优补丁场景标志 2 的
    * 22、19、16 / 22、19、18 / 22、19、16。 */
   check_value(&T.Priv, 0x1740u, 0x00100004u, "tune.atr_thd0");
   check_value(&T.Priv, 0x1744u, 0x002D0051u, "tune.atr_thd2");
   check_value(&T.Priv, 0x1750u, 0x00101316u, "tune.atr_wgt16");
   check_value(&T.Priv, 0x1754u, 0x00121316u, "tune.atr_wgt8");
   check_value(&T.Priv, 0x1758u, 0x00101316u, "tune.atr_wgt4");

   /* 两片相同的项：调优补丁覆盖的模式判决阈值、两组 multi 权重与 RDO 的两组权重，
    * 以及 RDO 段与 λ 表的第一项。 */
   check_value(&T.Priv, 0x1070u, 0x000F0904u, "tune.rc_md_sad");
   check_value(&T.Priv, 0x1074u, 0x000F0904u, "tune.rc_md_madi");
   check_value(&T.Priv, 0x1768u, 0x00070004u, "tune.mei_multi0");
   check_value(&T.Priv, 0x176Cu, 0x00140014u, "tune.mei_multi1");
   check_value(&T.Priv, 0x1774u, 0x04004004u, "tune.rime_multi");
   check_value(&T.Priv, 0x20E4u, 0x00141516u, "tune.rdo_intra_wgt0");
   check_value(&T.Priv, 0x20E8u, 0x00131415u, "tune.rdo_intra_wgt1");
   check_value(&T.Priv, 0x2134u, 0x10101010u, "tune.rdo_skip_wgt0");
   check_value(&T.Priv, 0x2000u, 1u, "tune.rdo_atf_pskip");
   check_value(&T.Priv, 0x1900u, Lambda[6u], "tune.lambda");
   check_value(&T.Priv, 0x19CCu, Lambda[57u], "tune.lambda.last");

   /* λ 表与本帧的 QP 无关：QP 0 与 51 的两端与 QP 30 相同。 */
   tune_setup(&T, VENC_H264_FRAME_P, 0u);
   check_value(&T.Priv, 0x1900u, Lambda[6u], "tune.lambda.qp0");
   tune_setup(&T, VENC_H264_FRAME_P, 51u);
   check_value(&T.Priv, 0x1900u, Lambda[6u], "tune.lambda.qp51");
   check_value(&T.Priv, 0x1030u, 0x33CF3CF3u, "tune.rc_roi_qp.qp51");
}

/*
 * 覆盖：五段的每个可写偏移都在表里，表里在五段范围内的每一条都落在可写偏移上；
 * 全表按偏移升序（因此不重复），没有内核自管的偏移；0x038 与 OSD 的八个地址各
 * 只有控制段与基础段那一条。
 */
static void
test_tune_coverage (void)
{
   TEST_FRAME T;
   uint32_t Seg, Reg, I, Count = 0u, Hit;

   tune_setup(&T, VENC_H264_FRAME_P, 26u);

   for (Seg = 0u; Seg < venc_wtab_segment_count(); Seg++) {
      uint16_t First = 0u;
      uint16_t Last = 0u;

      if (venc_wtab_segment(Seg, &First, &Last) == 0u)
         continue;
      for (Reg = First; Reg <= Last; Reg += 4u) {
         if (tune_range(Reg) == 0)
            continue;
         if (Reg >= 0x3050u && Reg <= 0x306Cu)
            continue;
         if (frame_entry(&T.Priv, Reg) == NULL) {
            printf("FAIL tune: 0x%04X missing\n", Reg);
            failures++;
         }
      }
   }

   for (I = 0u; I < T.Priv.Count; I++) {
      Reg = T.Priv.Entry[I].Reg;
      CHECK(venc_wtab_writable(Reg) == 1u);
      if (tune_range(Reg) == 0)
         continue;
      /* OSD 的八个地址在五段范围内，但由控制段与基础段写；它们另有核对。 */
      if (Reg >= 0x3050u && Reg <= 0x306Cu)
         continue;
      Count++;
   }
   CHECK(Count == TEST_TUNE_COUNT);

   /* 内核自管的八个偏移与调优段无关；0x038、OSD 的八个地址各一条。 */
   for (I = 0u; I < T.Priv.Count; I++) {
      Reg = T.Priv.Entry[I].Reg;
      CHECK(Reg != 0x000u && Reg != 0x010u && Reg != 0x014u && Reg != 0x020u &&
            Reg != 0x024u && Reg != 0x028u && Reg != 0x02Cu && Reg != 0x304u);
   }

   Hit = 0u;
   for (I = 0u; I < T.Priv.Count; I++)
      if (T.Priv.Entry[I].Reg == 0x0038u)
         Hit++;
   CHECK(Hit == 1u);

   for (Reg = 0x3050u; Reg <= 0x306Cu; Reg += 4u) {
      Hit = 0u;
      for (I = 0u; I < T.Priv.Count; I++)
         if (T.Priv.Entry[I].Reg == Reg)
            Hit++;
      CHECK(Hit == 1u);
   }
}

/* 缩放段：前 576 个字整段等于导入的表，其后 103 个偏移是 0。 */
static void
test_tune_scale (void)
{
   TEST_FRAME T;
   const uint32_t *Scl = venc_h264_flat_scl_words();
   uint32_t I;

   tune_setup(&T, VENC_H264_FRAME_IDR, 30u);

   for (I = 0u; I < 679u; I++) {
      uint32_t Want = (I < VENC_H264_FLAT_SCL_WORDS) ? Scl[I] : 0u;

      check_value(&T.Priv, 0x2200u + 4u * I, Want, "tune.scale");
   }

   /* 段的两个端点与表尾的三条。 */
   check_value(&T.Priv, 0x2200u, 0x2FBE3333u, "tune.scale.first");
   check_value(&T.Priv, 0x2AFCu, Scl[575], "tune.scale.table_last");
   check_value(&T.Priv, 0x2B00u, 0u, "tune.scale.after_table");
   check_value(&T.Priv, 0x2C98u, 0u, "tune.scale.last");
}

/* 调优段的入参拒绝：原因码、字段名与取值。 */
static void
expect_tune_reject (TEST_FRAME *T, uint32_t Code, const char *Field,
                    uint32_t Value)
{
   VENC_H264_TUNE_ERROR Err;
   uint32_t Ret;

   memset(&Err, 0xAA, sizeof(Err));
   T->Priv.Count = 0u;
   Ret = venc_h264_tune_wtab(&T->In, &T->Priv, &Err);
   if (Ret != Code) {
      printf("FAIL expect %s got %s (%u)\n", venc_h264_tune_reason_name(Code),
             venc_h264_tune_reason_name(Ret), Ret);
      failures++;
   }
   CHECK(Err.Code == Ret);
   CHECK(Err.Field != NULL);
   if ((Err.Field != NULL) && (Field != NULL))
      CHECK(strcmp(Err.Field, Field) == 0);
   CHECK(Err.Value == Value);
   CHECK(T->Priv.Count == 0u);
}

static void
test_tune_rejects (void)
{
   TEST_FRAME T;
   VENC_H264_TUNE_ERROR Err;

   tune_setup(&T, VENC_H264_FRAME_IDR, 30u);

   /* 帧类型与 QP 越界。 */
   T.In.FrameType = 3u;
   expect_tune_reject(&T, VENC_H264_TUNE_REJ_TYPE, "frame.type", 3u);
   T.In.FrameType = VENC_H264_FRAME_IDR;

   T.In.Qp = 52u;
   expect_tune_reject(&T, VENC_H264_TUNE_REJ_QP, "qp", 52u);
   T.In.Qp = 63u;
   expect_tune_reject(&T, VENC_H264_TUNE_REJ_QP, "qp", 63u);
   T.In.Qp = 30u;

   /* 入参的指针为空。 */
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h264_tune_wtab(NULL, &T.Priv, &Err) ==
         VENC_H264_TUNE_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "frame") == 0);
   CHECK(venc_h264_tune_wtab(&T.In, NULL, NULL) == VENC_H264_TUNE_REJ_INPUT);

   /* 表满：先塞满到 2048 条，再追加一条。 */
   {
      uint32_t I;

      venc_wtab_init(&T.Priv, VENC_WTAB_FMT_H264E);
      for (I = 0u; I < VENC_WTAB_MAX_ENTRIES; I++)
         venc_wtab_add(&T.Priv, (uint16_t)(0x280u + (I % 24u) * 4u), 0u, NULL);
      T.Priv.Count = VENC_WTAB_MAX_ENTRIES;
      memset(&Err, 0, sizeof(Err));
      CHECK(venc_h264_tune_wtab(&T.In, &T.Priv, &Err) ==
            VENC_H264_TUNE_REJ_BUFFER);
      CHECK(Err.Field != NULL && strcmp(Err.Field, "table") == 0);
      CHECK(Err.Value == VENC_WTAB_MAX_ENTRIES);
   }

   /* 原因码的短名。 */
   CHECK(strcmp(venc_h264_tune_reason_name(VENC_H264_TUNE_OK), "OK") == 0);
   CHECK(strcmp(venc_h264_tune_reason_name(VENC_H264_TUNE_REJ_QP), "QP") == 0);
   CHECK(strcmp(venc_h264_tune_reason_name(VENC_H264_TUNE_REJ_BUFFER),
                "BUFFER") == 0);
   CHECK(strcmp(venc_h264_tune_reason_name(VENC_H264_TUNE_REJ_TOTAL), "?") ==
         0);
   CHECK(strcmp(venc_h264_tune_reason_name(99u), "?") == 0);
}

/* ===================== 每帧的入口与结果 ===================== */

/*
 * 一帧的入口入参：布局、参数集与写表由库写出，存放在这里。码流缓冲用一块静态的
 * 大缓冲：176×144 的最小容量是 103,552 字节，与探针按布局算出的容量相同；库只往
 * 开头写参数集，其余字节不动。
 */
#define TEST_BUILD_STREAM_SIZE 110000u

static uint8_t test_stream[TEST_BUILD_STREAM_SIZE];

typedef struct TEST_BUILD {
   VENC_H264_ENCODE   In;
   VENC_H264_LAYOUT   Layout;
   VENC_H264_PS       Ps;
   VENC_WTAB_PRIV     Priv;
   VENC_H264_OUT      Out;
} TEST_BUILD;

/* 一帧的公共准备：地址取开发板上的第一块分配 0x10200000 与它之后的四块，码流容量
 * 取布局的最小值。布局不通过时（尺寸与 profile 的拒绝用例）只留下全 0 的布局。 */
static void
build_setup (TEST_BUILD *T, uint32_t Width, uint32_t Height, uint32_t Profile,
             uint32_t Type, uint32_t Qp, uint32_t FrameNum, uint32_t PocLsb,
             uint32_t RecnIndex)
{
   memset(T, 0, sizeof(*T));

   /* 行距取按 16 对齐的宽：布局要求行距是 16 的倍数，66 这类宽度按 80 计。 */
   if (venc_h264_layout(Width, Height, Profile, (Width + 15u) & ~15u,
                        &T->Layout, NULL) == VENC_H264_LAYOUT_OK) {
      T->In.SrcChroma = 0x10200000u + (uint32_t)T->Layout.ChromaStart;
      T->In.StreamCap = (uint32_t)T->Layout.StreamMin;
   } else {
      T->In.SrcChroma = 0x10200000u;
   }

   T->In.Width = Width;
   T->In.Height = Height;
   T->In.Profile = Profile;
   T->In.FrameType = Type;
   T->In.Qp = Qp;
   T->In.DeblockIdc = 0u;
   T->In.DeblockBeta = 0;
   T->In.DeblockAlpha = 0;
   T->In.Seq.FrameNum = FrameNum;
   T->In.Seq.PocLsb = PocLsb;
   T->In.Seq.IdrPicId = 0u;
   T->In.Seq.RecnIndex = RecnIndex;
   /* P 帧的用例模拟 IDR 之后的序列；"P 帧之前没有 IDR"另有用例。 */
   T->In.Seq.HaveIdr = (Type == VENC_H264_FRAME_P) ? 1u : 0u;
   T->In.SrcLuma = 0x10200000u;
   T->In.SrcStride = (Width + 15u) & ~15u;
   T->In.Recn[0] = 0x11000000u;
   T->In.Recn[1] = 0x12000000u;
   T->In.Thumb[0] = 0x13000000u;
   T->In.Thumb[1] = 0x13800000u;
   T->In.Stream = 0x14000000u;
   T->In.StreamCpu = test_stream;
   T->In.ResvStart = TEST_RESV_START;
   T->In.ResvSize = TEST_RESV_SIZE;
   T->In.Layout = &T->Layout;
   T->In.Ps = &T->Ps;
   T->In.Priv = &T->Priv;
}

/* 一帧的入口：成功时返回 OK，写表 1341 条、排序后通过本地核对。 */
static void
build_ok (TEST_BUILD *T, const char *Name)
{
   VENC_H264_BUILD_ERROR Err;
   VENC_WTAB_ERROR WErr;
   uint32_t Ret;

   memset(&Err, 0xAA, sizeof(Err));
   Ret = venc_h264_build(&T->In, &T->Out, &Err);
   if (Ret != VENC_H264_BUILD_OK) {
      printf("FAIL %s: build %s field %s value 0x%X inner %s\n", Name,
             venc_h264_build_reason_name(Ret),
             (Err.Field != NULL) ? Err.Field : "(null)", Err.Value,
             venc_h264_build_reason_name(Err.Inner));
      failures++;
      return;
   }
   CHECK(Err.Code == VENC_H264_BUILD_OK);

   /* 可写区段的每个偏移各一条：条数等于可写偏移的总数。 */
   CHECK(T->Priv.Count == venc_wtab_writable_count());
   CHECK(T->Priv.Count == 1341u);
   CHECK(T->Out.EntryCount == T->Priv.Count);

   memset(&WErr, 0xAA, sizeof(WErr));
   if (venc_wtab_check(&T->Priv, TEST_RESV_START, TEST_RESV_SIZE, &WErr) !=
       VENC_WTAB_OK) {
      printf("FAIL %s: check %s at 0x%04X\n", Name,
             venc_wtab_reason_name(WErr.Code), WErr.Reg);
      failures++;
   }
   check_sorted(&T->Priv, Name);
   check_no_zero_addr(&T->Priv, Name);
}

/* 可写区段的每个偏移都在表里，且表里没有区段之外的偏移。条数相等、升序、不重复
 * 三条已由 build_ok 核过，这里逐段走一遍再确认一次。 */
static void
check_covers_writable (const VENC_WTAB_PRIV *Priv, const char *Name)
{
   uint32_t Segs = venc_wtab_segment_count();
   uint32_t S;

   for (S = 0u; S < Segs; S++) {
      uint16_t First;
      uint16_t Last;
      uint32_t Reg;

      if (venc_wtab_segment(S, &First, &Last) == 0u)
         continue;
      for (Reg = First; Reg <= Last; Reg += 4u) {
         if (frame_entry(Priv, Reg) == NULL) {
            printf("FAIL %s: writable 0x%04X missing\n", Name, Reg);
            failures++;
         }
      }
   }
}

/* 本帧带地址标志的寄存器，按偏移升序：输入三笔、重建写的头与体、参考读的头与体、
 * 缩略帧的写与读、码流的四笔。运动矢量、滤波、ROI 与错误缓冲的地址不用。 */
static const uint16_t frame_addresses[] = {
   0x0280u, 0x0284u, 0x0288u, 0x028Cu, 0x0290u, 0x0294u, 0x0298u,
   0x02A4u, 0x02A8u, 0x02B0u, 0x02B4u, 0x02B8u, 0x02BCu,
};

/* 带地址标志的条目恰是上表；表里每个都带标志，表外没有带标志的。 */
static void
check_frame_addresses (const VENC_WTAB_PRIV *Priv, const char *Name)
{
   uint32_t I;
   uint32_t J;
   uint32_t Count = (uint32_t)(sizeof(frame_addresses) /
                               sizeof(frame_addresses[0]));

   for (I = 0u; I < Priv->Count; I++) {
      uint32_t Reg = Priv->Entry[I].Reg;

      if ((Priv->Entry[I].Flags & RKG_VID_REG_F_IOVA) == 0u)
         continue;
      for (J = 0u; J < Count; J++) {
         if (frame_addresses[J] == Reg)
            break;
      }
      if (J == Count) {
         printf("FAIL %s: 0x%04X flagged but not used\n", Name, Reg);
         failures++;
      }
   }

   for (J = 0u; J < Count; J++) {
      const RKG_VID_REG_ENTRY *E = frame_entry(Priv, frame_addresses[J]);

      if (E == NULL || E->Flags != RKG_VID_REG_F_IOVA) {
         printf("FAIL %s: 0x%04X not flagged\n", Name, frame_addresses[J]);
         failures++;
      }
   }
}

/* 176×144 的 IDR 与第一个 P 帧：条数、地址条目、参数集与片头字段。 */
static void
test_build_two_frames (void)
{
   TEST_BUILD T;
   uint8_t Want[64];
   size_t Header;

   /* IDR：序列的第一帧，参数集写在码流开头。 */
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_IDR, 30u, 0u, 0u, 0u);
   memset(test_stream, 0xAA, 64u);
   build_ok(&T, "build 176x144 IDR");
   check_covers_writable(&T.Priv, "build 176x144 IDR");
   check_frame_addresses(&T.Priv, "build 176x144 IDR");

   /* 参数集长度 21（13 + 8）与开头的字节：SPS 与 PPS 原样写下。 */
   Header = (size_t)T.Ps.SpsLen + T.Ps.PpsLen;
   CHECK(Header == 21u);
   CHECK(T.Out.HeaderLen == 21u);
   CHECK(T.Out.AddressCount == 13u);
   CHECK(T.Out.FrameBytes == 0u);
   memcpy(Want, sps_176x144_baseline, sizeof(sps_176x144_baseline));
   memcpy(Want + sizeof(sps_176x144_baseline), pps_baseline,
          sizeof(pps_baseline));
   CHECK(memcmp(test_stream, Want, Header) == 0);
   CHECK(test_stream[Header] == 0xAAu);

   /* 片头字段：IDR、I 片、帧号与 POC 都是 0、idr_pic_id 0、QP 30（偏移 4）。 */
   CHECK(T.Out.Slice.NalRefIdc == 3u);
   CHECK(T.Out.Slice.NalType == 5u);
   CHECK(T.Out.Slice.SliceType == 2u);
   CHECK(T.Out.Slice.FrameNum == 0u);
   CHECK(T.Out.Slice.IdrPicId == 0u);
   CHECK(T.Out.Slice.PocLsb == 0u);
   CHECK(T.Out.Slice.Qp == 30u);
   CHECK(T.Out.Slice.SliceQpDelta == 4);
   CHECK(T.Out.Slice.DeblockIdc == 0u);
   CHECK(T.Out.Slice.DeblockBeta == 0);
   CHECK(T.Out.Slice.DeblockAlpha == 0);

   /* 第一帧的地址：参考读指向本帧的重建帧；码流写起点在参数集之后。 */
   check_addr(&T.Priv, VENC_580_REG_ADDR_REC_WRITE_HDR, 0x11000000u,
              "build.idr.rec.write");
   check_addr(&T.Priv, VENC_580_REG_ADDR_REF_READ_HDR, 0x11000000u,
              "build.idr.ref.read");
   check_addr(&T.Priv, VENC_580_REG_ADDR_STREAM_START,
              0x14000000u + (uint32_t)Header, "build.idr.stream.start");
   check_value(&T.Priv, VENC_580_REG_WATCHDOG, 50u * 2320u,
               "build.idr.watchdog");

   /* 第一个 P 帧：帧号 1、POC 2，写第二份重建帧、读第一份，码流开头没有参数集。 */
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_P, 30u, 1u, 2u, 1u);
   memset(test_stream, 0xAA, 64u);
   build_ok(&T, "build 176x144 P");
   check_covers_writable(&T.Priv, "build 176x144 P");
   check_frame_addresses(&T.Priv, "build 176x144 P");

   CHECK(T.Out.HeaderLen == 0u);
   CHECK(T.Out.AddressCount == 13u);
   CHECK(test_stream[0] == 0xAAu);
   CHECK(T.Out.Slice.NalType == 1u);
   CHECK(T.Out.Slice.SliceType == 0u);
   CHECK(T.Out.Slice.FrameNum == 1u);
   CHECK(T.Out.Slice.IdrPicId == 0xFFFFu);
   CHECK(T.Out.Slice.PocLsb == 2u);
   check_addr(&T.Priv, VENC_580_REG_ADDR_REC_WRITE_HDR, 0x12000000u,
              "build.p.rec.write");
   check_addr(&T.Priv, VENC_580_REG_ADDR_REF_READ_HDR, 0x11000000u,
              "build.p.ref.read");
   check_addr(&T.Priv, VENC_580_REG_ADDR_THUMB_WRITE, 0x13800000u,
              "build.p.thumb.write");
   check_addr(&T.Priv, VENC_580_REG_ADDR_THUMB_READ, 0x13000000u,
              "build.p.thumb.read");
   check_addr(&T.Priv, VENC_580_REG_ADDR_STREAM_START, 0x14000000u,
              "build.p.stream.start");

   /* 两帧的写表条数都等于可写区段数：83 条（控制段与基础段）加 1258 条（调优段）。 */
   CHECK(83u + 1258u == venc_wtab_writable_count());
}

/*
 * 自写参数集入口的"IDR、I、P"：非 IDR 的帧内帧（帧号 1、POC 2）写 nal_unit_type 1、
 * 片类型 I、idr_pic_id 0xFFFF，码流开头没有参数集，参考读指向本帧写的那一份重建帧；
 * 之后的 P 帧（帧号 2、POC 4）读 I 帧写的那一份。序列里还没有 IDR 时 I 帧按 SEQ 拒绝。
 */
static void
test_build_idr_i_p (void)
{
   TEST_BUILD T;
   VENC_H264_BUILD_ERROR Err;
   const RKG_VID_REG_ENTRY *E;

   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_MAIN, VENC_H264_FRAME_IDR, 30u,
               0u, 0u, 0u);
   build_ok(&T, "build 176x144 IDR before I");
   CHECK(T.Out.Slice.NalType == 5u && T.Out.HeaderLen != 0u);

   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_MAIN, VENC_H264_FRAME_I, 30u,
               1u, 2u, 1u);
   T.In.Seq.HaveIdr = 1u;
   memset(test_stream, 0xAA, 64u);
   build_ok(&T, "build 176x144 I");
   CHECK(T.Out.HeaderLen == 0u);
   CHECK(test_stream[0] == 0xAAu);
   CHECK(T.Out.Slice.NalRefIdc == 3u);
   CHECK(T.Out.Slice.NalType == 1u);
   CHECK(T.Out.Slice.SliceType == 2u);
   CHECK(T.Out.Slice.FrameNum == 1u);
   CHECK(T.Out.Slice.IdrPicId == 0xFFFFu);
   CHECK(T.Out.Slice.PocLsb == 2u);
   E = frame_entry(&T.Priv, VENC_580_REG_NAL);
   CHECK(E != NULL &&
         ((E->Value >> VENC_580_NAL_TYPE_SHIFT) & VENC_580_NAL_TYPE_MASK) == 1u);
   check_addr(&T.Priv, VENC_580_REG_ADDR_REC_WRITE_HDR, 0x12000000u,
              "build.i.rec.write");
   check_addr(&T.Priv, VENC_580_REG_ADDR_REF_READ_HDR, 0x12000000u,
              "build.i.ref.read");
   check_addr(&T.Priv, VENC_580_REG_ADDR_THUMB_READ, 0x13800000u,
              "build.i.thumb.read");

   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_MAIN, VENC_H264_FRAME_P, 30u,
               2u, 4u, 0u);
   build_ok(&T, "build 176x144 P after I");
   CHECK(T.Out.Slice.NalType == 1u && T.Out.Slice.SliceType == 0u);
   CHECK(T.Out.Slice.FrameNum == 2u && T.Out.Slice.PocLsb == 4u);
   check_addr(&T.Priv, VENC_580_REG_ADDR_REF_READ_HDR, 0x12000000u,
              "build.p-after-i.ref.read");

   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_MAIN, VENC_H264_FRAME_I, 30u,
               1u, 2u, 1u);
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h264_build(&T.In, &T.Out, &Err) == VENC_H264_BUILD_REJ_SEQ);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "seq.have_idr") == 0);
   CHECK(Err.Value == 0u);
}

/* 入口的入参拒绝：原因码、字段名与取值；被拒时码流缓冲不动、出参全 0。 */
static void
expect_build_reject (TEST_BUILD *T, VENC_H264_BUILD_ERROR *Err, uint32_t Code,
                     const char *Field, uint32_t Value)
{
   uint32_t Ret;

   memset(Err, 0xAA, sizeof(*Err));
   memset(test_stream, 0xAA, 64u);
   memset(&T->Out, 0xAA, sizeof(T->Out));
   Ret = venc_h264_build(&T->In, &T->Out, Err);
   if (Ret != Code) {
      printf("FAIL expect %s got %s (%u)\n",
             venc_h264_build_reason_name(Code),
             venc_h264_build_reason_name(Ret), Ret);
      failures++;
   }
   CHECK(Err->Code == Ret);
   CHECK(Err->Field != NULL);
   if ((Err->Field != NULL) && (Field != NULL))
      CHECK(strcmp(Err->Field, Field) == 0);
   CHECK(Err->Value == Value);
   CHECK(T->Out.EntryCount == 0u && T->Out.HeaderLen == 0u);
   CHECK(test_stream[0] == 0xAAu);
}

static void
test_build_rejects (void)
{
   TEST_BUILD T;
   VENC_H264_BUILD_ERROR Err;

   /* 帧类型、QP 与去块：QP 0、51 通过，52、63 与 -1（无符号 0xFFFFFFFF）拒绝；0 与
    * 51 的写表都通过核对。 */
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   build_ok(&T, "build QP 0");
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_IDR, 51u, 0u, 0u, 0u);
   build_ok(&T, "build QP 51");

   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_IDR, 52u, 0u, 0u, 0u);
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_QP, "qp", 52u);
   T.In.Qp = 63u;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_QP, "qp", 63u);
   T.In.Qp = 0xFFFFFFFFu;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_QP, "qp", 0xFFFFFFFFu);

   T.In.Qp = 30u;
   T.In.FrameType = 3u;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_TYPE, "frame.type", 3u);

   T.In.FrameType = VENC_H264_FRAME_IDR;
   T.In.DeblockIdc = 3u;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_DEBLOCK, "deblock.idc", 3u);
   T.In.DeblockIdc = 0u;
   T.In.DeblockBeta = -7;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_DEBLOCK, "deblock.beta",
                       (uint32_t)-7);
   T.In.DeblockBeta = 0;
   T.In.DeblockAlpha = 7;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_DEBLOCK, "deblock.alpha", 7u);

   /* 入参的指针为空。 */
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h264_build(NULL, &T.Out, &Err) == VENC_H264_BUILD_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "encode") == 0);
   CHECK(venc_h264_build(&T.In, NULL, NULL) == VENC_H264_BUILD_REJ_INPUT);
   T.In.Priv = NULL;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_INPUT, "priv", 0u);
   T.In.Priv = &T.Priv;

   /* profile 不在 66、77、100：转成布局的原因，内层码是布局的 PROFILE。 */
   {
      static const uint32_t bad_profile[] = { 0u, 65u, 78u, 101u };
      uint32_t I;

      for (I = 0u; I < sizeof(bad_profile) / sizeof(bad_profile[0]); I++) {
         build_setup(&T, 176u, 144u, bad_profile[I], VENC_H264_FRAME_IDR, 30u,
                     0u, 0u, 0u);
         expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_LAYOUT, "profile",
                             bad_profile[I]);
         CHECK(Err.Inner == VENC_H264_CFG_REJ_PROFILE);
      }
   }

   /* 尺寸的边界：64×64 与 4096×2304 通过，超出一档与奇数拒绝。P 帧不写参数集，
    * 4096×2304 的码流缓冲不必真的分配。 */
   build_setup(&T, 64u, 64u, VENC_H264_PROFILE_BASELINE, VENC_H264_FRAME_P,
               30u, 1u, 2u, 1u);
   build_ok(&T, "build 64x64");
   build_setup(&T, 4096u, 2304u, VENC_H264_PROFILE_HIGH, VENC_H264_FRAME_P,
               30u, 1u, 2u, 1u);
   build_ok(&T, "build 4096x2304");

   {
      static const uint32_t bad_size[][2] = {
         { 0u, 144u }, { 63u, 144u }, { 65u, 144u }, { 4097u, 144u },
         { 176u, 0u }, { 176u, 63u }, { 176u, 65u }, { 176u, 2305u },
      };
      uint32_t I;

      for (I = 0u; I < sizeof(bad_size) / sizeof(bad_size[0]); I++) {
         build_setup(&T, bad_size[I][0], bad_size[I][1],
                     VENC_H264_PROFILE_BASELINE, VENC_H264_FRAME_P, 30u,
                     1u, 2u, 1u);
         expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_LAYOUT,
                             (bad_size[I][0] == 176u) ? "height" : "width",
                             (bad_size[I][0] == 176u) ? bad_size[I][1] :
                             bad_size[I][0]);
      }
   }

   /* 行距：小于宽、不是 16 的倍数、写不进 0x338 的 16 位。 */
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE, VENC_H264_FRAME_IDR,
               30u, 0u, 0u, 0u);
   T.In.SrcStride = 160u;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_LAYOUT, "stride", 160u);
   CHECK(Err.Inner == VENC_H264_LAYOUT_REJ_STRIDE_MIN);
   T.In.SrcStride = 200u;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_LAYOUT, "stride", 200u);
   CHECK(Err.Inner == VENC_H264_LAYOUT_REJ_STRIDE_ALIGN);
   T.In.SrcStride = 65552u;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_LAYOUT, "stride", 65552u);
   CHECK(Err.Inner == VENC_H264_LAYOUT_REJ_STRIDE_MAX);
   T.In.SrcStride = 192u;

   /* 码流容量：小于布局的最小值（176×144 是 103,552）；IDR 帧没有 CPU 指针。 */
   T.In.StreamCap = 103551u;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_STREAM_MIN, "stream.cap",
                       103551u);
   T.In.StreamCap = (uint32_t)T.Layout.StreamMin;
   T.In.StreamCpu = NULL;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_STREAM_HDR, "stream.cpu", 0u);
   T.In.StreamCpu = test_stream;

   /* 序列状态：重建帧的编号越界；P 帧之前没有 IDR（HaveIdr 为 0，与 frame_num
    * 无关）；frame_num 与 POC 低位到 SPS 的模 65536 越界。 */
   T.In.Seq.RecnIndex = 2u;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_SEQ, "seq.recn", 2u);
   T.In.Seq.RecnIndex = 0u;

   T.In.FrameType = VENC_H264_FRAME_P;
   T.In.Seq.FrameNum = 5u;
   T.In.Seq.HaveIdr = 0u;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_SEQ, "seq.have_idr", 0u);
   T.In.Seq.HaveIdr = 2u;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_SEQ, "seq.have_idr", 2u);
   T.In.Seq.HaveIdr = 1u;
   T.In.Seq.FrameNum = 0x10000u;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_SEQ, "seq.frame_num", 0x10000u);
   T.In.Seq.FrameNum = 1u;
   T.In.Seq.PocLsb = 0x10000u;
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_SEQ, "seq.poc_lsb", 0x10000u);

   /* IDR 帧不看 frame_num 与 POC：写进片头的都是 0。 */
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_IDR, 30u, 7u, 8u, 0u);
   build_ok(&T, "build IDR with seq");
   CHECK(T.Out.Slice.FrameNum == 0u);
   CHECK(T.Out.Slice.PocLsb == 0u);

   /* 原因码的短名。 */
   CHECK(strcmp(venc_h264_build_reason_name(VENC_H264_BUILD_OK), "OK") == 0);
   CHECK(strcmp(venc_h264_build_reason_name(VENC_H264_BUILD_REJ_SEQ), "SEQ") ==
         0);
   CHECK(strcmp(venc_h264_build_reason_name(VENC_H264_BUILD_REJ_STREAM_MIN),
                "STREAM_MIN") == 0);
   CHECK(strcmp(venc_h264_build_reason_name(VENC_H264_BUILD_REJ_TOTAL), "?") ==
         0);
   CHECK(strcmp(venc_h264_build_reason_name(99u), "?") == 0);
}

/* 结果判定：通过时推进序列状态，每类拒绝各一次，被拒时序列状态不动。 */
static void
test_finish (void)
{
   TEST_BUILD T;
   VENC_H264_STATUS St;
   VENC_H264_FINISH_ERROR Err;
   VENC_H264_SEQ Seq;
   uint32_t Cap;

   /* 176×144 的 IDR：容量 103,552，参数集 21 字节。 */
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_IDR, 30u, 0u, 0u, 0u);
   build_ok(&T, "finish IDR");
   Cap = T.In.StreamCap;

   /* 通过：0x02C 只有完成位（0x02C 读出 1 的典型值，另有片完成位 8），0x4000 是
    * 片数据的字节数，0x402C 没有溢出位。总长度是参数集长度加它。 */
   St.Status = 0x00000009u;
   St.StreamBytes = 1000u;
   St.WritePtr = 0x14000A00u;
   St.StreamCap = Cap;
   Seq = T.In.Seq;
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h264_finish(&St, &T.Out, &Seq, &Err) == VENC_H264_FINISH_OK);
   CHECK(Err.Code == VENC_H264_FINISH_OK);
   CHECK(T.Out.FrameBytes == 1021u);
   CHECK(T.Out.MaxFrameNum == 65536u);
   CHECK(T.Out.MaxPocLsb == 65536u);
   /* IDR 之后是第一帧 P：帧号 1、POC 2、换一份重建帧、换一个 idr_pic_id，序列
    * 从此有 IDR。 */
   CHECK(Seq.FrameNum == 1u);
   CHECK(Seq.PocLsb == 2u);
   CHECK(Seq.IdrPicId == 1u);
   CHECK(Seq.RecnIndex == 1u);
   CHECK(Seq.HaveIdr == 1u);

   /* 只有 bit2（安全清除完成）没有 bit0：没有完成过一帧。 */
   Seq = T.In.Seq;
   St.Status = 0x00000004u;
   CHECK(venc_h264_finish(&St, &T.Out, &Seq, &Err) ==
         VENC_H264_FINISH_REJ_INCOMPLETE);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.reg") == 0);
   CHECK(Err.Value == 0x00000004u);
   CHECK(Seq.FrameNum == 0u && Seq.PocLsb == 0u && Seq.RecnIndex == 0u);
   CHECK(Seq.HaveIdr == 0u);

   /* 什么都没有。 */
   St.Status = 0u;
   CHECK(venc_h264_finish(&St, &T.Out, &Seq, &Err) ==
         VENC_H264_FINISH_REJ_INCOMPLETE);
   CHECK(Err.Value == 0u);

   /* 每个错误位单独一遍，再一遍组合：都带完成位。 */
   {
      static const uint32_t error_bits[] = {
         0x00000010u, 0x00000020u, 0x00000040u, 0x00000080u,
         0x00000100u, 0x00000200u,
      };
      uint32_t I;

      for (I = 0u; I < sizeof(error_bits) / sizeof(error_bits[0]); I++) {
         St.Status = 0x00000001u | error_bits[I];
         CHECK(venc_h264_finish(&St, &T.Out, &Seq, &Err) ==
               VENC_H264_FINISH_REJ_ERROR);
         CHECK(Err.Field != NULL && strcmp(Err.Field, "status.reg") == 0);
         CHECK(Err.Value == St.Status);
         CHECK(Err.Bits == error_bits[I]);
         CHECK(Seq.FrameNum == 0u && Seq.RecnIndex == 0u);
      }

      St.Status = 0x00000001u | 0x000003F0u;
      CHECK(venc_h264_finish(&St, &T.Out, &Seq, &Err) ==
            VENC_H264_FINISH_REJ_ERROR);
      CHECK(Err.Bits == 0x000003F0u);
   }

   /* 长度：0x4000 为 0；参数集长度加它超过容量一个字节；恰好等于容量通过。 */
   St.Status = 0x00000001u;
   St.StreamBytes = 0u;
   CHECK(venc_h264_finish(&St, &T.Out, &Seq, &Err) ==
         VENC_H264_FINISH_REJ_LENGTH_ZERO);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.length") == 0);
   CHECK(Err.Value == 0u);
   CHECK(Err.Limit == Cap);

   St.StreamBytes = Cap - 21u + 1u;
   CHECK(venc_h264_finish(&St, &T.Out, &Seq, &Err) ==
         VENC_H264_FINISH_REJ_LENGTH_MAX);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.length") == 0);
   CHECK(Err.Value == Cap - 21u + 1u);
   CHECK(Err.Limit == Cap);
   CHECK(Seq.FrameNum == 0u && Seq.RecnIndex == 0u);

   St.StreamBytes = Cap - 21u;
   CHECK(venc_h264_finish(&St, &T.Out, &Seq, &Err) == VENC_H264_FINISH_OK);
   CHECK(T.Out.FrameBytes == Cap);

   /* 0x402C 的溢出位：bit0 为 1。 */
   Seq = T.In.Seq;
   St.StreamBytes = 100u;
   St.WritePtr = 0x14000065u;
   CHECK(venc_h264_finish(&St, &T.Out, &Seq, &Err) ==
         VENC_H264_FINISH_REJ_OVERFLOW);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.writeptr") == 0);
   CHECK(Err.Value == 0x14000065u);
   CHECK(Seq.FrameNum == 0u && Seq.RecnIndex == 0u);

   /* 入参的指针为空。 */
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h264_finish(NULL, &T.Out, &Seq, &Err) ==
         VENC_H264_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status") == 0);
   CHECK(venc_h264_finish(&St, NULL, &Seq, &Err) == VENC_H264_FINISH_REJ_INPUT);
   CHECK(venc_h264_finish(&St, &T.Out, NULL, &Err) ==
         VENC_H264_FINISH_REJ_INPUT);

   /* Out 不是入口通过后的出参（两个模为 0）：按 INPUT 拒绝，不按 0 取模。 */
   {
      VENC_H264_OUT Blank;

      memset(&Blank, 0, sizeof(Blank));
      CHECK(venc_h264_finish(&St, &Blank, &Seq, &Err) ==
            VENC_H264_FINISH_REJ_INPUT);
      CHECK(Err.Field != NULL && strcmp(Err.Field, "out.max_frame_num") == 0);
      Blank.MaxFrameNum = 65536u;
      CHECK(venc_h264_finish(&St, &Blank, &Seq, &Err) ==
            VENC_H264_FINISH_REJ_INPUT);
      CHECK(Err.Field != NULL && strcmp(Err.Field, "out.max_poc_lsb") == 0);
   }

   /* 原因码的短名。 */
   CHECK(strcmp(venc_h264_finish_reason_name(VENC_H264_FINISH_OK), "OK") == 0);
   CHECK(strcmp(venc_h264_finish_reason_name(VENC_H264_FINISH_REJ_OVERFLOW),
                "OVERFLOW") == 0);
   CHECK(strcmp(venc_h264_finish_reason_name(VENC_H264_FINISH_REJ_TOTAL), "?") ==
         0);
   CHECK(strcmp(venc_h264_finish_reason_name(99u), "?") == 0);
}

/* 序列状态的推进：P 帧的帧号与 POC、两处的回绕、idr_pic_id 的交替、重建帧的交换。 */
static void
test_sequence_advance (void)
{
   TEST_BUILD T;
   VENC_H264_STATUS St;
   VENC_H264_SEQ Seq;
   VENC_H264_SEQ Next;
   VENC_H264_BUILD_ERROR Err;

   St.Status = 0x00000001u;
   St.StreamBytes = 500u;
   St.WritePtr = 0u;

   /* 第一个 P 帧：帧号 1、POC 2 推进到 2 与 4。 */
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_P, 30u, 1u, 2u, 1u);
   build_ok(&T, "advance P 1");
   St.StreamCap = T.In.StreamCap;
   Seq = T.In.Seq;
   CHECK(venc_h264_finish(&St, &T.Out, &Seq, NULL) == VENC_H264_FINISH_OK);
   CHECK(Seq.FrameNum == 2u);
   CHECK(Seq.PocLsb == 4u);
   CHECK(Seq.RecnIndex == 0u);
   CHECK(Seq.IdrPicId == 0u);

   /* 回绕：帧号 0xFFFF 与 POC 0xFFFE 按 SPS 的模 65536 推进到 0 与 0。 */
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_P, 30u, 0xFFFFu, 0xFFFEu, 0u);
   build_ok(&T, "advance P wrap");
   St.StreamCap = T.In.StreamCap;
   Seq = T.In.Seq;
   CHECK(venc_h264_finish(&St, &T.Out, &Seq, NULL) == VENC_H264_FINISH_OK);
   CHECK(Seq.FrameNum == 0u);
   CHECK(Seq.PocLsb == 0u);
   CHECK(Seq.RecnIndex == 1u);

   CHECK(Seq.HaveIdr == 1u);

   /* 回绕之后 frame_num 为 0 的 P 帧仍然可以编（7.4.3：frame_num 按 MaxFrameNum 取模），
    * 片头写 frame_num 0、POC 0，结果判定推进到 1 与 2。 */
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_P, 30u, Seq.FrameNum, Seq.PocLsb, 1u);
   T.In.Seq = Seq;
   build_ok(&T, "advance P after wrap");
   CHECK(T.Out.Slice.FrameNum == 0u);
   CHECK(T.Out.Slice.PocLsb == 0u);
   CHECK(T.Out.Slice.NalType == VENC_H264_NAL_TYPE_P);
   CHECK(venc_h264_finish(&St, &T.Out, &Seq, NULL) == VENC_H264_FINISH_OK);
   CHECK(Seq.FrameNum == 1u);
   CHECK(Seq.PocLsb == 2u);

   /* 序列的初值全 0：P 帧按"之前没有 IDR"拒绝。 */
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_P, 30u, 0u, 0u, 0u);
   memset(&T.In.Seq, 0, sizeof(T.In.Seq));
   expect_build_reject(&T, &Err, VENC_H264_BUILD_REJ_SEQ, "seq.have_idr", 0u);

   /* idr_pic_id 交替：0 → 1 → 0。 */
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_IDR, 30u, 0u, 0u, 0u);
   build_ok(&T, "advance IDR 0");
   CHECK(T.Out.Slice.IdrPicId == 0u);
   St.StreamCap = T.In.StreamCap;
   Seq = T.In.Seq;
   CHECK(venc_h264_finish(&St, &T.Out, &Seq, NULL) == VENC_H264_FINISH_OK);
   CHECK(Seq.IdrPicId == 1u);

   Next = Seq;
   Next.FrameNum = 0u;
   Next.PocLsb = 0u;
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_IDR, 30u, 0u, 0u, Next.RecnIndex);
   T.In.Seq = Next;
   build_ok(&T, "advance IDR 1");
   CHECK(T.Out.Slice.IdrPicId == 1u);
   CHECK(T.Out.Slice.FrameNum == 0u);
   St.StreamCap = T.In.StreamCap;
   CHECK(venc_h264_finish(&St, &T.Out, &Seq, NULL) == VENC_H264_FINISH_OK);
   CHECK(Seq.IdrPicId == 0u);
   CHECK(Seq.FrameNum == 1u);
   CHECK(Seq.PocLsb == 2u);
   CHECK(Seq.HaveIdr == 1u);

   /* 两帧连起来：IDR 之后 P 帧的写表按推进后的状态写（帧号 1、POC 2），写第二份
    * 重建帧、读第一份。 */
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_BASELINE,
               VENC_H264_FRAME_P, 30u, Seq.FrameNum, Seq.PocLsb,
               Seq.RecnIndex);
   build_ok(&T, "advance P after IDR");
   CHECK(T.Out.Slice.FrameNum == 1u);
   CHECK(T.Out.Slice.PocLsb == 2u);
   check_addr(&T.Priv, VENC_580_REG_ADDR_REC_WRITE_HDR, 0x11000000u,
              "advance.rec.write");
   check_addr(&T.Priv, VENC_580_REG_ADDR_REF_READ_HDR, 0x12000000u,
              "advance.ref.read");
}

/* ===================== level 的下限 ===================== */

/* 调用方给 level 下限、库只按尺寸上调（照 MPP h264e_sps.c 的 h264e_sps_update）。
 * 真实输入取编码探针的 qp_176x144 段：Main、176×144（11×9 个宏块），按尺寸只要
 * 1.1 档；MPP 的缺省下限 3.1。另核 Table A-1 的全部档位、1b 档的 9 与几个档位以外
 * 的值，以及下限低于、等于、高于尺寸要求三种情形。 */
static void
test_level_floor (void)
{
   static const uint32_t Valid[] = {
      10u, 11u, 12u, 13u, 20u, 21u, 22u, 30u, 31u, 32u,
      40u, 41u, 42u, 50u, 51u, 52u, 60u, 61u, 62u,
   };
   static const uint32_t Invalid[] = { 0u, 9u, 14u, 33u, 63u, 0xFFFFFFFFu };
   static TEST_BUILD T;
   VENC_H264_BUILD_ERROR BErr;
   VENC_H264_PS_ERROR Err;
   VENC_H264_PS Ps;
   TEST_SPS Sps;
   uint8_t Buf[64];
   uint8_t Want[sizeof(sps_176x144_main)];
   size_t I;

   for (I = 0; I < sizeof(Valid) / sizeof(Valid[0]); I++)
      CHECK(venc_h264_level_valid(Valid[I]) != 0);
   for (I = 0; I < sizeof(Invalid) / sizeof(Invalid[0]); I++)
      CHECK(venc_h264_level_valid(Invalid[I]) == 0);

   /* 没有下限：与按尺寸取的相同；下限低于尺寸要求：按尺寸；高于：取下限 */
   CHECK(venc_h264_level_select(VENC_H264_LEVEL_NONE, 11u, 9u) == 11u);
   CHECK(venc_h264_level_select(10u, 11u, 9u) == 11u);
   CHECK(venc_h264_level_select(VENC_H264_LEVEL_MPP_DEFAULT, 11u, 9u) == 31u);
   /* 1920×1080：120×68 个宏块，尺寸要 4 档，高于 MPP 的缺省下限 */
   CHECK(venc_h264_level_select(VENC_H264_LEVEL_MPP_DEFAULT, 120u, 68u) == 40u);
   CHECK(venc_h264_level_select(62u, 4u, 4u) == 62u);

   /* 176×144 的 Main 带 MPP 的缺省下限：SPS 只有 level_idc 一个字节不同
    *（0x0B 换成 0x1F，前一字节是 constraint 位的 0x00，不引入防竞争字节） */
   memcpy(Want, sps_176x144_main, sizeof(Want));
   Want[7] = 0x1Fu;
   memset(Buf, 0, sizeof(Buf));
   CHECK(venc_h264_write_headers(176u, 144u, VENC_H264_PROFILE_MAIN,
                                 VENC_H264_LEVEL_MPP_DEFAULT, Buf, sizeof(Buf),
                                 &Ps, &Err) == VENC_H264_PS_OK);
   CHECK(Ps.LevelIdc == 31u);
   CHECK(Ps.SpsLen == sizeof(Want));
   CHECK(memcmp(Buf, Want, sizeof(Want)) == 0);
   CHECK(parse_sps(Buf, Ps.SpsLen, &Sps) && Sps.LevelIdc == 31u);
   CHECK(memcmp(Buf + Ps.SpsLen, pps_main, sizeof(pps_main)) == 0);

   /* 下限不是档位：按 LEVEL 拒绝，字段名与取值写出；1b 档的 9 同样拒绝 */
   CHECK(venc_h264_write_headers(176u, 144u, VENC_H264_PROFILE_MAIN, 33u, Buf,
                                 sizeof(Buf), &Ps, &Err) ==
         VENC_H264_PS_REJ_LEVEL);
   CHECK(Err.Code == VENC_H264_PS_REJ_LEVEL && Err.Value == 33u &&
         Err.Field != NULL && strcmp(Err.Field, "level") == 0);
   CHECK(venc_h264_write_headers(176u, 144u, VENC_H264_PROFILE_MAIN, 9u, Buf,
                                 sizeof(Buf), &Ps, &Err) ==
         VENC_H264_PS_REJ_LEVEL);
   CHECK(strcmp(venc_h264_ps_reason_name(VENC_H264_PS_REJ_LEVEL), "LEVEL") == 0);

   /* 每帧的入口：下限经入参交给参数集；不合法的下限按 PS 拒绝，内层码是 LEVEL */
   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_MAIN, VENC_H264_FRAME_IDR, 10u,
               0u, 0u, 0u);
   T.In.LevelMin = VENC_H264_LEVEL_MPP_DEFAULT;
   build_ok(&T, "level floor 3.1");
   CHECK(T.Ps.LevelIdc == 31u);
   CHECK(test_stream[7] == 0x1Fu);

   build_setup(&T, 176u, 144u, VENC_H264_PROFILE_MAIN, VENC_H264_FRAME_IDR, 10u,
               0u, 0u, 0u);
   T.In.LevelMin = 33u;
   memset(&BErr, 0, sizeof(BErr));
   CHECK(venc_h264_build(&T.In, &T.Out, &BErr) == VENC_H264_BUILD_REJ_PS);
   CHECK(BErr.Inner == VENC_H264_PS_REJ_LEVEL && BErr.Value == 33u);
}

/* ===================== 码率出参 ===================== */

/* 固定 QP 的一帧决定：帧 QP、宏块 QP 的上下限同值，不开宏块级码率控制。 */
static void
rc_cqp_set (VENC_RC_FRAME *F, uint32_t Type, uint32_t Qp)
{
   memset(F, 0, sizeof(*F));
   F->FrameType = Type;
   F->Qp = Qp;
   F->QpMin = Qp;
   F->QpMax = Qp;
   F->RcEnable = 0u;
}

/* 码率控制开的一帧决定：P 帧、QP 32、宏块 QP 10～51、目标 60000 位。 */
static void
rc_frame_set (VENC_RC_FRAME *F)
{
   memset(F, 0, sizeof(*F));
   F->FrameType = VENC_RC_FRAME_P;
   F->Qp = 32u;
   F->QpMin = 10u;
   F->QpMax = 51u;
   F->RcEnable = 1u;
   F->TargetBits = 60000;
}

/*
 * 不给出参与给固定 QP 的决定：入口与每帧写表两层的写表都逐字节相同。固定 QP 时
 * 码率段的取值与原来的写法逐位相同（0x0350 与 0x0358 是 0，0x0354 的两个字段都是
 * 本帧的 QP）。
 */
static void
test_rc_cqp_same (void)
{
   static TEST_BUILD A, B;
   static TEST_FRAME FA, FB;
   VENC_RC_FRAME F;
   VENC_RC_HW Hw;

   /* IDR、QP 30：一张没有出参的表与一张给 CQP 决定的表。 */
   build_setup(&A, 176u, 144u, VENC_H264_PROFILE_BASELINE, VENC_H264_FRAME_IDR,
               30u, 0u, 0u, 0u);
   build_ok(&A, "rc none IDR");
   build_setup(&B, 176u, 144u, VENC_H264_PROFILE_BASELINE, VENC_H264_FRAME_IDR,
               30u, 0u, 0u, 0u);
   rc_cqp_set(&F, VENC_RC_FRAME_I, 30u);
   B.In.Rc = &F;
   build_ok(&B, "rc cqp IDR");
   CHECK(memcmp(&A.Priv, &B.Priv, sizeof(A.Priv)) == 0);
   CHECK(memcmp(&A.Out, &B.Out, sizeof(A.Out)) == 0);

   /* 第一个 P 帧、QP 51。 */
   build_setup(&A, 176u, 144u, VENC_H264_PROFILE_BASELINE, VENC_H264_FRAME_P,
               51u, 1u, 2u, 1u);
   build_ok(&A, "rc none P");
   build_setup(&B, 176u, 144u, VENC_H264_PROFILE_BASELINE, VENC_H264_FRAME_P,
               51u, 1u, 2u, 1u);
   rc_cqp_set(&F, VENC_RC_FRAME_P, 51u);
   B.In.Rc = &F;
   build_ok(&B, "rc cqp P");
   CHECK(memcmp(&A.Priv, &B.Priv, sizeof(A.Priv)) == 0);
   CHECK(memcmp(&A.Out, &B.Out, sizeof(B.Out)) == 0);

   /* 每帧写表一层：176×144 是 11 × 9 个宏块。 */
   frame_setup(&FA, 176u, 144u, VENC_H264_PROFILE_BASELINE, 30u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   FB = FA;
   rc_cqp_set(&F, VENC_RC_FRAME_I, 30u);
   CHECK(venc_rc_hw_params(&F, 11u, 9u, &Hw, NULL) == VENC_RC_OK);
   FB.In.Rc = &Hw;
   venc_wtab_init(&FB.Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&FB.In, &FB.Priv, NULL) == VENC_H264_FRAME_OK);
   CHECK(memcmp(&FA.Priv, &FB.Priv, sizeof(FA.Priv)) == 0);
}

/*
 * 码率控制开：帧 QP 取码率决定的 32（入参的 30 不看），0x0300 与三个码率寄存器按
 * 它写。0x0350 是一行 11 个宏块、0x0354 的两个 QP 限 10 与 51、0x0358 是 60000 位
 * 乘 16 除以 99 个宏块。
 */
static void
test_rc_build_rc (void)
{
   static TEST_BUILD A, B;
   VENC_RC_FRAME F;
   VENC_RC_FRAME Fi;

   build_setup(&A, 176u, 144u, VENC_H264_PROFILE_MAIN, VENC_H264_FRAME_P, 30u,
               1u, 2u, 1u);
   rc_frame_set(&F);
   A.In.Rc = &F;
   build_ok(&A, "rc P");
   check_value(&A.Priv, 0x0300u, 0x00002014u, "rc.syn");
   check_value(&A.Priv, 0x0350u, 0x0000B003u, "rc.rc");
   check_value(&A.Priv, 0x0354u, 0x2B320000u, "rc.rc.qp");
   check_value(&A.Priv, 0x0358u, 0x000025E0u, "rc.rc.target");
   CHECK(A.Out.Slice.Qp == 32u);
   CHECK(A.Out.Slice.SliceQpDelta == 6);
   CHECK(A.Priv.Count == 1341u);

   /* 入参的 QP 不看：改成超出 0～51 的 60 仍通过，0x0300 仍是 32。 */
   A.In.Qp = 60u;
   build_ok(&A, "rc P qp unused");
   check_value(&A.Priv, 0x0300u, 0x00002014u, "rc.syn.qp.unused");

   /* IDR、QP 28：目标位数 579710 乘 16 除以 99 个宏块是 0x16DFA。 */
   build_setup(&B, 176u, 144u, VENC_H264_PROFILE_BASELINE, VENC_H264_FRAME_IDR,
               30u, 0u, 0u, 0u);
   rc_frame_set(&Fi);
   Fi.FrameType = VENC_RC_FRAME_I;
   Fi.Qp = 28u;
   Fi.TargetBits = 579710;
   B.In.Rc = &Fi;
   build_ok(&B, "rc IDR");
   check_value(&B.Priv, 0x0300u, 0x00001C14u, "rc.idr.syn");
   check_value(&B.Priv, 0x0350u, 0x0000B003u, "rc.idr.rc");
   check_value(&B.Priv, 0x0354u, 0x2B320000u, "rc.idr.rc.qp");
   check_value(&B.Priv, 0x0358u, 0x00016DFAu, "rc.idr.rc.target");
   CHECK(B.Out.Slice.Qp == 28u);
   CHECK(B.Out.Slice.SliceQpDelta == 2);
}

/*
 * 码率出参与本帧不符与码率段的取值被拒：每类的原因码、字段名与取值，内层的码
 * 取 venc_rc.h 的；每帧写表一层核码率出参的帧 QP 与本帧不同。
 */
static void
test_rc_build_rejects (void)
{
   static TEST_BUILD A;
   static TEST_FRAME FA;
   VENC_H264_BUILD_ERROR Err;
   VENC_RC_FRAME F;
   VENC_RC_HW Hw;

   /* 帧类型不同：码率决定的帧类型与入口的入参不同。 */
   build_setup(&A, 176u, 144u, VENC_H264_PROFILE_MAIN, VENC_H264_FRAME_P, 30u,
               1u, 2u, 1u);
   rc_frame_set(&F);
   F.FrameType = VENC_RC_FRAME_I;
   A.In.Rc = &F;
   expect_build_reject(&A, &Err, VENC_H264_BUILD_REJ_RC, "rc.frame_type", 0u);
   CHECK(Err.Inner == VENC_RC_REJ_TYPE);

   /* 帧 QP 超出 0～51：字段名与入参自己的 QP 分开。 */
   build_setup(&A, 176u, 144u, VENC_H264_PROFILE_MAIN, VENC_H264_FRAME_P, 30u,
               1u, 2u, 1u);
   rc_frame_set(&F);
   F.Qp = 52u;
   A.In.Rc = &F;
   expect_build_reject(&A, &Err, VENC_H264_BUILD_REJ_QP, "rc.qp", 52u);

   /* 宏块 QP 的下限大于上限。 */
   build_setup(&A, 176u, 144u, VENC_H264_PROFILE_MAIN, VENC_H264_FRAME_P, 30u,
               1u, 2u, 1u);
   rc_frame_set(&F);
   F.Qp = 30u;
   F.QpMin = 31u;
   F.QpMax = 30u;
   A.In.Rc = &F;
   expect_build_reject(&A, &Err, VENC_H264_BUILD_REJ_RC, "frame.qp_min", 31u);
   CHECK(Err.Inner == VENC_RC_REJ_QP);

   /* 目标位数为负：取值按补码转成 32 位无符号数。 */
   build_setup(&A, 176u, 144u, VENC_H264_PROFILE_MAIN, VENC_H264_FRAME_P, 30u,
               1u, 2u, 1u);
   rc_frame_set(&F);
   F.Qp = 30u;
   F.QpMin = 30u;
   F.QpMax = 30u;
   F.TargetBits = -1;
   A.In.Rc = &F;
   expect_build_reject(&A, &Err, VENC_H264_BUILD_REJ_RC, "frame.target_bits",
                       0xFFFFFFFFu);
   CHECK(Err.Inner == VENC_RC_REJ_BITS);

   /* 宏块级码率控制的开关不是 0 或 1。 */
   build_setup(&A, 176u, 144u, VENC_H264_PROFILE_MAIN, VENC_H264_FRAME_P, 30u,
               1u, 2u, 1u);
   rc_frame_set(&F);
   F.RcEnable = 2u;
   A.In.Rc = &F;
   expect_build_reject(&A, &Err, VENC_H264_BUILD_REJ_RC, "frame.rc_enable", 2u);
   CHECK(Err.Inner == VENC_RC_REJ_INPUT);

   CHECK(strcmp(venc_h264_build_reason_name(VENC_H264_BUILD_REJ_RC), "RC") == 0);

   /* 每帧写表一层：码率出参的帧 QP 31 与本帧的 30 不同。 */
   frame_setup(&FA, 176u, 144u, VENC_H264_PROFILE_BASELINE, 30u,
               VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   rc_cqp_set(&F, VENC_RC_FRAME_I, 31u);
   CHECK(venc_rc_hw_params(&F, 11u, 9u, &Hw, NULL) == VENC_RC_OK);
   FA.In.Rc = &Hw;
   venc_wtab_init(&FA.Priv, VENC_WTAB_FMT_H264E);
   expect_frame_reject(&FA, VENC_H264_FRAME_REJ_QP, "rc.pic_qp", 31u);
}

/*
 * 结果换成码率的入参：位数是整条码流的长度乘 8，QP 和原样传入，块数是参数集的
 * 宏块数；四个拒绝各一次；Err 可省。
 */
static void
test_rc_result (void)
{
   static TEST_BUILD A;
   VENC_H264_STATUS St;
   VENC_H264_FINISH_ERROR Err;
   VENC_H264_SEQ Seq;
   VENC_RC_RESULT Res;
   uint32_t Bytes;

   build_setup(&A, 176u, 144u, VENC_H264_PROFILE_BASELINE, VENC_H264_FRAME_IDR,
               30u, 0u, 0u, 0u);
   build_ok(&A, "rc result IDR");

   /* 结果判定通过：参数集 21 字节加片数据 1000 字节。 */
   St.Status = 0x00000009u;
   St.StreamBytes = 1000u;
   St.WritePtr = 0x14000A00u;
   St.StreamCap = A.In.StreamCap;
   Seq = A.In.Seq;
   CHECK(venc_h264_finish(&St, &A.Out, &Seq, NULL) == VENC_H264_FINISH_OK);
   CHECK(A.Out.FrameBytes == 1021u);

   /* 1021 字节乘 8 是 8168 位；11 × 9 是 99 个宏块。 */
   memset(&Res, 0xAA, sizeof(Res));
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h264_rc_result(&A.Out, &A.Ps, 2970u, &Res, &Err) ==
         VENC_H264_FINISH_OK);
   CHECK(Res.FrameBits == 8168u);
   CHECK(Res.QpSum == 2970u);
   CHECK(Res.QpBlocks == 99u);
   CHECK(Err.Code == VENC_H264_FINISH_OK);

   /* Out、Ps、Res 为空，或 FrameBytes 为 0（结果判定没有通过）。 */
   CHECK(venc_h264_rc_result(NULL, &A.Ps, 0u, &Res, &Err) ==
         VENC_H264_FINISH_REJ_INPUT);
   CHECK(Err.Code == VENC_H264_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "out") == 0);
   CHECK(venc_h264_rc_result(&A.Out, NULL, 0u, &Res, &Err) ==
         VENC_H264_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "ps") == 0);
   CHECK(venc_h264_rc_result(&A.Out, &A.Ps, 0u, NULL, &Err) ==
         VENC_H264_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "result") == 0);
   Bytes = A.Out.FrameBytes;
   A.Out.FrameBytes = 0u;
   CHECK(venc_h264_rc_result(&A.Out, &A.Ps, 0u, &Res, &Err) ==
         VENC_H264_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "out.frame_bytes") == 0);
   CHECK(Err.Value == 0u);

   /* Err 可省。 */
   A.Out.FrameBytes = Bytes;
   CHECK(venc_h264_rc_result(&A.Out, &A.Ps, 0u, &Res, NULL) ==
         VENC_H264_FINISH_OK);
}

/*
 * 码率出参在调优段的取值：与 tune_setup 相同，另给码率段的取值（可为 NULL），
 * 控制段、基础段与调优段都按它写。
 */
static void
tune_setup_rc (TEST_FRAME *T, uint32_t Type, uint32_t Qp, const VENC_RC_HW *Rc)
{
   frame_setup(T, 176u, 144u, VENC_H264_PROFILE_MAIN, Qp, Type, 1u, 2u, 0u, 0u);
   T->In.Rc = Rc;
   venc_wtab_init(&T->Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_h264_frame_wtab(&T->In, &T->Priv, NULL) == VENC_H264_FRAME_OK);
   CHECK(venc_h264_tune_wtab(&T->In, &T->Priv, NULL) == VENC_H264_TUNE_OK);
   CHECK(T->Priv.Count == TEST_FRAME_COUNT + TEST_TUNE_COUNT);
   venc_wtab_sort(&T->Priv);
}

/*
 * 固定 QP 的码率出参：码率段的九个 QP 调整量与九个偏差阈值都是 0、八个区的 QP
 * 上下限都是本帧的 QP，所以整张写表与不给出参的一帧逐字节相同。
 */
static void
test_rc_tune_cqp_same (void)
{
   static TEST_FRAME A, B;
   VENC_RC_FRAME F;
   VENC_RC_HW Hw;

   /* IDR、QP 30。 */
   tune_setup(&A, VENC_H264_FRAME_IDR, 30u);
   rc_cqp_set(&F, VENC_RC_FRAME_I, 30u);
   CHECK(venc_rc_hw_params(&F, 11u, 9u, &Hw, NULL) == VENC_RC_OK);
   tune_setup_rc(&B, VENC_H264_FRAME_IDR, 30u, &Hw);
   CHECK(memcmp(&A.Priv, &B.Priv, sizeof(A.Priv)) == 0);

   /* P 帧、QP 51。 */
   tune_setup(&A, VENC_H264_FRAME_P, 51u);
   rc_cqp_set(&F, VENC_RC_FRAME_P, 51u);
   CHECK(venc_rc_hw_params(&F, 11u, 9u, &Hw, NULL) == VENC_RC_OK);
   tune_setup_rc(&B, VENC_H264_FRAME_P, 51u, &Hw);
   CHECK(memcmp(&A.Priv, &B.Priv, sizeof(A.Priv)) == 0);
}

/*
 * 码率控制开的一帧：码率段的九个 QP 调整量、九个偏差阈值与八个区的 QP 上下限取
 * 码率出参，其余条目与不给出参的一帧相同。取值的来由是 176×144 的 99 个宏块、
 * 目标 60000 位、宏块 QP 10～51。
 */
static void
test_rc_tune_rc (void)
{
   static TEST_FRAME A, B;
   VENC_RC_FRAME F;
   VENC_RC_HW Hw;
   uint32_t I;

   rc_frame_set(&F);
   CHECK(venc_rc_hw_params(&F, 11u, 9u, &Hw, NULL) == VENC_RC_OK);
   tune_setup_rc(&B, VENC_H264_FRAME_P, 32u, &Hw);
   /* 不给出参的一帧作对照。 */
   tune_setup(&A, VENC_H264_FRAME_P, 32u);

   /* 0x1000、0x1004：QP 调整量 -2、-1、0、1、2 与 0、0、0、1（五位补码）。 */
   check_value(&B.Priv, 0x1000u, 0x002083FEu, "rc.tune.adj0");
   check_value(&B.Priv, 0x1004u, 0x00008000u, "rc.tune.adj1");

   /* 0x1008～0x1014：偏差阈值 ±2083 的四倍与一倍；其后五项按上限放开。 */
   check_value(&B.Priv, 0x1008u, 0xFFFFDF74u, "rc.tune.bias0");
   check_value(&B.Priv, 0x100Cu, 0xFFFFF7DDu, "rc.tune.bias1");
   check_value(&B.Priv, 0x1010u, 0x00000823u, "rc.tune.bias2");
   check_value(&B.Priv, 0x1014u, 0x0000208Cu, "rc.tune.bias3");
   for (I = 4u; I < 9u; I++)
      check_value(&B.Priv, 0x1008u + 4u * I, 0x7FFFFFFFu, "rc.tune.bias");

   /* 0x1030～0x103C：八个区的下限 10（0x0A）、上限 51（0x33），QP 图的模式 1。 */
   check_value(&B.Priv, 0x1030u, 0x0ACCACCAu, "rc.tune.roi_qp0");
   check_value(&B.Priv, 0x1034u, 0x332B32B3u, "rc.tune.roi_qp1");
   check_value(&B.Priv, 0x1038u, 0x0ACCACCAu, "rc.tune.roi_qp2");
   check_value(&B.Priv, 0x103Cu, 0x40000033u, "rc.tune.roi_qp3");

   /* 控制段与基础段的码率三项同在出参里。 */
   check_value(&B.Priv, 0x0350u, 0x0000B003u, "rc.tune.rc");
   check_value(&B.Priv, 0x0354u, 0x2B320000u, "rc.tune.rc_qp");
   check_value(&B.Priv, 0x0358u, 0x000025E0u, "rc.tune.rc_target");
   check_value(&A.Priv, 0x0350u, 0x00000000u, "rc.tune.none.rc");

   /* 三段之外逐条相同：偏移一一对应，值与标志都不变。 */
   CHECK(A.Priv.Count == B.Priv.Count);
   for (I = 0u; I < A.Priv.Count; I++) {
      uint32_t Reg = A.Priv.Entry[I].Reg;
      int RcSeg = ((Reg >= 0x0350u && Reg <= 0x0358u) ||
                   (Reg >= 0x1000u && Reg <= 0x1028u) ||
                   (Reg >= 0x1030u && Reg <= 0x103Cu)) ? 1 : 0;

      if (B.Priv.Entry[I].Reg != Reg) {
         printf("FAIL rc tune: entry %u 0x%04X vs 0x%04X\n", I,
                B.Priv.Entry[I].Reg, Reg);
         failures++;
         break;
      }
      if (RcSeg != 0)
         continue;
      if (A.Priv.Entry[I].Value != B.Priv.Entry[I].Value ||
          A.Priv.Entry[I].Flags != B.Priv.Entry[I].Flags) {
         printf("FAIL rc tune: 0x%04X = 0x%08X flags %u, want 0x%08X flags %u\n",
                Reg, B.Priv.Entry[I].Value, B.Priv.Entry[I].Flags,
                A.Priv.Entry[I].Value, A.Priv.Entry[I].Flags);
         failures++;
      }
   }
}

/*
 * 码率出参的帧 QP 与本帧不同时拒绝；入口一层给码率控制开的 P 帧也把出参写进
 * 调优段（入口按出参的 QP 写帧，所以两处的 QP 相同）。
 */
static void
test_rc_tune_reject (void)
{
   static TEST_FRAME A;
   static TEST_BUILD C;
   VENC_RC_FRAME F;
   VENC_RC_HW Hw;

   /* 每帧写表一层：本帧 QP 30、出参的帧 QP 31。 */
   frame_setup(&A, 176u, 144u, VENC_H264_PROFILE_MAIN, 30u, VENC_H264_FRAME_P,
               1u, 2u, 0u, 0u);
   rc_cqp_set(&F, VENC_RC_FRAME_P, 31u);
   CHECK(venc_rc_hw_params(&F, 11u, 9u, &Hw, NULL) == VENC_RC_OK);
   A.In.Rc = &Hw;
   expect_tune_reject(&A, VENC_H264_TUNE_REJ_QP, "rc.pic_qp", 31u);

   /* 入口一层：入参写 QP 30，入口按出参的 QP 32 写帧。 */
   build_setup(&C, 176u, 144u, VENC_H264_PROFILE_MAIN, VENC_H264_FRAME_P, 30u,
               1u, 2u, 1u);
   rc_frame_set(&F);
   C.In.Rc = &F;
   build_ok(&C, "rc build tune");
   check_value(&C.Priv, 0x1000u, 0x002083FEu, "rc build adj0");
   check_value(&C.Priv, 0x1008u, 0xFFFFDF74u, "rc build bias0");
   check_value(&C.Priv, 0x1030u, 0x0ACCACCAu, "rc build roi_qp0");
}

int
main (void)
{
   test_bits_escape();
   test_bits_escape_roundtrip();
   test_bits_codes();
   test_levels();
   test_bytes();
   test_roundtrip();
   test_escape_scan();
   test_rejects();
   test_level_floor();
   test_frame_176x144_idr();
   test_frame_176x144_p();
   test_frame_66x66_level10();
   test_frame_1920x1080_crop();
   test_frame_2048x1080_100ms();
   test_frame_4096x2304();
   test_frame_deblock_offsets();
   test_frame_rejects();
   test_frame_refmark();
   test_tune_idr();
   test_tune_p();
   test_tune_coverage();
   test_tune_scale();
   test_tune_rejects();
   test_build_two_frames();
   test_build_idr_i_p();
   test_build_rejects();
   test_finish();
   test_sequence_advance();
   test_rc_cqp_same();
   test_rc_build_rc();
   test_rc_build_rejects();
   test_rc_result();
   test_rc_tune_cqp_same();
   test_rc_tune_rc();
   test_rc_tune_reject();

   if (failures != 0) {
      printf("venc_h264_ps: %d failure(s)\n", failures);
      return 1;
   }
   printf("venc_h264_ps: all passed\n");
   return 0;
}
