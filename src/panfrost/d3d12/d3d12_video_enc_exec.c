/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VID-D12V
 */

/*
 * 编码记录的执行（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 执行器表里编码记录一行调 d3d12_video_exec_defer，把一条编码记录交给本队列的
 * 工作线程。工作线程在影子上下文上执行一帧：取五块资源的 32 位地址、按码率控制
 * 取本帧的 QP（CBR、VBR 的帧开始与帧结束在编码器对象上，见
 * d3d12_video_enc.h）、调编码库出写表、把写表与用户序号提交到影子上下文、CPU 等
 * 这一次提交、按用户序号经 0xE0A 取回结果、由编码库判定、把一帧的元数据写进
 * 录制时取定的暂存槽。输入副本面与元数据的两次拷贝在录制时已经录进伴随段的命令
 * 缓冲，本文件不录命令。
 *
 * 段的次序：录制时一条编码记录展开为"输入拷贝伴随段（需要时）→ 编码记录 →
 * 元数据伴随段"。执行器按记录次序走：前一段伴随段在主上下文上信号 P、伴随队列
 * 等 P、拷贝、信号 Q，主上下文等 Q；随后的延后段才在主上下文上信号下一段的 P，
 * 工作线程在影子上下文上等这一段的 P。主上下文的信号按次序执行，因此工作线程
 * 等到的 P 已经含前一段的 Q，等价于"工作线程等输入拷贝完成"。元数据段同理：
 * 它等的 P 排在主上下文"等 X"之后，X 由工作线程写完元数据后 CPU 信号。
 *
 * 本文件编在带 PanVK 包含路径的那份库里（与 d3d12_video_queue_panvk.c 相同）：
 * 0xE0A 要读物理设备持有的 kmod 设备，而 kmod 设备在建出物理设备之后不再挂在前端
 * 设备对象上。
 */

#include "d3d12_video_enc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_removed_rules.h"
#include "d3d12_resource.h"
#include "d3d12_video_aux.h"
#include "d3d12_video_deferred.h"
#include "d3d12_video_exec.h"
#include "d3d12_video_res.h"

#include "lib/kmod/pan_wddm_kmod_video.h"

/* 读物理设备的 kmod 一项（struct panvk_physical_device 的 kmod.dev）：
 * panvk_physical_device.h 不定义 PAN_ARCH 就报错。这里取 10，理由与
 * d3d12_video_queue_panvk.c 相同：本文件编在未定义 PAN_ARCH 的那份库里，要读的
 * 字段在 v10、v12、v13 上相同。 */
#ifndef PAN_ARCH
#define PAN_ARCH 10
#endif

#include "panvk_physical_device.h"

/* CPU 等这一次提交的上限：与内核的软件超时同值（2 秒）。超时之后仍发一次 0xE0A
 * 取结果：内核超时收尾时会往结果环写一项。 */
#define D3D12_VIDEO_ENC_SUBMIT_WAIT_MS 2000u

/* 单帧最多编码遍数（参照 MPP max_reenc_times 缺省 1：首遍加最多一次超标重编）。 */
#define D3D12_VIDEO_ENC_MAX_PASSES 2u

/* 一帧的元数据出错时写的错误位。WDK 的 d3d12umddi.h 中
 * D3D12DDI_VIDEO_ENCODER_ENCODE_ERROR_FLAGS_0082_0 只有五个具体原因位（0x1 图像控制
 * 不支持、0x2 子区域布局不支持、0x4 参考帧无效、0x8 重配置不支持、0x10 元数据源
 * 缓冲无效），没有通用的"硬件失败"位；本驱动取 0x1
 * （CODEC_PICTURE_CONTROL_NOT_SUPPORTED）。mesa 对任一非 0 都按失败处理。 */
#define D3D12_VIDEO_ENC_META_ERROR 0x1u

/* 片头改写失败时写进元数据 Reason 的内部码。编码库的结果判定与片头改写各有自己的
 * 原因码、两者都从 0 起，取 0x100 起的一段把后者与前者分开（短名只在日志里）。 */
#define D3D12_VIDEO_ENC_META_REASON_POC2 0x100u

/* 受谓词管的 POC 类型 2 片没有拷进应用码流缓冲时写进元数据 Reason 的内部码，与上
 * 一段分开。 */
#define D3D12_VIDEO_ENC_META_REASON_SLICE_COPY 0x200u

/* 工作线程的载荷：录制时写好的编码记录、本队列的设备与影子上下文的内核句柄。
 * hcontext 在执行这一条记录时从上下文组的只读查询取，应用的指针一概不读。 */
struct d3d12_video_enc_exec_job {
   struct d3d12_video_enc_cmd cmd;
   struct d3d12_device *dev;
   uint64_t hcontext;
};

/* 读设备持有的 kmod 设备：建物理设备之前挂在设备的 kmod_device 一项，之后归物理
 * 设备。单测把假 kmod 设备放进前者。 */
static struct pan_kmod_dev *
enc_exec_kmod_dev(struct d3d12_device *dev)
{
   if (dev == NULL)
      return NULL;
   if (dev->kmod_device != NULL)
      return dev->kmod_device;
   if (dev->physical_device == NULL)
      return NULL;
   return dev->physical_device->kmod.dev;
}

/* 资源的 32 位视频地址加子资源的层偏移。缓冲与视频纹理都收；缓冲的子资源为 0。 */
static int
enc_exec_resource_va(struct d3d12_device *dev, D3D12DDI_HRESOURCE handle,
                     unsigned subresource, uint64_t *out)
{
   struct d3d12_resource *resource =
      (struct d3d12_resource *)handle.pDrvPrivate;
   uint64_t va = 0;

   (void)subresource;
   if (resource == NULL)
      return 0;
   if (FAILED(d3d12_video_res_va32(dev, resource, &va)))
      return 0;
   if (va > 0xFFFFFFFFull)
      return 0;
   *out = va;
   return 1;
}

/* 缓冲的 32 位视频地址（码流缓冲没有子资源与层偏移）。 */
static int
enc_exec_buffer_va(struct d3d12_device *dev, D3D12DDI_HRESOURCE handle,
                   uint64_t *out)
{
   struct d3d12_resource *resource =
      (struct d3d12_resource *)handle.pDrvPrivate;

   return resource != NULL &&
          SUCCEEDED(d3d12_video_res_va32(dev, resource, out)) &&
          *out <= 0xFFFFFFFFull;
}

/* 一帧的 QP：CQP 取序列控制里的两个常数 QP（帧内帧取帧内、P 帧取前向预测）；
 * 绝对 QP 图取录制时算好的全图取值均值（块 QP 由配置块决定，这个值只进片头与
 * 0x0300 的帧 QP）；CBR、VBR 的 QP 由码率控制按帧给出，见 enc_exec_rc_start 的
 * 调用点。 */
static uint32_t
enc_exec_frame_qp(const struct d3d12_video_enc_cmd *cmd, int intra)
{
   if (cmd->rc.mode == VENC_D3D12_RC_ABSOLUTE_QP_MAP)
      return cmd->qpmap_frame_qp;
   if (cmd->rc.mode == VENC_D3D12_RC_CQP)
      return intra ? cmd->rc.cqp_intra : cmd->rc.cqp_inter;
   return cmd->rc.initial_qp;
}

/* 一帧的帧开始：CBR、VBR 交给编码器对象上的码率状态（帧开始按记录里的配置重配
 * 并给出本帧的 QP），CQP 不经码率控制。成功返回 1 并写 *qp 与 *enable（假 = Rc 传
 * 空）；失败写一行原因、返回 0，由调用方把元数据置错误位。 */
static int
enc_exec_rc_start(struct d3d12_video_enc *enc,
                  const struct d3d12_video_enc_cmd *cmd, int intra,
                  VENC_RC_FRAME *frame, uint32_t *qp, int *enable)
{
   VENC_RC_ERROR err;

   *enable = 0;
   if (cmd->rc_enabled == 0u) {
      *qp = enc_exec_frame_qp(cmd, intra);
      return 1;
   }
   if (!d3d12_video_enc_rc_frame_start(enc, cmd, intra, frame, qp, &err)) {
      d3d12_log_once("pfnEncodeFrame", "rate control start",
                     "pfnEncodeFrame: encoder %p heap %p: the rate control "
                     "rejects this frame: code %u (%s), field %s value %llu; the "
                     "frame metadata carries error flag 0x%x",
                     (void *)enc, (void *)cmd->heap, (unsigned)err.Code,
                     venc_rc_reason_name(err.Code),
                     err.Field != NULL ? err.Field : "config",
                     (unsigned long long)err.Value, D3D12_VIDEO_ENC_META_ERROR);
      return 0;
   }
   *enable = 1;
   return 1;
}

/* 第一遍完成后核对是否触发超标重编：仅在开启码率控制且第一遍时判定。 */
static int
enc_exec_rc_reencode(struct d3d12_video_enc *enc,
                     const struct d3d12_video_enc_cmd *cmd,
                     VENC_RC_FRAME *frame, const VENC_RC_RESULT *result,
                     uint32_t *qp, uint64_t seq)
{
   VENC_RC_ERROR err;
   int reencode = 0;

   if (cmd->rc_enabled == 0u)
      return 0;
   if (!d3d12_video_enc_rc_reencode(enc, cmd, frame, result, qp, &reencode,
                                    &err)) {
      d3d12_log_once("pfnEncodeFrame", "rate control reencode",
                     "pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                     "venc_rc_reencode rejects the result: code %u (%s), field "
                     "%s value %llu; keeping the first pass",
                     (void *)enc, (void *)cmd->heap, (unsigned long long)seq,
                     (unsigned)err.Code, venc_rc_reason_name(err.Code),
                     err.Field != NULL ? err.Field : "result",
                     (unsigned long long)err.Value);
      return 0;
   }
   return reencode;
}

/* 一帧的帧结束：把本帧的实际位数与 QP 和交给码率模型（作业失败或结果换算失败的
 * 帧不调，见 enc_exec_rc_skip）。 */
