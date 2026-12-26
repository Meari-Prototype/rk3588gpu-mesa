/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 保留（平铺）资源的单测（meson test，套件 d3d12 与 d3d12-tile，名称按被测
 * 模块的文档号；框架约定见模块文档 docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_memory 与 d3d12_ddi_area_textures 装进设备核心表
 * 之后调用，与运行时走的是同一条路：pfnCreateHeapAndResource 的保留资源分支
 * （堆描述、hHeap 与基资源都为空）、pfnDestroyHeapAndResource 的资源分支与
 * pfnGetMipPacking。设备用假后端与假运行时的核心层分配回调建出：PC 上没有本驱动
 * 的适配器，真的 kmod 设备与 PanVK 稀疏对象无法创建（模块文档
 * docs/d3d12/tiled/reserved/testing.md）。
 *
 * 用例与用例清单逐条对应：
 *   1. 判定与真实入参：开发板实测的保留缓冲与保留纹理各建拆一次；乱序的 mip 尾
 *      起点（尾比规则早、尾比规则晚）各一次。
 *   2. 描述：纹理的 Layout 换成行主序与标准交错各拒一次，未指定与 64 KB 平铺两
 *      种收下（运行时在建资源入口交的是未指定，开发板实测）；缓冲的行主序之外
 *      都拒绝；缓冲的 Height 不是 1 时拒绝并回 E_INVALIDARG；视频、受保护内容与
 *      加速结构标志拒绝；三维（含 64×64×32 的 R8G8B8A8_UNORM）按维度与三维标准
 *      块形状两条原因拒绝，开关取 "3" 时设备的层级仍是 1（开关只向下截断）且仍拒；
 *      96 位与视频
 *      格式拒绝。由后端回答决定的拒绝各一次：4 倍采样、稀疏格式查询回不支持与
 *      块形状不同、mip 尾起点大于级数、起点等于级数而尾大小非 0、起点小于级数而
 *      尾大小为 0、单份 mip 尾的数组；原因行写出字段与取值。
 *   3. 块号空间：缓冲 4 块；512×512 RGBA8 3 级的 21 块与 0 个打包级；1024×512
 *      5 级把打包级留成标准时 44 块、每切片 1 个打包块；开发板实测的 1024×1024
 *      11 级纹理按块号空间的划分回答 4 个标准级、7 个打包级、打包起始
 *      块 85、每切片 7 个打包块。
 *      开发板实测的 2048×2048 BC1_UNORM 12 级纹理（Format=71、Layout=2，取自开发板
 *      驱动日志里拒绝行的入参）配 PanVK 64 KiB 交错布局的真实 mip 尾（起点 3、偏移 0x2a0000、
 *      大小 0x90000），层级 1 与层级 2 各建一次：块形状 512×256，3 个标准级
 *      4x8@0、2x4@32、1x2@40，9 个打包级、9 块，总块数 51，打包块的资源偏移是
 *      块号 × 64 KiB。
 *   4. 零页：建立入口不调绑定，资源挂在设备的待做链表上；第一个进入
 *      pfnExecuteCommandLists 的队列在提交之前执行整份零页绑定（先图像区域、
 *      再不透明区间），之后假后端记录的每块目标都是零页的偏移 0。
 *   5. 待做绑定的队列次序：同步点是该队列当时的最后一个点（新队列为 0、提交过
 *      一次为 1），完成点之后的下一次提交点是完成点加一；绑定之后查到完成点还
 *      没到时，另一条队列提交之前先查（等）这个点；建立后不经任何队列就销毁时
 *      不绑定、不等待，建拆计数配平；执行绑定时注入失败按设备移除报告一次、
 *      原因行一行，内存不足只报 E_OUTOFMEMORY、资源留在链表上下一批重试。
 *      视频队列取初始化点（d3d12_reserved_take_init_points）：两条记录（队列 A
 *      点 7 未完成，队列 B 点 3 已完成）只交出（A，7）、B 的记录摘掉；同一版再取
 *      为空；A 改写点 9 后再取得（A，9）；回调失败时回它的返回码、序号不变，下次
 *      重新交出；链表上仍有待做绑定时写一行原因；参数为空回 E_INVALIDARG。
 *      输入取开发板实测的缓冲（Width=200000 Flags=0x90 Layout=1）与纹理 A
 *      （1024×1024 11 级 Flags=0x10 Layout=2）。
 *   5b. 拆队列：先拆执行过绑定的队列、再销毁资源时，拆队列先等记录的点、再清掉
 *      记录，销毁资源不再查已拆的队列；记录了最近一次初始化点的队列被拆后，另一
 *      条队列提交不访问它（假后端把已拆队列收到的点查询计为错误）。
 *   6. 销毁：绑过的资源先等最后一个完成点，再拆稀疏对象，再放零页，销毁里没有
 *      绑定调用（假后端按内存与稀疏两项共用的步骤表记下的次序）。
 *   7. 格式位与质量档：R8G8B8A8_UNORM 报 TILED、R32G32B32_FLOAT 不报；4 倍采样
 *      的平铺质量档按 sparseResidency4Samples；层级为 0 时都不报。
 *   7b. 设备的层级：没有适配器的设备按后端的稀疏报告判（层级 2 不满足），开关
 *      未设、"1"、"2"、"3" 为 1，"0" 与不认识的取值为 0，第一次读之后缓存；后端
 *      不报 sparseResidencyImage2D 或没有 sparse_features 一项时为 0，建保留缓冲
 *      写原因拒绝。层级 2 的数组条文直接写设备的层级缓存核对。
 *   8. 接入现有路径：保留缓冲的地址查询、分配信息、驻留与逐出/让出/收回、缓冲
 *      SRV 与 UAV、CopyBufferRegion、ResourceCopy（保留与提交缓冲各一段）、整视
 *      图缓冲清除与屏障；保留纹理的四种视图、两个纹理拷贝入口、整张 UAV 清除、
 *      解析的拒绝（稀疏 4 倍采样无法创建，不能作多重采样源）、分配信息与销毁时先
 *      拆视图。假后端记录的对象在这些用例里都是稀疏对象。
 *   9. 零页清零按本批写入记录判（层级 2）：不带三种可写标志的保留缓冲经
 *      CopyBufferRegion 写到 NULL 块，交出之后它的零页收到一次 64 KiB 填 0；只作
 *      拷贝源时不填；同一批两张列表都写它只填一次；CopyTextureRegion 写保留纹理、
 *      ResolveQueryData 写保留缓冲各填一次；带 UAV 标志而没有被录制写的照旧按标志
 *      填；层级 1 时录制不记、交出之后不填。
 *   10. 按地址写的两个入口（层级 2）：保留缓冲建成时登记进设备的地址查找表（命中
 *      时交出稀疏缓冲与资源本身），销毁时注销。WriteBufferImmediate 的目的在保留
 *      缓冲的偏移 0、0xFFFC 与跨 64 KiB 块界的 0x10000，三种模式各一遍：录到
 *      cmd:update_buffer 的是稀疏缓冲与这个偏移，列表的写记录含这份资源一次；越过
 *      资源末尾时按原有原因行跳过；层级 1 时照写、不记。SOSetTargets 的捕获窗口与
 *      填充大小都在保留缓冲里、只有窗口在、只有填充大小在、都在堆里四种，槽的绑定
 *      与写记录按期望；SizeInBytes 为 0 的视图（解绑）不记。
 *   11. 视频解码列表的 WriteBufferImmediate 写保留缓冲（层级 2）：伴随段里依次录
 *      cmd:update_buffer（稀疏缓冲与偏移）、屏障、零页的 64 KiB 填 0、屏障；同一次
 *      调用两项写同一份资源只填一次；写到堆里的提交缓冲不填；层级 1 时只录写入。
 *      三种 D3D12_WRITEBUFFERIMMEDIATE_MODE 各一遍。
 * 文档：D12-TILE-RSVD
 */

#include "d3d12_adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_so.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"
#include "d3d12_reserved.h"
#include "d3d12_resource.h"
#include "d3d12_resource_rules.h"
#include "d3d12_sparse_backend.h"
#include "d3d12_texture_view_rules.h"
#include "d3d12_tile_rules.h"
#include "d3d12_video_aux.h"
#include "d3d12_video_list.h"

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
sink_contains(const char *text)
{
   return strstr(sink_buf, text) != NULL;
}

/* 一段内存是否全为 0。 */
static int
memory_zero(const void *bytes, size_t size)
{
   const unsigned char *p = (const unsigned char *)bytes;

   for (size_t i = 0; i < size; i++) {
      if (p[i] != 0u)
         return 0;
   }
   return 1;
}

/* 假后端步骤表里从 start 起第一处 name 的下标；没有时回 -1。内存一节与稀疏一节
 * 的调用记在同一张步骤表，用途例核对跨两节的次序。 */
static int
step_index_from(const char *name, int start)
{
   for (int i = start; i < d3d12_fake_backend_step_count(); i++) {
      const char *step = d3d12_fake_backend_step(i);

      if (step != NULL && strcmp(step, name) == 0)
         return i;
   }
   return -1;
}

/* ---- 设备与表 -------------------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_tile;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_table;
static struct d3d12_ddi_tables tables;
static UINT baseline_allocations;

/* 运行时给的资源私有内存：对象的大小由 d3d12_resource_private_size 回答，这里给
 * 足 768 字节并核对够用（与 d3d12_resource_test 同一口径）。resource_mem 是既有
 * 用例的单个资源；接入路径的用例另用 res_a、res_b、res_ds 与 heap_buf、res_plain
 * 给两个保留资源、一个保留深度纹理与一个提交缓冲。 */
static uint64_t resource_mem[96];
static uint64_t res_a[96];
static uint64_t res_b[96];
static uint64_t res_ds[96];
static uint64_t heap_buf[96];
static uint64_t res_plain[96];

/* 两条直接队列的私有内存（Q 与 R）。 */
static uint64_t queue_q[64];
static uint64_t queue_r[64];

/* 池、录制器与命令列表的私有内存（与 d3d12_cmd_tcopy_test 同一套）。 */
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[320];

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
   struct d3d12_device_live_counts live;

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
   /* 假运行时给的适配器句柄不是驱动的适配器对象：格式支持入口会经它取视频
    * 事实并解引用，这里置空（与 d3d12_format_support_test 的静态设备同一取法）。
    * 架构取 v10，缓冲描述符的编码入口因此可用。 */
   dev_tile.adapter = NULL;
   dev_tile.arch_funcs = d3d12_arch_get(D3D12_ARCH_V10);
   d3d12_device_live_objects(&dev_tile, &live);
   baseline_allocations = live.allocations;
}

/* 换开关并清掉设备的层级缓存（d3d12_reserved_tiled_tier 在设备上第一次读时定下
 * 层级），下一次读按新开关重判。value 为空表示不设。 */
static void
set_tier(const char *value)
{
   SetEnvironmentVariableA("RK_D3D12_TILED_TIER", value);
   InterlockedExchange(&dev_tile.reserved_tier_cache, 0);
}

/* 直接写设备的层级缓存（层级加 1）：没有适配器的单测设备判不到层级 2，只核层级 2
 * 条文的用例用它。 */
static void
force_tier(D3D12DDI_TILED_RESOURCES_TIER tier)
{
   InterlockedExchange(&dev_tile.reserved_tier_cache, (LONG)tier + 1);
}

static void
destroy_device(void)
{
   D3D12DDI_HDEVICE hDevice = make_device();

   d3d12_device_destroy(hDevice);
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
   d3d12_ddi_area_queues(&table_list);
   d3d12_ddi_area_memory(&table_list);
   d3d12_ddi_area_textures(&table_list);
   d3d12_ddi_area_descriptors(&table_list);
   d3d12_ddi_area_command_lists(&table_list);
   d3d12_ddi_area_queries(&table_list);
   tables = table_list;
   CHECK(d3d12_resource_private_size() <= sizeof(resource_mem));
   CHECK(d3d12_queue_private_size() <= sizeof(queue_q));
}

/* 每个用例开头清掉假后端的调用记录与失败注入，再清资源私有内存。 */
static void
prepare(void)
{
   d3d12_fake_backend_reset();
   /* 零页的内嵌堆要映射一次并清成 0：打开可写映射，导入的内存对象才带一块
    * 可写的 64 KiB 内存（否则映射交回不可写的哨兵）。 */
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
   d3d12_fake_backend_fail_memory_import(S_OK);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   d3d12_fake_backend_set_queue_point_done_hr(S_OK);
   sink_reset();
   memset(resource_mem, 0, sizeof(resource_mem));
   memset(res_a, 0, sizeof(res_a));
   memset(res_b, 0, sizeof(res_b));
   memset(res_ds, 0, sizeof(res_ds));
   memset(heap_buf, 0, sizeof(heap_buf));
   memset(res_plain, 0, sizeof(res_plain));
}

/* ---- 描述与调用辅助 -------------------------------------------------------- */

/* 开发板实测的保留缓冲入参：ResourceType=1 Width=200000 Flags=0x90 Layout=1，
 * Height=1、DepthOrArraySize=1、MipLevels=1、Format=UNKNOWN、单采样。 */
static D3D12DDIARG_CREATERESOURCE_0109
board_reserved_buffer_desc(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = 200000u;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x90u;
   desc.CreateAtVirtualAddress = 0;
   return desc;
}

/* 开发板实测的保留纹理入参：ResourceType=3 Width=1024 Height=1024 MipLevels=11
 * Format=28（R8G8B8A8_UNORM）Layout=0（未指定，运行时在建资源入口交这个值）、
 * Flags=0x10、单采样。宽高与级数由用例给出。 */
static D3D12DDIARG_CREATERESOURCE_0109
board_reserved_texture_desc(uint64_t width, uint32_t height, uint16_t mips)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = mips;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x10u;
   desc.CreateAtVirtualAddress = 0;
   return desc;
}

static const D3D12DDI_CLEAR_VALUES board_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

/* 保留资源的建立：堆描述、hHeap、hRTHeap 与基资源都为空（开发板实测）。 */
static HRESULT
create_reserved_at(uint64_t *mem, const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = mem;

   return core_table.pfnCreateHeapAndResource(make_device(), NULL, hHeap,
                                             hRTHeap, desc, &board_clear_values,
                                             session, hResource);
}

static HRESULT
create_reserved(const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   return create_reserved_at(resource_mem, desc);
}

static void
destroy_reserved_at(uint64_t *mem)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

static void
destroy_reserved(void)
{
   destroy_reserved_at(resource_mem);
}

static const struct d3d12_resource *
reserved_resource(void)
{
   return (const struct d3d12_resource *)resource_mem;
}

/* ---- 队列辅助：零页绑定在第一个进入队列入口的队列上执行 ------------------ */

static HRESULT
queue_create_at(uint64_t *mem, void *hrt)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;

   memset(mem, 0, sizeof(queue_q));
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
queue_destroy_at(uint64_t *mem)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   core_table.pfnDestroyCommandQueue(make_device(), hQueue);
}

/* 一张关闭的直接命令列表，带一张假命令缓冲：提交入口只校验可提交对象。 */
static void *const exec_cmdbufs[1] = { (void *)(uintptr_t)0x7711u };
static struct d3d12_queue_submittable exec_list = {
   .magic = D3D12_QUEUE_SUBMITTABLE_MAGIC,
   .closed = true,
   .type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
   .queue_flags = D3D12DDI_COMMAND_QUEUE_FLAG_3D,
   .cmdbuf_count = 1,
   .cmdbufs = exec_cmdbufs,
};

static void
queue_execute_at(uint64_t *mem)
{
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HCOMMANDLIST list;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = mem;
   memset(&list, 0, sizeof(list));
   list.pDrvPrivate = &exec_list;
   queue_table.pfnExecuteCommandLists(hQueue, 1, &list);
}

static void *
queue_backend_at(uint64_t *mem)
{
   return d3d12_queue_backend_queue((const struct d3d12_queue *)mem);
}

/* 建一条新队列并交一批，让待做的零页绑定在它上面执行；用例结束时拆掉。 */
static void
flush_on_queue_q(void)
{
   CHECK(queue_create_at(queue_q, (void *)(uintptr_t)0x5151u) == S_OK);
   queue_execute_at(queue_q);
}

/* 从 start 起数稀疏绑定调用（缓冲与图像两种名字）的条数。 */
static int
sparse_bind_calls_from(int start)
{
   int count = 0;

   for (int i = start; i < d3d12_fake_backend_sparse_call_count(); i++) {
      const struct d3d12_fake_backend_sparse_call *c =
         d3d12_fake_backend_sparse_call(i);

      if (c != NULL && (strcmp(c->name, "sparse:buffer_bind") == 0 ||
                        strcmp(c->name, "sparse:image_bind") == 0))
         count++;
   }
   return count;
}

/* 后端最后一次提交交回的信号点；没有提交时回 0。 */
static uint64_t
last_submit_point(void)
{
   uint64_t point = 0;

   for (int i = 0; i < d3d12_fake_backend_queue_call_count(); i++) {
      const struct d3d12_fake_backend_queue_call *c =
         d3d12_fake_backend_queue_call(i);

      if (c != NULL && strcmp(c->name, "queue:submit") == 0)
         point = c->point;
   }
   return point;
}

/* 假后端交回的零页内存对象：所有块的绑定目标都是它、偏移 0。 */
static uint64_t
zero_page_handle(void)
{
   uint64_t offset;

   return (uint64_t)(uintptr_t)d3d12_reserved_zero_page(reserved_resource(),
                                                       &offset);
}

/* ---- 1. 按区填表 ----------------------------------------------------------- */

static void
case_table(void)
{
   setup_table();
   CHECK(core_table.pfnCreateHeapAndResource != NULL);
   CHECK(core_table.pfnDestroyHeapAndResource != NULL);
   CHECK(core_table.pfnGetMipPacking != NULL);
   CHECK(core_table.pfnCheckFormatSupport != NULL);
   CHECK(core_table.pfnCheckMultisampleQualityLevels != NULL);
}

/* ---- 2. 保留缓冲：开发板实测的入参 --------------------------------------- */

