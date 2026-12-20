/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 0114 档命令列表表的应用句柄入口的单测（meson test，套件 d3d12，名称按被测模
 * 块的文档号；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/
 * README.md）。
 *
 * 被测代码在 d3d12_ddi_bypass.cpp。用例与模块文档
 * rk3588gpu-win/docs/d3d12/loading/ddi-tables/ 的"应用句柄入口"一节逐条对应：
 *   1. 填一次 0114 档的命令列表表（600 字节，开发板实测的表大小），36 个同型项
 *      与按 0110 档填出的基表同一成员相同，39 个换型项非空且不是基表的函数
 *      （全部由函数模板生成）；
 *   2. 0110 档的命令列表表与填两次的基表逐字节相同（0114 档的加入不改 0110 档
 *      的表）；
 *   3. 六个记录函数装进基表快照后经 0114 表调用：记录到的命令列表句柄是头里的
 *      驱动对象指针，管线状态、根签名与状态对象各是它们自己头里的驱动对象指
 *      针，根签名头为空时交空句柄，参数原样传到底；
 *   4. pfnOMSetDepthBounds 的 NaN：Min、Max 各自换成 0，非 NaN 的取值原样；
 *   5. 每个入口第一次调用时写一行 "runtime bypass entry first used: <成员名>"，
 *      之后不再写、不计数；
 *   6. 版本档表报告 9 项，最高档 0118（0x000C005000760000），最低档 0110
 *      （0x000C0050006E0000）。
 *
 * 输入说明：应用句柄的头按 D3D12DDI_RUNTIME_BYPASS_HEADER 构造（第一个成员是表
 * 指针，第二个是驱动对象指针，测试的驱动对象是几个可分辨的静态变量的地址）；
 * 表大小 600 是开发板实测的 TableSize（TableType=1 TableSize=600）；0114 表的
 * 结构大小按头文件的 75 项算。日志走输出钩子（d3d12_log_set_sink），不写日志
 * 文件。
 */
// 文档：D12-LOAD-DDI

#include "d3d12_ddi_bypass.h"

#include "d3d12_ddi_members.h"
#include "d3d12_ddi_tables.h"
#include "d3d12_ddi_version.h"
#include "d3d12_log.h"

#include <limits>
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
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;
   size_t len = strlen(sub);

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

/* 记录函数的驱动对象：几个可分辨的静态变量，地址即头里的 pDriverObject。 */
static int fake_command_list_object;
static int fake_pipeline_state_object;
static int fake_state_object_object;
static int fake_root_signature_object;

/* 记录函数收到的值。 */
static const void *rec_command_list;
static D3D12DDI_HPIPELINESTATE rec_pipeline_state;
static D3D12DDI_HSTATEOBJECT_0054 rec_state_object;
static D3D12DDI_HROOTSIGNATURE rec_root_signature;
static UINT rec_draw[4];
static UINT rec_vertex_start_slot;
static UINT rec_vertex_view_count;
static const D3D12DDI_VERTEX_BUFFER_VIEW *rec_vertex_views;
static FLOAT rec_depth_min;
static FLOAT rec_depth_max;

static VOID APIENTRY
record_draw_instanced(D3D12DDI_HCOMMANDLIST hCommandList,
                      UINT vertex_count_per_instance, UINT instance_count,
                      UINT start_vertex_location, UINT start_instance_location)
{
   rec_command_list = hCommandList.pDrvPrivate;
   rec_draw[0] = vertex_count_per_instance;
   rec_draw[1] = instance_count;
   rec_draw[2] = start_vertex_location;
   rec_draw[3] = start_instance_location;
}

static VOID APIENTRY
record_set_pipeline_state(D3D12DDI_HCOMMANDLIST hCommandList,
                          D3D12DDI_HPIPELINESTATE hPipelineState)
{
   rec_command_list = hCommandList.pDrvPrivate;
   rec_pipeline_state = hPipelineState;
}

static VOID APIENTRY
record_set_graphics_root_signature(D3D12DDI_HCOMMANDLIST hCommandList,
                                   D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   rec_command_list = hCommandList.pDrvPrivate;
   rec_root_signature = hRootSignature;
}

