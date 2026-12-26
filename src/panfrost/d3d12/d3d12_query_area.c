/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-LOAD-DDI
 */

/*
 * queries 区的实现（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/ 与
 * rk3588gpu-win/docs/d3d12/commands/timestamp-queries/）。
 *
 * 本文件实现 queries 一区的设备核心表项：查询堆的 pfnCalcPrivateQueryHeapSize、
 * pfnCreateQueryHeap 与 pfnDestroyQueryHeap（下标 68～70）；以及命令列表表的
 * 查询三项：pfnBeginQuery、pfnEndQuery 与 pfnResolveQueryData（下标 20～22）。
 * 堆对象、建拆与建立参数的校验在 d3d12_query_heap.c，命令三项在
 * d3d12_cmd_query.c。本驱动收两类时间戳查询堆（TIMESTAMP 与
 * COPY_QUEUE_TIMESTAMP）与时间戳查询，另收遮挡与二值遮挡、四路流输出统计、
 * 视频解码统计、两类管线统计与网格图元池；其余查询堆与查询类型写原因拒绝。
 *
 * 0109 设备核心表的下标 68～70 与 0108 命令列表表的下标 20～22
 * （d3d12_ddi_members.h）由本区写入；本区不覆盖的项保持 d3d12_ddi_stubs_* 填的
 * 桩。一次填表只有一张表非空：两个分支各判各的。
 *
 * 本区另装设备核心表上四个"有确定答复的查询"（下标 82、108、109、123）：
 * - pfnQueryNodeMap：本驱动只有一个节点，映射数组写满；
 * - pfnCheckDriverMatchingIdentifier 对数据类型 1（应用特定驱动状态）按
 *   d3d12_app_state.h 的匹配标识回答，与光线追踪层级无关；其余类型见下一条；
 * - pfnCheckDriverMatchingIdentifier 与
 *   pfnGetRaytracingAccelerationStructurePrebuildInfo：两项先按适配器回答的光线
 *   追踪层级判（d3d12_adapter_rt_tier，与 pfnGetCaps 回答 1006 的同一结果）。
 *   层级为 0 时保持不支持的两项回答：预建信息三个字节数写 0 并写原因，匹配标识回
 *   D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE
 *   （值 1；桩的值初始化的 0 是 COMPATIBLE_WITH_DEVICE，会告诉运行时任何序列化
 *   数据都与本设备兼容 [SDK: um/d3d12umddi.h]）。层级不低于 1.0（后端报告光追
 *   管线时的 1.2）时两项走真实回答：预建信息经 d3d12_rt_rules.h 核对构建
 *   输入再调后端表（d3d12_rt_backend.h 光线追踪一节）取三个大小，匹配标识从后端取本
 *   驱动的 32 字节标识经 d3d12_rt_check_driver_matching_identifier 比较。运行时在
 *   层级为 0 时也把这两项交给驱动（开发板实测），因此入口第一步是读层级，不是核对
 *   入参。结构类型 2（OMM 数组）的预建信息按直方图算（d3d12_rt_omm_*），匹配标识
 *   在加速结构的兼容 UUID 之外再比一次 OMM 格式的兼容 UUID（数据类型只有 0/1，
 *   没有 OMM 数组的取值，见那一处的注释）；
 * - pfnGetWorkGraphMemoryRequirements：返回类型是 void、带一个 _Out_ 结构
 *   [SDK: um/d3d12umddi.h 与 13131-13132]，本驱动不支持工作图，输出写
 *   0，运行时不会读到未初始化的内存。
 * 每个查询第一次被调用时写一行（对象、入参与写出的答复），之后只计数。
 */

#include "d3d12_ddi_areas.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_adapter.h"
#include "d3d12_app_state.h"
#include "d3d12_caps_rules.h"
#include "d3d12_cmd_query.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_query_heap.h"
#include "d3d12_rt_backend.h"
#include "d3d12_rt_rules.h"

/* 预建信息带 PERFORM_UPDATE 时补给核对与换算的源地址占位值：预建入参没有源
 * 地址，规范允许占位（[参考: ext-src/DirectX-Specs/d3d/Raytracing.md 的
 * GetRaytracingAccelerationStructurePrebuildInfo 一节]）。 */
#define D3D12_RT_PREBUILD_UPDATE_SOURCE_DUMMY 0x1000ull

