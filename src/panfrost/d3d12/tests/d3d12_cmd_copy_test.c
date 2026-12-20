/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲拷贝三个命令列表表项的单测（meson test，套件 d3d12，名称按被测模块的
 * 文档号；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_command_lists 装进命令列表表之后调用，与运行时走
 * 的是同一条路：pfnResourceCopy、pfnCopyBufferRegion 与 pfnAtomicCopyBufferRegion
 * （命令列表表 11、13、51）。设备用假后端与假运行时建出；适配器用假运行时打开
 * 并经 pfnFillDDITable 记下 0 号命令列表表的句柄；两端缓冲用提交缓冲经内存区
 * 建出（模块文档 rk3588gpu-win/docs/d3d12/commands/buffer-copy/testing.md）。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表：命令列表表的三项非空；未实现的项（pfnDispatch）保持空。
 *   2. 偏移与长度：0、1、3、4、4096 与整段各录一次，假后端收到的两端缓冲句柄、
 *      偏移与长度和交下来的一致；长度 0 什么也不录。
 *   3. 越界与溢出：目的与源各自越界写一行原因、跳过；偏移加长度回绕（按 naive
 *      的和会算错）的三组取值都被拒。
 *   4. 空资源与没建出的资源：句柄为空与私有内存为零各写一行原因、跳过。
 *   5. 同一缓冲的重叠区间：照原样录进后端。
 *   6. 原子拷贝：4、8 字节与其它长度、不对齐的偏移，与普通拷贝同一条路径，
 *      参数照原样到达后端。
 *   7. ResourceCopy：两个缓冲按描述里较小的 Width 整段拷贝；空与没建出的资源
 *      跳过。两个纹理经 cmd_copy_image 每个平面、每个 mip 一个区域；缓冲与纹
 *      理、形状或块字节数不同的组合写原因跳过；CopyBufferRegion 的一端是纹理
 *      时跳过；cmd_copy_image 失败进入出错态。深度模板与颜色之间：D32_FLOAT 到
 *      R32_FLOAT 录一个区域（深度对颜色），D16_UNORM 到 R32_UINT（名单外）与
 *      maintenance8 未启用时写原因跳过。采样器反馈图两端同描述时录一个区域、
 *      范围是填充尺寸 35×35×1；mip 区域不同或一侧不是反馈图时写原因跳过。
 *   8. 状态转换表：已建（没有命令缓冲）与已关闭的列表各写一行原因、跳过，后端
 *      不被调到。
 *   9. 后端缺失：写一行原因、经 pfnSetCommandListErrorCb 报 E_FAIL 一次并进入
 *      出错态；出错态的拷贝按"忽略"接受，不再报、不再写日志行、后端不被调到。
 *   10. 立即写入（下标 56）：三种模式与模式 3（未定取值）；DEFAULT 与 MARKER_IN
 *       按次序写，MARKER_OUT 先录一条屏障再写（掩码与关闭列表的那条相同）；
 *       未对齐、不在任何缓冲内的目的地址跳过；pModes 为空按 DEFAULT；Count 0
 *       什么也不录。两个缓冲建在同一个堆的两个 64 KiB 放置位置上，地址不同
 *       （假后端对每个内存对象交回同一个地址，提交缓冲会同址）。
 */
// 文档：D12-CMD-BCOPY

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_cmd_dispatch.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_caps.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_resource.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_cmd_list_test.c 同一
 * 写法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12cmdcopytest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* 建出设备之后三类对象里的分配数（假后端把内部逻辑设备记作一个分配）。每个
 * 提交缓冲的堆加 1，拆掉后回到基线。 */
static UINT baseline_allocations;

/* 运行时给的堆、缓冲、池、录制器与列表私有内存。对象大小由各自的 private_size
 * 回答，这里给足并核对够用。 */
static uint64_t heap_mem_dst[64];
static uint64_t heap_mem_src[64];
static uint64_t heap_mem_small[64];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t res_mem_dst[96];
static uint64_t res_mem_src[96];
static uint64_t res_mem_small[96];
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
/* 列表对象内嵌根参数的两份状态（d3d12_cmd_root.h），私有内存给足。 */
static uint64_t list_mem[320];

/* 缓冲资源的运行时句柄与假运行时交回的分配句柄，按开发板实测的形状（
 * hAllocation=0x40000740，地址堆起点 0x102000000；模块文档 memory/buffers/）。 */
#define TEST_RT_RESOURCE 0x40000741u
#define TEST_HALLOCATION 0x40000740u

/* 清除值只对纹理有意义：缓冲带着非空清除值建出。 */
static const D3D12DDI_CLEAR_VALUES board_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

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
   /* 开发板实测的 Interface 与 Version（模块文档 loading/device/）。 */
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
   d3d12_ddi_area_command_lists(&table_list);
}

/* ---- 缓冲、池、录制器与列表的辅助 ------------------------------------------ */

/* 建一个提交缓冲（先建堆、再在偏移 0 上建缓冲），宽度由调用方给。 */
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
   resource_desc.SampleDesc.Quality = 0;
   resource_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   resource_desc.CreateAtVirtualAddress = 0;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      &board_clear_values, session, hResource);
}

static void
destroy_buffer(uint64_t *heap_mem, uint64_t *res_mem)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = res_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 缓冲所在堆的 VkBuffer（cmd_copy_buffer 收到的应是同一个）。 */
static void *
backend_buffer(uint64_t *res_mem)
{
   return d3d12_resource_backend_buffer((const struct d3d12_resource *)res_mem,
                                        NULL);
}

/* 只建堆与放置缓冲共用的空会话与空运行时堆资源句柄。 */
static D3D12DDI_HPROTECTEDRESOURCESESSION_0030
session_none(void)
{
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;

   memset(&session, 0, sizeof(session));
   return session;
}

static D3D12DDI_HRTRESOURCE
rt_heap_none(void)
{
   D3D12DDI_HRTRESOURCE hRTHeap;

   memset(&hRTHeap, 0, sizeof(hRTHeap));
   return hRTHeap;
}

/* 只建一个堆（立即写入的用例在同一个堆上放两个缓冲，地址不同）。 */
static HRESULT
create_heap_only(uint64_t *heap_mem, UINT64 byte_size)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, 64 * sizeof(uint64_t));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = byte_size;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   return core_table.pfnCreateHeapAndResource(make_device(), &heap_desc, hHeap,
                                              rt_heap_none(), NULL, NULL,
                                              session_none(), hResource);
}

