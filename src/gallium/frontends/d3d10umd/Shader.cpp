/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * Shader.cpp --
 *    Functions that manipulate shader resources.
 */


#include "Shader.h"
#include "ShaderIfaceCb.h"
#include "ShaderParse.h"
#include "ShaderTGSI.h"
#include "State.h"
#include "Query.h"

#include "Debug.h"
#include "Format.h"
#include "GsStreamPolicy.h"   /* 11.0 多流声明的纯逻辑判定 */
#include "UmdPolicy.h"   /* 常量缓冲窗口的纯逻辑 CbWindowFor */
#include "UavPolicy.h"   /* D11-UAV-BUF：SRV 原始 / 结构化视图的字下标折算 */
#include "VbRobustPolicy.h"   /* 顶点缓冲零尾巴对 D3D 不可见：ResourceD3dBytes / SO 逻辑长度 */
#include "TessShaderPolicy.h"   /* 外壳与域建入口的纯逻辑判定 */

#include "tgsi/tgsi_scan.h"
#include "tgsi/tgsi_ureg.h"
#include "util/u_gen_mipmap.h"
#include "util/u_inlines.h"
#include "util/u_sampler.h"
#include "util/format/u_format.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* 11.x 的 RasterizedStream 记到 panfrost 的着色器 CSO 上。
 * gallium 的 pipe_shader_state 没有这个字段，建完 GS 状态后调 panfrost 的
 * 入口补记（见文件尾 CreateGeometryShaderWithStreamOutput11_1）。声明照
 * DxgiFns.cpp 的做法写在调用方：panfrost 的 C 头没有 extern "C"，不引它；
 * 该宏的实义是"DLL 链了 panfrost"（d3d10umd/meson.build），软件档（只有
 * softpipe）没有这个符号，也不走这段。链了 panfrost 的 DLL 也可以建在软件屏
 * 上，这时 CSO 不是 panfrost 的结构，panfrost 的入口一律不调（ShaderOnPanfrost）。
 * 软件屏上多流 GS 的 RasterizedStream 没有人读：几何着色器走 softpipe 自己的
 * 执行，Rast 流的选择随 softpipe，D3D10 没有这个声明，行为不变。 */
#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
struct panfrost_uncompiled_shader;
extern "C" void panfrost_gs_set_rasterized_stream(
   struct panfrost_uncompiled_shader *gs_state, unsigned stream);
extern "C" void *panfrost_create_shader_state_mirrored(
   struct pipe_context *pctx, mesa_shader_stage stage,
   const struct pipe_shader_state *cso, uint32_t register_mirrors);
#endif

/* 按阶段建一份 pipe 着色器状态。图形阶段建 CSO 的两处（ShaderCreateFinish 与流
 * 输出对象的 CreateStreamOutVariant）都经这里，判据只有一个：
 *   - register_mirrors 非 0（翻译另写了 GENERIC[r] 的寄存器，ShaderTGSI_priv.h 的
 *     mirror_mask）、阶段是顶点、几何或域、屏是 panfrost（screen_cookie 非空）时，
 *     经 panfrost 的私有入口 panfrost_create_shader_state_mirrored 建：掩码在驱动
 *     预编之前交过去，光栅化变体按像素着色器的输入只留下被读的那几份，预编的变体
 *     就是绘制时用的那一份；
 *   - 其余照 gallium 的建状态入口建、不交掩码。软件屏（screen_cookie 为空）的 CSO
 *     不是 panfrost 的结构，不能交给 panfrost 的入口；软件档的 DLL 没有这个入口。
 * 不交掩码时驱动全部留下，结果相同，只多写几个 varying。stage 是建出的 CSO 的阶段
 *（域来源的流输出对象建的是几何状态，stage 为几何）。 */
/* 设备建在 panfrost 屏上（screen_cookie 非空）时为真：只有这时 pipe 着色器状态
 * 是 panfrost_uncompiled_shader，可以交给 panfrost 的私有入口。 */
static bool
ShaderOnPanfrost(const Device *pDevice)
{
#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   return pDevice->screen_cookie != NULL;
#else
   (void)pDevice;
   return false;
#endif
}

static void *
ShaderCreatePipeState(Device *pDevice, mesa_shader_stage stage,
                      const struct pipe_shader_state *state,
                      uint32_t register_mirrors)
{
   struct pipe_context *pipe = pDevice->pipe;

#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   if (register_mirrors && ShaderOnPanfrost(pDevice) &&
       (stage == MESA_SHADER_VERTEX || stage == MESA_SHADER_GEOMETRY ||
        stage == MESA_SHADER_TESS_EVAL))
      return panfrost_create_shader_state_mirrored(pipe, stage, state,
                                                   register_mirrors);
#else
   (void)register_mirrors;
#endif
   switch (stage) {
   case MESA_SHADER_VERTEX:
      return pipe->create_vs_state(pipe, state);
   case MESA_SHADER_FRAGMENT:
      return pipe->create_fs_state(pipe, state);
   case MESA_SHADER_GEOMETRY:
      return pipe->create_gs_state(pipe, state);
   case MESA_SHADER_TESS_CTRL:
      return pipe->create_tcs_state(pipe, state);
   case MESA_SHADER_TESS_EVAL:
      return pipe->create_tes_state(pipe, state);
   default:
      return NULL;
   }
}


/* 计算着色器的绑定实现在 Compute.cpp（CsSetShader / CsSetShaderResources /
 * CsSetSamplers / CsSetConstantBuffers）。带类接口的计算着色器绑定要按普通
 * 路径绑完再写槽 14，入口声明放在本文件：Shader.h 不含这个声明（同 Device.cpp
 * 对 Compute.cpp 入口的做法）。 */
void APIENTRY CsSetShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader);


/*
 * SM 4.1 "rasterizer" 采样数常量缓冲（ShaderParse.h
 * D3D10UMD_RASTER_CB_SLOT）。只在用到它的着色器绑上来时才接到该阶段（dwm 的着色器
 * 用不到，那条路一个调用都不多），之后渲染目标的采样数一变就重绑（panfrost 在绘制时
 * 才从 user_buffer 上传，重绑 = 置脏，pan_context.c panfrost_set_constant_buffer）。
 */
static void
RasterCbBind(Device *pDevice, mesa_shader_stage stage)
{
   struct pipe_constant_buffer cb;

   memset(&cb, 0, sizeof cb);
   cb.user_buffer = pDevice->raster_cb_data;
   cb.buffer_size = sizeof pDevice->raster_cb_data;
   pDevice->pipe->set_constant_buffer(pDevice->pipe, stage,
                                      D3D10UMD_RASTER_CB_SLOT, &cb);
   pDevice->raster_cb_stages |= 1u << stage;
}

static void
RasterCbForShader(Device *pDevice, const Shader *pShader, mesa_shader_stage stage)
{
   if (pShader && pShader->handle && pShader->uses_raster_cb &&
       !(pDevice->raster_cb_stages & (1u << stage))) {
      RasterCbBind(pDevice, stage);
   }
}

void
RasterCbUpdate(Device *pDevice, unsigned samples)
{
   if (samples == pDevice->raster_cb_data[0]) {
      return;
   }
   pDevice->raster_cb_data[0] = samples;
   for (unsigned stage = 0; stage < MESA_SHADER_STAGES; ++stage) {
      if (pDevice->raster_cb_stages & (1u << stage)) {
         RasterCbBind(pDevice, (mesa_shader_stage)stage);
      }
   }
}

/* 建着色器对象的公共初始化，每个建入口（含 11.1 的转接入口）在任何拒绝
 * 出口之前第一个调用。运行时给的私有内存不清零，对象先整块清零：拒绝出口
 * 之后对象是空着色器（没有令牌、没有 pipe 句柄、没有流输出变体），绑定与
 * DestroyShader 都无害。两张表另填"未用"的取值：输出映射表只填已声明的
 * 输出，其余项填不可能的寄存器号，按 D3D 寄存器号找 TGSI 输出号时不会误中；
 * 计数器映射表的未用项是 UAV_COUNTER_SLOT_NONE，全 0 会让 64 个 u# 都落在
 * 着色器缓冲槽 0。只清 sizeof(Shader)：外壳与域的私有区尾部是签名条目，由
 * 建入口另行写入。 */
void
ShaderObjectInit(Shader *pShader, mesa_shader_stage stage)
{
   memset(pShader, 0, sizeof *pShader);
   pShader->type = stage;
   memset(pShader->output_mapping, 0xff, sizeof pShader->output_mapping);
   memset(pShader->uav_counter_map, UAV_COUNTER_SLOT_NONE,
          sizeof pShader->uav_counter_map);
}

/* 翻译返回的元数据记到着色器对象上：计数器映射表、是否读 rasterizer 的
 * 采样数、外壳和域的输入控制点数与另写份的寄存器掩码。翻译失败时元数据各项
 * 是 0、映射表全是 UAV_COUNTER_SLOT_NONE。所有阶段（含计算）的建后收尾都
 * 经这一处，不在各入口逐项抄。 */
void
ShaderStoreTranslationInfo(Shader *pShader, const struct Shader_tgsi_info *info)
{
   memcpy(pShader->uav_counter_map, info->uav_counter_map,
          sizeof pShader->uav_counter_map);
   pShader->uses_raster_cb = info->uses_raster_cb;
   pShader->tess_input_cp_count = info->input_control_points;
   pShader->register_mirrors = info->register_mirrors;
}

/* D3D 输出寄存器号在着色器输出映射表里的 TGSI 输出号。找到时返回 true 并写
 * *index；着色器没有声明这个寄存器时返回 false。映射表的未用项由
 * ShaderObjectInit 填成不可能的寄存器号，扫描全表不会误中。 */
static bool
ShaderLookupOutput(const Shader *shader, unsigned registerIndex, unsigned *index)
{
   for (unsigned i = 0; i < PIPE_MAX_SHADER_OUTPUTS; ++i) {
      if (shader->output_mapping[i] == registerIndex) {
         *index = i;
         return true;
      }
   }
   return false;
}


/*
 * 不带几何着色器的流输出。
 *
 * ANGLE 的变换反馈用 VS 字节码调 CreateGeometryShaderWithStreamOutput；D3D 语义是
 * "GS 阶段直通，流输出写的是 VS 的输出"。panfrost 没有 GS，但有 VS 流输出（XFB）：
 * 绘制时把 so_only GS 的流输出声明挂到当时绑的 VS 上，另建一份 pipe VS（同一份 TGSI +
 * pipe_stream_output_info）绑上。VS 上只缓存一份（ANGLE 一个程序一对 VS / GS）。
 * 不用流输出时（没绑 so_only GS、pipe 上也没绑过"VS + 流输出"）ShaderResolveStreamOutVs
 * 第一行就返回。
 */

static unsigned
ShaderNextSoSerial(void)
{
   static volatile LONG serial = 0;
   LONG s = InterlockedIncrement(&serial);
   if (s == 0) {
      s = InterlockedIncrement(&serial);   /* 0 = "没有"，回绕时跳过 */
   }
   return (unsigned)s;
}

/* 不带几何着色器的流输出在绘制时的唯一一处挂接。so 是绑着的 so_only 对象，src 是
 * 来源阶段的着色器（feed 为 SO_FEED_VS 时是顶点着色器，SO_FEED_DS 时是域着色器）。
 * 用 src 的 TGSI 加 so 的流输出声明建一份变体：顶点来源建 pipe 顶点状态（绑顶点槽），
 * 域来源建只做流输出的 pipe 几何状态（绑几何槽，panfrost 按细分输出的图元编内部直通
 * 几何着色器）。声明里的 register_index 是 D3D 输出寄存器号，按 src 的输出映射表换成
 * TGSI 输出号；src 不写那个寄存器（运行时的链接检查本应拦下）时不建，返回 NULL：顶点
 * 来源改绑普通顶点着色器、不写流输出，域来源几何槽留空，panfrost 按"绑着目标而没有
 * 写入口"整笔不画并写原因。
 *
 * RasterizedStream 对两种来源同样处理 [参考: ext-src/vkd3d-proton/libs/vkd3d/state.c:
 * 6066-6069，流输出带 NO_RASTERIZED_STREAM 时与来源阶段无关地打开 rasterizer
 * discard]：取值记到建出的 CSO 上（panfrost_gs_set_rasterized_stream，顶点与几何的
 * CSO 是同一种结构），非 0（1～3 与 ~0u）时这一级只有的流 0 不送光栅化，由驱动执行。
 * 软件屏上不调这个入口，取值没有人读。 */
static void *
CreateStreamOutVariant(Device *pDevice, Shader *src, Shader *so,
                       d3d10umd_tessshader::SoFeed feed)
{
   static unsigned log_cnt;
   const bool from_ds = feed == d3d10umd_tessshader::SO_FEED_DS;
   const struct pipe_stream_output_info *decl = &so->state.stream_output;
   struct pipe_shader_state state = src->state;
   char why_buf[112];
   const char *why = NULL;
   void *handle = NULL;

   state.stream_output = *decl;
   for (unsigned i = 0; i < decl->num_outputs && !why; ++i) {
      unsigned index;
      if (!ShaderLookupOutput(src, decl->output[i].register_index, &index)) {
         snprintf(why_buf, sizeof why_buf,
                  "declaration entry %u reads D3D output register %u, which "
                  "the %s shader does not write",
                  i, decl->output[i].register_index,
                  from_ds ? "domain" : "vertex");
         why = why_buf;
      } else {
         state.stream_output.output[i].register_index = index;
      }
   }
   if (!why) {
      handle = ShaderCreatePipeState(
         pDevice, from_ds ? MESA_SHADER_GEOMETRY : MESA_SHADER_VERTEX, &state,
         src->register_mirrors);
      if (!handle)
         why = "the driver rejected the source shader outputs or the "
               "declaration";
   }

#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   if (handle && ShaderOnPanfrost(pDevice)) {
      panfrost_gs_set_rasterized_stream(
         reinterpret_cast<struct panfrost_uncompiled_shader *>(handle),
         so->so_rasterized_stream);
   }
#endif

   unsigned n = ++log_cnt;
   if (n <= 8 || (n % 64) == 0) {
      DebugPrintf("stream output #%u: %s+SO variant for SO decl %u: %s "
                  "(%u outputs, buffer strides %u/%u/%u/%u dwords, rasterized "
                  "stream 0x%x)%s%s\n",
                  n, from_ds ? "DS" : "VS", so->so_serial,
                  handle ? "created" : "NOT created", decl->num_outputs,
                  decl->stride[0], decl->stride[1], decl->stride[2],
                  decl->stride[3], so->so_rasterized_stream,
                  why ? ", reason: " : "", why ? why : "");

      /* 逐条声明写它落到哪个 TGSI 输出的哪几个分量：记录的第几个字由这里定，
       * "某一处是 0 而另一处不是"的读数要先排除捕获错分量。只在建成时写一遍。 */
      if (handle) {
         for (unsigned i = 0; i < decl->num_outputs; ++i) {
            DebugPrintf("stream output #%u: SO decl %u entry %u: D3D output "
                        "register %u -> TGSI output %u, component %u..%u, "
                        "buffer %u at dword %u, stream %u\n",
                        n, so->so_serial, i, decl->output[i].register_index,
                        state.stream_output.output[i].register_index,
                        state.stream_output.output[i].start_component,
                        state.stream_output.output[i].start_component +
                           state.stream_output.output[i].num_components - 1u,
                        decl->output[i].output_buffer,
                        decl->output[i].dst_offset, decl->output[i].stream);
         }
      }
   }
   return handle;
}

/* src 上为 so 建的变体（顶点来源存在 so_vs_*，域来源存在 so_ds_*，各一份单项
 * 缓存，按 so_serial 认 so_only 对象：对象地址会被复用）。缓存不是这个对象的就
 * 重建；旧变体还绑着时先换上新的（顶点槽没有新变体时换回普通顶点着色器，几何槽
 * 换成新变体或空）再删。 */
static void *
ShaderSoVariant(Device *pDevice, Shader *src, Shader *so,
                d3d10umd_tessshader::SoFeed feed)
{
   struct pipe_context *pipe = pDevice->pipe;
   const bool from_ds = feed == d3d10umd_tessshader::SO_FEED_DS;
   void **cached = from_ds ? &src->so_ds_handle : &src->so_vs_handle;
   unsigned *serial = from_ds ? &src->so_ds_serial : &src->so_vs_serial;
   void **bound = from_ds ? &pDevice->so_gs_bound : &pDevice->so_vs_bound;

   if (*serial == so->so_serial)
      return *cached;

   void *old = *cached;
   *cached = CreateStreamOutVariant(pDevice, src, so, feed);
   *serial = so->so_serial;
   if (old) {
      if (*bound == old) {
         if (from_ds)
            pipe->bind_gs_state(pipe, *cached);
         else
            pipe->bind_vs_state(pipe, *cached ? *cached : src->handle);
         *bound = *cached;
      }
      if (from_ds)
         pipe->delete_gs_state(pipe, old);
      else
         pipe->delete_vs_state(pipe, old);
   }
   return *cached;
}

/* 绘制前调（Draw.cpp 的 ResolveState）：按 TessShaderPolicy.h 的 SoPassthroughFeed
 * 选来源阶段，把绑着的 so_only 对象接上去——顶点来源时顶点槽绑"顶点 + 流输出"，
 * 域来源时几何槽绑"域 + 流输出"；另一侧换回普通绑定。不用流输出时（没绑 so_only
 * 对象、pipe 上也没绑过这两种变体）第一行就返回。 */
