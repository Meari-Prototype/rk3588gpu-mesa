/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC

/*
 * panvk_video_b10.c --
 *     10 位解码的紧凑参考面与应用 P010 图像之间的转换（H.265 Main 10 与 VP9
 *     profile 2）。
 *
 *     解码单元写不了 P010：VDPU381 的 10 位输出只有 RK 紧凑 10 位（一行 4 个样本
 *     5 字节，低位在前；见 src/rockchip/vcore/VideoB10State.h 的文件头）。因此
 *     10 位会话的输出目标是会话自有的紧凑面（按 DXVA 表面号一块，第一次作当前帧
 *     时建；含没有 setup 槽时的临时号 maxDpbSlots），编码单元解完由本文件把紧凑面
 *     转成应用的 G10X6 图像（两个平面，一个样本 16 位）。
 *
 *     三件事：
 *
 *       1. 紧凑面：每表面号一块，字节数取 VideoFormat.h 的 P010 解码布局（紧凑
 *          行距与 64 行对齐高；与公共层的 heap_compact_ref_bytes 同一组公式），
 *          另加 16 字节末尾余量并按 4096 取整（着色器读一组 5 字节所在的 8 字节
 *          窗口，最后一行那次读不越出块；D3D12 的紧凑面同样是这一口径）。块用
 *          panvk_video_gpu_block_create（CPU 映射常驻、带 32 位视频地址）。
 *
 *       2. 转换着色器：用 nir_builder 写成计算着色器，经设备已有的 vk_meta
 *          （device->meta）建管线与推常量布局，按 key 缓存。一个调用转一行里的一
 *          组 4 个样本：读 5 字节（10 位源）或 4 字节（8 位源）所在的 8 字节对齐
 *          窗口，写两个 32 位字；行末不满一组时只改要写的半字，其余半字保持原样。
 *          算法与 VideoB10State.h 的 b10Sample、D3D12 的
 *          internal_shaders/b10_convert.comp 逐位相同：10 位源 4 个样本 5 字节、
 *          值左移 6；8 位源值左移 8。推常量是源、目的设备地址、两个行距、每行
 *          样本数、行数与源位深。
 *
 *       3. 时机：公共层 CPU 等到本帧视频作业之后调 convert（panvk_video_core.cpp
 *          的接点），本文件取内部 GPU 队列的命令缓冲，两趟派发（亮度、色度），
 *          提交并 CPU 等到完成。失败时这一帧报 ERROR，紧凑面与参考仍是对的，应用
 *          图像保持旧内容。着色器在 Mali 上执行，两趟派发的地址都是内存对象的
 *          GPU 地址（panvk_device_memory 的 addr.dev，PanVK 的缓冲与图像用的同一个
 *          地址）：源是紧凑面那一块的 GPU 地址，目的是应用图像的内存 GPU 地址加
 *          绑定偏移、层距与平面偏移（视频图像恒为线性）。32 位视频地址只交给解码
 *          单元，不交给着色器；D3D12 的同一个转换也是这样取地址。写完的可见性由
 *          提交末尾的 L2 清理与应用的屏障保证（内核在每个 Mali 作业开头清并失效
 *          L2）。
 *
 *     本文件是 Windows 档的 .c，只在 libpanvk 里编：包含 kmod 的视频头（经
 *     panvk_video.h 的实现段）与 PanVK 的设备。它不包含 vcore_decode.h。
 */

/* 本文件要看 panvk_video.h 的会话定义与 panvk_video_gpu.h / panvk_video_queue.h
 * 的实现段，在包含任何头之前打开实现段的开关。 */
#define PANVK_VIDEO_DEVICE_IMPL 1

/* kmod 的视频头会带进 windows.h / d3dkmthk.h，两个宏必须先于任何可能引入它们的头
 * （照 csf/panvk_vX_gpu_queue.c 的文件头）。 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef NOMINMAX
#define NOMINMAX 1
#endif

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* nir_builder.h 的一处缩进在 clang 下报 -Wmisleading-indentation（上游的写法，与本
 * 文件无关）；其它包含它的文件同样在包含处关掉这一条。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

#include "vk_meta.h"
#include "vk_queue.h"

#include "util/log.h"
#include "util/macros.h"
#include "util/ralloc.h"
#include "util/u_atomic.h"

#include "panvk_device.h"
#include "panvk_device_memory.h"
#include "panvk_video.h"
#include "panvk_video_gpu.h"
#include "panvk_video_queue.h"

#include "rockchip/vcore/VideoFormat.h"
#include "rockchip/vcore/VideoFormatLayout.h"

/* ------------------------------------------------------------------ */
/* 与 panvk_video_decode.c、panvk_video_core.cpp 交接的入口             */
/* ------------------------------------------------------------------ */

/* 实现接口与单测接口的前置声明（本文件没有单独的头，声明在用到它的文件里各写一份，
 * 两处必须同步修改）。 */

