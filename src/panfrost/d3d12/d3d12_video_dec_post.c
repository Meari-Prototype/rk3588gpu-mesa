/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 解码之后的后处理：工作线程上的一帧（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/histogram/）。
 *
 * 入口 d3d12_video_dec_post_run 在工作线程的任务里、结束帧之后、放堆锁之前调一次
 * （d3d12_video_dec_exec.c 的第 7 步之后）。记录里给了直方图缓冲的分量在这里按
 * 解码的原生输出（转换之前）累计：取一张 W 专用队列的命令缓冲，给了缓冲的每个
 * 分量先一趟清零、再一趟累计，两趟之间一条"计算写 → 计算读写"的屏障，最后提交
 * 并 CPU 等到完成。分量的几何（平面号、每行样本数、行数、样本的字节数与步长、
 * 平面内起点、分箱前的右移位数）全部取自 d3d12_video_dec_post_rules.h 的
 * d3d12_video_dec_hist_geometry，本文件不另算样本的排法。
 *
 * 本文件做两件事：解码直方图与解码时转换。直方图按解码的原生输出（转换之前）
 * 累计；转换按一份临时拼出的处理器描述调视频处理的换算（d3d12_video_vp_build_params），
 * 在 W 专用队列的命令缓冲上派背景、一层、输出三类趟。转换的参数块（层参数块与
 * 输出参数块）与中间缓冲放在解码器堆自有的后处理块里（d3d12_video_dec_core.cpp），
 * CPU 经常驻映射写参数块；参考纹理为空时直方图与转换的输入都是堆内的原生面。
 *
 * 原生输出的位置由 d3d12_video_dec_native_output 定，直方图、转换、解码单元的输出
 * 目标、10 位紧凑面的转换、旧格式的原生缓冲拷贝与 JPEG 灰度图的色度填充都取它（10 位
 * 非直写时解码单元写的紧凑面不是原生输出，不经它）。各格式的次序因此相同：解码单元写出
 * 原生输出（旧格式在结束帧里先经 W 专用队列把原生缓冲拷进这一份，10 位在结束帧里
 * 先转成 P010），结束帧之后本文件再按这一份算直方图、做转换。
 *
 * 直方图不写与转换不做的几种情形各写一行原因（同一对象与同一原因第一次写全文，
 * 此后计数）：解码结局不是 OK（缓冲内容不改、不转换）、原生输出的布局、子资源或
 * 地址取不到、后处理块无法创建、换算失败。取命令缓冲、派发、屏障与提交失败时结局改
 * FAILED（设备丢失改 DEVICE_LOST）、阶段改 post，解码状态由 d3d12_video_dec_status_of
 * 按"已经提交、参考有效"报 CONTINUE。
 *
 * 每一种（转换的输入输出格式、输出尺寸、直方图分量掩码、原生面来源）第一次写一行
 * 关键行，此后只计数。
 *
 * 内部计算着色器在录制时编好（d3d12_video_dec_post_prepare，由 pfnDecodeFrame 在
 * 应用线程上调）：视频处理的三份着色器第一次编译在开发板上合计约 8～11 秒，落在
 * 工作线程上时整段持着堆锁，同一队列后面的工作与应用的栅栏等待都跟着停。工作线程
 * 上的派发只取编好的着色器；录制时编译失败的，工作线程用到时再编一次。
 *
 * 文档：VID-D12V-HIST
 */

#include "d3d12_video_dec.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_internal_shader.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_video_backend.h"
#include "d3d12_video_deferred.h"
#include "d3d12_video_res.h"
#include "d3d12_video_vp.h"

#include "rockchip/vcore/vcore_c.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 直方图着色器的线程布局：8 × 8，一个调用一个样本；清零只让 (0, 0) 组动手。 */
#define DEC_POST_HIST_THREADS 8u
#define DEC_POST_HIST_GROUP(threads) (((threads) + DEC_POST_HIST_THREADS - 1u) / \
                                      DEC_POST_HIST_THREADS)

/* ---- 只供单测：推常量的副本 ------------------------------------------------ */

/* 直方图一帧最多填 2 × 4 份推常量（四个分量各清零、累计一趟）。 */
#define DEC_POST_TEST_HIST_MAX 8u

static int post_test_capture;
static unsigned post_test_count;
static struct d3d12_video_dec_post_test_hist
   post_test_hist[DEC_POST_TEST_HIST_MAX];

void
d3d12_video_dec_post_test_capture(int on)
{
   post_test_capture = on != 0;
   post_test_count = 0u;
}

unsigned
d3d12_video_dec_post_test_hist_count(void)
{
   return post_test_count;
}

