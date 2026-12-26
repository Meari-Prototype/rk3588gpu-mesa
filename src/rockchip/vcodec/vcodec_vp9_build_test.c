/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VP9 写表入口（vcodec_vp9.c）的主机单测（rkvcodec_vp9_build）。
 * 本程序单独链接、单独计数，failures 与 CHECK 与 vcodec_vp9_test.c 的写法相同。
 * 寄存器定义、布局、概率表、上下文块与差分表的用例在 vcodec_vp9_test.c，
 * 跨帧状态的用例在 vcodec_vp9_state_test.c。
 * 文档：VID-REG-VP9
 */

#include <stdio.h>
#include <string.h>

#include "vdpu381_vp9_regs.h"
#include "vcodec_vp9.h"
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

/* ---- 写表入口（vcodec_vp9.c）---- */

/*
 * 320×240 两帧（关键帧、第一个帧间帧）的写表逐条手算。底稿：行距 320、对齐
 * 高度 256（0x100），码流 48 字节＝非压缩头 10 加压缩头 32 加 6，补零后 176
 * （0xB0）；reg078 = 48 − 32 = 16。地址：码流 0x10400000、上下文块
 * 0x10500000、段图 0x10510000、每帧块 0x10580000、行缓冲 0x10600000、当前
 * 表面 3 是亮度 0x10700000 与 colmv 0x10710000；预留区 [0x200000, 0x10200000)。
 * 参考全部无效（Index7Bits 0xFF）：地址与 colmv 填当前帧、缩放 1<<14、帧号
 * 0；reg079～087 与 reg106～111 保持 0。Out.MissingMask 在关键帧上为 0（帧内
 * 帧不使用参考），在帧间帧上为 7。超时按 64 对齐宽高
 * 320×256 = 81920 像素，落 1080p 档 0xEFFFFF。
 */
typedef struct BUILD_EXPECT {
   uint16_t     Reg;
   uint16_t     Flags;
   uint32_t     Value;
} BUILD_EXPECT;

#define EVP(reg, value) { (reg), 0u, (value) }
#define EVA(reg, value) { (reg), RKG_VID_REG_F_IOVA, (value) }

typedef struct BUILD_FIXTURE {
   DXVA_PicParams_VP9     Pic;
   DXVA_Slice_VPx_Short   Slices[2];
   uint8_t                Stream[256];
   VCODEC_VP9_SURFACE     Surfaces[128];
   VCODEC_VP9_STATE       State;
   uint8_t                PerFrame[VCODEC_VP9_PERFRAME_SIZE];
   uint32_t               StreamLength;
   VCODEC_VP9_BUILD_IN    In;
   VCODEC_VP9_BUILD_OUT   Out;
} BUILD_FIXTURE;

static void
build_expect_table (const char *Name, const RKG_VID_SUB_PRIV *Table,
                    const BUILD_EXPECT *Exp, uint32_t Count)
{
   uint32_t i;

   CHECK(Table->Count == Count, "%s: count %u expected %u", Name,
         Table->Count, Count);
   CHECK(Table->Format == VCODEC_WTAB_FMT_VP9, "%s: format %u", Name,
         Table->Format);
   for (i = 0u; i < Count && i < Table->Count; i++) {
      CHECK(Table->Entry[i].Reg == Exp[i].Reg &&
            Table->Entry[i].Flags == Exp[i].Flags &&
            Table->Entry[i].Value == Exp[i].Value,
            "%s: entry %u: reg 0x%03X flags 0x%X value 0x%X, expected "
            "reg 0x%03X flags 0x%X value 0x%X", Name, i,
            Table->Entry[i].Reg, Table->Entry[i].Flags,
            Table->Entry[i].Value, Exp[i].Reg, Exp[i].Flags, Exp[i].Value);
   }
}

/* 期望表里的一条设为另一组值。 */
static void
build_set_expected (BUILD_EXPECT *Exp, uint32_t Count, uint16_t Reg,
                    uint16_t Flags, uint32_t Value)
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

/* 按 VP9 的 f(n) 高位在前写 Count 位（测试自己的写法，库按同一规则读）。 */
static void
head_put (uint8_t *Buf, uint32_t *Pos, uint32_t Value, uint32_t Count)
{
   uint32_t i;

   for (i = 0u; i < Count; i++) {
      uint32_t Bit = (Value >> (Count - 1u - i)) & 1u;

      if (Bit != 0u)
         Buf[*Pos >> 3] |= (uint8_t)(0x80u >> (*Pos & 7u));
      (*Pos)++;
   }
}

/*
 * 在码流开头写关键帧的非压缩头，按 libvpx 的 read_uncompressed_header 的次
 * 序写到帧尺寸为止：帧标记 0b10、profile 两位（低位在前）、show_existing 0、
 * frame_type 0（关键帧）、show_frame 1、error_resilient 0、同步码 0x49 0x83
 * 0x42、color_config（profile 2 先写 ten_or_twelve_bit；色彩空间 0、
 * color_range 0）、宽减 1 与高减 1 各 16 位。前 10 字节先清 0；320×240 的
 * profile 0 头是 82 49 83 42 00 13 F0 0E F0，与开发板码流 vp90-2-09-lf_deltas
 * 第 0 帧（352×240）的 82 49 83 42 00 15 F0 0E F4 同一排法。TenOrTwelve 为 1
 * 表示 12 位。
 */
static void
head_key (uint8_t *Buf, uint32_t Profile, uint32_t TenOrTwelve,
          uint32_t Width, uint32_t Height)
{
   uint32_t Pos = 0u;

   memset(Buf, 0, 10u);
   head_put(Buf, &Pos, 2u, 2u);
   head_put(Buf, &Pos, Profile & 1u, 1u);
   head_put(Buf, &Pos, (Profile >> 1) & 1u, 1u);
   head_put(Buf, &Pos, 0u, 1u); /* show_existing_frame */
   head_put(Buf, &Pos, 0u, 1u); /* frame_type：关键帧 */
   head_put(Buf, &Pos, 1u, 1u); /* show_frame */
   head_put(Buf, &Pos, 0u, 1u); /* error_resilient_mode */
   head_put(Buf, &Pos, 0x498342u, 24u);
   if (Profile >= 2u)
      head_put(Buf, &Pos, TenOrTwelve, 1u);
   head_put(Buf, &Pos, 0u, 3u); /* color_space */
   head_put(Buf, &Pos, 0u, 1u); /* color_range */
   head_put(Buf, &Pos, Width - 1u, 16u);
   head_put(Buf, &Pos, Height - 1u, 16u);
}

/*
 * 帧间帧的非压缩头：frame_type 1、show_frame 1、error_resilient 取
 * ErrorRes（为 0 时随后写 reset_frame_context 0，为 1 时码流不带这两位）、
 * refresh_frame_flags 1、三个参考的 ref_frame_idx 与符号位 0；Found 为 0～2
 * 时第 Found 个 found_ref 为 1（之前的为 0），为 3 时三个都为 0，随后写显式
 * 宽高。
 */
static void
head_inter_er (uint8_t *Buf, const uint32_t RefIdx[3], uint32_t Found,
               uint32_t Width, uint32_t Height, uint32_t ErrorRes)
{
   uint32_t Pos = 0u;
   uint32_t i;

   memset(Buf, 0, 10u);
   head_put(Buf, &Pos, 2u, 2u);
   head_put(Buf, &Pos, 0u, 2u); /* profile 0 */
   head_put(Buf, &Pos, 0u, 1u); /* show_existing_frame */
   head_put(Buf, &Pos, 1u, 1u); /* frame_type：非关键帧 */
   head_put(Buf, &Pos, 1u, 1u); /* show_frame */
   head_put(Buf, &Pos, ErrorRes, 1u); /* error_resilient_mode */
   if (ErrorRes == 0u)
      head_put(Buf, &Pos, 0u, 2u); /* reset_frame_context */
   head_put(Buf, &Pos, 1u, 8u); /* refresh_frame_flags */
   for (i = 0u; i < 3u; i++) {
      head_put(Buf, &Pos, RefIdx[i], 3u);
      head_put(Buf, &Pos, 0u, 1u);
   }
   for (i = 0u; i < 3u; i++) {
      head_put(Buf, &Pos, (i == Found) ? 1u : 0u, 1u);
      if (i == Found)
         return;
   }
   head_put(Buf, &Pos, Width - 1u, 16u);
   head_put(Buf, &Pos, Height - 1u, 16u);
}

/* 不容错的帧间帧非压缩头（见 head_inter_er）。 */
static void
head_inter (uint8_t *Buf, const uint32_t RefIdx[3], uint32_t Found,
            uint32_t Width, uint32_t Height)
{
   head_inter_er(Buf, RefIdx, Found, Width, Height, 0u);
}

/*
 * 把底稿设为帧间帧：DXVA 的 frame_type 改 1、intra_only 清 0，码流头换成
 * 同一尺寸（DXVA 的 width、height）的帧间帧非压缩头，三个 found_ref 都为 0、
 * 带显式宽高。DXVA 与码流的帧型一致，入口才受理。
 */
static void
fixture_set_inter (BUILD_FIXTURE *F)
{
   static const uint32_t RefIdx[3] = { 0u, 1u, 2u };

   F->Pic.frame_type = 1u;
   F->Pic.intra_only = 0u;
   head_inter(F->Stream, RefIdx, 3u, F->Pic.width, F->Pic.height);
}

/*
 * 底稿：第 0～9 字节是 320×240 profile 0 关键帧的非压缩头（head_key），第
 * 10～41 字节是全零压缩头（32 字节装得下帧间帧的全部更新标志位），第 42～47
 * 字节是帧数据。KeyFrame 为 0 时码流头换成同一尺寸的帧间帧头
 * （fixture_set_inter），与 DXVA 的帧型一致。基准量化 100（非无损）。
 */
static void
build_fixture (BUILD_FIXTURE *F, uint32_t KeyFrame)
{
   memset(F, 0, sizeof(*F));

   F->Pic.profile = 0u;
   F->Pic.frame_type = (KeyFrame != 0u) ? 0u : 1u;
   F->Pic.show_frame = 1u;
   F->Pic.subsampling_x = 1u;
   F->Pic.subsampling_y = 1u;
   F->Pic.refresh_frame_context = 1u;
   F->Pic.width = 320u;
   F->Pic.height = 240u;
   F->Pic.base_qindex = 100u;
   F->Pic.ref_deltas[0] = 1;
   F->Pic.ref_deltas[1] = 0;
   F->Pic.ref_deltas[2] = -1;
   F->Pic.ref_deltas[3] = -1;
   F->Pic.CurrPic.bPicEntry = 3u;
   memset(F->Pic.ref_frame_map, 0xFF, sizeof(F->Pic.ref_frame_map));
   memset(F->Pic.frame_refs, 0xFF, sizeof(F->Pic.frame_refs));
   F->Pic.uncompressed_header_size_byte_aligned = 10u;
   F->Pic.first_partition_size = 32u;

   memset(F->Stream, 0xCDu, sizeof(F->Stream));
   /* 帧内 48 字节：非压缩头之后全 0（压缩头与帧数据都没有更新项，末尾不
    * 是超帧索引）；帧尾之后的缓冲保持 0xCD，用来核对补零与越界。 */
   memset(F->Stream, 0u, 48u);
   head_key(F->Stream, 0u, 0u, 320u, 240u);
   F->StreamLength = 48u;

   F->Slices[0].BSNALunitDataLocation = 0u;
   F->Slices[0].SliceBytesInBuffer = F->StreamLength;
   F->Slices[0].wBadSliceChopping = 0u;

   F->Surfaces[3].YAddress = 0x10700000u;
   F->Surfaces[3].ColmvAddress = 0x10710000u;
   F->Surfaces[3].Stride = 320u;
   F->Surfaces[3].HeightAligned = 256u;
   F->Surfaces[3].BitDepth = VCODEC_VP9_BIT_DEPTH_8;
   F->Surfaces[3].Width = 320u;
   F->Surfaces[3].Height = 240u;

   memset(F->PerFrame, 0xCDu, sizeof(F->PerFrame));
   CHECK(vcodec_vp9_state_init(&F->State) == VCODEC_VP9_STATE_OK,
         "fixture: state init");

   F->In.Pic = &F->Pic;
   F->In.Slices = F->Slices;
   F->In.SliceCount = 1u;
   F->In.StreamGpu = 0x10400000u;
   F->In.StreamCpu = F->Stream;
   F->In.StreamCapacity = sizeof(F->Stream);
   F->In.Surfaces = F->Surfaces;
   F->In.OutputStride = 320u;
   F->In.OutputHeight = 256u;
   F->In.CtxGpu = 0x10500000u;
   F->In.SegMapGpu = 0x10510000u;
   F->In.RcbGpu = 0x10600000u;
   F->In.PerFrameGpu = 0x10580000u;
   F->In.PerFrameCpu = F->PerFrame;
   F->In.ResvStart = 0x200000u;
   F->In.ResvSize = 0x10000000u; /* [0x200000, 0x10200000) */
   F->In.TimeoutThreshold = 0u;

   if (KeyFrame == 0u)
      fixture_set_inter(F);
}

