/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 解码命令的执行：一帧在延后段的工作线程上（模块文档 rk3588gpu-win/docs/video/
 * d3d12-video/）。
 *
 * 录制（d3d12_video_dec_record.c）只核对与拷贝，执行器表里 DECODE_FRAME 那一行在
 * 这里：它只把一条记录交给延后段（d3d12_video_exec_defer），不碰公共层、不在
 * ExecuteCommandLists 的调用线程上做任何 CPU 等待。整帧在工作线程的任务
 * d3d12_video_dec_run 里做，次序固定：
 *
 *   1. 段起点与完成栅栏 P、X 由延后段负责：提交之前 CPU 等 P 的活由 W 专用队列的
 *      d3d12_video_worker_cmdbuf_submit_wait 与 d3d12_video_worker_submit 各自做，
 *      本文件不另等；
 *   2. 取堆锁（工作线程与拆堆、解绑互斥）；
 *   2b. 受谓词管的一帧先在工作线程上判定：跳过时不提交、不做 10 位转换，结果按
 *      "作业不存在"记下（Status 为 NONE，skipped 为 1）；
 *   3. 先核本帧的两个角色在不在队列的视频上下文组里（roles_of 按格式取），缺一个
 *      时这一帧不进公共层；
 *   4. 绑定：堆没绑过就绑到本帧的队列，绑在别的队列上就重绑（d3d12_video_dec_
 *      heap_bind_locked）；没建块就在这里建（第一次执行）；
 *   5. 参考改记与选作业槽（d3d12_video_dec_core_begin）；
 *   6. 把应用的码流经 W 专用队列拷进本帧作业槽的码流块（本文件的第三步）；
 *   7. 填一帧的输入与交还口、调结束帧（d3d12_video_dec_core_frame）；
 *   7b. 记录里有直方图或转换时，在同一把堆锁里、结束帧之后做解码之后的后处理
 *      （d3d12_video_dec_post.c）：直方图清零与累计两趟内部计算着色器，失败改结局
 *      与阶段；所用的着色器在录制时已经编好（d3d12_video_dec_post_prepare），
 *      持锁的这一段只派发并等自己的命令缓冲；
 *   8. 放锁，把结果写进命令分配器里那条记录（延后段的载荷是记录的一份副本，记录
 *      地址记在载荷里）：结局码、解码状态、宏块数、作业值与跨堆参考的日志；设备
 *      丢失时另置设备的已移除标记。随后把这份结果记成队列上的"最近一帧"。
 *   9. 返回 S_OK。失败写进结果，不靠返回值传：延后段不管任务回什么都信号 X。
 *
 * 码流为什么先拷一遍：视频单元读的是码流块的 32 位地址，而应用的码流缓冲在 CPU
 * 不可见的已提交堆里；公共层的结束帧还要按片表把码流就地改排，只在 CPU 映射得到
 * 的块里做（与 D3D11 一侧同一段代码）。拷贝在选槽之后做：选槽的 CPU 等待保证这一
 * 槽的上一帧已经读完。
 *
 * 原因行写对象、字段与取值，同一原因每个解码器堆只写第一次（heap->exec_logged 的
 * 位）；每条记录第一次执行另写一行关键行。
 *
 * 文档：VID-D12V
 */

#include "d3d12_video_dec.h"

#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_video_aux.h"
#include "d3d12_video_backend.h"
#include "d3d12_video_deferred.h"
#include "d3d12_video_exec.h"

#include "rockchip/vcore/vcore_c.h"

#include <stddef.h>
#include <string.h>

/* 执行一侧的限频位（heap->exec_logged）：每种原因一位。 */
enum {
   DEC_RUN_LOG_BIND = 1u << 0,   /* 绑定或建块失败 */
   DEC_RUN_LOG_SLOT = 1u << 1,   /* 选槽的等待失败 */
   DEC_RUN_LOG_REFS = 1u << 2,   /* 参考的地址算不出 */
   DEC_RUN_LOG_STREAM = 1u << 3, /* 作业槽的码流块取不到或收不下这一帧 */
   DEC_RUN_LOG_COPY = 1u << 4,   /* 在 W 专用队列上录、交或等拷贝失败 */
   DEC_RUN_LOG_FRAME = 1u << 5,  /* 结束帧的入口失败（工作副本分配不出） */
   DEC_RUN_LOG_LOST = 1u << 6,   /* 选作业槽时设备丢失 */
   DEC_RUN_LOG_AUX = 1u << 7,    /* 队列的组里没有本帧所需的上下文（按格式的角色） */
};

