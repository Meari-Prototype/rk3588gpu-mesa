/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 谓词的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测入口经 d3d12_ddi_area_command_lists 装进设备核心表与命令列表表之后调用，
 * 与运行时走的是同一条路：pfnSetPredication（命令列表表下标 23）与谓词区间的三个
 * 函数（d3d12_cmd_predicate.h）。设备、缓冲、池、录制器与列表用假后端与假运行时
 * 建出；后端收到什么按假后端的"命令"与"绘制"两张总表核对（两张表分别记录，跨表
 * 的先后只核各自的内容）。模块文档 rk3588gpu-win/docs/d3d12/queries-indirect/predication/。
 *
 * 用例与模块文档 testing.md 的"电脑上的检查"逐条对应：
 *   1. 设谓词：EQUAL_ZERO 与 NOT_EQUAL_ZERO 各一次，推常量的 src 是资源地址加
 *      偏移、dst 是临时缓冲的地址，invert 分别是 0 与 1；通道开着时先结束通道，
 *      再绑内部着色器、派发一次、录一条屏障（计算着色器写到条件渲染读）。
 *   2. 拒绝：偏移 4、偏移 16 而 Width=16、偏移 0xFFFFFFFFFFFFFFF8、Operation=2、
 *      资源是纹理、资源不是建出的资源，各写一行原因、不录命令、不报列表错误，
 *      列表原来的谓词不变。
 *   3. 清除谓词：不结束开着的通道、不录命令，谓词清掉。
 *   4. Bundle：写原因、不录命令。
 *   5. 计算列表与复制列表各设一次。
 *   6. 区间：没有谓词时 begin 回假、不调后端；有谓词时 begin 调一次
 *      cmd_set_predicate（临时缓冲、偏移与 cover_meta 原样），end 再调一次且缓冲
 *      为空；设谓词的后端失败按列表出错态处理。
 *   7. 连设两次：两次解析写到不同的临时位置，区间用第二个。
 *   8. 复位之后没有谓词。
 *   9. 端到端：设谓词之后逐个调用十三个入口，每个入口的录命令部分前后各一次
 *      cmd_set_predicate（先有缓冲、后为空），cover_meta 与覆盖表相同
 *      （绘制、派发、间接执行、渲染目标与深度模板清除为假，UAV 清除、纹理拷贝、
 *      资源拷贝、缓冲拷贝与两个解析入口为真）。
 *  10. 端到端：谓词开着时的整视图清除按覆盖整个视图的一个矩形录（LOAD 通道、
 *      ClearAttachments、结束通道），不开 LOAD_OP_CLEAR 小通道、不记待清。
 *  11. 端到端：绘制在区间里结束上一个渲染通道（draw 表先出现 end_rendering），
 *      区间两段在 cmd 表里照表。
 *  12. 端到端：不受谓词控制的入口（ResolveQueryData、BeginQuery、EndQuery、两种
 *      屏障、WriteBufferImmediate、AtomicCopyBufferRegion、DiscardResource）在
 *      谓词开着时不调 cmd_set_predicate。
 *  13. 端到端：Bundle 里的一次绘制在谓词开着的直接列表上重放，区间套在重放的
 *      绘制上，ExecuteBundle 本身没有区间。
 *
 * 输入说明：谓词值 0 与 1 的操作取值按 DDI 头的两个枚举各输入一遍，偏移取 8 的
 * 倍数且与 8 字节一起不越过缓冲宽度（0 与 8 收下、4 不是 8 的倍数、偏移 16 而宽度
 * 16 装不下、0xFFFFFFFFFFFFFFF8 加 8 回绕都拒绝）；资源地址由假后端交回的缓冲地址
 * 算出，不写死。端到端用例的绘制、派发、清除与拷贝对象按绘制、派发、清除、拷贝
 * 与查询路径的合法输入建（管线状态与空根签名、RTV 与 DSV、UAV 视图、4 倍采样
 * 纹理等），常量与格式取开发板实测的那一组。
 */
// 文档：D12-QRY-PRED

#include "d3d12_adapter.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_caps.h"
#include "d3d12_descriptor_heap_rules.h"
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

/* 放行门固定放行、能力回答的两个实验开关取缺省（d3d12_cmd_list_test.c 的写法）：
 * OpenAdapter12 走真入口，不读这台电脑的开关与名单。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12cmdpredicatetest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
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

/* ---- 设备、表与私有内存 ---------------------------------------------------- */

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 cl_table;
static D3D12DDIARG_OPENADAPTER open_args;

#define LIST_MEM_U64 320
static uint64_t buffer_heap_mem[64];
/* 资源私有内存的测试缓冲：长度随 d3d12_resource_private_size() 变化（取 96 个 uint64_t）。 */
static uint64_t buffer_res_mem[96];
static uint64_t small_heap_mem[64];
static uint64_t small_res_mem[96];
static uint64_t image_heap_mem[64];
static uint64_t image_res_mem[96];
static uint64_t pool_mem[64];
static uint64_t recorder_mem[64];
static uint64_t list_mem[LIST_MEM_U64];

/* 谓词缓冲的 Width=256：偏移 8 收下、偏移 248 加 8 字节越界；另建一块 Width=16 的
 * 缓冲核对"偏移 16 而宽度 16 装不下 8 字节"。 */
#define TEST_BUFFER_WIDTH 256u
#define TEST_SMALL_BUFFER_WIDTH 16u
#define TEST_RT_RESOURCE 0x40000741u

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
   d3d12_device_destroy(make_device());
   rt.funcs.pfnCloseAdapter(open_args.hAdapter);
}

/* 内存一区与命令列表一区：缓冲、图像、池、列表与设谓词都要走真的表项。 */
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
   d3d12_ddi_area_textures(&table_list);
   d3d12_ddi_area_descriptors(&table_list);
   d3d12_ddi_area_root_signature(&table_list);
   d3d12_ddi_area_pipelines(&table_list);
   d3d12_ddi_area_command_lists(&table_list);
   d3d12_ddi_area_queries(&table_list);
   d3d12_ddi_area_indirect(&table_list);
}

static D3D12DDIARG_CREATEHEAP_0001
make_heap_desc(D3D12DDI_HEAP_FLAGS flags)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = 65536;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc.Flags = flags;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;
   return desc;
}

/* 一块缓冲：Width 由调用方给。 */
static HRESULT
create_buffer(uint64_t *heap_mem, uint64_t *res_mem, UINT64 width)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = make_heap_desc(D3D12DDI_HEAP_FLAG_BUFFERS);
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, 64 * sizeof(uint64_t));
   memset(res_mem, 0, 64 * sizeof(uint64_t));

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

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc, NULL, session,
      hResource);
}

/* 一张纹理：用来核对"资源不是缓冲"的拒绝（不建视图、不录命令）。 */
static HRESULT
create_texture(uint64_t *heap_mem, uint64_t *res_mem)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc =
      make_heap_desc(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES);
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, 64 * sizeof(uint64_t));
   memset(res_mem, 0, 64 * sizeof(uint64_t));

   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   resource_desc.Width = 64;
   resource_desc.Height = 64;
   resource_desc.DepthOrArraySize = 1;
   resource_desc.MipLevels = 1;
   resource_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.SampleDesc.Quality = 0;
   resource_desc.Layout = D3D12DDI_TL_UNDEFINED;
   resource_desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc, NULL, session,
      hResource);
}

static void
destroy_resource(uint64_t *heap_mem, uint64_t *res_mem)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hResource.pDrvPrivate = res_mem;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

static D3D12DDI_HRESOURCE
resource_handle(uint64_t *res_mem)
{
   D3D12DDI_HRESOURCE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = res_mem;
   return h;
}

static D3D12DDI_HRESOURCE
resource_none(void)
{
   D3D12DDI_HRESOURCE h;

   memset(&h, 0, sizeof(h));
   return h;
}

/* ---- 池、录制器、列表 ------------------------------------------------------ */

static D3D12DDI_HCOMMANDLIST
list_handle(void)
{
   D3D12DDI_HCOMMANDLIST h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = list_mem;
   return h;
}

static D3D12DDI_HCOMMANDPOOL_0040
pool_handle(void)
{
   D3D12DDI_HCOMMANDPOOL_0040 h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = pool_mem;
   return h;
}

