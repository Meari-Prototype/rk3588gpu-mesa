/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC

/*
 * panvk_video_dec.h --
 *     PanVK 与解码器公共层（src/rockchip/vcore 的 vcore_decode.h）之间的纯 C
 *     交接面。
 *
 *     公共层只经 VideoCoreOps 访问外部；那张表的类型在 vcore_decode.h，而本实现只
 *     允许一个文件包含它（panvk_video_core.cpp，C++）。于是把落到 PanVK 一侧的
 *     几项写成这张纯 C 的小表，由 panvk_video_session.c 填、由 panvk_video_core.cpp
 *     包成 VideoCoreOps。分法与 d3d12_video_dec.h / d3d12_video_dec_core.cpp 相同：
 *     头里只有形状与入口，实现在一份 .cpp 里。
 *
 *     本头不包含任何 PanVK 或 kmod 的头（只有标准头），因此可以被 Windows 档的
 *     .c、.cpp 与主机单测包含。它不得被非 Windows 目标编到。
 */

#ifndef PANVK_VIDEO_DEC_H
#define PANVK_VIDEO_DEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 落到 PanVK 一侧的接点：建块与放块、块的 CPU 映射、CPU 等影子上下文的作业栅栏、
 * 写表提交。公共层那张表的其余各项（读栅栏、提交绑定、两向等待、日志与限频）由
 * panvk_video_core.cpp 自己实现，不需要 PanVK 的对象。
 *
 * 块：block_alloc 成功回一个块的记录（res），并把公共层要的分配句柄、字节数与
 * 32 位地址写进三个出参；失败回 NULL。block_release 放掉这一块，keep_va 为真时
 * 不释放 32 位地址。block_cpu 交出常驻 CPU 映射（*out_transfer 由调用方在解映射
 * 时原样交回），失败回 NULL；大于请求的字节数时由实现自己定（真实块总是常驻
 * 映射，单测可以按字节数拒绝大的块）。
 *
 * fence_wait 在 node（角色值）的影子上下文上 CPU 等作业栅栏到 point：
 * 0 到点，-ENODEV 设备丢失（实现负责置队列丢失），其它非 0 失败（原因已写）。
 *
 * submit 只有工作线程会调：把 table 提交到 node_job 的角色，成功回 0 并写本帧的
 * 栅栏值；-ENODEV 表示设备丢失（已置队列丢失）；其它非 0 是失败（原因已写）。
 * table 是 RKG_VID_SUB_PRIV 的指针，本头按 void * 传（契约头只进 .c）。 */
struct panvk_video_dec_host {
   void *ctx;

   void *(*block_alloc)(void *ctx, uint64_t bytes, uint32_t *out_alloc,
                        uint64_t *out_size, uint64_t *out_va);
   void (*block_release)(void *ctx, void *res, int keep_va);
   void *(*block_cpu)(void *ctx, const void *res, uint64_t bytes,
                      void **out_transfer);

   int (*fence_wait)(void *ctx, void *node, uint64_t point, const char *where);
   int (*submit)(void *ctx, const void *table, uint32_t *log_mask,
                 uint32_t log_bit, uint32_t frame, uint32_t slot,
                 const char *tag, uint64_t *out_fence);
};

/* 日志行的四个入口名（字段序与公共层 VideoCoreDecNames 相同）。 */
struct panvk_video_dec_names {
   const char *create;
   const char *destroy;
   const char *end;
   const char *object;
};

/* 公共层对象存放区的字节数（含本文件内部的交接结构）。调用方按 8 字节对齐分配，
 * 存储必须清零（会按 0 起算）。 */
size_t
panvk_video_dec_object_size(void);

/* 建一份公共层对象并建块（VideoCoreDecBuild）。storage 是上一条给出的存放区：
 * 首段是交接结构，之后是公共层对象。host 的各项被拷一份（以后改传进来的表不再
 * 影响本对象），host->ctx 由调用方在拷贝前填成会话；node_home / node_job 是角色
 * 值，公共层只当句柄；codec 是 VCORE_C_CODEC_*；output_dxgi 是公共层的输出格式
 * （NV12 或 P010）。成功回 0；失败回 -1，块与内部状态已按相反次序放净，原因已由
 * 公共层写出。 */
