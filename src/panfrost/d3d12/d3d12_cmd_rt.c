/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-RT
 */

/*
 * 渲染目标绑定与两种清除的实现（模块文档 rk3588gpu-win/docs/d3d12/render-targets/
 * rt-binding/ 与 render-targets/clears/）。
 *
 * pfnOMSetRenderTargets（命令列表表下标 48）把颜色槽与深度模板槽的 CPU 句柄
 * 换成 RTV、DSV 的记录（d3d12_texture_view.h），经
 * d3d12_texture_target_record_read 按 RTV 或 DSV 类型核对后整份复制进命令列
 * 表持有的绑定快照（struct d3d12_cmd_rt_targets，d3d12_cmd_rt.h）。快照约
 * 520 字节，首次设渲染目标时按需堆分配：多数列表只做计算，不必每次建列表都
 * 付这一份；复位清内容不释放（d3d12_cmd_list.c），销毁时释放。只存快照，不
 * 经后端表、不写命令缓冲；渲染通道的推断与绘制从快照取附件。
 *
 * 句柄换算：RTsSingleHandleToDescriptorRange 为真时第 i 个颜色槽的句柄是首句
 * 柄加 i × 64（描述符增量，d3d12_descriptor_heap_rules.h），首句柄为 0 时每
 * 个槽都是 0（全部空槽）；为假时逐个取数组。句柄为 0 的槽位是空槽（D3D12 的
 * 解除绑定），不写原因；句柄不在对应类型的堆里写一行原因、该槽写成空记录。
 * 个数为 0 是解除全部颜色绑定，不是错误。
 *
 * 本入口不经命令列表一方的两个公共解析：设渲染目标只改绑定快照，下一次绘制
 * 按快照与当前附件的差别开合渲染通道，当前通道不受影响。按转换表核对录制态
 * 的先导是 d3d12_cmd_list_bind_target（与根参数十六项共用）；拒绝写对象、字段
 * 与取值，同一原因只写第一次、之后计数（tasks/process.md 第 4 节）。
 *
 * 显式渲染通道（pfnBeginRenderPass，d3d12_cmd_rpass.c）用同一份快照与同一个建
 * 法：它把上光栅的描述下标压成紧凑的句柄数组，交给
 * d3d12_cmd_rt_targets_fill（本入口改调它，行为与日志与改前相同）；通道结束时
 * 经 d3d12_cmd_rt_targets_clear 清空快照——规范里 RTV、DSV 不传播出通道
 * [参考: ext-src/DirectX-Specs/d3d/RenderPasses.md:180-186]。两者都从本文件导
 * 出，只有一处建法与一处清法。
 *
 * 两种清除（pfnClearRenderTargetView 下标 7、pfnClearDepthStencilView 下标 8）
 * 也写在本文件：清除是"清一个视图"，与设渲染目标共用视图记录与绑定快照。
 * 两项用 d3d12_cmd_list_draw_target 取设备与命令缓冲——不经两个公共解析，公共
 * 解析会结束开着的渲染通道，而清除要落在开着的通道里。整视图且视图不是开着
 * 的通道的附件时，清除记为待清（d3d12_cmd_pass.h），在下一个绑定了该视图的
 * 渲染通道里以 LOAD_OP_CLEAR 开；带矩形的清除与通道内清不变。规则见文件末尾
 * 的"两种清除"一节。
 *
 * 谓词区间：两种清除在 D3D12 的名单里，区间在参数核对之后、录清除之前开，录
 * 完关，cover_meta 为假（清除本身受条件渲染控制，meta 不另改加载方式）。谓词
 * 开着时的整视图清除不记待清、也不开 LOAD_OP_CLEAR 的小通道：改按覆盖整个视图
 * 的一个矩形录（LOAD 通道加通道内的 ClearAttachments）。没有谓词时区间函数不调
 * 后端，录进后端的调用与没有谓词时逐条相同。
 *
 * 丢弃（pfnDiscardResource 下标 9）同样写在本文件：带 ALLOW_RENDER_TARGET 或
 * ALLOW_DEPTH_STENCIL 的纹理的整子资源丢弃按清零处理——DDI 只给资源与子资源
 * 下标，本入口逐个子资源按"描述 → 视图参数 → 建视图参数 → 取视图"的写法从纹
 * 理对象的视图缓存造出该子资源的 RTV 或 DSV 视图（无类型资源在格式族里选第
 * 一个可作该类附件的有类型成员），交给两种清除共用的 rt_clear_record。放置的
 * RT、DS 纹理可能与别的资源共用内存（别名），PanVK 给它们选的布局可以是
 * AFBC，别名留下的旧字节当头部读会越界；清零一遍把头部写成有效，而丢弃之后
 * 内容本就未定义，清成 0 符合规则。带矩形的丢弃不是整子资源、其它资源不是可
 * 清附件：都什么也不录，只写详细行。
 *
 * 采样器反馈图的丢弃按整张清零处理：私有 R32G32_UINT 图像按 0 级 mip、全部层
 * 清为 (0, 0)，子资源范围与矩形不参与（放置的反馈图可以用清除或丢弃命令变成
 * "已清除"）。D3D12 的丢弃不允许在渲染通道内调用，开着的通道通常已经结束；
 * 如果本驱动的通道还开着，先结束再录，因为 vkCmdClearColorImage 只能在渲染
 * 通道之外调用。
 */

#include "d3d12_cmd_rt.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_descriptor_heap_rules.h"
#include "d3d12_device.h"
#include "d3d12_draw_rules.h"
#include "d3d12_format.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_texture.h"
#include "d3d12_texture_rules.h"
#include "d3d12_texture_view_rules.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* 描述符增量：单句柄范围里相邻两个槽的句柄差（d3d12_descriptor_heap_rules.h
 * 的常量，这里按编译期断言核对）。 */
_Static_assert(D3D12_DESCRIPTOR_INCREMENT_BYTES == 64u,
               "the descriptor increment is 64 bytes");

/* 取绑定快照，还没有时分配（按需：多数列表只做计算，不必每次建列表都付这
 * 一份）。分配失败写一行原因、回空，这一次调用不改快照。 */
static struct d3d12_cmd_rt_targets *
rt_targets_allocate(struct d3d12_cmd_list *list, const char *entry)
{
   struct d3d12_cmd_rt_targets *targets =
      d3d12_cmd_list_rt_targets_rw(list);

   if (targets != NULL)
      return targets;
   targets = calloc(1, sizeof(*targets));
   if (targets == NULL) {
      D3D12_LOG_ONCE("render targets snapshot alloc",
                     "%s: command list %p: the %llu-byte binding snapshot "
                     "could not be allocated, the call is ignored",
                     entry, (void *)list,
                     (unsigned long long)sizeof(struct d3d12_cmd_rt_targets));
      return NULL;
   }
   d3d12_cmd_list_rt_targets_set(list, targets);
   return targets;
}