void
ShaderResolveStreamOutVs(Device *pDevice)
{
   Shader *so = pDevice->bound_so_gs;
   Shader *vs = pDevice->bound_vs;
   struct pipe_context *pipe = pDevice->pipe;
   void *want_vs = NULL;
   void *want_gs = NULL;

   if (!so && !pDevice->so_vs_bound && !pDevice->so_gs_bound) {
      return;
   }

   const d3d10umd_tessshader::SoFeed feed =
      d3d10umd_tessshader::SoPassthroughFeed(
         so != NULL, so ? so->state.stream_output.num_outputs : 0u,
         pDevice->bound_ds != NULL);
   Shader *src = feed == d3d10umd_tessshader::SO_FEED_DS ? pDevice->bound_ds
                 : feed == d3d10umd_tessshader::SO_FEED_VS ? vs
                 : NULL;
   const bool gs_hooks = pipe->create_gs_state && pipe->bind_gs_state;

   if (src && src->handle && src->state.tokens &&
       (feed == d3d10umd_tessshader::SO_FEED_VS || gs_hooks)) {
      void *variant = ShaderSoVariant(pDevice, src, so, feed);
      if (feed == d3d10umd_tessshader::SO_FEED_DS)
         want_gs = variant;
      else
         want_vs = variant;
   }

   /* 几何槽：so_only 对象绑着时 GsSetShader 已把它解绑，这里仅在"域 + 流输出"与
    * 空之间换 */
   if (want_gs != pDevice->so_gs_bound) {
      pipe->bind_gs_state(pipe, want_gs);
      pDevice->so_gs_bound = want_gs;
   }

   if (want_vs == pDevice->so_vs_bound) {
      return;
   }
   /* 没有变体时同 VsSetShader：没有 VS / VS 没建成时绑空 VS */
   pipe->bind_vs_state(pipe, want_vs ? want_vs
                             : (vs && vs->handle) ? vs->handle
                             : pDevice->empty_vs);
   pDevice->so_vs_bound = want_vs;
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateEmptyShader --
 *
 *    The CreateEmptyShader function creates a empty shader.
 *
 * ----------------------------------------------------------------------
 */

void *
CreateEmptyShader(Device *pDevice,
                  mesa_shader_stage processor)
{
   struct pipe_context *pipe = pDevice->pipe;
   struct ureg_program *ureg;
   const struct tgsi_token *tokens;
   uint nr_tokens;

   if (processor == MESA_SHADER_GEOMETRY) {
      return NULL;
   }

   ureg = ureg_create(processor);
   if (!ureg)
      return NULL;

   ureg_END(ureg);

   tokens = ureg_get_tokens(ureg, &nr_tokens);
   if (!tokens)
      return NULL;

   ureg_destroy(ureg);

   struct pipe_shader_state state;
   memset(&state, 0, sizeof state);
   state.tokens = tokens;

   void *handle;
   switch (processor) {
   case MESA_SHADER_FRAGMENT:
      handle = pipe->create_fs_state(pipe, &state);
      break;
   case MESA_SHADER_VERTEX:
      handle = pipe->create_vs_state(pipe, &state);
      break;
   case MESA_SHADER_GEOMETRY:
      handle = pipe->create_gs_state(pipe, &state);
      break;
   default:
      handle = NULL;
      assert(0);
   }
   assert(handle);

   ureg_free_tokens(tokens);

   return handle;
}


/*
 * ----------------------------------------------------------------------
 *
 * DeleteEmptyShader --
 *
 *    The DeleteEmptyShader function delete a empty shader.
 *
 * ----------------------------------------------------------------------
 */

void
DeleteEmptyShader(Device *pDevice,
                  mesa_shader_stage processor, void *handle)
{
   struct pipe_context *pipe = pDevice->pipe;

   if (processor == MESA_SHADER_GEOMETRY) {
      assert(handle == NULL);
      return;
   }

   assert(handle != NULL);
   switch (processor) {
   case MESA_SHADER_FRAGMENT:
      pipe->delete_fs_state(pipe, handle);
      break;
   case MESA_SHADER_VERTEX:
      pipe->delete_vs_state(pipe, handle);
      break;
   case MESA_SHADER_GEOMETRY:
      pipe->delete_gs_state(pipe, handle);
      break;
   default:
      assert(0);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * 绑定入口的槽号截断 --
 *
 *    运行时的 D3D 接口按 _In_range_ 约定只送合法槽位，这里核的是防御：
 *    越界的槽号或个数没有语义，夹进合法范围会改应用的绑定，直接绑下去
 *    会盖掉驱动自用的隐藏常量缓冲槽或写出设备上的绑定表。按上限截住要绑
 *    的个数（界内的部分照绑），并写一行原因。
 *
 * ----------------------------------------------------------------------
 */

/* pipe 的阶段名，绑定入口的原因行用（翻译层另有一份按程序类型取名的
 * Shader_tgsi_stage_name，那份收的是字节码首字的程序类型）。公共的四个
 * 绑定函数由多个阶段共用（顶点、几何、像素、计算、外壳、域六个阶段），
 * 只写入口名看不出是哪个阶段越界。 */
static const char *
BoundStageName(mesa_shader_stage stage)
{
   switch (stage) {
   case MESA_SHADER_VERTEX:
      return "vertex";
   case MESA_SHADER_TESS_CTRL:
      return "hull";
   case MESA_SHADER_TESS_EVAL:
      return "domain";
   case MESA_SHADER_GEOMETRY:
      return "geometry";
   case MESA_SHADER_FRAGMENT:
      return "pixel";
   case MESA_SHADER_COMPUTE:
      return "compute";
   default:
      return "unknown";
   }
}

/* 槽号越界时按上限截住要绑的个数并写原因（限频）；判定是 TessShaderPolicy.h
 * 的 CheckSlotRange。计数按入口分开：log_cnt 是各调用点自己的 static（StubLog
 * 的口径），一个入口的越界不占另一个入口的前 3 次配额——共用一个计数时，
 * 槽号越界在这一处刷满配额会把其余入口的原因行都吞掉。
 *
 * 外壳与域的入口先按同一份上限截过一次，它们的调用不会再截、也不会重复写
 * 原因（截过的个数一定在界内）。 */
static UINT
TessClampSlots(unsigned *log_cnt, const char *entry, mesa_shader_stage stage,
               unsigned start, unsigned num, unsigned limit)
{
   const d3d10umd_tessshader::SlotVerdict v =
      d3d10umd_tessshader::CheckSlotRange(start, num, limit);
   if (v.ok)
      return num;

   if (d3d10umd_log_slot(log_cnt)) {
      DebugPrintf("%s #%u: REJECT slot out of range - stage=%s start=%u "
                  "num=%u limit=%u - out-of-range slots not bound\n",
                  entry, *log_cnt, BoundStageName(stage), start, num, limit);
   }
   return v.bind_num;
}


/*
 * ----------------------------------------------------------------------
 *
 * SetConstantBuffers --
 *
 *    Update the driver's currently bound constant buffers.
 *
 * ----------------------------------------------------------------------
 */

static void
SetConstantBuffers(mesa_shader_stage shader_type,    // IN
                   D3D10DDI_HDEVICE hDevice,             // IN
                   UINT StartBuffer,                     // IN
                   UINT NumBuffers,                      // IN
                   const D3D10DDI_HRESOURCE *phBuffers) // IN
{
   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;

   /* 应用常量缓冲到槽 13 为止：槽 14 是接口隐藏常量缓冲、槽 15 是 rasterizer
    * 采样数，越过 13 的个数会盖掉驱动自用的这两个槽（上限与理由见
    * TessShaderPolicy.h 的 MAX_CB_SLOTS）。 */
   static unsigned log_cnt = 0;
   NumBuffers = TessClampSlots(&log_cnt, "SetConstantBuffers", shader_type,
                               StartBuffer, NumBuffers,
                               d3d10umd_tessshader::MAX_CB_SLOTS);

   for (UINT i = 0; i < NumBuffers; i++) {
      struct pipe_constant_buffer cb;
      memset(&cb, 0, sizeof cb);
      cb.buffer = CastPipeResource(phBuffers[i]);
      cb.buffer_offset = 0;
      /* 10.x 路径与 11.x SetConstantBuffersRange / SoSetTargets 同口径：按
       * ResourceD3dBytes 取 D3D 可见字节数，避免把顶点缓冲的 32 KiB 零尾巴算入
       * 常量缓冲有效长度。 */
      cb.buffer_size = ResourceD3dBytes(CastResource(phBuffers[i]));
      pipe->set_constant_buffer(pipe,
                                shader_type,
                                StartBuffer + i,
                                &cb);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * SetSamplers --
 *
 *    Update the driver's currently bound sampler state.
 *
 * ----------------------------------------------------------------------
 */

static void
SetSamplers(mesa_shader_stage shader_type,     // IN
            D3D10DDI_HDEVICE hDevice,              // IN
            UINT Offset,                          // IN
            UINT NumSamplers,                       // IN
            const D3D10DDI_HSAMPLER *phSamplers)  // IN
{
   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;

   void **samplers = pDevice->samplers[shader_type];

   /* 采样器每阶段 16 个槽（SDK 头 d3d11.h 的 D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT）。 */
   static unsigned log_cnt = 0;
   NumSamplers = TessClampSlots(&log_cnt, "SetSamplers", shader_type, Offset,
                                NumSamplers,
                                d3d10umd_tessshader::MAX_SAMPLER_SLOTS);

   for (UINT i = 0; i < NumSamplers; i++) {
      samplers[Offset + i] = CastPipeSamplerState(phSamplers[i]);
   }

   pipe->bind_sampler_states(pipe, shader_type, 0, PIPE_MAX_SAMPLERS, samplers);
}


/*
 * ----------------------------------------------------------------------
 *
 * SetShaderResources --
 *
 *    Update the driver's currently shader resources.
 *
 * ----------------------------------------------------------------------
 */

static void
SetShaderResources(mesa_shader_stage shader_type,                  // IN
                   D3D10DDI_HDEVICE hDevice,                                   // IN
                   UINT Offset,                                                // IN
                   UINT NumViews,                                              // IN
                   const D3D10DDI_HSHADERRESOURCEVIEW *phShaderResourceViews)  // IN
{
   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;

   struct pipe_sampler_view **sampler_views = pDevice->sampler_views[shader_type];

   /* 资源视图每阶段 128 个槽（SDK 头 d3d11.h 的
    * D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT）。截断之前这里只有一条
    * "Offset + NumViews 不越过 128"的断言：发布构建里越界的起槽（截断后个数为
    * 0）与越界的个数都会写出绑定表。 */
   static unsigned log_cnt = 0;
   NumViews = TessClampSlots(&log_cnt, "SetShaderResources", shader_type, Offset,
                             NumViews, d3d10umd_tessshader::MAX_SRV_SLOTS);

   for (UINT i = 0; i < NumViews; i++) {
      struct pipe_sampler_view *sampler_view =
            CastPipeShaderResourceView(phShaderResourceViews[i]);
      if (Offset + i < PIPE_MAX_SHADER_SAMPLER_VIEWS) {
         sampler_views[Offset + i] = sampler_view;
      } else {
         if (sampler_view) {
            LOG_UNSUPPORTED(true);
            break;
         }
      }
   }

   /*
    * XXX: Now that the semantics are actually the same in gallium, should
    * probably think about not updating all always... It should just work.
    */
   pipe->set_sampler_views(pipe, shader_type, 0, PIPE_MAX_SHADER_SAMPLER_VIEWS,
                           0, sampler_views);
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateShaderSize --
 *
 *    The CalcPrivateShaderSize function determines the size of
 *    the user-mode display driver's private region of memory
 *    (that is, the size of internal driver structures, not the
 *    size of the resource video memory) for a shader.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateShaderSize(D3D10DDI_HDEVICE hDevice,                                  // IN
                      __in_ecount (pShaderCode[1]) const UINT *pShaderCode,      // IN
                      __in const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures)   // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频） */
   return sizeof(Shader);
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroyShader --
 *
 *    The DestroyShader function destroys the specified shader object.
 *    The shader object can be destoyed only if it is not currently
 *    bound to a display device.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DestroyShader(D3D10DDI_HDEVICE hDevice,   // IN
              D3D10DDI_HSHADER hShader)   // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   Shader *pShader = CastShader(hShader);

   /* VS 带着的"VS + 流输出"一起删（还绑着就先换成空 VS）；
    * 删掉的 so_only GS 不再留在设备上 */
   Device *pDevice = CastDevice(hDevice);
   if (pShader->type == MESA_SHADER_VERTEX && pShader->so_vs_handle) {
      if (pDevice->so_vs_bound == pShader->so_vs_handle) {
         pipe->bind_vs_state(pipe, pDevice->empty_vs);
         pDevice->so_vs_bound = NULL;
      }
      pipe->delete_vs_state(pipe, pShader->so_vs_handle);
      pShader->so_vs_handle = NULL;
   }
   /* 域着色器持有的"域 + 流输出"几何状态一起删除（还绑在几何槽上就先解绑） */
   if (pShader->type == MESA_SHADER_TESS_EVAL && pShader->so_ds_handle) {
      if (pDevice->so_gs_bound == pShader->so_ds_handle) {
         pipe->bind_gs_state(pipe, NULL);
         pDevice->so_gs_bound = NULL;
      }
      pipe->delete_gs_state(pipe, pShader->so_ds_handle);
      pShader->so_ds_handle = NULL;
   }
   if (pShader->so_only && pDevice->bound_so_gs == pShader) {
      pDevice->bound_so_gs = NULL;
   }
   /* 删的是记着的带代码 GS 时一并忘掉（几何阶段的计数器槽按它重绑） */
   if (pDevice->bound_gs == pShader) {
      pDevice->bound_gs = NULL;
   }
   /* 删的是记着的 VS 时一并忘掉。否则绑着 so_only GS 的下一次
    * 绘制里 ShaderResolveStreamOutVs 会拿已释放的 TGSI 去建"VS + 流输出"
    *（D3D10 的 Set* 不一定持有引用，运行时是否保证先解绑未查到） */
   if (pDevice->bound_vs == pShader) {
      pDevice->bound_vs = NULL;
   }
   /* 删的是绑着的计算着色器时一并忘掉，Dispatch 不会拿
    * 已释放的对象取 handle 与线程组大小。 */
   if (pDevice->bound_cs == pShader) {
      pDevice->bound_cs = NULL;
   }
   /* 像素着色器同理：换着色器时按它取映射表。 */
   if (pDevice->bound_ps == pShader) {
      pDevice->bound_ps = NULL;
   }
   /* 删的是绑着的外壳或域着色器时一并忘掉，绑着但
    * handle 已空的记录会让绘制的补丁检查拿已释放的对象。 */
   if (pDevice->bound_hs == pShader) {
      pDevice->bound_hs = NULL;
   }
   if (pDevice->bound_ds == pShader) {
      pDevice->bound_ds = NULL;
   }

   if (pShader->handle) {
      switch (pShader->type) {
      case MESA_SHADER_FRAGMENT:
         pipe->delete_fs_state(pipe, pShader->handle);
         break;
      case MESA_SHADER_VERTEX:
         pipe->delete_vs_state(pipe, pShader->handle);
         break;
      case MESA_SHADER_GEOMETRY:
         pipe->delete_gs_state(pipe, pShader->handle);
         break;
      case MESA_SHADER_COMPUTE:
         /* 计算着色器的 pipe 状态由 Compute.cpp 建，没有
          * Tokens 之外的附属对象，直接删。 */
         pipe->delete_compute_state(pipe, pShader->handle);
         break;
      case MESA_SHADER_TESS_CTRL:
      case MESA_SHADER_TESS_EVAL:
         /* 外壳与域走 pipe 的两个阶段入口，按阶段删。
          * 建出来才有 handle（屏没有这两个阶段时创建被拒，handle 为空，
          * 不走这里）。 */
         if (pShader->type == MESA_SHADER_TESS_CTRL)
            pipe->delete_tcs_state(pipe, pShader->handle);
         else
            pipe->delete_tes_state(pipe, pShader->handle);
         break;
      default:
         assert(0);
      }
   }

   if (pShader->state.tokens) {
      ureg_free_tokens(pShader->state.tokens);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateSamplerSize --
 *
 *    The CalcPrivateSamplerSize function determines the size of the
 *    user-mode display driver's private region of memory (that is,
 *    the size of internal driver structures, not the size of the
 *    resource video memory) for a sampler.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateSamplerSize(D3D10DDI_HDEVICE hDevice,                        // IN
                       __in const D3D10_DDI_SAMPLER_DESC *pSamplerDesc) // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频） */
   return sizeof(SamplerState);
}


static uint
translate_address_mode(D3D10_DDI_TEXTURE_ADDRESS_MODE AddressMode)
{
   switch (AddressMode) {
   case D3D10_DDI_TEXTURE_ADDRESS_WRAP:
      return PIPE_TEX_WRAP_REPEAT;
   case D3D10_DDI_TEXTURE_ADDRESS_MIRROR:
      return PIPE_TEX_WRAP_MIRROR_REPEAT;
   case D3D10_DDI_TEXTURE_ADDRESS_CLAMP:
      return PIPE_TEX_WRAP_CLAMP_TO_EDGE;
   case D3D10_DDI_TEXTURE_ADDRESS_BORDER:
      return PIPE_TEX_WRAP_CLAMP_TO_BORDER;
   case D3D10_DDI_TEXTURE_ADDRESS_MIRRORONCE:
      return PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE;
   default:
      assert(0);
      return PIPE_TEX_WRAP_REPEAT;
   }
}

static uint
translate_comparison(D3D10_DDI_COMPARISON_FUNC Func)
{
   switch (Func) {
   case D3D10_DDI_COMPARISON_NEVER:
      return PIPE_FUNC_NEVER;
   case D3D10_DDI_COMPARISON_LESS:
      return PIPE_FUNC_LESS;
   case D3D10_DDI_COMPARISON_EQUAL:
      return PIPE_FUNC_EQUAL;
   case D3D10_DDI_COMPARISON_LESS_EQUAL:
      return PIPE_FUNC_LEQUAL;
   case D3D10_DDI_COMPARISON_GREATER:
      return PIPE_FUNC_GREATER;
   case D3D10_DDI_COMPARISON_NOT_EQUAL:
      return PIPE_FUNC_NOTEQUAL;
   case D3D10_DDI_COMPARISON_GREATER_EQUAL:
      return PIPE_FUNC_GEQUAL;
   case D3D10_DDI_COMPARISON_ALWAYS:
      return PIPE_FUNC_ALWAYS;
   default:
      assert(0);
      return PIPE_FUNC_ALWAYS;
   }
}

static uint
translate_filter(D3D10_DDI_FILTER_TYPE Filter)
{
   switch (Filter) {
   case D3D10_DDI_FILTER_TYPE_POINT:
      return PIPE_TEX_FILTER_NEAREST;
   case D3D10_DDI_FILTER_TYPE_LINEAR:
      return PIPE_TEX_FILTER_LINEAR;
   default:
      assert(0);
      return PIPE_TEX_FILTER_NEAREST;
   }
}

static uint
translate_min_filter(D3D10_DDI_FILTER Filter)
{
   return translate_filter(D3D10_DDI_DECODE_MIN_FILTER(Filter));
}

static uint
translate_mag_filter(D3D10_DDI_FILTER Filter)
{
   return translate_filter(D3D10_DDI_DECODE_MAG_FILTER(Filter));
}

/* Gallium uses a different enum for mipfilters, to accomodate the GL
 * MIPFILTER_NONE mode.
 */
static uint
translate_mip_filter(D3D10_DDI_FILTER Filter)
{
   switch (D3D10_DDI_DECODE_MIP_FILTER(Filter)) {
   case D3D10_DDI_FILTER_TYPE_POINT:
      return PIPE_TEX_MIPFILTER_NEAREST;
   case D3D10_DDI_FILTER_TYPE_LINEAR:
      return PIPE_TEX_MIPFILTER_LINEAR;
   default:
      assert(0);
      return PIPE_TEX_MIPFILTER_NEAREST;
   }
}

/*
 * ----------------------------------------------------------------------
 *
 * CreateSampler --
 *
 *    The CreateSampler function creates a sampler.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CreateSampler(D3D10DDI_HDEVICE hDevice,                        // IN
              __in const D3D10_DDI_SAMPLER_DESC *pSamplerDesc, // IN
              D3D10DDI_HSAMPLER hSampler,                      // IN
              D3D10DDI_HRTSAMPLER hRTSampler)                  // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   SamplerState *pSamplerState = CastSamplerState(hSampler);

   struct pipe_sampler_state state;

   memset(&state, 0, sizeof state);

   /* d3d10 has seamless cube filtering always enabled */
   state.seamless_cube_map = 1;

   /* Wrapping modes. */
   state.wrap_s = translate_address_mode(pSamplerDesc->AddressU);
   state.wrap_t = translate_address_mode(pSamplerDesc->AddressV);
   state.wrap_r = translate_address_mode(pSamplerDesc->AddressW);

   /* Filtering */
   state.min_img_filter = translate_min_filter(pSamplerDesc->Filter);
   state.mag_img_filter = translate_mag_filter(pSamplerDesc->Filter);
   state.min_mip_filter = translate_mip_filter(pSamplerDesc->Filter);

   if (D3D10_DDI_DECODE_IS_ANISOTROPIC_FILTER(pSamplerDesc->Filter)) {
      state.max_anisotropy = pSamplerDesc->MaxAnisotropy;
   }

   /* XXX: Handle the following bit.
    */
   LOG_UNSUPPORTED(D3D10_DDI_DECODE_IS_TEXT_1BIT_FILTER(pSamplerDesc->Filter));

   /* Comparison. */
   if (D3D10_DDI_DECODE_IS_COMPARISON_FILTER(pSamplerDesc->Filter)) {
      state.compare_mode = PIPE_TEX_COMPARE_R_TO_TEXTURE;
      state.compare_func = translate_comparison(pSamplerDesc->ComparisonFunc);
   }

   /* Level of detail. */
   state.lod_bias = pSamplerDesc->MipLODBias;
   state.min_lod = pSamplerDesc->MinLOD;
   state.max_lod = pSamplerDesc->MaxLOD;

   /* Border color. */
   state.border_color.f[0] = pSamplerDesc->BorderColor[0];
   state.border_color.f[1] = pSamplerDesc->BorderColor[1];
   state.border_color.f[2] = pSamplerDesc->BorderColor[2];
   state.border_color.f[3] = pSamplerDesc->BorderColor[3];

   pSamplerState->handle = pipe->create_sampler_state(pipe, &state);
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroySampler --
 *
 *    The DestroySampler function destroys the specified sampler object.
 *    The sampler object can be destoyed only if it is not currently
 *    bound to a display device.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DestroySampler(D3D10DDI_HDEVICE hDevice,     // IN
               D3D10DDI_HSAMPLER hSampler)   // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   SamplerState *pSamplerState = CastSamplerState(hSampler);

   pipe->delete_sampler_state(pipe, pSamplerState->handle);
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateVertexShader --
 *
 *    The CreateVertexShader function creates a vertex shader.
 *
 * ----------------------------------------------------------------------
 */

extern "C" const char *tgsi_to_nir_last_error(void);

/*
 * 建着色器失败的统一出口（各阶段含计算着色器都经这里）：翻译、tgsi_to_nir、
 * 建 pipe 状态任一步失败，或建入口在翻译前拒绝输入。
 *
 * 建入口返回 VOID，错误经 pfnSetErrorCb 交给运行时 [SDK: um/d3d10umddi.h:
 * 1545-1551]。错误码一律 E_OUTOFMEMORY：建着色器入口只允许 E_OUTOFMEMORY 与
 * D3DDDIERR_DEVICEREMOVED，其它值运行时按致命错误移除设备（共用事实见
 * rk3588gpu-win/docs/external/d3d-runtime/README.md 的"建对象入口的错误码"）。报告错误之后
 * 运行时认定句柄无效，不再绑定、也不再调 DestroyShader；对象仍留成空着色器
 * （没有令牌、没有句柄），与 ShaderObjectInit 的口径一致。
 *
 * reason 为 NULL 时按失败发生的位置取原因：已有令牌说明 pipe 驱动
 *（tgsi_to_nir）拒收，取 tgsi_to_nir_last_error；否则取翻译层记下的
 * dx10_shader_fatal_reason。日志一行写对象句柄、阶段、字节码哈希（与转储
 * 文件对照）、字数与原因；前 8 次每次都写，之后每 64 次写一次。
 */
void
ShaderCreateFailed(D3D10DDI_HDEVICE hDevice, Shader *pShader,
                   const char *stage, const UINT *pCode, const char *reason)
{
   static unsigned fail_cnt = 0;

   if (pShader->state.tokens) {
      if (!reason) {
         reason = tgsi_to_nir_last_error();
         dx10_shader_dump_failure(__func__, __LINE__,
                                  reason ? reason : "create_*_state failed");
      }
      ureg_free_tokens(pShader->state.tokens);
      pShader->state.tokens = NULL;
   } else if (!reason) {
      reason = dx10_shader_fatal_reason();
   }
   pShader->handle = NULL;

   unsigned n = ++fail_cnt;
   if (n <= 8 || (n % 64) == 0) {
      unsigned h = 2166136261u;
      unsigned dwords = pCode ? pCode[1] : 0;
      for (unsigned i = 0; i < dwords && i < 16384; i++)
         h = (h ^ pCode[i]) * 16777619u;
      DebugPrintf("shader create failed #%u: hShader=%p stage=%s hash=%08x "
                  "dwords=%u reason=%s -> SetError(E_OUTOFMEMORY)\n",
                  n, (void *)pShader, stage, h, dwords,
                  reason ? reason : "unknown");
   }

   SetError(hDevice, E_OUTOFMEMORY);
}

/* 建入口在翻译之前拒绝输入（程序类型、屏的阶段能力、签名、流输出声明）：
 * 原因按 printf 格式拼好，作为本线程的第一条失败原因记下（同时写失败行并
 * 按转储开关转储字节码），再走 ShaderCreateFailed。原因带字段与取值。 */
static void
ShaderCreateReject(D3D10DDI_HDEVICE hDevice, Shader *pShader,
                   const char *stage_name, const UINT *pCode,
                   const char *fmt, ...)
{
   char reason[224];
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(reason, sizeof reason, fmt, ap);
   va_end(ap);

   dx10_shader_fatal_reset();
   dx10_shader_fatal(__func__, __LINE__, reason);
   ShaderCreateFailed(hDevice, pShader, stage_name, pCode, reason);
}

/* 图形阶段的建后收尾：翻译元数据记到对象上，按对象的阶段建 pipe 状态
 *（ShaderCreatePipeState，带寄存器另写份的掩码），失败走统一出口。翻译失败
 *（没有令牌）时不交给驱动：空令牌交给 tgsi_to_nir 或软件屏的 draw 模块会解引用
 * 空指针。返回 true 表示建成。 */
static bool
ShaderCreateFinish(D3D10DDI_HDEVICE hDevice, Shader *pShader,
                   const char *stage_name, const UINT *pCode,
                   const struct Shader_tgsi_info *info)
{
   ShaderStoreTranslationInfo(pShader, info);
   if (pShader->state.tokens)
      pShader->handle = ShaderCreatePipeState(
         CastDevice(hDevice), (mesa_shader_stage)pShader->type, &pShader->state,
         pShader->register_mirrors);
   if (!pShader->handle) {
      ShaderCreateFailed(hDevice, pShader, stage_name, pCode, NULL);
      return false;
   }
   return true;
}

/*
 * 真实的几何着色器被驱动接受时，写一行入口日志（panfrost 仅在 RK_GS=1 时
 * 接受，softpipe 总是接受）。前 8 个几何着色器各写一行，之后每 64 个写一次；
 * 哈希与 "shader create failed" 行相同，便于对照转储。逐程序的编译结果由
 * panfrost 自己输出到 stderr。
 */
static void
ShaderGsCreated(const char *stage, const UINT *pCode, unsigned so_outputs)
{
   static unsigned ok_cnt = 0;
   unsigned n = ++ok_cnt;

   if (n <= 8 || (n % 64) == 0) {
      unsigned h = 2166136261u;
      unsigned dwords = pCode ? pCode[1] : 0;
      for (unsigned i = 0; i < dwords && i < 16384; i++)
         h = (h ^ pCode[i]) * 16777619u;
      DebugPrintf("geometry shader created #%u: stage=%s hash=%08x dwords=%u "
                  "stream_outputs=%u\n", n, stage, h, dwords, so_outputs);
   }
}


/* 多流的执行（按流写各自的流
 * 输出缓冲、各流分别截断、索引布局的流号位）在 panfrost 一侧实现：SM5 的
 * 翻译把流号带进 EMIT / ENDPRIM（rk3588gpu-win/docs/d3d11/sm5/gs5/design.md），tgsi_to_nir
 * 落成 stream_id，poly 的几何着色器改写按流计数、rast 只留 RasterizedStream
 * 的顶点（pan_gs.c）。流号的范围（0～3）由翻译层核，
 * 越界在翻译时报错并写取值。
 *
 * 实例数（dcl_gs_instance_count）翻成 GS_INVOCATIONS 属性，由驱动拆实例。 */


void APIENTRY
CreateVertexShader(D3D10DDI_HDEVICE hDevice,                                  // IN
                   __in_ecount (pShaderCode[1]) const UINT *pCode,            // IN
                   D3D10DDI_HSHADER hShader,                                  // IN
                   D3D10DDI_HRTSHADER hRTShader,                              // IN
                   __in const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures)   // IN
{
   LOG_ENTRYPOINT();
   Dx10ShaderDumpScope dump_scope(pCode, "vertex");

   Shader *pShader = CastShader(hShader);

   ShaderObjectInit(pShader, MESA_SHADER_VERTEX);

   struct Shader_tgsi_info info;
   pShader->state.tokens = Shader_tgsi_translate_sig(pCode,
                                                     pShader->output_mapping,
                                                     pSignatures, &info);
   ShaderCreateFinish(hDevice, pShader, "vertex", pCode, &info);
}


/*
 * ----------------------------------------------------------------------
 *
 * VsSetShader --
 *
 *    The VsSetShader function sets the vertex shader code so that all
 *    of the subsequent drawing operations use that code.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
VsSetShader(D3D10DDI_HDEVICE hDevice,  // IN
            D3D10DDI_HSHADER hShader)  // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;
   Shader *pShader = CastShader(hShader);
   void *state = CastPipeShader(hShader);

   pDevice->bound_vs = pShader;
   if (!state) {
      state = pDevice->empty_vs;
   }

   RasterCbForShader(pDevice, pShader, MESA_SHADER_VERTEX);
   pipe->bind_vs_state(pipe, state);
   /* 绑的是普通 VS；绑着 so_only GS 时下一次绘制再换成"VS + 流输出" */
   pDevice->so_vs_bound = NULL;
   /* 换着色器时按新表的槽号重绑顶点阶段的计数缓冲 */
   UavBindCounterSlots(pDevice, MESA_SHADER_VERTEX, pShader);
}


/*
 * ----------------------------------------------------------------------
 *
 * VsSetShaderResources --
 *
 *    The VsSetShaderResources function sets resources for a
 *    vertex shader.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
VsSetShaderResources(D3D10DDI_HDEVICE hDevice,                                   // IN
                     UINT Offset,                                                // IN
                     UINT NumViews,                                              // IN
                     __in_ecount (NumViews)
                     const D3D10DDI_HSHADERRESOURCEVIEW *phShaderResourceViews)  // IN
{
   LOG_ENTRYPOINT();

   SetShaderResources(MESA_SHADER_VERTEX, hDevice, Offset, NumViews, phShaderResourceViews);

}


/*
 * ----------------------------------------------------------------------
 *
 * VsSetConstantBuffers --
 *
 *    The VsSetConstantBuffers function sets constant buffers
 *    for a vertex shader.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
VsSetConstantBuffers(D3D10DDI_HDEVICE hDevice,                                      // IN
                     UINT StartBuffer,                                              // IN
                     UINT NumBuffers,                                               // IN
                     __in_ecount (NumBuffers) const D3D10DDI_HRESOURCE *phBuffers)  // IN
{
   LOG_ENTRYPOINT();

   SetConstantBuffers(MESA_SHADER_VERTEX,
                      hDevice, StartBuffer, NumBuffers, phBuffers);
}


/*
 * ----------------------------------------------------------------------
 *
 * VsSetSamplers --
 *
 *    The VsSetSamplers function sets samplers for a vertex shader.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
VsSetSamplers(D3D10DDI_HDEVICE hDevice,                                       // IN
              UINT Offset,                                                    // IN
              UINT NumSamplers,                                               // IN
              __in_ecount (NumSamplers) const D3D10DDI_HSAMPLER *phSamplers)  // IN
{
   LOG_ENTRYPOINT();

   SetSamplers(MESA_SHADER_VERTEX, hDevice, Offset, NumSamplers, phSamplers);

}


/*
 * ----------------------------------------------------------------------
 *
 * CreateGeometryShader --
 *
 *    The CreateGeometryShader function creates a geometry shader.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CreateGeometryShader(D3D10DDI_HDEVICE hDevice,                                // IN
                     __in_ecount (pShaderCode[1]) const UINT *pShaderCode,    // IN
                     D3D10DDI_HSHADER hShader,                                // IN
                     D3D10DDI_HRTSHADER hRTShader,                            // IN
                     __in const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures) // IN
{
   LOG_ENTRYPOINT();
   Dx10ShaderDumpScope dump_scope(pShaderCode, "geometry");

   struct pipe_context *pipe = CastPipeContext(hDevice);
   Shader *pShader = CastShader(hShader);

   ShaderObjectInit(pShader, MESA_SHADER_GEOMETRY);

   /* 屏没有几何阶段（panfrost 在 RK_GS=0 时不填 gs_state 钩子）：不翻译，
    * 拒绝并写原因。 */
   if (!pipe->create_gs_state) {
      ShaderCreateReject(hDevice, pShader, "geometry", pShaderCode,
                         "geometry shader not supported by this driver");
      return;
   }

   /* 签名给出输入与输出两侧的裁剪与剔除距离排布。 */
   struct Shader_tgsi_info info;
   pShader->state.tokens = Shader_tgsi_translate_sig(pShaderCode,
                                                     pShader->output_mapping,
                                                     pSignatures, &info);
   if (ShaderCreateFinish(hDevice, pShader, "geometry", pShaderCode, &info))
      ShaderGsCreated("geometry", pShaderCode, 0);
}


/*
 * ----------------------------------------------------------------------
 *
 * GsSetShader --
 *
 *    The GsSetShader function sets the geometry shader code so that
 *    all of the subsequent drawing operations use that code.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
GsSetShader(D3D10DDI_HDEVICE hDevice,  // IN
            D3D10DDI_HSHADER hShader)  // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = CastPipeContext(hDevice);
   void *state = CastPipeShader(hShader);
   Shader *pShader = CastShader(hShader);

   /* so_only GS（不带 GS 的流输出）不进 pipe 的 GS 阶段：记下来，绘制时挂到作为来源的
    * 那一级上（ShaderResolveStreamOutVs：VS，或绑着域着色器时的"域 + 流输出"）；
    * pipe 上原有的 GS 解绑。其它 GS（含 NULL）仍按下面处理。 */
   pDevice->bound_so_gs = (pShader && pShader->so_only) ? pShader : NULL;
   /* 几何槽上是 ShaderResolveStreamOutVs 绑的"域 + 流输出"时先解绑：下面的分支不一定
    * 都改绑几何槽（创建失败的空 GS 那一支不绑）。仍以域为来源时，下一次绘制重新绑上。
    * so_gs_bound 非空说明 bind_gs_state 存在（仅经它才能绑上）。 */
   if (pDevice->so_gs_bound) {
      pipe->bind_gs_state(pipe, NULL);
      pDevice->so_gs_bound = NULL;
   }
   if (pDevice->bound_so_gs) {
      pDevice->bound_gs = NULL;
      if (pipe->bind_gs_state) {
         pipe->bind_gs_state(pipe, NULL);
      }
      UavBindCounterSlots(pDevice, MESA_SHADER_GEOMETRY, NULL);
      return;
   }

   /* 屏没有几何阶段（bind_gs_state 为 NULL）时忽略绑定。
    * d3d11probe（clear + staging 读回）不走 GS。 */
   if (!pipe->bind_gs_state) {
      DebugPrintf("%s: no geometry shader support, ignoring\n", __func__);
      UavBindCounterSlots(pDevice, MESA_SHADER_GEOMETRY, NULL);
      return;
   }

   /* 没有令牌的对象（建对象失败后留下的空着色器，见 ShaderObjectInit）与 NULL 同路：
    * 几何槽绑空，前一个几何着色器不留在管线上。 */
   Shader *gs = (pShader && pShader->state.tokens) ? pShader : NULL;

   /* 带代码的 GS 记在设备上（空 GS 与 NULL 绑定一并清掉） */
   pDevice->bound_gs = gs;
   RasterCbForShader(pDevice, gs, MESA_SHADER_GEOMETRY);
   pipe->bind_gs_state(pipe, gs ? state : NULL);
   /* 换着色器时按新表的槽号重绑几何阶段的计数缓冲 */
   UavBindCounterSlots(pDevice, MESA_SHADER_GEOMETRY, gs);
}


/*
 * ----------------------------------------------------------------------
 *
 * GsSetShaderResources --
 *
 *    The GsSetShaderResources function sets resources for a
 *    geometry shader.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
GsSetShaderResources(D3D10DDI_HDEVICE hDevice,                                   // IN
                     UINT Offset,                                                // IN
                     UINT NumViews,                                              // IN
                     __in_ecount (NumViews)
                     const D3D10DDI_HSHADERRESOURCEVIEW *phShaderResourceViews)  // IN
{
   LOG_ENTRYPOINT();

   SetShaderResources(MESA_SHADER_GEOMETRY, hDevice, Offset, NumViews, phShaderResourceViews);
}


/*
 * ----------------------------------------------------------------------
 *
 * GsSetConstantBuffers --
 *
 *    The GsSetConstantBuffers function sets constant buffers for
 *    a geometry shader.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
GsSetConstantBuffers(D3D10DDI_HDEVICE hDevice,                                      // IN
                     UINT StartBuffer,                                              // IN
                     UINT NumBuffers,                                               // IN
                     __in_ecount (NumBuffers) const D3D10DDI_HRESOURCE *phBuffers)  // IN
{
   LOG_ENTRYPOINT();

   SetConstantBuffers(MESA_SHADER_GEOMETRY,
                      hDevice, StartBuffer, NumBuffers, phBuffers);
}


/*
 * ----------------------------------------------------------------------
 *
 * GsSetSamplers --
 *
 *    The GsSetSamplers function sets samplers for a geometry shader.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
GsSetSamplers(D3D10DDI_HDEVICE hDevice,                                       // IN
              UINT Offset,                                                    // IN
              UINT NumSamplers,                                               // IN
              __in_ecount (NumSamplers) const D3D10DDI_HSAMPLER *phSamplers)  // IN
{
   LOG_ENTRYPOINT();

   SetSamplers(MESA_SHADER_GEOMETRY, hDevice, Offset, NumSamplers, phSamplers);
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateGeometryShaderWithStreamOutput --
 *
 *    The CalcPrivateGeometryShaderWithStreamOutput function determines
 *    the size of the user-mode display driver's private region of memory
 *    (that is, the size of internal driver structures, not the size of
 *    the resource video memory) for a geometry shader with stream output.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateGeometryShaderWithStreamOutput(
   D3D10DDI_HDEVICE hDevice,                                                                             // IN
   __in const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *pCreateGeometryShaderWithStreamOutput,   // IN
   __in const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures)                                              // IN
{
   LOG_ENTRYPOINT();
   return sizeof(Shader);
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateGeometryShaderWithStreamOutput --
 *
 *    The CreateGeometryShaderWithStreamOutput function creates a
 *    geometry shader with stream output.
 *
 * ----------------------------------------------------------------------
 */

/* 11.0 与 10.x 共用的建"带流输出的几何着色器"。10.x 路径（CreateGeometryShaderWithStreamOutput）
 * 的声明只有流 0、一个总步长（entry_streams / strides_dwords 都是 NULL）；
 * 11.0 路径（CreateGeometryShaderWithStreamOutput11_1）的声明带每条的流号
 *（entry_streams[i].stream，GsStreamPolicy.h 的 DeclEntry 数组，这里只读
 * stream 成员）、每缓冲的步长（strides_dwords[k]，dword）与
 * RasterizedStream（rasterized_stream，record_rasterized 为真时记到 panfrost 的
 * CSO 上）。声明本身的形状判定（流号、同缓冲单流、RasterizedStream、步长）在
 * 11.x 入口里由 GsStreamPolicy.h 先做完，这里只收。signatures 是入口收到的输入
 * 输出签名（11.x 已转成 10.x 形状），裁剪与剔除距离的排布按它求，同一个几何
 * 着色器经带与不带流输出的入口排布相同。 */
static void
ShaderCreateGeometryShaderWithStreamOutputCommon(
   D3D10DDI_HDEVICE hDevice,                                                                        // IN
   __in_ecount (pShaderCode[1]) const UINT *pShaderCode,                                            // IN
   D3D10DDI_HSHADER hShader,                                                                        // IN
   D3D10DDI_HRTSHADER hRTShader,                                                                    // IN
   __in_ecount (NumEntries) const D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *pOutputStreamDecl,   // IN
   unsigned NumEntries,                                                                             // IN
   UINT StreamOutputStrideInBytes,                                                                  // IN
   const d3d10umd_gsstream::DeclEntry *entry_streams,   /* 11.x：每条的流号；10.x 传 NULL（全流 0） */   // IN
   const unsigned *strides_dwords,      /* 11.x：每缓冲的步长；10.x 传 NULL */          // IN
   unsigned num_strides,                                                                // IN
   bool record_rasterized,                                                              // IN
   unsigned rasterized_stream,                                                          // IN
   const D3D10DDIARG_STAGE_IO_SIGNATURES *signatures)   /* 输入输出签名；NULL 时按声明 */  // IN
{
   LOG_ENTRYPOINT();
   Dx10ShaderDumpScope dump_scope(pShaderCode, "geometry");

   struct pipe_context *pipe = CastPipeContext(hDevice);
   Shader *pShader = CastShader(hShader);
   int total_components[PIPE_MAX_SO_BUFFERS] = {0};
   unsigned num_holes = 0;
   bool all_slot_zero = true;

   ShaderObjectInit(pShader, MESA_SHADER_GEOMETRY);

   /* 不带几何着色器的流输出（so_only）：字节码为空，或是顶点、域着色器的字节码
    *（D3D 语义是几何阶段直通，流输出写几何阶段之前最后一级的输出）。不翻译、不建
    * pipe 几何状态，只留声明（寄存器号是 D3D 的）；来源阶段只在绘制时按绑定决定一处
    *（ShaderResolveStreamOutVs，判定在 TessShaderPolicy.h 的 SoPassthroughFeed），
    * 任何驱动都走这条。几何着色器字节码仍然翻译；其余程序类型拒绝。分类在
    * TessShaderPolicy.h 的 CheckSoProgramType（纯逻辑，两个入口共用，单测逐值核）。 */
   const UINT *code = pShaderCode;
   const d3d10umd_tessshader::SoProgramVerdict so_prog =
      d3d10umd_tessshader::CheckSoProgramType(
         code != NULL,
         code ? DECODE_D3D10_SB_TOKENIZED_PROGRAM_TYPE(code[0]) : 0u);
   const bool so_only = so_prog.so_only;

   if (so_prog.kind == d3d10umd_tessshader::SO_PROGRAM_REJECT) {
      ShaderCreateReject(hDevice, pShader, "geometry-so", pShaderCode,
                         "stream output object: bytecode program type %u is "
                         "not a geometry, vertex or domain shader",
                         so_prog.type);
      return;
   }

   /* 屏没有几何阶段：带代码的几何着色器无法创建（同 CreateGeometryShader）。 */
   if (!so_only && !pipe->create_gs_state) {
      ShaderCreateReject(hDevice, pShader, "geometry-so", pShaderCode,
                         "geometry shader / stream output not supported by "
                         "this driver");
      return;
   }

   /* 声明的缓冲槽号先于作下标核（空洞条目同样按槽累计分量，一并核），非空洞
    * 条目数按 gallium 的 pipe_stream_output_info 容量核：空洞不占输出，不计入。 */
   unsigned num_outputs = 0;
   for (unsigned i = 0; i < NumEntries; ++i) {
      if (pOutputStreamDecl[i].OutputSlot >= PIPE_MAX_SO_BUFFERS) {
         ShaderCreateReject(hDevice, pShader, "geometry-so", pShaderCode,
                            "stream output entry %u OutputSlot=%u (slots "
                            "0..%u)", i, pOutputStreamDecl[i].OutputSlot,
                            PIPE_MAX_SO_BUFFERS - 1u);
         return;
      }
      if (pOutputStreamDecl[i].RegisterIndex != 0xffffffff)
         ++num_outputs;
   }
   if (num_outputs > PIPE_MAX_SO_OUTPUTS) {
      ShaderCreateReject(hDevice, pShader, "geometry-so", pShaderCode,
                         "stream output declaration has %u entries that are "
                         "not holes (of %u entries; driver max %u)",
                         num_outputs, NumEntries, (unsigned)PIPE_MAX_SO_OUTPUTS);
      return;
   }

   /* 计数器映射表等翻译元数据在建后收尾（ShaderCreateFinish）记到 Shader 上。
    * so_only（没有自己的程序）不翻译，对象保持 ShaderObjectInit 的"未翻译"取值
    *（计数器未用）。带代码的对象翻译失败时在换算声明
    * 之前出口：映射表是空的，换算只会报出误导的"寄存器未声明"。 */
   struct Shader_tgsi_info info;
   if (!so_only) {
      pShader->state.tokens = Shader_tgsi_translate_sig(pShaderCode,
                                                        pShader->output_mapping,
                                                        signatures, &info);
      if (!pShader->state.tokens) {
         ShaderCreateFailed(hDevice, pShader, "geometry-so", pShaderCode, NULL);
         return;
      }
   }
   for (unsigned i = 0; i < NumEntries; ++i) {
      CONST D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY* decl =
            &pOutputStreamDecl[i];
      BYTE RegisterMask = decl->RegisterMask;
      unsigned start_component = 0;
      unsigned num_components = 0;
      if (RegisterMask) {
         while ((RegisterMask & 1) == 0) {
            ++start_component;
            RegisterMask >>= 1;
         }
         while (RegisterMask) {
            ++num_components;
            RegisterMask >>= 1;
         }
         assert(start_component < 4);
         assert(1 <= num_components && num_components <= 4);
         LOG_UNSUPPORTED(((1 << num_components) - 1) << start_component !=
                         decl->RegisterMask);
      }

      if (decl->RegisterIndex == 0xffffffff) {
         ++num_holes;
      } else {
         unsigned idx = i - num_holes;
         /* so_only 对象没有自己的程序，寄存器号保持 D3D 的号，绘制时按来源
          * 阶段的映射表换算。带代码的对象读了着色器没声明的输出寄存器时拒绝：
          * 原样交出 D3D 号会落到错误的 TGSI 输出上。 */
         unsigned reg = decl->RegisterIndex;
         if (!so_only && !ShaderLookupOutput(pShader, decl->RegisterIndex, &reg)) {
            ShaderCreateReject(hDevice, pShader, "geometry-so", pShaderCode,
                               "stream output entry %u reads output register "
                               "%u, which the shader does not declare",
                               i, decl->RegisterIndex);
            return;
         }
         pShader->state.stream_output.output[idx].start_component =
            start_component;
         pShader->state.stream_output.output[idx].num_components =
            num_components;
         pShader->state.stream_output.output[idx].output_buffer =
            decl->OutputSlot;
         pShader->state.stream_output.output[idx].register_index = reg;
         pShader->state.stream_output.output[idx].dst_offset =
            total_components[decl->OutputSlot];
         /* 11.x 的声明带流号（pipe_stream_output 的 2 位
          * stream 字段）；10.x 全是流 0。下游（panfrost 的 xfb_info 转换、
          * poly 的按流写缓冲）从这里取每条声明属于哪个流。 */
         pShader->state.stream_output.output[idx].stream =
            entry_streams ? entry_streams[i].stream : 0;
         if (decl->OutputSlot != 0)
            all_slot_zero = false;
      }
      total_components[decl->OutputSlot] += num_components;
   }
   pShader->state.stream_output.num_outputs = NumEntries - num_holes;
   for (unsigned i = 0; i < PIPE_MAX_SO_BUFFERS; ++i) {
      /* stream_output.stride[i] is in dwords */
      if (strides_dwords) {
         /* 11.x 的 BufferStridesInBytes 按缓冲给步长，
          * 运行时规则就是它，不再按槽的分量数算；没给到的缓冲没有声明，置 0 */
         pShader->state.stream_output.stride[i] =
            (i < num_strides) ? strides_dwords[i] : 0;
      } else if (all_slot_zero) {
         pShader->state.stream_output.stride[i] =
            StreamOutputStrideInBytes / sizeof(float);
      } else {
         pShader->state.stream_output.stride[i] = total_components[i];
      }
   }

   if (so_only) {
      static unsigned log_cnt;
      pShader->so_only = true;
      pShader->so_serial = ShaderNextSoSerial();
      /* 绘制时记到来源阶段的流输出变体上（CreateStreamOutVariant，顶点与域两种来源
       * 同一处）；10.x 入口没有这个声明，记 0 即流 0 */
      pShader->so_rasterized_stream = record_rasterized ? rasterized_stream : 0u;
      unsigned n = ++log_cnt;
      if (n <= 8 || (n % 64) == 0) {
         DebugPrintf("stream output #%u: GS-less SO decl %u (shader code: %s, "
                     "%u entries, %u outputs, stride %u B, rasterized stream "
                     "0x%x) -> attached at draw time to the bound domain "
                     "shader, else to the bound VS\n",
                     n, pShader->so_serial,
                     !code ? "none"
                     : so_prog.type == d3d10umd_tessshader::PROGRAM_DOMAIN
                        ? "ds bytecode" : "vs bytecode",
                     NumEntries, pShader->state.stream_output.num_outputs,
                     StreamOutputStrideInBytes, pShader->so_rasterized_stream);
      }
      return;
   }

   /* 元数据已在翻译后记下，这里只建状态（ShaderCreateFinish 再记一遍同值）。 */
   if (!ShaderCreateFinish(hDevice, pShader, "geometry-so", pShaderCode, &info))
      return;
   ShaderGsCreated("geometry-so", pShaderCode,
                   pShader->state.stream_output.num_outputs);

#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   /* RasterizedStream 记到 panfrost 的 CSO 上（多流的 rast
    * 程序按它只留这条流的顶点，~0u 全不光栅化）。10.x 没有这个声明（全流 0，
    * 缺省值就是 0），只有 11.x 的入口记。panfrost 的 CSO 是建 GS 状态的返回值，
    * 建失败（handle 为空）时没有对象可记。 */
   if (record_rasterized && pShader->handle &&
       ShaderOnPanfrost(CastDevice(hDevice))) {
      panfrost_gs_set_rasterized_stream(
         reinterpret_cast<struct panfrost_uncompiled_shader *>(pShader->handle),
         rasterized_stream);
   }
#endif
}

void APIENTRY
CreateGeometryShaderWithStreamOutput(
   D3D10DDI_HDEVICE hDevice,                                                                             // IN
   __in const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *pData,   // IN
   D3D10DDI_HSHADER hShader,                                                                             // IN
   D3D10DDI_HRTSHADER hRTShader,                                                                         // IN
   __in const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures)                                              // IN
{
   ShaderCreateGeometryShaderWithStreamOutputCommon(hDevice, pData->pShaderCode,
                                                    hShader, hRTShader,
                                                    pData->pOutputStreamDecl,
                                                    pData->NumEntries,
                                                    pData->StreamOutputStrideInBytes,
                                                    NULL, NULL, 0, false, 0,
                                                    pSignatures);
}


/*
 * ----------------------------------------------------------------------
 *
 * SoSetTargets --
 *
 *    The SoSetTargets function sets stream output target resources.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
SoSetTargets(D3D10DDI_HDEVICE hDevice,                                     // IN
             UINT SOTargets,                                               // IN
             UINT ClearTargets,                                            // IN
             __in_ecount (SOTargets) const D3D10DDI_HRESOURCE *phResource, // IN
             __in_ecount (SOTargets) const UINT *pOffsets)                 // IN
{
   unsigned i;

   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;

   /* 个数按流输出槽上限（SDK 头 d3d11.h 的 D3D11_SO_BUFFER_SLOT_COUNT 4，
    * 与 PIPE_MAX_SO_BUFFERS 同值）截断：两步的判定在 TessShaderPolicy.h 的
    * CheckSoTargets（单测逐值核），先绑 SOTargets 个、再清紧跟其后的
    * ClearTargets 个。改前只有一条断言，发布构建里越界的个数会写出设备上的
    * so_targets 表。 */
   static unsigned log_cnt = 0;
   const d3d10umd_tessshader::SoTargetVerdict slots =
      d3d10umd_tessshader::CheckSoTargets(SOTargets, ClearTargets,
                                          d3d10umd_tessshader::MAX_SO_SLOTS);
   if (!slots.ok && d3d10umd_log_slot(&log_cnt)) {
      DebugPrintf("SoSetTargets #%u: REJECT slot out of range - SOTargets=%u "
                  "ClearTargets=%u limit=%u - out-of-range slots left "
                  "untouched\n",
                  log_cnt, SOTargets, ClearTargets,
                  (unsigned)d3d10umd_tessshader::MAX_SO_SLOTS);
   }
   SOTargets = slots.buffers;
   ClearTargets = slots.clears;

   for (i = 0; i < SOTargets; ++i) {
      Resource *resource = CastResource(phResource[i]);
      struct pipe_resource *buffer = CastPipeResource(phResource[i]);
      struct pipe_stream_output_target *so_target =
         resource ? resource->so_target : NULL;

      if (buffer) {
         /* SO 目标的逻辑长度按 D3D 可见字节数算，不含顶点缓冲的 32 KiB
          * 零尾巴：按 width0 会把尾巴当成可写区，整图元截断失效（tess_so
          * 100 vs 99、DrawAuto 128 vs 99）。目标在偏移 0 处建，当前写偏移
          * pOffsets 照旧交给 set_stream_output_targets。 */
         const unsigned d3d_bytes = ResourceD3dBytes(resource);
         unsigned buffer_size = d3d10umd_vb::SoTargetBufferSize(d3d_bytes, 0u);

         if (!so_target ||
             so_target->buffer != buffer ||
             so_target->buffer_size != buffer_size) {
            if (so_target) {
               pipe_so_target_reference(&so_target, NULL);
            }
            so_target = pipe->create_stream_output_target(pipe, buffer,
                                                          0,/*buffer offset*/
                                                          buffer_size);
            resource->so_target = so_target;
         }
      }
      pDevice->so_targets[i] = so_target;
   }

   for (i = 0; i < ClearTargets; ++i) {
      pDevice->so_targets[SOTargets + i] = NULL;
   }

   if (!pipe->set_stream_output_targets) {
      LOG_UNSUPPORTED(pipe->set_stream_output_targets);
      return;
   }

   pipe->set_stream_output_targets(pipe, SOTargets, pDevice->so_targets,
                                   pOffsets, MESA_PRIM_UNKNOWN);
}


/*
 * ----------------------------------------------------------------------
 *
 * CreatePixelShader --
 *
 *    The CreatePixelShader function converts pixel shader code into a
 *    hardware-specific format and associates this code with a
 *    shader handle.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CreatePixelShader(D3D10DDI_HDEVICE hDevice,                                // IN
                  __in_ecount (pShaderCode[1]) const UINT *pShaderCode,    // IN
                  D3D10DDI_HSHADER hShader,                                // IN
                  D3D10DDI_HRTSHADER hRTShader,                            // IN
                  __in const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures) // IN
{
   LOG_ENTRYPOINT();
   Dx10ShaderDumpScope dump_scope(pShaderCode, "pixel");

   Shader *pShader = CastShader(hShader);

   ShaderObjectInit(pShader, MESA_SHADER_FRAGMENT);

   struct Shader_tgsi_info info;
   pShader->state.tokens = Shader_tgsi_translate_sig(pShaderCode,
                                                     pShader->output_mapping,
                                                     pSignatures, &info);
   ShaderCreateFinish(hDevice, pShader, "pixel", pShaderCode, &info);
}


/*
 * ----------------------------------------------------------------------
 *
 * PsSetShader --
 *
 *    The PsSetShader function sets a pixel shader to be used
 *    in all drawing operations.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
PsSetShader(D3D10DDI_HDEVICE hDevice,  // IN
            D3D10DDI_HSHADER hShader)  // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;
   void *state = CastPipeShader(hShader);

   if (!state) {
      state = pDevice->empty_fs;
   }

   /* 记下绑着的像素着色器（换着色器时按它的映射表重绑
    * 计数缓冲；DestroyShader 删到它时清空）。 */
   pDevice->bound_ps = CastShader(hShader);

   RasterCbForShader(pDevice, CastShader(hShader), MESA_SHADER_FRAGMENT);
   pipe->bind_fs_state(pipe, state);
   /* 换着色器时按新表的槽号重绑像素阶段的计数缓冲 */
   UavBindCounterSlots(pDevice, MESA_SHADER_FRAGMENT, pDevice->bound_ps);
}


