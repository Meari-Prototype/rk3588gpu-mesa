/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 两个解析入口 pfnResourceResolveSubresource 与
 * pfnResourceResolveSubresourceRegion 的单测（meson test，套件 d3d12，名称
 * D12-RT-RSLV；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_command_lists 装进命令列表表之后调用，与运行时走
 * 的是同一条路。设备、纹理、池、录制器与列表都用假后端与假运行时建出；适配器
 * 用假运行时打开并经 pfnFillDDITable 记下 0 号命令列表表的句柄。
 *
 * 用例与模块文档 rk3588gpu-win/docs/d3d12/render-targets/resolve/ 的"电脑上的检查"逐条对应：
 *   1. 按区填表：两个解析入口装进下标 14 与 54。
 *   2. AVERAGE：ms（4 采样）整子资源解析进 ss（1 采样），假后端收到的图像、
 *      区域逐字段、方式（0x2）、模板方式与转换位逐项核对；关键行有入口名。
 *   3. MIN 带源矩形：矩形 (8,8)-(40,24) 解析到目的 (4,4)，方式 0x4。
 *   4. MAX 与深度面：D24_UNORM_S8_UINT 的平面 0，方式 0x8、模板方式 0。
 *   5. MIN 与模板面：平面 1，一面取 SAMPLE_ZERO（0x1）、模板面取 MIN（0x4）。
 *   6. DECOMPRESS 原地：同一资源同一子资源，什么也不录、不写拒绝行。
 *   7. DECOMPRESS 拷贝：同一资源不同位置，录一个 copy_image 区域。
 *   8. 采样器反馈的编码：MinMip 256×256、区域 8×8 编到 32×32 的 R8_UINT，
 *      一次派发 4×4×1 工作组，两端的存储视图各取 0 级、0 层。
 *   9. 采样器反馈的解码：MipRegionUsed 64×64、区域 4×4、7 级、2 层、子资源
 *      UINT_MAX，14 趟派发逐层逐级，工作组数按各级解码尺寸，级与级之间 12 条
 *      计算到计算的屏障。
 *   10. MipRegionUsed 的单个子资源 9（9 级 mip 的资源里是第 1 层第 0 级）：
 *      一次派发，视图的层为 1、级为 0。
 *   11. 采样器反馈的拒绝：另一端不是 R8_UINT（按 Format 写原因）与另一端
 *      没有 ALLOW_UNORDERED_ACCESS（按 Flags 写原因）各一组，不派发。
 *   12. 格式不同族：B8G8R8A8_UNORM 对 R8G8B8A8_UNORM 的两端，写原因跳过。
 *   13. 子资源越界：源只有 1 层 1 级，子资源 1 写原因跳过。
 *   14. 目的句柄为空：写原因跳过。
 *   15. 源资源没建出：写原因跳过。
 *   16. 渲染通道：开着的通道在解析之前结束（经公共解析）。
 *   17. 后端失败：写原因、报一次、进入出错态。
 *   18. 状态门：已关闭的列表被公共解析拒绝。
 *   19. 生命周期：全部对象拆掉之后分配数回到基线。
 */
// 文档：D12-RT-RSLV

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_resolve.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_format.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_resource.h"