static void
enc_exec_rc_end(struct d3d12_video_enc *enc,
                const struct d3d12_video_enc_cmd *cmd,
                const VENC_RC_FRAME *frame, const VENC_RC_RESULT *result,
                uint64_t seq)
{
   VENC_RC_ERROR err;

   if (cmd->rc_enabled == 0u)
      return;
   if (!d3d12_video_enc_rc_frame_end(enc, cmd, frame, result, &err)) {
      d3d12_log_once("pfnEncodeFrame", "rate control end",
                     "pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                     "venc_rc_frame_end rejects the result: code %u (%s), field "
                     "%s value %llu; the next frame starts from the state before "
                     "this frame",
                     (void *)enc, (void *)cmd->heap, (unsigned long long)seq,
                     (unsigned)err.Code, venc_rc_reason_name(err.Code),
                     err.Field != NULL ? err.Field : "result",
                     (unsigned long long)err.Value);
   }
}

/* 没有走完的帧不进码率模型：帧结束不调，写一行（同一原因只写第一次）。下一帧的
 * 帧开始由此拿到与"上一帧不存在"相同的结果。 */
static void
enc_exec_rc_skip(const struct d3d12_video_enc_cmd *cmd, uint64_t seq,
                 const char *step)
{
   if (cmd->rc_enabled == 0u)
      return;
   d3d12_log_once("pfnEncodeFrame", "rate control skip",
                  "pfnEncodeFrame: encoder %p heap %p user sequence %llu: %s "
                  "failed, the frame is not fed into the rate control model",
                  (void *)cmd->enc, (void *)cmd->heap,
                  (unsigned long long)seq, step);
}

/* ---- 一帧的 ROI 配置块 ------------------------------------------------------ */

/*
 * 一帧的 ROI 配置块：从堆取一槽，按记录里的图生成两块配置块，写屏障，填这一帧的
 * VENC_ROI（两块地址与八个区的上下限）。成功返回 1，写 *roi 与 *slot；失败写一行
 * 原因（对象、堆、用户序号与原因字段）并返回 0，取到的槽已经还回。
 *
 * 两块缓冲在写合并映射里（d3d12_heap_create_embedded 的 L0 描述）：CPU 写完到编码
 * 核读到之间要有写屏障，否则提交之后编码核可能读到尚未合并的写。写屏障只在本函数
 * 写完、提交之前调一次，两遍复用同一槽时不重写。
 *
 * 八个区的上下限取记录里的值（固定 QP 时 0～51）；码率控制开的帧两项为 0，写表取
 * 码率出参的上下限。
 */
static int
enc_exec_roi_begin(const struct d3d12_video_enc_cmd *cmd, uint64_t seq,
                   VENC_ROI *roi, unsigned *slot)
{
   struct d3d12_video_enc_heap *heap = cmd->heap;
   struct d3d12_video_enc_roi_layout layout;
   VENC_ROI_ERROR err;
   void *base_cpu = NULL, *qp_cpu = NULL;
   uint64_t base_va = 0, qp_va = 0, slot_bytes = 0;
   uint32_t code;

   if (!d3d12_video_enc_heap_roi_layout(heap, &layout)) {
      d3d12_log_once("pfnEncodeFrame", "ROI block",
                     "pfnEncodeFrame: encoder %p heap %p user sequence %llu: the "
                     "encoder heap has no ROI configuration block, the frame "
                     "metadata carries error flag 0x%x",
                     (void *)cmd->enc, (void *)heap, (unsigned long long)seq,
                     D3D12_VIDEO_ENC_META_ERROR);
      return 0;
   }
   if (!d3d12_video_enc_heap_roi_acquire(heap, slot, &base_cpu, &qp_cpu,
                                         &base_va, &qp_va, &slot_bytes)) {
      d3d12_log_once("pfnEncodeFrame", "ROI slot",
                     "pfnEncodeFrame: encoder %p heap %p user sequence %llu: ROI "
                     "slot wait timed out after %u ms (the heap has %u slots), the "
                     "frame metadata carries error flag 0x%x",
                     (void *)cmd->enc, (void *)heap, (unsigned long long)seq,
                     D3D12_VIDEO_ENC_ROI_SLOT_WAIT_MS,
                     (unsigned)D3D12_VIDEO_ENC_ROI_SLOTS,
                     D3D12_VIDEO_ENC_META_ERROR);
      return 0;
   }

   memset(&err, 0, sizeof(err));
   code = venc_roi_build(cmd->codec == D3D12_VIDEO_ENC_CODEC_H264
                            ? VENC_ROI_CODEC_H264
                            : VENC_ROI_CODEC_HEVC,
                         cmd->target_width, cmd->target_height, cmd->qpmap,
                         cmd->qpmap_count, cmd->qpmap_absolute, base_cpu,
                         layout.base_bytes, qp_cpu, layout.qp_bytes, &err);
   if (code != VENC_ROI_OK) {
      d3d12_video_enc_heap_roi_release(heap, *slot);
      d3d12_log_once("pfnEncodeFrame", "ROI configuration",
                     "pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                     "venc_roi_build failed: code %u (%s), field %s value %d, "
                     "map index %u, %ux%u with %u entries; the frame metadata "
                     "carries error flag 0x%x",
                     (void *)cmd->enc, (void *)heap, (unsigned long long)seq,
                     code, venc_roi_reason_name(code),
                     err.Field != NULL ? err.Field : "none", (int)err.Value,
                     err.Index, cmd->target_width, cmd->target_height,
                     cmd->qpmap_count, D3D12_VIDEO_ENC_META_ERROR);
      return 0;
   }
   /* 写合并的写入要在提交之前对编码核可见。 */
   MemoryBarrier();

   memset(roi, 0, sizeof(*roi));
   roi->BaseAddr = (uint32_t)base_va;
   roi->QpAddr = (uint32_t)qp_va;
   roi->AreaQpMin = cmd->qpmap_area_min;
   roi->AreaQpMax = cmd->qpmap_area_max;
   d3d12_log_verbose("pfnEncodeFrame: encoder %p heap %p user sequence %llu: ROI "
                     "slot %u of %llu bytes, base 0x%08x and QP block 0x%08x, "
                     "%u entr(ies) %s, area QP %u..%u",
                     (void *)cmd->enc, (void *)heap,
                     (unsigned long long)seq, *slot,
                     (unsigned long long)slot_bytes,
                     (unsigned)roi->BaseAddr, (unsigned)roi->QpAddr,
                     cmd->qpmap_count,
                     cmd->qpmap_absolute ? "absolute" : "relative",
                     (unsigned)roi->AreaQpMin, (unsigned)roi->AreaQpMax);
   return 1;
}

/* ---- 分块计数（内核结果项版本 3） ------------------------------------------ */

/* 0x4100～0x411C 八个分块计数各自的有效位（编码库的寄存器表；内核按原值存，
 * 这里按有效位取）。 */
#define D3D12_VIDEO_ENC_CNT_MASK_P64 0x1FFFFu
#define D3D12_VIDEO_ENC_CNT_MASK_P32 0x7FFFFu
#define D3D12_VIDEO_ENC_CNT_MASK_P16 0x1FFFFFu
#define D3D12_VIDEO_ENC_CNT_MASK_P8  0x7FFFFFu
#define D3D12_VIDEO_ENC_CNT_MASK_I32 0x7FFFFu
#define D3D12_VIDEO_ENC_CNT_MASK_I16 0x1FFFFFu
#define D3D12_VIDEO_ENC_CNT_MASK_I8  0x7FFFFFu
#define D3D12_VIDEO_ENC_CNT_MASK_I4  0x7FFFFFu

/* 一帧的帧内与帧间块数（模块文档的"统计字段的换算"一节）：
 *   - H.264 按宏块计：Intra = I16 + I8 + I4，Inter = 宏块数 − Intra；
 *   - HEVC 按各级编码单元计：Intra = I32 + I16 + I8 + I4，
 *     Inter = P64 + P32 + P16 + P8；
 * 跳过块与两个运动矢量均值恒 0（状态段没有这两项）。内核只回版本 2 时两项写 0
 * 并写一行原因（同一原因只写第一次）：版本 2 的出参只有前 64 字节，没有八个计数。
 * 读不到（res 为空）与出错的帧同样写 0。 */
static void
enc_exec_stats(const struct d3d12_video_enc_cmd *cmd,
               const rkgpu_video_enc_result *res, uint64_t *out_intra,
               uint64_t *out_inter)
{
   uint64_t intra, inter;

   *out_intra = 0u;
   *out_inter = 0u;
   if (res == NULL)
      return;
   if (res->Version < 3u) {
      d3d12_log_once("pfnEncodeFrame", "result version",
                     "pfnEncodeFrame: encoder %p heap %p: the kernel answered the "
                     "encoding result with Version=%u Size=%u: the eight coding "
                     "unit counts need version %u (96 bytes), so "
                     "IntraCodingUnitsCount and InterCodingUnitsCount are 0 for "
                     "this frame",
                     (void *)cmd->enc, (void *)cmd->heap, res->Version,
                     res->Size, (unsigned)RKGPU_VIDEO_ENC_RESULT_VERSION);
      return;
   }
   if (cmd->codec == D3D12_VIDEO_ENC_CODEC_H264) {
      const uint64_t blocks = d3d12_video_enc_rule_qpmap_blocks(
         cmd->target_width, cmd->target_height);

      intra = (uint64_t)(res->PnumI16 & D3D12_VIDEO_ENC_CNT_MASK_I16) +
              (uint64_t)(res->PnumI8 & D3D12_VIDEO_ENC_CNT_MASK_I8) +
              (uint64_t)(res->PnumI4 & D3D12_VIDEO_ENC_CNT_MASK_I4);
      inter = intra < blocks ? blocks - intra : 0u;
   } else {
      intra = (uint64_t)(res->PnumI32 & D3D12_VIDEO_ENC_CNT_MASK_I32) +
              (uint64_t)(res->PnumI16 & D3D12_VIDEO_ENC_CNT_MASK_I16) +
              (uint64_t)(res->PnumI8 & D3D12_VIDEO_ENC_CNT_MASK_I8) +
              (uint64_t)(res->PnumI4 & D3D12_VIDEO_ENC_CNT_MASK_I4);
      inter = (uint64_t)(res->PnumP64 & D3D12_VIDEO_ENC_CNT_MASK_P64) +
              (uint64_t)(res->PnumP32 & D3D12_VIDEO_ENC_CNT_MASK_P32) +
              (uint64_t)(res->PnumP16 & D3D12_VIDEO_ENC_CNT_MASK_P16) +
              (uint64_t)(res->PnumP8 & D3D12_VIDEO_ENC_CNT_MASK_P8);
   }
   *out_intra = intra;
   *out_inter = inter;
   d3d12_log_verbose("pfnEncodeFrame: encoder %p heap %p: coding unit counts, "
                     "raw 0x4100..0x411C %u %u %u %u %u %u %u %u, intra %llu, "
                     "inter %llu",
                     (void *)cmd->enc, (void *)cmd->heap, res->PnumP64,
                     res->PnumP32, res->PnumP16, res->PnumP8, res->PnumI32,
                     res->PnumI16, res->PnumI8, res->PnumI4,
                     (unsigned long long)intra, (unsigned long long)inter);
}

