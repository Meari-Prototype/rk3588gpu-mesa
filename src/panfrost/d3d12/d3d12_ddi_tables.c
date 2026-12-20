/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 填表入口的实现（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
 *
 * pfnFillDDITable 每次收到运行时给的一张表：先按表类型核对表大小，再把这张表
 * 填满桩（d3d12_ddi_stubs_*），最后按固定次序调用十一个区的函数覆盖已实现的项
 * （d3d12_ddi_areas.h）。命令列表表按表号把运行时表句柄记进适配器对象，供设备
 * 以后使用；三张视频命令列表表（表类型 12、14、21）各记一个句柄，表号只收 0。
 *
 * 表大小取精确相等（模块文档 design.md 的"表大小"）：
 * - 设备核心与命令列表表的大小按适配器上记下的 DDI 构建号取版本档表的
 *   core_size、command_list_size（版本档表有 0118～0110 九档，核心表即 0116
 *   版、0113 版、0112、0111 与 0109 五版，命令列表表为 0114 版与 0108 版两版）；
 *   还没有建设备时按最低档 0110 并写一行说明；
 * - 命令队列 0001 各等于自己结构的大小；
 * - 扩展特性 0096 等于自己结构的大小（4 个函数指针，x64 与 arm64 上都是 32
 *   字节，与开发板实测的 TableSize=32 一致）；填桩之后经
 *   d3d12_ext_features_install 装上四个真函数（按登记表分派，d3d12_ext_features.c）；
 * - 渲染通道 0053 等于 D3D12DDI_RENDER_PASS_FUNCS_0053 的大小（x64 与 arm64 上
 *   16 字节、x86 上 8 字节，按 sizeof 写），两项都装显式通道的入口；不论扩展
 *   特性 10 是否报出都填满（运行时只在报出之后才要这张表）；
 * - 着色器缓存的函数表 0118（表类型 30）等于 D3D12DDI_SHADERCACHE_FUNCS_0118
 *   的大小（一个函数指针），装 pfnShaderCacheGetCaps；与扩展特性 4 的启用的先后
 *   不作假设，填的时候不看设备状态；
 * - DXGI 按运行时给的大小认版本：168 字节是 1.4，176 字节是 1.5 或 1.6.1。
 *   两版大小相同而槽 16、20 的原型不同，按协商到的 DDI 版本选；本驱动报告的
 *   最低档是 0110，176 字节一律取 1.6.1（模块文档 versions/README.md）；
 * - 视频七种表类型各按启用的 VIDEO 特性版本取结构（模块文档
 *   rk3588gpu-win/docs/video/d3d12-video/ddi/）：启用 30 时设备视频 0082_0、三张列表表 0094，
 *   启用 44 时设备视频 0110、处理列表 0106、编码列表 0103（解码列表与视频队列
 *   两版相同）。启用之前就要视频表时按 30 装并写一行说明。队列的三种表类型
 *   11、13、22 共用同一个结构，容器里另记是哪一类。
 *
 * 日志按"只写一次再计数"：原因键是表类型加用途后缀（填好 ":filled"、大小
 * 不符 ":size"、表为空 ":null"、表号越界 ":num"、不认识的类型用空串），由
 * d3d12_type_key_format 写进栈上的缓冲（日志模块登记时复制内容）。成功填表的
 * 行每次表类型第一次写，详细行不另写。
 *
 * 文档：D12-LOAD-DDI
 */

#include "d3d12_ddi_tables.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_asd.h"
#include "d3d12_cmd_rpass.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_bypass.h"
#include "d3d12_ddi_core_ver.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_ddi_version.h"
#include "d3d12_ext_features.h"
#include "d3d12_log.h"
#include "d3d12_video_ddi_ver.h"

/* 日志行里的表名。 */
static const char *
d3d12_ddi_table_name(D3D12DDI_TABLE_TYPE tableType)
{
   switch (tableType) {
   case D3D12DDI_TABLE_TYPE_DEVICE_CORE:
      return "device core";
   case D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D:
      return "command list";
   case D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D:
      return "command queue";
   case D3D12DDI_TABLE_TYPE_DXGI:
      return "DXGI";
   case D3D12DDI_TABLE_TYPE_0096_EXTENDED_FEATURES:
      return "extended features 0096";
   case D3D12DDI_TABLE_TYPE_0043_RENDER_PASS:
      return "render pass 0053";
   case D3D12DDI_TABLE_TYPE_0114_SHADERCACHE_FUNCS:
      return "shader cache funcs 0118";
   case D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO:
      return "video device";
   case D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_DECODE:
      return "video decode list";
   case D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS:
      return "video process list";
   case D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE:
      return "video encode list";
   case D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_DECODE:
      return "video decode queue";
   case D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_PROCESS:
      return "video process queue";
   case D3D12DDI_TABLE_TYPE_0053_COMMAND_QUEUE_VIDEO_ENCODE:
      return "video encode queue";
   default:
      return "unknown";
   }
}

