/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 图形管线状态的校验（模块文档
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）：d3d12_pipeline_gfx_check
 * 与它按原次序调用的四个校验段（参数结构、各段着色器对象、视图实例化、三种状态与
 * 格式），以及这几段用到的外壳与域成对的拒绝说明、渲染目标与深度格式的去向、采样数
 * 判定与流输出的代码哈希。校验与建立两个入口共用（d3d12_pipeline.c 与
 * d3d12_pipeline_gfx.c）。
 *
 * 从 d3d12_pipeline_gfx.c 按原次序搬出；对象内容、所有权与返回码见
 * d3d12_pipeline_gfx.h，与 d3d12_pipeline_gfx.c 共用的 gfx_caps_read 在
 * d3d12_pipeline_gfx_priv.h。
 *
 * 文档：D12-PSO-GPSO
 */

#include "d3d12_pipeline_gfx.h"
#include "d3d12_pipeline_gfx_priv.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_device.h"
#include "d3d12_dxil_program.h"
#include "d3d12_format.h"
#include "d3d12_format_support.h"
#include "d3d12_log.h"
#include "d3d12_so_rules.h"

/* d3d12_tess_check_stages 与 d3d12_tess_check_patch_consumer 的拒绝说明：按结果
 * 码写出字段与取值。 */
static void
gfx_tess_stages_reason(char *reason, size_t reason_size,
                       const struct d3d12_tess_check_result *result,
                       unsigned topology_type, const char *handles)
{
   switch (result->code) {
   case D3D12_TESS_CHECK_UNPAIRED_STAGE:
      snprintf(reason, reason_size,
               "exactly one of the hull and domain shaders is set (%s), the "
               "presence of both a Hull Shader and a Domain Shader enables "
               "tessellation and a single stage is undefined",
               handles);
      break;
   case D3D12_TESS_CHECK_TOPOLOGY_NOT_PATCH:
      snprintf(reason, reason_size,
               "hull and domain shaders are set but PrimitiveTopologyType=%u "
               "is not patch (4), a tessellating pipeline state needs the "
               "patch topology type",
               topology_type);
      break;
   case D3D12_TESS_CHECK_PATCH_WITHOUT_TESS:
      snprintf(reason, reason_size,
               "PrimitiveTopologyType=%u (patch) without the hull and domain "
               "stages needs a geometry shader or stream output; an "
               "untessellated patch that reaches the rasterizer is undefined "
               "(D3D11.3 functional specification 11.8.1.3)",
               topology_type);
      break;
   default:
      snprintf(reason, reason_size, "tessellation stage check failed (%d)",
               (int)result->code);
      break;
   }
}

/* 一个格式的能力：后端表的 format_features 交回的三组特性位。dev 为空、后端表或
 * 这一项缺席时返回假，调用方只判有没有 Vulkan 格式。 */
static bool
gfx_format_features(struct d3d12_device *dev, enum pipe_format pipe,
                    struct d3d12_format_features *out)
{
   memset(out, 0, sizeof(*out));
   if (dev == NULL || dev->backend == NULL ||
       dev->backend->format_features == NULL)
      return false;
   return dev->backend->format_features(dev, (uint32_t)pipe, out) == S_OK;
}

/* 一个渲染目标格式的去向，按 vkd3d-proton 的渲染目标循环（libs/vkd3d/state.c）：
 * UNKNOWN、在表内而不能作颜色附件（d3d12_format_rtv_pipe 返回 NONE，或格式能力
 * 没有颜色附件位）的格式当作空附件，只有格式不在表内才是参数错误。原因：运行时
 * 对这些格式不校验，开发板实测建管线状态被拒时设备被移除。 */
enum gfx_rt_class {
   GFX_RT_LIVE,
   GFX_RT_NULL,
   GFX_RT_INVALID,
};

/* index 是渲染目标序号，只进说明。why 收空附件或拒绝的说明。换算只经
 * d3d12_format_rtv_pipe：着色器编译与绘制两处用同一个函数（后端的
 * d3d12_panvk_rtv_vk_format）。 */
static enum gfx_rt_class
gfx_color_format(struct d3d12_device *dev, unsigned index, DXGI_FORMAT format,
                 char *why, size_t why_size)
{
   struct d3d12_format_features features;
   enum pipe_format pipe;
   bool listed;

   if (format == DXGI_FORMAT_UNKNOWN)
      return GFX_RT_NULL;
   pipe = d3d12_format_rtv_pipe(format, &listed);
   if (!listed) {
      snprintf(why, why_size,
               "render target %u format %u is not a DXGI format this driver "
               "knows",
               index, (unsigned)format);
      return GFX_RT_INVALID;
   }
   if (pipe == PIPE_FORMAT_NONE) {
      snprintf(why, why_size,
               "render target %u format %u has no color format, it is treated "
               "as a null attachment",
               index, (unsigned)format);
      return GFX_RT_NULL;
   }
   if (gfx_format_features(dev, pipe, &features) &&
       (features.optimal_tiling & D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT) == 0) {
      snprintf(why, why_size,
               "render target %u format %u is not supported as a render target "
               "(pipe format %u, optimal tiling features 0x%llx), it is treated "
               "as a null attachment",
               index, (unsigned)format, (unsigned)pipe,
               (unsigned long long)features.optimal_tiling);
      return GFX_RT_NULL;
   }
   return GFX_RT_LIVE;
}

/* 深度格式的去向，按 vkd3d-proton 的深度格式一段：换算只经 d3d12_format_dsv
 * （绘制一侧与深度偏移的单位用同一个结果，dsv 交出它）。在表内而不能作深度模板
 * 目标、或格式能力没有深度模板附件位的格式按没有深度模板附件处理（dsv 交出
 * UNKNOWN 的回答）；格式不在表内返回 GFX_RT_INVALID，调用方只在深度格式用得上时
 * 把它当参数错误。 */
static enum gfx_rt_class
gfx_depth_format(struct d3d12_device *dev, DXGI_FORMAT format,
                 struct d3d12_format_dsv_info *dsv, char *why,
                 size_t why_size)
{
   struct d3d12_format_features features;

   if (!d3d12_format_dsv(format, dsv)) {
      snprintf(why, why_size,
               "depth format %u is not a DXGI format this driver knows",
               (unsigned)format);
      return GFX_RT_INVALID;
   }
   if (format == DXGI_FORMAT_UNKNOWN)
      return GFX_RT_NULL;
   if (dsv->pipe == PIPE_FORMAT_NONE) {
      snprintf(why, why_size,
               "depth format %u is not bindable as a depth stencil target, it "
               "is treated as no depth stencil attachment",
               (unsigned)format);
      d3d12_format_dsv(DXGI_FORMAT_UNKNOWN, dsv);
      return GFX_RT_NULL;
   }
   if (gfx_format_features(dev, dsv->pipe, &features) &&
       (features.optimal_tiling & D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT) ==
          0) {
      snprintf(why, why_size,
               "depth format %u is not supported as a depth stencil target "
               "(pipe format %u, optimal tiling features 0x%llx), it is treated "
               "as no depth stencil attachment",
               (unsigned)format, (unsigned)dsv->pipe,
               (unsigned long long)features.optimal_tiling);
      d3d12_format_dsv(DXGI_FORMAT_UNKNOWN, dsv);
      return GFX_RT_NULL;
   }
   return GFX_RT_LIVE;
}

