/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-X12-ISTAT
 */

/*
 * 改列表状态的命令签名的实现（模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/indirect-state/）。
 *
 * 一支的开头与收尾在 d3d12_cmd_indirect.c：签名改列表状态的图形命令经
 * d3d12_cmd_istat_draw 执行，改列表状态的计算命令经 d3d12_cmd_istat_dispatch 执行，
 * 改列表状态的光线追踪派发命令经 d3d12_cmd_istat_rays 执行；其余（不改状态的签名）
 * 照旧交给 PanVK 的间接绘制、间接派发与间接光追派发入口。本文件的次序与
 * d3d12_cmd_istat.h 写的一致：图形一支是算补丁表 → 绘制前的核对与刷新（带覆盖
 * 参数）→ 谓词区间 → 后端表的 cmd_draw_indirect_state → 区间关 → 置脏 → 详细行；
 * 计算一支是算补丁表 → 后端表的 cmd_dispatch_indirect_state → 置脏 → 详细行，计数
 * 改写、计算准备与谓词区间由调用方在调用之前做完。动作参数是网格派发（DISPATCH_MESH）
 * 的图形签名走图形一支的同一次序，后端换成 cmd_draw_mesh_indirect_state：PanVK 一侧
 * 按条调 vkCmdDrawMeshTasksIndirectEXT（条数 1），组数由 GPU 从参数缓冲读、CPU 不读
 * （与绘制一支相同），推常量与根视图的补丁照旧落在每条命令自己的块上。网格签名不
 * 带顶点与索引缓冲项，补丁表里不会有 VB、IB 两项，也没有索引格式与图元重启的守卫。
 * 光追派发一支的补丁表与计算一支同一套（D3D12 的光追用计算根签名），后端换成
 * cmd_trace_rays_indirect_state：PanVK 一侧按条先补推常量、再录一次间接光追派发，
 * 补丁因此落在每一条命令的 TraceRays 之前。
 *
 * 补丁表的换算按签名参数表里的次序生成（表项说"从这一条命令的参数里读哪个字、写
 * 到哪里"，PanVK 一侧按条复制），按列表当前绑定点的根签名换算：图形一支按图形根
 * 签名（网格派发同样按图形根签名），计算一支按计算根签名。
 * - 根常量：第 k 个 32 位值一项 PUSH32，源是该参数在一条命令里的偏移加 4k，目的是
 *   根签名给出的推常量绝对起点加参数自己的 DestOffset 加 k。
 * - 根视图（CBV、SRV、UAV）：64 位地址占两个双字，低半与高半各一项 PUSH32。
 * - 递增常量：一项 INCR，目的同上（值是命令序号，由 PanVK 一侧写）。
 * - 顶点缓冲：一项 VB，目的是槽号；只留管线状态的顶点输入引用到、而且不是零绑定的
 *   槽（D3D12 的未绑定槽读出全 0，签名把它写成 0 地址时走空视图，PanVK 一侧改绑
 *   设备级全零顶点缓冲）。只有图形签名有这一项。
 * - 索引缓冲：一项 IB（一个签名最多一个）。只有图形签名有这一项。
 *
 * 拒绝写对象、字段与取值（tasks/process.md 第 4 节）：列表、签名、根参数下标、
 * 两边的类型与个数都写进原因行，同一原因只写第一次，之后计数；签名改的状态与列表
 * 的根签名不符时跳过的是整次执行，不进入出错态。后端缺失与失败按录制中的失败处理。
 *
 * 空的顶点缓冲槽与索引缓冲、图元重启的开关都放进交给后端的描述：PanVK 一侧按地址
 * 是否为 0 选两份属性描述符，按 16 位与 32 位两遍取各自的开关。计算一支不填这三项
 * 取值：计算签名不带顶点与索引缓冲项。
 */

#include "d3d12_cmd_istat.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_draw.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_root.h"
#include "d3d12_draw_rules.h"
#include "d3d12_indirect_rules.h"
#include "d3d12_log.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_root_signature.h"
#include "d3d12_rt_backend.h"