/* 在已有堆的 64 KiB 对齐偏移上放一个缓冲（立即写入的用例用：两个缓冲地址
 * 不同，查找表才分得开；假后端对每个内存对象交回同一个地址，提交缓冲会同址）。 */
static HRESULT
create_placed_buffer(uint64_t *heap_mem, uint64_t *res_mem, UINT64 offset)
{
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(res_mem, 0, 64 * sizeof(uint64_t));
   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_BUFFER;
   resource_desc.Width = 65536;
   resource_desc.Height = 1;
   resource_desc.DepthOrArraySize = 1;
   resource_desc.MipLevels = 1;
   resource_desc.Format = DXGI_FORMAT_UNKNOWN;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.SampleDesc.Quality = 0;
   resource_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   resource_desc.CreateAtVirtualAddress = 0;
   resource_desc.ReuseBufferGPUVA.BaseAddress.UMD.Offset = offset;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), NULL, hHeap, rt_heap_none(), &resource_desc,
      &board_clear_values, session_none(), hResource);
}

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

/* 建一张 3D 直接列表（hrt 借放 rt 自己，错误回调经它取回记录）。 */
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

/* 建池、录制器与列表并复位列表：回到录制态。 */
static void
begin_recording(uint64_t *mem)
{
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   CHECK(create_list(mem) == S_OK);
   reset_list(mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
}

static void
end_recording(uint64_t *mem)
{
   destroy_list(mem);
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
}

/* ---- 三个入口的调用辅助 ---------------------------------------------------- */

static D3D12DDIARG_BUFFER_PLACEMENT
placement_at(void *resource_private, UINT64 offset)
{
   D3D12DDIARG_BUFFER_PLACEMENT placement;

   memset(&placement, 0, sizeof(placement));
   placement.BaseAddress.UMD.hResource.pDrvPrivate = resource_private;
   placement.BaseAddress.UMD.Offset = offset;
   return placement;
}

static void
call_copy_region(uint64_t *mem, void *dst_priv, UINT64 dst_off, void *src_priv,
                 UINT64 src_off, UINT64 len)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnCopyBufferRegion(hList, placement_at(dst_priv, dst_off),
                                placement_at(src_priv, src_off), len);
}

static void
call_atomic_region(uint64_t *mem, void *dst_priv, UINT64 dst_off,
                   void *src_priv, UINT64 src_off, UINT64 len)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnAtomicCopyBufferRegion(hList, placement_at(dst_priv, dst_off),
                                      placement_at(src_priv, src_off), len);
}

static void
call_resource_copy(uint64_t *mem, void *dst_priv, void *src_priv)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRESOURCE hDst;
   D3D12DDI_HRESOURCE hSrc;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&hDst, 0, sizeof(hDst));
   hDst.pDrvPrivate = dst_priv;
   memset(&hSrc, 0, sizeof(hSrc));
   hSrc.pDrvPrivate = src_priv;
   cl_table.pfnResourceCopy(hList, hDst, hSrc);
}

static void
call_wbi(uint64_t *mem, UINT count,
         const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *params,
         const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 *modes)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnWriteBufferImmediate(hList, count, params, modes);
}

/* 假后端记录里最后一笔；没有记录时返回 NULL。 */
static const struct d3d12_fake_backend_cmd_call *
last_cmd_call(void)
{
   int n = d3d12_fake_backend_cmd_call_count();

   return n > 0 ? d3d12_fake_backend_cmd_call(n - 1) : NULL;
}

/* 核对最后一笔记录是这次拷贝：名字、两端缓冲句柄、偏移与长度。 */
static void
check_last_copy(void *dst_buffer, UINT64 dst_off, void *src_buffer,
                UINT64 src_off, UINT64 len)
{
   const struct d3d12_fake_backend_cmd_call *rec = last_cmd_call();

   CHECK(rec != NULL && strcmp(rec->name, "cmd:copy_buffer") == 0);
   CHECK(rec != NULL && rec->dst_buffer == dst_buffer);
   CHECK(rec != NULL && rec->src_buffer == src_buffer);
   CHECK(rec != NULL && rec->dst_offset == dst_off);
   CHECK(rec != NULL && rec->src_offset == src_off);
   CHECK(rec != NULL && rec->size == len);
}

/* 核对第 i 笔记录是这次立即写入：名字、缓冲、偏移、大小 4 与写进的数值。 */
static void
check_update_at(int i, void *buffer, UINT64 offset, uint32_t value)
{
   const struct d3d12_fake_backend_cmd_call *rec =
      d3d12_fake_backend_cmd_call(i);

   CHECK(rec != NULL && strcmp(rec->name, "cmd:update_buffer") == 0);
   CHECK(rec != NULL && rec->dst_buffer == buffer);
   CHECK(rec != NULL && rec->offset == offset);
   CHECK(rec != NULL && rec->size == 4);
   CHECK(rec != NULL && rec->data != NULL &&
         *(const uint32_t *)rec->data == value);
}

/* 核对第 i 笔记录是 MARKER_OUT 的屏障：掩码与关闭列表的那条相同。 */
static void
check_marker_barrier_at(int i)
{
   const struct d3d12_fake_backend_cmd_call *rec =
      d3d12_fake_backend_cmd_call(i);

   CHECK(rec != NULL && strcmp(rec->name, "cmd:barrier") == 0);
   CHECK(rec != NULL && rec->src_stages == D3D12_CMD_STAGE_ALL_COMMANDS);
   CHECK(rec != NULL && rec->src_access == D3D12_CMD_ACCESS_MEMORY_WRITE);
   CHECK(rec != NULL &&
         rec->dst_stages ==
            (D3D12_CMD_STAGE_ALL_COMMANDS | D3D12_CMD_STAGE_HOST));
   CHECK(rec != NULL &&
         rec->dst_access ==
            (D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE |
             D3D12_CMD_ACCESS_HOST_READ));
}

/* ---- 用例 ------------------------------------------------------------------ */

static void
case_table_entries(void)
{
   CHECK(cl_table.pfnResourceCopy != NULL);
   CHECK(cl_table.pfnCopyBufferRegion != NULL);
   CHECK(cl_table.pfnAtomicCopyBufferRegion != NULL);
   CHECK(cl_table.pfnWriteBufferImmediate != NULL);
   /* 未实现的项保持桩之外的原样（零表上未被区覆盖即为空）；派发（下标 4）
    * 归派发入口，非空。 */
   CHECK(cl_table.pfnDispatch == d3d12_cmd_list_dispatch);
   CHECK(d3d12_cmd_list_private_size() <= sizeof(list_mem));
   CHECK(d3d12_resource_private_size() <= sizeof(res_mem_dst));
}

