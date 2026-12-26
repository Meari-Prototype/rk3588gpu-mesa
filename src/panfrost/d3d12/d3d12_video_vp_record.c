/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频处理的录制入口（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * pfnProcessFrame 的一方：处理列表背后是 3D 列表对象，命令缓冲、录制态、出错态
 * 与错误回调都经 d3d12_cmd_list.h 的三个现有入口（P1）。本文件把一帧的核对、
 * 分流、平面信息、换算与派发次序接起来：
 *
 *   1. 录制态核对（d3d12_cmd_list_recording_target）；
 *   2. 每帧核对（d3d12_video_vp_check_frame），第一处不合即停：列表进入出错态
 *      并写一行原因；
 *   2a. 每路的查找表核对（_0106 入口的帧才有）：配置与建处理器时存下的逐字段
 *      相同，开了 ENABLE 的一路再核一维表、间隔曲线与三维表的存在、维度、格式、
 *      宽度或三边与子资源；
 *   3. 分流（d3d12_video_vp_route_of），本包只返回 PanVK；
 *   4. 取平面信息：NV12、P010 按 d3d12_video_res_layout_get 与资源地址，其余格式
 *      按纹理模块交回的子资源偏移、行距与布局类别（R2）；
 *   5. 换算（d3d12_video_vp_build_params），失败时按状态码写原因；目标矩形整块
 *      落在输出面之外时整帧不录、写一行说明、不置出错；
 *   6. 从命令分配器的临时缓冲（P2）分配非线性面的暂存、查找表三张表的暂存、
 *      中间缓冲与参数块；
 *   7. 按判定条件录派发与屏障：非线性输入的拷入与查找表的拷入 →
 *      参数块 → 背景 → 各层 →（SOURCE_STREAM 的只写 alpha）→ 输出（alpha 流本帧
 *      画了时 RGB 输出两趟：整块只写 RGB，再在这一路的矩形内写 alpha）→ 非线性
 *      输出的拷回；
 *      目标 alpha 不写而输出非线性时，输出一趟之前先把目标矩形拷进暂存；
 *      列表有谓词时，上面每一趟派发在推常量之后、派发录完之后各套一次谓词区间
 *      （d3d12_cmd_predicate_begin/_end），由 GPU 在执行到这一对命令时判定是否
 *      跳过；非线性输出的拷回同样套一次区间，跳过的一帧因此不把未被写过的暂存
 *      写进应用可见的输出面；非线性输入的拷入只写驱动自己的暂存，没有用户可见
 *      的副作用，不套区间；列表没有谓词时区间函数不调后端，录进命令缓冲的内容
 *      不变；
 *   8. 关键行：每种（输入格式、输出格式、路由、输出是否经暂存、是否 bob）第一次
 *      录制写一行；查找表另按（输入格式、两张表的格式、维度、插值、有无间隔
 *      曲线、三维表的输出空间）每种写一行；此后只计数。
 *   9. 输出是保留资源时（层级 2）在这一帧写到输出的各趟与屏障之后、同一张命令
 *      缓冲上录一段零页清零（d3d12_reserved_record_zero_page_clear）：带硬件单元的
 *      处理队列有上下文组，提交入口的整段清零不在这条队列上做，清零只能录在这里；
 *      没有保留资源的输出时不多录命令。
 *
 * 非线性的面只出现在 RGB 纹理上（视频平面格式一律按视频布局建成线性），暂存
 * 只拷源矩形或目标矩形覆盖的那一块，暂存里的坐标原点随之平移。参数块、中间
 * 缓冲与暂存都从临时缓冲取，随命令分配器复位回收；处理器对象只存描述。
 *
 * 一帧不能录命令的分支（目标矩形在输出面之外、取平面失败、分配失败、后端失败）
 * 都写一行说明；前两种不置出错，后两种进入出错态并只报一次。
 *
 * 文档：VID-D12V
 */

#include "d3d12_video_vp.h"

#include "d3d12_adapter.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_internal_shader.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_reserved.h"
#include "d3d12_resource.h"
#include "d3d12_texture.h"
#include "d3d12_texture_rules.h"
#include "d3d12_video_backend.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_queue_rules.h"
#include "d3d12_video_res.h"
#include "d3d12_vp_hw.h"

#include "rockchip/vcore/vcore_c.h"
#include "util/u_atomic.h"

#include <stdio.h>
#include <string.h>

/* 临时缓冲的对齐：参数块要求 16 字节（buffer_reference 的对齐），取 256 使
 * 中间缓冲与暂存的起点也落在 256 字节上（与暂存的行距口径一致）。 */
#define VP_SCRATCH_ALIGN 256u

/* 暂存行距的对齐：紧排的一行按 256 字节向上取整，按判定条件。 */
#define VP_STAGING_PITCH_ALIGN 256u

/* 一帧参数块的字节数上限：每层一份层参数块（SOURCE_STREAM 的只写 alpha 一趟
 * 另占一份），输出一份；alpha 流本帧画了时输出两趟（整块只写 RGB 一趟、这一路
 * 的矩形内写 alpha 一趟），输出参数块两份。走复合级的每一路另有一份查找表参数
 * 块。 */
#define VP_PARAMS_MAX_BYTES                                                    \
   ((D3D12_VIDEO_VP_MAX_STREAMS + 1u) *                                       \
        sizeof(struct d3d12_video_vp_layer_params) +                         \
    2u * sizeof(struct d3d12_video_vp_output_params) +                        \
     D3D12_VIDEO_VP_MAX_STREAMS *                                              \
        sizeof(struct d3d12_video_vp_lut_params))

/* 入口名：录制态核对、拒绝行与关键行都用它。 */
static const char vp_entry[] = "pfnProcessFrame";

/* ---- 小工具 ----------------------------------------------------------------- */

/* 格式码是否两平面（亮度与色度各一平面）。 */
static int
vp_fmt_two_planes(enum d3d12_video_vp_fmt fmt)
{
   return fmt == D3D12_VIDEO_VP_FMT_NV12 || fmt == D3D12_VIDEO_VP_FMT_P010;
}

/* RGB 格式一个像素的字节数；暂存的行距按它算。两平面格式不走暂存，返回 0。 */
static uint32_t
vp_fmt_bytes_per_pixel(enum d3d12_video_vp_fmt fmt)
{
   switch (fmt) {
   case D3D12_VIDEO_VP_FMT_R8G8B8A8:
   case D3D12_VIDEO_VP_FMT_B8G8R8A8:
   case D3D12_VIDEO_VP_FMT_B8G8R8X8:
   case D3D12_VIDEO_VP_FMT_R10G10B10A2:
      return 4u;
   case D3D12_VIDEO_VP_FMT_R16G16B16A16_FLOAT:
      return 8u;
   default:
      return 0u;
   }
}

/* 暂存的行距与块高：宽 × 每像素字节数按 256 向上取整。 */
static void
vp_staging_layout(enum d3d12_video_vp_fmt fmt, uint32_t width, uint32_t height,
                  uint32_t *out_pitch, uint64_t *out_size)
{
   uint32_t pitch = width * vp_fmt_bytes_per_pixel(fmt);

   pitch = (pitch + VP_STAGING_PITCH_ALIGN - 1u) / VP_STAGING_PITCH_ALIGN *
           VP_STAGING_PITCH_ALIGN;
   *out_pitch = pitch;
   *out_size = (uint64_t)pitch * height;
}

/* 拒绝行：对象、字段、取值与流号。同一原因（原因短词）的第一处只写一次，此后
 * 只计数：同一短词配不同取值或不同流号都只写第一行。 */
static void
vp_reject(const char *field, const char *value, uint32_t stream)
{
   char key[96];
   char stream_text[16];

   if (stream == D3D12_VIDEO_VP_STREAM_OUTPUT)
      snprintf(stream_text, sizeof stream_text, "output");
   else
      snprintf(stream_text, sizeof stream_text, "%u", stream);
   snprintf(key, sizeof key, "vp-frame %s", field);
   d3d12_log_once(vp_entry, key,
                  "pfnProcessFrame: reject field=%s value=%s stream=%s, "
                  "return E_INVALIDARG (0x80070057), the frame is not recorded",
                  field, value, stream_text);
}

/* 换算失败的状态码到原因短词与取值文字。取值写那个字段的实际值（颜色空间、
 * 朝向、去隔行模式、alpha 填充模式、格式或矩形），不写资源指针。bad_stream 是
 * 输出一侧或流号；input_side 标出原因是否在输入一侧。 */
static void
vp_reject_build(const struct d3d12_video_processor *proc, uint32_t status,
                uint32_t bad_stream,
                const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
                const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in)
{
   const char *field = "format";
   char value[160];
   int input_side = bad_stream != D3D12_VIDEO_VP_STREAM_OUTPUT &&
                    bad_stream < D3D12_VIDEO_VP_MAX_STREAMS;

   switch (status) {
   case D3D12_VIDEO_VP_BUILD_COLOR_SPACE:
      field = "color-space";
      snprintf(value, sizeof value, "%u",
               input_side ? (unsigned)proc->streams[bad_stream].ColorSpace
                          : (unsigned)proc->output.ColorSpace);
      break;
   case D3D12_VIDEO_VP_BUILD_SOURCE_RECT:
      field = "source-rect";
      if (input_side) {
         snprintf(value, sizeof value, "stream=%u source=%ld,%ld to %ld,%ld",
                  (unsigned)bad_stream,
                  (long)in[bad_stream].Transform.SourceRectangle.left,
                  (long)in[bad_stream].Transform.SourceRectangle.top,
                  (long)in[bad_stream].Transform.SourceRectangle.right,
                  (long)in[bad_stream].Transform.SourceRectangle.bottom);
      } else {
         snprintf(value, sizeof value, "target=%ld,%ld to %ld,%ld",
                  (long)out->TargetRectangle.left,
                  (long)out->TargetRectangle.top,
                  (long)out->TargetRectangle.right,
                  (long)out->TargetRectangle.bottom);
      }
      break;
   case D3D12_VIDEO_VP_BUILD_DEST_RECT:
      field = "dest-rect";
      if (input_side) {
         snprintf(value, sizeof value, "dest=%ld,%ld to %ld,%ld",
                  (long)in[bad_stream].Transform.DestinationRectangle.left,
                  (long)in[bad_stream].Transform.DestinationRectangle.top,
                  (long)in[bad_stream].Transform.DestinationRectangle.right,
                  (long)in[bad_stream].Transform.DestinationRectangle.bottom);
      } else {
         snprintf(value, sizeof value, "dest=%ld,%ld to %ld,%ld",
                  (long)out->TargetRectangle.left,
                  (long)out->TargetRectangle.top,
                  (long)out->TargetRectangle.right,
                  (long)out->TargetRectangle.bottom);
      }
      break;
   case D3D12_VIDEO_VP_BUILD_TARGET_RECT:
      field = D3D12_VIDEO_VP_WHY_TARGET_RECT;
      snprintf(value, sizeof value, "target=%ld,%ld to %ld,%ld",
               (long)out->TargetRectangle.left, (long)out->TargetRectangle.top,
               (long)out->TargetRectangle.right,
               (long)out->TargetRectangle.bottom);
      break;
   case D3D12_VIDEO_VP_BUILD_ORIENTATION:
      field = D3D12_VIDEO_VP_WHY_ORIENTATION;
      snprintf(value, sizeof value, "%u",
               input_side ? (unsigned)in[bad_stream].Transform.Orientation : 0u);
      break;
   case D3D12_VIDEO_VP_BUILD_DEINTERLACE:
      field = D3D12_VIDEO_VP_WHY_DEINTERLACE;
      snprintf(value, sizeof value, "0x%x",
               input_side
                  ? (unsigned)proc->streams[bad_stream].DeinterlaceMode
                  : 0u);
      break;
   case D3D12_VIDEO_VP_BUILD_ALPHA_FILL:
      field = D3D12_VIDEO_VP_WHY_ALPHA_FILL;
      snprintf(value, sizeof value, "%u", (unsigned)proc->output.AlphaFillMode);
      break;
   case D3D12_VIDEO_VP_BUILD_STREAM_COUNT:
      field = D3D12_VIDEO_VP_WHY_STREAM_COUNT;
      snprintf(value, sizeof value, "streams=%u", (unsigned)bad_stream);
      break;
   case D3D12_VIDEO_VP_BUILD_FORMAT:
   default:
      field = "format";
      /* 每帧核对已要求资源格式等于描述的格式，这里写描述的格式就是资源格式。 */
      snprintf(value, sizeof value, "%u",
               input_side ? (unsigned)proc->streams[bad_stream].Format
                          : (unsigned)proc->output.Format);
      break;
   }

   vp_reject(field, value, bad_stream);
}

/* ---- 平面信息（R2） --------------------------------------------------------- */

/* 一个面的三个平面。NV12、P010 按视频布局取（行距、平面偏移、层距都取布局，
 * 一律线性）；其余格式按纹理模块的子资源信息取偏移与行距，布局类别定是否线性
 * （只有线性布局的 RowStride 非 0，u-interleaved 与 AFBC 只给偏移）。 */
static HRESULT
vp_planes_fill(struct d3d12_device *dev, const struct d3d12_resource *resource,
               uint32_t dxgi, uint32_t subresource,
               struct d3d12_video_vp_planes *out, const char *side,
               uint32_t stream)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   uint32_t mip_levels;
   uint32_t array_size;
   uint32_t plane;
   uint32_t mip;
   uint32_t layer;
   enum d3d12_video_vp_fmt fmt = d3d12_video_vp_fmt_of_dxgi(dxgi);

   memset(out, 0, sizeof *out);
   desc = d3d12_resource_desc(resource);
   if (desc == NULL || !d3d12_resource_is_created(resource)) {
      char value[32];

      snprintf(value, sizeof value, "%p", (const void *)resource);
      vp_reject(side, value, stream);
      return E_INVALIDARG;
   }
   mip_levels = d3d12_texture_rules_mip_levels(desc);
   array_size = d3d12_texture_rules_layer_count(desc);
   if (!d3d12_video_vp_subresource_split(subresource, mip_levels, array_size,
                                         &plane, &mip, &layer) ||
       plane != 0u || mip != 0u) {
      char value[32];

      snprintf(value, sizeof value, "%u", (unsigned)subresource);
      vp_reject(side, value, stream);
      return E_INVALIDARG;
   }

   if (vp_fmt_two_planes(fmt)) {
      struct d3d12_video_res_layout layout;
      uint64_t base;

      if (!d3d12_video_res_layout_get(resource, &layout)) {
         char value[32];

         snprintf(value, sizeof value, "format=%u", (unsigned)dxgi);
         vp_reject(side, value, stream);
         return E_FAIL;
      }
      base = d3d12_resource_address(resource);
      if (layout.array_stride != 0u)
         base += (uint64_t)layer * layout.array_stride;

      out->plane[0].gpu_va = base + layout.plane_offset[0];
      out->plane[0].pitch = (uint32_t)layout.row_pitch;
      out->plane[0].width = layout.width;
      out->plane[0].height = layout.aligned_height;
      out->plane[0].rows = (float)layout.height;
      out->plane[0].linear = 1;

      out->plane[1].gpu_va = base + layout.plane_offset[1];
      out->plane[1].pitch = (uint32_t)layout.row_pitch;
      out->plane[1].width = layout.width / 2u;
      out->plane[1].height = layout.aligned_height / 2u;
      out->plane[1].rows = (float)(layout.height / 2u);
      out->plane[1].linear = 1;
      return S_OK;
   }

   {
      D3D12DDI_SUBRESOURCE_INFO info;
      int linear;

      d3d12_texture_check_subresource_info(dev, resource, subresource, &info);
      linear = resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR;
      out->plane[0].gpu_va = d3d12_resource_address(resource) + info.Offset;
      out->plane[0].pitch = (uint32_t)info.RowStride;
      out->plane[0].width = (uint32_t)desc->Width;
      out->plane[0].height = desc->Height;
      out->plane[0].rows = (float)desc->Height;
      out->plane[0].linear = linear;
   }
   return S_OK;
}

