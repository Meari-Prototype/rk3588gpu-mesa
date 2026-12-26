/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 翻页呈现的实现（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/）。
 *
 * 本文件实现呈现区装上的三项：命令列表表的 pfnPresent 与 pfnBlt、设备核心表的
 * pfnGetPresentPrivateDriverDataSize。呈现本身由运行时经内核的呈现回调交给
 * dxgkrnl：本驱动把源与目的资源所在堆的分配句柄、命令队列的运行时上下文与硬件
 * 队列填进三个出参，不读呈现用的私有数据（私有数据大小返回 0）。判定在纯函数头
 * d3d12_present_rules.h。
 *
 * 呈现分两条：翻页呈现（Flags 不带 Blt 位）的源必须是可显示资源，不录 GPU 命令
 * （AddedGpuWork 为假）。Blt 呈现（Flags 带 Blt 位，映射层 D3D9On12 与
 * D3D11On12 交来的窗口呈现）由内核按登记过的拷贝程序拷到窗口：先保证队列的
 * 上下文已登记拷贝模板（d3d12_present_staging.c 的 d3d12_present_blt_register，
 * 拷贝程序与 D3D 用户态驱动共用）；源是可显示资源时直接交出，不是时在这张命令
 * 列表里先录一道全屏障、再把源拷进队列的线性中转资源（d3d12_present_staging.c），
 * 交出中转资源的分配，AddedGpuWork 为真。登记失败与中转资源取不到时只丢这一帧，
 * 不经错误回调报给运行时（见 d3d12_present_present 里的说明）。
 *
 * 命令列表经录制入口的公共解析核对（Bundle 与已关闭的列表由它写原因）：呈现排在
 * 这张列表已录的命令之后，列表不在录制态时按转换表拒绝。命令队列句柄解引用成
 * 队列对象，两个呈现句柄经 d3d12_queue.h 的只读查询取（后端表转给 PanVK 一侧）。
 *
 * pfnPresent 没有返回值：运行时不看返回值，只看出参。出参写错时运行时把错的分配
 * 句柄交给内核，所以三个出参每次先清零，拒绝时保持零值，并经
 * pfnSetCommandListErrorCb 把 E_INVALIDARG 报给运行时（列表按转换表进入出错态，
 * 提交据此整批拒绝）。
 *
 * 同步间隔与撕裂标志只核取值、不改写：间隔 0～5 原样收下（本驱动不覆盖同步间隔），
 * 表外值同样原样留给运行时与内核、写一行原因；Flags.AllowTearing 与 IMMEDIATE_ALLOW_TEARING
 * 两侧不一致时写一行。立体呈现（两个面）不在本驱动，拒绝时写出面数与两个面句柄。
 * 脏矩形与 OptimizeForComposition 只进详细行：它们每帧都可能变，进参数签名会让
 * 全参数行每帧写一行。
 *
 * 日志按节奏写：前 8 次呈现与参数变化时写全参数行（应用可能每帧呈现，全写会占满
 * 日志），之后每 600 次写一行计数；详细开关下每次都写。拒绝行每个原因只写第一
 * 次，写出对象、字段与取值。
 *
 * 命令列表表的 pfnBlt 也实现在本文件末尾：经录制入口的公共解析取列表（它往命
 * 令缓冲写命令，必须在渲染通道之外，开着的通道在录制之前结束），两端资源各核
 * 一次，两端格式在图像布局下的特性位经后端表的 format_features 查出；路径与矩形
 * 由 d3d12_present_rules.h 的 d3d12_present_blt_plan_make 判定，三条路（纹理拷贝、
 * blit、解析）各经后端表的 cmd_copy_image、cmd_blit_image 与 cmd_resolve_image
 * 录进命令缓冲。拒绝写一行原因并按 pfnPresent 同一做法经
 * pfnSetCommandListErrorCb 把错误报给运行时（参数、资源与规则拒绝报 E_INVALIDARG，
 * 后端缺失报 E_FAIL，后端失败报后端的 HRESULT），列表按转换表进入出错态。
 *
 * 文档：D12-PRES-FLIP
 */

#include "d3d12_present.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_present_backend.h"
#include "d3d12_present_rules.h"
#include "d3d12_queue.h"
#include "d3d12_resource.h"
#include "d3d12_texture.h"
#include "d3d12_texture_rules.h"

/* 全参数行前 8 次写，之后每 600 次写一行计数。 */
#define D3D12_PRESENT_LOG_FIRST 8
#define D3D12_PRESENT_LOG_EVERY 600

/* 上一次呈现的参数签名：参数变化时照写全参数行。签名只用于比较，不解释。 */
static uint64_t present_signature;
static bool present_signature_valid;

void
d3d12_present_reset_log_for_test(void)
{
   present_signature = 0;
   present_signature_valid = false;
}

/* 把 64 位的取值混进签名（FNV-1a 的字节步）。同样的参数序列得到同样的签名，
 * 不同的参数序列几乎不会撞上。 */
static uint64_t
present_sign_mix(uint64_t hash, uint64_t value)
{
   unsigned i;

   for (i = 0; i < 8; i++) {
      hash ^= (value >> (8 * i)) & 0xffu;
      hash *= 0x100000001b3ull;
   }
   return hash;
}

/* 资源所在堆的描述里的堆标志，供拒绝行写出对象与取值。资源没有建出或堆没有
 * 建出时返回 0。 */
static unsigned
present_heap_flags(const struct d3d12_resource *resource)
{
   const D3D12DDIARG_CREATEHEAP_0001 *desc;

   if (resource == NULL || resource->heap == NULL)
      return 0;
   desc = d3d12_heap_desc(resource->heap);
   return desc != NULL ? (unsigned)desc->Flags : 0;
}

/* 把一个面句柄解引用成判定输入。句柄为空时只置 handle_present，其余字段为 0；
 * 子资源与对象的核对在句柄非空时才有意义。 */
static struct d3d12_present_surface
present_surface_facts(D3D12DDI_HRESOURCE hResource, UINT subresource)
{
   const struct d3d12_resource *resource =
      (const struct d3d12_resource *)hResource.pDrvPrivate;
   struct d3d12_present_surface surface;

   memset(&surface, 0, sizeof(surface));
   if (resource == NULL)
      return surface;
   surface.handle_present = true;
   surface.created = d3d12_resource_is_created(resource);
   surface.displayable = d3d12_texture_displayable_plan(resource) != NULL;
   surface.subresource = subresource;
   surface.allocation = d3d12_resource_allocation(resource);
   /* Blt 呈现的中转判定用的描述字段：只在对象建出时读。 */
   if (surface.created) {
      const D3D12DDIARG_CREATERESOURCE_0109 *desc =
         d3d12_resource_desc(resource);

      if (desc != NULL) {
         surface.resource_type = (unsigned)desc->ResourceType;
         surface.format = (unsigned)desc->Format;
         surface.samples = (unsigned)desc->SampleDesc.Count;
         /* MipLevels 为 0 表示完整链：按纹理规则解析成实际级数。 */
         surface.mip_levels = d3d12_texture_rules_mip_levels(desc);
         surface.array_size = (unsigned)desc->DepthOrArraySize;
      }
   }
   return surface;
}

