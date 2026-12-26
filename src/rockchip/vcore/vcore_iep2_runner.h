/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_iep2_runner.h -- IEP2 去隔行一次运行的编排，D3D11/D3D9 与 D3D12 共用。
 *
 * 一次运行的次序（vcore_iep2_runner_run，固定）：
 *   1. 复用判定：第二场取上一次作业已经写出的另一帧时回 REUSE，不读输入，
 *      四个回调一个都不调；
 *   2. 采纳调用方对三帧的核对结论（frames.inputs_ok）：核对排在复用判定之后，
 *      复用不因为输入核对不过而作废；
 *   3. 上一个已提交作业有用户序号时，按那个用户序号取一次结果（result_read），
 *      以那个作业的会话序号交给会话算下一份真运动矢量表；
 *   4. 取会话自有的两帧输出与三块缓冲的地址（outputs）；
 *   5. 备作业、建 60 条写表并核对状态码与条数；
 *   6. 分配用户序号（next_user_seq）、填提交私有数据；
 *   7. 交给调用方提交（submit），作业交给内核之后记账：已提交作业的会话序号与
 *      用户序号。
 *
 * 失败语义：任何一步退回 bob（BOB）都作废复用状态（vcore_iep2_runner_cancel），
 * 真运动矢量表与作业序号保留；设备丢失（LOST）时不动复用状态。会话的整份重置
 * （vcore_iep2_runner_init）只由调用方在尺寸、源行距变化或画面不连续时做。
 *
 * 用户序号的口径：由回调按 IEP2 上下文分配，上下文内唯一递增；0 表示这个作业
 * 不取结果。内核按（上下文，用户序号）存取结果，结果环从新往旧找第一个同号项，
 * 所以同一个上下文上的多路输入不能重号（D3D11/D3D9 每台设备一份，D3D12 每个
 * 队列一份）。
 *
 * 约束：
 *   - 纯 C，只包含 C 标准头与 IEP2 库的两个公开头，C 与 C++ 都能包含。
 *   - 不分配内存、不访问设备、不写日志、不加锁；平台的事经四个回调接进来，日志
 *     原文与计数在调用方。调用方按会话串行（D3D11/D3D9 在设备锁内，D3D12 在
 *     会话的 run_lock 内）。
 *   - 写表的寄存器与次序见 iep2_wtab.h，会话的判定见 iep2_session.h；理由见
 *     rk3588gpu-win/docs/video/d3d11-video/rga-iep/design.md 的
 *     "VID-D11V-RGA-IEP2EXEC"一节。
 */
// 文档：VID-D11V-RGA
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "iep2_session.h"
#include "iep2_wtab.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 一路 IEP2 输入的编排状态：会话加上一个已提交作业的两个序号。 */
struct vcore_iep2_runner {
   struct iep2_session iep2;     /* 尺寸、两个行距、真运动矢量表、作业序号与复用状态 */
   uint64_t last_submitted_seq;  /* 最近一个已交给内核的作业的会话序号；0 = 没有 */
   uint64_t last_user_seq;       /* 那个作业写进私有数据的用户序号；0 = 不取结果 */
};

enum vcore_iep2_result {
   VCORE_IEP2_DONE = 0,          /* 交了新作业，submit 回调回 DONE */
   VCORE_IEP2_REUSE,             /* 取上一次作业的另一帧输出：不提交，四个回调一个都不调 */
   VCORE_IEP2_BOB,               /* 这一次退回 bob，复用状态已作废 */
   VCORE_IEP2_LOST,              /* submit 回调报设备丢失，复用状态不动 */
};

enum vcore_iep2_stage {          /* BOB / LOST 出在哪一步 */
   VCORE_IEP2_STAGE_NONE = 0,    /* 入参不全（runner、frames、ops 或必需的回调为空） */
   VCORE_IEP2_STAGE_INPUT,       /* 调用方的三帧核对结论为假（原因由调用方写） */
   VCORE_IEP2_STAGE_OUTPUTS,     /* outputs 回调回假（原因由回调写） */
   VCORE_IEP2_STAGE_BUILD,       /* iep2_build 不通过或条数不是 IEP2_WTAB_ENTRIES（原因由调用方按 info 写） */
   VCORE_IEP2_STAGE_SUBMIT,      /* submit 回调回 BOB 或 LOST（原因由回调写） */
};

