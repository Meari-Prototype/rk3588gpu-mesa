/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-RC

/*
 * 编码的码率控制：与编码格式无关的帧级模型，与 VEPU580 宏块级码率段的取值。
 *
 * 帧级模型照厂商库 MPP 的 rc_model_v2.c 写，只取常量、公式与判定次序，代码自写。
 * 五种模式的编号与 Windows 的 codecapi.h 里 eAVEncCommonRateControlMode 相同：
 * CBR、峰值受限 VBR、不受限 VBR、固定 QP（Quality）与低延迟 VBR；GlobalVBR 与
 * GlobalLowDelayVBR 要两遍编码，不支持。全部是整数运算：位数与码率用 64 位，帧级
 * QP 用 1/64 QP 的定点数；除法向零截断，右移只作用在非负数上，所以 x64 与 arm64
 * 上结果逐位相同。
 *
 * 每帧两步。编码之前 venc_rc_frame_start 按状态与本帧类型给出帧 QP、宏块 QP 的
 * 上下限与本帧的目标位数，只读状态；作业完成之后 venc_rc_frame_end 拿本帧的实际
 * 位数与硬件读回的 QP 和推进状态。作业失败要重编同一帧时不调 frame_end，再调一次
 * frame_start 得到相同的决定。venc_rc_hw_params 与 venc_rc_hw_params_h265 把一帧
 * 的决定换成码率段寄存器（0x0350～0x0358、0x1000～0x103C）的取值，前者块是
 * 16×16 宏块（H.264），后者是 64×64 的编码树单元（HEVC）；固定 QP 时与不开码率
 * 控制的写法逐位相同。
 *
 * 状态由调用方保存（约 8.3 KiB），库不分配、不写日志、没有全局可写状态；入参超出
 * 范围时返回原因码，出参给出字段名与取值，由调用方写拒绝原因。
 */

#ifndef VENC_RC_H
#define VENC_RC_H

#include <stdint.h>

/* 码率模式，取值与 eAVEncCommonRateControlMode 逐个相同。5、6 不支持。 */
#define VENC_RC_MODE_CBR                   0u
#define VENC_RC_MODE_PEAK_VBR              1u
#define VENC_RC_MODE_UNCONSTRAINED_VBR     2u
#define VENC_RC_MODE_CQP                   3u   /* Quality：固定 QP */
#define VENC_RC_MODE_LOW_DELAY_VBR         4u
#define VENC_RC_MODE_GLOBAL_VBR            5u
#define VENC_RC_MODE_GLOBAL_LOW_DELAY_VBR  6u

/* 码率模型的帧类型：帧内帧与 P 帧两种。IDR 与非 IDR 的帧内帧都按 VENC_RC_FRAME_I
 * 分配位数（两者的片都是帧内编码），换算见 venc_frame_rc_type。 */
#define VENC_RC_FRAME_I                    0u
#define VENC_RC_FRAME_P                    1u

/*
 * 编码帧类型，H.264 与 HEVC 共用一套取值（venc_h264.h 的 VENC_H264_FRAME_* 与
 * venc_h265.h 的 VENC_H265_FRAME_* 都取这里的值），帧类型的判定只写这一份：
 * - IDR：刷新点，片类型 I，不读参考；H.264 的 nal_unit_type 5，HEVC 的 IDR_W_RADL。
 * - P：参考上一帧，片类型 P。
 * - I：非 IDR 的帧内帧，片类型 I，不读参考；H.264 的 nal_unit_type 1，HEVC 的
 *   CRA_NUT。帧号与 POC 仍然随调用方推进，不复位。
 * 本库不编 B 帧，没有对应的取值。放在本头是因为两种编码的头都包含它。
 */
#define VENC_FRAME_IDR                     0u
#define VENC_FRAME_P                       1u
#define VENC_FRAME_I                       2u

/* 帧类型是否在上表里。 */
static inline uint32_t
venc_frame_type_ok (uint32_t FrameType)
{
   return (FrameType == VENC_FRAME_IDR || FrameType == VENC_FRAME_P ||
           FrameType == VENC_FRAME_I) ? 1u : 0u;
}