/* 一帧元数据写进暂存槽。res 为空时九个原值与八个分块计数写 0；error 为真时错误位
 * 置 1、字节数、平均 QP 与两项计数写 0。帧内与帧间块数由 enc_exec_stats 按结果项
 * 的版本与编码标准换算，跳过块与两个运动矢量均值恒 0。 */
static void
enc_exec_write_metadata(const struct d3d12_video_enc_cmd *cmd, uint32_t verdict,
                        uint32_t reason, int error, uint32_t bytes,
                        uint32_t average_qp, const rkgpu_video_enc_result *res,
                        uint64_t seq)
{
   struct d3d12_video_enc_metadata meta;
   uint64_t intra = 0u, inter = 0u;

   if (!error)
      enc_exec_stats(cmd, res, &intra, &inter);
   memset(&meta, 0, sizeof(meta));
   meta.EncodeErrorFlags = error ? D3D12_VIDEO_ENC_META_ERROR : 0u;
   meta.AverageQP = error ? 0u : average_qp;
   meta.IntraCodingUnitsCount = intra;
   meta.InterCodingUnitsCount = inter;
   meta.SkipCodingUnitsCount = 0u;
   meta.AverageMotionEstimationXDirection = 0u;
   meta.AverageMotionEstimationYDirection = 0u;
   meta.EncodedBitstreamWrittenBytesCount = error ? 0u : bytes;
   meta.WrittenSubregionsCount = 1u;
   meta.SubregionSize = error ? 0u : bytes;
   meta.SubregionStartOffset = 0u;
   meta.SubregionHeaderSize = 0u;
   meta.Verdict = verdict;
   meta.Reason = reason;
   meta.UserSeq = seq;
   if (res != NULL) {
      meta.Raw[0] = res->Status;
      meta.Raw[1] = res->BsBytes;
      meta.Raw[2] = res->BsHigh;
      meta.Raw[3] = res->SseLow;
      meta.Raw[4] = res->QpSum;
      meta.Raw[5] = res->EncState;
      meta.Raw[6] = res->BsPtr;
      meta.Raw[7] = res->BusStatus;
      meta.Raw[8] = res->Slices;
   }
   if (cmd->meta_slot_cpu != NULL)
      memcpy(cmd->meta_slot_cpu, &meta, sizeof(meta));
}

/* 一次失败：写一行对象、字段与取值（同一原因只写第一次），把错误位写进元数据。
 * 不置列表错误，也不让工作线程停下：本段仍然信号 X。 */
static void
enc_exec_fail(const struct d3d12_video_enc_cmd *cmd, const char *step,
              HRESULT hr, uint32_t verdict, uint32_t reason,
              const rkgpu_video_enc_result *res, uint64_t seq)
{
   d3d12_log_once("pfnEncodeFrame", step,
                  "pfnEncodeFrame: encoder %p heap %p user sequence %llu: %s "
                  "failed: HRESULT 0x%08lx, verdict %u, reason code %u; the "
                  "frame metadata carries error flag 0x%x",
                  (void *)cmd->enc, (void *)cmd->heap,
                  (unsigned long long)seq, step, (unsigned long)hr, verdict,
                  reason, D3D12_VIDEO_ENC_META_ERROR);
   enc_exec_write_metadata(cmd, verdict, reason, 1, 0u, 0u, res, seq);
}

/* 向影子上下文提交一次写表、等待栅栏并经 0xE0A 读回状态段（H.264 与 HEVC 共用）。
 * 成功返回 1；任一步失败时记录原因、写入错误元数据、跳过码率帧结束并返回 0。 */
static int
enc_exec_submit_and_read(struct d3d12_video_worker *w,
                         const struct d3d12_video_enc_exec_job *job,
                         RKG_VID_SUB_ENC_PRIV *priv, uint64_t seq,
                         struct pan_kmod_dev *kmod,
                         rkgpu_video_enc_result *res)
{
   const struct d3d12_video_enc_cmd *cmd = &job->cmd;
   uint64_t fence = 0;
   int32_t nt = 0;
   HRESULT hr;

   priv->UserSeq = seq;
   hr = d3d12_video_worker_submit(
      w, D3D12_VIDEO_ROLE_SHADOW_MAIN, (const RKG_VID_SUB_PRIV *)priv,
      (uint32_t)sizeof(*priv), cmd->frame_num, "encode frame", &fence);
   if (FAILED(hr)) {
      enc_exec_fail(cmd, "submit", hr, 0u, 0u, NULL, seq);
      enc_exec_rc_skip(cmd, seq, "submit");
      if (hr == DXGI_ERROR_DEVICE_REMOVED)
         d3d12_device_mark_removed(job->dev, "encode frame submit", hr);
      return 0;
   }

   hr = d3d12_video_worker_cpu_wait(w, D3D12_VIDEO_FENCE_JOB_SHADOW_MAIN, fence,
                                    D3D12_VIDEO_ENC_SUBMIT_WAIT_MS);
   if (hr == DXGI_ERROR_DEVICE_REMOVED) {
      enc_exec_fail(cmd, "wait fence", hr, 0u, 0u, NULL, seq);
      enc_exec_rc_skip(cmd, seq, "wait fence");
      d3d12_device_mark_removed(job->dev, "encode frame wait", hr);
      return 0;
   }
   /* 超时仍读取一次结果：内核的软件超时路径会在结果环写入一项。 */
   memset(res, 0, sizeof(*res));
   if (pan_wddm_kmod_video_enc_result(kmod, job->hcontext, seq, res, &nt) != 0) {
      enc_exec_fail(cmd, "0xE0A result", E_FAIL,
                    hr == DXGI_ERROR_WAIT_TIMEOUT ? 3u : 0u, 0u, NULL, seq);
      enc_exec_rc_skip(cmd, seq, "result read");
      return 0;
   }
   if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
      d3d12_log_once("pfnEncodeFrame", "wait timeout",
                     "pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                     "CPU wait timed out after %u ms, the result verdict is %u",
                     (void *)cmd->enc, (void *)cmd->heap,
                     (unsigned long long)seq, D3D12_VIDEO_ENC_SUBMIT_WAIT_MS,
                     res->Verdict);
   }
   return 1;
}

/* venc_h264_slice_poc2 在主机内存上做：src、dst 是暂存块的 CPU 映射（写合并、不经
 * 缓存），改写逐位读写，直接在映射上做每字节要多次不经缓存的读。这里把 src 整段拷进
 * 主机内存，改写写进主机内存，通过后把结果整段拷到 dst。主机内存分配失败时退回在
 * 映射上直接改写（结果相同，只是慢）。参数与返回值同 venc_h264_slice_poc2。 */
static uint32_t
enc_exec_poc2_on_host(const VENC_H264_PS *ps, const uint8_t *src,
                      uint32_t src_len, uint8_t *dst, uint32_t dst_cap,
                      uint32_t *dst_len, const VENC_H264_REFMARK *want,
                      VENC_H264_POC2_ERROR *err)
{
   uint8_t *host = malloc((size_t)src_len + (size_t)dst_cap);
   uint32_t code;

   if (host == NULL)
      return venc_h264_slice_poc2(ps, src, src_len, dst, dst_cap, dst_len, want,
                                  err);
   memcpy(host, src, src_len);
   code = venc_h264_slice_poc2(ps, host, src_len, host + src_len, dst_cap,
                               dst_len, want, err);
   if (code == VENC_H264_POC2_OK)
      memcpy(dst, host + src_len, *dst_len);
   free(host);
   return code;
}

/* 一帧的 H.264 执行。成功返回 S_OK，失败也返回 S_OK（元数据已写，X 仍然信号）。 */
static HRESULT
enc_exec_h264(struct d3d12_video_worker *w,
              const struct d3d12_video_enc_exec_job *job, uint64_t seq,
              struct pan_kmod_dev *kmod)
{
   const struct d3d12_video_enc_cmd *cmd = &job->cmd;
   const struct d3d12_video_enc_heap *heap = cmd->heap;
   const VENC_D3D12_H264_CONFIG *config =
      d3d12_video_enc_h264_config(cmd->enc);
   const struct d3d12_video_enc_block *poc2_block = NULL;
   struct d3d12_video_enc_input_layout input_layout;
   struct d3d12_video_enc_recon_layout recon;
   struct d3d12_video_res_layout input_source;
   VENC_H264_LAYOUT layout;
   VENC_H264_PS ps;
   VENC_H264_OUT out;
   VENC_H264_ENCODE_EXT enc;
   VENC_H264_BUILD_ERROR build_err;
   VENC_H264_FINISH_ERROR finish_err;
   VENC_RC_RESULT rc_result;
   VENC_RC_FRAME rc_frame;
   VENC_H264_STATUS status;
   RKG_VID_SUB_ENC_PRIV priv;
   rkgpu_video_enc_result res;
   struct d3d12_resource *bitstream;
   const D3D12DDIARG_CREATERESOURCE_0109 *bitstream_desc;
   uint64_t input_va = 0, recon_va = 0, ref_va = 0, stream_va = 0;
   uint64_t src_luma, src_chroma, src_stride, recn_write, thumb_write;
   uint64_t recn_ref = 0, thumb_ref = 0;
   uint64_t slice;
   uint64_t poc2_half = 0;
   uint32_t stream_cap, qp;
   int idr, intra;
   int rc_on = 0;
   int poc2 = 0;
   unsigned pass;
   uint32_t code = VENC_H264_FINISH_OK;
   uint32_t average_qp = 0;
   VENC_ROI roi;
   unsigned roi_slot = 0;
   int roi_taken = 0;

   if (config == NULL) {
      enc_exec_fail(cmd, "encoder configuration", E_FAIL, 0u, 0u, NULL, seq);
      return S_OK;
   }
   if (!d3d12_video_enc_heap_input_layout(heap, &input_layout) ||
       !d3d12_video_enc_heap_recon_layout(heap, &recon)) {
      enc_exec_fail(cmd, "heap layout", E_FAIL, 0u, 0u, NULL, seq);
      return S_OK;
   }
   /* 帧内帧（IDR 与 I）不读参考、取帧内 QP；只有 IDR 必然作参考。 */
   idr = cmd->frame.h264.FrameType == VENC_H264_FRAME_IDR;
   intra = venc_frame_is_intra(cmd->frame.h264.FrameType) != 0u;

