/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-INTG-TOOL
 */

/*
 * 应用特定驱动状态的数据块（模块文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/）。
 *
 * 抓帧工具在抓帧时经 0113 档核心表的三项取走驱动"应用检测"的状态，回放时在建设备
 * 之前交回，驱动在建设备时取回并回答采用还是忽略
 * [参考: ext-src/DirectX-Specs/d3d/Application_Specific_Driver_State_v0_07.md:121-180]。
 * 数据块的格式由规范定为"驱动匹配标识头 + 驱动自定的不透明部分"，两部分都由驱动生成
 * 。
 *
 * 本驱动不按应用改变行为，没有要保存的工作区：数据块是 48 字节的固定内容，
 *   - 0～15：驱动匹配标识的 GUID，按名字
 *     "urn:rk3588gpu:d3d12:application-specific-driver-state" 派生的第 5 版 UUID
 *     （名字空间 NAMESPACE_URL）{41b41991-ee7b-57e1-8277-a3836beba7be}，不随驱动版本变；
 *   - 16～31：驱动匹配标识的版本数据：u32 格式版本 1，其余 12 字节为 0；
 *   - 32～47：不透明部分：u32 'RKAS'、u32 格式版本 1、u64 工作区位图 0。
 * 驱动版本变化而格式不变时数据块仍兼容：工作区位图的含义由格式版本决定。格式改动时
 * 格式版本加 1，旧数据块按"版本不兼容"回答。
 *
 * 本头只放纯函数（不写日志、不调运行时），单测直接调用。
 */

#ifndef D3D12_APP_STATE_H
#define D3D12_APP_STATE_H

#include <string.h>

#include "d3d12_adapter.h"

/* 数据块的总大小与各段的偏移。 */
#define D3D12_APP_STATE_BLOB_SIZE 48u
#define D3D12_APP_STATE_IDENTIFIER_SIZE 32u
#define D3D12_APP_STATE_FORMAT_VERSION 1u
/* 不透明部分的标记 'RKAS'，按小端存放的四个字节是 52 4b 41 53。 */
#define D3D12_APP_STATE_MAGIC 0x53414b52u

/* QueryAdapterInfoCb2 取不到数据块时运行时回的两个值：旧运行时不认这一类型回
 * E_INVALIDARG，新运行时没有数据块返回 D3DDDIERR_NOTAVAILABLE（按规范的规则）。
 * 数据块大于缓冲时返回 E_NOT_SUFFICIENT_BUFFER。 */
#ifndef E_NOT_SUFFICIENT_BUFFER
#define E_NOT_SUFFICIENT_BUFFER HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)
#endif

/* 数据块的 48 字节。GUID 一段是内存里的字节次序（Data1～Data3 小端）。 */
static const unsigned char d3d12_app_state_blob[D3D12_APP_STATE_BLOB_SIZE] = {
   /* GUID {41b41991-ee7b-57e1-8277-a3836beba7be} */
   0x91, 0x19, 0xb4, 0x41, 0x7b, 0xee, 0xe1, 0x57,
   0x82, 0x77, 0xa3, 0x83, 0x6b, 0xeb, 0xa7, 0xbe,
   /* 版本数据：格式版本 1 */
   0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 不透明部分：'RKAS'、格式版本 1、工作区位图 0 */
   0x52, 0x4b, 0x41, 0x53, 0x01, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

_Static_assert(sizeof(D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054) ==
                  D3D12_APP_STATE_IDENTIFIER_SIZE,
               "the driver matching identifier is a 16-byte GUID and 16 bytes "
               "of versioning data");

/* 按驱动匹配标识判一段数据块与本驱动是否兼容，给出三种状态：
 *   1. 标识为空或 GUID 的 16 字节不同：UNRECOGNIZED（不是本驱动生成的）；
 *   2. GUID 相同、版本数据的 16 字节不同：INCOMPATIBLE_VERSION；
 *   3. 都相同：COMPATIBLE_WITH_DEVICE。
 * 数据类型由调用方先判（只对 D3D12DDI_SERIALIZED_DATA_APPLICATION_SPECIFIC_DRIVER_STATE
 * 调用）。 */
static inline D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS
d3d12_app_state_check_identifier(
   const D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054 *identifier)
{
   if (identifier == NULL)
      return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED;
   if (memcmp(&identifier->DriverOpaqueGUID, d3d12_app_state_blob,
              sizeof(GUID)) != 0)
      return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED;
   if (memcmp(identifier->DriverOpaqueVersioningData,
              d3d12_app_state_blob + sizeof(GUID), 16) != 0)
      return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_INCOMPATIBLE_VERSION;
   return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE;
}

/* 建设备时取数据块的结果换成状态：
 *   - 回调返回 S_OK：数据块与本驱动的 48 字节逐字节相同时 USED（2），否则 IGNORED（3）；
 *     匹配标识兼容而不透明部分不同（例如工作区位图非 0）同样 IGNORED：本驱动没有可以
 *     打开的工作区；
 *   - 返回 E_NOT_SUFFICIENT_BUFFER：数据块比本驱动的大，不是本驱动生成的，IGNORED；
 *   - 返回 D3DDDIERR_NOTAVAILABLE（没有交来数据块）、E_INVALIDARG（运行时不认这一查询
 *     类型）或其余失败值：NOT_SPECIFIED（4）。
 * UNKNOWN（1）是运行时一侧"不知道状态"的取值，驱动从不回答它。 */
static inline D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_STATUS
d3d12_app_state_status_from_query(HRESULT hr, const void *blob, UINT size)
{
   if (hr == E_NOT_SUFFICIENT_BUFFER)
      return D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_IGNORED;
   if (FAILED(hr))
      return D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_NOT_SPECIFIED;
   if (blob != NULL && size == D3D12_APP_STATE_BLOB_SIZE &&
       memcmp(blob, d3d12_app_state_blob, D3D12_APP_STATE_BLOB_SIZE) == 0)
      return D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_USED;
   return D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_IGNORED;
}

/* 状态的短名，写进日志行。 */
static inline const char *
d3d12_app_state_status_name(D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_STATUS s)
{
   switch (s) {
   case D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_UNKNOWN:
      return "UNKNOWN";
   case D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_USED:
      return "USED";
   case D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_IGNORED:
      return "IGNORED";
   case D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_NOT_SPECIFIED:
      return "NOT_SPECIFIED";
   default:
      return "unknown";
   }
}

#endif /* D3D12_APP_STATE_H */
