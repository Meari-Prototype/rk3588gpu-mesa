/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-DINDR
 */

/*
 * 命令签名对象的实现（模块文档 rk3588gpu-win/docs/d3d12/commands/dispatch-indirect/）。
 *
 * 一个命令签名收起草的签名：恰好一个绘制、带索引绘制、派发或网格派发参数排在
 * 最后，其余参数改列表状态（根常量、三种根视图、顶点缓冲、索引缓冲、递增常量）。
 * 步长不小于一条命令的字节数且是 4 的倍数。对象就地构造在运行时给的私有内存里：
 * 头部记魔数、步长、根签名句柄、种类、动作参数的类型与偏移、一条命令的字节数与
 * 参数个数，紧跟其后是整张参数表。私有内存按参数个数算（头部加每项
 * sizeof(struct d3d12_indirect_arg_entry)），上限 D3D12_INDIRECT_MAX_ARGS 项。
 * 执行一侧（命令列表表下标 16，d3d12_cmd_indirect.c）按种类与动作参数分派，按下标
 * 与步长从参数缓冲取每条命令，销毁时按魔数判断对象是否建出。
 *
 * 建签名时按签名的根签名核对改根参数的项：参数个数与每个参数的类型、32 位值的
 * 个数从根签名对象抄进一份只读视图（d3d12_indirect_root_view），纯函数按视图核对
 * 下标、类型与范围，签名对象本身只存根签名句柄。只有动作参数或只改顶点与索引缓冲
 * 的签名不读根签名。网格派发按图形签名建（种类记图形、参数 12 字节、与派发互斥），
 * 光线追踪派发单列一类（种类记光线追踪、一条命令 104 字节、与其余动作参数互斥、
 * 与计算签名同一个根签名）。参数个数为 0 或超过上限、动作参数不是恰好一个或不在
 * 最后、索引缓冲配非带索引绘制、派发或网格派发签名带顶点或索引缓冲、步长不足或
 * 不是 4 的倍数、NodeMask 不是 0 与 1 时返回 E_INVALIDARG。参数表覆盖全部 12 种参数类型，收下状态参数之后对象与
 * 私有内存大小不变。
 *
 * 签名对象只是 CPU 一侧的数据：没有后端对象、没有后端调用，也没有失败收尾。它
 * 不记五类未释放计数（销毁设备的未释放行格式不变）：建出与拆掉是否配对由单测
 * 核对建成行与销毁行。
 *
 * 日志：建成行与销毁行第一次写关键行、之后只在详细开关下写（应用会建大量签名）；
 * 每个拒绝写出对象、字段与取值，同一原因只在第一次写出、之后计数
 * （tasks/process.md 第 4 节）。
 */

#include "d3d12_cmd_signature.h"

#include <string.h>

#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_root_signature.h"

/* 签名对象的魔数，取 "CSIG" 的 ASCII 值。建出时置上，拆掉时清掉；销毁与查询
 * 据此判断对象是否建出。 */
#define D3D12_CMD_SIGNATURE_MAGIC 0x47495343u

/* 签名对象的头部：字段对模块外不透明。参数表紧跟在头部之后（柔性数组成员），
 * 项数在 arg_count 里。执行一侧经只读查询取种类、动作参数与步长，按不透明指针
 * 传，不解引用本结构。 */
struct d3d12_cmd_signature {
   uint32_t magic;
   struct d3d12_device *dev;
   /* 建立时收下的 ByteStride：参数缓冲里相邻两条命令的字节距离。 */
   uint32_t byte_stride;
   void *root_signature; /* 建立时收下的 hRootSignature.pDrvPrivate，可以为空 */
   enum d3d12_cmd_signature_kind kind;
   /* 动作参数的类型与它在一条命令里的偏移。 */
   uint32_t action_type;
   uint32_t action_offset;
   /* 一条命令的参数字节数（最后一项的偏移加它的大小）。 */
   uint32_t command_bytes;
   uint32_t arg_count;
   struct d3d12_indirect_arg_entry args[];
};

