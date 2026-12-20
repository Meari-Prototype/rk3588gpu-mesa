/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 块映射的单测（meson test，套件 d3d12 与 d3d12-tile；框架约定见模块文档
 * docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_queues、d3d12_ddi_area_memory 与
 * d3d12_ddi_area_textures 装进表之后调用，与运行时走同一条路：命令队列表的
 * pfnUpdateTileMappings、pfnExecuteCommandLists，设备核心表的
 * pfnCreateHeapAndResource（建堆、建保留资源）与 pfnDestroyHeapAndResource。设备
 * 用假后端与假运行时的核心层回调建出（PC 上没有本驱动的适配器）；假后端按对象记
 * 每块最后绑到的内存与偏移，用例据此核对页表的结果。
 *
 * 用例与用例清单逐条对应：
 *   1. UpdateTileMappings 三例（512×512 R8G8B8A8 3 级，21 块）
 *      依次执行，每步后核映射表与假后端记录的每块目标；用例 2 的 SKIP 块与原本
 *      就是 NULL 的块没有操作，用例 3 只对变化的块（0、1）生成操作。
 *   2. 两个堆：同一个保留缓冲的块映到两个堆，表与目标都正确。
 *   3. 堆的核对：1 MiB 的堆（16 块）映射堆内块号 16 拒绝、15 收下；堆的类别不放
 *      本资源时拒绝；有映射的范围而 hHeap 为空时拒绝；三处表都不变、不调绑定。
 *   4. 打包整体：开发板实测的纹理 A（1024×1024 11 级，打包起始块 85、每切片 7 块）
 *      只映射打包段的 3 块时拒绝，映射全部 7 块收下。
 *   5. 次序：资源建立之后第一个进入的是 pfnUpdateTileMappings 时，先执行待做的零页
 *      绑定、再交这一批；不带 NO_HAZARD 与带 NO_HAZARD 时这一批都排在本队列最后
 *      一个提交点之后，入口本身不提交；完成点写回队列，下一次提交的点是完成点
 *      加一。
 *   6. 失败：内存不足时把块绑回调用前的目标、只报 E_OUTOFMEMORY；其余失败表不变、
 *      设备移除报告一次、原因行一行；已移除的设备丢弃此后的调用。绑定失败而后端
 *      交回非 0 的完成点（已排出一部分）时：完成点先写回队列，绑回的同步点等于
 *      这个完成点，队列下一次提交的点是绑回的完成点加一；其余失败不绑回，队列的
 *      点同样推进到已排出部分的完成点。
 *   7. 真实输入：限制：开发板尚无三个块入口的入参，按 WDK 头的原型与 API
 *      缺省规则把两种形式各输入一遍：运行时填好的值（单区域起点 0、大小为整份
 *      资源、单范围标志 D3D12DDI_TILE_RANGE_FLAG_NONE、计数为总块数，Flags 为
 *      D3D12DDI_TILE_MAPPING_FLAG_NONE）与空指针（区域起点、大小、范围标志与计数
 *      都为空）；资源取开发板实测的保留缓冲入参（Width=200000 Flags=0x90
 *      Layout=1）。另有未知的映射标志位、不是保留资源与只有 SKIP 的调用。
 *   8. 视频队列：在带视频上下文组的解码队列上调用时拒绝，原因行写出队列与资源，
 *      不调绑定、不改表、不报告。
 *   9. CopyTileMappings：用例 1 之后把盒 (1,1) 2×2 拷到同一资源的
 *      (2,2)，目的块 10、11、14、15 得到堆块 10、11、12、13（块 10 先读后写）；跨
 *      资源拷贝；源为全 NULL 时目的被清成 NULL；越界、空指针、不是保留资源、未知
 *      标志与堆的类别不允许目的资源各拒绝一次。Flags 按头文件的"无"取值输入
 *      （限制：开发板尚无这个入口的入参）。每步核堆的反向计数。
 *  10. 堆与映射的生命周期：堆先销毁、设备上有队列时先把 4 块绑回零页（只排队，
 *      不查完成点）、再放堆的内存；没有队列时不绑定、内存在拆堆入口当场放掉，
 *      资源挂上待做链表，之后建队列提交一次按映射表整份重绑；借到的队列上绑回
 *      失败时与没有队列时同样处理；绑回失败而已排出一部分时队列的点推进到已排出
 *      部分的完成点，之后的整份重绑以它为同步点；查完成点一律失败时拆堆仍然
 *      完成、不查完成点、设备不移除；没有队列时堆先销毁、资源又先于重绑销毁时
 *      分配计数配平；
 *      没有队列时堆先销毁、资源未销毁就拆设备时内存不再放第二次、分配计数配平；
 *      两个资源映到同一个堆、交替销毁时计数配平；反向计数"表里没有该资源"与
 *      "块数不够减"两种不一致各写一行原因。
 * 文档：D12-TILE-MAP
 */

#include "d3d12_adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* d3dkmthk.h 的 D3DKMT 枚举、查询与转义（假的 gdi32 按同一组原型）。 */
#ifndef _NTDEF_
typedef LONG NTSTATUS;
#endif
#include <d3dkmthk.h>

/* 0xE08 的信封与出参（rkgpu_esc_hdr、rkgpu_video_state）与请求缓冲的字数。 */
#include "rk3588gpu_wddm.h"
#include "rockchip/vcore/vcore_c.h"

#include "d3d12_arch.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_queue.h"
#include "d3d12_reserved.h"
#include "d3d12_resource.h"
#include "d3d12_tile_map.h"
#include "d3d12_tile_rules.h"
#include "d3d12_video_facts.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 日志收集器 ------------------------------------------------------------ */

static char sink_buf[128 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
   d3d12_log_reset_for_test();
}

static int
sink_contains(const char *text)
{
   return strstr(sink_buf, text) != NULL;
}

static int
sink_occurrences(const char *text)
{
   int n = 0;
   const char *p = sink_buf;

   while ((p = strstr(p, text)) != NULL) {
      n++;
      p++;
   }
   return n;
}

/* 假后端步骤表里从 start 起第一处 name 的下标；没有时回 -1。 */
static int
step_index_from(const char *name, int start)
{
   for (int i = start; i < d3d12_fake_backend_step_count(); i++) {
      const char *step = d3d12_fake_backend_step(i);

      if (step != NULL && strcmp(step, name) == 0)
         return i;
   }
   return -1;
}

/* ---- 设备与表 -------------------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_tile;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_table;
static UINT baseline_allocations;

/* 运行时给的私有内存：资源、堆与队列各几份（大小在 setup_table 里核对）。 */
static uint64_t res_mem[96];
static uint64_t res_plain[96];
static uint64_t heap_a[128];
static uint64_t heap_b[128];
static uint64_t heap_plain[128];
static uint64_t queue_q[64];

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev_tile;
   return hDevice;
}

static void
create_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter;
   struct d3d12_device_live_counts live;

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();

   memset(&dev_tile, 0, sizeof(dev_tile));
   memset(&hAdapter, 0, sizeof(hAdapter));
   hAdapter.pDrvPrivate = (void *)0x55667788;

   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_tile;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;

   if (FAILED(d3d12_device_create(hAdapter, &args))) {
      fprintf(stderr, "FAIL: cannot create the test device\n");
      fails++;
   }
   /* 与 d3d12_reserved_test 同一取法：假运行时的适配器句柄不是驱动的适配器
    * 对象，置空；架构取 v10。 */
   dev_tile.adapter = NULL;
   dev_tile.arch_funcs = d3d12_arch_get(D3D12_ARCH_V10);
   d3d12_device_live_objects(&dev_tile, &live);
   baseline_allocations = live.allocations;
}

static void
destroy_device(void)
{
   d3d12_device_destroy(make_device());
}

static void
setup_table(void)
{
   struct d3d12_ddi_tables table_list;

   memset(&core_table, 0, sizeof(core_table));
   memset(&cl_table, 0, sizeof(cl_table));
   memset(&queue_table, 0, sizeof(queue_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   table_list.command_list = &cl_table;
   table_list.command_queue = &queue_table;
   d3d12_ddi_area_queues(&table_list);
   d3d12_ddi_area_memory(&table_list);
   d3d12_ddi_area_textures(&table_list);
   CHECK(d3d12_resource_private_size() <= sizeof(res_mem));
   CHECK(d3d12_heap_private_size() <= sizeof(heap_a));
   CHECK(d3d12_queue_private_size() <= sizeof(queue_q));
   CHECK(queue_table.pfnUpdateTileMappings != NULL);
}

/* 失败用例会把设备置为已移除：前后各重建一次设备。 */
static void
reset_device(void)
{
   destroy_device();
   create_device();
   setup_table();
}

static void
prepare(void)
{
   d3d12_fake_backend_reset();
   /* 零页的内嵌堆要映射一次并清成 0：打开可写映射。 */
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   d3d12_fake_backend_set_queue_point_done_hr(S_OK);
   sink_reset();
   memset(res_mem, 0, sizeof(res_mem));
   memset(res_plain, 0, sizeof(res_plain));
   memset(heap_a, 0, sizeof(heap_a));
   memset(heap_b, 0, sizeof(heap_b));
   memset(heap_plain, 0, sizeof(heap_plain));
}

/* ---- 资源、堆与队列 -------------------------------------------------------- */

/* 开发板实测的保留缓冲入参：ResourceType=1 Width=200000 Flags=0x90 Layout=1。 */
static D3D12DDIARG_CREATERESOURCE_0109
board_reserved_buffer_desc(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = 200000u;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x90u;
   return desc;
}

/* 开发板实测的保留纹理入参：Format=28、Flags=0x10、SampleDesc.Count=1、
 * Layout=2。宽高与级数由用例给出。 */
static D3D12DDIARG_CREATERESOURCE_0109
board_reserved_texture_desc(uint64_t width, uint32_t height, uint16_t mips)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = mips;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x10u;
   return desc;
}

/* 512×512 R8G8B8A8 3 级的稀疏布局：PanVK 的 mip 尾从第 2 级起（偏移 20 块），
 * 与 d3d12_reserved_test 同一组取值；块 0～19 是图像区域，块 20 在尾内。 */
static void
set_512x512_layout(void)
{
   struct d3d12_sparse_image_layout layout = {
      .granularity_width = 128,
      .granularity_height = 128,
      .granularity_depth = 1,
      .standard = true,
      .single_miptail = false,
      .mip_tail_first_lod = 2u,
      .mip_tail_offset = 20u * 65536u,
      .mip_tail_size = 65536u,
      .mip_tail_stride = 65536u,
      .packed_tiles_per_slice = 1u,
   };

   d3d12_fake_backend_set_sparse_layout(&layout);
}

/* 开发板实测纹理 A（1024×1024 11 级）的稀疏布局：标准级 85 块，打包 7 块。 */
static void
set_texture_a_layout(void)
{
   struct d3d12_sparse_image_layout layout = {
      .granularity_width = 128,
      .granularity_height = 128,
      .granularity_depth = 1,
      .standard = true,
      .single_miptail = false,
      .mip_tail_first_lod = 4u,
      .mip_tail_offset = 85u * 65536u,
      .mip_tail_size = 7u * 65536u,
      .mip_tail_stride = 7u * 65536u,
      .packed_tiles_per_slice = 7u,
   };

   d3d12_fake_backend_set_sparse_layout(&layout);
}

static const D3D12DDI_CLEAR_VALUES clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
};

