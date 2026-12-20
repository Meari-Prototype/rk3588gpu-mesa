/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 显式渲染通道两个入口的单测（meson test，套件 d3d12，名称 D12-X12-RPASS；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 设备、纹理、视图、描述符堆、池、录制器与列表都用假后端与假运行时建出；两
 * 个入口直接调（装进表类型 20）。通道里的绘制用绘制一侧的开通
 * 道请求 d3d12_cmd_pass_open_for_binding 代替，屏障用公共解析
 * d3d12_cmd_list_recording_target 代替（两者都是绘制路径真正经过的入口）。
 *
 * 用例与模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/render-pass-ddi/ 的"电脑上的检查"逐条对
 * 应：
 *   1. 访问器：两个状态访问器在空指针与没有建出的对象上回空；建出后显式状态
 *      未激活。
 *   2. 一个颜色槽 CLEAR、结束 PRESERVE：一次开通道，附件加载 CLEAR、清除值逐
 *      字相同；绑定快照就是列表的当前绑定；结束一次，快照清空、状态复原。
 *   3. 通道里绘制并插一个屏障：开两次通道，第二次加载 LOAD（显式通道的存储
 *      一律 STORE，断开后重开只能 LOAD）。
 *   4. 深度 CLEAR、模板 NO_ACCESS（D24S8）：只挂深度一面；断开后重开仍只挂深
 *      度、两面都 LOAD。
 *   5. 颜色 RESOLVE 两个子资源：结束之后解析两次，源矩形与目的坐标逐项相同；
 *      列表先设谓词，解析不开谓词区间（后端没有 cmd:set_predicate）。
 *   6. 只读标志的另一半条件：带 0x8 时描述符必须是只读的 DSV——可写 DSV 上写
 *      一行原因、深度一面不挂；只读 DSV 上照挂、加载 LOAD。
 *   7. 深度模板句柄不可用：句柄不在 DSV 堆里、记录为空两种情形各写一行原因
 *      （同一原因只写第一次），通道照开、这一面不挂、这一面的解析不发。
 *   8. 挂起与恢复：结束访问是 RESOLVE 并带 0x2 的结束不解析，同一份描述去掉
 *      0x2 就解析一次；带 0x4 的开始全部 LOAD（即使给的是 CLEAR）。
 *   9. 拒绝：结束时没有显式通道、计算列表上调用、规则头的四个错误各写一行原
 *      因、都不进出错态；未知标志位 0x20 仍然开通道并写一行。
 *  10. 后端开失败：列表进入出错态、报一次、显式状态不激活。
 *  11. 复位与销毁：复位清显式状态与清单；销毁之后全部对象释放，分配数回基线。
 */
// 文档：D12-X12-RPASS

#include "d3d12_adapter.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_rpass.h"
#include "d3d12_cmd_rt.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_queue.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_cmd_pass_test.c 同一写
 * 法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12cmdrpasstest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* ---- 日志收集 -------------------------------------------------------------- */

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

/* 一段正文在日志里出现的次数（同一原因只写第一次的用例用它核对）。 */
static int
sink_count(const char *sub)
{
   size_t n = strlen(sub);
   const char *p = sink_buf;
   int count = 0;

   if (n == 0)
      return 0;
   while ((p = strstr(p, sub)) != NULL) {
      count++;
      p += n;
   }
   return count;
}

/* ---- 设备、适配器与表 ------------------------------------------------------ */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDIARG_OPENADAPTER open_args;

/* 运行时给的私有内存：四条纹理的堆与资源、两个描述符堆、池、录制器与列表。列
 * 表内嵌的两份通道状态、绑定快照与根参数状态，给足。 */
static uint64_t color_heap_mem[128];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t color_res_mem[96];
static uint64_t two_layer_heap_mem[128];
static uint64_t two_layer_res_mem[96];
static uint64_t ms_heap_mem[128];
static uint64_t ms_res_mem[96];
static uint64_t ss_heap_mem[128];
static uint64_t ss_res_mem[96];
static uint64_t ds_heap_mem[128];
static uint64_t ds_res_mem[96];
static unsigned char *rtv_mem;
static unsigned char *dsv_mem;
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[512];

#define RTV_HEAP_COUNT 16u
#define DSV_HEAP_COUNT 8u
#define TEST_RT_RESOURCE 0x40000741u

/* 建视图时假后端交回的哨兵句柄（所有视图同一个哨兵）。 */
static void *rtv_view_handle;
static void *dsv_view_handle;

static void
prepare(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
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

/* ---- 纹理、堆与视图 -------------------------------------------------------- */

/* 颜色与深度纹理：宽高、层数、mip 级数与采样数由用例给。 */
static D3D12DDIARG_CREATERESOURCE_0109
target_texture_desc(DXGI_FORMAT format, unsigned width, unsigned height,
                    unsigned layers, unsigned mips, unsigned samples,
                    unsigned flags)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = (UINT16)layers;
   desc.MipLevels = (UINT16)mips;
   desc.Format = format;
   desc.SampleDesc.Count = samples;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)flags;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   return desc;
}

