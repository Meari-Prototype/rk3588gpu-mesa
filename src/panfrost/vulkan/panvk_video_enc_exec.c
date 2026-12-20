/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-ENC

/*
 * panvk_video_enc_exec.c --
 *     Vulkan 视频编码命令的执行：工作线程按记录的次序解释 ENCODE 与 CONTROL，
 *     ENCODE 一帧按下面的十四步做完（次序即判定次序，前一步不合格时后面的不再做）：
 *
 *       1. 录制时标为不合格的记录（不在编码范围、没有换算函数、换算拒绝、录制时的
 *          七种拒绝）→ 结果 ERROR，不碰会话。换算块缺失（记录没有换算块或块小于
 *          头）是内部不变式被破坏，单独一个原因桶：与"标为不合格"分桶，两者先后出现
 *          时日志各有一行。
 *       2. 取会话锁。会话未初始化（从没执行过 RESET）→ 写一行、结果 ERROR；记录的
 *          编码格式与会话的编码格式不同（录制一侧不核，只注释"规范要求一致"）→
 *          同样 ERROR；这一种格式的执行接点没有装齐（参考核对、写表、结果判定、
 *          参考状态推进缺一个）→ 同样 ERROR；这一帧没有 setup 槽而会话有 DPB 槽
 *          （VUID-08377，录制时已拒，这里是作为最后的处理）或只编帧内的会话没有绑会话内存 →
 *          同样 ERROR。
 *       3. 核绑定：输入图像是编码输入布局、层号在界内、codedOffset 为 0、
 *          codedExtent 不大于图像与会话；重建帧取自 setup 层（没有 setup 槽时取会话
 *          内存），它必须是编码 DPB 图像、编码格式与会话相同，且换成不缩放的一层
 *          重建帧之后放得进图像的层距；参考图像同样，且参考槽里那一帧实际写进去的
 *          尺寸必须与本帧相同（硬件不缩放参考；会话按槽记下每一帧实际写入的尺寸，
 *          见 panvk_video_enc_slot_extent）。setup 槽的 codedExtent 不小于本帧（DPB
 *          图像按 maxCodedExtent 建，允许比本帧大）、不大于图像与会话；一层里的块
 *          偏移按本帧的 codedExtent 重算，编码核按本帧尺寸写，setup 记下的尺寸更小时
 *          会越出这一层。码流缓冲已绑内存、偏移按 8 对齐、范围在缓冲之内。
 *       4. 参考核对（经会话的接点）：不过 → 写原因、ERROR，参考状态不变。
 *       5. 取地址：输入两平面、重建帧的四块、参考帧的四块、码流起点。码流容量取
 *          dstBufferRange，起点加容量越过编码核的地址上限（0xFFE00000，最上 2 MiB
 *          是编码核的保留区）时按越过处截短并写一行。
 *       6. 码率帧开始：DEFAULT 回固定 QP、DISABLED 回 constantQp、CBR 与 VBR 按模型
 *          给出帧 QP 与本帧的决定。
 *       7. 写表（经会话的接点）写进工作线程持有的 RKG_VID_SUB_ENC_PRIV：被拒 → 写
 *          库的短名、字段与取值，rc_skip，ERROR。
 *       8. 取下一个用户序号写进私有数据，提交到影子上下文（16408 字节）；失败 →
 *          rc_skip，ERROR，设备丢失时置队列丢失。
 *       9. CPU 等这一次提交（2 秒，与内核的软件超时同值）；超时仍取一次结果，这一行
 *          同一原因只写第一次。超时不是失败：内核在软件超时收尾时会往结果环补一项，
 *          判定为"完成"时按成功帧结束（那一帧确实编完、位数已经花掉，当成失败帧跳过
 *          会让码率模型的位数与实际不符）。判定为超时、失败一类才 rc_skip。
 *      10. 按用户序号经 0xE0A 取结果并核对出参；取不到或字段不符 → rc_skip，
 *          ERROR。判定为失败 2、且 Status（0x02C）含码流溢出位 bit4（不论别的失败位）
 *          → INSUFFICIENT_BITSTREAM_BUFFER_RANGE，rc_skip：内核把码流溢出按失败上报，
 *          溢出时也不置完成位，这一类到不了第 11 步；本驱动声明了码流范围不够的检测
 *          能力位，规范据此允许应用认定别的负值结局不是码流范围不够造成的，因此只要
 *          溢出过就报这一结局。其余不是"完成"的判定（未定的
 *          0、不含溢出位的 2、超时 3、页错误 4 与表外的取值）→ rc_skip，ERROR，写出
 *          判定值。
 *      11. 结果判定（判定为完成的帧）；OVERFLOW（0x402C 的溢出位）与 LENGTH_MAX →
 *          INSUFFICIENT_BITSTREAM_BUFFER_RANGE，
 *          其余拒绝 → ERROR；两种都 rc_skip。换算块的头要求改写片头（H.264 的 POC
 *          类型 2）时，接着把码流缓冲映射到 CPU、经格式的 rewrite 接点改写；改写后
 *          装不下 → INSUFFICIENT_BITSTREAM_BUFFER_RANGE，其余失败 → ERROR，都 rc_skip。
 *      12. 码率：CBR、VBR 时判超标重编，判定回 1 才回第 7 步（新的用户序号、同一码流
 *          起点与同一重建帧），最多两遍；回 0 与负值都不重编（负值是码率一侧拒绝这个
 *          判定、已写一行，第一遍已经成功，保留第一遍）。最后一遍通过之后调帧结束
 *          一次。
 *      13. 推进参考状态（经会话的接点），记下 setup 槽实际写进去的帧尺寸，把偏移 0、
 *          字节数、覆盖位与状态写进记录的
 *          执行上下文（换算块的头；编码反馈查询从这里取）。
 *      14. 每帧一行详细日志：会话、用户序号、帧类型、字节数、平均 QP、判定。
 *
 *     与 D3D12 一侧（d3d12_video_enc_exec.c 的 enc_exec_submit_and_read、
 *     enc_exec_h264、enc_exec_hevc）同一流程，不同之处：
 *       · 没有输入副本面：Vulkan 的输入图像按视频布局排，编码核直接读应用的内存，
 *         录制时已按布局核过行距与各平面偏移。
 *       · POC 类型 2 的片头改写在 CPU 上直接改应用的码流缓冲：工作线程在第 9 步已
 *         CPU 等完这一帧，第 11 步通过之后把码流缓冲映射到 CPU，经格式的 rewrite
 *         接点改写（D3D12 一侧要经暂存块与伴随段的拷贝，因为它的命令在录制时定下）。
 *       · 没有元数据的暂存与伴随段：反馈三项写进记录的执行上下文，由编码反馈查询
 *         从查询池的存储写出，不经伴随段的拷贝。
 *       · 提交的角色是 SHADOW_ENC：编码队列的计划只有主上下文与影子上下文两个角色，
 *         而编码会话把 node_home 填成了 SHADOW_MAIN，照解码一侧的 session_submit 会
 *         命中"这个角色不在这条队列的计划里"。这里直接调
 *         panvk_video_worker_submit_bytes，角色写死 SHADOW_ENC。
 *
 *     用户序号：本文件的一个进程内单调计数，从 1 起，一帧一个（重编的第二遍另取
 *     一个）。0 表示"不取结果"，0xE0A 不受理序号 0，因此提交之前一定写进私有数据。
 *     内核的结果环每个编码上下文 16 项，每帧提交之后立即取，不会被覆盖。
 *
 *     失败与拒绝一律写一行（对象、绑定名、字段与取值），同一原因首次写完，此后只
 *     计数；成功的一帧另写一行详细日志。程序输出的字符串用英文。
 */

/* 本文件要 panvk_video.h 的会话定义与 panvk_video_queue.h 的队列实现段，在包含任何
 * 头之前打开实现段的开关（与 panvk_video_enc_rc.c 相同）。 */
#define PANVK_VIDEO_DEVICE_IMPL 1

#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/log.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"

#include "vk_device.h"
#include "vk_log.h"
#include "vk_queue.h"
#include "vk_video.h"

#include "kmod/pan_kmod.h"
#include "kmod/pan_wddm_kmod_video.h"

/* 编码库的头只由 panvk_video_enc_*.c 包含。本文件用到帧类型的取值、
 * 码率模型的四个接点的类型，以及写表接点交回的出参的容量核对。 */
#include "venc_h264.h"
#include "venc_h265.h"
#include "venc_rc.h"

#include "panvk_buffer.h"
#include "panvk_device.h"
#include "panvk_device_memory.h"
#include "panvk_image.h"
#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_enc.h"
#include "panvk_video_enc_rules.h"
#include "panvk_video_queue.h"

/* CPU 等这一次提交的上限：与内核的软件超时同值（2 秒）。超时之后仍发一次 0xE0A
 * 取结果：内核超时收尾时会往结果环写一项。 */
#define PANVK_VIDEO_ENC_SUBMIT_WAIT_NS (2000ull * 1000ull * 1000ull)

/* 单帧最多编码遍数：首遍加最多一次超标重编。 */
#define PANVK_VIDEO_ENC_MAX_PASSES 2u

/* 编码核的地址字段上限，不含：最上面 2 MiB 留给以后的 SRAM 行缓冲。编码库与内核的
 * 写表校验都按 RKG_VID_VALID_IOVA_LIMIT = 0xFFE00000 判"值小于上限"（共享头的
 * RkgVidValidVepu580Iova），落在这一段或更高的地址会被写表按 entry.value 拒绝。视频
 * 地址本身是 32 位的，但写进表的地址要受这个上限约束。 */
#define PANVK_VIDEO_ENC_LIMIT 0xFFE00000ull

/* 上限取编码库的常量，防两处漂移：库与内核的写表校验都按 VENC_WTAB_IOVA_LIMIT 判
 * "值小于上限"，执行一侧截短与拒绝的边界必须与它同值（venc_h264.h 带进 venc_wtab.h）。 */
static_assert(PANVK_VIDEO_ENC_LIMIT == (uint64_t)VENC_WTAB_IOVA_LIMIT,
              "PANVK_VIDEO_ENC_LIMIT 必须与编码库的 VENC_WTAB_IOVA_LIMIT 同值");

/* 编码一帧的提交私有数据长度：写表 16400 字节之后是 8 字节用户序号。 */
#define PANVK_VIDEO_ENC_PRIV_BYTES ((uint32_t)RKG_VID_SUB_ENC_PRIV_SIZE)

/* 0xE0A 出参的 Status 是编码核 0x02C 的原值。bit4～bit9 是内核判失败用的错误位
 * （码流溢出、总线写满、写总线错、读总线错、看门狗、链表错），其中 bit4 是码流溢出。
 * 内核把码流溢出按失败（判定 2）上报、不续编，用户态从 Status 区分这一种：判定 2 且
 * 溢出位置起时，这一帧的结局是码流范围不够，别的失败位同时置起也一样（码流缓冲已经
 * 写满，同一帧的总线写满一类位可能随之而来）。位的定义同内核的 video_venc_calc.h
 * （RKG_VID_VENC_ST_OVFL）与 rk3588gpu_wddm.h 的结果结构说明。 */
#define PANVK_VIDEO_ENC_ST_OVERFLOW  0x00000010u

/* 写表接点交回的库出参要装得下：每种库结构都在 PANVK_VIDEO_ENC_PASS_BYTES 之内，
 * 超了先改那个常量。 */
static_assert(sizeof(VENC_H264_LAYOUT) <= PANVK_VIDEO_ENC_PASS_BYTES,
              "PANVK_VIDEO_ENC_PASS_BYTES 装不下 VENC_H264_LAYOUT");
static_assert(sizeof(VENC_H264_PS) <= PANVK_VIDEO_ENC_PASS_BYTES,
              "PANVK_VIDEO_ENC_PASS_BYTES 装不下 VENC_H264_PS");
static_assert(sizeof(VENC_H264_OUT) <= PANVK_VIDEO_ENC_PASS_BYTES,
              "PANVK_VIDEO_ENC_PASS_BYTES 装不下 VENC_H264_OUT");
static_assert(sizeof(VENC_H265_LAYOUT) <= PANVK_VIDEO_ENC_PASS_BYTES,
              "PANVK_VIDEO_ENC_PASS_BYTES 装不下 VENC_H265_LAYOUT");