/*
 * ----------------------------------------------------------------------
 *
 * 带类接口的着色器绑定（*SetShaderWithIfaces 六个入口）
 *
 *   接口（动态链接）的选择下标与 this 指针数据由运行时在绑定着色器时给出：
 * 每个类实例一个 UINT（选中的函数表在接口声明里的序号）与一份
 * D3D11DDIARG_POINTERDATA（[SDK: um/d3d10umddi.h]）。
 * 前端把两者放进隐藏常量缓冲槽 14（TGSI 的 CONST 维度 14，NIR 的 UBO 14），
 * 布局见 rk3588gpu-win/docs/d3d11/sm5/interfaces/design.md：
 *
 *   vec4[i]（i < N）   选择下标：每字四个类实例，.x 是实例 4i，依此类推
 *   vec4[N + i]        实例 i 的 this：.x = uCBID、.y = uCBOffset / 16、
 *                      .z = uBaseTex、.w = uBaseSamp
 *
 * N 是各接口声明数组长度之和，取自翻译后的 TGSI：前端第一次用到 fcall 或
 * this 时按 2N 个 vec4 声明槽 14，扫描 const_file_max[14] 就能还原 N。没声明
 * 槽 14 的着色器不带接口，一个调用都不多（与改动前相同）。
 *
 * 数据要一直有效到下一次绑定（panfrost 在绘制时才从绑定的缓冲上传），所以
 * 写进一块 PIPE_BUFFER 资源再绑上：pipe 的常量缓冲状态持资源引用，下一次
 * 绑定替换时自动释放，不必另存缓冲或跟着色器对象、设备一起释放。资源只在
 * 这个入口创建，类链接的着色器绑定次数很少。
 *
 * 外壳（HS）与域（DS）：两个阶段的绑定与其它阶段同一处理——带类接口时按同一
 * 布局写槽 14，再按阶段绑到 MESA_SHADER_TESS_CTRL / MESA_SHADER_TESS_EVAL。
 * ----------------------------------------------------------------------
 */

