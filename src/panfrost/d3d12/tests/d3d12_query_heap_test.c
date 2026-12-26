/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 时间戳与遮挡查询堆、查询三项的单测（meson test，套件 d3d12，名称按被测模块的
 * 文档号；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_queries 装进设备核心表与命令列表表之后调用，与运行
 * 时走的是同一条路：查询堆三项（设备核心表下标 68～70）与命令列表表的查询三项
 * （pfnBeginQuery、pfnEndQuery、pfnResolveQueryData，下标 20～22）。设备用假后端
 * 与假运行时建出：PC 上没有本驱动的适配器，真的 PanVK 查询池无法创建（模块文档
 * docs/d3d12/commands/timestamp-queries/）；适配器经假运行时打开并记下 0 号命令
 * 列表表的句柄（建列表的选表回调要用），录制中的列表经命令池、录制器与命令列表
 * 三区建出，解析的目的缓冲用提交缓冲经内存区建出。
 *
 * 用例与模块文档的"电脑上的检查"逐条对应：
 *   1. 按区填表：三个设备核心表项与命令列表表三项非空；私有内存回对象字节数；
 *      描述为空时回 0 并写一行原因；未实现的项（pfnDispatch）保持空。
 *   2. 建拆：TIMESTAMP 与 COPY_QUEUE_TIMESTAMP 各建出（堆记 Type 与 Count）；
 *      后端收到建查询池与拆查询池各一次；建成行与销毁行两类堆各写第一次
 *      （先建过 TIMESTAMP 堆之后 COPY_QUEUE_TIMESTAMP 堆仍写）；两个堆同时存在，
 *      后端建与拆各两次、次序为建、建、拆、拆；计数归零。
 *   3. 新增的三类（遮挡、管线统计、管线统计 1）：各建一个 Count=4 的堆。遮挡堆
 *      不建查询池，后端收到一块 32 字节的缓冲与一次映射、一次解除映射（用例开
 *      可写映射并把新分配的内存填成 0xCD，映射后核 32 字节全 0，证明驱动清零
 *      确实执行过）；堆记下的缓冲、GPU 地址与建立类型可读；管线统计堆建统计池
 *      （类型为管线统计、统计位 0x7ff、Count=4），管线统计 1 的堆先建网格图元池
 *      （类型 1000328000、统计位 0）再建 13 位（0x1fff）的统计池；两类统计堆建后
 *      待初始化；三类各写建成行与销毁行，销毁拆掉缓冲与内部堆或查询池（管线统计 1
 *      拆两个），分配数回到基线。
 *   4. 统计池建立失败注入：回 E_NOTIMPL 并写原因（写出类型、个数、统计位与后端
 *      的 HRESULT），两个池的建与拆成对（注入让每次建池都失败，管线统计 1 先失败
 *      的是网格图元池，另写一行"三项按 0"的原因）；注入恢复后建堆仍然成功。
 *   5. 遮挡堆的映射失败注入：回它的 HRESULT 并写原因，缓冲与内部堆都拆掉；注入
 *      恢复后建堆仍然成功。
 *   6. 流输出统计堆（type 3）：Count 4 建出一块 64 字节的内部缓冲（映射后 64 字节
 *      全 0，证明驱动清零执行过），只读查询给出缓冲与地址，不建查询池、不需要
 *      初始化；图形能力 xfb_queries 为假时回 E_NOTIMPL 并写一行原因（没有调后端），
 *      同一原因第二次只计数；能力恢复后仍然建成。
 *   7. Type 的表外取值：枚举跳过的 6、8、9、0x80000000 与 0xFFFFFFFF 各拒绝
 *      一次（回 E_INVALIDARG、原因行写不是查询堆类型）。
 *   8. Count 与 NodeMask：Count 的 0（拒绝）、1、65536（后端按原值收到）；
 *      NodeMask 的 0、1（收下）、2（拒绝）。
 *   9. 失败注入（时间戳池）：后端建查询池失败回它的 HRESULT，随后拆池一次，后端
 *      建与拆次数相等；销毁没有建出的对象只写一行原因；注入恢复后建堆仍然成功。
 *  10. 空参数：设备、私有内存、描述指针各为空一次；销毁没有建出的对象只写
 *      一行原因。
 *  11. EndQuery：录制中的列表写时间戳（后端 cmd:write_timestamp 收到堆的池与
 *      下标，随后 cmd:copy_query_results 把这一项复制进堆的内联缓冲、一道屏障；
 *      TIMESTAMP 与 COPY_QUEUE_TIMESTAMP 两类堆都写）；下标等于 Count 与
 *      更大各写原因、忽略；查询类型 0、1、3～10 与表外 0x80000000、0xFFFFFFFF
 *      各拒绝一次（归 D12-QRY 的原因短语，同一原因只写第一次）；堆句柄为空与
 *      对象没有建出各写原因、跳过。
 *  12. BeginQuery：时间戳写原因（没有开始阶段）、忽略，后端不被调到；其余
 *      查询类型走归 D12-QRY 的原因。
 *  13. ResolveQueryData（时间戳）：目的偏移 0、8 与区间末端（偏移加 8×个数等于
 *      缓冲大小）各录一次（后端 cmd:copy_buffer 收到堆的内联缓冲与源偏移
 *      8 × 起始下标、大小 8 × 个数、目的缓冲与偏移，随后一道传输读到传输写的
 *      屏障；不复制查询池）；偏移 4 不对齐、偏移加结果大小 × 个数越过
 *      缓冲（含回绕的取值）、起始下标加个数越过堆（含 64 位回绕的取值）、目的
 *      句柄为空与对象没有建出各写原因、跳过；目的是建出的纹理时写出资源类型、
 *      跳过，列表不进出错态；个数 0 什么也不录。
 *  14. 状态转换表：已建（没有命令缓冲）与已关闭的列表各写一行原因、跳过，
 *      后端不被调到。
 *  15. 后端缺失：写一行原因、经 pfnSetCommandListErrorCb 报 E_FAIL 一次并进入
 *      出错态；出错态的查询入口按"忽略"接受，不再报、不写日志行、后端不被
 *      调到。
 *  16. 提交时初始化（vkd3d-proton 的序列，管线统计堆）：8 项的堆只查下标 0、
 *      解析 0～7、关闭、提交，第一次提交带一个要初始化的池（堆的后端池），第二次
 *      不再带；初始化之后再录的列表不再记这个堆。
 *  16b. 管线统计 1 的堆带两个池：开始与结束对统计池、网格图元池各录一次（13 位
 *      统计池重放建堆时的两条建池记录），解析填 0 后按步长 112 复制两次（目的偏移
 *      0 与 104）；第一次提交的初始化名单带两个池。
 *  17. 从未写过的下标被复制：只解析、不结束查询的列表（管线统计堆，count 2）同样
 *      触发初始化；同一批两张列表引用同一个堆只初始化一次。
 *  18. 两条队列并发提交引用同一个堆的列表（各 50 次）：合计只初始化一次。
 *  19. 初始化与这一批一起失败（管线统计堆）：pfnSetErrorCb 收到 E_OUTOFMEMORY
 *      一次，日志写出堆、下标数与返回码；内存不足时撤回认领、下一次提交重新初始化，
 *      E_FAIL 时不撤回。
 *  19b. 时间戳堆的开发板实测序列（上游 test_resolve_non_issued_query_data）：四项堆
 *      只结束 0 与 3、解析 0～3：建堆时 32 字节内联缓冲清零、不需要初始化；两次
 *      EndQuery 各录写时间戳、复制 1 项到内联缓冲的 0 与 24、屏障；解析录一次缓冲
 *      拷贝（源偏移 0、32 字节）与一道屏障，写出"下标 1 从没有结束过"的原因行；
 *      四类有查询池的堆中只有管线统计两类需要初始化；映射失败与查询池建立失败的
 *      收尾按相反次序拆掉已建的对象。
 *  20. 遮挡查询在通道外开始与结束：开始只加进集合，不录开始与结束；EndQuery 为
 *      这次没有被任何一段覆盖过的查询记一项零项（池为空），关闭时不复制、上传一张
 *      一项的表（目的下标 0、首个结果 0、个数 0，着色器写 0）、派发一次汇集，
 *      屏障三次（汇集前后与关闭的全屏障）。多视图通道里开了随即结束、中间没有绘制
 *      同样只记零项；通道外开始、随后绘制前开成多视图通道时，钩子按掩码取两个
 *      连续槽开段。
 *  20b. 多视图通道里连续两次 BeginQuery、再一次 BeginQuery 与 EndQuery，集合变动
 *      之后各一次绘制：段只由绘制前的钩子开，每一对开始与结束之间至少一次绘制，
 *      三段各两个槽，开了随即结束的下标记一项零项。
 *  21. 同一张列表里对同一下标查两次（各在通道里一次绘制）：第一次尚未汇集的段被
 *      丢弃，关闭时只剩第二次的那一段（复制的是第二个槽）。
 *  22. 遮挡查询的拒绝：遮挡堆上的管线统计与时间戳查询（类型与堆不对应）、重复
 *      开始、结束没有开始的下标、下标等于查询个数，各写一行原因、不录；关闭时
 *      还活动的查询按 EndQuery 收尾（记零项）并写一行原因。
 *  23. 二值遮挡的段同样按精确计数开；下标 1 一段一次复制，下标 2（通道里开始、
 *      没有绘制）记零项；一张两项的表、两个线程；复位清空两张表，销毁之后访问器
 *      回空。
 *  23b. 同时开着的多个遮挡查询（开发板实测输入：上游 test_virtual_queries 的调用
 *      序列，两堆各四项、两次换深度模板视图、三次绘制）：按 PanVK"一个命令缓冲
 *      只有一个遮挡计数目标、任何一次结束都关掉计数"的语义从假后端总表推出每次
 *      绘制计进哪一段；任何时刻至多一个 cmd_begin_query 未配对；两堆的 0 号覆盖
 *      前两次绘制（第三次之前已结束）、1 号不覆盖、2 号只覆盖第一次、3 号覆盖
 *      后两次，读数为 {1,0,1,1,614400,0,307200,307200}。
 *  23c. 流输出统计按流号分组：通道里流 1 上同时开两个查询共用一段、流 2 上的
 *      查询另开一段不打断流 1；每个流至多一个未配对的开始；待汇集表五项。
 *  24. 管线统计的开始与结束：开始前打开着的无附件通道先被结束（总表里
 *      end_rendering 在 begin_query 之前）；开始与结束各一条记录（堆的池、
 *      下标、precise 假、reset 真）；遮挡类型落到统计堆、下标越过查询个数各写
 *      一行原因、不录。
 *  25. 遮挡堆的解析：遮挡堆上解析时间戳写原因、不录；同一张列表里结束查询后
 *      立即解析，总表里汇集的派发在复制堆缓冲之前（复制源是堆的缓冲、偏移 8、
 *      大小 16，目的是建出的缓冲、偏移是资源放置偏移加 16）。
 *  26. 二值遮挡的解析：一次派发（两个结果一组）；推常量由纯函数
 *      d3d12_cmd_query_binary_push 算出，逐项核对 src（堆地址加 8 × 起始下标）、
 *      dst（资源的 GPU 地址加目的偏移）与 count（含 Start=0、Start=1、32 位最大
 *      起始与偏移 0/65528）；派发本身只核双字数（假后端不存推常量的内容）；前后
 *      各一次屏障（传输写 → 计算读、计算写 → 传输读写与计算读写）。
 *  27. 两类管线统计的解析：统计三个结果的步长 88、目的 264 字节（末端恰放得
 *      下）；统计 1 先填 0 大小 336、屏障（传输写 → 传输写）、按步长 112 从统计池
 *      复制、再从网格图元池按同一步长复制到目的偏移加 104（三项的落点即 88、96、
 *      104）；目的偏移 4、目的区间越过、起始加个数越过堆各写一行原因，个数 0
 *      不录也不写原因。
 *   28. 视频解码统计堆：Count 16 建出一块 512 字节的内部缓冲（映射后 512 字节
 *      全 0，证明驱动清零执行过），只读查询给出缓冲与地址，不建查询池、不需要
 *      初始化；Count 0 回 E_INVALIDARG 且不建缓冲。
 *   28b. 反向：遮挡堆、时间戳堆与流输出统计堆上，视频解码统计的三项访问器
 *      （缓冲、GPU 地址、CPU 映射）都回空（NULL 或 0）。
 *   29. 流输出统计的开始、结束与解析：通道内开始下标 1 的 STREAM1 查询（槽取自
 *      命令池的变换反馈那一组查询池，流号 1、精确位假、复位假），通道内结束；
 *      解析 Start=1、Count=2 时先汇集（复制步长 16、一张一项的表、一次派发），
 *      再把堆缓冲的 [16, 48) 复制进目的缓冲的偏移 16；遮挡堆上开始流输出类型、
 *      流输出堆上开始遮挡类型各写一行原因、不录。
 *   30. 两个堆在同一张列表里汇集：地址较小的堆放一个跨两个渲染通道的遮挡查询
 *      （下标 0 两段），另一个堆放一段流输出统计查询（下标 1）。两组的推常量
 *      项数各 1、字段数 1 与 2，第二组的结果区起点等于第一组加 2 × 1 × 8；两段
 *      与一段各一次复制（步长 8 与 16，后者目的偏移大 16）；一张两项的表；两次
 *      派发；两次解析各复制自己堆的一段（[0, 8) 与 [16, 32)）。宿主单测不执行
 *      着色器，求和结果由探针核对。
 * 文档：D12-CMD-TSQ
 */

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_dispatch.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_query.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_internal_shader.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_query_heap.h"
#include "d3d12_queue.h"
#include "d3d12_resource.h"

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_cmd_copy_test.c 同一
 * 写法）：OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12queryheaptest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* 收集到的日志里子串出现的次数，用于核对"同一原因只写第一次"。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   size_t n = strlen(sub);
   int count = 0;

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
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_table;
static D3D12DDIARG_OPENADAPTER open_args;

static struct d3d12_device_live_counts baseline;

/* 运行时给的查询堆私有内存。对象大小由 private_size 回答，这里给足并核对
 * 够用。解析目的缓冲、池、录制器与列表的私有内存同理。 */
static uint64_t heap_mem[64];
static uint64_t heap_mem2[64];
static uint64_t heap_mem_dst[64];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t res_mem_dst[96];
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
/* 列表对象内嵌根参数的两份状态（d3d12_cmd_root.h），私有内存给足。 */
static uint64_t list_mem[320];

/* 缓冲资源的运行时句柄与假运行时交回的分配句柄，按开发板实测的形状（
 * d3d12_cmd_copy_test.c 同一写法）。 */
#define TEST_RT_RESOURCE 0x40000741u
#define TEST_HALLOCATION 0x40000740u

/* 清除值只对纹理有意义：缓冲带着非空清除值建出（内存区的公共写法）。 */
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
   memset(&queue_table, 0, sizeof(queue_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   table_list.command_list = &cl_table;
   table_list.command_queue = &queue_table;
   d3d12_ddi_area_memory(&table_list);
   d3d12_ddi_area_command_lists(&table_list);
   d3d12_ddi_area_queries(&table_list);
   d3d12_ddi_area_queues(&table_list);
}

static struct d3d12_device_live_counts
live_counts(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev_mem, &counts);
   return counts;
}

/* ---- 建拆查询堆的辅助 ------------------------------------------------------ */

static HRESULT
create_heap_at(uint64_t *mem, D3D12DDI_QUERY_HEAP_TYPE type, unsigned count,
               unsigned node_mask)
{
   D3D12DDIARG_CREATE_QUERY_HEAP_0001 args;
   D3D12DDI_HQUERYHEAP hHeap;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.Type = type;
   args.Count = count;
   args.NodeMask = node_mask;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   /* 时间戳堆建立时驱动把内联缓冲清零：假后端只在可写映射打开时交回可写内存，
    * 这两类在建堆期间打开、建完即关（其余类型由用例自己开关）。 */
   if (type == D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP ||
       type == D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP) {
      HRESULT hr;

      d3d12_fake_backend_set_writable_mapping(1);
      hr = core_table.pfnCreateQueryHeap(hDevice, &args, hHeap);
      d3d12_fake_backend_set_writable_mapping(0);
      return hr;
   }
   return core_table.pfnCreateQueryHeap(hDevice, &args, hHeap);
}

/* 两类时间戳各一个入口：TIMESTAMP 按 Count=64（探针在开发板上的子测试量级）、
 * COPY_QUEUE_TIMESTAMP 按 Count=1 建。NodeMask 按 0（单适配器）。 */
static HRESULT
create_timestamp_heap(uint64_t *mem)
{
   return create_heap_at(mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 64, 0);
}

static HRESULT
create_copy_queue_heap(uint64_t *mem)
{
   return create_heap_at(
      mem, D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP, 1, 0);
}

/* 查询堆背后的对象：遮挡堆的缓冲按 Count × 8 字节建，用例统按 Count=4 输入
 * （一块 32 字节的缓冲）。 */
static HRESULT
create_occlusion_heap(uint64_t *mem)
{
   return create_heap_at(mem, D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION, 4, 0);
}

static void
destroy_heap(uint64_t *mem)
{
   D3D12DDI_HQUERYHEAP hHeap;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   core_table.pfnDestroyQueryHeap(hDevice, hHeap);
}

static struct d3d12_query_heap *
as_heap(uint64_t *mem)
{
   return (struct d3d12_query_heap *)mem;
}

/* ---- 缓冲、池、录制器与列表的辅助 ------------------------------------------ */

/* 建一个提交缓冲（先建堆、再在偏移 0 上建缓冲），宽度由调用方给。 */
static HRESULT
create_buffer(uint64_t *heap_mem_arg, uint64_t *res_mem, UINT64 width)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem_arg, 0, 64 * sizeof(uint64_t));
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
   hHeap.pDrvPrivate = heap_mem_arg;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      &board_clear_values, session, hResource);
}

static void
destroy_buffer(uint64_t *heap_mem_arg, uint64_t *res_mem)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem_arg;
   hResource.pDrvPrivate = res_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 后端建缓冲时交回的句柄（cmd_copy_query_results 收到的应是同一个）。 */
static void *
backend_buffer(uint64_t *res_mem)
{
   return d3d12_resource_backend_buffer((const struct d3d12_resource *)res_mem,
                                        NULL);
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

/* ---- 查询三项入口的调用辅助 ------------------------------------------------ */

static void
call_begin_query(uint64_t *mem, void *heap_priv, unsigned type, UINT index)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HQUERYHEAP hHeap;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_priv;
   cl_table.pfnBeginQuery(hList, hHeap, (D3D12DDI_QUERY_TYPE)type, index);
}

static void
call_end_query(uint64_t *mem, void *heap_priv, unsigned type, UINT index)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HQUERYHEAP hHeap;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_priv;
   cl_table.pfnEndQuery(hList, hHeap, (D3D12DDI_QUERY_TYPE)type, index);
}

static void
call_resolve_query(uint64_t *mem, void *heap_priv, unsigned type,
                   UINT start, UINT count, void *res_priv, UINT64 offset)
{
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HQUERYHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_priv;
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = res_priv;
   cl_table.pfnResolveQueryData(hList, hHeap, (D3D12DDI_QUERY_TYPE)type,
                                start, count, hResource, offset);
}

/* 后端记录里某个名字的调用条数。 */
static int
backend_calls(const char *name)
{
   int i, count = 0;

   for (i = 0; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         count++;
   }
   return count;
}

/* 后端记录里某个名字最后一次调用的记录；没有时回 NULL。 */
static const struct d3d12_fake_backend_cmd_call *
backend_last_call(const char *name)
{
   const struct d3d12_fake_backend_cmd_call *found = NULL;
   int i;

   for (i = 0; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *call =
         d3d12_fake_backend_cmd_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         found = call;
   }
   return found;
}