/* pfnQueryNodeMap：VOID (D3D12DDI_HDEVICE, UINT NumPhysicalAdapters,
 * _Out_writes_(NumPhysicalAdapters) UINT* pMap) [SDK: um/d3d12umddi.h]。
 * 把每个物理适配器映射到节点号的数组写满：本驱动只有一个节点，物理适配器 0
 * 映射到节点 0，多出的项写 D3D12DDI_NODE_MAP_HIDE_NODE
 * [SDK: um/d3d12umddi.h]。微软示例驱动 CosUmd12DeviceDDI.cpp 的同名函数按
 * pMap[i] = i 填写，同样把数组写满。个数为 0 或数组为空时写一行对象、字段与
 * 取值后不写数组：返回类型是 VOID，原因只能落在日志里。 */
static VOID APIENTRY
d3d12_query_node_map(D3D12DDI_HDEVICE hDevice, UINT NumPhysicalAdapters,
                     UINT *pMap)
{
   const void *dev = hDevice.pDrvPrivate;
   UINT i;

   if (NumPhysicalAdapters == 0 || pMap == NULL) {
      D3D12_LOG_ONCE("invalid",
                     "pfnQueryNodeMap: invalid argument: device %p "
                     "NumPhysicalAdapters=%u pMap=%s, nothing written",
                     dev, (unsigned)NumPhysicalAdapters,
                     pMap ? "non-NULL" : "NULL");
      return;
   }
   pMap[0] = 0;
   for (i = 1; i < NumPhysicalAdapters; i++)
      pMap[i] = D3D12DDI_NODE_MAP_HIDE_NODE;
   D3D12_LOG_ONCE("one node",
                  "pfnQueryNodeMap: device %p NumPhysicalAdapters=%u, one "
                  "node: map[0]=0",
                  dev, (unsigned)NumPhysicalAdapters);
   if (NumPhysicalAdapters > 1) {
      D3D12_LOG_ONCE("count",
                     "pfnQueryNodeMap: NumPhysicalAdapters=%u exceeds the one "
                     "node of this adapter, map entries 1..%u set to "
                     "HIDE_NODE (0x%08x)",
                     (unsigned)NumPhysicalAdapters,
                     (unsigned)NumPhysicalAdapters - 1,
                     (unsigned)D3D12DDI_NODE_MAP_HIDE_NODE);
   }
}

/* pfnCheckDriverMatchingIdentifier：运行时在应用调用
 * ID3D12Device5::CheckDriverMatchingIdentifier 时转来。每种数据类型写一行，写出
 * 类型、驱动匹配标识的 GUID 与 16 字节版本数据（十六进制）与回答；pIdentifier
 * 为空时这两项写 "unknown"。 */
static void
query_guid_text(const GUID *id, char *out, size_t out_size)
{
   snprintf(out, out_size,
            "{%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}",
            (unsigned)id->Data1, (unsigned)id->Data2, (unsigned)id->Data3,
            (unsigned)id->Data4[0], (unsigned)id->Data4[1],
            (unsigned)id->Data4[2], (unsigned)id->Data4[3],
            (unsigned)id->Data4[4], (unsigned)id->Data4[5],
            (unsigned)id->Data4[6], (unsigned)id->Data4[7]);
}

static void
query_bytes_text(const BYTE *bytes, size_t count, char *out, size_t out_size)
{
   size_t used = 0;
   size_t i;

   out[0] = '\0';
   for (i = 0; i < count; i++) {
      int n = snprintf(out + used, out_size - used, "%02x", (unsigned)bytes[i]);

      if (n < 0 || (size_t)n >= out_size - used)
         return;
      used += (size_t)n;
   }
}

/* 回答状态的短名，写进关键行。取值随 D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS
 * 的枚举（0～3）。 */
static const char *
query_matching_status_name(D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS status)
{
   switch (status) {
   case D3D12DDI_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE:
      return "COMPATIBLE_WITH_DEVICE";
   case D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE:
      return "UNSUPPORTED_TYPE";
   case D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED:
      return "UNRECOGNIZED";
   case D3D12DDI_DRIVER_MATCHING_IDENTIFIER_INCOMPATIBLE_VERSION:
      return "INCOMPATIBLE_VERSION";
   default:
      return "unknown";
   }
}