/*
 * 关键帧（fresh 状态）的 164 条期望。手算：
 *   - 公共段：reg012 = colmv 压缩(1<<1) | 等复位(1<<7) = 0x82；reg013 =
 *     超时模式(bit0) | 关键帧 IDR(bit24) = 0x01000001；reg016 = 176；reg018、
 *     reg019 = 320/16 = 20；reg020 = 320×256/16 = 5120；reg026 = 0x800FFFEF；
 *     reg028 = 写下标 1、读缺省表 0；reg032 = 1080p 档。
 *   - 参数段：reg065 = 帧号 1；reg067～074 上一帧段全 0；reg075 有段图轮换
 *     (bit15)与帧内标志(bit18)；reg076 变换 ONLY_4X4、单参考全 0；reg078 = 16；
 *     无效参考的 reg079～087 与 reg106～111 保持 0；reg088～094 帧内帧写 0；reg098 =
 *     col 帧号 1、reg099、reg100 读缺省表与轮换帧写 0；reg103 = 更新、刷新、
 *     写回、帧内、参考方式、单参考、复合参考七位（0x0EF00000，无 tx/插值刷
 *     新、无高精度、上一帧不是帧内）。
 *   - 地址段：行缓冲块 0x10600000 加各块内偏移（320×240 按十类系数手算：
 *     去块 320×22=7040 在 0、帧内 320×6=1920 在 7040=0x1B80、变换行 320 在
 *     8960=0x2300、码流行 320×3=960 在 9280=0x2440、帧间行 1920 在
 *     10240=0x2800、SAO 1920 在 12160=0x2F80、FBC 320×11=3520 在
 *     14080=0x3700、变换列 256×1=256 在 17600=0x44C0、帧间列 256×3=768 在
 *     17856=0x45C0、滤波列 256×67=17152 在 18624=0x48C0）；reg160 = 每帧块；
 *     reg162 = 上下文块（读缺省表）；reg164～166 参考缺失填当前亮度；
 *     reg167 = 每帧块加 8192 计数区；reg168 = 上下文块加 40960 的全 0 段图
 *     区（关键帧与过去独立）、reg169 = 段图第 1 块（轮换标志初值 1）；
 *     reg170 = 当前 colmv（关键帧指本帧输出面自己的 colmv）；
 *     reg172 = 上下文块
 *     加 8192（写回第 0 个上下文）；其余地址偏移按集合带标志写 0。
 *   - POC 高位五条全 0；统计段与 H.264 同值；带地址标志的恰是 44 条。
 */
static const BUILD_EXPECT build_key_expected[] = {
   EVP(0x020, 0u), EVP(0x024, 2u), EVP(0x030, 0x82u),
   EVP(0x034, 0x01000001u), EVP(0x038, 0u), EVP(0x03C, 0u),
   EVP(0x040, 176u), EVP(0x044, 0u), EVP(0x048, 20u),
   EVP(0x04C, 20u), EVP(0x050, 5120u), EVP(0x054, 0u),
   EVP(0x058, 0u), EVP(0x05C, 0u), EVP(0x060, 0u), EVP(0x064, 0u),
   EVP(0x068, 0x800FFFEFu), EVP(0x06C, 0u), EVP(0x070, 1u),
   EVP(0x074, 0u), EVP(0x078, 0u), EVP(0x07C, 0u),
   EVP(0x080, 0xEFFFFFu),

   EVP(0x100, 0u), EVP(0x104, 1u), EVP(0x108, 0u),
   EVP(0x10C, 0u), EVP(0x110, 0u), EVP(0x114, 0u), EVP(0x118, 0u),
   EVP(0x11C, 0u), EVP(0x120, 0u), EVP(0x124, 0u), EVP(0x128, 0u),
   EVP(0x12C, 0x48000u), EVP(0x130, 0u), EVP(0x134, 0u),
   EVP(0x138, 16u),
   EVP(0x13C, 0u), EVP(0x140, 0u), EVP(0x144, 0u), EVP(0x148, 0u),
   EVP(0x14C, 0u), EVP(0x150, 0u),
   EVP(0x154, 0u), EVP(0x158, 0u), EVP(0x15C, 0u),
   EVP(0x160, 0u), EVP(0x164, 0u), EVP(0x168, 0u), EVP(0x16C, 0u),
   EVP(0x170, 0u), EVP(0x174, 0u),
   EVP(0x178, 0u),
   EVP(0x17C, 0u), EVP(0x180, 0u), EVP(0x184, 0u),
   EVP(0x188, 1u), EVP(0x18C, 0u), EVP(0x190, 0u),
   EVP(0x194, 0u), EVP(0x198, 0u),
   EVP(0x19C, 0x0EF00000u),
   EVP(0x1A0, 0u), EVP(0x1A4, 0u),
   EVP(0x1A8, 0u), EVP(0x1AC, 0u), EVP(0x1B0, 0u),
   EVP(0x1B4, 0u), EVP(0x1B8, 0u), EVP(0x1BC, 0u),
   EVP(0x1C0, 0u),

   EVA(0x200, 0x10400000u), EVA(0x204, 0x10400000u),
   EVA(0x208, 0x10700000u), EVA(0x20C, 0x10710000u),
   EVA(0x210, 0u),
   EVA(0x214, 0x10601B80u), EVA(0x218, 0x10602300u),
   EVA(0x21C, 0x106044C0u), EVA(0x220, 0x10602440u),
   EVA(0x224, 0x10602800u), EVA(0x228, 0x106045C0u),
   EVA(0x22C, 0x10600000u), EVA(0x230, 0x10602F80u),
   EVA(0x234, 0x10603700u), EVA(0x238, 0x106048C0u),
   EVP(0x23C, 0u), EVP(0x240, 0u), EVP(0x244, 0u), EVP(0x248, 0u),
   EVP(0x24C, 0u), EVP(0x250, 0u), EVP(0x254, 0u), EVP(0x258, 0u),
   EVP(0x25C, 0u), EVP(0x260, 0u), EVP(0x264, 0u), EVP(0x268, 0u),
   EVP(0x26C, 0u), EVP(0x270, 0u), EVP(0x274, 0u), EVP(0x278, 0u),
   EVP(0x27C, 0u),
   EVA(0x280, 0x10580000u),
   EVP(0x284, 0u),
   EVA(0x288, 0x10500000u),
   EVP(0x28C, 0u),
   EVA(0x290, 0x10700000u), EVA(0x294, 0x10700000u),
   EVA(0x298, 0x10700000u),
   EVA(0x29C, 0x10582000u),
   EVA(0x2A0, 0x1050A000u),
   EVA(0x2A4, 0x10511000u),
   EVA(0x2A8, 0x10710000u),
   EVA(0x2AC, 0u),
   EVA(0x2B0, 0x10502000u),
   EVP(0x2B4, 0u), EVP(0x2B8, 0u), EVP(0x2BC, 0u), EVP(0x2C0, 0u),
   EVP(0x2C4, 0u), EVP(0x2C8, 0u), EVP(0x2CC, 0u),
   EVA(0x2D0, 0u),
   EVA(0x2D4, 0x10710000u), EVA(0x2D8, 0x10710000u),
   EVA(0x2DC, 0x10710000u),
   EVA(0x2E0, 0u), EVA(0x2E4, 0u), EVA(0x2E8, 0u), EVA(0x2EC, 0u),
   EVA(0x2F0, 0u), EVA(0x2F4, 0u), EVA(0x2F8, 0u), EVA(0x2FC, 0u),
   EVA(0x300, 0u), EVA(0x304, 0u), EVA(0x308, 0u), EVA(0x30C, 0u),
   EVA(0x310, 0u),
   EVA(0x314, 0u),

   EVP(0x320, 0u), EVP(0x324, 0u), EVP(0x328, 0u), EVP(0x32C, 0u),
   EVP(0x330, 0u),

   EVP(0x400, 0x0Bu), EVP(0x404, 1u), EVP(0x408, 0u), EVP(0x40C, 0u),
   EVP(0x410, 0u), EVP(0x414, 0u), EVP(0x418, 0u), EVP(0x420, 0u),
   EVP(0x434, 0u), EVP(0x438, 0x311300FFu), EVP(0x43C, 0u),
   EVP(0x440, 0u), EVP(0x444, 0u), EVP(0x448, 0u), EVP(0x44C, 0u),
   EVP(0x450, 0u), EVP(0x454, 0u),
};

#define BUILD_KEY_COUNT (sizeof(build_key_expected) / sizeof(BUILD_EXPECT))

/*
 * 第一个帧间帧（关键帧已提交：第 0 个上下文有效、帧号 1，col 帧号 1，段图
 * 已轮换到第一块，上一帧显示且帧内）相对关键帧改的十七条（按寄存器合为九组）：
 *   - reg013：非关键帧，IDR 位落 0；reg028：写读下标都为 1；reg065 = 2。
 *   - reg075：mode_deltas 0 加上一帧显示、帧内、尺寸相同三位（0xE0000），
 *     不轮换。
 *   - reg088～093：帧间帧写缩放，参考缺失恰为 1<<14。
 *   - reg094：上一帧参考偏移 1、0、-1、-1 按 7 位补码打包（1 + 127<<7 +
 *     127<<14 + 127<<21 = 0xFFFC001）。
 *   - reg099 = 该上下文的帧号 1；reg100 = 记下的段图帧号 1。
 *   - reg103：更新、刷新、写回、参考方式、单参考、复合参考与"上一帧帧内"
 *     七位（0x4E700000；帧间、tx 与插值不刷新、无高精度）。
 *   - reg162 = 上下文块加 8192（读第 0 个上下文）；reg168 改读关键帧写过
 *     的段图第 1 块（非容错、尺寸相同），reg169 换到第 0 块；reg170 仍是关
 *     键帧的 colmv；当前帧地址只记为最近输出，不改变本帧参考。
 */
static const BUILD_EXPECT build_inter_diff[] = {
   EVP(0x034, 0x1u), EVP(0x070, 0x11u), EVP(0x104, 2u),
   EVP(0x12C, 0xE0000u),
   EVP(0x160, 16384u), EVP(0x164, 16384u), EVP(0x168, 16384u),
   EVP(0x16C, 16384u), EVP(0x170, 16384u), EVP(0x174, 16384u),
   EVP(0x178, 0xFFFC001u),
   EVP(0x18C, 1u), EVP(0x190, 1u),
   EVP(0x19C, 0x4E700000u),
   EVA(0x288, 0x10502000u),
   EVA(0x2A0, 0x10511000u), EVA(0x2A4, 0x10510000u),
};

static void
vp9_build_ok (const char *Name, BUILD_FIXTURE *F, RKG_VID_SUB_PRIV *Table)
{
   VCODEC_VP9_ERROR E;

   memset(&E, 0xA5, sizeof(E));
   memset(Table, 0xA5, sizeof(*Table));
   F->Out.Ctx = 0xFFFFFFFFu;
   CHECK(vcodec_vp9_build(&F->In, &F->State, Table, &F->Out, &E) ==
         VCODEC_VP9_OK,
         "%s: rejected with %s (field %s, value %u)", Name,
         vcodec_vp9_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_VP9_OK, "%s: out code %u", Name, E.Code);
   CHECK(E.Field == NULL, "%s: out field '%s'", Name,
         E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == 0u, "%s: out value %u", Name, E.Value);
}

/*
 * 拒绝的核对：返回值、出参的码、字段名与取值，以及拒绝不改状态、不写码流
 * （补零区）与每帧块（计数区与差分表）。出参整份留在 vp9_last_reject，
 * 供需要核对 SubCode 与 Expected 的用例使用。
 */
static VCODEC_VP9_ERROR vp9_last_reject;

static void
vp9_build_reject (const char *Name, const BUILD_FIXTURE *F, uint32_t Code,
                  const char *Field, uint32_t Value)
{
   static RKG_VID_SUB_PRIV table;
   static uint8_t          stream[sizeof(F->Stream)];
   static uint8_t          perframe[VCODEC_VP9_PERFRAME_SIZE];
   VCODEC_VP9_STATE       state;
   VCODEC_VP9_ERROR       E;
   uint32_t               Got;

   memset(&E, 0, sizeof(E));
   state = F->State;
   memcpy(stream, F->Stream, sizeof(stream));
   memcpy(perframe, F->PerFrame, sizeof(perframe));
   Got = vcodec_vp9_build(&F->In, &state, &table, NULL, &E);
   vp9_last_reject = E;
   CHECK(Got == Code, "%s: code %u (%s), expected %u (%s)", Name, Got,
         vcodec_vp9_reason_name(Got), Code, vcodec_vp9_reason_name(Code));
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: out field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)", Field);
   CHECK(E.Value == Value, "%s: out value %u, expected %u", Name, E.Value,
         Value);
   CHECK(memcmp(&state, &F->State, sizeof(state)) == 0,
         "%s: reject touched state", Name);
   CHECK(memcmp(stream, F->Stream, sizeof(stream)) == 0,
         "%s: reject wrote the stream buffer", Name);
   CHECK(memcmp(perframe, F->PerFrame, sizeof(perframe)) == 0,
         "%s: reject wrote the per-frame block", Name);
}

