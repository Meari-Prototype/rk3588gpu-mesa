/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 * 文档：D12-PRES-DXGI
 */

/*
 * 命令列表 Blt 入口 pfnBlt 的单测（meson test，套件 d3d12，名称
 * D12-PRES-DXGI (blt)；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_present 装进命令列表表之后调用，与运行时走的是同
 * 一条路。设备、纹理、池、录制器与列表都用假后端与假运行时建出；适配器用假
 * 运行时打开并经 pfnFillDDITable 记下 0 号命令列表表的句柄。
 *
 * 用例（表项与三条路、拒绝与降级逐行核对，后端收到的字段与期望相同）：
 *   1. 按区填表：pfnBlt 装进命令列表表。
 *   2. 同尺寸同格式（Rotate=IDENTITY）整幅：录一个纹理拷贝区域，两端偏移 0、
 *      尺寸 64×64；不调 blit；关键行有入口名。
 *   3. 设两端特性（含 BLIT 与线性过滤）后 64×64 → 32×32：录一个 blit 区域，
 *      线性过滤，两端矩形按计划。
 *   4. 设特性后换格式（B8G8R8A8 → R8G8B8A8）同尺寸：blit 一路，线性过滤。
 *   5. 两端只有 BLIT 两位、没有线性过滤：降为点采样（filter 0）并写一行原因。
 *   6. 缺省特性（没有 BLIT 位）：不录，写"源格式不能 blit"，报 E_INVALIDARG，
 *      列表进出错态。
 *   7. 源 4 采样、目的 1 采样、同尺寸同格式：录一个解析区域，方式 AVERAGE（2）、
 *      模板方式 0。
 *   8. 解析带拉伸（64×64 → 32×32）：不录，写原因，报 E_INVALIDARG。
 *   9. Rotate=ROTATE90：不录，写原因，报 E_INVALIDARG。
 *   10. Rotate=UNSPECIFIED：仍然录拷贝。
 *   11. 同一资源同一子资源、两端矩形相交：不录，写原因。
 *   12. 整数格式到非整数（同尺寸，设特性）：不录，写原因，报 E_INVALIDARG。
 *   13. 源句柄为空：不录，写原因，报 E_INVALIDARG。
 *   14. 参数为空：写原因，报 E_INVALIDARG。
 *   15. 开着一个无附件渲染通道再做第 2 行：通道先结束，之后录拷贝。
 *   16. 后端 blit 注入失败：写原因、报后端的 HRESULT、进入出错态。
 *   17. 已关闭的列表：不录，被公共解析拒绝。
 *
 * 输入说明：限制：pfnBlt 尚无开发板实收参数。Rotate 输入头文件枚举中的三个
 * 取值：UNSPECIFIED（0）、IDENTITY（1）与 ROTATE90（2，表内取值，本驱动不
 * 支持）。Flags 一律取 0，保留位非零的拒绝在规则单测 D12-PRES-FLIP (rules)
 * 中覆盖。矩形取整幅与子矩形。特性位是假后端可设的值：缺省不含 BLIT 两位，
 * blit 用例先设（在 begin_case 之后、调用之前——begin_case 复位假后端会冲掉
 * 先前设的值）。
 */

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
#include "d3d12_present.h"
#include "d3d12_resource.h"

static const struct d3d12_policy_input accept_input = {
   "d3d12presentblttest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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
   .Format = DXGI_FORMAT_B8G8R8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

/* 六张纹理的运行时私有内存。 */
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t a_heap[64], a_res[96];
static uint64_t a2_heap[64], a2_res[96];
static uint64_t b_heap[64], b_res[96];
static uint64_t c_heap[64], c_res[96];
static uint64_t m_heap[64], m_res[96];
static uint64_t u_heap[64], u_res[96];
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
   d3d12_ddi_area_present(&table_list);
}

/* ---- 纹理 ------------------------------------------------------------------ */

static D3D12DDIARG_CREATERESOURCE_0109
texture_desc(DXGI_FORMAT format, UINT width, UINT height, UINT samples)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = format;
   desc.SampleDesc.Count = samples;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   return desc;
}