/* Blt 呈现的源不是可显示资源：取队列的中转资源（格式与源子资源的宽高），先录一道
 * 全屏障，再把源的那个子资源经 GPU 拷进中转资源（多重采样的源按平均解析），录进
 * 运行时交来的这张命令列表。运行时随后先执行这张列表再把呈现交给内核
 * （AddedGpuWork 为真）。
 *
 * 次序（模块文档 flip-present/design.md"Blt 呈现"下的"执行次序"）：内核不按上下文
 * 串行执行，一次提交的各条子队列流各成一个作业、各进各的环，内核写的 Blt 只是
 * 子队列 0 环上的一个作业。
 *   - 拷贝之前的全屏障（源 ALL_COMMANDS 与 MEMORY_WRITE，目的 ALL_COMMANDS 与
 *     MEMORY_READ|MEMORY_WRITE）：拷贝所在的子队列等其余子队列走到这里。子队列 0
 *     的这一点排在它环上更早的作业（上一帧的 Blt）之后，因此本帧的拷贝不会盖掉
 *     上一帧 Blt 还在读的中转资源；应用写源的渲染也在这一点之前完成。
 *   - 拷贝之后：命令列表关闭时的全屏障（d3d12_cmd_list.c 的关闭一节，同一组掩码）
 *     让子队列 0 等拷贝写完，内核的 Blt 排在子队列 0 的这个作业之后。
 *   - 两道屏障都要真正落到子队列 0 上：PanVK 对没有图形工作的命令缓冲做了单流
 *     优化（屏障源侧只留录过命令的子队列、对空 VT/FRAG 的等待推迟到结尾丢掉），
 *     这样的列表里子队列 0 不出流，内核 Blt 会与计算子队列上的拷贝赛跑、读到上一帧
 *     （ISS-D12-LAYR-ON12-T525）。因此调用方在这之前先调后端的 cmd_present_order
 *     把这张命令缓冲切到三流模式（present_blt_order）。
 *
 * 成功时回中转资源的分配句柄。失败时返回 0：中转资源取不到时 *out_record_failed
 * 为假（命令缓冲没有写过，原因已写，不报列表错误）；屏障、拷贝或解析录制失败时
 * *out_record_failed 为真、*out_hr 是后端的码（命令缓冲已不可用，调用方报给运行
 * 时）。 */
static D3DKMT_HANDLE
present_blt_stage(struct d3d12_device *dev, void *cmdbuf,
                  struct d3d12_queue *queue,
                  const struct d3d12_resource *src_res,
                  const struct d3d12_present_check *check,
                  D3D12DDI_HCOMMANDLIST hCommandList, HRESULT *out_hr,
                  bool *out_record_failed,
                  const struct d3d12_resource **out_staging)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc = d3d12_resource_desc(src_res);
   struct d3d12_resource *staging = NULL;
   unsigned width, height;
   HRESULT hr;

   *out_hr = S_OK;
   *out_record_failed = false;
   *out_staging = NULL;
   width = (unsigned)(desc->Width >> check->src_mip);
   height = (unsigned)(desc->Height >> check->src_mip);
   if (width == 0)
      width = 1;
   if (height == 0)
      height = 1;

   hr = d3d12_present_staging_acquire(dev, queue, check->staging_format,
                                      width, height, &staging);
   if (FAILED(hr) || staging == NULL) {
      /* 原因（显存不足等）由中转资源模块写出。pfnPresent 没有返回值，命令列表
       * 的错误回调会让运行时移除设备（开发板实测：首次 Present 返回 0x80004005，
       * 之后 0x88760827），因此只丢这一帧。 */
      *out_hr = FAILED(hr) ? hr : E_FAIL;
      D3D12_LOG_ONCE("blt staging unavailable",
                     "pfnPresent: blt present: no staging for source %p "
                     "(format %u -> %u, %ux%u, HRESULT 0x%08x), command list "
                     "%p queue %p: the three outputs keep zero, no error is "
                     "reported to the runtime, this frame is dropped and the "
                     "device is kept",
                     (const void *)src_res, (unsigned)desc->Format,
                     check->staging_format, width, height,
                     (unsigned)*out_hr, hCommandList.pDrvPrivate,
                     (void *)queue);
      return 0;
   }

   if (dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL) {
      D3D12_LOG_ONCE("blt staging no barrier",
                     "pfnPresent: this build has no cmd_barrier backend, the "
                     "blt present of command list %p is not prepared, report "
                     "E_FAIL (0x80004005)",
                     hCommandList.pDrvPrivate);
      *out_hr = E_FAIL;
      *out_record_failed = true;
      return 0;
   }
   hr = dev->backend->cmd->cmd_barrier(
      dev, cmdbuf, D3D12_CMD_STAGE_ALL_COMMANDS, D3D12_CMD_ACCESS_MEMORY_WRITE,
      D3D12_CMD_STAGE_ALL_COMMANDS,
      D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("blt staging barrier",
                     "pfnPresent: blt present: recording the barrier before the "
                     "copy into staging %p failed (HRESULT 0x%08x), command "
                     "list %p, the three outputs keep zero",
                     (const void *)staging, (unsigned)hr,
                     hCommandList.pDrvPrivate);
      *out_hr = hr;
      *out_record_failed = true;
      return 0;
   }

   if (check->resolve) {
      struct d3d12_draw_image_resolve region;

      /* D3D12 一侧不做多重采样呈现：映射层在交给运行时之前已解析
       * （D3D9On12 的 Present 与 D3D12TranslationLayer 的
       * ImmediateContext::Present），收到时照样解析并写一次原因。 */
      D3D12_LOG_ONCE("blt multisampled source",
                     "pfnPresent: blt present: source resource %p has "
                     "SampleDesc.Count=%u (field phSurfacesToPresent[0]."
                     "hSurface), it is resolved into the staging; a mapping "
                     "layer normally resolves before the present",
                     (const void *)src_res, (unsigned)desc->SampleDesc.Count);
      memset(&region, 0, sizeof(region));
      region.src_aspects = D3D12_IMAGE_ASPECT_COLOR;
      region.src_mip_level = check->src_mip;
      region.src_base_array_layer = check->src_layer;
      region.src_layer_count = 1;
      region.dst_aspects = D3D12_IMAGE_ASPECT_COLOR;
      region.dst_layer_count = 1;
      region.extent[0] = width;
      region.extent[1] = height;
      region.extent[2] = 1;
      region.mode = D3D12_DRAW_RESOLVE_MODE_AVERAGE;
      region.stencil_mode = D3D12_DRAW_RESOLVE_MODE_NONE;
      if (dev->backend == NULL || dev->backend->cmd->cmd_resolve_image == NULL) {
         D3D12_LOG_ONCE("blt staging no resolve",
                        "pfnPresent: this build has no cmd_resolve_image "
                        "backend, the blt present of command list %p is not "
                        "prepared, report E_FAIL (0x80004005)",
                        hCommandList.pDrvPrivate);
         *out_hr = E_FAIL;
         *out_record_failed = true;
         return 0;
      }
      hr = dev->backend->cmd->cmd_resolve_image(dev, cmdbuf, src_res->texture.image,
                                           staging->texture.image, &region);
   } else {
      struct d3d12_draw_image_copy region;

      memset(&region, 0, sizeof(region));
      region.src_aspects = D3D12_IMAGE_ASPECT_COLOR;
      region.src_mip_level = check->src_mip;
      region.src_base_array_layer = check->src_layer;
      region.src_layer_count = 1;
      region.dst_aspects = D3D12_IMAGE_ASPECT_COLOR;
      region.dst_layer_count = 1;
      region.extent[0] = width;
      region.extent[1] = height;
      region.extent[2] = 1;
      if (dev->backend == NULL || dev->backend->cmd->cmd_copy_image == NULL) {
         D3D12_LOG_ONCE("blt staging no copy",
                        "pfnPresent: this build has no cmd_copy_image "
                        "backend, the blt present of command list %p is not "
                        "prepared, report E_FAIL (0x80004005)",
                        hCommandList.pDrvPrivate);
         *out_hr = E_FAIL;
         *out_record_failed = true;
         return 0;
      }
      hr = dev->backend->cmd->cmd_copy_image(dev, cmdbuf, src_res->texture.image,
                                        staging->texture.image, 1, &region);
   }
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("blt staging record",
                     "pfnPresent: blt present: recording the %s of source %p "
                     "(sub-resource mip %u layer %u, %ux%u) into the staging "
                     "%p failed (HRESULT 0x%08x), command list %p, the three "
                     "outputs keep zero",
                     check->resolve ? "resolve" : "copy",
                     (const void *)src_res, check->src_mip, check->src_layer,
                     width, height, (const void *)staging, (unsigned)hr,
                     hCommandList.pDrvPrivate);
      *out_hr = hr;
      *out_record_failed = true;
      return 0;
   }
   *out_staging = staging;
   return d3d12_resource_allocation(staging);
}

