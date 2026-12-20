/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 渲染目标绑定与两种清除的单测（meson test，套件 d3d12，名称按被测模块的文档
 * 号；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口 pfnOMSetRenderTargets（命令列表表下标 48，d3d12_cmd_rt.c）与两种清除
 * （下标 7 与 8，同一文件）都经 d3d12_ddi_area_memory、d3d12_ddi_area_descriptors
 * 与 d3d12_ddi_area_command_lists 装表之后调用，与运行时走的是同一条路。设备、
 * RTV 与 DSV 堆、渲染目标与深度模板纹理、视图、命令池、录制器与命令列表都用
 * 假后端与假运行时建出；设渲染目标只存绑定快照不写命令缓冲，两种清除的开小通
 * 道与通道内清经假后端的绘制记录逐字段核对（模块文档
 * rk3588gpu-win/docs/d3d12/render-targets/rt-binding/testing.md 与
 * rk3588gpu-win/docs/d3d12/render-targets/clears/testing.md）。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表：pfnOMSetRenderTargets 非空；访问器在空指针与没有建出的对象
 *      上回空。
 *   2. 颜色个数：0（解除）、1、8 各一遍，记录逐槽核对；9 写一行原因、只存
 *      前 8 个。
 *   3. 单句柄范围：为真时第 i 个槽是首句柄加 i × 64（落在没写过记录的槽上是
 *      全零记录）；首句柄为 0 时全部槽是全零记录、不写原因；为假时逐槽取数
 *      组。
 *   4. 空槽与别的类型的堆：句柄为 0 的槽是全零记录，不写原因；颜色槽的句柄
 *      在 DSV 堆里与深度模板的句柄在 RTV 堆里各写一行原因、写成空。
 *   5. 深度模板：为空解除；只读标志的记录原样进快照。
 *   6. 个数与数组为空的组合：个数大于 0 配空数组写原因、快照不动；个数为 0
 *      配空数组解除全部绑定，不写原因。
 *   7. 状态门：已建（没有复位）、已关闭与没有建出的列表被拒，快照与后端调用
 *      都不动；设置之后关闭成功（本入口不写命令缓冲，关闭的全局屏障照录）、
 *      复位把快照清零。
 *   8. 颜色清除，通道没开：整视图开一条 LOAD_OP_CLEAR 的小通道；一条与两条
 *      矩形开 LOAD 的小通道加通道内清；空矩形与越界矩形跳过；全部为空时什么
 *      也不录。
 *   9. 颜色清除，通道开着且该视图是附件：只在通道内清（附件下标是槽位），整
 *      视图补一个整幅矩形；不开也不结束通道。
 *  10. 颜色清除，通道开着但不是附件：先结束通道，再开只含该视图的小通道，随
 *      即结束。
 *  11. 清除值四类：UNORM 与 FLOAT 交浮点原值（含负数、越界与 NaN），UINT 与
 *      SINT 按每通道位宽钳位（含负数、越界与 NaN），逐位核对交下去的四个字。
 *  12. 深度模板清除：标志 0～3 与 4；只读面跳过并写原因；单平面格式的模板面
 *      跳过并写原因；矩形。
 *  13. 深度模板清除的通道内与通道外两条路径。
 *  14. 拒绝与失败：句柄为 0、句柄在别的类型的堆里、颜色数组为空、有矩形而数
 *      组为空、状态门；开通道的后端失败进入出错态。
 *  15. 丢弃 pfnDiscardResource：整子资源逐项记为待清（深度模板的两面并成一项），
 *      兑现录清零的小通道；丢弃之后绑定并入为 LOAD_OP_CLEAR；无类型资源选第
 *      一个可作附件的有类型视图格式；带矩形与其它资源只写详细行；越界与矩形
 *      数组为空写原因忽略；关闭后的列表被拒。
 */
// 文档：D12-RT-BIND、D12-RT-CLEAR

#include "d3d12_adapter.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_rt.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_resource.h"
#include "d3d12_texture_view.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_cmd_clear_test.c 同一
 * 写法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12cmdrttest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* ---- 日志收集（拒绝原因写在断言里核对） ------------------------------------ */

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
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* 一段内存是不是全零（纹理销毁后资源对象回到零值）。 */
static int
mem_is_zero(const void *mem, size_t size)
{
   const uint8_t *p = (const uint8_t *)mem;
   size_t i;

   for (i = 0; i < size; i++) {
      if (p[i] != 0)
         return 0;
   }
   return 1;
}

/* ---- 设备、适配器与表 ------------------------------------------------------ */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDIARG_OPENADAPTER open_args;

/* 运行时给的私有内存：RT 与 DS 两张纹理的堆与资源、两个描述符堆、池、录制器
 * 与列表。列表内嵌根参数的三份状态与绑定快照，给足。另有两张纹理给清除值的
 * 浮点类别与单平面深度格式：R32_FLOAT 的颜色纹理与 D32_FLOAT 的深度纹理。 */
static uint64_t rt_heap_mem[128];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化，取 96 个 uint64_t。 */
static uint64_t rt_res_mem[96];
static uint64_t ds_heap_mem[128];
static uint64_t ds_res_mem[96];
static uint64_t float_heap_mem[128];
static uint64_t float_res_mem[96];
static uint64_t d32_heap_mem[128];
static uint64_t d32_res_mem[96];
/* 三张纹理给丢弃用例：无类型渲染目标、不带标志的普通纹理（建在 NON_RT_DS
 * 的堆上）与无类型深度模板（R32_TYPELESS，选视图格式的深度模板一路）。 */
static uint64_t tl_heap_mem[128];
static uint64_t tl_res_mem[96];
static uint64_t plain_heap_mem[128];
static uint64_t plain_res_mem[96];
static uint64_t tlds_heap_mem[128];
static uint64_t tlds_res_mem[96];
static unsigned char *rtv_mem;
static unsigned char *dsv_mem;
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[320];

/* 当前命令缓冲：复位取用时后端交回的那一个。用例之间会清零假后端的记录（绘制
 * 记录有 32 条上限），命令缓冲因此先存下来。 */
static void *current_cmdbuf;

/* 取最近一条命令缓冲取用记录（定义在下面的清除辅助一节，复位要用它）。 */
static void *
acquired_cmdbuf(void);

/* RTV 堆 16 条、DSV 堆 8 条；RT 纹理 64×64、4 级 mip、2 层，8 个视图的键
 * 互不相同（mip 与层逐槽交错）。 */
#define RTV_HEAP_COUNT 16u
#define DSV_HEAP_COUNT 8u
#define TEST_RT_RESOURCE 0x40000741u
#define TEST_IMAGE_SIZE 65536ull

static const D3D12DDI_CLEAR_VALUES board_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

/* 每个用例从空记录开始：视图的建立与拆除次数不逐用例核对，日志按用例单独
 * 清空后核对原因行。 */
static void
prepare(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
   d3d12_fake_backend_fail_memory_import(S_OK);
   d3d12_fake_backend_fail_image_create(S_OK);
   sink_reset();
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

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();

   memset(&open_args, 0, sizeof(open_args));
   if (FAILED(d3d12_fake_rt_open(&rt, &open_args))) {
      fprintf(stderr, "FAIL: cannot open the test adapter\n");
      fails++;
      return;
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

static D3D12DDIARG_CREATEHEAP_0001
board_heap_desc(D3D12DDI_HEAP_FLAGS flags)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = TEST_IMAGE_SIZE;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc.Flags = flags;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;
   return desc;
}

/* 颜色纹理 64×64、mip 4 级、2 层；深度纹理同形状，格式与标志换深度模板。 */
static D3D12DDIARG_CREATERESOURCE_0109
target_texture_desc(DXGI_FORMAT format, unsigned flags)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = 64;
   desc.Height = 64;
   desc.DepthOrArraySize = 2;
   desc.MipLevels = 4;
   desc.Format = format;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)flags;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   return desc;
}

/* 建一张纹理的变体：堆标志与清除值由调用方给（plain 纹理建在 NON_RT_DS
 * 的堆上、清除值传空；其余纹理走 RT_DS 堆与板端清除值）。 */
static HRESULT
create_texture_with(uint64_t *heap_mem, uint64_t *res_mem,
                    D3D12DDIARG_CREATERESOURCE_0109 desc,
                    D3D12DDI_HEAP_FLAGS heap_flags,
                    const D3D12DDI_CLEAR_VALUES *clear_values)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_heap_desc(heap_flags);
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, 128 * sizeof(uint64_t));
   memset(res_mem, 0, 64 * sizeof(uint64_t));
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)(uintptr_t)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(make_device(), &heap_desc,
                                              hHeap, hRTHeap, &desc,
                                              clear_values, session,
                                              hResource);
}

static HRESULT
create_target_texture(uint64_t *heap_mem, uint64_t *res_mem,
                      D3D12DDIARG_CREATERESOURCE_0109 desc)
{
   return create_texture_with(heap_mem, res_mem, desc,
                              D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES,
                              &board_clear_values);
}

static void
destroy_target_texture(uint64_t *heap_mem, uint64_t *res_mem)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = res_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* ---- 描述符堆与视图 -------------------------------------------------------- */

