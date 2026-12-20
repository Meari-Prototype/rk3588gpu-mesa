/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-DINDR
 */

/*
 * 命令签名建立参数的纯函数（模块文档 rk3588gpu-win/docs/d3d12/commands/dispatch-indirect/）。
 *
 * 间接执行要的命令签名在 D3D12 里描述参数缓冲中每条命令的排布：
 * D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 给出每条命令的字节步长、参数的个数与
 * 描述数组、与之对应的根签名与节点掩码。本驱动收起的签名：恰好一个绘制、带索引
 * 绘制、派发或网格派发参数排在最后；其余参数改列表状态（根常量、三种根视图、顶点
 * 与索引缓冲绑定、递增常量）。签名对象把整张参数表记下来（d3d12_cmd_signature.h），
 * 执行时按签名的种类与参数表分派；参数的偏移与字节数由本头文件的纯函数算出。
 *
 * 参数表按全部 12 种参数类型算：每个参数在一条命令里的偏移与字节数、槽号或根参
 * 数下标、目的偏移与个数。建出的签名收五个动作参数（绘制、带索引绘制、派发、
 * 光线追踪派发与网格派发，彼此互斥）与改列表状态的参数（根常量、三种根视图、
 * 顶点缓冲、索引缓冲、递增常量）。光线追踪派发的一条命令是一份
 * D3D12DDIARG_DISPATCH_RAYS_0054（104 字节，四块着色器表与三维线程数），执行时
 * 交给光追管线的间接派发入口。
 * 对象与私有内存只按参数个数算，收下状态参数之后大小不变。
 *
 * 校验不做系统调用、不读模块状态，只用参数算出结果，收在本头文件
 * （header-only，static inline）：命令签名的实现使用本头文件，单测直接 include
 * 本文件逐个输入边界取值。拒绝时把对象、字段、取值与原因短语交给调用方（结构
 * 复用 d3d12_cmd_rules.h 的 d3d12_cmd_rules_error），本头文件不写日志。
 *
 * 只依赖 D3D12 DDI 头：经 d3d12_cmd_rules.h 一并引入 d3d12_queue_rules.h 与
 * d3d12_adapter.h（windows.h、NTSTATUS 与四个 const 守卫）。不含 PanVK 与 kmod
 * 的头文件，x64 档在电脑上单测。
 */

#ifndef D3D12_INDIRECT_RULES_H
#define D3D12_INDIRECT_RULES_H

#include "d3d12_cmd_rules.h"

#include <stdbool.h>
#include <stdint.h>

/* 一个 DISPATCH 参数在参数缓冲里占的字节数：D3D12DDI_DISPATCH_ARGUMENTS 是三个
 * UINT（线程组数三维）。执行一侧按它分配带计数缓冲时的临时缓冲、按它逐条递增
 * 偏移。 */
#define D3D12_INDIRECT_DISPATCH_ARGS_SIZE 12

/* 参数个数的上限。根参数最多 64 个、顶点槽 32 个、索引缓冲 1 个、递增常量 1 个、
 * 动作参数 1 个，合计 99 [推断]；取 128 留出余量。超过上限的签名建立时拒绝，
 * 私有内存也按上限算，不再增长。 */
#define D3D12_INDIRECT_MAX_ARGS 128u

/* 根参数的个数上限：D3D12 的根签名最多 64 个根参数。建签名时把根签名的布局抄
 * 进 d3d12_indirect_root_view，个数超过本值时按本值截断。 */
#define D3D12_INDIRECT_MAX_ROOT_PARAMS 64u

/* 顶点缓冲的槽号范围：D3D12 的输入装配有 32 个槽（0～31）。 */
#define D3D12_INDIRECT_MAX_VB_SLOTS 32u

