/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Uav.cpp --
 *    可读写资源视图的建与删（小模块 D11-UAV-VIEW）
 *    （pfnCalcPrivateUnorderedAccessViewSize / pfnCreateUnorderedAccessView /
 *    pfnDestroyUnorderedAccessView [SDK: um/d3d10umddi.h]）。
 *
 *    视图种类：
 *      - 缓冲：有类型、原始（RAW）、结构化（格式 UNKNOWN、按资源步长）。
 *        原始与结构化按槽位约定建成 R32_UINT 的缓冲图像
 *        [rk3588gpu-win/docs/d3d11/sm5/uav-load/README.md 第 1 条]，有类型用视图格式。
 *      - 纹理：1D、1D 数组、2D、2D 数组（含立方体资源上的二维数组视图）、
 *        3D 的 W 切片。层范围进 pipe_image_view.u.tex，3D 的层就是 W 切片，
 *        按 MipSlice 那一级的深度核范围。
 *
 *    D3D 的视图对象不申请 pipe 侧对象：gallium 的 pipe_image_view 是值，
 *    pipe->set_shader_images 直接收它。这里把模板存进
 *    UnorderedAccessView，并持一份 image.resource 的引用。
 *
 *    追加与计数标志：分配一块 4 字节的隐藏计数缓冲（PIPE_BUFFER、
 *    PIPE_FORMAT_R8_UINT、PIPE_BIND_SHADER_BUFFER）。数据布局与谁写它见
 *    rk3588gpu-win/docs/d3d11/uav/views/README.md 的"隐藏计数缓冲"一节； 绑定时写入
 *    初始计数， 的 CopyStructureCount 从它拷 4 字节。
 *
 *    CsSetUnorderedAccessViews（小模块 D11-UAV-BIND 的计算侧）。
 *    视图的图像模板交给 pipe->set_shader_images 的计算阶段槽；计数缓冲按当前
 *    计算着色器的映射表交给 pipe->set_shader_buffers 的紧排槽——槽位约定见
 *    rk3588gpu-win/docs/d3d11/sm5/uav-load/README.md 第 1、3 条（u# 用图像槽 #，计数器按程序
 *    次序紧排到着色器缓冲槽 0、1、2……）。初始计数 0xFFFFFFFF 表示保持，别的值
 *    在绑定时写进计数缓冲。连续派发之间的可见性由驱动保证，前端不另加屏障，
 *    理由与证据见 rk3588gpu-win/docs/d3d11/uav/binding/README.md。
 *    槽数按 Device::pipeline_level 取（11_0 为 8、11_1 为 64，见
 *    UavBindPolicy.h 的 SlotsForPipelineLevel），不按接口家族推。
 *
 *    计数器槽的紧排，绑定一侧（小模块 D11-F111-UAV64）。
 *    着色器缓冲槽只有 32 个而 u# 有 64 个，翻译侧按程序次序给每个用到追加或
 *    消耗的 u# 分一个紧排的槽，映射表随翻译返回的元数据存进着色器对象
 *    （Shader.cpp 的 ShaderStoreTranslationInfo）。
 *    绑定侧不再把 u# 当成计数槽号：每次绑视图与每次换着色器都调
 *    UavBindCounterSlots，按当前着色器的表把各 u# 的计数缓冲绑到对应槽，表里
 *    没有对应视图的槽绑空；换到较短的表时多出来的槽也要绑空。图像槽不随之变。
 *
 *    输出合并侧：UavBindOutputMerger。11.0 的 SetRenderTargets 收可读写资源
 *    （起始槽、个数、初始计数与更新范围），图像槽按 u# 绑，计数缓冲按各阶段
 *    着色器的映射表绑。本批与运行时给的更新范围的并集整段重绑，范围内、本批
 *    之外的槽解绑（UavBindPolicy.h 的 OmUavUpdateRange），NumUAVs 为 0 时也按
 *    范围解绑。渲染目标加可读写资源超过该等级的槽数（11_0 的 8、11_1 的 64）时
 *    不绑这批 UAV 并写个数。11_1 与 12_x 设备绑给顶点、外壳、域、几何与像素
 *    五个阶段，10_x 与 11_0 只绑像素（OutputMergerUavStages）；每个阶段的图像槽
 *    与计数槽各绑一次。同一批视图共用一个计数缓冲，初始计数只写一次。
 *
 *    ClearUnorderedAccessViewUint 与
 *    ClearUnorderedAccessViewFloat（小模块 D11-UAV-CLEAR）。换算在
 *    UavClearPolicy.h（纯逻辑，按视图格式逐通道取位或缩放）；这里只把换出来的
 *    元素模式填进视图的字节范围：缓冲用
 *    clear_buffer（没有就映射写），纹理逐层 texture_subdata（没有就映射写）。
 *    原文见 rk3588gpu-win/docs/d3d11/uav/clear/README.md。ClearView 的 UAV 矩形也从这里填：
 *    整数颜色按通道向零取整后夹紧，缓冲矩形按元素范围，数组每一层都清，
 *    3D 纹理写原因后不做。
 *
 *    CopyStructureCount（小模块 D11-UAV-CNT）。把隐藏计数缓冲
 *    偏移 0 的 4 字节拷到目的缓冲的 DstAlignedByteOffset（4 的倍数），这是追加与
 *    消耗计数（翻译侧 imm_atomic_alloc / imm_atomic_consume 对同一个 32 位计数做
 *    原子加减）在 D3D11 侧的读取口。目的缓冲越界或偏移不对齐时拒绝并写原因。
 *    原文见 rk3588gpu-win/docs/d3d11/uav/counters/README.md。
 *
 *    拒绝：不支持的维度、格式、标志与越界范围都经 pfnSetErrorCb 回
 *    E_OUTOFMEMORY（运行时只把 E_OUTOFMEMORY 与 D3DDDIERR_DEVICEREMOVED 当
 *    可恢复错误，别的码当致命错误丢设备，口径同 Shader.cpp），
 *    并按"拒绝要写原因"记一行：对象句柄、格式、维度、标志、first/num、
 *    步长、缓冲大小、判定原因。同一原因只在限频窗口内打第一次。对象留空，
 *    Destroy 与绑定时安全。
 * 文档：D11-UAV
 */

#include "State.h"
#include "Format.h"
#include "Query.h"   /* CheckPredicate */
#include "UavBindPolicy.h"
#include "UavClearPolicy.h"
#include "UavCounterPolicy.h"
#include "UavViewPolicy.h"
#include "UmdPolicy.h"

#include "Debug.h"

#include "util/format/u_format.h"
#include "util/u_inlines.h"
#include "util/u_memory.h"

/* 视图维度与缓冲标志的位值与本头的枚举对齐（单测不引 WDK 头）。 */
static_assert((unsigned)d3d10umd_uavview::DIM_UNKNOWN == 0u, "DIM_UNKNOWN");
static_assert((unsigned)d3d10umd_uavview::DIM_BUFFER ==
                 (unsigned)D3D10DDIRESOURCE_BUFFER, "DIM_BUFFER");
static_assert((unsigned)d3d10umd_uavview::DIM_TEXTURE1D ==
                 (unsigned)D3D10DDIRESOURCE_TEXTURE1D, "DIM_TEXTURE1D");
static_assert((unsigned)d3d10umd_uavview::DIM_TEXTURE2D ==
                 (unsigned)D3D10DDIRESOURCE_TEXTURE2D, "DIM_TEXTURE2D");
static_assert((unsigned)d3d10umd_uavview::DIM_TEXTURE3D ==
                 (unsigned)D3D10DDIRESOURCE_TEXTURE3D, "DIM_TEXTURE3D");
static_assert((unsigned)d3d10umd_uavview::DIM_TEXTURECUBE ==
                 (unsigned)D3D10DDIRESOURCE_TEXTURECUBE, "DIM_TEXTURECUBE");
static_assert((unsigned)d3d10umd_uavview::DIM_BUFFEREX ==
                 (unsigned)D3D11DDIRESOURCE_BUFFEREX, "DIM_BUFFEREX");
static_assert((unsigned)d3d10umd_uavview::FLAG_RAW ==
                 (unsigned)D3D11_DDI_BUFFER_UAV_FLAG_RAW, "FLAG_RAW");
static_assert((unsigned)d3d10umd_uavview::FLAG_APPEND ==
                 (unsigned)D3D11_DDI_BUFFER_UAV_FLAG_APPEND, "FLAG_APPEND");
static_assert((unsigned)d3d10umd_uavview::FLAG_COUNTER ==
                 (unsigned)D3D11_DDI_BUFFER_UAV_FLAG_COUNTER, "FLAG_COUNTER");

/* 绑定的槽数与初始计数哨兵：11_0 的 8 个槽与 11_1 的 64 个槽，-1 =
 * 0xFFFFFFFF。WDK 头只在 SAL 注解里引用 D3D11_1_UAV_SLOT_COUNT（驱动里没有
 * 这个宏），所以按 D3D11 的常量值核 [SDK: um/d3d11.h]。计数缓冲接的
 * 着色器缓冲槽数与 gallium 的上限同一个数。 */
static_assert((unsigned)d3d10umd_uavbind::UAV_SLOTS_11_0 == 8u, "UAV slots");
static_assert((unsigned)d3d10umd_uavbind::UAV_SLOTS_11_1 == 64u, "UAV slots");
static_assert((unsigned)d3d10umd_uavbind::UAV_COUNTER_SLOTS ==
                 PIPE_MAX_SHADER_BUFFERS,
              "counter slots match PIPE_MAX_SHADER_BUFFERS");
/* 映射表的项数与未用标记：绑定一侧的纯逻辑（UavBindPolicy.h）与翻译一侧
 *（ShaderTGSI_uav.h）必须同值，否则表会被读错。 */
static_assert((unsigned)d3d10umd_uavbind::UAV_COUNTER_MAP_ENTRIES ==
                 (unsigned)UAV_COUNTER_MAP_SIZE,
              "counter map entries match the translation");
static_assert((unsigned)d3d10umd_uavbind::UAV_COUNTER_NO_SLOT ==
                 (unsigned)UAV_COUNTER_SLOT_NONE,
              "counter map sentinel matches the translation");
static_assert((unsigned)d3d10umd_uavbind::INITIAL_COUNT_KEEP == 0xFFFFFFFFu,
              "initial count keep");