/* 本帧的紧凑面：面号 surface 的那一块第一次用时建出；dst_luma、dst_chroma 是本帧
 * 应用图像两个平面的 GPU 地址（内存对象的 GPU 地址加绑定偏移、层距与平面偏移，
 * 由执行一侧算出），dst_stride 是它的行距，留给随后的 convert。成功回 0，紧凑面
 * 两个平面的 32 位视频地址、行距与对齐高度写出 *out_*（给解码单元）；失败回 -1
 * （原因已写）。 */
int
panvk_video_b10_prepare(void *session_ctx, uint32_t surface, uint64_t dst_luma,
                        uint64_t dst_chroma, uint32_t dst_stride,
                        uint32_t width, uint32_t height,
                        uint32_t *out_luma, uint32_t *out_chroma,
                        uint32_t *out_stride, uint32_t *out_aligned_height);

/* 把本帧紧凑面转成应用的 P010（公共层 VideoCoreFrameSink 的 convert，在本帧视频
 * 作业完成之后调）：两趟派发（亮度、色度）在内部 GPU 队列上提交并 CPU 等到完成。
 * src_bits 是交给库的位深（10 或 8）。成功回 0；失败回 -1（原因已写），公共层把
 * 这一帧报 FAILED（stage "P010"）。 */
int
panvk_video_b10_convert(void *session_ctx, uint32_t src_bits);

/* 紧凑面一块的字节数（宽高按会话的编码尺寸取）：P010 解码布局的紧凑亮度加紧凑
 * 色度，另加 16 字节末尾余量，按 4096 取整。单测用它核对口径。 */
uint64_t
panvk_video_b10_surface_bytes(uint32_t width, uint32_t height);

/* 转换着色器的 CPU 参照：与着色器同一份算法（按 4 个样本一组、8 字节窗口，行末
 * 不满一组只改要写的半字），用来与 VideoB10State.h 的 b10Sample 对照。只给单测与
 * 排障用，不在解码路径上。 */
void
panvk_video_b10_unpack_plane(const uint8_t *src, uint64_t src_pitch,
                             uint32_t rows, uint32_t samples, uint32_t src_bits,
                             uint8_t *dst, uint64_t dst_pitch);

/* 推常量的字段偏移与字节数（单测核对着色器的布局）。offsets 依次是 src、dst、
 * src_stride、dst_stride、samples、rows、src_bits，共 7 项。 */
void
panvk_video_b10_push_layout(uint32_t *offsets, uint32_t *bytes);

/* 紧凑面块的建拆换成假入口（NULL 恢复 panvk_video_gpu_block_create/destroy）。
 * 主机单测用它核按帧实际尺寸建面与同槽先小后大的重建，不碰设备与显存。 */
typedef int (*panvk_video_b10_block_create_fn)(
   struct panvk_device *device, uint64_t bytes,
   struct panvk_video_gpu_block **out_block, uint32_t *out_alloc,
   uint64_t *out_size, uint64_t *out_va);
typedef void (*panvk_video_b10_block_destroy_fn)(
   struct panvk_device *device, struct panvk_video_gpu_block **io_block,
   bool keep_va);

void
panvk_video_b10_test_block_hooks(panvk_video_b10_block_create_fn create,
                                 panvk_video_b10_block_destroy_fn destroy);

/* 转换着色器的 NIR：建管线时交给 vk_meta 的那一份（每次调用新建一份，调用方用完
 * ralloc_free）。单测取它做校验、逐调用求值，并经驱动的编译入口编出二进制。 */
struct nir_shader *
panvk_video_b10_build_shader(void);

/* ------------------------------------------------------------------ */
/* 失败的原因                                                          */
/* ------------------------------------------------------------------ */

enum panvk_video_b10_reason {
   PANVK_VIDEO_B10_REASON_PENDING = 0,
   PANVK_VIDEO_B10_REASON_SESSION,
   PANVK_VIDEO_B10_REASON_SURFACE,
   PANVK_VIDEO_B10_REASON_LAYOUT,
   PANVK_VIDEO_B10_REASON_BLOCK,
   PANVK_VIDEO_B10_REASON_GPU,
   PANVK_VIDEO_B10_REASON_PIPELINE,
   PANVK_VIDEO_B10_REASON_CMDBUF,
   PANVK_VIDEO_B10_REASON_SRC_BITS,
   PANVK_VIDEO_B10_REASON_SUBMIT,
   PANVK_VIDEO_B10_REASON_GPU_ADDRESS,
   PANVK_VIDEO_B10_REASON_COUNT,
};

static uint32_t b10_reason_count[PANVK_VIDEO_B10_REASON_COUNT];

/* 同一原因在进程里只写第一次全文，此后只计数：应用反复提交同一种不合格的帧时日志
 * 不被重复行占满。 */
static bool
b10_reason_first(enum panvk_video_b10_reason reason)
{
   return p_atomic_inc_return(&b10_reason_count[reason]) == 1;
}

/* ------------------------------------------------------------------ */
/* 紧凑面的几何                                                        */
/* ------------------------------------------------------------------ */

/* P010 解码布局的紧凑行距与 64 行对齐高（VideoFormat.h）。宽高非 0 时两者都非 0；
 * 布局函数不受理时回 -1。 */