/* 后端记录里第 nth（从 0 起）项某一项的记录；没有时回 NULL。 */
static const struct d3d12_fake_backend_cmd_call *
backend_call_named(const char *name, int nth)
{
   int i;

   for (i = 0; i < d3d12_fake_backend_cmd_call_count(); i++) {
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

/* 列表上的遮挡查询两张表（d3d12_cmd_query.h）。 */
static struct d3d12_cmd_query_tables *
query_tables_of(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   return d3d12_cmd_list_query_tables(hList, NULL);
}

/* 列表句柄：通道的开通道请求要它（d3d12_cmd_pass_open_for_binding）。 */
static D3D12DDI_HCOMMANDLIST
list_handle(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   return hList;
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

/* 假后端绑定一节里某个名字最后一次调用的记录；没有时回 NULL。 */
static const struct d3d12_fake_backend_bind_call *
bind_last_call(const char *name)
{
   const struct d3d12_fake_backend_bind_call *found = NULL;
   int i;

   for (i = 0; i < d3d12_fake_backend_bind_call_count(); i++) {
      const struct d3d12_fake_backend_bind_call *call =
         d3d12_fake_backend_bind_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         found = call;
   }
   return found;
}

/* 假后端总表（d3d12_fake_backend_step：命令、绘制与绑定的调用按次序记在一条表
 * 里）里从下标 from 起的第 nth 项某个名字的下标；没有时回 -1。 */
static int
step_find(int from, const char *name, int nth)
{
   int i, n = d3d12_fake_backend_step_count();

   for (i = from; i < n; i++) {
      const char *step = d3d12_fake_backend_step(i);

      if (step != NULL && strcmp(step, name) == 0) {
         if (nth == 0)
            return i;
         nth--;
      }
   }
   return -1;
}

/* 后端内存一节里某个名字的调用条数与最后一次的记录（遮挡堆的缓冲与映射走这
 * 八项，不走进命令调用的记录表）。 */
static int
memory_calls(const char *name)
{
   int i, count = 0;

   for (i = 0; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *call =
         d3d12_fake_backend_memory_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_memory_call *
memory_last_call(const char *name)
{
   const struct d3d12_fake_backend_memory_call *found = NULL;
   int i;

   for (i = 0; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *call =
         d3d12_fake_backend_memory_call(i);

      if (call != NULL && strcmp(call->name, name) == 0)
         found = call;
   }
   return found;
}

/* ---- 捕获推常量的后端表 ---------------------------------------------------- */

/* 假后端的绑定记录只存阶段与双字数，不存推常量的字节；两个堆的汇集用例要核对
 * 各组的推常量（结果区起点、项数与字段数），因此在这条用例里把设备的后端表换成
 * 一张只改 cmd_push_root 的副本，其余各项照假后端（与
 * d3d12_internal_shader_test.c 的捕获表同一做法）。每次推常量存一份，最多四份。 */
#define CAPTURE_PUSH_MAX 4

static struct d3d12_device_backend capture_backend;
static struct d3d12_cmd_backend capture_cmd;
static HRESULT (*capture_push_orig)(struct d3d12_device *, void *, uint32_t,
                                    const uint32_t *, uint32_t);
static const struct d3d12_device_backend *capture_backend_saved;
static uint32_t capture_push_dwords[CAPTURE_PUSH_MAX][16];
static uint32_t capture_push_words[CAPTURE_PUSH_MAX];
static uint32_t capture_pushes;

static HRESULT
capture_cmd_push_root(struct d3d12_device *dev, void *cmdbuf, uint32_t stages,
                      const uint32_t *push, uint32_t dwords)
{
   if (capture_pushes < CAPTURE_PUSH_MAX) {
      uint32_t words = dwords <= 16u ? dwords : 16u;

      capture_push_words[capture_pushes] = words;
      if (push != NULL && words != 0u)
         memcpy(capture_push_dwords[capture_pushes], push,
                words * sizeof(uint32_t));
      capture_pushes++;
   }
   return capture_push_orig(dev, cmdbuf, stages, push, dwords);
}

static void
capture_start(void)
{
   capture_backend_saved = dev_mem.backend;
   capture_pushes = 0;
   if (capture_backend_saved == NULL)
      return;
   capture_backend = *capture_backend_saved;
   capture_push_orig = capture_backend.cmd->cmd_push_root;
   capture_cmd = *capture_backend.cmd;
   capture_cmd.cmd_push_root = capture_cmd_push_root;
   capture_backend.cmd = &capture_cmd;
   dev_mem.backend = &capture_backend;
}

static void
capture_stop(void)
{
   if (capture_backend_saved != NULL)
      dev_mem.backend = capture_backend_saved;
   capture_backend_saved = NULL;
}

/* 从捕获的一份推常量里取一个 64 位字段（两个 32 位字，低字在前）。 */
static uint64_t
capture_push_u64(uint32_t push, uint32_t dword)
{
   return (uint64_t)capture_push_dwords[push][dword] |
          ((uint64_t)capture_push_dwords[push][dword + 1] << 32);
}

/* ---- 用例 ------------------------------------------------------------------ */

static void
case_table_and_size(void)
{
   D3D12DDIARG_CREATE_QUERY_HEAP_0001 args;
   D3D12DDI_HDEVICE hDevice = make_device();

   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP;
   args.Count = 64;

   CHECK(core_table.pfnCalcPrivateQueryHeapSize != NULL);
   CHECK(core_table.pfnCreateQueryHeap != NULL);
   CHECK(core_table.pfnDestroyQueryHeap != NULL);

   CHECK(d3d12_query_heap_private_size() <= sizeof(heap_mem));
   CHECK(core_table.pfnCalcPrivateQueryHeapSize(hDevice, &args) ==
         d3d12_query_heap_private_size());

   /* COPY_QUEUE_TIMESTAMP 的大小与 TIMESTAMP 相同（对象大小与堆描述无关）。
    * Count=2 是探针 cmd_ts 复制队列一轮的取值。 */
   args.Type = D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP;
   args.Count = 2;
   args.NodeMask = 1;
   CHECK(core_table.pfnCalcPrivateQueryHeapSize(hDevice, &args) ==
         d3d12_query_heap_private_size());

   sink_reset();
   CHECK(core_table.pfnCalcPrivateQueryHeapSize(hDevice, NULL) == 0);
   CHECK(sink_contains("pfnCalcPrivateQueryHeapSize"));
   CHECK(sink_contains("pArgs is NULL"));
}

/* 按区填表的命令三项：非空；派发（下标 4）归派发用例，非空。 */
static void
case_table_entries_commands(void)
{
   CHECK(cl_table.pfnBeginQuery != NULL);
   CHECK(cl_table.pfnEndQuery != NULL);
   CHECK(cl_table.pfnResolveQueryData != NULL);
   CHECK(cl_table.pfnDispatch == d3d12_cmd_list_dispatch);
}

static void
case_heap_create_destroy(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   const struct d3d12_fake_backend_cmd_call *call;
   char want[128];
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));

   hr = create_timestamp_heap(heap_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));

   /* 后端收到建查询池一次，Count 按原值到达。堆不记五类未释放计数。 */
   CHECK(backend_calls("cmd:query_pool_create") == 1);
   call = d3d12_fake_backend_cmd_call(0);
   CHECK(call != NULL && strcmp(call->name, "cmd:query_pool_create") == 0);
   CHECK(call != NULL && call->pool != NULL);
   CHECK(call != NULL && call->size == 64);
   CHECK(call != NULL && call->query_kind == D3D12_QUERY_KIND_TIMESTAMP);
   CHECK(call != NULL && call->statistics == 0);

   /* 建成行（进程内第一次写关键行）：type 与 count 随行写出。 */
   snprintf(want, sizeof(want),
            "pfnCreateQueryHeap: query heap %p created: type 1, count 64",
            (void *)heap);
   CHECK(sink_contains(want));
   /* 内联缓冲的内部堆是一项分配（Count × 8 = 512 字节），拆堆时释放。 */
   CHECK(memory_calls("buffer:create") == 1);
   after = live_counts();
   CHECK(after.allocations == before.allocations + 1);
   CHECK(after.contexts == before.contexts);

   destroy_heap(heap_mem);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(backend_calls("cmd:query_pool_create") == 1);
   CHECK(backend_calls("cmd:query_pool_destroy") == 1);
   call = d3d12_fake_backend_cmd_call(1);
   CHECK(call != NULL && strcmp(call->name, "cmd:query_pool_destroy") == 0);
   snprintf(want, sizeof(want),
            "pfnDestroyQueryHeap: query heap %p destroyed: type 1, count 64",
            (void *)heap);
   CHECK(sink_contains(want));

   after = live_counts();
   CHECK(after.allocations == before.allocations);
   CHECK(after.contexts == before.contexts);

   /* 复制队列时间戳：同一入口建出，type 5。 */
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_copy_queue_heap(heap_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));
   snprintf(want, sizeof(want),
            "pfnCreateQueryHeap: query heap %p created: type 5, count 1",
            (void *)heap);
   CHECK(sink_contains(want));
   destroy_heap(heap_mem);
   CHECK(backend_calls("cmd:query_pool_create") == 2);
   CHECK(backend_calls("cmd:query_pool_destroy") == 2);

   /* 两类堆的建成行与销毁行各计各的第一次：同一进程里先建过 TIMESTAMP 堆
    * （开发板实测的次序：type 1、count 2 的堆先建先拆），随后的
    * COPY_QUEUE_TIMESTAMP 堆仍写关键行；Count=2、NodeMask=1 是探针 cmd_ts 复制
    * 队列一轮的取值。同一类的第二个堆不再写关键行。 */
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   CHECK(create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 2, 1) ==
         S_OK);
   destroy_heap(heap_mem);
   CHECK(sink_count("created: type 1, count 2") == 1);
   CHECK(sink_count("destroyed: type 1, count 2") == 1);
   CHECK(create_heap_at(heap_mem,
                        D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP, 2,
                        1) == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));
   CHECK(d3d12_query_heap_query_count(heap) == 2);
   call = backend_last_call("cmd:query_pool_create");
   CHECK(call != NULL && call->size == 2);
   destroy_heap(heap_mem);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(sink_count("created: type 5, count 2") == 1);
   CHECK(sink_count("destroyed: type 5, count 2") == 1);
   CHECK(create_heap_at(heap_mem,
                        D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP, 2,
                        1) == S_OK);
   destroy_heap(heap_mem);
   CHECK(sink_count("created: type 5, count 2") == 1);
   CHECK(sink_count("destroyed: type 5, count 2") == 1);
   CHECK(backend_calls("cmd:query_pool_create") ==
         backend_calls("cmd:query_pool_destroy"));
}

/* 两个堆同时存在：各有各的后端查询池，拆的次序与建的次序相反、调用成对。 */
static void
case_two_heaps(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   struct d3d12_query_heap *heap2 = as_heap(heap_mem2);
   int i, create_at = -1, create2_at = -1, destroy_at = -1, destroy2_at = -1;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   memset(heap_mem2, 0, sizeof(heap_mem2));

   CHECK(create_timestamp_heap(heap_mem) == S_OK);
   CHECK(create_copy_queue_heap(heap_mem2) == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));
   CHECK(d3d12_query_heap_is_created(heap2));
   CHECK(backend_calls("cmd:query_pool_create") == 2);

   /* 假后端每次建池交同一个哨兵对象，两个堆的后端池指针值相同，这里核对
    * 两次建池各自记录了非空的池。 */
   CHECK(d3d12_fake_backend_cmd_call(0) != NULL &&
         d3d12_fake_backend_cmd_call(0)->pool != NULL);
   CHECK(d3d12_fake_backend_cmd_call(1) != NULL &&
         d3d12_fake_backend_cmd_call(1)->pool != NULL);

   destroy_heap(heap_mem2);
   destroy_heap(heap_mem);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(!d3d12_query_heap_is_created(heap2));

   /* 销毁关键行两类堆各写第一次：后建的 heap2（type 5）与先建的 heap
    * （type 1）各一行。 */
   CHECK(sink_count("destroyed: type 5, count 1") == 1);
   CHECK(sink_count("destroyed: type 1, count 64") == 1);

   /* 后端调用次序：建、建、拆、拆。 */
   for (i = 0; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c == NULL)
         continue;
      if (strcmp(c->name, "cmd:query_pool_create") == 0) {
         if (create_at < 0)
            create_at = i;
         else if (create2_at < 0)
            create2_at = i;
      }
      if (strcmp(c->name, "cmd:query_pool_destroy") == 0) {
         if (destroy_at < 0)
            destroy_at = i;
         else if (destroy2_at < 0)
            destroy2_at = i;
      }
   }
   CHECK(create_at >= 0 && create2_at > create_at);
   CHECK(destroy_at > create2_at && destroy2_at > destroy_at);
}

/* 流输出统计堆（用例 6）：Count × 16 字节的内部缓冲、建堆时清零、只读查询给出
 * 缓冲与地址、不建查询池、不需要初始化；图形能力 xfb_queries 为假时回 E_NOTIMPL、
 * 写一行原因、没有调后端，同一原因第二次只计数。 */
static void
case_so_statistics_heap(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_gfx_caps caps;
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   const struct d3d12_fake_backend_memory_call *mcall;
   const unsigned char *mapped;
   char want[128];
   int i;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));

   /* 映射要写进这块内存，假后端只在可写映射打开时交回真实指针；先让它把新分配
    * 的内存填成 0xCD，再核驱动清零后的 64 字节全 0。 */
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_fake_backend_set_map_fill(0xCD);
   hr = create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS, 4, 0);
   CHECK(hr == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));
   CHECK(d3d12_query_heap_type(heap) == D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS);
   CHECK(d3d12_query_heap_query_count(heap) == 4);
   CHECK(d3d12_query_heap_backend_pool(heap) == NULL);
   CHECK(backend_calls("cmd:query_pool_create") == 0);
   CHECK(memory_calls("buffer:create") == 1);
   /* 每项 16 字节（D3D12DDI_QUERY_DATA_SO_STATISTICS 的两个 UINT64）：4 项
    * 一块 64 字节的缓冲。 */
   mcall = memory_last_call("buffer:create");
   CHECK(mcall != NULL && mcall->size == (uint64_t)4 * 16);
   CHECK(d3d12_query_heap_inline_buffer(heap) != NULL);
   CHECK(mcall != NULL &&
         d3d12_query_heap_inline_buffer(heap) == mcall->handle);
   CHECK(d3d12_query_heap_inline_address(heap) != 0);
   CHECK(mcall != NULL &&
         d3d12_query_heap_inline_address(heap) == mcall->address);
   CHECK(memory_calls("memory:map") == 1);
   CHECK(memory_calls("memory:unmap") == 1);
   mcall = memory_last_call("memory:map");
   CHECK(mcall != NULL && mcall->handle != NULL);
   if (mcall != NULL && mcall->handle != NULL) {
      mapped = (const unsigned char *)mcall->handle;

      for (i = 0; i < 4 * 16; i++)
         CHECK(mapped[i] == 0);
   }
   /* 建堆时缓冲已清零，不需要初始化；视频解码统计堆的三项访问器对这个堆回空。 */
   CHECK(!d3d12_query_heap_needs_init(heap));
   CHECK(!d3d12_query_heap_claim_init(heap));
   CHECK(d3d12_query_heap_video_decode_stats_buffer(heap) == NULL);
   CHECK(d3d12_query_heap_video_decode_stats_address(heap) == 0);
   CHECK(d3d12_query_heap_video_decode_stats_cpu(heap) == NULL);
   snprintf(want, sizeof(want),
            "pfnCreateQueryHeap: query heap %p created: type 3, count 4",
            (void *)heap);
   CHECK(sink_contains(want));

   destroy_heap(heap_mem);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(d3d12_query_heap_inline_buffer(heap) == NULL);
   CHECK(d3d12_query_heap_inline_address(heap) == 0);
   CHECK(memory_calls("memory:unmap") == 1);
   CHECK(memory_calls("buffer:destroy") == 1);
   CHECK(memory_calls("memory:free") == 1);
   CHECK(memory_calls("buffer:create") == memory_calls("buffer:destroy"));
   snprintf(want, sizeof(want),
            "pfnDestroyQueryHeap: query heap %p destroyed: type 3, count 4",
            (void *)heap);
   CHECK(sink_contains(want));

   after = live_counts();
   CHECK(after.allocations == before.allocations);
   CHECK(after.contexts == before.contexts);

   d3d12_fake_backend_set_map_fill(0);
   d3d12_fake_backend_set_writable_mapping(0);

   /* 图形能力 xfb_queries 为假：回 E_NOTIMPL、写一行原因、没有调后端、没有建出；
    * 同一原因第二次只计数、不再写行。 */
   sink_reset();
   d3d12_fake_backend_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   caps = d3d12_fake_backend_default_gfx_caps();
   caps.xfb_queries = false;
   d3d12_fake_backend_set_gfx_caps(&caps);
   hr = create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS, 4, 0);
   CHECK(hr == E_NOTIMPL);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(backend_calls("cmd:query_pool_create") == 0);
   CHECK(memory_calls("buffer:create") == 0);
   CHECK(sink_contains("pfnCreateQueryHeap: query heap"));
   CHECK(sink_contains("gfx_caps.xfb_queries=FALSE"));
   CHECK(sink_contains("return E_NOTIMPL (0x80004001)"));
   hr = create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS, 4, 0);
   CHECK(hr == E_NOTIMPL);
   CHECK(sink_count("gfx_caps.xfb_queries=FALSE") == 1);
   d3d12_fake_backend_set_gfx_caps(NULL);

   /* 能力恢复后仍然建成。建堆时驱动把内部缓冲清零，先打开可写映射。 */
   sink_reset();
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_writable_mapping(1);
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS, 2, 0);
   CHECK(hr == S_OK);
   destroy_heap(heap_mem);
   CHECK(memory_calls("buffer:create") == memory_calls("buffer:destroy"));
}

/* 视频解码统计堆：Count × 32 字节的内部缓冲、建堆时清零、只读查询给出缓冲与
 * 地址，不建查询池、不需要初始化；Count 0 与其它类型同口径回 E_INVALIDARG
 *（用例 1、2）。 */
static void
case_video_decode_stats_heap(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   const struct d3d12_fake_backend_memory_call *mcall;
   const unsigned char *mapped;
   char want[128];
   int i;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));

   /* 映射要写进这块内存，假后端只在可写映射打开时交回真实指针；先让它把新分配
    * 的内存填成 0xCD，再核驱动清零后的 512 字节全 0。 */
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_fake_backend_set_map_fill(0xCD);
   hr = create_heap_at(heap_mem,
                       D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                       16, 0);
   CHECK(hr == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));
   CHECK(d3d12_query_heap_type(heap) ==
         D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS);
   CHECK(d3d12_query_heap_query_count(heap) == 16);
   CHECK(d3d12_query_heap_backend_pool(heap) == NULL);
   CHECK(backend_calls("cmd:query_pool_create") == 0);
   CHECK(memory_calls("buffer:create") == 1);
   mcall = memory_last_call("buffer:create");
   CHECK(mcall != NULL && mcall->size == (uint64_t)16 * 32);
   CHECK(d3d12_query_heap_video_decode_stats_buffer(heap) != NULL);
   CHECK(mcall != NULL &&
         d3d12_query_heap_video_decode_stats_buffer(heap) == mcall->handle);
   CHECK(d3d12_query_heap_video_decode_stats_address(heap) != 0);
   CHECK(mcall != NULL &&
         d3d12_query_heap_video_decode_stats_address(heap) == mcall->address);
   CHECK(memory_calls("memory:map") == 1);
   /* 视频解码统计堆的映射保持到拆堆（工作线程在 CPU 上写每一项），建堆时映射并
    * 清零之后不解除。 */
   CHECK(memory_calls("memory:unmap") == 0);
   CHECK(d3d12_query_heap_video_decode_stats_cpu(heap) != NULL);
   mcall = memory_last_call("memory:map");
   CHECK(mcall != NULL && mcall->handle != NULL);
   if (mcall != NULL && mcall->handle != NULL) {
      mapped = (const unsigned char *)mcall->handle;

      for (i = 0; i < 16 * 32; i++)
         CHECK(mapped[i] == 0);
   }
   /* 建堆时缓冲已清零，不需要初始化；遮挡堆的两项访问器对这个堆回空。 */
   CHECK(!d3d12_query_heap_needs_init(heap));
   CHECK(!d3d12_query_heap_claim_init(heap));
   CHECK(d3d12_query_heap_inline_buffer(heap) == NULL);
   CHECK(d3d12_query_heap_inline_address(heap) == 0);
   snprintf(want, sizeof(want),
            "pfnCreateQueryHeap: query heap %p created: type 4, count 16",
            (void *)heap);
   CHECK(sink_contains(want));

   destroy_heap(heap_mem);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(d3d12_query_heap_video_decode_stats_buffer(heap) == NULL);
   CHECK(d3d12_query_heap_video_decode_stats_address(heap) == 0);
   CHECK(d3d12_query_heap_video_decode_stats_cpu(heap) == NULL);
   CHECK(memory_calls("memory:unmap") == 1);
   CHECK(memory_calls("buffer:destroy") == 1);
   CHECK(memory_calls("memory:free") == 1);
   CHECK(memory_calls("buffer:create") == memory_calls("buffer:destroy"));
   snprintf(want, sizeof(want),
            "pfnDestroyQueryHeap: query heap %p destroyed: type 4, count 16",
            (void *)heap);
   CHECK(sink_contains(want));

   after = live_counts();
   CHECK(after.allocations == before.allocations);
   CHECK(after.contexts == before.contexts);

   /* Count 为 0：与其它类型同口径回 E_INVALIDARG，不建缓冲、不调后端。 */
   sink_reset();
   d3d12_fake_backend_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_heap_at(heap_mem,
                       D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
                       0, 0);
   CHECK(hr == E_INVALIDARG);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(memory_calls("buffer:create") == 0);
   CHECK(sink_contains("Count=0"));
   CHECK(sink_contains("(is 0)"));

   d3d12_fake_backend_set_map_fill(0);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 用例 28b：视频解码统计的三项访问器在别的堆类型上回空。遮挡堆有内联缓冲、
 * 时间戳堆有查询池，两者都不是视频解码统计堆：缓冲与 CPU 映射回 NULL，GPU 地址
 * 回 0（流输出统计堆在 case_so_statistics_heap 里核）。用例开可写映射，遮挡堆
 * 的映射与清零仍然走。 */
