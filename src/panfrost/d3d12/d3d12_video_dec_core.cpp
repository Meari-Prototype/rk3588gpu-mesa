/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 接点表 VideoCoreOps 的 D3D12 实现、解码器堆与队列的绑定（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 公共层（vcore_decode.h）只经这张表碰 gallium 与 kmod 的对应物，本文件把表的每
 * 一项接到 D3D12 的队列与工作线程：
 *   - ctx 是解码器堆对象；node 是角色值（(void *)(uintptr_t)role），不是上下文
 *     指针：上下文句柄归队列的上下文组，工作线程的任务里只拿得到角色。
 *   - 建块与放块用驱动自有的 CPU 可见堆（照命令池的临时缓冲：d3d12_heap_create、
 *     运行时堆资源句柄为空、在堆上建覆盖整块的缓冲），32 位地址取 RES 的堆一级缓存
 *     （d3d12_heap_video_va32），拆堆时 RES 解映射。块常驻 CPU 映射，map 与 unmap
 *     只取用指针。
 *   - 等待不经过工作线程：拆堆与队列销毁的线程也要等最后一个作业，那时工作线程
 *     可能已经结束。等待经堆绑定的队列的上下文组（后端表的 group_cpu_wait），等的是
 *     角色句柄对应的作业栅栏。
 *   - 提交与接力经工作线程（d3d12_video_worker_submit）。工作线程只在任务的 run
 *     之内有效，heap->worker 也只在执行一侧持堆锁的那一段里非空。D3D12 没有"把
 *     AUX 接回 MAIN"的 GPU 入口，chain_fence 实现为 CPU 等 AUX 的作业栅栏。
 *
 * 解映射的前提是视频单元不再访问那段地址（pan_wddm_kmod_video.h 的 unmap32）：本
 * 文件走的三条路都保证这一点，任何一条单独成立都够：
 *   1. 一帧的 run 在放堆锁之前等到本帧作业完成（公共层的 sync_after 返回 0 时自己
 *      CPU 等；AV1 的在 chain_fence 里等），所以放锁时没有在途作业；
 *   2. 拆堆持堆锁，锁在 run 手里时它排队等 run 结束，拿到锁时没有在途的帧；随后
 *      VideoCoreDecDestroy 再等作业槽环里的最后一个栅栏值，兜住 sync_after 一类
 *      失败后没有等到完成的路径；
 *   3. 队列销毁先排空工作线程（d3d12_video_exec_shutdown）再调
 *      d3d12_video_dec_queue_gone 解绑；解绑时等最后一个作业并清环，此后这个堆的
 *      node 全为空、等待按"全部完成"回答，随后的拆堆不再等、也不再碰上下文组。
 *
 * 锁：堆锁（heap->lock）在 run 的整段、拆堆与解绑之间互斥；登记链锁只做加链与摘
 * 链，两把锁从不同时持有（拆堆先放堆锁再摘链），队列销毁遍历链时持链锁再取堆锁，
 * 方向固定，不成环。
 *
 * 原因行以公共层的入口名（VideoCoreDecNames）开头，写对象、字段与取值；同一原因
 * 每个堆只写第一次（heap->logged 的位），公共层给 log_mask/log_bit 的调用点用它的
 * 那一位。
 *
 * 一帧的执行也在这里（工作线程持堆锁之后调）：参考改记把本帧参考数组里的每个有效
 * 号按这一帧给的资源、子资源算成亮度地址改记进表面号表（d3d12_video_dec_core_
 * begin），作业槽的码流块取给 d3d12_video_dec_exec.c 拷码流（_core_stream），结束帧
 * 的输入与交还口在这里填（_core_frame）：输出目标是输出资源的两个平面（NV12 与
 * AV1 直写的 NV12、P010 都是）；10 位格式（P010 的解码纹理）的目标是堆里 CurrPic
 * 号的紧凑参考面，公共层等到本帧作业完成之后经 convert 在 W 专用队列上派发内部
 * 计算着色器 b10_convert，把紧凑面转成应用的 P010 两个平面。紧凑面按表面号一项
 * 一块（驱动自有的堆，第一次作 CurrPic 时建），拆堆时逐项放。记录不做事。
 *
 * 旧格式（VDPU121）解进按表面号的原生缓冲，公共层在本帧作业完成之后经
 * native_copy 把原生布局按行整字拷进解码原生输出的 NV12（不开转换时是应用的输出
 * 纹理，开转换时是参考纹理或堆内原生面；内部计算着色器 video_copy_rows，亮度与
 * 色度各一趟，同在 W 专用队列上）；MPEG-4 的 N-VOP 先经 block_copy 把前向
 * 参考的原生块整块拷到当前号的原生块（后端 cmd_copy_buffer，同样在 W 上）。JPEG 的
 * 输出直接写应用表面（NV12 的两个平面或 YUY2 的唯一平面）；4:0:0 图（硬件只写亮度）
 * 的色度平面在视频作业之前经内部计算着色器 clear_buffer 填成 0x80，同样在 W 专用
 * 队列上提交并等到完成。
 *
 * 队列的上下文组可查：每个格式的两个角色由 d3d12_video_dec_roles_of 交出（H.264、
 * HEVC、VP9 在单元 1 的影子，AV1 的作业在单元 2 的影子，旧格式与 JPEG 各在单元 4、
 * 5 的影子），堆的绑定与工作线程执行前的核对查同一张表；队列的组里缺所需角色
 * （对应的单元没有节点）时那一帧不进公共层，工作线程在执行入口先问
 * d3d12_video_dec_core_queue_has_role。
 *
 * 文档：VID-D12V
 */

/* dxva.h 的四段在 clang-cl 的 C++ 下不是合法的常量表达式（DXVAColorMask 用负值左
 * 移），VideoDecoderState.h 先定义这四个内部包含宏跳过它们。本文件经 d3d12umddi.h
 * 与 vcore_decode.h 各包含一次 dxva.h，先在这里定义，两次包含都只留解码段。 */
#define __DIRECTX_VA_SAMPLEFORMAT__
#define __DIRECTX_VA_DEINTERLACE__
#define __DIRECTX_VA_PROCAMPCONTROL__
#define __DIRECTX_VA_CERTOUTPUTPROTECT__

#include "d3d12_video_dec.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_internal_shader.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"
#include "d3d12_queue_internal.h"
#include "d3d12_queue_rules.h"
#include "d3d12_video_backend.h"
#include "d3d12_video_deferred.h"
#include "d3d12_video_res.h"

#include "rockchip/vcore/VideoFormat.h"
#include "rockchip/vcore/VideoFormatLayout.h"
#include "rockchip/vcore/VideoHevcState.h"
#include "rockchip/vcore/VideoVp9State.h"
#include "rockchip/vcore/vcore_c.h"
#include "rockchip/vcore/vcore_decode.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* 规则头里的角色数值与本文件的队列角色一致：本文件把 roles_of 交出的数值当
 * enum d3d12_video_role 用（绑定的 home、job 与执行前的核对都是）。 */
static_assert((uint32_t)D3D12_VIDEO_DEC_ROLE_SHADOW_MAIN ==
                 (uint32_t)D3D12_VIDEO_ROLE_SHADOW_MAIN,
              "decode role SHADOW_MAIN matches the queue role");
static_assert((uint32_t)D3D12_VIDEO_DEC_ROLE_SHADOW_AUX ==
                 (uint32_t)D3D12_VIDEO_ROLE_SHADOW_AUX,
              "decode role SHADOW_AUX matches the queue role");
static_assert((uint32_t)D3D12_VIDEO_DEC_ROLE_SHADOW_LEG ==
                 (uint32_t)D3D12_VIDEO_ROLE_SHADOW_LEG,
              "decode role SHADOW_LEG matches the queue role");
static_assert((uint32_t)D3D12_VIDEO_DEC_ROLE_SHADOW_JPG ==
                 (uint32_t)D3D12_VIDEO_ROLE_SHADOW_JPG,
              "decode role SHADOW_JPG matches the queue role");

/* 后端交回的七项计数与公共层要的那份逐项同序：接点表只做一次赋值，字段序错了
 * 就把 LegOk 当 LegReject 判。 */
static_assert(sizeof(struct d3d12_video_v121_counts) ==
                 sizeof(struct VideoCoreV121Counts),
              "the v121 count snapshot has the same size as the core one");
static_assert(offsetof(struct d3d12_video_v121_counts, ok) ==
                 offsetof(struct VideoCoreV121Counts, ok),
              "ok is the first count");
static_assert(offsetof(struct d3d12_video_v121_counts, start) ==
                 offsetof(struct VideoCoreV121Counts, start),
              "start follows ok");
static_assert(offsetof(struct d3d12_video_v121_counts, fail) ==
                 offsetof(struct VideoCoreV121Counts, fail),
              "fail follows start");
static_assert(offsetof(struct d3d12_video_v121_counts, timeout) ==
                 offsetof(struct VideoCoreV121Counts, timeout),
              "timeout follows fail");
static_assert(offsetof(struct d3d12_video_v121_counts, fault) ==
                 offsetof(struct VideoCoreV121Counts, fault),
              "fault follows timeout");
static_assert(offsetof(struct d3d12_video_v121_counts, reject) ==
                 offsetof(struct VideoCoreV121Counts, reject),
              "reject follows fault");
static_assert(offsetof(struct d3d12_video_v121_counts, last) ==
                 offsetof(struct VideoCoreV121Counts, last),
              "last follows reject");

extern "C" {
/* 资源建出时收下的描述副本（d3d12_resource.c 实现；d3d12_resource.h 带进来的
 * d3d12_tcopy_rules.h 里有 C++ 的关键字作字段名，本文件只声明要用的这几个）。 */
const D3D12DDIARG_CREATERESOURCE_0109 *
d3d12_resource_desc(const struct d3d12_resource *resource);

/* 资源起点的 Mali GPU 地址（d3d12_resource.c 实现；同上，不包含那个头）。10 位
 * 转换的写入目标是输出资源的两个平面。 */
D3D12DDI_GPU_VIRTUAL_ADDRESS
d3d12_resource_address(const struct d3d12_resource *resource);
}

/* 本层的限频位（heap->logged）：每种原因一位。 */
enum {
   DEC_LOG_BLOCK = 1u << 0,   /* 建一块失败 */
   DEC_LOG_BUILD = 1u << 1,   /* 建解码器（一整组块）失败 */
   DEC_LOG_REBIND = 1u << 2,  /* 换队列的等待失败 */
   DEC_LOG_QUEUE = 1u << 3,   /* 队列的类型或设备不对 */
   DEC_LOG_KEEP = 1u << 4,    /* keep_va 为 1 时留下的块 */
   DEC_LOG_WAIT = 1u << 5,    /* 工作线程缺席时的等待 */
   DEC_LOG_SUBMIT = 1u << 6,  /* 没有工作线程时的提交 */
   DEC_LOG_CHAIN = 1u << 7,   /* 接力失败 */
   DEC_LOG_TARGET = 1u << 8,  /* 输出目标的地址取不到 */
   DEC_LOG_REFS = 1u << 9,    /* 参考的亮度地址算不出 */
   DEC_LOG_COMPACT = 1u << 10, /* 紧凑参考面无法创建或转换失败 */
   DEC_LOG_REF_HEAP = 1u << 11, /* 跨堆参考不带过来（非 VP9 或取不到那一号） */
   DEC_LOG_COUNTS = 1u << 12, /* VDPU121 的计数读不到（旧格式按不可用处理） */
   DEC_LOG_POST = 1u << 13,    /* 后处理块或堆内原生面无法创建 */
   DEC_LOG_COPY_OK = 1u << 15, /* 原生缓冲拷贝的首次成功行 */
   DEC_LOG_BLOCK_COPY_OK = 1u << 16, /* 整块拷贝的首次成功行 */
   DEC_LOG_FILL_OK = 1u << 17, /* JPEG 色度填充的首次成功行 */
};

/* 公共层的入口名与对象名（与 D3D11 一侧只差这两个名字）。 */
static const struct VideoCoreDecNames dec_names = {
   "CreateVideoDecoderHeap", "DestroyVideoDecoderHeap", "DecodeFrame",
   "video decoder heap",
};

/* 只供单测的调用次数（d3d12_video_dec.h 的 d3d12_video_dec_core_counts）。几个线
 * 程都会加，用 Interlocked 计数。 */
static struct {
   volatile LONG build_calls;
   volatile LONG build_failures;
   volatile LONG rebinds;
   volatile LONG waits;
   volatile LONG blocks;
   volatile LONG releases;
   volatile LONG heaps;
   volatile LONG heap_destroys;
   volatile LONG kept;
   volatile LONG ref_imports;
} dec_counts;

/* 只供单测：最近一块经 block_alloc 建出的驱动自有块的 32 位视频地址与字节数，
 * 以及参考改记里改表面号表的调用次数。旧格式的帧每帧只建当前表面号的原生缓冲
 * 一块，用例据此核对原生缓冲的地址与"旧格式不改记参考"。 */
static volatile LONG64 dec_test_last_block_va;
static volatile LONG64 dec_test_last_block_bytes;
static volatile LONG64 dec_test_last_block_record;
static volatile LONG dec_test_set_luma_calls;

/* 只供单测：最近一次交出的输出目标（两个平面的地址、行距、对齐高度与格式）。
 * YUY2 的色度地址与行距在公共层不可见（输出描述对 YUY2 只看亮度与行距），用例
 * 据此核对单平面格式的这一支。 */
static volatile LONG dec_test_target_luma;
static volatile LONG dec_test_target_chroma;
static volatile LONG dec_test_target_stride;
static volatile LONG dec_test_target_aligned;
static volatile LONG dec_test_target_dxgi;

void
d3d12_video_dec_core_counts_get(struct d3d12_video_dec_core_counts *out)
{
   if (out == NULL)
      return;
   out->build_calls = (unsigned long)dec_counts.build_calls;
   out->build_failures = (unsigned long)dec_counts.build_failures;
   out->rebinds = (unsigned long)dec_counts.rebinds;
   out->waits = (unsigned long)dec_counts.waits;
   out->blocks = (unsigned long)dec_counts.blocks;
   out->releases = (unsigned long)dec_counts.releases;
   out->heaps = (unsigned long)dec_counts.heaps;
   out->heap_destroys = (unsigned long)dec_counts.heap_destroys;
   out->kept = (unsigned long)dec_counts.kept;
   out->ref_imports = (unsigned long)dec_counts.ref_imports;
}

void
d3d12_video_dec_core_counts_reset(void)
{
   dec_counts.build_calls = 0;
   dec_counts.build_failures = 0;
   dec_counts.rebinds = 0;
   dec_counts.waits = 0;
   dec_counts.blocks = 0;
   dec_counts.releases = 0;
   dec_counts.heaps = 0;
   dec_counts.heap_destroys = 0;
   dec_counts.kept = 0;
   dec_counts.ref_imports = 0;
}

/* 一个堆的公共层对象（建堆时整段私有区清零，存放区在对象头之后）。 */
static struct VideoCoreDecoder *
dec_core(struct d3d12_video_decoder_heap *heap)
{
   return (struct VideoCoreDecoder *)d3d12_video_dec_heap_core(heap);
}

/* 一个堆的 DDI 设备句柄：建块、拆块的入口按值取它。 */
static D3D12DDI_HDEVICE
dec_hdevice(struct d3d12_device *dev)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof h);
   h.pDrvPrivate = dev;
   return h;
}

/* 一个堆的 DDI 堆句柄：堆对象就在块结点里。 */
static D3D12DDI_HHEAP
dec_hheap(struct d3d12_heap *heap)
{
   D3D12DDI_HHEAP h;

   memset(&h, 0, sizeof h);
   h.pDrvPrivate = heap;
   return h;
}

/* ---- 驱动自有的块 ---------------------------------------------------------- */

/* 块结点里堆对象的起点：块记录按 16 字节对齐之后（堆对象的锁与 64 位字段要有对齐
 * 地址）。 */
static size_t
dec_block_heap_offset(void)
{
   return (sizeof(struct d3d12_video_dec_block) + 15u) & ~(size_t)15u;
}

/* 交给公共层的设备丢失上报口：公共层发现设备丢失（栅栏读到饱和值、等待回
 * -ENODEV）时调一次，接到设备的已移除标记。ctx 是解码器堆。 */