bool
d3d12_cmd_rt_targets_fill(struct d3d12_cmd_list *list, const char *entry,
                          UINT count,
                          const D3D12DDI_CPU_DESCRIPTOR_HANDLE *color_handles,
                          BOOL single_handle_range,
                          const D3D12DDI_CPU_DESCRIPTOR_HANDLE *depth_stencil_handle)
{
   struct d3d12_cmd_rt_targets *targets = rt_targets_allocate(list, entry);
   UINT i;

   if (targets == NULL)
      return false;

   /* 整个快照清零后重写：没有写到的槽与深度模板槽保持全零（空槽）。 */
   memset(targets, 0, sizeof(*targets));
   targets->rt_count = count;

   for (i = 0; i < count; i++) {
      D3D12DDI_CPU_DESCRIPTOR_HANDLE handle;

      if (single_handle_range) {
         /* 单句柄范围：第 i 个槽是首句柄加 i × 64。首句柄为 0 时每个槽都是
          * 0，全部按空槽处理，不写原因——真配 0 句柄数组是合法输入，按
          * i × 64 换算出来的非 0 值不是句柄，按句柄核对会读到近空指针。 */
         handle.ptr = color_handles[0].ptr != 0
                         ? color_handles[0].ptr + (SIZE_T)i * 64u
                         : 0;
      } else {
         handle = color_handles[i];
      }

      if (handle.ptr == 0)
         continue; /* 空槽：记录保持全零 */
      if (!d3d12_texture_target_record_read(
             handle, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, &targets->rt[i])) {
         D3D12_LOG_ONCE("render target handle heap",
                        "%s: command list %p: render target %u: handle %p is "
                        "not in a RTV heap, the slot is written empty",
                        entry, (void *)list, (unsigned)i,
                        (void *)(uintptr_t)handle.ptr);
      }
   }

   if (depth_stencil_handle != NULL && depth_stencil_handle->ptr != 0) {
      if (!d3d12_texture_target_record_read(
             *depth_stencil_handle, D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV,
             &targets->dsv)) {
         D3D12_LOG_ONCE("depth stencil handle heap",
                        "%s: command list %p: pDepthStencil: handle %p is not "
                        "in a DSV heap, the depth stencil view is written "
                        "empty",
                        entry, (void *)list,
                        (void *)(uintptr_t)depth_stencil_handle->ptr);
      } else {
         targets->has_dsv = true;
      }
   }

   d3d12_log_verbose("%s: command list %p: render targets bound: count=%u, "
                     "single handle range=%d, depth stencil=%d",
                     entry, (void *)list, (unsigned)count,
                     (int)(single_handle_range != 0),
                     (int)targets->has_dsv);
   return true;
}

void
d3d12_cmd_rt_targets_clear(struct d3d12_cmd_list *list)
{
   struct d3d12_cmd_rt_targets *targets = d3d12_cmd_list_rt_targets_rw(list);

   if (targets != NULL)
      memset(targets, 0, sizeof(*targets));
}

void APIENTRY
d3d12_cmd_list_om_set_render_targets(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT NumRenderTargetDescriptors,
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pRenderTargetDescriptors,
   BOOL RTsSingleHandleToDescriptorRange,
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pDepthStencilDescriptor)
{
   const char *entry = "pfnOMSetRenderTargets";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);
   UINT count = NumRenderTargetDescriptors;

   if (list == NULL)
      return;

   /* 个数大于 0 而数组为空是参数无效：写一行原因，这一次调用不改快照。 */
   if (count > 0 && pRenderTargetDescriptors == NULL) {
      D3D12_LOG_ONCE("render targets null array",
                     "%s: command list %p: invalid argument: "
                     "pRenderTargetDescriptors is NULL but "
                     "NumRenderTargetDescriptors=%u, the call is ignored",
                     entry, (void *)list, (unsigned)count);
      return;
   }

   /* 个数超过 8 写一行原因，只存前 8 个：快照只有 8 个颜色槽，运行时在 D3D12
    * 的上限（8）之内调用，超出是调用方的编程错误。 */
   if (count > D3D12_CMD_RT_MAX_RENDER_TARGETS) {
      D3D12_LOG_ONCE("render targets over limit",
                     "%s: command list %p: NumRenderTargetDescriptors=%u "
                     "exceeds the limit %u, the slots above %u are ignored",
                     entry, (void *)list, (unsigned)count,
                     (unsigned)D3D12_CMD_RT_MAX_RENDER_TARGETS,
                     (unsigned)D3D12_CMD_RT_MAX_RENDER_TARGETS);
      count = D3D12_CMD_RT_MAX_RENDER_TARGETS;
   }

   /* 整个快照清零后重写：个数为 0 且没有深度模板句柄的调用把全部绑定解除。 */
   d3d12_cmd_rt_targets_fill(list, entry, count, pRenderTargetDescriptors,
                             RTsSingleHandleToDescriptorRange,
                             pDepthStencilDescriptor);
}

/* ---- 两种清除（D12-RT-CLEAR） ---------------------------------------------- */

/* 把换算出的清除值按类别按位复制进四个 32 位字。后端表的清除值字段是
 * float[4]：整数类别按位存放，换算侧（d3d12_draw_panvk.c）按位复制进
 * VkClearColorValue，写回的位与 D3D12 的逐位复制相同。参数指针由调用方保证
 * 非空。 */
static void
rt_clear_value_bits(const struct d3d12_draw_clear_value *value, float out[4])
{
   switch (value->cls) {
   case D3D12_DRAW_CLEAR_UINT:
      memcpy(out, value->v.u32, sizeof(value->v.u32));
      break;
   case D3D12_DRAW_CLEAR_SINT:
      memcpy(out, value->v.i32, sizeof(value->v.i32));
      break;
   default:
      memcpy(out, value->v.f32, sizeof(value->v.f32));
      break;
   }
}

/* 把 D3D12 的矩形数组按该 mip 尺寸求交，得到非空的清除矩形。NumRects 为 0
 * 表示整视图：*out_rects 回空、*out_count 回 0，调用方按整视图处理。矩形数
 * 没有上限，数组按 NumRects 条在堆上分配；分配失败写一行原因、回假。全部矩形
 * 求交后为空时回真、*out_count 回 0：调用方跳过这一次清除（空矩形没有要清的
 * 区域）。成功时 *out_rects 由调用方 free。 */
static bool
rt_clear_clip_rects(const char *entry, struct d3d12_cmd_list *list,
                    UINT NumRects, const D3D12DDI_RECT *pRects,
                    uint32_t width, uint32_t height, uint32_t layer_count,
                    struct d3d12_draw_clear_rect **out_rects,
                    uint32_t *out_count)
{
   struct d3d12_draw_clear_rect *rects;
   uint32_t count = 0;
   UINT i;

   *out_rects = NULL;
   *out_count = 0;
   if (NumRects == 0)
      return true;

   if (pRects == NULL) {
      d3d12_log_once(entry, "clear rects null array",
                     "%s: command list %p: invalid argument: pRects is NULL "
                     "but NumRects=%u, the call is ignored",
                     entry, (void *)list, (unsigned)NumRects);
      return false;
   }

   /* 字节数按 64 位算：NumRects 是 32 位无符号，乘上每条的大小在 32 位平台上
    * 会溢出。 */
   if ((uint64_t)NumRects * (uint64_t)sizeof(*rects) > (uint64_t)SIZE_MAX) {
      d3d12_log_once(entry, "clear rects over limit",
                     "%s: command list %p: NumRects=%u is too large for a "
                     "clear rect array, the call is ignored",
                     entry, (void *)list, (unsigned)NumRects);
      return false;
   }
   rects = malloc((size_t)NumRects * sizeof(*rects));
   if (rects == NULL) {
      d3d12_log_once(entry, "clear rects alloc failed",
                     "%s: command list %p: cannot allocate %u clear rect(s), "
                     "the call is ignored",
                     entry, (void *)list, (unsigned)NumRects);
      return false;
   }

   for (i = 0; i < NumRects; i++) {
      struct d3d12_draw_clear_rect clipped;

      if (d3d12_draw_clear_rect_clip(&pRects[i], width, height, layer_count,
                                     &clipped))
         rects[count++] = clipped;
   }

   *out_rects = rects;
   *out_count = count;
   return true;
}

/* 开一个只含一个附件的小通道（清除用）：渲染参数由调用方按要清的面填好，
 * binding 是只含该视图的一份绑定快照。成功后把通道状态记成开着、快照记成
 * binding——与命令缓冲一致，结束失败时关闭的收尾还能再结束一次。开失败按后端
 * 失败处理并回假（通道保持已关，快照已清内容）。 */
