/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Bundle 命令包的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约
 * 定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_command_lists 装进设备核心表与命令列表表之后调用，
 * 与运行时走的是同一条路：pfnCreateCommandPool、pfnCreateCommandRecorder、
 * pfnCommandRecorderSetCommandPoolAsTarget、pfnCreateCommandList、
 * pfnResetCommandList、pfnCloseCommandList 与 pfnDestroyCommandList。设备用假
 * 后端与假运行时建出；列表对象经 d3d12_cmd_list_bundle_rw 取出内嵌的命令包对
 * 象，直接调 d3d12_cmd_bundle.h 的追加、遍历、复位与销毁。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 建 Bundle 分配器与 Bundle 列表（探针 draw_bundle_create 的次序：分配器、
 *      列表、复位、关闭），都成功；复位之后列表处于录制中；后端没有收到建命令
 *      缓冲的调用；四行关键行（bundle create、set pool、reset、close）都有。
 *   2. 追加 1000 个大小不等的命令包再遍历：次序与追加相同、内容逐字节相同，
 *      块数随追加增长；长度不同的包跨块、比一块大的包单独占一块。
 *   3. 关闭、复位之后再追加 3 个：块数不变（块保留）、遍历只得到新追加的 3 个。
 *   4. 出错态：录制中报一次后端失败，Bundle 进入出错态、追加被拒；关闭进入已
 *      关闭态、closed 保持假；之后仍然复位并重新追加（与直接列表的规则相同）。
 *   5. 销毁：释放的块数等于建立的块数，块链清空。
 *   6. 命令包接口的拒绝：参数为空、长度非 0 而没有数据、已关闭态追加。
 *   7. Bundle 上允许的调用（单测设想的六次：设管线状态、设图形根签名、4 个根
 *      常量、拓扑、2 个顶点缓冲视图、一次绘制；不是探针的调用：探针在
 *      `draw_bundle` 的 Bundle 里只录 4 次，另 2 个包由运行时录）录成 6 个命令
 *      包，类型与次序相同、参数是副本，后端没有收到任何录制调用。
 *   8. 派发与间接执行录成 2 个命令包，参数逐字节相同。
 *   9. Bundle 上不允许的入口（设渲染目标、视口、裁剪框、一种清除）：不录包，
 *      每种入口各写一次原因。
 *  10. 包长 32 位回绕：长度接近 4 GiB 的包被拒、写原因，不留半包。
 *  11. 重放（pfnExecuteBundle，命令列表表下标 15）：同一 Bundle 在直接列表上
 *      执行两次，后端收到的调用次序与把录制时的六次调用（运行时录的两次在前）
 *      直接做两遍相同（两遍
 *      之间没有多余调用）；同一个 Bundle 换一张直接列表执行，次序与第一次相同；
 *      Bundle 本身不变（包数不变，可以再执行）。直接列表先设根签名与根常量再执
 *      行设了管线状态、拓扑与绘制的 Bundle，绘制用到调用方的根签名与常量：换成另一个根
 *      签名时绘制被拒（原因行是根签名摘要不符），换成管线状态声明的那个时仍然
 *      绘制。执行设了新管线状态的 Bundle 之后，直接列表再绘制用 Bundle 设的管
 *      线状态（状态留在调用方）。Bundle 里录一个绘制签名、不带计数的间接执行，
 *      在直接列表上重放后录到同一次的间接绘制（字段是录进 Bundle 的取值）。在
 *      Bundle 上调 ExecuteBundle、执行还在录制中
 *      的 Bundle：都不重放、各写一次原因。Bundle 里设的描述符堆与调用方的堆不
 *      同：写一行原因、跳过这一条，堆状态不动。
 *  12. 三个动态状态的命令包：Bundle 里录设管线状态、正反两面的模板参考值、深度
 *      偏移、条带切断、拓扑与一次带索引绘制，录成 6 个命令包、后端没有收到录制
 *      调用；重放的那次绘制用 Bundle 设的三项（参考值 1/2、深度偏移 5.0、条带切
 *      断使 16 位索引的三角带打开重启）；执行之后调用方列表的状态留着这三项，
 *      再画一次不重发（命令缓冲里已是 Bundle 设的值）。
 *  13. 开发板实测的序列（探针 `-x12` 的 `opt_bundle`）：Bundle 里是运行时录的
 *      设缺省初始管线状态、拓扑未定义两个包与应用录的深度偏移 (-1000, 0, 0)；
 *      调用方按实测的次序设状态、执行、绘制。执行之后调用方的管线状态是缺省初
 *      始的那一份、拓扑未定义、深度偏移记为设过；绘制按"拓扑未设"跳过，后端没
 *      有绘制调用。调用方再设管线状态并设拓扑后绘制，深度偏移回到管线状态的值。
 *  14. 三个动态状态带出到调用方：Bundle 里只设管线状态与三项、不绘制；执行后调
 *      用方做带索引绘制，后端收到 Bundle 设的三项；再画不重发；调用方再设管线
 *      状态后深度偏移与图元重启按管线状态取、参考值不变。条带切断的全部枚举值
 *      与表外值、模板参考值的边界值、深度偏移的特殊浮点值各录进 Bundle 执行一
 *      遍，逐值核对调用方的状态与后端收到的值。
 *  15. 探针 `opt_bundle` 现行的序列：Bundle 里先是运行时录的设初始管线状态与
 *      拓扑未定义两个包，再是应用录的设管线状态、拓扑、顶点缓冲、深度偏移与一
 *      次绘制，共 7 个包；包内那次绘制就带上深度偏移；执行后调用方不再设任何状
 *      态再画一次，同样画出、不重发。
 *  16. 视图实例掩码：Bundle 不继承调用方的掩码，没有设掩码的 Bundle 里的绘制选
 *      不出视图、跳过，执行之后调用方的掩码是 0（不恢复执行之前的值），调用方
 *      接着画也跳过；Bundle 里设了掩码时里面的绘制按它选视图，执行之后留在调
 *      用方。
 *  17. 深度范围双向继承：调用方设的 (0.1, 0.2) 在不设界限的 Bundle 里的绘制前
 *      下发；另一个 Bundle 设的 (0.3, 0.4) 在执行后留在调用方，下一次直接绘制
 *      下发这两个值。用例局部建 D24 纹理与 DSV，核对真实绑定下的原值。
 *  18. 光线追踪的两项（pfnSetPipelineState1 与 pfnDispatchRays）：Bundle 上录成三
 *      个命令包（设光追管线状态、光追派发、一个句柄为空的设光追管线状态），参数
 *      与 DDI 结构逐字节相同、后端没有收到录制调用；关闭之后在直接列表上重放，
 *      写出的原因行与直接在列表上做同样三次调用逐字相同，后端收到的调用条数也相
 *      同（两侧都是零条：句柄指向的对象没有建成），当前管线状态两侧都还是空的。
 *
 * 输入说明：开发板实测的命令包内容与重放见用例 7、13 与探针 `draw_bundle`（应用
 * 的 4 次调用加运行时在 Bundle 开头录的 2 个包，共 6 个包；运行时的两个包是设初
 * 始管线状态与拓扑未定义，每张 Bundle 都录，与应用自己录了什么无关）。那一份初
 * 始管线状态取自开发板实测：只有顶点段（没有输入、只输出 SV_Position），没有像
 * 素着色器、没有输入布局与渲染目标，根签名是空的，SampleMask 为 0，拓扑类型是
 * 三角形；光栅化开裁剪（`ScissorEnable` 为 1），深度模板状态两面都是 KEEP、KEEP、
 * KEEP、ALWAYS。假运行时不录这两个包，用例 7、13、15 按原样把它们录进 Bundle。
 * 两面参考值与条带切断在 Bundle 里按枚举的全部取值加表外值各
 * 输入一遍；深度偏移输入开发板实测的 (-1000, 0, 0) 与特殊浮点值。`Type`、
 * `QueueFlags`、四个值一类的取值按 SDK 头文件的边界值输入。命令包的长度与内容
 * 按开发板探针会用到的形态取值：4 个根常量（16 字节）、2 个顶点缓冲视图、一次
 * 绘制（4 个 32 位参数）。重放用例的图形对象（缓冲、根签名、着色器、状态对象与
 * 管线状态）按开发板探针 `draw_bundle` 的取值建：一个 R8G8B8A8_UNORM 渲染目标、
 * 三角形拓扑、两元素的输入布局（槽 0）、地址堆起点 0x102000000。除用例 17 为
 * 深度范围断言局部建 D24 纹理与 DSV 外，建渲染目标与描述符不在这些用例里：被测
 * 的是重放之后调用方的状态与交给后端的调用。
 */
// 文档：D12-DRAW-BNDL

#include "d3d12_adapter.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_cmd_bundle.h"
#include "d3d12_cmd_draw.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_root.h"
#include "d3d12_caps.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_element_layout.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_format_support.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_policy.h"
#include "d3d12_resource.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_state_objects.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_cmd_list_test.c 同一
 * 写法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12cmdbundletest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* 把收集的日志去掉每行行首的时刻（"HH:MM:SS.mmm "，13 个字符）写进 dst。两遍调用的
 * 日志逐行比较时用：两遍之间跨过一个毫秒边界时，只有时刻不同。dst 至少与 src 一样大。 */
static void
sink_strip_times(char *dst, const char *src)
{
   while (*src != '\0') {
      const char *eol = strchr(src, '\n');
      size_t n = eol != NULL ? (size_t)(eol - src) + 1 : strlen(src);

      if (n > 13 && src[2] == ':' && src[5] == ':' && src[8] == '.' &&
          src[12] == ' ') {
         src += 13;
         n -= 13;
      }
      memcpy(dst, src, n);
      dst += n;
      src += n;
   }
   *dst = '\0';
}

/* 一段文本在收集的日志里出现的次数（"同一原因只写第一次"的核对用）。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int count = 0;
   size_t n = strlen(sub);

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
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_fill_target;
static D3D12DDIARG_OPENADAPTER open_args;

/* 填表时交给 pfnFillDDITable 的运行时表句柄哨兵；选表回调收到的应是它。 */
#define TEST_TABLE_HANDLE ((void *)0xA11CE5u)

/* 运行时给的池、录制器与列表私有内存。列表对象内嵌根参数的三份状态与命令包对
 * 象，按 320 个 uint64_t 给足并核对够用。 */
#define LIST_MEM_U64 320
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[LIST_MEM_U64];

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

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();

   memset(&open_args, 0, sizeof(open_args));
   if (FAILED(d3d12_fake_rt_open(&rt, &open_args))) {
      fprintf(stderr, "FAIL: cannot open the test adapter\n");
      fails++;
      return;
   }

   memset(&hrt_table, 0, sizeof(hrt_table));
   hrt_table.handle = TEST_TABLE_HANDLE;
   if (FAILED(rt.funcs.pfnFillDDITable(
                 open_args.hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
                 &cl_fill_target, sizeof(cl_fill_target), 0, hrt_table))) {
      fprintf(stderr, "FAIL: cannot fill the command list table\n");
      fails++;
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
   /* 重放用例要建缓冲、根签名、着色器与管线状态：四个区一并装上（与
    * d3d12_cmd_draw_test.c 同一做法）。 */
   d3d12_ddi_area_memory(&table_list);
   d3d12_ddi_area_descriptors(&table_list);
   d3d12_ddi_area_pipelines(&table_list);
   d3d12_ddi_area_root_signature(&table_list);
   d3d12_ddi_area_textures(&table_list);
   d3d12_ddi_area_command_lists(&table_list);
   /* 间接执行在另一个区（下标 16）：本用例要经命令列表表调 pfnExecuteIndirect，
    * 不填表时它保持清空（不是桩）。 */
   d3d12_ddi_area_indirect(&table_list);
}

/* ---- 重放用例的图形对象 ----------------------------------------------------

 * 重放要把 Bundle 里的绘制真的录进直接列表，绘制一侧的每一道核对都要过：一份
 * 建出的图形管线状态、与它同摘要的根签名、一根登记过地址的缓冲与一个视口。
 * 与 d3d12_cmd_draw_test.c 的同一组对象同形（那里逐项核对过绘制的刷新次序），
 * 这里只保留重放要用的部分：一个 R8G8B8A8_UNORM 渲染目标、单采样、三角形拓扑、
 * 两元素的输入布局（槽 0）。
 */

/* 开发板实测的地址堆起点（与 d3d12_cmd_draw_test.c 同一取值）：缓冲建成时把
 * [address, address+65536) 登记进设备的地址查找表，顶点缓冲视图的地址按它换算。 */
#define TEST_GPU_ADDRESS 0x102000000ull
#define TEST_BUFFER_SIZE 65536u

static uint64_t heap_mem[128];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t res_mem[96];
static const D3D12DDI_CLEAR_VALUES buffer_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

static HRESULT
create_buffer(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, sizeof(heap_mem));
   memset(res_mem, 0, sizeof(res_mem));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = TEST_BUFFER_SIZE;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = TEST_BUFFER_SIZE;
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
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)(uintptr_t)0x40000741u;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &desc, &buffer_clear_values,
      session, hResource);
}