int
panvk_video_dec_object_create(void *storage,
                              const struct panvk_video_dec_host *host,
                              void *node_home, void *node_job, uint32_t codec,
                              uint32_t width, uint32_t height,
                              uint32_t output_dxgi,
                              const struct panvk_video_dec_names *names);

/* 拆这份公共层对象（VideoCoreDecDestroy）：CPU 等作业槽环里最后一个作业，再放掉
 * 全部块与跨帧状态。没建成时只放已建的部分。 */
void
panvk_video_dec_object_destroy(void *storage);

/* 换公共层对象绑定的两份上下文句柄，或解绑（VideoCoreDecRebind）。回 0 成功，
 * -ENODEV 设备丢失（已上报，句柄已换），其它非 0 是等待的返回值（句柄未换）。 */
int
panvk_video_dec_object_rebind(void *storage, void *home, void *job);

/* 重新建一份公共层对象（VideoCoreDecDestroy 再 VideoCoreDecBuild）：RESET 记录在
 * 第二次及以后执行时用。Destroy 会 CPU 等作业槽环里最后一个作业；接点表、两个
 * 角色句柄、编码格式与建块尺寸不变（它们在 glue 里，Destroy 不动）。
 *
 * 回 0 成功；-1 建块失败（原因已由公共层写出，本对象此后不可用）；-2 拆的那一步
 * 没等到最后一个作业（32 位地址按公共层的 keep_va 留着，不能在其上重建）。
 * 没建成的对象直接回 -1。 */
int
panvk_video_dec_object_rebuild(void *storage);

/* ------------------------------------------------------------------ */
/* 一帧的执行（PanVK 一侧只经下面几项与公共层交接）                    */
/* ------------------------------------------------------------------ */

/* 一条 DECODE 记录的执行参数头：录制时的换算函数把格式自己的 DXVA 结构
 * 放在这之后，前四项的字节数与位置由本头给出。执行一侧只按字节数取指针，不解释
 * 内容：公共层按 codec 解释。四段依次是图像参数、量化矩阵、霍夫曼表与片表，各段
 * 从 8 字节对齐处开始。 */
struct panvk_video_dec_params {
   uint32_t codec;       /* VCORE_C_CODEC_*，与本帧会话的编码格式相同 */
   uint32_t pic_bytes;   /* 图像参数的字节数（本实现四种格式都非 0） */
   uint32_t qm_bytes;    /* 量化矩阵（0 = 本帧没有） */
   uint32_t huff_bytes;  /* 霍夫曼表（0 = 本帧没有） */
   uint32_t slice_size;  /* 片表一项的字节数 */
   uint32_t slice_count;
   uint32_t stream_bytes; /* 拷进作业槽码流块的字节数 */
   uint32_t av1_tile_size_bytes; /* AV1 帧头 tile_size_bytes_minus_1 + 1（1～4） */
   /* 这一帧的执行结局（PANVK_VIDEO_DEC_RECORD_* 的取值）：录制时清零，执行一侧
    * 在八步走完（或被拒）之后写。查询按它写结果状态。 */
   uint32_t result;
};

static inline uint64_t
panvk_video_dec_align8(uint64_t bytes)
{
   return (bytes + 7u) & ~(uint64_t)7u;
}

/* 四段在整块里的偏移（相对于这一头）与整块的字节数。换算函数填前七项之后按这些
 * 偏移落位；执行一侧与单测用同一组算式取指针。 */
static inline uint64_t
panvk_video_dec_params_pic_offset(const struct panvk_video_dec_params *p)
{
   return panvk_video_dec_align8(sizeof(*p));
}

static inline uint64_t
panvk_video_dec_params_qm_offset(const struct panvk_video_dec_params *p)
{
   return panvk_video_dec_align8(panvk_video_dec_params_pic_offset(p) +
                                 p->pic_bytes);
}

static inline uint64_t
panvk_video_dec_params_huff_offset(const struct panvk_video_dec_params *p)
{
   return panvk_video_dec_align8(panvk_video_dec_params_qm_offset(p) +
                                 p->qm_bytes);
}

static inline uint64_t
panvk_video_dec_params_slice_offset(const struct panvk_video_dec_params *p)
{
   return panvk_video_dec_align8(panvk_video_dec_params_huff_offset(p) +
                                 p->huff_bytes);
}