static HRESULT
reserved_create_at(uint64_t *mem, const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = mem;
   return core_table.pfnCreateHeapAndResource(make_device(), NULL, hHeap,
                                             hRTHeap, desc, &clear_values,
                                             session, hResource);
}

static void
resource_destroy_at(uint64_t *mem)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 只建堆（资源描述为空）。 */
static HRESULT
heap_create_at(uint64_t *mem, UINT64 bytes, unsigned flags, uintptr_t hrt)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = bytes;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)flags;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = mem;
   hRTHeap.handle = (void *)hrt;
   return core_table.pfnCreateHeapAndResource(make_device(), &heap_desc, hHeap,
                                             hRTHeap, NULL, NULL, session,
                                             hResource);
}

static void
heap_destroy_at(uint64_t *mem)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 一个提交缓冲（与堆一起建），用作"不是保留资源"的一例。 */
static HRESULT
committed_buffer_create(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 65536;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = 65536;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_plain;
   hRTHeap.handle = (void *)(uintptr_t)0x40000751u;
   hResource.pDrvPrivate = res_plain;
   return core_table.pfnCreateHeapAndResource(make_device(), &heap_desc, hHeap,
                                             hRTHeap, &desc, &clear_values,
                                             session, hResource);
}

static void
committed_buffer_destroy(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_plain;
   hResource.pDrvPrivate = res_plain;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

static HRESULT
queue_create(void)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;

   memset(queue_q, 0, sizeof(queue_q));
   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_q;
   memset(&hRTQueue, 0, sizeof(hRTQueue));
   hRTQueue.handle = (void *)(uintptr_t)0x5151u;
   return core_table.pfnCreateCommandQueue(make_device(), &args, hQueue,
                                           hRTQueue);
}

static void
queue_destroy(void)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_q;
   core_table.pfnDestroyCommandQueue(make_device(), hQueue);
}

static void *const exec_cmdbufs[1] = { (void *)(uintptr_t)0x7711u };
static struct d3d12_queue_submittable exec_list = {
   .magic = D3D12_QUEUE_SUBMITTABLE_MAGIC,
   .closed = true,
   .type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
   .queue_flags = D3D12DDI_COMMAND_QUEUE_FLAG_3D,
   .cmdbuf_count = 1,
   .cmdbufs = exec_cmdbufs,
};

static void
queue_execute(void)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HCOMMANDLIST list;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_q;
   memset(&list, 0, sizeof(list));
   list.pDrvPrivate = &exec_list;
   queue_table.pfnExecuteCommandLists(hQueue, 1, &list);
}

/* 一次 pfnUpdateTileMappings（队列 Q）。 */
static void
update(uint64_t *res, UINT regions,
       const D3D12DDI_TILED_RESOURCE_COORDINATE *coords,
       const D3D12DDI_TILE_REGION_SIZE *sizes, uint64_t *heap, UINT ranges,
       const D3D12DDI_TILE_RANGE_FLAGS *flags, const UINT *offsets,
       const UINT *counts, D3D12DDI_TILE_MAPPING_FLAGS mapping_flags)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HHEAP hHeap;

   memset(&hQueue, 0, sizeof(hQueue));
   memset(&hResource, 0, sizeof(hResource));
   memset(&hHeap, 0, sizeof(hHeap));
   hQueue.pDrvPrivate = queue_q;
   hResource.pDrvPrivate = res;
   hHeap.pDrvPrivate = heap;
   queue_table.pfnUpdateTileMappings(hQueue, hResource, regions, coords, sizes,
                                     hHeap, ranges, flags, offsets, counts,
                                     mapping_flags);
}

/* ---- 核对辅助 -------------------------------------------------------------- */

static struct d3d12_resource *
res_of(uint64_t *mem)
{
   return (struct d3d12_resource *)mem;
}

static uint64_t
heap_handle(uint64_t *heap)
{
   return (uint64_t)(uintptr_t)d3d12_heap_memory((struct d3d12_heap *)heap);
}

static uint64_t
zero_handle(uint64_t *res)
{
   uint64_t offset;

   return (uint64_t)(uintptr_t)d3d12_reserved_zero_page(res_of(res), &offset);
}

/* 映射表的一项是否等于（heap, heap_tile）；heap 为空表示 NULL 映射。 */
static int
table_is(uint64_t *res, uint32_t tile, uint64_t *heap, uint32_t heap_tile)
{
   uint32_t count = 0;
   const struct d3d12_reserved_mapping *map =
      d3d12_reserved_mappings(res_of(res), &count);

   if (map == NULL || tile >= count)
      return 0;
   if (heap == NULL)
      return map[tile].heap == NULL;
   return map[tile].heap == (struct d3d12_heap *)heap &&
          map[tile].heap_tile == heap_tile;
}

/* 512×512 纹理一块的页表目标（mip 0 是 4×4 块，mip 1 是 2×2 块，块大小 128）：
 * 假后端按区域起点记的内存与偏移。 */
static int
texture_tile_is(uint64_t *res, uint32_t tile, uint64_t memory, uint64_t offset)
{
   bool is_buffer = false;
   void *object = d3d12_reserved_object(res_of(res), &is_buffer);
   uint32_t mip = tile < 16u ? 0u : 1u;
   uint32_t local = tile < 16u ? tile : tile - 16u;
   uint32_t width = tile < 16u ? 4u : 2u;
   uint64_t got_memory = 0, got_offset = 0;

   if (object == NULL || is_buffer)
      return 0;
   if (!d3d12_fake_backend_sparse_region(object, mip, 0u, local % width,
                                         local / width, &got_memory,
                                         &got_offset))
      return 0;
   return got_memory == memory && got_offset == offset;
}

/* 保留缓冲一块的页表目标。 */
static int
buffer_tile_is(uint64_t *res, uint32_t tile, uint64_t memory, uint64_t offset)
{
   bool is_buffer = false;
   void *object = d3d12_reserved_object(res_of(res), &is_buffer);
   uint64_t got_memory = 0, got_offset = 0;

   if (object == NULL || !is_buffer)
      return 0;
   if (!d3d12_fake_backend_sparse_tile(object, tile, &got_memory, &got_offset))
      return 0;
   return got_memory == memory && got_offset == offset;
}

/* 从 start 起的稀疏绑定调用条数（缓冲与图像两种名字）。 */
static int
binds_from(int start)
{
   int count = 0;

   for (int i = start; i < d3d12_fake_backend_sparse_call_count(); i++) {
      const struct d3d12_fake_backend_sparse_call *c =
         d3d12_fake_backend_sparse_call(i);

      if (c != NULL && (strcmp(c->name, "sparse:buffer_bind") == 0 ||
                        strcmp(c->name, "sparse:image_bind") == 0))
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_sparse_call *
last_bind(void)
{
   return d3d12_fake_backend_sparse_call(
      d3d12_fake_backend_sparse_call_count() - 1);
}

static uint64_t
last_submit_point(void)
{
   uint64_t point = 0;

   for (int i = 0; i < d3d12_fake_backend_queue_call_count(); i++) {
      const struct d3d12_fake_backend_queue_call *c =
         d3d12_fake_backend_queue_call(i);

      if (c != NULL && strcmp(c->name, "queue:submit") == 0)
         point = c->point;
   }
   return point;
}

/* 第 start 条队列调用起第一次提交的信号点；没有时回 0。 */
static uint64_t
first_submit_point_from(int start)
{
   for (int i = start; i < d3d12_fake_backend_queue_call_count(); i++) {
      const struct d3d12_fake_backend_queue_call *c =
         d3d12_fake_backend_queue_call(i);

      if (c != NULL && strcmp(c->name, "queue:submit") == 0)
         return c->point;
   }
   return 0;
}

/* 队列 Q 的最后一个信号点（前端记的 last_point）。用例在入口之外读，没有并发。 */
static uint64_t
queue_last_point(void)
{
   return d3d12_queue_last_point_locked((const struct d3d12_queue *)queue_q);
}

static int
submit_calls(void)
{
   int n = 0;

   for (int i = 0; i < d3d12_fake_backend_queue_call_count(); i++) {
      const struct d3d12_fake_backend_queue_call *c =
         d3d12_fake_backend_queue_call(i);

      if (c != NULL && strcmp(c->name, "queue:submit") == 0)
         n++;
   }
   return n;
}

#define K64 65536u

/* ---- 1. UpdateTileMappings 的三例 ----------------------------------------- */

/* 三例的每块期望（H 是堆句柄，数字是堆内块号，-1 是 NULL 与零页）：
 *   case1 {5: (H,10), 6: (H,11), 9: (H,12), 10: (H,13)}
 *   case2 case1 + {14: (H,7), 15: (H,7)}
 *   case3 case2 + {0: (H,0), 1: (H,30)}
 * 其余块为 NULL（-1）。 */
static const int expect_case1[21] = {
   -1, -1, -1, -1, -1, 10, 11, -1, -1, 12, 13, -1, -1, -1, -1, -1,
   -1, -1, -1, -1, -1,
};
static const int expect_case2[21] = {
   -1, -1, -1, -1, -1, 10, 11, -1, -1, 12, 13, -1, -1, -1, 7, 7,
   -1, -1, -1, -1, -1,
};
static const int expect_case3[21] = {
   0, 30, -1, -1, -1, 10, 11, -1, -1, 12, 13, -1, -1, -1, 7, 7,
   -1, -1, -1, -1, -1,
};

static void
check_texture_table(uint64_t *res, uint64_t *heap, const int *expect)
{
   for (uint32_t t = 0; t < 21u; t++) {
      if (expect[t] < 0) {
         CHECK(table_is(res, t, NULL, 0));
         if (t < 20u)
            CHECK(texture_tile_is(res, t, zero_handle(res), 0));
      } else {
         CHECK(table_is(res, t, heap, (uint32_t)expect[t]));
         CHECK(texture_tile_is(res, t, heap_handle(heap),
                               (uint64_t)expect[t] * K64));
      }
   }
}

static void
case_calc_expect(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      board_reserved_texture_desc(512u, 512u, 3u);
   const struct d3d12_fake_backend_sparse_call *c;
   int mark;

   prepare();
   set_512x512_layout();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 64u * K64,
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                        0x40000801u) == S_OK);
   /* 先交一批，让待做的零页绑定执行（两次：图像区域、尾内的不透明区间）。 */
   queue_execute();

   /* 用例 1：mip 0 的盒区域 (1,1) 起 2×2，堆块 10 起连续。 */
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 1, 1, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 4, TRUE, 2, 2, 1 };
      const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
      const UINT offsets[1] = { 10 };
      const UINT counts[1] = { 4 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 1);
      c = last_bind();
      CHECK(c != NULL && c->image_bind_count == 4u && c->opaque_count == 0u &&
            c->hr == S_OK);
      check_texture_table(res_mem, heap_a, expect_case1);
   }

   /* 用例 2：线性区域从块 14 起 4 块（跨进 mip 1 的前两块）；REUSE 堆块 7 两块、
    * SKIP 一块（块 16）、NULL 一块（块 17，原本就是 NULL）。只有块 14、15 变化。 */
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 2, 3, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 4, FALSE, 0, 0, 0 };
      const D3D12DDI_TILE_RANGE_FLAGS flags[3] = {
         D3D12DDI_TILE_RANGE_FLAG_REUSE_SINGLE_TILE,
         D3D12DDI_TILE_RANGE_FLAG_SKIP,
         D3D12DDI_TILE_RANGE_FLAG_NULL,
      };
      const UINT offsets[3] = { 7, 0, 0 };
      const UINT counts[3] = { 2, 1, 1 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, &coord, &size, heap_a, 3, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 1);
      c = last_bind();
      CHECK(c != NULL && c->image_bind_count == 2u && c->opaque_count == 0u);
      check_texture_table(res_mem, heap_a, expect_case2);
   }

   /* 用例 3：两个区域重叠，后一个覆盖前一个；变化的只有块 0、1，块 5、6、9、10
    * 不再出现在这一批里。 */
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coords[2] = {
         { 0, 0, 0, 0 },
         { 1, 0, 0, 0 },
      };
      const D3D12DDI_TILE_REGION_SIZE sizes[2] = {
         { 2, TRUE, 2, 1, 1 },
         { 1, FALSE, 0, 0, 0 },
      };
      const D3D12DDI_TILE_RANGE_FLAGS flags[2] = {
         D3D12DDI_TILE_RANGE_FLAG_NONE,
         D3D12DDI_TILE_RANGE_FLAG_NONE,
      };
      const UINT offsets[2] = { 0, 30 };
      const UINT counts[2] = { 2, 1 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 2, coords, sizes, heap_a, 2, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 1);
      c = last_bind();
      CHECK(c != NULL && c->image_bind_count == 2u && c->opaque_count == 0u);
      check_texture_table(res_mem, heap_a, expect_case3);
   }

   /* 同一调用再来一次：表已是目标，没有变化的块，不调绑定。 */
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 1, 1, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 4, TRUE, 2, 2, 1 };
      const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
      const UINT offsets[1] = { 10 };
      const UINT counts[1] = { 4 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 0);
      check_texture_table(res_mem, heap_a, expect_case3);
   }

   resource_destroy_at(res_mem);
   heap_destroy_at(heap_a);
   queue_destroy();
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* ---- 2. 两个堆 ------------------------------------------------------------- */

