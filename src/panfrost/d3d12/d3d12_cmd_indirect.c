/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-DINDR
 */

/*
 * 间接执行的命令列表表项的实现（模块文档
 * rk3588gpu-win/docs/d3d12/commands/dispatch-indirect/）。
 *
 * pfnExecuteIndirect（命令列表表下标 16）按签名描述的参数缓冲排布执行命令，签名
 * 的种类决定两支之一。计算签名（恰好一个 DISPATCH 参数，每条命令是三个 32 位线程
 * 组数 D3D12DDI_DISPATCH_ARGUMENTS）逐条展开：没有计数缓冲时把参数缓冲里的
 * MaxCommandCount 条命令各录一次间接派发；有计数缓冲时先用内部计算着色器
 * indirect_count 按计数把参数改写进命令池的临时缓冲（计数之外写 0,0,0），屏障之后
 * 从临时缓冲展开同样的条数。图形签名（DRAW、DRAW_INDEXED 或 DISPATCH_MESH）在
 * GPU 上循环：经绘制前的核对与刷新（d3d12_cmd_draw.h 的 d3d12_cmd_draw_prepare）
 * 之后调一次后端表的间接绘制入口，条数与计数交给 PanVK 的间接绘制入口——绘制与带
 * 索引绘制是 cmd_draw_indirect，网格派发是 cmd_draw_mesh_indirect（有计数缓冲时是
 * cmd_draw_mesh_indirect_count，步长取签名的 ByteStride）。网格派发要求列表上是
 * 网格管线，否则写原因跳过。取录制目标按种类分：
 * 图形签名不结束开着的渲染通道（d3d12_cmd_list_draw_target），派发签名先结束
 * （d3d12_cmd_list_dispatch_target）。签名一侧的校验与对象在 d3d12_cmd_signature.c
 * 与 d3d12_indirect_rules.h。
 *
 * 展开之前的根参数上传与着色器绑定与派发共用一份"计算准备"（模块文档
 * rk3588gpu-win/docs/d3d12/commands/dispatch/；d3d12_cmd_dispatch.h 的
 * d3d12_cmd_compute_check 与 d3d12_cmd_compute_apply）：核对根参数状态、管线
 * 状态与根签名摘要四项，经 d3d12_root_apply_compute 上传根参数、按列表的重绑
 * 记账绑定管线状态的编译结果。有计数缓冲时录制一步放在内部计算着色器之后：派发助手绑了内部着色器并作废了根参数状态，之后必须重新绑应用
 * 的着色器、重新上传根参数，展开的间接派发才会执行应用的着色器。
 *
 * 光线追踪派发签名（动作参数是 DISPATCH_RAYS，种类记光线追踪）的第三支：列表的
 * 当前管线状态须是 pfnSetPipelineState1 设的光追管线状态（否则写一行原因、跳过），
 * 之后开谓词区间，有计数缓冲时先经内部计算着色器 indirect_rays_count 按计数把前
 * min(计数, MaxCommandCount) 条命令整份（104 字节）改写进命令池的临时缓冲、其余条
 * 写 0，一条"计算写 → 计算读与间接读"的屏障之后，做一次光追准备（上传计算根参数到
 * 光追绑定点、绑管线、设栈大小——内部着色器改过绑定、作废过根参数状态，因此改写之后
 * 必须重做），再逐条录后端表的 cmd_trace_rays_indirect2，偏移为缓冲起点加 i × 步长
 * 加动作参数偏移（带计数缓冲时是临时缓冲、步长 104）。改列表状态的光线追踪派发签名
 * 交后端表的 cmd_trace_rays_indirect_state 录一次（d3d12_cmd_istat_rays）：PanVK 一侧
 * 按条先把本条命令的状态值补进光追绑定点在用的同一份推常量块，再录一次间接光追派发，
 * 补丁因此落在每一条命令的 TraceRays 之前（模块文档
 * rk3588gpu-win/docs/d3d12/cmd-12x/indirect-state/）。
 *
 * 参数缓冲与计数缓冲按 64 位核对：偏移按 4 字节对齐（参数按双字排布）、偏移加所需
 * 字节数不回绕且不超过资源的 Width。参数缓冲要
 * (MaxCommandCount - 1) × 步长 + 一条命令的字节数（执行一侧实际读到的最后一个
 * 字节），两种签名同一公式；计数缓冲要 4 字节。MaxCommandCount 为 0 时什么也不做。
 * 改列表状态的签名按签名算出补丁表，经绘制前的核对与刷新（图形）或计算准备（计算）
 * 之后交后端表的 cmd_draw_indirect_state 与 cmd_dispatch_indirect_state
 * （d3d12_cmd_istat.c）：PanVK 一侧在 CPU 上逐条展开，每条命令录制时把它自己的块改
 * 成该条命令的取值。改列表状态的计算签名带计数缓冲时，内部着色器按计数改写的仍是
 * 每条命令的派发参数，起点是命令起点加动作偏移（补丁表的状态值仍从参数缓冲按签名
 * 步长读）。参数不合法写一行原因、忽略这一次调用，不进入出错态；后端的缺失与失败
 * 按录制中的失败处理（进入出错态并经 pfnSetCommandListErrorCb 报一次）。
 *
 * 谓词区间：间接执行在 D3D12 的名单里，cover_meta 为假（图形一支可能在区间里结束
 * 上一个渲染通道）。图形一支在绘制前的核对与刷新之后开区间，区间里录一次
 * cmd_draw_indirect；派发一支在状态核对之后开区间，区间里录计数改写、屏障与展开的
 * 间接派发。没有谓词时区间函数不调后端，录进后端的调用与没有谓词时逐条相同。
 */

#include "d3d12_cmd_signature.h"