/* 接口的隐藏常量缓冲槽，与 ShaderTGSI_priv.h 的 D3D10UMD_IFACE_CB_SLOT
 * 同值：前端把接口数据声明成这个维度的 CONST，tgsi_to_nir 换算成同一个
 * UBO 号。 */
#define D3D10UMD_IFACE_CB_SLOT 14

/* 应用可用的常量缓冲槽是 0～13 [SDK: um/d3d11.h]。this 的 uCBID 是 4 位
 * 运行时值，落在 14、15 时会读到隐藏槽 14 与 rasterizer 的槽 15，写原因。 */
#define D3D10UMD_APP_CB_SLOTS 14

/* 着色器用到多少个类实例。槽 14 声明成 0 … 2N-1 个 vec4，扫描结果里
 * const_file_max 是最后一个 vec4 的下标，N = (下标 + 1) / 2。返回 0 表示
 * 着色器不带接口（没声明槽 14）。 */
static unsigned
ShaderIfaceInstances(const struct tgsi_token *tokens)
{
   struct tgsi_shader_info info;

   if (!tokens)
      return 0;

   tgsi_scan_shader(tokens, &info);
   if (!(info.const_buffers_declared & (1u << D3D10UMD_IFACE_CB_SLOT)))
      return 0;

   return (unsigned)(info.const_file_max[D3D10UMD_IFACE_CB_SLOT] + 1) / 2u;
}

/* 往 reason 末尾追加一条原因，多条用 "; " 分隔。reason 与 size 是一对；
 * reason 为空时只格式化、不落盘。 */
static void
IfaceCbReasonAdd(char *reason, unsigned reason_size, size_t *used,
                 const char *fmt, ...)
{
   char text[SHADER_IFACE_CB_REASON_MAX];
   va_list ap;
   size_t n;

   va_start(ap, fmt);
   vsnprintf(text, sizeof text, fmt, ap);
   va_end(ap);

   if (!reason || reason_size == 0)
      return;

   n = strlen(text);
   if (*used + (*used ? 2u : 0u) + n + 1u > reason_size)
      return;
   if (*used)
      *used += (size_t)snprintf(reason + *used, reason_size - *used, "; ");
   *used += (size_t)snprintf(reason + *used, reason_size - *used, "%s", text);
}

/* 槽 14 的装填（纯函数，声明见 ShaderIfaceCb.h）。DDI 入口与着色器单测共用
 * 这一份：布局的任一字段错位都会在单测里露出来。 */
extern "C" unsigned
ShaderIfaceCbPack(unsigned instances, unsigned num_class_instances,
                  const unsigned *p_ifaces,
                  const D3D11DDIARG_POINTERDATA *p_pointer_data,
                  uint32_t *words, char *reason, unsigned reason_size)
{
   unsigned mask = 0;
   unsigned used, i;
   size_t used_reason = 0;

   if (reason && reason_size)
      reason[0] = '\0';

   if (!words || instances == 0)
      return 0;

   memset(words, 0, (size_t)instances * 2u * 16u);

   /* 运行时不会送超过着色器声明的类实例数；超了只说明调用与着色器对不上。
    * 只认前 N 个：超出声明个数的选择字不属于布局，会落进 vec4 的填充区或
    * 指针数据段。 */
   used = num_class_instances;
   if (used > instances) {
      mask |= SHADER_IFACE_CB_INSTANCES_CLAMPED;
      IfaceCbReasonAdd(reason, reason_size, &used_reason,
                       "class instances=%u exceed the %u declared by the "
                       "shader, only the first %u are written to slot %u",
                       num_class_instances, instances, instances,
                       D3D10UMD_IFACE_CB_SLOT);
      used = instances;
   }

   for (i = 0; i < used; i++) {
      uint32_t *pointer = words + 4u * (instances + i);

      if (p_ifaces)
         words[i] = p_ifaces[i];

      /* 指针数据是运行时按结构送进来的；为空时只写选择下标（防御）。 */
      if (!p_pointer_data)
         continue;

      pointer[0] = p_pointer_data[i].uCBID;
      pointer[1] = p_pointer_data[i].uCBOffset >> 4;
      pointer[2] = p_pointer_data[i].uBaseTex;
      pointer[3] = p_pointer_data[i].uBaseSamp;

      /* DDI 的 uCBOffset 单位是字节，槽 14 的 .y 要向量下标。公共 API 给的
       * 是向量偏移，运行时乘 16 送进来，正常总是对齐；不对齐是坏输入，
       * 记原因并按向量截断（rk3588gpu-win/docs/d3d11/sm5/interfaces/design.md）。 */
      if (p_pointer_data[i].uCBOffset & 15u) {
         mask |= SHADER_IFACE_CB_OFFSET_UNALIGNED;
         IfaceCbReasonAdd(reason, reason_size, &used_reason,
                          "class instance %u uCBOffset=%u is not a multiple "
                          "of 16, truncating to vector %u",
                          i, p_pointer_data[i].uCBOffset,
                          p_pointer_data[i].uCBOffset >> 4);
      }

      if (p_pointer_data[i].uCBID >= D3D10UMD_APP_CB_SLOTS) {
         mask |= SHADER_IFACE_CB_CBID_OUT_OF_RANGE;
         IfaceCbReasonAdd(reason, reason_size, &used_reason,
                          "class instance %u uCBID=%u is outside the "
                          "application slots 0..%u, the hidden interface data "
                          "or the rasterizer slot shares that slot",
                          i, p_pointer_data[i].uCBID,
                          D3D10UMD_APP_CB_SLOTS - 1u);
      }
   }

   return mask;
}

/* 装类实例数据，按上面的布局写进一块新的常量缓冲资源并绑到该阶段的槽 14。
 * 着色器不带接口时不绑（也不建资源）。 */
static void
IfaceCbBind(Device *pDevice, Shader *pShader, mesa_shader_stage stage,
            const char *entry, UINT NumClassInstances,
            __in_ecount(NumClassInstances) const UINT *pIfaces,
            __in_ecount(NumClassInstances)
               const D3D11DDIARG_POINTERDATA *pPointerData)
{
   struct pipe_context *pipe = pDevice->pipe;
   unsigned instances = ShaderIfaceInstances(pShader ? pShader->state.tokens : NULL);
   unsigned bytes;
   uint32_t *words;
   struct pipe_resource resource_templ;
   struct pipe_resource *resource;
   struct pipe_constant_buffer cb;

   if (instances == 0)
      return;

   bytes = 2u * instances * 16u;
   words = (uint32_t *)calloc(1, bytes);
   if (!words) {
      static unsigned alloc_cnt = 0;
      if (d3d10umd_log_slot(&alloc_cnt)) {
         DebugPrintf("%s #%u: REJECT cannot allocate %u bytes for %u class "
                     "instances, slot %u is unbound\n",
                     entry, alloc_cnt, bytes, instances,
                     D3D10UMD_IFACE_CB_SLOT);
      }
      /* 上一次绑定留下的旧数据不能继续被这个着色器读到：解绑槽 14。 */
      pipe->set_constant_buffer(pipe, stage, D3D10UMD_IFACE_CB_SLOT, NULL);
      return;
   }

   {
      char reason[SHADER_IFACE_CB_REASON_MAX];
      unsigned mask = ShaderIfaceCbPack(instances, NumClassInstances, pIfaces,
                                        pPointerData, words, reason,
                                        sizeof reason);

      if (mask) {
         static unsigned pack_cnt = 0;
         if (d3d10umd_log_slot(&pack_cnt)) {
            DebugPrintf("%s #%u: hShader=%p %s\n", entry, pack_cnt, pShader,
                        reason);
         }
      }
   }

   memset(&resource_templ, 0, sizeof resource_templ);
   resource_templ.target = PIPE_BUFFER;
   resource_templ.format = PIPE_FORMAT_R32G32B32A32_UINT;
   resource_templ.width0 = bytes;
   resource_templ.height0 = 1;
   resource_templ.depth0 = 1;
   resource_templ.array_size = 1;
   resource_templ.last_level = 0;
   resource_templ.nr_samples = 1;
   resource_templ.nr_storage_samples = 1;
   resource_templ.bind = PIPE_BIND_CONSTANT_BUFFER;
   resource_templ.usage = PIPE_USAGE_DEFAULT;

   resource = pDevice->screen->resource_create(pDevice->screen, &resource_templ);
   if (!resource) {
      static unsigned res_cnt = 0;
      if (d3d10umd_log_slot(&res_cnt)) {
         DebugPrintf("%s #%u: REJECT resource_create failed for %u bytes (%u "
                     "class instances), slot %u is unbound\n",
                     entry, res_cnt, bytes, instances, D3D10UMD_IFACE_CB_SLOT);
      }
      free(words);
      pipe->set_constant_buffer(pipe, stage, D3D10UMD_IFACE_CB_SLOT, NULL);
      return;
   }

   /* 新资源的传输区可直接写；没有 buffer_subdata 的屏走映射。写的字节数就是
    * 声明的 2N 个 vec4，槽 14 的读取范围与它一致。 */
   bool uploaded = false;
   if (pipe->buffer_subdata) {
      pipe->buffer_subdata(pipe, resource, 0, 0, bytes, words);
      uploaded = true;
   } else {
      struct pipe_box box;
      struct pipe_transfer *transfer = NULL;
      void *map;

      memset(&box, 0, sizeof box);
      box.width = bytes;
      box.height = 1;
      box.depth = 1;
      map = pipe->buffer_map(pipe, resource, 0, PIPE_MAP_WRITE, &box, &transfer);
      if (map) {
         memcpy(map, words, bytes);
         pipe->buffer_unmap(pipe, transfer);
         uploaded = true;
      }
   }
   free(words);

   if (!uploaded) {
      static unsigned map_cnt = 0;
      if (d3d10umd_log_slot(&map_cnt)) {
         DebugPrintf("%s #%u: REJECT cannot upload %u bytes (%u class "
                     "instances), slot %u is unbound\n",
                     entry, map_cnt, bytes, instances, D3D10UMD_IFACE_CB_SLOT);
      }
      pipe_resource_reference(&resource, NULL);
      pipe->set_constant_buffer(pipe, stage, D3D10UMD_IFACE_CB_SLOT, NULL);
      return;
   }

   memset(&cb, 0, sizeof cb);
   cb.buffer = resource;
   cb.buffer_offset = 0;
   cb.buffer_size = bytes;
   pipe->set_constant_buffer(pipe, stage, D3D10UMD_IFACE_CB_SLOT, &cb);
   pipe_resource_reference(&resource, NULL);
}