static bool
rt_clear_begin_pass(const char *entry, struct d3d12_cmd_pass *pass,
                    D3D12DDI_HCOMMANDLIST hCommandList,
                    struct d3d12_device *dev, void *cmdbuf,
                    const struct d3d12_draw_render_params *params,
                    const struct d3d12_cmd_rt_targets *binding)
{
   HRESULT hr;

   if (pass == NULL)
      return false;

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_begin_rendering == NULL) {
      d3d12_log_once(entry, "clear no begin rendering backend",
                     "%s: this build has no command backend, the clear "
                     "rendering pass on command list %p is not opened, report "
                     "E_FAIL (0x80004005)",
                     entry, hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }

   if (pass->binding == NULL) {
      pass->binding = (struct d3d12_cmd_rt_targets *)
         calloc(1, sizeof(*pass->binding));
      if (pass->binding == NULL) {
         d3d12_log_once(entry, "clear pass snapshot alloc failed",
                        "%s: command list %p: cannot allocate the %u-byte "
                        "attachment snapshot, the clear is not recorded",
                        entry, hCommandList.pDrvPrivate,
                        (unsigned)sizeof(*pass->binding));
         return false;
      }
   } else {
      memset(pass->binding, 0, sizeof(*pass->binding));
   }

   hr = dev->backend->cmd->cmd_begin_rendering(dev, cmdbuf, params);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "clear begin rendering backend failed",
                     "%s: command list %p: backend cmd_begin_rendering "
                     "returned HRESULT 0x%08lx, the clear is not recorded",
                     entry, hCommandList.pDrvPrivate, (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }

   *pass->binding = *binding;
   pass->open = true;
   /* 清除的小通道是单视图（视图掩码 0）：D3D12 的清除覆盖视图的全部数组层，
    * 多视图通道里清不全会漏层（rt_clear_record 先结束多视图通道）。 */
   pass->view_mask = 0;
   d3d12_log_verbose("%s: command list %p: clear rendering pass opened: "
                     "color slots %u, depth %d, stencil %d, area %ux%u, "
                     "layers %u",
                     entry, hCommandList.pDrvPrivate, params->color_count,
                     (int)params->depth.attach, (int)params->stencil.attach,
                     params->area_width, params->area_height,
                     params->layer_count);
   return true;
}

/* 通道内按矩形清附件：后端缺失与后端失败按后端失败处理并回假。 */
static bool
rt_clear_attachments(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                     struct d3d12_device *dev, void *cmdbuf, uint32_t count,
                     const struct d3d12_draw_clear_attachment *attachments,
                     uint32_t rect_count,
                     const struct d3d12_draw_clear_rect *rects)
{
   HRESULT hr;

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_clear_attachments == NULL) {
      d3d12_log_once(entry, "clear no clear attachments backend",
                     "%s: this build has no command backend, the clear on "
                     "command list %p is not recorded, report E_FAIL "
                     "(0x80004005)",
                     entry, hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }

   hr = dev->backend->cmd->cmd_clear_attachments(dev, cmdbuf, count, attachments,
                                            rect_count, rects);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "clear attachments backend failed",
                     "%s: command list %p: backend cmd_clear_attachments "
                     "returned HRESULT 0x%08lx, the clear is not recorded",
                     entry, hCommandList.pDrvPrivate, (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   return true;
}

/* 两种清除共用的录制流程。调用方已核对视图记录（rec）并算出要清的面：
 * attachment 是通道内清的附件描述（面与清除值已填，颜色附件下标由本函数按
 * bound_slot 写），params 是只含该视图的小通道的渲染参数（附件、清除值、
 * 区域与层数已填，加载一律按 CLEAR 填好，带矩形时由本函数改成 LOAD），binding
 * 是只含该视图的绑定快照。bound_slot 是该视图在开着的通道里的颜色附件下标
 * （DSV 填 0），不是开着的通道的附件时填 UINT32_MAX。is_dsv 只选日志行的
 * 写法。
 *
 * 流程：矩形按该 mip 尺寸求交（全部为空时什么也不录）；视图是开着的通道的
 * 附件时通道内清（整视图补一个整幅矩形，vkCmdClearAttachments 至少要一条；
 * 通道开着时表里没有与它的附件重叠的待清：推迟时重叠先结束通道，开通道时重
 * 叠的项已并入或兑现）；否则先兑现与该视图重叠、面有交集的待清
 * （d3d12_cmd_pass_flush_overlapping），再结束开着的通道，开一个只含该视图的
 * 小通道——整视图用 LOAD_OP_CLEAR，
 * 带矩形用 LOAD 加通道内清——随即结束。任一步后端失败按后端失败处理并停下；
 * 小通道里清除失败时仍结束通道，命令缓冲里的通道不能留着。 */
static void
rt_clear_record(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                struct d3d12_cmd_list *list, struct d3d12_device *dev,
                void *cmdbuf, const struct d3d12_texture_target_record *rec,
                bool is_dsv, uint32_t bound_slot,
                struct d3d12_draw_clear_attachment *attachment,
                struct d3d12_draw_render_params *params,
                const struct d3d12_cmd_rt_targets *binding, UINT NumRects,
                const D3D12DDI_RECT *pRects)
{
   struct d3d12_draw_clear_rect *rects = NULL;
   uint32_t rect_count = 0;
   struct d3d12_cmd_pass *pass = d3d12_cmd_list_pass_rw(list);
   bool whole;

   /* 开着的通道是多视图通道（视图掩码非 0，视图实例化的绘制开的）时按"视图不在
    * 开着的通道里"处理：Vulkan 在多视图通道里清附件只清 viewMask 选中的视图，
    * 而 D3D12 的清除覆盖视图的全部数组层。整视图因此改记待清（兑现的小通道掩
    * 码 0），带矩形的走下面的"先结束通道再开掩码 0 的小通道"。 */
   if (pass != NULL && pass->open && pass->view_mask != 0) {
      d3d12_log_verbose("%s: command list %p: the open rendering pass is a "
                        "multiview pass (view mask 0x%08x), the clear is "
                        "recorded outside it",
                        entry, (void *)list, (unsigned)pass->view_mask);
      bound_slot = UINT32_MAX;
   }

   if (!rt_clear_clip_rects(entry, list, NumRects, pRects, rec->width,
                            rec->height, rec->layer_count, &rects,
                            &rect_count))
      return;
   if (NumRects > 0 && rect_count == 0) {
      d3d12_log_verbose("%s: command list %p: all %u clear rect(s) are empty "
                        "after clipping to the %ux%u mip, nothing recorded",
                        entry, (void *)list, (unsigned)NumRects, rec->width,
                        rec->height);
      free(rects);
      return;
   }
   whole = rect_count == 0;

   /* 谓词开着时的整视图清除不记待清、也不开 LOAD_OP_CLEAR 的小通道：被跳过时
    * 通道末会把目的里未定义的内容写回，改按"覆盖整个视图的一个矩形"处理，走
    * LOAD 通道加通道内的 ClearAttachments（后者本身受条件渲染控制）。 */
   if (whole && d3d12_cmd_predicate_active(list)) {
      struct d3d12_draw_clear_rect *one_rect;

      one_rect = calloc(1, sizeof(*one_rect));
      if (one_rect == NULL) {
         D3D12_LOG_ONCE("whole view clear rect alloc",
                        "%s: command list %p: cannot allocate the whole-view "
                        "rect for the predicated clear of view %p (%ux%u, "
                        "layers %u), the clear is skipped",
                        entry, (void *)list, (void *)(uintptr_t)rec->view,
                        rec->width, rec->height, rec->layer_count);
         free(rects);
         return;
      }
      one_rect->x = 0;
      one_rect->y = 0;
      one_rect->width = rec->width;
      one_rect->height = rec->height;
      one_rect->base_layer = 0;
      one_rect->layer_count = rec->layer_count;
      free(rects);
      rects = one_rect;
      rect_count = 1;
      whole = false;
   }

   /* 整视图、视图不是开着的通道的附件：记为待清，在下一个绑定了该视图的
    * 通道里按 LOAD_OP_CLEAR 开（d3d12_cmd_pass.h 的待清表）；经公共解析的命令
    * 与关闭之前兑现。待清表分配失败时照旧立刻开小通道。 */
   if (whole && bound_slot == UINT32_MAX) {
      struct d3d12_cmd_pass_clear pending;

      memset(&pending, 0, sizeof(pending));
      pending.rec = *rec;
      pending.is_dsv = is_dsv;
      pending.aspects = attachment->aspects;
      memcpy(pending.color, attachment->color, sizeof(pending.color));
      pending.depth = attachment->depth;
      pending.stencil = attachment->stencil;
      if (d3d12_cmd_pass_defer_clear(pass, hCommandList, dev, cmdbuf,
                                     &pending)) {
         d3d12_log_verbose("%s: command list %p: whole-view clear of view %p "
                           "(%ux%u, layers %u, aspects 0x%x) deferred",
                           entry, (void *)list, (void *)(uintptr_t)rec->view,
                           rec->width, rec->height, rec->layer_count,
                           (unsigned)attachment->aspects);
         free(rects);
         return;
      }
   }

   if (bound_slot != UINT32_MAX) {
      struct d3d12_draw_clear_rect whole_rect;
      const struct d3d12_draw_clear_rect *use_rects = rects;
      uint32_t use_count = rect_count;

      if (use_count == 0) {
         whole_rect = (struct d3d12_draw_clear_rect){ 0, 0, rec->width,
                                                      rec->height, 0,
                                                      rec->layer_count };
         use_rects = &whole_rect;
         use_count = 1;
      }
      attachment->color_attachment = bound_slot;
      if (rt_clear_attachments(entry, hCommandList, dev, cmdbuf, 1, attachment,
                               use_count, use_rects)) {
         if (is_dsv)
            d3d12_log_verbose("%s: command list %p: depth stencil view cleared "
                              "in the open rendering pass: aspects 0x%x, %u "
                              "rect(s)",
                              entry, (void *)list,
                              (unsigned)attachment->aspects, use_count);
         else
            d3d12_log_verbose("%s: command list %p: render target slot %u "
                              "cleared in the open rendering pass: %u rect(s)",
                              entry, (void *)list, bound_slot, use_count);
      }
      free(rects);
      return;
   }

   /* 立即执行的清除之前先兑现与它子资源重叠、面有交集的待清：命令列表里的操
    * 作按录制次序生效，先录的整视图清除要落在这次清除之前，否则它在后面兑现
    * 时会盖掉这次的矩形。不重叠的待清留在表里。兑现失败（后端失败，列表已进
    * 出错态）不再录这次清除。 */
   if (!d3d12_cmd_pass_flush_overlapping(pass, hCommandList, dev, cmdbuf, entry,
                                         rec, attachment->aspects)) {
      free(rects);
      return;
   }

   /* 通道开着但不是附件：先结束（结束失败按后端失败处理，列表已进出错态）。 */
   if (pass != NULL && pass->open &&
       !d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf)) {
      free(rects);
      return;
   }

   if (!whole) {
      params->color[0].load_op = D3D12_DRAW_LOAD_OP_LOAD;
      params->depth.load_op = D3D12_DRAW_LOAD_OP_LOAD;
      params->stencil.load_op = D3D12_DRAW_LOAD_OP_LOAD;
   }
   if (!rt_clear_begin_pass(entry, pass, hCommandList, dev, cmdbuf, params,
                            binding)) {
      free(rects);
      return;
   }
   if (!whole) {
      attachment->color_attachment = 0;
      if (!rt_clear_attachments(entry, hCommandList, dev, cmdbuf, 1,
                                attachment, rect_count, rects)) {
         d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf);
         free(rects);
         return;
      }
   }
   d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf);
   if (is_dsv)
      d3d12_log_verbose("%s: command list %p: depth stencil view %ux%u cleared "
                        "with a single-attachment pass: aspects 0x%x, %u "
                        "rect(s), load %s",
                        entry, (void *)list, rec->width, rec->height,
                        (unsigned)attachment->aspects, rect_count,
                        whole ? "clear" : "load");
   else
      d3d12_log_verbose("%s: command list %p: render target %ux%u cleared "
                        "with a single-attachment pass: %u rect(s), load %s",
                        entry, (void *)list, rec->width, rec->height,
                        rect_count, whole ? "clear" : "load");
   free(rects);
}