static D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS APIENTRY
d3d12_query_check_driver_matching_identifier(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_SERIALIZED_DATA_TYPE SerializedDataType,
   const D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054 *pIdentifier)
{
   char key[32];
   char guid[48] = "unknown";
   char version[48] = "unknown";
   D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS status;

   if (pIdentifier != NULL) {
      query_guid_text(&pIdentifier->DriverOpaqueGUID, guid, sizeof(guid));
      query_bytes_text(pIdentifier->DriverOpaqueVersioningData,
                       sizeof(pIdentifier->DriverOpaqueVersioningData), version,
                       sizeof(version));
   }
   snprintf(key, sizeof(key), "type %u", (unsigned)SerializedDataType);

   /* 应用特定驱动状态的数据块（类型 1）与光线追踪无关：按本驱动数据块的匹配标识
    * 判（d3d12_app_state.h），先于光线追踪层级的判定。应用经
    * ID3D12Device5::CheckDriverMatchingIdentifier 核对一段数据块能否交回本驱动
    * [参考: ext-src/DirectX-Specs/d3d/Application_Specific_Driver_State_v0_07.md:182-192]。 */
   if (SerializedDataType ==
       D3D12DDI_SERIALIZED_DATA_APPLICATION_SPECIFIC_DRIVER_STATE) {
      status = d3d12_app_state_check_identifier(pIdentifier);
      D3D12_LOG_ONCE(key,
                     "pfnCheckDriverMatchingIdentifier: device %p "
                     "SerializedDataType=%u pIdentifier=%s DriverOpaqueGUID=%s "
                     "DriverOpaqueVersioningData=%s: application specific "
                     "driver state, return "
                     "D3D12DDI_DRIVER_MATCHING_IDENTIFIER_%s (%u)",
                     hDevice.pDrvPrivate, (unsigned)SerializedDataType,
                     pIdentifier ? "non-NULL" : "NULL", guid, version,
                     query_matching_status_name(status), (unsigned)status);
      return status;
   }

   /* 层级低于 1.0 时保持不支持的两项回答：不核对标识、不调后端。加速结构序列化的
    * 匹配标识是层级 1.0 的内容，因此判据是层级不低于 1.0
    * （>= D3D12_CAPS_RT_TIER_1_0），后端报告光追管线时回答的 1.2 同样放行。 */
   if (d3d12_adapter_rt_tier() < D3D12_CAPS_RT_TIER_1_0) {
      D3D12_LOG_ONCE(key,
                     "pfnCheckDriverMatchingIdentifier: device %p "
                     "SerializedDataType=%u pIdentifier=%s DriverOpaqueGUID=%s "
                     "DriverOpaqueVersioningData=%s: raytracing tier is 0 "
                     "(the adapter answers RaytracingTier 0, see the pfnGetCaps "
                     "Type=1006 line for the reason), this driver has no "
                     "serialized data (raytracing is not supported), return "
                     "D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE (1)",
                     hDevice.pDrvPrivate, (unsigned)SerializedDataType,
                     pIdentifier ? "non-NULL" : "NULL", guid, version);
      return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE;
   }

   /* 类型不是序列化的加速结构：不支持的数据类型（与 d3d12_rt_rules.h 的比较
    * 函数同一回答），不取后端的标识。 */
   if (SerializedDataType !=
       D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE) {
      D3D12_LOG_ONCE(key,
                     "pfnCheckDriverMatchingIdentifier: device %p "
                     "SerializedDataType=%u pIdentifier=%s DriverOpaqueGUID=%s "
                     "DriverOpaqueVersioningData=%s: the serialized data type "
                     "is not supported, return D3D12DDI_DRIVER_MATCHING_"
                     "IDENTIFIER_UNSUPPORTED_TYPE (1)",
                     hDevice.pDrvPrivate, (unsigned)SerializedDataType,
                     pIdentifier ? "non-NULL" : "NULL", guid, version);
      return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE;
   }

   /* 本驱动的标识从后端取（PanVK 一侧取内部逻辑设备的驱动 UUID 与兼容 UUID），
    * 与交来的标识逐字节比较（d3d12_rt_rules.h 的四种状态）。后端交不出标识
    * （内部逻辑设备不在或没有启用加速结构）时按"认不出"回答。 */
   {
      struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
      unsigned char driver_identifier[D3D12_RT_DRIVER_IDENTIFIER_SIZE];

      if (dev == NULL || dev->backend == NULL ||
          dev->backend->rt->rt_driver_identifier == NULL ||
          !dev->backend->rt->rt_driver_identifier(dev, driver_identifier)) {
         D3D12_LOG_ONCE(key,
                        "pfnCheckDriverMatchingIdentifier: device %p "
                        "SerializedDataType=%u pIdentifier=%s "
                        "DriverOpaqueGUID=%s DriverOpaqueVersioningData=%s: "
                        "the raytracing driver matching identifier is not "
                        "available, return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_"
                        "UNRECOGNIZED (2)",
                        hDevice.pDrvPrivate, (unsigned)SerializedDataType,
                        pIdentifier ? "non-NULL" : "NULL", guid, version);
         return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED;
      }
      status = d3d12_rt_check_driver_matching_identifier(
         SerializedDataType, pIdentifier, driver_identifier);

      /* OMM 数组的序列化数据也走类型 0：本机 WDK 与 Agility 1.620.2 的
       * D3D12_SERIALIZED_DATA_TYPE 只有 0（加速结构）与 1（应用特定驱动状态），
       * 没有 DXR 写的 OPACITY_MICROMAP_ARRAY 取值，本驱动不自造枚举值。两种格式
       * 的驱动匹配标识只有后 16 字节的兼容 UUID 不同（前 16 字节是同一个
       * driverUUID）：按加速结构比较出 INCOMPATIBLE_VERSION 时，再按 OMM 格式的
       * 兼容 UUID 比一次，对上就是 COMPATIBLE_WITH_DEVICE。两种序列化数据的本体
       * 由头部魔数与 HEADER1 的块数区分（拷贝与反序列化的着色器，bvh/copy.comp
       * 与 bvh/decode.comp；块数 0 是 OMM 数组）。 */
      if (status ==
             D3D12DDI_DRIVER_MATCHING_IDENTIFIER_INCOMPATIBLE_VERSION &&
          dev->backend->rt->rt_omm_driver_identifier != NULL) {
         unsigned char omm_identifier[D3D12_RT_DRIVER_IDENTIFIER_SIZE];

         if (dev->backend->rt->rt_omm_driver_identifier(dev, omm_identifier) &&
             d3d12_rt_check_driver_matching_identifier(
                SerializedDataType, pIdentifier, omm_identifier) ==
                D3D12DDI_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE)
            status = D3D12DDI_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE;
      }
   }
   D3D12_LOG_ONCE(key,
                  "pfnCheckDriverMatchingIdentifier: device %p "
                  "SerializedDataType=%u pIdentifier=%s DriverOpaqueGUID=%s "
                  "DriverOpaqueVersioningData=%s: return "
                  "D3D12DDI_DRIVER_MATCHING_IDENTIFIER_%s (%u)",
                  hDevice.pDrvPrivate, (unsigned)SerializedDataType,
                  pIdentifier ? "non-NULL" : "NULL", guid, version,
                  query_matching_status_name(status), (unsigned)status);
   return status;
}

