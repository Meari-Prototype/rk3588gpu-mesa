/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 纹理拷贝入口 pfnCopyTextureRegion 的单测（meson test，套件 d3d12，名称
 * D12-DRAW-TCOPY；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_command_lists 装进命令列表表之后调用，与运行时走
 * 的是同一条路。设备、纹理、缓冲、池、录制器与列表都用假后端与假运行时建出；
 * 适配器用假运行时打开并经 pfnFillDDITable 记下 0 号命令列表表的句柄。
 *
 * 用例与模块文档 rk3588gpu-win/docs/d3d12/draw/texture-copy/ 的"电脑上的检查"逐条对应：
 *   1. 按区填表：pfnCopyTextureRegion 装进下标 10；未实现的解析入口保持空。
 *   2. 物理足迹：R8G8B8A8_UNORM 64×64、行距 256、片距 16384，整张拷贝。
 *   3. 虚拟足迹：同一形状的 Virtual* 与 Physical*，区域与物理足迹相同。
 *   4. 方框：8,8 到 24,24，源方框只进图像偏移，缓冲偏移是足迹起点。
 *   5. mip 与层：子资源 1、4 与末个 7 的 mip 尺寸与层号。
 *   6. BC 的边缘块：BC1_UNORM 的 mip 5 是 2×2，方框在 mip 边缘不满一块；
 *      BC1 16×16 拷到缓冲末尾，末字节按块行数算；开发板实测的 BC1 64×64 足迹
 *      （Physical* 按纹素 64×64、行距 256、片距 4096）整张录下。
 *   7. 按行拆段：R32G32B32_FLOAT 65×4、行距 1024 不能被 12 整除，四段各一行；
 *      三维 65×4×3 带 z 偏移按（片, 行）展开成四段。
 *   8. 深度模板两个平面：D24_UNORM_S8_UINT 的平面 0 深度、平面 1 模板。
 *   9. 单平面深度：D32_FLOAT 按深度面。
 *   10. 目的坐标按纹素计入缓冲偏移；拒绝：空放置、源不是纹理、目的不是缓冲、
 *       子资源越界、布局数据为空、方框为空与越界、格式没有块、行距不够、缓冲
 *       偏移不对齐、缓冲区间不够、32 位子资源上限。
 *   11. 采样器反馈图：任一端是反馈图时整次调用写原因跳过（三种组合各一次），
 *       不录命令、不进入出错态。
 *   12. 渲染通道：开着的通道在拷贝之前结束（经公共解析）。
 *   13. 状态门、后端缺失与后端失败：各写原因、不录命令、进入出错态并报一次。
 *   14. 命令缓冲正常结束：拷一次之后关闭列表，状态是已关闭、后端最后一条是
 *       cmd:cmdbuf_end。
 *   15. 生命周期：全部对象拆掉之后分配数回到基线。
 *   16. 深度与颜色之间：D32_FLOAT 与 R32_FLOAT 互拷各录一个区域（maintenance8
 *       启用时）；模板平面到 R32_FLOAT、maintenance8 未启用时写原因跳过。
 */
// 文档：D12-DRAW-TCOPY

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_resource.h"

static const struct d3d12_policy_input accept_input = {
   "d3d12cmdtcopytest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
   NULL, NULL, NULL, NULL,
};
static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };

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
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* ---- 设备、适配器与表 ------------------------------------------------------ */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_fill_target;
static D3D12DDIARG_OPENADAPTER open_args;

static UINT baseline_allocations;

static uint64_t list_mem[320];
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];

#define TEST_RT_RESOURCE 0x40000741u
#define TEST_IMAGE_SIZE 65536ull

static const D3D12DDI_CLEAR_VALUES board_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

/* 纹理与缓冲的运行时私有内存。 */
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t color_heap[64], color_res[96];
static uint64_t bc_heap[64], bc_res[96];
static uint64_t rgb_heap[64], rgb_res[96];
static uint64_t rgb3d_heap[64], rgb3d_res[96];
static uint64_t d24_heap[64], d24_res[96];
static uint64_t d32_heap[64], d32_res[96];
static uint64_t r32f_heap[64], r32f_res[96];
static uint64_t buf_heap[64], buf_res[96];
static uint64_t zero_res[64];

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev_mem;
   return hDevice;
}

static void
create_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HRTTABLE hrt_table;
   struct d3d12_device_live_counts live;

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();

   memset(&open_args, 0, sizeof(open_args));
   if (FAILED(d3d12_fake_rt_open(&rt, &open_args))) {
      fprintf(stderr, "FAIL: cannot open the test adapter\n");
      fails++;
      return;
   }

   memset(&hrt_table, 0, sizeof(hrt_table));
   hrt_table.handle = (void *)0xA11CE5u;
   {
      HRESULT hr = rt.funcs.pfnFillDDITable(
         open_args.hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
         &cl_fill_target, sizeof(cl_fill_target), 0, hrt_table);

      if (FAILED(hr)) {
         fprintf(stderr, "FAIL: cannot fill the command list table\n");
         fails++;
      }
   }

   memset(&dev_mem, 0, sizeof(dev_mem));
   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   if (FAILED(d3d12_device_create(open_args.hAdapter, &args))) {
      fprintf(stderr, "FAIL: cannot create the test device\n");
      fails++;
   }
   d3d12_device_live_objects(&dev_mem, &live);
   baseline_allocations = live.allocations;
}

static void
destroy_device(void)
{
   D3D12DDI_HDEVICE hDevice = make_device();

   d3d12_device_destroy(hDevice);
   rt.funcs.pfnCloseAdapter(open_args.hAdapter);
}