int
d3d12_video_dec_post_test_hist_at(unsigned index,
                                  struct d3d12_video_dec_post_test_hist *out)
{
   if (out == NULL || index >= post_test_count)
      return 0;
   *out = post_test_hist[index];
   return 1;
}

/* 记一份推常量。只在这个开关打开时动，驱动代码不看它。 */
static void
dec_post_capture(uint32_t component,
                 const struct d3d12_internal_dec_hist_push *push)
{
   struct d3d12_video_dec_post_test_hist *rec;

   if (!post_test_capture || post_test_count >= DEC_POST_TEST_HIST_MAX)
      return;
   rec = &post_test_hist[post_test_count++];
   rec->component = component;
   rec->mode = push->mode;
   rec->src = push->src;
   rec->dst = push->dst;
   rec->pitch = push->pitch;
   rec->width = push->width;
   rec->height = push->height;
   rec->sample_bytes = push->sample_bytes;
   rec->sample_stride = push->sample_stride;
   rec->shift = push->shift;
   rec->bins = push->bins;
}

/* ---- 关键行与原因行 -------------------------------------------------------- */

/* 每种（转换输入输出格式、输出尺寸、直方图分量掩码、原生面来源）第一次写一行。
 * 没有转换时输入与输出同为堆的格式、尺寸取解码尺寸。 */
static void
dec_post_key_line(const struct d3d12_video_decoder_heap *heap,
                  const struct d3d12_video_dec_cmd *cmd, uint32_t mask,
                  const char *native)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *out_desc = NULL;
   uint32_t out_format, out_width, out_height;
   char key[96];

   if (cmd->conv.enable) {
      out_desc = d3d12_resource_desc(cmd->conv.output);
      out_format = out_desc != NULL ? (uint32_t)out_desc->Format : 0u;
      out_width = cmd->conv.output_width;
      out_height = cmd->conv.output_height;
   } else {
      out_format = heap->format;
      out_width = heap->width;
      out_height = heap->height;
   }
   snprintf(key, sizeof key, "conv=%d in=%u out=%u %ux%u hist=0x%x native=%s",
            cmd->conv.enable != 0, heap->format, out_format, out_width,
            out_height, mask, native);
   d3d12_log_once("decode post", key,
                  "video: decode post conv=%d in=%u out=%u size=%ux%u hist=0x%x "
                  "native=%s",
                  cmd->conv.enable != 0, heap->format, out_format, out_width,
                  out_height, mask, native);
}

/* 不算直方图的一行原因。同一对象、同一原因第一次写全文，此后计数。 */
static void
dec_post_skip_line(const struct d3d12_video_decoder_heap *heap,
                   const struct d3d12_video_dec_cmd *cmd, const char *field,
                   uint64_t value, const char *why)
{
   char key[96];

   snprintf(key, sizeof key, "skip heap=%p field=%s value=%llu", (void *)heap,
            field, (unsigned long long)value);
   d3d12_log_once("decode post", key,
                  "video: decode post skip object=video decoder heap heap=%p "
                  "field=%s value=%llu frame=%u (%s)", (void *)heap, field,
                  (unsigned long long)value, cmd->frame, why);
}

/* 后处理失败的一行原因。同一对象、同一字段与同一取值第一次写全文，此后计数。 */
static void
dec_post_fail_line(const struct d3d12_video_decoder_heap *heap,
                   const struct d3d12_video_dec_cmd *cmd, const char *field,
                   uint32_t value, HRESULT hr)
{
   char key[96];

   snprintf(key, sizeof key, "fail heap=%p field=%s value=%u", (void *)heap,
            field, value);
   d3d12_log_once("decode post", key,
                  "video: decode post FAIL object=video decoder heap heap=%p "
                  "field=%s value=%u frame=%u hresult=0x%08lx (the post-processing "
                  "of this frame did not complete; the histogram buffers keep "
                  "their previous content)", (void *)heap, field, value,
                  cmd->frame, (unsigned long)hr);
}

/* 取值为资源指针的一行原因：资源为空时取值为 0，区分不了"资源为空"与"资源未建"
 * （指针非空、描述取不到），这里改印指针。其余与 dec_post_fail_line 相同。 */
static HRESULT
dec_post_conv_fail_ptr(struct d3d12_video_decoder_heap *heap,
                       const struct d3d12_video_dec_cmd *cmd, const char *field,
                       const void *ptr, HRESULT hr)
{
   char key[96];

   snprintf(key, sizeof key, "fail heap=%p field=%s value=%p", (void *)heap,
            field, ptr);
   d3d12_log_once("decode post", key,
                  "video: decode post FAIL object=video decoder heap heap=%p "
                  "field=%s value=%p frame=%u hresult=0x%08lx (the post-processing "
                  "of this frame did not complete; the histogram buffers keep "
                  "their previous content)", (void *)heap, field, ptr, cmd->frame,
                  (unsigned long)hr);
   return FAILED(hr) ? hr : E_FAIL;
}