/* 帧内帧（IDR 与非 IDR 的 I）：片类型 I，参考读指向本帧，调优段取 I 片的表。 */
static inline uint32_t
venc_frame_is_intra (uint32_t FrameType)
{
   return (FrameType == VENC_FRAME_IDR || FrameType == VENC_FRAME_I) ? 1u : 0u;
}

/* 编码帧类型换成码率模型的帧类型。 */
static inline uint32_t
venc_frame_rc_type (uint32_t FrameType)
{
   return venc_frame_is_intra(FrameType) ? VENC_RC_FRAME_I : VENC_RC_FRAME_P;
}

/* 起始 QP 为自动：首个 I 帧按目标位数查表，CQP 下取 26。 */
#define VENC_RC_QP_AUTO                    (-1)
#define VENC_RC_CQP_DEFAULT_QP             26

/* 配置的取值范围。 */
#define VENC_RC_QP_MAX                     51u
#define VENC_RC_QP_DELTA_IP_MAX            7u
#define VENC_RC_BPS_MIN                    1000u
#define VENC_RC_BPS_MAX                    800000000u
#define VENC_RC_DIM_MAX                    8192u
#define VENC_RC_BUFFER_MS_MAX              60000u
/* 帧率分母的上限：使 GOP 位数的乘积 GopLen × AllocBps × FpsDen 不超过 2^55。 */
#define VENC_RC_FPS_DEN_MAX                65535u

/*
 * 按分辨率与帧率推一个缺省的目标码率（bit/s）：每像素每帧 1/8 位，即
 * 宽 × 高 × 帧率 / 8。系数照厂商库 MPP 的编码工具在未给码率时的取法 [参考:
 * ext-src/rockchip-mpp/utils/mpi_enc_utils.c:2227-2228]；MPP 把帧率截成整数再乘，
 * 这里先乘后除、只截断一次，分数帧率（例如 30000/1001）按精确值换算，与 venc_rc.c
 * 的整数规则一致。
 *
 * 宽、高、帧率有一项为 0 或超出配置的取值范围时推不出，返回 0；其余情况的取值截到
 * VENC_RC_BPS_MIN～VENC_RC_BPS_MAX，所以推出来的值不会被 venc_rc_check_config 按
 * BITRATE 拒收。
 *
 * 写成头里的 inline 而不进 venc_rc.c：Media Foundation 的前端
 * （src/gallium/frontends/mediafoundation）在输出类型没有 MF_MT_AVG_BITRATE 时
 * 调它，而 HMFT 的动态库不链接编码库（src/rockchip/venc），取一个符号会缺外部
 * 符号。公式只有这一份。
 */
static inline uint32_t
venc_rc_default_bps (uint32_t Width, uint32_t Height, uint32_t FpsNum,
                     uint32_t FpsDen)
{
   uint64_t Bps;

   if (Width == 0u || Height == 0u || FpsNum == 0u || FpsDen == 0u ||
       Width > VENC_RC_DIM_MAX || Height > VENC_RC_DIM_MAX ||
       FpsDen > VENC_RC_FPS_DEN_MAX)
      return 0u;

   /* 宽 × 高不超过 2^26，再乘 32 位的帧率分子不超过 2^58，64 位装得下。 */
   Bps = (uint64_t)Width * Height * FpsNum / (8u * (uint64_t)FpsDen);
   if (Bps < VENC_RC_BPS_MIN)
      return VENC_RC_BPS_MIN;
   if (Bps > VENC_RC_BPS_MAX)
      return VENC_RC_BPS_MAX;
   return (uint32_t)Bps;
}

/* 模型的常量（MPP 的取值）：码率按 3 秒统计；I 帧与 P 帧的位数各按最近 2 帧与
 * 5 帧统计；分配按的 GOP 长度不超过 500；I 帧与 P 帧位数比的初值 160/16，全 I 时
 * 16/16；P 帧分配时 I 帧比例的上限 480/16。 */