void APIENTRY
d3d12_cmd_list_clear_render_target_view(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, const FLOAT ColorRGBA[4],
   UINT NumRects, const D3D12DDI_RECT *pRects)
{
   const char *entry = "pfnClearRenderTargetView";
   struct d3d12_device *dev = NULL;
   void *cmdbuf = NULL;
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_draw_target(hCommandList, entry, &dev, &cmdbuf);
   struct d3d12_texture_target_record rec;
   struct d3d12_draw_clear_value value;
   struct d3d12_draw_clear_attachment attachment;
   struct d3d12_draw_render_params params;
   struct d3d12_cmd_rt_targets binding;
   struct d3d12_cmd_pass *pass;
   uint32_t slot = UINT32_MAX;
   bool begun;
   unsigned i;

   if (list == NULL)
      return;
   if (ColorRGBA == NULL) {
      d3d12_log_once(entry, "clear color null value",
                     "%s: command list %p: invalid argument: ColorRGBA is "
                     "NULL, the call is ignored",
                     entry, (void *)list);
      return;
   }
   if (ViewCPUHandle.ptr == 0) {
      d3d12_log_once(entry, "clear color null handle",
                     "%s: command list %p: invalid argument: the render target "
                     "handle is 0, the call is ignored",
                     entry, (void *)list);
      return;
   }
   if (!d3d12_texture_target_record_read(ViewCPUHandle,
                                         D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV,
                                         &rec)) {
      d3d12_log_once(entry, "clear color handle heap",
                     "%s: command list %p: render target handle %p is not in a "
                     "RTV heap, the call is ignored",
                     entry, (void *)list,
                     (void *)(uintptr_t)ViewCPUHandle.ptr);
      return;
   }
   /* 记录全零是写入方写下的空视图（建视图时资源为空）：没有可清的附件。 */
   if (rec.view == 0) {
      d3d12_log_once(entry, "clear color empty record",
                     "%s: command list %p: render target handle %p: the view "
                     "record is empty, the call is ignored",
                     entry, (void *)list,
                     (void *)(uintptr_t)ViewCPUHandle.ptr);
      return;
   }
   /* 颜色按 RTV 格式的数值类别换算：浮点、UNORM、SNORM 交浮点原值，UINT、SINT
    * 按每通道位宽钳位（d3d12_draw_rules.h）。深度模板格式与压缩格式换不出。 */
   if (!d3d12_draw_clear_color((DXGI_FORMAT)rec.format, ColorRGBA, &value)) {
      d3d12_log_once(entry, "clear color format",
                     "%s: command list %p: render target format %u is not an "
                     "uncompressed color format, the call is ignored",
                     entry, (void *)list, (unsigned)rec.format);
      return;
   }

   /* 视图是开着的通道的附件时，附件下标取该视图在绑定快照里的槽位。 */
   pass = d3d12_cmd_list_pass_rw(list);
   if (pass != NULL && pass->open && pass->binding != NULL) {
      for (i = 0; i < pass->binding->rt_count; i++) {
         if (pass->binding->rt[i].view == rec.view) {
            slot = i;
            break;
         }
      }
   }

   memset(&attachment, 0, sizeof(attachment));
   attachment.aspects = D3D12_IMAGE_ASPECT_COLOR;
   rt_clear_value_bits(&value, attachment.color);

   memset(&params, 0, sizeof(params));
   params.color_count = 1;
   params.color[0].view = (void *)(uintptr_t)rec.view;
   params.color[0].load_op = D3D12_DRAW_LOAD_OP_CLEAR;
   rt_clear_value_bits(&value, params.color[0].clear_value);
   params.area_width = rec.width;
   params.area_height = rec.height;
   params.layer_count = rec.layer_count;

   memset(&binding, 0, sizeof(binding));
   binding.rt_count = 1;
   binding.rt[0] = rec;

   /* 谓词区间：参数核对之后开、录完清除之后关。cover_meta 假：清除本身是
    * ClearAttachments 或通道的加载方式，不经 meta 的额外操作。 */
   begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, false);
   rt_clear_record(entry, hCommandList, list, dev, cmdbuf, &rec, false, slot,
                   &attachment, &params, &binding, NumRects, pRects);
   d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
}