static const struct d3d12_policy_input accept_input = {
   "d3d12cmdresolvetest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* 纹理的运行时私有内存。采样器反馈的三组各有一张反馈图与一张 R8_UINT，另有
 * 一组"R8_UINT 不带 UAV"的反馈图与纹理，用于拒绝行。资源私有内存的测试缓冲：
 * 长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t ms_heap[64], ms_res[96];
static uint64_t ss_heap[64], ss_res[96];
static uint64_t ms_ds_heap[64], ms_ds_res[96];
static uint64_t ss_ds_heap[64], ss_ds_res[96];
static uint64_t zero_res[64];
static uint64_t fb_min_heap[64], fb_min_res[96];
static uint64_t r8_min_heap[64], r8_min_res[96];
static uint64_t fb_mr_heap[64], fb_mr_res[96];
static uint64_t r8_mr_heap[64], r8_mr_res[96];
static uint64_t fb_one_heap[64], fb_one_res[96];
static uint64_t r8_one_heap[64], r8_one_res[96];
static uint64_t r8_nouav_heap[64], r8_nouav_res[96];

/* 派发与"级与级之间的计算屏障"的收集：内部着色器的派发经本文件的捕获表
 * （假后端表的一份副本）记下每一趟的组数，14 趟会把假后端的 32 条命令记录用完，
 * 因此不靠记录表数。屏障只数源与目的都是计算阶段、两边都带着色器写的那些。 */
#define TEST_SFB_PASSES 32
static const struct d3d12_device_backend *fake_backend_origin;
static struct d3d12_device_backend capture_backend;
static struct d3d12_cmd_backend capture_cmd;
static unsigned capture_dispatch_count;
static uint32_t capture_groups[TEST_SFB_PASSES][3];
static unsigned capture_mip_barriers;

static HRESULT
capture_cmd_dispatch(struct d3d12_device *dev, void *cmdbuf, uint32_t x,
                     uint32_t y, uint32_t z)
{
   if (capture_dispatch_count < TEST_SFB_PASSES) {
      capture_groups[capture_dispatch_count][0] = x;
      capture_groups[capture_dispatch_count][1] = y;
      capture_groups[capture_dispatch_count][2] = z;
   }
   capture_dispatch_count++;
   return fake_backend_origin->cmd->cmd_dispatch(dev, cmdbuf, x, y, z);
}

static HRESULT
capture_cmd_barrier(struct d3d12_device *dev, void *cmdbuf,
                    uint64_t src_stages, uint64_t src_access,
                    uint64_t dst_stages, uint64_t dst_access)
{
   if (src_stages == D3D12_CMD_STAGE_COMPUTE_SHADER &&
       dst_stages == D3D12_CMD_STAGE_COMPUTE_SHADER &&
       (src_access & D3D12_CMD_ACCESS_SHADER_WRITE) != 0 &&
       (dst_access & D3D12_CMD_ACCESS_SHADER_WRITE) != 0)
      capture_mip_barriers++;
   return fake_backend_origin->cmd->cmd_barrier(dev, cmdbuf, src_stages, src_access,
                                           dst_stages, dst_access);
}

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
   /* 假后端表的副本：只换派发与屏障两项做收集，其余照交回的表。 */
   fake_backend_origin = d3d12_fake_backend_table();
   capture_backend = *fake_backend_origin;
   capture_cmd = *capture_backend.cmd;
   capture_cmd.cmd_dispatch = capture_cmd_dispatch;
   capture_cmd.cmd_barrier = capture_cmd_barrier;
   capture_backend.cmd = &capture_cmd;
   dev_mem.backend = &capture_backend;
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

/* ---- 纹理 ------------------------------------------------------------------ */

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

/* 一张采样器反馈图：两种不透明格式之一，宽高是配对纹理的虚拟尺寸，mip 数与
 * 层数同配对纹理，mip 区域每一维是 2 的幂。反馈图一律带
 * ALLOW_UNORDERED_ACCESS 与 SAMPLER_FEEDBACK 两位。 */
static HRESULT
create_feedback(uint64_t *heap_mem, uint64_t *res_mem, DXGI_FORMAT format,
                UINT width, UINT height, UINT16 mips, UINT16 layers,
                UINT region_width, UINT region_height)
{
   unsigned flags = (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                    (unsigned)D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK;
   D3D12DDIARG_CREATERESOURCE_0109 desc = texture_desc(
      format, width, height, layers, mips,
      (D3D12DDI_RESOURCE_FLAGS_0003)flags);

   desc.SamplerFeedbackMipRegion.Width = region_width;
   desc.SamplerFeedbackMipRegion.Height = region_height;
   desc.SamplerFeedbackMipRegion.Depth = 1;
   return create_texture(heap_mem, res_mem, desc,
                         D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES);
}

/* 转码另一端的 R8_UINT 纹理：uav 为假时不带 ALLOW_UNORDERED_ACCESS（拒绝行用）。 */
static HRESULT
create_transcode_texture(uint64_t *heap_mem, uint64_t *res_mem, UINT width,
                         UINT height, UINT16 mips, UINT16 layers, bool uav)
{
   unsigned flags = uav
                       ? (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS
                       : 0u;
   D3D12DDIARG_CREATERESOURCE_0109 desc = texture_desc(
      DXGI_FORMAT_R8_UINT, width, height, layers, mips,
      (D3D12DDI_RESOURCE_FLAGS_0003)flags);

   return create_texture(heap_mem, res_mem, desc,
                         D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES);
}

static void
create_resources(void)
{
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc = texture_desc(
         DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1,
         D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);

      desc.SampleDesc.Count = 4;
      CHECK(create_texture(ms_heap, ms_res, desc,
                           D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES) == S_OK);
   }
   CHECK(create_texture(ss_heap, ss_res,
                        texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1,
                                     D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET),
                        D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES) == S_OK);
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc = texture_desc(
         DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1, 1,
         D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);

      desc.SampleDesc.Count = 4;
      CHECK(create_texture(ms_ds_heap, ms_ds_res, desc,
                           D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES) == S_OK);
   }
   CHECK(create_texture(
            ss_ds_heap, ss_ds_res,
            texture_desc(DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1, 1,
                         D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL),
            D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES) == S_OK);
   /* 采样器反馈的三组：MinMip 256×256 区域 8×8 对 32×32；MipRegionUsed
    * 64×64 区域 4×4、7 级、2 层对 16×16/7 级；另一张 9 级的 MipRegionUsed
    * 用于单个子资源 9（第 1 层第 0 级）。 */
   CHECK(create_feedback(fb_min_heap, fb_min_res,
                         DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256, 256,
                         9, 1, 8, 8) == S_OK);
   CHECK(create_transcode_texture(r8_min_heap, r8_min_res, 32, 32, 1, 1,
                                  true) == S_OK);
   CHECK(create_feedback(fb_mr_heap, fb_mr_res,
                         DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE,
                         64, 64, 7, 2, 4, 4) == S_OK);
   /* 转码纹理的宽高要容得下配对 mip 数的整条 mip 链（16×16 只有 5 级，装不下
    * 7 级；256×256 才是 9 级），因此大一级建。 */
   CHECK(create_transcode_texture(r8_mr_heap, r8_mr_res, 64, 64, 7, 2,
                                  true) == S_OK);
   CHECK(create_feedback(fb_one_heap, fb_one_res,
                         DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE,
                         256, 256, 9, 2, 4, 4) == S_OK);
   CHECK(create_transcode_texture(r8_one_heap, r8_one_res, 256, 256, 9, 2,
                                  true) == S_OK);
   CHECK(create_transcode_texture(r8_nouav_heap, r8_nouav_res, 32, 32, 1, 1,
                                  false) == S_OK);
   memset(zero_res, 0, sizeof(zero_res));
}