#define VENC_RC_STATS_TIME                 3u
#define VENC_RC_STAT_MAX                   1024u
#define VENC_RC_I_WINDOW                   2u
#define VENC_RC_P_WINDOW                   5u
#define VENC_RC_GOP_MAX                    500u
#define VENC_RC_IP_RATIO                   160
#define VENC_RC_IP_RATIO_ALL_I             16
#define VENC_RC_MAX_I_PROP                 480

/* 一帧实际位数的上限（2^36 位，8 GiB）：结果超过它按 BITS 拒绝。 */
#define VENC_RC_FRAME_BITS_MAX             (1ull << 36)
/* 码率段按块计数时每行与每列的块数上限。 */
#define VENC_RC_BLOCKS_MAX                 1024u

/* 原因码。 */
#define VENC_RC_OK                         0u
#define VENC_RC_REJ_INPUT                  1u   /* 指针为空，或状态没有初始化 */
#define VENC_RC_REJ_MODE                   2u   /* 模式大于 6 */
#define VENC_RC_REJ_MODE_UNSUPPORTED       3u   /* 模式 5、6：两遍编码 */
#define VENC_RC_REJ_BITRATE                4u   /* 码率不在 1 kbit/s～800 Mbit/s */
#define VENC_RC_REJ_PEAK                   5u   /* 峰值小于码率或大于 800 Mbit/s */
#define VENC_RC_REJ_FPS                    6u   /* 帧率为 0、小于 1 帧/秒、分母超过 65535 或统计窗口超过 1024 帧 */
#define VENC_RC_REJ_QP                     7u   /* QP 超过 51、下限大于上限，或起始 QP 不合法 */
#define VENC_RC_REJ_QP_DELTA               8u   /* I 帧 QP 差大于 7 */
#define VENC_RC_REJ_BUFFER                 9u   /* 低延迟的缓冲时长为 0、超过 60 秒或不到一帧 */
#define VENC_RC_REJ_SIZE                   10u  /* 宽或高为 0 或大于 8192 */
#define VENC_RC_REJ_TYPE                   11u  /* 帧类型不是 I 或 P */
#define VENC_RC_REJ_ORDER                  12u  /* 帧的序号与状态的帧数不符 */
#define VENC_RC_REJ_BITS                   13u  /* 位数为负或超过上限 */
#define VENC_RC_REJ_GEOMETRY               14u  /* 块数为 0 或超过 1024 */
#define VENC_RC_REJ_TOTAL                  15u

/* 拒绝的出参：Code 与返回值相同；Field 是字段名；Value 是该字段的取值（有符号数按
 * 补码转成 64 位无符号数）。 */
typedef struct VENC_RC_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint64_t     Value;
} VENC_RC_ERROR;

/* 调用方的配置。码率以 bit/s 计，帧率是分数 FpsNum / FpsDen。 */
typedef struct VENC_RC_CFG {
   uint32_t     Mode;          /* VENC_RC_MODE_* */
   uint32_t     TargetBps;     /* 平均码率（CBR 的码率、VBR 的平均） */
   uint32_t     PeakBps;       /* 峰值：PEAK_VBR 与 LOW_DELAY_VBR 用，其余不看 */
   uint32_t     FpsNum;        /* 帧率的分子 */
   uint32_t     FpsDen;        /* 帧率的分母，例如 30000/1001 */
   uint32_t     GopLen;        /* 两个 I 帧的间隔：0 只有首帧是 I，1 全是 I */
   int32_t      QpInit;        /* 起始 QP，0～51 或 VENC_RC_QP_AUTO；CQP 下是固定 QP */
   uint32_t     QpMinI;        /* I 帧宏块 QP 的下限 */
   uint32_t     QpMaxI;        /* I 帧宏块 QP 的上限 */
   uint32_t     QpMinP;        /* P 帧宏块 QP 的下限 */
   uint32_t     QpMaxP;        /* P 帧宏块 QP 的上限 */
   uint32_t     QpDeltaIp;     /* I 帧比 P 帧低的 QP，0～7 */
   uint32_t     BufferMs;      /* 低延迟的缓冲时长（毫秒）：LOW_DELAY_VBR 用 */
   uint32_t     Width;         /* 图像宽（像素），按 16×16 块算首帧 QP */
   uint32_t     Height;        /* 图像高（像素） */
} VENC_RC_CFG;