static HRESULT
create_target_texture(uint64_t *heap_mem, uint64_t *res_mem,
                      D3D12DDIARG_CREATERESOURCE_0109 desc)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, 128 * sizeof(uint64_t));
   memset(res_mem, 0, 64 * sizeof(uint64_t));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 262144ull;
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
   return core_table.pfnCreateHeapAndResource(make_device(), &heap_desc, hHeap,
                                              hRTHeap, &desc, NULL, session,
                                              hResource);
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
   cpu = core_table.pfnGetCPUDescriptorHandleForHeapStart(make_device(),
                                                          hHeap);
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

/* 最近一条建视图记录交回的哨兵句柄。 */
static void *
last_created_view(void)
{
   int n = d3d12_fake_backend_view_call_count();
   int i;

   for (i = n - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_view_call *call =
         d3d12_fake_backend_view_call(i);

      if (call != NULL && strcmp(call->name, "view:create") == 0)
         return call->handle;
   }
   return NULL;
}

/* RTV 堆上第 index 条的颜色视图。 */
static void
write_rtv_at(uint32_t index, void *resource, uint32_t mip, uint32_t first_layer,
             uint32_t layer_count)
{
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource.pDrvPrivate = resource;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   desc.Tex2D.MipSlice = mip;
   desc.Tex2D.FirstArraySlice = first_layer;
   desc.Tex2D.ArraySize = layer_count;
   desc.Tex2D.PlaneSlice = 0;
   core_table.pfnCreateRenderTargetView(make_device(), &desc,
                                        rtv_cpu_at(index));
}

/* DSV 堆上第 index 条的深度模板视图；readonly 为真带两个只读标志。 */
static void
write_dsv_at(uint32_t index, void *resource, DXGI_FORMAT format, int readonly)
{
   D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource.pDrvPrivate = resource;
   desc.Format = format;
   desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   desc.Flags = (D3D12DDI_CREATE_DEPTH_STENCIL_VIEW_FLAGS)(
      readonly ? (D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH |
                  D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL)
               : D3D12DDI_CREATE_DSV_FLAG_NONE);
   desc.Tex2D.MipSlice = 0;
   desc.Tex2D.FirstArraySlice = 0;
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
   core_table.pfnCommandRecorderSetCommandPoolAsTarget(make_device(),
                                                       hRecorder, hPool);
}

static D3D12DDI_HCOMMANDLIST
list_handle(void)
{
   D3D12DDI_HCOMMANDLIST h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = list_mem;
   return h;
}

static struct d3d12_cmd_list *
list_object(void)
{
   return (struct d3d12_cmd_list *)list_mem;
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

/* 一类队列上的列表：计算列表用于拒绝的用例。 */
static void
begin_recording_flags(D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 rec_args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   CHECK(create_pool() == S_OK);
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(&rec_args, 0, sizeof(rec_args));
   rec_args.QueueFlags = queue_flags;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   CHECK(core_table.pfnCreateCommandRecorder(make_device(), &rec_args,
                                             hRecorder) == S_OK);
   set_recorder_target();

   memset(list_mem, 0, sizeof(list_mem));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = queue_flags;
   args.ID = 1;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   CHECK(core_table.pfnCreateCommandList(make_device(), &args, list_handle(),
                                         hRTList) == S_OK);
   reset_list();
   CHECK(d3d12_cmd_list_state(list_object()) == D3D12_CMD_LIST_STATE_RECORDING);
}

static void
begin_recording(void)
{
   begin_recording_flags(D3D12DDI_COMMAND_QUEUE_FLAG_3D);
}

static void
end_recording(void)
{
   destroy_list();
   destroy_recorder();
   destroy_pool();
}

/* ---- 假后端的记录核对 ------------------------------------------------------ */

static struct d3d12_cmd_pass *
pass_state(void)
{
   return d3d12_cmd_list_pass_rw(list_object());
}

static struct d3d12_cmd_rpass_state *
rpass_state(void)
{
   return d3d12_cmd_list_rpass_rw(list_object());
}

static const struct d3d12_cmd_rt_targets *
snapshot(void)
{
   return d3d12_cmd_list_rt_targets(list_object());
}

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

static int
cmd_count(const char *name)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int count = 0;
   int i;

   for (i = 0; i < n; i++) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         count++;
   }
   return count;
}

/* 假后端绘制记录里第 nth（从 0 起）项某一项的记录；没有时返回 NULL。 */
static const struct d3d12_fake_backend_draw_call *
draw_call_named(const char *name, int nth)
{
   int n = d3d12_fake_backend_draw_call_count();
   int i;

   for (i = 0; i < n; i++) {
      const struct d3d12_fake_backend_draw_call *call =
         d3d12_fake_backend_draw_call(i);

      if (call != NULL && strcmp(call->name, name) == 0) {
         if (nth == 0)
            return call;
         nth--;
      }
   }
   return NULL;
}

/* 最近一条开通道记录。 */
static const struct d3d12_fake_backend_draw_call *
last_begin(void)
{
   int n = draw_count("draw:begin_rendering");

   return draw_call_named("draw:begin_rendering", n - 1);
}

/* 绘制一侧的开通道请求（显式通道中途断开之后的重开走这一条）。 */
static int
pass_open(void)
{
   return d3d12_cmd_pass_open_for_binding(pass_state(), list_handle(),
                                          &dev_mem, acquired_cmdbuf(),
                                          snapshot());
}

