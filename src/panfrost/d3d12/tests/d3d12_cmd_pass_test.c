/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 渲染通道推断的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 设备、RTV 与 DSV 堆、渲染目标与深度模板纹理、视图、时间戳查询堆、池、录制
 * 器与命令列表都用假后端与假运行时建出；绑定经 pfnOMSetRenderTargets 存进命
 * 令列表（与运行时同一条路），开通道请求经 d3d12_cmd_list_pass_rw 取状态后调
 * d3d12_cmd_pass_open_for_binding，结束经 d3d12_cmd_pass_end、两个公共解析
 * （d3d12_cmd_list_recording_target、d3d12_cmd_list_dispatch_target）、真表项
 * pfnEndQuery 与真表项 pfnCloseCommandList（模块文档
 * rk3588gpu-win/docs/d3d12/render-targets/pass-inference/testing.md）。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 访问器：d3d12_cmd_list_pass_rw 在空指针与没有建出的对象上回空；建出
 *      后通道未开（open 假、快照为空）。
 *   2. 开通道请求连续两次只开一次：绑定一个颜色槽，开两次，假后端只收到一次
 *      draw:begin_rendering；渲染参数逐字段核对（视图、加载 LOAD、区域取该
 *      mip 尺寸、层数取附件层数）。
 *   3. 同一绑定再设不结束：同样的 OMSetRenderTargets 再设一次，开通道请求返回
 *      真，后端没有新的开与结束。
 *   4. 换绑定后下一次开先关后开：换槽（记录不同），开通道请求后后端按次序收
 *      到 draw:end_rendering、draw:begin_rendering。
 *   5. 渲染区域取最小尺寸、层数取附件层数的最小值：三个槽分别绑 mip 0、1、2
 *      的视图，区域 16×16、层数 1；两层的视图单独绑时层数 2，与一层的视图同
 *      绑时层数取 1。
 *   6. 深度模板按 DSV 格式的平面挂：D24_UNORM_S8_UINT 两面都挂、只读标志进
 *      两面；D32_FLOAT 只挂深度一面；解除后两面都不挂。
 *   7. 没有附件取上限：没有绑定过（快照为空）与解除全部绑定（个数为 0）两路
 *      开通道，颜色个数 0、两面不挂、区域 16384×16384、层数 256（设备的帧
 *      缓冲上限）。
 *   8. 拷贝、屏障、派发、立即写入、时间戳、关闭各结束一次：开通道后逐一经
 *      两个公共解析（入口名 pfnCopyBufferRegion、pfnResourceBarrier、
 *      pfnDispatch、pfnWriteBufferImmediate、pfnEndQuery）回真，每次恰好多一
 *      条 draw:end_rendering、通道记为已关；pfnEndQuery 与关闭经真表项再核
 *      一遍（后端收到 cmd:write_timestamp、cmd:barrier，关闭后命令缓冲结束、
 *      列表已关闭）。
 *   9. 复位把通道视为已关：d3d12_cmd_pass_reset 把开着的状态收掉、快照清内
 *      容不释放（指针保留）；关闭后复位再开通道请求收到新的开始。
 *  10. 后端开失败进出错态：注入一次 draw:begin_rendering 失败，开通道请求返回
 *      假、列表进入出错态、pfnSetCommandListErrorCb 报一次该 HRESULT、通道保
 *      持已关；出错态的关闭不再报、不录屏障、命令缓冲仍结束，进入已关闭态且
 *      closed 保持假。
 *  11. 销毁释放快照：d3d12_cmd_pass_cleanup 清状态；设备拆除后的未释放计数
 *      归零。
 *  12. 待清：两条纯判定（同一视图、子资源重叠，含空指针与空记录）；推迟不开
 *      通道；同一视图合并（颜色换新值、深度模板按面并）；不重叠再记一项；重
 *      叠先兑现（开只含该视图、LOAD_OP_CLEAR 的小通道随即结束，参数与两种清
 *      除开小通道的逐字段相同）；兑现全部；表满全部兑现再记新的；开着的通道
 *      与推迟的清除重叠先结束、不重叠不动；兑现失败进出错态、表清空；复位只
 *      清个数不释放；没有待清时不调后端。
 *  13. 待清并入下一个渲染通道与兑现的时机：同一视图且覆盖整个渲染区域与全部
 *      层的并入成 LOAD_OP_CLEAR 的开通道（颜色槽与深度模板两面）；尺寸不合与
 *      只读面的重叠项先兑现成小通道；不重叠的留在表里；公共解析在结束通道之
 *      后兑现全部待清；关闭在全屏障之前兑现；并入之后开通道失败表已清、出错
 *      态的关闭不再录屏障。
 *  14. 立即执行的清除与挂起的延迟清除的次序：带矩形的清除经真表项
 *      pfnClearRenderTargetView、pfnClearDepthStencilView 录制；与挂起项子资源
 *      重叠且面有交集时先兑现挂起项再清矩形（开发板实测的 draw_clear 次序），
 *      不同资源、不同 mip、深度对模板时挂起项留在表里；挂起后开渲染通道照旧
 *      并入；先兑现失败时列表进出错态、矩形清除不再录。
 *  15. 遮挡查询跨两个渲染通道：开通道时开始一段、通道将关时结束这一段，再开
 *      通道时另取一个槽成为新的一段，EndQuery 结束第二段；关闭时两段合成一次
 *      复制、上传一张一项的表（目的下标 0、首个结果 0、个数 2）、派发一次，
 *      表的两侧各一次屏障；推常量的字段数为 1（捕捉推常量字节核对）。
 *  16. 流输出统计查询跨两个渲染通道：段与通道的次序同上，槽取自变换反馈那一组
 *      查询池，流号为 1；关闭时两段合成一次步长 16 的复制、一张一项的表、
 *      派发一次，推常量的字段数为 2。
 *  17. 强制采样数（d3d12_cmd_pass_open_for_draw）：同一组渲染目标上依次绘制
 *      0、0、4、4、0，通道开始一次、因取值变化结束并重开两次（加载方式 LOAD、
 *      附件同一组），假后端收到的取值是 4 与 0（0 与命令缓冲里已有的取值相同，
 *      不重复下发）；通道刚开、还没有绘制时 0 → 4 不切分、只改取值，之后
 *      4 → 0 才切分；显式渲染通道里 0 → 4 不切分、不交取值并写一次原因；取值
 *      全为 0 的命令列表与无附件的通道只开一次，一次也不下发。
 *  18. 通道结束之后的附件写入屏障：纯判定（空指针与无附件不录、只有颜色、只
 *      有深度模板、两者都有、空槽之后的颜色槽）；开发板实测的次序（D3D9On12
 *      的深度偏移相：ClearDepthStencilView 带一个覆盖整幅的矩形，开 LOAD 的小
 *      通道清后结束，紧接着按同一深度模板视图开绘制的通道，两者之间应用没有
 *      屏障）：小通道结束后立刻多一条 cmd:barrier（早、晚片元测试的深度模板写
 *      → 深度模板读写），排在下一个 draw:begin_rendering 之前；绘制通道结束后
 *      再一条（颜色与深度模板两组）；无附件通道结束不录；注入 cmd_barrier 失败
 *      时 d3d12_cmd_pass_end 回假、通道已关、列表进出错态并写出掩码。
 *  19. 绘制一侧无附件通道的层数（d3d12_cmd_pass_draw_layer_count）：开发板实测
 *      的无附件通道（颜色槽 0、深度模板 0、单采样、视图掩码 0）配不写层号的管
 *      线开 1 层、区域仍是 16384×16384；换成写层号的管线先结束再开 256 层，换回
 *      再开 1 层；不带管线的开通道请求不动开着的通道；有附件时层数取附件层数、
 *      不随管线变。
 *  20. 显式渲染通道的层数（与第 19 项同一判定）：开发板实测的无附件形状下
 *      BeginRenderPass 开 1 层；不写层号的绘制不重开，写层号的绘制结束再开 256
 *      层（显式标志仍为真、强制采样数不变、写一行旧层数与新层数），换回再重开
 *      为 1 层；有一个 6 层颜色附件时写层号与否都不重开、层数 6。
 */
// 文档：D12-RT-PASS

#include "d3d12_adapter.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_rt.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_queue.h"
#include "d3d12_rpass_rules.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_cmd_rt_test.c 同一写
 * 法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12cmdpasstest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* ---- 设备、适配器与表 ------------------------------------------------------ */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDIARG_OPENADAPTER open_args;

/* 运行时给的私有内存：三张纹理的堆与资源、两个描述符堆、查询堆、池、录制器
 * 与列表。列表内嵌根参数的三份状态、绑定快照与通道状态，给足。 */
static uint64_t rt_heap_mem[128];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t rt_res_mem[96];
static uint64_t ds_heap_mem[128];
static uint64_t ds_res_mem[96];
static uint64_t d32_heap_mem[128];
static uint64_t d32_res_mem[96];
static uint64_t rt2_heap_mem[128];
static uint64_t rt2_res_mem[96];
static unsigned char *rtv_mem;
static unsigned char *dsv_mem;
static uint64_t query_heap_mem[64];
static uint64_t occ_query_heap_mem[64];
static uint64_t so_query_heap_mem[64];
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[320];

#define RTV_HEAP_COUNT 16u
#define DSV_HEAP_COUNT 8u
#define TEST_RT_RESOURCE 0x40000741u

/* 建视图时假后端交回的哨兵句柄（所有视图同一个哨兵），在清记录之前取下。 */
static void *rtv_view_handle;
static void *dsv_view_handle;

/* 流输出计数缓冲的哨兵句柄：用例把它填进列表的流输出状态，核对结束交回的句柄
 * 与偏移。 */
static char so_counter_object;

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
   d3d12_ddi_area_queries(&table_list);
}

/* ---- 纹理、堆与视图 -------------------------------------------------------- */

static D3D12DDIARG_CREATEHEAP_0001
board_heap_desc(D3D12DDI_HEAP_FLAGS flags)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = 65536ull;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc.Flags = flags;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;
   return desc;
}

/* 颜色与深度纹理 64×64、mip 4 级、2 层（该 mip 的宽高随 mip 减半，渲染区域
 * 的最小值从这些视图来）。 */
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

static HRESULT
create_target_texture(uint64_t *heap_mem, uint64_t *res_mem,
                      D3D12DDIARG_CREATERESOURCE_0109 desc)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      board_heap_desc(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES);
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
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &desc, NULL, session,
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

/* 最近一条建视图记录交回的哨兵句柄（记录被清之后不再可用）。 */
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

/* RTV 堆上第 index 条的颜色视图：资源、mip、层起点与层个数由用例给。 */
static void
write_rtv_res_at(uint32_t index, void *resource, uint32_t mip,
                 uint32_t first_layer, uint32_t layer_count)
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

/* RTV 堆上第 index 条的颜色视图，资源是共用的颜色纹理 rt_res_mem。 */
static void
write_rtv_at(uint32_t index, uint32_t mip, uint32_t first_layer,
             uint32_t layer_count)
{
   write_rtv_res_at(index, rt_res_mem, mip, first_layer, layer_count);
}

/* DSV 堆上第 index 条的深度模板视图：资源与格式由用例给；readonly 为真带两
 * 个只读标志。 */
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

/* 时间戳查询堆（TIMESTAMP，64 个查询，探针的开发板测试量级）。 */
static HRESULT
create_query_heap(void)
{
   D3D12DDIARG_CREATE_QUERY_HEAP_0001 args;
   D3D12DDI_HQUERYHEAP hHeap;

   memset(query_heap_mem, 0, sizeof(query_heap_mem));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP;
   args.Count = 64;
   args.NodeMask = 0;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = query_heap_mem;
   return core_table.pfnCreateQueryHeap(make_device(), &args, hHeap);
}

static void
destroy_query_heap(void)
{
   D3D12DDI_HQUERYHEAP hHeap;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = query_heap_mem;
   core_table.pfnDestroyQueryHeap(make_device(), hHeap);
}

/* 遮挡查询堆（OCCLUSION，4 个查询）：遮挡查询跨通道的用例用。建堆时驱动把背后
 * 的缓冲映射进来清零，假后端只在可写映射打开时交回真实内存。 */
static HRESULT
create_occlusion_query_heap(void)
{
   D3D12DDIARG_CREATE_QUERY_HEAP_0001 args;
   D3D12DDI_HQUERYHEAP hHeap;

   memset(occ_query_heap_mem, 0, sizeof(occ_query_heap_mem));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION;
   args.Count = 4;
   args.NodeMask = 0;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = occ_query_heap_mem;
   return core_table.pfnCreateQueryHeap(make_device(), &args, hHeap);
}

static void
destroy_occlusion_query_heap(void)
{
   D3D12DDI_HQUERYHEAP hHeap;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = occ_query_heap_mem;
   core_table.pfnDestroyQueryHeap(make_device(), hHeap);
}

/* 流输出统计堆（SO_STATISTICS，4 个查询）：流输出统计跨通道的用例用。建堆时同样
 * 映射背后的缓冲并清零。 */
static HRESULT
create_so_query_heap(void)
{
   D3D12DDIARG_CREATE_QUERY_HEAP_0001 args;
   D3D12DDI_HQUERYHEAP hHeap;

   memset(so_query_heap_mem, 0, sizeof(so_query_heap_mem));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS;
   args.Count = 4;
   args.NodeMask = 0;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = so_query_heap_mem;
   return core_table.pfnCreateQueryHeap(make_device(), &args, hHeap);
}

static void
destroy_so_query_heap(void)
{
   D3D12DDI_HQUERYHEAP hHeap;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = so_query_heap_mem;
   core_table.pfnDestroyQueryHeap(make_device(), hHeap);
}

/* 捕获推常量字节的后端表：其余各项照假后端，只把 cmd_push_root 换成本函数
 * （d3d12_internal_shader_test.c 的同一做法）。假后端的绑定记录只存阶段与双字
 * 数，不存推常量的字节；本文件的用例要核对汇集派发按堆取的字段数。捕获期间
 * 设备的后端表换成这一张，结束后换回。 */
static struct d3d12_device_backend capture_backend;
static struct d3d12_cmd_backend capture_cmd;
static HRESULT (*capture_push_orig)(struct d3d12_device *, void *, uint32_t,
                                    const uint32_t *, uint32_t);
static const struct d3d12_device_backend *capture_backend_saved;
static uint32_t capture_push_dwords[16];
static uint32_t capture_push_count;