static inline uint64_t
panvk_video_dec_params_bytes(const struct panvk_video_dec_params *p)
{
   return panvk_video_dec_align8(panvk_video_dec_params_slice_offset(p) +
                                 (uint64_t)p->slice_size * p->slice_count);
}

static inline const void *
panvk_video_dec_params_at(const void *base, uint64_t offset)
{
   return (const uint8_t *)base + offset;
}

/* 本帧的输出目标（VideoCoreTarget 的纯 C 一份）：输出图像两个平面的 32 位视频
 * 地址、行距、对齐高度、compact 与输出格式。视频单元只认 32 位地址。 */
struct panvk_video_dec_target {
   uint32_t luma;
   uint32_t chroma;
   uint32_t stride;
   uint32_t aligned_height;
   uint32_t compact;
   uint32_t dxgi;
};

/* 结束帧的输入（VideoCoreFrameIn 与 VideoCoreFrameSink 的纯 C 一份）。slices 是
 * 片表的可写副本（公共层就地改排）；图像参数与量化矩阵只读。 */
struct panvk_video_dec_frame {
   uint32_t slot;
   uint32_t frame;
   uint32_t stream_bytes;
   uint32_t slice_cap;
   const void *pic;
   uint32_t pic_bytes;
   const void *qm;
   uint32_t qm_bytes;
   void *slices;
   uint32_t slice_size;
   uint32_t slice_count;
   uint32_t av1_tile_size_bytes;
};

/* 一帧的结果：result 取 VideoCoreDecResult 的值（0 OK、1 REJECTED、2 FAILED、
 * 3 OUT_OF_MEMORY、4 DEVICE_LOST），stage 是公共层报出的那一步（没有时为全 0），
 * fence 是本帧作业的栅栏值。 */
struct panvk_video_dec_outcome {
   int32_t result;
   uint64_t fence;
   char stage[32];
};

/* 开始帧选作业槽（VideoCoreDecPickSlot）。回 0 成功；-ENODEV 设备丢失；其它非 0
 * 是等待的返回值，*out_wait_fence 是等的值。 */
int
panvk_video_dec_pick_slot(void *storage, uint32_t *out_slot,
                          uint64_t *out_wait_fence);

/* 作业槽的码流块（VideoCoreDecBindings 的 slot[slot] 那一项）：块的记录（本实现是
 * panvk_video_gpu_block，调用方按公共层的 block_cpu 与块大小用）、字节数与 32 位
 * 地址。块没建成时回 NULL。 */
int
panvk_video_dec_slot_stream(void *storage, uint32_t slot, void **out_block,
                            uint64_t *out_size, uint64_t *out_va);

/* 参考改记（VideoCoreDecSurfaceSetLuma）：只改表里已有这一号的那一项的亮度地址。
 * 回 0 改了（或本格式的参考不读表）；-EINVAL 是表里没有这一号或这一号越界，表
 * 不变（公共层把这一号当作没有参考）。 */
int
panvk_video_dec_surface_set_luma(void *storage, uint32_t index, uint64_t luma);

/* 一帧的结束帧（VideoCoreDecEndFrame）：target 是本帧的输出目标（公共层的
 * target 回调交回同一份），convert 转交 panvk_video_b10_convert 把紧凑面写成
 * 应用的 P010，record 已接但为空。out 写结果、公共层的阶段名与栅栏值。回 0
 * （不论这一帧解没解成；结果在 out 里）；-1 参数或对象没建成。 */
int
panvk_video_dec_end_frame(void *storage, const struct panvk_video_dec_frame *in,
                          const struct panvk_video_dec_target *target,
                          struct panvk_video_dec_outcome *out);

#if defined(_WIN32)

/* ---- 以下只供单测（生产代码不调用） ---- */

/* 表面号表里 index 号的亮度地址（H.264 的表；HEVC 与 VP9 的表在公共层的格式结构
 * 里，本入口够不到）。这一号没有记入、不是 H.264 的对象或没建成时回 -1。 */
int
panvk_video_dec_test_surface_luma(const void *storage, uint32_t index,
                                  uint64_t *out_luma);

#endif /* _WIN32 */

/* ------------------------------------------------------------------ */
/* 命令记录的执行（panvk_video_decode.c；panvk_video_queue.c 的任务执行函数按
 * 记录的次序调这三项）                                                */
/* ------------------------------------------------------------------ */

#if defined(_WIN32)