/* 建签名时用到的根签名布局：只读视图。建签名的实现从根签名对象抄出（参数个数
 * 取 d3d12_root_signature_get_layout，逐个取 d3d12_root_signature_parameter），
 * 校验只读这个视图，因此纯函数不依赖根签名对象的实现，单测可以单独给出视图。
 * root 为空表示签名没有带根签名。 */
struct d3d12_indirect_root_view {
   uint32_t param_count;
   uint32_t type[D3D12_INDIRECT_MAX_ROOT_PARAMS];
   uint32_t num_32bit_values[D3D12_INDIRECT_MAX_ROOT_PARAMS];
};

/* 签名的一个参数在一条命令里的排布。建立签名的实现把它整份存进签名对象，执行
 * 一侧按种类与偏移读出参数缓冲里的值；本头文件的纯函数算出它，单测按它核对。 */
struct d3d12_indirect_arg_entry {
   /* D3D12DDI_INDIRECT_ARGUMENT_TYPE 的取值。 */
   uint32_t type;
   /* 在一条命令里的字节偏移。 */
   uint32_t offset;
   /* 在参数缓冲里占的字节数。 */
   uint32_t size;
   /* 顶点缓冲的槽号、根参数的下标或递增常量的根参数下标；其余类型为 0。 */
   uint32_t slot;
   /* 根常量的目的偏移（以 32 位值为单位）；其余类型为 0。 */
   uint32_t dest_offset;
   /* 根常量的 32 位值个数；其余类型为 0。 */
   uint32_t count;
};

/* 一个参数在参数缓冲里占的字节数，取自 DDI 头文件的结构与 D3D12 规范
 * （IndirectDrawing.md 的"Indirect Argument Buffer Structures"一节）：
 * 绘制 16、带索引绘制 20、派发与网格派发各 12、顶点与索引缓冲视图各 16、
 * 三种根视图各 8（64 位 GPU 虚拟地址）、根常量按 32 位值个数、递增常量 0（不占
 * 参数缓冲）、光线追踪派发取 DDI 的 D3D12DDIARG_DISPATCH_RAYS_0054 的 sizeof。
 * 头文件里没有的取值返回 0：这种参数由校验拒绝，不会走到排布。 */
static inline uint32_t
d3d12_indirect_arg_size(const D3D12DDI_INDIRECT_ARGUMENT_DESC *desc)
{
   switch ((unsigned)desc->Type) {
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW:
      return (uint32_t)sizeof(D3D12DDI_DRAW_ARGUMENTS);
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED:
      return (uint32_t)sizeof(D3D12DDI_DRAW_INDEXED_ARGUMENTS);
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH:
      return (uint32_t)sizeof(D3D12DDI_DISPATCH_ARGUMENTS);
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH:
      return (uint32_t)sizeof(D3D12DDI_DISPATCH_MESH_ARGUMENTS);
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS:
      return (uint32_t)sizeof(D3D12DDIARG_DISPATCH_RAYS_0054);
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW:
      return (uint32_t)sizeof(D3D12DDI_VERTEX_BUFFER_VIEW);
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW:
      return (uint32_t)sizeof(D3D12DDI_INDEX_BUFFER_VIEW);
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT:
      return 4u * desc->Constant.Num32BitValuesToSet;
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
      return (uint32_t)sizeof(D3D12DDI_GPU_VIRTUAL_ADDRESS);
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT:
      return 0u;
   default:
      return 0u;
   }
}

/* 一条命令的参数排布：次序与描述数组相同，参数紧密排布（前一个的大小就是后一
 * 个的偏移，参数之间没有对齐填充；D3D12 规范"Command signature Creation"一节
 * 把它写作 tightly packed）。out_entries 非空时按下标写入每个参数的表项（槽号与
 * 根参数各字段同时写下），out_command_bytes 非空时写入一条命令占的字节数。
 * 调用方已先把参数类型校验过，这里不再判类型。 */