/* 偏移与长度的取值组：0、1、3、4、4096 与整段；每组参数照原样到达后端。 */
static const struct {
   UINT64 dst_off;
   UINT64 src_off;
   UINT64 len;
} copy_offsets[] = {
   { 0, 0, 1 },
   { 1, 3, 3 },
   { 3, 4, 4 },
   { 4, 4096, 4096 },
   { 4096, 4, 4 },
   { 0, 0, 65536 }, /* 整段 */
};

static void
case_copy_offsets_lengths(void)
{
   void *dst_buffer;
   void *src_buffer;
   int n;
   unsigned i;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   CHECK(create_buffer(heap_mem_src, res_mem_src, 65536) == S_OK);
   dst_buffer = backend_buffer(res_mem_dst);
   src_buffer = backend_buffer(res_mem_src);
   CHECK(dst_buffer != NULL && src_buffer != NULL);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();

   for (i = 0; i < sizeof(copy_offsets) / sizeof(copy_offsets[0]); i++) {
      n = d3d12_fake_backend_cmd_call_count();
      call_copy_region(list_mem, res_mem_dst, copy_offsets[i].dst_off,
                       res_mem_src, copy_offsets[i].src_off,
                       copy_offsets[i].len);
      CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
      check_last_copy(dst_buffer, copy_offsets[i].dst_off, src_buffer,
                      copy_offsets[i].src_off, copy_offsets[i].len);
   }

   /* 长度 0：什么也不录。 */
   n = d3d12_fake_backend_cmd_call_count();
   call_copy_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 0);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(last_cmd_call() != NULL &&
         last_cmd_call()->size == copy_offsets[5].len);

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_buffer(heap_mem_src, res_mem_src);
}

/* 越界与溢出：目的与源各写一行原因、跳过；偏移加长度回绕的取值被拒。 */
static void
case_copy_out_of_range(void)
{
   void *dst_buffer;
   void *src_buffer;
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   CHECK(create_buffer(heap_mem_src, res_mem_src, 65536) == S_OK);
   dst_buffer = backend_buffer(res_mem_dst);
   src_buffer = backend_buffer(res_mem_src);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   /* 目的越界：偏移加长度越过分配大小。 */
   call_copy_region(list_mem, res_mem_dst, 1, res_mem_src, 0, 65536);
   call_copy_region(list_mem, res_mem_dst, 65536, res_mem_src, 0, 1);
   call_copy_region(list_mem, res_mem_dst, 65537, res_mem_src, 0, 1);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("Dst offset="));
   CHECK(sink_contains("exceeds the resource size"));

   /* 溢出：偏移加长度回绕，naive 的和会算出 1 或 0 而漏判；按 64 位的两个
    * 比较全部拒绝。 */
   sink_reset();
   call_copy_region(list_mem, res_mem_dst, 0xfffffffffffffffeull, res_mem_src,
                    0, 2);
   call_copy_region(list_mem, res_mem_dst, 1, res_mem_src, 0,
                    0xffffffffffffffffull);
   call_copy_region(list_mem, res_mem_dst, 0xffffffffffffffffull, res_mem_src,
                    0, 1);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("Dst offset="));

   /* 源越界。 */
   sink_reset();
   call_copy_region(list_mem, res_mem_dst, 0, res_mem_src, 65536, 1);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("Src offset="));
   CHECK(sink_contains("exceeds the resource size"));

   /* 拒绝之后同一次录制还能继续录合法的拷贝。 */
   call_copy_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 65536);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_copy(dst_buffer, 0, src_buffer, 0, 65536);

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_buffer(heap_mem_src, res_mem_src);
}

/* 空资源与没建出的资源：各写一行原因、跳过。 */
static void
case_invalid_resources(void)
{
   uint64_t uncreated_mem[64];
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   CHECK(create_buffer(heap_mem_src, res_mem_src, 65536) == S_OK);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   memset(uncreated_mem, 0, sizeof(uncreated_mem));

   /* 句柄为空。 */
   {
      D3D12DDI_HCOMMANDLIST hList;
      D3D12DDIARG_BUFFER_PLACEMENT dst;
      D3D12DDIARG_BUFFER_PLACEMENT src;

      memset(&hList, 0, sizeof(hList));
      hList.pDrvPrivate = list_mem;
      memset(&dst, 0, sizeof(dst));
      dst.BaseAddress.UMD.Offset = 0;
      src = placement_at(res_mem_src, 0);
      cl_table.pfnCopyBufferRegion(hList, dst, src, 4096);
      CHECK(d3d12_fake_backend_cmd_call_count() == n);
      CHECK(sink_contains("Dst resource handle is NULL"));

      sink_reset();
      dst = placement_at(res_mem_dst, 0);
      memset(&src, 0, sizeof(src));
      cl_table.pfnCopyBufferRegion(hList, dst, src, 4096);
      CHECK(d3d12_fake_backend_cmd_call_count() == n);
      CHECK(sink_contains("Src resource handle is NULL"));
   }

   /* 私有内存为零：对象没有建出。 */
   sink_reset();
   call_copy_region(list_mem, uncreated_mem, 0, res_mem_src, 0, 4096);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("is not a created buffer"));

   sink_reset();
   call_copy_region(list_mem, res_mem_dst, 0, uncreated_mem, 0, 4096);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("is not a created buffer"));

   /* 长度 0 在资源核对之后：什么也不录、不写关键行。 */
   sink_reset();
   call_copy_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 0);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(!sink_contains("the copy is skipped"));

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_buffer(heap_mem_src, res_mem_src);
}

/* 同一缓冲的重叠区间：照原样录进后端，不在这里拒绝。 */
static void
case_same_buffer_overlap(void)
{
   void *buffer;
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   buffer = backend_buffer(res_mem_dst);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   call_copy_region(list_mem, res_mem_dst, 0, res_mem_dst, 4096, 8192);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_copy(buffer, 0, buffer, 4096, 8192);

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
}