static void
setup_table(void)
{
   struct d3d12_ddi_tables table_list;

   memset(&core_table, 0, sizeof(core_table));
   memset(&cl_table, 0, sizeof(cl_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   table_list.command_list = &cl_table;
   d3d12_ddi_area_memory(&table_list);
   d3d12_ddi_area_descriptors(&table_list);
   d3d12_ddi_area_command_lists(&table_list);
}

/* ---- 纹理与缓冲 ------------------------------------------------------------ */

static D3D12DDIARG_CREATERESOURCE_0109
texture_desc(DXGI_FORMAT format, UINT width, UINT height, UINT16 depth_or_array,
             UINT16 mips, D3D12DDI_RESOURCE_FLAGS_0003 flags)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = depth_or_array;
   desc.MipLevels = mips;
   desc.Format = format;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = flags;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   return desc;
}

static HRESULT
create_texture(uint64_t *heap_mem, uint64_t *res_mem,
               D3D12DDIARG_CREATERESOURCE_0109 desc,
               D3D12DDI_HEAP_FLAGS heap_flags)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, 64 * sizeof(uint64_t));
   memset(res_mem, 0, 64 * sizeof(uint64_t));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = TEST_IMAGE_SIZE;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = heap_flags;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)(uintptr_t)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &desc, &board_clear_values,
      session, hResource);
}

static void
destroy_texture(uint64_t *heap_mem, uint64_t *res_mem)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = res_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

static HRESULT
create_buffer(uint64_t *heap_mem, uint64_t *res_mem, UINT64 width)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, 64 * sizeof(uint64_t));
   memset(res_mem, 0, 64 * sizeof(uint64_t));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 65536;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_BUFFER;
   resource_desc.Width = width;
   resource_desc.Height = 1;
   resource_desc.DepthOrArraySize = 1;
   resource_desc.MipLevels = 1;
   resource_desc.Format = DXGI_FORMAT_UNKNOWN;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)(uintptr_t)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      &board_clear_values, session, hResource);
}

static void
destroy_buffer(uint64_t *heap_mem, uint64_t *res_mem)
{
   destroy_texture(heap_mem, res_mem);
}