   if (cmd->input_direct) {
      input_source = cmd->input_layout;
      if (!enc_exec_resource_va(job->dev, cmd->input, cmd->input_subresource,
                                &input_va)) {
         enc_exec_fail(cmd, "input address", E_FAIL, 0u, 0u, NULL, seq);
         return S_OK;
      }
      input_va += (uint64_t)cmd->input_subresource * input_source.array_stride;
      src_luma = input_va + input_source.plane_offset[0];
      src_chroma = input_va + input_source.plane_offset[1];
      src_stride = input_source.row_pitch;
   } else {
      const struct d3d12_video_enc_block *block =
         d3d12_video_enc_heap_input_block(heap);

      if (block == NULL) {
         enc_exec_fail(cmd, "input copy block", E_FAIL, 0u, 0u, NULL, seq);
         return S_OK;
      }
      src_luma = block->va32;
      src_chroma = block->va32 + input_layout.chroma_start;
      src_stride = input_layout.stride;
   }

   slice = 0;
   if (cmd->recon.pDrvPrivate == NULL && cmd->used_as_reference == 0u) {
      if (!d3d12_video_enc_heap_scratch_recon_va(heap, &recon_va)) {
         enc_exec_fail(cmd, "scratch reconstructed picture address", E_FAIL,
                       0u, 0u, NULL, seq);
         return S_OK;
      }
   } else {
      struct d3d12_resource *recon_res =
         (struct d3d12_resource *)cmd->recon.pDrvPrivate;
      struct d3d12_video_res_layout layout_res;

      if (!enc_exec_resource_va(job->dev, cmd->recon, cmd->recon_subresource,
                                &recon_va)) {
         enc_exec_fail(cmd, "reconstructed picture address", E_FAIL, 0u, 0u,
                       NULL, seq);
         return S_OK;
      }
      /* 单层资源的层距为 0；多层时重建帧区在每一层里各一份。 */
      if (recon_res != NULL && d3d12_video_res_layout_get(recon_res, &layout_res))
         slice = (uint64_t)cmd->recon_subresource * layout_res.array_stride;
   }
   recn_write = recon_va + slice + recon.fbc_header_offset;
   thumb_write = recon_va + slice + recon.thumbnail_offset;

   if (!intra) {
      struct d3d12_resource *ref =
         (struct d3d12_resource *)cmd->reference.pDrvPrivate;
      struct d3d12_video_res_layout ref_layout;

      if (!enc_exec_resource_va(job->dev, cmd->reference,
                                cmd->reference_subresource, &ref_va)) {
         enc_exec_fail(cmd, "reference picture address", E_FAIL, 0u, 0u, NULL,
                       seq);
         return S_OK;
      }
      slice = 0;
      if (ref != NULL && d3d12_video_res_layout_get(ref, &ref_layout))
         slice = (uint64_t)cmd->reference_subresource * ref_layout.array_stride;
      recn_ref = ref_va + slice + recon.fbc_header_offset;
      thumb_ref = ref_va + slice + recon.thumbnail_offset;
   }

   bitstream = (struct d3d12_resource *)cmd->bitstream.pDrvPrivate;
   bitstream_desc = d3d12_resource_desc(bitstream);
   if (bitstream_desc == NULL || cmd->bitstream_offset >= bitstream_desc->Width ||
       !enc_exec_buffer_va(job->dev, cmd->bitstream, &stream_va)) {
      enc_exec_fail(cmd, "bitstream address", E_FAIL, 0u, 0u, NULL, seq);
      return S_OK;
   }
   stream_cap = (uint32_t)(bitstream_desc->Width - cmd->bitstream_offset);

   /* POC 类型 2：编码核按 POC 类型 0 写片头（venc_h264.h 的片头改写一节），本帧的
    * 片先进堆内暂存的前半，改写到后半之后再拷进应用的码流缓冲。前半的容量取"暂存
    * 一半"与"应用码流余量"的较小者：改写后的片不得长过它，拷回应用的字节数因此
    * 落在应用给出的区间之内。同一堆的各帧共用这一块，先后由段栅栏保证：本帧的拷回
    * 排在主上下文等本段的 X 之后，下一帧的编码核写前半排在它之后（见文件头"段的
    * 次序"）。 */
   poc2 = cmd->ps.h264.PocType == 2u;
   if (poc2) {
      poc2_block = d3d12_video_enc_heap_poc2_block(heap);
      poc2_half = input_layout.face_bytes;
      if (poc2_block == NULL || poc2_block->cpu == NULL ||
          poc2_block->va32 == 0 || poc2_half == 0u) {
         enc_exec_fail(cmd, "POC type 2 staging", E_FAIL, 0u, 0u, NULL, seq);
         return S_OK;
      }
      if (poc2_half < (uint64_t)stream_cap)
         stream_cap = (uint32_t)poc2_half;
   }

   if (venc_h264_layout(cmd->target_width, cmd->target_height,
                        cmd->ps.h264.Profile, (uint32_t)src_stride, &layout,
                        NULL) != VENC_H264_LAYOUT_OK) {
      enc_exec_fail(cmd, "input layout", E_FAIL, 0u, 0u, NULL, seq);
      return S_OK;
   }
   qp = enc_exec_frame_qp(cmd, intra);
   memset(&rc_frame, 0, sizeof(rc_frame));
   if (!enc_exec_rc_start(cmd->enc, cmd, intra, &rc_frame, &qp, &rc_on)) {
      enc_exec_fail(cmd, "rate control", E_FAIL, 0u, 0u, NULL, seq);
      return S_OK;
   }

   /* 带 QP 图的一帧：取一槽 ROI 配置块、生成两块、写屏障。取不到槽或图被拒时这一帧
    * 按作业失败处理，不提交。 */
   memset(&roi, 0, sizeof(roi));
   if (cmd->qpmap_count != 0u) {
      if (!enc_exec_roi_begin(cmd, seq, &roi, &roi_slot)) {
         enc_exec_write_metadata(cmd, 0u, 0u, 1, 0u, 0u, NULL, seq);
         enc_exec_rc_skip(cmd, seq, "ROI configuration");
         return S_OK;
      }
      roi_taken = 1;
   }

