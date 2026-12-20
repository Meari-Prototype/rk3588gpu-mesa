/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-TSQ
 */

/*
 * 查询堆对象的实现（模块文档 rk3588gpu-win/docs/d3d12/commands/timestamp-queries/、
 * rk3588gpu-win/docs/d3d12/queries-indirect/occlusion/ 与 pipeline-stats/）。
 *
 * 一个 D3D12 查询堆收七类：
 *
 *   - TIMESTAMP 与 COPY_QUEUE_TIMESTAMP 各对应内部逻辑设备上的一个
 *     VK_QUERY_TYPE_TIMESTAMP 查询池（后端表的 query_pool_create 与
 *     query_pool_destroy，PanVK 一侧见 panvk_d3d12.h 的"命令"一节），另有一块
 *     Count × 8 字节的内联缓冲，建法与遮挡堆相同（建堆时清零）。查询池只是
 *     写时间戳的地方：EndQuery 写下一个下标后随即把这一项复制进内联缓冲，解析只
 *     读内联缓冲，没有结束过的下标因此读到 0。主机侧另记一张"已结束"位图
 *     （每个下标一位），只用于解析时写原因行。
 *   - OCCLUSION 背后是一块 Count × 8 字节的缓冲：建一块驱动内部堆（L0、写合并、
 *     放缓冲、单节点），在整块内存上建缓冲，映射一次、把 Count × 8 字节清零、
 *     解除映射。命令列表的遮挡查询按段录进命令池的虚拟查询池，关闭与解析之前
 *     用汇集着色器把各段的计数求和写进这块缓冲；解析再把它复制或写成 0/1
 * 。
 *   - SO_STATISTICS 背后是一块 Count × 16 字节的缓冲，建法与遮挡堆相同（同一个
 *     内部缓冲的路径，每项 16 字节是 D3D12DDI_QUERY_DATA_SO_STATISTICS 的两个
 *     64 位值）。命令列表的流输出统计查询照遮挡堆的分段与汇集做法写到这块缓冲。
 *   - VIDEO_DECODE_STATISTICS 背后是一块 Count × 32 字节的缓冲，建法与遮挡堆
 *     相同（L0、写合并、单节点、建堆时清零）。每项是
 *     D3D12DDI_QUERY_DATA_VIDEO_DECODE_STATISTICS_0022 的四个字段；CPU 一侧
 *     写这一项，伴随段按 GPU 地址读它。
 *   - PIPELINE_STATISTICS 与 PIPELINE_STATISTICS1 各对应一个
 *     VK_QUERY_TYPE_PIPELINE_STATISTICS 查询池，统计位前 11 位全开
 *     （D3D12_QUERY_STAT_ALL）。管线统计 1 另建一个
 *     VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT 的查询池（槽数相同），统计池在
 *     内部设备启用 meshShaderQueries 时计前 13 位（加任务、网格调用数两位）；没
 *     启用时网格图元池无法创建来，统计池仍是 11 位，三项按 0 解析。网格图元在
 *     Vulkan 里不是管线统计的一位，所以要用另一个池。
 * 堆对象就地构造在运行时给的私有内存里，记魔数、Type 与 Count；销毁、以及命令
 * 列表一方按下标写时间戳、开始与结束查询、解析结果，据此判断对象是否建出。三类
 * 内联堆（遮挡、流输出统计、视频解码统计）与两类时间戳堆另记缓冲句柄、GPU 地址
 * 与承载它的内部堆（内部堆对象另行分配，随堆销毁）。管线统计 1 的堆另记网格
 * 图元池的句柄。
 *
 * 两类管线统计堆建池时不初始化查询池：堆另记一个"已认领初始化"标志，第一次被
 * 提交的列表引用时由提交入口认领，后端在那一批最前面整池复位并按下标空开空关
 * 一次（文件末尾的三个函数，做法照 vkd3d-proton）。三类内联堆与两类时间戳堆
 * 建堆时缓冲已清零，解析只读这块缓冲，不需要这一步。时间戳堆与 vkd3d-proton
 * 不同：vkd3d-proton 在首次提交时给时间戳池的每个下标写一次当时的时间戳
 * （[参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:25117-25145]），没有结束过的
 * 下标解析出的是那一时刻；本驱动照 Windows 上的驱动与 WARP 的行为让它解析为 0
 * （规范对解析未结束的查询写的是未定义行为）。
 *
 * 流输出统计堆要求内部设备报告变换反馈查询（图形能力的 xfb_queries）：不报告时
 * 写原因、返回 E_NOTIMPL，不建对象。视频解码统计的查询类型只收在解码列表上
 * （d3d12_video_aux.c 的延后段），查询堆本身照内联堆的做法建出。
 * Count 为 0 返回 E_INVALIDARG；NodeMask 只收 0 与 1。
 *
 * 堆不记七类未释放计数（销毁设备的未释放行格式不变）：建出与拆掉是否配对由
 * 单测按后端调用次数核对；建池失败时再调一次后端的 query_pool_destroy 收尾，
 * 使后端的建与拆调用总是成对。查询堆的驻留、逐出、让出与收回按栅栏的做法
 * （背后是 kmod 的内部分配），本模块不参与。
 *
 * 日志：建成行与销毁行每一类堆的第一次写关键行、之后只在详细开关下写（应用
 * 会建大量查询堆）；每个拒绝写出对象、字段与取值，同一原因只在第一次写出、之后计数
 * （tasks/process.md 第 4 节）。
 */