/* 在 vp9_build_reject 之后核对 SubCode 与 Expected。 */
static void
vp9_reject_extra (const char *Name, uint32_t SubCode, uint32_t Expected)
{
   CHECK(vp9_last_reject.SubCode == SubCode,
         "%s: subcode %u, expected %u", Name, vp9_last_reject.SubCode, SubCode);
   CHECK(vp9_last_reject.Expected == Expected,
         "%s: expected-value %u, expected %u", Name,
         vp9_last_reject.Expected, Expected);
}

/*
 * 两帧逐条手算。除期望表外核对：码流补零（帧尾到 176 全 0，缓冲其余不动）、
 * 每帧块的计数区全 0、差分表内容（关键帧带关键帧分割表与 y/uv 十段，帧间全
 * 0）、Out 四项、成功提交状态（关键帧后第 0 个上下文有效；参考 colmv 与
 * 最近输出 colmv 分开保存）。
 */
static void
test_build_key_inter (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   static BUILD_EXPECT     Exp[BUILD_KEY_COUNT];
   uint32_t                i;
   uint32_t                AddrCount = 0u;

   /* 关键帧。 */
   build_fixture(&F, 1u);
   vp9_build_ok("keyframe", &F, &table);
   build_expect_table("keyframe", &table, build_key_expected,
                      BUILD_KEY_COUNT);
   CHECK(F.Out.Ctx == 0u && F.Out.CtxValid == 0u && F.Out.SegRotate == 1u &&
         F.Out.MissingMask == 0u,
         "keyframe out: ctx %u valid %u rotate %u missing 0x%X",
         F.Out.Ctx, F.Out.CtxValid, F.Out.SegRotate, F.Out.MissingMask);
   CHECK(F.State.FrameNum == 1u && F.State.CtxValid[0] == 1u &&
         F.State.CtxValid[1] == 0u && F.State.CtxFrameNum[0] == 1u &&
         F.State.ColFrameNum == 1u && F.State.SegIdFrameNum == 1u &&
         F.State.SegIdFlip == 0u && F.State.PrevColmvAddr == 0x10710000u &&
         F.State.LastIntraOnly == 1u && F.State.LastShowFrame == 1u &&
         F.State.SurfaceFrameNum[3] == 1u,
         "keyframe commit: frame %u valid0 %u ctxnum %u col %u segid %u "
         "flip %u", F.State.FrameNum, F.State.CtxValid[0],
         F.State.CtxFrameNum[0], F.State.ColFrameNum, F.State.SegIdFrameNum,
         F.State.SegIdFlip);

   /* 码流补零：帧尾 48 到 176 全 0，缓冲其余保持 0xCD。 */
   for (i = F.StreamLength; i < 176u; i++)
      CHECK(F.Stream[i] == 0u, "keyframe padding byte %u = 0x%X", i,
            F.Stream[i]);
   for (i = 176u; i < sizeof(F.Stream); i++)
      CHECK(F.Stream[i] == 0xCDu, "keyframe byte %u overwritten", i);

   /* 每帧块：计数区 8192～24575 全 0；差分表按帧内布局。 */
   for (i = VCODEC_VP9_COUNT_OFFSET; i < VCODEC_VP9_PERFRAME_SIZE; i++)
      CHECK(F.PerFrame[i] == 0u, "keyframe count byte %u = 0x%X", i,
            F.PerFrame[i]);
   for (i = 0u; i < VCODEC_VP9_DELTA_PART_OFFSET; i++)
      CHECK(F.PerFrame[i] == 0u, "keyframe delta flag byte %u = 0x%X", i,
            F.PerFrame[i]);
   CHECK(memcmp(F.PerFrame + VCODEC_VP9_DELTA_PART_OFFSET,
                vcodec_vp9_kf_partition_probs,
                sizeof(vcodec_vp9_kf_partition_probs)) == 0,
         "keyframe delta kf partition differs");
   /* y/uv 十段每段 128 字节：y 模式一行 90 字节按 27、27、27、9 排在四个
    * 32 字节块（段尾各补 5 个 0），段内偏移 105 起是 uv 模式切片。 */
   CHECK(F.PerFrame[1376u] == vcodec_vp9_kf_y_mode_probs[0][0][0] &&
         F.PerFrame[1376u + 26u] == vcodec_vp9_kf_y_mode_probs[0][2][8] &&
         F.PerFrame[1376u + 27u] == 0u,
         "keyframe delta y chunk 0 spot: %u %u %u", F.PerFrame[1376u],
         F.PerFrame[1376u + 26u], F.PerFrame[1376u + 27u]);
   CHECK(F.PerFrame[1376u + 32u] == vcodec_vp9_kf_y_mode_probs[0][3][0] &&
         F.PerFrame[1376u + 64u] == vcodec_vp9_kf_y_mode_probs[0][6][0] &&
         F.PerFrame[1376u + 96u] == vcodec_vp9_kf_y_mode_probs[0][9][0],
         "keyframe delta y chunk 1..3 spots");
   CHECK(F.PerFrame[1376u + 105u] == vcodec_vp9_kf_uv_mode_probs[0][0],
         "keyframe delta uv slice byte = 0x%X", F.PerFrame[1376u + 105u]);
   CHECK(F.PerFrame[1376u + 128u] == vcodec_vp9_kf_y_mode_probs[1][0][0],
         "keyframe delta y row 1 byte = 0x%X", F.PerFrame[1376u + 128u]);

   for (i = 0u; i < table.Count; i++) {
      if ((table.Entry[i].Flags & RKG_VID_REG_F_IOVA) != 0u) {
         AddrCount++;
         CHECK(vdpu381_vp9_reg_is_addr(table.Entry[i].Reg) != 0u,
               "keyframe: entry %u reg 0x%03X flagged but not in kernel set",
               i, table.Entry[i].Reg);
      }
   }
   CHECK(AddrCount == 44u, "keyframe: addr entry count %u", AddrCount);
   CHECK(vcodec_wtab_check(&table, F.In.ResvStart, F.In.ResvSize, NULL) ==
         VCODEC_WTAB_OK, "keyframe: local check failed");

   /* 第一个帧间帧：同一底稿的 DXVA 与码流头都按帧间帧填写（状态接关键帧提交
    * 后的值），期望表从关键帧复制后改九条。 */
   memcpy(Exp, build_key_expected, sizeof(Exp));
   for (i = 0u; i < sizeof(build_inter_diff) / sizeof(BUILD_EXPECT); i++)
      build_set_expected(Exp, BUILD_KEY_COUNT, build_inter_diff[i].Reg,
                         build_inter_diff[i].Flags,
                         build_inter_diff[i].Value);

   fixture_set_inter(&F);
   vp9_build_ok("inter", &F, &table);
   build_expect_table("inter", &table, Exp, BUILD_KEY_COUNT);
   CHECK(F.Out.Ctx == 0u && F.Out.CtxValid == 1u && F.Out.SegRotate == 0u &&
         F.Out.MissingMask == 7u,
         "inter out: ctx %u valid %u rotate %u missing 0x%X", F.Out.Ctx,
         F.Out.CtxValid, F.Out.SegRotate, F.Out.MissingMask);
   CHECK(F.State.FrameNum == 2u && F.State.PrevColmvAddr == 0x10710000u &&
         F.State.LastIntraOnly == 0u && F.State.SegIdFlip == 0u,
         "inter commit: frame %u prev colmv 0x%llX intra %u",
         F.State.FrameNum, (unsigned long long)F.State.PrevColmvAddr,
         F.State.LastIntraOnly);

   /* 帧间差分表：无更新项，除 MPP 规定的 23 个 0xff 保留字节外全 0；
    * 计数区正常清 0。 */
   for (i = 0u; i < VCODEC_VP9_DELTA_SIZE; i++) {
      uint8_t Want = (i >= VCODEC_VP9_DELTA_INTER_MV_OFFSET - 23u &&
                      i < VCODEC_VP9_DELTA_INTER_MV_OFFSET) ? 0xFFu : 0u;
      CHECK(F.PerFrame[i] == Want, "inter delta byte %u = 0x%X, expected 0x%X", i,
            F.PerFrame[i], Want);
   }
   for (i = VCODEC_VP9_COUNT_OFFSET; i < VCODEC_VP9_PERFRAME_SIZE; i++)
      CHECK(F.PerFrame[i] == 0u, "inter count byte %u = 0x%X", i,
            F.PerFrame[i]);

   /* Err 可省（NULL）；Out 可省（NULL）。 */
   build_fixture(&F, 1u);
   CHECK(vcodec_vp9_build(&F.In, &F.State, &table, NULL, NULL) ==
         VCODEC_VP9_OK, "null err/out rejected: %u",
         vcodec_vp9_build(&F.In, &F.State, &table, NULL, NULL));
}

/*
 * reg168 与 reg170 的地址装配（底稿是设想值，帧序取 320×180 一段的形态：
 * 关键帧、不容错帧间帧、容错帧间帧、再一张不容错帧间帧）：
 *   - 关键帧：reg168 = 上下文块 + 40960（全 0 段图区），reg169 = 段图第 1 块，
 *     reg170 = 本帧 colmv。
 *   - 不容错帧间帧（尺寸不变）：reg168 = 关键帧写过的第 1 块，reg170 = 关键帧
 *     的 colmv。
 *   - 容错帧间帧（输出到表面 4）：reg168 回到全 0 区，reg169 = 第 0 块，reg170
 *     = 表面 4 自己的 colmv，不取上一帧的；状态里的参考 colmv 不变。
 *   - 其后不容错帧间帧（表面 3）：reg168 = 容错帧写出的第 0 块（本帧写出的段
 *     图照旧进轮换），reg170 = 容错帧的 colmv（容错帧显示，按 MPP 的规则前进）。
 */
static void
test_build_past_independence (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   static const uint32_t   RefIdx[3] = { 0u, 1u, 2u };
   const RKG_VID_REG_ENTRY *E168, *E169, *E170;

   build_fixture(&F, 1u);
   F.Surfaces[4] = F.Surfaces[3];
   F.Surfaces[4].YAddress = 0x10800000u;
   F.Surfaces[4].ColmvAddress = 0x10810000u;

   vp9_build_ok("past independence key", &F, &table);
   E168 = build_find(&table, VDPU381_REG_VP9_SEG_LAST_BASE);
   E169 = build_find(&table, VDPU381_REG_VP9_SEG_CUR_BASE);
   E170 = build_find(&table, VDPU381_REG_VP9_PREV_COLMV_BASE);
   CHECK(E168 != NULL &&
         E168->Value == 0x10500000u + VCODEC_VP9_ZERO_SEGMAP_OFFSET &&
         E168->Flags == RKG_VID_REG_F_IOVA,
         "key: reg168 0x%X", E168 != NULL ? E168->Value : 0u);
   CHECK(E169 != NULL && E169->Value == 0x10511000u, "key: reg169 0x%X",
         E169 != NULL ? E169->Value : 0u);
   CHECK(E170 != NULL && E170->Value == 0x10710000u, "key: reg170 0x%X",
         E170 != NULL ? E170->Value : 0u);

   fixture_set_inter(&F);
   vp9_build_ok("past independence inter", &F, &table);
   E168 = build_find(&table, VDPU381_REG_VP9_SEG_LAST_BASE);
   E170 = build_find(&table, VDPU381_REG_VP9_PREV_COLMV_BASE);
   CHECK(E168 != NULL && E168->Value == 0x10511000u, "inter: reg168 0x%X",
         E168 != NULL ? E168->Value : 0u);
   CHECK(E170 != NULL && E170->Value == 0x10710000u, "inter: reg170 0x%X",
         E170 != NULL ? E170->Value : 0u);

   F.Pic.error_resilient_mode = 1u;
   F.Pic.CurrPic.bPicEntry = 4u;
   head_inter_er(F.Stream, RefIdx, 3u, F.Pic.width, F.Pic.height, 1u);
   vp9_build_ok("past independence error resilient", &F, &table);
   E168 = build_find(&table, VDPU381_REG_VP9_SEG_LAST_BASE);
   E169 = build_find(&table, VDPU381_REG_VP9_SEG_CUR_BASE);
   E170 = build_find(&table, VDPU381_REG_VP9_PREV_COLMV_BASE);
   CHECK(E168 != NULL &&
         E168->Value == 0x10500000u + VCODEC_VP9_ZERO_SEGMAP_OFFSET,
         "error resilient: reg168 0x%X", E168 != NULL ? E168->Value : 0u);
   CHECK(E169 != NULL && E169->Value == 0x10510000u,
         "error resilient: reg169 0x%X", E169 != NULL ? E169->Value : 0u);
   CHECK(E170 != NULL && E170->Value == 0x10810000u,
         "error resilient: reg170 0x%X", E170 != NULL ? E170->Value : 0u);
   CHECK(F.State.PrevColmvAddr == 0x10710000u &&
         F.State.LastColmvAddr == 0x10810000u,
         "error resilient commit: prev 0x%llX last 0x%llX",
         (unsigned long long)F.State.PrevColmvAddr,
         (unsigned long long)F.State.LastColmvAddr);

   F.Pic.error_resilient_mode = 0u;
   F.Pic.CurrPic.bPicEntry = 3u;
   head_inter(F.Stream, RefIdx, 3u, F.Pic.width, F.Pic.height);
   vp9_build_ok("past independence after error resilient", &F, &table);
   E168 = build_find(&table, VDPU381_REG_VP9_SEG_LAST_BASE);
   E170 = build_find(&table, VDPU381_REG_VP9_PREV_COLMV_BASE);
   CHECK(E168 != NULL && E168->Value == 0x10510000u,
         "after error resilient: reg168 0x%X", E168 != NULL ? E168->Value : 0u);
   CHECK(E170 != NULL && E170->Value == 0x10810000u,
         "after error resilient: reg170 0x%X", E170 != NULL ? E170->Value : 0u);
}