static void
case_video_decode_stats_accessors_other_heaps(void)
{
   static const D3D12DDI_QUERY_HEAP_TYPE types[] = {
      D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION,
      D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP,
   };
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   unsigned i;

   for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
      /* reset 会关掉可写映射，要在它之后打开：遮挡堆建立时驱动把内部缓冲清零。 */
      d3d12_fake_backend_reset();
      d3d12_fake_backend_set_writable_mapping(1);
      sink_reset();
      memset(heap_mem, 0, sizeof(heap_mem));
      CHECK(create_heap_at(heap_mem, types[i], 4, 0) == S_OK);
      CHECK(d3d12_query_heap_is_created(heap));
      CHECK(d3d12_query_heap_type(heap) == types[i]);
      CHECK(d3d12_query_heap_video_decode_stats_buffer(heap) == NULL);
      CHECK(d3d12_query_heap_video_decode_stats_address(heap) == 0);
      CHECK(d3d12_query_heap_video_decode_stats_cpu(heap) == NULL);
      destroy_heap(heap_mem);
      CHECK(!d3d12_query_heap_is_created(heap));
   }
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 新增的三类（用例 3）：遮挡堆的缓冲与清零、两类统计池的建池参数与待初始化
 * 状态、三类的建拆与计数配对。 */
static void
case_new_heap_types(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   const struct d3d12_fake_backend_cmd_call *call;
   const struct d3d12_fake_backend_memory_call *mcall;
   const unsigned char *mapped;
   char want[128];
   int i;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));

   /* 遮挡堆：后端收到一块 32 字节的缓冲与一次映射、一次解除映射，不建查询池。
    * 映射要写进这块内存，假后端只在可写映射打开时交回真实指针；先让假后端把
    * 新分配的内存填成 0xCD，再核驱动清零后的 32 字节全 0，证明清零确实执行过。 */
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_fake_backend_set_map_fill(0xCD);
   hr = create_occlusion_heap(heap_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));
   CHECK(d3d12_query_heap_type(heap) == D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION);
   CHECK(d3d12_query_heap_query_count(heap) == 4);
   CHECK(d3d12_query_heap_backend_pool(heap) == NULL);
   CHECK(backend_calls("cmd:query_pool_create") == 0);
   CHECK(memory_calls("buffer:create") == 1);
   mcall = memory_last_call("buffer:create");
   CHECK(mcall != NULL && mcall->size == (uint64_t)4 * 8);
   CHECK(d3d12_query_heap_inline_buffer(heap) != NULL);
   CHECK(mcall != NULL &&
         d3d12_query_heap_inline_buffer(heap) == mcall->handle);
   CHECK(d3d12_query_heap_inline_address(heap) != 0);
   CHECK(mcall != NULL &&
         d3d12_query_heap_inline_address(heap) == mcall->address);
   CHECK(memory_calls("memory:map") == 1);
   CHECK(memory_calls("memory:unmap") == 1);
   mcall = memory_last_call("memory:map");
   CHECK(mcall != NULL && mcall->handle != NULL);
   /* 映射到的 32 字节已清零（假后端的可写映射交回按大小清零的内存）。 */
   if (mcall != NULL && mcall->handle != NULL) {
      mapped = (const unsigned char *)mcall->handle;

      for (i = 0; i < 32; i++)
         CHECK(mapped[i] == 0);
   }
   CHECK(!d3d12_query_heap_needs_init(heap));
   CHECK(!d3d12_query_heap_claim_init(heap));
   snprintf(want, sizeof(want),
            "pfnCreateQueryHeap: query heap %p created: type 0, count 4",
            (void *)heap);
   CHECK(sink_contains(want));

   destroy_heap(heap_mem);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(d3d12_query_heap_inline_buffer(heap) == NULL);
   CHECK(d3d12_query_heap_inline_address(heap) == 0);
   CHECK(d3d12_query_heap_type(heap) == (D3D12DDI_QUERY_HEAP_TYPE)-1);
   CHECK(memory_calls("buffer:destroy") == 1);
   CHECK(memory_calls("memory:free") == 1);
   CHECK(memory_calls("buffer:create") == memory_calls("buffer:destroy"));
   snprintf(want, sizeof(want),
            "pfnDestroyQueryHeap: query heap %p destroyed: type 0, count 4",
            (void *)heap);
   CHECK(sink_contains(want));

   d3d12_fake_backend_set_map_fill(0);
   d3d12_fake_backend_set_writable_mapping(0);

   /* 两类管线统计：各建一个统计池，类型为管线统计、统计位前 11 位全开。 */
   sink_reset();
   d3d12_fake_backend_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS,
                       4, 0);
   CHECK(hr == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));
   CHECK(d3d12_query_heap_type(heap) ==
         D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS);
   CHECK(d3d12_query_heap_query_count(heap) == 4);
   CHECK(d3d12_query_heap_needs_init(heap));
   CHECK(backend_calls("cmd:query_pool_create") == 1);
   call = backend_last_call("cmd:query_pool_create");
   CHECK(call != NULL && call->query_kind == D3D12_QUERY_KIND_PIPELINE_STATISTICS);
   CHECK(call != NULL && call->statistics == D3D12_QUERY_STAT_ALL);
   CHECK(call != NULL && call->size == 4);
   CHECK(memory_calls("buffer:create") == 0);
   snprintf(want, sizeof(want),
            "pfnCreateQueryHeap: query heap %p created: type 2, count 4",
            (void *)heap);
   CHECK(sink_contains(want));
   destroy_heap(heap_mem);
   CHECK(backend_calls("cmd:query_pool_create") == 1);
   CHECK(backend_calls("cmd:query_pool_destroy") == 1);
   snprintf(want, sizeof(want),
            "pfnDestroyQueryHeap: query heap %p destroyed: type 2, count 4",
            (void *)heap);
   CHECK(sink_contains(want));

   sink_reset();
   d3d12_fake_backend_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_heap_at(heap_mem,
                       D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1, 4, 0);
   CHECK(hr == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));
   CHECK(d3d12_query_heap_type(heap) ==
         D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1);
   CHECK(d3d12_query_heap_needs_init(heap));
   /* 管线统计 1 建两个池：先网格图元生成查询池（类型 1000328000、统计位 0），
    * 建成才把统计池的位扩到 13 位（0x1fff）。 */
   CHECK(backend_calls("cmd:query_pool_create") == 2);
   call = backend_call_named("cmd:query_pool_create", 0);
   CHECK(call != NULL &&
         call->query_kind == D3D12_QUERY_KIND_MESH_PRIMITIVES_GENERATED);
   CHECK(call != NULL && call->statistics == 0 && call->size == 4);
   call = backend_call_named("cmd:query_pool_create", 1);
   CHECK(call != NULL && call->query_kind == D3D12_QUERY_KIND_PIPELINE_STATISTICS);
   CHECK(call != NULL && call->statistics == D3D12_QUERY_STAT_ALL_MESH_SHADER);
   CHECK(call != NULL && call->size == 4);
   /* 两个池的句柄都可读。假后端对每次建立交回同一个对象，因此两者相等；两次
    * 建立各自的 kind 由上面的记录区分。 */
   CHECK(d3d12_query_heap_backend_pool(heap) != NULL);
   CHECK(d3d12_query_heap_mesh_pool(heap) != NULL);
   snprintf(want, sizeof(want),
            "pfnCreateQueryHeap: query heap %p created: type 7, count 4",
            (void *)heap);
   CHECK(sink_contains(want));
   destroy_heap(heap_mem);
   CHECK(backend_calls("cmd:query_pool_destroy") == 2);
   CHECK(d3d12_query_heap_backend_pool(heap) == NULL);
   CHECK(d3d12_query_heap_mesh_pool(heap) == NULL);
   snprintf(want, sizeof(want),
            "pfnDestroyQueryHeap: query heap %p destroyed: type 7, count 4",
            (void *)heap);
   CHECK(sink_contains(want));

   after = live_counts();
   CHECK(after.allocations == before.allocations);
   CHECK(after.contexts == before.contexts);
}

/* 统计池无法创建（例如内部设备没有启用 pipelineStatisticsQuery）：回 E_NOTIMPL、
 * 写原因、两个池的建与拆成对；注入恢复后建堆仍然成功（用例 4）。这里的失败注入
 * 让每一次建池都失败：管线统计 1 先建网格图元池（失败，写三项按 0 的原因、统计位
 * 退回 11 位），再建统计池（同样失败）。 */
static void
case_stats_pool_failure(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));

   d3d12_fake_backend_fail_query_pool_create(E_OUTOFMEMORY);
   hr = create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1,
                       4, 0);
   d3d12_fake_backend_fail_query_pool_create(S_OK);
   CHECK(hr == E_NOTIMPL);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(backend_calls("cmd:query_pool_create") == 2);
   CHECK(backend_calls("cmd:query_pool_destroy") == 2);
   CHECK(sink_contains("the mesh primitives query pool is not created"));
   CHECK(sink_contains("backend query_pool_create returned HRESULT 0x8007000e"));
   CHECK(sink_contains("type 7, count 4, statistics 0x7ff"));
   CHECK(sink_contains("return 0x80004001"));

   sink_reset();
   CHECK(create_heap_at(heap_mem,
                       D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1, 4, 0) ==
         S_OK);
   CHECK(d3d12_query_heap_is_created(heap));
   CHECK(d3d12_query_heap_needs_init(heap));
   destroy_heap(heap_mem);
   CHECK(backend_calls("cmd:query_pool_create") == 4);
   CHECK(backend_calls("cmd:query_pool_destroy") == 4);
}

/* 遮挡堆的映射失败：回后端的 HRESULT、写原因、拆掉缓冲与内部堆；注入恢复后
 * 建堆仍然成功（用例 5）。 */
static void
case_occlusion_map_failure(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_set_writable_mapping(1);

   d3d12_fake_backend_fail_memory_map(E_OUTOFMEMORY);
   hr = create_occlusion_heap(heap_mem);
   d3d12_fake_backend_fail_memory_map(S_OK);
   CHECK(hr == E_OUTOFMEMORY);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(memory_calls("buffer:create") == 1);
   CHECK(memory_calls("buffer:destroy") == 1);
   CHECK(memory_calls("memory:free") == 1);
   CHECK(sink_contains("mapping the internal heap"));
   CHECK(sink_contains("0x8007000e"));

   sink_reset();
   CHECK(create_occlusion_heap(heap_mem) == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));
   CHECK(d3d12_query_heap_inline_buffer(heap) != NULL);
   destroy_heap(heap_mem);

   d3d12_fake_backend_set_writable_mapping(0);
}

/* 表外取值：枚举跳过 6，8 与更大值不是查询堆类型，回 E_INVALIDARG。 */
static void
case_type_undefined_rejections(void)
{
   static const unsigned types[5] = { 6, 8, 9, 0x80000000u, 0xFFFFFFFFu };
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   char want[96];
   int i;
   HRESULT hr;

   for (i = 0; i < 5; i++) {
      d3d12_fake_backend_reset();
      sink_reset();
      memset(heap_mem, 0, sizeof(heap_mem));

      hr = create_heap_at(heap_mem, (D3D12DDI_QUERY_HEAP_TYPE)types[i], 64, 0);
      CHECK(hr == E_INVALIDARG);
      CHECK(!d3d12_query_heap_is_created(heap));
      CHECK(backend_calls("cmd:query_pool_create") == 0);
      snprintf(want, sizeof(want), "Type=%u", types[i]);
      CHECK(sink_contains(want));
      CHECK(sink_contains("is not a D3D12DDI_QUERY_HEAP_TYPE value"));
   }
}

static void
case_count_and_node_mask(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   const struct d3d12_fake_backend_cmd_call *call;
   HRESULT hr;

   /* Count 为 0：回 E_INVALIDARG，没有建出，没有调后端。 */
   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 0, 0);
   CHECK(hr == E_INVALIDARG);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(backend_calls("cmd:query_pool_create") == 0);
   CHECK(sink_contains("Count=0"));
   CHECK(sink_contains("(is 0)"));

   /* Count 的边界：1 与 65536 都建出，后端按原值收到。 */
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 1, 0);
   CHECK(hr == S_OK);
   call = d3d12_fake_backend_cmd_call(0);
   CHECK(call != NULL && call->size == 1);
   destroy_heap(heap_mem);

   sink_reset();
   d3d12_fake_backend_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 65536, 0);
   CHECK(hr == S_OK);
   call = d3d12_fake_backend_cmd_call(0);
   CHECK(call != NULL && call->size == 65536);
   destroy_heap(heap_mem);

   /* NodeMask 的 0 与 1 收下，2 拒绝（单适配器只认 0 与 1）。 */
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 64, 1);
   CHECK(hr == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));
   destroy_heap(heap_mem);

   sink_reset();
   d3d12_fake_backend_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 64, 2);
   CHECK(hr == E_INVALIDARG);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(backend_calls("cmd:query_pool_create") == 0);
   CHECK(sink_contains("NodeMask=2"));
   CHECK(sink_contains("is not 0 or 1"));
}

/* 后端建查询池失败：回它的 HRESULT，随后拆池一次，后端建与拆次数相等；销毁
 * 没有建出的对象只写原因；注入恢复后建堆仍然成功。 */
static void
case_backend_failure(void)
{
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));

   d3d12_fake_backend_fail_query_pool_create(E_OUTOFMEMORY);
   hr = create_timestamp_heap(heap_mem);
   d3d12_fake_backend_fail_query_pool_create(S_OK);
   CHECK(hr == E_OUTOFMEMORY);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(backend_calls("cmd:query_pool_create") == 1);
   CHECK(backend_calls("cmd:query_pool_destroy") == 1);
   CHECK(sink_contains("backend query_pool_create returned HRESULT "
                       "0x8007000e"));

   sink_reset();
   destroy_heap(heap_mem);
   CHECK(sink_contains("was not created"));
   CHECK(backend_calls("cmd:query_pool_destroy") == 1);

   /* 注入恢复后建堆仍然成功。 */
   CHECK(create_timestamp_heap(heap_mem) == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));
   destroy_heap(heap_mem);
   CHECK(backend_calls("cmd:query_pool_create") == 2);
   CHECK(backend_calls("cmd:query_pool_destroy") == 2);

   after = live_counts();
   CHECK(after.allocations == before.allocations);
   CHECK(after.contexts == before.contexts);
}

static void
case_null_arguments(void)
{
   D3D12DDI_HDEVICE null_device;
   D3D12DDI_HDEVICE hDevice = make_device();
   D3D12DDI_HQUERYHEAP hHeap;
   D3D12DDIARG_CREATE_QUERY_HEAP_0001 args;
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   HRESULT hr;

   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP;
   args.Count = 64;
   memset(&null_device, 0, sizeof(null_device));

   /* 设备为空。 */
   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;
   hr = core_table.pfnCreateQueryHeap(null_device, &args, hHeap);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("pfnCreateQueryHeap: invalid argument: hDevice is "
                       "NULL"));
   CHECK(backend_calls("cmd:query_pool_create") == 0);

   /* 私有内存为空。 */
   sink_reset();
   memset(&hHeap, 0, sizeof(hHeap));
   hr = core_table.pfnCreateQueryHeap(hDevice, &args, hHeap);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("hHeap.pDrvPrivate is NULL"));

   /* 描述为空。 */
   sink_reset();
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap_mem;
   hr = core_table.pfnCreateQueryHeap(hDevice, NULL, hHeap);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("args=0 (is NULL)"));

   /* 销毁的空参数：私有内存为空，以及销毁没有建出的对象。 */
   sink_reset();
   memset(&hHeap, 0, sizeof(hHeap));
   core_table.pfnDestroyQueryHeap(hDevice, hHeap);
   CHECK(sink_contains("pfnDestroyQueryHeap: invalid argument"));
   CHECK(sink_contains("hHeap.pDrvPrivate is NULL"));

   sink_reset();
   destroy_heap(heap_mem);
   CHECK(sink_contains("pfnDestroyQueryHeap: query heap"));
   CHECK(sink_contains("was not created"));
   CHECK(backend_calls("cmd:query_pool_destroy") == 0);

   after = live_counts();
   CHECK(after.allocations == before.allocations);
   CHECK(after.contexts == before.contexts);
}

/* EndQuery：录制中的列表写时间戳，下标与查询类型的拒绝，堆句柄的核对。 */
static void
case_end_query(void)
{
   static const unsigned other_types[12] = { 0, 1, 3, 4, 5, 6, 7, 8, 9, 10,
                                             0x80000000u, 0xFFFFFFFFu };
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   const struct d3d12_fake_backend_cmd_call *call;
   void *pool;
   int i;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   memset(heap_mem2, 0, sizeof(heap_mem2));
   hr = create_timestamp_heap(heap_mem);
   CHECK(hr == S_OK);
   pool = d3d12_query_heap_backend_pool(heap);
   CHECK(pool != NULL);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();

   /* 录制中的列表：时间戳写进后端（堆的池与下标照原样），随即这一个下标复制进
    * 堆的内联缓冲、录一道屏障。 */
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0);
   CHECK(backend_calls("cmd:write_timestamp") == 1);
   call = backend_last_call("cmd:write_timestamp");
   CHECK(call != NULL && call->query_pool == pool);
   CHECK(call != NULL && call->index == 0);
   CHECK(backend_calls("cmd:copy_query_results") == 1);
   CHECK(backend_calls("cmd:barrier") == 1);
   call = backend_last_call("cmd:copy_query_results");
   CHECK(call != NULL && call->dst_buffer == d3d12_query_heap_inline_buffer(heap));

   /* 下标越过堆的个数：等于 Count 与更大各拒绝一次，同一原因只写第一次。 */
   sink_reset();
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 64);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 65);
   CHECK(backend_calls("cmd:write_timestamp") == 1);
   CHECK(sink_contains("EndIndex=64 is outside the query heap (count=64)"));
   CHECK(sink_count("is outside the query heap") == 1);

   /* 查询类型 0～10 与表外取值：除 TIMESTAMP（2）外各拒绝一次，归 D12-QRY
    * 的原因只写第一次、之后计数。 */
   sink_reset();
   for (i = 0; i < 12; i++)
      call_end_query(list_mem, heap_mem, other_types[i], 0);
   CHECK(backend_calls("cmd:write_timestamp") == 1);
   CHECK(sink_contains("QueryType=0 is not a timestamp query type (D12-QRY)"));
   CHECK(sink_count("is not a timestamp query type (D12-QRY)") == 1);

   /* 复制队列时间戳堆：同一入口仍然写时间戳，复制进它自己的内联缓冲。 */
   sink_reset();
   CHECK(create_copy_queue_heap(heap_mem2) == S_OK);
   call_end_query(list_mem, heap_mem2, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0);
   CHECK(backend_calls("cmd:write_timestamp") == 2);
   CHECK(backend_calls("cmd:copy_query_results") == 2);
   call = backend_last_call("cmd:copy_query_results");
   CHECK(call != NULL &&
         call->dst_buffer == d3d12_query_heap_inline_buffer(as_heap(heap_mem2)));
   CHECK(call != NULL && call->offset == 0 && call->count == 1);

   /* 堆句柄为空与对象没有建出：各写一行原因、跳过。 */
   sink_reset();
   call_end_query(list_mem, NULL, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0);
   CHECK(sink_contains("pfnEndQuery: command list"));
   CHECK(sink_contains("query heap handle is NULL"));
   CHECK(backend_calls("cmd:write_timestamp") == 2);

   sink_reset();
   {
      uint64_t fresh[64];

      memset(fresh, 0, sizeof(fresh));
      call_end_query(list_mem, fresh, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0);
      CHECK(sink_contains("is not a created query heap"));
   }
   CHECK(backend_calls("cmd:write_timestamp") == 2);

   destroy_heap(heap_mem2);
   destroy_heap(heap_mem);
   end_recording(list_mem);
}