/*
 * 码率控制的状态，由调用方保存，venc_rc_init 写初值。前一组由配置换算、之后
 * 不变；后一组逐帧推进，只由 venc_rc_frame_end 写。位数以位计，码率以 bit/s
 * 计；CurScaleQp 以 1/64 QP 计。三个窗口是环形的，Pos 是下一次要覆盖的（最旧
 * 的）一格，Sum 是窗口里各格之和。
 */
typedef struct VENC_RC_STATE {
   int64_t      AllocBps;      /* 分配用的码率：CBR 是 TargetBps，其余是峰值 */
   int64_t      MeanBps;       /* 平均码率：TargetBps */
   int64_t      PeakBps;       /* 峰值：CBR 是 TargetBps，不受限 VBR 是 TargetBps×17/16 */
   int64_t      GopBits;       /* 一个 GOP 的位数：GopLen × AllocBps × FpsDen / FpsNum */
   int64_t      BitPerFrame;   /* 每帧的位数：AllocBps × FpsDen / FpsNum */
   int64_t      WatlThrd;      /* 水位上限：3 × AllocBps */
   int64_t      WatlBase;      /* 水位基准：3 × AllocBps / 8 */
   int64_t      FrameCap;      /* 低延迟的单帧上限（位）；其余模式 0 */
   uint32_t     Mode;          /* VENC_RC_MODE_*，0～4 */
   uint32_t     GopLen;        /* 分配按的 GOP 长度，2～500；CQP 为 0 */
   uint32_t     StatLen;       /* 码率统计窗口的帧数：FpsNum × 3 / FpsDen；CQP 为 0 */
   uint32_t     Mbs16;         /* 16×16 块数：ceil(Width/16) × ceil(Height/16) */
   int32_t      IpRatio;       /* I 帧与 P 帧位数比的初值（1/16）：160，全 I 时 16 */
   int32_t      QpInit;        /* 起始 QP；CQP 下是固定 QP（自动时已换成 26） */
   int32_t      QpMinI;
   int32_t      QpMaxI;
   int32_t      QpMinP;
   int32_t      QpMaxP;
   int32_t      QpDeltaIp;
   int64_t      WatlCommit;    /* 水位：按实际位数累计、按每帧位数排出 */
   int64_t      StatWatl;      /* 判定用的水位：WatlCommit 截到 [0, WatlThrd − BitPerFrame] */
   int64_t      InsBps;        /* 瞬时码率：码率窗口之和 / 3 */
   int64_t      LastInsBps;    /* 上一帧开始时把目标位数计入窗口后的瞬时码率 */
   int64_t      PreTargetBits; /* 上一帧的目标位数 */
   int64_t      PreRealBits;   /* 上一帧的实际位数 */
   int64_t      ISum;          /* I 帧窗口之和 */
   int64_t      PSum;          /* P 帧窗口之和 */
   int64_t      StatSum;       /* 码率窗口之和 */
   int32_t      CurScaleQp;    /* 定点的帧 QP（1/64 QP） */
   int32_t      PreIQp;        /* 上一个 I 帧之后的 CurScaleQp / 64 */
   int32_t      PrePQp;        /* 上一个 P 帧之后的 CurScaleQp / 64 */
   int32_t      NextIRatio;    /* 下一个 I 帧的附加修正（1/64 QP），0～640 */
   int32_t      QpPenalty;     /* 低延迟：下一帧 QP 的加量，0～3 */
   uint32_t     FirstFrame;    /* 1 = 还没有结束过一帧 */
   uint32_t     LastFrameType; /* 上一帧的类型；初值 VENC_RC_FRAME_P */
   uint32_t     FrameCount;    /* 已结束的帧数，也是下一帧的序号 */
   uint32_t     LastQp;        /* 上一帧的帧 QP */
   uint32_t     MeanQp;        /* 上一帧的平均宏块 QP：QP 和 / 块数 */
   uint32_t     IPos;
   uint32_t     PPos;
   uint32_t     StatPos;
   int64_t      IBits[VENC_RC_I_WINDOW];   /* 最近 2 个 I 帧的位数 */
   int64_t      PBits[VENC_RC_P_WINDOW];   /* 最近 5 个 P 帧的位数 */
   int64_t      StatBits[VENC_RC_STAT_MAX];/* 最近 StatLen 帧的位数 */
} VENC_RC_STATE;