static_assert(sizeof(VENC_H265_PS) <= PANVK_VIDEO_ENC_PASS_BYTES,
              "PANVK_VIDEO_ENC_PASS_BYTES 装不下 VENC_H265_PS");
static_assert(sizeof(VENC_H265_OUT) <= PANVK_VIDEO_ENC_PASS_BYTES,
              "PANVK_VIDEO_ENC_PASS_BYTES 装不下 VENC_H265_OUT");

/* DPB 槽的写入尺寸表装得下会话声明的槽数：容量在 panvk_video_enc.h 里独立给出，
 * 上界由 rules 一侧的 maxDpbSlots 定。两者漂移时先改头里的常量。 */
static_assert(PANVK_VIDEO_ENC_DPB_SLOTS_MAX >= PANVK_VIDEO_ENC_MAX_DPB_SLOTS,
              "PANVK_VIDEO_ENC_DPB_SLOTS_MAX 必须不小于会话的 maxDpbSlots");

/* ------------------------------------------------------------------ */
/* 原因与计数                                                          */
/* ------------------------------------------------------------------ */

/* 每类拒绝与失败。同类在进程里第一次出现时写全文，此后只计数：应用反复提交同一种
 * 不合格的帧时日志不被重复行占满。 */
enum panvk_video_enc_reason {
   PANVK_VIDEO_ENC_REASON_UNQUALIFIED = 0,
   /* 录制时标为不合格是应用给的东西不合格；换算块缺失是录制自己的不变式被破坏
    * （记录没有换算块或块小于头）。两者分桶：一旦进程里先出现过前者，共用一格会让
    * 后者永远不写行，真正的问题就被藏起来了。 */
   PANVK_VIDEO_ENC_REASON_TRANSLATED_MISSING,
   PANVK_VIDEO_ENC_REASON_CODEC,
   PANVK_VIDEO_ENC_REASON_NO_SESSION,
   PANVK_VIDEO_ENC_REASON_NOT_INITIALIZED,
   PANVK_VIDEO_ENC_REASON_NO_RECON,
   PANVK_VIDEO_ENC_REASON_NO_OPS,
   PANVK_VIDEO_ENC_REASON_SRC,
   PANVK_VIDEO_ENC_REASON_LAYER,
   PANVK_VIDEO_ENC_REASON_CODED_OFFSET,
   PANVK_VIDEO_ENC_REASON_CODED_EXTENT,
   PANVK_VIDEO_ENC_REASON_DPB,
   PANVK_VIDEO_ENC_REASON_DPB_EXTENT,
   PANVK_VIDEO_ENC_REASON_DPB_STRIDE,
   PANVK_VIDEO_ENC_REASON_REF,
   PANVK_VIDEO_ENC_REASON_REF_EXTENT,
   PANVK_VIDEO_ENC_REASON_REF_STATE,
   PANVK_VIDEO_ENC_REASON_BITSTREAM,
   PANVK_VIDEO_ENC_REASON_BITSTREAM_ALIGN,
   PANVK_VIDEO_ENC_REASON_BITSTREAM_RANGE,
   PANVK_VIDEO_ENC_REASON_BITSTREAM_TRUNCATED,
   PANVK_VIDEO_ENC_REASON_ADDRESS,
   PANVK_VIDEO_ENC_REASON_RC_START,
   PANVK_VIDEO_ENC_REASON_BUILD,
   PANVK_VIDEO_ENC_REASON_SUBMIT,
   PANVK_VIDEO_ENC_REASON_WAIT,
   PANVK_VIDEO_ENC_REASON_WAIT_TIMEOUT,
   PANVK_VIDEO_ENC_REASON_RESULT,
   PANVK_VIDEO_ENC_REASON_VERDICT_NONE,
   PANVK_VIDEO_ENC_REASON_VERDICT_FAILED,
   PANVK_VIDEO_ENC_REASON_VERDICT_OVERFLOW,
   PANVK_VIDEO_ENC_REASON_VERDICT_UNDEFINED,
   PANVK_VIDEO_ENC_REASON_FINISH,
   PANVK_VIDEO_ENC_REASON_REWRITE,
   PANVK_VIDEO_ENC_REASON_COUNT,
};

static uint32_t enc_reason_count[PANVK_VIDEO_ENC_REASON_COUNT];

static bool
enc_reason_first(enum panvk_video_enc_reason reason)
{
   return p_atomic_inc_return(&enc_reason_count[reason]) == 1;
}

/* 这一帧被拒（参数或绑定不合格，不提交）的一行：对象、编码格式、绑定名、字段、
 * 取值、帧号，detail 说明为什么。 */
static void
enc_refuse(enum panvk_video_enc_reason reason,
           const struct panvk_video_cmd_encode *encode,
           const struct panvk_video_session *session, uint32_t frame,
           const char *binding, const char *field, uint64_t value,
           const char *detail)
{
   if (!enc_reason_first(reason))
      return;
   mesa_logw("panvk: vkCmdEncodeVideoKHR frame refused (object=encode record %p "
             "session=%p codec=%u binding=%s field=%s value=%" PRIu64
             " frame=%u; %s)",
             (const void *)encode, (const void *)session,
             (unsigned)(encode != NULL ? encode->codec : 0u),
             binding != NULL ? binding : "none", field, value, frame, detail);
}

/* 这一帧执行失败的一行（同样是每类原因第一次全文）。 */
static void
enc_fail(enum panvk_video_enc_reason reason,
         const struct panvk_video_cmd_encode *encode,
         const struct panvk_video_session *session, uint32_t frame,
         const char *binding, const char *field, uint64_t value,
         const char *detail)
{
   if (!enc_reason_first(reason))
      return;
   mesa_loge("panvk: vkCmdEncodeVideoKHR frame failed (object=encode record %p "
             "session=%p codec=%u binding=%s field=%s value=%" PRIu64
             " frame=%u; %s)",
             (const void *)encode, (const void *)session,
             (unsigned)(encode != NULL ? encode->codec : 0u),
             binding != NULL ? binding : "none", field, value, frame, detail);
}

/* 帧号：记录里没有帧号字段（录制时不计），执行一侧按提交的次序取一个进程内单调的
 * 序号。它只用于日志与限频。 */
static uint32_t enc_frame_seq;

static uint32_t
enc_next_frame(void)
{
   return p_atomic_inc_return(&enc_frame_seq);
}

/* 用户序号：每帧、每遍取一个，从 1 起（见文件头）。取 64 位：32 位绕回 0 之后内核
 * 按"不取结果"处理（0xE0A 不受理序号 0），60 fps 下 32 位约 2.3 年就会绕回。 */
static uint64_t enc_user_seq;

static uint64_t
enc_next_user_seq(void)
{
   /* p_atomic_inc_return 只保证 32 位；p_atomic_add_return 按操作数宽度走 64 位
    * （GCC 是 __atomic_add_fetch，Windows 是 _interlockedadd64）。 */
   return p_atomic_add_return(&enc_user_seq, 1u);
}

/* ------------------------------------------------------------------ */
/* 只供单测的换法                                                      */
/* ------------------------------------------------------------------ */

/* 0xE0A 的取结果换成假入口（NULL 恢复 kmod 的一层）。声明由单测自己写：本模块的公共
 * 头不带内核契约头，写不进这个签名。生产代码不调用。 */
typedef int (*panvk_video_enc_result_fn)(struct pan_kmod_dev *dev,
                                         uint64_t hcontext, uint64_t seq,
                                         rkgpu_video_enc_result *out,
                                         int32_t *out_nt);

static panvk_video_enc_result_fn enc_result_hook;

void
panvk_video_enc_exec_test_result(panvk_video_enc_result_fn fn)
{
   enc_result_hook = fn;
}

/* 用户序号计数回到 0（下一个取到 1）。用例要核"1、2、3"时先调它。生产代码不调用。 */
void
panvk_video_enc_exec_test_reset_seq(void)
{
   p_atomic_set(&enc_user_seq, 0u);
}

/* 单帧超标重编的判定换成假入口（NULL 恢复码率模块的入口）。用例要核"判定被拒时保留
 * 第一遍"时用它让判定回 -EINVAL。生产代码不调用。 */
typedef int (*panvk_video_enc_reencode_fn)(struct panvk_video_session *session,
                                           const struct VENC_RC_RESULT *result,
                                           uint32_t *qp);

static panvk_video_enc_reencode_fn enc_reencode_hook;

void
panvk_video_enc_exec_test_reencode(panvk_video_enc_reencode_fn fn)
{
   enc_reencode_hook = fn;
}

/* 重编判定：换过就用假的，否则调码率模块。 */
static int
enc_reencode(struct panvk_video_session *session,
             const struct VENC_RC_RESULT *result, uint32_t *qp)
{
   if (enc_reencode_hook != NULL)
      return enc_reencode_hook(session, result, qp);
   return panvk_video_enc_rc_reencode(session, result, qp);
}

/* 原因计数清零（每个用例从头验"同一原因只写第一次"）。生产代码不调用。 */
void
panvk_video_enc_exec_test_reset_reasons(void)
{
   memset(enc_reason_count, 0, sizeof(enc_reason_count));
}

/* ------------------------------------------------------------------ */
/* 换算块                                                              */
/* ------------------------------------------------------------------ */

void *
panvk_video_enc_translate_alloc(struct panvk_video_cmd_buffer *cmd,
                                uint32_t bytes,
                                struct panvk_video_cmd_translated *out)
{
   const uint32_t total =
      (uint32_t)sizeof(struct panvk_video_enc_exec_head) + bytes;
   uint8_t *block;

   if (out == NULL)
      return NULL;
   out->data = NULL;
   out->size = 0;
   if (cmd == NULL)
      return NULL;

   block = panvk_video_cmd_alloc(cmd, total);
   if (block == NULL)
      return NULL;

