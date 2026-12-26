/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 编码一帧的执行单测（panvk_video_enc_exec.c 的十四步，以及 panvk_video_queue.c 的
 * ENCODE 与 CONTROL 分支）。
 *
 * 设备用离线设备（panvk_offline.h），设备级的视频对象与队列的内核入口都换成假入口：
 *   · 队列的内核一层用 panvk_video_device_queue_ops 换掉（上下文、两条组栅栏、GPU
 *     信号与等待、任务的执行），任务的执行接队列的真入口 panvk_video_worker_execute；
 *   · 写表提交用 panvk_video_queue_test_submit_hook 换掉，记下角色、字节数、私有数据
 *     里的用户序号与 16400 字节的写表；
 *   · 0xE0A 的取结果用 panvk_video_enc_exec_test_result 换掉，按用例给的判定、状态、
 *     字节数、写指针与 QP 和应答；
 *   · 32 位视频地址用 panvk_video_device_ops 的 map32 换掉：按 BO 句柄回用例给的地址。
 *
 * 编码库的接点由本文件按实现一侧的形状装进会话的 ops（struct panvk_video_enc_ops）：
 * 写表与结果判定直接调 venc_h264_build_ext 与 venc_h264_finish_ext，参考核对与参考
 * 状态推进是计数的假入口。换算块按同一形状放一份 VENC_H264_EXT_PS 与帧号字段，经
 * panvk_video_enc_translate_alloc 申请（与录制时同一入口，随记录释放）。
 *
 * 入参照开发板导出的 H.264 向量（venc_h264_vectors_data.h 的第一帧：176×144、profile
 * 66、QP 30、行距 176、码流容量 103552）与开发板实测的一帧 0xE0A 出参（判定 1、完成
 * 位 1、233 字节、QP 和 2970）。写表与向量的第一张逐条比：地址条目按寄存器逐个核本
 * 帧算出的地址，并与向量里同一寄存器的取值逐个对应（参考读的两笔除外，见
 * check_table_addresses）；其余条目（偏移、标志与取值）与向量逐条相同。
 *
 * 用例：
 *   1. H.264 IDR 一帧：写表与向量逐条相同（地址按寄存器逐条核）、提交 16408 字节、
 *      反馈 233 字节与 COMPLETE、内部 GPU 队列零提交、用户序号 1。
 *   2. 连续 3 帧：用户序号 1、2、3。
 *   2b. 同进程两条队列连着编：序号继续 1、2、3（不是每条队列各从 1 起）。
 *   3. 九种拒绝：未初始化、执行接点缺参考状态推进、只编帧内未绑内存、setup 层距不够、
 *      setup 记下的 codedExtent 小于本帧、参考 codedExtent 不同、码流偏移不是 8 的
 *      倍数、codedOffset 非 0，以及输入亮度平面落在 0xFFE00000 之上（编码核的地址
 *      上限）。各 ERROR、原因行各一次、没有提交。
 *   3b. 参考核对被拒：ERROR、不提交、参考状态一份不动、原因行一次。
 *   3c. 换算块缺失与"录制时标为不合格"分桶：两行原因都在。
 *   3d. 记录记成 H265、会话是 H.264：ERROR、不提交，原因写出两个格式的取值。
 *   3e. 层号 1 而层距 0：拒绝，原因行一次。
 *   3f. DPB 分辨率变化（CTS 的 resolution_change_dpb_*）：全尺寸 DPB 上编小尺寸的
 *      IDR 通过；同一槽先后写两帧同尺寸时 P 帧通过；写进去的尺寸不同时 P 帧仍拒；
 *      RESET 清掉每槽的写入尺寸。
 *   4. 判定的次序：同一帧既"只编帧内未绑内存"又"码流偏移不是 8 的倍数"时报的是前
 *      者；标为不合格的记录报第 1 步的原因，后面的一概不看。
 *   5. 写表被拒、提交失败、提交回设备丢失：前两项 ERROR 且不进帧结束，第三项置队列
 *      丢失。
 *   6. CPU 等超时、结果判定 3：取结果一次、写超时行、ERROR；超时但补回的结果判为
 *      完成：COMPLETE、帧结束一次、不 rc_skip、超时行一次。
 *   7. 结果的 UserSeq 不符：ERROR，写字段与取值。
 *   8. 结果判定的 OVERFLOW 与 LENGTH_MAX：INSUFFICIENT_BITSTREAM_BUFFER_RANGE。
 *   8b. 内核按判定 2 上报的码流溢出：Status 0x10（开发板实测）、0x11 与 0x30 →
 *      INSUFFICIENT_BITSTREAM_BUFFER_RANGE、不判结果、不进帧结束、码率一侧跳过这一帧
 *      （本帧已开始的标志为假）；判定 2、不含溢出位的 0x20 → ERROR；溢出之后的下一帧仍然
 *      提交并 COMPLETE。
 *   9. CBR 首遍超标：第二遍新用户序号、同一码流起点与同一重建帧，帧结束只调一次。
 *  10. CBR 首遍超标而重编判定被拒（-EINVAL）：只编一遍、没有"overshot"日志、第一遍
 *      的结果仍 COMPLETE、帧结束一次。
 *  11. 判定"未定"的 0 与表外的 5：各 ERROR，写判定值。
 *  12. 码流起点加范围越过编码核的地址上限（0xFFE00000）：按越过处截短、写一行、
 *      没有越界。
 *
 * run_cmd 按墙钟等一段做完（10 秒）。工作线程每帧写一行日志之后才信号 X，所以
 * stderr 先改接到临时文件、进程结束时回放（panvk_video_test_stderr.h），等段不被
 * meson 读管道的停顿卡住；等段超时时 stdout 多打一行 wait_segment 读数。
 *
 * 只输出文本，不建窗口，不碰开发板。
 */
// 文档：VID-VKV-ENC

#define PANVK_VIDEO_DEVICE_IMPL 1

#include "genxml/gen_macros.h"

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <io.h>

/* stderr 改接到临时文件、进程结束时回放：写日志不被 meson 读管道的停顿堵住 */
#include "panvk_video_test_stderr.h"

/* 编码库：写表与结果判定的入口、原因短名、码率模型的类型，以及开发板导出的向量
 * （第一帧的入参、写表与地址条目的条数）。 */
#include "venc_h264.h"
#include "venc_h264_vectors_data.h"
#include "venc_rc.h"

#include "panvk_buffer.h"
#include "panvk_device.h"
#include "panvk_device_memory.h"
#include "panvk_entrypoints.h"
#include "panvk_image.h"
#include "panvk_offline.h"
#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_enc.h"
#include "panvk_video_enc_rules.h"
#include "panvk_video_queue.h"

#include "kmod/pan_kmod.h"
#include "kmod/pan_wddm_fence.h"
#include "kmod/pan_wddm_kmod_video.h"
#include "kmod/pan_wddm_kmod_video_core.h"

#include "util/list.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/u_atomic.h"

#include "c11/threads.h"

#include "vk_command_buffer.h"
#include "vk_command_pool.h"
#include "vk_common_entrypoints.h"
#include "vk_device.h"
#include "vk_object.h"
#include "vk_queue.h"
#include "vk_sync.h"

static struct panvk_offline *offline;
static int failures;
static uint32_t stream_sync_invalidate_calls;
static uint32_t stream_sync_flush_calls;
static uint32_t stream_sync_invalidate_bytes;
static uint32_t stream_sync_flush_bytes;

#define CHECK(cond)                                                           \
   do {                                                                       \
      if (!(cond)) {                                                          \
         printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
         failures++;                                                          \
      }                                                                       \
   } while (0)

#define CHECK_EQ(name, got, want)                                             \
   do {                                                                       \
      int64_t got_ = (int64_t)(got);                                          \
      int64_t want_ = (int64_t)(want);                                        \
      if (got_ != want_) {                                                    \
         printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__,     \
                name, (long long)got_, (long long)want_);                     \
         failures++;                                                          \
      }                                                                       \
   } while (0)

/* ------------------------------------------------------------------ */
/* 开发板向量里的第一帧                                                */
/* ------------------------------------------------------------------ */

/* 176×144、profile 66、QP 30、行距 176、码流容量 103552（venc_h264_vectors_data.h 的
 * 第一帧）。地址取向量自己的那几个：编码核读的输入亮度与色度、写的重建帧与缩略帧、
 * 码流起点。 */
#define VEC_W ((uint32_t)k_venc_dump_width)
#define VEC_H ((uint32_t)k_venc_dump_height)
#define VEC_QP ((uint32_t)k_venc_dump_qp)
#define VEC_STRIDE ((uint32_t)k_venc_dump_stride)
#define VEC_STREAM_CAP ((uint32_t)k_venc_dump_stream_cap)
#define VEC_SRC_LUMA ((uint64_t)k_venc_dump_src[0])
#define VEC_SRC_CHROMA ((uint64_t)k_venc_dump_src[0] + (uint64_t)VEC_STRIDE * VEC_H)
#define VEC_RECN ((uint64_t)k_venc_dump_recn[0][0])
#define VEC_THUMB ((uint64_t)k_venc_dump_thumb[0][0])
#define VEC_STREAM ((uint64_t)k_venc_dump_stream[0])

/* 编码核的地址上限，不含：最上面 2 MiB 留给 SRAM 行缓冲（与 panvk_video_enc_exec.c 的
 * PANVK_VIDEO_ENC_LIMIT 同一个数，取编码库 venc_wtab.h 的 VENC_WTAB_IOVA_LIMIT）。 */
#define TEST_VIDEO_ADDRESS_LIMIT 0xFFE00000ull

/* 开发板实测的一帧 0xE0A 出参：判定 1（完成）、完成位 1、233 字节、QP 和 2970。写指针
 * 取该帧的码流起点（只有 bit0 有意义：0 = 没有溢出）。 */
#define BOARD_VERDICT 1u
#define BOARD_STATUS 1u
#define BOARD_BS_BYTES 233u
#define BOARD_BS_PTR 0x2000A000u
#define BOARD_QP_SUM 2970u

/* 用例 9 的码流容量与首遍字节数：CBR 4 Mbit/s、30 帧/秒时每帧目标 133333 位，首遍
 * 1,500,000 字节（1200 万位）落在 CBR 的超标判定里（瞬时码率约等于目标、涨幅超过目标
 * 的 1/20）。 */
#define REENC_STREAM_CAP 2000000u
#define REENC_FIRST_BYTES 1500000u

/* 码流缓冲的总字节数：装得下上面两个容量。 */
#define STREAM_BUFFER_BYTES (4u << 20)

/* ------------------------------------------------------------------ */
/* 假内存与假图像                                                      */
/* ------------------------------------------------------------------ */

/* 一块假内存对象：一个内核 BO（句柄与字节数）加内存对象的映射状态。map32 按句柄回
 * 用例给的地址。 */
struct fake_mem {
   struct panvk_device_memory mem;
   struct pan_kmod_bo bo;
};

static struct fake_mem mem_src_luma;
static struct fake_mem mem_src_chroma;
static struct fake_mem mem_recon;
static struct fake_mem mem_ref;
static struct fake_mem mem_stream;

/* 按 BO 句柄的地址表（句柄从 1 起）。 */
static uint64_t fake_map_va[8];

static void
fake_mem_init(struct fake_mem *fm, uint32_t handle, uint64_t bytes, uint64_t va)
{
   memset(fm, 0, sizeof(*fm));
   fm->mem.vk.base.type = VK_OBJECT_TYPE_DEVICE_MEMORY;
   fm->bo.handle = handle;
   fm->bo.size = bytes;
   fm->mem.bo = &fm->bo;
   simple_mtx_init(&fm->mem.video.lock, mtx_plain);
   if (handle < ARRAY_SIZE(fake_map_va))
      fake_map_va[handle] = va;
}

/* 一张假图像与它的视图：输入图像（编码输入布局）或编码 DPB 图像。 */
struct fake_image {
   struct panvk_image image;
   struct vk_image_view view;
};

static struct fake_image img_src;
static struct fake_image img_recon;
static struct fake_image img_ref;

static VkImageView
fake_image_init(struct fake_image *fi, VkImageUsageFlags usage,
                struct fake_mem *plane0, struct fake_mem *plane1,
                uint64_t layer_stride, uint32_t codec)
{
   memset(fi, 0, sizeof(*fi));
   fi->image.vk.base.type = VK_OBJECT_TYPE_IMAGE;
   fi->image.vk.extent.width = VEC_W;
   fi->image.vk.extent.height = VEC_H;
   fi->image.vk.extent.depth = 1;
   fi->image.vk.array_layers = 1;
   fi->image.vk.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
   fi->image.vk.usage = usage;
   fi->image.plane_count = 2;
   fi->image.planes[0].mem = &plane0->mem;
   fi->image.planes[0].mem_offset = 0;
   fi->image.planes[1].mem = plane1 != NULL ? &plane1->mem : &plane0->mem;
   fi->image.planes[1].mem_offset = 0;

   if ((usage & VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR) != 0u) {
      fi->image.video_enc.valid = true;
      fi->image.video_enc.codec = codec;
      fi->image.video_enc.layer_stride_B = layer_stride;
      fi->image.video_enc.total_size_B = layer_stride;
   } else {
      fi->image.video.valid = true;
      fi->image.video.plane_count = 2;
      fi->image.video.aligned_height_px = VEC_H;
      fi->image.video.row_pitch_B = VEC_STRIDE;
      fi->image.video.array_stride_B = 0;
      fi->image.video.plane_offset_B[0] = 0;
      fi->image.video.plane_offset_B[1] = (uint64_t)VEC_STRIDE * VEC_H;
   }
   fi->view.base.type = VK_OBJECT_TYPE_IMAGE_VIEW;
   fi->view.image = &fi->image.vk;
   /* 视图覆盖整张图像（单层）。层号按视图的子资源范围换算，用例改图像层数时同时改
    * 视图的两项。 */
   fi->view.base_array_layer = 0;
   fi->view.layer_count = fi->image.vk.array_layers;

   return (VkImageView)(void *)&fi->view;
}

/* 一张编码 DPB 图像按本帧 codedExtent 的一层字节数（与执行一侧的重算同一函数）。 */
static uint64_t
recon_total(uint32_t codec, uint32_t width, uint32_t height)
{
   struct panvk_video_enc_recon_layout layout;
   const VkResult result =
      panvk_video_enc_recon_layout(codec, width, height, &layout);

   CHECK(result == VK_SUCCESS);

   return layout.total_B;
}

/* 码流缓冲（普通 VkBuffer 对象：只有大小与绑定记下的内存对象）。 */
static struct panvk_buffer stream_buffer;

static void
stream_buffer_init(void)
{
   memset(&stream_buffer, 0, sizeof(stream_buffer));
   stream_buffer.vk.base.type = VK_OBJECT_TYPE_BUFFER;
   stream_buffer.vk.size = (VkDeviceSize)STREAM_BUFFER_BYTES;
   stream_buffer.mem = &mem_stream.mem;
   stream_buffer.mem_offset = 0;
}

/* ------------------------------------------------------------------ */
/* 假设备与假队列                                                      */
/* ------------------------------------------------------------------ */

static struct pan_kmod_dev fake_kmod;
static struct panvk_video_device fake_video;

/* 开发板读到的一套视频事实：VDPU381 在节点 1、VDPU981 在节点 2、VEPU580 在节点 3
 * （与 panvk_video_enc_queue_test 的同一份）。 */
static struct panvk_video_facts
board_facts(void)
{
   struct panvk_video_facts facts;

   memset(&facts, 0, sizeof(facts));
   facts.node_ordinal[VCORE_C_UNIT_VDPU381 - 1] = 1;
   facts.node_ordinal[VCORE_C_UNIT_VDPU981 - 1] = 2;
   facts.node_ordinal[VCORE_C_UNIT_VEPU580 - 1] = 3;
   facts.nodes_read = 1;

   return facts;
}

/* 两条组栅栏与各上下文的假栅栏：cpu_va 指向本结构里的计数，假 CPU 信号写它，
 * pan_wddm_fence_read 读它。 */
struct fake_fence {
   uint64_t value;
   struct pan_wddm_fence fence;
};

static struct fake_fence fake_p;
static struct fake_fence fake_x;
/* 第二条队列的组栅栏：两条队列在同一个进程里连着运行时各自要有自己的 P、X、A，
 * 否则后一条队列的段号会命中前一条已经信号过的值（等段变成不等）。 */
static struct fake_fence fake_p2;
static struct fake_fence fake_x2;
static struct fake_fence fake_app;
static struct fake_fence fake_app2;
static struct fake_fence fake_ctx_fence[PANVK_VIDEO_ROLE_COUNT];

static void
fake_fence_init(struct fake_fence *f, uint32_t handle)
{
   memset(f, 0, sizeof(*f));
   f->fence.handle = handle;
   f->fence.cpu_va = (volatile uint64_t *)&f->value;
}

/* 调用记录与写表提交的观察点。 */
static struct {
   uint32_t ctx_create_calls;
   uint32_t exec_calls;
   uint32_t submit_calls;
   uint32_t role;
   uint32_t table_bytes;
   uint64_t user_seq[4];
   uint8_t table[2][VENC_WTAB_PRIV_SIZE];
   uint32_t table_count;
   uint32_t fence_create_calls;
} stats;