/*
 * 一帧的决定：venc_rc_frame_start 写，交给 venc_rc_hw_params 与 venc_rc_frame_end。
 * 后四项是 frame_end 要提交进状态的中间量，调用方不改。
 */
typedef struct VENC_RC_FRAME {
   int64_t      TargetBits;    /* 本帧的目标位数；CQP 为 0 */
   int64_t      InsBps;        /* 把目标位数计入码率窗口后的瞬时码率 */
   uint32_t     FrameType;     /* VENC_RC_FRAME_I 或 VENC_RC_FRAME_P */
   uint32_t     FrameIndex;    /* 本帧的序号：开始时状态的 FrameCount */
   uint32_t     Qp;            /* 帧 QP，0～51 */
   uint32_t     QpMin;         /* 宏块 QP 的下限 */
   uint32_t     QpMax;         /* 宏块 QP 的上限 */
   uint32_t     RcEnable;      /* 1 = 开宏块级码率控制；0 = CQP */
   int32_t      Ratio;         /* 本帧的 QP 修正量（1/64 QP） */
   int32_t      NextIRatio;    /* I 帧附加修正的新值（1/64 QP） */
   int32_t      CurScaleQp;    /* 本帧之后的定点 QP（1/64 QP） */
   int32_t      Penalty;       /* 本帧用掉的低延迟加量 */
} VENC_RC_FRAME;

/* 一帧的结果：实际位数（含软件写在码流开头的参数集），硬件读回的宏块 QP 之和与
 * 求和的块数（H.264 是 16×16 宏块数，HEVC 是编码尺寸里的 8×8 块数，即
 * CodedW / 8 × CodedH / 8）。 */
typedef struct VENC_RC_RESULT {
   uint64_t     FrameBits;
   uint32_t     QpSum;
   uint32_t     QpBlocks;
} VENC_RC_RESULT;

/* 码率段寄存器的取值。Adj 是 0x1000、0x1004；Bias 是 0x1008～0x1028；
 * RoiQpMin、RoiQpMax 是 0x1030～0x103C 八个区共用的 QP 下限与上限。 */
typedef struct VENC_RC_HW {
   uint32_t     PicQp;         /* 0x0300 的 QP 字段 */
   uint32_t     Rc;            /* 0x0350 */
   uint32_t     RcQp;          /* 0x0354 */
   uint32_t     RcTarget;      /* 0x0358 */
   uint32_t     Adj[2];
   uint32_t     Bias[9];
   uint32_t     RoiQpMin;
   uint32_t     RoiQpMax;
} VENC_RC_HW;

/* 原因码的短名（"OK"、"MODE"、"BITS" 等）；未知码返回 "?"。 */
const char *
venc_rc_reason_name (uint32_t Code);

/* 核对配置，不写状态。返回 VENC_RC_OK 或原因码；Err 可省。 */
uint32_t
venc_rc_check_config (const VENC_RC_CFG *Cfg, VENC_RC_ERROR *Err);

/* 核对配置并写状态的初值。被拒时 State 不动。 */
uint32_t
venc_rc_init (const VENC_RC_CFG *Cfg, VENC_RC_STATE *State,
              VENC_RC_ERROR *Err);