struct panvk_video_queue;
struct panvk_video_session;
struct panvk_video_cmd_buffer;
struct panvk_video_task;
struct panvk_video_cmd_begin_coding;
struct panvk_video_cmd_control;
struct panvk_video_cmd_decode;

/* 本实现的四种格式里参考槽最多的一项（H.264 是 16，见 panvk_video_rules.h 的
 * panvk_video_codec_slots）；会话的 maxActiveReferencePictures 不会超过它。 */
#define PANVK_VIDEO_DEC_MAX_REFS 16u

/* BEGIN_CODING：把会话绑定到执行它的这条队列（会话没绑过时直接填，绑在另一条
 * 队列上时经 VideoCoreDecRebind 先等旧队列上的最后一个作业再换）。回 0 成功；
 * -ENODEV 设备丢失（已置队列丢失）。 */
int
panvk_video_decode_begin(struct panvk_video_queue *queue,
                         struct panvk_video_session *session);

/* CONTROL：只认 RESET 位。第一次只置会话的"已初始化"；之后重建公共层对象
 * （失败时把会话标坏，后续帧报 ERROR）。session 为空时（BEGIN_CODING 之前的
 * CONTROL）写一行、不做事。 */
int
panvk_video_decode_control(struct panvk_video_queue *queue,
                           struct panvk_video_session *session, uint32_t flags,
                           uint32_t frame);

/* DECODE：一帧的八步（见 panvk_video_decode.c 的文件头）。回 0 继续执行后面
 * 的记录（这一帧的结果在记录的执行上下文里，查询按它写）；-ENODEV 设备丢失
 * （已置队列丢失），调用方停止执行本段的后续命令。 */
int
panvk_video_decode_frame(struct panvk_video_queue *queue,
                         struct panvk_video_session *session,
                         const struct panvk_video_cmd_decode *decode);

/* 一条 DECODE 记录的执行结局。查询按它写结果状态：COMPLETE 写
 * VK_QUERY_RESULT_STATUS_COMPLETE_KHR，其余写 ERROR。NONE 表示还没执行过。 */
enum panvk_video_dec_record_result {
   PANVK_VIDEO_DEC_RECORD_NONE = 0,
   PANVK_VIDEO_DEC_RECORD_COMPLETE = 1,
   PANVK_VIDEO_DEC_RECORD_ERROR = 2,
};

/* 读回一条记录的执行结局（record 是 panvk_video_cmd_decode 的地址）：换算块的
 * 头一项由执行一侧写（见 struct panvk_video_dec_params 的 result）。录制时已标为
 * 不合格的记录没有换算块，它的结局永远是 ERROR（这类记录不会执行）。没有换算块
 * 的其它记录（还没有执行过）回 NONE。 */
uint32_t
panvk_video_decode_record_result(const void *record);

/* ---- 以下只供单测 ---- */

/* 按 panvk_video_queue.c 的任务执行函数运行一段任务（同一条路：按命令缓冲、按记录
 * 的次序解释）。回 0 这一段走完；-ENODEV 设备丢失（已置队列丢失）。 */
int
panvk_video_decode_test_run(struct panvk_video_queue *queue,
                            const struct panvk_video_task *task);

/* 按一条记录的载荷申请一块由命令池持有的内存（与换算函数用的同一入口，
 * panvk_video_cmd_alloc）；命令缓冲复位时放掉。单测用它放换算好的参数块。 */
void *
panvk_video_decode_test_alloc(struct panvk_video_cmd_buffer *cmd, uint32_t bytes);

/* 把码流拷贝换成直接写本帧作业槽的码流块（不经内部 GPU 队列）：bytes 是单测登记
 * 的真实码流，size 是它的字节数（比本帧的 stream_bytes 小时拷贝失败）。size 为 0
 * 恢复真实路径。 */
void
panvk_video_decode_test_stream(const void *bytes, uint32_t size);

/* 最近一次执行算出的输出目标（与公共层的 target 回调交出的是同一份）。 */
void
panvk_video_decode_test_target(uint32_t *out_luma, uint32_t *out_chroma,
                               uint32_t *out_stride, uint32_t *out_aligned_height,
                               uint32_t *out_compact, uint32_t *out_dxgi);

#endif /* _WIN32 */

#ifdef __cplusplus
}
#endif

#endif /* PANVK_VIDEO_DEC_H */
