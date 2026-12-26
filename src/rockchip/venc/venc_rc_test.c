/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 码率控制的单测：配置检查、缺省码率（按宽高与帧率推）、码率段的取值（H.264 与 HEVC 各一组）、状态初值、模型
 * 的各个单步、帧开始与帧结束、60 帧的序列与性质。期望值由整数参考模型算出（模块
 * 文档 rk3588gpu-win/docs/video/encode/rate-control/testing.md 写了模型与脚本），不在这里手推。码率模式按 codecapi.h 的枚举
 * 0～6 与表外的值逐个输入；本模块还没有开发板上的实收值。
 * 文档：VID-ENC-RC
 */

#include <stdio.h>
#include <string.h>

#include "venc_rc_default.h"   /* 先单独包含：窄头必须自足，HMFT 只包含它 */
#include "venc_rc.h"

static int failures;

#define CHECK(cond) do {                                              \
   if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                     \
   }                                                                  \
} while (0)

/* 核一次拒绝：返回值与出参的码、字段名与取值逐项比较，不符时打印四处取值。 */
static void
check_err_at (int Line, uint32_t Ret, const VENC_RC_ERROR *Err,
              uint32_t Code, const char *Field, uint64_t Value)
{
   int Bad = 0;

   if (Ret != Code || Err->Code != Code || Err->Value != Value)
      Bad = 1;
   if (Field == NULL && Err->Field != NULL)
      Bad = 1;
   if (Field != NULL &&
       (Err->Field == NULL || strcmp(Err->Field, Field) != 0))
      Bad = 1;
   if (Bad != 0) {
      printf("FAIL %s:%d: got %s field %s value %llu, want %s field %s value %llu\n",
             __FILE__, Line, venc_rc_reason_name(Ret),
             (Err->Field != NULL) ? Err->Field : "(null)",
             (unsigned long long)Err->Value, venc_rc_reason_name(Code),
             (Field != NULL) ? Field : "(null)",
             (unsigned long long)Value);
      failures++;
   }
}

#define CHECK_ERR(Ret, Err, Code, Field, Value) \
   check_err_at(__LINE__, (Ret), (Err), (Code), (Field), (uint64_t)(Value))

/*
 * 缺省配置：MPP 的 H.264 缺省是 2 Mbit/s、30 帧/秒，GOP 60 也用同一个值；QP 的
 * 范围取 MPP 编码工具的 10～51。后面每一项测试都从它出发，只改要比对的字段。
 */
static void
cfg_default (VENC_RC_CFG *Cfg)
{
   memset(Cfg, 0, sizeof(*Cfg));
   Cfg->Mode = VENC_RC_MODE_CBR;
   Cfg->TargetBps = 2000000u;
   Cfg->PeakBps = 0u;
   Cfg->FpsNum = 30u;
   Cfg->FpsDen = 1u;
   Cfg->GopLen = 60u;
   Cfg->QpInit = VENC_RC_QP_AUTO;
   Cfg->QpMinI = 10u;
   Cfg->QpMaxI = 51u;
   Cfg->QpMinP = 10u;
   Cfg->QpMaxP = 51u;
   Cfg->QpDeltaIp = 2u;
   Cfg->BufferMs = 0u;
   Cfg->Width = 1920u;
   Cfg->Height = 1080u;
}

/* 核一次配置检查：出参先填成垃圾，再比较返回值、码、字段名与取值。 */
#define EXPECT_CFG(Cfg, Code, Field, Value)                           \
   do {                                                               \
      VENC_RC_ERROR E_;                                               \
      uint32_t R_;                                                    \
      memset(&E_, 0xAA, sizeof(E_));                                  \
      R_ = venc_rc_check_config((Cfg), &E_);                          \
      CHECK_ERR(R_, &E_, (Code), (Field), (Value));                   \
   } while (0)

/* 原因码的短名：0～14 逐个核表里的串，表外的码回 "?"。 */
static void
test_reason_names (void)
{
   static const char *const names[] = {
      "OK", "INPUT", "MODE", "MODE_UNSUPPORTED", "BITRATE", "PEAK", "FPS",
      "QP", "QP_DELTA", "BUFFER", "SIZE", "TYPE", "ORDER", "BITS", "GEOMETRY",
   };
   uint32_t I;

   for (I = 0u; I < VENC_RC_REJ_TOTAL; I++)
      CHECK(strcmp(venc_rc_reason_name(I), names[I]) == 0);
   CHECK(strcmp(venc_rc_reason_name(VENC_RC_REJ_TOTAL), "?") == 0);
   CHECK(strcmp(venc_rc_reason_name(99u), "?") == 0);
}

/*
 * 配置检查：每个用例先取缺省配置，只改要比对的字段。期望的码与字段名按判定
 * 次序给出，所以同一个配置有多处不合法时，核的是先命中的那一条。
 */
static void
test_config (void)
{
   VENC_RC_CFG   C;
   VENC_RC_ERROR E;

   /* 1～5：五种能用的模式各取一组合法配置。 */
   cfg_default(&C);
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.PeakBps = 3000000u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_UNCONSTRAINED_VBR;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_CQP;
   C.QpInit = 30;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.PeakBps = 2000000u;
   C.BufferMs = 100u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   /* 6～9：模式。5、6 要两遍编码；大于 6 的码不认识。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_GLOBAL_VBR;
   EXPECT_CFG(&C, VENC_RC_REJ_MODE_UNSUPPORTED, "mode",
              VENC_RC_MODE_GLOBAL_VBR);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_GLOBAL_LOW_DELAY_VBR;
   EXPECT_CFG(&C, VENC_RC_REJ_MODE_UNSUPPORTED, "mode",
              VENC_RC_MODE_GLOBAL_LOW_DELAY_VBR);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_GLOBAL_LOW_DELAY_VBR + 1u;
   EXPECT_CFG(&C, VENC_RC_REJ_MODE, "mode",
              VENC_RC_MODE_GLOBAL_LOW_DELAY_VBR + 1u);

   cfg_default(&C);
   C.Mode = 0xFFFFFFFFu;
   EXPECT_CFG(&C, VENC_RC_REJ_MODE, "mode", 0xFFFFFFFFu);

   /* 10～13：平均码率的上下限。 */
   cfg_default(&C);
   C.TargetBps = 999u;
   EXPECT_CFG(&C, VENC_RC_REJ_BITRATE, "target_bps", 999u);

   cfg_default(&C);
   C.TargetBps = 1000u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.TargetBps = 800000000u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.TargetBps = 800000001u;
   EXPECT_CFG(&C, VENC_RC_REJ_BITRATE, "target_bps", 800000001u);

   /* 14～19：峰值。只在峰值受限与低延迟两种模式下判，且不得小于平均码率。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.PeakBps = 1999999u;
   EXPECT_CFG(&C, VENC_RC_REJ_PEAK, "peak_bps", 1999999u);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.PeakBps = 2000000u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 800000000u;
   C.PeakBps = 800000001u;
   EXPECT_CFG(&C, VENC_RC_REJ_PEAK, "peak_bps", 800000001u);

   cfg_default(&C);
   C.PeakBps = 0u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_UNCONSTRAINED_VBR;
   C.PeakBps = 0u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.PeakBps = 0u;
   C.BufferMs = 100u;
   EXPECT_CFG(&C, VENC_RC_REJ_PEAK, "peak_bps", 0u);

   /* 20～26：帧率与统计窗口。窗口是 FpsNum × 3 / FpsDen 帧，不超过 1024。 */
   cfg_default(&C);
   C.FpsNum = 0u;
   EXPECT_CFG(&C, VENC_RC_REJ_FPS, "fps_num", 0u);

   cfg_default(&C);
   C.FpsDen = 0u;
   EXPECT_CFG(&C, VENC_RC_REJ_FPS, "fps_den", 0u);

   cfg_default(&C);
   C.FpsNum = 1u;
   C.FpsDen = 2u;
   EXPECT_CFG(&C, VENC_RC_REJ_FPS, "fps_num", 1u);

   cfg_default(&C);
   C.FpsNum = 1u;
   C.FpsDen = 1u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.FpsNum = 30000u;
   C.FpsDen = 1001u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.FpsNum = 341u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.FpsNum = 342u;
   EXPECT_CFG(&C, VENC_RC_REJ_FPS, "fps_num", 342u);

   /* 27：固定 QP 不看码率、峰值、帧率与缓冲。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_CQP;
   C.TargetBps = 0u;
   C.FpsNum = 0u;
   C.FpsDen = 0u;
   C.QpInit = 30;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   /* 28～31：起始 QP：自动是 -1，0～51 合法；-2 按补码给出 4294967294。 */
   cfg_default(&C);
   C.QpInit = -2;
   EXPECT_CFG(&C, VENC_RC_REJ_QP, "qp_init", 4294967294u);

   cfg_default(&C);
   C.QpInit = 52;
   EXPECT_CFG(&C, VENC_RC_REJ_QP, "qp_init", 52u);

   cfg_default(&C);
   C.QpInit = 0;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.QpInit = 51;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   /* 32～38：宏块 QP 的上下限：各自不超过 51，下限不大于上限。 */
   cfg_default(&C);
   C.QpMaxI = 52u;
   EXPECT_CFG(&C, VENC_RC_REJ_QP, "qp_max_i", 52u);

   cfg_default(&C);
   C.QpMinI = 52u;
   EXPECT_CFG(&C, VENC_RC_REJ_QP, "qp_min_i", 52u);

   cfg_default(&C);
   C.QpMinI = 30u;
   C.QpMaxI = 29u;
   EXPECT_CFG(&C, VENC_RC_REJ_QP, "qp_min_i", 30u);

   cfg_default(&C);
   C.QpMaxP = 52u;
   EXPECT_CFG(&C, VENC_RC_REJ_QP, "qp_max_p", 52u);

   cfg_default(&C);
   C.QpMinP = 30u;
   C.QpMaxP = 29u;
   EXPECT_CFG(&C, VENC_RC_REJ_QP, "qp_min_p", 30u);

   cfg_default(&C);
   C.QpMinI = 0u;
   C.QpMaxI = 0u;
   C.QpMinP = 0u;
   C.QpMaxP = 0u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.QpMinI = 51u;
   C.QpMaxI = 51u;
   C.QpMinP = 51u;
   C.QpMaxP = 51u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   /* 39～40：I 帧 QP 差不大于 7。 */
   cfg_default(&C);
   C.QpDeltaIp = 7u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.QpDeltaIp = 8u;
   EXPECT_CFG(&C, VENC_RC_REJ_QP_DELTA, "qp_delta_ip", 8u);

   /* 41～45：低延迟的缓冲时长为 0、超过 60 秒，或上限装不下一帧的位数。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.PeakBps = 2000000u;
   C.BufferMs = 0u;
   EXPECT_CFG(&C, VENC_RC_REJ_BUFFER, "buffer_ms", 0u);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.PeakBps = 2000000u;
   C.BufferMs = 60000u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.PeakBps = 2000000u;
   C.BufferMs = 60001u;
   EXPECT_CFG(&C, VENC_RC_REJ_BUFFER, "buffer_ms", 60001u);

   /* 33 毫秒的上限是 66000 位，小于每帧的 66666 位；34 毫秒是 68000 位。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.PeakBps = 2000000u;
   C.BufferMs = 33u;
   EXPECT_CFG(&C, VENC_RC_REJ_BUFFER, "buffer_ms", 33u);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.PeakBps = 2000000u;
   C.BufferMs = 34u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   /* 46：其余模式的缓冲时长不看。 */
   cfg_default(&C);
   C.BufferMs = 0u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   /* 47～51：宽高的上下限。 */
   cfg_default(&C);
   C.Width = 0u;
   EXPECT_CFG(&C, VENC_RC_REJ_SIZE, "width", 0u);

   cfg_default(&C);
   C.Width = 8193u;
   EXPECT_CFG(&C, VENC_RC_REJ_SIZE, "width", 8193u);

   cfg_default(&C);
   C.Height = 0u;
   EXPECT_CFG(&C, VENC_RC_REJ_SIZE, "height", 0u);

   cfg_default(&C);
   C.Width = 8192u;
   C.Height = 8192u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.Width = 1u;
   C.Height = 1u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   /* 52～54：判定次序：模式先于尺寸，码率先于帧率，起始 QP 先于 I 帧 QP 差。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_GLOBAL_LOW_DELAY_VBR + 1u;
   C.Width = 0u;
   EXPECT_CFG(&C, VENC_RC_REJ_MODE, "mode",
              VENC_RC_MODE_GLOBAL_LOW_DELAY_VBR + 1u);

   cfg_default(&C);
   C.TargetBps = 999u;
   C.FpsNum = 0u;
   EXPECT_CFG(&C, VENC_RC_REJ_BITRATE, "target_bps", 999u);

   cfg_default(&C);
   C.QpInit = 52;
   C.QpDeltaIp = 8u;
   EXPECT_CFG(&C, VENC_RC_REJ_QP, "qp_init", 52u);

   /* 55～56：常见的 NTSC 帧率取 65535 为分母；分母上限是 65535。 */
   cfg_default(&C);
   C.FpsNum = 1966050u;
   C.FpsDen = 65535u;
   EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);

   cfg_default(&C);
   C.FpsNum = 1966080u;
   C.FpsDen = 65536u;
   EXPECT_CFG(&C, VENC_RC_REJ_FPS, "fps_den", 65536u);

   /* 入参为空：配置指针为空按 INPUT 拒绝；出参可以省。 */
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_check_config(NULL, &E), &E, VENC_RC_REJ_INPUT, "cfg", 0);
   cfg_default(&C);
   CHECK(venc_rc_check_config(&C, NULL) == VENC_RC_OK);
}

/*
 * 缺省码率：HMFT 的输出类型没有 MF_MT_AVG_BITRATE 时按宽高与帧率推一个目标码率，
 * 不能留 0（0 会被配置检查按 VENC_RC_BPS_MIN 拒收）。推法是每像素每帧 1/8 位，
 * 即 宽 × 高 × 帧率 / 8，照厂商库 MPP 的编码工具在未给码率时的取法；宽、高、帧率
 * 有一项为 0 或超出配置的取值范围时推不出，返回 0。
 */
static void
test_default_bps (void)
{
   VENC_RC_CFG   C;

   /* 1：常见分辨率与帧率：宽 × 高 × 帧率 / 8。 */
   CHECK(venc_rc_default_bps(1920u, 1080u, 30u, 1u) == 7776000u);
   CHECK(venc_rc_default_bps(1280u, 720u, 30u, 1u) == 3456000u);
   CHECK(venc_rc_default_bps(3840u, 2160u, 60u, 1u) == 62208000u);

   /* 2：分数帧率先乘后除、只截断一次。MPP 把帧率截成整数再乘（30000/1001 按 29
    * 帧/秒算 7776000），本函数的取值与它不同，这是有意的。 */
   CHECK(venc_rc_default_bps(1920u, 1080u, 30000u, 1001u) == 7768231u);
   CHECK(venc_rc_default_bps(640u, 480u, 30000u, 1001u) == 1150849u);
   CHECK(venc_rc_default_bps(1920u, 1080u, 30000u, 1001u) != 7776000u);

   /* 3：上下限：极小的尺寸与帧率截到下限，极大的截到上限。 */
   CHECK(venc_rc_default_bps(16u, 16u, 1u, 1u) == VENC_RC_BPS_MIN);
   CHECK(venc_rc_default_bps(8192u, 8192u, 120u, 1u) == VENC_RC_BPS_MAX);

   /* 4：推不出时返回 0：宽、高、帧率有一项为 0，或超出配置的取值范围。 */
   CHECK(venc_rc_default_bps(0u, 1080u, 30u, 1u) == 0u);
   CHECK(venc_rc_default_bps(1920u, 0u, 30u, 1u) == 0u);
   CHECK(venc_rc_default_bps(1920u, 1080u, 0u, 1u) == 0u);
   CHECK(venc_rc_default_bps(1920u, 1080u, 30u, 0u) == 0u);
   CHECK(venc_rc_default_bps(8193u, 1080u, 30u, 1u) == 0u);
   CHECK(venc_rc_default_bps(1920u, 8193u, 30u, 1u) == 0u);
   CHECK(venc_rc_default_bps(1920u, 1080u, 30u, 65536u) == 0u);

   /* 5：码率为 0 是这条缺陷的原样：配置检查按 BITRATE 拒收，字段 target_bps。 */
   cfg_default(&C);
   C.TargetBps = 0u;
   EXPECT_CFG(&C, VENC_RC_REJ_BITRATE, "target_bps", 0);

   /* 6：推出来的值能过配置检查（推的是同一组宽高与帧率）。 */
   {
      static const struct {
         uint32_t W, H, Num, Den;
      } cases[] = {
         { 1920u, 1080u, 30u, 1u },
         { 1280u, 720u, 30000u, 1001u },
         { 640u, 480u, 15u, 1u },
         { 16u, 16u, 1u, 1u },
         { 3840u, 2160u, 60u, 1u },
      };
      uint32_t I;

      for (I = 0u; I < sizeof(cases) / sizeof(cases[0]); I++) {
         cfg_default(&C);
         C.TargetBps = venc_rc_default_bps(cases[I].W, cases[I].H,
                                           cases[I].Num, cases[I].Den);
         C.FpsNum = cases[I].Num;
         C.FpsDen = cases[I].Den;
         C.Width = cases[I].W;
         C.Height = cases[I].H;
         CHECK(C.TargetBps >= VENC_RC_BPS_MIN);
         EXPECT_CFG(&C, VENC_RC_OK, NULL, 0);
      }
   }
}

/* 按一帧的五个字段填决定，其余清零；帧类型取 P 帧。 */
static void
frame_of (VENC_RC_FRAME *F, uint32_t Qp, uint32_t QpMin, uint32_t QpMax,
          uint32_t RcEnable, int64_t TargetBits)
{
   memset(F, 0, sizeof(*F));
   F->TargetBits = TargetBits;
   F->FrameType = VENC_RC_FRAME_P;
   F->Qp = Qp;
   F->QpMin = QpMin;
   F->QpMax = QpMax;
   F->RcEnable = RcEnable;
}