/* 堆绑定的队列的上下文组里有没有某个角色（实现在 d3d12_video_dec_core.cpp，声明写
 * 在这里：本文件按格式的两个角色各问一次）。返回 1 有、0 没有。 */
int
d3d12_video_dec_core_queue_has_role(struct d3d12_queue *queue, uint32_t role);

/* 一段延后段任务的载荷：命令分配器里那条记录的一份副本，加记录本身的地址。结果
 * 要写到分配器里的记录上（统计查询与调用方按记录取它），而延后段把载荷按字节拷
 * 一份之后任务读到的是副本，因此另存地址。记录在命令分配器复位之前都有效。 */
struct d3d12_video_dec_job {
   struct d3d12_video_dec_cmd cmd;
   struct d3d12_video_dec_cmd *record;
};

/* 与 heap->exec_logged 的一位配合：第一次回真，此后回假。 */
static int
dec_run_log_once(uint32_t *mask, uint32_t bit)
{
   if ((*mask & bit) != 0u)
      return 0;
   *mask |= bit;
   return 1;
}

/* 限频：与 D3D11 一侧的 d3d10umd_log_slot 同一口径（前 3 次全写，其后详细开关打开
 * 时每 60 次、关闭时每 1024 次一条）。关键行在每条记录的第一次执行之后用它。 */
static int
dec_run_log_slot(unsigned *counter)
{
   unsigned n;
   unsigned every;

   if (counter == NULL)
      return 1;
   n = ++*counter;
   every = d3d12_log_verbose_enabled() ? 60u : 1024u;
   return n <= 3u || (n % every) == 0u;
}

/* 一帧的关键行：编码格式、帧号、作业槽、码流字节数、输出资源与子资源、堆、队列、
 * 结局码、解码状态、宏块数与完作业值。 */
static void
dec_run_key_line(const struct d3d12_video_dec_cmd *cmd, uint32_t slot,
                 const struct d3d12_video_dec_result *result)
{
   d3d12_log("video: DecodeFrame exec codec=%s frame=%u slot=%u bytes=%llu "
             "out=%p:%u heap=%p queue=%p result=%u status=%u mb=%llu fence=%llu",
             d3d12_video_dec_codec_name(cmd->codec), cmd->frame, slot,
             (unsigned long long)cmd->bitstream_size, (void *)cmd->output,
             cmd->output_subresource, (void *)cmd->heap, (void *)cmd->queue,
             result->outcome, result->status,
             (unsigned long long)result->mb_count,
             (unsigned long long)result->fence);
}

/* 失败一行：对象、字段、取值、编码格式、帧号、作业槽与队列。 */
static void
dec_run_fail_line(struct d3d12_video_decoder_heap *heap,
                  const struct d3d12_video_dec_cmd *cmd, uint32_t slot,
                  const char *field, uint64_t value, const char *detail)
{
   d3d12_log("video: DecodeFrame FAIL object=video decoder heap heap=%p "
             "field=%s value=%llu codec=%s frame=%u slot=%u queue=%p (%s)",
             (void *)heap, field, (unsigned long long)value,
             d3d12_video_dec_codec_name(cmd->codec), cmd->frame, slot,
             (void *)cmd->queue, detail != NULL ? detail : "see the field");
}

/* 在 W 专用队列上把本帧的码流拷进作业槽的码流块，并 CPU 等它完成。
 * *out_result 按失败的种类写（设备丢失或一般失败），本函数只在全部成功时返回 S_OK。 */