static void
case_buffer(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const struct d3d12_resource *resource;
   struct d3d12_device_live_counts live;
   uint64_t zero;
   uint32_t packed = 1u, tiles = 1u;

   prepare();
   CHECK(create_reserved(&desc) == S_OK);
   /* 建立入口不调绑定：资源挂在设备的待做链表上。 */
   CHECK(sparse_bind_calls_from(0) == 0);
   CHECK(dev_tile.reserved_init_head != NULL);
   CHECK(sink_contains("(bound at the next queue entry)"));

   resource = reserved_resource();
   CHECK(d3d12_resource_is_created(resource));
   CHECK(d3d12_reserved_is(resource));
   CHECK(d3d12_resource_desc(resource) != NULL);
   CHECK(d3d12_resource_size(resource) == 4u * 65536u);
   CHECK(d3d12_resource_address(resource) == 0x50000000ull);
   CHECK(d3d12_resource_heap(resource) == NULL);

   {
      const struct d3d12_tile_space *space = d3d12_reserved_space(resource);

      CHECK(space != NULL);
      CHECK(space->total_tiles == 4u);
      CHECK(space->num_packed_mips == 0u);
      CHECK(space->packed_tiles_per_slice == 0u);
   }

   /* pfnGetMipPacking：缓冲没有打包级。 */
   core_table.pfnGetMipPacking(make_device(), (D3D12DDI_HRESOURCE){ resource_mem },
                               &packed, &tiles);
   CHECK(packed == 0u && tiles == 0u);
   CHECK(sink_contains("NumPackedMips=0 NumTilesForPackedMips=0 (per slice)"));

   /* 新队列 Q 第一次提交：先在 Q 上以点 0 为同步点绑零页，再提交；提交点是
    * 完成点加一（4 块一批，假后端的完成点 = 0 + 4）。 */
   flush_on_queue_q();
   CHECK(dev_tile.reserved_init_head == NULL);
   CHECK(dev_tile.reserved_init_busy == 0);
   {
      int count = d3d12_fake_backend_sparse_call_count();
      const struct d3d12_fake_backend_sparse_call *bind = NULL;

      for (int i = 0; i < count; i++) {
         const struct d3d12_fake_backend_sparse_call *c =
            d3d12_fake_backend_sparse_call(i);

         if (c != NULL && strcmp(c->name, "sparse:buffer_bind") == 0)
            bind = c;
      }
      CHECK(sparse_bind_calls_from(0) == 1);
      CHECK(bind != NULL && bind->queue == queue_backend_at(queue_q));
      CHECK(bind != NULL && bind->after_value == 0u && bind->done == 4u);
      CHECK(bind != NULL && bind->opaque_count == 4u);
      CHECK(last_submit_point() == 5u);
      CHECK(d3d12_queue_last_point((const struct d3d12_queue *)queue_q) == 5u);
      CHECK(step_index_from("sparse:buffer_bind", 0) <
            step_index_from("queue:submit", 0));
   }
   CHECK(sink_contains("pfnExecuteCommandLists: queue"));
   CHECK(sink_contains("1 reserved resource(s) bound to their zero pages after "
                       "point 0, done at point 4"));

   /* 零页：假后端记下的 4 块都绑到零页的偏移 0。 */
   zero = zero_page_handle();
   CHECK(zero != 0u);
   for (uint32_t i = 0; i < 4u; i++) {
      struct d3d12_reserved_target target;

      CHECK(d3d12_reserved_target(resource, i, &target));
      CHECK(!target.is_image);
      CHECK(target.resource_offset == (uint64_t)i * 65536u);
      CHECK(target.size == 65536u);
   }
   {
      bool is_image = false;
      uint32_t tile_count = 0u;
      void *object = d3d12_fake_backend_sparse_object(0, &is_image, &tile_count);

      CHECK(object != NULL && !is_image && tile_count == 4u);
      for (uint32_t i = 0; i < 4u; i++) {
         uint64_t memory = 0u;
         uint64_t offset = 1u;

         CHECK(d3d12_fake_backend_sparse_tile(object, i, &memory, &offset));
         CHECK(memory == zero);
         CHECK(offset == 0u);
      }
   }

   d3d12_device_live_objects(&dev_tile, &live);
   CHECK(live.allocations == baseline_allocations + 2u);

   /* 销毁：先等零页绑定的完成点，再拆稀疏对象；销毁里没有绑定调用。 */
   {
      int binds = sparse_bind_calls_from(0);
      int calls = d3d12_fake_backend_queue_point_done_calls();

      destroy_reserved();
      CHECK(d3d12_fake_backend_queue_point_done_calls() == calls + 1);
      CHECK(sparse_bind_calls_from(0) == binds);
   }
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   d3d12_device_live_objects(&dev_tile, &live);
   CHECK(live.allocations == baseline_allocations);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   {
      int count = d3d12_fake_backend_sparse_call_count();
      const struct d3d12_fake_backend_sparse_call *last =
         d3d12_fake_backend_sparse_call(count - 1);

      CHECK(last != NULL && strcmp(last->name, "sparse:buffer_destroy") == 0);
   }
   queue_destroy_at(queue_q);
}

/* ---- 2b. 保留缓冲：块号空间拒绝时回 E_INVALIDARG，不留 S_OK ------------- */