#include "d3d12_cmd_bundle.h"
#include "d3d12_cmd_draw.h"
#include "d3d12_cmd_dispatch.h"
#include "d3d12_cmd_istat.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_rays.h"
#include "d3d12_cmd_root.h"
#include "d3d12_device.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_rt_backend.h"
#include "d3d12_draw_rules.h"
#include "d3d12_internal_shader.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_resource.h"
#include "d3d12_root_signature.h"

/* 参数缓冲与计数缓冲的偏移都按 4 字节对齐（参数按双字排布）。 */
#define D3D12_CMD_INDIRECT_ALIGN 4u

/* 计数缓冲里的一个 32 位计数。 */
#define D3D12_CMD_INDIRECT_COUNT_BYTES 4u

/* 取回参数缓冲与计数缓冲时的四种原因各一条键：同一原因只写第一次，不同原因
 * 各写一行（资源句柄为空、资源没有建出、资源不是缓冲、没有后端缓冲）。 */
struct d3d12_cmd_indirect_buffer_keys {
   const char *null_handle;
   const char *not_created;
   const char *not_buffer;
   const char *no_backend;
};

static const struct d3d12_cmd_indirect_buffer_keys argument_buffer_keys = {
   "indirect argument buffer handle",
   "indirect argument buffer not created",
   "indirect argument buffer not a buffer",
   "indirect argument buffer no backend",
};

static const struct d3d12_cmd_indirect_buffer_keys count_buffer_keys = {
   "indirect count buffer handle",
   "indirect count buffer not created",
   "indirect count buffer not a buffer",
   "indirect count buffer no backend",
};

/* 范围核对的三条键：偏移不对齐、偏移加字节数回绕、越过资源的宽度。 */
struct d3d12_cmd_indirect_range_keys {
   const char *unaligned;
   const char *overflow;
   const char *beyond;
};

static const struct d3d12_cmd_indirect_range_keys argument_range_keys = {
   "indirect argument offset unaligned",
   "indirect argument range overflow",
   "indirect argument range beyond width",
};

static const struct d3d12_cmd_indirect_range_keys count_range_keys = {
   "indirect count offset unaligned",
   "indirect count range overflow",
   "indirect count range beyond width",
};

/* 由间接执行的两个缓冲取回后端缓冲、缓冲在其中的起始偏移（*out_base）与宽度。placement 的资源句柄为空时回假并
 * 写一行原因（调用方已先判过"计数缓冲为空表示没有计数缓冲"）。资源须是建出的
 * 缓冲，且后端缓冲非空。 */
static bool
d3d12_cmd_indirect_buffer(
   const struct d3d12_cmd_indirect_buffer_keys *keys, const char *entry,
   const void *list, const char *field, D3D12DDIARG_BUFFER_PLACEMENT placement,
   const struct d3d12_resource **out_resource, void **out_buffer,
   uint64_t *out_base, uint64_t *out_width)
{
   const struct d3d12_resource *resource =
      (const struct d3d12_resource *)placement.BaseAddress.UMD.hResource.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   void *buffer;

   if (resource == NULL) {
      D3D12_LOG_ONCE(keys->null_handle,
                     "%s: command list %p: %s resource handle is NULL, the "
                     "indirect execution is skipped",
                     entry, list, field);
      return false;
   }
   if (!d3d12_resource_is_created(resource)) {
      D3D12_LOG_ONCE(keys->not_created,
                     "%s: command list %p: %s resource %p is not a created "
                     "resource, the indirect execution is skipped",
                     entry, list, field, (const void *)resource);
      return false;
   }
   desc = d3d12_resource_desc(resource);
   if (desc == NULL || desc->ResourceType != D3D12DDI_RT_BUFFER) {
      D3D12_LOG_ONCE(keys->not_buffer,
                     "%s: command list %p: %s resource %p ResourceType=%u is "
                     "not BUFFER, the indirect execution is skipped",
                     entry, list, field, (const void *)resource,
                     desc == NULL ? 0u : (unsigned)desc->ResourceType);
      return false;
   }
   buffer = d3d12_resource_backend_buffer(resource, out_base);
   if (buffer == NULL) {
      D3D12_LOG_ONCE(keys->no_backend,
                     "%s: command list %p: %s resource %p has no backend "
                     "buffer, the indirect execution is skipped",
                     entry, list, field, (const void *)resource);
      return false;
   }

   *out_resource = resource;
   *out_buffer = buffer;
   *out_width = desc->Width;
   return true;
}

/* 偏移与所需字节数的核对：偏移按 4 字节对齐，偏移加字节数不回绕且不越过资源的
 * 宽度。bytes 已由调用方按 64 位算出（(MaxCommandCount - 1) × 步长 + 一条命令的
 * 字节数不超过 2^64 - 1）。 */
static bool
d3d12_cmd_indirect_range(const struct d3d12_cmd_indirect_range_keys *keys,
                         const char *entry, const void *list, const char *field,
                         uint64_t offset, uint64_t bytes, uint64_t width)
{
   uint64_t end;

   if ((offset & (D3D12_CMD_INDIRECT_ALIGN - 1)) != 0) {
      D3D12_LOG_ONCE(keys->unaligned,
                     "%s: command list %p: %s offset=%llu is not 4-byte "
                     "aligned, the indirect execution is skipped",
                     entry, list, field, (unsigned long long)offset);
      return false;
   }
   if (bytes > UINT64_MAX - offset) {
      D3D12_LOG_ONCE(keys->overflow,
                     "%s: command list %p: %s offset=%llu plus %llu bytes "
                     "overflows, the indirect execution is skipped",
                     entry, list, field, (unsigned long long)offset,
                     (unsigned long long)bytes);
      return false;
   }
   end = offset + bytes;
   if (end > width) {
      D3D12_LOG_ONCE(keys->beyond,
                     "%s: command list %p: %s offset=%llu plus %llu bytes "
                     "ends at %llu, beyond the resource Width=%llu, the "
                     "indirect execution is skipped",
                     entry, list, field, (unsigned long long)offset,
                     (unsigned long long)bytes, (unsigned long long)end,
                     (unsigned long long)width);
      return false;
   }
   return true;
}