static HRESULT
capture_cmd_push_root(struct d3d12_device *dev, void *cmdbuf, uint32_t stages,
                      const uint32_t *push, uint32_t dwords)
{
   capture_push_count = dwords <= 16u ? dwords : 16u;
   if (push != NULL && capture_push_count != 0u)
      memcpy(capture_push_dwords, push, capture_push_count * sizeof(uint32_t));
   return capture_push_orig(dev, cmdbuf, stages, push, dwords);
}

static void
capture_start(void)
{
   capture_backend_saved = dev_mem.backend;
   if (capture_backend_saved == NULL)
      return;
   capture_backend = *capture_backend_saved;
   capture_push_orig = capture_backend.cmd->cmd_push_root;
   capture_cmd = *capture_backend.cmd;
   capture_cmd.cmd_push_root = capture_cmd_push_root;
   capture_backend.cmd = &capture_cmd;
   dev_mem.backend = &capture_backend;
   capture_push_count = 0u;
}

static void
capture_stop(void)
{
   if (capture_backend_saved != NULL)
      dev_mem.backend = capture_backend_saved;
   capture_backend_saved = NULL;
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
   return core_table.pfnCreateCommandRecorder(make_device(), &args,
                                              hRecorder);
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

/* ---- 通道状态的调用辅助与假后端的记录核对 ---------------------------------- */

static void
om_set(UINT count, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *rts,
       BOOL single_range, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *dsv)
{
   cl_table.pfnOMSetRenderTargets(list_handle(), count, rts, single_range,
                                  dsv);
}

static struct d3d12_cmd_pass *
pass_state(void)
{
   return d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem);
}

static const struct d3d12_cmd_rt_targets *
snapshot(void)
{
   return d3d12_cmd_list_rt_targets((const struct d3d12_cmd_list *)list_mem);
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

/* 假后端绘制记录里某一项的条数（draw:begin_rendering、draw:end_rendering）。 */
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

/* 假后端绘制记录第 i 项的名字；越界返回 NULL。 */
static const char *
draw_name(int i)
{
   const struct d3d12_fake_backend_draw_call *call =
      d3d12_fake_backend_draw_call(i);

   return call != NULL ? call->name : NULL;
}

/* 假后端命令记录里某一项的条数（cmd:barrier、cmd:write_timestamp、
 * cmd:cmdbuf_end）。 */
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

/* 假后端命令记录里第 nth（从 0 起）项某一项的记录；没有时返回 NULL。 */
static const struct d3d12_fake_backend_cmd_call *
cmd_call_named(const char *name, int nth)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;

   for (i = 0; i < n; i++) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, name) == 0) {
         if (nth == 0)
            return call;
         nth--;
      }
   }
   return NULL;
}

/* 通道结束后附件写入屏障的掩码（d3d12_cmd_pass.h 的
 * d3d12_cmd_pass_end_sync_masks，位与 Vulkan 相同）。 */
#define END_SYNC_COLOR_STAGES 0x00000400ull
#define END_SYNC_COLOR_SRC_ACCESS 0x00000100ull
#define END_SYNC_COLOR_DST_ACCESS 0x00000180ull
#define END_SYNC_DS_STAGES 0x00000300ull
#define END_SYNC_DS_SRC_ACCESS 0x00000400ull
#define END_SYNC_DS_DST_ACCESS 0x00000600ull

/* 一条 cmd:barrier 记录的四个掩码是否等于给定值。 */
static int
barrier_is(const struct d3d12_fake_backend_cmd_call *call, uint64_t stages,
           uint64_t src_access, uint64_t dst_access)
{
   return call != NULL && call->src_stages == stages &&
          call->dst_stages == stages && call->src_access == src_access &&
          call->dst_access == dst_access;
}

/* 开通道请求：按当前的绑定快照调 d3d12_cmd_pass_open_for_binding，返回它的
 * 回值。 */
static int
pass_open(void)
{
   return d3d12_cmd_pass_open_for_binding(pass_state(), list_handle(),
                                          &dev_mem, acquired_cmdbuf(),
                                          snapshot());
}

/* 带视图掩码的开通道请求（视图实例化的绘制一侧交有效层掩码）。 */
static int
pass_open_mask(uint32_t view_mask)
{
   return d3d12_cmd_pass_open_for_binding_mask(pass_state(), list_handle(),
                                               &dev_mem, acquired_cmdbuf(),
                                               snapshot(), view_mask);
}

/* 绘制前的开通道请求（d3d12_cmd_pass_open_for_draw）：带管线状态的强制采样数与
 * 管线是否写层号（或带视图实例化）。 */
static int
pass_open_draw(unsigned forced, bool layered)
{
   return d3d12_cmd_pass_open_for_draw(pass_state(), list_handle(), &dev_mem,
                                       acquired_cmdbuf(), snapshot(), 0, forced,
                                       layered);
}

/* 不写层号的管线的绘制前开通道请求。 */
static int
pass_open_forced(unsigned forced)
{
   return pass_open_draw(forced, false);
}

/* 一次绘制：绘制一侧先按当前绑定请求开通道（它调"通道已开"钩子，分段查询的段在
 * 这里开），再经后端表录一次 cmd_draw。 */
static void
draw_once(void)
{
   CHECK(pass_open() == true);
   CHECK(dev_mem.backend != NULL &&
         dev_mem.backend->cmd->cmd_draw(&dev_mem, acquired_cmdbuf(), 3, 1, 0, 0) ==
            S_OK);
}

/* 假后端命令记录里强制采样数一项的取值，按调用次序填进 out（最多 n 项），返返回
 * 填的项数。 */
static int
forced_calls(uint32_t *out, int n)
{
   int total = d3d12_fake_backend_cmd_call_count();
   int count = 0;
   int i;

   for (i = 0; i < total; i++) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call == NULL || strcmp(call->name, "cmd:set_forced_sample_count") != 0)
         continue;
      if (count < n)
         out[count] = call->forced_sample_count;
      count++;
   }
   return count;
}

/* 日志里子串出现几次。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int count = 0;

   while ((p = strstr(p, sub)) != NULL) {
      count++;
      p += strlen(sub);
   }
   return count;
}

/* ---- 用例 ------------------------------------------------------------------ */

/* 访问器与初始状态。 */
static void
case_accessors(void)
{
   struct d3d12_cmd_pass *pass;

   prepare();
   CHECK(d3d12_cmd_list_pass_rw(NULL) == NULL);
   d3d12_cmd_pass_reset(NULL);
   d3d12_cmd_pass_cleanup(NULL);

   begin_recording();
   pass = pass_state();
   CHECK(pass != NULL);
   CHECK(pass->open == false);
   CHECK(pass->binding == NULL);
   CHECK(d3d12_cmd_list_pass_rw(NULL) == NULL);
   end_recording();

   /* 销毁拆掉对象（魔数清掉）：访问器据此回空。 */
   CHECK(d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem) == NULL);
}

/* 开通道请求连续两次只开一次，渲染参数逐字段核对。 */
static void
case_open_twice(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   const struct d3d12_fake_backend_draw_call *call;

   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(snapshot() != NULL && snapshot()->rt_count == 1);

   CHECK(draw_count("draw:begin_rendering") == 0);
   CHECK(pass_open());
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 0);
   CHECK(pass_state()->open == true);
   CHECK(pass_state()->binding != NULL);
   CHECK(pass_open());
   /* 连续两次请求：绑定相同，只开一次。 */
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 0);

   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->cmdbuf == acquired_cmdbuf());
   CHECK(call->color_count == 1);
   CHECK(call->color_views[0] == rtv_view_handle);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(call->depth_stencil_view == NULL);
   CHECK(call->depth_attach == false);
   CHECK(call->stencil_attach == false);
   CHECK(call->area_x == 0 && call->area_y == 0);
   CHECK(call->area_width == 64 && call->area_height == 64);
   CHECK(call->layers == 1);

   /* 结束：后端收到一次结束、通道记为已关。 */
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));
   CHECK(draw_count("draw:end_rendering") == 1);
   CHECK(pass_state()->open == false);
   end_recording();
}

/* 同一绑定再设不结束。 */
static void
case_same_binding(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];

   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open());
   CHECK(draw_count("draw:begin_rendering") == 1);

   /* 同样的绑定再设一次：快照整份重写、记录逐字节相同，开通道请求不动。 */
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open());
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 0);
   CHECK(pass_state()->open == true);
   end_recording();
}

/* 视图掩码不同的开通道请求：同一绑定、掩码不同按绑定不同处理（结束一次、再开
 * 一次）；掩码相同不动；不带掩码的入口相当于掩码 0；复位清 0。 */
static void
case_view_mask(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   const struct d3d12_fake_backend_draw_call *call;
   int base;

   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open_mask(0x3));
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(pass_state()->open == true);
   CHECK(pass_state()->view_mask == 0x3u);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && call->view_mask == 0x3u);

   /* 掩码相同：不动。 */
   CHECK(pass_open_mask(0x3));
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 0);

   /* 掩码 0x3 → 0x1：先结束再开，开出来的是 0x1。 */
   base = d3d12_fake_backend_draw_call_count();
   CHECK(pass_open_mask(0x1));
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);
   CHECK(strcmp(draw_name(base), "draw:end_rendering") == 0);
   CHECK(strcmp(draw_name(base + 1), "draw:begin_rendering") == 0);
   call = d3d12_fake_backend_draw_call(base + 1);
   CHECK(call != NULL && call->view_mask == 0x1u);
   CHECK(call != NULL && call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(pass_state()->view_mask == 0x1u);

   /* 不带掩码的入口相当于 0：0x1 → 0 也重开。 */
   base = d3d12_fake_backend_draw_call_count();
   CHECK(pass_open());
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);
   CHECK(pass_state()->view_mask == 0);

   /* 复位清掩码（新命令缓冲里是单视图）。 */
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));
   end_recording();
}

/* 换绑定后下一次开先关后开。 */
static void
case_changed_binding(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   int base;

   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open());
   base = d3d12_fake_backend_draw_call_count();
   CHECK(draw_count("draw:end_rendering") == 0);

   /* 换槽（mip 1 的视图，记录不同）：下一次开先结束再开。 */
   rts[0] = rtv_cpu_at(1);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open());
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);
   CHECK(strcmp(draw_name(base), "draw:end_rendering") == 0);
   CHECK(strcmp(draw_name(base + 1), "draw:begin_rendering") == 0);
   CHECK(pass_state()->open == true);
   /* 新快照记下换过的绑定：再开一次不动。 */
   CHECK(pass_open());
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);
   end_recording();
}

/* 强制采样数：同一组渲染目标上依次绘制取值 0、0、4、4、0。通道开始一次，因取值
 * 变化结束并重开两次（重开的加载方式 LOAD、附件同一组），假后端收到的取值序列是
 * 0、4、0（相同值不重复下发）。 */
static void
case_forced_split_sequence(void)
{
   static const unsigned seq[] = { 0, 0, 4, 4, 0 };
   const int handed_max = 8;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   uint32_t handed[8];
   const struct d3d12_fake_backend_draw_call *call;
   unsigned i;
   int n;

   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   for (i = 0; i < (unsigned)(sizeof(seq) / sizeof(seq[0])); i++)
      CHECK(pass_open_forced(seq[i]));

   /* 通道开始 3 次（首次一次、因取值变化重开两次），结束 2 次。 */
   CHECK(draw_count("draw:begin_rendering") == 3);
   CHECK(draw_count("draw:end_rendering") == 2);
   CHECK(draw_name(0) != NULL &&
         strcmp(draw_name(0), "draw:begin_rendering") == 0);
   CHECK(draw_name(1) != NULL &&
         strcmp(draw_name(1), "draw:end_rendering") == 0);
   CHECK(draw_name(2) != NULL &&
         strcmp(draw_name(2), "draw:begin_rendering") == 0);
   CHECK(draw_name(3) != NULL &&
         strcmp(draw_name(3), "draw:end_rendering") == 0);
   CHECK(draw_name(4) != NULL &&
         strcmp(draw_name(4), "draw:begin_rendering") == 0);
   /* 重开的两次都以加载方式（LOAD）开同一组附件。 */
   for (n = 2; n <= 4; n += 2) {
      call = d3d12_fake_backend_draw_call(n);
      CHECK(call != NULL && call->color_count == 1);
      CHECK(call != NULL && call->color_views[0] == rtv_view_handle);
      CHECK(call != NULL && call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   }
   /* 下发的取值 4、0：第一条绘制的 0 与命令缓冲里已有的取值相同（不强制），不
    * 重复下发；两次切分各下发一次新值。 */
   n = forced_calls(handed, handed_max);
   CHECK(n == 2);
   CHECK(handed[0] == 4 && handed[1] == 0);
   CHECK(pass_state()->forced == 0);
   CHECK(pass_state()->open == true);

   /* 通道结束时取值已经是 0：不再下发。 */
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));
   CHECK(draw_count("draw:end_rendering") == 3);
   CHECK(forced_calls(handed, handed_max) == 2);
   end_recording();
}

/* 通道刚开、还没有绘制时取值从 0 改 4：不切分，只把取值改掉；之后取值不同才
 * 结束并重开。 */
static void
case_forced_adopt_before_draw(void)
{
   const int handed_max = 8;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   uint32_t handed[8];
   const struct d3d12_fake_backend_draw_call *call;
   int base, n;

   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);

   /* 通道由不带取值的入口开（清除与兑现待清走的入口）：取值仍是命令缓冲里的
    * 0，通道里还没有绘制。 */
   CHECK(pass_open());
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(pass_state()->forced == 0);
   CHECK(pass_state()->drawn == false);
   /* 通道里还没有绘制：改成 4，不切分。 */
   CHECK(pass_open_forced(4));
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 0);
   CHECK(pass_state()->forced == 4);
   CHECK(pass_state()->drawn == true);
   CHECK(d3d12_fake_backend_last_forced_sample_count() == 4);

   /* 之后取值不同（4 → 0）：结束一次，以加载方式重开。 */
   base = d3d12_fake_backend_draw_call_count();
   CHECK(pass_open_forced(0));
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);
   CHECK(draw_name(base) != NULL &&
         strcmp(draw_name(base), "draw:end_rendering") == 0);
   CHECK(draw_name(base + 1) != NULL &&
         strcmp(draw_name(base + 1), "draw:begin_rendering") == 0);
   call = d3d12_fake_backend_draw_call(base + 1);
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call != NULL && call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(pass_state()->forced == 0);
   n = forced_calls(handed, handed_max);
   CHECK(n == 2);
   CHECK(handed[0] == 4 && handed[1] == 0);
   end_recording();
}

