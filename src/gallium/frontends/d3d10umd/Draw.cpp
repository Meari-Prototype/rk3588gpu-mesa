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
 * Draw.h --
 *    Functions that render 3D primitives.
 */


#include "Draw.h"
#include "State.h"
#include "Shader.h"
#include "IndirectDrawPolicy.h"
#include "TessShaderPolicy.h"   /* 绘制前的补丁检查 */

#include "Debug.h"

#include "util/box.h"
#include "util/u_draw.h"
#include "util/u_inlines.h"

#include <string.h>

static unsigned
ClampedUAdd(unsigned a,
            unsigned b)
{
   unsigned c = a + b;
   if (c < a) {
      return 0xffffffff;
   }
   return c;
}


/*
 * 绘制前的补丁检查。判定在 TessShaderPolicy.h 的纯函数
 * CheckDraw，四种结论：补丁拓扑缺外壳或缺域、绑着外壳与域而拓扑不是补丁、
 * 外壳声明的输入控制点数（dcl_input_control_point_count，建外壳时记在
 * Shader 上）与拓扑的每补丁控制点数不等——整次不画并写一行原因；其余仍然
 * 画（10.x 与普通管线的行为不变）。"有外壳 / 有域"按绑着且 handle 非 0 认
 *（Shader.cpp 的 ShaderSetTessShader 同一口径）。句柄写驱动侧对象指针，与
 * 绑定入口日志的 hShader=%p 是同一个东西；原因行写拓扑值、两个阶段的句柄与
 * 两个阶段声明的输入控制点数。限频计数按原因分开（StubLog 与 Shader.cpp 的
 * TessClampSlots 的口径）：共用一个计数时，一个原因刷满配额会把其余三个原因
 * 的原因行都吞掉。
 */

static const char *
TessDrawReasonText(d3d10umd_tessshader::DrawCheck verdict)
{
   switch (verdict) {
   case d3d10umd_tessshader::TESS_DRAW_PATCH_NO_HS:
      return "patch topology without a hull shader";
   case d3d10umd_tessshader::TESS_DRAW_PATCH_NO_DS:
      return "patch topology without a domain shader";
   case d3d10umd_tessshader::TESS_DRAW_NOT_PATCH:
      return "hull and domain shaders bound but the topology is not a patch "
             "list";
   case d3d10umd_tessshader::TESS_DRAW_CP_MISMATCH:
      return "hull input control point count differs from the patch topology";
   default:
      return "unknown";
   }
}

static bool
TessDrawAllowed(Device *pDevice, const char *entry)
{
   /* 四种拒绝各一个计数（下标 = 结论 − TESS_DRAW_PATCH_NO_HS）。 */
   static unsigned reject_cnt[d3d10umd_tessshader::TESS_DRAW_CP_MISMATCH];

   const bool hs_bound = pDevice->bound_hs && pDevice->bound_hs->handle;
   const bool ds_bound = pDevice->bound_ds && pDevice->bound_ds->handle;

   const d3d10umd_tessshader::DrawVerdict v =
      d3d10umd_tessshader::CheckDraw(
         pDevice->ia_topology,
         hs_bound,
         (uintptr_t)(void *)pDevice->bound_hs,
         hs_bound ? pDevice->bound_hs->tess_input_cp_count : 0u,
         ds_bound,
         (uintptr_t)(void *)pDevice->bound_ds,
         ds_bound ? pDevice->bound_ds->tess_input_cp_count : 0u);
   if (v.verdict == d3d10umd_tessshader::TESS_DRAW_OK) {
      return true;
   }

   unsigned *const cnt = &reject_cnt[v.verdict -
                                    d3d10umd_tessshader::TESS_DRAW_PATCH_NO_HS];
   if (d3d10umd_log_slot(cnt)) {
      DebugPrintf("%s #%u: tess draw skipped (%s) - topology=%u patch "
                  "vertices=%u hs=%p (input control points %u) ds=%p (input "
                  "control points %u)\n", entry, *cnt,
                  TessDrawReasonText(v.verdict), v.topology, v.patch_vertices,
                  (void *)v.hs_handle, v.hs_cp, (void *)v.ds_handle, v.ds_cp);
   }
   return false;
}