/* 资源起点的 GPU 地址加缓冲偏移，按 64 位核对回绕。 */
static bool
d3d12_cmd_indirect_address(const char *key, const char *entry, const void *list,
                           const char *field, const struct d3d12_resource *resource,
                           uint64_t offset, uint64_t *out_address)
{
   uint64_t address = d3d12_resource_address(resource);

   /* 地址加偏移回绕：偏移大于地址到 2^64 的剩余距离时发生。 */
   if (offset > UINT64_MAX - address) {
      D3D12_LOG_ONCE(key,
                     "%s: command list %p: %s address=0x%016llx plus offset=%llu "
                     "overflows, the indirect execution is skipped",
                     entry, list, field, (unsigned long long)address,
                     (unsigned long long)offset);
      return false;
   }
   *out_address = address + offset;
   return true;
}

static bool
indirect_draw_record(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                     struct d3d12_cmd_list *list, struct d3d12_device *dev,
                     void *cmdbuf, bool indexed, bool mesh, void *arg_buffer,
                     uint64_t arg_offset, void *count_buffer,
                     uint64_t count_offset, UINT MaxCommandCount,
                     uint64_t stride, const void *pipeline,
                     const struct d3d12_resource *count_resource);

static void
indirect_rays_record(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                     struct d3d12_cmd_list *list, struct d3d12_device *dev,
                     void *cmdbuf, const struct d3d12_cmd_signature *sig,
                     const struct d3d12_cmd_rays_target *target,
                     UINT MaxCommandCount, uint64_t stride,
                     const struct d3d12_resource *count_resource,
                     void *arg_buffer, uint64_t arg_base, uint64_t arg_offset,
                     uint64_t arg_address, uint64_t count_address,
                     bool changes_state);

static void
indirect_dispatch_record(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                         struct d3d12_cmd_list *list, struct d3d12_device *dev,
                         void *cmdbuf, const struct d3d12_cmd_compute *compute,
                         const struct d3d12_cmd_signature *sig,
                         UINT MaxCommandCount, uint64_t stride,
                         const struct d3d12_resource *count_resource,
                         void *arg_buffer, uint64_t arg_base,
                         uint64_t arg_offset, void *count_buffer,
                         uint64_t count_base, uint64_t count_offset,
                         uint64_t arg_address, uint64_t count_address);