static void
case_two_heaps(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
   const UINT counts[1] = { 2 };

   prepare();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000811u) == S_OK);
   CHECK(heap_create_at(heap_b, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000812u) == S_OK);
   CHECK(heap_handle(heap_a) != heap_handle(heap_b));

   /* 块 0、1 映到堆 A 的块 3、4；块 2、3 映到堆 B 的块 0、1。 */
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 0, 0, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 2, FALSE, 0, 0, 0 };
      const UINT offsets[1] = { 3 };

      update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
   }
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 2, 0, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 2, FALSE, 0, 0, 0 };
      const UINT offsets[1] = { 0 };

      update(res_mem, 1, &coord, &size, heap_b, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
   }
   CHECK(table_is(res_mem, 0, heap_a, 3));
   CHECK(table_is(res_mem, 1, heap_a, 4));
   CHECK(table_is(res_mem, 2, heap_b, 0));
   CHECK(table_is(res_mem, 3, heap_b, 1));
   CHECK(buffer_tile_is(res_mem, 0, heap_handle(heap_a), 3u * K64));
   CHECK(buffer_tile_is(res_mem, 1, heap_handle(heap_a), 4u * K64));
   CHECK(buffer_tile_is(res_mem, 2, heap_handle(heap_b), 0u));
   CHECK(buffer_tile_is(res_mem, 3, heap_handle(heap_b), 1u * K64));

   resource_destroy_at(res_mem);
   heap_destroy_at(heap_b);
   heap_destroy_at(heap_a);
   queue_destroy();
}

/* ---- 3. 堆的核对 ----------------------------------------------------------- */

static void
case_heap_checks(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 0, 0, 0, 0 };
   const D3D12DDI_TILE_REGION_SIZE size = { 1, FALSE, 0, 0, 0 };
   const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
   const UINT counts[1] = { 1 };
   int mark;

   prepare();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   /* 1 MiB 的堆：16 块，堆内块号 0～15。 */
   CHECK(heap_create_at(heap_a, 1024u * 1024u, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000821u) == S_OK);
   /* 只放普通纹理的堆，不能放缓冲。 */
   CHECK(heap_create_at(heap_b, 16u * K64,
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                        0x40000822u) == S_OK);
   queue_execute();

   /* 堆内块号 16 越界。 */
   {
      const UINT offsets[1] = { 16 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 0);
      CHECK(table_is(res_mem, 0, NULL, 0));
      CHECK(sink_contains("pfnUpdateTileMappings: queue"));
      CHECK(sink_contains("tile 0 is mapped to heap tile 16"));
      CHECK(sink_contains("has 16 tiles (1048576 bytes)"));
   }

   /* 堆内块号 15 收下。 */
   {
      const UINT offsets[1] = { 15 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 1);
      CHECK(table_is(res_mem, 0, heap_a, 15));
      CHECK(buffer_tile_is(res_mem, 0, heap_handle(heap_a), 15u * K64));
   }

   /* 堆的类别不放缓冲。 */
   {
      const UINT offsets[1] = { 1 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, &coord, &size, heap_b, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 0);
      CHECK(table_is(res_mem, 0, heap_a, 15));
      CHECK(sink_contains("does not have D3D12DDI_HEAP_FLAG_BUFFERS"));
   }

   /* 有映射的范围而 hHeap 为空。 */
   {
      const UINT offsets[1] = { 1 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, &coord, &size, NULL, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 0);
      CHECK(table_is(res_mem, 0, heap_a, 15));
      CHECK(sink_contains("rejected: hHeap 0000000000000000 is NULL") ||
            sink_contains("is NULL while tile 0 is mapped"));
   }

   /* 只有 SKIP 的调用：堆可以为空，没有变化，不调绑定。 */
   {
      const D3D12DDI_TILE_RANGE_FLAGS skip[1] = { D3D12DDI_TILE_RANGE_FLAG_SKIP };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, &coord, &size, NULL, 1, skip, NULL, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 0);
      CHECK(table_is(res_mem, 0, heap_a, 15));
   }

   resource_destroy_at(res_mem);
   heap_destroy_at(heap_b);
   heap_destroy_at(heap_a);
   queue_destroy();
}

/* ---- 4. 打包整体 ----------------------------------------------------------- */

static void
case_packed(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      board_reserved_texture_desc(1024u, 1024u, 11u);
   /* 子资源 4 是第一个打包级，X 是打包段内的偏移。 */
   const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 0, 0, 0, 4 };
   const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
   const UINT offsets[1] = { 0 };
   const struct d3d12_fake_backend_sparse_call *c;
   int mark;

   prepare();
   set_texture_a_layout();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64,
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                        0x40000831u) == S_OK);
   queue_execute();

   /* 只映射打包段的 3 块：拒绝，表不变。 */
   {
      const D3D12DDI_TILE_REGION_SIZE size = { 3, FALSE, 0, 0, 0 };
      const UINT counts[1] = { 3 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 0);
      for (uint32_t t = 85u; t < 92u; t++)
         CHECK(table_is(res_mem, t, NULL, 0));
      CHECK(sink_contains("packed mip tiles in a slice must be either all "
                          "mapped or all unmapped"));
      CHECK(sink_contains("7 packed tiles per slice"));
   }

   /* 映射全部 7 块：收下，一批 7 个尾内的不透明区间。 */
   {
      const D3D12DDI_TILE_REGION_SIZE size = { 7, FALSE, 0, 0, 0 };
      const UINT counts[1] = { 7 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 1);
      c = last_bind();
      CHECK(c != NULL && c->opaque_count == 7u && c->image_bind_count == 0u);
      for (uint32_t t = 85u; t < 92u; t++)
         CHECK(table_is(res_mem, t, heap_a, t - 85u));
   }

   resource_destroy_at(res_mem);
   heap_destroy_at(heap_a);
   queue_destroy();
}

/* ---- 5. 队列次序与完成点 --------------------------------------------------- */

static void
case_order(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 0, 0, 0, 0 };
   const D3D12DDI_TILE_REGION_SIZE size = { 1, FALSE, 0, 0, 0 };
   const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
   const UINT counts[1] = { 1 };
   const struct d3d12_fake_backend_sparse_call *c;
   void *backend_q;
   uint64_t point, done;
   int mark, submits;

   prepare();
   CHECK(queue_create() == S_OK);
   backend_q = d3d12_queue_backend_queue((const struct d3d12_queue *)queue_q);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000841u) == S_OK);

   /* a. 建立之后第一个进入的是本入口：先执行待做的零页绑定（同步点 0），这一批
    *    排在零页绑定的完成点之后。块 0 由 NULL 改为映射，驻留表要改，入口在页表
    *    更新之后交一次写表的提交。 */
   {
      const UINT offsets[1] = { 1 };

      mark = d3d12_fake_backend_sparse_call_count();
      submits = submit_calls();
      update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 2);
      CHECK(submit_calls() == submits + 1);
      {
         const struct d3d12_fake_backend_sparse_call *zero =
            d3d12_fake_backend_sparse_call(mark);

         c = d3d12_fake_backend_sparse_call(mark + 1);
         CHECK(zero != NULL && zero->opaque_count == 4u &&
               zero->after_value == 0u && zero->queue == backend_q);
         CHECK(c != NULL && zero != NULL && c->opaque_count == 1u &&
               c->after_value == zero->done && c->queue == backend_q);
      }
      CHECK(dev_tile.reserved_init_head == NULL);
      CHECK(table_is(res_mem, 0, heap_a, 1));
   }

   /* b. 先交一批（点 P），再改映射、不带 NO_HAZARD：块 0 仍是映射，驻留表不变，
    *    入口不提交；这一批排在 P 之后，下一批的点是完成点加一。 */
   {
      const UINT offsets[1] = { 2 };

      /* 步骤表有上限，核次序之前清掉前面建对象的记录。 */
      d3d12_fake_backend_clear_steps();
      mark = d3d12_fake_backend_step_count();
      queue_execute();
      point = last_submit_point();
      submits = submit_calls();
      update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(submit_calls() == submits);
      CHECK(step_index_from("queue:submit", mark) >= 0);
      CHECK(step_index_from("sparse:buffer_bind", mark) >
            step_index_from("queue:submit", mark));
      c = last_bind();
      CHECK(c != NULL && c->after_value == point && c->queue == backend_q &&
            c->hr == S_OK);
      done = c != NULL ? c->done : 0u;
      CHECK(done > point);
      queue_execute();
      CHECK(last_submit_point() == done + 1u);
      CHECK(table_is(res_mem, 0, heap_a, 2));
   }

   /* c. 带 NO_HAZARD：同样不提交、同样排在最后一个点之后。 */
   {
      const UINT offsets[1] = { 3 };

      point = last_submit_point();
      submits = submit_calls();
      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD);
      CHECK(binds_from(mark) == 1);
      CHECK(submit_calls() == submits);
      c = last_bind();
      CHECK(c != NULL && c->after_value == point && c->queue == backend_q);
      done = c != NULL ? c->done : 0u;
      queue_execute();
      CHECK(last_submit_point() == done + 1u);
      CHECK(table_is(res_mem, 0, heap_a, 3));
   }

   resource_destroy_at(res_mem);
   heap_destroy_at(heap_a);
   queue_destroy();
}