void APIENTRY
d3d12_cmd_list_clear_depth_stencil_view(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, UINT ClearFlags, FLOAT Depth,
   UINT8 Stencil, UINT NumRects, const D3D12DDI_RECT *pRects)
{
   const char *entry = "pfnClearDepthStencilView";
   struct d3d12_device *dev = NULL;
   void *cmdbuf = NULL;
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_draw_target(hCommandList, entry, &dev, &cmdbuf);
   struct d3d12_texture_target_record rec;
   struct d3d12_draw_clear_ds_plan plan;
   struct d3d12_draw_clear_attachment attachment;
   struct d3d12_draw_render_params params;
   struct d3d12_cmd_rt_targets binding;
   struct d3d12_cmd_pass *pass;
   uint32_t aspects;
   bool bound;
   bool begun;

   if (list == NULL)
      return;
   if (ViewCPUHandle.ptr == 0) {
      d3d12_log_once(entry, "clear depth stencil null handle",
                     "%s: command list %p: invalid argument: the depth stencil "
                     "handle is 0, the call is ignored",
                     entry, (void *)list);
      return;
   }
   if (!d3d12_texture_target_record_read(ViewCPUHandle,
                                         D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV,
                                         &rec)) {
      d3d12_log_once(entry, "clear depth stencil handle heap",
                     "%s: command list %p: depth stencil handle %p is not in a "
                     "DSV heap, the call is ignored",
                     entry, (void *)list,
                     (void *)(uintptr_t)ViewCPUHandle.ptr);
      return;
   }
   /* 记录全零是写入方写下的空视图（建视图时资源为空）：没有可清的附件。 */
   if (rec.view == 0) {
      d3d12_log_once(entry, "clear depth stencil empty record",
                     "%s: command list %p: depth stencil handle %p: the view "
                     "record is empty, the call is ignored",
                     entry, (void *)list,
                     (void *)(uintptr_t)ViewCPUHandle.ptr);
      return;
   }

   /* 标志 1 清深度、2 清模板，其它位无效；格式没有模板平面时不编造模板面；
    * DSV 的只读标志盖住要清的面时这一面跳过。 */
   plan = d3d12_draw_clear_ds_plan(
      ClearFlags, d3d12_format_plane_count((DXGI_FORMAT)rec.format), rec.flags);
   if (plan.invalid_flags) {
      d3d12_log_once(entry, "clear depth stencil flags",
                     "%s: command list %p: invalid argument: ClearFlags=0x%08x "
                     "has bits outside the depth (0x1) and stencil (0x2) flags, "
                     "the call is ignored",
                     entry, (void *)list, (unsigned)ClearFlags);
      return;
   }
   if (plan.no_face) {
      d3d12_log_once(entry, "clear depth stencil no face",
                     "%s: command list %p: invalid argument: ClearFlags=0x%08x "
                     "asks for no face, the call is ignored",
                     entry, (void *)list, (unsigned)ClearFlags);
      return;
   }
   if (plan.stencil_absent) {
      d3d12_log_once(entry, "clear depth stencil no stencil plane",
                     "%s: command list %p: ClearFlags=0x%08x asks for the "
                     "stencil face but the depth stencil format %u has no "
                     "stencil plane, the stencil face is skipped",
                     entry, (void *)list, (unsigned)ClearFlags,
                     (unsigned)rec.format);
   }
   if (plan.depth_read_only) {
      d3d12_log_once(entry, "clear depth read only",
                     "%s: command list %p: ClearFlags=0x%08x asks for the "
                     "depth face but the depth stencil view is read-only on "
                     "depth (flags 0x%08x), the depth face is skipped",
                     entry, (void *)list, (unsigned)ClearFlags,
                     (unsigned)rec.flags);
   }
   if (plan.stencil_read_only) {
      d3d12_log_once(entry, "clear stencil read only",
                     "%s: command list %p: ClearFlags=0x%08x asks for the "
                     "stencil face but the depth stencil view is read-only on "
                     "stencil (flags 0x%08x), the stencil face is skipped",
                     entry, (void *)list, (unsigned)ClearFlags,
                     (unsigned)rec.flags);
   }
   if (!plan.depth && !plan.stencil)
      return;

   aspects = (plan.depth ? D3D12_IMAGE_ASPECT_DEPTH : 0u) |
             (plan.stencil ? D3D12_IMAGE_ASPECT_STENCIL : 0u);


   /* 视图是开着的通道的深度模板附件时通道内清。 */
   pass = d3d12_cmd_list_pass_rw(list);
   bound = pass != NULL && pass->open && pass->binding != NULL &&
           pass->binding->has_dsv && pass->binding->dsv.view == rec.view;

   memset(&attachment, 0, sizeof(attachment));
   attachment.aspects = aspects;
   attachment.depth = Depth;
   attachment.stencil = (uint32_t)Stencil;

   memset(&params, 0, sizeof(params));
   params.depth_stencil_view = (void *)(uintptr_t)rec.view;
   params.depth.attach = plan.depth;
   params.depth.read_only =
      (rec.flags & (unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH) != 0;
   params.depth.load_op = D3D12_DRAW_LOAD_OP_CLEAR;
   params.depth.clear_depth = Depth;
   params.stencil.attach = plan.stencil;
   params.stencil.read_only =
      (rec.flags & (unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL) != 0;
   params.stencil.load_op = D3D12_DRAW_LOAD_OP_CLEAR;
   params.stencil.clear_stencil = (uint32_t)Stencil;
   params.area_width = rec.width;
   params.area_height = rec.height;
   params.layer_count = rec.layer_count;

   memset(&binding, 0, sizeof(binding));
   binding.has_dsv = true;
   binding.dsv = rec;

   /* 谓词区间：参数核对之后开、录完清除之后关。cover_meta 假（与渲染目标清除
    * 相同：清除本身受条件渲染控制）。 */
   begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, false);
   rt_clear_record(entry, hCommandList, list, dev, cmdbuf, &rec, true,
                   bound ? 0u : UINT32_MAX, &attachment, &params, &binding,
                   NumRects, pRects);
   d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
}

/* ---- 丢弃（pfnDiscardResource） --------------------------------------------- */

/* 一个 mip 的宽或高：mip 0 的虚拟尺寸逐级减半，最少 1（算法照
 * d3d12_texture_view.c 的 d3d12_texture_target_mip_extent：移位位数超过位宽
 * 或结果为 0 时取 1）。 */
static uint32_t
rt_discard_mip_extent(uint64_t dim, unsigned mip)
{
   uint64_t shrunk = mip < 64 ? dim >> mip : 0;

   return (uint32_t)(shrunk != 0 ? shrunk : 1);
}

/* 丢弃用的视图格式：RTV、DSV 的格式必须有类型。资源格式有类型时直接用；是
 * 无类型母格式（d3d12_format_typeless 为真）时在它的格式族里按成员次序找第
 * 一个可作该类附件的有类型成员。族的成员表以母格式开头（members[0] 是母格式
 * 本身），而四个深度母格式在格式表里都有 DSV 项（d3d12_format_dsv 对它们回
 * 真、pipe 不是 NONE、有深度面），所以两路都先跳过 d3d12_format_typeless 为
 * 真的成员，再判：RT 要 d3d12_format_rtv_pipe 不是 PIPE_FORMAT_NONE；DS 要
 * d3d12_format_dsv 回真、pipe 不是 PIPE_FORMAT_NONE 且有深度面。清的是 0，
 * 所选成员的数值解释不影响结果。找不到回 DXGI_FORMAT_UNKNOWN。 */
static DXGI_FORMAT
rt_discard_view_format(DXGI_FORMAT format, bool depth_stencil)
{
   struct d3d12_format_family_info family;
   unsigned i;

   if (!d3d12_format_typeless(format))
      return format;
   d3d12_format_family(format, &family);
   for (i = 0; i < family.member_count; i++) {
      DXGI_FORMAT member = family.members[i];
      struct d3d12_format_dsv_info info;

      if (d3d12_format_typeless(member))
         continue;
      if (!depth_stencil) {
         if (d3d12_format_rtv_pipe(member, NULL) != PIPE_FORMAT_NONE)
            return member;
      } else if (d3d12_format_dsv(member, &info) &&
                 info.pipe != PIPE_FORMAT_NONE && info.depth) {
         return member;
      }
   }
   return DXGI_FORMAT_UNKNOWN;
}

/* 为一个子资源造出丢弃用的附件视图并填 56 字节记录：写法照
 * d3d12_texture_view.c 的 d3d12_texture_target_write，只是记录留在栈上、不写
 * 进描述符堆——按资源类型填描述 → 视图参数（d3d12_texture_view_rtv_params /
 * _dsv_params）→ 建视图参数（d3d12_texture_view_image_params）→ 取视图
 * （d3d12_texture_view_get，同一组参数只建一次）→ 填记录。视图参数被拒写一行
 * 原因（第一个不合格的字段、原值与原因短语）回假；建视图参数与取视图拒绝时
 * 自己写了原因，直接回假。 */
static bool
rt_discard_record(const char *entry, struct d3d12_cmd_list *list,
                  struct d3d12_device *dev, struct d3d12_resource *resource,
                  DXGI_FORMAT view_format, bool depth_stencil, unsigned mip,
                  unsigned layer, unsigned plane,
                  struct d3d12_texture_target_record *out)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc = d3d12_resource_desc(resource);
   struct d3d12_texture_view_params key;
   struct d3d12_texture_rules_error err;
   struct d3d12_image_view_params image_params;
   struct d3d12_texture_view view;
   unsigned dimension;
   int ok;

   /* 资源类型即视图维度（RT_TEXTURE1D/2D/3D 与 RD_TEXTURE1D/2D/3D 同值）。 */
   switch (resource->type) {
   case D3D12DDI_RT_TEXTURE1D:
      dimension = D3D12DDI_RD_TEXTURE1D;
      break;
   case D3D12DDI_RT_TEXTURE2D:
      dimension = D3D12DDI_RD_TEXTURE2D;
      break;
   case D3D12DDI_RT_TEXTURE3D:
      dimension = D3D12DDI_RD_TEXTURE3D;
      break;
   default:
      /* 入口已把缓冲与没建出的对象拒掉；到这里不是纹理时按维度拒绝。 */
      dimension = D3D12DDI_RD_BUFFER;
      break;
   }

   if (!depth_stencil) {
      D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 rtv;

      memset(&rtv, 0, sizeof(rtv));
      rtv.hDrvResource.pDrvPrivate = resource;
      rtv.Format = view_format;
      rtv.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)dimension;
      switch (dimension) {
      case D3D12DDI_RD_TEXTURE1D:
         rtv.Tex1D.MipSlice = mip;
         rtv.Tex1D.FirstArraySlice = layer;
         rtv.Tex1D.ArraySize = 1;
         break;
      case D3D12DDI_RD_TEXTURE2D:
         rtv.Tex2D.MipSlice = mip;
         rtv.Tex2D.FirstArraySlice = layer;
         rtv.Tex2D.ArraySize = 1;
         rtv.Tex2D.PlaneSlice = plane;
         break;
      case D3D12DDI_RD_TEXTURE3D:
         rtv.Tex3D.MipSlice = mip;
         rtv.Tex3D.FirstW = 0;
         rtv.Tex3D.WSize = d3d12_texture_view_mip_depth(desc, mip);
         break;
      default:
         break;
      }
      ok = d3d12_texture_view_rtv_params(&rtv, desc, &key, &err);
   } else {
      D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW dsv;

      memset(&dsv, 0, sizeof(dsv));
      dsv.hDrvResource.pDrvPrivate = resource;
      dsv.Format = view_format;
      dsv.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)dimension;
      dsv.Flags = D3D12DDI_CREATE_DSV_FLAG_NONE;
      switch (dimension) {
      case D3D12DDI_RD_TEXTURE1D:
         dsv.Tex1D.MipSlice = mip;
         dsv.Tex1D.FirstArraySlice = layer;
         dsv.Tex1D.ArraySize = 1;
         break;
      case D3D12DDI_RD_TEXTURE2D:
         dsv.Tex2D.MipSlice = mip;
         dsv.Tex2D.FirstArraySlice = layer;
         dsv.Tex2D.ArraySize = 1;
         break;
      default:
         /* DS 纹理没有三维（建资源已拒）：描述没得填，让 _dsv_params 按维度
          * 拒绝（a DSV does not have a 3D view）。 */
         break;
      }
      ok = d3d12_texture_view_dsv_params(&dsv, desc, &key, &err);
   }
   if (!ok) {
      d3d12_log_once(entry, "discard view",
                     "%s: command list %p: resource %p mip %u layer %u plane "
                     "%u: the discard view is rejected: %s=%llu %s, the "
                     "discard of this subresource is skipped",
                     entry, (void *)list, (void *)resource, mip, layer, plane,
                     err.field, err.value, err.reason);
      return false;
   }
   if (!d3d12_texture_view_image_params(&key, resource, &image_params))
      return false;
   if (!d3d12_texture_view_get(dev, &resource->texture.views, &key,
                               &image_params, &view))
      return false;

   memset(out, 0, sizeof(*out));
   out->view = (uint64_t)(uintptr_t)view.view;
   out->format = key.format;
   out->mip = key.base_mip;
   out->base_layer = key.base_layer;
   out->layer_count = key.layer_count;
   out->plane = key.plane;
   out->flags = key.dsv_flags;
   out->resource = (uint64_t)(uintptr_t)resource;
   out->width = rt_discard_mip_extent(desc->Width, key.base_mip);
   out->height = rt_discard_mip_extent(desc->Height, key.base_mip);
   return true;
}