/* 原子拷贝：4、8 字节与其它长度、不对齐的偏移，与普通拷贝同一条路径。 */
static void
case_atomic_copy(void)
{
   void *dst_buffer;
   void *src_buffer;
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   CHECK(create_buffer(heap_mem_src, res_mem_src, 65536) == S_OK);
   dst_buffer = backend_buffer(res_mem_dst);
   src_buffer = backend_buffer(res_mem_src);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   call_atomic_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 4);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_copy(dst_buffer, 0, src_buffer, 0, 4);

   call_atomic_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 8);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   check_last_copy(dst_buffer, 0, src_buffer, 0, 8);

   /* 其它长度与不对齐的偏移：不另做、不拒绝，参数照原样。 */
   call_atomic_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 1);
   call_atomic_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 3);
   call_atomic_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 5);
   call_atomic_region(list_mem, res_mem_dst, 1, res_mem_src, 3, 8);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 6);
   check_last_copy(dst_buffer, 1, src_buffer, 3, 8);

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_buffer(heap_mem_src, res_mem_src);
}

/* ResourceCopy：两个缓冲按较小的 Width 整段拷贝。 */
static void
case_resource_copy(void)
{
   uint64_t uncreated_mem[64];
   void *dst_buffer;
   void *src_buffer;
   void *small_buffer;
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   CHECK(create_buffer(heap_mem_src, res_mem_src, 65536) == S_OK);
   CHECK(create_buffer(heap_mem_small, res_mem_small, 100) == S_OK);
   dst_buffer = backend_buffer(res_mem_dst);
   src_buffer = backend_buffer(res_mem_src);
   small_buffer = backend_buffer(res_mem_small);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   call_resource_copy(list_mem, res_mem_dst, res_mem_src);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_copy(dst_buffer, 0, src_buffer, 0, 65536);

   /* 较小的一端决定长度：100 字节的缓冲与 64 KiB 的缓冲各在两侧试一遍。 */
   call_resource_copy(list_mem, res_mem_small, res_mem_src);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   check_last_copy(small_buffer, 0, src_buffer, 0, 100);

   call_resource_copy(list_mem, res_mem_dst, res_mem_small);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   check_last_copy(dst_buffer, 0, small_buffer, 0, 100);

   /* 空与没建出的资源各跳过一次。 */
   memset(uncreated_mem, 0, sizeof(uncreated_mem));
   call_resource_copy(list_mem, NULL, res_mem_src);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   call_resource_copy(list_mem, res_mem_dst, NULL);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   sink_reset();
   call_resource_copy(list_mem, uncreated_mem, res_mem_src);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   CHECK(sink_contains("is not a created buffer"));

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_buffer(heap_mem_src, res_mem_src);
   destroy_buffer(heap_mem_small, res_mem_small);
}

/* 放置缓冲之间的拷贝：两块缓冲在同一个堆的偏移 0 与 0x10000 上，后端收到的是
 * 堆的 VkBuffer 与堆内偏移（缓冲内的偏移加缓冲的放置偏移）；越界仍按各自的
 * 资源大小判。ResourceCopy 同样从两块各自的起点拷。 */
static void
case_copy_placed(void)
{
   void *heap_buffer;
   int n;

   CHECK(create_heap_only(heap_mem_dst, 131072) == S_OK);
   CHECK(create_placed_buffer(heap_mem_dst, res_mem_dst, 0) == S_OK);
   CHECK(create_placed_buffer(heap_mem_dst, res_mem_src, 0x10000) == S_OK);
   heap_buffer = backend_buffer(res_mem_dst);
   CHECK(heap_buffer != NULL && heap_buffer == backend_buffer(res_mem_src));

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();

   n = d3d12_fake_backend_cmd_call_count();
   call_copy_region(list_mem, res_mem_dst, 0x100, res_mem_src, 0x200, 0x300);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_last_copy(heap_buffer, 0x100, heap_buffer, 0x10000 + 0x200, 0x300);

   call_copy_region(list_mem, res_mem_src, 0, res_mem_dst, 0xFF00, 0x100);
   check_last_copy(heap_buffer, 0x10000, heap_buffer, 0xFF00, 0x100);

   /* 源缓冲内的偏移 0xFF00 加 0x200 越过这块缓冲（65536 字节）：跳过，即使堆的
    * VkBuffer 里后面还有空间。 */
   n = d3d12_fake_backend_cmd_call_count();
   call_copy_region(list_mem, res_mem_dst, 0, res_mem_src, 0xFF00, 0x200);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("exceeds the resource size=65536"));

   call_resource_copy(list_mem, res_mem_src, res_mem_dst);
   check_last_copy(heap_buffer, 0x10000, heap_buffer, 0, 65536);

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_src);
   destroy_buffer(heap_mem_dst, res_mem_dst);
}

/* ---- 纹理（ResourceCopy 的纹理分派） ---------------------------------------- */

static uint64_t tex_heap_a[64], tex_res_a[96];
static uint64_t tex_heap_b[64], tex_res_b[96];
static uint64_t tex_heap_c[64], tex_res_c[96];
/* 反馈图：256×256 的配对描述、区域 8×8 或 4×4。 */
static uint64_t fb_heap_a[64], fb_res_a[96];
static uint64_t fb_heap_b[64], fb_res_b[96];
static uint64_t fb_heap_c[64], fb_res_c[96];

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

/* 建一个与堆一起建出的纹理（堆 64 KiB），堆的 Flags 由调用方给。 */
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
   heap_desc.ByteSize = 65536;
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
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &desc, &board_clear_values,
      session, hResource);
}

static void *
texture_image(uint64_t *res_mem)
{
   return ((const struct d3d12_resource *)res_mem)->texture.image;
}

/* 反馈图的描述：配对纹理 256×256、mip 区域 rw×rh、9 级 mip、2 层。区域 8×8
 * 的填充尺寸是 35×35，区域 4×4 是 66×66。 */
static D3D12DDIARG_CREATERESOURCE_0109
feedback_texture_desc(DXGI_FORMAT format, unsigned rw, unsigned rh)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      texture_desc(format, 256, 256, 2, 9,
                   (D3D12DDI_RESOURCE_FLAGS_0003)(
                      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                      D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK));

   desc.SamplerFeedbackMipRegion.Width = rw;
   desc.SamplerFeedbackMipRegion.Height = rh;
   desc.SamplerFeedbackMipRegion.Depth = 1;
   return desc;
}

/* 假后端记录里最后一笔绘制一节的调用；没有记录时返回 NULL。 */
static const struct d3d12_fake_backend_draw_call *
last_draw_call(void)
{
   int n = d3d12_fake_backend_draw_call_count();

   return n > 0 ? d3d12_fake_backend_draw_call(n - 1) : NULL;
}