/* 采样数能不能用：1 恒可；2、4、8、16 要附件格式或设备的无附件上限支持。有非空附件
 * 时看每个附件格式在这一采样数下有没有质量档（d3d12_format_check_multisample_quality_levels，
 * 与运行时查到的回答同一个函数，例如 v10 没有 2 采样）。没有颜色渲染目标也没有深度
 * 模板附件时按无附件渲染的采样数上限判（d3d12_fsc_rules.h 的
 * d3d12_fsc_no_attachment_sample_counts）：Vulkan 的光栅化采样数必须等于管线定下的
 * 采样数，没有附件时由这个上限定，不走格式能力——按某个颜色格式判会拒绝设备支持的
 * 档（例如 16）。上限取 0（架构没有实测值）时退回格式能力的回答，与本项接入之前
 * 相同。不满足时写出格式与采样数，或写出设备上限与架构。 */
static bool
gfx_sample_count_supported(struct d3d12_device *dev,
                           const struct d3d12_pipeline_gfx_checked *out,
                           unsigned live_render_targets, unsigned count,
                           char *why, size_t why_size)
{
   D3D12DDI_HDEVICE hdev;
   DXGI_FORMAT formats[D3D12_PIPELINE_GFX_RENDER_TARGETS + 1];
   unsigned n = 0;
   unsigned i;

   if (count == 1)
      return true;
   if (count != 2 && count != 4 && count != 8 && count != 16) {
      snprintf(why, why_size,
               "SampleDesc.Count=%u is not 1, 2, 4, 8 or 16", count);
      return false;
   }
   if (live_render_targets == 0 && out->dsv_format == DXGI_FORMAT_UNKNOWN) {
      struct d3d12_caps_adapter_hw hw;
      unsigned arch = 0;
      unsigned mask;

      if (dev->backend != NULL && dev->backend->adapter_hw != NULL &&
          dev->backend->adapter_hw(dev, &hw) && hw.valid)
         arch = d3d12_arch_from_gpu_id(hw.gpu_id);
      mask = d3d12_fsc_no_attachment_sample_counts(arch);
      if (mask != 0) {
         if ((mask & count) != 0)
            return true;
         snprintf(why, why_size,
                  "SampleDesc.Count=%u is not in the sample counts a pipeline "
                  "state without render targets and a depth stencil view "
                  "supports (framebufferNoAttachmentsSampleCounts=0x%x, "
                  "architecture %u)",
                  count, mask, arch);
         return false;
      }
   }
   for (i = 0; i < out->render_target_count; i++) {
      if (out->render_target_formats[i] != DXGI_FORMAT_UNKNOWN)
         formats[n++] = out->render_target_formats[i];
   }
   if (out->dsv_format != DXGI_FORMAT_UNKNOWN)
      formats[n++] = out->dsv_format;
   if (n == 0)
      formats[n++] = DXGI_FORMAT_R8G8B8A8_UNORM;

   memset(&hdev, 0, sizeof(hdev));
   hdev.pDrvPrivate = dev;
   for (i = 0; i < n; i++) {
      UINT levels = 0;

      d3d12_format_check_multisample_quality_levels(
         hdev, formats[i], count, D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE,
         &levels);
      if (levels == 0) {
         snprintf(why, why_size,
                  "SampleDesc.Count=%u is not supported for format %u (no "
                  "multisample quality level)",
                  count, (unsigned)formats[i]);
         return false;
      }
   }
   return true;
}

/* 两个句柄里的程序是不是同一份代码：运行时给的哈希有 128 位，路由结构只带 64 位，
 * 取前 8 字节比较（同一份代码的哈希相同，不同代码在前 8 字节上相同的概率可以忽略）。 */
static uint64_t
gfx_so_code_hash(const D3D12DDI_SHADERCACHE_HASH *hash)
{
   uint64_t value;

   memcpy(&value, hash->Hash, sizeof(value));
   return value;
}

/* d3d12_pipeline_gfx_check 的四个校验段，按原次序逐段调用。入口负责清零 out 与置
 * 初始去重键；每段把 reason、*key 填成与拆分之前逐字相同的文本，任一段失败即返回，
 * 后面的段不再执行（校验顺序与返回码严格不变）。 */