static VOID APIENTRY
record_set_pipeline_state1(D3D12DDI_HCOMMANDLIST hCommandList,
                           D3D12DDI_HSTATEOBJECT_0054 hStateObject)
{
   rec_command_list = hCommandList.pDrvPrivate;
   rec_state_object = hStateObject;
}

static VOID APIENTRY
record_om_set_depth_bounds(D3D12DDI_HCOMMANDLIST hCommandList, FLOAT min,
                           FLOAT max)
{
   rec_command_list = hCommandList.pDrvPrivate;
   rec_depth_min = min;
   rec_depth_max = max;
}

static VOID APIENTRY
record_ia_set_vertex_buffers(D3D12DDI_HCOMMANDLIST hCommandList,
                             UINT start_slot, UINT num_views,
                             const D3D12DDI_VERTEX_BUFFER_VIEW *pViews)
{
   rec_command_list = hCommandList.pDrvPrivate;
   rec_vertex_start_slot = start_slot;
   rec_vertex_view_count = num_views;
   rec_vertex_views = pViews;
}

/* 应用侧的对象头与句柄。头里的 pInterfaceVtable 在本驱动里不读，写成空。 */
static D3D12DDI_RUNTIME_BYPASS_HEADER list_header;
static D3D12DDI_RUNTIME_BYPASS_HEADER pipeline_state_header;
static D3D12DDI_RUNTIME_BYPASS_HEADER state_object_header;
static D3D12DDI_RUNTIME_BYPASS_HEADER root_signature_header;
static D3D12DDI_RUNTIME_BYPASS_HEADER empty_header;

static D3D12DDI_API_HCOMMANDLIST
api_command_list(void)
{
   D3D12DDI_API_HCOMMANDLIST handle;

   handle.pDrvPrivate = &list_header;
   return handle;
}

int
main(void)
{
   static struct d3d12_ddi_tables_state state;
   /* 基表（0108 版）与 0114 版表：开发板实测的命令列表表大小是 600（64 位），
    * 0114 版按头文件的 75 项算，两版大小相同。 */
   static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 base_list;
   static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 base_list_again;
   static D3D12DDI_COMMAND_LIST_FUNCS_3D_0114 list_0114;
   const D3D12DDI_HRTTABLE h = {NULL};
   static const D3D12DDI_VERTEX_BUFFER_VIEW views[2] = {
      {0x1000, 64, 0},
      {0x2000, 128, 1},
   };
   const FLOAT nan_value = std::numeric_limits<FLOAT>::quiet_NaN();
   char expected[128];
   UINT64 reported[9];
   unsigned count;

   d3d12_log_set_sink(sink_collect, NULL);
   sink_reset();
   d3d12_log_reset_for_test();

   CHECK(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114) == 75 * sizeof(void *));
   CHECK(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114) ==
         sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108));

   list_header.pInterfaceVtable = NULL;
   list_header.pDriverObject = &fake_command_list_object;
   pipeline_state_header.pInterfaceVtable = NULL;
   pipeline_state_header.pDriverObject = &fake_pipeline_state_object;
   state_object_header.pInterfaceVtable = NULL;
   state_object_header.pDriverObject = &fake_state_object_object;
   root_signature_header.pInterfaceVtable = NULL;
   root_signature_header.pDriverObject = &fake_root_signature_object;
   empty_header.pInterfaceVtable = NULL;
   empty_header.pDriverObject = NULL;

   /* ---- 1. 0114 档填表：600 字节，同型 36 项与基表相同，换型 39 项是入口 --- */

   memset(&state, 0, sizeof(state));
   state.build = 114;
   memset(&list_0114, 0, sizeof(list_0114));
   CHECK(d3d12_ddi_tables_fill(&state, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
                               &list_0114, sizeof(list_0114), 0, h) == S_OK);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: filled command list table, TableType=1 "
            "TableSize=%llu TableNum=0",
            (unsigned long long)sizeof(list_0114));
   CHECK(sink_contains(expected));

   /* 0110 档的基表填两次：两次逐字节相同（与当前实现一致）。 */
   memset(&state, 0, sizeof(state));
   state.build = 110;
   memset(&base_list, 0, sizeof(base_list));
   memset(&base_list_again, 0, sizeof(base_list_again));
   CHECK(d3d12_ddi_tables_fill(&state, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
                               &base_list, sizeof(base_list), 0, h) == S_OK);
   CHECK(d3d12_ddi_tables_fill(&state, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
                               &base_list_again, sizeof(base_list_again), 0,
                               h) == S_OK);
   CHECK(memcmp(&base_list, &base_list_again, sizeof(base_list)) == 0);

   /* 36 个同型项与基表同一成员相同（名单由生成脚本算出）。 */