   for (pass = 0u; pass < D3D12_VIDEO_ENC_MAX_PASSES; ++pass) {
      memset(&ps, 0, sizeof(ps));
      memset(&out, 0, sizeof(out));
      memset(&priv, 0, sizeof(priv));
      memset(&enc, 0, sizeof(enc));
      enc.Width = cmd->target_width;
      enc.Height = cmd->target_height;
      enc.Ps = &cmd->ps.h264;
      enc.FrameType = cmd->frame.h264.FrameType;
      /* 码流规范要求 IDR 片的 nal_ref_idc 非零，编码库对 IDR 帧的 NonRef=1 按帧类型
       * 拒绝；未置 USED_AS_REFERENCE_PICTURE 的 IDR 帧仅将重建帧写入堆内临时区，写表
       * 的 NonRef 仍取 0。 */
      enc.NonRef = idr ? 0u : cmd->frame.h264.NonRef;
      enc.Qp = qp;
      enc.DeblockIdc = config->DisableDeblockingFilterConfig;
      enc.FrameNum = cmd->frame.h264.FrameNum;
      enc.Poc = cmd->frame.h264.Poc;
      enc.IdrPicId = cmd->frame.h264.IdrPicId;
      enc.SrcLuma = (uint32_t)src_luma;
      enc.SrcChroma = (uint32_t)src_chroma;
      enc.SrcStride = (uint32_t)src_stride;
      enc.RecnWrite = (uint32_t)recn_write;
      enc.ThumbWrite = (uint32_t)thumb_write;
      enc.RecnRef = (uint32_t)recn_ref;
      enc.ThumbRef = (uint32_t)thumb_ref;
      /* POC 类型 2 时编码核写暂存前半（地址即块起点），其余写应用码流缓冲的
       * Offset 处。 */
      enc.Stream = poc2 ? (uint32_t)poc2_block->va32
                        : (uint32_t)(stream_va + cmd->bitstream_offset);
      enc.StreamCap = stream_cap;
      enc.ResvStart = 0;
      enc.ResvSize = 0;
      enc.Layout = &layout;
      enc.PsOut = &ps;
      enc.Priv = (VENC_WTAB_PRIV *)&priv.Table;
      enc.Rc = rc_on ? &rc_frame : NULL;
      enc.Roi = roi_taken ? &roi : NULL;
      enc.RefMark = &cmd->frame.h264.RefMark;

      code = venc_h264_build_ext(&enc, &out, &build_err);
      if (code != VENC_H264_BUILD_OK) {
         d3d12_log_once("pfnEncodeFrame", "h264 build",
                        "pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                        "venc_h264_build_ext failed: code %u (%s), field %s value "
                        "%u; the frame metadata carries error flag 0x%x",
                        (void *)cmd->enc, (void *)cmd->heap,
                        (unsigned long long)seq, code,
                        venc_h264_build_reason_name(code),
                        build_err.Field != NULL ? build_err.Field : "none",
                        build_err.Value, D3D12_VIDEO_ENC_META_ERROR);
         enc_exec_rc_skip(cmd, seq, "build");
         enc_exec_write_metadata(cmd, 0u, code, 1, 0u, 0u, NULL, seq);
         goto roi_done;
      }

      if (!enc_exec_submit_and_read(w, job, &priv, seq, kmod, &res))
         goto roi_done;

      memset(&status, 0, sizeof(status));
      status.Status = res.Status;
      status.StreamBytes = res.BsBytes;
      status.WritePtr = res.BsPtr;
      status.StreamCap = stream_cap;
      code = venc_h264_finish_ext(&status, &out, &finish_err);
      if (code != VENC_H264_FINISH_OK) {
         d3d12_log_once("pfnEncodeFrame", "h264 finish",
                        "pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                        "venc_h264_finish_ext failed: code %u (%s), field %s value "
                        "%u, verdict %u; the frame metadata carries error flag 0x%x",
                        (void *)cmd->enc, (void *)cmd->heap,
                        (unsigned long long)seq, code,
                        venc_h264_finish_reason_name(code),
                        finish_err.Field != NULL ? finish_err.Field : "none",
                        finish_err.Value, res.Verdict,
                        D3D12_VIDEO_ENC_META_ERROR);
         enc_exec_write_metadata(cmd, res.Verdict, code, 1, 0u, 0u, &res, seq);
         enc_exec_rc_skip(cmd, seq, "finish");
         goto roi_done;
      }

      /* POC 类型 2：把编码核按 POC 类型 0 写出的片改写成 POC 类型 2 的片头，放暂存
       * 后半；元数据的字节数与码率的实际位数均取改写后的长度。 */
      if (poc2) {
         VENC_H264_POC2_ERROR poc2_err;
         uint32_t dst_len = 0;
         uint32_t kernel_bytes = out.FrameBytes;
         uint32_t rewritten;

         rewritten = enc_exec_poc2_on_host(&ps, (const uint8_t *)poc2_block->cpu,
                                           kernel_bytes,
                                           (uint8_t *)poc2_block->cpu +
                                              (size_t)poc2_half,
                                           stream_cap, &dst_len,
                                           &cmd->frame.h264.RefMark, &poc2_err);

         if (rewritten != VENC_H264_POC2_OK) {
            if (rewritten == VENC_H264_POC2_REJ_REFMARK) {
               d3d12_log_once(
                  "pfnEncodeFrame", "h264 POC type 2 refmark",
                  "pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                  "venc_h264_slice_poc2 failed: code %u (%s), field %s expected "
                  "%u actual %u; the encoder wrote %u bytes into the %llu byte "
                  "staging half, the rewritten slice capacity is %u bytes; the "
                  "frame metadata carries error flag 0x%x",
                  (void *)cmd->enc, (void *)cmd->heap, (unsigned long long)seq,
                  rewritten, venc_h264_poc2_reason_name(rewritten),
                  poc2_err.Field != NULL ? poc2_err.Field : "none",
                  poc2_err.Expected, poc2_err.Value, kernel_bytes,
                  (unsigned long long)poc2_half, stream_cap,
                  D3D12_VIDEO_ENC_META_ERROR);
            } else {
               d3d12_log_once(
                  "pfnEncodeFrame", "h264 POC type 2 rewrite",
                  "pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                  "venc_h264_slice_poc2 failed: code %u (%s), field %s value %u; "
                  "the encoder wrote %u bytes into the %llu byte staging half, "
                  "the rewritten slice capacity is %u bytes; the frame metadata "
                  "carries error flag 0x%x",
                  (void *)cmd->enc, (void *)cmd->heap, (unsigned long long)seq,
                  rewritten, venc_h264_poc2_reason_name(rewritten),
                  poc2_err.Field != NULL ? poc2_err.Field : "none",
                  poc2_err.Value, kernel_bytes, (unsigned long long)poc2_half,
                  stream_cap, D3D12_VIDEO_ENC_META_ERROR);
            }
            enc_exec_write_metadata(
               cmd, res.Verdict, D3D12_VIDEO_ENC_META_REASON_POC2 + rewritten, 1,
               0u, 0u, &res, seq);
            enc_exec_rc_skip(cmd, seq, "slice header rewrite");
            goto roi_done;
         }
         out.FrameBytes = dst_len;
         d3d12_log_verbose("pfnEncodeFrame: encoder %p heap %p user sequence "
                           "%llu: POC type 2 slice rewritten, %u bytes from the "
                           "encoder, %u bytes after the rewrite, capacity %u",
                           (void *)cmd->enc, (void *)cmd->heap,
                           (unsigned long long)seq, kernel_bytes, dst_len,
                           stream_cap);
      }

      memset(&rc_result, 0, sizeof(rc_result));
      code = venc_h264_rc_result(&out, &ps, res.QpSum, &rc_result, NULL);
      if (pass + 1u < D3D12_VIDEO_ENC_MAX_PASSES && rc_on &&
          code == VENC_H264_FINISH_OK &&
          enc_exec_rc_reencode(cmd->enc, cmd, &rc_frame, &rc_result, &qp, seq)) {
         if (FAILED(d3d12_video_worker_next_seq(w, &seq))) {
            enc_exec_fail(cmd, "user sequence", E_FAIL, 0u, 0u, NULL, seq);
            enc_exec_rc_skip(cmd, seq, "user sequence");
            goto roi_done;
         }
         continue;
      }
      break;
   }

   if (code == VENC_H264_FINISH_OK && rc_result.QpBlocks != 0u)
      average_qp = (res.QpSum + rc_result.QpBlocks / 2u) / rc_result.QpBlocks;
   if (cmd->rc_enabled != 0u) {
      if (code == VENC_H264_FINISH_OK)
         enc_exec_rc_end(cmd->enc, cmd, &rc_frame, &rc_result, seq);
      else
         enc_exec_rc_skip(cmd, seq, "result conversion");
   }

   enc_exec_write_metadata(cmd, res.Verdict, 0u, 0, out.FrameBytes, average_qp,
                           &res, seq);
   d3d12_log_verbose("pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                     "frame done, %u bytes, average QP %u, verdict %u",
                     (void *)cmd->enc, (void *)cmd->heap,
                     (unsigned long long)seq, out.FrameBytes, average_qp,
                     res.Verdict);

roi_done:
   if (roi_taken)
      d3d12_video_enc_heap_roi_release(cmd->heap, roi_slot);
   return S_OK;
}

/* 一帧的 HEVC 执行，步骤与 H.264 相同，差别在库的入口与三块重建帧地址。 */
static HRESULT
enc_exec_hevc(struct d3d12_video_worker *w,
              const struct d3d12_video_enc_exec_job *job, uint64_t seq,
              struct pan_kmod_dev *kmod)
{
   const struct d3d12_video_enc_cmd *cmd = &job->cmd;
   struct d3d12_video_enc_input_layout input_layout;
   struct d3d12_video_enc_recon_layout recon;
   struct d3d12_video_res_layout input_source;
   VENC_H265_LAYOUT layout;
   VENC_H265_PS ps;
   VENC_H265_OUT out;
   VENC_H265_ENCODE_EXT enc;
   VENC_H265_BUILD_ERROR build_err;
   VENC_H265_FINISH_ERROR finish_err;
   VENC_RC_RESULT rc_result;
   VENC_RC_FRAME rc_frame;
   VENC_H265_STATUS status;
   RKG_VID_SUB_ENC_PRIV priv;
   rkgpu_video_enc_result res;
   struct d3d12_resource *bitstream;
   const D3D12DDIARG_CREATERESOURCE_0109 *bitstream_desc;
   uint64_t input_va = 0, recon_va = 0, ref_va = 0, stream_va = 0;
   uint64_t src_luma, src_chroma, src_stride, recn_write, thumb_write, cmv_write;
   uint64_t recn_ref = 0, thumb_ref = 0, cmv_ref = 0;
   uint64_t slice;
   uint32_t stream_cap, qp;
   int idr, intra;
   int rc_on = 0;
   unsigned pass;
   uint32_t code = VENC_H265_FINISH_OK;
   uint32_t average_qp = 0;
   VENC_ROI roi;
   unsigned roi_slot = 0;
   int roi_taken = 0;

   if (!d3d12_video_enc_heap_input_layout(cmd->heap, &input_layout) ||
       !d3d12_video_enc_heap_recon_layout(cmd->heap, &recon)) {
      enc_exec_fail(cmd, "heap layout", E_FAIL, 0u, 0u, NULL, seq);
      return S_OK;
   }
   idr = cmd->frame.hevc.FrameType == VENC_H265_FRAME_IDR;
   intra = venc_frame_is_intra(cmd->frame.hevc.FrameType) != 0u;

   /* P 帧的参考必须还在解码图像缓冲里（H.265 8.3.2），否则编出的码流不成立：
    * 例如 CRA 之后参考 CRA 之前的图，或参考不作参考的帧。按执行次序核。 */
   {
      VENC_D3D12_HEVC_DPB dpb;
      VENC_D3D12_ERROR ref_err;

      memset(&dpb, 0, sizeof(dpb));
      memset(&ref_err, 0, sizeof(ref_err));
      if (!d3d12_video_enc_hevc_ref_check(cmd->enc, &cmd->frame.hevc, &dpb,
                                          &ref_err)) {
         d3d12_log_once("pfnEncodeFrame", "hevc reference",
                        "pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                        "the P frame (POC %u) references %s=%u (%s), which is no "
                        "longer in the decoded picture buffer: the pictures that "
                        "can be referenced are %u (POC %u, %u); the frame "
                        "metadata carries error flag 0x%x",
                        (void *)cmd->enc, (void *)cmd->heap,
                        (unsigned long long)seq, cmd->frame.hevc.Poc,
                        ref_err.Field != NULL ? ref_err.Field : "none",
                        ref_err.Value, venc_d3d12_reason_name(ref_err.Code),
                        dpb.Count, dpb.Poc[0], dpb.Poc[1],
                        D3D12_VIDEO_ENC_META_ERROR);
         enc_exec_write_metadata(cmd, 0u, ref_err.Code, 1, 0u, 0u, NULL, seq);
         return S_OK;
      }
   }

   if (cmd->input_direct) {
      input_source = cmd->input_layout;
      if (!enc_exec_resource_va(job->dev, cmd->input, cmd->input_subresource,
                                &input_va)) {
         enc_exec_fail(cmd, "input address", E_FAIL, 0u, 0u, NULL, seq);
         return S_OK;
      }
      input_va += (uint64_t)cmd->input_subresource * input_source.array_stride;
      src_luma = input_va + input_source.plane_offset[0];
      src_chroma = input_va + input_source.plane_offset[1];
      src_stride = input_source.row_pitch;
   } else {
      const struct d3d12_video_enc_block *block =
         d3d12_video_enc_heap_input_block(cmd->heap);

      if (block == NULL) {
         enc_exec_fail(cmd, "input copy block", E_FAIL, 0u, 0u, NULL, seq);
         return S_OK;
      }
      src_luma = block->va32;
      src_chroma = block->va32 + input_layout.chroma_start;
      src_stride = input_layout.stride;
   }