static HRESULT
gfx_check_args(const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
               struct d3d12_pipeline_gfx_checked *out, char *reason,
               size_t reason_size, const char **key)
{
   char handles[192];
   unsigned i;
   HRESULT hr;

   if (args == NULL) {
      snprintf(reason, reason_size, "pArgs is NULL");
      return E_INVALIDARG;
   }

   /* 库引用、NodeMask 与 Flags 三项与计算路径共用一份判断。 */
   hr = d3d12_pipeline_check_common(args, reason, reason_size, key);
   if (hr != S_OK)
      return hr;

   /* 管线组成的判定（MeshShader.md 的管线状态一节、背景知识第 3 条）：
    *   - 有网格段时不得另有顶点、外壳、域或几何段，也不得有流输出声明（声明只能
    *     挂在顶点、几何、域三个句柄上，这三个句柄因此都得为空）；否则回
    *     E_INVALIDARG，原因写出各句柄。
    *   - 只有放大段、没有网格段：返回 E_INVALIDARG（放大段只与网格段一起编译）。
    *   - 其余组合照顶点管线的判定。
    * 网格管线不读输入布局、IBStripCutValue 与 PrimitiveTopologyType 的点线三角
    * 之分：MeshShader.md 的管线状态一节只明文规定索引缓冲与输入布局不得在管线
    * 状态里给出，后两项没有规定，按"网格管线不读"处理 [推断]。 */
   out->has_mesh = args->hMeshShader.pDrvPrivate != NULL;
   out->has_amplification = args->hAmplificationShader.pDrvPrivate != NULL;
   *key = "graphics stages";
   if (out->has_amplification && !out->has_mesh) {
      d3d12_pipeline_shader_handles(args, false, handles, sizeof(handles));
      snprintf(reason, reason_size,
               "%s set, an amplification (task) stage is only compiled together "
               "with a mesh stage, no mesh shader is given",
               handles);
      return E_INVALIDARG;
   }
   if (out->has_mesh) {
      const struct {
         const char *name;
         const void *handle;
      } so_handles[] = {
         { "hVertexShader", args->hVertexShader.pDrvPrivate },
         { "hGeometryShader", args->hGeometryShader.pDrvPrivate },
         { "hDomainShader", args->hDomainShader.pDrvPrivate },
      };

      for (i = 0; i < sizeof(so_handles) / sizeof(so_handles[0]); i++) {
         struct d3d12_shader_stream_output stream_output;

         if (so_handles[i].handle != NULL &&
             d3d12_shader_get_stream_output(
                (const struct d3d12_shader *)so_handles[i].handle,
                &stream_output) &&
             stream_output.entry_count != 0) {
            d3d12_pipeline_shader_handles(args, true, handles, sizeof(handles));
            snprintf(reason, reason_size,
                     "%s: %s=%p carries %u stream output declaration(s), a mesh "
                     "pipeline has no stream output stage",
                     handles, so_handles[i].name, so_handles[i].handle,
                     stream_output.entry_count);
            return E_INVALIDARG;
         }
      }
      if (args->hVertexShader.pDrvPrivate != NULL ||
          args->hHullShader.pDrvPrivate != NULL ||
          args->hDomainShader.pDrvPrivate != NULL ||
          args->hGeometryShader.pDrvPrivate != NULL) {
         d3d12_pipeline_shader_handles(args, true, handles, sizeof(handles));
         snprintf(reason, reason_size,
                  "%s set with hMeshShader=%p, a mesh pipeline takes a mesh "
                  "stage, an optional amplification stage and an optional pixel "
                  "stage, and no vertex, hull, domain or geometry stage",
                  handles, args->hMeshShader.pDrvPrivate);
         return E_INVALIDARG;
      }

      *key = "mesh shader object";
      if (!d3d12_shader_get_info(args->hMeshShader.pDrvPrivate, &out->mesh)) {
         snprintf(reason, reason_size,
                  "hMeshShader=%p is not a created shader object (creation was "
                  "rejected, the handle is not a shader, or the object was "
                  "already destroyed)",
                  args->hMeshShader.pDrvPrivate);
         return E_INVALIDARG;
      }
      if (out->mesh.kind != D3D12_DXIL_SHADER_MESH) {
         snprintf(reason, reason_size,
                  "hMeshShader=%p holds a shader of kind %u (program "
                  "version=0x%08x), a mesh pipeline state needs kind 13",
                  args->hMeshShader.pDrvPrivate, out->mesh.kind,
                  out->mesh.program_version);
         return E_INVALIDARG;
      }
      if (out->has_amplification) {
         *key = "amplification shader object";
         if (!d3d12_shader_get_info(args->hAmplificationShader.pDrvPrivate,
                                    &out->amplification)) {
            snprintf(reason, reason_size,
                     "hAmplificationShader=%p is not a created shader object "
                     "(creation was rejected, the handle is not a shader, or "
                     "the object was already destroyed)",
                     args->hAmplificationShader.pDrvPrivate);
            return E_INVALIDARG;
         }
         if (out->amplification.kind != D3D12_DXIL_SHADER_AMPLIFICATION) {
            snprintf(reason, reason_size,
                     "hAmplificationShader=%p holds a shader of kind %u "
                     "(program version=0x%08x), a mesh pipeline state needs "
                     "kind 14 there",
                     args->hAmplificationShader.pDrvPrivate,
                     out->amplification.kind,
                     out->amplification.program_version);
            return E_INVALIDARG;
         }
      }
   } else {
      /* 细分阶段的成对与拓扑类型（d3d12_tess_check_stages）。网格管线没有外壳、
       * 域与拓扑类型可读，整段跳过。 */
      *key = "tess stages";
      {
         struct d3d12_tess_check_result tess = d3d12_tess_check_stages(
            args->hHullShader.pDrvPrivate != NULL,
            args->hDomainShader.pDrvPrivate != NULL,
            (unsigned)args->PrimitiveTopologyType);

         if (tess.code != D3D12_TESS_CHECK_OK) {
            if (tess.code == D3D12_TESS_CHECK_UNPAIRED_STAGE)
               d3d12_pipeline_shader_handles(args, false, handles,
                                             sizeof(handles));
            gfx_tess_stages_reason(reason, reason_size, &tess,
                                   (unsigned)args->PrimitiveTopologyType,
                                   handles);
            return tess.hr;
         }
      }
   }
   *key = "root signature";
   if (args->hRootSignature.pDrvPrivate == NULL) {
      snprintf(reason, reason_size,
               "hRootSignature is NULL, a graphics pipeline state needs the "
               "root signature the shaders were created with");
      return E_INVALIDARG;
   }

   /* 拓扑类型与索引缓冲的裁剪值：网格管线不读这两项（拓扑由网格段的输出决定，
    * 网格绘制也不绑索引缓冲），不判取值。顶点管线照原样判。 */
   if (!out->has_mesh) {
      /* 补片与细分段的搭配已由 d3d12_tess_check_stages 判过（上一段），这里只拒
       * 表外取值。0（未指定）按三角形列表处理，运行时的内部图形管线交的是 1
       * （点）。 */
      *key = "topology type";
      switch ((unsigned)args->PrimitiveTopologyType) {
      case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED:
      case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT:
      case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE:
      case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE:
      case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH:
         break;
      default:
         snprintf(reason, reason_size,
                  "PrimitiveTopologyType=%u is outside the five values of "
                  "D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE",
                  (unsigned)args->PrimitiveTopologyType);
         return E_INVALIDARG;
      }

      *key = "strip cut";
      if ((unsigned)args->IBStripCutValue >
          (unsigned)D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF) {
         snprintf(reason, reason_size,
                  "IBStripCutValue=%u is outside the three values (0 disabled, "
                  "1 0xffff, 2 0xffffffff)",
                  (unsigned)args->IBStripCutValue);
         return E_INVALIDARG;
      }
   }

   *key = "render targets";
   if (args->NumRenderTargets > D3D12_PIPELINE_GFX_RENDER_TARGETS) {
      snprintf(reason, reason_size,
               "NumRenderTargets=%u exceeds the %u render targets of D3D12",
               (unsigned)args->NumRenderTargets,
               D3D12_PIPELINE_GFX_RENDER_TARGETS);
      return E_INVALIDARG;
   }
   return S_OK;
}