/* 参数表项数按上限截断：私有内存不再随超出上限的个数增长。 */
static uint32_t
d3d12_cmd_signature_clamped_arg_count(uint32_t arg_count)
{
   return arg_count > D3D12_INDIRECT_MAX_ARGS ? D3D12_INDIRECT_MAX_ARGS
                                             : arg_count;
}

SIZE_T
d3d12_cmd_signature_private_size(uint32_t arg_count)
{
   return sizeof(struct d3d12_cmd_signature) +
          (SIZE_T)d3d12_cmd_signature_clamped_arg_count(arg_count) *
             sizeof(struct d3d12_indirect_arg_entry);
}

SIZE_T APIENTRY
d3d12_cmd_signature_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *pArgs)
{
   (void)hDevice;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null command signature desc",
                     "pfnCalcPrivateCommandSignatureSize: invalid argument: "
                     "pArgs is NULL, return 0");
      return 0;
   }
   return d3d12_cmd_signature_private_size(pArgs->NumArgumentDescs);
}

/* 种类写成日志里的英文短语。 */
static const char *
d3d12_cmd_signature_kind_name(enum d3d12_cmd_signature_kind kind)
{
   switch (kind) {
   case D3D12_CMD_SIGNATURE_KIND_GRAPHICS:
      return "graphics";
   case D3D12_CMD_SIGNATURE_KIND_RAYTRACING:
      return "raytracing";
   default:
      return "compute";
   }
}

/* 签名是否改根参数（根常量、三种根视图、递增常量）。只有这样的签名才读建立时
 * 给的根签名：只改顶点与索引缓冲绑定的签名允许带任意句柄，建签名不碰它。 */
static bool
d3d12_cmd_signature_changes_root_argument(
   const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *args)
{
   unsigned i;

   if (args->pArgumentDescs == NULL)
      return false;
   for (i = 0; i < args->NumArgumentDescs; i++) {
      if (d3d12_indirect_arg_changes_root_argument(
             (unsigned)args->pArgumentDescs[i].Type))
         return true;
   }
   return false;
}

/* 把根签名对象的布局抄进只读视图。参数个数取根签名的摘要，超过视图的上限时
 * 按上限截断；任何一个参数取不到时视图按 0 个参数（校验因此把所有根参数下标
 * 判为越过根签名）。有效期只在这次建签名之内。 */
static void
d3d12_cmd_signature_root_view(const void *handle,
                              struct d3d12_indirect_root_view *view)
{
   const struct d3d12_root_signature *rs =
      (const struct d3d12_root_signature *)handle;
   struct d3d12_root_signature_layout layout;
   uint32_t param_count;
   uint32_t i;

   memset(view, 0, sizeof(*view));
   d3d12_root_signature_get_layout(rs, &layout);
   param_count = layout.num_parameters;
   if (param_count > D3D12_INDIRECT_MAX_ROOT_PARAMS)
      param_count = D3D12_INDIRECT_MAX_ROOT_PARAMS;

   for (i = 0; i < param_count; i++) {
      const struct d3d12_rsig_parameter *param =
         d3d12_root_signature_parameter(rs, i);

      if (param == NULL) {
         param_count = 0;
         break;
      }
      view->type[i] = (uint32_t)param->type;
      view->num_32bit_values[i] = param->u.constants.num_32bit_values;
   }
   view->param_count = param_count;
}