/* stride is required in order to set the element data */
static void
update_velems(Device *pDevice)
{
   if (!pDevice->velems_changed)
      return;

   if(pDevice->element_layout) {
      struct cso_velems_state *state = &pDevice->element_layout->state;
      for (unsigned i = 0; i < state->count; i++)
         state->velems[i].src_stride = pDevice->vertex_strides[state->velems[i].vertex_buffer_index];
      cso_set_vertex_elements(pDevice->cso, state);
   } else {
      /* 没有 input layout（只靠 SV_VertexID 的绘制、或
       * IaSetInputLayout(NULL)）也绑一个 0 元素的 velems，而不是什么都不绑 /
       * 留着上一个：panfrost 每次绘制都解引用 ctx->vertex。 */
      static const struct cso_velems_state no_velems = {};
      cso_set_vertex_elements(pDevice->cso, &no_velems);
   }

   /* gallium：bind_vertex_elements_state 之后、下一次绘制之前必须再
    * set_vertex_buffers（p_context.h） */
   pDevice->vbuffers_changed = true;
   pDevice->velems_changed = false;
}

/*
 * 绘制前的状态收尾：不带几何着色器的流输出按来源阶段挂上声明
 *（ShaderResolveStreamOutVs），顶点元素与顶点缓冲在变化后重交。几何着色器的
 * 绑定全在 GsSetShader 里完成，这里不碰几何槽。
 */
static void
ResolveState(Device *pDevice)
{
   ShaderResolveStreamOutVs(pDevice);

   update_velems(pDevice);

   if (pDevice->vbuffers_changed) {
      cso_set_vertex_buffers(pDevice->cso, PIPE_MAX_ATTRIBS, pDevice->vertex_buffers);
      pDevice->vbuffers_changed = false;
   }
}


/*
 * 建一块 bytes 字节、全部为 0 的 32 位索引缓冲，用于没绑索引缓冲的带索引绘制
 *（规则见 IndirectDrawPolicy.h 的"全零索引缓冲"）。不在主机上另申请同样大的
 * 内存：映射新缓冲整块写 0。新缓冲可能取自驱动的 BO 缓存，内容不保证为 0，
 * 所以必须写。建缓冲或映射失败时写原因并返回 NULL，调用方整次不画。
 * index_count 只用于日志（间接绘制传 0：个数在参数缓冲里，前端不知道）。
 */
static struct pipe_resource *
CreateZeroIndexBuffer(struct pipe_context *pipe,
                      unsigned bytes,
                      unsigned index_count,
                      const char *entry)
{
   static unsigned create_fail_cnt = 0;
   static unsigned map_fail_cnt = 0;

   struct pipe_resource *ib =
      pipe_buffer_create(pipe->screen, PIPE_BIND_INDEX_BUFFER,
                         PIPE_USAGE_IMMUTABLE, bytes);
   if (!ib) {
      if (d3d10umd_log_slot(&create_fail_cnt)) {
         DebugPrintf("%s #%u: creating the zero index buffer failed - "
                     "index count=%u, size=%u B, skipped\n",
                     entry, create_fail_cnt, index_count, bytes);
      }
      return NULL;
   }

   struct pipe_transfer *transfer = NULL;
   void *map = pipe_buffer_map(pipe, ib,
                               PIPE_MAP_WRITE | PIPE_MAP_DISCARD_WHOLE_RESOURCE,
                               &transfer);
   if (!map) {
      if (d3d10umd_log_slot(&map_fail_cnt)) {
         DebugPrintf("%s #%u: mapping the zero index buffer failed - "
                     "index count=%u, size=%u B, skipped\n",
                     entry, map_fail_cnt, index_count, bytes);
      }
      pipe_resource_reference(&ib, NULL);
      return NULL;
   }
   memset(map, 0, bytes);
   pipe_buffer_unmap(pipe, transfer);

   return ib;
}