   slice = 0;
   if (cmd->recon.pDrvPrivate == NULL && cmd->used_as_reference == 0u) {
      if (!d3d12_video_enc_heap_scratch_recon_va(cmd->heap, &recon_va)) {
         enc_exec_fail(cmd, "scratch reconstructed picture address", E_FAIL,
                       0u, 0u, NULL, seq);
         return S_OK;
      }
   } else {
      struct d3d12_resource *recon_res =
         (struct d3d12_resource *)cmd->recon.pDrvPrivate;
      struct d3d12_video_res_layout layout_res;

      if (!enc_exec_resource_va(job->dev, cmd->recon, cmd->recon_subresource,
                                &recon_va)) {
         enc_exec_fail(cmd, "reconstructed picture address", E_FAIL, 0u, 0u,
                       NULL, seq);
         return S_OK;
      }
      if (recon_res != NULL && d3d12_video_res_layout_get(recon_res, &layout_res))
         slice = (uint64_t)cmd->recon_subresource * layout_res.array_stride;
   }
   recn_write = recon_va + slice + recon.fbc_header_offset;
   thumb_write = recon_va + slice + recon.thumbnail_offset;
   cmv_write = recon_va + slice + recon.colocated_mv_offset;

   if (!intra) {
      struct d3d12_resource *ref =
         (struct d3d12_resource *)cmd->reference.pDrvPrivate;
      struct d3d12_video_res_layout ref_layout;

      if (!enc_exec_resource_va(job->dev, cmd->reference,
                                cmd->reference_subresource, &ref_va)) {
         enc_exec_fail(cmd, "reference picture address", E_FAIL, 0u, 0u, NULL,
                       seq);
         return S_OK;
      }
      slice = 0;
      if (ref != NULL && d3d12_video_res_layout_get(ref, &ref_layout))
         slice = (uint64_t)cmd->reference_subresource * ref_layout.array_stride;
      recn_ref = ref_va + slice + recon.fbc_header_offset;
      thumb_ref = ref_va + slice + recon.thumbnail_offset;
      cmv_ref = ref_va + slice + recon.colocated_mv_offset;
   }

   bitstream = (struct d3d12_resource *)cmd->bitstream.pDrvPrivate;
   bitstream_desc = d3d12_resource_desc(bitstream);
   if (bitstream_desc == NULL || cmd->bitstream_offset >= bitstream_desc->Width ||
       !enc_exec_buffer_va(job->dev, cmd->bitstream, &stream_va)) {
      enc_exec_fail(cmd, "bitstream address", E_FAIL, 0u, 0u, NULL, seq);
      return S_OK;
   }
   stream_cap = (uint32_t)(bitstream_desc->Width - cmd->bitstream_offset);

   if (venc_h265_layout(cmd->target_width, cmd->target_height,
                        VENC_H265_PROFILE_MAIN, (uint32_t)src_stride, &layout,
                        NULL) != VENC_H265_LAYOUT_OK) {
      enc_exec_fail(cmd, "input layout", E_FAIL, 0u, 0u, NULL, seq);
      return S_OK;
   }
   qp = enc_exec_frame_qp(cmd, intra);
   memset(&rc_frame, 0, sizeof(rc_frame));
   if (!enc_exec_rc_start(cmd->enc, cmd, intra, &rc_frame, &qp, &rc_on)) {
      enc_exec_fail(cmd, "rate control", E_FAIL, 0u, 0u, NULL, seq);
      return S_OK;
   }

   /* 带 QP 图的一帧：取一槽 ROI 配置块、生成两块、写屏障。取不到槽或图被拒时这一帧
    * 按作业失败处理，不提交。 */
   memset(&roi, 0, sizeof(roi));
   if (cmd->qpmap_count != 0u) {
      if (!enc_exec_roi_begin(cmd, seq, &roi, &roi_slot)) {
         enc_exec_write_metadata(cmd, 0u, 0u, 1, 0u, 0u, NULL, seq);
         enc_exec_rc_skip(cmd, seq, "ROI configuration");
         return S_OK;
      }
      roi_taken = 1;
   }

   for (pass = 0u; pass < D3D12_VIDEO_ENC_MAX_PASSES; ++pass) {
      memset(&ps, 0, sizeof(ps));
      memset(&out, 0, sizeof(out));
      memset(&priv, 0, sizeof(priv));
      memset(&enc, 0, sizeof(enc));
      enc.Width = cmd->target_width;
      enc.Height = cmd->target_height;
      enc.Ps = &cmd->ps.hevc;
      enc.FrameType = cmd->frame.hevc.FrameType;
      /* HEVC IDR 的写表同样要求 NonRef 为 0，未作后续参考的 IDR 帧重建输出已导向堆内
       * 临时重建帧区。 */
      enc.NonRef = idr ? 0u : cmd->frame.hevc.NonRef;
      enc.Qp = qp;
      enc.Poc = cmd->frame.hevc.Poc;
      enc.RefPoc = cmd->frame.hevc.RefPoc;
      enc.SrcLuma = (uint32_t)src_luma;
      enc.SrcChroma = (uint32_t)src_chroma;
      enc.SrcStride = (uint32_t)src_stride;
      enc.RecnWrite = (uint32_t)recn_write;
      enc.ThumbWrite = (uint32_t)thumb_write;
      enc.CmvWrite = (uint32_t)cmv_write;
      enc.RecnRef = (uint32_t)recn_ref;
      enc.ThumbRef = (uint32_t)thumb_ref;
      enc.CmvRef = (uint32_t)cmv_ref;
      enc.Stream = (uint32_t)(stream_va + cmd->bitstream_offset);
      enc.StreamCap = stream_cap;
      enc.ResvStart = 0;
      enc.ResvSize = 0;
      enc.Layout = &layout;
      enc.PsOut = &ps;
      enc.Priv = (VENC_WTAB_PRIV *)&priv.Table;
      enc.Rc = rc_on ? &rc_frame : NULL;
      enc.Roi = roi_taken ? &roi : NULL;

      code = venc_h265_build_ext(&enc, &out, &build_err);
      if (code != VENC_H265_BUILD_OK) {
         d3d12_log_once("pfnEncodeFrame", "hevc build",
                        "pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                        "venc_h265_build_ext failed: code %u (%s), field %s value "
                        "%u; the frame metadata carries error flag 0x%x",
                        (void *)cmd->enc, (void *)cmd->heap,
                        (unsigned long long)seq, code,
                        venc_h265_build_reason_name(code),
                        build_err.Field != NULL ? build_err.Field : "none",
                        build_err.Value, D3D12_VIDEO_ENC_META_ERROR);
         enc_exec_rc_skip(cmd, seq, "build");
         enc_exec_write_metadata(cmd, 0u, code, 1, 0u, 0u, NULL, seq);
         goto roi_done;
      }

      if (!enc_exec_submit_and_read(w, job, &priv, seq, kmod, &res))
         goto roi_done;

      memset(&status, 0, sizeof(status));
      status.Status = res.Status;
      status.StreamBytes = res.BsBytes;
      status.WritePtr = res.BsPtr;
      status.StreamCap = stream_cap;
      code = venc_h265_finish_ext(&status, &out, &finish_err);
      if (code != VENC_H265_FINISH_OK) {
         d3d12_log_once("pfnEncodeFrame", "hevc finish",
                        "pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                        "venc_h265_finish_ext failed: code %u (%s), field %s value "
                        "%u, verdict %u; the frame metadata carries error flag 0x%x",
                        (void *)cmd->enc, (void *)cmd->heap,
                        (unsigned long long)seq, code,
                        venc_h265_finish_reason_name(code),
                        finish_err.Field != NULL ? finish_err.Field : "none",
                        finish_err.Value, res.Verdict,
                        D3D12_VIDEO_ENC_META_ERROR);
         enc_exec_write_metadata(cmd, res.Verdict, code, 1, 0u, 0u, &res, seq);
         enc_exec_rc_skip(cmd, seq, "finish");
         goto roi_done;
      }

      memset(&rc_result, 0, sizeof(rc_result));
      code = venc_h265_rc_result(&out, &layout, res.QpSum, &rc_result, NULL);
      if (pass + 1u < D3D12_VIDEO_ENC_MAX_PASSES && rc_on &&
          code == VENC_H265_FINISH_OK &&
          enc_exec_rc_reencode(cmd->enc, cmd, &rc_frame, &rc_result, &qp, seq)) {
         if (FAILED(d3d12_video_worker_next_seq(w, &seq))) {
            enc_exec_fail(cmd, "user sequence", E_FAIL, 0u, 0u, NULL, seq);
            enc_exec_rc_skip(cmd, seq, "user sequence");
            goto roi_done;
         }
         continue;
      }
      break;
   }

   if (code == VENC_H265_FINISH_OK && rc_result.QpBlocks != 0u)
      average_qp = (res.QpSum + rc_result.QpBlocks / 2u) / rc_result.QpBlocks;
   if (cmd->rc_enabled != 0u) {
      if (code == VENC_H265_FINISH_OK)
         enc_exec_rc_end(cmd->enc, cmd, &rc_frame, &rc_result, seq);
      else
         enc_exec_rc_skip(cmd, seq, "result conversion");
   }

   enc_exec_write_metadata(cmd, res.Verdict, 0u, 0, out.FrameBytes, average_qp,
                           &res, seq);
   d3d12_video_enc_hevc_ref_done(cmd->enc, &cmd->frame.hevc);
   d3d12_log_verbose("pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                     "frame done, %u bytes, average QP %u, verdict %u",
                     (void *)cmd->enc, (void *)cmd->heap,
                     (unsigned long long)seq, out.FrameBytes, average_qp,
                     res.Verdict);

roi_done:
   if (roi_taken)
      d3d12_video_enc_heap_roi_release(cmd->heap, roi_slot);
   return S_OK;
}

/* ---- 受谓词管的一帧：判定之后的拷贝 ---------------------------------------- */

/* 一块驱动内部块（元数据暂存、POC 类型 2 的暂存）的 GPU 地址：块建在内嵌堆的
 * 整块分配上、缓冲覆盖整块，因此地址就是分配起点。没有建出或取不到时返回 0。 */
static int
enc_exec_block_va(const struct d3d12_video_enc_block *block, uint64_t *out)
{
   uint64_t address;

   *out = 0;
   if (block == NULL || block->h_heap.pDrvPrivate == NULL)
      return 0;
   address = d3d12_heap_address((const struct d3d12_heap *)block->h_heap.pDrvPrivate);
   if (address == 0u)
      return 0;
   *out = address;
   return 1;
}