/* ---- 地址与小工具 ---------------------------------------------------------- */

/* 解码原生输出的位置（声明处写了口径与取用方）：各取用方取同一份，不各算一遍。参考纹理为空（conv.native_internal 为 1）时是堆内
 * 原生面：单层，地址与布局取那一块。 */
int
d3d12_video_dec_native_output(struct d3d12_video_decoder_heap *heap,
                              const struct d3d12_video_dec_cmd *cmd,
                              struct d3d12_video_dec_native_out *out,
                              const char **out_why)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   struct d3d12_video_dec_block *block = NULL;
   const char *block_why = NULL;
   uint32_t mip = 0, layer = 0, plane = 0;
   uint64_t base;

   *out_why = NULL;
   memset(out, 0, sizeof *out);
   if (cmd->output == NULL) {
      /* 参考纹理为空：解码写进堆内原生面。 */
      if (cmd->conv.native_internal == 0) {
         *out_why = "output";
         return 0;
      }
      if (d3d12_video_dec_heap_native_surface(heap, &block, &out->layout,
                                              &block_why) != 0) {
         *out_why = block_why != NULL ? block_why : "native";
         return 0;
      }
      if (block->va32 == 0u || out->layout.row_pitch > 0xffffffffull ||
          (uint32_t)out->layout.row_pitch == 0u) {
         *out_why = "address";
         return 0;
      }
      out->base = block->va32;
      out->internal = 1;
      return 1;
   }

   desc = d3d12_resource_desc(cmd->output);
   if (desc == NULL) {
      *out_why = "output";
      return 0;
   }
   if (!d3d12_video_res_layout_get(cmd->output, &out->layout)) {
      *out_why = "layout";
      return 0;
   }
   if (!d3d12_video_dec_subres_split(cmd->output_subresource, desc->MipLevels,
                                     desc->DepthOrArraySize, &mip, &layer,
                                     &plane)) {
      *out_why = "subresource";
      return 0;
   }
   base = d3d12_resource_address(cmd->output);
   if (base == 0u || out->layout.row_pitch > 0xffffffffull ||
       (uint32_t)out->layout.row_pitch == 0u) {
      *out_why = "address";
      return 0;
   }
   out->base = base + (uint64_t)layer * out->layout.array_stride;
   out->layer = layer;
   return 1;
}

/* 一条"计算写 → 计算读写"的屏障：直方图清零写完，累计要读它。 */
static HRESULT
dec_post_barrier(struct d3d12_device *dev, void *cmdbuf)
{
   if (dev == NULL || dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL)
      return E_FAIL;
   return dev->backend->cmd->cmd_barrier(dev, cmdbuf, D3D12_CMD_STAGE_COMPUTE_SHADER,
                                    D3D12_CMD_ACCESS_SHADER_WRITE,
                                    D3D12_CMD_STAGE_COMPUTE_SHADER,
                                    D3D12_CMD_ACCESS_SHADER_READ |
                                       D3D12_CMD_ACCESS_SHADER_WRITE);
}

/* ---- 解码时转换 ------------------------------------------------------------ */

/* 一个面（NV12 或 P010 的视频布局）的两个平面：地址是面起点加平面偏移，行距取布局，
 * 宽高取布局的宽与对齐高度，有内容的行数取布局的高度（与 vp_planes_fill 的视频布局
 * 一支同式）。返回 0 表示行距不可用。 */
static int
dec_post_planes_fill(uint64_t base, const struct d3d12_video_res_layout *layout,
                     struct d3d12_video_vp_planes *out)
{
   memset(out, 0, sizeof *out);
   if (layout->row_pitch == 0u || layout->row_pitch > 0xffffffffull)
      return 0;
   out->plane[0].gpu_va = base + layout->plane_offset[0];
   out->plane[0].pitch = (uint32_t)layout->row_pitch;
   out->plane[0].width = layout->width;
   out->plane[0].height = layout->aligned_height;
   out->plane[0].rows = (float)layout->height;
   out->plane[0].linear = 1;

   out->plane[1].gpu_va = base + layout->plane_offset[1];
   out->plane[1].pitch = (uint32_t)layout->row_pitch;
   out->plane[1].width = layout->width / 2u;
   out->plane[1].height = layout->aligned_height / 2u;
   out->plane[1].rows = (float)(layout->height / 2u);
   out->plane[1].linear = 1;
   return 1;
}

