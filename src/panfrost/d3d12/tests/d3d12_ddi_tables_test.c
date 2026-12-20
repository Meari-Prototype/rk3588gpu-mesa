/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 填表入口的单测（meson test，套件 d3d12，名称按被测模块的文档号加组名；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_ddi_tables.c。用例与模块文档
 * rk3588gpu-win/docs/d3d12/loading/ddi-tables/ 的"表大小""按区填表"与 reference.md 的日志行
 * 逐条对应：
 *   1. 五种必需表按结构大小各填一次，填完后抽查的项非空；DXGI 表的伽马能力、
 *      呈现时长、驻留集修剪、显示模式、资源优先级与资源驻留六项、让出与收回
 *      四项在填表后是呈现区的实现，不是桩；设备核心表的私有数据大小与命令列表
 *      表的呈现一项也是实现（Blt 也是实现）；命令列表表按表号
 *      记下运行时表句柄（0 与 1 各一个），表号 2 返回 E_INVALIDARG 且不改已记
 *      的句柄。
 *   1b. 渲染通道函数表（表类型 20，0053 版两项）：按
 *      sizeof(D3D12DDI_RENDER_PASS_FUNCS_0053) 填满两项且指向
 *      d3d12_cmd_list_begin_render_pass 与 d3d12_cmd_list_end_render_pass，写一行
 *      filled 行；大小减 8 返回 E_INVALIDARG 并写期望大小。
 *   2. 必需表的大小取结构大小、减 8、加 8、0：等于时 S_OK，其余 E_INVALIDARG；
 *      DXGI 取 1.4（168）、1.6.1（176）两种大小各一次，另取 160、184、0。
 *   3. 表类型 0～27（含头文件没有的 5、6、18）与 100：不认识的类型返回
 *      E_NOTIMPL，按类型只写一行（5、6、7、10、18、100 与 0～27 里其余没有
 *      结构的，共 16 个；20 是渲染通道函数表，已认识）。
 *   9b. 视频表按启用的 VIDEO 特性版本取结构：没有启用记录时设备视频、处理列表
 *      与编码列表按 30 的基表版装并写一行说明；启用 30 时与未启用时逐字节相同；
 *      启用 44 时设备视频按 0110 版（22 项与基表同一成员相同，第 7、8、23、24
 *      项是本包的四个入口）、处理列表按 0106 版（与基表同大小）、编码列表按
 *      0103 版（152 字节，x86 76）；编码列表的基表大小在 44 下拒绝、新大小在
 *      30 下拒绝；设备视频两个版本同大小，216 字节在两版下都拒绝。
 *   4. pTable 为空返回 E_INVALIDARG，同一表类型只写一行。
 *   5. 同一表类型重复 1,000 次只写 1 行，汇总行记 x1000。
 *   6. pfnGetOptionalDDITables 的移交：*puEntries 置 0；puEntries 为空返回
 *      E_INVALIDARG。
 *   7. 一次只填一张表：设备核心表、命令列表表与命令队列表各自单独填出的内容，
 *      与三张表同时交给十一个区填出的内容逐字节相同；命令队列表的五项与命令
 *      列表表的 pfnSetPredication、pfnCopyTiles 是实现，不是桩。
 *   8. 有确定答复的查询：设备核心表的节点映射、驱动匹配标识、元命令三项、
 *      pfnGetMipPacking 与光线追踪、工作图两个 void 查询是各区的真函数，答复
 *      按 SDK（见该组的说明）；三个平铺入口写入参行与前 8 个区域/范围，
 *      pfnGetMipPacking 写出资源描述（无效时写 unknown）。设备核心表第 117 项
 *      pfnCreateSamplerFeedbackUnorderedAccessView 由 textures 区装上实现，与只
 *      填桩的表不同。
 *   8b. 命令列表表下标 60～62 的三个加速结构入口由 command_lists 区装上：与桩
 *      不同、调用时不崩溃，写出入参行（两份几何、内联构建后信息、顶层结构的
 *      实例地址）与一行"尚未实现"的原因，同一原因第二次调用只计数；下标 63、
 *      64 的 pfnSetPipelineState1 与 pfnDispatchRays 由同一区换成
 *      d3d12_cmd_rays.c 的实现，不再是桩（行为用例在 d3d12_cmd_rays_test 里）；
 *      下标 67 的 pfnDispatchMesh 由 command_lists 区换成 d3d12_cmd_draw.c 的
 *      实现，不再是桩。
 *   9. 视频表：七种表类型（4、11、12、13、14、21、22）按结构大小各填一次，
 *      填完后每一项非空，每种第一次一行 filled 行；各差 8 字节返回 E_INVALIDARG
 *      并写期望大小；三张视频列表表（12、14、21）的表号只收 0，表号 1 返回
 *      E_INVALIDARG 且不改已记的句柄；三个句柄分别记下输入的值，3D 列表表的
 *      两个句柄不受影响；表类型 7、10 与头文件没有的 18 照旧返回 E_NOTIMPL。
 *   9c. 第 83 项 pfnRetrieveShaderComment 由 pipelines 区换成
 *      d3d12_shader_comment_retrieve，不再是桩。
 *   9d. 第 118～120 项（pfnCreateAmplificationShader、pfnCreateMeshShader、
 *      pfnCalcPrivateMeshShaderSize）由 pipelines 区换成 d3d12_shader.c 的
 *      实现，不再是桩。
 *   14. 0114 档的命令列表表：按 0114 版结构大小（600 字节）填一次，同型 36 项
 *      与按 0110 档填出的基表同一成员相同，换型 39 项是应用句柄入口（非空、与
 *      基表同一槽位不同）；0110 档填出的表两次逐字节相同（0114 档的加入不改
 *      0110 档）；加 8 字节在 0110 与 0114 两档下都拒绝。
 *   15. 0115～0118 档的核心表：0115 档按 0113 版装（1024 字节），第 39、40 项
 *      是 0112 档的栅栏入口；0116 档的第 39、40 项是本档的入口；0117 与 0118
 *      档填出的表与 0116 档逐字节相同；1000 字节在 0115 与 0116 档下都拒绝。
 *
 * 输入说明：表类型与命令列表表号按头文件的全部取值输入，表大小按结构大小与
 * 相邻值输入；第 7 组照开发板实测的调用输入（TableType=0 TableSize=992、
 * TableType=1 TableSize=600、TableType=2 TableSize=56，TableNum 都是 0，每次
 * 一张表）；视频表与运行时表句柄是运行时不透明的值，用例取可分辨
 * 的假设值（本包尚无开发板实测的填表调用）。日志走输出钩子
 * （d3d12_log_set_sink），不写日志文件。
 */
// 文档：D12-LOAD-DDI

#include "d3d12_ddi_tables.h"

#include "d3d12_adapter.h"
#include "d3d12_app_state.h"
#include "d3d12_asd_ddi.h"
#include "d3d12_cmd_bundle.h"
#include "d3d12_cmd_draw.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_rays.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_resolve.h"
#include "d3d12_cmd_rpass.h"
#include "d3d12_cmd_rtas.h"
#include "d3d12_cmd_signature.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_core_ver.h"
#include "d3d12_ddi_members.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_dxgi.h"
#include "d3d12_fence.h"
#include "d3d12_format_support.h"
#include "d3d12_pipeline_library.h"
#include "d3d12_present.h"
#include "d3d12_queue.h"
#include "d3d12_resource.h"
#include "d3d12_rt_state_object.h"
#include "d3d12_texture_view.h"
#include "d3d12_log.h"
#include "d3d12_shader.h"
#include "d3d12_shader_comment.h"
#include "d3d12_video_ddi_ver.h"

#include <stdio.h>
#include <string.h>

extern VOID APIENTRY
d3d12_queue_update_tile_mappings(
   D3D12DDI_HCOMMANDQUEUE hCommandQueue,
   D3D12DDI_HRESOURCE hResource,
   UINT NumTiledResourceRegions,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *pResourceRegionStartCoords,
   const D3D12DDI_TILE_REGION_SIZE *pResourceRegionSizes,
   D3D12DDI_HHEAP hHeap,
   UINT NumRanges,
   const D3D12DDI_TILE_RANGE_FLAGS *pRangeFlags,
   const UINT *pHeapStartOffsets,
   const UINT *pRangeTileCounts,
   D3D12DDI_TILE_MAPPING_FLAGS Flags);

extern VOID APIENTRY
d3d12_queue_copy_tile_mappings(
   D3D12DDI_HCOMMANDQUEUE hCommandQueue,
   D3D12DDI_HRESOURCE hDstResource,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *pDstRegionStartCoord,
   D3D12DDI_HRESOURCE hSrcResource,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *pSrcRegionStartCoord,
   const D3D12DDI_TILE_REGION_SIZE *pRegionSize,
   D3D12DDI_TILE_MAPPING_FLAGS Flags);

extern VOID APIENTRY
d3d12_cmd_list_copy_tiles(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HRESOURCE hResource,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *pRegionStartCoord,
   const D3D12DDI_TILE_REGION_SIZE *pRegionSize,
   D3D12DDI_HRESOURCE hBuffer,
   UINT64 BufferStartOffsetInBytes,
   D3D12DDI_TILE_COPY_FLAGS Flags);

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
   d3d12_log_reset_for_test();
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* 子串出现的次数，断言"同一原因只写第一次"与"每张表第一次写一行"用。 */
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

/* 五种必需表共用一个缓冲：填表只写本次那张表，联合体保证指针按结构对齐。
 * 视频五张表（成员数最多的是设备视频表 26 项）也放进同一个联合体；渲染通道
 * 函数表（表类型 20，两项）同样放进来。 */
union d3d12_test_tables {
   D3D12DDI_DEVICE_FUNCS_CORE_0109 device_core;
   D3D12DDI_DEVICE_FUNCS_CORE_0111 device_core_0111;
   D3D12DDI_DEVICE_FUNCS_CORE_0112 device_core_0112;
   D3D12DDI_DEVICE_FUNCS_CORE_0113 device_core_0113;
   D3D12DDI_DEVICE_FUNCS_CORE_0116 device_core_0116;
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 command_list;
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0114 command_list_0114;
   D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 command_queue;
   DXGI1_4_DDI_BASE_FUNCTIONS dxgi_1_4;
   DXGI1_6_1_DDI_BASE_FUNCTIONS dxgi_1_6_1;
   D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 extended_features;
   D3D12DDI_RENDER_PASS_FUNCS_0053 render_pass;
   D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 video_device;
   D3D12DDI_DEVICE_FUNCS_VIDEO_0110 video_device_0110;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 video_decode_list;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 video_process_list;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0106 video_process_list_0106;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 video_encode_list;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0103 video_encode_list_0103;
   D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 video_queue;
};

static struct d3d12_ddi_tables_state state;
static union d3d12_test_tables table;

static D3D12DDI_HRTTABLE
handle_with(UINT_PTR value)
{
   D3D12DDI_HRTTABLE h;

   h.handle = (void *)value;
   return h;
}

static HRESULT
fill(D3D12DDI_TABLE_TYPE tableType, void *pTable, SIZE_T tableSize,
     UINT uTableNum, D3D12DDI_HRTTABLE hTable)
{
   return d3d12_ddi_tables_fill(&state, tableType, pTable, tableSize,
                                uTableNum, hTable);
}

/* ---- 1. 四种必需表与命令列表表号 ---- */

static void
case_fill_all(void)
{
   const D3D12DDI_HRTTABLE h0 = handle_with(0x100);
   const D3D12DDI_HRTTABLE h1 = handle_with(0x200);
   const D3D12DDI_HRTTABLE h2 = handle_with(0x300);

   memset(&state, 0, sizeof(state));
   sink_reset();

   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, &table.device_core,
              sizeof(table.device_core), 0, h0) == S_OK);
   /* 两个格式入口由 textures 区换成实现，不再是桩。 */
   CHECK(table.device_core.pfnCheckFormatSupport ==
         d3d12_format_check_support);
   CHECK(table.device_core.pfnCheckMultisampleQualityLevels ==
         d3d12_format_check_multisample_quality_levels);
   /* 呈现用的私有数据大小由呈现区换成实现。 */
   CHECK(table.device_core.pfnGetPresentPrivateDriverDataSize ==
         d3d12_present_private_data_size);

   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &table.command_list,
              sizeof(table.command_list), 0, h0) == S_OK);
   CHECK(table.command_list.pfnDrawInstanced != NULL);
   /* 命令列表表的呈现与 Blt 两项由呈现区换成实现，pfnCopyTiles 是平铺入口。 */
   CHECK(table.command_list.pfnPresent == d3d12_present_present);
   CHECK(table.command_list.pfnBlt == d3d12_present_blt);
   CHECK(table.command_list.pfnCopyTiles == d3d12_cmd_list_copy_tiles);
   CHECK(state.command_list[0].handle == h0.handle);
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &table.command_list,
              sizeof(table.command_list), 1, h1) == S_OK);
   CHECK(state.command_list[1].handle == h1.handle);

   /* 表号 2 越界：返回 E_INVALIDARG，已记的两个句柄不变。 */
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &table.command_list,
              sizeof(table.command_list), 2, h2) == E_INVALIDARG);
   CHECK(state.command_list[0].handle == h0.handle);
   CHECK(state.command_list[1].handle == h1.handle);
   CHECK(sink_contains("command list table number out of range"));
   CHECK(sink_contains("TableNum=2"));
   CHECK(sink_contains("range 0..1"));

   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D, &table.command_queue,
              sizeof(table.command_queue), 0, h0) == S_OK);
   CHECK(table.command_queue.pfnExecuteCommandLists ==
         d3d12_queue_execute_command_lists);
   CHECK(table.command_queue.pfnUpdateTileMappings ==
         d3d12_queue_update_tile_mappings);
   CHECK(table.command_queue.pfnCopyTileMappings ==
         d3d12_queue_copy_tile_mappings);

   CHECK(fill(D3D12DDI_TABLE_TYPE_DXGI, &table.dxgi_1_4,
              sizeof(DXGI1_4_DDI_BASE_FUNCTIONS), 0, h0) == S_OK);
   /* 呈现区的十六项是本模块的实现，不是桩。 */
   CHECK(table.dxgi_1_4.pfnPresent == d3d12_dxgi_present);
   CHECK(table.dxgi_1_4.pfnGetGammaCaps == d3d12_dxgi_get_gamma_caps);
   CHECK(table.dxgi_1_4.pfnCheckPresentDurationSupport ==
         d3d12_dxgi_check_present_duration_support);
   CHECK(table.dxgi_1_4.pfnTrimResidencySet == d3d12_dxgi_trim_residency_set);
   CHECK(table.dxgi_1_4.pfnSetDisplayMode == d3d12_dxgi_set_display_mode);
   CHECK(table.dxgi_1_4.pfnSetResourcePriority ==
         d3d12_dxgi_set_resource_priority);
   CHECK(table.dxgi_1_4.pfnQueryResourceResidency ==
         d3d12_dxgi_query_resource_residency);
   CHECK(table.dxgi_1_4.pfnOfferResources == d3d12_dxgi_offer_resources);
   CHECK(table.dxgi_1_4.pfnReclaimResources == d3d12_dxgi_reclaim_resources);
   CHECK(fill(D3D12DDI_TABLE_TYPE_DXGI, &table.dxgi_1_6_1,
              sizeof(DXGI1_6_1_DDI_BASE_FUNCTIONS), 0, h0) == S_OK);
   CHECK(table.dxgi_1_6_1.pfnPresent == d3d12_dxgi_present);
   CHECK(table.dxgi_1_6_1.pfnGetGammaCaps == d3d12_dxgi_get_gamma_caps);
   CHECK(table.dxgi_1_6_1.pfnCheckPresentDurationSupport ==
         d3d12_dxgi_check_present_duration_support);
   CHECK(table.dxgi_1_6_1.pfnTrimResidencySet == d3d12_dxgi_trim_residency_set);
   CHECK(table.dxgi_1_6_1.pfnSetDisplayMode == d3d12_dxgi_set_display_mode);
   CHECK(table.dxgi_1_6_1.pfnSetResourcePriority ==
         d3d12_dxgi_set_resource_priority);
   CHECK(table.dxgi_1_6_1.pfnQueryResourceResidency ==
         d3d12_dxgi_query_resource_residency);
   CHECK(table.dxgi_1_6_1.pfnOfferResources1 == d3d12_dxgi_offer_resources1);
   CHECK(table.dxgi_1_6_1.pfnReclaimResources == d3d12_dxgi_reclaim_resources);
   CHECK(table.dxgi_1_6_1.pfnReclaimResources1 ==
         d3d12_dxgi_reclaim_resources1);

   /* 扩展特性表（表类型 27）：四项都非空。 */
   CHECK(fill(D3D12DDI_TABLE_TYPE_0096_EXTENDED_FEATURES, &table.extended_features,
              sizeof(table.extended_features), 0, h0) == S_OK);
   CHECK(table.extended_features.pfnGetSupportedExtendedFeatures != NULL);
   CHECK(table.extended_features.pfnGetSupportedExtendedFeatureVersions != NULL);
   CHECK(table.extended_features.pfnEnableExtendedFeature != NULL);
   CHECK(table.extended_features.pfnSetExtendedFeatureCallbacks != NULL);

   /* 每张表第一次填时写一行；第二次填同一类型不再写。 */
   CHECK(sink_count("pfnFillDDITable: filled device core table") == 1);
   CHECK(sink_count("pfnFillDDITable: filled command list table") == 1);
   CHECK(sink_count("pfnFillDDITable: filled command queue table") == 1);
   CHECK(sink_count("pfnFillDDITable: filled DXGI table") == 1);
   CHECK(sink_count("pfnFillDDITable: filled extended features 0096 table") == 1);
}