/* 用例可改的假行为。 */
static struct {
   enum pan_wddm_kmod_video_core_outcome submit_outcome;
   int wait_result;
   uint32_t verdict;
   uint32_t status;
   /* first_differs 为真时第一次取结果答 first_verdict 与 first_status，之后答
    * verdict 与 status（"失败之后的下一帧"一类用例）。 */
   bool first_differs;
   uint32_t first_verdict;
   uint32_t first_status;
   uint32_t bs_bytes[2];
   uint32_t bs_ptr;
   uint32_t qp_sum;
   uint64_t seq_bias;
   uint32_t result_calls;
   uint64_t result_seq;
} fake;

/* 假编码库接点的观察点与开关。 */
static struct {
   uint32_t ref_check_calls;
   uint32_t ref_update_calls;
   uint32_t build_calls;
   uint32_t finish_calls;
   uint32_t reencode_calls;
   bool ref_check_reject;
   uint32_t build_reject_code;
   uint32_t stream[2];
   uint32_t stream_cap[2];
   uint32_t recn[2];
   uint32_t thumb[2];
   uint32_t qp[2];
} lib;

static int
fake_ctx_create(struct pan_kmod_dev *dev, uint32_t node_ordinal, uint32_t unit,
                struct pan_wddm_kmod_video_core_ctx *ctx,
                const struct pan_wddm_kmod_video_core_log *log)
{
   const uint32_t call = ++stats.ctx_create_calls;

   (void)node_ordinal;
   (void)unit;
   (void)log;

   memset(ctx, 0, sizeof(*ctx));
   ctx->dev = dev;
   ctx->hcontext = 0x40000300ull + call;
   ctx->cmdbuf.size = 4096;
   ctx->fence = fake_ctx_fence[call - 1].fence;

   return 0;
}

static void
fake_ctx_destroy(struct pan_wddm_kmod_video_core_ctx *ctx)
{
   (void)ctx;
}

static int
fake_fence_create(struct pan_kmod_dev *dev, uint64_t initial_value,
                  struct pan_wddm_fence *out)
{
   const uint32_t call = ++stats.fence_create_calls;

   (void)dev;
   (void)initial_value;

   /* 一条队列按这个次序建三条组栅栏：先是 P、再是 X、最后是应用信号 A。第二条队列
    *（同一进程里连着建的，见用例 2b）取另外三条，避免两段共用一个值。 */
   switch (call) {
   case 1u:
      *out = fake_p.fence;
      break;
   case 2u:
      *out = fake_x.fence;
      break;
   case 3u:
      *out = fake_app.fence;
      break;
   case 4u:
      *out = fake_p2.fence;
      break;
   case 5u:
      *out = fake_x2.fence;
      break;
   default:
      *out = fake_app2.fence;
      break;
   }

   return 0;
}

static int32_t
fake_fence_destroy(struct pan_kmod_dev *dev, const struct pan_wddm_fence *fence)
{
   (void)dev;
   (void)fence;

   return 0;
}

static int
fake_fence_cpu_signal(struct pan_kmod_dev *dev,
                      const struct pan_wddm_fence *fence, uint64_t value)
{
   (void)dev;

   if (fence->cpu_va == fake_p.fence.cpu_va)
      p_atomic_set(&fake_p.value, value);
   else if (fence->cpu_va == fake_x.fence.cpu_va)
      p_atomic_set(&fake_x.value, value);
   else if (fence->cpu_va == fake_app.fence.cpu_va)
      p_atomic_set(&fake_app.value, value);
   else if (fence->cpu_va == fake_p2.fence.cpu_va)
      p_atomic_set(&fake_p2.value, value);
   else if (fence->cpu_va == fake_x2.fence.cpu_va)
      p_atomic_set(&fake_x2.value, value);
   else if (fence->cpu_va == fake_app2.fence.cpu_va)
      p_atomic_set(&fake_app2.value, value);
   else if (fence->cpu_va == fake_ctx_fence[0].fence.cpu_va)
      p_atomic_set(&fake_ctx_fence[0].value, value);
   else if (fence->cpu_va == fake_ctx_fence[1].fence.cpu_va)
      p_atomic_set(&fake_ctx_fence[1].value, value);
   else if (fence->cpu_va == fake_ctx_fence[2].fence.cpu_va)
      p_atomic_set(&fake_ctx_fence[2].value, value);
   else if (fence->cpu_va == fake_ctx_fence[3].fence.cpu_va)
      p_atomic_set(&fake_ctx_fence[3].value, value);

   return 0;
}

static int
fake_fence_cpu_wait(struct pan_kmod_dev *dev, const struct pan_wddm_fence *fence,
                    uint64_t point,
                    const struct pan_wddm_kmod_video_core_log *log,
                    const char *where)
{
   (void)dev;
   (void)fence;
   (void)point;
   (void)log;
   (void)where;

   return 0;
}

/* 分片等待。P 的等待按组栅栏的值判（假 GPU 信号在提交时已写好）；影子上下文的栅栏
 * 是执行一帧那一次等待，按用例给的结局回（到点、超时或设备丢失）。
 *
 * 影子上下文不止一条：编码队列按角色 × 队列各建一份上下文，第二条队列的编码上下文是
 * fake_ctx_fence[3]，不是 [1]。所以这里与 fake_fence_cpu_signal 同口径，遍历整张
 * fake_ctx_fence[] 认 cpu_va——只认 [1] 时第二条队列的每一帧都落到下面"读栅栏"那一
 * 支（[3] 的值没人信号），fake.wait_result 对它不生效，每帧都当场 -ETIMEDOUT。 */
static int
fake_fence_cpu_wait_slice(struct pan_kmod_dev *dev,
                          const struct pan_wddm_fence *fence, uint64_t point,
                          uint64_t abs_timeout_ns)
{
   uint32_t i;

   (void)dev;
   (void)abs_timeout_ns;

   for (i = 0; i < PANVK_VIDEO_ROLE_COUNT; i++) {
      if (fence->cpu_va == fake_ctx_fence[i].fence.cpu_va)
         return fake.wait_result;
   }

   if (pan_wddm_fence_read(fence) >= point)
      return 0;

   return -ETIMEDOUT;
}

static int
fake_fence_gpu_signal(struct pan_kmod_dev *dev, uint64_t hcontext,
                      const struct pan_wddm_fence *fence, uint64_t value)
{
   (void)dev;
   (void)hcontext;

   if (fence->cpu_va == fake_p.fence.cpu_va)
      p_atomic_set(&fake_p.value, value);
   else if (fence->cpu_va == fake_x.fence.cpu_va)
      p_atomic_set(&fake_x.value, value);
   else if (fence->cpu_va == fake_app.fence.cpu_va)
      p_atomic_set(&fake_app.value, value);
   else if (fence->cpu_va == fake_p2.fence.cpu_va)
      p_atomic_set(&fake_p2.value, value);
   else if (fence->cpu_va == fake_x2.fence.cpu_va)
      p_atomic_set(&fake_x2.value, value);
   else if (fence->cpu_va == fake_app2.fence.cpu_va)
      p_atomic_set(&fake_app2.value, value);

   return 0;
}

static int
fake_fence_gpu_wait(struct pan_kmod_dev *dev, uint64_t hcontext, uint32_t count,
                    const struct pan_wddm_fence *fences, const uint64_t *values)
{
   (void)dev;
   (void)hcontext;
   (void)count;
   (void)fences;
   (void)values;

   return 0;
}

static VkResult
fake_app_gpu_wait(uint64_t hcontext, uint32_t count,
                  const struct vk_sync_wait *waits)
{
   (void)hcontext;
   (void)count;
   (void)waits;

   return VK_SUCCESS;
}

static VkResult
fake_app_gpu_signal(uint64_t hcontext, const struct vk_sync_signal *signal)
{
   (void)hcontext;
   (void)signal;

   return VK_SUCCESS;
}

/* 一段的任务：走队列的真入口，记录按链表解释。 */
static int
fake_task_execute(struct panvk_video_queue *queue, const struct panvk_video_task *task)
{
   stats.exec_calls++;

   return panvk_video_worker_execute(queue, task);
}

static const struct panvk_video_device_queue_ops fake_queue_ops = {
   .ctx_create = fake_ctx_create,
   .ctx_destroy = fake_ctx_destroy,
   .fence_create = fake_fence_create,
   .fence_destroy = fake_fence_destroy,
   .fence_cpu_signal = fake_fence_cpu_signal,
   .fence_cpu_wait = fake_fence_cpu_wait,
   .fence_cpu_wait_slice = fake_fence_cpu_wait_slice,
   .fence_gpu_signal = fake_fence_gpu_signal,
   .fence_gpu_wait = fake_fence_gpu_wait,
   .app_gpu_wait = fake_app_gpu_wait,
   .app_gpu_signal = fake_app_gpu_signal,
   .task_execute = fake_task_execute,
};

/* ------------------------------------------------------------------ */
/* 假 32 位映射（设备级视频对象的 ops）                                */
/* ------------------------------------------------------------------ */

static int
fake_cmdbuf_create(struct pan_kmod_dev *dev,
                   struct pan_wddm_kmod_video_cmdbuf *out)
{
   (void)dev;

   memset(out, 0, sizeof(*out));
   out->size = 4096;
   out->paging_queue = 0x11;

   return 0;
}

static void
fake_cmdbuf_destroy(struct pan_kmod_dev *dev,
                    struct pan_wddm_kmod_video_cmdbuf *cmdbuf)
{
   (void)dev;
   (void)cmdbuf;
}

static int
fake_map32(struct pan_kmod_dev *dev,
           const struct pan_wddm_kmod_video_cmdbuf *cmdbuf,
           uint32_t alloc_handle, uint64_t size_in_bytes, uint64_t *out_va)
{
   (void)dev;
   (void)cmdbuf;
   (void)size_in_bytes;

   if (alloc_handle >= ARRAY_SIZE(fake_map_va) || fake_map_va[alloc_handle] == 0u) {
      *out_va = 0;
      return 0;
   }
   *out_va = fake_map_va[alloc_handle];

   return 0;
}

static void
fake_unmap(struct pan_kmod_dev *dev, uint64_t gpu_va, uint64_t size_in_bytes,
           uint32_t paging_queue)
{
   (void)dev;
   (void)gpu_va;
   (void)size_in_bytes;
   (void)paging_queue;
}

static const struct panvk_video_device_ops fake_device_ops = {
   .cmdbuf_create = fake_cmdbuf_create,
   .cmdbuf_destroy = fake_cmdbuf_destroy,
   .map32 = fake_map32,
   .unmap = fake_unmap,
};

/* ------------------------------------------------------------------ */
/* 内部 GPU 队列的计数替身                                             */
/* ------------------------------------------------------------------ */

/* 内部 GPU 队列（panvk_video_gpu.c）的每一步只经设备分派表的入口。用例 1 断言这些
 * 入口一次也没有被调用，等于"内部 GPU 队列上没有提交"。建命令池与分配命令缓冲由本
 * 文件自己用（真入口），不换。 */
static uint32_t internal_gpu_entries;