static void
create_resources(void)
{
   CHECK(create_texture(color_heap, color_res,
                        texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 2, 4,
                                     D3D12DDI_RESOURCE_FLAG_0003_NONE),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   CHECK(create_texture(bc_heap, bc_res,
                        texture_desc(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 6,
                                     D3D12DDI_RESOURCE_FLAG_0003_NONE),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   CHECK(create_texture(rgb_heap, rgb_res,
                        texture_desc(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 1, 1,
                                     D3D12DDI_RESOURCE_FLAG_0003_NONE),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc3d =
         texture_desc(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 3, 1,
                      D3D12DDI_RESOURCE_FLAG_0003_NONE);

      desc3d.ResourceType = D3D12DDI_RT_TEXTURE3D;
      CHECK(create_texture(rgb3d_heap, rgb3d_res, desc3d,
                           D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   }
   CHECK(create_texture(d24_heap, d24_res,
                        texture_desc(DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1,
                                     1,
                                     D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL),
                        D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES) == S_OK);
   CHECK(create_texture(d32_heap, d32_res,
                        texture_desc(DXGI_FORMAT_D32_FLOAT, 32, 32, 1, 1,
                                     D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL),
                        D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES) == S_OK);
   CHECK(create_texture(r32f_heap, r32f_res,
                        texture_desc(DXGI_FORMAT_R32_FLOAT, 32, 32, 1, 1,
                                     D3D12DDI_RESOURCE_FLAG_0003_NONE),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   CHECK(create_buffer(buf_heap, buf_res, 65536) == S_OK);
   memset(zero_res, 0, sizeof(zero_res));
}

static void
destroy_resources(void)
{
   destroy_buffer(buf_heap, buf_res);
   destroy_texture(r32f_heap, r32f_res);
   destroy_texture(d32_heap, d32_res);
   destroy_texture(d24_heap, d24_res);
   destroy_texture(rgb_heap, rgb_res);
   destroy_texture(rgb3d_heap, rgb3d_res);
   destroy_texture(bc_heap, bc_res);
   destroy_texture(color_heap, color_res);
}

/* ---- 池、录制器与列表 ------------------------------------------------------ */

static HRESULT
create_pool(void)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(pool_mem, 0, sizeof(pool_mem));
   memset(&args, 0, sizeof(args));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   return core_table.pfnCreateCommandPool(make_device(), &args, hPool);
}

static HRESULT
create_recorder(void)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   return core_table.pfnCreateCommandRecorder(make_device(), &args, hRecorder);
}

static void
set_recorder_target(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   core_table.pfnCommandRecorderSetCommandPoolAsTarget(make_device(), hRecorder,
                                                       hPool);
}

static HRESULT
create_list(uint64_t *mem)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(mem, 0, 64 * sizeof(uint64_t));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   args.ID = 1;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   return core_table.pfnCreateCommandList(make_device(), &args, hList, hRTList);
}

static void
destroy_list(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   core_table.pfnDestroyCommandList(make_device(), hList);
}

static void
reset_list(uint64_t *mem)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnResetCommandList(hList, &args);
}

static void
close_list(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnCloseCommandList(hList);
}

static void
destroy_recorder_and_pool(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   core_table.pfnDestroyCommandRecorder(hDevice, hRecorder);
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   core_table.pfnDestroyCommandPool(hDevice, hPool);
}

static void
begin_case(void)
{
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   CHECK(create_list(list_mem) == S_OK);
   reset_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   d3d12_fake_backend_reset();
   sink_reset();
}

static void
end_case(void)
{
   destroy_list(list_mem);
   destroy_recorder_and_pool();
}

/* ---- 入口的调用辅助 -------------------------------------------------------- */

static D3D12DDIARG_BUFFER_PLACEMENT
placement_at(void *resource_private, UINT64 offset)
{
   D3D12DDIARG_BUFFER_PLACEMENT placement;

   memset(&placement, 0, sizeof(placement));
   placement.BaseAddress.UMD.hResource.pDrvPrivate = resource_private;
   placement.BaseAddress.UMD.Offset = offset;
   return placement;
}

static D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT
physical_layout(DXGI_FORMAT format, UINT width, UINT height, UINT depth,
                UINT pitch, UINT slice_pitch)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout;

   memset(&layout, 0, sizeof(layout));
   layout.Format = format;
   layout.PhysicalWidth = width;
   layout.PhysicalHeight = height;
   layout.PhysicalDepth = depth;
   layout.Pitch = pitch;
   layout.SlicePitch = slice_pitch;
   return layout;
}

static D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT
virtual_layout(DXGI_FORMAT format, UINT virtual_width, UINT virtual_height,
               UINT virtual_depth, UINT physical_width, UINT physical_height,
               UINT physical_depth, UINT pitch, UINT slice_pitch)
{
   D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT layout;

   memset(&layout, 0, sizeof(layout));
   layout.Format = format;
   layout.VirtualWidth = virtual_width;
   layout.VirtualHeight = virtual_height;
   layout.VirtualDepth = virtual_depth;
   layout.PhysicalWidth = physical_width;
   layout.PhysicalHeight = physical_height;
   layout.PhysicalDepth = physical_depth;
   layout.Pitch = pitch;
   layout.SlicePitch = slice_pitch;
   return layout;
}

static void
call_tcopy(uint64_t *mem, void *dst_priv, uint64_t dst_offset,
           uint32_t dst_layout, const void *dst_layout_data, void *src_priv,
           uint64_t src_subresource, uint32_t src_layout,
           const D3D12DDI_BOX *box)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDIARG_BUFFER_PLACEMENT dst;
   D3D12DDIARG_BUFFER_PLACEMENT src;
   D3D12DDIARG_PLACED_RESOURCE dst_placed;
   D3D12DDIARG_PLACED_RESOURCE src_placed;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   dst = placement_at(dst_priv, dst_offset);
   src = placement_at(src_priv, src_subresource);
   memset(&dst_placed, 0, sizeof(dst_placed));
   dst_placed.Layout = (D3D12DDI_RESOURCE_LAYOUT)dst_layout;
   dst_placed.pLayout = dst_layout_data;
   memset(&src_placed, 0, sizeof(src_placed));
   src_placed.Layout = (D3D12DDI_RESOURCE_LAYOUT)src_layout;
   cl_table.pfnCopyTextureRegion(hList, &dst, dst_placed, 0, 0, 0, &src,
                                 src_placed, box);
}

static void
call_tcopy_dir(uint64_t *mem, void *dst_priv, uint64_t dst_offset,
               uint32_t dst_layout, const void *dst_layout_data, UINT dst_x,
               UINT dst_y, UINT dst_z, void *src_priv, uint64_t src_offset,
               uint32_t src_layout, const void *src_layout_data,
               const D3D12DDI_BOX *box)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDIARG_BUFFER_PLACEMENT dst;
   D3D12DDIARG_BUFFER_PLACEMENT src;
   D3D12DDIARG_PLACED_RESOURCE dst_placed;
   D3D12DDIARG_PLACED_RESOURCE src_placed;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   dst = placement_at(dst_priv, dst_offset);
   src = placement_at(src_priv, src_offset);
   memset(&dst_placed, 0, sizeof(dst_placed));
   dst_placed.Layout = (D3D12DDI_RESOURCE_LAYOUT)dst_layout;
   dst_placed.pLayout = dst_layout_data;
   memset(&src_placed, 0, sizeof(src_placed));
   src_placed.Layout = (D3D12DDI_RESOURCE_LAYOUT)src_layout;
   src_placed.pLayout = src_layout_data;
   cl_table.pfnCopyTextureRegion(hList, &dst, dst_placed, dst_x, dst_y, dst_z,
                                 &src, src_placed, box);
}

static const struct d3d12_fake_backend_draw_call *
last_draw(void)
{
   int n = d3d12_fake_backend_draw_call_count();

   return n > 0 ? d3d12_fake_backend_draw_call(n - 1) : NULL;
}

static void
check_region(const struct d3d12_fake_backend_draw_call *call, uint32_t index,
             uint64_t buffer_offset, uint32_t row_length,
             uint32_t image_height, uint32_t aspects, uint32_t mip,
             uint32_t layer, int32_t x, int32_t y, int32_t z, uint32_t width,
             uint32_t height, uint32_t depth)
{
   const struct d3d12_fake_backend_copy_region *region;

   CHECK(call != NULL);
   if (call == NULL)
      return;
   CHECK(call->copy_region_count > index);
   if (call->copy_region_count <= index)
      return;
   region = &call->copy_regions[index];
   CHECK(region->buffer_offset == buffer_offset);
   CHECK(region->row_length == row_length);
   CHECK(region->image_height == image_height);
   CHECK(region->aspects == aspects);
   CHECK(region->mip_level == mip);
   CHECK(region->base_layer == layer);
   CHECK(region->layer_count == 1);
   CHECK(region->offset[0] == x && region->offset[1] == y &&
         region->offset[2] == z);
   CHECK(region->extent[0] == width && region->extent[1] == height &&
         region->extent[2] == depth);
}

/* ---- 用例 ------------------------------------------------------------------ */

static void
case_table_entries(void)
{
   CHECK(cl_table.pfnCopyTextureRegion != NULL);
   CHECK(cl_table.pfnResourceResolveSubresource != NULL);
}

static void
case_physical_layout(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);
   const struct d3d12_fake_backend_draw_call *call;
   void *image = ((struct d3d12_resource *)color_res)->texture.image;
   void *buffer = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)buf_res, NULL);

   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = last_draw();
   CHECK(call != NULL && strcmp(call->name, "draw:copy_image_to_buffer") == 0);
   if (call != NULL) {
      CHECK(call->copy_src_image == image);
      CHECK(call->copy_buffer == buffer);
      CHECK(call->copy_region_count == 1);
   }
   check_region(call, 0, 0, 64, 64, D3D12_IMAGE_ASPECT_COLOR, 0, 0, 0, 0, 0,
                64, 64, 1);
   CHECK(sink_contains("Dst layout="));
   CHECK(sink_contains("footprint layout="));
   end_case();
}