static void
dec_lost_report(void *ctx, uint64_t fence_value, uint32_t nt, const char *reason)
{
   struct d3d12_video_decoder_heap *heap =
      (struct d3d12_video_decoder_heap *)ctx;

   if (heap == NULL || heap->dev == NULL || heap->magic !=
                                              D3D12_VIDEO_DECODER_HEAP_MAGIC)
      return;
   d3d12_device_mark_removed(heap->dev, "video decode", DXGI_ERROR_DEVICE_REMOVED);
   d3d12_log_once("video decode lost", "decoder fence",
                  "video: DecodeFrame device lost (object=%s heap=%p field=fence "
                  "value=%llu nt=0x%08x reason=%s)", dec_names.object,
                  (void *)heap, (unsigned long long)fence_value, (unsigned)nt,
                  reason != NULL ? reason : "unknown");
}

/* 建一块驱动自有的 CPU 可见视频内存：堆、覆盖整块的缓冲、CPU 映射与 32 位视频
 * 地址。block 由调用方给出，堆对象的私有内存也由调用方给出（公共层的块把它与
 * 块记录放在同一个结点里，紧凑参考面单独一块）。成功的块在 map 里常驻，拆块时
 * 解映射。失败按相反次序收尾（缓冲 → 堆），*out_why 写原因短词。 */
static HRESULT
dec_block_build(struct d3d12_video_decoder_heap *heap, uint64_t bytes,
                struct d3d12_video_dec_block *block, void *heap_mem,
                const char **out_why)
{
   struct d3d12_device *dev = heap->dev;
   D3D12DDIARG_CREATEHEAP_0001 desc;
   D3D12DDI_HDEVICE hDevice = dec_hdevice(dev);
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE h_rt;
   uint64_t address = 0;
   HRESULT hr;

   *out_why = "block-size";
   if (bytes == 0u)
      return E_INVALIDARG;
   memset(block, 0, sizeof *block);

   /* 驱动自有的堆：运行时堆资源句柄为空，内存池 L0、写回（CPU 可映射）、只放缓冲、
   * 单节点。与命令池临时缓冲的建法相同，区别只有 CPU 页属性。 */
   *out_why = "heap";
   memset(&desc, 0, sizeof desc);
   desc.ByteSize = bytes;
   desc.Alignment = 0;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;
   memset(&hHeap, 0, sizeof hHeap);
   hHeap.pDrvPrivate = heap_mem;
   memset(&h_rt, 0, sizeof h_rt);
   h_rt.handle = NULL;
   block->heap = (struct d3d12_heap *)hHeap.pDrvPrivate;

   hr = d3d12_heap_create(hDevice, hHeap, h_rt, &desc);
   if (FAILED(hr))
      return hr;
   block->size = bytes;

   /* 覆盖整块的缓冲：视频单元与计算着色器按它写这段内存。 */
   *out_why = "buffer";
   if (dev->backend == NULL || dev->backend->buffer_create == NULL) {
      d3d12_heap_destroy(hDevice, hHeap);
      return E_FAIL;
   }
   hr = dev->backend->buffer_create(dev, d3d12_heap_memory(block->heap), 0,
                                    d3d12_heap_byte_size(block->heap),
                                    &block->buffer, &address);
   if (FAILED(hr) || block->buffer == NULL) {
      if (block->buffer != NULL && dev->backend->buffer_destroy != NULL)
         dev->backend->buffer_destroy(dev, block->buffer);
      block->buffer = NULL;
      d3d12_heap_destroy(hDevice, hHeap);
      return E_FAIL;
   }

   /* CPU 映射常驻到拆块：公共层的 map 与 unmap 只取用这个指针。 */
   *out_why = "map";
   hr = d3d12_heap_map(hDevice, hHeap, &block->cpu);
   if (FAILED(hr) || block->cpu == NULL) {
      block->cpu = NULL;
      dev->backend->buffer_destroy(dev, block->buffer);
      block->buffer = NULL;
      d3d12_heap_destroy(hDevice, hHeap);
      return E_FAIL;
   }

   /* 32 位视频地址：RES 的堆一级映射（设备级，不要队列的上下文）。 */
   *out_why = "va32";
   hr = d3d12_heap_video_va32(dev, block->heap, &block->va32);
   if (FAILED(hr) || block->va32 == 0u || block->va32 > 0xFFFFFFFFull) {
      d3d12_heap_unmap(hDevice, hHeap);
      block->cpu = NULL;
      dev->backend->buffer_destroy(dev, block->buffer);
      block->buffer = NULL;
      d3d12_heap_destroy(hDevice, hHeap);
      return E_FAIL;
   }

   block->gpu_va = d3d12_heap_address(block->heap);
   InterlockedIncrement(&dec_counts.heaps);
   return S_OK;
}

/* 建一块公共层的块：块记录与堆对象的私有内存在同一个结点里，拆块时一起收回。 */
static struct d3d12_video_dec_block *
dec_block_create(struct d3d12_video_decoder_heap *heap, uint64_t bytes,
                 const char **out_why)
{
   const size_t offset = dec_block_heap_offset();
   const size_t node_bytes = offset + d3d12_heap_private_size();
   struct d3d12_video_dec_block *block;
   unsigned char *node;

   node = (unsigned char *)malloc(node_bytes);
   if (node == NULL) {
      *out_why = "host-memory";
      return NULL;
   }
   memset(node, 0, node_bytes);
   block = (struct d3d12_video_dec_block *)node;
   if (FAILED(dec_block_build(heap, bytes, block, node + offset, out_why))) {
      free(node);
      return NULL;
   }
   return block;
}

/* 拆一块的公共部分：解 CPU 映射、拆缓冲、拆堆。keep_va 为 1 时不拆：那一块的 32 位
 * 地址可能还有在途作业在访问，解映射会把它分给别的映射；只摘本层的记录并写一行
 * 原因，结点与堆留着（释放的代价是这段地址不再复用，与 D3D11 一侧同一后果）。
 * 返回 1 表示已拆掉，0 表示按 keep_va 留着。 */
static int
dec_block_teardown(struct d3d12_video_decoder_heap *heap,
                   struct d3d12_video_dec_block *block, int keep_va)
{
   struct d3d12_device *dev = heap->dev;
   D3D12DDI_HDEVICE hDevice = dec_hdevice(dev);
   D3D12DDI_HHEAP hHeap = dec_hheap(block->heap);

   InterlockedIncrement(&dec_counts.releases);
   if (keep_va) {
      InterlockedIncrement(&dec_counts.kept);
      if (VideoLogOnce(&heap->logged, DEC_LOG_KEEP)) {
         d3d12_log("video: %s: block %p of %llu bytes is kept (object=%s heap=%p "
                   "field=32-bit address value=0x%llx; the last job on it was not "
                   "confirmed complete, so the address is not unmapped)",
                   dec_names.destroy, (void *)block,
                   (unsigned long long)block->size, dec_names.object,
                   (void *)heap, (unsigned long long)block->va32);
      }
      return 0;
   }
   if (dev->backend != NULL && dev->backend->buffer_destroy != NULL &&
       block->buffer != NULL)
      dev->backend->buffer_destroy(dev, block->buffer);
   block->buffer = NULL;
   if (block->cpu != NULL) {
      d3d12_heap_unmap(hDevice, hHeap);
      block->cpu = NULL;
   }
   d3d12_heap_destroy(hDevice, hHeap);
   InterlockedIncrement(&dec_counts.heap_destroys);
   return 1;
}

/* 拆一块公共层的块：块记录与堆对象的私有内存在同一个结点里，结点一起释放。 */
static void
dec_block_release(struct d3d12_video_decoder_heap *heap,
                  struct d3d12_video_dec_block *block, int keep_va)
{
   if (dec_block_teardown(heap, block, keep_va))
      free(block);
}

/* ---- 10 位格式的紧凑参考面 ------------------------------------------------ */

/* 堆的紧凑面布局：紧凑行距与 64 行对齐高，与公共层 heap_compact_ref_bytes 用同一
 * 个公式（VideoFormat.h 的 P010 解码布局）。 */
static void
dec_compact_geometry(struct d3d12_video_decoder_heap *heap, uint64_t *out_pitch,
                     uint32_t *out_aligned)
{
   struct VfmtLayout surf;

   memset(&surf, 0, sizeof surf);
   vfmtComputeLayout(vfmtGetInfo(DXGIF_P010), heap->width, heap->height, 1, 1,
                     &surf);
   *out_pitch = surf.compact_pitch;
   *out_aligned = surf.aligned_height;
}

/* 一块紧凑参考面的字节数：紧凑亮度加紧凑色度，按 4096 取整。着色器按 8 字节对齐
 * 窗口读一组 5 字节，块尾另留 16 字节，最后一行的那次读不越出块。 */
static uint64_t
dec_compact_bytes(uint64_t pitch, uint32_t aligned)
{
   uint64_t bytes = pitch * aligned + pitch * (aligned / 2u);

   return vfmtAlignUp(bytes + 16u, 4096);
}

/* 本帧的 CurrPic 表面号：解码单元写这一号的紧凑面，转换也按它取。空号（127）与
 * 不认识的编码格式返回 0。 */
static int
dec_current_surface(const struct d3d12_video_dec_cmd *cmd, uint32_t *out_index)
{
   if (cmd == NULL || cmd->pic == NULL || out_index == NULL)
      return 0;
   if (cmd->codec == (uint32_t)VCORE_C_CODEC_HEVC_MAIN10) {
      const DXVA_PicParams_HEVC *pic = (const DXVA_PicParams_HEVC *)cmd->pic;

      if (d3d10umd_vidhevc::PicEntryInvalid(pic->CurrPic))
         return 0;
      *out_index = d3d10umd_vidhevc::PicEntryIndex(pic->CurrPic);
      return 1;
   }
   if (cmd->codec == (uint32_t)VCORE_C_CODEC_VP9_PROFILE2) {
      const DXVA_PicParams_VP9 *pic = (const DXVA_PicParams_VP9 *)cmd->pic;

      if (d3d10umd_vidvp9::PicEntryInvalid(pic->CurrPic))
         return 0;
      *out_index = d3d10umd_vidvp9::PicEntryIndex(pic->CurrPic);
      return 1;
   }
   return 0;
}

/* 表面号 index 的紧凑参考面，第一次用作 CurrPic 时建。面表的每一项就是块记录
 * 本身，堆对象的私有内存单独分配（结点里只有它），拆堆时按面表逐项放。 */
static struct d3d12_video_dec_block *
dec_compact_surface(struct d3d12_video_decoder_heap *heap, uint32_t index,
                    const char **out_why)
{
   struct d3d12_video_dec_block *table = d3d12_video_dec_heap_surfaces(heap);
   struct d3d12_video_dec_block *block;
   uint64_t pitch = 0;
   uint32_t aligned = 0;
   void *heap_mem;

   *out_why = "surface";
   if (table == NULL || index >= (uint32_t)D3D12_VIDEO_DEC_SURFACE_COUNT)
      return NULL;
   block = &table[index];
   if (block->heap != NULL)
      return block;

   dec_compact_geometry(heap, &pitch, &aligned);
   *out_why = "host-memory";
   heap_mem = malloc(d3d12_heap_private_size());
   if (heap_mem == NULL)
      return NULL;
   memset(heap_mem, 0, d3d12_heap_private_size());
   if (FAILED(dec_block_build(heap, dec_compact_bytes(pitch, aligned), block,
                              heap_mem, out_why))) {
      free(heap_mem);
      memset(block, 0, sizeof *block);
      return NULL;
   }
   return block;
}

/* 放一块紧凑参考面：拆堆时按面表逐项做。keep_va 为 1 时与公共层的块同一口径：不
 * 解映射、不拆堆，块与地址留着。 */
static void
dec_compact_release(struct d3d12_video_decoder_heap *heap,
                    struct d3d12_video_dec_block *block)
{
   if (block == NULL || block->heap == NULL)
      return;
   if (dec_block_teardown(heap, block, heap->keep_va)) {
      free(block->heap);
      memset(block, 0, sizeof *block);
   }
}

/* 拆堆时放掉全部紧凑参考面（d3d12_video_dec.c 在公共层的拆除之后调；声明在
 * d3d12_video_dec.h）。 */
extern "C" void
d3d12_video_dec_heap_surfaces_release(struct d3d12_video_decoder_heap *heap)
{
   struct d3d12_video_dec_block *table;
   uint32_t i;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC)
      return;
   table = d3d12_video_dec_heap_surfaces(heap);
   if (table == NULL)
      return;
   for (i = 0; i < (uint32_t)D3D12_VIDEO_DEC_SURFACE_COUNT; ++i)
      dec_compact_release(heap, &table[i]);
}

/* ---- 接点表 ---------------------------------------------------------------- */

/* 建一块并在 node 上映射 32 位地址。node 不用：驱动自有的块的地址取设备级的堆一级
 * 映射，不需要队列的上下文。 */
static int
dec_op_block_alloc(void *ctx, void *node, uint64_t bytes, void **out_res,
                   uint32_t *out_alloc, uint64_t *out_size, uint64_t *out_va)
{
   struct d3d12_video_decoder_heap *heap =
      (struct d3d12_video_decoder_heap *)ctx;
   struct d3d12_video_dec_block *block;
   const char *why = "null";

   (void)node;
   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       out_res == NULL || out_alloc == NULL || out_size == NULL || out_va == NULL)
      return -1;
   block = dec_block_create(heap, bytes, &why);
   if (block == NULL) {
      if (VideoLogOnce(&heap->logged, DEC_LOG_BLOCK)) {
         d3d12_log("video: %s FAIL: a block was not created (object=%s heap=%p "
                   "field=%s value=%llu bytes codec=%u %ux%u)", dec_names.create,
                   dec_names.object, (void *)heap, why,
                   (unsigned long long)bytes, heap->codec, heap->width,
                   heap->height);
      }
      return -1;
   }
   InterlockedIncrement(&dec_counts.blocks);
   InterlockedExchange64(&dec_test_last_block_va, (LONG64)block->va32);
   InterlockedExchange64(&dec_test_last_block_bytes, (LONG64)block->size);
   InterlockedExchange64(&dec_test_last_block_record,
                         (LONG64)(uintptr_t)block);
   *out_res = block;
   *out_alloc = 0;
   *out_size = block->size;
   *out_va = block->va32;
   return 0;
}

/* 放一块：块记录是接点表里 res 的全部内容。 */
static void
dec_op_block_release(void *ctx, void *node, int keep_va, void **io_res,
                     uint64_t *io_va, uint64_t io_size)
{
   struct d3d12_video_decoder_heap *heap =
      (struct d3d12_video_decoder_heap *)ctx;

   (void)node;
   (void)io_size;
   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       io_res == NULL || *io_res == NULL)
      return;
   dec_block_release(heap, (struct d3d12_video_dec_block *)*io_res, keep_va);
   *io_res = NULL;
   if (io_va != NULL)
      *io_va = 0u;
}

/* 块的 CPU 指针：块常驻映射，不另建映射句柄。 */
static void *
dec_op_map(void *ctx, void *res, uint32_t kind, uint32_t usage, uint64_t bytes,
           void **out_transfer)
{
   struct d3d12_video_decoder_heap *heap =
      (struct d3d12_video_decoder_heap *)ctx;
   struct d3d12_video_dec_block *block = (struct d3d12_video_dec_block *)res;

   (void)kind;
   (void)usage;
   (void)bytes;
   if (out_transfer != NULL)
      *out_transfer = NULL;
   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       block == NULL)
      return NULL;
   return block->cpu;
}

/* 解一次映射：块的映射常驻到拆块，这里不做任何事。 */
static void
dec_op_unmap(void *ctx, void *transfer, uint32_t kind)
{
   (void)ctx;
   (void)transfer;
   (void)kind;
}

/* node 的作业栅栏当前值。工作线程一侧没有读作业栅栏的入口（只有等），这里返回 0：
 * 公共层据此不回收任何作业槽，靠随后的 CPU 等把栅栏值确认下来，不会提前复用槽。
 * node 为空（堆已解绑）时回"全部完成"：解绑之前已经等到最后一个作业并清环。 */
static uint64_t
dec_op_fence_read(void *ctx, void *node)
{
   struct d3d12_video_decoder_heap *heap =
      (struct d3d12_video_decoder_heap *)ctx;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       node == NULL || heap->queue == NULL)
      return (uint64_t)D3D12_VIDEO_DEC_FENCE_ALL_DONE;
   return 0u;
}