static inline void
d3d12_indirect_layout(const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *args,
                      struct d3d12_indirect_arg_entry *out_entries,
                      uint32_t *out_command_bytes)
{
   uint32_t offset = 0;
   unsigned i;

   for (i = 0; i < args->NumArgumentDescs; i++) {
      const D3D12DDI_INDIRECT_ARGUMENT_DESC *desc = &args->pArgumentDescs[i];
      struct d3d12_indirect_arg_entry entry = {
         .offset = offset,
         .size = d3d12_indirect_arg_size(desc),
      };

      entry.type = (uint32_t)desc->Type;
      switch ((unsigned)desc->Type) {
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW:
         entry.slot = desc->VertexBuffer.Slot;
         break;
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT:
         entry.slot = desc->Constant.RootParameterIndex;
         entry.dest_offset = desc->Constant.DestOffsetIn32BitValues;
         entry.count = desc->Constant.Num32BitValuesToSet;
         break;
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
         entry.slot = desc->ConstantBufferView.RootParameterIndex;
         break;
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
         entry.slot = desc->ShaderResourceView.RootParameterIndex;
         break;
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
         entry.slot = desc->UnorderedAccessView.RootParameterIndex;
         break;
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT:
         entry.slot = desc->IncrementingConstant.RootParameterIndex;
         entry.dest_offset = desc->IncrementingConstant.DestOffsetIn32BitValues;
         break;
      default:
         break;
      }

      if (out_entries != NULL)
         out_entries[i] = entry;
      offset += entry.size;
   }

   if (out_command_bytes != NULL)
      *out_command_bytes = offset;
}

/* 参数类型是不是动作参数：绘制、带索引绘制、派发、光线追踪派发与网格派发占一条
 * 命令的最后一项，描述的是要执行的那次绘制或派发。其余类型改列表状态（顶点与
 * 索引缓冲绑定、根参数等）。D3D12 规范"Validation"一节只把前三种算"draw/dispatch
 * parameters"；光线追踪与网格派发同样是执行参数，只在最后一项有意义，因此一并
 * 算在动作参数里：光线追踪派发按派发一支收下（计算根签名，一条命令 104 字节），
 * 网格派发按图形签名收下。 */
static inline bool
d3d12_indirect_arg_is_action(unsigned type)
{
   return type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW ||
          type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED ||
          type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH ||
          type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS ||
          type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
}

/* 派发类动作（派发、光线追踪派发）用计算根签名，绘制类用图形根签名。签名对象
 * 的种类照 d3d12_cmd_signature_create 的分法：光线追踪派发单列一类
 * （D3D12_CMD_SIGNATURE_KIND_RAYTRACING，执行时走光追管线的间接派发入口），派发
 * 记计算签名（D3D12_CMD_SIGNATURE_KIND_COMPUTE）。网格派发用图形根签名、走绘制
 * 一支的网格间接绘制入口，因此不在这一项里（见
 * d3d12_indirect_arg_is_mesh_dispatch）。本头文件只提供这一判定，签名对象把种类
 * 记下来。 */
static inline bool
d3d12_indirect_arg_is_dispatch(unsigned type)
{
   return type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH ||
          type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS;
}

/* 动作参数是不是网格派发（DISPATCH_MESH）。网格派发用图形根签名、走绘制一支，
 * 参数是三个组数（12 字节）；它执行的是网格管线，签名不带顶点与索引缓冲项（网格
 * 管线没有输入装配）。 */
static inline bool
d3d12_indirect_arg_is_mesh_dispatch(unsigned type)
{
   return type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
}

/* 参数类型是不是改根参数的项：根常量、三种根视图与递增常量。顶点与索引缓冲改
 * 的是列表的绑定，不读根签名。 */
static inline bool
d3d12_indirect_arg_changes_root_argument(unsigned type)
{
   return type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT ||
          type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW ||
          type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW ||
          type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW ||
          type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT;
}