   /* 整块从头清零：头的一半由换算填，其余（状态与反馈）由执行填。状态先写成 ERROR：
    * 没有执行过的记录（例如这一段没有运行）按 ERROR 回答，与解码一侧"没有结局就是
    * ERROR"同一口径；COMPLETE 的取值是 0，不能靠清零得到。 */
   memset(block, 0, total);
   ((struct panvk_video_enc_exec_head *)(void *)block)->status =
      (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR;
   out->data = block;
   out->size = total;

   return block + sizeof(struct panvk_video_enc_exec_head);
}

struct panvk_video_enc_exec_head *
panvk_video_enc_translate_head(const struct panvk_video_cmd_translated *translated)
{
   if (translated == NULL || translated->data == NULL ||
       translated->size < (uint32_t)sizeof(struct panvk_video_enc_exec_head))
      return NULL;
   return (struct panvk_video_enc_exec_head *)translated->data;
}

/* 记录的执行上下文（换算块的头）：写状态与反馈三项。head 为 NULL（记录没有换算块
 * 或块太小）时什么都不做。offset 恒为 0；失败的一帧字节数与覆盖位
 * 都写 0。 */
static void
enc_note(struct panvk_video_enc_exec_head *head, int32_t status, uint32_t bytes,
         uint32_t override_bits)
{
   if (head == NULL)
      return;
   head->status = status;
   head->feedback_offset = 0u;
   head->feedback_bytes =
      status == (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR ? bytes : 0u;
   head->override_bits =
      status == (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR ? override_bits : 0u;
}

int32_t
panvk_video_encode_status(const struct panvk_video_cmd_encode *encode)
{
   const struct panvk_video_enc_exec_head *head;

   if (encode == NULL || encode->unqualified)
      return (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR;
   head = panvk_video_enc_translate_head(&encode->translated);
   if (head == NULL)
      return (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR;
   return head->status;
}

bool
panvk_video_encode_feedback(const struct panvk_video_cmd_encode *encode,
                            struct panvk_video_enc_exec_head *out)
{
   const struct panvk_video_enc_exec_head *head;

   if (out == NULL)
      return false;
   memset(out, 0, sizeof(*out));
   if (encode == NULL || encode->unqualified)
      return false;
   head = panvk_video_enc_translate_head(&encode->translated);
   if (head == NULL)
      return false;
   *out = *head;
   return true;
}

/* ------------------------------------------------------------------ */
/* 图像的绑定与地址                                                    */
/* ------------------------------------------------------------------ */

/* 一张图像绑定（VkVideoPictureResourceInfoKHR 取下来的字段）解析出来的图像与层。 */
struct enc_picture {
   struct panvk_image *image;
   uint32_t layer;
};

/* 视图上绑的图像与层号：图像视图为空、绑定的不是图像、层号越过图像、codedOffset 不
 * 是 0 时写一行并回 false。instance 是这一类原因的位（输入图像与 DPB 用不同的位）。 */
static bool
enc_picture_decode(enum panvk_video_enc_reason instance,
                   const struct panvk_video_cmd_encode *encode,
                   const struct panvk_video_session *session, uint32_t frame,
                   const struct panvk_video_cmd_picture *pic,
                   const char *binding, uint32_t *out_plane_count,
                   struct enc_picture *out)
{
   struct vk_image_view *view;
   struct panvk_image *image;
   uint32_t layer;
   char why[256];

   if (pic->image_view == VK_NULL_HANDLE) {
      enc_refuse(instance, encode, session, frame, binding, "imageViewBinding",
                 0,
                 "the picture resource has no image view; the frame is not "
                 "submitted");
      return false;
   }
   /* 图像视图对象以 struct vk_image_view 为首成员（panvk_image_view.h 是每架构的
    * 头，本文件不包含它）：这里只要视图上绑的那张图像。 */
   view = vk_image_view_from_handle(pic->image_view);
   if (view == NULL || view->image == NULL) {
      enc_refuse(instance, encode, session, frame, binding, "imageViewBinding",
                 (uint64_t)(uintptr_t)pic->image_view,
                 "the image view of the picture resource is not a live image "
                 "view; the frame is not submitted");
      return false;
   }
   image = container_of(view->image, struct panvk_image, vk);

   if (!panvk_video_cmd_picture_layer(pic, view->base_array_layer,
                                      view->layer_count, image->vk.array_layers,
                                      &layer, why, sizeof(why))) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_LAYER, encode, session, frame, binding,
                 "baseArrayLayer", (uint64_t)pic->base_array_layer, why);
      return false;
   }
   /* 编码核从平面的起点按行距读，没有可以加在行内、行间的起点偏移：codedOffset 只有
    * 0 能照办。录制一侧允许非 0 的 codedOffset（只要按 codedExtentAlignment 对齐），
    * 用的是规范对参数的约束；执行一侧在这里拒绝，因为编码核读的是平面起点。这条限制
    * 写进编码模块的文档。 */
   if (pic->coded_offset.x != 0 || pic->coded_offset.y != 0) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_CODED_OFFSET, encode, session, frame,
                 binding, "codedOffset",
                 (uint64_t)(uint32_t)pic->coded_offset.x * 0x10000u +
                    (uint64_t)(uint32_t)pic->coded_offset.y,
                 "the encoder unit reads the picture from the start of its "
                 "planes, so codedOffset must be 0; the frame is not submitted");
      return false;
   }

   if (out_plane_count != NULL)
      *out_plane_count = image->plane_count;
   out->image = image;
   out->layer = layer;
   return true;
}

/* 编码尺寸不大于图像本身与会话的 maxCodedExtent（resolved 是已解析的那张图像）。 */
static bool
enc_extent_check(enum panvk_video_enc_reason instance,
                 const struct panvk_video_cmd_encode *encode,
                 const struct panvk_video_session *session, uint32_t frame,
                 const struct panvk_video_cmd_picture *pic,
                 const struct enc_picture *resolved, const char *binding)
{
   if (pic->coded_extent.width == 0 || pic->coded_extent.height == 0 ||
       pic->coded_extent.width > session->vk.max_coded.width ||
       pic->coded_extent.height > session->vk.max_coded.height ||
       pic->coded_extent.width > resolved->image->vk.extent.width ||
       pic->coded_extent.height > resolved->image->vk.extent.height) {
      enc_refuse(instance, encode, session, frame, binding, "codedExtent",
                 (uint64_t)pic->coded_extent.width * 0x10000u +
                    pic->coded_extent.height,
                 "codedExtent must be non-zero and no larger than the session's "
                 "maxCodedExtent and the image; the frame is not submitted");
      return false;
   }
   return true;
}

/* 输入图像（编码输入布局，VIDEO_ENCODE_SRC 的那一份）。 */
static bool
enc_src_check(const struct panvk_video_cmd_encode *encode,
              const struct panvk_video_session *session, uint32_t frame,
              struct enc_picture *out)
{
   uint32_t plane_count = 0;

   if (!enc_picture_decode(PANVK_VIDEO_ENC_REASON_SRC, encode, session, frame,
                           &encode->src, "src", &plane_count, out))
      return false;
   if (!out->image->video.valid ||
       (out->image->vk.usage & VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR) == 0u) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_SRC, encode, session, frame, "src",
                 "image.usage", (uint64_t)out->image->vk.usage,
                 "the input image was not created with VIDEO_ENCODE_SRC usage, "
                 "so it has no video input layout; the frame is not submitted");
      return false;
   }
   if (plane_count < 2u) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_SRC, encode, session, frame, "src",
                 "image.planeCount", (uint64_t)plane_count,
                 "the input format takes two planes; the frame is not "
                 "submitted");
      return false;
   }
   if (!enc_extent_check(PANVK_VIDEO_ENC_REASON_SRC, encode, session, frame,
                         &encode->src, out, "src"))
      return false;
   if (out->image->video.row_pitch_B == 0u ||
       out->image->video.row_pitch_B > 0xFFFFFFFFull) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_SRC, encode, session, frame, "src",
                 "image.rowPitch", out->image->video.row_pitch_B,
                 "the input image's row pitch does not fit the encoder unit; "
                 "the frame is not submitted");
      return false;
   }
   return true;
}

/* 一张编码 DPB 图像的一层（setup 或参考）：布局是编码 DPB 的那一份、编码格式与会话
 * 相同、按本帧编码尺寸算出的重建帧合计不大于层距。成功的 reconst 是本帧重建帧的
 * 四块偏移。宽高是本帧的编码尺寸（换算块头的 enc_width/enc_height，编码核按它写这一
 * 层）；H.265 的编码尺寸至多是 codedExtent 取到 64 的整数倍，重建帧按 64×64 的 CTU
 * 计块，与按 codedExtent 算的块数相同，建图像时的层距因此装得下。 */
static bool
enc_dpb_check(const struct panvk_video_cmd_encode *encode,
              const struct panvk_video_session *session, uint32_t frame,
              const struct panvk_video_cmd_picture *pic, const char *binding,
              uint32_t codec, uint32_t width, uint32_t height,
              struct enc_picture *out,
              struct panvk_video_enc_recon_layout *recon)
{
   VkResult result;

   if (!enc_picture_decode(PANVK_VIDEO_ENC_REASON_DPB, encode, session, frame,
                           pic, binding, NULL, out))
      return false;
   if (!out->image->video_enc.valid ||
       (out->image->vk.usage & VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR) == 0u) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_DPB, encode, session, frame, binding,
                 "image.usage", (uint64_t)out->image->vk.usage,
                 "the picture of this slot is not an encode DPB image; the "
                 "frame is not submitted");
      return false;
   }
   if (out->image->video_enc.codec != codec) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_DPB, encode, session, frame, binding,
                 "image.codec", out->image->video_enc.codec,
                 "the encode DPB image was created for another codec than the "
                 "session's; the frame is not submitted");
      return false;
   }
   if (!enc_extent_check(PANVK_VIDEO_ENC_REASON_DPB, encode, session, frame, pic,
                         out, binding))
      return false;

   /* 层距按建图像时的 extent 算，本帧的 codedExtent 可以更小；按本帧重算一份，合计
    * 不大于层距时才放得进这一层。
    * 编码核按本帧的 codedExtent 写这一层，块地址因此必须按本帧算，不能按图像或这一
    * 槽记下的尺寸算。 */
   result = panvk_video_enc_recon_layout(codec, width, height, recon);
   if (result != VK_SUCCESS) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_DPB, encode, session, frame, binding,
                 "codedExtent", (uint64_t)width * 0x10000u + height,
                 "the encoder library does not take this coded extent; the "
                 "frame is not submitted");
      return false;
   }
   if (recon->total_B > out->image->video_enc.layer_stride_B) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_DPB_STRIDE, encode, session, frame,
                 binding, "image.layerStride",
                 out->image->video_enc.layer_stride_B,
                 "one reconstructed picture of this frame's coded extent does "
                 "not fit the image's layer stride; the frame is not submitted");
      return false;
   }
   return true;
}

/* 记下一个 DPB 槽实际写进去的帧尺寸（编码一帧完成时按 setup 槽的槽号写）。没有
 * setup 槽（只编帧内的会话）、槽号越界时什么都不记。槽表容量由
 * PANVK_VIDEO_ENC_DPB_SLOTS_MAX 封顶（会话的槽数不超过它，见文件头的编译期核对）。 */
static void
enc_dpb_note_written(struct panvk_video_enc_session *enc,
                     const struct panvk_video_cmd_encode *encode,
                     const struct panvk_video_enc_exec_head *head)
{
   const int32_t slot = encode->setup.slot.slot_index;

   if (!encode->has_setup || !encode->setup.slot.has_picture || slot < 0 ||
       (uint32_t)slot >= enc->dpb_slots ||
       (uint32_t)slot >= PANVK_VIDEO_ENC_DPB_SLOTS_MAX)
      return;

   enc->slot_written[slot] = (struct panvk_video_enc_slot_extent){
      .width = head->coded_width,
      .height = head->coded_height,
      .valid = true,
   };
}

/* 这一槽最近一次实际写进去的帧尺寸；本次 RESET 之后还没写过时回 false。 */
static bool
enc_dpb_written_extent(const struct panvk_video_enc_session *enc, int32_t slot,
                       uint32_t *width, uint32_t *height)
{
   if (slot < 0 || (uint32_t)slot >= enc->dpb_slots ||
       (uint32_t)slot >= PANVK_VIDEO_ENC_DPB_SLOTS_MAX ||
       !enc->slot_written[slot].valid)
      return false;

   *width = enc->slot_written[slot].width;
   *height = enc->slot_written[slot].height;
   return true;
}

/* 一张图像第一个平面的层起点：内存的映射 + 绑定偏移 + 层号 × 层距。 */
static bool
enc_layer_address(enum panvk_video_enc_reason instance,
                  const struct panvk_video_cmd_encode *encode,
                  const struct panvk_video_session *session, uint32_t frame,
                  const struct enc_picture *pic, uint32_t plane,
                  const char *binding, uint64_t layer_stride, uint64_t *out)
{
   const struct panvk_image_plane *image_plane = &pic->image->planes[plane];
   /* 层距字段名叫什么取决于绑定：输入图像的层距是 vkImage 的 arrayStride（编码输入
    * 的平面层距），DPB 图像的层距是这副布局记下的 layer_stride_B（见 enc_dpb_check
    * 的 "image.layerStride"）。按绑定给出日志字段名，指向应用真正漏掉的那一个。 */
   const char *stride_field = strcmp(binding, "src") == 0 ? "image.arrayStride"
                                                          : "image.layerStride";
   uint64_t base;
   uint64_t address;

   /* 解码一侧的同一道守卫（panvk_video_decode.c）：层号在 0 之外而层距为 0 时，
    * 层地址会叠到平面起点上，绑定画出来的层其实没有独立的空间。 */
   if (pic->layer != 0u && layer_stride == 0u) {
      enc_refuse(instance, encode, session, frame, binding, stride_field, 0,
                 "the image has no layer stride but a layer above 0 is bound; the "
                 "frame is not submitted");
      return false;
   }
   if (image_plane->mem == NULL) {
      enc_fail(PANVK_VIDEO_ENC_REASON_ADDRESS, encode, session, frame, binding,
               "image.memory", (uint64_t)plane,
               "the image plane has no memory bound; the frame is not "
               "submitted");
      return false;
   }
   base = panvk_video_memory_map32(session->device, image_plane->mem,
                                   image_plane->mem_offset);
   if (base == 0u) {
      enc_fail(PANVK_VIDEO_ENC_REASON_ADDRESS, encode, session, frame, binding,
               "image.memory32", (uint64_t)plane,
               "the image plane has no 32-bit video address below 4 GiB (the "
               "mapping wrote its own reason); the frame is not submitted");
      return false;
   }
   address = base + (uint64_t)pic->layer * layer_stride;
   if (address >= PANVK_VIDEO_ENC_LIMIT) {
      enc_fail(instance, encode, session, frame, binding, "image.layer",
               (uint64_t)pic->layer,
               "the layer address of the image reaches past 0xFFE00000 (the "
               "encoder's address limit); the frame is not submitted");
      return false;
   }
   *out = address;
   return true;
}