static HRESULT
create_texture(uint64_t *heap_mem, uint64_t *res_mem,
               D3D12DDIARG_CREATERESOURCE_0109 desc)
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
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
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

static void
create_resources(void)
{
   CHECK(create_texture(a_heap, a_res,
                        texture_desc(DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64, 1)) ==
         S_OK);
   CHECK(create_texture(a2_heap, a2_res,
                        texture_desc(DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64, 1)) ==
         S_OK);
   CHECK(create_texture(b_heap, b_res,
                        texture_desc(DXGI_FORMAT_B8G8R8A8_UNORM, 32, 32, 1)) ==
         S_OK);
   CHECK(create_texture(c_heap, c_res,
                        texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1)) ==
         S_OK);
   CHECK(create_texture(m_heap, m_res,
                        texture_desc(DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64, 4)) ==
         S_OK);
   CHECK(create_texture(u_heap, u_res,
                        texture_desc(DXGI_FORMAT_R32_UINT, 64, 64, 1)) == S_OK);
   memset(zero_res, 0, sizeof(zero_res));
}

static void
destroy_resources(void)
{
   destroy_texture(u_heap, u_res);
   destroy_texture(m_heap, m_res);
   destroy_texture(c_heap, c_res);
   destroy_texture(b_heap, b_res);
   destroy_texture(a2_heap, a2_res);
   destroy_texture(a_heap, a_res);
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

static void *
image_of(uint64_t *mem)
{
   return ((struct d3d12_resource *)mem)->texture.image;
}

/* 经表里的 pfnBlt 调用一次。矩形按左、上、右、下给出；src 或 dst 传 NULL 时
 * 句柄为空。 */
static void
call_blt(uint64_t *mem, void *src_priv, UINT src_sub, UINT sl, UINT st,
         UINT sr, UINT sb, void *dst_priv, UINT dst_sub, UINT dl, UINT dt,
         UINT dr, UINT db, UINT flags, UINT rotate)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDIARG_BLT args;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&args, 0, sizeof(args));
   args.hSrcResource.pDrvPrivate = src_priv;
   args.SrcSubresource = src_sub;
   args.SrcLeft = sl;
   args.SrcTop = st;
   args.SrcRight = sr;
   args.SrcBottom = sb;
   args.hDstResource.pDrvPrivate = dst_priv;
   args.DstSubresource = dst_sub;
   args.DstLeft = dl;
   args.DstTop = dt;
   args.DstRight = dr;
   args.DstBottom = db;
   args.Flags.Value = flags;
   args.Rotate = (DXGI_DDI_MODE_ROTATION)rotate;
   cl_table.pfnBlt(hList, &args);
}

/* blit 用例的两端特性：在假后端缺省值（0x7、0x5、0x40、0x5）上加 BLIT_SRC、
 * BLIT_DST 与线性过滤三位。假后端建图像交回的布局是线性（D3D12_IMAGE_LAYOUT_
 * LINEAR），入口取 linear_tiling 一组。 */
static void
set_blt_features(void)
{
   d3d12_fake_backend_set_format_features(0x1C07ull, 0x1C05ull, 0x40ull,
                                          0x5u);
}

/* 只有 BLIT 两位、没有线性过滤的变体。 */
static void
set_blt_features_no_filter(void)
{
   d3d12_fake_backend_set_format_features(0xC07ull, 0xC05ull, 0x40ull, 0x5u);
}

/* 错误回报：清记录、调用之后核对条数与错误码。 */
static int
err_reports_start(void)
{
   d3d12_fake_rt_reset_records(&rt);
   return d3d12_fake_rt_cmdlist_count(&rt);
}

static void
check_err_report(int cb_at, HRESULT hr)
{
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == hr);
}

/* ---- 用例 ------------------------------------------------------------------ */

static void
case_table_entry(void)
{
   CHECK(cl_table.pfnBlt == d3d12_present_blt);
   CHECK(cl_table.pfnPresent == d3d12_present_present);
}