static struct d3d12_cmd_list *
list_object(void)
{
   return (struct d3d12_cmd_list *)list_mem;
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
create_recorder(D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 args;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   memset(recorder_mem, 0, sizeof(recorder_mem));
   memset(&args, 0, sizeof(args));
   args.QueueFlags = queue_flags;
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
create_list(D3D12DDI_COMMAND_LIST_TYPE type,
            D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   D3D12DDI_HRTCOMMANDLIST hRTList;

   memset(list_mem, 0, sizeof(list_mem));
   memset(&args, 0, sizeof(args));
   args.Type = type;
   args.QueueFlags = queue_flags;
   args.ID = 1;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   return core_table.pfnCreateCommandList(make_device(), &args, list_handle(),
                                          hRTList);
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

/* 建池、录制器与直接列表并复位：谓词在直接、计算、复制三类列表上都收，队列类型
 * 由 queue_flags 给。 */
static void
begin_recording(D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder(queue_flags) == S_OK);
   set_recorder_target();
   CHECK(create_list(D3D12DDI_COMMAND_LIST_TYPE_DIRECT, queue_flags) == S_OK);
   reset_list();
   CHECK(d3d12_cmd_list_state(list_object()) == D3D12_CMD_LIST_STATE_RECORDING);
}

static void
end_recording(void)
{
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;

   destroy_list();
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = recorder_mem;
   core_table.pfnDestroyCommandRecorder(make_device(), hRecorder);
   core_table.pfnDestroyCommandPool(make_device(), pool_handle());
}

/* ---- 后端调用的计数 -------------------------------------------------------- */

static int cmd_mark;
static int bind_mark;
static int draw_mark;

static void
mark_now(void)
{
   cmd_mark = d3d12_fake_backend_cmd_call_count();
   bind_mark = d3d12_fake_backend_bind_call_count();
   draw_mark = d3d12_fake_backend_draw_call_count();
}

/* 端到端用例每调一个入口之前用它：假后端的两张表各只留前 32 条记录，一次用例
 * 累计会超出上限（超出之后只计数），先清零再从 mark 起数。 */
static void
mark_reset(void)
{
   d3d12_fake_backend_reset();
   mark_now();
}

static int
cmd_count_since(const char *name)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;
   int count = 0;

   for (i = cmd_mark; i < n; i++) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_cmd_call *
cmd_nth_since(const char *name, int nth)
{
   int n = d3d12_fake_backend_cmd_call_count();
   int i;
   int seen = 0;

   for (i = cmd_mark; i < n; i++) {
      const struct d3d12_fake_backend_cmd_call *rec =
         d3d12_fake_backend_cmd_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0) {
         if (seen == nth)
            return rec;
         seen++;
      }
   }
   return NULL;
}

static int
bind_count_since(const char *name)
{
   int n = d3d12_fake_backend_bind_call_count();
   int i;
   int count = 0;

   for (i = bind_mark; i < n; i++) {
      const struct d3d12_fake_backend_bind_call *rec =
         d3d12_fake_backend_bind_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

/* 关于绘制一节的调用名（开与结束通道）。 */
static const char *
draw_name_nth_since(int nth)
{
   int n = d3d12_fake_backend_draw_call_count();

   if (draw_mark + nth >= n)
      return NULL;
   return d3d12_fake_backend_draw_call(draw_mark + nth)->name;
}

/* 绘制一节的某个名字自 mark_now 起的条数。 */
static int
draw_count_since(const char *name)
{
   int n = d3d12_fake_backend_draw_call_count();
   int i;
   int count = 0;

   for (i = draw_mark; i < n; i++) {
      const struct d3d12_fake_backend_draw_call *rec =
         d3d12_fake_backend_draw_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

/* 列表错误回调收到的错误条数（选表回调的记录 table 非空、hr 为 S_OK，不计入）。 */
static int
list_error_count(void)
{
   int n = d3d12_fake_rt_cmdlist_count(&rt);
   int i;
   int count = 0;

   for (i = 0; i < n; i++) {
      const struct d3d12_fake_rt_cmdlist_cb *rec = d3d12_fake_rt_cmdlist(&rt, i);

      if (rec != NULL && rec->table == NULL && rec->hr != S_OK)
         count++;
   }
   return count;
}

static struct d3d12_cmd_pool *
list_pool(void)
{
   return d3d12_cmd_list_pool(list_object());
}

/* 不结束开着的渲染通道、也不写日志的取设备与命令缓冲：绘制一侧的解析（与谓词
 * 区间要的两项相同）。 */
static bool
current_target(struct d3d12_device **out_dev, void **out_cmdbuf)
{
   return d3d12_cmd_list_draw_target(list_handle(), "test current target",
                                     out_dev, out_cmdbuf) != NULL;
}

/* 开一个无附件的渲染通道：随后的 SetPredication 要先结束它。 */
static bool
open_pass(struct d3d12_device **out_dev, void **out_cmdbuf)
{
   struct d3d12_device *dev;
   void *cmdbuf;

   if (!current_target(&dev, &cmdbuf))
      return false;
   *out_dev = dev;
   *out_cmdbuf = cmdbuf;
   return d3d12_cmd_pass_open_for_binding(d3d12_cmd_list_pass_rw(list_object()),
                                          list_handle(), dev, cmdbuf, NULL);
}

static bool
pass_is_open(void)
{
   struct d3d12_cmd_pass *pass = d3d12_cmd_list_pass_rw(list_object());

   return pass != NULL && pass->open;
}

/* ---- 用例 1：设谓词 -------------------------------------------------------- */

static void
case_set(void)
{
   struct d3d12_cmd_predicate_resolve resolve;
   const struct d3d12_fake_backend_cmd_call *rec;
   struct d3d12_device *dev;
   void *cmdbuf;
   uint64_t address;

   d3d12_fake_backend_reset();
   begin_recording(D3D12DDI_COMMAND_QUEUE_FLAG_3D);
   address = d3d12_resource_address(
      (const struct d3d12_resource *)buffer_res_mem);
   CHECK(address != 0);

   /* EQUAL_ZERO：通道开着时先结束它，再绑内部着色器、推常量、派发一次、录一条
    * 屏障（计算着色器写到条件渲染读）。 */
   CHECK(open_pass(&dev, &cmdbuf));
   mark_now();
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(draw_name_nth_since(0) != NULL &&
         strcmp(draw_name_nth_since(0), "draw:end_rendering") == 0);
   CHECK(!pass_is_open());
   CHECK(cmd_count_since("cmd:bind_compute_shader") >= 1);
   CHECK(bind_count_since("bind:cmd_push_root") >= 1);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   CHECK(cmd_count_since("cmd:barrier") == 1);
   rec = cmd_nth_since("cmd:barrier", 0);
   CHECK(rec != NULL);
   CHECK(rec->src_stages == D3D12_CMD_STAGE_COMPUTE_SHADER);
   CHECK(rec->src_access == D3D12_CMD_ACCESS_SHADER_WRITE);
   CHECK(rec->dst_stages == D3D12_CMD_STAGE_CONDITIONAL_RENDERING);
   CHECK(rec->dst_access == D3D12_CMD_ACCESS_CONDITIONAL_RENDERING_READ);
   /* 解析写到命令池的临时缓冲：4 字节，一块。 */
   CHECK(d3d12_cmd_pool_scratch_block_count(list_pool()) == 1);
   CHECK(d3d12_cmd_pool_scratch_bytes(list_pool()) == 4);
   /* 推常量：src 是资源地址加偏移，invert 0 对应 EQUAL_ZERO。 */
   CHECK(d3d12_cmd_predicate_resolve_for_test(&resolve));
   CHECK(resolve.src == address + 8);
   CHECK(resolve.invert == 0);
   CHECK(d3d12_cmd_predicate_active(list_object()));
   CHECK(list_error_count() == 0);

   /* NOT_EQUAL_ZERO：invert 为 1，解析结果落到下一段临时位置。 */
   mark_now();
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   CHECK(cmd_count_since("cmd:barrier") == 1);
   CHECK(d3d12_cmd_pool_scratch_bytes(list_pool()) == 8);
   CHECK(d3d12_cmd_predicate_resolve_for_test(&resolve));
   CHECK(resolve.src == address + 8);
   CHECK(resolve.invert == 1);
   /* 第二份结果落在同一块临时缓冲的下一个 4 字节位置。 */
   CHECK(resolve.buffer != NULL);
   CHECK(resolve.offset == 4);
   CHECK(d3d12_cmd_predicate_active(list_object()));
   CHECK(list_error_count() == 0);

   close_list();
   end_recording();
}

/* ---- 用例 2：拒绝 ---------------------------------------------------------- */

static void
case_rejects(void)
{
   struct d3d12_cmd_predicate_resolve before;
   struct d3d12_cmd_predicate_resolve after;
   /* 全零的资源私有内存（没有建出的资源）：长度按 d3d12_resource_private_size
    * 取，判定建出与否时读到的字段都在其中。 */
   uint64_t zero_res_mem[96];
   int errors;

   d3d12_fake_backend_reset();
   memset(zero_res_mem, 0, sizeof(zero_res_mem));
   sink_reset();
   begin_recording(D3D12DDI_COMMAND_QUEUE_FLAG_3D);

   /* 先设一个合法的谓词：之后每次拒绝都要保留它。 */
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(d3d12_cmd_predicate_active(list_object()));
   CHECK(d3d12_cmd_predicate_resolve_for_test(&before));

   errors = list_error_count();
   sink_reset();

   /* 偏移 4：不是 8 的倍数。同一原因再调一次只写第一次（计数走汇总行）。 */
   sink_reset();
   mark_now();
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 4,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(sink_count("AlignedBufferOffset=4 is not 8-byte aligned") == 1);
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 4,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(sink_count("AlignedBufferOffset=4 is not 8-byte aligned") == 1);
   CHECK(cmd_count_since("cmd:dispatch") == 0);
   CHECK(cmd_count_since("cmd:barrier") == 0);

   /* 偏移 16 而 Width=16 的资源：8 字节装不下。 */
   sink_reset();
   mark_now();
   cl_table.pfnSetPredication(list_handle(), resource_handle(small_res_mem), 16,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(sink_contains("does not fit the 8 bytes of the predicate"));
   CHECK(sink_contains("Width=16"));
   CHECK(cmd_count_since("cmd:dispatch") == 0);

   /* 偏移 0xFFFFFFFFFFFFFFF8：8 字节回绕。 */
   sink_reset();
   mark_now();
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem),
                              0xFFFFFFFFFFFFFFF8ull,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(sink_contains("AlignedBufferOffset=18446744073709551608"));
   CHECK(cmd_count_since("cmd:dispatch") == 0);

   /* Operation=2：枚举之外。 */
   sink_reset();
   mark_now();
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              (D3D12DDI_PREDICATION_OP)2);
   CHECK(sink_contains("Operation=2 is neither EQUAL_ZERO (0) nor "
                       "NOT_EQUAL_ZERO (1)"));
   CHECK(cmd_count_since("cmd:dispatch") == 0);

   /* 资源是纹理：不是缓冲。 */
   sink_reset();
   mark_now();
   cl_table.pfnSetPredication(list_handle(), resource_handle(image_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(sink_contains("is not BUFFER"));
   CHECK(cmd_count_since("cmd:dispatch") == 0);

   /* 资源不是建出的对象。 */
   sink_reset();
   mark_now();
   cl_table.pfnSetPredication(list_handle(), resource_handle(zero_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(sink_contains("is not a created resource"));
   CHECK(cmd_count_since("cmd:dispatch") == 0);

   CHECK(list_error_count() == errors);
   CHECK(d3d12_cmd_predicate_active(list_object()));
   CHECK(d3d12_cmd_predicate_resolve_for_test(&after));
   CHECK(after.src == before.src && after.dst == before.dst &&
         after.invert == before.invert);

   close_list();
   end_recording();
}

/* ---- 用例 3：清除谓词 ------------------------------------------------------ */

static void
case_clear(void)
{
   struct d3d12_device *dev;
   void *cmdbuf;
   int cmd_at, draw_at, bind_at;

   d3d12_fake_backend_reset();
   begin_recording(D3D12DDI_COMMAND_QUEUE_FLAG_3D);
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(d3d12_cmd_predicate_active(list_object()));

   /* 通道开着时清除谓词：不结束通道、不调后端。 */
   CHECK(open_pass(&dev, &cmdbuf));
   CHECK(pass_is_open());
   cmd_at = d3d12_fake_backend_cmd_call_count();
   draw_at = d3d12_fake_backend_draw_call_count();
   bind_at = d3d12_fake_backend_bind_call_count();
   cl_table.pfnSetPredication(list_handle(), resource_none(), 0,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(d3d12_fake_backend_cmd_call_count() == cmd_at);
   CHECK(d3d12_fake_backend_draw_call_count() == draw_at);
   CHECK(d3d12_fake_backend_bind_call_count() == bind_at);
   CHECK(pass_is_open());
   CHECK(!d3d12_cmd_predicate_active(list_object()));
   CHECK(d3d12_cmd_list_state(list_object()) == D3D12_CMD_LIST_STATE_RECORDING);

   close_list();
   end_recording();
}

/* ---- 用例 4：Bundle -------------------------------------------------------- */

static void
case_bundle(void)
{
   int cmd_at, draw_at, bind_at;

   d3d12_fake_backend_reset();
   sink_reset();
   CHECK(create_pool() == S_OK);
   CHECK(create_recorder(D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   set_recorder_target();
   CHECK(create_list(D3D12DDI_COMMAND_LIST_TYPE_BUNDLE,
                     D3D12DDI_COMMAND_QUEUE_FLAG_3D) == S_OK);
   reset_list();
   CHECK(d3d12_cmd_list_state(list_object()) == D3D12_CMD_LIST_STATE_RECORDING);

   cmd_at = d3d12_fake_backend_cmd_call_count();
   draw_at = d3d12_fake_backend_draw_call_count();
   bind_at = d3d12_fake_backend_bind_call_count();
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(sink_contains("is not allowed on a bundle"));
   CHECK(d3d12_fake_backend_cmd_call_count() == cmd_at);
   CHECK(d3d12_fake_backend_draw_call_count() == draw_at);
   CHECK(d3d12_fake_backend_bind_call_count() == bind_at);
   CHECK(!d3d12_cmd_predicate_active(list_object()));
   CHECK(list_error_count() == 0);

   close_list();
   end_recording();
}

/* ---- 用例 5：计算列表与复制列表 -------------------------------------------- */

static void
case_other_lists(void)
{
   struct d3d12_cmd_predicate_resolve resolve;

   /* 计算列表。 */
   d3d12_fake_backend_reset();
   begin_recording(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE);
   mark_now();
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   CHECK(cmd_count_since("cmd:barrier") == 1);
   CHECK(d3d12_cmd_predicate_resolve_for_test(&resolve));
   CHECK(resolve.invert == 1);
   CHECK(d3d12_cmd_predicate_active(list_object()));
   CHECK(list_error_count() == 0);
   close_list();
   end_recording();

   /* 复制列表。 */
   d3d12_fake_backend_reset();
   begin_recording(D3D12DDI_COMMAND_QUEUE_FLAG_COPY);
   mark_now();
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 0,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(cmd_count_since("cmd:dispatch") == 1);
   CHECK(cmd_count_since("cmd:barrier") == 1);
   CHECK(d3d12_cmd_predicate_resolve_for_test(&resolve));
   CHECK(resolve.invert == 0);
   CHECK(resolve.src ==
         d3d12_resource_address(
            (const struct d3d12_resource *)buffer_res_mem));
   CHECK(d3d12_cmd_predicate_active(list_object()));
   CHECK(list_error_count() == 0);
   close_list();
   end_recording();
}

/* ---- 用例 6：区间 ---------------------------------------------------------- */

static void
case_interval(void)
{
   struct d3d12_cmd_predicate_resolve resolve;
   const struct d3d12_fake_backend_cmd_call *rec, *clear_rec;
   struct d3d12_device *dev;
   void *cmdbuf;
   int errors;

   d3d12_fake_backend_reset();
   begin_recording(D3D12DDI_COMMAND_QUEUE_FLAG_3D);
   CHECK(current_target(&dev, &cmdbuf));
   CHECK(!d3d12_cmd_predicate_active(list_object()));

   /* 没有谓词：begin 回假、不调后端，end 什么也不做。 */
   mark_now();
   CHECK(!d3d12_cmd_predicate_begin(list_object(), list_handle(), dev, cmdbuf,
                                    true));
   CHECK(cmd_count_since("cmd:set_predicate") == 0);
   d3d12_cmd_predicate_end(list_handle(), dev, cmdbuf, false);
   CHECK(cmd_count_since("cmd:set_predicate") == 0);

   /* 有谓词：begin 设上（临时缓冲、偏移与 cover_meta），end 清掉。 */
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(d3d12_cmd_predicate_resolve_for_test(&resolve));
   CHECK(d3d12_cmd_predicate_active(list_object()));
   mark_now();
   CHECK(d3d12_cmd_predicate_begin(list_object(), list_handle(), dev, cmdbuf,
                                   true));
   rec = cmd_nth_since("cmd:set_predicate", 0);
   CHECK(rec != NULL);
   CHECK(rec->predicate_buffer == resolve.buffer);
   CHECK(rec->predicate_offset == resolve.offset);
   CHECK(rec->predicate_cover_meta);
   d3d12_cmd_predicate_end(list_handle(), dev, cmdbuf, true);
   clear_rec = cmd_nth_since("cmd:set_predicate", 1);
   CHECK(clear_rec != NULL);
   CHECK(clear_rec->predicate_buffer == NULL);
   CHECK(clear_rec->predicate_offset == 0);
   CHECK(!clear_rec->predicate_cover_meta);
   CHECK(d3d12_cmd_predicate_active(list_object()));
   CHECK(list_error_count() == 0);

   /* 设谓词的后端失败：列表进入出错态并报一次，区间不设。 */
   errors = list_error_count();
   d3d12_fake_backend_fail_cmd_set_predicate(E_FAIL);
   mark_now();
   CHECK(!d3d12_cmd_predicate_begin(list_object(), list_handle(), dev, cmdbuf,
                                    false));
   CHECK(cmd_count_since("cmd:set_predicate") >= 1);
   CHECK(list_error_count() == errors + 1);
   CHECK(d3d12_cmd_list_state(list_object()) == D3D12_CMD_LIST_STATE_ERROR);
   d3d12_fake_backend_fail_cmd_set_predicate(S_OK);
   d3d12_cmd_predicate_end(list_handle(), dev, cmdbuf, false);

   close_list();
   end_recording();
}

/* ---- 用例 7：连设两次 ------------------------------------------------------ */

static void
case_twice(void)
{
   struct d3d12_cmd_predicate_resolve first, second;
   const struct d3d12_fake_backend_cmd_call *rec;
   struct d3d12_device *dev;
   void *cmdbuf;
   int errors;

   d3d12_fake_backend_reset();
   begin_recording(D3D12DDI_COMMAND_QUEUE_FLAG_3D);
   CHECK(current_target(&dev, &cmdbuf));
   errors = list_error_count();

   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(d3d12_cmd_predicate_resolve_for_test(&first));
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 0,
                              D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO);
   CHECK(d3d12_cmd_predicate_resolve_for_test(&second));
   CHECK(second.src != first.src);
   CHECK(second.dst != first.dst);
   CHECK(second.offset != first.offset);
   CHECK(d3d12_cmd_pool_scratch_bytes(list_pool()) == 8);

   /* 区间用第二次的结果。 */
   mark_now();
   CHECK(d3d12_cmd_predicate_begin(list_object(), list_handle(), dev, cmdbuf,
                                   false));
   rec = cmd_nth_since("cmd:set_predicate", 0);
   CHECK(rec != NULL);
   CHECK(rec->predicate_buffer == second.buffer);
   CHECK(rec->predicate_offset == second.offset);
   CHECK(!rec->predicate_cover_meta);
   d3d12_cmd_predicate_end(list_handle(), dev, cmdbuf, true);

   CHECK(list_error_count() == errors);
   close_list();
   end_recording();
}

/* ---- 用例 8：复位之后没有谓词 ---------------------------------------------- */

static void
case_reset(void)
{
   struct d3d12_cmd_predicate_resolve resolve;
   struct d3d12_device *dev;
   void *cmdbuf;

   d3d12_fake_backend_reset();
   begin_recording(D3D12DDI_COMMAND_QUEUE_FLAG_3D);
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(d3d12_cmd_predicate_active(list_object()));
   CHECK(d3d12_cmd_predicate_resolve_for_test(&resolve));

   close_list();
   reset_list();
   CHECK(d3d12_cmd_list_state(list_object()) == D3D12_CMD_LIST_STATE_RECORDING);
   CHECK(!d3d12_cmd_predicate_active(list_object()));
   CHECK(d3d12_cmd_list_predicate(list_object())->buffer == NULL);
   CHECK(d3d12_cmd_list_predicate(list_object())->offset == 0);
   CHECK(current_target(&dev, &cmdbuf));
   mark_now();
   CHECK(!d3d12_cmd_predicate_begin(list_object(), list_handle(), dev, cmdbuf,
                                    true));
   CHECK(cmd_count_since("cmd:set_predicate") == 0);

   close_list();
   end_recording();
}

/* ---- 端到端：十三个入口的谓词区间 ------------------------------------------ */

/* 端到端用例用的资源与对象。渲染目标的清除值取开发板实测的一组（与绘制用例
 * 同一份），其余资源不需要清除值。 */
static const D3D12DDI_CLEAR_VALUES rt_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

#define TEST_TEXTURE_HEAP_U64 128
static uint64_t rt_tex_heap[TEST_TEXTURE_HEAP_U64], rt_tex_res[96];
static uint64_t ds_tex_heap[TEST_TEXTURE_HEAP_U64], ds_tex_res[96];
static uint64_t ms_tex_heap[TEST_TEXTURE_HEAP_U64], ms_tex_res[96];
static uint64_t ss_tex_heap[TEST_TEXTURE_HEAP_U64], ss_tex_res[96];
static uint64_t copy_dst_heap[64], copy_dst_res[96];
static uint64_t copy_src_heap[64], copy_src_res[96];
static uint64_t pso_sig_mem[64];
static uint64_t qheap_mem[64];
static uint64_t bundle_pool_mem[64];
static uint64_t bundle_recorder_mem[64];
static uint64_t bundle_mem[LIST_MEM_U64];

static unsigned char *rtv_mem;
static unsigned char *dsv_mem;
static unsigned char *uav_mem;
static uint64_t pso_rs_mem[64];
static _Alignas(16) unsigned char pso_blend_mem[1024];
static _Alignas(16) unsigned char pso_ds_mem[1024];
static _Alignas(16) unsigned char pso_raster_mem[1024];
static _Alignas(16) unsigned char pso_layout_mem[4096];
static _Alignas(8) unsigned char pso_vs_mem[8192];
static _Alignas(8) unsigned char pso_ps_mem[8192];
static _Alignas(8) unsigned char pso_cs_mem[8192];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 pso_vs_in[1];
static D3D12DDIARG_SIGNATURE_ENTRY_0012 pso_vs_out[1];
static D3D12DDIARG_INPUT_ELEMENT_DESC pso_elements[1];
static D3D12DDI_HBLENDSTATE pso_blend;
static D3D12DDI_HDEPTHSTENCILSTATE pso_ds;
static D3D12DDI_HRASTERIZERSTATE pso_raster;
static D3D12DDI_HELEMENTLAYOUT pso_layout;
static D3D12DDI_HSHADER pso_vs;
static D3D12DDI_HSHADER pso_ps;
static D3D12DDI_HSHADER pso_cs;
static D3D12DDI_HPIPELINESTATE pso_gfx;
static D3D12DDI_HPIPELINESTATE pso_compute;
static unsigned char *pso_gfx_mem;
static unsigned char *pso_compute_mem;

/* 一张纹理：格式、尺寸、采样数与标志由调用方给；堆标志与清除值也由调用方给。 */
static HRESULT
create_target_texture_like(uint64_t *heap_mem, uint64_t *res_mem,
                           DXGI_FORMAT format, UINT width, UINT height,
                           UINT samples,
                           D3D12DDI_RESOURCE_FLAGS_0003 flags,
                           D3D12DDI_HEAP_FLAGS heap_flags,
                           const D3D12DDI_CLEAR_VALUES *clear_values)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = make_heap_desc(heap_flags);
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(heap_mem, 0, TEST_TEXTURE_HEAP_U64 * sizeof(uint64_t));
   memset(res_mem, 0, 64 * sizeof(uint64_t));
   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   resource_desc.Width = width;
   resource_desc.Height = height;
   resource_desc.DepthOrArraySize = 1;
   resource_desc.MipLevels = 1;
   resource_desc.Format = format;
   resource_desc.SampleDesc.Count = samples;
   resource_desc.Layout = D3D12DDI_TL_UNDEFINED;
   resource_desc.Flags = flags;
   resource_desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_mem;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = res_mem;
   return core_table.pfnCreateHeapAndResource(
      make_device(), &heap_desc, hHeap, hRTHeap, &resource_desc,
      clear_values, session, hResource);
}

/* 一个不透明的描述符堆：类型与个数由调用方给。 */
static HRESULT
create_view_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE type, unsigned count,
                 unsigned char **out_mem)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   SIZE_T bytes;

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
   return core_table.pfnCreateDescriptorHeap(make_device(), &desc, hHeap);
}

static void
destroy_view_heap(unsigned char *mem)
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
view_cpu_at(unsigned char *mem, uint32_t index)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&cpu, 0, sizeof(cpu));
   hHeap.pDrvPrivate = mem;
   cpu = core_table.pfnGetCPUDescriptorHandleForHeapStart(make_device(), hHeap);
   cpu.ptr += (SIZE_T)index * D3D12_DESCRIPTOR_INCREMENT_BYTES;
   return cpu;
}

/* RTV 堆第 0 条：渲染目标纹理 r8g8b8a8 的 mip 0、层 0。 */
static void
write_rtv_slot(void)
{
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource.pDrvPrivate = rt_tex_res;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   desc.Tex2D.MipSlice = 0;
   desc.Tex2D.FirstArraySlice = 0;
   desc.Tex2D.ArraySize = 1;
   core_table.pfnCreateRenderTargetView(make_device(), &desc,
                                        view_cpu_at(rtv_mem, 0));
}

/* DSV 堆第 0 条：深度模板纹理 d24_unorm_s8_uint 的 mip 0、层 0。 */
static void
write_dsv_slot(void)
{
   D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource.pDrvPrivate = ds_tex_res;
   desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   desc.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
   desc.Tex2D.MipSlice = 0;
   desc.Tex2D.FirstArraySlice = 0;
   desc.Tex2D.ArraySize = 1;
   core_table.pfnCreateDepthStencilView(make_device(), &desc,
                                        view_cpu_at(dsv_mem, 0));
}

/* UAV 堆第 0、1 条：copy_dst 缓冲的类型化视图（R32_UINT 与 R32_FLOAT，各 16 个
 * 元素）。两种清除各用一条，走填充一支。 */
static void
write_uav_slots(void)
{
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource.pDrvPrivate = copy_dst_res;
   desc.Format = DXGI_FORMAT_R32_UINT;
   desc.ResourceDimension = D3D12DDI_RD_BUFFER;
   desc.Buffer.FirstElement = 0;
   desc.Buffer.NumElements = 16;
   desc.Buffer.StructureByteStride = 0;
   desc.Buffer.Flags = D3D12DDI_BUFFER_UAV_FLAG_NONE;
   core_table.pfnCreateUnorderedAccessView(make_device(), &desc,
                                           view_cpu_at(uav_mem, 0));
   desc.Format = DXGI_FORMAT_R32_FLOAT;
   core_table.pfnCreateUnorderedAccessView(make_device(), &desc,
                                           view_cpu_at(uav_mem, 1));
}

static void
signature_entry_one(D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry,
                    unsigned system_value, unsigned reg, unsigned mask)
{
   memset(entry, 0, sizeof(*entry));
   entry->SystemValue = (D3D10_SB_NAME)system_value;
   entry->Register = reg;
   entry->Mask = (BYTE)mask;
   entry->RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   entry->MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
}

/* 一个空根签名（没有参数）：绘制与派发的摘要都按它核对，上传一步什么也不发。 */
static void
create_root_signature_empty(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HROOTSIGNATURE h;
   SIZE_T bytes;

   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = 0;
   rs.pRootParameters = NULL;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;
   bytes = d3d12_root_signature_calc_private_size(make_device(), &args);
   CHECK(bytes > 0 && bytes <= sizeof(pso_rs_mem));
   memset(pso_rs_mem, 0, sizeof(pso_rs_mem));
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = pso_rs_mem;
   CHECK(d3d12_root_signature_create(make_device(), &args, h) == S_OK);
}

static D3D12DDI_HROOTSIGNATURE
pso_root_signature(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = pso_rs_mem;
   return h;
}

/* 建一个顶点或计算着色器对象；签名两组由调用方给。 */
static D3D12DDI_HSHADER
create_pso_shader(unsigned kind, const struct d3d12_dxil_corpus_entry *entry,
                  unsigned char *mem,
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

   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = inputs;
   sig.NumInputSignatureEntries = input_count;
   sig.pOutputSignature = outputs;
   sig.NumOutputSignatureEntries = output_count;
   memset(&args, 0, sizeof(args));
   hRs = pso_root_signature();
   args.hRootSignature = hRs;
   args.pShaderCode = (const UINT *)entry->code;
   args.IOSignatures.Standard = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   for (i = 0; i < sizeof(args.ShaderCodeHash.Hash); i++)
      args.ShaderCodeHash.Hash[i] = (BYTE)(0x20u + i);
   size = d3d12_shader_calc_private_size(make_device(), &args);
   CHECK(size > 0 && size <= 8192);
   memset(mem, 0, 8192);
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   if (kind == 0)
      d3d12_shader_create_vertex(make_device(), &args, h);
   else if (kind == 1)
      d3d12_shader_create_compute(make_device(), &args, h);
   else
      d3d12_shader_create_pixel(make_device(), &args, h);
   return h;
}

/* 一个图形管线状态：一个 R8G8B8A8_UNORM 渲染目标、三角形拓扑、单元素布局
 * （槽 0，R32G32B32_FLOAT）。 */
static D3D12DDI_HPIPELINESTATE
create_pso_graphics(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   SIZE_T size = d3d12_pipeline_gfx_private_size();
   unsigned char *mem;

   CHECK(size > 0 && size <= 16384);
   mem = (unsigned char *)calloc(1, size == 0 ? 1 : size);
   CHECK(mem != NULL);
   pso_gfx_mem = mem;

   memset(&args, 0, sizeof(args));
   args.hVertexShader = pso_vs;
   args.hPixelShader = pso_ps;
   args.hRootSignature = pso_root_signature();
   args.hBlendState = pso_blend;
   args.SampleMask = 0;
   args.hRasterizerState = pso_raster;
   args.hDepthStencilState = pso_ds;
   args.hElementLayout = pso_layout;
   args.IBStripCutValue =
      D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   args.NumRenderTargets = 1;
   args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.ViewInstancingDesc.ViewInstanceCount = 0;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;

   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x2345;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

/* 一个计算管线状态。 */
static D3D12DDI_HPIPELINESTATE
create_pso_compute(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE hPso;
   D3D12DDI_HRTPIPELINESTATE hRtPso;
   unsigned char *mem;

   mem = (unsigned char *)calloc(1, 512);
   CHECK(mem != NULL);
   pso_compute_mem = mem;
   memset(&args, 0, sizeof(args));
   args.hComputeShader = pso_cs;
   args.hRootSignature = pso_root_signature();
   args.SampleMask = 0xffffffff;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.ViewInstancingDesc.ViewInstanceCount = 0;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   memset(&hPso, 0, sizeof(hPso));
   hPso.pDrvPrivate = mem;
   memset(&hRtPso, 0, sizeof(hRtPso));
   hRtPso.handle = (void *)0x2345;
   CHECK(d3d12_pipeline_create(make_device(), &args, hPso, hRtPso) == S_OK);
   return hPso;
}

/* 建齐端到端用例的资源、描述符堆、根签名、状态对象、着色器与两个管线状态。 */
static void
setup_entries(void)
{
   D3D12DDI_HDEVICE hDevice = make_device();
   D3D12DDI_BLEND_DESC_0010 blend_desc;
   D3D12DDI_DEPTH_STENCIL_DESC_0095 ds_desc;
   D3D12DDI_RASTERIZER_DESC_0102 raster_desc;
   D3D12DDIARG_CREATEELEMENTLAYOUT_0010 layout_args;
   unsigned i;

   d3d12_fake_backend_set_format_features(
      D3D12_FAKE_BACKEND_FORMAT_OPTIMAL |
         D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT |
         D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT,
      D3D12_FAKE_BACKEND_FORMAT_LINEAR, D3D12_FAKE_BACKEND_FORMAT_BUFFER,
      D3D12_FAKE_BACKEND_FORMAT_SAMPLES);

   CHECK(create_target_texture_like(
            rt_tex_heap, rt_tex_res, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1,
            D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
            D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, &rt_clear_values) == S_OK);
   CHECK(create_target_texture_like(
            ds_tex_heap, ds_tex_res, DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1,
            D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL,
            D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, &rt_clear_values) == S_OK);
   CHECK(create_target_texture_like(
            ms_tex_heap, ms_tex_res, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 4,
            D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
            D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, &rt_clear_values) == S_OK);
   CHECK(create_target_texture_like(
            ss_tex_heap, ss_tex_res, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1,
            D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
            D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES, &rt_clear_values) == S_OK);
   CHECK(create_buffer(copy_dst_heap, copy_dst_res, 256) == S_OK);
   /* 纹理拷贝的缓冲一侧：64 行 × 256 字节行距。 */
   CHECK(create_buffer(copy_src_heap, copy_src_res, 16384) == S_OK);

   CHECK(create_view_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 1, &rtv_mem) ==
         S_OK);
   CHECK(create_view_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV, 1, &dsv_mem) ==
         S_OK);
   CHECK(create_view_heap(D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2,
                          &uav_mem) == S_OK);
   write_rtv_slot();
   write_dsv_slot();
   write_uav_slots();

   create_root_signature_empty();

   /* 开发板实测的顶点输出签名（一个 SV_Position）与单元素的顶点输入。 */
   signature_entry_one(&pso_vs_out[0], 1, 0, 0xf);
   signature_entry_one(&pso_vs_in[0], 0, 0, 0x7);
   pso_vs = create_pso_shader(0,
                              &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                              pso_vs_mem, pso_vs_in, 1, pso_vs_out, 1);
   pso_ps = create_pso_shader(2,
                              &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                              pso_ps_mem, NULL, 0, NULL, 0);
   pso_cs = create_pso_shader(1,
                              &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY],
                              pso_cs_mem, NULL, 0, NULL, 0);

   memset(&blend_desc, 0, sizeof(blend_desc));
   for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      blend_desc.RenderTarget[i].SrcBlend = 2;
      blend_desc.RenderTarget[i].DestBlend = 1;
      blend_desc.RenderTarget[i].BlendOp = 1;
      blend_desc.RenderTarget[i].SrcBlendAlpha = 2;
      blend_desc.RenderTarget[i].DestBlendAlpha = 1;
      blend_desc.RenderTarget[i].BlendOpAlpha = 1;
      blend_desc.RenderTarget[i].LogicOp = 4;
      blend_desc.RenderTarget[i].RenderTargetWriteMask = 0xf;
   }
   memset(pso_blend_mem, 0, sizeof(pso_blend_mem));
   memset(&pso_blend, 0, sizeof(pso_blend));
   pso_blend.pDrvPrivate = pso_blend_mem;
   CHECK(d3d12_blend_state_calc_private_size(hDevice, &blend_desc) > 0);
   d3d12_blend_state_create(hDevice, &blend_desc, pso_blend);

   memset(&ds_desc, 0, sizeof(ds_desc));
   ds_desc.DepthEnable = 1;
   ds_desc.DepthWriteMask = 1;
   ds_desc.DepthFunc = 2;
   memset(pso_ds_mem, 0, sizeof(pso_ds_mem));
   memset(&pso_ds, 0, sizeof(pso_ds));
   pso_ds.pDrvPrivate = pso_ds_mem;
   CHECK(d3d12_depth_stencil_state_calc_private_size(hDevice, &ds_desc) > 0);
   d3d12_depth_stencil_state_create(hDevice, &ds_desc, pso_ds);

   memset(&raster_desc, 0, sizeof(raster_desc));
   raster_desc.FillMode = 3;
   raster_desc.CullMode = 3;
   raster_desc.DepthClipEnable = 1;
   memset(pso_raster_mem, 0, sizeof(pso_raster_mem));
   memset(&pso_raster, 0, sizeof(pso_raster));
   pso_raster.pDrvPrivate = pso_raster_mem;
   CHECK(d3d12_rasterizer_state_calc_private_size(hDevice, &raster_desc) > 0);
   d3d12_rasterizer_state_create(hDevice, &raster_desc, pso_raster);

   memset(pso_elements, 0, sizeof(pso_elements));
   pso_elements[0].InputSlot = 0;
   pso_elements[0].AlignedByteOffset = 0;
   pso_elements[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
   pso_elements[0].InputSlotClass =
      D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
   pso_elements[0].InputRegister = 0;
   memset(&layout_args, 0, sizeof(layout_args));
   layout_args.pVertexElements = pso_elements;
   layout_args.NumElements = 1;
   layout_args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   memset(pso_layout_mem, 0, sizeof(pso_layout_mem));
   memset(&pso_layout, 0, sizeof(pso_layout));
   pso_layout.pDrvPrivate = pso_layout_mem;
   CHECK(d3d12_element_layout_calc_private_size(hDevice, &layout_args) > 0);
   d3d12_element_layout_create(hDevice, &layout_args, pso_layout);

   pso_gfx = create_pso_graphics();
   pso_compute = create_pso_compute();
}

static void
teardown_entries(void)
{
   D3D12DDI_HDEVICE hDevice = make_device();

   d3d12_pipeline_destroy(hDevice, pso_compute);
   d3d12_pipeline_destroy(hDevice, pso_gfx);
   free(pso_compute_mem);
   free(pso_gfx_mem);
   d3d12_shader_destroy(hDevice, pso_cs);
   d3d12_shader_destroy(hDevice, pso_ps);
   d3d12_shader_destroy(hDevice, pso_vs);
   d3d12_element_layout_destroy(hDevice, pso_layout);
   d3d12_rasterizer_state_destroy(hDevice, pso_raster);
   d3d12_depth_stencil_state_destroy(hDevice, pso_ds);
   d3d12_blend_state_destroy(hDevice, pso_blend);
   {
      D3D12DDI_HROOTSIGNATURE h;

      memset(&h, 0, sizeof(h));
      h.pDrvPrivate = pso_rs_mem;
      d3d12_root_signature_destroy(hDevice, h);
   }
   destroy_view_heap(uav_mem);
   destroy_view_heap(dsv_mem);
   destroy_view_heap(rtv_mem);
   destroy_resource(copy_src_heap, copy_src_res);
   destroy_resource(copy_dst_heap, copy_dst_res);
   destroy_resource(ss_tex_heap, ss_tex_res);
   destroy_resource(ms_tex_heap, ms_tex_res);
   destroy_resource(ds_tex_heap, ds_tex_res);
   destroy_resource(rt_tex_heap, rt_tex_res);
}

/* 绘制与间接绘制要的状态：管线状态、空根签名、三角形列表、两个缓冲视图。 */
static void
set_graphics_draw_state(void)
{
   D3D12DDI_VERTEX_BUFFER_VIEW vb;
   D3D12DDI_INDEX_BUFFER_VIEW ib;
   uint64_t address =
      d3d12_resource_address((const struct d3d12_resource *)buffer_res_mem);

   cl_table.pfnSetPipelineState(list_handle(), pso_gfx);
   cl_table.pfnSetGraphicsRootSignature(list_handle(), pso_root_signature());
   cl_table.pfnIaSetTopology(list_handle(),
                             D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   memset(&vb, 0, sizeof(vb));
   vb.BufferLocation = address;
   vb.SizeInBytes = 64;
   vb.StrideInBytes = 12;
   cl_table.pfnIASetVertexBuffers(list_handle(), 0, 1, &vb);
   memset(&ib, 0, sizeof(ib));
   ib.BufferLocation = address;
   ib.SizeInBytes = 64;
   ib.Format = DXGI_FORMAT_R16_UINT;
   cl_table.pfnIASetIndexBuffer(list_handle(), &ib);
}

/* 派发要的状态：计算管线状态与空的计算根签名。 */
static void
set_compute_state(void)
{
   cl_table.pfnSetPipelineState(list_handle(), pso_compute);
   cl_table.pfnSetComputeRootSignature(list_handle(), pso_root_signature());
}

/* 当前是否有谓词；区间第一段记录的核对：谓词缓冲与偏移是最近一次解析的结果、
 * cover_meta 与覆盖表相同。 */
static void
check_interval_pair(const struct d3d12_cmd_predicate_resolve *resolve,
                    bool cover_meta, int line)
{
   const struct d3d12_fake_backend_cmd_call *begin_rec =
      cmd_nth_since("cmd:set_predicate", 0);
   const struct d3d12_fake_backend_cmd_call *end_rec =
      cmd_nth_since("cmd:set_predicate", 1);

   CHECK(cmd_count_since("cmd:set_predicate") == 2);
   CHECK(begin_rec != NULL && end_rec != NULL);
   if (begin_rec == NULL || end_rec == NULL)
      return;
   CHECK(begin_rec->predicate_buffer == resolve->buffer);
   CHECK(begin_rec->predicate_offset == resolve->offset);
   CHECK(begin_rec->predicate_cover_meta == cover_meta);
   CHECK(end_rec->predicate_buffer == NULL);
   CHECK(end_rec->predicate_offset == 0);
   CHECK(!end_rec->predicate_cover_meta);
   (void)line;
}

#define CHECK_INTERVAL(resolve, cover_meta) \
   check_interval_pair(&(resolve), (cover_meta), __LINE__)

/* 端到端 1：设谓词之后逐个调用十三个入口，每个入口的录命令部分前后各一次
 * cmd_set_predicate（先有缓冲、后为空），cover_meta 与覆盖表相同。 */
static void
case_entries_predicated(void)
{
   struct d3d12_cmd_predicate_resolve resolve;
   D3D12DDIARG_BUFFER_PLACEMENT dst, src, arg;
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout;
   D3D12DDI_INDIRECT_ARGUMENT_DESC sig_desc;
   D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 sig_args;
   D3D12DDI_HCOMMANDSIGNATURE hSig;
   const UINT uint_values[4] = { 0x11223344u, 0, 0, 0 };
   const FLOAT float_values[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
   const FLOAT color[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
   SIZE_T sig_bytes;
   int errors;

   d3d12_fake_backend_reset();
   begin_recording(D3D12DDI_COMMAND_QUEUE_FLAG_3D);
   errors = list_error_count();
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(d3d12_cmd_predicate_resolve_for_test(&resolve));

   /* 1、2：两类直接绘制（cover_meta 假）。 */
   set_graphics_draw_state();
   mark_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_name_nth_since(0) != NULL);
   CHECK(cmd_count_since("cmd:set_predicate") == 2);
   CHECK_INTERVAL(resolve, false);

   set_graphics_draw_state();
   cl_table.pfnIaSetTopology(list_handle(),
                             D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   mark_reset();
   cl_table.pfnDrawIndexedInstanced(list_handle(), 3, 1, 0, 0, 0);
   CHECK(cmd_count_since("cmd:set_predicate") == 2);
   CHECK_INTERVAL(resolve, false);

   /* 3：派发（cover_meta 假）。 */
   set_compute_state();
   mark_reset();
   cl_table.pfnDispatch(list_handle(), 1, 1, 1);
   CHECK(cmd_count_since("cmd:dispatch") >= 1);
   CHECK_INTERVAL(resolve, false);

   /* 4：绘制的间接执行（一个 DRAW 参数、步长 16，cover_meta 假）。 */
   memset(&sig_desc, 0, sizeof(sig_desc));
   sig_desc.Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW;
   memset(&sig_args, 0, sizeof(sig_args));
   sig_args.ByteStride = 16;
   sig_args.NumArgumentDescs = 1;
   sig_args.pArgumentDescs = &sig_desc;
   sig_args.NodeMask = 0;
   sig_bytes = core_table.pfnCalcPrivateCommandSignatureSize(make_device(),
                                                              &sig_args);
   CHECK(sig_bytes > 0 && sig_bytes <= sizeof(pso_sig_mem));
   memset(pso_sig_mem, 0, sizeof(pso_sig_mem));
   memset(&hSig, 0, sizeof(hSig));
   hSig.pDrvPrivate = pso_sig_mem;
   CHECK(core_table.pfnCreateCommandSignature(make_device(), &sig_args, hSig) ==
         S_OK);
   memset(&arg, 0, sizeof(arg));
   arg.BaseAddress.UMD.hResource.pDrvPrivate = copy_src_res;
   arg.BaseAddress.UMD.Offset = 0;
   set_graphics_draw_state();
   mark_reset();
   cl_table.pfnExecuteIndirect(list_handle(), hSig, 1, arg,
                               (D3D12DDIARG_BUFFER_PLACEMENT){ 0 });
   CHECK(draw_count_since("draw:draw_indirect") >= 1);
   CHECK_INTERVAL(resolve, false);

   /* 5、6：渲染目标与深度模板的整视图清除（cover_meta 假）。谓词开着时按带
    * 矩形一支录：LOAD 通道加 ClearAttachments。 */
   mark_reset();
   cl_table.pfnClearRenderTargetView(list_handle(), view_cpu_at(rtv_mem, 0),
                                     color, 0, NULL);
   CHECK(draw_count_since("draw:clear_attachments") == 1);
   CHECK_INTERVAL(resolve, false);

   mark_reset();
   cl_table.pfnClearDepthStencilView(list_handle(), view_cpu_at(dsv_mem, 0), 1,
                                     1.0f, 0, 0, NULL);
   CHECK(draw_count_since("draw:clear_attachments") == 1);
   CHECK_INTERVAL(resolve, false);

   /* 7、8：两种 UAV 清除（cover_meta 真）。原始视图走填充一支。 */
   mark_reset();
   cl_table.pfnClearUnorderedAccessViewUint(
      list_handle(), (D3D12DDI_GPU_DESCRIPTOR_HANDLE){ 0 },
      view_cpu_at(uav_mem, 0), resource_handle(copy_dst_res), uint_values, 0,
      NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 1);
   CHECK_INTERVAL(resolve, true);

   mark_reset();
   cl_table.pfnClearUnorderedAccessViewFloat(
      list_handle(), (D3D12DDI_GPU_DESCRIPTOR_HANDLE){ 0 },
      view_cpu_at(uav_mem, 1), resource_handle(copy_dst_res), float_values, 0,
      NULL);
   CHECK(cmd_count_since("cmd:fill_buffer") == 1);
   CHECK_INTERVAL(resolve, true);

   /* 9：纹理拷贝（纹理到缓冲，cover_meta 真）。源是纹理的整子资源，目的是缓冲
    * 的物理足迹（64 行 × 256 字节行距）。 */
   memset(&layout, 0, sizeof(layout));
   layout.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   layout.PhysicalWidth = 64;
   layout.PhysicalHeight = 64;
   layout.PhysicalDepth = 1;
   layout.Pitch = 256;
   layout.SlicePitch = 16384;
   memset(&dst, 0, sizeof(dst));
   dst.BaseAddress.UMD.hResource.pDrvPrivate = copy_src_res;
   memset(&src, 0, sizeof(src));
   src.BaseAddress.UMD.hResource.pDrvPrivate = rt_tex_res;
   mark_reset();
   {
      D3D12DDIARG_PLACED_RESOURCE dst_placed, src_placed;

      memset(&dst_placed, 0, sizeof(dst_placed));
      dst_placed.Layout = D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED;
      dst_placed.pLayout = &layout;
      memset(&src_placed, 0, sizeof(src_placed));
      src_placed.Layout = D3D12DDI_RL_SELECT_SUBRESOURCE;
      cl_table.pfnCopyTextureRegion(list_handle(), &dst, dst_placed, 0, 0, 0,
                                    &src, src_placed, NULL);
   }
   CHECK(draw_count_since("draw:copy_image_to_buffer") == 1);
   CHECK_INTERVAL(resolve, true);

   /* 10、11：资源整段拷贝（缓冲）与缓冲区间拷贝（cover_meta 真）。 */
   mark_reset();
   cl_table.pfnResourceCopy(list_handle(), resource_handle(copy_dst_res),
                            resource_handle(buffer_res_mem));
   CHECK(cmd_count_since("cmd:copy_buffer") == 1);
   CHECK_INTERVAL(resolve, true);

   memset(&dst, 0, sizeof(dst));
   dst.BaseAddress.UMD.hResource.pDrvPrivate = copy_dst_res;
   memset(&src, 0, sizeof(src));
   src.BaseAddress.UMD.hResource.pDrvPrivate = buffer_res_mem;
   mark_reset();
   cl_table.pfnCopyBufferRegion(list_handle(), dst, src, 64);
   CHECK(cmd_count_since("cmd:copy_buffer") == 1);
   CHECK_INTERVAL(resolve, true);

   /* 12、13：两个解析入口（cover_meta 真）。 */
   mark_reset();
   cl_table.pfnResourceResolveSubresource(
      list_handle(), resource_handle(ss_tex_res), 0,
      resource_handle(ms_tex_res), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(draw_count_since("draw:resolve_image") == 1);
   CHECK_INTERVAL(resolve, true);

   mark_reset();
   cl_table.pfnResourceResolveSubresourceRegion(
      list_handle(), resource_handle(ss_tex_res), 0, 0, 0,
      resource_handle(ms_tex_res), 0, NULL, DXGI_FORMAT_R8G8B8A8_UNORM,
      D3D12DDI_RESOLVE_MODE_AVERAGE);
   CHECK(draw_count_since("draw:resolve_image") == 1);
   CHECK_INTERVAL(resolve, true);

   CHECK(list_error_count() == errors);
   close_list();
   end_recording();
   core_table.pfnDestroyCommandSignature(make_device(), hSig);
}

/* 端到端 2：谓词开着时的整视图清除按"覆盖整个视图的一个矩形"录：一次开通道
 * （LOAD）、一次清附件（矩形是整个视图）、一次结束通道，待清表为空。 */
static void
case_predicated_whole_clear(void)
{
   struct d3d12_cmd_pass *pass = d3d12_cmd_list_pass_rw(list_object());
   const struct d3d12_fake_backend_draw_call *begin_rec, *clear_rec;
   struct d3d12_cmd_predicate_resolve resolve;
   const FLOAT color[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
   int errors;

   d3d12_fake_backend_reset();
   begin_recording(D3D12DDI_COMMAND_QUEUE_FLAG_3D);
   errors = list_error_count();
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO);
   CHECK(d3d12_cmd_predicate_resolve_for_test(&resolve));

   mark_reset();
   cl_table.pfnClearRenderTargetView(list_handle(), view_cpu_at(rtv_mem, 0),
                                     color, 0, NULL);

   CHECK(draw_name_nth_since(0) != NULL &&
         strcmp(draw_name_nth_since(0), "draw:begin_rendering") == 0);
   CHECK(draw_name_nth_since(1) != NULL &&
         strcmp(draw_name_nth_since(1), "draw:clear_attachments") == 0);
   CHECK(draw_name_nth_since(2) != NULL &&
         strcmp(draw_name_nth_since(2), "draw:end_rendering") == 0);
   begin_rec = d3d12_fake_backend_draw_call(draw_mark + 0);
   clear_rec = d3d12_fake_backend_draw_call(draw_mark + 1);
   CHECK(begin_rec->color_count == 1);
   CHECK(begin_rec->color_load_ops[0] == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(clear_rec->attachment_count == 1);
   CHECK(clear_rec->aspects[0] == D3D12_IMAGE_ASPECT_COLOR);
   CHECK(clear_rec->rect_count == 1);
   CHECK(clear_rec->rects[0][0] == 0 && clear_rec->rects[0][1] == 0);
   CHECK(clear_rec->rects[0][2] == 64 && clear_rec->rects[0][3] == 64);
   CHECK(clear_rec->rects[0][4] == 0 && clear_rec->rects[0][5] == 1);
   CHECK(pass == NULL || pass->pending == NULL || pass->pending->count == 0);

   CHECK_INTERVAL(resolve, false);
   CHECK(list_error_count() == errors);
   close_list();
   end_recording();
}

/* 端到端 3：绘制在区间里结束上一个通道。先用无附件的通道占住，再用一次绘制
 * 换成有附件的通道：draw 表里先出现一次 end_rendering，随后是这次绘制；cmd 表
 * 里区间两段照表。 */
static void
case_draw_ends_pass(void)
{
   struct d3d12_cmd_predicate_resolve resolve;
   struct d3d12_device *dev;
   void *cmdbuf;
   int begin_count;
   int errors;

   d3d12_fake_backend_reset();
   begin_recording(D3D12DDI_COMMAND_QUEUE_FLAG_3D);
   errors = list_error_count();

   /* 先设谓词（它会结束开着的通道），再开一个无附件的通道：随后的绘制要把它
    * 换成有附件的通道，结束落在区间里。 */
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(d3d12_cmd_predicate_resolve_for_test(&resolve));

   /* 绑一个渲染目标，再开一个无附件的通道：随后这次绘制的绑定与开着的通道不同，
    * prepare 会先结束它再重开（结束落在区间里）。 */
   {
      D3D12DDI_CPU_DESCRIPTOR_HANDLE rtv = view_cpu_at(rtv_mem, 0);

      cl_table.pfnOMSetRenderTargets(list_handle(), 1, &rtv, FALSE, NULL);
   }
   CHECK(current_target(&dev, &cmdbuf));
   CHECK(open_pass(&dev, &cmdbuf));
   CHECK(pass_is_open());
   set_graphics_draw_state();

   mark_reset();
   cl_table.pfnDrawInstanced(list_handle(), 3, 1, 0, 0);
   CHECK(draw_name_nth_since(0) != NULL &&
         strcmp(draw_name_nth_since(0), "draw:end_rendering") == 0);
   CHECK(cmd_count_since("cmd:set_predicate") == 2);
   CHECK_INTERVAL(resolve, false);
   begin_count = cmd_count_since("cmd:set_predicate");
   CHECK(begin_count == 2);
   CHECK(list_error_count() == errors);
   close_list();
   end_recording();
}

/* 端到端 4：不受谓词控制的入口在谓词开着时不调 cmd_set_predicate。 */
static void
case_unpredicated_entries(void)
{
   D3D12DDIARG_RESOURCE_BARRIER_0022 barriers[2];
   D3D12DDIARG_DISCARD_RESOURCE_0003 discard_args;
   D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 wbi_param;
   D3D12DDI_HQUERYHEAP hQuery;
   D3D12DDIARG_CREATE_QUERY_HEAP_0001 heap_args;
   D3D12DDIARG_BUFFER_PLACEMENT dst, src;
   D3D12DDI_HCOMMANDLIST hList = list_handle();
   D3D12DDI_HRESOURCE hRes;
   struct d3d12_device *dev;
   void *cmdbuf;
   void *buffer = d3d12_resource_backend_buffer(
      (const struct d3d12_resource *)buffer_res_mem, NULL);
   uint64_t address = d3d12_resource_address(
      (const struct d3d12_resource *)buffer_res_mem);
   int errors;

   d3d12_fake_backend_reset();
   begin_recording(D3D12DDI_COMMAND_QUEUE_FLAG_3D);
   cl_table.pfnSetPredication(hList, resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(d3d12_cmd_predicate_active(list_object()));
   errors = list_error_count();

   /* 建查询堆时驱动把内部缓冲清零，先打开可写映射（不开时映射交回只读哨兵）。 */
   d3d12_fake_backend_set_writable_mapping(1);
   memset(&heap_args, 0, sizeof(heap_args));
   heap_args.Type = D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION;
   heap_args.Count = 4;
   heap_args.NodeMask = 0;
   memset(&hQuery, 0, sizeof(hQuery));
   hQuery.pDrvPrivate = qheap_mem;
   CHECK(core_table.pfnCreateQueryHeap(make_device(), &heap_args, hQuery) ==
         S_OK);

   /* 解析查询结果：遮挡堆的缓冲整段复制进目的缓冲，一项 8 字节。 */
   mark_reset();
   cl_table.pfnResolveQueryData(hList, hQuery, D3D12DDI_QUERY_TYPE_OCCLUSION, 0,
                                4, resource_handle(buffer_res_mem), 0);
   CHECK(cmd_count_since("cmd:set_predicate") == 0);
   CHECK(cmd_count_since("cmd:copy_buffer") == 1);

   /* 开始与结束一个遮挡查询。BeginQuery 只把查询加进集合，不录开始；段由绘制前
    * 的开通道请求（"通道已开"钩子）开，这里经 open_pass 模拟这一次请求，后端
    * 才录 cmd:begin_query。 */
   CHECK(current_target(&dev, &cmdbuf));
   CHECK(open_pass(&dev, &cmdbuf));
   mark_reset();
   cl_table.pfnBeginQuery(hList, hQuery, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(cmd_count_since("cmd:set_predicate") == 0);
   CHECK(cmd_count_since("cmd:begin_query") == 0);
   CHECK(open_pass(&dev, &cmdbuf));
   CHECK(cmd_count_since("cmd:set_predicate") == 0);
   CHECK(cmd_count_since("cmd:begin_query") == 1);
   mark_reset();
   cl_table.pfnEndQuery(hList, hQuery, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
   CHECK(cmd_count_since("cmd:set_predicate") == 0);
   CHECK(cmd_count_since("cmd:end_query") == 1);

   /* 两种屏障：一次转移、一次 UAV。 */
   memset(barriers, 0, sizeof(barriers));
   barriers[0].Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
   barriers[0].Transition.hResource = resource_handle(buffer_res_mem);
   barriers[0].Transition.Subresource = 0;
   barriers[0].Transition.StateBefore =
      D3D12DDI_RESOURCE_STATE_COMMON;
   barriers[0].Transition.StateAfter = D3D12DDI_RESOURCE_STATE_COPY_DEST;
   barriers[1].Type = D3D12DDI_RESOURCE_BARRIER_TYPE_UAV;
   barriers[1].UAV.hResource = resource_handle(buffer_res_mem);
   mark_reset();
   cl_table.pfnResourceBarrier(hList, 2, barriers);
   CHECK(cmd_count_since("cmd:set_predicate") == 0);

   /* 立即写入：一个 4 字节的字。 */
   wbi_param.Dst = address;
   wbi_param.Value = 0x5a5a5a5au;
   mark_reset();
   cl_table.pfnWriteBufferImmediate(hList, 1, &wbi_param, NULL);
   CHECK(cmd_count_since("cmd:set_predicate") == 0);
   CHECK(cmd_count_since("cmd:update_buffer") == 1);

   /* 原子拷贝：同一对缓冲。 */
   memset(&dst, 0, sizeof(dst));
   dst.BaseAddress.UMD.hResource.pDrvPrivate = copy_dst_res;
   memset(&src, 0, sizeof(src));
   src.BaseAddress.UMD.hResource.pDrvPrivate = buffer_res_mem;
   mark_reset();
   cl_table.pfnAtomicCopyBufferRegion(hList, dst, src, 64);
   CHECK(cmd_count_since("cmd:set_predicate") == 0);
   CHECK(cmd_count_since("cmd:copy_buffer") == 1);

   /* 丢弃一个缓冲的整资源：不调后端、不调谓词。 */
   memset(&discard_args, 0, sizeof(discard_args));
   memset(&hRes, 0, sizeof(hRes));
   hRes.pDrvPrivate = copy_dst_res;
   mark_reset();
   cl_table.pfnDiscardResource(hList, hRes, &discard_args);
   CHECK(cmd_count_since("cmd:set_predicate") == 0);

   CHECK(list_error_count() == errors);
   CHECK(d3d12_cmd_predicate_active(list_object()));
   close_list();
   end_recording();
   core_table.pfnDestroyQueryHeap(make_device(), hQuery);
   (void)buffer;
}

/* 端到端 5：Bundle 里的一次绘制在谓词开着的直接列表上重放：区间套在重放的绘制
 * 上（一对），ExecuteBundle 本身没有区间。Bundle 用自己的池、录制器与列表内存，
 * 与随后建的直接列表分开。 */
static void
case_bundle_replayed(void)
{
   struct d3d12_cmd_predicate_resolve resolve;
   D3D12DDI_HCOMMANDLIST hBundle;
   D3D12DDI_HCOMMANDPOOL_0040 hPool;
   D3D12DDI_HCOMMANDRECORDER_0040 hRecorder;
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args;
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 recorder_args;
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 list_args;
   D3D12DDIARG_RESETCOMMANDLIST_0040 reset_args;
   D3D12DDI_HRTCOMMANDLIST hRTList;
   D3D12DDI_VERTEX_BUFFER_VIEW vb;
   uint64_t address =
      d3d12_resource_address((const struct d3d12_resource *)buffer_res_mem);
   int drawn;
   int errors;

   d3d12_fake_backend_reset();

   /* Bundle：自己的池与录制器，列表内存也单独一份。 */
   memset(bundle_pool_mem, 0, sizeof(bundle_pool_mem));
   memset(&pool_args, 0, sizeof(pool_args));
   memset(&hPool, 0, sizeof(hPool));
   hPool.pDrvPrivate = bundle_pool_mem;
   CHECK(core_table.pfnCreateCommandPool(make_device(), &pool_args, hPool) ==
         S_OK);
   memset(bundle_recorder_mem, 0, sizeof(bundle_recorder_mem));
   memset(&recorder_args, 0, sizeof(recorder_args));
   recorder_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hRecorder, 0, sizeof(hRecorder));
   hRecorder.pDrvPrivate = bundle_recorder_mem;
   CHECK(core_table.pfnCreateCommandRecorder(make_device(), &recorder_args,
                                             hRecorder) == S_OK);
   core_table.pfnCommandRecorderSetCommandPoolAsTarget(make_device(), hRecorder,
                                                       hPool);
   memset(bundle_mem, 0, sizeof(bundle_mem));
   memset(&list_args, 0, sizeof(list_args));
   list_args.Type = D3D12DDI_COMMAND_LIST_TYPE_BUNDLE;
   list_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   list_args.ID = 2;
   memset(&hRTList, 0, sizeof(hRTList));
   hRTList.handle = &rt;
   memset(&hBundle, 0, sizeof(hBundle));
   hBundle.pDrvPrivate = bundle_mem;
   CHECK(core_table.pfnCreateCommandList(make_device(), &list_args, hBundle,
                                         hRTList) == S_OK);
   memset(&reset_args, 0, sizeof(reset_args));
   reset_args.hDrvCommandRecorder.pDrvPrivate = bundle_recorder_mem;
   cl_table.pfnResetCommandList(hBundle, &reset_args);
   cl_table.pfnSetPipelineState(hBundle, pso_gfx);
   cl_table.pfnSetGraphicsRootSignature(hBundle, pso_root_signature());
   cl_table.pfnIaSetTopology(hBundle,
                             D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   memset(&vb, 0, sizeof(vb));
   vb.BufferLocation = address;
   vb.SizeInBytes = 64;
   vb.StrideInBytes = 12;
   cl_table.pfnIASetVertexBuffers(hBundle, 0, 1, &vb);
   cl_table.pfnDrawInstanced(hBundle, 3, 1, 0, 0);
   cl_table.pfnCloseCommandList(hBundle);

   /* 直接列表：设谓词，执行 Bundle。Bundle 的列表对象、池与录制器保留到重放
    * 之后才拆（重放读它的命令包）。 */
   begin_recording(D3D12DDI_COMMAND_QUEUE_FLAG_3D);
   errors = list_error_count();
   cl_table.pfnSetPredication(list_handle(), resource_handle(buffer_res_mem), 8,
                              D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
   CHECK(d3d12_cmd_predicate_resolve_for_test(&resolve));
   mark_reset();
   cl_table.pfnExecuteBundle(list_handle(), hBundle);
   drawn = draw_count_since("draw:draw");
   CHECK(drawn == 1);
   CHECK_INTERVAL(resolve, false);
   CHECK(list_error_count() == errors);
   close_list();
   end_recording();
   core_table.pfnDestroyCommandList(make_device(), hBundle);
   core_table.pfnDestroyCommandRecorder(make_device(), hRecorder);
   core_table.pfnDestroyCommandPool(make_device(), hPool);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);

   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);
   create_device();
   setup_table();
   CHECK(create_buffer(buffer_heap_mem, buffer_res_mem, TEST_BUFFER_WIDTH) == S_OK);
   CHECK(create_buffer(small_heap_mem, small_res_mem, TEST_SMALL_BUFFER_WIDTH) ==
         S_OK);
   CHECK(create_texture(image_heap_mem, image_res_mem) == S_OK);
   setup_entries();

   case_set();
   case_rejects();
   case_clear();
   case_bundle();
   case_other_lists();
   case_interval();
   case_twice();
   case_reset();
   case_entries_predicated();
   case_predicated_whole_clear();
   case_draw_ends_pass();
   case_unpredicated_entries();
   case_bundle_replayed();

   teardown_entries();
   destroy_resource(image_heap_mem, image_res_mem);
   destroy_resource(small_heap_mem, small_res_mem);
   destroy_resource(buffer_heap_mem, buffer_res_mem);
   destroy_device();

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_cmd_predicate_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