/* 一张编码 DPB 图像一层的四块地址：层起点加四块的偏移。四块都按同一个层起点算，
 * 因此它们一定落在这一层里（第 3 步已核合计不大于层距）。 */
static bool
enc_recon_address(const struct panvk_video_cmd_encode *encode,
                  const struct panvk_video_session *session, uint32_t frame,
                  const struct enc_picture *pic, const char *binding,
                  const struct panvk_video_enc_recon_layout *recon,
                  uint32_t out[4])
{
   uint64_t layer_base = 0;
   const uint64_t offsets[4] = {
      recon->fbc_header_offset_B,
      recon->fbc_body_offset_B,
      recon->thumbnail_offset_B,
      recon->colocated_mv_offset_B,
   };
   uint32_t i;

   if (!enc_layer_address(PANVK_VIDEO_ENC_REASON_ADDRESS, encode, session, frame,
                          pic, 0u, binding,
                          pic->image->video_enc.layer_stride_B, &layer_base))
      return false;

   for (i = 0; i < 4u; i++) {
      const uint64_t address = layer_base + offsets[i];

      if (address >= PANVK_VIDEO_ENC_LIMIT) {
         enc_fail(PANVK_VIDEO_ENC_REASON_ADDRESS, encode, session, frame,
                  binding, "recon.block", address,
                  "a block of the reconstructed picture reaches past 0xFFE00000 "
                  "(the encoder's address limit); the frame is not submitted");
         return false;
      }
      out[i] = (uint32_t)address;
   }
   return true;
}

/* ------------------------------------------------------------------ */
/* 只编帧内时的会话内存                                                */
/* ------------------------------------------------------------------ */

/* 会话内存的四块地址：一份按会话 maxCodedExtent 的重建帧，起点 = 内存的映射 + 绑定
 * 偏移。容量在建会话时按同一 extent 报过，因此四块都在绑定的字节数之内。
 *
 * 内存是否绑上在第 2 步已判过；这里再判一遍是作为最后的处理（同一原因只写第一次，重复的一行
 * 不会出现在日志里）。 */
static bool
enc_intra_address(const struct panvk_video_cmd_encode *encode,
                  const struct panvk_video_session *session, uint32_t frame,
                  const struct panvk_video_enc_recon_layout *recon,
                  uint32_t out[4])
{
   VkDeviceMemory memory = VK_NULL_HANDLE;
   uint64_t offset = 0;
   uint64_t size = 0;
   struct panvk_device_memory *mem;
   uint64_t base;
   const uint64_t offsets[4] = {
      recon->fbc_header_offset_B,
      recon->fbc_body_offset_B,
      recon->thumbnail_offset_B,
      recon->colocated_mv_offset_B,
   };
   uint32_t i;

   if (!panvk_video_enc_session_intra_memory(session, &memory, &offset, &size)) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_NO_RECON, encode, session, frame, "none",
                 "sessionMemory", 0,
                 "the frame names no setup reference slot and the session's "
                 "session memory is not bound, so this frame has nowhere to "
                 "write its reconstructed picture; the frame is not submitted");
      return false;
   }
   if (recon->total_B > size) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_NO_RECON, encode, session, frame, "none",
                 "sessionMemory", size,
                 "the bound session memory is smaller than one reconstructed "
                 "picture of the session's maxCodedExtent; the frame is not "
                 "submitted");
      return false;
   }
   mem = panvk_device_memory_from_handle(memory);
   base = panvk_video_memory_map32(session->device, mem, offset);
   if (base == 0u) {
      enc_fail(PANVK_VIDEO_ENC_REASON_ADDRESS, encode, session, frame, "none",
               "sessionMemory32", offset,
               "the session memory has no 32-bit video address below 4 GiB (the "
               "mapping wrote its own reason); the frame is not submitted");
      return false;
   }
   for (i = 0; i < 4u; i++) {
      const uint64_t address = base + offsets[i];

      if (address >= PANVK_VIDEO_ENC_LIMIT) {
         enc_fail(PANVK_VIDEO_ENC_REASON_ADDRESS, encode, session, frame, "none",
                  "sessionMemory.block", address,
                  "a block of the reconstructed picture in the session memory "
                  "reaches past 0xFFE00000 (the encoder's address limit); the "
                  "frame is not submitted");
         return false;
      }
      out[i] = (uint32_t)address;
   }
   return true;
}

/* ------------------------------------------------------------------ */
/* 码流缓冲                                                            */
/* ------------------------------------------------------------------ */

/* 码流起点与容量：内存的映射 + 绑定偏移 + dstBufferOffset；容量取 dstBufferRange，
 * 起点加容量越过编码核的地址上限（0xFFE00000）时按越过处截短并写一行。
 *
 * dstBufferRange 为 0 时按"从 dstBufferOffset 到缓冲末尾"算，与 VK_WHOLE_SIZE 同一路。
 * 规范对这一项只有两条约束（不大于 size - dstBufferOffset、是 minBitstreamBufferSize
 * Alignment 的倍数），0 本身合法；CTS 的唯一构造点把这一项写死成 0（vktVideoTestUtils.cpp
 * 的 getVideoEncodeInfo，函数签名里根本不收 range），上游 radv 也只把它当"应用允许写的
 * 最大码流字节数"转给叠加层、不做拒绝（radv_video_enc.c 的 RADEON_ENC_CS(dstBufferRange)）。
 * 拒它等于把"应用不限量"读成"应用允许写 0 字节"，那时一帧都编不出。 */
static bool
enc_bitstream_address(const struct panvk_video_cmd_encode *encode,
                      const struct panvk_video_session *session, uint32_t frame,
                      uint32_t *out_start, uint32_t *out_cap)
{
   struct panvk_buffer *buffer;
   const VkDeviceSize offset = encode->dst_offset;
   VkDeviceSize range = encode->dst_range;
   uint64_t base;
   uint64_t bytes;

   *out_start = 0;
   *out_cap = 0;

   if (encode->dst_buffer == VK_NULL_HANDLE) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_BITSTREAM, encode, session, frame,
                 "dstBuffer", "dstBuffer", 0,
                 "the frame names no bitstream buffer; the frame is not "
                 "submitted");
      return false;
   }
   buffer = panvk_buffer_from_handle(encode->dst_buffer);
   if (buffer == NULL || buffer->mem == NULL) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_BITSTREAM, encode, session, frame,
                 "dstBuffer", "dstBuffer.memory",
                 (uint64_t)(uintptr_t)encode->dst_buffer,
                 "the bitstream buffer is not bound to memory, so it has no "
                 "32-bit video address; the frame is not submitted");
      return false;
   }
   /* 码流写指针只用地址的 bit 30:3（minBitstreamBufferOffsetAlignment 报 8）。 */
   if ((offset & 7u) != 0u) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_BITSTREAM_ALIGN, encode, session, frame,
                 "dstBuffer", "dstBufferOffset", (uint64_t)offset,
                 "dstBufferOffset must be a multiple of 8; the frame is not "
                 "submitted");
      return false;
   }
   if (offset > buffer->vk.size) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_BITSTREAM_RANGE, encode, session, frame,
                 "dstBuffer", "dstBufferOffset", (uint64_t)offset,
                 "dstBufferOffset is past the end of the bitstream buffer; the "
                 "frame is not submitted");
      return false;
   }
   if (range == VK_WHOLE_SIZE || range == 0u)
      range = buffer->vk.size - offset;
   if (range == 0u || range > buffer->vk.size - offset) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_BITSTREAM_RANGE, encode, session, frame,
                 "dstBuffer", "dstBufferRange", (uint64_t)range,
                 "dstBufferRange must stay inside the bitstream buffer and leave "
                 "room for at least one byte; the frame is not submitted");
      return false;
   }

   base = panvk_video_memory_map32(session->device, buffer->mem,
                                   buffer->mem_offset + offset);
   if (base == 0u) {
      enc_fail(PANVK_VIDEO_ENC_REASON_BITSTREAM, encode, session, frame,
               "dstBuffer", "dstBuffer.address", (uint64_t)offset,
               "the bitstream buffer has no 32-bit video address at "
               "dstBufferOffset (the mapping wrote its own reason); the frame is "
               "not submitted");
      return false;
   }
   bytes = (uint64_t)range;
   /* 起点本身就在编码核的上限之上（或正好落在上限）：这里没有可截短的容量，写表也
    * 会按 entry.value 拒绝，不提交。 */
   if (base >= PANVK_VIDEO_ENC_LIMIT) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_BITSTREAM_RANGE, encode, session, frame,
                 "dstBuffer", "dstBuffer.address", base,
                 "the bitstream buffer's 32-bit video address is in the top 2 MiB "
                 "the encoder reserves (at or above 0xFFE00000), so no range at "
                 "this offset can be written; the frame is not submitted");
      return false;
   }
   if (base + bytes > PANVK_VIDEO_ENC_LIMIT) {
      const uint64_t cap = PANVK_VIDEO_ENC_LIMIT - base;

      /* 截短单独一个原因：它与"范围不在缓冲之内"是两回事，共用一格时先出现的一个会
       * 抑制另一个。上界取编码核的地址上限（不是 4 GiB）：写进表的码流上界一旦落到
       * 最上面 2 MiB，写表会被库拒绝，这一帧反而编不成。 */
      if (enc_reason_first(PANVK_VIDEO_ENC_REASON_BITSTREAM_TRUNCATED))
         mesa_logw("panvk: vkCmdEncodeVideoKHR: the bitstream range of %" PRIu64
                   " bytes at video address 0x%" PRIx64
                   " reaches past 0xFFE00000 (the encoder's address limit), so "
                   "the encoder sees %" PRIu64 " bytes (frame %u, encode record "
                   "%p)",
                   (uint64_t)range, base, cap, frame, (const void *)encode);
      bytes = cap;
   }
   *out_start = (uint32_t)base;
   *out_cap = (uint32_t)bytes;
   return true;
}

/* ------------------------------------------------------------------ */
/* 片头改写：码流缓冲的 CPU 映射                                        */
/* ------------------------------------------------------------------ */

/* 码流缓冲在 CPU 上的映射换成假入口（NULL 恢复按 BO 映射）。单测的码流缓冲没有真的
 * BO，用它交一块主机内存。fn 回 dstBufferOffset 处的 CPU 指针，回 NULL 表示映射
 * 失败；unmap 为真时是放回那一次映射。生产代码不调用。 */
typedef void *(*panvk_video_enc_stream_cpu_fn)(const struct panvk_buffer *buffer,
                                               uint64_t offset, void *mapped,
                                               bool unmap);

static panvk_video_enc_stream_cpu_fn enc_stream_cpu_hook;

void
panvk_video_enc_exec_test_stream_cpu(panvk_video_enc_stream_cpu_fn fn)
{
   enc_stream_cpu_hook = fn;
}

/* 映射整个 BO（WDDM 一层把整 BO 的 Lock2 映射缓存在 BO 上，同一块内存被应用映射着时
 * 回同一个指针；放回时按 pan_kmod_bo_munmap 配对，与 panvk_host_copy.c 的 mmap_plane、
 * munmap_planes 同一用法）。不经 vkMapMemory：那条路径会占住内存对象的 addr.host，应用
 * 之后再 vkMapMemory 会被当成重复映射拒绝。成功时 *base 是 BO 的映射起点，回
 * dstBufferOffset 处的指针；失败回 NULL。 */