/* 屏障：经公共解析结束开着的通道。 */
static bool
barrier_entry(void)
{
   struct d3d12_device *dev;
   void *cmdbuf;

   return d3d12_cmd_list_recording_target(list_handle(), "pfnResourceBarrier",
                                          &dev, &cmdbuf);
}

/* ---- 入口参数的构造 -------------------------------------------------------- */

/* 一个颜色附件描述：句柄、开始与结束访问类型。开始访问是 CLEAR 时清除值取
 * color。 */
static D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053
make_target(D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu,
            D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053 begin,
            D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053 end,
            const float color[4])
{
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 desc;

   memset(&desc, 0, sizeof(desc));
   desc.cpuDescriptor = cpu;
   desc.BeginningAccess.Type = begin;
   if (begin == D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_CLEAR &&
       color != NULL)
      memcpy(desc.BeginningAccess.Clear.ClearValue.Color, color,
             sizeof(desc.BeginningAccess.Clear.ClearValue.Color));
   desc.EndingAccess.Type = end;
   return desc;
}

/* 深度模板描述：两面各自的开始访问类型，深度与模板的清除值由用例给，结束访问
 * 都是 PRESERVE（解析的用例另填）。 */
static D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053
make_depth_stencil(D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu,
                   D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053 depth_begin,
                   D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053 stencil_begin,
                   float depth_clear, uint32_t stencil_clear)
{
   D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 desc;

   memset(&desc, 0, sizeof(desc));
   desc.cpuDescriptor = cpu;
   desc.DepthBeginningAccess.Type = depth_begin;
   desc.DepthBeginningAccess.Clear.ClearValue.DepthStencil.Depth = depth_clear;
   desc.StencilBeginningAccess.Type = stencil_begin;
   desc.StencilBeginningAccess.Clear.ClearValue.DepthStencil.Stencil =
      (UINT8)stencil_clear;
   desc.DepthEndingAccess.Type =
      D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE;
   desc.StencilEndingAccess.Type =
      D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE;
   return desc;
}

static void
begin_pass(UINT count,
           const D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 *targets,
           const D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 *ds,
           D3D12DDIARG_RENDER_PASS_FLAGS_0053 flags)
{
   d3d12_cmd_list_begin_render_pass(list_handle(), count, targets, ds, flags);
}

static void
end_pass(void)
{
   d3d12_cmd_list_end_render_pass(list_handle());
}

/* ---- 用例 ------------------------------------------------------------------ */

/* 访问器与初始状态。 */
static void
case_accessors(void)
{
   CHECK(d3d12_cmd_list_rpass_rw(NULL) == NULL);
   CHECK(d3d12_cmd_list_rpass(NULL) == NULL);
   d3d12_cmd_rpass_reset(NULL);
   d3d12_cmd_rpass_cleanup(NULL);

   begin_recording();
   CHECK(rpass_state() != NULL);
   CHECK(rpass_state()->active == false);
   CHECK(rpass_state()->resolves == NULL);
   CHECK(rpass_state()->resolve_count == 0);
   end_recording();

   /* 销毁拆掉对象（魔数清掉）：访问器据此回空。 */
   CHECK(d3d12_cmd_list_rpass_rw(list_object()) == NULL);
}

/* 一个颜色槽 CLEAR、结束 PRESERVE。 */
static void
case_clear_preserve(void)
{
   static const float clear[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rtd[1];
   const struct d3d12_fake_backend_draw_call *call;

   prepare();
   begin_recording();
   rtd[0] = make_target(rtv_cpu_at(0),
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_CLEAR,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE,
                       clear);
   begin_pass(1, rtd, NULL, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);

   /* 一次开通道：附件加载 CLEAR、清除值逐字相同，区域取该 mip 尺寸。 */
   CHECK(draw_count("draw:begin_rendering") == 1);
   call = last_begin();
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call->color_views[0] == rtv_view_handle);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(memcmp(call->color_clears[0], clear, sizeof(clear)) == 0);
   CHECK(call->depth_stencil_view == NULL);
   CHECK(call->depth_attach == false && call->stencil_attach == false);
   CHECK(call->area_x == 0 && call->area_y == 0);
   CHECK(call->area_width == 64 && call->area_height == 64);
   CHECK(call->layers == 1);

   /* 显式状态与绑定快照：快照就是列表的当前绑定，通道记为开着。 */
   CHECK(pass_state()->open == true);
   CHECK(pass_state()->explicit_open == true);
   CHECK(pass_state()->explicit_depth == false);
   CHECK(pass_state()->explicit_stencil == false);
   CHECK(snapshot() != NULL && snapshot()->rt_count == 1);
   CHECK(snapshot()->has_dsv == false);
   CHECK(rpass_state()->active == true);
   CHECK(rpass_state()->resolve_count == 0);
   CHECK(rpass_state()->flags == 0);

   /* 结束：一次结束，快照清空、显式状态复原。 */
   end_pass();
   CHECK(draw_count("draw:end_rendering") == 1);
   CHECK(pass_state()->open == false);
   CHECK(pass_state()->explicit_open == false);
   CHECK(snapshot() != NULL && snapshot()->rt_count == 0);
   CHECK(rpass_state()->active == false);
   end_recording();
}