/* 三帧的 32 位视频地址与本次的判定入参。地址在 inputs_ok 为假时可以是 0：
 * 复用判定照样按它们比，比不上就不复用。 */
struct vcore_iep2_frames {
   uint32_t cur_y, cur_uv, nxt_y, nxt_uv, pre_y, pre_uv;
   uint32_t field_order;         /* IEP2_FIELD_TFF / IEP2_FIELD_BFF */
   uint32_t output_index;        /* 本次的输出帧号（判定层只给 0、1） */
   bool     inputs_ok;           /* 调用方对三帧的核对结论；复用判定排在它之前 */
};

/* 会话自有的两帧输出与三块缓冲（32 位视频地址）。 */
struct vcore_iep2_outputs {
   uint32_t top_y, top_c, bot_y, bot_c;
   uint32_t md, mv, roi;
   uint32_t dst_stride;          /* 0 = 沿用会话的输出行距；非 0 时写进会话 */
};

/*
 * 平台回调。ctx 是调用方的闭包，原样传回。
 *   - outputs：填会话自有的输出与缓冲地址。回假表示取不到（原因由回调写），
 *     本次退回 bob；这时还没备作业，不消耗作业序号。
 *   - result_read：按用户序号非阻塞地取一项结果。取到且有效时回真并填 out；
 *     取不到（没有通道、还没完成、序号不在环里）回假。可为 NULL：按取不到。
 *   - next_user_seq：分配本作业的用户序号（按 IEP2 上下文唯一递增）。只在写表
 *     核对通过之后调，失败的作业不占号。
 *   - submit：提交私有数据并做平台的前后两向等待。*out_submitted 在作业交给
 *     内核之后置真（之后再失败也要置），编排据此记账；回 DONE、BOB 或 LOST，
 *     BOB 与 LOST 的原因由回调写。
 */
struct vcore_iep2_runner_ops {
   bool (*outputs)(void *ctx, struct vcore_iep2_outputs *out);
   bool (*result_read)(void *ctx, uint64_t user_seq, struct iep2_result *out); /* 可为 NULL：按取不到 */
   uint64_t (*next_user_seq)(void *ctx);
   enum vcore_iep2_result (*submit)(void *ctx, const RKG_VID_SUB_ENC_PRIV *priv,
                                    uint64_t user_seq, bool *out_submitted);
};

/* 一次运行的出参：给调用方写日志与计数。 */
struct vcore_iep2_run_info {
   enum vcore_iep2_stage   stage;
   uint32_t                use_dst;   /* step 给的输出帧：0 顶场帧、1 底场帧 */
   enum iep2_build_status  build;     /* STAGE_BUILD 时有效 */
   uint32_t                count;
   uint64_t                seq;       /* 本次作业的会话序号（走到备作业才有） */
   uint64_t                user_seq;  /* 本次作业的用户序号（走到分配才有） */
};

/* 建立（或整份重置）一路编排：会话按尺寸与两个行距初始化，两个 last_* 清零。
 * 调用条件：R 非空。 */
void vcore_iep2_runner_init(struct vcore_iep2_runner *r, uint32_t width, uint32_t height,
                            uint32_t src_stride, uint32_t dst_stride);

/* 编排能不能接这一路输入：尺寸与源行距都不变时回真。R 为空时回假。 */
bool vcore_iep2_runner_matches(const struct vcore_iep2_runner *r, uint32_t width,
                               uint32_t height, uint32_t src_stride);

/* 作废复用状态：下一个输出帧号 0、1 都不复用上一次判定。真运动矢量表、作业
 * 序号与两个 last_* 不动。调用条件：R 非空。 */
void vcore_iep2_runner_cancel(struct vcore_iep2_runner *r);

/* 一次运行，次序与失败语义见文件头。INFO 必须非空（为空时回 BOB、不动会话）；
 * R、F、OPS 或 OPS 的 outputs / next_user_seq / submit 为空时回 BOB
 * （STAGE_NONE），不动会话。 */
enum vcore_iep2_result vcore_iep2_runner_run(struct vcore_iep2_runner *r,
                                             const struct vcore_iep2_frames *f,
                                             const struct vcore_iep2_runner_ops *ops,
                                             void *ctx, struct vcore_iep2_run_info *info);

#ifdef __cplusplus
}
#endif