/* 第 2 行与第 10 行共用的整幅拷贝核对。 */
static void
check_full_copy_record(void)
{
   const struct d3d12_fake_backend_draw_call *call;

   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && strcmp(call->name, "draw:copy_image") == 0);
   if (call != NULL) {
      const struct d3d12_fake_backend_copy_region *r = &call->copy_regions[0];

      CHECK(call->copy_src_image == image_of(a_res));
      CHECK(call->copy_dst_image == image_of(a2_res));
      CHECK(call->copy_region_count == 1);
      CHECK(r->aspects == D3D12_IMAGE_ASPECT_COLOR &&
            r->dst_aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(r->mip_level == 0 && r->base_layer == 0 && r->layer_count == 1);
      CHECK(r->dst_mip_level == 0 && r->dst_base_layer == 0 &&
            r->dst_layer_count == 1);
      CHECK(r->offset[0] == 0 && r->offset[1] == 0 && r->offset[2] == 0);
      CHECK(r->dst_offset[0] == 0 && r->dst_offset[1] == 0 &&
            r->dst_offset[2] == 0);
      CHECK(r->extent[0] == 64 && r->extent[1] == 64 && r->extent[2] == 1);
   }
}

static void
case_copy_same_size(void)
{
   begin_case();
   call_blt(list_mem, a_res, 0, 0, 0, 64, 64, a2_res, 0, 0, 0, 64, 64, 0, 1);
   check_full_copy_record();
   CHECK(d3d12_fake_backend_blit_call_count() == 0);
   CHECK(sink_contains("pfnBlt: command list"));
   end_case();
}