/* BeginQuery：时间戳没有开始阶段，写原因、忽略；其余查询类型走归 D12-QRY
 * 的原因。 */
static void
case_begin_query(void)
{
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_timestamp_heap(heap_mem);
   CHECK(hr == S_OK);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();

   sink_reset();
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0);
   CHECK(backend_calls("cmd:write_timestamp") == 0);
   CHECK(sink_contains("pfnBeginQuery: command list"));
   CHECK(sink_contains("a timestamp query has no begin phase, the call is "
                       "ignored"));

   call_begin_query(list_mem, heap_mem, 0, 0);
   call_begin_query(list_mem, heap_mem, 3, 0);
   CHECK(backend_calls("cmd:write_timestamp") == 0);
   CHECK(sink_contains("QueryType=0 is not a timestamp query type (D12-QRY)"));
   CHECK(sink_count("is not a timestamp query type (D12-QRY)") == 1);

   /* 堆句柄为空：写原因、跳过（核对顺序在类型核对之前）。 */
   sink_reset();
   call_begin_query(list_mem, NULL, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0);
   CHECK(sink_contains("pfnBeginQuery: command list"));
   CHECK(sink_contains("query heap handle is NULL"));
   CHECK(backend_calls("cmd:write_timestamp") == 0);

   destroy_heap(heap_mem);
   end_recording(list_mem);
}

/* ResolveQueryData：对齐与区间的接受与拒绝、个数 0、目的的核对。 */
static void
case_resolve_query(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   const struct d3d12_fake_backend_cmd_call *call;
   uint64_t buffer_base;
   void *buf;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_timestamp_heap(heap_mem);
   CHECK(hr == S_OK);
   hr = create_buffer(heap_mem_dst, res_mem_dst, 65536);
   CHECK(hr == S_OK);
   buf = backend_buffer(res_mem_dst);
   CHECK(buf != NULL);
   buffer_base =
      d3d12_resource_offset((const struct d3d12_resource *)res_mem_dst);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();

   /* 偏移 0：起始 0 起两个结果，从堆的内联缓冲整段复制：源是内联缓冲的偏移 0、
    * 大小 2 × 8，目的是缓冲与偏移（加资源的放置偏移）；不复制查询池。复制之后
    * 一道传输读到传输写的屏障。 */
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0, 2,
                      res_mem_dst, 0);
   CHECK(backend_calls("cmd:copy_query_results") == 0);
   CHECK(backend_calls("cmd:copy_buffer") == 1);
   call = backend_last_call("cmd:copy_buffer");
   CHECK(call != NULL &&
         call->src_buffer == d3d12_query_heap_inline_buffer(heap));
   CHECK(call != NULL && call->src_offset == 0 && call->size == 16);
   CHECK(call != NULL && call->dst_buffer == buf &&
         call->dst_offset == buffer_base);
   CHECK(backend_calls("cmd:barrier") == 1);
   call = backend_last_call("cmd:barrier");
   CHECK(call != NULL && call->src_stages == D3D12_CMD_STAGE_ALL_TRANSFER &&
         call->src_access == D3D12_CMD_ACCESS_TRANSFER_READ &&
         call->dst_stages == D3D12_CMD_STAGE_ALL_TRANSFER &&
         call->dst_access == D3D12_CMD_ACCESS_TRANSFER_WRITE);

   /* 偏移 8 与区间末端：偏移加 8×个数恰等于缓冲大小收下。 */
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 8, 1,
                      res_mem_dst, 8);
   CHECK(backend_calls("cmd:copy_buffer") == 2);
   call = backend_last_call("cmd:copy_buffer");
   CHECK(call != NULL && call->src_offset == 64 && call->size == 8 &&
         call->dst_offset == buffer_base + 8);

   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0, 1,
                      res_mem_dst, 65528);
   CHECK(backend_calls("cmd:copy_buffer") == 3);

   /* 偏移 4：不是 8 的倍数，写一行原因、跳过。 */
   sink_reset();
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0, 1,
                      res_mem_dst, 4);
   CHECK(backend_calls("cmd:copy_buffer") == 3);
   CHECK(sink_contains("DestinationOffset=4 is not 8-byte aligned"));

   /* 偏移加 8×个数越过缓冲（65544 > 65536）与回绕的取值（偏移超过大小）：
    * 同一原因只写第一次。 */
   sink_reset();
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0, 2,
                      res_mem_dst, 65528);
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0, 1,
                      res_mem_dst, 0xFFFFFFFFFFFFFFFFull);
   CHECK(backend_calls("cmd:copy_buffer") == 3);
   CHECK(sink_contains("DestinationOffset=65528 plus 16 bytes (2 results) "
                       "exceeds the resource size=65536"));
   CHECK(sink_count("exceeds the resource size") == 1);

   /* 起始下标加个数越过堆（65 > 64）与 32 位和回绕的取值（0xFFFFFFFF + 2
    * 按 64 位算不回绕）：同一原因只写第一次。 */
   sink_reset();
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 63, 2,
                      res_mem_dst, 0);
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP,
                      0xFFFFFFFFu, 2, res_mem_dst, 0);
   CHECK(backend_calls("cmd:copy_buffer") == 3);
   CHECK(sink_contains("StartElement=63 plus ElementCount=2 exceeds the query "
                       "heap (count=64)"));
   CHECK(sink_count("exceeds the query heap") == 1);

   /* 个数 0：什么也不录（不是拒绝）。 */
   sink_reset();
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0, 0,
                      res_mem_dst, 0);
   CHECK(backend_calls("cmd:copy_buffer") == 3);
   CHECK(sink_count("is skipped") == 0);

   /* 目的句柄为空与对象没有建出：各写一行原因、跳过。 */
   sink_reset();
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0, 1,
                      NULL, 0);
   CHECK(sink_contains("pfnResolveQueryData: command list"));
   CHECK(sink_contains("hDrvDestinationBuffer handle is NULL"));
   CHECK(backend_calls("cmd:copy_buffer") == 3);

   sink_reset();
   {
      uint64_t fresh[64];

      memset(fresh, 0, sizeof(fresh));
      call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0,
                         1, fresh, 0);
      CHECK(sink_contains("is not a created buffer"));
   }
   CHECK(backend_calls("cmd:copy_buffer") == 3);

   /* 目的是建出的纹理：建成了但没有后端缓冲，写出资源类型的取值、跳过，列表
    * 不进出错态（随后的合法解析仍然录）。 */
   {
      static uint64_t tex_heap[64], tex_res[96];
      D3D12DDIARG_CREATEHEAP_0001 heap_desc;
      D3D12DDIARG_CREATERESOURCE_0109 desc;
      D3D12DDI_HHEAP hHeap;
      D3D12DDI_HRTRESOURCE hRTHeap;
      D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
      D3D12DDI_HRESOURCE hResource;

      memset(tex_heap, 0, sizeof(tex_heap));
      memset(tex_res, 0, sizeof(tex_res));
      memset(&heap_desc, 0, sizeof(heap_desc));
      heap_desc.ByteSize = 65536;
      heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
      heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
      heap_desc.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
      heap_desc.CreationNodeMask = 1;
      heap_desc.VisibleNodeMask = 1;
      memset(&desc, 0, sizeof(desc));
      desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
      desc.Width = 16;
      desc.Height = 16;
      desc.DepthOrArraySize = 1;
      desc.MipLevels = 1;
      desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      desc.SampleDesc.Count = 1;
      desc.Layout = D3D12DDI_TL_UNDEFINED;
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
      desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
      memset(&hHeap, 0, sizeof(hHeap));
      memset(&hRTHeap, 0, sizeof(hRTHeap));
      memset(&session, 0, sizeof(session));
      memset(&hResource, 0, sizeof(hResource));
      hHeap.pDrvPrivate = tex_heap;
      hRTHeap.handle = (void *)TEST_RT_RESOURCE;
      hResource.pDrvPrivate = tex_res;
      CHECK(core_table.pfnCreateHeapAndResource(
               make_device(), &heap_desc, hHeap, hRTHeap, &desc,
               &board_clear_values, session, hResource) == S_OK);

      sink_reset();
      call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0,
                         1, tex_res, 0);
      CHECK(sink_contains("ResourceType=3 is not BUFFER (1), the resolve is "
                          "skipped"));
      CHECK(backend_calls("cmd:copy_buffer") == 3);
      CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
            D3D12_CMD_LIST_STATE_RECORDING);
      call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0,
                         1, res_mem_dst, 0);
      CHECK(backend_calls("cmd:copy_buffer") == 4);

      destroy_buffer(tex_heap, tex_res);
   }

   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_heap(heap_mem);
   end_recording(list_mem);
}

/* 遮挡查询在通道外开始与结束：不录开始与结束，EndQuery 记一项零项；关闭时不复制，
 * 上传一张一项的表（个数 0，着色器写 0）、派发一次汇集（用例 1）。 */