/* 通道里绘制并插一个屏障：第二次开通道加载 LOAD。 */
static void
case_reopen_after_barrier(void)
{
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rtd[1];
   const struct d3d12_fake_backend_draw_call *call;

   prepare();
   begin_recording();
   rtd[0] = make_target(rtv_cpu_at(0),
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_CLEAR,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE,
                       NULL);
   begin_pass(1, rtd, NULL, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);
   CHECK(draw_count("draw:begin_rendering") == 1);

   /* 屏障经公共解析结束通道：显式通道的逻辑状态仍为真。 */
   CHECK(barrier_entry());
   CHECK(draw_count("draw:end_rendering") == 1);
   CHECK(pass_state()->open == false);
   CHECK(pass_state()->explicit_open == true);
   CHECK(rpass_state()->active == true);

   /* 下一次绘制照推断按绑定重开：加载一律 LOAD（存储一律 STORE，断开后再开
    * 只能 LOAD）。 */
   CHECK(pass_open());
   CHECK(draw_count("draw:begin_rendering") == 2);
   call = last_begin();
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);

   end_pass();
   CHECK(draw_count("draw:end_rendering") == 2);
   CHECK(pass_state()->explicit_open == false);
   end_recording();
}

/* 深度 CLEAR、模板 NO_ACCESS：只挂深度一面，断开后重开仍只挂深度。 */
static void
case_depth_only(void)
{
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rtd[1];
   D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 ds;
   const struct d3d12_fake_backend_draw_call *call;

   prepare();
   begin_recording();
   rtd[0] = make_target(rtv_cpu_at(0),
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_PRESERVE,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE,
                       NULL);
   ds = make_depth_stencil(dsv_cpu_at(0),
                           D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_CLEAR,
                           D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_NO_ACCESS,
                           0.5f, 0);
   begin_pass(1, rtd, &ds, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);

   CHECK(draw_count("draw:begin_rendering") == 1);
   call = last_begin();
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call->depth_stencil_view == dsv_view_handle);
   CHECK(call->depth_attach == true);
   CHECK(call->stencil_attach == false);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->depth_clear == 0.5f);
   CHECK(pass_state()->explicit_depth == true);
   CHECK(pass_state()->explicit_stencil == false);

   /* 断开之后重开：仍只挂深度，两面都 LOAD。 */
   CHECK(barrier_entry());
   CHECK(pass_open());
   call = last_begin();
   CHECK(call != NULL && call->depth_stencil_view == dsv_view_handle);
   CHECK(call->depth_attach == true);
   CHECK(call->stencil_attach == false);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(call->stencil_load_op == D3D12_DRAW_LOAD_OP_LOAD);
   end_pass();
   end_recording();
}

/* 颜色 RESOLVE 两个子资源：结束之后解析两次，参数逐项相同，谓词区间不开。 */
static void
case_resolve(void)
{
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rtd[1];
   D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS_0053
      subs[2];
   struct d3d12_cmd_predicate *predicate;
   D3D12DDI_HRESOURCE src;
   D3D12DDI_HRESOURCE dst;
   const struct d3d12_fake_backend_draw_call *call;
   int n;

   prepare();
   begin_recording();

   memset(&src, 0, sizeof(src));
   src.pDrvPrivate = ms_res_mem;
   memset(&dst, 0, sizeof(dst));
   dst.pDrvPrivate = ss_res_mem;
   memset(subs, 0, sizeof(subs));
   /* 第一个子资源：整幅（SrcRect 全 0 交空指针）。 */
   subs[0].SrcSubresource = 0;
   subs[0].DstSubresource = 0;
   subs[0].DstX = 0;
   subs[0].DstY = 0;
   /* 第二个子资源：源矩形 (8,8)-(40,24)、目的 (4,4)。 */
   subs[1].SrcSubresource = 1;
   subs[1].DstSubresource = 1;
   subs[1].DstX = 4;
   subs[1].DstY = 4;
   subs[1].SrcRect.left = 8;
   subs[1].SrcRect.top = 8;
   subs[1].SrcRect.right = 40;
   subs[1].SrcRect.bottom = 24;

   rtd[0] = make_target(rtv_cpu_at(2),
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_PRESERVE,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_RESOLVE,
                       NULL);
   rtd[0].EndingAccess.Resolve.hSrcResource = src;
   rtd[0].EndingAccess.Resolve.hDstResource = dst;
   rtd[0].EndingAccess.Resolve.SubresourceCount = 2;
   rtd[0].EndingAccess.Resolve.pSubresourceParameters = subs;
   rtd[0].EndingAccess.Resolve.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   rtd[0].EndingAccess.Resolve.ResolveMode = D3D12DDI_RESOLVE_MODE_AVERAGE;
   rtd[0].EndingAccess.Resolve.PreserveResolveSource = FALSE;

   /* 列表先设谓词（直接写状态，与流输出的用例同一做法）：渲染通道不在条件渲
    * 染的名单里，结束时的解析不开区间。 */
   predicate = d3d12_cmd_list_predicate_rw(list_object());
   CHECK(predicate != NULL);
   predicate->active = true;
   predicate->buffer = &predicate;
   predicate->offset = 0;

   begin_pass(1, rtd, NULL, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);
   CHECK(rpass_state()->active == true);
   CHECK(rpass_state()->resolve_count == 1);
   /* 清单是深拷贝：应用改掉原数组之后不再影响通道。 */
   CHECK(rpass_state()->resolves != NULL);
   CHECK(rpass_state()->resolves[0].subresources != subs);
   CHECK(rpass_state()->resolves[0].params.pSubresourceParameters ==
         rpass_state()->resolves[0].subresources);
   memset(subs, 0x5a, sizeof(subs));

   end_pass();
   CHECK(draw_count("draw:end_rendering") == 1);
   n = draw_count("draw:resolve_image");
   CHECK(n == 2);
   CHECK(cmd_count("cmd:set_predicate") == 0);
   call = draw_call_named("draw:resolve_image", 0);
   CHECK(call != NULL);
   if (call != NULL) {
      const struct d3d12_fake_backend_copy_region *r = &call->resolve_region;

      /* 假后端给所有图像交同一个哨兵句柄，两端只核非空。 */
      CHECK(call->resolve_src_image != NULL);
      CHECK(call->resolve_dst_image != NULL);
      CHECK(r->offset[0] == 0 && r->offset[1] == 0);
      CHECK(r->dst_offset[0] == 0 && r->dst_offset[1] == 0);
      CHECK(r->extent[0] == 64 && r->extent[1] == 64);
      CHECK(r->base_layer == 0 && r->dst_base_layer == 0);
      CHECK(call->resolve_mode == D3D12_DRAW_RESOLVE_MODE_AVERAGE);
   }
   call = draw_call_named("draw:resolve_image", 1);
   CHECK(call != NULL);
   if (call != NULL) {
      const struct d3d12_fake_backend_copy_region *r = &call->resolve_region;

      CHECK(r->offset[0] == 8 && r->offset[1] == 8);
      CHECK(r->dst_offset[0] == 4 && r->dst_offset[1] == 4);
      CHECK(r->extent[0] == 32 && r->extent[1] == 16);
      CHECK(r->base_layer == 1 && r->dst_base_layer == 1);
      CHECK(call->resolve_mode == D3D12_DRAW_RESOLVE_MODE_AVERAGE);
   }

   /* 快照清空、状态复原，谓词不因这次解析被开合。 */
   CHECK(snapshot() != NULL && snapshot()->rt_count == 0);
   CHECK(rpass_state()->active == false);
   CHECK(rpass_state()->resolves == NULL);
   CHECK(cmd_count("cmd:set_predicate") == 0);
   end_recording();
}