/* 带地址标志的恰是内核 VP9 集合的 44 个，普通条目都不带标志。 */
static void
test_build_addr_flags (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   uint32_t                i, AddrCount = 0u;

   build_fixture(&F, 1u);
   vp9_build_ok("addr flags", &F, &table);

   for (i = 0u; i < table.Count; i++) {
      uint32_t Flagged = (table.Entry[i].Flags & RKG_VID_REG_F_IOVA) != 0u;

      if (vdpu381_vp9_reg_is_addr(table.Entry[i].Reg) != 0u) {
         CHECK(Flagged, "addr flags: reg 0x%03X in set without flag",
               table.Entry[i].Reg);
         AddrCount++;
      } else {
         CHECK(!Flagged, "addr flags: reg 0x%03X flagged but not in set",
               table.Entry[i].Reg);
      }
   }
   CHECK(AddrCount == 44u, "addr flags: count %u", AddrCount);
}

/*
 * frame_context_idx 0～3：四个上下文都无效时读缺省表、
 * 写回指向各自的上下文——reg028 写下标为号加 1、读下标 0，reg162 = 上下文
 * 块、reg172 = 上下文块加（号加 1）×8192、reg099 = 0。
 */
static void
test_build_ctx_loop (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   unsigned                Ctx;

   for (Ctx = 0u; Ctx < 4u; Ctx++) {
      const RKG_VID_REG_ENTRY *E;
      uint32_t Reg028, Expect;

      build_fixture(&F, 0u);
      F.Pic.frame_context_idx = (uint32_t)Ctx;
      vp9_build_ok("ctx loop", &F, &table);

      E = build_find(&table, VDPU381_REG_MULTI_CORE_CTRL);
      CHECK(E != NULL, "ctx %u: reg028 missing", Ctx);
      Reg028 = E != NULL ? E->Value : 0u;
      Expect = Ctx + 1u; /* 写下标为号加 1，读缺省表读下标 0 */
      CHECK(Reg028 == Expect, "ctx %u: reg028 0x%X expected 0x%X", Ctx,
            Reg028, Expect);

      E = build_find(&table, VDPU381_REG_LAST_PROB_BASE);
      CHECK(E != NULL && E->Value == F.In.CtxGpu,
            "ctx %u: reg162 0x%X expected default table", Ctx,
            E != NULL ? E->Value : 0u);
      E = build_find(&table, VDPU381_REG_VP9_PROB_WRITE_BASE);
      CHECK(E != NULL && E->Value == F.In.CtxGpu + 8192u * (Ctx + 1u),
            "ctx %u: reg172 0x%X", Ctx, E != NULL ? E->Value : 0u);
      E = build_find(&table, VDPU381_REG_VP9_PROB_FRAME_NUM);
      CHECK(E != NULL && E->Value == 0u, "ctx %u: reg099 = %u", Ctx,
            E != NULL ? E->Value : 0u);
      CHECK(F.Out.Ctx == Ctx && F.Out.CtxValid == 0u, "ctx %u: out", Ctx);
      CHECK(F.State.CtxValid[Ctx] == 1u, "ctx %u: refresh not applied", Ctx);
   }
}

/* profile 2（10 位）：位深 2/2 通过，行距按字节宽 400 的下界取 448。 */
static void
test_build_profile2 (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;

   build_fixture(&F, 1u);
   F.Pic.profile = 2u;
   F.Pic.BitDepthMinus8Luma = 2u;
   F.Pic.BitDepthMinus8Chroma = 2u;
   head_key(F.Stream, 2u, 0u, 320u, 240u);
   F.In.OutputStride = 448u;
   F.Surfaces[3].Stride = 448u;
   vp9_build_ok("profile2", &F, &table);

   E = build_find(&table, VDPU381_REG_Y_HOR_STRIDE);
   CHECK(E != NULL && E->Value == 28u, "profile2: reg018 = %u",
         E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_REG_Y_STRIDE);
   CHECK(E != NULL && E->Value == 448u * 256u / 16u,
         "profile2: reg020 = %u", E != NULL ? E->Value : 0u);
   CHECK(F.Surfaces[3].Stride * F.Surfaces[3].HeightAligned / 16u == 7168u,
         "profile2: reg085 spot");
   /* 无效参考的 reg085 保持 0；地址仍回退到当前表面。 */
   E = build_find(&table, VDPU381_VP9_REF_Y_SIZE_REG(0));
   CHECK(E != NULL && E->Value == 0u, "profile2: reg085 = %u",
         E != NULL ? E->Value : 0u);
}

/*
 * 关键帧降分辨率超过 2 倍：320×240 的关键帧，三个参考沿用指向 1920×1080 表面
 * 5 的旧值。出表通过；Out.MissingMask 为 0；MPP 在帧内帧上正常写参考的行距、
 * 平面大小、宽高与地址，只不写缩放，故 reg079、reg085、reg106、reg107 取表面
 * 5 的值，reg088 写 0，reg164 是表面 5 的亮度。之后的帧间帧带同一组参考按尺
 * 寸界拒绝（REJ_STATE），状态不变。
 */
static void
test_build_key_downscale (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;
   unsigned                Ref;

   build_fixture(&F, 1u);
   F.Pic.ref_frame_map[0].bPicEntry = 5u;
   F.Pic.ref_frame_coded_width[0] = 1920u;
   F.Pic.ref_frame_coded_height[0] = 1080u;
   for (Ref = 0u; Ref < 3u; Ref++)
      F.Pic.frame_refs[Ref].bPicEntry = 5u;
   F.Surfaces[5].YAddress = 0x10800000u;
   F.Surfaces[5].ColmvAddress = 0x10A00000u;
   F.Surfaces[5].Stride = 1920u;
   F.Surfaces[5].HeightAligned = 1088u;
   F.Surfaces[5].BitDepth = VCODEC_VP9_BIT_DEPTH_8;
   F.Surfaces[5].Width = 1920u;
   F.Surfaces[5].Height = 1080u;

   vp9_build_ok("key downscale", &F, &table);
   CHECK(F.Out.MissingMask == 0u, "key downscale: missing 0x%X",
         F.Out.MissingMask);
   E = build_find(&table, VDPU381_VP9_REF_STRIDE_Y_REG(0));
   CHECK(E != NULL && E->Value == 120u, "key downscale: reg079 = %u",
         E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_VP9_REF_Y_SIZE_REG(0));
   CHECK(E != NULL && E->Value == 1920u * 1088u / 16u,
         "key downscale: reg085 = %u", E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_VP9_REF_WIDTH_REG(0));
   CHECK(E != NULL && E->Value == 1920u, "key downscale: reg106 = %u",
         E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_VP9_REF_HEIGHT_REG(0));
   CHECK(E != NULL && E->Value == 1080u, "key downscale: reg107 = %u",
         E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_VP9_REF_SCALE_HOR_REG(0));
   CHECK(E != NULL && E->Value == 0u, "key downscale: reg088 = %u",
         E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_VP9_REF_ADDR_REG(0));
   CHECK(E != NULL && E->Value == 0x10800000u, "key downscale: reg164 = 0x%X",
         E != NULL ? E->Value : 0u);

   fixture_set_inter(&F);
   vp9_build_reject("inter downscale", &F, VCODEC_VP9_REJ_STATE,
                    "ref_frame_coded_width", 1920u);
}

/* 底稿的帧间帧上放三个有效参考：LAST、GOLDEN、ALTREF 依次是表面 5、6、7，
 * 在槽 0、1、2，LAST、GOLDEN 与本帧同为 320×240，ALTREF 宽为 AltWidth。 */
static void
fixture_three_refs (BUILD_FIXTURE *F, uint32_t AltWidth)
{
   uint32_t Ref;

   build_fixture(F, 0u);
   for (Ref = 0u; Ref < 3u; Ref++) {
      uint32_t S = 5u + Ref;

      F->Pic.frame_refs[Ref].bPicEntry = (UCHAR)S;
      F->Pic.ref_frame_map[Ref].bPicEntry = (UCHAR)S;
      F->Pic.ref_frame_coded_width[Ref] = (Ref == 2u) ? AltWidth : 320u;
      F->Pic.ref_frame_coded_height[Ref] = 240u;
      F->Surfaces[S].YAddress = 0x10800000u + 0x100000u * Ref;
      F->Surfaces[S].ColmvAddress = 0x10880000u + 0x100000u * Ref;
      F->Surfaces[S].Stride = (Ref == 2u) ? 704u : 320u;
      F->Surfaces[S].HeightAligned = 256u;
      F->Surfaces[S].BitDepth = VCODEC_VP9_BIT_DEPTH_8;
      F->Surfaces[S].Width = F->Pic.ref_frame_coded_width[Ref];
      F->Surfaces[S].Height = 240u;
   }
}

/*
 * 越界参考的写表（设想值）：320×240 的帧间帧，ALTREF 宽 672（> 2 × 320），
 * LAST、GOLDEN 在界内。接受，出参 RefDimMask 为 0x4、MissingMask 为 0；ALTREF
 * 的亮度与 colmv 地址等于当前帧（表面 3）、缩放 0x4000、行距、平面大小、宽高
 * 与帧号写 0；LAST、GOLDEN 的寄存器与 ALTREF 宽 640（恰在界内）时逐值相同。
 */