#include "d3d12_query_heap.h"

#include <string.h>

#include "d3d12_device.h"
#include "d3d12_gfx_caps.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"

/* 堆对象的魔数，取 "QHEA" 的 ASCII 值。建出时置上，拆掉时清掉；销毁与命令
 * 一方的入口据此判断对象是否建出。 */
#define D3D12_QUERY_HEAP_MAGIC 0x51484541u

/* 堆对象：字段对模块外不透明。命令列表一方（d3d12_cmd_query.c）、汇集与解析的
 * 视图绑定经下面的只读查询取后端池句柄、查询个数、建立类型、内联堆的缓冲与视频
 * 解码统计堆的缓冲，按不透明指针传回后端表，不解引用本结构。
 *
 * initialized 是"已经认领初始化"标志：建堆时为 0（建池时不初始化），提交入口
 * 第一次认领时原子换成 1，之后保持 1。只经 d3d12_query_heap_needs_init 与
 * d3d12_query_heap_claim_init 读写；只有两类管线统计堆用它。
 *
 * inline_buffer、inline_address 与 inline_heap 是内联缓冲（遮挡堆与时间戳堆每项
 * 8 字节、流输出统计堆每项 16 字节）、它的 GPU 地址与承载它的内部堆；
 * decode_stats_buffer、decode_stats_address、decode_stats_cpu 与
 * decode_stats_heap 是视频解码统计堆的缓冲、它的常驻 CPU 映射与其承载堆。其余
 * 类型这七项为空。
 *
 * ended_bits 是时间戳堆的"本进程录过 EndQuery"位图：每 32 个下标一个 LONG，
 * 建堆时全 0。多个线程可能同时在不同的列表上结束同一个堆的下标，置位用
 * InterlockedOr；读不加锁（只用于日志，读到旧值只影响要不要写一行原因）。其余
 * 类型为空。 */
struct d3d12_query_heap {
   uint32_t magic;
   struct d3d12_device *dev;
   void *backend_pool;
   /* 管线统计 1 的网格图元生成查询池（VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT
    * 的池）；其余类型与网格图元池没有建出时为空。 */
   void *mesh_pool;
   D3D12DDI_QUERY_HEAP_TYPE type;
   uint32_t count;
   volatile LONG initialized;
   void *inline_buffer;
   uint64_t inline_address;
   struct d3d12_heap *inline_heap;
   void *decode_stats_buffer;
   uint64_t decode_stats_address;
   void *decode_stats_cpu;
   struct d3d12_heap *decode_stats_heap;
   volatile LONG *ended_bits;
};

/* 两类时间戳堆。 */
static bool
query_heap_type_is_timestamp(D3D12DDI_QUERY_HEAP_TYPE type)
{
   return type == D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP ||
          type == D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP;
}

/* 有内联缓冲（inline_buffer）的四类堆：遮挡、流输出统计与两类时间戳。 */
static bool
query_heap_type_has_inline(D3D12DDI_QUERY_HEAP_TYPE type)
{
   return type == D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION ||
          type == D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS ||
          query_heap_type_is_timestamp(type);
}

/* 建成行与销毁行的计数键：每一类堆各计各的，每一类的第一次都写关键行（不开
 * 详细开关的运行也能读到某一类堆是否建出）。 */
static const char *
query_heap_log_key(D3D12DDI_QUERY_HEAP_TYPE type, bool destroyed)
{
   switch (type) {
   case D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP:
      return destroyed ? "destroyed copy queue timestamp"
                       : "created copy queue timestamp";
   case D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION:
      return destroyed ? "destroyed occlusion" : "created occlusion";
   case D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS:
      return destroyed ? "destroyed stream output statistics"
                       : "created stream output statistics";
   case D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS:
      return destroyed ? "destroyed video decode statistics"
                       : "created video decode statistics";
   case D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS:
      return destroyed ? "destroyed pipeline statistics"
                       : "created pipeline statistics";
   case D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1:
      return destroyed ? "destroyed pipeline statistics 1"
                       : "created pipeline statistics 1";
   default:
      return destroyed ? "destroyed" : "created";
   }
}

SIZE_T
d3d12_query_heap_private_size(void)
{
   return sizeof(struct d3d12_query_heap);
}