/*
 * 带索引的间接绘制在 IA 字节偏移非 0 时，把绑着的索引缓冲从偏移起的 bytes
 * 字节拷到一块新缓冲（原因见 IndirectDrawPolicy.h 的
 * ChooseIndirectIndexSource）。拷贝经 resource_copy_region 排在绘制之前，
 * 前端不等 GPU。建缓冲失败时写原因并返回 NULL，调用方整次不画。
 */
static struct pipe_resource *
CopyIndexBufferTail(Device *pDevice,
                    unsigned bytes,
                    const char *entry)
{
   static unsigned create_fail_cnt = 0;

   struct pipe_context *pipe = pDevice->pipe;
   struct pipe_resource *tail =
      pipe_buffer_create(pipe->screen, PIPE_BIND_INDEX_BUFFER,
                         PIPE_USAGE_DEFAULT, bytes);
   if (!tail) {
      if (d3d10umd_log_slot(&create_fail_cnt)) {
         DebugPrintf("%s #%u: creating the copy of the index buffer after the "
                     "IA byte offset failed - ib=%p size=%u B offset=%u, copy "
                     "size=%u B, skipped\n", entry, create_fail_cnt,
                     (void *)pDevice->index_buffer,
                     pDevice->ib_d3d_bytes, pDevice->ib_offset, bytes);
      }
      return NULL;
   }

   struct pipe_box box;
   u_box_1d((int)pDevice->ib_offset, (int)bytes, &box);
   pipe->resource_copy_region(pipe, tail, 0, 0, 0, 0,
                              pDevice->index_buffer, 0, &box);
   return tail;
}


/*
 * DrawIndexed 与 DrawIndexedInstanced 的公共主体。绑着索引缓冲时 IA 字节偏移
 * 按索引宽度换算后加到起始索引上；没绑时改用按 IndexCount 分配的全零索引
 * 缓冲，起始索引取 0（ZeroIndexBufferBytes 的注释）。个数为 0 时不画；
 * 全零缓冲超过上限或无法创建时写原因后不画。
 */
static void
DrawIndexedDirect(Device *pDevice,
                  const char *entry,
                  UINT IndexCount,
                  UINT InstanceCount,
                  UINT StartIndexLocation,
                  INT BaseVertexLocation,
                  UINT StartInstanceLocation)
{
   using namespace d3d10umd_indir;

   static unsigned too_large_cnt = 0;

   struct pipe_resource *zero_ib = NULL;
   struct pipe_draw_info info;
   struct pipe_draw_start_count_bias draw;

   if (!TessDrawAllowed(pDevice, entry)) {
      return;
   }

   assert(pDevice->primitive < MESA_PRIM_COUNT);

   util_draw_init_info(&info);
   info.mode = pDevice->primitive;
   info.primitive_restart = true;
   info.instance_count = InstanceCount;
   info.start_instance = StartInstanceLocation;
   draw.count = IndexCount;
   draw.index_bias = BaseVertexLocation;

   if (pDevice->index_buffer) {
      info.index_size = pDevice->index_size;
      info.restart_index = pDevice->restart_index;
      info.index.resource = pDevice->index_buffer;
      draw.start = ClampedUAdd(StartIndexLocation,
                               pDevice->ib_offset / pDevice->index_size);
   } else {
      const ZeroIbPlan plan = ZeroIndexBufferBytes(IndexCount);
      if (plan.verdict == ZERO_IB_EMPTY) {
         return;
      }
      if (plan.verdict != ZERO_IB_OK) {
         if (d3d10umd_log_slot(&too_large_cnt)) {
            DebugPrintf("%s #%u: no index buffer bound - %s: index count=%u "
                        "start index=%u size=%llu B limit=%llu B, skipped\n",
                        entry, too_large_cnt, ZeroIbVerdictText(plan.verdict),
                        IndexCount, StartIndexLocation,
                        (unsigned long long)plan.bytes,
                        (unsigned long long)ZERO_IB_MAX_BYTES);
         }
         return;
      }
      zero_ib = CreateZeroIndexBuffer(pDevice->pipe, (unsigned)plan.bytes,
                                      IndexCount, entry);
      if (!zero_ib) {
         return;
      }
      info.index_size = ZERO_IB_INDEX_BYTES;
      info.restart_index = 0xffffffff;
      info.index.resource = zero_ib;
      draw.start = 0;
   }

   ResolveState(pDevice);

   pDevice->pipe->draw_vbo(pDevice->pipe, &info, 0, NULL, &draw, 1);

   pipe_resource_reference(&zero_ib, NULL);
}