/* 只供单测的等待失败注入（d3d12_video_dec.h 的 d3d12_video_dec_core_test_fail_wait）：
 * 让接下来的 count 次 dec_wait 直接返回 hr、不进内核。 */
static SRWLOCK dec_wait_fail_lock = SRWLOCK_INIT;
static int dec_wait_fail_count;
static long dec_wait_fail_hr;

void
d3d12_video_dec_core_test_fail_wait(int count, long hr)
{
   AcquireSRWLockExclusive(&dec_wait_fail_lock);
   dec_wait_fail_count = count;
   dec_wait_fail_hr = hr;
   ReleaseSRWLockExclusive(&dec_wait_fail_lock);
}

/* 取一次注入：返回真时 *out_hr 是这一次等待要回的码。 */
static int
dec_wait_fail_take(HRESULT *out_hr)
{
   int hit = 0;

   AcquireSRWLockExclusive(&dec_wait_fail_lock);
   if (dec_wait_fail_count > 0) {
      --dec_wait_fail_count;
      *out_hr = (HRESULT)dec_wait_fail_hr;
      hit = 1;
   }
   ReleaseSRWLockExclusive(&dec_wait_fail_lock);
   return hit;
}

/* CPU 等 node 的角色在堆绑定的队列上的作业栅栏到 point。point 为 0、node 为空或
 * 堆已解绑时不进内核。设备丢失返回 -ENODEV 并经上报口报一次；其它失败返回 -1 并写一行
 * 原因（调用方据此把这一帧报失败、地址保留）。 */
static int
dec_wait(struct d3d12_video_decoder_heap *heap, void *node, uint64_t point,
         const VideoCoreLostSink *lost, const char *where)
{
   struct d3d12_device *dev = heap->dev;
   const struct d3d12_video_backend *video;
   enum d3d12_video_role role;
   void *group;
   HRESULT hr;

   if (node == NULL || heap->queue == NULL || point == 0u)
      return 0;
   group = d3d12_queue_video_group(heap->queue);
   video = dev != NULL && dev->backend != NULL ? dev->backend->video : NULL;
   role = (enum d3d12_video_role)(uintptr_t)node;
   InterlockedIncrement(&dec_counts.waits);
   if (group == NULL || video == NULL || video->group_cpu_wait == NULL) {
      if (VideoLogOnce(&heap->logged, DEC_LOG_WAIT)) {
         d3d12_log("video: %s FAIL object=%s heap=%p field=cpu wait value=%llu "
                   "reason=%s (object queue=%p group=%p; the backend has no video "
                   "context group wait)", dec_names.end, dec_names.object,
                   (void *)heap, (unsigned long long)point,
                   where != NULL ? where : "unknown", (void *)heap->queue, group);
      }
      return -1;
   }
   if (dec_wait_fail_take(&hr)) {
      /* 单测注入的失败：与后端交回失败码同一收尾。 */
   } else {
      hr = video->group_cpu_wait(group, d3d12_video_fence_job_of(role), point,
                                 D3D12_VIDEO_CPU_WAIT_INFINITE);
   }
   if (hr == S_OK)
      return 0;
   if (hr == DXGI_ERROR_DEVICE_REMOVED) {
      if (lost != NULL && lost->report != NULL)
         lost->report(lost->ctx, point, 0u, "video-fence");
      else
         dec_lost_report(heap, point, 0u, "video-fence");
      return -ENODEV;
   }
   if (VideoLogOnce(&heap->logged, DEC_LOG_WAIT)) {
      d3d12_log("video: %s FAIL object=%s heap=%p field=cpu wait value=%llu "
                "role=%s ret=0x%08x reason=%s", dec_names.end, dec_names.object,
                (void *)heap, (unsigned long long)point,
                d3d12_video_role_name(role), (unsigned)hr,
                where != NULL ? where : "unknown");
   }
   return -1;
}

static int
dec_op_cpu_wait(void *ctx, void *node, uint64_t point,
                const VideoCoreLostSink *lost, const char *where)
{
   struct d3d12_video_decoder_heap *heap =
      (struct d3d12_video_decoder_heap *)ctx;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC)
      return -1;
   return dec_wait(heap, node, point, lost, where);
}

/* 等提交绑定里那份栅栏：D3D12 的提交绑定不存栅栏，等的是主上下文（node_home）的
 * 作业栅栏，与 cpu_wait 同一条路。 */
static int
dec_op_bindings_wait(void *ctx, const void *b, uint64_t point,
                     const VideoCoreLostSink *lost, const char *where)
{
   struct d3d12_video_decoder_heap *heap =
      (struct d3d12_video_decoder_heap *)ctx;

   (void)b;
   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC)
      return -1;
   return dec_wait(heap, heap->node_home, point, lost, where);
}

/* ---- 后处理块与堆内原生面 -------------------------------------------------- */

/* 后处理块的字节数：层参数块与输出参数块各按 256 取整，中间缓冲宽 × 高 × 8 字节
 * 按 4096 取整。 */
static uint64_t
dec_post_block_bytes(uint32_t width, uint32_t height)
{
   uint64_t inter = (uint64_t)width * (uint64_t)height * 8u;

   return (uint64_t)D3D12_VIDEO_DEC_POST_INTER_OFFSET + vfmtAlignUp(inter, 4096u);
}

/* 堆内原生面的布局：与同格式、同尺寸的视频资源相同（行距、对齐高度、平面偏移
 * 都取 RES 的布局函数）。返回 0 成功，-1 表示这种格式或尺寸没有布局。 */
static int
dec_native_layout(struct d3d12_video_decoder_heap *heap,
                  struct d3d12_video_res_layout *out)
{
   if (!d3d12_video_res_layout_fill((DXGI_FORMAT)heap->format, heap->width,
                                    heap->height, 1u, D3D12_VIDEO_RES_KIND_PLAIN,
                                    out))
      return -1;
   return 0;
}

/* 等这个堆在作业槽环里记下的最后一个作业：忙槽中最大的栅栏值，在绑定的队列的主
 * 上下文上等。环里没有忙槽时不等待（这个堆还没有提交过的作业）。
 *
 * AV1 的作业不进这个环：它提交到单元 2，dec_op_submit 只在非 AV1 时 JobSlotCommit；
 * dec_op_chain_fence 恒返回 0，结束帧因此走"在作业上下文上 CPU 等本帧作业"的一支，
 * 环里没有 AV1 的忙槽。扩块时若环里没有忙槽就不等待。等待失败时 dec_wait 已报设备
 * 丢失或写原因。 */
static int
dec_wait_last_job(struct d3d12_video_decoder_heap *heap)
{
   struct VideoCoreDecoder *core = dec_core(heap);
   uint64_t last = 0u;
   uint32_t i;

   if (core == NULL)
      return 0;
   for (i = 0; i < (uint32_t)d3d10umd_viddec::JOB_SLOT_COUNT; ++i) {
      const d3d10umd_viddec::JobSlot &slot = core->ring.slot[i];

      if (slot.busy && slot.fence > last)
         last = slot.fence;
   }
   if (last == 0u)
      return 0;
   return dec_wait(heap, heap->node_home, last, NULL, "post-block");
}

HRESULT
d3d12_video_dec_heap_post_ensure(struct d3d12_video_decoder_heap *heap,
                                 uint32_t width, uint32_t height,
                                 const char **out_why)
{
   uint64_t bytes;
   const char *why = NULL;
   struct d3d12_video_dec_block *block;
   int ret;

   if (out_why != NULL)
      *out_why = NULL;
   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       width == 0u || height == 0u || width > 0x10000u || height > 0x10000u) {
      if (out_why != NULL)
         *out_why = "argument";
      return E_INVALIDARG;
   }
   /* 已有一块的输出宽高都够：中间缓冲按最大的一帧建过，不缩小。 */
   if (heap->post_block != NULL && heap->post_width >= width &&
       heap->post_height >= height)
      return S_OK;

   /* 扩大：先 CPU 等这个堆的最后一个作业，等到之后再拆旧块。等待失败时旧块与
    * 32 位地址都留着（与 keep_va 同一后果），这一帧的后处理失败。 */
   if (heap->post_block != NULL) {
      ret = dec_wait_last_job(heap);
      if (ret == -ENODEV) {
         if (out_why != NULL)
            *out_why = "lost";
         return DXGI_ERROR_DEVICE_REMOVED;
      }
      if (ret != 0) {
         if (out_why != NULL)
            *out_why = "wait";
         return E_FAIL;
      }
      dec_block_release(heap, heap->post_block, heap->keep_va);
      heap->post_block = NULL;
      heap->post_bytes = 0u;
      heap->post_width = 0u;
      heap->post_height = 0u;
   }

   bytes = dec_post_block_bytes(width, height);
   block = dec_block_create(heap, bytes, &why);
   if (block == NULL) {
      if (out_why != NULL)
         *out_why = why != NULL ? why : "block";
      if (VideoLogOnce(&heap->logged, DEC_LOG_POST)) {
         d3d12_log("video: DecodeFrame FAIL object=%s heap=%p field=post-block "
                   "value=%s bytes=%llu out=%ux%u codec=%u (the block of the "
                   "decoding-time conversion is not created; the conversion of "
                   "this frame fails)",
                   dec_names.object, (void *)heap,
                   why != NULL ? why : "block", (unsigned long long)bytes,
                   width, height, heap->codec);
      }
      return E_FAIL;
   }
   heap->post_block = block;
   heap->post_bytes = bytes;
   heap->post_width = width;
   heap->post_height = height;
   return S_OK;
}

void
d3d12_video_dec_heap_post_release(struct d3d12_video_decoder_heap *heap)
{
   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC)
      return;
   if (heap->post_block != NULL) {
      dec_block_release(heap, heap->post_block, heap->keep_va);
      heap->post_block = NULL;
      heap->post_bytes = 0u;
      heap->post_width = 0u;
      heap->post_height = 0u;
   }
   if (heap->native_surface != NULL) {
      dec_block_release(heap, heap->native_surface, heap->keep_va);
      heap->native_surface = NULL;
   }
}

int
d3d12_video_dec_heap_native_surface(struct d3d12_video_decoder_heap *heap,
                                    struct d3d12_video_dec_block **out_block,
                                    struct d3d12_video_res_layout *out_layout,
                                    const char **out_why)
{
   struct d3d12_video_res_layout layout;
   struct d3d12_video_dec_block *block;
   const char *why = NULL;

   if (out_why != NULL)
      *out_why = NULL;
   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       out_block == NULL || out_layout == NULL) {
      if (out_why != NULL)
         *out_why = "argument";
      return -1;
   }
   if (dec_native_layout(heap, &layout) != 0) {
      if (out_why != NULL)
         *out_why = "layout";
      return -1;
   }

   if (heap->native_surface != NULL) {
      block = heap->native_surface;
   } else {
      block = dec_block_create(heap, layout.total_size, &why);
      if (block == NULL) {
         if (out_why != NULL)
            *out_why = why != NULL ? why : "block";
         if (VideoLogOnce(&heap->logged, DEC_LOG_POST)) {
            d3d12_log("video: DecodeFrame FAIL object=%s heap=%p field=native "
                      "value=%s bytes=%llu %ux%u fmt=%u codec=%u (the heap native "
                      "surface of this heap is not created; the frame fails and "
                      "the histogram is not counted)",
                      dec_names.object, (void *)heap,
                      why != NULL ? why : "block",
                      (unsigned long long)layout.total_size, heap->width,
                      heap->height, heap->format, heap->codec);
         }
         return -1;
      }
      heap->native_surface = block;
   }

   *out_block = block;
   *out_layout = layout;
   return 0;
}

/* 3D → 视频的等待：D3D12 不做隐式同步（应用按自己的栅栏与屏障排先后），这里回
 * "已提交"、不做事。 */
static int
dec_op_sync_before(void *ctx, void *b, const VideoCoreLostSink *lost)
{
   (void)ctx;
   (void)b;
   (void)lost;
   return VIDEO_SUBMIT_OK;
}

/* 视频 → 3D 的等待。返回 0（"没有已排上的等待"）时公共层自己 CPU 等本帧的作业，这是
 * 每帧一次 CPU 往返的来源。AV1 的帧不走这一步：接力在 chain_fence 里已经 CPU 等到
 * 完成并返回 0，公共层随后在作业上下文上再等一次（立即返回）并记 0。 */
static int
dec_op_sync_after(void *ctx, void *b, uint64_t fence, const VideoCoreLostSink *lost)
{
   (void)ctx;
   (void)b;
   (void)fence;
   (void)lost;
   return 0;
}

/* 写表提交：工作线程在自己的任务里提交到影子上下文，先 GPU 等本段的段起点 P。
 * 作业上下文取 node_job（H.264、HEVC、VP9 与它为主上下文，AV1 是单元 2）。
 *
 * 提交私有数据带上用户序号（RKG_VID_SUB_DEC_PRIV，3096 字节）：内核据此把这一帧
 * 的判定写进该上下文的结果环，解码统计的延后段按同一个序号经 0xE0B 取回。序号
 * 挂在本条队列的工作线程上，同一条视频队列只有一个影子上下文组，序号因此等价于
 * 每个视频上下文一个从 1 起的计数。序号与角色记进堆，core_frame 随结果交回。 */
static int
dec_op_submit(void *ctx, void *b, const RKG_VID_SUB_PRIV *table,
              uint32_t *log_mask, uint32_t log_bit, uint32_t frame, uint32_t slot,
              const char *tag, uint64_t *out_fence, const VideoCoreLostSink *lost)
{
   struct d3d12_video_decoder_heap *heap =
      (struct d3d12_video_decoder_heap *)ctx;
   RKG_VID_SUB_DEC_PRIV priv;
   enum d3d12_video_role role;
   uint64_t seq = 0u;
   uint64_t fence = 0;
   HRESULT hr;

   (void)tag;
   if (out_fence != NULL)
      *out_fence = 0;
   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       heap->worker == NULL || heap->node_job == NULL || table == NULL) {
      if (heap != NULL &&
          VideoLogOnce(log_mask != NULL ? log_mask : &heap->logged,
                       log_mask != NULL ? log_bit : DEC_LOG_SUBMIT)) {
         d3d12_log("video: %s FAIL object=%s heap=%p field=worker value=%p "
                   "frame=%u (the frame is not submitted: only the worker thread "
                   "of the bound queue submits)", dec_names.end, dec_names.object,
                   (void *)heap, (void *)(heap != NULL ? heap->worker : NULL), frame);
      }
      return VIDEO_SUBMIT_FAILED;
   }
   if (FAILED(d3d12_video_worker_next_seq(heap->worker, &seq)) || seq == 0u) {
      if (VideoLogOnce(log_mask != NULL ? log_mask : &heap->logged,
                       log_mask != NULL ? log_bit : DEC_LOG_SUBMIT)) {
         d3d12_log("video: %s FAIL object=%s heap=%p field=user sequence value=%llu "
                   "frame=%u (the frame is not submitted)", dec_names.end,
                   dec_names.object, (void *)heap, (unsigned long long)seq, frame);
      }
      return VIDEO_SUBMIT_FAILED;
   }
   priv.Table = *table;
   priv.UserSeq = seq;
   role = (enum d3d12_video_role)(uintptr_t)heap->node_job;
   hr = d3d12_video_worker_submit(heap->worker, role,
                                  (const RKG_VID_SUB_PRIV *)&priv,
                                  (uint32_t)sizeof(priv), frame, tag, &fence);
   if (hr == S_OK) {
      /* 序号与角色记进堆：core_frame 在调结束帧之前已经清零这两项，失败或没有
       * 提交的帧因此保持着 0，解码统计按"结果不可得"处理。 */
      heap->job_seq = seq;
      heap->job_role = (uint32_t)role;
      /* 作业槽记账：提交成功之后把这一槽置忙、记这一次的作业值。拆堆与解绑按环里
       * 最大的值等最后一个作业，漏掉这一步就没有可等的栅栏，解映射会早于视频单元
       * 的最后一次访问。
       *
       * AV1 例外：它的作业在单元 2 上，交回的值是单元 2 的作业值，而环记的是主上下文
       * 的栅栏值（拆堆与解绑拿它去等 node_home）；把单元 2 的值记进环会在主上下文上
       * 等到一个永远不到的点。AV1 的在途作业由公共层的 av1.pending 记着，拆堆与解绑
       * 在作业上下文上等它，这里不记账。 */
      if (heap->codec != (uint32_t)VCORE_C_CODEC_AV1_MAIN) {
         struct d3d10umd_viddec::SubmitBindings *bindings =
            (struct d3d10umd_viddec::SubmitBindings *)b;
         if (bindings == NULL || bindings->ring == NULL ||
             !d3d10umd_viddec::JobSlotCommit(*bindings->ring, slot, fence)) {
            if (VideoLogOnce(log_mask != NULL ? log_mask : &heap->logged,
                             log_mask != NULL ? log_bit : DEC_LOG_SUBMIT)) {
               d3d12_log("video: %s FAIL object=%s heap=%p field=fence value=%llu "
                         "frame=%u slot=%u (not a valid job fence; the slot is not "
                         "recorded, the frame fails)", dec_names.end,
                         dec_names.object, (void *)heap, (unsigned long long)fence,
                         frame, slot);
            }
            return VIDEO_SUBMIT_FAILED;
         }
      }
      *out_fence = fence;
      return VIDEO_SUBMIT_OK;
   }
   if (hr == DXGI_ERROR_DEVICE_REMOVED) {
      if (lost != NULL && lost->report != NULL)
         lost->report(lost->ctx, fence, 0u, "submit");
      else
         dec_lost_report(heap, fence, 0u, "submit");
      return VIDEO_SUBMIT_DEVICE_LOST;
   }
   if (VideoLogOnce(log_mask != NULL ? log_mask : &heap->logged,
                    log_mask != NULL ? log_bit : DEC_LOG_SUBMIT)) {
      d3d12_log("video: %s FAIL object=%s heap=%p field=submit value=0x%08x "
                "role=%s fence=%llu frame=%u", dec_names.end, dec_names.object,
                (void *)heap, (unsigned)hr, d3d12_video_role_name(role),
                (unsigned long long)fence, frame);
   }
   return VIDEO_SUBMIT_FAILED;
}

