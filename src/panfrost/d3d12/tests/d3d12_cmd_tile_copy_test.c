/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 块拷贝（pfnCopyTiles）的单测（meson test，套件 d3d12 与 d3d12-tile；框架约定见
 * 模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 用例与单测清单逐条对应：
 *   1. 计划函数（d3d12_cmd_tile_copy_prepare）按 CopyTiles 的规则
 *      逐值断言：512×512 RGBA8 第 0 级方框 (1,2) 2×1、BufferStartOffsetInBytes
 *      131072 的两块（像素盒、缓冲偏移、行长 128 纹素即 512 字节、128 行）；
 *      200000 字节保留缓冲的 4 块，第 4 块长度 3392。
 *   2. 标志：按 WDK 头 d3d12umddi.h 的
 *      D3D12DDI_TILE_COPY_FLAGS 把 NONE（0）与 NO_HAZARD（0x1）、
 *      LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE（0x2）、
 *      SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER（0x4）各输入一遍；两个方向位都带
 *      （0x6）与未知位（0x8）拒绝。
 *   3. 拒绝：打包级的子资源、线性区域跨进打包块、4 倍采样（描述与块形状两种
 *      来源）、起点不是 65536 的整数倍、末块越过线性缓冲的 Width。
 *   4. 入口：经填表装好，在假后端上建保留纹理（512×512 RGBA8 3 级）、保留缓冲
 *      （开发板实测的 Width=200000 Flags=0x90 Layout=1）与提交缓冲。两个方向交给
 *      后端的区域、缓冲拷贝的偏移与截短、两次传输屏障（带 NO_HAZARD 时只有拷贝
 *      之后的一次），拒绝时不录命令并写原因（同一字段的不同原因各写一行），
 *      后端失败使列表进入出错态并经错误回调报一次。保留纹理按开发板实测的
 *      Layout=0 与 Layout=2 各建一次。
 */
// 文档：D12-TILE-COPY

#include "d3d12_adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_cmd_tile_copy.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_reserved.h"
#include "d3d12_resource.h"
#include "d3d12_tile_rules.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 日志收集器 ------------------------------------------------------------ */

static char sink_buf[64 * 1024];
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

/* ---- 1～3. 计划函数 -------------------------------------------------------- */

static D3D12DDIARG_CREATERESOURCE_0109
make_desc(D3D12DDI_RESOURCE_TYPE type, uint64_t width, uint32_t height,
          uint16_t mips, DXGI_FORMAT format, unsigned samples)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = type;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = mips;
   desc.Format = format;
   desc.SampleDesc.Count = samples;
   desc.Layout = type == D3D12DDI_RT_BUFFER
                    ? D3D12DDI_TL_ROW_MAJOR
                    : D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
   return desc;
}

/* 按规则头建块号空间：packed_mips 与每切片打包块数由用例给出（相当于 PanVK 的
 * mip 尾的回答）。 */
static int
make_space(const D3D12DDIARG_CREATERESOURCE_0109 *desc, uint32_t packed_mips,
           uint32_t packed_tiles, struct d3d12_tile_space *space)
{
   struct d3d12_tile_shape_info shape;
   struct d3d12_texture_rules_error err = { 0 };

   if (!d3d12_tile_shape(desc->Format, desc->SampleDesc.Count,
                         desc->ResourceType, &shape, &err))
      return 0;
   return d3d12_tile_space_init(desc, &shape, packed_mips, packed_tiles, space,
                                &err);
}