/* ---- 每帧核对的一侧取值 ------------------------------------------------------ */

/* 从处理器描述、这一帧的参数与资源描述填一份核对视图。资源为空时
 * resource_present 写 0（核对按 input-resource / output-resource 拒绝）。 */
static void
vp_frame_view_fill(
   const struct d3d12_video_processor *proc,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, uint32_t n,
   struct d3d12_video_vp_frame_view *view,
   struct d3d12_video_vp_frame_stream_view *streams)
{
   uint32_t i;

   memset(view, 0, sizeof *view);
   view->stream_count = proc->stream_count;
   view->n = n;
   view->stream = streams;
   for (i = 0; i < n && i < D3D12_VIDEO_VP_MAX_STREAMS; ++i) {
      const D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 *desc =
         &proc->streams[i];
      const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *args =
         &in[i];
      const struct d3d12_resource *resource =
         (const struct d3d12_resource *)
            args->InputStream[0].hDrvInputTexture.pDrvPrivate;
      const D3D12DDIARG_CREATERESOURCE_0109 *res_desc =
         d3d12_resource_desc(resource);
      struct d3d12_video_vp_frame_stream_view *s = &streams[i];

      memset(s, 0, sizeof *s);
      s->desc_format = (uint32_t)desc->Format;
      s->desc_deinterlace = (uint32_t)desc->DeinterlaceMode;
      s->desc_enable_orientation = desc->EnableOrientation != FALSE;
      s->desc_enable_alpha_blending = desc->EnableAlphaBlending != FALSE;
      s->resource_present = res_desc != NULL &&
                            d3d12_resource_is_created(resource);
      s->resource_format = res_desc != NULL ? (uint32_t)res_desc->Format : 0u;
      s->mip_levels =
         res_desc != NULL ? d3d12_texture_rules_mip_levels(res_desc) : 0u;
      s->array_size =
         res_desc != NULL ? d3d12_texture_rules_layer_count(res_desc) : 0u;
      s->subresource = args->InputStream[0].Subresource;
      s->field_type = (uint32_t)args->FieldType;
      s->orientation = (uint32_t)args->Transform.Orientation;
      s->alpha_enable = args->AlphaBlending.Enable != FALSE;
      s->past_frames = args->InputStream[0].ReferenceInfo.NumPastFrames;
      s->future_frames = args->InputStream[0].ReferenceInfo.NumFutureFrames;
      s->stereo_stream_present =
         args->InputStream[1].hDrvInputTexture.pDrvPrivate != NULL;
   }

   view->output_desc_format = (uint32_t)proc->output.Format;
   {
      const struct d3d12_resource *resource =
         (const struct d3d12_resource *)
            out->OutputStream[0].hDrvTexture2D.pDrvPrivate;
      const D3D12DDIARG_CREATERESOURCE_0109 *res_desc =
         d3d12_resource_desc(resource);

      view->output_resource_present = res_desc != NULL &&
                                      d3d12_resource_is_created(resource);
      view->output_resource_format =
         res_desc != NULL ? (uint32_t)res_desc->Format : 0u;
      view->output_mip_levels =
         res_desc != NULL ? d3d12_texture_rules_mip_levels(res_desc) : 0u;
      view->output_array_size =
         res_desc != NULL ? d3d12_texture_rules_layer_count(res_desc) : 0u;
      view->output_subresource = out->OutputStream[0].Subresource;
   }
   view->output_stereo_stream_present =
      out->OutputStream[1].hDrvTexture2D.pDrvPrivate != NULL;
   view->target_rect_empty =
      out->TargetRectangle.left == out->TargetRectangle.right ||
      out->TargetRectangle.top == out->TargetRectangle.bottom;
   view->target_rect_reversed =
      out->TargetRectangle.right < out->TargetRectangle.left ||
      out->TargetRectangle.bottom < out->TargetRectangle.top;
}

/* ---- 录命令的小工具 --------------------------------------------------------- */

/* 一条全局屏障；后端缺失或失败写一行并置列表出错，回假。 */
static int
vp_barrier(D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_device *dev,
           void *cmdbuf, uint64_t src_stages, uint64_t src_access,
           uint64_t dst_stages, uint64_t dst_access, const char *what)
{
   HRESULT hr;

   if (dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL) {
      D3D12_LOG_ONCE("vp no barrier backend",
                     "pfnProcessFrame: this build has no barrier backend, the "
                     "%s barrier is not recorded", what);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return 0;
   }
   hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf, src_stages, src_access,
                                  dst_stages, dst_access);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("vp barrier failed",
                     "pfnProcessFrame: backend cmd_barrier for the %s returned "
                     "HRESULT 0x%08lx", what, (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return 0;
   }
   return 1;
}

/* 一趟内部计算着色器：推常量只放参数块地址与趟别。列表有谓词时，推常量核完之
 * 后开区间、派发录完之后关区间，谓词值由 GPU 在执行到这一对命令时判定，因此一
 * 帧里各趟仍然录、由条件渲染跳过。cover_meta 取假：这一趟不产生拷贝、清除与解
 * 析一类的 meta 操作。助手自己写一行原因，这里只把失败接到列表的出错态。 */
static int
vp_dispatch(struct d3d12_cmd_list *list, D3D12DDI_HCOMMANDLIST hCommandList,
            struct d3d12_device *dev, void *cmdbuf, unsigned which,
            uint32_t pass, uint64_t params, uint32_t groups_x, uint32_t groups_y)
{
   struct d3d12_internal_vp_push push;
   bool begun;
   HRESULT hr;

   push.params = params;
   push.pass = pass;
   push.pad = 0u;
   /* 谓词的状态在列表对象上（处理列表背后就是 3D 列表对象）；没有谓词时两个区
    * 间函数都不调后端，录进命令缓冲的内容与没有谓词时逐条相同。 */
   begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, false);
   hr = d3d12_internal_shader_dispatch_cmdbuf(dev, cmdbuf, which, &push,
                                             (uint32_t)sizeof push, groups_x,
                                             groups_y);
   d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
   if (FAILED(hr)) {
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return 0;
   }
   return 1;
}

/* 内部 bob 去隔行入口：按同尺寸 NV12 到 NV12、整帧、不换颜色构造单层与输出
 * 参数，从命令池临时缓冲配中间缓冲与参数块，按单层 NV12 的次序（参数上传 →
 * 背景 → 层 → 亮度 → 色度 → 屏障）全部通过 vp_dispatch 录制。 */