/* ---- 6. 失败 --------------------------------------------------------------- */

static void
case_failure(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 0, 0, 0, 0 };
   const D3D12DDI_TILE_REGION_SIZE size = { 2, FALSE, 0, 0, 0 };
   const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
   const UINT offsets[1] = { 4 };
   const UINT counts[1] = { 2 };
   const struct d3d12_fake_backend_sparse_call *c;
   int mark;

   reset_device();
   prepare();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000851u) == S_OK);
   /* 第 1 次绑定是零页的整份绑定。 */
   queue_execute();
   CHECK(binds_from(0) == 1);

   /* a. 内存不足（第 2 次）：块按调用前的目标（零页）绑回（第 3 次），只报
    *    E_OUTOFMEMORY，设备不移除，表不变。 */
   d3d12_fake_backend_fail_sparse_bind(2, E_OUTOFMEMORY);
   d3d12_fake_rt_reset_records(&rt);
   mark = d3d12_fake_backend_sparse_call_count();
   update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
          D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(binds_from(mark) == 2);
   c = d3d12_fake_backend_sparse_call(mark);
   CHECK(c != NULL && c->hr == E_OUTOFMEMORY);
   c = d3d12_fake_backend_sparse_call(mark + 1);
   CHECK(c != NULL && c->hr == S_OK && c->opaque_count == 2u);
   CHECK(!d3d12_device_is_removed(&dev_tile));
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_OUTOFMEMORY);
   CHECK(table_is(res_mem, 0, NULL, 0));
   CHECK(table_is(res_mem, 1, NULL, 0));
   CHECK(buffer_tile_is(res_mem, 0, zero_handle(res_mem), 0u));
   CHECK(buffer_tile_is(res_mem, 1, zero_handle(res_mem), 0u));
   CHECK(sink_contains("the tiles were bound back"));
   /* 表不变，堆的反向计数也不变（仍为 0）。 */
   CHECK(d3d12_heap_mapped_tiles((struct d3d12_heap *)heap_a) == 0u);
   d3d12_fake_backend_fail_sparse_bind(0, S_OK);

   /* b. 其余失败（第 4 次，E_FAIL）：表不变，置移除，报一次
    *    D3DDDIERR_DEVICEREMOVED，原因行一行。不清日志登记表：a 的"已绑回"一行
    *    已经登记，这一次导致设备移除的失败是另一种结果，仍要写出原因行。 */
   d3d12_fake_backend_fail_sparse_bind(4, E_FAIL);
   d3d12_fake_rt_reset_records(&rt);
   mark = d3d12_fake_backend_sparse_call_count();
   update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
          D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(binds_from(mark) == 1);
   CHECK(d3d12_device_is_removed(&dev_tile));
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == D3DDDIERR_DEVICEREMOVED);
   CHECK(table_is(res_mem, 0, NULL, 0));
   CHECK(table_is(res_mem, 1, NULL, 0));
   CHECK(d3d12_heap_mapped_tiles((struct d3d12_heap *)heap_a) == 0u);
   CHECK(sink_occurrences("pfnUpdateTileMappings: queue") == 2);
   CHECK(sink_occurrences("page table update of 2 tile(s) (first tile 0 to "
                          "heap") == 2);
   CHECK(sink_occurrences("tile 4) after point") == 2);
   CHECK(sink_occurrences("failed at this batch (HRESULT 0x8007000e), the "
                          "tiles were bound back") == 1);
   CHECK(sink_occurrences("failed at this batch (HRESULT 0x80004005), the "
                          "mapping table is unchanged, reporting 0x") ==
         1);
   d3d12_fake_backend_fail_sparse_bind(0, S_OK);

   /* c. 已移除的设备丢弃此后的调用，不再绑定、不再报告。 */
   mark = d3d12_fake_backend_sparse_call_count();
   update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
          D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(binds_from(mark) == 0);
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(sink_contains("is removed, the mapping change of resource"));

   resource_destroy_at(res_mem);
   heap_destroy_at(heap_a);
   queue_destroy();
   reset_device();
}

/* 绑定失败而已排出一部分（后端交回非 0 的完成点 P + 1，P 是入口时队列最后一个点）：
 *   a. 内存不足：完成点先写回队列，绑回以 P + 1 为同步点，队列的点推进到绑回的
 *      完成点；下一次提交的信号点是绑回的完成点加一；只报 E_OUTOFMEMORY。
 *   b. 其余失败（E_FAIL）：不绑回，队列的点同样推进到 P + 1，设备移除。 */
static void
case_failure_partial(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 0, 0, 0, 0 };
   const D3D12DDI_TILE_REGION_SIZE size = { 2, FALSE, 0, 0, 0 };
   const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
   const UINT offsets[1] = { 4 };
   const UINT counts[1] = { 2 };
   const struct d3d12_fake_backend_sparse_call *c;
   uint64_t p;
   uint64_t rb_done;
   char expect[96];
   int mark;

   reset_device();
   prepare();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000861u) == S_OK);
   /* 第 1 次绑定是零页的整份绑定。 */
   queue_execute();
   CHECK(binds_from(0) == 1);

   /* a. 第 2 次绑定排出 1 项后回 E_OUTOFMEMORY。 */
   p = queue_last_point();
   d3d12_fake_backend_fail_sparse_bind(2, E_OUTOFMEMORY);
   d3d12_fake_backend_fail_sparse_bind_queued(1u);
   d3d12_fake_rt_reset_records(&rt);
   mark = d3d12_fake_backend_sparse_call_count();
   update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
          D3D12DDI_TILE_MAPPING_FLAG_NONE);
   d3d12_fake_backend_fail_sparse_bind(0, S_OK);
   d3d12_fake_backend_fail_sparse_bind_queued(0u);
   CHECK(binds_from(mark) == 2);
   c = d3d12_fake_backend_sparse_call(mark);
   CHECK(c != NULL && c->hr == E_OUTOFMEMORY && c->after_value == p &&
         c->done == p + 1u);
   c = d3d12_fake_backend_sparse_call(mark + 1);
   CHECK(c != NULL && c->hr == S_OK && c->after_value == p + 1u &&
         c->done == p + 1u + c->opaque_count);
   rb_done = c != NULL ? c->done : 0u;
   CHECK(queue_last_point() == rb_done);
   CHECK(!d3d12_device_is_removed(&dev_tile));
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_OUTOFMEMORY);
   CHECK(table_is(res_mem, 0, NULL, 0));
   CHECK(table_is(res_mem, 1, NULL, 0));
   CHECK(buffer_tile_is(res_mem, 0, zero_handle(res_mem), 0u));
   CHECK(buffer_tile_is(res_mem, 1, zero_handle(res_mem), 0u));
   snprintf(expect, sizeof(expect), "completes at point %llu (0: nothing "
            "queued", (unsigned long long)(p + 1u));
   CHECK(sink_contains(expect));
   /* 下一次提交从绑回的完成点加一起。 */
   queue_execute();
   CHECK(last_submit_point() == rb_done + 1u);

   /* b. 下一次绑定排出 1 项后回 E_FAIL：不绑回，点推进，设备移除。 */
   p = queue_last_point();
   d3d12_fake_backend_fail_sparse_bind(0, E_FAIL);
   d3d12_fake_backend_fail_sparse_bind_queued(1u);
   d3d12_fake_rt_reset_records(&rt);
   mark = d3d12_fake_backend_sparse_call_count();
   update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
          D3D12DDI_TILE_MAPPING_FLAG_NONE);
   d3d12_fake_backend_fail_sparse_bind(0, S_OK);
   d3d12_fake_backend_fail_sparse_bind_queued(0u);
   CHECK(binds_from(mark) == 1);
   c = d3d12_fake_backend_sparse_call(mark);
   CHECK(c != NULL && c->hr == E_FAIL && c->after_value == p &&
         c->done == p + 1u);
   CHECK(queue_last_point() == p + 1u);
   CHECK(d3d12_device_is_removed(&dev_tile));
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == D3DDDIERR_DEVICEREMOVED);
   CHECK(table_is(res_mem, 0, NULL, 0));
   CHECK(table_is(res_mem, 1, NULL, 0));

   resource_destroy_at(res_mem);
   heap_destroy_at(heap_a);
   queue_destroy();
   reset_device();
}

/* ---- 7. 真实输入的两种形式与其它入参 --------------------------------------- */

static void
case_ddi_forms(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   int mark;

   prepare();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000861u) == S_OK);
   CHECK(committed_buffer_create() == S_OK);
   queue_execute();

   /* a. 运行时填好的值：单区域起点 0、大小为整份资源 4 块，单范围 NONE、计数 4，
    *    Flags NONE。 */
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 0, 0, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 4, FALSE, 0, 0, 0 };
      const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
      const UINT offsets[1] = { 0 };
      const UINT counts[1] = { 4 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 1);
      for (uint32_t t = 0; t < 4u; t++) {
         CHECK(table_is(res_mem, t, heap_a, t));
         CHECK(buffer_tile_is(res_mem, t, heap_handle(heap_a), t * K64));
      }
   }

   /* b. 空指针形式整份解除：起点、大小、计数都为空，单范围标志 NULL，堆为空。 */
   {
      const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NULL };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, NULL, NULL, NULL, 1, flags, NULL, NULL,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 1);
      for (uint32_t t = 0; t < 4u; t++) {
         CHECK(table_is(res_mem, t, NULL, 0));
         CHECK(buffer_tile_is(res_mem, t, zero_handle(res_mem), 0u));
      }
   }

   /* c. 空指针形式整份映射：起点、大小、范围标志与计数都为空，只给起始块号 2。 */
   {
      const UINT offsets[1] = { 2 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, NULL, NULL, heap_a, 1, NULL, offsets, NULL,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 1);
      for (uint32_t t = 0; t < 4u; t++) {
         CHECK(table_is(res_mem, t, heap_a, t + 2u));
         CHECK(buffer_tile_is(res_mem, t, heap_handle(heap_a), (t + 2u) * K64));
      }
   }

   /* d. 未知的映射标志位 0x2：写原因，不改状态。 */
   {
      const UINT offsets[1] = { 9 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, NULL, NULL, heap_a, 1, NULL, offsets, NULL,
             (D3D12DDI_TILE_MAPPING_FLAGS)0x2);
      CHECK(binds_from(mark) == 0);
      CHECK(table_is(res_mem, 0, heap_a, 2));
      CHECK(sink_contains("Flags=0x2 (contains unknown tile mapping flag bits)"));
   }

   /* e. 范围总块数与区域不等：写出不合格的是哪一项，不改状态。 */
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 0, 0, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 4, FALSE, 0, 0, 0 };
      const UINT offsets[1] = { 0 };
      const UINT counts[1] = { 3 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 1, &coord, &size, heap_a, 1, NULL, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 0);
      CHECK(sink_contains("rejected at call -1: NumRanges=3 (total range tile "
                          "count does not equal total region tile count)"));
   }

   /* f. 区域越界：写出区域下标。 */
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coords[2] = {
         { 0, 0, 0, 0 },
         { 9, 0, 0, 0 },
      };
      const UINT offsets[2] = { 0, 1 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_mem, 2, coords, NULL, heap_a, 2, NULL, offsets, NULL,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 0);
      CHECK(sink_contains("rejected at region 1:"));
   }

   /* g. 不是保留资源（提交缓冲）：写原因，不调绑定。 */
   {
      const UINT offsets[1] = { 0 };

      mark = d3d12_fake_backend_sparse_call_count();
      update(res_plain, 1, NULL, NULL, heap_a, 1, NULL, offsets, NULL,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
      CHECK(binds_from(mark) == 0);
      CHECK(sink_contains("is not a reserved resource, only reserved resources "
                          "have tile mappings"));
   }

   /* 入参行（开发板核对的那一行）仍然写出。 */
   CHECK(sink_contains("pfnUpdateTileMappings: args: queue="));

   committed_buffer_destroy();
   resource_destroy_at(res_mem);
   heap_destroy_at(heap_a);
   queue_destroy();
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
}