/* 显式渲染通道里取值变化：不切分、不交取值，沿用通道开始时的取值；原因行写一次
 * （同一个旧值与新值对不再写）。 */
static void
case_forced_explicit_no_split(void)
{
   struct d3d12_rpass_plan plan;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];

   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   memset(&plan, 0, sizeof(plan));
   CHECK(d3d12_cmd_pass_open_explicit(pass_state(), list_handle(), &dev_mem,
                                      acquired_cmdbuf(), snapshot(), &plan));
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(pass_state()->explicit_open == true);

   /* 通道开始时的取值是 0（命令缓冲新建时的取值）：同值的三次绘制不动；
    * 4 不切分也不下发，原因行只写一次。 */
   CHECK(pass_open_forced(0));
   CHECK(pass_open_forced(4));
   CHECK(pass_open_forced(4));
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 0);
   CHECK(pass_state()->forced == 0);
   CHECK(d3d12_fake_backend_last_forced_sample_count() == 0);
   CHECK(sink_count("keeps ForcedSampleCount=0, the draw asked for 4") == 1);
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));
   end_recording();
}

/* 取值全为 0 的命令列表：通道的开始与结束次序与当前实现一致（同一组附件只开一次），
 * 0 与命令缓冲里已有的取值相同，一次也不下发。没有附件的通道同样只开一次。 */
static void
case_forced_zero_only(void)
{
   const int handed_max = 8;
   uint32_t handed[8];

   prepare();
   begin_recording();
   /* 没有绑定过（无附件通道）：取值 0 不强制，命令缓冲里本来就是它。 */
   CHECK(pass_open_forced(0));
   CHECK(pass_open_forced(0));
   CHECK(pass_open());
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 0);
   CHECK(forced_calls(handed, handed_max) == 0);

   /* 结束后取值已是 0：再开一个通道同样不下发。 */
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));
   CHECK(draw_count("draw:end_rendering") == 1);
   CHECK(pass_open_forced(0));
   CHECK(draw_count("draw:begin_rendering") == 2);
   CHECK(forced_calls(handed, handed_max) == 0);
   end_recording();
}

/* 渲染区域取非空附件的最小尺寸，层数取附件层数的最小值。 */
static void
case_area_minimum(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[3];
   const struct d3d12_fake_backend_draw_call *call;

   prepare();
   begin_recording();

   /* 三个槽分别是 mip 0、1、2 的视图：区域 16×16，层数全是 1。 */
   rts[0] = rtv_cpu_at(0);
   rts[1] = rtv_cpu_at(1);
   rts[2] = rtv_cpu_at(2);
   om_set(3, rts, FALSE, NULL);
   CHECK(pass_open());
   call = d3d12_fake_backend_draw_call(d3d12_fake_backend_draw_call_count() -
                                       1);
   CHECK(call != NULL && call->color_count == 3);
   CHECK(call->area_width == 16 && call->area_height == 16);
   CHECK(call->layers == 1);
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));

   /* 两层的视图单独绑：层数 2。 */
   rts[0] = rtv_cpu_at(3);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open());
   call = d3d12_fake_backend_draw_call(d3d12_fake_backend_draw_call_count() -
                                       1);
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call->area_width == 64 && call->area_height == 64);
   CHECK(call->layers == 2);
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));

   /* 两层的视图与一层的视图同绑：层数取最小值 1。 */
   rts[0] = rtv_cpu_at(3);
   rts[1] = rtv_cpu_at(0);
   om_set(2, rts, FALSE, NULL);
   CHECK(pass_open());
   call = d3d12_fake_backend_draw_call(d3d12_fake_backend_draw_call_count() -
                                       1);
   CHECK(call != NULL && call->color_count == 2);
   CHECK(call->area_width == 64 && call->area_height == 64);
   CHECK(call->layers == 1);
   end_recording();
}

/* 深度模板按 DSV 格式的平面挂：两平面的格式两面都挂，单平面的格式只挂深度
 * 一面；只读标志进两面。 */
static void
case_dsv_planes(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rt;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv;
   const struct d3d12_fake_backend_draw_call *call;

   prepare();
   begin_recording();
   rt = rtv_cpu_at(0);

   /* D24_UNORM_S8_UINT：两面都挂，加载 LOAD，区域 64×64。 */
   dsv = dsv_cpu_at(0);
   om_set(1, &rt, FALSE, &dsv);
   CHECK(pass_open());
   call = d3d12_fake_backend_draw_call(d3d12_fake_backend_draw_call_count() -
                                       1);
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call->depth_stencil_view == dsv_view_handle);
   CHECK(call->depth_attach == true && call->stencil_attach == true);
   CHECK(call->depth_read_only == false &&
         call->stencil_read_only == false);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_LOAD &&
         call->stencil_load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(call->area_width == 64 && call->area_height == 64);
   CHECK(call->layers == 1);

   /* 只读标志的 DSV：两面各带只读标志（换绑定，先关后开）。 */
   dsv = dsv_cpu_at(1);
   om_set(1, &rt, FALSE, &dsv);
   CHECK(pass_open());
   call = d3d12_fake_backend_draw_call(d3d12_fake_backend_draw_call_count() -
                                       1);
   CHECK(call != NULL && call->depth_attach == true &&
         call->stencil_attach == true);
   CHECK(call->depth_read_only == true &&
         call->stencil_read_only == true);

   /* D32_FLOAT：只挂深度一面（两平面的格式才挂模板）。 */
   dsv = dsv_cpu_at(2);
   om_set(1, &rt, FALSE, &dsv);
   CHECK(pass_open());
   call = d3d12_fake_backend_draw_call(d3d12_fake_backend_draw_call_count() -
                                       1);
   CHECK(call != NULL && call->depth_attach == true &&
         call->stencil_attach == false);

   /* 解除深度模板：两面都不挂，视图为空。 */
   om_set(1, &rt, FALSE, NULL);
   CHECK(pass_open());
   call = d3d12_fake_backend_draw_call(d3d12_fake_backend_draw_call_count() -
                                       1);
   CHECK(call != NULL && call->depth_stencil_view == NULL);
   CHECK(call->depth_attach == false && call->stencil_attach == false);
   end_recording();
}

/* 没有附件取设备的帧缓冲上限：没有绑定过（快照为空）与解除全部绑定两路。 */
static void
case_no_attachments(void)
{
   const struct d3d12_fake_backend_draw_call *call;

   prepare();
   begin_recording();

   /* 没有绑定过：快照指针为空，按无附件开。 */
   CHECK(snapshot() == NULL);
   CHECK(pass_open());
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->color_count == 0);
   CHECK(call->depth_stencil_view == NULL);
   CHECK(call->depth_attach == false && call->stencil_attach == false);
   CHECK(call->area_x == 0 && call->area_y == 0);
   CHECK(call->area_width == 16384 && call->area_height == 16384);
   CHECK(call->layers == 256);
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));

   /* 解除全部绑定（个数为 0）：快照全零，同样取上限。 */
   om_set(0, NULL, FALSE, NULL);
   CHECK(snapshot() != NULL && snapshot()->rt_count == 0);
   CHECK(snapshot()->has_dsv == false);
   CHECK(pass_open());
   call = d3d12_fake_backend_draw_call(d3d12_fake_backend_draw_call_count() -
                                       1);
   CHECK(call != NULL && call->color_count == 0);
   CHECK(call->area_width == 16384 && call->area_height == 16384);
   CHECK(call->layers == 256);
   end_recording();
}

/* 绘制一侧无附件通道的层数按管线定（d3d12_cmd_pass_draw_layer_count）。输入取
 * 开发板实测的无附件通道：颜色槽 0、深度模板 0、单采样、视图掩码 0（开发板实
 * 测，d3d12probe -fl 的 uavonly_fsc_0）。不写层号的管线开 1 层；写层号（或带视
 * 图实例化）的管线开 256 层；两者交替时先结束再以 LOAD 重开；渲染区域不变；有
 * 附件时层数取附件层数、不随管线变。显式通道见下面两个用例。 */
static void
case_no_attachment_draw_layers(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   const struct d3d12_fake_backend_draw_call *call;
   int base;

   /* 纯判定：空快照与无附件快照按管线取 1 或上限。 */
   CHECK(d3d12_cmd_pass_draw_layer_count(NULL, false) == 1);
   CHECK(d3d12_cmd_pass_draw_layer_count(NULL, true) ==
         D3D12_CMD_PASS_FB_MAX_LAYERS);

   prepare();
   begin_recording();

   /* 开发板实测的形状：没有绑定过，不写层号的管线。 */
   CHECK(snapshot() == NULL);
   CHECK(pass_open_draw(0, false));
   CHECK(draw_count("draw:begin_rendering") == 1);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call != NULL && call->color_count == 0);
   CHECK(call != NULL && call->depth_stencil_view == NULL);
   CHECK(call != NULL && call->view_mask == 0);
   CHECK(call != NULL && call->area_width == 16384 &&
         call->area_height == 16384);
   CHECK(call != NULL && call->layers == 1);
   CHECK(pass_state()->layer_count == 1);

   /* 同一管线再画：不动。 */
   CHECK(pass_open_draw(0, false));
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 0);

   /* 换成写层号的管线：先结束再开 256 层。 */
   base = d3d12_fake_backend_draw_call_count();
   CHECK(pass_open_draw(0, true));
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);
   CHECK(strcmp(draw_name(base), "draw:end_rendering") == 0);
   CHECK(strcmp(draw_name(base + 1), "draw:begin_rendering") == 0);
   call = d3d12_fake_backend_draw_call(base + 1);
   CHECK(call != NULL && call->color_count == 0);
   CHECK(call != NULL && call->area_width == 16384 &&
         call->area_height == 16384);
   CHECK(call != NULL && call->layers == 256);
   CHECK(pass_state()->layer_count == 256);
   CHECK(pass_open_draw(0, true));
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);

   /* 换回不写层号的管线：再结束一次、开 1 层。 */
   base = d3d12_fake_backend_draw_call_count();
   CHECK(pass_open_draw(0, false));
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);
   call = d3d12_fake_backend_draw_call(base + 1);
   CHECK(call != NULL && call->layers == 1);

   /* 不带管线的开通道请求（清除等入口）对开着的无附件通道不动。 */
   CHECK(pass_open());
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));
   CHECK(pass_state()->layer_count == 0);

   /* 有附件：层数取附件层数（1），写层号与否都不重开。 */
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(d3d12_cmd_pass_draw_layer_count(snapshot(), true) == 1);
   CHECK(d3d12_cmd_pass_draw_layer_count(snapshot(), false) == 1);
   base = d3d12_fake_backend_draw_call_count();
   CHECK(pass_open_draw(0, true));
   CHECK(d3d12_fake_backend_draw_call_count() == base + 1);
   call = d3d12_fake_backend_draw_call(base);
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call != NULL && call->area_width == 64 && call->area_height == 64);
   CHECK(call != NULL && call->layers == 1);
   CHECK(pass_open_draw(0, false));
   CHECK(d3d12_fake_backend_draw_call_count() == base + 1);
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));

   end_recording();
}

/* 显式渲染通道没有附件时的层数与推断的通道同一规则。输入取开发板实测的无附件
 * 通道：颜色槽 0、深度模板 0、单采样、视图掩码 0（开发板实测，d3d12probe -fl
 * 的 uavonly_fsc_0）。BeginRenderPass 处还没有管线，开 1 层；不写层号的绘制不
 * 重开；写层号的绘制带非 0 的强制采样数，结束再开 256 层，显式标志仍为真、
 * 通道的强制采样数仍为原值，后端没有收到设置强制采样数的调用；换回不写层号的
 * 绘制再重开为 1 层。两次重开各写一行（命令列表、旧层数、新层数）。 */
static void
case_explicit_no_attachment_layers(void)
{
   struct d3d12_rpass_plan plan;
   const struct d3d12_fake_backend_draw_call *call;
   uint32_t forced_before;
   int forced_handed;
   int base;

   prepare();
   begin_recording();
   om_set(0, NULL, FALSE, NULL);
   memset(&plan, 0, sizeof(plan));
   base = d3d12_fake_backend_draw_call_count();
   CHECK(d3d12_cmd_pass_open_explicit(pass_state(), list_handle(), &dev_mem,
                                      acquired_cmdbuf(), snapshot(), &plan));
   CHECK(d3d12_fake_backend_draw_call_count() == base + 1);
   call = d3d12_fake_backend_draw_call(base);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call != NULL && call->color_count == 0);
   CHECK(call != NULL && call->depth_stencil_view == NULL);
   CHECK(call != NULL && call->view_mask == 0);
   CHECK(call != NULL && call->area_width == 16384 &&
         call->area_height == 16384);
   CHECK(call != NULL && call->layers == 1);
   CHECK(pass_state()->layer_count == 1);
   CHECK(pass_state()->explicit_open == true);
   forced_before = pass_state()->forced;

   /* 不写层号的绘制：层数相同，不重开。 */
   CHECK(pass_open_draw(0, false));
   CHECK(d3d12_fake_backend_draw_call_count() == base + 1);

   /* 写层号、强制采样数为 4 的绘制：结束再开 256 层，显式状态与强制采样数不变，
    * 重开不交新的强制采样数。 */
   base = d3d12_fake_backend_draw_call_count();
   forced_handed = forced_calls(NULL, 0);
   CHECK(pass_open_draw(4, true));
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);
   CHECK(draw_name(base) != NULL &&
         strcmp(draw_name(base), "draw:end_rendering") == 0);
   CHECK(draw_name(base + 1) != NULL &&
         strcmp(draw_name(base + 1), "draw:begin_rendering") == 0);
   call = d3d12_fake_backend_draw_call(base + 1);
   CHECK(call != NULL && call->color_count == 0);
   CHECK(call != NULL && call->depth_stencil_view == NULL);
   CHECK(call != NULL && call->area_width == 16384 &&
         call->area_height == 16384);
   CHECK(call != NULL && call->layers == 256);
   CHECK(pass_state()->layer_count == 256);
   CHECK(pass_state()->open == true);
   CHECK(pass_state()->explicit_open == true);
   CHECK(pass_state()->explicit_depth == false);
   CHECK(pass_state()->explicit_stencil == false);
   CHECK(pass_state()->forced == forced_before);
   CHECK(forced_calls(NULL, 0) == forced_handed);
   CHECK(sink_count("explicit render pass without attachments reopened on "
                    "layers 1 -> 256") == 1);
   /* 同一管线再画：不动。 */
   CHECK(pass_open_draw(0, true));
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);

   /* 换回不写层号的绘制：再重开为 1 层。 */
   base = d3d12_fake_backend_draw_call_count();
   CHECK(pass_open_draw(0, false));
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);
   call = d3d12_fake_backend_draw_call(base + 1);
   CHECK(call != NULL && call->layers == 1);
   CHECK(pass_state()->explicit_open == true);
   CHECK(pass_state()->forced == forced_before);
   CHECK(sink_count("explicit render pass without attachments reopened on "
                    "layers 256 -> 1") == 1);
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));
   d3d12_cmd_pass_explicit_end(pass_state());
   end_recording();
}