/* Blt 呈现的次序（模块文档 flip-present/design.md"执行次序"）：把这张命令缓冲切到
 * 三流模式，拷贝前的屏障、拷贝与关闭时的屏障因此都按三条子队列流录，子队列 0
 * 一定出流并等齐计算与片元，内核排在它之后的 Blt 读到的是这一帧。源可显示、不经
 * 中转的一路同样要：子队列 0 要等之前的渲染写完源。失败只写一行原因、不报运行时
 * （与登记失败同一口径：报错会让运行时移除设备），这一帧照样交出。 */
static void
present_blt_order(struct d3d12_device *dev, void *cmdbuf,
                  D3D12DDI_HCOMMANDLIST hCommandList)
{
   HRESULT hr;

   if (dev->backend == NULL || dev->backend->present->cmd_present_order == NULL) {
      D3D12_LOG_ONCE("blt present order missing",
                     "pfnPresent: this build has no cmd_present_order backend: "
                     "command list %p keeps the single-stream recording, the "
                     "kernel blt may run before the copy into the staging; the "
                     "present goes on",
                     hCommandList.pDrvPrivate);
      return;
   }
   hr = dev->backend->present->cmd_present_order(dev, cmdbuf);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("blt present order failed",
                     "pfnPresent: blt present: switching command list %p to "
                     "three command streams failed (cmd_present_order HRESULT "
                     "0x%08x); the kernel blt may run before the copy into the "
                     "staging, nothing is reported to the runtime and the "
                     "present goes on",
                     hCommandList.pDrvPrivate, (unsigned)hr);
   }
}