/* 预建信息的结构类型短名，写进关键行。取值随 D3D12DDI_RAYTRACING_ACCELERATION_
 * STRUCTURE_TYPE 的枚举。 */
static const char *
query_rt_structure_type_name(unsigned type)
{
   switch (type) {
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL:
      return "TOP_LEVEL";
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL:
      return "BOTTOM_LEVEL";
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_OPACITY_MICROMAP_ARRAY_0110:
      return "OPACITY_MICROMAP_ARRAY";
   default:
      return "unknown";
   }
}

/* pfnGetRaytracingAccelerationStructurePrebuildInfo：返回类型是 void、带一个
 * _Out_ 结构 [SDK: um/d3d12umddi.h]。层级低于 1.0（适配器回答 0，即后端不报告
 * 光追管线）时三个字节数写 0 并写原因。层级不低于 1.0（后端报告光追管线时
 * 回答的 1.2）时先按 d3d12_rt_rules.h 核对构建输入：不通过时三个字节数写 0 并写
 * 一行原因（第一个不合格的字段、原值与原因）；通过时把输入换算成中立描述调后端表
 * 取三个大小，三个值按后端交回的原样写回（结果大小另按 256 字节对齐向上取整写进
 * 关键行，D3D12 要求加速结构按 256 字节对齐摆放，应用按预建大小在缓冲里连续摆放时
 * 按这一值排下一座）。运行时在层级为 0 时也把本项交给驱动（开发板实测），因此入口
 * 第一步是读层级，不核对入参、不调后端。 */