static void
case_plan_texture(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = make_desc(
      D3D12DDI_RT_TEXTURE2D, 512u, 512u, 3u, DXGI_FORMAT_R8G8B8A8_UNORM, 1u);
   struct d3d12_tile_space space;
   struct d3d12_tile_copy_item items[4];
   struct d3d12_cmd_tile_copy_plan plan;
   struct d3d12_texture_rules_error err = { 0 };
   const D3D12DDI_TILED_RESOURCE_COORDINATE c = { 1u, 2u, 0u, 0u };
   const D3D12DDI_TILE_REGION_SIZE s = { 2u, TRUE, 2u, 1u, 1u };

   CHECK(make_space(&desc, 0u, 0u, &space) == 1);

   /* tile0 x=128..255 y=256..383 offset 131072，tile1 x=256..383
    * offset 196608，行距 512 字节（128 纹素），128 行，每块 65536 字节。线性缓冲
    * 取 262144 字节，第二块正好到末尾。 */
   memset(&plan, 0, sizeof(plan));
   CHECK(d3d12_cmd_tile_copy_prepare(&desc, &space, &c, &s, 131072u, 262144u,
                                     D3D12DDI_TILE_COPY_FLAG_NONE, items, 4u,
                                     &plan, &err) == 1);
   CHECK(plan.count == 2u && plan.items == items);
   CHECK(!plan.to_resource && !plan.no_hazard && !plan.is_buffer);
   CHECK(plan.aspect == D3D12_IMAGE_ASPECT_COLOR);
   CHECK(plan.row_length == 128u && plan.image_height == 128u);
   CHECK(items[0].x == 128u && items[0].y == 256u);
   CHECK(items[0].width == 128u && items[0].height == 128u);
   CHECK(items[0].buffer_offset == 131072u);
   CHECK(items[0].buffer_row_pitch == 512u && items[0].rows == 128u);
   CHECK(items[0].valid_bytes == 65536u);
   CHECK(items[1].x == 256u && items[1].y == 256u);
   CHECK(items[1].buffer_offset == 196608u);
   CHECK(items[0].subresource == 0u && items[1].subresource == 0u);

   /* 末块越过线性缓冲的 Width 一字节时拒绝。 */
   CHECK(d3d12_cmd_tile_copy_prepare(&desc, &space, &c, &s, 131072u, 262143u,
                                     D3D12DDI_TILE_COPY_FLAG_NONE, items, 4u,
                                     &plan, &err) == 0);
   CHECK(err.field != NULL &&
         strcmp(err.field, "BufferStartOffsetInBytes") == 0 &&
         err.value == 131072u);

   /* 起点不是 65536 的整数倍时拒绝。 */
   CHECK(d3d12_cmd_tile_copy_prepare(&desc, &space, &c, &s, 4096u, 1u << 20,
                                     D3D12DDI_TILE_COPY_FLAG_NONE, items, 4u,
                                     &plan, &err) == 0);
   CHECK(err.field != NULL &&
         strcmp(err.field, "BufferStartOffsetInBytes") == 0 &&
         err.value == 4096u);

   /* 带深度模板标志的保留纹理取深度 aspect。 */
   desc.Format = DXGI_FORMAT_R32_FLOAT;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   CHECK(make_space(&desc, 0u, 0u, &space) == 1);
   CHECK(d3d12_cmd_tile_copy_prepare(&desc, &space, &c, &s, 131072u, 262144u,
                                     D3D12DDI_TILE_COPY_FLAG_NONE, items, 4u,
                                     &plan, &err) == 1);
   CHECK(plan.aspect == D3D12_IMAGE_ASPECT_DEPTH);
}

/* 标志：按 WDK 头的四个取值各一遍，两个方向位都带与未知位拒绝。 */
static void
case_plan_flags(void)
{
   static const struct {
      unsigned flags;
      int ok;
      bool to_resource;
      bool no_hazard;
   } table[] = {
      { 0x0u, 1, false, false }, /* D3D12DDI_TILE_COPY_FLAG_NONE */
      { 0x1u, 1, false, true },  /* NO_HAZARD：方向位都不带，按读出 */
      { 0x2u, 1, true, false },  /* LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE */
      { 0x4u, 1, false, false }, /* SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER */
      { 0x3u, 1, true, true },
      { 0x5u, 1, false, true },
      { 0x6u, 0, false, false }, /* 两个方向位都带 */
      { 0x8u, 0, false, false }, /* 未知位 */
   };
   D3D12DDIARG_CREATERESOURCE_0109 desc = make_desc(
      D3D12DDI_RT_TEXTURE2D, 512u, 512u, 3u, DXGI_FORMAT_R8G8B8A8_UNORM, 1u);
   struct d3d12_tile_space space;
   struct d3d12_tile_copy_item items[4];
   const D3D12DDI_TILED_RESOURCE_COORDINATE c = { 0u, 0u, 0u, 0u };
   const D3D12DDI_TILE_REGION_SIZE s = { 1u, FALSE, 0u, 0u, 0u };

   CHECK(make_space(&desc, 0u, 0u, &space) == 1);
   for (unsigned i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      struct d3d12_cmd_tile_copy_plan plan;
      struct d3d12_texture_rules_error err = { 0 };
      const int ok = d3d12_cmd_tile_copy_prepare(
         &desc, &space, &c, &s, 0u, 65536u,
         (D3D12DDI_TILE_COPY_FLAGS)table[i].flags, items, 4u, &plan, &err);

      CHECK(ok == table[i].ok);
      if (ok) {
         CHECK(plan.to_resource == table[i].to_resource);
         CHECK(plan.no_hazard == table[i].no_hazard);
      } else {
         CHECK(err.field != NULL && strcmp(err.field, "Flags") == 0 &&
               err.value == table[i].flags);
      }
   }
}