SIZE_T APIENTRY
d3d12_query_heap_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_QUERY_HEAP_0001 *pArgs)
{
   (void)hDevice;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null query heap desc",
                     "pfnCalcPrivateQueryHeapSize: invalid argument: pArgs "
                     "is NULL, return 0");
      return 0;
   }
   return d3d12_query_heap_private_size();
}

/* 建内联缓冲（遮挡、流输出统计、两类时间戳）与视频解码统计堆共用的内部缓冲：一块
 * Count × 每项字节数的 GPU 缓冲。承载它的内部堆按驱动自己建的堆的写法
 * （d3d12_heap_create 与后端 buffer_create，照命令池临时缓冲的建块
 * [d3d12_cmd_pool.c 的 d3d12_cmd_scratch_block_create]）：堆对象的内存由本函数
 * 分配，大小是 d3d12_heap_private_size()；堆的 CPU 页属性为写合并，建好缓冲后
 * 映射一次、把整段清零、解除映射。
 *
 * what 只用于日志行，写这块缓冲属于哪一类堆。失败时按相反次序收尾：建缓冲失败
 * 拆掉内部堆，映射失败再拆掉缓冲，最后释放堆对象的内存。每次失败写一行对象、
 * 字段与取值。成功时把缓冲句柄、GPU 地址、CPU 映射与内部堆经输出参数交回。
 *
 * cpu_out 为空时映射只用来清零、随即解除；非空时清零之后保持映射并把 CPU 指针
 * 交回（视频解码统计堆要由延后段的工作线程在 CPU 上写每一项），拆堆时解除。
 */
static HRESULT
query_heap_create_internal_buffer(struct d3d12_query_heap *heap, uint64_t bytes,
                                  const char *what, void **buffer_out,
                                  uint64_t *address_out,
                                  void **cpu_out,
                                  struct d3d12_heap **heap_out)
{
   struct d3d12_device *dev = heap->dev;
   D3D12DDIARG_CREATEHEAP_0001 desc;
   D3D12DDI_HDEVICE hDevice;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE h_rt;
   struct d3d12_heap *buffer_heap = NULL;
   void *buffer = NULL;
   void *map = NULL;
   uint64_t address = 0;
   HRESULT hr;

   if (dev->backend == NULL || dev->backend->buffer_create == NULL) {
      D3D12_LOG_ONCE("no buffer create for the query heap buffer",
                     "pfnCreateQueryHeap: this build has no buffer create "
                     "backend, the %s query heap %p (count %lu) gets no "
                     "buffer, return E_FAIL (0x80004005)",
                     what, (void *)heap, (unsigned long)heap->count);
      return E_FAIL;
   }
   /* 清零按 SIZE_T 的长度做：32 位目标上整段放不进一个 size_t 时无法创建这么长的
    * 缓冲。 */
   if (bytes > (uint64_t)SIZE_MAX) {
      D3D12_LOG_ONCE("query heap buffer too large to clear",
                     "pfnCreateQueryHeap: the %s query heap %p needs %llu "
                     "bytes (count %lu), which does not fit in SIZE_T on this "
                     "platform, return E_OUTOFMEMORY (0x8007000e)",
                     what, (void *)heap, (unsigned long long)bytes,
                     (unsigned long)heap->count);
      return E_OUTOFMEMORY;
   }

   buffer_heap = HeapAlloc(GetProcessHeap(), 0, d3d12_heap_private_size());
   if (buffer_heap == NULL) {
      D3D12_LOG_ONCE("no host memory for the query heap buffer",
                     "pfnCreateQueryHeap: no host memory for the internal heap "
                     "object of the %s query heap %p (count %lu, %llu "
                     "bytes), return E_OUTOFMEMORY (0x8007000e)",
                     what, (void *)heap, (unsigned long)heap->count,
                     (unsigned long long)bytes);
      return E_OUTOFMEMORY;
   }

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = bytes;
   desc.Alignment = 0;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = buffer_heap;
   memset(&h_rt, 0, sizeof(h_rt));