/*
 * 改码率时重建：State 是同一序列上 venc_rc_init 写过的状态。核对配置后按新配置
 * 重写状态，与 venc_rc_init 的结果只差 NextIRatio 一项：它保留重建前的值，与 MPP
 * 改码率时调模型的 init、不清 I 帧附加修正相同。被拒时 State 不动。
 */
uint32_t
venc_rc_reinit (const VENC_RC_CFG *Cfg, VENC_RC_STATE *State,
                VENC_RC_ERROR *Err);

/* 帧开始：按状态与本帧类型写 Out，不改状态。被拒时 Out 全为 0。 */
uint32_t
venc_rc_frame_start (const VENC_RC_STATE *State, uint32_t FrameType,
                     VENC_RC_FRAME *Out, VENC_RC_ERROR *Err);

/* 单帧超标重编判定与 QP 重算：只读 State；当第一遍实际位数触发 MPP 的超标重编条件且
 * 当前帧 QP 低于上限时，就地更新 Frame（Qp、Ratio、CurScaleQp）并将 *OutReencode
 * 置 1；否则 *OutReencode 置 0 且不改动 Frame。被拒时 Frame 不动。 */
uint32_t
venc_rc_reencode (const VENC_RC_STATE *State, VENC_RC_FRAME *Frame,
                  const VENC_RC_RESULT *Result, uint32_t *OutReencode,
                  VENC_RC_ERROR *Err);

/* 帧结束：Frame 是同一状态上 frame_start（或经 venc_rc_reencode 更新后）的出参，
 * Result 是本帧最终一遍的结果。被拒时状态不动。 */
uint32_t
venc_rc_frame_end (VENC_RC_STATE *State, const VENC_RC_FRAME *Frame,
                   const VENC_RC_RESULT *Result, VENC_RC_ERROR *Err);

/* 码率段寄存器的取值（H.264：块是 16×16 宏块，BlocksW、BlocksH 是一行与一列的
 * 宏块数）。被拒时 Hw 全为 0。 */
uint32_t
venc_rc_hw_params (const VENC_RC_FRAME *Frame, uint32_t BlocksW,
                   uint32_t BlocksH, VENC_RC_HW *Hw, VENC_RC_ERROR *Err);

/* 码率段寄存器的取值（HEVC：块是 64×64 的编码树单元，BlocksW、BlocksH 是一行与
 * 一列的 CTU 数）。被拒时 Hw 全为 0。 */
uint32_t
venc_rc_hw_params_h265 (const VENC_RC_FRAME *Frame, uint32_t BlocksW,
                        uint32_t BlocksH, VENC_RC_HW *Hw, VENC_RC_ERROR *Err);

/*
 * 模型的单步，frame_start 依次调用，单独给出供单测逐步核对。State 必须是
 * venc_rc_init 写过的非 CQP 状态，函数不核对。
 */

/* 本帧的目标位数（位）。 */
int64_t
venc_rc_alloc_bits (const VENC_RC_STATE *State, uint32_t FrameType);

/* 上一帧是 I 帧时 I 帧附加修正的新值（1/64 QP）。 */
int32_t
venc_rc_next_i_ratio (const VENC_RC_STATE *State);

/* 首个 I 帧按目标位数与 16×16 块数查表得到的起始 QP。 */
uint32_t
venc_rc_first_qp (int64_t TargetBits, uint32_t Mbs);

/* CBR 与 VBR 的 QP 修正量（1/64 QP）。 */
int32_t
venc_rc_ratio_cbr (const VENC_RC_STATE *State);

int32_t
venc_rc_ratio_vbr (const VENC_RC_STATE *State);

/* 单帧超标重编时 CBR 与 VBR 的 QP 修正量（1/64 QP）。 */
int32_t
venc_rc_reenc_ratio_cbr (const VENC_RC_STATE *State, int64_t TargetBits,
                         int64_t RealBits, uint32_t FrameType);

int32_t
venc_rc_reenc_ratio_vbr (const VENC_RC_STATE *State, int64_t TargetBits,
                         int64_t RealBits);

#endif /* VENC_RC_H */