/* 六个入口的公共部分：先按着色器绑普通路径，再写并绑槽 14。顺序取"先绑状态
 * 再绑常量缓冲"没有差别（两者都只置脏），但着色器为空时 IfaceCbBind 找不到
 * 槽 14 的声明，什么都不做。 */
static void
SetShaderWithIfaces(mesa_shader_stage stage, const char *entry,
                    D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
                    UINT NumClassInstances,
                    __in_ecount(NumClassInstances) const UINT *pIfaces,
                    __in_ecount(NumClassInstances)
                       const D3D11DDIARG_POINTERDATA *pPointerData)
{
   Device *pDevice = CastDevice(hDevice);
   Shader *pShader = CastShader(hShader);

   IfaceCbBind(pDevice, pShader, stage, entry, NumClassInstances, pIfaces,
               pPointerData);

   switch (stage) {
   case MESA_SHADER_VERTEX:
      VsSetShader(hDevice, hShader);
      break;
   case MESA_SHADER_FRAGMENT:
      PsSetShader(hDevice, hShader);
      break;
   case MESA_SHADER_GEOMETRY:
      GsSetShader(hDevice, hShader);
      break;
   case MESA_SHADER_TESS_CTRL:
      HsSetShader(hDevice, hShader);
      break;
   case MESA_SHADER_TESS_EVAL:
      DsSetShader(hDevice, hShader);
      break;
   case MESA_SHADER_COMPUTE:
      CsSetShader(hDevice, hShader);
      break;
   default:
      break;
   }
}

void APIENTRY
VsSetShaderWithIfaces(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
                      UINT NumClassInstances,
                      __in_ecount(NumClassInstances) const UINT *pIfaces,
                      __in_ecount(NumClassInstances)
                         const D3D11DDIARG_POINTERDATA *pPointerData)
{
   LOG_ENTRYPOINT();

   SetShaderWithIfaces(MESA_SHADER_VERTEX, "VsSetShaderWithIfaces", hDevice,
                       hShader, NumClassInstances, pIfaces, pPointerData);
}

void APIENTRY
PsSetShaderWithIfaces(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
                      UINT NumClassInstances,
                      __in_ecount(NumClassInstances) const UINT *pIfaces,
                      __in_ecount(NumClassInstances)
                         const D3D11DDIARG_POINTERDATA *pPointerData)
{
   LOG_ENTRYPOINT();

   SetShaderWithIfaces(MESA_SHADER_FRAGMENT, "PsSetShaderWithIfaces", hDevice,
                       hShader, NumClassInstances, pIfaces, pPointerData);
}

void APIENTRY
GsSetShaderWithIfaces(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
                      UINT NumClassInstances,
                      __in_ecount(NumClassInstances) const UINT *pIfaces,
                      __in_ecount(NumClassInstances)
                         const D3D11DDIARG_POINTERDATA *pPointerData)
{
   LOG_ENTRYPOINT();

   SetShaderWithIfaces(MESA_SHADER_GEOMETRY, "GsSetShaderWithIfaces", hDevice,
                       hShader, NumClassInstances, pIfaces, pPointerData);
}

void APIENTRY
CsSetShaderWithIfaces(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
                      UINT NumClassInstances,
                      __in_ecount(NumClassInstances) const UINT *pIfaces,
                      __in_ecount(NumClassInstances)
                         const D3D11DDIARG_POINTERDATA *pPointerData)
{
   LOG_ENTRYPOINT();

   SetShaderWithIfaces(MESA_SHADER_COMPUTE, "CsSetShaderWithIfaces", hDevice,
                       hShader, NumClassInstances, pIfaces, pPointerData);
}

/* 外壳与域的两个 WithIfaces 走下面的绑定（本文件尾部一组）。这两个入口不再
 * 单独拒空着色器，判定与其它阶段一致。 */


/*
 * ----------------------------------------------------------------------
 *
 * PsSetShaderResources --
 *
 *    The PsSetShaderResources function sets resources for a pixel shader.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
PsSetShaderResources(D3D10DDI_HDEVICE hDevice,                                   // IN
                     UINT Offset,                                                // IN
                     UINT NumViews,                                              // IN
                     __in_ecount (NumViews)
                     const D3D10DDI_HSHADERRESOURCEVIEW *phShaderResourceViews)  // IN
{
   LOG_ENTRYPOINT();

   SetShaderResources(MESA_SHADER_FRAGMENT, hDevice, Offset, NumViews, phShaderResourceViews);
}


/*
 * ----------------------------------------------------------------------
 *
 * PsSetConstantBuffers --
 *
 *    The PsSetConstantBuffers function sets constant buffers for
 *    a pixel shader.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
PsSetConstantBuffers(D3D10DDI_HDEVICE hDevice,                                      // IN
                     UINT StartBuffer,                                              // IN
                     UINT NumBuffers,                                               // IN
                     __in_ecount (NumBuffers) const D3D10DDI_HRESOURCE *phBuffers)  // IN
{
   LOG_ENTRYPOINT();

   SetConstantBuffers(MESA_SHADER_FRAGMENT,
                      hDevice, StartBuffer, NumBuffers, phBuffers);
}

/*
 * ----------------------------------------------------------------------
 *
 * PsSetSamplers --
 *
 *    The PsSetSamplers function sets samplers for a pixel shader.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
PsSetSamplers(D3D10DDI_HDEVICE hDevice,                                       // IN
              UINT Offset,                                                    // IN
              UINT NumSamplers,                                               // IN
              __in_ecount (NumSamplers) const D3D10DDI_HSAMPLER *phSamplers)  // IN
{
   LOG_ENTRYPOINT();

   SetSamplers(MESA_SHADER_FRAGMENT, hDevice, Offset, NumSamplers, phSamplers);
}


/*
 * ----------------------------------------------------------------------
 *
 * ShaderResourceViewReadAfterWriteHazard --
 *
 *    The ShaderResourceViewReadAfterWriteHazard function informs
 *    the usermode display driver that the specified resource was
 *    used as an output from the graphics processing unit (GPU)
 *    and that the resource will be used as an input to the GPU.
 *    A shader resource view is also provided to indicate which
 *    view caused the hazard.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ShaderResourceViewReadAfterWriteHazard(D3D10DDI_HDEVICE hDevice,                          // IN
                                       D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView,  // IN
                                       D3D10DDI_HRESOURCE hResource)                      // IN
{
   LOG_ENTRYPOINT();

   /* Not actually necessary */
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateShaderResourceViewSize --
 *
 *    The CalcPrivateShaderResourceViewSize function determines the size
 *    of the usermode display driver's private region of memory
 *    (that is, the size of internal driver structures, not the size of
 *    the resource video memory) for a shader resource view.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateShaderResourceViewSize(
   D3D10DDI_HDEVICE hDevice,                                                     // IN
   __in const D3D10DDIARG_CREATESHADERRESOURCEVIEW *pCreateSRView)   // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频） */
   return sizeof(ShaderResourceView);
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateShaderResourceViewSize1 --
 *
 *    The CalcPrivateShaderResourceViewSize1 function determines the size
 *    of the usermode display driver's private region of memory
 *    (that is, the size of internal driver structures, not the size of
 *    the resource video memory) for a shader resource view.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateShaderResourceViewSize1(
   D3D10DDI_HDEVICE hDevice,                                                     // IN
   __in const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW *pCreateSRView)   // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频） */
   return sizeof(ShaderResourceView);
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateShaderResourceView --
 *
 *    The CreateShaderResourceView function creates a shader
 *    resource view.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CreateShaderResourceView(
   D3D10DDI_HDEVICE hDevice,                                                     // IN
   __in const D3D10DDIARG_CREATESHADERRESOURCEVIEW *pCreateSRView,   // IN
   D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView,                             // IN
   D3D10DDI_HRTSHADERRESOURCEVIEW hRTShaderResourceView)                         // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   ShaderResourceView *pSRView = CastShaderResourceView(hShaderResourceView);
   struct pipe_resource *resource;
   enum pipe_format format;

   pSRView->ref.owner = NULL;   /* 建成功才登记，早退时 Destroy 不摘 */

   struct pipe_sampler_view desc;
   memset(&desc, 0, sizeof desc);
   resource = CastPipeResource(pCreateSRView->hDrvResource);
   format = FormatTranslate(pCreateSRView->Format, false);

   u_sampler_view_default_template(&desc,
                                   resource,
                                   format);

   switch (pCreateSRView->ResourceDimension) {
   case D3D10DDIRESOURCE_BUFFER: {
         const struct util_format_description *fdesc = util_format_description(format);
         desc.u.buf.offset = pCreateSRView->Buffer.FirstElement *
                             (fdesc->block.bits / 8) * fdesc->block.width;
         desc.u.buf.size = pCreateSRView->Buffer.NumElements *
                             (fdesc->block.bits / 8) * fdesc->block.width;
      }
      break;
   case D3D10DDIRESOURCE_TEXTURE1D:
      desc.u.tex.first_level = pCreateSRView->Tex1D.MostDetailedMip;
      desc.u.tex.last_level = pCreateSRView->Tex1D.MipLevels - 1 + desc.u.tex.first_level;
      desc.u.tex.first_layer = pCreateSRView->Tex1D.FirstArraySlice;
      desc.u.tex.last_layer = pCreateSRView->Tex1D.ArraySize - 1 + desc.u.tex.first_layer;
      assert(pCreateSRView->Tex1D.MipLevels != 0 && pCreateSRView->Tex1D.MipLevels != (UINT)-1);
      assert(pCreateSRView->Tex1D.ArraySize != 0 && pCreateSRView->Tex1D.ArraySize != (UINT)-1);
      break;
   case D3D10DDIRESOURCE_TEXTURE2D:
      desc.u.tex.first_level = pCreateSRView->Tex2D.MostDetailedMip;
      desc.u.tex.last_level = pCreateSRView->Tex2D.MipLevels - 1 + desc.u.tex.first_level;
      desc.u.tex.first_layer = pCreateSRView->Tex2D.FirstArraySlice;
      desc.u.tex.last_layer = pCreateSRView->Tex2D.ArraySize - 1 + desc.u.tex.first_layer;
      assert(pCreateSRView->Tex2D.MipLevels != 0 && pCreateSRView->Tex2D.MipLevels != (UINT)-1);
      assert(pCreateSRView->Tex2D.ArraySize != 0 && pCreateSRView->Tex2D.ArraySize != (UINT)-1);
      break;
   case D3D10DDIRESOURCE_TEXTURE3D:
      desc.u.tex.first_level = pCreateSRView->Tex3D.MostDetailedMip;
      desc.u.tex.last_level = pCreateSRView->Tex3D.MipLevels - 1 + desc.u.tex.first_level;
      /* layer info filled in by default_template */
      assert(pCreateSRView->Tex3D.MipLevels != 0 && pCreateSRView->Tex3D.MipLevels != (UINT)-1);
      break;
   case D3D10DDIRESOURCE_TEXTURECUBE:
      desc.u.tex.first_level = pCreateSRView->TexCube.MostDetailedMip;
      desc.u.tex.last_level = pCreateSRView->TexCube.MipLevels - 1 + desc.u.tex.first_level;
      /* layer info filled in by default_template */
      assert(pCreateSRView->TexCube.MipLevels != 0 && pCreateSRView->TexCube.MipLevels != (UINT)-1);
      break;
   default:
      assert(0);
      return;
   }

   pSRView->handle = pipe->create_sampler_view(pipe, resource, &desc);
   if (pSRView->handle) {
      ViewRefLink(&pSRView->ref, CastResource(pCreateSRView->hDrvResource),
                  VIEW_SRV, pSRView);   /* Rotate 要找到引用某个槽的视图 */
   } else {
      /* D2D / DirectWrite 文字链：create_sampler_view 失败时如实回错，并按调用点限频
       * 写一行关键行记下格式与维度（CreateShaderResourceView 与
       * CreateShaderResourceView1 各一份，同一形状）。
       * 错误码只能是 E_OUTOFMEMORY（或 D3DDDIERR_DEVICEREMOVED）：learn 的
       * CreateShaderResourceView(D3D10/D3D10_1) 页与 Handling Errors 页写明其它错误码是
       * 致命错误，运行时记录 Dr. Watson 转储后丢弃设备。
       * 回错后运行时认定 handle 无效，不会再调 DestroyShaderResourceView。
       * panfrost 的 create_sampler_view 实际不返回 NULL（pan_cmdstream.c 的
       * panfrost_create_sampler_view），这里作为防御。 */
      static unsigned log_srv_fail_cnt_ = 0;
      if (d3d10umd_log_slot(&log_srv_fail_cnt_)) {
         DebugPrintf("SRV create failed #%u: fmt=%s dim=%u (resource fmt %s) -> "
                     "SetError(E_OUTOFMEMORY)\n",
                     log_srv_fail_cnt_, FormatToName(pCreateSRView->Format),
                     pCreateSRView->ResourceDimension,
                     util_format_name(resource->format));
      }
      SetError(hDevice, E_OUTOFMEMORY);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateShaderResourceView1 --
 *
 *    The CreateShaderResourceView1 function creates a shader
 *    resource view.
 *
 * ----------------------------------------------------------------------
 */

/* 视频格式资源的平面视图分流（VideoResource.cpp 定义）。
 * 返回 0 非视频、1 视频视图成立（出参给目标平面别名）、2 视频视图拒绝（内部按
 * "video:" 前缀已写一行原因）。11.0 / 11.1 / 2.0 三版 SRV 入口都下沉到
 * CreateShaderResourceView1，这里一处分流即覆盖三版；DeviceFuncsWddm.cpp 的 2.0
 * 入口另加一处分流（视频资源绕过 PlaneSlice 拒绝）。非视频资源路径逐位不变。 */
extern "C" int
VideoViewResolve(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDrvResource,
                 unsigned view_dxgi_format, unsigned resource_dimension,
                 int view_kind, struct pipe_resource **out_alias);
void APIENTRY
CreateShaderResourceView1(
   D3D10DDI_HDEVICE hDevice,                                                     // IN
   __in const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW *pCreateSRView,   // IN
   D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView,                             // IN
   D3D10DDI_HRTSHADERRESOURCEVIEW hRTShaderResourceView)                         // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   ShaderResourceView *pSRView = CastShaderResourceView(hShaderResourceView);
   struct pipe_resource *resource;
   enum pipe_format format;

   pSRView->ref.owner = NULL;   /* 建成功才登记，早退时 Destroy 不摘 */
   /* 早退（视频视图被拒）时视图里不留运行时私有内存的旧句柄。 */
   pSRView->handle = NULL;

   struct pipe_sampler_view desc;
   memset(&desc, 0, sizeof desc);
   resource = CastPipeResource(pCreateSRView->hDrvResource);
   format = FormatTranslate(pCreateSRView->Format, false);

   /* 视频格式资源上的 SRV 分流。视图建在哪一个平面别名上
    * 由 VideoFormat.h 的视图兼容表按视图格式决定；维度与层范围沿用下面的通用
    * switch（二维数组视图的层范围照给）。非视频 vr=0，逐位不变。拒绝的回错口径
    * 同本函数末尾：Create* 只交 E_OUTOFMEMORY，原因已由 VideoViewResolve
    * 写一行。 */
   {
      struct pipe_resource *valias = NULL;
      const int vr = VideoViewResolve(hDevice, pCreateSRView->hDrvResource,
                                      (unsigned)pCreateSRView->Format,
                                      (unsigned)pCreateSRView->ResourceDimension,
                                      0 /* SRV */, &valias);
      if (vr == 2) {
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
      if (vr == 1)
         resource = valias;
   }
   u_sampler_view_default_template(&desc,
                                   resource,
                                   format);

   switch (pCreateSRView->ResourceDimension) {
   case D3D10DDIRESOURCE_BUFFER: {
         const struct util_format_description *fdesc = util_format_description(format);
         desc.u.buf.offset = pCreateSRView->Buffer.FirstElement *
                             (fdesc->block.bits / 8) * fdesc->block.width;
         desc.u.buf.size = pCreateSRView->Buffer.NumElements *
                             (fdesc->block.bits / 8) * fdesc->block.width;
      }
      break;
   case D3D10DDIRESOURCE_TEXTURE1D:
      desc.u.tex.first_level = pCreateSRView->Tex1D.MostDetailedMip;
      desc.u.tex.last_level = pCreateSRView->Tex1D.MipLevels - 1 + desc.u.tex.first_level;
      desc.u.tex.first_layer = pCreateSRView->Tex1D.FirstArraySlice;
      desc.u.tex.last_layer = pCreateSRView->Tex1D.ArraySize - 1 + desc.u.tex.first_layer;
      assert(pCreateSRView->Tex1D.MipLevels != 0 && pCreateSRView->Tex1D.MipLevels != (UINT)-1);
      assert(pCreateSRView->Tex1D.ArraySize != 0 && pCreateSRView->Tex1D.ArraySize != (UINT)-1);
      break;
   case D3D10DDIRESOURCE_TEXTURE2D:
      desc.u.tex.first_level = pCreateSRView->Tex2D.MostDetailedMip;
      desc.u.tex.last_level = pCreateSRView->Tex2D.MipLevels - 1 + desc.u.tex.first_level;
      desc.u.tex.first_layer = pCreateSRView->Tex2D.FirstArraySlice;
      desc.u.tex.last_layer = pCreateSRView->Tex2D.ArraySize - 1 + desc.u.tex.first_layer;
      assert(pCreateSRView->Tex2D.MipLevels != 0 && pCreateSRView->Tex2D.MipLevels != (UINT)-1);
      assert(pCreateSRView->Tex2D.ArraySize != 0 && pCreateSRView->Tex2D.ArraySize != (UINT)-1);
      /* 立方体纹理当 Texture2D(Array) 看（ANGLE 的整数立方体贴图就这样
       * 模拟）：视图目标随资源是 CUBE 的话，panfrost 按立方体描述符、着色器按 2D 数组
       * 采样，对不上 */
      if (resource->target == PIPE_TEXTURE_CUBE ||
          resource->target == PIPE_TEXTURE_CUBE_ARRAY) {
         desc.target = pCreateSRView->Tex2D.ArraySize > 1 ? PIPE_TEXTURE_2D_ARRAY
                                                          : PIPE_TEXTURE_2D;
      }
      break;
   case D3D10DDIRESOURCE_TEXTURE3D:
      desc.u.tex.first_level = pCreateSRView->Tex3D.MostDetailedMip;
      desc.u.tex.last_level = pCreateSRView->Tex3D.MipLevels - 1 + desc.u.tex.first_level;
      /* layer info filled in by default_template */
      assert(pCreateSRView->Tex3D.MipLevels != 0 && pCreateSRView->Tex3D.MipLevels != (UINT)-1);
      break;
   case D3D10DDIRESOURCE_TEXTURECUBE:
      desc.u.tex.first_level = pCreateSRView->TexCube.MostDetailedMip;
      desc.u.tex.last_level = pCreateSRView->TexCube.MipLevels - 1 + desc.u.tex.first_level;
      desc.u.tex.first_layer = pCreateSRView->TexCube.First2DArrayFace;
      desc.u.tex.last_layer = 6*pCreateSRView->TexCube.NumCubes - 1 +
                              pCreateSRView->TexCube.First2DArrayFace;
      assert(pCreateSRView->TexCube.MipLevels != 0 && pCreateSRView->TexCube.MipLevels != (UINT)-1);
      /* 10.1 的立方体视图同时管 TextureCube 与 TextureCubeArray
       *（D3D10_1DDIARG_TEXCUBE_SHADERRESOURCEVIEW 只有 First2DArrayFace / NumCubes，
       * 着色器的 dcl_resource 才分 cube / cubearray）。资源是立方体数组或视图跨多个立方体
       * 时用 CUBE_ARRAY 目标（panfrost 按 6 面一组算层数，pan_cmdstream.c txs sysval）。 */
      desc.target = (resource->target == PIPE_TEXTURE_CUBE_ARRAY ||
                     pCreateSRView->TexCube.NumCubes > 1)
                       ? PIPE_TEXTURE_CUBE_ARRAY : PIPE_TEXTURE_CUBE;
      break;
   default:
      assert(0);
      return;
   }

   pSRView->handle = pipe->create_sampler_view(pipe, resource, &desc);
   if (pSRView->handle) {
      ViewRefLink(&pSRView->ref, CastResource(pCreateSRView->hDrvResource),
                  VIEW_SRV, pSRView);   /* Rotate 要找到引用某个槽的视图 */
   } else {
      /* 同 CreateShaderResourceView（错误码依据见那里，只用 E_OUTOFMEMORY）。 */
      static unsigned log_srv_fail_cnt_ = 0;
      if (d3d10umd_log_slot(&log_srv_fail_cnt_)) {
         DebugPrintf("SRV1 create failed #%u: fmt=%s dim=%u (resource fmt %s) -> "
                     "SetError(E_OUTOFMEMORY)\n",
                     log_srv_fail_cnt_, FormatToName(pCreateSRView->Format),
                     pCreateSRView->ResourceDimension,
                     util_format_name(resource->format));
      }
      SetError(hDevice, E_OUTOFMEMORY);
   }
}


/* 11.x 接口的 SRV 私有区大小（PFND3D11DDI_CALCPRIVATESHADERRESOURCEVIEWSIZE，
 * [SDK: um/d3d10umddi.h]——11.1 表同槽同类型）。结构还是 ShaderResourceView；BufferEx 的
 * 拒绝在 CreateShaderResourceView11（CalcPrivate 按约定不能失败）。 */
SIZE_T APIENTRY
CalcPrivateShaderResourceViewSize11(
   D3D10DDI_HDEVICE hDevice,                                                     // IN
   __in const D3D11DDIARG_CREATESHADERRESOURCEVIEW *pCreateSRView)   // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频），口径同 10.1 的两个 Calc */
   return sizeof(ShaderResourceView);
}