static void
case_virtual_layout(void)
{
   D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT layout = virtual_layout(
      DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 64, 64, 1, 512, 32768);
   const struct d3d12_fake_backend_draw_call *call;

   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = last_draw();
   check_region(call, 0, 0, 128, 64, D3D12_IMAGE_ASPECT_COLOR, 0, 0, 0, 0, 0,
                64, 64, 1);
   end_case();
}

static void
case_box(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);
   D3D12DDI_BOX box;
   const struct d3d12_fake_backend_draw_call *call;

   memset(&box, 0, sizeof(box));
   box.Left = 8;
   box.Top = 8;
   box.Right = 24;
   box.Bottom = 24;
   box.Back = 1;
   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, &box);
   call = last_draw();
   check_region(call, 0, 0, 64, 64, D3D12_IMAGE_ASPECT_COLOR, 0, 0, 8, 8, 0,
                16, 16, 1);
   end_case();
}

static void
case_mip_and_layer(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 32, 32, 1, 128, 4096);
   const struct d3d12_fake_backend_draw_call *call;

   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 1, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   call = last_draw();
   check_region(call, 0, 0, 32, 32, D3D12_IMAGE_ASPECT_COLOR, 1, 0, 0, 0, 0,
                32, 32, 1);
   end_case();

   layout = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);
   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 4, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   call = last_draw();
   check_region(call, 0, 0, 64, 64, D3D12_IMAGE_ASPECT_COLOR, 0, 1, 0, 0, 0,
                64, 64, 1);
   end_case();
}

static void
case_bc_edge(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_BC1_UNORM, 4, 4, 1, 8, 8);
   D3D12DDI_BOX box;
   const struct d3d12_fake_backend_draw_call *call;

   memset(&box, 0, sizeof(box));
   box.Right = 2;
   box.Bottom = 2;
   box.Back = 1;
   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              bc_res, 5, D3D12DDI_RL_SELECT_SUBRESOURCE, &box);
   call = last_draw();
   check_region(call, 0, 0, 4, 4, D3D12_IMAGE_ASPECT_COLOR, 5, 0, 0, 0, 0, 2,
                2, 1);
   end_case();

   /* BC1 16×16（4×4 块）拷进足迹 64×64 纹素（16×16 块）、行距 256，起点放在缓冲末尾
    * 65536 − 800：末字节 = 起点 + 3 × 256 + 4 × 8，恰好到缓冲末尾，拷贝录下。
    * 按纹素行数算的末字节（15 × 256 + 32）会越界。 */
   layout = physical_layout(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 256, 4096);
   memset(&box, 0, sizeof(box));
   box.Right = 16;
   box.Bottom = 16;
   box.Back = 1;
   begin_case();
   call_tcopy(list_mem, buf_res, 65536 - 800,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              bc_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, &box);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = last_draw();
   check_region(call, 0, 65536 - 800, 128, 64, D3D12_IMAGE_ASPECT_COLOR, 0, 0,
                0, 0, 0, 16, 16, 1);
   end_case();

   /* 开发板实测：BC1 64×64 纹理整张拷进运行时交的足迹 "layout=1 format=71
    * physical=64x64x1 pitch=256 slice=4096 start=0"。Physical* 按纹素读是
    * 16×16 块，拷贝录下（按块数读时会以行距不足跳过）；区域的图像高 64 纹素
    * 即 16 个块行，bufferRowLength 128 纹素。计划行写出原值与块数。 */
   layout = physical_layout(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 256, 4096);
   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              bc_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = last_draw();
   check_region(call, 0, 0, 128, 64, D3D12_IMAGE_ASPECT_COLOR, 0, 0, 0, 0, 0,
                64, 64, 1);
   CHECK(!sink_contains("the copy is skipped"));
   end_case();
}

static void
case_split_rows(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 1, 1024, 4096);
   const struct d3d12_fake_backend_draw_call *call;

   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              rgb_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   call = last_draw();
   CHECK(call != NULL && call->copy_region_count == 4);
   for (uint32_t i = 0; i < 4; i++)
      check_region(call, i, (uint64_t)i * 1024, 0, 0,
                   D3D12_IMAGE_ASPECT_COLOR, 0, 0, 0, (int32_t)i, 0, 65, 1,
                   1);
   end_case();
}