static void
case_buffer_space_rejected(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();

   prepare();
   /* 缓冲描述本身能通过块形状核对，稀疏缓冲也建得出（假后端按 Width 建），
    * 拒绝出在块号空间的 Height 一条：返回码不能是建立缓冲的 S_OK。 */
   desc.Height = 2u;
   CHECK(create_reserved(&desc) == E_INVALIDARG);
   CHECK(sink_contains("Height=2 (buffer Height must be 1)"));
   CHECK(sink_contains("return E_INVALIDARG (0x80070057)"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
}

/* ---- 2c. 保留纹理：开发板实测的 1024×1024 11 级入参 ---------------------- */

/* 假后端的稀疏布局按 PanVK 对开发板实测的纹理 A 的真实回答设（64 KiB 交错布局）：
 * 块 128×128，mip 尾从第 4 级起、偏移 85 × 64 KiB、大小 7 × 64 KiB、每切片 7 个
 * 打包块；步长等于层距 92 × 64 KiB（0x5c0000）。1024×1024 mips=11 的标准级 4 级、
 * 打包级 7 级、打包起始块 85。 */
static void
set_board_texture_layout(void)
{
   struct d3d12_sparse_image_layout layout = {
      .granularity_width = 128,
      .granularity_height = 128,
      .granularity_depth = 1,
      .standard = true,
      .single_miptail = false,
      .mip_tail_first_lod = 4u,
      .mip_tail_offset = 85u * 65536u,
      .mip_tail_size = 7u * 65536u,
      .mip_tail_stride = 92u * 65536u,
      .packed_tiles_per_slice = 7u,
   };

   d3d12_fake_backend_set_sparse_layout(&layout);
}

static void
case_texture_board(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      board_reserved_texture_desc(1024u, 1024u, 11u);
   const struct d3d12_resource *resource;
   const struct d3d12_tile_space *space;
   struct d3d12_device_live_counts live;
   uint64_t zero;
   uint32_t packed = 0u, tiles = 0u;

   prepare();
   set_board_texture_layout();
   CHECK(create_reserved(&desc) == S_OK);

   resource = reserved_resource();
   CHECK(d3d12_resource_is_created(resource));
   CHECK(d3d12_reserved_is(resource));
   CHECK(d3d12_resource_desc(resource) != NULL);
   CHECK(d3d12_resource_size(resource) == 92u * 65536u);
   CHECK(d3d12_resource_address(resource) == 0x50000000ull);
   CHECK(d3d12_resource_heap(resource) == NULL);

   /* 交到后端稀疏图像建立入口的是运行时给的描述（宽高、级数与单采样）。 */
   {
      int count = d3d12_fake_backend_sparse_call_count();
      const struct d3d12_fake_backend_sparse_call *call = NULL;

      for (int i = 0; i < count; i++) {
         const struct d3d12_fake_backend_sparse_call *c =
            d3d12_fake_backend_sparse_call(i);

         if (c != NULL && strcmp(c->name, "sparse:image_create") == 0)
            call = c;
      }
      CHECK(call != NULL);
      CHECK(call != NULL && call->width == 1024u && call->height == 1024u);
      CHECK(call != NULL && call->mip_levels == 11u);
      CHECK(call != NULL && call->sample_count == 1u);
   }

   /* 块号空间：标准级 4、打包级 7、打包起始块 85、每切片 7 块。 */
   space = d3d12_reserved_space(resource);
   CHECK(space != NULL);
   CHECK(space->num_standard_mips == 4u);
   CHECK(space->num_packed_mips == 7u);
   CHECK(space->standard_tiles_per_slice == 85u);
   CHECK(space->packed_tiles_per_slice == 7u);
   CHECK(space->total_tiles == 92u);
   if (space != NULL) {
      CHECK(space->mips[0].width_in_tiles == 8u);
      CHECK(space->mips[0].height_in_tiles == 8u);
      CHECK(space->mips[0].start_tile_in_slice == 0u);
      CHECK(space->mips[3].width_in_tiles == 1u);
      CHECK(space->mips[3].start_tile_in_slice == 84u);
      CHECK(space->mips[4].is_packed);
   }

   /* pfnGetMipPacking：7 个打包级、每切片 7 个打包块。 */
   core_table.pfnGetMipPacking(make_device(), (D3D12DDI_HRESOURCE){ resource_mem },
                               &packed, &tiles);
   CHECK(packed == 7u && tiles == 7u);
   CHECK(sink_contains("NumPackedMips=7 NumTilesForPackedMips=7 (per slice)"));

   /* 第 0～3 级是图像区域；第 4 级起在 mip 尾里，按尾内的 64 KiB 偏移绑成不透明
    * 区间，块号从 85 起。 */
   for (uint32_t i = 0; i < 85u; i++) {
      struct d3d12_reserved_target target;

      CHECK(d3d12_reserved_target(resource, i, &target));
      CHECK(target.is_image);
      CHECK(target.mip_level < 4u);
   }
   for (uint32_t i = 85u; i < 92u; i++) {
      struct d3d12_reserved_target target;

      CHECK(d3d12_reserved_target(resource, i, &target));
      CHECK(!target.is_image);
      CHECK(target.resource_offset == (uint64_t)i * 65536u);
      CHECK(target.size == 65536u);
   }

   /* 零页：在 Q 的第一次提交里绑上。先 85 个图像区域、再 7 个不透明区间，第二批
    * 排在第一批的完成点之后；之后假后端记下的每个目标都是零页的偏移 0。 */
   CHECK(sparse_bind_calls_from(0) == 0);
   flush_on_queue_q();
   {
      int count = d3d12_fake_backend_sparse_call_count();
      const struct d3d12_fake_backend_sparse_call *first = NULL;
      const struct d3d12_fake_backend_sparse_call *second = NULL;

      for (int i = 0; i < count; i++) {
         const struct d3d12_fake_backend_sparse_call *c =
            d3d12_fake_backend_sparse_call(i);

         if (c == NULL || strcmp(c->name, "sparse:image_bind") != 0)
            continue;
         if (first == NULL)
            first = c;
         else
            second = c;
      }
      CHECK(first != NULL && first->image_bind_count == 85u &&
            first->opaque_count == 0u && first->after_value == 0u &&
            first->done == 85u);
      CHECK(second != NULL && second->image_bind_count == 0u &&
            second->opaque_count == 7u && second->after_value == 85u &&
            second->done == 92u);
      CHECK(first != NULL && first->queue == queue_backend_at(queue_q));
      CHECK(last_submit_point() == 93u);
   }
   zero = zero_page_handle();
   CHECK(zero != 0u);
   CHECK(d3d12_fake_backend_sparse_object_count() == 1);
   {
      void *object = d3d12_fake_backend_sparse_object(0, NULL, NULL);

      CHECK(object != NULL);
      for (uint32_t i = 85u; i < 92u; i++) {
         uint64_t memory = 0u;
         uint64_t offset = 1u;

         CHECK(d3d12_fake_backend_sparse_tile(object, i, &memory, &offset));
         CHECK(memory == zero && offset == 0u);
      }
      for (uint32_t y = 0; y < 8u; y++) {
         for (uint32_t x = 0; x < 8u; x++) {
            uint64_t memory = 0u;
            uint64_t offset = 1u;

            CHECK(d3d12_fake_backend_sparse_region(object, 0u, 0u, x, y, &memory,
                                                   &offset));
            CHECK(memory == zero && offset == 0u);
         }
      }
      {
         uint64_t memory = 0u;
         uint64_t offset = 1u;

         CHECK(d3d12_fake_backend_sparse_region(object, 3u, 0u, 0u, 0u, &memory,
                                                &offset));
         CHECK(memory == zero && offset == 0u);
      }
   }

   d3d12_device_live_objects(&dev_tile, &live);
   CHECK(live.allocations == baseline_allocations + 2u);

   destroy_reserved();
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   d3d12_device_live_objects(&dev_tile, &live);
   CHECK(live.allocations == baseline_allocations);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   queue_destroy_at(queue_q);
}

/* ---- 2d. 保留纹理：开发板实测的 BC1 2048×2048 12 级入参 ------------------ */

/* 假后端按 PanVK 对这张图像的真实回答设（64 KiB 交错布局，PanVK 一侧的
 * panvk_sparse_mip_tail_test 已逐项核对）：块 512×256、mip 尾从第 3 级起、偏移
 * 0x2a0000（42 块）、大小 0x90000（9 块）、层距 0x330000（51 块）。期望值按
 * 64 KiB 交错布局与 D3D12 的打包规则由脚本算出：层级 1 与层级 2 的打包起点都是 3
 * （第 3 级 256×256 宽不是 512 的整数倍，也小于 512），与尾起点相同。 */
static void
set_board_bc1_layout(void)
{
   struct d3d12_sparse_image_layout layout = {
      .granularity_width = 512,
      .granularity_height = 256,
      .granularity_depth = 1,
      .standard = true,
      .single_miptail = false,
      .mip_tail_first_lod = 3u,
      .mip_tail_offset = 0x2a0000u,
      .mip_tail_size = 0x90000u,
      .mip_tail_stride = 0x330000u,
      .packed_tiles_per_slice = 9u,
   };

   d3d12_fake_backend_set_sparse_layout(&layout);
   d3d12_fake_backend_set_sparse_format_props(true, 512u, 256u);
}

/* 开发板实测的入参（驱动日志的拒绝行）：Format=71（DXGI_FORMAT_BC1_UNORM）
 * SampleDesc.Count=1 Width=2048 Height=2048 MipLevels=12，Layout=2
 * （D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE）。tier 是设备的层级缓存，两个层级
 * 的期望相同。 */
static void
check_texture_board_bc1(D3D12DDI_TILED_RESOURCES_TIER tier)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      board_reserved_texture_desc(2048u, 2048u, 12u);
   const struct d3d12_resource *resource;
   const struct d3d12_tile_space *space;
   uint64_t zero;
   uint32_t packed = 0u, tiles = 0u;

   desc.Format = DXGI_FORMAT_BC1_UNORM;
   desc.Layout = D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;

   prepare();
   force_tier(tier);
   set_board_bc1_layout();
   CHECK(create_reserved(&desc) == S_OK);
   CHECK(!sink_contains("rejected"));

   resource = reserved_resource();
   CHECK(d3d12_reserved_is(resource));
   CHECK(d3d12_resource_size(resource) == 51u * 65536u);

   /* 块号空间：标准级 3 级（4x8@0、2x4@32、1x2@40）、打包级 9 级、每切片 9 块，
    * 总块数 51。 */
   space = d3d12_reserved_space(resource);
   CHECK(space != NULL);
   if (space != NULL) {
      CHECK(space->num_standard_mips == 3u);
      CHECK(space->num_packed_mips == 9u);
      CHECK(space->standard_tiles_per_slice == 42u);
      CHECK(space->packed_tiles_per_slice == 9u);
      CHECK(space->total_tiles == 51u);
      CHECK(space->mips[0].width_in_tiles == 4u &&
            space->mips[0].height_in_tiles == 8u &&
            space->mips[0].start_tile_in_slice == 0u);
      CHECK(space->mips[1].width_in_tiles == 2u &&
            space->mips[1].height_in_tiles == 4u &&
            space->mips[1].start_tile_in_slice == 32u);
      CHECK(space->mips[2].width_in_tiles == 1u &&
            space->mips[2].height_in_tiles == 2u &&
            space->mips[2].start_tile_in_slice == 40u);
      CHECK(space->mips[3].is_packed);
   }

   core_table.pfnGetMipPacking(make_device(), (D3D12DDI_HRESOURCE){ resource_mem },
                               &packed, &tiles);
   CHECK(packed == 9u && tiles == 9u);
   CHECK(sink_contains("NumPackedMips=9 NumTilesForPackedMips=9 (per slice)"));

   /* 第 0～2 级是图像区域，块宽高 512×256；第 2 级第二块的像素起点是 (0,256)。
    * 打包块 42～50 是尾内的不透明区间，资源偏移 0x2a0000 + k × 64 KiB，即块号
    * × 64 KiB。 */
   for (uint32_t i = 0; i < 42u; i++) {
      struct d3d12_reserved_target target;

      CHECK(d3d12_reserved_target(resource, i, &target));
      CHECK(target.is_image);
      CHECK(target.mip_level < 3u);
      CHECK(target.width == 512u && target.height == 256u);
   }
   {
      struct d3d12_reserved_target target;

      CHECK(d3d12_reserved_target(resource, 41u, &target));
      CHECK(target.mip_level == 2u && target.offset_x == 0u &&
            target.offset_y == 256u);
   }
   for (uint32_t i = 42u; i < 51u; i++) {
      struct d3d12_reserved_target target;

      CHECK(d3d12_reserved_target(resource, i, &target));
      CHECK(!target.is_image);
      CHECK(target.resource_offset == (uint64_t)i * 65536u);
      CHECK(target.size == 65536u);
   }

   /* 零页：先 42 个图像区域、再 9 个不透明区间，第二批排在第一批的完成点之后。 */
   flush_on_queue_q();
   {
      int count = d3d12_fake_backend_sparse_call_count();
      const struct d3d12_fake_backend_sparse_call *first = NULL;
      const struct d3d12_fake_backend_sparse_call *second = NULL;

      for (int i = 0; i < count; i++) {
         const struct d3d12_fake_backend_sparse_call *c =
            d3d12_fake_backend_sparse_call(i);

         if (c == NULL || strcmp(c->name, "sparse:image_bind") != 0)
            continue;
         if (first == NULL)
            first = c;
         else
            second = c;
      }
      CHECK(first != NULL && first->image_bind_count == 42u &&
            first->opaque_count == 0u && first->after_value == 0u &&
            first->done == 42u);
      CHECK(second != NULL && second->image_bind_count == 0u &&
            second->opaque_count == 9u && second->after_value == 42u &&
            second->done == 51u);
   }
   zero = zero_page_handle();
   CHECK(zero != 0u);
   {
      void *object = d3d12_fake_backend_sparse_object(0, NULL, NULL);
      uint64_t memory = 0u;
      uint64_t offset = 1u;

      CHECK(object != NULL);
      CHECK(d3d12_fake_backend_sparse_tile(object, 50u, &memory, &offset));
      CHECK(memory == zero && offset == 0u);
      memory = 0u;
      offset = 1u;
      CHECK(d3d12_fake_backend_sparse_region(object, 0u, 0u, 3u, 7u, &memory,
                                             &offset));
      CHECK(memory == zero && offset == 0u);
   }

   destroy_reserved();
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   queue_destroy_at(queue_q);
}

static void
case_texture_board_bc1(void)
{
   check_texture_board_bc1(D3D12DDI_TILED_RESOURCES_TIER_1);
   check_texture_board_bc1(D3D12DDI_TILED_RESOURCES_TIER_2);
   set_tier("1");
}

/* ---- 3. 保留纹理：mip 尾比规则早一级（512×512 RGBA8 3 级） --------------- */

static void
set_512x512_layout(void)
{
   struct d3d12_sparse_image_layout layout = {
      .granularity_width = 128,
      .granularity_height = 128,
      .granularity_depth = 1,
      .standard = true,
      .single_miptail = false,
      .mip_tail_first_lod = 2u,
      /* 规则算出的第 2 级起始块号是 20（16 + 4），偏移 20 × 64 KiB。 */
      .mip_tail_offset = 20u * 65536u,
      .mip_tail_size = 65536u,
      .mip_tail_stride = 65536u,
      .packed_tiles_per_slice = 1u,
   };

   d3d12_fake_backend_set_sparse_layout(&layout);
}

static void
case_texture_early_tail(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      board_reserved_texture_desc(512u, 512u, 3u);
   const struct d3d12_resource *resource;
   const struct d3d12_tile_space *space;
   uint64_t zero;
   uint32_t packed = 1u, tiles = 1u;
   void *object;

   prepare();
   set_512x512_layout();
   CHECK(create_reserved(&desc) == S_OK);

   resource = reserved_resource();
   CHECK(d3d12_reserved_is(resource));
   space = d3d12_reserved_space(resource);
   CHECK(space != NULL);
   CHECK(space->total_tiles == 21u);
   CHECK(space->num_standard_mips == 3u);
   CHECK(space->num_packed_mips == 0u);
   CHECK(space->packed_tiles_per_slice == 0u);
   CHECK(d3d12_resource_size(resource) == 21u * 65536u);
   CHECK(d3d12_resource_address(resource) == 0x50000000ull);

   core_table.pfnGetMipPacking(make_device(), (D3D12DDI_HRESOURCE){ resource_mem },
                               &packed, &tiles);
   CHECK(packed == 0u && tiles == 0u);

   /* 第 0、1 级是图像区域；第 2 级在规则里是标准级、数据在 mip 尾里，按尾内
    * 偏移绑成不透明区间。 */
   for (uint32_t i = 0; i < 20u; i++) {
      struct d3d12_reserved_target target;

      CHECK(d3d12_reserved_target(resource, i, &target));
      CHECK(target.is_image);
      CHECK(target.width <= 128u && target.height <= 128u);
      CHECK(target.mip_level < 2u);
   }
   {
      struct d3d12_reserved_target target;

      CHECK(d3d12_reserved_target(resource, 20u, &target));
      CHECK(!target.is_image);
      CHECK(target.resource_offset == 20u * 65536u);
      CHECK(target.size == 65536u);
   }

   flush_on_queue_q();
   zero = zero_page_handle();
   CHECK(zero != 0u);
   CHECK(d3d12_fake_backend_sparse_object_count() == 1);
   object = d3d12_fake_backend_sparse_object(0, NULL, NULL);
   CHECK(object != NULL);
   {
      uint64_t memory = 0u;
      uint64_t offset = 1u;

      CHECK(d3d12_fake_backend_sparse_tile(object, 20u, &memory, &offset));
      CHECK(memory == zero && offset == 0u);
   }
   for (uint32_t y = 0; y < 4u; y++) {
      for (uint32_t x = 0; x < 4u; x++) {
         uint64_t memory = 0u;
         uint64_t offset = 1u;

         CHECK(d3d12_fake_backend_sparse_region(object, 0u, 0u, x, y, &memory,
                                                &offset));
         CHECK(memory == zero && offset == 0u);
      }
   }
   {
      uint64_t memory = 0u;
      uint64_t offset = 1u;

      CHECK(d3d12_fake_backend_sparse_region(object, 1u, 0u, 1u, 1u, &memory,
                                             &offset));
      CHECK(memory == zero && offset == 0u);
   }

   destroy_reserved();
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   queue_destroy_at(queue_q);
}

/* ---- 4. 保留纹理：mip 尾比规则晚（1024×512 5 级） ------------------------ */

static void
case_texture_tail_later(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      board_reserved_texture_desc(1024u, 512u, 5u);
   const struct d3d12_resource *resource;
   const struct d3d12_tile_space *space;
   uint32_t packed = 0u, tiles = 0u;

   prepare();
   {
      /* 规则在第 3 级起打包（128×64 不是块的整数倍），假后端把第 3 级留成
       * 标准、尾从第 4 级起；尾比规则晚时仍接受，打包级数按 PanVK 的尾算。 */
      struct d3d12_sparse_image_layout layout = {
         .granularity_width = 128,
         .granularity_height = 128,
         .granularity_depth = 1,
         .standard = true,
         .single_miptail = false,
         .mip_tail_first_lod = 4u,
         .mip_tail_offset = 0x100000u,
         .mip_tail_size = 65536u,
         .mip_tail_stride = 65536u,
         .packed_tiles_per_slice = 1u,
      };

      d3d12_fake_backend_set_sparse_layout(&layout);
   }
   CHECK(create_reserved(&desc) == S_OK);

   resource = reserved_resource();
   space = d3d12_reserved_space(resource);
   CHECK(space != NULL);
   /* 标准级 0～3：32 + 8 + 2 + 1 块；第 4 级一个打包块。 */
   CHECK(space->total_tiles == 44u);
   CHECK(space->num_packed_mips == 1u);
   CHECK(space->packed_tiles_per_slice == 1u);

   core_table.pfnGetMipPacking(make_device(), (D3D12DDI_HRESOURCE){ resource_mem },
                               &packed, &tiles);
   CHECK(packed == 1u && tiles == 1u);

   {
      struct d3d12_reserved_target target;

      CHECK(d3d12_reserved_target(resource, 43u, &target));
      CHECK(!target.is_image);
      CHECK(target.resource_offset == 0x100000u);
      CHECK(target.size == 65536u);
   }

   destroy_reserved();
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* ---- 5. mip 尾与规则对不上：拒绝并写原因 ---------------------------------- */

static void
case_texture_mismatch(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      board_reserved_texture_desc(512u, 512u, 3u);

   prepare();
   set_512x512_layout();
   {
      struct d3d12_sparse_image_layout layout = {
         .granularity_width = 128,
         .granularity_height = 128,
         .granularity_depth = 1,
         .standard = true,
         .mip_tail_first_lod = 2u,
         .mip_tail_offset = 0u, /* 规则算出的第 2 级起始块偏移是 20 块。 */
         .mip_tail_size = 65536u,
         .mip_tail_stride = 65536u,
         .packed_tiles_per_slice = 1u,
      };

      d3d12_fake_backend_set_sparse_layout(&layout);
   }
   CHECK(create_reserved(&desc) == E_INVALIDARG);
   CHECK(sink_contains("the backend mip tail does not match the rule"));
   CHECK(sink_contains("tail first lod=2, tail offset=0x0, tail size=0x10000"));
   CHECK(sink_contains("rule first packed lod=3, rule offset=0x140000"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
}

/* 512×512 R8G8B8A8 3 级（规则按块 128×128 无打包级）的稀疏布局，尾的四项由用例
 * 给出，其余与 set_512x512_layout 相同。 */
static void
set_512x512_tail(unsigned first_lod, uint64_t tail_offset, uint64_t tail_size,
                 bool single_miptail)
{
   struct d3d12_sparse_image_layout layout = {
      .granularity_width = 128,
      .granularity_height = 128,
      .granularity_depth = 1,
      .standard = true,
      .single_miptail = single_miptail,
      .mip_tail_first_lod = first_lod,
      .mip_tail_offset = tail_offset,
      .mip_tail_size = tail_size,
      .mip_tail_stride = tail_size,
      .packed_tiles_per_slice = (uint32_t)(tail_size / 65536u),
   };

   d3d12_fake_backend_set_sparse_layout(&layout);
}

/* 保留纹理建立校验里由后端回答决定的拒绝：每条拒绝回 E_INVALIDARG、原因行写出
 * 对象、字段与取值，已建的稀疏对象拆掉、资源私有内存保持零值。
 * - 4 倍采样（MipLevels=1）：PanVK 不建稀疏多采样图像。
 * - 稀疏格式查询回不支持；块形状 64×64 与规则的 128×128 不同。
 * - mip 尾：起点 4 大于级数 3；起点等于级数却报尾大小 0x10000；起点 2 而尾大小
 *   为 0。
 * - 单份 mip 尾的二维数组（512×512 3 级没有打包级，数组大小 2 不被层级 1 的数组
 *   限制先拒绝）。
 * "reserved packed tiles"一条（有打包级而尾里没有打包字节）在假后端下构造不出：
 * 尾起点不早于规则时尾大小为 0 先被"尾起点小于级数而大小为 0"拒绝，尾起点早于
 * 规则时尾大小等于规则字节数先被"mip 尾与规则不符"拒绝，这一条是防御。 */
static void
case_texture_backend_rejects(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   prepare();
   desc = board_reserved_texture_desc(512u, 512u, 1u);
   desc.SampleDesc.Count = 4;
   set_512x512_layout();
   CHECK(create_reserved(&desc) == E_INVALIDARG);
   CHECK(sink_contains("reserved texture ") &&
         sink_contains(" rejected: Format=28 SampleDesc.Count=4 Width=512 "
                       "Height=512: sparse 2D images are single-sampled"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));

   sink_reset();
   desc = board_reserved_texture_desc(512u, 512u, 3u);
   d3d12_fake_backend_set_sparse_format_props(false, 0u, 0u);
   CHECK(create_reserved(&desc) == E_INVALIDARG);
   CHECK(sink_contains(" rejected: Format=28 SampleDesc.Count=1 Width=512 "
                       "Height=512 MipLevels=3: the backend does not accept "
                       "the format for sparse images, return E_INVALIDARG "
                       "(0x80070057)"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);

   sink_reset();
   d3d12_fake_backend_set_sparse_format_props(true, 64u, 64u);
   CHECK(create_reserved(&desc) == E_INVALIDARG);
   CHECK(sink_contains("MipLevels=3: the sparse block shape differs from the "
                       "standard block shape, return E_INVALIDARG"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   d3d12_fake_backend_set_sparse_format_props(true, 128u, 128u);

   sink_reset();
   set_512x512_tail(4u, 20u * 65536u, 65536u, false);
   CHECK(create_reserved(&desc) == E_INVALIDARG);
   CHECK(sink_contains(" rejected: MipLevels=3 Width=512 Height=512: the "
                       "backend mip tail starts at level 4, beyond the mip "
                       "chain (tail offset 0x140000 size 0x10000)"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));

   sink_reset();
   set_512x512_tail(3u, 21u * 65536u, 65536u, false);
   CHECK(create_reserved(&desc) == E_INVALIDARG);
   CHECK(sink_contains(" rejected: MipLevels=3 Width=512 Height=512: the "
                       "backend reports no mip tail level (first lod 3 = "
                       "MipLevels) but a tail size of 0x10000"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);

   sink_reset();
   set_512x512_tail(2u, 20u * 65536u, 0u, false);
   CHECK(create_reserved(&desc) == E_INVALIDARG);
   CHECK(sink_contains(" rejected: MipLevels=3 Width=512 Height=512: the "
                       "backend mip tail starts at level 2 but has size 0"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);

   sink_reset();
   desc.DepthOrArraySize = 2;
   set_512x512_tail(2u, 20u * 65536u, 65536u, true);
   CHECK(create_reserved(&desc) == E_INVALIDARG);
   CHECK(sink_contains(" rejected: DepthOrArraySize=2 MipLevels=3 Width=512 "
                       "Height=512: the backend shares one mip tail across "
                       "the array layers and this driver does not map that "
                       "layout"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
}

/* ---- 6. 描述：布局、标志与形状 -------------------------------------------- */

static void
case_layouts(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 texture =
      board_reserved_texture_desc(512u, 512u, 3u);
   D3D12DDIARG_CREATERESOURCE_0109 buffer = board_reserved_buffer_desc();

   prepare();
   set_512x512_layout();

   /* 二维纹理收未指定与 64 KB 平铺两种：运行时在建资源入口交未指定
    * （开发板实测），改换运行时时交 64 KB 平铺，两种都收下。 */
   texture.Layout = D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
   CHECK(create_reserved(&texture) == S_OK);
   destroy_reserved();

   texture.Layout = D3D12DDI_TL_UNDEFINED;
   sink_reset();
   CHECK(create_reserved(&texture) == S_OK);
   destroy_reserved();

   /* 行主序与标准交错各拒一次，原因串里带 Layout 的取值。 */
   texture.Layout = D3D12DDI_TL_ROW_MAJOR;
   CHECK(create_reserved(&texture) == E_INVALIDARG);
   CHECK(sink_contains("reserved texture"));
   CHECK(sink_contains("Layout=1"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);

   sink_reset();
   texture.Layout = D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE;
   CHECK(create_reserved(&texture) == E_INVALIDARG);
   CHECK(sink_contains("Layout=3"));

   /* 缓冲只收行主序：未指定与 64 KB 平铺都拒绝。 */
   sink_reset();
   buffer.Layout = D3D12DDI_TL_UNDEFINED;
   CHECK(create_reserved(&buffer) == E_INVALIDARG);
   CHECK(sink_contains("reserved buffer"));
   CHECK(sink_contains("Layout=0"));

   sink_reset();
   buffer.Layout = D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
   CHECK(create_reserved(&buffer) == E_INVALIDARG);

   /* 视频、受保护内容与加速结构标志拒绝。 */
   sink_reset();
   buffer = board_reserved_buffer_desc();
   buffer.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)
      ((unsigned)buffer.Flags |
       (unsigned)D3D12DDI_RESOURCE_FLAG_0020_CONTENT_PROTECTION);
   CHECK(create_reserved(&buffer) == E_INVALIDARG);
   CHECK(sink_contains("Flags=0xd0"));

   sink_reset();
   buffer = board_reserved_buffer_desc();
   buffer.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)
      ((unsigned)buffer.Flags |
       (unsigned)D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY);
   CHECK(create_reserved(&buffer) == E_INVALIDARG);

   /* 三维纹理、96 位格式与视频格式拒绝。三维的原因在维度限制之后写出三维标准
    * 块形状一句：64 KiB 交错布局的三维块是 W×H×1，与 D3D12 的三维标准块形状不同。 */
   sink_reset();
   texture = board_reserved_texture_desc(512u, 512u, 3u);
   texture.ResourceType = D3D12DDI_RT_TEXTURE3D;
   texture.DepthOrArraySize = 2;
   CHECK(create_reserved(&texture) == E_INVALIDARG);
   CHECK(sink_contains("ResourceType=4"));
   CHECK(sink_contains("only buffers and 2D textures can be reserved resources"));
   CHECK(sink_contains(
            "volume tiled resources need the standard 3D tile shapes; "
            "the 64 KiB interleaved layout of sparse resident images has WxHx1 "
            "3D tiles, which differ from the D3D12 standard 3D tile shapes"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);

   /* 64×64×32 的 R8G8B8A8_UNORM 三维保留资源：同一拒绝，写出宽度、布局与两条
    * 原因。开关取 "3" 时这一路的判定为层级 2（与 1006 的回答同一口径），仍走到
    * 这条拒绝；用例结束后切回 main 设的层级 1。 */
   sink_reset();
   texture = board_reserved_texture_desc(64u, 64u, 7u);
   texture.ResourceType = D3D12DDI_RT_TEXTURE3D;
   texture.DepthOrArraySize = 32;
   CHECK(create_reserved(&texture) == E_INVALIDARG);
   CHECK(sink_contains("ResourceType=4"));
   CHECK(sink_contains("Width=64 Layout=0"));
   CHECK(sink_contains("only buffers and 2D textures can be reserved resources"));
   CHECK(sink_contains(
            "volume tiled resources need the standard 3D tile shapes; "
            "the 64 KiB interleaved layout of sparse resident images has WxHx1 "
            "3D tiles, which differ from the D3D12 standard 3D tile shapes"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);

   /* 开关取 "3" 不截断，也不抬高：这台设备没有适配器，层级 2 不满足，判定仍是 1；
    * 三维纹理照样拒。 */
   set_tier("3");
   CHECK(d3d12_reserved_tiled_tier(&dev_tile) == D3D12DDI_TILED_RESOURCES_TIER_1);
   sink_reset();
   CHECK(create_reserved(&texture) == E_INVALIDARG);
   CHECK(sink_contains("volume tiled resources"));

   /* 二维保留资源不受三维拒绝的影响：同一格式的 512×512 二维纹理在开关 "3"
    * 与层级 2 下都仍然建成，不写三维的原因。 */
   texture = board_reserved_texture_desc(512u, 512u, 3u);
   sink_reset();
   CHECK(create_reserved(&texture) == S_OK);
   CHECK(!sink_contains("volume tiled resources"));
   CHECK(!sink_contains("rejected"));
   destroy_reserved();
   force_tier(D3D12DDI_TILED_RESOURCES_TIER_2);
   sink_reset();
   CHECK(create_reserved(&texture) == S_OK);
   CHECK(!sink_contains("volume tiled resources"));
   CHECK(!sink_contains("rejected"));
   destroy_reserved();
   set_tier("1");

   sink_reset();
   texture = board_reserved_texture_desc(512u, 512u, 3u);
   texture.Format = DXGI_FORMAT_R32G32B32_FLOAT;
   CHECK(create_reserved(&texture) == E_INVALIDARG);
   CHECK(sink_contains("96-bit formats are not supported"));

   sink_reset();
   texture = board_reserved_texture_desc(512u, 512u, 3u);
   texture.Format = DXGI_FORMAT_NV12;
   CHECK(create_reserved(&texture) == E_INVALIDARG);
   CHECK(sink_contains("video formats are not supported"));
}

/* ---- 7. 建立后不经任何队列就销毁：不绑定、不等待 ------------------------ */

static void
case_destroy_pending(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   struct d3d12_device_live_counts live;
   int mark;

   prepare();
   CHECK(create_reserved(&desc) == S_OK);
   CHECK(dev_tile.reserved_init_busy == 1);
   mark = d3d12_fake_backend_step_count();
   destroy_reserved();
   CHECK(sparse_bind_calls_from(0) == 0);
   CHECK(d3d12_fake_backend_queue_point_done_calls() == 0);
   CHECK(step_index_from("sparse:buffer_destroy", mark) >= 0);
   CHECK(step_index_from("sparse:buffer_destroy", mark) <
         step_index_from("memory:free", mark));
   CHECK(dev_tile.reserved_init_head == NULL);
   CHECK(dev_tile.reserved_init_busy == 0);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   d3d12_device_live_objects(&dev_tile, &live);
   CHECK(live.allocations == baseline_allocations);
   CHECK(memory_zero(resource_mem, sizeof(resource_mem)));
   CHECK(sink_contains("its zero-page binding was still pending"));

   /* 此后的队列提交没有待做的绑定：不调稀疏一节、不查点。 */
   flush_on_queue_q();
   CHECK(sparse_bind_calls_from(0) == 0);
   CHECK(d3d12_fake_backend_queue_point_done_calls() == 0);
   queue_destroy_at(queue_q);
}

/* ---- 8. 待做绑定的队列次序：Q 执行、R 进入时 Q 的点已完成 ---------------- */

/* 开发板实测的纹理 A 入参：ResourceType=3 Width=1024 Height=1024 MipLevels=11
 * Format=28（R8G8B8A8_UNORM）Flags=0x10、单采样，建立入口上 Layout=2
 * （64KB_TILE_UNDEFINED_SWIZZLE）。 */
static D3D12DDIARG_CREATERESOURCE_0109
board_texture_a_tiled_desc(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      board_reserved_texture_desc(1024u, 1024u, 11u);

   desc.Layout = D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
   return desc;
}

static void
case_pending_order(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 buffer = board_reserved_buffer_desc();
   D3D12DDIARG_CREATERESOURCE_0109 texture = board_texture_a_tiled_desc();
   void *backend_q;
   void *seen_queue = NULL;
   uint64_t seen_point = 0;
   uint64_t q_done;
   int mark, r_wait, r_submit;

   prepare();
   set_board_texture_layout();
   d3d12_fake_backend_set_distinct_queues(true);
   CHECK(queue_create_at(queue_q, (void *)(uintptr_t)0x5151u) == S_OK);
   CHECK(queue_create_at(queue_r, (void *)(uintptr_t)0x5252u) == S_OK);
   backend_q = queue_backend_at(queue_q);
   CHECK(backend_q != NULL && backend_q != queue_backend_at(queue_r));

   /* Q 先提交一次（没有待做的绑定，点 1），再建两份资源。 */
   queue_execute_at(queue_q);
   CHECK(last_submit_point() == 1u);
   CHECK(create_reserved_at(res_a, &buffer) == S_OK);
   CHECK(create_reserved_at(res_b, &texture) == S_OK);
   CHECK(sparse_bind_calls_from(0) == 0);

   /* Q 的第二次提交执行绑定：同步点是 Q 当时的点 1。链表头是后建的纹理：
    * 85 个图像区域 [1, 86]、7 个不透明区间 [86, 93]，再缓冲 4 块 [93, 97]。
    * 绑定之后的那次完成点查询回"还没完成"，记录留给 R。 */
   d3d12_fake_backend_set_point_pending_queries(1);
   mark = d3d12_fake_backend_sparse_call_count();
   queue_execute_at(queue_q);
   CHECK(sparse_bind_calls_from(mark) == 3);
   {
      const struct d3d12_fake_backend_sparse_call *c0 =
         d3d12_fake_backend_sparse_call(mark);
      const struct d3d12_fake_backend_sparse_call *c1 =
         d3d12_fake_backend_sparse_call(mark + 1);
      const struct d3d12_fake_backend_sparse_call *c2 =
         d3d12_fake_backend_sparse_call(mark + 2);

      CHECK(c0 != NULL && strcmp(c0->name, "sparse:image_bind") == 0 &&
            c0->image_bind_count == 85u && c0->after_value == 1u &&
            c0->queue == backend_q);
      CHECK(c1 != NULL && strcmp(c1->name, "sparse:image_bind") == 0 &&
            c1->opaque_count == 7u && c1->after_value == 86u &&
            c1->queue == backend_q);
      CHECK(c2 != NULL && strcmp(c2->name, "sparse:buffer_bind") == 0 &&
            c2->opaque_count == 4u && c2->after_value == 93u &&
            c2->done == 97u && c2->queue == backend_q);
   }
   q_done = 97u;
   CHECK(last_submit_point() == q_done + 1u);
   d3d12_fake_backend_last_point_done(&seen_queue, &seen_point);
   CHECK(seen_queue == backend_q && seen_point == q_done);
   CHECK(dev_tile.reserved_init_head == NULL);
   CHECK(dev_tile.reserved_init_count == 1u);
   CHECK(dev_tile.reserved_init_records[0].queue == backend_q);
   CHECK(dev_tile.reserved_init_records[0].point == q_done);
   CHECK(dev_tile.reserved_init_busy == 1);

   /* R 提交：先查 Q 的完成点（这次回完成），记录摘掉、不发 GPU 等待，再提交；
    * R 上没有绑定。 */
   mark = d3d12_fake_backend_step_count();
   seen_queue = NULL;
   seen_point = 0;
   queue_execute_at(queue_r);
   r_wait = step_index_from("queue:point_done", mark);
   r_submit = step_index_from("queue:submit", mark);
   CHECK(r_wait >= 0 && r_submit >= 0 && r_wait < r_submit);
   d3d12_fake_backend_last_point_done(&seen_queue, &seen_point);
   CHECK(seen_queue == backend_q && seen_point == q_done);
   CHECK(step_index_from("sparse:buffer_bind", mark) < 0);
   CHECK(step_index_from("sparse:image_bind", mark) < 0);
   CHECK(d3d12_fake_backend_gpu_wait_call_count() == 0);
   CHECK(dev_tile.reserved_init_count == 0u);
   CHECK(dev_tile.reserved_init_busy == 0);

   /* 再提交一次 R：没有待做的事，不查点。 */
   {
      int calls = d3d12_fake_backend_queue_point_done_calls();

      queue_execute_at(queue_r);
      CHECK(d3d12_fake_backend_queue_point_done_calls() == calls);
   }

   /* 绑过之后销毁：等在拆稀疏对象之前，拆稀疏对象在放零页之前。 */
   mark = d3d12_fake_backend_step_count();
   destroy_reserved_at(res_a);
   {
      int wait = step_index_from("queue:point_done", mark);
      int destroyed = step_index_from("sparse:buffer_destroy", mark);
      int freed = step_index_from("memory:free", mark);

      CHECK(wait >= 0 && destroyed >= 0 && freed >= 0);
      CHECK(wait < destroyed);
      CHECK(destroyed < freed);
      CHECK(step_index_from("sparse:buffer_bind", mark) < 0);
   }
   destroy_reserved_at(res_b);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   queue_destroy_at(queue_q);
   queue_destroy_at(queue_r);
   d3d12_fake_backend_set_distinct_queues(false);
}

/* ---- 8b. 先拆队列、再销毁资源：不访问已拆的队列 --------------------------- */

static void
case_queue_destroyed_first(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   void *backend_q;
   void *seen_queue = NULL;
   uint64_t seen_point = 0;
   int mark, wait, destroyed, calls;

   prepare();
   d3d12_fake_backend_set_distinct_queues(true);
   CHECK(queue_create_at(queue_q, (void *)(uintptr_t)0x5151u) == S_OK);
   backend_q = queue_backend_at(queue_q);
   CHECK(create_reserved_at(res_a, &desc) == S_OK);
   /* Q 的第一批执行零页绑定：同步点 0，缓冲 4 块，完成点 4；绑定之后的查询回
    * 完成，设备上的初始化点随即清掉，资源上留着（Q，4）。 */
   queue_execute_at(queue_q);
   CHECK(sparse_bind_calls_from(0) == 1);
   CHECK(dev_tile.reserved_init_count == 0u);
   CHECK(dev_tile.reserved_init_busy == 0);

   /* 拆 Q：交给后端拆之前先查资源记录的点（第一次回未完成、第二次回完成），
    * 再清掉记录。 */
   d3d12_fake_backend_set_point_pending_queries(1);
   mark = d3d12_fake_backend_step_count();
   queue_destroy_at(queue_q);
   wait = step_index_from("queue:point_done", mark);
   destroyed = step_index_from("queue:destroy", mark);
   CHECK(wait >= 0 && destroyed >= 0 && wait < destroyed);
   d3d12_fake_backend_last_point_done(&seen_queue, &seen_point);
   CHECK(seen_queue == backend_q && seen_point == 4u);
   CHECK(sink_contains("pfnDestroyCommandQueue: queue"));
   CHECK(sink_contains("1 reserved resource completion point record(s) up to "
                       "point 4 cleared before the queue is released"));

   /* 再销毁资源：记录已清，不查点，也就不访问已拆的 Q。 */
   calls = d3d12_fake_backend_queue_point_done_calls();
   destroy_reserved_at(res_a);
   CHECK(d3d12_fake_backend_queue_point_done_calls() == calls);
   CHECK(d3d12_fake_backend_gone_queue_point_done_calls() == 0);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   CHECK(dev_tile.reserved_all_head == NULL);

   /* 假后端的判据本身有效：直接查已拆的 Q 计一次错误。 */
   CHECK(dev_tile.backend->queue_point_done(&dev_tile, backend_q, 1u) ==
         E_FAIL);
   CHECK(d3d12_fake_backend_gone_queue_point_done_calls() == 1);
   d3d12_fake_backend_set_distinct_queues(false);
}

/* ---- 8c. 记录了初始化点的队列被拆后，另一条队列提交不访问它 -------------- */

static void
case_init_queue_destroyed(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   void *backend_q;
   int mark, wait, destroyed, calls, submits;

   prepare();
   d3d12_fake_backend_set_distinct_queues(true);
   CHECK(queue_create_at(queue_q, (void *)(uintptr_t)0x5151u) == S_OK);
   CHECK(queue_create_at(queue_r, (void *)(uintptr_t)0x5252u) == S_OK);
   backend_q = queue_backend_at(queue_q);
   CHECK(create_reserved_at(res_a, &desc) == S_OK);

   /* Q 执行绑定，绑定之后的查询回未完成：设备记下（Q，4）留给别的队列等。 */
   d3d12_fake_backend_set_point_pending_queries(1);
   queue_execute_at(queue_q);
   CHECK(dev_tile.reserved_init_count == 1u);
   CHECK(dev_tile.reserved_init_records[0].queue == backend_q);
   CHECK(dev_tile.reserved_init_records[0].point == 4u);
   CHECK(dev_tile.reserved_init_busy == 1);

   /* 拆 Q：先等这个点（一次未完成、一次完成），再清掉设备与资源上的记录。 */
   d3d12_fake_backend_set_point_pending_queries(1);
   mark = d3d12_fake_backend_step_count();
   queue_destroy_at(queue_q);
   wait = step_index_from("queue:point_done", mark);
   destroyed = step_index_from("queue:destroy", mark);
   CHECK(wait >= 0 && destroyed >= 0 && wait < destroyed);
   CHECK(dev_tile.reserved_init_count == 0u);
   CHECK(dev_tile.reserved_init_busy == 0);
   CHECK(sink_contains("2 reserved resource completion point record(s) up to "
                       "point 4 cleared before the queue is released"));

   /* R 提交：没有要等的点，不查点、仍然提交，不访问已拆的 Q。 */
   calls = d3d12_fake_backend_queue_point_done_calls();
   submits = d3d12_fake_backend_queue_call_count();
   queue_execute_at(queue_r);
   CHECK(d3d12_fake_backend_queue_point_done_calls() == calls);
   CHECK(d3d12_fake_backend_queue_call_count() > submits);
   CHECK(d3d12_fake_backend_gone_queue_point_done_calls() == 0);

   destroy_reserved_at(res_a);
   CHECK(d3d12_fake_backend_queue_point_done_calls() == calls);
   CHECK(d3d12_fake_backend_gone_queue_point_done_calls() == 0);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   queue_destroy_at(queue_r);
   d3d12_fake_backend_set_distinct_queues(false);
}

/* ---- 8d. 初始化点未完成：别的队列在 GPU 上等，不在 CPU 上等 -------------- */

/* 第三条直接队列（S）的私有内存：两条记录同时存在时用。 */
static uint64_t queue_s[64];

/* 队列对象里的最后一个信号点（提交锁外读：单测单线程）。 */
static uint64_t
queue_last_point_at(uint64_t *mem)
{
   return d3d12_queue_last_point_locked((const struct d3d12_queue *)mem);
}

/* 设备上 queue 的初始化点记录的点；没有记录时回 0。 */
static uint64_t
init_record_point(void *queue)
{
   for (uint32_t i = 0; i < dev_tile.reserved_init_count; i++) {
      if (dev_tile.reserved_init_records[i].queue == queue)
         return dev_tile.reserved_init_records[i].point;
   }
   return 0u;
}

static void
case_pending_gpu_wait(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const struct d3d12_fake_backend_gpu_wait_call *w;
   void *backend_q, *backend_r, *backend_s;
   uint64_t r_before, r_done;
   int mark, calls, wait_step, submit_step;

   prepare();
   d3d12_fake_backend_set_distinct_queues(true);
   CHECK(queue_create_at(queue_q, (void *)(uintptr_t)0x5151u) == S_OK);
   CHECK(queue_create_at(queue_r, (void *)(uintptr_t)0x5252u) == S_OK);
   CHECK(queue_create_at(queue_s, (void *)(uintptr_t)0x5353u) == S_OK);
   backend_q = queue_backend_at(queue_q);
   backend_r = queue_backend_at(queue_r);
   backend_s = queue_backend_at(queue_s);
   CHECK(backend_q != backend_r && backend_r != backend_s &&
         backend_q != backend_s);
   CHECK(create_reserved_at(res_a, &desc) == S_OK);
   /* 非 0 的点都不完成：Q 的 GPU 一直忙（或排着等应用栅栏的等待）。 */
   d3d12_fake_backend_set_completed_point(0);

   /* Q 的第一批执行零页绑定：同步点 0，缓冲 4 块，完成点 4；之后的查询回未完成，
    * 设备记下（Q，4）；Q 的提交点是 5。 */
   queue_execute_at(queue_q);
   CHECK(sparse_bind_calls_from(0) == 1);
   CHECK(last_submit_point() == 5u);
   CHECK(dev_tile.reserved_init_count == 1u);
   CHECK(init_record_point(backend_q) == 4u);
   CHECK(d3d12_fake_backend_gpu_wait_call_count() == 0);

   /* R 提交：查一次（Q，4），未完成，在 R 的上下文上 GPU 等它；R 的点从 0 加到 1，
    * 再提交。查询只多一次，没有逐毫秒的 CPU 轮询；记录留给别的队列。 */
   mark = d3d12_fake_backend_step_count();
   calls = d3d12_fake_backend_queue_point_done_calls();
   queue_execute_at(queue_r);
   CHECK(d3d12_fake_backend_gpu_wait_call_count() == 1);
   w = d3d12_fake_backend_gpu_wait_call(0);
   CHECK(w != NULL && w->queue == backend_r && w->other == backend_q &&
         w->point == 4u && w->point_before == 0u && w->point_after == 1u &&
         w->hr == S_OK);
   wait_step = step_index_from("queue:gpu_wait_queue", mark);
   submit_step = step_index_from("queue:submit", mark);
   CHECK(wait_step >= 0 && submit_step > wait_step);
   CHECK(d3d12_fake_backend_queue_point_done_calls() == calls + 1);
   CHECK(last_submit_point() == 6u);
   CHECK(queue_last_point_at(queue_r) == 6u);
   CHECK(dev_tile.reserved_init_count == 1u);
   CHECK(sink_contains("waits on the GPU for the zero-page binding point 4 of "
                       "queue"));

   /* R 再提交：这一版记录已等过，只查一次，不再发等待。 */
   calls = d3d12_fake_backend_queue_point_done_calls();
   queue_execute_at(queue_r);
   CHECK(d3d12_fake_backend_gpu_wait_call_count() == 1);
   CHECK(d3d12_fake_backend_queue_point_done_calls() == calls + 1);

   /* Q 自己提交：自己的记录不等。 */
   queue_execute_at(queue_q);
   CHECK(d3d12_fake_backend_gpu_wait_call_count() == 1);

   /* 再建一份：R 执行它的绑定，同步点是 R 当时的点，设备再记一条（R，完成点）。 */
   CHECK(create_reserved_at(res_b, &desc) == S_OK);
   r_before = queue_last_point_at(queue_r);
   mark = d3d12_fake_backend_sparse_call_count();
   queue_execute_at(queue_r);
   CHECK(sparse_bind_calls_from(mark) == 1);
   {
      const struct d3d12_fake_backend_sparse_call *c =
         d3d12_fake_backend_sparse_call(mark);

      CHECK(c != NULL && c->queue == backend_r &&
            c->after_value == r_before && c->done == r_before + 4u);
   }
   r_done = r_before + 4u;
   CHECK(d3d12_fake_backend_gpu_wait_call_count() == 1);
   CHECK(dev_tile.reserved_init_count == 2u);
   CHECK(init_record_point(backend_q) == 4u);
   CHECK(init_record_point(backend_r) == r_done);
   CHECK(dev_tile.reserved_init_busy == 2);

   /* S 第一次提交：两条记录都未完成，各发一次等待，S 的点 0 → 1 → 2。 */
   queue_execute_at(queue_s);
   CHECK(d3d12_fake_backend_gpu_wait_call_count() == 3);
   {
      const struct d3d12_fake_backend_gpu_wait_call *w1 =
         d3d12_fake_backend_gpu_wait_call(1);
      const struct d3d12_fake_backend_gpu_wait_call *w2 =
         d3d12_fake_backend_gpu_wait_call(2);
      bool q_seen, r_seen;

      CHECK(w1 != NULL && w2 != NULL);
      if (w1 != NULL && w2 != NULL) {
         q_seen = (w1->other == backend_q && w1->point == 4u) ||
                  (w2->other == backend_q && w2->point == 4u);
         r_seen = (w1->other == backend_r && w1->point == r_done) ||
                  (w2->other == backend_r && w2->point == r_done);
         CHECK(q_seen && r_seen);
         CHECK(w1->queue == backend_s && w2->queue == backend_s);
         CHECK(w1->point_before == 0u && w1->point_after == 1u &&
               w2->point_before == 1u && w2->point_after == 2u);
      }
   }

   /* 点都完成之后，下一次入口摘掉两条记录，不再发等待。 */
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   queue_execute_at(queue_s);
   CHECK(d3d12_fake_backend_gpu_wait_call_count() == 3);
   CHECK(dev_tile.reserved_init_count == 0u);
   CHECK(dev_tile.reserved_init_busy == 0);

   destroy_reserved_at(res_a);
   destroy_reserved_at(res_b);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   queue_destroy_at(queue_q);
   queue_destroy_at(queue_r);
   queue_destroy_at(queue_s);
   d3d12_fake_backend_set_distinct_queues(false);
}

/* ---- 8b. 视频队列取初始化点的记录 ------------------------------------------- */

/* 回调收到的（队列，点），以及要回的返回码。 */
static void *take_queues[8];
static uint64_t take_points[8];
static int take_calls;
static HRESULT take_hr;

static HRESULT
take_record_wait(void *ctx, void *backend_queue, uint64_t point)
{
   CHECK(ctx == (void *)&take_calls);
   if (take_calls < 8) {
      take_queues[take_calls] = backend_queue;
      take_points[take_calls] = point;
   }
   take_calls++;
   return take_hr;
}

/* 直接在设备上放一条初始化点记录（与 d3d12_reserved.c 写记录同一做法：序号取
 * 设备计数加一，每条记录在 reserved_init_busy 里计一）。数组用 realloc 扩，拆设备
 * 时随记录一起释放。 */
static void
take_record_put(void *queue, uint64_t point)
{
   struct d3d12_reserved_init_record *grown;

   for (uint32_t i = 0; i < dev_tile.reserved_init_count; i++) {
      if (dev_tile.reserved_init_records[i].queue == queue) {
         dev_tile.reserved_init_records[i].point = point;
         dev_tile.reserved_init_records[i].serial =
            ++dev_tile.reserved_init_serial;
         return;
      }
   }
   grown = realloc(dev_tile.reserved_init_records,
                   (size_t)(dev_tile.reserved_init_count + 1u) * sizeof(*grown));
   CHECK(grown != NULL);
   if (grown == NULL)
      return;
   dev_tile.reserved_init_records = grown;
   dev_tile.reserved_init_capacity = dev_tile.reserved_init_count + 1u;
   grown[dev_tile.reserved_init_count].queue = queue;
   grown[dev_tile.reserved_init_count].point = point;
   grown[dev_tile.reserved_init_count].serial = ++dev_tile.reserved_init_serial;
   dev_tile.reserved_init_count++;
   InterlockedIncrement(&dev_tile.reserved_init_busy);
}

/* 摘掉全部记录（用例收尾）。 */
static void
take_record_clear(void)
{
   while (dev_tile.reserved_init_count != 0u) {
      dev_tile.reserved_init_count--;
      InterlockedDecrement(&dev_tile.reserved_init_busy);
   }
}

static HRESULT
take_run(uint64_t *seen)
{
   take_calls = 0;
   memset(take_queues, 0, sizeof(take_queues));
   memset(take_points, 0, sizeof(take_points));
   return d3d12_reserved_take_init_points(&dev_tile, seen, take_record_wait,
                                          (void *)&take_calls, "video entry");
}

/* 队列 A 点 7 未完成、队列 B 点 3 已完成：只交出（A，7），B 的记录摘掉；同一版
 * 再取为空；A 改写点 9 后再取得（A，9）；回调失败时回它、序号不变，下一次重新交出
 * 那一条；两个上下文各记一份序号，互不影响。 */
static void
case_video_take_init_points(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   void *const queue_a = (void *)(uintptr_t)0xA0u;
   void *const queue_b = (void *)(uintptr_t)0xB0u;
   uint64_t seen_main = 0u, seen_companion = 0u, before;
   LONG busy_before;

   prepare();
   take_hr = S_OK;
   busy_before = dev_tile.reserved_init_busy;
   take_record_put(queue_a, 7u);
   take_record_put(queue_b, 3u);
   d3d12_fake_backend_set_completed_point(3u);

   CHECK(take_run(&seen_main) == S_OK);
   CHECK(take_calls == 1 && take_queues[0] == queue_a && take_points[0] == 7u);
   CHECK(dev_tile.reserved_init_count == 1u &&
         dev_tile.reserved_init_records[0].queue == queue_a);
   CHECK(dev_tile.reserved_init_busy == busy_before + 1);
   CHECK(seen_main == dev_tile.reserved_init_serial);

   /* 同一版记录再取：查一次点、不交出。 */
   CHECK(take_run(&seen_main) == S_OK);
   CHECK(take_calls == 0);
   CHECK(dev_tile.reserved_init_count == 1u);

   /* 另一个上下文（伴随队列）有自己的序号：同一条记录仍交给它一次。 */
   CHECK(take_run(&seen_companion) == S_OK);
   CHECK(take_calls == 1 && take_queues[0] == queue_a && take_points[0] == 7u);

   /* A 执行了新的绑定，记录改写为点 9。 */
   take_record_put(queue_a, 9u);
   CHECK(take_run(&seen_main) == S_OK);
   CHECK(take_calls == 1 && take_queues[0] == queue_a && take_points[0] == 9u);

   /* 回调失败：回它的返回码，序号不变；恢复后下一次重新交出这一条。 */
   take_hr = E_FAIL;
   before = seen_companion;
   CHECK(take_run(&seen_companion) == E_FAIL);
   CHECK(take_calls == 1 && seen_companion == before);
   take_hr = S_OK;
   CHECK(take_run(&seen_companion) == S_OK);
   CHECK(take_calls == 1 && take_points[0] == 9u);

   /* 点完成之后记录摘掉，不再交出。 */
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   CHECK(take_run(&seen_main) == S_OK);
   CHECK(take_calls == 0 && dev_tile.reserved_init_count == 0u);
   CHECK(dev_tile.reserved_init_busy == busy_before);

   /* 点查询失败：回它的返回码，不交出。 */
   take_record_put(queue_a, 11u);
   d3d12_fake_backend_set_queue_point_done_hr(E_FAIL);
   CHECK(take_run(&seen_main) == E_FAIL);
   CHECK(take_calls == 0);
   CHECK(sink_contains("reading the zero-page binding point 11 of queue"));
   d3d12_fake_backend_set_queue_point_done_hr(S_OK);
   take_record_clear();

   /* 待做链表上有资源（建出、还没有队列提交过）：视频队列不绑定，写一行原因。 */
   CHECK(create_reserved_at(res_a, &desc) == S_OK);
   sink_reset();
   CHECK(take_run(&seen_main) == S_OK);
   CHECK(take_calls == 0);
   CHECK(sink_contains("a video queue does not run the pending zero-page "
                       "bindings of reserved resources"));
   destroy_reserved_at(res_a);

   /* 参数为空。 */
   CHECK(d3d12_reserved_take_init_points(NULL, &seen_main, take_record_wait,
                                         NULL, "video entry") == E_INVALIDARG);
   CHECK(d3d12_reserved_take_init_points(&dev_tile, NULL, take_record_wait,
                                         NULL, "video entry") == E_INVALIDARG);
   CHECK(d3d12_reserved_take_init_points(&dev_tile, &seen_main, NULL, NULL,
                                         "video entry") == E_INVALIDARG);
   CHECK(dev_tile.reserved_init_busy == busy_before);
}

/* ---- 9. 执行绑定时注入失败 ------------------------------------------------- */

/* 失败会把设备置为已移除，此后这台设备不再提交：用例前后各重建一次设备。 */
static void
reset_device(void)
{
   destroy_device();
   create_device();
   setup_table();
}

/* GPU 等待发不出去：R 的入口不提交，按设备移除报告一次，原因行写两条队列与点。 */
static void
case_pending_gpu_wait_failure(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   const struct d3d12_fake_backend_gpu_wait_call *w;
   int submits;

   reset_device();
   prepare();
   d3d12_fake_backend_set_distinct_queues(true);
   CHECK(queue_create_at(queue_q, (void *)(uintptr_t)0x5151u) == S_OK);
   CHECK(queue_create_at(queue_r, (void *)(uintptr_t)0x5252u) == S_OK);
   CHECK(create_reserved_at(res_a, &desc) == S_OK);
   d3d12_fake_backend_set_completed_point(0);
   queue_execute_at(queue_q);
   CHECK(dev_tile.reserved_init_count == 1u);

   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   d3d12_fake_backend_fail_gpu_wait_queue(E_FAIL);
   submits = d3d12_fake_backend_queue_call_count();
   queue_execute_at(queue_r);
   CHECK(d3d12_fake_backend_queue_call_count() == submits);
   CHECK(d3d12_device_is_removed(&dev_tile));
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == D3DDDIERR_DEVICEREMOVED);
   CHECK(d3d12_fake_backend_gpu_wait_call_count() == 1);
   w = d3d12_fake_backend_gpu_wait_call(0);
   CHECK(w != NULL && w->hr == E_FAIL && w->point == 4u &&
         w->point_after == 0u);
   CHECK(queue_last_point_at(queue_r) == 0u);
   CHECK(sink_contains("pfnExecuteCommandLists: queue"));
   CHECK(sink_contains("the GPU wait for the zero-page binding point 4 of "
                       "queue"));
   CHECK(sink_contains("could not be issued (HRESULT 0x80004005)"));

   d3d12_fake_backend_fail_gpu_wait_queue(S_OK);
   d3d12_fake_backend_set_completed_point(UINT64_MAX);
   destroy_reserved_at(res_a);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   queue_destroy_at(queue_q);
   queue_destroy_at(queue_r);
   d3d12_fake_backend_set_distinct_queues(false);
   reset_device();
}

/* 绑定失败而已排出一部分（后端交回非 0 的完成点）：完成点先写回队列，再按现有
 * 失败处理。内存不足不置移除，下一次入口从写回的点起重试。 */
static void
case_pending_partial_failure(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   int mark;

   prepare();
   CHECK(queue_create_at(queue_q, (void *)(uintptr_t)0x5151u) == S_OK);
   CHECK(create_reserved(&desc) == S_OK);

   /* 4 块中排出 2 块后回 E_OUTOFMEMORY：完成点 0 + 2。绑定之后的查询回未完成，
    * 记录留着。 */
   d3d12_fake_backend_fail_sparse_bind(1, E_OUTOFMEMORY);
   d3d12_fake_backend_fail_sparse_bind_queued(2);
   d3d12_fake_backend_set_point_pending_queries(1);
   mark = d3d12_fake_backend_sparse_call_count();
   queue_execute_at(queue_q);
   {
      const struct d3d12_fake_backend_sparse_call *c =
         d3d12_fake_backend_sparse_call(mark);

      CHECK(c != NULL && strcmp(c->name, "sparse:buffer_bind") == 0 &&
            c->after_value == 0u && c->done == 2u &&
            c->hr == E_OUTOFMEMORY);
   }
   CHECK(last_submit_point() == 0u);
   CHECK(!d3d12_device_is_removed(&dev_tile));
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_OUTOFMEMORY);
   CHECK(queue_last_point_at(queue_q) == 2u);
   CHECK(dev_tile.reserved_init_head != NULL);
   CHECK(dev_tile.reserved_init_count == 1u);
   CHECK(init_record_point(queue_backend_at(queue_q)) == 2u);

   /* 重试：同步点从已排出部分的完成点 2 起，完成点 6，提交点 7。 */
   d3d12_fake_backend_fail_sparse_bind(0, S_OK);
   d3d12_fake_backend_fail_sparse_bind_queued(0);
   mark = d3d12_fake_backend_sparse_call_count();
   queue_execute_at(queue_q);
   {
      const struct d3d12_fake_backend_sparse_call *c =
         d3d12_fake_backend_sparse_call(mark);

      CHECK(c != NULL && strcmp(c->name, "sparse:buffer_bind") == 0 &&
            c->after_value == 2u && c->done == 6u && c->hr == S_OK);
   }
   CHECK(last_submit_point() == 7u);
   CHECK(dev_tile.reserved_init_head == NULL);
   CHECK(dev_tile.reserved_init_count == 0u);

   destroy_reserved();
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   queue_destroy_at(queue_q);
}

static void
case_pending_failure(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_texture_a_tiled_desc();
   struct d3d12_device_live_counts live;
   int submits;

   reset_device();
   prepare();
   set_board_texture_layout();
   CHECK(queue_create_at(queue_q, (void *)(uintptr_t)0x5151u) == S_OK);
   CHECK(create_reserved(&desc) == S_OK);

   /* 内存不足：只报 E_OUTOFMEMORY、不置移除，这一批不交，资源留在链表上。 */
   d3d12_fake_backend_fail_sparse_bind(1, E_OUTOFMEMORY);
   queue_execute_at(queue_q);
   CHECK(last_submit_point() == 0u);
   /* 一块都没排出：队列的点不动。 */
   CHECK(queue_last_point_at(queue_q) == 0u);
   CHECK(!d3d12_device_is_removed(&dev_tile));
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_OUTOFMEMORY);
   CHECK(dev_tile.reserved_init_head != NULL);
   d3d12_fake_backend_fail_sparse_bind(0, S_OK);

   /* 重试时第 2 批（不透明区间那一批）失败：置移除，按认领报一次
    * D3DDDIERR_DEVICEREMOVED，原因行一行，这一批不交。假后端的绑定次数从用例
    * 开头数起：上面失败的那次是第 1 次，重试的图像区域是第 2 次，不透明区间是
    * 第 3 次。 */
   d3d12_fake_rt_reset_records(&rt);
   sink_reset();
   d3d12_fake_backend_fail_sparse_bind(3, E_FAIL);
   submits = d3d12_fake_backend_queue_call_count();
   queue_execute_at(queue_q);
   CHECK(last_submit_point() == 0u);
   CHECK(d3d12_fake_backend_queue_call_count() == submits);
   /* 第 1 批的 85 个图像区域已排出（完成点 0 + 85），第 2 批一块都没排出：队列的
    * 点写回 85。 */
   CHECK(queue_last_point_at(queue_q) == 85u);
   CHECK(d3d12_device_is_removed(&dev_tile));
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == D3DDDIERR_DEVICEREMOVED);
   CHECK(sink_contains("pfnExecuteCommandLists: reserved resource"));
   CHECK(sink_contains("binding 0 image region(s) and 7 opaque range(s)"));
   CHECK(sink_contains("failed (HRESULT 0x80004005)"));
   CHECK(sink_contains("the pending zero-page bindings of reserved resources "
                       "failed (HRESULT 0x80004005)"));
   {
      const char *first = strstr(sink_buf, "binding 0 image region(s)");

      CHECK(first != NULL && strstr(first + 1, "binding 0 image region(s)") ==
                                NULL);
   }
   d3d12_fake_backend_fail_sparse_bind(0, S_OK);

   /* 已移除的设备丢弃此后的批，不再执行绑定；销毁仍然拆（资源仍在链表上），
    * 拆之前等已排出部分的完成点 85。 */
   queue_execute_at(queue_q);
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   destroy_reserved();
   {
      void *seen_queue = NULL;
      uint64_t seen_point = 0;

      d3d12_fake_backend_last_point_done(&seen_queue, &seen_point);
      CHECK(seen_queue == queue_backend_at(queue_q) && seen_point == 85u);
   }
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   d3d12_device_live_objects(&dev_tile, &live);
   CHECK(live.allocations == baseline_allocations);
   queue_destroy_at(queue_q);
   reset_device();
}

/* ---- 9b. 设备销毁时链表上仍有资源：摘下、写一行 ---------------------------- */

static void
case_device_finish(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();

   prepare();
   CHECK(create_reserved(&desc) == S_OK);
   d3d12_reserved_device_finish(&dev_tile);
   CHECK(dev_tile.reserved_init_head == NULL);
   CHECK(dev_tile.reserved_init_busy == 0);
   CHECK(dev_tile.reserved_all_head == NULL);
   CHECK(sink_contains("1 reserved resource(s) still alive, 1 of them were "
                       "still waiting for their zero-page binding"));
   CHECK(sparse_bind_calls_from(0) == 0);
   /* 摘下之后销毁仍然拆，不绑定、不等待。 */
   destroy_reserved();
   CHECK(sparse_bind_calls_from(0) == 0);
   CHECK(d3d12_fake_backend_queue_point_done_calls() == 0);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* ---- 10. 销毁：等在拆稀疏对象之前、拆稀疏对象在放零页之前 ---------------- */

static void
case_destroy_wait(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   int mark, done, destroyed, freed;

   prepare();
   CHECK(create_reserved(&desc) == S_OK);
   flush_on_queue_q();
   /* 映射入口记下一次绑定的完成点（块映射入口做这件事），覆盖零页那一批的点。 */
   d3d12_reserved_note_bind((struct d3d12_resource *)resource_mem,
                             queue_backend_at(queue_q), 7u);

   mark = d3d12_fake_backend_step_count();
   destroy_reserved();
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   {
      void *seen_queue = NULL;
      uint64_t seen_point = 0;

      d3d12_fake_backend_last_point_done(&seen_queue, &seen_point);
      CHECK(seen_queue == queue_backend_at(queue_q) && seen_point == 7u);
   }

   done = step_index_from("queue:point_done", mark);
   destroyed = step_index_from("sparse:buffer_destroy", mark);
   freed = step_index_from("memory:free", mark);
   CHECK(done >= 0 && destroyed >= 0 && freed >= 0);
   /* 先等绑定的完成点，再拆稀疏对象（段整段释放，映射随之放掉），最后放零页；
    * 销毁里没有绑定调用。 */
   CHECK(done < destroyed);
   CHECK(destroyed < freed);
   CHECK(step_index_from("sparse:buffer_bind", mark) < 0);
   queue_destroy_at(queue_q);
}

/* ---- 11. 格式位与平铺质量档 ------------------------------------------------ */

static void
case_format_and_quality(void)
{
   struct d3d12_sparse_features features = {
      .sparse_binding = true,
      .sparse_residency_buffer = true,
      .sparse_residency_image_2d = true,
      .residency_standard_2d_block_shape = true,
      .sparse_residency_4_samples = true,
      .filter_minmax_single_component_formats = true,
   };
   UINT support = 0;
   UINT levels = 0;

   prepare();

   /* R8G8B8A8_UNORM 报平铺位；R32G32B32_FLOAT 是 96 位格式，不报。 */
   core_table.pfnCheckFormatSupport(make_device(),
                                    DXGI_FORMAT_R8G8B8A8_UNORM, &support);
   CHECK((support & (UINT)D3D12DDI_FORMAT_SUPPORT_TILED) != 0u);
   core_table.pfnCheckFormatSupport(make_device(),
                                    DXGI_FORMAT_R32G32B32_FLOAT, &support);
   CHECK((support & (UINT)D3D12DDI_FORMAT_SUPPORT_TILED) == 0u);

   /* 4 倍采样的平铺质量档：PanVK 报 sparseResidency4Samples 为假时回 0 并写
    * 原因；报真时回 1。 */
   sink_reset();
   core_table.pfnCheckMultisampleQualityLevels(
      make_device(), DXGI_FORMAT_R8G8B8A8_UNORM, 4u,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_TILED_RESOURCE, &levels);
   CHECK(levels == 0u);
   CHECK(sink_contains("sparseResidency4Samples=false"));

   d3d12_fake_backend_set_sparse_features(&features);
   levels = 0;
   core_table.pfnCheckMultisampleQualityLevels(
      make_device(), DXGI_FORMAT_R8G8B8A8_UNORM, 4u,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_TILED_RESOURCE, &levels);
   CHECK(levels == 1u);
   d3d12_fake_backend_set_sparse_features(NULL);
}

/* ---- 12. 层级为 0：拒建并收回报 ------------------------------------------ */

static void
case_tier_zero(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 buffer = board_reserved_buffer_desc();
   UINT support = 0;

   prepare();
   set_tier("0");
   CHECK(create_reserved(&buffer) == E_INVALIDARG);
   CHECK(sink_contains("the tiled resources tier is 0"));
   core_table.pfnCheckFormatSupport(make_device(),
                                    DXGI_FORMAT_R8G8B8A8_UNORM, &support);
   CHECK((support & (UINT)D3D12DDI_FORMAT_SUPPORT_TILED) == 0u);
   set_tier("1");
}

/* ---- 12a. 设备的层级按后端的稀疏报告判 --------------------------------------
 * 单测的设备没有适配器：层级按后端 sparse_features 的报告判，功能等级与 mip 尾按
 * 未知，层级 2 不满足。开关只向下截断：未设、"1"、"2"、"3" 都是 1，"0" 与不认识
 * 的取值是 0。后端不报 sparseResidencyImage2D 时层级 1 不满足，建保留缓冲写原因
 * 拒绝；后端表没有 sparse_features 一项时同样是 0。层级在设备上第一次读时定下，
 * 之后改开关不影响，直到清掉缓存。 */
static void
case_device_tier(void)
{
   static const struct {
      const char *env;
      D3D12DDI_TILED_RESOURCES_TIER expected;
   } cases[] = {
      { NULL, D3D12DDI_TILED_RESOURCES_TIER_1 },
      { "0", D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED },
      { "1", D3D12DDI_TILED_RESOURCES_TIER_1 },
      { "2", D3D12DDI_TILED_RESOURCES_TIER_1 },
      { "3", D3D12DDI_TILED_RESOURCES_TIER_1 },
      { "foo", D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED },
   };
   const struct d3d12_sparse_features board = {
      .sparse_binding = true,
      .sparse_residency_buffer = true,
      .sparse_residency_image_2d = true,
      .residency_standard_2d_block_shape = true,
      .sparse_residency_4_samples = false,
      .filter_minmax_single_component_formats = true,
   };
   struct d3d12_sparse_features no_image = board;
   D3D12DDIARG_CREATERESOURCE_0109 buffer = board_reserved_buffer_desc();
   size_t i;

   prepare();
   CHECK(d3d12_reserved_tiled_tier(NULL) ==
         D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED);
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      set_tier(cases[i].env);
      CHECK(d3d12_reserved_tiled_tier(&dev_tile) == cases[i].expected);
      /* 缓存：第一次读之后不再看开关。 */
      SetEnvironmentVariableA("RK_D3D12_TILED_TIER", "0");
      CHECK(d3d12_reserved_tiled_tier(&dev_tile) == cases[i].expected);
   }

   /* 后端不报 sparseResidencyImage2D：层级 0，建保留缓冲拒绝。 */
   no_image.sparse_residency_image_2d = false;
   d3d12_fake_backend_set_sparse_features(&no_image);
   set_tier(NULL);
   CHECK(d3d12_reserved_tiled_tier(&dev_tile) ==
         D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED);
   sink_reset();
   CHECK(create_reserved(&buffer) == E_INVALIDARG);
   CHECK(sink_contains("the tiled resources tier is 0 on this device"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   d3d12_fake_backend_set_sparse_features(&board);

   /* 后端表没有 sparse_features 一项：稀疏报告不可得，层级 0。 */
   {
      const struct d3d12_device_backend *saved = dev_tile.backend;
      struct d3d12_device_backend no_features = *saved;
      struct d3d12_sparse_backend no_features_sparse = *saved->sparse;

      no_features_sparse.sparse_features = NULL;
      no_features.sparse = &no_features_sparse;
      dev_tile.backend = &no_features;
      set_tier(NULL);
      CHECK(d3d12_reserved_tiled_tier(&dev_tile) ==
            D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED);
      dev_tile.backend = saved;
   }
   set_tier("1");
   CHECK(d3d12_reserved_tiled_tier(&dev_tile) == D3D12DDI_TILED_RESOURCES_TIER_1);
}

/* ---- 12b. 有打包级的纹理数组大小不能大于 1 -------------------------------- */

/* 384×384 R8G8B8A8 2 级的稀疏布局：第 0 级 3×3 块、第 1 级 2×2 块，没有 mip 尾
 * （尾起点等于级数、尾大小为 0）。 */
static void
set_384x384_layout(void)
{
   struct d3d12_sparse_image_layout layout = {
      .granularity_width = 128,
      .granularity_height = 128,
      .granularity_depth = 1,
      .standard = true,
      .single_miptail = false,
      .mip_tail_first_lod = 2u,
      .mip_tail_offset = 13u * 65536u,
      .mip_tail_size = 0u,
      .mip_tail_stride = 0u,
      .packed_tiles_per_slice = 0u,
   };

   d3d12_fake_backend_set_sparse_layout(&layout);
}

/* 规范层级 1 的限制：有 mip 不是标准块尺寸整数倍的平铺资源，数组大小不能大于 1。
 * 1024×1024 11 级 RGBA8（块 128×128）按层级 1 的规则第 4 级起打包、7 个打包级；
 * 数组大小 2 时在建稀疏对象之前拒绝，原因行写出数组大小、打包级数与层级。
 * 512×512 3 级的三级都是 128 的整数倍、没有打包级，数组大小 2 仍然建成。
 * 层级 2 按层级 2 的条文判：384×384 2 级（第 1 级 192×192，不小于块尺寸、但
 * 不是整数倍）的数组在层级 2 建成、在层级 1 拒绝；1024×1024 11 级（第 4 级起
 * 小于块尺寸）的数组在层级 2 拒绝，原因行写层级 2 的条文。 */
static void
case_tier1_array_packed(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      board_reserved_texture_desc(1024u, 1024u, 11u);

   prepare();
   sink_reset();
   set_board_texture_layout();
   desc.DepthOrArraySize = 2;
   CHECK(create_reserved(&desc) == E_INVALIDARG);
   CHECK(sink_contains("reserved texture ") &&
         sink_contains("rejected: DepthOrArraySize=2 with 7 packed mip "
                       "level(s) (MipLevels=11, first packed level 4, "
                       "Width=1024 Height=1024, tile 128x128) at tiled "
                       "resources tier 1: tier 1 does not allow an array size "
                       "larger than 1 when any mip level is not a multiple of "
                       "the standard tile size"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);

   /* 数组大小 1 仍然建成。 */
   desc.DepthOrArraySize = 1;
   CHECK(create_reserved(&desc) == S_OK);
   destroy_reserved();

   /* 没有打包级的数组：这一条不拒绝。 */
   sink_reset();
   desc = board_reserved_texture_desc(512u, 512u, 3u);
   desc.DepthOrArraySize = 2;
   set_512x512_layout();
   CHECK(create_reserved(&desc) == S_OK);
   CHECK(!sink_contains("tier 1 does not allow"));
   destroy_reserved();

   /* 384×384 2 级的数组：层级 1 下第 1 级不是块尺寸整数倍，拒绝。 */
   sink_reset();
   desc = board_reserved_texture_desc(384u, 384u, 2u);
   desc.DepthOrArraySize = 2;
   set_384x384_layout();
   CHECK(create_reserved(&desc) == E_INVALIDARG);
   CHECK(sink_contains("rejected: DepthOrArraySize=2 with 1 packed mip "
                       "level(s) (MipLevels=2, first packed level 1, "
                       "Width=384 Height=384, tile 128x128) at tiled "
                       "resources tier 1: tier 1 does not allow"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);

   /* 层级 2：同一份 384×384 数组的两级都不小于块尺寸，建成。没有适配器的设备判不
    * 到层级 2，这里直接写设备的层级缓存，只核层级 2 的数组条文。 */
   force_tier(D3D12DDI_TILED_RESOURCES_TIER_2);
   sink_reset();
   CHECK(create_reserved(&desc) == S_OK);
   CHECK(!sink_contains("does not allow an array size"));
   destroy_reserved();

   /* 层级 2：1024×1024 11 级的数组第 4 级起小于块尺寸，按层级 2 的条文拒绝。 */
   sink_reset();
   desc = board_reserved_texture_desc(1024u, 1024u, 11u);
   desc.DepthOrArraySize = 2;
   set_board_texture_layout();
   CHECK(create_reserved(&desc) == E_INVALIDARG);
   CHECK(sink_contains("rejected: DepthOrArraySize=2 with 7 packed mip "
                       "level(s) (MipLevels=11, first packed level 4, "
                       "Width=1024 Height=1024, tile 128x128) at tiled "
                       "resources tier 2: tier 2 does not allow an array size "
                       "larger than 1 when any mip level is less than the "
                       "standard tile size in any dimension"));
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
   set_tier("1");
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* ---- 13. pfnGetMipPacking 对非保留资源 ----------------------------------- */

static void
case_mip_packing_not_reserved(void)
{
   uint32_t packed = 1u, tiles = 1u;

   prepare();
   core_table.pfnGetMipPacking(make_device(), (D3D12DDI_HRESOURCE){ resource_mem },
                               &packed, &tiles);
   CHECK(packed == 0u && tiles == 0u);
   CHECK(sink_contains("not a reserved resource"));
}

/* ---- 14. 接入现有路径：保留缓冲 ------------------------------------------ */

/* 最近建出的稀疏对象（假后端按建立次序给每个对象不同的 GPU 地址）。 */
static const struct d3d12_fake_backend_view_call *
last_view_call(const char *name)
{
   for (int i = d3d12_fake_backend_view_call_count() - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_view_call *rec =
         d3d12_fake_backend_view_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         return rec;
   }
   return NULL;
}

static const struct d3d12_fake_backend_cmd_call *
last_cmd_call(const char *name)
{
   for (int i = d3d12_fake_backend_cmd_call_count() - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         return rec;
   }
   return NULL;
}

static const struct d3d12_fake_backend_draw_call *
last_draw_call(const char *name)
{
   for (int i = d3d12_fake_backend_draw_call_count() - 1; i >= 0; i--) {
      const struct d3d12_fake_backend_draw_call *rec =
         d3d12_fake_backend_draw_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         return rec;
   }
   return NULL;
}

/* 一个描述符堆的私有内存。四类堆都用同一条 64 字节记录（与
 * d3d12_texture_view_test 同一取法）。 */
static HRESULT
integration_heap_create(unsigned type, unsigned count,
                        unsigned char **out_mem)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   SIZE_T bytes;
   HRESULT hr;

   *out_mem = NULL;
   memset(&desc, 0, sizeof(desc));
   desc.Type = (D3D12DDI_DESCRIPTOR_HEAP_TYPE)type;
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
integration_heap_destroy(unsigned char *mem)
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
integration_cpu_at(unsigned char *mem, uint32_t index)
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

/* 池、录制器与列表：与 d3d12_cmd_tcopy_test 同一套建法。开始录制的辅助不清假
 * 后端（保留资源的稀疏对象与块表要留着，用例在 prepare 里已清过一次）。 */
static HRESULT
integration_pool_create(void)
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
integration_recorder_create(void)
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
integration_recorder_target(void)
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
integration_list_create(void)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(list_mem, 0, sizeof(list_mem));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   args.ID = 1;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   return core_table.pfnCreateCommandList(make_device(), &args, hList, hRTList);
}

static void
integration_begin_recording(void)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;
   D3D12DDI_HCOMMANDLIST hList;

   CHECK(integration_pool_create() == S_OK);
   CHECK(integration_recorder_create() == S_OK);
   integration_recorder_target();
   CHECK(integration_list_create() == S_OK);
   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   cl_table.pfnResetCommandList(hList, &args);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   sink_reset();
}

static void
integration_end_recording(void)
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

static D3D12DDIARG_BUFFER_PLACEMENT
integration_placement(void *priv, uint64_t offset)
{
   D3D12DDIARG_BUFFER_PLACEMENT placement;

   memset(&placement, 0, sizeof(placement));
   placement.BaseAddress.UMD.hResource.pDrvPrivate = priv;
   placement.BaseAddress.UMD.Offset = offset;
   return placement;
}

/* 一个提交缓冲（先建堆、再在偏移 0 上建缓冲），与 d3d12_cmd_tcopy_test 同一形状。
 * 用来核对保留资源与普通资源的同一段录制路径交出的是堆的 VkBuffer。 */
static HRESULT
integration_committed_buffer_create(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_buf, 0, sizeof(heap_buf));
   memset(res_plain, 0, sizeof(res_plain));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 65536;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = 65536;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_buf;
   hRTHeap.handle = (void *)(uintptr_t)0x40000741u;
   hResource.pDrvPrivate = res_plain;
   return core_table.pfnCreateHeapAndResource(make_device(), &heap_desc, hHeap,
                                             hRTHeap, &desc, &board_clear_values,
                                             session, hResource);
}

static void
integration_committed_buffer_destroy(void)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_buf;
   hResource.pDrvPrivate = res_plain;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 保留缓冲接入现有路径：地址查询、分配信息、驻留与逐出、缓冲视图、两个缓冲
 * 拷贝入口、清除与屏障。末尾用一段提交缓冲的拷贝核对普通资源的同一段路径。 */
static void
case_integration_buffer(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = board_reserved_buffer_desc();
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   struct d3d12_resource *a = (struct d3d12_resource *)res_a;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HANDLE_AND_TYPE object;
   D3D12DDI_HRTPAGINGQUEUE queue;
   D3D12DDIARG_MAKERESIDENT_0001 resident;
   D3D12DDIARG_EVICT evict;
   D3D12DDIARG_OFFERRESOURCES offer;
   UINT64 fence = 1u;
   UINT wait_mask = 1u;
   void *object_a, *object_b, *object_plain;
   uint64_t offset = 1u;
   unsigned char *cbv_heap = NULL;
   const struct d3d12_fake_backend_cmd_call *cmd;
   const struct d3d12_arch_funcs *arch = dev_tile.arch_funcs;
   uint8_t packed[32];
   const uint8_t *record;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;
   D3D12DDIARG_RESOURCE_BARRIER_0022 barrier;

   prepare();
   CHECK(create_reserved_at(res_a, &desc) == S_OK);
   CHECK(create_reserved_at(res_b, &desc) == S_OK);
   object_a = d3d12_fake_backend_sparse_object(0, NULL, NULL);
   object_b = d3d12_fake_backend_sparse_object(1, NULL, NULL);
   CHECK(object_a != NULL && object_b != NULL && object_a != object_b);
   CHECK(integration_committed_buffer_create() == S_OK);
   object_plain = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)res_plain, NULL);
   CHECK(object_plain != NULL);

   /* GPU 地址：保留缓冲回答稀疏对象的地址（0x50000000 起，每个对象加 0x100000），
    * 保留纹理回答 0（D3D12 的纹理没有可用的 GPU 虚拟地址）。 */
   CHECK(core_table.pfnCheckResourceVirtualAddress(
            make_device(), (D3D12DDI_HRESOURCE){ res_a }) ==
         d3d12_resource_address(a));
   CHECK(d3d12_resource_address(a) != 0u);

   /* 后端对象：缓冲的后端缓冲就是稀疏对象、偏移 0，普通缓冲仍是堆的 VkBuffer。 */
   CHECK(d3d12_resource_backend_buffer(a, &offset) == object_a);
   CHECK(offset == 0u);
   CHECK(d3d12_resource_size(a) == 4u * 65536u);

   /* 分配信息：已建出的保留缓冲没有分配，回答 0 字节、64 KiB 对齐；描述版的缓冲
    * 与普通缓冲分不开，仍按缓冲回答。 */
   memset(&info, 0xff, sizeof(info));
   core_table.pfnCheckExistingResourceAllocationInfo(
      make_device(), (D3D12DDI_HRESOURCE){ res_a }, &info);
   CHECK(info.ResourceDataSize == 0u);
   CHECK(info.ResourceDataAlignment == D3D12_RESOURCE_PLACEMENT_ALIGNMENT);
   CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
   CHECK(sink_contains("reserved resource %p") ||
         sink_contains("has no allocation"));
   sink_reset();
   memset(&info, 0, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(make_device(), &desc, 0u, 0u, 1u,
                                             &info);
   CHECK(info.ResourceDataSize == 4u * 65536u);
   CHECK(info.ResourceDataAlignment == D3D12_RESOURCE_PLACEMENT_ALIGNMENT);

   /* 驻留与逐出：保留资源没有分配，跳过、写一行原因并返回成功，不调核心层。 */
   memset(&object, 0, sizeof(object));
   object.Type = D3D12DDI_HT_0012_RESOURCE;
   object.Handle = res_a;
   memset(&queue, 0, sizeof(queue));
   queue.handle = (void *)0x5041u;
   memset(&resident, 0, sizeof(resident));
   resident.NumAdapters = 1;
   resident.pRTPagingQueue = &queue;
   resident.NumObjects = 1;
   resident.pObjects = &object;
   resident.pPagingFenceValue = &fence;
   resident.WaitMask = wait_mask;
   CHECK(core_table.pfnMakeResident(make_device(), &resident) == S_OK);
   CHECK(fence == 0u && resident.WaitMask == 0u);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   CHECK(sink_contains("reserved (tiled) resource"));
   sink_reset();
   memset(&evict, 0, sizeof(evict));
   evict.NumObjects = 1;
   evict.pObjects = &object;
   CHECK(core_table.pfnEvict(make_device(), &evict) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   memset(&offer, 0, sizeof(offer));
   offer.NumObjects = 1;
   offer.pObjects = &object;
   offer.Priority = D3DDDI_OFFER_PRIORITY_LOW;
   CHECK(core_table.pfnOfferResources(make_device(), &offer) == S_OK);
   CHECK(d3d12_fake_rt_residency_count(&rt) == 0);

   /* 收回：没有分配可收回，丢弃结果写假、栅栏值与等待位写 0。 */
   {
      D3D12DDIARG_RECLAIMRESOURCES_0001 reclaim;
      BOOL discarded = TRUE;
      UINT64 reclaim_fence = 1u;

      memset(&reclaim, 0, sizeof(reclaim));
      reclaim.NumAdapters = 1;
      reclaim.pRTPagingQueue = &queue;
      reclaim.NumObjects = 1;
      reclaim.pObjects = &object;
      reclaim.pDiscarded = &discarded;
      reclaim.pPagingFenceValue = &reclaim_fence;
      CHECK(core_table.pfnReclaimResources(make_device(), &reclaim) == S_OK);
      CHECK(discarded == FALSE);
      CHECK(reclaim_fence == 0u);
      CHECK(d3d12_fake_rt_residency_count(&rt) == 0);
   }

   /* 缓冲视图：原始 SRV 与原始 UAV 的硬件描述符用稀疏对象的地址编码。 */
   CHECK(integration_heap_create(
            (unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2,
            &cbv_heap) == S_OK);
   memset(&srv, 0, sizeof(srv));
   srv.hDrvResource.pDrvPrivate = res_a;
   srv.Format = DXGI_FORMAT_R32_TYPELESS;
   srv.ResourceDimension = D3D12DDI_RD_BUFFER;
   srv.Shader4ComponentMapping = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY;
   srv.Buffer.FirstElement = 0u;
   srv.Buffer.NumElements = 4u;
   srv.Buffer.Flags = D3D12DDI_BUFFER_SRV_FLAG_RAW;
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                         integration_cpu_at(cbv_heap, 0u));
   CHECK(arch != NULL && arch->pack_buffer != NULL);
   memset(packed, 0, sizeof(packed));
   arch->pack_buffer(d3d12_resource_address(a), 4u * 4u, packed);
   record = (const uint8_t *)(uintptr_t)integration_cpu_at(cbv_heap, 0u).ptr;
   CHECK(memcmp(record, packed, 32u) == 0);
   memset(&uav, 0, sizeof(uav));
   uav.hDrvResource.pDrvPrivate = res_a;
   uav.Format = DXGI_FORMAT_R32_TYPELESS;
   uav.ResourceDimension = D3D12DDI_RD_BUFFER;
   uav.Buffer.FirstElement = 0u;
   uav.Buffer.NumElements = 4u;
   uav.Buffer.Flags = D3D12DDI_BUFFER_UAV_FLAG_RAW;
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                          integration_cpu_at(cbv_heap, 1u));

   /* 两个拷贝入口：CopyBufferRegion 与 ResourceCopy（保留缓冲与提交缓冲各运行
    * 一段），交到后端的是稀疏对象或堆的 VkBuffer。 */
   integration_begin_recording();
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   cl_table.pfnCopyBufferRegion(hList, integration_placement(res_a, 4096u),
                                integration_placement(res_b, 8192u), 4096u);
   cmd = last_cmd_call("cmd:copy_buffer");
   CHECK(cmd != NULL && cmd->dst_buffer == object_a &&
         cmd->src_buffer == object_b);
   CHECK(cmd != NULL && cmd->dst_offset == 4096u && cmd->src_offset == 8192u &&
         cmd->size == 4096u);
   cl_table.pfnResourceCopy(hList, (D3D12DDI_HRESOURCE){ res_a },
                            (D3D12DDI_HRESOURCE){ res_b });
   cmd = last_cmd_call("cmd:copy_buffer");
   CHECK(cmd != NULL && cmd->dst_buffer == object_a &&
         cmd->src_buffer == object_b);
   CHECK(cmd != NULL && cmd->dst_offset == 0u && cmd->src_offset == 0u &&
         cmd->size == 200000u);
   cl_table.pfnResourceCopy(hList, (D3D12DDI_HRESOURCE){ res_a },
                            (D3D12DDI_HRESOURCE){ res_plain });
   cmd = last_cmd_call("cmd:copy_buffer");
   CHECK(cmd != NULL && cmd->dst_buffer == object_a &&
         cmd->src_buffer == object_plain);
   CHECK(cmd != NULL && cmd->size == 65536u);

   /* 清除：原始 UAV 的整视图清除按缓冲填充录到稀疏对象上。 */
   {
      const uint32_t values[4] = { 0x11111111u, 0u, 0u, 0u };

      cl_table.pfnClearUnorderedAccessViewUint(
         hList, (D3D12DDI_GPU_DESCRIPTOR_HANDLE){ 0 },
         integration_cpu_at(cbv_heap, 1u), (D3D12DDI_HRESOURCE){ res_a },
         values, 0u, NULL);
   }
   cmd = last_cmd_call("cmd:fill_buffer");
   CHECK(cmd != NULL && cmd->dst_buffer == object_a && cmd->offset == 0u);
   CHECK(cmd != NULL && cmd->value == 0x11111111u);

   /* 屏障：保留缓冲的转换不读堆，仍然收下、不调后端。 */
   memset(&barrier, 0, sizeof(barrier));
   barrier.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
   barrier.Transition.hResource.pDrvPrivate = res_a;
   barrier.Transition.Subresource = 0u;
   barrier.Transition.StateBefore = D3D12DDI_RESOURCE_STATE_COPY_DEST;
   barrier.Transition.StateAfter = D3D12DDI_RESOURCE_STATE_COMMON;
   cl_table.pfnResourceBarrier(hList, 1u, &barrier);
   CHECK(last_cmd_call("cmd:barrier") != NULL);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   integration_end_recording();

   integration_heap_destroy(cbv_heap);
   integration_committed_buffer_destroy();
   destroy_reserved_at(res_b);
   destroy_reserved_at(res_a);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* 保留纹理接入现有路径：四种视图、两个纹理拷贝入口、整张清除、解析的拒绝、
 * 分配信息与销毁时先拆视图。提交纹理的视图沿用同一条路径（texture_view 的单测
 * 已覆盖，这里核对保留纹理记录下的是稀疏图像）。 */
static void
case_integration_texture(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 color =
      board_reserved_texture_desc(512u, 512u, 3u);
   D3D12DDIARG_CREATERESOURCE_0109 depth =
      board_reserved_texture_desc(512u, 512u, 1u);
   struct d3d12_resource *a = (struct d3d12_resource *)res_a;
   struct d3d12_resource *b = (struct d3d12_resource *)res_b;
   struct d3d12_resource *ds = (struct d3d12_resource *)res_ds;
   D3D12DDI_HCOMMANDLIST hList;
   D3D12DDI_HRESOURCE hA = { res_a }, hB = { res_b };
   D3D12DDIARG_BUFFER_PLACEMENT dst_p, src_p;
   D3D12DDIARG_PLACED_RESOURCE dst_placed, src_placed;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 rtv;
   D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW dsv;
   D3D12DDIARG_RESOURCE_BARRIER_0022 barrier;
   unsigned char *srv_heap = NULL;
   unsigned char *rtv_heap = NULL;
   unsigned char *dsv_heap = NULL;
   const struct d3d12_fake_backend_view_call *view;
   const struct d3d12_fake_backend_draw_call *draw;
   void *object_a, *object_b, *object_ds;
   unsigned views_before, destroyed_before;
   int count;
   uint32_t i;

   prepare();
   set_512x512_layout();
   color.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x91u; /* RT | UAV | SIMULTANEOUS */
   CHECK(create_reserved_at(res_a, &color) == S_OK);
   color.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x10u;
   CHECK(create_reserved_at(res_b, &color) == S_OK);

   /* 单级深度纹理：假后端把 mip 尾从第 1 级起、大小 0（与 1 级链一致）。 */
   {
      struct d3d12_sparse_image_layout layout = {
         .granularity_width = 128,
         .granularity_height = 128,
         .granularity_depth = 1,
         .standard = true,
         .single_miptail = false,
         .mip_tail_first_lod = 1u,
         .mip_tail_offset = 16u * 65536u,
         .mip_tail_size = 0u,
         .mip_tail_stride = 0u,
         .packed_tiles_per_slice = 0u,
      };

      d3d12_fake_backend_set_sparse_layout(&layout);
   }
   depth.ResourceType = D3D12DDI_RT_TEXTURE2D;
   depth.Format = DXGI_FORMAT_D32_FLOAT;
   depth.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x2u; /* DEPTH_STENCIL */
   CHECK(create_reserved_at(res_ds, &depth) == S_OK);
   object_a = d3d12_fake_backend_sparse_object(0, NULL, NULL);
   object_b = d3d12_fake_backend_sparse_object(1, NULL, NULL);
   object_ds = d3d12_fake_backend_sparse_object(2, NULL, NULL);
   CHECK(object_a != NULL && object_b != NULL && object_ds != NULL);
   CHECK(object_a != object_b && object_a != object_ds);

   /* 保留纹理的稀疏对象放在图像字段里，视图表按它初始化；地址查询回答 0。 */
   CHECK(a->texture.image == object_a);
   CHECK(b->texture.image == object_b);
   CHECK(ds->texture.image == object_ds);
   CHECK(d3d12_texture_view_count(&a->texture.views) == 0u);
   CHECK(core_table.pfnCheckResourceVirtualAddress(make_device(), hA) == 0u);

   /* 分配信息：描述带 64 KiB 平铺布局（分配信息入口的入参，开发板实测）时回答
    * 0 字节、64 KiB 对齐；已建出的保留纹理同样回答 0。 */
   color.Layout = D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
   memset(&info, 0xff, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(make_device(), &color, 0u, 0u, 1u,
                                             &info);
   CHECK(info.ResourceDataSize == 0u);
   CHECK(info.ResourceDataAlignment == D3D12_RESOURCE_PLACEMENT_ALIGNMENT);
   CHECK(info.Layout == D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE);
   CHECK(sink_contains("reserved (tiled) texture desc"));
   sink_reset();
   memset(&info, 0xff, sizeof(info));
   core_table.pfnCheckExistingResourceAllocationInfo(make_device(), hA, &info);
   CHECK(info.ResourceDataSize == 0u);
   CHECK(info.ResourceDataAlignment == D3D12_RESOURCE_PLACEMENT_ALIGNMENT);
   CHECK(sink_contains("has no allocation"));

   /* 四种视图：SRV、UAV、RTV、DSV。每次建视图交到后端表的图像都是稀疏对象。 */
   CHECK(integration_heap_create(
            (unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2,
            &srv_heap) == S_OK);
   CHECK(integration_heap_create(
            (unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 1, &rtv_heap) == S_OK);
   CHECK(integration_heap_create(
            (unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV, 1, &dsv_heap) == S_OK);
   memset(&srv, 0, sizeof(srv));
   srv.hDrvResource.pDrvPrivate = res_a;
   srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   srv.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   srv.Shader4ComponentMapping = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY;
   srv.Tex2D.MostDetailedMip = 0u;
   srv.Tex2D.FirstArraySlice = 0u;
   srv.Tex2D.MipLevels = 3u;
   srv.Tex2D.ArraySize = 1u;
   srv.Tex2D.PlaneSlice = 0u;
   core_table.pfnCreateShaderResourceView(make_device(), &srv,
                                         integration_cpu_at(srv_heap, 0u));
   view = last_view_call("view:create");
   CHECK(view != NULL && view->image == object_a);
   memset(&uav, 0, sizeof(uav));
   uav.hDrvResource.pDrvPrivate = res_a;
   uav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   uav.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   uav.Tex2D.MipSlice = 0u;
   uav.Tex2D.FirstArraySlice = 0u;
   uav.Tex2D.ArraySize = 1u;
   uav.Tex2D.PlaneSlice = 0u;
   core_table.pfnCreateUnorderedAccessView(make_device(), &uav,
                                          integration_cpu_at(srv_heap, 1u));
   view = last_view_call("view:create");
   CHECK(view != NULL && view->image == object_a);
   memset(&rtv, 0, sizeof(rtv));
   rtv.hDrvResource.pDrvPrivate = res_a;
   rtv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   rtv.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   rtv.Tex2D.MipSlice = 0u;
   rtv.Tex2D.FirstArraySlice = 0u;
   rtv.Tex2D.ArraySize = 1u;
   rtv.Tex2D.PlaneSlice = 0u;
   core_table.pfnCreateRenderTargetView(make_device(), &rtv,
                                       integration_cpu_at(rtv_heap, 0u));
   view = last_view_call("view:create");
   CHECK(view != NULL && view->image == object_a);
   memset(&dsv, 0, sizeof(dsv));
   dsv.hDrvResource.pDrvPrivate = res_ds;
   dsv.Format = DXGI_FORMAT_D32_FLOAT;
   dsv.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   dsv.Flags = D3D12DDI_CREATE_DSV_FLAG_NONE;
   dsv.Tex2D.MipSlice = 0u;
   dsv.Tex2D.FirstArraySlice = 0u;
   dsv.Tex2D.ArraySize = 1u;
   core_table.pfnCreateDepthStencilView(make_device(), &dsv,
                                       integration_cpu_at(dsv_heap, 0u));
   view = last_view_call("view:create");
   CHECK(view != NULL && view->image == object_ds);
   CHECK(d3d12_texture_view_count(&a->texture.views) == 3u);

   /* 两个纹理拷贝入口：两端都是稀疏图像。 */
   integration_begin_recording();
   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = list_mem;
   cl_table.pfnResourceCopy(hList, hB, hA);
   draw = last_draw_call("draw:copy_image");
   CHECK(draw != NULL && draw->copy_src_image == object_a &&
         draw->copy_dst_image == object_b);
   memset(&dst_p, 0, sizeof(dst_p));
   memset(&src_p, 0, sizeof(src_p));
   dst_p.BaseAddress.UMD.hResource.pDrvPrivate = res_b;
   dst_p.BaseAddress.UMD.Offset = 0u;
   src_p.BaseAddress.UMD.hResource.pDrvPrivate = res_a;
   src_p.BaseAddress.UMD.Offset = 0u;
   memset(&dst_placed, 0, sizeof(dst_placed));
   memset(&src_placed, 0, sizeof(src_placed));
   dst_placed.Layout = (D3D12DDI_RESOURCE_LAYOUT)D3D12DDI_RL_SELECT_SUBRESOURCE;
   src_placed.Layout = (D3D12DDI_RESOURCE_LAYOUT)D3D12DDI_RL_SELECT_SUBRESOURCE;
   cl_table.pfnCopyTextureRegion(hList, &dst_p, dst_placed, 0u, 0u, 0u, &src_p,
                                 src_placed, NULL);
   draw = last_draw_call("draw:copy_image");
   CHECK(draw != NULL && draw->copy_src_image == object_a &&
         draw->copy_dst_image == object_b);

   /* 整张 UAV 清除：交到后端的图像是稀疏对象。 */
   {
      const uint32_t values[4] = { 5u, 6u, 7u, 8u };

      cl_table.pfnClearUnorderedAccessViewUint(
         hList, (D3D12DDI_GPU_DESCRIPTOR_HANDLE){ 0 },
         integration_cpu_at(srv_heap, 1u), hA, values, 0u, NULL);
   }
   draw = last_draw_call("draw:clear_color_image");
   CHECK(draw != NULL && draw->clear_image == object_a);

   /* 丢弃：整资源丢弃按 RTV 的视图换算走同一组路径；保留纹理子资源个数已按
    * 描述填好，入口收下、不写范围越界的原因。整视图丢弃记为待清，本条不要求
    * 后端立刻录到清除。 */
   CHECK(a->texture.subresource_count == 3u);
   {
      cl_table.pfnDiscardResource(hList, hA, NULL);
      CHECK(!sink_contains("discard subresource range"));
      CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)list_mem) ==
            D3D12_CMD_LIST_STATE_RECORDING);
      /* 整资源丢弃为三个子资源各造一条视图记录：第 0 级命中 RTV 的缓存，第 1、2
       * 级各建一个新视图。 */
      CHECK(d3d12_texture_view_count(&a->texture.views) == 5u);
   }

   /* 解析：保留纹理不能作多重采样源（稀疏 4 倍采样无法创建），入口写原因跳过，
    * 不录解析命令（公共解析可能已兑现待清，已有别的绘制记录）。 */
   cl_table.pfnResourceResolveSubresource(hList, hA, 0u, hB, 0u,
                                          DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(last_draw_call("draw:resolve_image") == NULL);
   CHECK(sink_contains("samples=1"));

   /* 屏障：转换仍然收下，不调后端。 */
   memset(&barrier, 0, sizeof(barrier));
   barrier.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
   barrier.Transition.hResource.pDrvPrivate = res_a;
   barrier.Transition.Subresource = 0u;
   barrier.Transition.StateBefore = D3D12DDI_RESOURCE_STATE_COPY_DEST;
   barrier.Transition.StateAfter = D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
   cl_table.pfnResourceBarrier(hList, 1u, &barrier);
   CHECK(last_cmd_call("cmd:barrier") != NULL);
   integration_end_recording();

   /* 销毁保留纹理：先拆表里的三个视图，再拆稀疏图像。 */
   views_before = d3d12_fake_backend_view_call_count();
   destroyed_before = 0;
   for (i = 0; i < views_before; i++) {
      const struct d3d12_fake_backend_view_call *rec =
         d3d12_fake_backend_view_call(i);

      if (rec != NULL && strcmp(rec->name, "view:destroy") == 0)
         destroyed_before++;
   }
   destroy_reserved_at(res_a);
   count = d3d12_fake_backend_view_call_count();
   {
      unsigned destroyed_after = 0u;

      for (i = 0; i < (unsigned)count; i++) {
         const struct d3d12_fake_backend_view_call *rec =
            d3d12_fake_backend_view_call(i);

         if (rec != NULL && strcmp(rec->name, "view:destroy") == 0)
            destroyed_after++;
      }
      CHECK(destroyed_after == destroyed_before + 5u);
   }
   integration_heap_destroy(dsv_heap);
   integration_heap_destroy(rtv_heap);
   integration_heap_destroy(srv_heap);
   destroy_reserved_at(res_ds);
   destroy_reserved_at(res_b);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* ---- 15. 零页清零按本批写入记录判（层级 2） ------------------------------- */

/* 第二张命令列表与一个遮挡查询堆的私有内存。 */
static uint64_t list2_mem[320];
static uint64_t res_c[96];
static uint64_t qheap_mem[64];

static D3D12DDI_HCOMMANDLIST
zc_list(uint64_t *mem)
{
   D3D12DDI_HCOMMANDLIST hList;

   memset(&hList, 0, sizeof(hList));
   hList.pDrvPrivate = mem;
   return hList;
}

static HRESULT
zc_list_create(uint64_t *mem, UINT64 id)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(mem, 0, sizeof(list_mem));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   args.ID = id;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   return core_table.pfnCreateCommandList(make_device(), &args, zc_list(mem),
                                          hRTList);
}

static void
zc_list_reset(uint64_t *mem)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   cl_table.pfnResetCommandList(zc_list(mem), &args);
   CHECK(d3d12_cmd_list_state((struct d3d12_cmd_list *)mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
}

static void
zc_list_close(uint64_t *mem)
{
   cl_table.pfnCloseCommandList(zc_list(mem));
   CHECK(((const struct d3d12_queue_submittable *)mem)->closed);
}

static uint32_t
zc_recorded(uint64_t *mem)
{
   return ((const struct d3d12_queue_submittable *)mem)->reserved_write_count;
}

/* 在 queue_q 上交一批真实的命令列表，回这一批之后填回 0 的零页份数。假后端的命令
 * 调用记录只存前 D3D12_FAKE_BACKEND_CMD_CALLS 条（之后只计数），因此份数取两处：
 * 份数按驱动的结论行"<n> reserved resource(s): 64 KiB zero page filled with 0
 * after the batch"读出；记录区内的每条 cmd:fill_buffer 核对偏移 0、长度 64 KiB、
 * 值 0，这一批的命令全在记录区内时再核对条数与份数相同。 */
static int
zc_execute(uint64_t *const *lists, UINT count)
{
   static const char line[] =
      " reserved resource(s): 64 KiB zero page filled with 0 after the batch";
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HCOMMANDLIST handles[2];
   int mark = d3d12_fake_backend_cmd_call_count();
   int recorded_fills = 0, fills = 0;
   const char *p, *q;

   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_q;
   for (UINT i = 0; i < count && i < 2u; i++)
      handles[i] = zc_list(lists[i]);
   sink_reset();
   queue_table.pfnExecuteCommandLists(hQueue, count, handles);
   for (int i = mark; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (c == NULL || strcmp(c->name, "cmd:fill_buffer") != 0)
         continue;
      CHECK(c->offset == 0u && c->size == 65536u && c->value == 0u);
      recorded_fills++;
   }
   p = strstr(sink_buf, line);
   if (p != NULL) {
      for (q = p; q > sink_buf && q[-1] >= '0' && q[-1] <= '9'; q--)
         ;
      fills = atoi(q);
   }
   if (d3d12_fake_backend_cmd_call_count() <= D3D12_FAKE_BACKEND_CMD_CALLS)
      CHECK(recorded_fills == fills);
   return fills;
}

static void
zc_copy_buffer(uint64_t *list, void *dst, uint64_t dst_offset, void *src)
{
   cl_table.pfnCopyBufferRegion(zc_list(list),
                                integration_placement(dst, dst_offset),
                                integration_placement(src, 0u), 4096u);
}

/* 选中的资源 = 带可写标志的资源 ∪ 本批各列表录制时记下的写目的，再按"有 NULL 块、
 * 整份绑定已执行"过滤。输入取开发板实测的保留缓冲（Width=200000 Layout=1，Flags
 * 换成 0x10 即不带三种标志；带 UAV 的一份保持 0x90）与 512×512 3 级保留纹理
 * （Flags=0x10）。层级 2 直接写设备的层级缓存（单测设备判不到层级 2）。 */
static void
case_zero_clear_recorded_writes(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 buf = board_reserved_buffer_desc();
   D3D12DDIARG_CREATERESOURCE_0109 tex =
      board_reserved_texture_desc(512u, 512u, 3u);
   D3D12DDIARG_CREATE_QUERY_HEAP_0001 heap_args;
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT footprint;
   D3D12DDIARG_BUFFER_PLACEMENT dst_p, src_p;
   D3D12DDIARG_PLACED_RESOURCE dst_placed, src_placed;
   D3D12DDI_HQUERYHEAP hQuery;
   uint64_t *one[1] = { list_mem };
   uint64_t *two[2] = { list_mem, list2_mem };

   prepare();
   set_512x512_layout();
   buf.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x10u;
   CHECK(create_reserved_at(res_a, &buf) == S_OK);
   CHECK(create_reserved_at(res_b, &tex) == S_OK);
   CHECK(integration_committed_buffer_create() == S_OK);
   CHECK(queue_create_at(queue_q, (void *)(uintptr_t)0x5171u) == S_OK);
   CHECK(integration_pool_create() == S_OK);
   CHECK(integration_recorder_create() == S_OK);
   integration_recorder_target();
   CHECK(zc_list_create(list_mem, 1u) == S_OK);
   CHECK(zc_list_create(list2_mem, 2u) == S_OK);
   force_tier(D3D12DDI_TILED_RESOURCES_TIER_2);

   /* 第一批执行两份资源的整份零页绑定：都不带可写标志、这一批也没有写到，
    * 不填。 */
   zc_list_reset(list_mem);
   zc_list_close(list_mem);
   CHECK(zc_execute(one, 1u) == 0);

   /* 1. CopyBufferRegion 写保留缓冲的块 1（块 1 为 NULL）：记下一份，交出之后
    *    它的零页收到一次 64 KiB 填 0。 */
   zc_list_reset(list_mem);
   zc_copy_buffer(list_mem, res_a, 65536u, res_plain);
   CHECK(zc_recorded(list_mem) == 1u);
   zc_list_close(list_mem);
   CHECK(zc_execute(one, 1u) == 1);

   /* 2. 同一份资源只作拷贝源：不记、不填。 */
   zc_list_reset(list_mem);
   zc_copy_buffer(list_mem, res_plain, 0u, res_a);
   CHECK(zc_recorded(list_mem) == 0u);
   zc_list_close(list_mem);
   CHECK(zc_execute(one, 1u) == 0);

   /* 3. 同一批两张列表都写它（第二张写两次，列表内只记一次）：只填一次。 */
   zc_list_reset(list_mem);
   zc_copy_buffer(list_mem, res_a, 0u, res_plain);
   zc_list_close(list_mem);
   zc_list_reset(list2_mem);
   zc_copy_buffer(list2_mem, res_a, 0u, res_plain);
   zc_copy_buffer(list2_mem, res_a, 65536u, res_plain);
   CHECK(zc_recorded(list2_mem) == 1u);
   zc_list_close(list2_mem);
   CHECK(zc_execute(two, 2u) == 1);

   /* 4. CopyTextureRegion 从提交缓冲的足迹（128×128 R8G8B8A8，行距 512）写保留
    *    纹理的子资源 0：记下纹理，交出之后填一次。 */
   zc_list_reset(list_mem);
   memset(&footprint, 0, sizeof(footprint));
   footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   footprint.PhysicalWidth = 128u;
   footprint.PhysicalHeight = 128u;
   footprint.PhysicalDepth = 1u;
   footprint.Pitch = 512u;
   footprint.SlicePitch = 65536u;
   dst_p = integration_placement(res_b, 0u);
   src_p = integration_placement(res_plain, 0u);
   memset(&dst_placed, 0, sizeof(dst_placed));
   memset(&src_placed, 0, sizeof(src_placed));
   dst_placed.Layout = (D3D12DDI_RESOURCE_LAYOUT)D3D12DDI_RL_SELECT_SUBRESOURCE;
   src_placed.Layout =
      (D3D12DDI_RESOURCE_LAYOUT)D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED;
   src_placed.pLayout = &footprint;
   cl_table.pfnCopyTextureRegion(zc_list(list_mem), &dst_p, dst_placed, 0u, 0u,
                                 0u, &src_p, src_placed, NULL);
   CHECK(zc_recorded(list_mem) == 1u);
   CHECK(((const struct d3d12_queue_submittable *)list_mem)->reserved_writes[0] ==
         (const struct d3d12_resource *)res_b);
   zc_list_close(list_mem);
   CHECK(zc_execute(one, 1u) == 1);

   /* 5. ResolveQueryData 把 4 项遮挡结果（一项 8 字节）写进保留缓冲：记下缓冲，
    *    交出之后填一次。 */
   memset(qheap_mem, 0, sizeof(qheap_mem));
   memset(&heap_args, 0, sizeof(heap_args));
   heap_args.Type = D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION;
   heap_args.Count = 4;
   memset(&hQuery, 0, sizeof(hQuery));
   hQuery.pDrvPrivate = qheap_mem;
   CHECK(core_table.pfnCreateQueryHeap(make_device(), &heap_args, hQuery) ==
         S_OK);
   zc_list_reset(list_mem);
   cl_table.pfnResolveQueryData(zc_list(list_mem), hQuery,
                                D3D12DDI_QUERY_TYPE_OCCLUSION, 0u, 4u,
                                (D3D12DDI_HRESOURCE){ res_a }, 0u);
   CHECK(last_cmd_call("cmd:copy_buffer") != NULL);
   CHECK(zc_recorded(list_mem) == 1u);
   zc_list_close(list_mem);
   CHECK(zc_execute(one, 1u) == 1);

   /* 6. 带 UAV 标志（开发板实测 Flags=0x90）的保留缓冲没有被录制写：按标志照旧
    *    清；不带标志、本批没有写到的 res_a 不清。 */
   buf.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x90u;
   memset(res_c, 0, sizeof(res_c));
   CHECK(create_reserved_at(res_c, &buf) == S_OK);
   zc_list_reset(list_mem);
   zc_list_close(list_mem);
   CHECK(zc_execute(one, 1u) == 1);
   destroy_reserved_at(res_c);

   /* 7. 层级 1：录制时不记，交出之后不清。 */
   force_tier(D3D12DDI_TILED_RESOURCES_TIER_1);
   zc_list_reset(list_mem);
   zc_copy_buffer(list_mem, res_a, 65536u, res_plain);
   CHECK(zc_recorded(list_mem) == 0u);
   zc_list_close(list_mem);
   CHECK(zc_execute(one, 1u) == 0);

   core_table.pfnDestroyQueryHeap(make_device(), hQuery);
   core_table.pfnDestroyCommandList(make_device(), zc_list(list2_mem));
   integration_end_recording();
   integration_committed_buffer_destroy();
   destroy_reserved_at(res_b);
   destroy_reserved_at(res_a);
   queue_destroy_at(queue_q);
   set_tier("1");
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* ---- 10. 按地址写的两个入口：立即写入与流输出 ---------------------------- */

/* 一次立即写入：一个参数、一个模式。 */
static void
wr_write(uint64_t *list, uint64_t dst, uint32_t value,
         D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 mode)
{
   D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 param;

   memset(&param, 0, sizeof(param));
   param.Dst = dst;
   param.Value = value;
   cl_table.pfnWriteBufferImmediate(zc_list(list), 1u, &param, &mode);
}

/* 一个捕获窗口视图设到槽 0。 */
static void
wr_so_set(uint64_t *list, uint64_t location, uint64_t size, uint64_t filled)
{
   D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW view;

   memset(&view, 0, sizeof(view));
   view.BufferLocation = location;
   view.SizeInBytes = size;
   view.BufferFilledSizeLocation = filled;
   cl_table.pfnSOSetTargets(zc_list(list), 0u, 1u, &view);
}

static const struct d3d12_cmd_so_slot *
wr_so_slot0(uint64_t *list)
{
   const struct d3d12_cmd_so_state *state =
      d3d12_cmd_list_so_state_rw(zc_list(list), NULL);

   return state != NULL ? &state->slots[0] : NULL;
}

/* 输入：开发板实测的保留缓冲（Width=200000 Layout=1，Flags 换成 0x10，不带三种
 * 可写标志：写记录是零页清零的唯一来源），4 块、资源大小 0x40000；一个 64 KiB 的
 * 提交缓冲作"在堆里"的一方。层级 2 直接写设备的层级缓存。 */
static void
case_write_by_address(void)
{
   static const struct {
      uint64_t offset;
      uint32_t value;
      D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 mode;
   } writes[] = {
      { 0x0u, 0x12345678u, D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT },
      { 0xFFFCu, 0x9ABCDEF0u, D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_IN },
      { 0x10000u, 0x0BADF00Du, D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT },
   };
   D3D12DDIARG_CREATERESOURCE_0109 buf = board_reserved_buffer_desc();
   const struct d3d12_resource *ra = (const struct d3d12_resource *)res_a;
   const struct d3d12_resource *rp = (const struct d3d12_resource *)res_plain;
   const struct d3d12_fake_backend_cmd_call *cmd;
   const struct d3d12_cmd_so_slot *slot;
   const struct d3d12_resource *found = NULL;
   void *object_a, *plain_buffer, *buffer;
   uint64_t addr_a, addr_p, offset, size;
   uint64_t plain_base = 0;
   unsigned entries_before;

   prepare();
   entries_before = d3d12_va_map_entry_count(&dev_tile.va_map);
   buf.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x10u;
   CHECK(create_reserved_at(res_a, &buf) == S_OK);
   object_a = d3d12_fake_backend_sparse_object(0, NULL, NULL);
   addr_a = d3d12_resource_address(ra);
   CHECK(d3d12_resource_size(ra) == 0x40000u);

   /* 登记：区间是 [地址, 地址 + 资源大小)，命中时交出稀疏缓冲与资源本身；末字节
    * 加一不再命中这份资源。 */
   CHECK(d3d12_va_map_entry_count(&dev_tile.va_map) == entries_before + 1u);
   CHECK(d3d12_va_map_lookup_reserved(&dev_tile.va_map, addr_a + 0x3FFFFu,
                                      &buffer, &offset, &size, &found));
   CHECK(buffer == object_a && offset == 0x3FFFFu && size == 0x40000u &&
         found == ra);
   CHECK(!d3d12_va_map_lookup_reserved(&dev_tile.va_map, addr_a + 0x40000u,
                                       &buffer, &offset, &size, &found) ||
         found != ra);

   CHECK(integration_committed_buffer_create() == S_OK);
   plain_buffer = d3d12_resource_backend_buffer(rp, &plain_base);
   addr_p = d3d12_resource_address(rp);
   CHECK(plain_buffer != NULL);
   CHECK(queue_create_at(queue_q, (void *)(uintptr_t)0x5181u) == S_OK);
   CHECK(integration_pool_create() == S_OK);
   CHECK(integration_recorder_create() == S_OK);
   integration_recorder_target();
   CHECK(zc_list_create(list_mem, 1u) == S_OK);
   force_tier(D3D12DDI_TILED_RESOURCES_TIER_2);

   /* 1. 立即写入：三个偏移、三种模式。每次录到的是稀疏缓冲与这个偏移；写记录
    *    只含这份资源一次。 */
   zc_list_reset(list_mem);
   sink_reset();
   for (unsigned i = 0; i < sizeof(writes) / sizeof(writes[0]); i++) {
      wr_write(list_mem, addr_a + writes[i].offset, writes[i].value,
               writes[i].mode);
      cmd = last_cmd_call("cmd:update_buffer");
      CHECK(cmd != NULL && cmd->dst_buffer == object_a &&
            cmd->offset == writes[i].offset && cmd->size == 4u &&
            cmd->data_copy_bytes == 4u &&
            memcmp(cmd->data_copy, &writes[i].value, 4) == 0);
      CHECK(zc_recorded(list_mem) == 1u);
   }
   CHECK(((const struct d3d12_queue_submittable *)list_mem)->reserved_writes[0] ==
         ra);
   CHECK(!sink_contains("is not inside any created buffer"));

   /* 2. 目的越过资源末尾（偏移 0x40000）：按原有原因行跳过，不录、不另记。 */
   {
      int calls = d3d12_fake_backend_cmd_call_count();

      wr_write(list_mem, addr_a + 0x40000u, 1u,
               D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT);
      CHECK(d3d12_fake_backend_cmd_call_count() == calls);
      CHECK(sink_contains("is not inside any created buffer, the parameter is "
                          "skipped"));
      CHECK(zc_recorded(list_mem) == 1u);
   }
   zc_list_close(list_mem);

   /* 3. 写到堆里的提交缓冲：照写，不记。 */
   zc_list_reset(list_mem);
   wr_write(list_mem, addr_p + 8u, 7u, D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT);
   cmd = last_cmd_call("cmd:update_buffer");
   CHECK(cmd != NULL && cmd->dst_buffer == plain_buffer &&
         cmd->offset == plain_base + 8u);
   CHECK(zc_recorded(list_mem) == 0u);
   zc_list_close(list_mem);

   /* 4. 流输出：窗口与填充大小都在保留缓冲里——槽绑稀疏缓冲，写记录一次。 */
   zc_list_reset(list_mem);
   wr_so_set(list_mem, addr_a, 0x10000u, addr_a + 0x20000u);
   slot = wr_so_slot0(list_mem);
   CHECK(slot != NULL && slot->buffer == object_a && slot->offset == 0u &&
         slot->size == 0x10000u && slot->counter == object_a &&
         slot->counter_offset == 0x20000u);
   CHECK(zc_recorded(list_mem) == 1u);
   zc_list_close(list_mem);

   /* 5. 只有窗口在保留缓冲里、填充大小在堆里：记一次。 */
   zc_list_reset(list_mem);
   wr_so_set(list_mem, addr_a + 0x10000u, 0x100u, addr_p);
   slot = wr_so_slot0(list_mem);
   CHECK(slot != NULL && slot->buffer == object_a &&
         slot->offset == 0x10000u && slot->size == 0x100u &&
         slot->counter == plain_buffer && slot->counter_offset == plain_base);
   CHECK(zc_recorded(list_mem) == 1u);
   zc_list_close(list_mem);

   /* 6. 只有填充大小在保留缓冲里、窗口在堆里：记一次。 */
   zc_list_reset(list_mem);
   wr_so_set(list_mem, addr_p, 0x100u, addr_a + 0x30000u);
   slot = wr_so_slot0(list_mem);
   CHECK(slot != NULL && slot->buffer == plain_buffer &&
         slot->offset == plain_base && slot->counter == object_a &&
         slot->counter_offset == 0x30000u);
   CHECK(zc_recorded(list_mem) == 1u);
   zc_list_close(list_mem);

   /* 7. 都在堆里：不记。 */
   zc_list_reset(list_mem);
   wr_so_set(list_mem, addr_p, 0x100u, addr_p + 0x1000u);
   slot = wr_so_slot0(list_mem);
   CHECK(slot != NULL && slot->buffer == plain_buffer &&
         slot->counter == plain_buffer);
   CHECK(zc_recorded(list_mem) == 0u);

   /* 8. SizeInBytes 为 0 的视图（解绑）：槽未绑定，不记。 */
   wr_so_set(list_mem, addr_a, 0u, addr_a + 0x20000u);
   slot = wr_so_slot0(list_mem);
   CHECK(slot != NULL && slot->buffer == NULL && slot->counter == NULL);
   CHECK(zc_recorded(list_mem) == 0u);
   zc_list_close(list_mem);

   /* 9. 层级 1：立即写入与流输出照录，都不记。 */
   force_tier(D3D12DDI_TILED_RESOURCES_TIER_1);
   zc_list_reset(list_mem);
   wr_write(list_mem, addr_a + 0x10000u, 3u,
            D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT);
   cmd = last_cmd_call("cmd:update_buffer");
   CHECK(cmd != NULL && cmd->dst_buffer == object_a && cmd->offset == 0x10000u);
   wr_so_set(list_mem, addr_a, 0x10000u, addr_a + 0x20000u);
   slot = wr_so_slot0(list_mem);
   CHECK(slot != NULL && slot->buffer == object_a);
   CHECK(zc_recorded(list_mem) == 0u);
   zc_list_close(list_mem);

   /* 拆除：销毁之后保留缓冲的区间不再命中，表回到用例开头的条目数。 */
   integration_end_recording();
   integration_committed_buffer_destroy();
   destroy_reserved_at(res_a);
   CHECK(!d3d12_va_map_lookup_reserved(&dev_tile.va_map, addr_a, &buffer,
                                       &offset, &size, &found));
   CHECK(found == NULL);
   CHECK(d3d12_va_map_entry_count(&dev_tile.va_map) == entries_before);
   queue_destroy_at(queue_q);
   set_tier("1");
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

/* ---- 11. 视频解码列表的立即写入写保留缓冲 ---------------------------------- */

/* 一张视频解码列表建在 list_mem（与 3D 列表共用私有内存与池）并进入录制态。 */
static HRESULT
vw_list_create(void)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(list_mem, 0, sizeof(list_mem));
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE;
   args.ID = 11;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   return core_table.pfnCreateCommandList(make_device(), &args, zc_list(list_mem),
                                          hRTList);
}

static void
vw_list_reset(void)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;

   memset(&args, 0, sizeof(args));
   args.hDrvCommandRecorder.pDrvPrivate = recorder_mem;
   cl_table.pfnResetCommandList(zc_list(list_mem), &args);
}

/* 经视频列表的立即写入入口写 count 项。 */
static void
vw_write(const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *params,
         const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 *modes, UINT count)
{
   d3d12_video_aux_write_buffer_immediate(zc_list(list_mem), count, params,
                                          modes);
}

/* 录进命令缓冲的三类命令（写入、屏障、填充）；取用与结束命令缓冲不算。 */
static bool
vw_recorded(const struct d3d12_fake_backend_cmd_call *c)
{
   return c != NULL && (strcmp(c->name, "cmd:update_buffer") == 0 ||
                        strcmp(c->name, "cmd:barrier") == 0 ||
                        strcmp(c->name, "cmd:fill_buffer") == 0);
}

/* 从 mark 起录进命令缓冲的命令名字依次是 names（count 项）时回真；
 * *out_first_write 交出其中第一条 cmd:update_buffer。 */
static bool
vw_calls_are(int mark, const char *const *names, int count,
             const struct d3d12_fake_backend_cmd_call **out_first_write)
{
   int seen = 0;

   *out_first_write = NULL;
   for (int i = mark; i < d3d12_fake_backend_cmd_call_count(); i++) {
      const struct d3d12_fake_backend_cmd_call *c =
         d3d12_fake_backend_cmd_call(i);

      if (!vw_recorded(c))
         continue;
      if (seen >= count || strcmp(c->name, names[seen]) != 0)
         return false;
      if (*out_first_write == NULL && strcmp(c->name, "cmd:update_buffer") == 0)
         *out_first_write = c;
      seen++;
   }
   return seen == count;
}

static void
case_video_write_zero_clear(void)
{
   static const char *const write_and_clear[] = {
      "cmd:update_buffer", "cmd:barrier", "cmd:fill_buffer", "cmd:barrier",
   };
   static const char *const two_writes_one_clear[] = {
      "cmd:update_buffer", "cmd:update_buffer", "cmd:barrier",
      "cmd:fill_buffer",   "cmd:barrier",
   };
   static const char *const write_only[] = { "cmd:update_buffer" };
   static const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 modes[] = {
      D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT,
      D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_IN,
      D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT,
   };
   D3D12DDIARG_CREATERESOURCE_0109 buf = board_reserved_buffer_desc();
   const struct d3d12_resource *ra = (const struct d3d12_resource *)res_a;
   const struct d3d12_resource *rp = (const struct d3d12_resource *)res_plain;
   D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 params[2];
   D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 two_modes[2];
   const struct d3d12_fake_backend_cmd_call *c;
   void *object_a, *plain_buffer;
   uint64_t addr_a, addr_p, plain_base = 0;
   int mark;

   prepare();
   CHECK(d3d12_video_list_private_size() <= sizeof(list_mem));
   buf.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x10u;
   CHECK(create_reserved_at(res_a, &buf) == S_OK);
   object_a = d3d12_fake_backend_sparse_object(0, NULL, NULL);
   addr_a = d3d12_resource_address(ra);
   CHECK(integration_committed_buffer_create() == S_OK);
   plain_buffer = d3d12_resource_backend_buffer(rp, &plain_base);
   addr_p = d3d12_resource_address(rp);
   CHECK(integration_pool_create() == S_OK);
   CHECK(integration_recorder_create() == S_OK);
   integration_recorder_target();
   CHECK(vw_list_create() == S_OK);
   vw_list_reset();
   CHECK(d3d12_video_list_state((struct d3d12_video_list *)list_mem) ==
         D3D12_CMD_LIST_STATE_RECORDING);
   force_tier(D3D12DDI_TILED_RESOURCES_TIER_2);

   /* 1. 层级 2，三种模式各写块 1（NULL 块）偏移 0x40 一次：写入之后屏障、零页填
    *    0、屏障。MARKER_OUT 另在写入之前录一道屏障。 */
   for (unsigned m = 0; m < 3u; m++) {
      memset(params, 0, sizeof(params));
      params[0].Dst = addr_a + 0x10040u;
      params[0].Value = 0x9ABCDEF0u;
      if (modes[m] == D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT) {
         static const char *const marker_out[] = {
            "cmd:barrier", "cmd:update_buffer", "cmd:barrier",
            "cmd:fill_buffer", "cmd:barrier",
         };

         mark = d3d12_fake_backend_cmd_call_count();
         vw_write(params, &modes[m], 1u);
         CHECK(vw_calls_are(mark, marker_out, 5, &c));
      } else {
         mark = d3d12_fake_backend_cmd_call_count();
         vw_write(params, &modes[m], 1u);
         CHECK(vw_calls_are(mark, write_and_clear, 4, &c));
      }
      CHECK(c != NULL && c->dst_buffer == object_a && c->offset == 0x10040u &&
            c->size == 4u);
      c = last_cmd_call("cmd:fill_buffer");
      CHECK(c != NULL && c->dst_buffer != NULL && c->dst_buffer != object_a &&
            c->offset == 0u && c->size == 65536u && c->value == 0u);
   }

   /* 2. 同一次调用两项都写这份资源（块 0 与块 1）：两次写入之后只填一次。 */
   memset(params, 0, sizeof(params));
   params[0].Dst = addr_a + 0x40u;
   params[0].Value = 0x12345678u;
   params[1].Dst = addr_a + 0x10040u;
   params[1].Value = 0x9ABCDEF0u;
   two_modes[0] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT;
   two_modes[1] = D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT;
   mark = d3d12_fake_backend_cmd_call_count();
   vw_write(params, two_modes, 2u);
   CHECK(vw_calls_are(mark, two_writes_one_clear, 5, &c));
   CHECK(c != NULL && c->dst_buffer == object_a && c->offset == 0x40u);

   /* 3. 写到堆里的提交缓冲：只录写入。 */
   memset(params, 0, sizeof(params));
   params[0].Dst = addr_p + 8u;
   params[0].Value = 7u;
   mark = d3d12_fake_backend_cmd_call_count();
   vw_write(params, &modes[0], 1u);
   CHECK(vw_calls_are(mark, write_only, 1, &c));
   CHECK(c != NULL && c->dst_buffer == plain_buffer &&
         c->offset == plain_base + 8u);

   /* 4. 层级 1：写保留缓冲只录写入，不清零页（NULL 块读写未定义）。 */
   force_tier(D3D12DDI_TILED_RESOURCES_TIER_1);
   memset(params, 0, sizeof(params));
   params[0].Dst = addr_a + 0x10040u;
   params[0].Value = 3u;
   mark = d3d12_fake_backend_cmd_call_count();
   vw_write(params, &modes[0], 1u);
   CHECK(vw_calls_are(mark, write_only, 1, &c));
   CHECK(c != NULL && c->dst_buffer == object_a);
   CHECK(!sink_contains("the zero-page clear after the write"));

   integration_end_recording();
   integration_committed_buffer_destroy();
   destroy_reserved_at(res_a);
   set_tier("1");
   CHECK(d3d12_fake_backend_sparse_object_count() == 0);
}

int
main(void)
{
   /* 保留资源只在层级不为 0 时建立；环境变量在同一进程内改，用例里再切回 0。 */
   SetEnvironmentVariableA("RK_D3D12_TILED_TIER", "1");

   d3d12_log_set_sink(sink_collect, NULL);
   create_device();
   setup_table();

   case_table();
   case_buffer();
   case_buffer_space_rejected();
   case_texture_board();
   case_texture_board_bc1();
   case_texture_early_tail();
   case_texture_tail_later();
   case_texture_mismatch();
   case_texture_backend_rejects();
   case_layouts();
   case_destroy_pending();
   case_pending_order();
   case_queue_destroyed_first();
   case_init_queue_destroyed();
   case_pending_gpu_wait();
   case_video_take_init_points();
   case_pending_gpu_wait_failure();
   case_pending_partial_failure();
   case_device_finish();
   case_destroy_wait();
   case_format_and_quality();
   case_tier_zero();
   case_device_tier();
   case_tier1_array_packed();
   case_mip_packing_not_reserved();
   case_integration_buffer();
   case_integration_texture();
   case_zero_clear_recorded_writes();
   case_write_by_address();
   case_video_write_zero_clear();
   case_pending_failure();

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0"));
   CHECK(d3d12_device_live_count() == 0);

   d3d12_log_set_sink(NULL, NULL);
   SetEnvironmentVariableA("RK_D3D12_TILED_TIER", NULL);

   printf("d3d12_reserved_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