/* 转换失败：写一行原因并回 hr（hr 不是失败码时返回 E_FAIL）。 */
static HRESULT
dec_post_conv_fail(struct d3d12_video_decoder_heap *heap,
                   const struct d3d12_video_dec_cmd *cmd, const char *field,
                   uint32_t value, HRESULT hr)
{
   dec_post_fail_line(heap, cmd, field, value, hr);
   return FAILED(hr) ? hr : E_FAIL;
}

/* 转换的派发：输入是 in（解码原生输出，与直方图读的同一份）。按一份临时拼出的
 * 处理器描述（一路输入、alpha 填充 OPAQUE、无滤镜、无朝向、逐行）调 d3d12_video_vp_build_params，再在命令缓冲上派背景、一层、输出
 * （亮度与色度）三类趟，每类之后一条"计算写 → 计算读写"的屏障。参数块与中间缓冲
 * 取解码器堆的后处理块：两块参数块由 CPU 经常驻映射写入，中间缓冲的地址与行距补进
 * 两份参数块。成功返回 S_OK；失败写一行原因并回 hr（设备丢失回
 * DXGI_ERROR_DEVICE_REMOVED），调用方把结局改 FAILED 或 DEVICE_LOST、阶段改 post。 */
static HRESULT
dec_post_conv(struct d3d12_video_decoder_heap *heap,
              const struct d3d12_video_dec_cmd *cmd,
              const struct d3d12_video_dec_native_out *in, void *cmdbuf)
{
   struct d3d12_device *dev = heap->dev;
   struct d3d12_video_processor proc;
   D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 out_args;
   D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 in_args;
   struct d3d12_video_vp_planes planes[2];
   struct d3d12_video_vp_layer_params layer;
   struct d3d12_video_vp_output_params params;
   struct d3d12_video_vp_plan plan;
   struct d3d12_video_dec_block *out_block;
   struct d3d12_video_res_layout out_layout;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   struct d3d12_internal_vp_push vp_push;
   unsigned char *cpu;
   uint64_t out_base = 0u;
   uint64_t layer_addr;
   uint64_t output_addr;
   uint64_t inter_addr;
   uint32_t mip = 0u, layer_no = 0u, plane = 0u;
   uint32_t out_format;
   uint32_t inter_pitch;
   uint32_t groups_x, groups_y;
   const char *why = NULL;
   HRESULT hr;

   /* 输出：应用的转换目的资源在本帧子资源上的两个平面。 */
   desc = d3d12_resource_desc(cmd->conv.output);
   if (desc == NULL)
      return dec_post_conv_fail_ptr(heap, cmd, "conv-output",
                                    (const void *)cmd->conv.output, E_FAIL);
   out_format = (uint32_t)desc->Format;
   /* 转换的输出只收 NV12 与 P010（都是两平面）：录制核对已经拒绝其它格式，这里再
    * 挡一次，避免按两平面派发写到别处。 */
   if (out_format != (uint32_t)DXGI_FORMAT_NV12 &&
       out_format != (uint32_t)DXGI_FORMAT_P010)
      return dec_post_conv_fail(heap, cmd, "conv-output-format", out_format,
                                E_INVALIDARG);
   if (!d3d12_video_res_layout_get(cmd->conv.output, &out_layout))
      return dec_post_conv_fail(heap, cmd, "conv-output-layout", out_format,
                                E_FAIL);
   if (!d3d12_video_dec_subres_split(cmd->conv.output_subresource,
                                     desc->MipLevels, desc->DepthOrArraySize,
                                     &mip, &layer_no, &plane))
      return dec_post_conv_fail(heap, cmd, "conv-output-subresource",
                                cmd->conv.output_subresource, E_FAIL);
   out_base = d3d12_resource_address(cmd->conv.output);
   if (out_layout.array_stride != 0u)
      out_base += (uint64_t)layer_no * out_layout.array_stride;

   if (!dec_post_planes_fill(in->base, &in->layout, &planes[0]) ||
       !dec_post_planes_fill(out_base, &out_layout, &planes[1]))
      return dec_post_conv_fail(heap, cmd, "conv-plane", out_format, E_FAIL);

   /* 临时处理器描述：一路输入（格式与颜色空间取解码一侧，尺寸范围取解码尺寸，无
    * 朝向、无滤镜、无 alpha 混合、立体 MONO）；输出（格式与颜色空间取转换的输出，
    * alpha 填充 OPAQUE）。背景色在层覆盖整个目标矩形时不参与结果，取不透明的黑。 */
   memset(&proc, 0, sizeof proc);
   proc.stream_count = 1u;
   proc.output.Format = (DXGI_FORMAT)out_format;
   proc.output.ColorSpace = (DXGI_COLOR_SPACE_TYPE)cmd->conv.output_color_space;
   proc.output.AlphaFillMode = D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_OPAQUE;
   proc.output.BackgroundColor[3] = 1.0f;
   proc.streams[0].Format = (DXGI_FORMAT)heap->format;
   proc.streams[0].ColorSpace =
      (DXGI_COLOR_SPACE_TYPE)cmd->conv.decode_color_space;
   proc.streams[0].SourceSizeRange.MinWidth = 1u;
   proc.streams[0].SourceSizeRange.MinHeight = 1u;
   proc.streams[0].SourceSizeRange.MaxWidth = heap->width;
   proc.streams[0].SourceSizeRange.MaxHeight = heap->height;
   proc.streams[0].DestinationSizeRange.MinWidth = 1u;
   proc.streams[0].DestinationSizeRange.MinHeight = 1u;
   proc.streams[0].DestinationSizeRange.MaxWidth = cmd->conv.output_width;
   proc.streams[0].DestinationSizeRange.MaxHeight = cmd->conv.output_height;
   proc.streams[0].StereoFormat = D3D12DDI_VIDEO_FRAME_STEREO_FORMAT_0020_MONO;
   proc.streams[0].EnableOrientation = FALSE;
   proc.streams[0].EnableAlphaBlending = FALSE;
   proc.streams[0].EnableAutoProcessing = FALSE;

   /* 一帧的参数：源矩形是整个解码面，目标矩形是输出目标矩形（也是输出面里要写的
    * 那一块），逐行。 */
   memset(&out_args, 0, sizeof out_args);
   out_args.OutputStream[0].hDrvTexture2D.pDrvPrivate = cmd->conv.output;
   out_args.OutputStream[0].Subresource = cmd->conv.output_subresource;
   out_args.TargetRectangle.left = 0;
   out_args.TargetRectangle.top = 0;
   out_args.TargetRectangle.right = (int32_t)cmd->conv.output_width;
   out_args.TargetRectangle.bottom = (int32_t)cmd->conv.output_height;

   memset(&in_args, 0, sizeof in_args);
   in_args.InputStream[0].Subresource = 0u;
   in_args.Transform.SourceRectangle.left = 0;
   in_args.Transform.SourceRectangle.top = 0;
   in_args.Transform.SourceRectangle.right = (int32_t)heap->width;
   in_args.Transform.SourceRectangle.bottom = (int32_t)heap->height;
   in_args.Transform.DestinationRectangle = out_args.TargetRectangle;
   in_args.Transform.Orientation =
      D3D12DDI_VIDEO_PROCESS_ORIENTATION_0020_DEFAULT;
   in_args.FieldType = D3D12DDI_VIDEO_FIELD_TYPE_0020_NONE;
   in_args.RateInfo.OutputIndex = 0u;
   in_args.AlphaBlending.Enable = FALSE;

   if (!d3d12_video_vp_build_params(&proc, &out_args, &in_args, 1u, planes,
                                    &layer, &params, &plan) ||
       plan.status != D3D12_VIDEO_VP_BUILD_OK)
      return dec_post_conv_fail(heap, cmd, "conv-plan", plan.status, E_FAIL);
   if (plan.layer[0].status != D3D12_VIDEO_VP_LAYER_DRAWN)
      return dec_post_conv_fail(heap, cmd, "conv-layer", plan.layer[0].status,
                                E_FAIL);

   /* 后处理块：层参数块在块头，输出参数块接在它之后，中间缓冲从固定偏移起。 */
   hr = d3d12_video_dec_heap_post_ensure(heap, cmd->conv.output_width,
                                        cmd->conv.output_height, &why);
   if (FAILED(hr))
      return dec_post_conv_fail(heap, cmd, "post-block", 0u, hr);
   out_block = heap->post_block;
   cpu = out_block != NULL ? (unsigned char *)out_block->cpu : NULL;
   if (cpu == NULL || out_block->va32 == 0u)
      return dec_post_conv_fail(heap, cmd, "post-map", 0u, E_FAIL);

   layer_addr = out_block->va32;
   output_addr = out_block->va32 + D3D12_VIDEO_DEC_POST_OUTPUT_OFFSET;
   inter_pitch = cmd->conv.output_width * 8u;
   inter_addr = out_block->va32 + D3D12_VIDEO_DEC_POST_INTER_OFFSET;
   layer.inter_addr = inter_addr;
   layer.inter_pitch = inter_pitch;
   params.inter_addr = inter_addr;
   params.inter_pitch = inter_pitch;
   memcpy(cpu, &layer, sizeof layer);
   memcpy(cpu + D3D12_VIDEO_DEC_POST_OUTPUT_OFFSET, &params, sizeof params);

   /* 背景一趟：整块输出目标矩形。 */
   memset(&vp_push, 0, sizeof vp_push);
   vp_push.params = output_addr;
   vp_push.pass = D3D12_VIDEO_VP_PASS_BACKGROUND;
   d3d12_video_vp_groups(plan.target_width, plan.target_height, &groups_x,
                         &groups_y);
   hr = d3d12_internal_shader_dispatch_cmdbuf(
      dev, cmdbuf, D3D12_INTERNAL_SHADER_VP_BACKGROUND, &vp_push,
      (uint32_t)sizeof vp_push, groups_x, groups_y);
   if (FAILED(hr))
      return dec_post_conv_fail(heap, cmd, "conv-dispatch", 0u, hr);
   hr = dec_post_barrier(dev, cmdbuf);
   if (FAILED(hr))
      return dec_post_conv_fail(heap, cmd, "conv-barrier", 0u, hr);

   /* 一层：只处理这一路与输出目标矩形的交（裁剪框在层参数块里）。 */
   vp_push.params = layer_addr;
   vp_push.pass = D3D12_VIDEO_VP_PASS_LAYER_RGB;
   d3d12_video_vp_groups(plan.layer[0].clip[2], plan.layer[0].clip[3],
                         &groups_x, &groups_y);
   hr = d3d12_internal_shader_dispatch_cmdbuf(
      dev, cmdbuf, D3D12_INTERNAL_SHADER_VP_LAYER, &vp_push,
      (uint32_t)sizeof vp_push, groups_x, groups_y);
   if (FAILED(hr))
      return dec_post_conv_fail(heap, cmd, "conv-dispatch", 1u, hr);
   hr = dec_post_barrier(dev, cmdbuf);
   if (FAILED(hr))
      return dec_post_conv_fail(heap, cmd, "conv-barrier", 1u, hr);

   /* 输出：NV12（转换的输出只收 NV12 与 P010，P010 输出由录制核对拒绝）分亮度与
    * 色度两趟。 */
   vp_push.params = output_addr;
   vp_push.pass = D3D12_VIDEO_VP_PASS_OUTPUT_LUMA;
   d3d12_video_vp_groups(plan.target_width, plan.target_height, &groups_x,
                         &groups_y);
   hr = d3d12_internal_shader_dispatch_cmdbuf(
      dev, cmdbuf, D3D12_INTERNAL_SHADER_VP_OUTPUT, &vp_push,
      (uint32_t)sizeof vp_push, groups_x, groups_y);
   if (FAILED(hr))
      return dec_post_conv_fail(heap, cmd, "conv-dispatch", 2u, hr);
   vp_push.pass = D3D12_VIDEO_VP_PASS_OUTPUT_CHROMA;
   d3d12_video_vp_chroma_groups(plan.target_width, plan.target_height,
                                params.origin0_x, params.origin0_y, &groups_x,
                                &groups_y);
   hr = d3d12_internal_shader_dispatch_cmdbuf(
      dev, cmdbuf, D3D12_INTERNAL_SHADER_VP_OUTPUT, &vp_push,
      (uint32_t)sizeof vp_push, groups_x, groups_y);
   if (FAILED(hr))
      return dec_post_conv_fail(heap, cmd, "conv-dispatch", 3u, hr);
   hr = dec_post_barrier(dev, cmdbuf);
   if (FAILED(hr))
      return dec_post_conv_fail(heap, cmd, "conv-barrier", 2u, hr);

   return S_OK;
}