static int
b10_geometry(uint32_t width, uint32_t height, uint64_t *out_pitch,
             uint32_t *out_aligned)
{
   struct VfmtLayout surf;

   memset(&surf, 0, sizeof surf);
   vfmtComputeLayout(vfmtGetInfo(DXGIF_P010), width, height, 1, 1, &surf);
   if (surf.compact_pitch == 0u || surf.aligned_height == 0u)
      return -1;
   *out_pitch = surf.compact_pitch;
   *out_aligned = surf.aligned_height;
   return 0;
}

uint64_t
panvk_video_b10_surface_bytes(uint32_t width, uint32_t height)
{
   uint64_t pitch = 0;
   uint32_t aligned = 0;
   uint64_t bytes;

   if (b10_geometry(width, height, &pitch, &aligned) != 0)
      return 0;
   bytes = pitch * aligned + pitch * (uint64_t)(aligned / 2u);
   return vfmtAlignUp(bytes + 16u, 4096);
}

/* ------------------------------------------------------------------ */
/* 一帧的紧凑面与应用图像                                              */
/* ------------------------------------------------------------------ */

/* 本帧留给 convert 的登记：应用图像的两个平面地址与行距。工作线程执行一帧的期间
 * 先 prepare 再 end_frame（公共层在同一线程、同一帧里调 convert），因此放在线程本地
 * 就够了，不需要碰会话结构。session 与 surface 用来核 convert 与 prepare 是同一帧。 */
struct b10_pending {
   const struct panvk_video_session *session;
   uint32_t surface;
   uint64_t dst_luma;
   uint64_t dst_chroma;
   uint32_t dst_stride;
   uint32_t width;
   uint32_t height;
   uint32_t src_aligned;
   uint64_t src_pitch;
   bool valid;
};

static _Thread_local struct b10_pending b10_pending;

static panvk_video_b10_block_create_fn b10_block_create_hook;
static panvk_video_b10_block_destroy_fn b10_block_destroy_hook;

void
panvk_video_b10_test_block_hooks(panvk_video_b10_block_create_fn create,
                                 panvk_video_b10_block_destroy_fn destroy)
{
   b10_block_create_hook = create;
   b10_block_destroy_hook = destroy;
}

static int
b10_block_create(struct panvk_device *device, uint64_t bytes,
                 struct panvk_video_gpu_block **out_block, uint32_t *out_alloc,
                 uint64_t *out_size, uint64_t *out_va)
{
   if (b10_block_create_hook != NULL)
      return b10_block_create_hook(device, bytes, out_block, out_alloc, out_size,
                                   out_va);
   return panvk_video_gpu_block_create(device, bytes, out_block, out_alloc,
                                       out_size, out_va);
}

static void
b10_block_destroy(struct panvk_device *device,
                  struct panvk_video_gpu_block **io_block, bool keep_va)
{
   if (b10_block_destroy_hook != NULL) {
      b10_block_destroy_hook(device, io_block, keep_va);
      return;
   }
   panvk_video_gpu_block_destroy(device, io_block, keep_va);
}

/* 面号 surface 的紧凑面，没有时建出并记进会话的紧凑面表（拆会话时按同一张表放）。
 * 已有的一块装不下本帧（如 VP9 分辨率变大复用槽号）时先拆再按新字节数重建。
 * 失败写一行原因并回 NULL。 */
static struct panvk_video_gpu_block *
b10_surface(struct panvk_video_session *session, uint32_t surface, uint64_t pitch,
            uint32_t aligned, uint32_t width, uint32_t height)
{
   struct panvk_video_gpu_block *block;
   uint32_t alloc = 0;
   uint64_t size = 0;
   uint64_t va = 0;
   uint64_t bytes;

   bytes = pitch * aligned + pitch * (uint64_t)(aligned / 2u);
   bytes = vfmtAlignUp(bytes + 16u, 4096);

   block = session->compact[surface];
   if (block != NULL) {
      if (block->size >= bytes)
         return block;
      b10_block_destroy(session->device, &session->compact[surface], false);
   }

   if (b10_block_create(session->device, bytes, &block, &alloc, &size, &va) !=
       0) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_BLOCK)) {
         mesa_loge("panvk: video compact surface %u is not created "
                   "(object=video session %p field=bytes value=%" PRIu64
                   " %ux%u; the frame is not submitted)",
                   surface, (void *)session, bytes, width, height);
      }
      return NULL;
   }
   session->compact[surface] = block;
   return block;
}