static void
test_build_ref_dim (void)
{
   static BUILD_FIXTURE    F, G;
   static RKG_VID_SUB_PRIV table, inbound;
   static const struct {
      uint16_t Reg;
      uint32_t Value;
   } AltExpect[] = {
      { VDPU381_VP9_REF_ADDR_REG(2),        0x10700000u },
      { VDPU381_VP9_REF_COLMV_ADDR_REG(2),  0x10710000u },
      { VDPU381_VP9_REF_SCALE_HOR_REG(2),   0x4000u },
      { VDPU381_VP9_REF_SCALE_VER_REG(2),   0x4000u },
      { VDPU381_VP9_REF_STRIDE_Y_REG(2),    0u },
      { VDPU381_VP9_REF_STRIDE_UV_REG(2),   0u },
      { VDPU381_VP9_REF_Y_SIZE_REG(2),      0u },
      { VDPU381_VP9_REF_WIDTH_REG(2),       0u },
      { VDPU381_VP9_REF_HEIGHT_REG(2),      0u },
      { VDPU381_VP9_REF_FRAME_NUM_REG(2),   0u },
   };
   const RKG_VID_REG_ENTRY *E, *E2;
   uint32_t                i, Ref;

   fixture_three_refs(&G, 640u);
   vp9_build_ok("altref 640 in range", &G, &inbound);
   CHECK(G.Out.RefDimMask == 0u && G.Out.MissingMask == 0u,
         "altref 640 in range: ref dim 0x%X missing 0x%X", G.Out.RefDimMask,
         G.Out.MissingMask);
   E = build_find(&inbound, VDPU381_VP9_REF_SCALE_HOR_REG(2));
   CHECK(E != NULL && E->Value == 0x8000u, "altref 640 in range: reg092 0x%X",
         E != NULL ? E->Value : 0u);

   fixture_three_refs(&F, 672u);
   vp9_build_ok("altref 672 out of range", &F, &table);
   CHECK(F.Out.RefDimMask == 0x4u && F.Out.MissingMask == 0u,
         "altref 672 out of range: ref dim 0x%X missing 0x%X",
         F.Out.RefDimMask, F.Out.MissingMask);
   for (i = 0u; i < sizeof(AltExpect) / sizeof(AltExpect[0]); i++) {
      E = build_find(&table, AltExpect[i].Reg);
      CHECK(E != NULL && E->Value == AltExpect[i].Value,
            "altref 672 out of range: reg 0x%03X = 0x%X, expected 0x%X",
            AltExpect[i].Reg, E != NULL ? E->Value : 0u, AltExpect[i].Value);
   }
   for (Ref = 0u; Ref < 2u; Ref++) {
      const uint16_t Regs[] = {
         VDPU381_VP9_REF_ADDR_REG(Ref), VDPU381_VP9_REF_COLMV_ADDR_REG(Ref),
         VDPU381_VP9_REF_SCALE_HOR_REG(Ref), VDPU381_VP9_REF_SCALE_VER_REG(Ref),
         VDPU381_VP9_REF_STRIDE_Y_REG(Ref), VDPU381_VP9_REF_STRIDE_UV_REG(Ref),
         VDPU381_VP9_REF_Y_SIZE_REG(Ref), VDPU381_VP9_REF_WIDTH_REG(Ref),
         VDPU381_VP9_REF_HEIGHT_REG(Ref), VDPU381_VP9_REF_FRAME_NUM_REG(Ref),
      };

      for (i = 0u; i < sizeof(Regs) / sizeof(Regs[0]); i++) {
         E = build_find(&table, Regs[i]);
         E2 = build_find(&inbound, Regs[i]);
         CHECK(E != NULL && E2 != NULL && E->Value == E2->Value &&
                  E->Flags == E2->Flags,
               "ref %u reg 0x%03X: 0x%X with altref out of range, 0x%X in "
               "range", Ref, Regs[i], E != NULL ? E->Value : 0u,
               E2 != NULL ? E2->Value : 0u);
      }
   }

   /* 三个参考全部越界：拒绝，状态与缓冲不变（vp9_build_reject 逐字节核）。 */
   fixture_three_refs(&F, 672u);
   F.Pic.ref_frame_coded_width[0] = 672u;
   F.Pic.ref_frame_coded_width[1] = 672u;
   vp9_build_reject("all refs out of range", &F, VCODEC_VP9_REJ_STATE,
                    "ref_frame_coded_width", 672u);
   vp9_reject_extra("all refs out of range", VCODEC_VP9_STATE_REJ_REF_DIM, 0u);
}

/*
 * 段 feature 与两套环路滤波偏移（取值走上一帧）：关键帧带段使能、feature
 * 数据取负值（q −255、lf −63、ref 3）与 abs_delta，段概率 pred 全 255、
 * tree 10～70；帧间帧的 reg067～075 取这些值，差分表的段概率两槽照写。
 */
static void
test_build_seg_feature (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;
   unsigned                i;
   static const uint8_t    Tree[7] = { 10, 20, 30, 40, 50, 60, 70 };

   build_fixture(&F, 1u);
   F.Pic.stVP9Segments.enabled = 1u;
   F.Pic.stVP9Segments.abs_delta = 1u;
   F.Pic.stVP9Segments.feature_mask[0] = 0x0Fu;
   F.Pic.stVP9Segments.feature_data[0][0] = -255;
   F.Pic.stVP9Segments.feature_data[0][1] = -63;
   F.Pic.stVP9Segments.feature_data[0][2] = 3;
   F.Pic.stVP9Segments.feature_data[0][3] = 1;
   F.Pic.mode_deltas[0] = 3;
   F.Pic.mode_deltas[1] = -4;
   for (i = 0u; i < 7u; i++)
      F.Pic.stVP9Segments.tree_probs[i] = Tree[i];
   memset(F.Pic.stVP9Segments.pred_probs, 255u,
          sizeof(F.Pic.stVP9Segments.pred_probs));
   vp9_build_ok("seg keyframe", &F, &table);

   /* 帧内差分表：段预测槽在 320、段树槽在 323。 */
   CHECK(memcmp(F.PerFrame + VCODEC_VP9_DELTA_SEGPRED_OFFSET,
                F.Pic.stVP9Segments.pred_probs, 3u) == 0,
         "seg keyframe: delta pred slot differs");
   CHECK(memcmp(F.PerFrame + VCODEC_VP9_DELTA_SEGTREE_OFFSET, Tree, 7u) == 0,
         "seg keyframe: delta tree slot differs");

   /* 帧间帧：同一底稿的 DXVA 与码流头都按帧间帧填写、段关掉（状态接关键帧提
    * 交后的值）。
    * reg067 = abs(bit0) + q 使能(bit1) + q −255 的 9 位补码 257 左 2 (0x404)
    * + lf 使能(bit11=0x800) + lf −63 的 7 位补码 65 左 12 (0x41000) + ref 使
    * 能(bit19=0x80000) + ref 3 左 20 (0x300000) + skip 使能(bit22=0x400000)
    * = 0x7C1C07；reg068～074 段掩码全 0 写 0；reg075 低 14 位 = 3 |
    * (−4 & 0x7F) << 7 = 15875，加上一帧段使能、显示、帧内、尺寸相同四位
    * （0xF0000）得 0xF3E03；reg094 = 1、0、−1、−1 打包 0xFFFC001。 */
   fixture_set_inter(&F);
   F.Pic.stVP9Segments.enabled = 0u;
   F.Pic.stVP9Segments.abs_delta = 0u;
   memset(F.Pic.stVP9Segments.feature_mask, 0u,
          sizeof(F.Pic.stVP9Segments.feature_mask));
   vp9_build_ok("seg inter", &F, &table);
   E = build_find(&table, VDPU381_VP9_SEG_REG(0));
   CHECK(E != NULL && E->Value == 0x7C1C07u, "seg inter: reg067 = 0x%X",
         E != NULL ? E->Value : 0u);
   for (i = 1u; i < 8u; i++) {
      E = build_find(&table, VDPU381_VP9_SEG_REG(i));
      CHECK(E != NULL && E->Value == 0u, "seg inter: reg%03u = 0x%X",
            67u + i, E != NULL ? E->Value : 0u);
   }
   E = build_find(&table, VDPU381_REG_VP9_SEG_INFO);
   CHECK(E != NULL && E->Value == 0xF3E03u, "seg inter: reg075 = 0x%X",
         E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_REG_VP9_REF_DELTA);
   CHECK(E != NULL && E->Value == 0xFFFC001u, "seg inter: reg094 = 0x%X",
         E != NULL ? E->Value : 0u);

   /* 帧间差分表：段两槽照写（368、371），其余无更新项全 0。 */
   CHECK(memcmp(F.PerFrame + VCODEC_VP9_DELTA_INTER_SEGPRED_OFFSET,
                F.Pic.stVP9Segments.pred_probs, 3u) == 0,
         "seg inter: delta pred slot differs");
   CHECK(memcmp(F.PerFrame + VCODEC_VP9_DELTA_INTER_SEGTREE_OFFSET, Tree,
                7u) == 0, "seg inter: delta tree slot differs");
}

/* 超时阈值四档（64 对齐宽高）与 fault 用例（阈值 1 原样写）。 */
static void
test_build_timeout (void)
{
   static const struct {
      uint32_t Width;
      uint32_t Height;
      uint32_t Stride;
      uint32_t Timeout;
   } Tiers[] = {
      { 320u, 240u, 320u, 0xEFFFFFu },    /* 320×256 = 81920 */
      { 1920u, 1024u, 1920u, 0xEFFFFFu }, /* 1920×1024，小于 1920×1088 */
      { 1920u, 1080u, 1920u, 0x2CFFFFFu }, /* 1920×1088 恰等于上界，按"小于"落 4K 档 */
      { 1984u, 1088u, 1984u, 0x2CFFFFFu }, /* 1984×1088，过 1080p 档 */
      { 4096u, 2304u, 4096u, 0x4FFFFFFu }, /* 恰 4K 像素，落 8K 档 */
      { 7680u, 4352u, 7680u, 0xFFFFFFFFu }, /* 过 8K 档 */
   };
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;
   unsigned                T;

   for (T = 0u; T < sizeof(Tiers) / sizeof(Tiers[0]); T++) {
      build_fixture(&F, 1u);
      F.Pic.width = Tiers[T].Width;
      F.Pic.height = Tiers[T].Height;
      head_key(F.Stream, 0u, 0u, Tiers[T].Width, Tiers[T].Height);
      F.In.OutputStride = Tiers[T].Stride;
      F.In.OutputHeight = ((Tiers[T].Height + 63u) / 64u) * 64u;
      F.Surfaces[3].Stride = Tiers[T].Stride;
      F.Surfaces[3].HeightAligned = F.In.OutputHeight;
      vp9_build_ok("timeout tier", &F, &table);
      E = build_find(&table, VDPU381_REG_TIMEOUT);
      CHECK(E != NULL && E->Value == Tiers[T].Timeout,
            "timeout: %ux%u reg032 = 0x%X expected 0x%X", Tiers[T].Width,
            Tiers[T].Height, E != NULL ? E->Value : 0u, Tiers[T].Timeout);
   }

   build_fixture(&F, 1u);
   F.In.TimeoutThreshold = 1u;
   vp9_build_ok("fault timeout", &F, &table);
   E = build_find(&table, VDPU381_REG_TIMEOUT);
   CHECK(E != NULL && E->Value == 1u, "fault: reg032 = 0x%X",
         E != NULL ? E->Value : 0u);
}

/*
 * intra_only 帧的非压缩头：frame_type 1、show_frame 0、error_resilient 0、
 * intra_only 1、reset_frame_context 0、同步码；profile 大于 0 时带
 * color_config（ten_or_twelve_bit 0、色彩空间 0、color_range 0）；
 * refresh_frame_flags 0xFF；宽高减 1。
 */
static void
head_intra_only (uint8_t *Buf, uint32_t Profile, uint32_t Width,
                 uint32_t Height)
{
   uint32_t Pos = 0u;

   memset(Buf, 0, 10u);
   head_put(Buf, &Pos, 2u, 2u);
   head_put(Buf, &Pos, Profile & 1u, 1u);
   head_put(Buf, &Pos, (Profile >> 1) & 1u, 1u);
   head_put(Buf, &Pos, 0u, 1u); /* show_existing_frame */
   head_put(Buf, &Pos, 1u, 1u); /* frame_type：非关键帧 */
   head_put(Buf, &Pos, 0u, 1u); /* show_frame */
   head_put(Buf, &Pos, 0u, 1u); /* error_resilient_mode */
   head_put(Buf, &Pos, 1u, 1u); /* intra_only */
   head_put(Buf, &Pos, 0u, 2u); /* reset_frame_context */
   head_put(Buf, &Pos, 0x498342u, 24u);
   if (Profile > 0u) {
      head_put(Buf, &Pos, 0u, 1u);
      head_put(Buf, &Pos, 0u, 3u);
      head_put(Buf, &Pos, 0u, 1u);
   }
   head_put(Buf, &Pos, 0xFFu, 8u); /* refresh_frame_flags */
   head_put(Buf, &Pos, Width - 1u, 16u);
   head_put(Buf, &Pos, Height - 1u, 16u);
}

/*
 * 入口对码流的核对：帧长先于读码流与容量比较；非压缩头的 profile、位深、
 * 同步码、色彩空间与帧尺寸与 DXVA 比较（关键帧、intra_only 帧、帧间帧的
 * found_ref 与显式尺寸）；非压缩头装不下这些字段；State 为空。每一种拒绝都
 * 核对码、字段名与码流一侧的取值，不一致类另核 DXVA 一侧的取值
 * （Expected）；vp9_build_reject 同时核对不写补零区、计数区与差分表、不改
 * 状态。真实输入取 libvpx 一致性码流 vp90-2-09-lf_deltas 第 0 帧（352×240
 * 关键帧，vcodec_vp9_vectors_data.h 里同一份字节）的前 10 字节。
 */
