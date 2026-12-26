/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 三种状态对象的实现（模块文档 rk3588gpu-win/docs/d3d12/gfx-pipelines/state-objects/）。
 * 设备核心表项、对象布局与建成行见 d3d12_state_objects.h。
 *
 * 三种对象走同一份代码，差别只在描述结构与建成行的字段。本文件用
 * struct state_object_ops 把这几处差异集中起来：大小、建成标记、存活计数的
 * 种类与打印函数。三组入口因此只做类型转换。
 *
 * 建立入口只复制描述，不按枚举值域校验字段：字段的取值规则只在翻译模块
 * （d3d12_blend_vk.c、d3d12_depth_stencil_vk.c、d3d12_rasterizer_vk.c）里，
 * 建图形管线状态时按被使用的字段判。原因：开发板实测运行时对经
 * pfnSetErrorCb 报告的错误以 0x887A0020 移除设备，建状态对象时的任何拒绝都会
 * 移除设备；vkd3d-proton 建这三种状态同样不校验。库引用也原样保存，建管线
 * 状态时判。入口只拒绝没法复制的调用（设备、私有内存或描述为空）。
 *
 * 文档：D12-PSO-STOBJ
 */

#include "d3d12_state_objects.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_device.h"
#include "d3d12_log.h"

/* 三种对象的建成标记。销毁时据此判断对象是否建成过。 */
#define D3D12_BLEND_STATE_MAGIC 0x444E4C42u         /* 'BLND' 按小端读成的值 */
#define D3D12_DEPTH_STENCIL_STATE_MAGIC 0x53545344u /* 'DSTS' */
#define D3D12_RASTERIZER_STATE_MAGIC 0x54534152u    /* 'RAST' */

/* 三种对象共同的头部：建成标记与设备对象指针。描述副本紧跟头部。 */
struct state_object_header {
   unsigned magic;
   struct d3d12_device *device; /* 存活计数的归属 */
};

/* 三种对象：头部加整份描述副本。描述里的 LibraryReference 一并复制，由图形
 * 管线状态判它空不空，不存后端对象。 */
struct d3d12_blend_state {
   struct state_object_header header;
   D3D12DDI_BLEND_DESC_0010 desc;
};

struct d3d12_depth_stencil_state {
   struct state_object_header header;
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc;
};

struct d3d12_rasterizer_state {
   struct state_object_header header;
   D3D12DDI_RASTERIZER_DESC_0102 desc;
};

/* 描述副本的起点由头部大小决定，查询函数按字段取值。两条路径必须一致。 */
typedef char d3d12_blend_state_desc_offset_check
   [(offsetof(struct d3d12_blend_state, desc) ==
     sizeof(struct state_object_header))
      ? 1
      : -1];
typedef char d3d12_depth_stencil_state_desc_offset_check
   [(offsetof(struct d3d12_depth_stencil_state, desc) ==
     sizeof(struct state_object_header))
      ? 1
      : -1];
typedef char d3d12_rasterizer_state_desc_offset_check
   [(offsetof(struct d3d12_rasterizer_state, desc) ==
     sizeof(struct state_object_header))
      ? 1
      : -1];

/* 打印函数：写出这种对象的建成行。 */
typedef void (*state_object_print_fn)(const char *member, const void *object);

struct state_object_ops {
   const char *member; /* 设备核心表项名，日志行的开头 */
   unsigned magic;
   enum d3d12_device_live_kind live_kind;
   SIZE_T object_size;  /* 私有内存的字节数：头部加描述 */
   size_t desc_size;    /* 描述副本的字节数 */
   state_object_print_fn print;
};

void
d3d12_state_object_report_error(struct d3d12_device *dev, const char *member,
                                HRESULT hr)
{
   if (dev->um_callbacks.pfnSetErrorCb != NULL) {
      dev->um_callbacks.pfnSetErrorCb(dev->hRTDevice, hr);
      return;
   }
   d3d12_log_once(member, "no set error callback",
                  "%s: device %p has no pfnSetErrorCb, the error 0x%08x is only "
                  "written to the log",
                  member, (void *)dev, (unsigned)hr);
}