int
panvk_video_b10_prepare(void *session_ctx, uint32_t surface, uint64_t dst_luma,
                        uint64_t dst_chroma, uint32_t dst_stride,
                        uint32_t width, uint32_t height,
                        uint32_t *out_luma, uint32_t *out_chroma,
                        uint32_t *out_stride, uint32_t *out_aligned_height)
{
   struct panvk_video_session *session = (struct panvk_video_session *)session_ctx;
   struct panvk_video_gpu_block *block;
   uint64_t pitch = 0;
   uint64_t chroma = 0;
   uint32_t aligned = 0;

   if (out_luma != NULL)
      *out_luma = 0;
   if (out_chroma != NULL)
      *out_chroma = 0;
   if (out_stride != NULL)
      *out_stride = 0;
   if (out_aligned_height != NULL)
      *out_aligned_height = 0;

   if (session == NULL || session->video == NULL || session->compact == NULL) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_SESSION)) {
         mesa_loge("panvk: a 10-bit frame has no compact surface table "
                   "(object=video session %p field=videoDevice value=%s "
                   "surface=%u; the frame is not submitted)", (void *)session,
                   session != NULL && session->video != NULL ? "valid"
                                                             : "NULL", surface);
      }
      return -1;
   }
   if (out_luma == NULL || out_chroma == NULL || out_stride == NULL ||
       out_aligned_height == NULL) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_SURFACE)) {
         mesa_loge("panvk: the compact surface of a 10-bit frame has no output "
                   "(object=video session %p field=out value=NULL surface=%u; "
                   "the frame is not submitted)", (void *)session, surface);
      }
      return -1;
   }
   if (surface >= PANVK_VIDEO_SURFACE_COUNT) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_SURFACE)) {
         mesa_loge("panvk: the compact surface number of a 10-bit frame is out "
                   "of range (object=video session %p field=surface value=%u "
                   "limit=%u; the frame is not submitted)", (void *)session,
                   surface, (unsigned)PANVK_VIDEO_SURFACE_COUNT);
      }
      return -1;
   }
   if (b10_geometry(width, height, &pitch, &aligned) != 0) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_LAYOUT)) {
         mesa_loge("panvk: the compact surface layout of a 10-bit frame is "
                   "empty (object=video session %p field=compactPitch "
                   "value=%" PRIu64 " %ux%u; the frame is not submitted)",
                   (void *)session, pitch, width, height);
      }
      return -1;
   }

   block = b10_surface(session, surface, pitch, aligned, width, height);
   if (block == NULL)
      return -1;
   chroma = block->va + pitch * aligned;
   if (block->va == 0u || chroma > 0xFFFFFFFFull) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_BLOCK)) {
         mesa_loge("panvk: the compact surface of a 10-bit frame is not below "
                   "4 GiB (object=video session %p field=luma value=0x%llX "
                   "chroma=0x%llX surface=%u; the frame is not submitted)",
                   (void *)session, (unsigned long long)block->va,
                   (unsigned long long)chroma, surface);
      }
      return -1;
   }

   b10_pending.session = session;
   b10_pending.surface = surface;
   b10_pending.dst_luma = dst_luma;
   b10_pending.dst_chroma = dst_chroma;
   b10_pending.dst_stride = dst_stride;
   b10_pending.width = width;
   b10_pending.height = height;
   b10_pending.src_aligned = aligned;
   b10_pending.src_pitch = pitch;
   b10_pending.valid = true;

   *out_luma = (uint32_t)block->va;
   *out_chroma = (uint32_t)chroma;
   *out_stride = (uint32_t)pitch;
   *out_aligned_height = aligned;
   return 0;
}

/* ------------------------------------------------------------------ */
/* 转换着色器                                                          */
/* ------------------------------------------------------------------ */

/* 推常量的形状（着色器的字段偏移与字节数由下面的单测入口按它回答）。 */
struct b10_push {
   uint64_t src;        /* 紧凑平面这一趟的第一个样本组（GPU 地址） */
   uint64_t dst;        /* P010 平面这一趟的第一个样本组（GPU 地址） */
   uint32_t src_stride; /* 紧凑平面一行的字节数 */
   uint32_t dst_stride; /* P010 平面一行的字节数 */
   uint32_t samples;    /* 每行的样本数：亮度 = 宽，色度 = 宽（Cb、Cr 交错） */
   uint32_t rows;       /* 行数：亮度 = 高，色度 = 高 / 2 */
   uint32_t src_bits;   /* 源位深：8 或 10 */
};

_Static_assert(offsetof(struct b10_push, src) == 0u, "push layout");
_Static_assert(offsetof(struct b10_push, dst) == 8u, "push layout");
_Static_assert(offsetof(struct b10_push, src_stride) == 16u, "push layout");
_Static_assert(offsetof(struct b10_push, dst_stride) == 20u, "push layout");
_Static_assert(offsetof(struct b10_push, samples) == 24u, "push layout");
_Static_assert(offsetof(struct b10_push, rows) == 28u, "push layout");
_Static_assert(offsetof(struct b10_push, src_bits) == 32u, "push layout");
_Static_assert(sizeof(struct b10_push) == 40u, "push layout");

void
panvk_video_b10_push_layout(uint32_t *offsets, uint32_t *bytes)
{
   if (offsets != NULL) {
      offsets[0] = (uint32_t)offsetof(struct b10_push, src);
      offsets[1] = (uint32_t)offsetof(struct b10_push, dst);
      offsets[2] = (uint32_t)offsetof(struct b10_push, src_stride);
      offsets[3] = (uint32_t)offsetof(struct b10_push, dst_stride);
      offsets[4] = (uint32_t)offsetof(struct b10_push, samples);
      offsets[5] = (uint32_t)offsetof(struct b10_push, rows);
      offsets[6] = (uint32_t)offsetof(struct b10_push, src_bits);
   }
   if (bytes != NULL)
      *bytes = (uint32_t)sizeof(struct b10_push);
}