#include <string.h>

/* 一份补丁表与交给后端的参数。表按上限定量（D3D12_ISTAT_MAX_OPS 项），由调用方在
 * 栈上给，只在这一次执行期间存在：desc.ops 指向上面的数组，后端只在本次调用期间
 * 读取它（d3d12_device.h 的约定）。ovr 只有图形一支填（绘制前准备的覆盖参数），
 * 计算一支留在零上、不读它。 */
struct istat_plan {
   struct d3d12_istat_op ops[D3D12_ISTAT_MAX_OPS];
   struct d3d12_istat_desc desc;
   struct d3d12_cmd_draw_override ovr;
   uint32_t push_words;          /* PUSH32 项的个数（详细行用） */
   bool index_buffer;            /* 补丁表里有索引缓冲项 */
   bool incrementing_constant;   /* 补丁表里有递增常量项 */
};

/* 往补丁表里加一项。表满时写一行原因并回假：根签名的推常量上限是 64 个双字、加点
 * 32 个顶点槽与 1 个索引缓冲，实际最多 97 项，这里是一层防御（上限改小时不至于越
 * 界）。PUSH32 项的个数另记，供详细行用。 */
static bool
istat_plan_add(struct istat_plan *plan, const char *entry, const void *list,
               uint32_t kind, uint32_t src_offset, uint32_t dst)
{
   struct d3d12_istat_op *op;

   if (plan->desc.op_count >= D3D12_ISTAT_MAX_OPS) {
      D3D12_LOG_ONCE("indirect state patch table full",
                     "%s: command list %p: the state patch table holds %u "
                     "items and cannot take the item for kind %u, the indirect "
                     "execution is skipped",
                     entry, list, (unsigned)D3D12_ISTAT_MAX_OPS, (unsigned)kind);
      return false;
   }

   op = &plan->ops[plan->desc.op_count++];
   *op = (struct d3d12_istat_op){
      .kind = kind,
      .src_offset = src_offset,
      .dst = dst,
      .reserved = 0,
   };
   if (kind == D3D12_ISTAT_PUSH32)
      plan->push_words++;
   return true;
}

/* 推常量字的一个落点：目的双字号必须落在 PanVK 的推常量区之内（64 个双字，根签名
 * 的布局保证了这一点，这里核对一次，避免表项在 PanVK 一侧被拒）。 */
static bool
istat_plan_push(struct istat_plan *plan, const char *entry, const void *list,
                uint32_t src_offset, uint32_t dst)
{
   if (dst >= D3D12_RSIG_MAX_DWORDS) {
      D3D12_LOG_ONCE("indirect state push word beyond the block",
                     "%s: command list %p: the state patch table would write "
                     "push constant word %u, the block holds %u words, the "
                     "indirect execution is skipped",
                     entry, list, (unsigned)dst, (unsigned)D3D12_RSIG_MAX_DWORDS);
      return false;
   }
   return istat_plan_add(plan, entry, list, D3D12_ISTAT_PUSH32, src_offset, dst);
}

/* 一个改根参数的项换成推常量项。rs 是列表当前绑定点的根签名，binding 是这一支的
 * 写法（"graphics" 或 "compute"，进原因行），rs_parameters 是它的根参数个数。下标
 * 越过根签名、类型不符（签名要 32 位常量或同名的根视图）、根常量的范围越过该根参数
 * 时写一行原因并回假。 */
static bool
istat_plan_root_argument(const struct d3d12_root_signature *rs,
                         uint32_t rs_parameters, const char *binding,
                         const char *entry, const void *list, const void *sig,
                         const struct d3d12_indirect_arg_entry *arg,
                         struct istat_plan *plan)
{
   const struct d3d12_rsig_parameter *param =
      d3d12_root_signature_parameter(rs, arg->slot);
   uint32_t required = d3d12_indirect_arg_root_parameter_type(arg->type);
   uint32_t k;