/* 两个节点之间的接力。D3D12 的工作线程没有"GPU 等一份作业栅栏再在另一份上下文上
 * 信号"的入口，这里做成 CPU 等：等 node_job 上这一帧的作业值到点（不设上限，
 * dec_wait 用 D3D12_VIDEO_CPU_WAIT_INFINITE；拆队列在设备已移除时要等工作线程
 * 结束，有限上限会让它提前放弃）。
 *
 * 成功之后返回 0，不把等到的值交回：那是单元 2 的作业值，公共层会把它记进主上下文
 * 的环，随后拆堆与解绑拿它去等 node_home——主上下文上这一帧没有任何作业，值只会
 * 是 0，等它要么永远不到、要么没等到就返回。返回 0 让公共层走"CPU 等本帧作业"的
 * 那一支（这里已经等到完成，那一支立即返回），并记 0 表示输出资源不用再等。
 * *last_submitted 置 0：主上下文上没有本帧作业，已提交的最高值只能是 0。
 * 失败按约定置 *out_lost（非设备丢失也算"接不上"，由公共层按设备已移除收尾）。 */
static uint64_t
dec_op_chain_fence(void *ctx, void *node_home, void *node_job,
                   uint64_t wait_value, uint64_t *last_submitted,
                   uint32_t *log_mask, uint32_t log_bit, uint32_t frame,
                   const char *tag, int *out_lost)
{
   struct d3d12_video_decoder_heap *heap =
      (struct d3d12_video_decoder_heap *)ctx;
   int lost = 0;
   int ret;

   (void)node_home;
   (void)tag;
   if (out_lost != NULL)
      *out_lost = 0;
   if (last_submitted != NULL)
      *last_submitted = 0;
   if (wait_value == 0u || node_job == NULL)
      return 0;
   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC)
      return 0;
   ret = dec_wait(heap, node_job, wait_value, NULL, "chain-fence");
   if (ret == 0)
      return 0;
   if (ret == -ENODEV) {
      lost = 1;
   } else if (VideoLogOnce(log_mask != NULL ? log_mask : &heap->logged,
                           log_mask != NULL ? log_bit : DEC_LOG_CHAIN)) {
      d3d12_log("video: %s FAIL object=%s heap=%p field=chain fence value=%llu "
                "frame=%u", dec_names.end, dec_names.object, (void *)heap,
                (unsigned long long)wait_value, frame);
   }
   if (out_lost != NULL)
      *out_lost = lost;
   return 0;
}

/* 写一行日志：公共层交来的行带结尾换行，本模块的日志入口自己加一个。 */
static void
dec_op_log(void *ctx, const char *line)
{
   char text[1024];
   size_t len;

   (void)ctx;
   if (line == NULL)
      return;
   len = strlen(line);
   while (len > 0u && (line[len - 1u] == '\n' || line[len - 1u] == '\r'))
      --len;
   if (len >= sizeof text)
      len = sizeof text - 1u;
   memcpy(text, line, len);
   text[len] = '\0';
   d3d12_log("%s", text);
}

/* 限频：与 D3D11 一侧的 d3d10umd_log_slot 同一口径（前 3 次全写，其后详细开关打开
 * 时每 60 次、关闭时每 1024 次一条）。 */
static int
dec_op_log_slot(void *ctx, unsigned *counter)
{
   unsigned n;
   unsigned every;

   (void)ctx;
   if (counter == NULL)
      return 1;
   n = ++*counter;
   every = d3d12_log_verbose_enabled() ? 60u : 1024u;
   return n <= 3u || (n % every) == 0u;
}

/* 提交绑定里与 kmod 有关的那六项：D3D12 的提交、等待与接力都不读它们（接点表直接
 * 用工作线程与队列的上下文组），六项按空填。只动这六项——公共层在这之前已经填好
 * codec/width/height/rowbuf_va/colmv_size/slot_count/slot[]/ring，那些字段是它后面
 * 每一步都要用的（清了 slot_count 与 ring，帧在入口就被拒）。 */
static void
dec_op_node_bindings(void *ctx, void *node, void *out)
{
   struct d3d10umd_viddec::SubmitBindings *bindings =
      (struct d3d10umd_viddec::SubmitBindings *)out;

   (void)ctx;
   (void)node;
   if (bindings == NULL)
      return;
   bindings->kmod_dev = NULL;
   bindings->hcontext = 0;
   bindings->cmd_buf_va = 0;
   bindings->cmd_buf_bytes = 0;
   bindings->video_fence = NULL;
   bindings->last_submitted = NULL;
}

/* VDPU121 的七项作业计数：经后端视频子表的 v121_counts 读一次 0xE08 的旧格式段。
 * b 不用：D3D12 的提交绑定不带 kmod 设备，设备从堆上取。后端没有这一项、设备没
 * 有 kmod 设备或读失败时回非 0 并把七项清零，公共层按"计数不可用"处理（旧格式
 * 仍然解，只是识别不出复位窗口内的延迟完成）；每个堆只写一行原因。 */
static int
dec_op_v121_counts(void *ctx, const void *b, struct VideoCoreV121Counts *out)
{
   struct d3d12_video_decoder_heap *heap =
      (struct d3d12_video_decoder_heap *)ctx;
   const char *why = NULL;
   struct d3d12_video_v121_counts counts;
   HRESULT hr;

   (void)b;
   if (out == NULL || heap == NULL ||
       heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC)
      return -1;
   memset(out, 0, sizeof *out);
   memset(&counts, 0, sizeof counts);
   if (heap->dev == NULL || heap->dev->backend == NULL ||
       heap->dev->backend->video == NULL) {
      why = "device";
   } else if (heap->dev->backend->video->v121_counts == NULL) {
      why = "no-backend";
   } else {
      hr = heap->dev->backend->video->v121_counts(heap->dev, &counts);
      if (FAILED(hr))
         why = "read";
   }
   if (why != NULL) {
      if (VideoLogOnce(&heap->logged, DEC_LOG_COUNTS)) {
         d3d12_log("video: %s FAIL object=%s heap=%p field=v121Counts value=%s "
                   "codec=%s (the VDPU121 job counts are not available; a job "
                   "that the kernel completed without executing inside a unit "
                   "reset window is not detected and is not resubmitted)",
                   dec_names.end, dec_names.object, (void *)heap, why,
                   d3d12_video_dec_codec_name(heap->codec));
      }
      return -1;
   }

   out->ok = counts.ok;
   out->start = counts.start;
   out->fail = counts.fail;
   out->timeout = counts.timeout;
   out->fault = counts.fault;
   out->reject = counts.reject;
   out->last = counts.last;
   return 0;
}

/* 接点表的模板：ctx 是堆对象，其余各项是上面的静态函数。 */
static struct VideoCoreOps
dec_ops(struct d3d12_video_decoder_heap *heap)
{
   struct VideoCoreOps ops;

   memset(&ops, 0, sizeof ops);
   ops.ctx = heap;
   ops.block_alloc = dec_op_block_alloc;
   ops.block_release = dec_op_block_release;
   ops.map = dec_op_map;
   ops.unmap = dec_op_unmap;
   ops.fence_read = dec_op_fence_read;
   ops.node_bindings = dec_op_node_bindings;
   ops.cpu_wait = dec_op_cpu_wait;
   ops.bindings_wait = dec_op_bindings_wait;
   ops.sync_before = dec_op_sync_before;
   ops.sync_after = dec_op_sync_after;
   ops.submit = dec_op_submit;
   ops.chain_fence = dec_op_chain_fence;
   ops.log = dec_op_log;
   ops.log_slot = dec_op_log_slot;
   ops.v121_counts = dec_op_v121_counts;
   return ops;
}

/* 公共层对象的"调用方填"各项：接点表、编码格式、样本宽高、输出格式、入口名与设备
 * 丢失的上报口。两份上下文句柄由 VideoCoreDecRebind 换，节点顺序不变。 */
static void
dec_core_fill(struct d3d12_video_decoder_heap *heap)
{
   struct VideoCoreDecoder *core = dec_core(heap);

   core->ops = dec_ops(heap);
   core->codec = heap->codec;
   core->width = heap->width;
   core->height = heap->height;
   core->output_dxgi = heap->format;
   core->names = &dec_names;
   core->lost.report = dec_lost_report;
   core->lost.ctx = heap;
}

/* ---- 队列的上下文组 -------------------------------------------------------- */

/* 这条队列的视频上下文组里有没有 role：组里列出的角色由建队列时的计划定（解码队列
 * 按有节点的解码单元建主、AUX 与各影子上下文）。取不到组、后端没有只读查询或组里没
 * 有这个角色都返回 0。 */
static int
dec_queue_has_role(struct d3d12_queue *queue, enum d3d12_video_role role)
{
   struct d3d12_device *dev;
   struct d3d12_video_group_info info;
   void *group;
   uint32_t i;

   if (queue == NULL)
      return 0;
   dev = d3d12_queue_device(queue);
   if (dev == NULL || dev->backend == NULL || dev->backend->video == NULL ||
       dev->backend->video->group_info == NULL)
      return 0;
   group = d3d12_queue_video_group(queue);
   if (group == NULL || !dev->backend->video->group_info(group, &info))
      return 0;
   for (i = 0; i < info.role_count && i < D3D12_VIDEO_GROUP_MAX_ROLES; ++i) {
      if (info.role[i].role == role)
         return 1;
   }
   return 0;
}

/* 给工作线程问一条队列有没有某个角色（d3d12_video_dec_exec.c 按格式的两个角色各问
 * 一次；声明在 d3d12_video_dec.h，这里按 C 的链接名导出）。返回 1 有、0 没有。 */
extern "C" int
d3d12_video_dec_core_queue_has_role(struct d3d12_queue *queue, uint32_t role)
{
   return dec_queue_has_role(queue, (enum d3d12_video_role)role);
}

/* ---- 绑定与解绑 ------------------------------------------------------------ */

/* 堆绑到一条解码队列、必要时建块。调用方持堆锁（d3d12_video_dec_heap_bind 取锁之
 * 后转到这里；工作线程在 run 里已经持锁）。 */
HRESULT
d3d12_video_dec_heap_bind_locked(struct d3d12_video_decoder_heap *heap,
                                 struct d3d12_queue *queue, const char **out_why)
{
   const char *why = NULL;
   uint32_t home = 0, job = 0;
   struct VideoCoreDecoder *core;
   HRESULT hr = S_OK;

   if (out_why != NULL)
      *out_why = NULL;
   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       queue == NULL) {
      if (out_why != NULL)
         *out_why = "argument";
      return E_INVALIDARG;
   }

   /* 队列的类型与设备：只有解码队列带单元 1 与单元 2 的影子上下文，堆的块地址也
    * 只落在这台设备上。 */
   if ((unsigned)d3d12_queue_flags_type(d3d12_queue_flags(queue)) !=
       (unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE) {
      why = "queue-type";
      hr = E_INVALIDARG;
      if (VideoLogOnce(&heap->logged, DEC_LOG_QUEUE)) {
         d3d12_log("video: %s rejected (object=%s heap=%p field=%s value=0x%x "
                   "queue=%p; the heap decodes on a video decode queue)",
                   dec_names.end, dec_names.object, (void *)heap, why,
                   (unsigned)d3d12_queue_flags_type(d3d12_queue_flags(queue)),
                   (void *)queue);
      }
      goto out;
   }
   if (d3d12_queue_device(queue) != heap->dev) {
      why = "queue-device";
      hr = E_INVALIDARG;
      if (VideoLogOnce(&heap->logged, DEC_LOG_QUEUE)) {
         d3d12_log("video: %s rejected (object=%s heap=%p field=%s value=%p "
                   "device=%p; the heap belongs to the device %p)",
                   dec_names.end, dec_names.object, (void *)heap, why,
                   (void *)d3d12_queue_device(queue), (void *)queue,
                   (void *)heap->dev);
      }
      goto out;
   }

   /* 本格式的两个角色：H.264、HEVC、VP9 的两份都是单元 1 的影子，AV1 的作业在
    * 单元 2 的影子，旧格式六行与 JPEG 六行各自的影子（公共层要求后两类两份相同）。
    * 表外的格式号返回 0：录制已经按格式拒过，这里按"格式不支持"拒绝。 */
   if (!d3d12_video_dec_roles_of(heap->codec, &home, &job)) {
      why = "codec";
      hr = E_INVALIDARG;
      if (VideoLogOnce(&heap->logged, DEC_LOG_QUEUE)) {
         d3d12_log("video: %s rejected (object=%s heap=%p field=%s value=%u; "
                   "the heap codec has no queue role)",
                   dec_names.end, dec_names.object, (void *)heap, why,
                   heap->codec);
      }
      goto out;
   }

   if (heap->queue == NULL) {
      /* 第一次绑定或解绑之后的再一次绑定：填公共层对象的各项，换上下文句柄。 */
      dec_core_fill(heap);
      core = dec_core(heap);
      if (vcore_c_dec_rebind(core, (void *)(uintptr_t)home,
                             (void *)(uintptr_t)job) != 0) {
         why = "rebind-lost";
         hr = DXGI_ERROR_DEVICE_REMOVED;
         goto out;
      }
      heap->queue = queue;
      heap->node_home = (void *)(uintptr_t)home;
      heap->node_job = (void *)(uintptr_t)job;
      d3d12_log_verbose("video: DecodeFrame heap %p bound to queue %p: codec=%u "
                        "node1=%u node2=%u", (void *)heap, (void *)queue,
                        heap->codec, (unsigned)home, (unsigned)job);
   } else if (heap->queue != queue) {
      /* 换到另一条队列：先等旧队列上的最后一个作业（它的上下文组还活着：拆队列
       * 的路径先排空工作线程、再解绑、最后拆组）。 */
      core = dec_core(heap);
      if (vcore_c_dec_rebind(core, (void *)(uintptr_t)home,
                             (void *)(uintptr_t)job) != 0) {
         why = "rebind-wait";
         if (VideoLogOnce(&heap->logged, DEC_LOG_REBIND)) {
            d3d12_log("video: %s FAIL object=%s heap=%p field=rebind from=%p "
                      "to=%p value=kept (the last job on the previous queue was not "
                      "confirmed complete; the heap stays on it)",
                      dec_names.end, dec_names.object, (void *)heap,
                      (void *)heap->queue, (void *)queue);
         }
         hr = E_FAIL;
         goto out;
      }
      InterlockedIncrement(&dec_counts.rebinds);
      d3d12_log("video: %s heap %p moved from queue %p to queue %p: codec=%u",
                dec_names.end, (void *)heap, (void *)heap->queue, (void *)queue,
                heap->codec);
      heap->queue = queue;
      heap->node_home = (void *)(uintptr_t)home;
      heap->node_job = (void *)(uintptr_t)job;
   }

   if (!heap->built) {
      core = dec_core(heap);
      InterlockedIncrement(&dec_counts.build_calls);
      if (vcore_c_dec_build(core) != 0) {
         InterlockedIncrement(&dec_counts.build_failures);
         heap->built = 0;
         heap->build_reason = "build";
         if (VideoLogOnce(&heap->logged, DEC_LOG_BUILD)) {
            d3d12_log("video: %s FAIL object=%s heap=%p field=build value=%s "
                      "codec=%u %ux%u fmt=%u queue=%p (the frame fails, the next "
                      "frame tries again)", dec_names.create, dec_names.object,
                      (void *)heap,
                      heap->build_reason != NULL ? heap->build_reason : "unknown",
                      heap->codec, heap->width, heap->height, heap->format,
                      (void *)heap->queue);
         }
         why = "build";
         hr = E_FAIL;
         goto out;
      }
      heap->built = 1;
      heap->build_reason = NULL;
      d3d12_log("video: %s: blocks of heap %p are built: codec=%u %ux%u fmt=%u "
                "queue=%p", dec_names.create, (void *)heap, heap->codec,
                heap->width, heap->height, heap->format, (void *)heap->queue);
   }

out:
   if (out_why != NULL)
      *out_why = why;
   return hr;
}

