/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-QRY-PRED
 */

/*
 * 谓词的实现（模块文档 rk3588gpu-win/docs/d3d12/queries-indirect/predication/）。
 *
 * pfnSetPredication（命令列表表下标 23）设与清列表的谓词。清除只清状态；设谓词
 * 照 vkd3d-proton 的做法用一个内部计算着色器把应用缓冲里的 64 位值按操作解析成
 * 32 位：4 字节的解析结果放在命令池的临时缓冲里，一条屏障（计算着色器写到条件
 * 渲染读）之后记为列表的谓词。解析录进命令缓冲，因此取值发生在 GPU 执行到这条
 * 命令时，应用之后改写原缓冲不影响已设的谓词。
 *
 * 两个区间函数（d3d12_cmd_predicate.h）给被预测的录制入口开与关谓词，区间里不
 * 结束入口之外开的渲染通道：入口一侧先取录制目标、处理 Bundle 并核完参数，本模
 * 块只把那份 32 位结果交给后端表的 cmd_set_predicate。谓词不开时区间函数不调后
 * 端，各入口录进命令缓冲的内容与没有谓词时逐条相同。
 *
 * 被谓词控制的范围照 D3D12 的名单（绘制、派发、间接执行、拷贝、清除与解析）；
 * ResolveQueryData、BeginQuery、EndQuery 与驱动的内部操作都在区间之外。
 *
 * 拒绝写对象、字段与取值：资源不是建出的缓冲、没有后端缓冲、偏移不对齐、偏移加
 * 8 字节越过资源的宽度、操作不是 0 或 1、地址加偏移回绕、命令池不提供临时缓冲、
 * 后端缺失与后端失败。参数不合法只写原因、忽略这一次调用，不进入出错态；后端
 * 缺失与失败按录制中的失败处理（进入出错态并经 pfnSetCommandListErrorCb 报一
 * 次）。
 */

#include "d3d12_cmd_predicate.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_internal_shader.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"

/* 谓词值是 64 位，偏移按 8 字节对齐。 */
#define D3D12_CMD_PREDICATE_BYTES 8u
#define D3D12_CMD_PREDICATE_ALIGN 8u

/* 解析结果的 4 字节与它在临时缓冲里的对齐。 */
#define D3D12_CMD_PREDICATE_RESULT_BYTES 4u
#define D3D12_CMD_PREDICATE_RESULT_ALIGN 4u

/* 最近一次解析请求，只供单测（模块文档 testing/unit-harness/）：驱动代码不读
 * 它。记录在每次解析成功之后覆盖。 */
static struct d3d12_cmd_predicate_resolve resolve_recorded;
static bool resolve_has_record;

bool
d3d12_cmd_predicate_resolve_for_test(
   struct d3d12_cmd_predicate_resolve *out_resolve)
{
   if (out_resolve == NULL || !resolve_has_record)
      return false;
   *out_resolve = resolve_recorded;
   return true;
}

/* 设谓词：解析结果与一条屏障。resource、desc、buffer 都已核对过，offset 已按 8
 * 字节对齐且 8 字节装得下。成功回真并置列表的谓词；失败写原因并按后端失败处
 * 理，列表原来的谓词不变。 */