/* 受谓词管的一次整字拷贝（编码的片与元数据、解析的可读元数据共用）：在 W 专用队列
 * 上取命令缓冲、派发 video_copy_words、提交并 CPU 等到完成。src 或 dst 为 0 表示
 * 调用方没有取到地址。返回 S_OK 表示目的缓冲已有本次的内容；任一步失败写一行原因
 * （入口、拷贝名、失败的步骤、两端的资源与地址、字节数与 HRESULT；同一入口、同一
 * 拷贝、同一步骤只写第一次）并回失败码，失败怎样交给应用由调用方决定。 */
static HRESULT
enc_exec_copy_words(struct d3d12_video_worker *w, struct d3d12_device *dev,
                    const char *entry, const char *what, const void *src_object,
                    uint64_t src, const void *dst_object, uint64_t dst,
                    uint64_t bytes)
{
   const char *step = "address";
   void *cmdbuf = NULL;
   char key[96];
   HRESULT hr = E_INVALIDARG;

   if (src != 0u && dst != 0u) {
      step = "command buffer";
      hr = d3d12_video_worker_cmdbuf_begin(w, &cmdbuf);
   }
   if (SUCCEEDED(hr)) {
      step = "dispatch";
      hr = d3d12_video_aux_copy_words_dispatch(dev, cmdbuf, src, dst, bytes, what);
      if (FAILED(hr))
         d3d12_video_worker_cmdbuf_cancel(w, cmdbuf);
   }
   if (SUCCEEDED(hr)) {
      step = "submit and wait";
      hr = d3d12_video_worker_cmdbuf_submit_wait(w, cmdbuf);
   }
   if (SUCCEEDED(hr)) {
      d3d12_log_verbose("%s: the predicated copy of the %s ran on the worker "
                        "queue: %llu byte(s) from 0x%llx to 0x%llx",
                        entry, what, (unsigned long long)bytes,
                        (unsigned long long)src, (unsigned long long)dst);
      return S_OK;
   }

   snprintf(key, sizeof(key), "predicated %s %s", what, step);
   d3d12_log_once(entry, key,
                  "%s: the predicated copy of the %s failed at the %s step: "
                  "source %p address 0x%llx, destination %p address 0x%llx, "
                  "%llu byte(s), HRESULT 0x%08lx",
                  entry, what, step, src_object, (unsigned long long)src,
                  dst_object, (unsigned long long)dst,
                  (unsigned long long)bytes, (unsigned long)hr);
   return hr;
}

/* 受谓词管的输出没有写进应用的缓冲：缓冲里留着上一次的内容，应用会把它当成本次的
 * 结果读走，而驱动已无法再写出可信的结果。按设备移除处理，运行时由此向应用报告
 * 设备已移除。拷贝回的码本身是移除码时照用，否则记 DXGI_ERROR_DRIVER_INTERNAL_ERROR。
 * where 是静态串（设备对象只存指针）。 */
static void
enc_exec_copy_lost(struct d3d12_device *dev, const char *where, HRESULT hr)
{
   d3d12_device_mark_removed(dev, where,
                             d3d12_removed_hr_means_removed(hr)
                                ? hr
                                : DXGI_ERROR_DRIVER_INTERNAL_ERROR);
}

/* 暂存槽里本帧的元数据改为出错：错误位置 D3D12_VIDEO_ENC_META_ERROR，字节数、子
 * 区域大小与平均 QP 写 0；判定、九个原值与用户序号保留，供日志与单测核对。Reason
 * 只在槽里本帧的错误位为 0 时写 reason：编码本身已失败时槽里已有那一步
 * 的原因，保留它，不让随后的拷贝失败盖掉。槽没有 CPU 指针时什么都不做：随后的元
 * 数据拷贝同样取不到这一槽，按设备移除处理。 */
static void
enc_exec_meta_mark_error(const struct d3d12_video_enc_cmd *cmd, uint32_t reason)
{
   struct d3d12_video_enc_metadata meta;

   if (cmd->meta_slot_cpu == NULL)
      return;
   memcpy(&meta, cmd->meta_slot_cpu, sizeof(meta));
   if (meta.EncodeErrorFlags == 0u)
      meta.Reason = reason;
   meta.EncodeErrorFlags = D3D12_VIDEO_ENC_META_ERROR;
   meta.AverageQP = 0u;
   meta.EncodedBitstreamWrittenBytesCount = 0u;
   meta.SubregionSize = 0u;
   memcpy(cmd->meta_slot_cpu, &meta, sizeof(meta));
}

/* 这一帧要拷的 POC 类型 2 片的字节数：与录制时的 enc_plan_predicated_poc2（在
 * d3d12_video_enc.c）同一组判据——堆内暂存一半的字节数与应用的码流余量取小。
 * remaining 交回目的缓冲的余量。返回 0 表示这一帧没有片要拷：不是 H.264 的 POC
 * 类型 2、偏移已到缓冲末尾、或取不到暂存块与输入布局。 */
static uint64_t
enc_exec_poc2_capacity(const struct d3d12_video_enc_cmd *cmd,
                       struct d3d12_video_enc_heap *heap, uint64_t *remaining)
{
   struct d3d12_resource *bitstream =
      (struct d3d12_resource *)cmd->bitstream.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc =
      bitstream != NULL ? d3d12_resource_desc(bitstream) : NULL;
   struct d3d12_video_enc_input_layout input_layout;
   uint64_t block_va = 0, left;

   *remaining = 0;
   if (cmd->codec != D3D12_VIDEO_ENC_CODEC_H264 || cmd->ps.h264.PocType != 2u)
      return 0;
   if (heap == NULL || desc == NULL || cmd->bitstream_offset >= desc->Width ||
       !enc_exec_block_va(d3d12_video_enc_heap_poc2_block(heap), &block_va) ||
       !d3d12_video_enc_heap_input_layout(heap, &input_layout))
      return 0;
   left = desc->Width - cmd->bitstream_offset;
   *remaining = left;
   return input_layout.face_bytes < left ? input_layout.face_bytes : left;
}

/* 受谓词管的片没有写进应用的码流缓冲：缓冲里留着上一次的内容，应用会把它当作本
 * 次的结果读走，而驱动已无法再写出可信的片。本帧的元数据改为出错（照旧拷出），
 * 应用由错误位得知这一帧失败。 */
static void
enc_exec_slice_lost(const struct d3d12_video_enc_cmd *cmd, void *heap,
                    void *bitstream)
{
   d3d12_log_once("pfnEncodeFrame", "predicated slice lost",
                  "pfnEncodeFrame: encoder %p heap %p: the bitstream "
                  "resource %p does not hold this frame's slice, the frame "
                  "metadata carries error flag 0x%x, reason 0x%x "
                  "unless the encode step already failed and wrote its "
                  "own reason",
                  (void *)cmd->enc, heap, bitstream,
                  D3D12_VIDEO_ENC_META_ERROR,
                  D3D12_VIDEO_ENC_META_REASON_SLICE_COPY);
   enc_exec_meta_mark_error(cmd, D3D12_VIDEO_ENC_META_REASON_SLICE_COPY);
}

/* 受谓词管的一帧在判定为不跳过之后的两次拷贝，先片（POC 类型 2 才有）后元数据，
 * 各在 W 专用队列上提交一次、CPU 等到完成，因此应用的缓冲在 X 之前已经有内容。
 *   - 片没有拷成：应用码流缓冲里不是本帧的片，暂存槽里本帧的元数据改为出错
 *     （enc_exec_meta_mark_error），再仍然拷元数据，应用由错误位得知本帧失败。
 *     整字拷写不了末尾 1～3 字节：录制时按整字取整后的字节数短于这一路的容量时，
 *     末尾那 1～3 字节就落在拷贝之外，写下去会越过应用缓冲的末尾。这一帧按同一路
 *     处理——不派发这一趟拷贝（缓冲保持原内容）、元数据写错误位，不留半截的片在
 *     应用缓冲里。
 *   - 元数据没有拷成（含暂存槽没有 CPU 指针、本帧的元数据根本没有写出）：应用的
 *     元数据缓冲里是上一次的内容，按设备移除处理（enc_exec_copy_lost）。 */
static void
enc_exec_copy_out(struct d3d12_video_worker *w,
                  const struct d3d12_video_enc_exec_job *job)
{
   const struct d3d12_video_enc_cmd *cmd = &job->cmd;
   struct d3d12_video_enc_heap *heap = cmd->heap;
   struct d3d12_resource *bitstream =
      (struct d3d12_resource *)cmd->bitstream.pDrvPrivate;
   struct d3d12_resource *metadata =
      (struct d3d12_resource *)cmd->metadata.pDrvPrivate;
   uint64_t src = 0, dst = 0, remaining = 0, slice_bytes;
   HRESULT hr;

   /* 本帧的片（POC 类型 2 才有）与这一路的容量：录制时的字节数短于容量时末尾
    * 1～3 字节落在整字之外，这一帧按片没有拷成处理，不派发（见本函数的头部）。 */
   slice_bytes = enc_exec_poc2_capacity(cmd, heap, &remaining);
   if (slice_bytes != 0u && cmd->poc2_copy_bytes < slice_bytes) {
      d3d12_log_once(
         "pfnEncodeFrame", "predicated slice margin",
         "pfnEncodeFrame: encoder %p heap %p: the predicated copy of the POC "
         "type 2 slice is not dispatched: the bitstream resource %p at offset "
         "%llu has %llu byte(s) left and the whole word copy covers %llu "
         "byte(s) of the %llu byte(s) this frame copies, so the last %llu "
         "byte(s) of the slice do not fit and writing them would run past the "
         "buffer; the frame metadata carries error flag 0x%x, reason 0x%x",
         (void *)cmd->enc, (void *)heap, (void *)bitstream,
         (unsigned long long)cmd->bitstream_offset,
         (unsigned long long)remaining,
         (unsigned long long)cmd->poc2_copy_bytes,
         (unsigned long long)slice_bytes,
         (unsigned long long)(slice_bytes - cmd->poc2_copy_bytes),
         D3D12_VIDEO_ENC_META_ERROR,
         D3D12_VIDEO_ENC_META_REASON_SLICE_COPY);
      enc_exec_slice_lost(cmd, (void *)heap, (void *)bitstream);
   } else if (cmd->poc2_copy_bytes != 0u) {
      struct d3d12_video_enc_input_layout input_layout;

      /* 暂存的后半（改写后的片）在块的起点加输入副本面的字节数处。 */
      if (heap == NULL ||
          !enc_exec_block_va(d3d12_video_enc_heap_poc2_block(heap), &src) ||
          !d3d12_video_enc_heap_input_layout(heap, &input_layout))
         src = 0u;
      else
         src += input_layout.face_bytes;
      dst = bitstream != NULL ? d3d12_resource_address(bitstream) : 0u;
      if (dst != 0u)
         dst += cmd->bitstream_offset;
      hr = enc_exec_copy_words(w, job->dev, "pfnEncodeFrame", "POC type 2 slice",
                               (const void *)heap, src, (const void *)bitstream,
                               dst, cmd->poc2_copy_bytes);
      if (FAILED(hr))
         enc_exec_slice_lost(cmd, (void *)heap, (void *)bitstream);
   }

   /* enc_exec_block_va 取不到时把 src 写 0。 */
   src = 0u;
   if (heap != NULL && cmd->meta_slot_cpu != NULL &&
       cmd->meta_slot_buffer != NULL &&
       enc_exec_block_va(d3d12_video_enc_heap_meta_block(heap), &src))
      src += cmd->meta_slot_offset;
   dst = metadata != NULL ? d3d12_resource_address(metadata) : 0u;
   if (dst != 0u)
      dst += cmd->metadata_offset;
   hr = enc_exec_copy_words(w, job->dev, "pfnEncodeFrame", "encoder metadata",
                            cmd->meta_slot_cpu, src, (const void *)metadata, dst,
                            (uint64_t)sizeof(struct d3d12_video_enc_metadata));
   if (FAILED(hr))
      enc_exec_copy_lost(job->dev, "predicated encoder metadata copy", hr);
}