static HRESULT
create_target_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE type, unsigned count,
                   unsigned char **out_mem)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   SIZE_T bytes;
   HRESULT hr;

   *out_mem = NULL;
   memset(&desc, 0, sizeof(desc));
   desc.Type = type;
   desc.NumDescriptors = count;
   desc.Flags = D3D12DDI_DESCRIPTOR_HEAP_FLAG_NONE;
   desc.NodeMask = 1;
   bytes = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(), &desc);
   if (bytes == 0)
      return E_FAIL;
   *out_mem = (unsigned char *)calloc(1, bytes);
   if (*out_mem == NULL)
      return E_OUTOFMEMORY;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = *out_mem;
   hr = core_table.pfnCreateDescriptorHeap(make_device(), &desc, hHeap);
   if (FAILED(hr)) {
      free(*out_mem);
      *out_mem = NULL;
   }
   return hr;
}

static void
destroy_target_heap(unsigned char *mem)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;

   if (mem == NULL)
      return;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   core_table.pfnDestroyDescriptorHeap(make_device(), hHeap);
   free(mem);
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE
heap_cpu_at(unsigned char *mem, uint32_t index)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&cpu, 0, sizeof(cpu));
   hHeap.pDrvPrivate = mem;
   cpu = core_table.pfnGetCPUDescriptorHandleForHeapStart(make_device(), hHeap);
   cpu.ptr += (SIZE_T)index * 64u;
   return cpu;
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE
rtv_cpu_at(uint32_t index)
{
   return heap_cpu_at(rtv_mem, index);
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE
dsv_cpu_at(uint32_t index)
{
   return heap_cpu_at(dsv_mem, index);
}

/* RTV 堆上第 index 条的颜色视图：资源、mip、层起点与层个数由用例给。 */
static void
write_rtv_layers_on(uint32_t index, uint64_t *res_mem, DXGI_FORMAT format,
                    uint32_t mip, uint32_t first_layer, uint32_t layer_count)
{
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource.pDrvPrivate = res_mem;
   desc.Format = format;
   desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   desc.Tex2D.MipSlice = mip;
   desc.Tex2D.FirstArraySlice = first_layer;
   desc.Tex2D.ArraySize = layer_count;
   desc.Tex2D.PlaneSlice = 0;
   core_table.pfnCreateRenderTargetView(make_device(), &desc,
                                        rtv_cpu_at(index));
}

/* RTV 堆上第 index 条的颜色视图：默认在 RT 纹理上，R8G8B8A8_UNORM，mip 与层
 * 逐槽交错，8 个键互不相同。 */
static void
write_rtv_on(uint32_t index, uint64_t *res_mem, DXGI_FORMAT format,
             uint32_t mip, uint32_t layer)
{
   write_rtv_layers_on(index, res_mem, format, mip, layer, 1);
}

static void
write_rtv(uint32_t index)
{
   write_rtv_on(index, rt_res_mem, DXGI_FORMAT_R8G8B8A8_UNORM, index % 4,
                index % 2);
}

/* DSV 堆上第 index 条的深度模板视图：默认在 DS 纹理上、D24_UNORM_S8_UINT、
 * mip 0、第 0 层；flags 是只读标志原值。 */
static void
write_dsv_flags(uint32_t index, uint64_t *res_mem, DXGI_FORMAT format,
                unsigned flags)
{
   D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource.pDrvPrivate = res_mem;
   desc.Format = format;
   desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   desc.Flags = (D3D12DDI_CREATE_DEPTH_STENCIL_VIEW_FLAGS)flags;
   desc.Tex2D.MipSlice = 0;
   desc.Tex2D.FirstArraySlice = 0;
   desc.Tex2D.ArraySize = 1;
   core_table.pfnCreateDepthStencilView(make_device(), &desc,
                                        dsv_cpu_at(index));
}

/* DSV 堆上第 index 条的深度模板视图；readonly 为真带两个只读标志。 */
static void
write_dsv(uint32_t index, int readonly)
{
   write_dsv_flags(
      index, ds_res_mem, DXGI_FORMAT_D24_UNORM_S8_UINT,
      readonly ? (D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH |
                  D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL)
               : D3D12DDI_CREATE_DSV_FLAG_NONE);
}

/* RTV、DSV 堆上的空记录：资源为空时写入方写 56 字节全零。 */
static void
write_empty_rtv(uint32_t index)
{
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource.pDrvPrivate = NULL;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   desc.Tex2D.ArraySize = 1;
   core_table.pfnCreateRenderTargetView(make_device(), &desc,
                                        rtv_cpu_at(index));
}

static void
write_empty_dsv(uint32_t index)
{
   D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource.pDrvPrivate = NULL;
   desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   desc.Tex2D.ArraySize = 1;
   core_table.pfnCreateDepthStencilView(make_device(), &desc,
                                        dsv_cpu_at(index));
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

static void
destroy_pool(void)
{
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool_mem;
   core_table.pfnDestroyCommandPool(make_device(), hPool);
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
destroy_recorder(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   core_table.pfnDestroyCommandRecorder(make_device(), hRecorder);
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

static D3D12DDI_HCOMMANDLIST
list_handle(void)
{
   D3D12DDI_HCOMMANDLIST h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = list_mem;
   return h;
}

static void
create_list(void)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(list_mem, 0, sizeof(list_mem));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   args.ID = 1;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   CHECK(core_table.pfnCreateCommandList(make_device(), &args, list_handle(),
                                         hRTList) == S_OK);
}

static void
destroy_list(void)
{
   core_table.pfnDestroyCommandList(make_device(), list_handle());
}

static void
reset_list(void)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   cl_table.pfnResetCommandList(list_handle(), &args);
}

static void
close_list(void)
{
   cl_table.pfnCloseCommandList(list_handle());
}

static void
begin_recording(void)
{
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   create_list();
   reset_list();
   current_cmdbuf = acquired_cmdbuf();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
}

static void
end_recording(void)
{
   destroy_list();
   destroy_recorder();
   destroy_pool();
}

/* ---- pfnOMSetRenderTargets 的调用辅助与快照核对 ----------------------------- */

static void
om_set(UINT count, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *rts,
       BOOL single_range, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *dsv)
{
   cl_table.pfnOMSetRenderTargets(list_handle(), count, rts, single_range,
                                  dsv);
}

static const struct d3d12_cmd_rt_targets *
snapshot(void)
{
   return d3d12_cmd_list_rt_targets((const struct d3d12_cmd_list *)list_mem);
}

/* 快照是不是全零（没有绑定）。 */
static int
snapshot_empty(const struct d3d12_cmd_rt_targets *t)
{
   unsigned i;

   if (t->rt_count != 0 || t->has_dsv)
      return 0;
   for (i = 0; i < D3D12_CMD_RT_MAX_RENDER_TARGETS; i++) {
      if (memcmp(&t->rt[i], &t->dsv, sizeof(t->dsv)) != 0)
         return 0;
   }
   return 1;
}

/* 快照槽 slot 的记录与 RTV 堆第 heap_index 条一致：经
 * d3d12_texture_target_record_read 读回整份核对，并核对资源地址、该 mip 的
 * 宽高（write_rtv 的 MipSlice 是 heap_index % 4，64×64 的纹理该 mip 是
 * 64 >> heap_index%4）与视图句柄非空。 */
static void
check_slot_matches_heap(const struct d3d12_cmd_rt_targets *t, unsigned slot,
                        unsigned heap_index)
{
   struct d3d12_texture_target_record rec;

   CHECK(d3d12_texture_target_record_read(rtv_cpu_at((uint32_t)heap_index),
                                          D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV,
                                          &rec));
   CHECK(memcmp(&t->rt[slot], &rec, sizeof(rec)) == 0);
   CHECK(t->rt[slot].resource == (uint64_t)(uintptr_t)rt_res_mem);
   CHECK(t->rt[slot].width == 64u >> (heap_index % 4));
   CHECK(t->rt[slot].height == 64u >> (heap_index % 4));
   CHECK(t->rt[slot].view != 0);
}

/* ---- 两种清除的调用辅助与假后端的记录核对 ---------------------------------- */

/* 当前命令缓冲：复位取用时后端交回的那一个（最近一条取用记录）。 */
static void *
acquired_cmdbuf(void)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;

   for (i = n - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, "cmd:cmdbuf_acquire") == 0)
         return call->cmdbuf;
   }
   return NULL;
}

/* 假后端绘制记录里某一项的条数（draw:begin_rendering 等名字）。 */
static int
draw_count(const char *name)
{
   int n = d3d12_fake_backend_draw_call_count();
   int count = 0;
   int i;

   for (i = 0; i < n; i++) {
      const struct d3d12_fake_backend_draw_call *call =
         d3d12_fake_backend_draw_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         count++;
   }
   return count;
}

/* 假后端绘制记录里某一项的最近一条；没有时回 NULL。 */
static const struct d3d12_fake_backend_draw_call *
draw_last(const char *name)
{
   int n = d3d12_fake_backend_draw_call_count();
   int i;

   for (i = n - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_draw_call *call =
         d3d12_fake_backend_draw_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         return call;
   }
   return NULL;
}

static struct d3d12_cmd_pass *
pass_state(void)
{
   return d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem);
}

/* 兑现待清：整视图清除记为待清之后，按原期望核对之前先兑现，录下的调用与
 * 立即清除时相同。 */
static void
flush_pending(void)
{
   CHECK(d3d12_cmd_pass_flush_pending(pass_state(), list_handle(), &dev_mem,
                                      current_cmdbuf));
}

/* 开通道请求：按当前的绑定快照调 d3d12_cmd_pass_open_for_binding。 */
static int
pass_open(void)
{
   return d3d12_cmd_pass_open_for_binding(pass_state(), list_handle(),
                                          &dev_mem, current_cmdbuf,
                                          snapshot());
}