/* ---- 1b. 渲染通道函数表（表类型 20） ---------------------------------------- */

/* 表类型 20 的 0053 版两项（pfnBeginRenderPass、pfnEndRenderPass）：大小按
 * sizeof(D3D12DDI_RENDER_PASS_FUNCS_0053)（64 位 16 字节，32 位 8 字节）时填满
 * 两项且指向 d3d12_cmd_rpass.c 的两个入口；不论扩展特性 10 是否报出都填（填表
 * 路径不看开关）。大小 8（本机为减 8 字节）返回 E_INVALIDARG 并写期望大小。 */
static void
case_render_pass_table(void)
{
   const D3D12DDI_HRTTABLE h = handle_with(0x100);
   char expected[160];

   memset(&state, 0, sizeof(state));
   sink_reset();
   memset(&table.render_pass, 0, sizeof(table.render_pass));
   CHECK(fill(D3D12DDI_TABLE_TYPE_0043_RENDER_PASS, &table.render_pass,
              sizeof(table.render_pass), 0, h) == S_OK);
   CHECK(table.render_pass.pfnBeginRenderPass ==
         d3d12_cmd_list_begin_render_pass);
   CHECK(table.render_pass.pfnEndRenderPass == d3d12_cmd_list_end_render_pass);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: filled render pass 0053 table, TableType=20 "
            "TableSize=%llu TableNum=0",
            (unsigned long long)sizeof(D3D12DDI_RENDER_PASS_FUNCS_0053));
   CHECK(sink_contains(expected));

   /* 大小不对（本机减 8 字节；32 位实体上是 8 字节的一半，用例只在 x64 上编）。 */
   CHECK(fill(D3D12DDI_TABLE_TYPE_0043_RENDER_PASS, &table.render_pass,
              sizeof(table.render_pass) - 8, 0, h) == E_INVALIDARG);
   snprintf(expected, sizeof(expected), "TableType=20 TableSize=%llu Expected=%llu",
            (unsigned long long)(sizeof(D3D12DDI_RENDER_PASS_FUNCS_0053) - 8),
            (unsigned long long)sizeof(D3D12DDI_RENDER_PASS_FUNCS_0053));
   CHECK(sink_contains(expected));
   CHECK(sink_count("pfnFillDDITable: invalid size: TableType=20") == 1);
}

/* 开发板实测的三次调用（64 位实体）：大小 992、600、56，表号 0。三个表结构里
 * 只有函数指针，32 位实体的大小是它们的一半：496、300、28 [推断：按同一份头文件
 * 的成员名单推算]。 */
#if defined(_WIN64)
#define CORE_TABLE_SIZE  992
#define LIST_TABLE_SIZE  600
#define QUEUE_TABLE_SIZE 56
#else
#define CORE_TABLE_SIZE  496
#define LIST_TABLE_SIZE  300
#define QUEUE_TABLE_SIZE 28
#endif

/* ---- 7. 一次只填一张表 ---- */

/* 运行时每次调用只给一张表，填表时容器里其余表的指针为空。某个区若以另一张
 * 表非空为前提，它在这张表里的项就留在桩上，而把几张表同时交给区函数的单测
 * 查不出来。本组把两种填法的结果逐字节比较。 */
static void
case_fill_one_table_at_a_time(void)
{
   static D3D12DDI_DEVICE_FUNCS_CORE_0109 one_core, all_core;
   static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 one_list, all_list;
   static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 one_queue, all_queue;
   const D3D12DDI_HRTTABLE h = handle_with(0x100);
   struct d3d12_ddi_tables all;

   memset(&state, 0, sizeof(state));
   sink_reset();

   /* 开发板实测的三次调用（64 位实体）：大小 992、600、56，表号 0。 */
   CHECK(sizeof(one_core) == CORE_TABLE_SIZE);
   CHECK(sizeof(one_list) == LIST_TABLE_SIZE);
   CHECK(sizeof(one_queue) == QUEUE_TABLE_SIZE);
   memset(&one_core, 0, sizeof(one_core));
   memset(&one_list, 0, sizeof(one_list));
   memset(&one_queue, 0, sizeof(one_queue));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, &one_core, CORE_TABLE_SIZE, 0,
              h) == S_OK);
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &one_list, LIST_TABLE_SIZE,
              0, h) == S_OK);
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D, &one_queue,
              QUEUE_TABLE_SIZE, 0, h) == S_OK);

   /* 对照：三张表先填满桩，再同时交给十一个区（次序同 d3d12_ddi_tables.c）。 */
   d3d12_ddi_stubs_device_core(&all_core);
   d3d12_ddi_stubs_command_list(&all_list);
   d3d12_ddi_stubs_command_queue(&all_queue);
   memset(&all, 0, sizeof(all));
   all.device_core = &all_core;
   all.command_list = &all_list;
   all.command_queue = &all_queue;
   d3d12_ddi_area_memory(&all);
   d3d12_ddi_area_textures(&all);
   d3d12_ddi_area_descriptors(&all);
   d3d12_ddi_area_root_signature(&all);
   d3d12_ddi_area_pipelines(&all);
   d3d12_ddi_area_command_lists(&all);
   d3d12_ddi_area_queues(&all);
   d3d12_ddi_area_queries(&all);
   d3d12_ddi_area_indirect(&all);
   d3d12_ddi_area_present(&all);
   d3d12_ddi_area_video(&all);

   CHECK(memcmp(&one_core, &all_core, sizeof(one_core)) == 0);
   CHECK(memcmp(&one_list, &all_list, sizeof(one_list)) == 0);
   CHECK(memcmp(&one_queue, &all_queue, sizeof(one_queue)) == 0);

   /* 命令队列表：五项是实现，两个占位是空指针。 */
   CHECK(one_queue.pfnExecuteCommandLists ==
         d3d12_queue_execute_command_lists);
   CHECK(one_queue.pfnUpdateTileMappings ==
         d3d12_queue_update_tile_mappings);
   CHECK(one_queue.pfnCopyTileMappings == d3d12_queue_copy_tile_mappings);
   CHECK(one_queue.pfnSignalFence == d3d12_fence_signal);
   CHECK(one_queue.pfnWaitForFence == d3d12_fence_wait);
   CHECK(one_queue.pfnUnused == NULL);
   CHECK(one_queue.pfnUnused2 == NULL);
   {
      static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 stub_queue;

      d3d12_ddi_stubs_command_queue(&stub_queue);
      CHECK(one_queue.pfnUpdateTileMappings !=
            stub_queue.pfnUpdateTileMappings);
      CHECK(one_queue.pfnCopyTileMappings != stub_queue.pfnCopyTileMappings);
   }

   /* 命令列表表：清除谓词与呈现的入口是实现；重放的入口 pfnExecuteBundle
    * （下标 15）指向命令包模块的重放函数，相邻的下标 14 与 16 不变，下标 12
    * 的 pfnCopyTiles 是实现（不再是桩）；三个动态状态入口（70～72）是实现。 */
   CHECK(one_list.pfnSetPredication == d3d12_cmd_list_set_predication);
   CHECK(one_list.pfnPresent == d3d12_present_present);
   CHECK(one_list.pfnExecuteBundle == d3d12_cmd_bundle_execute);
   CHECK(one_list.pfnResourceResolveSubresource ==
         d3d12_cmd_list_resolve_subresource);
   CHECK(one_list.pfnExecuteIndirect == d3d12_cmd_list_execute_indirect);
   {
      static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 stub_list;

      d3d12_ddi_stubs_command_list(&stub_list);
      CHECK(one_list.pfnCopyTiles == d3d12_cmd_list_copy_tiles);
      CHECK(one_list.pfnCopyTiles != stub_list.pfnCopyTiles);
      /* 三个动态状态入口（下标 70～72）与视图实例掩码（57）是实现，不再是桩。 */
      CHECK(one_list.pfnOmSetFrontAndBackStencilRef ==
            d3d12_cmd_list_om_set_front_and_back_stencil_ref);
      CHECK(one_list.pfnRSSetDepthBias == d3d12_cmd_list_rs_set_depth_bias);
      CHECK(one_list.pfnIASetIndexBufferStripCutValue ==
            d3d12_cmd_list_ia_set_index_buffer_strip_cut_value);
      CHECK(one_list.pfnSetViewInstanceMask ==
            d3d12_cmd_list_set_view_instance_mask);
      CHECK(one_list.pfnOmSetFrontAndBackStencilRef !=
            stub_list.pfnOmSetFrontAndBackStencilRef);
      CHECK(one_list.pfnRSSetDepthBias != stub_list.pfnRSSetDepthBias);
      CHECK(one_list.pfnIASetIndexBufferStripCutValue !=
            stub_list.pfnIASetIndexBufferStripCutValue);
      CHECK(one_list.pfnSetViewInstanceMask !=
            stub_list.pfnSetViewInstanceMask);
      /* 网格绘制（下标 67）由 command_lists 区换成 d3d12_cmd_draw.c 的实现，
       * 不再是桩。 */
      CHECK(one_list.pfnDispatchMesh == d3d12_cmd_list_dispatch_mesh);
      CHECK(one_list.pfnDispatchMesh != stub_list.pfnDispatchMesh);
   }

   /* 设备核心表：呈现用的私有数据大小是实现。 */
   CHECK(one_core.pfnGetPresentPrivateDriverDataSize ==
         d3d12_present_private_data_size);

   /* 桩的对照：只填桩的命令队列表里，提交一项不是实现。 */
   d3d12_ddi_stubs_command_queue(&all_queue);
   CHECK(all_queue.pfnExecuteCommandLists !=
         d3d12_queue_execute_command_lists);
}

/* ---- 2. 表大小：结构大小、减 8、加 8、0 ---- */

static void
case_sizes(void)
{
   const D3D12DDI_HRTTABLE h = handle_with(0x100);
   const struct {
      D3D12DDI_TABLE_TYPE type;
      SIZE_T size;
      void *ptr;
   } required[] = {
      { D3D12DDI_TABLE_TYPE_DEVICE_CORE,
        sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0109), &table.device_core },
      { D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
        sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108), &table.command_list },
      { D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D,
        sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001), &table.command_queue },
      { D3D12DDI_TABLE_TYPE_0096_EXTENDED_FEATURES,
        sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096), &table.extended_features },
      { D3D12DDI_TABLE_TYPE_0043_RENDER_PASS,
        sizeof(D3D12DDI_RENDER_PASS_FUNCS_0053), &table.render_pass },
   };
   char expected[64];
   size_t i;

   sink_reset();
   for (i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
      CHECK(fill(required[i].type, required[i].ptr, required[i].size, 0, h) ==
            S_OK);
      CHECK(fill(required[i].type, required[i].ptr, required[i].size - 8, 0,
                 h) == E_INVALIDARG);
      CHECK(fill(required[i].type, required[i].ptr, required[i].size + 8, 0,
                 h) == E_INVALIDARG);
      CHECK(fill(required[i].type, required[i].ptr, 0, 0, h) == E_INVALIDARG);
   }

   /* DXGI：168（1.4）与 176（1.6.1）各一次，另有三个不成立的大小。 */
   CHECK(fill(D3D12DDI_TABLE_TYPE_DXGI, &table.dxgi_1_4,
              sizeof(DXGI1_4_DDI_BASE_FUNCTIONS), 0, h) == S_OK);
   CHECK(fill(D3D12DDI_TABLE_TYPE_DXGI, &table.dxgi_1_6_1,
              sizeof(DXGI1_6_1_DDI_BASE_FUNCTIONS), 0, h) == S_OK);
   CHECK(fill(D3D12DDI_TABLE_TYPE_DXGI, &table.dxgi_1_6_1,
              sizeof(DXGI1_4_DDI_BASE_FUNCTIONS) - 8, 0, h) == E_INVALIDARG);
   CHECK(fill(D3D12DDI_TABLE_TYPE_DXGI, &table.dxgi_1_6_1,
              sizeof(DXGI1_6_1_DDI_BASE_FUNCTIONS) + 8, 0, h) == E_INVALIDARG);
   CHECK(fill(D3D12DDI_TABLE_TYPE_DXGI, &table.dxgi_1_6_1, 0, 0, h) ==
         E_INVALIDARG);

   /* 每个表类型只写一行大小不符的行：三个必需表、扩展特性表、渲染通道表与
    * DXGI 共 6 行。 */
   CHECK(sink_count("pfnFillDDITable: invalid size") == 6);
   snprintf(expected, sizeof(expected), "Expected=%llu",
            (unsigned long long)sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0109));
   CHECK(sink_contains(expected));
   snprintf(expected, sizeof(expected), "Expected=%llu",
            (unsigned long long)sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096));
   CHECK(sink_contains(expected));
   snprintf(expected, sizeof(expected), "Expected=%llu",
            (unsigned long long)sizeof(D3D12DDI_RENDER_PASS_FUNCS_0053));
   CHECK(sink_contains(expected));
   snprintf(expected, sizeof(expected), "Expected=%llu or %llu",
            (unsigned long long)sizeof(DXGI1_4_DDI_BASE_FUNCTIONS),
            (unsigned long long)sizeof(DXGI1_6_1_DDI_BASE_FUNCTIONS));
   CHECK(sink_contains(expected));
}

/* ---- 3. 表类型 0～27 与 100 ---- */