static void
case_occlusion_queries(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   struct d3d12_cmd_query_tables *tables;
   const struct d3d12_fake_backend_cmd_call *call;
   const uint32_t *table;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_set_writable_mapping(1);
   hr = create_occlusion_heap(heap_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   tables = query_tables_of(list_mem);
   CHECK(tables != NULL && tables->active_count == 0 &&
         tables->pending_count == 0);

   /* 通道外开始：只记一条活动查询（状态"已复位"），不录后端。 */
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(tables != NULL && tables->active_count == 1);
   CHECK(tables != NULL && tables->pending_count == 0);
   CHECK(backend_calls("cmd:begin_query") == 0);
   CHECK(backend_calls("cmd:end_query") == 0);

   /* 结束：这次查询没有被任何一段覆盖过，不录开始与结束，在待汇集表里记一项
    * 零项（池为空、槽 0）。 */
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(backend_calls("cmd:begin_query") == 0);
   CHECK(backend_calls("cmd:end_query") == 0);
   CHECK(tables != NULL && tables->active_count == 0 &&
         tables->pending_count == 1);
   CHECK(tables != NULL && tables->pending_count == 1 &&
         tables->pending[0].pool == NULL && tables->pending[0].slot == 0 &&
         tables->pending[0].index == 0);

   /* 关闭：零项不复制；上传一张一项的表（目的下标 0、首个结果 0、个数 0，着色器
    * 写 0）、派发一次，随后录全屏障并结束命令缓冲。 */
   close_list(list_mem);
   CHECK(tables != NULL && tables->pending_count == 0);
   CHECK(backend_calls("cmd:copy_query_results") == 0);
   CHECK(backend_calls("cmd:update_buffer") == 1);
   call = backend_last_call("cmd:update_buffer");
   CHECK(call != NULL && call->size == 16);
   table = call != NULL ? (const uint32_t *)call->data : NULL;
   CHECK(table != NULL);
   if (table != NULL)
      CHECK(table[0] == 0 && table[1] == 0 && table[2] == 0 && table[3] == 0);
   CHECK(backend_calls("cmd:bind_compute_shader") == 1);
   CHECK(backend_calls("cmd:dispatch") == 1);
   CHECK(backend_calls("cmd:barrier") == 3);
   CHECK(backend_calls("cmd:cmdbuf_end") == 1);

   end_recording(list_mem);
   destroy_heap(heap_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 多视图通道里开了随即结束、中间没有绘制：不录开始与结束，记一项零项；关闭时
 * 不复制，汇集表一项的个数为 0。 */
static void
case_multiview_occlusion(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   struct d3d12_cmd_query_tables *tables;
   const struct d3d12_fake_backend_cmd_call *call;
   struct d3d12_cmd_pass *pass;
   D3D12DDI_HCOMMANDLIST hList = list_handle(list_mem);
   void *cmdbuf;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_set_writable_mapping(1);
   hr = create_occlusion_heap(heap_mem);
   CHECK(hr == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));

   begin_recording(list_mem);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   pass = d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(pass != NULL);
   /* 无附件的通道，掩码 0x3：多视图通道。 */
   CHECK(d3d12_cmd_pass_open_for_binding_mask(pass, hList, &dev_mem, cmdbuf,
                                              NULL, 0x3));
   CHECK(pass->open == true);
   CHECK(pass->view_mask == 0x3u);

   tables = query_tables_of(list_mem);
   /* 通道开着时开始：只加进集合，不录开始（段由绘制前的"通道已开"钩子开）。 */
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(tables != NULL && tables->active_count == 1);
   CHECK(tables != NULL &&
         tables->active[0].state == D3D12_CMD_QUERY_STATE_RESET);
   CHECK(backend_calls("cmd:begin_query") == 0);

   /* 中间没有绘制就结束：不录开始与结束（PanVK 对段内没有绘制的结束走通道外的
    * 路径，多视图通道里断言失败），记一项零项。 */
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(backend_calls("cmd:begin_query") == 0);
   CHECK(backend_calls("cmd:end_query") == 0);
   CHECK(tables != NULL && tables->active_count == 0);
   CHECK(tables != NULL && tables->pending_count == 1);
   if (tables != NULL && tables->pending_count == 1)
      CHECK(tables->pending[0].index == 0 && tables->pending[0].pool == NULL);
   CHECK(pass->open == true);

   /* 关闭：零项不复制，表一项的个数为 0。 */
   close_list(list_mem);
   CHECK(tables != NULL && tables->pending_count == 0);
   CHECK(backend_calls("cmd:copy_query_results") == 0);
   CHECK(backend_calls("cmd:update_buffer") == 1);
   call = backend_last_call("cmd:update_buffer");
   CHECK(call != NULL && call->data != NULL &&
         ((const uint32_t *)call->data)[2] == 0);

   end_recording(list_mem);
   destroy_heap(heap_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* BeginQuery 在通道外（只改集合、不取槽）之后，视图实例化的绘制把通道开成多视图：
 * "通道已开"钩子按掩码的位数取 2 个连续槽开共用段（首槽 0，没有作废的段）；结束
 * 按首槽录，两个槽都进待汇集表。 */
static void
case_multiview_occlusion_opened_later(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   struct d3d12_cmd_query_tables *tables;
   const struct d3d12_fake_backend_cmd_call *call;
   struct d3d12_cmd_pass *pass;
   D3D12DDI_HCOMMANDLIST hList = list_handle(list_mem);
   void *cmdbuf;
   uint32_t first_slot;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_occlusion_heap(heap_mem) == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));

   begin_recording(list_mem);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   pass = d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(pass != NULL);
   tables = query_tables_of(list_mem);

   /* 通道外开始：只加进集合，状态"已复位"、没有段（不取槽）、不录后端。 */
   CHECK(pass->open == false);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(tables != NULL && tables->active_count == 1);
   CHECK(tables != NULL && tables->active[0].state == D3D12_CMD_QUERY_STATE_RESET);
   CHECK(tables != NULL && tables->active[0].slot_count == 0 &&
         tables->active[0].pool == NULL);
   CHECK(backend_calls("cmd:begin_query") == 0);
   CHECK(backend_calls("cmd:query_pool_create") == 0);

   /* 视图实例化的绘制开多视图通道（掩码 0x3）：按掩码的位数取 2 个连续槽开
    * 共用段，首槽是池的 0 号。 */
   CHECK(d3d12_cmd_pass_open_for_binding_mask(pass, hList, &dev_mem, cmdbuf,
                                              NULL, 0x3));
   CHECK(pass->open == true);
   CHECK(pass->view_mask == 0x3u);
   CHECK(tables != NULL && tables->active[0].slot_count == 2);
   CHECK(tables != NULL && tables->active[0].state == D3D12_CMD_QUERY_STATE_STARTED);
   CHECK(backend_calls("cmd:begin_query") == 1);
   call = backend_last_call("cmd:begin_query");
   first_slot = tables != NULL ? tables->active[0].slot : 0;
   CHECK(first_slot == 0);
   CHECK(call != NULL && call->index == first_slot);
   CHECK(call != NULL && call->precise == true && call->reset == false);

   /* 一次视图实例化的绘制（通道已开着、掩码相同，钩子不动已开始的段）。 */
   CHECK(dev_mem.backend->cmd->cmd_draw(&dev_mem, cmdbuf, 3, 1, 0, 0) == S_OK);

   /* 结束按首槽录；两个槽都进待汇集表（连续，同一个池）。 */
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(backend_calls("cmd:end_query") == 1);
   call = backend_last_call("cmd:end_query");
   CHECK(call != NULL && call->index == first_slot);
   CHECK(tables != NULL && tables->active_count == 0);
   CHECK(tables != NULL && tables->pending_count == 2);
   if (tables != NULL && tables->pending_count == 2) {
      CHECK(tables->pending[0].index == 0 &&
            tables->pending[0].slot == first_slot);
      CHECK(tables->pending[1].index == 0 &&
            tables->pending[1].slot == first_slot + 1);
      CHECK(tables->pending[0].pool == tables->pending[1].pool);
   }

   end_recording(list_mem);
   destroy_heap(heap_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 单视图通道里的一次绘制：绘制一侧先按当前绑定请求开通道（它调"通道已开"钩子，
 * 段在这里开），再经后端表录一次 cmd_draw。 */
static void
sv_draw(struct d3d12_cmd_pass *pass, D3D12DDI_HCOMMANDLIST hList, void *cmdbuf)
{
   CHECK(d3d12_cmd_pass_open_for_binding(pass, hList, &dev_mem, cmdbuf, NULL));
   CHECK(dev_mem.backend->cmd->cmd_draw(&dev_mem, cmdbuf, 3, 1, 0, 0) == S_OK);
}

/* 多视图通道（掩码 0x3）里的一次绘制：绘制一侧先按掩码请求开通道（它调"通道已开"
 * 钩子，段在这里开），再经后端表录一次 cmd_draw。 */
static void
mv_draw(struct d3d12_cmd_pass *pass, D3D12DDI_HCOMMANDLIST hList, void *cmdbuf)
{
   CHECK(d3d12_cmd_pass_open_for_binding_mask(pass, hList, &dev_mem, cmdbuf,
                                              NULL, 0x3));
   CHECK(dev_mem.backend->cmd->cmd_draw(&dev_mem, cmdbuf, 3, 1, 0, 0) == S_OK);
}

/* 多视图通道里连续两次 BeginQuery、再一次 BeginQuery 与 EndQuery，每次集合变动
 * 之后各一次绘制：每一对 cmd_begin_query 与 cmd_end_query 之间至少一次 cmd_draw
 * （段内没有绘制时 PanVK 走通道外的结束路径，多视图通道里断言失败）；任何时刻
 * 至多一个未配对的开始；每段取两个连续槽。下标 2 开了随即结束、中间没有绘制，
 * 记一项零项。 */
static void
case_multiview_occlusion_draws(void)
{
   struct d3d12_cmd_query_tables *tables;
   struct d3d12_cmd_pass *pass;
   D3D12DDI_HCOMMANDLIST hList = list_handle(list_mem);
   void *cmdbuf;
   bool open = false;
   bool drawn = false;
   bool pairs_ok = true;
   int begins = 0;
   int i, n;
   uint32_t j;
   uint32_t zero_items = 0;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_occlusion_heap(heap_mem) == S_OK);

   begin_recording(list_mem);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   pass = d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(pass != NULL);
   tables = query_tables_of(list_mem);
   CHECK(d3d12_cmd_pass_open_for_binding_mask(pass, hList, &dev_mem, cmdbuf,
                                              NULL, 0x3));

   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   mv_draw(pass, hList, cmdbuf);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 1);
   mv_draw(pass, hList, cmdbuf);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 2);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 2);
   mv_draw(pass, hList, cmdbuf);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 1);

   /* 段：{0}（一次绘制）、{0,1}（一次绘制）、{0,1}（下标 2 结束之后的那次绘制）。 */
   CHECK(backend_calls("cmd:begin_query") == 3);
   CHECK(backend_calls("cmd:end_query") == 3);
   n = d3d12_fake_backend_step_count();
   for (i = 0; i < n; i++) {
      const char *step = d3d12_fake_backend_step(i);

      if (step == NULL)
         continue;
      if (strcmp(step, "cmd:begin_query") == 0) {
         const struct d3d12_fake_backend_cmd_call *call =
            backend_call_named("cmd:begin_query", begins++);

         if (open)
            pairs_ok = false;
         if (call != NULL && call->precise != true)
            pairs_ok = false;
         open = true;
         drawn = false;
      } else if (strcmp(step, "draw:draw") == 0) {
         drawn = true;
      } else if (strcmp(step, "cmd:end_query") == 0) {
         if (!open || !drawn)
            pairs_ok = false;
         open = false;
      }
   }
   CHECK(pairs_ok);
   CHECK(!open);

   /* 待汇集：三段各两个槽，下标 0 三段（6 项）、下标 1 两段（4 项），下标 2 一项
    * 零项。 */
   CHECK(tables != NULL && tables->pending_count == 11);
   if (tables != NULL) {
      for (j = 0; j < tables->pending_count; j++) {
         if (tables->pending[j].pool == NULL) {
            zero_items++;
            CHECK(tables->pending[j].index == 2);
         }
      }
   }
   CHECK(zero_items == 1);

   close_list(list_mem);
   CHECK(tables != NULL && tables->pending_count == 0);
   end_recording(list_mem);
   destroy_heap(heap_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 同一张列表里对同一下标查两次：第一次尚未汇集的段被丢弃，关闭时只剩第二次
 * 的那一段（用例 2）。 */
static void
case_occlusion_duplicate(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   struct d3d12_cmd_query_tables *tables;
   const struct d3d12_fake_backend_cmd_call *call;
   const uint32_t *table;
   struct d3d12_cmd_pass *pass;
   D3D12DDI_HCOMMANDLIST hList = list_handle(list_mem);
   void *cmdbuf;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_occlusion_heap(heap_mem) == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));

   begin_recording(list_mem);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   tables = query_tables_of(list_mem);
   pass = d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(pass != NULL);

   /* 两次都在通道里开始、一次绘制、结束。 */
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   sv_draw(pass, hList, cmdbuf);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(tables != NULL && tables->pending_count == 1);

   /* 再来一次：丢弃这张列表里还没汇集的第一次的段，下一次绘制另取一个槽。 */
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(tables != NULL && tables->pending_count == 0);
   CHECK(tables != NULL && tables->active_count == 1);
   CHECK(backend_calls("cmd:begin_query") == 1);
   sv_draw(pass, hList, cmdbuf);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(tables != NULL && tables->pending_count == 1);

   close_list(list_mem);
   CHECK(backend_calls("cmd:begin_query") == 2);
   call = backend_call_named("cmd:begin_query", 0);
   CHECK(call != NULL && call->index == 0);
   call = backend_call_named("cmd:begin_query", 1);
   CHECK(call != NULL && call->index == 1);
   CHECK(backend_calls("cmd:copy_query_results") == 1);
   call = backend_last_call("cmd:copy_query_results");
   /* 只复制第二次的那一段（第二个槽），第一次的段已丢弃。 */
   CHECK(call != NULL && call->first == 1 && call->count == 1);
   CHECK(backend_calls("cmd:update_buffer") == 1);
   call = backend_last_call("cmd:update_buffer");
   table = call != NULL ? (const uint32_t *)call->data : NULL;
   CHECK(table != NULL);
   if (table != NULL)
      CHECK(table[0] == 0 && table[1] == 0 && table[2] == 1 && table[3] == 0);

   end_recording(list_mem);
   destroy_heap(heap_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 拒绝：类型与堆不对应、重复开始、结束没有开始的、下标越过查询个数，各写一行
 * 原因、不录；关闭时还活动的查询按 EndQuery 收尾并写一行原因（用例 3）。 */
static void
case_occlusion_rejections(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   struct d3d12_cmd_query_tables *tables;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_occlusion_heap(heap_mem) == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   tables = query_tables_of(list_mem);
   sink_reset();

   /* 遮挡堆上的管线统计查询与时间戳查询：堆与类型不对应，写原因、不录。 */
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                    0);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                  0);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0);
   CHECK(backend_calls("cmd:begin_query") == 0);
   CHECK(backend_calls("cmd:end_query") == 0);
   CHECK(backend_calls("cmd:write_timestamp") == 0);
   CHECK(sink_contains("does not match query heap"));
   /* 3 是 D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS：不对应的原因行写出查询
    * 类型的原值；同一入口的同一原因只写第一次。 */
   CHECK(sink_contains("QueryType=3"));
   CHECK(tables != NULL && tables->active_count == 0);

   /* 重复开始：第二次写原因、不取槽；第一次的查询仍是活动的。 */
   sink_reset();
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(sink_contains("is already active"));
   CHECK(tables != NULL && tables->active_count == 1);
   CHECK(backend_calls("cmd:begin_query") == 0);

   /* 结束没有开始的下标：写原因、不录、不改表。 */
   sink_reset();
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 3);
   CHECK(sink_contains("has no active query"));
   CHECK(backend_calls("cmd:begin_query") == 0);
   CHECK(tables != NULL && tables->active_count == 1);

   /* 下标等于查询个数与更大：两个入口各写一行越界原因。 */
   sink_reset();
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 4);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 4);
   CHECK(sink_contains("StartIndex=4 is outside the query heap"));
   CHECK(sink_contains("(count=4)"));
   CHECK(sink_contains("EndIndex=4 is outside the query heap"));
   CHECK(tables != NULL && tables->active_count == 1);

   /* 关闭时下标 0 的查询还没有 EndQuery：按 EndQuery 收尾、写一行原因；它没有
    * 被任何一段覆盖过，记一项零项（不录开始与结束、不复制），再汇集。 */
   sink_reset();
   close_list(list_mem);
   CHECK(sink_contains("was not ended before close"));
   CHECK(backend_calls("cmd:begin_query") == 0);
   CHECK(backend_calls("cmd:end_query") == 0);
   CHECK(backend_calls("cmd:copy_query_results") == 0);
   CHECK(backend_calls("cmd:dispatch") == 1);
   CHECK(tables != NULL && tables->active_count == 0 &&
         tables->pending_count == 0);

   end_recording(list_mem);
   destroy_heap(heap_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 二值遮挡的段同样按精确计数开（遮挡组的段可能同时服务两类查询）；两个下标的
 * 结果各有自己的汇集表项；复位清空两张表，销毁之后访问器回空（用例 4）。 */
static void
case_occlusion_binary(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   struct d3d12_cmd_query_tables *tables;
   const struct d3d12_fake_backend_cmd_call *call;
   const uint32_t *table;
   struct d3d12_cmd_pass *pass;
   D3D12DDI_HCOMMANDLIST hList = list_handle(list_mem);
   void *cmdbuf;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_occlusion_heap(heap_mem) == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));

   begin_recording(list_mem);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   tables = query_tables_of(list_mem);

   /* 二值遮挡：通道里开始、一次绘制、结束；段按精确计数开，二值化留给解析的
    * query_binary。 */
   pass = d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(pass != NULL);
   CHECK(d3d12_cmd_pass_open_for_binding(pass, hList, &dev_mem, cmdbuf, NULL));
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION, 1);
   sv_draw(pass, hList, cmdbuf);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION, 1);
   call = backend_last_call("cmd:begin_query");
   CHECK(call != NULL && call->precise == true && call->reset == false);

   /* 下标 2 的查询通道里开始、没有绘制、不 EndQuery：关闭时收尾，记一项零项。 */
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 2);
   close_list(list_mem);

   /* 两个目的下标：下标 1 一段一次复制，下标 2 零项不复制；一张两项的表（下标 2
    * 的个数 0）、一次派发（两个线程）。 */
   CHECK(backend_calls("cmd:copy_query_results") == 1);
   CHECK(backend_calls("cmd:update_buffer") == 1);
   call = backend_last_call("cmd:update_buffer");
   CHECK(call != NULL && call->size == 32);
   table = call != NULL ? (const uint32_t *)call->data : NULL;
   CHECK(table != NULL);
   if (table != NULL) {
      CHECK(table[0] == 1 && table[1] == 0 && table[2] == 1 && table[3] == 0);
      CHECK(table[4] == 2 && table[5] == 1 && table[6] == 0 && table[7] == 0);
   }
   CHECK(backend_calls("cmd:dispatch") == 1);
   call = backend_last_call("cmd:dispatch");
   CHECK(call != NULL && call->group[0] == 1 && call->group[1] == 1);
   CHECK(tables != NULL && tables->active_count == 0 &&
         tables->pending_count == 0);

   /* 复位清空两张表（内存保留），销毁之后访问器回空。 */
   reset_list(list_mem);
   tables = query_tables_of(list_mem);
   CHECK(tables != NULL && tables->active_count == 0 &&
         tables->pending_count == 0);
   end_recording(list_mem);
   CHECK(query_tables_of(list_mem) == NULL);

   destroy_heap(heap_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* ---- 同时开着的多个遮挡查询（上游 test_virtual_queries 的调用序列） ---------- */

/* 序列里的三次绘制：前两次通过深度测试（640×480 全屏三角形，一次 307200 个
 * 样本），第三次不通过（0 个样本）。 */
#define VQ_DRAWS 3
static const uint64_t vq_draw_samples[VQ_DRAWS] = {307200u, 307200u, 0u};

/* 一次绘制按后端语义计进的那一段：池与首槽；valid 为假表示绘制时没有在计数的
 * 查询。 */
struct vq_counting {
   void *pool;
   uint32_t slot;
   bool valid;
};

/* 按 PanVK 的语义推出每次绘制计进哪一段：命令缓冲里只有一个遮挡计数目标，
 * 每次 cmd_begin_query 把它换成这一段（csf/panvk_vX_cmd_query.c 的
 * panvk_cmd_begin_occlusion_query），任何一次 cmd_end_query 都把计数关掉
 * （panvk_cmd_end_occlusion_query 把模式清成 DISABLED）。按假后端总表的次序走一遍，
 * counting[k] 写第 k 次绘制计进的段，*max_open 写任何时刻未配对的
 * cmd_begin_query 个数的最大值。回绘制次数。 */
static int
vq_model(struct vq_counting counting[VQ_DRAWS], int *max_open)
{
   struct vq_counting current;
   int i, n = d3d12_fake_backend_step_count();
   int begins = 0, draws = 0, open = 0;

   memset(&current, 0, sizeof(current));
   memset(counting, 0, VQ_DRAWS * sizeof(*counting));
   *max_open = 0;
   for (i = 0; i < n; i++) {
      const char *step = d3d12_fake_backend_step(i);

      if (step == NULL)
         continue;
      if (strcmp(step, "cmd:begin_query") == 0) {
         const struct d3d12_fake_backend_cmd_call *call =
            backend_call_named("cmd:begin_query", begins++);

         current.valid = call != NULL;
         current.pool = call != NULL ? call->query_pool : NULL;
         current.slot = call != NULL ? call->index : 0;
         open++;
         if (open > *max_open)
            *max_open = open;
      } else if (strcmp(step, "cmd:end_query") == 0) {
         current.valid = false;
         open--;
      } else if (strcmp(step, "draw:draw") == 0) {
         if (draws < VQ_DRAWS)
            counting[draws] = current;
         draws++;
      }
   }
   return draws;
}

/* 目的 (堆, 下标) 在待汇集表里的各段覆盖了哪几次绘制：位 k 表示第 k 次绘制计进了
 * 这个下标的某一段。 */
static uint32_t
vq_cover(const struct d3d12_cmd_query_tables *tables,
         const struct d3d12_query_heap *heap, uint32_t index,
         const struct vq_counting counting[VQ_DRAWS])
{
   uint32_t mask = 0;
   uint32_t i;
   int k;

   for (i = 0; i < tables->pending_count; i++) {
      const struct d3d12_cmd_query_pending *p = &tables->pending[i];

      if (p->heap != heap || p->index != index)
         continue;
      for (k = 0; k < VQ_DRAWS; k++) {
         if (counting[k].valid && counting[k].pool == p->pool &&
             counting[k].slot == p->slot)
            mask |= 1u << k;
      }
   }
   return mask;
}

/* 开发板实测输入：上游 test_virtual_queries（tests/d3d12_query.c）的
 * 调用序列。堆 0 是二值遮挡、堆 1 是遮挡，各四项；无颜色附件、带深度模板视图，
 * 绘制前按绑定开通道（d3d12_cmd_pass_open_for_binding，绘制一侧同样经它与
 * "通道已开"钩子），绘制本身经后端表的 cmd_draw 记进总表。换深度模板视图
 * （OMSetRenderTargets 只改绑定快照）之后的那次绘制先结束旧通道、再按新绑定开，
 * 用例照这个次序直接结束再开。
 *
 * 核对：任何时刻至多一个 cmd_begin_query 未配对；按后端语义推出的各目的下标
 * 覆盖的绘制为 0 号 {1,2}（第三次绘制之前已结束）、1 号无、2 号 {1}、3 号
 * {2,3}（两个堆相同），读数为 {1,0,1,1,614400,0,307200,307200}。 */
static void
case_virtual_queries_upstream(void)
{
   static const uint32_t want_cover[4] = {0x3u, 0x0u, 0x1u, 0x6u};
   static const uint64_t want_value[8] = {1, 0, 1, 1, 614400, 0, 307200, 307200};
   struct d3d12_query_heap *heap0 = as_heap(heap_mem);
   struct d3d12_query_heap *heap1 = as_heap(heap_mem2);
   struct d3d12_cmd_query_tables *tables;
   struct d3d12_cmd_pass *pass;
   struct vq_counting counting[VQ_DRAWS];
   D3D12DDI_HCOMMANDLIST hList = list_handle(list_mem);
   uint64_t value[8];
   uint32_t cover[8];
   void *cmdbuf;
   int max_open = 0;
   int draws;
   int q, k;
   bool match = true;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   memset(heap_mem2, 0, sizeof(heap_mem2));
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_occlusion_heap(heap_mem) == S_OK);
   CHECK(create_occlusion_heap(heap_mem2) == S_OK);

   begin_recording(list_mem);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   pass = d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(pass != NULL && pass->open == false);
   tables = query_tables_of(list_mem);
   CHECK(tables != NULL);

   /* 第 2 步：通道外先开始堆 0 的 0、1、2，再开始堆 1 的 0、1、2（上游的次序）。 */
   for (q = 0; q < 3; q++)
      call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION,
                       (UINT)q);
   for (q = 0; q < 3; q++)
      call_begin_query(list_mem, heap_mem2, D3D12DDI_QUERY_TYPE_OCCLUSION,
                       (UINT)q);
   /* 第 3 步：通道外结束两堆的 1。 */
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION, 1);
   call_end_query(list_mem, heap_mem2, D3D12DDI_QUERY_TYPE_OCCLUSION, 1);

   /* 第 4 步：绘制（通过），结束两堆的 2。 */
   CHECK(d3d12_cmd_pass_open_for_binding(pass, hList, &dev_mem, cmdbuf, NULL));
   CHECK(dev_mem.backend->cmd->cmd_draw(&dev_mem, cmdbuf, 3, 1, 0, 0) == S_OK);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION, 2);
   call_end_query(list_mem, heap_mem2, D3D12DDI_QUERY_TYPE_OCCLUSION, 2);

   /* 第 5 步：换深度模板视图（通道仍开着），开始两堆的 3；绘制（通过）时先
    * 结束旧通道、再按新绑定开。 */
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION, 3);
   call_begin_query(list_mem, heap_mem2, D3D12DDI_QUERY_TYPE_OCCLUSION, 3);
   CHECK(d3d12_cmd_pass_end(pass, hList, &dev_mem, cmdbuf));
   CHECK(d3d12_cmd_pass_open_for_binding(pass, hList, &dev_mem, cmdbuf, NULL));
   CHECK(dev_mem.backend->cmd->cmd_draw(&dev_mem, cmdbuf, 3, 1, 0, 0) == S_OK);

   /* 第 6 步：结束两堆的 0；绘制（不通过）；结束两堆的 3。 */
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION, 0);
   call_end_query(list_mem, heap_mem2, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(d3d12_cmd_pass_open_for_binding(pass, hList, &dev_mem, cmdbuf, NULL));
   CHECK(dev_mem.backend->cmd->cmd_draw(&dev_mem, cmdbuf, 3, 1, 0, 0) == S_OK);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION, 3);
   call_end_query(list_mem, heap_mem2, D3D12DDI_QUERY_TYPE_OCCLUSION, 3);
   CHECK(tables != NULL && tables->active_count == 0);

   /* 按后端语义推出各目的下标覆盖的绘制与读数（第 7 步解析前，待汇集表里是
    * 全部的段）。 */
   draws = vq_model(counting, &max_open);
   CHECK(draws == VQ_DRAWS);
   CHECK(max_open <= 1);
   /* 段由绘制前的钩子开：三次绘制各开一段（{0,2} 两堆、{0,3} 两堆、{3} 两堆），
    * 各在下一次集合变动时结束；两堆的 1 号全程在通道外，记零项。 */
   CHECK(backend_calls("cmd:begin_query") == 3);
   CHECK(backend_calls("cmd:end_query") == 3);
   for (q = 0; q < 8; q++) {
      const struct d3d12_query_heap *heap = q < 4 ? heap0 : heap1;

      cover[q] = tables != NULL ? vq_cover(tables, heap, (uint32_t)(q % 4),
                                           counting)
                                : 0u;
      value[q] = 0;
      for (k = 0; k < VQ_DRAWS; k++) {
         if (cover[q] & (1u << k))
            value[q] += vq_draw_samples[k];
      }
      /* 二值遮挡的解析经 query_binary 把非 0 归成 1。 */
      if (q < 4)
         value[q] = value[q] != 0 ? 1u : 0u;
      if (cover[q] != want_cover[q % 4] || value[q] != want_value[q])
         match = false;
   }
   CHECK(match);
   if (!match) {
      printf("virtual_queries model: max_open=%d cover=", max_open);
      for (q = 0; q < 8; q++)
         printf("%s0x%x", q == 0 ? "" : ",", (unsigned)cover[q]);
      printf(" values=");
      for (q = 0; q < 8; q++)
         printf("%s%llu", q == 0 ? "" : ",", (unsigned long long)value[q]);
      printf("\n");
   }

   close_list(list_mem);
   CHECK(tables != NULL && tables->pending_count == 0);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);

   end_recording(list_mem);
   destroy_heap(heap_mem2);
   destroy_heap(heap_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 流输出统计按流号分组：通道里同一流上同时开两个查询时共用一段（第二个开始先
 * 结束第一段，下一次绘制前开新段），另一流上的查询各开各的段、不打断前一组；
 * 前四次集合变动之后各一次绘制。任何时刻每个流至多一个
 * cmd_begin_query 未配对；待汇集表里下标 0 两段（槽 0、1）、下标 1 两段（槽 1、3）、
 * 下标 2 一段（槽 2）。 */
static void
case_so_statistics_shared_stream(void)
{
   struct d3d12_cmd_query_tables *tables;
   struct d3d12_cmd_pass *pass;
   D3D12DDI_HCOMMANDLIST hList = list_handle(list_mem);
   void *cmdbuf;
   int open[4] = {0, 0, 0, 0};
   int max_open = 0;
   int begins = 0, ends = 0;
   int i, n;
   uint32_t want_index[5] = {0, 0, 1, 1, 2};
   uint32_t want_slot[5] = {0, 1, 1, 3, 2};

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS, 4, 0) ==
         S_OK);

   begin_recording(list_mem);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   d3d12_fake_backend_reset();
   pass = d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(pass != NULL);
   CHECK(d3d12_cmd_pass_open_for_binding(pass, hList, &dev_mem, cmdbuf, NULL));
   tables = query_tables_of(list_mem);

   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1,
                    0);
   sv_draw(pass, hList, cmdbuf);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1,
                    1);
   sv_draw(pass, hList, cmdbuf);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM2,
                    2);
   sv_draw(pass, hList, cmdbuf);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1,
                  0);
   sv_draw(pass, hList, cmdbuf);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1,
                  1);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM2,
                  2);
   CHECK(backend_calls("cmd:begin_query") == 4);
   CHECK(backend_calls("cmd:end_query") == 4);

   /* 每个流至多一个未配对的开始。 */
   n = d3d12_fake_backend_step_count();
   for (i = 0; i < n; i++) {
      const char *step = d3d12_fake_backend_step(i);
      const struct d3d12_fake_backend_cmd_call *call;

      if (step == NULL)
         continue;
      if (strcmp(step, "cmd:begin_query") == 0) {
         call = backend_call_named("cmd:begin_query", begins++);
         if (call != NULL && call->stream < 4) {
            open[call->stream]++;
            if (open[call->stream] > max_open)
               max_open = open[call->stream];
         }
      } else if (strcmp(step, "cmd:end_query") == 0) {
         call = backend_call_named("cmd:end_query", ends++);
         if (call != NULL && call->stream < 4)
            open[call->stream]--;
      }
   }
   CHECK(max_open == 1);
   CHECK(open[1] == 0 && open[2] == 0);
   CHECK(backend_call_named("cmd:begin_query", 2) != NULL &&
         backend_call_named("cmd:begin_query", 2)->stream == 2);

   /* 待汇集表按段结束的次序：槽 0（下标 0）、槽 1（下标 0、1）、槽 3（下标 1）、
    * 槽 2（下标 2）；按 (下标, 槽) 核对，与次序无关。 */
   CHECK(tables != NULL && tables->pending_count == 5);
   if (tables != NULL && tables->pending_count == 5) {
      for (i = 0; i < 5; i++) {
         uint32_t j;
         bool found = false;

         for (j = 0; j < tables->pending_count; j++) {
            if (tables->pending[j].index == want_index[i] &&
                tables->pending[j].slot == want_slot[i])
               found = true;
         }
         CHECK(found);
      }
   }

   close_list(list_mem);
   end_recording(list_mem);
   destroy_heap(heap_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 管线统计的开始与结束：开始前打开着的通道先被结束（总表里 end_rendering 在
 * begin_query 之前），开始与结束各一条后端记录（precise 假、reset 真）；类型与
 * 堆不对应、下标越过查询个数各写一行原因、不录（用例 24）。 */
static void
case_pipeline_statistics_queries(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   struct d3d12_cmd_pass *pass;
   const struct d3d12_fake_backend_cmd_call *call;
   D3D12DDI_HCOMMANDLIST hList = list_handle(list_mem);
   void *cmdbuf;
   int open_at, end_at, begin_at;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS, 4,
                       0);
   CHECK(hr == S_OK);
   CHECK(d3d12_query_heap_is_created(heap));

   begin_recording(list_mem);
   /* 无附件的通道：统计查询的开始与结束都落在通道外，取用时会结束它。 */
   pass = d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(pass != NULL && pass->open == false);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   CHECK(d3d12_cmd_pass_open_for_binding(pass, hList, &dev_mem, cmdbuf, NULL));
   CHECK(pass->open == true);
   open_at = step_find(0, "draw:begin_rendering", 0);
   CHECK(open_at >= 0);

   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                    1);
   end_at = step_find(open_at, "draw:end_rendering", 0);
   begin_at = step_find(open_at, "cmd:begin_query", 0);
   CHECK(end_at >= 0 && begin_at >= 0 && end_at < begin_at);
   CHECK(pass->open == false);
   CHECK(backend_calls("cmd:begin_query") == 1);
   call = backend_last_call("cmd:begin_query");
   CHECK(call != NULL &&
         call->query_pool == d3d12_query_heap_backend_pool(heap));
   CHECK(call != NULL && call->index == 1);
   CHECK(call != NULL && call->precise == false && call->reset == true);
   /* 管线统计不是流输出统计：流号为 0。 */
   CHECK(call != NULL && call->stream == 0);

   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 1);
   CHECK(backend_calls("cmd:end_query") == 1);
   call = backend_last_call("cmd:end_query");
   CHECK(call != NULL &&
         call->query_pool == d3d12_query_heap_backend_pool(heap));
   CHECK(call != NULL && call->index == 1);
   CHECK(call != NULL && call->stream == 0);
   CHECK(step_find(0, "cmd:begin_query", 0) >= 0 &&
         step_find(0, "cmd:end_query", 0) >
            step_find(0, "cmd:begin_query", 0));

   /* 遮挡类型落到统计堆上：类型与堆不对应，写一行原因、不录。 */
   sink_reset();
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(backend_calls("cmd:begin_query") == 1);
   CHECK(sink_contains("does not match query heap"));

   /* 下标越过查询个数：两个入口各写一行原因、不录。 */
   sink_reset();
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                    4);
   CHECK(backend_calls("cmd:begin_query") == 1);
   CHECK(sink_contains("StartIndex=4 is outside the query heap"));
   CHECK(sink_contains("(count=4)"));

   sink_reset();
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                  4);
   CHECK(backend_calls("cmd:end_query") == 1);
   CHECK(sink_contains("EndIndex=4 is outside the query heap"));
   CHECK(sink_contains("(count=4)"));

   close_list(list_mem);
   end_recording(list_mem);
   destroy_heap(heap_mem);
}

