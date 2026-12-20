/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 驻留表、辅助数组的驻留表地址与零页清零的单测（meson test，套件 d3d12 与
 * d3d12-tile；框架约定见模块文档 docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_queues、_memory、_textures 与 _descriptors 装进表
 * 之后调用，与运行时走同一条路：pfnCreateHeapAndResource（建堆、建保留资源）、
 * pfnUpdateTileMappings、pfnExecuteCommandLists、两个视图入口与
 * pfnCopyDescriptorsSimple。设备用假后端与假运行时的核心层回调建出（PC 上没有
 * 本驱动的适配器）。假后端不执行命令缓冲，驻留表的 GPU 内容由用例按假后端记下的
 * cmd_update_buffer（偏移、长度与数据副本）在一份镜像上重放得到。
 *
 * 用例与用例清单逐条对应：
 *   1. 表头与块字节的纯函数：512×512 R8G8B8A8 3 级（21 块、没有打包级）、开发板
 *      实测纹理 A（1024×1024 11 级，4 个标准级、7 个打包级、打包起始块 85）与开发板
 *      实测保留缓冲（Width=200000，4 块）的表头逐字段；打包块都落到本切片的打包
 *      字节；打包段全部映射为 1、缺一块为 0。
 *   2. UpdateTileMappings 三例（512×512 3 级）：每例之后驻留表
 *      每个字节（映到堆为 1）与期望相同，镜像与已交出的副本一致；写表的拷贝排在
 *      页表更新之后、在一次单独的提交里；同一调用再来一次不写表；销毁时驻留表的
 *      内存在零页之前放。
 *   3. 打包段：纹理 A 的打包 7 块整体映射后打包字节为 1，整体改回 NULL 后为 0；
 *      保留缓冲映射块 0、2 之后块字节为 1、0、1、0；拆堆把指向它的块改成 NULL
 *      之后表随之写回 0。
 *   4. 辅助数组：保留纹理的 SRV 与 UAV（UAV 用另一份带 UAV 标志的保留纹理）在
 *      记录第 32～39 字节（辅助 0～7 字节）是驻留表地址；保留缓冲的原始 SRV
 *      在第 40～47 字节（辅助 8～15 字节），第 32～39 字节仍是 {0, 字节数}；类型化 SRV 在第 32～39 字节，第 40～47 字节
 *      仍是 {e, 元素数}；提交缓冲（不是保留资源）的原始 SRV 第 40～47 字节为 0；
 *      复制描述符之后目的记录的 0～55 字节与源相同；纹理视图的取值另带起始 mip
 *      与起始切片：MostDetailedMip=1、FirstArraySlice=0 的 SRV 为 表地址 | 1，
 *      MipSlice=2 的 UAV 为 表地址 | 2，位段放不下时回假。
 *   5. 零页清零（层级 2）：带 UAV 标志（开发板实测 Flags=0x90）且有 NULL 块的
 *      保留缓冲在一次提交后收到一次 64 KiB 填零，排在这一批之后的另一次提交里；
 *      只读纹理（Flags=0x10）与全部映射的 UAV 缓冲不收到；层级 1 时一次也不填。
 *   6. 两条队列交错：A 改映射后、写表之前 B 提交一批，B 不代写 A 的表；A 的写表
 *      只在 A 上交出、B 的只在 B 上交出（假后端记下每条命令在哪条队列上交出）；
 *      记着由 A 写的表在 A 拆掉之后由 B 写。
 *   7. 驱动命令缓冲的复用：上一张交出的点没完成时另取一张，完成之后复用。
 * 文档：D12-TILE-TIER2
 */

#include "d3d12_adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_bind_layout.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"
#include "d3d12_reserved.h"
#include "d3d12_resource.h"
#include "d3d12_texture_rules.h"
#include "d3d12_texture_view_rules.h"
#include "d3d12_tile_residency.h"
#include "d3d12_tile_rules.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

#define K64 65536u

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

static uint64_t res_a[96];
static uint64_t res_b[96];
static uint64_t res_c[96];
static uint64_t res_plain[96];
static uint64_t heap_a[128];
static uint64_t heap_plain[128];
static uint64_t queue_q[64];
static uint64_t queue_q2[64];
/* 块映射与提交走的队列：缺省 queue_q，两条队列交错的用例里切到 queue_q2。 */
static uint64_t *active_queue = queue_q;

/* 队列对象对外不透明，这三项实现在 d3d12_queue.c（d3d12_tile_map.c 同一组声明）。 */
struct d3d12_device *
d3d12_queue_device(const struct d3d12_queue *queue);

void
d3d12_queue_lock_submit(struct d3d12_queue *queue);

void
d3d12_queue_unlock_submit(struct d3d12_queue *queue);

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
    * 对象，置空；架构取 v10，缓冲描述符的编码入口因此可用。 */
   dev_tile.adapter = NULL;
   dev_tile.arch_funcs = d3d12_arch_get(D3D12_ARCH_V10);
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
   d3d12_ddi_area_descriptors(&table_list);
   CHECK(d3d12_resource_private_size() <= sizeof(res_a));
   CHECK(d3d12_heap_private_size() <= sizeof(heap_a));
   CHECK(d3d12_queue_private_size() <= sizeof(queue_q));
}

static void
prepare(void)
{
   d3d12_fake_backend_reset();
   /* 零页与驻留表的内嵌堆要映射一次：打开可写映射。 */
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   d3d12_fake_backend_set_queue_point_done_hr(S_OK);
   sink_reset();
   memset(res_a, 0, sizeof(res_a));
   memset(res_b, 0, sizeof(res_b));
   memset(res_c, 0, sizeof(res_c));
   memset(res_plain, 0, sizeof(res_plain));
   memset(heap_a, 0, sizeof(heap_a));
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

/* 512×512 R8G8B8A8 3 级的稀疏布局（与 d3d12_tile_map_test 同一组取值）。 */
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
resource_destroy_at(uint64_t *mem, uint64_t *heap)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap;
   hResource.pDrvPrivate = mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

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
   hRTHeap.handle = (void *)(uintptr_t)0x40000c51u;
   hResource.pDrvPrivate = res_plain;
   return core_table.pfnCreateHeapAndResource(make_device(), &heap_desc, hHeap,
                                             hRTHeap, &desc, &clear_values,
                                             session, hResource);
}

static HRESULT
queue_create_at(uint64_t *mem, uintptr_t hrt)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;

   memset(mem, 0, sizeof(queue_q));
   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   memset(&hRTQueue, 0, sizeof(hRTQueue));
   hRTQueue.handle = (void *)hrt;
   return core_table.pfnCreateCommandQueue(make_device(), &args, hQueue,
                                           hRTQueue);
}

static HRESULT
queue_create(void)
{
   return queue_create_at(queue_q, 0x5c51u);
}

static void
queue_destroy_at(uint64_t *mem)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   core_table.pfnDestroyCommandQueue(make_device(), hQueue);
}

static void
queue_destroy(void)
{
   queue_destroy_at(queue_q);
}