/* 四类着色器对象的建成校验、流输出路由与未细分补丁的消费者校验。 */
static HRESULT
gfx_check_shader_objects(
   const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
   struct d3d12_pipeline_gfx_checked *out, char *reason, size_t reason_size,
   const char **key)
{
   /* 顶点管线的顶点段必须建成；网格管线没有顶点段（网格与放大两段已在上面取
    * 出），这一句跳过。句柄不对或种类不符时拒绝，原因写出句柄、种类与期望的
    * 种类。 */
   if (!out->has_mesh) {
      *key = "vertex shader object";
      if (!d3d12_shader_get_info(args->hVertexShader.pDrvPrivate, &out->vertex)) {
         snprintf(reason, reason_size,
                  "hVertexShader=%p is not a created shader object (creation was "
                  "rejected, the handle is not a shader, or the object was "
                  "already destroyed)",
                  args->hVertexShader.pDrvPrivate);
         return E_INVALIDARG;
      }
      if (out->vertex.kind != D3D12_DXIL_SHADER_VERTEX) {
         snprintf(reason, reason_size,
                  "hVertexShader=%p holds a shader of kind %u (program "
                  "version=0x%08x), a graphics pipeline state needs kind 1",
                  args->hVertexShader.pDrvPrivate, out->vertex.kind,
                  out->vertex.program_version);
         return E_INVALIDARG;
      }
   }

   /* 着色器对象收 DXIL 与 DXBC 两种字节码，两段各按自己的字节码种类翻译
    * （gfx_translate 分路）：DXBC 的签名条目与令牌流都在对象里。 */
   out->has_pixel = args->hPixelShader.pDrvPrivate != NULL;
   if (out->has_pixel) {
      *key = "pixel shader object";
      if (!d3d12_shader_get_info(args->hPixelShader.pDrvPrivate, &out->pixel)) {
         snprintf(reason, reason_size,
                  "hPixelShader=%p is not a created shader object (creation was "
                  "rejected, the handle is not a shader, or the object was "
                  "already destroyed)",
                  args->hPixelShader.pDrvPrivate);
         return E_INVALIDARG;
      }
      if (out->pixel.kind != D3D12_DXIL_SHADER_PIXEL) {
         snprintf(reason, reason_size,
                  "hPixelShader=%p holds a shader of kind %u (program "
                  "version=0x%08x), a graphics pipeline state needs kind 0",
                  args->hPixelShader.pDrvPrivate, out->pixel.kind,
                  out->pixel.program_version);
         return E_INVALIDARG;
      }
   }

   /* 有几何句柄时须是建成的对象。种类 2 是几何段。带流输出的无程序对象和带
    * 流输出的顶点或域程序也可放在几何句柄，源阶段由 d3d12_so_route 选定。 */
   out->has_geometry =
      !out->has_mesh && args->hGeometryShader.pDrvPrivate != NULL;
   if (out->has_geometry) {
      *key = "geometry shader object";
      if (!d3d12_shader_get_info(args->hGeometryShader.pDrvPrivate,
                                 &out->geometry)) {
         snprintf(reason, reason_size,
                  "hGeometryShader=%p is not a created shader object (creation "
                  "was rejected, the handle is not a shader, or the object was "
                  "already destroyed)",
                  args->hGeometryShader.pDrvPrivate);
         return E_INVALIDARG;
      }
      if (out->geometry.kind != D3D12_DXIL_SHADER_GEOMETRY) {
         struct d3d12_shader_stream_output stream_output;

         if ((out->geometry.kind != D3D12_DXIL_SHADER_VERTEX &&
              out->geometry.kind != D3D12_DXIL_SHADER_DOMAIN &&
              out->geometry.kind != D3D12_SHADER_KIND_NO_PROGRAM) ||
             !d3d12_shader_get_stream_output(
                (const struct d3d12_shader *)args->hGeometryShader.pDrvPrivate,
                &stream_output)) {
            snprintf(reason, reason_size,
                     "hGeometryShader=%p holds a shader of kind %u (program "
                     "version=0x%08x), a graphics pipeline state needs kind 2 "
                     "there, or a stream output object with vertex, domain or "
                     "no program when there is no geometry stage",
                     args->hGeometryShader.pDrvPrivate, out->geometry.kind,
                     out->geometry.program_version);
            return E_INVALIDARG;
         }
         out->has_geometry = false;
      }
   }

   /* 外壳与域成对（d3d12_tess_check_stages 已保证），各须是建成的外壳（种类 3）
    * 与域（种类 4）着色器对象，照几何段的写法。 */
   out->has_tessellation = args->hHullShader.pDrvPrivate != NULL;
   if (out->has_tessellation) {
      *key = "hull shader object";
      if (!d3d12_shader_get_info(args->hHullShader.pDrvPrivate, &out->hull)) {
         snprintf(reason, reason_size,
                  "hHullShader=%p is not a created shader object (creation was "
                  "rejected, the handle is not a shader, or the object was "
                  "already destroyed)",
                  args->hHullShader.pDrvPrivate);
         return E_INVALIDARG;
      }
      if (out->hull.kind != D3D12_DXIL_SHADER_HULL) {
         snprintf(reason, reason_size,
                  "hHullShader=%p holds a shader of kind %u (program "
                  "version=0x%08x), a graphics pipeline state needs kind 3",
                  args->hHullShader.pDrvPrivate, out->hull.kind,
                  out->hull.program_version);
         return E_INVALIDARG;
      }
      *key = "domain shader object";
      if (!d3d12_shader_get_info(args->hDomainShader.pDrvPrivate,
                                 &out->domain)) {
         snprintf(reason, reason_size,
                  "hDomainShader=%p is not a created shader object (creation "
                  "was rejected, the handle is not a shader, or the object was "
                  "already destroyed)",
                  args->hDomainShader.pDrvPrivate);
         return E_INVALIDARG;
      }
      if (out->domain.kind != D3D12_DXIL_SHADER_DOMAIN) {
         snprintf(reason, reason_size,
                  "hDomainShader=%p holds a shader of kind %u (program "
                  "version=0x%08x), a graphics pipeline state needs kind 4",
                  args->hDomainShader.pDrvPrivate, out->domain.kind,
                  out->domain.program_version);
         return E_INVALIDARG;
      }
   }

   /* d3d12_so_route 在顶点、几何、域三个句柄中确定声明的位置与源阶段。
    * 流输出只能加在最后一个光栅化前的阶段。 */
   *key = "stream output route";
   {
      struct d3d12_so_route_input route_input[3];
      struct d3d12_so_route_result route;
      struct d3d12_shader_stream_output stream_output;
      HRESULT hr;

      memset(route_input, 0, sizeof(route_input));
      route_input[0].present = args->hVertexShader.pDrvPrivate != NULL;
      route_input[1].present = args->hGeometryShader.pDrvPrivate != NULL;
      route_input[2].present = args->hDomainShader.pDrvPrivate != NULL;
      route_input[0].stage = (enum d3d12_so_stage)out->vertex.kind;
      route_input[1].stage = (enum d3d12_so_stage)out->geometry.kind;
      route_input[2].stage = (enum d3d12_so_stage)out->domain.kind;
      route_input[0].code_hash = gfx_so_code_hash(&out->vertex.hash);
      route_input[1].code_hash = gfx_so_code_hash(&out->geometry.hash);
      route_input[2].code_hash = gfx_so_code_hash(&out->domain.hash);
      route_input[0].stream_output =
         route_input[0].present &&
         d3d12_shader_get_stream_output(
            (const struct d3d12_shader *)args->hVertexShader.pDrvPrivate,
            &stream_output);
      route_input[1].stream_output =
         route_input[1].present &&
         d3d12_shader_get_stream_output(
            (const struct d3d12_shader *)args->hGeometryShader.pDrvPrivate,
            &stream_output);
      route_input[2].stream_output =
         route_input[2].present &&
         d3d12_shader_get_stream_output(
            (const struct d3d12_shader *)args->hDomainShader.pDrvPrivate,
            &stream_output);

      hr = d3d12_so_route(route_input, &route);
      if (hr != S_OK) {
         snprintf(reason, reason_size,
                  "stream output in the vertex, geometry and domain handles "
                  "(%p, %p, %p) of kinds %u, %u and %u: %s",
                  args->hVertexShader.pDrvPrivate,
                  args->hGeometryShader.pDrvPrivate,
                  args->hDomainShader.pDrvPrivate, out->vertex.kind,
                  out->geometry.kind, out->domain.kind,
                  route.why != NULL ? route.why
                                    : "the placement is not supported");
         return hr;
      }
      out->stream_output_stage = route.stage;
      out->stream_output_carrier = route.carrier;
      out->stream_output_hash_mismatch = route.hash_mismatch;
      out->stream_output_entries = 0;
      if (route.carrier != D3D12_SO_CARRIER_NONE) {
         const void *const carriers[3] = { args->hVertexShader.pDrvPrivate,
                                           args->hGeometryShader.pDrvPrivate,
                                           args->hDomainShader.pDrvPrivate };
         const void *carrier =
            route.carrier == D3D12_SO_CARRIER_GEOMETRY_NULL
               ? args->hGeometryShader.pDrvPrivate
               : carriers[route.carrier];

         if (d3d12_shader_get_stream_output(
                (const struct d3d12_shader *)carrier, &stream_output))
            out->stream_output_entries = stream_output.entry_count;
      }

      /* 源阶段是域段时管线必须真的带着域段：没有外壳与域两段时表无处施加，
       * 按参数不合法拒绝并写出三个句柄。 */
      if (out->stream_output_stage == D3D12_SO_STAGE_DOMAIN &&
          !out->has_tessellation) {
         snprintf(reason, reason_size,
                  "hGeometryShader=%p holds a domain shader with stream output "
                  "while hHullShader=%p and hDomainShader=%p are empty, so the "
                  "pipeline state has no domain stage to write stream output",
                  args->hGeometryShader.pDrvPrivate,
                  args->hHullShader.pDrvPrivate,
                  args->hDomainShader.pDrvPrivate);
         return E_INVALIDARG;
      }
   }

   /* 未细分的补丁（补片类型而没有外壳与域段）要有去处：几何段或流输出（D3D11.3
    * 功能规范 11.8.1，d3d12_tess_check_patch_consumer）。几何段的输入是不是补丁
    * 要到翻译之后才知道，在建立一侧核（d3d12_tess_check_geometry_patch）。流输出
    * 按声明条数非 0 算：带流输出的句柄声明 0 条时不写任何输出，与 PanVK 编译入口
    * "变换反馈表条数大于 0"的判法相同。 */
   *key = "untessellated patch";
   if (!out->has_mesh) {
      struct d3d12_tess_check_result tess = d3d12_tess_check_patch_consumer(
         out->has_tessellation, out->has_geometry,
         out->stream_output_entries != 0,
         (unsigned)args->PrimitiveTopologyType);

      if (tess.code != D3D12_TESS_CHECK_OK) {
         gfx_tess_stages_reason(reason, reason_size, &tess,
                                (unsigned)args->PrimitiveTopologyType, "");
         return tess.hr;
      }
   }
   return S_OK;
}