void APIENTRY
d3d12_cmd_list_execute_indirect(D3D12DDI_HCOMMANDLIST hCommandList,
                                D3D12DDI_HCOMMANDSIGNATURE hCommandSignature,
                                UINT MaxCommandCount,
                                D3D12DDIARG_BUFFER_PLACEMENT ArgumentBuffer,
                                D3D12DDIARG_BUFFER_PLACEMENT CountBuffer)
{
   static const char entry[] = "pfnExecuteIndirect";
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev;
   void *cmdbuf;
   const struct d3d12_cmd_signature *sig;
   struct d3d12_cmd_compute compute;
   const struct d3d12_resource *arg_resource = NULL;
   const struct d3d12_resource *count_resource = NULL;
   const void *pipeline = NULL;
   void *arg_buffer = NULL;
   void *count_buffer = NULL;
   uint64_t arg_base = 0;
   uint64_t count_base = 0;
   uint64_t arg_width = 0;
   uint64_t count_width = 0;
   uint64_t stride;
   uint64_t command_bytes;
   uint64_t need;
   uint64_t arg_offset;
   uint64_t count_offset;
   uint64_t arg_address = 0;
   uint64_t count_address = 0;
   bool begun;

   /* 取录制目标之前先看签名：图形签名由间接绘制一侧执行，落在开着的渲染通道里，
    * 因此用不结束通道的 d3d12_cmd_list_draw_target；其余（派发签名与还没建出的
    * 签名）用先结束通道的 d3d12_cmd_list_dispatch_target。Bundle 上
    * 签名句柄只按不透明指针存下（应用可能给任意值），因此 Bundle 上不读签名、
    * 按的派发一侧取目标（Bundle 没有要结束的通道）。 */
   sig = (const struct d3d12_cmd_signature *)hCommandSignature.pDrvPrivate;
   list = d3d12_cmd_list_bind_target(hCommandList, entry);
   if (list == NULL)
      return;
   if (!d3d12_cmd_list_is_bundle(list) &&
       d3d12_cmd_signature_kind(sig) == D3D12_CMD_SIGNATURE_KIND_GRAPHICS)
      list = d3d12_cmd_list_draw_target(hCommandList, entry, &dev, &cmdbuf);
   else
      list = d3d12_cmd_list_dispatch_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;

   /* Bundle：签名、最大次数与两个放置录成一个命令包，不在这里核对签名与缓
    * 冲（重放时走同一个入口逐项核对）。 */
   if (d3d12_cmd_bundle_record_execute_indirect(
          list, hCommandSignature, MaxCommandCount, ArgumentBuffer,
          CountBuffer))
      return;

   /* 签名须是建出的对象。 */
   if (!d3d12_cmd_signature_is_created(sig)) {
      D3D12_LOG_ONCE("indirect signature not created",
                     "%s: command list %p: command signature %p is not a "
                     "created command signature, the indirect execution is "
                     "skipped",
                     entry, (void *)list, hCommandSignature.pDrvPrivate);
      return;
   }
   /* 改列表状态的签名按补丁表在 CPU 上逐条展开：图形一支在下面交绘制一侧
    * （d3d12_cmd_istat_draw），计算一支在状态核对之后交派发一侧
    * （d3d12_cmd_istat_dispatch）。 */
   stride = d3d12_cmd_signature_byte_stride(sig);
   command_bytes = d3d12_cmd_signature_command_bytes(sig);

   /* 0 条命令什么也不做：不核对缓冲、不绑定、不录命令。 */
   if (MaxCommandCount == 0) {
      d3d12_log_verbose("%s: command list %p: MaxCommandCount 0 with command "
                        "signature %p, nothing recorded",
                        entry, (void *)list, (void *)sig);
      return;
   }

   /* 参数缓冲：MaxCommandCount 条连续排布，执行一侧读到的最后一个字节是
    * (MaxCommandCount - 1) × 步长 + 一条命令的字节数。三个因子都是 32 位、
    * MaxCommandCount 已判过不是 0，积加不超过 2^64 - 1。 */
   arg_offset = ArgumentBuffer.BaseAddress.UMD.Offset;
   need = (uint64_t)(MaxCommandCount - 1) * stride + command_bytes;
   if (!d3d12_cmd_indirect_buffer(&argument_buffer_keys, entry, list,
                                  "ArgumentBuffer", ArgumentBuffer,
                                  &arg_resource, &arg_buffer, &arg_base,
                                  &arg_width))
      return;
   if (!d3d12_cmd_indirect_range(&argument_range_keys, entry, list,
                                 "ArgumentBuffer", arg_offset, need, arg_width))
      return;
   if (!d3d12_cmd_indirect_address("indirect argument buffer address", entry,
                                   list, "ArgumentBuffer", arg_resource,
                                   arg_offset, &arg_address))
      return;

   /* 计数缓冲：资源句柄为空的放置表示没有计数缓冲。有一个 32 位计数。 */
   if (CountBuffer.BaseAddress.UMD.hResource.pDrvPrivate != NULL) {
      count_offset = CountBuffer.BaseAddress.UMD.Offset;
      if (!d3d12_cmd_indirect_buffer(&count_buffer_keys, entry, list,
                                     "CountBuffer", CountBuffer,
                                     &count_resource, &count_buffer,
                                     &count_base, &count_width))
         return;
      if (!d3d12_cmd_indirect_range(&count_range_keys, entry, list,
                                    "CountBuffer", count_offset,
                                    D3D12_CMD_INDIRECT_COUNT_BYTES, count_width))
         return;
      if (!d3d12_cmd_indirect_address("indirect count buffer address", entry,
                                      list, "CountBuffer", count_resource,
                                      count_offset, &count_address))
         return;
   }

   /* 图形签名：绘制前的核对与刷新（通道可能在这里结束并重开；回真时通道开着），
    * 之后开谓词区间，区间里录一次间接绘制。区间里可能结束上一个通道，因此
    * cover_meta 假（与绘制相同）。改列表状态的签名按补丁表在 CPU 上逐条展开
    * （d3d12_cmd_istat.c）：每条命令的根参数、顶点与索引缓冲写进它自己的块。网格
    * 派发（DISPATCH_MESH）是动作参数为网格派发的图形签名：准备与绘制同类，录的是
    * 网格的间接绘制。 */
   if (d3d12_cmd_signature_kind(sig) == D3D12_CMD_SIGNATURE_KIND_GRAPHICS) {
      const uint32_t action_type = d3d12_cmd_signature_action_type(sig);
      bool indexed =
         action_type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
      bool mesh = action_type == D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;

      if (d3d12_cmd_signature_changes_state(sig)) {
         d3d12_cmd_istat_draw(
            hCommandList, entry, list, dev, cmdbuf, sig, indexed, arg_buffer,
            arg_base + arg_offset, count_buffer,
            count_buffer != NULL ? count_base + count_offset : 0,
            MaxCommandCount, (uint32_t)stride);
         return;
      }

      /* 网格派发执行的是网格管线：列表上的管线状态没有网格段时写出原因、跳过
       * （与 pfnDispatchMesh 同一判定，在绘制前的准备之前，d3d12_cmd_draw.c）。 */
      if (mesh) {
         struct d3d12_pipeline_gfx_info info;
         const void *mesh_pipeline = d3d12_cmd_list_pipeline(list);

         if (mesh_pipeline == NULL ||
             !d3d12_pipeline_gfx_get_info(mesh_pipeline, &info) ||
             !info.has_mesh) {
            D3D12_LOG_ONCE(
               "indirect mesh dispatch pipeline is not a mesh pipeline",
                           "%s: command list %p: pipeline state %p has no mesh "
                           "shader; a DISPATCH_MESH command signature needs a "
                           "mesh pipeline, the indirect execution is skipped",
                           entry, (void *)list, mesh_pipeline);
            return;
         }
      }

      if (!d3d12_cmd_draw_prepare(hCommandList, entry, list, dev, cmdbuf,
                                  indexed, NULL, &pipeline))
         return;

      /* 视图实例化逐视图展开时整张参数缓冲按视图各执行一遍（规范允许按视图循环
       * 整个间接执行 [参考: ext-src/DirectX-Specs/d3d/ViewInstancing.md:344-348]），
       * 谓词区间盖住全部视图。 */
      begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, false);
      do {
         if (!indirect_draw_record(hCommandList, entry, list, dev, cmdbuf,
                                   indexed, mesh, arg_buffer,
                                   arg_base + arg_offset, count_buffer,
                                   count_buffer != NULL
                                      ? count_base + count_offset
                                      : 0,
                                   MaxCommandCount, stride, pipeline,
                                   count_resource))
            break;
      } while (d3d12_cmd_draw_next_view(hCommandList, entry, list, dev, cmdbuf,
                                        pipeline) == D3D12_CMD_DRAW_VIEW_BOUND);
      d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
      return;
   }

   /* 光线追踪派发签名（动作参数是 DISPATCH_RAYS）：当前管线状态须是
    * pfnSetPipelineState1 设的光追管线状态，核对之后开谓词区间，区间里录计数改写
    * （有时）、光追准备与间接光追派发。改列表状态的签名与计算签名同一套：补丁表照
    * 计算根签名生成，交 d3d12_cmd_istat_rays 录一次 cmd_trace_rays_indirect_state，由
    * PanVK 一侧按条先补推常量、再录一次间接光追派发。 */
   if (d3d12_cmd_signature_kind(sig) == D3D12_CMD_SIGNATURE_KIND_RAYTRACING) {
      struct d3d12_cmd_rays_target target;

      if (!d3d12_cmd_rays_pipeline(entry, list, sig, &target))
         return;

      begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, false);
      indirect_rays_record(hCommandList, entry, list, dev, cmdbuf, sig, &target,
                           MaxCommandCount, stride, count_resource, arg_buffer,
                           arg_base, arg_offset, arg_address, count_address,
                           d3d12_cmd_signature_changes_state(sig));
      d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
      return;
   }

   /* 状态门：根参数状态、管线状态与根签名摘要，与派发同一份核对，通过后交出
    * 管线状态、编译结果与两份根参数状态。 */
   if (!d3d12_cmd_compute_check(entry, "indirect execution", list, &compute))
      return;

   /* 谓词区间：参数与状态核对之后开、录完展开的派发之后关。cover_meta 假：派发
    * 签名不发 meta 操作。内部着色器改写与屏障也在区间里（被跳过时随之一同跳过，
    * 展开的派发不再执行）。 */
   begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, false);
   indirect_dispatch_record(hCommandList, entry, list, dev, cmdbuf, &compute, sig,
                            MaxCommandCount, stride, count_resource, arg_buffer,
                            arg_base, arg_offset, count_buffer, count_base,
                            count_offset, arg_address, count_address);
   d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
}