static uint8_t *
enc_stream_map(const struct panvk_buffer *buffer, uint64_t offset, void **base)
{
   void *cpu;

   *base = NULL;
   if (enc_stream_cpu_hook != NULL) {
      cpu = enc_stream_cpu_hook(buffer, offset, NULL, false);
      *base = cpu;
      return cpu;
   }
   if (buffer->mem == NULL || buffer->mem->bo == NULL)
      return NULL;
   cpu = pan_kmod_bo_mmap(buffer->mem->bo, 0, pan_kmod_bo_size(buffer->mem->bo),
                          PROT_READ | PROT_WRITE, MAP_SHARED, NULL);
   if (cpu == MAP_FAILED)
      return NULL;
   *base = cpu;
   return (uint8_t *)cpu + buffer->mem_offset + offset;
}

/* 放回 enc_stream_map 的那一次映射。 */
static void
enc_stream_unmap(const struct panvk_buffer *buffer, uint64_t offset, void *base)
{
   if (base == NULL)
      return;
   if (enc_stream_cpu_hook != NULL) {
      (void)enc_stream_cpu_hook(buffer, offset, base, true);
      return;
   }
   (void)pan_kmod_bo_munmap(buffer->mem->bo, base,
                            pan_kmod_bo_size(buffer->mem->bo));

}
/* 码流缓冲一段的缓存维护换成假入口（NULL 时走 kmod 的排队入口）。主机单测的码流
 * 缓冲没有真的 BO，用它记调用次数与"写回 / 写回并失效"两种操作；flush 为真表示
 * 写回（0xE12 的 CLEAN），为假表示写回并失效（0xE12 的 CLEAN_INVALIDATE）。生产
 * 代码不调用。 */
typedef void (*panvk_video_enc_stream_sync_fn)(const struct panvk_buffer *buffer,
                                               uint64_t offset, uint64_t bytes,
                                               bool flush);

static panvk_video_enc_stream_sync_fn enc_stream_sync_hook;

void
panvk_video_enc_exec_test_stream_sync(panvk_video_enc_stream_sync_fn fn)
{
   enc_stream_sync_hook = fn;
}

/* 码流缓冲的一段交给 kmod 的缓存维护：flush 排"写回"（此后 GPU 读 CPU 写进去的
 * 字节），否则排"写回并失效"（此后 CPU 读 GPU 刚写出的字节）。排完立刻请 kmod 发
 * 出去（Windows 上就是 Escape 0xE12，见 pan_wddm_kmod.c 的 wddm_flush_bo_map_syncs
 * 与 pan_kmod.c 的 pan_kmod_flush_bo_map_syncs）。cpu_ptr 是这一段在 BO 映射里的
 * 起点（调用方的映射已经含了 buffer->mem_offset）。 */
static void
enc_stream_cache_sync(const struct panvk_buffer *buffer, uint64_t offset,
                      void *cpu_ptr, uint64_t bytes, bool flush)
{
   struct pan_kmod_dev *dev;

   if (buffer == NULL || buffer->mem == NULL || buffer->mem->bo == NULL ||
       cpu_ptr == NULL || bytes == 0u)
      return;

   if (enc_stream_sync_hook != NULL) {
      enc_stream_sync_hook(buffer, offset, bytes, flush);
      return;
   }

   pan_kmod_queue_bo_map_sync(buffer->mem->bo, buffer->mem_offset + offset,
                              cpu_ptr, bytes,
                              flush
                                 ? PAN_KMOD_BO_SYNC_CPU_CACHE_FLUSH
                                 : PAN_KMOD_BO_SYNC_CPU_CACHE_FLUSH_AND_INVALIDATE);
   dev = buffer->mem->bo->dev;
   if (dev != NULL)
      pan_kmod_flush_bo_map_syncs(dev);
}

/* 提交 VEPU580 之前：编码输入图两平面或码流范围若带 Type 3（WB_MMAP |
 * WB_MMAP_COHERENT 且无 IO_COHERENT / NO_MMAP），把 CPU 写进去的字节清到 RAM，
 * 否则编码核读到旧数据。映射边界与范围夹取照解码一侧的同一口径。 */
static void
enc_buffer_cache_clean(const struct panvk_buffer *buffer, uint64_t offset,
                       uint64_t bytes)
{
   struct pan_kmod_bo *bo;
   uint64_t off, bo_size, sync_bytes;
   uint8_t *cpu;
   void *base = NULL;

   if (buffer == NULL || buffer->mem == NULL || buffer->mem->bo == NULL ||
       bytes == 0u)
      return;
   bo = buffer->mem->bo;
   if ((bo->flags & PAN_KMOD_BO_FLAG_WB_MMAP) == 0u ||
       (bo->flags & PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT) == 0u ||
       (bo->flags & PAN_KMOD_BO_FLAG_IO_COHERENT) != 0u ||
       (bo->flags & PAN_KMOD_BO_FLAG_NO_MMAP) != 0u)
      return;
   off = buffer->mem_offset + offset;
   bo_size = pan_kmod_bo_size(bo);
   if (off >= bo_size)
      return;
   sync_bytes = MIN2(bytes, bo_size - off);
   if (enc_stream_sync_hook != NULL) {
      enc_stream_sync_hook(buffer, off, sync_bytes, true);
      return;
   }
   cpu = enc_stream_map(buffer, offset, &base);
   if (cpu == NULL)
      return;
   enc_stream_cache_sync(buffer, offset, cpu, sync_bytes, true);
   enc_stream_unmap(buffer, offset, base);
}

/* 编码输入图这一层的两个平面：按视频布局的行距与对齐高算每平面字节数，交给上面
 * 的 Clean（平面各自的 BO 与平面偏移由 image_plane 给出）。 */
static void
enc_src_cache_clean(const struct enc_picture *src)
{
   struct panvk_image *image;
   uint64_t layer_off;
   uint32_t plane;

   if (src == NULL || src->image == NULL)
      return;
   image = src->image;
   layer_off = (uint64_t)src->layer * image->video.array_stride_B;
   for (plane = 0; plane < 2u; plane++) {
      const struct panvk_image_plane *image_plane = &image->planes[plane];
      struct panvk_buffer tmp;
      uint64_t rows = image->video.aligned_height_px;

      if (image_plane->mem == NULL || image_plane->mem->bo == NULL ||
          image->video.row_pitch_B == 0u || rows == 0u)
         continue;
      if (plane == 1u)
         rows = (rows + 1u) / 2u;
      memset(&tmp, 0, sizeof(tmp));
      tmp.mem = image_plane->mem;
      tmp.mem_offset = image_plane->mem_offset;
      enc_buffer_cache_clean(
         &tmp, layer_off + image->video.plane_offset_B[plane],
         image->video.row_pitch_B * rows);
   }
}

/* 编码完成后、读回码流之前：把硬件刚写出的那一段从内存重新取回（0xE12 的写回并
 * 失效），后面的结果判定与片头改写读的就是它。bytes 是硬件报的字节数（不超过应用
 * 给的容量）。主机单测的码流缓冲没有真的 BO（bo->dev 为空、也没有装假的映射入口）
 * 时直接跳过——改写那一路装了假的映射入口，走上面的假同步入口核调用次数。 */
static void
enc_stream_invalidate_after_encode(const struct panvk_video_cmd_encode *encode,
                                   uint32_t bytes)
{
   struct panvk_buffer *buffer = panvk_buffer_from_handle(encode->dst_buffer);
   void *base = NULL;
   uint8_t *stream;

   if (buffer == NULL || bytes == 0u || buffer->mem == NULL ||
       buffer->mem->bo == NULL)
      return;
   if (enc_stream_cpu_hook == NULL && buffer->mem->bo->dev == NULL)
      return;

   stream = enc_stream_map(buffer, encode->dst_offset, &base);
   if (stream == NULL)
      return;
   enc_stream_cache_sync(buffer, encode->dst_offset, stream, bytes, false);
   enc_stream_unmap(buffer, encode->dst_offset, base);
}

/* 改写一帧的片头：映射码流缓冲，按改写的长度上界给暂存区，调格式的 rewrite 接点。
 * 回 0 通过（*pass 已换成改写后的字节数与位数），1 改写后装不下码流范围，-1 其余
 * 失败；不通过时写一行原因（同一原因只写第一次）。
 *
 * 暂存区的上界：改写去掉片头的 pic_order_cnt_lsb，RBSP 不会变长；重新转义时每个
 * 防竞争字节前面至少有两个零字节，n 字节的 RBSP 转义后不超过 n + n / 2 + 1 字节。
 * 取 min(码流容量, 原长 + 原长 / 2 + 16)：超过码流容量的结果本来就装不下。
 *
 * 改写在主机内存的副本上做：码流缓冲的 CPU 映射是写合并（WC）、不经缓存，改写逐位
 * 读片头与片数据，在映射上直接读每字节要多次不经缓存的读，1080p 的 IDR 一帧要数十
 * 毫秒以上，而本函数在持会话锁的工作线程里运行。所以先把本帧码流整段拷进副本，
 * 改写读副本、写暂存区，通过后再整段拷回映射（连续写，WC 合并）。副本的容量与暂存区
 * 相同，作为 stream_cap 交给改写：改写的结果本来就要装进暂存区，装不下时库报
 * BUFFER，与按码流容量判同一结局。 */
static int
enc_slice_rewrite(const struct panvk_video_cmd_encode *encode,
                  const struct panvk_video_session *session, uint32_t frame,
                  const struct panvk_video_enc_ops *ops, const void *out,
                  uint32_t stream_cap, struct panvk_video_enc_pass *pass)
{
   struct panvk_buffer *buffer = panvk_buffer_from_handle(encode->dst_buffer);
   uint64_t scratch_cap;
   uint32_t copy_len;
   uint8_t *work;
   uint8_t *scratch;
   uint8_t *stream;
   void *base = NULL;
   char why[192];
   int ret;

   if (ops->rewrite == NULL) {
      enc_fail(PANVK_VIDEO_ENC_REASON_REWRITE, encode, session, frame, "none",
               "rewrite", 0,
               "the frame's slice header must be rewritten (H.264 POC type 2) "
               "and this format installs no rewrite; the frame is not encoded");
      return -1;
   }
   stream = buffer != NULL ? enc_stream_map(buffer, encode->dst_offset, &base)
                           : NULL;
   if (stream == NULL) {
      enc_fail(PANVK_VIDEO_ENC_REASON_REWRITE, encode, session, frame,
               "dstBuffer", "dstBuffer.cpu", (uint64_t)encode->dst_offset,
               "the bitstream buffer has no CPU mapping, so the slice header "
               "cannot be rewritten to POC type 2; the frame is not encoded");
      return -1;
   }

   scratch_cap = (uint64_t)pass->bytes + pass->bytes / 2u + 16u;
   if (scratch_cap > stream_cap)
      scratch_cap = stream_cap;
   /* 一次分配两块同样大小的主机内存：前一块是码流的副本（work），后一块是暂存区。 */
   work = malloc((size_t)scratch_cap * 2u);
   if (work == NULL) {
      enc_stream_unmap(buffer, encode->dst_offset, base);
      enc_fail(PANVK_VIDEO_ENC_REASON_REWRITE, encode, session, frame, "none",
               "scratch", scratch_cap * 2u,
               "the host memory for rewriting the slice header could not be "
               "allocated; the frame is not encoded");
      return -1;
   }
   scratch = work + scratch_cap;
   copy_len = pass->bytes < scratch_cap ? pass->bytes : (uint32_t)scratch_cap;
   /* 硬件刚写完这一段：读之前请内核把它从内存重新取回（映射是写合并、不经缓存），
    * 否则 CPU 读到的可能是缓存里的旧值（0xE12 的 CLEAN_INVALIDATE）。 */
   enc_stream_cache_sync(buffer, encode->dst_offset, stream, copy_len, false);
   memcpy(work, stream, copy_len);

   why[0] = '\0';
   ret = ops->rewrite((struct panvk_video_session *)session, out,
                      PANVK_VIDEO_ENC_PASS_BYTES, work, (uint32_t)scratch_cap,
                      scratch, (uint32_t)scratch_cap, pass, why, sizeof(why));
   if (ret == 0) {
      memcpy(stream, work, pass->bytes);
      /* 改写之后这一段既给重编的第二遍（GPU 读）、也给应用读：写回（0xE12 的
       * CLEAN）。改写的字节数已经确定，按它维护。 */
      enc_stream_cache_sync(buffer, encode->dst_offset, stream, pass->bytes,
                            true);
   }
   free(work);
   enc_stream_unmap(buffer, encode->dst_offset, base);
   if (ret != 0) {
      enc_fail(PANVK_VIDEO_ENC_REASON_REWRITE, encode, session, frame, "none",
               ret == 1 ? "bitstreamRange" : "rewrite", (uint64_t)pass->bytes,
               why[0] != '\0' ? why
                              : "rewriting the slice header to POC type 2 failed");
      return ret == 1 ? 1 : -1;
   }
   return 0;
}