/* 由 CPU 句柄读回一条 RTV 或 DSV 记录。 */
static struct d3d12_texture_target_record
heap_record(D3D12DDI_CPU_DESCRIPTOR_HANDLE handle,
            D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
   struct d3d12_texture_target_record rec;

   memset(&rec, 0, sizeof(rec));
   CHECK(d3d12_texture_target_record_read(handle, type, &rec));
   return rec;
}

/* 一个浮点数的位（清除值按位核对整数类别）。 */
static uint32_t
float_bits(float value)
{
   uint32_t bits;

   memcpy(&bits, &value, sizeof(bits));
   return bits;
}

static void
clear_rtv(uint32_t heap_index, const float color[4], UINT count,
          const D3D12DDI_RECT *rects)
{
   cl_table.pfnClearRenderTargetView(list_handle(), rtv_cpu_at(heap_index),
                                     color, count, rects);
}

static void
clear_dsv(uint32_t heap_index, UINT flags, float depth, UINT8 stencil,
          UINT count, const D3D12DDI_RECT *rects)
{
   cl_table.pfnClearDepthStencilView(list_handle(), dsv_cpu_at(heap_index),
                                     flags, depth, stencil, count, rects);
}

/* ---- 丢弃的调用辅助 --------------------------------------------------------- */

static void
discard(uint64_t *res_mem, const D3D12DDIARG_DISCARD_RESOURCE_0003 *args)
{
   D3D12DDI_HRESOURCE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = res_mem;
   cl_table.pfnDiscardResource(list_handle(), h, args);
}

/* 待清表的项数（表还没有分配时为 0）。 */
static uint32_t
pending_count(void)
{
   return pass_state()->pending ? pass_state()->pending->count : 0;
}

/* ---- 1. 按区填表与访问器 --------------------------------------------------- */

static void
case_table_entry(void)
{
   prepare();
   CHECK(cl_table.pfnOMSetRenderTargets != NULL);
   CHECK(d3d12_cmd_list_rt_targets(NULL) == NULL);
   CHECK(d3d12_cmd_list_rt_targets_rw(NULL) == NULL);
   /* 没有建出的列表（全零私有内存）回空。 */
   CHECK(d3d12_cmd_list_rt_targets((const struct d3d12_cmd_list *)list_mem) ==
         NULL);
}

/* ---- 2. 颜色个数 0、1、8、9 ------------------------------------------------- */

static void
case_counts(void)
{
   const struct d3d12_cmd_rt_targets *t;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[8];
   unsigned i;

   for (i = 0; i < 8; i++)
      rts[i] = rtv_cpu_at(i);

   prepare();

   /* 个数 0 且深度模板为空：解除全部绑定，快照全零，不写原因。 */
   begin_recording();
   om_set(0, NULL, FALSE, NULL);
   t = snapshot();
   CHECK(t != NULL && snapshot_empty(t));
   CHECK(!sink_contains("pfnOMSetRenderTargets"));
   end_recording();

   /* 个数 0 配一个深度模板视图：只绑深度模板。 */
   begin_recording();
   write_dsv(0, 0);
   {
      D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv = dsv_cpu_at(0);

      om_set(0, NULL, FALSE, &dsv);
   }
   t = snapshot();
   CHECK(t != NULL && t->rt_count == 0 && t->has_dsv);
   CHECK(t->dsv.resource == (uint64_t)(uintptr_t)ds_res_mem);
   CHECK(t->dsv.width == 64 && t->dsv.height == 64 && t->dsv.mip == 0);
   CHECK(!sink_contains("pfnOMSetRenderTargets"));
   end_recording();

   /* 个数 1：单槽核对记录与字段。 */
   begin_recording();
   write_rtv(0);
   om_set(1, &rts[0], FALSE, NULL);
   t = snapshot();
   CHECK(t != NULL && t->rt_count == 1 && !t->has_dsv);
   check_slot_matches_heap(t, 0, 0);
   end_recording();

   /* 个数 8：逐槽核对（mip 与层交错，记录互不相同）。 */
   begin_recording();
   for (i = 0; i < 8; i++)
      write_rtv(i);
   om_set(8, rts, FALSE, NULL);
   t = snapshot();
   CHECK(t != NULL && t->rt_count == 8 && !t->has_dsv);
   for (i = 0; i < 8; i++)
      check_slot_matches_heap(t, i, i);
   end_recording();

   /* 个数 9：写一行原因，只存前 8 个。 */
   begin_recording();
   sink_reset();
   om_set(9, rts, FALSE, NULL);
   t = snapshot();
   CHECK(t != NULL && t->rt_count == 8);
   for (i = 0; i < 8; i++)
      check_slot_matches_heap(t, i, i);
   CHECK(sink_contains("NumRenderTargetDescriptors=9 exceeds the limit 8"));
   end_recording();
}

/* ---- 3. 单句柄范围的真与假，空槽 -------------------------------------------- */

static void
case_range(void)
{
   const struct d3d12_cmd_rt_targets *t;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE base;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[8];
   unsigned i;

   prepare();
   /* RTV 堆在 main 里建出、各用例共用：第 0～7 条已被"颜色个数"的用例写过，
    * 单句柄范围用第 8～15 条（第 8 与第 10 条写视图，其余保持全零记录）。 */
   write_rtv(8);
   write_rtv(10);

   begin_recording();

   /* 为真：首句柄是第 8 条，第 i 个槽是首句柄加 i × 64（跨到第 15 条）；
    * 写过的槽 0 与槽 2 照记录，其余是全零记录，不写原因。 */
   base = rtv_cpu_at(8);
   om_set(8, &base, TRUE, NULL);
   t = snapshot();
   CHECK(t != NULL && t->rt_count == 8 && !t->has_dsv);
   check_slot_matches_heap(t, 0, 8);
   check_slot_matches_heap(t, 2, 10);
   CHECK(t->rt[1].view == 0 && t->rt[1].resource == 0);
   CHECK(t->rt[7].view == 0 && t->rt[7].format == 0);
   CHECK(!sink_contains("not in a RTV heap"));

   /* 为假：数组逐槽取，槽 1 与槽 3 是 0 句柄（空槽），槽 4 与槽 0 同一条
    * 记录（同一个视图），其余照记录。 */
   rts[0] = rtv_cpu_at(8);
   memset(&rts[1], 0, sizeof(rts[1]));
   rts[2] = rtv_cpu_at(10);
   memset(&rts[3], 0, sizeof(rts[3]));
   rts[4] = rtv_cpu_at(8);
   for (i = 5; i < 8; i++)
      rts[i] = rtv_cpu_at(8);
   sink_reset();
   om_set(8, rts, FALSE, NULL);
   t = snapshot();
   CHECK(t != NULL && t->rt_count == 8);
   check_slot_matches_heap(t, 0, 8);
   CHECK(t->rt[1].view == 0 && t->rt[1].resource == 0);
   check_slot_matches_heap(t, 2, 10);
   CHECK(t->rt[3].view == 0 && t->rt[3].resource == 0);
   CHECK(t->rt[4].view == t->rt[0].view);
   CHECK(!sink_contains("not in a RTV heap"));

   /* 为真且首句柄为 0：每个槽都是 0，全部空槽，不写原因。个数取 4 才核得
    * 出按 i × 64 换算的错误（槽 1 起会得到非 0 的近空指针）。 */
   memset(&base, 0, sizeof(base));
   sink_reset();
   om_set(4, &base, TRUE, NULL);
   t = snapshot();
   CHECK(t != NULL && t->rt_count == 4 && !t->has_dsv);
   for (i = 0; i < 4; i++)
      CHECK(mem_is_zero(&t->rt[i], sizeof(t->rt[i])));
   CHECK(!sink_contains("pfnOMSetRenderTargets"));

   end_recording();
}

/* ---- 4. 句柄在别的类型的堆里 ------------------------------------------------ */

static void
case_mismatched_heap(void)
{
   const struct d3d12_cmd_rt_targets *t;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv_in_rtv;

   prepare();
   write_rtv(0);
   write_dsv(0, 0);
   dsv_in_rtv = dsv_cpu_at(0);

   begin_recording();

   /* 颜色槽的句柄在 DSV 堆里：写原因，槽写成空。 */
   sink_reset();
   rts[0] = dsv_in_rtv;
   om_set(1, rts, FALSE, NULL);
   t = snapshot();
   CHECK(t != NULL && t->rt_count == 1);
   CHECK(t->rt[0].view == 0 && t->rt[0].resource == 0);
   CHECK(sink_contains("is not in a RTV heap"));

   /* 深度模板的句柄在 RTV 堆里：写原因，写成空。 */
   sink_reset();
   {
      D3D12DDI_CPU_DESCRIPTOR_HANDLE rtv = rtv_cpu_at(0);

      om_set(0, NULL, FALSE, &rtv);
   }
   t = snapshot();
   CHECK(t != NULL && t->rt_count == 0 && !t->has_dsv);
   CHECK(sink_contains("is not in a DSV heap"));

   end_recording();
}

/* ---- 5. 深度模板的只读标志 -------------------------------------------------- */

static void
case_dsv_readonly(void)
{
   const struct d3d12_cmd_rt_targets *t;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv;

   prepare();
   write_dsv(1, 1);
   dsv = dsv_cpu_at(1);

   begin_recording();
   om_set(0, NULL, FALSE, &dsv);
   t = snapshot();
   CHECK(t != NULL && t->rt_count == 0 && t->has_dsv);
   CHECK(t->dsv.resource == (uint64_t)(uintptr_t)ds_res_mem);
   CHECK(t->dsv.width == 64 && t->dsv.height == 64);
   CHECK((unsigned)t->dsv.flags ==
         (unsigned)(D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH |
                    D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL));
   CHECK(t->dsv.view != 0);
   end_recording();
}