/*
 * ----------------------------------------------------------------------
 *
 * Draw --
 *
 *    The Draw function draws nonindexed primitives.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
Draw(D3D10DDI_HDEVICE hDevice,   // IN
     UINT VertexCount,           // IN
     UINT StartVertexLocation)   // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);

   if (!TessDrawAllowed(pDevice, "Draw")) {
      return;
   }

   ResolveState(pDevice);

   assert(pDevice->primitive < MESA_PRIM_COUNT);
   util_draw_arrays(pDevice->pipe,
                    pDevice->primitive,
                    StartVertexLocation,
                    VertexCount);
}


/*
 * ----------------------------------------------------------------------
 *
 * DrawIndexed --
 *
 *    The DrawIndexed function draws indexed primitives.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DrawIndexed(D3D10DDI_HDEVICE hDevice,  // IN
            UINT IndexCount,           // IN
            UINT StartIndexLocation,   // IN
            INT BaseVertexLocation)    // IN
{
   LOG_ENTRYPOINT();

   DrawIndexedDirect(CastDevice(hDevice), "DrawIndexed", IndexCount, 1,
                     StartIndexLocation, BaseVertexLocation, 0);
}


/*
 * ----------------------------------------------------------------------
 *
 * DrawInstanced --
 *
 *    The DrawInstanced function draws particular instances
 *    of nonindexed primitives.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DrawInstanced(D3D10DDI_HDEVICE hDevice,      // IN
              UINT VertexCountPerInstance,   // IN
              UINT InstanceCount,            // IN
              UINT StartVertexLocation,      // IN
              UINT StartInstanceLocation)    // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);

   if (!InstanceCount) {
      return;
   }

   if (!TessDrawAllowed(pDevice, "DrawInstanced")) {
      return;
   }

   ResolveState(pDevice);

   assert(pDevice->primitive < MESA_PRIM_COUNT);
   util_draw_arrays_instanced(pDevice->pipe,
                              pDevice->primitive,
                              StartVertexLocation,
                              VertexCountPerInstance,
                              StartInstanceLocation,
                              InstanceCount);
}


/*
 * ----------------------------------------------------------------------
 *
 * DrawIndexedInstanced --
 *
 *    The DrawIndexedInstanced function draws particular
 *    instances of indexed primitives.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DrawIndexedInstanced(D3D10DDI_HDEVICE hDevice,   // IN
                     UINT IndexCountPerInstance, // IN
                     UINT InstanceCount,         // IN
                     UINT StartIndexLocation,    // IN
                     INT BaseVertexLocation,     // IN
                     UINT StartInstanceLocation) // IN
{
   LOG_ENTRYPOINT();

   if (!InstanceCount) {
      return;
   }

   DrawIndexedDirect(CastDevice(hDevice), "DrawIndexedInstanced",
                     IndexCountPerInstance, InstanceCount, StartIndexLocation,
                     BaseVertexLocation, StartInstanceLocation);
}


/*
 * ----------------------------------------------------------------------
 *
 * DrawIndirectArgs --
 *
 *    DrawInstancedIndirect 与 DrawIndexedInstancedIndirect 的公共主体，
 *    indexed 选参数结构与索引状态。D3D11 的两个参数结构
 *   （D3D11_DRAW_INSTANCED_INDIRECT_ARGS 与带索引的
 *    D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS）与 gallium 约定的排布逐字段
 *    相同（IndirectDrawPolicy.h），参数缓冲与偏移原样交给 draw_vbo
 *   （pipe_draw_indirect_info），前端不读参数、不按绑定状态分流。哪些形态
 *    在 GPU 上读参数、哪些在 draw_vbo 开头退到 util_draw_indirect，由驱动按
 *    自身能力决定：
 *      - panfrost v10+：CSF 在 GPU 上读（pan_csf.c 的
 *        csf_launch_draw_indirect_args），几何着色器、细分与顶点阶段写外部内存的
 *        形态由驱动的几何链与细分链按 GPU 上的参数接着做；
 *      - 软件屏（softpipe / llvmpipe）在 draw_vbo 里调 util_draw_indirect 读。
 *
 *    带索引时交哪一块索引缓冲见 IndirectDrawPolicy.h 的
 *    ChooseIndirectIndexSource：没绑索引缓冲按全零索引处理（与直接绘制同一
 *    条规则），IA 字节偏移非 0 时在 GPU 上拷出偏移之后的一段。
 *
 *    拒绝分支（void 入口返回不了错误，记原因后整次不画）：
 *      - 参数句柄不是缓冲资源或缓冲为空；
 *      - 偏移不是 4 的倍数、从偏移起放不下参数结构（IndirectDrawPolicy.h）；
 *      - 补丁状态不对（TessDrawAllowed，与直接绘制同一判定）；
 *      - 全零索引缓冲或偏移之后的拷贝无法创建。
 *
 *    每个原因限频（前 3 次全写，之后每 1024 次一行，d3d10umd_log_slot）。
 * ----------------------------------------------------------------------
 */