/* 核一个出参字段：不符时打印字段名、实际值与期望值。 */
static void
check_hw_word (int Line, const char *Field, uint32_t Got, uint32_t Want)
{
   if (Got != Want) {
      printf("FAIL %s:%d: hw %s = 0x%08X, want 0x%08X\n", __FILE__, Line,
             Field, Got, Want);
      failures++;
   }
}

/* 核一次取值的全部出参：逐字段比较，一次列出所有不符的字段。 */
static void
check_hw (int Line, const VENC_RC_HW *H, uint32_t PicQp, uint32_t Rc,
          uint32_t RcQp, uint32_t RcTarget, uint32_t Adj0, uint32_t Adj1,
          const uint32_t Bias[9], uint32_t RoiMin, uint32_t RoiMax)
{
   static const char *const bias_name[9] = {
      "Bias[0]", "Bias[1]", "Bias[2]", "Bias[3]", "Bias[4]", "Bias[5]",
      "Bias[6]", "Bias[7]", "Bias[8]",
   };
   uint32_t I;

   check_hw_word(Line, "PicQp", H->PicQp, PicQp);
   check_hw_word(Line, "Rc", H->Rc, Rc);
   check_hw_word(Line, "RcQp", H->RcQp, RcQp);
   check_hw_word(Line, "RcTarget", H->RcTarget, RcTarget);
   check_hw_word(Line, "Adj[0]", H->Adj[0], Adj0);
   check_hw_word(Line, "Adj[1]", H->Adj[1], Adj1);
   check_hw_word(Line, "RoiQpMin", H->RoiQpMin, RoiMin);
   check_hw_word(Line, "RoiQpMax", H->RoiQpMax, RoiMax);
   for (I = 0u; I < 9u; I++)
      check_hw_word(Line, bias_name[I], H->Bias[I], Bias[I]);
}

#define CHECK_HW(Hw, ...) check_hw(__LINE__, (Hw), __VA_ARGS__)

/* 码率控制开时 0x1000、0x1004 的取值：调整量 −2、−1、0、1、2 与 0、0、0、1
 * 各按 5 位补码存放。 */
#define HW_ADJ0 0x002083FEu
#define HW_ADJ1 0x00008000u

/*
 * 码率段的取值：固定 QP 从 0 到 51 逐值核（与 H.264 写固定 QP 的代码逐位相同），
 * 码率控制开时按参考模型算出的表逐项核，再核拒绝的码、字段名与取值。
 */
static void
test_hw_params (void)
{
   /* 不出偏差阈值的表：固定 QP 时全 0。 */
   static const uint32_t bias_zero[9] = { 0 };
   /* 120×68、60000 位：一行 877 位，偏差 274 位。 */
   static const uint32_t bias_c6[9] = {
      0xFFFFFBB8u, 0xFFFFFEEEu, 0x00000112u, 0x00000448u,
      0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu,
   };
   /* 11×9、60000 位：一行 6666 位，偏差 2083 位。 */
   static const uint32_t bias_c7[9] = {
      0xFFFFDF74u, 0xFFFFF7DDu, 0x00000823u, 0x0000208Cu,
      0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu,
   };
   /* 4×4、1048575 位：每块 1048575/16 位还没到截断。 */
   static const uint32_t bias_c8[9] = {
      0xFFFB0004u, 0xFFFEC001u, 0x00013FFFu, 0x0004FFFCu,
      0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu,
   };
   /* 4×4、1048576 位：每块目标位数乘 16 正好到 0x100000，截成 0x50000。 */
   static const uint32_t bias_c9[9] = {
      0xFFFE7000u, 0xFFFF9C00u, 0x00006400u, 0x00019000u,
      0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu,
   };
   /* 11×9、0 位：一行的目标位数是 0，前四个阈值都是 0。 */
   static const uint32_t bias_c10[9] = {
      0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
      0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu,
   };
   /* 256×144、800000000 位：目标位数大于 2^27。 */
   static const uint32_t bias_c11[9] = {
      0xFF960948u, 0xFFE58252u, 0x001A7DAEu, 0x0069F6B8u,
      0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu,
   };
   /* 1×1、1 位：每块 16 位。 */
   static const uint32_t bias_c12[9] = {
      0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
      0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu,
   };
   /* 1024×1024、579710 位：每块 8 位，一行的目标位数是 512 位。 */
   static const uint32_t bias_c13[9] = {
      0xFFFFFD80u, 0xFFFFFF60u, 0x000000A0u, 0x00000280u,
      0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu,
   };
   /* 1×1、2^40 位：目标位数到上限，每块目标位数乘 16 截成 0x50000。 */
   static const uint32_t bias_c14[9] = {
      0xFFFF9C00u, 0xFFFFE700u, 0x00001900u, 0x00006400u,
      0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu,
   };
   VENC_RC_FRAME F;
   VENC_RC_HW    H;
   VENC_RC_ERROR E;
   uint32_t      R;
   uint32_t      Q;
   uint32_t      I;

   /* 1～4：固定 QP 的四个取值，0x0354 的上下限与八个区都取本帧的 QP。 */
   frame_of(&F, 0u, 0u, 0u, 0u, 0);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 120u, 68u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H, 0u, 0u, 0x00000000u, 0u, 0u, 0u, bias_zero, 0u, 0u);

   frame_of(&F, 26u, 26u, 26u, 0u, 0);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 120u, 68u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H, 26u, 0u, 0x69A00000u, 0u, 0u, 0u, bias_zero, 26u, 26u);

   frame_of(&F, 30u, 30u, 30u, 0u, 0);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 11u, 9u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H, 30u, 0u, 0x79E00000u, 0u, 0u, 0u, bias_zero, 30u, 30u);

   frame_of(&F, 51u, 51u, 51u, 0u, 0);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 11u, 9u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H, 51u, 0u, 0xCF300000u, 0u, 0u, 0u, bias_zero, 51u, 51u);

   /* 5：固定 QP 的 0～51 逐值，上下限两个字段都取本帧的 QP。 */
   for (Q = 0u; Q <= 51u; Q++) {
      frame_of(&F, Q, Q, Q, 0u, 0);
      memset(&E, 0xAA, sizeof(E));
      R = venc_rc_hw_params(&F, 11u, 9u, &H, &E);
      CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
      CHECK_HW(&H, Q, 0u, (Q << 20) | (Q << 26), 0u, 0u, 0u, bias_zero, Q, Q);
   }

   /* 6：120×68、60000 位：一行 120 块，每块 117 位。 */
   frame_of(&F, 32u, 10u, 51u, 1u, 60000);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 120u, 68u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H, 32u, 0x00078003u, 0x2B320000u, 0x00000075u, HW_ADJ0,
            HW_ADJ1, bias_c6, 10u, 51u);

   /* 7：11×9、60000 位：一行 11 块，每块 9696 位。 */
   frame_of(&F, 32u, 10u, 51u, 1u, 60000);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 11u, 9u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H, 32u, 0x0000B003u, 0x2B320000u, 0x000025E0u, HW_ADJ0,
            HW_ADJ1, bias_c7, 10u, 51u);

   /* 8：4×4、1048575 位：每块目标位数乘 16 是 0xFFFFF，没到截断。 */
   frame_of(&F, 20u, 0u, 51u, 1u, 1048575);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 4u, 4u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H, 20u, 0x00004003u, 0x03320000u, 0x000FFFFFu, HW_ADJ0,
            HW_ADJ1, bias_c8, 0u, 51u);

   /* 9：4×4、1048576 位：正好到 0x100000，截成 0x50000。 */
   frame_of(&F, 20u, 0u, 51u, 1u, 1048576);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 4u, 4u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H, 20u, 0x00004003u, 0x03320000u, 0x00050000u, HW_ADJ0,
            HW_ADJ1, bias_c9, 0u, 51u);

   /* 10：目标位数为 0：阈值全 0，上限下限相等。 */
   frame_of(&F, 30u, 30u, 30u, 1u, 0);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 11u, 9u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H, 30u, 0x0000B003u, 0x79E20000u, 0x00000000u, HW_ADJ0,
            HW_ADJ1, bias_c10, 30u, 30u);

   /* 11：256×144、800000000 位：目标位数大于 2^27。 */
   frame_of(&F, 10u, 10u, 51u, 1u, 800000000);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 256u, 144u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H, 10u, 0x00100003u, 0x2B320000u, 0x00054C56u, HW_ADJ0,
            HW_ADJ1, bias_c11, 10u, 51u);

   /* 12：1×1、1 位：每块 16 位。 */
   frame_of(&F, 51u, 0u, 51u, 1u, 1);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 1u, 1u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H, 51u, 0x00001003u, 0x03320000u, 0x00000010u, HW_ADJ0,
            HW_ADJ1, bias_c12, 0u, 51u);

   /* 13：1024×1024 个块（每行与每列的块数都到上限）。 */
   frame_of(&F, 30u, 20u, 40u, 1u, 579710);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 1024u, 1024u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H, 30u, 0x00400003u, 0x52820000u, 0x00000008u, HW_ADJ0,
            HW_ADJ1, bias_c13, 20u, 40u);

   /* 14：目标位数取上限 2^40。 */
   frame_of(&F, 30u, 30u, 30u, 1u, (int64_t)1 << 40);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 1u, 1u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H, 30u, 0x00001003u, 0x79E20000u, 0x00050000u, HW_ADJ0,
            HW_ADJ1, bias_c14, 30u, 30u);

   /* 15～16：入参为空。 */
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_hw_params(NULL, 11u, 9u, &H, &E), &E,
             VENC_RC_REJ_INPUT, "frame", 0);

   frame_of(&F, 0u, 0u, 0u, 0u, 0);
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_hw_params(&F, 120u, 68u, NULL, &E), &E,
             VENC_RC_REJ_INPUT, "hw", 0);

   /* 17：码率开关只接受 0 与 1；被拒时出参的每个字节都是 0。 */
   frame_of(&F, 30u, 30u, 30u, 2u, 0);
   memset(&H, 0xAA, sizeof(H));
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 11u, 9u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_INPUT, "frame.rc_enable", 2u);
   for (I = 0u; I < sizeof(H); I++)
      CHECK(((const uint8_t *)&H)[I] == 0u);

   /* 18～20：块数的上下限，每行与每列分别判定。 */
   frame_of(&F, 32u, 10u, 51u, 1u, 60000);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 0u, 9u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_GEOMETRY, "blocks_w", 0);

   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 1025u, 9u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_GEOMETRY, "blocks_w", 1025u);

   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 11u, 0u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_GEOMETRY, "blocks_h", 0);

   /* 21～23：宏块 QP 的上下限先于帧 QP 判定，上限先于下限。 */
   frame_of(&F, 60u, 10u, 52u, 1u, 60000);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 11u, 9u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_QP, "frame.qp_max", 52u);

   frame_of(&F, 30u, 31u, 30u, 1u, 60000);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 11u, 9u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_QP, "frame.qp_min", 31u);

   frame_of(&F, 9u, 10u, 51u, 1u, 60000);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 11u, 9u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_QP, "frame.qp", 9u);

   frame_of(&F, 52u, 10u, 51u, 1u, 60000);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 11u, 9u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_QP, "frame.qp", 52u);

   /* 24：目标位数为负（按补码给出）与超出上限一位。 */
   frame_of(&F, 30u, 30u, 30u, 0u, -1);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 11u, 9u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_BITS, "frame.target_bits",
             0xFFFFFFFFFFFFFFFFull);

   frame_of(&F, 30u, 30u, 30u, 1u, ((int64_t)1 << 40) + 1);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params(&F, 11u, 9u, &H, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_BITS, "frame.target_bits", 1099511627777ull);

   /* 25：拒绝的出参可以省，取值不受影响。 */
   frame_of(&F, 32u, 10u, 51u, 1u, 60000);
   CHECK(venc_rc_hw_params(&F, 11u, 9u, &H, NULL) == VENC_RC_OK);
   CHECK_HW(&H, 32u, 0x0000B003u, 0x2B320000u, 0x000025E0u, HW_ADJ0,
            HW_ADJ1, bias_c7, 10u, 51u);
}

/*
 * 码率段的取值（HEVC）：块是 64×64 的 CTU，入参的块数是一行与一列的 CTU 数
 * （1920×1080 是 30×17）。固定 QP 一支与 H.264 逐位相同，用 0～51 逐值与
 * venc_rc_hw_params 的出参比较；码率控制开时按参考模型的 hw_params_h265 算出的
 * 表逐项核，差异四处在表里各占一行（aq_mode、偏差阈值第 0、3 项 2 倍、qp_adj8
 * 为 0、每块的块数取 CTU 列数），再核与 H.264 同口径的拒绝。期望值由
 * `python -I venc_rc_ref.py --hw-h265` 打印，不在这里手推。
 */
static void
test_hw_params_h265 (void)
{
   /* 30×17、579710 位（缺省配置 60 帧序列第 0 帧的目标位数）：每块 18186 位，
    * 一行 30 个 CTU 的目标位数 34098，偏差 10655。 */
   static const uint32_t bias_h265_f0[9] = {
      0xFFFFACC2u, 0xFFFFD661u, 0x0000299Fu, 0x0000533Eu,
      0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu,
   };
   /* 30×17、60491 位（第 1 帧的目标位数）：每块 1897 位，一行 3556，偏差 1111。 */
   static const uint32_t bias_h265_f1[9] = {
      0xFFFFF752u, 0xFFFFFBA9u, 0x00000457u, 0x000008AEu,
      0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu,
   };
   /* 4×4、1048575 位：每块目标位数乘 16 是 0xFFFFF，没到截断；第 0、3 项是 2 倍
    * （H.264 的同输入 bias_c8 在这两项是 4 倍）。 */
   static const uint32_t bias_h265_c2[9] = {
      0xFFFD8002u, 0xFFFEC001u, 0x00013FFFu, 0x00027FFEu,
      0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu,
   };
   /* 4×4、1048576 位：正好到 0x100000，截成 0x50000（与 H.264 的 bias_c9 同值，
    * 截断之后 2 倍与 4 倍的差别消失）。 */
   static const uint32_t bias_h265_c3[9] = {
      0xFFFF3800u, 0xFFFF9C00u, 0x00006400u, 0x0000C800u,
      0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu,
   };
   VENC_RC_FRAME F;
   VENC_RC_HW    H1, H2;
   VENC_RC_ERROR E;
   uint32_t      R;
   uint32_t      Q;
   uint32_t      I;

   /* 1：固定 QP 的 0～51 逐值：与 H.264 的固定 QP 取值逐字节相同（码率回执
    * "相同的"一段），CTU 数在这一支不参与。 */
   for (Q = 0u; Q <= 51u; Q++) {
      frame_of(&F, Q, Q, Q, 0u, 0);
      memset(&E, 0xAA, sizeof(E));
      R = venc_rc_hw_params_h265(&F, 30u, 17u, &H2, &E);
      CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
      memset(&E, 0xAA, sizeof(E));
      R = venc_rc_hw_params(&F, 11u, 9u, &H1, &E);
      CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
      CHECK(memcmp(&H1, &H2, sizeof(H1)) == 0);
   }

   /* 2：CBR、1920×1080（CTU 30×17），目标位数取缺省配置 60 帧序列第 0 帧的
    * 579710：rc_ctu_num 是 30、aq_mode 是 1、0x1004 整个为 0、偏差阈值第 0、3 项
    * 是 2 倍。 */
   frame_of(&F, 31u, 10u, 51u, 1u, 579710);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params_h265(&F, 30u, 17u, &H2, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H2, 31u, 0x0001E007u, 0x2B320000u, 0x0000470Au, HW_ADJ0,
            0x00000000u, bias_h265_f0, 10u, 51u);

   /* 3：同一尺寸，目标位数取第 1 帧的 60491。 */
   frame_of(&F, 31u, 10u, 51u, 1u, 60491);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params_h265(&F, 30u, 17u, &H2, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H2, 31u, 0x0001E007u, 0x2B320000u, 0x00000769u, HW_ADJ0,
            0x00000000u, bias_h265_f1, 10u, 51u);

   /* 4：4×4 个 CTU、1048575 位：没到截断；与 H.264 第 8 行同输入，只有第 0、3 项
    * 的倍数与 aq_mode 不同。 */
   frame_of(&F, 20u, 0u, 51u, 1u, 1048575);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params_h265(&F, 4u, 4u, &H2, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H2, 20u, 0x00004007u, 0x03320000u, 0x000FFFFFu, HW_ADJ0,
            0x00000000u, bias_h265_c2, 0u, 51u);

   /* 5：4×4 个 CTU、1048576 位：正好到 0x100000，截成 0x50000（与 H.264 相同的
    * 规则）。 */
   frame_of(&F, 20u, 0u, 51u, 1u, 1048576);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params_h265(&F, 4u, 4u, &H2, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_HW(&H2, 20u, 0x00004007u, 0x03320000u, 0x00050000u, HW_ADJ0,
            0x00000000u, bias_h265_c3, 0u, 51u);

   /* 6～7：入参为空。 */
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_hw_params_h265(NULL, 30u, 17u, &H2, &E), &E,
             VENC_RC_REJ_INPUT, "frame", 0);

   frame_of(&F, 0u, 0u, 0u, 0u, 0);
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_hw_params_h265(&F, 30u, 17u, NULL, &E), &E,
             VENC_RC_REJ_INPUT, "hw", 0);

   /* 8：码率开关只接受 0 与 1；被拒时出参的每个字节都是 0。 */
   frame_of(&F, 30u, 30u, 30u, 2u, 0);
   memset(&H2, 0xAA, sizeof(H2));
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params_h265(&F, 30u, 17u, &H2, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_INPUT, "frame.rc_enable", 2u);
   for (I = 0u; I < sizeof(H2); I++)
      CHECK(((const uint8_t *)&H2)[I] == 0u);

   /* 9～11：CTU 行数与列数的上下限，判定与 H.264 的几何拒绝相同。 */
   frame_of(&F, 31u, 10u, 51u, 1u, 579710);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params_h265(&F, 0u, 17u, &H2, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_GEOMETRY, "blocks_w", 0);

   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params_h265(&F, 1025u, 17u, &H2, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_GEOMETRY, "blocks_w", 1025u);

   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params_h265(&F, 30u, 0u, &H2, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_GEOMETRY, "blocks_h", 0);

   /* 12～14：QP 上下限与帧 QP 的次序与 H.264 相同。 */
   frame_of(&F, 60u, 10u, 52u, 1u, 579710);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params_h265(&F, 30u, 17u, &H2, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_QP, "frame.qp_max", 52u);

   frame_of(&F, 31u, 32u, 31u, 1u, 579710);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params_h265(&F, 30u, 17u, &H2, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_QP, "frame.qp_min", 32u);

   frame_of(&F, 9u, 10u, 51u, 1u, 579710);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params_h265(&F, 30u, 17u, &H2, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_QP, "frame.qp", 9u);

   /* 15：目标位数为负（按补码给出）。 */
   frame_of(&F, 31u, 10u, 51u, 1u, -1);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_hw_params_h265(&F, 30u, 17u, &H2, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_BITS, "frame.target_bits",
             0xFFFFFFFFFFFFFFFFull);

   /* 16：拒绝的出参可以省，取值不受影响。 */
   frame_of(&F, 31u, 10u, 51u, 1u, 579710);
   CHECK(venc_rc_hw_params_h265(&F, 30u, 17u, &H2, NULL) == VENC_RC_OK);
   CHECK_HW(&H2, 31u, 0x0001E007u, 0x2B320000u, 0x0000470Au, HW_ADJ0,
            0x00000000u, bias_h265_f0, 10u, 51u);
}