/* 计数拷贝的 4 字节与隐藏计数缓冲的大小是同一个数（视图模块定的布局，
 * 计数模块照它读）。两处常量分开写，这里核一次。 */
static_assert((unsigned)d3d10umd_uavcount::COUNTER_BYTES ==
                 (unsigned)d3d10umd_uavview::COUNTER_BYTES,
              "counter copy size matches the hidden counter buffer");

static enum d3d10umd_uavview::ResourceShape
UavResourceShape(enum pipe_texture_target target)
{
   using namespace d3d10umd_uavview;

   switch (target) {
   case PIPE_BUFFER:
      return SHAPE_BUFFER;
   case PIPE_TEXTURE_1D:
      return SHAPE_TEXTURE1D;
   case PIPE_TEXTURE_1D_ARRAY:
      return SHAPE_TEXTURE1D_ARRAY;
   case PIPE_TEXTURE_2D:
      return SHAPE_TEXTURE2D;
   case PIPE_TEXTURE_2D_ARRAY:
      return SHAPE_TEXTURE2D_ARRAY;
   case PIPE_TEXTURE_3D:
      return SHAPE_TEXTURE3D;
   case PIPE_TEXTURE_CUBE:
      return SHAPE_TEXTURECUBE;
   case PIPE_TEXTURE_CUBE_ARRAY:
      return SHAPE_TEXTURECUBE_ARRAY;
   default:
      return SHAPE_OTHER;
   }
}

/* 拒绝的统一出口：写一行原因（对象、字段、取值、判定），再回
 * E_OUTOFMEMORY。detail 是这条视图专有的补充（例如资源句柄为空）。
 * 计数按 verdict 分开：共用一个计数器时，前 3 条别的原因打满后，新原因
 * 要等到第 1024 次才打，日志里看不出是哪种拒绝。 */
static void
UavCreateRejected(D3D10DDI_HDEVICE hDevice,
                  const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW *pCreate,
                  D3D11DDI_HUNORDEREDACCESSVIEW hUav, const Resource *pRes,
                  d3d10umd_uavview::ViewVerdict verdict, const char *detail)
{
   static unsigned cnt[8];
   const unsigned k =
      (unsigned)verdict < (unsigned)(sizeof cnt / sizeof cnt[0])
         ? (unsigned)verdict : 0u;

   if (d3d10umd_log_slot(&cnt[k])) {
      const unsigned dim = pCreate->ResourceDimension;
      const char *fmt_name = FormatToName(pCreate->Format);
      const char *dim_name = d3d10umd_uavview::DimensionText(dim);
      const char *reason =
         detail ? detail : d3d10umd_uavview::ViewVerdictText(verdict);

      if (dim == D3D10DDIRESOURCE_BUFFER) {
         const unsigned bytes =
            (pRes && pRes->resource) ? pRes->resource->width0 : 0u;
         DebugPrintf("CreateUnorderedAccessView #%u: REJECT fmt=%s(%u) "
                     "dim=%s(%u) flags=0x%x first=%u num=%u ByteStride=%u "
                     "bufBytes=%u hResource=%p hView=%p: %s\n",
                     cnt[k], fmt_name, (unsigned)pCreate->Format, dim_name,
                     dim, pCreate->Buffer.Flags,
                     pCreate->Buffer.FirstElement,
                     pCreate->Buffer.NumElements,
                     pRes ? pRes->ByteStride : 0u, bytes,
                     pCreate->hDrvResource.pDrvPrivate, hUav.pDrvPrivate,
                     reason);
      } else if (dim == D3D10DDIRESOURCE_TEXTURE1D ||
                 dim == D3D10DDIRESOURCE_TEXTURE2D ||
                 dim == D3D10DDIRESOURCE_TEXTURE3D) {
         unsigned mip = 0, first = 0, num = 0, layers = 0;
         if (dim == D3D10DDIRESOURCE_TEXTURE1D) {
            mip = pCreate->Tex1D.MipSlice;
            first = pCreate->Tex1D.FirstArraySlice;
            num = pCreate->Tex1D.ArraySize;
            layers = (pRes && pRes->resource) ? pRes->resource->array_size : 0u;
         } else if (dim == D3D10DDIRESOURCE_TEXTURE2D) {
            mip = pCreate->Tex2D.MipSlice;
            first = pCreate->Tex2D.FirstArraySlice;
            num = pCreate->Tex2D.ArraySize;
            layers = (pRes && pRes->resource) ? pRes->resource->array_size : 0u;
         } else {
            mip = pCreate->Tex3D.MipSlice;
            first = pCreate->Tex3D.FirstW;
            num = pCreate->Tex3D.WSize;
            /* MipSlice 那一级的深度，与判定用的同一个值 */
            layers = (pRes && pRes->resource)
                        ? d3d10umd_uavview::TextureViewLayers(
                             d3d10umd_uavview::SHAPE_TEXTURE3D, 1u,
                             pRes->resource->depth0, mip)
                        : 0u;
         }
         DebugPrintf("CreateUnorderedAccessView #%u: REJECT fmt=%s(%u) "
                     "dim=%s(%u) mip=%u first=%u num=%u layers=%u "
                     "hResource=%p hView=%p: %s\n",
                     cnt[k], fmt_name, (unsigned)pCreate->Format, dim_name,
                     dim, mip, first, num, layers,
                     pCreate->hDrvResource.pDrvPrivate, hUav.pDrvPrivate,
                     reason);
      } else {
         /* UNKNOWN / TEXTURECUBE / BUFFEREX：DDI 结构里没有切片字段。 */
         DebugPrintf("CreateUnorderedAccessView #%u: REJECT fmt=%s(%u) "
                     "dim=%s(%u) hResource=%p hView=%p: %s\n",
                     cnt[k], fmt_name, (unsigned)pCreate->Format, dim_name,
                     dim, pCreate->hDrvResource.pDrvPrivate, hUav.pDrvPrivate,
                     reason);
      }
   }

   SetError(hDevice, E_OUTOFMEMORY);
}

/* 隐藏计数缓冲：4 字节、一个 32 位计数。绑成着色器缓冲（槽位约定第 3 条：
 * 计数器接着色器缓冲槽），不加图像绑定——计数只在着色器里按缓冲原子访问。
 * 初值是 0：D3D11 的追加 / 消费视图从 0 号元素起算，绑定时用 -1
 *（0xFFFFFFFF）表示保持当前值 [SDK: um/d3d10umddi.h]，数组为空时
 * 驱动同样不写。不在这里写 0 的话，第一次以空数组绑定的追加视图会从一块
 * 未初始化显存起算（探针 uav_append 在电脑上实测到 0x3f198040 一类的残留值）。
 * 绑定时给的初始计数仍然覆盖它。 */
static void UavWriteInitialCount(struct pipe_context *pipe,
                                 struct pipe_resource *counter,
                                 unsigned value);

static struct pipe_resource *
UavCreateCounterBuffer(Device *pDevice)
{
   struct pipe_resource tmpl;

   memset(&tmpl, 0, sizeof tmpl);
   tmpl.target = PIPE_BUFFER;
   /* 与前端建的缓冲同为 R8_UINT：CopyStructureCount 的区域拷贝要求两边块字节数
    * 相同。着色器按着色器缓冲访问它，不看格式。 */
   tmpl.format = PIPE_FORMAT_R8_UINT;
   tmpl.width0 = (unsigned)d3d10umd_uavview::COUNTER_BYTES;
   tmpl.height0 = 1;
   tmpl.depth0 = 1;
   tmpl.array_size = 1;
   tmpl.last_level = 0;
   tmpl.nr_samples = 1;
   tmpl.nr_storage_samples = 1;
   tmpl.bind = PIPE_BIND_SHADER_BUFFER;
   tmpl.usage = PIPE_USAGE_DEFAULT;

   struct pipe_resource *counter =
      pDevice->screen->resource_create(pDevice->screen, &tmpl);
   if (!counter)
      return NULL;

   /* 新 BO 没有未完成的批，映射写是安全的。pipe 在建设备时就绪，这里只作防御；
    * 为空时初值留给绑定时的初始计数覆盖。 */
   if (pDevice->pipe)
      UavWriteInitialCount(pDevice->pipe, counter, 0u);

   return counter;
}


SIZE_T APIENTRY
CalcPrivateUnorderedAccessViewSize(
   D3D10DDI_HDEVICE hDevice,                                  // IN
   __in const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW
      *pCreateUnorderedAccessView)                            // IN
{
   LOG_ENTRYPOINT_RATELIMITED();

   /* 按 DDI 约定不能失败：拒收在 Create 里做（FILE 头说明）。 */
   return sizeof(UnorderedAccessView);
}


/* 视频格式资源的平面视图分流（VideoResource.cpp 定义）。
 * 返回 0 非视频、1 视频视图成立、2 视频视图拒绝（拒绝处按 "video:" 前缀写一行
 * 原因）。11.0 / 11.1 / 2.0 的建 UAV 入口都是本函数（2.0 经 DeviceFuncsWddm.cpp
 * 复制后调它），一处分流覆盖三版。 */
extern "C" int
VideoViewResolve(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDrvResource,
                 unsigned view_dxgi_format, unsigned resource_dimension,
                 int view_kind, struct pipe_resource **out_alias);