static void
case_plan_buffer(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = make_desc(
      D3D12DDI_RT_BUFFER, 200000u, 1u, 1u, DXGI_FORMAT_UNKNOWN, 1u);
   struct d3d12_tile_space space;
   struct d3d12_tile_copy_item items[4];
   struct d3d12_cmd_tile_copy_plan plan;
   struct d3d12_texture_rules_error err = { 0 };
   const D3D12DDI_TILED_RESOURCE_COORDINATE c = { 0u, 0u, 0u, 0u };
   const D3D12DDI_TILE_REGION_SIZE s = { 4u, FALSE, 0u, 0u, 0u };

   CHECK(make_space(&desc, 0u, 0u, &space) == 1);
   CHECK(space.total_tiles == 4u);
   /* 末块只有 3392 字节：线性缓冲 3 × 65536 + 3392 字节即够。 */
   CHECK(d3d12_cmd_tile_copy_prepare(
            &desc, &space, &c, &s, 0u, 3u * 65536u + 3392u,
            D3D12DDI_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE,
            items, 4u, &plan, &err) == 1);
   CHECK(plan.is_buffer && plan.to_resource && plan.count == 4u);
   CHECK(plan.row_length == 0u && plan.image_height == 0u);
   for (unsigned i = 0; i < 3u; i++) {
      CHECK(items[i].valid_bytes == 65536u);
      CHECK(items[i].resource_byte_offset == (uint64_t)i * 65536u);
      CHECK(items[i].buffer_offset == (uint64_t)i * 65536u);
   }
   CHECK(items[3].valid_bytes == 3392u);
   CHECK(items[3].resource_byte_offset == 196608u);
   CHECK(d3d12_cmd_tile_copy_prepare(&desc, &space, &c, &s, 0u,
                                     3u * 65536u + 3391u,
                                     D3D12DDI_TILE_COPY_FLAG_NONE, items, 4u,
                                     &plan, &err) == 0);
}

/* 打包块与多重采样的拒绝。 */
static void
case_plan_rejects(void)
{
   /* 300×200 RGBA8 9 级：第 0 级 3×2 块是标准级，第 1 级起 8 级打包、每切片
    * 1 块（与 d3d12_tile_rules_test 同一形状）。 */
   D3D12DDIARG_CREATERESOURCE_0109 desc = make_desc(
      D3D12DDI_RT_TEXTURE2D, 300u, 200u, 9u, DXGI_FORMAT_R8G8B8A8_UNORM, 1u);
   struct d3d12_tile_space space;
   struct d3d12_tile_copy_item items[8];
   struct d3d12_cmd_tile_copy_plan plan;
   struct d3d12_texture_rules_error err = { 0 };

   CHECK(make_space(&desc, 8u, 1u, &space) == 1);
   CHECK(space.standard_tiles_per_slice == 6u);
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE c = { 0u, 0u, 0u, 1u };
      const D3D12DDI_TILE_REGION_SIZE s = { 1u, FALSE, 0u, 0u, 0u };

      CHECK(d3d12_cmd_tile_copy_prepare(&desc, &space, &c, &s, 0u, 1u << 20,
                                        D3D12DDI_TILE_COPY_FLAG_NONE, items, 8u,
                                        &plan, &err) == 0);
      CHECK(err.field != NULL && strcmp(err.field, "Subresource") == 0);
   }
   {
      /* 从第 0 级起线性取 7 块，第 7 块落进打包段。 */
      const D3D12DDI_TILED_RESOURCE_COORDINATE c = { 0u, 0u, 0u, 0u };
      const D3D12DDI_TILE_REGION_SIZE s = { 7u, FALSE, 0u, 0u, 0u };

      CHECK(d3d12_cmd_tile_copy_prepare(&desc, &space, &c, &s, 0u, 1u << 20,
                                        D3D12DDI_TILE_COPY_FLAG_NONE, items, 8u,
                                        &plan, &err) == 0);
      CHECK(err.field != NULL && strcmp(err.field, "NumTiles") == 0 &&
            err.value == 7u);
   }

   /* 4 倍采样：描述的 SampleDesc.Count 为 4，块形状按 4 倍采样（宽高各减半）。 */
   desc = make_desc(D3D12DDI_RT_TEXTURE2D, 512u, 512u, 1u,
                    DXGI_FORMAT_R8G8B8A8_UNORM, 4u);
   CHECK(make_space(&desc, 0u, 0u, &space) == 1);
   CHECK(space.shape.samples == 4u);
   {
      const D3D12DDI_TILED_RESOURCE_COORDINATE c = { 0u, 0u, 0u, 0u };
      const D3D12DDI_TILE_REGION_SIZE s = { 1u, FALSE, 0u, 0u, 0u };

      CHECK(d3d12_cmd_tile_copy_prepare(&desc, &space, &c, &s, 0u, 1u << 20,
                                        D3D12DDI_TILE_COPY_FLAG_NONE, items, 8u,
                                        &plan, &err) == 0);
      CHECK(err.field != NULL && strcmp(err.field, "SampleDesc.Count") == 0 &&
            err.value == 4u);
      /* 只有块形状带 4 倍采样（描述被改回 1）同样拒绝。 */
      desc.SampleDesc.Count = 1u;
      CHECK(d3d12_cmd_tile_copy_prepare(&desc, &space, &c, &s, 0u, 1u << 20,
                                        D3D12DDI_TILE_COPY_FLAG_NONE, items, 8u,
                                        &plan, &err) == 0);
      CHECK(err.field != NULL && strcmp(err.field, "SampleDesc.Count") == 0);
   }
}