/* 状态约 8.3 KiB，不放在栈上。 */
static VENC_RC_STATE test_state;

/*
 * 核初值里每个配置都该成立的几项：上一帧的类型是 P 帧、已结束的帧数为 0、五处 QP
 * 与配置相同、码率窗口之外（StatLen 起到末格）是 0。
 */
static void
check_init_common (const VENC_RC_CFG *C)
{
   CHECK(test_state.LastFrameType == VENC_RC_FRAME_P);
   CHECK(test_state.FrameCount == 0u);
   CHECK(test_state.QpMinI == (int32_t)C->QpMinI);
   CHECK(test_state.QpMaxI == (int32_t)C->QpMaxI);
   CHECK(test_state.QpMinP == (int32_t)C->QpMinP);
   CHECK(test_state.QpMaxP == (int32_t)C->QpMaxP);
   CHECK(test_state.QpDeltaIp == (int32_t)C->QpDeltaIp);
   CHECK(test_state.StatBits[VENC_RC_STAT_MAX - 1] == 0);
   if (test_state.StatLen < VENC_RC_STAT_MAX)
      CHECK(test_state.StatBits[test_state.StatLen] == 0);
}

/* 核码率控制下初值为 0 的逐帧量：首帧之后才会写它们。 */
static void
check_init_model_zero (void)
{
   CHECK(test_state.InsBps == 0);
   CHECK(test_state.LastInsBps == 0);
   CHECK(test_state.PreTargetBits == 0);
   CHECK(test_state.PreRealBits == 0);
   CHECK(test_state.CurScaleQp == 0);
   CHECK(test_state.PreIQp == 0);
   CHECK(test_state.PrePQp == 0);
   CHECK(test_state.NextIRatio == 0);
   CHECK(test_state.QpPenalty == 0);
   CHECK(test_state.LastQp == 0u);
   CHECK(test_state.MeanQp == 0u);
   CHECK(test_state.IPos == 0u);
   CHECK(test_state.PPos == 0u);
   CHECK(test_state.StatPos == 0u);
}

/* 核 I 帧与 P 帧两个窗口：每格填同一个值，和等于值乘格数。 */
static void
check_init_window (int64_t PBit, int64_t IBit)
{
   uint32_t Index;

   for (Index = 0u; Index < VENC_RC_P_WINDOW; Index++) {
      if (test_state.PBits[Index] != PBit) {
         printf("FAIL %s:%d: PBits[%u] = %lld, want %lld\n", __FILE__,
                __LINE__, Index, (long long)test_state.PBits[Index],
                (long long)PBit);
         failures++;
      }
   }
   CHECK(test_state.PSum == (int64_t)VENC_RC_P_WINDOW * PBit);

   for (Index = 0u; Index < VENC_RC_I_WINDOW; Index++) {
      if (test_state.IBits[Index] != IBit) {
         printf("FAIL %s:%d: IBits[%u] = %lld, want %lld\n", __FILE__,
                __LINE__, Index, (long long)test_state.IBits[Index],
                (long long)IBit);
         failures++;
      }
   }
   CHECK(test_state.ISum == (int64_t)VENC_RC_I_WINDOW * IBit);
}

/*
 * 状态初值：十组码率控制的配置逐字段核配置换算、水位、单帧上限与三个窗口，两组
 * 固定 QP 的配置核只留模式与 QP，再核三种拒绝下状态不动。
 *
 * 期望值由参考模型的 init_state 算出，不在这里手推。分组覆盖：默认的 CBR；峰值
 * 受限与不受限 VBR 的分配码率；低延迟的单帧上限；分数帧率（每帧位数与整数帧率
 * 算法的结果不同）；GOP 长度 0、1 与超过上限；小码率与小图像；各项取上限（位数
 * 超过 32 位）；统计窗口接近 1024 帧。
 */