static void APIENTRY
d3d12_query_raytracing_prebuild_info(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 *pDesc,
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO_0054 *pInfo)
{
   /* 判据是层级不低于 1.0（>= D3D12_CAPS_RT_TIER_1_0）：加速结构的预建信息属于
    * 层级 1.0 的内容，后端报告光追管线时回答的 1.1 同样放行。 */
   if (d3d12_adapter_rt_tier() < D3D12_CAPS_RT_TIER_1_0) {
      if (pInfo != NULL)
         memset(pInfo, 0, sizeof(*pInfo));
      D3D12_LOG_ONCE("prebuild info",
                     "pfnGetRaytracingAccelerationStructurePrebuildInfo: device "
                     "%p Type=%u Flags=0x%x NumDescs=%u pInfo=%s: raytracing is "
                     "not supported, wrote zero sizes (raytracing tier is 0: "
                     "the adapter answers RaytracingTier 0, see the pfnGetCaps "
                     "Type=1006 line for the reason)",
                     hDevice.pDrvPrivate,
                     pDesc ? (unsigned)pDesc->Type : 0u,
                     pDesc ? (unsigned)pDesc->Flags : 0u,
                     pDesc ? (unsigned)pDesc->NumDescs : 0u,
                     pInfo ? "non-NULL" : "NULL");
      return;
   }

   if (pInfo == NULL) {
      D3D12_LOG_ONCE("prebuild info no out",
                     "pfnGetRaytracingAccelerationStructurePrebuildInfo: device "
                     "%p pInfo is NULL, nothing written",
                     hDevice.pDrvPrivate);
      return;
   }
   memset(pInfo, 0, sizeof(*pInfo));

   if (pDesc == NULL) {
      D3D12_LOG_ONCE("prebuild info null desc",
                     "pfnGetRaytracingAccelerationStructurePrebuildInfo: "
                     "device %p pDesc is NULL, wrote zero sizes",
                     hDevice.pDrvPrivate);
      return;
   }

   /* OMM 数组（结构类型 2）：输入是直方图与两个 GPU 地址，预建按直方图算（与
    * PanVK 的微贴图格式共用纯函数，经后端表取）。标志只收 OMM 构建允许的几位，
    * 直方图、输入缓冲与逐项描述的对齐由 d3d12_rt_omm_build_desc_convert 核对。 */
   if (pDesc->Type ==
       D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_OPACITY_MICROMAP_ARRAY_0110) {
      struct d3d12_rt_rules_error err;
      struct d3d12_rt_omm_build_desc omm;
      struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
      struct d3d12_rt_build_sizes sizes;
      HRESULT hr;

      memset(&err, 0, sizeof(err));
      if (!d3d12_rt_omm_build_flags_ok((unsigned)pDesc->Flags, &err) ||
          !d3d12_rt_omm_build_desc_convert(pDesc, &omm, &err)) {
         D3D12_LOG_ONCE(err.field != NULL ? err.field : "omm prebuild check",
                        "pfnGetRaytracingAccelerationStructurePrebuildInfo: "
                        "device %p %s=%llu: %s, wrote zero sizes",
                        hDevice.pDrvPrivate, err.field, err.value, err.reason);
         return;
      }
      if (dev == NULL || dev->backend == NULL ||
          dev->backend->rt->rt_omm_build_sizes == NULL) {
         D3D12_LOG_ONCE("prebuild info no omm backend",
                        "pfnGetRaytracingAccelerationStructurePrebuildInfo: "
                        "device %p Type=2 (OPACITY_MICROMAP_ARRAY) Flags=0x%x "
                        "NumDescs=%u: the opacity micromap backend is not "
                        "available, wrote zero sizes",
                        hDevice.pDrvPrivate, (unsigned)pDesc->Flags,
                        (unsigned)pDesc->NumDescs);
         return;
      }
      hr = dev->backend->rt->rt_omm_build_sizes(dev, &omm, &sizes);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("prebuild info omm backend failed",
                        "pfnGetRaytracingAccelerationStructurePrebuildInfo: "
                        "device %p Type=2 (OPACITY_MICROMAP_ARRAY) Flags=0x%x "
                        "NumDescs=%u: the backend rt_omm_build_sizes returned "
                        "HRESULT 0x%08lx, wrote zero sizes",
                        hDevice.pDrvPrivate, (unsigned)pDesc->Flags,
                        (unsigned)pDesc->NumDescs, (unsigned long)hr);
         return;
      }

      pInfo->ResultDataMaxSizeInBytes = sizes.result_size;
      pInfo->ScratchDataSizeInBytes = sizes.build_scratch_size;
      pInfo->UpdateScratchDataSizeInBytes = sizes.update_scratch_size;
      D3D12_LOG_ONCE("prebuild info omm",
                     "pfnGetRaytracingAccelerationStructurePrebuildInfo: "
                     "device %p Type=2 (OPACITY_MICROMAP_ARRAY) Flags=0x%x "
                     "NumDescs=%u pInfo=non-NULL: sizes result=%llu "
                     "(rounded up to %llu for the 128-byte alignment) "
                     "build_scratch=%llu update_scratch=%llu triangles=%u",
                     hDevice.pDrvPrivate, (unsigned)pDesc->Flags,
                     (unsigned)pDesc->NumDescs,
                     (unsigned long long)sizes.result_size,
                     (unsigned long long)((sizes.result_size +
                                           D3D12_RT_OMM_ALIGNMENT - 1) /
                                          D3D12_RT_OMM_ALIGNMENT *
                                          D3D12_RT_OMM_ALIGNMENT),
                     (unsigned long long)sizes.build_scratch_size,
                     (unsigned long long)sizes.update_scratch_size,
                     (unsigned)omm.triangle_count);
      return;
   }

   /* 构建输入的核对（d3d12_rt_rules.h，地址对齐归构建入口）：拒绝时输出仍是
    * 三个 0（已清零），原因行写出第一个不合格的字段、原值与原因。预建信息的
    * 入参只有 Inputs 一段：按构建入参的形状补上目标与草稿的 0；源地址在带
    * PERFORM_UPDATE 时按规范用非 0 的占位值（预建调用没有源地址，规范允许
    * 占位 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md 的
    * GetRaytracingAccelerationStructurePrebuildInfo 一节]，核对与换算和构建
    * 共用同一次序）。 */
   {
      D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 args;
      struct d3d12_rt_rules_error err;
      struct d3d12_rt_build_desc desc;
      struct d3d12_rt_geometry *geometries = NULL;
      struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
      struct d3d12_rt_build_sizes sizes;
      HRESULT hr;

      memset(&err, 0, sizeof(err));
      memset(&args, 0, sizeof(args));
      args.Inputs = *pDesc;
      if ((pDesc->Flags &
           D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE) !=
          0u)
         args.SourceAccelerationStructureData =
            D3D12_RT_PREBUILD_UPDATE_SOURCE_DUMMY;
      if (!d3d12_rt_build_info_check(&args, &err)) {
         D3D12_LOG_ONCE(err.field != NULL ? err.field : "prebuild check",
                        "pfnGetRaytracingAccelerationStructurePrebuildInfo: "
                        "device %p %s=%llu: %s, wrote zero sizes",
                        hDevice.pDrvPrivate, err.field, err.value, err.reason);
         return;
      }

      /* 底层结构的几何逐份换算（个数已核对在上限之内），换算失败按主机内存
       * 不足拒绝。第一遍换出几何个数，分配数组之后第二遍逐份填。 */
      d3d12_rt_build_desc_convert(&args, &desc, NULL, NULL);
      if (desc.geometry_count > 0) {
         geometries = malloc(sizeof(*geometries) * desc.geometry_count);
         if (geometries == NULL) {
            D3D12_LOG_ONCE("prebuild info oom",
                           "pfnGetRaytracingAccelerationStructurePrebuildInfo: "
                           "device %p: %u geometry descs cannot be converted "
                           "(out of host memory), wrote zero sizes",
                           hDevice.pDrvPrivate, (unsigned)desc.geometry_count);
            return;
         }
         d3d12_rt_build_desc_convert(&args, &desc, geometries, NULL);
      }

      if (dev == NULL || dev->backend == NULL ||
          dev->backend->rt->rt_build_sizes == NULL) {
         free(geometries);
         D3D12_LOG_ONCE("prebuild info no backend",
                        "pfnGetRaytracingAccelerationStructurePrebuildInfo: "
                        "device %p Type=%u (%s) Flags=0x%x NumDescs=%u: the "
                        "raytracing backend is not available, wrote zero sizes",
                        hDevice.pDrvPrivate, (unsigned)pDesc->Type,
                        query_rt_structure_type_name((unsigned)pDesc->Type),
                        (unsigned)pDesc->Flags, (unsigned)pDesc->NumDescs);
         return;
      }
      hr = dev->backend->rt->rt_build_sizes(dev, &desc, &sizes);
      free(geometries);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("prebuild info backend failed",
                        "pfnGetRaytracingAccelerationStructurePrebuildInfo: "
                        "device %p Type=%u (%s) Flags=0x%x NumDescs=%u: the "
                        "backend rt_build_sizes returned HRESULT 0x%08lx, "
                        "wrote zero sizes",
                        hDevice.pDrvPrivate, (unsigned)pDesc->Type,
                        query_rt_structure_type_name((unsigned)pDesc->Type),
                        (unsigned)pDesc->Flags, (unsigned)pDesc->NumDescs,
                        (unsigned long)hr);
         return;
      }

      pInfo->ResultDataMaxSizeInBytes = sizes.result_size;
      pInfo->ScratchDataSizeInBytes = sizes.build_scratch_size;
      pInfo->UpdateScratchDataSizeInBytes = sizes.update_scratch_size;
      D3D12_LOG_ONCE(
         "prebuild info rt11",
         "pfnGetRaytracingAccelerationStructurePrebuildInfo: device %p "
         "Type=%u (%s) Flags=0x%x NumDescs=%u pInfo=non-NULL: sizes result=%llu "
         "(rounded up to %llu for the 256-byte alignment) build_scratch=%llu "
         "update_scratch=%llu",
         hDevice.pDrvPrivate, (unsigned)pDesc->Type,
         query_rt_structure_type_name((unsigned)pDesc->Type),
         (unsigned)pDesc->Flags, (unsigned)pDesc->NumDescs,
         (unsigned long long)sizes.result_size,
         (unsigned long long)((sizes.result_size +
                               D3D12_RT_ACCELERATION_STRUCTURE_ALIGNMENT - 1) /
                              D3D12_RT_ACCELERATION_STRUCTURE_ALIGNMENT *
                              D3D12_RT_ACCELERATION_STRUCTURE_ALIGNMENT),
         (unsigned long long)sizes.build_scratch_size,
         (unsigned long long)sizes.update_scratch_size);
   }
}