static void
case_blit_stretch(void)
{
   const struct d3d12_fake_backend_blit_call *blit;

   begin_case();
   set_blt_features();
   call_blt(list_mem, a_res, 0, 0, 0, 64, 64, b_res, 0, 0, 0, 32, 32, 0, 1);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(d3d12_fake_backend_blit_call_count() == 1);
   blit = d3d12_fake_backend_blit_call(0);
   CHECK(blit != NULL);
   if (blit != NULL) {
      CHECK(blit->src_image == image_of(a_res));
      CHECK(blit->dst_image == image_of(b_res));
      CHECK(blit->region_count == 1);
      CHECK(blit->filter == 1);
      CHECK(blit->regions[0].src_aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(blit->regions[0].src_mip_level == 0 &&
            blit->regions[0].src_base_layer == 0 &&
            blit->regions[0].src_layer_count == 1);
      CHECK(blit->regions[0].dst_aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(blit->regions[0].dst_mip_level == 0 &&
            blit->regions[0].dst_base_layer == 0 &&
            blit->regions[0].dst_layer_count == 1);
      CHECK(blit->regions[0].src_rect[0][0] == 0 &&
            blit->regions[0].src_rect[0][1] == 0 &&
            blit->regions[0].src_rect[0][2] == 0);
      CHECK(blit->regions[0].src_rect[1][0] == 64 &&
            blit->regions[0].src_rect[1][1] == 64 &&
            blit->regions[0].src_rect[1][2] == 1);
      CHECK(blit->regions[0].dst_rect[0][0] == 0 &&
            blit->regions[0].dst_rect[0][1] == 0 &&
            blit->regions[0].dst_rect[0][2] == 0);
      CHECK(blit->regions[0].dst_rect[1][0] == 32 &&
            blit->regions[0].dst_rect[1][1] == 32 &&
            blit->regions[0].dst_rect[1][2] == 1);
   }
   end_case();
}

static void
case_blit_convert(void)
{
   const struct d3d12_fake_backend_blit_call *blit;

   begin_case();
   set_blt_features();
   call_blt(list_mem, a_res, 0, 0, 0, 64, 64, c_res, 0, 0, 0, 64, 64, 0, 1);
   CHECK(d3d12_fake_backend_blit_call_count() == 1);
   blit = d3d12_fake_backend_blit_call(0);
   CHECK(blit != NULL && blit->filter == 1);
   CHECK(blit != NULL && blit->src_image == image_of(a_res) &&
         blit->dst_image == image_of(c_res));
   end_case();
}

static void
case_blit_filter_degraded(void)
{
   const struct d3d12_fake_backend_blit_call *blit;

   begin_case();
   set_blt_features_no_filter();
   call_blt(list_mem, a_res, 0, 0, 0, 64, 64, b_res, 0, 0, 0, 32, 32, 0, 1);
   CHECK(d3d12_fake_backend_blit_call_count() == 1);
   blit = d3d12_fake_backend_blit_call(0);
   CHECK(blit != NULL && blit->filter == 0);
   CHECK(sink_contains("the stretch uses point sampling"));
   end_case();
}

static void
case_reject_source_features(void)
{
   int cb_at;

   begin_case();
   cb_at = err_reports_start();
   call_blt(list_mem, a_res, 0, 0, 0, 64, 64, b_res, 0, 0, 0, 32, 32, 0, 1);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(d3d12_fake_backend_blit_call_count() == 0);
   CHECK(sink_contains("blt source format cannot be blitted"));
   check_err_report(cb_at, E_INVALIDARG);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   end_case();
}

static void
case_resolve_average(void)
{
   const struct d3d12_fake_backend_draw_call *call;

   begin_case();
   call_blt(list_mem, m_res, 0, 0, 0, 64, 64, a_res, 0, 0, 0, 64, 64, 0, 1);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && strcmp(call->name, "draw:resolve_image") == 0);
   if (call != NULL) {
      const struct d3d12_fake_backend_copy_region *r = &call->resolve_region;

      CHECK(call->resolve_src_image == image_of(m_res));
      CHECK(call->resolve_dst_image == image_of(a_res));
      CHECK(r->aspects == D3D12_IMAGE_ASPECT_COLOR &&
            r->dst_aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(r->mip_level == 0 && r->base_layer == 0 && r->layer_count == 1);
      CHECK(r->dst_mip_level == 0 && r->dst_base_layer == 0 &&
            r->dst_layer_count == 1);
      CHECK(r->offset[0] == 0 && r->offset[1] == 0 && r->offset[2] == 0);
      CHECK(r->dst_offset[0] == 0 && r->dst_offset[1] == 0 &&
            r->dst_offset[2] == 0);
      CHECK(r->extent[0] == 64 && r->extent[1] == 64 && r->extent[2] == 1);
      CHECK(call->resolve_mode == 2);
      CHECK(call->resolve_stencil_mode == 0);
      CHECK(call->resolve_flags == 0);
   }
   end_case();
}

static void
case_reject_resolve_stretch(void)
{
   int cb_at;

   begin_case();
   cb_at = err_reports_start();
   call_blt(list_mem, m_res, 0, 0, 0, 64, 64, b_res, 0, 0, 0, 32, 32, 0, 1);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(d3d12_fake_backend_blit_call_count() == 0);
   CHECK(sink_contains("blt resolve with stretch or conversion"));
   check_err_report(cb_at, E_INVALIDARG);
   end_case();
}

static void
case_reject_rotation(void)
{
   int cb_at;

   begin_case();
   cb_at = err_reports_start();
   call_blt(list_mem, a_res, 0, 0, 0, 64, 64, a2_res, 0, 0, 0, 64, 64, 0, 2);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(d3d12_fake_backend_blit_call_count() == 0);
   CHECK(sink_contains("blt rotation"));
   check_err_report(cb_at, E_INVALIDARG);
   end_case();
}

static void
case_rotation_unspecified(void)
{
   begin_case();
   call_blt(list_mem, a_res, 0, 0, 0, 64, 64, a2_res, 0, 0, 0, 64, 64, 0, 0);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   CHECK(d3d12_fake_backend_draw_call(0) != NULL &&
         strcmp(d3d12_fake_backend_draw_call(0)->name, "draw:copy_image") == 0);
   end_case();
}

static void
case_reject_overlap(void)
{
   int cb_at;

   begin_case();
   cb_at = err_reports_start();
   call_blt(list_mem, a_res, 0, 0, 0, 32, 32, a_res, 0, 16, 16, 48, 48, 0, 1);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(d3d12_fake_backend_blit_call_count() == 0);
   CHECK(sink_contains("blt overlap"));
   check_err_report(cb_at, E_INVALIDARG);
   end_case();
}

static void
case_reject_integer_class(void)
{
   int cb_at;

   begin_case();
   set_blt_features();
   cb_at = err_reports_start();
   call_blt(list_mem, u_res, 0, 0, 0, 64, 64, a_res, 0, 0, 0, 64, 64, 0, 1);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(d3d12_fake_backend_blit_call_count() == 0);
   CHECK(sink_contains("blt integer class mismatch"));
   check_err_report(cb_at, E_INVALIDARG);
   end_case();
}

static void
case_reject_null_source(void)
{
   int cb_at;

   begin_case();
   cb_at = err_reports_start();
   call_blt(list_mem, NULL, 0, 0, 0, 64, 64, a2_res, 0, 0, 0, 64, 64, 0, 1);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(d3d12_fake_backend_blit_call_count() == 0);
   CHECK(sink_contains("source resource"));
   CHECK(sink_contains("is not a created texture"));
   check_err_report(cb_at, E_INVALIDARG);
   end_case();
}

static void
case_reject_null_args(void)
{
   D3D12DDI_HCOMMANDLIST hList;
   int cb_at;

   begin_case();
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   cb_at = err_reports_start();
   cl_table.pfnBlt(hList, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(d3d12_fake_backend_blit_call_count() == 0);
   CHECK(sink_contains("pArgs is NULL (field pArgs)"));
   check_err_report(cb_at, E_INVALIDARG);
   end_case();
}

/* 开着的无附件渲染通道在 Blt 之前结束（经公共解析），之后录拷贝。 */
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

   call_blt(list_mem, a_res, 0, 0, 0, 64, 64, a2_res, 0, 0, 0, 64, 64, 0, 1);
   CHECK(d3d12_fake_backend_draw_call_count() == 3);
   CHECK(strcmp(d3d12_fake_backend_draw_call(1)->name,
                "draw:end_rendering") == 0);
   CHECK(strcmp(d3d12_fake_backend_draw_call(2)->name,
                "draw:copy_image") == 0);
   end_case();
}

static void
case_backend_failure(void)
{
   const struct d3d12_fake_backend_blit_call *blit;
   int cb_at;

   begin_case();
   set_blt_features();
   cb_at = err_reports_start();
   d3d12_fake_backend_fail_blit_image(E_OUTOFMEMORY);
   call_blt(list_mem, a_res, 0, 0, 0, 64, 64, b_res, 0, 0, 0, 32, 32, 0, 1);
   CHECK(d3d12_fake_backend_blit_call_count() == 1);
   blit = d3d12_fake_backend_blit_call(0);
   CHECK(blit != NULL && blit->src_image == image_of(a_res));
   CHECK(sink_contains(
      "backend cmd_blit_image returned HRESULT 0x8007000e"));
   check_err_report(cb_at, E_OUTOFMEMORY);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   d3d12_fake_backend_fail_blit_image(S_OK);
   end_case();
}

static void
case_closed_list(void)
{
   begin_case();
   close_list(list_mem);
   sink_reset();
   call_blt(list_mem, a_res, 0, 0, 0, 64, 64, a2_res, 0, 0, 0, 64, 64, 0, 1);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(d3d12_fake_backend_blit_call_count() == 0);
   CHECK(sink_contains("pfnBlt: command list"));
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

   case_table_entry();
   case_copy_same_size();
   case_blit_stretch();
   case_blit_convert();
   case_blit_filter_degraded();
   case_reject_source_features();
   case_resolve_average();
   case_reject_resolve_stretch();
   case_reject_rotation();
   case_rotation_unspecified();
   case_reject_overlap();
   case_reject_integer_class();
   case_reject_null_source();
   case_reject_null_args();
   case_pass_end();
   case_backend_failure();
   case_closed_list();

   destroy_resources();
   case_allocations_balanced();
   destroy_device();

   printf("d3d12_present_blt_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