/* 推常量里的一项（num_components 1）。 */
static nir_def *
b10_pc(nir_builder *b, unsigned bit_size, unsigned field)
{
   return nir_load_push_constant(b, 1, bit_size, nir_imm_int(b, (int)field));
}

/* 一行 row 里第 group 组（4 个样本）的源地址相对行的起点：8 位源每组 4 字节、10 位
 * 源每组 5 字节，两者都从 4 字节对齐的窗口读 8 字节。 */
static nir_def *
b10_src_window(nir_builder *b, nir_def *src, nir_def *src_stride, nir_def *row,
               nir_def *group, nir_def *is8)
{
   nir_def *group_bytes = nir_bcsel(b, is8, nir_imul_imm(b, group, 4u),
                                    nir_imul_imm(b, group, 5u));
   nir_def *aligned = nir_iand_imm(b, group_bytes, 0xFFFFFFFCu);
   nir_def *offset = nir_iadd(b, nir_imul(b, row, src_stride), aligned);
   nir_def *addr = nir_iadd(b, src, nir_u2u64(b, offset));
   nir_def *lo = nir_load_global(b, 1, 32, addr);
   nir_def *hi = nir_load_global(b, 1, 32, nir_iadd_imm(b, addr, 4));

   /* 10 位源的窗口从 4 字节对齐处读起，组起点可能在窗口内偏移 0～3 字节；8 位源的
    * 组起点就是字边界（每 4 个样本一个字节）。
    *
    * NIR 的移位指令（ishl、ishr、ushr）被移的数可以是任意位宽，移位量固定是 32 位
    * （nir_opcodes.py 的 shift 一类，第二个操作数是 tuint32）。移位量给成 64 位时
    * nir_builder 在建指令时断言。窗口是无符号的位串，用逻辑右移。 */
   nir_def *shift = nir_ishl_imm(b, nir_isub(b, group_bytes, aligned), 3);

   return nir_ushr(b, nir_pack_64_2x32_split(b, lo, hi), shift);
}

/* 4 个样本的值（P010 的 16 位样值）：10 位源取 10 位左移 6，8 位源取 8 位左移 8。 */
static void
b10_samples(nir_builder *b, nir_def *bits, nir_def *is8, nir_def *out[4])
{
   for (unsigned k = 0; k < 4; k++) {
      /* 常数移位量经 nir_ushr_imm 给出，它按 32 位建移位量。 */
      nir_def *eight = nir_ishl_imm(
         b, nir_u2u32(b, nir_iand_imm(b, nir_ushr_imm(b, bits, 8u * k), 0xFFu)),
         8);
      nir_def *ten = nir_ishl_imm(
         b, nir_u2u32(b, nir_iand_imm(b, nir_ushr_imm(b, bits, 10u * k),
                                      0x3FFu)), 6);
      out[k] = nir_bcsel(b, is8, eight, ten);
   }
}

/* 转换着色器：一个调用转一行里的一组 4 个样本，local_size_x = 64、y 维是行号。 */
static nir_shader *
b10_nir(void)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, NULL,
                                                  "panvk-video-b10-convert");

   b.shader->info.workgroup_size[0] = 64;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   nir_def *src = b10_pc(&b, 64, offsetof(struct b10_push, src));
   nir_def *dst = b10_pc(&b, 64, offsetof(struct b10_push, dst));
   nir_def *src_stride = b10_pc(&b, 32, offsetof(struct b10_push, src_stride));
   nir_def *dst_stride = b10_pc(&b, 32, offsetof(struct b10_push, dst_stride));
   nir_def *samples = b10_pc(&b, 32, offsetof(struct b10_push, samples));
   nir_def *rows = b10_pc(&b, 32, offsetof(struct b10_push, rows));
   nir_def *src_bits = b10_pc(&b, 32, offsetof(struct b10_push, src_bits));

   nir_def *gid = nir_load_global_invocation_id(&b, 32);
   nir_def *group = nir_channel(&b, gid, 0);
   nir_def *row = nir_channel(&b, gid, 1);
   nir_def *first = nir_ishl_imm(&b, group, 2);
   nir_def *is8 = nir_ieq(&b, src_bits, nir_imm_int(&b, 8));

   nir_push_if(&b, nir_iand(&b, nir_ult(&b, row, rows),
                            nir_ult(&b, first, samples)));

   nir_def *count = nir_umin(&b, nir_isub(&b, samples, first), nir_imm_int(&b, 4));
   nir_def *bits = b10_src_window(&b, src, src_stride, row, group, is8);
   nir_def *values[4];
   nir_def *w0;
   nir_def *w1;

   b10_samples(&b, bits, is8, values);
   w0 = nir_ior(&b, values[0], nir_ishl_imm(&b, values[1], 16));
   w1 = nir_ior(&b, values[2], nir_ishl_imm(&b, values[3], 16));

   nir_def *daddr = nir_iadd(
      &b, dst, nir_u2u64(&b,
                nir_iadd(&b, nir_imul(&b, row, dst_stride),
                         nir_ishl_imm(&b, first, 1))));
   nir_def *daddr1 = nir_iadd_imm(&b, daddr, 4);

   /* 一组 4 个样本写两个 32 位字；行末不满一组时只改要写的半字，其余半字保持原样。 */
   nir_push_if(&b, nir_ieq(&b, count, nir_imm_int(&b, 4)));
   nir_store_global(&b, w0, daddr);
   nir_store_global(&b, w1, daddr1);
   nir_push_else(&b, NULL);
   nir_push_if(&b, nir_ieq(&b, count, nir_imm_int(&b, 3)));
   nir_store_global(&b, w0, daddr);
   nir_store_global(&b,
                    nir_ior(&b, nir_iand_imm(
                                   &b, nir_load_global(&b, 1, 32, daddr1),
                                   0xFFFF0000u),
                            values[2]),
                    daddr1);
   nir_push_else(&b, NULL);
   nir_push_if(&b, nir_ieq(&b, count, nir_imm_int(&b, 2)));
   nir_store_global(&b, w0, daddr);
   nir_push_else(&b, NULL);
   nir_store_global(&b,
                    nir_ior(&b, nir_iand_imm(
                                   &b, nir_load_global(&b, 1, 32, daddr),
                                   0xFFFF0000u),
                            values[0]),
                    daddr);
   nir_pop_if(&b, NULL);
   nir_pop_if(&b, NULL);
   nir_pop_if(&b, NULL);

   nir_pop_if(&b, NULL);

   return b.shader;
}