/* 显式渲染通道有一个颜色附件（6 层的数组视图）：层数随附件定下，写层号与不写
 * 层号的绘制都不重开。附件记录由用例直接给（共用纹理只有 2 层）。 */
static void
case_explicit_attachment_layers(void)
{
   struct d3d12_cmd_rt_targets targets;
   struct d3d12_rpass_plan plan;
   const struct d3d12_fake_backend_draw_call *call;
   int base;

   prepare();
   begin_recording();
   memset(&targets, 0, sizeof(targets));
   targets.rt_count = 1;
   targets.rt[0].view = (uint64_t)(uintptr_t)rtv_view_handle;
   targets.rt[0].format = DXGI_FORMAT_R8G8B8A8_UNORM;
   targets.rt[0].layer_count = 6;
   targets.rt[0].resource = (uint64_t)(uintptr_t)rt_res_mem;
   targets.rt[0].width = 64;
   targets.rt[0].height = 64;
   memset(&plan, 0, sizeof(plan));
   plan.color_count = 1;
   plan.color[0].load_op = D3D12_DRAW_LOAD_OP_LOAD;

   base = d3d12_fake_backend_draw_call_count();
   CHECK(d3d12_cmd_pass_open_explicit(pass_state(), list_handle(), &dev_mem,
                                      acquired_cmdbuf(), &targets, &plan));
   call = d3d12_fake_backend_draw_call(base);
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call != NULL && call->layers == 6);
   CHECK(d3d12_cmd_pass_draw_layer_count(&targets, true) == 6);
   CHECK(d3d12_cmd_pass_draw_layer_count(&targets, false) == 6);

   CHECK(d3d12_cmd_pass_open_for_draw(pass_state(), list_handle(), &dev_mem,
                                      acquired_cmdbuf(), &targets, 0, 0, true));
   CHECK(d3d12_cmd_pass_open_for_draw(pass_state(), list_handle(), &dev_mem,
                                      acquired_cmdbuf(), &targets, 0, 0,
                                      false));
   CHECK(d3d12_fake_backend_draw_call_count() == base + 1);
   CHECK(draw_count("draw:end_rendering") == 0);
   CHECK(pass_state()->layer_count == 6);
   CHECK(pass_state()->explicit_open == true);
   CHECK(sink_count("explicit render pass without attachments reopened") == 0);
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));
   d3d12_cmd_pass_explicit_end(pass_state());
   end_recording();
}

/* 拷贝、屏障、派发、立即写入、时间戳、关闭各结束一次。 */
static void
case_resolutions_end(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   static const char *const entries[] = {
      "pfnCopyBufferRegion", "pfnResourceBarrier", "pfnDispatch",
      "pfnWriteBufferImmediate", "pfnEndQuery",
   };
   struct d3d12_device *dev;
   void *cmdbuf;
   unsigned i;
   int base;

   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);

   for (i = 0; i < sizeof(entries) / sizeof(entries[0]); i++) {
      CHECK(pass_open());
      base = draw_count("draw:end_rendering");
      if (strcmp(entries[i], "pfnDispatch") == 0) {
         CHECK(d3d12_cmd_list_dispatch_target(list_handle(), entries[i],
                                              &dev, &cmdbuf) != NULL);
      } else {
         CHECK(d3d12_cmd_list_recording_target(list_handle(), entries[i],
                                               &dev, &cmdbuf));
      }
      CHECK(dev == &dev_mem);
      CHECK(cmdbuf == acquired_cmdbuf());
      /* 回真之前结束开着的通道：恰好多一条结束，通道记为已关。 */
      CHECK(draw_count("draw:end_rendering") == base + 1);
      CHECK(pass_state()->open == false);
   }

   /* 时间戳经真表项再核一遍：结束一次，时间戳写进命令缓冲。 */
   CHECK(pass_open());
   base = draw_count("draw:end_rendering");
   {
      D3D12DDI_HQUERYHEAP hQueryHeap;

      memset(&hQueryHeap, 0, sizeof(hQueryHeap));
      hQueryHeap.pDrvPrivate = query_heap_mem;
      cl_table.pfnEndQuery(list_handle(), hQueryHeap,
                           D3D12DDI_QUERY_TYPE_TIMESTAMP, 0);
   }
   CHECK(draw_count("draw:end_rendering") == base + 1);
   /* 时间戳写进堆的查询池，随即复制进内联缓冲、录一道传输屏障。 */
   CHECK(cmd_count("cmd:write_timestamp") == 1);
   CHECK(cmd_count("cmd:copy_query_results") == 1);
   CHECK(pass_state()->open == false);

   /* 关闭经真表项：结束一次、全屏障照录、命令缓冲结束、列表已关闭。 */
   CHECK(pass_open());
   base = draw_count("draw:end_rendering");
   /* 此前六个通道各在结束后录了一条附件写入屏障（只有颜色附件），时间戳的结束
    * 另录一条传输屏障。 */
   CHECK(cmd_count("cmd:barrier") == 7);
   close_list();
   CHECK(draw_count("draw:end_rendering") == base + 1);
   /* 关闭多两条屏障：第七个通道结束后的附件写入屏障与关闭的全屏障。 */
   CHECK(cmd_count("cmd:barrier") == 9);
   CHECK(barrier_is(cmd_call_named("cmd:barrier", 7), END_SYNC_COLOR_STAGES,
                    END_SYNC_COLOR_SRC_ACCESS, END_SYNC_COLOR_DST_ACCESS));
   CHECK(cmd_count("cmd:cmdbuf_end") == 1);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(pass_state()->open == false);
   end_recording();
}

/* 复位把通道视为已关：快照清内容不释放，关闭后复位再开收到新的开始。 */
static void
case_reset_pass(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   struct d3d12_cmd_pass *pass;
   struct d3d12_cmd_rt_targets *binding;
   struct d3d12_cmd_rt_targets zero;

   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open());
   pass = pass_state();
   CHECK(pass->open == true && pass->binding != NULL);
   binding = pass->binding;

   /* 关闭、复位、再开：关闭收尾结束一次，新一次录制里收到新的开始（后端共
    * 两次开、一次结束）。 */
   close_list();
   CHECK(draw_count("draw:begin_rendering") == 1);
   CHECK(draw_count("draw:end_rendering") == 1);
   reset_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(pass_open());
   CHECK(draw_count("draw:begin_rendering") == 2);
   CHECK(draw_count("draw:end_rendering") == 1);

   /* 复位收尾（单测直接调）：通道视为已关，快照清内容、指针保留。 */
   memset(&zero, 0, sizeof(zero));
   d3d12_cmd_pass_reset(pass);
   CHECK(pass->open == false);
   CHECK(pass->binding == binding);
   CHECK(memcmp(binding, &zero, sizeof(*binding)) == 0);
   end_recording();
}

/* 后端开失败进出错态。 */
static void
case_begin_failure(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   int errors_at;

   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);

   /* 错误回报记在命令列表回调的记录里（d3d12_fake_rt.h）。 */
   errors_at = d3d12_fake_rt_cmdlist_count(&rt);
   d3d12_fake_backend_fail_cmd_begin_rendering(E_FAIL);
   CHECK(pass_open() == false);
   /* 开失败：列表进出错态、报一次注入的 HRESULT、通道保持已关。 */
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == errors_at + 1);
   cb = d3d12_fake_rt_cmdlist(&rt, errors_at);
   CHECK(cb != NULL && cb->hr == (HRESULT)E_FAIL);
   CHECK(sink_contains("cmd_begin_rendering returned HRESULT 0x80004005"));
   CHECK(pass_state()->open == false);

   /* 出错态的关闭：不再报（错误只报一次）、不录屏障、命令缓冲仍结束；进入
    * 已关闭态，closed 保持假（照 vkd3d-proton 的 Close，之后可以复位）。 */
   sink_reset();
   close_list();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(((const struct d3d12_queue_submittable *)list_mem)->closed == false);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == errors_at + 1);
   CHECK(cmd_count("cmd:barrier") == 0);
   CHECK(cmd_count("cmd:cmdbuf_end") == 1);
   CHECK(!sink_contains("entered the error state"));

   /* 恢复成功路径。 */
   d3d12_fake_backend_fail_cmd_begin_rendering(S_OK);
   end_recording();
}

/* ---- 待清（整视图清除的推迟） ---------------------------------------------- */

/* 由 RTV 堆第 index 条的视图记录拼一项颜色待清，清除值由用例给。 */
static struct d3d12_cmd_pass_clear
make_rtv_clear(uint32_t index, const float color[4])
{
   struct d3d12_cmd_pass_clear c;

   memset(&c, 0, sizeof(c));
   CHECK(d3d12_texture_target_record_read(rtv_cpu_at(index),
                                          D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV,
                                          &c.rec));
   CHECK(c.rec.view != 0);
   c.is_dsv = false;
   c.aspects = D3D12_IMAGE_ASPECT_COLOR;
   memcpy(c.color, color, sizeof(c.color));
   return c;
}

/* 手写记录拼一项颜色待清：第 i 个合成视图（view 0x1000+i、resource 0x8000+i、
 * mip 0、层 0 起 1 层、16×16）与清除值 {i, 0, 0, 1}。假后端开通道不解引用视
 * 图，手写的视图值可以用；17 个合成视图互不重叠，用于表满。 */
