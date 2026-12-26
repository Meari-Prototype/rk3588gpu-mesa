/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-DISP
 */

/*
 * 派发命令列表表项的实现（模块文档 rk3588gpu-win/docs/d3d12/commands/dispatch/）。
 *
 * pfnDispatch（命令列表表下标 4，_0000 版原型：列表句柄加三维组数）按
 * d3d12_cmd_dispatch.h 写的次序处理：录制态核对与设备、命令缓冲取自命令列表
 * 一方（d3d12_cmd_list_state.c 的派发入口）；管线状态的编译结果与根签名摘要取自
 * 管线状态一方（d3d12_pipeline.h 的两个只读查询）；根参数上传走
 * d3d12_cmd_root.c 的 d3d12_root_apply_compute（堆代数决定绑定四套外部描述符
 * 集、脏标记与表偏移决定推常量，都经设备后端表）；着色器绑定与派发经设备后
 * 端表的 cmd_bind_compute_shader 与 cmd_dispatch。
 *
 * 重绑的记账（管线状态变了或刚派过内部计算着色器时重绑）在
 * 命令列表一方：绑定成功后记下管线状态，复位取用新命令缓冲时清空，内部计算
 * 着色器的派发助手绑了内部着色器之后清空。第一次派发、换了管线状态与内部
 * 着色器之后的第一次派发都重新绑。
 *
 * 根签名按摘要四项核对而不是按对象指针（d3d12_root_signature_matches_pipeline
 * 的说明）。"计算准备"的核对与录制两步在本文件，间接执行共用。
 *
 * 参数不合法（没有管线状态、摘要不符、维数超上限）写一行原因、忽略这一次
 * 调用，不进入出错态；后端缺失与后端失败按录制中的失败处理（进入出错态并经
 * pfnSetCommandListErrorCb 报一次）。
 *
 * 谓词区间：派发在 D3D12 的名单里。区间在参数核对之后、录派发之前开，录完关，
 * cover_meta 为假。没有谓词时区间函数不调后端，录进后端的调用与没有谓词时逐条
 * 相同。
 */

#include "d3d12_cmd_dispatch.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_bundle.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_root.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_root_signature.h"

/* 每维线程组数的上限：D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION
 * [SDK: um/d3d12.h]。 */
#define D3D12_CMD_DISPATCH_MAX_GROUPS 65535u

bool
d3d12_cmd_compute_check(const char *entry, const char *what,
                        struct d3d12_cmd_list *list,
                        struct d3d12_cmd_compute *out)
{
   struct d3d12_pipeline_root_signature pso_rsig;
   struct d3d12_root_signature_layout list_rsig;
   struct d3d12_root_state *state = d3d12_cmd_list_root_state_rw(list);
   struct d3d12_root_heaps *heaps = d3d12_cmd_list_root_heaps_rw(list);
   const void *pipeline;
   void *shader;

   if (state == NULL || heaps == NULL) {
      d3d12_log_once(entry, "compute root state",
                     "%s: command list %p: the compute root parameter state %p "
                     "or the shader visible heap state %p is not available, "
                     "the %s is skipped",
                     entry, (void *)list, (void *)state, (void *)heaps, what);
      return false;
   }

   /* 当前管线状态：没有设置，或存下的句柄不是建成的计算管线状态（两个只读
    * 查询都核对象头里的建成标记）时写原因、跳过。 */
   pipeline = d3d12_cmd_list_pipeline(list);
   if (pipeline == NULL) {
      d3d12_log_once(entry, "compute without pipeline state",
                     "%s: command list %p: no pipeline state is set, the %s "
                     "is skipped",
                     entry, (void *)list, what);
      return false;
   }
   shader = d3d12_pipeline_get_shader((const struct d3d12_pipeline *)pipeline);
   if (shader == NULL ||
       !d3d12_pipeline_get_root_signature((const struct d3d12_pipeline *)
                                             pipeline,
                                          &pso_rsig)) {
      d3d12_log_once(entry, "compute pipeline state not created",
                     "%s: command list %p: pipeline state %p is not a created "
                     "compute pipeline state, the %s is skipped",
                     entry, (void *)list, pipeline, what);
      return false;
   }