#define CHECK_SAME(name, index) CHECK(list_0114.name == base_list.name);
   D3D12_DDI_COMMAND_LIST_0114_SAME(CHECK_SAME)
#undef CHECK_SAME

   /* 39 个换型项非空且不是基表同一槽位的函数（0114 档的表里装的是本模块的入
    * 口，基表里是桩或区的实现）。 */
#define CHECK_CHANGED(name, index)                                           \
   CHECK(list_0114.name != NULL);                                            \
   CHECK((void *)list_0114.name != (void *)base_list.name);
   D3D12_DDI_COMMAND_LIST_0114_CHANGED(CHECK_CHANGED)
#undef CHECK_CHANGED

   /* ---- 2. 记录函数装进快照，经 0114 表调用 -------------------------------- */

   base_list.pfnDrawInstanced = record_draw_instanced;
   base_list.pfnSetPipelineState = record_set_pipeline_state;
   base_list.pfnSetGraphicsRootSignature = record_set_graphics_root_signature;
   base_list.pfnSetPipelineState1 = record_set_pipeline_state1;
   base_list.pfnOMSetDepthBounds = record_om_set_depth_bounds;
   base_list.pfnIASetVertexBuffers = record_ia_set_vertex_buffers;
   d3d12_ddi_bypass_snapshot(&base_list);
   sink_reset();

   /* 命令列表句柄：记录到的是头里的 pDriverObject。 */
   rec_command_list = NULL;
   list_0114.pfnDrawInstanced(api_command_list(), 3, 1, 0, 0);
   CHECK(rec_command_list == &fake_command_list_object);
   CHECK(rec_draw[0] == 3);
   CHECK(rec_draw[1] == 1);
   CHECK(rec_draw[2] == 0);
   CHECK(rec_draw[3] == 0);

   /* 管线状态句柄：换成它自己头里的 pDriverObject。 */
   rec_command_list = NULL;
   rec_pipeline_state.pDrvPrivate = NULL;
   {
      D3D12DDI_API_HPIPELINESTATE hPipelineState;

      hPipelineState.pDrvPrivate = &pipeline_state_header;
      list_0114.pfnSetPipelineState(api_command_list(), hPipelineState);
   }
   CHECK(rec_command_list == &fake_command_list_object);
   CHECK(rec_pipeline_state.pDrvPrivate == &fake_pipeline_state_object);

   /* 根签名句柄：非空头换成自己的 pDriverObject。 */
   rec_command_list = NULL;
   rec_root_signature.pDrvPrivate = (void *)0x1;
   {
      D3D12DDI_API_HROOTSIGNATURE hRootSignature;

      hRootSignature.pDrvPrivate = &root_signature_header;
      list_0114.pfnSetGraphicsRootSignature(api_command_list(), hRootSignature);
   }
   CHECK(rec_command_list == &fake_command_list_object);
   CHECK(rec_root_signature.pDrvPrivate == &fake_root_signature_object);

   /* 根签名头为空：交空句柄（头文件的 GetDriverRootSignatureHandle 对空头交空
    * 句柄），入口不崩。 */
   rec_root_signature.pDrvPrivate = (void *)0x1;
   {
      D3D12DDI_API_HROOTSIGNATURE hRootSignature;

      hRootSignature.pDrvPrivate = &empty_header;
      list_0114.pfnSetGraphicsRootSignature(api_command_list(), hRootSignature);
   }
   CHECK(rec_root_signature.pDrvPrivate == NULL);

   /* 状态对象句柄（pfnSetPipelineState1）。 */
   rec_command_list = NULL;
   rec_state_object.pDrvPrivate = NULL;
   {
      D3D12DDI_API_HSTATEOBJECT hStateObject;

      hStateObject.pDrvPrivate = &state_object_header;
      list_0114.pfnSetPipelineState1(api_command_list(), hStateObject);
   }
   CHECK(rec_command_list == &fake_command_list_object);
   CHECK(rec_state_object.pDrvPrivate == &fake_state_object_object);

   /* 顶点缓冲：起点槽、个数与指针原样传到底。 */
   rec_command_list = NULL;
   rec_vertex_start_slot = 0xFFFFFFFFu;
   rec_vertex_view_count = 0;
   rec_vertex_views = NULL;
   list_0114.pfnIASetVertexBuffers(api_command_list(), 0, 2, views);
   CHECK(rec_command_list == &fake_command_list_object);
   CHECK(rec_vertex_start_slot == 0);
   CHECK(rec_vertex_view_count == 2);
   CHECK(rec_vertex_views == views);

   /* ---- 3. 深度边界的 NaN：各自换成 0 ----------------------------------- */

   rec_depth_min = -1.0f;
   rec_depth_max = -1.0f;
   list_0114.pfnOMSetDepthBounds(api_command_list(), nan_value, 1.0f);
   CHECK(rec_command_list == &fake_command_list_object);
   CHECK(rec_depth_min == 0.0f);
   CHECK(rec_depth_max == 1.0f);

   rec_depth_min = -1.0f;
   rec_depth_max = -1.0f;
   list_0114.pfnOMSetDepthBounds(api_command_list(), 0.25f, nan_value);
   CHECK(rec_depth_min == 0.25f);
   CHECK(rec_depth_max == 0.0f);

   rec_depth_min = -1.0f;
   rec_depth_max = -1.0f;
   list_0114.pfnOMSetDepthBounds(api_command_list(), 0.25f, 0.75f);
   CHECK(rec_depth_min == 0.25f);
   CHECK(rec_depth_max == 0.75f);

   /* 图画两次：入口第一次调用时写一行，之后不再写。 */
   list_0114.pfnDrawInstanced(api_command_list(), 3, 1, 0, 0);
   CHECK(sink_count("runtime bypass entry first used: pfnDrawInstanced") == 1);

   /* 调用过的六个入口各写一行，没调用的入口不写。 */
   CHECK(sink_contains("runtime bypass entry first used: pfnSetPipelineState"));
   CHECK(sink_contains(
      "runtime bypass entry first used: pfnSetGraphicsRootSignature"));
   CHECK(sink_contains("runtime bypass entry first used: pfnSetPipelineState1"));
   CHECK(sink_contains("runtime bypass entry first used: pfnOMSetDepthBounds"));
   CHECK(sink_contains("runtime bypass entry first used: pfnIASetVertexBuffers"));
   CHECK(sink_contains("runtime bypass entry first used: pfnDispatch") == 0);
   /* 入口只用 d3d12_log 写一次，不进"只写一次"登记表，也不进汇总行。 */
   CHECK(sink_count("runtime bypass entry first used:") == 6);
   CHECK(sink_contains("summary") == 0);

   /* ---- 4. 报告的版本：9 项，最高 0118 ----------------------------------- */

   count = d3d12_ddi_version_reported(D3D12_DDI_BUILD_HIGHEST, reported,
                                      sizeof(reported) / sizeof(reported[0]));
   CHECK(count == 9);
   CHECK(reported[0] == D3D12DDI_SUPPORTED_0118);
   CHECK(reported[0] == 0x000C005000760000ull);
   CHECK(reported[1] == 0x000C005000750000ull);
   CHECK(reported[2] == 0x000C005000740000ull);
   CHECK(reported[3] == 0x000C005000730000ull);
   CHECK(reported[4] == 0x000C005000720000ull);
   CHECK(reported[5] == 0x000C005000710000ull);
   CHECK(reported[6] == 0x000C005000700000ull);
   CHECK(reported[7] == 0x000C0050006F0000ull);
   CHECK(reported[8] == 0x000C0050006E0000ull);
   CHECK(D3D12_DDI_BUILD_HIGHEST == 118);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_ddi_bypass_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