static void
test_init (void)
{
   VENC_RC_CFG   C;
   VENC_RC_ERROR E;
   uint32_t      R;

   /* A：缺省的 CBR：2 Mbit/s、30 帧/秒、GOP 60、1920×1080。 */
   cfg_default(&C);
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_init(&C, &test_state, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   check_init_common(&C);
   check_init_model_zero();
   CHECK(test_state.Mode == VENC_RC_MODE_CBR);
   CHECK(test_state.GopLen == 60u);
   CHECK(test_state.IpRatio == VENC_RC_IP_RATIO);
   CHECK(test_state.StatLen == 90u);
   CHECK(test_state.Mbs16 == 8160u);
   CHECK(test_state.AllocBps == 2000000);
   CHECK(test_state.MeanBps == 2000000);
   CHECK(test_state.PeakBps == 2000000);
   CHECK(test_state.GopBits == 4000000);
   CHECK(test_state.BitPerFrame == 66666);
   CHECK(test_state.WatlThrd == 6000000);
   CHECK(test_state.WatlBase == 750000);
   CHECK(test_state.WatlCommit == 750000);
   CHECK(test_state.StatWatl == 750000);
   CHECK(test_state.FrameCap == 0);
   CHECK(test_state.FirstFrame == 1u);
   CHECK(test_state.QpInit == -1);
   check_init_window(57971, 579710);
   CHECK(test_state.StatBits[0] == 579710);
   CHECK(test_state.StatBits[1] == 57971);
   CHECK(test_state.StatBits[60] == 579710);
   CHECK(test_state.StatBits[89] == 57971);
   CHECK(test_state.StatSum == 6260868);

   /* B：峰值受限 VBR：按峰值 6 Mbit/s 分配，平均码率仍是 4 Mbit/s。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 4000000u;
   C.PeakBps = 6000000u;
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_init(&C, &test_state, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   check_init_common(&C);
   check_init_model_zero();
   CHECK(test_state.Mode == VENC_RC_MODE_PEAK_VBR);
   CHECK(test_state.GopLen == 60u);
   CHECK(test_state.IpRatio == VENC_RC_IP_RATIO);
   CHECK(test_state.StatLen == 90u);
   CHECK(test_state.Mbs16 == 8160u);
   CHECK(test_state.AllocBps == 6000000);
   CHECK(test_state.MeanBps == 4000000);
   CHECK(test_state.PeakBps == 6000000);
   CHECK(test_state.GopBits == 12000000);
   CHECK(test_state.BitPerFrame == 200000);
   CHECK(test_state.WatlThrd == 18000000);
   CHECK(test_state.WatlBase == 2250000);
   CHECK(test_state.WatlCommit == 2250000);
   CHECK(test_state.StatWatl == 2250000);
   CHECK(test_state.FrameCap == 0);
   CHECK(test_state.FirstFrame == 1u);
   CHECK(test_state.QpInit == -1);
   check_init_window(173913, 1739130);
   CHECK(test_state.StatBits[0] == 1739130);
   CHECK(test_state.StatBits[1] == 173913);
   CHECK(test_state.StatBits[60] == 1739130);
   CHECK(test_state.StatBits[89] == 173913);
   CHECK(test_state.StatSum == 18782604);

   /* C：不受限 VBR：分配与峰值都取平均码率的 17/16。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_UNCONSTRAINED_VBR;
   C.TargetBps = 4000000u;
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_init(&C, &test_state, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   check_init_common(&C);
   check_init_model_zero();
   CHECK(test_state.Mode == VENC_RC_MODE_UNCONSTRAINED_VBR);
   CHECK(test_state.GopLen == 60u);
   CHECK(test_state.IpRatio == VENC_RC_IP_RATIO);
   CHECK(test_state.StatLen == 90u);
   CHECK(test_state.Mbs16 == 8160u);
   CHECK(test_state.AllocBps == 4250000);
   CHECK(test_state.MeanBps == 4000000);
   CHECK(test_state.PeakBps == 4250000);
   CHECK(test_state.GopBits == 8500000);
   CHECK(test_state.BitPerFrame == 141666);
   CHECK(test_state.WatlThrd == 12750000);
   CHECK(test_state.WatlBase == 1593750);
   CHECK(test_state.WatlCommit == 1593750);
   CHECK(test_state.StatWatl == 1593750);
   CHECK(test_state.FrameCap == 0);
   CHECK(test_state.FirstFrame == 1u);
   CHECK(test_state.QpInit == -1);
   check_init_window(123188, 1231880);
   CHECK(test_state.StatBits[0] == 1231880);
   CHECK(test_state.StatBits[1] == 123188);
   CHECK(test_state.StatBits[60] == 1231880);
   CHECK(test_state.StatBits[89] == 123188);
   CHECK(test_state.StatSum == 13304304);

   /* D：低延迟 VBR：单帧上限是 2 Mbit/s 在 100 毫秒里能发出的位数。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.PeakBps = 2000000u;
   C.BufferMs = 100u;
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_init(&C, &test_state, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   check_init_common(&C);
   check_init_model_zero();
   CHECK(test_state.Mode == VENC_RC_MODE_LOW_DELAY_VBR);
   CHECK(test_state.GopLen == 60u);
   CHECK(test_state.IpRatio == VENC_RC_IP_RATIO);
   CHECK(test_state.StatLen == 90u);
   CHECK(test_state.Mbs16 == 8160u);
   CHECK(test_state.AllocBps == 2000000);
   CHECK(test_state.MeanBps == 2000000);
   CHECK(test_state.PeakBps == 2000000);
   CHECK(test_state.GopBits == 4000000);
   CHECK(test_state.BitPerFrame == 66666);
   CHECK(test_state.WatlThrd == 6000000);
   CHECK(test_state.WatlBase == 750000);
   CHECK(test_state.WatlCommit == 750000);
   CHECK(test_state.StatWatl == 750000);
   CHECK(test_state.FrameCap == 200000);
   CHECK(test_state.FirstFrame == 1u);
   CHECK(test_state.QpInit == -1);
   check_init_window(57971, 579710);
   CHECK(test_state.StatBits[0] == 579710);
   CHECK(test_state.StatBits[1] == 57971);
   CHECK(test_state.StatBits[60] == 579710);
   CHECK(test_state.StatBits[89] == 57971);
   CHECK(test_state.StatSum == 6260868);

   /* E：GOP 0（只有首帧是 I 帧）与 30000/1001 的帧率：每帧位数按分数精确换算，
    * 不是 2000000/29。 */
   cfg_default(&C);
   C.GopLen = 0u;
   C.FpsNum = 30000u;
   C.FpsDen = 1001u;
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_init(&C, &test_state, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   check_init_common(&C);
   check_init_model_zero();
   CHECK(test_state.Mode == VENC_RC_MODE_CBR);
   CHECK(test_state.GopLen == 500u);
   CHECK(test_state.IpRatio == VENC_RC_IP_RATIO);
   CHECK(test_state.StatLen == 89u);
   CHECK(test_state.Mbs16 == 8160u);
   CHECK(test_state.AllocBps == 2000000);
   CHECK(test_state.MeanBps == 2000000);
   CHECK(test_state.PeakBps == 2000000);
   CHECK(test_state.GopBits == 33366666);
   CHECK(test_state.BitPerFrame == 66733);
   CHECK(test_state.WatlThrd == 6000000);
   CHECK(test_state.WatlBase == 750000);
   CHECK(test_state.WatlCommit == 750000);
   CHECK(test_state.StatWatl == 750000);
   CHECK(test_state.FrameCap == 0);
   CHECK(test_state.FirstFrame == 1u);
   CHECK(test_state.QpInit == -1);
   check_init_window(65553, 655530);
   CHECK(test_state.StatBits[0] == 655530);
   CHECK(test_state.StatBits[1] == 65553);
   CHECK(test_state.StatBits[88] == 65553);
   CHECK(test_state.StatSum == 6424194);

   /* F：GOP 1（全是 I 帧）：按 500 帧分配，I 帧与 P 帧的位数比是 16/16。 */
   cfg_default(&C);
   C.GopLen = 1u;
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_init(&C, &test_state, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   check_init_common(&C);
   check_init_model_zero();
   CHECK(test_state.Mode == VENC_RC_MODE_CBR);
   CHECK(test_state.GopLen == 500u);
   CHECK(test_state.IpRatio == VENC_RC_IP_RATIO_ALL_I);
   CHECK(test_state.StatLen == 90u);
   CHECK(test_state.Mbs16 == 8160u);
   CHECK(test_state.AllocBps == 2000000);
   CHECK(test_state.MeanBps == 2000000);
   CHECK(test_state.PeakBps == 2000000);
   CHECK(test_state.GopBits == 33333333);
   CHECK(test_state.BitPerFrame == 66666);
   CHECK(test_state.WatlThrd == 6000000);
   CHECK(test_state.WatlBase == 750000);
   CHECK(test_state.WatlCommit == 750000);
   CHECK(test_state.StatWatl == 750000);
   CHECK(test_state.FrameCap == 0);
   CHECK(test_state.FirstFrame == 1u);
   CHECK(test_state.QpInit == -1);
   check_init_window(66666, 66666);
   CHECK(test_state.StatBits[0] == 66666);
   CHECK(test_state.StatBits[1] == 66666);
   CHECK(test_state.StatBits[89] == 66666);
   CHECK(test_state.StatSum == 5999940);

   /* G：GOP 超过上限：按 500 帧分配，I 帧与 P 帧的位数比是 160/16。 */
   cfg_default(&C);
   C.GopLen = 1000u;
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_init(&C, &test_state, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   check_init_common(&C);
   check_init_model_zero();
   CHECK(test_state.Mode == VENC_RC_MODE_CBR);
   CHECK(test_state.GopLen == 500u);
   CHECK(test_state.IpRatio == VENC_RC_IP_RATIO);
   CHECK(test_state.StatLen == 90u);
   CHECK(test_state.Mbs16 == 8160u);
   CHECK(test_state.AllocBps == 2000000);
   CHECK(test_state.MeanBps == 2000000);
   CHECK(test_state.PeakBps == 2000000);
   CHECK(test_state.GopBits == 33333333);
   CHECK(test_state.BitPerFrame == 66666);
   CHECK(test_state.WatlThrd == 6000000);
   CHECK(test_state.WatlBase == 750000);
   CHECK(test_state.WatlCommit == 750000);
   CHECK(test_state.StatWatl == 750000);
   CHECK(test_state.FrameCap == 0);
   CHECK(test_state.FirstFrame == 1u);
   CHECK(test_state.QpInit == -1);
   check_init_window(65487, 654870);
   CHECK(test_state.StatBits[0] == 654870);
   CHECK(test_state.StatBits[1] == 65487);
   CHECK(test_state.StatBits[89] == 65487);
   CHECK(test_state.StatSum == 6483213);

   /* H：码率 1 kbit/s 与 64×64 的小图像。 */
   cfg_default(&C);
   C.TargetBps = 1000u;
   C.Width = 64u;
   C.Height = 64u;
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_init(&C, &test_state, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   check_init_common(&C);
   check_init_model_zero();
   CHECK(test_state.Mode == VENC_RC_MODE_CBR);
   CHECK(test_state.GopLen == 60u);
   CHECK(test_state.IpRatio == VENC_RC_IP_RATIO);
   CHECK(test_state.StatLen == 90u);
   CHECK(test_state.Mbs16 == 16u);
   CHECK(test_state.AllocBps == 1000);
   CHECK(test_state.MeanBps == 1000);
   CHECK(test_state.PeakBps == 1000);
   CHECK(test_state.GopBits == 2000);
   CHECK(test_state.BitPerFrame == 33);
   CHECK(test_state.WatlThrd == 3000);
   CHECK(test_state.WatlBase == 375);
   CHECK(test_state.WatlCommit == 375);
   CHECK(test_state.StatWatl == 375);
   CHECK(test_state.FrameCap == 0);
   CHECK(test_state.FirstFrame == 1u);
   CHECK(test_state.QpInit == -1);
   check_init_window(28, 280);
   CHECK(test_state.StatBits[0] == 280);
   CHECK(test_state.StatBits[1] == 28);
   CHECK(test_state.StatBits[60] == 280);
   CHECK(test_state.StatBits[89] == 28);
   CHECK(test_state.StatSum == 3024);

   /* I：各项取上限：800 Mbit/s、1 帧/秒、全 I、4096×2304。一个 GOP 的位数、
    * P 帧窗口之和与码率窗口之和都超过 32 位。 */
   cfg_default(&C);
   C.TargetBps = 800000000u;
   C.FpsNum = 1u;
   C.FpsDen = 1u;
   C.GopLen = 1u;
   C.Width = 4096u;
   C.Height = 2304u;
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_init(&C, &test_state, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   check_init_common(&C);
   check_init_model_zero();
   CHECK(test_state.Mode == VENC_RC_MODE_CBR);
   CHECK(test_state.GopLen == 500u);
   CHECK(test_state.IpRatio == VENC_RC_IP_RATIO_ALL_I);
   CHECK(test_state.StatLen == 3u);
   CHECK(test_state.Mbs16 == 36864u);
   CHECK(test_state.AllocBps == 800000000);
   CHECK(test_state.MeanBps == 800000000);
   CHECK(test_state.PeakBps == 800000000);
   CHECK(test_state.GopBits == 400000000000);
   CHECK(test_state.BitPerFrame == 800000000);
   CHECK(test_state.WatlThrd == 2400000000);
   CHECK(test_state.WatlBase == 300000000);
   CHECK(test_state.WatlCommit == 300000000);
   CHECK(test_state.StatWatl == 300000000);
   CHECK(test_state.FrameCap == 0);
   CHECK(test_state.FirstFrame == 1u);
   CHECK(test_state.QpInit == -1);
   check_init_window(800000000, 800000000);
   CHECK(test_state.StatBits[0] == 800000000);
   CHECK(test_state.StatBits[1] == 800000000);
   CHECK(test_state.StatBits[2] == 800000000);
   CHECK(test_state.StatSum == 2400000000);

   /* L：统计窗口 1023 帧、GOP 2：码率窗口每格交替是 I 帧与 P 帧的位数。 */
   cfg_default(&C);
   C.GopLen = 2u;
   C.FpsNum = 341u;
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_init(&C, &test_state, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   check_init_common(&C);
   check_init_model_zero();
   CHECK(test_state.Mode == VENC_RC_MODE_CBR);
   CHECK(test_state.GopLen == 2u);
   CHECK(test_state.IpRatio == VENC_RC_IP_RATIO);
   CHECK(test_state.StatLen == 1023u);
   CHECK(test_state.Mbs16 == 8160u);
   CHECK(test_state.AllocBps == 2000000);
   CHECK(test_state.MeanBps == 2000000);
   CHECK(test_state.PeakBps == 2000000);
   CHECK(test_state.GopBits == 11730);
   CHECK(test_state.BitPerFrame == 5865);
   CHECK(test_state.WatlThrd == 6000000);
   CHECK(test_state.WatlBase == 750000);
   CHECK(test_state.WatlCommit == 750000);
   CHECK(test_state.StatWatl == 750000);
   CHECK(test_state.FrameCap == 0);
   CHECK(test_state.FirstFrame == 1u);
   CHECK(test_state.QpInit == -1);
   check_init_window(1066, 10660);
   CHECK(test_state.StatBits[0] == 10660);
   CHECK(test_state.StatBits[1] == 1066);
   CHECK(test_state.StatBits[2] == 10660);
   CHECK(test_state.StatBits[1022] == 10660);
   CHECK(test_state.StatSum == 6002646);

   /* J：固定 QP、起始 QP 自动：只留模式、QP、块数与上一帧类型，模型量全为 0，
    * 没有首帧。起 QP 换成 26。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_CQP;
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_init(&C, &test_state, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   check_init_common(&C);
   CHECK(test_state.Mode == VENC_RC_MODE_CQP);
   CHECK(test_state.QpInit == (int32_t)VENC_RC_CQP_DEFAULT_QP);
   CHECK(test_state.Mbs16 == 8160u);
   CHECK(test_state.FirstFrame == 0u);
   CHECK(test_state.GopLen == 0u);
   CHECK(test_state.IpRatio == 0);
   CHECK(test_state.StatLen == 0u);
   CHECK(test_state.AllocBps == 0);
   CHECK(test_state.MeanBps == 0);
   CHECK(test_state.PeakBps == 0);
   CHECK(test_state.GopBits == 0);
   CHECK(test_state.BitPerFrame == 0);
   CHECK(test_state.WatlThrd == 0);
   CHECK(test_state.WatlBase == 0);
   CHECK(test_state.WatlCommit == 0);
   CHECK(test_state.StatWatl == 0);
   CHECK(test_state.FrameCap == 0);
   check_init_model_zero();
   check_init_window(0, 0);
   CHECK(test_state.StatBits[0] == 0);
   CHECK(test_state.StatSum == 0);

   /* K：固定 QP 取 0，I 帧 QP 差也取 0。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_CQP;
   C.QpInit = 0;
   C.QpDeltaIp = 0u;
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_init(&C, &test_state, &E);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   check_init_common(&C);
   CHECK(test_state.Mode == VENC_RC_MODE_CQP);
   CHECK(test_state.QpInit == 0);
   CHECK(test_state.QpDeltaIp == 0);
   CHECK(test_state.Mbs16 == 8160u);
   CHECK(test_state.FirstFrame == 0u);
   CHECK(test_state.GopLen == 0u);
   CHECK(test_state.IpRatio == 0);
   CHECK(test_state.StatLen == 0u);
   CHECK(test_state.AllocBps == 0);
   CHECK(test_state.MeanBps == 0);
   CHECK(test_state.PeakBps == 0);
   CHECK(test_state.GopBits == 0);
   CHECK(test_state.BitPerFrame == 0);
   CHECK(test_state.WatlThrd == 0);
   CHECK(test_state.WatlBase == 0);
   CHECK(test_state.WatlCommit == 0);
   CHECK(test_state.StatWatl == 0);
   CHECK(test_state.FrameCap == 0);
   check_init_model_zero();
   check_init_window(0, 0);
   CHECK(test_state.StatBits[0] == 0);
   CHECK(test_state.StatSum == 0);

   /* 拒绝：模式 7。状态先填成垃圾，被拒之后一个字节都没动。 */
   cfg_default(&C);
   C.Mode = 7u;
   memset(&test_state, 0xAA, sizeof(test_state));
   memset(&E, 0xAA, sizeof(E));
   R = venc_rc_init(&C, &test_state, &E);
   CHECK_ERR(R, &E, VENC_RC_REJ_MODE, "mode", 7u);
   CHECK(test_state.Mode == 0xAAAAAAAAu);
   CHECK(test_state.StatBits[VENC_RC_STAT_MAX - 1] ==
         (int64_t)0xAAAAAAAAAAAAAAAAull);

   /* 配置指针为空。 */
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_init(NULL, &test_state, &E), &E, VENC_RC_REJ_INPUT, "cfg", 0);

   /* 状态指针为空。 */
   cfg_default(&C);
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_init(&C, NULL, &E), &E, VENC_RC_REJ_INPUT, "state", 0);

   /* 出参可以省：缺省配置照写初值。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   CHECK(test_state.Mode == VENC_RC_MODE_CBR);
   CHECK(test_state.AllocBps == 2000000);
}

/* 在 State 上编一帧：帧开始取决定，帧结束按给定位数与本帧 QP 计入模型。 */
static void
reinit_frame (VENC_RC_STATE *State, uint32_t FrameType, uint64_t FrameBits,
              VENC_RC_FRAME *F)
{
   VENC_RC_RESULT Res;

   CHECK(venc_rc_frame_start(State, FrameType, F, NULL) == VENC_RC_OK);
   Res.FrameBits = FrameBits;
   Res.QpSum = (uint64_t)F->Qp * State->Mbs16;
   Res.QpBlocks = State->Mbs16;
   CHECK(venc_rc_frame_end(State, F, &Res, NULL) == VENC_RC_OK);
}

/*
 * 改码率时重建：1920×1080、30 帧/秒、GOP 60 的 CBR 4 Mbit/s 编第 0 帧 I 与第 1 帧
 * P，I 帧按开发板实测 d3d12probe 的 H.264 IDR 1,467,872 字节（11,742,976 位）计入，
 * 第 1 帧的 I 帧附加修正截到上限 256。改 2 Mbit/s 重建后 NextIRatio 仍是 256，其余
 * 字节与直接用新配置初始化的状态逐字节相同。此后 I（500000 位）、P、P（各 60000
 * 位）、I 四帧：保留时第 2 帧起附加修正是 95、最后一个 I 帧 QP 31；清零时附加修正
 * 都是 0、最后一个 I 帧 QP 30。期望值由参考模型的 reinit_state 与 init_state 算出。
 * 再核配置被拒时状态不动。
 */
static void
test_reinit (void)
{
   static VENC_RC_STATE S, Fresh, Orig;
   static const uint32_t Types[4] = {
      VENC_RC_FRAME_I, VENC_RC_FRAME_P, VENC_RC_FRAME_P, VENC_RC_FRAME_I
   };
   static const uint64_t Bits[4] = { 500000u, 60000u, 60000u, 500000u };
   static const uint32_t KeepQp[4] = { 31u, 32u, 32u, 31u };
   static const int32_t  KeepNir[4] = { 256, 95, 95, 95 };
   static const uint32_t ClearQp[4] = { 31u, 32u, 32u, 30u };
   VENC_RC_CFG   C;
   VENC_RC_FRAME F;
   VENC_RC_ERROR E;
   uint32_t      Index;

   cfg_default(&C);
   C.TargetBps = 4000000u;
   memset(&S, 0, sizeof(S));
   CHECK(venc_rc_init(&C, &S, NULL) == VENC_RC_OK);
   reinit_frame(&S, VENC_RC_FRAME_I, 11742976u, &F);
   CHECK(F.Qp == 24u);
   reinit_frame(&S, VENC_RC_FRAME_P, 200000u, &F);
   CHECK(F.NextIRatio == 256);
   CHECK(S.NextIRatio == 256);

   C.TargetBps = 2000000u;
   memset(&Fresh, 0, sizeof(Fresh));
   CHECK(venc_rc_init(&C, &Fresh, NULL) == VENC_RC_OK);
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_reinit(&C, &S, &E), &E, VENC_RC_OK, NULL, 0);
   CHECK(S.NextIRatio == 256);
   CHECK(S.FirstFrame == 1u);
   CHECK(S.AllocBps == 2000000);
   Fresh.NextIRatio = 256;
   CHECK(memcmp(&S, &Fresh, sizeof(S)) == 0);

   for (Index = 0u; Index < 4u; Index++) {
      reinit_frame(&S, Types[Index], Bits[Index], &F);
      CHECK(F.Qp == KeepQp[Index]);
      CHECK(F.NextIRatio == KeepNir[Index]);
   }
   CHECK(S.NextIRatio == 95);

   /* 对照：整份清零的重建（直接 venc_rc_init）最后一个 I 帧低 1 级。 */
   Fresh.NextIRatio = 0;
   for (Index = 0u; Index < 4u; Index++) {
      reinit_frame(&Fresh, Types[Index], Bits[Index], &F);
      CHECK(F.Qp == ClearQp[Index]);
      CHECK(F.NextIRatio == 0);
   }

   /* 配置被拒：返回原因码，状态逐字节不动。 */
   Orig = S;
   C.Mode = 7u;
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_reinit(&C, &S, &E), &E, VENC_RC_REJ_MODE, "mode", 7u);
   CHECK(memcmp(&S, &Orig, sizeof(S)) == 0);

   /* 状态指针为空：与 venc_rc_init 的拒绝相同。 */
   cfg_default(&C);
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_reinit(&C, NULL, &E), &E, VENC_RC_REJ_INPUT, "state", 0);
}

/*
 * 模型的三个单步：本帧的目标位数、上一帧是 I 帧时的附加比例、首帧 QP 查表。每组
 * 先按配置写状态，再改要比对的字段；期望值由参考模型算出，不在这里手推。
 *
 * 配置的代号：A 是缺省配置，D 是低延迟 VBR，F 是全 I 帧，H 是最小码率与小图像，
 * I 是各项取上限。
 */
static void
test_steps (void)
{
   VENC_RC_CFG C;

   /* 目标位数 1：缺省配置，I 帧与 P 帧的位数比是 160/16。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_I) == 579710);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_P) == 57971);

   /* 2：位数比算到 0，两种帧都截到 16/16。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.ISum = 10;
   test_state.PSum = 1000000;
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_I) == 66666);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_P) == 66666);

   /* 3：位数比很大：I 帧截到 16000/16，P 帧截到 480/16。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.ISum = 500000000;
   test_state.PSum = 1000;
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_I) == 3777148);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_P) == 44943);

   /* 4：位数比 300/16，两种帧都在上限以内。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.ISum = 1500000;
   test_state.PSum = 200000;
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_I) == 964630);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_P) == 51446);

   /* 5：位数比 1200/16：I 帧照用，P 帧截到 480/16。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.ISum = 6000000;
   test_state.PSum = 200000;
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_I) == 2238805);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_P) == 44943);

   /* 6：P 帧窗口之和为 0 时分母按 1 算，与第 3 组同值。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.PSum = 0;
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_I) == 3777148);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_P) == 44943);

   /* 7：低延迟 VBR：I 帧超过单帧上限 200000，取 200000 - 12500，P 帧不到上限。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.PeakBps = 2000000u;
   C.BufferMs = 100u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_I) == 187500);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_P) == 57971);

   /* 8：全 I 帧：位数比是 16/16。 */
   cfg_default(&C);
   C.GopLen = 1u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_I) == 66666);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_P) == 66666);

   /* 9：各项取上限：一个 GOP 的位数乘份数超过 32 位。 */
   cfg_default(&C);
   C.TargetBps = 800000000u;
   C.FpsNum = 1u;
   C.FpsDen = 1u;
   C.GopLen = 1u;
   C.Width = 4096u;
   C.Height = 2304u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_I) == 800000000);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_P) == 800000000);

   /* 10：最小码率与小图像。 */
   cfg_default(&C);
   C.TargetBps = 1000u;
   C.Width = 64u;
   C.Height = 64u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_I) == 289);
   CHECK(venc_rc_alloc_bits(&test_state, VENC_RC_FRAME_P) == 28);

   /* I 帧附加比例：缺省配置，I 帧的预算按 30 份算是 1348314 位。每组只改状态里
    * 上一帧的实际位数、上一个 I 帧的 QP 与原有的修正。 */

   /* 1～2：上一帧不超过预算且原有修正是 0，不变。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.PreRealBits = 0;
   test_state.PreIQp = 30;
   test_state.NextIRatio = 0;
   CHECK(venc_rc_next_i_ratio(&test_state) == 0);

   test_state.PreRealBits = 1000000;
   CHECK(venc_rc_next_i_ratio(&test_state) == 0);

   /* 3～4：超出预算的差额按 256 倍换成 1/64 QP。 */
   test_state.PreRealBits = 1739130;
   CHECK(venc_rc_next_i_ratio(&test_state) == 74);

   test_state.PreRealBits = 1739131;
   CHECK(venc_rc_next_i_ratio(&test_state) == 74);

   /* 5～6：先截到 256，再截到上一个 I 帧的 QP 对应的上限。 */
   test_state.PreRealBits = 3000000;
   CHECK(venc_rc_next_i_ratio(&test_state) == 192);

   test_state.PreRealBits = 5000000;
   CHECK(venc_rc_next_i_ratio(&test_state) == 192);

   /* 7～9：上限按上一个 I 帧的 QP 查表，QP 超过 50 时按 50 查。 */
   test_state.PreRealBits = 10000000;
   test_state.PreIQp = 10;
   CHECK(venc_rc_next_i_ratio(&test_state) == 256);

   test_state.PreIQp = 45;
   CHECK(venc_rc_next_i_ratio(&test_state) == 0);

   test_state.PreIQp = 51;
   CHECK(venc_rc_next_i_ratio(&test_state) == 0);

   /* 10：上一帧不超过预算但原有修正非 0：差额为负，按向零截断得 -66。 */
   test_state.PreRealBits = 1000000;
   test_state.PreIQp = 30;
   test_state.NextIRatio = 100;
   CHECK(venc_rc_next_i_ratio(&test_state) == 34);

   /* 11：叠加后为负，归 0。 */
   test_state.PreRealBits = 500000;
   CHECK(venc_rc_next_i_ratio(&test_state) == 0);

   /* 12：差额取 -256，叠加原有的 300。 */
   test_state.PreRealBits = 0;
   test_state.NextIRatio = 300;
   CHECK(venc_rc_next_i_ratio(&test_state) == 44);

   /* 13～14：叠加后截到上一个 I 帧的 QP 对应的上限，QP 超过 50 时按 50 查。 */
   test_state.PreRealBits = 1800000;
   test_state.PreIQp = 40;
   test_state.NextIRatio = 50;
   CHECK(venc_rc_next_i_ratio(&test_state) == 64);

   test_state.PreIQp = 60;
   CHECK(venc_rc_next_i_ratio(&test_state) == 0);

   /* 首帧 QP 查表：直接给目标位数与 16×16 块数。1～2 目标位数为 0 或负都回 26；
    * 3 是缺省配置首个 I 帧的目标位数与块数；15 是各项取上限的一组；18～19 的块数
    * 为 0。 */
   CHECK(venc_rc_first_qp(0, 8160u) == 26u);
   CHECK(venc_rc_first_qp(-5, 8160u) == 26u);
   CHECK(venc_rc_first_qp(579710, 8160u) == 31u);
   CHECK(venc_rc_first_qp(60000, 8160u) == 45u);
   CHECK(venc_rc_first_qp(1, 8160u) == 45u);
   CHECK(venc_rc_first_qp(100000000, 8160u) == 15u);
   CHECK(venc_rc_first_qp(289, 16u) == 45u);
   CHECK(venc_rc_first_qp(1000, 16u) == 39u);
   CHECK(venc_rc_first_qp(100, 199u) == 45u);
   CHECK(venc_rc_first_qp(100, 200u) == 45u);
   CHECK(venc_rc_first_qp(10000, 1999u) == 45u);
   CHECK(venc_rc_first_qp(10000, 2000u) == 45u);
   CHECK(venc_rc_first_qp(50000, 19999u) == 45u);
   CHECK(venc_rc_first_qp(50000, 20000u) == 45u);
   CHECK(venc_rc_first_qp(800000000, 36864u) == 15u);
   CHECK(venc_rc_first_qp(187500, 8160u) == 42u);
   CHECK(venc_rc_first_qp(1, 262144u) == 45u);
   CHECK(venc_rc_first_qp(1000, 0u) == 15u);
   CHECK(venc_rc_first_qp(100, 0u) == 15u);
}