static void
destroy_resources(void)
{
   destroy_texture(r8_nouav_heap, r8_nouav_res);
   destroy_texture(r8_one_heap, r8_one_res);
   destroy_texture(fb_one_heap, fb_one_res);
   destroy_texture(r8_mr_heap, r8_mr_res);
   destroy_texture(fb_mr_heap, fb_mr_res);
   destroy_texture(r8_min_heap, r8_min_res);
   destroy_texture(fb_min_heap, fb_min_res);
   destroy_texture(ss_ds_heap, ss_ds_res);
   destroy_texture(ms_ds_heap, ms_ds_res);
   destroy_texture(ss_heap, ss_res);
   destroy_texture(ms_heap, ms_res);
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
   capture_dispatch_count = 0;
   capture_mip_barriers = 0;
   sink_reset();
}

static void
end_case(void)
{
   destroy_list(list_mem);
   destroy_recorder_and_pool();
}

/* ---- 入口的调用辅助 -------------------------------------------------------- */

static D3D12DDI_HRESOURCE
res(uint64_t *mem)
{
   D3D12DDI_HRESOURCE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

static void *
image_of(uint64_t *mem)
{
   return ((struct d3d12_resource *)mem)->texture.image;
}

static void
call_resolve(uint64_t *mem, D3D12DDI_HRESOURCE dst, UINT dst_sub,
             D3D12DDI_HRESOURCE src, UINT src_sub, DXGI_FORMAT format)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnResourceResolveSubresource(hList, dst, dst_sub, src, src_sub,
                                          format);
}