/* 图形签名的录命令部分：一次间接绘制把条数与计数交给 PanVK 的间接绘制入口，条数
 * 在 GPU 上循环。网格派发（DISPATCH_MESH）用网格的两个入口，其余（绘制与带索引
 * 绘制）用绘制的入口。谓词区间由入口按判定条件开与关；本函数不碰谓词。
 * 后端失败按后端失败处理并回假。 */
static bool
indirect_draw_record(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                     struct d3d12_cmd_list *list, struct d3d12_device *dev,
                     void *cmdbuf, bool indexed, bool mesh, void *arg_buffer,
                     uint64_t arg_offset, void *count_buffer,
                     uint64_t count_offset, UINT MaxCommandCount,
                     uint64_t stride, const void *pipeline,
                     const struct d3d12_resource *count_resource)
{
   HRESULT hr;

   if (mesh) {
      if (dev->backend == NULL ||
          (count_buffer != NULL
              ? dev->backend->cmd->cmd_draw_mesh_indirect_count == NULL
              : dev->backend->cmd->cmd_draw_mesh_indirect == NULL)) {
         D3D12_LOG_ONCE("indirect no mesh draw backend",
                        "%s: command list %p: this build has no indirect mesh "
                        "draw backend, the indirect execution is not recorded",
                        entry, (void *)list);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return false;
      }
      if (count_buffer != NULL)
         hr = dev->backend->cmd->cmd_draw_mesh_indirect_count(
            dev, cmdbuf, arg_buffer, arg_offset, count_buffer, count_offset,
            MaxCommandCount, (uint32_t)stride);
      else
         hr = dev->backend->cmd->cmd_draw_mesh_indirect(
            dev, cmdbuf, arg_buffer, arg_offset, MaxCommandCount,
            (uint32_t)stride);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("indirect mesh draw failed",
                        "%s: command list %p: backend "
                        "cmd_draw_mesh_indirect%s returned HRESULT 0x%08lx (%u "
                        "commands, byte stride %llu, count buffer %s), the "
                        "indirect execution is not recorded",
                        entry, (void *)list,
                        count_buffer != NULL ? "_count" : "", (unsigned long)hr,
                        (unsigned)MaxCommandCount, (unsigned long long)stride,
                        count_buffer != NULL ? "set" : "none");
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_log_verbose("%s: command list %p: %u mesh commands executed: byte "
                        "stride %llu, %s, pipeline state %p",
                        entry, (void *)list, (unsigned)MaxCommandCount,
                        (unsigned long long)stride,
                        count_resource != NULL
                           ? "count buffer read directly"
                           : "argument buffer read directly",
                        pipeline);
      return true;
   }

   if (dev->backend == NULL || dev->backend->cmd->cmd_draw_indirect == NULL) {
      D3D12_LOG_ONCE("indirect no draw indirect backend",
                     "%s: command list %p: this build has no indirect draw "
                     "backend, the indirect execution is not recorded",
                     entry, (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = dev->backend->cmd->cmd_draw_indirect(
      dev, cmdbuf, indexed, arg_buffer, arg_offset, count_buffer, count_offset,
      MaxCommandCount, (uint32_t)stride);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("indirect draw failed",
                     "%s: command list %p: backend cmd_draw_indirect returned "
                     "HRESULT 0x%08lx (indexed %d, %u commands, byte stride "
                     "%llu, count buffer %s), the indirect execution is not "
                     "recorded",
                     entry, (void *)list, (unsigned long)hr, (int)indexed,
                     (unsigned)MaxCommandCount, (unsigned long long)stride,
                     count_buffer != NULL ? "set" : "none");
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   d3d12_log_verbose("%s: command list %p: %u commands executed: byte stride "
                     "%llu, %s, pipeline state %p",
                     entry, (void *)list, (unsigned)MaxCommandCount,
                     (unsigned long long)stride,
                     count_resource != NULL ? "count buffer read directly"
                                           : "argument buffer read directly",
                     pipeline);
   return true;
}

/* 光线追踪派发签名的录命令部分：有计数缓冲时先经内部计算着色器 indirect_rays_count
 * 按计数把前 min(计数, MaxCommandCount) 条命令整份（104 字节）改写进命令池的临时
 * 缓冲（其余条写 0），屏障之后从临时缓冲展开；随后做一次光追准备（上传计算根参数、
 * 绑管线、设栈大小），最后录派发——不改状态的签名逐条录后端表的
 * cmd_trace_rays_indirect2，改列表状态的签名交 d3d12_cmd_istat_rays 录一次
 * cmd_trace_rays_indirect_state（PanVK 一侧按条先补本条命令的推常量、再录一次间接
 * 光追派发）。谓词区间由入口开与关，本函数不碰谓词。target 是入口核对过的光追管线
 * 状态（状态对象、后端管线与栈大小）。
 *
 * 内部着色器改过命令缓冲里绑着的管线并作废了根参数状态，因此改写之后既要重做光追
 * 准备，也要把列表的光追重绑记账清空（绑管线一项据此重绑一次）。
 *
 * 8 字节对齐：Vulkan 对这个地址只要求 4 字节对齐
 * （chapters/commonvalidity/trace_rays_indirect_common.adoc 的 VUID-...-03634），
 * PanVK 的换算着色器按 4 字节读三个维度、光追着色器按 64 位读四块表，两条路都以 4
 * 字节对齐为前提（Vulkan 只保证 4 字节），因此参数地址不必是 8 字节的倍数，本函数
 * 不另拷一份对齐的副本。 */
static void
indirect_rays_record(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                     struct d3d12_cmd_list *list, struct d3d12_device *dev,
                     void *cmdbuf, const struct d3d12_cmd_signature *sig,
                     const struct d3d12_cmd_rays_target *target,
                     UINT MaxCommandCount, uint64_t stride,
                     const struct d3d12_resource *count_resource,
                     void *arg_buffer, uint64_t arg_base, uint64_t arg_offset,
                     uint64_t arg_address, uint64_t count_address,
                     bool changes_state)
{
   struct d3d12_cmd_pool *pool;
   uint32_t action_offset = d3d12_cmd_signature_action_offset(sig);
   /* 一条光线追踪派发命令的参数字节数（D3D12DDIARG_DISPATCH_RAYS_0054，104 字节）。 */
   const uint32_t rays_bytes = (uint32_t)sizeof(D3D12DDIARG_DISPATCH_RAYS_0054);
   /* 参数来源：没有计数缓冲时是参数缓冲里每条命令的动作参数（命令起点加动作偏移），
    * 有计数缓冲时是改写过的临时缓冲（每条命令 104 字节、从临时缓冲起点算）。 */
   void *args_buffer = arg_buffer;
   uint64_t args_offset = arg_base + arg_offset + action_offset;
   uint64_t args_stride = stride;
   void *scratch_buffer = NULL;
   uint64_t scratch_offset = 0;
   uint64_t scratch_address = 0;
   uint64_t need;
   uint32_t groups_x = 0;
   uint32_t groups_y = 0;
   UINT i;
   HRESULT hr;

   /* 有计数缓冲：按计数改写进命令池的临时缓冲，屏障之后从临时缓冲展开。 */
   if (count_resource != NULL) {
      pool = d3d12_cmd_list_pool(list);
      if (pool == NULL) {
         D3D12_LOG_ONCE("indirect rays no command pool",
                        "%s: command list %p: the list has no command pool, the "
                        "indirect execution is skipped",
                        entry, (void *)list);
         return;
      }

      /* 每条命令整份 104 字节（D3D12DDIARG_DISPATCH_RAYS_0054），临时缓冲按
       * MaxCommandCount 份算。 */
      need = (uint64_t)MaxCommandCount * rays_bytes;
      hr = d3d12_cmd_pool_scratch(pool, need, D3D12_CMD_INDIRECT_ALIGN,
                                  &scratch_buffer, &scratch_offset,
                                  &scratch_address);
      if (FAILED(hr) || scratch_buffer == NULL) {
         if (SUCCEEDED(hr))
            hr = E_FAIL;
         D3D12_LOG_ONCE("indirect rays scratch failed",
                        "%s: command list %p: command pool %p could not provide "
                        "%llu bytes of scratch (HRESULT 0x%08lx), the indirect "
                        "execution is not recorded",
                        entry, (void *)list, (void *)pool,
                        (unsigned long long)need, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }

      if (!d3d12_internal_shader_groups(MaxCommandCount, &groups_x, &groups_y)) {
         D3D12_LOG_ONCE("indirect rays thread count",
                        "%s: command list %p: %u commands cannot be covered by "
                        "one internal shader dispatch, the indirect execution is "
                        "skipped",
                        entry, (void *)list, (unsigned)MaxCommandCount);
         return;
      }

      {
         struct d3d12_internal_indirect_push push;

         /* 改写读的是每条命令的动作参数（命令起点加动作偏移），步长按签名的
          * ByteStride 折成 32 位字。 */
         push.params = arg_address + action_offset;
         push.dst = scratch_address;
         push.count = count_address;
         push.stride_words = (uint32_t)(stride / 4);
         push.max_commands = MaxCommandCount;
         hr = d3d12_internal_shader_dispatch_indirect_rays_count(
            hCommandList, list, dev, cmdbuf, entry, &push, groups_x, groups_y);
         if (FAILED(hr))
            return; /* 派发助手已经报过列表错误。 */

         d3d12_log_verbose("%s: command list %p: the count rewrite reads the "
                           "ray dispatch arguments of %u command(s) at "
                           "0x%016llx (byte stride %llu) into %u set(s) at "
                           "0x%016llx",
                           entry, (void *)list, (unsigned)MaxCommandCount,
                           (unsigned long long)push.params,
                           (unsigned long long)stride,
                           (unsigned)MaxCommandCount,
                           (unsigned long long)push.dst);
      }

      /* 改写写进临时缓冲，展开的间接派发与光追着色器都从它读：屏障把着色器写接到
       * 间接读与着色器读。 */
      if (dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL) {
         D3D12_LOG_ONCE("indirect rays no barrier backend",
                        "%s: command list %p: this build has no barrier backend, "
                        "the indirect execution is not recorded",
                        entry, (void *)list);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
      hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf,
                                     D3D12_CMD_STAGE_COMPUTE_SHADER,
                                     D3D12_CMD_ACCESS_SHADER_WRITE,
                                     D3D12_CMD_STAGE_DRAW_INDIRECT |
                                        D3D12_CMD_STAGE_COMPUTE_SHADER,
                                     D3D12_CMD_ACCESS_INDIRECT_COMMAND_READ |
                                        D3D12_CMD_ACCESS_SHADER_READ);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("indirect rays barrier failed",
                        "%s: command list %p: backend cmd_barrier returned "
                        "HRESULT 0x%08lx, the indirect execution is not recorded",
                        entry, (void *)list, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }

      args_buffer = scratch_buffer;
      args_offset = scratch_offset;
      args_stride = rays_bytes;

      /* 内部着色器绑过自己的管线、作废了根参数状态：光追的重绑记账清空，随后的
       * 准备据此重绑一次并重传根参数。 */
      d3d12_cmd_list_rt_bound_set(list, NULL);
   }

   /* 光追准备：上传计算根参数到光追绑定点、绑管线、设栈大小。 */
   if (!d3d12_cmd_rays_prepare(hCommandList, entry, list, dev, cmdbuf, target))
      return;

   /* 改列表状态的签名：补丁表按列表当前的计算根签名算，动作参数的来源与上面相同
    * （没有计数缓冲时是命令起点加动作偏移，带计数缓冲时是临时缓冲、步长 104），
    * 状态值一律从参数缓冲按签名步长读。交 d3d12_cmd_istat_rays 一次录完，详细行也由
    * 它写。 */
   if (changes_state) {
      d3d12_cmd_istat_rays(hCommandList, entry, list, dev, cmdbuf, sig,
                           args_buffer, args_offset, (uint32_t)args_stride,
                           arg_buffer, arg_base + arg_offset, (uint32_t)stride,
                           MaxCommandCount);
      return;
   }

   if (dev->backend == NULL || dev->backend->rt->cmd_trace_rays_indirect2 == NULL) {
      D3D12_LOG_ONCE("indirect rays no backend",
                     "%s: command list %p: this build has no indirect ray "
                     "dispatch backend, the indirect execution is not recorded",
                     entry, (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }

   for (i = 0; i < MaxCommandCount; i++) {
      hr = dev->backend->rt->cmd_trace_rays_indirect2(
         dev, cmdbuf, args_buffer, args_offset + (uint64_t)i * args_stride);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("indirect ray dispatch failed",
                        "%s: command list %p: backend cmd_trace_rays_indirect2 "
                        "returned HRESULT 0x%08lx at command %u of %u, the rest "
                        "is not recorded",
                        entry, (void *)list, (unsigned long)hr, (unsigned)i,
                        (unsigned)MaxCommandCount);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
   }

   d3d12_log_verbose("%s: command list %p: %u ray dispatch command(s) "
                     "recorded: byte stride %llu, %s, pipeline %p",
                     entry, (void *)list, (unsigned)MaxCommandCount,
                     (unsigned long long)stride,
                     count_resource != NULL ? "count buffer rewritten into the "
                                              "command pool scratch"
                                            : "argument buffer read directly",
                     target->pipeline);
}

/* 派发签名的录命令部分：有计数缓冲时先经内部计算着色器把计数改写进命令池的临时
 * 缓冲（屏障之后从它展开），然后上传根参数、绑定应用的着色器，再录展开的间接派发：
 * 不改状态的签名逐条录 cmd_dispatch_indirect；改列表状态的签名交
 * d3d12_cmd_istat_dispatch 录一次 cmd_dispatch_indirect_state，由 PanVK 一侧逐条展开，
 * 补丁表按参数缓冲里每条命令的起点取状态值。谓词区间由入口开与关；本函数不碰谓词，
 * 谓词不开时录进后端的调用。 */
static void
indirect_dispatch_record(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                         struct d3d12_cmd_list *list, struct d3d12_device *dev,
                         void *cmdbuf, const struct d3d12_cmd_compute *compute,
                         const struct d3d12_cmd_signature *sig,
                         UINT MaxCommandCount, uint64_t stride,
                         const struct d3d12_resource *count_resource,
                         void *arg_buffer, uint64_t arg_base,
                         uint64_t arg_offset, void *count_buffer,
                         uint64_t count_base, uint64_t count_offset,
                         uint64_t arg_address, uint64_t count_address)
{
   struct d3d12_cmd_pool *pool;
   /* 派发参数的来源：没有计数缓冲时是参数缓冲里每条命令的起点，有计数缓冲时是改写
    * 过的临时缓冲（每条命令 12 字节）。 */
   void *args_buffer = arg_buffer;
   uint64_t args_offset = arg_base + arg_offset;
   uint64_t args_stride = stride;
   void *scratch_buffer = NULL;
   uint64_t scratch_offset = 0;
   uint64_t scratch_address = 0;
   uint64_t need;
   uint32_t groups_x = 0;
   uint32_t groups_y = 0;
   uint32_t action_offset = d3d12_cmd_signature_action_offset(sig);
   UINT i;
   HRESULT hr;

   /* 有计数缓冲：按计数改写进命令池的临时缓冲，屏障之后从临时缓冲展开。改写
    * 用内部计算着色器 indirect_count，它绑内部着色器并作废根参数状态，因此随后
    * 的根参数上传与绑定必须再做一次。改写的起点是每条命令的派发参数：签名只含
    * 动作参数时是命令起点，改列表状态的签名是命令起点加动作偏移。 */
   if (count_resource != NULL) {
      pool = d3d12_cmd_list_pool(list);
      if (pool == NULL) {
         D3D12_LOG_ONCE("indirect no command pool",
                        "%s: command list %p: the list has no command pool, the "
                        "indirect execution is skipped",
                        entry, (void *)list);
         return;
      }

      need = (uint64_t)MaxCommandCount * D3D12_INDIRECT_DISPATCH_ARGS_SIZE;
      hr = d3d12_cmd_pool_scratch(pool, need, D3D12_CMD_INDIRECT_ALIGN,
                                  &scratch_buffer, &scratch_offset,
                                  &scratch_address);
      if (FAILED(hr) || scratch_buffer == NULL) {
         if (SUCCEEDED(hr))
            hr = E_FAIL;
         D3D12_LOG_ONCE("indirect scratch failed",
                        "%s: command list %p: command pool %p could not provide "
                        "%llu bytes of scratch (HRESULT 0x%08lx), the indirect "
                        "execution is not recorded",
                        entry, (void *)list, (void *)pool,
                        (unsigned long long)need, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }

      if (!d3d12_internal_shader_groups(MaxCommandCount, &groups_x, &groups_y)) {
         D3D12_LOG_ONCE("indirect count thread count",
                        "%s: command list %p: %u commands cannot be covered by "
                        "one internal shader dispatch, the indirect execution is "
                        "skipped",
                        entry, (void *)list, (unsigned)MaxCommandCount);
         return;
      }

      {
         struct d3d12_internal_indirect_push push;

         push.params = arg_address + action_offset;
         push.dst = scratch_address;
         push.count = count_address;
         push.stride_words = (uint32_t)(stride / 4);
         push.max_commands = MaxCommandCount;
         hr = d3d12_internal_shader_dispatch_indirect_count(
            hCommandList, list, dev, cmdbuf, entry, &push, groups_x, groups_y);
         if (FAILED(hr))
            return; /* 派发助手已经报过列表错误。 */

         /* 详细行记下改写从哪里读、写到哪里：地址不符时一眼看出是起点错了。 */
         d3d12_log_verbose("%s: command list %p: the count rewrite reads the "
                           "dispatch arguments of %u command(s) at 0x%016llx "
                           "(byte stride %llu) into %u set(s) at 0x%016llx",
                           entry, (void *)list, (unsigned)MaxCommandCount,
                           (unsigned long long)push.params,
                           (unsigned long long)stride,
                           (unsigned)MaxCommandCount,
                           (unsigned long long)push.dst);
      }

      /* 改写写进临时缓冲，展开的间接派发从它读：屏障把着色器写接到间接读。 */
      if (dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL) {
         D3D12_LOG_ONCE("indirect no barrier backend",
                        "%s: command list %p: this build has no barrier backend, "
                        "the indirect execution is not recorded",
                        entry, (void *)list);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
      hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf,
                                     D3D12_CMD_STAGE_COMPUTE_SHADER,
                                     D3D12_CMD_ACCESS_SHADER_WRITE,
                                     D3D12_CMD_STAGE_DRAW_INDIRECT,
                                     D3D12_CMD_ACCESS_INDIRECT_COMMAND_READ);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("indirect barrier failed",
                        "%s: command list %p: backend cmd_barrier returned "
                        "HRESULT 0x%08lx, the indirect execution is not recorded",
                        entry, (void *)list, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }

      args_buffer = scratch_buffer;
      args_offset = scratch_offset;
      args_stride = D3D12_INDIRECT_DISPATCH_ARGS_SIZE;
   }

   /* 上传根参数并绑定应用的着色器（有计数缓冲时这一步在内部着色器之后）。 */
   if (!d3d12_cmd_compute_apply(hCommandList, entry, "indirect execution", list,
                                dev, cmdbuf, compute))
      return;

   /* 改列表状态的签名：派发参数与状态值可能来自不同的起点（有计数缓冲时状态值仍
    * 从参数缓冲按签名步长读），交 d3d12_cmd_istat_dispatch 一次录完。 */
   if (d3d12_cmd_signature_changes_state(sig)) {
      uint64_t state_args_offset = args_offset;

      if (count_resource == NULL)
         state_args_offset += action_offset;
      d3d12_cmd_istat_dispatch(hCommandList, entry, list, dev, cmdbuf, sig,
                               args_buffer, state_args_offset,
                               (uint32_t)args_stride, arg_buffer,
                               arg_base + arg_offset, (uint32_t)stride,
                               MaxCommandCount);
      return;
   }

   if (dev->backend == NULL || dev->backend->cmd->cmd_dispatch_indirect == NULL) {
      D3D12_LOG_ONCE("indirect no dispatch backend",
                     "%s: command list %p: this build has no indirect dispatch "
                     "backend, the indirect execution is not recorded",
                     entry, (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }

   for (i = 0; i < MaxCommandCount; i++) {
      hr = dev->backend->cmd->cmd_dispatch_indirect(
         dev, cmdbuf, args_buffer, args_offset + (uint64_t)i * args_stride);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("indirect dispatch failed",
                        "%s: command list %p: backend cmd_dispatch_indirect "
                        "returned HRESULT 0x%08lx at command %u of %u, the rest "
                        "is not recorded",
                        entry, (void *)list, (unsigned long)hr, (unsigned)i,
                        (unsigned)MaxCommandCount);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
   }

   d3d12_log_verbose("%s: command list %p: %u commands executed: byte stride "
                     "%llu, %s, pipeline state %p, shader %p",
                     entry, (void *)list, (unsigned)MaxCommandCount,
                     (unsigned long long)stride,
                     count_resource != NULL ? "count buffer rewritten into the "
                                              "command pool scratch"
                                            : "argument buffer read directly",
                     compute->pipeline, compute->shader);
}