   hr = d3d12_heap_create(hDevice, hHeap, h_rt, &desc);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("query heap internal heap create failed",
                     "pfnCreateQueryHeap: the internal heap of the %s "
                     "query heap %p was not created (%llu bytes, HRESULT "
                     "0x%08lx), return it",
                     what, (void *)heap, (unsigned long long)bytes,
                     (unsigned long)hr);
      HeapFree(GetProcessHeap(), 0, buffer_heap);
      return hr;
   }

   hr = dev->backend->buffer_create(dev, d3d12_heap_memory(buffer_heap), 0,
                                    bytes, &buffer, &address);
   if (FAILED(hr) || buffer == NULL) {
      hr = FAILED(hr) ? hr : E_FAIL;
      D3D12_LOG_ONCE("query heap buffer create failed",
                     "pfnCreateQueryHeap: the %llu byte buffer of the %s "
                     "query heap %p was not created on the internal heap %p "
                     "(HRESULT 0x%08lx, buffer is %s), the heap is released",
                     (unsigned long long)bytes, what, (void *)heap,
                     (void *)buffer_heap, (unsigned long)hr,
                     buffer == NULL ? "NULL" : "valid");
      d3d12_heap_destroy(hDevice, hHeap);
      HeapFree(GetProcessHeap(), 0, buffer_heap);
      return hr;
   }

   hr = d3d12_heap_map(hDevice, hHeap, &map);
   if (FAILED(hr) || map == NULL) {
      hr = FAILED(hr) ? hr : E_FAIL;
      D3D12_LOG_ONCE("query heap buffer map failed",
                     "pfnCreateQueryHeap: mapping the internal heap %p of the "
                     "%s query heap %p failed (%llu bytes, HRESULT "
                     "0x%08lx, pointer is %s), the buffer and the heap are "
                     "released",
                     (void *)buffer_heap, what, (void *)heap,
                     (unsigned long long)bytes, (unsigned long)hr,
                     map == NULL ? "NULL" : "valid");
      dev->backend->buffer_destroy(dev, buffer);
      d3d12_heap_destroy(hDevice, hHeap);
      HeapFree(GetProcessHeap(), 0, buffer_heap);
      return hr;
   }

   /* 建堆时清零整段：每个下标在被查询写入之前解析都读到 0（二值遮挡的解析对 0
    * 写 0；视频解码统计在写入之前是 Status 0、其余字段 0）。需要常驻映射的一类
    * 保持映射，其余解除。 */
   memset(map, 0, (size_t)bytes);
   if (cpu_out != NULL) {
      *cpu_out = map;
   } else {
      d3d12_heap_unmap(hDevice, hHeap);
   }

   *buffer_out = buffer;
   *address_out = address;
   *heap_out = buffer_heap;
   return S_OK;
}

/* 拆内联缓冲与视频解码统计堆共用的内部缓冲：先拆缓冲、再拆内部堆、最后释放内部
 * 堆对象的内存出来。管线统计两类不调本函数。cpu 非空时先解除建堆时保持的映射，此后视频单元与
 * 工作线程都不再访问这块缓冲（拆堆之前应用已用完这次查询）。 */
static void
query_heap_destroy_internal_buffer(struct d3d12_query_heap *heap, void **buffer,
                                   uint64_t *address, void **cpu,
                                   struct d3d12_heap **heap_out)
{
   struct d3d12_device *dev = heap->dev;
   D3D12DDI_HDEVICE hDevice;
   D3D12DDI_HHEAP hHeap;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = *heap_out;

   if (cpu != NULL && *cpu != NULL && *heap_out != NULL) {
      d3d12_heap_unmap(hDevice, hHeap);
      *cpu = NULL;
   }

   if (*buffer != NULL) {
      if (dev->backend != NULL && dev->backend->buffer_destroy != NULL)
         dev->backend->buffer_destroy(dev, *buffer);
      else
         D3D12_LOG_ONCE("no query heap buffer destroy",
                        "pfnDestroyQueryHeap: this build has no buffer destroy "
                        "backend, the buffer %p of the query heap %p "
                        "is not released", *buffer, (void *)heap);
   }

   if (*heap_out != NULL) {
      d3d12_heap_destroy(hDevice, hHeap);
      HeapFree(GetProcessHeap(), 0, *heap_out);
   }

   *buffer = NULL;
   *address = 0;
   *heap_out = NULL;
}

/* 建内联缓冲：一块 Count × 每项字节数的缓冲。遮挡堆与两类时间戳堆每项 8 字节、
 * 流输出统计堆每项 16 字节，四类共用这条路径。 */
static HRESULT
query_heap_create_inline(struct d3d12_query_heap *heap, uint64_t item_bytes,
                         const char *what)
{
   return query_heap_create_internal_buffer(
      heap, (uint64_t)heap->count * item_bytes, what, &heap->inline_buffer,
      &heap->inline_address, NULL, &heap->inline_heap);
}

/* 拆内联缓冲。 */
static void
query_heap_destroy_inline(struct d3d12_query_heap *heap)
{
   query_heap_destroy_internal_buffer(heap, &heap->inline_buffer,
                                      &heap->inline_address, NULL,
                                      &heap->inline_heap);
}

/* 时间戳堆的"已结束"位图：每 32 个下标一个 LONG，全 0。Count 不超过 32 位，
 * 字数乘 sizeof(LONG) 在 32 位目标上也不回绕（最多约 512 MiB）。 */
static HRESULT
query_heap_create_ended_bits(struct d3d12_query_heap *heap)
{
   SIZE_T words = ((SIZE_T)heap->count + 31u) / 32u;

   heap->ended_bits = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                words * sizeof(LONG));
   if (heap->ended_bits == NULL) {
      D3D12_LOG_ONCE("no host memory for the timestamp ended bits",
                     "pfnCreateQueryHeap: no host memory for the ended-index "
                     "bitmap of the timestamp query heap %p (type %u, count "
                     "%lu, %lu bytes), return E_OUTOFMEMORY (0x8007000e)",
                     (void *)heap, (unsigned)heap->type,
                     (unsigned long)heap->count,
                     (unsigned long)(words * sizeof(LONG)));
      return E_OUTOFMEMORY;
   }
   return S_OK;
}