/* ---- 4. 入口 --------------------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_tile;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_table;

/* 运行时给的资源私有内存（与 d3d12_reserved_test 同一口径，768 字节并核对
 * 够用）：保留纹理、保留缓冲、提交缓冲与它的堆。 */
static uint64_t res_tex[96];
static uint64_t res_buf[96];
static uint64_t res_linear[96];
static uint64_t heap_linear[96];

static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[320];

#define LINEAR_BYTES (4u * 65536u)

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
   struct d3d12_ddi_tables tables;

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
   /* 假运行时的适配器句柄不是驱动的适配器对象（与 d3d12_reserved_test 同一取法）。 */
   dev_tile.adapter = NULL;
   dev_tile.arch_funcs = d3d12_arch_get(D3D12_ARCH_V10);

   memset(&core_table, 0, sizeof(core_table));
   memset(&cl_table, 0, sizeof(cl_table));
   memset(&queue_table, 0, sizeof(queue_table));
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core_table;
   tables.command_list = &cl_table;
   tables.command_queue = &queue_table;
   d3d12_ddi_area_queues(&tables);
   d3d12_ddi_area_memory(&tables);
   d3d12_ddi_area_textures(&tables);
   d3d12_ddi_area_command_lists(&tables);
   CHECK(d3d12_resource_private_size() <= sizeof(res_tex));
   CHECK(cl_table.pfnCopyTiles == d3d12_cmd_list_copy_tiles);
}

static const D3D12DDI_CLEAR_VALUES clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
};

/* 保留资源的建立：堆描述、hHeap、hRTHeap 与基资源都为空（开发板实测）。 */
static HRESULT
create_reserved_at(uint64_t *mem, const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(mem, 0, sizeof(res_tex));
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
destroy_resource_at(uint64_t *mem, uint64_t *heap)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap;
   hResource.pDrvPrivate = mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 提交缓冲（先建堆、再在偏移 0 上建缓冲），作线性缓冲。 */
static HRESULT
create_linear_buffer(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_linear, 0, sizeof(heap_linear));
   memset(res_linear, 0, sizeof(res_linear));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = LINEAR_BYTES;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   desc = make_desc(D3D12DDI_RT_BUFFER, LINEAR_BYTES, 1u, 1u,
                    DXGI_FORMAT_UNKNOWN, 1u);
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_linear;
   hRTHeap.handle = (void *)(uintptr_t)0x40000741u;
   hResource.pDrvPrivate = res_linear;
   return core_table.pfnCreateHeapAndResource(make_device(), &heap_desc, hHeap,
                                             hRTHeap, &desc, &clear_values,
                                             session, hResource);
}