static void
destroy_buffer(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = res_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 根签名：一个根常量参数、四个双字（重放用的根常量包按它上传）。空的那一份
 * 给"调用方的根签名被用到"的用例（摘要与管线状态不符，绘制被拒）。 */
static D3D12DDI_ROOT_PARAMETER_0013 rs_param[1];
static unsigned char *gfx_rs_mem;
static unsigned char *gfx_rs_empty_mem;

static unsigned char *
create_root_signature_mem(unsigned dwords)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HROOTSIGNATURE h;
   unsigned char *mem;
   SIZE_T bytes;

   memset(rs_param, 0, sizeof(rs_param));
   rs_param[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   rs_param[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   rs_param[0].Constants.ShaderRegister = 0;
   rs_param[0].Constants.Num32BitValues = dwords;

   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = dwords > 0 ? 1 : 0;
   rs.pRootParameters = dwords > 0 ? rs_param : NULL;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;
   bytes = d3d12_root_signature_calc_private_size(make_device(), &args);
   CHECK(bytes > 0);
   mem = (unsigned char *)calloc(1, bytes == 0 ? 1 : bytes);
   CHECK(mem != NULL);
   if (mem == NULL)
      return NULL;
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   CHECK(d3d12_root_signature_create(make_device(), &args, h) == S_OK);
   return mem;
}

static void
destroy_root_signature_mem(unsigned char *mem)
{
   D3D12DDI_HROOTSIGNATURE h;

   if (mem == NULL)
      return;
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   d3d12_root_signature_destroy(make_device(), h);
   free(mem);
}

/* 两段着色器与四个状态对象、一个输入布局、三份管线状态（第二份给"状态留在
 * 调用方"的用例：执行 Bundle 之后直接列表的绘制用它；第三份带流输出）。 */
static _Alignas(16) unsigned char gfx_blend_mem[1024];
static _Alignas(16) unsigned char gfx_ds_mem[1024];
static _Alignas(16) unsigned char gfx_raster_mem[1024];
static _Alignas(16) unsigned char gfx_layout_mem[4096];
static _Alignas(8) unsigned char gfx_vs_mem[8192];
static _Alignas(8) unsigned char gfx_ps_mem[8192];
static _Alignas(8) unsigned char gfx_so_mem[8192];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 gfx_vs_out[1];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 gfx_pos_in[2];
static D3D12DDIARG_INPUT_ELEMENT_DESC gfx_elements[2];
static D3D12DDI_HBLENDSTATE gfx_blend;
static D3D12DDI_HDEPTHSTENCILSTATE gfx_ds;
static D3D12DDI_HRASTERIZERSTATE gfx_raster;
static D3D12DDI_HELEMENTLAYOUT gfx_layout;
static D3D12DDI_HSHADER gfx_vs;
static D3D12DDI_HSHADER gfx_ps;
static D3D12DDI_HSHADER gfx_so;
static D3D12DDI_HPIPELINESTATE pso_gfx;
static D3D12DDI_HPIPELINESTATE pso_gfx2;
static D3D12DDI_HPIPELINESTATE pso_gfx_so;
static unsigned char *pso_gfx_mem;
static unsigned char *pso_gfx2_mem;
static unsigned char *pso_gfx_so_mem;

/* 运行时建设备之后自己建的"缺省初始"管线状态：Bundle 不继承调用方的管线状态，开
 * 始执行时是建列表时给的那一份，没有给时是这一份。开发板实测的取值：只有顶点段
 * （没有输入、只输出 SV_Position），没有像素着色器、没有输入布局与渲染目标，根
 * 签名是空的，SampleMask 为 0，拓扑类型是三角形，单采样；深度模板状态深度测试
 * 关，两面都是 KEEP、KEEP、KEEP、ALWAYS（掩码 0，深度写掩码全写、深度比较
 * LESS）；光栅化实心、剔除背面、深度裁剪开、裁剪测试开（`ScissorEnable` 为 1）。 */
static _Alignas(8) unsigned char gfx_vs_internal_mem[8192];
static _Alignas(16) unsigned char gfx_ds_default_mem[1024];
static _Alignas(16) unsigned char gfx_raster_default_mem[1024];
static D3D12DDI_HSHADER gfx_vs_internal;
static D3D12DDI_HDEPTHSTENCILSTATE gfx_ds_default;
static D3D12DDI_HRASTERIZERSTATE gfx_raster_default;
static D3D12DDI_HPIPELINESTATE pso_default;
static unsigned char *pso_default_mem;

static void
signature_entry(D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry, unsigned system_value,
                unsigned reg, unsigned mask)
{
   memset(entry, 0, sizeof(*entry));
   entry->SystemValue = (D3D10_SB_NAME)system_value;
   entry->Register = reg;
   entry->Mask = (BYTE)mask;
   entry->RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   entry->MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
}

static D3D12DDI_HSHADER
create_gfx_shader(unsigned kind, const struct d3d12_dxil_corpus_entry *entry,
                  unsigned char *mem, unsigned char *rs_mem,
                  D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs, unsigned input_count,
                  D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs,
                  unsigned output_count)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDI_HROOTSIGNATURE hRs;
   D3D12DDI_HSHADER h;
   SIZE_T size;
   unsigned i;

   memset(&hRs, 0, sizeof(hRs));
   hRs.pDrvPrivate = rs_mem;
   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = inputs;
   sig.NumInputSignatureEntries = input_count;
   sig.pOutputSignature = outputs;
   sig.NumOutputSignatureEntries = output_count;
   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRs;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Standard = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   for (i = 0; i < sizeof(args.ShaderCodeHash.Hash); i++)
      args.ShaderCodeHash.Hash[i] = (BYTE)(0x40u + i);
   size = d3d12_shader_calc_private_size(make_device(), &args);
   CHECK(size > 0 && size <= 8192);
   memset(mem, 0, 8192);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   if (kind == 0)
      d3d12_shader_create_vertex(make_device(), &args, h);
   else
      d3d12_shader_create_pixel(make_device(), &args, h);
   return h;
}

/* 一份图形管线状态：一个 R8G8B8A8_UNORM 渲染目标、单采样、三角形拓扑、两元素
 * 的输入布局（槽 0）。其余取值是 D3D12 的缺省描述。 */
static D3D12DDI_HPIPELINESTATE
create_gfx_pso(unsigned char **mem_ptr)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   SIZE_T size = d3d12_pipeline_gfx_private_size();
   unsigned char *mem;

   CHECK(size > 0 && size <= 16384);
   mem = (unsigned char *)calloc(1, size == 0 ? 1 : size);
   CHECK(mem != NULL);
   *mem_ptr = mem;

   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hPixelShader = gfx_ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = gfx_ds;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.SampleDesc.Quality = 0;
   args.NodeMask = 0x1;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.ViewInstancingDesc.ViewInstanceCount = 0;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;

   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

/* 打开 DepthBoundsTestEnable、带 D24 DSV 格式的图形管线状态。深度范围用例只绑
 * DSV，不建颜色目标；状态对象由调用方提供内存并在用例末尾销毁。 */
static D3D12DDI_HPIPELINESTATE
create_gfx_pso_depth_bounds(unsigned char **mem_ptr, unsigned char *ds_mem,
                            D3D12DDI_HDEPTHSTENCILSTATE *ds_out)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   SIZE_T size = d3d12_pipeline_gfx_private_size();
   unsigned char *mem;

   CHECK(size > 0 && size <= 16384);
   mem = (unsigned char *)calloc(1, size == 0 ? 1 : size);
   CHECK(mem != NULL);
   *mem_ptr = mem;

   memset(&desc, 0, sizeof(desc));
   desc.DepthEnable = 1;
   desc.DepthWriteMask = 1;
   desc.DepthFunc = 2;
   desc.DepthBoundsTestEnable = 1;
   memset(ds_mem, 0, 4096);
   memset(ds_out, 0, sizeof(*ds_out));
   ds_out->pDrvPrivate = ds_mem;
   CHECK(d3d12_depth_stencil_state_calc_private_size(make_device(), &desc) > 0 &&
         d3d12_depth_stencil_state_calc_private_size(make_device(), &desc) <=
            4096);
   d3d12_depth_stencil_state_create(make_device(), &desc, *ds_out);

   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hPixelShader = gfx_ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = *ds_out;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 0;
   args.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;

   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

/* 运行时的"缺省初始"管线状态，取值见 gfx_vs_internal 一处的说明：顶点段是内部
 * 顶点着色器，没有像素着色器，没有输入布局，0 个渲染目标，空根签名。 */
static D3D12DDI_HPIPELINESTATE
create_default_pso(unsigned char **mem_ptr)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   SIZE_T size = d3d12_pipeline_gfx_private_size();
   unsigned char *mem;

   CHECK(size > 0 && size <= 16384);
   mem = (unsigned char *)calloc(1, size == 0 ? 1 : size);
   CHECK(mem != NULL);
   *mem_ptr = mem;

   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs_internal;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_empty_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster_default;
   args.hDepthStencilState = gfx_ds_default;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 0;
   args.SampleDesc.Count = 1;
   args.SampleDesc.Quality = 0;
   args.NodeMask = 0x1;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.ViewInstancingDesc.ViewInstanceCount = 0;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;

   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

/* 带视图实例化的图形管线状态：与 create_gfx_pso 相同，只填描述（个数、位置数
 * 组与标志）。位置数组由调用方给，建成之前有效即可。 */
static D3D12DDI_HPIPELINESTATE
create_vinst_pso(unsigned char **mem_ptr,
                 const D3D12DDI_VIEW_INSTANCE_LOCATION *locations,
                 unsigned count, unsigned flags)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   SIZE_T size = d3d12_pipeline_gfx_private_size();
   unsigned char *mem;

   CHECK(size > 0 && size <= 16384);
   mem = (unsigned char *)calloc(1, size == 0 ? 1 : size);
   CHECK(mem != NULL);
   *mem_ptr = mem;

   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hPixelShader = gfx_ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = gfx_ds;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.SampleDesc.Quality = 0;
   args.NodeMask = 0x1;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.ViewInstancingDesc.ViewInstanceCount = count;
   args.ViewInstancingDesc.pViewInstanceLocations = locations;
   args.ViewInstancingDesc.Flags = (D3D12DDI_VIEW_INSTANCING_FLAGS)flags;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;

   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

/* 带流输出声明的着色器对象与用它建的图形管线状态：一条声明（位置 0 的整寄存器
 * 写进缓冲 0、步长 16），带流输出的对象放在几何句柄里、种类是顶点。用例只需要
 * "这条管线有流输出表项"，因此不复用绘制一侧的七条声明。 */
static D3D12DDI_HPIPELINESTATE
create_so_pso(unsigned char **mem_ptr)
{
   D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 so_args;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[1];
   static const uint32_t strides[1] = { 16 };
   struct d3d12_pipeline_gfx_stream_output so;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   D3D12DDI_HSHADER hSo;
   SIZE_T size;
   unsigned i;

   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = gfx_pos_in;
   sig.NumInputSignatureEntries = 2;
   sig.pOutputSignature = gfx_vs_out;
   sig.NumOutputSignatureEntries = 1;
   memset(decl, 0, sizeof(decl));
   decl[0].Stream = 0;
   decl[0].OutputSlot = 0;
   decl[0].RegisterIndex = 0;
   decl[0].RegisterMask = 0xF;
   memset(&so_args, 0, sizeof(so_args));
   so_args.CreateShader.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   so_args.CreateShader.pShaderCode =
      (const UINT *)d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION].code;
   so_args.CreateShader.IOSignatures.Standard = &sig;
   so_args.CreateShader.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   for (i = 0; i < sizeof(so_args.CreateShader.ShaderCodeHash.Hash); i++)
      so_args.CreateShader.ShaderCodeHash.Hash[i] = (BYTE)(0x40u + i);
   so_args.pOutputStreamDecl = decl;
   so_args.NumEntries = 1;
   so_args.BufferStridesInBytes = strides;
   so_args.NumStrides = 1;
   so_args.RasterizedStream = 0;
   size = d3d12_shader_calc_private_stream_output_size(make_device(), &so_args);
   CHECK(size > 0 && size <= 8192);
   memset(gfx_so_mem, 0, sizeof(gfx_so_mem));
   memset(&hSo, 0, sizeof(hSo));
   hSo.pDrvPrivate = gfx_so_mem;
   d3d12_shader_create_stream_output(make_device(), &so_args, hSo);
   gfx_so = hSo;

   size = d3d12_pipeline_gfx_private_size();
   CHECK(size > 0 && size <= 16384);
   *mem_ptr = (unsigned char *)calloc(1, size == 0 ? 1 : size);
   CHECK(*mem_ptr != NULL);
   memset(&args, 0, sizeof(args));
   args.hVertexShader = gfx_vs;
   args.hGeometryShader = hSo;
   args.hPixelShader = gfx_ps;
   args.hRootSignature = (D3D12DDI_HROOTSIGNATURE){ gfx_rs_mem };
   args.hBlendState = gfx_blend;
   args.SampleMask = 0;
   args.hRasterizerState = gfx_raster;
   args.hDepthStencilState = gfx_ds;
   args.hElementLayout = gfx_layout;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = *mem_ptr;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   /* 摘要：这条管线有流输出表项（用例据此判断重放里该开始变换反馈）。 */
   memset(&so, 0, sizeof(so));
   CHECK(d3d12_pipeline_gfx_stream_output(hPso.pDrvPrivate, &so));
   CHECK(so.stage == D3D12_SO_STAGE_VERTEX && so.item_count == 1);
   return hPso;
}

/* 建齐重放用例的对象。在设备建好之后调一次，收尾时经 teardown_graphics 拆。 */
static void
setup_graphics(void)
{
   D3D12DDI_HDEVICE hDevice = make_device();

   /* 管线状态的建立核对渲染目标与深度格式的附件特性位。 */
   d3d12_fake_backend_set_format_features(
      D3D12_FAKE_BACKEND_FORMAT_OPTIMAL |
         D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT |
         D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT,
      D3D12_FAKE_BACKEND_FORMAT_LINEAR, D3D12_FAKE_BACKEND_FORMAT_BUFFER,
      D3D12_FAKE_BACKEND_FORMAT_SAMPLES);
   CHECK(create_buffer() == S_OK);

   gfx_rs_mem = create_root_signature_mem(4);
   gfx_rs_empty_mem = create_root_signature_mem(0);

   /* 开发板实测的顶点输出签名（一个 SV_Position）与两元素布局的输入签名。 */
   memset(gfx_vs_out, 0, sizeof(gfx_vs_out));
   signature_entry(&gfx_vs_out[0], 1, 0, 0xf);
   memset(gfx_pos_in, 0, sizeof(gfx_pos_in));
   signature_entry(&gfx_pos_in[0], 0, 0, 0x7);
   signature_entry(&gfx_pos_in[1], 0, 1, 0x3);

   gfx_vs = create_gfx_shader(
      0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], gfx_vs_mem,
      gfx_rs_mem, gfx_pos_in, 2, gfx_vs_out, 1);
   gfx_ps = create_gfx_shader(
      1, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], gfx_ps_mem,
      gfx_rs_mem, NULL, 0, NULL, 0);
   /* 内部顶点着色器：同一份程序，没有输入，挂在空根签名上。 */
   gfx_vs_internal = create_gfx_shader(
      0, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
      gfx_vs_internal_mem, gfx_rs_empty_mem, NULL, 0, gfx_vs_out, 1);

   memset(gfx_blend_mem, 0, sizeof(gfx_blend_mem));
   {
      D3D12DDI_BLEND_DESC_0010 desc;
      unsigned i;

      memset(&desc, 0, sizeof(desc));
      for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
         desc.RenderTarget[i].SrcBlend = 2;
         desc.RenderTarget[i].DestBlend = 1;
         desc.RenderTarget[i].BlendOp = 1;
         desc.RenderTarget[i].SrcBlendAlpha = 2;
         desc.RenderTarget[i].DestBlendAlpha = 1;
         desc.RenderTarget[i].BlendOpAlpha = 1;
         desc.RenderTarget[i].LogicOp = 4;
         desc.RenderTarget[i].RenderTargetWriteMask = 0xf;
      }
      memset(&gfx_blend, 0, sizeof(gfx_blend));
      gfx_blend.pDrvPrivate = gfx_blend_mem;
      CHECK(d3d12_blend_state_calc_private_size(hDevice, &desc) > 0);
      d3d12_blend_state_create(hDevice, &desc, gfx_blend);
   }
   memset(gfx_ds_mem, 0, sizeof(gfx_ds_mem));
   {
      D3D12DDI_DEPTH_STENCIL_DESC_0095 desc;

      memset(&desc, 0, sizeof(desc));
      desc.DepthEnable = 1;
      desc.DepthWriteMask = 1;
      desc.DepthFunc = 2;
      desc.FrontFaceStencilReadMask = 0xff;
      desc.FrontFaceStencilWriteMask = 0xff;
      desc.FrontFace.StencilFailOp = 1;
      desc.FrontFace.StencilDepthFailOp = 1;
      desc.FrontFace.StencilPassOp = 1;
      desc.FrontFace.StencilFunc = 8;
      desc.BackFace.StencilFailOp = 1;
      desc.BackFace.StencilDepthFailOp = 1;
      desc.BackFace.StencilPassOp = 1;
      desc.BackFace.StencilFunc = 8;
      desc.BackFaceStencilReadMask = 0xff;
      desc.BackFaceStencilWriteMask = 0xff;
      memset(&gfx_ds, 0, sizeof(gfx_ds));
      gfx_ds.pDrvPrivate = gfx_ds_mem;
      CHECK(d3d12_depth_stencil_state_calc_private_size(hDevice, &desc) > 0);
      d3d12_depth_stencil_state_create(hDevice, &desc, gfx_ds);
   }
   memset(gfx_raster_mem, 0, sizeof(gfx_raster_mem));
   {
      D3D12DDI_RASTERIZER_DESC_0102 desc;

      memset(&desc, 0, sizeof(desc));
      desc.FillMode = 3;
      desc.CullMode = 3;
      desc.DepthClipEnable = 1;
      desc.LineRasterizationMode = 0;
      memset(&gfx_raster, 0, sizeof(gfx_raster));
      gfx_raster.pDrvPrivate = gfx_raster_mem;
      CHECK(d3d12_rasterizer_state_calc_private_size(hDevice, &desc) > 0);
      d3d12_rasterizer_state_create(hDevice, &desc, gfx_raster);
   }
   memset(gfx_elements, 0, sizeof(gfx_elements));
   gfx_elements[0].InputSlot = 0;
   gfx_elements[0].AlignedByteOffset = 0;
   gfx_elements[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
   gfx_elements[0].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   gfx_elements[0].InputRegister = 0;
   gfx_elements[1].InputSlot = 0;
   gfx_elements[1].AlignedByteOffset = 12;
   gfx_elements[1].Format = DXGI_FORMAT_R32G32_FLOAT;
   gfx_elements[1].InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   gfx_elements[1].InputRegister = 1;
   {
      D3D12DDIARG_CREATEELEMENTLAYOUT_0010 args;

      memset(&args, 0, sizeof(args));
      args.pVertexElements = gfx_elements;
      args.NumElements = 2;
      args.LibraryReference.hLibrary.pDrvPrivate = NULL;
      memset(gfx_layout_mem, 0, sizeof(gfx_layout_mem));
      memset(&gfx_layout, 0, sizeof(gfx_layout));
      gfx_layout.pDrvPrivate = gfx_layout_mem;
      CHECK(d3d12_element_layout_calc_private_size(hDevice, &args) > 0);
      d3d12_element_layout_create(hDevice, &args, gfx_layout);
   }

   pso_gfx = create_gfx_pso(&pso_gfx_mem);
   pso_gfx2 = create_gfx_pso(&pso_gfx2_mem);
   pso_gfx_so = create_so_pso(&pso_gfx_so_mem);

   /* 缺省初始管线状态的两份状态对象，按开发板实测的取值建：深度模板状态深度测试
    * 关，深度写掩码全写、深度比较 LESS，两面的三项运算都是 KEEP、比较 ALWAYS；
    * 光栅化实心、剔除背面、深度裁剪开、裁剪测试开。 */
   memset(gfx_ds_default_mem, 0, sizeof(gfx_ds_default_mem));
   {
      D3D12DDI_DEPTH_STENCIL_DESC_0095 desc;

      memset(&desc, 0, sizeof(desc));
      desc.DepthWriteMask = 1;
      desc.DepthFunc = 2;
      desc.FrontFace.StencilFailOp = 1;
      desc.FrontFace.StencilDepthFailOp = 1;
      desc.FrontFace.StencilPassOp = 1;
      desc.FrontFace.StencilFunc = 8;
      desc.BackFace.StencilFailOp = 1;
      desc.BackFace.StencilDepthFailOp = 1;
      desc.BackFace.StencilPassOp = 1;
      desc.BackFace.StencilFunc = 8;
      memset(&gfx_ds_default, 0, sizeof(gfx_ds_default));
      gfx_ds_default.pDrvPrivate = gfx_ds_default_mem;
      CHECK(d3d12_depth_stencil_state_calc_private_size(hDevice, &desc) > 0);
      d3d12_depth_stencil_state_create(hDevice, &desc, gfx_ds_default);
   }
   memset(gfx_raster_default_mem, 0, sizeof(gfx_raster_default_mem));
   {
      D3D12DDI_RASTERIZER_DESC_0102 desc;

      memset(&desc, 0, sizeof(desc));
      desc.FillMode = 3;
      desc.CullMode = 3;
      desc.DepthClipEnable = 1;
      desc.ScissorEnable = 1;
      desc.LineRasterizationMode = 0;
      memset(&gfx_raster_default, 0, sizeof(gfx_raster_default));
      gfx_raster_default.pDrvPrivate = gfx_raster_default_mem;
      CHECK(d3d12_rasterizer_state_calc_private_size(hDevice, &desc) > 0);
      d3d12_rasterizer_state_create(hDevice, &desc, gfx_raster_default);
   }

   /* 核对本用例写进去的输入取值（防输入漂移，不是证明这两处取值起作用）：深度与
    * 模板测试都关着，翻成 Vulkan 状态时不读这些字段，get_desc 只是把存下的描述原样
    * 取回，属于往返核对；变异核对里把取值改回 0 时这几条必然失败，说明的是输入
    * 变了。 */
   {
      D3D12DDI_DEPTH_STENCIL_DESC_0095 ds_desc;
      D3D12DDI_RASTERIZER_DESC_0102 raster_desc;

      CHECK(d3d12_depth_stencil_state_get_desc(
         (const struct d3d12_depth_stencil_state *)gfx_ds_default.pDrvPrivate,
         &ds_desc));
      CHECK(!ds_desc.DepthEnable && ds_desc.DepthWriteMask == 1 &&
            ds_desc.DepthFunc == 2);
      CHECK(ds_desc.FrontFace.StencilFailOp == 1 &&
            ds_desc.FrontFace.StencilDepthFailOp == 1 &&
            ds_desc.FrontFace.StencilPassOp == 1 &&
            ds_desc.FrontFace.StencilFunc == 8);
      CHECK(ds_desc.BackFace.StencilFailOp == 1 &&
            ds_desc.BackFace.StencilDepthFailOp == 1 &&
            ds_desc.BackFace.StencilPassOp == 1 &&
            ds_desc.BackFace.StencilFunc == 8);
      CHECK(d3d12_rasterizer_state_get_desc(
         (const struct d3d12_rasterizer_state *)gfx_raster_default.pDrvPrivate,
         &raster_desc));
      CHECK(raster_desc.FillMode == 3 && raster_desc.CullMode == 3 &&
            raster_desc.DepthClipEnable == 1 && raster_desc.ScissorEnable == 1 &&
            raster_desc.LineRasterizationMode == 0);
   }
   pso_default = create_default_pso(&pso_default_mem);
   sink_reset();
}