/* 视图实例化计划（d3d12_vinst_rules，含网格管线的多视图限制）与各段根签名一致性。 */
static HRESULT
gfx_check_view_instancing(struct d3d12_device *dev,
                          const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                          struct d3d12_pipeline_gfx_checked *out, char *reason,
                          size_t reason_size, const char **key)
{
   const struct d3d12_shader_info *pixel = &out->pixel;
   char handles[192];

   /* 视图实例化：按 d3d12_vinst_rules.h 的判定次序出计划（个数、位置数组、标志
    * 与内部设备的多视图能力）。位置数组的这一份计划交给建立一侧：它按计划的
    * 摘要决定要不要按变体编、存摘要与各份着色器。能力取不到时说明后端或逻辑
    * 设备不在，写原因返回 E_FAIL（与建立一侧取能力那一段同一口径）。 */
   *key = "view instancing";
   {
      struct d3d12_vinst_request request;
      HRESULT vinst_hr;

      memset(&request, 0, sizeof(request));
      request.view_instance_count =
         (unsigned)args->ViewInstancingDesc.ViewInstanceCount;
      request.locations = args->ViewInstancingDesc.pViewInstanceLocations;
      request.flags = (uint32_t)args->ViewInstancingDesc.Flags;
      /* 两段存在标志取着色器对象校验之后的取值：几何句柄只带流输出声明时
       * has_geometry 为假，按句柄判会把这种管线误拒成"带几何段的多视图"。 */
      request.has_geometry = out->has_geometry;
      request.has_tessellation = out->has_tessellation;
      if (request.view_instance_count != 0) {
         struct d3d12_gfx_caps gfx_caps;

         if (!gfx_caps_read(dev, &gfx_caps)) {
            snprintf(reason, reason_size,
                     "ViewInstanceCount=%u pViewInstanceLocations=%p "
                     "Flags=0x%x needs the graphics capabilities of device %p "
                     "(backend %p, gfx_caps entry %s or it failed), the view "
                     "instancing declaration cannot be judged",
                     request.view_instance_count,
                     (const void *)request.locations, request.flags,
                     (void *)dev, (const void *)dev->backend,
                     dev->backend != NULL && dev->backend->gfx_caps != NULL
                        ? "present"
                        : "missing");
            return E_FAIL;
         }
         request.caps.multiview = gfx_caps.multiview;
         request.caps.max_multiview_view_count =
            gfx_caps.max_multiview_view_count;
         request.caps.multiview_geometry_shader =
            gfx_caps.multiview_geometry_shader;
         request.caps.multiview_tessellation_shader =
            gfx_caps.multiview_tessellation_shader;
         request.caps.shader_output_viewport_index =
            gfx_caps.shader_output_viewport_index;
         request.caps.multi_viewport = gfx_caps.multi_viewport;
         request.caps.shader_output_layer = gfx_caps.shader_output_layer;
      }
      vinst_hr = d3d12_vinst_plan_make(&request, &out->view_instancing);
      if (vinst_hr != S_OK) {
         /* 原因写出个数、各位置、标志与第一条错误（字段、视图下标与取值）。 */
         char locations_text[D3D12_PIPELINE_GFX_REASON_MAX];
         size_t loc_used = 0;
         unsigned v;

         locations_text[0] = '\0';
         for (v = 0; request.locations != NULL &&
                     v < request.view_instance_count &&
                     v < D3D12_VINST_MAX_VIEWS;
              v++) {
            loc_used += (size_t)snprintf(
               locations_text + loc_used, sizeof(locations_text) - loc_used,
               "%s[%u] vp=%u rt=%u", v == 0 ? "" : ", ", v,
               (unsigned)request.locations[v].ViewportArrayIndex,
               (unsigned)request.locations[v].RenderTargetArrayIndex);
         }
         snprintf(reason, reason_size,
                  "ViewInstanceCount=%u pViewInstanceLocations=%p Flags=0x%x "
                  "locations %s: view %u %s=%u, %s, %s (0x%08x)",
                  request.view_instance_count, (const void *)request.locations,
                  request.flags,
                  request.locations == NULL ? "(none)" : locations_text,
                  out->view_instancing.reject.index,
                  out->view_instancing.reject.field,
                  out->view_instancing.reject.value,
                  out->view_instancing.reject.why,
                  vinst_hr == E_NOTIMPL ? "E_NOTIMPL" : "E_INVALIDARG",
                  (unsigned)vinst_hr);
         return vinst_hr;
      }

      /* 网格管线的视图实例化只能走 view_mask 的多视图路径：逐视图展开给每份
       * 编译交一个非 0 的层号，网格段没有固定的层号写（内部编译入口按
       * state->layer != 0 拒绝网格段），因此计划选到 per_view 时返回 E_INVALIDARG。
       *
       * 多视图路径要求内部设备启用了 multiviewMeshShader。前端取不到这一位，
       * 按 PanVK 启用它的同一组条件判：meshShader（有网格段即需要）、multiview、
       * shaderOutputViewportIndex 与 multiViewport 都启用（panvk_d3d12_device.c
       * 的 multiviewMeshShader 收口）。gfx_caps 没有 meshShader 与前一项的入口，
       * 网格管线能编译本身就说明 meshShader 已启用 [推断]。 */
      if (out->has_mesh && out->view_instancing.state.view_count != 0) {
         struct d3d12_gfx_caps caps;

         if (out->view_instancing.state.per_view) {
            d3d12_pipeline_shader_handles(args, true, handles, sizeof(handles));
            snprintf(reason, reason_size,
                     "%s: ViewInstanceCount=%u (layer mask 0x%x, per view %u) "
                     "is drawn per view (%s), a mesh pipeline is compiled once "
                     "per view through the multiview path and cannot write a "
                     "fixed layer, E_INVALIDARG (0x80070057)",
                     handles, out->view_instancing.state.view_count,
                     out->view_instancing.state.layer_mask,
                     (unsigned)out->view_instancing.state.per_view,
                     out->view_instancing.per_view_why != NULL
                        ? out->view_instancing.per_view_why
                        : "the plan chose per-view expansion");
            return E_INVALIDARG;
         }
         memset(&caps, 0, sizeof(caps));
         if (!gfx_caps_read(dev, &caps) || !caps.multiview ||
             !caps.shader_output_viewport_index || !caps.multi_viewport) {
            d3d12_pipeline_shader_handles(args, true, handles, sizeof(handles));
            snprintf(reason, reason_size,
                     "%s: ViewInstanceCount=%u needs multiviewMeshShader, the "
                     "internal device enables it only with meshShader, multiview "
                     "(%d), shaderOutputViewportIndex (%d) and multiViewport "
                     "(%d) all enabled, E_INVALIDARG (0x80070057)",
                     handles, out->view_instancing.state.view_count,
                     (int)caps.multiview, (int)caps.shader_output_viewport_index,
                     (int)caps.multi_viewport);
            return E_INVALIDARG;
         }
      }
   }

   /* 各段着色器的根签名必须与管线状态的同一个：D3D12 要求着色器与管线状态用同一
    * 个根签名建出，换成另一个会让推常量与描述符布局对不上。计算路径与
    * vkd3d-proton 只用管线状态的根签名；运行时建着色器时交的是哪一个根签名（例如
    * 根签名嵌在着色器里、管线状态另给一个内容相同的对象时）没有参考，只能上板
    * 定论：比较照旧，不同时另写一行各段句柄，供开发板判定。 */
   *key = "root signature mismatch";
   {
      bool differs;

      if (out->has_mesh) {
         differs = out->mesh.root_signature.pDrvPrivate !=
            args->hRootSignature.pDrvPrivate ||
            (out->has_amplification &&
             out->amplification.root_signature.pDrvPrivate != args->hRootSignature.pDrvPrivate) ||
            (out->has_pixel &&
             pixel->root_signature.pDrvPrivate !=
                args->hRootSignature.pDrvPrivate);
      } else {
         differs = out->vertex.root_signature.pDrvPrivate !=
            args->hRootSignature.pDrvPrivate ||
            (out->has_tessellation &&
             (out->hull.root_signature.pDrvPrivate !=
                 args->hRootSignature.pDrvPrivate ||
              out->domain.root_signature.pDrvPrivate !=
                 args->hRootSignature.pDrvPrivate)) ||
            (args->hGeometryShader.pDrvPrivate != NULL &&
             out->geometry.root_signature.pDrvPrivate !=
                args->hRootSignature.pDrvPrivate) ||
            (out->has_pixel &&
             pixel->root_signature.pDrvPrivate !=
                args->hRootSignature.pDrvPrivate);
      }
      if (differs) {
         if (out->has_mesh) {
            d3d12_log_once(
               "pfnCreatePipelineState", "root signature differs",
               "pfnCreatePipelineState: root signature differs: pipeline state "
               "hRootSignature=%p, mesh shader hRootSignature=%p, amplification "
               "shader hRootSignature=%p, pixel shader hRootSignature=%p",
               args->hRootSignature.pDrvPrivate,
               out->mesh.root_signature.pDrvPrivate,
               out->has_amplification
                  ? out->amplification.root_signature.pDrvPrivate
                  : NULL,
               out->has_pixel ? pixel->root_signature.pDrvPrivate : NULL);
            snprintf(reason, reason_size,
                     "hRootSignature=%p differs from the root signature the "
                     "shaders were created with (hMeshShader=%p, "
                     "hAmplificationShader=%p, hPixelShader=%p), a pipeline "
                     "state and its shaders share one root signature",
                     args->hRootSignature.pDrvPrivate,
                     out->mesh.root_signature.pDrvPrivate,
                     out->has_amplification
                        ? out->amplification.root_signature.pDrvPrivate
                        : NULL,
                     out->has_pixel ? pixel->root_signature.pDrvPrivate : NULL);
         } else {
            d3d12_log_once(
               "pfnCreatePipelineState", "root signature differs",
               "pfnCreatePipelineState: root signature differs: pipeline state "
               "hRootSignature=%p, vertex shader hRootSignature=%p, hull shader "
               "hRootSignature=%p, domain shader hRootSignature=%p, geometry "
               "shader hRootSignature=%p, pixel shader hRootSignature=%p",
               args->hRootSignature.pDrvPrivate,
               out->vertex.root_signature.pDrvPrivate,
               out->has_tessellation ? out->hull.root_signature.pDrvPrivate
                                     : NULL,
               out->has_tessellation ? out->domain.root_signature.pDrvPrivate
                                     : NULL,
               args->hGeometryShader.pDrvPrivate != NULL
                  ? out->geometry.root_signature.pDrvPrivate
                  : NULL,
               out->has_pixel ? pixel->root_signature.pDrvPrivate : NULL);
            snprintf(reason, reason_size,
                     "hRootSignature=%p differs from the root signature the "
                     "shaders were created with (hVertexShader=%p, "
                     "hHullShader=%p, hDomainShader=%p, hGeometryShader=%p, "
                     "hPixelShader=%p), a pipeline state and its shaders share "
                     "one root signature",
                     args->hRootSignature.pDrvPrivate,
                     out->vertex.root_signature.pDrvPrivate,
                     out->has_tessellation
                        ? out->hull.root_signature.pDrvPrivate
                        : NULL,
                     out->has_tessellation
                        ? out->domain.root_signature.pDrvPrivate
                        : NULL,
                     args->hGeometryShader.pDrvPrivate != NULL
                        ? out->geometry.root_signature.pDrvPrivate
                        : NULL,
                     out->has_pixel ? pixel->root_signature.pDrvPrivate : NULL);
         }
         return E_INVALIDARG;
      }
   }
   return S_OK;
}