void APIENTRY
CreateUnorderedAccessView(
   D3D10DDI_HDEVICE hDevice,                                  // IN
   __in const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW
      *pCreateUnorderedAccessView,                            // IN
   D3D11DDI_HUNORDEREDACCESSVIEW hUnorderedAccessView,        // IN
   D3D11DDI_HRTUNORDEREDACCESSVIEW hRTUnorderedAccessView)    // IN
{
   LOG_ENTRYPOINT();

   using namespace d3d10umd_uavview;

   Device *pDevice = CastDevice(hDevice);
   UnorderedAccessView *pUav =
      CastUnorderedAccessView(hUnorderedAccessView);
   const unsigned dimension = pCreateUnorderedAccessView->ResourceDimension;
   Resource *pRes = CastResource(pCreateUnorderedAccessView->hDrvResource);

   /* 运行时给的私有内存不清零。先清空：拒绝的分支不留下旧指针。 */
   memset(pUav, 0, sizeof *pUav);
   pUav->clear_format = PIPE_FORMAT_NONE;

   if (!pRes || !pRes->resource) {
      UavCreateRejected(hDevice, pCreateUnorderedAccessView,
                        hUnorderedAccessView, pRes, VIEW_REJECT_SHAPE,
                        "the resource handle is not a live resource");
      return;
   }

   struct pipe_resource *res = pRes->resource;
   /* 视频格式资源上的 UAV 分流。视图建在哪一个平面别名上
    * 由 VideoFormat.h 的视图兼容表按视图格式决定（P010 色度的 R32_UINT 等）；维度
    * 与层范围沿用下面通用逻辑。非视频 vr=0，逐位不变。拒绝的原因已由
    * VideoViewResolve 按 "video:" 前缀写过，这里只按本入口现有口径返回 E_OUTOFMEMORY。 */
   {
      struct pipe_resource *valias = NULL;
      const int vr = VideoViewResolve(hDevice,
                                      pCreateUnorderedAccessView->hDrvResource,
                                      (unsigned)pCreateUnorderedAccessView->Format,
                                      (unsigned)pCreateUnorderedAccessView->ResourceDimension,
                                      2 /* UAV */, &valias);
      if (vr == 2) {
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
      if (vr == 1)
         res = valias;
   }
   pUav->image.access = PIPE_IMAGE_ACCESS_READ_WRITE;
   pUav->image.shader_access = PIPE_IMAGE_ACCESS_READ_WRITE;

   if (dimension == D3D10DDIRESOURCE_BUFFER) {
      /* 缓冲视图只对缓冲资源成立；维度与资源形状不符时按拒绝处理，
       * 不拿纹理的 width0 当字节数。 */
      if (res->target != PIPE_BUFFER) {
         UavCreateRejected(hDevice, pCreateUnorderedAccessView,
                           hUnorderedAccessView, pRes, VIEW_REJECT_SHAPE,
                           NULL);
         return;
      }

      const unsigned flags = pCreateUnorderedAccessView->Buffer.Flags;
      const bool format_unknown =
         pCreateUnorderedAccessView->Format == DXGI_FORMAT_UNKNOWN;
      const bool format_raw =
         pCreateUnorderedAccessView->Format == DXGI_FORMAT_R32_TYPELESS;
      enum pipe_format view_format = PIPE_FORMAT_NONE;
      unsigned element_size = 0;

      /* 有类型视图的元素大小取格式的块字节数；原始 / 结构化按 4 字节字。 */
      if (!format_unknown && !format_raw) {
         view_format = FormatTranslate(pCreateUnorderedAccessView->Format,
                                       false);
         if (view_format != PIPE_FORMAT_NONE)
            element_size = util_format_get_blocksize(view_format);
      }

      BufferView plan;
      const ViewVerdict verdict = CheckBufferView(
         flags, format_unknown, format_raw, element_size, pRes->ByteStride,
         res->width0, pCreateUnorderedAccessView->Buffer.FirstElement,
         pCreateUnorderedAccessView->Buffer.NumElements, &plan);
      if (verdict != VIEW_OK) {
         UavCreateRejected(hDevice, pCreateUnorderedAccessView,
                           hUnorderedAccessView, pRes, verdict, NULL);
         return;
      }

      /* RAW 视图用 UNKNOWN 格式时 CheckBufferView 也把 structured 置真；
       * 两种标记不能同时成立，按 RAW 算（否则  会走结构化清除）。 */
      if (plan.raw)
         plan.structured = false;

      /* 原始与结构化是 R32_UINT 的缓冲图像（槽位约定第 1 条）。 */
      pUav->image.format =
         (plan.raw || plan.structured) ? PIPE_FORMAT_R32_UINT : view_format;
      pUav->image.u.buf.offset = plan.first_byte;
      pUav->image.u.buf.size = plan.size_bytes;

      pUav->buffer_first_element =
         pCreateUnorderedAccessView->Buffer.FirstElement;
      pUav->buffer_num_elements = plan.num_elements;
      pUav->buffer_stride = plan.element_size;
      pUav->buffer_raw = plan.raw;
      pUav->buffer_structured = plan.structured;
      pUav->buffer_append =
         (flags & (unsigned)FLAG_APPEND) != 0;
      pUav->buffer_counter =
         (flags & (unsigned)FLAG_COUNTER) != 0;
      /* 清除只对有类型格式按格式换算；原始与结构化在  按 32 位字写。 */
      pUav->clear_format =
         (plan.raw || plan.structured) ? PIPE_FORMAT_NONE : view_format;

      if (plan.wants_counter) {
         pUav->counter = UavCreateCounterBuffer(pDevice);
         if (!pUav->counter) {
            UavCreateRejected(hDevice, pCreateUnorderedAccessView,
                              hUnorderedAccessView, pRes, VIEW_REJECT_FLAGS,
                              "the hidden counter buffer allocation failed");
            return;
         }
      }
   } else {
      /* 纹理视图不收 UNKNOWN 格式：D3D11 的纹理 UAV 要具体格式；继承
       * 资源的格式可能得到 TYPELESS 或 NONE，而 pipe_image_view.format
       * 必须是具体格式。 */
      if (pCreateUnorderedAccessView->Format == DXGI_FORMAT_UNKNOWN) {
         UavCreateRejected(hDevice, pCreateUnorderedAccessView,
                           hUnorderedAccessView, pRes, VIEW_REJECT_FORMAT,
                           "the texture view format is UNKNOWN (a concrete "
                           "format is required)");
         return;
      }
      enum pipe_format view_format =
         FormatTranslate(pCreateUnorderedAccessView->Format, false);
      if (view_format == PIPE_FORMAT_NONE) {
         UavCreateRejected(hDevice, pCreateUnorderedAccessView,
                           hUnorderedAccessView, pRes, VIEW_REJECT_FORMAT,
                           NULL);
         return;
      }

      unsigned mip_slice = 0;
      unsigned first_layer = 0;
      unsigned layer_count = 0;
      unsigned resource_layers = 0;

      switch (dimension) {
      case D3D10DDIRESOURCE_TEXTURE1D:
         mip_slice = pCreateUnorderedAccessView->Tex1D.MipSlice;
         first_layer = pCreateUnorderedAccessView->Tex1D.FirstArraySlice;
         layer_count = pCreateUnorderedAccessView->Tex1D.ArraySize;
         resource_layers = res->array_size;
         break;
      case D3D10DDIRESOURCE_TEXTURE2D:
         mip_slice = pCreateUnorderedAccessView->Tex2D.MipSlice;
         first_layer = pCreateUnorderedAccessView->Tex2D.FirstArraySlice;
         layer_count = pCreateUnorderedAccessView->Tex2D.ArraySize;
         resource_layers = res->array_size;
         break;
      case D3D10DDIRESOURCE_TEXTURE3D:
         mip_slice = pCreateUnorderedAccessView->Tex3D.MipSlice;
         first_layer = pCreateUnorderedAccessView->Tex3D.FirstW;
         layer_count = pCreateUnorderedAccessView->Tex3D.WSize;
         resource_layers = TextureViewLayers(UavResourceShape(res->target),
                                             res->array_size, res->depth0,
                                             mip_slice);
         break;
      default:
         /* UNKNOWN / TEXTURECUBE / BUFFEREX：不是 UAV 的视图维度。 */
         UavCreateRejected(hDevice, pCreateUnorderedAccessView,
                           hUnorderedAccessView, pRes, VIEW_REJECT_DIMENSION,
                           NULL);
         return;
      }

      unsigned out_first = 0, out_last = 0;
      const ViewVerdict verdict = CheckTextureView(
         dimension, UavResourceShape(res->target), mip_slice,
         res->last_level + 1u, first_layer, layer_count, resource_layers,
         &out_first, &out_last);
      if (verdict != VIEW_OK) {
         UavCreateRejected(hDevice, pCreateUnorderedAccessView,
                           hUnorderedAccessView, pRes, verdict, NULL);
         return;
      }

      pUav->image.format = view_format;
      pUav->image.u.tex.level = mip_slice;
      pUav->image.u.tex.first_layer = out_first;
      pUav->image.u.tex.last_layer = out_last;
      /* 单层视图标记给驱动挑落法；3D 的单层 W 切片不标 is_2d_view_of_3d：
       * HLSL 声明仍是 RWTexture3D，按 2D 看会让坐标维度对不上。 */
      if (dimension != D3D10DDIRESOURCE_TEXTURE3D)
         pUav->image.u.tex.single_layer_view = layer_count == 1;

      pUav->clear_format = view_format;
   }

   /* 持一份资源引用：视图比资源活得久时（违约用法）也不留野指针。 */
   pipe_resource_reference(&pUav->image.resource, res);
   /* 登记到资源的视图链：身份轮换时按它把 image.resource 重指到槽的新身份 */
   ViewRefLink(&pUav->ref, pRes, VIEW_UAV, pUav);
}


void APIENTRY
DestroyUnorderedAccessView(
   D3D10DDI_HDEVICE hDevice,                                  // IN
   D3D11DDI_HUNORDEREDACCESSVIEW hUnorderedAccessView)        // IN
{
   LOG_ENTRYPOINT();

   UnorderedAccessView *pUav =
      CastUnorderedAccessView(hUnorderedAccessView);
   if (!pUav)
      return;

   /* 设备各阶段的按槽视图表里若还指着这个对象，先清掉：
    * 换着色器时按它取计数缓冲，视图销毁之后不能再读。 */
   Device *pDevice = CastDevice(hDevice);
   if (pDevice) {
      for (unsigned stage = 0; stage < MESA_SHADER_STAGES; stage++) {
         for (unsigned uav = 0; uav < UAV_COUNTER_MAP_SIZE; uav++) {
            if (pDevice->uav_views[stage][uav] == pUav)
               pDevice->uav_views[stage][uav] = NULL;
         }
      }
   }

   ViewRefUnlink(&pUav->ref);

   /* 计数缓冲与图像都只是引用，放掉即可；绑在 pipe 上时那份引用由绑定的状态
    * 自己持有（绑空时放）。 */
   pipe_resource_reference(&pUav->counter, NULL);
   pipe_resource_reference(&pUav->image.resource, NULL);
   memset(pUav, 0, sizeof *pUav);
}


/* ---- 计算阶段的可读写资源绑定 ---- */

/* 把初始计数写进隐藏计数缓冲的偏移 0（D3D11 的初始计数是绑定参数，不是视图
 * 参数）。用 clear_buffer 而不是 map + memcpy：panfrost 的 u_default_clear_buffer
 * 走 transfer，写映射先按 valid_buffer_range 判"这段有没有被 GPU 写过"。计数
 * 缓冲绑成着色器缓冲之后，驱动在发它的描述符时就把范围记成有效
 * （panfrost/pan_cmdstream.c 的 util_range_add），于是这次映射不会
 * 退化成不同步：上一批若还在跑，panfrost 换一块新 BO 给这次写
 * （panfrost/pan_resource.c 的 create_new_bo 分支），旧 BO 留给那一批。
 * CPU 直接写同一块 BO 会与上一批的原子加并发，计数会丢。
 *
 * 两个软件屏只有 llvmpipe 实现了 clear_buffer，softpipe 没有
 * （softpipe/sp_context.c 不设 pipe->clear_buffer）。走 clear_buffer 之前
 * 先判空，没有就映射写 4 字节——软件屏在 CPU 上按程序顺序执行，上一批的写
 * 已经落地。 */
static void
UavWriteInitialCount(struct pipe_context *pipe, struct pipe_resource *counter,
                     unsigned value)
{
   static unsigned no_map_cnt = 0;

   if (pipe->clear_buffer) {
      pipe->clear_buffer(pipe, counter, 0,
                         (unsigned)d3d10umd_uavview::COUNTER_BYTES, &value,
                         sizeof value);
      return;
   }

   struct pipe_box box;
   struct pipe_transfer *transfer = NULL;
   void *map;

   box.x = 0;
   box.y = 0;
   box.z = 0;
   box.width = (unsigned)d3d10umd_uavview::COUNTER_BYTES;
   box.height = 1;
   box.depth = 1;

   map = pipe->buffer_map(pipe, counter, 0, PIPE_MAP_WRITE, &box, &transfer);
   if (!map) {
      if (d3d10umd_log_slot(&no_map_cnt)) {
         DebugPrintf("CsSetUnorderedAccessViews #%u: could not map the hidden "
                     "counter buffer (bufBytes=%u) - initial count %u "
                     "dropped\n", no_map_cnt, counter->width0, value);
      }
      return;
   }

   memcpy(map, &value, sizeof value);
   pipe->buffer_unmap(pipe, transfer);
}


/* 按着色器对象的计数器映射表，把一个阶段的计数缓冲重绑到
 * 紧排的着色器缓冲槽。图像槽不动：u# 就是图像槽号，图像不随着色器改变。
 *
 * pShader 为空或没建成的着色器（handle 为空）按"没有计数器"处理，把上一次绑过
 * 的槽全部绑空——换到一张更短的表时，多出来的槽不能留着上一次的计数缓冲，
 * 否则新着色器若恰好用了那个槽号会读到另一个 u# 的计数。
 *
 * 表里某一项对应的视图没绑（或在 StartSlot 之外）时那个槽绑空；视图没配计数
 * 缓冲时同样绑空。写可写位掩码：槽数最多 32，unsigned 够。 */
void
UavBindCounterSlots(Device *pDevice, mesa_shader_stage stage,
                    const Shader *pShader)
{
   if (!pDevice || !pDevice->pipe)
      return;

   const unsigned char *map =
      (pShader && pShader->handle) ? pShader->uav_counter_map : NULL;
   const d3d10umd_uavbind::CounterSlotBinding binding =
      d3d10umd_uavbind::CounterSlotsForMap(map);

   /* 把上一次绑过的槽数也纳入重绑范围：换到较短的表时，多出来的槽要绑空。 */
   const unsigned previous = pDevice->uav_counter_slots[stage];
   const unsigned count =
      binding.count > previous ? binding.count : previous;

   pDevice->uav_counter_slots[stage] = binding.count;
   if (count == 0u)
      return;

   struct pipe_shader_buffer buffers[d3d10umd_uavbind::UAV_COUNTER_SLOTS];
   unsigned writable = 0;

   /* 全部先清零：表里没有视图的槽、以及上一张表多出来的槽都绑空。 */
   memset(buffers, 0, sizeof buffers);

   for (unsigned slot = 0; slot < binding.count; slot++) {
      const int uav = binding.uav[slot];

      if (uav < 0)
         continue;

      UnorderedAccessView *pUav =
         pDevice->uav_views[stage][(unsigned)uav];

      if (!pUav || !pUav->counter)
         continue;

      buffers[slot].buffer = pUav->counter;
      buffers[slot].buffer_offset = 0;
      buffers[slot].buffer_size =
         (unsigned)d3d10umd_uavview::COUNTER_BYTES;
      writable |= 1u << slot;
   }

   pDevice->pipe->set_shader_buffers(pDevice->pipe, stage, 0, count, buffers,
                                     writable);
}


/* 计算侧绑定（pfnCsSetUnorderedAccessViews，11.0 新增段的槽
 * [SDK: um/d3d10umddi.h]）。
 *
 * 槽位照约定：视图的图像模板进图像槽 StartSlot + i；计数缓冲按当前计算着色器
 * 的映射表进紧排的着色器缓冲槽 [rk3588gpu-win/docs/d3d11/sm5/uav-load/README.md 第 1、3 条]。
 * 图像槽在换着色器时不变，所以这里只在绑视图时整段重绑一次，换着色器由
 * UavBindCounterSlots 重绑计数缓冲。
 *
 * 图像槽数按设备的功能等级取（SlotsForPipelineLevel）。计数缓冲接的着色器
 * 缓冲槽最多 32 个，但映射表已把它们紧排在 0～31，绑定侧不必再钳。
 *
 * 初始计数：pUAVInitialCounts 为空时不碰计数缓冲（"保持"）；数组里某槽是
 * 0xFFFFFFFF 也保持。绑 NULL 视图时那个槽没有计数缓冲，值被忽略——D3D11
 * 允许对空视图给计数，运行时不保证它是 -1。
 *
 * 连续派发之间的可见性不由这里加屏障：panfrost 的 launch_grid 在派发前后各
 * flush 一次全部批（panfrost/pan_cmdstream.c），每批提交都在
 * VM 时间线的下一个点上，GPU 等前一个点才开跑
 * （panfrost/pan_csf.c 的 csf_submit_batch）。于是前一次派发的写、
 * 以及计数缓冲的原子加，在后一次派发开始前都已落地；软件屏按程序顺序执行。
 * 详见 rk3588gpu-win/docs/d3d11/uav/binding/README.md 的"连续派发之间的可见性"。
 *
 * void 入口回不了错：起始槽越界时记一行原因（对象、字段、取值）后不绑；个数
 * 越过阶段上限时钳到还剩的槽，再记一行。两种原因各一个限频计数器。 */
void APIENTRY
CsSetUnorderedAccessViews(
   D3D10DDI_HDEVICE hDevice,                                          // IN
   UINT StartSlot,                                                    // IN
   UINT NumViews,                                                     // IN
   __in_ecount (NumViews) const D3D11DDI_HUNORDEREDACCESSVIEW
      *phUnorderedAccessViews,                                        // IN
   __in_ecount (NumViews) const UINT *pUAVInitialCounts)              // IN
{
   LOG_ENTRYPOINT();

   static unsigned range_cnt[2];

   Device *pDevice = CastDevice(hDevice);
   if (!pDevice || !pDevice->pipe)
      return;

   const unsigned slots =
      d3d10umd_uavbind::SlotsForPipelineLevel(pDevice->pipeline_level);
   const char *level_name =
      d3d10umd_policy::Fl3DPipelineLevelName(pDevice->pipeline_level);

   const d3d10umd_uavbind::SlotRange range =
      d3d10umd_uavbind::ResolveSlotRange(StartSlot, NumViews, slots);

   if (range.count == 0u) {
      /* NumViews = 0 是"这一段没变"，不是拒绝。 */
      if (!range.rejected)
         return;
      if (d3d10umd_log_slot(&range_cnt[0])) {
         DebugPrintf("CsSetUnorderedAccessViews #%u: REJECT start=%u num=%u "
                     "device=%s(%u) uav slots=%u - nothing bound\n",
                     range_cnt[0], StartSlot, NumViews, level_name,
                     pDevice->pipeline_level, slots);
      }
      return;
   }

   if (range.clamped && d3d10umd_log_slot(&range_cnt[1])) {
      DebugPrintf("CsSetUnorderedAccessViews #%u: CLAMP start=%u num=%u "
                  "device=%s(%u) uav slots=%u - binding %u views\n",
                  range_cnt[1], StartSlot, NumViews, level_name,
                  pDevice->pipeline_level, slots, range.count);
   }

   struct pipe_image_view images[d3d10umd_uavbind::UAV_SLOTS_11_1];

   /* 全部先清零：空视图的槽要把上一份绑定解掉。 */
   memset(images, 0, sizeof images);

   for (unsigned i = 0; i < range.count; i++) {
      UnorderedAccessView *pUav =
         CastUnorderedAccessView(phUnorderedAccessViews[i]);

      /* 记下这一段的视图：换着色器时按新表的槽号从这里取计数缓冲。 */
      pDevice->uav_views[MESA_SHADER_COMPUTE][range.start + i] = pUav;

      /* 建视图失败时对象留空，按解绑处理；建视图那时已记过原因。 */
      if (pUav && pUav->image.resource)
         images[i] = pUav->image;

      if (pUav && pUav->counter &&
          d3d10umd_uavbind::WritesInitialCount(pUAVInitialCounts, i)) {
         UavWriteInitialCount(pDevice->pipe, pUav->counter,
                              pUAVInitialCounts[i]);
      }
   }

   struct pipe_context *pipe = pDevice->pipe;
   pipe->set_shader_images(pipe, MESA_SHADER_COMPUTE, range.start, range.count,
                           0, images);
   UavBindCounterSlots(pDevice, MESA_SHADER_COMPUTE, pDevice->bound_cs);
}


/* ---- 输出合并侧的可读写资源绑定 ---- */

/* 绑定策略里的阶段换成 gallium 的阶段枚举。表外值按像素阶段处理：策略只给出
 * 顶点、几何、外壳、域与像素五个值。 */
static mesa_shader_stage
UavOmStageToPipe(d3d10umd_uavbind::OmUavStage stage)
{
   switch (stage) {
   case d3d10umd_uavbind::OM_UAV_STAGE_VERTEX:
      return MESA_SHADER_VERTEX;
   case d3d10umd_uavbind::OM_UAV_STAGE_GEOMETRY:
      return MESA_SHADER_GEOMETRY;
   case d3d10umd_uavbind::OM_UAV_STAGE_TESS_CTRL:
      return MESA_SHADER_TESS_CTRL;
   case d3d10umd_uavbind::OM_UAV_STAGE_TESS_EVAL:
      return MESA_SHADER_TESS_EVAL;
   default:
      return MESA_SHADER_FRAGMENT;
   }
}

/* 某个阶段当前绑着的着色器对象。计数缓冲由它自己那张映射表决定，与别的阶段
 * 无关。几何阶段只在带代码的几何着色器上记 bound_gs（空几何着色器与仅流输出
 * 的都在别的字段里），这三类都没有计数器。外壳与域阶段各记在自己的字段上，
 * 没有绑时按"没有计数器"绑空。 */
static const Shader *
UavBoundShaderForStage(const Device *pDevice, mesa_shader_stage stage)
{
   switch (stage) {
   case MESA_SHADER_VERTEX:
      return pDevice->bound_vs;
   case MESA_SHADER_GEOMETRY:
      return pDevice->bound_gs;
   case MESA_SHADER_TESS_CTRL:
      return pDevice->bound_hs;
   case MESA_SHADER_TESS_EVAL:
      return pDevice->bound_ds;
   default:
      return pDevice->bound_ps;
   }
}

/* 输出合并侧的 UAV 绑定，供 OutputMerger.cpp 的 SetRenderTargets11 调用。
 *
 * 更新范围：本批 [UAVStartSlot, +NumUAVs) 与 [UAVRangeStart, +UAVRangeSize) 的
 * 并集整段重绑，段内不在本批的槽绑空（UavBindPolicy.h 的 OmUavUpdateRange）。
 * 两段都为空时不调驱动（dwm 的 OMSetRenderTargets 不绑 UAV，走这一条）。
 *
 * 阶段：D3D11.1 起运行时用同一个 OM 的 UAV 段把同一批 u# 交给顶点、外壳、域、
 * 几何与像素五个阶段（OMSetRenderTargetsAndUnorderedAccessViews 的 UAVStartSlot /
 * NumUAVs [SDK: um/d3d11.h]），11.0 只有像素阶段读 u#。要绑哪些
 * 阶段由设备等级决定（UavBindPolicy.h 的 OutputMergerUavStages）：11_1 与
 * 12_x 是顶点、几何、像素、外壳、域，10_x、11_0 与表外等级只有像素，与改动前
 * 逐值相同。
 *
 * 槽位按同一份约定：视图的图像模板进该阶段的图像槽 StartSlot + i，计数缓冲按
 * 该阶段当前着色器的映射表进紧排的着色器缓冲槽
 * [rk3588gpu-win/docs/d3d11/sm5/uav-load/README.md 第 1、3 条]。每个阶段的图像槽与着色器缓冲
 * 槽各自一份，五个阶段各绑一次；各阶段的图像槽与着色器缓冲槽由 panfrost 的
 * 着色器能力报告。
 *
 * 槽数按设备的功能等级取（SlotsForPipelineLevel）：11_0 的渲染目标与可读写资源
 * 共用 OM 的 8 个槽 [SDK: um/d3d11.h 的 D3D11_PS_CS_UAV_REGISTER_COUNT；API
 * 侧的起始槽范围 0..7、个数 0..(8 - UAVStartSlot)]，11_1 是 64 个
 * [SDK: um/d3d11.h 的 D3D11_1_UAV_SLOT_COUNT]。运行时在 API 层就该
 * 拦住两个个数相加超过槽数的调用。前端仍按个数检一遍：超了就不绑这批 UAV，并
 * 写出两个个数、合计、上限与等级——越过上限的槽号不能进各阶段的按槽状态。
 * 入口是 void，回不了错，"拒绝"就是不绑（同 CsSetUnorderedAccessViews）。
 *
 * 计数缓冲按各阶段当前着色器的映射表绑到紧排的着色器缓冲槽（绑定起）：换着色器
 * 与换视图都重绑，表里没有对应视图的槽绑空。
 *
 * 初始计数与计算侧同一条：0xFFFFFFFF 保持，别的值写进隐藏计数缓冲。同一批
 * 视图在各个阶段共用同一份计数缓冲，所以初始计数只写一次，不按阶段重复写。
 * pUAVInitialCounts 为空时整批都不碰计数缓冲。 */
void
UavBindOutputMerger(Device *pDevice,
                    const D3D11DDI_HUNORDEREDACCESSVIEW
                       *phUnorderedAccessViews,
                    const UINT *pUAVInitialCounts, unsigned NumRTVs,
                    unsigned UAVStartSlot, unsigned NumUAVs,
                    unsigned UAVRangeStart, unsigned UAVRangeSize)
{
   static unsigned total_cnt = 0;
   static unsigned range_cnt[2];

   if (!pDevice || !pDevice->pipe)
      return;
   if (NumUAVs == 0u && UAVRangeSize == 0u)
      return;
   /* 句柄数组为空时本批按 0 个处理，只解绑范围 */
   if (!phUnorderedAccessViews)
      NumUAVs = 0u;

   const d3d10umd_uavbind::OmUavStages om_stages =
      d3d10umd_uavbind::OutputMergerUavStages(pDevice->pipeline_level);
   const unsigned slots = om_stages.slot_count;
   const char *level_name =
      d3d10umd_policy::Fl3DPipelineLevelName(pDevice->pipeline_level);

   /* 64 位相加：NumRTVs 与 NumUAVs 都是 32 位，防御 0xFFFFFFFF 一类取值。 */
   const uint64_t total = (uint64_t)NumRTVs + (uint64_t)NumUAVs;
   if (!d3d10umd_uavbind::OutputMergerResourcesFit(NumRTVs, NumUAVs, slots)) {
      if (d3d10umd_log_slot(&total_cnt)) {
         DebugPrintf("SetRenderTargets11 #%u: REJECT %u RTVs + %u UAVs = %llu "
                     "OM resources (device=%s(%u), limit %u, start slot %u) - "
                     "no UAVs bound\n",
                     total_cnt, NumRTVs, NumUAVs,
                     (unsigned long long)total, level_name,
                     pDevice->pipeline_level, slots, UAVStartSlot);
      }
      return;
   }

   const d3d10umd_uavbind::SlotRange range =
      d3d10umd_uavbind::OmUavUpdateRange(UAVStartSlot, NumUAVs, UAVRangeStart,
                                         UAVRangeSize, slots);

   if (range.count == 0u) {
      /* 两段都为空已在上面返回；这里只剩起点就越界（防御）。 */
      if (range.rejected && d3d10umd_log_slot(&range_cnt[0])) {
         DebugPrintf("SetRenderTargets11 #%u: REJECT start=%u num=%u "
                     "range=%u+%u device=%s(%u) uav slots=%u - nothing bound\n",
                     range_cnt[0], UAVStartSlot, NumUAVs, UAVRangeStart,
                     UAVRangeSize, level_name, pDevice->pipeline_level, slots);
      }
      return;
   }

   if (range.clamped && d3d10umd_log_slot(&range_cnt[1])) {
      DebugPrintf("SetRenderTargets11 #%u: CLAMP start=%u num=%u range=%u+%u "
                  "device=%s(%u) uav slots=%u - updating slots %u..%u\n",
                  range_cnt[1], UAVStartSlot, NumUAVs, UAVRangeStart,
                  UAVRangeSize, level_name, pDevice->pipeline_level, slots,
                  range.start, range.start + range.count - 1u);
   }

   struct pipe_image_view images[d3d10umd_uavbind::UAV_SLOTS_11_1];
   UnorderedAccessView *views[d3d10umd_uavbind::UAV_SLOTS_11_1];

   /* 全部先清零：空视图与本批之外的槽要把上一份绑定解掉。 */
   memset(images, 0, sizeof images);

   for (unsigned i = 0; i < range.count; i++) {
      const int b = d3d10umd_uavbind::OmUavBatchIndex(range.start + i,
                                                      UAVStartSlot, NumUAVs);
      UnorderedAccessView *pUav =
         b >= 0 ? CastUnorderedAccessView(phUnorderedAccessViews[b]) : NULL;

      views[i] = pUav;

      /* 建视图失败时对象留空，按解绑处理；建视图那时已记过原因。 */
      if (pUav && pUav->image.resource)
         images[i] = pUav->image;

      if (pUav && pUav->counter &&
          d3d10umd_uavbind::WritesInitialCount(pUAVInitialCounts,
                                               (unsigned)b)) {
         UavWriteInitialCount(pDevice->pipe, pUav->counter,
                              pUAVInitialCounts[b]);
      }
   }

   struct pipe_context *pipe = pDevice->pipe;

   for (unsigned s = 0; s < om_stages.count; s++) {
      const mesa_shader_stage stage = UavOmStageToPipe(om_stages.stages[s]);

      /* 记下这一段的视图：换该阶段着色器时按新表的槽号从这里取计数缓冲。 */
      for (unsigned i = 0; i < range.count; i++)
         pDevice->uav_views[stage][range.start + i] = views[i];

      pipe->set_shader_images(pipe, stage, range.start, range.count, 0,
                              images);
      UavBindCounterSlots(pDevice, stage, UavBoundShaderForStage(pDevice,
                                                                 stage));
   }
}


/* ---- 可读写资源的清除 ---- */

/* 拒绝与失败的原因分类。CLEAR_REJECT_FORMAT 起的三个与 UavClearPolicy.h 的
 * 枚举一一对应（顺序固定），后三个是本文件加的。每个入口各一份计数器：两个
 * 入口的原因与对象不同，共用一个计数器时日志里分不清是哪一项被拒。 */
enum UavClearLogKind {
   CLEAR_LOG_FORMAT = 0,   /* CLEAR_REJECT_FORMAT */
   CLEAR_LOG_LAYOUT,       /* CLEAR_REJECT_LAYOUT */
   CLEAR_LOG_PATTERN,      /* CLEAR_REJECT_PATTERN */
   CLEAR_LOG_NO_VIEW,
   CLEAR_LOG_NO_VALUES,
   CLEAR_LOG_RANGE,        /* 视图范围与资源不符、块字节数不同、映射失败 */
   CLEAR_LOG_COUNT,
};

static_assert((unsigned)d3d10umd_uavclear::CLEAR_REJECT_FORMAT == 1u,
              "clear verdict order");
static_assert((unsigned)d3d10umd_uavclear::CLEAR_REJECT_LAYOUT == 2u,
              "clear verdict order");
static_assert((unsigned)d3d10umd_uavclear::CLEAR_REJECT_PATTERN == 3u,
              "clear verdict order");

/* 拒绝的统一出口：写一行原因（对象、字段、取值、判定），不做事。两个入口都是
 * void，回不了错；运行时按 D3D11 的规则先拦住非法调用，走到这里的原因都是前
 * 端自己的判定（见 Uav.cpp 文件头）。 */
static void
UavClearRejected(unsigned *counter, const char *entry,
                 const UnorderedAccessView *pUav, const char *reason)
{
   if (!d3d10umd_log_slot(counter))
      return;

   struct pipe_resource *res = pUav ? pUav->image.resource : NULL;
   if (!res) {
      DebugPrintf("%s #%u: REJECT hView=%p: %s\n", entry, *counter, pUav,
                  reason);
      return;
   }

   const char *fmt_name = util_format_name(pUav->image.format);
   if (res->target == PIPE_BUFFER) {
      DebugPrintf("%s #%u: REJECT hView=%p res=%p fmt=%s(%u) clear_format=%s "
                  "offset=%u size=%u bufBytes=%u raw=%u structured=%u: %s\n",
                  entry, *counter, pUav, res, fmt_name,
                  (unsigned)pUav->image.format,
                  util_format_name(pUav->clear_format),
                  pUav->image.u.buf.offset, pUav->image.u.buf.size,
                  res->width0, (unsigned)pUav->buffer_raw,
                  (unsigned)pUav->buffer_structured, reason);
   } else {
      DebugPrintf("%s #%u: REJECT hView=%p res=%p fmt=%s(%u) clear_format=%s "
                  "level=%u layers=%u..%u resFmt=%s(%u): %s\n",
                  entry, *counter, pUav, res, fmt_name,
                  (unsigned)pUav->image.format,
                  util_format_name(pUav->clear_format),
                  pUav->image.u.tex.level, pUav->image.u.tex.first_layer,
                  pUav->image.u.tex.last_layer,
                  util_format_name(res->format), (unsigned)res->format,
                  reason);
   }
}

/* 缓冲的清除：视图的字节范围里按元素重复 pattern。clear_buffer 在 panfrost
 * 与 llvmpipe 上都有（panfrost 是 u_default_clear_buffer），它按
 * PIPE_MAP_DISCARD_RANGE 映射，上一批还在用这块 BO 时驱动换一块新的给这次写
 * （panfrost/pan_resource.c 的 transfer_map 分支），不会与 GPU 上的写并发。
 * softpipe 没有 clear_buffer（softpipe/sp_context.c 不设
 * pipe->clear_buffer），按写初始计数的同一做法退到映射写：软件屏在 CPU 上
 * 按程序顺序执行，上一批的写已经落地。 */
static void
UavClearFillBuffer(Device *pDevice, struct pipe_resource *res, unsigned offset,
                   unsigned size, const uint8_t *pattern, unsigned pattern_size,
                   unsigned *map_cnt, const char *entry,
                   const UnorderedAccessView *pUav)
{
   struct pipe_context *pipe = pDevice->pipe;

   if (pipe->clear_buffer) {
      pipe->clear_buffer(pipe, res, offset, size, pattern, (int)pattern_size);
      return;
   }

   struct pipe_box box;
   struct pipe_transfer *transfer = NULL;

   box.x = (int)offset;
   box.y = 0;
   box.z = 0;
   box.width = (int)size;
   box.height = 1;
   box.depth = 1;

   uint8_t *map = (uint8_t *)pipe->buffer_map(pipe, res, 0, PIPE_MAP_WRITE, &box,
                                              &transfer);
   if (!map) {
      UavClearRejected(map_cnt, entry, pUav,
                       "the buffer range could not be mapped for the clear");
      return;
   }

   for (unsigned i = 0; i < size; i++)
      map[i] = pattern[i % pattern_size];
   pipe->buffer_unmap(pipe, transfer);
}

/* 纹理的清除：视图的 mip 与层范围里每个元素按 pattern 填。
 *
 * 行距按视图格式算（不是资源格式）：TYPELESS 资源的 pipe 格式与视图格式可能
 * 不同（R32_TYPELESS 资源映成 R32_FLOAT，视图是 R32_UINT）。两种格式的块字节
 * 数必须相同，否则行距对不上，拒绝（D3D11 只允许同族格式之间建视图）。
 *
 * 逐层 texture_subdata：驱动在映射时换一块暂存，不改动的层不受影响；u_default
 * 实现自己加 PIPE_MAP_DISCARD_RANGE，范围就是这一层。没有 texture_subdata 时
 * 退到映射逐行写。 */
static void
UavClearFillTexture(Device *pDevice, const UnorderedAccessView *pUav,
                    const uint8_t *pattern, unsigned pattern_size,
                    unsigned *range_cnt, const char *entry)
{
   struct pipe_context *pipe = pDevice->pipe;
   struct pipe_resource *res = pUav->image.resource;
   const enum pipe_format view_format = pUav->image.format;
   const unsigned level = pUav->image.u.tex.level;

   if (level > res->last_level) {
      UavClearRejected(range_cnt, entry, pUav,
                       "the view mip level is beyond the resource");
      return;
   }

   const unsigned view_block = util_format_get_blocksize(view_format);
   const unsigned res_block = util_format_get_blocksize(res->format);
   if (view_block == 0 || view_block != res_block) {
      UavClearRejected(range_cnt, entry, pUav,
                       "the view element size differs from the resource "
                       "element size - the row pitch would not match");
      return;
   }

   struct pipe_box box;
   box.x = 0;
   box.y = 0;
   box.z = (int)pUav->image.u.tex.first_layer;
   box.width = (int)u_minify(res->width0, level);
   box.height = (int)u_minify(res->height0, level);
   box.depth = (int)(pUav->image.u.tex.last_layer -
                     pUav->image.u.tex.first_layer + 1u);
   if (box.width <= 0 || box.height <= 0 || box.depth <= 0) {
      UavClearRejected(range_cnt, entry, pUav,
                       "the view layer range is empty");
      return;
   }

   /* 一行与一层的字节数。行距是块字节数的整数倍，所以每行的 pattern 都从元素
    * 边界起算。一层的字节数放不进 32 位时拒绝（UavClearPolicy.h 的
    * ClearStagingLayerBytes），不让乘积回绕成一块过小的暂存。 */
   const unsigned row_bytes =
      util_format_get_stride(view_format, (unsigned)box.width);
   unsigned layer_bytes = 0;
   if (!d3d10umd_uavclear::ClearStagingLayerBytes(row_bytes, (unsigned)box.height,
                                                  &layer_bytes)) {
      char why[160];

      snprintf(why, sizeof why,
               "one layer of the view is too large to stage (width=%d "
               "height=%d row_bytes=%u: row bytes times rows does not fit 32 "
               "bits)", box.width, box.height, row_bytes);
      UavClearRejected(range_cnt, entry, pUav, why);
      return;
   }

   if (pipe->texture_subdata) {
      uint8_t *data = (uint8_t *)MALLOC(layer_bytes);
      if (!data) {
         UavClearRejected(range_cnt, entry, pUav,
                          "the clear staging buffer allocation failed");
         return;
      }
      for (unsigned i = 0; i < layer_bytes; i++)
         data[i] = pattern[i % pattern_size];

      struct pipe_box layer_box = box;
      layer_box.depth = 1;
      for (int z = 0; z < box.depth; z++) {
         layer_box.z = box.z + z;
         pipe->texture_subdata(pipe, res, level, PIPE_MAP_WRITE, &layer_box,
                               data, row_bytes, layer_bytes);
      }
      FREE(data);
      return;
   }

   struct pipe_transfer *transfer = NULL;
   uint8_t *map = (uint8_t *)pipe->texture_map(pipe, res, level, PIPE_MAP_WRITE,
                                               &box, &transfer);
   if (!map) {
      UavClearRejected(range_cnt, entry, pUav,
                       "the texture range could not be mapped for the clear");
      return;
   }
   for (int z = 0; z < box.depth; z++) {
      for (int y = 0; y < box.height; y++) {
         uint8_t *row = map + (size_t)z * transfer->layer_stride +
                        (size_t)y * transfer->stride;
         for (unsigned i = 0; i < row_bytes; i++)
            row[i] = pattern[i % pattern_size];
      }
   }
   pipe->texture_unmap(pipe, transfer);
}

/* ClearView 的纹理子矩形。数组每一层都清同一块：ClearView 的矩形是单层上的
 * 区域，视图有多层时每一层都要落到。矩形外的纹素不写。 */
static void
UavClearFillTextureBox(Device *pDevice, const UnorderedAccessView *pUav,
                       const uint8_t *pattern, unsigned pattern_size,
                       unsigned x, unsigned y, unsigned width, unsigned height,
                       unsigned *range_cnt, const char *entry)
{
   struct pipe_context *pipe = pDevice->pipe;
   struct pipe_resource *res = pUav->image.resource;
   const enum pipe_format view_format = pUav->image.format;
   const unsigned level = pUav->image.u.tex.level;

   if (width == 0 || height == 0 || pattern_size == 0)
      return;

   if (level > res->last_level) {
      UavClearRejected(range_cnt, entry, pUav,
                       "the view mip level is beyond the resource");
      return;
   }

   const unsigned view_block = util_format_get_blocksize(view_format);
   const unsigned res_block = util_format_get_blocksize(res->format);
   if (view_block == 0 || view_block != res_block) {
      UavClearRejected(range_cnt, entry, pUav,
                       "the view element size differs from the resource "
                       "element size - the row pitch would not match");
      return;
   }

   const unsigned first = pUav->image.u.tex.first_layer;
   const unsigned last = pUav->image.u.tex.last_layer;
   if (last < first) {
      UavClearRejected(range_cnt, entry, pUav,
                       "the view layer range is empty");
      return;
   }

   const unsigned row_bytes = util_format_get_stride(view_format, width);
   if (row_bytes == 0 || height > 0xffffffffu / row_bytes) {
      UavClearRejected(range_cnt, entry, pUav,
                       "the clear rectangle is too large to stage");
      return;
   }
   const unsigned layer_bytes = row_bytes * height;

   if (pipe->texture_subdata) {
      uint8_t *data = (uint8_t *)MALLOC(layer_bytes);
      if (!data) {
         UavClearRejected(range_cnt, entry, pUav,
                          "the clear staging buffer allocation failed");
         return;
      }
      for (unsigned i = 0; i < layer_bytes; i++)
         data[i] = pattern[i % pattern_size];

      struct pipe_box layer_box;
      layer_box.x = (int)x;
      layer_box.y = (int)y;
      layer_box.width = (int)width;
      layer_box.height = (int)height;
      layer_box.depth = 1;
      for (unsigned z = first; z <= last; z++) {
         layer_box.z = (int)z;
         pipe->texture_subdata(pipe, res, level, PIPE_MAP_WRITE, &layer_box,
                               data, row_bytes, layer_bytes);
      }
      FREE(data);
      return;
   }

   for (unsigned z = first; z <= last; z++) {
      struct pipe_box box;
      struct pipe_transfer *transfer = NULL;

      box.x = (int)x;
      box.y = (int)y;
      box.z = (int)z;
      box.width = (int)width;
      box.height = (int)height;
      box.depth = 1;

      uint8_t *map = (uint8_t *)pipe->texture_map(pipe, res, level,
                                                  PIPE_MAP_WRITE, &box,
                                                  &transfer);
      if (!map) {
         UavClearRejected(range_cnt, entry, pUav,
                          "the texture range could not be mapped for the clear");
         return;
      }
      /* 只写矩形内的像素。映射行距可能大于矩形，多出来的是对齐空隙。 */
      unsigned copy = view_block * width;
      if (copy > transfer->stride)
         copy = transfer->stride;
      for (unsigned row = 0; row < height; row++) {
         uint8_t *dst = map + (size_t)row * transfer->stride;
         for (unsigned i = 0; i < copy; i++)
            dst[i] = pattern[i % pattern_size];
      }
      pipe->texture_unmap(pipe, transfer);
   }
}

/* 两个入口共用的主体。kind 选换算方式：Uint 按通道位数取低位，Float 只对浮点、
 * UNORM、SNORM 格式按格式缩放。换算的细节与依据在 UavClearPolicy.h。 */
static void
UavClearView(Device *pDevice, const char *entry, UnorderedAccessView *pUav,
             d3d10umd_uavclear::ClearKind kind, const UINT ui_values[4],
             const FLOAT f_values[4], unsigned *cnt)
{
   using namespace d3d10umd_uavclear;

   if (!pUav || !pUav->image.resource) {
      UavClearRejected(&cnt[CLEAR_LOG_NO_VIEW], entry, pUav,
                       "the view handle is not a live unordered access view");
      return;
   }
   if (kind == CLEAR_UINT ? ui_values == NULL : f_values == NULL) {
      UavClearRejected(&cnt[CLEAR_LOG_NO_VALUES], entry, pUav,
                       "the clear value array is NULL");
      return;
   }

   uint8_t pattern[CLEAR_PATTERN_MAX];
   unsigned pattern_size = 0;
   const ClearVerdict verdict =
      kind == CLEAR_UINT
         ? PackClearUint(pUav->clear_format, ui_values, pattern, &pattern_size)
         : PackClearFloat(pUav->clear_format, f_values, pattern, &pattern_size);
   if (verdict != CLEAR_OK) {
      const unsigned slot =
         CLEAR_LOG_FORMAT + ((unsigned)verdict - (unsigned)CLEAR_REJECT_FORMAT);
      UavClearRejected(&cnt[slot], entry, pUav, ClearVerdictText(verdict));
      return;
   }

   struct pipe_resource *res = pUav->image.resource;
   if (res->target == PIPE_BUFFER) {
      const unsigned offset = pUav->image.u.buf.offset;
      unsigned size = pUav->image.u.buf.size;

      /* 视图建好之后资源不该再缩；视图范围与资源不符时按资源末尾钳，不越界
       * 写。offset 已经在资源外就拒绝。 */
      if (offset >= res->width0 || size == 0) {
         UavClearRejected(&cnt[CLEAR_LOG_RANGE], entry, pUav,
                          "the view byte range is outside the buffer");
         return;
      }
      if (size > res->width0 - offset)
         size = res->width0 - offset;

      UavClearFillBuffer(pDevice, res, offset, size, pattern, pattern_size,
                         &cnt[CLEAR_LOG_RANGE], entry, pUav);
   } else {
      UavClearFillTexture(pDevice, pUav, pattern, pattern_size,
                          &cnt[CLEAR_LOG_RANGE], entry);
   }
}


/* 整数清除（pfnClearUnorderedAccessViewUint，[SDK: um/d3d10umddi.h]）。
 * 按通道位数取低位：每个通道取 Values 里对应分量的低 N 位；原始与
 * 结构化缓冲每个 32 位字写 Values[0]。
 *
 * 两个 ClearUnorderedAccessView 入口与 CopyStructureCount 都遵守谓词：谓词为假时
 * 不执行 [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:17834-17846]。
 * 清除走 clear_buffer、texture_subdata 与映射写，驱动的 render_condition 管不到
 * 这几条路，所以在入口调 Query.cpp 的 CheckPredicate（跳过时那里写日志）。 */
void APIENTRY
ClearUnorderedAccessViewUint(
   D3D10DDI_HDEVICE hDevice,                                  // IN
   D3D11DDI_HUNORDEREDACCESSVIEW hUnorderedAccessView,         // IN
   __in const UINT pValues[4])                                // IN
{
   LOG_ENTRYPOINT();

   static unsigned cnt[CLEAR_LOG_COUNT];

   Device *pDevice = CastDevice(hDevice);
   if (!pDevice || !pDevice->pipe)
      return;
   if (!CheckPredicate(pDevice))
      return;

   UavClearView(pDevice, "ClearUnorderedAccessViewUint",
                CastUnorderedAccessView(hUnorderedAccessView),
                d3d10umd_uavclear::CLEAR_UINT, pValues, NULL, cnt);
}


/* 浮点清除（pfnClearUnorderedAccessViewFloat，
 * [SDK: um/d3d10umddi.h]）。只对浮点、UNORM、SNORM 格式
 * 成立；UNORM / SNORM 按格式缩放并夹到范围内，整数格式拒绝。 */
void APIENTRY
ClearUnorderedAccessViewFloat(
   D3D10DDI_HDEVICE hDevice,                                  // IN
   D3D11DDI_HUNORDEREDACCESSVIEW hUnorderedAccessView,         // IN
   __in const FLOAT pValues[4])                               // IN
{
   LOG_ENTRYPOINT();

   static unsigned cnt[CLEAR_LOG_COUNT];

   Device *pDevice = CastDevice(hDevice);
   if (!pDevice || !pDevice->pipe)
      return;
   if (!CheckPredicate(pDevice))
      return;

   UavClearView(pDevice, "ClearUnorderedAccessViewFloat",
                CastUnorderedAccessView(hUnorderedAccessView),
                d3d10umd_uavclear::CLEAR_FLOAT, NULL, pValues, cnt);
}


/* 缓冲上的元素范围折成字节。first 相对视图起点。溢出时写出原因，调用方记日志。 */
static bool
UavClearElementBytes(const UnorderedAccessView *pUav, unsigned first,
                     unsigned count, unsigned elem, unsigned *out_offset,
                     unsigned *out_bytes, const char **reason)
{
   if (elem == 0) {
      *reason = "the clear element size is zero";
      return false;
   }
   if (count == 0) {
      *out_offset = 0;
      *out_bytes = 0;
      return true;
   }
   if (first > 0xffffffffu / elem || count > 0xffffffffu / elem) {
      *reason = "the element range overflows the byte size";
      return false;
   }
   const unsigned base = pUav->image.u.buf.offset;
   const unsigned delta = first * elem;
   if (base > 0xffffffffu - delta) {
      *reason = "the element range overflows the byte offset";
      return false;
   }
   *out_offset = base + delta;
   *out_bytes = count * elem;
   return true;
}


/* ClearView 的 UAV。颜色按视图格式换算（整数向零取整并夹紧，浮点与 UNORM
 * 走浮点清除）。矩形为空或个数为 0 时清整段视图；缓冲的矩形是元素范围；
 * 纹理的每一层都清。3D 纹理写目标类型后不做。 */
void
UavClearViewRects(Device *pDevice, UnorderedAccessView *pUav,
                  const FLOAT Color[4], const D3D10_DDI_RECT *pRects,
                  UINT NumRects)
{
   using namespace d3d10umd_uavclear;

   static unsigned cnt[CLEAR_LOG_COUNT];
   static unsigned cnt_3d;
   static unsigned cnt_stride;
   const char *entry = "ClearView11_1";

   if (!pDevice || !pDevice->pipe) {
      UavClearRejected(&cnt[CLEAR_LOG_NO_VIEW], entry, pUav,
                       "the device has no pipe context");
      return;
   }
   if (!pUav || !pUav->image.resource) {
      UavClearRejected(&cnt[CLEAR_LOG_NO_VIEW], entry, pUav,
                       "the view handle is not a live unordered access view");
      return;
   }
   if (!Color) {
      UavClearRejected(&cnt[CLEAR_LOG_NO_VALUES], entry, pUav,
                       "the color is NULL");
      return;
   }

   struct pipe_resource *res = pUav->image.resource;
   if (res->target == PIPE_TEXTURE_3D) {
      if (d3d10umd_log_slot(&cnt_3d)) {
         DebugPrintf("ClearView11_1 #%u: REJECT hView=%p res=%p target=%u: "
                     "3D textures are not cleared\n",
                     cnt_3d, (void *)pUav, (void *)res,
                     (unsigned)res->target);
      }
      return;
   }

   uint8_t pattern[CLEAR_PATTERN_MAX];
   unsigned pattern_size = 0;
   const ClearVerdict verdict =
      PackClearViewColor(pUav->clear_format, Color, pattern, &pattern_size);
   if (verdict != CLEAR_OK) {
      const unsigned slot =
         CLEAR_LOG_FORMAT + ((unsigned)verdict - (unsigned)CLEAR_REJECT_FORMAT);
      UavClearRejected(&cnt[slot], entry, pUav, ClearVerdictText(verdict));
      return;
   }

   if (res->target == PIPE_BUFFER) {
      if (pUav->buffer_stride != 0 && pUav->buffer_stride != pattern_size) {
         if (d3d10umd_log_slot(&cnt_stride)) {
            DebugPrintf("ClearView11_1 #%u: REJECT hView=%p stride=%u "
                        "pattern=%u: the view element stride does not match "
                        "the clear pattern\n",
                        cnt_stride, (void *)pUav, pUav->buffer_stride,
                        pattern_size);
         }
         return;
      }

      const unsigned view_off = pUav->image.u.buf.offset;
      unsigned view_bytes = pUav->image.u.buf.size;
      if (view_off >= res->width0 || view_bytes == 0) {
         UavClearRejected(&cnt[CLEAR_LOG_RANGE], entry, pUav,
                          "the view byte range is outside the buffer");
         return;
      }
      if (view_bytes > res->width0 - view_off)
         view_bytes = res->width0 - view_off;

      if (ClearViewClearsWhole(pRects, NumRects)) {
         UavClearFillBuffer(pDevice, res, view_off, view_bytes, pattern,
                            pattern_size, &cnt[CLEAR_LOG_RANGE], entry, pUav);
         return;
      }

      unsigned num = pUav->buffer_num_elements;
      if (num == 0)
         num = view_bytes / pattern_size;
      for (UINT i = 0; i < NumRects; i++) {
         unsigned first = 0, count = 0, byte_off = 0, byte_n = 0;
         const char *why = NULL;
         if (!ClipClearElementRect((int)pRects[i].left, (int)pRects[i].top,
                                   (int)pRects[i].right, (int)pRects[i].bottom,
                                   num, &first, &count))
            continue;
         if (!UavClearElementBytes(pUav, first, count, pattern_size, &byte_off,
                                   &byte_n, &why)) {
            UavClearRejected(&cnt[CLEAR_LOG_RANGE], entry, pUav, why);
            return;
         }
         if (byte_n == 0)
            continue;
         if (byte_off < view_off || byte_off >= view_off + view_bytes) {
            UavClearRejected(&cnt[CLEAR_LOG_RANGE], entry, pUav,
                             "the element range is outside the view");
            return;
         }
         if (byte_n > view_off + view_bytes - byte_off)
            byte_n = view_off + view_bytes - byte_off;
         if (byte_off >= res->width0) {
            UavClearRejected(&cnt[CLEAR_LOG_RANGE], entry, pUav,
                             "the element range is outside the buffer");
            return;
         }
         if (byte_n > res->width0 - byte_off)
            byte_n = res->width0 - byte_off;
         UavClearFillBuffer(pDevice, res, byte_off, byte_n, pattern,
                            pattern_size, &cnt[CLEAR_LOG_RANGE], entry, pUav);
      }
      return;
   }

   const unsigned level = pUav->image.u.tex.level;
   if (level > res->last_level) {
      UavClearRejected(&cnt[CLEAR_LOG_RANGE], entry, pUav,
                       "the view mip level is beyond the resource");
      return;
   }
   const unsigned tw = u_minify(res->width0, level);
   const unsigned th = u_minify(res->height0, level);
   if (tw == 0 || th == 0) {
      UavClearRejected(&cnt[CLEAR_LOG_RANGE], entry, pUav,
                       "the view mip level has an empty size");
      return;
   }

   if (ClearViewClearsWhole(pRects, NumRects)) {
      UavClearFillTextureBox(pDevice, pUav, pattern, pattern_size, 0, 0, tw,
                             th, &cnt[CLEAR_LOG_RANGE], entry);
      return;
   }

   for (UINT i = 0; i < NumRects; i++) {
      ClearRectSpan span;
      if (!ClipClearPixelRect((int)pRects[i].left, (int)pRects[i].top,
                              (int)pRects[i].right, (int)pRects[i].bottom,
                              tw, th, &span))
         continue;
      UavClearFillTextureBox(pDevice, pUav, pattern, pattern_size, span.x,
                             span.y, span.width, span.height,
                             &cnt[CLEAR_LOG_RANGE], entry);
   }
}


/* ---- 计数器（计数拷贝） ---- */

/* 拒绝与失败的原因分类。各原因各一个限频计数器：共用一个时，前 3 条别的
 * 原因打满后，新原因要等到第 1024 次才打（同 UavClearLogKind 的理由）。 */
enum UavCounterLogKind {
   COUNTER_LOG_DST = 0,    /* 目的句柄不是活缓冲 */
   COUNTER_LOG_SRC,        /* 源视图不活 */
   COUNTER_LOG_NO_COUNTER, /* 视图没有追加 / 计数标志 */
   COUNTER_LOG_ALIGN,      /* 偏移不是 4 的倍数 */
   COUNTER_LOG_RANGE,      /* 偏移 + 4 越过目的缓冲 */
   COUNTER_LOG_COUNT,
};

/* 拒绝的统一出口：写一行原因（目的缓冲、字节数、偏移、视图句柄、有没有计数
 * 缓冲），再返回。入口是 void，回不了错。 */
static void
UavCounterRejected(unsigned *counter, const char *reason, const Resource *pDst,
                   const UnorderedAccessView *pUav, unsigned offset)
{
   if (!d3d10umd_log_slot(counter))
      return;

   /* 目的句柄不是缓冲时 width0 是像素宽，不是字节数：这一种只打句柄，避免
    * 把纹理宽当成 dstBytes 记下来。 */
   const struct pipe_resource *dst =
      (pDst && pDst->resource) ? pDst->resource : NULL;
   if (!dst || dst->target != PIPE_BUFFER) {
      DebugPrintf("CopyStructureCount #%u: REJECT hDst=%p offset=%u "
                  "hSrcView=%p hasCounter=%u: %s\n",
                  *counter, (const void *)dst, offset, (const void *)pUav,
                  (unsigned)(pUav && pUav->counter != NULL), reason);
      return;
   }

   DebugPrintf("CopyStructureCount #%u: REJECT hDst=%p dstBytes=%u offset=%u "
               "hSrcView=%p hasCounter=%u: %s\n",
               *counter, (void *)dst, dst->width0, offset,
               (const void *)pUav,
               (unsigned)(pUav && pUav->counter != NULL), reason);
}


/* 计数拷贝（pfnCopyStructureCount，[SDK: um/d3d10umddi.h]）：
 * 设备、目的资源、目的缓冲里的对齐字节偏移、源视图。隐藏计数缓冲只有一个 32 位
 * 计数，在偏移 0 [rk3588gpu-win/docs/d3d11/uav/views/README.md 的"隐藏计数缓冲"]；追加与消耗
 * 指令由翻译侧译成对这个字的原子加减 [rk3588gpu-win/docs/d3d11/sm5/uav-store-atomic/]，所以
 * 拷出来的就是当前计数。
 *
 * D3D11 把 CopyStructureCount 定义成命令流里的拷贝，这里调
 * pipe->resource_copy_region 拷 4 字节，排在此前的派发之后，不拆批、不等 GPU。
 * 隐藏计数缓冲按 PIPE_FORMAT_R8_UINT 建，与前端建的缓冲（Resource.cpp）格式
 * 相同：gallium 的区域拷贝要求两边块字节数相同
 * （auxiliary/util/u_surface.c 的 assert(src_bs == dst_bs)），
 * 软件屏走 util 回退时也成立。原文见 rk3588gpu-win/docs/d3d11/uav/counters/README.md。
 *
 * void 入口：失败只记原因、不做事。目的句柄不是缓冲、源视图不活、视图没有
 * 追加 / 计数标志、偏移不对齐、越界各一条原因。 */
void APIENTRY
CopyStructureCount(
   D3D10DDI_HDEVICE hDevice,                                  // IN
   D3D10DDI_HRESOURCE hDstResource,                           // IN
   UINT DstAlignedByteOffset,                                 // IN
   D3D11DDI_HUNORDEREDACCESSVIEW hSrcUnorderedAccessView)     // IN
{
   LOG_ENTRYPOINT();

   using namespace d3d10umd_uavcount;

   static unsigned cnt[COUNTER_LOG_COUNT];

   Device *pDevice = CastDevice(hDevice);
   if (!pDevice || !pDevice->pipe)
      return;
   /* 谓词为假时不拷（同两个清除入口） */
   if (!CheckPredicate(pDevice))
      return;

   Resource *pDst = CastResource(hDstResource);
   UnorderedAccessView *pUav =
      CastUnorderedAccessView(hSrcUnorderedAccessView);

   /* 目的资源必须是活着的缓冲。运行时按 D3D11 的规则先拦住不成立的调用，走到
    * 这里的都是前端自己的判定。 */
   if (!pDst || !pDst->resource || pDst->resource->target != PIPE_BUFFER) {
      UavCounterRejected(&cnt[COUNTER_LOG_DST],
                         "the destination handle is not a live buffer", pDst,
                         pUav, DstAlignedByteOffset);
      return;
   }

   /* 建视图失败时对象留空，建视图那时已记过原因。 */
   if (!pUav || !pUav->image.resource) {
      UavCounterRejected(&cnt[COUNTER_LOG_SRC],
                         "the source view is not a live unordered access "
                         "view", pDst, pUav, DstAlignedByteOffset);
      return;
   }

   /* 只有带 APPEND / COUNTER 标志的缓冲视图才有隐藏计数缓冲
    * [SDK: um/d3d10umddi.h；rk3588gpu-win/docs/d3d11/uav/views/]。 */
   if (!pUav->counter) {
      UavCounterRejected(&cnt[COUNTER_LOG_NO_COUNTER],
                         "the view has no append or counter flag - it has no "
                         "hidden counter buffer", pDst, pUav,
                         DstAlignedByteOffset);
      return;
   }

   const CopyVerdict verdict =
      CheckCopyRange(pDst->resource->width0, DstAlignedByteOffset);
   if (verdict != COPY_OK) {
      const unsigned slot = (verdict == COPY_REJECT_ALIGN) ? COUNTER_LOG_ALIGN
                                                           : COUNTER_LOG_RANGE;
      UavCounterRejected(&cnt[slot], CopyVerdictText(verdict), pDst, pUav,
                         DstAlignedByteOffset);
      return;
   }

   /* 在命令流里拷：隐藏计数缓冲的偏移 0 起 4 字节拷到目的缓冲的对齐偏移处。
    * 两个缓冲都是 R8_UINT，块字节数相同，驱动的 GPU 拷贝与 util 回退都成立。 */
   const CounterRange src = CounterSourceRange();
   struct pipe_box box;

   u_box_1d((int)src.offset, (int)src.size, &box);
   pDevice->pipe->resource_copy_region(pDevice->pipe, pDst->resource, 0,
                                       DstAlignedByteOffset, 0, 0,
                                       pUav->counter, 0, &box);
}