/*
 * 两个比例：固定码率与峰值受限可变码率下本帧的 QP 修正量。期望值由整数参考模型
 * 算出，不在这里手推。
 *
 * 固定码率各行用配置 A（缺省的固定码率 2 Mbit/s），可变码率各行用配置 B（峰值受限
 * 的可变码率、平均 4 Mbit/s、峰值 6 Mbit/s）。每行都从配置重新写状态，只改要比对
 * 的字段，所以各行互不影响；每行只走一个分支，便于逐项定位。
 */
static void
test_ratios (void)
{
   VENC_RC_CFG C;

   /* 固定码率 1：各项都是 0。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 2000000;
   test_state.LastInsBps = 2000000;
   test_state.PreTargetBits = 60000;
   test_state.PreRealBits = 60000;
   test_state.StatWatl = 750000;
   CHECK(venc_rc_ratio_cbr(&test_state) == 0);

   /* 固定码率 2：花少了先乘 52：52 × (−30000) / 60000 = −26。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 2000000;
   test_state.LastInsBps = 2000000;
   test_state.PreTargetBits = 60000;
   test_state.PreRealBits = 30000;
   test_state.StatWatl = 750000;
   CHECK(venc_rc_ratio_cbr(&test_state) == -26);

   /* 固定码率 3：花多了先乘 64：64 × 30000 / 60000 = 32。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 2000000;
   test_state.LastInsBps = 2000000;
   test_state.PreTargetBits = 60000;
   test_state.PreRealBits = 90000;
   test_state.StatWatl = 750000;
   CHECK(venc_rc_ratio_cbr(&test_state) == 32);

   /* 固定码率 4：差额换成 576，截到 256。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 2000000;
   test_state.LastInsBps = 2000000;
   test_state.PreTargetBits = 60000;
   test_state.PreRealBits = 600000;
   test_state.StatWatl = 750000;
   CHECK(venc_rc_ratio_cbr(&test_state) == 256);

   /* 固定码率 5：码率上升且上一次与目标相差不到目标的 1/16：变化项 69 乘 6 得 414，截到 256；码率偏差 9。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 2400000;
   test_state.LastInsBps = 1950000;
   test_state.PreTargetBits = 60000;
   test_state.PreRealBits = 60000;
   test_state.StatWatl = 750000;
   CHECK(venc_rc_ratio_cbr(&test_state) == 265);

   /* 固定码率 6：码率上升但上一次低于目标四分之一以上：变化项不计；码率偏差 −12。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 1500000;
   test_state.LastInsBps = 1000000;
   test_state.PreTargetBits = 60000;
   test_state.PreRealBits = 60000;
   test_state.StatWatl = 750000;
   CHECK(venc_rc_ratio_cbr(&test_state) == -12);

   /* 固定码率 7：码率下降且上一次高出目标不到 1/16：变化项 −82 乘 4 得 −328，截到 −128；码率偏差 −9。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 1600000;
   test_state.LastInsBps = 2050000;
   test_state.PreTargetBits = 60000;
   test_state.PreRealBits = 60000;
   test_state.StatWatl = 750000;
   CHECK(venc_rc_ratio_cbr(&test_state) == -137);

   /* 固定码率 8：码率下降但上一次高出目标四分之一：变化项不计；码率偏差 12。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 2500000;
   test_state.LastInsBps = 3000000;
   test_state.PreTargetBits = 60000;
   test_state.PreRealBits = 60000;
   test_state.StatWatl = 750000;
   CHECK(venc_rc_ratio_cbr(&test_state) == 12);

   /* 固定码率 9：水位超出基准 5183334：82 截到 32。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 2000000;
   test_state.LastInsBps = 2000000;
   test_state.PreTargetBits = 60000;
   test_state.PreRealBits = 60000;
   test_state.StatWatl = 5933334;
   CHECK(venc_rc_ratio_cbr(&test_state) == 32);

   /* 固定码率 10：水位为 0：−12。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 2000000;
   test_state.LastInsBps = 2000000;
   test_state.PreTargetBits = 60000;
   test_state.PreRealBits = 60000;
   test_state.StatWatl = 0;
   CHECK(venc_rc_ratio_cbr(&test_state) == -12);

   /* 固定码率 11：瞬时码率为 0：码率偏差 −48，截到 −32。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 0;
   test_state.LastInsBps = 0;
   test_state.PreTargetBits = 60000;
   test_state.PreRealBits = 60000;
   test_state.StatWatl = 750000;
   CHECK(venc_rc_ratio_cbr(&test_state) == -32);

   /* 固定码率 12：一亿 bit/s：两个下标都截到 63，变化项为 0；码率偏差 2352 截到 32。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 100000000;
   test_state.LastInsBps = 100000000;
   test_state.PreTargetBits = 60000;
   test_state.PreRealBits = 60000;
   test_state.StatWatl = 750000;
   CHECK(venc_rc_ratio_cbr(&test_state) == 32);

   /* 固定码率 13：上一帧的目标位数为 0 时按 1 算：64 × 9 / 1 = 576，截到 256。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 2000000;
   test_state.LastInsBps = 2000000;
   test_state.PreTargetBits = 0;
   test_state.PreRealBits = 10;
   test_state.StatWatl = 750000;
   CHECK(venc_rc_ratio_cbr(&test_state) == 256);

   /* 固定码率 14：四项都差一点：位数偏差 −52/60001 向零截断为 0；变化项 −10 乘 4
    * 得 −40；码率偏差与水位项都是 0。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 1999999;
   test_state.LastInsBps = 2000000;
   test_state.PreTargetBits = 60001;
   test_state.PreRealBits = 60000;
   test_state.StatWatl = 749999;
   CHECK(venc_rc_ratio_cbr(&test_state) == -40);

   /* 可变码率 1：三项都是 0。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 4000000u;
   C.PeakBps = 6000000u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 4000000;
   test_state.LastInsBps = 4000000;
   test_state.PreTargetBits = 180000;
   test_state.PreRealBits = 180000;
   CHECK(venc_rc_ratio_vbr(&test_state) == 0);

   /* 可变码率 2：花少了先乘 32：32 × (−90000) / 180000 = −16。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 4000000u;
   C.PeakBps = 6000000u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 4000000;
   test_state.LastInsBps = 4000000;
   test_state.PreTargetBits = 180000;
   test_state.PreRealBits = 90000;
   CHECK(venc_rc_ratio_vbr(&test_state) == -16);

   /* 可变码率 3：花多了先乘 64：64 × 90000 / 180000 = 32。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 4000000u;
   C.PeakBps = 6000000u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 4000000;
   test_state.LastInsBps = 4000000;
   test_state.PreTargetBits = 180000;
   test_state.PreRealBits = 270000;
   CHECK(venc_rc_ratio_vbr(&test_state) == 32);

   /* 可变码率 4：高于平均且仍在上升：变化项 56 乘 6 得 336，截到 256；码率偏差 8。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 4000000u;
   C.PeakBps = 6000000u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 5000000;
   test_state.LastInsBps = 4200000;
   test_state.PreTargetBits = 180000;
   test_state.PreRealBits = 180000;
   CHECK(venc_rc_ratio_vbr(&test_state) == 264);

   /* 可变码率 5：码率不升而平均高于上一次：变化项 −153 乘 3 得 −459，截到 −128；码率偏差 −16。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 4000000u;
   C.PeakBps = 6000000u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 2000000;
   test_state.LastInsBps = 3000000;
   test_state.PreTargetBits = 180000;
   test_state.PreRealBits = 180000;
   CHECK(venc_rc_ratio_vbr(&test_state) == -144);

   /* 可变码率 6：上一次高于平均：变化项不计；码率偏差 4。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 4000000u;
   C.PeakBps = 6000000u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 4500000;
   test_state.LastInsBps = 5000000;
   test_state.PreTargetBits = 180000;
   test_state.PreRealBits = 180000;
   CHECK(venc_rc_ratio_vbr(&test_state) == 4);

   /* 可变码率 7：两个瞬时码率相同：变化项为 0；码率偏差 −28 截到 −16。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 4000000u;
   C.PeakBps = 6000000u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 500000;
   test_state.LastInsBps = 500000;
   test_state.PreTargetBits = 180000;
   test_state.PreRealBits = 180000;
   CHECK(venc_rc_ratio_vbr(&test_state) == -16);

   /* 可变码率 8：下标截到 63：变化项 824 乘 6 后截到 256；码率偏差 448 截到 32。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 4000000u;
   C.PeakBps = 6000000u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 60000000;
   test_state.LastInsBps = 1000000;
   test_state.PreTargetBits = 180000;
   test_state.PreRealBits = 180000;
   CHECK(venc_rc_ratio_vbr(&test_state) == 288);

   /* 可变码率 9：I 帧与 P 帧的位数比超过 640：位数偏差 256 与变化项 256 都再截到
    * 32，与第 4 行相比从 264 降到 72；码率偏差 8。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 4000000u;
   C.PeakBps = 6000000u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 5000000;
   test_state.LastInsBps = 4200000;
   test_state.PreTargetBits = 180000;
   test_state.PreRealBits = 900000;
   test_state.ISum = 6000000;
   test_state.PSum = 300000;
   CHECK(venc_rc_ratio_vbr(&test_state) == 72);

   /* 可变码率 10：上一帧的目标位数为 0 时按 1 算：32 × (0 − 1) / 1 = −32。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 4000000u;
   C.PeakBps = 6000000u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.InsBps = 4000000;
   test_state.LastInsBps = 4000000;
   test_state.PreTargetBits = 0;
   test_state.PreRealBits = 0;
   CHECK(venc_rc_ratio_vbr(&test_state) == -32);
}

/* 核一次帧决定的一个字段：不符时打印字段名、实际值与期望值。 */
static void
check_frame_field (int Line, const char *Field, int64_t Got, int64_t Want)
{
   if (Got != Want) {
      printf("FAIL %s:%d: frame %s = %lld, want %lld\n", __FILE__, Line,
             Field, (long long)Got, (long long)Want);
      failures++;
   }
}

/* 核一次帧决定的十二个字段：逐项比较，一次列出所有不符的字段。 */
static void
check_frame (int Line, const VENC_RC_FRAME *F, uint32_t Type, uint32_t Index,
             uint32_t Qp, uint32_t QpMin, uint32_t QpMax, uint32_t RcEnable,
             int64_t Target, int64_t Ins, int32_t Ratio, int32_t Nir,
             int32_t Cur, int32_t Penalty)
{
   check_frame_field(Line, "FrameType", F->FrameType, Type);
   check_frame_field(Line, "FrameIndex", F->FrameIndex, Index);
   check_frame_field(Line, "Qp", F->Qp, Qp);
   check_frame_field(Line, "QpMin", F->QpMin, QpMin);
   check_frame_field(Line, "QpMax", F->QpMax, QpMax);
   check_frame_field(Line, "RcEnable", F->RcEnable, RcEnable);
   check_frame_field(Line, "TargetBits", F->TargetBits, Target);
   check_frame_field(Line, "InsBps", F->InsBps, Ins);
   check_frame_field(Line, "Ratio", F->Ratio, Ratio);
   check_frame_field(Line, "NextIRatio", F->NextIRatio, Nir);
   check_frame_field(Line, "CurScaleQp", F->CurScaleQp, Cur);
   check_frame_field(Line, "Penalty", F->Penalty, Penalty);
}

#define CHECK_FRAME(F, ...) check_frame(__LINE__, (F), __VA_ARGS__)

/* 核一个决定的所有字节都是 0：被拒时出参全 0。一处不符就停，只写一行。 */
static void
check_frame_zero (int Line, const VENC_RC_FRAME *F)
{
   uint32_t Index;

   for (Index = 0u; Index < sizeof(*F); Index++) {
      if (((const uint8_t *)F)[Index] != 0u) {
         printf("FAIL %s:%d: frame byte %u = 0x%02X, want 0\n", __FILE__, Line,
                Index, (unsigned)((const uint8_t *)F)[Index]);
         failures++;
         return;
      }
   }
}

#define CHECK_FRAME_ZERO(F) check_frame_zero(__LINE__, (F))

/*
 * 在 test_state 上取本帧的决定：复制一份状态、把两个出参填成垃圾，再调
 * frame_start，最后核对状态没有被改动。返回原因码，供 CHECK_ERR 核。
 */
static uint32_t
frame_start_of (int Line, uint32_t FrameType, VENC_RC_FRAME *F,
                VENC_RC_ERROR *E)
{
   static VENC_RC_STATE Copy;
   uint32_t R;

   Copy = test_state;
   memset(F, 0xAA, sizeof(*F));
   memset(E, 0xAA, sizeof(*E));
   R = venc_rc_frame_start(&test_state, FrameType, F, E);
   if (memcmp(&Copy, &test_state, sizeof(Copy)) != 0) {
      printf("FAIL %s:%d: frame_start changed the state\n", __FILE__, Line);
      failures++;
   }
   return R;
}

#define FRAME_START(Type) frame_start_of(__LINE__, (Type), &F, &E)

/*
 * 配置 A 编完第 0 帧之后的状态：第 0 帧是 I 帧，帧 QP 31，实际 252340 位，硬件读回
 * 的 QP 和是 31 × 8160、块数 8160。逐字段按参考模型的结果写；帧结束的单测核同一组
 * 数。
 */
static void
state_after_first_i (VENC_RC_STATE *S)
{
   VENC_RC_CFG C;

   cfg_default(&C);
   CHECK(venc_rc_init(&C, S, NULL) == VENC_RC_OK);

   S->FrameCount = 1u;
   S->FirstFrame = 0u;
   S->LastFrameType = VENC_RC_FRAME_I;
   S->CurScaleQp = 2112;
   S->PreIQp = 33;
   S->PrePQp = 0;
   S->NextIRatio = 0;
   S->InsBps = 1977832;
   S->LastInsBps = 2086956;
   S->PreTargetBits = 579710;
   S->PreRealBits = 252340;
   S->WatlCommit = 935674;
   S->StatWatl = 935674;
   S->ISum = 832050;
   S->PSum = 289855;
   S->StatSum = 5933498;
   S->IPos = 1u;
   S->PPos = 0u;
   S->StatPos = 1u;
   S->IBits[0] = 252340;
   S->IBits[1] = 579710;
   S->StatBits[0] = 252340;
   S->MeanQp = 31u;
   S->LastQp = 31u;
   S->QpPenalty = 0;
}

/*
 * 帧开始：每个用例先按"状态"一列准备状态，再取本帧的决定，核十二个字段与状态未改。
 * 期望值由整数参考模型算出，不在这里手推。
 *
 * 状态：A 是缺省配置；A' 是配置 A 编完首个 I 帧之后的状态；B 是峰值受限的 VBR，
 * 平均 4 Mbit/s、峰值 6 Mbit/s；D 是低延迟 VBR，峰值 2 Mbit/s、缓冲 100 毫秒；
 * J 是固定 QP 且起始 QP 自动；K 是固定 QP 取 1。第 1～7 行走首个 I 帧与它的配置与
 * 加量，第 8～18 行走 A' 之后的 P 帧与 I 帧（含加量、位数超出预算、两种加权与两端
 * 截断），第 19～20 行走峰值受限与低延迟的分配，第 21～23 行走固定 QP。
 */
static void
test_frame_start (void)
{
   VENC_RC_CFG   C;
   VENC_RC_FRAME F;
   VENC_RC_ERROR E;
   uint32_t      R;

   /* 1：首个 I 帧：起始 QP 自动，按目标位数与块数查表得 31；起点 QP 就取 31，不减
    * I 帧与 P 帧的 QP 差；本帧之后的定点 QP 是 (31 + 2) × 64 = 2112，即 33 QP。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 31u, 10u, 51u, 1u, 579710, 2086956,
               0, 0, 2112, 0);

   /* 2：首帧给 P 时走非首帧一支：定点 QP 与修正都是 0，截到 P 帧的下限。 */
   R = FRAME_START(VENC_RC_FRAME_P);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_P, 0u, 10u, 10u, 51u, 1u, 57971, 1913043,
               0, 0, 640, 0);

   /* 3：起始 QP 取 30：不再查表，本帧之后的定点 QP 是 30 + 2。 */
   cfg_default(&C);
   C.QpInit = 30;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 30u, 10u, 51u, 1u, 579710, 2086956,
               0, 0, 2048, 0);

   /* 4：I 帧的下限 32、上限 40：起点 QP 30 截到下限 32；定点 QP (30 + 2) × 64 = 2048
    * 正好等于下限 32 × 64，不截。 */
   cfg_default(&C);
   C.QpInit = 30;
   C.QpMinI = 32u;
   C.QpMaxI = 40u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 32u, 32u, 40u, 1u, 579710, 2086956,
               0, 0, 2048, 0);

   /* 5：起始 QP 45 超过上限 40：起点 QP 截到 40；定点 QP (45 + 2) × 64 = 3008 被上限
    * 40 × 64 = 2560 截住。 */
   cfg_default(&C);
   C.QpInit = 45;
   C.QpMaxI = 40u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 40u, 10u, 40u, 1u, 579710, 2086956,
               0, 0, 2560, 0);

   /* 6：低延迟的加量 2 加到起点 QP 上，出参里带出本帧用掉的加量。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   test_state.QpPenalty = 2;
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 33u, 10u, 51u, 1u, 579710, 2086956,
               0, 0, 2112, 2);

   /* 7：I 帧与 P 帧的 QP 差为 0：查表仍得 31，起点 QP 31 不减；定点 QP 是
    * 31 × 64 = 1984，即 31 QP。 */
   cfg_default(&C);
   C.QpDeltaIp = 0u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 31u, 10u, 51u, 1u, 579710, 2086956,
               0, 0, 1984, 0);

   /* 8：A' 之后的第一个 P 帧：修正量 −111 把定点 QP 从 2112 拉到 2001。 */
   state_after_first_i(&test_state);
   R = FRAME_START(VENC_RC_FRAME_P);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_P, 1u, 31u, 10u, 51u, 1u, 60491, 1978672,
               -111, 0, 2001, 0);

   /* 9：同一状态下的 I 帧：修正后 2001 折算 31，与上一个 I 帧的 33 平均得 32，
    * 再减 2。 */
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 1u, 30u, 10u, 51u, 1u, 431001, 2102176,
               -111, 0, 2001, 0);

   /* 10：加量 1 加到起点 QP 上。 */
   state_after_first_i(&test_state);
   test_state.QpPenalty = 1;
   R = FRAME_START(VENC_RC_FRAME_P);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_P, 1u, 32u, 10u, 51u, 1u, 60491, 1978672,
               -111, 0, 2001, 1);

   /* 11：上一帧的实际位数超出预算：I 帧附加修正重算为 128，P 帧的修正变正。 */
   state_after_first_i(&test_state);
   test_state.PreRealBits = 3000000;
   R = FRAME_START(VENC_RC_FRAME_P);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_P, 1u, 35u, 10u, 51u, 1u, 60491, 1978672,
               174, 128, 2286, 0);

   /* 12：上一个 I 帧的 QP 30、本次折算 38：按 0.3 : 0.7 加权得 35，再减 2。 */
   state_after_first_i(&test_state);
   test_state.CurScaleQp = 2560;
   test_state.PreIQp = 30;
   test_state.LastFrameType = VENC_RC_FRAME_P;
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 1u, 33u, 10u, 51u, 1u, 431001, 2102176,
               -111, 0, 2449, 0);

   /* 13：附加修正 128 使本次折算 30：两者相同，取平均 30，再减 2。 */
   state_after_first_i(&test_state);
   test_state.CurScaleQp = 1920;
   test_state.PreIQp = 30;
   test_state.LastFrameType = VENC_RC_FRAME_P;
   test_state.NextIRatio = 128;
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 1u, 28u, 10u, 51u, 1u, 431001, 2102176,
               -111, 128, 1809, 0);

   /* 14：上一个 I 帧的 QP 40 高于 33：不按 0.3 : 0.7 加权，平均得 39，再减 2。 */
   state_after_first_i(&test_state);
   test_state.CurScaleQp = 2560;
   test_state.PreIQp = 40;
   test_state.LastFrameType = VENC_RC_FRAME_P;
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 1u, 37u, 10u, 51u, 1u, 431001, 2102176,
               -111, 0, 2449, 0);

   /* 15：定点 QP 320 与修正之后低于下限：截到 I 帧的下限 10。 */
   state_after_first_i(&test_state);
   test_state.CurScaleQp = 320;
   test_state.PreIQp = 8;
   test_state.LastFrameType = VENC_RC_FRAME_P;
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 1u, 10u, 10u, 51u, 1u, 431001, 2102176,
               -111, 0, 640, 0);

   /* 16：定点 QP 与附加修正都取上限：3264 + (−111) = 3153 在范围里不截，附加修正取
    * 上限 640；起点 QP 由 3153 + 640 折算 59、与上一个 I 帧的 51 平均得 55，再减 2
    * 得 53，截到上限 51。 */
   state_after_first_i(&test_state);
   test_state.CurScaleQp = 3264;
   test_state.PreIQp = 51;
   test_state.LastFrameType = VENC_RC_FRAME_P;
   test_state.NextIRatio = 640;
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 1u, 51u, 10u, 51u, 1u, 431001, 2102176,
               -111, 640, 3153, 0);

   /* 17：P 帧的起点 QP 取定点 QP 的整数部分。 */
   state_after_first_i(&test_state);
   test_state.CurScaleQp = 3000;
   R = FRAME_START(VENC_RC_FRAME_P);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_P, 1u, 45u, 10u, 51u, 1u, 60491, 1978672,
               -111, 0, 2889, 0);

   /* 18：P 帧的定点 QP 加修正后低于下限：截到 10 × 64。 */
   state_after_first_i(&test_state);
   test_state.CurScaleQp = 100;
   R = FRAME_START(VENC_RC_FRAME_P);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_P, 1u, 10u, 10u, 51u, 1u, 60491, 1978672,
               -111, 0, 640, 0);

   /* 19：配置 B 的首个 I 帧：按峰值 6 Mbit/s 分配，目标位数 1739130。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 4000000u;
   C.PeakBps = 6000000u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 20u, 10u, 51u, 1u, 1739130, 6260868,
               0, 0, 1408, 0);

   /* 20：配置 D 的首个 I 帧：目标位数被单帧上限 200000 截成 187500。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.PeakBps = 2000000u;
   C.BufferMs = 100u;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 42u, 10u, 51u, 1u, 187500, 1956219,
               0, 0, 2816, 0);

   /* 21～22：配置 J 的固定 QP：不开码率控制，I 帧 26 − 2、P 帧 26，上下限都取本帧
    * 的 QP，模型量全为 0。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_CQP;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 24u, 24u, 24u, 0u, 0, 0, 0, 0, 0, 0);

   R = FRAME_START(VENC_RC_FRAME_P);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_P, 0u, 26u, 26u, 26u, 0u, 0, 0, 0, 0, 0, 0);

   /* 23：配置 K 的固定 QP 取 1：I 帧 1 − 2 小于 0，取 0。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_CQP;
   C.QpInit = 1;
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_OK, NULL, 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 0u, 0u, 0u, 0u, 0, 0, 0, 0, 0, 0);

   /* 拒绝：前四行之后核出参的每个字节都是 0；状态与出参为空的两行没有出参可核。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);

   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_frame_start(NULL, VENC_RC_FRAME_I, &F, &E), &E,
             VENC_RC_REJ_INPUT, "state", 0);

   memset(&F, 0xAA, sizeof(F));
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_frame_start(&test_state, VENC_RC_FRAME_I, NULL, &E), &E,
             VENC_RC_REJ_INPUT, "out", 0);

   /* 模式 7：状态的守卫先拦下。 */
   test_state.Mode = 7u;
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_REJ_INPUT, "state.mode", 7u);
   CHECK_FRAME_ZERO(&F);

   /* 没有初始化的状态：模式 0、统计窗口长 0。 */
   memset(&test_state, 0, sizeof(test_state));
   R = FRAME_START(VENC_RC_FRAME_I);
   CHECK_ERR(R, &E, VENC_RC_REJ_INPUT, "state.stat_len", 0u);
   CHECK_FRAME_ZERO(&F);

   /* 帧类型 2：状态的守卫之后才判。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &test_state, NULL) == VENC_RC_OK);
   R = FRAME_START(VENC_RC_FRAME_P + 1u);
   CHECK_ERR(R, &E, VENC_RC_REJ_TYPE, "frame.type", 2u);
   CHECK_FRAME_ZERO(&F);

   /* 出参可以省：缺省配置的首个 I 帧与第 1 行相同。 */
   memset(&F, 0xAA, sizeof(F));
   CHECK(venc_rc_frame_start(&test_state, VENC_RC_FRAME_I, &F, NULL) ==
         VENC_RC_OK);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 31u, 10u, 51u, 1u, 579710, 2086956,
               0, 0, 2112, 0);
}