HRESULT APIENTRY
d3d12_cmd_signature_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *pArgs,
   D3D12DDI_HCOMMANDSIGNATURE hSignature)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_cmd_signature *sig;
   const struct d3d12_indirect_arg_entry *action;
   struct d3d12_cmd_rules_error err;
   struct d3d12_indirect_root_view root_view;
   const struct d3d12_indirect_root_view *root = NULL;
   uint32_t command_bytes = 0;
   uint32_t state_args = 0;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateCommandSignature: invalid argument: hDevice "
                     "is NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hSignature.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null command signature private memory",
                     "pfnCreateCommandSignature: invalid argument: "
                     "hSignature.pDrvPrivate is NULL, return E_INVALIDARG "
                     "(0x80070057)");
      return E_INVALIDARG;
   }
   sig = (struct d3d12_cmd_signature *)hSignature.pDrvPrivate;
   /* 先清头部：失败路径上运行时可能仍会调 pfnDestroyCommandSignature，零值让
    * 它什么也不做。参数表在校验通过后整份写入，不依赖清零。 */
   memset(sig, 0, sizeof(*sig));

   /* 改根参数的签名按根签名的布局核对，先把布局抄成只读视图；没有根签名时视图
    * 为空，校验按"改根参数而没有根签名"拒绝。 */
   if (pArgs != NULL && pArgs->hRootSignature.pDrvPrivate != NULL &&
       d3d12_cmd_signature_changes_root_argument(pArgs)) {
      d3d12_cmd_signature_root_view(pArgs->hRootSignature.pDrvPrivate,
                                    &root_view);
      root = &root_view;
   }

   if (!d3d12_indirect_signature_desc_valid(pArgs, root, &err)) {
      /* 以原因短语作键：同一字段可能有多种原因，各写第一次；同一原因才只写
       * 第一次、之后计数。 */
      D3D12_LOG_ONCE(err.reason,
                     "pfnCreateCommandSignature: command signature desc "
                     "rejected: %s=%llu (%s), return HRESULT 0x%08lx",
                     err.field, err.value, err.reason,
                     (unsigned long)err.hr);
      return err.hr;
   }

   d3d12_indirect_layout(pArgs, sig->args, &command_bytes);

   /* 动作参数是参数表的最后一项（校验保证），它前面每一项都改列表状态。 */
   action = &sig->args[pArgs->NumArgumentDescs - 1];
   state_args = pArgs->NumArgumentDescs - 1;

   sig->magic = D3D12_CMD_SIGNATURE_MAGIC;
   sig->dev = dev;
   sig->byte_stride = pArgs->ByteStride;
   sig->root_signature = pArgs->hRootSignature.pDrvPrivate;
   /* 光线追踪派发单列一类：执行一侧按它走光追管线的间接派发入口，别的派发走计算的
    * 间接派发入口。 */
   if (action->type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS)
      sig->kind = D3D12_CMD_SIGNATURE_KIND_RAYTRACING;
   else
      sig->kind = d3d12_indirect_arg_is_dispatch(action->type)
                     ? D3D12_CMD_SIGNATURE_KIND_COMPUTE
                     : D3D12_CMD_SIGNATURE_KIND_GRAPHICS;
   sig->action_type = action->type;
   sig->action_offset = action->offset;
   sig->command_bytes = command_bytes;
   sig->arg_count = pArgs->NumArgumentDescs;

   d3d12_log_first(
      "pfnCreateCommandSignature", "created",
      "pfnCreateCommandSignature: command signature %p created: byte stride "
      "%lu, command bytes %lu, kind %s, root signature %p, state arguments "
      "%lu", (void *)sig, (unsigned long)sig->byte_stride,
      (unsigned long)sig->command_bytes,
      d3d12_cmd_signature_kind_name(sig->kind), sig->root_signature,
      (unsigned long)state_args);
   return S_OK;
}

void APIENTRY
d3d12_cmd_signature_destroy(D3D12DDI_HDEVICE hDevice,
                            D3D12DDI_HCOMMANDSIGNATURE hSignature)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_cmd_signature *sig;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnDestroyCommandSignature: invalid argument: hDevice "
                     "is NULL, the command signature is not destroyed");
      return;
   }
   if (hSignature.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null command signature private memory",
                     "pfnDestroyCommandSignature: invalid argument: "
                     "hSignature.pDrvPrivate is NULL, the command signature "
                     "is not destroyed");
      return;
   }
   sig = (struct d3d12_cmd_signature *)hSignature.pDrvPrivate;
   if (sig->magic != D3D12_CMD_SIGNATURE_MAGIC) {
      D3D12_LOG_ONCE("command signature not created",
                     "pfnDestroyCommandSignature: command signature %p was "
                     "not created (magic 0x%08x), the command signature is "
                     "not destroyed", (void *)sig, sig->magic);
      return;
   }

   d3d12_log_first(
      "pfnDestroyCommandSignature", "destroyed",
      "pfnDestroyCommandSignature: command signature %p destroyed: byte "
      "stride %lu", (void *)sig, (unsigned long)sig->byte_stride);

   sig->magic = 0;
   sig->byte_stride = 0;
   sig->root_signature = NULL;
}