/* 只读标志的另一半条件：带 0x8 时描述符必须是只读的 DSV。 */
static void
case_read_only_dsv(void)
{
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rtd[1];
   D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 ds;
   const struct d3d12_fake_backend_draw_call *call;

   prepare();
   begin_recording();
   rtd[0] = make_target(rtv_cpu_at(0),
                        D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_PRESERVE,
                        D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE,
                        NULL);

   /* 可写 DSV + 0x8：写一行原因，深度一面不上光栅（内容保留），DSV 不绑。 */
   ds = make_depth_stencil(
      dsv_cpu_at(0),
      D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0101_PRESERVE_LOCAL_SRV,
      D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_NO_ACCESS, 0.0f, 0);
   sink_reset();
   begin_pass(1, rtd, &ds,
              D3D12DDI_RENDER_PASS_FLAG_0101_BIND_READ_ONLY_DEPTH);
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(sink_contains("has no read-only depth flag"));
   CHECK(sink_contains("the depth face is not bound for raster"));
   call = last_begin();
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call->depth_stencil_view == NULL);
   CHECK(call->depth_attach == false && call->stencil_attach == false);
   CHECK(pass_state()->explicit_depth == false);
   CHECK(pass_state()->explicit_stencil == false);
   end_pass();

   /* 只读 DSV + 0x8：深度一面挂上，加载 LOAD。 */
   ds = make_depth_stencil(
      dsv_cpu_at(1),
      D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0101_PRESERVE_LOCAL_SRV,
      D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_NO_ACCESS, 0.0f, 0);
   sink_reset();
   begin_pass(1, rtd, &ds,
              D3D12DDI_RENDER_PASS_FLAG_0101_BIND_READ_ONLY_DEPTH);
   CHECK(!sink_contains("has no read-only depth flag"));
   call = last_begin();
   CHECK(call != NULL && call->depth_stencil_view == dsv_view_handle);
   CHECK(call->depth_attach == true);
   CHECK(call->stencil_attach == false);
   CHECK(call->depth_read_only == true);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(pass_state()->explicit_depth == true);
   end_pass();
   end_recording();
}

/* 深度模板句柄不可用：不在 DSV 堆里、记录为空。两种情形都按"这一面没有深度模
 * 板"继续开通道（与 pfnOMSetRenderTargets、pfnClearDepthStencilView 对同类句
 * 柄的忽略口径一致），各写一行原因：这一面的 CLEAR 与 RESOLVE 随之丢掉。 */