/* 表类型 20（渲染通道，0053 版）的两项：显式通道的 BeginRenderPass 与
 * EndRenderPass。不归十一个区：这张表没有桩，填表入口在桩与区之后装上两个入口。
 * 不论扩展特性 10 是否报出都填满两项：运行时的两种调用次序（先填表还是先启用
 * 特性）都成立，提前填好也省一次判断。 */
static void
d3d12_ddi_fill_render_pass(const struct d3d12_ddi_tables *tables)
{
   if (!tables->render_pass_0053)
      return;
   tables->render_pass_0053->pfnBeginRenderPass =
      d3d12_cmd_list_begin_render_pass;
   tables->render_pass_0053->pfnEndRenderPass = d3d12_cmd_list_end_render_pass;
}

/* 基表转换的骨架：区函数与桩都按基表（核心 0109、命令列表 0108）填写，
 * 填好后按建设备时记下的档写进运行时给的表。0110 档的新版表就是基表：整表
 * 复制。0111 及以后各档的表结构不同，由 d3d12_ddi_core_ver.c 与
 * d3d12_ddi_bypass.cpp 一类的模块把基表转换成新版表（同型项逐项赋值、换型项
 * 装本档的入口、新增项装新函数）。 */
static void
d3d12_ddi_core_from_base(const D3D12DDI_DEVICE_FUNCS_CORE_0109 *base,
                         VOID *target, UINT build)
{
   switch (build) {
   case D3D12_DDI_BUILD_LOWEST:
      memcpy(target, base, sizeof(*base));
      break;
   case D3D12DDI_BUILD_VERSION_0111:
      d3d12_ddi_core_ver_fill_0111((D3D12DDI_DEVICE_FUNCS_CORE_0111 *)target,
                                   base);
      break;
   case D3D12DDI_BUILD_VERSION_0112:
      d3d12_ddi_core_ver_fill_0112((D3D12DDI_DEVICE_FUNCS_CORE_0112 *)target,
                                   base);
      break;
   case D3D12DDI_BUILD_VERSION_0113:
   case D3D12DDI_BUILD_VERSION_0114:
   case D3D12DDI_BUILD_VERSION_0115:
      /* 0115 档的核心表与 0114、0113 档相同（头文件里没有 0115 版核心表），
       * 按 0113 版装。 */
      d3d12_ddi_core_ver_fill_0113((D3D12DDI_DEVICE_FUNCS_CORE_0113 *)target,
                                   base);
      break;
   case D3D12DDI_BUILD_VERSION_0116:
   case D3D12DDI_BUILD_VERSION_0117:
   case D3D12DDI_BUILD_VERSION_0118:
      /* 0117 与 0118 档的核心表与 0116 档相同（三档都按 0116 版装，第 39、40
       * 项是两个收 D3D12DDIARG_CREATE_FENCE_0116 的入口）。 */
      d3d12_ddi_core_ver_fill_0116((D3D12DDI_DEVICE_FUNCS_CORE_0116 *)target,
                                   base);
      break;
   default:
      /* 版本档表里有这一档但没有转换的 case：目标表保持调用方的初值（调用
       * 前已清零），不装错项。 */
      break;
   }
}

/* 命令列表表按档转换：0114 及以后各档的表是 0114 版（39 个应用句柄入口），
 * 其余档（0110～0113）是基表 0108 版，整表复制。0114 档先把本次填好的基表复制
 * 进 d3d12_ddi_bypass.cpp 的快照（入口从快照调用同一槽位的现有函数），再装
 * 表。 */
static void
d3d12_ddi_command_list_from_base(
   const D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 *base, VOID *target, UINT build)
{
   if (build >= D3D12DDI_BUILD_VERSION_0114) {
      d3d12_ddi_bypass_snapshot(base);
      d3d12_ddi_bypass_fill_0114(
         (D3D12DDI_COMMAND_LIST_FUNCS_3D_0114 *)target, base);
      return;
   }
   memcpy(target, base, sizeof(*base));
}