/* ---- 查询（只读，供单测与执行一方使用） ------------------------------------- */

bool
d3d12_cmd_signature_is_created(const struct d3d12_cmd_signature *sig)
{
   return sig != NULL && sig->magic == D3D12_CMD_SIGNATURE_MAGIC;
}

uint32_t
d3d12_cmd_signature_byte_stride(const struct d3d12_cmd_signature *sig)
{
   if (!d3d12_cmd_signature_is_created(sig))
      return 0;
   return sig->byte_stride;
}

uint32_t
d3d12_cmd_signature_command_bytes(const struct d3d12_cmd_signature *sig)
{
   if (!d3d12_cmd_signature_is_created(sig))
      return 0;
   return sig->command_bytes;
}

enum d3d12_cmd_signature_kind
d3d12_cmd_signature_kind(const struct d3d12_cmd_signature *sig)
{
   if (!d3d12_cmd_signature_is_created(sig))
      return D3D12_CMD_SIGNATURE_KIND_NONE;
   return sig->kind;
}

uint32_t
d3d12_cmd_signature_action_type(const struct d3d12_cmd_signature *sig)
{
   if (!d3d12_cmd_signature_is_created(sig))
      return 0;
   return sig->action_type;
}

uint32_t
d3d12_cmd_signature_action_offset(const struct d3d12_cmd_signature *sig)
{
   if (!d3d12_cmd_signature_is_created(sig))
      return 0;
   return sig->action_offset;
}

uint32_t
d3d12_cmd_signature_arg_count(const struct d3d12_cmd_signature *sig)
{
   if (!d3d12_cmd_signature_is_created(sig))
      return 0;
   return sig->arg_count;
}

bool
d3d12_cmd_signature_arg(const struct d3d12_cmd_signature *sig, unsigned index,
                        struct d3d12_indirect_arg_entry *out)
{
   if (!d3d12_cmd_signature_is_created(sig) || out == NULL)
      return false;
   if (index >= sig->arg_count)
      return false;
   *out = sig->args[index];
   return true;
}

void *
d3d12_cmd_signature_root_signature(const struct d3d12_cmd_signature *sig)
{
   if (!d3d12_cmd_signature_is_created(sig))
      return NULL;
   return sig->root_signature;
}

bool
d3d12_cmd_signature_changes_state(const struct d3d12_cmd_signature *sig)
{
   uint32_t i;

   if (!d3d12_cmd_signature_is_created(sig))
      return false;
   for (i = 0; i < sig->arg_count; i++) {
      if (!d3d12_indirect_arg_is_action(sig->args[i].type))
         return true;
   }
   return false;
}

uint32_t
d3d12_cmd_signature_vb_slot_mask(const struct d3d12_cmd_signature *sig)
{
   uint32_t mask = 0;
   uint32_t i;

   if (!d3d12_cmd_signature_is_created(sig))
      return 0;
   for (i = 0; i < sig->arg_count; i++) {
      const struct d3d12_indirect_arg_entry *entry = &sig->args[i];

      if (entry->type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW &&
          entry->slot < D3D12_INDIRECT_MAX_VB_SLOTS)
         mask |= 1u << entry->slot;
   }
   return mask;
}

bool
d3d12_cmd_signature_has_index_buffer(const struct d3d12_cmd_signature *sig)
{
   uint32_t i;

   if (!d3d12_cmd_signature_is_created(sig))
      return false;
   for (i = 0; i < sig->arg_count; i++) {
      if (sig->args[i].type ==
          D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW)
         return true;
   }
   return false;
}

bool
d3d12_cmd_signature_has_incrementing_constant(
   const struct d3d12_cmd_signature *sig)
{
   uint32_t i;

   if (!d3d12_cmd_signature_is_created(sig))
      return false;
   for (i = 0; i < sig->arg_count; i++) {
      if (sig->args[i].type ==
          D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT)
         return true;
   }
   return false;
}