static void
case_table_types(void)
{
   const D3D12DDI_HRTTABLE h = handle_with(0x100);
   int unknown = 0;
   int i;
   char expected[160];

   memset(&state, 0, sizeof(state));
   sink_reset();
   for (i = 0; i <= 27; i++) {
      const D3D12DDI_TABLE_TYPE type = (D3D12DDI_TABLE_TYPE)i;
      SIZE_T size = sizeof(table.device_core);
      HRESULT hr;
      int known;

      if (type == D3D12DDI_TABLE_TYPE_DEVICE_CORE)
         size = sizeof(table.device_core);
      else if (type == D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D)
         size = sizeof(table.command_list);
      else if (type == D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D)
         size = sizeof(table.command_queue);
      else if (type == D3D12DDI_TABLE_TYPE_DXGI)
         size = sizeof(DXGI1_6_1_DDI_BASE_FUNCTIONS);
      else if (type == D3D12DDI_TABLE_TYPE_0096_EXTENDED_FEATURES)
         size = sizeof(table.extended_features);
      else if (type == D3D12DDI_TABLE_TYPE_0043_RENDER_PASS)
         size = sizeof(table.render_pass);
      else if (type == D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO)
         size = sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0);
      else if (type == D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_DECODE)
         size = sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094);
      else if (type == D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS)
         size = sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094);
      else if (type == D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE)
         size = sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094);
      else if (type == D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_DECODE ||
               type == D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_PROCESS ||
               type == D3D12DDI_TABLE_TYPE_0053_COMMAND_QUEUE_VIDEO_ENCODE)
         size = sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020);
      else
         unknown++;

      hr = fill(type, &table.device_core, size, 0, h);
      known = (type == D3D12DDI_TABLE_TYPE_DEVICE_CORE ||
               type == D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D ||
               type == D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D ||
               type == D3D12DDI_TABLE_TYPE_DXGI ||
               type == D3D12DDI_TABLE_TYPE_0096_EXTENDED_FEATURES ||
               type == D3D12DDI_TABLE_TYPE_0043_RENDER_PASS ||
               type == D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO ||
               type == D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_DECODE ||
               type == D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS ||
               type == D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE ||
               type == D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_DECODE ||
               type == D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_PROCESS ||
               type == D3D12DDI_TABLE_TYPE_0053_COMMAND_QUEUE_VIDEO_ENCODE);
      if (known) {
         CHECK(hr == S_OK);
      } else {
         CHECK(hr == E_NOTIMPL);
      }
   }
   CHECK(fill((D3D12DDI_TABLE_TYPE)100, &table.device_core,
              sizeof(table.device_core), 0, h) == E_NOTIMPL);
   unknown++;

   /* 头文件没有的 5、6、18 与本驱动不收的 7、10 也在 0～27 里；不认识的共
    * 15 + 1 个（20 是渲染通道函数表，已认识）。 */
   CHECK(unknown == 16);
   CHECK(sink_count("pfnFillDDITable: unknown table type") == unknown);
   CHECK(sink_contains("TableType=5"));
   CHECK(sink_contains("TableType=6"));
   CHECK(sink_contains("TableType=18"));
   CHECK(sink_contains("TableType=100"));
   /* 表类型 27 已经不是不认识的类型：没有 unknown 行，但有 filled 行。 */
   CHECK(!sink_contains("unknown table type: TableType=27"));
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: filled extended features 0096 table, "
            "TableType=27 TableSize=%llu TableNum=0",
            (unsigned long long)sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096));
   CHECK(sink_contains(expected));
}

/* ---- 4. pTable 为空 ---- */

static void
case_null_table(void)
{
   const D3D12DDI_HRTTABLE h = handle_with(0x100);

   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, NULL,
              sizeof(table.device_core), 0, h) == E_INVALIDARG);
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, NULL,
              sizeof(table.device_core), 0, h) == E_INVALIDARG);
   CHECK(sink_count("pfnFillDDITable: invalid argument: pTable is NULL") == 1);
   CHECK(sink_contains("TableType=0"));
   CHECK(sink_contains("TableNum=0"));

   /* 扩展特性表同样返回 E_INVALIDARG，并写自己的表类型。 */
   CHECK(fill(D3D12DDI_TABLE_TYPE_0096_EXTENDED_FEATURES, NULL,
              sizeof(table.extended_features), 0, h) == E_INVALIDARG);
   CHECK(sink_count("pfnFillDDITable: invalid argument: pTable is NULL") == 2);
   CHECK(sink_contains("TableType=27"));
}

/* ---- 5. 同一表类型重复 1,000 次 ---- */

static void
case_repeat(void)
{
   const D3D12DDI_HRTTABLE h = handle_with(0x100);
   int i;

   sink_reset();
   for (i = 0; i < 1000; i++) {
      if (fill((D3D12DDI_TABLE_TYPE)5, &table.device_core,
               sizeof(table.device_core), 0, h) != E_NOTIMPL) {
         CHECK(0);
         break;
      }
   }
   CHECK(sink_count("pfnFillDDITable: unknown table type") == 1);

   /* 计数汇总由 CloseAdapter 写出；这里直接调汇总入口核对条目。 */
   d3d12_log_summary("UnitTest");
   CHECK(sink_contains("d3d12_ddi_tables_fill:5 x1000"));
}

/* ---- 8. 有确定答复的查询 ---- */

/* 设备核心表上本驱动不支持、但答复确定的八个查询，经 pfnFillDDITable 填表后
 * 是各区的真函数，不是桩（与只填桩的表逐项比较），答复：
 * - pfnQueryNodeMap：1 个物理适配器映射到节点 0，3 个时多出的两项写 HIDE_NODE
 *   （0xffffffff，[SDK: um/d3d12umddi.h]），数组之外不写；个数为 0 或数组
 *   为空时写一行原因、不写数组；
 * - pfnCheckDriverMatchingIdentifier：开发板实测（层级为 0 时运行时把本项交给
 *   驱动，d3d12_rtas 一节）：类型 0 与 GUID、版本数据全 0 的标识
 *   返回 UNSUPPORTED_TYPE（1）。入口先读适配器回答的层级，为 0 时不核对标识、不调后
 *   端；
 *   类型 1（应用特定驱动状态）按本驱动数据块的匹配标识回答，与开关无关；表外
 *   取值 2 返回 UNSUPPORTED_TYPE，每种类型写一行；
 * - pfnEnumerateMetaCommands：*pNumMetaCommands 输入 7 与 0 都写成 0，返回 S_OK；
 *   计数指针为空返回 E_INVALIDARG；
 * - pfnEnumerateMetaCommandParameters：Stage 取 SDK 枚举的 CREATION、
 *   INITIALIZATION、EXECUTION 三个值，都返回 E_INVALIDARG 并把个数写 0；
 * - 四个带 _Out_ 的 void 查询（pfnGetMipPacking、
 *   pfnGetMetaCommandRequiredParameterInfo、
 *   pfnGetRaytracingAccelerationStructurePrebuildInfo、
 *   pfnGetWorkGraphMemoryRequirements）：输出先填 0xAA，调用后全为 0；光线追踪
 *   的入参 Type 取 SDK 枚举的 TOP_LEVEL 与 BOTTOM_LEVEL，另按开发板实测的入参
 *   （Type=1、Flags=0x3、NumDescs=2）输入一遍，层级为 0 时三个字节数写 0 并写
 *   原因。本用例没有打开适配器，进程内的光线追踪层级为 0，两项按不支持的答复
 *   核对；真实实现会解引用设备句柄并向后端取驱动匹配标识，而本用例的设备句柄是
 *   假设的指针。*/
static int
all_zero(const void *p, size_t size)
{
   const unsigned char *b = (const unsigned char *)p;
   size_t i;

   for (i = 0; i < size; i++) {
      if (b[i] != 0)
         return 0;
   }
   return 1;
}

static void
case_definite_queries(void)
{
   static const D3D12DDI_META_COMMAND_PARAMETER_STAGE stages[] = {
      D3D12DDI_META_COMMAND_PARAMETER_STAGE_CREATION,
      D3D12DDI_META_COMMAND_PARAMETER_STAGE_INITIALIZATION,
      D3D12DDI_META_COMMAND_PARAMETER_STAGE_EXECUTION,
   };
   static const D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE rt_types[] = {
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL,
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL,
   };
   static D3D12DDI_DEVICE_FUNCS_CORE_0109 stub_core;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 *core = &table.device_core;
   D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054 ident;
   D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 rt_inputs;
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO_0054 prebuild;
   D3D12DDI_WORK_GRAPH_MEMORY_REQUIREMENTS_0108 wg;
   D3D12DDIARG_META_COMMAND_REQUIRED_PARAMETER_INFO param_info;
   D3D12DDI_HDEVICE hdevice;
   D3D12DDI_HRESOURCE hresource;
   D3D12DDI_HMETACOMMAND_0052 hmeta;
   D3D12DDI_HSTATEOBJECT_0054 hstate;
   const D3D12DDI_HRTTABLE h = handle_with(0x100);
   UINT map[4];
   UINT count;
   UINT packed;
   UINT tiles;
   GUID id;
   size_t i;
   /* 光线追踪的两项查询按适配器回答的层级回答（d3d12_adapter_rt_tier）。本用例没
    * 有打开适配器，进程内的层级为 0，两项核"不支持"这一档的答复：真实实现要解引用
    * 设备句柄并向后端取驱动匹配标识，而本用例的设备句柄是假设的指针。
    *
    * 守卫：这一档依赖"本进程到这里还没打开过适配器"。将来若有用例先打开适配器，
    * 层级会变成 11，两项查询静默改走真实实现并解引用假设的句柄，因此先断言层级是
    * 0 并写出实际取值与后果。 */
   if (d3d12_adapter_rt_tier() != 0) {
      fprintf(stderr,
              "FAIL: the raytracing tier of this process is %u, expected 0 (no "
              "adapter opened yet); the two raytracing queries would take the "
              "real path and dereference the fake device handle\n",
              d3d12_adapter_rt_tier());
      fails++;
   }

   memset(&state, 0, sizeof(state));
   memset(&hdevice, 0, sizeof(hdevice));
   memset(&hresource, 0, sizeof(hresource));
   memset(&hmeta, 0, sizeof(hmeta));
   memset(&hstate, 0, sizeof(hstate));
   hdevice.pDrvPrivate = (void *)0x1234;
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0, h) ==
         S_OK);
   d3d12_ddi_stubs_device_core(&stub_core);
   CHECK(core->pfnQueryNodeMap != stub_core.pfnQueryNodeMap);
   CHECK(core->pfnCalcPrivateOpenedHeapAndResourceSizes !=
         stub_core.pfnCalcPrivateOpenedHeapAndResourceSizes);
   CHECK(core->pfnOpenHeapAndResource != stub_core.pfnOpenHeapAndResource);
   CHECK(core->pfnCheckDriverMatchingIdentifier !=
         stub_core.pfnCheckDriverMatchingIdentifier);
   /* 打开私有大小的两项确实已装表：回答堆与资源两个非零大小，不落到桩上。 */
   {
      D3D12DDIARG_OPENHEAP_0003 open_desc;
      D3D12DDI_HPROTECTEDRESOURCESESSION_0030 open_session;
      D3D12DDI_HEAP_AND_RESOURCE_SIZES open_sizes;

      memset(&open_desc, 0, sizeof(open_desc));
      memset(&open_session, 0, sizeof(open_session));
      open_sizes = core->pfnCalcPrivateOpenedHeapAndResourceSizes(
         hdevice, &open_desc, open_session);
      CHECK(open_sizes.Heap != 0 && open_sizes.Resource != 0);
      CHECK(!sink_contains("ddi stub: device core "
                           "pfnCalcPrivateOpenedHeapAndResourceSizes"));
   }
   CHECK(core->pfnEnumerateMetaCommands != stub_core.pfnEnumerateMetaCommands);
   CHECK(core->pfnEnumerateMetaCommandParameters !=
         stub_core.pfnEnumerateMetaCommandParameters);
   CHECK(core->pfnGetMetaCommandRequiredParameterInfo !=
         stub_core.pfnGetMetaCommandRequiredParameterInfo);
   CHECK(core->pfnGetMipPacking != stub_core.pfnGetMipPacking);
   /* 设备核心表第 117 项由 textures 区装上采样器反馈的无序访问视图入口：与只
    * 填桩的表不同，指向 d3d12_texture_view.c 的实现。 */
   CHECK(core->pfnCreateSamplerFeedbackUnorderedAccessView !=
         stub_core.pfnCreateSamplerFeedbackUnorderedAccessView);
   CHECK(core->pfnCreateSamplerFeedbackUnorderedAccessView ==
         d3d12_sampler_feedback_unordered_access_view_create);
   CHECK(core->pfnGetRaytracingAccelerationStructurePrebuildInfo !=
         stub_core.pfnGetRaytracingAccelerationStructurePrebuildInfo);
   CHECK(core->pfnGetWorkGraphMemoryRequirements !=
         stub_core.pfnGetWorkGraphMemoryRequirements);
   /* 四个属性入口由 pipelines 区与三个建/拆入口一起装：不再是桩。 */
   CHECK(core->pfnGetShaderIdentifier != stub_core.pfnGetShaderIdentifier);
   CHECK(core->pfnGetShaderStackSize != stub_core.pfnGetShaderStackSize);
   CHECK(core->pfnGetPipelineStackSize != stub_core.pfnGetPipelineStackSize);
   CHECK(core->pfnSetPipelineStackSize != stub_core.pfnSetPipelineStackSize);
   CHECK(core->pfnSetBackgroundProcessingMode !=
         stub_core.pfnSetBackgroundProcessingMode);
   CHECK(core->pfnSetBackgroundProcessingMode == d3d12_bgp_set_mode);
   /* 追加的两项（第 115、116 项）由 pipelines 区装上光追状态对象一侧的实现：不再是
    * 桩，也不回桩的 E_NOTIMPL 与 64 字节。 */
   CHECK(core->pfnCalcPrivateAddToStateObjectSize !=
         stub_core.pfnCalcPrivateAddToStateObjectSize);
   CHECK(core->pfnCalcPrivateAddToStateObjectSize ==
         d3d12_rt_state_object_calc_private_add_size);
   CHECK(core->pfnAddToStateObject != stub_core.pfnAddToStateObject);
   CHECK(core->pfnAddToStateObject == d3d12_rt_state_object_add);
   /* 元命令的建立仍是桩。 */
   CHECK(core->pfnCreateMetaCommand == stub_core.pfnCreateMetaCommand);

   /* 节点映射。 */
   sink_reset();
   memset(map, 0xAA, sizeof(map));
   core->pfnQueryNodeMap(hdevice, 1, map);
   CHECK(map[0] == 0 && map[1] == 0xAAAAAAAAu);
   CHECK(sink_contains("NumPhysicalAdapters=1, one node: map[0]=0"));
   memset(map, 0xAA, sizeof(map));
   core->pfnQueryNodeMap(hdevice, 3, map);
   CHECK(map[0] == 0 && map[1] == 0xffffffffu && map[2] == 0xffffffffu);
   CHECK(map[3] == 0xAAAAAAAAu);
   CHECK(sink_contains("map entries 1..2 set to HIDE_NODE (0xffffffff)"));
   memset(map, 0xAA, sizeof(map));
   core->pfnQueryNodeMap(hdevice, 0, map);
   CHECK(map[0] == 0xAAAAAAAAu);
   CHECK(sink_contains("pfnQueryNodeMap: invalid argument: device ") &&
         sink_contains("NumPhysicalAdapters=0 pMap=non-NULL, nothing written"));
   core->pfnQueryNodeMap(hdevice, 1, NULL);
   CHECK(sink_count("pfnQueryNodeMap: invalid argument") == 1);
   CHECK(!sink_contains("ddi stub: device core pfnQueryNodeMap"));

   /* 驱动匹配标识：开发板实测的输入（类型 0、GUID 与版本数据全 0）返回
    * UNSUPPORTED_TYPE；开关回答 0 时不核对标识、不调后端（设备句柄是假设的
    * 指针，真实实现里这一档也不会解引用它）。类型 1 是应用特定驱动状态，与开关
    * 无关：全 0 的标识不是本驱动的数据块，返回 UNRECOGNIZED（2）。表外类型 2 返返回
    * UNSUPPORTED_TYPE。每种类型写一行。 */
   memset(&ident, 0, sizeof(ident));
   CHECK(core->pfnCheckDriverMatchingIdentifier(
            hdevice, D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE,
            &ident) == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE);
   CHECK(core->pfnCheckDriverMatchingIdentifier(
            hdevice, D3D12DDI_SERIALIZED_DATA_APPLICATION_SPECIFIC_DRIVER_STATE,
            &ident) == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED);
   CHECK(core->pfnCheckDriverMatchingIdentifier(
            hdevice, D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE,
            &ident) == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE);
   CHECK(core->pfnCheckDriverMatchingIdentifier(
            hdevice, (D3D12DDI_SERIALIZED_DATA_TYPE)2, &ident) ==
         D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE);
   CHECK(sink_count("pfnCheckDriverMatchingIdentifier: device ") == 3);
   CHECK(sink_contains("SerializedDataType=0 pIdentifier=non-NULL"));
   CHECK(sink_contains("SerializedDataType=1 pIdentifier=non-NULL"));
   CHECK(sink_contains("application specific driver state, return "
                       "D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED (2)"));
   CHECK(sink_contains("SerializedDataType=2 pIdentifier=non-NULL"));

   /* 类型 1 的另三种标识：本驱动数据块的头 → COMPATIBLE_WITH_DEVICE（0）；版本数据
    * 改为格式版本 2 → INCOMPATIBLE_VERSION（3）；标识为空 → UNRECOGNIZED（2）。 */
   memcpy(&ident, d3d12_app_state_blob, sizeof(ident));
   CHECK(core->pfnCheckDriverMatchingIdentifier(
            hdevice, D3D12DDI_SERIALIZED_DATA_APPLICATION_SPECIFIC_DRIVER_STATE,
            &ident) == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE);
   ident.DriverOpaqueVersioningData[0] = 2;
   CHECK(core->pfnCheckDriverMatchingIdentifier(
            hdevice, D3D12DDI_SERIALIZED_DATA_APPLICATION_SPECIFIC_DRIVER_STATE,
            &ident) == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_INCOMPATIBLE_VERSION);
   CHECK(core->pfnCheckDriverMatchingIdentifier(
            hdevice, D3D12DDI_SERIALIZED_DATA_APPLICATION_SPECIFIC_DRIVER_STATE,
            NULL) == D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED);

   /* 元命令枚举：先取个数，报 0 个。 */
   count = 7;
   CHECK(core->pfnEnumerateMetaCommands(hdevice, &count, NULL) == S_OK);
   CHECK(count == 0);
   count = 0;
   CHECK(core->pfnEnumerateMetaCommands(hdevice, &count, NULL) == S_OK);
   CHECK(count == 0);
   CHECK(core->pfnEnumerateMetaCommands(hdevice, NULL, NULL) == E_INVALIDARG);
   CHECK(sink_contains("pfnEnumerateMetaCommands: device "));
   CHECK(sink_contains("*pNumMetaCommands in=7"));
   CHECK(sink_contains("pNumMetaCommands is NULL"));

   /* 元命令参数枚举：没有元命令与任何 CommandId 对应。 */
   memset(&id, 0, sizeof(id));
   id.Data1 = 0x12345678;
   for (i = 0; i < sizeof(stages) / sizeof(stages[0]); i++) {
      count = 5;
      CHECK(core->pfnEnumerateMetaCommandParameters(hdevice, id, stages[i],
                                                    &count, NULL) ==
            E_INVALIDARG);
      CHECK(count == 0);
   }
   CHECK(sink_contains("CommandId={12345678-0000-0000-0000-000000000000} "
                       "Stage=0"));

   /* 四个带 _Out_ 的 void 查询：输出写 0。 */
   packed = 0xAAAAAAAAu;
   tiles = 0xAAAAAAAAu;
   core->pfnGetMipPacking(hdevice, hresource, &packed, &tiles);
   CHECK(packed == 0 && tiles == 0);
   core->pfnGetMipPacking(hdevice, hresource, NULL, NULL);
   CHECK(sink_contains("pfnGetMipPacking: device "));

   for (i = 0; i < sizeof(stages) / sizeof(stages[0]); i++) {
      memset(&param_info, 0xAA, sizeof(param_info));
      core->pfnGetMetaCommandRequiredParameterInfo(hmeta, stages[i], 0,
                                                   &param_info);
      CHECK(all_zero(&param_info, sizeof(param_info)));
   }
   CHECK(sink_contains("wrote ResourceSize=0"));

   for (i = 0; i < sizeof(rt_types) / sizeof(rt_types[0]); i++) {
      memset(&rt_inputs, 0, sizeof(rt_inputs));
      rt_inputs.Type = rt_types[i];
      rt_inputs.NumDescs = 1;
      memset(&prebuild, 0xAA, sizeof(prebuild));
      core->pfnGetRaytracingAccelerationStructurePrebuildInfo(
         hdevice, &rt_inputs, &prebuild);
      CHECK(all_zero(&prebuild, sizeof(prebuild)));
   }
   CHECK(sink_contains("raytracing is not supported, wrote zero sizes"));

   /* 开发板实测的入参（Type=1、Flags=0x3、NumDescs=2，几何与底层结构 0 的构建
    * 入参相同）原样输入一遍：开关回答 0 时三个字节数写 0、不核对入参。 */
   memset(&rt_inputs, 0, sizeof(rt_inputs));
   rt_inputs.Type =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
   rt_inputs.Flags =
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE |
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
   rt_inputs.NumDescs = 2;
   rt_inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY;
   memset(&prebuild, 0xAA, sizeof(prebuild));
   core->pfnGetRaytracingAccelerationStructurePrebuildInfo(
      hdevice, &rt_inputs, &prebuild);
   CHECK(all_zero(&prebuild, sizeof(prebuild)));
   CHECK(sink_count("raytracing is not supported, wrote zero sizes") == 1);

   memset(&wg, 0xAA, sizeof(wg));
   core->pfnGetWorkGraphMemoryRequirements(hstate, L"main", &wg);
   CHECK(wg.MinSizeInBytes == 0 && wg.MaxSizeInBytes == 0 &&
         wg.SizeGranularityInBytes == 0);
   CHECK(sink_contains("work graphs are not supported"));

   /* 没有一项落到桩上。 */
   CHECK(!sink_contains("ddi stub: "));
}