/* 遮挡堆的解析：遮挡堆上解析时间戳被拒；同一张列表里结束查询后立即解析时，
 * 总表里汇集的派发在复制堆缓冲之前，复制源偏移 8、大小 16（用例 25）。 */
static void
case_resolve_occlusion(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   const struct d3d12_fake_backend_cmd_call *call;
   uint64_t buffer_base;
   void *buf;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_occlusion_heap(heap_mem) == S_OK);
   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   buf = backend_buffer(res_mem_dst);
   CHECK(buf != NULL);
   buffer_base =
      d3d12_resource_offset((const struct d3d12_resource *)res_mem_dst);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();

   /* 遮挡堆上解析时间戳：类型与堆不对应，写一行原因、不录。 */
   sink_reset();
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0, 1,
                      res_mem_dst, 0);
   CHECK(backend_calls("cmd:copy_query_results") == 0);
   CHECK(backend_calls("cmd:copy_buffer") == 0);
   CHECK(sink_contains("does not match query heap"));

   /* 下标 0 在通道外查一次后立即解析下标 1 起的两项：先汇集（下标 0 是零项，不
    * 复制；上传表、派发），再把堆缓冲的一段复制进目的缓冲。 */
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 1, 2,
                      res_mem_dst, 16);
   CHECK(backend_calls("cmd:copy_query_results") == 0);
   CHECK(backend_calls("cmd:update_buffer") == 1);
   CHECK(backend_calls("cmd:bind_compute_shader") == 1);
   CHECK(backend_calls("cmd:dispatch") == 1);
   CHECK(backend_calls("cmd:copy_buffer") == 1);
   CHECK(step_find(0, "cmd:dispatch", 0) >= 0);
   CHECK(step_find(0, "cmd:copy_buffer", 0) >
         step_find(0, "cmd:dispatch", 0));

   call = backend_last_call("cmd:copy_buffer");
   CHECK(call != NULL &&
         call->src_buffer == d3d12_query_heap_inline_buffer(heap));
   CHECK(call != NULL && call->src_offset == 8 && call->size == 16);
   CHECK(call != NULL && call->dst_buffer == buf);
   CHECK(call != NULL && call->dst_offset == buffer_base + 16);

   close_list(list_mem);
   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_heap(heap_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 二值遮挡的解析：一次派发（两个结果一组）；推常量由纯函数
 * d3d12_cmd_query_binary_push 算出，逐项核对 src（堆地址加 8 × 起始下标）、
 * dst（资源的 GPU 地址加目的偏移）与 count（含 Start=0、Start=1、32 位最大起始
 * 与两个偏移取值）；派发本身只核双字数（假后端不存推常量的内容）；前后各一次
 * 屏障（传输写 → 计算读、计算写 → 传输读写与计算读写）（用例 26）。 */
static void
case_resolve_binary(void)
{
   const struct d3d12_fake_backend_bind_call *push;
   const struct d3d12_fake_backend_cmd_call *call;
   struct d3d12_internal_query_binary_push expect;
   uint64_t heap_address;
   uint64_t dst_address;
   void *buf;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_occlusion_heap(heap_mem) == S_OK);
   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   buf = backend_buffer(res_mem_dst);
   CHECK(buf != NULL);
   heap_address = d3d12_query_heap_inline_address(as_heap(heap_mem));
   dst_address =
      d3d12_resource_address((const struct d3d12_resource *)res_mem_dst);
   CHECK(heap_address != 0 && dst_address != 0);

   /* 推常量的构造：逐项比对源地址、目的地址与个数，含边界。 */
   d3d12_cmd_query_binary_push(heap_address, dst_address, 0, 1, 2, &expect);
   CHECK(expect.src == heap_address + 8);
   CHECK(expect.dst == dst_address);
   CHECK(expect.count == 2);

   d3d12_cmd_query_binary_push(heap_address, dst_address, 65528, 0, 1, &expect);
   CHECK(expect.src == heap_address);
   CHECK(expect.dst == dst_address + 65528);
   CHECK(expect.count == 1);

   /* 起始下标取 32 位最大值：8 × Start 按 64 位算，不回绕。 */
   d3d12_cmd_query_binary_push(heap_address, dst_address, 0, 0xFFFFFFFFu, 1,
                               &expect);
   CHECK(expect.src == heap_address + (uint64_t)0xFFFFFFFFu * 8);
   CHECK(expect.dst == dst_address);
   CHECK(expect.count == 1);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();

   /* 下标 1 起两项：没有待汇集的段，汇集什么也不录。 */
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION,
                      1, 2, res_mem_dst, 0);
   CHECK(backend_calls("cmd:copy_query_results") == 0);
   CHECK(backend_calls("cmd:bind_compute_shader") == 1);
   CHECK(backend_calls("cmd:dispatch") == 1);
   call = backend_last_call("cmd:dispatch");
   CHECK(call != NULL && call->group[0] == 1 && call->group[1] == 1 &&
         call->group[2] == 1);
   push = bind_last_call("bind:cmd_push_root");
   CHECK(push != NULL && push->stages == D3D12_INTERNAL_STAGE_COMPUTE);
   CHECK(push != NULL && push->dwords == 6);

   /* 前后各一次屏障。 */
   CHECK(backend_calls("cmd:barrier") == 2);
   call = backend_call_named("cmd:barrier", 0);
   CHECK(call != NULL && call->src_stages == D3D12_CMD_STAGE_ALL_TRANSFER &&
         call->src_access == D3D12_CMD_ACCESS_TRANSFER_WRITE &&
         call->dst_stages == D3D12_CMD_STAGE_COMPUTE_SHADER &&
         call->dst_access == D3D12_CMD_ACCESS_SHADER_READ);
   call = backend_call_named("cmd:barrier", 1);
   CHECK(call != NULL && call->src_stages == D3D12_CMD_STAGE_COMPUTE_SHADER &&
         call->src_access == D3D12_CMD_ACCESS_SHADER_WRITE &&
         call->dst_stages == (D3D12_CMD_STAGE_ALL_TRANSFER |
                              D3D12_CMD_STAGE_COMPUTE_SHADER) &&
         call->dst_access == (D3D12_CMD_ACCESS_TRANSFER_READ |
                              D3D12_CMD_ACCESS_TRANSFER_WRITE |
                              D3D12_CMD_ACCESS_SHADER_READ |
                              D3D12_CMD_ACCESS_SHADER_WRITE));

   close_list(list_mem);
   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_heap(heap_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 流输出统计的开始、结束、汇集与解析：流输出统计堆上在通道内开始下标 1 的
 * STREAM1 查询（槽取自命令池的变换反馈那一组查询池，流号 1、精确位假、复位假），
 * 通道内结束；解析 Start=1、Count=2 时先把这一段汇集（复制步长 16、一张一项的表、
 * 一次派发）再把堆缓冲的 [16, 48) 复制进目的缓冲的偏移 16（源偏移 16、大小 32）。
 * 类型与堆不对应（遮挡堆上开始流输出类型、流输出堆上开始遮挡类型）各写一行原因、
 * 不录（用例 29）。 */
static void
case_so_statistics_queries(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   struct d3d12_cmd_query_tables *tables;
   struct d3d12_cmd_pass *pass;
   const struct d3d12_fake_backend_cmd_call *call;
   const uint32_t *table;
   D3D12DDI_HCOMMANDLIST hList = list_handle(list_mem);
   void *cmdbuf;
   uint64_t buffer_base;
   void *buf;
   int open_at, begin_at, end_at;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   memset(heap_mem2, 0, sizeof(heap_mem2));
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS, 4, 0) ==
         S_OK);
   CHECK(d3d12_query_heap_is_created(heap));
   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   buf = backend_buffer(res_mem_dst);
   CHECK(buf != NULL);
   buffer_base =
      d3d12_resource_offset((const struct d3d12_resource *)res_mem_dst);

   begin_recording(list_mem);
   tables = query_tables_of(list_mem);
   CHECK(tables != NULL && tables->active_count == 0 &&
         tables->pending_count == 0);

   /* 通道内开始：查询随通道开始，状态"已开始"，槽取自变换反馈那一组查询池。 */
   pass = d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(pass != NULL && pass->open == false);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   CHECK(d3d12_cmd_pass_open_for_binding(pass, hList, &dev_mem, cmdbuf, NULL));
   CHECK(pass->open == true);
   open_at = step_find(0, "draw:begin_rendering", 0);
   CHECK(open_at >= 0);

   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1,
                    1);
   /* 开始只改集合；随后一次绘制，绘制前的开通道请求开这一段。 */
   CHECK(backend_calls("cmd:begin_query") == 0);
   sv_draw(pass, hList, cmdbuf);
   begin_at = step_find(open_at, "cmd:begin_query", 0);
   CHECK(begin_at > open_at);
   CHECK(backend_calls("cmd:begin_query") == 1);
   call = backend_last_call("cmd:begin_query");
   /* 槽是该池的第一个槽（0），与查询下标无关；流输出统计的流号是查询类型减
    * STREAM0：STREAM1 → 1。 */
   CHECK(call != NULL && call->index == 0);
   CHECK(call != NULL && call->stream == 1);
   /* 分段查询的复位交给命令池，精确位只对 OCCLUSION 为真。 */
   CHECK(call != NULL && call->precise == false && call->reset == false);
   CHECK(call != NULL && call->query_pool != NULL);
   call = backend_last_call("cmd:query_pool_create");
   CHECK(call != NULL &&
         call->query_kind == D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM);
   CHECK(tables != NULL && tables->active_count == 1 &&
         tables->pending_count == 0);

   /* 通道内结束：流号仍为 1，这一段进待汇集表。 */
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1,
                  1);
   end_at = step_find(open_at, "cmd:end_query", 0);
   CHECK(end_at > begin_at);
   CHECK(backend_calls("cmd:end_query") == 1);
   call = backend_last_call("cmd:end_query");
   CHECK(call != NULL && call->index == 0 && call->stream == 1);
   CHECK(tables != NULL && tables->active_count == 0 &&
         tables->pending_count == 1);

   /* 解析 Start=1、Count=2：先汇集这一段（两项结果的步长 16，一张一项的表，
    * 一次派发），再从堆缓冲复制 [16, 48)。 */
   call_resolve_query(list_mem, heap_mem,
                      D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1, 1, 2,
                      res_mem_dst, 16);
   CHECK(backend_calls("cmd:copy_query_results") == 1);
   call = backend_last_call("cmd:copy_query_results");
   CHECK(call != NULL && call->first == 0 && call->count == 1);
   CHECK(call != NULL && call->stride == 16);
   CHECK(backend_calls("cmd:update_buffer") == 1);
   call = backend_last_call("cmd:update_buffer");
   CHECK(call != NULL && call->size == 16);
   table = call != NULL ? (const uint32_t *)call->data : NULL;
   CHECK(table != NULL);
   if (table != NULL)
      CHECK(table[0] == 1 && table[1] == 0 && table[2] == 1 && table[3] == 0);
   CHECK(backend_calls("cmd:bind_compute_shader") == 1);
   CHECK(backend_calls("cmd:dispatch") == 1);
   CHECK(backend_calls("cmd:copy_buffer") == 1);
   CHECK(step_find(0, "cmd:dispatch", 0) >= 0);
   CHECK(step_find(0, "cmd:copy_buffer", 0) >
         step_find(0, "cmd:dispatch", 0));
   call = backend_last_call("cmd:copy_buffer");
   CHECK(call != NULL &&
         call->src_buffer == d3d12_query_heap_inline_buffer(heap));
   CHECK(call != NULL && call->src_offset == 16 && call->size == 32);
   CHECK(call != NULL && call->dst_buffer == buf);
   CHECK(call != NULL && call->dst_offset == buffer_base + 16);

   /* 类型与堆不对应：遮挡堆上开始流输出类型、流输出堆上开始遮挡类型，各写一行
    * 原因、不录、不改表。取用时结束开着的通道，通道回到关。 */
   CHECK(create_heap_at(heap_mem2, D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION, 4, 0) ==
         S_OK);
   CHECK(pass->open == false);
   sink_reset();
   call_begin_query(list_mem, heap_mem2,
                    D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0, 0);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(backend_calls("cmd:begin_query") == 1);
   CHECK(sink_contains("does not match query heap"));
   /* 原因行写出查询类型的原值：4 是 SO_STATISTICS_STREAM0。 */
   CHECK(sink_contains("QueryType=4"));
   CHECK(tables != NULL && tables->active_count == 0);

   /* 关闭：待汇集表已由解析清空，不再复制。 */
   close_list(list_mem);
   CHECK(backend_calls("cmd:copy_query_results") == 1);

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_heap(heap_mem2);
   destroy_heap(heap_mem);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 两个堆在同一张列表里汇集：地址较小的堆按汇集表的排序在前，它放一个跨两个渲染
 * 通道的遮挡查询（下标 0 两段）；另一个堆放一段流输出统计查询（下标 1）。核对：
 * 两组的推常量（第一组的结果区起点是临时缓冲的起点，第二组等于第一组加
 * 2 × 1 × 8；项数各 1，字段数 1 与 2）、两次结果复制（步长 8 两段与步长 16
 * 一段，后者的目的偏移比前者大 16）、一张两项的表、两次派发，以及两次解析的
 * 源偏移与大小（遮挡 [0, 8)、流输出统计 [16, 32)）（用例 30）。 */