/* 核状态的一个字段：不符时打印字段名与两处取值。 */
static void
check_state_field (int Line, const char *Field, int64_t Got, int64_t Want)
{
   if (Got != Want) {
      printf("FAIL %s:%d: state %s = %lld, want %lld\n", __FILE__, Line,
             Field, (long long)Got, (long long)Want);
      failures++;
   }
}

#define CHECK_STATE(Field, Got, Want) \
   check_state_field(__LINE__, (Field), (int64_t)(Got), (int64_t)(Want))

/*
 * 帧结束：配置 A 编完第 0 帧 I 之后的整份状态与参考模型逐字节相同，另核三处便于
 * 定位的字段；同一状态与同一决定在三份副本上结束，各核一处极端位数；六个拒绝不改
 * 状态；低延迟的加量三档；固定 QP 不推进模型；重编时帧开始给出相同的决定。
 *
 * 期望值由参考模型的 frame_end 算出，不在这里手推。状态约 8.3 KiB，两份副本不放在
 * 栈上。
 */
static void
test_frame_end (void)
{
   static VENC_RC_STATE S1, S2;
   VENC_RC_CFG    C;
   VENC_RC_FRAME  F, G;
   VENC_RC_RESULT Res;
   VENC_RC_ERROR  E;
   uint32_t       K;

   /* 1：第 0 帧 I 结束之后整份状态与参考模型相同，填充字节也都是 0。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   Res.FrameBits = 252340u;
   Res.QpSum = 31u * 8160u;
   Res.QpBlocks = 8160u;
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_frame_end(&S1, &F, &Res, &E), &E, VENC_RC_OK, NULL, 0);
   state_after_first_i(&S2);
   CHECK(memcmp(&S1, &S2, sizeof(S1)) == 0);
   CHECK(S1.WatlCommit == 935674);
   CHECK(S1.InsBps == 1977832);
   CHECK(S1.PreIQp == 33);

   /* 2：同一状态与同一决定在三份副本上结束，各核一处极端值。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);

   /* 实际位数超过水位上限：水位取上限减去一帧的位数，平均 QP 没有块时为 0。 */
   Res.FrameBits = 20000000u;
   Res.QpSum = 0u;
   Res.QpBlocks = 0u;
   S2 = S1;
   CHECK(venc_rc_frame_end(&S2, &F, &Res, NULL) == VENC_RC_OK);
   CHECK(S2.WatlCommit == 5933334);
   CHECK(S2.StatWatl == 5933334);
   CHECK(S2.InsBps == 8560386);
   CHECK(S2.ISum == 20579710);
   CHECK(S2.MeanQp == 0u);

   /* 实际 0 位：水位按一帧的位数排空；平均 QP 向下取整。 */
   Res.FrameBits = 0u;
   Res.QpSum = 100u;
   Res.QpBlocks = 8160u;
   S2 = S1;
   CHECK(venc_rc_frame_end(&S2, &F, &Res, NULL) == VENC_RC_OK);
   CHECK(S2.WatlCommit == 683334);
   CHECK(S2.StatWatl == 683334);
   CHECK(S2.InsBps == 1893719);
   CHECK(S2.ISum == 579710);
   CHECK(S2.MeanQp == 0u);

   /* 实际位数取上限 2 的 36 次方位：正常结束。 */
   Res.FrameBits = 1ull << 36;
   S2 = S1;
   CHECK(venc_rc_frame_end(&S2, &F, &Res, NULL) == VENC_RC_OK);
   CHECK(S2.FrameCount == 1u);

   /* 3：六个拒绝都不改状态。第 0 帧的决定与状态由配置 A 重新写。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   Res.FrameBits = 252340u;
   Res.QpSum = 31u * 8160u;
   Res.QpBlocks = 8160u;

   /* 实际位数超过上限一位。 */
   Res.FrameBits = (1ull << 36) + 1u;
   S2 = S1;
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_frame_end(&S1, &F, &Res, &E), &E, VENC_RC_REJ_BITS,
             "result.frame_bits", 68719476737ull);
   CHECK(memcmp(&S2, &S1, sizeof(S1)) == 0);
   Res.FrameBits = 252340u;

   /* 序号与状态的帧数不符。 */
   F.FrameIndex = 1u;
   S2 = S1;
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_frame_end(&S1, &F, &Res, &E), &E, VENC_RC_REJ_ORDER,
             "frame.index", 1u);
   CHECK(memcmp(&S2, &S1, sizeof(S1)) == 0);
   F.FrameIndex = 0u;

   /* 帧类型 2。 */
   F.FrameType = 2u;
   S2 = S1;
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_frame_end(&S1, &F, &Res, &E), &E, VENC_RC_REJ_TYPE,
             "frame.type", 2u);
   CHECK(memcmp(&S2, &S1, sizeof(S1)) == 0);
   F.FrameType = VENC_RC_FRAME_I;

   /* 三个指针为空。 */
   S2 = S1;
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_frame_end(NULL, &F, &Res, &E), &E, VENC_RC_REJ_INPUT,
             "state", 0);
   CHECK(memcmp(&S2, &S1, sizeof(S1)) == 0);

   S2 = S1;
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_frame_end(&S1, NULL, &Res, &E), &E, VENC_RC_REJ_INPUT,
             "frame", 0);
   CHECK(memcmp(&S2, &S1, sizeof(S1)) == 0);

   S2 = S1;
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_frame_end(&S1, &F, NULL, &E), &E, VENC_RC_REJ_INPUT,
             "result", 0);
   CHECK(memcmp(&S2, &S1, sizeof(S1)) == 0);

   /* 状态全为 0：统计窗口长 0，状态的守卫先拦下，与帧开始的次序相同。 */
   memset(&S1, 0, sizeof(S1));
   S2 = S1;
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_frame_end(&S1, &F, &Res, &E), &E, VENC_RC_REJ_INPUT,
             "state.stat_len", 0u);
   CHECK(memcmp(&S2, &S1, sizeof(S1)) == 0);

   /* 同一个决定结束两次：第一次成功，第二次的序号与状态的帧数不符。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_end(&S1, &F, &Res, NULL) == VENC_RC_OK);
   S2 = S1;
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_frame_end(&S1, &F, &Res, &E), &E, VENC_RC_REJ_ORDER,
             "frame.index", 0u);
   CHECK(memcmp(&S2, &S1, sizeof(S1)) == 0);

   /* 4：低延迟的加量三档：单帧上限 200000 位，各行的实际位数取三档的边界。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.PeakBps = 2000000u;
   C.BufferMs = 100u;
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(S1.FrameCap == 200000);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   {
      static const uint64_t Bits[6] = { 200000u, 200001u, 300000u, 300001u,
                                        400000u, 400001u };
      static const int32_t  Pen[6] = { 0, 1, 1, 2, 2, 3 };

      for (K = 0u; K < 6u; K++) {
         S2 = S1;
         Res.FrameBits = Bits[K];
         Res.QpSum = 0u;
         Res.QpBlocks = 0u;
         CHECK(venc_rc_frame_end(&S2, &F, &Res, NULL) == VENC_RC_OK);
         CHECK_STATE("qp_penalty", S2.QpPenalty, Pen[K]);
      }
   }

   /* 5：固定 QP：只记帧数与两处 QP，模型量不动。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_CQP;
   C.QpInit = 30;
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_P, &F, NULL) == VENC_RC_OK);
   CHECK(F.Qp == 30u);
   Res.FrameBits = 123456u;
   Res.QpSum = 2970u;
   Res.QpBlocks = 99u;
   CHECK(venc_rc_frame_end(&S1, &F, &Res, NULL) == VENC_RC_OK);
   CHECK(S1.FrameCount == 1u);
   CHECK(S1.MeanQp == 30u);
   CHECK(S1.LastQp == 30u);
   CHECK(S1.StatSum == 0);
   CHECK(S1.InsBps == 0);

   /* 6：重编：同一状态下连调两次帧开始，两次的决定逐字节相同。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   memset(&G, 0xAA, sizeof(G));
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &G, NULL) == VENC_RC_OK);
   CHECK(memcmp(&F, &G, sizeof(F)) == 0);
}

/*
 * 序列用例的内容模型：一帧的实际位数由帧 QP、帧类型与复杂度给出，全部整数。QP 每
 * 小 6 位数翻倍，I 帧是同复杂度 P 帧的 5 倍。1080p、QP 30、复杂度 5000 的 P 帧约
 * 5.7 万位，接近 2 Mbit/s、30 帧/秒的每帧预算。期望的 QP 与目标位数由参考模型算出。
 */
static const uint64_t pow6[6] = { 256u, 287u, 323u, 362u, 406u, 456u };

static uint64_t
model_bits (uint32_t Qp, uint32_t Type, uint64_t C)
{
   uint32_t E = 51u - Qp;
   uint64_t V = (C * pow6[E % 6u]) << (E / 6u);

   V >>= 8;
   if (Type == VENC_RC_FRAME_I)
      V *= 5u;
   return V;
}

/* GOP 为 0 时只有第 0 帧是 I 帧，否则每 Gop 帧一个 I 帧。 */
static uint32_t
seq_type (uint32_t Index, uint32_t Gop)
{
   if (Gop == 0u)
      return (Index == 0u) ? VENC_RC_FRAME_I : VENC_RC_FRAME_P;
   return (Index % Gop == 0u) ? VENC_RC_FRAME_I : VENC_RC_FRAME_P;
}

typedef uint64_t (*SEQ_CPLX) (uint32_t Index);

typedef struct SEQ_ROW {
   uint32_t  Qp;
   int64_t   Target;
   uint64_t  Bits;
   int32_t   Penalty;
} SEQ_ROW;

/* 运行 Frames 帧：每帧开始、按内容模型给实际位数、结束。Rows 记逐帧的决定与位数；
 * Last 可省，不为 NULL 时写最后一帧的决定。 */
static void
run_seq (const VENC_RC_CFG *Cfg, uint32_t Frames, SEQ_CPLX Cplx,
         VENC_RC_STATE *S, SEQ_ROW *Rows, VENC_RC_FRAME *Last)
{
   VENC_RC_FRAME F;
   VENC_RC_RESULT Res;
   uint32_t I;

   CHECK(venc_rc_init(Cfg, S, NULL) == VENC_RC_OK);
   for (I = 0u; I < Frames; I++) {
      uint32_t Type = seq_type(I, Cfg->GopLen);

      CHECK(venc_rc_frame_start(S, Type, &F, NULL) == VENC_RC_OK);
      Rows[I].Qp = F.Qp;
      Rows[I].Target = F.TargetBits;
      Rows[I].Penalty = F.Penalty;
      Rows[I].Bits = model_bits(F.Qp, Type, Cplx(I));
      Res.FrameBits = Rows[I].Bits;
      Res.QpSum = F.Qp * S->Mbs16;
      Res.QpBlocks = S->Mbs16;
      CHECK(venc_rc_frame_end(S, &F, &Res, NULL) == VENC_RC_OK);
      if (Last != NULL)
         *Last = F;
   }
}