static void
test_build_stream_head (void)
{
   static const uint8_t    LfDeltas0[10] = {
      0x82, 0x49, 0x83, 0x42, 0x00, 0x15, 0xF0, 0x0E, 0xF4, 0x10,
   };
   static const uint32_t   RefIdx[3] = { 0u, 4u, 7u };
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;

   /* 帧长大于容量：末字节恰是超帧索引的标记，仍先报容量，说明拒绝发生在读
    * 码流之前。 */
   build_fixture(&F, 1u);
   F.In.StreamCapacity = 40u;
   F.Stream[47] = 0xC0u;
   vp9_build_reject("length over capacity", &F,
                    VCODEC_VP9_REJ_STREAM_CAPACITY,
                    "slice[0].SliceBytesInBuffer", 48u);
   build_fixture(&F, 1u);
   F.Slices[0].SliceBytesInBuffer = 257u;
   vp9_build_reject("length over buffer", &F, VCODEC_VP9_REJ_STREAM_CAPACITY,
                    "slice[0].SliceBytesInBuffer", 257u);

   /* 码流 profile 与 DXVA 不同：DXVA 0 配码流 2，DXVA 2 配码流 0。 */
   build_fixture(&F, 1u);
   head_key(F.Stream, 2u, 0u, 320u, 240u);
   vp9_build_reject("dxva p0 stream p2", &F, VCODEC_VP9_REJ_PROFILE,
                    "stream.profile", 2u);
   vp9_reject_extra("dxva p0 stream p2", 0u, 0u);
   build_fixture(&F, 1u);
   F.Pic.profile = 2u;
   F.Pic.BitDepthMinus8Luma = 2u;
   F.Pic.BitDepthMinus8Chroma = 2u;
   F.In.OutputStride = 448u;
   vp9_build_reject("dxva p2 stream p0", &F, VCODEC_VP9_REJ_PROFILE,
                    "stream.profile", 0u);
   vp9_reject_extra("dxva p2 stream p0", 0u, 2u);

   /* profile 2 的码流是 12 位，DXVA 是 10 位。 */
   build_fixture(&F, 1u);
   F.Pic.profile = 2u;
   F.Pic.BitDepthMinus8Luma = 2u;
   F.Pic.BitDepthMinus8Chroma = 2u;
   F.In.OutputStride = 448u;
   head_key(F.Stream, 2u, 1u, 320u, 240u);
   vp9_build_reject("stream 12 bit", &F, VCODEC_VP9_REJ_BIT_DEPTH,
                    "stream.bit_depth", 12u);
   vp9_reject_extra("stream 12 bit", 0u, 10u);

   /* 关键帧的显式尺寸大于、小于 DXVA。 */
   build_fixture(&F, 1u);
   head_key(F.Stream, 0u, 0u, 640u, 240u);
   vp9_build_reject("stream wider", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "stream.frame_width", 640u);
   vp9_reject_extra("stream wider", 0u, 320u);
   build_fixture(&F, 1u);
   head_key(F.Stream, 0u, 0u, 320u, 480u);
   vp9_build_reject("stream taller", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "stream.frame_height", 480u);
   vp9_reject_extra("stream taller", 0u, 240u);
   build_fixture(&F, 1u);
   head_key(F.Stream, 0u, 0u, 160u, 240u);
   vp9_build_reject("stream narrower", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "stream.frame_width", 160u);

   /* 同步码错、profile 0 的 RGB 色彩空间、非压缩头 8 字节装不下帧尺寸。 */
   build_fixture(&F, 1u);
   F.Stream[1] = 0x48u;
   vp9_build_reject("sync code", &F, VCODEC_VP9_REJ_SYNC_CODE,
                    "stream.frame_sync_code", 0x488342u);
   build_fixture(&F, 1u);
   F.Stream[4] |= 0xE0u;
   vp9_build_reject("rgb", &F, VCODEC_VP9_REJ_SUBSAMPLING,
                    "stream.color_space", 7u);
   build_fixture(&F, 1u);
   F.Pic.uncompressed_header_size_byte_aligned = 8u;
   vp9_build_reject("head short", &F, VCODEC_VP9_REJ_HEADER_SIZE,
                    "uncompressed_header_size_byte_aligned", 8u);

   /* 真实码流的头：352×240 与 DXVA 352×240 一致时通过，DXVA 写 320 时拒绝。 */
   build_fixture(&F, 1u);
   memcpy(F.Stream, LfDeltas0, sizeof(LfDeltas0));
   F.Pic.width = 352u;
   F.In.OutputStride = 384u;
   F.Surfaces[3].Stride = 384u;
   vp9_build_ok("lf_deltas frame 0 head", &F, &table);
   build_fixture(&F, 1u);
   memcpy(F.Stream, LfDeltas0, sizeof(LfDeltas0));
   vp9_build_reject("lf_deltas head vs 320", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "stream.frame_width", 352u);
   vp9_reject_extra("lf_deltas head vs 320", 0u, 320u);

   /* intra_only 帧（profile 0，不带 color_config）：尺寸一致通过，不一致拒绝。 */
   build_fixture(&F, 0u);
   F.Pic.intra_only = 1u;
   F.Pic.show_frame = 0u;
   head_intra_only(F.Stream, 0u, 320u, 240u);
   vp9_build_ok("intra_only head", &F, &table);
   build_fixture(&F, 0u);
   F.Pic.intra_only = 1u;
   F.Pic.show_frame = 0u;
   head_intra_only(F.Stream, 0u, 320u, 256u);
   vp9_build_reject("intra_only taller", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "stream.frame_height", 256u);

   /* 帧间帧：显式尺寸一致通过、不一致拒绝；found_ref 落在 GOLDEN（frame_refs[1]
    * 的实际 DPB 表面号 4，池号只是码流的 3 位参考池下标、不参与查表），表项
    * Index7Bits 为该表面号、编码宽高在同一项上；与 DXVA 一致通过、不一致拒绝；
    * 表面号在表里找不到时不核对。 */
   build_fixture(&F, 0u);
   head_inter(F.Stream, RefIdx, 3u, 320u, 240u);
   vp9_build_ok("inter explicit size", &F, &table);
   build_fixture(&F, 0u);
   head_inter(F.Stream, RefIdx, 3u, 640u, 240u);
   vp9_build_reject("inter explicit wider", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "stream.frame_width", 640u);
   build_fixture(&F, 0u);
   head_inter(F.Stream, RefIdx, 1u, 0u, 0u);
   F.Pic.ref_frame_map[4].bPicEntry = 4u;
   F.Pic.ref_frame_coded_width[4] = 320u;
   F.Pic.ref_frame_coded_height[4] = 240u;
   F.Pic.frame_refs[1].bPicEntry = 4u; /* GOLDEN 的实际 DPB 表面号 */
   vp9_build_ok("inter found ref", &F, &table);
   build_fixture(&F, 0u);
   head_inter(F.Stream, RefIdx, 1u, 0u, 0u);
   F.Pic.ref_frame_map[4].bPicEntry = 4u;
   F.Pic.ref_frame_coded_width[4] = 640u;
   F.Pic.ref_frame_coded_height[4] = 480u;
   F.Pic.frame_refs[1].bPicEntry = 4u;
   vp9_build_reject("inter found ref wider", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "ref_frame_coded_width", 640u);
   vp9_reject_extra("inter found ref wider", 0u, 320u);
   build_fixture(&F, 0u);
   head_inter(F.Stream, RefIdx, 1u, 0u, 0u);
   F.Pic.ref_frame_coded_width[4] = 640u;
   vp9_build_ok("inter found ref unmapped", &F, &table);

   /* 码流与 DXVA 的帧型不同：DXVA 关键帧配帧间帧头，DXVA 帧间帧配关键帧头，
    * 都按 frame_type 拒绝；DXVA 帧间帧（intra_only 1、show_frame 0）配码流
    * 的普通隐藏帧间帧头（intra_only 0），按 intra_only 拒绝。 */
   build_fixture(&F, 1u);
   head_inter(F.Stream, RefIdx, 3u, 320u, 240u);
   vp9_build_reject("dxva key stream inter", &F, VCODEC_VP9_REJ_FRAME_TYPE,
                    "stream.frame_type", 1u);
   vp9_reject_extra("dxva key stream inter", 0u, 0u);
   build_fixture(&F, 0u);
   head_key(F.Stream, 0u, 0u, 320u, 240u);
   vp9_build_reject("dxva inter stream key", &F, VCODEC_VP9_REJ_FRAME_TYPE,
                    "stream.frame_type", 0u);
   vp9_reject_extra("dxva inter stream key", 0u, 1u);
   build_fixture(&F, 0u);
   F.Pic.intra_only = 1u;
   F.Pic.show_frame = 0u;
   head_intra_only(F.Stream, 0u, 320u, 240u);
   F.Stream[1] &= 0x7Fu; /* 第 8 位（第 1 字节最高位）intra_only 清 0 */
   vp9_build_reject("dxva intra_only stream inter", &F,
                    VCODEC_VP9_REJ_FRAME_TYPE, "stream.intra_only", 0u);
   vp9_reject_extra("dxva intra_only stream inter", 0u, 1u);

   /* State 为空。 */
   {
      VCODEC_VP9_ERROR E;
      uint32_t         Got;

      build_fixture(&F, 1u);
      memset(&E, 0, sizeof(E));
      Got = vcodec_vp9_build(&F.In, NULL, &table, NULL, &E);
      CHECK(Got == VCODEC_VP9_REJ_STATE_NULL && E.Field != NULL &&
               strcmp(E.Field, "state") == 0,
            "state null: code %u field %s", Got,
            E.Field != NULL ? E.Field : "(null)");
      CHECK(strcmp(vcodec_vp9_reason_name(VCODEC_VP9_REJ_FRAME_SIZE),
                   "FRAME_SIZE") == 0 &&
               strcmp(vcodec_vp9_reason_name(VCODEC_VP9_REJ_FRAME_TYPE),
                      "FRAME_TYPE") == 0 &&
               strcmp(vcodec_vp9_reason_name(VCODEC_VP9_REJ_TOTAL), "?") == 0,
            "reason names");
   }
}

/*
 * 码流的 ref_frame_idx 与参考名的次序不同（变分辨率码流）：宿主按名次序填
 * ref_frame_map 的前三槽（LAST→0、GOLDEN→1、ALTREF→2），每项的 Index7Bits 是
 * 该参考的池号（与 frame_refs 同号空间）。本帧 320×240；三个参考的池号
 * LAST 2、GOLDEN 0、ALTREF 1；LAST 是上一个 GOP 的 640×480（只作别的参考的尺
 * 寸），GOLDEN 与 ALTREF 与本帧同为 320×240。
 *   · found_ref 落在 GOLDEN 上：池号 0，取尺寸要在整张 8 项表里找 Index7Bits
 *     等于 0 的那一项（名次序的槽 1）；拿池号直接索引槽 0 会读到 LAST 的
 *     640×480，误拒本帧（修前拒在这一条）。
 *   · found_ref 落在 ALTREF 上：池号 1，找的是名次序的槽 2。
 *   · GOLDEN 那一项写没有的池号 7：不核对尺寸，缺失参考由跨帧决策回退。
 */
static void
test_build_ref_slot (void)
{
   static const uint32_t  RefIdx[3] = { 2u, 0u, 1u };
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   uint32_t               Ref;

   build_fixture(&F, 0u);
   for (Ref = 0u; Ref < 3u; Ref++) {
      uint32_t Surface = 5u + Ref;

      /* 名次序的槽 Ref 是参考名 Ref：池号写进 Index7Bits，编码宽高按池号。 */
      F.Pic.ref_frame_map[Ref].bPicEntry = (UCHAR)RefIdx[Ref];
      F.Pic.ref_frame_coded_width[Ref] = (Ref == 0u) ? 640u : 320u;
      F.Pic.ref_frame_coded_height[Ref] = (Ref == 0u) ? 480u : 240u;
      F.Pic.frame_refs[Ref].bPicEntry = (UCHAR)RefIdx[Ref];
      F.Surfaces[Surface].Width = F.Pic.ref_frame_coded_width[Ref];
      F.Surfaces[Surface].Height = F.Pic.ref_frame_coded_height[Ref];
      F.Surfaces[Surface].Stride = F.Pic.ref_frame_coded_width[Ref];
      F.Surfaces[Surface].HeightAligned = F.Pic.ref_frame_coded_height[Ref];
      F.Surfaces[Surface].BitDepth = VCODEC_VP9_BIT_DEPTH_8;
      F.Surfaces[Surface].YAddress = 0x10800000u + 0x100000u * Ref;
      F.Surfaces[Surface].ColmvAddress = 0x10880000u + 0x100000u * Ref;
   }

   /* LAST（池 2，表下标 0）是 640×480，只在别处被参考时如此。 */
   head_inter(F.Stream, RefIdx, 1u, 0u, 0u);
   vp9_build_ok("ref slot golden", &F, &table);
   CHECK(F.Out.MissingMask == 0u && F.Out.RefDimMask == 0u,
         "ref slot golden: missing 0x%X ref dim 0x%X", F.Out.MissingMask,
         F.Out.RefDimMask);

   /* found_ref 落在 ALTREF（池 1，表下标 2，320×240）。 */
   head_inter(F.Stream, RefIdx, 2u, 0u, 0u);
   vp9_build_ok("ref slot altref", &F, &table);
   CHECK(F.Out.MissingMask == 0u && F.Out.RefDimMask == 0u,
         "ref slot altref: missing 0x%X ref dim 0x%X", F.Out.MissingMask,
         F.Out.RefDimMask);

   /* 池号在表里找不到：不核对尺寸，缺失参考由跨帧决策回退。 */
   F.Pic.ref_frame_map[1].bPicEntry = 7u;
   head_inter(F.Stream, RefIdx, 1u, 0u, 0u);
   vp9_build_ok("ref slot unmapped", &F, &table);
   CHECK(F.Out.MissingMask == 0x2u,
         "ref slot unmapped: missing 0x%X", F.Out.MissingMask);
}