/* pfnGetWorkGraphMemoryRequirements：本驱动不支持工作图（能力回答报
 * WorkGraphsTier=0），最小、最大字节数与粒度写 0。 */
static void APIENTRY
d3d12_query_work_graph_memory_requirements(
   D3D12DDI_HSTATEOBJECT_0054 hStateObject, LPCWSTR pProgramName,
   D3D12DDI_WORK_GRAPH_MEMORY_REQUIREMENTS_0108 *pRequirements)
{
   if (pRequirements != NULL)
      memset(pRequirements, 0, sizeof(*pRequirements));
   D3D12_LOG_ONCE("work graph",
                  "pfnGetWorkGraphMemoryRequirements: state object %p "
                  "pProgramName=%s pRequirements=%s: work graphs are not "
                  "supported, wrote zero requirements",
                  hStateObject.pDrvPrivate, pProgramName ? "non-NULL" : "NULL",
                  pRequirements ? "non-NULL" : "NULL");
}

void
d3d12_ddi_area_queries(const struct d3d12_ddi_tables *tables)
{
   if (tables->device_core != NULL) {
      tables->device_core->pfnCalcPrivateQueryHeapSize =
         d3d12_query_heap_calc_private_size;
      tables->device_core->pfnCreateQueryHeap = d3d12_query_heap_create;
      tables->device_core->pfnDestroyQueryHeap = d3d12_query_heap_destroy;
      tables->device_core->pfnQueryNodeMap = d3d12_query_node_map;
      tables->device_core->pfnCheckDriverMatchingIdentifier =
         d3d12_query_check_driver_matching_identifier;
      tables->device_core->pfnGetRaytracingAccelerationStructurePrebuildInfo =
         d3d12_query_raytracing_prebuild_info;
      tables->device_core->pfnGetWorkGraphMemoryRequirements =
         d3d12_query_work_graph_memory_requirements;
   }
   if (tables->command_list != NULL) {
      tables->command_list->pfnBeginQuery = d3d12_cmd_list_begin_query;
      tables->command_list->pfnEndQuery = d3d12_cmd_list_end_query;
      tables->command_list->pfnResolveQueryData =
         d3d12_cmd_list_resolve_query_data;
   }
}