   /* 根签名摘要四项核对。列表没有根签名（设根签名之前派发）与四项有一项不符
    * 是两个原因，各写第一次。 */
   if (state->signature == NULL) {
      d3d12_log_once(entry, "compute without root signature",
                     "%s: command list %p: no root signature is set, the %s "
                     "is skipped",
                     entry, (void *)list, what);
      return false;
   }
   if (!d3d12_root_signature_matches_pipeline(state->signature, &pso_rsig,
                                              &list_rsig)) {
      d3d12_log_once(entry, "compute root signature mismatch",
                     "%s: command list %p: the root signature summary "
                     "(version=%u, parameters=%u, static samplers=%u, push "
                     "dwords=%u) does not match the pipeline state %p "
                     "(version=%u, parameters=%u, static samplers=%u, push "
                     "dwords=%u), the %s is skipped",
                     entry, (void *)list, list_rsig.version,
                     list_rsig.num_parameters, list_rsig.num_static_samplers,
                     list_rsig.push_constant_dwords, pipeline,
                     pso_rsig.version, pso_rsig.num_parameters,
                     pso_rsig.num_static_samplers,
                     pso_rsig.push_constant_dwords, what);
      return false;
   }

   out->pipeline = pipeline;
   out->shader = shader;
   out->state = state;
   out->heaps = heaps;
   return true;
}

bool
d3d12_cmd_compute_apply(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                        const char *what, struct d3d12_cmd_list *list,
                        struct d3d12_device *dev, void *cmdbuf,
                        const struct d3d12_cmd_compute *compute)
{
   HRESULT hr;

   /* 先上传根参数：堆代数、静态采样器集合与脏标记决定要不要绑定与推常量，都
    * 没有时这一次调用不接触后端。失败报列表错误（两份状态保持调用前的取值，
    * 下一次重新上传）。 */
   hr = d3d12_root_apply_compute(dev, compute->heaps, compute->state, cmdbuf);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "compute root upload failed",
                     "%s: command list %p: d3d12_root_apply_compute returned "
                     "HRESULT 0x%08lx, the %s is not recorded",
                     entry, (void *)list, (unsigned long)hr, what);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }

   /* 重绑：当前命令缓冲里绑着的不是这一份管线状态的编译结果时（第一次、换了
    * 管线状态，或内部计算着色器刚派过）绑编译结果，成功后记账。 */
   if (d3d12_cmd_list_compute_bound(list) == compute->pipeline)
      return true;
   if (dev->backend == NULL || dev->backend->cmd->cmd_bind_compute_shader == NULL) {
      d3d12_log_once(entry, "compute no shader bind backend",
                     "%s: command list %p: this build has no shader bind "
                     "backend, the %s is not recorded",
                     entry, (void *)list, what);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = dev->backend->cmd->cmd_bind_compute_shader(dev, cmdbuf, compute->shader);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "compute bind shader failed",
                     "%s: command list %p: backend cmd_bind_compute_shader "
                     "returned HRESULT 0x%08lx (pipeline state %p, shader %p), "
                     "the %s is not recorded",
                     entry, (void *)list, (unsigned long)hr, compute->pipeline,
                     compute->shader, what);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   d3d12_cmd_list_compute_bound_set(list, compute->pipeline);
   return true;
}

/* 派发的录命令部分：上传根参数、重绑着色器、录派发与写详细行。谓词区间由调用方
 * 的 d3d12_cmd_list_dispatch 按判定条件开与关；本函数不碰谓词，因此谓词不开时
 * 录进后端的调用。 */