static void *const exec_cmdbufs[1] = { (void *)(uintptr_t)0x7c11u };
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
   hQueue.pDrvPrivate = active_queue;
   memset(&list, 0, sizeof(list));
   list.pDrvPrivate = &exec_list;
   queue_table.pfnExecuteCommandLists(hQueue, 1, &list);
}

static void
update(uint64_t *res, UINT regions,
       const D3D12DDI_TILED_RESOURCE_COORDINATE *coords,
       const D3D12DDI_TILE_REGION_SIZE *sizes, uint64_t *heap, UINT ranges,
       const D3D12DDI_TILE_RANGE_FLAGS *flags, const UINT *offsets,
       const UINT *counts)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HHEAP hHeap;

   memset(&hQueue, 0, sizeof(hQueue));
   memset(&hResource, 0, sizeof(hResource));
   memset(&hHeap, 0, sizeof(hHeap));
   hQueue.pDrvPrivate = active_queue;
   hResource.pDrvPrivate = res;
   hHeap.pDrvPrivate = heap;
   queue_table.pfnUpdateTileMappings(hQueue, hResource, regions, coords, sizes,
                                     hHeap, ranges, flags, offsets, counts,
                                     D3D12DDI_TILE_MAPPING_FLAG_NONE);
}

/* 子资源 subresource 内从块 first 起线性映射 count 块到 heap 的 heap_tile 起
 * （heap 为空时映为 NULL）。打包段用第一个打包级作子资源，first 是段内偏移。 */
static void
update_linear(uint64_t *res, uint32_t subresource, uint32_t first,
              uint32_t count, uint64_t *heap, uint32_t heap_tile)
{
   D3D12DDI_TILED_RESOURCE_COORDINATE coord;
   D3D12DDI_TILE_REGION_SIZE size;
   const D3D12DDI_TILE_RANGE_FLAGS flags[1] = {
      heap != NULL ? D3D12DDI_TILE_RANGE_FLAG_NONE
                   : D3D12DDI_TILE_RANGE_FLAG_NULL,
   };
   const UINT offsets[1] = { heap_tile };
   const UINT counts[1] = { count };

   memset(&coord, 0, sizeof(coord));
   memset(&size, 0, sizeof(size));
   coord.X = first;
   coord.Subresource = subresource;
   size.NumTiles = count;
   size.UseBox = FALSE;
   update(res, 1, &coord, &size, heap, 1, flags, offsets, counts);
}

/* ---- 核对辅助 -------------------------------------------------------------- */

static struct d3d12_resource *
res_of(uint64_t *mem)
{
   return (struct d3d12_resource *)mem;
}

/* 已交出的块字节。 */
static const uint8_t *
shadow_of(uint64_t *res, uint32_t *out_bytes)
{
   return d3d12_tile_residency_bytes(d3d12_reserved_residency(res_of(res)),
                                     out_bytes);
}

/* 表的 GPU 镜像：建立时 CPU 写的全 0 块字节，叠上假后端从 first_cmd 起记下的每一
 * 条 cmd_update_buffer（表头之后的偏移）。用例里只有一份保留资源写表。 */
static uint8_t mirror[1024];

static void
mirror_replay(int first_cmd)
{
   for (int i = first_cmd; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c == NULL || strcmp(c->name, "cmd:update_buffer") != 0)
         continue;
      CHECK(c->offset >= D3D12_TILE_RESIDENCY_HEADER_BYTES);
      CHECK(c->offset % 4u == 0u && c->size % 4u == 0u);
      CHECK(c->data_copy_bytes == c->size);
      if (c->offset < D3D12_TILE_RESIDENCY_HEADER_BYTES ||
          c->offset - D3D12_TILE_RESIDENCY_HEADER_BYTES + c->data_copy_bytes >
             sizeof(mirror))
         continue;
      memcpy(mirror + (c->offset - D3D12_TILE_RESIDENCY_HEADER_BYTES),
             c->data_copy, c->data_copy_bytes);
   }
}

static int
cmd_count(const char *name, int first)
{
   int n = 0;

   for (int i = first; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c != NULL && strcmp(c->name, name) == 0)
         n++;
   }
   return n;
}

/* 从 first 起名为 name、并且在后端队列 queue 上交出的命令条数。 */
static int
cmd_count_on(const char *name, int first, void *queue)
{
   int n = 0;

   for (int i = first; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c != NULL && strcmp(c->name, name) == 0 && c->submit_queue == queue)
         n++;
   }
   return n;
}

/* 从 first 起最后一条 cmd:cmdbuf_acquire；没有时回 NULL。*out_n 写条数。 */
static const struct d3d12_fake_backend_cmd_call *
last_acquire(int first, int *out_n)
{
   const struct d3d12_fake_backend_cmd_call *last = NULL;

   *out_n = 0;
   for (int i = first; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c != NULL && strcmp(c->name, "cmd:cmdbuf_acquire") == 0) {
         last = c;
         (*out_n)++;
      }
   }
   return last;
}

/* 平铺资源层级的开关。设备的层级在第一次读时定下（dev->reserved_tier_cache），
 * 用例在同一台设备上换开关，所以换开关时清掉缓存，按新开关重判。单测的设备没有
 * 适配器，判定到不了层级 2（缓冲的带状态读、功能等级与 mip 尾不满足，开关只向下
 * 截断）：取 "2" 的用例核的是层级 2 下的零页清零，直接把缓存写成层级 2。 */
static void
set_tier(const char *value)
{
   const bool tier2 = value != NULL && strcmp(value, "2") == 0;

   SetEnvironmentVariableA("RK_D3D12_TILED_TIER", value);
   InterlockedExchange(&dev_tile.reserved_tier_cache,
                       tier2 ? (LONG)D3D12DDI_TILED_RESOURCES_TIER_2 + 1 : 0);
}

static void *
backend_of(uint64_t *queue_mem)
{
   return d3d12_queue_backend_queue((const struct d3d12_queue *)queue_mem);
}

/* ---- 1. 表头与块字节的纯函数 --------------------------------------------- */

static void
space_of(const D3D12DDIARG_CREATERESOURCE_0109 *desc, uint32_t packed_mips,
         uint32_t packed_tiles, struct d3d12_tile_space *out)
{
   struct d3d12_tile_shape_info shape;
   struct d3d12_texture_rules_error err;

   memset(&err, 0, sizeof(err));
   CHECK(d3d12_tile_shape(desc->Format, desc->SampleDesc.Count,
                          desc->ResourceType, &shape, &err));
   CHECK(d3d12_tile_space_init(desc, &shape, packed_mips, packed_tiles, out,
                               &err));
}