int
d3d12_video_vp_record_bob(struct d3d12_cmd_list *list,
                          D3D12DDI_HCOMMANDLIST hCommandList,
                          struct d3d12_device *dev, void *cmdbuf,
                          const struct d3d12_video_vp_planes *src, int field,
                          const struct d3d12_video_vp_planes *dst)
{
   struct d3d12_cmd_pool *pool;
   struct d3d12_video_processor bob_proc;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 bob_out;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 bob_in;
   struct d3d12_video_vp_planes bob_planes[2];
   struct d3d12_video_vp_layer_params layer;
   struct d3d12_video_vp_output_params output;
   struct d3d12_video_vp_plan plan;
   unsigned char params_cpu[sizeof(layer) + sizeof(output)];
   void *inter_buffer = NULL;
   uint64_t inter_offset = 0u, inter_address = 0u;
   uint64_t inter_pitch, inter_size;
   void *params_buffer = NULL;
   uint64_t params_offset = 0u, params_address = 0u, params_output = 0u;
   uint64_t params_size = (uint64_t)sizeof(layer) + (uint64_t)sizeof(output);
   uint32_t width, height, dst_height;
   uint32_t groups_x, groups_y;
   HRESULT hr;

   if (list == NULL || dev == NULL || cmdbuf == NULL || src == NULL ||
       dst == NULL || (field != 0 && field != 1)) {
      D3D12_LOG_ONCE("vp bob invalid args",
                     "pfnProcessFrame: bob record invalid args (list=%p dev=%p "
                     "cmdbuf=%p field=%d)",
                     (void *)list, (void *)dev, cmdbuf, field);
      if (hCommandList.pDrvPrivate != NULL)
         d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return 0;
   }

   width = src->plane[0].width;
   height = src->plane[0].rows > 0.0f ? (uint32_t)src->plane[0].rows
                                      : src->plane[0].height;
   dst_height = dst->plane[0].rows > 0.0f ? (uint32_t)dst->plane[0].rows
                                          : dst->plane[0].height;
   if (width == 0u || height == 0u || (width & 1u) != 0u ||
       (height & 1u) != 0u || dst->plane[0].width != width ||
       dst_height != height || !src->plane[0].linear || !src->plane[1].linear ||
       !dst->plane[0].linear || !dst->plane[1].linear ||
       src->plane[0].gpu_va == 0u || src->plane[1].gpu_va == 0u ||
       dst->plane[0].gpu_va == 0u || dst->plane[1].gpu_va == 0u ||
       src->plane[0].pitch == 0u || src->plane[1].pitch == 0u ||
       dst->plane[0].pitch == 0u || dst->plane[1].pitch == 0u) {
      D3D12_LOG_ONCE("vp bob invalid planes",
                     "pfnProcessFrame: bob record rejected planes (%ux%u vs "
                     "%ux%u)",
                     (unsigned)width, (unsigned)height,
                     (unsigned)dst->plane[0].width, (unsigned)dst_height);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return 0;
   }

   pool = d3d12_cmd_list_pool(list);
   if (pool == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_update_buffer == NULL) {
      D3D12_LOG_ONCE("vp bob no pool or update backend",
                     "pfnProcessFrame: bob record missing pool %p or backend",
                     (void *)pool);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return 0;
   }

   memset(&bob_proc, 0, sizeof(bob_proc));
   bob_proc.stream_count = 1u;
   bob_proc.output.Format = (DXGI_FORMAT)103u; /* DXGI_FORMAT_NV12 */
   bob_proc.output.ColorSpace = (DXGI_COLOR_SPACE_TYPE)8u; /* BT.709 Studio */
   bob_proc.output.AlphaFillMode =
      D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_OPAQUE;
   bob_proc.output.BackgroundColor[3] = 1.0f;
   bob_proc.output.FrameRate.Numerator = 30u;
   bob_proc.output.FrameRate.Denominator = 1u;
   bob_proc.streams[0].Format = (DXGI_FORMAT)103u;
   bob_proc.streams[0].ColorSpace = (DXGI_COLOR_SPACE_TYPE)8u;
   bob_proc.streams[0].SourceAspectRatio.Numerator = 1u;
   bob_proc.streams[0].SourceAspectRatio.Denominator = 1u;
   bob_proc.streams[0].DestinationAspectRatio =
      bob_proc.streams[0].SourceAspectRatio;
   bob_proc.streams[0].FrameRate = bob_proc.output.FrameRate;
   bob_proc.streams[0].SourceSizeRange.MinWidth = 1u;
   bob_proc.streams[0].SourceSizeRange.MinHeight = 1u;
   bob_proc.streams[0].SourceSizeRange.MaxWidth = width;
   bob_proc.streams[0].SourceSizeRange.MaxHeight = height;
   bob_proc.streams[0].DestinationSizeRange =
      bob_proc.streams[0].SourceSizeRange;
   bob_proc.streams[0].DeinterlaceMode = D3D12_VIDEO_VP_DEINTERLACE_BOB;

   memset(&bob_out, 0, sizeof(bob_out));
   bob_out.TargetRectangle.right = (LONG)width;
   bob_out.TargetRectangle.bottom = (LONG)height;

   memset(&bob_in, 0, sizeof(bob_in));
   bob_in.Transform.SourceRectangle = bob_out.TargetRectangle;
   bob_in.Transform.DestinationRectangle = bob_out.TargetRectangle;
   bob_in.Transform.Orientation =
      D3D12DDI_VIDEO_PROCESS_ORIENTATION_0020_DEFAULT;
   bob_in.FieldType = (D3D12DDI_VIDEO_FIELD_TYPE_0020)1;
   bob_in.RateInfo.OutputIndex = (UINT)field;

   bob_planes[0] = *src;
   bob_planes[1] = *dst;
   memset(&layer, 0, sizeof(layer));
   memset(&output, 0, sizeof(output));
   memset(&plan, 0, sizeof(plan));
   if (!d3d12_video_vp_build_params_lut(&bob_proc, &bob_out, &bob_in, 1u, NULL,
                                        bob_planes, &layer, &output, &plan) ||
       plan.layer[0].status != D3D12_VIDEO_VP_LAYER_DRAWN) {
      D3D12_LOG_ONCE("vp bob params failed",
                     "pfnProcessFrame: bob record failed param build "
                     "(status=%u)",
                     (unsigned)plan.status);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return 0;
   }
   layer.field = (int32_t)field;

   inter_pitch = (uint64_t)width * D3D12_VIDEO_VP_INTERMEDIATE_BPP;
   inter_size = inter_pitch * height;
   hr = d3d12_cmd_pool_scratch(pool, inter_size, VP_SCRATCH_ALIGN,
                               &inter_buffer, &inter_offset, &inter_address);
   if (FAILED(hr) || inter_buffer == NULL) {
      D3D12_LOG_ONCE("vp bob intermediate scratch",
                     "pfnProcessFrame: bob record pool %p intermediate alloc "
                     "failed (HRESULT 0x%08lx)",
                     (void *)pool,
                     (unsigned long)(SUCCEEDED(hr) ? E_FAIL : hr));
      d3d12_cmd_list_backend_failed(hCommandList,
                                    SUCCEEDED(hr) ? E_FAIL : hr);
      return 0;
   }
   layer.inter_addr = inter_address;
   layer.inter_pitch = (uint32_t)inter_pitch;
   output.inter_addr = inter_address;
   output.inter_pitch = (uint32_t)inter_pitch;

   hr = d3d12_cmd_pool_scratch(pool, params_size, VP_SCRATCH_ALIGN,
                               &params_buffer, &params_offset,
                               &params_address);
   if (FAILED(hr) || params_buffer == NULL) {
      D3D12_LOG_ONCE("vp bob params scratch",
                     "pfnProcessFrame: bob record pool %p params alloc failed "
                     "(HRESULT 0x%08lx)",
                     (void *)pool,
                     (unsigned long)(SUCCEEDED(hr) ? E_FAIL : hr));
      d3d12_cmd_list_backend_failed(hCommandList,
                                    SUCCEEDED(hr) ? E_FAIL : hr);
      return 0;
   }

   params_output = params_address + sizeof(layer);
   memcpy(params_cpu, &layer, sizeof(layer));
   memcpy(params_cpu + sizeof(layer), &output, sizeof(output));
   hr = dev->backend->cmd->cmd_update_buffer(dev, cmdbuf, params_buffer,
                                        params_offset, params_size, params_cpu);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("vp bob params update",
                     "pfnProcessFrame: bob record cmd_update_buffer failed "
                     "(HRESULT 0x%08lx)",
                     (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return 0;
   }
   if (!vp_barrier(hCommandList, dev, cmdbuf, D3D12_CMD_STAGE_ALL_TRANSFER,
                   D3D12_CMD_ACCESS_TRANSFER_WRITE,
                   D3D12_CMD_STAGE_COMPUTE_SHADER,
                   D3D12_CMD_ACCESS_SHADER_READ, "bob parameter upload"))
      return 0;

   d3d12_video_vp_groups(width, height, &groups_x, &groups_y);
   if (!vp_dispatch(list, hCommandList, dev, cmdbuf,
                    D3D12_INTERNAL_SHADER_VP_BACKGROUND,
                    D3D12_VIDEO_VP_PASS_BACKGROUND, params_output, groups_x,
                    groups_y))
      return 0;
   if (!vp_barrier(hCommandList, dev, cmdbuf, D3D12_CMD_STAGE_COMPUTE_SHADER,
                   D3D12_CMD_ACCESS_SHADER_WRITE,
                   D3D12_CMD_STAGE_COMPUTE_SHADER,
                   D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE,
                   "bob background"))
      return 0;

   d3d12_video_vp_groups(width, height, &groups_x, &groups_y);
   if (!vp_dispatch(list, hCommandList, dev, cmdbuf,
                    D3D12_INTERNAL_SHADER_VP_LAYER,
                    D3D12_VIDEO_VP_PASS_LAYER_RGB, params_address, groups_x,
                    groups_y))
      return 0;
   if (!vp_barrier(hCommandList, dev, cmdbuf, D3D12_CMD_STAGE_COMPUTE_SHADER,
                   D3D12_CMD_ACCESS_SHADER_WRITE,
                   D3D12_CMD_STAGE_COMPUTE_SHADER,
                   D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE,
                   "bob layer"))
      return 0;

   d3d12_video_vp_groups(width, height, &groups_x, &groups_y);
   if (!vp_dispatch(list, hCommandList, dev, cmdbuf,
                    D3D12_INTERNAL_SHADER_VP_OUTPUT,
                    D3D12_VIDEO_VP_PASS_OUTPUT_LUMA, params_output, groups_x,
                    groups_y))
      return 0;
   d3d12_video_vp_chroma_groups(width, height, output.origin0_x,
                                output.origin0_y, &groups_x, &groups_y);
   if (!vp_dispatch(list, hCommandList, dev, cmdbuf,
                    D3D12_INTERNAL_SHADER_VP_OUTPUT,
                    D3D12_VIDEO_VP_PASS_OUTPUT_CHROMA, params_output, groups_x,
                    groups_y))
      return 0;
   if (!vp_barrier(hCommandList, dev, cmdbuf, D3D12_CMD_STAGE_COMPUTE_SHADER,
                   D3D12_CMD_ACCESS_SHADER_WRITE,
                   D3D12_CMD_STAGE_ALL_TRANSFER | D3D12_CMD_STAGE_COMPUTE_SHADER,
                   D3D12_CMD_ACCESS_TRANSFER_READ |
                      D3D12_CMD_ACCESS_TRANSFER_WRITE |
                      D3D12_CMD_ACCESS_SHADER_READ |
                      D3D12_CMD_ACCESS_SHADER_WRITE,
                   "bob output"))
      return 0;

   return 1;
}

/* 暂存与图像之间的一次拷贝。aspect 取颜色面（非线性只出现在单平面的 RGB
 * 纹理上），区域是源矩形或目标矩形那一块。depth 是区域的第三维（三维查找表是
 * 一边的顶点数，其余是 1）；image_height 是缓冲里两层之间的行数（三维查找表是
 * 一边的顶点数，其余写 0 表示紧排）。 */
static HRESULT
vp_image_copy(struct d3d12_device *dev, void *cmdbuf, int to_buffer,
              void *image, uint32_t subresource, uint32_t mip_levels,
              uint32_t array_size, int32_t x, int32_t y, uint32_t width,
              uint32_t height, uint32_t depth, uint32_t image_height,
              uint32_t pitch, uint32_t bytes_per_pixel,
              void *buffer, uint64_t buffer_offset)
{
   struct d3d12_draw_image_copy_region region;
   uint32_t mip;
   uint32_t layer;
   uint32_t plane;

   if (dev->backend == NULL)
      return E_FAIL;
   if (!d3d12_video_vp_subresource_split(subresource, mip_levels, array_size,
                                         &plane, &mip, &layer))
      return E_INVALIDARG;
   memset(&region, 0, sizeof region);
   region.buffer_offset = buffer_offset;
   region.buffer_row_length = pitch / bytes_per_pixel;
   region.buffer_image_height = image_height;
   region.aspects = D3D12_IMAGE_ASPECT_COLOR;
   region.mip_level = mip;
   region.base_array_layer = layer;
   region.layer_count = 1u;
   region.image_offset[0] = x;
   region.image_offset[1] = y;
   region.image_offset[2] = 0;
   region.image_extent[0] = width;
   region.image_extent[1] = height;
   region.image_extent[2] = depth;

   if (to_buffer) {
      if (dev->backend->cmd->cmd_copy_image_to_buffer == NULL)
         return E_FAIL;
      return dev->backend->cmd->cmd_copy_image_to_buffer(dev, cmdbuf, image, buffer,
                                                    1u, &region);
   }
   if (dev->backend->cmd->cmd_copy_buffer_to_image == NULL)
      return E_FAIL;
   return dev->backend->cmd->cmd_copy_buffer_to_image(dev, cmdbuf, buffer, image,
                                                 1u, &region);
}

/* 非线性输入只拷源矩形那一块：把这一层的仿射与平面字段改成暂存的坐标
 * （u 与 v 先按整面的纹素宽高还原成原坐标，再按暂存的宽高与原点归一化）。 */
static void
vp_stage_layer(struct d3d12_video_vp_layer_params *params,
               const struct d3d12_video_vp_plane *orig,
               const D3D12DDI_RECT *src, uint64_t address, uint32_t pitch)
{
   float width = (float)(src->right - src->left);
   float height = (float)(src->bottom - src->top);
   float x0 = (float)src->left;
   float y0 = (float)src->top;
   float scale_u = (float)orig->width / width;
   float scale_v = (float)orig->height / height;

   params->affine_u[0] *= scale_u;
   params->affine_u[1] *= scale_u;
   params->affine_u[2] = params->affine_u[2] * scale_u - x0 / width;
   params->affine_v[0] *= scale_v;
   params->affine_v[1] *= scale_v;
   params->affine_v[2] = params->affine_v[2] * scale_v - y0 / height;

   params->plane0_addr = address;
   params->plane0_pitch = pitch;
   params->plane0_width = (uint32_t)width;
   params->plane0_height = (uint32_t)height;
   params->plane0_rows -= y0;
   if (params->plane0_rows < height)
      params->plane0_rows = height;
   /* 按场取行按绝对行号的奇偶选场；暂存块的起点可能落在奇数行上，场号随块
    * 原点翻转，块内的行号与场号之和才与原来的绝对行号同奇偶。 */
   if (params->field >= 0 && ((src->top & 1) != 0))
      params->field = 1 - params->field;
}

/* 非线性输出：输出一趟写进暂存，平面原点从目标矩形挪到暂存的左上角。 */
static void
vp_stage_output(struct d3d12_video_vp_output_params *output, uint64_t address,
                uint32_t pitch)
{
   output->plane0_addr = address;
   output->plane0_pitch = pitch;
   output->origin0_x = 0u;
   output->origin0_y = 0u;
   output->origin1_x = 0u;
   output->origin1_y = 0u;
}

/* ---- 查找表（录制一侧） ------------------------------------------------------ */

/* 查找表配置的那一项与建处理器时不同时的原因短词。配置项的名称与
 * struct d3d12_video_lut_config_view 的次序相同。 */
static const char vp_lut_config_why[] = "lut-config";

static const char *const vp_lut_config_names[7] = {
   "ConfigFlags",         "UpsampledChromaInput", "Format1DLUT",
   "Format3DLUT",         "ColorSpace3DLUTOutput", "Interpolation3DLUT",
   "Dimension3DLUT",
};

/* 配置视图的一项（下标与上面的名称表相同）。 */
static uint32_t
vp_lut_config_field(const struct d3d12_video_lut_config_view *cfg, int field)
{
   switch (field) {
   case 0:
      return cfg->ConfigFlags;
   case 1:
      return cfg->UpsampledChromaInput;
   case 2:
      return cfg->Format1DLUT;
   case 3:
      return cfg->Format3DLUT;
   case 4:
      return cfg->ColorSpace3DLUTOutput;
   case 5:
      return cfg->Interpolation3DLUT;
   default:
      return cfg->Dimension3DLUT;
   }
}

/* 两份配置的第一处不同：回字段下标，相同返回 -1。 */
static int
vp_lut_config_diff(const struct d3d12_video_lut_config_view *frame,
                   const struct d3d12_video_lut_config_view *proc)
{
   int field;

   for (field = 0; field < 7; ++field) {
      if (vp_lut_config_field(frame, field) != vp_lut_config_field(proc, field))
         return field;
   }
   return -1;
}

/* 一张表或间隔曲线的格式的一个像素字节数：五种表格式各一个取值，间隔曲线固定
 * R16_FLOAT。表外格式返回 0（配置核对已拦）。 */
static uint32_t
vp_lut_bytes_per_pixel(uint32_t dxgi)
{
   switch (dxgi) {
   case D3D12_VIDEO_LUT_FORMAT_R16G16B16A16_FLOAT:
      return 8u;
   case D3D12_VIDEO_LUT_FORMAT_R10G10B10A2_UNORM:
   case D3D12_VIDEO_LUT_FORMAT_R8G8B8A8_UNORM:
   case D3D12_VIDEO_LUT_FORMAT_B8G8R8A8_UNORM:
   case D3D12_VIDEO_LUT_FORMAT_B8G8R8X8_UNORM:
      return 4u;
   case D3D12_VIDEO_LUT_FORMAT_R16_FLOAT:
      return 2u;
   default:
      return 0u;
   }
}

/* 输入格式码是不是 YUV：复合级的通道映射按 R=V、G=U、B=Y 取。 */
static int
vp_fmt_is_yuv(enum d3d12_video_vp_fmt fmt)
{
   return fmt == D3D12_VIDEO_VP_FMT_NV12 || fmt == D3D12_VIDEO_VP_FMT_P010 ||
          fmt == D3D12_VIDEO_VP_FMT_YUY2 || fmt == D3D12_VIDEO_VP_FMT_AYUV;
}

/* 一张表的子资源能不能拆成平面 0、mip 0、层 0（查找表都是单层、单 mip）。 */
static int
vp_lut_subresource_ok(const struct d3d12_resource *res, uint32_t subresource)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc = d3d12_resource_desc(res);
   uint32_t plane;
   uint32_t mip;
   uint32_t layer;

   if (desc == NULL)
      return 0;
   return d3d12_video_vp_subresource_split(
             subresource, d3d12_texture_rules_mip_levels(desc),
             d3d12_texture_rules_layer_count(desc), &plane, &mip, &layer) &&
          plane == 0u && mip == 0u && layer == 0u;
}

/* 一路的查找表在本帧的取用信息。只有配置开了 ENABLE 的流填；暂存的地址与行距在
 * 分配临时缓冲之后填。 */
struct vp_lut_stream {
   int enabled;
   int staged;      /* 这一路本帧画了、表已拷进临时缓冲 */
   uint32_t slot;   /* 查找表参数块在本帧参数块里的序号 */
   const D3D12DDI_VIDEO_PROCESS_TRANSFORM_LUT_0111_0 *mode;
   const struct d3d12_resource *table1d;
   const struct d3d12_resource *spacing;
   const struct d3d12_resource *table3d;
   uint32_t fmt1d;  /* 层着色器的格式码（enum d3d12_video_vp_fmt 的 5～9） */
   uint32_t fmt3d;
   uint32_t n;      /* 三维表每条边的顶点数 */
   uint32_t bpp1d;
   uint32_t bpp3d;
   uint32_t row1d;
   uint32_t row_spacing;
   uint32_t row;
   uint32_t slice;
   uint64_t size1d;
   uint64_t size_spacing;
   uint64_t size3d;
   uint64_t addr1d;
   uint64_t addr_spacing;
   uint64_t addr3d;
};

/* 一帧的查找表核对，接在 d3d12_video_vp_check_frame 之后。lut 为 n 项（_0106
 * 入口的每路 LUTMode）；逐路比对配置，开了 ENABLE 的一路再核三张表的存在、维度、
 * 格式、宽度或三边与子资源。不合时写一行原因并返回 0；没开的流 enabled 为 0。 */