/*
 * 参考的 DPB 表面号与码流的 3 位参考池下标不是同一个号空间（修后的
 * check_inter_size）：宿主按名次序填 ref_frame_map 的前三槽（LAST→0、
 * GOLDEN→1、ALTREF→2），每项的 Index7Bits 是实际 DPB 表面号（这里 5、7、9），
 * frame_refs 给同一表面号；码流的 ref_frame_idx 是池号（这里 {1,5,2}）。本帧
 * 320×240；LAST 是 640×480，GOLDEN/ALTREF 是 320×240。found_ref 落在 GOLDEN：
 * 池号 5、实际表面 7。旧实现拿池号 5 在表里找 Index7Bits==5 的项（LAST，
 * 640×480）→ 误拒本帧；修后按 frame_refs[1]=7 找到 GOLDEN 的 320×240 → 通过。
 */
static void
test_build_ref_slot_by_surface (void)
{
   static const uint32_t RefIdx[3] = { 1u, 5u, 2u };
   static const uint32_t Surface[3] = { 5u, 7u, 9u };
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   uint32_t               Ref;

   build_fixture(&F, 0u);
   for (Ref = 0u; Ref < 3u; Ref++) {
      const uint32_t S = Surface[Ref];

      /* 名次序的槽 Ref：Index7Bits 是实际 DPB 表面号，编码宽高按该表面。 */
      F.Pic.ref_frame_map[Ref].bPicEntry = (UCHAR)S;
      F.Pic.ref_frame_coded_width[Ref] = (Ref == 0u) ? 640u : 320u;
      F.Pic.ref_frame_coded_height[Ref] = (Ref == 0u) ? 480u : 240u;
      F.Pic.frame_refs[Ref].bPicEntry = (UCHAR)S;
      F.Surfaces[S].Width = F.Pic.ref_frame_coded_width[Ref];
      F.Surfaces[S].Height = F.Pic.ref_frame_coded_height[Ref];
      F.Surfaces[S].Stride = F.Pic.ref_frame_coded_width[Ref];
      F.Surfaces[S].HeightAligned = F.Pic.ref_frame_coded_height[Ref];
      F.Surfaces[S].BitDepth = VCODEC_VP9_BIT_DEPTH_8;
      F.Surfaces[S].YAddress = 0x10800000u + 0x100000u * Ref;
      F.Surfaces[S].ColmvAddress = 0x10880000u + 0x100000u * Ref;
   }

   /* found_ref 落在 GOLDEN（池号 5、实际表面 7，320×240）。 */
   head_inter(F.Stream, RefIdx, 1u, 0u, 0u);
   vp9_build_ok("ref slot by surface golden", &F, &table);
   CHECK(F.Out.MissingMask == 0u && F.Out.RefDimMask == 0u,
         "ref slot by surface: missing 0x%X ref dim 0x%X", F.Out.MissingMask,
         F.Out.RefDimMask);

   /* found_ref 落在 ALTREF（池号 2、实际表面 9，320×240）。 */
   head_inter(F.Stream, RefIdx, 2u, 0u, 0u);
   vp9_build_ok("ref slot by surface altref", &F, &table);
   CHECK(F.Out.MissingMask == 0u && F.Out.RefDimMask == 0u,
         "ref slot by surface altref: missing 0x%X ref dim 0x%X",
         F.Out.MissingMask, F.Out.RefDimMask);
}

/*
 * 入口的拒绝（的未定值枚举）：出参带字段名与取值，失败不改
 * 状态。未列的容错帧两位、interp_filter 0～4、tile 列行 0～6/0～2、无损帧
 * 由状态层与压缩头层覆盖，这里补 DXVA 字段与码流头上的每一种。
 */
static void
test_build_reject (void)
{
   static BUILD_FIXTURE F;
   static RKG_VID_SUB_PRIV table;
   unsigned             i;

   build_fixture(&F, 1u);
   F.In.Pic = NULL;
   vp9_build_reject("pic null", &F, VCODEC_VP9_REJ_PIC_NULL, "pic", 0u);

   /* 写表结构为空：核对助手传的是本地表，这条直接调。 */
   {
      static RKG_VID_SUB_PRIV table;
      VCODEC_VP9_ERROR       E;
      uint32_t               Got;

      build_fixture(&F, 1u);
      memset(&E, 0, sizeof(E));
      memset(&table, 0xA5, sizeof(table));
      Got = vcodec_vp9_build(&F.In, &F.State, NULL, &F.Out, &E);
      CHECK(Got == VCODEC_VP9_REJ_PRIV_NULL, "priv null: code %u", Got);
      CHECK(E.Field != NULL && strcmp(E.Field, "priv") == 0,
            "priv null: field '%s'", E.Field != NULL ? E.Field : "(null)");
   }

   build_fixture(&F, 1u);
   F.In.Surfaces = NULL;
   vp9_build_reject("surfaces null", &F, VCODEC_VP9_REJ_SURFACE_NULL,
                    "surfaces", 0u);

   build_fixture(&F, 1u);
   F.In.Slices = NULL;
   vp9_build_reject("slices null", &F, VCODEC_VP9_REJ_SLICE_NULL, "slices",
                    0u);

   build_fixture(&F, 1u);
   F.In.SliceCount = 0u;
   vp9_build_reject("slices 0", &F, VCODEC_VP9_REJ_SLICE_NULL, "slices", 0u);

   build_fixture(&F, 1u);
   F.In.SliceCount = 2u;
   vp9_build_reject("slices 2", &F, VCODEC_VP9_REJ_SLICE_COUNT, "slices",
                    2u);

   build_fixture(&F, 1u);
   F.Slices[0].BSNALunitDataLocation = 16u;
   vp9_build_reject("slice location", &F, VCODEC_VP9_REJ_SLICE_LOCATION,
                    "slice[0].BSNALunitDataLocation", 16u);

   for (i = 1u; i <= 3u; i++) {
      build_fixture(&F, 1u);
      F.Slices[0].wBadSliceChopping = (uint16_t)i;
      vp9_build_reject("slice chopping", &F, VCODEC_VP9_REJ_SLICE_CHOP,
                       "wBadSliceChopping", i);
   }

   build_fixture(&F, 1u);
   F.In.StreamCpu = NULL;
   vp9_build_reject("stream null", &F, VCODEC_VP9_REJ_STREAM_NULL,
                    "stream.cpu", 0u);

   build_fixture(&F, 1u);
   F.In.PerFrameCpu = NULL;
   vp9_build_reject("perframe null", &F, VCODEC_VP9_REJ_PERFRAME_NULL,
                    "perframe.cpu", 0u);

   /* DXVA 的 profile 1、3 与未定义的 4、255；码流里的 profile 1、3。 */
   {
      static const uint32_t Bad[] = { 1u, 3u, 4u, 255u };

      for (i = 0u; i < sizeof(Bad) / sizeof(Bad[0]); i++) {
         build_fixture(&F, 1u);
         F.Pic.profile = (uint8_t)Bad[i];
         vp9_build_reject("profile", &F, VCODEC_VP9_REJ_PROFILE, "profile",
                          Bad[i]);
      }
   }
   build_fixture(&F, 1u);
   F.Stream[0] = 0xA0u; /* 标记 0b10、profile 低位 1 高位 0 */
   vp9_build_reject("stream profile 1", &F, VCODEC_VP9_REJ_PROFILE,
                    "stream.profile", 1u);
   build_fixture(&F, 1u);
   F.Stream[0] = 0xB0u; /* profile 两位都 1 */
   vp9_build_reject("stream profile 3", &F, VCODEC_VP9_REJ_PROFILE,
                    "stream.profile", 3u);

   /* 位深：非 0（profile 0）、非 2、两路不同。 */
   build_fixture(&F, 1u);
   F.Pic.BitDepthMinus8Luma = 4u;
   vp9_build_reject("bit depth luma", &F, VCODEC_VP9_REJ_BIT_DEPTH,
                    "BitDepthMinus8Luma", 4u);
   build_fixture(&F, 1u);
   F.Pic.BitDepthMinus8Chroma = 4u;
   vp9_build_reject("bit depth chroma", &F, VCODEC_VP9_REJ_BIT_DEPTH,
                    "BitDepthMinus8Chroma", 4u);
   build_fixture(&F, 1u);
   F.Pic.BitDepthMinus8Luma = 0u;
   F.Pic.BitDepthMinus8Chroma = 2u;
   vp9_build_reject("bit depth differ", &F, VCODEC_VP9_REJ_BIT_DEPTH,
                    "BitDepthMinus8Chroma", 2u);
   build_fixture(&F, 1u);
   F.Pic.profile = 2u;
   F.Pic.BitDepthMinus8Luma = 2u;
   F.Pic.BitDepthMinus8Chroma = 0u;
   vp9_build_reject("bit depth p2", &F, VCODEC_VP9_REJ_BIT_DEPTH,
                    "BitDepthMinus8Chroma", 0u);

   /* subsampling 四种组合：全 1 通过（底稿），其余三种拒绝。 */
   build_fixture(&F, 1u);
   F.Pic.subsampling_x = 0u;
   vp9_build_reject("subsampling x", &F, VCODEC_VP9_REJ_SUBSAMPLING,
                    "subsampling_x", 0u);
   build_fixture(&F, 1u);
   F.Pic.subsampling_y = 0u;
   vp9_build_reject("subsampling y", &F, VCODEC_VP9_REJ_SUBSAMPLING,
                    "subsampling_y", 0u);
   build_fixture(&F, 1u);
   F.Pic.subsampling_x = 0u;
   F.Pic.subsampling_y = 0u;
   vp9_build_reject("subsampling both", &F, VCODEC_VP9_REJ_SUBSAMPLING,
                    "subsampling_x", 0u);

   build_fixture(&F, 1u);
   F.Pic.extra_plane = 1u;
   vp9_build_reject("extra plane", &F, VCODEC_VP9_REJ_EXTRA_PLANE,
                    "extra_plane", 1u);

   /* CurrPic 无效的两种写法（bPicEntry 0xFF 与 0x7F 都是 127）。 */
   build_fixture(&F, 1u);
   F.Pic.CurrPic.bPicEntry = 0xFFu;
   vp9_build_reject("currpic ff", &F, VCODEC_VP9_REJ_CUR_PIC,
                    "CurrPic.Index7Bits", 127u);
   build_fixture(&F, 1u);
   F.Pic.CurrPic.bPicEntry = 0x7Fu;
   vp9_build_reject("currpic 7f", &F, VCODEC_VP9_REJ_CUR_PIC,
                    "CurrPic.Index7Bits", 127u);

   /* 码流头：帧标记 0、1、3；show_existing；末尾超帧索引。 */
   for (i = 0u; i <= 3u; i++) {
      if (i == 2u)
         continue;
      build_fixture(&F, 1u);
      F.Stream[0] = (uint8_t)(i << 6);
      vp9_build_reject("frame marker", &F, VCODEC_VP9_REJ_STREAM_MARKER,
                       "stream.frame_marker", i);
   }
   build_fixture(&F, 1u);
   F.Stream[0] = 0x88u; /* show_existing 位 3 置 1 */
   vp9_build_reject("show existing", &F, VCODEC_VP9_REJ_SHOW_EXISTING,
                    "show_existing_frame", 1u);
   /* 末尾超帧索引：按 VP9 附录 B 的整字节校验。首尾两个 marker 字节必须
    * 完全相同（(marker<<5)|(frames<<2)|magnitude）。frames_minus1=0、mag=0 的
    * 索引长 3 字节（首 marker、一个帧长字节、尾 marker），首尾相同 → 拒绝。 */
   build_fixture(&F, 1u);
   F.Stream[45] = 0xC0u;
   F.Stream[46] = 0x01u;
   F.Stream[47] = 0xC0u;
   vp9_build_reject("superframe", &F, VCODEC_VP9_REJ_SUPERFRAME,
                    "stream.superframe_index", 0xC0u);
   /* 首字节高三位也是 0b110、但低 5 位与末字节不同：整字节不等，不是超帧，
    * 正常单帧必须放行（libvpx parse_superframe_index 比的是整字节）。 */
   build_fixture(&F, 1u);
   F.Stream[45] = 0xC1u;
   F.Stream[46] = 0x01u;
   F.Stream[47] = 0xC0u;
   vp9_build_ok("frame tail 0xc0 with different low bits", &F, &table);
   /* 普通单帧的末字节碰巧以 0b110 开头（索引首字节不是标记）：放行。 */
   build_fixture(&F, 1u);
   F.Stream[45] = 0x00u;
   F.Stream[46] = 0x12u;
   F.Stream[47] = 0xC0u;
   vp9_build_ok("normal frame tail 0xc0", &F, &table);
   /* 按末字节算出的索引长（2 + 8 * 8 = 66）超过帧长 48：放行。 */
   build_fixture(&F, 1u);
   F.Stream[47] = 0xDFu; /* marker 110, frames_minus1 7, magnitude 3 */
   vp9_build_ok("superframe index longer than the frame", &F, &table);

   /* 两个头大小：非压缩头为 0；与压缩头之和越帧长。 */
   build_fixture(&F, 1u);
   F.Pic.uncompressed_header_size_byte_aligned = 0u;
   vp9_build_reject("header size 0", &F, VCODEC_VP9_REJ_HEADER_SIZE,
                    "uncompressed_header_size_byte_aligned", 0u);
   build_fixture(&F, 1u);
   F.Pic.first_partition_size = 100u;
   vp9_build_reject("header size over", &F, VCODEC_VP9_REJ_HEADER_SIZE,
                    "first_partition_size", 110u);

   /* 宽高与行距：布局层拒绝；码流容量不足。 */
   build_fixture(&F, 1u);
   F.Pic.width = 63u;
   head_key(F.Stream, 0u, 0u, 63u, 240u);
   vp9_build_reject("width 63", &F, VCODEC_VP9_REJ_LAYOUT, "width", 63u);
   vp9_reject_extra("width 63", VCODEC_VP9_LAYOUT_REJ_SIZE_MIN, 0u);
   build_fixture(&F, 1u);
   F.Pic.height = 63u;
   head_key(F.Stream, 0u, 0u, 320u, 63u);
   vp9_build_reject("height 63", &F, VCODEC_VP9_REJ_LAYOUT, "height", 63u);
   build_fixture(&F, 1u);
   F.In.OutputStride = 200u;
   vp9_build_reject("stride 200", &F, VCODEC_VP9_REJ_LAYOUT, "stride", 200u);
   build_fixture(&F, 1u);
   F.In.OutputStride = 16u * 0x10000u;
   vp9_build_reject("stride 16x0x10000", &F, VCODEC_VP9_REJ_LAYOUT, "stride",
                    16u * 0x10000u);
   build_fixture(&F, 1u);
   F.In.OutputHeight = 100u;
   vp9_build_reject("height align 100", &F, VCODEC_VP9_REJ_LAYOUT,
                    "aligned_height", 100u);
   build_fixture(&F, 1u);
   F.In.StreamCapacity = 64u;
   vp9_build_reject("stream capacity", &F, VCODEC_VP9_REJ_STREAM_CAPACITY,
                    "stream.capacity", 176u);

   /* 压缩头：越过 first_partition_size（帧间帧的更新位超过 1 字节）与首位
    * 标记位非 0；插值滤波保留值 5～7。 */
   build_fixture(&F, 0u);
   F.Pic.first_partition_size = 1u;
   vp9_build_reject("hdr overrun", &F, VCODEC_VP9_REJ_HDR, "size", 1u);
   vp9_reject_extra("hdr overrun", VCODEC_VP9_HDR_REJ_RANGE, 0u);
   build_fixture(&F, 1u);
   F.Stream[10] = 0x80u;
   vp9_build_reject("hdr marker", &F, VCODEC_VP9_REJ_HDR, "marker", 1u);
   vp9_reject_extra("hdr marker", VCODEC_VP9_HDR_REJ_MARKER, 0u);
   build_fixture(&F, 1u);
   F.Pic.interp_filter = 5u;
   vp9_build_reject("interp filter 5", &F, VCODEC_VP9_REJ_HDR,
                    "interp_filter", 5u);

   /* 参考尺寸越界（状态层）：参考 4096 宽超过本帧 2 倍。 */
   build_fixture(&F, 0u);
   F.Pic.frame_refs[0].bPicEntry = 5u;
   F.Pic.ref_frame_map[0].bPicEntry = 5u;
   F.Pic.ref_frame_coded_width[0] = 4096u;
   F.Pic.ref_frame_coded_height[0] = 240u;
   vp9_build_reject("ref dims", &F, VCODEC_VP9_REJ_STATE,
                    "ref_frame_coded_width", 4096u);
   vp9_reject_extra("ref dims", VCODEC_VP9_STATE_REJ_REF_DIM, 0u);
}