/* ---- 8. 视频队列 ----------------------------------------------------------- */

/* 解码队列要的视频事实经 d3d12_video_facts.h 的测试钩子注入：一台假适配器回节点
 * 元数据与一次 0xE08 读数（与 d3d12_queue_test 同一组取值）。节点名与引擎类型取
 * 内核 driver/ddi.c 的 FriendlyName 与引擎类型（开发板缺省：节点 0 Mali、
 * 1 VDPU381、2 VDPU981、3 VEPU580）；0xE08 取开发板实测的读数形状（size 104、
 * 版本 2、回填 104、视频开、在运行）；注册表开关按"键里没有这个值"回答。 */
struct video_node {
   const wchar_t *name;
   unsigned engine;
};

static const struct video_node video_nodes[] = {
   { L"Mali-G610 CSF", DXGK_ENGINE_TYPE_3D },
   { L"VDPU381", DXGK_ENGINE_TYPE_VIDEO_DECODE },
   { L"VDPU981", DXGK_ENGINE_TYPE_VIDEO_DECODE },
   { L"VEPU580", DXGK_ENGINE_TYPE_VIDEO_ENCODE },
};

#define VIDEO_NODE_COUNT \
   ((unsigned)(sizeof(video_nodes) / sizeof(video_nodes[0])))

static NTSTATUS APIENTRY
video_enum_adapters2(CONST D3DKMT_ENUMADAPTERS2 *e)
{
   D3DKMT_ENUMADAPTERS2 *m = (D3DKMT_ENUMADAPTERS2 *)e;

   if (m->pAdapters == NULL) {
      m->NumAdapters = 1;
      return (NTSTATUS)0xC0000023L;   /* STATUS_BUFFER_TOO_SMALL */
   }
   if (m->NumAdapters < 1)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   m->pAdapters[0].hAdapter = (D3DKMT_HANDLE)1;
   m->pAdapters[0].AdapterLuid.HighPart = 0;
   m->pAdapters[0].AdapterLuid.LowPart = 0x5200;
   m->pAdapters[0].NumOfSources = 1;
   m->pAdapters[0].bPrecisePresentRegionsPreferred = FALSE;
   return 0;
}

static NTSTATUS APIENTRY
video_query_adapter_info(CONST D3DKMT_QUERYADAPTERINFO *q)
{
   unsigned i;

   if (q->hAdapter != 1)
      return (NTSTATUS)STATUS_INVALID_PARAMETER;

   switch (q->Type) {
   case KMTQAITYPE_ADAPTERTYPE: {
      D3DKMT_ADAPTERTYPE *t = (D3DKMT_ADAPTERTYPE *)q->pPrivateDriverData;

      memset(t, 0, sizeof(*t));
      t->Paravirtualized = 1;
      t->RenderSupported = 1;
      return 0;
   }
   case KMTQAITYPE_UMDRIVERPRIVATE: {
      unsigned char *buf = (unsigned char *)q->pPrivateDriverData;
      RKG_QAI_PRIV_HDR h;

      memset(&h, 0, sizeof(h));
      h.Magic = RKG_QAI_PRIV_MAGIC;
      h.Version = (uint16_t)RKG_QAI_PRIV_VERSION;
      h.Type = (uint16_t)RKG_QAI_VERSION;
      h.PayloadSize = 152;
      memcpy(buf, &h, sizeof(h));
      return 0;
   }
   case KMTQAITYPE_NODEMETADATA: {
      D3DKMT_NODEMETADATA *md = (D3DKMT_NODEMETADATA *)q->pPrivateDriverData;
      unsigned ordinal = md->NodeOrdinalAndAdapterIndex & 0xFFFFu;

      if (ordinal >= VIDEO_NODE_COUNT)
         return (NTSTATUS)STATUS_INVALID_PARAMETER;
      md->NodeData.EngineType = (DXGK_ENGINE_TYPE)video_nodes[ordinal].engine;
      for (i = 0; video_nodes[ordinal].name[i] != 0 &&
                  i + 1 < DXGK_MAX_METADATA_NAME_LENGTH;
           i++)
         md->NodeData.FriendlyName[i] = (WCHAR)video_nodes[ordinal].name[i];
      md->NodeData.FriendlyName[i] = 0;
      return 0;
   }
   case KMTQAITYPE_QUERYREGISTRY:
      return (NTSTATUS)0xC0000034L;   /* STATUS_OBJECT_NAME_NOT_FOUND */
   default:
      return (NTSTATUS)STATUS_INVALID_PARAMETER;
   }
}

static NTSTATUS APIENTRY
video_escape(CONST D3DKMT_ESCAPE *esc)
{
   rkgpu_esc_hdr *hdr;
   rkgpu_video_state *state;

   if (esc->hAdapter != 1 || esc->Type != D3DKMT_ESCAPE_DRIVERPRIVATE ||
       esc->hDevice != 0 || esc->hContext != 0 ||
       esc->PrivateDriverDataSize != VCORE_C_E08_BUF_WORDS * sizeof(uint64_t))
      return (NTSTATUS)STATUS_INVALID_PARAMETER;

   hdr = (rkgpu_esc_hdr *)esc->pPrivateDriverData;
   state = (rkgpu_video_state *)((unsigned char *)esc->pPrivateDriverData +
                                RKGPU_ESC_ARGS_OFFSET);
   state->Size = 104;
   state->Version = 2;
   state->Nodes = VIDEO_NODE_COUNT - 1u;
   state->VideoEnable = 1;
   state->Running = 1;
   hdr->args_size = 104;
   hdr->status = 0;
   return 0;
}

static NTSTATUS APIENTRY
video_close_adapter(CONST D3DKMT_CLOSEADAPTER *c)
{
   (void)c;
   return 0;
}

/* 假 gdi32 的函数表：钩子只存指针，这张表要一直有效，因此是静态的。 */
static struct d3d12_video_facts_kmt video_kmt;
static uint64_t queue_video[64];

static void
case_video_queue(void)
{
   static const struct d3d12_policy_input accept_input = {
      "d3d12tilemaptest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
      NULL, NULL, NULL, NULL,
   };
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 qargs;
   D3D12DDIARG_OPENADAPTER open_args;
   D3D12DDI_HCOMMANDQUEUE hVideo;
   D3D12DDI_HRTCOMMANDQUEUE hRTVideo;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HHEAP hHeap;
   const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 0, 0, 0, 0 };
   const D3D12DDI_TILE_REGION_SIZE size = { 2, FALSE, 0, 0, 0 };
   const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
   const UINT offsets[1] = { 4 };
   const UINT counts[1] = { 2 };
   int mark;

   prepare();
   video_kmt.enum_adapters2 = (void *)video_enum_adapters2;
   video_kmt.query_adapter_info = (void *)video_query_adapter_info;
   video_kmt.escape = (void *)video_escape;
   video_kmt.close_adapter = (void *)video_close_adapter;
   d3d12_video_facts_set_test_kmt(&video_kmt);
   /* 空串按"实验开关未设"处理，这台电脑恰好设了它时单测也能隔离。 */
   d3d12_video_facts_set_test_video_caps_env("");
   /* 放行门按本进程名判定会拒绝开适配器（名单里没有本测试程序），装一份放行的
    * 输入。 */
   d3d12_policy_set_test_input(&accept_input);
   memset(&open_args, 0, sizeof(open_args));
   CHECK(SUCCEEDED(d3d12_fake_rt_open(&rt, &open_args)));
   dev_tile.adapter = open_args.hAdapter.pDrvPrivate;

   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000871u) == S_OK);
   queue_execute();

   memset(queue_video, 0, sizeof(queue_video));
   memset(&qargs, 0, sizeof(qargs));
   qargs.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE;
   memset(&hVideo, 0, sizeof(hVideo));
   hVideo.pDrvPrivate = queue_video;
   memset(&hRTVideo, 0, sizeof(hRTVideo));
   hRTVideo.handle = (void *)(uintptr_t)0x5252u;
   CHECK(core_table.pfnCreateCommandQueue(make_device(), &qargs, hVideo,
                                          hRTVideo) == S_OK);
   CHECK(d3d12_queue_video_group((struct d3d12_queue *)queue_video) != NULL);

   /* 映到堆块 4、5：入口拒绝，不调绑定、表不变、不经 pfnSetErrorCb 报告。 */
   d3d12_fake_rt_reset_records(&rt);
   mark = d3d12_fake_backend_sparse_call_count();
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = res_mem;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_a;
   queue_table.pfnUpdateTileMappings(hVideo, hResource, 1, &coord, &size, hHeap,
                                     1, flags, offsets, counts,
                                     D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(binds_from(mark) == 0);
   CHECK(table_is(res_mem, 0, NULL, 0));
   CHECK(table_is(res_mem, 1, NULL, 0));
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(!d3d12_device_is_removed(&dev_tile));
   CHECK(sink_occurrences("mapping change rejected: the queue has a video "
                          "context group, its last point is a segment number "
                          "and cannot order a page table update") == 1);

   core_table.pfnDestroyCommandQueue(make_device(), hVideo);
   resource_destroy_at(res_mem);
   heap_destroy_at(heap_a);
   queue_destroy();
   dev_tile.adapter = NULL;
   d3d12_policy_set_test_input(NULL);
   d3d12_video_facts_set_test_kmt(NULL);
   d3d12_video_facts_set_test_video_caps_env(NULL);
}

/* ---- 9. CopyTileMappings ------------------------------------------------- */