static void
teardown_graphics(void)
{
   d3d12_pipeline_destroy(make_device(), pso_default);
   free(pso_default_mem);
   d3d12_rasterizer_state_destroy(make_device(), gfx_raster_default);
   d3d12_depth_stencil_state_destroy(make_device(), gfx_ds_default);
   d3d12_pipeline_destroy(make_device(), pso_gfx_so);
   d3d12_pipeline_destroy(make_device(), pso_gfx2);
   d3d12_pipeline_destroy(make_device(), pso_gfx);
   free(pso_gfx_so_mem);
   free(pso_gfx2_mem);
   free(pso_gfx_mem);
   d3d12_shader_destroy(make_device(), gfx_so);
   d3d12_shader_destroy(make_device(), gfx_ps);
   d3d12_shader_destroy(make_device(), gfx_vs);
   d3d12_shader_destroy(make_device(), gfx_vs_internal);
   d3d12_element_layout_destroy(make_device(), gfx_layout);
   d3d12_rasterizer_state_destroy(make_device(), gfx_raster);
   d3d12_depth_stencil_state_destroy(make_device(), gfx_ds);
   d3d12_blend_state_destroy(make_device(), gfx_blend);
   destroy_root_signature_mem(gfx_rs_empty_mem);
   gfx_rs_empty_mem = NULL;
   destroy_root_signature_mem(gfx_rs_mem);
   gfx_rs_mem = NULL;
   destroy_buffer();
   sink_reset();
}


/* ---- 建拆池、录制器与列表的辅助 -------------------------------------------- */

static HRESULT
create_pool_at(uint64_t *mem)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 args;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = mem;
   return core_table.pfnCreateCommandPool(hDevice, &args, hPool);
}

static void
destroy_pool(uint64_t *mem)
{
   D3D12DDI_HCOMMANDPOOL_0040 hPool;

   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = mem;
   core_table.pfnDestroyCommandPool(make_device(), hPool);
}

static HRESULT
create_recorder_at(uint64_t *mem, D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.QueueFlags = queue_flags;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = mem;
   return core_table.pfnCreateCommandRecorder(hDevice, &args, hRecorder);
}

static void
destroy_recorder(uint64_t *mem)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = mem;
   core_table.pfnDestroyCommandRecorder(make_device(), hRecorder);
}

static void
set_recorder_target(uint64_t *recorder, uint64_t *pool)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder;
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = pool;
   core_table.pfnCommandRecorderSetCommandPoolAsTarget(hDevice, hRecorder,
                                                       hPool);
}

/* 建一张 Bundle 列表：开发板探针 `draw_bundle_create` 的队列类型是 3D。 */
static HRESULT
create_bundle_list(uint64_t *mem)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_BUNDLE;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   args.ID = 1;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   return core_table.pfnCreateCommandList(make_device(), &args, hList, hRTList);
}

static void
reset_list(uint64_t *mem, uint64_t *recorder)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder;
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
destroy_list(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   core_table.pfnDestroyCommandList(make_device(), hList);
}

/* 列表内嵌的命令包对象；不是 Bundle 或没有建出时为空。 */
static struct d3d12_cmd_bundle *
bundle_of(uint64_t *mem)
{
   return d3d12_cmd_list_bundle_rw((struct d3d12_cmd_list *)mem);
}

/* 直接列表的私有内存（重放用例的调用方）：两张，第二张给"同一个 Bundle 被另
 * 一张直接列表执行"的用例。同一池同一时间只有一张录制中的列表，用例按次序
 * 复位与关闭。 */
static uint64_t direct_mem[LIST_MEM_U64];
static uint64_t direct_mem2[LIST_MEM_U64];

static HRESULT
create_direct_list(uint64_t *mem)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;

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

/* 指向给定私有内存的列表句柄。 */
static D3D12DDI_HCOMMANDLIST
handle_of(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   return hList;
}

/* 一条命令包里参数的字节数。形态按开发板探针会用到的调用取值：4 个根常量、2
 * 个顶点缓冲视图、一次绘制各一档，另加零长度与比一块大的边界。 */
static uint32_t
packet_length(uint32_t i)
{
   switch (i % 5) {
   case 0:
      return 4u * sizeof(uint32_t); /* 4 个根常量 */
   case 1:
      return 2u * 32u; /* 2 个顶点缓冲视图 */
   case 2:
      return 4u * sizeof(uint32_t); /* 一次绘制的四个参数 */
   case 3:
      return 0; /* 没有参数的类型 */
   default:
      return 16u + (i % 97u) * 31u; /* 长度不等的其余类型 */
   }
}

/* 第 i 个包第 j 个字节的取值：按包号与字节号算出，追加与核对两边一致。 */
static unsigned char
packet_byte(uint32_t i, uint32_t j)
{
   return (unsigned char)((i * 31u + j * 7u + (i >> 3)) & 0xffu);
}

static enum d3d12_cmd_bundle_packet_type
packet_type(uint32_t i)
{
   return (enum d3d12_cmd_bundle_packet_type)(1 + i % 25u);
}

/* 追加第 i 个包，参数由 packet_byte 算出。 */
static bool
append_packet(struct d3d12_cmd_bundle *bundle, uint32_t i, unsigned char *scratch,
              uint32_t scratch_size)
{
   uint32_t length = packet_length(i);
   uint32_t j;

   if (length > scratch_size)
      return false;
   for (j = 0; j < length; j++)
      scratch[j] = packet_byte(i, j);
   return d3d12_cmd_bundle_append(bundle, packet_type(i), scratch, length);
}

/* ---- 1. 建 Bundle 分配器与列表 --------------------------------------------- */

static void
case_create(void)
{
   struct d3d12_cmd_bundle *bundle;
   int calls;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);

   /* 建列表：Type 为 BUNDLE 收下，状态是"已建"，没有取命令缓冲。 */
   sink_reset();
   calls = d3d12_fake_backend_cmd_call_count();
   CHECK(create_bundle_list(list_mem) == S_OK);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CREATED);
   CHECK(d3d12_cmd_list_is_bundle((struct d3d12_cmd_list *)list_mem));
   CHECK(d3d12_fake_backend_cmd_call_count() == calls);
   CHECK(sink_contains("bundle create: list"));
   CHECK(sink_contains("created, no command buffer"));

   /* 复位：进入录制中，仍然没有调后端的建命令缓冲。 */
   calls = d3d12_fake_backend_cmd_call_count();
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_fake_backend_cmd_call_count() == calls);
   CHECK(d3d12_cmd_pool_used_count((struct d3d12_cmd_pool *)pool_mem) == 0);
   CHECK(d3d12_cmd_pool_recording_list((struct d3d12_cmd_pool *)pool_mem) ==
         NULL);
   CHECK(sink_contains("bundle set pool: list"));
   CHECK(sink_contains("bundle reset: list"));
   CHECK(sink_contains("recording, command list QueueFlags=0x1"));

   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL);
   CHECK(d3d12_cmd_bundle_state(bundle) == D3D12_CMD_BUNDLE_STATE_RECORDING);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 0);
   CHECK(d3d12_cmd_bundle_block_count(bundle) == 0);

   /* 关闭：不出命令缓冲、不录屏障，状态进入已关闭，closed 置真。 */
   calls = d3d12_fake_backend_cmd_call_count();
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(d3d12_fake_backend_cmd_call_count() == calls);
   CHECK(sink_contains("bundle close: list"));
   CHECK(sink_contains("closed=1"));
   CHECK(d3d12_cmd_bundle_state(bundle) == D3D12_CMD_BUNDLE_STATE_CLOSED);

   destroy_list(list_mem);
   CHECK(sink_contains("bundle destroy: list"));
   CHECK(!d3d12_cmd_list_is_bundle((struct d3d12_cmd_list *)list_mem));

   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* ---- 2、3. 追加与遍历、复位保留块 ------------------------------------------ */

#define PACKET_COUNT 1000

static void
case_append_iterate_reset(void)
{
   struct d3d12_cmd_bundle *bundle;
   struct d3d12_cmd_bundle_iterator it;
   const struct d3d12_cmd_bundle_packet *packet;
   const void *data;
   unsigned char *scratch;
   uint32_t blocks_before;
   uint32_t i;
   uint32_t seen;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);
   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL);
   if (bundle == NULL) {
      destroy_list(list_mem);
      destroy_recorder(recorder_mem);
      destroy_pool(pool_mem);
      return;
   }

   /* 追加 1000 个大小不等的包，其中一个比一块（256 KiB）大。 */
   scratch = malloc(300u * 1024u);
   CHECK(scratch != NULL);
   if (scratch == NULL) {
      destroy_list(list_mem);
      destroy_recorder(recorder_mem);
      destroy_pool(pool_mem);
      return;
   }
   for (i = 0; i < PACKET_COUNT; i++) {
      CHECK(append_packet(bundle, i, scratch, 300u * 1024u));
   }
   /* 比一块（256 KiB）大的那一个单独占一块。 */
   {
      uint32_t length = 300u * 1024u;
      uint32_t j;

      for (j = 0; j < length; j++)
         scratch[j] = packet_byte(PACKET_COUNT, j);
      CHECK(d3d12_cmd_bundle_append(bundle, D3D12_CMD_BUNDLE_PACKET_DISPATCH,
                                    scratch, length));
   }
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == PACKET_COUNT + 1);
   blocks_before = d3d12_cmd_bundle_block_count(bundle);
   CHECK(blocks_before > 2);

   /* 遍历：次序、类型与参数逐字节相同。 */
   d3d12_cmd_bundle_iterate_begin(bundle, &it);
   seen = 0;
   while (d3d12_cmd_bundle_iterate_next(&it, &packet, &data)) {
      uint32_t length;

      CHECK(seen < PACKET_COUNT + 1);
      if (seen >= PACKET_COUNT + 1)
         break;
      if (seen < PACKET_COUNT) {
         CHECK(packet->type == (uint32_t)packet_type(seen));
         length = packet_length(seen);
      } else {
         CHECK(packet->type == (uint32_t)D3D12_CMD_BUNDLE_PACKET_DISPATCH);
         length = 300u * 1024u;
      }
      CHECK(packet->size == ((sizeof(*packet) + length + 7u) & ~7u));
      {
         const unsigned char *bytes = data;
         uint32_t j;

         for (j = 0; j < length; j++) {
            if (bytes[j] != packet_byte(seen, j)) {
               fprintf(stderr, "FAIL %d: packet %u byte %u\n", __LINE__,
                       (unsigned)seen, (unsigned)j);
               fails++;
               break;
            }
         }
      }
      seen++;
   }
   CHECK(seen == PACKET_COUNT + 1);

   /* 关闭、复位：块保留、包清空。 */
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_cmd_bundle_block_count(bundle) == blocks_before);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 0);

   /* 再追加 3 个：遍历只得到这 3 个，块数不变。 */
   for (i = 0; i < 3; i++)
      CHECK(append_packet(bundle, i, scratch, 300u * 1024u));
   CHECK(d3d12_cmd_bundle_block_count(bundle) == blocks_before);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 3);
   d3d12_cmd_bundle_iterate_begin(bundle, &it);
   seen = 0;
   while (d3d12_cmd_bundle_iterate_next(&it, &packet, &data)) {
      CHECK(seen < 3);
      if (seen >= 3)
         break;
      CHECK(packet->type == (uint32_t)packet_type(seen));
      CHECK(packet->size ==
            ((sizeof(*packet) + packet_length(seen) + 7u) & ~7u));
      {
         const unsigned char *bytes = data;
         uint32_t j;

         for (j = 0; j < packet_length(seen); j++) {
            if (bytes[j] != packet_byte(seen, j)) {
               fprintf(stderr, "FAIL %d: new packet %u byte %u\n", __LINE__,
                       (unsigned)seen, (unsigned)j);
               fails++;
               break;
            }
         }
      }
      seen++;
   }
   CHECK(seen == 3);

   free(scratch);

   close_list(list_mem);
   destroy_list(list_mem);
   CHECK(d3d12_cmd_bundle_block_count(bundle) == 0);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 0);
   /* 释放的块数等于建立的块数。 */
   CHECK(d3d12_cmd_bundle_blocks_released(bundle) ==
         d3d12_cmd_bundle_blocks_created(bundle));
   CHECK(d3d12_cmd_bundle_blocks_created(bundle) == blocks_before);

   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* ---- 4. 出错态 ------------------------------------------------------------- */

static void
case_error_state(void)
{
   struct d3d12_cmd_bundle *bundle;
   struct d3d12_cmd_bundle_iterator it;
   const struct d3d12_cmd_bundle_packet *packet;
   const void *data;
   unsigned char scratch[64];
   uint32_t seen;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);
   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL);
   if (bundle == NULL) {
      destroy_list(list_mem);
      destroy_recorder(recorder_mem);
      destroy_pool(pool_mem);
      return;
   }

   CHECK(append_packet(bundle, 0, scratch, sizeof(scratch)));

   /* 录制中报一次后端失败：列表与 Bundle 都进入出错态，追加被拒。 */
   sink_reset();
   d3d12_cmd_list_backend_failed(
      (D3D12DDI_HCOMMANDLIST){.pDrvPrivate = list_mem}, E_FAIL);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);
   CHECK(d3d12_cmd_bundle_state(bundle) == D3D12_CMD_BUNDLE_STATE_ERROR);
   CHECK(!append_packet(bundle, 1, scratch, sizeof(scratch)));
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 1);
   CHECK(sink_contains("the bundle is error"));

   /* 出错态的关闭进入已关闭态，closed 保持假；之后仍然复位、重新追加。 */
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   CHECK(d3d12_cmd_bundle_state(bundle) == D3D12_CMD_BUNDLE_STATE_CLOSED);
   CHECK(sink_contains("closed=0"));

   reset_list(list_mem, recorder_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(d3d12_cmd_bundle_state(bundle) == D3D12_CMD_BUNDLE_STATE_RECORDING);
   CHECK(append_packet(bundle, 2, scratch, sizeof(scratch)));
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 1);

   d3d12_cmd_bundle_iterate_begin(bundle, &it);
   seen = 0;
   while (d3d12_cmd_bundle_iterate_next(&it, &packet, &data)) {
      CHECK(seen == 0);
      CHECK(packet->type == (uint32_t)packet_type(2));
      seen++;
   }
   CHECK(seen == 1);

   close_list(list_mem);
   destroy_list(list_mem);
   CHECK(d3d12_cmd_bundle_blocks_released(bundle) ==
         d3d12_cmd_bundle_blocks_created(bundle));

   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* ---- 5. 命令包接口的拒绝 --------------------------------------------------- */