static void
query_heap_destroy_ended_bits(struct d3d12_query_heap *heap)
{
   if (heap->ended_bits != NULL)
      HeapFree(GetProcessHeap(), 0, (void *)heap->ended_bits);
   heap->ended_bits = NULL;
}

/* 建视频解码统计堆的缓冲：一块 Count × 32 字节的缓冲，每项一项
 * D3D12DDI_QUERY_DATA_VIDEO_DECODE_STATISTICS_0022。CPU 映射保持到拆堆。 */
static HRESULT
query_heap_create_decode_stats(struct d3d12_query_heap *heap)
{
   return query_heap_create_internal_buffer(
      heap, (uint64_t)heap->count * 32, "video decode statistics",
      &heap->decode_stats_buffer, &heap->decode_stats_address,
      &heap->decode_stats_cpu, &heap->decode_stats_heap);
}

/* 拆视频解码统计堆的缓冲。 */
static void
query_heap_destroy_decode_stats(struct d3d12_query_heap *heap)
{
   query_heap_destroy_internal_buffer(heap, &heap->decode_stats_buffer,
                                      &heap->decode_stats_address,
                                      &heap->decode_stats_cpu,
                                      &heap->decode_stats_heap);
}

HRESULT APIENTRY
d3d12_query_heap_create(D3D12DDI_HDEVICE hDevice,
                        const D3D12DDIARG_CREATE_QUERY_HEAP_0001 *pArgs,
                        D3D12DDI_HQUERYHEAP hHeap)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_query_heap *heap;
   struct d3d12_cmd_rules_error err;
   void *backend_pool = NULL;
   void *mesh_pool = NULL;
   uint32_t kind;
   uint32_t statistics;
   HRESULT hr;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateQueryHeap: invalid argument: hDevice is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null query heap private memory",
                     "pfnCreateQueryHeap: invalid argument: hHeap.pDrvPrivate "
                     "is NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   heap = (struct d3d12_query_heap *)hHeap.pDrvPrivate;
   /* 先清零：失败路径上运行时可能仍会调 pfnDestroyQueryHeap，零值让它什么
    * 也不做。 */
   memset(heap, 0, sizeof(*heap));
   heap->dev = dev;

   if (!d3d12_query_heap_desc_valid(pArgs, &err)) {
      /* 以原因短语作键：同一字段可能有多种原因，各写第一次；同一原因才只写
       * 第一次、之后计数。 */
      D3D12_LOG_ONCE(err.reason,
                     "pfnCreateQueryHeap: query heap desc rejected: %s=%llu "
                     "(%s), return HRESULT 0x%08lx",
                     err.field, err.value, err.reason,
                     (unsigned long)err.hr);
      return err.hr;
   }

   /* 流输出统计堆要内部设备报告变换反馈查询（图形能力的 xfb_queries）：不报告
    * 时按"不支持"回答。建立堆失败会让运行时移除设备，因此这里返回 E_NOTIMPL，
    * 不建出之后才失败的对象。 */
   if (pArgs->Type == D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS) {
      struct d3d12_gfx_caps caps;

      if (dev->backend == NULL || dev->backend->gfx_caps == NULL) {
         D3D12_LOG_ONCE("so statistics query heap without gfx caps",
                        "pfnCreateQueryHeap: query heap %p (type %u, count %lu) "
                        "rejected: this build has no gfx caps backend, "
                        "xfb_queries cannot be read, return E_NOTIMPL "
                        "(0x80004001)",
                        (void *)heap, (unsigned)pArgs->Type,
                        (unsigned long)pArgs->Count);
         return E_NOTIMPL;
      }
      memset(&caps, 0, sizeof(caps));
      if (!dev->backend->gfx_caps(dev, &caps)) {
         D3D12_LOG_ONCE("so statistics query heap gfx caps false",
                        "pfnCreateQueryHeap: query heap %p (type %u, count %lu) "
                        "rejected: the backend gfx caps entry returned false, "
                        "xfb_queries cannot be read, return E_NOTIMPL "
                        "(0x80004001)",
                        (void *)heap, (unsigned)pArgs->Type,
                        (unsigned long)pArgs->Count);
         return E_NOTIMPL;
      }
      if (!caps.xfb_queries) {
         D3D12_LOG_ONCE("so statistics query heap without xfb queries",
                        "pfnCreateQueryHeap: query heap %p (type %u, count %lu) "
                        "rejected: gfx_caps.xfb_queries=FALSE "
                        "(transformFeedbackQueries is not enabled on the "
                        "internal device), return E_NOTIMPL (0x80004001)",
                        (void *)heap, (unsigned)pArgs->Type,
                        (unsigned long)pArgs->Count);
         return E_NOTIMPL;
      }
   }

   /* 三类内联堆背后是缓冲，不走查询池：遮挡每项 8 字节、流输出统计每项
    * 16 字节、视频解码统计每项 32 字节。 */
   if (pArgs->Type == D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION) {
      heap->type = pArgs->Type;
      heap->count = pArgs->Count;
      hr = query_heap_create_inline(heap, 8, "occlusion");
      if (FAILED(hr))
         return hr;
   } else if (pArgs->Type == D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS) {
      heap->type = pArgs->Type;
      heap->count = pArgs->Count;
      hr = query_heap_create_inline(heap, 16, "stream output statistics");
      if (FAILED(hr))
         return hr;
   } else if (pArgs->Type ==
              D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS) {
      heap->type = pArgs->Type;
      heap->count = pArgs->Count;
      hr = query_heap_create_decode_stats(heap);
      if (FAILED(hr))
         return hr;
   } else {
      switch (pArgs->Type) {
      case D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP:
      case D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP:
         kind = D3D12_QUERY_KIND_TIMESTAMP;
         statistics = 0;
         break;
      case D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS:
      case D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1:
         /* 两类统计堆都建统计池：统计位前 11 位全开，结果大小与复制步长的差别
          * 由命令一方按查询类型处理。 */
         kind = D3D12_QUERY_KIND_PIPELINE_STATISTICS;
         statistics = D3D12_QUERY_STAT_ALL;
         break;
      default:
         /* 校验已经把其余类型拒掉，走不到这里。 */
         return E_NOTIMPL;
      }

      if (dev->backend == NULL || dev->backend->query_pool_create == NULL) {
         D3D12_LOG_ONCE("no query pool backend",
                        "pfnCreateQueryHeap: this build has no query backend, "
                        "query heap %p is not created, return E_FAIL "
                        "(0x80004005)", (void *)heap);
         return E_FAIL;
      }

      /* 管线统计 1 先建网格图元生成查询池，建成才把统计池的位扩到 13 位。
       * 内部设备没有启用 meshShaderQueries 时这个池无法创建来（PanVK 一侧写原因，
       * 网格图元查询与任务、网格调用数的统计位都要这一项）：统计池因此仍然只有 11 位，三项按 0 解析。这里不是拒绝建立堆，只写一次原因，写明
       * 对象、字段与取值。 */
      if (pArgs->Type == D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1) {
         hr = dev->backend->query_pool_create(
            dev, D3D12_QUERY_KIND_MESH_PRIMITIVES_GENERATED, pArgs->Count, 0,
            &mesh_pool);
         if (FAILED(hr)) {
            mesh_pool = NULL;
            statistics = D3D12_QUERY_STAT_ALL;
            D3D12_LOG_ONCE(
               "mesh primitives query pool not created",
               "pfnCreateQueryHeap: query heap %p (type %u, count %lu): the "
               "mesh primitives query pool is not created (backend "
               "query_pool_create returned HRESULT 0x%08lx, kind %u, count "
               "%lu), the internal device does not enable meshShaderQueries; "
               "statistics mask=0x%x (11 bits), so ASInvocations, MSInvocations "
               "and MSPrimitives resolve as 0",
               (void *)heap, (unsigned)pArgs->Type,
               (unsigned long)pArgs->Count, (unsigned long)hr,
               (unsigned)D3D12_QUERY_KIND_MESH_PRIMITIVES_GENERATED,
               (unsigned long)pArgs->Count, (unsigned)statistics);
         } else {
            statistics = D3D12_QUERY_STAT_ALL_MESH_SHADER;
         }
      }

      /* 时间戳堆先建位图与内联缓冲（建堆时清零，解析只读它），再建写时间戳用的
       * 查询池；后面一步失败时按相反次序拆掉前面建的。 */
      if (kind == D3D12_QUERY_KIND_TIMESTAMP) {
         heap->type = pArgs->Type;
         heap->count = pArgs->Count;
         hr = query_heap_create_ended_bits(heap);
         if (FAILED(hr))
            return hr;
         hr = query_heap_create_inline(
            heap, 8,
            pArgs->Type == D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP
               ? "timestamp" : "copy queue timestamp");
         if (FAILED(hr)) {
            query_heap_destroy_ended_bits(heap);
            return hr;
         }
      }

      hr = dev->backend->query_pool_create(dev, kind, pArgs->Count, statistics,
                                           &backend_pool);
      if (FAILED(hr)) {
         /* 统计池无法创建来多半是内部逻辑设备没有启用 pipelineStatisticsQuery
          * （PanVK 一侧写了原因）：前端按"不支持"回答，运行时据此不让应用建
          * 这类堆。时间戳池失败照旧回后端的 HRESULT。 */
         HRESULT result = statistics != 0 ? E_NOTIMPL : hr;

         D3D12_LOG_ONCE(statistics != 0
                           ? "backend statistics pool create failed"
                           : "backend query pool create failed",
                        "pfnCreateQueryHeap: query heap %p not created: backend "
                        "query_pool_create returned HRESULT 0x%08lx (type %u, "
                        "count %lu, statistics 0x%x), return 0x%08lx",
                        (void *)heap, (unsigned long)hr, (unsigned)pArgs->Type,
                        (unsigned long)pArgs->Count, (unsigned)statistics,
                        (unsigned long)result);
         /* 失败收尾也调一次后端拆池：后端对空池什么也不做，建与拆的调用因此
          * 总是成对（timestamp-queries/design.md"生命周期"）。管线统计 1 的堆
          * 建过第二个池（网格图元池，无法创建来时同样是空池），它另收一次。 */
         if (dev->backend->query_pool_destroy != NULL) {
            dev->backend->query_pool_destroy(dev, backend_pool);
            if (pArgs->Type == D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1)
               dev->backend->query_pool_destroy(dev, mesh_pool);
         }
         if (kind == D3D12_QUERY_KIND_TIMESTAMP) {
            query_heap_destroy_inline(heap);
            query_heap_destroy_ended_bits(heap);
         }
         return result;
      }

      heap->backend_pool = backend_pool;
      heap->mesh_pool = mesh_pool;
      heap->type = pArgs->Type;
      heap->count = pArgs->Count;
   }

   heap->magic = D3D12_QUERY_HEAP_MAGIC;

   d3d12_log_first("pfnCreateQueryHeap",
                   query_heap_log_key(heap->type, false),
                   "pfnCreateQueryHeap: query heap %p "
                   "created: type %u, count %lu",
                   (void *)heap, (unsigned)heap->type,
                   (unsigned long)heap->count);
   return S_OK;
}