HRESULT
d3d12_video_dec_heap_bind(struct d3d12_video_decoder_heap *heap,
                          struct d3d12_queue *queue, const char **out_why)
{
   HRESULT hr;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC) {
      if (out_why != NULL)
         *out_why = "argument";
      return E_INVALIDARG;
   }
   AcquireSRWLockExclusive(&heap->lock);
   hr = d3d12_video_dec_heap_bind_locked(heap, queue, out_why);
   ReleaseSRWLockExclusive(&heap->lock);
   return hr;
}

/* 队列销毁时的解绑：登记链由 d3d12_video_dec.c 遍历（持链锁），这里对每个堆做
 * 解绑与摘链。堆锁里再看一次绑定的队列，另一条线程可能刚把它换走。 */
static void
dec_queue_gone_visit(struct d3d12_video_decoder_heap *heap, void *arg)
{
   struct d3d12_queue *queue = (struct d3d12_queue *)arg;
   struct VideoCoreDecoder *core;
   int ret;

   if (heap == NULL)
      return;
   AcquireSRWLockExclusive(&heap->lock);
   if (heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC || heap->queue != queue) {
      /* 已经拆掉或刚被换到别的队列：不动它。 */
      ReleaseSRWLockExclusive(&heap->lock);
      return;
   }
   core = dec_core(heap);
   /* 解绑：等旧上下文上的最后一个作业、清作业槽环与 AV1 的在途记录、换空句柄。
    * 等待失败且不是设备丢失（-ENODEV）时说明没有等到作业完成：把堆标成"保留地址"，
    * 拆堆时按 keep_va 放块（不解映射、不拆驱动自有的堆），与 D3D11 一侧销毁表面时
    * 的处理同一口径。设备丢失时视频单元不再运行，仍然释放。 */
   ret = heap->built ? vcore_c_dec_rebind(core, NULL, NULL) : 0;
   if (ret != 0 && ret != -ENODEV)
      heap->keep_va = 1;
   heap->queue = NULL;
   heap->node_home = NULL;
   heap->node_job = NULL;
   heap->worker = NULL;
   if (ret == -ENODEV) {
      /* 设备丢失：视频单元不再运行，没有在途作业会访问这些块，仍然释放。 */
      if (VideoLogOnce(&heap->logged, DEC_LOG_REBIND)) {
         d3d12_log("video: %s FAIL object=%s heap=%p field=unbind value=released "
                   "ret=%d queue=%p (the device is lost; no job can still touch "
                   "the blocks, so the 32-bit addresses and the blocks are "
                   "released when the heap is destroyed)",
                   dec_names.destroy, dec_names.object, (void *)heap, ret,
                   (void *)queue);
      }
   } else if (ret != 0) {
      /* 其它失败：没有等到作业完成，地址与块都保留。 */
      if (VideoLogOnce(&heap->logged, DEC_LOG_REBIND)) {
         d3d12_log("video: %s FAIL object=%s heap=%p field=unbind value=kept "
                   "ret=%d queue=%p (the last job on the queue was not confirmed "
                   "complete; the 32-bit addresses are kept and the blocks are "
                   "not released when the heap is destroyed)",
                   dec_names.destroy, dec_names.object, (void *)heap, ret,
                   (void *)queue);
      }
   }
   d3d12_log("video: %s: heap %p unbound from queue %p (the queue is being "
             "destroyed)", dec_names.destroy, (void *)heap, (void *)queue);
   ReleaseSRWLockExclusive(&heap->lock);
}

void
d3d12_video_dec_queue_gone(struct d3d12_queue *queue)
{
   if (queue == NULL)
      return;
   d3d12_video_dec_heap_registry_visit(dec_queue_gone_visit, queue);
   /* 队列对象随后被拆：丢掉这一条队列的"最近一帧"，此后不再解引用它。 */
   d3d12_video_dec_result_drop(queue);
}

void
d3d12_video_dec_heap_core_destroy(struct d3d12_video_decoder_heap *heap)
{
   struct VideoCoreDecoder *core;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC)
      return;
   core = dec_core(heap);
   /* 解绑时没有等到作业完成的堆：把保留地址交给公共层，随后每次放块都只摘本层的
    * 记录（dec_block_release 按 keep_va 不写日志地留着那块）。 */
   if (heap->keep_va)
      core->keep_va = 1;
   vcore_c_dec_destroy(core);
}

/* ---- 一帧的执行 ------------------------------------------------------------ */

/* 结束帧的交还口看到的上下文：堆与这一帧的记录。 */
struct dec_frame_ctx {
   struct d3d12_video_decoder_heap *heap;
   const struct d3d12_video_dec_cmd *cmd;
   uint32_t slot;
};

/* 参考改记：把本帧参考数组里每个有效号的亮度地址按这一帧给的资源与子资源重算，
 * 改记进表面号表（库按表的亮度地址取参考）。前提是解码器已建块。
 *
 * 应用的参考帧不必与解码时是同一个资源（DXVA 表面号与 CurrPic 的对应关系不变，
 * 资源可以换成一份拷贝）。10 位格式的参考读堆里的紧凑面、AV1 的读内部参考面、旧
 * 格式的读按表面号的原生缓冲（表项存的是块地址）：表里那一项不用改（前两类
 * VideoCoreDecSurfaceSetLuma 返回 0 或在这里直接返回，旧格式与 JPEG 在这里直接返回）。
 * 表里没有这一号（这个堆没有解过它）时同样不改：结束帧按原规则把那一号当作没有
 * 参考。
 *
 * 参考带着另一个解码器堆（VP9 在非关键帧上改分辨率时的用法）：从那个堆的 VP9
 * 表里取那一号的亮度地址、图像尺寸、行距、对齐高度与位深，记进本堆的 VP9 表，
 * 不带 colmv（本帧的参考与它尺寸不同，码流不用上一帧的运动矢量）。其它格式的
 * 同一情形这一帧失败：H.264 与 HEVC 的分辨率只在 IDR、IRAP 处变、那时参考已清
 * 空，AV1 的内部参考面与 CDF 在本堆里，跨堆导入要在公共层的 AV1 一段里改；旧格式
 * 的参考是按表面号的原生缓冲、JPEG 没有参考，两类的参考都在本堆的块里，导入没有
 * 意义，同样拒绝。 */
static int
dec_cross_heap_ref(struct d3d12_video_decoder_heap *heap,
                   const struct d3d12_video_dec_cmd *cmd, uint32_t index,
                   struct d3d12_video_decoder_heap *other, const char **out_why)
{
   const int vp9 = cmd->codec == (uint32_t)VCORE_C_CODEC_VP9_PROFILE0 ||
                   cmd->codec == (uint32_t)VCORE_C_CODEC_VP9_PROFILE2;
   uint64_t luma = 0;
   uint32_t width = 0, height = 0, stride = 0, aligned = 0, bits = 0;
   int ret;

   *out_why = D3D12_VIDEO_DEC_WHY_REF_HEAP;
   if (!vp9) {
      if (VideoLogOnce(&heap->logged, DEC_LOG_REF_HEAP)) {
         d3d12_log("video: %s FAIL object=%s heap=%p field=refHeap value=%p "
                   "index=%u codec=%s frame=%u (a reference frame from another "
                   "decoder heap is only supported for VP9; the frame is not "
                   "submitted)", dec_names.end, dec_names.object, (void *)heap,
                   (void *)other, index, d3d12_video_dec_codec_name(cmd->codec),
                   cmd->frame);
      }
      return -1;
   }

   /* 那个堆的表只在它自己的工作线程上改：持它的锁取值，取完即放。本帧的堆锁已
    * 由调用方持有；同一个解码器的帧在一条队列上按序执行，两个堆互相当参考且同时
    * 在两条队列上执行的用法不成立。 */
   AcquireSRWLockExclusive(&other->lock);
   if (other->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC || !other->built)
      ret = -1;
   else
      ret = VideoCoreDecVp9Query(dec_core(other), index, &luma, &width, &height,
                                 &stride, &aligned, &bits);
   ReleaseSRWLockExclusive(&other->lock);
   if (ret == 0)
      ret = VideoCoreDecVp9Import(dec_core(heap), index, luma, width, height,
                                  stride, aligned, bits);
   if (ret != 0) {
      if (VideoLogOnce(&heap->logged, DEC_LOG_REF_HEAP)) {
         d3d12_log("video: %s FAIL object=%s heap=%p field=refHeap value=%p "
                   "index=%u ret=%d codec=%s frame=%u (the reference frame of "
                   "another decoder heap cannot be imported into the VP9 surface "
                   "table of this heap; the frame is not submitted)",
                   dec_names.end, dec_names.object, (void *)heap, (void *)other,
                   index, ret, d3d12_video_dec_codec_name(cmd->codec), cmd->frame);
      }
      return -1;
   }
   InterlockedIncrement(&dec_counts.ref_imports);
   *out_why = NULL;
   return 0;
}

static int
dec_relabel_refs(struct d3d12_video_decoder_heap *heap,
                 const struct d3d12_video_dec_cmd *cmd, const char **out_why)
{
   struct VideoCoreDecoder *core = dec_core(heap);
   uint32_t i;

   /* AV1 与旧格式、JPEG 的参考都不读本帧参考数组里的纹理地址：AV1 读公共层 AV1
    * 块里的内部参考面（每一号一块，首次作当前帧时建），旧格式读按表面号的原生缓冲
    * （表项存的是块地址），JPEG 没有参考。都不改记、不按纹理算地址。跨堆的参考在
    * 上面已经先按 ref-heap 拒绝过。 */
   for (i = 0; i < cmd->ref_count; ++i) {
      const struct d3d12_video_dec_ref *ref = &cmd->refs[i];

      if (ref->resource != NULL && ref->heap != NULL && ref->heap != heap) {
         if (dec_cross_heap_ref(heap, cmd, i, ref->heap, out_why) != 0)
            return -1;
      }
   }
   if (cmd->codec == (uint32_t)VCORE_C_CODEC_AV1_MAIN ||
       cmd->codec >= (uint32_t)VCORE_C_CODEC_MPEG2)
      return 0;

   for (i = 0; i < cmd->ref_count; ++i) {
      const struct d3d12_video_dec_ref *ref = &cmd->refs[i];
      const D3D12DDIARG_CREATERESOURCE_0109 *desc;
      struct d3d12_video_res_layout layout;
      uint64_t base = 0;
      uint64_t luma;
      uint32_t mip = 0, layer = 0, plane = 0;
      HRESULT hr;

      if (ref->resource == NULL)
         continue;
      /* 跨堆的项已经按那个堆的 VP9 表记过，本帧给的纹理不参与。 */
      if (ref->heap != NULL && ref->heap != heap)
         continue;
      desc = d3d12_resource_desc(ref->resource);
      if (desc == NULL) {
         *out_why = "ref-resource";
         return -1;
      }
      hr = d3d12_video_res_va32(heap->dev, ref->resource, &base);
      if (FAILED(hr)) {
         *out_why = "ref-va32";
         goto fail;
      }
      if (!d3d12_video_res_layout_get(ref->resource, &layout)) {
         *out_why = "ref-layout";
         goto fail;
      }
      if (!d3d12_video_dec_subres_split(ref->subresource, desc->MipLevels,
                                        desc->DepthOrArraySize, &mip, &layer,
                                        &plane)) {
         *out_why = "ref-subresource";
         goto fail;
      }
      /* 参考表面是两平面格式的平面 0：层内偏移取布局的亮度平面。 */
      luma = base + (uint64_t)layer * layout.array_stride + layout.plane_offset[0];
      if (luma > 0xFFFFFFFFull) {
         *out_why = "ref-va32";
         goto fail;
      }
      /* 表里没有这一号、或这一格式的参考不读表：不改记，结束帧按原规则处理。 */
      InterlockedIncrement(&dec_test_set_luma_calls);
      (void)VideoCoreDecSurfaceSetLuma(core, i, luma);
      continue;

   fail:
      if (VideoLogOnce(&heap->logged, DEC_LOG_REFS)) {
         d3d12_log("video: %s FAIL object=%s heap=%p field=%s value=%u codec=%u "
                   "frame=%u subresource=%u (the reference address of this frame "
                   "cannot be computed; the frame is not submitted)",
                   dec_names.end, dec_names.object, (void *)heap, *out_why, i,
                   cmd->codec, cmd->frame, ref->subresource);
      }
      return -1;
   }
   return 0;
}

/* 本帧作业槽的码流块：拷码流的目标。块是公共层建块时交出的一块驱动自有的内存，
 * 大小与视频地址取提交绑定里记的那一份。 */
HRESULT
d3d12_video_dec_core_stream(struct d3d12_video_decoder_heap *heap,
                            uint32_t slot, struct d3d12_video_dec_stream *out)
{
   struct VideoCoreDecoder *core;
   struct d3d10umd_viddec::SubmitBindings b;
   struct d3d12_video_dec_block *block;

   if (out == NULL)
      return E_INVALIDARG;
   memset(out, 0, sizeof *out);
   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       !heap->built)
      return E_FAIL;
   core = dec_core(heap);
   if (!VideoCoreDecBindings(core, &b))
      return E_FAIL;
   if (slot >= b.slot_count || b.slot[slot].bitstream_res == NULL)
      return E_FAIL;
   block = (struct d3d12_video_dec_block *)b.slot[slot].bitstream_res;
   out->buffer = block->buffer;
   out->size = b.slot[slot].bitstream_size != 0u ? b.slot[slot].bitstream_size
                                                : block->size;
   out->va = b.slot[slot].bitstream_va;
   return S_OK;
}

int
d3d12_video_dec_core_begin(struct d3d12_video_decoder_heap *heap,
                           const struct d3d12_video_dec_cmd *cmd,
                           uint32_t *out_slot, const char **out_why)
{
   struct VideoCoreDecoder *core;
   uint64_t wait_fence = 0;
   int ret;

   if (out_why != NULL)
      *out_why = NULL;
   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       cmd == NULL || out_slot == NULL) {
      if (out_why != NULL)
         *out_why = "argument";
      return -1;
   }
   core = dec_core(heap);
   if (!heap->built) {
      if (out_why != NULL)
         *out_why = "build";
      return -1;
   }

   ret = dec_relabel_refs(heap, cmd, out_why);
   if (ret != 0)
      return ret;

   ret = VideoCoreDecPickSlot(core, out_slot, &wait_fence);
   if (ret != 0) {
      if (out_why != NULL)
         *out_why = ret == -ENODEV ? "lost" : "slot-wait";
      return ret;
   }
   return 0;
}