/* 三维纹理 65×4×3、方框 z 1～3（深度 2）与高 2：按（片, 行）展开成
 * 2 × 2 = 4 段，每段的缓冲偏移加片号 × 片距与行号 × 行距，图像 z 是方框 z
 * 加片号、深度为 1；方框的 z 不进缓冲偏移。假后端只存四条区域，方框取两行。 */
static void
case_texture3d(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 3, 1024, 4096);
   D3D12DDI_BOX box;
   const struct d3d12_fake_backend_draw_call *call;

   memset(&box, 0, sizeof(box));
   box.Right = 65;
   box.Bottom = 2;
   box.Front = 1;
   box.Back = 3;
   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              rgb3d_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, &box);
   call = last_draw();
   CHECK(call != NULL && call->copy_region_count == 4);
   for (uint32_t i = 0; i < 4; i++) {
      uint32_t slice = i / 2;
      uint32_t row = i % 2;

      check_region(call, i, (uint64_t)slice * 4096 + (uint64_t)row * 1024, 0,
                   0,
                   D3D12_IMAGE_ASPECT_COLOR, 0, 0, 0, (int32_t)row,
                   1 + (int32_t)slice, 65, 1, 1);
   }
   end_case();
}

static void
case_depth_planes(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R24_UNORM_X8_TYPELESS, 64, 64, 1, 256,
                      16384);
   const struct d3d12_fake_backend_draw_call *call;

   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              d24_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   call = last_draw();
   check_region(call, 0, 0, 64, 64, D3D12_IMAGE_ASPECT_DEPTH, 0, 0, 0, 0, 0,
                64, 64, 1);
   end_case();

   layout = physical_layout(DXGI_FORMAT_R8_UINT, 64, 64, 1, 64, 4096);
   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              d24_res, 1, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   call = last_draw();
   check_region(call, 0, 0, 64, 64, D3D12_IMAGE_ASPECT_STENCIL, 0, 0, 0, 0, 0,
                64, 64, 1);
   end_case();
}

static void
case_d32(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_D32_FLOAT, 32, 32, 1, 128, 4096);
   const struct d3d12_fake_backend_draw_call *call;

   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              d32_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   call = last_draw();
   check_region(call, 0, 0, 32, 32, D3D12_IMAGE_ASPECT_DEPTH, 0, 0, 0, 0, 0,
                32, 32, 1);
   end_case();
}

static void
case_rejections(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);
   D3D12DDI_BOX box;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDIARG_BUFFER_PLACEMENT dst;
   D3D12DDIARG_BUFFER_PLACEMENT src;
   D3D12DDIARG_PLACED_RESOURCE dst_placed;
   D3D12DDIARG_PLACED_RESOURCE src_placed;
   int n;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;

   begin_case();
   n = d3d12_fake_backend_draw_call_count();

   /* 空放置。 */
   memset(&dst_placed, 0, sizeof(dst_placed));
   dst_placed.Layout = D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED;
   dst_placed.pLayout = &layout;
   memset(&src_placed, 0, sizeof(src_placed));
   src_placed.Layout = D3D12DDI_RL_SELECT_SUBRESOURCE;
   dst = placement_at(buf_res, 0);
   src = placement_at(color_res, 0);
   sink_reset();
   cl_table.pfnCopyTextureRegion(hList, NULL, dst_placed, 0, 0, 0, &src,
                                 src_placed, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains("a placement is NULL"));
   sink_reset();
   cl_table.pfnCopyTextureRegion(hList, &dst, dst_placed, 0, 0, 0, NULL,
                                 src_placed, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains("a placement is NULL"));

   /* 两端都是缓冲足迹：没有纹理一侧，写原因跳过。 */
   sink_reset();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              buf_res, 0, D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED,
              NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains("source layout=1 and destination layout=1"));

   /* 两端都是 SELECT_SUBRESOURCE 是纹理之间的拷贝（case_texture_to_texture），
    * 不再拒绝；表外布局写原因跳过。 */
   sink_reset();
   call_tcopy(list_mem, color_res, 0, 0x7, NULL, color_res, 0,
              D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains("destination layout=7"));

   /* 源资源没建出。 */
   sink_reset();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              zero_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains("is not a created texture"));

   /* 目的资源没建出。 */
   sink_reset();
   call_tcopy(list_mem, zero_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains("is not a created buffer"));

   /* 目的是纹理。 */
   sink_reset();
   call_tcopy(list_mem, color_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains("is not a buffer"));

   /* 目的坐标是足迹内的纹素位置：(4, 2, 0) 的缓冲偏移 = 2 × 256 + 4 × 4，图像
    * 偏移仍取源方框（这里为空，即 0）。足迹只有 1 片深，(0, 0, 1) 的目的区域越出
    * 足迹，写 box range 跳过（片距的换算由 tcopy 规则单测在多片足迹上核对）。 */
   memset(&box, 0, sizeof(box));
   box.Right = 16;
   box.Bottom = 16;
   box.Back = 1;
   sink_reset();
   cl_table.pfnCopyTextureRegion(hList, &dst, dst_placed, 4, 2, 0, &src,
                                 src_placed, &box);
   CHECK(d3d12_fake_backend_draw_call_count() == n + 1);
   check_region(last_draw(), 0, 528, 64, 64, D3D12_IMAGE_ASPECT_COLOR, 0, 0,
                0, 0, 0, 16, 16, 1);
   CHECK(sink_contains("dst=4,2,0"));
   n = d3d12_fake_backend_draw_call_count();
   sink_reset();
   cl_table.pfnCopyTextureRegion(hList, &dst, dst_placed, 0, 0, 1, &src,
                                 src_placed, &box);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains(": box range:"));

   /* 缓冲偏移不是 4 的倍数（R8G8B8A8 的块字节数 4）：写原因跳过。 */
   sink_reset();
   call_tcopy(list_mem, buf_res, 2,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains(": alignment:"));

   /* 末个合法子资源 7（4 mip × 2 层）：mip 3、层 1。 */
   sink_reset();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 7, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n + 1);
   check_region(last_draw(), 0, 0, 64, 64, D3D12_IMAGE_ASPECT_COLOR, 3, 1,
                0, 0, 0, 8, 8, 1);
   n = d3d12_fake_backend_draw_call_count();

   /* 子资源越界与 32 位上限。 */
   sink_reset();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 8, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains(": subresource:"));
   sink_reset();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0xffffffffu, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains(": subresource:"));
   sink_reset();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0x100000000ull, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains("exceeds the 32-bit subresource index"));

   /* 布局数据为空。 */
   sink_reset();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, NULL, color_res,
              0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains(": layout data:"));

   /* 方框为空与越界。 */
   memset(&box, 0, sizeof(box));
   box.Right = 0;
   box.Bottom = 64;
   box.Back = 1;
   sink_reset();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, &box);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains(": box empty:"));
   box.Right = 65;
   sink_reset();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, &box);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains(": box range:"));

   /* 格式没有块、行距不够。 */
   layout = physical_layout(DXGI_FORMAT_UNKNOWN, 64, 64, 1, 256, 16384);
   sink_reset();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains(": format:"));
   layout = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 100, 16384);
   sink_reset();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains(": pitch:"));

   /* 目的缓冲的区间不够：偏移 65500 加一整行 256 越过 65536。 */
   layout = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);
   sink_reset();
   call_tcopy(list_mem, buf_res, 65500,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == n);
   CHECK(sink_contains("beyond the destination buffer size"));

   end_case();
}