/* ---- 8b. 加速结构的三个命令列表入口 ----------------------------------------- */

/* 命令列表表下标 60～62 的三个加速结构入口由 command_lists 区装上：与桩不同。
 * 三个都是录制入口（按转换表核对录制态、经地址查找表换出地址、调后端表），
 * 要用建出的设备与录制中的命令列表调用，假设的命令列表句柄会被解引用；行为
 * 用例（入参行、拒绝的原因、交给后端的参数）在 d3d12_cmd_rtas_test 里，这里只核
 * 装表。下标 63、64 的光线追踪两项同样由这一区装上，行为用例在
 * d3d12_cmd_rays_test 里。 */
static void
case_raytracing_acceleration_structure_entries(void)
{
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 stub_list;
   const D3D12DDI_HRTTABLE h = handle_with(0x100);

   memset(&state, 0, sizeof(state));
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &table.command_list,
              sizeof(table.command_list), 0, h) == S_OK);
   d3d12_ddi_stubs_command_list(&stub_list);
   CHECK(table.command_list.pfnBuildRaytracingAccelerationStructure ==
         d3d12_cmd_rtas_build);
   CHECK(table.command_list
               .pfnEmitRaytracingAccelerationStructurePostbuildInfo ==
         d3d12_cmd_rtas_emit_postbuild_info);
   CHECK(table.command_list.pfnCopyRaytracingAccelerationStructure ==
         d3d12_cmd_rtas_copy);
   CHECK(table.command_list.pfnBuildRaytracingAccelerationStructure !=
         stub_list.pfnBuildRaytracingAccelerationStructure);
   CHECK(table.command_list.pfnSetPipelineState1 ==
         d3d12_cmd_list_set_pipeline_state1);
   CHECK(table.command_list.pfnDispatchRays == d3d12_cmd_list_dispatch_rays);
   CHECK(table.command_list.pfnSetPipelineState1 !=
         stub_list.pfnSetPipelineState1);
   CHECK(table.command_list.pfnDispatchRays != stub_list.pfnDispatchRays);
}

/* ---- 9. 视频表：七种表类型、表号与运行时表句柄 ---- */

/* 五张视频表的成员名单由生成器产出（d3d12_ddi_members.h）；按名单核对填出的表
 * 每一项非空。 */
#define CHECK_VIDEO_DEVICE_NONNULL(member, index)                            \
   CHECK(table.video_device.member != NULL);
#define CHECK_VIDEO_DECODE_LIST_NONNULL(member, index)                       \
   CHECK(table.video_decode_list.member != NULL);
#define CHECK_VIDEO_PROCESS_LIST_NONNULL(member, index)                      \
   CHECK(table.video_process_list.member != NULL);
#define CHECK_VIDEO_ENCODE_LIST_NONNULL(member, index)                       \
   CHECK(table.video_encode_list.member != NULL);
#define CHECK_VIDEO_QUEUE_NONNULL(member, index)                             \
   CHECK(table.video_queue.member != NULL);

static void
case_video_tables(void)
{
   const D3D12DDI_HRTTABLE h3d_0 = handle_with(0x100);
   const D3D12DDI_HRTTABLE h3d_1 = handle_with(0x200);
   const D3D12DDI_HRTTABLE hv_decode = handle_with(0x1100);
   const D3D12DDI_HRTTABLE hv_process = handle_with(0x1200);
   const D3D12DDI_HRTTABLE hv_encode = handle_with(0x1300);
   const struct {
      D3D12DDI_TABLE_TYPE type;
      void *ptr;
      SIZE_T size;
      D3D12DDI_HRTTABLE handle;
      const char *filled_line;
   } video[] = {
      { D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO, &table.video_device,
        sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0), hv_decode,
        "pfnFillDDITable: filled video device table" },
      { D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_DECODE,
        &table.video_decode_list,
        sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094), hv_decode,
        "pfnFillDDITable: filled video decode list table" },
      { D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS,
        &table.video_process_list,
        sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094), hv_process,
        "pfnFillDDITable: filled video process list table" },
      { D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE,
        &table.video_encode_list,
        sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094), hv_encode,
        "pfnFillDDITable: filled video encode list table" },
      { D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_DECODE, &table.video_queue,
        sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020), hv_decode,
        "pfnFillDDITable: filled video decode queue table" },
      { D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_PROCESS,
        &table.video_queue,
        sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020), hv_process,
        "pfnFillDDITable: filled video process queue table" },
      { D3D12DDI_TABLE_TYPE_0053_COMMAND_QUEUE_VIDEO_ENCODE,
        &table.video_queue,
        sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020), hv_encode,
        "pfnFillDDITable: filled video encode queue table" },
   };
   char expected[64];
   size_t i;

   memset(&state, 0, sizeof(state));
   sink_reset();

   /* 3D 命令列表表先按表号记两个句柄，后面核对它们不受视频表的影响。 */
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &table.command_list,
              sizeof(table.command_list), 0, h3d_0) == S_OK);
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &table.command_list,
              sizeof(table.command_list), 1, h3d_1) == S_OK);

   /* 七种表类型按正确大小各填一次：S_OK、每一项非空、每种第一次一行 filled
    * 行。视频队列表的三种表类型（11、13、22）共用一个结构与一份桩。 */
   for (i = 0; i < sizeof(video) / sizeof(video[0]); i++) {
      CHECK(fill(video[i].type, video[i].ptr, video[i].size, 0,
                 video[i].handle) == S_OK);
      CHECK(sink_count(video[i].filled_line) == 1);
   }
   CHECK(table.video_queue.pfnExecuteCommandLists != NULL);
   D3D12_DDI_VIDEO_DEVICE_MEMBERS(CHECK_VIDEO_DEVICE_NONNULL)
   D3D12_DDI_VIDEO_DECODE_LIST_MEMBERS(CHECK_VIDEO_DECODE_LIST_NONNULL)
   D3D12_DDI_VIDEO_PROCESS_LIST_MEMBERS(CHECK_VIDEO_PROCESS_LIST_NONNULL)
   D3D12_DDI_VIDEO_ENCODE_LIST_MEMBERS(CHECK_VIDEO_ENCODE_LIST_NONNULL)
   D3D12_DDI_VIDEO_QUEUE_MEMBERS(CHECK_VIDEO_QUEUE_NONNULL)

   /* 三张视频列表表各记下输入的句柄；3D 列表表的两个句柄不变。 */
   CHECK(state.video_decode_list.handle == hv_decode.handle);
   CHECK(state.video_process_list.handle == hv_process.handle);
   CHECK(state.video_encode_list.handle == hv_encode.handle);
   CHECK(state.command_list[0].handle == h3d_0.handle);
   CHECK(state.command_list[1].handle == h3d_1.handle);

   /* 表号 1：返回 E_INVALIDARG，一行带取值与范围；已记的句柄不变。 */
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_DECODE,
              &table.video_decode_list,
              sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094), 1,
              h3d_0) == E_INVALIDARG);
   CHECK(fill(D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS,
              &table.video_process_list,
              sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094), 1,
              h3d_0) == E_INVALIDARG);
   CHECK(fill(D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE,
              &table.video_encode_list,
              sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094), 1,
              h3d_0) == E_INVALIDARG);
   CHECK(sink_count("video command list table number out of range") == 3);
   CHECK(sink_contains("TableNum=1"));
   CHECK(sink_contains("range 0..0"));
   CHECK(state.video_decode_list.handle == hv_decode.handle);
   CHECK(state.video_process_list.handle == hv_process.handle);
   CHECK(state.video_encode_list.handle == hv_encode.handle);
   CHECK(state.command_list[0].handle == h3d_0.handle);
   CHECK(state.command_list[1].handle == h3d_1.handle);

   /* 各差 8 字节：返回 E_INVALIDARG，每个表类型一行 invalid size 带期望大小。 */
   sink_reset();
   for (i = 0; i < sizeof(video) / sizeof(video[0]); i++) {
      CHECK(fill(video[i].type, video[i].ptr, video[i].size - 8, 0,
                 hv_decode) == E_INVALIDARG);
   }
   CHECK(sink_count("pfnFillDDITable: invalid size") == 7);
   snprintf(expected, sizeof(expected), "Expected=%llu",
            (unsigned long long)sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0));
   CHECK(sink_contains(expected));
   snprintf(expected, sizeof(expected), "Expected=%llu",
            (unsigned long long)sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020));
   CHECK(sink_contains(expected));

   /* 表类型 7（设备核心视频）、10 与头文件里没有的 18：照旧 E_NOTIMPL，一行
    * unknown table type。 */
   sink_reset();
   CHECK(fill((D3D12DDI_TABLE_TYPE)7, &table.video_device,
              sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0), 0, hv_decode) ==
         E_NOTIMPL);
   CHECK(fill((D3D12DDI_TABLE_TYPE)10, &table.video_device,
              sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0), 0, hv_decode) ==
         E_NOTIMPL);
   CHECK(fill((D3D12DDI_TABLE_TYPE)18, &table.video_device,
              sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0), 0, hv_decode) ==
         E_NOTIMPL);
   CHECK(sink_count("pfnFillDDITable: unknown table type") == 3);
}

/* ---- 9b. 视频表按启用的 VIDEO 特性版本取结构 ---- */

/* 设备视频表 0110 的同型项与基表同一成员相同（22 项，按生成脚本的名单）。 */
#define CHECK_VIDEO_DEVICE_0110_SAME(member, index)                          \
   CHECK(dev_44.member == dev_30.member);
#define CHECK_VIDEO_PROCESS_0106_SAME(member, index)                         \
   CHECK(proc_44.member == proc_30.member);