static void
blend_print(const char *member, const void *object_ptr)
{
   const struct d3d12_blend_state *state = object_ptr;
   const D3D12DDI_BLEND_DESC_0010 *desc = &state->desc;
   void (*out)(const char *fmt, ...);
   int key_line;
   unsigned i;

   /* 整组（建成行、八个渲染目标行与"RT[1..7] are not used"行）一次判定：游戏
    * 一局要建几百个 blend 状态（文明 6 一局这一组占 320 行），本进程前 8 个写
    * 关键行，之后详细开关下写详细行、关闭时只计数（d3d12_log_first_n_wanted）。
    * 组内不拆开判定，同一对象的几行级别相同。 */
   if (!d3d12_log_first_n_wanted(member, "blend state", &key_line))
      return;
   out = key_line ? d3d12_log : d3d12_log_verbose;

   /* 八个渲染目标逐项写一行：全部字段写进一行会超过单行的字节预算，行会被
    * 截断，末尾的渲染目标因此丢字段。IndependentBlendEnable=0 时其余七项的
    * 取值不参与校验，照样写出，供开发板上核对运行时给的值。 */
   out("%s: blend state %p created: AlphaToCoverageEnable=%u, "
       "IndependentBlendEnable=%u, render targets=%u, "
       "LibraryReference.hLibrary=%p, PipelineIndex=%u",
       member, (void *)state, (unsigned)desc->AlphaToCoverageEnable,
       (unsigned)desc->IndependentBlendEnable,
       (unsigned)D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT,
       (void *)desc->LibraryReference.hLibrary.pDrvPrivate,
       (unsigned)desc->LibraryReference.PipelineIndex);
   for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      const D3D12DDI_RENDER_TARGET_BLEND_DESC *rt = &desc->RenderTarget[i];

      out("%s: blend state %p: RT[%u]: BlendEnable=%u, "
          "LogicOpEnable=%u, SrcBlend=%u, DestBlend=%u, BlendOp=%u, "
          "SrcBlendAlpha=%u, DestBlendAlpha=%u, BlendOpAlpha=%u, "
          "LogicOp=%u, WriteMask=0x%02x",
          member, (void *)state, i, (unsigned)rt->BlendEnable,
          (unsigned)rt->LogicOpEnable, (unsigned)rt->SrcBlend,
          (unsigned)rt->DestBlend, (unsigned)rt->BlendOp,
          (unsigned)rt->SrcBlendAlpha, (unsigned)rt->DestBlendAlpha,
          (unsigned)rt->BlendOpAlpha, (unsigned)rt->LogicOp,
          (unsigned)rt->RenderTargetWriteMask);
   }
   if (!desc->IndependentBlendEnable) {
      out("%s: blend state %p: RT[1..7] are not used, "
          "IndependentBlendEnable=0 reuses the first render target entry",
          member, (void *)state);
   }
}