static int
vp_lut_check_frame(const struct d3d12_video_processor *proc,
                   const D3D12DDI_VIDEO_PROCESS_TRANSFORM_LUT_0111_0 *lut,
                   uint32_t n, struct vp_lut_stream *streams)
{
   uint32_t i;

   for (i = 0; i < n && i < D3D12_VIDEO_VP_MAX_STREAMS; ++i) {
      const D3D12DDI_VIDEO_PROCESS_TRANSFORM_LUT_0111_0 *mode = &lut[i];
      const D3D12DDIARG_CREATERESOURCE_0109 *desc;
      struct d3d12_video_lut_config_view frame;
      struct vp_lut_stream *s = &streams[i];
      const struct d3d12_resource *res1d;
      const struct d3d12_resource *space;
      const struct d3d12_resource *res3d;
      char value[192];
      int diff;

      memset(s, 0, sizeof *s);
      d3d12_video_vp_lut_view(&frame, &mode->Configuration);
      diff = vp_lut_config_diff(&frame, &proc->lut[i]);
      if (diff >= 0) {
         snprintf(value, sizeof value, "%s=%u described=%u",
                  vp_lut_config_names[diff], vp_lut_config_field(&frame, diff),
                  vp_lut_config_field(&proc->lut[i], diff));
         vp_reject(vp_lut_config_why, value, i);
         return 0;
      }
      if ((frame.ConfigFlags & D3D12_VIDEO_LUT_CONFIG_ENABLE) == 0u)
         continue;

      /* 一维表：非空、TEXTURE1D、格式等于配置、宽 1024。 */
      res1d = (const struct d3d12_resource *)
                 mode->hDrv1DLUTtransform.pDrvPrivate;
      desc = d3d12_resource_desc(res1d);
      if (desc == NULL) {
         snprintf(value, sizeof value, "hDrv1DLUTtransform=%p",
                  (const void *)res1d);
         vp_reject("lut-1d", value, i);
         return 0;
      }
      if (desc->ResourceType != D3D12DDI_RT_TEXTURE1D ||
          (uint32_t)desc->Format != frame.Format1DLUT) {
         snprintf(value, sizeof value, "dimension=%u format=%u described=%u",
                  (unsigned)desc->ResourceType, (unsigned)desc->Format,
                  frame.Format1DLUT);
         vp_reject("lut-1d", value, i);
         return 0;
      }
      if ((uint32_t)desc->Width != D3D12_VIDEO_LUT_NATIVE_1D_SIZE) {
         snprintf(value, sizeof value, "%llu",
                  (unsigned long long)desc->Width);
         vp_reject("lut-1d-width", value, i);
         return 0;
      }

      /* 间隔曲线：给了就要 TEXTURE1D、R16_FLOAT、宽 1024。 */
      space = (const struct d3d12_resource *)
                 mode->hDrv1DLUTInputSpacing.pDrvPrivate;
      if (space != NULL) {
         desc = d3d12_resource_desc(space);
         if (desc == NULL || desc->ResourceType != D3D12DDI_RT_TEXTURE1D ||
             (uint32_t)desc->Format != D3D12_VIDEO_LUT_FORMAT_R16_FLOAT ||
             (uint32_t)desc->Width != D3D12_VIDEO_LUT_NATIVE_1D_SIZE) {
            snprintf(value, sizeof value,
                     "dimension=%u format=%u width=%llu",
                     desc != NULL ? (unsigned)desc->ResourceType : 0u,
                     desc != NULL ? (unsigned)desc->Format : 0u,
                     desc != NULL ? (unsigned long long)desc->Width : 0ull);
            vp_reject("lut-spacing", value, i);
            return 0;
         }
      }

      /* 三维表：非空、TEXTURE3D、格式等于配置、三边等于维度码的 N。 */
      res3d = (const struct d3d12_resource *)
                 mode->hDrv3DLUTTransform.pDrvPrivate;
      desc = d3d12_resource_desc(res3d);
      s->n = d3d12_video_lut_dimension_n(frame.Dimension3DLUT);
      if (desc == NULL) {
         snprintf(value, sizeof value, "hDrv3DLUTTransform=%p",
                  (const void *)res3d);
         vp_reject("lut-3d", value, i);
         return 0;
      }
      if (desc->ResourceType != D3D12DDI_RT_TEXTURE3D ||
          (uint32_t)desc->Format != frame.Format3DLUT) {
         snprintf(value, sizeof value, "dimension=%u format=%u described=%u",
                  (unsigned)desc->ResourceType, (unsigned)desc->Format,
                  frame.Format3DLUT);
         vp_reject("lut-3d", value, i);
         return 0;
      }
      if (desc->Width != desc->Height || desc->Height != s->n ||
          desc->DepthOrArraySize != s->n) {
         snprintf(value, sizeof value, "%llu", (unsigned long long)desc->Width);
         vp_reject("lut-3d", value, i);
         return 0;
      }

      /* 子资源：三张表各自的那个下标都要能拆成平面 0、mip 0、层 0。 */
      if (!vp_lut_subresource_ok(res1d, mode->Subresource1DLUT) ||
          (space != NULL &&
           !vp_lut_subresource_ok(space, mode->Subresource1DLUTInputSpacing)) ||
          !vp_lut_subresource_ok(res3d, 0u)) {
         snprintf(value, sizeof value, "1d=%u spacing=%u",
                  (unsigned)mode->Subresource1DLUT,
                  space != NULL
                     ? (unsigned)mode->Subresource1DLUTInputSpacing
                     : 0u);
         vp_reject("lut-subresource", value, i);
         return 0;
      }

      s->enabled = 1;
      s->mode = mode;
      s->table1d = res1d;
      s->spacing = space;
      s->table3d = res3d;
      s->fmt1d = d3d12_video_lut_fmt_code(frame.Format1DLUT);
      s->fmt3d = d3d12_video_lut_fmt_code(frame.Format3DLUT);
      s->bpp1d = vp_lut_bytes_per_pixel(frame.Format1DLUT);
      s->bpp3d = vp_lut_bytes_per_pixel(frame.Format3DLUT);
      /* 三次暂存尺寸都不会失败：一维表与三维表的格式在建处理器时由
       * d3d12_video_lut_format_ok 限在 4～8 字节一项（本帧的配置已核对与之相同），
       * 间隔曲线固定是 R16_FLOAT（2 字节），宽度是 1024，三维表的 n 是 17～65。
       * 仍检查返回值：失败时拒绝并写出是哪张表与取值，不按截断的尺寸拷表。 */
      const uint32_t bpp_spacing =
         vp_lut_bytes_per_pixel(D3D12_VIDEO_LUT_FORMAT_R16_FLOAT);
      const char *bad_table = NULL;
      uint32_t bad_n = 0u, bad_bpp = 0u;

      if (!d3d12_video_lut_staging(D3D12_VIDEO_LUT_NATIVE_1D_SIZE, s->bpp1d,
                                   &s->row1d, NULL, NULL)) {
         bad_table = "1d";
         bad_n = D3D12_VIDEO_LUT_NATIVE_1D_SIZE;
         bad_bpp = s->bpp1d;
      } else if (space != NULL &&
                 !d3d12_video_lut_staging(D3D12_VIDEO_LUT_NATIVE_1D_SIZE,
                                          bpp_spacing, &s->row_spacing, NULL,
                                          NULL)) {
         bad_table = "spacing";
         bad_n = D3D12_VIDEO_LUT_NATIVE_1D_SIZE;
         bad_bpp = bpp_spacing;
      } else if (!d3d12_video_lut_staging(s->n, s->bpp3d, &s->row, &s->slice,
                                          &s->size3d)) {
         bad_table = "3d";
         bad_n = s->n;
         bad_bpp = s->bpp3d;
      }
      if (bad_table != NULL) {
         snprintf(value, sizeof value, "table=%s n=%u bpp=%u", bad_table,
                  (unsigned)bad_n, (unsigned)bad_bpp);
         vp_reject("lut-staging", value, i);
         return 0;
      }
      s->size1d = s->row1d;
      if (space != NULL)
         s->size_spacing = s->row_spacing;
   }
   return 1;
}

/* 查找表的关键行：每种（输入格式、两张表的格式、维度、插值、有无间隔曲线、三维
 * 表的输出空间）第一次写一行，此后只计数。in_code 是这一路输入格式的层着色器
 * 格式码。 */
static void
vp_log_lut_frame(const struct vp_lut_stream *s, uint32_t in_code)
{
   const D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_0111_0 *cfg =
      &s->mode->Configuration;
   const char *interp =
      cfg->Interpolation3DLUT ==
            D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106_TETRAHEDRAL
         ? "tet"
         : "tri";
   char key[160];

   snprintf(key, sizeof key,
            "vp-lut in=%u fmt1d=%u fmt3d=%u n=%u interp=%s spacing=%d cs3d=%u",
            (unsigned)in_code, (unsigned)s->fmt1d, (unsigned)s->fmt3d,
            (unsigned)s->n, interp, s->spacing != NULL,
            (unsigned)cfg->ColorSpace3DLUTOutput);
   d3d12_log_once(vp_entry, key,
                  "video: ProcessFrame lut in=%u fmt1d=%u fmt3d=%u n=%u "
                  "interp=%s spacing=%d cs3d=%u",
                  (unsigned)in_code, (unsigned)s->fmt1d, (unsigned)s->fmt3d,
                  (unsigned)s->n, interp, s->spacing != NULL,
                  (unsigned)cfg->ColorSpace3DLUTOutput);
}

/* 一张表拷进命令分配器的临时缓冲：区域按表的尺寸（三维表的第三维与缓冲的层高
 * 是一边的顶点数），行距按 256（见 d3d12_video_lut_staging）。失败写一行原因、
 * 置列表出错并返回 0。 */
static int
vp_lut_stage_table(D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_device *dev,
                   void *cmdbuf, struct d3d12_cmd_pool *pool,
                   const struct d3d12_resource *res, uint32_t subresource,
                   uint32_t width, uint32_t height, uint32_t depth,
                   uint32_t image_height, uint32_t pitch, uint64_t size,
                   uint32_t bpp, uint32_t stream, const char *what,
                   uint64_t *out_address)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc = d3d12_resource_desc(res);
   void *buffer = NULL;
   uint64_t offset = 0u;
   uint64_t address = 0u;
   HRESULT hr;

   if (desc == NULL)
      return 0;
   hr = d3d12_cmd_pool_scratch(pool, size, VP_SCRATCH_ALIGN, &buffer, &offset,
                               &address);
   if (FAILED(hr) || buffer == NULL) {
      D3D12_LOG_ONCE("vp LUT scratch",
                     "pfnProcessFrame: command pool %p could not provide %llu "
                     "bytes for the %s table of stream %u (HRESULT 0x%08lx), "
                     "the frame is not recorded", (void *)pool,
                     (unsigned long long)size, what, (unsigned)stream,
                     (unsigned long)(SUCCEEDED(hr) ? E_FAIL : hr));
      d3d12_cmd_list_backend_failed(hCommandList, SUCCEEDED(hr) ? E_FAIL : hr);
      return 0;
   }
   hr = vp_image_copy(dev, cmdbuf, 1, res->texture.image, subresource,
                      d3d12_texture_rules_mip_levels(desc),
                      d3d12_texture_rules_layer_count(desc), 0, 0, width,
                      height, depth, image_height, pitch, bpp, buffer, offset);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("vp LUT copy",
                     "pfnProcessFrame: backend cmd_copy_image_to_buffer for the "
                     "%s table of stream %u returned HRESULT 0x%08lx, the frame "
                     "is not recorded", what, (unsigned)stream,
                     (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return 0;
   }
   *out_address = address;
   return 1;
}

/* 一份查找表参数块：CSC 的三行四列、三张表的地址与格式、两个映射位。内容与
 * vp_layer.comp 的复合级逐字段对应，偏移由 d3d12_video_lut_rules.h 的静态断言
 * 锁住。 */
static void
vp_lut_params_fill(struct d3d12_video_vp_lut_params *params,
                   const struct vp_lut_stream *s, uint32_t in_format)
{
   const D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_0111_0 *cfg =
      &s->mode->Configuration;
   struct VcoreCColorSpace cs;

   memset(params, 0, sizeof *params);
   params->enable = 1u;
   params->in_map =
      vp_fmt_is_yuv(d3d12_video_vp_fmt_of_dxgi(in_format)) ? 1u : 0u;
   vcore_c_vp_map_dxgi_color_space((uint32_t)cfg->ColorSpace3DLUTOutput, &cs);
   params->out_yuv = cs.is_yuv ? 1u : 0u;
   params->interp = (uint32_t)cfg->Interpolation3DLUT;
   d3d12_video_lut_csc_rows(s->mode->pCSCMatrix, params->csc);
   params->lut1d_addr = s->addr1d;
   params->lut1d_fmt = s->fmt1d;
   params->lut1d_size = D3D12_VIDEO_LUT_NATIVE_1D_SIZE;
   params->spacing_addr = s->addr_spacing;
   params->lut3d_fmt = s->fmt3d;
   params->lut3d_n = s->n;
   params->lut3d_addr = s->addr3d;
   params->lut3d_row_pitch = s->row;
   params->lut3d_slice_pitch = s->slice;
}

/* ---- 关键行 ----------------------------------------------------------------- */

/* 每种（输入格式、输出格式、路由、输出是否经暂存、是否 bob）第一次录制写一行
 * 关键行，此后只计数。 */
static void
vp_log_frame(const struct d3d12_video_vp_layer_params *layer,
             const struct d3d12_video_vp_output_params *output, uint32_t n,
             uint32_t staged_in, int staged_out, int bob, const char *route)
{
   char in_formats[48];
   char key[128];
   size_t used = 0u;
   uint32_t i;

   in_formats[0] = '\0';
   for (i = 0; i < n; ++i) {
      used += (size_t)snprintf(&in_formats[used], sizeof in_formats - used,
                               i == 0u ? "%u" : ",%u",
                               (unsigned)layer[i].format);
      if (used >= sizeof in_formats)
         break;
   }
   snprintf(key, sizeof key, "vp-frame %s out=%u staged=%d bob=%d in=%s",
            route, (unsigned)output->format, staged_out, bob, in_formats);
   d3d12_log_once(vp_entry, key,
                  "video: ProcessFrame route=%s streams=%u in=%s out=%u "
                  "target=%ux%u staged_in=%u staged_out=%d bob=%d",
                  route, (unsigned)n, in_formats, (unsigned)output->format,
                  (unsigned)output->width, (unsigned)output->height,
                  (unsigned)staged_in, staged_out, bob);
}

/* ---- 录制入口 --------------------------------------------------------------- */

/* _0106 版的一帧参数是 0043 版加表尾一项：0043 的每个字段在新版里同偏移，整份
 * 0043 装得进 LUTMode 之前。 */