static void
internal_gpu_entry(void)
{
   p_atomic_inc_return(&internal_gpu_entries);
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_create_buffer(VkDevice device, const VkBufferCreateInfo *info,
                    const VkAllocationCallbacks *alloc, VkBuffer *out_buffer)
{
   (void)device;
   (void)info;
   (void)alloc;

   internal_gpu_entry();
   if (out_buffer != NULL)
      *out_buffer = VK_NULL_HANDLE;

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_allocate_memory(VkDevice device, const VkMemoryAllocateInfo *info,
                      const VkAllocationCallbacks *alloc, VkDeviceMemory *out)
{
   (void)device;
   (void)info;
   (void)alloc;

   internal_gpu_entry();
   if (out != NULL)
      *out = VK_NULL_HANDLE;

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_map_memory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
                 VkDeviceSize size, VkMemoryMapFlags flags, void **out)
{
   (void)device;
   (void)memory;
   (void)offset;
   (void)size;
   (void)flags;

   internal_gpu_entry();
   if (out != NULL)
      *out = NULL;

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR void VKAPI_CALL
count_cmd_copy_buffer2(VkCommandBuffer cmdbuf, const VkCopyBufferInfo2 *copy_info)
{
   (void)cmdbuf;
   (void)copy_info;

   internal_gpu_entry();
}

static VKAPI_ATTR void VKAPI_CALL
count_cmd_pipeline_barrier2(VkCommandBuffer cmdbuf,
                            const VkDependencyInfo *dependency_info)
{
   (void)cmdbuf;
   (void)dependency_info;

   internal_gpu_entry();
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_queue_submit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits,
                    VkFence fence)
{
   (void)queue;
   (void)count;
   (void)submits;
   (void)fence;

   internal_gpu_entry();

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_create_semaphore(VkDevice device, const VkSemaphoreCreateInfo *info,
                       const VkAllocationCallbacks *alloc, VkSemaphore *out)
{
   (void)device;
   (void)info;
   (void)alloc;

   internal_gpu_entry();
   if (out != NULL)
      *out = VK_NULL_HANDLE;

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_wait_semaphores(VkDevice device, const VkSemaphoreWaitInfo *info,
                      uint64_t timeout)
{
   (void)device;
   (void)info;
   (void)timeout;

   internal_gpu_entry();

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_begin_command_buffer(VkCommandBuffer cmdbuf,
                           const VkCommandBufferBeginInfo *info)
{
   (void)cmdbuf;
   (void)info;

   internal_gpu_entry();

   return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL
count_end_command_buffer(VkCommandBuffer cmdbuf)
{
   (void)cmdbuf;

   internal_gpu_entry();

   return VK_ERROR_INITIALIZATION_FAILED;
}

static void
internal_gpu_stubs_install(struct panvk_device *dev)
{
   struct vk_device_dispatch_table *disp = &dev->vk.dispatch_table;

   disp->CreateBuffer = count_create_buffer;
   disp->AllocateMemory = count_allocate_memory;
   disp->MapMemory = count_map_memory;
   disp->CmdCopyBuffer2 = count_cmd_copy_buffer2;
   disp->CmdPipelineBarrier2 = count_cmd_pipeline_barrier2;
   disp->QueueSubmit2 = count_queue_submit2;
   disp->CreateSemaphore = count_create_semaphore;
   disp->WaitSemaphores = count_wait_semaphores;
   disp->BeginCommandBuffer = count_begin_command_buffer;
   disp->EndCommandBuffer = count_end_command_buffer;
}

/* ------------------------------------------------------------------ */
/* 假写表提交与假 0xE0A                                                */
/* ------------------------------------------------------------------ */

static enum pan_wddm_kmod_video_core_outcome
fake_submit(struct panvk_video_queue *queue, enum panvk_video_role role,
            const void *table, uint32_t table_bytes, uint32_t frame,
            uint32_t slot, const char *tag, uint64_t *out_fence)
{
   const uint32_t call = stats.submit_calls++;

   (void)queue;
   (void)frame;
   (void)slot;
   (void)tag;

   stats.role = (uint32_t)role;
   stats.table_bytes = table_bytes;
   if (call < ARRAY_SIZE(stats.user_seq))
      stats.user_seq[call] = ((const RKG_VID_SUB_ENC_PRIV *)table)->UserSeq;
   if (stats.table_count < ARRAY_SIZE(stats.table))
      memcpy(stats.table[stats.table_count++], table, VENC_WTAB_PRIV_SIZE);

   *out_fence = (uint64_t)call + 1u;

   return fake.submit_outcome;
}

/* 0xE0A 的取结果（声明见 panvk_video_enc_exec.c：本模块的公共头不带内核契约头）。
 * 出参的 Size、Version 与 UserSeq 照真实一层填，因此
 * pan_wddm_kmod_video_enc_result_check 走同一份判定。 */
typedef int (*panvk_video_enc_result_fn)(struct pan_kmod_dev *dev,
                                         uint64_t hcontext, uint64_t seq,
                                         rkgpu_video_enc_result *out,
                                         int32_t *out_nt);
typedef int (*panvk_video_enc_reencode_fn)(struct panvk_video_session *session,
                                           const struct VENC_RC_RESULT *result,
                                           uint32_t *qp);
void
panvk_video_enc_exec_test_result(panvk_video_enc_result_fn fn);
void
panvk_video_enc_exec_test_reset_seq(void);
void
panvk_video_enc_exec_test_reencode(panvk_video_enc_reencode_fn fn);
void
panvk_video_enc_exec_test_reset_reasons(void);
typedef void *(*panvk_video_enc_stream_cpu_fn)(const struct panvk_buffer *buffer,
                                               uint64_t offset, void *mapped,
                                               bool unmap);
void
panvk_video_enc_exec_test_stream_cpu(panvk_video_enc_stream_cpu_fn fn);
typedef void (*panvk_video_enc_stream_sync_fn)(const struct panvk_buffer *buffer,
                                               uint64_t offset, uint64_t bytes,
                                               bool flush);
void
panvk_video_enc_exec_test_stream_sync(panvk_video_enc_stream_sync_fn fn);

static int
fake_enc_result(struct pan_kmod_dev *dev, uint64_t hcontext, uint64_t seq,
                rkgpu_video_enc_result *out, int32_t *out_nt)
{
   const uint32_t call = fake.result_calls++;

   (void)dev;

   if (out_nt != NULL)
      *out_nt = 0;
   fake.result_seq = seq;

   if (out == NULL || hcontext == 0u || seq == 0u)
      return -1;

   memset(out, 0, sizeof(*out));
   out->Size = (uint32_t)sizeof(*out);
   out->Version = (uint32_t)RKGPU_VIDEO_ENC_RESULT_VERSION;
   out->Verdict = fake.first_differs && call == 0u ? fake.first_verdict : fake.verdict;
   out->Status = fake.first_differs && call == 0u ? fake.first_status : fake.status;
   out->BsBytes = fake.bs_bytes[call == 0u ? 0u : 1u];
   out->BsPtr = fake.bs_ptr;
   out->QpSum = fake.qp_sum;
   out->ReadOk = 1;
   out->UserSeq = seq + fake.seq_bias;

   return 0;
}

/* 重编判定换成"码率一侧拒绝这个判定"：执行一侧必须按"保留第一遍"处理，不编第二遍、
 * 不写"overshot"日志。 */
static int
fake_reencode_refused(struct panvk_video_session *session,
                      const struct VENC_RC_RESULT *result, uint32_t *qp)
{
   (void)session;
   (void)result;
   (void)qp;

   lib.reencode_calls++;

   return -EINVAL;
}

/* ------------------------------------------------------------------ */
/* 编码库的接点（按执行一侧的形状装）                                     */
/* ------------------------------------------------------------------ */

/* 换算块里格式自己的那一份：一帧的外部参数集与帧号字段（录制一侧的换算写的就是这些）。 */
struct h264_payload {
   VENC_H264_EXT_PS ps;
   uint32_t frame_num;
   uint32_t poc;
   uint32_t idr_pic_id;
   uint32_t deblock_idc;
   int32_t deblock_beta;
   int32_t deblock_alpha;
};

/* 写表接点交回的库出参（布局、参数集、一帧的出参）。 */
struct pass_block {
   VENC_H264_LAYOUT layout;
   VENC_H264_PS ps;
   VENC_H264_OUT out;
};

/* 与编码库自写的 SPS、PPS 同一组取值（venc_h264_ps.c 的 ps_from_config）：外部参数集
 * 入口给出这一组时，写表与非外部入口逐条相同。 */
static void
vector_ext_ps(VENC_H264_EXT_PS *ps)
{
   memset(ps, 0, sizeof(*ps));
   ps->Profile = (uint32_t)k_venc_dump_profile;
   ps->PocType = 0u;
   ps->Log2MaxFrameNumMinus4 = VENC_H264_LOG2_MAX_FRAME_NUM_MINUS4;
   ps->Log2MaxPocLsbMinus4 = VENC_H264_LOG2_MAX_POC_LSB_MINUS4;
   ps->EntropyCabac = 0u;
   ps->Transform8x8 = 0u;
   ps->ConstrainedIntra = 0u;
   ps->Direct8x8 = 1u;
   ps->NumRefIdxL0 = VENC_H264_REF_IDX_DEFAULT;
   ps->NumRefIdxL1 = VENC_H264_REF_IDX_DEFAULT;
   ps->PicInitQp = VENC_H264_PIC_INIT_QP;
   ps->ChromaQpOffset = 0;
   ps->SecondChromaQpOffset = 0;
   ps->WeightedPred = 0u;
   ps->DeblockPresent = 1u;
   ps->PpsId = 0u;
}

static int
test_ref_check(struct panvk_video_session *session, const void *translated,
               uint32_t size, char *why, size_t why_size)
{
   const struct h264_payload *payload = translated;

   (void)session;
   lib.ref_check_calls++;

   if (lib.ref_check_reject) {
      snprintf(why, why_size,
               "the test harness refuses the reference of POC %u (the recorded "
               "translation carries no reference state)",
               payload != NULL && size >= sizeof(*payload) ? payload->poc : 0u);
      return -1;
   }
   return 0;
}

static void
test_ref_update(struct panvk_video_session *session, const void *translated,
                uint32_t size, const struct panvk_video_enc_frame *frame)
{
   (void)session;
   (void)translated;
   (void)size;
   (void)frame;

   lib.ref_update_calls++;
}

static int
test_build(struct panvk_video_session *session, const void *translated,
           uint32_t size, const struct panvk_video_enc_frame *frame, void *priv,
           uint32_t priv_size, void *out, uint32_t out_size, char *why,
           size_t why_size)
{
   const struct h264_payload *payload = translated;
   struct pass_block *pass = out;
   VENC_H264_ENCODE_EXT enc;
   VENC_H264_BUILD_ERROR err;
   const uint32_t index = lib.build_calls++;
   uint32_t code;

   (void)session;

   if (size < sizeof(*payload) || priv_size < VENC_WTAB_PRIV_SIZE ||
       out_size < sizeof(*pass)) {
      snprintf(why, why_size,
               "the test harness got a block that is too small (translated %u, "
               "table %u, out %u)",
               size, priv_size, out_size);
      return -1;
   }
   if (index < ARRAY_SIZE(lib.stream)) {
      lib.stream[index] = frame->stream;
      lib.stream_cap[index] = frame->stream_cap;
      lib.recn[index] = frame->recn_write;
      lib.thumb[index] = frame->thumb_write;
      lib.qp[index] = frame->qp;
   }
   if (lib.build_reject_code != 0u) {
      snprintf(why, why_size,
               "venc_h264_build_ext: code %u (%s), field %s value %u",
               lib.build_reject_code,
               venc_h264_build_reason_name(lib.build_reject_code), "table",
               index);
      return -1;
   }

   memset(pass, 0, sizeof(*pass));
   memset(&enc, 0, sizeof(enc));
   enc.Width = frame->width;
   enc.Height = frame->height;
   enc.Ps = &payload->ps;
   enc.FrameType = frame->frame_type;
   enc.NonRef = frame->non_ref;
   enc.Qp = frame->qp;
   enc.DeblockIdc = payload->deblock_idc;
   enc.DeblockBeta = payload->deblock_beta;
   enc.DeblockAlpha = payload->deblock_alpha;
   enc.FrameNum = payload->frame_num;
   enc.Poc = payload->poc;
   enc.IdrPicId = payload->idr_pic_id;
   enc.SrcLuma = frame->src_luma;
   enc.SrcChroma = frame->src_chroma;
   enc.SrcStride = frame->src_stride;
   enc.RecnWrite = frame->recn_write;
   enc.ThumbWrite = frame->thumb_write;
   enc.RecnRef = frame->recn_ref;
   enc.ThumbRef = frame->thumb_ref;
   enc.Stream = frame->stream;
   enc.StreamCap = frame->stream_cap;
   enc.ResvStart = 0;
   enc.ResvSize = 0;
   enc.Layout = &pass->layout;
   enc.PsOut = &pass->ps;
   enc.Priv = (VENC_WTAB_PRIV *)priv;
   enc.Rc = frame->rc_frame;

   code = venc_h264_build_ext(&enc, &pass->out, &err);
   if (code != VENC_H264_BUILD_OK) {
      snprintf(why, why_size,
               "venc_h264_build_ext: code %u (%s), field %s value %u", code,
               venc_h264_build_reason_name(code),
               err.Field != NULL ? err.Field : "none", err.Value);
      return -1;
   }

   return 0;
}

static int
test_finish(struct panvk_video_session *session, const void *out, uint32_t out_size,
            uint32_t status, uint32_t stream_bytes, uint32_t write_ptr,
            uint32_t stream_cap, uint32_t qp_sum,
            struct panvk_video_enc_pass *pass, char *why, size_t why_size)
{
   struct pass_block *block = (struct pass_block *)(uintptr_t)out;
   VENC_H264_STATUS st;
   VENC_H264_FINISH_ERROR err;
   VENC_RC_RESULT rc;
   uint32_t code;

   (void)session;
   lib.finish_calls++;

   if (out_size < sizeof(*block) || block->out.MaxFrameNum == 0u) {
      snprintf(why, why_size,
               "the test harness got no register table output for this frame");
      return -1;
   }

   memset(&st, 0, sizeof(st));
   st.Status = status;
   st.StreamBytes = stream_bytes;
   st.WritePtr = write_ptr;
   st.StreamCap = stream_cap;

   code = venc_h264_finish_ext(&st, &block->out, &err);
   if (code == VENC_H264_FINISH_REJ_OVERFLOW ||
       code == VENC_H264_FINISH_REJ_LENGTH_MAX) {
      snprintf(why, why_size,
               "venc_h264_finish_ext: code %u (%s), field %s value %u, limit %u",
               code, venc_h264_finish_reason_name(code),
               err.Field != NULL ? err.Field : "none", err.Value, err.Limit);
      return 1;
   }
   if (code != VENC_H264_FINISH_OK) {
      snprintf(why, why_size,
               "venc_h264_finish_ext: code %u (%s), field %s value %u", code,
               venc_h264_finish_reason_name(code),
               err.Field != NULL ? err.Field : "none", err.Value);
      return -1;
   }

   memset(&rc, 0, sizeof(rc));
   code = venc_h264_rc_result(&block->out, &block->ps, qp_sum, &rc, &err);
   if (code != VENC_H264_FINISH_OK) {
      snprintf(why, why_size,
               "venc_h264_rc_result: code %u (%s), field %s value %u", code,
               venc_h264_finish_reason_name(code),
               err.Field != NULL ? err.Field : "none", err.Value);
      return -1;
   }

   pass->bytes = block->out.FrameBytes;
   pass->qp_sum = qp_sum;
   pass->qp_blocks = rc.QpBlocks;
   pass->frame_bits = rc.FrameBits;

   return 0;
}

static const struct panvk_video_enc_ops test_ops = {
   .ref_check = test_ref_check,
   .build = test_build,
   .finish = test_finish,
   .ref_update = test_ref_update,
};

/* 缺参考状态推进的一份接点表：执行一帧必须按 ERROR 处理（否则 P 帧编完而参考状态不
 * 推进，下一帧按错的参考编）。 */
static const struct panvk_video_enc_ops test_ops_no_ref_update = {
   .ref_check = test_ref_check,
   .build = test_build,
   .finish = test_finish,
};

/* ------------------------------------------------------------------ */
/* 会话、队列与命令缓冲                                                */
/* ------------------------------------------------------------------ */

static struct {
   struct panvk_video_session session;
   struct panvk_video_enc_session enc;
} test_session;

static VkDevice
device_handle(void)
{
   return panvk_device_to_handle(&offline->dev);
}

/* 一个编码会话：编码状态只填本测试要用到的几项（格式、DPB 槽数、已初始化位、接点表、
 * 码率的初值 DEFAULT 26）。device 指向离线设备（32 位地址要它），video 指向假视频
 * 对象，queue 由 BEGIN_CODING 绑上。 */
static struct panvk_video_session *
session_build(uint32_t dpb_slots, bool initialized)
{
   memset(&test_session, 0, sizeof(test_session));
   test_session.session.vk.base.type = VK_OBJECT_TYPE_VIDEO_SESSION_KHR;
   simple_mtx_init(&test_session.session.lock, mtx_plain);
   simple_mtx_init(&test_session.enc.lock, mtx_plain);

   test_session.session.device = &offline->dev;
   test_session.session.video = &fake_video;
   test_session.session.vk.max_coded = (VkExtent2D){VEC_W, VEC_H};
   test_session.session.dec = NULL;
   test_session.session.compact = NULL;
   test_session.session.enc = &test_session.enc;

   test_session.enc.codec = (uint32_t)PANVK_VIDEO_ENC_CODEC_H264;
   test_session.enc.dpb_slots = dpb_slots;
   test_session.enc.initialized = initialized;
   test_session.enc.ops = &test_ops;
   test_session.enc.rc.mode = PANVK_VIDEO_ENC_RC_DEFAULT;
   test_session.enc.rc.qp = VENC_RC_CQP_DEFAULT_QP;

   return &test_session.session;
}

/* 码率状态取 CBR 4 Mbit/s、30/1、GOP 60（参考脚本第 8 节的一例）。 */
static void
control_cbr(struct panvk_video_cmd_control *control)
{
   memset(control, 0, sizeof(*control));
   /* RESET 与码率一起给：第一次 RESET 把会话置成"已初始化"，其后写码率配置（与应用的
    * 寻常次序相同）。 */
   control->flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR |
                    VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR;
   control->rc_present = true;
   control->rc.mode = PANVK_VIDEO_ENC_RC_CBR;
   control->rc.average_bitrate = 4000000u;
   control->rc.peak_bitrate = 4000000u;
   control->rc.gop_length = 60u;
   control->rc.idr_period = 60u;
   control->rc.layer_count = 1u;
   control->rc.frame_rate_num = 30u;
   control->rc.frame_rate_den = 1u;
}

/* 3D 命令缓冲的 ops：本文件的命令池要一个非空的 reset（运行时的回收判定会读它），
 * 本文件只建视频的命令缓冲，3D 的一份只作占位。 */
static void
fake_3d_reset(struct vk_command_buffer *command_buffer,
              VkCommandBufferResetFlags flags)
{
   (void)command_buffer;
   (void)flags;
}

static const struct vk_command_buffer_ops fake_3d_ops = {
   .reset = fake_3d_reset,
};

/* 一次执行的环境：离线设备、假视频对象、假设备入口、内部 GPU 队列的替身，以及每个
 * 用例从头来的计数。 */
static void
env_init(void)
{
   char err[256];
   uint32_t i;

   if (!panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      printf("FAIL: offline_init: %s\n", err);
      failures++;
      return;
   }

   memset(&fake_kmod, 0, sizeof(fake_kmod));
   memset(&fake_video, 0, sizeof(fake_video));

   fake_video.device = &offline->dev;
   fake_video.kmod = &fake_kmod;
   fake_video.facts = board_facts();
   fake_video.queue_ops = &fake_queue_ops;
   fake_video.ops = &fake_device_ops;
   simple_mtx_init(&fake_video.cmdbuf.lock, mtx_plain);
   offline->dev.video = &fake_video;

   /* vk_queue_init 把队列接到设备的队列链表上；离线设备没有走过 vk_device_init，
    * 这里补上运行时会做的那一步。 */
   list_inithead(&offline->dev.vk.queues);
   offline->dev.vk.command_buffer_ops = &fake_3d_ops;

   /* 命令池与命令缓冲用真入口（本文件自己建一条视频命令缓冲），其余内部 GPU 队列
    * 会用到的入口换成计数的替身。 */
   offline->dev.vk.dispatch_table.CreateCommandPool = panvk_CreateCommandPool;
   offline->dev.vk.dispatch_table.DestroyCommandPool = panvk_DestroyCommandPool;
   offline->dev.vk.dispatch_table.AllocateCommandBuffers =
      vk_common_AllocateCommandBuffers;
   offline->dev.vk.dispatch_table.FreeCommandBuffers = vk_common_FreeCommandBuffers;
   internal_gpu_stubs_install(&offline->dev);

   fake_kmod.props.gpu_id = offline->kmod_dev.props.gpu_id;

   /* 假内存、假图像与码流缓冲：地址取开发板向量里的那几个。 */
   memset(fake_map_va, 0, sizeof(fake_map_va));
   fake_mem_init(&mem_src_luma, 1u, 1u << 20, VEC_SRC_LUMA);
   fake_mem_init(&mem_src_chroma, 2u, 1u << 20, VEC_SRC_LUMA);
   fake_mem_init(&mem_recon, 3u, 1u << 20, VEC_RECN);
   fake_mem_init(&mem_ref, 4u, 1u << 20, VEC_RECN);
   fake_mem_init(&mem_stream, 5u, 1u << 20, VEC_STREAM);

   fake_image_init(&img_src, VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR,
                   &mem_src_luma, &mem_src_chroma, 0u,
                   (uint32_t)PANVK_VIDEO_ENC_CODEC_H264);
   fake_image_init(&img_recon, VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR, &mem_recon,
                   NULL, 1u << 20, (uint32_t)PANVK_VIDEO_ENC_CODEC_H264);
   fake_image_init(&img_ref, VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR, &mem_ref, NULL,
                   1u << 20, (uint32_t)PANVK_VIDEO_ENC_CODEC_H264);
   stream_buffer_init();

   memset(&stats, 0, sizeof(stats));
   memset(&fake, 0, sizeof(fake));
   memset(&lib, 0, sizeof(lib));
   stream_sync_invalidate_calls = 0;
   stream_sync_flush_calls = 0;
   stream_sync_invalidate_bytes = 0;
   stream_sync_flush_bytes = 0;
   internal_gpu_entries = 0;

   fake.submit_outcome = PAN_WDDM_VIDEO_CORE_OK;
   fake.wait_result = 0;
   fake.verdict = BOARD_VERDICT;
   fake.status = BOARD_STATUS;
   fake.bs_bytes[0] = BOARD_BS_BYTES;
   fake.bs_bytes[1] = BOARD_BS_BYTES;
   fake.bs_ptr = BOARD_BS_PTR;
   fake.qp_sum = BOARD_QP_SUM;
   fake.seq_bias = 0;

   fake_fence_init(&fake_p, 0xb0);
   fake_fence_init(&fake_x, 0xb1);
   fake_fence_init(&fake_app, 0xb2);
   fake_fence_init(&fake_p2, 0xb3);
   fake_fence_init(&fake_x2, 0xb4);
   fake_fence_init(&fake_app2, 0xb5);
   for (i = 0; i < PANVK_VIDEO_ROLE_COUNT; i++)
      fake_fence_init(&fake_ctx_fence[i], 0xa0 + i);

   panvk_video_queue_test_submit_hook(fake_submit);
   panvk_video_enc_exec_test_result(fake_enc_result);
   panvk_video_enc_exec_test_reset_seq();
   /* 原因计数与重编判定的换法都回到初值：每个用例从头验"同一原因只写第一次"。 */
   panvk_video_enc_exec_test_reset_reasons();
   panvk_video_enc_exec_test_reencode(NULL);
}

static void
env_fini(struct panvk_video_queue *queue)
{
   if (queue != NULL)
      panvk_video_queue_destroy(&queue->vk);

   panvk_video_queue_test_submit_hook(NULL);
   panvk_video_enc_exec_test_result(NULL);
   panvk_video_enc_exec_test_reencode(NULL);
   panvk_video_enc_exec_test_stream_sync(NULL);
}

static struct panvk_video_queue *
queue_new(void)
{
   const float priority = 1.0f;
   const VkDeviceQueueCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = PANVK_QUEUE_FAMILY_VIDEO_ENCODE,
      .queueCount = 1,
      .pQueuePriorities = &priority,
   };
   struct vk_queue *vk_queue = NULL;
   const VkResult result =
      panvk_video_queue_create(&offline->dev, &info, 0, &vk_queue);

   CHECK(result == VK_SUCCESS);

   return result == VK_SUCCESS
             ? container_of(vk_queue, struct panvk_video_queue, vk)
             : NULL;
}

/* 一条视频命令缓冲（编码族的池分出的，ops 是视频的一份）。 */
static VkCommandBuffer
cmd_new(VkCommandPool *out_pool)
{
   const VkCommandPoolCreateInfo pool_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = PANVK_QUEUE_FAMILY_VIDEO_ENCODE,
   };
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle = VK_NULL_HANDLE;
   VkResult result =
      panvk_CreateCommandPool(device_handle(), &pool_info, NULL, &pool);

   CHECK(result == VK_SUCCESS);
   if (result != VK_SUCCESS)
      return VK_NULL_HANDLE;

   const VkCommandBufferAllocateInfo alloc_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };

   result = vk_common_AllocateCommandBuffers(device_handle(), &alloc_info, &handle);
   CHECK(result == VK_SUCCESS);

   *out_pool = pool;

   return handle;
}

static struct panvk_video_cmd_buffer *
cmd_of(VkCommandBuffer handle)
{
   struct panvk_video_cmd_buffer *cmd = panvk_video_cmd_buffer_from_handle(handle);

   CHECK(cmd->vk.ops == &panvk_video_cmd_buffer_ops);

   return cmd;
}

static void *
record_add(struct panvk_video_cmd_buffer *cmd, uint32_t kind, uint32_t size)
{
   struct panvk_video_cmd_record *record =
      panvk_video_cmd_record_new(cmd, kind, size);

   CHECK(record != NULL);

   return record != NULL ? panvk_video_cmd_record_payload(record) : NULL;
}

static void
record_begin(struct panvk_video_cmd_buffer *cmd, struct panvk_video_session *session)
{
   struct panvk_video_cmd_begin_coding *begin =
      record_add(cmd, PANVK_VIDEO_CMD_BEGIN_CODING, sizeof(*begin));

   if (begin == NULL)
      return;
   memset(begin, 0, sizeof(*begin));
   begin->session = (VkVideoSessionKHR)(void *)session;
}

static struct panvk_video_cmd_control *
record_control(struct panvk_video_cmd_buffer *cmd)
{
   struct panvk_video_cmd_control *control =
      record_add(cmd, PANVK_VIDEO_CMD_CONTROL, sizeof(*control));

   if (control != NULL)
      memset(control, 0, sizeof(*control));

   return control;
}

/* 一帧的入参（用例按需要改）。setup_width/setup_height 为 0 时 setup 槽记下的
 * codedExtent 与本帧相同；src_offset_* 是输入图像上的 codedOffset。 */
struct test_frame {
   VkImageView src;
   VkImageView recon;
   VkImageView ref;
   bool has_setup;
   /* setup 槽与参考槽的槽号（诚实反映 CTS 的 in-place DPB：setup 与参考可以是同一个
    * 槽）。默认 0 与 1，与引入这两项之前相同。 */
   int32_t setup_slot;
   int32_t ref_slot;
   uint32_t width;
   uint32_t height;
   uint32_t setup_width;
   uint32_t setup_height;
   uint32_t src_offset_x;
   uint32_t src_offset_y;
   uint32_t src_layer;
   uint32_t codec;
   uint32_t ref_width;
   uint32_t ref_height;
   uint32_t frame_type;
   uint32_t non_ref;
   VkDeviceSize dst_offset;
   VkDeviceSize dst_range;
   uint32_t override_bits;
   bool unqualified;
   bool slice_rewrite;
};

static struct test_frame
frame_default(void)
{
   struct test_frame f;

   memset(&f, 0, sizeof(f));
   f.src = (VkImageView)(void *)&img_src.view;
   f.recon = (VkImageView)(void *)&img_recon.view;
   f.ref = VK_NULL_HANDLE;
   f.has_setup = true;
   f.setup_slot = 0;
   f.ref_slot = 1;
   f.width = VEC_W;
   f.height = VEC_H;
   f.ref_width = VEC_W;
   f.ref_height = VEC_H;
   f.frame_type = (uint32_t)VENC_FRAME_IDR;
   f.non_ref = 0u;
   f.codec = (uint32_t)PANVK_VIDEO_ENC_CODEC_H264;
   f.dst_offset = 0u;
   f.dst_range = VEC_STREAM_CAP;

   return f;
}

static struct panvk_video_cmd_picture
picture_of(VkImageView view, uint32_t width, uint32_t height)
{
   const struct panvk_video_cmd_picture picture = {
      .coded_offset = {0, 0},
      .coded_extent = {width, height},
      .base_array_layer = 0,
      .image_view = view,
   };

   return picture;
}

/* 一条 ENCODE 记录：换算块按录制一侧的形状（头 + 外部参数集与帧号字段），经
 * panvk_video_enc_translate_alloc 从命令池申请，随记录释放。 */
static struct panvk_video_cmd_encode *
record_encode(struct panvk_video_cmd_buffer *cmd, const struct test_frame *f)
{
   struct panvk_video_cmd_encode *encode =
      record_add(cmd, PANVK_VIDEO_CMD_ENCODE, sizeof(*encode));
   struct panvk_video_enc_exec_head *head;
   struct h264_payload *payload;

   if (encode == NULL)
      return NULL;
   memset(encode, 0, sizeof(*encode));

   payload = panvk_video_enc_translate_alloc(cmd, (uint32_t)sizeof(*payload),
                                             &encode->translated);
   head = panvk_video_enc_translate_head(&encode->translated);
   CHECK(payload != NULL && head != NULL);
   if (payload == NULL || head == NULL)
      return encode;

   vector_ext_ps(&payload->ps);
   payload->frame_num = 0u;
   payload->poc = 0u;
   payload->idr_pic_id = 0u;
   payload->deblock_idc = (uint32_t)k_venc_dump_deblock[0];

   head->frame_type = f->frame_type;
   head->non_ref = f->non_ref;
   head->coded_width = f->width;
   head->coded_height = f->height;
   head->enc_width = f->width;
   head->enc_height = f->height;
   head->slice_rewrite = f->slice_rewrite ? 1u : 0u;

   encode->codec = f->codec;
   encode->src = picture_of(f->src, f->width, f->height);
   encode->src.base_array_layer = f->src_layer;
   encode->src.coded_offset.x = (int32_t)f->src_offset_x;
   encode->src.coded_offset.y = (int32_t)f->src_offset_y;
   encode->dst_buffer = panvk_buffer_to_handle(&stream_buffer);
   encode->dst_offset = f->dst_offset;
   encode->dst_range = f->dst_range;
   encode->preceding_bytes = 0u;
   encode->constant_qp = (int32_t)VEC_QP;
   encode->override_bits = f->override_bits;
   encode->unqualified = f->unqualified;
   if (f->unqualified)
      snprintf(encode->why, sizeof(encode->why),
               "the test harness marks this frame unqualified");

   if (f->has_setup) {
      encode->has_setup = true;
      encode->setup.slot.has_picture = true;
      encode->setup.slot.slot_index = f->setup_slot;
      encode->setup.slot.picture =
         picture_of(f->recon, f->setup_width != 0u ? f->setup_width : f->width,
                    f->setup_height != 0u ? f->setup_height : f->height);
   }
   if (f->ref != VK_NULL_HANDLE) {
      encode->ref_count = 1u;
      encode->refs[0].slot.has_picture = true;
      encode->refs[0].slot.slot_index = f->ref_slot;
      encode->refs[0].slot.picture =
         picture_of(f->ref, f->ref_width, f->ref_height);
   }

   return encode;
}

/* 一条没有换算块的 ENCODE 记录：只有记录本身（translated 的 data 为空、size 为 0）。
 * 执行一侧必须按"换算块缺失"拒绝（内部不变式被破坏），且这一条原因不与"录制时标为
 * 不合格"共用一个桶。 */
static struct panvk_video_cmd_encode *
record_encode_untranslated(struct panvk_video_cmd_buffer *cmd,
                           const struct test_frame *f)
{
   struct panvk_video_cmd_encode *encode =
      record_add(cmd, PANVK_VIDEO_CMD_ENCODE, sizeof(*encode));

   if (encode == NULL)
      return NULL;
   memset(encode, 0, sizeof(*encode));
   encode->codec = f->codec;

   return encode;
}

/* 等一段做完：工作线程信号 X ≥ segment。X 是这条队列自己的组栅栏（两条队列的段号
 * 各自从 1 起，读全局的一份会串段）。 */
static bool
wait_segment(struct panvk_video_queue *queue, uint32_t segment, uint32_t timeout_ms)
{
   const uint64_t limit =
      (uint64_t)os_time_get_nano() + (uint64_t)timeout_ms * 1000000ull;

   while ((uint64_t)os_time_get_nano() < limit) {
      if (pan_wddm_fence_read(&queue->fences.x) >= segment)
         return true;

      const struct timespec ts = {0, 1000000l};
      thrd_sleep(&ts, NULL);
   }

   const uint64_t x = pan_wddm_fence_read(&queue->fences.x);

   if (x >= segment)
      return true;

   /* 超时读数（调用方 run_cmd 的 CHECK 照旧打 FAIL）。tasks_run 与 x_signalled
    * 只由工作线程写，这里在测试线程读，是诊断读数，可能差一拍。 */
   printf("  wait_segment: segment %u not reached in %u ms: X reads %" PRIu64
          ", the worker ran %u task(s), X signalled up to %u\n",
          segment, timeout_ms, x, p_atomic_read(&queue->tasks_run),
          p_atomic_read(&queue->x_signalled));

   return false;
}

/* 提交一条命令缓冲并等这一段做完。 */
static bool
run_cmd(struct panvk_video_queue *queue, VkCommandBuffer handle)
{
   struct panvk_video_cmd_buffer *cmd = cmd_of(handle);
   struct vk_queue_submit submit;
   struct vk_command_buffer *cmdbufs[1];
   uint32_t segment;
   VkResult result;

   cmdbufs[0] = &cmd->vk;
   memset(&submit, 0, sizeof(submit));
   submit.command_buffers = cmdbufs;
   submit.command_buffer_count = 1;

   result = panvk_video_queue_submit(&queue->vk, &submit);
   CHECK(result == VK_SUCCESS);
   if (result != VK_SUCCESS)
      return false;

   segment = queue->next_segment;

   return wait_segment(queue, segment, 10000u);
}

/* ------------------------------------------------------------------ */
/* 日志捕获（"原因行各一次"的用例）                                    */
/* ------------------------------------------------------------------ */

static int cap_saved_fd = -1;
static FILE *cap_file;
static char cap_buf[262144];

static void
cap_begin(void)
{
   fflush(stderr);
   cap_saved_fd = _dup(_fileno(stderr));
   cap_file = tmpfile();
   if (cap_file == NULL || cap_saved_fd < 0) {
      printf("FAIL: log capture setup\n");
      exit(1);
   }
   _dup2(_fileno(cap_file), _fileno(stderr));
}

static const char *
cap_end(void)
{
   size_t n;

   fflush(stderr);
   _dup2(cap_saved_fd, _fileno(stderr));
   _close(cap_saved_fd);
   cap_saved_fd = -1;

   fseek(cap_file, 0, SEEK_SET);
   n = fread(cap_buf, 1, sizeof(cap_buf) - 1, cap_file);
   cap_buf[n] = 0;
   fclose(cap_file);
   cap_file = NULL;

   return cap_buf;
}

static unsigned
count_of(const char *hay, const char *needle)
{
   unsigned found = 0;

   for (const char *p = hay; (p = strstr(p, needle)) != NULL; p += strlen(needle))
      found++;

   return found;
}

/* ------------------------------------------------------------------ */
/* 写表的比对                                                          */
/* ------------------------------------------------------------------ */

/* 写表里 13 条地址条目按寄存器逐个给期望地址，并与开发板向量里同一寄存器的取值逐个
 * 对应。四块与两平面的地址因此不能互相调换，0 也不再被接受。
 *
 * 期望值的来源：输入两平面的起点、重建帧的基址、码流起点取 mem_* 的映射地址（与向量
 * 同一组取值）；重建帧的体与缩略帧、码流的四条由本帧的 codedExtent 与码流容量算出。
 * 参考读的两笔（0x294、0x298）在帧内帧上指本帧的重建帧：库把 RecnRef 取成 RecnWrite
 * （venc_h264_frame.c 的 "Intra ? RecnWrite : ..."），开发板向量这两条也是重建帧的头与
 * 体，因此同样与向量比。缩略帧两笔（0x2A4、0x2A8）在向量里是单独一块缓冲，按 DPB
 * 的布局把它放进重建帧那一层，只与布局算出的地址比。 */
/* 写表里写给某个寄存器的取值（找不到时回 0，用例按期望值比较时即失败）。 */
static uint32_t
table_reg_value(const uint8_t *submitted, uint16_t reg)
{
   const VENC_WTAB_PRIV *table = (const VENC_WTAB_PRIV *)(const void *)submitted;
   uint32_t i;

   for (i = 0; i < table->Count; i++) {
      if (table->Entry[i].Reg == reg)
         return table->Entry[i].Value;
   }
   return 0u;
}

static void
check_table_addresses(const uint8_t *submitted)
{
   const VENC_WTAB_PRIV *table = (const VENC_WTAB_PRIV *)(const void *)submitted;
   const VENC_WTAB_PRIV *vector =
      (const VENC_WTAB_PRIV *)(const void *)k_venc_dump_table[0];
   struct panvk_video_enc_recon_layout recon;
   struct {
      uint16_t reg;
      uint32_t value;
      bool from_vector;
   } expected[13];
   const uint32_t recn = (uint32_t)VEC_RECN;
   const uint32_t stream = (uint32_t)VEC_STREAM;
   uint32_t count = 0;
   uint32_t matched = 0;
   uint32_t i, j;

   if (panvk_video_enc_recon_layout((uint32_t)PANVK_VIDEO_ENC_CODEC_H264, VEC_W,
                                    VEC_H, &recon) != VK_SUCCESS) {
      printf("FAIL: the reconstructed picture layout of the vector frame was "
             "refused\n");
      failures++;
      return;
   }

   expected[count].reg = 0x0280u; /* 输入：亮度起点 */
   expected[count].value = (uint32_t)VEC_SRC_LUMA;
   expected[count].from_vector = true;
   count++;
   expected[count].reg = 0x0284u; /* 输入：色度起点 */
   expected[count].value = (uint32_t)VEC_SRC_CHROMA;
   expected[count].from_vector = true;
   count++;
   expected[count].reg = 0x0288u; /* 输入：色度的第二笔 */
   expected[count].value = (uint32_t)VEC_SRC_CHROMA;
   expected[count].from_vector = true;
   count++;
   expected[count].reg = 0x028Cu; /* 重建写的 FBC 头 */
   expected[count].value = recn + (uint32_t)recon.fbc_header_offset_B;
   expected[count].from_vector = true;
   count++;
   expected[count].reg = 0x0290u; /* 重建写的体 */
   expected[count].value = recn + (uint32_t)recon.fbc_body_offset_B;
   expected[count].from_vector = true;
   count++;
   expected[count].reg = 0x0294u; /* 参考读的 FBC 头：帧内帧指本帧 */
   expected[count].value = recn + (uint32_t)recon.fbc_header_offset_B;
   expected[count].from_vector = true;
   count++;
   expected[count].reg = 0x0298u; /* 参考读的体：同上 */
   expected[count].value = recn + (uint32_t)recon.fbc_body_offset_B;
   expected[count].from_vector = true;
   count++;
   /* 缩略帧在开发板向量里是另一块缓冲（0x20040000），按 DPB 布局放在重建
    * 帧那一层之内，因此这两条只与布局算出的地址比，不与向量比。 */
   expected[count].reg = 0x02A4u; /* 缩略帧写 */
   expected[count].value = recn + (uint32_t)recon.thumbnail_offset_B;
   expected[count].from_vector = false;
   count++;
   expected[count].reg = 0x02A8u; /* 缩略帧读：本帧不作参考读，与写同一处 */
   expected[count].value = recn + (uint32_t)recon.thumbnail_offset_B;
   expected[count].from_vector = false;
   count++;
   expected[count].reg = 0x02B0u; /* 码流上界：起点 + 容量 − 1 */
   expected[count].value = stream + VEC_STREAM_CAP - 1u;
   expected[count].from_vector = true;
   count++;
   expected[count].reg = 0x02B4u; /* 码流下界：起点 */
   expected[count].value = stream;
   expected[count].from_vector = true;
   count++;
   expected[count].reg = 0x02B8u; /* 码流读起点 */
   expected[count].value = stream;
   expected[count].from_vector = true;
   count++;
   /* 码流写起点：外部参数集入口不写 SPS/PPS（参数集由应用取回后自己拼在片之前，设计
    * 与探针的写法），片 NAL 从 dstBufferOffset 起；开发板向量那一张是库
    * 自写参数集的路径，写起点比起点高一个参数集长度（21 字节），因此不与向量比。 */
   expected[count].reg = 0x02BCu; /* 码流写起点 */
   expected[count].value = stream;
   expected[count].from_vector = false;
   count++;

   for (i = 0; i < table->Count; i++) {
      const RKG_VID_REG_ENTRY *got = &table->Entry[i];

      if ((got->Flags & 1u) == 0u)
         continue;

      for (j = 0; j < count; j++) {
         if (expected[j].reg == got->Reg)
            break;
      }
      if (j == count) {
         printf("FAIL table entry %u: address 0x%08x is written to reg 0x%04x, "
                "which is not one of the 13 address registers this frame writes\n",
                i, got->Value, got->Reg);
         failures++;
         return;
      }
      if (got->Value != expected[j].value) {
         printf("FAIL table entry %u: reg 0x%04x carries address 0x%08x, want "
                "0x%08x\n",
                i, got->Reg, got->Value, expected[j].value);
         failures++;
         return;
      }
      if (expected[j].from_vector && i < vector->Count &&
          got->Value != vector->Entry[i].Value) {
         printf("FAIL table entry %u: reg 0x%04x carries address 0x%08x, the "
                "board vector has 0x%08x\n",
                i, got->Reg, got->Value, vector->Entry[i].Value);
         failures++;
         return;
      }
      matched++;
   }

   CHECK_EQ("table address registers", matched, count);
}

/* 把提交的写表与开发板向量的第一张逐条比：头一致、条数一致；偏移与地址标志逐条
 * 相同；不标地址的条目取值也相同；标地址的条目另按寄存器逐个核。 */
static void
check_table_against_vector(const uint8_t *submitted)
{
   const VENC_WTAB_PRIV *table = (const VENC_WTAB_PRIV *)(const void *)submitted;
   const VENC_WTAB_PRIV *expected =
      (const VENC_WTAB_PRIV *)(const void *)k_venc_dump_table[0];
   uint32_t address_entries = 0;
   uint32_t i;

   CHECK_EQ("table.Magic", table->Magic, expected->Magic);
   CHECK_EQ("table.Version", table->Version, expected->Version);
   CHECK_EQ("table.Unit", table->Unit, expected->Unit);
   CHECK_EQ("table.Format", table->Format, expected->Format);
   CHECK_EQ("table.Count", table->Count, (uint32_t)k_venc_dump_entries[0]);
   CHECK_EQ("table.Count (vector)", table->Count, expected->Count);

   if (table->Count != expected->Count)
      return;

   for (i = 0; i < table->Count; i++) {
      const RKG_VID_REG_ENTRY *got = &table->Entry[i];
      const RKG_VID_REG_ENTRY *want = &expected->Entry[i];
      const bool address = (got->Flags & 1u) != 0u;

      if (got->Reg != want->Reg || (got->Flags & 1u) != (want->Flags & 1u) ||
          (!address && got->Value != want->Value)) {
         printf("FAIL table entry %u: got reg 0x%04x flags %u value 0x%08x, want "
                "reg 0x%04x flags %u value 0x%08x\n",
                i, got->Reg, got->Flags & 1u, got->Value, want->Reg,
                want->Flags & 1u, want->Value);
         failures++;
         return;
      }
      if (address)
         address_entries++;
   }

   CHECK_EQ("table address entries", address_entries,
            (uint32_t)k_venc_dump_addresses[0]);

   check_table_addresses(submitted);
}

/* ------------------------------------------------------------------ */
/* 用例 1：H.264 IDR 一帧                                              */
/* ------------------------------------------------------------------ */

static void
test_one_frame(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *encode;
   struct panvk_video_enc_exec_head feedback;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, true);
   /* 码率取 DISABLED、QP 取向量那一帧的 30：写表因此与开发板的向量逐条相同（DEFAULT
    * 是固定 QP 26，写表的 QP 差 4）。 */
   test_session.enc.rc.mode = PANVK_VIDEO_ENC_RC_DISABLED;
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);

   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);

   CHECK(run_cmd(queue, handle));

   /* 提交：角色是影子编码上下文，16408 字节，用户序号 1。 */
   CHECK_EQ("submit calls", stats.submit_calls, 1u);
   CHECK_EQ("submit role", stats.role, (uint32_t)PANVK_VIDEO_ROLE_SHADOW_ENC);
   CHECK_EQ("submit bytes", stats.table_bytes,
            (uint32_t)RKG_VID_SUB_ENC_PRIV_SIZE);
   CHECK_EQ("user sequence", stats.user_seq[0], 1u);

   /* 写表按开发板的向量逐条比。 */
   if (stats.table_count != 0u)
      check_table_against_vector(stats.table[0]);

   /* 0xE0A 取了一次，按用户序号 1。 */
   CHECK_EQ("result calls", fake.result_calls, 1u);
   CHECK_EQ("result seq", fake.result_seq, 1u);

   /* 反馈四项：状态 COMPLETE、偏移 0、字节数 233、覆盖位取记录里的值。 */
   if (encode != NULL) {
      CHECK_EQ("status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
      CHECK(panvk_video_encode_feedback(encode, &feedback));
      CHECK_EQ("feedback offset", feedback.feedback_offset, 0u);
      CHECK_EQ("feedback bytes", feedback.feedback_bytes, BOARD_BS_BYTES);
      CHECK_EQ("feedback status", feedback.status,
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
      CHECK_EQ("feedback overrides", feedback.override_bits, frame.override_bits);
   }

   /* 参考核对与参考状态各一次；内部 GPU 队列上没有提交。 */
   CHECK_EQ("ref check calls", lib.ref_check_calls, 1u);
   CHECK_EQ("ref update calls", lib.ref_update_calls, 1u);
   CHECK_EQ("build calls", lib.build_calls, 1u);
   CHECK_EQ("finish calls", lib.finish_calls, 1u);
   CHECK(stats.exec_calls > 0u);
   CHECK_EQ("internal GPU entries", internal_gpu_entries, 0u);
   CHECK_EQ("rate control frames",
            ((VENC_RC_STATE *)(void *)test_session.enc.rc.model)->FrameCount, 0u);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 1b：片头改写（H.264 的 POC 类型 2）                              */
/* ------------------------------------------------------------------ */

/* 码流缓冲的 CPU 映射换成一块主机内存；记下映射与放回的次数。 */
static uint8_t rewrite_stream[4096];
/* 码流缓冲的初值：改写接点据此核对拿到的副本与映射内容相同。 */
#define REWRITE_FILL 0x3cu
static uint32_t rewrite_maps;
static uint32_t rewrite_unmaps;
static bool rewrite_map_fails;
static uint32_t rewrite_calls;
static int rewrite_ret;

static void *
fake_stream_cpu(const struct panvk_buffer *buffer, uint64_t offset, void *mapped,
                bool unmap)
{
   (void)buffer;
   if (unmap) {
      CHECK(mapped == (void *)(rewrite_stream + offset));
      rewrite_unmaps++;
      return NULL;
   }
   if (rewrite_map_fails)
      return NULL;
   rewrite_maps++;
   return rewrite_stream + offset;
}

/* 码流缓冲的缓存维护（生产代码经 kmod 排队、Escape 0xE12 发出）：这里只记调用次数、
 * 两种操作各自的字节数。改写用例装它，其余用例不装（假的码流 BO 没有 dev，生产一
 * 层会跳过）。 */

static void
fake_stream_sync(const struct panvk_buffer *buffer, uint64_t offset,
                 uint64_t bytes, bool flush)
{
   CHECK(buffer == &stream_buffer);
   CHECK(offset < (uint64_t)STREAM_BUFFER_BYTES);
   CHECK(bytes != 0u);

   if (flush) {
      stream_sync_flush_calls++;
      stream_sync_flush_bytes = (uint32_t)bytes;
   } else {
      stream_sync_invalidate_calls++;
      stream_sync_invalidate_bytes = (uint32_t)bytes;
   }
}
/* 改写接点：把码流的前两个字节写成 0x5a 0xa5，字节数减 2（模拟去掉 POC 低位之后变短），
 * 位数按新字节数算；rewrite_ret 非 0 时照样回它。 */
static int
fake_rewrite(struct panvk_video_session *session, const void *out,
             uint32_t out_size, uint8_t *stream, uint32_t stream_cap,
             uint8_t *scratch, uint32_t scratch_cap,
             struct panvk_video_enc_pass *pass, char *why, size_t why_size)
{
   (void)session;
   (void)out;
   (void)out_size;
   rewrite_calls++;
   CHECK(scratch != NULL && scratch_cap >= pass->bytes);
   /* 拷进拷出在格式的改写里（vcore 的 vcore_enc_h264_poc2），接点拿到的是码流缓冲的
    * 映射本身；工作区是调用方分配的主机内存。 */
   CHECK(stream >= rewrite_stream &&
         stream < rewrite_stream + sizeof(rewrite_stream));
   CHECK(stream_cap >= pass->bytes);
   for (uint32_t i = 0; i < pass->bytes; i++) {
      if (stream[i] != REWRITE_FILL) {
         CHECK(stream[i] == REWRITE_FILL);
         break;
      }
   }
   if (rewrite_ret != 0) {
      snprintf(why, why_size, "rewrittenBytes value=%u; the test refuses",
               pass->bytes);
      return rewrite_ret;
   }
   stream[0] = 0x5au;
   stream[1] = 0xa5u;
   pass->bytes -= 2u;
   pass->frame_bits = (uint64_t)pass->bytes * 8u;
   return 0;
}

static const struct panvk_video_enc_ops test_ops_rewrite = {
   .ref_check = test_ref_check,
   .build = test_build,
   .finish = test_finish,
   .ref_update = test_ref_update,
   .rewrite = fake_rewrite,
};

/* 头要求改写时：结果判定之后映射码流缓冲、调改写接点、放回映射，反馈字节数取改写
 * 之后的值。改写回 1 → INSUFFICIENT_BITSTREAM_BUFFER_RANGE；接点表没有改写、映射失败
 * → ERROR；三种失败都不推进参考状态。 */
static int32_t
run_rewrite_case(const struct panvk_video_enc_ops *ops, int ret, bool map_fails,
                 uint32_t *bytes)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *encode;
   struct panvk_video_enc_exec_head feedback;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   int32_t status = (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return status;
   panvk_video_enc_exec_test_stream_cpu(fake_stream_cpu);
   panvk_video_enc_exec_test_stream_sync(fake_stream_sync);
   stream_sync_invalidate_calls = 0;
   stream_sync_flush_calls = 0;
   stream_sync_invalidate_bytes = 0;
   stream_sync_flush_bytes = 0;
   rewrite_maps = rewrite_unmaps = rewrite_calls = 0u;
   rewrite_ret = ret;
   rewrite_map_fails = map_fails;
   memset(rewrite_stream, REWRITE_FILL, sizeof(rewrite_stream));

   session = session_build(2u, true);
   test_session.enc.ops = ops;
   test_session.enc.rc.mode = PANVK_VIDEO_ENC_RC_DISABLED;
   frame.slice_rewrite = true;
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);
   CHECK(run_cmd(queue, handle));
   *bytes = 0u;
   if (encode != NULL) {
      status = panvk_video_encode_status(encode);
      if (panvk_video_encode_feedback(encode, &feedback))
         *bytes = feedback.feedback_bytes;
   }
   panvk_video_enc_exec_test_stream_sync(NULL);
   panvk_video_enc_exec_test_stream_cpu(NULL);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
   return status;
}

static void
test_slice_rewrite(void)
{
   uint32_t bytes = 0u;
   int32_t status;

   status = run_rewrite_case(&test_ops_rewrite, 0, false, &bytes);
   CHECK_EQ("rewrite status", status, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
   CHECK_EQ("rewrite feedback bytes", bytes, BOARD_BS_BYTES - 2u);
   CHECK_EQ("rewrite calls", rewrite_calls, 1u);
   /* 两次映射：编码完成后读回码流前失效一次、改写前再失效一次（两次都读硬件刚写出
    * 的码流）。 */
   CHECK_EQ("rewrite maps", rewrite_maps, 2u);
   CHECK_EQ("rewrite unmaps", rewrite_unmaps, 2u);
   CHECK_EQ("rewrite ref updates", lib.ref_update_calls, 1u);
   /* 缓存维护：完成处失效一次 + 改写前失效一次，改写写回一次。 */
   CHECK_EQ("rewrite sync invalidates", stream_sync_invalidate_calls, 2u);
   CHECK_EQ("rewrite sync flushes", stream_sync_flush_calls, 1u);
   CHECK_EQ("rewrite sync flush bytes", stream_sync_flush_bytes,
            BOARD_BS_BYTES - 2u);
   CHECK_EQ("rewrite sync invalidate bytes", stream_sync_invalidate_bytes,
            BOARD_BS_BYTES);
   CHECK(rewrite_stream[0] == 0x5au && rewrite_stream[1] == 0xa5u);

   status = run_rewrite_case(&test_ops_rewrite, 1, false, &bytes);
   CHECK_EQ("rewrite range status", status,
            (int32_t)VK_QUERY_RESULT_STATUS_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_KHR);
   CHECK_EQ("rewrite range unmaps", rewrite_unmaps, 2u);
   CHECK_EQ("rewrite range ref updates", lib.ref_update_calls, 0u);
   /* 改写回 1：两次失效都做过，写回一次都没做。 */
   CHECK_EQ("rewrite range sync invalidates", stream_sync_invalidate_calls, 2u);
   CHECK_EQ("rewrite range sync flushes", stream_sync_flush_calls, 0u);

   status = run_rewrite_case(&test_ops_rewrite, -1, false, &bytes);
   CHECK_EQ("rewrite refused status", status,
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);

   status = run_rewrite_case(&test_ops_rewrite, 0, true, &bytes);
   CHECK_EQ("rewrite map failure status", status,
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   CHECK_EQ("rewrite map failure calls", rewrite_calls, 0u);
   CHECK_EQ("rewrite map failure sync invalidates", stream_sync_invalidate_calls,
            0u);
   CHECK_EQ("rewrite map failure sync flushes", stream_sync_flush_calls, 0u);

   status = run_rewrite_case(&test_ops, 0, false, &bytes);
   CHECK_EQ("rewrite without the op status", status,
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   /* 接点表没有改写：完成处的失效已经做过（码流映射一次），改写一段一步都没走。 */
   CHECK_EQ("rewrite without the op maps", rewrite_maps, 1u);
   CHECK_EQ("rewrite without the op sync invalidates",
            stream_sync_invalidate_calls, 1u);
   CHECK_EQ("rewrite without the op sync flushes", stream_sync_flush_calls, 0u);
}

/* ------------------------------------------------------------------ */
/* 用例 2：连续 3 帧的用户序号                                          */
/* ------------------------------------------------------------------ */

static void
test_three_frames(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   uint32_t i;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);

   record_begin(cmd, session);
   for (i = 0; i < 3u; i++)
      record_encode(cmd, &frame);

   CHECK(run_cmd(queue, handle));

   CHECK_EQ("submit calls", stats.submit_calls, 3u);
   CHECK_EQ("user sequence 1", stats.user_seq[0], 1u);
   CHECK_EQ("user sequence 2", stats.user_seq[1], 2u);
   CHECK_EQ("user sequence 3", stats.user_seq[2], 3u);
   CHECK_EQ("result calls", fake.result_calls, 3u);
   CHECK_EQ("internal GPU entries", internal_gpu_entries, 0u);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 2b：进程内的用户序号（两条队列连着编）                          */
/* ------------------------------------------------------------------ */

/* 序号是进程内的一份计数，不是每条队列一份：两条队列各自从 1 起编会让第二条的第一帧
 * 又取 1（内核按"最近完成的那一项"回答，结果就串了）。这里两条队列连着编、中间不
 * 复位，序号必须是 1、2、3 连续递增。
 *
 * 日志里也不许出现"CPU wait timed out"：第二条队列的编码上下文是 fake_ctx_fence[3]，
 * 等待替身只认 [1] 时它的每一帧都当场超时（超时仍取结果、判定完成，这一帧照样编完，
 * 于是序号断言全绿而超时行混在日志里——旁路，不是把两段连着编）。下面这一条断言钉住
 * 它。 */
static void
test_user_seq_across_queues(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue1;
   struct panvk_video_queue *queue2;
   const char *log;
   uint32_t i;

   env_init();
   queue1 = queue_new();
   queue2 = queue_new();
   if (queue1 == NULL || queue2 == NULL)
      return;

   session = session_build(2u, true);

   cap_begin();
   /* 第一条队列编一帧：序号 1。 */
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   record_encode(cmd, &frame);
   CHECK(run_cmd(queue1, handle));
   CHECK_EQ("cross-queue seq 1", stats.user_seq[0], 1u);

   /* 第二条队列编两帧（序号接着 2、3）：中间不 env_init、不复位序号。 */
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   for (i = 0; i < 2u; i++)
      record_encode(cmd, &frame);
   CHECK(run_cmd(queue2, handle));
   log = cap_end();

   CHECK_EQ("cross-queue submits", stats.submit_calls, 3u);
   CHECK_EQ("cross-queue seq 2", stats.user_seq[1], 2u);
   CHECK_EQ("cross-queue seq 3", stats.user_seq[2], 3u);
   CHECK_EQ("cross-queue CPU wait timeouts",
            count_of(log, "CPU wait timed out"), 0u);

   panvk_video_queue_destroy(&queue2->vk);
   env_fini(queue1);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 3：九种拒绝                                                    */
/* ------------------------------------------------------------------ */

/* 一条不能编的帧：运行一段，回这条记录的结局。 */
static int32_t
run_refused(struct panvk_video_queue *queue, VkCommandPool *pool,
            struct panvk_video_session *session, const struct test_frame *frame)
{
   VkCommandBuffer handle = cmd_new(pool);
   struct panvk_video_cmd_buffer *cmd = cmd_of(handle);
   struct panvk_video_cmd_encode *encode;

   record_begin(cmd, session);
   encode = record_encode(cmd, frame);

   CHECK(run_cmd(queue, handle));

   return encode != NULL ? panvk_video_encode_status(encode)
                         : (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR;
}

static void
test_refusals(void)
{
   struct panvk_video_session *session;
   struct panvk_video_enc_session *enc;
   struct test_frame frame;
   VkCommandPool pool = VK_NULL_HANDLE;
   struct panvk_video_queue *queue;
   const char *log;
   char at_limit[64];

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   cap_begin();

   /* a. 会话未初始化（没有 RESET 的 CONTROL）。 */
   session = session_build(2u, false);
   frame = frame_default();
   CHECK_EQ("not initialized status", run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   CHECK_EQ("not initialized submits", stats.submit_calls, 0u);

   /* b. 只编帧内的会话没有绑会话内存：maxDpbSlots 0、没有 setup 槽。 */
   session = session_build(0u, true);
   frame = frame_default();
   frame.has_setup = false;
   CHECK_EQ("no session memory status", run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   CHECK_EQ("no session memory submits", stats.submit_calls, 0u);

   /* b2. 执行接点缺参考状态推进：这一种格式不能编（缺一个就不编）。 */
   session = session_build(2u, true);
   test_session.enc.ops = &test_ops_no_ref_update;
   frame = frame_default();
   CHECK_EQ("incomplete ops status", run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   CHECK_EQ("incomplete ops submits", stats.submit_calls, 0u);

   /* c. setup 图像的层距放不下本帧的一份重建帧。 */
   session = session_build(2u, true);
   enc = session->enc;
   enc->intra.bound = false;
   img_recon.image.video_enc.layer_stride_B =
      recon_total((uint32_t)PANVK_VIDEO_ENC_CODEC_H264, VEC_W, VEC_H) - 4096u;
   frame = frame_default();
   CHECK_EQ("short layer stride status", run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   CHECK_EQ("short layer stride submits", stats.submit_calls, 0u);
   img_recon.image.video_enc.layer_stride_B = 1u << 20;

   /* c2. setup 槽记下的 codedExtent 小于本帧：块地址按本帧算，编码核按本帧尺寸写，
    *     记下的尺寸更小时会写出这一层。 */
   session = session_build(2u, true);
   frame = frame_default();
   frame.setup_width = VEC_W / 2u;
   frame.setup_height = VEC_H / 2u;
   CHECK_EQ("setup extent status", run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   CHECK_EQ("setup extent submits", stats.submit_calls, 0u);

   /* d. 参考槽记下的 codedExtent 与本帧不同（硬件不缩放参考）。 */
   session = session_build(2u, true);
   frame = frame_default();
   frame.frame_type = (uint32_t)VENC_FRAME_P;
   frame.ref = (VkImageView)(void *)&img_ref.view;
   frame.ref_width = VEC_W / 2u;
   frame.ref_height = VEC_H / 2u;
   CHECK_EQ("reference extent status", run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   CHECK_EQ("reference extent submits", stats.submit_calls, 0u);

   /* e. 码流偏移不是 8 的倍数。 */
   session = session_build(2u, true);
   frame = frame_default();
   frame.dst_offset = 4u;
   CHECK_EQ("bitstream alignment status",
            run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   CHECK_EQ("bitstream alignment submits", stats.submit_calls, 0u);

   /* f. 输入图像的 codedOffset 不是 0（编码核从平面起点读）。 */
   session = session_build(2u, true);
   frame = frame_default();
   frame.src_offset_x = 16u;
   CHECK_EQ("coded offset status", run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   CHECK_EQ("coded offset submits", stats.submit_calls, 0u);

   /* g1. 输入亮度平面的地址**恰好**等于上限 0xFFE00000（向量起点 0x20000000 加
    *     0xDFE00000）：库与内核都按"值小于上限"判合格，取等即落在上限这一段里，必须
    *     拒绝（venc_wtab.h 的 VENC_WTAB_IOVA_LIMIT 原文、pan_wddm_kmod_video.h 的
    *     左闭右开区间）。上限之上（下一段）与恰好取等各走一遍，端点这一处才钉得住。 */
   session = session_build(2u, true);
   frame = frame_default();
   img_src.image.video.plane_offset_B[0] =
      (uint32_t)(TEST_VIDEO_ADDRESS_LIMIT - VEC_SRC_LUMA);
   CHECK_EQ("input address at limit status",
            run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   CHECK_EQ("input address at limit submits", stats.submit_calls, 0u);
   img_src.image.video.plane_offset_B[0] = 0u;

   /* g. 输入亮度平面的地址落在编码核的地址上限之上（向量起点 0x20000000 加
    *    0xDFFF0000 得 0xFFFF0000：低于 4 GiB、高于 0xFFE00000）：按上限拒绝，不等到
    *    4 GiB 才拒。层地址本身正常，把平面偏移抬到上限之上，走的就是输入平面那一处
    *    判定。 */
   session = session_build(2u, true);
   frame = frame_default();
   img_src.image.video.plane_offset_B[0] = 0xDFFF0000u;
   CHECK_EQ("input address limit status",
            run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   CHECK_EQ("input address limit submits", stats.submit_calls, 0u);
   img_src.image.video.plane_offset_B[0] = 0u;

   log = cap_end();

   /* 原因行各一次（同一原因只写第一次）。 */
   CHECK_EQ("reason: not reset",
            count_of(log, "has not been reset since it was created"), 1u);
   CHECK_EQ("reason: incomplete ops", count_of(log, "does not install the reference"),
            1u);
   CHECK_EQ("reason: session memory",
            count_of(log, "session memory is not bound"), 1u);
   CHECK_EQ("reason: layer stride",
            count_of(log, "does not fit the image's layer stride"), 1u);
   CHECK_EQ("reason: setup extent",
            count_of(log, "the setup picture's coded extent is smaller"), 1u);
   CHECK_EQ("reason: reference extent",
            count_of(log, "does not scale references"), 1u);
   CHECK_EQ("reason: offset alignment", count_of(log, "must be a multiple of 8"),
            1u);
   CHECK_EQ("reason: coded offset", count_of(log, "codedOffset must be 0"), 1u);
   CHECK_EQ("reason: input address limit",
            count_of(log, "the luma plane of the input image reaches past "
                          "0xFFE00000"), 1u);
   /* 这一条原因行由 g1（恰好等于上限）写下，因为同一原因只写第一次：取值必须是
    * 0xFFE00000 本身，与 g 那一段的 0xFFFF0000 分得开。没有 g1 这一段时这里为 0。 */
   snprintf(at_limit, sizeof(at_limit), "field=image.planeOffset value=%" PRIu64,
            (uint64_t)TEST_VIDEO_ADDRESS_LIMIT);
   CHECK_EQ("reason: input address at limit value", count_of(log, at_limit), 1u);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 3f：DPB 的分辨率变化（resolution_change_dpb_*）                */
/* ------------------------------------------------------------------ */

/* CTS 的 resolution_change_dpb_* 在同一个全尺寸 DPB 上编小尺寸的 GOP：DPB 图像的
 * setup/参考图片资源一直报全尺寸的 codedExtent，而本帧实际按小尺寸写。旧规则要求
 * 两者相等，全尺寸 DPB 上的小尺寸帧全被拒；新规则放宽 setup 到"不小于本帧"，参考按
 * 会话记下的那一槽实际写入尺寸判（必须相等，硬件不缩放参考）。三个子场景：a. 全尺寸
 * DPB + 小尺寸 IDR 通过；b. 同一槽先后写两帧同尺寸，P 帧通过；c. 写过的尺寸不同
 * （GOP 切换/DPB 复用），P 帧仍拒；d. CONTROL RESET 清掉每槽的写入尺寸。 */
#define DPB_SMALL_W 96u
#define DPB_SMALL_H 80u

static void
test_dpb_resolution_change(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *first;
   struct panvk_video_cmd_encode *second;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const char *log;

   /* a. 全尺寸 DPB（setup 的 codedExtent 是图像尺寸）+ 半尺寸 IDR。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   frame = frame_default();
   frame.width = DPB_SMALL_W;
   frame.height = DPB_SMALL_H;
   frame.setup_width = VEC_W;
   frame.setup_height = VEC_H;
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   first = record_encode(cmd, &frame);
   CHECK(run_cmd(queue, handle));
   CHECK_EQ("dpb small idr submits", stats.submit_calls, 1u);
   if (first != NULL)
      CHECK_EQ("dpb small idr status", panvk_video_encode_status(first),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
   CHECK(test_session.enc.slot_written[0].valid);
   CHECK_EQ("dpb small idr written width", test_session.enc.slot_written[0].width,
            DPB_SMALL_W);
   CHECK_EQ("dpb small idr written height",
            test_session.enc.slot_written[0].height, DPB_SMALL_H);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* b. 同一个槽先后写两帧同尺寸（in-place DPB）：第二帧的 P 参考按"实际写入尺寸"
    *    相等通过，图片资源报的 codedExtent 一直是全尺寸。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   frame = frame_default();
   frame.width = DPB_SMALL_W;
   frame.height = DPB_SMALL_H;
   frame.setup_width = VEC_W;
   frame.setup_height = VEC_H;
   frame.setup_slot = 0;
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   first = record_encode(cmd, &frame);
   frame.frame_type = (uint32_t)VENC_FRAME_P;
   frame.ref = (VkImageView)(void *)&img_ref.view;
   frame.ref_slot = 0;
   frame.ref_width = VEC_W;
   frame.ref_height = VEC_H;
   second = record_encode(cmd, &frame);
   CHECK(run_cmd(queue, handle));
   CHECK_EQ("dpb small p submits", stats.submit_calls, 2u);
   if (first != NULL)
      CHECK_EQ("dpb small p idr status", panvk_video_encode_status(first),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
   if (second != NULL)
      CHECK_EQ("dpb small p status", panvk_video_encode_status(second),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* c. 槽里写过的尺寸与本帧不同（GOP 切换/DPB 复用）：先写全尺寸一帧，再在同一个
    *    槽上编小尺寸的 P 帧，仍拒（不能拿全尺寸的重建帧当小尺寸的参考）。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   frame = frame_default();
   frame.setup_width = VEC_W;
   frame.setup_height = VEC_H;
   frame.setup_slot = 0;
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   first = record_encode(cmd, &frame);
   frame.width = DPB_SMALL_W;
   frame.height = DPB_SMALL_H;
   frame.frame_type = (uint32_t)VENC_FRAME_P;
   frame.ref = (VkImageView)(void *)&img_ref.view;
   frame.ref_slot = 0;
   frame.ref_width = VEC_W;
   frame.ref_height = VEC_H;
   second = record_encode(cmd, &frame);
   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();
   CHECK_EQ("dpb written size submits", stats.submit_calls, 1u);
   if (first != NULL)
      CHECK_EQ("dpb written size idr status", panvk_video_encode_status(first),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
   if (second != NULL)
      CHECK_EQ("dpb written size status", panvk_video_encode_status(second),
               (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   CHECK_EQ("dpb written size reason",
            count_of(log, "the reference picture was written at a different"),
            1u);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* d. CONTROL 的 RESET 清掉每槽的写入尺寸：参考状态一起清空，旧的尺寸不能留着。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   frame = frame_default();
   frame.width = DPB_SMALL_W;
   frame.height = DPB_SMALL_H;
   frame.setup_width = VEC_W;
   frame.setup_height = VEC_H;
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   record_encode(cmd, &frame);
   CHECK(run_cmd(queue, handle));
   CHECK(test_session.enc.slot_written[0].valid);
   {
      struct panvk_video_cmd_control *control;

      handle = cmd_new(&pool);
      cmd = cmd_of(handle);
      record_begin(cmd, session);
      control = record_control(cmd);
      if (control != NULL)
         control->flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR;
      CHECK(run_cmd(queue, handle));
   }
   CHECK(!test_session.enc.slot_written[0].valid);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 3b：参考核对被拒                                                */
/* ------------------------------------------------------------------ */

/* 第 4 步的拒绝路径：参考核对回非 0 → ERROR、不提交、参考状态一份不动（ref_update
 * 不调、会话的 refs 整份逐字节不变）、原因行一次。这一条路径此前没有用例覆盖
 * （lib.ref_check_reject 在全文件从未置真，test_ref_check 的拒绝分支是死代码）。 */
static void
test_ref_check_rejected(void)
{
   struct panvk_video_session *session;
   struct panvk_video_enc_session *enc;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *encode;
   struct test_frame frame = frame_default();
   struct panvk_video_enc_ref_state before;
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const char *log;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, true);
   enc = session->enc;
   /* 先摆一份有内容的参考状态：拒绝之后这份必须原样留着。 */
   memset(&before, 0, sizeof(before));
   before.count = 1u;
   before.slots[0].picture = (void *)&img_ref.image;
   before.slots[0].slot_index = 7u;
   before.slots[0].poc = 3u;
   before.slots[0].frame_num = 9u;
   before.slots[0].valid = true;
   memcpy(&enc->refs, &before, sizeof(before));

   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);
   lib.ref_check_reject = true;

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   CHECK_EQ("ref check reject submits", stats.submit_calls, 0u);
   CHECK_EQ("ref check reject updates", lib.ref_update_calls, 0u);
   CHECK_EQ("ref check reject log",
            count_of(log, "the test harness refuses the reference of POC 0"), 1u);
   CHECK(memcmp(&enc->refs, &before, sizeof(before)) == 0);
   if (encode != NULL)
      CHECK_EQ("ref check reject status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 3b 之二：参考核对通过、写表被拒                                  */
/* ------------------------------------------------------------------ */

/* 第 7 步的拒绝路径（第 4 步的参考核对已经通过）：写表接点回非 0 → ERROR、不提交、
 * 参考状态一份不动（ref_update 不调、会话的 refs 整份逐字节不变）、原因行一次。
 *
 * 这一条与上一段分开：上一段拒在第 4 步（核对自己回非 0），这一段拒在第 7 步，中间隔
 * 着取地址、码率帧开始与写表。若把"参考状态只在校对通过后推进"写错成"推进提前"，
 * 上一段红不了（它连第 5 步都没到），这一段会红。 */
static void
test_build_rejected(void)
{
   struct panvk_video_session *session;
   struct panvk_video_enc_session *enc;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *encode;
   struct test_frame frame = frame_default();
   struct panvk_video_enc_ref_state before;
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const char *log;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, true);
   enc = session->enc;
   /* 先摆一份有内容的参考状态：拒绝之后这份必须原样留着。 */
   memset(&before, 0, sizeof(before));
   before.count = 1u;
   before.slots[0].picture = (void *)&img_ref.image;
   before.slots[0].slot_index = 7u;
   before.slots[0].poc = 3u;
   before.slots[0].frame_num = 9u;
   before.slots[0].valid = true;
   memcpy(&enc->refs, &before, sizeof(before));

   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);
   lib.build_reject_code = VENC_H264_BUILD_REJ_TABLE;

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   /* 参考核对调过一次、且回 0：下面这一行写表被拒的原因行说明执行走到了第 7 步，也
    * 说明第 4 步没有拒。 */
   CHECK_EQ("build reject after ref check: ref check calls", lib.ref_check_calls, 1u);
   CHECK_EQ("build reject after ref check submits", stats.submit_calls, 0u);
   CHECK_EQ("build reject after ref check updates", lib.ref_update_calls, 0u);
   CHECK_EQ("build reject after ref check log",
            count_of(log, "venc_h264_build_ext: code"), 1u);
   CHECK(memcmp(&enc->refs, &before, sizeof(before)) == 0);
   if (encode != NULL)
      CHECK_EQ("build reject after ref check status",
               panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 3c：换算块缺失与"录制时标为不合格"分桶                          */
/* ------------------------------------------------------------------ */

/* 第 1 步与换算块缺失各一个原因桶：先运行一帧"录制时标为不合格"，再运行一帧没有换算块的
 * 记录，两行原因都要在日志里。两个桶合并时第二行会被前一次计数抑制，这条用例就红。 */
static void
test_translated_missing(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *unqualified;
   struct panvk_video_cmd_encode *missing;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const char *log;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   frame.unqualified = true;
   unqualified = record_encode(cmd, &frame);
   frame.unqualified = false;
   missing = record_encode_untranslated(cmd, &frame);

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   CHECK_EQ("missing submits", stats.submit_calls, 0u);
   CHECK_EQ("missing: unqualified line",
            count_of(log, "the test harness marks this frame unqualified"), 1u);
   CHECK_EQ("missing: translation line",
            count_of(log,
                     "the recorded translation of this frame is missing"), 1u);
   if (unqualified != NULL)
      CHECK_EQ("missing: unqualified status",
               panvk_video_encode_status(unqualified),
               (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   if (missing != NULL)
      CHECK_EQ("missing: translation status", panvk_video_encode_status(missing),
               (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 3d：执行的编码格式与会话的不同                                  */
/* ------------------------------------------------------------------ */

/* 录制一侧不核这一项（规范要求两者一致，录制只注释一句）：H.264 的会话加一条记成
 * H265 的记录 → ERROR、不提交，原因行写出两个取值。 */
static void
test_codec_mismatch(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *encode;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const char *log;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   frame.codec = (uint32_t)PANVK_VIDEO_ENC_CODEC_H265;
   encode = record_encode(cmd, &frame);

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   CHECK_EQ("codec submits", stats.submit_calls, 0u);
   CHECK_EQ("codec log field", count_of(log, "field=codec value=1"), 1u);
   CHECK_EQ("codec log values",
            count_of(log, "the frame record was made for codec 1 but the session "
                          "encodes codec 0"), 1u);
   if (encode != NULL)
      CHECK_EQ("codec status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 3e：层号 1 而层距 0                                             */
/* ------------------------------------------------------------------ */

/* 输入图像的层地址路径加解码一侧同一道守卫：层号在 0 之外而层距为 0 时拒绝（层地址
 * 会叠到平面起点上）。图像报两层，绑的是第 1 层。
 *
 * 守卫是与解码同口径的作为最后的处理：真实 vkCreateImage 在 arrayLayers > 1 时层距必非 0，所以
 * 下面 a 那一条只在层距 0 的畸形输入上出现。b 按真实形状走一遍（两层、层距非 0、绑
 * 第 1 层），证明守卫不误伤正常输入、这一帧仍然编完。c、d 核层号按视图的子资源范围
 * 换算：单层视图、起始层为 1 时 baseArrayLayer 0 落在图像第 1 层，baseArrayLayer 1
 * 超出视图的 layerCount 而拒绝。 */
static void
test_layer_guard(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *encode;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const char *log;

   /* a. 两层、层距 0、绑第 1 层：拒绝。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, true);
   img_src.image.vk.array_layers = 2u;
   img_src.view.layer_count = 2u;
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   frame.src_layer = 1u;
   encode = record_encode(cmd, &frame);

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   CHECK_EQ("layer guard submits", stats.submit_calls, 0u);
   CHECK_EQ("layer guard log",
            count_of(log, "no layer stride but a layer above 0"), 1u);
   /* 拒绝行里的字段名按绑定给：输入图像是 arrayStride（不是 DPB 的 layerStride）。 */
   CHECK_EQ("layer guard field name", count_of(log, "field=image.arrayStride"), 1u);
   if (encode != NULL)
      CHECK_EQ("layer guard status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);

   img_src.image.vk.array_layers = 1u;
   img_src.view.layer_count = 1u;
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* b. 两层、层距非 0、绑第 1 层：通过（这一帧编完，COMPLETE）。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, true);
   img_src.image.vk.array_layers = 2u;
   img_src.view.layer_count = 2u;
   img_src.image.video.array_stride_B = 1u << 20;
   frame = frame_default();
   frame.src_layer = 1u;
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   CHECK_EQ("layer guard positive submits", stats.submit_calls, 1u);
   CHECK_EQ("layer guard positive log",
            count_of(log, "no layer stride but a layer above 0"), 0u);
   if (encode != NULL)
      CHECK_EQ("layer guard positive status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);

   img_src.image.vk.array_layers = 1u;
   img_src.view.layer_count = 1u;
   img_src.image.video.array_stride_B = 0u;
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* c. 两层图像、单层视图、视图起始层为 1，baseArrayLayer 取 0：图像里的层号是
    *    1（视图起始层 + baseArrayLayer）。输入图像与 DPB 图像（setup 槽）都这样绑，
    *    写表里输入亮度起点与重建写的 FBC 头都落在第 1 层。这是多层 DPB 每槽一个单层
    *    视图的用法：不加视图的起始层，两处都会落到第 0 层。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, true);
   img_src.image.vk.array_layers = 2u;
   img_src.image.video.array_stride_B = 1u << 20;
   img_src.view.base_array_layer = 1u;
   img_src.view.layer_count = 1u;
   img_recon.image.vk.array_layers = 2u;
   img_recon.view.base_array_layer = 1u;
   img_recon.view.layer_count = 1u;
   frame = frame_default();
   frame.src_layer = 0u;
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   CHECK_EQ("view base layer submits", stats.submit_calls, 1u);
   if (encode != NULL)
      CHECK_EQ("view base layer status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
   if (stats.table_count != 0u) {
      struct panvk_video_enc_recon_layout recon;

      CHECK(panvk_video_enc_recon_layout((uint32_t)PANVK_VIDEO_ENC_CODEC_H264,
                                         VEC_W, VEC_H, &recon) == VK_SUCCESS);
      CHECK_EQ("view base layer input luma",
               table_reg_value(stats.table[0], 0x0280u),
               (uint32_t)(VEC_SRC_LUMA + (1u << 20)));
      CHECK_EQ("view base layer recon header",
               table_reg_value(stats.table[0], 0x028Cu),
               (uint32_t)(VEC_RECN + (1u << 20) + recon.fbc_header_offset_B));
   }
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* d. 同一个单层视图（起始层 1、layerCount 1）上 baseArrayLayer 取 1：图像有第 1
    *    层，但 baseArrayLayer 必须小于视图的 layerCount
    *    （VUID-VkVideoPictureResourceInfoKHR-baseArrayLayer-07175），拒绝；原因行写出
    *    视图的两项。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, true);
   img_src.image.vk.array_layers = 2u;
   img_src.image.video.array_stride_B = 1u << 20;
   img_src.view.base_array_layer = 1u;
   img_src.view.layer_count = 1u;
   frame = frame_default();
   frame.src_layer = 1u;
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   CHECK_EQ("view layer count submits", stats.submit_calls, 0u);
   if (encode != NULL)
      CHECK_EQ("view layer count status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   CHECK_EQ("view layer count log",
            count_of(log, "field=baseArrayLayer value=1 frame="), 1u);
   CHECK_EQ("view layer count reason",
            count_of(log, "view baseArrayLayer 1 layerCount 1, image arrayLayers "
                          "2"), 1u);

   img_src.image.vk.array_layers = 1u;
   img_src.image.video.array_stride_B = 0u;
   img_src.view.base_array_layer = 0u;
   img_src.view.layer_count = 1u;
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 4：判定的次序                                                  */
/* ------------------------------------------------------------------ */

/* 有 DPB 槽的会话（maxDpbSlots 2）而这一帧没有 setup 槽：执行一侧的作为最后的处理按 VUID-08377
 * 拒绝，原因写 VUID 与会话的 maxDpbSlots，不提交（录制一侧已先拒，这里核作为最后的处理）。 */
/* ------------------------------------------------------------------ */
/* 用例 1c：提交 VEPU580 前 Type 3 输入/输出 CLEAN                     */
/* ------------------------------------------------------------------ */

struct clean_sync_record {
   const struct panvk_device_memory *mem;
   uint64_t offset;
   uint64_t bytes;
   bool flush;
   uint32_t submit_calls;
};

static struct {
   struct clean_sync_record records[8];
   uint32_t count;
} clean_sync_log;

static void
fake_clean_sync(const struct panvk_buffer *buffer, uint64_t offset,
                uint64_t bytes, bool flush)
{
   if (clean_sync_log.count < ARRAY_SIZE(clean_sync_log.records)) {
      struct clean_sync_record *rec =
         &clean_sync_log.records[clean_sync_log.count];

      rec->mem = buffer != NULL ? buffer->mem : NULL;
      rec->offset = offset;
      rec->bytes = bytes;
      rec->flush = flush;
      rec->submit_calls = stats.submit_calls;
   }
   clean_sync_log.count++;
}

static void
test_submit_cache_clean(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *encode;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const uint64_t src0_off = 0u;
   const uint64_t src1_off = (uint64_t)VEC_STRIDE * VEC_H;
   const uint64_t src0_bytes = (uint64_t)VEC_STRIDE * VEC_H;
   const uint64_t src1_bytes = (uint64_t)VEC_STRIDE * (VEC_H / 2u);

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   memset(&clean_sync_log, 0, sizeof(clean_sync_log));
   /* Type 3：WB_MMAP | WB_MMAP_COHERENT。 */
   mem_src_luma.bo.flags = PAN_KMOD_BO_FLAG_WB_MMAP |
                           PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT;
   mem_src_chroma.bo.flags = PAN_KMOD_BO_FLAG_WB_MMAP |
                             PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT;
   mem_stream.bo.flags = PAN_KMOD_BO_FLAG_WB_MMAP |
                         PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT;
   panvk_video_enc_exec_test_stream_sync(fake_clean_sync);

   session = session_build(2u, true);
   test_session.enc.rc.mode = PANVK_VIDEO_ENC_RC_DISABLED;
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);
   CHECK(run_cmd(queue, handle));
   CHECK(encode != NULL);

   /* 两平面各一次 CLEAN，码流范围一次 CLEAN，全部在提交之前。 */
   CHECK_EQ("clean sync calls", clean_sync_log.count, 3u);
   if (clean_sync_log.count >= 3u) {
      CHECK(clean_sync_log.records[0].mem == &mem_src_luma.mem);
      CHECK_EQ("clean luma offset", clean_sync_log.records[0].offset,
               src0_off);
      CHECK_EQ("clean luma bytes", clean_sync_log.records[0].bytes,
               src0_bytes);
      CHECK(clean_sync_log.records[0].flush);
      CHECK_EQ("clean luma before submit", clean_sync_log.records[0].submit_calls,
               0u);
      CHECK(clean_sync_log.records[1].mem == &mem_src_chroma.mem);
      CHECK_EQ("clean chroma offset", clean_sync_log.records[1].offset,
               src1_off);
      CHECK_EQ("clean chroma bytes", clean_sync_log.records[1].bytes,
               src1_bytes);
      CHECK(clean_sync_log.records[1].flush);
      CHECK_EQ("clean chroma before submit",
               clean_sync_log.records[1].submit_calls, 0u);
      CHECK(clean_sync_log.records[2].mem == &mem_stream.mem);
      CHECK_EQ("clean stream offset", clean_sync_log.records[2].offset, 0u);
      CHECK_EQ("clean stream bytes", clean_sync_log.records[2].bytes,
               (uint64_t)VEC_STREAM_CAP);
      CHECK(clean_sync_log.records[2].flush);
      CHECK_EQ("clean stream before submit",
               clean_sync_log.records[2].submit_calls, 0u);
   }
   CHECK_EQ("clean submit calls", stats.submit_calls, 1u);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* 非 Type 3（只有 WB_MMAP，没有 COHERENT）：不做提交前 CLEAN。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   memset(&clean_sync_log, 0, sizeof(clean_sync_log));
   mem_src_luma.bo.flags = PAN_KMOD_BO_FLAG_WB_MMAP;
   mem_src_chroma.bo.flags = PAN_KMOD_BO_FLAG_WB_MMAP;
   mem_stream.bo.flags = PAN_KMOD_BO_FLAG_WB_MMAP;
   panvk_video_enc_exec_test_stream_sync(fake_clean_sync);

   session = session_build(2u, true);
   test_session.enc.rc.mode = PANVK_VIDEO_ENC_RC_DISABLED;
   pool = VK_NULL_HANDLE;
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);
   CHECK(run_cmd(queue, handle));
   CHECK(encode != NULL);
   CHECK_EQ("type2 clean sync calls", clean_sync_log.count, 0u);
   CHECK_EQ("type2 submit calls", stats.submit_calls, 1u);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

static void
test_setup_required(void)
{
   struct panvk_video_session *session;
   struct test_frame frame;
   VkCommandPool pool = VK_NULL_HANDLE;
   struct panvk_video_queue *queue;
   const char *log;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   frame = frame_default();
   frame.has_setup = false;

   cap_begin();
   CHECK_EQ("setup required status", run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   log = cap_end();
   CHECK_EQ("setup required submits", stats.submit_calls, 0u);
   CHECK_EQ("setup required reason",
            count_of(log, "VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08377"), 1u);
   CHECK_EQ("setup required maxDpbSlots", count_of(log, "maxDpbSlots 2"), 1u);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* 一帧同时满足两处不合格时报前一处的原因：第 1 步的"录制时标为不合格"压过一切，第 2
 * 步的"只编帧内未绑内存"压过第 3 步的码流偏移。 */
static void
test_refusal_order(void)
{
   struct panvk_video_session *session;
   struct test_frame frame;
   VkCommandPool pool = VK_NULL_HANDLE;
   struct panvk_video_queue *queue;
   const char *log;

   /* a. 只编帧内未绑内存 + 码流偏移不是 8 的倍数：报前者。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(0u, true);
   frame = frame_default();
   frame.has_setup = false;
   frame.dst_offset = 4u;

   cap_begin();
   CHECK_EQ("order status", run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   log = cap_end();
   CHECK_EQ("order submits", stats.submit_calls, 0u);
   CHECK_EQ("order reason: session memory",
            count_of(log, "session memory is not bound"), 1u);
   CHECK_EQ("order reason: no offset alignment",
            count_of(log, "must be a multiple of 8"), 0u);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* b. 录制时标为不合格 + 未绑内存 + 码流偏移：报第 1 步的原因，后面的一概不看。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(0u, true);
   frame = frame_default();
   frame.has_setup = false;
   frame.dst_offset = 4u;
   frame.unqualified = true;

   cap_begin();
   CHECK_EQ("unqualified status", run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   log = cap_end();
   CHECK_EQ("unqualified submits", stats.submit_calls, 0u);
   CHECK_EQ("unqualified reason",
            count_of(log, "the test harness marks this frame unqualified"), 1u);
   CHECK_EQ("unqualified: no session memory reason",
            count_of(log, "session memory is not bound"), 0u);
   CHECK_EQ("unqualified: no offset alignment reason",
            count_of(log, "must be a multiple of 8"), 0u);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 5：写表被拒、提交失败、提交回设备丢失                          */
/* ------------------------------------------------------------------ */

static void
test_failures(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_control *control;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;

   /* a. 写表被拒：不进帧结束、ERROR。会话开 CBR，码率模型因此能观察"没有进帧结束"。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, false);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   control = record_control(cmd);
   if (control != NULL)
      control_cbr(control);
   record_encode(cmd, &frame);
   lib.build_reject_code = VENC_H264_BUILD_REJ_TABLE;
   CHECK(run_cmd(queue, handle));
   CHECK_EQ("build reject submits", stats.submit_calls, 0u);
   CHECK_EQ("build reject frame ends",
            ((VENC_RC_STATE *)(void *)test_session.enc.rc.model)->FrameCount, 0u);
   CHECK_EQ("build reject results", fake.result_calls, 0u);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* b. 提交失败：ERROR，没有 0xE0A，队列不丢。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   record_encode(cmd, &frame);
   fake.submit_outcome = PAN_WDDM_VIDEO_CORE_FAILED;
   CHECK(run_cmd(queue, handle));
   CHECK_EQ("submit failed submits", stats.submit_calls, 1u);
   CHECK_EQ("submit failed results", fake.result_calls, 0u);
   CHECK(!vk_queue_is_lost(&queue->vk));
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* c. 提交回设备丢失：置队列丢失，0xE0A 不再取。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   record_encode(cmd, &frame);
   fake.submit_outcome = PAN_WDDM_VIDEO_CORE_DEVICE_LOST;
   CHECK(run_cmd(queue, handle));
   CHECK_EQ("lost submits", stats.submit_calls, 1u);
   CHECK_EQ("lost results", fake.result_calls, 0u);
   CHECK(vk_queue_is_lost(&queue->vk));
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 6：CPU 等超时、结果判定 3                                      */
/* ------------------------------------------------------------------ */

static void
test_wait_timeout(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_control *control;
   struct panvk_video_cmd_encode *encode;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const char *log;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);

   fake.wait_result = -ETIMEDOUT;
   fake.verdict = 3u;

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   CHECK_EQ("timeout results", fake.result_calls, 1u);
   CHECK_EQ("timeout log", count_of(log, "CPU wait timed out after 2000 ms"), 1u);
   CHECK_EQ("timeout log verdict", count_of(log, "field=verdict value=3"), 1u);
   if (encode != NULL)
      CHECK_EQ("timeout status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* b. 超时但补回的结果判为"完成"：超时不是失败——那一帧确实编完、位数已经花掉，
    *    按成功帧结束一次（码率模型进一帧），不 rc_skip，超时行仍写一次。（把这一支
    *    改成 rc_skip 时 FrameCount 的断言就红。）
    *
    *    这里不再断言日志里没有 "rate control skip"：那是码率模块的原因计数
    *    （panvk_video_enc_rc.c 的 rc_reason_count[]），模块级静态，env_init 只复位
    *    执行侧自己的桶（panvk_video_enc_exec_test_reset_reasons），同进程前面的用例
    *    早把 SKIP 桶用掉了——这一行永远为 0 个，是空断言，改坏了也不红。可红的守卫
    *    是下面的 FrameCount：这一支若改成 rc_skip，码率模型不会进这一帧，它就停在 0。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, false);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   control = record_control(cmd);
   if (control != NULL)
      control_cbr(control);
   encode = record_encode(cmd, &frame);

   fake.wait_result = -ETIMEDOUT;
   fake.verdict = (uint32_t)RKGPU_VID_ENC_RD_DONE;

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   CHECK_EQ("timeout done results", fake.result_calls, 1u);
   CHECK_EQ("timeout done log", count_of(log, "CPU wait timed out after 2000 ms"),
            1u);
   CHECK_EQ("timeout done frame ends",
            ((VENC_RC_STATE *)(void *)test_session.enc.rc.model)->FrameCount, 1u);
   if (encode != NULL)
      CHECK_EQ("timeout done status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 7：结果的 UserSeq 不符                                         */
/* ------------------------------------------------------------------ */

static void
test_result_mismatch(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *encode;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const char *log;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);

   fake.seq_bias = 1u;

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   CHECK_EQ("mismatch results", fake.result_calls, 1u);
   CHECK_EQ("mismatch log field", count_of(log, "field=UserSeq value=2"), 1u);
   if (encode != NULL)
      CHECK_EQ("mismatch status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 8：OVERFLOW 与 LENGTH_MAX 的结果判定                           */
/* ------------------------------------------------------------------ */

static void
test_insufficient(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *encode;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;

   /* a. 0x402C 的溢出位：venc_h264_finish_ext 回 OVERFLOW。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);
   fake.bs_ptr = 1u;
   CHECK(run_cmd(queue, handle));
   if (encode != NULL)
      CHECK_EQ("overflow status", panvk_video_encode_status(encode),
               (int32_t)
                  VK_QUERY_RESULT_STATUS_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_KHR);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* b. 参数集长度加 0x4000 超过容量：回 LENGTH_MAX。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);
   fake.bs_bytes[0] = VEC_STREAM_CAP + 1u;
   CHECK(run_cmd(queue, handle));
   if (encode != NULL)
      CHECK_EQ("length max status", panvk_video_encode_status(encode),
               (int32_t)
                  VK_QUERY_RESULT_STATUS_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_KHR);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 8b：内核按失败上报的码流溢出                                    */
/* ------------------------------------------------------------------ */

/* 内核把码流溢出（0x02C 的 bit4）按判定 2 上报，溢出时不置完成位；失败位是 0x02C 与
 * 错误掩码 0x3F0 相与。开发板实测：码流范围 4096 的 1080p IDR，内核写
 * "0x02c = 0x00000010, fail bits 0x00000010"。
 *   a. 判定 2、Status 0x10（开发板实测）：INSUFFICIENT_BITSTREAM_BUFFER_RANGE，原因行
 *      写 Status 的取值，不进第 11 步的结果判定，不进帧结束（CBR 模型的帧数仍为 0）。
 *   b. 判定 2、Status 0x11（完成位与溢出位）：失败位仍只有 0x10，同 a。
 *   c. 判定 2、Status 0x30（溢出位与总线写满）：失败位含溢出位，同 a。本驱动声明了
 *      码流范围不够的检测能力位，规范据此允许应用认定别的负值结局不是码流范围不够
 *      造成的，因此只要溢出过就报 INSUFFICIENT。
 *   c2. 判定 2、Status 0x20（只有总线写满，不含溢出位）：ERROR，写判定值。
 *   d. 溢出的一帧之后再编一帧 IDR（结果完成）：前一帧 INSUFFICIENT、这一帧 COMPLETE，
 *      两帧都提交、都取结果——用户态不因前一帧失败而挡下一帧。 */
static void
overflow_verdict_case(const char *name, uint32_t fail_status, int32_t want_status,
                      const char *want_log)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_control *control;
   struct panvk_video_cmd_encode *encode;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const char *log;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, false);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   control = record_control(cmd);
   if (control != NULL)
      control_cbr(control);
   encode = record_encode(cmd, &frame);

   fake.verdict = (uint32_t)RKGPU_VID_ENC_RD_FAIL;
   fake.status = fail_status;
   fake.bs_bytes[0] = 0u;

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   CHECK_EQ("overflow verdict results", fake.result_calls, 1u);
   CHECK_EQ("overflow verdict finish calls", lib.finish_calls, 0u);
   CHECK_EQ("overflow verdict ref updates", lib.ref_update_calls, 0u);
   CHECK_EQ("overflow verdict log", count_of(log, want_log), 1u);
   CHECK_EQ("overflow verdict frame ends",
            ((VENC_RC_STATE *)(void *)test_session.enc.rc.model)->FrameCount, 0u);
   /* rc_skip 本身：帧开始（提交之前，第 5 步）把"本帧已开始"置真，帧结束与 rc_skip
    * 都把它清掉；帧结束没有调（FrameCount 仍为 0）而"本帧已开始"为假，只能是 rc_skip
    * 清的。漏了 rc_skip 时它停在真，下一帧的帧开始会把这一帧当成未结束。 */
   CHECK_EQ("overflow verdict rc skipped",
            panvk_video_enc_rc_frame_started(&test_session.enc.rc), false);
   if (encode != NULL)
      CHECK_EQ(name, panvk_video_encode_status(encode), want_status);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

static void
test_overflow_verdict(void)
{
   const int32_t insufficient =
      (int32_t)VK_QUERY_RESULT_STATUS_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_KHR;
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *first;
   struct panvk_video_cmd_encode *next;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;

   overflow_verdict_case("overflow verdict a", 0x10u, insufficient,
                         "field=status value=16");
   overflow_verdict_case("overflow verdict b", 0x11u, insufficient,
                         "field=status value=17");
   overflow_verdict_case("overflow verdict c", 0x30u, insufficient,
                         "field=status value=48");
   overflow_verdict_case("overflow verdict c2", 0x20u,
                         (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR,
                         "field=verdict value=2");

   /* d. 溢出的一帧之后的下一帧 IDR。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   first = record_encode(cmd, &frame);
   next = record_encode(cmd, &frame);
   fake.first_differs = true;
   fake.first_verdict = (uint32_t)RKGPU_VID_ENC_RD_FAIL;
   fake.first_status = 0x10u;
   CHECK(run_cmd(queue, handle));
   CHECK_EQ("after overflow submits", stats.submit_calls, 2u);
   CHECK_EQ("after overflow results", fake.result_calls, 2u);
   CHECK_EQ("after overflow finish calls", lib.finish_calls, 1u);
   if (first != NULL)
      CHECK_EQ("after overflow first status", panvk_video_encode_status(first),
               insufficient);
   if (next != NULL)
      CHECK_EQ("after overflow next status", panvk_video_encode_status(next),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 9：CBR 首遍超标的重编                                          */
/* ------------------------------------------------------------------ */

static void
test_reencode(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_control *control;
   struct panvk_video_cmd_encode *encode;
   struct panvk_video_enc_exec_head feedback;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, false);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   control = record_control(cmd);
   if (control != NULL)
      control_cbr(control);
   frame.dst_range = REENC_STREAM_CAP;
   encode = record_encode(cmd, &frame);

   /* 首遍写 1,500,000 字节，第二遍照开发板实测的一帧应答。 */
   fake.bs_bytes[0] = REENC_FIRST_BYTES;
   fake.bs_bytes[1] = BOARD_BS_BYTES;

   CHECK(run_cmd(queue, handle));

   /* 两遍：两个用户序号、两次写表与提交，码流起点与重建帧相同。 */
   CHECK_EQ("reencode submits", stats.submit_calls, 2u);
   CHECK_EQ("reencode build calls", lib.build_calls, 2u);
   CHECK_EQ("reencode finish calls", lib.finish_calls, 2u);
   CHECK_EQ("reencode results", fake.result_calls, 2u);
   CHECK_EQ("reencode seq 1", stats.user_seq[0], 1u);
   CHECK_EQ("reencode seq 2", stats.user_seq[1], 2u);
   CHECK_EQ("reencode stream", lib.stream[1], lib.stream[0]);
   CHECK_EQ("reencode recon", lib.recn[1], lib.recn[0]);
   CHECK_EQ("reencode thumb", lib.thumb[1], lib.thumb[0]);
   CHECK(lib.qp[1] > lib.qp[0]);

   /* 帧结束只调一次：模型只推进了一帧。 */
   CHECK_EQ("reencode frame ends",
            ((VENC_RC_STATE *)(void *)test_session.enc.rc.model)->FrameCount, 1u);

   if (encode != NULL) {
      CHECK_EQ("reencode status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
      CHECK(panvk_video_encode_feedback(encode, &feedback));
      CHECK_EQ("reencode feedback bytes", feedback.feedback_bytes,
               BOARD_BS_BYTES);
   }

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 10：重编判定被拒（-EINVAL）                                    */
/* ------------------------------------------------------------------ */

/* 首遍超标的位数与用例 9 相同，但把重编判定的入口换成回 -EINVAL 的假入口：负值是码率
 * 一侧拒绝这个判定（第一遍已经成功），执行一侧必须保留第一遍——不编第二遍、不写
 * "overshot"日志、这一帧仍然按成功帧结束。 */
static void
test_reencode_refused(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_control *control;
   struct panvk_video_cmd_encode *encode;
   struct panvk_video_enc_exec_head feedback;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const char *log;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   session = session_build(2u, false);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   control = record_control(cmd);
   if (control != NULL)
      control_cbr(control);
   frame.dst_range = REENC_STREAM_CAP;
   encode = record_encode(cmd, &frame);

   /* 首遍写 1,500,000 字节（真的码率模型会要求重编）。 */
   fake.bs_bytes[0] = REENC_FIRST_BYTES;
   fake.bs_bytes[1] = BOARD_BS_BYTES;
   panvk_video_enc_exec_test_reencode(fake_reencode_refused);

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   CHECK_EQ("refused reencode calls", lib.reencode_calls, 1u);
   CHECK_EQ("refused reencode submits", stats.submit_calls, 1u);
   CHECK_EQ("refused reencode build calls", lib.build_calls, 1u);
   CHECK_EQ("refused reencode finish calls", lib.finish_calls, 1u);
   CHECK_EQ("refused reencode results", fake.result_calls, 1u);
   CHECK_EQ("refused reencode overshot log", count_of(log, "overshot its target"),
            0u);
   CHECK_EQ("refused reencode frame ends",
            ((VENC_RC_STATE *)(void *)test_session.enc.rc.model)->FrameCount, 1u);

   if (encode != NULL) {
      CHECK_EQ("refused reencode status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
      CHECK(panvk_video_encode_feedback(encode, &feedback));
      CHECK_EQ("refused reencode feedback bytes", feedback.feedback_bytes,
               REENC_FIRST_BYTES);
   }

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 12：码流起点加范围越过编码核的地址上限                          */
/* ------------------------------------------------------------------ */

/* 码流缓冲的映射落在上限之下 2 MiB 处，应用要 4 MiB：执行一侧按越过处截短到 1 MiB
 * 并写一行，交给编码库的容量因此是截短后的值（库按起点加容量减一写码流上界，上界
 * 0xFFDFFFFF 在库的写表校验之内）。上一个版本把上界取成 4 GiB，截短出来的码流上界
 * 正好是 0xFFFFFFFF，写表按 entry.value 拒绝，这一帧反而编不成。 */
static void
test_bitstream_truncated(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *encode;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const char *log;
   const uint32_t base = 0xFFD00000u;
   const uint32_t range = 0x00400000u;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   /* 码流缓冲的 32 位映射换到上限之下 2 MiB 处（句柄 5 是 mem_stream）。 */
   fake_map_va[5] = (uint64_t)base;

   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   frame.dst_range = range;
   encode = record_encode(cmd, &frame);

   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();

   /* 截短到上限为止：2 MiB。写表里的码流起点与容量取截短后的值，这一帧照旧成功。 */
   CHECK_EQ("truncated stream", lib.stream[0], base);
   CHECK_EQ("truncated capacity", lib.stream_cap[0],
            (uint32_t)(TEST_VIDEO_ADDRESS_LIMIT - base));
   CHECK_EQ("truncated log", count_of(log, "reaches past 0xFFE00000"), 1u);
   if (encode != NULL)
      CHECK_EQ("truncated status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);

   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 13：dstBufferRange 为 0（应用不给上界）                          */
/* ------------------------------------------------------------------ */

/* CTS 的唯一构造点把 VkVideoEncodeInfoKHR::dstBufferRange 写死成 0
 * （vktVideoTestUtils.cpp 的 getVideoEncodeInfo 根本不收这个参数），板上每一个 encode
 * 帧都是它；规范对这一项只约束"不大于 size - dstBufferOffset"与对齐，0 本身合法，含义
 * 是应用不给上界。这里钉住三件事：0 不再被拒、容量取到缓冲末尾、偏移顶到缓冲末尾而
 * 一个字节都不剩时仍然拒（那时没有码流可写）。 */
static void
test_bitstream_range_zero(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *encode;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const char *log;

   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;

   /* a. 范围 0、偏移 0：容量取整块码流缓冲。 */
   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   frame.dst_offset = 0u;
   frame.dst_range = 0u;
   encode = record_encode(cmd, &frame);
   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();
   CHECK_EQ("zero range capacity", lib.stream_cap[0],
            (uint32_t)STREAM_BUFFER_BYTES);
   CHECK_EQ("zero range not refused", count_of(log, "field=dstBufferRange"), 0u);
   if (encode != NULL)
      CHECK_EQ("zero range status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* b. 范围 0、偏移 1 MiB：容量取剩下的部分（与 VK_WHOLE_SIZE 同一路）。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   frame.dst_offset = 1u << 20;
   frame.dst_range = 0u;
   encode = record_encode(cmd, &frame);
   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();
   CHECK_EQ("zero range offset capacity", lib.stream_cap[0],
            (uint32_t)(STREAM_BUFFER_BYTES - (1u << 20)));
   CHECK_EQ("zero range offset not refused", count_of(log, "field=dstBufferRange"),
            0u);
   if (encode != NULL)
      CHECK_EQ("zero range offset status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* c. 偏移顶在缓冲末尾、范围 0：一个字节都不剩，仍然拒（否则写表拿到容量 0）。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   frame = frame_default();
   frame.dst_offset = (VkDeviceSize)STREAM_BUFFER_BYTES;
   frame.dst_range = 0u;
   cap_begin();
   CHECK_EQ("zero range past end status",
            run_refused(queue, &pool, session, &frame),
            (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   log = cap_end();
   CHECK_EQ("zero range past end refused",
            count_of(log, "field=dstBufferRange"), 1u);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 11：判定未定与表外的取值                                        */
/* ------------------------------------------------------------------ */


static void
test_verdicts(void)
{
   struct panvk_video_session *session;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *encode;
   struct test_frame frame = frame_default();
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer handle;
   struct panvk_video_queue *queue;
   const char *log;

   /* a. 未定（判定 0）。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);
   fake.verdict = (uint32_t)RKGPU_VID_ENC_RD_NONE;
   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();
   CHECK_EQ("undecided log", count_of(log, "field=verdict value=0"), 1u);
   if (encode != NULL)
      CHECK_EQ("undecided status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);

   /* b. 表外的取值（页错误 4 之后的一个数：5）。 */
   env_init();
   queue = queue_new();
   if (queue == NULL)
      return;
   session = session_build(2u, true);
   handle = cmd_new(&pool);
   cmd = cmd_of(handle);
   record_begin(cmd, session);
   encode = record_encode(cmd, &frame);
   fake.verdict = (uint32_t)RKGPU_VID_ENC_RD_FAULT + 1u;
   cap_begin();
   CHECK(run_cmd(queue, handle));
   log = cap_end();
   CHECK_EQ("undefined verdict log", count_of(log, "field=verdict value=5"), 1u);
   if (encode != NULL)
      CHECK_EQ("undefined verdict status", panvk_video_encode_status(encode),
               (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR);
   env_fini(queue);
   panvk_DestroyCommandPool(device_handle(), pool, NULL);
}

/* ------------------------------------------------------------------ */
/* 入口                                                                */
/* ------------------------------------------------------------------ */

int
main(void)
{
   setvbuf(stdout, NULL, _IONBF, 0);
   /* 日志先写临时文件，结束时回放（中途 return 由 atexit 回放） */
   video_test_stderr_begin();

   offline = calloc(1, sizeof(*offline));
   if (offline == NULL) {
      printf("FAIL: no host memory for the offline device\n");
      return 1;
   }

   test_one_frame();
   test_slice_rewrite();
   test_submit_cache_clean();
   test_setup_required();
   test_three_frames();
   test_user_seq_across_queues();
   test_refusals();
   test_dpb_resolution_change();
   test_ref_check_rejected();
   test_build_rejected();
   test_translated_missing();
   test_codec_mismatch();
   test_layer_guard();
   test_refusal_order();
   test_failures();
   test_wait_timeout();
   test_result_mismatch();
   test_insufficient();
   test_overflow_verdict();
   test_reencode();
   test_reencode_refused();
   test_verdicts();
   test_bitstream_truncated();
   test_bitstream_range_zero();

   free(offline);

   video_test_stderr_replay();

   if (failures != 0) {
      printf("panvk_video_enc_exec: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_video_enc_exec: all checks passed\n");

   return 0;
}