static HRESULT
dec_run_copy_stream(struct d3d12_video_worker *w,
                    struct d3d12_video_decoder_heap *heap,
                    const struct d3d12_video_dec_cmd *cmd, uint32_t slot,
                    struct d3d12_video_dec_result *out_result)
{
   struct d3d12_device *dev = heap->dev;
   struct d3d12_video_dec_stream stream;
   void *src_buffer;
   uint64_t src_offset = 0;
   void *cmdbuf = NULL;
   HRESULT hr;

   memset(&stream, 0, sizeof stream);
   hr = d3d12_video_dec_core_stream(heap, slot, &stream);
   if (FAILED(hr) || stream.buffer == NULL || stream.size == 0u) {
      if (dec_run_log_once(&heap->exec_logged, DEC_RUN_LOG_STREAM)) {
         dec_run_fail_line(heap, cmd, slot, "bitstreamBlock",
                           (uint64_t)slot,
                           "the job slot has no bitstream block; the frame is "
                           "not submitted");
      }
      out_result->outcome = (uint32_t)VCORE_C_DEC_FAILED;
      return E_FAIL;
   }
   /* 码流块的大小由建解码器时的布局定；收不下这一帧时码流不拷、帧不提交。 */
   if (cmd->bitstream_size > stream.size) {
      if (dec_run_log_once(&heap->exec_logged, DEC_RUN_LOG_STREAM)) {
         d3d12_log("video: DecodeFrame FAIL object=video decoder heap heap=%p "
                   "field=bitstreamSize value=%llu limit=%llu codec=%s frame=%u "
                   "slot=%u (the bitstream block of the job slot is smaller than "
                   "the frame; the frame is not submitted)",
                   (void *)heap, (unsigned long long)cmd->bitstream_size,
                   (unsigned long long)stream.size,
                   d3d12_video_dec_codec_name(cmd->codec), cmd->frame, slot);
      }
      out_result->outcome = (uint32_t)VCORE_C_DEC_REJECTED;
      return E_FAIL;
   }

   /* 拷贝的源：应用码流缓冲在它所在堆的后端缓冲里的位置，加上 DDI 给的偏移。 */
   src_buffer = d3d12_resource_backend_buffer(cmd->bitstream, &src_offset);
   if (src_buffer == NULL || dev->backend == NULL ||
       dev->backend->cmd_copy_buffer == NULL) {
      if (dec_run_log_once(&heap->exec_logged, DEC_RUN_LOG_STREAM)) {
         dec_run_fail_line(heap, cmd, slot, "bitstreamBuffer",
                           (uint64_t)cmd->bitstream_offset,
                           src_buffer == NULL
                              ? "the bitstream buffer has no backend buffer"
                              : "the backend has no buffer copy");
      }
      out_result->outcome = (uint32_t)VCORE_C_DEC_FAILED;
      return E_FAIL;
   }

   hr = d3d12_video_worker_cmdbuf_begin(w, &cmdbuf);
   if (FAILED(hr)) {
      if (dec_run_log_once(&heap->exec_logged, DEC_RUN_LOG_COPY)) {
         dec_run_fail_line(heap, cmd, slot, "cmdbuf", (unsigned)hr,
                           "no command buffer is taken on the worker queue");
      }
      out_result->outcome = hr == DXGI_ERROR_DEVICE_REMOVED
                               ? (uint32_t)VCORE_C_DEC_DEVICE_LOST
                               : (uint32_t)VCORE_C_DEC_FAILED;
      return hr;
   }

   hr = dev->backend->cmd_copy_buffer(dev, cmdbuf, stream.buffer, 0u, src_buffer,
                                      src_offset + cmd->bitstream_offset,
                                      cmd->bitstream_size);
   if (FAILED(hr)) {
      d3d12_video_worker_cmdbuf_cancel(w, cmdbuf);
      if (dec_run_log_once(&heap->exec_logged, DEC_RUN_LOG_COPY)) {
         d3d12_log("video: DecodeFrame FAIL object=video decoder heap heap=%p "
                   "field=copy value=0x%08x bytes=%llu srcOffset=%llu codec=%s "
                   "frame=%u slot=%u (recording the copy failed; the frame is "
                   "not submitted)", (void *)heap, (unsigned)hr,
                   (unsigned long long)cmd->bitstream_size,
                   (unsigned long long)(src_offset + cmd->bitstream_offset),
                   d3d12_video_dec_codec_name(cmd->codec), cmd->frame, slot);
      }
      out_result->outcome = (uint32_t)VCORE_C_DEC_FAILED;
      return hr;
   }