static void
begin_recording(void)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args;
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 rec_args;
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 list_args;
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(&pool_args, 0, sizeof(pool_args));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   CHECK(core_table.pfnCreateCommandPool(make_device(), &pool_args, hPool) ==
         S_OK);
   memset(&rec_args, 0, sizeof(rec_args));
   rec_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   CHECK(core_table.pfnCreateCommandRecorder(make_device(), &rec_args,
                                             hRecorder) == S_OK);
   core_table.pfnCommandRecorderSetCommandPoolAsTarget(make_device(),
                                                       hRecorder, hPool);
   memset(&list_args, 0, sizeof(list_args));
   list_args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   list_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   list_args.ID = 1;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   CHECK(core_table.pfnCreateCommandList(make_device(), &list_args, hList,
                                         hRTList) == S_OK);
   memset(&reset, 0, sizeof(reset));
   reset.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   cl_table.pfnResetCommandList(hList, &reset);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   sink_reset();
}

static void
end_recording(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   core_table.pfnDestroyCommandList(make_device(), hList);
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   core_table.pfnDestroyCommandRecorder(make_device(), hRecorder);
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   core_table.pfnDestroyCommandPool(make_device(), hPool);
}

static D3D12DDI_HCOMMANDLIST
list_handle(void)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   return hList;
}

static int
count_cmd(const char *name)
{
   int n = 0;

   for (int i = 0; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c != NULL && strcmp(c->name, name) == 0)
         n++;
   }
   return n;
}

static int
count_draw(const char *name)
{
   int n = 0;

   for (int i = 0; i < d3d12_fake_backend_draw_call_count(); i++) {
      const struct d3d12_fake_backend_draw_call *c =
         d3d12_fake_backend_draw_call(i);

      if (c != NULL && strcmp(c->name, name) == 0)
         n++;
   }
   return n;
}

static const struct d3d12_fake_backend_draw_call *
last_draw(const char *name)
{
   for (int i = d3d12_fake_backend_draw_call_count() - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_draw_call *c =
         d3d12_fake_backend_draw_call(i);

      if (c != NULL && strcmp(c->name, name) == 0)
         return c;
   }
   return NULL;
}

/* 第 n 个（从 0 起）名为 name 的录制调用。 */
static const struct d3d12_fake_backend_cmd_call *
nth_cmd(const char *name, int n)
{
   for (int i = 0; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c != NULL && strcmp(c->name, name) == 0 && n-- == 0)
         return c;
   }
   return NULL;
}

static void
prepare(void)
{
   d3d12_fake_backend_reset();
   /* 零页的内嵌堆要映射一次并清成 0：打开可写映射（与 d3d12_reserved_test 同）。 */
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   sink_reset();
}

/* 列表错误回调（pfnSetCommandListErrorCb）收到的错误条数：记录里 hr 非 S_OK
 * 的项（选表回调的记录 table 非空、hr 为 S_OK，不计入）。 */
static int
list_error_count(void)
{
   int n = d3d12_fake_rt_cmdlist_count(&rt);
   int count = 0;

   for (int i = 0; i < n; i++) {
      const struct d3d12_fake_rt_cmdlist_cb *rec = d3d12_fake_rt_cmdlist(&rt, i);

      if (rec != NULL && rec->table == NULL && rec->hr != S_OK)
         count++;
   }
   return count;
}

/* 保留纹理的入口用例。layout 是建立时交下的 Layout：运行时交 0（未指定）与 2
 * （64KB_TILE_UNDEFINED_SWIZZLE）两种取值都是开发板实测，各建一次。 */