/* ---- 6. 个数与数组为空的组合 ------------------------------------------------ */

static void
case_null_array(void)
{
   const struct d3d12_cmd_rt_targets *t;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];

   prepare();
   write_rtv(0);
   rts[0] = rtv_cpu_at(0);

   begin_recording();

   /* 先绑一个槽，再个数大于 0 配空数组：写原因，快照保持原样。 */
   om_set(1, rts, FALSE, NULL);
   sink_reset();
   om_set(2, NULL, FALSE, NULL);
   t = snapshot();
   CHECK(t != NULL && t->rt_count == 1);
   check_slot_matches_heap(t, 0, 0);
   CHECK(sink_contains("pRenderTargetDescriptors is NULL but "
                       "NumRenderTargetDescriptors=2"));

   /* 个数为 0 配空数组：解除全部绑定，不写原因。 */
   sink_reset();
   om_set(0, NULL, FALSE, NULL);
   t = snapshot();
   CHECK(t != NULL && snapshot_empty(t));
   CHECK(!sink_contains("is NULL"));
   end_recording();
}

/* ---- 7. 状态门与复位清快照 -------------------------------------------------- */

static void
case_state_gates(void)
{
   const struct d3d12_cmd_rt_targets *t;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv0;

   prepare();
   write_rtv(0);
   write_dsv(0, 0);
   rts[0] = rtv_cpu_at(0);
   dsv0 = dsv_cpu_at(0);

   /* 已建（没有复位）：拒绝，写原因；被拒的调用不分配快照，访问器回空。 */
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   create_list();
   sink_reset();
   om_set(1, rts, FALSE, &dsv0);
   CHECK(sink_contains("pfnOMSetRenderTargets: command list"));
   CHECK(sink_contains("the call is rejected"));
   CHECK(snapshot() == NULL);
   destroy_list();
   destroy_recorder();
   destroy_pool();

   /* 已关闭：拒绝，快照保持关闭前的取值。 */
   begin_recording();
   om_set(1, rts, FALSE, NULL);
   close_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   sink_reset();
   om_set(2, rts, FALSE, NULL);
   t = snapshot();
   CHECK(t != NULL && t->rt_count == 1);
   check_slot_matches_heap(t, 0, 0);
   CHECK(sink_contains("the call is rejected"));

   /* 复位清快照：重新进入录制态后是全零。 */
   sink_reset();
   reset_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   t = snapshot();
   CHECK(t != NULL && snapshot_empty(t));
   CHECK(!sink_contains("pfnOMSetRenderTargets"));

   /* 设置之后关闭成功：本入口不写命令缓冲，关闭的全局屏障照录。 */
   om_set(1, rts, FALSE, &dsv0);
   close_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);

   end_recording();
}

/* ---- 8. 颜色清除：通道没开时开小通道 ---------------------------------------- */

static void
case_clear_color_closed(void)
{
   const float color[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
   struct d3d12_texture_target_record rec;
   const struct d3d12_fake_backend_draw_call *call;
   D3D12DDI_RECT rects[2];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];

   prepare();
   write_rtv(0);
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   rec = heap_record(rtv_cpu_at(0), D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);

   /* 整视图（0 条矩形）：一条 LOAD_OP_CLEAR 的小通道，没有通道内清。 */
   d3d12_fake_backend_reset();
   sink_reset();
   clear_rtv(0, color, 0, NULL);
   flush_pending();
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:clear_attachments") == 0);
   CHECK(draw_count("draw:end_rendering") == 1);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(call->cmdbuf == current_cmdbuf);
   CHECK(call->color_count == 1);
   CHECK(call->color_views[0] == (void *)(uintptr_t)rec.view);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->color_clears[0][0] == 0.25f);
   CHECK(call->color_clears[0][1] == 0.5f);
   CHECK(call->color_clears[0][2] == 0.75f);
   CHECK(call->color_clears[0][3] == 1.0f);
   CHECK(call->depth_stencil_view == NULL);
   CHECK(!call->depth_attach && !call->stencil_attach);
   CHECK(call->area_x == 0 && call->area_y == 0);
   CHECK(call->area_width == 64 && call->area_height == 64);
   CHECK(call->layers == 1);
   CHECK(pass_state()->open == false);
   CHECK(!sink_contains("pfnClearRenderTargetView"));

   /* 一条矩形：LOAD 的小通道加通道内一条矩形（层范围是整个视图）。 */
   d3d12_fake_backend_reset();
   sink_reset();
   memset(rects, 0, sizeof(rects));
   rects[0].left = 10;
   rects[0].top = 20;
   rects[0].right = 30;
   rects[0].bottom = 40;
   clear_rtv(0, color, 1, rects);
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:clear_attachments") == 1);
   CHECK(draw_count("draw:end_rendering") == 1);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   call = draw_last("draw:clear_attachments");
   CHECK(call != NULL);
   CHECK(call->attachment_count == 1);
   CHECK(call->aspects[0] == D3D12_IMAGE_ASPECT_COLOR);
   CHECK(call->clear_slots[0] == 0);
   CHECK(call->clear_colors[0][0] == 0.25f);
   CHECK(call->clear_colors[0][3] == 1.0f);
   CHECK(call->rect_count == 1);
   CHECK(call->rects[0][0] == 10 && call->rects[0][1] == 20);
   CHECK(call->rects[0][2] == 20 && call->rects[0][3] == 20);
   CHECK(call->rects[0][4] == 0 && call->rects[0][5] == 1);
   CHECK(pass_state()->open == false);

   /* 两条矩形：越界为空的那条跳过，负坐标钳到 0。 */
   d3d12_fake_backend_reset();
   rects[0].left = 70;
   rects[0].top = 70;
   rects[0].right = 90;
   rects[0].bottom = 90;
   rects[1].left = -5;
   rects[1].top = -5;
   rects[1].right = 8;
   rects[1].bottom = 8;
   clear_rtv(0, color, 2, rects);
   call = draw_last("draw:clear_attachments");
   CHECK(call != NULL && call->rect_count == 1);
   CHECK(call->rects[0][0] == 0 && call->rects[0][1] == 0);
   CHECK(call->rects[0][2] == 8 && call->rects[0][3] == 8);

   /* 全部矩形为空：什么也不录。 */
   d3d12_fake_backend_reset();
   sink_reset();
   rects[0].left = 64;
   rects[0].top = 0;
   rects[0].right = 100;
   rects[0].bottom = 10;
   clear_rtv(0, color, 1, rects);
   CHECK(draw_count("draw:begin_rendering") == 0);
   CHECK(draw_count("draw:clear_attachments") == 0);
   CHECK(draw_count("draw:end_rendering") == 0);
   CHECK(!sink_contains("pfnClearRenderTargetView"));
   end_recording();
}

/* ---- 9. 颜色清除：通道开着且该视图是附件 ------------------------------------ */

static void
case_clear_color_in_pass(void)
{
   const float color[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
   struct d3d12_texture_target_record rec;
   const struct d3d12_fake_backend_draw_call *call;
   D3D12DDI_RECT rects[2];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[2];

   prepare();
   write_rtv(0);
   write_rtv(1);
   begin_recording();
   /* 槽 0 是空槽、槽 1 是视图：通道里的附件下标因此是 1（假后端给每个视图交
    * 回同一个句柄，空槽的句柄是 0，按句柄找槽位仍能区分）。 */
   memset(&rts[0], 0, sizeof(rts[0]));
   rts[1] = rtv_cpu_at(1);
   om_set(2, rts, FALSE, NULL);
   CHECK(pass_open());
   rec = heap_record(rtv_cpu_at(1), D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);

   /* 整视图：只在通道内清，附件下标是槽位 1，补一个整幅矩形；不开也不结束
    * 通道。 */
   clear_rtv(1, color, 0, NULL);
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 0);
   CHECK(draw_count("draw:clear_attachments") == 1);
   call = draw_last("draw:clear_attachments");
   CHECK(call != NULL);
   CHECK(call->aspects[0] == D3D12_IMAGE_ASPECT_COLOR);
   CHECK(call->clear_slots[0] == 1);
   CHECK(call->clear_colors[0][0] == 1.0f);
   CHECK(call->clear_colors[0][2] == 0.0f);
   CHECK(call->rect_count == 1);
   CHECK(call->rects[0][0] == 0 && call->rects[0][1] == 0);
   CHECK(call->rects[0][2] == rec.width && call->rects[0][3] == rec.height);
   CHECK(call->rects[0][5] == 1);
   CHECK(pass_state()->open == true);
   CHECK(!sink_contains("pfnClearRenderTargetView"));

   /* 两条矩形：原样交两条。 */
   memset(rects, 0, sizeof(rects));
   rects[0].left = 0;
   rects[0].top = 0;
   rects[0].right = 8;
   rects[0].bottom = 8;
   rects[1].left = 8;
   rects[1].top = 8;
   rects[1].right = 16;
   rects[1].bottom = 16;
   clear_rtv(1, color, 2, rects);
   CHECK(draw_count("draw:clear_attachments") == 2);
   call = draw_last("draw:clear_attachments");
   CHECK(call != NULL && call->rect_count == 2);
   CHECK(call->rects[1][0] == 8 && call->rects[1][2] == 8);
   CHECK(pass_state()->open == true);
   end_recording();
}

/* 多视图通道里的矩形清除：先结束多视图通道，再开一个视图掩码 0 的小通道做通道
 * 内清（Vulkan 在多视图通道里清附件只清 viewMask 选中的视图，D3D12 的清除覆盖
 * 视图的全部数组层）。 */