static void
case_bundle_rejects(void)
{
   struct d3d12_cmd_bundle bundle;
   struct d3d12_cmd_bundle_iterator it;
   const struct d3d12_cmd_bundle_packet *packet;
   const void *data;
   unsigned char payload[4] = {1, 2, 3, 4};

   sink_reset();
   d3d12_cmd_bundle_init(&bundle);

   /* 建立之后、复位之前按已关闭对待：不能追加。 */
   CHECK(!d3d12_cmd_bundle_append(&bundle, D3D12_CMD_BUNDLE_PACKET_DISPATCH,
                                  payload, sizeof(payload)));
   CHECK(sink_contains("the bundle is closed"));
   CHECK(d3d12_cmd_bundle_state(&bundle) == D3D12_CMD_BUNDLE_STATE_CLOSED);
   CHECK(d3d12_cmd_bundle_block_count(&bundle) == 0);

   /* 参数为空、长度非 0：拒绝；长度 0 且没有参数：收下。 */
   d3d12_cmd_bundle_begin_recording(&bundle);
   CHECK(!d3d12_cmd_bundle_append(&bundle, D3D12_CMD_BUNDLE_PACKET_DISPATCH,
                                  NULL, 4));
   CHECK(sink_contains("but no data"));
   CHECK(d3d12_cmd_bundle_append(&bundle, D3D12_CMD_BUNDLE_PACKET_DISPATCH,
                                 NULL, 0));
   CHECK(d3d12_cmd_bundle_packet_count(&bundle) == 1);

   d3d12_cmd_bundle_iterate_begin(&bundle, &it);
   CHECK(d3d12_cmd_bundle_iterate_next(&it, &packet, &data));
   CHECK(packet->size == sizeof(*packet));
   CHECK(!d3d12_cmd_bundle_iterate_next(&it, &packet, &data));

   /* 空指针的查询与遍历。 */
   CHECK(d3d12_cmd_bundle_state(NULL) == 0);
   CHECK(d3d12_cmd_bundle_block_count(NULL) == 0);
   CHECK(d3d12_cmd_bundle_packet_count(NULL) == 0);
   CHECK(d3d12_cmd_bundle_blocks_created(NULL) == 0);
   CHECK(d3d12_cmd_bundle_blocks_released(NULL) == 0);
   d3d12_cmd_bundle_iterate_begin(NULL, &it);
   CHECK(!d3d12_cmd_bundle_iterate_next(&it, &packet, &data));

   d3d12_cmd_bundle_close(&bundle);
   d3d12_cmd_bundle_destroy(&bundle);
   CHECK(d3d12_cmd_bundle_block_count(&bundle) == 0);
   CHECK(d3d12_cmd_bundle_blocks_released(&bundle) ==
         d3d12_cmd_bundle_blocks_created(&bundle));
   /* 重复销毁是空操作。 */
   d3d12_cmd_bundle_destroy(&bundle);
   CHECK(d3d12_cmd_bundle_blocks_released(&bundle) ==
         d3d12_cmd_bundle_blocks_created(&bundle));
}

/* ---- 6. Bundle 上允许的调用：录成命令包 ------------------------------------ */

/* 建一张在录制中的 Bundle，交出它的命令包对象；用完经 close_bundle 拆掉。 */
static struct d3d12_cmd_bundle *
open_bundle(void)
{
   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);
   return bundle_of(list_mem);
}

static void
close_bundle(void)
{
   close_list(list_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 当前列表的句柄（pDrvPrivate 指向 list_mem）。 */
static D3D12DDI_HCOMMANDLIST
list_handle(void)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   return hList;
}

/* 参数占 payload 字节的一个命令包的总字节数：头加参数，按 8 字节向上取整。 */
static uint32_t
packet_size_of(size_t payload)
{
   return (uint32_t)((sizeof(struct d3d12_cmd_bundle_packet) + payload + 7u) &
                     ~(size_t)7u);
}

/* 单测设想的六次录制调用（不是探针的调用：探针在 `draw_bundle` 的 Bundle 里只录
 * 4 次，另 2 个包由运行时录）：设管线状态、设图形根签名、4 个根常量、三角形列表、
 * 2 个顶点缓冲视图、一次绘制。命令包的类型与次序与调用相同，参数是副本，后端一条
 * 录制调用都没有收到。 */
static void
case_record(void)
{
   enum { PACKETS = 6 };
   static const enum d3d12_cmd_bundle_packet_type expected[PACKETS] = {
      D3D12_CMD_BUNDLE_PACKET_SET_PIPELINE_STATE,
      D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_SIGNATURE,
      D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_32BIT_CONSTANTS,
      D3D12_CMD_BUNDLE_PACKET_IA_SET_PRIMITIVE_TOPOLOGY,
      D3D12_CMD_BUNDLE_PACKET_IA_SET_VERTEX_BUFFERS,
      D3D12_CMD_BUNDLE_PACKET_DRAW_INSTANCED,
   };
   struct d3d12_cmd_bundle *bundle;
   struct d3d12_cmd_bundle_iterator it;
   const struct d3d12_cmd_bundle_packet *packet;
   const void *data;
   D3D12DDI_HCOMMANDLIST hList = list_handle();
   uint32_t constants[4] = { 0x11223344u, 0x55667788u, 0x99aabbccu,
                             0xddeeff00u };
   D3D12DDI_VERTEX_BUFFER_VIEW views[2];
   int calls;
   uint32_t seen;

   bundle = open_bundle();
   CHECK(bundle != NULL);
   if (bundle == NULL) {
      close_bundle();
      return;
   }

   memset(views, 0, sizeof(views));
   views[0].BufferLocation = 0x100000u;
   views[0].SizeInBytes = 64;
   views[0].StrideInBytes = 12;
   views[1].BufferLocation = 0x200000u;
   views[1].SizeInBytes = 128;
   views[1].StrideInBytes = 16;

   calls = d3d12_fake_backend_cmd_call_count();
   cl_table.pfnSetPipelineState(
      hList, (D3D12DDI_HPIPELINESTATE){ .pDrvPrivate = (void *)(uintptr_t)0x1000 });
   cl_table.pfnSetGraphicsRootSignature(
      hList,
      (D3D12DDI_HROOTSIGNATURE){ .pDrvPrivate = (void *)(uintptr_t)0x2000 });
   cl_table.pfnSetGraphicsRoot32BitConstants(hList, 1, 4, constants, 0);
   cl_table.pfnIaSetTopology(hList, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   cl_table.pfnIASetVertexBuffers(hList, 0, 2, views);
   cl_table.pfnDrawInstanced(hList, 3, 1, 0, 0);

   /* 参数的一份副本：改调用方的数组不影响命令包。 */
   constants[0] = 0xdeadbeefu;
   views[0].StrideInBytes = 99;

   CHECK(d3d12_fake_backend_cmd_call_count() == calls);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == PACKETS);

   d3d12_cmd_bundle_iterate_begin(bundle, &it);
   seen = 0;
   while (d3d12_cmd_bundle_iterate_next(&it, &packet, &data)) {
      CHECK(seen < PACKETS);
      if (seen >= PACKETS)
         break;
      CHECK(packet->type == (uint32_t)expected[seen]);
      switch (expected[seen]) {
      case D3D12_CMD_BUNDLE_PACKET_SET_PIPELINE_STATE: {
         const struct d3d12_cmd_bundle_set_pipeline_state *p = data;

         CHECK(packet->size == packet_size_of(sizeof(*p)));
         CHECK(p->pipeline_state.pDrvPrivate == (void *)(uintptr_t)0x1000);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_SIGNATURE: {
         const struct d3d12_cmd_bundle_set_root_signature *p = data;

         CHECK(packet->size == packet_size_of(sizeof(*p)));
         CHECK(p->root_signature.pDrvPrivate == (void *)(uintptr_t)0x2000);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_32BIT_CONSTANTS: {
         const struct d3d12_cmd_bundle_set_root_32bit_constants *p = data;
         const uint32_t *values = (const uint32_t *)(p + 1);

         CHECK(p->root_parameter_index == 1);
         CHECK(p->value_count == 4);
         CHECK(p->dest_offset == 0);
         CHECK(packet->size ==
               packet_size_of(sizeof(*p) + 4 * sizeof(uint32_t)));
         CHECK(values[0] == 0x11223344u);
         CHECK(values[1] == 0x55667788u);
         CHECK(values[2] == 0x99aabbccu);
         CHECK(values[3] == 0xddeeff00u);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_IA_SET_PRIMITIVE_TOPOLOGY: {
         const struct d3d12_cmd_bundle_ia_set_primitive_topology *p = data;

         CHECK(p->topology == D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_IA_SET_VERTEX_BUFFERS: {
         const struct d3d12_cmd_bundle_ia_set_vertex_buffers *p = data;
         const D3D12DDI_VERTEX_BUFFER_VIEW *packed =
            (const D3D12DDI_VERTEX_BUFFER_VIEW *)(p + 1);

         CHECK(p->start_slot == 0);
         CHECK(p->view_count == 2);
         CHECK(packet->size ==
               packet_size_of(sizeof(*p) + 2 * sizeof(packed[0])));
         CHECK(packed[0].BufferLocation == 0x100000u);
         CHECK(packed[0].SizeInBytes == 64);
         CHECK(packed[0].StrideInBytes == 12);
         CHECK(packed[1].BufferLocation == 0x200000u);
         CHECK(packed[1].SizeInBytes == 128);
         CHECK(packed[1].StrideInBytes == 16);
         break;
      }
      case D3D12_CMD_BUNDLE_PACKET_DRAW_INSTANCED: {
         const struct d3d12_cmd_bundle_draw *p = data;

         CHECK(packet->size == packet_size_of(sizeof(*p)));
         CHECK(p->count == 3);
         CHECK(p->instance_count == 1);
         CHECK(p->first == 0);
         CHECK(p->vertex_offset == 0);
         CHECK(p->first_instance == 0);
         break;
      }
      default:
         CHECK(0);
         break;
      }
      seen++;
   }
   CHECK(seen == PACKETS);

   close_bundle();
}

/* 派发与间接执行：两个命令包，参数逐字节相同。 */
static void
case_record_dispatch_indirect(void)
{
   struct d3d12_cmd_bundle *bundle;
   struct d3d12_cmd_bundle_iterator it;
   const struct d3d12_cmd_bundle_packet *packet;
   const void *data;
   D3D12DDI_HCOMMANDLIST hList = list_handle();
   struct d3d12_cmd_bundle_dispatch expected_dispatch = { 2, 3, 4 };
   struct d3d12_cmd_bundle_execute_indirect expected_indirect;
   D3D12DDIARG_BUFFER_PLACEMENT argument;
   D3D12DDIARG_BUFFER_PLACEMENT count;
   uint32_t seen;

   bundle = open_bundle();
   CHECK(bundle != NULL);
   if (bundle == NULL) {
      close_bundle();
      return;
   }

   memset(&argument, 0, sizeof(argument));
   argument.BaseAddress.UMD.hResource.pDrvPrivate = (void *)(uintptr_t)0x4000;
   argument.BaseAddress.UMD.Offset = 8;
   memset(&count, 0, sizeof(count));
   count.BaseAddress.UMD.hResource.pDrvPrivate = (void *)(uintptr_t)0x5000;
   count.BaseAddress.UMD.Offset = 16;

   memset(&expected_indirect, 0, sizeof(expected_indirect));
   expected_indirect.command_signature.pDrvPrivate = (void *)(uintptr_t)0x3000;
   expected_indirect.max_command_count = 1;
   expected_indirect.argument_buffer = argument;
   expected_indirect.count_buffer = count;

   cl_table.pfnDispatch(hList, 2, 3, 4);
   cl_table.pfnExecuteIndirect(
      hList,
      (D3D12DDI_HCOMMANDSIGNATURE){ .pDrvPrivate = (void *)(uintptr_t)0x3000 },
      1, argument, count);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 2);

   d3d12_cmd_bundle_iterate_begin(bundle, &it);
   seen = 0;
   while (d3d12_cmd_bundle_iterate_next(&it, &packet, &data)) {
      CHECK(seen < 2);
      if (seen >= 2)
         break;
      if (seen == 0) {
         CHECK(packet->type == (uint32_t)D3D12_CMD_BUNDLE_PACKET_DISPATCH);
         CHECK(packet->size == packet_size_of(sizeof(expected_dispatch)));
         CHECK(memcmp(data, &expected_dispatch, sizeof(expected_dispatch)) == 0);
      } else {
         CHECK(packet->type ==
               (uint32_t)D3D12_CMD_BUNDLE_PACKET_EXECUTE_INDIRECT);
         CHECK(packet->size == packet_size_of(sizeof(expected_indirect)));
         CHECK(memcmp(data, &expected_indirect, sizeof(expected_indirect)) == 0);
      }
      seen++;
   }
   CHECK(seen == 2);

   close_bundle();
}

/* Bundle 上不允许的入口：不追加命令包，每种入口各写一次原因。 */
static void
case_record_rejected(void)
{
   struct d3d12_cmd_bundle *bundle;
   D3D12DDI_HCOMMANDLIST hList = list_handle();
   D3D12DDI_CPU_DESCRIPTOR_HANDLE view;
   int calls;

   bundle = open_bundle();
   CHECK(bundle != NULL);
   if (bundle == NULL) {
      close_bundle();
      return;
   }

   memset(&view, 0, sizeof(view));
   calls = d3d12_fake_backend_cmd_call_count();
   cl_table.pfnOMSetRenderTargets(hList, 0, NULL, FALSE, NULL);
   cl_table.pfnRsSetViewports(hList, 0, NULL);
   cl_table.pfnRsSetScissorRects(hList, 0, NULL);
   cl_table.pfnClearRenderTargetView(hList, view, NULL, 0, NULL);

   CHECK(d3d12_fake_backend_cmd_call_count() == calls);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 0);
   CHECK(sink_contains("pfnOMSetRenderTargets: bundle command list"));
   CHECK(sink_contains("pfnRsSetViewports: bundle command list"));
   CHECK(sink_contains("pfnRsSetScissorRects: bundle command list"));
   CHECK(sink_contains("pfnClearRenderTargetView: bundle command list"));
   CHECK(sink_contains("not allowed on a bundle"));

   close_bundle();
}

/* ---- 7. 重放：pfnExecuteBundle（命令列表表下标 15） ------------------------ */

/* 探针 `draw_bundle` 关闭时的 6 个包：运行时在 Bundle 开头录的设初始管线状态与拓扑
 * 未定义两个包（初始管线状态取探针建列表时给的那一份），加应用录的设管线状态、三
 * 角形列表、1 个顶点缓冲视图与一次绘制。Bundle 与直接列表两侧都用这 6 次调用，重
 * 放与直接录制的次序才可比。根签名与根常量由调用方先设、Bundle 继承（探针的
 * `draw_bundle` 也这样）；本用例的根签名只有一个参数，重放会核对下标。 */
static void
record_six(D3D12DDI_HCOMMANDLIST hList)
{
   D3D12DDI_VERTEX_BUFFER_VIEW view;

   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 120;
   view.StrideInBytes = 20;

   /* 前两条是运行时录的（假运行时不录，这里按开发板实测的包序录进去）。 */
   cl_table.pfnSetPipelineState(hList, pso_gfx);
   cl_table.pfnIaSetTopology(hList, D3D12DDI_PRIMITIVE_TOPOLOGY_UNDEFINED);
   /* 后四条是应用录的（探针 `draw_bundle` 在 Bundle 里就录这四次）。 */
   cl_table.pfnSetPipelineState(hList, pso_gfx);
   cl_table.pfnIaSetTopology(hList, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   cl_table.pfnIASetVertexBuffers(hList, 0, 1, &view);
   cl_table.pfnDrawInstanced(hList, 6, 1, 0, 0);
}

/* 假后端绘制记录里某一项的条数（"draw:draw" 等项的名字）。 */
static int
draw_calls_named(const char *name)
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

/* 假后端命令记录里某一项的条数与第 nth（从 0 起）条。 */
static int
cmd_records_named(const char *name)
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

static const struct d3d12_fake_backend_cmd_call *
cmd_record_named(const char *name, int nth)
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

/* 从 base 起第一个名为 name 的步骤的下标；没有时返回 -1。 */
static int
step_index(int base, const char *name)
{
   int i;

   for (i = base; i < d3d12_fake_backend_step_count(); i++) {
      const char *step = d3d12_fake_backend_step(i);

      if (step != NULL && strcmp(step, name) == 0)
         return i;
   }
   return -1;
}

/* 绘制记录里最近的一条 name。 */
static const struct d3d12_fake_backend_draw_call *
draw_last_named(const char *name)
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

/* 绑定记录的最近一条（推根常量等四项共用一份记录，按名字找）。 */
static const struct d3d12_fake_backend_bind_call *
bind_last(const char *name)
{
   int n = d3d12_fake_backend_bind_call_count();
   int i;

   for (i = n - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_bind_call *call =
         d3d12_fake_backend_bind_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         return call;
   }
   return NULL;
}

/* 一次录制之后假后端 step 表的名字序列的副本（上限即记录上限）。 */
#define STEP_SNAPSHOT D3D12_FAKE_BACKEND_STEPS
struct step_snapshot {
   const char *names[STEP_SNAPSHOT];
   int count;
};

static void
snapshot_steps(struct step_snapshot *out)
{
   int n = d3d12_fake_backend_step_count();
   int i;

   memset(out, 0, sizeof(*out));
   out->count = n > STEP_SNAPSHOT ? STEP_SNAPSHOT : n;
   for (i = 0; i < out->count; i++)
      out->names[i] = d3d12_fake_backend_step(i);
}

/* 两份次序逐条相同：条数相同，每个名字相同（"两遍之间没有多余调用"的核对）。 */
static void
check_same_steps(const struct step_snapshot *a, const struct step_snapshot *b)
{
   int i;

   if (a->count != b->count) {
      fprintf(stderr, "steps A (%d):", a->count);
      for (i = 0; i < a->count; i++)
         fprintf(stderr, " %s", a->names[i]);
      fprintf(stderr, "\nsteps B (%d):", b->count);
      for (i = 0; i < b->count; i++)
         fprintf(stderr, " %s", b->names[i]);
      fprintf(stderr, "\n");
   }
   CHECK(a->count == b->count);
   for (i = 0; i < a->count && i < b->count; i++)
      CHECK(a->names[i] != NULL && b->names[i] != NULL &&
            strcmp(a->names[i], b->names[i]) == 0);
}

/* 序号为 name 的调用在次序里出现几次。 */
static int
step_count_named(const struct step_snapshot *s, const char *name)
{
   int count = 0;
   int i;

   for (i = 0; i < s->count; i++) {
      if (s->names[i] != NULL && strcmp(s->names[i], name) == 0)
         count++;
   }
   return count;
}

/* 建一张在录制中的 Bundle 列表并用它录下 6 次调用（运行时录的两条在前），关闭之
 * 后交出 bundle 对象。 */
static struct d3d12_cmd_bundle *
record_six_bundle(void)
{
   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));
   memset(direct_mem2, 0, sizeof(direct_mem2));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);
   d3d12_fake_backend_reset();
   record_six(handle_of(list_mem));
   /* 录制没有落进后端：这 6 次调用只在 Bundle 里。 */
   CHECK(d3d12_fake_backend_step_count() == 0);
   close_list(list_mem);
   return bundle_of(list_mem);
}

/* 把直接列表置成"录制中、绘制状态已分配且是复位后的缺省值"。绘制状态按需分配
 * （第一次存输入装配或动态状态时才分配），分配出来的是零值而不是复位缺省；两
 * 种录制的起点要相同，所以先存一次与缺省相同的混合系数把状态建出来，关闭、复
 * 位之后它回到缺省（混合系数 1、1、1、1）并置全部脏位。 */
static void
prepare_direct_list(uint64_t *mem)
{
   FLOAT blend[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

   reset_list(mem, recorder_mem);
   cl_table.pfnOmSetBlendFactor(handle_of(mem), blend);
   close_list(mem);
   reset_list(mem, recorder_mem);
}

/* 调用方先设根签名与根常量：Bundle 继承这两项（探针的 `draw_bundle` 也先设根签名
 * 再执行）。 */
static void
prepare_replay_caller(D3D12DDI_HCOMMANDLIST hList)
{
   cl_table.pfnSetGraphicsRootSignature(
      hList, (D3D12DDI_HROOTSIGNATURE){ .pDrvPrivate = gfx_rs_mem });
   cl_table.pfnSetGraphicsRoot32BitConstant(hList, 0, 0x12345678u, 0);
}

/* 执行两次与直接做两遍的次序相同；同一个 Bundle 换一张直接列表执行，次序与第
 * 一张列表的第一次相同；Bundle 本身不变。 */
static void
case_execute_twice(void)
{
   struct step_snapshot bundle_first, bundle_second, direct_first, direct_second;
   struct step_snapshot other;
   struct d3d12_cmd_bundle *bundle = record_six_bundle();
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);

   CHECK(bundle != NULL);
   if (bundle == NULL) {
      destroy_list(list_mem);
      destroy_recorder(recorder_mem);
      destroy_pool(pool_mem);
      return;
   }
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 6);

   /* 直接列表一：执行两次。根签名与根常量先设（Bundle 继承），不在快照里。 */
   CHECK(create_direct_list(direct_mem) == S_OK);
   prepare_direct_list(direct_mem);
   prepare_replay_caller(hDirect);
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   snapshot_steps(&bundle_first);
   d3d12_fake_backend_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   snapshot_steps(&bundle_second);
   CHECK(bundle_first.count > 0 && bundle_second.count > 0);
   CHECK(step_count_named(&bundle_first, "draw:draw") == 1);
   /* 拓扑包让第二次执行仍然绘制（Bundle 不继承调用方的拓扑类型）。 */
   CHECK(step_count_named(&bundle_second, "draw:draw") == 1);
   CHECK(!sink_contains("the draw is skipped"));
   close_list(direct_mem);

   /* 对照：同一张直接列表复位之后，把 6 次调用直接做两遍（根签名与根常量同样先设）。 */
   prepare_direct_list(direct_mem);
   prepare_replay_caller(hDirect);
   d3d12_fake_backend_reset();
   record_six(hDirect);
   snapshot_steps(&direct_first);
   d3d12_fake_backend_reset();
   record_six(hDirect);
   snapshot_steps(&direct_second);
   check_same_steps(&bundle_first, &direct_first);
   check_same_steps(&bundle_second, &direct_second);
   close_list(direct_mem);

   /* Bundle 本身不变：包数不变；另一张直接列表执行同一个 Bundle，第一次执行
    * 与第一张列表的第一次相同。 */
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 6);
   CHECK(create_direct_list(direct_mem2) == S_OK);
   prepare_direct_list(direct_mem2);
   prepare_replay_caller(handle_of(direct_mem2));
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(handle_of(direct_mem2), hBundle);
   snapshot_steps(&other);
   check_same_steps(&bundle_first, &other);
   CHECK(step_count_named(&other, "draw:draw") == 1);
   close_list(direct_mem2);

   destroy_list(direct_mem2);
   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 继承：Bundle 设管线状态、拓扑与绘制，根签名与根常量沿用调用方的（管线状态不
 * 继承，Bundle 里的绘制要用的那一份在 Bundle 里设）。换成与管线状态摘要不符的根
 * 签名时绘制被拒（原因行是根签名不符），换成同一份时仍然绘制并上传调用方根签名
 * 里的四个双字。 */
static void
case_execute_inherit(void)
{
   struct d3d12_cmd_bundle *bundle;
   const struct d3d12_fake_backend_bind_call *push;
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);
   cl_table.pfnSetPipelineState(hBundle, pso_gfx);
   cl_table.pfnIaSetTopology(hBundle, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   cl_table.pfnDrawInstanced(hBundle, 3, 1, 0, 0);
   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 3);
   close_list(list_mem);

   CHECK(create_direct_list(direct_mem) == S_OK);
   reset_list(direct_mem, recorder_mem);

   /* 调用方的根签名换成与管线状态不符的那一份：重放里的绘制用它，摘要不符时
    * 被拒（Bundle 里没有根签名，只有调用方的）。 */
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnSetGraphicsRootSignature(
      hDirect, (D3D12DDI_HROOTSIGNATURE){ .pDrvPrivate = gfx_rs_empty_mem });
   cl_table.pfnSetGraphicsRoot32BitConstant(hDirect, 0, 0x12345678u, 0);
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(draw_calls_named("draw:draw") == 0);
   CHECK(sink_contains("does not match the pipeline state"));

   /* 换回同一份根签名与一个根常量：绘制仍然录，上传调用方根签名的四个双字。 */
   cl_table.pfnSetGraphicsRootSignature(
      hDirect, (D3D12DDI_HROOTSIGNATURE){ .pDrvPrivate = gfx_rs_mem });
   cl_table.pfnSetGraphicsRoot32BitConstant(hDirect, 0, 0x12345678u, 1);
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(draw_calls_named("draw:draw") == 1);
   push = bind_last("bind:cmd_push_root");
   CHECK(push != NULL && push->dwords == 4);
   CHECK(!sink_contains("the draw is skipped"));

   close_list(direct_mem);
   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 状态留在调用方：执行设了新管线状态的 Bundle 之后，直接列表的管线状态是
 * Bundle 设的那一份，之后直接绘制用它。 */
static void
case_execute_state_stays(void)
{
   struct d3d12_cmd_bundle *bundle;
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);
   D3D12DDI_VERTEX_BUFFER_VIEW view;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);
   cl_table.pfnSetPipelineState(hBundle, pso_gfx2);
   cl_table.pfnIaSetTopology(hBundle, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 2);
   close_list(list_mem);

   /* 调用方先设根签名、根常量、一个顶点缓冲与第一份管线状态。 */
   CHECK(create_direct_list(direct_mem) == S_OK);
   reset_list(direct_mem, recorder_mem);
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 4096;
   view.StrideInBytes = 20;
   cl_table.pfnSetGraphicsRootSignature(
      hDirect, (D3D12DDI_HROOTSIGNATURE){ .pDrvPrivate = gfx_rs_mem });
   cl_table.pfnSetGraphicsRoot32BitConstant(hDirect, 0, 1, 0);
   cl_table.pfnIASetVertexBuffers(hDirect, 0, 1, &view);
   cl_table.pfnSetPipelineState(hDirect, pso_gfx);
   CHECK(d3d12_cmd_list_pipeline((const struct d3d12_cmd_list *)direct_mem) ==
         pso_gfx.pDrvPrivate);

   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(d3d12_cmd_list_pipeline((const struct d3d12_cmd_list *)direct_mem) ==
         pso_gfx2.pDrvPrivate);

   /* 之后的直接绘制用 Bundle 设的管线状态。 */
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawInstanced(hDirect, 3, 1, 0, 0);
   CHECK(draw_calls_named("draw:draw") == 1);
   CHECK(d3d12_cmd_list_gfx_bound((const struct d3d12_cmd_list *)direct_mem) ==
         pso_gfx2.pDrvPrivate);

   close_list(direct_mem);
   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 三个动态状态的命令包：正反两面的模板参考值、深度偏移与条带切断录进 Bundle，
 * 重放时调三个入口、作用在调用方的列表上；执行之后调用方再画，状态留在调用方。 */