/* 11.x 接口的建 SRV
 *（PFND3D11DDI_CREATESHADERRESOURCEVIEW，[SDK: um/d3d10umddi.h]）。
 * D3D11DDIARG_CREATESHADERRESOURCEVIEW 与 10.1 的差别只在 union 里多了
 * BufferEx（D3D11DDIRESOURCE_BUFFEREX + RAW 标志，原始 / 字节地址缓冲的视图
 * [SDK: um/d3d10umddi.h]）。
 *
 * D11-UAV-BUF：原始与结构化缓冲的 SRV 按槽位约定建成 R32_UINT 的缓冲采样视图
 *（rk3588gpu-win/docs/d3d11/sm5/uav-load/README.md 第 2 条），不再拒绝：
 *   - 原始视图：维度 BUFFEREX、Flags 带 RAW。FirstElement / NumElements 是
 *     32 位字，原样作为字下标；
 *   - 结构化视图：维度 BUFFEREX（或 BUFFER + 格式 UNKNOWN），元素数按资源的
 *     ByteStride 折算成字（UavPolicy.h 的 StructuredSrvDwordRange；
 *     NumElements = ~0u 表示到缓冲末尾）。
 * 折算出的字下标交给 10.x 的 CreateShaderResourceView1，格式换成 R32_UINT——
 * 与 virtio-win-mesa 的 CreateShaderResourceView11 同一条接法（它只折 RAW，
 * 结构化视图留给它自己的虚拟 GPU 层；本驱动两者都折成 R32_UINT）。
 * 折算不了时按"拒绝要写原因"记一行（对象、格式、Flags、first/num、步长、
 * 缓冲字节数），返回 E_OUTOFMEMORY（口径同 CreateShaderResourceView：别的错误码会被运行时当致命
 * 错误丢设备）。普通 BUFFER / 纹理视图的字段与 10.1 同型，转结构后照旧走
 * CreateShaderResourceView1。 */
void APIENTRY
CreateShaderResourceView11(
   D3D10DDI_HDEVICE hDevice,                                                     // IN
   __in const D3D11DDIARG_CREATESHADERRESOURCEVIEW *pCreateSRView,   // IN
   D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView,                             // IN
   D3D10DDI_HRTSHADERRESOURCEVIEW hRTShaderResourceView)                         // IN
{
   LOG_ENTRYPOINT();

   D3D10_1DDIARG_CREATESHADERRESOURCEVIEW create10;
   memset(&create10, 0, sizeof create10);
   create10.hDrvResource = pCreateSRView->hDrvResource;
   create10.Format = pCreateSRView->Format;
   create10.ResourceDimension = pCreateSRView->ResourceDimension;

   if (pCreateSRView->ResourceDimension == D3D11DDIRESOURCE_BUFFEREX ||
       (pCreateSRView->ResourceDimension == D3D10DDIRESOURCE_BUFFER &&
        pCreateSRView->Format == DXGI_FORMAT_UNKNOWN)) {
      Resource *res = CastResource(pCreateSRView->hDrvResource);
      const bool buffer_ex =
         pCreateSRView->ResourceDimension == D3D11DDIRESOURCE_BUFFEREX;
      const unsigned flags = buffer_ex ? pCreateSRView->BufferEx.Flags : 0u;
      const unsigned first = buffer_ex ? pCreateSRView->BufferEx.FirstElement
                                       : pCreateSRView->Buffer.FirstElement;
      const unsigned num = buffer_ex ? pCreateSRView->BufferEx.NumElements
                                     : pCreateSRView->Buffer.NumElements;
      const unsigned stride = res ? res->ByteStride : 0u;
      const unsigned bytes = ResourceD3dBytes(res);
      const bool raw = buffer_ex && (flags & d3d10umd_uav::DDI_BUFFEREx_RAW);

      d3d10umd_uav::SrvDwordRange range;
      const d3d10umd_uav::SrvRangeVerdict v =
         raw ? d3d10umd_uav::RawSrvDwordRange(first, num, bytes, &range)
             : d3d10umd_uav::StructuredSrvDwordRange(first, num, stride, bytes,
                                                     &range);
      if (v != d3d10umd_uav::SRV_RANGE_OK) {
         static unsigned bufex_log = 0;
         if (d3d10umd_log_slot(&bufex_log)) {
            DebugPrintf("CreateShaderResourceView11 #%u: REJECT BufferEx "
                        "fmt=%s Flags=0x%x first=%u num=%u ByteStride=%u "
                        "bufferSize=%u hResource=%p hView=%p: %s\n",
                        bufex_log, FormatToName(pCreateSRView->Format), flags,
                        first, num, stride, bytes,
                        pCreateSRView->hDrvResource.pDrvPrivate,
                        hShaderResourceView.pDrvPrivate,
                        d3d10umd_uav::SrvRangeVerdictText(v));
         }
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }

      create10.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
      create10.Format = DXGI_FORMAT_R32_UINT;
      create10.Buffer.FirstElement = range.first;
      create10.Buffer.NumElements = range.num;
      CreateShaderResourceView1(hDevice, &create10, hShaderResourceView,
                                hRTShaderResourceView);
      return;
   }

   switch (pCreateSRView->ResourceDimension) {
   case D3D10DDIRESOURCE_BUFFER:
      /* 11 的 union 里普通缓冲视图还是 D3D10DDIARG_BUFFER_SHADERRESOURCEVIEW
       *（同型；BufferEx 与格式 UNKNOWN 的结构化视图在上面按 R32_UINT 折算）。 */
      create10.Buffer = pCreateSRView->Buffer;
      break;
   case D3D10DDIRESOURCE_TEXTURE1D:
      create10.Tex1D = pCreateSRView->Tex1D;
      break;
   case D3D10DDIRESOURCE_TEXTURE2D:
      create10.Tex2D = pCreateSRView->Tex2D;
      break;
   case D3D10DDIRESOURCE_TEXTURE3D:
      create10.Tex3D = pCreateSRView->Tex3D;
      break;
   case D3D10DDIRESOURCE_TEXTURECUBE:
      create10.TexCube = pCreateSRView->TexCube;
      break;
   default:
      assert(0);
      return;
   }

   CreateShaderResourceView1(hDevice, &create10, hShaderResourceView,
                             hRTShaderResourceView);
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroyShaderResourceView --
 *
 *    The DestroyShaderResourceView function destroys the specified
 *    shader resource view object. The shader resource view object
 *    can be destoyed only if it is not currently bound to a
 *    display device.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DestroyShaderResourceView(D3D10DDI_HDEVICE hDevice,                           // IN
                          D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView)   // IN
{
   LOG_ENTRYPOINT();

   ShaderResourceView *pSRView = CastShaderResourceView(hShaderResourceView);

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;

   ViewRefUnlink(&pSRView->ref);
   pipe->sampler_view_release(pipe, pSRView->handle);
   pSRView->handle = NULL;
}


/*
 * ----------------------------------------------------------------------
 *
 * GenMips --
 *
 *    The GenMips function generates the lower MIP-map levels
 *    on the specified shader-resource view.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
GenMips(D3D10DDI_HDEVICE hDevice,                           // IN
        D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView)   // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   if (!CheckPredicate(pDevice)) {
      return;
   }

   struct pipe_context *pipe = pDevice->pipe;
   struct pipe_sampler_view *sampler_view = CastPipeShaderResourceView(hShaderResourceView);

   util_gen_mipmap(pipe,
                   sampler_view->texture,
                   sampler_view->format,
                   sampler_view->u.tex.first_level,
                   sampler_view->u.tex.last_level,
                   sampler_view->u.tex.first_layer,
                   sampler_view->u.tex.last_layer,
                   PIPE_TEX_FILTER_LINEAR);
}


/* 11.x 接口的常量缓冲带窗口（PFND3D11_1DDI_SETCONSTANTBUFFERS，
 * [SDK: um/d3d10umddi.h]）。pFirstConstant / pNumConstants 的偏移与个数接到
 * pipe_constant_buffer 的 buffer_offset / buffer_size——panfrost 认 16 B 对齐的
 * 偏移（capability constant_buffer_offset_alignment = 16，着色器常数正好 16 B，
 * 天然满足）。窗口是纯逻辑
 * （UmdPolicy.h 的 CbWindowFor，PC 单测第 19 节）；两样都没给时窗口 = 整个
 * D3D 可见缓冲（ResourceD3dBytes，不含顶点缓冲的 32 KiB 零尾巴，与 10.x 的
 * SetConstantBuffers 同口径）。偏移越界
 * 是运行时按 API 约定不该送的输入：给空窗口绑下去（void 入口，回不了错），
 * 并按"拒绝要写原因"记日志（限频，口径同 CreateShaderResourceView11 的
 * BufferEx）。写法对照 ref/virtio-win-mesa 的 SetConstantBuffersRange（骨架
 * 照用：同样的逐槽算窗口再 set_constant_buffer；它的发布缓冲与绑定追踪是
 * 它虚拟 GPU 层的东西，不带过来）。 */
static void
SetConstantBuffersRange(const char *entry_name,           // IN
                        mesa_shader_stage shader_type,    // IN
                        D3D10DDI_HDEVICE hDevice,         // IN
                        UINT StartBuffer,                 // IN
                        UINT NumBuffers,                  // IN
                        const D3D10DDI_HRESOURCE *phBuffers,  // IN
                        const UINT *pFirstConstant,       // IN (optional)
                        const UINT *pNumConstants)        // IN (optional)
{
   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;

   /* 槽号与 10.x 的 SetConstantBuffers 同一条上限（应用常量缓冲到 13 为止）；
    * 11.1 是运行时的缺省接口，这条路径同样可能被越界的个数盖掉槽 14 与 15。 */
   static unsigned slot_log = 0;
   NumBuffers = TessClampSlots(&slot_log, entry_name, shader_type, StartBuffer,
                               NumBuffers, d3d10umd_tessshader::MAX_CB_SLOTS);

   for (UINT i = 0; i < NumBuffers; i++) {
      struct pipe_resource *buffer = CastPipeResource(phBuffers[i]);
      const unsigned d3d_bytes = ResourceD3dBytes(CastResource(phBuffers[i]));
      const d3d10umd_policy::CbWindow w = d3d10umd_policy::CbWindowFor(
         buffer != NULL, d3d_bytes,
         pFirstConstant != NULL, pFirstConstant ? pFirstConstant[i] : 0,
         pNumConstants != NULL, pNumConstants ? pNumConstants[i] : 0);

      if (w.out_of_range) {
         /* 同一原因只写前几次 + 限频（前 3 次全打，之后每 1024 次一条） */
         static unsigned range_log = 0;
         if (d3d10umd_log_slot(&range_log)) {
            DebugPrintf("%s #%u: window beyond buffer - "
                        "first=%u constants (x16 B), num=%u constants, "
                        "buffer=%u B, slot=%u - empty window bound\n",
                        entry_name, range_log,
                        pFirstConstant ? pFirstConstant[i] : 0,
                        pNumConstants ? pNumConstants[i] : 0,
                        d3d_bytes,
                        StartBuffer + i);
         }
      }

      struct pipe_constant_buffer cb;
      memset(&cb, 0, sizeof cb);
      cb.buffer = buffer;
      cb.buffer_offset = w.offset;
      cb.buffer_size = w.size;
      pipe->set_constant_buffer(pipe,
                                shader_type,
                                StartBuffer + i,
                                &cb);
   }
}


/* 11.x 接口的 VS 常量缓冲（pfnVsSetConstantBuffers 槽的类型
 * PFND3D11_1DDI_SETCONSTANTBUFFERS [SDK: um/d3d10umddi.h]）。10.x 的
 * VsSetConstantBuffers（上面）不动。 */
void APIENTRY
VsSetConstantBuffers11_1(D3D10DDI_HDEVICE hDevice,                       // IN
                         UINT StartSlot,                                 // IN
                         UINT NumBuffers,                                // IN
                         __in_ecount(NumBuffers)
                            const D3D10DDI_HRESOURCE *phBuffers,         // IN
                         __in_opt const UINT *pFirstConstant,            // IN (optional)
                         __in_opt const UINT *pNumConstants)             // IN (optional)
{
   LOG_ENTRYPOINT();

   SetConstantBuffersRange("VsSetConstantBuffers11_1", MESA_SHADER_VERTEX,
                           hDevice, StartSlot, NumBuffers,
                           phBuffers, pFirstConstant, pNumConstants);
}


/* 11.x 接口的 PS 常量缓冲（同上，pfnPsSetConstantBuffers 槽
 * [SDK: um/d3d10umddi.h]）。 */
void APIENTRY
PsSetConstantBuffers11_1(D3D10DDI_HDEVICE hDevice,                       // IN
                         UINT StartSlot,                                 // IN
                         UINT NumBuffers,                                // IN
                         __in_ecount(NumBuffers)
                            const D3D10DDI_HRESOURCE *phBuffers,         // IN
                         __in_opt const UINT *pFirstConstant,            // IN (optional)
                         __in_opt const UINT *pNumConstants)             // IN (optional)
{
   LOG_ENTRYPOINT();

   SetConstantBuffersRange("PsSetConstantBuffers11_1", MESA_SHADER_FRAGMENT,
                           hDevice, StartSlot, NumBuffers,
                           phBuffers, pFirstConstant, pNumConstants);
}


/* 11.x 接口的 GS 常量缓冲（同上，pfnGsSetConstantBuffers 槽
 * [SDK: um/d3d10umddi.h]）。HS / DS / CS 三个槽是 11.0 新增阶段，CS 的实现见
 * 下面的 CsSetConstantBuffers。 */
void APIENTRY
GsSetConstantBuffers11_1(D3D10DDI_HDEVICE hDevice,                       // IN
                         UINT StartSlot,                                 // IN
                         UINT NumBuffers,                                // IN
                         __in_ecount(NumBuffers)
                            const D3D10DDI_HRESOURCE *phBuffers,         // IN
                         __in_opt const UINT *pFirstConstant,            // IN (optional)
                         __in_opt const UINT *pNumConstants)             // IN (optional)
{
   LOG_ENTRYPOINT();

   SetConstantBuffersRange("GsSetConstantBuffers11_1", MESA_SHADER_GEOMETRY,
                           hDevice, StartSlot, NumBuffers,
                           phBuffers, pFirstConstant, pNumConstants);
}


/* ---- 计算阶段（CS）的 SRV / 常量缓冲 / 采样器绑定 ----
 *
 * CsSetShader 在 Compute.cpp（与建删同一文件，它只调 bind_compute_state）。
 * 这三个入口与 VS / PS / GS 的同名入口走同一份实现，阶段参数
 * MESA_SHADER_COMPUTE：samplers / sampler_views 两张设备表按
 * MESA_SHADER_STAGES 分阶段（State.h），索引 5 就是计算阶段。
 * SetSamplers / SetShaderResources 先写这两张表再按整段重绑，
 * SetConstantBuffersRange 逐槽 set_constant_buffer；绑下去的同时 pipe 驱动置
 * 自己的阶段脏位（panfrost 的 dirty_shader[stage]，pan_context.c 的三个入口），
 * 前端不另存"待绑"状态——与 VS / PS 的做法逐句相同。
 *
 * 常量缓冲的 11.1 版本：pfnCsSetConstantBuffers 在 11.1 表里是
 * PFND3D11_1DDI_SETCONSTANTBUFFERS（多 pFirstConstant / pNumConstants）
 * [SDK: um/d3d10umddi.h]。它与 Vs / Ps / GsSetConstantBuffers11_1
 * 同走 SetConstantBuffersRange：偏移与个数由 CbWindowFor 折成 buffer_offset /
 * buffer_size（UmdPolicy.h，单测第 19 节）。个数越过缓冲末尾时钳到剩余长度；
 * 偏移落在缓冲外时绑空窗口并写原因（限频，口径同那三个入口）。CS 没有 10.x
 * 版本的槽，入口名直接写 "CsSetConstantBuffers"。
 *
 * 状态刷新：运行时回调表里计算有 5 项（pfnStateCsSrvCb / pfnStateCsUavCb /
 * pfnStateCsShaderCb / pfnStateCsSamplerCb / pfnStateCsConstBufCb）
 * [SDK: um/d3d10umddi.h]。本驱动一处也不调，与 VS / PS / GS 相同：
 * 全前端只有 pfnSetErrorCb 一个回调被调（State.h），没有 pfnState*Cb
 * 调用。这些回调用于驱动程序把状态改在运行时背后之后要求运行时重送，而本驱动
 * 在每个设状态入口里立即绑给 pipe，不保留待重送的状态。运行时自己的脏位在
 * 运行时一侧；它重送状态时仍走这四个入口，落进同一批表与 pipe 调用，结果与
 * 初次设置相同。UAV 那一项（pfnStateCsUavCb）同样不调。 */

void APIENTRY
CsSetShaderResources(D3D10DDI_HDEVICE hDevice,                              // IN
                     UINT StartSlot,                                        // IN
                     UINT NumViews,                                         // IN
                     __in_ecount(NumViews)
                        const D3D10DDI_HSHADERRESOURCEVIEW *phShaderResourceView) // IN
{
   LOG_ENTRYPOINT();

   SetShaderResources(MESA_SHADER_COMPUTE, hDevice, StartSlot, NumViews,
                      phShaderResourceView);
}


void APIENTRY
CsSetConstantBuffers(D3D10DDI_HDEVICE hDevice,                          // IN
                     UINT StartSlot,                                    // IN
                     UINT NumBuffers,                                   // IN
                     __in_ecount(NumBuffers)
                        const D3D10DDI_HRESOURCE *phBuffers,            // IN
                     __in_opt const UINT *pFirstConstant,               // IN (optional)
                     __in_opt const UINT *pNumConstants)                // IN (optional)
{
   LOG_ENTRYPOINT();

   SetConstantBuffersRange("CsSetConstantBuffers", MESA_SHADER_COMPUTE,
                           hDevice, StartSlot, NumBuffers,
                           phBuffers, pFirstConstant, pNumConstants);
}


void APIENTRY
CsSetSamplers(D3D10DDI_HDEVICE hDevice,                          // IN
              UINT StartSlot,                                    // IN
              UINT NumSamplers,                                  // IN
              __in_ecount(NumSamplers)
                 const D3D10DDI_HSAMPLER *phSamplers)            // IN
{
   LOG_ENTRYPOINT();

   SetSamplers(MESA_SHADER_COMPUTE, hDevice, StartSlot, NumSamplers, phSamplers);
}


/* ---- 外壳（HS）与域（DS）两个阶段的绑定 ----
 *
 * 八个槽：SetShader / SetShaderResources / SetSamplers / SetConstantBuffers
 * 各两阶段 [SDK: um/d3d10umddi.h]；带类接口的两个入口在下方
 * （pfnHsSetShaderWithIfaces / pfnDsSetShaderWithIfaces [SDK: um/d3d10umddi.h]）。
 * 11.0 新增段；11.1 表里 SetConstantBuffers 两槽换成带窗口的
 * PFND3D11_1DDI_SETCONSTANTBUFFERS（多 pFirstConstant / pNumConstants，其余
 * 六槽类型不变），实现按 11.1 槽的类型写；11.1 起各档函数表都由 Device.cpp 的
 * FillDeviceFuncs11_1 填这几项（DeviceFuncsWddm.cpp 文件头）。
 *
 * SRV / 采样器 / 常量缓冲与 VS / PS / GS / CS 走同一份实现，阶段参数
 * MESA_SHADER_TESS_CTRL / MESA_SHADER_TESS_EVAL：samplers / sampler_views
 * 两张设备表按阶段下标（State.h），常量缓冲逐槽 set_constant_buffer；绑下去
 * 的同时 pipe 驱动置自己的阶段脏位，前端不另存"待绑"状态——与 CS 三个入口
 * （上方）逐句相同。
 *
 * HsSetShader / DsSetShader 按 pipe 的 bind_tcs_state / bind_tes_state 绑，
 * 绑完与 VsSetShader、GsSetShader、PsSetShader 同一处接上 "rasterizer" 的
 * 采样数常量缓冲（RasterCbForShader）：这两个阶段也读采样数（sampleinfo 的
 * rasterizer 一类），不接时读到的是 0。
 * 没有"空外壳 / 空域"作为最后的处理着色器（empty_vs / empty_fs 那种）：D3D11 的
 * HSSetShader(NULL) / CSSetShader(NULL) 都是解绑，绑 NULL 即解绑；创建被拒
 * 的空着色器（handle 为空）CastPipeShader 同样返回 NULL，走同一条路。绑着的
 * 着色器记在 bound_hs / bound_ds（含空着色器，同 bound_cs 的口径）：
 * 绘制前检查"补丁拓扑缺外壳或域"（TessShaderPolicy.h 的 CheckDraw）与 DestroyShader 的忘掉都用
 * 它。屏没有这个阶段（bind 钩子为空；softpipe 与 panfrost 接上 pan-stages
 * 之前即如此）时忽略绑定并写原因（限频），绑 NULL（解绑）没有可落的，
 * 不写。
 *
 * 槽号越界（超过 D3D11 每阶段的槽位数）不绑并写原因（限频）：越界的槽
 * 没有语义，夹进合法范围会改应用的绑定；上限取 SDK 头 d3d11.h 的三个
 * COMMONSHADER_*_SLOT_COUNT（判定在 TessShaderPolicy.h 的 CheckSlotRange，
 * 单测逐值核）。运行时按 DDI 的 _In_range_ 约定只送合法槽位，这里核的是
 * 防御。公共的 SetShaderResources / SetSamplers / SetConstantBuffers 与
 * SetConstantBuffersRange 另按同一份上限截一次（VS / PS / GS / CS 也走这几个
 * 函数，越界的个数同样会盖掉隐藏槽或写出绑定表）；外壳与域的入口已经截过，
 * 第二次一定在界内，不重复写原因。
 *
 * 状态刷新：运行时回调表里外壳与域各 4 项（pfnStateHsSrvCb / pfnStateHs-
 * ShaderCb / pfnStateHsSamplerCb / pfnStateHsConstBufCb 与 DS 同，SDK 头
 * d3d10umddi.h）。本驱动一处也不调，与 VS / PS / GS / CS 相同：
 * 每个设状态入口立即绑给 pipe，不保留待重送的状态；运行时自己的脏位重送
 * 状态时仍走同一批设状态入口，结果与初次设置相同。理由全文见上方 CS 绑定
 * 一段的注释（计算 5 项回调）。
 */

/* 外壳 / 域共用的 SetShader（stage 定 pipe 的 bind 钩子与设备上的记录）。 */
static void
ShaderSetTessShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
                    mesa_shader_stage stage)
{
   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = CastPipeContext(hDevice);
   Shader *pShader = CastShader(hShader);
   const bool hull = stage == MESA_SHADER_TESS_CTRL;
   const char *stage_name = hull ? "hull" : "domain";

   /* 绑 NULL（解绑）把记录清掉；创建被拒的空着色器照记（同 bound_cs 的
    * 口径），绘制的补丁检查按"绑着且 handle 非 0"认有外壳 / 有域。 */
   if (hull)
      pDevice->bound_hs = pShader;
   else
      pDevice->bound_ds = pShader;

   /* 屏没有这一阶段：bind 钩子为空，没有可落的绑定。 */
   if (!(hull ? pipe->bind_tcs_state : pipe->bind_tes_state)) {
      if (pShader) {
         static unsigned log_cnt = 0;
         if (d3d10umd_log_slot(&log_cnt)) {
            DebugPrintf("%sSetShader #%u: hShader=%p: the screen has no %s "
                        "stage (bind hook missing), ignoring\n",
                        hull ? "Hs" : "Ds", log_cnt, pShader, stage_name);
         }
      }
      return;
   }

   if (hull)
      pipe->bind_tcs_state(pipe, CastPipeShader(hShader));
   else
      pipe->bind_tes_state(pipe, CastPipeShader(hShader));

   /* 外壳与域也读 "rasterizer" 的采样数（sampleinfo 的 rasterizer 一类）：与
    * VsSetShader、GsSetShader、PsSetShader 同一处接上采样数常量缓冲，否则
    * 这两个阶段读到的采样数是 0。屏没有这一阶段时上面已返回。 */
   RasterCbForShader(pDevice, pShader, stage);

   /* 换外壳 / 域着色器：按新着色器的计数器映射表重绑该阶段的计数槽（与
    * VsSetShader、GsSetShader、PsSetShader 的同一处；图像槽不随着色器改变）。
    * 输出合并侧把同一批 u# 绑到这两个阶段（Uav.cpp 的 UavBindOutputMerger）。 */
   UavBindCounterSlots(pDevice, stage, pShader);
}