/* 核对图像拷贝的第 index 个区域：两端 aspect、mip、层范围相同，偏移 0。 */
static void
check_image_region(const struct d3d12_fake_backend_draw_call *call,
                   uint32_t index, uint32_t aspects, uint32_t mip,
                   uint32_t layers, uint32_t width, uint32_t height,
                   uint32_t depth)
{
   const struct d3d12_fake_backend_copy_region *region;

   CHECK(call != NULL && call->copy_region_count > index);
   if (call == NULL || call->copy_region_count <= index)
      return;
   region = &call->copy_regions[index];
   CHECK(region->aspects == aspects && region->dst_aspects == aspects);
   CHECK(region->mip_level == mip && region->dst_mip_level == mip);
   CHECK(region->base_layer == 0 && region->dst_base_layer == 0);
   CHECK(region->layer_count == layers && region->dst_layer_count == layers);
   CHECK(region->offset[0] == 0 && region->offset[1] == 0 &&
         region->offset[2] == 0);
   CHECK(region->dst_offset[0] == 0 && region->dst_offset[1] == 0 &&
         region->dst_offset[2] == 0);
   CHECK(region->extent[0] == width && region->extent[1] == height &&
         region->extent[2] == depth);
}

/* ResourceCopy 按资源类型分派（与 vkd3d-proton 的 CopyResource 相同）：
 *   - 两个 R8G8B8A8_UNORM 32×32、2 层、4 级 mip 的纹理经 cmd_copy_image 每级
 *     一个区域，区域覆盖 2 层，大小逐级减半；
 *   - 两个 D24_UNORM_S8_UINT 纹理按平面各一个区域（深度、模板）；
 *   - 缓冲与纹理、形状不同、块字节数不同的组合写原因跳过，列表仍在录制态；
 *   - CopyBufferRegion 收到纹理写原因跳过，不把空缓冲交给后端；
 *   - cmd_copy_image 失败时进入出错态。 */