#define CHECK_VIDEO_ENCODE_0103_SAME(member, index)                          \
   CHECK(enc_44.member == enc_30.member);

static void
case_video_tables_version(void)
{
   const D3D12DDI_HRTTABLE h = handle_with(0x1100);
   static D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 dev_none;
   static D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 dev_30;
   static D3D12DDI_DEVICE_FUNCS_VIDEO_0110 dev_44;
   static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 proc_30;
   static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0106 proc_44;
   static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 enc_30;
   static D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0103 enc_44;
   char expected[64];

   /* 没有启用记录：按 30 的基表版装，写一行说明。 */
   memset(&state, 0, sizeof(state));
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO, &dev_none,
              sizeof(dev_none), 0, h) == S_OK);
   CHECK(sink_contains("video table requested before the video feature is "
                       "enabled, using the 0099_0 (30) layout"));

   /* 启用 30：五张表的大小与内容与未启用时逐字节相同。 */
   state.video_feature_version = D3D12DDI_FEATURE_VERSION_VIDEO_0099_0;
   CHECK(fill(D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO, &dev_30,
              sizeof(dev_30), 0, h) == S_OK);
   CHECK(memcmp(&dev_none, &dev_30, sizeof(dev_30)) == 0);
   CHECK(sink_count("video table requested before the video feature is "
                    "enabled") == 1);
   CHECK(fill(D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS, &proc_30,
              sizeof(proc_30), 0, h) == S_OK);
   CHECK(fill(D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE, &enc_30,
              sizeof(enc_30), 0, h) == S_OK);

   /* 启用 44：设备视频表按 0110 版装，两个版本同大小（216 字节都拒绝）。 */
   state.video_feature_version = D3D12DDI_FEATURE_VERSION_VIDEO_0113_0;
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO, &dev_44,
              sizeof(dev_44), 0, h) == S_OK);
   D3D12_DDI_VIDEO_DEVICE_0110_SAME(CHECK_VIDEO_DEVICE_0110_SAME)
   CHECK(dev_44.pfnCalcPrivateVideoProcessorSize ==
         d3d12_ddi_0110_pfnCalcPrivateVideoProcessorSize);
   CHECK(dev_44.pfnCreateVideoProcessor ==
         d3d12_ddi_0110_pfnCreateVideoProcessor);
   CHECK(dev_44.pfnCalcPrivateVideoEncoderHeapSize ==
         d3d12_ddi_0110_pfnCalcPrivateVideoEncoderHeapSize);
   CHECK(dev_44.pfnCreateVideoEncoderHeap ==
         d3d12_ddi_0110_pfnCreateVideoEncoderHeap);
   snprintf(expected, sizeof(expected), "Expected=%llu",
            (unsigned long long)sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0110));
   CHECK(fill(D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO, &dev_44,
              sizeof(dev_44) + 8, 0, h) == E_INVALIDARG);
   CHECK(sink_contains(expected));
   snprintf(expected, sizeof(expected), "Expected=%llu",
            (unsigned long long)sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0));
   CHECK(fill(D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO, &dev_44,
              sizeof(dev_44) + 8, 0, h) == E_INVALIDARG);
   CHECK(sink_contains(expected));

   /* 处理列表 0106：与基表同大小；14 项与基表同一成员相同。 */
   CHECK(fill(D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS, &proc_44,
              sizeof(proc_44), 0, h) == S_OK);
   D3D12_DDI_VIDEO_PROCESS_LIST_0106_SAME(CHECK_VIDEO_PROCESS_0106_SAME)
   CHECK(fill(D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS, &proc_44,
              sizeof(proc_44) - 8, 0, h) == E_INVALIDARG);

   /* 编码列表 0103：152 字节（x86 76）；基表大小在 44 下拒绝，新大小在 30
    * 下拒绝。 */
   CHECK(fill(D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE, &enc_44,
              sizeof(enc_44), 0, h) == S_OK);
   D3D12_DDI_VIDEO_ENCODE_LIST_0103_SAME(CHECK_VIDEO_ENCODE_0103_SAME)
   CHECK(fill(D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE, &enc_44,
              sizeof(enc_30), 0, h) == E_INVALIDARG);
   snprintf(expected, sizeof(expected), "Expected=%llu",
            (unsigned long long)sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0103));
   CHECK(sink_contains(expected));
   /* 大小不符的行每一表类型只写第一次：换到 30 再拒一次之前重置日志。 */
   sink_reset();
   state.video_feature_version = D3D12DDI_FEATURE_VERSION_VIDEO_0099_0;
   CHECK(fill(D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE, &enc_44,
              sizeof(enc_44), 0, h) == E_INVALIDARG);
   snprintf(expected, sizeof(expected), "Expected=%llu",
            (unsigned long long)sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094));
   CHECK(sink_contains(expected));
   state.video_feature_version = D3D12DDI_FEATURE_VERSION_VIDEO_0113_0;

   /* 解码列表与视频队列两版相同：44 下按同一结构大小填一次。 */
   CHECK(fill(D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_DECODE,
              &table.video_decode_list,
              sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094), 0,
              h) == S_OK);
   CHECK(fill(D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_PROCESS,
              &table.video_queue,
              sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020), 0, h) == S_OK);
}

#undef CHECK_VIDEO_DEVICE_0110_SAME
#undef CHECK_VIDEO_PROCESS_0106_SAME
#undef CHECK_VIDEO_ENCODE_0103_SAME

/* ---- 6. pfnGetOptionalDDITables ---- */

static void
case_optional(void)
{
   D3D12DDI_TABLE_REQUEST req;
   UINT32 entries = 5;

   memset(&req, 0, sizeof(req));
   sink_reset();
   CHECK(d3d12_ddi_tables_get_optional(&entries, &req) == S_OK);
   CHECK(entries == 0);
   CHECK(sink_contains("pfnGetOptionalDDITables: return 0 tables, "
                       "*puEntries in=5"));
   entries = 7;
   CHECK(d3d12_ddi_tables_get_optional(&entries, &req) == S_OK);
   CHECK(entries == 0);
   CHECK(sink_count("pfnGetOptionalDDITables: return 0 tables") == 1);
   CHECK(d3d12_ddi_tables_get_optional(NULL, &req) == E_INVALIDARG);
   CHECK(sink_contains("puEntries is NULL"));
}

/* ---- 9. 管线库的六项（表内下标 85～90） ---- */

/* 本包装上的下标 85～90 由 pipelines 区换成 d3d12_pipeline_library.c 的实现，其余
 * 下标不变（84 与 91 仍是桩，与只填桩的表逐项相同）。表内序号取
 * d3d12_ddi_members.h 的名单（同一份名单生成设备核心表的桩）。 */
static void
case_pipeline_library_members(void)
{
   static D3D12DDI_DEVICE_FUNCS_CORE_0109 stub_core;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 *core = &table.device_core;
   const D3D12DDI_HRTTABLE h = handle_with(0x100);

   memset(&state, 0, sizeof(state));
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0, h) ==
         S_OK);
   d3d12_ddi_stubs_device_core(&stub_core);

   CHECK(core->pfnCalcPrivatePipelineLibrarySize ==
         d3d12_pipeline_library_calc_private_size);
   CHECK(core->pfnCreatePipelineLibrary == d3d12_pipeline_library_create);
   CHECK(core->pfnDestroyPipelineLibrary == d3d12_pipeline_library_destroy);
   CHECK(core->pfnAddPipelineStateToLibrary ==
         d3d12_pipeline_library_add_pipeline_state);
   CHECK(core->pfnCalcSerializedLibrarySize ==
         d3d12_pipeline_library_calc_serialized_size);
   CHECK(core->pfnSerializeLibrary == d3d12_pipeline_library_serialize);

   /* 相邻的第 91 项（pfnGetDebugAllocationInfo）不在本包装里，仍是桩，与只填桩的
    * 表逐项相同；第 84 项已由 memory 区装成实现，本包装不碰（case 7 的逐字节比对
    * 覆盖其余下标）。 */
   CHECK(core->pfnGetDebugAllocationInfo ==
         stub_core.pfnGetDebugAllocationInfo);
}

/* ---- 9c. 着色器注释（第 83 项） ---------------------------------------------- */

/* pipelines 区把第 83 项 pfnRetrieveShaderComment 换成 d3d12_shader_comment.c 的
 * 实现，不再是通用桩。原型与 DDI 的 PFND3D12DDI_RETRIEVE_SHADER_COMMENT_0003 逐项
 * 相同、声明与定义都写 APIENTRY（模块文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/）。 */
static void
case_shader_comment_member(void)
{
   static D3D12DDI_DEVICE_FUNCS_CORE_0109 stub_core;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 *core = &table.device_core;
   const D3D12DDI_HRTTABLE h = handle_with(0x100);

   memset(&state, 0, sizeof(state));
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0, h) ==
         S_OK);
   d3d12_ddi_stubs_device_core(&stub_core);

   CHECK(core->pfnRetrieveShaderComment == d3d12_shader_comment_retrieve);
   CHECK(core->pfnRetrieveShaderComment != stub_core.pfnRetrieveShaderComment);
}

/* ---- 9d. 网格与放大着色器（第 118～120 项） ---------------------------------- */

/* pipelines 区把第 118、119、120 项（pfnCreateAmplificationShader、
 * pfnCreateMeshShader、pfnCalcPrivateMeshShaderSize）换成 d3d12_shader.c 的实现，
 * 不再是通用桩（桩的大小入口返回 64、建立入口返回 E_NOTIMPL）。 */
static void
case_mesh_shader_members(void)
{
   static D3D12DDI_DEVICE_FUNCS_CORE_0109 stub_core;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 *core = &table.device_core;
   const D3D12DDI_HRTTABLE h = handle_with(0x100);

   memset(&state, 0, sizeof(state));
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0, h) ==
         S_OK);
   d3d12_ddi_stubs_device_core(&stub_core);

   CHECK(core->pfnCreateAmplificationShader ==
         d3d12_shader_create_amplification);
   CHECK(core->pfnCreateMeshShader == d3d12_shader_create_mesh);
   CHECK(core->pfnCalcPrivateMeshShaderSize ==
         d3d12_shader_calc_private_mesh_size);
   CHECK(core->pfnCreateAmplificationShader !=
         stub_core.pfnCreateAmplificationShader);
   CHECK(core->pfnCreateMeshShader != stub_core.pfnCreateMeshShader);
   CHECK(core->pfnCalcPrivateMeshShaderSize !=
         stub_core.pfnCalcPrivateMeshShaderSize);
}

/* ---- 10. 按建设备时记下的档取期望大小 ---- */

/* state.build 是建设备时运行时选的档（版本档表当前只有 0110）：设成 0110 时
 * 核心表按结构大小核对，加 8 拒绝；state.build 为 0（还没有建设备）时按 0110
 * 并写一行 "fill before device creation, using 0110 layout"。两种填法的表内容
 * 逐字节相同（0110 档的基表转换是整表复制）。 */
static void
case_ddi_build_sizes(void)
{
   static D3D12DDI_DEVICE_FUNCS_CORE_0109 no_device, with_device;
   const D3D12DDI_HRTTABLE h = handle_with(0x100);
   char expected[80];

   memset(&state, 0, sizeof(state));
   state.build = 110;
   sink_reset();
   memset(&with_device, 0, sizeof(with_device));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, &with_device,
              sizeof(with_device), 0, h) == S_OK);
   CHECK(!sink_contains("fill before device creation"));

   /* 表大小加 8 拒绝，期望大小按档取。 */
   snprintf(expected, sizeof(expected),
            "TableType=0 TableSize=%llu Expected=%llu",
            (unsigned long long)(sizeof(with_device) + 8),
            (unsigned long long)sizeof(with_device));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, &with_device,
              sizeof(with_device) + 8, 0, h) == E_INVALIDARG);
   CHECK(sink_contains(expected));

   /* 没有建设备：按 0110 档并写一行说明；表内容与建设备之后填的逐字节相同。 */
   memset(&state, 0, sizeof(state));
   sink_reset();
   memset(&no_device, 0, sizeof(no_device));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, &no_device,
              sizeof(no_device), 0, h) == S_OK);
   CHECK(sink_contains("pfnFillDDITable: fill before device creation, using "
                       "0110 layout"));
   CHECK(memcmp(&no_device, &with_device, sizeof(no_device)) == 0);
}


/* ---- 11. 0111 档的核心表与三个换型入口 -------------------------------------- */

/* 0111 与 0110 的核心表结构大小（64 位 / 32 位）。0111 版比 0109 版多一项
 * pfnGetTextureLayouts：125 项里换型是三项，其余 121 项同型。 */
#if defined(_WIN64)
#define CORE_0111_TABLE_SIZE 1000
#else
#define CORE_0111_TABLE_SIZE 500
#endif

/* 还没有填过 0111 档的表时，三个换型入口按现有入口对空描述的口径拒绝（私有大小
 * 返回 0、建立返回 E_INVALIDARG、分配信息返回"无法给出"），各写一行原因且同一入口只写
 * 第一次；填过之后三项指向本档的入口，121 个同型项与基表逐项相同，1000 字节在
 * 0110 档下被拒、992 字节在 0111 档下被拒。 */
static void
case_ddi_build_0111(void)
{
   static D3D12DDI_DEVICE_FUNCS_CORE_0109 base_core;
   D3D12DDI_DEVICE_FUNCS_CORE_0111 *core = &table.device_core_0111;
   D3D12DDIARG_CREATERESOURCE_0111 desc;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HDEVICE hdevice;
   D3D12DDI_HHEAP hheap;
   D3D12DDI_HRTRESOURCE hrtheap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hresource;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes;
   const D3D12DDI_HRTTABLE h = handle_with(0x100);
   uint64_t resource_mem[128];
   char expected[160];

   memset(&hdevice, 0, sizeof(hdevice));
   memset(&hheap, 0, sizeof(hheap));
   memset(&hrtheap, 0, sizeof(hrtheap));
   memset(&session, 0, sizeof(session));
   memset(&hresource, 0, sizeof(hresource));
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 65536;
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
   hresource.pDrvPrivate = resource_mem;

   /* 还没有 0111 档的表：三个入口各拒绝一次，写出成员名与"core table not
    * filled"；同一入口再次调用不再写行。 */
   sink_reset();
   sizes = d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes(
      hdevice, &heap_desc, &desc, session);
   CHECK(sizes.Heap == 0 && sizes.Resource == 0);
   memset(resource_mem, 0xa5, sizeof(resource_mem));
   CHECK(d3d12_ddi_0111_pfnCreateHeapAndResource(
            hdevice, &heap_desc, hheap, hrtheap, &desc, NULL, session,
            hresource) == E_INVALIDARG);
   memset(&info, 0xa5, sizeof(info));
   d3d12_ddi_0111_pfnCheckResourceAllocationInfo(
      hdevice, &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &info);
   CHECK(info.ResourceDataSize == ~(UINT64)0);
   CHECK(sink_contains("pfnCalcPrivateHeapAndResourceSizes: the 0111 device "
                       "core table has not been filled"));
   CHECK(sink_contains("pfnCreateHeapAndResource: the 0111 device core table "
                       "has not been filled"));
   CHECK(sink_contains("pfnCheckResourceAllocationInfo: the 0111 device core "
                       "table has not been filled"));
   CHECK(sink_contains("Heap=0 Resource=0"));
   CHECK(sink_contains("ResourceDataSize is written as UINT64_MAX "
                       "(0xffffffffffffffff)"));
   CHECK(sink_count("the 0111 device core table has not been filled") == 3);
   sizes = d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes(
      hdevice, &heap_desc, &desc, session);
   CHECK(sizes.Heap == 0 && sizes.Resource == 0);
   CHECK(d3d12_ddi_0111_pfnCreateHeapAndResource(
            hdevice, &heap_desc, hheap, hrtheap, &desc, NULL, session,
            hresource) == E_INVALIDARG);
   d3d12_ddi_0111_pfnCheckResourceAllocationInfo(
      hdevice, &desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1, &info);
   CHECK(sink_count("the 0111 device core table has not been filled") == 3);

   /* 0110 档的基表与 0111 档的表各填一次（0111 的转换要用填好的基表）。 */
   memset(&state, 0, sizeof(state));
   state.build = 110;
   sink_reset();
   memset(&base_core, 0, sizeof(base_core));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, &base_core,
              sizeof(base_core), 0, h) == S_OK);

   memset(&state, 0, sizeof(state));
   state.build = 111;
   sink_reset();
   memset(core, 0, sizeof(*core));
   CHECK(sizeof(*core) == CORE_0111_TABLE_SIZE);
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0, h) ==
         S_OK);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: filled device core table, TableType=0 "
            "TableSize=%llu TableNum=0", (unsigned long long)sizeof(*core));
   CHECK(sink_contains(expected));

   /* 121 个同型项与基表逐项相同（名单由生成脚本算出）。 */