   hr = d3d12_video_worker_cmdbuf_submit_wait(w, cmdbuf);
   if (FAILED(hr)) {
      if (dec_run_log_once(&heap->exec_logged, DEC_RUN_LOG_COPY)) {
         dec_run_fail_line(heap, cmd, slot, "copySubmit", (unsigned)hr,
                           "the copy is not submitted or did not complete");
      }
      out_result->outcome = hr == DXGI_ERROR_DEVICE_REMOVED
                               ? (uint32_t)VCORE_C_DEC_DEVICE_LOST
                               : (uint32_t)VCORE_C_DEC_FAILED;
      return hr;
   }
   return S_OK;
}

/* 记录里有没有后处理：直方图任一分量给了缓冲，或开了转换。后处理只在这样的
 * 帧上做；结局是不是 OK 由后处理入口自己判（不是 OK 时它写一行原因、不派发）。 */
static int
dec_run_has_post(const struct d3d12_video_dec_cmd *cmd)
{
   uint32_t i;

   if (cmd->conv.enable)
      return 1;
   for (i = 0; i < D3D12_VIDEO_DEC_HIST_COMPONENTS; ++i) {
      if (cmd->hist[i].resource != NULL)
         return 1;
   }
   return 0;
}

/* 一帧的九步（见文件头）。只在延后段的任务里调，w 只在任务执行期间有效。 */
static HRESULT
d3d12_video_dec_run(struct d3d12_video_worker *w, void *payload)
{
   struct d3d12_video_dec_job *job = (struct d3d12_video_dec_job *)payload;
   struct d3d12_video_dec_cmd *cmd;
   struct d3d12_video_decoder_heap *heap;
   struct d3d12_video_dec_result result;
   const char *why = NULL;
   const char *stage = NULL;
   uint32_t slot = 0;
   unsigned execs;
   HRESULT hr;

   memset(&result, 0, sizeof result);
   if (job == NULL || job->record == NULL) {
      if (job != NULL)
         job->record->result = result;
      return E_INVALIDARG;
   }
   cmd = &job->cmd;
   heap = cmd->heap;
   execs = ++job->record->exec_count;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC) {
      D3D12_LOG_ONCE("DecodeFrame exec no heap",
                     "video: DecodeFrame FAIL object=video decoder heap heap=%p "
                     "field=heap value=0 codec=%s frame=%u (the record has no "
                     "decoder heap; the frame is not decoded)",
                     (void *)heap, d3d12_video_dec_codec_name(cmd->codec),
                     cmd->frame);
      result.outcome = (uint32_t)VCORE_C_DEC_FAILED;
      result.status = d3d12_video_dec_status_of(result.outcome, NULL);
      job->record->result = result;
      return S_OK;
   }

   AcquireSRWLockExclusive(&heap->lock);
   heap->worker = w;
   heap->build_frame = cmd->frame;

   /* 2b. 谓词：受谓词管的一帧先在工作线程上判定（把 8 字节快照拷进暂存格、读回、
    * 按操作判）。跳过时不提交、不做 10 位转换（转换在结束帧的归还口里，没进公共层
    * 就调不到），结果按"作业不存在"记下：统计查询读它时写全 0 并写一行原因。 */
   if (cmd->predicate.active &&
       d3d12_video_aux_predicate_skip(w, heap->dev, &cmd->predicate,
                                      "decode frame")) {
      /* 详细开关下每次一行：跳过的帧没有作业，统计查询按"作业不存在"写全 0。 */
      d3d12_log_verbose("video: DecodeFrame SKIPPED object=video decoder heap "
                        "heap=%p field=predication value=1 codec=%s frame=%u "
                        "queue=%p (the frame is predicated off; it is not "
                        "submitted and the 10-bit conversion does not run)",
                        (void *)heap, d3d12_video_dec_codec_name(cmd->codec),
                        cmd->frame, (void *)cmd->queue);
      ReleaseSRWLockExclusive(&heap->lock);
      heap->worker = NULL;
      result.skipped = 1u;
      result.status = D3D12_VIDEO_DEC_STATUS_NONE;
      job->record->result = result;
      d3d12_video_dec_result_store(cmd->queue, &result);
      return S_OK;
   }

   /* 3. 本帧的两个角色都要在队列的视频上下文组里：H.264、HEVC、VP9 与旧格式、JPEG
    * 的影子在单元 1、4、5 上，AV1 的作业另在单元 2 的影子。组里缺一个（对应的单元
    * 没有节点，建队列时就没有那条影子上下文）时这一帧不进公共层，堆也不绑到这条
    * 队列。能力层在这种情况下不报该格式，应用仍然提交属于调用错误。 */
   {
      uint32_t home = 0, job = 0;
      uint32_t missing = 0;
      int have_home = 0, have_job = 0;
      const int known = d3d12_video_dec_roles_of(cmd->codec, &home, &job);

      if (known) {
         have_home = d3d12_video_dec_core_queue_has_role(cmd->queue, home);
         have_job = d3d12_video_dec_core_queue_has_role(cmd->queue, job);
      }
      if (!known) {
         /* 表外的格式号没有角色可核（录制已按格式拒过）：原因行写格式号的取值，
          * 不拿一个不相干的角色名充数。 */
         if (dec_run_log_once(&heap->exec_logged, DEC_RUN_LOG_AUX)) {
            d3d12_log("video: DecodeFrame FAIL object=queue queue=%p "
                      "field=codec value=%u codec=%s frame=%u (the record has no "
                      "queue role for this codec; the frame is not decoded)",
                      (void *)cmd->queue, cmd->codec,
                      d3d12_video_dec_codec_name(cmd->codec), cmd->frame);
         }
         result.outcome = (uint32_t)VCORE_C_DEC_FAILED;
         goto out;
      }
      if (!have_home || !have_job) {
         missing = !have_home ? home : job;
         if (dec_run_log_once(&heap->exec_logged, DEC_RUN_LOG_AUX)) {
            d3d12_log("video: DecodeFrame FAIL object=queue queue=%p "
                      "field=role value=%s codec=%s frame=%u (the decode queue "
                      "has no context on that unit, so the frame is not "
                      "decoded)",
                      (void *)cmd->queue,
                      d3d12_video_role_name((enum d3d12_video_role)missing),
                      d3d12_video_dec_codec_name(cmd->codec), cmd->frame);
         }
         result.outcome = (uint32_t)VCORE_C_DEC_FAILED;
         goto out;
      }
   }

   /* 4. 绑定与建块：第一次执行时绑定并建块。 */
   hr = d3d12_video_dec_heap_bind_locked(heap, cmd->queue, &why);
   if (FAILED(hr)) {
      if (dec_run_log_once(&heap->exec_logged, DEC_RUN_LOG_BIND)) {
         dec_run_fail_line(heap, cmd, slot,
                           why != NULL ? why : "bind", (unsigned)hr,
                           "the heap is not bound to the queue or its blocks are "
                           "not built; the frame is not submitted");
      }
      result.outcome = hr == DXGI_ERROR_DEVICE_REMOVED
                          ? (uint32_t)VCORE_C_DEC_DEVICE_LOST
                          : (uint32_t)VCORE_C_DEC_FAILED;
      goto out;
   }

   /* 5. 参考改记与选作业槽。 */
   if (d3d12_video_dec_core_begin(heap, cmd, &slot, &why) != 0) {
      const int lost = why != NULL && strcmp(why, "lost") == 0;
      if (dec_run_log_once(&heap->exec_logged,
                           lost ? DEC_RUN_LOG_LOST : DEC_RUN_LOG_SLOT)) {
         dec_run_fail_line(heap, cmd, slot, why != NULL ? why : "slot", 0,
                           lost ? "the device is lost while waiting the job slot"
                                : "the job slot is not selected; the frame is "
                                  "not submitted");
      }
      result.outcome = lost ? (uint32_t)VCORE_C_DEC_DEVICE_LOST
                            : (uint32_t)VCORE_C_DEC_FAILED;
      goto out;
   }

   /* 6. 码流拷进本帧作业槽的码流块。 */
   if (FAILED(dec_run_copy_stream(w, heap, cmd, slot, &result)))
      goto out;

   /* 7. 填一帧的输入、交还口并调结束帧；结果与作业值由它交出。 */
   hr = d3d12_video_dec_core_frame(heap, cmd, slot, &result, &stage);
   if (FAILED(hr)) {
      if (dec_run_log_once(&heap->exec_logged, DEC_RUN_LOG_FRAME)) {
         dec_run_fail_line(heap, cmd, slot, "frame", (unsigned)hr,
                           "no working copy of the slice control is allocated");
      }
      result.outcome = hr == E_OUTOFMEMORY ? (uint32_t)VCORE_C_DEC_OUT_OF_MEMORY
                                           : (uint32_t)VCORE_C_DEC_FAILED;
   }

   /* 7b. 解码之后的后处理：还在工作线程上、持堆锁、结束帧之后。直方图与转换的
    * 参数只在有它们的记录上才动；失败只改结局与阶段，X 仍然由延后段信号。 */
   if (dec_run_has_post(cmd))
      d3d12_video_dec_post_run(heap, cmd, &result, &stage);