static void
case_execute_dynamic_states(void)
{
   struct d3d12_cmd_bundle *bundle;
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);
   D3D12DDI_VERTEX_BUFFER_VIEW view;
   D3D12DDI_INDEX_BUFFER_VIEW ib;
   const struct d3d12_fake_backend_draw_call *call;
   const struct d3d12_cmd_draw_state *state;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);

   /* Bundle 里录设管线状态、三项动态状态、拓扑与一次带索引绘制：管线状态不继承，
    * 在 Bundle 里设；三项动态状态设在它的之后。 */
   cl_table.pfnSetPipelineState(hBundle, pso_gfx);
   cl_table.pfnOmSetFrontAndBackStencilRef(hBundle, 1, 2);
   cl_table.pfnRSSetDepthBias(hBundle, 5.0f, 0.0f, 0.0f);
   cl_table.pfnIASetIndexBufferStripCutValue(
      hBundle, D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF);
   cl_table.pfnIaSetTopology(hBundle,
                             D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   cl_table.pfnDrawIndexedInstanced(hBundle, 6, 1, 0, 0, 0);
   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL && d3d12_cmd_bundle_packet_count(bundle) == 6);
   /* 录制没有落进后端。 */
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   close_list(list_mem);

   /* 调用方设根签名、根常量、顶点与 16 位索引缓冲；管线状态由 Bundle 设。 */
   CHECK(create_direct_list(direct_mem) == S_OK);
   reset_list(direct_mem, recorder_mem);
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 4096;
   view.StrideInBytes = 20;
   memset(&ib, 0, sizeof(ib));
   ib.BufferLocation = TEST_GPU_ADDRESS + 16384;
   ib.SizeInBytes = 1024;
   ib.Format = DXGI_FORMAT_R16_UINT;
   cl_table.pfnSetGraphicsRootSignature(
      hDirect, (D3D12DDI_HROOTSIGNATURE){ .pDrvPrivate = gfx_rs_mem });
   cl_table.pfnSetGraphicsRoot32BitConstant(hDirect, 0, 0x12345678u, 0);
   cl_table.pfnIASetVertexBuffers(hDirect, 0, 1, &view);
   cl_table.pfnIASetIndexBuffer(hDirect, &ib);

   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(draw_calls_named("draw:draw_indexed") == 1);
   CHECK(d3d12_cmd_list_pipeline((const struct d3d12_cmd_list *)direct_mem) ==
         pso_gfx.pDrvPrivate);
   CHECK(!sink_contains("the draw is skipped"));
   /* 重放的那次绘制用 Bundle 设的三项。 */
   call = draw_last_named("draw:set_stencil_reference");
   CHECK(call != NULL && call->stencil_reference_front == 1 &&
         call->stencil_reference_back == 2);
   call = draw_last_named("draw:set_depth_bias");
   CHECK(call != NULL && call->depth_bias_enable == true);
   CHECK(call->depth_bias_constant == 5.0f && call->depth_bias_clamp == 0.0f &&
         call->depth_bias_slope == 0.0f);
   call = draw_last_named("draw:set_topology");
   CHECK(call != NULL && call->restart_enable == true);

   /* 状态留在调用方：三项都记在直接列表的绘制状态上。 */
   state = d3d12_cmd_list_draw_state((const struct d3d12_cmd_list *)direct_mem);
   CHECK(state != NULL);
   CHECK(state->stencil_ref_front == 1 && state->stencil_ref_back == 2);
   CHECK(state->depth_bias_set == true && state->depth_bias_constant == 5.0f);
   CHECK(state->strip_cut_set == true &&
         state->strip_cut_value ==
            (uint32_t)D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF);

   /* 调用方再画一次：命令缓冲里已是 Bundle 设的值，不重发三项中的任何一项。 */
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawIndexedInstanced(hDirect, 6, 1, 0, 0, 0);
   CHECK(draw_calls_named("draw:draw_indexed") == 1);
   CHECK(draw_calls_named("draw:set_stencil_reference") == 0);
   CHECK(draw_calls_named("draw:set_depth_bias") == 0);
   CHECK(draw_calls_named("draw:set_topology") == 0);

   close_list(direct_mem);
   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 开发板实测的序列（探针 `-x12` 的 `opt_bundle`）：Bundle 里是运行时录的设缺省初始
 * 管线状态、拓扑未定义两个包与应用录的深度偏移 (-1000, 0, 0)。调用方在执行之前设
 * 根签名、管线状态、一个视口、一个裁剪框、三角形列表与一个顶点缓冲，执行之后直接
 * 绘制。执行之后调用方的管线状态是缺省初始的那一份、拓扑未定义、深度偏移记为设
 * 过；绘制按"拓扑未设"跳过，后端没有绘制调用。调用方再设管线状态并设拓扑后绘
 * 制，深度偏移回到管线状态的值。 */