static void
case_pure(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_tile_space space;
   struct d3d12_tile_residency_header h;
   struct d3d12_reserved_mapping map[96];
   uint8_t bytes[96];
   struct d3d12_heap *fake_heap = (struct d3d12_heap *)(uintptr_t)0x1000u;

   /* 512×512 R8G8B8A8 3 级：mip 0 4×4、mip 1 2×2、mip 2 1×1，起始块 0、16、20。 */
   desc = board_reserved_texture_desc(512u, 512u, 3u);
   space_of(&desc, 0u, 0u, &space);
   CHECK(d3d12_tile_residency_header_fill(&space, &h));
   CHECK(h.version == 1u && h.header_bytes == 288u);
   CHECK(h.tile_width == 128u && h.tile_height == 128u);
   CHECK(h.standard_mips == 3u && h.packed_mips == 0u);
   CHECK(h.array_size == 1u && h.slice_bytes == 21u);
   CHECK(h.mips[0].start_tile_in_slice == 0u && h.mips[0].width_in_tiles == 4u &&
         h.mips[0].height_in_tiles == 4u);
   CHECK(h.mips[1].start_tile_in_slice == 16u && h.mips[1].width_in_tiles == 2u &&
         h.mips[1].height_in_tiles == 2u);
   CHECK(h.mips[2].start_tile_in_slice == 20u && h.mips[2].width_in_tiles == 1u &&
         h.mips[2].height_in_tiles == 1u);
   CHECK(h.mips[3].width_in_tiles == 0u);
   CHECK(d3d12_tile_residency_data_bytes(&space) == 21u);
   CHECK(d3d12_tile_residency_byte_of_tile(&space, 20u) == 20u);
   CHECK(d3d12_tile_residency_byte_of_tile(&space, 21u) == UINT32_MAX);

   /* 纹理 A：tier1 一行：4 个标准级（起始块 0、64、80、
    * 84）、7 个打包级，打包起始块 85、每切片 7 块。 */
   desc = board_reserved_texture_desc(1024u, 1024u, 11u);
   space_of(&desc, 7u, 7u, &space);
   CHECK(space.total_tiles == 92u);
   CHECK(d3d12_tile_residency_header_fill(&space, &h));
   CHECK(h.standard_mips == 4u && h.packed_mips == 7u);
   CHECK(h.slice_bytes == 86u);
   CHECK(h.mips[0].start_tile_in_slice == 0u && h.mips[0].width_in_tiles == 8u);
   CHECK(h.mips[1].start_tile_in_slice == 64u && h.mips[1].width_in_tiles == 4u);
   CHECK(h.mips[2].start_tile_in_slice == 80u && h.mips[2].width_in_tiles == 2u);
   CHECK(h.mips[3].start_tile_in_slice == 84u && h.mips[3].width_in_tiles == 1u &&
         h.mips[3].height_in_tiles == 1u);
   CHECK(h.mips[4].width_in_tiles == 0u && h.mips[4].start_tile_in_slice == 0u);
   CHECK(d3d12_tile_residency_data_bytes(&space) == 86u);
   for (uint32_t t = 85u; t < 92u; t++)
      CHECK(d3d12_tile_residency_byte_of_tile(&space, t) == 85u);
   CHECK(d3d12_tile_residency_byte_of_tile(&space, 84u) == 84u);

   /* 打包段：7 块全部映射为 1，缺一块为 0；标准块逐块。 */
   memset(map, 0, sizeof(map));
   for (uint32_t t = 85u; t < 92u; t++)
      map[t].heap = fake_heap;
   map[3].heap = fake_heap;
   memset(bytes, 0xee, sizeof(bytes));
   d3d12_tile_residency_compute(&space, map, bytes);
   CHECK(bytes[85] == 1u && bytes[3] == 1u && bytes[0] == 0u && bytes[84] == 0u);
   CHECK(bytes[86] == 0xeeu);
   map[88].heap = NULL;
   d3d12_tile_residency_compute(&space, map, bytes);
   CHECK(bytes[85] == 0u);

   /* 开发板实测的保留缓冲：块宽 65536 字节、块高 1，一级、一行 4 块。 */
   desc = board_reserved_buffer_desc();
   space_of(&desc, 0u, 0u, &space);
   CHECK(d3d12_tile_residency_header_fill(&space, &h));
   CHECK(h.tile_width == 65536u && h.tile_height == 1u);
   CHECK(h.standard_mips == 1u && h.packed_mips == 0u && h.array_size == 1u);
   CHECK(h.slice_bytes == 4u);
   CHECK(h.mips[0].start_tile_in_slice == 0u && h.mips[0].width_in_tiles == 4u &&
         h.mips[0].height_in_tiles == 1u);
   CHECK(!d3d12_tile_residency_header_fill(NULL, &h));
}

/* ---- 2. UpdateTileMappings 的三例 ----------------------------------------- */

/* 三例的块集合：case1 {5,6,9,10}；case2 加 {14,15}；case3 加 {0,1}。 */
static const uint8_t expect_case1[21] = {
   0, 0, 0, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};
static const uint8_t expect_case2[21] = {
   0, 0, 0, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0,
};
static const uint8_t expect_case3[21] = {
   1, 1, 0, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0,
};

static void
check_table(uint64_t *res, const uint8_t *expect, uint32_t n)
{
   uint32_t bytes = 0;
   const uint8_t *shadow = shadow_of(res, &bytes);

   CHECK(shadow != NULL && bytes == n);
   if (shadow == NULL || bytes != n)
      return;
   mirror_replay(0);
   CHECK(memcmp(shadow, expect, n) == 0);
   CHECK(memcmp(mirror, expect, n) == 0);
}

/* 从 mark 起：页表更新在写表之前，写表的拷贝在一次单独的提交里。 */
static void
check_order(int mark)
{
   int bind = step_index_from("sparse:image_bind", mark);
   int write = step_index_from("cmd:update_buffer", mark);
   int submit = step_index_from("queue:submit", mark);

   CHECK(bind >= 0 && write > bind && submit > write);
}