static bool
predicate_record(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                 struct d3d12_cmd_list *list, struct d3d12_device *dev,
                 void *cmdbuf, const struct d3d12_resource *resource,
                 uint64_t width, uint64_t offset,
                 D3D12DDI_PREDICATION_OP operation)
{
   struct d3d12_cmd_predicate *predicate;
   struct d3d12_internal_predicate_push push;
   struct d3d12_cmd_pool *pool;
   void *scratch_buffer = NULL;
   uint64_t scratch_offset = 0;
   uint64_t scratch_address = 0;
   uint64_t source_address;
   uint64_t address;
   HRESULT hr;

   source_address = d3d12_resource_address(resource);
   /* 地址加偏移回绕：偏移大于地址到 2^64 的剩余距离时发生。 */
   if (offset > UINT64_MAX - source_address) {
      D3D12_LOG_ONCE("predicate source address overflow",
                     "%s: command list %p: predicate resource %p: address "
                     "0x%016llx plus AlignedBufferOffset=%llu overflows, "
                     "Operation=%u, the predicate is unchanged",
                     entry, (void *)list, (const void *)resource,
                     (unsigned long long)source_address,
                     (unsigned long long)offset, (unsigned)operation);
      return false;
   }
   address = source_address + offset;

   pool = d3d12_cmd_list_pool(list);
   if (pool == NULL) {
      D3D12_LOG_ONCE("predicate without a command pool",
                     "%s: command list %p: the list has no command pool, the "
                     "predicate cannot be resolved, the predicate is unchanged",
                     entry, (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = d3d12_cmd_pool_scratch(pool, D3D12_CMD_PREDICATE_RESULT_BYTES,
                               D3D12_CMD_PREDICATE_RESULT_ALIGN, &scratch_buffer,
                               &scratch_offset, &scratch_address);
   if (FAILED(hr) || scratch_buffer == NULL) {
      D3D12_LOG_ONCE("predicate scratch failed",
                     "%s: command list %p: command pool %p could not provide "
                     "the %u bytes of predicate result scratch (HRESULT "
                     "0x%08lx), the predicate is unchanged",
                     entry, (void *)list, (const void *)pool,
                     (unsigned)D3D12_CMD_PREDICATE_RESULT_BYTES,
                     (unsigned long)(FAILED(hr) ? hr : E_FAIL));
      d3d12_cmd_list_backend_failed(hCommandList, FAILED(hr) ? hr : E_FAIL);
      return false;
   }

   /* invert 0 对应 EQUAL_ZERO（缓冲为零时执行），非 0 对应 NOT_EQUAL_ZERO。 */
   push.src = address;
   push.dst = scratch_address;
   push.invert = (unsigned)operation ==
                       (unsigned)D3D12DDI_PREDICATION_OP_EQUAL_ZERO
                    ? 0u : 1u;
   push.pad = 0;
   hr = d3d12_internal_shader_dispatch_predicate_resolve(
      hCommandList, list, dev, cmdbuf, entry, &push);
   if (FAILED(hr))
      return false; /* 派发助手已经按后端失败报过列表错误。 */

   /* 解析结果写进临时缓冲，其后的条件渲染读它：屏障把着色器写接到条件渲染读。 */
   if (dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL) {
      D3D12_LOG_ONCE("predicate no barrier backend",
                     "%s: command list %p: this build has no barrier backend, "
                     "the predicate cannot be resolved, the predicate is "
                     "unchanged", entry, (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = dev->backend->cmd->cmd_barrier(
      dev, cmdbuf, D3D12_CMD_STAGE_COMPUTE_SHADER, D3D12_CMD_ACCESS_SHADER_WRITE,
      D3D12_CMD_STAGE_CONDITIONAL_RENDERING,
      D3D12_CMD_ACCESS_CONDITIONAL_RENDERING_READ);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("predicate barrier failed",
                     "%s: command list %p: backend cmd_barrier returned HRESULT "
                     "0x%08lx, the predicate is unchanged",
                     entry, (void *)list, (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }

   predicate = d3d12_cmd_list_predicate_rw(list);
   if (predicate == NULL)
      return false;
   predicate->active = true;
   predicate->buffer = scratch_buffer;
   predicate->offset = scratch_offset;

   /* 单测要核对推常量的三项；记录放在状态更新之后，与区间用同一份结果。 */
   resolve_recorded.src = push.src;
   resolve_recorded.dst = push.dst;
   resolve_recorded.invert = push.invert;
   resolve_recorded.buffer = scratch_buffer;
   resolve_recorded.offset = scratch_offset;
   resolve_has_record = true;

   d3d12_log_first(entry, "predicate set",
                   "%s: command list %p: predicate set: hResource=%p "
                   "AlignedBufferOffset=%llu Operation=%u, 32-bit result at "
                   "buffer %p offset=%llu, resource Width=%llu",
                   entry, (void *)list, (const void *)resource,
                   (unsigned long long)offset, (unsigned)operation,
                   scratch_buffer, (unsigned long long)scratch_offset,
                   (unsigned long long)width);
   return true;
}

void APIENTRY
d3d12_cmd_list_set_predication(D3D12DDI_HCOMMANDLIST hCommandList,
                               D3D12DDI_HRESOURCE hResource,
                               UINT64 AlignedBufferOffset,
                               D3D12DDI_PREDICATION_OP Operation)
{
   static const char entry[] = "pfnSetPredication";
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev;
   const struct d3d12_resource *resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   void *cmdbuf;
   void *backend_buffer;
   uint64_t width;

   /* 清除谓词：只清列表的状态。运行时每次复位计算列表都调用一次，因此只在详细
    * 开关下写一行；不结束开着的渲染通道、不录命令。 */
   if (hResource.pDrvPrivate == NULL) {
      list = d3d12_cmd_list_bind_target(hCommandList, entry);
      if (list == NULL)
         return;
      d3d12_cmd_list_predicate_clear(list);
      d3d12_log_verbose("%s: command list %p: predicate cleared (hResource=NULL "
                        "AlignedBufferOffset=%llu Operation=%u)",
                        entry, (void *)list,
                        (unsigned long long)AlignedBufferOffset,
                        (unsigned)Operation);
      return;
   }

   /* 设谓词要往命令缓冲里录解析与屏障：核录制态，结束开着的渲染通道并兑现待清。
    * 与 d3d12_cmd_list_recording_target 同一份解析，这里还要列表对象本身（状态与
    * 命令池的临时缓冲）。Bundle 在允许清单之外，这一层写原因拒绝（运行时本来也
    * 丢弃）。 */
   list = d3d12_cmd_list_dispatch_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;

   resource =
      (const struct d3d12_resource *)hResource.pDrvPrivate;
   if (!d3d12_resource_is_created(resource)) {
      D3D12_LOG_ONCE("predicate resource not created",
                     "%s: command list %p: hResource=%p is not a created "
                     "resource, AlignedBufferOffset=%llu Operation=%u, the "
                     "predicate is unchanged",
                     entry, (void *)list, hResource.pDrvPrivate,
                     (unsigned long long)AlignedBufferOffset,
                     (unsigned)Operation);
      return;
   }
   desc = d3d12_resource_desc(resource);
   if (desc == NULL || desc->ResourceType != D3D12DDI_RT_BUFFER) {
      D3D12_LOG_ONCE("predicate resource not a buffer",
                     "%s: command list %p: hResource=%p ResourceType=%u is not "
                     "BUFFER, AlignedBufferOffset=%llu Operation=%u, the "
                     "predicate is unchanged",
                     entry, (void *)list, hResource.pDrvPrivate,
                     desc == NULL ? 0u : (unsigned)desc->ResourceType,
                     (unsigned long long)AlignedBufferOffset,
                     (unsigned)Operation);
      return;
   }
   backend_buffer = d3d12_resource_backend_buffer(resource, NULL);
   if (backend_buffer == NULL) {
      D3D12_LOG_ONCE("predicate resource no backend buffer",
                     "%s: command list %p: hResource=%p has no backend buffer, "
                     "AlignedBufferOffset=%llu Operation=%u, the predicate is "
                     "unchanged",
                     entry, (void *)list, hResource.pDrvPrivate,
                     (unsigned long long)AlignedBufferOffset,
                     (unsigned)Operation);
      return;
   }
   width = desc->Width;

   if ((AlignedBufferOffset & (D3D12_CMD_PREDICATE_ALIGN - 1u)) != 0) {
      D3D12_LOG_ONCE("predicate offset unaligned",
                     "%s: command list %p: hResource=%p AlignedBufferOffset=%llu "
                     "is not 8-byte aligned, Operation=%u, the predicate is "
                     "unchanged",
                     entry, (void *)list, hResource.pDrvPrivate,
                     (unsigned long long)AlignedBufferOffset,
                     (unsigned)Operation);
      return;
   }
   /* 偏移 8 字节的取值区要在资源的 Width 之内；写成"宽度减偏移"的形式，偏移大于
    * 宽度与偏移加 8 回绕都由这一个判定覆盖。 */
   if (AlignedBufferOffset > width ||
       width - AlignedBufferOffset < D3D12_CMD_PREDICATE_BYTES) {
      D3D12_LOG_ONCE("predicate offset beyond width",
                     "%s: command list %p: hResource=%p AlignedBufferOffset=%llu "
                     "does not fit the %u bytes of the predicate in the resource "
                     "Width=%llu, Operation=%u, the predicate is unchanged",
                     entry, (void *)list, hResource.pDrvPrivate,
                     (unsigned long long)AlignedBufferOffset,
                     (unsigned)D3D12_CMD_PREDICATE_BYTES,
                     (unsigned long long)width, (unsigned)Operation);
      return;
   }
   if ((unsigned)Operation != (unsigned)D3D12DDI_PREDICATION_OP_EQUAL_ZERO &&
       (unsigned)Operation !=
          (unsigned)D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO) {
      D3D12_LOG_ONCE("predicate operation",
                     "%s: command list %p: hResource=%p Operation=%u is neither "
                     "EQUAL_ZERO (0) nor NOT_EQUAL_ZERO (1), "
                     "AlignedBufferOffset=%llu, the predicate is unchanged",
                     entry, (void *)list, hResource.pDrvPrivate,
                     (unsigned)Operation,
                     (unsigned long long)AlignedBufferOffset);
      return;
   }

   predicate_record(hCommandList, entry, list, dev, cmdbuf, resource, width,
                    AlignedBufferOffset, Operation);
}

bool
d3d12_cmd_predicate_begin(struct d3d12_cmd_list *list,
                          D3D12DDI_HCOMMANDLIST hCommandList,
                          struct d3d12_device *dev, void *cmdbuf,
                          bool cover_meta)
{
   const struct d3d12_cmd_predicate *predicate;
   HRESULT hr;

   /* Bundle 随调用方的谓词：Bundle 自己的状态里没有谓词，区间不开。 */
   if (list == NULL || d3d12_cmd_list_is_bundle(list))
      return false;
   predicate = d3d12_cmd_list_predicate(list);
   if (predicate == NULL || !predicate->active)
      return false;

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_set_predicate == NULL) {
      D3D12_LOG_ONCE("predicate begin no backend",
                     "d3d12_cmd_predicate_begin: command list %p: this build has "
                     "no command backend for setting a predicate, the commands "
                     "of this call are not predicated, report E_FAIL "
                     "(0x80004005)", (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = dev->backend->cmd->cmd_set_predicate(dev, cmdbuf, predicate->buffer,
                                        predicate->offset, cover_meta);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("predicate begin failed",
                     "d3d12_cmd_predicate_begin: command list %p: backend "
                     "cmd_set_predicate returned HRESULT 0x%08lx, the commands "
                     "of this call are not predicated", (void *)list,
                     (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   return true;
}

void
d3d12_cmd_predicate_end(D3D12DDI_HCOMMANDLIST hCommandList,
                        struct d3d12_device *dev, void *cmdbuf, bool begun)
{
   HRESULT hr;

   if (!begun)
      return;
   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_set_predicate == NULL) {
      D3D12_LOG_ONCE("predicate end no backend",
                     "d3d12_cmd_predicate_end: this build has no command backend "
                     "for clearing a predicate, report E_FAIL (0x80004005)");
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   hr = dev->backend->cmd->cmd_set_predicate(dev, cmdbuf, NULL, 0, false);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("predicate end failed",
                     "d3d12_cmd_predicate_end: backend cmd_set_predicate returned "
                     "HRESULT 0x%08lx, the predicate stays set", (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
   }
}

bool
d3d12_cmd_predicate_active(const struct d3d12_cmd_list *list)
{
   const struct d3d12_cmd_predicate *predicate =
      d3d12_cmd_list_predicate(list);

   return predicate != NULL && predicate->active;
}