void APIENTRY
d3d12_present_present(D3D12DDI_HCOMMANDLIST hCommandList,
                      D3D12DDI_HCOMMANDQUEUE hCommandQueue,
                      const D3D12DDIARG_PRESENT_0001 *pArgs,
                      D3D12DDI_PRESENT_0051 *out_present,
                      D3D12DDI_PRESENT_CONTEXTS_0051 *out_contexts,
                      D3D12DDI_PRESENT_HWQUEUES_0051 *out_hwqueues)
{
   struct d3d12_present_check check;
   struct d3d12_present_surface src, dst;
   struct d3d12_present_interval interval;
   struct d3d12_present_flags flags;
   struct d3d12_present_dirty_rects dirty;
   const struct d3d12_resource *src_res, *dst_res;
   struct d3d12_queue *queue;
   struct d3d12_device *dev = NULL;
   void *cmdbuf = NULL;
   void *rt_context = NULL;
   uint64_t hw_queue = 0;
   bool has_hw_queue = false;
   bool use_hw_queue;
   uint64_t signature;
   unsigned long n;
   HRESULT hr;
   bool blt;
   D3DKMT_HANDLE src_allocation;
   const struct d3d12_resource *staging = NULL;

   if (out_present == NULL) {
      D3D12_LOG_ONCE("null out present",
                     "pfnPresent: invalid argument: out_present is NULL (field "
                     "out_present), command list %p, the present is not "
                     "prepared, return E_INVALIDARG (0x80070057)",
                     hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return;
   }

   /* 三个出参每次先清零：运行时不替驱动清自己给的缓冲，上一次调用留下的分配
    * 句柄与上下文不能带进这一次。可空的两个为空时不写。 */
   memset(out_present, 0, sizeof(*out_present));
   if (out_contexts != NULL)
      memset(out_contexts, 0, sizeof(*out_contexts));
   if (out_hwqueues != NULL)
      memset(out_hwqueues, 0, sizeof(*out_hwqueues));

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnPresent: invalid argument: pArgs is NULL (field "
                     "pArgs), command list %p, the three outputs keep zero, "
                     "return E_INVALIDARG (0x80070057)",
                     hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return;
   }

   /* 命令列表：Bundle 与已关闭的列表由公共解析写原因并回假。呈现不写命令缓冲，
    * 但排在已录的命令之后，因此只收录制态的列表。 */
   if (!d3d12_cmd_list_recording_target(hCommandList, "pfnPresent", &dev,
                                       &cmdbuf))
      return;

   queue = (struct d3d12_queue *)hCommandQueue.pDrvPrivate;
   if (queue == NULL || !d3d12_queue_is_created(queue)) {
      D3D12_LOG_ONCE("queue",
                     "pfnPresent: invalid argument: hCommandQueue=%p (field "
                     "hCommandQueue, %s), command list %p, the three outputs "
                     "keep zero, return E_INVALIDARG (0x80070057)",
                     (void *)queue,
                     d3d12_queue_is_created(queue) ? "created"
                                                   : "not a created queue",
                     hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return;
   }

   src_res = pArgs->phSurfacesToPresent != NULL && pArgs->SurfacesToPresent >= 1
                ? (const struct d3d12_resource *)pArgs->phSurfacesToPresent[0]
                     .hSurface.pDrvPrivate
                : NULL;
   dst_res = (const struct d3d12_resource *)pArgs->hDstResource.pDrvPrivate;
   memset(&src, 0, sizeof(src));
   memset(&dst, 0, sizeof(dst));
   if (pArgs->phSurfacesToPresent != NULL && pArgs->SurfacesToPresent >= 1) {
      src = present_surface_facts(pArgs->phSurfacesToPresent[0].hSurface,
                                  pArgs->phSurfacesToPresent[0]
                                     .SubResourceIndex);
   }
   if (dst_res != NULL)
      dst = present_surface_facts(pArgs->hDstResource,
                                  pArgs->DstSubResourceIndex);

   /* Blt 呈现（Flags 的 Blt 位，映射层交来的窗口呈现）与翻页呈现分两条判定：
    * Blt 的源不必是可显示资源，不是时拷进中转资源交出；翻页照旧只收可显示的源。 */
   blt = (pArgs->Flags.Value & 0x1u) != 0;
   check = d3d12_present_check_route(blt, pArgs->phSurfacesToPresent != NULL,
                                     pArgs->SurfacesToPresent, src, dst);
   if (check.hr != S_OK) {
      /* 拒绝的对象、字段与取值按原因各写一行；每条原因只写第一次。 */
      switch (check.reason) {
      case D3D12_PRESENT_REJECT_NULL_SURFACES:
         D3D12_LOG_ONCE("null surface array",
                        "pfnPresent: invalid argument: phSurfacesToPresent is "
                        "NULL (field phSurfacesToPresent), SurfacesToPresent=%u, "
                        "command list %p queue %p, the three outputs keep zero, "
                        "return E_INVALIDARG (0x80070057)",
                        (unsigned)pArgs->SurfacesToPresent,
                        hCommandList.pDrvPrivate, (void *)queue);
         break;
      case D3D12_PRESENT_REJECT_NO_SURFACE:
         D3D12_LOG_ONCE("no surface",
                        "pfnPresent: invalid argument: SurfacesToPresent=0 "
                        "(field SurfacesToPresent), there is no surface to "
                        "present; phSurfacesToPresent=%p, command list %p queue "
                        "%p, the three outputs keep zero, return E_INVALIDARG "
                        "(0x80070057)",
                        (const void *)pArgs->phSurfacesToPresent,
                        hCommandList.pDrvPrivate, (void *)queue);
         break;
      case D3D12_PRESENT_REJECT_SURFACE_COUNT: {
         /* 对象、字段与取值：面数 2 是立体呈现，写出两个面句柄；多于 2 时数组里
          * 没有第 2 项可读，只写面数。 */
         const void *second =
            pArgs->SurfacesToPresent == 2
               ? pArgs->phSurfacesToPresent[1].hSurface.pDrvPrivate
               : NULL;

         D3D12_LOG_ONCE("surface count",
                        "pfnPresent: unsupported: SurfacesToPresent=%u (field "
                        "SurfacesToPresent), only one surface can be presented "
                        "at a time and this driver does not present stereo; "
                        "object: surfaces[0]=%p surfaces[1]=%p, command list %p "
                        "queue %p, the three outputs keep zero, return "
                        "E_INVALIDARG (0x80070057)",
                        (unsigned)pArgs->SurfacesToPresent,
                        (const void *)pArgs->phSurfacesToPresent[0]
                           .hSurface.pDrvPrivate,
                        second, hCommandList.pDrvPrivate, (void *)queue);
         break;
      }
      case D3D12_PRESENT_REJECT_NULL_SURFACE:
         D3D12_LOG_ONCE("null surface",
                        "pfnPresent: invalid argument: "
                        "phSurfacesToPresent[0].hSurface is NULL (field "
                        "phSurfacesToPresent[0].hSurface), SurfacesToPresent=%u, "
                        "command list %p queue %p, the three outputs keep zero, "
                        "return E_INVALIDARG (0x80070057)",
                        (unsigned)pArgs->SurfacesToPresent,
                        hCommandList.pDrvPrivate, (void *)queue);
         break;
      case D3D12_PRESENT_REJECT_SURFACE_NOT_CREATED:
         D3D12_LOG_ONCE("source not created",
                        "pfnPresent: invalid argument: source resource %p is "
                        "not a created resource (field "
                        "phSurfacesToPresent[0].hSurface), "
                        "SubResourceIndex=%u, command list %p queue %p, the "
                        "three outputs keep zero, return E_INVALIDARG "
                        "(0x80070057)",
                        (const void *)src_res,
                        (unsigned)pArgs->phSurfacesToPresent[0].SubResourceIndex,
                        hCommandList.pDrvPrivate, (void *)queue);
         break;
      case D3D12_PRESENT_REJECT_SURFACE_NOT_DISPLAYABLE:
         D3D12_LOG_ONCE("source not displayable",
                        "pfnPresent: unsupported: source resource %p "
                        "(ResourceType=%u, heap Flags=0x%x) is not a displayable "
                        "resource (field phSurfacesToPresent[0].hSurface), "
                        "SubResourceIndex=%u, command list %p queue %p, the "
                        "three outputs keep zero, return E_INVALIDARG "
                        "(0x80070057)",
                        (const void *)src_res, (unsigned)src_res->type,
                        present_heap_flags(src_res),
                        (unsigned)pArgs->phSurfacesToPresent[0].SubResourceIndex,
                        hCommandList.pDrvPrivate, (void *)queue);
         break;
      case D3D12_PRESENT_REJECT_SURFACE_NO_ALLOCATION:
         D3D12_LOG_ONCE("source no allocation",
                        "pfnPresent: unsupported: displayable source resource %p "
                        "(heap Flags=0x%x) has no allocation handle (field "
                        "phSurfacesToPresent[0].hAllocation=0), "
                        "SubResourceIndex=%u, command list %p queue %p, the "
                        "three outputs keep zero, return E_INVALIDARG "
                        "(0x80070057)",
                        (const void *)src_res, present_heap_flags(src_res),
                        (unsigned)pArgs->phSurfacesToPresent[0].SubResourceIndex,
                        hCommandList.pDrvPrivate, (void *)queue);
         break;
      case D3D12_PRESENT_REJECT_SURFACE_SUBRESOURCE:
         D3D12_LOG_ONCE("source sub-resource",
                        "pfnPresent: invalid argument: source resource %p: "
                        "SubResourceIndex=%u (field "
                        "phSurfacesToPresent[0].SubResourceIndex), one "
                        "allocation per resource so only 0 can be presented; "
                        "command list %p queue %p, the three outputs keep zero, "
                        "return E_INVALIDARG (0x80070057)",
                        (const void *)src_res,
                        (unsigned)pArgs->phSurfacesToPresent[0].SubResourceIndex,
                        hCommandList.pDrvPrivate, (void *)queue);
         break;
      case D3D12_PRESENT_REJECT_DST_NOT_CREATED:
         D3D12_LOG_ONCE("destination not created",
                        "pfnPresent: invalid argument: destination resource %p "
                        "is not a created resource (field hDstResource), "
                        "DstSubResourceIndex=%u, command list %p queue %p, the "
                        "three outputs keep zero, return E_INVALIDARG "
                        "(0x80070057)",
                        (const void *)dst_res, (unsigned)pArgs->DstSubResourceIndex,
                        hCommandList.pDrvPrivate, (void *)queue);
         break;
      case D3D12_PRESENT_REJECT_DST_NOT_DISPLAYABLE:
         D3D12_LOG_ONCE("destination not displayable",
                        "pfnPresent: unsupported: destination resource %p "
                        "(ResourceType=%u, heap Flags=0x%x) is not a displayable "
                        "resource (field hDstResource), DstSubResourceIndex=%u, "
                        "command list %p queue %p, the three outputs keep zero, "
                        "return E_INVALIDARG (0x80070057)",
                        (const void *)dst_res, (unsigned)dst_res->type,
                        present_heap_flags(dst_res),
                        (unsigned)pArgs->DstSubResourceIndex,
                        hCommandList.pDrvPrivate, (void *)queue);
         break;
      case D3D12_PRESENT_REJECT_DST_NO_ALLOCATION:
         D3D12_LOG_ONCE("destination no allocation",
                        "pfnPresent: unsupported: displayable destination "
                        "resource %p (heap Flags=0x%x) has no allocation handle "
                        "(field hDstResource hAllocation=0), "
                        "DstSubResourceIndex=%u, command list %p queue %p, the "
                        "three outputs keep zero, return E_INVALIDARG "
                        "(0x80070057)",
                        (const void *)dst_res, present_heap_flags(dst_res),
                        (unsigned)pArgs->DstSubResourceIndex,
                        hCommandList.pDrvPrivate, (void *)queue);
         break;
      case D3D12_PRESENT_REJECT_DST_SUBRESOURCE:
         D3D12_LOG_ONCE("destination sub-resource",
                        "pfnPresent: invalid argument: destination resource %p: "
                        "DstSubResourceIndex=%u (field DstSubResourceIndex), one "
                        "allocation per resource so only 0 can be presented; "
                        "command list %p queue %p, the three outputs keep zero, "
                        "return E_INVALIDARG (0x80070057)",
                        (const void *)dst_res,
                        (unsigned)pArgs->DstSubResourceIndex,
                        hCommandList.pDrvPrivate, (void *)queue);
         break;
      case D3D12_PRESENT_REJECT_BLT_SOURCE_TYPE:
      case D3D12_PRESENT_REJECT_BLT_SOURCE_FORMAT:
      case D3D12_PRESENT_REJECT_BLT_SOURCE_SUBRESOURCE:
         d3d12_log_once("pfnPresent", d3d12_present_reject_name(check.reason),
                        "pfnPresent: unsupported: blt present (Flags=0x%x): "
                        "%s: source resource %p (ResourceType=%u, Format=%u, "
                        "SampleDesc.Count=%u, MipLevels=%u, "
                        "DepthOrArraySize=%u, field "
                        "phSurfacesToPresent[0].hSurface), "
                        "SubResourceIndex=%u, command list %p queue %p, the "
                        "three outputs keep zero, return E_INVALIDARG "
                        "(0x80070057)",
                        (unsigned)pArgs->Flags.Value,
                        d3d12_present_reject_name(check.reason),
                        (const void *)src_res, src.resource_type, src.format,
                        src.samples, src.mip_levels, src.array_size,
                        (unsigned)pArgs->phSurfacesToPresent[0].SubResourceIndex,
                        hCommandList.pDrvPrivate, (void *)queue);
         break;
      case D3D12_PRESENT_OK:
         break;
      }
      d3d12_cmd_list_backend_failed(hCommandList, check.hr);
      return;
   }

   /* 队列的运行时上下文与硬件队列：后端转给 PanVK 一侧，取不到时拒绝（没有上
    * 下文时呈现排不到已提交的渲染之后，交下去会与渲染抢在同一帧上）。 */
   hr = d3d12_queue_present_handles(queue, &rt_context, &hw_queue,
                                    &has_hw_queue);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("queue handles",
                     "pfnPresent: the present handles of queue %p cannot be "
                     "read (field hCommandQueue): hContext=NULL, hHwQueue=NULL, "
                     "HRESULT 0x%08lx; command list %p, the three outputs keep "
                     "zero",
                     (void *)queue, (unsigned long)hr, hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }
   /* hContext 是这一帧所在的上下文（d3d12umddi.h 的 D3D12DDI_PRESENT_CONTEXTS_0051）。
    * 开发板上设备都由 D3D12 的回调传输建出，每条队列的内核上下文都登记了运行时
    * 上下文；查询运行完而上下文为空，只会是组号没有登记或读错，交下去这一帧出不了
    * 画面。PanVK 一侧如实回答（假 kmod 设备上恒为空），拒绝在这里。 */
   if (out_contexts != NULL && rt_context == NULL) {
      D3D12_LOG_ONCE("no runtime context",
                     "pfnPresent: queue %p has no runtime context (field "
                     "hContext): the queue's kernel context has no runtime "
                     "context registered, the present cannot be ordered after "
                     "the queue's work; command list %p, the three outputs "
                     "keep zero, return E_FAIL (0x80004005)",
                     (void *)queue, hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   /* 后端说没有硬件队列时句柄为 0；说有时句柄不该是 0，是 0 也不能交给内核。 */
   use_hw_queue = has_hw_queue && hw_queue != 0;
   if (has_hw_queue && hw_queue == 0) {
      D3D12_LOG_ONCE("hardware queue",
                     "pfnPresent: queue %p reports a hardware queue with "
                     "handle 0 (field hHwQueue), no hardware queue is handed "
                     "to the runtime, command list %p",
                     (void *)queue, hCommandList.pDrvPrivate);
   }

   /* 同步间隔、撕裂标志与脏矩形：只核取值与写日志，不改写入参，也不覆盖同步间隔
    * （SyncIntervalOverrideValid 为假），表外间隔照样由运行时与内核按原值处理。
    * 表外值与撕裂不一致都只写一行，仍然呈现。 */
   interval = d3d12_present_interval_check((uint32_t)pArgs->FlipInterval,
                                           pArgs->Flags.Value);
   flags = d3d12_present_flags(pArgs->Flags.Value);
   dirty = d3d12_present_dirty_rects(pArgs->DirtyRects,
                                     pArgs->pDirtyRects != NULL);

   n = d3d12_log_count("pfnPresent", "presented");

   if (!interval.known) {
      D3D12_LOG_ONCE("interval out of the table",
                     "pfnPresent: unsupported: FlipInterval=%u (field "
                     "FlipInterval, Flags=0x%x AllowTearing=%u) is not one of "
                     "DXGI_DDI_FLIP_INTERVAL_IMMEDIATE (0) to "
                     "DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING (5); the "
                     "value goes to the runtime and the kernel as is, this "
                     "driver does not override it (SyncIntervalOverrideValid=0), "
                     "object: command list %p queue %p src %p, present #%lu",
                     (unsigned)pArgs->FlipInterval,
                     (unsigned)pArgs->Flags.Value,
                     (unsigned)flags.allow_tearing, hCommandList.pDrvPrivate,
                     (void *)queue,
                     (const void *)pArgs->phSurfacesToPresent[0]
                        .hSurface.pDrvPrivate,
                     n);
   }
   if (interval.tearing_mismatch) {
      D3D12_LOG_ONCE("tearing mismatch",
                     "pfnPresent: Flags.AllowTearing=%u with FlipInterval=%u "
                     "(%s) (field Flags.AllowTearing, FlipInterval): tearing "
                     "needs AllowTearing together with "
                     "DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING (5), this "
                     "driver rewrites neither; object: command list %p queue %p "
                     "src %p, present #%lu",
                     (unsigned)flags.allow_tearing,
                     (unsigned)pArgs->FlipInterval,
                     d3d12_present_interval_name(interval.interval),
                     hCommandList.pDrvPrivate, (void *)queue,
                     (const void *)pArgs->phSurfacesToPresent[0]
                        .hSurface.pDrvPrivate,
                     n);
   }

   /* Blt 呈现：内核只在登记过拷贝模板的普通上下文上执行 Blt 类呈现，先保证队列
    * 的上下文已登记；源不是可显示资源时拷进中转资源。
    *
    * 失败的两类处理不同。pfnPresent 没有返回值，报给运行时的唯一途径是命令列表的
    * 错误回调，而运行时随后把设备当作移除（开发板实测：首次 Present 回
    * 0x80004005，之后 0x88760827）。因此只丢这一帧、不报错误：登记失败时仍然
    * 交出（内核返回 STATUS_NOT_SUPPORTED，只丢这一帧，原因已写）；中转资源取不到
    * （显存不足等）时三个出参保持零值。只有命令缓冲本身录坏了（屏障或拷贝的录制
    * 失败）才报，这张列表已不能执行。 */
   src_allocation = check.src_allocation;
   if (blt) {
      bool record_failed = false;

      present_blt_order(dev, cmdbuf, hCommandList);
      (void)d3d12_present_blt_register(dev, queue);
      if (check.staging) {
         src_allocation = present_blt_stage(dev, cmdbuf, queue, src_res, &check,
                                            hCommandList, &hr, &record_failed,
                                            &staging);
         if (src_allocation == 0) {
            if (record_failed)
               d3d12_cmd_list_backend_failed(hCommandList, hr);
            return;
         }
      }
   }

   /* 源与目的各写各资源所在堆的分配句柄（源经中转时写中转资源的）；目的只在
    * hDstResource 非空时写。只有经中转时录了拷贝，AddedGpuWork 为真；
    * BackBufferMultiplicity 按一个缓冲写 1。同步间隔不覆盖
    * （SyncIntervalOverrideValid 为假，取值留 0，由运行时按内核能力决定撕裂）。 */
   out_present->BroadcastSrcAllocation[0] = src_allocation;
   if (check.has_dst)
      out_present->BroadcastDstAllocation[0] = check.dst_allocation;
   out_present->AddedGpuWork = staging != NULL ? TRUE : FALSE;
   out_present->BackBufferMultiplicity = 1;
   out_present->SyncIntervalOverrideValid = FALSE;
   out_present->SyncIntervalOverride = DXGI_DDI_FLIP_INTERVAL_IMMEDIATE;

   if (out_contexts != NULL) {
      out_contexts->hContext = rt_context;
      out_contexts->BroadcastContextCount = 0;
   }
   if (out_hwqueues != NULL) {
      if (use_hw_queue) {
         out_hwqueues->BroadcastQueueCount = 1;
         out_hwqueues->hHwQueues[0] = (HANDLE)(UINT_PTR)hw_queue;
      }
   }

   /* 日志节奏：前 8 次与参数变化时写全参数行，之后每 600 次写一行计数，详细
    * 开关下每次都写。签名把三个出参与入参一起混进去，换缓冲、换队列、换目的都
    * 算参数变化。脏矩形与 OptimizeForComposition 不进签名：脏矩形每帧都可能变，
    * 混进去会让全参数行每帧写一行；两者只进详细行。计数器登记失败时
    * d3d12_log_count 返回 0，按"未计数"处理照写全参数行。 */
   signature = 0xcbf29ce484222325ull;
   signature = present_sign_mix(signature, (uintptr_t)hCommandList.pDrvPrivate);
   signature = present_sign_mix(signature, (uintptr_t)queue);
   signature = present_sign_mix(signature,
                                (uintptr_t)pArgs->phSurfacesToPresent[0]
                                   .hSurface.pDrvPrivate);
   signature = present_sign_mix(
      signature, (uintptr_t)pArgs->phSurfacesToPresent[0].SubResourceIndex);
   signature = present_sign_mix(signature, (uintptr_t)dst_res);
   signature = present_sign_mix(signature, (uintptr_t)pArgs->DstSubResourceIndex);
   signature = present_sign_mix(signature, (uintptr_t)src_allocation);
   signature = present_sign_mix(signature, (uintptr_t)check.dst_allocation);
   signature = present_sign_mix(signature, (uintptr_t)pArgs->Flags.Value);
   signature = present_sign_mix(signature, (uintptr_t)pArgs->FlipInterval);
   signature = present_sign_mix(signature, (uintptr_t)pArgs->VidPnSourceID);
   signature = present_sign_mix(signature,
                                (uintptr_t)pArgs->PrivateDriverDataSize);
   signature = present_sign_mix(signature, (uintptr_t)rt_context);
   signature = present_sign_mix(signature, hw_queue);

   if (n <= D3D12_PRESENT_LOG_FIRST || !present_signature_valid ||
       signature != present_signature || d3d12_log_verbose_enabled()) {
      d3d12_log("pfnPresent: src=%p sub-resource %u hSrcAllocation=0x%08x%s, "
                "dst=%p hDstAllocation=0x%08x, FlipInterval=%u (%s) Flags=0x%x "
                "AllowTearing=%u VidPnSourceID=%u PrivateDriverDataSize=%u; "
                "hContext=%p hHwQueue=%p, AddedGpuWork=%u "
                "BackBufferMultiplicity=1 SyncIntervalOverrideValid=0; "
                "command list %p queue %p, present #%lu",
                (const void *)pArgs->phSurfacesToPresent[0].hSurface.pDrvPrivate,
                (unsigned)pArgs->phSurfacesToPresent[0].SubResourceIndex,
                (unsigned)src_allocation,
                staging != NULL ? " (blt staging)" : "",
                (const void *)dst_res,
                (unsigned)check.dst_allocation, (unsigned)pArgs->FlipInterval,
                d3d12_present_interval_name(pArgs->FlipInterval),
                (unsigned)pArgs->Flags.Value, (unsigned)flags.allow_tearing,
                (unsigned)pArgs->VidPnSourceID,
                (unsigned)pArgs->PrivateDriverDataSize, rt_context,
                use_hw_queue ? (void *)(UINT_PTR)hw_queue : NULL,
                staging != NULL ? 1u : 0u, hCommandList.pDrvPrivate,
                (void *)queue, n);
   } else if (n % D3D12_PRESENT_LOG_EVERY == 0) {
      d3d12_log("pfnPresent: %lu presents so far, the parameters are unchanged "
                "since the last full line: src=%p hSrcAllocation=0x%08x "
                "dst=%p hDstAllocation=0x%08x hContext=%p hHwQueue=%p, "
                "command list %p queue %p",
                n,
                (const void *)pArgs->phSurfacesToPresent[0].hSurface.pDrvPrivate,
                (unsigned)src_allocation, (const void *)dst_res,
                (unsigned)check.dst_allocation, rt_context,
                use_hw_queue ? (void *)(UINT_PTR)hw_queue : NULL,
                hCommandList.pDrvPrivate, (void *)queue);
   }

   /* 脏矩形、OptimizeForComposition 与每一位标志只进详细行：它们每帧都可能变，
    * 写进全参数行会让日志每帧一行。个数非 0 而数组为空是运行时的问题，同一行里
    * 标出来，呈现照做（本驱动不按脏矩形裁剪）。 */
   d3d12_log_verbose("pfnPresent: OptimizeForComposition=%u DirtyRects=%u "
                     "pDirtyRects=%p%s, Flags bits blt=%u flip=%u "
                     "prefer-right=%u temporary-mono=%u allow-tearing=%u "
                     "allow-flexible-refresh=%u no-scanout-transform=%u "
                     "reserved=0x%x; command list %p queue %p",
                     (unsigned)pArgs->OptimizeForComposition, dirty.count,
                     (const void *)pArgs->pDirtyRects,
                     dirty.inconsistent
                        ? " (DirtyRects is not zero but the array is NULL, the "
                          "rects are ignored)"
                        : "",
                     (unsigned)flags.blt, (unsigned)flags.flip,
                     (unsigned)flags.prefer_right,
                     (unsigned)flags.temporary_mono,
                     (unsigned)flags.allow_tearing,
                     (unsigned)flags.allow_flexible_refresh,
                     (unsigned)flags.no_scanout_transform,
                     flags.reserved_bits, hCommandList.pDrvPrivate,
                     (void *)queue);

   present_signature = signature;
   present_signature_valid = true;
}

UINT APIENTRY
d3d12_present_private_data_size(D3D12DDI_HDEVICE hDevice,
                                const D3D12DDIARG_PRESENT_0001 *pArgs)
{
   (void)hDevice;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnGetPresentPrivateDriverDataSize: invalid argument: "
                     "pArgs is NULL, no private data is asked, return 0");
      return 0;
   }

   /* 内核的翻页呈现不读呈现用的私有数据（模块文档
    * rk3588gpu-win/docs/display/present/flip-present/）：帧进来时不写 DMA、不生成 GPU 命令，
    * 驱动也就不需要这一块。标志与面数留给上板核对运行时问的是哪一路。 */
   D3D12_LOG_ONCE("answered",
                  "pfnGetPresentPrivateDriverDataSize: Flags=0x%x "
                  "SurfacesToPresent=%u FlipInterval=%u VidPnSourceID=%u, the "
                  "driver asks for no private data, return 0",
                  (unsigned)pArgs->Flags.Value,
                  (unsigned)pArgs->SurfacesToPresent,
                  (unsigned)pArgs->FlipInterval,
                  (unsigned)pArgs->VidPnSourceID);
   return 0;
}

/* ---- 命令列表 Blt --------------------------------------------------------- */

/* 两端格式在图像布局下的特性位：pipe 格式与建图像用的同一个
 * （d3d12_format_resource_pipe，描述带深度模板标志时取 DS 一侧），按图像选中的
 * 布局取线性或最优那一组。后端没有这一项或查询失败时记 0：blit 一路随之按
 * "格式不能 blit"拒绝，与 PanVK 查不到该格式的特性时的行为一致。 */
static uint64_t
present_blt_features(struct d3d12_device *dev,
                     const struct d3d12_resource *resource)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc =
      d3d12_resource_desc(resource);
   struct d3d12_format_features features;
   bool depth_stencil;
   enum pipe_format pipe;

   if (dev->backend == NULL || dev->backend->format_features == NULL)
      return 0;
   depth_stencil = ((unsigned)desc->Flags &
                    (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0;
   pipe = d3d12_format_resource_pipe(desc->Format, depth_stencil);
   if (FAILED(dev->backend->format_features(dev, (uint32_t)pipe, &features)))
      return 0;
   return resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR
             ? features.linear_tiling
             : features.optimal_tiling;
}

/* Blt 的一端：句柄解引用成资源对象并核对。句柄为空、对象没有建出、不是纹理
 * （一维、二维、三维之外的类型）或没有后端图像时写一行原因（对象、字段与取值，
 * 同一端只写第一次）、按命令列表的错误回调报 E_INVALIDARG、回假。side 是日志里
 * 的 "source"/"destination"，field 是对应的 DDI 字段名 "Src"/"Dst"。 */
static bool
present_blt_side(D3D12DDI_HCOMMANDLIST hCommandList, const char *side,
                 D3D12DDI_HRESOURCE handle, struct d3d12_resource **out)
{
   struct d3d12_resource *resource =
      (struct d3d12_resource *)handle.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   char key[48];

   desc = resource != NULL ? d3d12_resource_desc(resource) : NULL;
   if (resource == NULL || !d3d12_resource_is_created(resource) ||
       desc == NULL || (desc->ResourceType != D3D12DDI_RT_TEXTURE1D &&
                        desc->ResourceType != D3D12DDI_RT_TEXTURE2D &&
                        desc->ResourceType != D3D12DDI_RT_TEXTURE3D) ||
       resource->texture.image == NULL) {
      snprintf(key, sizeof(key), "blt %s resource", side);
      d3d12_log_once("pfnBlt", key,
                     "pfnBlt: invalid argument: %s resource %p is not a "
                     "created texture (field h%sResource), command list %p, "
                     "the blt is not recorded, report E_INVALIDARG "
                     "(0x80070057)",
                     side, (const void *)resource,
                     strcmp(side, "source") == 0 ? "Src" : "Dst",
                     hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return false;
   }
   *out = resource;
   return true;
}

void APIENTRY
d3d12_present_blt(D3D12DDI_HCOMMANDLIST hCommandList,
                  const D3D12DDIARG_BLT *pArgs)
{
   struct d3d12_present_blt_input input;
   struct d3d12_present_blt_plan plan;
   const D3D12DDIARG_CREATERESOURCE_0109 *src_desc, *dst_desc;
   struct d3d12_resource *src, *dst;
   struct d3d12_device *dev = NULL;
   void *cmdbuf = NULL;
   const char *backend_item;
   const char *path_name;
   enum d3d12_present_blt_error err;
   HRESULT hr;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("blt null args",
                     "pfnBlt: invalid argument: pArgs is NULL (field pArgs), "
                     "command list %p, the blt is not recorded, report "
                     "E_INVALIDARG (0x80070057)",
                     hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return;
   }

   /* 关键行：第一次调用写全参数，之后只在详细开关下写。 */
   d3d12_log_first("pfnBlt", "call",
                   "pfnBlt: command list %p: hSrcResource=%p "
                   "SrcSubresource=%u src=[%u,%u,%u,%u] hDstResource=%p "
                   "DstSubresource=%u dst=[%u,%u,%u,%u] Flags=0x%x Rotate=%u",
                   hCommandList.pDrvPrivate,
                   (const void *)pArgs->hSrcResource.pDrvPrivate,
                   (unsigned)pArgs->SrcSubresource, (unsigned)pArgs->SrcLeft,
                   (unsigned)pArgs->SrcTop, (unsigned)pArgs->SrcRight,
                   (unsigned)pArgs->SrcBottom,
                   (const void *)pArgs->hDstResource.pDrvPrivate,
                   (unsigned)pArgs->DstSubresource, (unsigned)pArgs->DstLeft,
                   (unsigned)pArgs->DstTop, (unsigned)pArgs->DstRight,
                   (unsigned)pArgs->DstBottom, (unsigned)pArgs->Flags.Value,
                   (unsigned)pArgs->Rotate);

   /* 命令列表：Bundle 与已关闭的列表由公共解析写原因并回假。Blt 往命令缓冲写
    * 命令，开着的渲染通道在回真之前结束。 */
   if (!d3d12_cmd_list_recording_target(hCommandList, "pfnBlt", &dev, &cmdbuf))
      return;

   if (!present_blt_side(hCommandList, "source", pArgs->hSrcResource, &src) ||
       !present_blt_side(hCommandList, "destination", pArgs->hDstResource,
                         &dst))
      return;

   /* 计划：路径与矩形由纯函数头判定；两端特性位由本文件按图像布局查出。 */
   src_desc = d3d12_resource_desc(src);
   dst_desc = d3d12_resource_desc(dst);
   memset(&input, 0, sizeof(input));
   input.args = pArgs;
   input.src = src_desc;
   input.dst = dst_desc;
   input.same_resource = src == dst;
   input.src_features = present_blt_features(dev, src);
   input.dst_features = present_blt_features(dev, dst);
   err = d3d12_present_blt_plan_make(&input, &plan);
   if (err != D3D12_PRESENT_BLT_OK) {
      d3d12_log_once("pfnBlt", d3d12_present_blt_error_name(err),
                     "pfnBlt: %s: source %p format=%u samples=%u "
                     "subresource=%u rect=[%u,%u,%u,%u] features=0x%llx, "
                     "destination %p format=%u samples=%u subresource=%u "
                     "rect=[%u,%u,%u,%u] features=0x%llx, Flags=0x%x "
                     "Rotate=%u, command list %p, the blt is not recorded, "
                     "report E_INVALIDARG (0x80070057)",
                     d3d12_present_blt_error_name(err), (const void *)src,
                     (unsigned)src_desc->Format,
                     (unsigned)src_desc->SampleDesc.Count,
                     (unsigned)pArgs->SrcSubresource, (unsigned)pArgs->SrcLeft,
                     (unsigned)pArgs->SrcTop, (unsigned)pArgs->SrcRight,
                     (unsigned)pArgs->SrcBottom,
                     (unsigned long long)input.src_features,
                     (const void *)dst, (unsigned)dst_desc->Format,
                     (unsigned)dst_desc->SampleDesc.Count,
                     (unsigned)pArgs->DstSubresource, (unsigned)pArgs->DstLeft,
                     (unsigned)pArgs->DstTop, (unsigned)pArgs->DstRight,
                     (unsigned)pArgs->DstBottom,
                     (unsigned long long)input.dst_features,
                     (unsigned)pArgs->Flags.Value, (unsigned)pArgs->Rotate,
                     hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return;
   }

   /* 要线性过滤而源没有线性过滤特性：降为点采样（计划已改），写一行原因。
    * 拉伸结果仍正确，只是不平滑。 */
   if (plan.filter_degraded) {
      d3d12_log_once("pfnBlt", "blt filter degraded",
                     "pfnBlt: source format %u has no linear filter feature "
                     "(features 0x%llx), the stretch uses point sampling",
                     (unsigned)src_desc->Format,
                     (unsigned long long)input.src_features);
   }

   /* 按路径录进命令缓冲：三条路的区域各换算成后端表收的结构，后端缺失报
    * E_FAIL，后端失败报它的 HRESULT（列表进入出错态）。 */
   hr = S_OK;
   backend_item = NULL;
   path_name = NULL;
   switch (plan.path) {
   case D3D12_PRESENT_BLT_COPY: {
      struct d3d12_draw_image_copy region;

      memset(&region, 0, sizeof(region));
      region.src_aspects = plan.src_aspects;
      region.src_mip_level = plan.src_mip;
      region.src_base_array_layer = plan.src_layer;
      region.src_layer_count = 1;
      region.src_offset[0] = (int32_t)pArgs->SrcLeft;
      region.src_offset[1] = (int32_t)pArgs->SrcTop;
      region.dst_aspects = plan.dst_aspects;
      region.dst_mip_level = plan.dst_mip;
      region.dst_base_array_layer = plan.dst_layer;
      region.dst_layer_count = 1;
      region.dst_offset[0] = (int32_t)pArgs->DstLeft;
      region.dst_offset[1] = (int32_t)pArgs->DstTop;
      region.extent[0] = pArgs->SrcRight - pArgs->SrcLeft;
      region.extent[1] = pArgs->SrcBottom - pArgs->SrcTop;
      region.extent[2] = 1;
      backend_item = "cmd_copy_image";
      path_name = "copy";
      if (dev->backend == NULL || dev->backend->cmd->cmd_copy_image == NULL) {
         D3D12_LOG_ONCE("blt no backend",
                        "pfnBlt: this build has no cmd_copy_image backend, "
                        "the blt on command list %p is not recorded, report "
                        "E_FAIL (0x80004005)",
                        hCommandList.pDrvPrivate);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
      hr = dev->backend->cmd->cmd_copy_image(dev, cmdbuf, src->texture.image,
                                        dst->texture.image, 1, &region);
      break;
   }
   case D3D12_PRESENT_BLT_BLIT: {
      struct d3d12_present_image_blit region;

      memset(&region, 0, sizeof(region));
      region.src_aspects = plan.src_aspects;
      region.src_mip_level = plan.src_mip;
      region.src_base_array_layer = plan.src_layer;
      region.src_layer_count = 1;
      region.src_rect[0][0] = plan.src_rect[0][0];
      region.src_rect[0][1] = plan.src_rect[0][1];
      region.src_rect[0][2] = plan.src_rect[0][2];
      region.src_rect[1][0] = plan.src_rect[1][0];
      region.src_rect[1][1] = plan.src_rect[1][1];
      region.src_rect[1][2] = plan.src_rect[1][2];
      region.dst_aspects = plan.dst_aspects;
      region.dst_mip_level = plan.dst_mip;
      region.dst_base_array_layer = plan.dst_layer;
      region.dst_layer_count = 1;
      region.dst_rect[0][0] = plan.dst_rect[0][0];
      region.dst_rect[0][1] = plan.dst_rect[0][1];
      region.dst_rect[0][2] = plan.dst_rect[0][2];
      region.dst_rect[1][0] = plan.dst_rect[1][0];
      region.dst_rect[1][1] = plan.dst_rect[1][1];
      region.dst_rect[1][2] = plan.dst_rect[1][2];
      backend_item = "cmd_blit_image";
      path_name = "blit";
      if (dev->backend == NULL || dev->backend->present->cmd_blit_image == NULL) {
         D3D12_LOG_ONCE("blt no backend",
                        "pfnBlt: this build has no cmd_blit_image backend, "
                        "the blt on command list %p is not recorded, report "
                        "E_FAIL (0x80004005)",
                        hCommandList.pDrvPrivate);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
      hr = dev->backend->present->cmd_blit_image(dev, cmdbuf, src->texture.image,
                                        dst->texture.image, 1, &region,
                                        plan.filter);
      break;
   }
   case D3D12_PRESENT_BLT_RESOLVE: {
      struct d3d12_draw_image_resolve region;

      memset(&region, 0, sizeof(region));
      region.src_aspects = plan.src_aspects;
      region.src_mip_level = plan.src_mip;
      region.src_base_array_layer = plan.src_layer;
      region.src_layer_count = 1;
      region.src_offset[0] = (int32_t)pArgs->SrcLeft;
      region.src_offset[1] = (int32_t)pArgs->SrcTop;
      region.dst_aspects = plan.dst_aspects;
      region.dst_mip_level = plan.dst_mip;
      region.dst_base_array_layer = plan.dst_layer;
      region.dst_layer_count = 1;
      region.dst_offset[0] = (int32_t)pArgs->DstLeft;
      region.dst_offset[1] = (int32_t)pArgs->DstTop;
      region.extent[0] = pArgs->SrcRight - pArgs->SrcLeft;
      region.extent[1] = pArgs->SrcBottom - pArgs->SrcTop;
      region.extent[2] = 1;
      region.mode = D3D12_DRAW_RESOLVE_MODE_AVERAGE;
      region.stencil_mode = D3D12_DRAW_RESOLVE_MODE_NONE;
      region.flags = 0;
      backend_item = "cmd_resolve_image";
      path_name = "resolve";
      if (dev->backend == NULL || dev->backend->cmd->cmd_resolve_image == NULL) {
         D3D12_LOG_ONCE("blt no backend",
                        "pfnBlt: this build has no cmd_resolve_image backend, "
                        "the blt on command list %p is not recorded, report "
                        "E_FAIL (0x80004005)",
                        hCommandList.pDrvPrivate);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
      hr = dev->backend->cmd->cmd_resolve_image(dev, cmdbuf, src->texture.image,
                                           dst->texture.image, &region);
      break;
   }
   }

   if (FAILED(hr)) {
      D3D12_LOG_ONCE("blt backend failed",
                     "pfnBlt: command list %p: backend %s returned HRESULT "
                     "0x%08lx, the blt is not recorded",
                     hCommandList.pDrvPrivate, backend_item,
                     (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }

   d3d12_log_verbose("pfnBlt: command list %p: %s recorded: source %p "
                     "subresource %u, destination %p subresource %u, "
                     "filter %u",
                     hCommandList.pDrvPrivate, path_name, (const void *)src,
                     (unsigned)pArgs->SrcSubresource, (const void *)dst,
                     (unsigned)pArgs->DstSubresource, (unsigned)plan.filter);
}