static void
depth_stencil_print(const char *member, const void *object_ptr)
{
   const struct d3d12_depth_stencil_state *state = object_ptr;
   const D3D12DDI_DEPTH_STENCIL_DESC_0095 *desc = &state->desc;

   d3d12_log("%s: depth stencil state %p created: DepthEnable=%u, "
             "DepthWriteMask=%u, DepthFunc=%u, StencilEnable=%u, "
             "FrontEnable=%u, BackEnable=%u, "
             "FrontFaceStencilReadMask=0x%02x, "
             "FrontFaceStencilWriteMask=0x%02x, "
             "BackFaceStencilReadMask=0x%02x, "
             "BackFaceStencilWriteMask=0x%02x, "
             "FrontFace: StencilFailOp=%u, StencilDepthFailOp=%u, "
             "StencilPassOp=%u, StencilFunc=%u, "
             "BackFace: StencilFailOp=%u, StencilDepthFailOp=%u, "
             "StencilPassOp=%u, StencilFunc=%u, DepthBoundsTestEnable=%u, "
             "LibraryReference.hLibrary=%p, PipelineIndex=%u",
             member, (void *)state, (unsigned)desc->DepthEnable,
             (unsigned)desc->DepthWriteMask, (unsigned)desc->DepthFunc,
             (unsigned)desc->StencilEnable, (unsigned)desc->FrontEnable,
             (unsigned)desc->BackEnable,
             (unsigned)desc->FrontFaceStencilReadMask,
             (unsigned)desc->FrontFaceStencilWriteMask,
             (unsigned)desc->BackFaceStencilReadMask,
             (unsigned)desc->BackFaceStencilWriteMask,
             (unsigned)desc->FrontFace.StencilFailOp,
             (unsigned)desc->FrontFace.StencilDepthFailOp,
             (unsigned)desc->FrontFace.StencilPassOp,
             (unsigned)desc->FrontFace.StencilFunc,
             (unsigned)desc->BackFace.StencilFailOp,
             (unsigned)desc->BackFace.StencilDepthFailOp,
             (unsigned)desc->BackFace.StencilPassOp,
             (unsigned)desc->BackFace.StencilFunc,
             (unsigned)desc->DepthBoundsTestEnable,
             (void *)desc->LibraryReference.hLibrary.pDrvPrivate,
             (unsigned)desc->LibraryReference.PipelineIndex);
}

static void
rasterizer_print(const char *member, const void *object_ptr)
{
   const struct d3d12_rasterizer_state *state = object_ptr;
   const D3D12DDI_RASTERIZER_DESC_0102 *desc = &state->desc;

   d3d12_log("%s: rasterizer state %p created: FillMode=%u, CullMode=%u, "
             "FrontCounterClockwise=%u, DepthBias=%.9g, DepthBiasClamp=%.9g, "
             "SlopeScaledDepthBias=%.9g, DepthClipEnable=%u, ScissorEnable=%u, "
             "LineRasterizationMode=%u, ForcedSampleCount=%u, "
             "ConservativeRasterizationMode=%u, "
             "LibraryReference.hLibrary=%p, PipelineIndex=%u",
             member, (void *)state, (unsigned)desc->FillMode,
             (unsigned)desc->CullMode, (unsigned)desc->FrontCounterClockwise,
             (double)desc->DepthBias, (double)desc->DepthBiasClamp,
             (double)desc->SlopeScaledDepthBias,
             (unsigned)desc->DepthClipEnable, (unsigned)desc->ScissorEnable,
             (unsigned)desc->LineRasterizationMode,
             (unsigned)desc->ForcedSampleCount,
             (unsigned)desc->ConservativeRasterizationMode,
             (void *)desc->LibraryReference.hLibrary.pDrvPrivate,
             (unsigned)desc->LibraryReference.PipelineIndex);
}

static const struct state_object_ops blend_ops = {
   .member = "pfnCreateBlendState",
   .magic = D3D12_BLEND_STATE_MAGIC,
   .live_kind = D3D12_DEVICE_LIVE_BLEND_STATE,
   .object_size = sizeof(struct d3d12_blend_state),
   .desc_size = sizeof(D3D12DDI_BLEND_DESC_0010),
   .print = blend_print,
};

static const struct state_object_ops depth_stencil_ops = {
   .member = "pfnCreateDepthStencilState",
   .magic = D3D12_DEPTH_STENCIL_STATE_MAGIC,
   .live_kind = D3D12_DEVICE_LIVE_DEPTH_STENCIL_STATE,
   .object_size = sizeof(struct d3d12_depth_stencil_state),
   .desc_size = sizeof(D3D12DDI_DEPTH_STENCIL_DESC_0095),
   .print = depth_stencil_print,
};