static void
case_pass_end(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);
   D3D12DDI_HCOMMANDLIST hList;
   struct d3d12_cmd_list *list;
   struct d3d12_cmd_pass *pass;
   struct d3d12_device *dev;
   void *cmdbuf;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   begin_case();
   list = (struct d3d12_cmd_list *)list_mem;
   pass = d3d12_cmd_list_pass_rw(list);
   CHECK(pass != NULL);
   CHECK(d3d12_cmd_list_draw_target(hList, "test", &dev, &cmdbuf) == list);
   CHECK(d3d12_cmd_pass_open_for_binding(pass, hList, dev, cmdbuf, NULL));
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   CHECK(strcmp(d3d12_fake_backend_draw_call(0)->name,
                "draw:begin_rendering") == 0);

   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 3);
   CHECK(strcmp(d3d12_fake_backend_draw_call(1)->name,
                "draw:end_rendering") == 0);
   CHECK(strcmp(d3d12_fake_backend_draw_call(2)->name,
                "draw:copy_image_to_buffer") == 0);
   end_case();
}

static void
case_state_gates(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);

   begin_case();
   close_list(list_mem);
   sink_reset();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains("is closed, the call is rejected"));
   end_case();
}

/* 命令缓冲正常结束：拷一次之后关闭列表，状态是已关闭，假后端最后一条是
 * cmd:cmdbuf_end（"单测要求"的"一致"一条）。 */
static void
case_close_ends_cmdbuf(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);
   const struct d3d12_fake_backend_cmd_call *end;

   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   end = d3d12_fake_backend_cmd_call(d3d12_fake_backend_cmd_call_count() - 1);
   CHECK(end != NULL && strcmp(end->name, "cmd:cmdbuf_end") == 0);
   end_case();
}

static void
case_backend_missing(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);
   const struct d3d12_device_backend *saved_backend = dev_mem.backend;
   int cb_at;

   begin_case();
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);
   dev_mem.backend = NULL;
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains("no command copy image to buffer backend"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_FAIL);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   dev_mem.backend = saved_backend;
   end_case();
}

/* 缓冲到纹理（vkd3d-proton 的 vk_buffer_image_copy_from_d3d12）：源方框是
 * 足迹内的区域、决定缓冲偏移，目的坐标是图像偏移；图像一侧的大小取方框大小
 * 与 mip 尺寸减目的坐标的较小者。 */
