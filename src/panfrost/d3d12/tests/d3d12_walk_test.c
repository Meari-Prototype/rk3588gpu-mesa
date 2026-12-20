/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 模拟的运行时按装载与建设备次序走全程的单测（meson test，套件 d3d12，名称按
 * 被测模块的文档号；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测的是 d3d12_fake_rt_walk 与两张模拟的设备回调表。用例与模块文档
 * docs/d3d12/loading/device/testing.md 的"模拟的运行时"分组对应：
 *   1. 设备回调：分配与释放返回预设值，核心层 pfnSetErrorCb 记下收到的
 *      HRESULT，每次都记一条。
 *   2. 核心级走全程一次：OpenAdapter12、1074、版本协商、建设备、11 类能力
 *      查询、可选表、四张表的填写、扩展特性 0096 的查询、1005/1062/1067、
 *      节点映射、1002/1003/1059/1082、销毁设备、CloseAdapter 全部成功；只有
 *      打开适配器时一次私有信息回调，全程没有设备回调。
 *   3. 同一适配器上建拆 50 次：50 次都建出，存活设备数回到 0。
 *   4. 开关适配器各建拆一次连续 50 轮：每轮都建出，存活设备数每轮回到 0。
 *   5. CloseAdapter 先于 DestroyDevice：不崩溃，存活设备数回到 0，日志里关
 *      适配器的行在销毁设备之前。
 *   6. 通用级加只计算这一条路（RK_D3D12_LEVEL=generic 与
 *      RK_D3D12_COMPUTE_ONLY=1 两个开关）：按开发板实测的次序从取表走到 1082，
 *      中间多调一次格式支持（由格式能力入口回答，输出不是 0）；全部成功，
 *      日志里没有不认识的表类型。
 *   7. CloseAdapter 之后建命令列表、再拆设备：建命令列表取到填表时记下的
 *      命令列表表句柄，适配器对象在设备销毁时才释放（释放行在销毁行之后）。
 *   8. 两台设备与 CloseAdapter 交错，最后一个引用放掉时才释放；先拆设备再关
 *      适配器时由 CloseAdapter 释放；建设备失败不加引用。
 *
 * 输入说明：1074 的 Type 与 DataSize（8 字节）、建设备的 Interface=0xC0050、
 * Version=0x6E0000、Flags=0、四张表的表类型与大小（992/600/56/32）、取表之后
 * 的能力类型与大小（1005/1062/1067/1059 的 4 字节、1002/1003 的 20 字节、1082
 * 的 16 字节、物理适配器个数 1）都是开发板实测值，按原样输入。日志走输出钩子
 * （d3d12_log_set_sink），不写日志文件。
 * 文档：D12-LOAD-DEV
 */

#include "d3d12_fake_rt.h"

#include "d3d12_caps.h"
#include "d3d12_fake_backend.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 收集器：每行原样存进线性缓冲，含前缀与行尾换行（写法同 d3d12_log_test.c）。 */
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

/* 缓冲里出现 needle。 */
static int
sink_contains(const char *needle)
{
   return strstr(sink_buf, needle) != NULL;
}