static void
case_execute_board_sequence(void)
{
   static const enum d3d12_cmd_bundle_packet_type types[] = {
      D3D12_CMD_BUNDLE_PACKET_SET_PIPELINE_STATE,
      D3D12_CMD_BUNDLE_PACKET_IA_SET_PRIMITIVE_TOPOLOGY,
      D3D12_CMD_BUNDLE_PACKET_RS_SET_DEPTH_BIAS,
   };
   D3D12DDI_VIEWPORT viewport;
   D3D12DDI_RECT scissor;
   struct d3d12_cmd_bundle_iterator it;
   const struct d3d12_cmd_bundle_packet *packet = NULL;
   const struct d3d12_fake_backend_draw_call *call;
   const struct d3d12_cmd_draw_state *state;
   const void *data;
   struct d3d12_cmd_bundle *bundle;
   D3D12DDI_VERTEX_BUFFER_VIEW view;
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);
   unsigned i;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);

   /* Bundle：前两个包是运行时录的（设缺省初始的管线状态、拓扑未定义），第三个是
    * 应用录的深度偏移。假运行时不录前两个包，这里按开发板实测的原样录进去。 */
   cl_table.pfnSetPipelineState(hBundle, pso_default);
   cl_table.pfnIaSetTopology(hBundle, D3D12DDI_PRIMITIVE_TOPOLOGY_UNDEFINED);
   cl_table.pfnRSSetDepthBias(hBundle, -1000.0f, 0.0f, 0.0f);
   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL && d3d12_cmd_bundle_packet_count(bundle) == 3);
   d3d12_cmd_bundle_iterate_begin(bundle, &it);
   for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
      packet = NULL;
      CHECK(d3d12_cmd_bundle_iterate_next(&it, &packet, &data));
      CHECK(packet != NULL &&
            (enum d3d12_cmd_bundle_packet_type)packet->type == types[i]);
   }
   packet = NULL;
   CHECK(!d3d12_cmd_bundle_iterate_next(&it, &packet, &data));
   close_list(list_mem);

   /* 调用方（开发板上的次序）：根签名、管线状态、1 个视口（0, 0, 64, 64）、1 个裁
    * 剪框（0, 0, 64, 64）、三角形列表、槽 0 的 1 个顶点缓冲（步长 20、120 字节）。
    * 开发板上调用方的根签名与应用的管线状态摘要相同（都是空的）；本用例的应用管
    * 线状态带四个根常量，缺省初始管线状态带空根签名。执行之前调用方的根签名取空
    * 的那一份，随后的绘制才与缺省初始管线状态相符、走到拓扑一步。 */
   CHECK(create_direct_list(direct_mem) == S_OK);
   reset_list(direct_mem, recorder_mem);
   memset(&viewport, 0, sizeof(viewport));
   viewport.Width = 64.0f;
   viewport.Height = 64.0f;
   viewport.MaxDepth = 1.0f;
   memset(&scissor, 0, sizeof(scissor));
   scissor.right = 64;
   scissor.bottom = 64;
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 120;
   view.StrideInBytes = 20;
   cl_table.pfnSetGraphicsRootSignature(
      hDirect, (D3D12DDI_HROOTSIGNATURE){ .pDrvPrivate = gfx_rs_empty_mem });
   cl_table.pfnSetPipelineState(hDirect, pso_gfx);
   cl_table.pfnRsSetViewports(hDirect, 1, &viewport);
   cl_table.pfnRsSetScissorRects(hDirect, 1, &scissor);
   cl_table.pfnIaSetTopology(hDirect, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   cl_table.pfnIASetVertexBuffers(hDirect, 0, 1, &view);
   CHECK(d3d12_cmd_list_pipeline((const struct d3d12_cmd_list *)direct_mem) ==
         pso_gfx.pDrvPrivate);

   /* 执行：调用方的管线状态换成缺省初始的那一份，拓扑未定义，深度偏移记为设
    * 过；包里没有绘制，后端没有调用。 */
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(d3d12_cmd_list_pipeline((const struct d3d12_cmd_list *)direct_mem) ==
         pso_default.pDrvPrivate);
   state = d3d12_cmd_list_draw_state((const struct d3d12_cmd_list *)direct_mem);
   CHECK(state != NULL);
   CHECK(!state->topology_set);
   CHECK(state->topology == (uint32_t)D3D12DDI_PRIMITIVE_TOPOLOGY_UNDEFINED);
   CHECK(state->depth_bias_set);
   CHECK(state->depth_bias_constant == -1000.0f &&
         state->depth_bias_clamp == 0.0f && state->depth_bias_slope == 0.0f);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);

   /* 调用方随后的绘制：拓扑未设，跳过；深度偏移没有交到后端。 */
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawInstanced(hDirect, 6, 1, 0, 0);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   CHECK(sink_contains(
      "no topology is set (pfnIaSetTopology), the draw is skipped"));

   /* 调用方再设管线状态（根签名换成与它相符的那一份）并设拓扑后绘制：深度偏移
    * 随设管线状态回到管线状态的值（全 0、开关关）。 */
   cl_table.pfnSetGraphicsRootSignature(
      hDirect, (D3D12DDI_HROOTSIGNATURE){ .pDrvPrivate = gfx_rs_mem });
   cl_table.pfnSetGraphicsRoot32BitConstant(hDirect, 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(hDirect, pso_gfx);
   CHECK(!state->depth_bias_set);
   cl_table.pfnIaSetTopology(hDirect, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawInstanced(hDirect, 6, 1, 0, 0);
   CHECK(draw_calls_named("draw:draw") == 1);
   call = draw_last_named("draw:set_depth_bias");
   CHECK(call != NULL && !call->depth_bias_enable);
   CHECK(call->depth_bias_constant == 0.0f &&
         call->depth_bias_clamp == 0.0f && call->depth_bias_slope == 0.0f);

   close_list(direct_mem);
   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 两个浮点值相同：期望值是 NaN 时实际值也是 NaN 即可，其余按相等比较。 */
static bool
same_float(float value, float expected)
{
   return isnan(expected) ? isnan(value) : value == expected;
}

/* 三个动态状态带出到调用方：Bundle 里只设管线状态与三项、不绘制。执行之后调用方
 * 做带索引绘制，后端收到 Bundle 设的三项；再画一次不重发；调用方再设管线状态后
 * 深度偏移与图元重启按管线状态取（开关关、值全 0、不重启），参考值不变。随后条
 * 带切断、模板参考值与深度偏移的各组取值各录进一个 Bundle 执行一遍，逐值核对调
 * 用方的状态与后端收到的值。 */
static void
case_execute_dynamic_states_leak(void)
{
   /* 条带切断：枚举的三个取值与两个表外值。16 位索引的三角形带上只有 0xFFFF 打开
    * 图元重启；0 之外的不符值关重启，带索引绘制写一次"不符"的原因。 */
   static const struct {
      D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE value;
      bool restart;
   } strip[] = {
      { D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED, false },
      { D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF, true },
      { D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF, false },
      { (D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE)3, false },
      { (D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE)0xffffffffu, false },
   };
   /* 模板参考值：0、1、2、7、255 与越过 8 位的值，两面各一个。 */
   static const struct {
      UINT front;
      UINT back;
   } refs[] = {
      { 0, 0 },
      { 1, 2 },
      { 7, 255 },
      { 256, 257 },
      { 0xffffffffu, 0x80000000u },
   };
   /* 深度偏移：全 0（开关关）、开发板实测的 (-1000, 0, 0)、三个都非 0、只有钳位非
    * 0（开关关）、NaN 与无穷。开关 = 常数项非 0 或斜率项非 0。 */
   static const struct {
      float constant;
      float clamp;
      float slope;
      bool enable;
   } bias[] = {
      { 0.0f, 0.0f, 0.0f, false },
      { -1000.0f, 0.0f, 0.0f, true },
      { 1.5f, 0.25f, 2.0f, true },
      { 0.0f, 0.5f, 0.0f, false },
      { NAN, 0.0f, 0.0f, true },
      { -INFINITY, INFINITY, 0.0f, true },
   };
   struct d3d12_cmd_bundle *bundle;
   const struct d3d12_fake_backend_draw_call *call;
   const struct d3d12_cmd_draw_state *state;
   D3D12DDI_VERTEX_BUFFER_VIEW view;
   D3D12DDI_INDEX_BUFFER_VIEW ib;
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);
   unsigned i;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);

   /* Bundle：设管线状态与三项，不设拓扑、不绘制。 */
   cl_table.pfnSetPipelineState(hBundle, pso_gfx);
   cl_table.pfnOmSetFrontAndBackStencilRef(hBundle, 1, 2);
   cl_table.pfnRSSetDepthBias(hBundle, -1000.0f, 0.0f, 0.0f);
   cl_table.pfnIASetIndexBufferStripCutValue(
      hBundle, D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF);
   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL && d3d12_cmd_bundle_packet_count(bundle) == 4);
   close_list(list_mem);

   /* 调用方：根签名、根常量、顶点缓冲与 16 位索引缓冲。管线状态、拓扑与三项都只
    * 在 Bundle 里设。 */
   CHECK(create_direct_list(direct_mem) == S_OK);
   reset_list(direct_mem, recorder_mem);
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 120;
   view.StrideInBytes = 20;
   memset(&ib, 0, sizeof(ib));
   ib.BufferLocation = TEST_GPU_ADDRESS + 16384;
   ib.SizeInBytes = 1024;
   ib.Format = DXGI_FORMAT_R16_UINT;
   cl_table.pfnSetGraphicsRootSignature(
      hDirect, (D3D12DDI_HROOTSIGNATURE){ .pDrvPrivate = gfx_rs_mem });
   cl_table.pfnSetGraphicsRoot32BitConstant(hDirect, 0, 0x12345678u, 0);
   cl_table.pfnIASetVertexBuffers(hDirect, 0, 1, &view);
   cl_table.pfnIASetIndexBuffer(hDirect, &ib);

   /* 执行：包里没有绘制，后端没有调用；三项都记在调用方上。 */
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   state = d3d12_cmd_list_draw_state((const struct d3d12_cmd_list *)direct_mem);
   CHECK(state != NULL);
   CHECK(state->stencil_ref_front == 1 && state->stencil_ref_back == 2);
   CHECK(state->depth_bias_set && state->depth_bias_constant == -1000.0f);
   CHECK(state->strip_cut_set &&
         state->strip_cut_value ==
            (uint32_t)D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF);

   /* 调用方设拓扑后做带索引绘制：三项都在调用方的命令缓冲里生效。 */
   cl_table.pfnIaSetTopology(hDirect,
                             D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawIndexedInstanced(hDirect, 6, 1, 0, 0, 0);
   CHECK(draw_calls_named("draw:draw_indexed") == 1);
   call = draw_last_named("draw:set_stencil_reference");
   CHECK(call != NULL && call->stencil_reference_front == 1 &&
         call->stencil_reference_back == 2);
   call = draw_last_named("draw:set_depth_bias");
   CHECK(call != NULL && call->depth_bias_enable == true);
   CHECK(call->depth_bias_constant == -1000.0f &&
         call->depth_bias_clamp == 0.0f && call->depth_bias_slope == 0.0f);
   call = draw_last_named("draw:set_topology");
   CHECK(call != NULL && call->restart_enable == true);

   /* 再画一次：命令缓冲里已是 Bundle 设的值，三项都不重发。 */
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawIndexedInstanced(hDirect, 6, 1, 0, 0, 0);
   CHECK(draw_calls_named("draw:draw_indexed") == 1);
   CHECK(draw_calls_named("draw:set_stencil_reference") == 0);
   CHECK(draw_calls_named("draw:set_depth_bias") == 0);
   CHECK(draw_calls_named("draw:set_topology") == 0);

   /* 调用方再设管线状态：深度偏移与图元重启按管线状态取（全 0、开关关、不重
    * 启），参考值不是管线状态的一部分，不变。 */
   cl_table.pfnSetPipelineState(hDirect, pso_gfx);
   CHECK(!state->depth_bias_set && !state->strip_cut_set);
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawIndexedInstanced(hDirect, 6, 1, 0, 0, 0);
   CHECK(draw_calls_named("draw:draw_indexed") == 1);
   call = draw_last_named("draw:set_depth_bias");
   CHECK(call != NULL && !call->depth_bias_enable);
   CHECK(call->depth_bias_constant == 0.0f &&
         call->depth_bias_clamp == 0.0f && call->depth_bias_slope == 0.0f);
   call = draw_last_named("draw:set_topology");
   CHECK(call != NULL && !call->restart_enable);
   call = draw_last_named("draw:set_stencil_reference");
   CHECK(call != NULL && call->stencil_reference_front == 1 &&
         call->stencil_reference_back == 2);

   /* 条带切断逐值：Bundle 是 [设管线状态, 条带切断, 三角形带]。 */
   for (i = 0; i < sizeof(strip) / sizeof(strip[0]); i++) {
      reset_list(list_mem, recorder_mem);
      cl_table.pfnSetPipelineState(hBundle, pso_gfx);
      cl_table.pfnIASetIndexBufferStripCutValue(hBundle, strip[i].value);
      cl_table.pfnIaSetTopology(hBundle,
                                D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      close_list(list_mem);

      d3d12_fake_backend_reset();
      sink_reset();
      cl_table.pfnExecuteBundle(hDirect, hBundle);
      /* 表外的值照存。原因行在重放时写（录进 Bundle 时不核对取值），同一个原因只写
       * 第一次：3 是第一个表外的值。 */
      if ((uint32_t)strip[i].value == 3u)
         CHECK(sink_contains("IBStripCutValue=3 is outside the table"));
      state = d3d12_cmd_list_draw_state(
         (const struct d3d12_cmd_list *)direct_mem);
      CHECK(state != NULL && state->strip_cut_set &&
            state->strip_cut_value == (uint32_t)strip[i].value);

      d3d12_fake_backend_reset();
      sink_reset();
      cl_table.pfnDrawIndexedInstanced(hDirect, 6, 1, 0, 0, 0);
      CHECK(draw_calls_named("draw:draw_indexed") == 1);
      call = draw_last_named("draw:set_topology");
      CHECK(call != NULL && call->restart_enable == strip[i].restart);
      /* 值与索引位宽不符：带索引绘制写一次原因（同一个原因只写第一次，这里是第一
       * 个不符的值）。 */
      if (i == 2)
         CHECK(sink_contains("cannot use it, primitive restart stays off"));
   }

   /* 模板参考值逐值：Bundle 是 [设管线状态, 两面的参考值, 三角形带]。 */
   for (i = 0; i < sizeof(refs) / sizeof(refs[0]); i++) {
      reset_list(list_mem, recorder_mem);
      cl_table.pfnSetPipelineState(hBundle, pso_gfx);
      cl_table.pfnOmSetFrontAndBackStencilRef(hBundle, refs[i].front,
                                              refs[i].back);
      cl_table.pfnIaSetTopology(hBundle,
                                D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      close_list(list_mem);

      d3d12_fake_backend_reset();
      sink_reset();
      cl_table.pfnExecuteBundle(hDirect, hBundle);
      state = d3d12_cmd_list_draw_state(
         (const struct d3d12_cmd_list *)direct_mem);
      CHECK(state != NULL && state->stencil_ref_front == refs[i].front &&
            state->stencil_ref_back == refs[i].back);

      d3d12_fake_backend_reset();
      sink_reset();
      cl_table.pfnDrawIndexedInstanced(hDirect, 6, 1, 0, 0, 0);
      CHECK(draw_calls_named("draw:draw_indexed") == 1);
      call = draw_last_named("draw:set_stencil_reference");
      CHECK(call != NULL && call->stencil_reference_front == refs[i].front &&
            call->stencil_reference_back == refs[i].back);
   }

   /* 深度偏移逐值：Bundle 是 [设管线状态, 深度偏移, 三角形带]。 */
   for (i = 0; i < sizeof(bias) / sizeof(bias[0]); i++) {
      reset_list(list_mem, recorder_mem);
      cl_table.pfnSetPipelineState(hBundle, pso_gfx);
      cl_table.pfnRSSetDepthBias(hBundle, bias[i].constant, bias[i].clamp,
                                 bias[i].slope);
      cl_table.pfnIaSetTopology(hBundle,
                                D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      close_list(list_mem);

      d3d12_fake_backend_reset();
      sink_reset();
      cl_table.pfnExecuteBundle(hDirect, hBundle);
      state = d3d12_cmd_list_draw_state(
         (const struct d3d12_cmd_list *)direct_mem);
      CHECK(state != NULL && state->depth_bias_set);
      CHECK(same_float(state->depth_bias_constant, bias[i].constant));
      CHECK(same_float(state->depth_bias_clamp, bias[i].clamp));
      CHECK(same_float(state->depth_bias_slope, bias[i].slope));

      d3d12_fake_backend_reset();
      sink_reset();
      cl_table.pfnDrawIndexedInstanced(hDirect, 6, 1, 0, 0, 0);
      CHECK(draw_calls_named("draw:draw_indexed") == 1);
      call = draw_last_named("draw:set_depth_bias");
      CHECK(call != NULL && call->depth_bias_enable == bias[i].enable);
      CHECK(same_float(call->depth_bias_constant, bias[i].constant));
      CHECK(same_float(call->depth_bias_clamp, bias[i].clamp));
      CHECK(same_float(call->depth_bias_slope, bias[i].slope));
   }

   close_list(direct_mem);
   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 深度范围双向继承。调用方先设 (0.1, 0.2)，不设界限的 Bundle 里的绘制沿用
 * 它；另一个 Bundle 设 (0.3, 0.4) 而不绘制，执行后调用方的下一次绘制用新值。
 * 两次都有实际 DSV，不能用无 DSV 时的恒通过范围代替这两个断言。 */
static void
case_execute_depth_bounds(void)
{
   static _Alignas(16) unsigned char ds_mem[4096];
   uint64_t ds_heap_mem[128];
   uint64_t ds_res_mem[96];
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_CLEAR_VALUES clear_values;
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 descriptor_heap_desc;
   D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW dsv_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HDESCRIPTORHEAP hDescriptorHeap;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv;
   D3D12DDI_HDEPTHSTENCILSTATE ds;
   D3D12DDI_HPIPELINESTATE pso;
   D3D12DDI_VERTEX_BUFFER_VIEW view;
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);
   const struct d3d12_fake_backend_draw_call *call;
   const struct d3d12_cmd_draw_state *state;
   struct d3d12_cmd_bundle *bundle;
   unsigned char *descriptor_heap_mem = NULL;
   unsigned char *pso_mem = NULL;
   SIZE_T bytes;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));
   memset(ds_heap_mem, 0, sizeof(ds_heap_mem));
   memset(ds_res_mem, 0, sizeof(ds_res_mem));

   /* 一张 64×64、单采样的 D24S8 纹理与一个条目的 DSV 堆。 */
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = TEST_BUFFER_SIZE;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   resource_desc.Width = 64;
   resource_desc.Height = 64;
   resource_desc.DepthOrArraySize = 1;
   resource_desc.MipLevels = 1;
   resource_desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.Layout = D3D12DDI_TL_UNDEFINED;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   memset(&clear_values, 0, sizeof(clear_values));
   clear_values.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   clear_values.DepthStencil.Depth = 1.0f;
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = ds_heap_mem;
   hRTHeap.handle = (void *)(uintptr_t)0x40000741u;
   hResource.pDrvPrivate = ds_res_mem;
   CHECK(core_table.pfnCreateHeapAndResource(
            make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
            &clear_values, session, hResource) == S_OK);

   memset(&descriptor_heap_desc, 0, sizeof(descriptor_heap_desc));
   descriptor_heap_desc.Type = D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV;
   descriptor_heap_desc.NumDescriptors = 1;
   descriptor_heap_desc.Flags = D3D12DDI_DESCRIPTOR_HEAP_FLAG_NONE;
   descriptor_heap_desc.NodeMask = 1;
   bytes = core_table.pfnCalcPrivateDescriptorHeapSize(make_device(),
                                                       &descriptor_heap_desc);
   CHECK(bytes > 0);
   descriptor_heap_mem = (unsigned char *)calloc(1, bytes);
   CHECK(descriptor_heap_mem != NULL);
   memset(&hDescriptorHeap, 0, sizeof(hDescriptorHeap));
   hDescriptorHeap.pDrvPrivate = descriptor_heap_mem;
   CHECK(core_table.pfnCreateDescriptorHeap(make_device(), &descriptor_heap_desc,
                                            hDescriptorHeap) == S_OK);
   dsv = core_table.pfnGetCPUDescriptorHandleForHeapStart(make_device(),
                                                          hDescriptorHeap);
   memset(&dsv_desc, 0, sizeof(dsv_desc));
   dsv_desc.hDrvResource.pDrvPrivate = ds_res_mem;
   dsv_desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   dsv_desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   dsv_desc.Flags = D3D12DDI_CREATE_DSV_FLAG_NONE;
   dsv_desc.Tex2D.MipSlice = 0;
   dsv_desc.Tex2D.FirstArraySlice = 0;
   dsv_desc.Tex2D.ArraySize = 1;
   core_table.pfnCreateDepthStencilView(make_device(), &dsv_desc, dsv);
   pso = create_gfx_pso_depth_bounds(&pso_mem, ds_mem, &ds);

   /* Bundle 一：管线状态、拓扑与一次绘制，没有深度范围包。 */
   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);
   cl_table.pfnSetPipelineState(hBundle, pso);
   cl_table.pfnIaSetTopology(hBundle, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   cl_table.pfnDrawInstanced(hBundle, 3, 1, 0, 0);
   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL && d3d12_cmd_bundle_packet_count(bundle) == 3);
   close_list(list_mem);

   /* 调用方：根签名、根常量、顶点缓冲、实际 DSV 与起始界限。 */
   CHECK(create_direct_list(direct_mem) == S_OK);
   prepare_direct_list(direct_mem);
   prepare_replay_caller(hDirect);
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 120;
   view.StrideInBytes = 20;
   cl_table.pfnIASetVertexBuffers(hDirect, 0, 1, &view);
   cl_table.pfnOMSetRenderTargets(hDirect, 0, NULL, FALSE, &dsv);
   cl_table.pfnOMSetDepthBounds(hDirect, 0.1f, 0.2f);

   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(draw_calls_named("draw:draw") == 1);
   CHECK(draw_calls_named("draw:set_depth_bounds") == 1);
   call = draw_last_named("draw:set_depth_bounds");
   CHECK(call != NULL && call->depth_bounds_min == 0.1f &&
         call->depth_bounds_max == 0.2f);
   call = draw_last_named("draw:begin_rendering");
   CHECK(call != NULL && call->depth_attach);
   CHECK(!sink_contains("the draw is skipped"));

   /* Bundle 二：只改管线状态、拓扑与深度范围，不绘制；值在执行后带出。 */
   reset_list(list_mem, recorder_mem);
   cl_table.pfnSetPipelineState(hBundle, pso);
   cl_table.pfnIaSetTopology(hBundle, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   cl_table.pfnOMSetDepthBounds(hBundle, 0.3f, 0.4f);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 3);
   close_list(list_mem);

   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   state = d3d12_cmd_list_draw_state((const struct d3d12_cmd_list *)direct_mem);
   CHECK(state != NULL && state->depth_bounds_min == 0.3f &&
         state->depth_bounds_max == 0.4f);

   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawInstanced(hDirect, 3, 1, 0, 0);
   CHECK(draw_calls_named("draw:draw") == 1);
   CHECK(draw_calls_named("draw:set_depth_bounds") == 1);
   call = draw_last_named("draw:set_depth_bounds");
   CHECK(call != NULL && call->depth_bounds_min == 0.3f &&
         call->depth_bounds_max == 0.4f);
   CHECK(!sink_contains("the draw is skipped"));

   close_list(direct_mem);
   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   d3d12_pipeline_destroy(make_device(), pso);
   d3d12_depth_stencil_state_destroy(make_device(), ds);
   free(pso_mem);
   core_table.pfnDestroyDescriptorHeap(make_device(), hDescriptorHeap);
   free(descriptor_heap_mem);
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 探针 `opt_bundle` 现行的序列：Bundle 里先是运行时录的设初始管线状态与拓扑未定义
 * 两个包，再是应用录的设管线状态、三角形列表、顶点缓冲、深度偏移 (-1000, 0, 0)
 * 与一次绘制，共 7 个包；包内那次绘制就带上深度偏移（应用的设管线状态覆盖初始的
 * 那一份，深度偏移设在它之后）。执行之后调用方不再设任何状态再画一次，同样画出，
 * 深度偏移与拓扑都不重发。 */
static void
case_execute_probe_sequence(void)
{
   D3D12DDI_VIEWPORT viewport;
   D3D12DDI_RECT scissor;
   struct d3d12_cmd_bundle *bundle;
   const struct d3d12_fake_backend_draw_call *call;
   const struct d3d12_cmd_draw_state *state;
   D3D12DDI_VERTEX_BUFFER_VIEW view;
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);

   /* Bundle：先是运行时录的两条（设缺省初始管线状态、拓扑未定义；假运行时不录，
    * 这里按开发板实测的包序录进去），再是应用的五次调用，深度偏移设在设管线状态
    * 之后，最后画一次。 */
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 120;
   view.StrideInBytes = 20;
   cl_table.pfnSetPipelineState(hBundle, pso_default);
   cl_table.pfnIaSetTopology(hBundle, D3D12DDI_PRIMITIVE_TOPOLOGY_UNDEFINED);
   cl_table.pfnSetPipelineState(hBundle, pso_gfx);
   cl_table.pfnIaSetTopology(hBundle, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   cl_table.pfnIASetVertexBuffers(hBundle, 0, 1, &view);
   cl_table.pfnRSSetDepthBias(hBundle, -1000.0f, 0.0f, 0.0f);
   cl_table.pfnDrawInstanced(hBundle, 6, 1, 0, 0);
   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL && d3d12_cmd_bundle_packet_count(bundle) == 7);
   close_list(list_mem);

   /* 调用方只设 Bundle 继承的三项：根签名与根常量、视口、裁剪框。 */
   CHECK(create_direct_list(direct_mem) == S_OK);
   reset_list(direct_mem, recorder_mem);
   memset(&viewport, 0, sizeof(viewport));
   viewport.Width = 64.0f;
   viewport.Height = 64.0f;
   viewport.MaxDepth = 1.0f;
   memset(&scissor, 0, sizeof(scissor));
   scissor.right = 64;
   scissor.bottom = 64;
   cl_table.pfnSetGraphicsRootSignature(
      hDirect, (D3D12DDI_HROOTSIGNATURE){ .pDrvPrivate = gfx_rs_mem });
   cl_table.pfnSetGraphicsRoot32BitConstant(hDirect, 0, 0x12345678u, 0);
   cl_table.pfnRsSetViewports(hDirect, 1, &viewport);
   cl_table.pfnRsSetScissorRects(hDirect, 1, &scissor);

   /* 执行：包内那次绘制用上深度偏移。 */
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(draw_calls_named("draw:draw") == 1);
   call = draw_last_named("draw:set_depth_bias");
   CHECK(call != NULL && call->depth_bias_enable == true);
   CHECK(call->depth_bias_constant == -1000.0f &&
         call->depth_bias_clamp == 0.0f && call->depth_bias_slope == 0.0f);
   state = d3d12_cmd_list_draw_state((const struct d3d12_cmd_list *)direct_mem);
   CHECK(state != NULL && state->topology_set && state->depth_bias_set);
   CHECK(d3d12_cmd_list_pipeline((const struct d3d12_cmd_list *)direct_mem) ==
         pso_gfx.pDrvPrivate);

   /* 调用方不再设任何状态再画一次：同样画出，深度偏移与拓扑都不重发。 */
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawInstanced(hDirect, 6, 1, 0, 0);
   CHECK(draw_calls_named("draw:draw") == 1);
   CHECK(draw_calls_named("draw:set_depth_bias") == 0);
   CHECK(draw_calls_named("draw:set_topology") == 0);

   close_list(direct_mem);
   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 视图实例掩码的继承与带出：Bundle 不继承调用方的掩码，重放开始前调用方的掩码置 0
 * （带掩码标志的管线状态在 Bundle 里选不出视图，里面的绘制跳过）；执行之后调用方
 * 的掩码是 0，不恢复执行之前的值，调用方接着画也跳过。Bundle 里设了掩码时里面的
 * 绘制按它选视图，执行之后 Bundle 设的值留在调用方。 */
static void
case_execute_view_instance_mask(void)
{
   static const D3D12DDI_VIEW_INSTANCE_LOCATION locations[2] = {
      { 0, 0 }, { 0, 1 }
   };
   unsigned char *vinst_mem = NULL;
   D3D12DDI_HPIPELINESTATE pso_vinst = create_vinst_pso(
      &vinst_mem, locations, 2,
      D3D12DDI_VIEW_INSTANCING_FLAG_ENABLE_VIEW_INSTANCE_MASKING);
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);
   const struct d3d12_cmd_draw_state *state;
   const struct d3d12_fake_backend_draw_call *call;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);
   /* Bundle 一：设管线状态与拓扑、一次绘制，不设掩码。 */
   cl_table.pfnSetPipelineState(hBundle, pso_vinst);
   cl_table.pfnIaSetTopology(hBundle, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   cl_table.pfnDrawInstanced(hBundle, 3, 1, 0, 0);
   close_list(list_mem);

   /* 调用方：根签名与根常量、带掩码标志的管线状态、掩码 0x3。 */
   CHECK(create_direct_list(direct_mem) == S_OK);
   reset_list(direct_mem, recorder_mem);
   cl_table.pfnSetGraphicsRootSignature(
      hDirect, (D3D12DDI_HROOTSIGNATURE){ .pDrvPrivate = gfx_rs_mem });
   cl_table.pfnSetGraphicsRoot32BitConstant(hDirect, 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(hDirect, pso_vinst);
   cl_table.pfnSetViewInstanceMask(hDirect, 0x3);
   state = d3d12_cmd_list_draw_state((const struct d3d12_cmd_list *)direct_mem);
   CHECK(state != NULL && state->view_instance_mask == 0x3u);

   /* 执行一：Bundle 不继承掩码，按 0 处理的绘制选不出视图、跳过；执行之后调用方
    * 的掩码是 0。 */
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(draw_calls_named("draw:draw") == 0);
   CHECK(draw_calls_named("draw:begin_rendering") == 0);
   state = d3d12_cmd_list_draw_state((const struct d3d12_cmd_list *)direct_mem);
   CHECK(state != NULL && state->view_instance_mask == 0u);

   /* 调用方不再设掩码就画：掩码仍是 0，跳过。 */
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawInstanced(hDirect, 3, 1, 0, 0);
   CHECK(draw_calls_named("draw:draw") == 0);
   CHECK(draw_calls_named("draw:begin_rendering") == 0);

   /* 调用方设掩码 0x3 再画：层掩码 0x3、变体下标 2，通道与图形状态的视图掩码
    * 都是 0x3。 */
   cl_table.pfnSetViewInstanceMask(hDirect, 0x3);
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawInstanced(hDirect, 3, 1, 0, 0);
   CHECK(draw_calls_named("draw:draw") == 1);
   call = draw_last_named("draw:begin_rendering");
   CHECK(call != NULL && call->view_mask == 0x3u);
   call = draw_last_named("draw:set_gfx_state");
   CHECK(call != NULL && call->gfx_view_mask == 0x3u);
   CHECK(d3d12_cmd_list_gfx_variant(
            (const struct d3d12_cmd_list *)direct_mem) == 2);

   /* 调用方把掩码设成 0x1；Bundle 二：设管线状态、拓扑、掩码 0x2 与一次绘制。执
    * 行后调用方是 0x2（Bundle 设过的值带出），里面那次绘制按 0x2（层 1、变体下标
    * 1）。 */
   cl_table.pfnSetViewInstanceMask(hDirect, 0x1);
   reset_list(list_mem, recorder_mem);
   cl_table.pfnSetPipelineState(hBundle, pso_vinst);
   cl_table.pfnIaSetTopology(hBundle, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   cl_table.pfnSetViewInstanceMask(hBundle, 0x2);
   cl_table.pfnDrawInstanced(hBundle, 3, 1, 0, 0);
   close_list(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(draw_calls_named("draw:draw") == 1);
   call = draw_last_named("draw:begin_rendering");
   CHECK(call != NULL && call->view_mask == 0x2u);
   call = draw_last_named("draw:set_gfx_state");
   CHECK(call != NULL && call->gfx_view_mask == 0x2u);
   CHECK(d3d12_cmd_list_gfx_variant(
            (const struct d3d12_cmd_list *)direct_mem) == 1);
   state = d3d12_cmd_list_draw_state((const struct d3d12_cmd_list *)direct_mem);
   CHECK(state != NULL && state->view_instance_mask == 0x2u);

   /* 调用方随后不再设掩码再画：仍是 Bundle 设的 0x2。Bundle 里那次绘制开着的通
    * 道视图掩码相同，这次绘制接着用，不重开通道。 */
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnDrawInstanced(hDirect, 3, 1, 0, 0);
   CHECK(draw_calls_named("draw:draw") == 1);
   CHECK(draw_calls_named("draw:begin_rendering") == 0);

   /* Bundle 里设的掩码全部 32 位原样存进调用方的状态，有效层掩码只看低两位：0
    * 与只有高位的那一份选不出视图，调用方随后的绘制跳过；全 1 等同 0x3。 */
   {
      static const struct {
         uint32_t mask;
         uint32_t effective; /* 有效层掩码；0 表示选不出视图 */
      } cases[] = {
         { 0u, 0u }, { 0x1u, 0x1u }, { 0x80000000u, 0u }, { 0xffffffffu, 0x3u },
      };
      unsigned i;

      for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
         reset_list(list_mem, recorder_mem);
         cl_table.pfnSetPipelineState(hBundle, pso_vinst);
         cl_table.pfnSetViewInstanceMask(hBundle, cases[i].mask);
         close_list(list_mem);
         d3d12_fake_backend_reset();
         sink_reset();
         cl_table.pfnExecuteBundle(hDirect, hBundle);
         state = d3d12_cmd_list_draw_state(
            (const struct d3d12_cmd_list *)direct_mem);
         CHECK(state != NULL && state->view_instance_mask == cases[i].mask);
         /* 拓扑不继承：执行之后由调用方补设。 */
         cl_table.pfnIaSetTopology(hDirect,
                                   D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
         cl_table.pfnDrawInstanced(hDirect, 3, 1, 0, 0);
         CHECK(draw_calls_named("draw:draw") ==
               (cases[i].effective != 0u ? 1 : 0));
         if (cases[i].effective != 0u) {
            call = draw_last_named("draw:begin_rendering");
            CHECK(call != NULL && call->view_mask == cases[i].effective);
         }
      }
   }

   close_list(direct_mem);
   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   d3d12_pipeline_destroy(make_device(), pso_vinst);
   free(vinst_mem);
}

/* 一份只有 DRAW 的命令签名，步长 16（图形签名的一支）。 */
static HRESULT
create_draw_signature(uint64_t *mem)
{
   D3D12DDI_INDIRECT_ARGUMENT_DESC desc;
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 args;
   D3D12DDI_HCOMMANDSIGNATURE h;

   memset(&desc, 0, sizeof(desc));
   desc.Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW;
   memset(&args, 0, sizeof(args));
   args.ByteStride = 16;
   args.NumArgumentDescs = 1;
   args.pArgumentDescs = &desc;
   memset(mem, 0, 16 * sizeof(uint64_t));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return core_table.pfnCreateCommandSignature(make_device(), &args, h);
}

/* Bundle 里录一个绘制签名、不带计数的间接执行：在直接列表上重放后录到同一次
 * 间接绘制，字段与 Bundle 里存的取值相同（重放走同一个执行入口）。 */
static void
case_execute_indirect_draw(void)
{
   uint64_t sig_mem[16];
   D3D12DDI_HCOMMANDSIGNATURE hSig;
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);
   D3D12DDIARG_BUFFER_PLACEMENT argument;
   const struct d3d12_fake_backend_draw_call *call;
   struct d3d12_cmd_bundle *bundle;
   void *backend;
   uint64_t base;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);
   CHECK(create_draw_signature(sig_mem) == S_OK);
   hSig = (D3D12DDI_HCOMMANDSIGNATURE){ .pDrvPrivate = sig_mem };

   /* 管线状态与拓扑都不继承：两者与间接执行都录进 Bundle。 */
   cl_table.pfnSetPipelineState(hBundle, pso_gfx);
   cl_table.pfnIaSetTopology(hBundle, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   memset(&argument, 0, sizeof(argument));
   argument.BaseAddress.UMD.hResource.pDrvPrivate = res_mem;
   argument.BaseAddress.UMD.Offset = 0;
   cl_table.pfnExecuteIndirect(hBundle, hSig, 1, argument,
                               (D3D12DDIARG_BUFFER_PLACEMENT){ 0 });
   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL && d3d12_cmd_bundle_packet_count(bundle) == 3);
   /* 录制没有落进后端：唯一的一次调用只在 Bundle 里。 */
   CHECK(d3d12_fake_backend_draw_call_count() == 0);
   close_list(list_mem);

   CHECK(create_direct_list(direct_mem) == S_OK);
   reset_list(direct_mem, recorder_mem);
   cl_table.pfnSetGraphicsRootSignature(
      hDirect, (D3D12DDI_HROOTSIGNATURE){ .pDrvPrivate = gfx_rs_mem });
   cl_table.pfnSetGraphicsRoot32BitConstant(hDirect, 0, 0x12345678u, 0);

   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(draw_calls_named("draw:draw_indirect") == 1);
   CHECK(!sink_contains("the draw is skipped"));
   call = draw_last_named("draw:draw_indirect");
   backend = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)res_mem, &base);
   CHECK(call != NULL && backend != NULL);
   CHECK(call != NULL && !call->indirect_indexed);
   CHECK(call != NULL && call->indirect_buffer == backend &&
         call->indirect_offset == base && call->indirect_count_buffer == NULL);
   CHECK(call != NULL && call->indirect_max_count == 1 &&
         call->indirect_stride == 16);

   close_list(direct_mem);
   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
   core_table.pfnDestroyCommandSignature(make_device(), hSig);
}