static void
DrawIndirectArgs(D3D10DDI_HDEVICE hDevice,                // IN
                 D3D10DDI_HRESOURCE hResource,            // IN
                 UINT AlignedByteOffsetForArgs,           // IN
                 bool indexed)                            // IN
{
   const char *entry = indexed ? "DrawIndexedInstancedIndirect"
                               : "DrawInstancedIndirect";

   using namespace d3d10umd_indir;

   LOG_ENTRYPOINT();

   static unsigned not_buffer_cnt = 0;
   static unsigned bad_range_cnt = 0;

   Device *pDevice = CastDevice(hDevice);
   Resource *args = CastResource(hResource);

   if (!args || !args->resource || args->resource->target != PIPE_BUFFER) {
      if (d3d10umd_log_slot(&not_buffer_cnt)) {
         DebugPrintf("%s #%u: hArgs=%p is not a buffer resource - offset=%u "
                     "skipped\n", entry, not_buffer_cnt, hResource.pDrvPrivate,
                     AlignedByteOffsetForArgs);
      }
      return;
   }

   const IndirVerdict verdict =
      CheckArgsRange(ResourceD3dBytes(args), AlignedByteOffsetForArgs, indexed);
   if (verdict != INDIR_OK) {
      if (d3d10umd_log_slot(&bad_range_cnt)) {
         DebugPrintf("%s #%u: args buffer unusable - offset=%u buffer=%u B, "
                     "%s, hArgs=%p skipped\n", entry, bad_range_cnt,
                     AlignedByteOffsetForArgs, ResourceD3dBytes(args),
                     IndirVerdictText(verdict), hResource.pDrvPrivate);
      }
      return;
   }

   if (!TessDrawAllowed(pDevice, entry)) {
      return;
   }

   assert(pDevice->primitive < MESA_PRIM_COUNT);

   struct pipe_draw_info info;
   util_draw_init_info(&info);
   info.mode = pDevice->primitive;

   /* 前端为这一笔建的索引缓冲（全零或偏移之后的拷贝），绘制后放掉引用；
    * 驱动在批次里另持引用，直到 GPU 用完。 */
   struct pipe_resource *own_ib = NULL;

   if (indexed) {
      const IndirectIndexPlan plan = ChooseIndirectIndexSource(
         pDevice->index_buffer != NULL,
         pDevice->index_buffer ? pDevice->ib_d3d_bytes : 0u,
         pDevice->ib_offset);

      switch (plan.source) {
      case INDEX_SRC_BOUND:
         info.index.resource = pDevice->index_buffer;
         break;
      case INDEX_SRC_TAIL_COPY:
         own_ib = CopyIndexBufferTail(pDevice, plan.copy_bytes, entry);
         if (!own_ib) {
            return;
         }
         info.index.resource = own_ib;
         break;
      case INDEX_SRC_ZERO:
      default:
         own_ib = CreateZeroIndexBuffer(pDevice->pipe,
                                        (unsigned)ZERO_IB_INDIRECT_BYTES, 0u,
                                        entry);
         if (!own_ib) {
            return;
         }
         info.index.resource = own_ib;
         break;
      }

      info.primitive_restart = true;
      if (plan.source == INDEX_SRC_ZERO) {
         info.index_size = ZERO_IB_INDEX_BYTES;
         info.restart_index = 0xffffffff;
      } else {
         info.index_size = pDevice->index_size;
         info.restart_index = pDevice->restart_index;
      }
   }

   ResolveState(pDevice);

   struct pipe_draw_indirect_info indirect;
   memset(&indirect, 0, sizeof indirect);
   indirect.buffer = args->resource;
   indirect.offset = AlignedByteOffsetForArgs;
   indirect.stride = ArgsWordsFor(indexed) * (unsigned)ARGS_ALIGNMENT;
   indirect.draw_count = 1;

   /* draw.start 不用：起始位置在参数缓冲里，由驱动读（util_draw_indirect 用
    * 参数值覆盖 draw.start；panfrost 的 GPU 路径把参数值装进 IDVS 寄存器）。 */
   struct pipe_draw_start_count_bias draw;
   memset(&draw, 0, sizeof draw);

   pDevice->pipe->draw_vbo(pDevice->pipe, &info, 0, &indirect, &draw, 1);

   pipe_resource_reference(&own_ib, NULL);
}


