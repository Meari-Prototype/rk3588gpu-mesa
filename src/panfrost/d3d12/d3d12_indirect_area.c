/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-LOAD-DDI
 */

/*
 * 间接区的按区填表（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/ 与
 * rk3588gpu-win/docs/d3d12/commands/dispatch-indirect/）。
 *
 * 本文件实现 indirect 一区的表项：设备核心表的命令签名三项
 * （pfnCalcPrivateCommandSignatureSize、pfnCreateCommandSignature 与
 * pfnDestroyCommandSignature，下标 71～73），以及命令列表表的间接执行一项
 * （pfnExecuteIndirect，下标 16）。签名对象、建拆与建立参数的校验在
 * d3d12_cmd_signature.c，执行一侧的逐条展开在 d3d12_cmd_indirect.c，纯函数在
 * d3d12_indirect_rules.h。本驱动收恰好一个绘制、带索引绘制、派发、光线追踪派发
 * 或网格派发参数的签名；根常量、三种根视图、顶点与索引缓冲与递增常量作为列表
 * 状态参数收下，动作参数与状态参数不合法时写原因拒绝。
 *
 * 0109 设备核心表的下标 71～73 与 0108 命令列表表的下标 16
 * （d3d12_ddi_members.h）由本区写入；本区不覆盖的项保持 d3d12_ddi_stubs_* 填的
 * 桩。一张表非空时才写它：两个分支各判各的。
 *
 * 元命令的三个查询（设备核心表下标 99、100、104）也由本区装：本驱动不提供
 * 任何元命令，但三项都有确定的答复，不交给桩的通用返回值（E_NOTIMPL、不写输出）：
 * - pfnEnumerateMetaCommands 是"先取个数再取数组"的查询，*pNumMetaCommands 是
 *   _Inout_ [SDK: um/d3d12umddi.h]：写 0 并返回 S_OK。微软示例驱动
 *   CosUmd12DeviceDDI.cpp 的同名函数同样写个数、返回 S_OK；DirectML 按元命令是否
 *   存在选路径。
 * - pfnEnumerateMetaCommandParameters：没有任何元命令与 CommandId 对应。微软
 *   示例驱动对不认识的 CommandId 返回 E_INVALIDARG，这里相同，另把个数写 0。
 * - pfnGetMetaCommandRequiredParameterInfo：返回类型是 VOID、输出是 _Out_ 结构
 *   [SDK: um/d3d12umddi.h]，输出写 0。本驱动无法创建元命令（建元命令仍是桩），
 *   运行时不应调用它。
 * 元命令的建立、初始化与执行（下标 101～103 与命令列表表的 58、59）仍是桩。
 */

#include "d3d12_ddi_areas.h"

#include <string.h>

#include "d3d12_cmd_signature.h"
#include "d3d12_log.h"

static HRESULT APIENTRY
d3d12_indirect_enumerate_meta_commands(D3D12DDI_HDEVICE hDevice,
                                       UINT *pNumMetaCommands,
                                       D3D12DDIARG_META_COMMAND_DESC *pDescs)
{
   if (pNumMetaCommands == NULL) {
      D3D12_LOG_ONCE("null count",
                     "pfnEnumerateMetaCommands: invalid argument: device %p "
                     "pNumMetaCommands is NULL, return E_INVALIDARG "
                     "(0x80070057)",
                     hDevice.pDrvPrivate);
      return E_INVALIDARG;
   }
   D3D12_LOG_ONCE("none",
                  "pfnEnumerateMetaCommands: device %p *pNumMetaCommands in=%u "
                  "pDescs=%s: no meta command supported, *pNumMetaCommands=0, "
                  "return S_OK",
                  hDevice.pDrvPrivate, (unsigned)*pNumMetaCommands,
                  pDescs ? "non-NULL" : "NULL");
   *pNumMetaCommands = 0;
   return S_OK;
}

static HRESULT APIENTRY
d3d12_indirect_enumerate_meta_command_parameters(
   D3D12DDI_HDEVICE hDevice, GUID CommandId,
   D3D12DDI_META_COMMAND_PARAMETER_STAGE Stage, UINT *pParameterCount,
   D3D12DDIARG_META_COMMAND_PARAMETER_DESC *pParameterDescs)
{
   (void)pParameterDescs;
   if (pParameterCount != NULL)
      *pParameterCount = 0;
   D3D12_LOG_ONCE("unknown command",
                  "pfnEnumerateMetaCommandParameters: device %p CommandId="
                  "{%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x} "
                  "Stage=%u: no meta command supported, return E_INVALIDARG "
                  "(0x80070057)",
                  hDevice.pDrvPrivate, (unsigned long)CommandId.Data1,
                  (unsigned)CommandId.Data2, (unsigned)CommandId.Data3,
                  CommandId.Data4[0], CommandId.Data4[1], CommandId.Data4[2],
                  CommandId.Data4[3], CommandId.Data4[4], CommandId.Data4[5],
                  CommandId.Data4[6], CommandId.Data4[7], (unsigned)Stage);
   return E_INVALIDARG;
}

static VOID APIENTRY
d3d12_indirect_meta_command_required_parameter_info(
   D3D12DDI_HMETACOMMAND_0052 hMetaCommand,
   D3D12DDI_META_COMMAND_PARAMETER_STAGE Stage, UINT ParameterIndex,
   D3D12DDIARG_META_COMMAND_REQUIRED_PARAMETER_INFO *pInfo)
{
   if (pInfo != NULL)
      memset(pInfo, 0, sizeof(*pInfo));
   D3D12_LOG_ONCE("no meta command",
                  "pfnGetMetaCommandRequiredParameterInfo: meta command %p "
                  "Stage=%u ParameterIndex=%u pInfo=%s: no meta command "
                  "supported, wrote ResourceSize=0",
                  hMetaCommand.pDrvPrivate, (unsigned)Stage,
                  (unsigned)ParameterIndex, pInfo ? "non-NULL" : "NULL");
}

void
d3d12_ddi_area_indirect(const struct d3d12_ddi_tables *tables)
{
   if (tables->device_core != NULL) {
      tables->device_core->pfnCalcPrivateCommandSignatureSize =
         d3d12_cmd_signature_calc_private_size;
      tables->device_core->pfnCreateCommandSignature =
         d3d12_cmd_signature_create;
      tables->device_core->pfnDestroyCommandSignature =
         d3d12_cmd_signature_destroy;
      tables->device_core->pfnEnumerateMetaCommands =
         d3d12_indirect_enumerate_meta_commands;
      tables->device_core->pfnEnumerateMetaCommandParameters =
         d3d12_indirect_enumerate_meta_command_parameters;
      tables->device_core->pfnGetMetaCommandRequiredParameterInfo =
         d3d12_indirect_meta_command_required_parameter_info;
   }

   if (tables->command_list != NULL)
      tables->command_list->pfnExecuteIndirect =
         d3d12_cmd_list_execute_indirect;
}