static void
case_clear_color_multiview_pass(void)
{
   const float color[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
   const struct d3d12_fake_backend_draw_call *call;
   D3D12DDI_RECT rects[1];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];

   prepare();
   write_rtv(0);
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(d3d12_cmd_pass_open_for_binding_mask(
      pass_state(), list_handle(), &dev_mem, current_cmdbuf, snapshot(), 0x3));
   CHECK(pass_state()->open == true);
   CHECK(pass_state()->view_mask == 0x3u);

   /* 带矩形：先结束多视图通道，再开掩码 0 的小通道（加载 LOAD）并清矩形。 */
   memset(rects, 0, sizeof(rects));
   rects[0].right = 8;
   rects[0].bottom = 8;
   clear_rtv(0, color, 1, rects);
   CHECK(draw_count("draw:end_rendering") == 2);
   CHECK(draw_count("draw:begin_rendering") == 2);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->view_mask == 0);
   CHECK(call != NULL && call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(draw_count("draw:clear_attachments") == 1);
   call = draw_last("draw:clear_attachments");
   CHECK(call != NULL && call->rect_count == 1);
   CHECK(call->rects[0][2] == 8 && call->rects[0][3] == 8);
   CHECK(pass_state()->open == false);
   end_recording();
}

/* ---- 10. 颜色清除：通道开着但不是附件 --------------------------------------- */
static void
case_clear_color_other_target(void)
{
   const float color[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
   struct d3d12_texture_target_record rec;
   const struct d3d12_fake_backend_draw_call *call;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv;

   prepare();
   write_rtv(0);
   write_dsv(0, 0);
   begin_recording();
   /* 通道开在深度模板视图上，清的是颜色视图：不是附件。 */
   dsv = dsv_cpu_at(0);
   om_set(0, NULL, FALSE, &dsv);
   CHECK(pass_open());
   rec = heap_record(rtv_cpu_at(0), D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);

   clear_rtv(0, color, 0, NULL);
   flush_pending();
   CHECK(draw_count("draw:end_rendering") == 2);
   CHECK(draw_count("draw:begin_rendering") == 2);
   CHECK(draw_count("draw:clear_attachments") == 0);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(call->color_count == 1);
   CHECK(call->color_views[0] == (void *)(uintptr_t)rec.view);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->area_width == rec.width && call->area_height == rec.height);
   CHECK(call->depth_stencil_view == NULL);
   CHECK(pass_state()->open == false);
   CHECK(!sink_contains("pfnClearRenderTargetView"));
   end_recording();
}

/* ---- 11. 清除值四类：UNORM、UINT、SINT、FLOAT ------------------------------- */

static void
case_clear_color_values(void)
{
   const float color[4] = { 3.7f, -1.0f, (float)NAN, 256.0f };
   const struct d3d12_fake_backend_draw_call *call;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];

   prepare();
   /* 槽 11 与 14 是浮点类别（UNORM 与 FLOAT），槽 12 与 13 是整数类别。 */
   write_rtv_on(11, rt_res_mem, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0);
   write_rtv_on(12, rt_res_mem, DXGI_FORMAT_R8G8B8A8_UINT, 0, 0);
   write_rtv_on(13, rt_res_mem, DXGI_FORMAT_R8G8B8A8_SINT, 0, 0);
   write_rtv_on(14, float_res_mem, DXGI_FORMAT_R32_FLOAT, 0, 0);
   begin_recording();
   rts[0] = rtv_cpu_at(11);
   om_set(1, rts, FALSE, NULL);

   /* UNORM：交浮点原值（含负数、越界与 NaN）。 */
   clear_rtv(11, color, 0, NULL);
   flush_pending();
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(call->color_clears[0][0] == 3.7f);
   CHECK(call->color_clears[0][1] == -1.0f);
   CHECK(call->color_clears[0][2] != call->color_clears[0][2]);
   CHECK(call->color_clears[0][3] == 256.0f);

   /* UINT：逐通道钳到 8 位，负数与 NaN 归 0，越界收进范围。 */
   clear_rtv(12, color, 0, NULL);
   flush_pending();
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(float_bits(call->color_clears[0][0]) == 3u);
   CHECK(float_bits(call->color_clears[0][1]) == 0u);
   CHECK(float_bits(call->color_clears[0][2]) == 0u);
   CHECK(float_bits(call->color_clears[0][3]) == 255u);

   /* SINT：逐通道钳到 8 位有符号，NaN 归 0。 */
   clear_rtv(13, color, 0, NULL);
   flush_pending();
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK((int32_t)float_bits(call->color_clears[0][0]) == 3);
   CHECK((int32_t)float_bits(call->color_clears[0][1]) == -1);
   CHECK((int32_t)float_bits(call->color_clears[0][2]) == 0);
   CHECK((int32_t)float_bits(call->color_clears[0][3]) == 127);

   /* FLOAT：交浮点原值。 */
   clear_rtv(14, color, 0, NULL);
   flush_pending();
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(call->color_clears[0][0] == 3.7f);
   CHECK(call->color_clears[0][1] == -1.0f);
   CHECK(call->color_clears[0][2] != call->color_clears[0][2]);
   CHECK(call->color_clears[0][3] == 256.0f);
   end_recording();
}

/* ---- 12. 深度模板清除：面、标志与只读 --------------------------------------- */

static void
case_clear_depth_stencil(void)
{
   const struct d3d12_fake_backend_draw_call *call;
   D3D12DDI_RECT rects[1];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv;

   prepare();
   write_dsv_flags(0, ds_res_mem, DXGI_FORMAT_D24_UNORM_S8_UINT,
                   D3D12DDI_CREATE_DSV_FLAG_NONE);
   write_dsv_flags(1, ds_res_mem, DXGI_FORMAT_D24_UNORM_S8_UINT,
                   D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH);
   write_dsv_flags(2, ds_res_mem, DXGI_FORMAT_D24_UNORM_S8_UINT,
                   D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL);
   write_dsv_flags(3, ds_res_mem, DXGI_FORMAT_D24_UNORM_S8_UINT,
                   D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH |
                      D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL);
   write_dsv_flags(4, d32_res_mem, DXGI_FORMAT_D32_FLOAT,
                   D3D12DDI_CREATE_DSV_FLAG_NONE);
   begin_recording();
   dsv = dsv_cpu_at(0);
   om_set(0, NULL, FALSE, &dsv);

   /* 标志 1（深度）：只挂深度一面、LOAD_OP_CLEAR。 */
   clear_dsv(0, 1, 0.5f, 7, 0, NULL);
   flush_pending();
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:clear_attachments") == 0);
   CHECK(draw_count("draw:end_rendering") == 1);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(call->depth_stencil_view != NULL);
   CHECK(call->depth_attach && !call->stencil_attach);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->depth_clear == 0.5f);
   CHECK(call->area_width == 64 && call->area_height == 64);
   CHECK(call->layers == 1);
   CHECK(!sink_contains("pfnClearDepthStencilView"));

   /* 标志 2（模板）：只挂模板一面。 */
   clear_dsv(0, 2, 0.5f, 7, 0, NULL);
   flush_pending();
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(!call->depth_attach && call->stencil_attach);
   CHECK(call->stencil_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->stencil_clear == 7u);

   /* 标志 3（两面）：两面都挂、都清。 */
   clear_dsv(0, 3, 0.25f, 9, 0, NULL);
   flush_pending();
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(call->depth_attach && call->stencil_attach);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->stencil_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->depth_clear == 0.25f && call->stencil_clear == 9u);

   /* 标志 3 带一条矩形：LOAD 的小通道加通道内清，aspect 两位都在。 */
   memset(rects, 0, sizeof(rects));
   rects[0].left = 4;
   rects[0].top = 8;
   rects[0].right = 20;
   rects[0].bottom = 24;
   clear_dsv(0, 3, 0.25f, 9, 1, rects);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(call->stencil_load_op == D3D12_DRAW_LOAD_OP_LOAD);
   call = draw_last("draw:clear_attachments");
   CHECK(call != NULL);
   CHECK(call->aspects[0] ==
         (D3D12_IMAGE_ASPECT_DEPTH | D3D12_IMAGE_ASPECT_STENCIL));
   CHECK(call->clear_depths[0] == 0.25f && call->clear_stencils[0] == 9u);
   CHECK(call->rect_count == 1);
   CHECK(call->rects[0][0] == 4 && call->rects[0][1] == 8);
   CHECK(call->rects[0][2] == 16 && call->rects[0][3] == 16);

   /* 标志 0 与 4：写原因、整次忽略。 */
   sink_reset();
   clear_dsv(0, 0, 0.0f, 0, 0, NULL);
   flush_pending();
   CHECK(sink_contains("ClearFlags=0x00000000 asks for no face"));
   sink_reset();
   clear_dsv(0, 4, 0.0f, 0, 0, NULL);
   flush_pending();
   CHECK(sink_contains("ClearFlags=0x00000004 has bits outside"));

   /* 只读面：深度只读清深度、模板只读清模板、两面只读清两面各写原因、不录
    * 任何命令。 */
   sink_reset();
   clear_dsv(1, 1, 0.0f, 0, 0, NULL);
   flush_pending();
   CHECK(sink_contains("read-only on depth"));
   sink_reset();
   clear_dsv(2, 2, 0.0f, 0, 0, NULL);
   flush_pending();
   CHECK(sink_contains("read-only on stencil"));
   sink_reset();
   clear_dsv(3, 3, 0.0f, 0, 0, NULL);
   flush_pending();
   CHECK(sink_contains("read-only on depth"));
   CHECK(sink_contains("read-only on stencil"));
   CHECK(draw_count("draw:begin_rendering") == 4);

   /* 单平面格式（D32_FLOAT）清两面：模板面写原因跳过，深度照清。 */
   sink_reset();
   clear_dsv(4, 3, 0.75f, 0, 0, NULL);
   flush_pending();
   CHECK(sink_contains("has no stencil plane"));
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(call->depth_attach && !call->stencil_attach);
   CHECK(call->depth_clear == 0.75f);
   end_recording();
}