/* 参数类型要求的根参数类型：根常量与递增常量要 32 位常量（D3D12 规范"Command
 * signature Creation"一节），三种根视图要同名类型。表外类型返回 32 位常量，调用
 * 方已先把类型校验过，不会走到这里。 */
static inline uint32_t
d3d12_indirect_arg_root_parameter_type(unsigned type)
{
   switch (type) {
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
      return D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
      return D3D12DDI_ROOT_PARAMETER_TYPE_SRV;
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
      return D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   default:
      return D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   }
}

/* 参数里根参数下标所在的字段名（日志的字段一格）。 */
static inline const char *
d3d12_indirect_arg_root_index_field(unsigned type)
{
   switch (type) {
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT:
      return "Constant.RootParameterIndex";
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
      return "ConstantBufferView.RootParameterIndex";
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
      return "ShaderResourceView.RootParameterIndex";
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
      return "UnorderedAccessView.RootParameterIndex";
   default:
      return "IncrementingConstant.RootParameterIndex";
   }
}

/* 参数里的根参数下标。调用方只用它读改根参数的项。 */
static inline uint32_t
d3d12_indirect_arg_root_index(const D3D12DDI_INDIRECT_ARGUMENT_DESC *desc)
{
   switch ((unsigned)desc->Type) {
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT:
      return desc->Constant.RootParameterIndex;
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
      return desc->ConstantBufferView.RootParameterIndex;
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
      return desc->ShaderResourceView.RootParameterIndex;
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
      return desc->UnorderedAccessView.RootParameterIndex;
   default:
      return desc->IncrementingConstant.RootParameterIndex;
   }
}

/* 五种动作参数各自一条命令的字节数，用作"步长小于一条命令"时的原因短语。步长
 * 恰好不足时按参数值写原因会与日志的键冲突（同一原因的键必须相同），因此每种
 * 动作各用一个固定短语（派发与网格派发都是一条 12 字节，光线追踪派发是一条 104
 * 字节的 D3D12DDIARG_DISPATCH_RAYS_0054）。只有动作参数的签名用它；带状态参数的
 * 签名一条命令的字节数由参数表算出各个取值，另写固定短语。 */
static inline const char *
d3d12_indirect_action_size_reason(unsigned type)
{
   switch (type) {
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW:
      return "is smaller than 16";
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED:
      return "is smaller than 20";
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS:
      return "is smaller than 104";
   default:
      return "is smaller than 12";
   }
}

/* 改列表状态的参数的校验，按参数表的次序逐项进行，一处拒绝不再看后面。调用方
 * 已核过每一项的类型与动作参数的位置（恰好一个动作参数且在最后）。root 为空表示
 * 签名没有带根签名。
 *
 * 每个改根参数的项（根常量、三种根视图、递增常量）依次核对：
 * 1. 签名没有带根签名：E_INVALIDARG，原因 changes a root argument but
 *    hRootSignature is NULL。
 * 2. 根参数下标不小于根参数的个数：E_INVALIDARG，原因 is beyond the root
 *    signature。
 * 3. 根参数类型不符（根常量与递增常量要 32 位常量，三种根视图要同名类型）：
 *    E_INVALIDARG，原因 does not match the root parameter type。
 * 4. 根常量的 32 位值个数为 0（is 0）；目的偏移加个数（按 64 位算）越过该根参数
 *    的个数，或递增常量的目的偏移不小于个数（is beyond the root constants）：
 *    都是 E_INVALIDARG。
 * 5. 第二个递增常量（has more than one incrementing constant）、第二个索引缓冲
 *    （has more than one index buffer argument）：都是 E_INVALIDARG。
 * 6. 顶点缓冲的槽号不小于 32（is not below 32）、同一个槽出现两次（binds a
 *    vertex buffer slot twice）：都是 E_INVALIDARG。
 *
 * 根参数的升序、根常量范围的重叠与同一个根参数出现两次由运行时校验，这里不核
 * （D3D12 规范由运行时保证；各项按表次序写进各自的推常量字，重复与否不影响
 * 驱动的写法）。
 *
 * 返回 1 表示通过；返回 0 时 err（非空）带字段名、原值与原因短语。 */