/* 在 Bundle 上调 ExecuteBundle、执行还在录制中的 Bundle：都不重放，各写一次
 * 原因（同一个原因调两次只写一行）。 */
static void
case_execute_rejects(void)
{
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);
   int steps;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);
   CHECK(create_direct_list(direct_mem) == S_OK);
   reset_list(direct_mem, recorder_mem);

   /* 在 Bundle 上调 ExecuteBundle：调用方是 Bundle，不重放。第二个参数给一张
    * 直接列表，确认先报的是"包不能执行包"。 */
   d3d12_fake_backend_reset();
   sink_reset();
   steps = d3d12_fake_backend_step_count();
   cl_table.pfnExecuteBundle(hBundle, hDirect);
   cl_table.pfnExecuteBundle(hBundle, hDirect);
   CHECK(d3d12_fake_backend_step_count() == steps);
   CHECK(sink_count("a bundle cannot execute another bundle") == 1);

   /* 执行还在录制中的 Bundle：不是已关闭，不重放。 */
   d3d12_fake_backend_reset();
   sink_reset();
   steps = d3d12_fake_backend_step_count();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(d3d12_fake_backend_step_count() == steps);
   CHECK(sink_count("only a closed bundle can be executed") == 1);

   close_list(list_mem);
   close_list(direct_mem);
   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 设描述符堆的重放：Bundle 里设的堆与调用方的堆不同，写一行原因、跳过这一条
 * （编程指南要求 Bundle 与调用方用同一组堆）。Bundle 的录制只复制句柄、不核对
 * 堆对象，重放的比较也只比句柄，因此这里用一个哨兵句柄就够，不必建出堆。 */