struct nir_shader *
panvk_video_b10_build_shader(void)
{
   return b10_nir();
}

/* ------------------------------------------------------------------ */
/* 管线（经设备已有的 vk_meta，按 key 缓存）                            */
/* ------------------------------------------------------------------ */

/* vk_meta 的对象缓存按 key 分；本文件的 key 取驱动专用段的两个值（panvk 自己的三个
 * key 在 VK_META_OBJECT_KEY_DRIVER_OFFSET 之后 0～2，这里避开）。 */
#define B10_META_KEY_LAYOUT ((enum vk_meta_object_key_type) \
                             (VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x40))
#define B10_META_KEY_PIPELINE ((enum vk_meta_object_key_type) \
                               (VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x41))

struct b10_meta_layout_key {
   enum vk_meta_object_key_type type;
};

struct b10_meta_pipeline_key {
   enum vk_meta_object_key_type type;
};

/* 取或建推常量布局与计算管线。失败写一行原因并回非 0（VkResult 或 -1）。 */
static int
b10_ensure_pipeline(struct panvk_device *device, VkPipelineLayout *out_layout,
                    VkPipeline *out_pipeline)
{
   static const struct b10_meta_layout_key layout_key = { B10_META_KEY_LAYOUT };
   static const struct b10_meta_pipeline_key pipeline_key = {
      B10_META_KEY_PIPELINE
   };
   struct vk_meta_device *meta = &device->meta;
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkResult result;

   layout = vk_meta_lookup_pipeline_layout(meta, &layout_key,
                                           sizeof layout_key);
   if (layout == VK_NULL_HANDLE) {
      const VkPushConstantRange range = {
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
         .offset = 0,
         .size = (uint32_t)sizeof(struct b10_push),
      };

      result = vk_meta_get_pipeline_layout(&device->vk, meta, NULL, &range,
                                           &layout_key, sizeof layout_key,
                                           &layout);
      if (result != VK_SUCCESS) {
         if (b10_reason_first(PANVK_VIDEO_B10_REASON_PIPELINE)) {
            mesa_loge("panvk: the b10 convert pipeline layout is not created "
                      "(object=video device %p field=layout value=%d); the "
                      "compact surface is not converted", (void *)device,
                      (int)result);
         }
         return (int)result;
      }
   }

   pipeline = vk_meta_lookup_pipeline(meta, &pipeline_key,
                                      sizeof pipeline_key);
   if (pipeline == VK_NULL_HANDLE) {
      VkPipelineShaderStageNirCreateInfoMESA nir_info = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA,
         .nir = b10_nir(),
      };
      const VkComputePipelineCreateInfo info = {
         .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
         .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext = &nir_info,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .pName = "main",
         },
         .layout = layout,
      };

      result = vk_meta_create_compute_pipeline(&device->vk, meta, &info,
                                               &pipeline_key,
                                               sizeof pipeline_key,
                                               &pipeline);
      ralloc_free(nir_info.nir);
      if (result != VK_SUCCESS) {
         if (b10_reason_first(PANVK_VIDEO_B10_REASON_PIPELINE)) {
            mesa_loge("panvk: the b10 convert compute pipeline is not created "
                      "(object=video device %p field=pipeline value=%d); the "
                      "compact surface is not converted", (void *)device,
                      (int)result);
         }
         return (int)result;
      }
   }

   *out_layout = layout;
   *out_pipeline = pipeline;
   return 0;
}

/* ------------------------------------------------------------------ */
/* 一帧的转换                                                          */
/* ------------------------------------------------------------------ */