static inline int
d3d12_indirect_state_args_valid(
   const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *args,
   const struct d3d12_indirect_root_view *root,
   struct d3d12_cmd_rules_error *err)
{
   uint32_t vb_slots = 0;
   unsigned incrementing_count = 0;
   unsigned index_buffer_count = 0;
   unsigned i;

   for (i = 0; i < args->NumArgumentDescs; i++) {
      const D3D12DDI_INDIRECT_ARGUMENT_DESC *desc = &args->pArgumentDescs[i];
      unsigned type = (unsigned)desc->Type;
      const char *field;
      uint32_t index;
      uint32_t root_count;

      if (d3d12_indirect_arg_is_action(type))
         continue;

      if (type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW) {
         uint32_t slot = desc->VertexBuffer.Slot;

         if (slot >= D3D12_INDIRECT_MAX_VB_SLOTS) {
            d3d12_cmd_rules_reject(err, "VertexBuffer.Slot", slot,
                                   "is not below 32",
                                   D3D12_CMD_RULES_INVALID_ARG);
            return 0;
         }
         if ((vb_slots & (1u << slot)) != 0) {
            d3d12_cmd_rules_reject(err, "VertexBuffer.Slot", slot,
                                   "binds a vertex buffer slot twice",
                                   D3D12_CMD_RULES_INVALID_ARG);
            return 0;
         }
         vb_slots |= 1u << slot;
         continue;
      }

      if (type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW) {
         index_buffer_count++;
         if (index_buffer_count > 1) {
            d3d12_cmd_rules_reject(err, "ArgumentDescs.Type", type,
                                   "has more than one index buffer argument",
                                   D3D12_CMD_RULES_INVALID_ARG);
            return 0;
         }
         continue;
      }

      /* 以下是改根参数的项。 */
      if (root == NULL) {
         d3d12_cmd_rules_reject(err, "hRootSignature", 0,
                                "changes a root argument but hRootSignature is "
                                "NULL",
                                D3D12_CMD_RULES_INVALID_ARG);
         return 0;
      }

      field = d3d12_indirect_arg_root_index_field(type);
      index = d3d12_indirect_arg_root_index(desc);
      if (index >= root->param_count) {
         d3d12_cmd_rules_reject(err, field, index,
                                "is beyond the root signature",
                                D3D12_CMD_RULES_INVALID_ARG);
         return 0;
      }
      if (root->type[index] != d3d12_indirect_arg_root_parameter_type(type)) {
         d3d12_cmd_rules_reject(err, field, index,
                                "does not match the root parameter type",
                                D3D12_CMD_RULES_INVALID_ARG);
         return 0;
      }
      root_count = root->num_32bit_values[index];

      if (type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT) {
         uint64_t end = (uint64_t)desc->Constant.DestOffsetIn32BitValues +
                        desc->Constant.Num32BitValuesToSet;

         if (desc->Constant.Num32BitValuesToSet == 0) {
            d3d12_cmd_rules_reject(err, "Constant.Num32BitValuesToSet", 0,
                                   "is 0", D3D12_CMD_RULES_INVALID_ARG);
            return 0;
         }
         if (end > root_count) {
            d3d12_cmd_rules_reject(err, "Constant.DestOffsetIn32BitValues",
                                   desc->Constant.DestOffsetIn32BitValues,
                                   "is beyond the root constants",
                                   D3D12_CMD_RULES_INVALID_ARG);
            return 0;
         }
      } else if (type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT) {
         if (desc->IncrementingConstant.DestOffsetIn32BitValues >= root_count) {
            d3d12_cmd_rules_reject(
               err, "IncrementingConstant.DestOffsetIn32BitValues",
               desc->IncrementingConstant.DestOffsetIn32BitValues,
               "is beyond the root constants", D3D12_CMD_RULES_INVALID_ARG);
            return 0;
         }
         if (incrementing_count > 0) {
            d3d12_cmd_rules_reject(
               err, "ArgumentDescs.Type", type,
               "has more than one incrementing constant",
               D3D12_CMD_RULES_INVALID_ARG);
            return 0;
         }
         incrementing_count++;
      }
   }