#define D3D12_VIDEO_FRAME_ARG_FIELD(field)                                   \
   _Static_assert(                                                           \
      offsetof(D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106,          \
               field) ==                                                     \
         offsetof(D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043,       \
                  field),                                                    \
      "the 0106 process input stream arguments must keep the 0043 prefix: "   \
      #field)

D3D12_VIDEO_FRAME_ARG_FIELD(InputStream);
D3D12_VIDEO_FRAME_ARG_FIELD(Transform);
D3D12_VIDEO_FRAME_ARG_FIELD(Flags);
D3D12_VIDEO_FRAME_ARG_FIELD(RateInfo);
D3D12_VIDEO_FRAME_ARG_FIELD(FilterLevels);
D3D12_VIDEO_FRAME_ARG_FIELD(AlphaBlending);
D3D12_VIDEO_FRAME_ARG_FIELD(FieldType);

_Static_assert(
   sizeof(D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043) <=
      offsetof(D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106, LUTMode),
   "the 0043 process input stream arguments must fit before LUTMode of the "
   "0106 arguments");

#undef D3D12_VIDEO_FRAME_ARG_FIELD

/* 录制期退回 bob 的原因。CUSTOM 流在这一帧没有交 IEP2 时按原因写一行；掩码取
 * iep2_log_mask 的第 8 位起（第 0～7 位是执行期 d3d12_vp_iep2.c 的同一个掩码），
 * 每个处理器每种原因只写第一次。 */
enum vp_iep2_record_reason {
   VP_IEP2_RECORD_BASE_STATE = 0,
   VP_IEP2_RECORD_REFS_MISSING,
   VP_IEP2_RECORD_HW_UNAVAILABLE,
   VP_IEP2_RECORD_FORMAT,
   VP_IEP2_RECORD_SIZE,
   VP_IEP2_RECORD_INVALID_REFS,
   VP_IEP2_RECORD_SESSION
};

#define VP_IEP2_RECORD_LOG_SHIFT 8u

static bool
vp_iep2_record_claim_reason(struct d3d12_video_processor *proc,
                            enum vp_iep2_record_reason reason)
{
   int32_t mask = (int32_t)(1u << (VP_IEP2_RECORD_LOG_SHIFT + (unsigned)reason));
   int32_t old;

   if (proc == NULL)
      return true;
   do {
      old = p_atomic_read(&proc->iep2_log_mask);
      if ((old & mask) != 0)
         return false;
   } while (p_atomic_cmpxchg(&proc->iep2_log_mask, old, old | mask) != old);
   return true;
}

static const char *
vp_iep2_record_reason_text(enum vp_iep2_record_reason reason)
{
   switch (reason) {
   case VP_IEP2_RECORD_BASE_STATE:     return "base-state";
   case VP_IEP2_RECORD_REFS_MISSING:   return "refs-missing";
   case VP_IEP2_RECORD_HW_UNAVAILABLE: return "hw-unavailable";
   case VP_IEP2_RECORD_FORMAT:         return "format";
   case VP_IEP2_RECORD_SIZE:           return "size";
   case VP_IEP2_RECORD_INVALID_REFS:   return "invalid-refs";
   case VP_IEP2_RECORD_SESSION:        return "session";
   }
   return "unknown";
}

/* 录制入口的核心：pLutModes 是这一帧每路的 LUTMode，NULL 表示没有查找表一项
 * （_0043 入口）。 */
static void
vp_process_frame_core(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *pOutputParameters,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *pInputStreamParameters,
   const D3D12DDI_VIDEO_PROCESS_TRANSFORM_LUT_0111_0 *pLutModes,
   UINT NumInputStreams)
{
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev = NULL;
   struct d3d12_cmd_pool *pool;
   void *cmdbuf = NULL;
   struct d3d12_video_processor *proc;
   struct d3d12_video_processor eff_proc;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043
      eff_in[D3D12_VIDEO_VP_MAX_STREAMS];
   bool any_custom = false;
   bool seg_started = false;
   struct d3d12_video_vp_frame_view view;
   struct d3d12_video_vp_frame_stream_view streams[D3D12_VIDEO_VP_MAX_STREAMS];
   struct d3d12_video_vp_planes planes[D3D12_VIDEO_VP_MAX_STREAMS + 1u];
   struct d3d12_video_vp_layer_params layer[D3D12_VIDEO_VP_MAX_STREAMS + 1u];
   struct d3d12_video_vp_output_params output;
   /* 输出第二趟（SOURCE_STREAM 的只写 alpha）的参数块：第一趟的副本，只改趟别
    * 与覆盖范围。 */
   struct d3d12_video_vp_output_params output_alpha;
   struct d3d12_video_vp_plan plan;
   /* 每路的查找表：本帧的取用信息（核对与暂存之后填）与换算一侧要的两项。 */
   struct vp_lut_stream lut_streams[D3D12_VIDEO_VP_MAX_STREAMS];
   struct d3d12_video_vp_lut_frame lut_frames[D3D12_VIDEO_VP_MAX_STREAMS];
   uint32_t lut_count = 0u;
   uint32_t lut_staged = 0u;
   enum d3d12_video_vp_route route;
   const char *why = NULL;
   unsigned char params_cpu[VP_PARAMS_MAX_BYTES];
   void *params_buffer = NULL;
   void *inter_buffer = NULL;
   void *staging_buffer[D3D12_VIDEO_VP_MAX_STREAMS];
   uint32_t staging_pitch[D3D12_VIDEO_VP_MAX_STREAMS];
   uint64_t staging_offset[D3D12_VIDEO_VP_MAX_STREAMS];
   uint64_t staging_address[D3D12_VIDEO_VP_MAX_STREAMS];
   uint64_t staging_size[D3D12_VIDEO_VP_MAX_STREAMS];
   uint64_t params_offset = 0u;
   uint64_t params_address = 0u;
   uint64_t params_size = 0u;
   /* 参数块里输出两份的地址：全部层参数之后，第二份接在第一份之后。查找表参数
    * 块接在输出参数块之后。 */
   uint64_t params_output = 0u;
   uint64_t params_output_alpha = 0u;
   uint64_t params_lut = 0u;
   uint32_t param_layers;
   uint64_t inter_offset = 0u;
   uint64_t inter_address = 0u;
   uint64_t inter_pitch;
   uint64_t inter_size;
   void *out_staging_buffer = NULL;
   uint32_t out_staging_pitch = 0u;
   uint64_t out_staging_offset = 0u;
   uint64_t out_staging_address = 0u;
   uint64_t out_staging_size = 0u;
   uint32_t groups_x;
   uint32_t groups_y;
   uint32_t staged_in = 0u;
   int staged_out = 0u;
   int bob = 0u;
   int alpha_pass = 0;
   int output_alpha_pass = 0;
   int preserve_alpha = 0;
   uint32_t bad_stream = 0u;
   /* 这一帧的两路输出里是保留资源的那几份：记下写记录的同一循环里填，写完这一帧
    * 之后在同一张命令缓冲上把它们的零页清回 0（见本函数末尾）。 */
   const struct d3d12_resource *reserved_out[2];
   uint32_t reserved_out_count = 0u;
   uint32_t i;
   HRESULT hr;

   /* 没有查找表一项的帧（_0043 入口）也走同一段核心：两份数组清成 0，各处按
    * enabled 跳过。 */
   memset(lut_streams, 0, sizeof lut_streams);
   memset(lut_frames, 0, sizeof lut_frames);

   if (!d3d12_cmd_list_recording_target(hCommandList, vp_entry, &dev, &cmdbuf))
      return;
   list = (struct d3d12_cmd_list *)hCommandList.pDrvPrivate;

   proc = (struct d3d12_video_processor *)hDrvVideoProcessor.pDrvPrivate;
   if (proc == NULL || proc->magic != D3D12_VIDEO_PROCESSOR_MAGIC) {
      D3D12_LOG_ONCE("vp processor not created",
                     "pfnProcessFrame: processor %p is not a created video "
                     "processor (magic 0x%08x), the frame is not recorded",
                     (const void *)proc, proc != NULL ? proc->magic : 0u);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return;
   }
   if (pOutputParameters == NULL || pInputStreamParameters == NULL ||
       NumInputStreams == 0u) {
      D3D12_LOG_ONCE("vp null frame arguments",
                     "pfnProcessFrame: invalid argument: output parameters %p, "
                     "input parameters %p, streams %u, the frame is not "
                     "recorded", (const void *)pOutputParameters,
                     (const void *)pInputStreamParameters,
                     (unsigned)NumInputStreams);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return;
   }

   /* 每帧核对：资源一侧的取值取自资源描述与这一帧的 InputStream。 */
   vp_frame_view_fill(proc, pOutputParameters, pInputStreamParameters,
                      NumInputStreams, &view, streams);
   if (!d3d12_video_vp_check_frame(&view, &bad_stream, &why)) {
      char value[160];

      /* 取值写该字段的实际取值：输入格式把资源格式与该路描述的格式都写出，
       * 其余写这一帧的原始取值；列表未列出的原因仍写所在一侧的资源指针。 */
      if (view.target_rect_empty || view.target_rect_reversed) {
         snprintf(value, sizeof value, "target=%ld,%ld to %ld,%ld",
                  (long)pOutputParameters->TargetRectangle.left,
                  (long)pOutputParameters->TargetRectangle.top,
                  (long)pOutputParameters->TargetRectangle.right,
                  (long)pOutputParameters->TargetRectangle.bottom);
      } else if (strcmp(why, D3D12_VIDEO_VP_WHY_INPUT_FORMAT) == 0) {
         snprintf(value, sizeof value, "%u described=%u",
                  view.stream[bad_stream].resource_format,
                  view.stream[bad_stream].desc_format);
      } else if (strcmp(why, D3D12_VIDEO_VP_WHY_INPUT_PLANE) == 0) {
         snprintf(value, sizeof value, "subresource=%u",
                  view.stream[bad_stream].subresource);
      } else if (strcmp(why, D3D12_VIDEO_VP_WHY_ORIENTATION) == 0) {
         snprintf(value, sizeof value, "%u", view.stream[bad_stream].orientation);
      } else if (strcmp(why, D3D12_VIDEO_VP_WHY_STEREO) == 0) {
         int present = bad_stream == D3D12_VIDEO_VP_STREAM_OUTPUT
                          ? view.output_stereo_stream_present
                          : view.stream[bad_stream].stereo_stream_present;

         snprintf(value, sizeof value, "%s", present ? "present" : "absent");
      } else if (strcmp(why, D3D12_VIDEO_VP_WHY_FIELD_TYPE) == 0) {
         snprintf(value, sizeof value, "%u", view.stream[bad_stream].field_type);
      } else {
         snprintf(value, sizeof value, "%p", (const void *)
                    (bad_stream != D3D12_VIDEO_VP_STREAM_OUTPUT &&
                     bad_stream < NumInputStreams
                        ? pInputStreamParameters[bad_stream]
                             .InputStream[0].hDrvInputTexture.pDrvPrivate
                        : pOutputParameters->OutputStream[0]
                             .hDrvTexture2D.pDrvPrivate));
      }
      vp_reject(why, value, bad_stream);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return;
   }

   /* 每路的查找表核对：接在现有的每帧核对之后。_0106 入口的帧才有这一项。 */
   if (pLutModes != NULL) {
      if (!vp_lut_check_frame(proc, pLutModes, NumInputStreams, lut_streams)) {
         d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
         return;
      }
      for (i = 0; i < NumInputStreams && i < D3D12_VIDEO_VP_MAX_STREAMS; ++i) {
         if (!lut_streams[i].enabled)
            continue;
         vp_log_lut_frame(
            &lut_streams[i],
            (uint32_t)d3d12_video_vp_fmt_of_dxgi(
               (uint32_t)proc->streams[i].Format));
      }
   }

   /* 平面信息：各路输入与输出（最后一项）。 */
   for (i = 0; i < NumInputStreams; ++i) {
      const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *args =
         &pInputStreamParameters[i];
      const struct d3d12_resource *resource =
         (const struct d3d12_resource *)
            args->InputStream[0].hDrvInputTexture.pDrvPrivate;

      hr = vp_planes_fill(dev, resource,
                          (uint32_t)proc->streams[i].Format,
                          args->InputStream[0].Subresource, &planes[i],
                          D3D12_VIDEO_VP_WHY_INPUT_RESOURCE, i);
      if (FAILED(hr)) {
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
   }
   {
      const struct d3d12_resource *resource =
         (const struct d3d12_resource *)
            pOutputParameters->OutputStream[0].hDrvTexture2D.pDrvPrivate;

      hr = vp_planes_fill(dev, resource, (uint32_t)proc->output.Format,
                          pOutputParameters->OutputStream[0].Subresource,
                          &planes[NumInputStreams],
                          D3D12_VIDEO_VP_WHY_OUTPUT_RESOURCE,
                          D3D12_VIDEO_VP_STREAM_OUTPUT);
      if (FAILED(hr)) {
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
   }

   /* 输出纹理不要求渲染目标、深度模板或无序访问标志，也可以是保留资源（单平面
    * 路径直接写它的地址）：两路输出是保留资源时记下，层级 2 交出之后清它的零页。
    * 处理列表就是 3D 列表对象，经 3D 的提交入口交出。记录失败时列表已进入出错
    * 态，这一帧不录。
    *
    * 清零本身不交给提交入口：带硬件单元的处理队列有上下文组，提交入口的整段清零
    * 被 queue->video_group 条件跳过（d3d12_queue.c）。所以照解码与编码列表的做法
    * （d3d12_video_aux.c、d3d12_reserved.c 的 d3d12_reserved_record_zero_page_clear）
    * 在这一帧录完、写到输出的各趟之后，把清零录进同一条命令缓冲：这里只把命中的
    * 两份资源记下来，录的位置在函数末尾（那之后的命令都读到 0）。 */
   for (i = 0; i < 2u; ++i) {
      const struct d3d12_resource *out_resource =
         (const struct d3d12_resource *)
            pOutputParameters->OutputStream[i].hDrvTexture2D.pDrvPrivate;

      if (!d3d12_cmd_list_track_reserved_write(hCommandList, vp_entry,
                                               out_resource))
         return;
      /* 与写记录同一组判定（建出且是保留资源）：不是保留资源的输出不进这一份，
       * 据此"没有保留资源输出时不多录命令"。 */
      if (d3d12_resource_is_created(out_resource) &&
          d3d12_reserved_is(out_resource))
         reserved_out[reserved_out_count++] = out_resource;
   }

   /* 启用了 CUSTOM 去隔行的流先调公共层计划；走 IEP2 时切出硬件段并在后备命令
    * 缓冲写入对应场的 bob 结果，主线后续（含 RGA3 与 PanVK 合成）改为读取会话
    * 逐行输出纹理，同时刷新局部 cmdbuf，不改 d3d12_video_vp_state.cpp。 */
   eff_proc = *proc;
   for (i = 0; i < NumInputStreams; ++i) {
      eff_in[i] = pInputStreamParameters[i];
      if ((proc->streams[i].DeinterlaceMode &
           D3D12_VIDEO_VP_DEINTERLACE_CUSTOM) == 0u)
         continue;

      any_custom = true;
      {
         const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *sarg =
            &pInputStreamParameters[i];
         const struct d3d12_video_facts *facts =
            (dev != NULL && dev->adapter != NULL)
               ? d3d12_adapter_video_facts(dev->adapter)
               : NULL;
         uint32_t in_w = planes[i].plane[0].width;
         uint32_t in_h = planes[i].plane[0].rows > 0.0f
                            ? (uint32_t)planes[i].plane[0].rows
                            : planes[i].plane[0].height;
         struct VcoreCDeintRequest deint_req;
         struct VcoreCDeintPlan deint_plan;
         bool iep2_done = false;
         /* 这一路没走成 IEP2 时的原因：驱动侧取句柄、资源、尺寸与会话的失败在下面
          * 的分支里填，计划侧给出的退回原因在分支之后填。 */
         enum vp_iep2_record_reason rec_reason = VP_IEP2_RECORD_BASE_STATE;
         const char *rec_field = "status";
         uint32_t rec_value = 0u;
         bool rec_set = false;

         memset(&deint_req, 0, sizeof(deint_req));
         deint_req.kind = VCORE_C_DEINT_KIND_ADAPTIVE;
         deint_req.frame_format = (uint32_t)sarg->FieldType;
         deint_req.output_index = sarg->RateInfo.OutputIndex;
         deint_req.past_frames = sarg->InputStream[0].ReferenceInfo.NumPastFrames;
         deint_req.future_frames =
            sarg->InputStream[0].ReferenceInfo.NumFutureFrames;
         deint_req.input_format = (uint32_t)proc->streams[i].Format;
         deint_req.width = in_w;
         deint_req.height = in_h;
         deint_req.hw_available =
            d3d12_vp_hw_available(facts, D3D12_VIDEO_UNIT_IEP2) ? 1 : 0;
         memset(&deint_plan, 0, sizeof(deint_plan));
         vcore_c_vp_deint_plan(&deint_req, &deint_plan);

         /* 状态换算层仅认 0 参考帧：无论走 IEP2 还是退回 bob 都清零局部副本的参考帧数。 */
         eff_proc.streams[i].NumPastFrames = 0u;
         eff_proc.streams[i].NumFutureFrames = 0u;
         memset(&eff_in[i].InputStream[0].ReferenceInfo, 0,
                sizeof(eff_in[i].InputStream[0].ReferenceInfo));

         /* IEP2 三项（取会话、取资源、开硬件段）的实现在 PanVK 一侧的库里，经视频
          * 子表调用：三项都在才走这一段，缺一项按无 PanVK 档跳过，由下面按计划的
          * 退回原因写行、退回 bob。 */
         const struct d3d12_video_backend *iep2_video =
            dev != NULL && dev->backend != NULL ? dev->backend->video : NULL;
         const bool iep2_entries =
            iep2_video != NULL && iep2_video->iep2_session_get != NULL &&
            iep2_video->iep2_session_get_resources != NULL &&
            iep2_video->iep2_seg_begin != NULL;

         if (iep2_entries && deint_plan.base_valid && deint_plan.use_iep2) {
            bool refs_ok =
               deint_plan.past_index <
                  sarg->InputStream[0].ReferenceInfo.NumPastFrames &&
               deint_plan.future_index <
                  sarg->InputStream[0].ReferenceInfo.NumFutureFrames &&
               sarg->InputStream[0].ReferenceInfo.hDrvPastFrames != NULL &&
               sarg->InputStream[0].ReferenceInfo.hDrvFutureFrames != NULL;
            const struct d3d12_resource *past_res =
               refs_ok
                  ? (const struct d3d12_resource *)
                       sarg->InputStream[0]
                          .ReferenceInfo.hDrvPastFrames[deint_plan.past_index]
                          .pDrvPrivate
                  : NULL;
            const struct d3d12_resource *future_res =
               refs_ok
                  ? (const struct d3d12_resource *)
                       sarg->InputStream[0]
                          .ReferenceInfo
                          .hDrvFutureFrames[deint_plan.future_index]
                          .pDrvPrivate
                  : NULL;
            struct d3d12_vp_iep2_session *sess = NULL;
            bool can_iep2 = refs_ok && d3d12_resource_is_created(past_res) &&
                            d3d12_resource_is_created(future_res) &&
                            (in_w & 1u) == 0u && (in_h & 1u) == 0u;

            if (can_iep2) {
               sess = iep2_video->iep2_session_get(dev, proc, i, in_w, in_h);
            } else if (!refs_ok ||
                       !d3d12_resource_is_created(past_res) ||
                       !d3d12_resource_is_created(future_res)) {
               /* 计划选了 IEP2，而参考帧句柄或资源不可用：按参考帧原因退回 bob。 */
               rec_reason = VP_IEP2_RECORD_INVALID_REFS;
               rec_field = "refs";
               rec_value = (d3d12_resource_is_created(past_res) ? 1u : 0u) +
                           (d3d12_resource_is_created(future_res) ? 1u : 0u);
               rec_set = true;
            } else {
               /* 奇数宽高不能交 IEP2：按尺寸原因退回 bob。 */
               rec_reason = VP_IEP2_RECORD_SIZE;
               rec_field = (in_w & 1u) != 0u ? "width" : "height";
               rec_value = (in_w & 1u) != 0u ? in_w : in_h;
               rec_set = true;
            }

            if (sess != NULL) {
               struct d3d12_resource *dst0 = NULL, *dst1 = NULL, *dst_res;
               struct d3d12_video_vp_planes dst_planes;
               void *iep2_fb_cmdbuf = NULL;

               iep2_video->iep2_session_get_resources(sess, &dst0, &dst1, NULL,
                                                      NULL, NULL);
               dst_res = deint_plan.use_dst == 0u ? dst0 : dst1;
               hr = vp_planes_fill(dev, dst_res,
                                   (uint32_t)proc->streams[i].Format, 0u,
                                   &dst_planes, vp_entry, i);
               if (FAILED(hr)) {
                  d3d12_cmd_list_backend_failed(hCommandList, hr);
                  return;
               }
               hr = iep2_video->iep2_seg_begin(
                  hCommandList, proc, i, in_w, in_h, sarg,
                  deint_plan.field_order, deint_plan.past_index,
                  deint_plan.future_index, &iep2_fb_cmdbuf);
               if (FAILED(hr))
                  return;
               if (!d3d12_video_vp_record_bob(list, hCommandList, dev,
                                              iep2_fb_cmdbuf, &planes[i],
                                              (int)deint_plan.use_dst,
                                              &dst_planes))
                  return;
               hr = d3d12_vp_hw_seg_end(hCommandList);
               if (FAILED(hr))
                  return;
               if (!d3d12_cmd_list_recording_target(hCommandList, vp_entry,
                                                    &dev, &cmdbuf))
                  return;

               planes[i] = dst_planes;
               eff_in[i].FieldType = D3D12DDI_VIDEO_FIELD_TYPE_0020_NONE;
               eff_in[i].RateInfo.OutputIndex = 0u;
               eff_in[i].InputStream[0].hDrvInputTexture.pDrvPrivate = dst_res;
               eff_in[i].InputStream[0].Subresource = 0u;
               eff_proc.streams[i].DeinterlaceMode =
                  D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_NONE;
               iep2_done = true;
            } else if (can_iep2) {
               rec_reason = VP_IEP2_RECORD_SESSION;
               rec_field = "width";
               rec_value = in_w;
               rec_set = true;
            }
         }
         /* 没走成 IEP2 的 CUSTOM 流写一行原因（每处理器每原因一次）：计划给出的
          * 退回原因、基线拒绝与驱动侧的失败都在这里补齐；逐行帧不用去隔行，
          * 计划不给原因，也不写。 */
         if (!iep2_done && !rec_set) {
            if (!deint_plan.base_valid) {
               rec_reason = VP_IEP2_RECORD_BASE_STATE;
               rec_field = "status";
               rec_value = deint_plan.base_status;
               rec_set = true;
            } else if (deint_plan.fallback ==
                       (uint32_t)VCORE_C_FALLBACK_REFS_MISSING) {
               rec_reason = VP_IEP2_RECORD_REFS_MISSING;
               rec_field = deint_req.past_frames == 0u ? "past" : "future";
               rec_value = 0u;
               rec_set = true;
            } else if (deint_plan.fallback ==
                       (uint32_t)VCORE_C_FALLBACK_HW_UNAVAILABLE) {
               rec_reason = VP_IEP2_RECORD_HW_UNAVAILABLE;
               rec_field = "available";
               rec_value = (uint32_t)deint_req.hw_available;
               rec_set = true;
            } else if (deint_plan.fallback ==
                       (uint32_t)VCORE_C_FALLBACK_FORMAT) {
               rec_reason = VP_IEP2_RECORD_FORMAT;
               rec_field = "format";
               rec_value = deint_req.input_format;
               rec_set = true;
            } else if (deint_plan.fallback ==
                       (uint32_t)VCORE_C_FALLBACK_SIZE) {
               rec_reason = VP_IEP2_RECORD_SIZE;
               rec_field = "size";
               rec_value = deint_req.width;
               rec_set = true;
            }
         }
         if (rec_set && vp_iep2_record_claim_reason(proc, rec_reason)) {
            if (rec_reason == VP_IEP2_RECORD_SIZE) {
               d3d12_log("d3d12: video-hw iep2 proc=%p stream=%u "
                         "reason=size field=size value=%ux%u, fallback=bob",
                         (const void *)proc, (unsigned)i,
                         (unsigned)deint_req.width,
                         (unsigned)deint_req.height);
            } else {
               d3d12_log("d3d12: video-hw iep2 proc=%p stream=%u "
                         "reason=%s field=%s value=%u, fallback=bob",
                         (const void *)proc, (unsigned)i,
                         vp_iep2_record_reason_text(rec_reason), rec_field,
                         (unsigned)rec_value);
            }
         }
         /* 未走成 IEP2 的隔行流按 bob 退回：补上 BOB 标志，使状态换算层按场取行
          * 而不会因为缺乏 BOB 位而退化为逐行采样。 */
         if (!iep2_done && deint_plan.base_valid &&
             (deint_plan.base_interlaced != 0 ||
              sarg->FieldType != D3D12DDI_VIDEO_FIELD_TYPE_0020_NONE)) {
            eff_proc.streams[i].DeinterlaceMode |=
               D3D12_VIDEO_VP_DEINTERLACE_BOB;
         }
      }
   }

   /* 分流接入点：核对、查找表核对与平面信息之后调一次；走 RGA3 时开硬件段并
    * 把 PanVK 录进它交出的后备命令缓冲。 */
   {
      bool lut_composite = false;

      for (i = 0; i < NumInputStreams; ++i) {
         if (lut_streams[i].enabled) {
            lut_composite = true;
            break;
         }
      }
      route = d3d12_video_vp_route_of(dev, proc, pOutputParameters, eff_in,
                                       NumInputStreams, planes, lut_composite,
                                       &why);
   }
   if (route == D3D12_VIDEO_VP_ROUTE_RGA3) {
      void *fb_cmdbuf = NULL;

      hr = d3d12_video_vp_rga3_seg_begin(hCommandList, dev, proc,
                                         pOutputParameters, eff_in,
                                         NumInputStreams, planes, &fb_cmdbuf);
      if (FAILED(hr))
         return;
      cmdbuf = fb_cmdbuf;
      seg_started = true;
   } else if (route != D3D12_VIDEO_VP_ROUTE_PANVK) {
      D3D12_LOG_ONCE("vp route not implemented",
                     "video: ProcessFrame route=%d is not implemented in this "
                     "build (route=%s), the frame is not recorded",
                     (int)route, why != NULL ? why : "unknown");
      d3d12_cmd_list_backend_failed(hCommandList, E_NOTIMPL);
      return;
   }

   /* 换算。目标矩形整块落在输出面之外时换算回 TARGET_RECT：这一帧整帧不录，
    * 写一行说明，不置出错（D3D11 一侧"整块在外时不绘制"）。空矩形与反向已由
    * 每帧核对拒绝，到这里的都是非空非反向。 */
   if (pLutModes != NULL) {
      for (i = 0; i < NumInputStreams && i < D3D12_VIDEO_VP_MAX_STREAMS; ++i) {
         lut_frames[i].enabled = lut_streams[i].enabled ? 1u : 0u;
         if (!lut_streams[i].enabled) {
            lut_frames[i].color_space_out = 0u;
            lut_frames[i].format_3d = 0u;
            lut_frames[i].upsampled_chroma = 0u;
            continue;
         }
         lut_frames[i].color_space_out =
            (uint32_t)lut_streams[i].mode->Configuration.ColorSpace3DLUTOutput;
         lut_frames[i].format_3d =
            (uint32_t)lut_streams[i].mode->Configuration.Format3DLUT;
         lut_frames[i].upsampled_chroma =
            (uint32_t)lut_streams[i].mode->Configuration.UpsampledChromaInput;
      }
   }
   if (!d3d12_video_vp_build_params_lut(any_custom ? &eff_proc : proc,
                                        pOutputParameters, eff_in,
                                        NumInputStreams,
                                        pLutModes != NULL ? lut_frames : NULL,
                                        planes, layer, &output, &plan)) {
      if (plan.status == D3D12_VIDEO_VP_BUILD_TARGET_RECT) {
         char key[128];

         snprintf(key, sizeof key, "vp-target-off-output %ld,%ld to %ld,%ld",
                  (long)pOutputParameters->TargetRectangle.left,
                  (long)pOutputParameters->TargetRectangle.top,
                  (long)pOutputParameters->TargetRectangle.right,
                  (long)pOutputParameters->TargetRectangle.bottom);
         d3d12_log_once(vp_entry, key,
                        "video: ProcessFrame not-applied field=target-rect "
                        "value=%ld,%ld to %ld,%ld (the target rectangle lies "
                        "entirely outside the output surface; nothing is "
                        "recorded)",
                        (long)pOutputParameters->TargetRectangle.left,
                        (long)pOutputParameters->TargetRectangle.top,
                        (long)pOutputParameters->TargetRectangle.right,
                        (long)pOutputParameters->TargetRectangle.bottom);
         if (seg_started)
            (void)d3d12_vp_hw_seg_end(hCommandList);
         return;
      }
      vp_reject_build(proc, plan.status, plan.bad_stream, pOutputParameters,
                      eff_in);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return;
   }

   /* SOURCE_STREAM：指定的那一路本帧画了、格式带 alpha、输出也带 alpha 时，
    * 各层之后多派一趟这一路的只写 alpha（平面 alpha 不参与），输出录两趟：
    * 第一趟整块目标矩形只写 RGB、保留目标的 alpha，第二趟只在这一路的目标矩形
    * 与输出目标矩形的交内写 alpha，交之外的目标 alpha 不改。格式不带 alpha 的
    * 一路由背景连同 1.0 写满，换算一侧已把输出的 alpha_write 置 1。目标 alpha
    * 不写时（DESTINATION 与 SOURCE_STREAM 指定的那一路本帧没画）以及两趟输出
    * 的第一趟，非线性输出要先拷入目标矩形，输出一趟才能保留原来的 alpha。 */
   alpha_pass = 0;
   param_layers = NumInputStreams;
   if (plan.alpha_stream >= 0 && (uint32_t)plan.alpha_stream < NumInputStreams) {
      const uint32_t s = (uint32_t)plan.alpha_stream;

      if (plan.layer[s].status == D3D12_VIDEO_VP_LAYER_DRAWN &&
          d3d12_video_vp_fmt_has_alpha((enum d3d12_video_vp_fmt)layer[s].format) &&
          d3d12_video_vp_fmt_has_alpha(
             d3d12_video_vp_fmt_of_dxgi((uint32_t)proc->output.Format))) {
         alpha_pass = 1;
         ++param_layers;
      }
   }
   output_alpha_pass = alpha_pass;
   preserve_alpha = output.alpha_write == 0u || output_alpha_pass;
   /* 两趟输出的第一趟整块只写 RGB，alpha 由第二趟写。 */
   if (output_alpha_pass)
      output.alpha_write = 0u;

   pool = list != NULL ? d3d12_cmd_list_pool(list) : NULL;
   if (pool == NULL) {
      D3D12_LOG_ONCE("vp no command pool",
                     "pfnProcessFrame: command list %p has no command pool, "
                     "the frame is not recorded", (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }

   /* 1. 非线性输入的暂存：只拷源矩形那一块，拷完一次屏障接到计算读。 */
   for (i = 0; i < NumInputStreams; ++i) {
      const struct d3d12_video_vp_plane *p0 = &planes[i].plane[0];
      const D3D12DDI_RECT *src =
         &eff_in[i].Transform.SourceRectangle;
      enum d3d12_video_vp_fmt fmt =
         d3d12_video_vp_fmt_of_dxgi((uint32_t)proc->streams[i].Format);
      uint32_t width;
      uint32_t height;
      uint32_t bpp;
      const struct d3d12_resource *resource =
         (const struct d3d12_resource *)
            eff_in[i].InputStream[0].hDrvInputTexture.pDrvPrivate;

      staging_buffer[i] = NULL;
      if (p0->linear || plan.layer[i].status != D3D12_VIDEO_VP_LAYER_DRAWN)
         continue;

      width = (uint32_t)(src->right - src->left);
      height = (uint32_t)(src->bottom - src->top);
      bpp = vp_fmt_bytes_per_pixel(fmt);
      if (bpp == 0u || width == 0u || height == 0u) {
         D3D12_LOG_ONCE("vp staged input format",
                        "pfnProcessFrame: stream %u format %u cannot be staged "
                        "(bytes per pixel %u, source %ux%u), the frame is not "
                        "recorded", (unsigned)i, (unsigned)fmt, (unsigned)bpp,
                        (unsigned)width, (unsigned)height);
         d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
         return;
      }
      vp_staging_layout(fmt, width, height, &staging_pitch[i],
                        &staging_size[i]);
      hr = d3d12_cmd_pool_scratch(pool, staging_size[i], VP_SCRATCH_ALIGN,
                                  &staging_buffer[i], &staging_offset[i],
                                  &staging_address[i]);
      if (FAILED(hr) || staging_buffer[i] == NULL) {
         D3D12_LOG_ONCE("vp staged input scratch",
                        "pfnProcessFrame: command pool %p could not provide "
                        "%llu bytes for the staging of stream %u (HRESULT "
                        "0x%08lx), the frame is not recorded",
                        (void *)pool, (unsigned long long)staging_size[i],
                        (unsigned)i, (unsigned long)(SUCCEEDED(hr) ? E_FAIL : hr));
         d3d12_cmd_list_backend_failed(hCommandList,
                                       SUCCEEDED(hr) ? E_FAIL : hr);
         return;
      }
      hr = vp_image_copy(dev, cmdbuf, 1, resource->texture.image,
                         eff_in[i].InputStream[0].Subresource,
                         view.stream[i].mip_levels, view.stream[i].array_size,
                         src->left, src->top, width, height, 1u, 0u,
                         staging_pitch[i],
                         bpp, staging_buffer[i], staging_offset[i]);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("vp staged input copy",
                        "pfnProcessFrame: backend cmd_copy_image_to_buffer for "
                        "stream %u returned HRESULT 0x%08lx, the frame is not "
                        "recorded", (unsigned)i, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }

      /* 暂存里的坐标原点随之平移：原平面的归一化坐标改成暂存块的坐标。 */
      vp_stage_layer(&layer[i], p0, src, staging_address[i], staging_pitch[i]);
      ++staged_in;
   }

   /* 1b. 查找表的暂存：本帧画了的一路，每张表拷进临时缓冲（一维表一行、三维表
    * 一整块）。三维表的区域与缓冲的层高是一边的顶点数，行距按 256。 */
   for (i = 0; i < NumInputStreams; ++i) {
      struct vp_lut_stream *s = &lut_streams[i];

      if (!s->enabled || plan.layer[i].status != D3D12_VIDEO_VP_LAYER_DRAWN)
         continue;
      if (!vp_lut_stage_table(
             hCommandList, dev, cmdbuf, pool, s->table1d,
             s->mode->Subresource1DLUT, (uint32_t)D3D12_VIDEO_LUT_NATIVE_1D_SIZE,
             1u, 1u, 0u, s->row1d, s->size1d, s->bpp1d, i, "1D", &s->addr1d))
         return;
      if (s->spacing != NULL &&
          !vp_lut_stage_table(
             hCommandList, dev, cmdbuf, pool, s->spacing,
             s->mode->Subresource1DLUTInputSpacing,
             (uint32_t)D3D12_VIDEO_LUT_NATIVE_1D_SIZE, 1u, 1u, 0u,
             s->row_spacing, s->size_spacing,
             vp_lut_bytes_per_pixel(D3D12_VIDEO_LUT_FORMAT_R16_FLOAT), i,
             "1D spacing", &s->addr_spacing))
         return;
      if (!vp_lut_stage_table(hCommandList, dev, cmdbuf, pool, s->table3d, 0u,
                              s->n, s->n, s->n, s->n, s->row, s->size3d,
                              s->bpp3d, i, "3D", &s->addr3d))
         return;
      s->staged = 1;
      s->slot = lut_count++;
      ++lut_staged;
   }
   /* 非线性输入的暂存与查找表的暂存合成一条屏障：都是传输写、计算读。 */
   if (staged_in != 0u || lut_staged != 0u) {
      if (!vp_barrier(hCommandList, dev, cmdbuf, D3D12_CMD_STAGE_ALL_TRANSFER,
                      D3D12_CMD_ACCESS_TRANSFER_WRITE,
                      D3D12_CMD_STAGE_COMPUTE_SHADER,
                      D3D12_CMD_ACCESS_SHADER_READ,
                      lut_staged != 0u ? "staging input and LUT tables"
                                       : "staging input"))
         return;
   }

   /* 2. 中间缓冲：RGBA16F，宽高是裁到输出面内的目标矩形，行距是宽 × 8。 */
   inter_pitch = (uint64_t)plan.target_width * D3D12_VIDEO_VP_INTERMEDIATE_BPP;
   inter_size = inter_pitch * plan.target_height;
   if (inter_pitch == 0u || inter_size == 0u) {
      D3D12_LOG_ONCE("vp empty intermediate",
                     "pfnProcessFrame: the clipped target rectangle is %ux%u, "
                     "there is no intermediate buffer to record, the frame is "
                     "not recorded", (unsigned)plan.target_width,
                     (unsigned)plan.target_height);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return;
   }
   hr = d3d12_cmd_pool_scratch(pool, inter_size, VP_SCRATCH_ALIGN,
                               &inter_buffer, &inter_offset, &inter_address);
   if (FAILED(hr) || inter_buffer == NULL) {
      D3D12_LOG_ONCE("vp intermediate scratch",
                     "pfnProcessFrame: command pool %p could not provide %llu "
                     "bytes for the intermediate buffer (HRESULT 0x%08lx), the "
                     "frame is not recorded", (void *)pool,
                     (unsigned long long)inter_size,
                     (unsigned long)(SUCCEEDED(hr) ? E_FAIL : hr));
      d3d12_cmd_list_backend_failed(hCommandList,
                                    SUCCEEDED(hr) ? E_FAIL : hr);
      return;
   }

   /* 3. 非线性输出的暂存（只出现在 RGB 输出上）。保留目标 alpha 时先把目标
    * 矩形拷进暂存（不写 alpha 与两趟输出的第一趟都要读原来的 alpha）；否则
    * 输出一趟之后才拷回。 */
   {
      enum d3d12_video_vp_fmt out_fmt =
         d3d12_video_vp_fmt_of_dxgi((uint32_t)proc->output.Format);
      const struct d3d12_video_vp_plane *p0 = &planes[NumInputStreams].plane[0];
      const struct d3d12_resource *resource =
         (const struct d3d12_resource *)
            pOutputParameters->OutputStream[0].hDrvTexture2D.pDrvPrivate;
      uint32_t bpp = vp_fmt_bytes_per_pixel(out_fmt);

      out_staging_buffer = NULL;
      if (!p0->linear && bpp != 0u) {
         vp_staging_layout(out_fmt, plan.target_width, plan.target_height,
                           &out_staging_pitch, &out_staging_size);
         hr = d3d12_cmd_pool_scratch(pool, out_staging_size, VP_SCRATCH_ALIGN,
                                     &out_staging_buffer, &out_staging_offset,
                                     &out_staging_address);
         if (FAILED(hr) || out_staging_buffer == NULL) {
            D3D12_LOG_ONCE("vp output staging scratch",
                           "pfnProcessFrame: command pool %p could not provide "
                           "%llu bytes for the output staging (HRESULT 0x%08lx), "
                           "the frame is not recorded", (void *)pool,
                           (unsigned long long)out_staging_size,
                           (unsigned long)(SUCCEEDED(hr) ? E_FAIL : hr));
            d3d12_cmd_list_backend_failed(hCommandList,
                                          SUCCEEDED(hr) ? E_FAIL : hr);
            return;
         }
         /* 目标 alpha 要保留（不写 alpha 或两趟输出的第一趟）：先把目标矩形
          * 拷进暂存，输出一趟读到原来的 alpha 才只换 RGB。 */
         if (preserve_alpha) {
            hr = vp_image_copy(dev, cmdbuf, 1, resource->texture.image,
                               pOutputParameters->OutputStream[0].Subresource,
                               view.output_mip_levels, view.output_array_size,
                               (int32_t)plan.target_x, (int32_t)plan.target_y,
                               plan.target_width, plan.target_height, 1u, 0u,
                               out_staging_pitch, bpp, out_staging_buffer,
                               out_staging_offset);
            if (FAILED(hr)) {
               D3D12_LOG_ONCE("vp output staging copy",
                              "pfnProcessFrame: backend cmd_copy_image_to_buffer "
                              "for the output staging returned HRESULT 0x%08lx, "
                              "the frame is not recorded", (unsigned long)hr);
               d3d12_cmd_list_backend_failed(hCommandList, hr);
               return;
            }
            if (!vp_barrier(hCommandList, dev, cmdbuf,
                            D3D12_CMD_STAGE_ALL_TRANSFER,
                            D3D12_CMD_ACCESS_TRANSFER_WRITE,
                            D3D12_CMD_STAGE_COMPUTE_SHADER,
                            D3D12_CMD_ACCESS_SHADER_READ |
                               D3D12_CMD_ACCESS_SHADER_WRITE,
                            "output staging read"))
               return;
         }
         vp_stage_output(&output, out_staging_address, out_staging_pitch);
         staged_out = 1;
      }
   }

   /* 4. 参数块：每层一份（SOURCE_STREAM 的只写 alpha 一趟另占一份）、输出一份
    * （两趟输出时两份）、走复合级的每一路一份查找表参数块，从临时缓冲分配后一次
    * 更新。 */
   params_size = (uint64_t)param_layers * sizeof layer[0] + sizeof output +
                 (output_alpha_pass ? sizeof output_alpha : 0u) +
                 (uint64_t)lut_count * sizeof(struct d3d12_video_vp_lut_params);
   hr = d3d12_cmd_pool_scratch(pool, params_size, VP_SCRATCH_ALIGN,
                               &params_buffer, &params_offset,
                               &params_address);
   if (FAILED(hr) || params_buffer == NULL) {
      D3D12_LOG_ONCE("vp parameter scratch",
                     "pfnProcessFrame: command pool %p could not provide %llu "
                     "bytes for the parameter blocks (HRESULT 0x%08lx), the "
                     "frame is not recorded", (void *)pool,
                     (unsigned long long)params_size,
                     (unsigned long)(SUCCEEDED(hr) ? E_FAIL : hr));
      d3d12_cmd_list_backend_failed(hCommandList,
                                    SUCCEEDED(hr) ? E_FAIL : hr);
      return;
   }
   for (i = 0; i < NumInputStreams; ++i) {
      layer[i].inter_addr = inter_address;
      layer[i].inter_pitch = (uint32_t)inter_pitch;
      if (layer[i].field >= 0)
         bob = 1;
   }
   output.inter_addr = inter_address;
   output.inter_pitch = (uint32_t)inter_pitch;

   /* SOURCE_STREAM 的只写 alpha 一趟的参数块：取第一趟的副本，覆盖范围收窄到
    * 这一路的目标矩形与输出目标矩形的交。中间缓冲的地址加交的左、上偏移，第
    * 二趟从交的左上角逐行读；输出面的原点同样加这个偏移，宽度与高度取交的宽
    * 高。其余字段（平面地址与行距、编码半、输出色度偏移）与第一趟相同。 */
   if (output_alpha_pass) {
      const struct d3d12_video_vp_layer_plan *lp =
         &plan.layer[plan.alpha_stream];
      const uint32_t dx = lp->clip[0];
      const uint32_t dy = lp->clip[1];

      output_alpha = output;
      output_alpha.alpha_write = 1u;
      output_alpha.inter_addr =
         inter_address + (uint64_t)dy * inter_pitch +
         (uint64_t)dx * D3D12_VIDEO_VP_INTERMEDIATE_BPP;
      output_alpha.origin0_x = output.origin0_x + dx;
      output_alpha.origin0_y = output.origin0_y + dy;
      output_alpha.origin1_x = output_alpha.origin0_x / 2u;
      output_alpha.origin1_y = output_alpha.origin0_y / 2u;
      output_alpha.width = lp->clip[2] - dx;
      output_alpha.height = lp->clip[3] - dy;
   }

   /* SOURCE_STREAM 的只写 alpha 一趟与画颜色的那一趟共用一切，只有趟别不同；
    * 参数块在运行期不再改，所以另占一份。 */
   if (alpha_pass) {
      layer[NumInputStreams] = layer[plan.alpha_stream];
      layer[NumInputStreams].mode = D3D12_VIDEO_VP_PASS_LAYER_ALPHA;
      /* 只写 alpha 的一趟不读颜色，查找表一段不填（省两次查表）。 */
      layer[NumInputStreams].lut_params = 0u;
   }

   /* 输出参数块接在全部层参数之后（只写 alpha 那份层参数占 NumInputStreams
    * 下标，与输出块不重叠）；两趟输出时第二份紧接第一份；查找表参数块接在输出
    * 参数块之后。层参数块的 lut_params 填各自那一份的地址。 */
   params_output = params_address + (uint64_t)param_layers * sizeof layer[0];
   params_lut = params_output + sizeof output;
   if (output_alpha_pass)
      params_lut += sizeof output_alpha;
   for (i = 0; i < NumInputStreams; ++i) {
      if (!lut_streams[i].staged)
         continue;
      layer[i].lut_params =
         params_lut + (uint64_t)lut_streams[i].slot *
                         sizeof(struct d3d12_video_vp_lut_params);
   }
   memcpy(params_cpu, layer, (size_t)param_layers * sizeof layer[0]);
   memcpy(params_cpu + (size_t)param_layers * sizeof layer[0], &output,
          sizeof output);
   if (output_alpha_pass) {
      unsigned char *alpha_block =
         params_cpu + (size_t)param_layers * sizeof layer[0] + sizeof output;

      params_output_alpha = params_output + sizeof output;
      memcpy(alpha_block, &output_alpha, sizeof output_alpha);
   }
   /* 每份查找表参数块接在输出参数块之后，与层参数块同一次 cmd_update_buffer
    * 上传。 */
   for (i = 0; i < NumInputStreams; ++i) {
      struct d3d12_video_vp_lut_params lut_params;

      if (!lut_streams[i].staged)
         continue;
      vp_lut_params_fill(&lut_params, &lut_streams[i],
                         (uint32_t)proc->streams[i].Format);
      memcpy(params_cpu + (size_t)(params_lut - params_address) +
                (size_t)lut_streams[i].slot *
                   sizeof(struct d3d12_video_vp_lut_params),
             &lut_params, sizeof lut_params);
   }
   if (dev->backend == NULL || dev->backend->cmd->cmd_update_buffer == NULL) {
      D3D12_LOG_ONCE("vp no update backend",
                     "pfnProcessFrame: this build has no update buffer backend, "
                     "the frame is not recorded");
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   hr = dev->backend->cmd->cmd_update_buffer(dev, cmdbuf, params_buffer,
                                        params_offset, params_size, params_cpu);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("vp parameter update",
                     "pfnProcessFrame: backend cmd_update_buffer returned HRESULT "
                     "0x%08lx, the frame is not recorded", (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }
   if (!vp_barrier(hCommandList, dev, cmdbuf, D3D12_CMD_STAGE_ALL_TRANSFER,
                   D3D12_CMD_ACCESS_TRANSFER_WRITE,
                   D3D12_CMD_STAGE_COMPUTE_SHADER,
                   D3D12_CMD_ACCESS_SHADER_READ, "parameter upload"))
      return;

   /* 5. 背景一趟：整块写背景色与要写的 alpha（alpha 由换算一侧按填充模式填）。 */
   d3d12_video_vp_groups(plan.target_width, plan.target_height, &groups_x,
                         &groups_y);
   if (!vp_dispatch(list, hCommandList, dev, cmdbuf,
                    D3D12_INTERNAL_SHADER_VP_BACKGROUND,
                    D3D12_VIDEO_VP_PASS_BACKGROUND,
                    params_output, groups_x, groups_y))
      return;
   if (!vp_barrier(hCommandList, dev, cmdbuf, D3D12_CMD_STAGE_COMPUTE_SHADER,
                   D3D12_CMD_ACCESS_SHADER_WRITE,
                   D3D12_CMD_STAGE_COMPUTE_SHADER,
                   D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE,
                   "background"))
      return;

   /* 6. 每路一趟层：只处理这一路与输出目标矩形的交（裁剪框已在参数块里）。 */
   for (i = 0; i < NumInputStreams; ++i) {
      const struct d3d12_video_vp_layer_plan *lp = &plan.layer[i];

      if (lp->status != D3D12_VIDEO_VP_LAYER_DRAWN)
         continue;
      d3d12_video_vp_groups(lp->clip[2], lp->clip[3], &groups_x, &groups_y);
      if (!vp_dispatch(list, hCommandList, dev, cmdbuf,
                       D3D12_INTERNAL_SHADER_VP_LAYER,
                       D3D12_VIDEO_VP_PASS_LAYER_RGB,
                       params_address + (uint64_t)i * sizeof layer[0], groups_x,
                       groups_y))
         return;
      if (!vp_barrier(hCommandList, dev, cmdbuf,
                      D3D12_CMD_STAGE_COMPUTE_SHADER,
                      D3D12_CMD_ACCESS_SHADER_WRITE,
                      D3D12_CMD_STAGE_COMPUTE_SHADER,
                      D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE,
                      "layer"))
         return;
   }

   /* 7. SOURCE_STREAM 的只写 alpha：各层之后把指定的那一路再派一趟，平面 alpha
    * 不参与（着色器的只写 alpha 模式只取采样到的像素 alpha）。 */
   if (alpha_pass) {
      const uint32_t s = (uint32_t)plan.alpha_stream;
      const struct d3d12_video_vp_layer_plan *lp = &plan.layer[s];

      d3d12_video_vp_groups(lp->clip[2], lp->clip[3], &groups_x, &groups_y);
      if (!vp_dispatch(list, hCommandList, dev, cmdbuf,
                       D3D12_INTERNAL_SHADER_VP_LAYER,
                       D3D12_VIDEO_VP_PASS_LAYER_ALPHA,
                       params_address + (uint64_t)NumInputStreams * sizeof layer[0],
                       groups_x, groups_y))
         return;
      if (!vp_barrier(hCommandList, dev, cmdbuf,
                      D3D12_CMD_STAGE_COMPUTE_SHADER,
                      D3D12_CMD_ACCESS_SHADER_WRITE,
                      D3D12_CMD_STAGE_COMPUTE_SHADER,
                      D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE,
                      "alpha"))
         return;
   }

   /* 8. 输出：NV12、P010 分亮度与色度两趟（色度按输出的采样位置）。RGB 一趟；
    * SOURCE_STREAM 的 alpha 流本帧画了时两趟，第一趟整块目标矩形只写 RGB、保留
    * 目标的 alpha，第二趟只在 alpha 流的矩形内写 alpha，两趟之间接一条计算写到
    * 计算读写的屏障。 */
   if (vp_fmt_two_planes(d3d12_video_vp_fmt_of_dxgi(
          (uint32_t)proc->output.Format))) {
      d3d12_video_vp_groups(plan.target_width, plan.target_height, &groups_x,
                            &groups_y);
      if (!vp_dispatch(list, hCommandList, dev, cmdbuf,
                       D3D12_INTERNAL_SHADER_VP_OUTPUT,
                       D3D12_VIDEO_VP_PASS_OUTPUT_LUMA, params_output, groups_x,
                       groups_y))
         return;
      d3d12_video_vp_chroma_groups(plan.target_width, plan.target_height,
                                   output.origin0_x, output.origin0_y, &groups_x,
                                   &groups_y);
      if (!vp_dispatch(list, hCommandList, dev, cmdbuf,
                       D3D12_INTERNAL_SHADER_VP_OUTPUT,
                       D3D12_VIDEO_VP_PASS_OUTPUT_CHROMA, params_output, groups_x,
                       groups_y))
         return;
   } else {
      d3d12_video_vp_groups(plan.target_width, plan.target_height, &groups_x,
                            &groups_y);
      if (!vp_dispatch(list, hCommandList, dev, cmdbuf,
                       D3D12_INTERNAL_SHADER_VP_OUTPUT,
                       D3D12_VIDEO_VP_PASS_OUTPUT_RGB, params_output, groups_x,
                       groups_y))
         return;
      if (output_alpha_pass) {
         d3d12_video_vp_groups(output_alpha.width, output_alpha.height, &groups_x,
                               &groups_y);
         if (!vp_barrier(hCommandList, dev, cmdbuf,
                         D3D12_CMD_STAGE_COMPUTE_SHADER,
                         D3D12_CMD_ACCESS_SHADER_WRITE,
                         D3D12_CMD_STAGE_COMPUTE_SHADER,
                         D3D12_CMD_ACCESS_SHADER_READ |
                            D3D12_CMD_ACCESS_SHADER_WRITE, "output alpha"))
            return;
         if (!vp_dispatch(list, hCommandList, dev, cmdbuf,
                          D3D12_INTERNAL_SHADER_VP_OUTPUT,
                          D3D12_VIDEO_VP_PASS_OUTPUT_RGB, params_output_alpha,
                          groups_x, groups_y))
            return;
      }
   }
   if (!vp_barrier(hCommandList, dev, cmdbuf, D3D12_CMD_STAGE_COMPUTE_SHADER,
                   D3D12_CMD_ACCESS_SHADER_WRITE,
                   D3D12_CMD_STAGE_ALL_TRANSFER | D3D12_CMD_STAGE_COMPUTE_SHADER,
                   D3D12_CMD_ACCESS_TRANSFER_READ | D3D12_CMD_ACCESS_TRANSFER_WRITE |
                      D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE,
                   "output"))
      return;

   /* 9. 非线性输出拷回：只拷目标矩形那一块。 */
   if (out_staging_buffer != NULL) {
      enum d3d12_video_vp_fmt out_fmt =
         d3d12_video_vp_fmt_of_dxgi((uint32_t)proc->output.Format);
      const struct d3d12_resource *resource =
         (const struct d3d12_resource *)
            pOutputParameters->OutputStream[0].hDrvTexture2D.pDrvPrivate;
      uint32_t bpp = vp_fmt_bytes_per_pixel(out_fmt);
      bool begun;

      /* 这条拷回也要套谓词区间：谓词跳过时上面各趟派发不干活，暂存里仍是未被
       * 写过的内容；拷回不受条件渲染管时，这份内容会写进应用可见的输出面，违反
       * "跳过的一帧不产生任何可见写入"。cover_meta 必须为真：buffer→image 的拷回
       * 在 PanVK 里是图形或计算的 meta 作业，cover_meta 为假时 meta 在开始前把条件
       * 渲染关掉（panvk_vX_cmd_meta.c 的 meta_gfx_start 与 meta_compute_start），
       * 谓词为零时拷回仍无条件执行。列表没有谓词时 begin 回假、不调后端，end 在
       * begun 为假时什么也不做，录进命令缓冲的内容与没有谓词时逐条相同。 */
      begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, true);
      hr = vp_image_copy(dev, cmdbuf, 0, resource->texture.image,
                         pOutputParameters->OutputStream[0].Subresource,
                         view.output_mip_levels, view.output_array_size,
                         (int32_t)plan.target_x, (int32_t)plan.target_y,
                         plan.target_width, plan.target_height, 1u, 0u,
                         out_staging_pitch,
                         bpp, out_staging_buffer, out_staging_offset);
      d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("vp output copy back",
                        "pfnProcessFrame: backend cmd_copy_buffer_to_image for "
                        "the output returned HRESULT 0x%08lx, the frame is "
                        "incomplete", (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
   }

   /* 10. 保留资源的零页清零：这一帧写到输出的各趟（背景、各层、输出、非线性输出
    * 的拷回）与它们的屏障之后，把写进零页的值清回 0，层级 2 的 NULL 块读 0 的承诺
    * （d3d12_caps.c 的 TiledResourcesTier 回答）在这条队列上也成立。录进的是本帧
    * 当前的命令缓冲：走 RGA3 时它是硬件段的后备缓冲，清零因此排在硬件段之后；清零
    * 自带两侧的全局屏障（d3d12_reserved_record_zero_page_clear），这一帧此后的命令
    * 与这一段之后排在队列上的工作都读到 0。没有保留资源的输出时不录任何命令。 */
   if (reserved_out_count > 0u) {
      hr = d3d12_reserved_record_zero_page_clear(dev, cmdbuf, reserved_out,
                                                reserved_out_count, vp_entry);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("vp zero page clear",
                        "pfnProcessFrame: %u reserved output stream(s): the "
                        "zero-page clear after the frame's writes is not "
                        "recorded, HRESULT 0x%08lx, the frame is incomplete",
                        (unsigned)reserved_out_count, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
   }

   if (seg_started) {
      hr = d3d12_vp_hw_seg_end(hCommandList);
      if (FAILED(hr))
         return;
   }

   vp_log_frame(layer, &output, NumInputStreams, staged_in, staged_out, bob,
                route == D3D12_VIDEO_VP_ROUTE_RGA3 ? "rga3" : "panvk");
}

void APIENTRY
d3d12_video_vp_process_frame(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *pOutputParameters,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *pInputStreamParameters,
   UINT NumInputStreams)
{
   vp_process_frame_core(hCommandList, hDrvVideoProcessor, pOutputParameters,
                         pInputStreamParameters, NULL, NumInputStreams);
}

void APIENTRY
d3d12_video_vp_process_frame_0106(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *pOutputParameters,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106 *pInputStreamParameters,
   UINT NumInputStreams)
{
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043
      streams[D3D12_VIDEO_VP_MAX_STREAMS];
   D3D12DDI_VIDEO_PROCESS_TRANSFORM_LUT_0111_0
      lut[D3D12_VIDEO_VP_MAX_STREAMS];
   uint32_t i;
   uint32_t count;

   if (pInputStreamParameters == NULL) {
      /* 空参数交给核心判断（两侧的答复与原因行相同）。 */
      vp_process_frame_core(hCommandList, hDrvVideoProcessor, pOutputParameters,
                            NULL, NULL, NumInputStreams);
      return;
   }
   /* 前缀整份复制（LUTMode 不复制），每路的 LUTMode 另取一份连续的数组；路数
    * 超出上限时只填上限那么多，核心在查路数时拒绝这一帧。 */
   count = NumInputStreams < D3D12_VIDEO_VP_MAX_STREAMS
              ? NumInputStreams
              : D3D12_VIDEO_VP_MAX_STREAMS;
   for (i = 0; i < count; ++i) {
      memset(&streams[i], 0, sizeof streams[i]);
      memcpy(&streams[i], &pInputStreamParameters[i], sizeof streams[i]);
      lut[i] = pInputStreamParameters[i].LUTMode;
   }
   vp_process_frame_core(hCommandList, hDrvVideoProcessor, pOutputParameters,
                         streams, lut, NumInputStreams);
}