static struct d3d12_cmd_pass_clear
make_synth_clear(uint32_t i)
{
   struct d3d12_cmd_pass_clear c;

   memset(&c, 0, sizeof(c));
   c.rec.view = 0x1000u + i;
   c.rec.resource = 0x8000u + i;
   c.rec.format = (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM;
   c.rec.mip = 0;
   c.rec.base_layer = 0;
   c.rec.layer_count = 1;
   c.rec.width = 16;
   c.rec.height = 16;
   c.is_dsv = false;
   c.aspects = D3D12_IMAGE_ASPECT_COLOR;
   c.color[0] = (float)i;
   c.color[1] = 0.0f;
   c.color[2] = 0.0f;
   c.color[3] = 1.0f;
   return c;
}

/* 由 DSV 堆第 index 条的视图记录拼一项深度模板待清，要清的面与清除值由用例
 * 给，颜色清除值保持全 0。 */
static struct d3d12_cmd_pass_clear
make_dsv_clear(uint32_t index, uint32_t aspects, float depth, uint32_t stencil)
{
   struct d3d12_cmd_pass_clear c;

   memset(&c, 0, sizeof(c));
   CHECK(d3d12_texture_target_record_read(dsv_cpu_at(index),
                                          D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV,
                                          &c.rec));
   CHECK(c.rec.view != 0);
   c.is_dsv = true;
   c.aspects = aspects;
   c.depth = depth;
   c.stencil = stencil;
   return c;
}

/* 推迟、合并、兑现、复位：待清表的记下、同一视图合并、重叠先兑现、表满全部
 * 兑现、与开着的通道重叠先结束通道、兑现失败进出错态、复位只清个数、没有待
 * 清时不调后端。视图 0（mip 0、层 0）、视图 1（mip 1）、视图 4（mip 0、层 1）
 * 与 DSV 0（D24S8 可写）逐行使用。 */
static void
case_pending_clears(void)
{
   static const float clear_a[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
   static const float clear_b[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   const struct d3d12_fake_backend_draw_call *call;
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   struct d3d12_cmd_pass_pending *pending;
   struct d3d12_cmd_pass_clear v0, v1, v4, s0, s1, z, c;
   struct d3d12_cmd_pass *pass;
   int errors_at;
   int base;
   unsigned i;

   /* 视图 4：mip 0、层 1（与视图 0 同 mip 不同层，不重叠）。 */
   write_rtv_at(4, 0, 1, 1);

   /* 同一视图与重叠的判定：两条纯函数，不需要录制态。空记录是 view 为 0、其
    * 余字段照视图 0 的一条。 */
   v0 = make_rtv_clear(0, clear_a);
   v1 = make_rtv_clear(1, clear_a);
   v4 = make_rtv_clear(4, clear_a);
   s0 = make_synth_clear(0);
   s1 = make_synth_clear(1);
   z = v0;
   z.rec.view = 0;
   CHECK(d3d12_cmd_pass_record_same(&v0.rec, &v0.rec) == true);
   CHECK(d3d12_cmd_pass_record_same(&v0.rec, &v1.rec) == false);
   CHECK(d3d12_cmd_pass_record_same(&v0.rec, &v4.rec) == false);
   CHECK(d3d12_cmd_pass_record_same(&s0.rec, &s1.rec) == false);
   CHECK(d3d12_cmd_pass_record_same(&v0.rec, NULL) == false);
   CHECK(d3d12_cmd_pass_record_same(NULL, &v0.rec) == false);
   CHECK(d3d12_cmd_pass_record_same(&v0.rec, &z.rec) == false);
   CHECK(d3d12_cmd_pass_record_overlap(&v0.rec, &v0.rec) == true);
   CHECK(d3d12_cmd_pass_record_overlap(&v0.rec, &v1.rec) == false);
   CHECK(d3d12_cmd_pass_record_overlap(&v0.rec, &v4.rec) == false);
   CHECK(d3d12_cmd_pass_record_overlap(&s0.rec, &s1.rec) == false);
   CHECK(d3d12_cmd_pass_record_overlap(&v0.rec, NULL) == false);
   CHECK(d3d12_cmd_pass_record_overlap(NULL, &v0.rec) == false);
   CHECK(d3d12_cmd_pass_record_overlap(&v0.rec, &z.rec) == false);

   /* 推迟、再推迟合并、不重叠再记一项、重叠先兑现、兑现全部（第 2～6 行是同
    * 一组：后一行依赖前一行留下的表）。 */
   prepare();
   begin_recording();
   c = make_rtv_clear(0, clear_a);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   CHECK(pass_state()->pending != NULL &&
         pass_state()->pending->count == 1);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(pass_state()->open == false);

   /* 同一视图再推迟：合并成一项，清除值换成新的。 */
   c = make_rtv_clear(0, clear_b);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   CHECK(pass_state()->pending->count == 1);
   CHECK(pass_state()->pending->clears[0].color[0] == 1.0f &&
         pass_state()->pending->clears[0].color[1] == 0.0f &&
         pass_state()->pending->clears[0].color[2] == 0.0f &&
         pass_state()->pending->clears[0].color[3] == 1.0f);

   /* 视图 4 与视图 0 同 mip 不同层，不重叠：记成第二项，不开通道。 */
   c = make_rtv_clear(4, clear_a);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   CHECK(pass_state()->pending->count == 2);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);

   /* 与视图 0 重叠但不同视图的记录（视图 0 的记录把格式换成 SRGB）：先兑现
    * 视图 0 的待清（开一个只含该视图的小通道随即结束），表里留下视图 4。 */
   c = make_rtv_clear(0, clear_b);
   c.rec.format = (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
   base = d3d12_fake_backend_draw_call_count();
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);
   CHECK(strcmp(draw_name(base), "draw:begin_rendering") == 0);
   call = d3d12_fake_backend_draw_call(base);
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->color_clears[0][0] == 1.0f &&
         call->color_clears[0][1] == 0.0f &&
         call->color_clears[0][2] == 0.0f &&
         call->color_clears[0][3] == 1.0f);
   CHECK(call->area_width == 64 && call->area_height == 64);
   CHECK(call->layers == 1);
   CHECK(strcmp(draw_name(base + 1), "draw:end_rendering") == 0);
   CHECK(pass_state()->pending->count == 2);
   CHECK(memcmp(&pass_state()->pending->clears[0].rec, &v4.rec,
                sizeof(v4.rec)) == 0);
   CHECK(pass_state()->pending->clears[1].rec.format ==
         (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);

   /* 兑现全部：按记下的次序逐项开小通道并结束，表清空。 */
   base = d3d12_fake_backend_draw_call_count();
   CHECK(d3d12_cmd_pass_flush_pending(pass_state(), list_handle(), &dev_mem,
                                      acquired_cmdbuf()) == true);
   CHECK(d3d12_fake_backend_draw_call_count() == base + 4);
   CHECK(strcmp(draw_name(base), "draw:begin_rendering") == 0);
   CHECK(strcmp(draw_name(base + 1), "draw:end_rendering") == 0);
   CHECK(strcmp(draw_name(base + 2), "draw:begin_rendering") == 0);
   CHECK(strcmp(draw_name(base + 3), "draw:end_rendering") == 0);
   call = d3d12_fake_backend_draw_call(base);
   CHECK(call != NULL && call->area_width == 64 && call->area_height == 64);
   call = d3d12_fake_backend_draw_call(base + 2);
   CHECK(call != NULL && call->area_width == 64 && call->area_height == 64);
   CHECK(pass_state()->pending->count == 0);
   CHECK(pass_state()->open == false);
   end_recording();

   /* 深度模板：同一 DSV 的两面分两次推迟，按面合并成一项再兑现。 */
   prepare();
   begin_recording();
   c = make_dsv_clear(0, D3D12_IMAGE_ASPECT_DEPTH, 0.5f, 0);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   CHECK(pass_state()->pending->count == 1);
   c = make_dsv_clear(0, D3D12_IMAGE_ASPECT_STENCIL, 0.0f, 7);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   CHECK(pass_state()->pending->count == 1);
   CHECK(pass_state()->pending->clears[0].aspects ==
         (D3D12_IMAGE_ASPECT_DEPTH | D3D12_IMAGE_ASPECT_STENCIL));
   CHECK(pass_state()->pending->clears[0].depth == 0.5f);
   CHECK(pass_state()->pending->clears[0].stencil == 7);
   base = d3d12_fake_backend_draw_call_count();
   CHECK(d3d12_cmd_pass_flush_pending(pass_state(), list_handle(), &dev_mem,
                                      acquired_cmdbuf()) == true);
   CHECK(d3d12_fake_backend_draw_call_count() == base + 2);
   CHECK(strcmp(draw_name(base), "draw:begin_rendering") == 0);
   call = d3d12_fake_backend_draw_call(base);
   CHECK(call != NULL && call->color_count == 0);
   CHECK(call->depth_stencil_view == dsv_view_handle);
   CHECK(call->depth_attach == true && call->stencil_attach == true);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_CLEAR &&
         call->stencil_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->depth_clear == 0.5f);
   CHECK(call->stencil_clear == 7);
   CHECK(strcmp(draw_name(base + 1), "draw:end_rendering") == 0);
   end_recording();

   /* 表满：16 个互不重叠的合成视图记满，第 17 项把表里 16 项全部兑现再记下
    * 它自己（16 对开与结束正好在假后端的记录上限内）。 */
   prepare();
   begin_recording();
   for (i = 0; i < D3D12_CMD_PASS_MAX_PENDING_CLEARS; i++) {
      c = make_synth_clear(i);
      CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                       acquired_cmdbuf(), &c) == true);
   }
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(pass_state()->pending->count == D3D12_CMD_PASS_MAX_PENDING_CLEARS);
   c = make_synth_clear(D3D12_CMD_PASS_MAX_PENDING_CLEARS);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   CHECK(d3d12_fake_backend_draw_call_count() == 32);
   for (i = 0; i < D3D12_CMD_PASS_MAX_PENDING_CLEARS; i++) {
      CHECK(strcmp(draw_name((int)(2 * i)), "draw:begin_rendering") == 0);
      CHECK(strcmp(draw_name((int)(2 * i + 1)), "draw:end_rendering") == 0);
   }
   CHECK(pass_state()->pending->count == 1);
   CHECK(pass_state()->pending->clears[0].rec.view ==
         0x1000u + D3D12_CMD_PASS_MAX_PENDING_CLEARS);
   end_recording();

   /* 开着的通道与推迟的清除重叠：先结束通道，清除记进表。 */
   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open() == true);
   base = d3d12_fake_backend_draw_call_count();
   c = make_rtv_clear(0, clear_b);
   c.rec.format = (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   CHECK(d3d12_fake_backend_draw_call_count() == base + 1);
   CHECK(strcmp(draw_name(base), "draw:end_rendering") == 0);
   CHECK(pass_state()->open == false);
   CHECK(pass_state()->pending->count == 1);
   end_recording();

   /* 开着的通道与推迟的清除不重叠：通道不动，清除记进表；兑现时先结束开着的
    * 通道再开小通道。 */
   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open() == true);
   base = d3d12_fake_backend_draw_call_count();
   c = make_rtv_clear(1, clear_a);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   CHECK(d3d12_fake_backend_draw_call_count() == base);
   CHECK(pass_state()->open == true);
   CHECK(pass_state()->pending->count == 1);
   CHECK(d3d12_cmd_pass_flush_pending(pass_state(), list_handle(), &dev_mem,
                                      acquired_cmdbuf()) == true);
   CHECK(d3d12_fake_backend_draw_call_count() == base + 3);
   CHECK(strcmp(draw_name(base), "draw:end_rendering") == 0);
   CHECK(strcmp(draw_name(base + 1), "draw:begin_rendering") == 0);
   CHECK(strcmp(draw_name(base + 2), "draw:end_rendering") == 0);
   CHECK(pass_state()->open == false);
   end_recording();

   /* 兑现失败：开小通道的后端失败让列表进出错态、报一次、表清空。 */
   prepare();
   begin_recording();
   c = make_rtv_clear(0, clear_a);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   errors_at = d3d12_fake_rt_cmdlist_count(&rt);
   d3d12_fake_backend_fail_cmd_begin_rendering(E_FAIL);
   CHECK(d3d12_cmd_pass_flush_pending(pass_state(), list_handle(), &dev_mem,
                                      acquired_cmdbuf()) == false);
   CHECK(pass_state()->pending->count == 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == errors_at + 1);
   cb = d3d12_fake_rt_cmdlist(&rt, errors_at);
   CHECK(cb != NULL && cb->hr == (HRESULT)E_FAIL);
   CHECK(sink_contains("backend cmd_begin_rendering returned HRESULT "
                       "0x80004005"));
   d3d12_fake_backend_fail_cmd_begin_rendering(S_OK);
   end_recording();

   /* 复位只清个数、不释放表；空指针的丢弃不崩溃。 */
   prepare();
   begin_recording();
   c = make_rtv_clear(0, clear_a);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   pass = pass_state();
   CHECK(pass->pending != NULL && pass->pending->count == 1);
   pending = pass->pending;
   d3d12_cmd_pass_reset(pass);
   CHECK(pass->pending == pending);
   CHECK(pass->pending->count == 0);
   d3d12_cmd_pass_drop_pending(NULL);
   end_recording();

   /* 没有待清时兑现回真、不调后端：通道开着时也不结束。 */
   prepare();
   begin_recording();
   CHECK(pass_state()->pending == NULL);
   CHECK(d3d12_cmd_pass_flush_pending(pass_state(), list_handle(), &dev_mem,
                                      acquired_cmdbuf()) == true);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(pass_open() == true);
   base = d3d12_fake_backend_draw_call_count();
   CHECK(d3d12_cmd_pass_flush_pending(pass_state(), list_handle(), &dev_mem,
                                      acquired_cmdbuf()) == true);
   CHECK(d3d12_fake_backend_draw_call_count() == base);
   CHECK(pass_state()->open == true);
   end_recording();
}

/* 待清并入下一个渲染通道与兑现的时机：待清项与本次绑定的附件是同一视图、且
 * 覆盖整个渲染区域与全部层时并入成 LOAD_OP_CLEAR 的开通道；尺寸不合、只读面
 * 的重叠项先兑现成小通道；不重叠的留在表里；公共解析在结束通道之后兑现全部
 * 待清；关闭在全屏障之前兑现；并入之后开通道失败表已清、出错态的关闭不再录
 * 屏障。每行一组"推迟清除 → 绑定/拷贝/关闭"，核对后端收到的调用次序与参数。 */
static void
case_pending_merge(void)
{
   static const float clear_a[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[2];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv;
   const struct d3d12_fake_backend_draw_call *call;
   struct d3d12_cmd_pass_clear c;
   struct d3d12_device *dev;
   void *cmdbuf;
   int base;
   int end_at;
   int barrier_at;
   int j;

   /* 1. 推迟视图 0 的清除后绑定视图 0 开通道：并入成 LOAD_OP_CLEAR，没有小
    *    通道，表清空。 */
   prepare();
   begin_recording();
   c = make_rtv_clear(0, clear_a);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open() == true);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->color_count == 1);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->color_clears[0][0] == 0.25f &&
         call->color_clears[0][1] == 0.5f &&
         call->color_clears[0][2] == 0.75f &&
         call->color_clears[0][3] == 1.0f);
   CHECK(call->area_width == 64 && call->area_height == 64);
   CHECK(pass_state()->pending->count == 0);
   CHECK(pass_state()->open == true);
   end_recording();

   /* 2. 颜色与深度模板各推迟一项，与绑定同一视图：槽 0 与两面都并入。 */
   prepare();
   begin_recording();
   c = make_dsv_clear(0, D3D12_IMAGE_ASPECT_DEPTH | D3D12_IMAGE_ASPECT_STENCIL,
                      0.5f, 7);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   c = make_rtv_clear(0, clear_a);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   rts[0] = rtv_cpu_at(0);
   dsv = dsv_cpu_at(0);
   om_set(1, rts, FALSE, &dsv);
   CHECK(pass_open() == true);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->color_count == 1);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->depth_clear == 0.5f);
   CHECK(call->stencil_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->stencil_clear == 7);
   CHECK(pass_state()->pending->count == 0);
   end_recording();

   /* 3. 并入要求覆盖整个渲染区域：推迟视图 0（64×64）后绑两个槽（区域取最小
    *    32×32），尺寸不合按重叠先兑现成只含视图 0 的小通道，再按 LOAD 开新
    *    通道。 */
   prepare();
   begin_recording();
   c = make_rtv_clear(0, clear_a);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   rts[0] = rtv_cpu_at(0);
   rts[1] = rtv_cpu_at(1);
   om_set(2, rts, FALSE, NULL);
   CHECK(pass_open() == true);
   CHECK(d3d12_fake_backend_draw_call_count() == 3);
   CHECK(strcmp(draw_name(0), "draw:begin_rendering") == 0);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call->color_views[0] == rtv_view_handle);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->area_width == 64 && call->area_height == 64);
   CHECK(strcmp(draw_name(1), "draw:end_rendering") == 0);
   CHECK(strcmp(draw_name(2), "draw:begin_rendering") == 0);
   call = d3d12_fake_backend_draw_call(2);
   CHECK(call != NULL && call->color_count == 2);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD &&
         call->color_load_ops[1] == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(call->area_width == 32 && call->area_height == 32);
   CHECK(pass_state()->pending->count == 0);
   end_recording();

   /* 4. 推迟视图 1（mip 1，32×32）后绑两个槽（区域 32×32）：并入槽 1，槽 0
    *    照旧 LOAD。 */
   prepare();
   begin_recording();
   c = make_rtv_clear(1, clear_a);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   rts[0] = rtv_cpu_at(0);
   rts[1] = rtv_cpu_at(1);
   om_set(2, rts, FALSE, NULL);
   CHECK(pass_open() == true);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && call->color_count == 2);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD &&
         call->color_load_ops[1] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->color_clears[1][0] == 0.25f &&
         call->color_clears[1][1] == 0.5f &&
         call->color_clears[1][2] == 0.75f &&
         call->color_clears[1][3] == 1.0f);
   CHECK(call->area_width == 32 && call->area_height == 32);
   CHECK(pass_state()->pending->count == 0);
   end_recording();

   /* 5. 与绑定不重叠的项留在表里：开通道不带它。 */
   prepare();
   begin_recording();
   c = make_synth_clear(0);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open() == true);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && call->color_count == 1);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(pass_state()->pending->count == 1);
   CHECK(pass_state()->open == true);

   /* 6. 接上一组：公共解析在结束通道之后兑现全部待清（end、begin、end）。 */
   base = d3d12_fake_backend_draw_call_count();
   CHECK(d3d12_cmd_list_recording_target(list_handle(), "pfnCopyBufferRegion",
                                         &dev, &cmdbuf) == true);
   CHECK(dev == &dev_mem);
   CHECK(cmdbuf == acquired_cmdbuf());
   CHECK(d3d12_fake_backend_draw_call_count() == base + 3);
   CHECK(strcmp(draw_name(base), "draw:end_rendering") == 0);
   call = d3d12_fake_backend_draw_call(base + 1);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->color_count == 1);
   CHECK(call->color_views[0] == (void *)(uintptr_t)0x1000u);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->color_clears[0][0] == 0.0f &&
         call->color_clears[0][3] == 1.0f);
   CHECK(strcmp(draw_name(base + 2), "draw:end_rendering") == 0);
   CHECK(pass_state()->pending->count == 0);
   CHECK(pass_state()->open == false);
   end_recording();

   /* 7. 只读面不并入：dsv 0 与 dsv 1 是同一视图的记录（只差只读标志），绑只
    *    读 DSV 时按重叠先兑现（depth_load_op 为 CLEAR 的只含深度模板的小通
    *    道），再按 LOAD 开通道（两面只读）。 */
   prepare();
   begin_recording();
   c = make_dsv_clear(0, D3D12_IMAGE_ASPECT_DEPTH, 0.25f, 0);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   dsv = dsv_cpu_at(1);
   om_set(0, NULL, FALSE, &dsv);
   CHECK(pass_open() == true);
   CHECK(d3d12_fake_backend_draw_call_count() == 3);
   CHECK(strcmp(draw_name(0), "draw:begin_rendering") == 0);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && call->color_count == 0);
   CHECK(call->depth_stencil_view == dsv_view_handle);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->depth_clear == 0.25f);
   CHECK(strcmp(draw_name(1), "draw:end_rendering") == 0);
   CHECK(strcmp(draw_name(2), "draw:begin_rendering") == 0);
   call = d3d12_fake_backend_draw_call(2);
   CHECK(call != NULL && call->depth_load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(call->depth_read_only == true);
   CHECK(pass_state()->pending->count == 0);
   end_recording();

   /* 8. 关闭在全屏障之前兑现：小通道的结束落在 cmd:barrier 之前（绘制与命令
    *    两张记录表各看不到对方，用按调用次序记两类的总表核先后）。 */
   prepare();
   begin_recording();
   c = make_rtv_clear(0, clear_a);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   close_list();
   CHECK(d3d12_fake_backend_draw_call_count() == 2);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(strcmp(draw_name(1), "draw:end_rendering") == 0);
   CHECK(draw_count("draw:end_rendering") == 1);
   /* 兑现的小通道结束后一条附件写入屏障，关闭再录全屏障。 */
   CHECK(cmd_count("cmd:barrier") == 2);
   CHECK(cmd_count("cmd:cmdbuf_end") == 1);
   end_at = -1;
   barrier_at = -1;
   for (j = 0; j < d3d12_fake_backend_step_count(); j++) {
      const char *name = d3d12_fake_backend_step(j);

      if (name == NULL)
         continue;
      if (end_at < 0 && strcmp(name, "draw:end_rendering") == 0)
         end_at = j;
      if (barrier_at < 0 && strcmp(name, "cmd:barrier") == 0)
         barrier_at = j;
   }
   CHECK(end_at >= 0 && barrier_at >= 0 && end_at < barrier_at);
   CHECK(pass_state()->pending->count == 0);
   end_recording();

   /* 9. 并入之后开通道失败：并入的项已从表里删去（并入不调后端，失败的是
    *    随后那次开通道），列表进出错态；复位注入后关闭不再录屏障。 */
   prepare();
   begin_recording();
   c = make_rtv_clear(0, clear_a);
   CHECK(d3d12_cmd_pass_defer_clear(pass_state(), list_handle(), &dev_mem,
                                    acquired_cmdbuf(), &c) == true);
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   d3d12_fake_backend_fail_cmd_begin_rendering(E_FAIL);
   CHECK(pass_open() == false);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(pass_state()->pending->count == 0);
   d3d12_fake_backend_fail_cmd_begin_rendering(S_OK);
   close_list();
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   CHECK(cmd_count("cmd:barrier") == 0);
   CHECK(cmd_count("cmd:cmdbuf_end") == 1);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   end_recording();
}