/* 恒定复杂度的三种取值：接近每帧预算、低复杂度与极低复杂度。 */
static uint64_t
cplx_5000 (uint32_t Index)
{
   (void)Index;
   return 5000u;
}

static uint64_t
cplx_500 (uint32_t Index)
{
   (void)Index;
   return 500u;
}

static uint64_t
cplx_5 (uint32_t Index)
{
   (void)Index;
   return 5u;
}

/* 场景切换：第 30 帧起复杂度乘 4 或乘 6。 */
static uint64_t
cplx_scene4 (uint32_t Index)
{
   return (Index < 30u) ? 5000u : 20000u;
}

static uint64_t
cplx_scene6 (uint32_t Index)
{
   return (Index < 30u) ? 5000u : 30000u;
}

/* 逐帧变化的复杂度：1000～7999 之间按 397 的步长循环。 */
static uint64_t
cplx_vary (uint32_t Index)
{
   return 1000u + (397u * Index) % 7000u;
}

/* 逐帧比一条序列的 QP 与目标位数，第一处不同就停并打印帧号与两处取值。 */
static void
check_seq (const char *Name, const SEQ_ROW *Rows, const uint32_t *Qp,
           const int64_t *Target)
{
   uint32_t I;

   for (I = 0u; I < 60u; I++) {
      if (Rows[I].Qp != Qp[I] || Rows[I].Target != Target[I]) {
         printf("FAIL %s: frame %u qp %u target %lld, want qp %u target %lld\n",
                Name, I, Rows[I].Qp, (long long)Rows[I].Target, Qp[I],
                (long long)Target[I]);
         failures++;
         return;
      }
   }
}

static const uint32_t seq_s1_qp[60] = {
   31, 31, 31, 31, 30, 30, 30, 30, 30, 30, 30, 30,
   30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30,
   30, 30, 30, 30, 29, 29, 30, 29, 29, 29, 29, 29,
   29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29,
   29, 29, 29, 29, 30, 30, 30, 29, 30, 30, 29, 29,
};
static const int64_t seq_s1_target[60] = {
   579710, 60491, 60320, 60093, 59925, 59869, 59869, 60037,
   60150, 60320, 60320, 60320, 60320, 60320, 60320, 60320,
   60320, 60320, 60320, 60320, 60320, 60320, 60320, 60320,
   60320, 60320, 60320, 60320, 60320, 60491, 60606, 60606,
   60778, 60894, 60894, 60894, 61068, 61068, 61068, 61068,
   61068, 61068, 61068, 61068, 61068, 61068, 61068, 61068,
   61068, 61068, 61068, 61068, 61068, 60894, 60778, 60606,
   60606, 60491, 60491, 60606,
};
static const uint32_t seq_s2_qp[60] = {
   31, 31, 31, 31, 30, 30, 30, 30, 30, 30, 30, 30,
   30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30,
   30, 30, 30, 30, 29, 29, 30, 33, 35, 37, 37, 38,
   39, 39, 40, 41, 41, 41, 41, 41, 41, 41, 41, 42,
   42, 42, 42, 42, 42, 42, 42, 42, 42, 42, 42, 42,
};
static const int64_t seq_s2_target[60] = {
   579710, 60491, 60320, 60093, 59925, 59869, 59869, 60037,
   60150, 60320, 60320, 60320, 60320, 60320, 60320, 60320,
   60320, 60320, 60320, 60320, 60320, 60320, 60320, 60320,
   60320, 60320, 60320, 60320, 60320, 60491, 60606, 63054,
   63872, 64257, 64451, 64646, 63936, 63366, 62930, 62622,
   62135, 61776, 61479, 61185, 61068, 61068, 61068, 61068,
   60894, 60778, 60606, 60491, 60320, 60320, 60320, 60320,
   60320, 60320, 60320, 60320,
};
static const uint32_t seq_s3_qp[60] = {
   20, 21, 21, 21, 20, 20, 20, 20, 20, 20, 20, 20,
   20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20,
   20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20,
   20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20,
   20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20,
};
static const int64_t seq_s3_target[60] = {
   1739130, 186770, 183556, 178438, 170212, 153846, 134831, 134831,
   134831, 134831, 134831, 134831, 134831, 134831, 134831, 134831,
   134831, 134831, 134831, 134831, 134831, 134831, 134831, 134831,
   134831, 134831, 134831, 134831, 134831, 134831, 134831, 134831,
   134831, 134831, 134831, 134831, 134831, 134831, 134831, 134831,
   134831, 134831, 134831, 134831, 134831, 134831, 134831, 134831,
   134831, 134831, 134831, 134831, 134831, 134831, 134831, 134831,
   134831, 134831, 134831, 134831,
};
static const uint32_t seq_s4_qp[60] = {
   42, 43, 42, 42, 41, 41, 40, 40, 39, 38, 38, 38,
   37, 37, 36, 36, 35, 35, 35, 35, 34, 33, 33, 33,
   33, 32, 32, 32, 32, 31, 31, 37, 36, 38, 39, 40,
   40, 41, 41, 42, 42, 42, 42, 43, 43, 43, 43, 43,
   44, 44, 44, 44, 44, 44, 44, 44, 44, 44, 44, 44,
};
static const int64_t seq_s4_target[60] = {
   187500, 61955, 60952, 59645, 57709, 54700, 49155, 50078,
   50673, 51571, 52416, 53244, 53736, 54468, 54982, 55459,
   55944, 56587, 56990, 57399, 57605, 57971, 58394, 58769,
   59149, 59479, 59757, 59925, 60093, 60263, 60548, 64192,
   64842, 65306, 65573, 65775, 65173, 65040, 64646, 64451,
   64192, 64064, 63872, 63808, 63618, 63492, 63429, 63303,
   63241, 63116, 63054, 62930, 62806, 62683, 62683, 62683,
   62683, 62683, 62683, 62683,
};
static const uint32_t seq_s5_qp[60] = {
   28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30,
   30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30,
   30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30,
   30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30,
   30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30,
};
static const int64_t seq_s5_target[60] = {
   0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0,
};
static const uint32_t seq_s6_qp[60] = {
   45, 44, 43, 43, 42, 42, 40, 40, 40, 39, 39, 38,
   38, 38, 37, 37, 37, 36, 36, 36, 36, 36, 35, 35,
   35, 35, 35, 34, 34, 34, 34, 34, 34, 34, 34, 34,
   34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34,
   34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34,
};
static const int64_t seq_s6_target[60] = {
   289, 30, 30, 29, 29, 28, 27, 28,
   28, 28, 29, 29, 29, 29, 29, 30,
   30, 30, 30, 30, 30, 30, 30, 30,
   30, 31, 31, 31, 31, 31, 31, 31,
   31, 31, 31, 31, 31, 31, 31, 31,
   31, 31, 31, 31, 31, 31, 31, 31,
   31, 31, 31, 31, 31, 31, 31, 31,
   31, 31, 31, 31,
};
static const uint32_t seq_s7_qp[60] = {
   15, 13, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10,
   10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10,
   10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10,
   10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10,
   10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10,
};
static const int64_t seq_s7_target[60] = {
   800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000,
   800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000,
   800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000,
   800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000,
   800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000,
   800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000,
   800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000, 800000000,
   800000000, 800000000, 800000000, 800000000,
};
static const uint32_t seq_s8_qp[60] = {
   30, 31, 31, 31, 31, 30, 30, 30, 30, 30, 29, 29,
   29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29,
   29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29,
   29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29,
   29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29,
};
static const int64_t seq_s8_target[60] = {
   655533, 65925, 65876, 65828, 65779, 65714, 65674, 65706,
   65730, 65755, 65779, 65803, 65828, 65852, 65876, 65893,
   65893, 65893, 65893, 65893, 65893, 65893, 65893, 65893,
   65893, 65893, 65893, 65893, 65893, 65893, 65893, 65893,
   65893, 65893, 65893, 65893, 65893, 65893, 65893, 65893,
   65893, 65893, 65893, 65893, 65893, 65893, 65893, 65893,
   65893, 65893, 65893, 65893, 65893, 65893, 65893, 65893,
   65893, 65893, 65893, 65893,
};
static const uint32_t seq_s9_qp[60] = {
   45, 44, 44, 44, 44, 44, 44, 44, 43, 43, 43, 43,
   43, 43, 43, 43, 43, 43, 43, 43, 43, 43, 43, 43,
   42, 42, 42, 42, 42, 42, 42, 42, 42, 43, 43, 42,
   42, 42, 43, 43, 42, 42, 42, 43, 43, 42, 42, 42,
   43, 43, 42, 42, 42, 43, 43, 42, 42, 42, 43, 43,
};
static const int64_t seq_s9_target[60] = {
   66666, 66666, 66666, 66666, 66666, 66666, 66666, 66666,
   66666, 66666, 66666, 66666, 66666, 66666, 66666, 66666,
   66666, 66666, 66666, 66666, 66666, 66666, 66666, 66666,
   66666, 66666, 66666, 66666, 66666, 66666, 66666, 66666,
   66666, 66666, 66666, 66666, 66666, 66666, 66666, 66666,
   66666, 66666, 66666, 66666, 66666, 66666, 66666, 66666,
   66666, 66666, 66666, 66666, 66666, 66666, 66666, 66666,
   66666, 66666, 66666, 66666,
};
static const uint32_t seq_s10_qp[60] = {
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};
static const int64_t seq_s10_target[60] = {
   579710, 44943, 56537, 61244, 63178, 64257, 64908, 64908,
   64908, 64908, 64908, 64908, 64908, 64908, 64908, 64908,
   64908, 64908, 64908, 64908, 64908, 64908, 64908, 64908,
   64908, 64908, 64908, 64908, 64908, 64908, 64908, 64908,
   64908, 64908, 64908, 64908, 64908, 64908, 64908, 64908,
   64908, 64908, 64908, 64908, 64908, 64908, 64908, 64908,
   64908, 64908, 64908, 64908, 64908, 64908, 64908, 64908,
   64908, 64908, 64908, 64908,
};
static const uint32_t seq_s11_qp[60] = {
   51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51,
   51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51,
   51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51,
   51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51,
   51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51, 51,
};
static const int64_t seq_s11_target[60] = {
   579710, 62317, 61185, 59534, 56737, 51036, 44943, 44943,
   44943, 44943, 44943, 44943, 44943, 44943, 44943, 44943,
   44943, 44943, 44943, 44943, 44943, 44943, 44943, 44943,
   44943, 44943, 44943, 44943, 44943, 44943, 44943, 44943,
   44943, 44943, 44943, 44943, 44943, 44943, 44943, 44943,
   44943, 44943, 44943, 44943, 44943, 44943, 44943, 44943,
   44943, 44943, 44943, 44943, 44943, 44943, 44943, 44943,
   44943, 44943, 44943, 44943,
};
static const uint32_t seq_s12_qp[60] = {
   24, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25,
   24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24,
   24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24,
   24, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23,
   23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23,
};
static const int64_t seq_s12_target[60] = {
   1231884, 128301, 127699, 127221, 126629, 125925, 125230, 125230,
   125230, 125230, 125230, 125230, 125230, 125577, 126042, 126394,
   126747, 126984, 126984, 126984, 126984, 126984, 126984, 126984,
   126984, 126984, 126984, 126984, 126984, 126984, 126984, 126984,
   126984, 126984, 126984, 126984, 126984, 126984, 127340, 127699,
   128060, 128423, 128666, 128666, 128666, 128666, 128666, 128666,
   128666, 128666, 128666, 128666, 128666, 128666, 128666, 128666,
   128666, 128666, 128666, 128666,
};

/* 序列结束时的状态：参考模型给出的一行。 */
typedef struct SEQ_END {
   const char *Name;
   uint32_t    FrameCount;
   int32_t     CurScaleQp;
   int32_t     PreIQp;
   int32_t     PrePQp;
   int64_t     InsBps;
   int64_t     LastInsBps;
   int64_t     WatlCommit;
   int64_t     ISum;
   int64_t     PSum;
   int64_t     StatSum;
   int64_t     PreTargetBits;
   int64_t     PreRealBits;
   uint32_t    MeanQp;
} SEQ_END;

/* 核结束状态的一个字段：不符时打印序列名、字段名与两处取值。 */
static void
check_end_field (const char *Name, const char *Field, int64_t Got, int64_t Want)
{
   if (Got != Want) {
      printf("FAIL %s: state %s = %lld, want %lld\n", Name, Field,
             (long long)Got, (long long)Want);
      failures++;
   }
}

/* 核一条序列运行完之后的整份状态（13 个字段）。 */
static void
check_state_end (const SEQ_END *W, const VENC_RC_STATE *S)
{
   check_end_field(W->Name, "frame_count", S->FrameCount, W->FrameCount);
   check_end_field(W->Name, "cur_scale_qp", S->CurScaleQp, W->CurScaleQp);
   check_end_field(W->Name, "pre_i_qp", S->PreIQp, W->PreIQp);
   check_end_field(W->Name, "pre_p_qp", S->PrePQp, W->PrePQp);
   check_end_field(W->Name, "ins_bps", S->InsBps, W->InsBps);
   check_end_field(W->Name, "last_ins_bps", S->LastInsBps, W->LastInsBps);
   check_end_field(W->Name, "watl_commit", S->WatlCommit, W->WatlCommit);
   check_end_field(W->Name, "i_sum", S->ISum, W->ISum);
   check_end_field(W->Name, "p_sum", S->PSum, W->PSum);
   check_end_field(W->Name, "stat_sum", S->StatSum, W->StatSum);
   check_end_field(W->Name, "pre_target_bits", S->PreTargetBits,
                   W->PreTargetBits);
   check_end_field(W->Name, "pre_real_bits", S->PreRealBits, W->PreRealBits);
   check_end_field(W->Name, "mean_qp", S->MeanQp, W->MeanQp);
}

/*
 * 12 条 60 帧的序列：逐帧核帧 QP 与目标位数，6 条再核结束时的状态，另核 8 条性质。
 * 序列把帧开始与帧结束串起来，前面的任何一处偏差都会在某一帧显出来。
 *
 * 期望值由参考模型的 run_seq 算出，不在这里手推。配置都从缺省配置出发，只改要比对
 * 的字段。状态约 8.3 KiB、逐帧记录 60 行，都不放在栈上。
 */