static void
case_execute_heaps(void)
{
   struct d3d12_cmd_bundle *bundle;
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   const struct d3d12_root_heaps *heaps;
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);
   int steps;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = (void *)(uintptr_t)0x5000;

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);
   cl_table.pfnSetDescriptorHeaps(hBundle, 1, &hHeap);
   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 1);
   close_list(list_mem);

   CHECK(create_direct_list(direct_mem) == S_OK);
   reset_list(direct_mem, recorder_mem);

   /* 调用方没有设过堆：重放跳过这一条并写一行原因，堆状态不动。 */
   d3d12_fake_backend_reset();
   sink_reset();
   steps = d3d12_fake_backend_step_count();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(d3d12_fake_backend_step_count() == steps);
   CHECK(sink_contains("a bundle must use the heaps of its parent list"));
   heaps = d3d12_cmd_list_root_heaps((const struct d3d12_cmd_list *)direct_mem);
   CHECK(heaps != NULL && heaps->cbv_srv_uav == NULL && heaps->sampler == NULL);

   close_list(direct_mem);
   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* 流输出：Bundle 上设目标被允许清单拒绝（写一行原因、不录），直接列表设好目标
 * 之后执行含带流输出绘制的 Bundle，重放的绘制准备在调用方的列表上绑四个槽并开始
 * 变换反馈，关闭时结束在结束通道之前。 */
static void
case_execute_stream_output(void)
{
   D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW view;
   struct d3d12_cmd_bundle *bundle;
   const struct d3d12_fake_backend_cmd_call *begin;
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);
   int base;
   int end_at, close_at;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);
   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL);

   /* Bundle 上设目标：允许清单之外，写一行原因，命令包不增。 */
   memset(&view, 0, sizeof(view));
   view.BufferLocation = TEST_GPU_ADDRESS;
   view.SizeInBytes = 96;
   view.BufferFilledSizeLocation = TEST_GPU_ADDRESS + 4096;
   cl_table.pfnSOSetTargets(hBundle, 0, 1, &view);
   CHECK(sink_contains("not allowed on a bundle"));
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 0);

   /* Bundle：带流输出的管线状态、拓扑与一次绘制。 */
   cl_table.pfnSetPipelineState(hBundle, pso_gfx_so);
   cl_table.pfnIaSetTopology(hBundle, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   cl_table.pfnDrawInstanced(hBundle, 3, 1, 0, 0);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 3);
   close_list(list_mem);

   /* 直接列表：根签名与根常量，然后设目标、执行 Bundle。 */
   CHECK(create_direct_list(direct_mem) == S_OK);
   reset_list(direct_mem, recorder_mem);
   cl_table.pfnSetGraphicsRootSignature(
      hDirect, (D3D12DDI_HROOTSIGNATURE){ .pDrvPrivate = gfx_rs_mem });
   cl_table.pfnSetGraphicsRoot32BitConstant(hDirect, 0, 0x12345678u, 0);
   cl_table.pfnSetPipelineState(hDirect, pso_gfx);

   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnSOSetTargets(hDirect, 0, 1, &view);
   CHECK(d3d12_fake_backend_step_count() == 0);
   CHECK(!sink_contains("not allowed on a bundle"));

   /* 重放：换管线状态、绑着色器与图形状态、绑槽、开始、拓扑、绘制，换管线状态
    * 之前没有活动的变换反馈，因此总表里没有结束。 */
   base = d3d12_fake_backend_step_count();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(draw_calls_named("draw:draw") == 1);
   CHECK(cmd_records_named("cmd:begin_xfb") == 1);
   CHECK(cmd_records_named("cmd:end_xfb") == 0);
   CHECK(cmd_records_named("cmd:bind_xfb_buffers") == 1);
   {
      const struct d3d12_fake_backend_cmd_call *bind =
         cmd_record_named("cmd:bind_xfb_buffers", 0);

      CHECK(bind != NULL && bind->xfb_slots[0] != NULL &&
            bind->xfb_sizes[0] == 96);
      CHECK(bind != NULL && bind->xfb_slots[1] == NULL);
   }
   begin = cmd_record_named("cmd:begin_xfb", 0);
   CHECK(begin != NULL && begin->xfb_offsets[0] == 4096);
   CHECK(step_index(base, "draw:bind_gfx_shaders") >= 0);
   CHECK(step_index(base, "draw:bind_gfx_shaders") <
         step_index(base, "cmd:bind_xfb_buffers"));
   CHECK(step_index(base, "cmd:begin_xfb") <
         step_index(base, "draw:set_topology"));
   CHECK(step_index(base, "cmd:begin_xfb") < step_index(base, "draw:draw"));

   /* 关闭：结束在结束通道之前。 */
   base = d3d12_fake_backend_step_count();
   close_list(direct_mem);
   end_at = step_index(base, "cmd:end_xfb");
   close_at = step_index(base, "draw:end_rendering");
   CHECK(end_at >= 0 && close_at >= 0 && end_at < close_at);
   CHECK(cmd_records_named("cmd:end_xfb") == 1);

   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* ---- 8. 光线追踪的两项：pfnSetPipelineState1 与 pfnDispatchRays ------------- */

/* 一份派发描述：四块表的起点按 64 字节对齐、步长是 32 的倍数，线程网格 16x16x1。
 * 取值取自 expect_rtp_d3d12.txt 的 "DispatchRays argument checks" 一节（ok 16x16
 * 一行）与探针的光线追踪着色器表（光线生成记录 32 字节、未命中步长 32、命中组步
 * 长 64、可调用步长 32）。 */
static void
ray_dispatch_desc(D3D12DDIARG_DISPATCH_RAYS_0054 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->RayGenerationShaderRecord.StartAddress = 0x10000ull;
   desc->RayGenerationShaderRecord.SizeInBytes = 32;
   desc->MissShaderTable.StartAddress = 0x10100ull;
   desc->MissShaderTable.SizeInBytes = 64;
   desc->MissShaderTable.StrideInBytes = 32;
   desc->HitGroupTable.StartAddress = 0x10200ull;
   desc->HitGroupTable.SizeInBytes = 128;
   desc->HitGroupTable.StrideInBytes = 64;
   desc->CallableShaderTable.StartAddress = 0x10300ull;
   desc->CallableShaderTable.SizeInBytes = 32;
   desc->CallableShaderTable.StrideInBytes = 32;
   desc->Width = 16;
   desc->Height = 16;
   desc->Depth = 1;
}

/* 三次调用：设光追管线状态、光追派发、句柄为空的设光追管线状态。Bundle 与直接列
 * 表两侧都做这三次，重放与直接录制的结果才可比。 */
static void
record_rays(D3D12DDI_HCOMMANDLIST hList,
            D3D12DDI_HSTATEOBJECT_0054 hStateObject,
            const D3D12DDIARG_DISPATCH_RAYS_0054 *desc)
{
   cl_table.pfnSetPipelineState1(hList, hStateObject);
   cl_table.pfnDispatchRays(hList, desc);
   cl_table.pfnSetPipelineState1(hList, (D3D12DDI_HSTATEOBJECT_0054){ 0 });
}

/* Bundle 上录三项、直接列表上重放一次：重放写出的原因行与直接做同样三次调用逐字
 * 相同，后端两侧都没有收到调用（句柄指向的对象没有建成，两侧都在入口里核出这一
 * 点），当前管线状态两侧都还是空的。 */
static void
case_rays(void)
{
   static char direct_text[sizeof(sink_buf)];
   static char replay_text[sizeof(sink_buf)];
   struct d3d12_cmd_bundle *bundle;
   struct d3d12_cmd_bundle_iterator it;
   const struct d3d12_cmd_bundle_packet *packet;
   const void *data;
   D3D12DDI_HCOMMANDLIST hBundle = handle_of(list_mem);
   D3D12DDI_HCOMMANDLIST hDirect = handle_of(direct_mem);
   D3D12DDI_HSTATEOBJECT_0054 hStateObject;
   D3D12DDIARG_DISPATCH_RAYS_0054 desc;
   int calls;
   uint32_t seen;

   memset(&hStateObject, 0, sizeof(hStateObject));
   /* 句柄取一份建成的图形管线状态的指针：对象头的建成标记是图形管线状态的那一
    * 个，不是光追状态对象的（与 d3d12_cmd_rays_test.c 的"不是光追管线状态的对
    * 象"一例同一做法）。真正的光追状态对象要用 6796 字节的 DXIL 库与两百余行建
    * 立步骤，那些在 d3d12_cmd_rays_test.c 与 d3d12_rt_state_object_test.c 里。 */
   hStateObject.pDrvPrivate = pso_gfx.pDrvPrivate;
   ray_dispatch_desc(&desc);

   d3d12_fake_backend_reset();
   sink_reset();
   memset(pool_mem, 0, sizeof(pool_mem));
   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(list_mem, 0, sizeof(list_mem));
   memset(direct_mem, 0, sizeof(direct_mem));

   CHECK(create_pool_at(pool_mem) == S_OK);
   CHECK(create_recorder_at(recorder_mem, D3D12DDI_COMMAND_QUEUE_FLAG_3D) ==
         S_OK);
   set_recorder_target(recorder_mem, pool_mem);
   CHECK(create_bundle_list(list_mem) == S_OK);
   reset_list(list_mem, recorder_mem);
   bundle = bundle_of(list_mem);
   CHECK(bundle != NULL);
   if (bundle == NULL) {
      destroy_list(list_mem);
      destroy_recorder(recorder_mem);
      destroy_pool(pool_mem);
      return;
   }

   /* 录制：三项都只在 Bundle 里录包，后端一条调用都没有收到，也没有"不允许在
    * Bundle 上"的原因行（编程指南的调用表与光线追踪规范允许这两项）。 */
   calls = d3d12_fake_backend_cmd_call_count();
   record_rays(hBundle, hStateObject, &desc);
   CHECK(d3d12_fake_backend_cmd_call_count() == calls);
   CHECK(!sink_contains("not allowed on a bundle"));
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 3);

   d3d12_cmd_bundle_iterate_begin(bundle, &it);
   seen = 0;
   while (d3d12_cmd_bundle_iterate_next(&it, &packet, &data)) {
      if (seen == 1) {
         const struct d3d12_cmd_bundle_dispatch_rays *p = data;

         CHECK(packet->type ==
               (uint32_t)D3D12_CMD_BUNDLE_PACKET_DISPATCH_RAYS);
         /* 包的内存就是整份描述：字节数与 DDI 结构相同、内容逐字节相同。 */
         CHECK(packet->size ==
               packet_size_of(sizeof(D3D12DDIARG_DISPATCH_RAYS_0054)));
         CHECK(memcmp(&p->desc, &desc, sizeof(desc)) == 0);
      } else {
         const struct d3d12_cmd_bundle_set_pipeline_state1 *p = data;

         CHECK(packet->type ==
               (uint32_t)D3D12_CMD_BUNDLE_PACKET_SET_PIPELINE_STATE1);
         CHECK(packet->size == packet_size_of(sizeof(*p)));
         if (seen == 0)
            CHECK(p->state_object.pDrvPrivate == hStateObject.pDrvPrivate);
         else
            CHECK(p->state_object.pDrvPrivate == NULL);
      }
      seen++;
   }
   CHECK(seen == 3);

   /* 没有描述的派发：写一行原因、不录包（与直接列表同一口径）。 */
   cl_table.pfnDispatchRays(hBundle, NULL);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 3);
   CHECK(sink_contains("pDesc is NULL"));
   close_list(list_mem);

   /* 对照：同一张直接列表复位之后把三次调用直接做一遍。 */
   CHECK(create_direct_list(direct_mem) == S_OK);
   reset_list(direct_mem, recorder_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   record_rays(hDirect, hStateObject, &desc);
   calls = d3d12_fake_backend_cmd_call_count();
   CHECK(calls == 0);
   CHECK(sink_contains("pfnSetPipelineState1: command list"));
   CHECK(sink_contains("is not a created ray tracing pipeline state object"));
   CHECK(sink_contains("hStateObject is NULL"));
   CHECK(sink_contains("pfnDispatchRays: command list"));
   CHECK(sink_contains("is not a ray tracing pipeline state object"));
   CHECK(d3d12_cmd_list_pipeline(
            (const struct d3d12_cmd_list *)direct_mem) == NULL);
   sink_strip_times(direct_text, sink_buf);
   close_list(direct_mem);

   /* 重放：复位之后执行 Bundle，原因行与后端调用与上面那一遍相同。 */
   reset_list(direct_mem, recorder_mem);
   d3d12_fake_backend_reset();
   sink_reset();
   cl_table.pfnExecuteBundle(hDirect, hBundle);
   CHECK(d3d12_fake_backend_cmd_call_count() == calls);
   /* 逐行比较时去掉行首的时刻：两遍之间可能跨过一个毫秒边界。 */
   sink_strip_times(replay_text, sink_buf);
   CHECK(strcmp(direct_text, replay_text) == 0);
   if (strcmp(direct_text, replay_text) != 0)
      fprintf(stderr, "direct:\n%s\nreplayed:\n%s\n", direct_text, replay_text);
   CHECK(d3d12_cmd_list_pipeline(
            (const struct d3d12_cmd_list *)direct_mem) == NULL);
   CHECK(d3d12_cmd_bundle_packet_count(bundle) == 3);
   close_list(direct_mem);

   destroy_list(direct_mem);
   destroy_list(list_mem);
   destroy_recorder(recorder_mem);
   destroy_pool(pool_mem);
}

/* ---- 9. 包长 32 位回绕 ----------------------------------------------------- */

/* 参数长度接近 4 GiB 时追加被拒、写原因，块链与包数都不变。 */
static void
case_packet_length_wrap(void)
{
   struct d3d12_cmd_bundle bundle;
   unsigned char payload[4] = { 1, 2, 3, 4 };

   sink_reset();
   d3d12_cmd_bundle_init(&bundle);
   d3d12_cmd_bundle_begin_recording(&bundle);
   CHECK(d3d12_cmd_bundle_append(&bundle, D3D12_CMD_BUNDLE_PACKET_DISPATCH,
                                 payload, sizeof(payload)));
   CHECK(d3d12_cmd_bundle_packet_count(&bundle) == 1);

   /* 8 字节头加 0xFFFFFFFC 字节，按 8 字节向上取整越过 UINT32_MAX。 */
   CHECK(!d3d12_cmd_bundle_append(&bundle, D3D12_CMD_BUNDLE_PACKET_DISPATCH,
                                  payload, 0xFFFFFFFCu));
   CHECK(sink_contains("does not fit a 32-bit length"));
   CHECK(d3d12_cmd_bundle_packet_count(&bundle) == 1);
   /* 没有留下半包：块链的块数不变，遍历只得到那一个包。 */
   CHECK(d3d12_cmd_bundle_block_count(&bundle) == 1);
   {
      struct d3d12_cmd_bundle_iterator it;
      const struct d3d12_cmd_bundle_packet *packet;
      const void *data;
      uint32_t seen = 0;

      d3d12_cmd_bundle_iterate_begin(&bundle, &it);
      while (d3d12_cmd_bundle_iterate_next(&it, &packet, &data)) {
         CHECK(packet->type == (uint32_t)D3D12_CMD_BUNDLE_PACKET_DISPATCH);
         CHECK(packet->size == packet_size_of(sizeof(payload)));
         seen++;
      }
      CHECK(seen == 1);
   }

   d3d12_cmd_bundle_close(&bundle);
   d3d12_cmd_bundle_destroy(&bundle);
   CHECK(d3d12_cmd_bundle_blocks_released(&bundle) ==
         d3d12_cmd_bundle_blocks_created(&bundle));
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   setup_table();
   setup_graphics();

   CHECK(d3d12_cmd_list_private_size() <= sizeof(list_mem));

   case_create();
   case_append_iterate_reset();
   case_error_state();
   case_bundle_rejects();
   case_record();
   case_record_dispatch_indirect();
   case_record_rejected();
   case_execute_twice();
   case_execute_inherit();
   case_execute_state_stays();
   case_execute_dynamic_states();
   case_execute_board_sequence();
   case_execute_dynamic_states_leak();
   case_execute_depth_bounds();
   case_execute_probe_sequence();
   case_execute_view_instance_mask();
   case_execute_indirect_draw();
   case_execute_rejects();
   case_execute_heaps();
   case_execute_stream_output();
   case_rays();
   case_packet_length_wrap();

   teardown_graphics();
   destroy_device();

   printf("d3d12_cmd_bundle_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