static const struct state_object_ops rasterizer_ops = {
   .member = "pfnCreateRasterizerState",
   .magic = D3D12_RASTERIZER_STATE_MAGIC,
   .live_kind = D3D12_DEVICE_LIVE_RASTERIZER_STATE,
   .object_size = sizeof(struct d3d12_rasterizer_state),
   .desc_size = sizeof(D3D12DDI_RASTERIZER_DESC_0102),
   .print = rasterizer_print,
};

/* pfnCalcPrivate*Size 的共用实现：大小只取决于对象类型，与描述的内容无关。
 * 描述为空的调用由建立入口拒绝。 */
static SIZE_T
state_object_calc_private_size(const struct state_object_ops *ops,
                               const void *desc)
{
   (void)desc;
   return ops->object_size;
}

/* 三个创建入口的共用实现。设备为空时只写一行（没有可报告的设备）；私有内存或
 * 描述为空时经 pfnSetErrorCb 报告 E_INVALIDARG。其余调用一律复制描述并建成：
 * 字段的取值与库引用都在建图形管线状态时判。拒绝的调用不写私有内存。 */
static void
state_object_create(D3D12DDI_HDEVICE hDevice, const void *desc, void *object,
                    const struct state_object_ops *ops)
{
   struct d3d12_device *dev = hDevice.pDrvPrivate;
   struct state_object_header *header = object;

   if (dev == NULL) {
      d3d12_log_once(ops->member, "null device",
                     "%s: invalid argument: hDevice is NULL, the state object "
                     "%p is not created and no error is reported to the runtime",
                     ops->member, object);
      return;
   }
   if (object == NULL) {
      d3d12_log_once(ops->member, "null private memory",
                     "%s: invalid argument: pDrvPrivate is NULL, E_INVALIDARG "
                     "(0x80070057) reported to the runtime",
                     ops->member);
      d3d12_state_object_report_error(dev, ops->member, E_INVALIDARG);
      return;
   }
   if (desc == NULL) {
      d3d12_log_once(ops->member, "null description",
                     "%s: state object %p rejected: the description is NULL, "
                     "E_INVALIDARG (0x80070057) reported to the runtime",
                     ops->member, object);
      d3d12_state_object_report_error(dev, ops->member, E_INVALIDARG);
      return;
   }
   memset(object, 0, ops->object_size);
   header->magic = ops->magic;
   header->device = dev;
   memcpy((unsigned char *)object + sizeof(struct state_object_header), desc,
          ops->desc_size);
   d3d12_device_live_add(dev, ops->live_kind, 1);
   ops->print(ops->member, object);
}

/* 三个销毁入口的共用实现。没有建成标记时只写原因，不改计数。 */
static void
state_object_destroy(const struct state_object_ops *ops, void *object)
{
   struct state_object_header *header = object;

   if (object == NULL) {
      d3d12_log_once(ops->member, "null handle",
                     "%s: invalid argument: the state object handle is NULL, "
                     "nothing is released",
                     ops->member);
      return;
   }
   if (header->magic != ops->magic) {
      d3d12_log_once(ops->member, "not created",
                     "%s: state object %p has no created marker "
                     "(magic=0x%08x, expected 0x%08x), the creation did not "
                     "succeed and nothing is released",
                     ops->member, object, header->magic, ops->magic);
      return;
   }
   d3d12_device_live_remove(header->device, ops->live_kind, 1);
   header->magic = 0;
}

SIZE_T
d3d12_blend_state_private_size(const D3D12DDI_BLEND_DESC_0010 *pDesc)
{
   (void)pDesc;
   return blend_ops.object_size;
}

SIZE_T APIENTRY
d3d12_blend_state_calc_private_size(D3D12DDI_HDEVICE hDevice,
                                    const D3D12DDI_BLEND_DESC_0010 *pDesc)
{
   (void)hDevice; /* 大小只取决于对象类型 */
   return state_object_calc_private_size(&blend_ops, pDesc);
}

VOID APIENTRY
d3d12_blend_state_create(D3D12DDI_HDEVICE hDevice,
                         const D3D12DDI_BLEND_DESC_0010 *pDesc,
                         D3D12DDI_HBLENDSTATE hState)
{
   state_object_create(hDevice, pDesc, hState.pDrvPrivate, &blend_ops);
}