static void
call_resolve_region(uint64_t *mem, D3D12DDI_HRESOURCE dst, UINT dst_sub,
                    UINT dst_x, UINT dst_y, D3D12DDI_HRESOURCE src,
                    UINT src_sub, D3D12DDI_RECT *rect,
                    DXGI_FORMAT format, D3D12DDI_RESOLVE_MODE mode)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   cl_table.pfnResourceResolveSubresourceRegion(hList, dst, dst_sub, dst_x,
                                                dst_y, src, src_sub, rect,
                                                format, mode);
}

static const struct d3d12_fake_backend_draw_call *
last_draw(void)
{
   int n = d3d12_fake_backend_draw_call_count();

   return n > 0 ? d3d12_fake_backend_draw_call(n - 1) : NULL;
}

/* ---- 用例 ------------------------------------------------------------------ */

static void
case_table_entries(void)
{
   CHECK(cl_table.pfnResourceResolveSubresource ==
         d3d12_cmd_list_resolve_subresource);
   CHECK(cl_table.pfnResourceResolveSubresourceRegion ==
         d3d12_cmd_list_resolve_subresource_region);
}

/* AVERAGE 整子资源：ms（4 采样）解析进 ss（1 采样），假后端收到的图像、区域
 * 逐字段、方式与转换位逐项核对，关键行有入口名。 */