/* 工作线程的任务：取本段的用户序号与 kmod 设备，按编码标准执行一帧。编码的失败
 * 写进元数据；受谓词管的一帧的元数据拷不出去时按设备移除处理（enc_exec_copy_out）。
 * 两种情况都返回 S_OK，使本段仍然信号 X，应用不会停在等待上。受谓词管的一帧先判定：
 * 跳过就不提交、不做两段拷贝；不跳过时编完之后由 W 做两段拷贝。 */
static HRESULT
enc_exec_run(struct d3d12_video_worker *w, void *payload)
{
   struct d3d12_video_enc_exec_job *job = payload;
   struct pan_kmod_dev *kmod;
   uint64_t seq = 0;
   int skip;

   if (w == NULL || job == NULL || job->dev == NULL) {
      d3d12_log_once("pfnEncodeFrame", "job payload",
                     "pfnEncodeFrame: cannot run an encode job: worker %p, "
                     "payload %p, device %p", (void *)w, payload,
                     job != NULL ? (void *)job->dev : NULL);
      return S_OK;
   }
   if (FAILED(d3d12_video_worker_next_seq(w, &seq))) {
      enc_exec_fail(&job->cmd, "user sequence", E_FAIL, 0u, 0u, NULL, 0u);
      return S_OK;
   }

   /* 谓词：受管的一帧先判定；跳过时命令没有执行，编码核不运行、码率模型不推进、
    * 两段拷贝也不做（应用的码流缓冲与元数据缓冲保持原内容）。 */
   skip = d3d12_video_aux_predicate_skip(w, job->dev, &job->cmd.predicate,
                                         "encode frame");
   if (skip) {
      d3d12_log_verbose("pfnEncodeFrame: encoder %p heap %p: the frame is "
                        "predicated off, it is not submitted and nothing is "
                        "copied", (void *)job->cmd.enc, (void *)job->cmd.heap);
      return S_OK;
   }

   kmod = enc_exec_kmod_dev(job->dev);
   if (kmod == NULL || job->hcontext == 0) {
      d3d12_log_once("pfnEncodeFrame", "no kmod device",
                     "pfnEncodeFrame: encoder %p heap %p user sequence %llu: "
                     "cannot read the encoding result: kmod device %p, shadow "
                     "context 0x%llx; the frame metadata carries error flag 0x%x",
                     (void *)job->cmd.enc, (void *)job->cmd.heap,
                     (unsigned long long)seq, (void *)kmod,
                     (unsigned long long)job->hcontext,
                     D3D12_VIDEO_ENC_META_ERROR);
      enc_exec_write_metadata(&job->cmd, 0u, 0u, 1, 0u, 0u, NULL, seq);
      if (job->cmd.predicate.active)
         enc_exec_copy_out(w, job);
      return S_OK;
   }

   if (job->cmd.codec == D3D12_VIDEO_ENC_CODEC_H264)
      enc_exec_h264(w, job, seq, kmod);
   else
      enc_exec_hevc(w, job, seq, kmod);

   /* 受谓词管：两段拷贝在判定之后由 W 做（不受谓词管时它们已经录在伴随段里）。 */
   if (job->cmd.predicate.active)
      enc_exec_copy_out(w, job);
   return S_OK;
}

HRESULT
d3d12_video_enc_exec_encode_frame(struct d3d12_video_exec *ex,
                                  const void *payload)
{
   const struct d3d12_video_enc_cmd *cmd = payload;
   struct d3d12_video_enc_exec_job job;
   struct d3d12_video_group_info info;
   const struct d3d12_video_backend *backend;
   uint32_t i;
   uint64_t hcontext = 0;

   if (ex == NULL || ex->group == NULL || ex->dev == NULL || cmd == NULL) {
      D3D12_LOG_ONCE("encode without executor",
                     "pfnExecuteCommandLists: cannot queue an encode frame: "
                     "executor %s, group %s, device %s, payload %p",
                     ex != NULL ? "valid" : "NULL",
                     ex != NULL && ex->group != NULL ? "valid" : "NULL",
                     ex != NULL && ex->dev != NULL ? "valid" : "NULL",
                     payload);
      return E_INVALIDARG;
   }
   backend = ex->dev->backend != NULL ? ex->dev->backend->video : NULL;
   if (backend == NULL || backend->group_info == NULL) {
      D3D12_LOG_ONCE("encode without group query",
                     "pfnExecuteCommandLists: cannot queue an encode frame: the "
                     "video backend has no group query");
      return E_FAIL;
   }
   if (!backend->group_info(ex->group, &info)) {
      D3D12_LOG_ONCE("encode group query failed",
                     "pfnExecuteCommandLists: cannot queue an encode frame: the "
                     "context group %p did not answer its role table",
                     ex->group);
      return E_FAIL;
   }
   for (i = 0; i < info.role_count; ++i) {
      if (info.role[i].role == D3D12_VIDEO_ROLE_SHADOW_MAIN) {
         hcontext = (uint64_t)(uintptr_t)info.role[i].context;
         break;
      }
   }
   if (hcontext == 0) {
      D3D12_LOG_ONCE("encode without shadow context",
                     "pfnExecuteCommandLists: cannot queue an encode frame: the "
                     "context group %p has no SHADOW_MAIN context", ex->group);
      return E_FAIL;
   }

   memset(&job, 0, sizeof(job));
   job.cmd = *cmd;
   job.dev = ex->dev;
   job.hcontext = hcontext;
   {
      struct d3d12_video_job deferred;

      memset(&deferred, 0, sizeof(deferred));
      deferred.name = "encode frame";
      deferred.run = enc_exec_run;
      deferred.payload = &job;
      deferred.payload_bytes = sizeof(job);
      return d3d12_video_exec_defer(ex, &deferred);
   }
}

/* ---- 受谓词管的编码元数据解析 ---------------------------------------------- */

/* 一段解析延后段任务的载荷：解析记录的一份副本与设备（W 专用队列上的命令要后端
 * 表）。解析与解码、编码的帧无关，因此不取影子上下文的句柄。 */
struct d3d12_video_enc_resolve_job {
   struct d3d12_video_enc_resolve_cmd cmd;
   struct d3d12_device *dev;
};

/* 解析延后段的任务：判定谓词；不跳过时把 src_va 起的 bytes 字节按整字拷到 dst_va，
 * CPU 等到完成。拷贝失败时应用的可读缓冲里是上一次的结果，驱动无法另行写出本次
 * 的错误位，按设备移除处理（enc_exec_copy_lost）。都返回 S_OK（本段仍然信号 X）。 */
static HRESULT
enc_exec_resolve_run(struct d3d12_video_worker *w, void *payload)
{
   struct d3d12_video_enc_resolve_job *job = payload;
   const struct d3d12_video_enc_resolve_cmd *cmd;
   HRESULT hr;

   if (w == NULL || job == NULL) {
      d3d12_log_once("pfnResolveEncoderOutputMetadata", "job payload",
                     "pfnResolveEncoderOutputMetadata: cannot run a resolve job: "
                     "worker %p, payload %p", (void *)w, payload);
      return S_OK;
   }
   cmd = &job->cmd;
   if (d3d12_video_aux_predicate_skip(w, job->dev, &cmd->predicate,
                                      "resolve encoder metadata")) {
      d3d12_log_verbose("pfnResolveEncoderOutputMetadata: %llu byte(s) from %p to "
                        "%p are predicated off, nothing is copied",
                        (unsigned long long)cmd->bytes,
                        (const void *)cmd->src_resource,
                        (const void *)cmd->dst_resource);
      return S_OK;
   }

   hr = enc_exec_copy_words(w, job->dev, "pfnResolveEncoderOutputMetadata",
                            "resolved encoder metadata", cmd->src_resource,
                            cmd->src_va, cmd->dst_resource, cmd->dst_va,
                            cmd->bytes);
   if (FAILED(hr))
      enc_exec_copy_lost(job->dev, "predicated encoder metadata resolve", hr);
   return S_OK;
}

HRESULT
d3d12_video_enc_exec_resolve_metadata(struct d3d12_video_exec *ex,
                                      const void *payload)
{
   const struct d3d12_video_enc_resolve_cmd *cmd = payload;
   struct d3d12_video_enc_resolve_job job;
   struct d3d12_video_job deferred;

   if (ex == NULL || ex->dev == NULL || cmd == NULL) {
      D3D12_LOG_ONCE("resolve without executor",
                     "pfnExecuteCommandLists: cannot queue a metadata resolve: "
                     "executor %p, device %p, payload %p", (void *)ex,
                     ex != NULL ? (void *)ex->dev : NULL, payload);
      return E_INVALIDARG;
   }
   memset(&job, 0, sizeof(job));
   job.cmd = *cmd;
   job.dev = ex->dev;
   memset(&deferred, 0, sizeof(deferred));
   deferred.name = "resolve encoder metadata";
   deferred.run = enc_exec_resolve_run;
   deferred.payload = &job;
   deferred.payload_bytes = sizeof(job);
   return d3d12_video_exec_defer(ex, &deferred);
}