static void
case_dsv_unusable(void)
{
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rtd[1];
   D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 ds;
   D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS_0053 sub;
   D3D12DDI_HRESOURCE src, dst;
   const struct d3d12_fake_backend_draw_call *call;

   memset(&sub, 0, sizeof(sub));
   memset(&src, 0, sizeof(src));
   src.pDrvPrivate = ms_res_mem;
   memset(&dst, 0, sizeof(dst));
   dst.pDrvPrivate = ss_res_mem;

   prepare();
   begin_recording();
   rtd[0] = make_target(rtv_cpu_at(0),
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_PRESERVE,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE,
                       NULL);

   /* 句柄在 RTV 堆里：写一行原因（句柄与所需的堆类型），通道照开、这一面不
    * 挂、深度一面的解析不发。 */
   ds = make_depth_stencil(
      rtv_cpu_at(0),
      D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_CLEAR,
      D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_NO_ACCESS, 0.5f, 0);
   ds.DepthEndingAccess.Type =
      D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_RESOLVE;
   ds.DepthEndingAccess.Resolve.hSrcResource = src;
   ds.DepthEndingAccess.Resolve.hDstResource = dst;
   ds.DepthEndingAccess.Resolve.SubresourceCount = 1;
   ds.DepthEndingAccess.Resolve.pSubresourceParameters = &sub;
   ds.DepthEndingAccess.Resolve.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   ds.DepthEndingAccess.Resolve.ResolveMode = D3D12DDI_RESOLVE_MODE_AVERAGE;
   sink_reset();
   begin_pass(1, rtd, &ds, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);
   CHECK(sink_contains("pDepthStencil: handle"));
   CHECK(sink_contains("is not in a DSV heap"));
   CHECK(sink_contains("its CLEAR and RESOLVE accesses are dropped"));
   CHECK(draw_count("draw:begin_rendering") == 1);
   call = last_begin();
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call->depth_stencil_view == NULL);
   CHECK(call->depth_attach == false && call->stencil_attach == false);
   CHECK(snapshot() != NULL && snapshot()->has_dsv == false);
   CHECK(rpass_state()->active == true);
   CHECK(pass_state()->explicit_depth == false);
   CHECK(pass_state()->explicit_stencil == false);
   end_pass();
   CHECK(draw_count("draw:end_rendering") == 1);
   CHECK(draw_count("draw:resolve_image") == 0);

   /* 记录为空（DSV 堆上没有写过的槽）：写一行原因（句柄、view、格式、flags），
    * 同样照开通道、这一面不挂、不解析。 */
   sink_reset();
   ds = make_depth_stencil(
      dsv_cpu_at(2),
      D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_CLEAR,
      D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_NO_ACCESS, 0.5f, 0);
   begin_pass(1, rtd, &ds, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);
   CHECK(sink_contains("pDepthStencil: handle"));
   CHECK(sink_contains("the view record is empty"));
   CHECK(sink_contains("view 0, format 0, flags 0x0"));
   CHECK(draw_count("draw:begin_rendering") == 2);
   call = last_begin();
   CHECK(call != NULL && call->depth_stencil_view == NULL);
   CHECK(call->depth_attach == false && call->stencil_attach == false);
   CHECK(snapshot() != NULL && snapshot()->has_dsv == false);
   CHECK(rpass_state()->active == true);
   end_pass();

   /* 同一原因第二次不写：同一份描述再开一次，正文里仍只有一行。 */
   begin_pass(1, rtd, &ds, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);
   CHECK(draw_count("draw:begin_rendering") == 3);
   CHECK(sink_count("the view record is empty") == 1);
   end_pass();
   end_recording();
}

/* 挂起与恢复。 */
static void
case_suspend_resume(void)
{
   static const float clear[4] = { 0.1f, 0.2f, 0.3f, 0.4f };
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rtd[1];
   D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS_0053 sub;
   D3D12DDI_HRESOURCE src, dst;
   const struct d3d12_fake_backend_draw_call *call;

   memset(&sub, 0, sizeof(sub));
   memset(&src, 0, sizeof(src));
   src.pDrvPrivate = ms_res_mem;
   memset(&dst, 0, sizeof(dst));
   dst.pDrvPrivate = ss_res_mem;

   /* 结束访问是 RESOLVE：挂起位是列表 A 与下面那条对照的唯一差别。 */
   rtd[0] = make_target(rtv_cpu_at(0),
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_CLEAR,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_RESOLVE,
                       clear);
   rtd[0].EndingAccess.Resolve.hSrcResource = src;
   rtd[0].EndingAccess.Resolve.hDstResource = dst;
   rtd[0].EndingAccess.Resolve.SubresourceCount = 1;
   rtd[0].EndingAccess.Resolve.pSubresourceParameters = &sub;
   rtd[0].EndingAccess.Resolve.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   rtd[0].EndingAccess.Resolve.ResolveMode = D3D12DDI_RESOLVE_MODE_AVERAGE;
   rtd[0].EndingAccess.Resolve.PreserveResolveSource = FALSE;

   /* 列表 A：带挂起位的通道，结束时不解析。清单在挂起时不收集（规则头的判
    * 定），这里核状态与后端调用。 */
   prepare();
   begin_recording();
   begin_pass(1, rtd, NULL, D3D12DDI_RENDER_PASS_FLAG_0053_SUSPENDING_PASS);
   CHECK(rpass_state()->active == true);
   CHECK(rpass_state()->suspending == true);
   CHECK(rpass_state()->resolve_count == 0);
   end_pass();
   CHECK(draw_count("draw:end_rendering") == 1);
   CHECK(draw_count("draw:resolve_image") == 0);
   CHECK(rpass_state()->active == false);

   /* 对照：同一份描述去掉挂起位，解析一次——上面那条断言因此不因"描述本来就不
    * 是 RESOLVE"而恒真。 */
   begin_pass(1, rtd, NULL, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);
   CHECK(rpass_state()->active == true);
   CHECK(rpass_state()->resolve_count == 1);
   end_pass();
   CHECK(draw_count("draw:resolve_image") == 1);
   end_recording();

   /* 列表 B：带恢复位的通道，开始访问给的是 DISCARD 也全部 LOAD。 */
   prepare();
   begin_recording();
   rtd[0] = make_target(rtv_cpu_at(0),
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_DISCARD,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE,
                       NULL);
   begin_pass(1, rtd, NULL, D3D12DDI_RENDER_PASS_FLAG_0053_RESUMING_PASS);
   call = last_begin();
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(rpass_state()->suspending == false);
   end_pass();
   end_recording();
}