static void
case_gather_two_heaps(void)
{
   uint64_t *occ_mem =
      (uintptr_t)heap_mem <= (uintptr_t)heap_mem2 ? heap_mem : heap_mem2;
   uint64_t *so_mem = occ_mem == heap_mem ? heap_mem2 : heap_mem;
   const struct d3d12_fake_backend_cmd_call *copy0, *copy1, *update, *call;
   const uint32_t *table;
   struct d3d12_cmd_pass *pass;
   struct d3d12_device *dev;
   D3D12DDI_HCOMMANDLIST hList = list_handle(list_mem);
   void *cmdbuf;
   uint64_t buffer_base;
   void *buf;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   memset(heap_mem2, 0, sizeof(heap_mem2));
   d3d12_fake_backend_set_writable_mapping(1);
   CHECK(create_heap_at(occ_mem, D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION, 4, 0) ==
         S_OK);
   CHECK(create_heap_at(so_mem, D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS, 4, 0) ==
         S_OK);
   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   buf = backend_buffer(res_mem_dst);
   CHECK(buf != NULL);
   buffer_base =
      d3d12_resource_offset((const struct d3d12_resource *)res_mem_dst);

   begin_recording(list_mem);
   pass = d3d12_cmd_list_pass_rw((struct d3d12_cmd_list *)list_mem);
   CHECK(pass != NULL && pass->open == false);
   cmdbuf = acquired_cmdbuf();
   CHECK(cmdbuf != NULL);
   capture_start();

   /* 第一个通道里开始遮挡下标 0 的第一段；拷贝结束通道时这一段结束。 */
   CHECK(d3d12_cmd_pass_open_for_binding(pass, hList, &dev_mem, cmdbuf, NULL));
   CHECK(pass->open == true);
   call_begin_query(list_mem, occ_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   sv_draw(pass, hList, cmdbuf);
   CHECK(d3d12_cmd_list_recording_target(hList, "pfnCopyBufferRegion", &dev,
                                         &cmdbuf) == true);
   CHECK(pass->open == false);

   /* 再开通道：遮挡下标 0 另取一个槽成为第二段；同一条通道里开始流输出统计下标
    * 1，一次绘制开它的段，随后两者结束。 */
   CHECK(d3d12_cmd_pass_open_for_binding(pass, hList, &dev_mem, cmdbuf, NULL));
   CHECK(pass->open == true);
   call_begin_query(list_mem, so_mem, D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1,
                    1);
   sv_draw(pass, hList, cmdbuf);
   call_end_query(list_mem, occ_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   call_end_query(list_mem, so_mem, D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1, 1);

   /* 解析遮挡下标 0：先汇集两个堆（每组一次派发），再复制遮挡堆缓冲的一项。 */
   call_resolve_query(list_mem, occ_mem, D3D12DDI_QUERY_TYPE_OCCLUSION, 0, 1,
                      res_mem_dst, 0);
   /* 解析流输出统计下标 1：待汇集表已空，只复制自己的一项（源偏移 16、16 字节）。 */
   call_resolve_query(list_mem, so_mem,
                      D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1, 1, 1,
                      res_mem_dst, 16);
   capture_stop();

   /* 两组的结果复制：第一组（地址小的堆）两段合成一次、步长 8；第二组一段、
    * 步长 16。第二组的目的偏移比第一组大 16 字节（两段的 8 字节），即结果区
    * 紧接在上一组之后。 */
   CHECK(backend_calls("cmd:copy_query_results") == 2);
   copy0 = backend_call_named("cmd:copy_query_results", 0);
   copy1 = backend_call_named("cmd:copy_query_results", 1);
   CHECK(copy0 != NULL && copy0->first == 0 && copy0->count == 2);
   CHECK(copy0 != NULL && copy0->stride == 8);
   CHECK(copy1 != NULL && copy1->first == 0 && copy1->count == 1);
   CHECK(copy1 != NULL && copy1->stride == 16);
   CHECK(copy0 != NULL && copy1 != NULL && copy1->offset == copy0->offset + 16);

   /* 一张两项的表：第一组的目的下标 0、首个结果 0、个数 2；第二组的 1、0、1。 */
   CHECK(backend_calls("cmd:update_buffer") == 1);
   update = backend_last_call("cmd:update_buffer");
   CHECK(update != NULL && update->size == 32);
   table = update != NULL ? (const uint32_t *)update->data : NULL;
   CHECK(table != NULL);
   if (table != NULL)
      CHECK(table[0] == 0 && table[1] == 0 && table[2] == 2 && table[3] == 0 &&
            table[4] == 1 && table[5] == 0 && table[6] == 1 && table[7] == 0);

   /* 两次派发，推常量各 8 个双字：项数各 1，字段数 1 与 2；第二组的结果区起点
    * 等于第一组加 2 × 1 × 8（宿主单测不执行着色器，求和结果留给探针核对）。 */
   CHECK(backend_calls("cmd:bind_compute_shader") == 2);
   CHECK(backend_calls("cmd:dispatch") == 2);
   CHECK(capture_pushes == 2);
   CHECK(capture_push_words[0] == 8 && capture_push_words[1] == 8);
   CHECK(capture_push_dwords[0][6] == 1 && capture_push_dwords[0][7] == 1);
   CHECK(capture_push_dwords[1][6] == 1 && capture_push_dwords[1][7] == 2);
   CHECK(capture_push_u64(1, 0) == capture_push_u64(0, 0) + 16);

   /* 两次解析各复制自己堆的一段：遮挡 [0, 8)、流输出统计 [16, 32)。 */
   CHECK(backend_calls("cmd:copy_buffer") == 2);
   call = backend_call_named("cmd:copy_buffer", 0);
   CHECK(call != NULL &&
         call->src_buffer ==
            d3d12_query_heap_inline_buffer(as_heap(occ_mem)));
   CHECK(call != NULL && call->src_offset == 0 && call->size == 8);
   CHECK(call != NULL && call->dst_buffer == buf);
   CHECK(call != NULL && call->dst_offset == buffer_base);
   call = backend_call_named("cmd:copy_buffer", 1);
   CHECK(call != NULL &&
         call->src_buffer == d3d12_query_heap_inline_buffer(as_heap(so_mem)));
   CHECK(call != NULL && call->src_offset == 16 && call->size == 16);
   CHECK(call != NULL && call->dst_buffer == buf);
   CHECK(call != NULL && call->dst_offset == buffer_base + 16);

   /* 关闭：待汇集表已空，不再复制；加关闭的全屏障共三次屏障。 */
   close_list(list_mem);
   CHECK(backend_calls("cmd:copy_query_results") == 2);
   CHECK(backend_calls("cmd:barrier") == 3);

   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_heap(heap_mem);
   destroy_heap(heap_mem2);
   d3d12_fake_backend_set_writable_mapping(0);
}

/* 两类管线统计的解析：统计三个结果的步长 88、目的 264 字节；统计 1 先填 0
 * 大小 336、屏障（传输写 → 传输写）、按步长 112 从统计池复制、再按同一步长从网格
 * 图元池复制到目的偏移加 104；偏移 4、目的区间越过、起始加个数越过堆各写一行
 * 原因，个数 0 不录也不写原因（用例 27）。 */
static void
case_resolve_statistics(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   struct d3d12_query_heap *heap1 = as_heap(heap_mem2);
   const struct d3d12_fake_backend_cmd_call *call;
   void *buf;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   memset(heap_mem2, 0, sizeof(heap_mem2));
   CHECK(create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS,
                        4, 0) == S_OK);
   CHECK(create_heap_at(heap_mem2,
                        D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1, 4,
                        0) == S_OK);
   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   buf = backend_buffer(res_mem_dst);
   CHECK(buf != NULL);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();

   /* 管线统计：起始 0、3 个结果，步长 88，偏移取末端恰放得下 264 字节的位置。 */
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                      0, 3, res_mem_dst, 65536 - 264);
   CHECK(backend_calls("cmd:copy_query_results") == 1);
   call = backend_last_call("cmd:copy_query_results");
   CHECK(call != NULL &&
         call->query_pool == d3d12_query_heap_backend_pool(heap));
   CHECK(call != NULL && call->first == 0 && call->count == 3 &&
         call->stride == 88);
   CHECK(call != NULL && call->dst_buffer == buf && call->offset == 65536 - 264);

   /* 管线统计 1：先填 0（336 字节），屏障，再按步长 112 从统计池复制（13 位、
    * 每项 104 字节，放大与网格调用数落在 88 与 96），最后从网格图元池按同一步长、
    * 目的偏移加 104 复制（网格图元落在 104）。 */
   call_resolve_query(list_mem, heap_mem2,
                      D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS1, 0, 3,
                      res_mem_dst, 0);
   CHECK(backend_calls("cmd:fill_buffer") == 1);
   call = backend_last_call("cmd:fill_buffer");
   CHECK(call != NULL && call->dst_buffer == buf && call->value == 0);
   CHECK(call != NULL && call->size == 336 && call->offset == 0);
   CHECK(backend_calls("cmd:barrier") == 1);
   call = backend_last_call("cmd:barrier");
   CHECK(call != NULL && call->src_stages == D3D12_CMD_STAGE_ALL_TRANSFER &&
         call->src_access == D3D12_CMD_ACCESS_TRANSFER_WRITE &&
         call->dst_stages == D3D12_CMD_STAGE_ALL_TRANSFER &&
         call->dst_access == D3D12_CMD_ACCESS_TRANSFER_WRITE);
   CHECK(backend_calls("cmd:copy_query_results") == 3);
   /* 统计池的先录（假后端对两个池交回同一个对象，句柄相同；池的 kind 由建堆
    * 时的两条建池记录区分），偏移是目的偏移本身。 */
   call = backend_call_named("cmd:copy_query_results", 1);
   CHECK(call != NULL &&
         call->query_pool == d3d12_query_heap_backend_pool(heap1));
   CHECK(call != NULL && call->first == 0 && call->count == 3 &&
         call->stride == 112);
   CHECK(call != NULL && call->dst_buffer == buf && call->offset == 0);
   /* 网格图元池的后录，目的偏移加 104。 */
   call = backend_call_named("cmd:copy_query_results", 2);
   CHECK(call != NULL && call->query_pool == d3d12_query_heap_mesh_pool(heap1));
   CHECK(call != NULL && call->first == 0 && call->count == 3 &&
         call->stride == 112);
   CHECK(call != NULL && call->dst_buffer == buf &&
         call->offset == D3D12_QUERY_STAT_MSPRIMITIVES_OFFSET);

   /* 目的偏移 4：不是 8 的倍数，写一行原因、不录。 */
   sink_reset();
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                      0, 1, res_mem_dst, 4);
   CHECK(backend_calls("cmd:copy_query_results") == 3);
   CHECK(sink_contains("DestinationOffset=4 is not 8-byte aligned"));

   /* 目的区间越过缓冲：3 个结果 264 字节放不进末端的 8 字节。 */
   sink_reset();
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                      0, 3, res_mem_dst, 65528);
   CHECK(backend_calls("cmd:copy_query_results") == 3);
   CHECK(sink_contains("plus 264 bytes (3 results) exceeds the "
                       "resource size=65536"));

   /* 起始下标加个数越过堆（3 加 2 越过个数 4）：写一行原因、不录。 */
   sink_reset();
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                      3, 2, res_mem_dst, 0);
   CHECK(backend_calls("cmd:copy_query_results") == 3);
   CHECK(sink_contains("StartElement=3 plus ElementCount=2 exceeds the query "
                       "heap (count=4)"));

   /* 个数 0：什么也不录，也不写原因。 */
   sink_reset();
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                      0, 0, res_mem_dst, 0);
   CHECK(backend_calls("cmd:copy_query_results") == 3);
   CHECK(sink_count("is skipped") == 0);

   close_list(list_mem);
   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_heap(heap_mem2);
   destroy_heap(heap_mem);
}

/* 后端记录里从下标 at 起的一条是 name；不是时写出实际的名字。 */
static const struct d3d12_fake_backend_cmd_call *
cmd_call_is(int at, const char *name)
{
   const struct d3d12_fake_backend_cmd_call *call =
      d3d12_fake_backend_cmd_call(at);

   if (call == NULL || strcmp(call->name, name) != 0) {
      fprintf(stderr, "FAIL: backend call %d is \"%s\", want \"%s\"\n", at,
              call != NULL ? call->name : "(none)", name);
      fails++;
      return NULL;
   }
   return call;
}

/* 开发板实测的序列（上游 tests/d3d12_query.c 的
 * test_resolve_non_issued_query_data；照 vkd3d-proton 在首次提交时写时间戳时，开发板
 * 上下标 1、2 读到开机后约 2441 秒的时间戳）：四项时间戳堆，只对 0 与 3 号 EndQuery，解析 0～3 到目的偏移 0。
 *   - 建堆：内联缓冲 32 字节、映射后全 0（假后端先把新内存填成 0xCD），建一个
 *     4 项的时间戳查询池；时间戳两类不需要首次提交的初始化，管线统计两类需要。
 *   - 两次 EndQuery 各录三条：写时间戳（池、下标）→ 复制 1 项（池、下标、步长 8，
 *     目的是内联缓冲的 0 与 24）→ 屏障（传输写 → 传输读写）。
 *   - 解析录两条：缓冲拷贝（源内联缓冲偏移 0、32 字节，目的偏移 0）→ 屏障（传输读
 *     → 传输写）；不复制查询池。区间里有从没有结束过的下标 1，写一行原因。
 *   - 建堆失败的收尾：映射失败时不建查询池、缓冲与内部堆都拆掉；查询池建立失败时
 *     内联缓冲同样拆掉。 */
static void
case_timestamp_board_sequence(void)
{
   static const uint32_t ended[2] = { 0, 3 };
   static const D3D12DDI_QUERY_HEAP_TYPE types[4] = {
      D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP,
      D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP,
      D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS,
      D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1,
   };
   struct d3d12_device_live_counts before = live_counts();
   struct d3d12_device_live_counts after;
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   const struct d3d12_fake_backend_memory_call *mcall;
   const struct d3d12_fake_backend_cmd_call *call;
   const unsigned char *mapped;
   uint64_t buffer_base;
   uint32_t first = 0;
   void *pool;
   void *inline_buf;
   void *buf;
   int i, n;
   char want[192];

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_set_map_fill(0xCD);
   CHECK(create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 4, 0) ==
         S_OK);
   d3d12_fake_backend_set_map_fill(0);
   CHECK(d3d12_query_heap_is_created(heap));
   CHECK(backend_calls("cmd:query_pool_create") == 1);
   call = backend_last_call("cmd:query_pool_create");
   CHECK(call != NULL && call->query_kind == D3D12_QUERY_KIND_TIMESTAMP &&
         call->size == 4);
   pool = d3d12_query_heap_backend_pool(heap);
   CHECK(pool != NULL);
   CHECK(memory_calls("buffer:create") == 1);
   mcall = memory_last_call("buffer:create");
   CHECK(mcall != NULL && mcall->size == 32);
   inline_buf = d3d12_query_heap_inline_buffer(heap);
   CHECK(inline_buf != NULL && mcall != NULL && inline_buf == mcall->handle);
   CHECK(d3d12_query_heap_inline_address(heap) != 0);
   CHECK(memory_calls("memory:map") == 1);
   CHECK(memory_calls("memory:unmap") == 1);
   mcall = memory_last_call("memory:map");
   CHECK(mcall != NULL && mcall->handle != NULL);
   if (mcall != NULL && mcall->handle != NULL) {
      mapped = (const unsigned char *)mcall->handle;
      for (i = 0; i < 32; i++)
         CHECK(mapped[i] == 0);
   }
   CHECK(!d3d12_query_heap_needs_init(heap));
   CHECK(!d3d12_query_heap_claim_init(heap));

   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   buf = backend_buffer(res_mem_dst);
   CHECK(buf != NULL);
   buffer_base =
      d3d12_resource_offset((const struct d3d12_resource *)res_mem_dst);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   sink_reset();

   for (i = 0; i < 2; i++) {
      n = d3d12_fake_backend_cmd_call_count();
      call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP,
                     ended[i]);
      CHECK(d3d12_fake_backend_cmd_call_count() == n + 3);
      call = cmd_call_is(n, "cmd:write_timestamp");
      CHECK(call != NULL && call->query_pool == pool &&
            call->index == ended[i]);
      call = cmd_call_is(n + 1, "cmd:copy_query_results");
      CHECK(call != NULL && call->query_pool == pool &&
            call->first == ended[i] && call->count == 1 &&
            call->dst_buffer == inline_buf &&
            call->offset == (uint64_t)ended[i] * 8 && call->stride == 8);
      call = cmd_call_is(n + 2, "cmd:barrier");
      CHECK(call != NULL && call->src_stages == D3D12_CMD_STAGE_ALL_TRANSFER &&
            call->src_access == D3D12_CMD_ACCESS_TRANSFER_WRITE &&
            call->dst_stages == D3D12_CMD_STAGE_ALL_TRANSFER &&
            call->dst_access == (D3D12_CMD_ACCESS_TRANSFER_READ |
                                 D3D12_CMD_ACCESS_TRANSFER_WRITE));
   }
   /* 时间戳堆不记进列表（不需要首次提交的初始化）。 */
   CHECK(((const struct d3d12_queue_submittable *)list_mem)
            ->query_heap_count == 0);

   /* "已结束"位图：0 与 3 结束过，1 与 2 没有。 */
   CHECK(d3d12_query_heap_first_unended(heap, 0, 4, &first) && first == 1);
   CHECK(d3d12_query_heap_first_unended(heap, 2, 2, &first) && first == 2);
   CHECK(!d3d12_query_heap_first_unended(heap, 3, 1, &first));
   CHECK(!d3d12_query_heap_first_unended(heap, 0, 1, &first));
   CHECK(!d3d12_query_heap_first_unended(heap, 3, 2, &first));

   n = d3d12_fake_backend_cmd_call_count();
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0, 4,
                      res_mem_dst, 0);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   CHECK(backend_calls("cmd:copy_query_results") == 2);
   call = cmd_call_is(n, "cmd:copy_buffer");
   CHECK(call != NULL && call->src_buffer == inline_buf &&
         call->src_offset == 0 && call->size == 32 && call->dst_buffer == buf &&
         call->dst_offset == buffer_base);
   call = cmd_call_is(n + 1, "cmd:barrier");
   CHECK(call != NULL && call->src_stages == D3D12_CMD_STAGE_ALL_TRANSFER &&
         call->src_access == D3D12_CMD_ACCESS_TRANSFER_READ &&
         call->dst_stages == D3D12_CMD_STAGE_ALL_TRANSFER &&
         call->dst_access == D3D12_CMD_ACCESS_TRANSFER_WRITE);
   snprintf(want, sizeof(want),
            "query heap %p range [0, 4) includes index 1 that has never been "
            "ended in this process; it resolves to 0",
            (void *)heap);
   CHECK(sink_contains(want));
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);

   close_list(list_mem);
   end_recording(list_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   d3d12_fake_backend_reset();
   destroy_heap(heap_mem);
   CHECK(backend_calls("cmd:query_pool_destroy") == 1);
   CHECK(memory_calls("buffer:destroy") == 1);
   CHECK(memory_calls("memory:free") == 1);
   CHECK(d3d12_query_heap_inline_buffer(heap) == NULL);

   /* 四类有查询池的堆：时间戳两类不需要首次提交的初始化，管线统计两类需要。 */
   for (i = 0; i < 4; i++) {
      memset(heap_mem, 0, sizeof(heap_mem));
      CHECK(create_heap_at(heap_mem, types[i], 4, 0) == S_OK);
      CHECK(d3d12_query_heap_needs_init(heap) == (i >= 2));
      CHECK((d3d12_query_heap_inline_buffer(heap) != NULL) == (i < 2));
      destroy_heap(heap_mem);
   }

   /* 建堆失败的收尾：内联缓冲映射失败时不建查询池，缓冲与内部堆拆掉。 */
   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_fail_memory_map(E_OUTOFMEMORY);
   CHECK(create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, 4, 0) ==
         E_OUTOFMEMORY);
   d3d12_fake_backend_fail_memory_map(S_OK);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(backend_calls("cmd:query_pool_create") == 0);
   CHECK(memory_calls("buffer:create") == memory_calls("buffer:destroy"));
   CHECK(sink_contains("of the timestamp query heap"));

   /* 查询池建立失败：内联缓冲同样拆掉，建与拆成对。 */
   d3d12_fake_backend_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   d3d12_fake_backend_fail_query_pool_create(E_OUTOFMEMORY);
   CHECK(create_heap_at(heap_mem,
                        D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP, 4,
                        0) == E_OUTOFMEMORY);
   d3d12_fake_backend_fail_query_pool_create(S_OK);
   CHECK(!d3d12_query_heap_is_created(heap));
   CHECK(memory_calls("buffer:create") == 1);
   CHECK(memory_calls("buffer:destroy") == 1);
   CHECK(memory_calls("memory:free") == 1);
   CHECK(backend_calls("cmd:query_pool_destroy") == 1);

   after = live_counts();
   CHECK(after.allocations == before.allocations);
   CHECK(after.contexts == before.contexts);
}

/* 状态转换表：已建（没有命令缓冲）与已关闭的列表各写一行原因、跳过，后端
 * 不被调到。 */
static void
case_state_gates(void)
{
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_timestamp_heap(heap_mem);
   CHECK(hr == S_OK);
   hr = create_buffer(heap_mem_dst, res_mem_dst, 65536);
   CHECK(hr == S_OK);

   CHECK(create_pool() == S_OK);
   CHECK(create_recorder() == S_OK);
   set_recorder_target();
   CHECK(create_list(list_mem) == S_OK);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CREATED);

   /* 已建（没有命令缓冲）：三个入口各写一行原因（同一原因只写第一次）、
    * 后端不被调到。 */
   d3d12_fake_backend_reset();
   sink_reset();
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0);
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0, 1,
                      res_mem_dst, 0);
   CHECK(backend_calls("cmd:write_timestamp") == 0);
   CHECK(backend_calls("cmd:copy_buffer") == 0);
   CHECK(sink_contains("is created, the call is rejected"));

   /* 已关闭：日志窗口清掉之后再核，让"已关闭"的原因写得出。 */
   reset_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   close_list(list_mem);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_CLOSED);
   sink_reset();
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0);
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0, 1,
                      res_mem_dst, 0);
   CHECK(backend_calls("cmd:write_timestamp") == 0);
   CHECK(backend_calls("cmd:copy_buffer") == 0);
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
   destroy_heap(heap_mem);
}

/* 后端缺失：报 E_FAIL 一次并进入出错态；出错态的查询入口按"忽略"接受，不再
 * 报、不写日志行、后端不被调到。后端表直接换设备的字段（收尾换回，
 * d3d12_cmd_copy_test.c 同一写法）。 */