/* ---- 13. 深度模板清除：通道里与通道外 --------------------------------------- */

static void
case_clear_depth_stencil_in_pass(void)
{
   const struct d3d12_fake_backend_draw_call *call;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv;

   prepare();
   write_dsv(0, 0);
   begin_recording();
   dsv = dsv_cpu_at(0);
   om_set(0, NULL, FALSE, &dsv);
   CHECK(pass_open());

   /* 通道开着且该视图是附件：只在通道内清，aspect 两位都在。 */
   clear_dsv(0, 3, 0.125f, 5, 0, NULL);
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 0);
   CHECK(draw_count("draw:clear_attachments") == 1);
   call = draw_last("draw:clear_attachments");
   CHECK(call != NULL);
   CHECK(call->aspects[0] ==
         (D3D12_IMAGE_ASPECT_DEPTH | D3D12_IMAGE_ASPECT_STENCIL));
   CHECK(call->clear_depths[0] == 0.125f && call->clear_stencils[0] == 5u);
   CHECK(call->rect_count == 1);
   CHECK(call->rects[0][2] == 64 && call->rects[0][3] == 64);
   CHECK(pass_state()->open == true);
   end_recording();
}

static void
case_clear_depth_stencil_out_of_pass(void)
{
   const struct d3d12_fake_backend_draw_call *call;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];

   prepare();
   write_rtv(0);
   write_dsv(0, 0);
   begin_recording();
   /* 通道开在颜色视图上，清的是深度模板视图：不是附件。 */
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open());

   clear_dsv(0, 1, 0.5f, 0, 0, NULL);
   flush_pending();
   CHECK(draw_count("draw:end_rendering") == 2);
   CHECK(draw_count("draw:begin_rendering") == 2);
   CHECK(draw_count("draw:clear_attachments") == 0);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(call->depth_attach && !call->stencil_attach);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->depth_clear == 0.5f);
   CHECK(call->color_count == 0);
   CHECK(pass_state()->open == false);
   end_recording();
}

/* ---- 14. 拒绝与后端失败 ----------------------------------------------------- */

static void
case_clear_rejections(void)
{
   const float color[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
   D3D12DDI_CPU_DESCRIPTOR_HANDLE zero;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];

   prepare();
   write_rtv(0);
   write_empty_rtv(9);
   write_dsv(0, 0);
   write_empty_dsv(5);

   /* 已建（没有复位）的列表：拒绝，写原因，不调后端。 */
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   create_list();
   sink_reset();
   clear_rtv(0, color, 0, NULL);
   flush_pending();
   CHECK(sink_contains("pfnClearRenderTargetView: command list"));
   CHECK(sink_contains("the call is rejected"));
   sink_reset();
   clear_dsv(0, 1, 0.0f, 0, 0, NULL);
   flush_pending();
   CHECK(sink_contains("pfnClearDepthStencilView: command list"));
   CHECK(sink_contains("the call is rejected"));
   CHECK(draw_count("draw:begin_rendering") == 0);
   destroy_list();
   destroy_recorder();
   destroy_pool();

   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);

   /* 颜色数组为空。 */
   sink_reset();
   cl_table.pfnClearRenderTargetView(list_handle(), rtv_cpu_at(0), NULL, 0,
                                     NULL);
   CHECK(sink_contains("ColorRGBA is NULL"));

   /* 句柄为 0。 */
   memset(&zero, 0, sizeof(zero));
   sink_reset();
   cl_table.pfnClearRenderTargetView(list_handle(), zero, color, 0, NULL);
   CHECK(sink_contains("the render target handle is 0"));
   sink_reset();
   cl_table.pfnClearDepthStencilView(list_handle(), zero, 1, 0.0f, 0, 0, NULL);
   CHECK(sink_contains("the depth stencil handle is 0"));

   /* 句柄在别的类型的堆里。 */
   sink_reset();
   cl_table.pfnClearRenderTargetView(list_handle(), dsv_cpu_at(0), color, 0,
                                     NULL);
   CHECK(sink_contains("is not in a RTV heap"));
   sink_reset();
   cl_table.pfnClearDepthStencilView(list_handle(), rtv_cpu_at(0), 1, 0.0f, 0,
                                     0, NULL);
   CHECK(sink_contains("is not in a DSV heap"));

   /* 空记录（建视图时资源为空）：写原因、忽略。 */
   sink_reset();
   clear_rtv(9, color, 0, NULL);
   flush_pending();
   CHECK(sink_contains("the view record is empty"));
   sink_reset();
   clear_dsv(5, 1, 0.0f, 0, 0, NULL);
   flush_pending();
   CHECK(sink_contains("the view record is empty"));

   /* 有矩形而矩形数组为空。 */
   sink_reset();
   cl_table.pfnClearRenderTargetView(list_handle(), rtv_cpu_at(0), color, 1,
                                     NULL);
   CHECK(sink_contains("pRects is NULL but NumRects=1"));
   sink_reset();
   cl_table.pfnClearDepthStencilView(list_handle(), dsv_cpu_at(0), 1, 0.0f, 0,
                                     1, NULL);
   CHECK(sink_contains("pRects is NULL but NumRects=1"));
   CHECK(draw_count("draw:begin_rendering") == 0);

   /* 开通道的后端失败：列表进入出错态并报一次，之后的调用按"忽略"接受。 */
   sink_reset();
   d3d12_fake_backend_fail_cmd_begin_rendering(E_FAIL);
   clear_rtv(0, color, 0, NULL);
   CHECK(!d3d12_cmd_pass_flush_pending(pass_state(), list_handle(), &dev_mem,
                                       current_cmdbuf));
   CHECK(sink_contains("cmd_begin_rendering returned HRESULT 0x80004005"));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   d3d12_fake_backend_fail_cmd_begin_rendering(S_OK);
   sink_reset();
   clear_rtv(0, color, 0, NULL);
   flush_pending();
   CHECK(!sink_contains("pfnClearRenderTargetView"));
   CHECK(draw_count("draw:begin_rendering") == 1);
   end_recording();
}

/* ---- 15. 整视图清除记为待清：并入、兑现与不重叠的通道保持 ------------------- */

static void
case_clear_deferred(void)
{
   const float color[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
   struct d3d12_texture_target_record rec;
   const struct d3d12_fake_backend_draw_call *call;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv;
   D3D12DDI_RECT rects[1];

   prepare();
   write_rtv(0);
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   d3d12_fake_backend_reset();

   /* 整视图清除、视图不是开着的通道的附件：不录任何绘制记录，记为待清。 */
   clear_rtv(0, color, 0, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(pass_state()->pending != NULL &&
         pass_state()->pending->count == 1);

   /* 绑定同一视图开通道：待清并入为 LOAD_OP_CLEAR，表清空，没有通道内清。 */
   CHECK(pass_open());
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   CHECK(draw_count("draw:clear_attachments") == 0);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(call->color_count == 1);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->color_clears[0][0] == 0.25f);
   CHECK(call->color_clears[0][1] == 0.5f);
   CHECK(call->color_clears[0][2] == 0.75f);
   CHECK(call->color_clears[0][3] == 1.0f);
   CHECK(pass_state()->pending->count == 0);
   end_recording();

   /* 不绑定就清深度模板：记为待清；绑同一视图开通道并入，两面都按 CLEAR 开。 */
   write_dsv(0, 0);
   begin_recording();
   d3d12_fake_backend_reset();
   clear_dsv(0, 3, 0.5f, 9, 0, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   dsv = dsv_cpu_at(0);
   om_set(0, NULL, FALSE, &dsv);
   CHECK(pass_open());
   CHECK(draw_count("draw:begin_rendering") == 1);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->depth_clear == 0.5f);
   CHECK(call->stencil_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->stencil_clear == 9u);
   end_recording();

   /* 带矩形的清除仍然立刻开 LOAD 的小通道加通道内清，不进待清。 */
   begin_recording();
   d3d12_fake_backend_reset();
   memset(rects, 0, sizeof(rects));
   rects[0].left = 10;
   rects[0].top = 20;
   rects[0].right = 30;
   rects[0].bottom = 40;
   clear_rtv(0, color, 1, rects);
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:clear_attachments") == 1);
   CHECK(draw_count("draw:end_rendering") == 1);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL && call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   call = draw_last("draw:clear_attachments");
   CHECK(call != NULL && call->rect_count == 1);
   CHECK(call->rects[0][0] == 10 && call->rects[0][1] == 20);
   CHECK(call->rects[0][2] == 20 && call->rects[0][3] == 20);
   CHECK(call->rects[0][4] == 0 && call->rects[0][5] == 1);
   CHECK(pass_state()->pending == NULL ||
         pass_state()->pending->count == 0);
   end_recording();

   /* 通道开在深度模板上、清另一个颜色视图：被清视图与开着的通道的附件没有
    * 子资源重叠，通道保持开着，待清等到经公共解析的命令再兑现（清除入口找
    * 槽位只比视图句柄，"开在深度模板上、清另一个颜色视图"的写法避开假后端
    * 给所有视图交回同一句柄的局限）。 */
   write_rtv(0);
   write_dsv(0, 0);
   begin_recording();
   d3d12_fake_backend_reset();
   rec = heap_record(rtv_cpu_at(0), D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);
   dsv = dsv_cpu_at(0);
   om_set(0, NULL, FALSE, &dsv);
   CHECK(pass_open());
   CHECK(pass_state()->open == true);
   clear_rtv(0, color, 0, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   CHECK(pass_state()->open == true);
   CHECK(pass_state()->pending != NULL &&
         pass_state()->pending->count == 1);
   {
      struct d3d12_device *dev;
      void *cb;
      bool ok = d3d12_cmd_list_recording_target(list_handle(),
                                                "pfnCopyBufferRegion", &dev,
                                                &cb);

      CHECK(ok);
   }
   /* 兑现先结束开着的通道，再开只含该视图的小通道随即结束。 */
   CHECK(d3d12_fake_backend_draw_call_count() == 4);
   call = d3d12_fake_backend_draw_call(1);
   CHECK(call != NULL && strcmp(call->name, "draw:end_rendering") == 0);
   call = d3d12_fake_backend_draw_call(2);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->color_count == 1);
   CHECK(call->color_views[0] == (void *)(uintptr_t)rec.view);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->depth_stencil_view == NULL);
   call = d3d12_fake_backend_draw_call(3);
   CHECK(call != NULL && strcmp(call->name, "draw:end_rendering") == 0);
   CHECK(pass_state()->pending->count == 0);
   end_recording();

   /* 只读面在清除入口就被跳过：写原因、不录任何记录、不进待清。 */
   write_dsv(1, 1);
   begin_recording();
   d3d12_fake_backend_reset();
   sink_reset();
   clear_dsv(1, 1, 0.5f, 0, 0, NULL);
   CHECK(sink_contains("read-only on depth"));
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(pass_state()->pending == NULL ||
         pass_state()->pending->count == 0);
   end_recording();
}