#define CHECK_SAME(name, index) CHECK(core->name == base_core.name);
   D3D12_DDI_DEVICE_CORE_0111_SAME(CHECK_SAME)
#undef CHECK_SAME

   /* 三个换型项与新增项指向本档的入口：非空、不是桩。 */
   CHECK(core->pfnCalcPrivateHeapAndResourceSizes ==
         d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes);
   CHECK(core->pfnCreateHeapAndResource ==
         d3d12_ddi_0111_pfnCreateHeapAndResource);
   CHECK(core->pfnCheckResourceAllocationInfo ==
         d3d12_ddi_0111_pfnCheckResourceAllocationInfo);
   CHECK(core->pfnGetTextureLayouts ==
         d3d12_ddi_0111_pfnGetTextureLayouts);

   /* 基表的三个槽位已记下：直接调用私有大小入口照基表回答。 */
   sizes = d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes(
      hdevice, &heap_desc, &desc, session);
   CHECK(sizes.Heap != 0 && sizes.Resource != 0);

   /* 表大小：1000 字节在 0110 档下被拒（期望 992），992 字节在 0111 档下被拒
    * （期望 1000）。 */
   memset(&state, 0, sizeof(state));
   state.build = 110;
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0, h) ==
         E_INVALIDARG);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: invalid size: TableType=0 TableSize=%llu "
            "Expected=%llu", (unsigned long long)sizeof(*core),
            (unsigned long long)sizeof(base_core));
   CHECK(sink_contains(expected));

   memset(&state, 0, sizeof(state));
   state.build = 111;
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(base_core), 0, h) ==
         E_INVALIDARG);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: invalid size: TableType=0 TableSize=%llu "
            "Expected=%llu", (unsigned long long)sizeof(base_core),
            (unsigned long long)sizeof(*core));
   CHECK(sink_contains(expected));

   /* 0110 档填出的表与基表逐字节相同：0110 的行为不受 0111 档影响。 */
   memset(&state, 0, sizeof(state));
   state.build = 110;
   sink_reset();
   memset(&table.device_core, 0, sizeof(table.device_core));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, &table.device_core,
              sizeof(table.device_core), 0, h) == S_OK);
   CHECK(memcmp(&table.device_core, &base_core, sizeof(base_core)) == 0);

#undef CORE_0111_TABLE_SIZE
}

/* ---- 12. 0112 档的核心表与两个换型入口 -------------------------------------- */

/* 0112 版的核心表与 0111 版同大小（64 位 1000、32 位 500）：五项换型（第 39、40
 * 项的两个栅栏入口，第 59、60、75 项的三个建资源入口）与一项新增（第 124 项的
 * pfnGetTextureLayouts）。119 个同型项与基表逐项相同；换型项里三个建资源入口与
 * pfnGetTextureLayouts 装 0111 档的入口，两个栅栏入口装本档的入口。表大小按档
 * 取：1000 字节在 0110 档下、992 字节在 0112 档下都拒绝。 */
static void
case_ddi_build_0112(void)
{
   static D3D12DDI_DEVICE_FUNCS_CORE_0109 base_core;
   D3D12DDI_DEVICE_FUNCS_CORE_0112 *core = &table.device_core_0112;
   const D3D12DDI_HRTTABLE h = handle_with(0x100);
   char expected[160];

   /* 0110 档的基表与 0112 档的表各填一次（0112 的转换要用填好的基表）。 */
   memset(&state, 0, sizeof(state));
   state.build = 110;
   sink_reset();
   memset(&base_core, 0, sizeof(base_core));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, &base_core,
              sizeof(base_core), 0, h) == S_OK);

   memset(&state, 0, sizeof(state));
   state.build = 112;
   sink_reset();
   memset(core, 0, sizeof(*core));
   CHECK(sizeof(*core) == sizeof(base_core) + sizeof(void *));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0, h) ==
         S_OK);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: filled device core table, TableType=0 "
            "TableSize=%llu TableNum=0", (unsigned long long)sizeof(*core));
   CHECK(sink_contains(expected));

   /* 119 个同型项与基表逐项相同（名单由生成脚本算出）。 */
#define CHECK_SAME(name, index) CHECK(core->name == base_core.name);
   D3D12_DDI_DEVICE_CORE_0112_SAME(CHECK_SAME)
#undef CHECK_SAME

   /* 两个栅栏换型项是本档的入口；三个建资源入口与 pfnGetTextureLayouts 沿用
    * 0111 档的入口（原型与 0111 版相同）。 */
   CHECK(core->pfnCalcPrivateFenceSize ==
         d3d12_ddi_0112_pfnCalcPrivateFenceSize);
   CHECK(core->pfnCreateFence == d3d12_ddi_0112_pfnCreateFence);
   CHECK(core->pfnCalcPrivateHeapAndResourceSizes ==
         d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes);
   CHECK(core->pfnCreateHeapAndResource ==
         d3d12_ddi_0111_pfnCreateHeapAndResource);
   CHECK(core->pfnCheckResourceAllocationInfo ==
         d3d12_ddi_0111_pfnCheckResourceAllocationInfo);
   CHECK(core->pfnGetTextureLayouts == d3d12_ddi_0111_pfnGetTextureLayouts);

   /* 表大小：1000 字节在 0110 档下被拒（期望 992），992 字节在 0112 档下被拒
    * （期望 1000）。 */
   memset(&state, 0, sizeof(state));
   state.build = 110;
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0, h) ==
         E_INVALIDARG);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: invalid size: TableType=0 TableSize=%llu "
            "Expected=%llu", (unsigned long long)sizeof(*core),
            (unsigned long long)sizeof(base_core));
   CHECK(sink_contains(expected));

   memset(&state, 0, sizeof(state));
   state.build = 112;
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(base_core), 0, h) ==
         E_INVALIDARG);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: invalid size: TableType=0 TableSize=%llu "
            "Expected=%llu", (unsigned long long)sizeof(base_core),
            (unsigned long long)sizeof(*core));
   CHECK(sink_contains(expected));

   /* 0110 档填出的表与基表逐字节相同：0110 的行为不受 0112 档影响。 */
   memset(&state, 0, sizeof(state));
   state.build = 110;
   sink_reset();
   memset(&table.device_core, 0, sizeof(table.device_core));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, &table.device_core,
              sizeof(table.device_core), 0, h) == S_OK);
   CHECK(memcmp(&table.device_core, &base_core, sizeof(base_core)) == 0);
}

/* ---- 13. 0113 档的核心表与三个新增项 ---------------------------------------- */

/* 0113 版的核心表比 0112 版多三项（64 位 1024、32 位 512 字节）：第 124 项
 * pfnGetTextureLayouts 与第 125～127 项的应用特定驱动状态三项。119 个同型项与
 * 基表逐项相同；五个换型项里两个栅栏入口装 0112 档的入口（原型与 0112 版相同），
 * 三个建资源入口与 pfnGetTextureLayouts 装 0111 档的入口。三个新增项交出应用特定
 * 驱动状态：大小 48、取状态写出固定的 48 字节、状态返回建该设备时定下的取值。表大小
 * 按档取：1024 字节在 0110 与 0112 档下、992 与 1000 字节在 0113 档下都拒绝。 */

/* 建设备时取数据块用的假回调：按 fake_qai_hr 与 fake_qai_blob 回答，记下收到的
 * 查询类型与缓冲大小。回放工具交来的数据块按规范的
 * 三种回答（S_OK 带数据块、D3DDDIERR_NOTAVAILABLE、E_INVALIDARG）、数据块大于缓冲时
 * 的 E_NOT_SUFFICIENT_BUFFER 与一个其余失败值各一遍。 */
static HRESULT fake_qai_hr;
static const unsigned char *fake_qai_blob;
static UINT fake_qai_size;
static D3DDDI_QUERYADAPTERTYPE fake_qai_type_seen;
static UINT fake_qai_capacity_seen;

static HRESULT APIENTRY CALLBACK
fake_query_adapter_info2(HANDLE hAdapter, const D3DDDICB_QUERYADAPTERINFO2 *qai)
{
   D3DDDICB_QUERYADAPTERINFO2 *io = (D3DDDICB_QUERYADAPTERINFO2 *)qai;

   (void)hAdapter;
   fake_qai_type_seen = qai->QueryType;
   fake_qai_capacity_seen = qai->PrivateDriverDataSize;
   if (fake_qai_hr == E_NOT_SUFFICIENT_BUFFER) {
      io->PrivateDriverDataSize = fake_qai_size;
      return fake_qai_hr;
   }
   if (SUCCEEDED(fake_qai_hr)) {
      memcpy(io->pPrivateDriverData, fake_qai_blob, fake_qai_size);
      io->PrivateDriverDataSize = fake_qai_size;
   }
   return fake_qai_hr;
}

static D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_STATUS
fetch_with(HRESULT hr, const unsigned char *blob, UINT size)
{
   static struct d3d12_device dev;

   memset(&dev, 0, sizeof(dev));
   fake_qai_hr = hr;
   fake_qai_blob = blob;
   fake_qai_size = size;
   fake_qai_type_seen = D3DDDI_QUERYADAPTERTYPE_DRIVERPRIVATE;
   fake_qai_capacity_seen = 0;
   d3d12_device_fetch_app_state(&dev, (HANDLE)0x1234, fake_query_adapter_info2);
   return dev.app_state_status;
}

static void
case_app_state_fetch(void)
{
   const HRESULT hrs[] = {
      S_OK, D3DDDIERR_NOTAVAILABLE, E_INVALIDARG, E_NOT_SUFFICIENT_BUFFER,
      E_FAIL,
   };
   static struct d3d12_device dev;
   unsigned char other[48];
   unsigned i;

   /* 同一块数据块 → USED（2）；查询类型是 2、缓冲 64 字节。 */
   sink_reset();
   CHECK(fetch_with(S_OK, d3d12_app_state_blob, 48) ==
         D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_USED);
   CHECK(fake_qai_type_seen ==
         D3DDDI_QUERYADAPTERTYPE_APPLICATIONSPECIFICDRIVERBLOB);
   CHECK(fake_qai_capacity_seen == 64);
   CHECK(sink_contains("QueryAdapterInfoCb2 (APPLICATIONSPECIFICDRIVERBLOB) "
                       "hr=0x00000000 size=48 identifier=0, application "
                       "specific driver blob status 2 (USED)"));

   /* GUID 改一字节 → IGNORED（3），标识判 UNRECOGNIZED（2）。 */
   memcpy(other, d3d12_app_state_blob, sizeof(other));
   other[0] ^= 0x01;
   CHECK(fetch_with(S_OK, other, 48) ==
         D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_IGNORED);
   CHECK(sink_contains("size=48 identifier=2, application specific driver "
                       "blob status 3 (IGNORED)"));
   /* 格式版本改为 2 → IGNORED，标识判 INCOMPATIBLE_VERSION（3）。 */
   memcpy(other, d3d12_app_state_blob, sizeof(other));
   other[16] = 2;
   CHECK(fetch_with(S_OK, other, 48) ==
         D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_IGNORED);
   CHECK(sink_contains("size=48 identifier=3, application specific driver "
                       "blob status 3 (IGNORED)"));
   /* 标识相同、工作区位图非 0 → IGNORED；只有 32 字节的头 → IGNORED。 */
   memcpy(other, d3d12_app_state_blob, sizeof(other));
   other[40] = 1;
   CHECK(fetch_with(S_OK, other, 48) ==
         D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_IGNORED);
   CHECK(fetch_with(S_OK, d3d12_app_state_blob, 32) ==
         D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_IGNORED);
   /* 数据块大于缓冲 → IGNORED；没有数据块、运行时不认查询类型与其余失败值 →
    * NOT_SPECIFIED（4）。 */
   CHECK(fetch_with(E_NOT_SUFFICIENT_BUFFER, NULL, 100) ==
         D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_IGNORED);
   CHECK(fetch_with(D3DDDIERR_NOTAVAILABLE, NULL, 0) ==
         D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_NOT_SPECIFIED);
   CHECK(fetch_with(E_INVALIDARG, NULL, 0) ==
         D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_NOT_SPECIFIED);
   CHECK(fetch_with(E_FAIL, NULL, 0) ==
         D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_NOT_SPECIFIED);

   /* 头文件的"未定"取值 UNKNOWN（1）只由运行时回答：任何回调结果都不会换成它。 */
   for (i = 0; i < sizeof(hrs) / sizeof(hrs[0]); i++) {
      CHECK(d3d12_app_state_status_from_query(hrs[i], d3d12_app_state_blob,
                                              48) !=
            D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_UNKNOWN);
      CHECK(d3d12_app_state_status_from_query(hrs[i], NULL, 0) !=
            D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_UNKNOWN);
   }
   CHECK(strcmp(d3d12_app_state_status_name(
                   D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_UNKNOWN),
                "UNKNOWN") == 0);

   /* 适配器回调表没有 pfnQueryAdapterInfoCb2 → NOT_SPECIFIED 并写原因。 */
   memset(&dev, 0, sizeof(dev));
   d3d12_device_fetch_app_state(&dev, NULL, NULL);
   CHECK(dev.app_state_status ==
         D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_NOT_SPECIFIED);
   CHECK(sink_contains("the adapter callbacks have no pfnQueryAdapterInfoCb2"));
}

static void
case_ddi_build_0113(void)
{
   static D3D12DDI_DEVICE_FUNCS_CORE_0109 base_core;
   D3D12DDI_DEVICE_FUNCS_CORE_0113 *core = &table.device_core_0113;
   const D3D12DDI_HRTTABLE h = handle_with(0x100);
   D3D12DDI_HDEVICE hdevice;
   unsigned char blob[16];
   char expected[192];

   memset(&hdevice, 0, sizeof(hdevice));
   memset(blob, 0xAA, sizeof(blob));

   /* 0110 档的基表与 0113 档的表各填一次。 */
   memset(&state, 0, sizeof(state));
   state.build = 110;
   sink_reset();
   memset(&base_core, 0, sizeof(base_core));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, &base_core,
              sizeof(base_core), 0, h) == S_OK);

   memset(&state, 0, sizeof(state));
   state.build = 113;
   sink_reset();
   memset(core, 0, sizeof(*core));
   CHECK(sizeof(*core) == sizeof(base_core) + 4 * sizeof(void *));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0, h) ==
         S_OK);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: filled device core table, TableType=0 "
            "TableSize=%llu TableNum=0", (unsigned long long)sizeof(*core));
   CHECK(sink_contains(expected));

   /* 119 个同型项与基表逐项相同（名单由生成脚本算出）。 */
#define CHECK_SAME(name, index) CHECK(core->name == base_core.name);
   D3D12_DDI_DEVICE_CORE_0113_SAME(CHECK_SAME)