   if (param == NULL) {
      D3D12_LOG_ONCE("indirect state root parameter beyond the signature",
                     "%s: command list %p: command signature %p changes "
                     "%s root parameter %u, the list's %s root signature %p "
                     "has %u parameter(s), the indirect execution is skipped",
                     entry, list, sig, binding, (unsigned)arg->slot, binding,
                     (const void *)rs, (unsigned)rs_parameters);
      return false;
   }
   if ((uint32_t)param->type != required) {
      D3D12_LOG_ONCE("indirect state root parameter type mismatch",
                     "%s: command list %p: command signature %p changes "
                     "%s root parameter %u as %s, the list's %s root "
                     "signature %p has %s, the indirect execution is skipped",
                     entry, list, sig, binding, (unsigned)arg->slot,
                     d3d12_root_signature_parameter_type_name(required), binding,
                     (const void *)rs,
                     d3d12_root_signature_parameter_type_name(param->type));
      return false;
   }

   switch (arg->type) {
   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT:
      if ((uint64_t)arg->dest_offset + arg->count >
          param->u.constants.num_32bit_values) {
         D3D12_LOG_ONCE("indirect state root constants beyond the signature",
                        "%s: command list %p: command signature %p changes %u "
                        "value(s) of %s root parameter %u at DestOffset %u, the "
                        "list's %s root signature %p has %u value(s), the "
                        "indirect execution is skipped",
                        entry, list, sig, (unsigned)arg->count, binding,
                        (unsigned)arg->slot, (unsigned)arg->dest_offset, binding,
                        (const void *)rs,
                        (unsigned)param->u.constants.num_32bit_values);
         return false;
      }
      for (k = 0; k < arg->count; k++) {
         if (!istat_plan_push(plan, entry, list, arg->offset + 4u * k,
                              param->push_constant_offset + arg->dest_offset +
                                 k))
            return false;
      }
      return true;

   case D3D12DDI_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT:
      if (arg->dest_offset >= param->u.constants.num_32bit_values) {
         D3D12_LOG_ONCE("indirect state incrementing constant beyond the signature",
                        "%s: command list %p: command signature %p increments "
                        "%s root parameter %u at DestOffset %u, the list's %s "
                        "root signature %p has %u value(s), the indirect "
                        "execution is skipped",
                        entry, list, sig, binding, (unsigned)arg->slot,
                        (unsigned)arg->dest_offset, binding, (const void *)rs,
                        (unsigned)param->u.constants.num_32bit_values);
         return false;
      }
      plan->incrementing_constant = true;
      return istat_plan_add(plan, entry, list, D3D12_ISTAT_INCR, arg->offset,
                            param->push_constant_offset + arg->dest_offset);

   default:
      /* 三种根视图：64 位地址的低半与高半各一个推常量字。 */
      return istat_plan_push(plan, entry, list, arg->offset,
                             param->push_constant_offset) &&
             istat_plan_push(plan, entry, list, arg->offset + 4u,
                             param->push_constant_offset + 1u);
   }
}

/* 按签名与列表当前的图形根签名算整张补丁表与覆盖参数。info 是这次绘制用的图形
 * 管线状态的内容，为空表示列表上没有建出的图形管线状态（绘制前的核对随后写原因并
 * 跳过，这时表按签名原样生成、不按顶点输入过滤，不会交给后端）。回假表示已经写过
 * 原因、整次执行跳过。 */
static bool
istat_plan_draw(struct d3d12_cmd_list *list, const char *entry,
                const struct d3d12_cmd_signature *sig,
                const struct d3d12_pipeline_gfx_info *info,
                struct d3d12_device *dev, struct istat_plan *plan)
{
   const struct d3d12_root_state *root_state = d3d12_cmd_list_gfx_root_state(list);
   const struct d3d12_cmd_draw_state *draw_state =
      d3d12_cmd_list_draw_state(list);
   const struct d3d12_root_signature *rs = NULL;
   struct d3d12_root_signature_layout layout;
   enum d3d12_draw_topology_class cls = D3D12_DRAW_TOPOLOGY_UNDEFINED;
   uint32_t keep_slots = 0;
   uint32_t arg_count = d3d12_cmd_signature_arg_count(sig);
   uint32_t i;
   bool mismatch;