/* 一趟派发：亮度或色度的紧凑平面转成 P010 的一个平面。 */
static void
b10_dispatch_plane(struct panvk_device *device, VkCommandBuffer cmdbuf,
                   VkPipelineLayout layout,
                   uint64_t src, uint64_t dst, uint64_t src_stride,
                   uint32_t dst_stride, uint32_t samples, uint32_t rows,
                   uint32_t src_bits)
{
   const struct b10_push push = {
      .src = src,
      .dst = dst,
      .src_stride = (uint32_t)src_stride,
      .dst_stride = dst_stride,
      .samples = samples,
      .rows = rows,
      .src_bits = src_bits,
   };
   uint32_t groups_x = (samples + 3u) / 4u;
   uint32_t wg_x = (groups_x + 63u) / 64u;

   if (wg_x == 0u || rows == 0u)
      return;
   device->vk.dispatch_table.CmdPushConstants(cmdbuf, layout,
                                              VK_SHADER_STAGE_COMPUTE_BIT, 0,
                                              (uint32_t)sizeof push, &push);
   device->vk.dispatch_table.CmdDispatch(cmdbuf, wg_x, rows, 1);
}

int
panvk_video_b10_convert(void *session_ctx, uint32_t src_bits)
{
   struct panvk_video_session *session = (struct panvk_video_session *)session_ctx;
   struct panvk_video_gpu *gpu;
   struct panvk_video_gpu_block *block;
   struct panvk_device *device;
   VkPipelineLayout layout = VK_NULL_HANDLE;
   VkPipeline pipeline = VK_NULL_HANDLE;
   VkCommandBuffer cmdbuf = VK_NULL_HANDLE;
   uint64_t pitch = 0;
   uint64_t src_gpu;
   uint32_t aligned = 0;
   VkResult result;

   if (session == NULL || !b10_pending.valid ||
       b10_pending.session != session) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_PENDING)) {
         mesa_loge("panvk: the b10 conversion has no pending frame "
                   "(object=video session %p field=pending value=%d; the "
                   "compact surface is not converted)", (void *)session,
                   b10_pending.valid ? 1 : 0);
      }
      return -1;
   }
   if (src_bits != 8u && src_bits != 10u) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_SRC_BITS)) {
         mesa_loge("panvk: the b10 conversion takes no source bit depth "
                   "(object=video session %p field=srcBits value=%u; the "
                   "compact surface is not converted)", (void *)session,
                   src_bits);
      }
      return -1;
   }
   if (session->queue == NULL || b10_pending.surface >= PANVK_VIDEO_SURFACE_COUNT ||
       session->compact == NULL) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_SESSION)) {
         mesa_loge("panvk: the b10 conversion has no queue or compact surface "
                   "(object=video session %p field=queue value=%p surface=%u; "
                   "the compact surface is not converted)", (void *)session,
                   (void *)session->queue, b10_pending.surface);
      }
      return -1;
   }
   block = session->compact[b10_pending.surface];
   if (block == NULL) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_BLOCK)) {
         mesa_loge("panvk: the b10 conversion has no compact surface "
                   "(object=video session %p field=surface value=%u; the "
                   "compact surface is not converted)", (void *)session,
                   b10_pending.surface);
      }
      return -1;
   }
   pitch = b10_pending.src_pitch;
   aligned = b10_pending.src_aligned;
   if (pitch == 0u || aligned == 0u || b10_pending.width == 0u ||
       b10_pending.height == 0u) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_LAYOUT)) {
         mesa_loge("panvk: the b10 conversion has no layout (object=video "
                   "session %p field=compactPitch value=%" PRIu64 " %ux%u; the "
                   "compact surface is not converted)", (void *)session, pitch,
                   b10_pending.width, b10_pending.height);
      }
      return -1;
   }
   /* 着色器读写用的 GPU 地址：紧凑面那一块的内存对象与本帧登记的两个平面。任何
    * 一个为 0 时不派发（地址 0 上没有映射，Mali 会报页故障）。 */
   src_gpu = block->memory != VK_NULL_HANDLE
                ? panvk_device_memory_from_handle(block->memory)->addr.dev
                : 0;
   if (src_gpu == 0u || b10_pending.dst_luma == 0u ||
       b10_pending.dst_chroma == 0u) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_GPU_ADDRESS)) {
         mesa_loge("panvk: the b10 conversion has no GPU address "
                   "(object=video session %p field=gpuAddress value=0 "
                   "src=0x%" PRIx64 " dstLuma=0x%" PRIx64 " dstChroma=0x%" PRIx64
                   " surface=%u; the compact surface is not converted)",
                   (void *)session, src_gpu, b10_pending.dst_luma,
                   b10_pending.dst_chroma, b10_pending.surface);
      }
      return -1;
   }
   device = session->device;
   if (device == NULL) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_SESSION)) {
         mesa_loge("panvk: the b10 conversion has no logical device "
                   "(object=video session %p field=device value=NULL; the "
                   "compact surface is not converted)", (void *)session);
      }
      return -1;
   }
   gpu = panvk_video_gpu_get(session->queue);
   if (gpu == NULL) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_GPU)) {
         mesa_loge("panvk: the b10 conversion has no internal GPU queue "
                   "(object=video session %p field=gpuQueue value=NULL; the "
                   "compact surface is not converted)", (void *)session);
      }
      return -1;
   }
   if (b10_ensure_pipeline(device, &layout, &pipeline) != 0)
      return -1;

   result = panvk_video_gpu_begin(gpu, &cmdbuf);
   if (result != VK_SUCCESS) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_CMDBUF)) {
         mesa_loge("panvk: the b10 conversion has no internal command buffer "
                   "(object=video session %p field=cmdbuf value=%d; the "
                   "compact surface is not converted)", (void *)session,
                   (int)result);
      }
      return -1;
   }

   device->vk.dispatch_table.CmdBindPipeline(cmdbuf,
                                             VK_PIPELINE_BIND_POINT_COMPUTE,
                                             pipeline);
   /* 亮度一趟：每行样本数 = 宽、行数 = 高。 */
   b10_dispatch_plane(device, cmdbuf, layout, src_gpu,
                      b10_pending.dst_luma, pitch, b10_pending.dst_stride,
                      b10_pending.width, b10_pending.height, src_bits);
   /* 色度一趟：紧凑色度紧接紧凑亮度；每行样本数 = 宽（Cb、Cr 交错）、行数 =
    * 高 / 2。 */
   b10_dispatch_plane(device, cmdbuf, layout,
                      src_gpu + pitch * aligned, b10_pending.dst_chroma,
                      pitch, b10_pending.dst_stride, b10_pending.width,
                      b10_pending.height / 2u, src_bits);

   result = panvk_video_gpu_end_and_wait(gpu);
   b10_pending.valid = false;
   if (result != VK_SUCCESS) {
      if (b10_reason_first(PANVK_VIDEO_B10_REASON_SUBMIT)) {
         mesa_loge("panvk: the b10 conversion is not submitted or did not "
                   "complete (object=video session %p field=convert value=%d "
                   "surface=%u; the compact surface and references stay valid, "
                   "the application image keeps its previous content)",
                   (void *)session, (int)result, b10_pending.surface);
      }
      if (result == VK_ERROR_DEVICE_LOST) {
         vk_queue_set_lost(&session->queue->vk,
                           "video session %p: converting the compact surface "
                           "lost the device", (void *)session);
      }
      return -1;
   }
   return 0;
}