static void
case_buffer_to_texture(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT bc_layout =
      physical_layout(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 256, 4096);
   const struct d3d12_fake_backend_draw_call *call;
   void *image = ((struct d3d12_resource *)color_res)->texture.image;
   void *buffer = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)buf_res, NULL);
   D3D12DDI_BOX box;

   /* 整个足迹到 mip 0 层 0。 */
   begin_case();
   call_tcopy_dir(list_mem, color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  0, 0, 0, buf_res, 0,
                  D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
                  NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = last_draw();
   CHECK(call != NULL && strcmp(call->name, "draw:copy_buffer_to_image") == 0);
   if (call != NULL) {
      CHECK(call->copy_dst_image == image);
      CHECK(call->copy_buffer == buffer);
      CHECK(call->copy_region_count == 1);
   }
   check_region(call, 0, 0, 64, 64, D3D12_IMAGE_ASPECT_COLOR, 0, 0, 0, 0, 0,
                64, 64, 1);
   CHECK(sink_contains("source footprint layout="));
   end_case();

   /* 源方框 (8,8)-(24,24) 写到目的 (16,4)：缓冲偏移 = 8 × 256 + 8 × 4。 */
   memset(&box, 0, sizeof(box));
   box.Left = 8;
   box.Top = 8;
   box.Right = 24;
   box.Bottom = 24;
   box.Back = 1;
   begin_case();
   call_tcopy_dir(list_mem, color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  16, 4, 0, buf_res, 0,
                  D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
                  &box);
   call = last_draw();
   check_region(call, 0, 8 * 256 + 8 * 4, 64, 64, D3D12_IMAGE_ASPECT_COLOR, 0,
                0, 16, 4, 0, 16, 16, 1);
   end_case();

   /* 子资源 5 是 mip 1、层 1（4 级 mip）：mip 1 是 32×32，64×64 的足迹裁到
    * 32×32。 */
   begin_case();
   call_tcopy_dir(list_mem, color_res, 5, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  0, 0, 0, buf_res, 0,
                  D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
                  NULL);
   call = last_draw();
   check_region(call, 0, 0, 64, 64, D3D12_IMAGE_ASPECT_COLOR, 1, 1, 0, 0, 0,
                32, 32, 1);
   end_case();

   /* BC1 的 mip 4 是 4×4：16×16 块（64×64 纹素）的足迹裁到 4×4，一个块。行距
    * 256 字节是 32 个 8 字节的块，bufferRowLength 是 128 纹素。 */
   begin_case();
   call_tcopy_dir(list_mem, bc_res, 4, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL, 0,
                  0, 0, buf_res, 0,
                  D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &bc_layout,
                  NULL);
   call = last_draw();
   check_region(call, 0, 0, 128, 64, D3D12_IMAGE_ASPECT_COLOR, 4, 0, 0, 0, 0,
                4, 4, 1);
   end_case();

   /* BC1 的目的坐标不是块宽的倍数：写原因跳过。 */
   begin_case();
   call_tcopy_dir(list_mem, bc_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL, 2,
                  0, 0, buf_res, 0,
                  D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &bc_layout,
                  NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains(": box range:"));
   end_case();

   /* 源缓冲没建出：按源一侧写原因。 */
   begin_case();
   call_tcopy_dir(list_mem, color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  0, 0, 0, zero_res, 0,
                  D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
                  NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains("source resource"));
   CHECK(sink_contains("is not a created buffer"));
   end_case();
}

/* 纹理到纹理（vkd3d-proton 的 vk_image_copy_from_d3d12）：两端各一个子资源，
 * 一个区域；两端块字节数不同且 aspect 相同时写原因跳过。 */