   memset(plan, 0, sizeof(*plan));
   plan->desc.ops = plan->ops;
   plan->desc.zero_vb = dev->zero_vertex_buffer;
   plan->desc.zero_vb_size = D3D12_ZERO_VERTEX_BUFFER_SIZE;

   if (root_state != NULL) {
      rs = root_state->signature;
      if (rs != NULL)
         d3d12_root_signature_get_layout(rs, &layout);
      else
         memset(&layout, 0, sizeof(layout));
   } else {
      memset(&layout, 0, sizeof(layout));
   }

   /* 图元重启：16 位与 32 位两遍各按管线状态的条带切断值与列表的拓扑算一次（与
    * 直接绘制同一份判定，d3d12_draw_rules.h）。 */
   if (draw_state != NULL && draw_state->topology_set)
      cls = d3d12_draw_topology_class_of(draw_state->topology);
   if (info != NULL) {
      d3d12_draw_strip_cut_restart(info->ib_strip_cut_value, cls, 16,
                                   &plan->desc.restart16, &mismatch);
      d3d12_draw_strip_cut_restart(info->ib_strip_cut_value, cls, 32,
                                   &plan->desc.restart32, &mismatch);
   }

   /* 顶点缓冲的槽：只有管线状态的顶点输入引用到、而且不是零绑定的槽才有要改的
    * 东西（没有属性的槽在 PanVK 一侧既没有驱动集项要改，也没有格式要换）。 */
   if (info != NULL) {
      for (i = 0; i < info->vertex_input.attribute_count; i++) {
         uint32_t binding = info->vertex_input.attributes[i].binding;

         if (binding >= D3D12_CMD_DRAW_MAX_VERTEX_BUFFERS ||
             binding == info->vertex_input.zero_binding)
            continue;
         keep_slots |= 1u << binding;
      }
   }

   for (i = 0; i < arg_count; i++) {
      struct d3d12_indirect_arg_entry arg;

      if (!d3d12_cmd_signature_arg(sig, i, &arg))
         break;

      if (arg.type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW) {
         if (info != NULL && (keep_slots & (1u << arg.slot)) == 0)
            continue;
         if (!istat_plan_add(plan, entry, list, D3D12_ISTAT_VB, arg.offset,
                             arg.slot))
            return false;
         plan->ovr.vb_slot_mask |= 1u << arg.slot;
         continue;
      }

      if (arg.type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW) {
         if (!istat_plan_add(plan, entry, list, D3D12_ISTAT_IB, arg.offset, 0))
            return false;
         plan->index_buffer = true;
         continue;
      }

      if (!d3d12_indirect_arg_changes_root_argument(arg.type))
         continue;

      if (rs == NULL) {
         D3D12_LOG_ONCE("indirect state without graphics root signature",
                        "%s: command list %p: command signature %p changes "
                        "graphics root parameter %u but the list has no "
                        "graphics root signature, the indirect execution is "
                        "skipped",
                        entry, list, (const void *)sig, (unsigned)arg.slot);
         return false;
      }
      if (!istat_plan_root_argument(rs, layout.num_parameters, "graphics",
                                    entry, list, sig, &arg, plan))
         return false;
   }

   /* 覆盖参数：签名改写的槽按"已绑定"处理（属性不换成取零格式），签名带索引缓冲时
    * 带索引绘制不要求列表上已经绑定了索引缓冲。 */
   plan->ovr.index_buffer = plan->index_buffer;

   /* 取零格式按位置号填被改写槽上的属性：PanVK 一侧把地址为 0 的槽换成这些格式与
    * 偏移 0，读出全 0（与未绑定槽在绘制前准备里的处理相同）。 */
   if (info != NULL && plan->ovr.vb_slot_mask != 0) {
      for (i = 0; i < info->vertex_input.attribute_count; i++) {
         uint32_t location = info->vertex_input.attributes[i].location;
         uint32_t binding = info->vertex_input.attributes[i].binding;

         if (location >= D3D12_ISTAT_ZERO_FORMAT_COUNT ||
             (plan->ovr.vb_slot_mask & (1u << binding)) == 0)
            continue;
         plan->desc.zero_formats[location] =
            (uint32_t)info->vertex_input.attribute_zero_formats[i];
      }
   }