static void
test_sequences (void)
{
   static SEQ_ROW Rows[60];
   static VENC_RC_STATE Seq;
   static VENC_RC_STATE Copy;
   static const SEQ_END EndS1 = { "S1", 60u, 1885, 33, 29, 2003611, 2002668,
                                  500006, 832050, 303435, 6010835, 60606,
                                  63437, 29u };
   static const SEQ_END EndS4 = { "S4", 60u, 2865, 44, 44, 1998001, 1996473,
                                  807585, 650410, 336325, 5994003, 62683,
                                  67265, 44u };
   static const SEQ_END EndS5 = { "S5", 60u, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                  30u };
   static const SEQ_END EndS6 = { "S6", 60u, 2181, 47, 34, 962, 961, 190, 330,
                                  175, 2887, 31, 35, 34u };
   static const SEQ_END EndS7 = { "S7", 60u, 640, 10, 0, 2850000, 268566666, 0,
                                  5700000, 4000000000, 8550000, 800000000,
                                  2850000, 10u };
   static const SEQ_END EndS10 = { "S10", 60u, 0, 0, 0, 39366956, 38785259,
                                   5933334, 9629710, 9050000, 118100869, 64908,
                                   1810000, 0u };
   VENC_RC_CFG   C;
   VENC_RC_FRAME Last;
   VENC_RC_HW    Hw;
   uint64_t      Tot;
   uint32_t      I;
   uint32_t      First;
   uint32_t      Qp31;

   /* S1：缺省的 CBR：2 Mbit/s、30 帧/秒、GOP 60、1080p，复杂度恒定。 */
   cfg_default(&C);
   run_seq(&C, 60u, cplx_5000, &Seq, Rows, NULL);
   check_seq("S1", Rows, seq_s1_qp, seq_s1_target);
   check_state_end(&EndS1, &Seq);

   /* 性质 1：60 帧的实际位数与预算 60 × 66666 相差不超过 10%。 */
   Tot = 0u;
   for (I = 0u; I < 60u; I++)
      Tot += Rows[I].Bits;
   CHECK(Tot * 10u >= 3999960u * 9u && Tot * 10u <= 3999960u * 11u);

   /* S2：同一配置，第 30 帧起复杂度乘 4（场景切换）。 */
   cfg_default(&C);
   run_seq(&C, 60u, cplx_scene4, &Seq, Rows, NULL);
   check_seq("S2", Rows, seq_s2_qp, seq_s2_target);

   /* 性质 2：切换后 QP 上升、之后不再下降，从某一帧起实际位数不超过目标的 110%。 */
   CHECK(Rows[31].Qp > Rows[29].Qp);
   {
      uint32_t Mono = 1u;

      for (I = 30u; I < 60u; I++) {
         if (Rows[I].Qp < Rows[I - 1u].Qp)
            Mono = 0u;
      }
      CHECK(Mono == 1u);
   }
   First = 60u;
   for (I = 30u; I < 60u; I++) {
      if (Rows[I].Bits * 10u <= (uint64_t)Rows[I].Target * 11u) {
         First = I;
         break;
      }
   }
   CHECK(First <= 40u);
   {
      uint32_t Within = 1u;

      for (I = First; I < 60u; I++) {
         if (Rows[I].Bits * 10u > (uint64_t)Rows[I].Target * 11u)
            Within = 0u;
      }
      CHECK(Within == 1u);
   }

   /* S3：峰值受限的 VBR 与低复杂度：实际位数远低于两个预算，QP 截在下限 20。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 4000000u;
   C.PeakBps = 6000000u;
   C.QpMinI = 20u;
   C.QpMinP = 20u;
   run_seq(&C, 60u, cplx_500, &Seq, Rows, NULL);
   check_seq("S3", Rows, seq_s3_qp, seq_s3_target);

   /* 性质 3：实际位数之和不超过平均预算 4000000 × 60 / 30，也不超过峰值预算
    * 6000000 × 60 / 30；第 4～59 帧的 QP 都等于下限。 */
   Tot = 0u;
   for (I = 0u; I < 60u; I++)
      Tot += Rows[I].Bits;
   CHECK(Tot <= 8000000u);
   CHECK(Tot <= 12000000u);
   {
      uint32_t Low = 1u;

      for (I = 4u; I < 60u; I++) {
         if (Rows[I].Qp != 20u)
            Low = 0u;
      }
      CHECK(Low == 1u);
   }

   /* S4：低延迟的 VBR（峰值 2 Mbit/s、缓冲 100 毫秒），第 30 帧起复杂度乘 6。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.PeakBps = 2000000u;
   C.BufferMs = 100u;
   run_seq(&C, 60u, cplx_scene6, &Seq, Rows, NULL);
   check_seq("S4", Rows, seq_s4_qp, seq_s4_target);
   check_state_end(&EndS4, &Seq);

   /* 性质 4：目标位数不超过单帧上限的 15/16；实际位数超过上限的只有第 30 帧，
    * 且超过上限的 1.5 倍；只有第 31 帧用掉加量 2。 */
   {
      uint32_t Cap = 1u;

      for (I = 0u; I < 60u; I++) {
         if (Rows[I].Target > (200000 - 200000 / 16))
            Cap = 0u;
      }
      CHECK(Cap == 1u);
   }
   {
      uint32_t Over = 0u;
      uint32_t Pen = 0u;

      for (I = 0u; I < 60u; I++) {
         if (Rows[I].Bits > 200000u)
            Over++;
         if (Rows[I].Penalty != ((I == 31u) ? 2 : 0))
            Pen++;
      }
      CHECK(Over == 1u);
      CHECK(Rows[30].Bits > 300000u);
      CHECK(Pen == 0u);
   }

   /* 第 31 帧的 QP 比不加量时高 2：单独运行到第 31 帧开始之前，取状态副本去掉加量
    * 再取决定。 */
   Qp31 = Rows[31].Qp;
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.PeakBps = 2000000u;
   C.BufferMs = 100u;
   run_seq(&C, 31u, cplx_scene6, &Seq, Rows, NULL);
   CHECK(Seq.QpPenalty == 2);
   Copy = Seq;
   Copy.QpPenalty = 0;
   CHECK(venc_rc_frame_start(&Copy, VENC_RC_FRAME_P, &Last, NULL) ==
         VENC_RC_OK);
   CHECK(Last.Qp == 35u);
   CHECK(Qp31 == Last.Qp + 2u);

   /* S5：固定 QP 30：第 0 帧 I 是 28，其余帧都是 30，目标位数为 0，与复杂度无关。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_CQP;
   C.QpInit = 30;
   run_seq(&C, 60u, cplx_vary, &Seq, Rows, NULL);
   check_seq("S5", Rows, seq_s5_qp, seq_s5_target);
   check_state_end(&EndS5, &Seq);
   CHECK(Rows[0].Qp == 28u);
   CHECK(Rows[1].Qp == 30u && Rows[59].Qp == 30u);
   CHECK(Rows[0].Target == 0 && Rows[59].Target == 0);

   /* S6：1 kbit/s 与 64×64 的小图像：目标位数小于 1 位，模型照整数算。 */
   cfg_default(&C);
   C.TargetBps = 1000u;
   C.Width = 64u;
   C.Height = 64u;
   run_seq(&C, 60u, cplx_5, &Seq, Rows, NULL);
   check_seq("S6", Rows, seq_s6_qp, seq_s6_target);
   check_state_end(&EndS6, &Seq);

   /* S7：800 Mbit/s、1 帧/秒、全 I、4096×2304：位数与窗口之和超出 32 位。 */
   cfg_default(&C);
   C.TargetBps = 800000000u;
   C.FpsNum = 1u;
   C.FpsDen = 1u;
   C.GopLen = 1u;
   C.Width = 4096u;
   C.Height = 2304u;
   run_seq(&C, 60u, cplx_5000, &Seq, Rows, NULL);
   check_seq("S7", Rows, seq_s7_qp, seq_s7_target);
   check_state_end(&EndS7, &Seq);

   /* S8：分数帧率 30000/1001、GOP 0（只有第 0 帧是 I 帧）。 */
   cfg_default(&C);
   C.FpsNum = 30000u;
   C.FpsDen = 1001u;
   C.GopLen = 0u;
   run_seq(&C, 60u, cplx_5000, &Seq, Rows, NULL);
   check_seq("S8", Rows, seq_s8_qp, seq_s8_target);

   /* 性质 7：只有第 0 帧结束进 I 帧窗口，每帧位数按 30000/1001 精确换算。 */
   CHECK(Seq.IPos == 1u);
   CHECK(Seq.BitPerFrame == 66733);

   /* S9：GOP 1，全 I 帧。 */
   cfg_default(&C);
   C.GopLen = 1u;
   run_seq(&C, 60u, cplx_5000, &Seq, Rows, NULL);
   check_seq("S9", Rows, seq_s9_qp, seq_s9_target);

   /* 性质 8：全 I 时 I 帧比例截到下限，目标位数每帧都是 66666。 */
   CHECK(Rows[0].Target == 66666 && Rows[59].Target == 66666);
   CHECK(Seq.LastFrameType == VENC_RC_FRAME_I);

   /* S10：QP 的上下限都是 0。 */
   cfg_default(&C);
   C.QpMinI = 0u;
   C.QpMaxI = 0u;
   C.QpMinP = 0u;
   C.QpMaxP = 0u;
   run_seq(&C, 60u, cplx_5000, &Seq, Rows, &Last);
   check_seq("S10", Rows, seq_s10_qp, seq_s10_target);
   check_state_end(&EndS10, &Seq);

   /* 性质 6：QP 全为 0；码率段的 0x0354 只有行内跨度 2，上下限都是 0。 */
   CHECK(venc_rc_hw_params(&Last, 120u, 68u, &Hw, NULL) == VENC_RC_OK);
   CHECK(Hw.RcQp == 0x00020000u);

   /* S11：QP 的上下限都是 51。 */
   cfg_default(&C);
   C.QpMinI = 51u;
   C.QpMaxI = 51u;
   C.QpMinP = 51u;
   C.QpMaxP = 51u;
   run_seq(&C, 60u, cplx_5000, &Seq, Rows, &Last);
   check_seq("S11", Rows, seq_s11_qp, seq_s11_target);

   /* 性质 6：码率段的 0x0354 是 2 << 16 | 51 << 20 | 51 << 26。 */
   CHECK(venc_rc_hw_params(&Last, 120u, 68u, &Hw, NULL) == VENC_RC_OK);
   CHECK(Hw.RcQp == 0xCF320000u);

   /* S12：不受限的 VBR：分配码率是平均码率的 17/16。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_UNCONSTRAINED_VBR;
   C.TargetBps = 4000000u;
   run_seq(&C, 60u, cplx_5000, &Seq, Rows, NULL);
   check_seq("S12", Rows, seq_s12_qp, seq_s12_target);
}

/*
 * 单帧超标重编：核对重编修正量的两个单步函数、开发板实测 d3d12probe 1920×1080 4 Mbit/s
 * 30 帧/秒 GOP 60 下 H.264（首遍 1,467,872 字节、avg_qp 34）与 HEVC（首遍 1,161,145
 * 字节、avg_qp 35）的触发与重算 QP、未超标边界、P 帧场景切换、后续 I 帧、峰值受限 VBR、
 * 低延迟 VBR 超单帧上限、已达 QpMax、固定 QP、各拒绝分支，以及重编后的 60 帧总位数落在
 * 目标 ±10% 窗口内且帧 QP 不触及 51。期望值全部由 venc_rc_ref.py 计算。
 */
static void
test_reencode (void)
{
   static VENC_RC_STATE S1, S2;
   VENC_RC_CFG    C;
   VENC_RC_FRAME  F, Orig;
   VENC_RC_RESULT Res;
   VENC_RC_ERROR  E;
   uint32_t       Need = 99u;
   uint32_t       I;
   uint64_t       TotalBits;

   /* 1：开发板实测 d3d12probe venc_h264_cbr（1920×1080、4 Mbit/s、30/1、GOP 60）：
    * 首遍 1,467,872 字节（11,742,976 位，avg_qp 34），触发重编，帧 QP 24 -> 33。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_CBR;
   C.TargetBps = 4000000u;
   C.GopLen = 60u;
   C.Width = 1920u;
   C.Height = 1080u;
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   S2 = S1;
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 24u, 10u, 51u, 1u, 1159420, 4173912,
               0, 0, 1664, 0);
   CHECK(venc_rc_reenc_ratio_cbr(&S1, F.TargetBits, 1467872ll * 8ll,
                                 VENC_RC_FRAME_I) == 576);
   Res.FrameBits = 1467872ull * 8ull;
   Res.QpSum = 34u * 8160u;
   Res.QpBlocks = 8160u;
   memset(&E, 0xAA, sizeof(E));
   CHECK_ERR(venc_rc_reencode(&S1, &F, &Res, &Need, &E), &E, VENC_RC_OK,
             NULL, 0);
   CHECK(Need == 1u);
   CHECK(memcmp(&S1, &S2, sizeof(S1)) == 0);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 33u, 10u, 51u, 1u, 1159420, 4173912,
               576, 0, 2240, 0);

   /* 紧接第二遍（855,557 字节）与后续 59 个 P 帧（合计 160,495 字节，每帧 2,720 字节），
    * 60 帧加 23 字节参数集总位数在 8,000,000 ±10% 内，且全部帧 QP < 51。 */
   Res.FrameBits = 855557ull * 8ull;
   Res.QpSum = 43u * 8160u;
   CHECK(venc_rc_frame_end(&S1, &F, &Res, NULL) == VENC_RC_OK);
   TotalBits = (23ull + 855557ull) * 8ull;
   for (I = 1u; I < 60u; I++) {
      CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_P, &F, NULL) == VENC_RC_OK);
      CHECK(F.Qp >= 10u && F.Qp < 51u);
      Res.FrameBits = 2720ull * 8ull;
      Res.QpSum = (F.Qp + 6u <= 51u ? F.Qp + 6u : 51u) * 8160u;
      Res.QpBlocks = 8160u;
      CHECK(venc_rc_reencode(&S1, &F, &Res, &Need, NULL) == VENC_RC_OK);
      CHECK(Need == 0u);
      CHECK(venc_rc_frame_end(&S1, &F, &Res, NULL) == VENC_RC_OK);
      TotalBits += Res.FrameBits;
   }
   CHECK(TotalBits >= 7200000ull && TotalBits <= 8800000ull);

   /* 2：开发板实测 d3d12probe venc_hevc_cbr（1920×1080、4 Mbit/s、30/1、GOP 60）：
    * 首遍 1,161,145 字节（9,289,160 位，avg_qp 35），触发重编，帧 QP 24 -> 32。 */
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   CHECK(venc_rc_reenc_ratio_cbr(&S1, F.TargetBits, 1161145ll * 8ll,
                                 VENC_RC_FRAME_I) == 544);
   Res.FrameBits = 1161145ull * 8ull;
   Res.QpSum = 35u * 32400u;
   Res.QpBlocks = 32400u;
   CHECK(venc_rc_reencode(&S1, &F, &Res, &Need, NULL) == VENC_RC_OK);
   CHECK(Need == 1u);
   CHECK_FRAME(&F, VENC_RC_FRAME_I, 0u, 32u, 10u, 51u, 1u, 1159420, 4173912,
               544, 0, 2208, 0);

   /* 3：刚到 I 帧超标阈值 3 * TargetBits / 2 = 1,739,130 位时不触发重编，F 不动。 */
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   Orig = F;
   Res.FrameBits = 1739130u;
   Res.QpSum = 24u * 8160u;
   Res.QpBlocks = 8160u;
   CHECK(venc_rc_reencode(&S1, &F, &Res, &Need, NULL) == VENC_RC_OK);
   CHECK(Need == 0u);
   CHECK(memcmp(&F, &Orig, sizeof(F)) == 0);

   /* 4：P 帧场景切换（超过 3 * TargetBits 且推高瞬时码率）与后续 I 帧超标。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   Res.FrameBits = 579710u;
   Res.QpSum = 31u * 8160u;
   Res.QpBlocks = 8160u;
   CHECK(venc_rc_frame_end(&S1, &F, &Res, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_P, &F, NULL) == VENC_RC_OK);
   CHECK(F.Qp == 33u);
   Res.FrameBits = 1500000u;
   CHECK(venc_rc_reencode(&S1, &F, &Res, &Need, NULL) == VENC_RC_OK);
   CHECK(Need == 1u && F.Qp == 41u && F.Ratio == 571 && F.CurScaleQp == 2683);

   /* 后续 I 帧超标：保留原有的 CurScaleQp 2132，帧 QP 31 -> 37。 */
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   Res.FrameBits = 579710u;
   CHECK(venc_rc_frame_end(&S1, &F, &Res, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_P, &F, NULL) == VENC_RC_OK);
   Res.FrameBits = 57971u;
   CHECK(venc_rc_frame_end(&S1, &F, &Res, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   CHECK(F.Qp == 31u && F.CurScaleQp == 2132);
   Res.FrameBits = 2000000u;
   CHECK(venc_rc_reencode(&S1, &F, &Res, &Need, NULL) == VENC_RC_OK);
   CHECK(Need == 1u && F.Qp == 37u && F.Ratio == 398 && F.CurScaleQp == 2132);

   /* 5：峰值受限 VBR 与低延迟 VBR 超单帧上限 FrameCap。 */
   cfg_default(&C);
   C.Mode = VENC_RC_MODE_PEAK_VBR;
   C.TargetBps = 2000000u;
   C.PeakBps = 3000000u;
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   CHECK(F.Qp == 27u);
   Res.FrameBits = 4000000u;
   CHECK(venc_rc_reenc_ratio_vbr(&S1, F.TargetBits, 4000000) == 403);
   CHECK(venc_rc_reencode(&S1, &F, &Res, &Need, NULL) == VENC_RC_OK);
   CHECK(Need == 1u && F.Qp == 33u && F.Ratio == 403 && F.CurScaleQp == 2259);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_LOW_DELAY_VBR;
   C.TargetBps = 2000000u;
   C.PeakBps = 2000000u;
   C.BufferMs = 100u;
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   CHECK(F.Qp == 42u);
   Res.FrameBits = 300000u;
   CHECK(venc_rc_reenc_ratio_vbr(&S1, F.TargetBits, 300000) == 320);
   CHECK(venc_rc_reencode(&S1, &F, &Res, &Need, NULL) == VENC_RC_OK);
   CHECK(Need == 1u && F.Qp == 47u && F.Ratio == 320 && F.CurScaleQp == 3136);

   /* 6：已达 QpMax（51）或固定 QP 模式均不重编。 */
   cfg_default(&C);
   C.QpInit = 51;
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   Orig = F;
   Res.FrameBits = 5000000u;
   CHECK(venc_rc_reencode(&S1, &F, &Res, &Need, NULL) == VENC_RC_OK);
   CHECK(Need == 0u && memcmp(&F, &Orig, sizeof(F)) == 0);

   cfg_default(&C);
   C.Mode = VENC_RC_MODE_CQP;
   C.QpInit = 26;
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   Res.FrameBits = 15000000u;
   CHECK(venc_rc_reencode(&S1, &F, &Res, &Need, NULL) == VENC_RC_OK);
   CHECK(Need == 0u && F.Qp == 24u);

   /* 7：拒绝分支：空指针、越界序号、帧类型与位数超限均保持 Frame 不变。 */
   cfg_default(&C);
   CHECK(venc_rc_init(&C, &S1, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&S1, VENC_RC_FRAME_I, &F, NULL) == VENC_RC_OK);
   Orig = F;
   Res.FrameBits = 5000000u;
   CHECK_ERR(venc_rc_reencode(NULL, &F, &Res, &Need, &E), &E,
             VENC_RC_REJ_INPUT, "state", 0);
   CHECK_ERR(venc_rc_reencode(&S1, NULL, &Res, &Need, &E), &E,
             VENC_RC_REJ_INPUT, "frame", 0);
   CHECK_ERR(venc_rc_reencode(&S1, &F, NULL, &Need, &E), &E,
             VENC_RC_REJ_INPUT, "result", 0);
   CHECK_ERR(venc_rc_reencode(&S1, &F, &Res, NULL, &E), &E,
             VENC_RC_REJ_INPUT, "reencode", 0);
   F.FrameIndex = 1u;
   CHECK_ERR(venc_rc_reencode(&S1, &F, &Res, &Need, &E), &E,
             VENC_RC_REJ_ORDER, "frame.index", 1u);
   F = Orig;
   F.FrameType = 2u;
   CHECK_ERR(venc_rc_reencode(&S1, &F, &Res, &Need, &E), &E,
             VENC_RC_REJ_TYPE, "frame.type", 2u);
   F = Orig;
   Res.FrameBits = (1ull << 36) + 1u;
   CHECK_ERR(venc_rc_reencode(&S1, &F, &Res, &Need, &E), &E,
             VENC_RC_REJ_BITS, "result.frame_bits", 68719476737ull);
   CHECK(memcmp(&F, &Orig, sizeof(F)) == 0);
}

int
main (void)
{
   test_reason_names();
   test_config();
   test_default_bps();
   test_hw_params();
   test_hw_params_h265();
   test_init();
   test_reinit();
   test_steps();
   test_ratios();
   test_frame_start();
   test_frame_end();
   test_sequences();
   test_reencode();

   if (failures != 0) {
      printf("venc_rc: %d failure(s)\n", failures);
      return 1;
   }
   printf("venc_rc: all passed\n");
   return 0;
}