/* 0xE0A 的取结果（单测换成假入口）。回 0 成功并写 *out。 */
static int
enc_read_result(struct pan_kmod_dev *kmod, uint64_t hcontext, uint64_t seq,
                rkgpu_video_enc_result *out, int32_t *out_nt)
{
   if (kmod == NULL)
      return -1;
   if (enc_result_hook != NULL)
      return enc_result_hook(kmod, hcontext, seq, out, out_nt);
   return pan_wddm_kmod_video_enc_result(kmod, hcontext, seq, out, out_nt);
}

/* 十四步（见文件头）。结局写进记录的执行上下文；回 0 继续执行后面的记录，-ENODEV
 * 设备丢失（已置队列丢失）。 */
int
panvk_video_encode_frame(struct panvk_video_queue *queue,
                         struct panvk_video_session *session,
                         const struct panvk_video_cmd_encode *encode)
{
   const uint32_t frame = enc_next_frame();
   struct panvk_video_enc_exec_head *head;
   struct panvk_video_enc_session *enc_state;
   const struct panvk_video_enc_ops *ops;
   struct panvk_video_enc_frame args;
   struct panvk_video_enc_pass pass;
   struct VENC_RC_RESULT rc_result;
   struct VENC_RC_FRAME *rc_frame = NULL;
   RKG_VID_SUB_ENC_PRIV priv;
   rkgpu_video_enc_result res;
   struct panvk_video_enc_recon_layout recon;
   struct panvk_video_enc_recon_layout ref_recon;
   struct enc_picture src;
   struct enc_picture setup;
   struct enc_picture ref;
   const struct panvk_video_cmd_picture *ref_pic = NULL;
   uint32_t recon_blocks[4];
   uint32_t ref_blocks[4];
   uint32_t stream_start = 0, stream_cap = 0;
   uint32_t codec;
   uint32_t qp = 0;
   uint32_t average_qp = 0;
   uint32_t last_bytes = 0;
   uint64_t seq = 0;
   uint32_t pass_no;
   int32_t status = (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR;
   int ret;

   if (queue == NULL || encode == NULL)
      return -1;

   /* 1. 录制时已经标为不合格：原因在录制时写过，这一帧不提交。 */
   if (encode->unqualified) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_UNQUALIFIED, encode, session, frame,
                 "none", "unqualified", 1,
                 encode->why[0] != '\0'
                    ? encode->why
                    : "the record was marked unqualified when it was recorded");
      enc_note(panvk_video_enc_translate_head(&encode->translated), status, 0u,
               encode->override_bits);
      return 0;
   }
   if (session == NULL) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_NO_SESSION, encode, NULL, frame, "none",
                 "session", 0,
                 "the encode record is not inside a video coding scope, so there "
                 "is no session to encode with");
      enc_note(panvk_video_enc_translate_head(&encode->translated), status, 0u,
               encode->override_bits);
      return 0;
   }

   head = panvk_video_enc_translate_head(&encode->translated);
   if (head == NULL) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_TRANSLATED_MISSING, encode, session,
                 frame, "none", "translated", encode->translated.size,
                 "the recorded translation of this frame is missing or smaller "
                 "than its header; the frame is not submitted");
      return 0;
   }
   codec = panvk_video_enc_session_codec(session);
   enc_state = session->enc;
   ops = enc_state != NULL ? enc_state->ops : NULL;

   /* 2. 取会话锁；未初始化（从没执行过 RESET）时这一帧不能编。 */
   panvk_video_enc_session_lock(session);
   if (!panvk_video_enc_session_initialized(session)) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_NOT_INITIALIZED, encode, session, frame,
                 "none", "initialized", 0,
                 "the session has not been reset since it was created "
                 "(VkVideoCodingControlInfoKHR RESET is required before the first "
                 "frame); the frame is not submitted");
      goto out_unlock;
   }
   /* 记录的编码格式必须与会话的相同。录制一侧不核（panvk_video_enc_cmd.c 只注释
    * "规范要求一致"），而换算块、写表接点与结果判定都按会话的格式装：不相等时记录里
    * 那一份是另一种格式的，不能拿它编这一帧。
    *
    * 录制侧不会产生这种记录：没有 picture info、这个格式没有换算入口，两种情况都会
    * 先把记录标成不合格（第 1 步就拒，走不到这里）；H.265 会话的 ops 为 NULL（上一
    * 段就拒）。本判是执行侧的作为最后的处理——记录一旦绕过录制侧那道就不该被拿去编。 */
   if (encode->codec != codec) {
      char detail[224];

      snprintf(detail, sizeof(detail),
               "the frame record was made for codec %u but the session encodes "
               "codec %u, so the recorded translation and the register table "
               "belong to another format; the frame is not submitted",
               encode->codec, codec);
      enc_refuse(PANVK_VIDEO_ENC_REASON_CODEC, encode, session, frame, "none",
                 "codec", encode->codec, detail);
      goto out_unlock;
   }
   if (ops == NULL) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_NO_OPS, encode, session, frame, "none",
                 "ops", codec,
                 "no encode operations of this format are installed for this "
                 "session, so no frame of it is encoded; the frame is not "
                 "submitted");
      goto out_unlock;
   }
   /* 这一种格式的四个接点要都在：少了参考状态推进，P 帧会编码成功而参考状态不推进，
    * 下一帧就按错的参考编。 */
   if (ops->ref_check == NULL || ops->build == NULL || ops->finish == NULL ||
       ops->ref_update == NULL) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_NO_OPS, encode, session, frame, "none",
                 "ops", codec,
                 "this format does not install the reference check, the register "
                 "table, the result check and the reference update together, so "
                 "no frame of it is encoded; the frame is not submitted");
      goto out_unlock;
   }
   /* 重建帧的去处。有 DPB 槽的会话每帧都要给 setup 槽（VUID-08377，判据与录制一侧
    * 是同一个函数 panvk_video_enc_setup_slot_check；录制时已拒，这里是作为最后的处理）；只编
    * 帧内的会话（maxDpbSlots 为 0）没有 setup 槽，重建帧写进会话内存，没绑内存就没有
    * 地方写。在核绑定之前判，原因才指向应用漏掉的那一项，而不是后面与本帧无关的
    * 码流偏移一类字段。 */
   if (!(encode->has_setup && encode->setup.slot.has_picture)) {
      char why[256];

      why[0] = '\0';
      if (!panvk_video_enc_setup_slot_check(enc_state->dpb_slots,
                                            encode->has_setup,
                                            encode->setup.slot.has_picture, why,
                                            sizeof(why))) {
         enc_refuse(PANVK_VIDEO_ENC_REASON_NO_RECON, encode, session, frame,
                    "setup", "pSetupReferenceSlot", 0, why);
         goto out_unlock;
      }
      if (!panvk_video_enc_session_intra_memory(session, NULL, NULL, NULL)) {
         enc_refuse(PANVK_VIDEO_ENC_REASON_NO_RECON, encode, session, frame,
                    "none", "sessionMemory", 0,
                    "the session has maxDpbSlots 0, so the reconstructed picture "
                    "goes to the session memory, and the session memory is not "
                    "bound (vkBindVideoSessionMemoryKHR); the frame is not "
                    "submitted");
         goto out_unlock;
      }
   }

   memset(&args, 0, sizeof(args));
   args.frame_type = head->frame_type;
   args.non_ref = head->non_ref;
   /* 编码库的编码宽高：H.265 是 SPS 的图像尺寸（可比 codedExtent 大到访问粒度），
    * H.264 等于 codedExtent（见 struct panvk_video_enc_exec_head）。 */
   args.width = head->enc_width;
   args.height = head->enc_height;

   /* 3. 核绑定。 */
   if (!enc_src_check(encode, session, frame, &src))
      goto out_unlock;
   if (head->coded_width == 0u || head->coded_height == 0u ||
       head->coded_width > session->vk.max_coded.width ||
       head->coded_height > session->vk.max_coded.height) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_CODED_EXTENT, encode, session, frame,
                 "none", "codedExtent",
                 (uint64_t)head->coded_width * 0x10000u + head->coded_height,
                 "the frame's coded extent must be non-zero and no larger than "
                 "the session's maxCodedExtent; the frame is not submitted");
      goto out_unlock;
   }
   /* 编码尺寸不小于 codedExtent：换算按 SPS 定下它（H.265 可大到访问粒度），比
    * codedExtent 小说明换算块不是按本帧填的。 */
   if (head->enc_width < head->coded_width ||
       head->enc_height < head->coded_height) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_CODED_EXTENT, encode, session, frame,
                 "none", "encodedSize",
                 (uint64_t)head->enc_width * 0x10000u + head->enc_height,
                 "the picture size the encoder codes is smaller than the frame's "
                 "coded extent; the frame is not submitted");
      goto out_unlock;
   }

   memset(&setup, 0, sizeof(setup));
   memset(&recon, 0, sizeof(recon));
   if (encode->has_setup && encode->setup.slot.has_picture) {
      if (!enc_dpb_check(encode, session, frame, &encode->setup.slot.picture,
                         "setup", codec, head->enc_width, head->enc_height,
                         &setup, &recon))
         goto out_unlock;
      /* setup 槽的图像可以比本帧大：DPB 图像按 maxCodedExtent 建，一层装得下本帧
       * 尺寸的一份重建帧就够了（层距的核对在 enc_dpb_check 里按本帧重算）。记下的
       * codedExtent 比本帧小时不行：一层里的块偏移按本帧的 codedExtent 重算，编码
       * 核按本帧尺寸写，记下的尺寸更小时会越出这一层。CTS 的 resolution_change_dpb_*
       * 正是同一个全尺寸 DPB 上编小尺寸的 GOP。 */
      if (encode->setup.slot.picture.coded_extent.width < head->coded_width ||
          encode->setup.slot.picture.coded_extent.height < head->coded_height) {
         enc_refuse(PANVK_VIDEO_ENC_REASON_DPB_EXTENT, encode, session, frame,
                    "setup", "codedExtent",
                    (uint64_t)encode->setup.slot.picture.coded_extent.width *
                           0x10000u +
                        encode->setup.slot.picture.coded_extent.height,
                    "the setup picture's coded extent is smaller than this "
                    "frame's, so the reconstructed picture of this frame would "
                    "not stay inside its layer; the frame is not submitted");
         goto out_unlock;
      }
   } else {
      /* 没有 setup 槽：重建帧写会话内存（只编帧内的会话）。会话内存按
       * maxCodedExtent 布局，四块的偏移也按它算。 */
      if (panvk_video_enc_recon_layout(codec, session->vk.max_coded.width,
                                       session->vk.max_coded.height,
                                       &recon) != VK_SUCCESS) {
         enc_refuse(PANVK_VIDEO_ENC_REASON_NO_RECON, encode, session, frame,
                    "none", "sessionMemory", 0,
                    "the encoder library takes no reconstructed picture of the "
                    "session's maxCodedExtent; the frame is not submitted");
         goto out_unlock;
      }
   }

    /* 帧内帧不读参考；P 帧必须有一个参考，且参考槽里那一帧实际写进去的尺寸必须与本帧
     * 相同（硬件不缩放参考；按会话记下的每槽写入尺寸判，见下面那一处核对）。 */
   if (encode->ref_count != 0u && encode->refs[0].slot.has_picture)
      ref_pic = &encode->refs[0].slot.picture;
   if (args.frame_type == (uint32_t)VENC_FRAME_P && ref_pic == NULL) {
      enc_refuse(PANVK_VIDEO_ENC_REASON_REF, encode, session, frame, "ref",
                 "pReferenceSlots", encode->ref_count,
                 "a P frame needs one reference picture and this frame names "
                 "none (or its picture resource is missing); the frame is not "
                 "submitted");
      goto out_unlock;
   }
   memset(&ref, 0, sizeof(ref));
   memset(&ref_recon, 0, sizeof(ref_recon));
   if (ref_pic != NULL) {
      if (!enc_dpb_check(encode, session, frame, ref_pic, "ref", codec,
                         head->enc_width, head->enc_height, &ref, &ref_recon))
         goto out_unlock;
      /* 参考图像实际写进去的尺寸：这一槽最近一次编码写下的帧尺寸（会话按槽记，见
       * struct panvk_video_enc_slot_extent），不是图片资源报的 codedExtent——DPB
       * 图像按 maxCodedExtent 建，codedExtent 可能一直是全尺寸。硬件不缩放参考，
       * 实际写入的尺寸必须与本帧相同。会话没有记下那一槽（例如参考状态本身也不可
       * 用）时退回按 codedExtent 相等判，不放宽。 */
      {
         const int32_t ref_slot = encode->refs[0].slot.slot_index;
         uint32_t ref_width = ref_pic->coded_extent.width;
         uint32_t ref_height = ref_pic->coded_extent.height;
         const bool tracked = enc_dpb_written_extent(enc_state, ref_slot,
                                                     &ref_width, &ref_height);

         if (ref_width != head->coded_width ||
             ref_height != head->coded_height) {
            enc_refuse(PANVK_VIDEO_ENC_REASON_REF_EXTENT, encode, session, frame,
                       "ref", tracked ? "writtenExtent" : "codedExtent",
                       (uint64_t)ref_width * 0x10000u + ref_height,
                       "the reference picture was written at a different coded "
                       "extent than this frame's and the encoder unit does not "
                       "scale references; the frame is not submitted");
            goto out_unlock;
         }
      }
   }

   if (!enc_bitstream_address(encode, session, frame, &stream_start, &stream_cap))
      goto out_unlock;

   /* 4. 参考核对（经会话的函数指针）：不过时参考状态不变。 */
   {
      char why[128];

      why[0] = '\0';
      if (ops->ref_check(session,
                         (const uint8_t *)encode->translated.data +
                            sizeof(*head),
                         encode->translated.size - (uint32_t)sizeof(*head), why,
                         sizeof(why)) != 0) {
         enc_refuse(PANVK_VIDEO_ENC_REASON_REF_STATE, encode, session, frame,
                    "ref", "referenceState", 0,
                    why[0] != '\0' ? why
                                   : "the reference check refused this frame");
         goto out_unlock;
      }
   }

   /* 5. 取地址。 */
   {
      uint64_t plane = 0;

      if (!enc_layer_address(PANVK_VIDEO_ENC_REASON_ADDRESS, encode, session,
                             frame, &src, 0u, "src",
                             src.image->video.array_stride_B, &plane))
         goto out_unlock;
      plane += src.image->video.plane_offset_B[0];
      if (plane >= PANVK_VIDEO_ENC_LIMIT) {
         enc_fail(PANVK_VIDEO_ENC_REASON_ADDRESS, encode, session, frame, "src",
                  "image.planeOffset", plane,
                  "the luma plane of the input image reaches past 0xFFE00000 "
                  "(the encoder's address limit); the frame is not submitted");
         goto out_unlock;
      }
      args.src_luma = (uint32_t)plane;

      if (!enc_layer_address(PANVK_VIDEO_ENC_REASON_ADDRESS, encode, session,
                             frame, &src, 1u, "src",
                             src.image->video.array_stride_B, &plane))
         goto out_unlock;
      plane += src.image->video.plane_offset_B[1];
      if (plane >= PANVK_VIDEO_ENC_LIMIT) {
         enc_fail(PANVK_VIDEO_ENC_REASON_ADDRESS, encode, session, frame, "src",
                  "image.planeOffset", plane,
                  "the chroma plane of the input image reaches past 0xFFE00000 "
                  "(the encoder's address limit); the frame is not submitted");
         goto out_unlock;
      }
      args.src_chroma = (uint32_t)plane;
      args.src_stride = (uint32_t)src.image->video.row_pitch_B;
   }

   if (encode->has_setup && encode->setup.slot.has_picture) {
      if (!enc_recon_address(encode, session, frame, &setup, "setup", &recon,
                             recon_blocks))
         goto out_unlock;
   } else {
      if (!enc_intra_address(encode, session, frame, &recon, recon_blocks))
         goto out_unlock;
   }
   args.recn_write = recon_blocks[0];
   args.thumb_write = recon_blocks[2];
   args.cmv_write = recon_blocks[3];

   if (ref_pic != NULL) {
      if (!enc_recon_address(encode, session, frame, &ref, "ref", &ref_recon,
                             ref_blocks))
         goto out_unlock;
      args.recn_ref = ref_blocks[0];
      args.thumb_ref = ref_blocks[2];
      args.cmv_ref = ref_blocks[3];
   }
   args.stream = stream_start;
   args.stream_cap = stream_cap;

   /* 6. 码率帧开始：给出本帧的 QP（CBR、VBR 另有本帧的决定）。 */
   if (panvk_video_enc_rc_frame_start(session, args.frame_type,
                                      encode->constant_qp, &qp, &rc_frame) != 0) {
      enc_fail(PANVK_VIDEO_ENC_REASON_RC_START, encode, session, frame, "none",
               "rateControl", (uint64_t)(uint32_t)args.frame_type,
               "the rate control refuses this frame (the rate control wrote the "
               "reason); the frame is not submitted");
      goto out_unlock;
   }

   /* IDR 的片要求 nal_ref_idc 非零，编码库对 IDR 帧的 NonRef=1 按帧类型拒绝：IDR
    * 一律按"作参考"写表（与 D3D12 一侧相同）。 */
   args.qp = qp;
   args.non_ref = args.frame_type == (uint32_t)VENC_FRAME_IDR ? 0u : head->non_ref;
   args.rc_frame = rc_frame;

   /* 写表缓冲只清一次：两遍复用同一块，而编码库的写表入口（venc_h264_build_ext 与
    * venc_h265_build_ext 的 build_table）一进来就 venc_wtab_init，把整张表从零重写。
    * 第二遍不依赖第一遍的残留，因此清一次即可（两遍写表的语义不变）。 */
   memset(&priv, 0, sizeof(priv));

   for (pass_no = 0; pass_no < PANVK_VIDEO_ENC_MAX_PASSES; pass_no++) {
      char why[160];
      uint64_t out_fence = 0;
      const char *tag = codec == (uint32_t)PANVK_VIDEO_ENC_CODEC_H265 ? "H265"
                                                                     : "H264";

      /* 7. 写表：库的出参写进会话的暂存区，下一遍覆盖它。 */
      memset(enc_state->pass, 0, PANVK_VIDEO_ENC_PASS_BYTES);
      why[0] = '\0';
      ret = ops->build(session,
                       (const uint8_t *)encode->translated.data + sizeof(*head),
                       encode->translated.size - (uint32_t)sizeof(*head), &args,
                       &priv, (uint32_t)sizeof(priv), enc_state->pass,
                       PANVK_VIDEO_ENC_PASS_BYTES, why, sizeof(why));
      if (ret != 0) {
         enc_fail(PANVK_VIDEO_ENC_REASON_BUILD, encode, session, frame, "none",
                  "build", (uint64_t)(uint32_t)args.qp,
                  why[0] != '\0'
                     ? why
                     : "the encoder library refused this frame's register table");
         (void)panvk_video_enc_rc_skip(session, "build");
         goto out_unlock;
      }

      /* 提交前：编码输入两平面与码流范围里可缓存非一致的映射做 CLEAN 并清出队列。 */
      enc_src_cache_clean(&src);
      {
         struct panvk_buffer *dst_buffer =
            panvk_buffer_from_handle(encode->dst_buffer);

         if (dst_buffer != NULL)
            enc_buffer_cache_clean(dst_buffer, encode->dst_offset, stream_cap);
      }

      /* 8. 用户序号写进私有数据，提交 16408 字节（写表 16400 加用户序号）。 */
      seq = enc_next_user_seq();
      priv.UserSeq = seq;
      ret = panvk_video_worker_submit_bytes(
         queue, PANVK_VIDEO_ROLE_SHADOW_ENC, &priv, PANVK_VIDEO_ENC_PRIV_BYTES,
         frame, 0u, tag, &out_fence);
      if (ret != 0) {
         enc_fail(PANVK_VIDEO_ENC_REASON_SUBMIT, encode, session, frame, "none",
                  "submit", seq,
                  ret == -ENODEV
                     ? "submitting the frame to the shadow context lost the "
                       "device; the frame is not encoded"
                     : "the frame could not be submitted to the shadow context; "
                       "the frame is not encoded");
         (void)panvk_video_enc_rc_skip(session, "submit");
         if (ret == -ENODEV) {
            panvk_video_enc_session_unlock(session);
            enc_note(head, status, 0u, encode->override_bits);
            return -ENODEV;
         }
         goto out_unlock;
      }

      /* 9. CPU 等这一次提交（2 秒）。超时仍取一次结果：内核在软件超时收尾时会往结果
       * 环补一项。超时不是失败——补回的结果判为"完成"时按成功帧结束，那一帧确实编
       * 完、位数已经花掉，当成失败帧跳过会让码率模型的位数与实际不符（与 D3D12 一侧
       * 相同）；判为超时、失败一类才在第 10 步 rc_skip。超时这一行同一原因只写第一
       * 次，此后只计数。 */
      {
         const struct pan_wddm_kmod_video_core_ctx *ctx =
            &queue->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_ENC].ctx;
         const uint64_t now = (uint64_t)os_time_get_nano();
         const int wait_ret = queue->ops->fence_cpu_wait_slice(
            queue->video->kmod, &ctx->fence, out_fence,
            now + PANVK_VIDEO_ENC_SUBMIT_WAIT_NS);

         if (wait_ret == -ENODEV) {
            enc_fail(PANVK_VIDEO_ENC_REASON_WAIT, encode, session, frame, "none",
                     "wait", out_fence,
                     "waiting the frame's fence lost the device; the frame is "
                     "not encoded");
            (void)panvk_video_enc_rc_skip(session, "wait");
            panvk_video_enc_session_unlock(session);
            enc_note(head, status, 0u, encode->override_bits);
            vk_queue_set_lost(&queue->vk,
                              "video session %p: waiting user sequence %" PRIu64
                              " lost the device",
                              (const void *)session, seq);
            return -ENODEV;
         }
         if (wait_ret == -ETIMEDOUT) {
            if (enc_reason_first(PANVK_VIDEO_ENC_REASON_WAIT_TIMEOUT))
               mesa_logw("panvk: vkCmdEncodeVideoKHR: session %p user sequence %"
                         PRIu64 ": CPU wait timed out after %u ms, still reading "
                         "the result once",
                         (const void *)session, seq,
                         (unsigned)(PANVK_VIDEO_ENC_SUBMIT_WAIT_NS / 1000000ull));
         } else if (wait_ret != 0)
            enc_fail(PANVK_VIDEO_ENC_REASON_WAIT, encode, session, frame, "none",
                     "wait", out_fence,
                     "waiting the frame's fence failed; the result is still read "
                     "once");
      }

      /* 10. 0xE0A 取结果与出参核对。 */
      {
         int32_t nt = 0;
         const char *field = NULL;
         uint64_t value = 0;
         const struct pan_wddm_kmod_video_core_ctx *ctx =
            &queue->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_ENC].ctx;

         memset(&res, 0, sizeof(res));
         if (enc_read_result(queue->video->kmod, ctx->hcontext, seq, &res,
                             &nt) != 0) {
            enc_fail(PANVK_VIDEO_ENC_REASON_RESULT, encode, session, frame,
                     "none", "result", seq,
                     "reading the encoding result of this user sequence failed "
                     "(the kernel layer wrote the reason); the frame is not "
                     "encoded");
            (void)panvk_video_enc_rc_skip(session, "result read");
            goto out_unlock;
         }
         if (!pan_wddm_kmod_video_enc_result_check(&res, seq, &field, &value)) {
            enc_fail(PANVK_VIDEO_ENC_REASON_RESULT, encode, session, frame,
                     "none", field != NULL ? field : "result", value,
                     "the encoding result does not belong to this frame; the "
                     "frame is not encoded");
            (void)panvk_video_enc_rc_skip(session, "result read");
            goto out_unlock;
         }
         /* 判定为失败、失败位含码流溢出位：码流范围不够（与第 11 步的 OVERFLOW 同一
          * 结局），别的失败位同时置起也一样。依据：本驱动声明了码流范围不够的检测
          * 能力位（VK_VIDEO_ENCODE_CAPABILITY_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_
          * DETECTION_BIT_KHR），规范据此允许应用认定别的负值结局不是码流范围不够造成的
          * （Vulkan 规范 chapters/video/encode.adoc 中该位的 NOTE）。
          * 内核在溢出时不置完成位，这一类到不了第 11 步。判定为超时 3 的帧不按这一条
          * 判定。 */
         if (res.Verdict == (uint32_t)RKGPU_VID_ENC_RD_FAIL &&
             (res.Status & PANVK_VIDEO_ENC_ST_OVERFLOW) != 0u) {
            enc_fail(PANVK_VIDEO_ENC_REASON_VERDICT_OVERFLOW, encode, session,
                     frame, "none", "status", (uint64_t)res.Status,
                     "the kernel's verdict of this frame is a failure (2) with "
                     "the stream overflow bit (bit 4) set in 0x02C: the "
                     "bitstream range is too small for this frame");
            status = (int32_t)
               VK_QUERY_RESULT_STATUS_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_KHR;
            (void)panvk_video_enc_rc_skip(session, "verdict");
            goto out_unlock;
         }
         if (res.Verdict != (uint32_t)RKGPU_VID_ENC_RD_DONE) {
            /* 三种取值分开成三个原因：未定的 0、已定义的失败三种、以及表外的取值。
             * 分开之后每个原因各写一次全文，日志里能看到每一类各自的取值。 */
            enum panvk_video_enc_reason reason =
               res.Verdict == (uint32_t)RKGPU_VID_ENC_RD_NONE
                  ? PANVK_VIDEO_ENC_REASON_VERDICT_NONE
               : res.Verdict <= (uint32_t)RKGPU_VID_ENC_RD_FAULT
                  ? PANVK_VIDEO_ENC_REASON_VERDICT_FAILED
                  : PANVK_VIDEO_ENC_REASON_VERDICT_UNDEFINED;

            enc_fail(reason, encode, session, frame, "none", "verdict",
                     res.Verdict,
                     res.Verdict == (uint32_t)RKGPU_VID_ENC_RD_NONE
                        ? "the kernel's verdict of this frame is not decided (0); "
                          "the frame is not encoded"
                     : res.Verdict <= (uint32_t)RKGPU_VID_ENC_RD_FAULT
                        ? "the kernel's verdict of this frame is a failure (2 = "
                          "failed, 3 = timeout, 4 = page fault); the frame is not "
                          "encoded"
                        : "the kernel's verdict of this frame is outside the "
                          "values the result format defines (1 = done, 2 = "
                          "failed, 3 = timeout, 4 = page fault, 0 = not "
                          "decided); the frame is not encoded");
            (void)panvk_video_enc_rc_skip(session, "verdict");
            goto out_unlock;
         }
      }

      /* 编码完成后读回码流之前再失效一次：硬件刚写出的那一段要从内存重新取回
       * （0xE12 的 CLEAN_INVALIDATE）。按本遍硬件报的字节数，不超过应用给的容量；
       * 这个字节数在结果判定里还要再核一次。 */
      enc_stream_invalidate_after_encode(
         encode, res.BsBytes < stream_cap ? res.BsBytes : stream_cap);
      /* 11. 结果判定。 */
      memset(&pass, 0, sizeof(pass));
      why[0] = '\0';
      ret = ops->finish(session, enc_state->pass, PANVK_VIDEO_ENC_PASS_BYTES,
                        res.Status, res.BsBytes, res.BsPtr, stream_cap,
                        res.QpSum, &pass, why, sizeof(why));
      if (ret != 0) {
         if (ret == 1) {
            enc_fail(PANVK_VIDEO_ENC_REASON_FINISH, encode, session, frame,
                     "none", "bitstreamRange", (uint64_t)res.BsBytes,
                     why[0] != '\0'
                        ? why
                        : "the encoder wrote past the range the application gave "
                          "for the bitstream");
            status = (int32_t)
               VK_QUERY_RESULT_STATUS_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_KHR;
         } else {
            enc_fail(PANVK_VIDEO_ENC_REASON_FINISH, encode, session, frame,
                     "none", "finish", (uint64_t)res.Status,
                     why[0] != '\0'
                        ? why
                        : "the encoder library refused this frame's result");
            status = (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR;
         }
         last_bytes = pass.bytes;
         (void)panvk_video_enc_rc_skip(session, "finish");
         goto out_unlock;
      }

      /* 11（续）。片头改写（H.264 的 POC 类型 2）：码流缓冲映射到 CPU，经格式的
       * rewrite 接点改写；字节数与码率位数换成改写后的。 */
      if (head->slice_rewrite != 0u) {
         ret = enc_slice_rewrite(encode, session, frame, ops, enc_state->pass,
                                 stream_cap, &pass);
         if (ret != 0) {
            status = ret == 1
                        ? (int32_t)
                             VK_QUERY_RESULT_STATUS_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_KHR
                        : (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR;
            last_bytes = 0u;
            (void)panvk_video_enc_rc_skip(session, "slice rewrite");
            goto out_unlock;
         }
      }
      last_bytes = pass.bytes;

      memset(&rc_result, 0, sizeof(rc_result));
      rc_result.FrameBits = pass.frame_bits;
      rc_result.QpSum = pass.qp_sum;
      rc_result.QpBlocks = pass.qp_blocks;
      if (pass.qp_blocks != 0u)
         average_qp = (pass.qp_sum + pass.qp_blocks / 2u) / pass.qp_blocks;

      /* 12. 超标重编判定：只在 CBR、VBR（有本帧的决定）且还有一遍可编时判。第二遍
       * 不再调帧开始：重编判定已就地更新会话里的本帧决定。判定回 1 才重编；回 0 是
       * 不重编，负值是码率一侧拒绝了这个判定（原因已写一行）。第一遍已经成功，负值
       * 按"保留第一遍"处理：这一帧仍然交出结果，不编第二遍。 */
      if (pass_no + 1u < PANVK_VIDEO_ENC_MAX_PASSES && rc_frame != NULL) {
         uint32_t next_qp = args.qp;
         const int reencode = enc_reencode(session, &rc_result, &next_qp);

         if (reencode == 1) {
            mesa_logi("panvk: vkCmdEncodeVideoKHR: session %p user sequence %"
                      PRIu64 ": frame %u overshot its target (%" PRIu64
                      " bits), re-encoding with QP %u -> %u",
                      (const void *)session, seq, frame, pass.frame_bits,
                      args.qp, next_qp);
            args.qp = next_qp;
            continue;
         }
      }
      break;
   }

   /* 12（续）。通过的一遍之后调帧结束一次：DEFAULT、DISABLED 没有模型，调用什么都
    * 不做。帧结束被拒时模型不动，这一帧照旧交出结果（与 D3D12 一侧相同）。走到这里
    * 的一遍一定通过：等栅栏超时但结果判为"完成"的帧也在这里结束（见第 9 步）。 */
   (void)panvk_video_enc_rc_frame_end(session, &rc_result,
                                      encode->preceding_bytes);

   /* 13. 参考状态与反馈。四个接点在第 2 步已核过，这里直接调。 */
   ops->ref_update(session,
                   (const uint8_t *)encode->translated.data + sizeof(*head),
                   encode->translated.size - (uint32_t)sizeof(*head), &args);
   status = (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR;
   /* 13（续）。这一帧确实写进了 setup 槽：记下这一槽实际写进去的帧尺寸，后面的
    * 参考核对按它判（见 struct panvk_video_enc_slot_extent）。 */
   enc_dpb_note_written(enc_state, encode, head);
   enc_note(head, status, last_bytes, encode->override_bits);

   /* 14. 每帧一行详细日志。 */
   mesa_logi("panvk: vkCmdEncodeVideoKHR: session %p user sequence %" PRIu64
             " (frame %u, codec %u): frame done, frame type %u, %u byte(s), "
             "average QP %u, verdict %u",
             (const void *)session, seq, frame, codec, args.frame_type,
             last_bytes, average_qp, res.Verdict);

out_unlock:
   if (status != (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR)
      enc_note(head, status, last_bytes, encode->override_bits);
   panvk_video_enc_session_unlock(session);
   return 0;
}

/* ------------------------------------------------------------------ */
/* CONTROL                                                             */
/* ------------------------------------------------------------------ */

int
panvk_video_enc_control(struct panvk_video_queue *queue,
                        struct panvk_video_session *session,
                        const struct panvk_video_cmd_control *control)
{
   (void)queue;
   if (session == NULL || control == NULL)
      return 0;

   if ((control->flags & VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR) != 0u) {
      panvk_video_enc_session_lock(session);
      panvk_video_enc_session_reset(session);
      /* RESET 把每个 DPB 槽的写入尺寸一起清空：参考状态随 RESET 清空，两者一起，
       * 后面的参考核对看不到旧的尺寸。 */
      {
         struct panvk_video_enc_session *enc = session->enc;

         if (enc != NULL)
            memset(enc->slot_written, 0, sizeof(enc->slot_written));
      }
      panvk_video_enc_session_unlock(session);
   }

   if ((control->flags & VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR) ==
          0u ||
       !control->rc_present)
      return 0;

   /* 录制时已被拒的码率记录：不改会话的码率状态，写一行原因（字段、取值与库的原因
    * 码）。 */
   if (control->rc_rejected) {
      static uint32_t count;

      if (p_atomic_inc_return(&count) == 1)
         mesa_logw("panvk: vkCmdControlVideoCodingKHR: session %p: the recorded "
                   "rate control state was refused when it was recorded "
                   "(field=%s value=%" PRIu64 " code=%u (%s)); the session's rate "
                   "control state is not changed",
                   (const void *)session, control->rc_reject_field,
                   control->rc_reject_value, control->rc_reject_code,
                   venc_rc_reason_name(control->rc_reject_code));
      return 0;
   }

   {
      /* 记录里存的是应用给的那一段码率状态（与 struct panvk_video_enc_rc_state 的开头
       * PANVK_VIDEO_ENC_RC_PARAMS_BYTES 字节逐项相同，模型区与会话的进度不在记录里）：
       * 码率配置的换算与 CONTROL 的记录只读这一段。 */
      const struct panvk_video_enc_rc_state *recorded =
         panvk_video_cmd_control_rc(control);
      VENC_RC_CFG cfg;
      VENC_RC_ERROR err;
      enum panvk_video_enc_rc_cfg_result cfg_result;

      /* CONTROL 记录不带编码尺寸（codedExtent 由 vkCmdEncodeVideoKHR 给）：换算与模型
       * 初值按会话的 maxCodedExtent 算——码率段按块计数，必须按真实的编码尺寸；录制
       * 时按能力的最小编码尺寸算的那一份只用于核对参数。 */
      err.Code = VENC_RC_OK;
      err.Field = NULL;
      err.Value = 0;
      memset(&cfg, 0, sizeof(cfg));
      cfg_result = panvk_video_enc_rc_cfg(recorded, session->vk.max_coded.width,
                                          session->vk.max_coded.height, &cfg,
                                          &err);

      panvk_video_enc_session_lock(session);
      if (cfg_result == PANVK_VIDEO_ENC_RC_CFG_REJECTED) {
         static uint32_t rejected;

         if (p_atomic_inc_return(&rejected) == 1)
            mesa_logw("panvk: vkCmdControlVideoCodingKHR: session %p: the rate "
                      "control parameters are refused at the session's "
                      "maxCodedExtent %ux%u (field=%s value=%" PRIu64
                      " code=%u (%s)); the session's rate control state is not "
                      "changed",
                      (const void *)session, session->vk.max_coded.width,
                      session->vk.max_coded.height,
                      err.Field != NULL ? err.Field : "config",
                      (uint64_t)err.Value, err.Code,
                      venc_rc_reason_name(err.Code));
      } else {
         (void)panvk_video_enc_rc_control(
            session, recorded,
            cfg_result == PANVK_VIDEO_ENC_RC_CFG_MODEL ? &cfg : NULL);
      }
      panvk_video_enc_session_unlock(session);
   }

   return 0;
}