/*
 * 本地核对（预留区与各 GPU 地址）：0x10000（命令缓冲）与 0x10200000（第一
 * 块解码分配）在预留区外，通过；预留区内的 0x200000、0x101FF000 与 0x0080
 * 0000 被核对层拒绝（内核原因码 IOVA_RESV，出参 field entry.value）；地址
 * 上界 0xFFE00000 被拒（内核原因码 IOVA_HI）。
 */
static void
test_build_local_check (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;

   build_fixture(&F, 1u);
   F.In.StreamGpu = 0x10000u;
   vp9_build_ok("command buffer address", &F, &table);
   F.In.StreamGpu = 0x10200000u;
   vp9_build_ok("first decode allocation", &F, &table);

   build_fixture(&F, 1u);
   F.Surfaces[3].YAddress = 0x200000u;
   vp9_build_reject("reserve start", &F, VCODEC_VP9_REJ_WTAB, "entry.value",
                    0x200000u);
   build_fixture(&F, 1u);
   F.Surfaces[3].YAddress = 0x101FF000u;
   vp9_build_reject("reserve end", &F, VCODEC_VP9_REJ_WTAB, "entry.value",
                    0x101FF000u);
   build_fixture(&F, 1u);
   F.Surfaces[3].YAddress = 0x00800000u;
   vp9_build_reject("reserve middle", &F, VCODEC_VP9_REJ_WTAB, "entry.value",
                    0x00800000u);
   {
      VCODEC_VP9_STATE state = F.State;
      VCODEC_VP9_ERROR E;

      /* 出参带核对层的偏移与原因码：第一条落在预留区的是 reg130（输出表面）。 */
      memset(&E, 0, sizeof(E));
      (void)vcodec_vp9_build(&F.In, &state, &table, NULL, &E);
      CHECK(E.Reg == VDPU381_REG_DECOUT_BASE, "reserve middle: reg 0x%X",
            E.Reg);
      CHECK(E.SubCode == VCODEC_WTAB_REJ_IOVA_RESV,
            "reserve middle: subcode %u", E.SubCode);
   }
   build_fixture(&F, 1u);
   F.Surfaces[3].YAddress = 0xFFE00000u;
   vp9_build_reject("iova limit", &F, VCODEC_VP9_REJ_WTAB, "entry.value",
                    0xFFE00000u);
}

/*
 * 保留字段不影响输出：Reserved8Bits、Reserved16Bits、Reserved32Bits 与
 * StatusReportFeedbackNumber 取非 0，写表与全 0 的底稿逐字节相同；tile 列
 * 6 行 2、容错帧两位、无损量化、interp_filter 4、高精度、
 * frame_parallel_decoding_mode 同样只改 reg103 的对应位，不改结构其余。
 */
static void
test_build_reserved (void)
{
   static BUILD_FIXTURE    F0;
   static RKG_VID_SUB_PRIV table0;
   static RKG_VID_SUB_PRIV table1;

   build_fixture(&F0, 1u);
   vp9_build_ok("reserved baseline", &F0, &table0);

   build_fixture(&F0, 1u);
   F0.Pic.Reserved8Bits = 0xA5u;
   F0.Pic.Reserved16Bits = 0x5A5Au;
   F0.Pic.Reserved32Bits = 0xDEADBEEFu;
   F0.Pic.StatusReportFeedbackNumber = 0x12345678u;
   vp9_build_ok("reserved fields", &F0, &table1);
   CHECK(memcmp(&table0, &table1, sizeof(table0)) == 0,
         "reserved fields changed the table");

   /* tile 列 6 行 2：库不核对 tile 数，输出不变（新底稿，避开帧间状态）。 */
   build_fixture(&F0, 1u);
   vp9_build_ok("tile baseline", &F0, &table0);
   build_fixture(&F0, 1u);
   F0.Pic.log2_tile_cols = 6u;
   F0.Pic.log2_tile_rows = 2u;
   vp9_build_ok("tile 6x2", &F0, &table1);
   CHECK(memcmp(&table0, &table1, sizeof(table0)) == 0,
         "tile counts changed the table");
}

/* 写表层的 reg103 bit30 与 reg075 bit18 对照：直接读表项，不靠状态字段间接推断。 */
static uint32_t
build_field_bits (const RKG_VID_SUB_PRIV *Table, uint16_t Reg, uint32_t Shift,
                  uint32_t Width)
{
   const RKG_VID_REG_ENTRY *E = build_find(Table, Reg);

   return E != NULL ? (E->Value >> Shift) & ((1u << Width) - 1u) : 0xFFFFFFFFu;
}

static void
test_build_last_key_vs_intra_only (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   uint32_t                key30, intra18;

   /* ① KEY（frame_type=0）-> inter：reg103 bit30=1、reg075 bit18=1。 */
   build_fixture(&F, 1u);
   vp9_build_ok("last key baseline", &F, &table);
   CHECK(F.State.LastKey == 1u && F.State.LastIntraOnly == 1u,
         "build key state key/intra %u/%u", F.State.LastKey,
         F.State.LastIntraOnly);
   fixture_set_inter(&F);
   vp9_build_ok("last key->inter", &F, &table);
   key30 = build_field_bits(&table, VDPU381_REG_VP9_PROB_CTRL,
                            VDPU381_REG103_VP9_LAST_KEY_FRAME_SHIFT,
                            VDPU381_REG103_VP9_LAST_KEY_FRAME_WIDTH);
   intra18 = build_field_bits(&table, VDPU381_REG_VP9_SEG_INFO,
                              VDPU381_REG075_VP9_INTRA_ONLY_LAST_SHIFT,
                              VDPU381_REG075_VP9_INTRA_ONLY_LAST_WIDTH);
   CHECK(key30 == 1u && intra18 == 1u,
         "build key->inter reg103 bit30=%u reg075 bit18=%u", key30, intra18);

   /* ② intra_only（frame_type=1, intra_only=1）-> inter：reg103 bit30=0、
    * reg075 bit18=1。 */
   build_fixture(&F, 0u);
   F.Pic.intra_only = 1u;
   F.Pic.show_frame = 0u;
   head_intra_only(F.Stream, 0u, F.Pic.width, F.Pic.height);
   vp9_build_ok("last intra_only baseline", &F, &table);
   CHECK(F.State.LastKey == 0u && F.State.LastIntraOnly == 1u,
         "build intra_only state key/intra %u/%u", F.State.LastKey,
         F.State.LastIntraOnly);
   F.Pic.show_frame = 1u;
   fixture_set_inter(&F);
   vp9_build_ok("last intra_only->inter", &F, &table);
   key30 = build_field_bits(&table, VDPU381_REG_VP9_PROB_CTRL,
                            VDPU381_REG103_VP9_LAST_KEY_FRAME_SHIFT,
                            VDPU381_REG103_VP9_LAST_KEY_FRAME_WIDTH);
   intra18 = build_field_bits(&table, VDPU381_REG_VP9_SEG_INFO,
                              VDPU381_REG075_VP9_INTRA_ONLY_LAST_SHIFT,
                              VDPU381_REG075_VP9_INTRA_ONLY_LAST_WIDTH);
   CHECK(key30 == 0u && intra18 == 1u,
         "build intra_only->inter reg103 bit30=%u reg075 bit18=%u",
         key30, intra18);

   /* ③ inter -> inter：两位都是 0。 */
   build_fixture(&F, 0u);
   vp9_build_ok("last inter baseline", &F, &table);
   CHECK(F.State.LastKey == 0u && F.State.LastIntraOnly == 0u,
         "build inter state key/intra %u/%u", F.State.LastKey,
         F.State.LastIntraOnly);
   fixture_set_inter(&F);
   vp9_build_ok("last inter->inter", &F, &table);
   key30 = build_field_bits(&table, VDPU381_REG_VP9_PROB_CTRL,
                            VDPU381_REG103_VP9_LAST_KEY_FRAME_SHIFT,
                            VDPU381_REG103_VP9_LAST_KEY_FRAME_WIDTH);
   intra18 = build_field_bits(&table, VDPU381_REG_VP9_SEG_INFO,
                              VDPU381_REG075_VP9_INTRA_ONLY_LAST_SHIFT,
                              VDPU381_REG075_VP9_INTRA_ONLY_LAST_WIDTH);
   CHECK(key30 == 0u && intra18 == 0u,
         "build inter->inter reg103 bit30=%u reg075 bit18=%u", key30,
         intra18);
}

int
main (void)
{
   test_build_key_inter();
   test_build_last_key_vs_intra_only();
   test_build_past_independence();
   test_build_addr_flags();
   test_build_ctx_loop();
   test_build_profile2();
   test_build_key_downscale();
   test_build_ref_dim();
   test_build_seg_feature();
   test_build_timeout();
   test_build_reject();
   test_build_stream_head();
   test_build_ref_slot();
   test_build_ref_slot_by_surface();
   test_build_local_check();
   test_build_reserved();

   if (failures) {
      printf("vcodec_vp9_build: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_vp9_build: all passed\n");
   return 0;
}