void APIENTRY
d3d12_query_heap_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HQUERYHEAP hHeap)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_query_heap *heap;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnDestroyQueryHeap: invalid argument: hDevice is NULL, "
                     "the query heap is not destroyed");
      return;
   }
   if (hHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null query heap private memory",
                     "pfnDestroyQueryHeap: invalid argument: "
                     "hHeap.pDrvPrivate is NULL, the query heap is not "
                     "destroyed");
      return;
   }
   heap = (struct d3d12_query_heap *)hHeap.pDrvPrivate;
   if (heap->magic != D3D12_QUERY_HEAP_MAGIC) {
      D3D12_LOG_ONCE("query heap not created",
                     "pfnDestroyQueryHeap: query heap %p was not created "
                     "(magic 0x%08x), the query heap is not destroyed",
                     (void *)heap, heap->magic);
      return;
   }

   switch (heap->type) {
   case D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION:
   case D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS:
      query_heap_destroy_inline(heap);
      break;
   case D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS:
      query_heap_destroy_decode_stats(heap);
      break;
   default:
      if (dev->backend != NULL && dev->backend->query_pool_destroy != NULL) {
         dev->backend->query_pool_destroy(dev, heap->backend_pool);
         /* 管线统计 1 的堆另建过网格图元池（无法创建来时是空池，后端对空池什么
          * 也不做）：它的建与拆同样成对。 */
         if (heap->type == D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1)
            dev->backend->query_pool_destroy(dev, heap->mesh_pool);
      }
      if (query_heap_type_is_timestamp(heap->type)) {
         query_heap_destroy_inline(heap);
         query_heap_destroy_ended_bits(heap);
      }
      break;
   }

   d3d12_log_first("pfnDestroyQueryHeap",
                   query_heap_log_key(heap->type, true),
                   "pfnDestroyQueryHeap: query heap %p "
                   "destroyed: type %u, count %lu",
                   (void *)heap, (unsigned)heap->type,
                   (unsigned long)heap->count);

   heap->magic = 0;
   heap->backend_pool = NULL;
   heap->mesh_pool = NULL;
   heap->count = 0;
}