   return true;
}

/* 按签名与列表当前的计算根签名算整张补丁表。计算签名与光线追踪派发签名都走这里：
 * 两者只带根参数与动作参数，不带顶点与索引缓冲项（D3D12 不许派发签名带这两项，光追
 * 派发签名同样带不了，PanVK 一侧的两个入口也不收）。branch 是这一支的写法（"compute"
 * 或 "ray dispatch"），进原因行。列表没有计算根签名时按零个根参数算（调用方已核对
 * 过，这里是一层防御）：改根参数的项随后写下标越界的原因。回假表示已经写过原因、
 * 整次执行跳过。 */
static bool
istat_plan_dispatch(struct d3d12_cmd_list *list, const char *entry,
                    const struct d3d12_cmd_signature *sig, const char *branch,
                    struct istat_plan *plan)
{
   const struct d3d12_root_state *root_state = d3d12_cmd_list_root_state(list);
   const struct d3d12_root_signature *rs = NULL;
   struct d3d12_root_signature_layout layout;
   uint32_t arg_count = d3d12_cmd_signature_arg_count(sig);
   uint32_t i;

   memset(plan, 0, sizeof(*plan));
   plan->desc.ops = plan->ops;

   if (root_state != NULL && root_state->signature != NULL) {
      rs = root_state->signature;
      d3d12_root_signature_get_layout(rs, &layout);
   } else {
      memset(&layout, 0, sizeof(layout));
   }

   for (i = 0; i < arg_count; i++) {
      struct d3d12_indirect_arg_entry arg;

      if (!d3d12_cmd_signature_arg(sig, i, &arg))
         break;

      if (arg.type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW ||
          arg.type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW) {
         D3D12_LOG_ONCE("indirect state dispatch with a buffer view",
                        "%s: command list %p: command signature %p carries a "
                        "vertex or index buffer view item (slot %u), the %s "
                        "side of the state patch table takes root parameters "
                        "only, the indirect execution is skipped",
                        entry, list, (const void *)sig, (unsigned)arg.slot,
                        branch);
         return false;
      }

      if (!d3d12_indirect_arg_changes_root_argument(arg.type))
         continue;

      if (!istat_plan_root_argument(rs, layout.num_parameters, "compute",
                                    entry, list, sig, &arg, plan))
         return false;
   }

   return true;
}

/* 执行之后的置脏（第 9 条，计算与光线追踪派发两支）：签名改过的根参数由运行时在
 * D3D12 一侧经 DDI 调用复位，驱动内部记的推常量字要与之一致。两支都用计算绑定点那
 * 一份根参数状态（D3D12 的光追用计算根签名），置脏之后下一次派发或光追派发重新上传。 */
static void
istat_push_dirty(struct d3d12_cmd_list *list)
{
   struct d3d12_root_state *root_state = d3d12_cmd_list_root_state_rw(list);

   if (root_state != NULL)
      root_state->dirty |= D3D12_ROOT_DIRTY_PUSH;
}