static void
case_calc_expect(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      board_reserved_texture_desc(512u, 512u, 3u);
   int mark, cmd_mark;

   prepare();
   memset(mirror, 0, sizeof(mirror));
   set_512x512_layout();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_a, &desc) == S_OK);
   CHECK(d3d12_reserved_residency_address(res_of(res_a)) != 0u);
   CHECK(heap_create_at(heap_a, 64u * K64,
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                        0x40000c01u) == S_OK);
   queue_execute();
   /* 新建资源的表全 NULL，与建立时 CPU 写的全 0 相同：整份零页绑定之后不写表。 */
   CHECK(cmd_count("cmd:update_buffer", 0) == 0);

   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 1, 1, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 4, TRUE, 2, 2, 1 };
      const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
      const UINT offsets[1] = { 10 };
      const UINT counts[1] = { 4 };

      mark = d3d12_fake_backend_step_count();
      update(res_a, 1, &coord, &size, heap_a, 1, flags, offsets, counts);
      check_order(mark);
      check_table(res_a, expect_case1, 21u);
   }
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

      mark = d3d12_fake_backend_step_count();
      update(res_a, 1, &coord, &size, heap_a, 3, flags, offsets, counts);
      check_order(mark);
      check_table(res_a, expect_case2, 21u);
   }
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

      mark = d3d12_fake_backend_step_count();
      update(res_a, 2, coords, sizes, heap_a, 2, flags, offsets, counts);
      check_order(mark);
      check_table(res_a, expect_case3, 21u);
   }
   /* 同一调用再来一次：映射没有变化，不绑定、不写表。 */
   cmd_mark = d3d12_fake_backend_cmd_call_count();
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE coord = { 1, 1, 0, 0 };
      const D3D12DDI_TILE_REGION_SIZE size = { 4, TRUE, 2, 2, 1 };
      const D3D12DDI_TILE_RANGE_FLAGS flags[1] = { D3D12DDI_TILE_RANGE_FLAG_NONE };
      const UINT offsets[1] = { 10 };
      const UINT counts[1] = { 4 };

      update(res_a, 1, &coord, &size, heap_a, 1, flags, offsets, counts);
   }
   CHECK(cmd_count("cmd:update_buffer", cmd_mark) == 0);
   check_table(res_a, expect_case3, 21u);

   /* 销毁：驻留表的内存在零页之前放。表的内存对象按建立时导入交回的地址找，零页的
    * 取 d3d12_reserved_zero_page。 */
   {
      uint64_t table_address = d3d12_reserved_residency_address(res_of(res_a));
      uint64_t zero_offset = 0u;
      void *zero_memory = d3d12_reserved_zero_page(res_of(res_a), &zero_offset);
      void *table_memory = NULL;
      int mem_mark = d3d12_fake_backend_memory_call_count();
      int table_free = -1, zero_free = -1;

      for (int i = 0; i < mem_mark; i++) {
         const struct d3d12_fake_backend_memory_call *m =
            d3d12_fake_backend_memory_call(i);

         if (m != NULL && strcmp(m->name, "memory:import") == 0 &&
             m->address == table_address)
            table_memory = m->handle;
      }
      CHECK(table_memory != NULL && zero_memory != NULL &&
            table_memory != zero_memory);
      resource_destroy_at(res_a, NULL);
      for (int i = mem_mark; i < d3d12_fake_backend_memory_call_count(); i++) {
         const struct d3d12_fake_backend_memory_call *m =
            d3d12_fake_backend_memory_call(i);

         if (m == NULL || strcmp(m->name, "memory:free") != 0)
            continue;
         if (m->memory == table_memory && table_free < 0)
            table_free = (int)m->seq;
         if (m->memory == zero_memory && zero_free < 0)
            zero_free = (int)m->seq;
      }
      CHECK(table_free >= 0 && zero_free >= 0 && table_free < zero_free);
   }
   resource_destroy_at(NULL, heap_a);
   queue_destroy();
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* ---- 3. 打包段与缓冲 ------------------------------------------------------- */

static void
case_packed_and_buffer(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 tex =
      board_reserved_texture_desc(1024u, 1024u, 11u);
   D3D12DDIARG_CREATERESOURCE_0109 buf = board_reserved_buffer_desc();
   uint8_t expect[86];
   uint32_t bytes = 0;
   const uint8_t *shadow;

   prepare();
   set_texture_a_layout();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_a, &tex) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64,
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                        0x40000c11u) == S_OK);
   queue_execute();

   /* 打包段 7 块（块号 85～91，子资源 4 起）整体映到堆块 0～6：打包字节 85 为
    * 1，标准块全 0。 */
   update_linear(res_a, 4u, 0u, 7u, heap_a, 0u);
   memset(expect, 0, sizeof(expect));
   expect[85] = 1u;
   shadow = shadow_of(res_a, &bytes);
   CHECK(shadow != NULL && bytes == 86u && memcmp(shadow, expect, 86u) == 0);
   memset(mirror, 0, sizeof(mirror));
   mirror_replay(0);
   CHECK(memcmp(mirror, expect, 86u) == 0);

   /* 整体改回 NULL：打包字节回到 0。 */
   update_linear(res_a, 4u, 0u, 7u, NULL, 0u);
   expect[85] = 0u;
   shadow = shadow_of(res_a, &bytes);
   CHECK(shadow != NULL && memcmp(shadow, expect, 86u) == 0);
   resource_destroy_at(res_a, NULL);
   resource_destroy_at(NULL, heap_a);

   /* 保留缓冲：块 0、2 映到堆，块 1、3 为 NULL。 */
   CHECK(reserved_create_at(res_b, &buf) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000c21u) == S_OK);
   queue_execute();
   update_linear(res_b, 0u, 0u, 1u, heap_a, 3u);
   update_linear(res_b, 0u, 2u, 1u, heap_a, 4u);
   {
      const uint8_t want[4] = { 1, 0, 1, 0 };

      shadow = shadow_of(res_b, &bytes);
      CHECK(shadow != NULL && bytes == 4u && memcmp(shadow, want, 4u) == 0);
   }

   /* 映射仍在时拆堆：借到队列，块 0、2 绑回零页，表随之写回全 0。 */
   {
      const uint8_t want[4] = { 0, 0, 0, 0 };
      int cmd_mark = d3d12_fake_backend_cmd_call_count();

      resource_destroy_at(NULL, heap_a);
      CHECK(cmd_count("cmd:update_buffer", cmd_mark) == 1);
      shadow = shadow_of(res_b, &bytes);
      CHECK(shadow != NULL && memcmp(shadow, want, 4u) == 0);
   }
   resource_destroy_at(res_b, NULL);
   queue_destroy();
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* ---- 4. 辅助数组 ------------------------------------------------------------ */

static unsigned char *
descriptor_heap_create(uint32_t count)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   unsigned char *mem;
   SIZE_T bytes;

   memset(&desc, 0, sizeof(desc));
   desc.Type = D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
   desc.NumDescriptors = count;
   desc.Flags = D3D12DDI_DESCRIPTOR_HEAP_FLAG_NONE;
   desc.NodeMask = 1;
   bytes = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(), &desc);
   CHECK(bytes != 0);
   mem = (unsigned char *)calloc(1, bytes != 0 ? bytes : 1);
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   CHECK(core_table.pfnCreateDescriptorHeap(make_device(), &desc, hHeap) == S_OK);
   return mem;
}

static void
descriptor_heap_destroy(unsigned char *mem)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   core_table.pfnDestroyDescriptorHeap(make_device(), hHeap);
   free(mem);
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE
cpu_at(unsigned char *mem, uint32_t index)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   cpu = core_table.pfnGetCPUDescriptorHandleForHeapStart(make_device(), hHeap);
   cpu.ptr += (SIZE_T)index * 64u;
   return cpu;
}

/* 记录第 offset 字节起的 64 位值。 */
static uint64_t
record_u64(unsigned char *mem, uint32_t index, uint32_t offset)
{
   uint64_t value;

   memcpy(&value, (const uint8_t *)(uintptr_t)cpu_at(mem, index).ptr + offset,
          sizeof(value));
   return value;
}