/*
 * ----------------------------------------------------------------------
 *
 * DrawIndexedInstancedIndirect --
 *
 *    带索引的间接绘制（FL 11_0）。参数缓冲里是
 *    D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS 五个字，由驱动读，
 *    见 DrawIndirectArgs。
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DrawIndexedInstancedIndirect(D3D10DDI_HDEVICE hDevice,          // IN
                             D3D10DDI_HRESOURCE hResource,      // IN
                             UINT AlignedByteOffsetForArgs)     // IN
{
   DrawIndirectArgs(hDevice, hResource, AlignedByteOffsetForArgs, true);
}


/*
 * ----------------------------------------------------------------------
 *
 * DrawInstancedIndirect --
 *
 *    非索引的间接绘制（FL 11_0）。参数缓冲里是
 *    D3D11_DRAW_INSTANCED_INDIRECT_ARGS 四个字，由驱动读，
 *    见 DrawIndirectArgs。
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DrawInstancedIndirect(D3D10DDI_HDEVICE hDevice,                 // IN
                      D3D10DDI_HRESOURCE hResource,             // IN
                      UINT AlignedByteOffsetForArgs)            // IN
{
   DrawIndirectArgs(hDevice, hResource, AlignedByteOffsetForArgs, false);
}


/*
 * ----------------------------------------------------------------------
 *
 * DrawAuto --
 *
 *    The DrawAuto function works similarly to the Draw function,
 *    except DrawAuto is used for the special case where vertex
 *    data is written through the stream-output unit and then
 *    recycled as a vertex buffer. The driver determines the number
 *    of primitives, in part, by how much data was written to the
 *    buffer through stream output.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
DrawAuto(D3D10DDI_HDEVICE hDevice)  // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_draw_info info;
   struct pipe_draw_indirect_info indirect;


   if (!pDevice->draw_so_target) {
      LOG_UNSUPPORTED("DrawAuto without a set source buffer!");
      return;
   }

   if (!TessDrawAllowed(pDevice, "DrawAuto")) {
      return;
   }

   assert(pDevice->primitive < MESA_PRIM_COUNT);

   ResolveState(pDevice);

   util_draw_init_info(&info);
   info.mode = pDevice->primitive;
   memset(&indirect, 0, sizeof indirect);
   indirect.count_from_stream_output = pDevice->draw_so_target;

   /* draws 给一个全 0 的（GL 的 DrawTransformFeedback 也这样传，
    * src/mesa/main/draw.c）。传 NULL 时 softpipe 的 draw 模块照样读 draws[0]
    *（draw_pt.c resolve_draw_info），软件档 DrawAuto 访问违例。 */
   struct pipe_draw_start_count_bias draw;
   memset(&draw, 0, sizeof draw);

   pDevice->pipe->draw_vbo(pDevice->pipe, &info, 0, &indirect, &draw, 1);
}