/* 输出目标：解码单元写入的两个平面。除下面的紧凑面一支外，目标就是解码原生输出
 * （d3d12_video_dec_native_output：不开转换时是输出资源本帧那一层，开转换时是参考
 * 纹理那一层，参考纹理为空时是堆内原生面），布局与层号取它，与直方图、转换同一份。
 * 应用资源的地址取 d3d12_video_res_va32（堆的映射加资源在堆里的偏移，解码单元要的
 * 32 位地址）加层号乘层距再加平面偏移；堆内原生面取它自己的 32 位地址。单平面打包的
 * YUY2 只有一个平面：亮度取平面 0 的地址，色度写 0（公共层的 JpegOutputDesc 对 YUY2
 * 同样把色度偏移固定为 0）。
 *
 * direct 为 1（AV1 的后处理器与 JPEG 直接写纹理）时格式是 NV12、P010 或 JPEG 4:2:2
 * 的 YUY2（32 位地址与 64 行对齐都满足解码单元的要求，见 VideoAv1State.h 的
 * OutputLayoutFor）。direct 为 0 且堆的输出格式是 P010 时，解码单元写堆里 CurrPic
 * 号的紧凑参考面（compact 为 1，行距取紧凑行距、对齐高度取 64 行对齐高），提交之后
 * 由 convert 转成原生输出；这一支不是原生输出，因此不经 d3d12_video_dec_native_output。
 * 取不到时写一行原因（log_mask/log_bit 限频）并返回 -1。 */
static int
dec_sink_target(void *ctx, int direct, uint32_t *log_mask, uint32_t log_bit,
                const char *tag, struct VideoCoreTarget *out)
{
   struct dec_frame_ctx *fc = (struct dec_frame_ctx *)ctx;
   const struct d3d12_video_dec_cmd *cmd = fc->cmd;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   struct d3d12_video_dec_native_out dst;
   struct d3d12_video_dec_block *compact = NULL;
   uint64_t compact_pitch = 0;
   uint32_t compact_aligned = 0;
   uint32_t compact_index = 0;
   const char *compact_why = NULL;
   const char *dst_why = NULL;
   uint64_t base = 0;
   uint64_t luma, chroma;
   const char *why = NULL;
   uint32_t *mask = log_mask != NULL ? log_mask : &fc->heap->logged;
   const uint32_t bit = log_mask != NULL ? log_bit : DEC_LOG_TARGET;
   const int compact_target =
      direct == 0 && fc->heap->format == (uint32_t)DXGI_FORMAT_P010;
   HRESULT hr;

   memset(out, 0, sizeof *out);
   memset(&dst, 0, sizeof dst);
   desc = d3d12_resource_desc(cmd->output);
   if (compact_target) {
      /* 10 位格式的非直写解码：目标是堆里 CurrPic 号的紧凑参考面，提交之后由
       * convert 转成原生输出。这一支不经 d3d12_video_dec_native_output：解码单元
       * 写的是紧凑面而不是原生输出，原生输出的位置由 convert 去取。 */
      if (desc != NULL && (uint32_t)desc->Format != fc->heap->format)
         why = "format";
      else if (!dec_current_surface(cmd, &compact_index))
         why = "surface";
      else if ((compact = dec_compact_surface(fc->heap, compact_index,
                                              &compact_why)) == NULL)
         why = compact_why != NULL ? compact_why : "surface";
      else {
         dec_compact_geometry(fc->heap, &compact_pitch, &compact_aligned);
         luma = compact->va32;
         chroma = compact->va32 + compact_pitch * compact_aligned;
         if (luma > 0xFFFFFFFFull || chroma > 0xFFFFFFFFull)
            why = "surface";
         else {
            out->luma = (uint32_t)luma;
            out->chroma = (uint32_t)chroma;
            out->stride = (uint32_t)compact_pitch;
            out->alignedHeight = compact_aligned;
            out->compact = 1;
            out->dxgi = fc->heap->format;
            return 0;
         }
      }
   } else if (!d3d12_video_dec_native_output(fc->heap, cmd, &dst, &dst_why))
      /* 其余情形解码单元直接写原生输出（输出纹理、参考纹理或堆内原生面），位置与
       * 布局取 d3d12_video_dec_native_output，与直方图、转换同一份。 */
      why = dst_why != NULL ? dst_why : "output";
   else if ((uint32_t)dst.layout.format != fc->heap->format)
      why = "format";
   else if (direct != 0 && dst.layout.format != DXGI_FORMAT_NV12 &&
            dst.layout.format != DXGI_FORMAT_P010 &&
            dst.layout.format != DXGI_FORMAT_YUY2)
      /* AV1 的后处理器只写 NV12 与 P010，JPEG 的 4:2:2 直接写 YUY2。堆的格式已在
       * 上一支核过，YUY2 只可能来自以 YUY2 建的 JPEG 堆。 */
      why = "format";
   else if (dst.internal)
      /* 堆内原生面：dst.base 就是它的 32 位地址。 */
      base = dst.base;
   else if (FAILED(hr = d3d12_video_res_va32(fc->heap->dev, cmd->output,
                                             &base)))
      /* 应用资源：解码单元要资源的 32 位映射地址（d3d12_video_res_va32），不是
       * dst.base 的 Mali 地址，这里只借用 dst 的布局与层号。 */
      why = "va32";
   else
      base += (uint64_t)dst.layer * dst.layout.array_stride;

   if (why != NULL) {
      if (VideoLogOnce(mask, bit)) {
         d3d12_log("video: %s FAIL object=%s heap=%p field=%s value=%u "
                   "frame=%u subresource=%u direct=%d fmt=%u (the output target "
                   "of this frame is not available)%s",
                   dec_names.end, dec_names.object, (void *)fc->heap, why,
                   cmd->output_subresource, cmd->frame,
                   cmd->output_subresource, direct,
                   desc != NULL ? (unsigned)desc->Format : 0u,
                   tag != NULL ? tag : "");
      }
      return -1;
   }

   luma = base + dst.layout.plane_offset[0];
   /* 单平面打包的 YUY2 没有第二个平面（布局的平面 1 偏移为 0）：色度地址写 0，
    * 公共层的输出描述对 YUY2 只看亮度地址与行距。 */
   chroma = dst.layout.format == DXGI_FORMAT_YUY2
               ? 0u
               : base + dst.layout.plane_offset[1];
   if (luma > 0xFFFFFFFFull || chroma > 0xFFFFFFFFull) {
      if (VideoLogOnce(mask, bit)) {
         d3d12_log("video: %s FAIL object=%s heap=%p field=%s value=%llu "
                   "frame=%u layer=%u stride=%llu (the address of a plane of the "
                   "output exceeds 32 bits; the frame is not submitted)%s",
                   dec_names.end, dec_names.object, (void *)fc->heap, "plane",
                   (unsigned long long)luma, cmd->frame, dst.layer,
                   (unsigned long long)dst.layout.array_stride,
                   tag != NULL ? tag : "");
      }
      return -1;
   }

   out->luma = (uint32_t)luma;
   out->chroma = (uint32_t)chroma;
   out->stride = (uint32_t)dst.layout.row_pitch;
   out->alignedHeight = dst.layout.aligned_height;
   out->compact = 0;
   out->dxgi = fc->heap->format;
   dec_test_target_luma = (LONG)out->luma;
   dec_test_target_chroma = (LONG)out->chroma;
   dec_test_target_stride = (LONG)out->stride;
   dec_test_target_aligned = (LONG)out->alignedHeight;
   dec_test_target_dxgi = (LONG)out->dxgi;
   return 0;
}

/* 输出资源记本帧的作业值：D3D12 不做隐式同步，应用按自己的栅栏与屏障排先后，
 * 这里不做事。 */
static void
dec_sink_record(void *ctx, uint64_t fence)
{
   (void)ctx;
   (void)fence;
}

/* 紧凑参考面转成应用的 P010（VideoCoreFrameSink 的 convert）：公共层已 CPU 等到本帧
 * 作业完成（sync_after 返回 0），这里取一张 W 专用队列的命令缓冲，两趟派发内部计算
 * 着色器 b10_convert（亮度一趟、色度一趟），再提交并 CPU 等到完成。地址用 Mali
 * GPU 地址：源是 CurrPic 号的紧凑面（亮度在前、色度紧接），目的是解码原生输出
 * （d3d12_video_dec_native_output：输出资源或参考纹理本帧那一层的两个平面，参考纹理
 * 为空时是堆内原生面）。失败写一行原因（每个堆第一次）并返回 -1，公共层把这一帧报失败：紧凑面与
 * 参考仍是对的，应用表面保持旧内容。 */
static int
dec_sink_convert(void *ctx, uint32_t src_bits)
{
   struct dec_frame_ctx *fc = (struct dec_frame_ctx *)ctx;
   struct d3d12_video_decoder_heap *heap = fc->heap;
   const struct d3d12_video_dec_cmd *cmd = fc->cmd;
   struct d3d12_video_dec_block *compact = NULL;
   struct d3d12_video_dec_native_out dst;
   struct d3d12_internal_b10_push push;
   struct d3d12_device *dev = heap->dev;
   uint64_t pitch = 0;
   uint32_t aligned = 0;
   uint32_t index = 0;
   uint32_t groups_x;
   uint32_t value = 0;
   const char *why = NULL;
   const char *compact_why = NULL;
   const char *dst_why = NULL;
   void *cmdbuf = NULL;
   HRESULT hr;

   /* 命令缓冲只在工作线程的任务里可取（W 专用队列）。 */
   if (heap->worker == NULL)
      why = "worker";
   else if (!dec_current_surface(cmd, &index)) {
      why = "current-surface";
      value = index;
   } else if ((compact = dec_compact_surface(heap, index, &compact_why)) == NULL) {
      why = compact_why != NULL ? compact_why : "compact-surface";
      value = index;
   } else if (dev == NULL || dev->backend == NULL ||
              dev->backend->cmd->cmd_dispatch == NULL ||
              dev->backend->cmd->cmd_push_root == NULL ||
              dev->backend->cmd->cmd_bind_compute_shader == NULL)
      why = "backend";
   else if (!d3d12_video_dec_native_output(heap, cmd, &dst, &dst_why))
      /* 目的是解码原生输出（输出纹理、参考纹理或堆内原生面），与直方图、转换
       * 同一份。 */
      why = dst_why != NULL ? dst_why : "output";
   if (why != NULL)
      goto fail;

   dec_compact_geometry(heap, &pitch, &aligned);
   if (pitch == 0u || aligned == 0u || heap->width == 0u || heap->height < 2u) {
      why = "geometry";
      goto fail;
   }
   /* 每行 4 个样本一组、每组一个线程：x 维覆盖一行的组，y 维覆盖行数。 */
   groups_x = (heap->width + 3u) / 4u;
   groups_x = (groups_x + 63u) / 64u;

   hr = d3d12_video_worker_cmdbuf_begin(heap->worker, &cmdbuf);
   if (FAILED(hr)) {
      why = "cmdbuf";
      value = (uint32_t)hr;
      goto fail;
   }

   /* 亮度一趟：每行样本数 = 宽、行数 = 高。 */
   memset(&push, 0, sizeof push);
   push.src = compact->gpu_va;
   push.dst = dst.base + dst.layout.plane_offset[0];
   push.src_stride = (uint32_t)pitch;
   push.dst_stride = (uint32_t)dst.layout.row_pitch;
   push.samples = heap->width;
   push.rows = heap->height;
   push.src_bits = src_bits == 8u ? 8u : 10u;
   hr = d3d12_internal_shader_dispatch_cmdbuf(
      dev, cmdbuf, D3D12_INTERNAL_SHADER_B10_CONVERT, &push,
      (uint32_t)sizeof push, groups_x, push.rows);
   if (FAILED(hr)) {
      why = "dispatch-luma";
      value = (uint32_t)hr;
      goto fail;
   }

   /* 色度一趟：紧凑色度紧接紧凑亮度；每行样本数 = 宽（Cb、Cr 交错）、行数 =
    * 高 / 2。 */
   push.src = compact->gpu_va + pitch * aligned;
   push.dst = dst.base + dst.layout.plane_offset[1];
   push.rows = heap->height / 2u;
   hr = d3d12_internal_shader_dispatch_cmdbuf(
      dev, cmdbuf, D3D12_INTERNAL_SHADER_B10_CONVERT, &push,
      (uint32_t)sizeof push, groups_x, push.rows);
   if (FAILED(hr)) {
      why = "dispatch-chroma";
      value = (uint32_t)hr;
      goto fail;
   }

   hr = d3d12_video_worker_cmdbuf_submit_wait(heap->worker, cmdbuf);
   cmdbuf = NULL;
   if (FAILED(hr)) {
      why = hr == DXGI_ERROR_DEVICE_REMOVED ? "lost" : "submit";
      value = (uint32_t)hr;
      goto fail;
   }
   return 0;

fail:
   if (cmdbuf != NULL)
      d3d12_video_worker_cmdbuf_cancel(heap->worker, cmdbuf);
   if (VideoLogOnce(&heap->logged, DEC_LOG_COMPACT)) {
      d3d12_log("video: %s FAIL object=%s heap=%p field=%s value=%u codec=%u "
                "frame=%u slot=%u fmt=%u surface=%u (the compact surface is not "
                "converted to P010; the output keeps its previous content, the "
                "compact surface and the references stay valid)",
                dec_names.end, dec_names.object, (void *)heap, why, value,
                cmd->codec, cmd->frame, fc->slot, heap->format, index);
   }
   return -1;
}

/* 旧格式的拷贝：公共层要求 native_copy 与 block_copy 两项回调在本帧提交之前就在场
 * （缺任何一项时旧格式整帧拒绝、视频单元不执行）。拷贝在 W 专用队列上用内部
 * 计算着色器 video_copy_rows 按行整字搬运（模块文档 d3d12-video 的 decoder、
 * legacy 与 queue 几节）：
 *
 *   - 亮度一趟：源是原生块 gpu_va、行距是原生布局的 Pitch，目的是解码原生输出
 *     （d3d12_video_dec_native_output：不开转换时是输出资源本帧那一层，开转换时是
 *     参考纹理那一层或堆内原生面）的平面 0、行距是它的视频布局行距；每行的字数是
 *     ceil(宽 / 4)，行数是高。
 *   - 色度一趟：源是原生块 gpu_va 加布局的 ChromaOffset（Cb、Cr 交错，与 NV12 的
 *     色度平面逐字节同形），目的是平面 1；每行的字数是 ceil(2 × ceil(宽 / 2) / 4)，
 *     行数是 ceil(高 / 2)。
 *
 * 两趟在同一个命令缓冲里派发、之后提交并 CPU 等到完成（W 专用队列），所以公共层
 * 随后读到的是拷贝完成的表面，结束帧之后的直方图与解码时转换读的也是这一份（与
 * H.264、HEVC 同一次序：先有原生输出，再算直方图、做转换）；拷贝失败时目的表面
 * 保持旧内容，原生缓冲、参考与表面号表仍然有效，公共层按"可继续"记（结局不是 OK，
 * 直方图与转换不做）。第一处不合即停，每种原因的首次失败写一行
 * （每个堆一次）。 */