/* 整视图清除的层数多于多视图通道选中的视图：清除不并入多视图通道（Vulkan 的
 * 加载清除只作用于 viewMask 选中的视图，D3D12 的清除覆盖视图的全部数组层），
 * 先按掩码 0 的小通道把 4 层一起清掉，再开多视图通道（加载 LOAD）。 */
static void
case_clear_deferred_multiview(void)
{
   static const float color[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
   const struct d3d12_fake_backend_draw_call *call;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   struct d3d12_texture_target_record rec;
   uint64_t heap_mem[128];
   uint64_t res_mem[96];

   /* 另建一张 4 层的颜色纹理，RTV 覆盖层 0～3。 */
   prepare();
   desc = target_texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM,
                              D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   desc.DepthOrArraySize = 4;
   CHECK(create_target_texture(heap_mem, res_mem, desc) == S_OK);
   write_rtv_layers_on(0, res_mem, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0, 4);

   begin_recording();
   d3d12_fake_backend_reset();
   rec = heap_record(rtv_cpu_at(0), D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);
   CHECK(rec.layer_count == 4);

   /* 整视图清除：记为待清，不录绘制记录。 */
   clear_rtv(0, color, 0, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(pending_count() == 1);
   CHECK(pass_state()->pending->clears[0].rec.layer_count == 4);

   /* 视图实例化的绘制（ViewInstanceCount=2 指向层 0、1，掩码 0x3）：清除按
    * 掩码 0 的小通道先兑现（层 0～3 一起清），再开多视图通道、加载 LOAD。 */
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(d3d12_cmd_pass_open_for_binding_mask(pass_state(), list_handle(),
                                              &dev_mem, current_cmdbuf,
                                              snapshot(), 0x3));
   CHECK(d3d12_fake_backend_draw_call_count() == 3);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call != NULL && call->view_mask == 0);
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call != NULL && call->color_views[0] == (void *)(uintptr_t)rec.view);
   CHECK(call != NULL && call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call != NULL && call->color_clears[0][0] == 0.25f &&
         call->color_clears[0][1] == 0.5f &&
         call->color_clears[0][2] == 0.75f &&
         call->color_clears[0][3] == 1.0f);
   CHECK(call != NULL && call->area_width == 64 && call->area_height == 64);
   /* 小通道的层数是视图的全部层：没被掩码选中的层 2、3 也清。 */
   CHECK(call != NULL && call->layers == 4);
   call = d3d12_fake_backend_draw_call(1);
   CHECK(call != NULL && strcmp(call->name, "draw:end_rendering") == 0);
   call = d3d12_fake_backend_draw_call(2);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call != NULL && call->view_mask == 0x3u);
   CHECK(call != NULL && call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(pending_count() == 0);
   CHECK(pass_state()->view_mask == 0x3u);
   end_recording();
   destroy_target_texture(heap_mem, res_mem);
}

/* ---- 16. 丢弃 pfnDiscardResource：整子资源按清零记待清 ---------------------- */