/* 本张视频表是否按启用 44 的新版结构装：适配器上没有 VIDEO 的启用记录时按
 * 起点报告的版本 30 装，并写一行说明（运行时在启用之前要视频表的次序在开发板
 * 上没有见到）。启用版本里只有 44 换结构；30 与未启用都是基表的版本。 */
static int
d3d12_ddi_video_layout_new(const struct d3d12_ddi_tables_state *state)
{
   if (state->video_feature_version == 0) {
      D3D12_LOG_ONCE("video tables before enable",
                     "pfnFillDDITable: video table requested before the video "
                     "feature is enabled, using the 0099_0 (30) layout");
      return 0;
   }
   return state->video_feature_version >=
          (UINT)D3D12DDI_FEATURE_VERSION_VIDEO_0113_0;
}

/* 按固定次序调用十一个区的函数覆盖已实现的项；本次那张表的桩已由调用方填好。
 * 本次只有一张表，容器里其余指针为空。 */
static void
d3d12_ddi_fill_areas(const struct d3d12_ddi_tables *tables)
{
   d3d12_ddi_area_memory(tables);
   d3d12_ddi_area_textures(tables);
   d3d12_ddi_area_descriptors(tables);
   d3d12_ddi_area_root_signature(tables);
   d3d12_ddi_area_pipelines(tables);
   d3d12_ddi_area_command_lists(tables);
   d3d12_ddi_area_queues(tables);
   d3d12_ddi_area_queries(tables);
   d3d12_ddi_area_indirect(tables);
   d3d12_ddi_area_present(tables);
   d3d12_ddi_area_video(tables);
}