void APIENTRY
HsSetShader(D3D10DDI_HDEVICE hDevice,   // IN
            D3D10DDI_HSHADER hShader)   // IN
{
   LOG_ENTRYPOINT();

   ShaderSetTessShader(hDevice, hShader, MESA_SHADER_TESS_CTRL);
}

void APIENTRY
DsSetShader(D3D10DDI_HDEVICE hDevice,   // IN
            D3D10DDI_HSHADER hShader)   // IN
{
   LOG_ENTRYPOINT();

   ShaderSetTessShader(hDevice, hShader, MESA_SHADER_TESS_EVAL);
}

void APIENTRY
HsSetShaderResources(D3D10DDI_HDEVICE hDevice,                              // IN
                     UINT StartSlot,                                        // IN
                     UINT NumViews,                                         // IN
                     __in_ecount(NumViews)
                        const D3D10DDI_HSHADERRESOURCEVIEW *phShaderResourceViews) // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   NumViews = TessClampSlots(&log_cnt, "HsSetShaderResources",
                             MESA_SHADER_TESS_CTRL, StartSlot, NumViews,
                             d3d10umd_tessshader::MAX_SRV_SLOTS);
   SetShaderResources(MESA_SHADER_TESS_CTRL, hDevice, StartSlot, NumViews,
                      phShaderResourceViews);
}

void APIENTRY
DsSetShaderResources(D3D10DDI_HDEVICE hDevice,                              // IN
                     UINT StartSlot,                                        // IN
                     UINT NumViews,                                         // IN
                     __in_ecount(NumViews)
                        const D3D10DDI_HSHADERRESOURCEVIEW *phShaderResourceViews) // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   NumViews = TessClampSlots(&log_cnt, "DsSetShaderResources",
                             MESA_SHADER_TESS_EVAL, StartSlot, NumViews,
                             d3d10umd_tessshader::MAX_SRV_SLOTS);
   SetShaderResources(MESA_SHADER_TESS_EVAL, hDevice, StartSlot, NumViews,
                      phShaderResourceViews);
}

void APIENTRY
HsSetSamplers(D3D10DDI_HDEVICE hDevice,                          // IN
              UINT StartSlot,                                    // IN
              UINT NumSamplers,                                  // IN
              __in_ecount(NumSamplers)
                 const D3D10DDI_HSAMPLER *phSamplers)            // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   NumSamplers = TessClampSlots(&log_cnt, "HsSetSamplers",
                                MESA_SHADER_TESS_CTRL, StartSlot, NumSamplers,
                                d3d10umd_tessshader::MAX_SAMPLER_SLOTS);
   SetSamplers(MESA_SHADER_TESS_CTRL, hDevice, StartSlot, NumSamplers, phSamplers);
}

void APIENTRY
DsSetSamplers(D3D10DDI_HDEVICE hDevice,                          // IN
              UINT StartSlot,                                    // IN
              UINT NumSamplers,                                  // IN
              __in_ecount(NumSamplers)
                 const D3D10DDI_HSAMPLER *phSamplers)            // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   NumSamplers = TessClampSlots(&log_cnt, "DsSetSamplers",
                                MESA_SHADER_TESS_EVAL, StartSlot, NumSamplers,
                                d3d10umd_tessshader::MAX_SAMPLER_SLOTS);
   SetSamplers(MESA_SHADER_TESS_EVAL, hDevice, StartSlot, NumSamplers, phSamplers);
}

/* SetConstantBuffers 两槽的 11.1 签名（PFND3D11_1DDI_SETCONSTANTBUFFERS，
 * pFirstConstant / pNumConstants 走 CbWindowFor 的窗口规则，与 VS / PS / GS
 * 的 *11_1 同一套）；槽号上限取 API 常量缓冲数（14，槽 14 起是驱动保留的
 * 两个隐藏槽）。 */
void APIENTRY
HsSetConstantBuffers(D3D10DDI_HDEVICE hDevice,                          // IN
                     UINT StartSlot,                                    // IN
                     UINT NumBuffers,                                   // IN
                     __in_ecount(NumBuffers)
                        const D3D10DDI_HRESOURCE *phBuffers,            // IN
                     __in_opt const UINT *pFirstConstant,               // IN
                     __in_opt const UINT *pNumConstants)                // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   NumBuffers = TessClampSlots(&log_cnt, "HsSetConstantBuffers",
                               MESA_SHADER_TESS_CTRL, StartSlot, NumBuffers,
                               d3d10umd_tessshader::MAX_CB_SLOTS);
   SetConstantBuffersRange("HsSetConstantBuffers", MESA_SHADER_TESS_CTRL,
                           hDevice, StartSlot, NumBuffers,
                           phBuffers, pFirstConstant, pNumConstants);
}

void APIENTRY
DsSetConstantBuffers(D3D10DDI_HDEVICE hDevice,                          // IN
                     UINT StartSlot,                                    // IN
                     UINT NumBuffers,                                   // IN
                     __in_ecount(NumBuffers)
                        const D3D10DDI_HRESOURCE *phBuffers,            // IN
                     __in_opt const UINT *pFirstConstant,               // IN
                     __in_opt const UINT *pNumConstants)                // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   NumBuffers = TessClampSlots(&log_cnt, "DsSetConstantBuffers",
                               MESA_SHADER_TESS_EVAL, StartSlot, NumBuffers,
                               d3d10umd_tessshader::MAX_CB_SLOTS);
   SetConstantBuffersRange("DsSetConstantBuffers", MESA_SHADER_TESS_EVAL,
                           hDevice, StartSlot, NumBuffers,
                           phBuffers, pFirstConstant, pNumConstants);
}

/* 带类接口的两个绑定：先写槽 14（IfaceCbBind 的做法不变），再按阶段绑
 * 着色器（SetShaderWithIfaces 的 switch 落到上面的 HsSetShader /
 * DsSetShader）。外壳与域不单独拒空着色器——建入口已按真实现在
 * 检查（拒绝的着色器 handle 为空），非空句柄的私有区是 Shader 加三段签名条目，读不越界。 */
void APIENTRY
HsSetShaderWithIfaces(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
                      UINT NumClassInstances,
                      __in_ecount(NumClassInstances) const UINT *pIfaces,
                      __in_ecount(NumClassInstances)
                         const D3D11DDIARG_POINTERDATA *pPointerData)
{
   LOG_ENTRYPOINT();

   SetShaderWithIfaces(MESA_SHADER_TESS_CTRL, "HsSetShaderWithIfaces", hDevice,
                       hShader, NumClassInstances, pIfaces, pPointerData);
}

void APIENTRY
DsSetShaderWithIfaces(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
                      UINT NumClassInstances,
                      __in_ecount(NumClassInstances) const UINT *pIfaces,
                      __in_ecount(NumClassInstances)
                         const D3D11DDIARG_POINTERDATA *pPointerData)
{
   LOG_ENTRYPOINT();

   SetShaderWithIfaces(MESA_SHADER_TESS_EVAL, "DsSetShaderWithIfaces", hDevice,
                       hShader, NumClassInstances, pIfaces, pPointerData);
}


/* 外壳（hs_5_0）与域（ds_5_0）着色器的建与私有区大小
 *（11.0 新增段的三项；11.1 表里签名又变，按 11.1 槽的类型写，11.1 起各档函数表
 * 都由 Device.cpp 的 FillDeviceFuncs11_1 填这几项）。销毁不分
 * 阶段：运行时对两种着色器都调 pfnDestroyShader，DestroyShader 按阶段调
 * pipe 的 delete_tcs_state / delete_tes_state（本文件上方）。
 *
 * 拒绝口径与 VS / PS / GS 相同：对象先清成空着色器，任何
 * 拒绝出口之后绑定与 DestroyShader 都无害；错误码一律
 * E_OUTOFMEMORY（建着色器的入口只能报这个码），真实原因写日志。程序类型、
 * 阶段能力与签名条数的判定在 TessShaderPolicy.h（单测逐值核）。 */

/* 屏没有这一阶段：pipe 的建状态钩子为空，或屏报的该阶段能力为 0
 *（pipe_shader_caps 的 max_instructions 为 0 表示阶段不支持，softpipe 的
 * 两个阶段两者都缺）。panfrost 接上两个阶段之前同样走这里。 */
static bool
ShaderTessStageMissing(struct pipe_context *pipe, mesa_shader_stage stage)
{
   const bool hook_missing = stage == MESA_SHADER_TESS_CTRL
                                ? pipe->create_tcs_state == NULL
                                : pipe->create_tes_state == NULL;
   return hook_missing ||
          pipe->screen->shader_caps[stage].max_instructions == 0;
}

/* 三段签名（输入、输出、补丁常量）拷进私有区尾部。条目是 11.1 表的
 * D3D11_1DDIARG_SIGNATURE_ENTRY2（含 RegisterComponentType / MinPrecision，
 * 原样保留给翻译层按签名配对用）；数组的内存是
 * CalcPrivateTessellationShaderSize 算进去的运行时分配（Shader 结构体之后，
 * 次序输入、输出、补丁常量，与 TessShaderPolicy.h 的 PrivateSize 同一
 * 布局），对象生命周期内有效，DestroyShader 不释放。条数已按上限核过。 */
static D3D11_1DDIARG_SIGNATURE_ENTRY2 *
ShaderCopyTessSection(D3D11_1DDIARG_SIGNATURE_ENTRY2 *dst,
                      const D3D11_1DDIARG_SIGNATURE_ENTRY2 *src, unsigned num)
{
   if (num) {
      memcpy(dst, src, num * sizeof(*dst));
   }
   return dst + num;
}

static void
ShaderCopyTessSignatures(Shader *pShader,
                         const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *pSignatures)
{
   D3D11_1DDIARG_SIGNATURE_ENTRY2 *entries =
      reinterpret_cast<D3D11_1DDIARG_SIGNATURE_ENTRY2 *>(pShader + 1);

   pShader->tess_input_entries = entries;
   entries = ShaderCopyTessSection(entries, pSignatures->pInputSignature,
                                   pSignatures->NumInputSignatureEntries);
   pShader->tess_num_input_entries = pSignatures->NumInputSignatureEntries;

   pShader->tess_output_entries = entries;
   entries = ShaderCopyTessSection(entries, pSignatures->pOutputSignature,
                                   pSignatures->NumOutputSignatureEntries);
   pShader->tess_num_output_entries = pSignatures->NumOutputSignatureEntries;

   pShader->tess_patch_entries = entries;
   entries = ShaderCopyTessSection(entries, pSignatures->pPatchConstantSignature,
                                   pSignatures->NumPatchConstantSignatureEntries);
   pShader->tess_num_patch_entries = pSignatures->NumPatchConstantSignatureEntries;
}

/* 外壳与域共用的建实现（程序类型与 pipe 钩子按 stage 给）。 */
static void
ShaderCreateTessShader(D3D10DDI_HDEVICE hDevice,                        // IN
                       __in_ecount(pShaderCode[1]) const UINT *pShaderCode, // IN
                       D3D10DDI_HSHADER hShader,                        // IN
                       const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *pSignatures, // IN
                       mesa_shader_stage stage, const char *stage_name,
                       unsigned program_type)
{
   struct pipe_context *pipe = CastPipeContext(hDevice);
   Shader *pShader = CastShader(hShader);

   ShaderObjectInit(pShader, stage);

   /* 程序类型：外壳只收 hs_5_0、域只收 ds_5_0。类型不符的字节码（例如把
    * vs_5_0 送进外壳建入口）在这里回错写类型值；版本门槛（只认 5.0）在
    * 翻译层的头部放行。 */
   const unsigned actual_type =
      pShaderCode ? DECODE_D3D10_SB_TOKENIZED_PROGRAM_TYPE(pShaderCode[0]) : 0u;
   const d3d10umd_tessshader::ProgramVerdict pv =
      d3d10umd_tessshader::CheckProgramType(actual_type, program_type);
   if (!pv.ok) {
      ShaderCreateReject(hDevice, pShader, stage_name, pShaderCode,
                         "bytecode program type %u is not this stage's "
                         "(hs_5_0 / ds_5_0 only)", pv.type);
      return;
   }

   /* 屏没有外壳或域阶段：不建，拒绝并写原因。签名与翻译都往后放——没有
    * 阶段就没有消费者。 */
   if (ShaderTessStageMissing(pipe, stage)) {
      ShaderCreateReject(hDevice, pShader, stage_name, pShaderCode,
                         "screen has no %s stage (create hook or shader caps "
                         "missing)", stage_name);
      return;
   }

   /* 三段签名的条数：每段上限 32（D3D 的寄存器数），越界拒绝写取值。 */
   const d3d10umd_tessshader::SigVerdict sv =
      d3d10umd_tessshader::CheckSignatureCounts(
         pSignatures ? pSignatures->NumInputSignatureEntries : 0u,
         pSignatures ? pSignatures->NumOutputSignatureEntries : 0u,
         pSignatures ? pSignatures->NumPatchConstantSignatureEntries : 0u);
   if (sv.verdict != d3d10umd_tessshader::TESS_SIG_OK) {
      static const char *const section[] = {"input", "output",
                                            "patch constant"};
      ShaderCreateReject(hDevice, pShader, stage_name, pShaderCode,
                         "%s signature has %u entries (max %u)",
                         section[sv.verdict -
                                 d3d10umd_tessshader::TESS_SIG_REJECT_INPUT],
                         sv.num, sv.limit);
      return;
   }
   if (pSignatures) {
      ShaderCopyTessSignatures(pShader, pSignatures);
   }

   /* 翻译与建状态：与 VS / PS / GS 同一失败口径（ShaderCreateFailed）。
    * 外壳与域走带签名的翻译入口，把创建入口收到的
    * 三段签名传进翻译层——普通控制点输入输出在字节码里没有系统值名字，
    * 翻译层按签名配对语义与分量（hull/design.md 的 D11-SM5-HULL-PASS）。
    * 补丁常量与细分因子的落点只取补丁常量段；pSignatures 为 NULL 时翻译
    * 回错，建着色器失败。签名只在本次调用内有效（运行时只在建设备函数调用期间保证有效，
    * 着色器对象上的拷贝在私有区尾部）。 */
   struct Shader_tgsi_info info;
   pShader->state.tokens = Shader_tgsi_translate_tess(pShaderCode,
                                                     pShader->output_mapping,
                                                     pSignatures, &info);
   /* 声明段的输入控制点数记在着色器上（翻译失败或字节码没有声明时为 0），
    * 绘制前的补丁检查（Draw.cpp）读绑着的外壳这份；计数器映射表同样随
    * 元数据记下，绑定时按它接计数缓冲。 */
   ShaderCreateFinish(hDevice, pShader, stage_name, pShaderCode, &info);
}

/* 外壳 / 域共用的私有区大小（一个槽服务两个阶段），11.1 签名
 *（PFND3D11_1DDI_CALCPRIVATETESSELLATIONSHADERSIZE，SDK 头 d3d10umddi.h）。
 * 三段签名拷进对象，私有区把条目区算进去：Shader 结构体之后接三段条目
 *（次序输入、输出、补丁常量，ShaderCopyTessSignatures 同一布局）。条数按
 * 64 位累加（TessShaderPolicy.h 的 PrivateSize），超上限的坏条数无法创建。 */