static void
dispatch_record(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                struct d3d12_cmd_list *list, struct d3d12_device *dev,
                void *cmdbuf, const struct d3d12_cmd_compute *compute,
                UINT ThreadGroupCountX, UINT ThreadGroupCountY,
                UINT ThreadGroupCountZ)
{
   HRESULT hr;

   if (!d3d12_cmd_compute_apply(hCommandList, entry, "dispatch", list, dev,
                                cmdbuf, compute))
      return;

   if (dev->backend == NULL || dev->backend->cmd->cmd_dispatch == NULL) {
      D3D12_LOG_ONCE("no dispatch backend",
                     "%s: command list %p: this build has no dispatch backend, "
                     "the dispatch is not recorded",
                     entry, (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   hr = dev->backend->cmd->cmd_dispatch(dev, cmdbuf, ThreadGroupCountX,
                                   ThreadGroupCountY, ThreadGroupCountZ);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend dispatch failed",
                     "%s: command list %p: backend cmd_dispatch returned "
                     "HRESULT 0x%08lx (group counts %ux%ux%u), the dispatch is "
                     "not recorded",
                     entry, (void *)list, (unsigned long)hr,
                     (unsigned)ThreadGroupCountX, (unsigned)ThreadGroupCountY,
                     (unsigned)ThreadGroupCountZ);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }
   d3d12_log_verbose("%s: command list %p: dispatch %ux%ux%u recorded: "
                     "pipeline state %p, shader %p",
                     entry, (void *)list, (unsigned)ThreadGroupCountX,
                     (unsigned)ThreadGroupCountY, (unsigned)ThreadGroupCountZ,
                     compute->pipeline, compute->shader);
}

void APIENTRY
d3d12_cmd_list_dispatch(D3D12DDI_HCOMMANDLIST hCommandList,
                        UINT ThreadGroupCountX, UINT ThreadGroupCountY,
                        UINT ThreadGroupCountZ)
{
   static const char entry[] = "pfnDispatch";
   struct d3d12_device *dev;
   void *cmdbuf;
   struct d3d12_cmd_list *list;
   struct d3d12_cmd_compute compute;
   bool begun;

   list = d3d12_cmd_list_dispatch_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;
   /* Bundle：三维组数录成一个命令包，不在这里校验状态，重放时逐条核对。计算根
    * 签名与根参数由 Bundle 继承调用方的列表；计算管线状态不继承，要在 Bundle 里
    * 设（见 d3d12_cmd_bundle.h 的重放一节）。 */
   if (d3d12_cmd_bundle_record_dispatch(list, ThreadGroupCountX,
                                        ThreadGroupCountY, ThreadGroupCountZ))
      return;
   if (!d3d12_cmd_compute_check(entry, "dispatch", list, &compute))
      return;

   /* 维数：任一维为 0 什么也不做（不是错误）；任一维超过 65535 写原因、跳过。
    * 三个维数是 32 位无符号，与上限比较不会溢出。 */
   if (ThreadGroupCountX == 0 || ThreadGroupCountY == 0 ||
       ThreadGroupCountZ == 0) {
      d3d12_log_verbose("%s: command list %p: group counts %ux%ux%u contain a "
                        "zero, nothing recorded",
                        entry, (void *)list, (unsigned)ThreadGroupCountX,
                        (unsigned)ThreadGroupCountY,
                        (unsigned)ThreadGroupCountZ);
      return;
   }
   if (ThreadGroupCountX > D3D12_CMD_DISPATCH_MAX_GROUPS ||
       ThreadGroupCountY > D3D12_CMD_DISPATCH_MAX_GROUPS ||
       ThreadGroupCountZ > D3D12_CMD_DISPATCH_MAX_GROUPS) {
      D3D12_LOG_ONCE("dispatch group count over limit",
                     "%s: command list %p: group counts %ux%ux%u exceed the "
                     "per-dimension limit %u, the dispatch is skipped",
                     entry, (void *)list, (unsigned)ThreadGroupCountX,
                     (unsigned)ThreadGroupCountY, (unsigned)ThreadGroupCountZ,
                     (unsigned)D3D12_CMD_DISPATCH_MAX_GROUPS);
      return;
   }

   /* 谓词区间：参数核对完成之后开，录完派发之后关。cover_meta 假：派发不产生
    * meta 操作。没有谓词时两个区间函数都不调后端。 */
   begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, false);
   dispatch_record(hCommandList, entry, list, dev, cmdbuf, &compute,
                   ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ);
   d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
}