static void
buffer_srv_at(unsigned char *heap, uint32_t index, uint64_t *res,
              DXGI_FORMAT format, unsigned flags, UINT stride, UINT64 first)
{
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;

   memset(&srv, 0, sizeof(srv));
   srv.hDrvResource.pDrvPrivate = res;
   srv.Format = format;
   srv.ResourceDimension = D3D12DDI_RD_BUFFER;
   srv.Shader4ComponentMapping = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY;
   srv.Buffer.FirstElement = first;
   srv.Buffer.NumElements = 4u;
   srv.Buffer.StructureByteStride = stride;
   srv.Buffer.Flags = (D3D12DDI_BUFFER_SRV_FLAGS)flags;
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                         cpu_at(heap, index));
}

/* 4 个元素、FirstElement=0 的缓冲 SRV。 */
static void
buffer_srv(unsigned char *heap, uint32_t index, uint64_t *res,
           DXGI_FORMAT format, unsigned flags, UINT stride)
{
   buffer_srv_at(heap, index, res, format, flags, stride, 0u);
}

/* 缓冲视图辅助取值的期望：表地址 >> 16 放第 40～63 位，起点块号放第 16～39 位，起点
 * 余数放第 0～15 位（与 d3d12_tile_residency_buffer_aux 独立地按位段写一遍）。 */
static uint64_t
expected_buffer_aux(uint64_t table, uint64_t tile, uint64_t remainder)
{
   return ((table >> 16) << 40) | (tile << 16) | remainder;
}