static void
case_texture_to_texture(void)
{
   const struct d3d12_fake_backend_draw_call *call;
   void *image = ((struct d3d12_resource *)color_res)->texture.image;
   D3D12DDI_BOX box;

   /* 层 0 的 (0,0)-(16,16) 拷到层 1（子资源 4）的 (8,8)。 */
   memset(&box, 0, sizeof(box));
   box.Right = 16;
   box.Bottom = 16;
   box.Back = 1;
   begin_case();
   call_tcopy_dir(list_mem, color_res, 4, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  8, 8, 0, color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  &box);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = last_draw();
   CHECK(call != NULL && strcmp(call->name, "draw:copy_image") == 0);
   if (call != NULL) {
      const struct d3d12_fake_backend_copy_region *r = &call->copy_regions[0];

      CHECK(call->copy_src_image == image && call->copy_dst_image == image);
      CHECK(call->copy_region_count == 1);
      CHECK(r->aspects == D3D12_IMAGE_ASPECT_COLOR &&
            r->dst_aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(r->mip_level == 0 && r->base_layer == 0 && r->layer_count == 1);
      CHECK(r->dst_mip_level == 0 && r->dst_base_layer == 1 &&
            r->dst_layer_count == 1);
      CHECK(r->offset[0] == 0 && r->offset[1] == 0 && r->offset[2] == 0);
      CHECK(r->dst_offset[0] == 8 && r->dst_offset[1] == 8 &&
            r->dst_offset[2] == 0);
      CHECK(r->extent[0] == 16 && r->extent[1] == 16 && r->extent[2] == 1);
   }
   end_case();

   /* 没有方框：整个源 mip 0（64×64）拷到目的 mip 1（32×32），裁到 32×32。 */
   begin_case();
   call_tcopy_dir(list_mem, color_res, 1, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  0, 0, 0, color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  NULL);
   call = last_draw();
   CHECK(call != NULL && call->copy_regions[0].dst_mip_level == 1 &&
         call->copy_regions[0].extent[0] == 32 &&
         call->copy_regions[0].extent[1] == 32);
   end_case();

   /* R8G8B8A8（4 字节）到 R32G32B32_FLOAT（12 字节），两端都是颜色：不拷。 */
   begin_case();
   call_tcopy_dir(list_mem, rgb_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL, 0,
                  0, 0, color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains(": format mismatch: texture to texture"));
   end_case();

   /* 目的坐标越出目的 mip 3（8×8）：裁空，写原因跳过。 */
   begin_case();
   call_tcopy_dir(list_mem, color_res, 3, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  8, 0, 0, color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains(": box empty: texture to texture"));
   end_case();
}

/* 深度与颜色之间：D32_FLOAT 的深度面拷到 R32_FLOAT，两个方向都录一个区域，两端
 * 的 aspect 各是深度与颜色（假后端缺省报内部设备启用了 maintenance8，Vulkan 的
 * formats-compatible-zs-color 名单含这一对）。图形能力里 maintenance8 为假时写
 * aspect mismatch 跳过，原因行写出 maintenance8=0。D24S8 的模板平面到 R32_FLOAT
 * 不在名单里，同样跳过。 */
static void
case_depth_to_color(void)
{
   const struct d3d12_fake_backend_draw_call *call;
   void *d32_image = ((struct d3d12_resource *)d32_res)->texture.image;
   void *r32f_image = ((struct d3d12_resource *)r32f_res)->texture.image;
   struct d3d12_gfx_caps caps;

   begin_case();
   call_tcopy_dir(list_mem, r32f_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  0, 0, 0, d32_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = last_draw();
   CHECK(call != NULL && strcmp(call->name, "draw:copy_image") == 0);
   if (call != NULL) {
      const struct d3d12_fake_backend_copy_region *r = &call->copy_regions[0];

      CHECK(call->copy_src_image == d32_image &&
            call->copy_dst_image == r32f_image);
      CHECK(r->aspects == D3D12_IMAGE_ASPECT_DEPTH &&
            r->dst_aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(r->extent[0] == 32 && r->extent[1] == 32 && r->extent[2] == 1);
   }
   end_case();

   begin_case();
   call_tcopy_dir(list_mem, d32_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  0, 0, 0, r32f_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  NULL);
   call = last_draw();
   CHECK(call != NULL && strcmp(call->name, "draw:copy_image") == 0 &&
         call->copy_regions[0].aspects == D3D12_IMAGE_ASPECT_COLOR &&
         call->copy_regions[0].dst_aspects == D3D12_IMAGE_ASPECT_DEPTH);
   end_case();

   /* D24S8 的平面 1（模板）到 R32_FLOAT：名单里模板只对 R8 族。 */
   begin_case();
   call_tcopy_dir(list_mem, r32f_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  0, 0, 0, d24_res, 1, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains(": aspect mismatch: texture to texture"));
   end_case();

   /* begin_case 复位假后端（含图形能力），因此在它之后换上 maintenance8 为假的
    * 一组。 */
   begin_case();
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.maintenance8 = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   call_tcopy_dir(list_mem, r32f_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  0, 0, 0, d32_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
                  NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains(": aspect mismatch: texture to texture"));
   CHECK(sink_contains("maintenance8=0"));
   end_case();
   d3d12_fake_backend_set_gfx_caps(NULL);
}

/* 采样器反馈图：任一端是反馈图时整次调用写原因跳过（规范只允许用
 * CopyResource 拷贝反馈图），三种组合（纹理到缓冲、缓冲到纹理、纹理到纹理）
 * 都不录命令、不进入出错态。形状取 256×256、区域 8×8。 */
static void
case_feedback_rejected(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);
   static uint64_t feedback_heap_mem[64];
   static uint64_t feedback_res_mem[96];
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256, 256, 2, 9,
                   (D3D12DDI_RESOURCE_FLAGS_0003)(
                      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                      D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK));

   desc.SamplerFeedbackMipRegion.Width = 8;
   desc.SamplerFeedbackMipRegion.Height = 8;
   desc.SamplerFeedbackMipRegion.Depth = 1;
   CHECK(create_texture(feedback_heap_mem, feedback_res_mem, desc,
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);

   /* 纹理到缓冲：源是反馈图。 */
   begin_case();
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              feedback_res_mem, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains("a sampler feedback map can only be copied with "
                       "CopyResource"));
   end_case();

   /* 缓冲到纹理：目的是反馈图。 */
   begin_case();
   call_tcopy_dir(list_mem, feedback_res_mem, 0,
                  D3D12DDI_RL_SELECT_SUBRESOURCE, NULL, 0, 0, 0, buf_res, 0,
                  D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
                  NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains("a sampler feedback map can only be copied with "
                       "CopyResource"));
   end_case();

   /* 纹理到纹理：源是反馈图。 */
   begin_case();
   call_tcopy(list_mem, color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL,
              feedback_res_mem, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains("a sampler feedback map can only be copied with "
                       "CopyResource"));
   end_case();

   destroy_texture(feedback_heap_mem, feedback_res_mem);
}

static void
case_backend_failure(void)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout =
      physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);
   int cb_at;

   begin_case();
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);
   d3d12_fake_backend_fail_cmd_copy_image_to_buffer(E_OUTOFMEMORY);
   call_tcopy(list_mem, buf_res, 0,
              D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &layout,
              color_res, 0, D3D12DDI_RL_SELECT_SUBRESOURCE, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   CHECK(sink_contains("backend cmd_copy_image_to_buffer returned HRESULT"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_OUTOFMEMORY);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   end_case();
}

static void
case_allocations_balanced(void)
{
   struct d3d12_device_live_counts live;

   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline_allocations);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   setup_table();
   create_resources();

   case_table_entries();
   case_physical_layout();
   case_virtual_layout();
   case_box();
   case_mip_and_layer();
   case_bc_edge();
   case_split_rows();
   case_texture3d();
   case_depth_planes();
   case_d32();
   case_rejections();
   case_feedback_rejected();
   case_pass_end();
   case_state_gates();
   case_close_ends_cmdbuf();
   case_backend_missing();
   case_backend_failure();
   case_buffer_to_texture();
   case_texture_to_texture();
   case_depth_to_color();

   destroy_resources();
   case_allocations_balanced();
   destroy_device();

   if (fails != 0) {
      fprintf(stderr, "d3d12_cmd_tcopy_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_cmd_tcopy_test: ok\n");
   return 0;
}