/* 拒绝：没有通道的结束、计算列表、规则头的错误，未知标志位仍然开通道。 */
static void
case_rejects(void)
{
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rtd[9];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rtv;
   unsigned i;

   prepare();
   begin_recording();

   /* 没有显式通道时结束：写一行原因、不进出错态、不调后端。 */
   sink_reset();
   end_pass();
   CHECK(sink_contains("there is no render pass to end"));
   CHECK(draw_count("draw:end_rendering") == 0);
   CHECK(d3d12_cmd_list_state(list_object()) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   /* 开始访问类型 7（表外）：写原因、忽略。 */
   sink_reset();
   rtv = rtv_cpu_at(0);
   rtd[0] = make_target(rtv,
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_CLEAR,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE,
                       NULL);
   rtd[0].BeginningAccess.Type =
      (D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053)7;
   begin_pass(1, rtd, NULL, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);
   CHECK(sink_contains("beginning access type out of range"));
   CHECK(sink_contains("BeginningAccess.Type"));
   CHECK(draw_count("draw:begin_rendering") == 0);
   CHECK(rpass_state()->active == false);

   /* 结束访问类型 7：同样拒绝。 */
   sink_reset();
   rtd[0] = make_target(rtv,
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_PRESERVE,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE,
                       NULL);
   rtd[0].EndingAccess.Type =
      (D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053)7;
   begin_pass(1, rtd, NULL, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);
   CHECK(sink_contains("ending access type out of range"));
   CHECK(draw_count("draw:begin_rendering") == 0);

   /* 渲染目标个数 9：拒绝，写字段与取值。 */
   sink_reset();
   for (i = 0; i < 9; i++)
      rtd[i] = make_target(rtv,
                          D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_PRESERVE,
                          D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE,
                          NULL);
   begin_pass(9, rtd, NULL, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);
   CHECK(sink_contains("render target count exceeds 8"));
   CHECK(sink_contains("NumRenderTargets"));
   CHECK(draw_count("draw:begin_rendering") == 0);

   /* RESOLVE 而子资源个数 0：拒绝。 */
   sink_reset();
   rtd[0] = make_target(rtv,
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_PRESERVE,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_RESOLVE,
                       NULL);
   rtd[0].EndingAccess.Resolve.SubresourceCount = 0;
   rtd[0].EndingAccess.Resolve.pSubresourceParameters = NULL;
   begin_pass(1, rtd, NULL, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);
   CHECK(sink_contains("resolve subresources missing"));
   CHECK(sink_contains("EndingAccess.Resolve.SubresourceCount"));
   CHECK(draw_count("draw:begin_rendering") == 0);

   /* 未知标志位 0x20：仍然开通道，写一行原因。 */
   sink_reset();
   rtd[0] = make_target(rtv,
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_PRESERVE,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE,
                       NULL);
   begin_pass(1, rtd, NULL, (D3D12DDIARG_RENDER_PASS_FLAGS_0053)0x20);
   CHECK(sink_contains("outside the five known ones"));
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(rpass_state()->active == true);
   CHECK(rpass_state()->flags == 0x20);
   end_pass();
   CHECK(draw_count("draw:end_rendering") == 1);
   CHECK(d3d12_cmd_list_state(list_object()) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   end_recording();

   /* 计算列表：写一行原因、忽略。 */
   prepare();
   begin_recording_flags(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE);
   sink_reset();
   rtd[0] = make_target(rtv_cpu_at(0),
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_PRESERVE,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE,
                       NULL);
   begin_pass(1, rtd, NULL, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);
   CHECK(sink_contains("is not a graphics command list"));
   CHECK(draw_count("draw:begin_rendering") == 0);
   CHECK(rpass_state()->active == false);
   sink_reset();
   end_pass();
   CHECK(sink_contains("there is no render pass to end"));
   end_recording();
}

/* 后端开失败：列表进入出错态、报一次、显式状态不激活。 */
static void
case_begin_failure(void)
{
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rtd[1];
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   int errors_at;

   prepare();
   begin_recording();
   rtd[0] = make_target(rtv_cpu_at(0),
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_PRESERVE,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_PRESERVE,
                       NULL);

   errors_at = d3d12_fake_rt_cmdlist_count(&rt);
   d3d12_fake_backend_fail_cmd_begin_rendering(E_FAIL);
   begin_pass(1, rtd, NULL, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);
   CHECK(d3d12_cmd_list_state(list_object()) == D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == errors_at + 1);
   cb = d3d12_fake_rt_cmdlist(&rt, errors_at);
   CHECK(cb != NULL && cb->hr == (HRESULT)E_FAIL);
   CHECK(sink_contains("backend cmd_begin_rendering returned HRESULT 0x80004005"));
   CHECK(pass_state()->open == false);
   CHECK(pass_state()->explicit_open == false);
   CHECK(rpass_state()->active == false);

   d3d12_fake_backend_fail_cmd_begin_rendering(S_OK);
   end_recording();
}

/* 复位清显式状态与清单；销毁之后全部释放。 */
static void
case_reset_and_destroy(void)
{
   static const float clear[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rtd[1];
   D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS_0053 sub;
   D3D12DDI_HRESOURCE src, dst;

   prepare();
   begin_recording();
   memset(&sub, 0, sizeof(sub));
   memset(&src, 0, sizeof(src));
   src.pDrvPrivate = ms_res_mem;
   memset(&dst, 0, sizeof(dst));
   dst.pDrvPrivate = ss_res_mem;
   rtd[0] = make_target(rtv_cpu_at(2),
                       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_CLEAR,
                       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_RESOLVE,
                       clear);
   rtd[0].EndingAccess.Resolve.hSrcResource = src;
   rtd[0].EndingAccess.Resolve.hDstResource = dst;
   rtd[0].EndingAccess.Resolve.SubresourceCount = 1;
   rtd[0].EndingAccess.Resolve.pSubresourceParameters = &sub;
   rtd[0].EndingAccess.Resolve.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   rtd[0].EndingAccess.Resolve.ResolveMode = D3D12DDI_RESOLVE_MODE_AVERAGE;
   begin_pass(1, rtd, NULL, D3D12DDI_RENDER_PASS_FLAG_0053_NONE);
   CHECK(rpass_state()->active == true);
   CHECK(rpass_state()->resolves != NULL);

   /* 关闭（没有 EndRenderPass）：按现有通道关闭的结束处理，不解析。 */
   close_list();
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 1);
   CHECK(draw_count("draw:resolve_image") == 0);
   CHECK(d3d12_cmd_list_state(list_object()) == D3D12_CMD_LIST_STATE_CLOSED);

   /* 复位清显式状态与清单。 */
   reset_list();
   CHECK(d3d12_cmd_list_state(list_object()) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(rpass_state()->active == false);
   CHECK(rpass_state()->resolves == NULL);
   CHECK(rpass_state()->resolve_count == 0);
   CHECK(pass_state()->explicit_open == false);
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

   CHECK(create_target_texture(
            color_heap_mem, color_res_mem,
            target_texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 2, 4, 1,
                                D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)) ==
         S_OK);
   CHECK(create_target_texture(
            two_layer_heap_mem, two_layer_res_mem,
            target_texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1, 1,
                                D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)) ==
         S_OK);
   CHECK(create_target_texture(
            ms_heap_mem, ms_res_mem,
            target_texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 2, 1, 4,
                                D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)) ==
         S_OK);
   CHECK(create_target_texture(
            ss_heap_mem, ss_res_mem,
            target_texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 2, 1, 1,
                                D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)) ==
         S_OK);
   CHECK(create_target_texture(
            ds_heap_mem, ds_res_mem,
            target_texture_desc(DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1, 1,
                                1,
                                D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) ==
         S_OK);
   CHECK(create_target_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, RTV_HEAP_COUNT,
                            &rtv_mem) == S_OK);
   CHECK(create_target_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV, DSV_HEAP_COUNT,
                            &dsv_mem) == S_OK);

   /* 用例共用的视图：mip 0 的一层与两层视图、4 采样两层的视图、mip 1 的视
    * 图；D24S8 的一层 DSV。 */
   prepare();
   write_rtv_at(0, color_res_mem, 0, 0, 1);
   rtv_view_handle = last_created_view();
   write_rtv_at(1, color_res_mem, 0, 0, 2);
   write_rtv_at(2, ms_res_mem, 0, 0, 2);
   write_rtv_at(3, two_layer_res_mem, 0, 0, 1);
   write_dsv_at(0, ds_res_mem, DXGI_FORMAT_D24_UNORM_S8_UINT, 0);
   write_dsv_at(1, ds_res_mem, DXGI_FORMAT_D24_UNORM_S8_UINT, 1);
   dsv_view_handle = last_created_view();

   case_accessors();
   case_clear_preserve();
   case_reopen_after_barrier();
   case_depth_only();
   case_resolve();
   case_read_only_dsv();
   case_dsv_unusable();
   case_suspend_resume();
   case_rejects();
   case_begin_failure();
   case_reset_and_destroy();

   destroy_target_heap(dsv_mem);
   destroy_target_heap(rtv_mem);
   destroy_target_texture(ds_heap_mem, ds_res_mem);
   destroy_target_texture(ss_heap_mem, ss_res_mem);
   destroy_target_texture(ms_heap_mem, ms_res_mem);
   destroy_target_texture(two_layer_heap_mem, two_layer_res_mem);
   destroy_target_texture(color_heap_mem, color_res_mem);

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0, shaders=0, pipeline states=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_cmd_rpass_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