   return 1;
}

/* 建命令签名的参数校验。校验次序固定，一处的拒绝不再看后面的字段：
 *
 * 1. 参数指针、参数描述数组的指针。
 * 2. 逐个参数的类型是 D3D12DDI_INDIRECT_ARGUMENT_TYPE 里的取值，否则
 *    E_INVALIDARG（头文件里没有的取值不是参数类型）。
 * 3. 参数个数为 0 与超过 D3D12_INDIRECT_MAX_ARGS 各返回 E_INVALIDARG。
 * 4. 动作参数多于一个返回 E_INVALIDARG；一个动作参数都没有也返回 E_INVALIDARG（签名
 *    必须描述恰好一次绘制或派发）；恰有一个时它必须排在最后，否则 E_INVALIDARG。
 * 5. 索引缓冲参数要求动作是带索引绘制；派发类动作（派发、光线追踪派发与网格
 *    派发）的签名不带顶点与索引缓冲参数，否则 E_INVALIDARG（D3D12 规范
 *    "Validation"一节；网格管线没有输入装配）。
 * 6. 光线追踪派发按派发一支收下：一条命令是一份
 *    D3D12DDIARG_DISPATCH_RAYS_0054（104 字节），与派发、网格派发互斥，用计算
 *    根签名。网格派发按图形签名收下（参数是一条 12 字节的三个组数）。
 * 7. 改列表状态的参数按表次序逐项核对，
 *    见 d3d12_indirect_state_args_valid。
 * 8. ByteStride 小于一条命令的字节数或不是 4 的倍数返回 E_INVALIDARG。只有动作参数
 *    时原因短语按动作参数写出三种取值；带状态参数时一条命令的字节数由参数表算出
 *    各个取值，写固定短语。
 * 9. NodeMask 只收 0 与 1（单适配器），其余返回 E_INVALIDARG。
 *
 * hRootSignature 可以为空：不改根参数的签名（只有动作参数，或只改顶点与索引缓冲
 * 的绑定）不需要根签名；改根参数的签名必须带，校验按它的布局核对下标、类型与
 * 范围。根签名的布局由调用方抄进 root_view，本函数不碰根签名对象。
 *
 * 返回 1 表示全部通过；返回 0 时 err（非空）带字段名、原值、原因短语与调用方
 * 返回的 HRESULT，原因短语是英文，调用方直接写进日志行。 */
static inline int
d3d12_indirect_signature_desc_valid(
   const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *args,
   const struct d3d12_indirect_root_view *root,
   struct d3d12_cmd_rules_error *err)
{
   unsigned action_count = 0;
   unsigned action_index = 0;
   unsigned action_type = 0;
   unsigned i;
   uint32_t command_bytes;
   bool has_vertex_buffer = false;
   bool has_index_buffer = false;
   bool changes_state = false;