/* ------------------------------------------------------------------ */
/* 着色器的 CPU 参照（单测与排障用）                                    */
/* ------------------------------------------------------------------ */

/* 一个 32 位字的读写：目的平面可能不对齐、且行末部分写要读改写，用 memcpy 避开
 * 对齐与严格别名。 */
static uint32_t
b10_word(const void *p)
{
   uint32_t v;

   memcpy(&v, p, sizeof v);
   return v;
}

static void
b10_put_word(void *p, uint32_t v)
{
   memcpy(p, &v, sizeof v);
}

void
panvk_video_b10_unpack_plane(const uint8_t *src, uint64_t src_pitch,
                             uint32_t rows, uint32_t samples, uint32_t src_bits,
                             uint8_t *dst, uint64_t dst_pitch)
{
   if (src == NULL || dst == NULL || rows == 0u || samples == 0u ||
       (src_bits != 8u && src_bits != 10u))
      return;

   for (uint32_t row = 0; row < rows; row++) {
      const uint8_t *src_row = src + src_pitch * row;
      uint8_t *dst_row = dst + dst_pitch * row;

      for (uint32_t group = 0; group * 4u < samples; group++) {
         const uint32_t first = group * 4u;
         const uint32_t count = MIN2(samples - first, 4u);
         const uint32_t group_bytes = group * (src_bits == 8u ? 4u : 5u);
         const uint32_t off = group_bytes & ~3u;
         const uint32_t shift = (group_bytes - off) * 8u;
         uint32_t lo = b10_word(src_row + off);
         uint32_t hi = b10_word(src_row + off + 4u);
         uint64_t bits = ((uint64_t)hi << 32) | lo;
         uint32_t values[4];
         uint8_t *dst_words = dst_row + (uint64_t)first * 2u;
         uint32_t w0;

         bits >>= shift;
         for (uint32_t k = 0; k < 4u; k++) {
            values[k] = src_bits == 8u
               ? ((uint32_t)((bits >> (8u * k)) & 0xFFu)) << 8
               : ((uint32_t)((bits >> (10u * k)) & 0x3FFu)) << 6;
         }
         w0 = values[0] | (values[1] << 16);
         if (count == 4u) {
            b10_put_word(dst_words, w0);
            b10_put_word(dst_words + 4u, values[2] | (values[3] << 16));
         } else if (count == 3u) {
            b10_put_word(dst_words, w0);
            b10_put_word(dst_words + 4u,
                         (b10_word(dst_words + 4u) & 0xFFFF0000u) |
                            values[2]);
         } else if (count == 2u) {
            b10_put_word(dst_words, w0);
         } else {
            b10_put_word(dst_words,
                         (b10_word(dst_words) & 0xFFFF0000u) | values[0]);
         }
      }
   }
}