static int
dec_sink_native_copy(void *ctx, const struct VideoCoreNativeSrc *src)
{
   struct dec_frame_ctx *fc = (struct dec_frame_ctx *)ctx;
   struct d3d12_video_decoder_heap *heap = fc->heap;
   const struct d3d12_video_dec_cmd *cmd = fc->cmd;
   struct d3d12_video_dec_block *block = NULL;
   struct d3d12_video_dec_native_out dst;
   const char *dst_why = NULL;
   struct d3d12_device *dev = heap->dev;
   struct d3d12_internal_video_copy_rows_push push;
   uint64_t src_luma, src_chroma, src_last_byte;
   uint32_t luma_words = 0, luma_rows = 0, chroma_words = 0, chroma_rows = 0;
   const char *why = NULL;
   uint32_t value = 0;
   void *cmdbuf = NULL;
   HRESULT hr;

   memset(&dst, 0, sizeof dst);
   /* 命令缓冲只在工作线程的任务里可取（W 专用队列）。 */
   if (heap->worker == NULL)
      why = "worker";
   else if (src == NULL || src->res == NULL ||
            (block = (struct d3d12_video_dec_block *)src->res) == NULL ||
            block->gpu_va == 0u || block->buffer == NULL)
      why = "source";
   else if (!d3d12_video_dec_native_output(heap, cmd, &dst, &dst_why))
      why = dst_why != NULL ? dst_why : "output";
   else if (src->width == 0u || src->height == 0u || src->pitch == 0u)
      why = "size";
   else {
      /* 两趟的字数与行数，以及源装不装得下最后一个字：色度紧接亮度，最大字节号
       * 按色度末行的末字算（每行多搬的 0～3 字节仍在行距余量里）。源的块大小与
       * 布局的 FrameSize 两处都要装得下：前者是真实的分配，后者是公共层算出的
       * 布局。 */
      luma_words = (src->width + 3u) / 4u;
      luma_rows = src->height;
      chroma_words = (2u * ((src->width + 1u) / 2u) + 3u) / 4u;
      chroma_rows = (src->height + 1u) / 2u;
      src_last_byte = (uint64_t)src->chromaOffset +
                      (uint64_t)(chroma_rows - 1u) * (uint64_t)src->pitch +
                      (uint64_t)chroma_words * 4u - 1u;
      if (src_last_byte >= (uint64_t)src->size ||
          src_last_byte >= block->size)
         why = "source-size";
      else if (dst.layout.row_pitch > 0xFFFFFFFFull ||
               dst.layout.row_pitch < (uint64_t)luma_words * 4u ||
               dst.layout.row_pitch < (uint64_t)chroma_words * 4u)
         why = "dest-pitch";
      else if (luma_rows > dst.layout.aligned_height ||
               chroma_rows > dst.layout.aligned_height / 2u) {
         /* 目的的平面 0 只有 aligned_height 行、平面 1 只有一半：行数超出时
          * 拷贝会写到平面之外。 */
         why = "dest-height";
      }
   }
   if (why == NULL && (dev == NULL || dev->backend == NULL ||
                       dev->backend->cmd->cmd_dispatch == NULL ||
                       dev->backend->cmd->cmd_push_root == NULL ||
                       dev->backend->cmd->cmd_bind_compute_shader == NULL))
      why = "backend";
   if (why != NULL)
      goto fail;

   /* 目的：解码原生输出的两个平面（不开转换时是应用的输出纹理，开转换时是参考
    * 纹理或堆内原生面；直方图与转换随后读的就是这一份）。源：原生块。 */
   src_luma = block->gpu_va;
   src_chroma = block->gpu_va + (uint64_t)src->chromaOffset;

   hr = d3d12_video_worker_cmdbuf_begin(heap->worker, &cmdbuf);
   if (FAILED(hr)) {
      why = "cmdbuf";
      value = (uint32_t)hr;
      goto fail;
   }

   /* 亮度一趟：每行 ceil(宽 / 4) 个字、高行。 */
   memset(&push, 0, sizeof push);
   push.src = src_luma;
   push.dst = dst.base + dst.layout.plane_offset[0];
   push.src_pitch = src->pitch;
   push.dst_pitch = (uint32_t)dst.layout.row_pitch;
   push.row_words = luma_words;
   push.rows = luma_rows;
   hr = d3d12_internal_shader_dispatch_cmdbuf(
      dev, cmdbuf, D3D12_INTERNAL_SHADER_VIDEO_COPY_ROWS, &push,
      (uint32_t)sizeof push, (luma_words + 63u) / 64u, luma_rows);
   if (FAILED(hr)) {
      why = "dispatch-luma";
      value = (uint32_t)hr;
      goto fail;
   }

   /* 色度一趟：Cb、Cr 交错，每行 ceil(2 × ceil(宽 / 2) / 4) 个字、ceil(高 / 2)
    * 行；源从 ChromaOffset 起。 */
   memset(&push, 0, sizeof push);
   push.src = src_chroma;
   push.dst = dst.base + dst.layout.plane_offset[1];
   push.src_pitch = src->pitch;
   push.dst_pitch = (uint32_t)dst.layout.row_pitch;
   push.row_words = chroma_words;
   push.rows = chroma_rows;
   hr = d3d12_internal_shader_dispatch_cmdbuf(
      dev, cmdbuf, D3D12_INTERNAL_SHADER_VIDEO_COPY_ROWS, &push,
      (uint32_t)sizeof push, (chroma_words + 63u) / 64u, chroma_rows);
   if (FAILED(hr)) {
      why = "dispatch-chroma";
      value = (uint32_t)hr;
      goto fail;
   }

   hr = d3d12_video_worker_cmdbuf_submit_wait(heap->worker, cmdbuf);
   cmdbuf = NULL;
   if (FAILED(hr)) {
      why = hr == DXGI_ERROR_DEVICE_REMOVED ? "lost" : "submit";
      value = (uint32_t)hr;
      goto fail;
   }

   /* 首次成功的详细行：逐趟的字数与行数（排查布局与派发是否一致）。 */
   if (VideoLogOnce(&heap->logged, DEC_LOG_COPY_OK)) {
      d3d12_log("video: %s native copy luma=%ux%u chroma=%ux%u words "
                "(object=%s heap=%p codec=%s frame=%u slot=%u layer=%u "
                "src=0x%llx dst=0x%llx)",
                dec_names.end, luma_words, luma_rows, chroma_words, chroma_rows,
                dec_names.object, (void *)heap,
                d3d12_video_dec_codec_name(cmd->codec), cmd->frame, fc->slot,
                dst.layer, (unsigned long long)src_luma,
                (unsigned long long)dst.base);
   }
   return 0;

fail:
   if (cmdbuf != NULL)
      d3d12_video_worker_cmdbuf_cancel(heap->worker, cmdbuf);
   /* 每种原因的首次失败写一行（同一原因此后只计数）：原因短词作 key。 */
   D3D12_LOG_ONCE(why != NULL ? why : "unknown",
                  "video: %s FAIL object=%s heap=%p field=native-copy value=%s "
                  "result=0x%08lx codec=%s frame=%u slot=%u subresource=%u "
                  "src=%p size=%u pitch=%u %ux%u dst_pitch=%llu dst_rows=%u "
                  "(the native buffer of this frame "
                  "is not copied into the application surface; the output keeps "
                  "its previous content, the native buffer and the references "
                  "stay valid)",
                  dec_names.end, dec_names.object, (void *)heap,
                  why != NULL ? why : "unknown", (unsigned long)value,
                  d3d12_video_dec_codec_name(cmd->codec), cmd->frame, fc->slot,
                  cmd->output_subresource, src != NULL ? src->res : NULL,
                  src != NULL ? src->size : 0u, src != NULL ? src->pitch : 0u,
                  src != NULL ? src->width : 0u, src != NULL ? src->height : 0u,
                  (unsigned long long)dst.layout.row_pitch,
                  dst.layout.aligned_height);
   return -1;
}

/* 旧格式的整块拷贝（VideoCoreFrameSink::block_copy）：MPEG-4 的 N-VOP 把前向参考
 * 的原生块整块拷到当前号的原生块，两块都是驱动自有的块（有后端缓冲），在 W 专用
 * 队列上一次缓冲拷贝、提交并 CPU 等到完成。公共层随后调 native_copy，两次的次序
 * 就是调用次序（都在 W 上、各自等到完成），所以 N-VOP 的输出表面是拷贝之后的内容。
 * 失败时这一帧报失败（stage "block-copy"），每处原因的首次失败写一行。 */
static int
dec_sink_block_copy(void *ctx, const struct VideoCoreBlock *dst,
                    const struct VideoCoreBlock *src, uint64_t bytes)
{
   struct dec_frame_ctx *fc = (struct dec_frame_ctx *)ctx;
   struct d3d12_video_decoder_heap *heap = fc->heap;
   struct d3d12_video_dec_block *dst_block = NULL;
   struct d3d12_video_dec_block *src_block = NULL;
   struct d3d12_device *dev = heap->dev;
   const char *why = NULL;
   uint32_t value = 0;
   void *cmdbuf = NULL;
   HRESULT hr;

   if (heap->worker == NULL)
      why = "worker";
   else if (dst == NULL || src == NULL || dst->res == NULL || src->res == NULL ||
            (dst_block = (struct d3d12_video_dec_block *)dst->res) == NULL ||
            (src_block = (struct d3d12_video_dec_block *)src->res) == NULL ||
            dst_block->buffer == NULL || src_block->buffer == NULL)
      why = "block";
   else if (bytes == 0u || bytes > dst->size || bytes > src->size ||
            bytes > dst_block->size || bytes > src_block->size)
      why = "size";
   else if (dev == NULL || dev->backend == NULL ||
            dev->backend->cmd->cmd_copy_buffer == NULL)
      why = "backend";
   if (why != NULL)
      goto fail;

   hr = d3d12_video_worker_cmdbuf_begin(heap->worker, &cmdbuf);
   if (FAILED(hr)) {
      why = "cmdbuf";
      value = (uint32_t)hr;
      goto fail;
   }
   hr = dev->backend->cmd->cmd_copy_buffer(dev, cmdbuf, dst_block->buffer, 0u,
                                      src_block->buffer, 0u, bytes);
   if (FAILED(hr)) {
      why = "copy";
      value = (uint32_t)hr;
      goto fail;
   }
   hr = d3d12_video_worker_cmdbuf_submit_wait(heap->worker, cmdbuf);
   cmdbuf = NULL;
   if (FAILED(hr)) {
      why = hr == DXGI_ERROR_DEVICE_REMOVED ? "lost" : "submit";
      value = (uint32_t)hr;
      goto fail;
   }

   if (VideoLogOnce(&heap->logged, DEC_LOG_BLOCK_COPY_OK)) {
      d3d12_log("video: %s block copy bytes=%llu (object=%s heap=%p codec=%s "
                "frame=%u slot=%u dst=%p src=%p)",
                dec_names.end, (unsigned long long)bytes, dec_names.object,
                (void *)heap, d3d12_video_dec_codec_name(fc->cmd->codec),
                fc->cmd->frame, fc->slot, (void *)dst, (const void *)src);
   }
   return 0;

fail:
   if (cmdbuf != NULL)
      d3d12_video_worker_cmdbuf_cancel(heap->worker, cmdbuf);
   /* 每种原因的首次失败写一行（同一原因此后只计数）：原因短词作 key。 */
   D3D12_LOG_ONCE(why != NULL ? why : "unknown",
                  "video: %s FAIL object=%s heap=%p field=block-copy value=%s "
                  "result=0x%08lx codec=%s frame=%u slot=%u dst=%p src=%p "
                  "bytes=%llu (the whole-block copy of an uncoded picture did not "
                  "run; the frame is not decoded)",
                  dec_names.end, dec_names.object, (void *)heap,
                  why != NULL ? why : "unknown", (unsigned long)value,
                  d3d12_video_dec_codec_name(fc->cmd->codec), fc->cmd->frame,
                  fc->slot, (void *)dst, (const void *)src,
                  (unsigned long long)bytes);
   return -1;
}

/* JPEG 的 4:0:0 图：硬件只写亮度，色度平面要填成 (0x80, 0x80)。公共层在本帧的
 * 视频作业之前调这一项，填充在 W 专用队列上用内部计算着色器 clear_buffer 把解码
 * 原生输出（d3d12_video_dec_native_output：不开转换时是输出资源本帧那一层，开转换
 * 时是参考纹理那一层或堆内原生面，即 JPEG 直写的那一份）的平面 1 整段填成
 * 0x80808080，提交并 CPU 等到完成，所以填充先于
 * 视频作业完成（公共层的 sync_before 让视频作业等 3D 已提交的工作）。
 *
 * 填充范围取整个平面（行距 × 对齐高度 / 2 字节）：多写的是对齐出来的行，应用不读
 * 它们。单平面打包的 YUY2 没有单独的色度平面，这一项仍然返回 0（公共层遇到 YUY2 的
 * 灰度图时这一帧仍然提交）。失败时这一帧报失败（stage "chroma-fill"），不提交；
 * 每种原因的首次失败写一行（每个堆一次）。 */
static int
dec_sink_chroma_fill(void *ctx)
{
   struct dec_frame_ctx *fc = (struct dec_frame_ctx *)ctx;
   struct d3d12_video_decoder_heap *heap = fc->heap;
   const struct d3d12_video_dec_cmd *cmd = fc->cmd;
   struct d3d12_video_dec_native_out dst;
   const char *dst_why = NULL;
   struct d3d12_internal_clear_push push;
   struct d3d12_device *dev = heap->dev;
   uint64_t bytes;
   uint32_t words = 0;
   uint32_t groups_x = 0, groups_y = 0;
   const char *why = NULL;
   uint32_t value = 0;
   void *cmdbuf = NULL;
   HRESULT hr;

   const D3D12DDIARG_CREATERESOURCE_0109 *desc =
      cmd->output != NULL ? d3d12_resource_desc(cmd->output) : NULL;

   memset(&dst, 0, sizeof dst);
   /* 命令缓冲只在工作线程的任务里可取（W 专用队列）。 */
   if (heap->worker == NULL)
      why = "worker";
   else if (cmd->output != NULL && desc == NULL)
      why = "output";
   else if ((cmd->output != NULL ? (uint32_t)desc->Format : heap->format) !=
            (uint32_t)DXGI_FORMAT_NV12)
      /* 只有 NV12 有单独的色度平面要填：YUY2 是单平面打包格式，公共层遇到
       * YUY2 的灰度图时这一帧仍然提交，这里不填、也不另判。格式在取原生输出
       * 之前先判：输出资源的格式（参考纹理为空时取堆的格式，堆内原生面跟着它）
       * 不是 NV12 时不必取原生输出，也不会因取不到而误报失败。 */
      return 0;
   else if (!d3d12_video_dec_native_output(heap, cmd, &dst, &dst_why))
      why = dst_why != NULL ? dst_why : "output";
   else if (dst.layout.row_pitch == 0u || dst.layout.aligned_height == 0u ||
            (dst.layout.row_pitch % 4u) != 0u)
      why = "size";
   else {
      /* 平面 1 的整段：行距 × 对齐高度 / 2 字节，整字填。字数超过一次派发
       * 能覆盖的范围时按不可用拒绝（不走分块）。 */
      bytes = dst.layout.row_pitch * (uint64_t)dst.layout.aligned_height / 2u;
      if (bytes == 0u || bytes / 4u > 0xFFFFFFFFull ||
          !d3d12_internal_shader_groups(bytes / 4u, &groups_x, &groups_y)) {
         why = "size";
      } else {
         words = (uint32_t)(bytes / 4u);
      }
   }
   if (why == NULL && (dev == NULL || dev->backend == NULL ||
                       dev->backend->cmd->cmd_dispatch == NULL ||
                       dev->backend->cmd->cmd_push_root == NULL ||
                       dev->backend->cmd->cmd_bind_compute_shader == NULL))
      why = "backend";
   if (why != NULL)
      goto fail;

   hr = d3d12_video_worker_cmdbuf_begin(heap->worker, &cmdbuf);
   if (FAILED(hr)) {
      why = "cmdbuf";
      value = (uint32_t)hr;
      goto fail;
   }

   memset(&push, 0, sizeof push);
   push.word_unit[0] = 0x80808080u;
   push.pattern_words = 1u;
   push.word_count = words;
   push.dst = dst.base + dst.layout.plane_offset[1];
   hr = d3d12_internal_shader_dispatch_cmdbuf(
      dev, cmdbuf, D3D12_INTERNAL_SHADER_CLEAR, &push, (uint32_t)sizeof push,
      groups_x, groups_y);
   if (FAILED(hr)) {
      why = "dispatch";
      value = (uint32_t)hr;
      goto fail;
   }

   hr = d3d12_video_worker_cmdbuf_submit_wait(heap->worker, cmdbuf);
   cmdbuf = NULL;
   if (FAILED(hr)) {
      why = hr == DXGI_ERROR_DEVICE_REMOVED ? "lost" : "submit";
      value = (uint32_t)hr;
      goto fail;
   }

   /* 首次成功的详细行：字数、目的地址与输出格式（排查布局与派发是否一致）。 */
   if (VideoLogOnce(&heap->logged, DEC_LOG_FILL_OK)) {
      d3d12_log("video: %s chroma fill words=%u dst=0x%llx (object=%s heap=%p "
                "codec=%s frame=%u slot=%u layer=%u fmt=%u)",
                dec_names.end, words,
                (unsigned long long)(dst.base + dst.layout.plane_offset[1]),
                dec_names.object, (void *)heap,
                d3d12_video_dec_codec_name(cmd->codec), cmd->frame, fc->slot,
                dst.layer, heap->format);
   }
   return 0;

fail:
   if (cmdbuf != NULL)
      d3d12_video_worker_cmdbuf_cancel(heap->worker, cmdbuf);
   /* 每种原因的首次失败写一行（同一原因此后只计数）：原因短词作 key。 */
   D3D12_LOG_ONCE(why != NULL ? why : "unknown",
                  "video: %s FAIL object=%s heap=%p field=chroma-fill value=%s "
                  "result=0x%08lx codec=%s frame=%u slot=%u subresource=%u "
                  "fmt=%u %ux%u (the chroma plane of the 4:0:0 image is not "
                  "filled; the frame is not submitted and the output keeps its "
                  "previous content)",
                  dec_names.end, dec_names.object, (void *)heap,
                  why != NULL ? why : "unknown", (unsigned long)value,
                  d3d12_video_dec_codec_name(cmd->codec), cmd->frame, fc->slot,
                  cmd->output_subresource, (unsigned)dst.layout.format,
                  heap->width, heap->height);
   return -1;
}