/* ---- 查询（只读，供单测与命令一方使用） -------------------------------------- */

bool
d3d12_query_heap_is_created(const struct d3d12_query_heap *heap)
{
   return heap != NULL && heap->magic == D3D12_QUERY_HEAP_MAGIC;
}

void *
d3d12_query_heap_backend_pool(const struct d3d12_query_heap *heap)
{
   if (!d3d12_query_heap_is_created(heap))
      return NULL;
   return heap->backend_pool;
}

void *
d3d12_query_heap_mesh_pool(const struct d3d12_query_heap *heap)
{
   if (!d3d12_query_heap_is_created(heap))
      return NULL;
   return heap->mesh_pool;
}

uint32_t
d3d12_query_heap_query_count(const struct d3d12_query_heap *heap)
{
   if (!d3d12_query_heap_is_created(heap))
      return 0;
   return heap->count;
}

D3D12DDI_QUERY_HEAP_TYPE
d3d12_query_heap_type(const struct d3d12_query_heap *heap)
{
   if (!d3d12_query_heap_is_created(heap))
      return (D3D12DDI_QUERY_HEAP_TYPE)-1;
   return heap->type;
}

void *
d3d12_query_heap_inline_buffer(const struct d3d12_query_heap *heap)
{
   if (!d3d12_query_heap_is_created(heap) ||
       !query_heap_type_has_inline(heap->type))
      return NULL;
   return heap->inline_buffer;
}