/* 从 base 起第 nth（从 0 起）个名为 name 的步骤的下标；没有时返回 -1。 */
static int
step_find(int base, const char *name, int nth)
{
   int i;

   for (i = base; i < d3d12_fake_backend_step_count(); i++) {
      const char *step = d3d12_fake_backend_step(i);

      if (step != NULL && strcmp(step, name) == 0) {
         if (nth == 0)
            return i;
         nth--;
      }
   }
   return -1;
}

/* 遮挡查询跨两个渲染通道：开通道时开始一段、通道将关时结束这一段，再开通道时
 * 另取一个槽成为新的一段，EndQuery 结束第二段，关闭时把两段汇集进堆的缓冲。
 * 核对后端的调用次序、两个段的槽、一次复制两个槽、上传的表与派发的组数。 */
static void
case_query_spans_passes(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   D3D12DDI_HQUERYHEAP hHeap;
   const struct d3d12_fake_backend_cmd_call *begin0, *begin1, *end0, *copy;
   const struct d3d12_fake_backend_cmd_call *update, *dispatch;
   const uint32_t *table;
   struct d3d12_device *dev;
   void *cmdbuf;
   int base;

   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   base = d3d12_fake_backend_step_count();
   capture_start();

   /* 开通道（第一次），同一绑定再请求一次不动；通道内开始查询，随后一次绘制（绘制
    * 前的开通道请求经"通道已开"钩子开第一段）。 */
   CHECK(pass_open() == true);
   CHECK(pass_open() == true);
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = occ_query_heap_mem;
   cl_table.pfnBeginQuery(list_handle(), hHeap, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   draw_once();

   /* 拷贝经公共解析结束通道：通道将关的钩子结束第一段。 */
   CHECK(d3d12_cmd_list_recording_target(list_handle(), "pfnCopyBufferRegion",
                                         &dev, &cmdbuf) == true);
   CHECK(pass_state()->open == false);

   /* 再开通道：查询另取一个槽、成为新的一段并开始，随后一次绘制。 */
   CHECK(pass_open() == true);
   CHECK(pass_open() == true);
   draw_once();
   cl_table.pfnEndQuery(list_handle(), hHeap, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);

   /* 关闭：结束最后一段所在的通道，再汇集两段，随后录全屏障并结束命令缓冲。 */
   close_list();
   capture_stop();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);

   /* 通道与查询的次序：开、开始段、结束段、关；再开、开始段、结束段、关。开头
    * 这一次取槽会在两者之间多记建查询池与整池复位两条，按四项的先后核对。 */
   {
      int open0 = step_find(base, "draw:begin_rendering", 0);
      int begin0_at = step_find(base, "cmd:begin_query", 0);
      int end0_at = step_find(base, "cmd:end_query", 0);
      int close0 = step_find(base, "draw:end_rendering", 0);
      int open1 = step_find(base, "draw:begin_rendering", 1);
      int begin1_at = step_find(base, "cmd:begin_query", 1);
      int end1_at = step_find(base, "cmd:end_query", 1);
      int close1 = step_find(base, "draw:end_rendering", 1);

      CHECK(open0 >= 0 && open0 < begin0_at);
      CHECK(begin0_at < end0_at && end0_at < close0);
      CHECK(close0 < open1 && open1 < begin1_at);
      CHECK(begin1_at < end1_at && end1_at < close1);
   }

   /* 两个段各占一个槽：第一段 0、第二段 1，同一个命令池的查询池；精确计数，
    * 复位交给命令池（reset 为假）。查询池在第一次取槽时建出并整池复位一次。 */
   CHECK(cmd_count("cmd:begin_query") == 2);
   CHECK(cmd_count("cmd:end_query") == 2);
   CHECK(cmd_count("cmd:query_pool_create") == 1);
   CHECK(cmd_count("cmd:query_pool_reset") == 1);
   begin0 = cmd_call_named("cmd:begin_query", 0);
   begin1 = cmd_call_named("cmd:begin_query", 1);
   end0 = cmd_call_named("cmd:end_query", 0);
   CHECK(begin0 != NULL && begin0->index == 0);
   CHECK(begin1 != NULL && begin1->index == 1);
   CHECK(begin0 != NULL && begin1 != NULL &&
         begin0->query_pool == begin1->query_pool &&
         begin0->query_pool != NULL);
   CHECK(begin0 != NULL && begin0->precise == true && begin0->reset == false);
   CHECK(end0 != NULL && end0->index == 0);
   CHECK(cmd_call_named("cmd:end_query", 1) != NULL &&
         cmd_call_named("cmd:end_query", 1)->index == 1);

   /* 关闭时汇集：同一池连续的槽合成一次复制（两个槽），随后上传表与派发，
    * 派发之前与之后各一次屏障，加关闭的全屏障共三次。 */
   CHECK(cmd_count("cmd:copy_query_results") == 1);
   copy = cmd_call_named("cmd:copy_query_results", 0);
   CHECK(copy != NULL && copy->first == 0 && copy->count == 2);
   CHECK(copy != NULL && copy->stride == 8);
   CHECK(copy != NULL && copy->query_pool == begin0->query_pool);
   CHECK(cmd_count("cmd:update_buffer") == 1);
   update = cmd_call_named("cmd:update_buffer", 0);
   CHECK(update != NULL && update->size == 16);
   /* 表里一项：目的下标 0、首个结果 0、结果个数 2、末字 0。宿主机上的表留在
    * 列表里，关闭返回后仍可读。 */
   table = update != NULL ? (const uint32_t *)update->data : NULL;
   CHECK(table != NULL);
   if (table != NULL)
      CHECK(table[0] == 0 && table[1] == 0 && table[2] == 2 && table[3] == 0);
   CHECK(cmd_count("cmd:dispatch") == 1);
   dispatch = cmd_call_named("cmd:dispatch", 0);
   CHECK(dispatch != NULL && dispatch->group[0] == 1 &&
         dispatch->group[1] == 1 && dispatch->group[2] == 1);
   /* 推常量按这一堆的字段数发：遮挡一项一个字段（推常量的第 8 个字是 1），
    * 表一项。 */
   CHECK(capture_push_count == 8u && capture_push_dwords[6] == 1u &&
         capture_push_dwords[7] == 1u);
   /* 两个通道结束后各一条附件写入屏障，加上表两侧的两条与关闭的全屏障。 */
   CHECK(cmd_count("cmd:barrier") == 5);
   CHECK(cmd_count("cmd:cmdbuf_end") == 1);
   end_recording();
}

/* 流输出统计查询跨两个渲染通道：开通道时开始一段、通道将关时结束这一段，再开
 * 通道时另取一个槽成为新的一段，EndQuery 结束第二段；关闭时两段合成一次复制
 * （步长 16）、上传一张一项的表（目的下标 0、首个结果 0、个数 2、末字 0）、
 * 派发一次，推常量的字段数为 2（流输出统计一项两个 64 位值）。 */
static void
case_so_query_spans_passes(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   D3D12DDI_HQUERYHEAP hHeap;
   const struct d3d12_fake_backend_cmd_call *begin0, *begin1, *end0, *copy;
   const struct d3d12_fake_backend_cmd_call *update, *dispatch;
   const uint32_t *table;
   struct d3d12_device *dev;
   void *cmdbuf;
   int base;

   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   base = d3d12_fake_backend_step_count();
   capture_start();

   /* 开通道，通道内开始下标 0 的 STREAM1 查询，随后一次绘制开第一段；拷贝结束
    * 通道时这一段随之结束。 */
   CHECK(pass_open() == true);
   CHECK(pass_open() == true);
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = so_query_heap_mem;
   cl_table.pfnBeginQuery(list_handle(), hHeap,
                          D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1, 0);
   draw_once();
   CHECK(d3d12_cmd_list_recording_target(list_handle(), "pfnCopyBufferRegion",
                                         &dev, &cmdbuf) == true);
   CHECK(pass_state()->open == false);

   /* 再开通道：查询另取一个槽、成为新的一段并开始，随后一次绘制。 */
   CHECK(pass_open() == true);
   CHECK(pass_open() == true);
   draw_once();
   cl_table.pfnEndQuery(list_handle(), hHeap,
                        D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1, 0);

   /* 关闭：结束最后一段所在的通道，再汇集两段，随后录全屏障并结束命令缓冲。 */
   close_list();
   capture_stop();
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);

   {
      int open0 = step_find(base, "draw:begin_rendering", 0);
      int begin0_at = step_find(base, "cmd:begin_query", 0);
      int end0_at = step_find(base, "cmd:end_query", 0);
      int close0 = step_find(base, "draw:end_rendering", 0);
      int open1 = step_find(base, "draw:begin_rendering", 1);
      int begin1_at = step_find(base, "cmd:begin_query", 1);
      int end1_at = step_find(base, "cmd:end_query", 1);
      int close1 = step_find(base, "draw:end_rendering", 1);

      CHECK(open0 >= 0 && open0 < begin0_at);
      CHECK(begin0_at < end0_at && end0_at < close0);
      CHECK(close0 < open1 && open1 < begin1_at);
      CHECK(begin1_at < end1_at && end1_at < close1);
   }

   /* 两个段各占流输出统计那一组池的一个槽；精确位与复位都为假，流号为 1。 */
   CHECK(cmd_count("cmd:begin_query") == 2);
   CHECK(cmd_count("cmd:end_query") == 2);
   CHECK(cmd_count("cmd:query_pool_create") == 1);
   CHECK(cmd_count("cmd:query_pool_reset") == 1);
   begin0 = cmd_call_named("cmd:begin_query", 0);
   begin1 = cmd_call_named("cmd:begin_query", 1);
   end0 = cmd_call_named("cmd:end_query", 0);
   CHECK(begin0 != NULL && begin0->index == 0);
   CHECK(begin1 != NULL && begin1->index == 1);
   CHECK(begin0 != NULL && begin1 != NULL &&
         begin0->query_pool == begin1->query_pool &&
         begin0->query_pool != NULL);
   CHECK(begin0 != NULL && begin0->stream == 1);
   CHECK(begin0 != NULL && begin0->precise == false && begin0->reset == false);
   CHECK(end0 != NULL && end0->index == 0 && end0->stream == 1);
   CHECK(cmd_call_named("cmd:end_query", 1) != NULL &&
         cmd_call_named("cmd:end_query", 1)->index == 1 &&
         cmd_call_named("cmd:end_query", 1)->stream == 1);
   /* 槽取自变换反馈那一组池。 */
   CHECK(cmd_call_named("cmd:query_pool_create", 0) != NULL &&
         cmd_call_named("cmd:query_pool_create", 0)->query_kind ==
            D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM);

   /* 关闭时汇集：两段合成一次复制（步长 16）、上传一张一项的表、派发一次
    * （推常量的字段数为 2），派发前后与关闭的全屏障共三次。 */
   CHECK(cmd_count("cmd:copy_query_results") == 1);
   copy = cmd_call_named("cmd:copy_query_results", 0);
   CHECK(copy != NULL && copy->first == 0 && copy->count == 2);
   CHECK(copy != NULL && copy->stride == 16);
   CHECK(copy != NULL && copy->query_pool == begin0->query_pool);
   CHECK(cmd_count("cmd:update_buffer") == 1);
   update = cmd_call_named("cmd:update_buffer", 0);
   CHECK(update != NULL && update->size == 16);
   table = update != NULL ? (const uint32_t *)update->data : NULL;
   CHECK(table != NULL);
   if (table != NULL)
      CHECK(table[0] == 0 && table[1] == 0 && table[2] == 2 && table[3] == 0);
   CHECK(cmd_count("cmd:dispatch") == 1);
   dispatch = cmd_call_named("cmd:dispatch", 0);
   CHECK(dispatch != NULL && dispatch->group[0] == 1 &&
         dispatch->group[1] == 1 && dispatch->group[2] == 1);
   CHECK(capture_push_count == 8u && capture_push_dwords[6] == 1u &&
         capture_push_dwords[7] == 2u);
   /* 同上：两个通道各一条附件写入屏障，表两侧两条，关闭一条。 */
   CHECK(cmd_count("cmd:barrier") == 5);
   CHECK(cmd_count("cmd:cmdbuf_end") == 1);
   end_recording();
}