static void
case_discard(void)
{
   const struct d3d12_cmd_pass_clear *item;
   const struct d3d12_fake_backend_draw_call *call;
   D3D12DDIARG_DISCARD_RESOURCE_0003 args;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   D3D12DDI_RECT rect;
   struct d3d12_device *dev;
   void *cb;
   unsigned k;
   bool ok;

   /* 表项：命令列表表的 pfnDiscardResource 是本文件的入口。 */
   prepare();
   CHECK(cl_table.pfnDiscardResource == d3d12_cmd_list_discard_resource);

   /* 整资源丢弃（pArgs 为空）：8 个子资源逐项记为待清，不录绘制记录；
    * 第一次调用写关键行。 */
   write_rtv(0);
   begin_recording();
   d3d12_fake_backend_reset();
   sink_reset();
   discard(rt_res_mem, NULL);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(pending_count() == 8);
   for (k = 0; k < 8; k++) {
      item = &pass_state()->pending->clears[k];
      CHECK(!item->is_dsv);
      CHECK(item->aspects == D3D12_IMAGE_ASPECT_COLOR);
      CHECK(item->rec.format == DXGI_FORMAT_R8G8B8A8_UNORM);
      CHECK(item->rec.mip == k % 4);
      CHECK(item->rec.base_layer == k / 4);
      CHECK(item->rec.layer_count == 1);
      CHECK(item->rec.width == 64u >> (k % 4));
      CHECK(item->color[0] == 0.0f && item->color[1] == 0.0f &&
            item->color[2] == 0.0f && item->color[3] == 0.0f);
   }
   CHECK(sink_contains("pfnDiscardResource: command list"));

   /* 接上（同一组）：经公共解析兑现待清，8 个子资源录 8 个清零的小通道
    * （16 条绘制记录，偶数条开、奇数条结束）。 */
   ok = d3d12_cmd_list_recording_target(list_handle(), "pfnCopyBufferRegion",
                                        &dev, &cb);
   CHECK(ok);
   CHECK(d3d12_fake_backend_draw_call_count() == 16);
   for (k = 0; k < 8; k++) {
      call = d3d12_fake_backend_draw_call(2 * k);
      CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
      CHECK(call->color_count == 1);
      CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
      CHECK(call->color_clears[0][0] == 0.0f &&
            call->color_clears[0][1] == 0.0f &&
            call->color_clears[0][2] == 0.0f &&
            call->color_clears[0][3] == 0.0f);
      CHECK(call->area_width == 64u >> (k % 4));
      call = d3d12_fake_backend_draw_call(2 * k + 1);
      CHECK(call != NULL && strcmp(call->name, "draw:end_rendering") == 0);
   }
   CHECK(pending_count() == 0);
   end_recording();

   /* 单个子资源：子资源 1 是 mip 1、层 0，该 mip 宽 32。 */
   prepare();
   write_rtv(0);
   begin_recording();
   memset(&args, 0, sizeof(args));
   args.FirstSubresource = 1;
   args.NumSubresources = 1;
   discard(rt_res_mem, &args);
   CHECK(pending_count() == 1);
   item = &pass_state()->pending->clears[0];
   CHECK(item->rec.mip == 1 && item->rec.base_layer == 0);
   CHECK(item->rec.width == 32);
   end_recording();

   /* 子资源范围越界：写一行原因、忽略，表保持为空。 */
   prepare();
   write_rtv(0);
   begin_recording();
   sink_reset();
   memset(&args, 0, sizeof(args));
   args.FirstSubresource = 7;
   args.NumSubresources = 2;
   discard(rt_res_mem, &args);
   CHECK(pending_count() == 0);
   CHECK(sink_contains("FirstSubresource=7 NumSubresources=2 exceeds the 8 "
                       "subresources"));
   end_recording();

   /* 个数为 0：什么也不录，不写原因。 */
   prepare();
   write_rtv(0);
   begin_recording();
   sink_reset();
   memset(&args, 0, sizeof(args));
   args.NumSubresources = 0;
   discard(rt_res_mem, &args);
   CHECK(pending_count() == 0);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(!sink_contains("the discard is ignored"));
   end_recording();

   /* 带矩形：不是整子资源，什么也不录，不写原因。 */
   prepare();
   write_rtv(0);
   begin_recording();
   sink_reset();
   memset(&rect, 0, sizeof(rect));
   rect.right = 8;
   rect.bottom = 8;
   memset(&args, 0, sizeof(args));
   args.NumRects = 1;
   args.pRects = &rect;
   args.NumSubresources = 1;
   discard(rt_res_mem, &args);
   CHECK(pending_count() == 0);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(!sink_contains("the discard is ignored"));
   end_recording();

   /* 有矩形而矩形数组为空：写一行原因、忽略。 */
   prepare();
   write_rtv(0);
   begin_recording();
   sink_reset();
   memset(&args, 0, sizeof(args));
   args.NumRects = 2;
   args.NumSubresources = 1;
   discard(rt_res_mem, &args);
   CHECK(pending_count() == 0);
   CHECK(sink_contains("pRects is NULL but NumRects=2"));
   end_recording();

   /* 深度模板整资源：16 个子资源（4 级 mip、2 层、2 面）逐项记为待清，
    * 同一子资源的两面并成一项（8 项，两面都在）。 */
   prepare();
   write_rtv(0);
   begin_recording();
   discard(ds_res_mem, NULL);
   CHECK(pending_count() == 8);
   for (k = 0; k < 8; k++) {
      item = &pass_state()->pending->clears[k];
      CHECK(item->is_dsv);
      CHECK(item->aspects ==
            (D3D12_IMAGE_ASPECT_DEPTH | D3D12_IMAGE_ASPECT_STENCIL));
      CHECK(item->depth == 0.0f && item->stencil == 0u);
      CHECK(item->rec.format == DXGI_FORMAT_D24_UNORM_S8_UINT);
   }
   end_recording();

   /* 单平面深度整资源：8 个子资源逐项记为待清，面位只有深度。 */
   prepare();
   write_rtv(0);
   begin_recording();
   discard(d32_res_mem, NULL);
   CHECK(pending_count() == 8);
   for (k = 0; k < 8; k++)
      CHECK(pass_state()->pending->clears[k].aspects ==
            D3D12_IMAGE_ASPECT_DEPTH);
   end_recording();

   /* 不带 RT、DS 标志的纹理：没有可清附件，只写详细行，不写原因。 */
   prepare();
   write_rtv(0);
   begin_recording();
   sink_reset();
   discard(plain_res_mem, NULL);
   CHECK(pending_count() == 0);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(!sink_contains("the discard is ignored"));
   end_recording();

   /* 无类型渲染目标：选族内第一个可作附件的有类型成员（R8G8B8A8_UNORM）。 */
   prepare();
   write_rtv(0);
   begin_recording();
   discard(tl_res_mem, NULL);
   CHECK(pending_count() == 1);
   CHECK(pass_state()->pending->clears[0].rec.format ==
         DXGI_FORMAT_R8G8B8A8_UNORM);
   end_recording();

   /* 无类型深度模板（R32_TYPELESS）：DS 一路也要先跳过无类型成员，选出
    * D32_FLOAT 而不是母格式本身；单平面只有深度一面。 */
   prepare();
   write_rtv(0);
   begin_recording();
   discard(tlds_res_mem, NULL);
   CHECK(pending_count() == 1);
   item = &pass_state()->pending->clears[0];
   CHECK(item->is_dsv);
   CHECK(item->aspects == D3D12_IMAGE_ASPECT_DEPTH);
   CHECK(item->depth == 0.0f);
   CHECK(item->rec.format == DXGI_FORMAT_D32_FLOAT);
   CHECK(item->rec.mip == 0 && item->rec.width == 64);
   end_recording();

   /* 通道开着且该子资源是附件：只在通道内清（附件下标是槽位，补一个整幅
    * 矩形），不开也不结束通道，不记待清。 */
   prepare();
   write_rtv(0);
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open());
   memset(&args, 0, sizeof(args));
   args.NumSubresources = 1;
   discard(rt_res_mem, &args);
   CHECK(draw_count("draw:clear_attachments") == 1);
   call = draw_last("draw:clear_attachments");
   CHECK(call != NULL);
   CHECK(call->aspects[0] == D3D12_IMAGE_ASPECT_COLOR);
   CHECK(call->clear_slots[0] == 0);
   CHECK(call->clear_colors[0][0] == 0.0f &&
         call->clear_colors[0][1] == 0.0f &&
         call->clear_colors[0][2] == 0.0f &&
         call->clear_colors[0][3] == 0.0f);
   CHECK(call->rect_count == 1);
   CHECK(call->rects[0][0] == 0 && call->rects[0][1] == 0);
   CHECK(call->rects[0][2] == 64 && call->rects[0][3] == 64);
   CHECK(call->rects[0][4] == 0 && call->rects[0][5] == 1);
   CHECK(pass_state()->open == true);
   CHECK(pending_count() == 0);
   end_recording();

   /* 先丢弃后绑定开通道：待清并入为 LOAD_OP_CLEAR，清除值全 0，表清空。 */
   prepare();
   write_rtv(0);
   begin_recording();
   d3d12_fake_backend_reset();
   memset(&args, 0, sizeof(args));
   args.NumSubresources = 1;
   discard(rt_res_mem, &args);
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open());
   CHECK(draw_count("draw:begin_rendering") == 1);
   call = draw_last("draw:begin_rendering");
   CHECK(call != NULL);
   CHECK(call->color_count == 1);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->color_clears[0][0] == 0.0f &&
         call->color_clears[0][1] == 0.0f &&
         call->color_clears[0][2] == 0.0f &&
         call->color_clears[0][3] == 0.0f);
   CHECK(pending_count() == 0);
   end_recording();

   /* 句柄为空与没有建出的资源：各写一行原因、忽略，没有记录。 */
   prepare();
   write_rtv(0);
   begin_recording();
   sink_reset();
   discard(NULL, NULL);
   CHECK(sink_contains("hDrvResource is NULL"));
   {
      uint64_t zero_res[64];

      memset(zero_res, 0, sizeof(zero_res));
      sink_reset();
      discard(zero_res, NULL);
      CHECK(sink_contains("is not a created resource"));
   }
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(pending_count() == 0);
   end_recording();

   /* 关闭之后的列表：写原因拒绝，没有新的绘制记录。 */
   prepare();
   write_rtv(0);
   begin_recording();
   close_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   sink_reset();
   discard(rt_res_mem, NULL);
   CHECK(sink_contains("pfnDiscardResource: command list"));
   CHECK(sink_contains("is closed, the call is rejected"));
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   end_recording();
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   setup_table();
   prepare();

   CHECK(create_target_texture(
            rt_heap_mem, rt_res_mem,
            target_texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM,
                                D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)) ==
         S_OK);
   CHECK(create_target_texture(
            ds_heap_mem, ds_res_mem,
            target_texture_desc(DXGI_FORMAT_D24_UNORM_S8_UINT,
                                D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) ==
         S_OK);
   CHECK(create_target_texture(
            float_heap_mem, float_res_mem,
            target_texture_desc(DXGI_FORMAT_R32_FLOAT,
                                D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)) ==
          S_OK);
   CHECK(create_target_texture(
            d32_heap_mem, d32_res_mem,
            target_texture_desc(DXGI_FORMAT_D32_FLOAT,
                                D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) ==
          S_OK);
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc = target_texture_desc(
         DXGI_FORMAT_R8G8B8A8_TYPELESS, D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);

      desc.MipLevels = 1;
      desc.DepthOrArraySize = 1;
      CHECK(create_target_texture(tl_heap_mem, tl_res_mem, desc) == S_OK);
   }
   CHECK(create_texture_with(
            plain_heap_mem, plain_res_mem,
            target_texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM,
                                D3D12DDI_RESOURCE_FLAG_0003_NONE),
            D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, NULL) == S_OK);
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc = target_texture_desc(
         DXGI_FORMAT_R32_TYPELESS, D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);

      desc.MipLevels = 1;
      desc.DepthOrArraySize = 1;
      CHECK(create_target_texture(tlds_heap_mem, tlds_res_mem, desc) == S_OK);
   }
   CHECK(create_target_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, RTV_HEAP_COUNT,
                            &rtv_mem) == S_OK);
   CHECK(create_target_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV, DSV_HEAP_COUNT,
                            &dsv_mem) == S_OK);

   case_table_entry();
   case_counts();
   case_range();
   case_mismatched_heap();
   case_dsv_readonly();
   case_null_array();
   case_state_gates();
   case_clear_color_closed();
   case_clear_color_in_pass();
   case_clear_color_multiview_pass();
   case_clear_color_other_target();
   case_clear_color_values();
   case_clear_depth_stencil();
   case_clear_depth_stencil_in_pass();
   case_clear_depth_stencil_out_of_pass();
   case_clear_rejections();
   case_clear_deferred();
   case_clear_deferred_multiview();
   case_discard();

   destroy_target_heap(dsv_mem);
   destroy_target_heap(rtv_mem);
   destroy_target_texture(d32_heap_mem, d32_res_mem);
   destroy_target_texture(float_heap_mem, float_res_mem);
   destroy_target_texture(ds_heap_mem, ds_res_mem);
   destroy_target_texture(rt_heap_mem, rt_res_mem);
   destroy_target_texture(plain_heap_mem, plain_res_mem);
   destroy_target_texture(tl_heap_mem, tl_res_mem);
   destroy_target_texture(tlds_heap_mem, tlds_res_mem);
   CHECK(mem_is_zero(d32_res_mem, sizeof(d32_res_mem)));
   CHECK(mem_is_zero(float_res_mem, sizeof(float_res_mem)));
   CHECK(mem_is_zero(ds_res_mem, sizeof(ds_res_mem)));
   CHECK(mem_is_zero(rt_res_mem, sizeof(rt_res_mem)));
   CHECK(mem_is_zero(plain_res_mem, sizeof(plain_res_mem)));
   CHECK(mem_is_zero(tl_res_mem, sizeof(tl_res_mem)));
   CHECK(mem_is_zero(tlds_res_mem, sizeof(tlds_res_mem)));

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0, shaders=0, pipeline states=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_cmd_rt_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