uint64_t
d3d12_query_heap_inline_address(const struct d3d12_query_heap *heap)
{
   if (!d3d12_query_heap_is_created(heap) ||
       !query_heap_type_has_inline(heap->type))
      return 0;
   return heap->inline_address;
}

void *
d3d12_query_heap_video_decode_stats_buffer(const struct d3d12_query_heap *heap)
{
   if (!d3d12_query_heap_is_created(heap) ||
       heap->type != D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS)
      return NULL;
   return heap->decode_stats_buffer;
}

uint64_t
d3d12_query_heap_video_decode_stats_address(const struct d3d12_query_heap *heap)
{
   if (!d3d12_query_heap_is_created(heap) ||
       heap->type != D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS)
      return 0;
   return heap->decode_stats_address;
}

void *
d3d12_query_heap_video_decode_stats_cpu(const struct d3d12_query_heap *heap)
{
   if (!d3d12_query_heap_is_created(heap) ||
       heap->type != D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS)
      return NULL;
   return heap->decode_stats_cpu;
}

/* ---- 初始化的认领（命令列表与提交入口使用） --------------------------------- */

/* 只有两类管线统计堆要在首次提交时初始化查询池。三类内联堆没有查询池；两类
 * 时间戳堆的查询池只在 EndQuery 里先复位、再写、再复制出这一个下标，解析读
 * 建堆时已清零的内联缓冲，从不复制池里没有写过的下标。 */
static bool
query_heap_skips_init(D3D12DDI_QUERY_HEAP_TYPE type)
{
   return type != D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS &&
          type != D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1;
}

/* 按 vkd3d-proton 的 d3d12_command_list_track_query_heap：录制时只读一次标志，
 * 不加内存序（[参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:6520-6530]）。
 * 读到 0 而提交时已被别的队列认领，只是多记一项，认领时换回 1 即跳过。 */
bool
d3d12_query_heap_needs_init(const struct d3d12_query_heap *heap)
{
   if (!d3d12_query_heap_is_created(heap))
      return false;
   if (query_heap_skips_init(heap->type))
      return false;
   return heap->initialized == 0;
}

/* 按 vkd3d-proton 的 d3d12_command_queue_transition_pool_build：原子交换为 1，
 * 换出 0 的调用方负责初始化（[参考: ext-src/vkd3d-proton/libs/vkd3d/
 * command.c:25191-25193]）。两条队列同时提交引用同一个堆的列表时只有一方换出
 * 0。不需要初始化的堆（见 query_heap_skips_init）回假。 */
bool
d3d12_query_heap_claim_init(struct d3d12_query_heap *heap)
{
   if (!d3d12_query_heap_is_created(heap))
      return false;
   if (query_heap_skips_init(heap->type))
      return false;
   return InterlockedExchange(&heap->initialized, 1) == 0;
}

/* 换回 0：这一批没有交到 GPU，初始化没有执行，堆的下标仍是未初始化状态；不换回
 * 时之后的提交都不再初始化它，解析未写过的下标会读到池内存的旧内容（违反
 * VUID-vkCmdCopyQueryPoolResults-None-09402）。 */
void
d3d12_query_heap_release_init(struct d3d12_query_heap *heap)
{
   if (!d3d12_query_heap_is_created(heap))
      return;
   if (query_heap_skips_init(heap->type))
      return;
   InterlockedExchange(&heap->initialized, 0);
}

/* ---- 时间戳堆的"已结束"位图（只用于日志） ----------------------------------- */

void
d3d12_query_heap_mark_ended(struct d3d12_query_heap *heap, uint32_t index)
{
   if (!d3d12_query_heap_is_created(heap) || heap->ended_bits == NULL ||
       index >= heap->count)
      return;
   InterlockedOr(&heap->ended_bits[index / 32u], (LONG)(1u << (index % 32u)));
}

bool
d3d12_query_heap_first_unended(const struct d3d12_query_heap *heap,
                               uint32_t start, uint32_t count,
                               uint32_t *out_index)
{
   uint64_t i;
   uint64_t end = (uint64_t)start + count;

   if (!d3d12_query_heap_is_created(heap) || heap->ended_bits == NULL ||
       end > heap->count)
      return false;
   for (i = start; i < end; i++) {
      uint32_t word = (uint32_t)heap->ended_bits[i / 32u];

      if ((word & (1u << (i % 32u))) == 0) {
         *out_index = (uint32_t)i;
         return true;
      }
   }
   return false;
}