static void
case_aux(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 tex =
      board_reserved_texture_desc(512u, 512u, 3u);
   D3D12DDIARG_CREATERESOURCE_0109 tex_uav =
      board_reserved_texture_desc(512u, 512u, 3u);
   D3D12DDIARG_CREATERESOURCE_0109 buf = board_reserved_buffer_desc();
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;
   unsigned char *heap;
   uint64_t tex_table, uav_table, buf_table;

   prepare();
   set_512x512_layout();
   CHECK(reserved_create_at(res_a, &tex) == S_OK);
   CHECK(reserved_create_at(res_b, &buf) == S_OK);
   /* UAV 视图要求资源带 UAV 标志：另建一份 Flags 加上 0x80 的保留纹理。 */
   tex_uav.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(0x10u | 0x80u);
   CHECK(reserved_create_at(res_c, &tex_uav) == S_OK);
   CHECK(committed_buffer_create() == S_OK);
   tex_table = d3d12_reserved_residency_address(res_of(res_a));
   buf_table = d3d12_reserved_residency_address(res_of(res_b));
   uav_table = d3d12_reserved_residency_address(res_of(res_c));
   CHECK(tex_table != 0u && buf_table != 0u && tex_table != buf_table);
   CHECK(uav_table != 0u && uav_table != tex_table);
   CHECK(d3d12_reserved_residency_address(res_of(res_plain)) == 0u);
   /* 表经驱动内嵌堆分配，地址按 64 KiB 对齐：低 16 位空出来放起始 mip 与切片。 */
   CHECK((tex_table & 0xffffu) == 0u && (uav_table & 0xffffu) == 0u);
   heap = descriptor_heap_create(14u);

   /* 0：保留纹理 SRV；1：另一份保留纹理的 UAV。驻留表地址在辅助 0～7 字节
    * （记录 32～39）。 */
   memset(&srv, 0, sizeof(srv));
   srv.hDrvResource.pDrvPrivate = res_a;
   srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   srv.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   srv.Shader4ComponentMapping = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY;
   srv.Tex2D.MipLevels = 3u;
   srv.Tex2D.ArraySize = 1u;
   core_table.pfnCreateShaderResourceView(make_device(), &srv, cpu_at(heap, 0));
   memset(&uav, 0, sizeof(uav));
   uav.hDrvResource.pDrvPrivate = res_c;
   uav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   uav.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   uav.Tex2D.ArraySize = 1u;
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav, cpu_at(heap, 1));
   CHECK(record_u64(heap, 0, 32u + D3D12_DXIL_BINDING_AUX_TEXTURE_RESIDENCY) ==
         tex_table);
   CHECK(record_u64(heap, 1, 32u + D3D12_DXIL_BINDING_AUX_TEXTURE_RESIDENCY) ==
         uav_table);
   CHECK(record_u64(heap, 0, 40u) == 0u && record_u64(heap, 0, 48u) == 0u);

   /* 8：保留纹理的 SRV，MostDetailedMip=1、MipLevels=2、FirstArraySlice=0：辅助
    * 0～7 字节 = 表地址 | 1。9：带 UAV 标志的保留纹理的 UAV，MipSlice=2：表地址 | 2。 */
   memset(&srv, 0, sizeof(srv));
   srv.hDrvResource.pDrvPrivate = res_a;
   srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   srv.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   srv.Shader4ComponentMapping = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY;
   srv.Tex2D.MostDetailedMip = 1u;
   srv.Tex2D.MipLevels = 2u;
   srv.Tex2D.ArraySize = 1u;
   core_table.pfnCreateShaderResourceView(make_device(), &srv, cpu_at(heap, 8));
   CHECK(record_u64(heap, 8, 32u + D3D12_DXIL_BINDING_AUX_TEXTURE_RESIDENCY) ==
         (tex_table | 1u));
   memset(&uav, 0, sizeof(uav));
   uav.hDrvResource.pDrvPrivate = res_c;
   uav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   uav.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   uav.Tex2D.MipSlice = 2u;
   uav.Tex2D.ArraySize = 1u;
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav, cpu_at(heap, 9));
   CHECK(record_u64(heap, 9, 32u + D3D12_DXIL_BINDING_AUX_TEXTURE_RESIDENCY) ==
         (uav_table | 2u));
   {
      uint64_t value = 0u;

      /* 位段：起始 mip 在第 0～3 位，起始切片在第 4～15 位；放不下时回假。 */
      CHECK(d3d12_tile_residency_texture_aux(0x10000u, 14u, 2047u, &value) &&
            value == (0x10000u | 14u | (2047u << 4)));
      CHECK(d3d12_tile_residency_texture_aux(0u, 99u, 9999u, &value) &&
            value == 0u);
      CHECK(!d3d12_tile_residency_texture_aux(0x10000u, 16u, 0u, &value));
      CHECK(!d3d12_tile_residency_texture_aux(0x10000u, 0u, 4096u, &value));
      CHECK(!d3d12_tile_residency_texture_aux(0x10100u, 0u, 0u, &value));
   }

   /* 缓冲视图的取值要把表地址放进第 40～63 位：表地址须小于 2^40、低 16 位为 0。 */
   CHECK(buf_table < ((uint64_t)1u << 40) && (buf_table & 0xffffu) == 0u);
   /* 2：保留缓冲的原始 SRV（FirstElement=0）：辅助 0～7 仍是 {0, 16}，8～15 是
    * 起点 0 的取值：块 0、余数 0，只有表地址一段。 */
   buffer_srv(heap, 2u, res_b, DXGI_FORMAT_R32_TYPELESS,
              D3D12DDI_BUFFER_SRV_FLAG_RAW, 0u);
   CHECK(record_u64(heap, 2, 32u) == ((uint64_t)16u << 32));
   CHECK(record_u64(heap, 2, 32u + D3D12_DXIL_BINDING_AUX_RAW_RESIDENCY) ==
         expected_buffer_aux(buf_table, 0u, 0u));
   /* 3：结构化 SRV（步长 16，FirstElement=0）：同一位置。 */
   buffer_srv(heap, 3u, res_b, DXGI_FORMAT_UNKNOWN, 0u, 16u);
   CHECK(record_u64(heap, 3, 32u) == ((uint64_t)64u << 32));
   CHECK(record_u64(heap, 3, 40u) == expected_buffer_aux(buf_table, 0u, 0u));
   /* 4：类型化 SRV（R32_FLOAT，4 个元素）：辅助 0～7 是驻留表取值，8～15 仍是
    * {e, 元素数} = {0, 4}。 */
   buffer_srv(heap, 4u, res_b, DXGI_FORMAT_R32_FLOAT, 0u, 0u);
   CHECK(record_u64(heap, 4, 32u + D3D12_DXIL_BINDING_AUX_TYPED_RESIDENCY) ==
         expected_buffer_aux(buf_table, 0u, 0u));
   CHECK(record_u64(heap, 4, 40u) == ((uint64_t)4u << 32));

   /* 视图起点不为 0 的三类缓冲视图（资源宽 200000 字节，4 个元素都在资源内）。期望
    * 值按 python -I 算：块号 = 起点 // 65536，余数 = 起点 % 65536。 */
   {
      uint64_t value;

      /* 10：原始 SRV，FirstElement=16384：起点 16384 × 4 = 65536 → 块 1、余数 0。
       * 辅助 0～7 仍是 {0, 16}（起点在硬件基址里）。 */
      buffer_srv_at(heap, 10u, res_b, DXGI_FORMAT_R32_TYPELESS,
                    D3D12DDI_BUFFER_SRV_FLAG_RAW, 0u, 16384u);
      CHECK(record_u64(heap, 10, 32u) == ((uint64_t)16u << 32));
      value = record_u64(heap, 10, 32u + D3D12_DXIL_BINDING_AUX_RAW_RESIDENCY);
      CHECK(value == expected_buffer_aux(buf_table, 1u, 0u));
      CHECK(d3d12_tile_residency_buffer_aux_tile(value) == 1u);
      CHECK(d3d12_tile_residency_buffer_aux_remainder(value) == 0u);
      CHECK(d3d12_tile_residency_buffer_aux_address(value) == buf_table);

      /* 11：结构化 SRV，StructureByteStride=12、FirstElement=10000：起点
       * 10000 × 12 = 120000 → 块 120000 // 65536 = 1、余数 120000 % 65536 = 54464。 */
      buffer_srv_at(heap, 11u, res_b, DXGI_FORMAT_UNKNOWN, 0u, 12u, 10000u);
      CHECK(record_u64(heap, 11, 32u) == ((uint64_t)48u << 32));
      value = record_u64(heap, 11, 40u);
      CHECK(value == expected_buffer_aux(buf_table, 1u, 54464u));
      CHECK(d3d12_tile_residency_buffer_aux_tile(value) == 1u);
      CHECK(d3d12_tile_residency_buffer_aux_remainder(value) == 54464u);
      CHECK(d3d12_tile_residency_buffer_aux_address(value) == buf_table);
      /* 着色器的拆法：视图内偏移 off 落在块 1 + (54464 + off) // 65536；
       * off = 65536 − 54464 − 1 = 11071 仍在块 1，off = 11072 进入块 2。 */
      CHECK(d3d12_tile_residency_buffer_aux_tile_at(value, 0u) == 1u);
      CHECK(d3d12_tile_residency_buffer_aux_tile_at(value, 11071u) == 1u);
      CHECK(d3d12_tile_residency_buffer_aux_tile_at(value, 11072u) == 2u);

      /* 12：类型化 SRV，R32_FLOAT（4 字节）、FirstElement=20000：起点
       * 20000 × 4 = 80000 → 块 1、余数 80000 % 65536 = 14464；辅助 8～15 的 e =
       * 20000 % (64 / gcd(4, 64)) = 20000 % 16 = 0，即 {0, 4}。 */
      buffer_srv_at(heap, 12u, res_b, DXGI_FORMAT_R32_FLOAT, 0u, 0u, 20000u);
      value = record_u64(heap, 12, 32u + D3D12_DXIL_BINDING_AUX_TYPED_RESIDENCY);
      CHECK(value == expected_buffer_aux(buf_table, 1u, 14464u));
      CHECK(d3d12_tile_residency_buffer_aux_tile(value) == 1u);
      CHECK(d3d12_tile_residency_buffer_aux_remainder(value) == 14464u);
      CHECK(d3d12_tile_residency_buffer_aux_address(value) == buf_table);
      CHECK(record_u64(heap, 12, 40u) == ((uint64_t)4u << 32));

      /* 13：提交缓冲（不是保留资源）的结构化 SRV，步长 4、FirstElement=1（起点 4）：
       * 整 64 位为 0。 */
      buffer_srv_at(heap, 13u, res_plain, DXGI_FORMAT_UNKNOWN, 0u, 4u, 1u);
      CHECK(record_u64(heap, 13, 40u) == 0u);
      CHECK(d3d12_tile_residency_buffer_aux_address(0u) == 0u);
   }
   {
      uint64_t value = 0u;

      /* 打包函数的边界。表地址取开发板实测预留窗口 [0x100000000, 0x200000000)
       * 内的 0x100010000：(0x100010000 >> 16) << 40 = 0x0100010000000000（python -I）。 */
      CHECK(d3d12_tile_residency_buffer_aux(0x100010000ull, 0u, &value) &&
            value == 0x0100010000000000ull);
      CHECK(d3d12_tile_residency_buffer_aux_address(value) == 0x100010000ull);
      /* 起点 120000：0x0100010000000000 | (1 << 16) | 54464 = 0x010001000001d4c0。 */
      CHECK(d3d12_tile_residency_buffer_aux(0x100010000ull, 120000u, &value) &&
            value == 0x010001000001d4c0ull);
      /* 三段都取最大：表地址 0xffffff0000、起点 2^40 − 1（块 0xffffff、余数 0xffff）
       * → 0xffffffffffffffff。 */
      CHECK(d3d12_tile_residency_buffer_aux(0xffffff0000ull,
                                            ((uint64_t)1u << 40) - 1u, &value) &&
            value == UINT64_MAX);
      CHECK(d3d12_tile_residency_buffer_aux_address(value) == 0xffffff0000ull);
      /* 非保留资源：表地址为 0 时整 64 位写 0，起点不论多大。 */
      CHECK(d3d12_tile_residency_buffer_aux(0u, (uint64_t)1u << 50, &value) &&
            value == 0u);
      /* 拒建：起点 2^40 的块号 2^40 // 65536 = 16777216 = 2^24 越界；表地址等于
       * 2^40 越界；表地址低 16 位不为 0。回假时不写 *out。 */
      value = 0x1234u;
      CHECK(!d3d12_tile_residency_buffer_aux(0x100010000ull, (uint64_t)1u << 40,
                                             &value) &&
            value == 0x1234u);
      CHECK(!d3d12_tile_residency_buffer_aux((uint64_t)1u << 40, 0u, &value));
      CHECK(!d3d12_tile_residency_buffer_aux(0x100010100ull, 0u, &value));
   }
   /* 5：提交缓冲（不是保留资源）的原始 SRV：驻留表地址的位置为 0。 */
   buffer_srv(heap, 5u, res_plain, DXGI_FORMAT_R32_TYPELESS,
              D3D12DDI_BUFFER_SRV_FLAG_RAW, 0u);
   CHECK(record_u64(heap, 5, 32u) == ((uint64_t)16u << 32));
   CHECK(record_u64(heap, 5, 40u) == 0u);

   /* 复制描述符：0 → 6、2 → 7，目的记录的 0～55 字节与源相同。 */
   core_table.pfnCopyDescriptorsSimple(make_device(), 1u, cpu_at(heap, 6),
                                       cpu_at(heap, 0),
                                       D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   core_table.pfnCopyDescriptorsSimple(make_device(), 1u, cpu_at(heap, 7),
                                       cpu_at(heap, 2),
                                       D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   CHECK(memcmp((const void *)(uintptr_t)cpu_at(heap, 6).ptr,
                (const void *)(uintptr_t)cpu_at(heap, 0).ptr, 56u) == 0);
   CHECK(memcmp((const void *)(uintptr_t)cpu_at(heap, 7).ptr,
                (const void *)(uintptr_t)cpu_at(heap, 2).ptr, 56u) == 0);
   CHECK(record_u64(heap, 6, 32u) == tex_table);
   CHECK(record_u64(heap, 7, 40u) == expected_buffer_aux(buf_table, 0u, 0u));

   descriptor_heap_destroy(heap);
   resource_destroy_at(res_plain, heap_plain);
   resource_destroy_at(res_a, NULL);
   resource_destroy_at(res_b, NULL);
   resource_destroy_at(res_c, NULL);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* ---- 5. 零页清零 ------------------------------------------------------------ */

static void
case_zero_clear(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 buf = board_reserved_buffer_desc();
   D3D12DDIARG_CREATERESOURCE_0109 tex =
      board_reserved_texture_desc(512u, 512u, 3u);
   int mark, step_mark, first_submit, fill;

   set_tier("2");
   prepare();
   set_512x512_layout();
   CHECK(queue_create() == S_OK);
   /* A：UAV 缓冲（开发板实测 Flags=0x90），保持有 NULL 块。B：只读纹理
    * （Flags=0x10）。C：UAV 缓冲，随后全部映射。 */
   CHECK(reserved_create_at(res_a, &buf) == S_OK);
   CHECK(reserved_create_at(res_b, &tex) == S_OK);
   CHECK(reserved_create_at(res_c, &buf) == S_OK);
   CHECK(heap_create_at(heap_a, 16u * K64, D3D12DDI_HEAP_FLAG_BUFFERS,
                        0x40000c31u) == S_OK);

   /* 第一次提交：A 与 C 都还全是 NULL，各填一次；B 不填。 */
   mark = d3d12_fake_backend_cmd_call_count();
   queue_execute();
   CHECK(cmd_count("cmd:fill_buffer", mark) == 2);

   /* C 全部映射之后再提交：只有 A 收到一次 64 KiB 填零，排在应用批的提交之后的
    * 另一次提交里。 */
   update_linear(res_c, 0u, 0u, 4u, heap_a, 0u);
   mark = d3d12_fake_backend_cmd_call_count();
   step_mark = d3d12_fake_backend_step_count();
   queue_execute();
   CHECK(cmd_count("cmd:fill_buffer", mark) == 1);
   for (int i = mark; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c != NULL && strcmp(c->name, "cmd:fill_buffer") == 0)
         CHECK(c->offset == 0u && c->size == K64 && c->value == 0u);
   }
   first_submit = step_index_from("queue:submit", step_mark);
   fill = step_index_from("cmd:fill_buffer", step_mark);
   CHECK(first_submit >= 0 && fill > first_submit);
   CHECK(step_index_from("queue:submit", fill) > fill);

   /* 层级 1：同样的状态，提交之后不填。 */
   set_tier("1");
   mark = d3d12_fake_backend_cmd_call_count();
   queue_execute();
   CHECK(cmd_count("cmd:fill_buffer", mark) == 0);

   resource_destroy_at(res_a, NULL);
   resource_destroy_at(res_b, NULL);
   resource_destroy_at(res_c, NULL);
   resource_destroy_at(NULL, heap_a);
   queue_destroy();
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* ---- 6. 两条队列交错：驻留表只由改页表的那条队列写 ------------------------ */

static void
case_two_queues(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      board_reserved_texture_desc(512u, 512u, 3u);
   struct d3d12_reserved_mapping *table;
   struct d3d12_reserved_mapping saved;
   uint32_t count = 0u, bytes = 0u;
   const uint8_t *shadow;
   void *qa, *qb;
   int mark;

   prepare();
   d3d12_fake_backend_set_distinct_queues(true);
   set_512x512_layout();
   CHECK(queue_create_at(queue_q, 0x5c51u) == S_OK);
   CHECK(queue_create_at(queue_q2, 0x5c52u) == S_OK);
   qa = backend_of(queue_q);
   qb = backend_of(queue_q2);
   CHECK(qa != NULL && qb != NULL && qa != qb);
   CHECK(reserved_create_at(res_a, &desc) == S_OK);
   CHECK(heap_create_at(heap_a, 64u * K64,
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
                        0x40000c41u) == S_OK);
   active_queue = queue_q;
   queue_execute();

   /* A 映射块 0～3：写表只在 A 上交出。 */
   mark = d3d12_fake_backend_cmd_call_count();
   update_linear(res_a, 0u, 0u, 4u, heap_a, 0u);
   CHECK(cmd_count("cmd:update_buffer", mark) == 1);
   CHECK(cmd_count_on("cmd:update_buffer", mark, qa) == 1);
   shadow = shadow_of(res_a, &bytes);
   CHECK(shadow != NULL && bytes == 21u && shadow[0] == 1u);

   /* 交错：A 在 reserved_lock 内把块 0 改成 NULL 并记下"由 A 写表"
    * （d3d12_tile_map_apply 在锁内做的两件事），放锁之后、A 取提交锁写表之前，
    * B 提交一批。B 的入口不代写 A 的表：已映射改成 NULL 的块若由 B 代写，B 在等
    * GPU 栅栏时写表被拖后，A 此后的着色器读到旧值 1，把 NULL 访问判为全部映射。 */
   table = d3d12_reserved_mappings(res_of(res_a), &count);
   CHECK(table != NULL && count == 21u);
   if (table == NULL)
      return;
   AcquireSRWLockExclusive(&dev_tile.reserved_lock);
   saved = table[0];
   table[0].heap = NULL;
   table[0].heap_tile = 0u;
   d3d12_reserved_residency_mark_locked(res_of(res_a), qa);
   ReleaseSRWLockExclusive(&dev_tile.reserved_lock);
   mark = d3d12_fake_backend_cmd_call_count();
   active_queue = queue_q2;
   queue_execute();
   active_queue = queue_q;
   CHECK(cmd_count("cmd:update_buffer", mark) == 0);
   shadow = shadow_of(res_a, &bytes);
   CHECK(shadow != NULL && shadow[0] == 1u);

   /* A 写表：在 A 上交出，块 0 的字节变成 0。 */
   d3d12_queue_lock_submit((struct d3d12_queue *)queue_q);
   CHECK(d3d12_reserved_residency_flush(&dev_tile, (struct d3d12_queue *)queue_q,
                                        "test") == S_OK);
   d3d12_queue_unlock_submit((struct d3d12_queue *)queue_q);
   CHECK(cmd_count_on("cmd:update_buffer", mark, qa) == 1);
   CHECK(cmd_count_on("cmd:update_buffer", mark, qb) == 0);
   shadow = shadow_of(res_a, &bytes);
   CHECK(shadow != NULL && shadow[0] == 0u);

   /* 恢复块 0（堆的反向计数没有动过），仍由 A 写回 1。 */
   AcquireSRWLockExclusive(&dev_tile.reserved_lock);
   table[0] = saved;
   d3d12_reserved_residency_mark_locked(res_of(res_a), qa);
   ReleaseSRWLockExclusive(&dev_tile.reserved_lock);
   d3d12_queue_lock_submit((struct d3d12_queue *)queue_q);
   CHECK(d3d12_reserved_residency_flush(&dev_tile, (struct d3d12_queue *)queue_q,
                                        "test") == S_OK);
   d3d12_queue_unlock_submit((struct d3d12_queue *)queue_q);
   shadow = shadow_of(res_a, &bytes);
   CHECK(shadow != NULL && shadow[0] == 1u);

   /* B 把块 1 改成 NULL：写表在 B 上交出，A 上没有。 */
   mark = d3d12_fake_backend_cmd_call_count();
   active_queue = queue_q2;
   update_linear(res_a, 0u, 1u, 1u, NULL, 0u);
   active_queue = queue_q;
   CHECK(cmd_count_on("cmd:update_buffer", mark, qb) == 1);
   CHECK(cmd_count_on("cmd:update_buffer", mark, qa) == 0);
   shadow = shadow_of(res_a, &bytes);
   CHECK(shadow != NULL && shadow[1] == 0u);

   /* 记着由 A 写、A 随后被拆：表改为由下一条进入入口的队列写，不一直待写。 */
   AcquireSRWLockExclusive(&dev_tile.reserved_lock);
   saved = table[0];
   table[0].heap = NULL;
   table[0].heap_tile = 0u;
   d3d12_reserved_residency_mark_locked(res_of(res_a), qa);
   ReleaseSRWLockExclusive(&dev_tile.reserved_lock);
   queue_destroy_at(queue_q);
   mark = d3d12_fake_backend_cmd_call_count();
   active_queue = queue_q2;
   queue_execute();
   CHECK(cmd_count_on("cmd:update_buffer", mark, qb) == 1);
   shadow = shadow_of(res_a, &bytes);
   CHECK(shadow != NULL && shadow[0] == 0u);
   AcquireSRWLockExclusive(&dev_tile.reserved_lock);
   table[0] = saved;
   d3d12_reserved_residency_mark_locked(res_of(res_a), qb);
   ReleaseSRWLockExclusive(&dev_tile.reserved_lock);
   queue_execute();
   active_queue = queue_q;

   resource_destroy_at(res_a, NULL);
   resource_destroy_at(NULL, heap_a);
   queue_destroy_at(queue_q2);
   d3d12_fake_backend_set_distinct_queues(false);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   CHECK(d3d12_fake_backend_gone_queue_point_done_calls() == 0);
}

/* ---- 7. 驱动命令缓冲的复用 ------------------------------------------------- */

/* 零页清零（层级 2，带 UAV 标志的保留缓冲，有 NULL 块）每次提交都录一张驱动命令
 * 缓冲：上一张交出的点还没完成时另取一张（取用不带复用句柄），完成之后复用它。 */
static void
case_cmdbuf_reuse(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 buf = board_reserved_buffer_desc();
   const struct d3d12_fake_backend_cmd_call *acq;
   uint64_t last_point = 0u;
   int mark, n;

   set_tier("2");
   prepare();
   CHECK(queue_create() == S_OK);
   CHECK(reserved_create_at(res_a, &buf) == S_OK);

   /* 第一次：新取一张（复用句柄为空）。 */
   mark = d3d12_fake_backend_cmd_call_count();
   queue_execute();
   acq = last_acquire(mark, &n);
   CHECK(n == 1 && acq != NULL && acq->reuse == NULL);
   CHECK(cmd_count("cmd:fill_buffer", mark) == 1);
   for (int i = 0; i < d3d12_fake_backend_queue_call_count(); i++) {
      const struct d3d12_fake_backend_queue_call *q =
         d3d12_fake_backend_queue_call(i);

      if (q != NULL && strcmp(q->name, "queue:submit") == 0)
         last_point = q->point;
   }
   CHECK(last_point != 0u);

   /* 第二次：上一张的点（last_point）还没完成，不复用，另取一张。 */
   d3d12_fake_backend_set_completed_point(last_point - 1u);
   mark = d3d12_fake_backend_cmd_call_count();
   queue_execute();
   acq = last_acquire(mark, &n);
   CHECK(n == 1 && acq != NULL && acq->reuse == NULL);
   CHECK(cmd_count("cmd:fill_buffer", mark) == 1);

   /* 第三次：都已完成，复用已交出的那一张。 */
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   mark = d3d12_fake_backend_cmd_call_count();
   queue_execute();
   acq = last_acquire(mark, &n);
   CHECK(n == 1 && acq != NULL && acq->reuse != NULL);

   resource_destroy_at(res_a, NULL);
   queue_destroy();
   set_tier("1");
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

int
main(void)
{
   SetEnvironmentVariableA("RK_D3D12_TILED_TIER", "1");

   d3d12_log_set_sink(sink_collect, NULL);
   create_device();
   setup_table();

   case_pure();
   case_calc_expect();
   case_packed_and_buffer();
   case_aux();
   case_zero_clear();
   case_two_queues();
   case_cmdbuf_reuse();

   d3d12_device_destroy(make_device());
   CHECK(strstr(sink_buf, "unreleased after teardown: allocations=0, "
                          "contexts=0, sync objects=0") != NULL);
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);
   SetEnvironmentVariableA("RK_D3D12_TILED_TIER", NULL);

   printf("d3d12_tile_residency_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