HRESULT
d3d12_ddi_tables_fill(struct d3d12_ddi_tables_state *state,
                      D3D12DDI_TABLE_TYPE tableType, VOID *pTable,
                      SIZE_T tableSize, UINT uTableNum,
                      D3D12DDI_HRTTABLE hTable)
{
   const unsigned long type_num = (unsigned long)tableType;
   struct d3d12_ddi_tables tables;
   const struct d3d12_ddi_build_row *row;
   const char *name;
   char key[D3D12_TYPE_KEY_LEN];
   char expected[32];
   SIZE_T expected_size = 0;
   UINT build = state->build;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 base_core;
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 base_list;
   D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 base_video_device;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 base_video_process;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 base_video_encode;
   int fill_dxgi_1_4 = 0;
   int video_new = 0;

   /* 按适配器上记下的档取期望大小与结构；还没有建设备时按最低档 0110 并
    * 写一行说明（运行时先取表后建设备的次序在开发板上没有见到）。 */
   if (build == 0) {
      build = D3D12_DDI_BUILD_LOWEST;
      D3D12_LOG_ONCE("fill before device creation",
                     "pfnFillDDITable: fill before device creation, using "
                     "0110 layout");
   }
   row = d3d12_ddi_version_row(build);
   if (row == NULL) {
      build = D3D12_DDI_BUILD_LOWEST;
      row = d3d12_ddi_version_row(build);
   }

   /* 表类型与期望大小。不认识的类型（含表类型 7、10 与头文件中没有的 5、6、
    * 18）按类型返回 E_NOTIMPL，只写一次：运行时以后为其它表调用时从汇总行看
    * 次数。 */
   switch (tableType) {
   case D3D12DDI_TABLE_TYPE_DEVICE_CORE:
      expected_size = row->core_size;
      break;
   case D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D:
      expected_size = row->command_list_size;
      break;
   case D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D:
      expected_size = sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001);
      break;
   case D3D12DDI_TABLE_TYPE_DXGI:
      /* 1.4 是 168 字节，1.5 与 1.6.1 是 176 字节；176 取 1.6.1。 */
      fill_dxgi_1_4 = (tableSize == sizeof(DXGI1_4_DDI_BASE_FUNCTIONS));
      break;
   case D3D12DDI_TABLE_TYPE_0096_EXTENDED_FEATURES:
      expected_size = sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096);
      break;
   case D3D12DDI_TABLE_TYPE_0043_RENDER_PASS:
      expected_size = sizeof(D3D12DDI_RENDER_PASS_FUNCS_0053);
      break;
   case D3D12DDI_TABLE_TYPE_0114_SHADERCACHE_FUNCS:
      /* 表类型 30 的 0118 版只有一个 pfnShaderCacheGetCaps。这张表与扩展特性 4
       * 的启用的先后不作假设：不论启用与否都填。 */
      expected_size = sizeof(D3D12DDI_SHADERCACHE_FUNCS_0118);
      break;
   case D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO:
      video_new = d3d12_ddi_video_layout_new(state);
      expected_size = video_new ? sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0110)
                                : sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0);
      break;
   case D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_DECODE:
      /* 解码列表表的 0094 版在启用 44 时不变。 */
      d3d12_ddi_video_layout_new(state);
      expected_size = sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094);
      break;
   case D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS:
      video_new = d3d12_ddi_video_layout_new(state);
      expected_size = video_new
                         ? sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0106)
                         : sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094);
      break;
   case D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE:
      video_new = d3d12_ddi_video_layout_new(state);
      expected_size = video_new
                         ? sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0103)
                         : sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094);
      break;
   case D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_DECODE:
   case D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_PROCESS:
   case D3D12DDI_TABLE_TYPE_0053_COMMAND_QUEUE_VIDEO_ENCODE:
      /* 视频队列表的 0020 版在启用 44 时不变。 */
      d3d12_ddi_video_layout_new(state);
      expected_size = sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020);
      break;
   default:
      d3d12_type_key_format(key, sizeof(key), type_num, "");
      D3D12_LOG_ONCE(key,
                     "pfnFillDDITable: unknown table type: TableType=%d "
                     "TableSize=%llu TableNum=%u, return E_NOTIMPL "
                     "(0x80004001)",
                     (int)tableType, (unsigned long long)tableSize,
                     (unsigned)uTableNum);
      return E_NOTIMPL;
   }
   name = d3d12_ddi_table_name(tableType);
   if (tableType == D3D12DDI_TABLE_TYPE_DXGI) {
      snprintf(expected, sizeof(expected), "%llu or %llu",
               (unsigned long long)sizeof(DXGI1_4_DDI_BASE_FUNCTIONS),
               (unsigned long long)sizeof(DXGI1_6_1_DDI_BASE_FUNCTIONS));
      if (tableSize != sizeof(DXGI1_4_DDI_BASE_FUNCTIONS) &&
          tableSize != sizeof(DXGI1_6_1_DDI_BASE_FUNCTIONS)) {
         d3d12_type_key_format(key, sizeof(key), type_num, ":size");
         D3D12_LOG_ONCE(key,
                        "pfnFillDDITable: invalid size: TableType=%d "
                        "TableSize=%llu Expected=%s TableNum=%u, return "
                        "E_INVALIDARG (0x80070057)",
                        (int)tableType, (unsigned long long)tableSize,
                        expected, (unsigned)uTableNum);
         return E_INVALIDARG;
      }
   } else {
      snprintf(expected, sizeof(expected), "%llu",
               (unsigned long long)expected_size);
      if (tableSize != expected_size) {
         d3d12_type_key_format(key, sizeof(key), type_num, ":size");
         D3D12_LOG_ONCE(key,
                        "pfnFillDDITable: invalid size: TableType=%d "
                        "TableSize=%llu Expected=%s TableNum=%u, return "
                        "E_INVALIDARG (0x80070057)",
                        (int)tableType, (unsigned long long)tableSize,
                        expected, (unsigned)uTableNum);
         return E_INVALIDARG;
      }
   }

   /* 表为空时不写任何项：写类型、大小与表号后拒绝。 */
   if (!pTable) {
      d3d12_type_key_format(key, sizeof(key), type_num, ":null");
      D3D12_LOG_ONCE(key,
                     "pfnFillDDITable: invalid argument: pTable is NULL, "
                     "TableType=%d TableSize=%llu TableNum=%u, return "
                     "E_INVALIDARG (0x80070057)",
                     (int)tableType, (unsigned long long)tableSize,
                     (unsigned)uTableNum);
      return E_INVALIDARG;
   }

   memset(&tables, 0, sizeof(tables));
   if (tableType == D3D12DDI_TABLE_TYPE_DEVICE_CORE) {
      /* 区函数与桩按基表（0109）填写，填好后按档写进运行时给的表；0110 档
       * 就是整表复制。 */
      memset(&base_core, 0, sizeof(base_core));
      tables.device_core = &base_core;
      d3d12_ddi_stubs_device_core(tables.device_core);
   } else if (tableType == D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D) {
      /* 命令列表表按表号记下运行时表句柄；表号超出 0..1 时写出取值并拒绝，
       * 已记的句柄保持不变。 */
      if (uTableNum >= D3D12_DDI_COMMAND_LIST_TABLE_COUNT) {
         d3d12_type_key_format(key, sizeof(key), type_num, ":num");
         D3D12_LOG_ONCE(key,
                        "pfnFillDDITable: command list table number out of "
                        "range: TableType=%d TableSize=%llu TableNum=%u "
                        "(range 0..%u), return E_INVALIDARG (0x80070057)",
                        (int)tableType, (unsigned long long)tableSize,
                        (unsigned)uTableNum,
                        (unsigned)(D3D12_DDI_COMMAND_LIST_TABLE_COUNT - 1));
         return E_INVALIDARG;
      }
      state->command_list[uTableNum] = hTable;
      memset(&base_list, 0, sizeof(base_list));
      tables.command_list = &base_list;
      d3d12_ddi_stubs_command_list(tables.command_list);
   } else if (tableType == D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D) {
      tables.command_queue = pTable;
      d3d12_ddi_stubs_command_queue(tables.command_queue);
   } else if (tableType == D3D12DDI_TABLE_TYPE_DXGI) {
      if (fill_dxgi_1_4) {
         tables.dxgi_1_4 = pTable;
         d3d12_ddi_stubs_dxgi_1_4(tables.dxgi_1_4);
      } else {
         tables.dxgi_1_6_1 = pTable;
         d3d12_ddi_stubs_dxgi_1_6_1(tables.dxgi_1_6_1);
      }
   } else if (tableType == D3D12DDI_TABLE_TYPE_0096_EXTENDED_FEATURES) {
      tables.extended_features_0096 = pTable;
      d3d12_ddi_stubs_extended_features_0096(tables.extended_features_0096);
      /* 四个函数装成按登记表分派的真函数（d3d12_ext_features.c）：登记表现有
       * VIDEO、着色器缓存与渲染通道三行，缺省报着色器缓存与渲染通道两个特性；
       * 特性、版本或回调表类型不在登记表里时启用与回调表登记返回 E_INVALIDARG。 */
      d3d12_ext_features_install(tables.extended_features_0096);
   } else if (tableType == D3D12DDI_TABLE_TYPE_0043_RENDER_PASS) {
      tables.render_pass_0053 = pTable;
   } else if (tableType == D3D12DDI_TABLE_TYPE_0114_SHADERCACHE_FUNCS) {
      /* 表类型 30：没有桩，直接装 pfnShaderCacheGetCaps（d3d12_asd.c）。 */
      d3d12_asd_install((D3D12DDI_SHADERCACHE_FUNCS_0118 *)pTable);
   } else if (tableType == D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO) {
      /* 区函数与桩按基表（0082_0）填写，填好后按启用的版本写进运行时给的表：
       * 30 就是整表复制，44 由 d3d12_video_ddi_ver.c 写进 0110 版。 */
      memset(&base_video_device, 0, sizeof(base_video_device));
      tables.video_device = &base_video_device;
      d3d12_ddi_stubs_video_device(tables.video_device);
   } else if (tableType == D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_DECODE ||
              tableType == D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS ||
              tableType == D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE) {
      /* 三张视频命令列表表按表类型各记一个运行时表句柄；表号只收 0（视频列
       * 表没有 Bundle，说明页也没有写表号的取值，上板读回运行时实际给的表
       * 号）。表号不是 0 时写出取值并拒绝，已记的句柄不变。 */
      if (uTableNum != 0) {
         d3d12_type_key_format(key, sizeof(key), type_num, ":num");
         D3D12_LOG_ONCE(key,
                        "pfnFillDDITable: video command list table number "
                        "out of range: TableType=%d TableSize=%llu "
                        "TableNum=%u (range 0..0), return E_INVALIDARG "
                        "(0x80070057)",
                        (int)tableType, (unsigned long long)tableSize,
                        (unsigned)uTableNum);
         return E_INVALIDARG;
      }
      if (tableType == D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_DECODE) {
         state->video_decode_list = hTable;
         tables.video_decode_list = pTable;
         d3d12_ddi_stubs_video_decode_list(tables.video_decode_list);
      } else if (tableType ==
                 D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS) {
         state->video_process_list = hTable;
         memset(&base_video_process, 0, sizeof(base_video_process));
         tables.video_process_list = &base_video_process;
         d3d12_ddi_stubs_video_process_list(tables.video_process_list);
      } else {
         state->video_encode_list = hTable;
         memset(&base_video_encode, 0, sizeof(base_video_encode));
         tables.video_encode_list = &base_video_encode;
         d3d12_ddi_stubs_video_encode_list(tables.video_encode_list);
      }
   } else {
      /* 视频队列表的三种表类型（11 解码、13 处理、22 编码）共用一个结构与一
       * 份桩；容器里另记是哪一类，后续包的执行入口按它分派。 */
      tables.video_queue = pTable;
      if (tableType == D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_DECODE)
         tables.video_queue_type = D3D12_DDI_VIDEO_QUEUE_DECODE;
      else if (tableType ==
               D3D12DDI_TABLE_TYPE_0022_COMMAND_QUEUE_VIDEO_PROCESS)
         tables.video_queue_type = D3D12_DDI_VIDEO_QUEUE_PROCESS;
      else
         tables.video_queue_type = D3D12_DDI_VIDEO_QUEUE_ENCODE;
      d3d12_ddi_stubs_video_queue(tables.video_queue);
   }
   d3d12_ddi_fill_areas(&tables);
   /* 渲染通道函数表不归区：两个入口在区之后装上。 */
   d3d12_ddi_fill_render_pass(&tables);

   /* 基表按记下的档写进运行时给的表。核心表与命令列表表先清零再转换：以后
    * 各档的目标表比基表大，基表填不到的新增项保持空指针。视频表同理：启用 44
    * 时三张表的目标结构比基表大或原型不同，先生成基表再转换。 */
   if (tableType == D3D12DDI_TABLE_TYPE_DEVICE_CORE) {
      memset(pTable, 0, tableSize);
      d3d12_ddi_core_from_base(&base_core, pTable, build);
   } else if (tableType == D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D) {
      memset(pTable, 0, tableSize);
      d3d12_ddi_command_list_from_base(&base_list, pTable, build);
   } else if (tableType == D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO) {
      memset(pTable, 0, tableSize);
      if (video_new)
         d3d12_video_ddi_ver_fill_device_0110(
            (D3D12DDI_DEVICE_FUNCS_VIDEO_0110 *)pTable, &base_video_device);
      else
         memcpy(pTable, &base_video_device, sizeof(base_video_device));
   } else if (tableType == D3D12DDI_TABLE_TYPE_0022_COMMAND_LIST_VIDEO_PROCESS) {
      memset(pTable, 0, tableSize);
      if (video_new)
         d3d12_video_ddi_ver_fill_process_0106(
            (D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0106 *)pTable,
            &base_video_process);
      else
         memcpy(pTable, &base_video_process, sizeof(base_video_process));
   } else if (tableType == D3D12DDI_TABLE_TYPE_0053_COMMAND_LIST_VIDEO_ENCODE) {
      memset(pTable, 0, tableSize);
      if (video_new)
         d3d12_video_ddi_ver_fill_encode_0103(
            (D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0103 *)pTable,
            &base_video_encode);
      else
         memcpy(pTable, &base_video_encode, sizeof(base_video_encode));
   }

   /* 填好的表与表号：每张表第一次填时写一行关键行（运行时按表类型各填一次；
    * 建拆循环里重复填同一张表只计数）。 */
   d3d12_type_key_format(key, sizeof(key), type_num, ":filled");
   D3D12_LOG_ONCE(key,
                  "pfnFillDDITable: filled %s table, TableType=%d "
                  "TableSize=%llu TableNum=%u",
                  name, (int)tableType, (unsigned long long)tableSize,
                  (unsigned)uTableNum);
   return S_OK;
}

HRESULT
d3d12_ddi_tables_get_optional(UINT32 *puEntries,
                              D3D12DDI_TABLE_REQUEST *pRequests)
{
   (void)pRequests;
   if (!puEntries) {
      D3D12_LOG_ONCE("null puEntries",
                     "pfnGetOptionalDDITables: invalid argument: puEntries is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   D3D12_LOG_ONCE("return 0 tables",
                  "pfnGetOptionalDDITables: return 0 tables, *puEntries "
                  "in=%u",
                  (unsigned)*puEntries);
   *puEntries = 0;
   return S_OK;
}