static void
case_resolve_average(void)
{
   const struct d3d12_fake_backend_draw_call *call;

   begin_case();
   call_resolve(list_mem, res(ss_res), 0, res(ms_res), 0,
                DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = last_draw();
   CHECK(call != NULL && strcmp(call->name, "draw:resolve_image") == 0);
   if (call != NULL) {
      const struct d3d12_fake_backend_copy_region *r = &call->resolve_region;

      CHECK(call->resolve_src_image == image_of(ms_res));
      CHECK(call->resolve_dst_image == image_of(ss_res));
      CHECK(r->aspects == D3D12_IMAGE_ASPECT_COLOR &&
            r->dst_aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(r->mip_level == 0 && r->base_layer == 0 && r->layer_count == 1);
      CHECK(r->dst_mip_level == 0 && r->dst_base_layer == 0 &&
            r->dst_layer_count == 1);
      CHECK(r->offset[0] == 0 && r->offset[1] == 0 && r->offset[2] == 0);
      CHECK(r->dst_offset[0] == 0 && r->dst_offset[1] == 0 &&
            r->dst_offset[2] == 0);
      CHECK(r->extent[0] == 64 && r->extent[1] == 64 && r->extent[2] == 1);
      CHECK(call->resolve_mode == D3D12_DRAW_RESOLVE_MODE_AVERAGE);
      CHECK(call->resolve_stencil_mode == D3D12_DRAW_RESOLVE_MODE_NONE);
      CHECK(call->resolve_flags == 0);
   }
   CHECK(sink_contains("pfnResourceResolveSubresource: command list"));
   end_case();
}

/* MIN 带源矩形：矩形 (8,8)-(40,24) 解析到目的 (4,4)。 */
static void
case_resolve_region_min(void)
{
   D3D12DDI_RECT rect = { 8, 8, 40, 24 };
   const struct d3d12_fake_backend_draw_call *call;

   begin_case();
   call_resolve_region(list_mem, res(ss_res), 0, 4, 4, res(ms_res), 0, &rect,
                       DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RESOLVE_MODE_MIN);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = last_draw();
   CHECK(call != NULL && strcmp(call->name, "draw:resolve_image") == 0);
   if (call != NULL) {
      const struct d3d12_fake_backend_copy_region *r = &call->resolve_region;

      CHECK(r->offset[0] == 8 && r->offset[1] == 8 && r->offset[2] == 0);
      CHECK(r->dst_offset[0] == 4 && r->dst_offset[1] == 4 &&
            r->dst_offset[2] == 0);
      CHECK(r->extent[0] == 32 && r->extent[1] == 16 && r->extent[2] == 1);
      CHECK(call->resolve_mode == D3D12_DRAW_RESOLVE_MODE_MIN);
   }
   end_case();
}

/* MAX 与深度面：D24_UNORM_S8_UINT 的平面 0（深度）。 */
static void
case_resolve_region_max_depth(void)
{
   const struct d3d12_fake_backend_draw_call *call;

   begin_case();
   call_resolve_region(list_mem, res(ss_ds_res), 0, 0, 0, res(ms_ds_res), 0,
                       NULL, DXGI_FORMAT_D24_UNORM_S8_UINT,
                       D3D12DDI_RESOLVE_MODE_MAX);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = last_draw();
   if (call != NULL) {
      CHECK(call->resolve_region.aspects == D3D12_IMAGE_ASPECT_DEPTH &&
            call->resolve_region.dst_aspects == D3D12_IMAGE_ASPECT_DEPTH);
      CHECK(call->resolve_mode == D3D12_DRAW_RESOLVE_MODE_MAX);
      CHECK(call->resolve_stencil_mode == D3D12_DRAW_RESOLVE_MODE_NONE);
   }
   end_case();
}

/* MIN 与模板面：D24_UNORM_S8_UINT 的平面 1（模板），一面取 SAMPLE_ZERO、
 * 模板一面取 MIN。 */
static void
case_resolve_region_stencil(void)
{
   const struct d3d12_fake_backend_draw_call *call;

   begin_case();
   call_resolve_region(list_mem, res(ss_ds_res), 1, 0, 0, res(ms_ds_res), 1,
                       NULL, DXGI_FORMAT_X24_TYPELESS_G8_UINT,
                       D3D12DDI_RESOLVE_MODE_MIN);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = last_draw();
   if (call != NULL) {
      CHECK(call->resolve_region.aspects == D3D12_IMAGE_ASPECT_STENCIL &&
            call->resolve_region.dst_aspects == D3D12_IMAGE_ASPECT_STENCIL);
      CHECK(call->resolve_mode == D3D12_DRAW_RESOLVE_MODE_SAMPLE_ZERO);
      CHECK(call->resolve_stencil_mode == D3D12_DRAW_RESOLVE_MODE_MIN);
   }
   end_case();
}

/* DECOMPRESS 原地：同一资源同一子资源、源矩形起点等于目的坐标，什么也不录、
 * 不写拒绝行。 */
static void
case_resolve_decompress_in_place(void)
{
   begin_case();
   call_resolve_region(list_mem, res(ms_res), 0, 0, 0, res(ms_res), 0, NULL,
                       DXGI_FORMAT_R8G8B8A8_UNORM,
                       D3D12DDI_RESOLVE_MODE_DECOMPRESS);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(!sink_contains("the resolve is skipped"));
   end_case();
}

/* DECOMPRESS 拷贝：同一资源、源矩形 (0,0)-(8,8) 到目的 (8,8)，录一个拷贝。 */
static void
case_resolve_decompress_copy(void)
{
   D3D12DDI_RECT rect = { 0, 0, 8, 8 };
   const struct d3d12_fake_backend_draw_call *call;

   begin_case();
   call_resolve_region(list_mem, res(ss_res), 0, 8, 8, res(ss_res), 0, &rect,
                       DXGI_FORMAT_R8G8B8A8_UNORM,
                       D3D12DDI_RESOLVE_MODE_DECOMPRESS);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = last_draw();
   CHECK(call != NULL && strcmp(call->name, "draw:copy_image") == 0);
   if (call != NULL) {
      const struct d3d12_fake_backend_copy_region *r = &call->copy_regions[0];

      CHECK(call->copy_src_image == image_of(ss_res) &&
            call->copy_dst_image == image_of(ss_res));
      CHECK(r->aspects == D3D12_IMAGE_ASPECT_COLOR &&
            r->dst_aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(r->mip_level == 0 && r->base_layer == 0 && r->layer_count == 1);
      CHECK(r->dst_mip_level == 0 && r->dst_base_layer == 0 &&
            r->dst_layer_count == 1);
      CHECK(r->offset[0] == 0 && r->offset[1] == 0 && r->offset[2] == 0);
      CHECK(r->dst_offset[0] == 8 && r->dst_offset[1] == 8 &&
            r->dst_offset[2] == 0);
      CHECK(r->extent[0] == 8 && r->extent[1] == 8 && r->extent[2] == 1);
   }
   end_case();
}

/* 一条视图记录按走势核对：feedback 为真时是反馈图的 R32G32_UINT 视图（0 级、
 * 这一层），为假时是 R8_UINT 的转码视图（这一级、这一层）。视图按
 * (资源, 类别, 格式, 级, 层) 缓存在纹理对象里，同一层里反馈图只建一次。 */
static void
check_feedback_view(unsigned index, bool feedback, unsigned layer,
                    unsigned mip)
{
   const struct d3d12_fake_backend_view_call *rec =
      d3d12_fake_backend_view_call(index);

   CHECK(rec != NULL);
   if (rec == NULL)
      return;
   if (feedback) {
      CHECK(rec->format ==
            (uint32_t)d3d12_format_resource_pipe(DXGI_FORMAT_R32G32_UINT,
                                                 false));
      CHECK(rec->base_mip_level == 0 && rec->level_count == 1);
   } else {
      CHECK(rec->format ==
            (uint32_t)d3d12_format_resource_pipe(DXGI_FORMAT_R8_UINT, false));
      CHECK(rec->base_mip_level == mip && rec->level_count == 1);
   }
   CHECK(rec->base_array_layer == layer && rec->layer_count == 1);
}

/* 采样器反馈的编码：MinMip 256×256、区域 8×8 编到 32×32 的 R8_UINT，整个
 * 资源转码（单层）一趟 4×4×1 个工作组。 */
static void
case_feedback_encode_min_mip(void)
{
   begin_case();
   call_resolve_region(
      list_mem, res(fb_min_res), UINT32_MAX, 0, 0, res(r8_min_res), UINT32_MAX,
      NULL, DXGI_FORMAT_R8_UINT,
      D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073);
   CHECK(capture_dispatch_count == 1);
   CHECK(capture_groups[0][0] == 4 && capture_groups[0][1] == 4 &&
         capture_groups[0][2] == 1);
   CHECK(capture_mip_barriers == 0);
   CHECK(d3d12_fake_backend_view_call_count() == 2);
   check_feedback_view(0, true, 0, 0);
   check_feedback_view(1, false, 0, 0);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains("pfnResourceResolveSubresourceRegion: command list"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   end_case();
}

/* 采样器反馈的解码：MipRegionUsed 64×64、区域 4×4、7 级、2 层，子资源
 * UINT_MAX 的整个资源。逐层逐级 14 趟：0 级 2×2 个工作组、1 至 6 级各 1×1；
 * 同一层内级与级之间 6 条计算到计算的屏障，两层共 12 条。 */
static void
case_feedback_decode_mip_used_all(void)
{
   static const uint32_t expect_groups[7][2] = {
      { 2, 2 }, { 1, 1 }, { 1, 1 }, { 1, 1 }, { 1, 1 }, { 1, 1 }, { 1, 1 },
   };
   unsigned pass;

   begin_case();
   call_resolve_region(
      list_mem, res(r8_mr_res), UINT32_MAX, 0, 0, res(fb_mr_res), UINT32_MAX,
      NULL, DXGI_FORMAT_R8_UINT,
      D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073);
   CHECK(capture_dispatch_count == 14);
   for (pass = 0; pass < capture_dispatch_count && pass < TEST_SFB_PASSES;
        pass++) {
      unsigned mip = pass % 7;

      CHECK(capture_groups[pass][0] == expect_groups[mip][0] &&
            capture_groups[pass][1] == expect_groups[mip][1] &&
            capture_groups[pass][2] == 1);
   }
   /* 每层一张反馈图视图（0 级）与七张 R8_UINT 视图（0～6 级）：16 条。 */
   {
      unsigned layer, mip;

      CHECK(d3d12_fake_backend_view_call_count() == 16);
      for (layer = 0; layer < 2; layer++) {
         check_feedback_view(layer * 8, true, layer, 0);
         for (mip = 0; mip < 7; mip++)
            check_feedback_view(layer * 8 + 1 + mip, false, layer, mip);
      }
   }
   CHECK(capture_mip_barriers == 12);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   end_case();
}

/* MipRegionUsed 的单个子资源 9：9 级 mip、2 层、配对 256×256 的资源里是第 1
 * 层第 0 级，一趟派发，0 级解码 64×64 是 8×8 个工作组。 */
static void
case_feedback_decode_mip_used_one(void)
{
   begin_case();
   call_resolve_region(
      list_mem, res(r8_one_res), 9, 0, 0, res(fb_one_res), 9, NULL,
      DXGI_FORMAT_R8_UINT,
      D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073);
   CHECK(capture_dispatch_count == 1);
   CHECK(capture_groups[0][0] == 8 && capture_groups[0][1] == 8 &&
         capture_groups[0][2] == 1);
   CHECK(capture_mip_barriers == 0);
   CHECK(d3d12_fake_backend_view_call_count() == 2);
   check_feedback_view(0, true, 1, 0);
   check_feedback_view(1, false, 1, 0);
   end_case();
}

/* MipRegionUsed 单个子资源两端不同：反馈图子资源 1（第 0 层第 1 级，配对
 * 256×256、区域 4×4，解码 32×32），转码纹理子资源 11（第 1 层第 2 级，64×64）。
 * 一趟派发，覆盖取较小的 32×32，即 4×4 个工作组；反馈图视图取第 0 层，R8_UINT
 * 视图取第 2 级、第 1 层。 */
static void
case_feedback_decode_mip_used_mismatch(void)
{
   begin_case();
   call_resolve_region(
      list_mem, res(r8_one_res), 11, 0, 0, res(fb_one_res), 1, NULL,
      DXGI_FORMAT_R8_UINT,
      D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073);
   CHECK(capture_dispatch_count == 1);
   CHECK(capture_groups[0][0] == 4 && capture_groups[0][1] == 4 &&
         capture_groups[0][2] == 1);
   CHECK(capture_mip_barriers == 0);
   CHECK(d3d12_fake_backend_view_call_count() == 2);
   check_feedback_view(0, true, 0, 0);
   check_feedback_view(1, false, 1, 2);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   end_case();
}

/* 采样器反馈的拒绝：方式 4 的另一端不是 R8_UINT，按 Format 写原因；另一端
 * 没有 ALLOW_UNORDERED_ACCESS，按 Flags 写原因。两组都不派发、列表仍在录制态。 */
static void
case_feedback_rejects(void)
{
   begin_case();
   call_resolve_region(
      list_mem, res(ss_res), 0, 0, 0, res(fb_min_res), 0, NULL,
      DXGI_FORMAT_R8G8B8A8_UNORM,
      D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073);
   CHECK(capture_dispatch_count == 0);
   CHECK(sink_contains("Format="));
   CHECK(sink_contains("the resolve is skipped"));
   end_case();

   begin_case();
   call_resolve_region(
      list_mem, res(fb_min_res), 0, 0, 0, res(r8_nouav_res), 0, NULL,
      DXGI_FORMAT_R8_UINT,
      D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073);
   CHECK(capture_dispatch_count == 0);
   CHECK(sink_contains("Flags=0"));
   CHECK(sink_contains("needs ALLOW_UNORDERED_ACCESS"));
   CHECK(sink_contains("the resolve is skipped"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   end_case();
}

/* 格式不同族：B8G8R8A8_UNORM 与两端的 R8G8B8A8_UNORM，写原因跳过。 */
static void
case_resolve_format_family(void)
{
   begin_case();
   call_resolve(list_mem, res(ss_res), 0, res(ms_res), 0,
                DXGI_FORMAT_B8G8R8A8_UNORM);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains("resolve format family"));
   end_case();
}

/* 子资源越界：源只有 1 层 1 级，子资源 1 越界，写原因跳过。 */
static void
case_resolve_subresource(void)
{
   begin_case();
   call_resolve(list_mem, res(ss_res), 0, res(ms_res), 1,
                DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains("resolve subresource"));
   end_case();
}

/* 目的句柄为空：写原因跳过。 */
static void
case_resolve_null_destination(void)
{
   begin_case();
   call_resolve(list_mem, res(NULL), 0, res(ms_res), 0,
                DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains("destination resource"));
   CHECK(sink_contains("is not a created texture"));
   end_case();
}

/* 源资源没建出（全零的私有内存）：写原因跳过。 */
static void
case_resolve_uncreated_source(void)
{
   begin_case();
   call_resolve(list_mem, res(ss_res), 0, res(zero_res), 0,
                DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains("source resource"));
   end_case();
}

/* 开着的通道在解析之前结束（经公共解析）。 */
static void
case_pass_end(void)
{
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

   call_resolve(list_mem, res(ss_res), 0, res(ms_res), 0,
                DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_fake_backend_draw_call_count() == 3);
   CHECK(strcmp(d3d12_fake_backend_draw_call(1)->name,
                "draw:end_rendering") == 0);
   CHECK(strcmp(d3d12_fake_backend_draw_call(2)->name,
                "draw:resolve_image") == 0);
   end_case();
}

/* 后端失败：写原因、报一次、进入出错态；最后复位注入。 */
static void
case_backend_failure(void)
{
   int cb_at;

   begin_case();
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);
   d3d12_fake_backend_fail_cmd_resolve_image(E_OUTOFMEMORY);
   call_resolve(list_mem, res(ss_res), 0, res(ms_res), 0,
                DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   CHECK(sink_contains("backend cmd_resolve_image returned HRESULT"));
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_OUTOFMEMORY);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   d3d12_fake_backend_fail_cmd_resolve_image(S_OK);
   end_case();
}

/* 已关闭的列表：公共解析写拒绝行。 */
static void
case_state_gates(void)
{
   begin_case();
   close_list(list_mem);
   sink_reset();
   call_resolve(list_mem, res(ss_res), 0, res(ms_res), 0,
                DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains("is closed, the call is rejected"));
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
   case_resolve_average();
   case_resolve_region_min();
   case_resolve_region_max_depth();
   case_resolve_region_stencil();
   case_resolve_decompress_in_place();
   case_resolve_decompress_copy();
   case_feedback_encode_min_mip();
   case_feedback_decode_mip_used_all();
   case_feedback_decode_mip_used_one();
   case_feedback_decode_mip_used_mismatch();
   case_feedback_rejects();
   case_resolve_format_family();
   case_resolve_subresource();
   case_resolve_null_destination();
   case_resolve_uncreated_source();
   case_pass_end();
   case_backend_failure();
   case_state_gates();

   destroy_resources();
   case_allocations_balanced();
   destroy_device();

   printf("d3d12_cmd_resolve_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