VOID APIENTRY
d3d12_blend_state_destroy(D3D12DDI_HDEVICE hDevice,
                          D3D12DDI_HBLENDSTATE hState)
{
   (void)hDevice; /* 设备对象指针在对象头里 */
   state_object_destroy(&blend_ops, hState.pDrvPrivate);
}

bool
d3d12_blend_state_get_desc(const struct d3d12_blend_state *state,
                           D3D12DDI_BLEND_DESC_0010 *out)
{
   if (state == NULL || out == NULL ||
       state->header.magic != D3D12_BLEND_STATE_MAGIC)
      return false;
   *out = state->desc;
   return true;
}

SIZE_T
d3d12_depth_stencil_state_private_size(
   const D3D12DDI_DEPTH_STENCIL_DESC_0095 *pDesc)
{
   (void)pDesc;
   return depth_stencil_ops.object_size;
}

SIZE_T APIENTRY
d3d12_depth_stencil_state_calc_private_size(
   D3D12DDI_HDEVICE hDevice, const D3D12DDI_DEPTH_STENCIL_DESC_0095 *pDesc)
{
   (void)hDevice;
   return state_object_calc_private_size(&depth_stencil_ops, pDesc);
}

VOID APIENTRY
d3d12_depth_stencil_state_create(
   D3D12DDI_HDEVICE hDevice, const D3D12DDI_DEPTH_STENCIL_DESC_0095 *pDesc,
   D3D12DDI_HDEPTHSTENCILSTATE hState)
{
   state_object_create(hDevice, pDesc, hState.pDrvPrivate, &depth_stencil_ops);
}

VOID APIENTRY
d3d12_depth_stencil_state_destroy(D3D12DDI_HDEVICE hDevice,
                                  D3D12DDI_HDEPTHSTENCILSTATE hState)
{
   (void)hDevice;
   state_object_destroy(&depth_stencil_ops, hState.pDrvPrivate);
}

bool
d3d12_depth_stencil_state_get_desc(const struct d3d12_depth_stencil_state *state,
                                   D3D12DDI_DEPTH_STENCIL_DESC_0095 *out)
{
   if (state == NULL || out == NULL ||
       state->header.magic != D3D12_DEPTH_STENCIL_STATE_MAGIC)
      return false;
   *out = state->desc;
   return true;
}

SIZE_T
d3d12_rasterizer_state_private_size(
   const D3D12DDI_RASTERIZER_DESC_0102 *pDesc)
{
   (void)pDesc;
   return rasterizer_ops.object_size;
}

SIZE_T APIENTRY
d3d12_rasterizer_state_calc_private_size(
   D3D12DDI_HDEVICE hDevice, const D3D12DDI_RASTERIZER_DESC_0102 *pDesc)
{
   (void)hDevice;
   return state_object_calc_private_size(&rasterizer_ops, pDesc);
}

VOID APIENTRY
d3d12_rasterizer_state_create(D3D12DDI_HDEVICE hDevice,
                              const D3D12DDI_RASTERIZER_DESC_0102 *pDesc,
                              D3D12DDI_HRASTERIZERSTATE hState)
{
   state_object_create(hDevice, pDesc, hState.pDrvPrivate, &rasterizer_ops);
}

VOID APIENTRY
d3d12_rasterizer_state_destroy(D3D12DDI_HDEVICE hDevice,
                               D3D12DDI_HRASTERIZERSTATE hState)
{
   (void)hDevice;
   state_object_destroy(&rasterizer_ops, hState.pDrvPrivate);
}

bool
d3d12_rasterizer_state_get_desc(const struct d3d12_rasterizer_state *state,
                                D3D12DDI_RASTERIZER_DESC_0102 *out)
{
   if (state == NULL || out == NULL ||
       state->header.magic != D3D12_RASTERIZER_STATE_MAGIC)
      return false;
   *out = state->desc;
   return true;
}