out:
   heap->worker = NULL;
   heap->build_frame = 0u;
   ReleaseSRWLockExclusive(&heap->lock);

   /* 8. 按结局码写结果：解码状态（设备丢失时没有状态）、宏块数与作业值。宏块数
    * 在解成的帧上取码流的编码尺寸，其余取整帧（堆的样本宽高）。 */
   result.status = d3d12_video_dec_status_of(result.outcome, stage);
   result.mb_count = result.outcome == (uint32_t)VCORE_C_DEC_OK
                        ? d3d12_video_dec_coded_mb_count(cmd->codec, cmd->pic)
                        : d3d12_video_dec_mb_count(heap->width, heap->height);
   job->record->result = result;

   /* 设备丢失的两条路都接到设备的已移除标记：公共层的上报口（栅栏读到饱和值、等待
    * 返回 -ENODEV、提交回设备已移除）与延后段自己的等待（工作线程取命令缓冲、等段
    * 起点、等拷贝完成）。mark_removed 只置位一次，重复调用只计数。 */
   if (result.outcome == (uint32_t)VCORE_C_DEC_DEVICE_LOST && heap->dev != NULL)
      d3d12_device_mark_removed(heap->dev, "video decode frame",
                                DXGI_ERROR_DEVICE_REMOVED);

   /* 队列上的"最近一帧"：统计查询在同一个工作线程上按序读它。 */
   d3d12_video_dec_result_store(cmd->queue, &result);

   if (execs == 1u || dec_run_log_slot(&heap->exec_key_lines))
      dec_run_key_line(cmd, slot, &result);
   return S_OK;
}

HRESULT
d3d12_video_dec_exec_execute(struct d3d12_video_exec *ex, const void *payload)
{
   const struct d3d12_video_dec_cmd *record =
      (const struct d3d12_video_dec_cmd *)payload;
   struct d3d12_video_dec_job job;
   struct d3d12_video_job desc;

   if (ex == NULL || record == NULL)
      return E_INVALIDARG;
   memset(&job, 0, sizeof job);
   job.cmd = *record;
   /* 本帧的队列由执行器给出（执行器对象只在一批之内有效），工作线程按它绑定堆。 */
   job.cmd.queue = ex->queue;
   job.record = (struct d3d12_video_dec_cmd *)record;

   memset(&desc, 0, sizeof desc);
   desc.name = "DecodeFrame";
   desc.run = d3d12_video_dec_run;
   desc.payload = &job;
   desc.payload_bytes = sizeof job;
   return d3d12_video_exec_defer(ex, &desc);
}