/* ---- 立即执行的清除与挂起的延迟清除的次序 ---------------------------------- */

/* 经真表项 pfnClearRenderTargetView 清 RTV 堆第 index 条的视图。 */
static void
clear_rtv(uint32_t index, const float color[4], UINT num_rects,
          const D3D12DDI_RECT *rects)
{
   cl_table.pfnClearRenderTargetView(list_handle(), rtv_cpu_at(index), color,
                                     num_rects, rects);
}

/* 经真表项 pfnClearDepthStencilView 清 DSV 堆第 index 条的视图；flags 照
 * D3D12_CLEAR_FLAGS：1 清深度、2 清模板。 */
static void
clear_dsv(uint32_t index, UINT flags, float depth, UINT8 stencil,
          UINT num_rects, const D3D12DDI_RECT *rects)
{
   cl_table.pfnClearDepthStencilView(list_handle(), dsv_cpu_at(index), flags,
                                     depth, stencil, num_rects, rects);
}

/* 子串 a 在日志里出现且早于子串 b。 */
static int
sink_before(const char *a, const char *b)
{
   const char *pa = strstr(sink_buf, a);
   const char *pb = strstr(sink_buf, b);

   return pa != NULL && pb != NULL && pa < pb;
}

/* 立即执行的清除之前先兑现重叠子资源上挂起的延迟清除：
 *   1. 开发板实测（探针 draw_clear）：视图 0（64×64、mip 0、层 0 起 1 层、颜
 *      色）整视图清成底色被推迟，随后左上 (8,8)～(24,24) 清红、右下
 *      (40,40)～(56,56) 清绿。先兑现整视图清除（LOAD_OP_CLEAR 的小通道），再
 *      按 LOAD 开小通道清矩形；挂起数归 0；详细日志里"executed before an
 *      immediate clear"一行早于矩形清除行。
 *   2. 随后的矩形清除在另一资源的视图 8 上：视图 0 仍挂起（挂起数 1）。
 *   3. 同一资源 mip 0 挂起、矩形清除落在 mip 1（视图 1）：mip 0 仍挂起。
 *   4. DSV 0 只挂深度（0x2），矩形清除只清模板（0x4）：深度仍挂起；随后同时
 *      清深度与模板时先兑现深度。
 *   5. 挂起后接开渲染通道：照旧并入成 LOAD_OP_CLEAR，没有先兑现的行。
 *   6. 先兑现时后端开通道失败：列表进出错态、表清空、矩形清除不再录。
 * 另核纯判定 d3d12_cmd_pass_pending_overlaps 的五种输入。 */
static void
case_immediate_after_pending(void)
{
   /* 开发板实测的底色与两个矩形（探针 draw_clear 的清除值与矩形）。 */
   static const float base_color[4] = { 0.0f, 0.25f, 0.5f, 1.0f };
   static const float red[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
   static const float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
   static const D3D12DDI_RECT rect_tl = { 8, 8, 24, 24 };
   static const D3D12DDI_RECT rect_br = { 40, 40, 56, 56 };
   static const char executed_line[] =
      "executed before an immediate clear of the same subresources";
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   const struct d3d12_fake_backend_draw_call *call;
   struct d3d12_cmd_pass_clear v0, v1, v8, d0;
   char saved_verbose[16];
   DWORD saved_n;
   int base;

   saved_n = GetEnvironmentVariableA("RK_D3D12_VERBOSE", saved_verbose,
                                     sizeof(saved_verbose));

   /* 视图 8：另一张颜色纹理的 mip 0、层 0 起 1 层（与视图 0 不同资源）。 */
   write_rtv_res_at(8, rt2_res_mem, 0, 0, 1);

   /* 纯判定：同一视图同一面重叠；不同资源、不同 mip 不重叠；深度对模板不重
    * 叠，深度对深度加模板重叠；空记录不重叠。 */
   v0 = make_rtv_clear(0, base_color);
   v1 = make_rtv_clear(1, base_color);
   v8 = make_rtv_clear(8, base_color);
   d0 = make_dsv_clear(0, D3D12_IMAGE_ASPECT_DEPTH, 1.0f, 0);
   CHECK(d3d12_cmd_pass_pending_overlaps(&v0.rec, D3D12_IMAGE_ASPECT_COLOR,
                                         &v0.rec, D3D12_IMAGE_ASPECT_COLOR));
   CHECK(!d3d12_cmd_pass_pending_overlaps(&v0.rec, D3D12_IMAGE_ASPECT_COLOR,
                                          &v8.rec, D3D12_IMAGE_ASPECT_COLOR));
   CHECK(!d3d12_cmd_pass_pending_overlaps(&v0.rec, D3D12_IMAGE_ASPECT_COLOR,
                                          &v1.rec, D3D12_IMAGE_ASPECT_COLOR));
   CHECK(!d3d12_cmd_pass_pending_overlaps(&d0.rec, D3D12_IMAGE_ASPECT_DEPTH,
                                          &d0.rec,
                                          D3D12_IMAGE_ASPECT_STENCIL));
   CHECK(d3d12_cmd_pass_pending_overlaps(
      &d0.rec, D3D12_IMAGE_ASPECT_DEPTH, &d0.rec,
      D3D12_IMAGE_ASPECT_DEPTH | D3D12_IMAGE_ASPECT_STENCIL));
   CHECK(!d3d12_cmd_pass_pending_overlaps(NULL, D3D12_IMAGE_ASPECT_COLOR,
                                          &v0.rec, D3D12_IMAGE_ASPECT_COLOR));

   /* 1. 开发板实测的次序：整视图清底色、清左上红、清右下绿。 */
   prepare();
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   begin_recording();
   clear_rtv(0, base_color, 0, NULL);
   CHECK(pass_state()->pending != NULL && pass_state()->pending->count == 1);
   CHECK(pass_state()->pending->clears[0].rec.width == 64 &&
         pass_state()->pending->clears[0].rec.height == 64 &&
         pass_state()->pending->clears[0].rec.mip == 0 &&
         pass_state()->pending->clears[0].rec.base_layer == 0 &&
         pass_state()->pending->clears[0].rec.layer_count == 1 &&
         pass_state()->pending->clears[0].aspects == D3D12_IMAGE_ASPECT_COLOR);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   clear_rtv(0, red, 1, &rect_tl);
   CHECK(d3d12_fake_backend_draw_call_count() == 5);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->color_count == 1);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->color_clears[0][0] == 0.0f &&
         call->color_clears[0][1] == 0.25f &&
         call->color_clears[0][2] == 0.5f &&
         call->color_clears[0][3] == 1.0f);
   CHECK(call->area_width == 64 && call->area_height == 64);
   CHECK(strcmp(draw_name(1), "draw:end_rendering") == 0);
   call = d3d12_fake_backend_draw_call(2);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   call = d3d12_fake_backend_draw_call(3);
   CHECK(call != NULL && strcmp(call->name, "draw:clear_attachments") == 0);
   CHECK(call->rect_count == 1);
   CHECK(call->rects[0][0] == 8 && call->rects[0][1] == 8 &&
         call->rects[0][2] == 16 && call->rects[0][3] == 16);
   CHECK(call->clear_colors[0][0] == 1.0f && call->clear_colors[0][1] == 0.0f);
   CHECK(strcmp(draw_name(4), "draw:end_rendering") == 0);
   CHECK(pass_state()->pending->count == 0);
   CHECK(pass_state()->open == false);
   CHECK(sink_contains("pfnClearRenderTargetView: command list"));
   CHECK(sink_contains(executed_line));
   CHECK(sink_before(executed_line, "cleared with a single-attachment pass"));
   clear_rtv(0, green, 1, &rect_br);
   CHECK(d3d12_fake_backend_draw_call_count() == 8);
   CHECK(strcmp(draw_name(5), "draw:begin_rendering") == 0);
   call = d3d12_fake_backend_draw_call(6);
   CHECK(call != NULL && strcmp(call->name, "draw:clear_attachments") == 0);
   CHECK(call->rects[0][0] == 40 && call->rects[0][1] == 40 &&
         call->rects[0][2] == 16 && call->rects[0][3] == 16);
   CHECK(strcmp(draw_name(7), "draw:end_rendering") == 0);
   CHECK(draw_count("draw:begin_rendering") == 3);
   end_recording();

   /* 2. 矩形清除在另一资源的视图 8 上：视图 0 仍挂起，视图 8 仍然清。 */
   prepare();
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   begin_recording();
   clear_rtv(0, base_color, 0, NULL);
   clear_rtv(8, red, 1, &rect_tl);
   CHECK(d3d12_fake_backend_draw_call_count() == 3);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(strcmp(draw_name(1), "draw:clear_attachments") == 0);
   CHECK(strcmp(draw_name(2), "draw:end_rendering") == 0);
   CHECK(pass_state()->pending->count == 1);
   CHECK(memcmp(&pass_state()->pending->clears[0].rec, &v0.rec,
                sizeof(v0.rec)) == 0);
   CHECK(!sink_contains(executed_line));
   end_recording();

   /* 3. 同一资源 mip 0 挂起，矩形清除落在 mip 1：mip 0 仍挂起。 */
   prepare();
   begin_recording();
   clear_rtv(0, base_color, 0, NULL);
   clear_rtv(1, red, 1, &rect_tl);
   CHECK(d3d12_fake_backend_draw_call_count() == 3);
   CHECK(draw_count("draw:clear_attachments") == 1);
   CHECK(pass_state()->pending->count == 1);
   CHECK(pass_state()->pending->clears[0].rec.mip == 0);
   end_recording();

   /* 4. DSV 0 只挂深度，矩形清除只清模板：不重叠，深度仍挂起；再同时清深度
    *    与模板：先兑现深度（只挂深度一面、LOAD_OP_CLEAR 0.5），再按 LOAD 开
    *    小通道清两面。 */
   prepare();
   begin_recording();
   clear_dsv(0, 1u, 0.5f, 0, 0, NULL);
   CHECK(pass_state()->pending != NULL && pass_state()->pending->count == 1);
   CHECK(pass_state()->pending->clears[0].aspects == D3D12_IMAGE_ASPECT_DEPTH);
   clear_dsv(0, 2u, 0.0f, 7, 1, &rect_tl);
   CHECK(d3d12_fake_backend_draw_call_count() == 3);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->depth_attach == false && call->stencil_attach == true);
   CHECK(call->stencil_load_op == D3D12_DRAW_LOAD_OP_LOAD);
   call = d3d12_fake_backend_draw_call(1);
   CHECK(call != NULL && strcmp(call->name, "draw:clear_attachments") == 0);
   CHECK(call->aspects[0] == D3D12_IMAGE_ASPECT_STENCIL);
   CHECK(pass_state()->pending->count == 1);
   CHECK(pass_state()->pending->clears[0].aspects == D3D12_IMAGE_ASPECT_DEPTH);
   base = d3d12_fake_backend_draw_call_count();
   clear_dsv(0, 3u, 1.0f, 3, 1, &rect_tl);
   CHECK(d3d12_fake_backend_draw_call_count() == base + 5);
   call = d3d12_fake_backend_draw_call(base);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->depth_attach == true && call->stencil_attach == false);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->depth_clear == 0.5f);
   CHECK(strcmp(draw_name(base + 1), "draw:end_rendering") == 0);
   call = d3d12_fake_backend_draw_call(base + 2);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->depth_load_op == D3D12_DRAW_LOAD_OP_LOAD &&
         call->stencil_load_op == D3D12_DRAW_LOAD_OP_LOAD);
   call = d3d12_fake_backend_draw_call(base + 3);
   CHECK(call != NULL && strcmp(call->name, "draw:clear_attachments") == 0);
   CHECK(call->aspects[0] ==
         (D3D12_IMAGE_ASPECT_DEPTH | D3D12_IMAGE_ASPECT_STENCIL));
   CHECK(strcmp(draw_name(base + 4), "draw:end_rendering") == 0);
   CHECK(pass_state()->pending->count == 0);
   end_recording();

   /* 5. 挂起后接开渲染通道：并入成 LOAD_OP_CLEAR，没有先兑现的行。 */
   prepare();
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   begin_recording();
   clear_rtv(0, base_color, 0, NULL);
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open() == true);
   CHECK(d3d12_fake_backend_draw_call_count() == 1);
   call = d3d12_fake_backend_draw_call(0);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->color_load_ops[0] == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(call->color_clears[0][1] == 0.25f);
   CHECK(pass_state()->pending->count == 0);
   CHECK(sink_contains("merged into the pass as LOAD_OP_CLEAR"));
   CHECK(!sink_contains(executed_line));
   end_recording();

   /* 6. 先兑现时后端开通道失败：列表进出错态、表清空，矩形清除不再录。 */
   prepare();
   begin_recording();
   clear_rtv(0, base_color, 0, NULL);
   d3d12_fake_backend_fail_cmd_begin_rendering(E_FAIL);
   clear_rtv(0, red, 1, &rect_tl);
   d3d12_fake_backend_fail_cmd_begin_rendering(S_OK);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(pass_state()->pending->count == 0);
   CHECK(draw_count("draw:clear_attachments") == 0);
   CHECK(sink_contains("the deferred clear is not executed"));
   end_recording();

   if (saved_n > 0 && saved_n < sizeof(saved_verbose))
      SetEnvironmentVariableA("RK_D3D12_VERBOSE", saved_verbose);
   else
      SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);
   sink_reset();
}