static void
case_query_backend_missing(void)
{
   const struct d3d12_device_backend *saved_backend = dev_mem.backend;
   int cb_at;
   HRESULT hr;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   hr = create_timestamp_heap(heap_mem);
   CHECK(hr == S_OK);
   hr = create_buffer(heap_mem_dst, res_mem_dst, 65536);
   CHECK(hr == S_OK);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   cb_at = d3d12_fake_rt_cmdlist_count(&rt);

   dev_mem.backend = NULL;

   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0);
   CHECK(backend_calls("cmd:write_timestamp") == 0);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(d3d12_fake_rt_cmdlist(&rt, cb_at)->hr == E_FAIL);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_ERROR);

   /* 出错态：三个入口都按"忽略"接受，不再报、不写行、后端不被调到。 */
   sink_reset();
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 1);
   call_resolve_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0, 1,
                      res_mem_dst, 0);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_TIMESTAMP, 0);
   CHECK(backend_calls("cmd:write_timestamp") == 0);
   CHECK(backend_calls("cmd:copy_buffer") == 0);
   CHECK(d3d12_fake_rt_cmdlist_count(&rt) == cb_at + 1);
   CHECK(sink_buf[0] == '\0');

   /* 换回假表：列表已在出错态，销毁是唯一的出路。 */
   dev_mem.backend = saved_backend;
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_heap(heap_mem);
   end_recording(list_mem);
}

/* 全部用例走完之后分配数回到基线。 */
/* ---- 提交时初始化查询堆（参考 vkd3d-proton 的序列） ------------------------- */

static uint64_t list_mem2[320];
static uint64_t queue_mem[64];
static uint64_t queue_mem2[64];

static HRESULT
create_queue_at(uint64_t *mem, void *hrt)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;

   memset(mem, 0, 64 * sizeof(uint64_t));
   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   memset(&hRTQueue, 0, sizeof(hRTQueue));
   hRTQueue.handle = hrt;
   return core_table.pfnCreateCommandQueue(make_device(), &args, hQueue,
                                           hRTQueue);
}

static void
destroy_queue_at(uint64_t *mem)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   core_table.pfnDestroyCommandQueue(make_device(), hQueue);
}

/* 把 count 张列表（私有内存依次给出）一次交给 queue。 */
static void
execute_on(uint64_t *queue_priv, uint64_t *const *lists, UINT count)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HCOMMANDLIST handles[2];
   UINT i;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_priv;
   memset(handles, 0, sizeof(handles));
   for (i = 0; i < count && i < 2; i++)
      handles[i].pDrvPrivate = lists[i];
   queue_table.pfnExecuteCommandLists(hQueue, count, handles);
}

/* 后端记录里的提交条数、最后一条提交与全部提交的初始化池个数之和。 */
static int
submit_calls(void)
{
   int i, count = 0;

   for (i = 0; i < d3d12_fake_backend_queue_call_count(); i++) {
      if (strcmp(d3d12_fake_backend_queue_call(i)->name, "queue:submit") == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_queue_call *
last_submit(void)
{
   int i;

   for (i = d3d12_fake_backend_queue_call_count() - 1; i >= 0; i--) {
      if (strcmp(d3d12_fake_backend_queue_call(i)->name, "queue:submit") == 0)
         return d3d12_fake_backend_queue_call(i);
   }
   return NULL;
}

static uint32_t
init_pools_submitted(void)
{
   uint32_t total = 0;
   int i;

   for (i = 0; i < d3d12_fake_backend_queue_call_count(); i++) {
      const struct d3d12_fake_backend_queue_call *call =
         d3d12_fake_backend_queue_call(i);

      if (strcmp(call->name, "queue:submit") == 0)
         total += call->init_count;
   }
   return total;
}

static const struct d3d12_queue_submittable *
as_submittable(uint64_t *mem)
{
   return (const struct d3d12_queue_submittable *)mem;
}

/* 参考的序列：建 8 项的管线统计堆、只查下标 0、ResolveQueryData 0～7、关闭、
 * 提交。第一次提交带一个要初始化的池（就是堆的后端池），排在本批的命令缓冲
 * 之前；第二次提交同一张列表不再初始化。初始化之后再录的列表不再记这个堆。
 * 时间戳堆不需要这一步（d3d12_query_heap_needs_init 回假，见
 * case_timestamp_board_sequence），本组用例都用管线统计堆。 */
static void
case_init_on_first_submit(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   const struct d3d12_fake_backend_queue_call *call;
   uint64_t *lists[1] = { list_mem };
   void *pool;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   CHECK(create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS,
                        8, 0) == S_OK);
   pool = d3d12_query_heap_backend_pool(heap);
   CHECK(d3d12_query_heap_needs_init(heap));
   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   CHECK(create_queue_at(queue_mem, (void *)0xC000) == S_OK);

   begin_recording(list_mem);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                    0);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 0);
   call_resolve_query(list_mem, heap_mem,
                      D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 0, 8, res_mem_dst,
                      0);
   close_list(list_mem);
   /* 三个入口用到同一个堆，列表只记一次。 */
   CHECK(as_submittable(list_mem)->query_heap_count == 1);
   CHECK(as_submittable(list_mem)->query_heaps != NULL &&
         as_submittable(list_mem)->query_heaps[0] == heap);

   d3d12_fake_backend_reset();
   execute_on(queue_mem, lists, 1);
   CHECK(submit_calls() == 1);
   call = last_submit();
   CHECK(call != NULL && call->init_count == 1);
   CHECK(call != NULL && call->init_pool_values_count == 1 &&
         call->init_pool_values[0] == pool);
   CHECK(call != NULL && call->count == 1);
   CHECK(!d3d12_query_heap_needs_init(heap));

   /* 同一张列表再交一次：堆已认领，不再初始化。 */
   execute_on(queue_mem, lists, 1);
   CHECK(submit_calls() == 2);
   call = last_submit();
   CHECK(call != NULL && call->init_count == 0);

   /* 复位之后再录：堆已初始化，EndQuery 不再记它。 */
   reset_list(list_mem);
   CHECK(as_submittable(list_mem)->query_heap_count == 0);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                    3);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 3);
   CHECK(as_submittable(list_mem)->query_heap_count == 0);
   close_list(list_mem);
   execute_on(queue_mem, lists, 1);
   call = last_submit();
   CHECK(call != NULL && call->init_count == 0);

   end_recording(list_mem);
   destroy_queue_at(queue_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_heap(heap_mem);
}

/* 管线统计 1 的两个池：开始与结束对统计池和网格图元池各录一次；解析先填 0、按
 * 步长 112 从统计池复制一次（13 位，每项 104 字节，放大与网格调用数落在偏移 88
 * 与 96），再从网格图元池按同一步长复制到目的偏移加 104（网格图元落在 104）；
 * 第一次提交带两个要初始化的池。假后端只记下后端调用的参数、不往目的缓冲写值，
 * 三项的落点因此按两次复制各自的池、首下标、步长与目的偏移核对。 */
static void
case_ps1_two_pools(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   const struct d3d12_fake_backend_cmd_call *call;
   const struct d3d12_fake_backend_queue_call *qcall;
   uint64_t *lists[1] = { list_mem };
   void *stats_pool, *mesh_pool;
   void *buf;
   int n;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   CHECK(create_heap_at(heap_mem,
                        D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1, 4, 0) ==
         S_OK);
   stats_pool = d3d12_query_heap_backend_pool(heap);
   mesh_pool = d3d12_query_heap_mesh_pool(heap);
   CHECK(stats_pool != NULL && mesh_pool != NULL);
   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   buf = backend_buffer(res_mem_dst);
   CHECK(buf != NULL);
   CHECK(create_queue_at(queue_mem, (void *)0xC500) == S_OK);

   begin_recording(list_mem);
   d3d12_fake_backend_reset();

   /* 开始：统计池一条、网格图元池一条，两个池都带 reset（先复位这个下标）。 */
   n = d3d12_fake_backend_cmd_call_count();
   call_begin_query(list_mem, heap_mem,
                    D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS1, 1);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   call = cmd_call_is(n, "cmd:begin_query");
   CHECK(call != NULL && call->query_pool == stats_pool && call->index == 1);
   CHECK(call != NULL && call->precise == false && call->reset == true &&
         call->stream == 0);
   call = cmd_call_is(n + 1, "cmd:begin_query");
   CHECK(call != NULL && call->query_pool == mesh_pool && call->index == 1);
   CHECK(call != NULL && call->precise == false && call->reset == true &&
         call->stream == 0);

   /* 结束：两个池各一条，不复位。 */
   n = d3d12_fake_backend_cmd_call_count();
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS1,
                  1);
   CHECK(d3d12_fake_backend_cmd_call_count() == n + 2);
   call = cmd_call_is(n, "cmd:end_query");
   CHECK(call != NULL && call->query_pool == stats_pool && call->index == 1 &&
         call->stream == 0);
   call = cmd_call_is(n + 1, "cmd:end_query");
   CHECK(call != NULL && call->query_pool == mesh_pool && call->index == 1 &&
         call->stream == 0);

   /* 解析：填 0、屏障、两次复制。 */
   call_resolve_query(list_mem, heap_mem,
                      D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS1, 0, 4,
                      res_mem_dst, 0);
   CHECK(backend_calls("cmd:fill_buffer") == 1);
   CHECK(backend_calls("cmd:barrier") == 1);
   CHECK(backend_calls("cmd:copy_query_results") == 2);
   call = backend_call_named("cmd:copy_query_results", 0);
   CHECK(call != NULL && call->query_pool == stats_pool);
   CHECK(call != NULL && call->first == 0 && call->count == 4 &&
         call->stride == 112);
   CHECK(call != NULL && call->dst_buffer == buf && call->offset == 0);
   call = backend_call_named("cmd:copy_query_results", 1);
   CHECK(call != NULL && call->query_pool == mesh_pool);
   CHECK(call != NULL && call->first == 0 && call->count == 4 &&
         call->stride == 112);
   CHECK(call != NULL && call->dst_buffer == buf &&
         call->offset == D3D12_QUERY_STAT_MSPRIMITIVES_OFFSET);

   close_list(list_mem);
   CHECK(as_submittable(list_mem)->query_heap_count == 1);
   d3d12_fake_backend_reset();
   execute_on(queue_mem, lists, 1);
   CHECK(submit_calls() == 1);
   qcall = last_submit();
   /* 一个堆带两个池：统计池在前、网格图元池在后（假后端对两个池交回同一个对象，
    * 因此两项相等；池数 2 与建堆时的两条建池记录一起证明两个池都进了名单）。 */
   CHECK(qcall != NULL && qcall->init_count == 2);
   CHECK(qcall != NULL && qcall->init_pool_values_count == 2 &&
         qcall->init_pool_values[0] == stats_pool &&
         qcall->init_pool_values[1] == mesh_pool);
   CHECK(!d3d12_query_heap_needs_init(heap));

   end_recording(list_mem);
   destroy_queue_at(queue_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_heap(heap_mem);
   CHECK(backend_calls("cmd:query_pool_destroy") == 2);
}

/* 从未写过的下标被复制：列表只 ResolveQueryData、从不结束查询（管线统计堆，
 * count 2）。解析同样记下堆，提交时整池初始化，复制读到的是初始化写下的空结果。
 * 另一张列表在同一批里引用同一个堆：只初始化一次。 */
static void
case_init_resolve_only_and_two_lists(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   const struct d3d12_fake_backend_queue_call *call;
   uint64_t *lists[2] = { list_mem, list_mem2 };

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   CHECK(create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS,
                        2, 1) == S_OK);
   CHECK(create_buffer(heap_mem_dst, res_mem_dst, 65536) == S_OK);
   CHECK(create_queue_at(queue_mem, (void *)0xC100) == S_OK);

   begin_recording(list_mem);
   call_resolve_query(list_mem, heap_mem,
                      D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 0, 2, res_mem_dst,
                      0);
   close_list(list_mem);
   CHECK(as_submittable(list_mem)->query_heap_count == 1);

   /* 第二张列表从同一个池取命令缓冲（第一张已关闭），查下标 1。 */
   CHECK(create_list(list_mem2) == S_OK);
   reset_list(list_mem2);
   call_begin_query(list_mem2, heap_mem,
                    D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 1);
   call_end_query(list_mem2, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                  1);
   close_list(list_mem2);
   CHECK(as_submittable(list_mem2)->query_heap_count == 1);

   d3d12_fake_backend_reset();
   execute_on(queue_mem, lists, 2);
   call = last_submit();
   CHECK(call != NULL && call->init_count == 1 && call->count == 2);
   CHECK(call != NULL && call->init_pool_values[0] ==
                            d3d12_query_heap_backend_pool(heap));

   destroy_list(list_mem2);
   end_recording(list_mem);
   destroy_queue_at(queue_mem);
   destroy_buffer(heap_mem_dst, res_mem_dst);
   destroy_heap(heap_mem);
}

/* 同一个堆在两条队列上并发提交：两个线程各在自己的队列上交引用这个堆的列表
 * 50 次，全部提交合计只初始化一个池。 */
struct init_thread_arg {
   uint64_t *queue_priv;
   uint64_t *list_priv;
};

static DWORD WINAPI
init_submit_thread(LPVOID param)
{
   const struct init_thread_arg *arg = param;
   uint64_t *lists[1];
   int i;

   lists[0] = arg->list_priv;
   for (i = 0; i < 50; i++)
      execute_on(arg->queue_priv, lists, 1);
   return 0;
}

static void
case_init_two_queues_concurrent(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   struct init_thread_arg a1 = { queue_mem, list_mem };
   struct init_thread_arg a2 = { queue_mem2, list_mem2 };
   HANDLE t1, t2;

   d3d12_fake_backend_reset();
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   CHECK(create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS,
                        64, 0) == S_OK);
   CHECK(create_queue_at(queue_mem, (void *)0xC200) == S_OK);
   CHECK(create_queue_at(queue_mem2, (void *)0xC300) == S_OK);

   begin_recording(list_mem);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                    0);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 0);
   close_list(list_mem);
   CHECK(create_list(list_mem2) == S_OK);
   reset_list(list_mem2);
   call_begin_query(list_mem2, heap_mem,
                    D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 63);
   call_end_query(list_mem2, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                  63);
   close_list(list_mem2);

   d3d12_fake_backend_reset();
   t1 = CreateThread(NULL, 0, init_submit_thread, &a1, 0, NULL);
   t2 = CreateThread(NULL, 0, init_submit_thread, &a2, 0, NULL);
   CHECK(t1 != NULL && t2 != NULL);
   if (t1 != NULL && t2 != NULL) {
      WaitForSingleObject(t1, INFINITE);
      WaitForSingleObject(t2, INFINITE);
   }
   if (t1 != NULL)
      CloseHandle(t1);
   if (t2 != NULL)
      CloseHandle(t2);

   CHECK(submit_calls() == 100);
   CHECK(init_pools_submitted() == 1);
   CHECK(!d3d12_query_heap_needs_init(heap));

   destroy_list(list_mem2);
   end_recording(list_mem);
   destroy_queue_at(queue_mem2);
   destroy_queue_at(queue_mem);
   destroy_heap(heap_mem);
}

/* 初始化与这一批一起失败：整批按提交失败处理，一批写一行，写出堆、下标数、
 * 返回码与是否撤回认领。后端回内存不足（pfnSetErrorCb 收到 E_OUTOFMEMORY）时这一批
 * 没有交到 GPU，认领撤回，注入恢复后的下一次提交初始化一次；其余失败（E_FAIL）不
 * 撤回，之后不再初始化。 */
static void
case_init_submit_failure(void)
{
   struct d3d12_query_heap *heap = as_heap(heap_mem);
   const struct d3d12_fake_backend_queue_call *call;
   uint64_t *lists[1] = { list_mem };
   char want[160];
   int i, errors = 0;

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   CHECK(create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS,
                        8, 0) == S_OK);
   CHECK(create_queue_at(queue_mem, (void *)0xC400) == S_OK);

   begin_recording(list_mem);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                    0);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 0);
   close_list(list_mem);

   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_backend_fail_queue_submit(E_OUTOFMEMORY);
   execute_on(queue_mem, lists, 1);
   d3d12_fake_backend_fail_queue_submit(S_OK);

   /* 内存不足：这一批没有交到 GPU，认领撤回，堆仍待初始化；之后的提交重新初始化
    * 一次（Vulkan 规定提交回内存不足时不影响所引用的对象）。 */
   call = last_submit();
   CHECK(call != NULL && call->init_count == 1);
   for (i = 0; i < d3d12_fake_rt_record_count(&rt); i++) {
      const struct d3d12_fake_rt_record *rec = d3d12_fake_rt_record(&rt, i);

      if (strcmp(rec->name, "pfnSetErrorCb") == 0) {
         errors++;
         CHECK(rec->hr == E_OUTOFMEMORY);
      }
   }
   CHECK(errors == 1);
   snprintf(want, sizeof(want),
            "1 query heap(s) were not initialized: %p (8); the batch failed",
            (void *)heap);
   CHECK(sink_contains(want));
   CHECK(sink_contains("returned HRESULT 0x8007000e, the claims are released"));
   CHECK(d3d12_query_heap_needs_init(heap));

   execute_on(queue_mem, lists, 1);
   call = last_submit();
   CHECK(call != NULL && call->init_count == 1);
   CHECK(!d3d12_query_heap_needs_init(heap));
   execute_on(queue_mem, lists, 1);
   call = last_submit();
   CHECK(call != NULL && call->init_count == 0);

   end_recording(list_mem);
   destroy_queue_at(queue_mem);
   destroy_heap(heap_mem);

   /* 其余失败（E_FAIL，运行时按设备移除处理）：认领不撤回，之后的提交不再初始化。 */
   sink_reset();
   memset(heap_mem, 0, sizeof(heap_mem));
   CHECK(create_heap_at(heap_mem, D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS,
                        8, 0) == S_OK);
   CHECK(create_queue_at(queue_mem, (void *)0xC400) == S_OK);
   begin_recording(list_mem);
   call_begin_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
                    0);
   call_end_query(list_mem, heap_mem, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 0);
   close_list(list_mem);
   d3d12_fake_backend_fail_queue_submit(E_FAIL);
   execute_on(queue_mem, lists, 1);
   d3d12_fake_backend_fail_queue_submit(S_OK);
   call = last_submit();
   CHECK(call != NULL && call->init_count == 1);
   CHECK(sink_contains("returned HRESULT 0x80004005, the heaps stay claimed"));
   CHECK(!d3d12_query_heap_needs_init(heap));
   /* 上面这次 E_FAIL 把设备标成已移除；下一批要仍然提交，先清移除状态（只隔状态，
    * 断言不变）。 */
   d3d12_device_clear_removed_for_test(&dev_mem);
   execute_on(queue_mem, lists, 1);
   call = last_submit();
   CHECK(call != NULL && call->init_count == 0);

   end_recording(list_mem);
   destroy_queue_at(queue_mem);
   destroy_heap(heap_mem);
}

static void
case_allocations_balanced(void)
{
   struct d3d12_device_live_counts live;

   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline.allocations);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   baseline = live_counts();
   setup_table();

   case_table_and_size();
   case_table_entries_commands();
   case_heap_create_destroy();
   case_two_heaps();
   case_so_statistics_heap();
   case_video_decode_stats_heap();
   case_video_decode_stats_accessors_other_heaps();
   case_new_heap_types();
   case_stats_pool_failure();
   case_occlusion_map_failure();
   case_type_undefined_rejections();
   case_count_and_node_mask();
   case_backend_failure();
   case_null_arguments();
   case_end_query();
   case_begin_query();
   case_resolve_query();
   case_occlusion_queries();
   case_multiview_occlusion();
   case_multiview_occlusion_opened_later();
   case_multiview_occlusion_draws();
   case_occlusion_duplicate();
   case_occlusion_rejections();
   case_occlusion_binary();
   case_virtual_queries_upstream();
   case_so_statistics_shared_stream();
   case_pipeline_statistics_queries();
   case_resolve_occlusion();
   case_resolve_binary();
   case_resolve_statistics();
   case_so_statistics_queries();
   case_gather_two_heaps();
   case_state_gates();
   case_query_backend_missing();
   case_timestamp_board_sequence();
   case_init_on_first_submit();
   case_ps1_two_pools();
   case_init_resolve_only_and_two_lists();
   case_init_two_queues_concurrent();
   case_init_submit_failure();
   case_allocations_balanced();

   {
      struct d3d12_device_live_counts live = live_counts();

      CHECK(live.allocations == baseline.allocations);
      CHECK(live.contexts == baseline.contexts);
      CHECK(live.sync_objects == baseline.sync_objects);
   }

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_query_heap_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