static uint64_t res_b[96];
static uint64_t res_c[96];

/* 一次 pfnCopyTileMappings（队列 Q）。 */
static void
copy_mappings(uint64_t *dst, const D3D12DDI_TILED_RESOURCE_COORDINATE *dst_coord,
              uint64_t *src, const D3D12DDI_TILED_RESOURCE_COORDINATE *src_coord,
              const D3D12DDI_TILE_REGION_SIZE *size,
              D3D12DDI_TILE_MAPPING_FLAGS flags)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRESOURCE hDst;
   D3D12DDI_HRESOURCE hSrc;

   memset(&hQueue, 0, sizeof(hQueue));
   memset(&hDst, 0, sizeof(hDst));
   memset(&hSrc, 0, sizeof(hSrc));
   hQueue.pDrvPrivate = queue_q;
   hDst.pDrvPrivate = dst;
   hSrc.pDrvPrivate = src;
   queue_table.pfnCopyTileMappings(hQueue, hDst, dst_coord, hSrc, src_coord,
                                   size, flags);
}

static uint64_t
heap_tiles_of(uint64_t *heap)
{
   return d3d12_heap_mapped_tiles((struct d3d12_heap *)heap);
}

/* 内存对象 memory 被 memory:free 放过几次。 */
static int
memory_free_count(uint64_t memory)
{
   int n = 0;

   for (int i = 0; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *c =
         d3d12_fake_backend_memory_call(i);

      if (c != NULL && strcmp(c->name, "memory:free") == 0 &&
          (uint64_t)(uintptr_t)c->memory == memory)
         n++;
   }
   return n;
}

static UINT
live_allocations(void)
{
   struct d3d12_device_live_counts live;

   d3d12_device_live_objects(&dev_tile, &live);
   return live.allocations;
}

/* 盒区域 (x, y) 起 w×h（mip 0）。 */
static D3D12DDI_TILE_REGION_SIZE
box_size(UINT w, UINT h)
{
   D3D12DDI_TILE_REGION_SIZE size = { w * h, TRUE, w, (UINT16)h, 1 };

   return size;
}

static void
case_copy_same_resource(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      board_reserved_texture_desc(512u, 512u, 3u);
   const D3D12DDI_TILED_RESOURCE_COORDINATE coord1 = { 1, 1, 0, 0 };
   const D3D12DDI_TILED_RESOURCE_COORDINATE coord2 = { 2, 2, 0, 0 };
   const D3D12DDI_TILE_REGION_SIZE size = box_size(2, 2);
   const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
   const UINT offsets[1] = { 10 };
   const UINT counts[1] = { 4 };
   /* 用例 1 之后把盒 (1,1) 2×2 拷到同一资源的 (2,2)：目的块 10、11、14、15 依次取
    * 源块 5、6、9、10 拷贝前的映射（堆块 10、11、12、13）；块 10 既是源又是目的，
    * 先读后写，目的块 10 得到的是源块 5 的堆块 10。 */
   static const int expect[21] = {
      -1, -1, -1, -1, -1, 10, 11, -1, -1, 12, 10, 11, -1, -1, 12, 13,
      -1, -1, -1, -1, -1,
   };
   const struct d3d12_fake_backend_sparse_call *c;
   int mark;

   prepare();
   set_512x512_layout();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 64u * K64,
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                        0x40000901u) == S_OK);
   queue_execute();
   update(res_mem, 1, &coord1, &size, heap_a, 1, flags, offsets, counts,
          D3D12DDI_TILE_MAPPING_FLAG_NONE);
   check_texture_table(res_mem, heap_a, expect_case1);
   CHECK(heap_tiles_of(heap_a) == 4u);

   /* Flags 取"无"（D3D12DDI_TILE_MAPPING_FLAG_NONE）：限制：开发板尚无这个入口的
    * 入参，按头文件的"无"取值输入。 */
   mark = d3d12_fake_backend_sparse_call_count();
   copy_mappings(res_mem, &coord2, res_mem, &coord1, &size,
                 D3D12DDI_TILE_MAPPING_FLAG_NONE);
   /* 变化的块 10、11、14、15 一批：块 10 由堆块 13 改为 10，其余三块由 NULL 改为
    * 堆块。 */
   CHECK(binds_from(mark) == 1);
   c = last_bind();
   CHECK(c != NULL && c->image_bind_count == 4u && c->hr == S_OK);
   check_texture_table(res_mem, heap_a, expect);
   CHECK(heap_tiles_of(heap_a) == 7u);
   CHECK(sink_contains("pfnCopyTileMappings: args: queue="));

   /* 同一拷贝再来一次：块 10 现在是堆块 10，盒 (1,1) 读到 10、11、12、10，写到
    * 块 10、11、14、15，只有块 15 变化（13 → 10）。 */
   mark = d3d12_fake_backend_sparse_call_count();
   copy_mappings(res_mem, &coord2, res_mem, &coord1, &size,
                 D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD);
   CHECK(binds_from(mark) == 1);
   c = last_bind();
   CHECK(c != NULL && c->image_bind_count == 1u);
   CHECK(table_is(res_mem, 15, heap_a, 10));
   CHECK(texture_tile_is(res_mem, 15, heap_handle(heap_a), 10u * K64));
   CHECK(heap_tiles_of(heap_a) == 7u);

   resource_destroy_at(res_mem);
   CHECK(heap_tiles_of(heap_a) == 0u);
   heap_destroy_at(heap_a);
   queue_destroy();
   CHECK(!sink_contains("the reverse count was out of step"));
}