/* ---- 入口 ------------------------------------------------------------------ */

void
d3d12_video_dec_post_prepare(struct d3d12_video_decoder_heap *heap,
                             const struct d3d12_video_dec_cmd *cmd)
{
   unsigned need[4];
   unsigned count = 0u;
   char key[96];
   uint32_t i;

   if (heap == NULL || cmd == NULL || heap->dev == NULL)
      return;
   /* 转换用背景、层、输出三份，直方图用一份。 */
   if (cmd->conv.enable) {
      need[count++] = D3D12_INTERNAL_SHADER_VP_BACKGROUND;
      need[count++] = D3D12_INTERNAL_SHADER_VP_LAYER;
      need[count++] = D3D12_INTERNAL_SHADER_VP_OUTPUT;
   }
   for (i = 0; i < D3D12_VIDEO_DEC_HIST_COMPONENTS; ++i) {
      if (cmd->hist[i].resource != NULL) {
         need[count++] = D3D12_INTERNAL_SHADER_DEC_HISTOGRAM;
         break;
      }
   }

   for (i = 0; i < count; ++i) {
      if (d3d12_internal_shader_prepare(heap->dev, need[i]))
         continue;
      snprintf(key, sizeof key, "prepare heap=%p shader=%u", (void *)heap,
               need[i]);
      d3d12_log_once("decode post", key,
                     "video: decode post prepare FAIL object=video decoder heap "
                     "heap=%p field=internal shader value=%u frame=%u (the "
                     "shader is not compiled while recording; the worker "
                     "compiles it again when the frame runs)",
                     (void *)heap, need[i], cmd->frame);
   }
}