HRESULT
d3d12_video_dec_core_frame(struct d3d12_video_decoder_heap *heap,
                           const struct d3d12_video_dec_cmd *cmd, uint32_t slot,
                           struct d3d12_video_dec_result *out,
                           const char **out_stage)
{
   struct VideoCoreDecoder *core;
   struct dec_frame_ctx fc;
   struct VideoCoreFrameIn in;
   struct VideoCoreFrameSink sink;
   struct VideoCoreDecOutcome o;
   void *slices = NULL;
   size_t slice_bytes;

   if (out == NULL)
      return E_INVALIDARG;
   if (out_stage != NULL)
      *out_stage = NULL;
   memset(out, 0, sizeof *out);
   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       cmd == NULL || !heap->built)
      return E_FAIL;
   /* 本帧的提交键清零：结束帧没有走到提交（被拒、等待失败）时这两项保持 0，
    * 解码统计读回时按"结果不可得"处理。调用方持堆锁，提交接点在结束帧里写它们。 */
   heap->job_seq = 0u;
   heap->job_role = 0u;
   core = dec_core(heap);

   /* 片控制的工作副本：H.264 的结束帧按片表就地改排码流与片表，同一张列表可以再
    * 执行一次，记录里的原件不能改。图像参数与量化矩阵只读，直接用记录里的。 */
   slice_bytes = (size_t)cmd->slice_count * (size_t)cmd->slice_size;
   if (slice_bytes != 0u && cmd->slices != NULL) {
      slices = malloc(slice_bytes);
      if (slices == NULL)
         return E_OUTOFMEMORY;
      memcpy(slices, cmd->slices, slice_bytes);
   }

   memset(&in, 0, sizeof in);
   in.slot = slot;
   in.frame = cmd->frame;
   in.stream_bytes = (uint32_t)cmd->bitstream_size;
   /* JPEG 没有片控制（录制不收这一种类，slice_count 为 0），片数上限取 0。 */
   in.slice_cap = cmd->slice_count;
   in.pic = cmd->pic;
   in.qm = cmd->qm_size != 0u ? cmd->qm : NULL;
   /* 霍夫曼表只有 JPEG 的六项收（录制已按格式核过），本帧没交时为空。 */
   in.huff = cmd->huff_size != 0u ? cmd->huff : NULL;
   in.slices = slices;
   in.buffers.count[d3d10umd_viddec::FRAME_BUF_PICTURE_PARAMETERS] = 1u;
   in.buffers.size[d3d10umd_viddec::FRAME_BUF_PICTURE_PARAMETERS] = cmd->pic_size;
   in.buffers.count[d3d10umd_viddec::FRAME_BUF_QUANT_MATRIX] =
      cmd->qm_size != 0u ? 1u : 0u;
   in.buffers.size[d3d10umd_viddec::FRAME_BUF_QUANT_MATRIX] = cmd->qm_size;
   /* 份数按记录：片控制有（H.264、HEVC、VP9、AV1、旧格式）记一份，JPEG 记 0；霍夫
    * 曼表按本帧交没交记 0 或 1。份数与大小的最终判定在公共层的结束帧。 */
   in.buffers.count[d3d10umd_viddec::FRAME_BUF_SLICE_CONTROL] =
      cmd->slice_count != 0u ? 1u : 0u;
   in.buffers.size[d3d10umd_viddec::FRAME_BUF_SLICE_CONTROL] = (uint32_t)slice_bytes;
   in.buffers.count[d3d10umd_viddec::FRAME_BUF_HUFFMAN] =
      cmd->huff_size != 0u ? 1u : 0u;
   in.buffers.size[d3d10umd_viddec::FRAME_BUF_HUFFMAN] = cmd->huff_size;
   in.buffers.count[d3d10umd_viddec::FRAME_BUF_BITSTREAM] = 1u;
   in.buffers.size[d3d10umd_viddec::FRAME_BUF_BITSTREAM] =
      (uint32_t)cmd->bitstream_size;

   fc.heap = heap;
   fc.cmd = cmd;
   fc.slot = slot;
   memset(&sink, 0, sizeof sink);
   sink.ctx = &fc;
   sink.target = dec_sink_target;
   sink.convert = dec_sink_convert;
   sink.record = dec_sink_record;
   sink.native_copy = dec_sink_native_copy;
   sink.block_copy = dec_sink_block_copy;
   sink.chroma_fill = dec_sink_chroma_fill;
   sink.lost.report = dec_lost_report;
   sink.lost.ctx = heap;

   o = VideoCoreDecEndFrame(core, &in, &sink);

   free(slices);
   out->outcome = (uint32_t)o.result;
   out->fence = o.fence;
   out->seq = heap->job_seq;
   out->role = heap->job_role;
   out->slice_errors = o.slice_errors;
   out->slice_severe = o.slice_severe;
   out->missing_mbs = o.missing_mbs;
   if (out_stage != NULL)
      *out_stage = o.stage;
   return S_OK;
}

/* ---- 以下只供单测 ---------------------------------------------------------- */

/* 最近一块经 block_alloc 建出的驱动自有块：32 位视频地址与字节数。旧格式的帧每帧
 * 只建当前表面号的原生缓冲一块，用例据此核对参考的地址就是它。 */
extern "C" void
d3d12_video_dec_core_test_last_block(uint64_t *out_va, uint64_t *out_bytes)
{
   if (out_va != NULL)
      *out_va = (uint64_t)dec_test_last_block_va;
   if (out_bytes != NULL)
      *out_bytes = (uint64_t)dec_test_last_block_bytes;
}

/* 最近一块经 block_alloc 建出的驱动自有块的记录本身（旧格式的原生缓冲）：用例据
 * 它核对拷贝的源地址（gpu_va）、真实大小与 32 位地址，也用它把一个偏小的 size 注
 * 入进去核对越界的拒绝。那块在拆堆之后不再有效，调用方只在拆堆之前读它。 */
extern "C" struct d3d12_video_dec_block *
d3d12_video_dec_core_test_last_block_record(void)
{
   return (struct d3d12_video_dec_block *)(uintptr_t)dec_test_last_block_record;
}

/* 最近一次交出的输出目标（两个平面的地址、行距、对齐高度与格式）。YUY2 的色度
 * 地址在公共层不可见，用例用这一份核对单平面格式的输出目标。 */
extern "C" void
d3d12_video_dec_core_test_last_target(uint32_t *out_luma, uint32_t *out_chroma,
                                      uint32_t *out_stride,
                                      uint32_t *out_aligned, uint32_t *out_dxgi)
{
   if (out_luma != NULL)
      *out_luma = (uint32_t)dec_test_target_luma;
   if (out_chroma != NULL)
      *out_chroma = (uint32_t)dec_test_target_chroma;
   if (out_stride != NULL)
      *out_stride = (uint32_t)dec_test_target_stride;
   if (out_aligned != NULL)
      *out_aligned = (uint32_t)dec_test_target_aligned;
   if (out_dxgi != NULL)
      *out_dxgi = (uint32_t)dec_test_target_dxgi;
}

/* 参考改记里改表面号表的调用次数（VideoCoreDecSurfaceSetLuma 的调用点）：旧格式
 * 与 JPEG 的参考不读应用的纹理，这一计数在它们的帧上应保持 0。两个入口分别清零与
 * 读取，用例在要核的那一批之前清零。 */
extern "C" void
d3d12_video_dec_core_test_surface_set_luma_reset(void)
{
   InterlockedExchange(&dec_test_set_luma_calls, 0);
}

extern "C" unsigned
d3d12_video_dec_core_test_surface_set_luma_calls(void)
{
   return (unsigned)dec_test_set_luma_calls;
}

/* 作业槽环的第 slot 槽：返回 1 表示忙并写出它记的栅栏值，0 表示空闲或槽号越界。
 * 拆堆与解绑按环里最大的栅栏值等最后一个作业，用例据此核对提交记了几个作业值。 */
extern "C" int
d3d12_video_dec_core_test_ring_slot(struct d3d12_video_decoder_heap *heap,
                                    uint32_t slot, uint64_t *out_fence)
{
   struct VideoCoreDecoder *core;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       !heap->built || slot >= (uint32_t)d3d10umd_viddec::JOB_SLOT_COUNT)
      return 0;
   core = dec_core(heap);
   if (!core->ring.slot[slot].busy)
      return 0;
   if (out_fence != NULL)
      *out_fence = core->ring.slot[slot].fence;
   return 1;
}

int
d3d12_video_dec_core_test_bindings(struct d3d12_video_decoder_heap *heap)
{   struct VideoCoreDecoder *core;
   struct d3d10umd_viddec::SubmitBindings b;
   unsigned diff = 0;
   uint32_t i;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       !heap->built)
      return -1;
   core = dec_core(heap);
   if (!VideoCoreDecBindings(core, &b))
      return -1;
   if (b.slot_count != (uint32_t)d3d10umd_viddec::JOB_SLOT_COUNT)
      diff |= 1u;
   if (b.ring != &core->ring)
      diff |= 2u;
   for (i = 0; i < (uint32_t)d3d10umd_viddec::JOB_SLOT_COUNT; ++i) {
      if (b.slot[i].bitstream_va != core->slot[i].bitstream.va ||
          b.slot[i].bitstream_size != core->slot[i].bitstream.size ||
          b.slot[i].priv_va != core->slot[i].priv.va ||
          b.slot[i].priv_size != core->slot[i].priv.size)
         diff |= 4u;
   }
   if (b.rowbuf_va != core->rowbuf.va || b.colmv_size != core->colmv_size)
      diff |= 8u;
   if (b.codec != core->codec || b.width != core->width ||
       b.height != core->height)
      diff |= 16u;
   return (int)diff;
}

void
d3d12_video_dec_core_test_mark_job(struct d3d12_video_decoder_heap *heap,
                                   uint32_t slot, uint64_t fence)
{
   struct VideoCoreDecoder *core;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       !heap->built)
      return;
   core = dec_core(heap);
   (void)d3d10umd_viddec::JobSlotCommit(core->ring, slot, fence);
}

uint64_t
d3d12_video_dec_core_test_chain(struct d3d12_video_decoder_heap *heap,
                                uint64_t wait_value,
                                uint64_t *out_last_submitted, int *out_lost)
{
   struct VideoCoreOps ops;
   uint64_t last = 0u;
   uint64_t ret;
   int lost = 0;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC)
      return 0u;
   ops = dec_ops(heap);
   ret = ops.chain_fence(ops.ctx, heap->node_home, heap->node_job, wait_value,
                         &last, NULL, 0u, 0u, "test", &lost);
   if (out_last_submitted != NULL)
      *out_last_submitted = last;
   if (out_lost != NULL)
      *out_lost = lost;
   return ret;
}

/* 按一帧的记录取一次输出目标（与结束帧的 target 回调同一条路，不改紧凑面、不建块），
 * 交回亮度与色度的 32 位地址、行距、对齐高度、compact 与 dxgi 六项。返回 0 成功（与
 * target 回调同义），-1 失败（原因已写）。C 的链接名：调用方是 C 的测试文件。 */
extern "C" int
d3d12_video_dec_core_test_target(struct d3d12_video_decoder_heap *heap,
                                 const struct d3d12_video_dec_cmd *cmd, int direct,
                                 uint32_t *out_luma, uint32_t *out_chroma,
                                 uint32_t *out_stride, uint32_t *out_aligned,
                                 int *out_compact, uint32_t *out_dxgi)
{
   struct dec_frame_ctx fc;
   struct VideoCoreTarget target;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       cmd == NULL || out_luma == NULL || out_chroma == NULL ||
       out_stride == NULL || out_aligned == NULL || out_compact == NULL ||
       out_dxgi == NULL)
      return -1;
   fc.heap = heap;
   fc.cmd = cmd;
   fc.slot = 0u;
   if (dec_sink_target(&fc, direct, NULL, 0u, " (test)", &target) != 0)
      return -1;
   *out_luma = target.luma;
   *out_chroma = target.chroma;
   *out_stride = target.stride;
   *out_aligned = target.alignedHeight;
   *out_compact = target.compact;
   *out_dxgi = target.dxgi;
   return 0;
}

/* 只供单测：把 alias 堆对象的公共层对象接成 heap 的那一份的"另一个堆"（共用同一个
 * 格式状态与 VP9 表）。假后端的可写映射槽位放不下两个建出块的解码器堆，跨堆参考的
 * 用例用它造出第二个堆对象；导入的读侧与写侧走的代码与两个真堆相同。返回 0 成功；
 * heap 没建成或两个对象的魔数不对时返回 -1。 */
extern "C" int
d3d12_video_dec_core_test_alias(struct d3d12_video_decoder_heap *alias,
                                struct d3d12_video_decoder_heap *heap)
{
   struct VideoCoreDecoder *dst, *src;

   if (alias == NULL || heap == NULL || alias == heap ||
       alias->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC || !heap->built ||
       d3d12_video_dec_heap_core(alias) == NULL)
      return -1;
   dst = dec_core(alias);
   src = dec_core(heap);
   memset(dst, 0, sizeof *dst);
   dst->built = 1;
   dst->fmt = src->fmt;
   dst->codec = src->codec;
   /* 堆一级的"已建块"：跨堆参考的入口按它判那个堆能不能取。这个堆没有自己的
    * 块，拆之前调用方要把它清返回 0（否则拆堆会去拆共用那一份的块）。 */
   alias->built = 1;
   return 0;
}

/* 只供单测：紧凑面表里 index 号那一块。返回 1 表示已建（写它的 32 位地址与字节
 * 数），0 表示没有建。堆的私有区在拆堆之后不可读，调用方只在拆堆之前用它。 */
extern "C" int
d3d12_video_dec_core_test_compact(struct d3d12_video_decoder_heap *heap,
                                  uint32_t index, uint64_t *out_va32,
                                  uint64_t *out_bytes)
{
   struct d3d12_video_dec_block *table;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       index >= (uint32_t)D3D12_VIDEO_DEC_SURFACE_COUNT)
      return 0;
   table = d3d12_video_dec_heap_surfaces(heap);
   if (table == NULL || table[index].heap == NULL)
      return 0;
   if (out_va32 != NULL)
      *out_va32 = table[index].va32;
   if (out_bytes != NULL)
      *out_bytes = table[index].size;
   return 1;
}

int
d3d12_video_dec_core_test_surface_luma(struct d3d12_video_decoder_heap *heap,
                                       uint32_t index, uint64_t *out_luma)
{
   struct VideoCoreDecoder *core;   const d3d10umd_viddec::SurfaceEntry *e;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       !heap->built || out_luma == NULL ||
       heap->codec != (uint32_t)VCORE_C_CODEC_H264)
      return -1;
   core = dec_core(heap);
   e = d3d10umd_viddec::SurfaceFind(core->h264_table, index);
   if (e == NULL)
      return -1;
   *out_luma = e->lumaGpu;
   return 0;
}

int
d3d12_video_dec_core_test_write_stream(struct d3d12_video_decoder_heap *heap,
                                       uint32_t slot, uint64_t offset,
                                       const void *src, size_t bytes)
{
   struct VideoCoreDecoder *core;
   struct d3d10umd_viddec::SubmitBindings b;
   struct d3d12_video_dec_block *block;

   if (heap == NULL || heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC ||
       !heap->built || src == NULL)
      return -1;
   core = dec_core(heap);
   if (!VideoCoreDecBindings(core, &b) || slot >= b.slot_count ||
       b.slot[slot].bitstream_res == NULL)
      return -1;
   block = (struct d3d12_video_dec_block *)b.slot[slot].bitstream_res;
   if (block->cpu == NULL || offset > block->size ||
       (uint64_t)bytes > block->size - offset)
      return -1;
   memcpy((unsigned char *)block->cpu + offset, src, bytes);
   return 0;
}