SIZE_T APIENTRY
CalcPrivateTessellationShaderSize(D3D10DDI_HDEVICE hDevice,             // IN
                                  __in_ecount(pShaderCode[1])
                                     const UINT *pShaderCode,           // IN
                                  __in const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES
                                     *pSignatures)                      // IN
{
   LOG_ENTRYPOINT_RATELIMITED();

   return d3d10umd_tessshader::PrivateSize(
      sizeof(Shader), sizeof(D3D11_1DDIARG_SIGNATURE_ENTRY2),
      pSignatures ? pSignatures->NumInputSignatureEntries : 0u,
      pSignatures ? pSignatures->NumOutputSignatureEntries : 0u,
      pSignatures ? pSignatures->NumPatchConstantSignatureEntries : 0u);
}

/* 建外壳着色器（pfnCreateHullShader，11.0 新增段的槽；11.1 表里签名的
 * 签名结构是 D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES，SDK 头 d3d10umddi.h）。
 * pShaderCode[1] 是字节码的字数（10.x 的 Create*Shader 同一约定）。 */
void APIENTRY
CreateHullShader(D3D10DDI_HDEVICE hDevice,                              // IN
                 __in_ecount(pShaderCode[1]) const UINT *pShaderCode,   // IN
                 D3D10DDI_HSHADER hShader,                              // IN
                 D3D10DDI_HRTSHADER hRTShader,                          // IN
                 __in const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES
                    *pSignatures)                                       // IN
{
   LOG_ENTRYPOINT();
   Dx10ShaderDumpScope dump_scope(pShaderCode, "hull");

   ShaderCreateTessShader(hDevice, pShaderCode, hShader, pSignatures,
                          MESA_SHADER_TESS_CTRL, "hull",
                          d3d10umd_tessshader::PROGRAM_HULL);
}

/* 建域着色器（pfnCreateDomainShader，与外壳同一口径）。 */
void APIENTRY
CreateDomainShader(D3D10DDI_HDEVICE hDevice,                            // IN
                   __in_ecount(pShaderCode[1]) const UINT *pShaderCode, // IN
                   D3D10DDI_HSHADER hShader,                            // IN
                   D3D10DDI_HRTSHADER hRTShader,                        // IN
                   __in const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES
                      *pSignatures)                                     // IN
{
   LOG_ENTRYPOINT();
   Dx10ShaderDumpScope dump_scope(pShaderCode, "domain");

   ShaderCreateTessShader(hDevice, pShaderCode, hShader, pSignatures,
                          MESA_SHADER_TESS_EVAL, "domain",
                          d3d10umd_tessshader::PROGRAM_DOMAIN);
}


/* 11.x 的顶点、几何（含带流输出的）与像素着色器入口收到的是
 * D3D11_1DDIARG_STAGE_IO_SIGNATURES，条目是 D3D11_1DDIARG_SIGNATURE_ENTRY2：比
 * 10.x 的条目多 Stream、RegisterComponentType 与 MinPrecision
 * [SDK: um/d3d10umddi.h]。翻译只看 SystemValue、Register、Mask
 * （裁剪与剔除距离的排布：几何、像素着色器取输入段，顶点、几何着色器取输出段），
 * 先在调用栈上把输入、输出两段转成 10.x 形状，与 10.x 入口走同一条翻译；
 * 翻译结束后不保存。 */
struct StageSignatures11_1 {
   D3D10DDIARG_SIGNATURE_ENTRY input[128];
   D3D10DDIARG_SIGNATURE_ENTRY output[128];
   D3D10DDIARG_STAGE_IO_SIGNATURES signatures;
};

/* 一段签名转成 10.x 形状。条数超过容量、条数非 0 而指针为空时返回 false。 */
static bool
ConvertSignatureEntries11_1(const D3D11_1DDIARG_SIGNATURE_ENTRY2 *source,
                            unsigned count, D3D10DDIARG_SIGNATURE_ENTRY *destination,
                            unsigned capacity)
{
   if (count > capacity || (count && !source))
      return false;
   for (unsigned i = 0; i < count; i++) {
      destination[i].SystemValue = source[i].SystemValue;
      destination[i].Register = source[i].Register;
      destination[i].Mask = source[i].Mask;
   }
   return true;
}

/* source 为 NULL 时 *signatures 为 NULL（排布按字节码的声明求）。转换不了时回
 * false，调用方按建失败拒绝（ShaderRejectSignatures11_1 写两段的条数与指针）。 */
static bool
ConvertStageSignatures11_1(
   const D3D11_1DDIARG_STAGE_IO_SIGNATURES *source,
   StageSignatures11_1 *destination,
   const D3D10DDIARG_STAGE_IO_SIGNATURES **signatures)
{
   *signatures = NULL;
   if (!source)
      return true;
   if (!ConvertSignatureEntries11_1(source->pInputSignature,
                                    source->NumInputSignatureEntries,
                                    destination->input,
                                    ARRAY_SIZE(destination->input)) ||
       !ConvertSignatureEntries11_1(source->pOutputSignature,
                                    source->NumOutputSignatureEntries,
                                    destination->output,
                                    ARRAY_SIZE(destination->output)))
      return false;

   destination->signatures.pInputSignature = destination->input;
   destination->signatures.NumInputSignatureEntries =
      source->NumInputSignatureEntries;
   destination->signatures.pOutputSignature = destination->output;
   destination->signatures.NumOutputSignatureEntries =
      source->NumOutputSignatureEntries;
   *signatures = &destination->signatures;
   return true;
}

/* 签名转换不了时的拒绝：对象先初始化成 stage 的空对象，原因写两段的条数、
 * 容量与指针。 */
static void
ShaderRejectSignatures11_1(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
                           const UINT *pShaderCode, mesa_shader_stage stage,
                           const char *kind,
                           const D3D11_1DDIARG_STAGE_IO_SIGNATURES *pSignatures)
{
   Shader *pShader = CastShader(hShader);
   Dx10ShaderDumpScope dump_scope(pShaderCode, kind);

   ShaderObjectInit(pShader, stage);
   ShaderCreateReject(hDevice, pShader, kind, pShaderCode,
                      "invalid signatures: input entries=%u pointer=%p, output "
                      "entries=%u pointer=%p, capacity=%u",
                      (unsigned)pSignatures->NumInputSignatureEntries,
                      (const void *)pSignatures->pInputSignature,
                      (unsigned)pSignatures->NumOutputSignatureEntries,
                      (const void *)pSignatures->pOutputSignature,
                      (unsigned)ARRAY_SIZE(StageSignatures11_1().input));
}


/* 11.x 接口的着色器私有区大小
 *（PFND3D11_1DDI_CALCPRIVATESHADERSIZE，[SDK: um/d3d10umddi.h]）。 */
SIZE_T APIENTRY
CalcPrivateShaderSize11_1(
   D3D10DDI_HDEVICE hDevice,                                             // IN
   __in_ecount(pShaderCode[1]) const UINT *pShaderCode,                  // IN
   __in const D3D11_1DDIARG_STAGE_IO_SIGNATURES *pSignatures)            // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频），口径同 10.x 的 Calc */
   return sizeof(Shader);
}


/* 11.x 接口的建 VS（PFND3D11_1DDI_CREATEVERTEXSHADER，
 * [SDK: um/d3d10umddi.h]）。10.x 的 CreateVertexShader 不动。 */
void APIENTRY
CreateVertexShader11_1(D3D10DDI_HDEVICE hDevice,                         // IN
                       __in_ecount(pShaderCode[1]) const UINT *pShaderCode,  // IN
                       D3D10DDI_HSHADER hShader,                          // IN
                       D3D10DDI_HRTSHADER hRTShader,                      // IN
                       __in const D3D11_1DDIARG_STAGE_IO_SIGNATURES *pSignatures)  // IN
{
   LOG_ENTRYPOINT();

   StageSignatures11_1 converted = {};
   const D3D10DDIARG_STAGE_IO_SIGNATURES *signatures = NULL;
   if (!ConvertStageSignatures11_1(pSignatures, &converted, &signatures)) {
      ShaderRejectSignatures11_1(hDevice, hShader, pShaderCode,
                                 MESA_SHADER_VERTEX, "vertex", pSignatures);
      return;
   }

   CreateVertexShader(hDevice, pShaderCode, hShader, hRTShader, signatures);
}


/* 11.x 接口的建 GS（PFND3D11_1DDI_CREATEGEOMETRYSHADER，
 * [SDK: um/d3d10umddi.h]）。10.x 的 CreateGeometryShader 不动。 */
void APIENTRY
CreateGeometryShader11_1(D3D10DDI_HDEVICE hDevice,                       // IN
                         __in_ecount(pShaderCode[1]) const UINT *pShaderCode,  // IN
                         D3D10DDI_HSHADER hShader,                        // IN
                         D3D10DDI_HRTSHADER hRTShader,                    // IN
                         __in const D3D11_1DDIARG_STAGE_IO_SIGNATURES *pSignatures)  // IN
{
   LOG_ENTRYPOINT();

   StageSignatures11_1 converted = {};
   const D3D10DDIARG_STAGE_IO_SIGNATURES *signatures = NULL;
   if (!ConvertStageSignatures11_1(pSignatures, &converted, &signatures)) {
      ShaderRejectSignatures11_1(hDevice, hShader, pShaderCode,
                                 MESA_SHADER_GEOMETRY, "geometry", pSignatures);
      return;
   }

   CreateGeometryShader(hDevice, pShaderCode, hShader, hRTShader, signatures);
}


/* 11.x 接口的建 PS（PFND3D11_1DDI_CREATEPIXELSHADER，
 * [SDK: um/d3d10umddi.h]）。10.x 的 CreatePixelShader 不动。 */
void APIENTRY
CreatePixelShader11_1(D3D10DDI_HDEVICE hDevice,                          // IN
                      __in_ecount(pShaderCode[1]) const UINT *pShaderCode,  // IN
                      D3D10DDI_HSHADER hShader,                           // IN
                      D3D10DDI_HRTSHADER hRTShader,                       // IN
                      __in const D3D11_1DDIARG_STAGE_IO_SIGNATURES *pSignatures)  // IN
{
   LOG_ENTRYPOINT();

   StageSignatures11_1 converted = {};
   const D3D10DDIARG_STAGE_IO_SIGNATURES *signatures = NULL;
   if (!ConvertStageSignatures11_1(pSignatures, &converted, &signatures)) {
      ShaderRejectSignatures11_1(hDevice, hShader, pShaderCode,
                                 MESA_SHADER_FRAGMENT, "pixel", pSignatures);
      return;
   }

   CreatePixelShader(hDevice, pShaderCode, hShader, hRTShader, signatures);
}


/* 11.x 接口的 GS 带流输出私有区大小
 *（PFND3D11_1DDI_CALCPRIVATEGEOMETRYSHADERWITHSTREAMOUTPUT，
 * [SDK: um/d3d10umddi.h]——注意 11.1 起这个类型名没有 SIZE 后缀）。接不了的输入
 * 在 CreateGeometryShaderWithStreamOutput11_1 里拒（CalcPrivate 按约定不能失败）。 */
SIZE_T APIENTRY
CalcPrivateGeometryShaderWithStreamOutput11_1(
   D3D10DDI_HDEVICE hDevice,                                             // IN
   __in const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT
      *pCreateGeometryShaderWithStreamOutput,                            // IN
   __in const D3D11_1DDIARG_STAGE_IO_SIGNATURES *pSignatures)            // IN
{
   LOG_ENTRYPOINT();
   return sizeof(Shader);
}


/* 11.x 接口的建 GS 带流输出
 *（PFND3D11_1DDI_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT，[SDK: um/d3d10umddi.h]）。
 * D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT 与 10.x 的差别
 * [SDK: um/d3d10umddi.h 的 D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT]：
 *   - 每条输出声明多了 Stream 字段（多流输出，FL 11_0 特性）；
 *   - StreamOutputStrideInBytes 换成 BufferStridesInBytes 数组 + NumStrides
 *     （每个流输出缓冲一个步长）；
 *   - 多了 RasterizedStream：0..3 = 哪条流送去光栅化，~0u
 *     （D3D11_SO_NO_RASTERIZED_STREAM）= 都不送。
 * 三样都收下：
 *   - 每条声明的流号进 pipe_stream_output_info 的 stream 字段，panfrost 据此
 *     把每个流输出缓冲归到它的流（poly 按流写各自的缓冲、各流分别截断）；
 *   - 每缓冲的步长进 stride[]（不再取 [0] 或按槽的分量数算）；
 *   - RasterizedStream 记到 panfrost 的 CSO 上（panfrost_gs_set_rasterized_
 *     stream），多流的 rast 程序只留这条流的顶点，~0u 全不光栅化。
 * 字节码里的流（EMIT / ENDPRIM 的流号）不由声明管：翻译层核 0～3，越界在
 * 翻译时报错写取值（rk3588gpu-win/docs/d3d11/sm5/gs5/design.md）。
 * 声明条数：API 允许 0～D3D11_SO_STREAM_COUNT * D3D11_SO_OUTPUT_COMPONENT_COUNT
 * = 512 条 [SDK: um/d3d11.h]，超过即拒。空洞条目不占 gallium
 * 的输出，非空洞条目按 PIPE_MAX_SO_OUTPUTS（128）核，在共用实现里做。
 * 拒绝的输入经 ShaderCreateReject（日志写对象句柄、字段与取值，错误码
 * E_OUTOFMEMORY），判定在 GsStreamPolicy.h（单测逐值核）：
 *   - 声明的 Stream 不是 0..3；
 *   - 同一个缓冲槽收到两条不同的流（同一流的多条声明放行；违反时两条流按
 *     各自的偏移写同一个缓冲，写入互相覆盖）；
 *   - RasterizedStream 不是 0..3 也不是 ~0u；
 *   - NumStrides 超过 4，或被写到的缓冲步长为 0、不是 4 的倍数、超过
 *     GsStreamPolicy.h 的步长上限。
 * so_only（没有字节码或字节码是顶点、域着色器的：不带几何着色器的流输出）只收
 * 流 0 的声明——几何阶段之前那一级只有一条流，非 0 流按越界拒。
 * 软件档（只有 softpipe，没有 D3D10UMD_HAVE_PANFROST_OFFER）：声明照收、
 * 步长照填，RasterizedStream 没有人读（软件屏的几何着色器执行里没有这一步，
 * D3D10 没有这个声明，行为不变）。 */
void APIENTRY
CreateGeometryShaderWithStreamOutput11_1(
   D3D10DDI_HDEVICE hDevice,                                             // IN
   __in const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *pData,   // IN
   D3D10DDI_HSHADER hShader,                                             // IN
   D3D10DDI_HRTSHADER hRTShader,                                         // IN
   __in const D3D11_1DDIARG_STAGE_IO_SIGNATURES *pSignatures)            // IN
{
   LOG_ENTRYPOINT();

   /* API 的声明条数上限：4 条流 × 每流 128 个分量 */
   enum { MAX_DECL_ENTRIES = 4u * 128u };

   const UINT *code = pData->pShaderCode;
   Shader *pShader = CastShader(hShader);
   Dx10ShaderDumpScope dump_scope(code, "geometry");

   /* 对象先初始化：下面的拒绝出口都在共用实现之前。 */
   ShaderObjectInit(pShader, MESA_SHADER_GEOMETRY);

   StageSignatures11_1 converted = {};
   const D3D10DDIARG_STAGE_IO_SIGNATURES *signatures = NULL;
   if (!ConvertStageSignatures11_1(pSignatures, &converted, &signatures)) {
      ShaderRejectSignatures11_1(hDevice, hShader, code, MESA_SHADER_GEOMETRY,
                                 "geometry-so", pSignatures);
      return;
   }

   const d3d10umd_tessshader::SoProgramVerdict so_prog =
      d3d10umd_tessshader::CheckSoProgramType(
         code != NULL,
         code ? DECODE_D3D10_SB_TOKENIZED_PROGRAM_TYPE(code[0]) : 0u);
   const bool so_only = so_prog.so_only;

   if (pData->NumEntries > MAX_DECL_ENTRIES) {
      ShaderCreateReject(hDevice, pShader, "geometry-so", code,
                         "stream output NumEntries=%u (D3D11 max %u)",
                         pData->NumEntries, (unsigned)MAX_DECL_ENTRIES);
      return;
   }

   /* 声明抄进纯逻辑判定的输入：字段名与
    * D3D11DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY 一致。 */
   d3d10umd_gsstream::DeclEntry entries[MAX_DECL_ENTRIES];
   for (unsigned i = 0; i < pData->NumEntries; ++i) {
      entries[i].stream = pData->pOutputStreamDecl[i].Stream;
      entries[i].output_slot = pData->pOutputStreamDecl[i].OutputSlot;
      entries[i].register_index = pData->pOutputStreamDecl[i].RegisterIndex;
   }

   const d3d10umd_gsstream::DeclVerdict v = d3d10umd_gsstream::CheckDeclaration(
      entries, pData->NumEntries, pData->BufferStridesInBytes,
      pData->NumStrides, pData->RasterizedStream);
   switch (v.verdict) {
   case d3d10umd_gsstream::GS_DECL_OK:
      break;
   case d3d10umd_gsstream::GS_DECL_REJECT_STREAM:
      ShaderCreateReject(hDevice, pShader, "geometry-so", code,
                         "stream output entry %u Stream=%u (streams are 0..3)",
                         v.entry, v.value);
      return;
   case d3d10umd_gsstream::GS_DECL_REJECT_BUFFER_SHARED:
      ShaderCreateReject(hDevice, pShader, "geometry-so", code,
                         "stream output entry %u: buffer slot %u is fed by "
                         "streams %u and %u (a buffer takes a single stream)",
                         v.entry, v.slot, v.stream_a, v.stream_b);
      return;
   case d3d10umd_gsstream::GS_DECL_REJECT_RASTERIZED:
      ShaderCreateReject(hDevice, pShader, "geometry-so", code,
                         "RasterizedStream=%u (0..3 or NO_RASTERIZED_STREAM)",
                         v.value);
      return;
   case d3d10umd_gsstream::GS_DECL_REJECT_NUM_STRIDES:
      ShaderCreateReject(hDevice, pShader, "geometry-so", code,
                         "stream output NumStrides=%u (driver max %u)",
                         v.value, (unsigned)d3d10umd_gsstream::MAX_BUFFERS);
      return;
   case d3d10umd_gsstream::GS_DECL_REJECT_NO_STRIDE:
      ShaderCreateReject(hDevice, pShader, "geometry-so", code,
                         "stream output buffer slot %u is written but has no "
                         "stride (NumStrides=%u)", v.slot, v.value);
      return;
   case d3d10umd_gsstream::GS_DECL_REJECT_STRIDE:
      ShaderCreateReject(hDevice, pShader, "geometry-so", code,
                         "stream output stride for buffer %u = %u B (multiple "
                         "of 4, 1..%u B)", v.slot, v.value,
                         (unsigned)d3d10umd_gsstream::MAX_STRIDE_DWORDS * 4u);
      return;
   case d3d10umd_gsstream::GS_DECL_REJECT_SLOT:
      ShaderCreateReject(hDevice, pShader, "geometry-so", code,
                         "stream output entry %u OutputSlot=%u (slots 0..%u)",
                         v.entry, v.slot,
                         (unsigned)d3d10umd_gsstream::MAX_BUFFERS - 1u);
      return;
   default:
      ShaderCreateReject(hDevice, pShader, "geometry-so", code,
                         "stream output declaration: unknown verdict %d",
                         (int)v.verdict);
      return;
   }

   /* 不带几何着色器的对象：几何阶段之前那一级（顶点或域）只有流 0，声明的非 0 流
    * 没有去处，按越界拒（写条目号与取值）。 */
   if (so_only) {
      for (unsigned i = 0; i < pData->NumEntries; ++i) {
         if (entries[i].register_index ==
                d3d10umd_gsstream::HOLE_REGISTER_INDEX)
            continue;
         if (entries[i].stream != 0) {
            ShaderCreateReject(hDevice, pShader, "geometry-so", code,
                               "stream output entry %u Stream=%u (no geometry "
                               "shader: the stage before it only has stream 0)",
                               i, entries[i].stream);
            return;
         }
      }
   }

   /* 声明逐条抄成 10.x 结构（流号、步长与 RasterizedStream 走共用实现的
    * 附加参数，不经过 10.x 的结构）。 */
   D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY out_decl[MAX_DECL_ENTRIES];
   for (unsigned i = 0; i < pData->NumEntries; ++i) {
      out_decl[i].OutputSlot = pData->pOutputStreamDecl[i].OutputSlot;
      out_decl[i].RegisterIndex = pData->pOutputStreamDecl[i].RegisterIndex;
      out_decl[i].RegisterMask = pData->pOutputStreamDecl[i].RegisterMask;
   }

   unsigned strides_dwords[d3d10umd_gsstream::MAX_BUFFERS] = {0};
   if (pData->BufferStridesInBytes) {
      for (unsigned k = 0;
           k < pData->NumStrides &&
           k < d3d10umd_gsstream::MAX_BUFFERS; ++k)
         strides_dwords[k] = pData->BufferStridesInBytes[k] / sizeof(float);
   }

   ShaderCreateGeometryShaderWithStreamOutputCommon(
      hDevice, pData->pShaderCode, hShader, hRTShader, out_decl,
      pData->NumEntries,
      (pData->BufferStridesInBytes && pData->NumStrides)
         ? pData->BufferStridesInBytes[0] : 0,
      /* 声明数组按条传（共用实现只读 stream 成员，不依赖成员排布；空洞条目
       * 在共用实现里同样跳过，不占输出）。 */
      entries, strides_dwords, pData->NumStrides,
      true, pData->RasterizedStream, signatures);
}