void
d3d12_video_dec_post_run(struct d3d12_video_decoder_heap *heap,
                         const struct d3d12_video_dec_cmd *cmd,
                         struct d3d12_video_dec_result *result,
                         const char **stage)
{
   struct d3d12_device *dev;
   struct d3d12_video_dec_native_out target;
   struct d3d12_video_dec_hist_geometry geo[D3D12_VIDEO_DEC_HIST_COMPONENTS];
   uint64_t dst[D3D12_VIDEO_DEC_HIST_COMPONENTS];
   struct d3d12_internal_dec_hist_push push;
   uint32_t groups_x, groups_y;
   uint32_t mask = 0u;
   uint32_t i;
   const char *native;
   const char *why = NULL;
   void *cmdbuf = NULL;
   HRESULT hr = S_OK;

   /* 参数不成是调用方的编程错误：不改结果、不写日志。 */
   if (heap == NULL || cmd == NULL || result == NULL || stage == NULL)
      return;

   for (i = 0; i < D3D12_VIDEO_DEC_HIST_COMPONENTS; ++i) {
      if (cmd->hist[i].resource != NULL)
         mask |= 1u << i;
   }
   /* 记录里既没有直方图也没有转换：本帧没有后处理。 */
   if (mask == 0u && !cmd->conv.enable)
      return;

   if (result->outcome != (uint32_t)VCORE_C_DEC_OK) {
      dec_post_skip_line(heap, cmd, "outcome", result->outcome,
                         "the frame did not decode; the histogram buffers keep "
                         "their content");
      return;
   }

   /* 原生面来源：开转换时是参考纹理或堆内原生面，不开时是应用的目的资源。 */
   if (!cmd->conv.enable)
      native = "output";
   else
      native = cmd->output != NULL ? "ref" : "internal";
   dec_post_key_line(heap, cmd, mask, native);

   /* 解码原生输出（直方图与转换的输入共用这一份）：参考纹理为空时是堆内原生面。 */
   if (!d3d12_video_dec_native_output(heap, cmd, &target, &why)) {
      dec_post_fail_line(heap, cmd, why != NULL ? why : "target",
                         cmd->output_subresource, S_OK);
      result->outcome = (uint32_t)VCORE_C_DEC_FAILED;
      *stage = "post";
      return;
   }

   /* 每个给了缓冲的分量的几何与目的地址：几何取规则头，目的地址是缓冲起点加
    * 录制时核过的偏移。 */
   for (i = 0; i < D3D12_VIDEO_DEC_HIST_COMPONENTS; ++i) {
      if ((mask & (1u << i)) == 0u)
         continue;
      if (!d3d12_video_dec_hist_geometry(heap->format, i, heap->width,
                                         heap->height, &geo[i])) {
         dec_post_fail_line(heap, cmd, "geometry", i, S_OK);
         result->outcome = (uint32_t)VCORE_C_DEC_FAILED;
         *stage = "post";
         return;
      }
      dst[i] = d3d12_resource_address(cmd->hist[i].resource) +
               cmd->hist[i].offset;
      if (d3d12_resource_address(cmd->hist[i].resource) == 0u) {
         dec_post_fail_line(heap, cmd, "hist-address", i, S_OK);
         result->outcome = (uint32_t)VCORE_C_DEC_FAILED;
         *stage = "post";
         return;
      }
   }

   dev = heap->dev;
   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_barrier == NULL || heap->worker == NULL) {
      dec_post_fail_line(heap, cmd, "worker", 0u, E_FAIL);
      result->outcome = (uint32_t)VCORE_C_DEC_FAILED;
      *stage = "post";
      return;
   }

   hr = d3d12_video_worker_cmdbuf_begin(heap->worker, &cmdbuf);
   if (FAILED(hr)) {
      dec_post_fail_line(heap, cmd, "cmdbuf", (uint32_t)hr, hr);
      result->outcome = hr == DXGI_ERROR_DEVICE_REMOVED
                           ? (uint32_t)VCORE_C_DEC_DEVICE_LOST
                           : (uint32_t)VCORE_C_DEC_FAILED;
      *stage = "post";
      return;
   }

   /* 转换：与直方图在同一张命令缓冲里。直方图读的是原生输出（转换的输入），与
    * 转换的输出不相干，两者之间不需要屏障。 */
   if (cmd->conv.enable) {
      hr = dec_post_conv(heap, cmd, &target, cmdbuf);
      if (FAILED(hr)) {
         d3d12_video_worker_cmdbuf_cancel(heap->worker, cmdbuf);
         result->outcome = hr == DXGI_ERROR_DEVICE_REMOVED
                              ? (uint32_t)VCORE_C_DEC_DEVICE_LOST
                              : (uint32_t)VCORE_C_DEC_FAILED;
         *stage = "post";
         return;
      }
   }

   /* 清零：给了缓冲的每个分量一趟，组 (1, 1)（着色器只让 (0, 0) 组写 256 个字）。
    * 几个分量的清零写的是各自的缓冲，可以连续派完再一次屏障。 */
   for (i = 0; i < D3D12_VIDEO_DEC_HIST_COMPONENTS; ++i) {
      if ((mask & (1u << i)) == 0u)
         continue;
      memset(&push, 0, sizeof push);
      push.src = target.base + target.layout.plane_offset[geo[i].plane] +
                 geo[i].plane_offset;
      push.dst = dst[i];
      push.pitch = (uint32_t)target.layout.row_pitch;
      push.width = geo[i].samples_per_row;
      push.height = geo[i].rows;
      push.mode = 0u;
      push.sample_bytes = geo[i].sample_bytes;
      push.sample_stride = geo[i].sample_stride;
      push.shift = geo[i].shift;
      push.bins = D3D12_VIDEO_DEC_HIST_BINS;
      dec_post_capture(i, &push);
      hr = d3d12_internal_shader_dispatch_cmdbuf(
         dev, cmdbuf, D3D12_INTERNAL_SHADER_DEC_HISTOGRAM, &push,
         (uint32_t)sizeof push, 1u, 1u);
      if (FAILED(hr)) {
         dec_post_fail_line(heap, cmd, "dispatch-clear", i, hr);
         goto fail;
      }
   }

   hr = dec_post_barrier(dev, cmdbuf);
   if (FAILED(hr)) {
      dec_post_fail_line(heap, cmd, "barrier", 0u, hr);
      goto fail;
   }

   /* 累计：一个调用一个样本，组数按可见区的列数与行数各按 8 取整。 */
   for (i = 0; i < D3D12_VIDEO_DEC_HIST_COMPONENTS; ++i) {
      if ((mask & (1u << i)) == 0u)
         continue;
      memset(&push, 0, sizeof push);
      push.src = target.base + target.layout.plane_offset[geo[i].plane] +
                 geo[i].plane_offset;
      push.dst = dst[i];
      push.pitch = (uint32_t)target.layout.row_pitch;
      push.width = geo[i].samples_per_row;
      push.height = geo[i].rows;
      push.mode = 1u;
      push.sample_bytes = geo[i].sample_bytes;
      push.sample_stride = geo[i].sample_stride;
      push.shift = geo[i].shift;
      push.bins = D3D12_VIDEO_DEC_HIST_BINS;
      groups_x = DEC_POST_HIST_GROUP(geo[i].samples_per_row);
      groups_y = DEC_POST_HIST_GROUP(geo[i].rows);
      dec_post_capture(i, &push);
      hr = d3d12_internal_shader_dispatch_cmdbuf(
         dev, cmdbuf, D3D12_INTERNAL_SHADER_DEC_HISTOGRAM, &push,
         (uint32_t)sizeof push, groups_x, groups_y);
      if (FAILED(hr)) {
         dec_post_fail_line(heap, cmd, "dispatch-hist", i, hr);
         goto fail;
      }
   }

   hr = d3d12_video_worker_cmdbuf_submit_wait(heap->worker, cmdbuf);
   cmdbuf = NULL;
   if (FAILED(hr)) {
      dec_post_fail_line(heap, cmd, "submit", (uint32_t)hr, hr);
      goto fail;
   }
   return;

fail:
   if (cmdbuf != NULL)
      d3d12_video_worker_cmdbuf_cancel(heap->worker, cmdbuf);
   result->outcome = hr == DXGI_ERROR_DEVICE_REMOVED
                        ? (uint32_t)VCORE_C_DEC_DEVICE_LOST
                        : (uint32_t)VCORE_C_DEC_FAILED;
   *stage = "post";
}