#undef CHECK_SAME

   /* 两个栅栏换型项是 0112 档的入口；三个建资源入口与 pfnGetTextureLayouts 沿用
    * 0111 档的入口；三个新增项是本档的入口。 */
   CHECK(core->pfnCalcPrivateFenceSize ==
         d3d12_ddi_0112_pfnCalcPrivateFenceSize);
   CHECK(core->pfnCreateFence == d3d12_ddi_0112_pfnCreateFence);
   CHECK(core->pfnCalcPrivateHeapAndResourceSizes ==
         d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes);
   CHECK(core->pfnCreateHeapAndResource ==
         d3d12_ddi_0111_pfnCreateHeapAndResource);
   CHECK(core->pfnCheckResourceAllocationInfo ==
         d3d12_ddi_0111_pfnCheckResourceAllocationInfo);
   CHECK(core->pfnGetTextureLayouts == d3d12_ddi_0111_pfnGetTextureLayouts);
   CHECK(core->pfnGetApplicationSpecificDriverState ==
         d3d12_ddi_0113_pfnGetApplicationSpecificDriverState);
   CHECK(core->pfnGetApplicationSpecificDriverBlobStatus ==
         d3d12_ddi_0113_pfnGetApplicationSpecificDriverBlobStatus);
   CHECK(core->pfnGetApplicationSpecificDriverStateBlobSize ==
         d3d12_ddi_0113_pfnGetApplicationSpecificDriverStateBlobSize);

   /* 三个新增项的答复：大小 48；缓冲 48 字节时逐字节写出期望的数据块，缓冲 64 字节
    * 时只写前 48 字节；缓冲 47 字节或为空时返回 E_INVALIDARG、缓冲不动。期望的 48
    * 字节由脚本按 uuid5(NAMESPACE_URL,
    * "urn:rk3588gpu:d3d12:application-specific-driver-state") 与格式版本 1 算出。 */
   {
      static const char expect_hex[] =
         "9119b4417beee1578277a3836beba7be"
         "01000000000000000000000000000000"
         "524b4153010000000000000000000000";
      unsigned char out[64];
      char hex[2 * 48 + 1];
      unsigned i;

      sink_reset();
      CHECK(d3d12_ddi_0113_pfnGetApplicationSpecificDriverStateBlobSize(
               hdevice) == 48);
      memset(out, 0xAA, sizeof(out));
      CHECK(d3d12_ddi_0113_pfnGetApplicationSpecificDriverState(hdevice, out,
                                                                48) == S_OK);
      for (i = 0; i < 48; i++)
         snprintf(hex + 2 * i, 3, "%02x", (unsigned)out[i]);
      CHECK(strcmp(hex, expect_hex) == 0);
      CHECK(out[48] == 0xAA);
      memset(out, 0xAA, sizeof(out));
      CHECK(d3d12_ddi_0113_pfnGetApplicationSpecificDriverState(
               hdevice, out, (UINT)sizeof(out)) == S_OK);
      CHECK(memcmp(out, d3d12_app_state_blob, 48) == 0);
      CHECK(out[48] == 0xAA && out[63] == 0xAA);
      CHECK(sink_contains("pfnGetApplicationSpecificDriverState: device "));
      CHECK(sink_contains("wrote 48 of 48 bytes, return S_OK"));

      memset(blob, 0xAA, sizeof(blob));
      memset(out, 0xAA, sizeof(out));
      CHECK(d3d12_ddi_0113_pfnGetApplicationSpecificDriverState(hdevice, out,
                                                                47) ==
            E_INVALIDARG);
      CHECK(out[0] == 0xAA);
      CHECK(sink_contains("ApplicationSpecificDriverBlobSizeInBytes=47, the "
                          "blob needs 48 bytes, return E_INVALIDARG"));
      CHECK(d3d12_ddi_0113_pfnGetApplicationSpecificDriverState(hdevice, NULL,
                                                                48) ==
            E_INVALIDARG);
      CHECK(blob[0] == 0xAA);
   }

   /* 状态：设备句柄为空时返回 NOT_SPECIFIED（4）并写原因；有设备时返回建该设备时定下的
    * 取值，USED（2）、IGNORED（3）、NOT_SPECIFIED（4）原样交回。 */
   {
      static struct d3d12_device dev;
      D3D12DDI_HDEVICE hdev;

      sink_reset();
      CHECK(d3d12_ddi_0113_pfnGetApplicationSpecificDriverBlobStatus(hdevice) ==
            D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_NOT_SPECIFIED);
      CHECK(sink_contains("pfnGetApplicationSpecificDriverBlobStatus: invalid "
                          "argument: hDevice is NULL"));
      memset(&hdev, 0, sizeof(hdev));
      hdev.pDrvPrivate = &dev;
      dev.app_state_status = D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_USED;
      CHECK(d3d12_ddi_0113_pfnGetApplicationSpecificDriverBlobStatus(hdev) ==
            D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_USED);
      CHECK(sink_contains("return "
                          "D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_STATUS 2 "
                          "(USED)"));
      dev.app_state_status = D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_IGNORED;
      CHECK(d3d12_ddi_0113_pfnGetApplicationSpecificDriverBlobStatus(hdev) ==
            D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_IGNORED);
      dev.app_state_status =
         D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_NOT_SPECIFIED;
      CHECK(d3d12_ddi_0113_pfnGetApplicationSpecificDriverBlobStatus(hdev) ==
            D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_NOT_SPECIFIED);
   }

   case_app_state_fetch();

   /* 表大小：1024 字节在 0110 档下被拒（期望 992），在 0112 档下也被拒（期望
    * 1000，0112 与 0113 大小不同）；992 与 1000 字节在 0113 档下被拒。 */
   memset(&state, 0, sizeof(state));
   state.build = 110;
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0, h) ==
         E_INVALIDARG);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: invalid size: TableType=0 TableSize=%llu "
            "Expected=%llu", (unsigned long long)sizeof(*core),
            (unsigned long long)sizeof(base_core));
   CHECK(sink_contains(expected));

   memset(&state, 0, sizeof(state));
   state.build = 112;
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0, h) ==
         E_INVALIDARG);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: invalid size: TableType=0 TableSize=%llu "
            "Expected=%llu", (unsigned long long)sizeof(*core),
            (unsigned long long)sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0112));
   CHECK(sink_contains(expected));

   memset(&state, 0, sizeof(state));
   state.build = 113;
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(base_core), 0, h) ==
         E_INVALIDARG);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: invalid size: TableType=0 TableSize=%llu "
            "Expected=%llu", (unsigned long long)sizeof(base_core),
            (unsigned long long)sizeof(*core));
   CHECK(sink_contains(expected));
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core,
              sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0112), 0, h) == E_INVALIDARG);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: invalid size: TableType=0 TableSize=%llu "
            "Expected=%llu",
            (unsigned long long)sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0112),
            (unsigned long long)sizeof(*core));
   CHECK(sink_contains(expected));

   /* 0110 档填出的表与基表逐字节相同：0110 的行为不受 0113 档影响。 */
   memset(&state, 0, sizeof(state));
   state.build = 110;
   sink_reset();
   memset(&table.device_core, 0, sizeof(table.device_core));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, &table.device_core,
              sizeof(table.device_core), 0, h) == S_OK);
   CHECK(memcmp(&table.device_core, &base_core, sizeof(base_core)) == 0);
}

/* ---- 14. 0114 档的命令列表表 ------------------------------------------------ */

/* 0114 版与基表 0108 版同大小（75 项，64 位 600、32 位 300 字节）：36 个同型项
 * 与按 0110 档填出的基表同一成员相同，39 个换型项装应用句柄入口（非空、与基
 * 表同一槽位的函数不同）。0110 档的命令列表表不受 0114 档影响：两次按 0110 档
 * 填出的表逐字节相同，同一槽位装的是基表的函数而不是入口。表大小按档取：加 8
 * 字节在 0110 与 0114 两档下都拒绝，期望大小都是 600。 */
static void
case_ddi_build_0114(void)
{
   static D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 base_list;
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0114 *list = &table.command_list_0114;
   const D3D12DDI_HRTTABLE h = handle_with(0x100);
   char expected[160];

   /* 0110 档的基表两次填出逐字节相同。 */
   memset(&state, 0, sizeof(state));
   state.build = 110;
   sink_reset();
   memset(&base_list, 0, sizeof(base_list));
   memset(&table.command_list, 0, sizeof(table.command_list));
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &base_list,
              sizeof(base_list), 0, h) == S_OK);
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &table.command_list,
              sizeof(table.command_list), 0, h) == S_OK);
   CHECK(memcmp(&base_list, &table.command_list, sizeof(base_list)) == 0);

   /* 0114 档的命令列表表：600 字节，同型 36 项与基表相同，换型 39 项是入口。 */
   memset(&state, 0, sizeof(state));
   state.build = 114;
   sink_reset();
   memset(list, 0, sizeof(*list));
   CHECK(sizeof(*list) == 75 * sizeof(void *));
   CHECK(sizeof(*list) == sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108));
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, list, sizeof(*list), 0, h) ==
         S_OK);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: filled command list table, TableType=1 "
            "TableSize=%llu TableNum=0", (unsigned long long)sizeof(*list));
   CHECK(sink_contains(expected));

#define CHECK_SAME(name, index) CHECK(list->name == base_list.name);
   D3D12_DDI_COMMAND_LIST_0114_SAME(CHECK_SAME)
#undef CHECK_SAME
#define CHECK_CHANGED(name, index)                                           \
   CHECK(list->name != NULL);                                                \
   CHECK((void *)list->name != (void *)base_list.name);
   D3D12_DDI_COMMAND_LIST_0114_CHANGED(CHECK_CHANGED)
#undef CHECK_CHANGED
   /* 0110 档下同一槽位仍是基表的函数（不是入口）。 */
   CHECK((void *)base_list.pfnDrawInstanced !=
         (void *)list->pfnDrawInstanced);

   /* 表大小：加 8 字节在 0110 与 0114 两档下都拒绝，期望 600（64 位）。 */
   memset(&state, 0, sizeof(state));
   state.build = 114;
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, list,
              sizeof(*list) + 8, 0, h) == E_INVALIDARG);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: invalid size: TableType=1 TableSize=%llu "
            "Expected=%llu", (unsigned long long)(sizeof(*list) + 8),
            (unsigned long long)sizeof(*list));
   CHECK(sink_contains(expected));

   memset(&state, 0, sizeof(state));
   state.build = 110;
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &table.command_list,
              sizeof(table.command_list) + 8, 0, h) == E_INVALIDARG);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: invalid size: TableType=1 TableSize=%llu "
            "Expected=%llu",
            (unsigned long long)(sizeof(table.command_list) + 8),
            (unsigned long long)sizeof(table.command_list));
   CHECK(sink_contains(expected));
}

/* ---- 15. 0115～0118 档的核心表 ---------------------------------------------- */

/* 0115 档的核心表与 0114、0113 档相同（0113 版，64 位 1024、32 位 512 字节）：
 * 第 39、40 项的两个栅栏入口是 0112 版的原型，装 0112 档的入口。0116 版与 0113
 * 版同大小而第 39、40 项换成收 D3D12DDIARG_CREATE_FENCE_0116 的入口；0117 与
 * 0118 档的核心表与 0116 档相同，装出来的表逐字节相同。 */
static void
case_ddi_build_0116(void)
{
   static D3D12DDI_DEVICE_FUNCS_CORE_0109 base_core;
   static D3D12DDI_DEVICE_FUNCS_CORE_0116 core_0116_saved;
   D3D12DDI_DEVICE_FUNCS_CORE_0113 *core_0115 = &table.device_core_0113;
   D3D12DDI_DEVICE_FUNCS_CORE_0116 *core = &table.device_core_0116;
   const D3D12DDI_HRTTABLE h = handle_with(0x100);
   char expected[160];

   /* 0110 档的基表。 */
   memset(&state, 0, sizeof(state));
   state.build = 110;
   sink_reset();
   memset(&base_core, 0, sizeof(base_core));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, &base_core,
              sizeof(base_core), 0, h) == S_OK);

   /* 0115 档：核心表按 0113 版装。119 个同型项与基表相同，第 39、40 项是 0112
    * 档的入口，第 59、60、75、124 项是 0111 档的入口，第 125～127 项是 0113 档
    * 的三个应用特定驱动状态入口。 */
   memset(&state, 0, sizeof(state));
   state.build = 115;
   sink_reset();
   memset(core_0115, 0, sizeof(*core_0115));
   CHECK(sizeof(*core_0115) == sizeof(base_core) + 4 * sizeof(void *));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core_0115, sizeof(*core_0115),
              0, h) == S_OK);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: filled device core table, TableType=0 "
            "TableSize=%llu TableNum=0", (unsigned long long)sizeof(*core_0115));
   CHECK(sink_contains(expected));

#define CHECK_SAME_0115(name, index) CHECK(core_0115->name == base_core.name);
   D3D12_DDI_DEVICE_CORE_0113_SAME(CHECK_SAME_0115)
#undef CHECK_SAME_0115
   CHECK(core_0115->pfnCalcPrivateFenceSize ==
         d3d12_ddi_0112_pfnCalcPrivateFenceSize);
   CHECK(core_0115->pfnCreateFence == d3d12_ddi_0112_pfnCreateFence);
   CHECK(core_0115->pfnCalcPrivateHeapAndResourceSizes ==
         d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes);
   CHECK(core_0115->pfnCreateHeapAndResource ==
         d3d12_ddi_0111_pfnCreateHeapAndResource);
   CHECK(core_0115->pfnCheckResourceAllocationInfo ==
         d3d12_ddi_0111_pfnCheckResourceAllocationInfo);
   CHECK(core_0115->pfnGetTextureLayouts == d3d12_ddi_0111_pfnGetTextureLayouts);
   CHECK(core_0115->pfnGetApplicationSpecificDriverState ==
         d3d12_ddi_0113_pfnGetApplicationSpecificDriverState);
   CHECK(core_0115->pfnGetApplicationSpecificDriverBlobStatus ==
         d3d12_ddi_0113_pfnGetApplicationSpecificDriverBlobStatus);
   CHECK(core_0115->pfnGetApplicationSpecificDriverStateBlobSize ==
         d3d12_ddi_0113_pfnGetApplicationSpecificDriverStateBlobSize);

   /* 0116 档：与 0113 版同大小，第 39、40 项是本档的两个栅栏入口。 */
   memset(&state, 0, sizeof(state));
   state.build = 116;
   sink_reset();
   memset(core, 0, sizeof(*core));
   CHECK(sizeof(*core) == sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0113));
   CHECK(sizeof(*core) == sizeof(base_core) + 4 * sizeof(void *));
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0, h) ==
         S_OK);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: filled device core table, TableType=0 "
            "TableSize=%llu TableNum=0", (unsigned long long)sizeof(*core));
   CHECK(sink_contains(expected));

#define CHECK_SAME_0116(name, index) CHECK(core->name == base_core.name);
   D3D12_DDI_DEVICE_CORE_0116_SAME(CHECK_SAME_0116)