void
d3d12_cmd_istat_dispatch(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                         struct d3d12_cmd_list *list, struct d3d12_device *dev,
                         void *cmdbuf, const struct d3d12_cmd_signature *sig,
                         void *args_buffer, uint64_t args_offset,
                         uint32_t args_stride, void *state_buffer,
                         uint64_t state_offset, uint32_t stride,
                         uint32_t max_count)
{
   struct istat_plan plan;
   HRESULT hr;

   if (!istat_plan_dispatch(list, entry, sig, "compute", &plan))
      return;

   if (dev->backend == NULL ||
       dev->backend->cmd->cmd_dispatch_indirect_state == NULL) {
      D3D12_LOG_ONCE("indirect state no dispatch backend",
                     "%s: command list %p: this build has no indirect dispatch "
                     "backend for command signatures that change list state, "
                     "the indirect execution is not recorded",
                     entry, (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }

   hr = dev->backend->cmd->cmd_dispatch_indirect_state(
      dev, cmdbuf, args_buffer, args_offset, args_stride, state_buffer,
      state_offset, stride, max_count, &plan.desc);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("indirect state dispatch failed",
                     "%s: command list %p: backend cmd_dispatch_indirect_state "
                     "returned HRESULT 0x%08lx (%u commands, byte stride %u, "
                     "%u patch item(s), argument source offset 0x%llx, state "
                     "offset 0x%llx), the indirect execution is not recorded",
                     entry, (void *)list, (unsigned long)hr, (unsigned)max_count,
                     (unsigned)stride, (unsigned)plan.desc.op_count,
                     (unsigned long long)args_offset,
                     (unsigned long long)state_offset);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }

   istat_push_dirty(list);

   d3d12_log_verbose("%s: command list %p: %u commands executed with state "
                     "arguments: %u push words, incrementing constant %s",
                     entry, (void *)list, (unsigned)max_count,
                     (unsigned)plan.push_words,
                     plan.incrementing_constant ? "set" : "none");
}

/* pfnExecuteIndirect 的光线追踪派发一支：签名改列表状态时的执行。补丁表照计算签名
 * 生成（同一份补丁表、同一个根签名判据：D3D12 的光追用计算根签名，签名的根签名与
 * 列表当前的计算根签名对不上时写一行原因、跳过整次执行），只是最后一步换成后端表的
 * cmd_trace_rays_indirect_state：PanVK 一侧在 CPU 上逐条展开，每条命令先把本条命令的
 * 状态值补进光追绑定点在用的同一份推常量块，再录一次
 * vkCmdTraceRaysIndirect2KHR——补丁因此落在每一条命令的 TraceRays 之前。
 *
 * 动作参数与状态值可以来自不同的起点（与计算一支相同）：没有计数缓冲时动作参数取
 * 参数缓冲里每条命令的动作参数（一份 104 字节的 D3D12_DISPATCH_RAYS_DESC，起点是命令
 * 起点加动作偏移），带计数缓冲时取命令池里按计数改写过的临时缓冲（步长 104）；状态值
 * 一律取参数缓冲里每条命令的起点与签名步长。谓词区间、光追准备（上传计算根参数到光追
 * 绑定点、绑管线、设栈大小）与计数改写由调用方在调用之前完成，本函数不碰谓词。
 *
 * 后端缺失或失败按录制中的失败处理（进入出错态并经 pfnSetCommandListErrorCb 报一次）。
 * 执行之后置计算绑定点的推常量脏位（光追绑定点与计算绑定点共用同一块推常量区）。 */
void
d3d12_cmd_istat_rays(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                     struct d3d12_cmd_list *list, struct d3d12_device *dev,
                     void *cmdbuf, const struct d3d12_cmd_signature *sig,
                     void *args_buffer, uint64_t args_offset,
                     uint32_t args_stride, void *state_buffer,
                     uint64_t state_offset, uint32_t stride,
                     uint32_t max_count)
{
   struct istat_plan plan;
   HRESULT hr;

   if (!istat_plan_dispatch(list, entry, sig, "ray dispatch", &plan))
      return;

   if (dev->backend == NULL ||
       dev->backend->rt->cmd_trace_rays_indirect_state == NULL) {
      D3D12_LOG_ONCE("indirect state no ray dispatch backend",
                     "%s: command list %p: this build has no indirect ray "
                     "dispatch backend for command signatures that change list "
                     "state, the indirect execution is not recorded",
                     entry, (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }

   hr = dev->backend->rt->cmd_trace_rays_indirect_state(
      dev, cmdbuf, args_buffer, args_offset, args_stride, state_buffer,
      state_offset, stride, max_count, &plan.desc);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("indirect state ray dispatch failed",
                     "%s: command list %p: backend "
                     "cmd_trace_rays_indirect_state returned HRESULT 0x%08lx "
                     "(%u commands, byte stride %u, %u patch item(s), argument "
                     "source offset 0x%llx, state offset 0x%llx), the indirect "
                     "execution is not recorded",
                     entry, (void *)list, (unsigned long)hr, (unsigned)max_count,
                     (unsigned)stride, (unsigned)plan.desc.op_count,
                     (unsigned long long)args_offset,
                     (unsigned long long)state_offset);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }

   istat_push_dirty(list);

   d3d12_log_verbose("%s: command list %p: %u ray dispatch command(s) "
                     "executed with state arguments: %u push words, "
                     "incrementing constant %s",
                     entry, (void *)list, (unsigned)max_count,
                     (unsigned)plan.push_words,
                     plan.incrementing_constant ? "set" : "none");
}

/* 执行之后的置脏（第 9 条，图形一支）：签名改过的绑定在 D3D12 一侧由运行时经 DDI
 * 调用复位，驱动内部记的"已交给 PanVK 的状态"要与之一致。顶点缓冲、索引缓冲与
 * 拓扑三个脏位置上；属性格式替换的记账按"还没有记过账"置脏（保留上一次的替换集合，
 * 下一次绘制把两者的并集重交一遍）；图形绑定点的推常量字置脏。网格派发（mesh 为
 * 真）的签名只改根参数（网格管线没有顶点与索引缓冲、不读拓扑），只置推常量。 */
static void
istat_draw_dirty(struct d3d12_cmd_list *list, bool mesh)
{
   struct d3d12_cmd_draw_state *draw_state = d3d12_cmd_list_draw_state_rw(list);
   struct d3d12_root_state *root_state = d3d12_cmd_list_gfx_root_state_rw(list);

   if (!mesh && draw_state != NULL) {
      draw_state->dirty |= D3D12_CMD_DRAW_DIRTY_TOPOLOGY |
                           D3D12_CMD_DRAW_DIRTY_INDEX_BUFFER |
                           D3D12_CMD_DRAW_DIRTY_VERTEX_BUFFERS;
      draw_state->vaf_set = false;
   }
   if (root_state != NULL)
      root_state->dirty |= D3D12_ROOT_DIRTY_PUSH;
}

void
d3d12_cmd_istat_draw(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                     struct d3d12_cmd_list *list, struct d3d12_device *dev,
                     void *cmdbuf, const struct d3d12_cmd_signature *sig,
                     bool indexed, void *arg_buffer, uint64_t arg_offset,
                     void *count_buffer, uint64_t count_offset,
                     uint32_t max_count, uint32_t stride)
{
   struct istat_plan plan;
   struct d3d12_pipeline_gfx_info info;
   const struct d3d12_pipeline_gfx_info *info_ptr = NULL;
   const void *pipeline;
   enum d3d12_cmd_draw_view_step step;
   /* 动作参数是网格派发（DISPATCH_MESH）时走网格一支：补丁表只含根参数（网格
    * 管线没有输入装配），录制交 cmd_draw_mesh_indirect_state，后者按条调
    * vkCmdDrawMeshTasksIndirectEXT。 */
   const bool mesh = d3d12_cmd_signature_action_type(sig) ==
                     D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
   HRESULT hr;
   bool begun;

   /* 管线状态的内容：补丁表按它筛顶点槽、算图元重启与取零格式。取不到时按签名原样
    * 生成表，绘制前的核对随后写原因（没有管线状态或不是建出的图形管线状态）。 */
   pipeline = d3d12_cmd_list_pipeline(list);
   if (pipeline != NULL && d3d12_pipeline_gfx_get_info(pipeline, &info))
      info_ptr = &info;

   /* 网格派发执行的是网格管线：列表上的管线状态没有网格段时写出原因、跳过（与
    * pfnDispatchMesh 的同一判定，d3d12_cmd_draw.c）。 */
   if (mesh && (info_ptr == NULL || !info_ptr->has_mesh)) {
      D3D12_LOG_ONCE(
         "indirect state mesh dispatch pipeline is not a mesh pipeline",
                     "%s: command list %p: pipeline state %p has no mesh "
                     "shader; a DISPATCH_MESH command signature needs a mesh "
                     "pipeline, the indirect execution is skipped",
                     entry, (void *)list, pipeline);
      return;
   }

   if (!istat_plan_draw(list, entry, sig, info_ptr, dev, &plan))
      return;

   /* 绘制前的核对与刷新：签名的顶点槽按已绑定、带索引缓冲时不要求列表已绑定。 */
   if (!d3d12_cmd_draw_prepare(hCommandList, entry, list, dev, cmdbuf, indexed,
                               &plan.ovr, &pipeline))
      return;

   if (mesh) {
      if (dev->backend == NULL ||
          dev->backend->cmd->cmd_draw_mesh_indirect_state == NULL) {
         D3D12_LOG_ONCE("indirect state no mesh draw backend",
                        "%s: command list %p: this build has no indirect mesh "
                        "draw backend for command signatures that change list "
                        "state, the indirect execution is not recorded",
                        entry, (void *)list);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
   } else if (dev->backend == NULL ||
              dev->backend->cmd->cmd_draw_indirect_state == NULL) {
      D3D12_LOG_ONCE("indirect state no draw backend",
                     "%s: command list %p: this build has no indirect draw "
                     "backend for command signatures that change list state, "
                     "the indirect execution is not recorded",
                     entry, (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }

   /* 谓词区间：与不改状态的图形签名同一处，cover_meta 假（区间里可能结束上一个
    * 渲染通道）。 */
   /* 视图实例化逐视图展开时整张参数缓冲按视图各执行一遍（规范允许
    * [参考: ext-src/DirectX-Specs/d3d/ViewInstancing.md:344-348]）：每条命令自己设
    * 它改的状态，重放一遍得到的状态序列相同。 */
   begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, false);
   do {
      if (mesh)
         hr = dev->backend->cmd->cmd_draw_mesh_indirect_state(
            dev, cmdbuf, arg_buffer, arg_offset, stride,
            d3d12_cmd_signature_action_offset(sig), max_count, count_buffer,
            count_offset, &plan.desc);
      else
         hr = dev->backend->cmd->cmd_draw_indirect_state(
            dev, cmdbuf, indexed, arg_buffer, arg_offset, stride,
            d3d12_cmd_signature_action_offset(sig), max_count, count_buffer,
            count_offset, &plan.desc);
      step = FAILED(hr) ? D3D12_CMD_DRAW_VIEWS_DONE
                        : d3d12_cmd_draw_next_view(hCommandList, entry, list,
                                                   dev, cmdbuf, pipeline);
   } while (step == D3D12_CMD_DRAW_VIEW_BOUND);
   d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);

   /* 换视图失败：next_view 已写原因并按后端失败处理，不写成功行；已录的视图改过
    * 列表状态，照样置脏。 */
   if (step == D3D12_CMD_DRAW_VIEW_FAILED) {
      istat_draw_dirty(list, mesh);
      return;
   }
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("indirect state draw failed",
                     "%s: command list %p: backend cmd_draw_%sindirect_state "
                     "returned HRESULT 0x%08lx (indexed %d, %u commands, byte "
                     "stride %u, %u patch item(s), count buffer %s), the "
                     "indirect execution is not recorded",
                     entry, (void *)list, mesh ? "mesh_" : "", (unsigned long)hr,
                     (int)indexed, (unsigned)max_count, (unsigned)stride,
                     (unsigned)plan.desc.op_count,
                     count_buffer != NULL ? "set" : "none");
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }

   istat_draw_dirty(list, mesh);

   d3d12_log_verbose("%s: command list %p: %u %scommands executed with state "
                     "arguments: %u push words, vertex buffer slots 0x%08x, "
                     "index buffer %s, incrementing constant %s",
                     entry, (void *)list, (unsigned)max_count,
                     mesh ? "mesh " : "", (unsigned)plan.push_words,
                     (unsigned)plan.ovr.vb_slot_mask,
                     plan.index_buffer ? "set" : "none",
                     plan.incrementing_constant ? "set" : "none");
}