/* 三种状态对象与元素布局、子状态对象的库引用、渲染目标与深度格式、采样描述与
 * 强制采样数计划，以及摘要用的收尾字段。 */
static HRESULT
gfx_check_states_and_formats(
   struct d3d12_device *dev,
   const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
   struct d3d12_pipeline_gfx_checked *out, char *reason, size_t reason_size,
   const char **key)
{
   unsigned i;

   d3d12_root_signature_get_layout(args->hRootSignature.pDrvPrivate,
                                   &out->root_signature);
   /* 三种状态对象：图形管线状态要求三个都在，且都是建成的对象。 */
   *key = "blend state object";
   if (!d3d12_blend_state_get_desc(args->hBlendState.pDrvPrivate, &out->blend)) {
      snprintf(reason, reason_size,
               "hBlendState=%p is not a created blend state object, a graphics "
               "pipeline state needs one",
               args->hBlendState.pDrvPrivate);
      return E_INVALIDARG;
   }
   *key = "rasterizer state object";
   if (!d3d12_rasterizer_state_get_desc(args->hRasterizerState.pDrvPrivate,
                                        &out->rasterizer)) {
      snprintf(reason, reason_size,
               "hRasterizerState=%p is not a created rasterizer state object, a "
               "graphics pipeline state needs one",
               args->hRasterizerState.pDrvPrivate);
      return E_INVALIDARG;
   }
   *key = "depth stencil state object";
   if (!d3d12_depth_stencil_state_get_desc(args->hDepthStencilState.pDrvPrivate,
                                           &out->depth_stencil)) {
      snprintf(reason, reason_size,
               "hDepthStencilState=%p is not a created depth stencil state "
               "object, a graphics pipeline state needs one",
               args->hDepthStencilState.pDrvPrivate);
      return E_INVALIDARG;
   }

   /* 输入布局可以没有（开发板实测的内部图形管线 hElementLayout=NULL），有句柄
    * 时须是建成的对象。网格管线不读输入布局（MeshShader.md 的管线状态一节），
    * 有句柄也不查、不复制。 */
   *key = "element layout object";
   if (!out->has_mesh && args->hElementLayout.pDrvPrivate != NULL &&
       !d3d12_element_layout_get_info(args->hElementLayout.pDrvPrivate,
                                      &out->elements)) {
      snprintf(reason, reason_size,
               "hElementLayout=%p is not a created element layout object",
               args->hElementLayout.pDrvPrivate);
      return E_INVALIDARG;
   }

   /* 四种对象建立时不判库引用，原样存在对象里。本驱动的管线库只存管线状态
    * （每条是一条管线状态的着色器），不存这些子状态对象：引用取不到时写一行原因
    * （对象、库句柄与下标），图形管线状态照普通建管线继续。这一步不拒绝，也不
    * 伪造成命中。 */
   *key = "state object library";
   {
      const struct {
         const char *name;
         const char *log_key;
         const void *object;
         const D3D12DDI_LIBRARY_REFERENCE_0010 *library;
      } refs[] = {
         { "hBlendState", "blend state library", args->hBlendState.pDrvPrivate,
           &out->blend.LibraryReference },
         { "hRasterizerState", "rasterizer state library",
           args->hRasterizerState.pDrvPrivate, &out->rasterizer.LibraryReference },
         { "hDepthStencilState", "depth stencil state library",
           args->hDepthStencilState.pDrvPrivate,
           &out->depth_stencil.LibraryReference },
         { "hElementLayout", "element layout library",
           args->hElementLayout.pDrvPrivate, &out->elements.library },
      };

      for (i = 0; i < sizeof(refs) / sizeof(refs[0]); i++) {
         if (refs[i].library->hLibrary.pDrvPrivate == NULL)
            continue;
         d3d12_log_once("pfnCreatePipelineState", refs[i].log_key,
                        "pfnCreatePipelineState: %s=%p has "
                        "LibraryReference.hLibrary=%p PipelineIndex=%u, but the "
                        "pipeline library stores pipeline states only and has no "
                        "entry for this state object; the graphics pipeline state "
                        "is built from the state object's own copy",
                        refs[i].name, refs[i].object,
                        refs[i].library->hLibrary.pDrvPrivate,
                        (unsigned)refs[i].library->PipelineIndex);
      }
   }

   /* 渲染目标与深度格式：只查用到的几项，未用到的槽不读。 */
   /* 渲染目标格式：个数照 NumRenderTargets（渲染通道里绑的附件个数要与管线的
    * 一致），用不上的槽记成 UNKNOWN（空附件）。没有像素着色器时全部当空附件
    * （vkd3d-proton 的做法：没有像素着色器时不访问渲染目标，应用可能留着与管线
    * 不符的格式）。render_target_formats 存的是去向定下之后的格式，编译与绘制按
    * 它换算；declared_render_target_formats 原样存应用声明的格式，绘制时的格式
    * 比对用它。空附件的第一条说明存进 null_note，由建立入口写一行。 */
   *key = "render target format";
   out->render_target_count = args->NumRenderTargets;
   for (i = 0; i < out->render_target_count; i++) {
      char why[192];
      enum gfx_rt_class rt_class;

      why[0] = '\0';
      out->declared_render_target_formats[i] = args->RTVFormats[i];
      out->render_target_formats[i] = args->RTVFormats[i];
      if (!out->has_pixel) {
         out->render_target_formats[i] = DXGI_FORMAT_UNKNOWN;
         out->null_attachment_mask |= 1u << i;
         continue;
      }
      rt_class = gfx_color_format(dev, i, args->RTVFormats[i], why, sizeof(why));
      if (rt_class == GFX_RT_INVALID) {
         snprintf(reason, reason_size, "%s", why);
         return E_INVALIDARG;
      }
      if (rt_class == GFX_RT_NULL) {
         out->render_target_formats[i] = DXGI_FORMAT_UNKNOWN;
         out->null_attachment_mask |= 1u << i;
         if (why[0] != '\0' && out->null_note[0] == '\0')
            snprintf(out->null_note, sizeof(out->null_note), "%s", why);
      }
   }
   /* 深度格式只在用得上时才判是否合法，按 vkd3d-proton：深度测试、模板测试、
    * 深度范围测试都关、也没有深度偏移（DepthBias、SlopeScaledDepthBias 与动态
    * 深度偏移标志）时，它不看 DSVFormat [参考: ext-src/vkd3d-proton/libs/vkd3d/
    * state.c:5655-5694]。这时表外的取值按没有深度模板附件处理并写一行说明，不回
    * E_INVALIDARG（拒绝会使运行时移除设备）。 */
   *key = "depth format";
   out->dsv_format = args->DSVFormat;
   {
      const bool dsv_used =
         out->depth_stencil.DepthEnable || out->depth_stencil.StencilEnable ||
         out->depth_stencil.DepthBoundsTestEnable ||
         out->rasterizer.DepthBias != 0.0f ||
         out->rasterizer.SlopeScaledDepthBias != 0.0f ||
         ((unsigned)args->Flags &
          (unsigned)D3D12DDI_PIPELINE_STATE_FLAG_DYNAMIC_DEPTH_BIAS) != 0;
      char why[192];

      why[0] = '\0';
      switch (gfx_depth_format(dev, args->DSVFormat, &out->dsv, why,
                               sizeof(why))) {
      case GFX_RT_INVALID:
         if (dsv_used) {
            snprintf(reason, reason_size, "%s", why);
            return E_INVALIDARG;
         }
         d3d12_format_dsv(DXGI_FORMAT_UNKNOWN, &out->dsv);
         out->dsv_format = DXGI_FORMAT_UNKNOWN;
         if (out->null_note[0] == '\0')
            snprintf(out->null_note, sizeof(out->null_note),
                     "%s; the depth, stencil and depth bounds tests and depth "
                     "bias are off, it is treated as no depth stencil "
                     "attachment",
                     why);
         break;
      case GFX_RT_NULL:
         out->dsv_format = DXGI_FORMAT_UNKNOWN;
         if (why[0] != '\0' && out->null_note[0] == '\0')
            snprintf(out->null_note, sizeof(out->null_note), "%s", why);
         break;
      case GFX_RT_LIVE:
         break;
      }
   }

   /* 采样描述：Count 取 0 时按 1（未指定）。采样数按格式能力或无附件的设备上限收
    * （gfx_sample_count_supported），不满足时返回 E_NOTIMPL：取值合法，是本驱动缺
    * 这一档。Quality 按 vkd3d-proton 不校验（多于 1 采样时它只写一行忽略），标准
    * 样式 0xFFFFFFFF 与中心样式 0xFFFFFFFE 同样照收；原值记进摘要。 */
   *key = "sample description";
   out->sample_count = args->SampleDesc.Count == 0 ? 1u
                                                   : (unsigned)args->SampleDesc.Count;
   out->sample_quality = (unsigned)args->SampleDesc.Quality;
   {
      unsigned live_render_targets = 0;
      char why[192];

      for (i = 0; i < out->render_target_count; i++) {
         if (out->render_target_formats[i] != DXGI_FORMAT_UNKNOWN)
            live_render_targets++;
      }
      if (!gfx_sample_count_supported(dev, out, live_render_targets,
                                      out->sample_count, why, sizeof(why))) {
         snprintf(reason, reason_size, "%s (Quality=%u)", why,
                  out->sample_quality);
         return E_NOTIMPL;
      }

      /* 强制采样数与无附件采样数的计划（d3d12_fsc_rules.h）。片元段自己写不写
       * SV_Coverage 只有编译之后才知道（编译摘要的 fragment_writes_coverage 把
       * "自己写"与"加宽"都记成真），这里按不写传入：计划的 widen 是加宽请求，
       * 与进着色器缓存键的一位相同；实际加宽由后端的编译入口按片元的 NIR 判
       * （着色器自己写覆盖时不加宽）。 */
      d3d12_fsc_decide((unsigned)out->rasterizer.ForcedSampleCount,
                       out->sample_count, live_render_targets,
                       out->dsv_format != DXGI_FORMAT_UNKNOWN,
                       out->depth_stencil.DepthEnable ||
                          out->depth_stencil.StencilEnable,
                       false, &out->fsc);
   }

   out->sample_mask = (unsigned)args->SampleMask;
   out->topology_type = (unsigned)args->PrimitiveTopologyType;
   out->ib_strip_cut_value = (unsigned)args->IBStripCutValue;
   out->flags = args->Flags;
   out->node_mask = (unsigned)args->NodeMask;
   /* 点拓扑进两份变体键：D3D 没有点大小，顶点的这一变体与其余不同。网格管线不读
    * PrimitiveTopologyType（拓扑由网格段的输出决定），这一位置假。 */
   out->point_topology =
      !out->has_mesh &&
      args->PrimitiveTopologyType == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT;
   return S_OK;
}

HRESULT
d3d12_pipeline_gfx_check(struct d3d12_device *dev,
                         const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                         struct d3d12_pipeline_gfx_checked *out, char *reason,
                         size_t reason_size, const char **key)
{
   struct d3d12_pipeline_gfx_checked local;
   HRESULT hr;

   if (out == NULL)
      out = &local;
   memset(out, 0, sizeof(*out));
   reason[0] = '\0';
   *key = "arguments";

   hr = gfx_check_args(args, out, reason, reason_size, key);
   if (hr != S_OK)
      return hr;
   hr = gfx_check_shader_objects(args, out, reason, reason_size, key);
   if (hr != S_OK)
      return hr;
   hr = gfx_check_view_instancing(dev, args, out, reason, reason_size, key);
   if (hr != S_OK)
      return hr;
   hr = gfx_check_states_and_formats(dev, args, out, reason, reason_size, key);
   if (hr != S_OK)
      return hr;

   *key = NULL;
   return S_OK;
}