static void
case_resource_copy_textures(void)
{
   const struct d3d12_fake_backend_draw_call *call;
   int draws, cmds, cb_at;

   CHECK(create_texture(tex_heap_a, tex_res_a,
                        texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 32, 32, 2, 4,
                                     D3D12DDI_RESOURCE_FLAG_0003_NONE),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   CHECK(create_texture(tex_heap_b, tex_res_b,
                        texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 32, 32, 2, 4,
                                     D3D12DDI_RESOURCE_FLAG_0003_NONE),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();

   /* 两个颜色纹理：4 个区域，mip i 的大小 32 >> i。 */
   draws = d3d12_fake_backend_draw_call_count();
   cmds = d3d12_fake_backend_cmd_call_count();
   call_resource_copy(list_mem, tex_res_a, tex_res_b);
   CHECK(d3d12_fake_backend_draw_call_count() == draws + 1);
   CHECK(d3d12_fake_backend_cmd_call_count() == cmds);
   call = last_draw_call();
   CHECK(call != NULL && strcmp(call->name, "draw:copy_image") == 0);
   if (call != NULL) {
      CHECK(call->copy_src_image == texture_image(tex_res_b));
      CHECK(call->copy_dst_image == texture_image(tex_res_a));
      CHECK(call->copy_region_count == 4);
   }
   for (uint32_t i = 0; i < 4; i++)
      check_image_region(call, i, D3D12_IMAGE_ASPECT_COLOR, i, 2, 32u >> i,
                         32u >> i, 1);

   /* 缓冲与纹理：类型不配，写原因跳过，列表不进入出错态。 */
   sink_reset();
   draws = d3d12_fake_backend_draw_call_count();
   cmds = d3d12_fake_backend_cmd_call_count();
   call_resource_copy(list_mem, res_mem_dst, tex_res_b);
   call_resource_copy(list_mem, tex_res_a, res_mem_dst);
   CHECK(d3d12_fake_backend_draw_call_count() == draws);
   CHECK(d3d12_fake_backend_cmd_call_count() == cmds);
   CHECK(sink_contains("are not both buffers or both textures"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* CopyBufferRegion 的一端是纹理：写原因跳过。 */
   sink_reset();
   call_copy_region(list_mem, tex_res_a, 0, res_mem_dst, 0, 64);
   call_copy_region(list_mem, res_mem_dst, 0, tex_res_a, 0, 64);
   CHECK(d3d12_fake_backend_cmd_call_count() == cmds);
   CHECK(sink_contains("Dst resource"));
   CHECK(sink_contains("is not a buffer, the copy is skipped"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 形状不同：mip 级数 4 与 1。 */
   CHECK(create_texture(tex_heap_c, tex_res_c,
                        texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 32, 32, 2, 1,
                                     D3D12DDI_RESOURCE_FLAG_0003_NONE),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   sink_reset();
   call_resource_copy(list_mem, tex_res_a, tex_res_c);
   CHECK(d3d12_fake_backend_draw_call_count() == draws);
   CHECK(sink_contains("differ in shape"));
   destroy_buffer(tex_heap_c, tex_res_c);

   /* 块字节数不同：R8G8B8A8（4 字节）与 R16G16B16A16（8 字节）同形状。 */
   CHECK(create_texture(tex_heap_c, tex_res_c,
                        texture_desc(DXGI_FORMAT_R16G16B16A16_UNORM, 32, 32, 2,
                                     4, D3D12DDI_RESOURCE_FLAG_0003_NONE),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   sink_reset();
   call_resource_copy(list_mem, tex_res_a, tex_res_c);
   CHECK(d3d12_fake_backend_draw_call_count() == draws);
   CHECK(sink_contains("have different block sizes"));
   destroy_buffer(tex_heap_c, tex_res_c);

   /* 后端失败：进入出错态并报一次。 */
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);
   d3d12_fake_backend_fail_cmd_copy_image(E_OUTOFMEMORY);
   sink_reset();
   call_resource_copy(list_mem, tex_res_a, tex_res_b);
   d3d12_fake_backend_fail_cmd_copy_image(S_OK);
   CHECK(sink_contains("backend cmd_copy_image returned HRESULT"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_OUTOFMEMORY);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   end_recording(list_mem);
   destroy_buffer(tex_heap_a, tex_res_a);
   destroy_buffer(tex_heap_b, tex_res_b);

   /* 两个 D24_UNORM_S8_UINT：平面 0 深度、平面 1 模板各一个区域。 */
   CHECK(create_texture(tex_heap_a, tex_res_a,
                        texture_desc(DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1,
                                     1,
                                     D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL),
                        D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES) == S_OK);
   CHECK(create_texture(tex_heap_b, tex_res_b,
                        texture_desc(DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1,
                                     1,
                                     D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL),
                        D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES) == S_OK);
   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   draws = d3d12_fake_backend_draw_call_count();
   call_resource_copy(list_mem, tex_res_a, tex_res_b);
   CHECK(d3d12_fake_backend_draw_call_count() == draws + 1);
   call = last_draw_call();
   CHECK(call != NULL && call->copy_region_count == 2);
   check_image_region(call, 0, D3D12_IMAGE_ASPECT_DEPTH, 0, 1, 64, 64, 1);
   check_image_region(call, 1, D3D12_IMAGE_ASPECT_STENCIL, 0, 1, 64, 64, 1);
   end_recording(list_mem);
   destroy_buffer(tex_heap_a, tex_res_a);
   destroy_buffer(tex_heap_b, tex_res_b);
   destroy_buffer(heap_mem_dst, res_mem_dst);
}

/* ResourceCopy 的深度模板与颜色（同 CopyTextureRegion 的判定
 * d3d12_tcopy_formats_copyable）：
 *   - D32_FLOAT（深度模板）到 R32_FLOAT：一个区域，源 aspect 是深度、目的是颜色
 *     （假后端缺省报内部设备启用了 maintenance8，Vulkan 的
 *     formats-compatible-zs-color 名单含这一对）；
 *   - D16_UNORM（深度模板）到 R32_UINT：不在名单里，写原因跳过；
 *   - 图形能力里 maintenance8 为假时 D32_FLOAT 到 R32_FLOAT 写原因跳过，原因行写出
 *     maintenance8=0。三种跳过都不进入出错态。 */
static void
case_resource_copy_depth_color(void)
{
   const struct d3d12_fake_backend_draw_call *call;
   const struct d3d12_fake_backend_copy_region *region;
   struct d3d12_gfx_caps caps;
   int draws;

   CHECK(create_texture(tex_heap_a, tex_res_a,
                        texture_desc(DXGI_FORMAT_D32_FLOAT, 64, 64, 1, 1,
                                     D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL),
                        D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES) == S_OK);
   CHECK(create_texture(tex_heap_b, tex_res_b,
                        texture_desc(DXGI_FORMAT_R32_FLOAT, 64, 64, 1, 1,
                                     D3D12DDI_RESOURCE_FLAG_0003_NONE),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   CHECK(create_texture(tex_heap_c, tex_res_c,
                        texture_desc(DXGI_FORMAT_D16_UNORM, 64, 64, 1, 1,
                                     D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL),
                        D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES) == S_OK);
   CHECK(create_texture(heap_mem_dst, res_mem_dst,
                        texture_desc(DXGI_FORMAT_R32_UINT, 64, 64, 1, 1,
                                     D3D12DDI_RESOURCE_FLAG_0003_NONE),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();

   /* D32_FLOAT 到 R32_FLOAT：源深度、目的颜色各一个 aspect。 */
   draws = d3d12_fake_backend_draw_call_count();
   call_resource_copy(list_mem, tex_res_b, tex_res_a);
   CHECK(d3d12_fake_backend_draw_call_count() == draws + 1);
   call = last_draw_call();
   CHECK(call != NULL && strcmp(call->name, "draw:copy_image") == 0);
   if (call != NULL && call->copy_region_count == 1) {
      region = &call->copy_regions[0];
      CHECK(call->copy_src_image == texture_image(tex_res_a));
      CHECK(call->copy_dst_image == texture_image(tex_res_b));
      CHECK(region->aspects == D3D12_IMAGE_ASPECT_DEPTH);
      CHECK(region->dst_aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(region->extent[0] == 64 && region->extent[1] == 64 &&
            region->extent[2] == 1);
   } else {
      CHECK(!"D32_FLOAT to R32_FLOAT: expected one region");
   }
   CHECK(!sink_contains("the copy is skipped"));

   /* D16_UNORM 到 R32_UINT：名单外（16 位深度只对 R16 族），写原因跳过。 */
   sink_reset();
   draws = d3d12_fake_backend_draw_call_count();
   call_resource_copy(list_mem, res_mem_dst, tex_res_c);
   CHECK(d3d12_fake_backend_draw_call_count() == draws);
   CHECK(sink_contains("formats-compatible-zs-color"));
   CHECK(sink_contains("maintenance8=1"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* maintenance8 为假：名单内的 D32_FLOAT 到 R32_FLOAT 同样跳过（sink_reset 清掉
    * 日志的去重记录，同一原因再写一次）。 */
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.maintenance8 = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   sink_reset();
   draws = d3d12_fake_backend_draw_call_count();
   call_resource_copy(list_mem, tex_res_b, tex_res_a);
   CHECK(d3d12_fake_backend_draw_call_count() == draws);
   CHECK(sink_contains("maintenance8=0"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   d3d12_fake_backend_set_gfx_caps(NULL);

   end_recording(list_mem);
   destroy_buffer(tex_heap_a, tex_res_a);
   destroy_buffer(tex_heap_b, tex_res_b);
   destroy_buffer(tex_heap_c, tex_res_c);
   destroy_buffer(heap_mem_dst, res_mem_dst);
}

/* ResourceCopy 的反馈图一支：
 *   - 两端同描述（256×256、区域 8×8、9 级 mip、2 层）经 cmd_copy_image 一个
 *     区域，范围是填充尺寸 35×35×1，层数 2；
 *   - 两端 mip 区域不同（8×8 与 4×4）写原因跳过；
 *   - 一侧是反馈图、另一侧是普通纹理写原因跳过。三种情况都不进入出错态。 */
static void
case_resource_copy_feedback(void)
{
   const struct d3d12_fake_backend_draw_call *call;
   int draws, cmds;

   CHECK(create_texture(fb_heap_a, fb_res_a,
                        feedback_texture_desc(
                           DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 8, 8),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   CHECK(create_texture(fb_heap_b, fb_res_b,
                        feedback_texture_desc(
                           DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 8, 8),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   CHECK(create_texture(fb_heap_c, fb_res_c,
                        feedback_texture_desc(
                           DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 4, 4),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);
   CHECK(create_texture(tex_heap_a, tex_res_a,
                        texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256, 2, 9,
                                     D3D12DDI_RESOURCE_FLAG_0003_NONE),
                        D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) == S_OK);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();

   /* 同描述：一个区域，35×35×1，层 0+2。 */
   draws = d3d12_fake_backend_draw_call_count();
   cmds = d3d12_fake_backend_cmd_call_count();
   call_resource_copy(list_mem, fb_res_a, fb_res_b);
   CHECK(d3d12_fake_backend_draw_call_count() == draws + 1);
   CHECK(d3d12_fake_backend_cmd_call_count() == cmds);
   call = last_draw_call();
   CHECK(call != NULL && strcmp(call->name, "draw:copy_image") == 0);
   if (call != NULL) {
      CHECK(call->copy_src_image == texture_image(fb_res_b));
      CHECK(call->copy_dst_image == texture_image(fb_res_a));
      CHECK(call->copy_region_count == 1);
   }
   check_image_region(call, 0, D3D12_IMAGE_ASPECT_COLOR, 0, 2, 35, 35, 1);
   CHECK(!sink_contains("the copy is skipped"));

   /* mip 区域不同：描述不同，写原因跳过。 */
   sink_reset();
   draws = d3d12_fake_backend_draw_call_count();
   call_resource_copy(list_mem, fb_res_a, fb_res_c);
   CHECK(d3d12_fake_backend_draw_call_count() == draws);
   CHECK(sink_contains("have different descriptions"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 一侧是反馈图：写原因跳过。 */
   sink_reset();
   draws = d3d12_fake_backend_draw_call_count();
   call_resource_copy(list_mem, fb_res_a, tex_res_a);
   CHECK(d3d12_fake_backend_draw_call_count() == draws);
   CHECK(sink_contains("only one of the two is a sampler feedback map"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   end_recording(list_mem);
   destroy_buffer(fb_heap_c, fb_res_c);
   destroy_buffer(fb_heap_b, fb_res_b);
   destroy_buffer(fb_heap_a, fb_res_a);
   destroy_buffer(tex_heap_a, tex_res_a);
}

/* 立即写入（下标 56）：三种模式与模式 3（未定取值）及 0x80000000（按枚举类型
 * 读回为负）、未对齐、不在任何缓冲内、pModes 为空与 Count 0。两个缓冲建在同一个
 * 堆的两个 64 KiB 放置位置上（假后端对每个内存对象交回同一个地址，提交缓冲会同
 * 址）。查找表只有堆的一条：两个缓冲都写进堆的 VkBuffer，B 的偏移从 0x10000
 * 起。 */
static void
case_write_buffer_immediate(void)
{
   D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 params[16];
   D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 modes[16];
   void *buf_a;
   void *buf_b;
   uint64_t addr_a;
   uint64_t addr_b;
   unsigned i;
   int n;

   CHECK(create_heap_only(heap_mem_dst, 131072) == S_OK);
   CHECK(create_placed_buffer(heap_mem_dst, res_mem_dst, 0) == S_OK);
   CHECK(create_placed_buffer(heap_mem_dst, res_mem_src, 0x10000) == S_OK);
   buf_a = backend_buffer(res_mem_dst);
   buf_b = backend_buffer(res_mem_src);
   addr_a = d3d12_resource_address((const struct d3d12_resource *)res_mem_dst);
   addr_b = d3d12_resource_address((const struct d3d12_resource *)res_mem_src);
   /* 两个放置缓冲引用同一个堆的 VkBuffer：在记录里是同一个指针，区分靠偏移
    * （B 在堆里从 0x10000 起）。 */
   CHECK(buf_a != NULL && buf_a == buf_b);
   CHECK(addr_a != 0 && addr_b == addr_a + 0x10000);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   /* 16 个参数、三种模式：前四个写 A（第 2 个 MARKER_IN、第 3 个 MARKER_OUT），
    * 其余 12 个按 DEFAULT 写 B。模式 3（单测按"未定/未指定"输入）另行单独调。 */
   memset(params, 0, sizeof(params));
   memset(modes, 0, sizeof(modes));
   params[0].Dst = addr_a;
   params[0].Value = 0x11111111u;
   params[1].Dst = addr_a + 0x40;
   params[1].Value = 0x22222222u;
   modes[2] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_IN;
   params[2].Dst = addr_a + 0x80;
   params[2].Value = 0x33333333u;
   modes[3] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT;
   params[3].Dst = addr_a + 0xc0;
   params[3].Value = 0x44444444u;
   for (i = 4; i < 16; i++) {
      params[i].Dst = addr_b + (UINT64)i * 4;
      params[i].Value = 0x01000000u + i;
   }
   call_wbi(list_mem, 16, params, modes);
   /* 16 次更新加 MARKER_OUT 的一条屏障；MARKER_IN 不插屏障。 */
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 17);
   check_update_at(n, buf_a, 0, 0x11111111u);
   check_update_at(n + 1, buf_a, 0x40, 0x22222222u);
   check_update_at(n + 2, buf_a, 0x80, 0x33333333u);
   check_marker_barrier_at(n + 3);
   check_update_at(n + 4, buf_a, 0xc0, 0x44444444u);
   for (i = 4; i < 16; i++)
      check_update_at(n + 1 + (int)i, buf_b, 0x10000 + (UINT64)i * 4,
                      0x01000000u + i);

   /* 模式 3（未定取值）：写一行原因、跳过该参数，其余参数仍然处理。 */
   sink_reset();
   memset(params, 0, sizeof(params));
   memset(modes, 0, sizeof(modes));
   params[0].Dst = addr_a;
   params[0].Value = 1;
   params[1].Dst = addr_a + 4;
   params[1].Value = 2;
   modes[0] = (D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032)3;
   n = d3d12_fake_backend_cmd_call_count();
   call_wbi(list_mem, 2, params, modes);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   check_update_at(n, buf_a, 4, 2);
   CHECK(sink_contains("is not one of D3D12DDI_WRITEBUFFERIMMEDIATE_MODE"));

   /* 模式 0x80000000（枚举类型与 int 兼容，按枚举读回为负）：同样写原因、
    * 跳过该参数、不写缓冲。n 沿用模式 3 一例的基数：该例之后后端恰有一次
    * 更新，本例不再新增。 */
   sink_reset();
   memset(params, 0, sizeof(params));
   memset(modes, 0, sizeof(modes));
   params[0].Dst = addr_a;
   params[0].Value = 5;
   modes[0] = (D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032)0x80000000u;
   call_wbi(list_mem, 1, params, modes);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   CHECK(sink_contains("is not one of D3D12DDI_WRITEBUFFERIMMEDIATE_MODE"));

   /* 未对齐：目的地址不按 4 字节对齐，跳过。 */
   sink_reset();
   memset(params, 0, sizeof(params));
   params[0].Dst = addr_a + 2;
   params[0].Value = 3;
   call_wbi(list_mem, 1, params, NULL);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   CHECK(sink_contains("is not 4-byte aligned"));

   /* 不在任何缓冲内：地址越过两个缓冲的区间，跳过。 */
   sink_reset();
   memset(params, 0, sizeof(params));
   params[0].Dst = addr_b + 0x10000 + 0x100000;
   params[0].Value = 4;
   call_wbi(list_mem, 1, params, NULL);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 1);
   CHECK(sink_contains("is not inside any created buffer"));

   /* pModes 为空按 DEFAULT；Count 0 什么也不录。 */
   sink_reset();
   memset(params, 0, sizeof(params));
   params[0].Dst = addr_b;
   params[0].Value = 0x55555555u;
   call_wbi(list_mem, 1, params, NULL);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   check_update_at(n + 1, buf_b, 0x10000, 0x55555555u);
   call_wbi(list_mem, 0, params, modes);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   CHECK(!sink_contains("the parameter is skipped"));

   end_recording(list_mem);
   /* 先拆缓冲 B（连同堆），再拆缓冲 A（堆已拆成零值，销毁为空操作）。 */
   destroy_buffer(heap_mem_dst, res_mem_src);
   destroy_buffer(heap_mem_dst, res_mem_dst);
}

/* 立即写入的后端缺失：更新与 MARKER_OUT 的屏障各按录制中的失败处理，报一次并
 * 进入出错态；出错态的立即写入按"忽略"接受。 */
static void
case_wbi_backend_missing(void)
{
   const struct d3d12_device_backend *saved_backend = dev_mem.backend;
   D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 params[1];
   D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 modes[1];
   int cb_at;
   int n;

   CHECK(create_heap_only(heap_mem_dst, 131072) == S_OK);
   CHECK(create_placed_buffer(heap_mem_dst, res_mem_dst, 0) == S_OK);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);

   memset(params, 0, sizeof(params));
   memset(modes, 0, sizeof(modes));
   modes[0] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT;
   params[0].Dst =
      d3d12_resource_address((const struct d3d12_resource *)res_mem_dst);
   params[0].Value = 7;

   dev_mem.backend = NULL;
   call_wbi(list_mem, 1, params, modes);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("no command barrier backend"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_FAIL);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);

   /* 出错态：不再报、不写行、后端不被调到。 */
   sink_reset();
   modes[0] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT;
   call_wbi(list_mem, 1, params, modes);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(!sink_contains("no command"));
   /* 换回假表再收尾：池的销毁要经后端表（case_backend_missing 同一写法）。 */
   dev_mem.backend = saved_backend;
   end_recording(list_mem);

   /* 另一张列表核"更新一项缺失"：DEFAULT 直接走到 cmd_update_buffer 的空指针。 */
   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);

   dev_mem.backend = NULL;
   call_wbi(list_mem, 1, params, modes);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("no command update backend"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);

   /* 换回假表收尾（上面已换回；这一行防的是两段之间有人改了表）。 */
   dev_mem.backend = saved_backend;
   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
}

/* 状态转换表：已建与已关闭的列表拒绝，后端不被调到。 */
static void
case_state_gates(void){
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   CHECK(create_buffer(heap_mem_src, res_mem_src, 65536) == S_OK);

   /* 已建：第一次复位之前没有命令缓冲。 */
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   CHECK(create_list(list_mem) == S_OK);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();

   call_copy_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 4096);
   call_atomic_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 4);
   call_resource_copy(list_mem, res_mem_dst, res_mem_src);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("is created, the call is rejected"));

   /* 已关闭：复位取用、关闭的全局屏障与结束命令缓冲各记一笔，拷贝不被调到。 */
   sink_reset();
   reset_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   /* 取用（n）、屏障（n+1）、结束（n+2）。 */
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   {
      const struct d3d12_fake_backend_cmd_call *barrier =
         d3d12_fake_backend_cmd_call(n + 1);

      CHECK(barrier != NULL && strcmp(barrier->name, "cmd:barrier") == 0);
   }

   sink_reset();
   call_copy_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 4096);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
   CHECK(sink_contains("is closed, the call is rejected"));

   destroy_list(list_mem);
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
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_buffer(heap_mem_src, res_mem_src);
}

/* 后端缺失：报 E_FAIL 一次并进入出错态；出错态的拷贝按"忽略"接受，不再报。
 * 后端表直接换设备的字段（d3d12_device_set_backend_for_test 只改下一次建设备
 * 用的缺省表，本用例的设备已建出），收尾换回（d3d12_cmd_list_test.c 同一写法）。 */
static void
case_backend_missing(void)
{
   const struct d3d12_device_backend *saved_backend = dev_mem.backend;
   int cb_at;
   int n;

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   CHECK(create_buffer(heap_mem_src, res_mem_src, 65536) == S_OK);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   n = d3d12_fake_backend_cmd_call_count();
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);

   dev_mem.backend = NULL;

   call_copy_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 4096);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(sink_contains("no command copy backend"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_FAIL);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);

   /* 出错态：同一原因不再报、不写行、后端不被调到（报一次的口径）。 */
   sink_reset();
   call_copy_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 4096);
   call_atomic_region(list_mem, res_mem_dst, 0, res_mem_src, 0, 4);
   call_resource_copy(list_mem, res_mem_dst, res_mem_src);
   CHECK(d3d12_fake_backend_cmd_call_count() == n);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(!sink_contains("no command copy backend"));
   CHECK(!sink_contains("the copy is skipped"));

   /* 换回假表：列表已在出错态，销毁是唯一的出路。 */
   dev_mem.backend = saved_backend;
   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_buffer(heap_mem_src, res_mem_src);
}

/* 全部用例走完之后分配数回到基线。 */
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

   case_table_entries();
   case_copy_offsets_lengths();
   case_copy_out_of_range();
   case_invalid_resources();
   case_same_buffer_overlap();
   case_atomic_copy();
   case_resource_copy();
   case_copy_placed();
   case_resource_copy_textures();
   case_resource_copy_depth_color();
   case_resource_copy_feedback();
   case_write_buffer_immediate();
   case_wbi_backend_missing();
   case_state_gates();
   case_backend_missing();
   case_allocations_balanced();

   destroy_device();

   if (fails != 0) {
      fprintf(stderr, "d3d12_cmd_copy_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_cmd_copy_test: ok\n");
   return 0;
}