/* 缓冲里出现 needle 的次数。 */
static int
sink_count(const char *needle)
{
   const char *p = sink_buf;
   size_t len = strlen(needle);
   int n = 0;

   while ((p = strstr(p, needle)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

/* ---- 适配器引用计数的用例用的辅助 ----------------------------------------- */

/* 命令列表表的运行时表句柄：运行时不透明的值，取一个可分辨的假设值。 */
#define WALK_TABLE_HANDLE ((void *)0xA11CE5u)

/* 按运行时的做法经适配器函数建一台设备：大小问 pfnCalcPrivateDeviceSize，私有
 * 内存由"运行时"分配，入参取开发板实测的 Interface=0xC0050、Version=0x6E0000、
 * Flags=0。成功时 *priv_out 是设备的私有内存；失败时释放内存并返回驱动的返回
 * 值。 */
static HRESULT
walk_create_device(struct d3d12_fake_rt *rt, D3D12DDI_HADAPTER hAdapter,
                   void **priv_out)
{
   D3D12DDIARG_CALCPRIVATEDEVICESIZE calc;
   D3D12DDIARG_CREATEDEVICE_0109 args;
   SIZE_T size;
   void *priv;
   HRESULT hr;

   *priv_out = NULL;
   memset(&calc, 0, sizeof(calc));
   calc.Interface = 0x000C0050; /* 开发板实测 */
   calc.Version = 0x006E0000;   /* 开发板实测 */
   calc.Flags = 0;              /* 开发板实测 */
   size = rt->funcs.pfnCalcPrivateDeviceSize(hAdapter, &calc);
   if (size < sizeof(struct d3d12_device))
      return E_FAIL;
   priv = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
   if (priv == NULL)
      return E_OUTOFMEMORY;

   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = rt;
   args.Interface = 0x000C0050; /* 开发板实测 */
   args.Version = 0x006E0000;   /* 开发板实测 */
   args.pKTCallbacks = &rt->kt_cbs;
   args.hDrvDevice.pDrvPrivate = priv;
   args.p12UMCallbacks_0062 = &rt->um_cbs;
   args.Flags = 0;              /* 开发板实测 */
   hr = rt->funcs.pfnCreateDevice(hAdapter,
                                  (const D3D12DDIARG_CREATEDEVICE_0003 *)&args);
   if (FAILED(hr)) {
      HeapFree(GetProcessHeap(), 0, priv);
      return hr;
   }
   *priv_out = priv;
   return S_OK;
}

/* 经适配器函数销毁设备，再释放"运行时"的私有内存。 */
static void
walk_destroy_device(struct d3d12_fake_rt *rt, void *priv)
{
   D3D12DDI_HDEVICE hdevice;

   memset(&hdevice, 0, sizeof(hdevice));
   hdevice.pDrvPrivate = priv;
   rt->funcs.pfnDestroyDevice(hdevice);
   HeapFree(GetProcessHeap(), 0, priv);
}

/* 释放行："<入口名>: adapter <地址> released (last reference)"。 */
static void
released_line(char *out, size_t size, const char *where, const void *adapter)
{
   snprintf(out, size, "%s: adapter %p released (last reference)", where,
            adapter);
}

/* 7. CloseAdapter 之后建命令列表、再拆设备：适配器对象此时仍在，建命令列表
 * 经它取到填表时记下的 0 号命令列表表句柄并交给 pfnSetCommandListDDITableCb；
 * 对象在设备销毁时才释放，释放行写在销毁行之后。次序取开发板上运行时的做法：
 * 每次 D3D12CreateDevice 结束时调 CloseAdapter，应用随后建命令列表。 */
static void
case_close_then_command_list(void)
{
   static D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 list_table;
   struct d3d12_fake_rt rt;
   D3D12DDIARG_OPENADAPTER open_args;
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 list_args;
   D3D12DDI_HRTTABLE hrt_table;
   D3D12DDI_HDEVICE hdevice;
   D3D12DDI_HCOMMANDLIST hlist;
   D3D12DDI_HRTCOMMANDLIST hrtlist;
   const struct d3d12_fake_rt_cmdlist_cb *cb;
   char released[128];
   const char *close_line;
   const char *destroy_line;
   const char *release_line;
   void *list_mem = NULL;
   void *priv = NULL;
   SIZE_T list_size;

   sink_reset();
   d3d12_fake_rt_init(&rt);
   CHECK(d3d12_fake_rt_open(&rt, &open_args) == S_OK);
   memset(&hrt_table, 0, sizeof(hrt_table));
   hrt_table.handle = WALK_TABLE_HANDLE;
   /* 表类型与大小取开发板实测值（992、600），表号 0。 */
   CHECK(rt.funcs.pfnFillDDITable(open_args.hAdapter,
                                  D3D12DDI_TABLE_TYPE_DEVICE_CORE, &core,
                                  sizeof(core), 0, hrt_table) == S_OK);
   CHECK(rt.funcs.pfnFillDDITable(open_args.hAdapter,
                                  D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
                                  &list_table, sizeof(list_table), 0,
                                  hrt_table) == S_OK);
   CHECK(walk_create_device(&rt, open_args.hAdapter, &priv) == S_OK);
   CHECK(rt.funcs.pfnCloseAdapter(open_args.hAdapter) == S_OK);
   /* 关闭时设备还持有一个引用，对象不释放。 */
   CHECK(sink_contains("closed, live=1, device references=1"));
   CHECK(!sink_contains("released (last reference)"));
   if (priv == NULL)
      return;

   memset(&hdevice, 0, sizeof(hdevice));
   hdevice.pDrvPrivate = priv;
   memset(&list_args, 0, sizeof(list_args));
   list_args.Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT;
   list_args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE;
   list_args.ID = 1;
   list_size = core.pfnCalcPrivateCommandListSize(hdevice, &list_args);
   CHECK(list_size > 0);
   list_mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, list_size);
   CHECK(list_mem != NULL);
   if (list_mem != NULL) {
      memset(&hlist, 0, sizeof(hlist));
      hlist.pDrvPrivate = list_mem;
      memset(&hrtlist, 0, sizeof(hrtlist));
      hrtlist.handle = &rt; /* 回调经它取回记录 */
      d3d12_fake_rt_reset_records(&rt);
      CHECK(core.pfnCreateCommandList(hdevice, &list_args, hlist, hrtlist) ==
            S_OK);
      /* 选表回调收到的是填表时记下的句柄：读的是仍然存活的适配器对象。 */
      CHECK(d3d12_fake_rt_cmdlist_count(&rt) == 1);
      cb = d3d12_fake_rt_cmdlist(&rt, 0);
      CHECK(cb != NULL && cb->table == WALK_TABLE_HANDLE);
      CHECK(!sink_contains("has no command list table handle"));
      core.pfnDestroyCommandList(hdevice, hlist);
      HeapFree(GetProcessHeap(), 0, list_mem);
   }

   walk_destroy_device(&rt, priv);
   CHECK(d3d12_device_live_count() == 0);
   released_line(released, sizeof(released), "pfnDestroyDevice",
                 open_args.hAdapter.pDrvPrivate);
   close_line = strstr(sink_buf, "CloseAdapter: adapter ");
   destroy_line = strstr(sink_buf, "pfnDestroyDevice: device ");
   release_line = strstr(sink_buf, released);
   CHECK(close_line != NULL && destroy_line != NULL && release_line != NULL);
   CHECK(close_line && destroy_line && close_line < destroy_line);
   CHECK(destroy_line && release_line && destroy_line < release_line);
   CHECK(sink_count("released (last reference)") == 1);
}

/* 8. 两台设备与 CloseAdapter 交错：A 建、B 建、关适配器、A 拆、B 拆，最后一个
 * 引用（B 的）放掉时才释放；先拆设备再关适配器时由 CloseAdapter 释放；建设备
 * 失败不加引用，CloseAdapter 即释放。 */
static void
case_two_devices_interleaved(void)
{
   struct d3d12_fake_rt rt;
   D3D12DDIARG_OPENADAPTER open_args;
   char released[128];
   void *dev_a = NULL;
   void *dev_b = NULL;

   /* A、B 与 CloseAdapter 交错。 */
   sink_reset();
   d3d12_fake_rt_init(&rt);
   CHECK(d3d12_fake_rt_open(&rt, &open_args) == S_OK);
   CHECK(walk_create_device(&rt, open_args.hAdapter, &dev_a) == S_OK);
   CHECK(walk_create_device(&rt, open_args.hAdapter, &dev_b) == S_OK);
   CHECK(d3d12_device_live_count() == 2);
   CHECK(rt.funcs.pfnCloseAdapter(open_args.hAdapter) == S_OK);
   CHECK(sink_contains("closed, live=2, device references=2"));
   CHECK(!sink_contains("released (last reference)"));
   if (dev_a != NULL)
      walk_destroy_device(&rt, dev_a);
   CHECK(!sink_contains("released (last reference)"));
   if (dev_b != NULL)
      walk_destroy_device(&rt, dev_b);
   released_line(released, sizeof(released), "pfnDestroyDevice",
                 open_args.hAdapter.pDrvPrivate);
   CHECK(sink_count(released) == 1);
   CHECK(sink_count("released (last reference)") == 1);
   CHECK(d3d12_device_live_count() == 0);

   /* 先拆设备再关适配器：CloseAdapter 放掉最后一个引用。 */
   sink_reset();
   d3d12_fake_rt_init(&rt);
   CHECK(d3d12_fake_rt_open(&rt, &open_args) == S_OK);
   CHECK(walk_create_device(&rt, open_args.hAdapter, &dev_a) == S_OK);
   if (dev_a != NULL)
      walk_destroy_device(&rt, dev_a);
   CHECK(!sink_contains("released (last reference)"));
   CHECK(rt.funcs.pfnCloseAdapter(open_args.hAdapter) == S_OK);
   CHECK(sink_contains("closed, live=0, device references=0"));
   released_line(released, sizeof(released), "CloseAdapter",
                 open_args.hAdapter.pDrvPrivate);
   CHECK(sink_count(released) == 1);

   /* 建设备失败（第 1 步 kmod 设备回 E_OUTOFMEMORY）：不加引用，CloseAdapter
    * 放掉的就是最后一个。 */
   sink_reset();
   d3d12_fake_rt_init(&rt);
   CHECK(d3d12_fake_rt_open(&rt, &open_args) == S_OK);
   d3d12_fake_backend_fail_step(D3D12_FAKE_STEP_KMOD_DEVICE, E_OUTOFMEMORY);
   CHECK(walk_create_device(&rt, open_args.hAdapter, &dev_a) ==
         E_OUTOFMEMORY);
   d3d12_fake_backend_fail_step(-1, S_OK);
   CHECK(dev_a == NULL);
   CHECK(rt.funcs.pfnCloseAdapter(open_args.hAdapter) == S_OK);
   CHECK(sink_contains("closed, live=0, device references=0"));
   released_line(released, sizeof(released), "CloseAdapter",
                 open_args.hAdapter.pDrvPrivate);
   CHECK(sink_count(released) == 1);
   CHECK(d3d12_device_live_count() == 0);
}

int
main(void)
{
   static const struct d3d12_policy_input accept_input = {
      "d3d12walktest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
      NULL, NULL, NULL, NULL,
   };
   /* 能力回答的开关取缺省：等级上限是缺省的 11_0（逐项判定的 11_1 被压住），
    * 1074 与 1007 都回答 11_0。 */
   static const struct d3d12_caps_switches caps_defaults = { NULL, NULL };
   /* 通用级加只计算：对应开发板实测的 RK_D3D12_LEVEL=generic 与
    * RK_D3D12_COMPUTE_ONLY=1 两个环境开关。 */
   static const struct d3d12_caps_switches caps_generic = { "generic", "1" };
   /* 建设备之后的九次能力查询：类型与次序取开发板实测值。 */
   static const D3D12DDICAPS_TYPE generic_caps_types[] = {
      D3D12DDICAPS_TYPE_D3D12_OPTIONS, D3D12DDICAPS_TYPE_OPTIONS_0090,
      D3D12DDICAPS_TYPE_OPTIONS_0091, D3D12DDICAPS_TYPE_OPTIONS_0093,
      D3D12DDICAPS_TYPE_OPTIONS_0098, D3D12DDICAPS_TYPE_OPTIONS_0101,
      D3D12DDICAPS_TYPE_OPTIONS1_0103, D3D12DDICAPS_TYPE_OPTIONS_0109,
      D3D12DDICAPS_TYPE_OPTIONS_0110,
   };
   /* 核心级建设备之后的 11 类能力查询。 */
   static const D3D12DDICAPS_TYPE core_caps_types[] = {
      D3D12DDICAPS_TYPE_D3D12_OPTIONS, D3D12DDICAPS_TYPE_OPTIONS_0090,
      D3D12DDICAPS_TYPE_OPTIONS_0091, D3D12DDICAPS_TYPE_OPTIONS_0093,
      D3D12DDICAPS_TYPE_OPTIONS_0098, D3D12DDICAPS_TYPE_OPTIONS_0101,
      D3D12DDICAPS_TYPE_OPTIONS1_0103, D3D12DDICAPS_TYPE_OPTIONS_0109,
      D3D12DDICAPS_TYPE_OPTIONS_0110, D3D12DDICAPS_TYPE_SHADER,
      D3D12DDICAPS_TYPE_0011_SHADER_MODELS,
   };
   /* 取表之后的 7 类能力查询（节点映射在 1067 与 1002 之间）。
    * 通用级的第 1 类（1005）单独记录，其余 6 类与核心级相同。 */
   static const D3D12DDICAPS_TYPE post_caps_types[] = {
      D3D12DDICAPS_TYPE_ARCHITECTURE_INFO,
      D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY,
      D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS,
      D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE,
      D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS,
      D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES,
      D3D12DDICAPS_TYPE_OPTIONS_0102,
   };

   struct d3d12_fake_rt rt;
   struct d3d12_fake_rt_walk walk;
   struct d3d12_fake_rt_walk_generic gwalk;
   const struct d3d12_fake_rt_record *rec;
   D3DDDICB_ALLOCATE allocate;
   D3DDDICB_DEALLOCATE deallocate;
   D3D10DDI_HRTDEVICE hrtdevice;
   const char *close_line;
   const char *destroy_line;
   UINT round;
   UINT i;

   d3d12_log_set_sink(sink_collect, NULL);
   /* 建设备要建 PanVK 一侧的四个对象，PC 上没有本驱动的适配器：换成假后端，
    * 走完 d3d12_device_create 与 d3d12_device_destroy 的次序。 */
   d3d12_fake_backend_install();
   d3d12_policy_set_test_input(&accept_input);
   d3d12_caps_set_test_switches(&caps_defaults);

   /* ---- 1. 设备回调：每次都记一条，有返回值的返回预设值 ---- */

   sink_reset();
   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_reset_records(&rt);
   memset(&allocate, 0, sizeof(allocate));
   memset(&deallocate, 0, sizeof(deallocate));
   memset(&hrtdevice, 0, sizeof(hrtdevice));
   hrtdevice.handle = &rt;

   d3d12_fake_rt_set_device_hr(&rt, E_OUTOFMEMORY);
   CHECK(rt.kt_cbs.pfnAllocateCb((HANDLE)&rt, &allocate) == E_OUTOFMEMORY);
   CHECK(d3d12_fake_rt_device_calls(&rt) == 1);
   rec = d3d12_fake_rt_record(&rt, 0);
   CHECK(rec && strcmp(rec->name, "pfnAllocateCb") == 0);
   CHECK(rec && rec->hr == E_OUTOFMEMORY);

   CHECK(rt.kt_cbs.pfnDeallocateCb((HANDLE)&rt, &deallocate) == E_OUTOFMEMORY);
   CHECK(d3d12_fake_rt_device_calls(&rt) == 2);
   rec = d3d12_fake_rt_record(&rt, 1);
   CHECK(rec && strcmp(rec->name, "pfnDeallocateCb") == 0);
   CHECK(rec && rec->hr == E_OUTOFMEMORY);

   /* 无返回值的核心层回调记下收到的 HRESULT。 */
   rt.um_cbs.pfnSetErrorCb(hrtdevice, E_FAIL);
   CHECK(d3d12_fake_rt_device_calls(&rt) == 3);
   rec = d3d12_fake_rt_record(&rt, 2);
   CHECK(rec && strcmp(rec->name, "pfnSetErrorCb") == 0);
   CHECK(rec && rec->hr == E_FAIL);

   /* ---- 2. 核心级走全程一次：全部成功，全程没有设备回调 ---- */

   sink_reset();
   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_walk(&rt, 1, 0, &walk);
   CHECK(walk.open_adapter == S_OK);
   /* 开发板实测：建设备之前只查 1074（8 字节）。开关未设，回答缺省上限 11_0
    * （逐项判定的最高档 11_1 被上限压住）。 */
   CHECK(walk.get_caps_pipeline == S_OK);
   CHECK(walk.pipeline_level == (UINT)D3D12DDI_3DPIPELINELEVEL_11_0);
   CHECK(walk.get_versions_count == S_OK);
   CHECK(walk.version_count == 9);
   CHECK(walk.get_versions_fetch == S_OK);
   CHECK(walk.version_fetched == 0x000C0050006E0000ull);
   CHECK(walk.calc_device_size == sizeof(struct d3d12_device));
   CHECK(walk.create_device == S_OK);
   CHECK(walk.create_loops == 1);
   CHECK(walk.create_ok == 1);
   CHECK(walk.create_first_fail == S_OK);
   CHECK(walk.live_after_create == 1);
   /* 建设备之后的 11 类能力查询（1006、1077～1081、1013、1087、1088、1004、
    * 1012）全部成功，类型与次序同开发板实测。 */
   for (i = 0; i < D3D12_FAKE_RT_CORE_CAPS_COUNT; i++) {
      CHECK(walk.get_caps_after_create[i] == S_OK);
      CHECK(walk.caps_type_after_create[i] == core_caps_types[i]);
   }
   CHECK(walk.get_optional_tables == S_OK);
   CHECK(walk.fill_device_core == S_OK);
   CHECK(walk.fill_command_list == S_OK);
   CHECK(walk.fill_command_queue == S_OK);
   CHECK(walk.fill_extended_features == S_OK);
   CHECK(walk.call_extended_features == S_OK);
   /* 取表之后的 7 类能力查询（1005、1062、1067、1002、1003、1059、1082）全部
    * 成功，类型与次序同开发板实测；1082 的回答是描述符堆的最低值。 */
   for (i = 0; i < D3D12_FAKE_RT_CORE_POST_COUNT; i++) {
      CHECK(walk.get_caps_post_table[i] == S_OK);
      CHECK(walk.caps_type_post_table[i] == post_caps_types[i]);
   }
   CHECK(sink_contains("Type=1082 DataSize=16 answer=samplers=4080 "
                       "static_samplers=2048 views=1000000 samples_no_out=29"));
   /* 节点映射：1 个物理适配器，数组写满后是节点 0（桩实现时桩不写输出）。 */
   CHECK(walk.query_node_map == S_OK);
   CHECK(walk.node_map_count == 1);
   CHECK(walk.node_map_value == 0);
   CHECK(sink_contains("NumPhysicalAdapters=1, one node: map[0]=0"));
   CHECK(walk.live_after == 0);
   CHECK(walk.close_adapter == S_OK);
   CHECK(d3d12_device_live_count() == 0);
   /* 整个次序里只有打开适配器时的一次私有信息调用；全程没有设备回调。 */
   CHECK(d3d12_fake_rt_record_count(&rt) == 1);
   rec = d3d12_fake_rt_record(&rt, 0);
   CHECK(rec && strcmp(rec->name, "pfnQueryAdapterInfoCb") == 0);
   CHECK(rec && rec->hr == S_OK);
   CHECK(rec && rec->size ==
                  (unsigned)(RKG_QAI_PRIV_PAYLOAD_OFFSET +
                             RKG_QAI_VERSION_BYTES_HW));
   CHECK(d3d12_fake_rt_device_calls(&rt) == 0);
   /* 核心级这一路没有 1007，也没有 DXGI 表（日志里两者都没有）。 */
   CHECK(strstr(sink_buf, "Type=1007") == NULL);

   /* ---- 3. 同一适配器上建拆 50 次 ---- */

   sink_reset();
   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_walk(&rt, 50, 0, &walk);
   CHECK(walk.open_adapter == S_OK);
   CHECK(walk.create_loops == 50);
   CHECK(walk.create_ok == 50);
   CHECK(walk.create_first_fail == S_OK);
   CHECK(walk.live_after_create == 1);
   CHECK(walk.live_after == 0);
   CHECK(walk.close_adapter == S_OK);
   CHECK(d3d12_device_live_count() == 0);
   CHECK(d3d12_fake_rt_device_calls(&rt) == 0);

   /* ---- 4. 开关适配器各建拆一次连续 50 轮 ---- */

   sink_reset();
   d3d12_fake_rt_init(&rt);
   for (round = 0; round < 50; round++) {
      d3d12_fake_rt_walk(&rt, 1, 0, &walk);
      CHECK(walk.open_adapter == S_OK);
      CHECK(walk.create_ok == 1);
      CHECK(walk.live_after == 0);
      CHECK(walk.close_adapter == S_OK);
   }
   CHECK(d3d12_device_live_count() == 0);
   CHECK(d3d12_fake_rt_device_calls(&rt) == 0);
   CHECK(d3d12_fake_rt_record_count(&rt) == 50); /* 每轮一次私有信息调用 */

   /* ---- 5. CloseAdapter 先于 DestroyDevice ---- */

   sink_reset();
   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_walk(&rt, 1, 1, &walk);
   CHECK(walk.open_adapter == S_OK);
   CHECK(walk.create_ok == 1);
   CHECK(walk.live_after_create == 1);
   CHECK(walk.close_adapter == S_OK);
   /* 关适配器后再销毁设备：不崩溃，存活设备数回到 0。 */
   CHECK(walk.live_after == 0);
   CHECK(d3d12_device_live_count() == 0);
   CHECK(d3d12_fake_rt_device_calls(&rt) == 0);
   close_line = strstr(sink_buf, "CloseAdapter: adapter ");
   destroy_line = strstr(sink_buf, "pfnDestroyDevice: device ");
   CHECK(close_line != NULL);
   CHECK(destroy_line != NULL);
   CHECK(close_line && destroy_line && close_line < destroy_line);
   /* 关闭时设备还持有引用，对象在销毁设备时释放。 */
   CHECK(sink_contains("closed, live=1, device references=1"));
   CHECK(sink_contains("pfnDestroyDevice: adapter "));
   CHECK(sink_count("released (last reference)") == 1);

   /* ---- 6. 通用级加只计算这一条路：走到第 27 号表 ---- */

   sink_reset();
   d3d12_caps_set_test_switches(&caps_generic);
   d3d12_fake_rt_init(&rt);
   d3d12_fake_rt_walk_generic(&rt, &gwalk);
   d3d12_caps_set_test_switches(&caps_defaults);

   CHECK(gwalk.open_adapter == S_OK);
   /* 两个开关都生效：适配器打开时写的那一行（等级带来源）。 */
   CHECK(strstr(sink_buf, "caps level=1_0_GENERIC source=env "
                          "RK_D3D12_LEVEL=generic compute_only=1") != NULL);
   /* 能力查询：建设备之前只查 1074，回答普通级。 */
   CHECK(gwalk.get_caps_pipeline == S_OK);
   CHECK(gwalk.pipeline_level == (UINT)D3D12DDI_3DPIPELINELEVEL_1_0_GENERIC);
   CHECK(gwalk.get_versions_count == S_OK);
   CHECK(gwalk.version_count == 9);
   CHECK(gwalk.get_versions_fetch == S_OK);
   CHECK(gwalk.version_fetched == 0x000C0050006E0000ull);
   /* 建设备成功，之后九次能力查询到 1088 都成功，次序与开发板实测一致。 */
   CHECK(gwalk.create_device == S_OK);
   CHECK(gwalk.live_after_create == 1);
   for (i = 0; i < D3D12_FAKE_RT_GENERIC_CAPS_COUNT; i++) {
      CHECK(gwalk.get_caps_after_create[i] == S_OK);
      CHECK(gwalk.caps_type_after_create[i] == generic_caps_types[i]);
   }
   /* 这条路上运行时没有查 1007，也没有再查 1004 与 1012。 */
   CHECK(strstr(sink_buf, "Type=1007") == NULL);
   CHECK(strstr(sink_buf, "Type=1004") == NULL);
   CHECK(strstr(sink_buf, "Type=1012") == NULL);
   /* 可选表回 0 张，随后填四张表：设备核心、命令列表、命令队列与扩展特性。 */
   CHECK(gwalk.get_optional_tables == S_OK);
   CHECK(gwalk.fill_device_core == S_OK);
   CHECK(gwalk.fill_command_list == S_OK);
   CHECK(gwalk.fill_command_queue == S_OK);
   CHECK(gwalk.fill_extended_features == S_OK);
   CHECK(gwalk.call_extended_features == S_OK);
   /* 1005 成功；通用级多调一次格式支持，由格式能力入口回答：假 kmod 上
    * R8G8B8A8_UNORM 交回采样、颜色附件、存储图像与 4 采样，回答不是 0（不支持）。
    * 这台设备第一次算出格式 28 的答复，写一行 format caps 关键行（逐次的答复行
    * 只在详细开关下写）。 */
   CHECK(gwalk.get_caps_after_1005 == S_OK);
   CHECK(gwalk.check_format_flags != 0);
   CHECK(sink_contains("format caps: format 28: support 0x"));
   CHECK(strstr(sink_buf, "not supported, wrote 0") == NULL);
   /* 1062、1067 之后是节点映射，再是 1002、1003、1059、1082，全部成功，类型与
    * 次序同开发板实测。 */
   for (i = 0; i < D3D12_FAKE_RT_CORE_POST_COUNT - 1; i++) {
      CHECK(gwalk.get_caps_post_table[i] == S_OK);
      CHECK(gwalk.caps_type_post_table[i] == post_caps_types[i + 1]);
   }
   CHECK(sink_contains("Type=1082 DataSize=16 answer=samplers=4080 "
                       "static_samplers=2048 views=1000000 samples_no_out=29"));
   CHECK(gwalk.query_node_map == S_OK);
   CHECK(gwalk.node_map_count == 1);
   CHECK(gwalk.node_map_value == 0);
   CHECK(sink_contains("NumPhysicalAdapters=1, one node: map[0]=0"));
   CHECK(gwalk.live_after == 0);
   CHECK(gwalk.close_adapter == S_OK);
   CHECK(d3d12_device_live_count() == 0);
   /* 第 27 号表填好，不再是不认识的表类型。表大小是扩展特性表结构的 sizeof
    * （四个函数指针，32 位下是 16 字节）。 */
   CHECK(strstr(sink_buf, "unknown table type") == NULL);
   {
      char want[160];

      snprintf(want, sizeof(want),
               "pfnFillDDITable: filled extended features 0096 table, "
               "TableType=27 TableSize=%llu TableNum=0",
               (unsigned long long)sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096));
      CHECK(strstr(sink_buf, want) != NULL);
   }
   CHECK(d3d12_fake_rt_device_calls(&rt) == 0);

   /* ---- 7、8. 适配器对象的引用计数 ---- */

   case_close_then_command_list();
   case_two_devices_interleaved();

   d3d12_log_set_sink(NULL, NULL);
   d3d12_policy_set_test_input(NULL);
   d3d12_caps_set_test_switches(NULL);

   printf("d3d12_walk_test: %s (%d checks failed)\n", fails ? "FAIL" : "PASS",
          fails);
   return fails ? 1 : 0;
}