/* 为一个子资源记一次清零：拆下标、造视图记录、定面位与槽位、填附件与渲染参数
 * 以及只含该视图的绑定快照，交给两种清除共用的 rt_clear_record。丢弃的两个入口
 * （pfnDiscardResource 的逐子资源循环与 d3d12_cmd_rt_discard_subresource）都调
 * 本函数，面位与槽位的规则因此只有这一份。
 *
 * 前提：调用方已核对资源与子资源范围，并算好视图格式（rt_discard_view_format）、
 * 该纹理的 mip 数、层数与平面数；subresource 是单个子资源的下标，落在
 * mips × layers × planes 之内。视图记录造不出时写一行原因、回假，调用方不再处理
 * 剩下的子资源（与 pfnDiscardResource 相同）。
 *
 * 回真表示这一次子资源的清除已交给 rt_clear_record（记为待清、在开着的通道里清
 * 或立即开小通道，由它按视图与附件定）；回假表示视图记录被拒，什么也没录。 */
static bool
rt_discard_subresource(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                       struct d3d12_cmd_list *list, struct d3d12_device *dev,
                       void *cmdbuf, struct d3d12_resource *resource,
                       DXGI_FORMAT view_format, bool ds, unsigned mips,
                       unsigned layers, unsigned planes, uint64_t subresource)
{
   struct d3d12_texture_target_record rec;
   struct d3d12_draw_clear_attachment attachment;
   struct d3d12_draw_render_params params;
   struct d3d12_cmd_rt_targets binding;
   struct d3d12_cmd_pass *pass;
   unsigned mip;
   unsigned layer;
   unsigned plane;
   unsigned i;
   uint32_t aspects;
   uint32_t slot;

   d3d12_layout_rules_subresource_split(subresource, mips, layers, &mip, &layer,
                                        &plane);
   if (!rt_discard_record(entry, list, dev, resource, view_format, ds, mip,
                          layer, plane, &rec))
      return false; /* 调用方不再处理剩下的子资源 */

   /* 面位：颜色一面；深度模板按平面（平面 0 是深度、平面 1 是模板），
    * 单平面的格式只有深度。 */
   if (!ds)
      aspects = D3D12_IMAGE_ASPECT_COLOR;
   else if (planes == 2)
      aspects = plane == 0 ? D3D12_IMAGE_ASPECT_DEPTH
                           : D3D12_IMAGE_ASPECT_STENCIL;
   else
      aspects = D3D12_IMAGE_ASPECT_DEPTH;

   /* 槽位：开着的通道里同一视图的附件（比整条记录，不只比视图句柄）。
    * 深度模板的附件只有槽 0。 */
   pass = d3d12_cmd_list_pass_rw(list);
   slot = UINT32_MAX;
   if (pass != NULL && pass->open && pass->binding != NULL) {
      if (!ds) {
         for (i = 0; i < pass->binding->rt_count; i++) {
            if (d3d12_cmd_pass_record_same(&pass->binding->rt[i], &rec)) {
               slot = i;
               break;
            }
         }
      } else if (pass->binding->has_dsv &&
                 d3d12_cmd_pass_record_same(&pass->binding->dsv, &rec)) {
         slot = 0;
      }
   }

   /* 照两种清除入口填附件、渲染参数与只含该视图的绑定快照：清除值全 0，
    * 矩形 0 条（整视图，记为待清或通道内清由 rt_clear_record 定）。 */
   memset(&attachment, 0, sizeof(attachment));
   attachment.aspects = aspects;

   memset(&params, 0, sizeof(params));
   if (!ds) {
      params.color_count = 1;
      params.color[0].view = (void *)(uintptr_t)rec.view;
      params.color[0].load_op = D3D12_DRAW_LOAD_OP_CLEAR;
   } else {
      params.depth_stencil_view = (void *)(uintptr_t)rec.view;
      params.depth.attach = (aspects & D3D12_IMAGE_ASPECT_DEPTH) != 0;
      params.depth.read_only =
         (rec.flags &
          (unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH) != 0;
      params.depth.load_op = D3D12_DRAW_LOAD_OP_CLEAR;
      params.depth.clear_depth = 0.0f;
      params.stencil.attach = (aspects & D3D12_IMAGE_ASPECT_STENCIL) != 0;
      params.stencil.read_only =
         (rec.flags &
          (unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL) != 0;
      params.stencil.load_op = D3D12_DRAW_LOAD_OP_CLEAR;
      params.stencil.clear_stencil = 0;
   }
   params.area_width = rec.width;
   params.area_height = rec.height;
   params.layer_count = rec.layer_count;

   memset(&binding, 0, sizeof(binding));
   if (!ds) {
      binding.rt_count = 1;
      binding.rt[0] = rec;
   } else {
      binding.has_dsv = true;
      binding.dsv = rec;
   }

   rt_clear_record(entry, hCommandList, list, dev, cmdbuf, &rec, ds, slot,
                   &attachment, &params, &binding, 0, NULL);
   return true;
}

/* 采样器反馈图的丢弃：内容本就未定义，按整张清零处理——规范允许用清除或
 * 丢弃命令把放置的反馈图变成已清除
 * [参考: ext-src/DirectX-Specs/d3d/SamplerFeedback.md:279-285]。私有
 * R32G32_UINT 图像按 0 级 mip、全部层清为 (0, 0)。子资源范围与矩形不参与
 * （整张清零仍满足"内容未定义"），被忽略的字段只写第一次。vkCmdClearColorImage
 * 只能在渲染通道之外调用，开着的通道先结束；D3D12 的丢弃本身不允许在渲染
 * 通道内调用，这一支通常不需要结束。后端缺失与失败按录制中的失败处理。 */
static void
rt_discard_feedback(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                    struct d3d12_cmd_list *list, struct d3d12_device *dev,
                    void *cmdbuf, struct d3d12_resource *resource,
                    const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                    const D3D12DDIARG_DISCARD_RESOURCE_0003 *pArgs)
{
   const uint32_t zero[4] = { 0, 0, 0, 0 };
   struct d3d12_draw_image_range range;
   struct d3d12_cmd_pass *pass = d3d12_cmd_list_pass_rw(list);
   unsigned layers = d3d12_texture_rules_layer_count(desc);
   HRESULT hr;

   D3D12_LOG_ONCE(
      "discard sampler feedback",
      "%s: command list %p: resource %p is a sampler feedback map (%u mip(s), "
      "%u layer(s)); FirstSubresource=%u NumSubresources=%u NumRects=%u are "
      "ignored, the whole map is cleared to zero",
      entry, (void *)list, (const void *)resource,
      (unsigned)d3d12_texture_rules_mip_levels(desc), layers,
      pArgs != NULL ? (unsigned)pArgs->FirstSubresource : 0u,
      pArgs != NULL ? (unsigned)pArgs->NumSubresources : 0u,
      pArgs != NULL ? (unsigned)pArgs->NumRects : 0u);

   if (pass != NULL && pass->open &&
       !d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf))
      return; /* 结束失败已报过，列表已进出错态 */

   memset(&range, 0, sizeof(range));
   range.aspects = D3D12_IMAGE_ASPECT_COLOR;
   range.mip_level = 0;
   range.level_count = 1;
   range.base_array_layer = 0;
   range.layer_count = layers;

   if (dev->backend == NULL || dev->backend->cmd->cmd_clear_color_image == NULL) {
      D3D12_LOG_ONCE(
         "discard feedback no color image backend",
         "%s: command list %p: resource %p: no clear color image backend, "
         "the feedback discard is not recorded, report E_FAIL (0x80004005)",
         entry, (void *)list, (const void *)resource);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   hr = dev->backend->cmd->cmd_clear_color_image(
      dev, cmdbuf, resource->texture.image, D3D12_DRAW_IMAGE_LAYOUT_GENERAL,
      zero, &range);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE(
         "discard feedback color image failed",
         "%s: command list %p: resource %p: backend cmd_clear_color_image "
         "returned HRESULT 0x%08lx (feedback image %p, mip 0+1, layers 0+%u), "
         "the discard is not recorded",
         entry, (void *)list, (const void *)resource, (unsigned long)hr,
         resource->texture.image, layers);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }
   d3d12_log_verbose("%s: command list %p: feedback map %p discarded as a zero "
                     "clear: mip 0+1, layers 0+%u",
                     entry, (void *)list, resource->texture.image, layers);
}

void APIENTRY
d3d12_cmd_list_discard_resource(
   D3D12DDI_HCOMMANDLIST hCommandList, D3D12DDI_HRESOURCE hDrvResource,
   const D3D12DDIARG_DISCARD_RESOURCE_0003 *pArgs)
{
   const char *entry = "pfnDiscardResource";
   struct d3d12_resource *resource = hDrvResource.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   struct d3d12_device *dev = NULL;
   void *cmdbuf = NULL;
   struct d3d12_cmd_list *list;
   DXGI_FORMAT view_format;
   uint64_t count, first, num, s;
   unsigned mips, layers, planes;
   bool ds;

   /* 第一次调用的原始字段。 */
   d3d12_log_first(entry, "call",
                   "%s: command list %p: hDrvResource=%p pArgs=%p NumRects=%u "
                   "pRects=%p FirstSubresource=%u NumSubresources=%u",
                   entry, hCommandList.pDrvPrivate, hDrvResource.pDrvPrivate,
                   (const void *)pArgs, pArgs ? pArgs->NumRects : 0u,
                   pArgs ? (const void *)pArgs->pRects : NULL,
                   pArgs ? pArgs->FirstSubresource : 0u,
                   pArgs ? pArgs->NumSubresources : 0u);
   list = d3d12_cmd_list_draw_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;

   if (resource == NULL) {
      d3d12_log_once(entry, "discard null resource",
                     "%s: command list %p: invalid argument: hDrvResource is "
                     "NULL, the discard is ignored",
                     entry, (void *)list);
      return;
   }
   if (!d3d12_resource_is_created(resource)) {
      d3d12_log_once(entry, "discard resource not created",
                     "%s: command list %p: resource %p is not a created "
                     "resource, the discard is ignored",
                     entry, (void *)list, (void *)resource);
      return;
   }
   desc = d3d12_resource_desc(resource);

   /* 采样器反馈图：整张清零，子资源范围与矩形不参与。 */
   if (d3d12_texture_is_feedback(resource)) {
      rt_discard_feedback(entry, hCommandList, list, dev, cmdbuf, resource,
                          desc, pArgs);
      return;
   }

   /* 缓冲与不带 RT、DS 两个标志的纹理没有可清附件：只写详细行。 */
   if (desc->ResourceType == D3D12DDI_RT_BUFFER ||
       ((unsigned)desc->Flags &
        (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                   D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) == 0) {
      d3d12_log_verbose("%s: command list %p: resource %p (ResourceType=%u, "
                        "Flags=0x%x) is not a render target or depth stencil "
                        "texture, the discard has no effect",
                        entry, (void *)list, (void *)resource,
                        (unsigned)desc->ResourceType, (unsigned)desc->Flags);
      return;
   }

   /* 子资源范围：pArgs 为空是整个资源的全部子资源。个数按 64 位相加，越界
    * （含回绕）写一行原因、忽略。 */
   count = resource->texture.subresource_count;
   first = pArgs ? pArgs->FirstSubresource : 0u;
   num = pArgs ? pArgs->NumSubresources : count;
   if (pArgs != NULL && first + num > count) {
      d3d12_log_once(entry, "discard subresource range",
                     "%s: command list %p: resource %p: FirstSubresource=%u "
                     "NumSubresources=%u exceeds the %llu subresources, the "
                     "discard is ignored",
                     entry, (void *)list, (void *)resource, (unsigned)first,
                     (unsigned)num, (unsigned long long)count);
      return;
   }
   if (num == 0) {
      d3d12_log_verbose("%s: command list %p: resource %p: NumSubresources=0, "
                        "the discard has no effect",
                        entry, (void *)list, (void *)resource);
      return;
   }

   /* 带矩形的丢弃不是整子资源，什么也不做（内容本就未定义）；矩形数组为空
    * 是参数无效，写一行原因。 */
   if (pArgs != NULL && pArgs->NumRects > 0) {
      if (pArgs->pRects == NULL) {
         d3d12_log_once(entry, "discard null rects",
                        "%s: command list %p: invalid argument: pRects is "
                        "NULL but NumRects=%u, the discard is ignored",
                        entry, (void *)list, (unsigned)pArgs->NumRects);
         return;
      }
      d3d12_log_verbose("%s: command list %p: discard of %u rect(s) on "
                        "resource %p has no effect, the contents become "
                        "undefined",
                        entry, (void *)list, (unsigned)pArgs->NumRects,
                        (void *)resource);
      return;
   }

   ds = ((unsigned)desc->Flags &
         (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0;
   view_format = rt_discard_view_format(desc->Format, ds);
   if (view_format == DXGI_FORMAT_UNKNOWN) {
      d3d12_log_once(entry, "discard view format",
                     "%s: command list %p: resource %p format %u has no %s "
                     "view format, the discard has no effect",
                     entry, (void *)list, (void *)resource,
                     (unsigned)desc->Format,
                     ds ? "depth stencil" : "render target");
      return;
   }

   mips = d3d12_texture_rules_mip_levels(desc);
   layers = d3d12_texture_rules_layer_count(desc);
   planes = d3d12_format_plane_count(desc->Format);

   for (s = first; s < first + num; s++) {
      if (!rt_discard_subresource(entry, hCommandList, list, dev, cmdbuf,
                                  resource, view_format, ds, mips, layers,
                                  planes, s))
         return; /* 剩下的子资源不再处理 */
   }

   d3d12_log_verbose("%s: command list %p: discarded %u subresource(s) of "
                     "resource %p from %u as zero clears",
                     entry, (void *)list, (unsigned)num, (void *)resource,
                     (unsigned)first);
}

/* ---- 增强屏障一侧的丢弃（D12-X12-EBAR） -------------------------------------- */

/* 为资源的一个子资源记一次清零：按资源算视图格式（rt_discard_view_format）与
 * mip 数、层数、平面数，再交 rt_discard_subresource——与 pfnDiscardResource 的
 * 逐子资源循环走同一个助手，面位与槽位的规则只有一份。entry 是调用方入口名
 * （增强屏障写 "pfnBarrier"），写进原因行。
 *
 * 取列表、设备与当前命令缓冲照原入口调 d3d12_cmd_list_draw_target：增强屏障的
 * 入口已经经 d3d12_cmd_list_dispatch_target 结束过开着的通道，这里不结束（清除
 * 落在之后开的通道里，与 pfnDiscardResource 相同）。列表不处于录制态（含后端
 * 失败之后的出错态）时回假，不再录清除。
 *
 * 资源与子资源下标的合法性由调用方保证（增强屏障的判定与区间核对已经做过）。
 * 视图格式选不出时写一行原因、回假（与 pfnDiscardResource 的同一原因一行）。
 * 回真表示这一子资源的待清已记下或已在开着的通道里清。 */
bool
d3d12_cmd_rt_discard_subresource(D3D12DDI_HCOMMANDLIST hCommandList,
                                 struct d3d12_resource *resource,
                                 unsigned subresource, const char *entry)
{
   struct d3d12_device *dev = NULL;
   void *cmdbuf = NULL;
   struct d3d12_cmd_list *list;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   DXGI_FORMAT view_format;
   unsigned mips;
   unsigned layers;
   unsigned planes;
   bool ds;

   list = d3d12_cmd_list_draw_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return false;

   desc = d3d12_resource_desc(resource);
   ds = ((unsigned)desc->Flags &
         (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0;
   view_format = rt_discard_view_format(desc->Format, ds);
   if (view_format == DXGI_FORMAT_UNKNOWN) {
      d3d12_log_once(entry, "discard view format",
                     "%s: command list %p: resource %p format %u has no %s "
                     "view format, the discard has no effect",
                     entry, (void *)list, (void *)resource,
                     (unsigned)desc->Format,
                     ds ? "depth stencil" : "render target");
      return false;
   }

   mips = d3d12_texture_rules_mip_levels(desc);
   layers = d3d12_texture_rules_layer_count(desc);
   planes = d3d12_format_plane_count(desc->Format);
   return rt_discard_subresource(entry, hCommandList, list, dev, cmdbuf,
                                 resource, view_format, ds, mips, layers,
                                 planes, subresource);
}