static void
case_copy_cross_resource(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const D3D12DDI_TILED_RESOURCE_COORDINATE coord0 = { 0, 0, 0, 0 };
   const D3D12DDI_TILED_RESOURCE_COORDINATE coord1 = { 1, 0, 0, 0 };
   const D3D12DDI_TILE_REGION_SIZE size3 = { 3, FALSE, 0, 0, 0 };
   const D3D12DDI_TILE_REGION_SIZE size2 = { 2, FALSE, 0, 0, 0 };
   const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
   const UINT offsets[1] = { 5 };
   const UINT counts[1] = { 3 };
   D3D12DDIARG_CREATERESOURCE_0109 tex =
      board_reserved_texture_desc(512u, 512u, 3u);
   int mark;

   prepare();
   set_512x512_layout();
   CHECK(queue_create() == S_OK);
   /* 源 A、目的 B 是开发板实测入参的保留缓冲（4 块），C 是全 NULL 的保留缓冲。 */
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(reserved_create_at(res_b, &desc) == S_OK);
   CHECK(reserved_create_at(res_c, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000911u) == S_OK);
   queue_execute();
   update(res_mem, 1, &coord0, &size3, heap_a, 1, flags, offsets, counts,
          D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(heap_tiles_of(heap_a) == 3u);

   /* A 的块 0～2 拷到 B 的块 1～3：B 的表与页表指向堆块 5、6、7，A 不变。 */
   copy_mappings(res_b, &coord1, res_mem, &coord0, &size3,
                 D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(table_is(res_b, 0, NULL, 0));
   CHECK(table_is(res_b, 1, heap_a, 5));
   CHECK(table_is(res_b, 2, heap_a, 6));
   CHECK(table_is(res_b, 3, heap_a, 7));
   CHECK(buffer_tile_is(res_b, 1, heap_handle(heap_a), 5u * K64));
   CHECK(buffer_tile_is(res_b, 3, heap_handle(heap_a), 7u * K64));
   CHECK(table_is(res_mem, 0, heap_a, 5));
   CHECK(table_is(res_mem, 2, heap_a, 7));
   CHECK(heap_tiles_of(heap_a) == 6u);

   /* 源 C 全为 NULL：B 的块 2、3 被清成 NULL，页表绑回 B 的零页。 */
   copy_mappings(res_b, &(D3D12DDI_TILED_RESOURCE_COORDINATE){ 2, 0, 0, 0 },
                 res_c, &coord0, &size2, D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(table_is(res_b, 1, heap_a, 5));
   CHECK(table_is(res_b, 2, NULL, 0));
   CHECK(table_is(res_b, 3, NULL, 0));
   CHECK(buffer_tile_is(res_b, 2, zero_handle(res_b), 0u));
   CHECK(buffer_tile_is(res_b, 3, zero_handle(res_b), 0u));
   CHECK(heap_tiles_of(heap_a) == 4u);

   /* 拒绝：区域越过源资源（4 块只有 0～3）、三个指针为空、源不是保留资源、未知
    * 标志位、目的纹理不能放进只放缓冲的堆。各写一行原因，表不变、不调绑定。 */
   mark = d3d12_fake_backend_sparse_call_count();
   copy_mappings(res_b, &coord0, res_mem, &(D3D12DDI_TILED_RESOURCE_COORDINATE){
                    2, 0, 0, 0 }, &size3, D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(sink_contains("rejected: src region NumTiles=3 (linear tile region "
                       "exceeds total tiles in resource)"));
   copy_mappings(res_b, NULL, res_mem, &coord0, &size2,
                 D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(sink_contains("rejected: pDstRegionStartCoord is NULL"));
   copy_mappings(res_b, &coord0, res_mem, NULL, &size2,
                 D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(sink_contains("rejected: pSrcRegionStartCoord is NULL"));
   copy_mappings(res_b, &coord0, res_mem, &coord0, NULL,
                 D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(sink_contains("rejected: pRegionSize is NULL"));
   copy_mappings(res_b, &coord0, NULL, &coord0, &size2,
                 D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(sink_contains("rejected: hSrcResource ") &&
         sink_contains("is NULL, only reserved resources have tile mappings"));
   copy_mappings(res_b, &coord0, res_mem, &coord0, &size2,
                 (D3D12DDI_TILE_MAPPING_FLAGS)0x8u);
   CHECK(binds_from(mark) == 0);
   CHECK(table_is(res_b, 0, NULL, 0));
   CHECK(table_is(res_b, 1, heap_a, 5));
   CHECK(heap_tiles_of(heap_a) == 4u);

   /* 目的是二维纹理、源映射在只放缓冲的堆上：堆的类别不允许目的资源。 */
   resource_destroy_at(res_c);
   CHECK(reserved_create_at(res_c, &tex) == S_OK);
   queue_execute();
   mark = d3d12_fake_backend_sparse_call_count();
   copy_mappings(res_c, &coord0, res_mem, &coord0, &size2,
                 D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(binds_from(mark) == 0);
   CHECK(table_is(res_c, 0, NULL, 0));
   CHECK(sink_contains("pfnCopyTileMappings: queue ") &&
         sink_contains("rejected: heap "));

   resource_destroy_at(res_c);
   resource_destroy_at(res_b);
   CHECK(heap_tiles_of(heap_a) == 3u);
   resource_destroy_at(res_mem);
   CHECK(heap_tiles_of(heap_a) == 0u);
   heap_destroy_at(heap_a);
   queue_destroy();
   CHECK(!sink_contains("the reverse count was out of step"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* ---- 10. 堆与映射的生命周期 -------------------------------------------- */

/* 资源 R（开发板实测的保留缓冲，4 块）的 4 块全映到堆 H 的块 2～5。 */
static void
map_four_tiles(uint64_t *res, uint64_t *heap)
{
   const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 0, 0, 0, 0 };
   const D3D12DDI_TILE_REGION_SIZE size = { 4, FALSE, 0, 0, 0 };
   const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
   const UINT offsets[1] = { 2 };
   const UINT counts[1] = { 4 };

   update(res, 1, &coord, &size, heap, 1, flags, offsets, counts,
          D3D12DDI_TILE_MAPPING_FLAG_NONE);
}

/* 堆先销毁、设备上有 3D、计算或复制队列：假后端先收到 4 块绑回零页（同步点是队列
 * 当时最后一个点），不查完成点（绑回只排队），再放 H 的内存；完成点写回队列；H 的
 * 计数归 0、R 的表全为 NULL；之后销毁 R 不再对 H 减计数（不出现记账不一致的原因
 * 行）。 */
static void
case_heap_destroy_with_queue(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const struct d3d12_fake_backend_sparse_call *c;
   uint64_t h_memory;
   uint64_t before_point;
   UINT base;
   int bind_step, free_step;

   prepare();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   base = live_allocations();
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000921u) == S_OK);
   queue_execute();
   map_four_tiles(res_mem, heap_a);
   CHECK(heap_tiles_of(heap_a) == 4u);
   h_memory = heap_handle(heap_a);

   d3d12_fake_backend_clear_steps();
   before_point = queue_last_point();
   heap_destroy_at(heap_a);
   bind_step = step_index_from("sparse:buffer_bind", 0);
   free_step = step_index_from("memory:free", 0);
   CHECK(bind_step >= 0 && free_step > bind_step);
   CHECK(step_index_from("sparse:buffer_bind", bind_step + 1) < 0);
   c = last_bind();
   CHECK(c != NULL && c->opaque_count == 4u && c->hr == S_OK &&
         c->queue != NULL && c->after_value == before_point &&
         c->done == before_point + 4u);
   /* 绑回之后在同一队列上交驻留表的小拷贝，队列的点再往后走；拷贝选命令缓冲时
    * 按 0 超时查一次旧缓冲的点（不是等待），所以这里只核完成点已写回。等待不在
    * 入口里由 case_heap_destroy_no_wait 核。 */
   CHECK(queue_last_point() >= before_point + 4u);
   CHECK(memory_free_count(h_memory) == 1);
   for (uint32_t t = 0; t < 4u; t++) {
      CHECK(table_is(res_mem, t, NULL, 0));
      CHECK(buffer_tile_is(res_mem, t, zero_handle(res_mem), 0u));
   }
   CHECK(live_allocations() == base);
   CHECK(sink_contains("rebound on queue ") &&
         sink_contains("the tiles of 1 resource(s) are bound to their zero "
                       "pages after point"));
   CHECK(sink_contains("destroyed while 4 tile(s) of 1 reserved resource(s) "
                       "still map to it"));

   resource_destroy_at(res_mem);
   queue_destroy();
   CHECK(!sink_contains("the reverse count was out of step"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* 堆先销毁、设备上没有 3D、计算或复制队列：不调绑定；H 的内存在拆堆入口当场放掉，
 * 分配计数回到建 H 之前；R 的表全为 NULL、R 挂在待做链表上。之后建一条队列提交
 * 一次，提交入口按映射表整份重绑（4 块都绑零页），内存不再放第二次。 */
static void
case_heap_destroy_without_queue(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const struct d3d12_fake_backend_sparse_call *c;
   uint64_t h_memory;
   UINT base;
   int mark;

   prepare();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   base = live_allocations();
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000931u) == S_OK);
   queue_execute();
   map_four_tiles(res_mem, heap_a);
   h_memory = heap_handle(heap_a);
   queue_destroy();
   CHECK(dev_tile.reserved_init_head == NULL);

   mark = d3d12_fake_backend_sparse_call_count();
   heap_destroy_at(heap_a);
   CHECK(binds_from(mark) == 0);
   CHECK(memory_free_count(h_memory) == 1);
   CHECK(live_allocations() == base);
   CHECK(heap_tiles_of(heap_a) == 0u);
   for (uint32_t t = 0; t < 4u; t++)
      CHECK(table_is(res_mem, t, NULL, 0));
   CHECK(dev_tile.reserved_init_head != NULL);
   CHECK(sink_contains("no 3D, compute or copy queue, rebinding 1 resource(s) "
                       "by their mapping tables at the next queue entry; 0 "
                       "resource(s) bound back on the borrowed queue, 0 "
                       "resource(s) skipped because they are being destroyed; "
                       "the heap memory is released now"));

   /* 新建队列、提交一次：整份重绑（一批 4 个不透明区间，全到零页）。 */
   CHECK(queue_create() == S_OK);
   mark = d3d12_fake_backend_sparse_call_count();
   queue_execute();
   CHECK(binds_from(mark) == 1);
   c = last_bind();
   CHECK(c != NULL && c->opaque_count == 4u && c->hr == S_OK &&
         c->after_value == 0u);
   for (uint32_t t = 0; t < 4u; t++)
      CHECK(buffer_tile_is(res_mem, t, zero_handle(res_mem), 0u));
   CHECK(dev_tile.reserved_init_head == NULL);
   CHECK(memory_free_count(h_memory) == 1);
   CHECK(live_allocations() == base);
   CHECK(sink_contains("rebound by their mapping tables because a heap they "
                       "mapped was destroyed"));

   /* 再提交一次不再重绑。 */
   mark = d3d12_fake_backend_sparse_call_count();
   queue_execute();
   CHECK(binds_from(mark) == 0);

   resource_destroy_at(res_mem);
   queue_destroy();
   CHECK(!sink_contains("the reverse count was out of step"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* 有队列、但在借到的队列上绑回失败：改为与没有队列时相同的处理——内存当场放掉、
 * 分配计数配平、R 挂上待做链表、设备不移除；之后提交一次时按映射表整份重绑。 */
static void
case_heap_destroy_bind_back_failed(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const struct d3d12_fake_backend_sparse_call *c;
   uint64_t h_memory;
   UINT base;
   int mark;

   prepare();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   base = live_allocations();
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000971u) == S_OK);
   queue_execute();
   map_four_tiles(res_mem, heap_a);
   h_memory = heap_handle(heap_a);

   /* 拆堆期间每次绑定都返回 E_FAIL。 */
   d3d12_fake_backend_fail_sparse_bind(0, E_FAIL);
   mark = d3d12_fake_backend_sparse_call_count();
   heap_destroy_at(heap_a);
   d3d12_fake_backend_fail_sparse_bind(0, S_OK);
   CHECK(binds_from(mark) == 1);
   c = last_bind();
   CHECK(c != NULL && c->hr == E_FAIL);
   CHECK(memory_free_count(h_memory) == 1);
   CHECK(live_allocations() == base);
   CHECK(heap_tiles_of(heap_a) == 0u);
   for (uint32_t t = 0; t < 4u; t++)
      CHECK(table_is(res_mem, t, NULL, 0));
   CHECK(dev_tile.reserved_init_head != NULL);
   CHECK(!d3d12_device_is_removed(&dev_tile));
   CHECK(sink_contains("binding the tiles back on the borrowed queue failed, "
                       "rebinding 1 resource(s) by their mapping tables at "
                       "the next queue entry"));

   mark = d3d12_fake_backend_sparse_call_count();
   queue_execute();
   CHECK(binds_from(mark) == 1);
   c = last_bind();
   CHECK(c != NULL && c->opaque_count == 4u && c->hr == S_OK);
   for (uint32_t t = 0; t < 4u; t++)
      CHECK(buffer_tile_is(res_mem, t, zero_handle(res_mem), 0u));
   CHECK(dev_tile.reserved_init_head == NULL);
   CHECK(memory_free_count(h_memory) == 1);

   resource_destroy_at(res_mem);
   queue_destroy();
   CHECK(!sink_contains("the reverse count was out of step"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* 没有队列时堆先销毁（内存当场放掉）之后、重绑之前资源先被销毁：资源摘下待做
 * 链表、拆稀疏对象，不再对 H 减计数；分配计数回到建资源之前；此后建队列提交不再
 * 有重绑、内存不重复放。 */
static void
case_heap_destroy_then_resource(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   uint64_t h_memory;
   UINT base;
   int mark;

   prepare();
   CHECK(queue_create() == S_OK);
   base = live_allocations();
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000941u) == S_OK);
   queue_execute();
   map_four_tiles(res_mem, heap_a);
   h_memory = heap_handle(heap_a);
   queue_destroy();
   heap_destroy_at(heap_a);
   CHECK(memory_free_count(h_memory) == 1);
   CHECK(dev_tile.reserved_init_head != NULL);

   resource_destroy_at(res_mem);
   CHECK(dev_tile.reserved_init_head == NULL);
   CHECK(memory_free_count(h_memory) == 1);
   /* 零页的内嵌堆与 H 都放掉：回到建资源之前。 */
   CHECK(live_allocations() == base);

   CHECK(queue_create() == S_OK);
   mark = d3d12_fake_backend_sparse_call_count();
   queue_execute();
   CHECK(binds_from(mark) == 0);
   CHECK(memory_free_count(h_memory) == 1);
   queue_destroy();
   CHECK(!sink_contains("the reverse count was out of step"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* 两个资源映到同一个堆、交替销毁：计数随映射与销毁加减，最后为 0；堆仍然拆、
 * 不绑定。 */
static void
case_two_resources_one_heap(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
   int mark;

   prepare();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(reserved_create_at(res_b, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000951u) == S_OK);
   queue_execute();
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 0, 0, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 2, FALSE, 0, 0, 0 };
      const UINT offsets[1] = { 0 };
      const UINT counts[1] = { 2 };

      update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
   }
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 1, 0, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 3, FALSE, 0, 0, 0 };
      const UINT offsets[1] = { 4 };
      const UINT counts[1] = { 3 };

      update(res_b, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
   }
   CHECK(heap_tiles_of(heap_a) == 5u);

   /* R1 的块 1 改为 NULL：减一块。 */
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 1, 0, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 1, FALSE, 0, 0, 0 };
      const D3D12DDI_TILE_RANGE_FLAGS nflags[1] = {
         D3D12DDI_TILE_RANGE_FLAG_NULL,
      };
      const UINT offsets[1] = { 0 };
      const UINT counts[1] = { 1 };

      update(res_mem, 1, &coord, &size, NULL, 1, nflags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
   }
   CHECK(heap_tiles_of(heap_a) == 4u);

   resource_destroy_at(res_mem);
   CHECK(heap_tiles_of(heap_a) == 3u);
   /* R2 的块 0 再映一块：四块。 */
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 0, 0, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 1, FALSE, 0, 0, 0 };
      const UINT offsets[1] = { 9 };
      const UINT counts[1] = { 1 };

      update(res_b, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
   }
   CHECK(heap_tiles_of(heap_a) == 4u);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   queue_execute();
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 3, 0, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 1, FALSE, 0, 0, 0 };
      const UINT offsets[1] = { 15 };
      const UINT counts[1] = { 1 };

      update(res_mem, 1, &coord, &size, heap_a, 1, flags, offsets, counts,
             D3D12DDI_TILE_MAPPING_FLAG_NONE);
   }
   CHECK(heap_tiles_of(heap_a) == 5u);
   resource_destroy_at(res_b);
   CHECK(heap_tiles_of(heap_a) == 1u);
   resource_destroy_at(res_mem);
   CHECK(heap_tiles_of(heap_a) == 0u);

   mark = d3d12_fake_backend_sparse_call_count();
   heap_destroy_at(heap_a);
   CHECK(binds_from(mark) == 0);
   CHECK(!sink_contains("destroyed while"));
   queue_destroy();
   CHECK(!sink_contains("the reverse count was out of step"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* 有队列、绑回成功，但队列的完成点一直到不了（假后端只认点 0 已完成，模拟队列上
 * 排着等"以后由 CPU 发信号的栅栏"的 GPU 等待），之后查询一律失败：拆堆不等完成点
 * ——CPU 等待会逐毫秒查到上限 10000 次，这里查询次数只多出驻留表拷贝选命令缓冲时
 * 对每张在用的驱动命令缓冲按 0 超时查的一次——内存在拆堆入口放且只放一次、分配计数回到建堆之前、设备不
 * 移除，不出现等待超时或查询失败的原因行。第二个堆在查询回 E_FAIL 时拆，结果相同。
 * 销毁资源之前恢复成"都已完成"：销毁仍等最后一次绑定点（应用必须先让 GPU 用完
 * 资源）。 */
static void
case_heap_destroy_no_wait(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const struct d3d12_fake_backend_sparse_call *c;
   uint64_t a_memory, b_memory;
   UINT base;
   int point_calls;

   prepare();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(reserved_create_at(res_b, &desc) == S_OK);
   base = live_allocations();
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000981u) == S_OK);
   CHECK(heap_create_at(heap_b, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000991u) == S_OK);
   queue_execute();
   map_four_tiles(res_mem, heap_a);
   map_four_tiles(res_b, heap_b);
   a_memory = heap_handle(heap_a);
   b_memory = heap_handle(heap_b);
   CHECK(!d3d12_device_is_removed(&dev_tile));

   d3d12_fake_backend_set_completed_point(0u);
   point_calls = d3d12_fake_backend_queue_point_done_calls();
   heap_destroy_at(heap_a);
   c = last_bind();
   CHECK(c != NULL && c->opaque_count == 4u && c->hr == S_OK);
   /* 驻留表拷贝对每张在用的驱动命令缓冲按 0 超时查一次：此时 1 张。 */
   CHECK(d3d12_fake_backend_queue_point_done_calls() == point_calls + 1);
   CHECK(memory_free_count(a_memory) == 1);
   CHECK(heap_tiles_of(heap_a) == 0u);
   CHECK(!d3d12_device_is_removed(&dev_tile));

   d3d12_fake_backend_set_queue_point_done_hr(E_FAIL);
   point_calls = d3d12_fake_backend_queue_point_done_calls();
   heap_destroy_at(heap_b);
   c = last_bind();
   CHECK(c != NULL && c->opaque_count == 4u && c->hr == S_OK);
   /* 上一张的点没有完成，又多了 1 张：2 张各查一次。 */
   CHECK(d3d12_fake_backend_queue_point_done_calls() == point_calls + 2);
   CHECK(memory_free_count(b_memory) == 1);
   CHECK(memory_free_count(a_memory) == 1);
   CHECK(live_allocations() == base);
   CHECK(!d3d12_device_is_removed(&dev_tile));
   CHECK(!sink_contains("heap rebind wait"));
   CHECK(!sink_contains("page tables may still point to this memory"));
   d3d12_fake_backend_set_queue_point_done_hr(S_OK);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);

   resource_destroy_at(res_b);
   resource_destroy_at(res_mem);
   queue_destroy();
   CHECK(memory_free_count(a_memory) == 1);
   CHECK(memory_free_count(b_memory) == 1);
   CHECK(!sink_contains("the reverse count was out of step"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* 借到的队列上绑回失败而已排出一部分（后端交回非 0 的完成点）：完成点写回队列，
 * 资源挂上待做链表、设备不移除；之后提交一次时的整份重绑以这个完成点为同步点，
 * 提交的信号点是重绑的完成点加一。 */
static void
case_heap_destroy_bind_back_partial(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const struct d3d12_fake_backend_sparse_call *c;
   uint64_t h_memory;
   uint64_t before_point;
   int mark, submit_mark;

   prepare();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x400009c1u) == S_OK);
   queue_execute();
   map_four_tiles(res_mem, heap_a);
   h_memory = heap_handle(heap_a);
   before_point = queue_last_point();

   /* 4 块中排出 2 块后回 E_FAIL：完成点 before_point + 2。 */
   d3d12_fake_backend_fail_sparse_bind(0, E_FAIL);
   d3d12_fake_backend_fail_sparse_bind_queued(2u);
   mark = d3d12_fake_backend_sparse_call_count();
   heap_destroy_at(heap_a);
   d3d12_fake_backend_fail_sparse_bind(0, S_OK);
   d3d12_fake_backend_fail_sparse_bind_queued(0u);
   CHECK(binds_from(mark) == 1);
   c = last_bind();
   CHECK(c != NULL && c->hr == E_FAIL && c->after_value == before_point &&
         c->done == before_point + 2u);
   CHECK(queue_last_point() == before_point + 2u);
   CHECK(memory_free_count(h_memory) == 1);
   CHECK(dev_tile.reserved_init_head != NULL);
   CHECK(!d3d12_device_is_removed(&dev_tile));
   {
      char expect[96];

      snprintf(expect, sizeof(expect), "completes at point %llu, 0: nothing "
               "queued", (unsigned long long)(before_point + 2u));
      CHECK(sink_contains(expect));
   }

   mark = d3d12_fake_backend_sparse_call_count();
   submit_mark = d3d12_fake_backend_queue_call_count();
   queue_execute();
   CHECK(binds_from(mark) == 1);
   c = last_bind();
   CHECK(c != NULL && c->opaque_count == 4u && c->hr == S_OK &&
         c->after_value == before_point + 2u);
   /* 重绑之后的第一次提交（驻留表的小拷贝或这一批）从重绑的完成点加一起。 */
   CHECK(c != NULL && first_submit_point_from(submit_mark) == c->done + 1u);
   CHECK(dev_tile.reserved_init_head == NULL);

   resource_destroy_at(res_mem);
   queue_destroy();
   CHECK(!sink_contains("the reverse count was out of step"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* 没有队列时堆先销毁（内存当场放、资源挂上待做链表），资源不销毁、直接拆设备：
 * 拆设备只把资源从链表上摘下（资源应在设备之前销毁，拆设备不代为销毁），H 的
 * 内存不再放第二次；收尾行报告的未释放分配数恰好是这个资源自己的分配数（零页的
 * 内嵌堆），即 H 的分配已配平。之后重建设备供后续用例使用。 */
static void
case_heap_destroy_then_device(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   char expect[128];
   uint64_t h_memory;
   UINT before_res, res_allocs;

   prepare();
   CHECK(queue_create() == S_OK);
   before_res = live_allocations();
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   res_allocs = live_allocations() - before_res;
   CHECK(res_allocs != 0u);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x400009a1u) == S_OK);
   queue_execute();
   map_four_tiles(res_mem, heap_a);
   h_memory = heap_handle(heap_a);
   queue_destroy();
   heap_destroy_at(heap_a);
   CHECK(memory_free_count(h_memory) == 1);
   CHECK(live_allocations() == before_res + res_allocs);
   CHECK(dev_tile.reserved_init_head != NULL);

   sink_reset();
   destroy_device();
   CHECK(memory_free_count(h_memory) == 1);
   CHECK(sink_contains("1 reserved resource(s) still alive, 1 of them were "
                       "still waiting for their zero-page binding"));
   snprintf(expect, sizeof(expect),
            "unreleased after teardown: allocations=%u, contexts=0, "
            "sync objects=0", (unsigned)res_allocs);
   CHECK(sink_contains(expect));
   CHECK(d3d12_device_live_count() == 0);
   create_device();
   setup_table();
}

/* 反向计数的两种不一致直接调 d3d12_heap_tiles_remove（持 reserved_lock 独占）：
 * 表里没有该资源时不减、写"has no record"一行；块数不够减时按实际减、写"records
 * 4 for it; 4 removed"一行。两行各自去重，同一用例里都写出。 */
static void
case_count_mismatch(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   struct d3d12_heap *heap = (struct d3d12_heap *)heap_a;

   prepare();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_mem, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x400009b1u) == S_OK);
   queue_execute();
   map_four_tiles(res_mem, heap_a);
   CHECK(heap_tiles_of(heap_a) == 4u);

   AcquireSRWLockExclusive(&dev_tile.reserved_lock);
   d3d12_heap_tiles_remove(heap, (struct d3d12_resource *)res_plain, 2u);
   ReleaseSRWLockExclusive(&dev_tile.reserved_lock);
   CHECK(heap_tiles_of(heap_a) == 4u);
   CHECK(sink_contains("unmaps 2 tile(s) but the heap has no record for it; "
                       "nothing removed, the reverse count was out of step "
                       "with the mapping table"));

   AcquireSRWLockExclusive(&dev_tile.reserved_lock);
   d3d12_heap_tiles_remove(heap, (struct d3d12_resource *)res_mem, 6u);
   ReleaseSRWLockExclusive(&dev_tile.reserved_lock);
   CHECK(heap_tiles_of(heap_a) == 0u);
   CHECK(sink_contains("unmaps 6 tile(s) but the heap records 4 for it; 4 "
                       "removed, the reverse count was out of step with the "
                       "mapping table"));
   CHECK(sink_occurrences("the reverse count was out of step") == 2);

   /* 资源的表仍指向 H：销毁资源时再减一次，表里已没有它（同一键，不再写）。 */
   resource_destroy_at(res_mem);
   CHECK(sink_occurrences("the reverse count was out of step") == 2);
   heap_destroy_at(heap_a);
   CHECK(!sink_contains("destroyed while"));
   queue_destroy();
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

int
main(void)
{
   SetEnvironmentVariableA("RK_D3D12_TILED_TIER", "1");

   d3d12_log_set_sink(sink_collect, NULL);
   create_device();
   setup_table();

   case_calc_expect();
   case_two_heaps();
   case_heap_checks();
   case_packed();
   case_order();
   case_ddi_forms();
   case_video_queue();
   case_failure();
   case_failure_partial();
   case_copy_same_resource();
   case_copy_cross_resource();
   case_heap_destroy_with_queue();
   case_heap_destroy_without_queue();
   case_heap_destroy_bind_back_failed();
   case_heap_destroy_then_resource();
   case_two_resources_one_heap();
   case_heap_destroy_no_wait();
   case_heap_destroy_bind_back_partial();
   case_heap_destroy_then_device();
   case_count_mismatch();

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);
   SetEnvironmentVariableA("RK_D3D12_TILED_TIER", NULL);

   printf("d3d12_tile_map_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