static void
case_entry_texture(D3D12DDI_TEXTURE_LAYOUT layout)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = make_desc(
      D3D12DDI_RT_TEXTURE2D, 512u, 512u, 3u, DXGI_FORMAT_R8G8B8A8_UNORM, 1u);
   const struct d3d12_resource *tex = (const struct d3d12_resource *)res_tex;
   const D3D12DDI_TILED_RESOURCE_COORDINATE c = { 1u, 2u, 0u, 0u };
   const D3D12DDI_TILE_REGION_SIZE s = { 2u, TRUE, 2u, 1u, 1u };
   const D3D12DDI_HRESOURCE hTex = { res_tex }, hLinear = { res_linear };
   const struct d3d12_fake_backend_draw_call *draw;
   const struct d3d12_fake_backend_cmd_call *bar;
   void *linear_buffer;
   uint64_t linear_base = 0u;

   prepare();
   /* PanVK 对 512×512 RGBA8 3 级的稀疏布局：mip 尾从第 2 级起，偏移等于规则算出
    * 的第 2 级起始块号 20（16 + 4）× 64 KiB，尾 64 KiB、每切片 1 块（与
    * d3d12_reserved_test 同一回答）。 */
   {
      const struct d3d12_sparse_image_layout layout = {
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
   /* 运行时在建立入口上交的 Flags=0x10（开发板实测）。 */
   desc.Layout = layout;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x10u;
   CHECK(create_reserved_at(res_tex, &desc) == S_OK);
   CHECK(d3d12_reserved_is(tex) && tex->texture.image != NULL);
   CHECK(create_linear_buffer() == S_OK);
   linear_buffer = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)res_linear, &linear_base);
   CHECK(linear_buffer != NULL);

   begin_recording();

   /* 读出（Flags=NONE）：一次图像到缓冲，两个区域，前后各一次屏障。 */
   cl_table.pfnCopyTiles(list_handle(), hTex, &c, &s, hLinear, 131072u,
                         D3D12DDI_TILE_COPY_FLAG_NONE);
   CHECK(sink_contains("pfnCopyTiles: args: cmdlist="));
   CHECK(sink_contains("coord=(1,2,0,sub=0) size=(tiles=2,box=1,2x1x1)"));
   CHECK(sink_contains("buffer_offset=131072 flags=0x0"));
   CHECK(count_draw("draw:copy_image_to_buffer") == 1);
   draw = last_draw("draw:copy_image_to_buffer");
   CHECK(draw != NULL && draw->copy_src_image == tex->texture.image);
   CHECK(draw != NULL && draw->copy_buffer == linear_buffer);
   CHECK(draw != NULL && draw->copy_region_count == 2u);
   if (draw != NULL) {
      const struct d3d12_fake_backend_copy_region *r0 = &draw->copy_regions[0];
      const struct d3d12_fake_backend_copy_region *r1 = &draw->copy_regions[1];

      CHECK(r0->buffer_offset == linear_base + 131072u);
      CHECK(r0->row_length == 128u && r0->image_height == 128u);
      CHECK(r0->aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(r0->mip_level == 0u && r0->base_layer == 0u &&
            r0->layer_count == 1u);
      CHECK(r0->offset[0] == 128 && r0->offset[1] == 256 && r0->offset[2] == 0);
      CHECK(r0->extent[0] == 128u && r0->extent[1] == 128u &&
            r0->extent[2] == 1u);
      CHECK(r1->buffer_offset == linear_base + 196608u);
      CHECK(r1->offset[0] == 256 && r1->offset[1] == 256);
   }
   CHECK(count_cmd("cmd:barrier") == 2);
   bar = nth_cmd("cmd:barrier", 0);
   CHECK(bar != NULL && bar->src_stages == D3D12_CMD_STAGE_COPY &&
         bar->src_access == D3D12_CMD_ACCESS_TRANSFER_WRITE &&
         bar->dst_stages == D3D12_CMD_STAGE_COPY &&
         bar->dst_access == (D3D12_CMD_ACCESS_TRANSFER_READ |
                             D3D12_CMD_ACCESS_TRANSFER_WRITE));

   /* NO_HAZARD：只有拷贝之后的一次屏障。 */
   d3d12_fake_backend_clear_steps();
   cl_table.pfnCopyTiles(list_handle(), hTex, &c, &s, hLinear, 131072u,
                         D3D12DDI_TILE_COPY_FLAG_NO_HAZARD);
   CHECK(count_draw("draw:copy_image_to_buffer") == 1);
   CHECK(count_cmd("cmd:barrier") == 1);

   /* 显式读出方向（0x4）与写入方向（0x2）。 */
   d3d12_fake_backend_clear_steps();
   cl_table.pfnCopyTiles(
      list_handle(), hTex, &c, &s, hLinear, 0u,
      D3D12DDI_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER);
   CHECK(count_draw("draw:copy_image_to_buffer") == 1);
   d3d12_fake_backend_clear_steps();
   cl_table.pfnCopyTiles(
      list_handle(), hTex, &c, &s, hLinear, 65536u,
      D3D12DDI_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE);
   CHECK(count_draw("draw:copy_image_to_buffer") == 0);
   CHECK(count_draw("draw:copy_buffer_to_image") == 1);
   draw = last_draw("draw:copy_buffer_to_image");
   CHECK(draw != NULL && draw->copy_dst_image == tex->texture.image &&
         draw->copy_buffer == linear_buffer && draw->copy_region_count == 2u);
   CHECK(draw != NULL &&
         draw->copy_regions[0].buffer_offset == linear_base + 65536u);
   CHECK(count_cmd("cmd:barrier") == 2);

   /* 计划被拒：同一列表上先后触发同一字段的两种原因，中间不清日志登记，两种
    * 原因各写一行，都不录命令。Flags：两个方向位都带（0x6）、未知位（0x8）；
    * BufferStartOffsetInBytes：不是 65536 的整数倍（1000）、末块越过线性缓冲
    * （起点 196608 加两块超出 262144 字节）。同一原因再触发一次不再写。 */
   d3d12_fake_backend_clear_steps();
   sink_reset();
   cl_table.pfnCopyTiles(list_handle(), hTex, &c, &s, hLinear, 0u,
                         (D3D12DDI_TILE_COPY_FLAGS)0x6u);
   cl_table.pfnCopyTiles(list_handle(), hTex, &c, &s, hLinear, 0u,
                         (D3D12DDI_TILE_COPY_FLAGS)0x8u);
   cl_table.pfnCopyTiles(list_handle(), hTex, &c, &s, hLinear, 1000u,
                         D3D12DDI_TILE_COPY_FLAG_NONE);
   cl_table.pfnCopyTiles(list_handle(), hTex, &c, &s, hLinear, 196608u,
                         D3D12DDI_TILE_COPY_FLAG_NONE);
   CHECK(count_draw("draw:copy_image_to_buffer") == 0 &&
         count_draw("draw:copy_buffer_to_image") == 0);
   CHECK(count_cmd("cmd:barrier") == 0);
   CHECK(sink_contains("Flags=0x6: Flags=6 combines mutually exclusive copy "
                       "direction flags"));
   CHECK(sink_contains("Flags=0x8: Flags=8 contains unknown tile copy flag "
                       "bits"));
   CHECK(sink_contains("BufferStartOffsetInBytes=1000 BufferStartOffsetInBytes "
                       "must be a multiple of 65536"));
   CHECK(sink_contains("ends beyond the linear buffer Width"));
   {
      const size_t len = sink_len;

      cl_table.pfnCopyTiles(list_handle(), hTex, &c, &s, hLinear, 0u,
                            (D3D12DDI_TILE_COPY_FLAGS)0x8u);
      CHECK(sink_len == len);
   }

   /* 两端类型不对：资源一侧给提交缓冲、线性一侧给保留纹理。 */
   d3d12_fake_backend_clear_steps();
   sink_reset();
   cl_table.pfnCopyTiles(list_handle(), hLinear, &c, &s, hLinear, 0u,
                         D3D12DDI_TILE_COPY_FLAG_NONE);
   CHECK(sink_contains("is not a reserved (tiled) resource"));
   cl_table.pfnCopyTiles(list_handle(), hTex, &c, &s, hTex, 0u,
                         D3D12DDI_TILE_COPY_FLAG_NONE);
   CHECK(sink_contains("ResourceType=3 is not a buffer"));
   cl_table.pfnCopyTiles(list_handle(), hTex, NULL, &s, hLinear, 0u,
                         D3D12DDI_TILE_COPY_FLAG_NONE);
   CHECK(sink_contains("a region pointer is NULL"));
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 后端失败：列表进入出错态，经 pfnSetCommandListErrorCb 报 E_FAIL 正好一次；
    * 再失败一次不重报。 */
   CHECK(list_error_count() == 0);
   d3d12_fake_backend_fail_cmd_copy_image_to_buffer(E_FAIL);
   cl_table.pfnCopyTiles(list_handle(), hTex, &c, &s, hLinear, 0u,
                         D3D12DDI_TILE_COPY_FLAG_NONE);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(list_error_count() == 1);
   if (list_error_count() == 1) {
      const struct d3d12_fake_rt_cmdlist_cb *rec =
         d3d12_fake_rt_cmdlist(&rt, d3d12_fake_rt_cmdlist_count(&rt) - 1);

      CHECK(rec != NULL && rec->hr == E_FAIL);
   }
   cl_table.pfnCopyTiles(list_handle(), hTex, &c, &s, hLinear, 0u,
                         D3D12DDI_TILE_COPY_FLAG_NONE);
   CHECK(list_error_count() == 1);
   d3d12_fake_backend_fail_cmd_copy_image_to_buffer(S_OK);

   end_recording();
   destroy_resource_at(res_linear, heap_linear);
   destroy_resource_at(res_tex, NULL);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

static void
case_entry_buffer(void)
{
   /* 开发板实测的保留缓冲入参：ResourceType=1 Width=200000 Flags=0x90 Layout=1。 */
   D3D12DDIARG_CREATERESOURCE_0109 desc = make_desc(
      D3D12DDI_RT_BUFFER, 200000u, 1u, 1u, DXGI_FORMAT_UNKNOWN, 1u);
   const D3D12DDI_TILED_RESOURCE_COORDINATE c = { 0u, 0u, 0u, 0u };
   const D3D12DDI_TILE_REGION_SIZE s = { 4u, FALSE, 0u, 0u, 0u };
   const D3D12DDI_HRESOURCE hBuf = { res_buf }, hLinear = { res_linear };
   const struct d3d12_fake_backend_cmd_call *copy;
   void *object, *linear_buffer;
   uint64_t object_base = 1u, linear_base = 0u;

   prepare();
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x90u;
   CHECK(create_reserved_at(res_buf, &desc) == S_OK);
   object = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)res_buf, &object_base);
   CHECK(object != NULL && object_base == 0u);
   CHECK(create_linear_buffer() == S_OK);
   linear_buffer = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)res_linear, &linear_base);
   CHECK(linear_buffer != NULL);

   begin_recording();

   /* 读出：4 次缓冲拷贝，第 4 次截到 3392 字节。 */
   cl_table.pfnCopyTiles(list_handle(), hBuf, &c, &s, hLinear, 0u,
                         D3D12DDI_TILE_COPY_FLAG_NONE);
   CHECK(count_cmd("cmd:copy_buffer") == 4);
   for (int i = 0; i < 4; i++) {
      copy = nth_cmd("cmd:copy_buffer", i);
      CHECK(copy != NULL && copy->dst_buffer == linear_buffer &&
            copy->src_buffer == object);
      CHECK(copy != NULL &&
            copy->dst_offset == linear_base + (uint64_t)i * 65536u &&
            copy->src_offset == (uint64_t)i * 65536u);
      CHECK(copy != NULL && copy->size == (i < 3 ? 65536u : 3392u));
   }
   CHECK(count_cmd("cmd:barrier") == 2);

   /* 写入（0x2 加 NO_HAZARD）：目的是保留缓冲，只有拷贝之后的一次屏障。 */
   d3d12_fake_backend_clear_steps();
   cl_table.pfnCopyTiles(
      list_handle(), hBuf, &c, &s, hLinear, 0u,
      (D3D12DDI_TILE_COPY_FLAGS)(
         D3D12DDI_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE |
         D3D12DDI_TILE_COPY_FLAG_NO_HAZARD));
   CHECK(count_cmd("cmd:copy_buffer") == 4);
   copy = nth_cmd("cmd:copy_buffer", 3);
   CHECK(copy != NULL && copy->dst_buffer == object &&
         copy->src_buffer == linear_buffer && copy->dst_offset == 196608u &&
         copy->src_offset == linear_base + 196608u && copy->size == 3392u);
   CHECK(count_cmd("cmd:barrier") == 1);

   /* 起点 65536：第 4 块末端 65536 + 196608 + 3392 越过 262144 字节。 */
   d3d12_fake_backend_clear_steps();
   sink_reset();
   cl_table.pfnCopyTiles(list_handle(), hBuf, &c, &s, hLinear, 65536u,
                         D3D12DDI_TILE_COPY_FLAG_NONE);
   CHECK(count_cmd("cmd:copy_buffer") == 0);
   CHECK(sink_contains("ends beyond the linear buffer Width"));

   end_recording();
   destroy_resource_at(res_linear, heap_linear);
   destroy_resource_at(res_buf, NULL);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

int
main(void)
{
   /* 保留资源只在层级不为 0 时建立。 */
   SetEnvironmentVariableA("RK_D3D12_TILED_TIER", "1");
   d3d12_log_set_sink(sink_collect, NULL);

   case_plan_texture();
   case_plan_flags();
   case_plan_buffer();
   case_plan_rejects();

   create_device();
   case_entry_texture(D3D12DDI_TL_UNDEFINED);
   case_entry_texture(D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE);
   case_entry_buffer();
   d3d12_device_destroy(make_device());
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);
   SetEnvironmentVariableA("RK_D3D12_TILED_TIER", NULL);

   printf("d3d12_cmd_tile_copy_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