/* 通道将关的流输出钩子：变换反馈活动时结束在遮挡查询的结束与结束通道之前，
 * 结束交回的是开始时的计数缓冲；没有活动时总表里没有变换反馈的记录（与当前实现逐条一致）。变换反馈在这里直接置成活动：完整的开始与结束路径由绘制一侧的用例
 * 覆盖，本用例只核对钩子的次序与参数。 */
static void
case_stream_output_pass_close(void)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   D3D12DDI_HQUERYHEAP hHeap;
   struct d3d12_cmd_so_state *so;
   const struct d3d12_fake_backend_cmd_call *end;
   struct d3d12_device *dev;
   void *cmdbuf;
   int base;
   int end_xfb_at, end_query_at, close_at;

   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open() == true);
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = occ_query_heap_mem;
   cl_table.pfnBeginQuery(list_handle(), hHeap, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   draw_once();

   /* 活动的变换反馈：槽 0 带一个计数缓冲（句柄与偏移由用例给，后端记录逐项
    * 核对），其余三个槽不带。这条列表没有设过捕获窗口，状态在这里按需建出。 */
   so = d3d12_cmd_list_so_state_allocate(list_handle());
   CHECK(so != NULL);
   if (so == NULL) {
      end_recording();
      return;
   }
   memset(so, 0, sizeof(*so));
   so->slots[0].counter = (void *)&so_counter_object;
   so->slots[0].counter_offset = 64;
   so->active_counters[0] = so->slots[0].counter;
   so->active_counter_offsets[0] = 64;
   so->active = true;

   /* 拷贝经公共解析结束通道：流输出的钩子排在遮挡查询的钩子之前。 */
   base = d3d12_fake_backend_step_count();
   CHECK(d3d12_cmd_list_recording_target(list_handle(), "pfnCopyBufferRegion",
                                         &dev, &cmdbuf) == true);
   CHECK(pass_state()->open == false);
   end_xfb_at = step_find(base, "cmd:end_xfb", 0);
   end_query_at = step_find(base, "cmd:end_query", 0);
   close_at = step_find(base, "draw:end_rendering", 0);
   CHECK(end_xfb_at >= 0 && end_query_at >= 0 && close_at >= 0);
   CHECK(end_xfb_at < end_query_at && end_query_at < close_at);
   CHECK(!so->active);
   end = cmd_call_named("cmd:end_xfb", 0);
   CHECK(end != NULL && end->cmdbuf == cmdbuf);
   CHECK(end != NULL && end->xfb_slots[0] == (void *)&so_counter_object &&
         end->xfb_offsets[0] == 64);
   CHECK(end != NULL && end->xfb_slots[1] == NULL);
   CHECK(cmd_count("cmd:end_xfb") == 1);

   /* 通道已关：关闭不再结束一次。 */
   close_list();
   CHECK(cmd_count("cmd:end_xfb") == 1);
   end_recording();

   /* 没有活动的变换反馈：同一条路总表里没有变换反馈的记录。 */
   prepare();
   begin_recording();
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open() == true);
   cl_table.pfnBeginQuery(list_handle(), hHeap, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   draw_once();
   base = d3d12_fake_backend_step_count();
   CHECK(d3d12_cmd_list_recording_target(list_handle(), "pfnCopyBufferRegion",
                                         &dev, &cmdbuf) == true);
   CHECK(step_find(base, "cmd:end_xfb", 0) < 0);
   CHECK(cmd_count("cmd:end_xfb") == 0);
   CHECK(cmd_count("cmd:end_query") == 1);
   close_list();
   end_recording();
   sink_reset();
}

/* ---- 通道结束之后的附件写入屏障 ------------------------------------------ */

static void
case_end_sync(void)
{
   /* 开发板实测（D3D9On12 深度偏移相，256×256 的渲染目标）：ClearDepthStencilView
    * 清深度与模板（ClearFlags=3，深度 1.0、模板 0），带一个覆盖整幅的矩形；随后
    * 的绘制按同一 DSV 开通道。矩形按开发板实测原样取 (0,0)～(256,256)；本套件
    * 共用的深度纹理是 64×64，矩形按该 mip 求交后正好覆盖整幅（求交见
    * d3d12_draw_rules.h 的 d3d12_draw_clear_rect_clip）。 */
   static const D3D12DDI_RECT whole_rect = { 0, 0, 256, 256 };
   struct d3d12_cmd_rt_targets targets;
   struct d3d12_cmd_pass_end_sync sync;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE rts[1];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv;
   const struct d3d12_fake_backend_draw_call *call;
   const struct d3d12_cmd_pass_end_sync zero = { 0, 0, 0, 0 };
   int barriers_at;
   int draws_at;
   int errors_at;

   /* 1. 纯判定。 */
   memset(&sync, 0xff, sizeof(sync));
   CHECK(!d3d12_cmd_pass_end_sync_masks(NULL, &sync));
   CHECK(memcmp(&sync, &zero, sizeof(sync)) == 0);
   memset(&targets, 0, sizeof(targets));
   CHECK(!d3d12_cmd_pass_end_sync_masks(&targets, &sync));
   /* 颜色槽数不为 0 但视图都是 0（空槽）：不算颜色附件。 */
   targets.rt_count = 2;
   CHECK(!d3d12_cmd_pass_end_sync_masks(&targets, &sync));
   /* 第 1 槽为空、第 2 槽有视图：算颜色附件。 */
   targets.rt[1].view = 0x1234;
   CHECK(d3d12_cmd_pass_end_sync_masks(&targets, &sync));
   CHECK(sync.src_stages == END_SYNC_COLOR_STAGES &&
         sync.dst_stages == END_SYNC_COLOR_STAGES &&
         sync.src_access == END_SYNC_COLOR_SRC_ACCESS &&
         sync.dst_access == END_SYNC_COLOR_DST_ACCESS);
   /* 只有深度模板；has_dsv 为真而视图为 0 不算。 */
   memset(&targets, 0, sizeof(targets));
   targets.has_dsv = true;
   CHECK(!d3d12_cmd_pass_end_sync_masks(&targets, &sync));
   targets.dsv.view = 0x5678;
   CHECK(d3d12_cmd_pass_end_sync_masks(&targets, &sync));
   CHECK(sync.src_stages == END_SYNC_DS_STAGES &&
         sync.dst_stages == END_SYNC_DS_STAGES &&
         sync.src_access == END_SYNC_DS_SRC_ACCESS &&
         sync.dst_access == END_SYNC_DS_DST_ACCESS);
   /* 两者都有。 */
   targets.rt_count = 1;
   targets.rt[0].view = 0x1234;
   CHECK(d3d12_cmd_pass_end_sync_masks(&targets, &sync));
   CHECK(sync.src_stages == (END_SYNC_COLOR_STAGES | END_SYNC_DS_STAGES) &&
         sync.dst_stages == (END_SYNC_COLOR_STAGES | END_SYNC_DS_STAGES) &&
         sync.src_access ==
            (END_SYNC_COLOR_SRC_ACCESS | END_SYNC_DS_SRC_ACCESS) &&
         sync.dst_access ==
            (END_SYNC_COLOR_DST_ACCESS | END_SYNC_DS_DST_ACCESS));

   /* 2. 开发板实测的次序：带整幅矩形的深度模板清除，接着按同一 DSV 绘制。 */
   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   dsv = dsv_cpu_at(0);
   om_set(1, rts, FALSE, &dsv);
   barriers_at = cmd_count("cmd:barrier");
   draws_at = d3d12_fake_backend_draw_call_count();
   clear_dsv(0, 3, 1.0f, 0, 1, &whole_rect);
   CHECK(d3d12_fake_backend_draw_call_count() == draws_at + 3);
   CHECK(strcmp(draw_name(draws_at), "draw:begin_rendering") == 0);
   call = d3d12_fake_backend_draw_call(draws_at);
   CHECK(call != NULL && call->color_count == 0 &&
         call->depth_load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(strcmp(draw_name(draws_at + 1), "draw:clear_attachments") == 0);
   call = d3d12_fake_backend_draw_call(draws_at + 1);
   CHECK(call != NULL && call->rect_count == 1 && call->rects[0][0] == 0 &&
         call->rects[0][1] == 0 && call->rects[0][2] == 64 &&
         call->rects[0][3] == 64);
   CHECK(strcmp(draw_name(draws_at + 2), "draw:end_rendering") == 0);
   /* 小通道只挂深度模板：结束后一条深度模板的屏障。 */
   CHECK(cmd_count("cmd:barrier") == barriers_at + 1);
   CHECK(barrier_is(cmd_call_named("cmd:barrier", barriers_at),
                    END_SYNC_DS_STAGES, END_SYNC_DS_SRC_ACCESS,
                    END_SYNC_DS_DST_ACCESS));
   /* 绘制的通道开在屏障之后：开通道请求不再录屏障，后端收到 LOAD 的深度。 */
   CHECK(pass_open());
   CHECK(cmd_count("cmd:barrier") == barriers_at + 1);
   call = d3d12_fake_backend_draw_call(d3d12_fake_backend_draw_call_count() -
                                       1);
   CHECK(call != NULL && strcmp(call->name, "draw:begin_rendering") == 0);
   CHECK(call->color_count == 1 && call->depth_attach == true &&
         call->depth_load_op == D3D12_DRAW_LOAD_OP_LOAD);
   /* 绘制的通道结束：颜色与深度模板两组。 */
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));
   CHECK(cmd_count("cmd:barrier") == barriers_at + 2);
   CHECK(barrier_is(cmd_call_named("cmd:barrier", barriers_at + 1),
                    END_SYNC_COLOR_STAGES | END_SYNC_DS_STAGES,
                    END_SYNC_COLOR_SRC_ACCESS | END_SYNC_DS_SRC_ACCESS,
                    END_SYNC_COLOR_DST_ACCESS | END_SYNC_DS_DST_ACCESS));
   end_recording();

   /* 3. 无附件的通道结束不录屏障。 */
   prepare();
   begin_recording();
   om_set(0, NULL, FALSE, NULL);
   CHECK(pass_open());
   barriers_at = cmd_count("cmd:barrier");
   CHECK(d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                            acquired_cmdbuf()));
   CHECK(cmd_count("cmd:barrier") == barriers_at);
   end_recording();

   /* 4. 屏障失败：结束回假、通道已关、列表进出错态并报一次，原因行写出掩码。 */
   prepare();
   begin_recording();
   rts[0] = rtv_cpu_at(0);
   om_set(1, rts, FALSE, NULL);
   CHECK(pass_open());
   errors_at = d3d12_fake_rt_cmdlist_count(&rt);
   d3d12_fake_backend_fail_cmd_barrier(E_OUTOFMEMORY);
   CHECK(!d3d12_cmd_pass_end(pass_state(), list_handle(), &dev_mem,
                             acquired_cmdbuf()));
   d3d12_fake_backend_fail_cmd_barrier(S_OK);
   CHECK(pass_state()->open == false);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == errors_at + 1);
   CHECK(sink_contains("backend cmd_barrier returned HRESULT 0x8007000e for "
                       "the attachment writes of the ended rendering pass "
                       "(stages 0x400->0x400, access 0x100->0x180)"));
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
            d32_heap_mem, d32_res_mem,
            target_texture_desc(DXGI_FORMAT_D32_FLOAT,
                                D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) ==
         S_OK);
   /* 第二张颜色纹理：立即清除落在另一资源上的用例用。 */
   CHECK(create_target_texture(
            rt2_heap_mem, rt2_res_mem,
            target_texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM,
                                D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)) ==
         S_OK);
   CHECK(create_target_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, RTV_HEAP_COUNT,
                            &rtv_mem) == S_OK);
   CHECK(create_target_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV, DSV_HEAP_COUNT,
                            &dsv_mem) == S_OK);
   /* 时间戳、遮挡与流输出统计三类查询堆：建堆时驱动映射背后的内联缓冲并清零，
    * 假后端只在可写映射打开时交回真实内存。 */
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_query_heap() == S_OK);
   CHECK(create_occlusion_query_heap() == S_OK);
   CHECK(create_so_query_heap() == S_OK);
   d3d12_fake_backend_set_writable_mapping(0);

   /* 用例共用的视图：mip 0、1、2 各一个一层视图（宽高 64、32、16），一个两层
    * 视图；D24S8 的非只读与只读 DSV 各一个，D32_FLOAT 的一个。 */
   prepare();
   write_rtv_at(0, 0, 0, 1);
   rtv_view_handle = last_created_view();
   write_rtv_at(1, 1, 0, 1);
   write_rtv_at(2, 2, 0, 1);
   write_rtv_at(3, 0, 0, 2);
   write_dsv_at(0, ds_res_mem, DXGI_FORMAT_D24_UNORM_S8_UINT, 0);
   dsv_view_handle = last_created_view();
   write_dsv_at(1, ds_res_mem, DXGI_FORMAT_D24_UNORM_S8_UINT, 1);
   write_dsv_at(2, d32_res_mem, DXGI_FORMAT_D32_FLOAT, 0);

   case_accessors();
   case_open_twice();
   case_same_binding();
   case_view_mask();
   case_changed_binding();
   case_forced_split_sequence();
   case_forced_adopt_before_draw();
   case_forced_explicit_no_split();
   case_forced_zero_only();
   case_area_minimum();
   case_dsv_planes();
   case_no_attachments();
   case_no_attachment_draw_layers();
   case_explicit_no_attachment_layers();
   case_explicit_attachment_layers();
   case_resolutions_end();
   case_reset_pass();
   case_begin_failure();
   case_pending_clears();
   case_pending_merge();
   case_query_spans_passes();
   case_so_query_spans_passes();
   case_stream_output_pass_close();
   case_immediate_after_pending();
   case_end_sync();

   destroy_so_query_heap();
   destroy_occlusion_query_heap();
   destroy_query_heap();
   destroy_target_heap(dsv_mem);
   destroy_target_heap(rtv_mem);
   destroy_target_texture(rt2_heap_mem, rt2_res_mem);
   destroy_target_texture(d32_heap_mem, d32_res_mem);
   destroy_target_texture(ds_heap_mem, ds_res_mem);
   destroy_target_texture(rt_heap_mem, rt_res_mem);

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0, shaders=0, pipeline states=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_cmd_pass_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