#undef CHECK_SAME_0116
   CHECK(core->pfnCalcPrivateFenceSize ==
         d3d12_ddi_0116_pfnCalcPrivateFenceSize);
   CHECK(core->pfnCreateFence == d3d12_ddi_0116_pfnCreateFence);
   CHECK(core->pfnCalcPrivateHeapAndResourceSizes ==
         d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes);
   CHECK(core->pfnCreateHeapAndResource ==
         d3d12_ddi_0111_pfnCreateHeapAndResource);
   CHECK(core->pfnCheckResourceAllocationInfo ==
         d3d12_ddi_0111_pfnCheckResourceAllocationInfo);
   CHECK(core->pfnGetTextureLayouts == d3d12_ddi_0111_pfnGetTextureLayouts);
   CHECK(core->pfnGetApplicationSpecificDriverState ==
         d3d12_ddi_0113_pfnGetApplicationSpecificDriverState);
   CHECK(core->pfnGetApplicationSpecificDriverBlobStatus ==
         d3d12_ddi_0113_pfnGetApplicationSpecificDriverBlobStatus);
   CHECK(core->pfnGetApplicationSpecificDriverStateBlobSize ==
         d3d12_ddi_0113_pfnGetApplicationSpecificDriverStateBlobSize);

   /* 0117 与 0118 档的核心表与 0116 档相同：填两次，与 0116 档的表逐字节相同。 */
   core_0116_saved = *core;
   {
      static const UINT builds[] = { 117, 118 };
      size_t i;

      for (i = 0; i < sizeof(builds) / sizeof(builds[0]); i++) {
         memset(&state, 0, sizeof(state));
         state.build = builds[i];
         sink_reset();
         memset(core, 0, sizeof(*core));
         CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0,
                    h) == S_OK);
         CHECK(memcmp(core, &core_0116_saved, sizeof(*core)) == 0);
         CHECK(core->pfnCreateFence == d3d12_ddi_0116_pfnCreateFence);
      }
   }

   /* 表大小：0113 与 0116 两版同大小，1000 字节（0111 与 0112 版的大小）在
    * 0115 与 0116 档下都被拒。 */
   memset(&state, 0, sizeof(state));
   state.build = 116;
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core,
              sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0112), 0, h) == E_INVALIDARG);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: invalid size: TableType=0 TableSize=%llu "
            "Expected=%llu",
            (unsigned long long)sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0112),
            (unsigned long long)sizeof(*core));
   CHECK(sink_contains(expected));

   memset(&state, 0, sizeof(state));
   state.build = 115;
   sink_reset();
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core,
              sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0112), 0, h) == E_INVALIDARG);
   CHECK(sink_contains(expected));
}

/* ---- 16. 平铺资源入口入参行与 pfnGetMipPacking 描述输出 -------------------- */

static void
case_tiled_arg_logging(void)
{
   const D3D12DDI_HRTTABLE h = handle_with(0x100);
   D3D12DDI_DEVICE_FUNCS_CORE_0109 *core = &table.device_core;
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 *list = &table.command_list;
   D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 *queue = &table.command_queue;
   D3D12DDI_HDEVICE hdev;
   D3D12DDI_HCOMMANDQUEUE hq;
   D3D12DDI_HCOMMANDLIST hcl;
   D3D12DDI_HRESOURCE hres;
   D3D12DDI_HRESOURCE hbuf;
   D3D12DDI_HHEAP hheap;
   D3D12DDI_HHEAP null_heap;
   struct d3d12_resource uncreated_res;
   /* 没有建出的命令列表：全零，标记不对（大小取足，入口只读标记）。 */
   static uint64_t uncreated_list[512];
   /* 没有建出的命令队列：全零，魔数不对。pfnUpdateTileMappings 写完入参行之后
    * 读队列对象的魔数，写一行原因后返回，队列句柄因此不用不可读的哨兵地址。 */
   static uint64_t uncreated_queue[64];
   struct d3d12_resource created_tex;
   D3D12DDI_TILED_RESOURCE_COORDINATE coords[10];
   D3D12DDI_TILE_REGION_SIZE sizes[10];
   D3D12DDI_TILE_RANGE_FLAGS range_flags[10];
   UINT heap_offsets[10];
   UINT range_counts[10];
   UINT packed = 0x55555555u;
   UINT tiles = 0x55555555u;
   char saved_verbose[1024];
   DWORD n_verbose;
   int had_verbose;
   UINT i;

   n_verbose = GetEnvironmentVariableA("RK_D3D12_VERBOSE", saved_verbose,
                                       sizeof(saved_verbose));
   had_verbose = n_verbose > 0 && n_verbose < sizeof(saved_verbose);
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);

   memset(&state, 0, sizeof(state));
   memset(&hdev, 0, sizeof(hdev));
   memset(&hq, 0, sizeof(hq));
   memset(&hcl, 0, sizeof(hcl));
   memset(&hres, 0, sizeof(hres));
   memset(&hbuf, 0, sizeof(hbuf));
   memset(&hheap, 0, sizeof(hheap));
   memset(&null_heap, 0, sizeof(null_heap));
   hdev.pDrvPrivate = (void *)0x1111;
   hq.pDrvPrivate = uncreated_queue;
   hcl.pDrvPrivate = (void *)0x3333;
   hres.pDrvPrivate = (void *)0x4444;
   hbuf.pDrvPrivate = (void *)0x5555;
   hheap.pDrvPrivate = (void *)0x6666;

   /* table 是多张表共用的联合体，每次只填入当前要调用的那一张。 */
   /* pfnGetMipPacking：空资源、未创建资源写 unknown；已创建资源写四项描述。 */
   CHECK(fill(D3D12DDI_TABLE_TYPE_DEVICE_CORE, core, sizeof(*core), 0, h) ==
         S_OK);
   sink_reset();
   hres.pDrvPrivate = NULL;
   core->pfnGetMipPacking(hdev, hres, &packed, &tiles);
   CHECK(packed == 0 && tiles == 0);
   CHECK(sink_contains("pfnGetMipPacking: device "));
   CHECK(sink_contains("(unknown): tiled resources are not supported"));

   sink_reset();
   memset(&uncreated_res, 0, sizeof(uncreated_res));
   hres.pDrvPrivate = &uncreated_res;
   packed = 0xAAAAAAAAu;
   tiles = 0xAAAAAAAAu;
   core->pfnGetMipPacking(hdev, hres, &packed, &tiles);
   CHECK(packed == 0 && tiles == 0);
   CHECK(sink_contains("(unknown): tiled resources are not supported"));

   sink_reset();
   memset(&created_tex, 0, sizeof(created_tex));
   created_tex.type = D3D12DDI_RT_TEXTURE2D;
   created_tex.texture.image = (void *)0x1;
   created_tex.desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   created_tex.desc.Width = 512;
   created_tex.desc.Height = 256;
   created_tex.desc.MipLevels = 10;
   created_tex.desc.Layout = D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
   hres.pDrvPrivate = &created_tex;
   packed = 0xAAAAAAAAu;
   tiles = 0xAAAAAAAAu;
   core->pfnGetMipPacking(hdev, hres, &packed, &tiles);
   CHECK(packed == 0 && tiles == 0);
   CHECK(sink_contains("Width=512 Height=256 MipLevels=10 Layout=2"));
   /* 详细开关关闭时第二次仅计数；打开后第二次写详细行。 */
   core->pfnGetMipPacking(hdev, hres, &packed, &tiles);
   CHECK(sink_count("pfnGetMipPacking: device ") == 1);
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   sink_reset();
   core->pfnGetMipPacking(hdev, hres, &packed, &tiles);
   CHECK(sink_count("pfnGetMipPacking: device ") == 1);
   core->pfnGetMipPacking(hdev, hres, &packed, &tiles);
   CHECK(sink_count("pfnGetMipPacking: device ") == 2);
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);

   /* pfnUpdateTileMappings：写前 8 个区域与前 8 个范围，首次写关键行，
    * 详细开关打开时后续写详细行，空指针安全。 */
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D, queue, sizeof(*queue), 0,
              h) == S_OK);
   for (i = 0; i < 10; i++) {
      coords[i].X = i;
      coords[i].Y = i + 1;
      coords[i].Z = 0;
      coords[i].Subresource = i + 2;
      sizes[i].NumTiles = 4 + i;
      sizes[i].UseBox = (i & 1u) ? TRUE : FALSE;
      sizes[i].Width = 2;
      sizes[i].Height = 2;
      sizes[i].Depth = 1;
      range_flags[i] =
         (i == 0) ? D3D12DDI_TILE_RANGE_FLAG_NONE :
         (i == 1) ? D3D12DDI_TILE_RANGE_FLAG_NULL :
         (i == 2) ? D3D12DDI_TILE_RANGE_FLAG_SKIP :
                    D3D12DDI_TILE_RANGE_FLAG_REUSE_SINGLE_TILE;
      heap_offsets[i] = 100 + i;
      range_counts[i] = 4 + i;
   }
   hres.pDrvPrivate = (void *)0x4444;
   sink_reset();
   queue->pfnUpdateTileMappings(hq, hres, 10, coords, sizes, hheap, 10,
                                range_flags, heap_offsets, range_counts,
                                D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(sink_count("pfnUpdateTileMappings: args: queue=") == 1);
   CHECK(sink_contains("regions=10"));
   CHECK(sink_contains("ranges=10"));
   CHECK(sink_contains("flags=0x0"));
   CHECK(sink_contains("region[0]: coord=(0,1,0,sub=2)"));
   CHECK(sink_contains("region[7]: coord=(7,8,0,sub=9)"));
   CHECK(!sink_contains("region[8]:"));
   CHECK(sink_contains("range[0]: flag=0x0 offset=100 count=4"));
   CHECK(sink_contains("range[7]: flag=0x4 offset=107 count=11"));
   CHECK(!sink_contains("range[8]:"));

   /* 详细开关关闭时第二次不再写；打开后写出 V 行。 */
   queue->pfnUpdateTileMappings(hq, hres, 10, coords, sizes, hheap, 10,
                                range_flags, heap_offsets, range_counts,
                                D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD);
   CHECK(sink_count("pfnUpdateTileMappings: args: queue=") == 1);

   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   sink_reset();
   queue->pfnUpdateTileMappings(hq, hres, 1, coords, NULL, hheap, 1, NULL, NULL,
                                NULL, D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(sink_count("pfnUpdateTileMappings: args: queue=") == 1);
   CHECK(sink_contains("sizes=NULL"));
   CHECK(sink_contains("flags_arr=NULL offsets=NULL counts=NULL"));
   queue->pfnUpdateTileMappings(hq, hres, 0, NULL, NULL, null_heap, 0, NULL,
                                NULL, NULL,
                                D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD);
   CHECK(sink_count("pfnUpdateTileMappings: args: queue=") == 2);
   CHECK(sink_contains("regions=0 coords=NULL sizes=NULL heap=NULL ranges=0"));
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);

   /* pfnCopyTileMappings：写全入参，支持空指针与两种映射标志。 */
   sink_reset();
   queue->pfnCopyTileMappings(hq, hres, &coords[0], hbuf, &coords[1],
                              &sizes[0], D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(sink_count("pfnCopyTileMappings: args: queue=") == 1);
   CHECK(sink_contains("dst_coord=(0,1,0,sub=2)"));
   CHECK(sink_contains("src_coord=(1,2,0,sub=3)"));
   CHECK(sink_contains("flags=0x0"));
   queue->pfnCopyTileMappings(hq, hres, NULL, hbuf, NULL, NULL,
                              D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD);
   CHECK(sink_count("pfnCopyTileMappings: args: queue=") == 1);
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   sink_reset();
   queue->pfnCopyTileMappings(hq, hres, NULL, hbuf, NULL, NULL,
                              D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD);
   CHECK(sink_count("pfnCopyTileMappings: args: queue=") == 1);
   queue->pfnCopyTileMappings(hq, hres, &coords[0], hbuf, &coords[1],
                              &sizes[0], D3D12DDI_TILE_MAPPING_FLAG_NONE);
   CHECK(sink_count("pfnCopyTileMappings: args: queue=") == 2);
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);

   /* pfnCopyTiles：写全入参，覆盖枚举取值与空指针。入口写完入参行之后读列表
    * 对象的标记核对录制态，列表句柄因此指向一块全零的内存（没有建出的列表，
    * 写一行原因后返回），不用不可读的哨兵地址。 */
   CHECK(fill(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, list, sizeof(*list), 0, h) ==
         S_OK);
   hcl.pDrvPrivate = uncreated_list;
   sink_reset();
   list->pfnCopyTiles(hcl, hres, &coords[0], &sizes[0], hbuf, 65536ull,
                      D3D12DDI_TILE_COPY_FLAG_NONE);
   CHECK(sink_count("pfnCopyTiles: args: cmdlist=") == 1);
   CHECK(sink_contains("buffer_offset=65536 flags=0x0"));
   list->pfnCopyTiles(
      hcl, hres, NULL, NULL, hbuf, 0ull,
      D3D12DDI_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE);
   CHECK(sink_count("pfnCopyTiles: args: cmdlist=") == 1);
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   sink_reset();
   list->pfnCopyTiles(
      hcl, hres, NULL, NULL, hbuf, 131072ull,
      D3D12DDI_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER);
   CHECK(sink_count("pfnCopyTiles: args: cmdlist=") == 1);
   list->pfnCopyTiles(hcl, hres, &coords[0], &sizes[0], hbuf, 0ull,
                      D3D12DDI_TILE_COPY_FLAG_NONE);
   CHECK(sink_count("pfnCopyTiles: args: cmdlist=") == 2);
   SetEnvironmentVariableA("RK_D3D12_VERBOSE",
                           had_verbose ? saved_verbose : NULL);
}

/* ---- 17. 表类型 30：着色器缓存的函数表 ------------------------------------- */

/* 0118 版只有一个 pfnShaderCacheGetCaps；大小取精确相等（8 字节），大小不符按
 * 现有"大小不符"的返回码拒绝并写原因，表为空同样拒绝。 */
static void
case_shader_cache_funcs_table(void)
{
   D3D12DDI_SHADERCACHE_FUNCS_0118 funcs;
   const D3D12DDI_TABLE_TYPE type = D3D12DDI_TABLE_TYPE_0114_SHADERCACHE_FUNCS;
   const D3D12DDI_HRTTABLE h = handle_with(0x300);
   char expected[160];

   memset(&state, 0, sizeof(state));
   sink_reset();
   memset(&funcs, 0, sizeof(funcs));
   CHECK(fill(type, &funcs, sizeof(funcs), 0, h) == S_OK);
   CHECK(funcs.pfnShaderCacheGetCaps != NULL);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: filled shader cache funcs 0118 table, "
            "TableType=30 TableSize=%llu TableNum=0",
            (unsigned long long)sizeof(funcs));
   CHECK(sink_contains(expected));

   /* 大小 24：按大小不符拒绝，表里的指针不被改写。 */
   memset(&funcs, 0, sizeof(funcs));
   CHECK(fill(type, &funcs, 24, 0, h) == E_INVALIDARG);
   CHECK(funcs.pfnShaderCacheGetCaps == NULL);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: invalid size: TableType=30 TableSize=24 "
            "Expected=%llu TableNum=0, return E_INVALIDARG (0x80070057)",
            (unsigned long long)sizeof(funcs));
   CHECK(sink_contains(expected));

   /* 表为空：拒绝并写原因。 */
   CHECK(fill(type, NULL, sizeof(funcs), 0, h) == E_INVALIDARG);
   snprintf(expected, sizeof(expected),
            "pfnFillDDITable: invalid argument: pTable is NULL, TableType=30 "
            "TableSize=%llu TableNum=0",
            (unsigned long long)sizeof(funcs));
   CHECK(sink_contains(expected));
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);

   case_fill_all();
   case_render_pass_table();
   case_shader_cache_funcs_table();
   case_fill_one_table_at_a_time();
   case_sizes();
   case_table_types();
   case_null_table();
   case_repeat();
   case_optional();
   case_definite_queries();
   case_raytracing_acceleration_structure_entries();
   case_pipeline_library_members();
   case_shader_comment_member();
   case_mesh_shader_members();
   case_video_tables();
   case_video_tables_version();
   case_ddi_build_sizes();
   case_ddi_build_0111();
   case_ddi_build_0112();
   case_ddi_build_0113();
   case_ddi_build_0114();
   case_ddi_build_0116();
   case_tiled_arg_logging();

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_ddi_tables_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