   if (args == NULL) {
      d3d12_cmd_rules_reject(err, "args", 0, "is NULL",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   if (args->NumArgumentDescs > 0 && args->pArgumentDescs == NULL) {
      d3d12_cmd_rules_reject(err, "pArgumentDescs", args->NumArgumentDescs,
                             "is NULL", D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   for (i = 0; i < args->NumArgumentDescs; i++) {
      switch ((unsigned)args->pArgumentDescs[i].Type) {
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW:
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED:
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH:
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW:
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW:
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT:
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS:
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH:
      case D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT:
         break;
      default:
         d3d12_cmd_rules_reject(err, "ArgumentDescs.Type",
                                (unsigned)args->pArgumentDescs[i].Type,
                                "is not a D3D12DDI_INDIRECT_ARGUMENT_TYPE "
                                "value",
                                D3D12_CMD_RULES_INVALID_ARG);
         return 0;
      }
   }

   if (args->NumArgumentDescs == 0) {
      d3d12_cmd_rules_reject(err, "NumArgumentDescs", 0,
                             "has no argument desc",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }
   if (args->NumArgumentDescs > D3D12_INDIRECT_MAX_ARGS) {
      d3d12_cmd_rules_reject(err, "NumArgumentDescs",
                             args->NumArgumentDescs,
                             "has more than 128 argument descs",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   for (i = 0; i < args->NumArgumentDescs; i++) {
      unsigned type = (unsigned)args->pArgumentDescs[i].Type;

      if (d3d12_indirect_arg_is_action(type)) {
         action_count++;
         action_index = i;
         action_type = type;
      } else {
         changes_state = true;
         if (type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW)
            has_vertex_buffer = true;
         else if (type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW)
            has_index_buffer = true;
      }
   }

   /* 动作参数多于一个：一个签名只描述一次绘制或派发。 */
   if (action_count > 1) {
      d3d12_cmd_rules_reject(err, "NumArgumentDescs",
                             args->NumArgumentDescs,
                             "has more than one draw or dispatch argument "
                             "desc",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }
   /* 一个动作参数都没有：签名描述不了要执行的绘制或派发，D3D12 规范要求恰好一项
    * 绘制或派发参数（IndirectDrawing.md 的"Validation"一节）。只含顶点与索引缓冲、
    * 根参数这类改列表状态参数的签名也在这里拒绝，不走状态参数一项。 */
   if (action_count == 0) {
      d3d12_cmd_rules_reject(err, "NumArgumentDescs",
                             args->NumArgumentDescs,
                             "has no draw or dispatch argument desc, the "
                             "command signature desc must have exactly one",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }
   if (action_index + 1 != args->NumArgumentDescs) {
      d3d12_cmd_rules_reject(err, "ArgumentDescs.Type", action_type,
                             "is a draw or dispatch argument that is not "
                             "last",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   if (has_index_buffer &&
       action_type != D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED) {
      d3d12_cmd_rules_reject(err, "ArgumentDescs.Type",
                             D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW,
                             "is an index buffer argument but the action is "
                             "not DRAW_INDEXED",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }
   if ((has_vertex_buffer || has_index_buffer) &&
       (d3d12_indirect_arg_is_dispatch(action_type) ||
        d3d12_indirect_arg_is_mesh_dispatch(action_type))) {
      d3d12_cmd_rules_reject(
         err, "ArgumentDescs.Type",
         has_vertex_buffer ? D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW
                           : D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW,
         "is a vertex or index buffer argument in a dispatch signature",
         D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   /* 改列表状态的参数（顶点与索引缓冲绑定、根常量、三种根视图、递增常量）：
    * 按表次序逐项核对根参数的个数、类型与范围。 */
   if (!d3d12_indirect_state_args_valid(args, root, err))
      return 0;

   d3d12_indirect_layout(args, NULL, &command_bytes);

   if (args->ByteStride < command_bytes) {
      d3d12_cmd_rules_reject(
         err, "ByteStride", args->ByteStride,
         changes_state ? "is smaller than the command bytes"
                       : d3d12_indirect_action_size_reason(action_type),
         D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }
   if ((args->ByteStride & 3u) != 0) {
      d3d12_cmd_rules_reject(err, "ByteStride", args->ByteStride,
                             "is not a multiple of 4",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   if (args->NodeMask != 0 && args->NodeMask != 1) {
      d3d12_cmd_rules_reject(err, "NodeMask", args->NodeMask, "is not 0 or 1",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   return 1;
}

#endif /* D3D12_INDIRECT_RULES_H */
