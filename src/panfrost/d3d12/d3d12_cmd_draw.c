/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-DRAW-DRAW
 */

/*
 * 输入装配与动态状态的实现（模块文档 rk3588gpu-win/docs/d3d12/draw/draws/ 与
 * rk3588gpu-win/docs/d3d12/draw/dynamic-state/）。
 *
 * pfnIaSetTopology（下标 24）、pfnIASetIndexBuffer（45）、
 * pfnIASetVertexBuffers（46）、pfnRsSetViewports（25）、pfnRsSetScissorRects
 * （26）、pfnOmSetBlendFactor（27）、pfnOmSetStencilRef（28）、
 * pfnOmSetFrontAndBackStencilRef（70）、pfnRSSetDepthBias（71）、
 * pfnIASetIndexBufferStripCutValue（72）与 pfnOMSetDepthBounds（51）把参数换算后
 * 存进命令列表内嵌的绘制状
 * 态（struct d3d12_cmd_draw_state，d3d12_cmd_draw.h），只存状态，不写命令缓
 * 冲、不经后端表。状态按需堆分配（首次存参数时，calloc），复位清内容不释放
 * （d3d12_cmd_list.c 的复位路径），销毁时释放；多数只做计算的列表不必付这一
 * 份。十一个入口的先导是 d3d12_cmd_list_bind_target（与根参数十六项、设渲染目标
 * 共用，按转换表核对录制态）；地址换算用设备查找表（d3d12_va_map.h），设备经
 * d3d12_cmd_list_bind_device 取。Bundle 上允许的入口（混合系数、深度范围、模板
 * 参考值两项、深度偏移、条带切断与输入装配等）录成命令包，重放时落到调用方的列表上。
 *
 * 换算（d3d12_draw_rules.h）：索引格式只收 R16_UINT 与 R32_UINT（16 与 32
 * 位），映射成后端表的 D3D12_DRAW_INDEX_TYPE_*；顶点与索引缓冲的 GPU 地址经
 * 查找表换成后端缓冲与缓冲里的偏移，大小截到登记的区间之内（登记的区间减去
 * 视图起点）。地址为 0 的视图是解除（顶点缓冲该槽、索引缓冲整条）；查不到的
 * 地址写一行原因、解除；拓扑存原值。视口与裁剪框在入口里按 vkd3d-proton
 * 换算（Y 翻转、深度钳位、RECT 折成非负的偏移与宽高），个数大于有效上限
 * （multiViewport 与 maxViewports 算出）时只存前几个，刷新时裁剪框再钳到视口
 * 与渲染区域之内；混合系数、深度范围与模板参考值照存，条带切断存 DDI 的原值
 * （表外取值写一次原因、照存）。脏位随每次存参数置上，设管线状态经
 * d3d12_cmd_draw_dirty_graphics 置上全部位。
 *
 * 刷新（d3d12_cmd_draw_flush_dynamic）按脏位把动态状态经后端表"绘制"一节设
 * 进当前命令缓冲，绘制一侧在录制绘制之前调；复位写缺省（视口与裁剪框个数
 * 0、混合系数 1、1、1、1、深度范围 0 与 1、模板参考值正反两面 0、深度偏移
 * 与条带切断没设过）。深度范围只在管线状态打开测试时刷新，无 DSV 时实际交
 * −FLT_MAX 与 +FLT_MAX。深度偏移是动态状态：管线状态的静态三值不进命令缓冲，换管线状态之后按新管
 * 线的值设一次，RSSetDepthBias 设过之后取列表的值，再设同一个管线状态又回到
 * 管线状态的值（VulkanOn12.md的语义）。条带切断同一规则：绘制前的
 * 拓扑一步取"设过取列表值、否则取管线状态 IBStripCutValue"，之后照
 * d3d12_draw_rules.h 判图元重启。
 *
 * 拒绝写对象、字段与取值，同一原因只写第一次、之后计数（tasks/process.md
 * 第 4 节）；存参数成功只在详细开关下写一行。
 *
 * 三个绘制入口（pfnDrawInstanced 下标 2、pfnDrawIndexedInstanced 下标 3 与
 * pfnDispatchMesh 下标 67）的刷新次序在 draw_record 与 dispatch_mesh_record 里
 * 按固定次序逐项写；管线状态与各段着色器（顶点、外壳、域、
 * 几何与像素，外壳与域成对、几何与像素可空）的重交记账在命令列表一方
 * （d3d12_cmd_list_gfx_bound），复位取用新命令缓冲时清空。补片拓扑（33～64）
 * 换 Vulkan 的补丁列表绘制，补丁控制点数（拓扑减 32）是第十项动态状态，随拓扑
 * 或管线状态的变化经后端表的 cmd_set_patch_control_points 设一次。引用到未绑
 * 定槽的属性的格式替换记账在绘制状态（d3d12_cmd_draw.h 的 vaf
 * 两项），与深度模板写入的记账同一类派生值：重交图形状态之后按"有效、空集"
 * 记，复位清掉。
 *
 * 谓词区间：绘制在 D3D12 的名单里。draw_record 处理过 Bundle、放弃个数为 0 的
 * 绘制之后开区间，区间里调 draw_record_body（核对、刷新与录绘制），返回之后关
 * 区间；区间可能结束上一个渲染通道，因此 cover_meta 为假。没有谓词时区间函数
 * 不调后端，录进后端的调用与没有谓词时逐条相同。
 */

#include "d3d12_cmd_draw.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_bundle.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_root.h"
#include "d3d12_cmd_rt.h"
#include "d3d12_cmd_so.h"
#include "d3d12_device.h"
#include "d3d12_draw_rules.h"
#include "d3d12_log.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_resource.h"
#include "d3d12_va_map.h"

#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 取绘制状态（输入装配与动态状态共用一份），还没有时分配（按需：多数列表只
 * 做计算，不必每次建列表都付这一份）。分配失败写一行原因、回空，这一次调用
 * 不改状态；十一个入口共用这里，"只写第一次"的计数以 DDI 入口名（entry）为调
 * 用点，同一个原因在各入口各写第一次。 */
static struct d3d12_cmd_draw_state *
draw_state_allocate(struct d3d12_cmd_list *list, const char *entry)
{
   struct d3d12_cmd_draw_state *state = d3d12_cmd_list_draw_state_rw(list);
   struct d3d12_pipeline_gfx_info info;

   if (state != NULL)
      return state;
   state = calloc(1, sizeof(*state));
   if (state == NULL) {
      d3d12_log_once(entry, "draw state alloc",
                     "%s: command list %p: the %llu-byte draw state "
                     "could not be allocated, the call is ignored",
                     entry, (void *)list,
                     (unsigned long long)sizeof(struct d3d12_cmd_draw_state));
      return NULL;
   }
   state->depth_bounds_min = 0.0f;
   state->depth_bounds_max = 1.0f;
   /* PSO 可能已经在状态分配前设好，当时无法给尚不存在的深度范围置脏。
    * 只有它已经打开测试才在这里补；以后再设 PSO 时原有路径会置全脏。这里取列表
    * 当前设置的管线状态：状态没分配时还没有绘制过，（交给当前命令缓冲的）图形
    * 绑定记账必为空。 */
   if (d3d12_pipeline_gfx_get_info(d3d12_cmd_list_pipeline(list), &info) &&
       info.depth_stencil.depth_bounds_test_enable)
      state->dirty = D3D12_CMD_DRAW_DIRTY_DEPTH_BOUNDS;
   d3d12_cmd_list_draw_state_set(list, state);
   return state;
}

/* 内部设备的图形能力（后端表 gfx_caps）：第一次用到时向后端取一次，记在状态上，
 * 之后按同一份判（视口上限与带邻接的拓扑两处用）。取不到（设备或后端表没有这一
 * 项，或它回假）时写一行原因、记下"取不到"并回空，同一份状态不再取；原因行写出
 * 两处的后果。 */
static const struct d3d12_gfx_caps *
draw_state_gfx_caps(struct d3d12_cmd_list *list,
                    struct d3d12_cmd_draw_state *state, const char *entry)
{
   struct d3d12_device *dev = d3d12_cmd_list_bind_device(list);
   const char *why = NULL;

   if (state->gfx_caps_status == 1)
      return &state->gfx_caps;
   if (state->gfx_caps_status == 2)
      return NULL;
   memset(&state->gfx_caps, 0, sizeof(state->gfx_caps));
   if (dev == NULL || dev->backend == NULL || dev->backend->gfx_caps == NULL)
      why = "the device or the backend table has no gfx caps entry";
   else if (!dev->backend->gfx_caps(dev, &state->gfx_caps))
      why = "the backend gfx caps entry returned false";
   if (why != NULL) {
      d3d12_log_once(entry, "draw gfx caps unavailable",
                     "%s: command list %p: %s, so the viewport and scissor "
                     "limit stays 1 and draws with an adjacency topology are "
                     "skipped (geometryShader cannot be read)",
                     entry, (void *)list, why);
      state->gfx_caps_status = 2;
      return NULL;
   }
   state->gfx_caps_status = 1;
   return &state->gfx_caps;
}

/* 视口与裁剪框的有效上限（d3d12_draw_rules.h 的 d3d12_draw_viewport_limit）：
 * 按 draw_state_gfx_caps 的图形能力算一次，记在状态上，之后按同一份判个数。取不
 * 到图形能力时按 1；multiViewport 没有启用时上限是 1，写一行原因说明缘由。两个
 * 入口共用一份，原因以各自的入口名登记。 */
static uint32_t
draw_state_viewport_limit(struct d3d12_cmd_list *list,
                          struct d3d12_cmd_draw_state *state, const char *entry)
{
   const struct d3d12_gfx_caps *caps;
   uint32_t limit = 1u;

   if (state->viewport_limit != 0)
      return state->viewport_limit;
   caps = draw_state_gfx_caps(list, state, entry);
   if (caps != NULL) {
      limit = d3d12_draw_viewport_limit(caps, D3D12_CMD_DRAW_MAX_VIEWPORTS);
      if (!caps->multi_viewport) {
         D3D12_LOG_ONCE("viewports multi viewport off",
                        "%s: command list %p: multiViewport is not enabled "
                        "in the internal device's gfx caps "
                        "(maxViewports=%u), the viewport and scissor limit "
                        "is 1",
                        entry, (void *)list, (unsigned)caps->max_viewports);
      } else if (limit < 2u) {
         D3D12_LOG_ONCE("viewports max 1",
                        "%s: command list %p: multiViewport is enabled but "
                        "maxViewports=%u, the viewport and scissor limit is "
                        "1",
                        entry, (void *)list, (unsigned)caps->max_viewports);
      }
   }
   state->viewport_limit = limit;
   return limit;
}

/* 一个 GPU 地址的换算：经设备查找表找所在缓冲。地址为 0 回"解除"（out 填空
 * 缓冲）；查不到写一行原因、回"解除"；查得到 *out_buffer、*out_offset 交出
 * 所在堆的 VkBuffer 与地址在其中的偏移，*out_limit 交出从地址到堆末尾的字节数
 * （查找表每个放缓冲的堆一条，视图跨过相邻的放置缓冲时不被截短）。
 * field 是日志行里的字段名（"pDesc" 或槽号）。缺设备与查不到的两行由顶点缓冲
 * 与索引缓冲两个入口共用，计数以 DDI 入口名（entry）为调用点。 */
static bool
draw_state_resolve_address(struct d3d12_cmd_list *list, const char *entry,
                           const char *field, uint64_t address,
                           void **out_buffer, uint64_t *out_offset,
                           uint64_t *out_limit, bool *out_unbind)
{
   struct d3d12_device *dev = d3d12_cmd_list_bind_device(list);
   void *buffer;
   uint64_t offset;
   uint64_t size;

   *out_unbind = false;
   if (address == 0) {
      /* 地址为 0 的视图是解除（D3D12 的空槽）：后端按空缓冲绑定。 */
      *out_buffer = NULL;
      *out_offset = 0;
      *out_limit = 0;
      *out_unbind = true;
      return true;
   }
   if (dev == NULL) {
      d3d12_log_once(entry, "input assembly no device",
                     "%s: command list %p: the device object is gone, %s "
                     "address 0x%016llx cannot be resolved, the slot is "
                     "written empty",
                     entry, (void *)list, field,
                     (unsigned long long)address);
      *out_unbind = true;
      return false;
   }
   if (!d3d12_va_map_lookup(&dev->va_map, address, &buffer, &offset, &size)) {
      d3d12_log_once(entry, "input assembly address not found",
                     "%s: command list %p: %s address 0x%016llx is not inside "
                     "any created buffer, the slot is written empty",
                     entry, (void *)list, field,
                     (unsigned long long)address);
      *out_unbind = true;
      return false;
   }
   *out_buffer = buffer;
   *out_offset = offset;
   /* size 是堆的大小，offset 是地址在堆里的偏移。 */
   *out_limit = size - offset;
   return true;
}

void APIENTRY
d3d12_cmd_list_ia_set_topology(D3D12DDI_HCOMMANDLIST hCommandList,
                               D3D12DDI_PRIMITIVE_TOPOLOGY Topology)
{
   const char *entry = "pfnIaSetTopology";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);
   struct d3d12_cmd_draw_state *state;

   if (list == NULL)
      return;
   /* Bundle：拓扑录成命令包，绘制状态不动（重放时落到调用方的列表上）。 */
   if (d3d12_cmd_bundle_record_ia_set_primitive_topology(list, Topology))
      return;
   state = draw_state_allocate(list, entry);
   if (state == NULL)
      return;

   /* 原值照存：UNDEFINED（0）记"未设"，其余取值的分类、换算与拒绝在刷新与
    * 绘制一侧，补片在绘制一侧换补丁列表并设补丁控制点数（d3d12_draw_rules.h
    * 的分类）。 */
   state->topology = (uint32_t)Topology;
   state->topology_set =
      (unsigned)Topology != D3D12DDI_PRIMITIVE_TOPOLOGY_UNDEFINED;
   state->dirty |= D3D12_CMD_DRAW_DIRTY_TOPOLOGY;
   d3d12_log_verbose("%s: command list %p: topology %u, set=%d", entry,
                     (void *)list, (unsigned)Topology,
                     (int)state->topology_set);
}

void APIENTRY
d3d12_cmd_list_ia_set_index_buffer(D3D12DDI_HCOMMANDLIST hCommandList,
                                   const D3D12DDI_INDEX_BUFFER_VIEW *pDesc)
{
   const char *entry = "pfnIASetIndexBuffer";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);
   struct d3d12_cmd_draw_state *state;
   unsigned bits;
   void *buffer;
   uint64_t offset;
   uint64_t limit;
   bool unbind;

   if (list == NULL)
      return;
   /* Bundle：索引缓冲视图（含解除）录成命令包，绘制状态不动。 */
   if (d3d12_cmd_bundle_record_ia_set_index_buffer(list, pDesc))
      return;
   state = draw_state_allocate(list, entry);
   if (state == NULL)
      return;

   /* 空视图与 0 大小的视图都是解除，照 vkd3d-proton 的 IASetIndexBuffer
    * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:14966-14973]：应用以 0
    * 大小的视图换掉或解除索引缓冲时，随后的带索引绘制不能读到前一个绑定。 */
   if (pDesc == NULL || pDesc->SizeInBytes == 0) {
      state->index_set = false;
      state->index_buffer = NULL;
      state->index_offset = 0;
      state->index_size = 0;
      state->index_type = 0;
      state->dirty |= D3D12_CMD_DRAW_DIRTY_INDEX_BUFFER;
      d3d12_log_verbose("%s: command list %p: index buffer unbound (%s)",
                        entry, (void *)list,
                        pDesc == NULL ? "pDesc is NULL" : "SizeInBytes=0");
      return;
   }

   /* 索引格式只有 R16_UINT 与 R32_UINT 两种。表外取值（含 UNKNOWN）照
    * vkd3d-proton 按 16 位处理（"match observed driver behavior"，调试层拒绝
    * 这类调用但运行时不移除设备）[参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:14975-14988]，
    * 写一行格式取值，同一原因只写第一次。 */
   bits = d3d12_draw_index_bits(pDesc->Format);
   if (bits == 0) {
      D3D12_LOG_ONCE("index buffer format",
                     "%s: command list %p: pDesc->Format=%u is not "
                     "DXGI_FORMAT_R16_UINT (%u) or DXGI_FORMAT_R32_UINT (%u), "
                     "the indices are read as 16-bit",
                     entry, (void *)list, (unsigned)pDesc->Format,
                     (unsigned)DXGI_FORMAT_R16_UINT,
                     (unsigned)DXGI_FORMAT_R32_UINT);
      bits = 16;
   }

   if (!draw_state_resolve_address(list, entry, "pDesc",
                                   (uint64_t)pDesc->BufferLocation, &buffer,
                                   &offset, &limit, &unbind))
      unbind = true;
   if (unbind) {
      /* 地址为 0 与查不到的地址都解除。 */
      state->index_set = false;
      state->index_buffer = NULL;
      state->index_offset = 0;
      state->index_size = 0;
      state->index_type = 0;
      state->dirty |= D3D12_CMD_DRAW_DIRTY_INDEX_BUFFER;
      d3d12_log_verbose("%s: command list %p: index buffer unbound (address "
                        "0x%016llx, format %u)",
                        entry, (void *)list,
                        (unsigned long long)pDesc->BufferLocation,
                        (unsigned)pDesc->Format);
      return;
   }

   state->index_set = true;
   state->index_buffer = buffer;
   state->index_offset = offset;
   /* 大小截到登记的区间之内。 */
   state->index_size =
      (uint64_t)pDesc->SizeInBytes <= limit ? pDesc->SizeInBytes
                                            : (UINT)limit;
   state->index_type = bits == 16 ? D3D12_DRAW_INDEX_TYPE_UINT16
                                  : D3D12_DRAW_INDEX_TYPE_UINT32;
   state->dirty |= D3D12_CMD_DRAW_DIRTY_INDEX_BUFFER;
   d3d12_log_verbose("%s: command list %p: index buffer bound: buffer %p, "
                     "offset=%llu, size=%u, type=%u",
                     entry, (void *)list, buffer,
                     (unsigned long long)state->index_offset,
                     (unsigned)state->index_size,
                     (unsigned)state->index_type);
}

void APIENTRY
d3d12_cmd_list_ia_set_vertex_buffers(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT StartSlot, UINT NumViews,
   const D3D12DDI_VERTEX_BUFFER_VIEW *pViews)
{
   const char *entry = "pfnIASetVertexBuffers";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);
   struct d3d12_cmd_draw_state *state;
   UINT count;
   UINT i;

   if (list == NULL)
      return;

   /* 个数为 0 是合法的空操作：什么也不存、也不分配状态。 */
   if (NumViews == 0) {
      d3d12_log_verbose("%s: command list %p: NumViews=0, nothing stored",
                        entry, (void *)list);
      return;
   }
   if (pViews == NULL) {
      D3D12_LOG_ONCE("vertex buffers null array",
                     "%s: command list %p: invalid argument: pViews is NULL "
                     "but NumViews=%u, the call is ignored",
                     entry, (void *)list, (unsigned)NumViews);
      return;
   }
   if (StartSlot >= D3D12_CMD_DRAW_MAX_VERTEX_BUFFERS) {
      D3D12_LOG_ONCE("vertex buffers start slot",
                     "%s: command list %p: StartSlot=%u is at or above the "
                     "limit %u, the call is ignored",
                     entry, (void *)list, (unsigned)StartSlot,
                     (unsigned)D3D12_CMD_DRAW_MAX_VERTEX_BUFFERS);
      return;
   }

   count = NumViews;
   if (count > D3D12_CMD_DRAW_MAX_VERTEX_BUFFERS - StartSlot) {
      /* 越过 32 个槽：只存放进来的部分（与设渲染目标只存前 8 个同一写法）。
       * 判定用减法不用加法：走到这里 StartSlot 已小于 32，减法不回绕；32 位
       * 加法在 NumViews 接近上限时回绕（例如 31 加 0xFFFFFFFF 得 30），判定
       * 失效、循环按原值逐槽读越出数组的视图。 */
      count = D3D12_CMD_DRAW_MAX_VERTEX_BUFFERS - StartSlot;
      D3D12_LOG_ONCE("vertex buffers over limit",
                     "%s: command list %p: StartSlot=%u plus NumViews=%u "
                     "exceeds the limit %u, the slots above %u are ignored",
                     entry, (void *)list, (unsigned)StartSlot,
                     (unsigned)NumViews,
                     (unsigned)D3D12_CMD_DRAW_MAX_VERTEX_BUFFERS,
                     (unsigned)(StartSlot + count - 1));
   }

   /* Bundle：按截好的个数把视图数组录成一个命令包，绘制状态不动。 */
   if (d3d12_cmd_bundle_record_ia_set_vertex_buffers(list, entry, StartSlot,
                                                     count, pViews))
      return;

   state = draw_state_allocate(list, entry);
   if (state == NULL)
      return;

   for (i = 0; i < count; i++) {
      const D3D12DDI_VERTEX_BUFFER_VIEW *view = &pViews[i];
      struct d3d12_cmd_draw_vertex_buffer *slot = &state->vb[StartSlot + i];
      void *buffer;
      uint64_t offset;
      uint64_t limit;
      bool unbind;
      char field[32];

      /* 逐槽解除再存：地址为 0 与查不到的地址都把该槽写成空。 */
      memset(slot, 0, sizeof(*slot));
      snprintf(field, sizeof(field), "pViews[%u]", (unsigned)i);
      if (!draw_state_resolve_address(list, entry, field,
                                      (uint64_t)view->BufferLocation, &buffer,
                                      &offset, &limit, &unbind))
         unbind = true;
      if (unbind)
         continue;
      slot->buffer = buffer;
      slot->offset = offset;
      /* 大小截到登记的区间之内；大小为 0 照存（后端的绑定接受，绘制一侧的
       * 拒绝按管线状态引用的槽位另判）。 */
      slot->size = (uint64_t)view->SizeInBytes <= limit
                      ? view->SizeInBytes
                      : limit;
      slot->stride = view->StrideInBytes;
   }

   state->dirty |= D3D12_CMD_DRAW_DIRTY_VERTEX_BUFFERS;
   d3d12_log_verbose("%s: command list %p: vertex buffers stored: start=%u, "
                     "count=%u",
                     entry, (void *)list, (unsigned)StartSlot,
                     (unsigned)count);
}

void APIENTRY
d3d12_cmd_list_rs_set_viewports(D3D12DDI_HCOMMANDLIST hCommandList, UINT Count,
                                const D3D12DDI_VIEWPORT *pViewports)
{
   const char *entry = "pfnRsSetViewports";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);
   struct d3d12_cmd_draw_state *state;
   UINT count;

   if (list == NULL)
      return;

   /* 个数为 0 是合法的未设：状态已分配时把个数记 0，没有分配时无事可做
    * （VKD 同样把个数照存，绘制一侧按"个数为 0"拒绝）。 */
   if (Count == 0) {
      state = d3d12_cmd_list_draw_state_rw(list);
      if (state != NULL) {
         state->viewport_count = 0;
         state->dirty |=
            D3D12_CMD_DRAW_DIRTY_VIEWPORTS | D3D12_CMD_DRAW_DIRTY_SCISSORS;
      }
      d3d12_log_verbose("%s: command list %p: Count=0, viewports not set",
                        entry, (void *)list);
      return;
   }
   if (pViewports == NULL) {
      D3D12_LOG_ONCE("viewports null array",
                     "%s: command list %p: invalid argument: pViewports is "
                     "NULL but Count=%u, the call is ignored",
                     entry, (void *)list, (unsigned)Count);
      return;
   }
   state = draw_state_allocate(list, entry);
   if (state == NULL)
      return;

   count = Count;
   {
      const uint32_t limit = draw_state_viewport_limit(list, state, entry);

      if (count > limit) {
         /* 大于有效上限：只存前"上限"个（上限由图形能力算出，完整规则在
          * d3d12_cmd_draw.h）。 */
         count = limit;
         D3D12_LOG_ONCE("viewports over limit",
                        "%s: command list %p: Count=%u exceeds the limit %u, "
                        "only the first %u are stored",
                        entry, (void *)list, (unsigned)Count,
                        (unsigned)limit, (unsigned)limit);
      }
   }
   for (UINT i = 0; i < count; i++) {
      d3d12_draw_viewport_convert(&pViewports[i], &state->viewport[i]);
   }
   state->viewport_count = count;
   /* 交给后端的裁剪框钳在视口之内，视口变了裁剪框跟着重算（vkd3d-proton 的
    * RSSetViewports 同样置裁剪框脏位）。 */
   state->dirty |=
      D3D12_CMD_DRAW_DIRTY_VIEWPORTS | D3D12_CMD_DRAW_DIRTY_SCISSORS;
   d3d12_log_verbose("%s: command list %p: viewports stored: count=%u", entry,
                     (void *)list, (unsigned)count);
}

void APIENTRY
d3d12_cmd_list_rs_set_scissor_rects(D3D12DDI_HCOMMANDLIST hCommandList,
                                    UINT Count, const D3D12DDI_RECT *pRects)
{
   const char *entry = "pfnRsSetScissorRects";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);
   struct d3d12_cmd_draw_state *state;
   UINT count;

   if (list == NULL)
      return;

   if (Count == 0) {
      state = d3d12_cmd_list_draw_state_rw(list);
      if (state != NULL) {
         state->scissor_count = 0;
         state->dirty |= D3D12_CMD_DRAW_DIRTY_SCISSORS;
      }
      d3d12_log_verbose("%s: command list %p: Count=0, scissors not set",
                        entry, (void *)list);
      return;
   }
   if (pRects == NULL) {
      D3D12_LOG_ONCE("scissors null array",
                     "%s: command list %p: invalid argument: pRects is NULL "
                     "but Count=%u, the call is ignored",
                     entry, (void *)list, (unsigned)Count);
      return;
   }
   state = draw_state_allocate(list, entry);
   if (state == NULL)
      return;

   count = Count;
   {
      const uint32_t limit = draw_state_viewport_limit(list, state, entry);

      if (count > limit) {
         /* 与视口同一份有效上限，只存前"上限"个。 */
         count = limit;
         D3D12_LOG_ONCE("scissors over limit",
                        "%s: command list %p: Count=%u exceeds the limit %u, "
                        "only the first %u are stored",
                        entry, (void *)list, (unsigned)Count,
                        (unsigned)limit, (unsigned)limit);
      }
   }
   for (UINT i = 0; i < count; i++) {
      d3d12_draw_scissor_convert(&pRects[i], &state->scissor[i]);
   }
   state->scissor_count = count;
   state->dirty |= D3D12_CMD_DRAW_DIRTY_SCISSORS;
   d3d12_log_verbose("%s: command list %p: scissors stored: count=%u", entry,
                     (void *)list, (unsigned)count);
}

void APIENTRY
d3d12_cmd_list_om_set_blend_factor(D3D12DDI_HCOMMANDLIST hCommandList,
                                   const FLOAT pBlendFactor[4])
{
   const char *entry = "pfnOmSetBlendFactor";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);
   struct d3d12_cmd_draw_state *state;

   if (list == NULL)
      return;
   if (pBlendFactor == NULL) {
      D3D12_LOG_ONCE("blend factor null array",
                     "%s: command list %p: invalid argument: pBlendFactor is "
                     "NULL, the call is ignored",
                     entry, (void *)list);
      return;
   }
   /* Bundle：四个浮点录成命令包，绘制状态不动。 */
   if (d3d12_cmd_bundle_record_om_set_blend_factor(list, pBlendFactor))
      return;
   state = draw_state_allocate(list, entry);
   if (state == NULL)
      return;

   /* 四个浮点照存：D3D12 的混合系数不钳位，Vulkan 一侧原样收。 */
   memcpy(state->blend_constants, pBlendFactor,
          sizeof(state->blend_constants));
   state->dirty |= D3D12_CMD_DRAW_DIRTY_BLEND_CONSTANTS;
   d3d12_log_verbose("%s: command list %p: blend constants stored: %g, %g, "
                     "%g, %g",
                     entry, (void *)list, (double)pBlendFactor[0],
                     (double)pBlendFactor[1], (double)pBlendFactor[2],
                     (double)pBlendFactor[3]);
}

void APIENTRY
d3d12_cmd_list_om_set_depth_bounds(D3D12DDI_HCOMMANDLIST hCommandList,
                                   FLOAT Min, FLOAT Max)
{
   const char *entry = "pfnOMSetDepthBounds";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);
   struct d3d12_cmd_draw_state *state;

   if (list == NULL)
      return;
   /* Bundle：两个浮点录成命令包，重放时落到调用方的列表上。 */
   if (d3d12_cmd_bundle_record_om_set_depth_bounds(list, Min, Max))
      return;
   state = draw_state_allocate(list, entry);
   if (state == NULL)
      return;

   /* 运行时已经替换 NaN；这里不钳位，倒置界限也原样保留。 */
   state->depth_bounds_min = Min;
   state->depth_bounds_max = Max;
   state->dirty |= D3D12_CMD_DRAW_DIRTY_DEPTH_BOUNDS;
   d3d12_log_verbose("%s: command list %p: depth bounds stored: %g, %g",
                     entry, (void *)list, (double)Min, (double)Max);
}

void APIENTRY
d3d12_cmd_list_om_set_stencil_ref(D3D12DDI_HCOMMANDLIST hCommandList,
                                  UINT StencilRef)
{
   const char *entry = "pfnOmSetStencilRef";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);
   struct d3d12_cmd_draw_state *state;

   if (list == NULL)
      return;
   /* Bundle：参考值录成命令包，绘制状态不动。 */
   if (d3d12_cmd_bundle_record_om_set_stencil_ref(list, StencilRef))
      return;
   state = draw_state_allocate(list, entry);
   if (state == NULL)
      return;

   state->stencil_ref_front = StencilRef;
   state->stencil_ref_back = StencilRef;
   state->dirty |= D3D12_CMD_DRAW_DIRTY_STENCIL_REFERENCE;
   d3d12_log_verbose("%s: command list %p: stencil reference stored: %u",
                     entry, (void *)list, (unsigned)StencilRef);
}

void APIENTRY
d3d12_cmd_list_om_set_front_and_back_stencil_ref(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT FrontStencilRef,
   UINT BackStencilRef)
{
   const char *entry = "pfnOmSetFrontAndBackStencilRef";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);
   struct d3d12_cmd_draw_state *state;

   if (list == NULL)
      return;
   /* Bundle：两面的参考值录成命令包，绘制状态不动（重放落到调用方列表上）。 */
   if (d3d12_cmd_bundle_record_om_set_front_and_back_stencil_ref(
          list, FrontStencilRef, BackStencilRef))
      return;
   state = draw_state_allocate(list, entry);
   if (state == NULL)
      return;

   /* 正反两面各存一份（无值核对：模板参考值是 8 位掩码，D3D12 不钳位）。 */
   state->stencil_ref_front = FrontStencilRef;
   state->stencil_ref_back = BackStencilRef;
   state->dirty |= D3D12_CMD_DRAW_DIRTY_STENCIL_REFERENCE;
   d3d12_log_verbose("%s: command list %p: stencil reference stored: front "
                     "%u, back %u",
                     entry, (void *)list, (unsigned)FrontStencilRef,
                     (unsigned)BackStencilRef);
}

void APIENTRY
d3d12_cmd_list_rs_set_depth_bias(D3D12DDI_HCOMMANDLIST hCommandList,
                                 FLOAT DepthBias, FLOAT DepthBiasClamp,
                                 FLOAT SlopeScaledDepthBias)
{
   const char *entry = "pfnRSSetDepthBias";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);
   struct d3d12_cmd_draw_state *state;

   if (list == NULL)
      return;
   /* Bundle：三个浮点录成命令包，绘制状态不动。 */
   if (d3d12_cmd_bundle_record_rs_set_depth_bias(list, DepthBias, DepthBiasClamp,
                                                 SlopeScaledDepthBias))
      return;
   state = draw_state_allocate(list, entry);
   if (state == NULL)
      return;

   /* 三个浮点照存，浮点不核（NaN 照交，与 vkd3d-proton 相同）。设过之后刷新取
    * 这三个值，直到下一次换管线状态清掉"设过"。 */
   state->depth_bias_set = true;
   state->depth_bias_constant = DepthBias;
   state->depth_bias_clamp = DepthBiasClamp;
   state->depth_bias_slope = SlopeScaledDepthBias;
   state->dirty |= D3D12_CMD_DRAW_DIRTY_DEPTH_BIAS;
   d3d12_log_verbose("%s: command list %p: depth bias stored: constant %g, "
                     "clamp %g, slope %g",
                     entry, (void *)list, (double)DepthBias,
                     (double)DepthBiasClamp, (double)SlopeScaledDepthBias);
}

void APIENTRY
d3d12_cmd_list_ia_set_index_buffer_strip_cut_value(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE IBStripCutValue)
{
   const char *entry = "pfnIASetIndexBufferStripCutValue";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);
   struct d3d12_cmd_draw_state *state;

   if (list == NULL)
      return;
   /* Bundle：原值录成命令包，绘制状态不动。 */
   if (d3d12_cmd_bundle_record_ia_set_index_buffer_strip_cut_value(
          list, IBStripCutValue))
      return;
   state = draw_state_allocate(list, entry);
   if (state == NULL)
      return;

   /* 值照存：0 禁用、1 是 0xFFFF、2 是 0xFFFFFFFF。表外的取值照存、写一次原因，
    * 绘制前的拓扑一步按现有判定当"不重启、不符"处理（d3d12_draw_strip_cut_restart
    * 对表外值回 restart 假、mismatch 真）。 */
   if (IBStripCutValue != D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED &&
       IBStripCutValue != D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF &&
       IBStripCutValue != D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF) {
      D3D12_LOG_ONCE("strip cut value outside table",
                     "%s: command list %p: IBStripCutValue=%u is outside the "
                     "table (0 disabled, 1 0xFFFF, 2 0xFFFFFFFF), it is stored "
                     "as is and primitive restart stays off",
                     entry, (void *)list, (unsigned)IBStripCutValue);
   }
   state->strip_cut_set = true;
   state->strip_cut_value = (uint32_t)IBStripCutValue;
   /* 条带切断在绘制前的拓扑一步判：置拓扑脏位使它重算。 */
   state->dirty |= D3D12_CMD_DRAW_DIRTY_TOPOLOGY;
   d3d12_log_verbose("%s: command list %p: index buffer strip cut value "
                     "stored: %u",
                     entry, (void *)list, (unsigned)IBStripCutValue);
}

void APIENTRY
d3d12_cmd_list_set_view_instance_mask(D3D12DDI_HCOMMANDLIST hCommandList,
                                      UINT Mask)
{
   const char *entry = "pfnSetViewInstanceMask";
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, entry);
   struct d3d12_cmd_draw_state *state;
   struct d3d12_vinst_state vinst;

   if (list == NULL)
      return;
   /* Bundle：掩码录成命令包，绘制状态不动（重放落到调用方列表上）。 */
   if (d3d12_cmd_bundle_record_set_view_instance_mask(list, (uint32_t)Mask))
      return;
   state = draw_state_allocate(list, entry);
   if (state == NULL)
      return;

   /* 全部 32 位照存（无条件核对）；取有效层掩码时只看低 ViewInstanceCount 位
    * （d3d12_vinst_effective_mask）。 */
   state->view_instance_mask = (uint32_t)Mask;
   /* 管线状态带掩码标志时置图形脏：下一次绘制按新掩码重选变体。变体下标换
    * 了要重交五段与图形状态，因此把已交的（管线状态，变体下标）记账清掉。不
    * 带掩码标志的管线状态下掩码不影响这次绘制，不动作。逐视图展开的管线状态
    * 每次绘制按掩码逐个绑视图的着色器，也不动作。 */
   if (d3d12_pipeline_gfx_view_instancing(d3d12_cmd_list_pipeline(list),
                                          &vinst) &&
       vinst.mask_enabled && !vinst.per_view)
      d3d12_cmd_list_gfx_bound_set(list, NULL, 0);
   d3d12_log_verbose("%s: command list %p: view instance mask stored: 0x%08x",
                     entry, (void *)list, (unsigned)Mask);
}

/* ---- 绘制 ---------------------------------------------------------------------- */

/* 带邻接的拓扑要内部设备启用 geometryShader：Vulkan 只允许启用了这项特性的设备
 * 用四种 *_WITH_ADJACENCY 拓扑（VkPipelineInputAssemblyStateCreateInfo 的
 * VUID-...-topology-00429），PanVK 也只在它启用时为带邻接的拓扑绑内部直通几何
 * 着色器；未启用（例如 RK_VK_GS=0）时按不带邻接的模式画，邻接顶点会被当作图元
 * 的顶点画出来。图形能力取自 draw_state_gfx_caps（每份状态取一次）：取不到时
 * 那里已写原因，这里回假；geometryShader 未启用时写原因（入口、列表、拓扑原值、
 * 字段与取值）并回假，调用方跳过这次绘制。 */
static bool
draw_adjacency_supported(struct d3d12_cmd_list *list,
                         struct d3d12_cmd_draw_state *state, const char *entry,
                         unsigned topology)
{
   const struct d3d12_gfx_caps *caps = draw_state_gfx_caps(list, state, entry);

   if (caps == NULL)
      return false;
   if (!caps->geometry_shader) {
      d3d12_log_once(entry, "draw adjacency without geometry shader",
                     "%s: command list %p: topology %u has adjacency but the "
                     "internal device reports geometryShader=FALSE in "
                     "gfx_caps, Vulkan forbids adjacency topologies then, the "
                     "draw is skipped",
                     entry, (void *)list, topology);
      return false;
   }
   return true;
}

/* 一个绑定附件的采样数；0 表示该槽没有附件。渲染目标、深度模板的 56 字节记录
 * （d3d12_texture_view.h）不带采样数，从记录里的资源地址取资源描述（资源模块
 * 的只读查询，d3d12_resource.h）。描述取不到时返回 0，调用方跳过这一个槽（不因
 * 记录不全拒绝绘制）。 */
static unsigned
draw_attachment_samples(const struct d3d12_texture_target_record *record)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   unsigned count;

   if (record->view == 0 || record->resource == 0)
      return 0;
   desc = d3d12_resource_desc(
      (const struct d3d12_resource *)(uintptr_t)record->resource);
   if (desc == NULL)
      return 0;
   /* D3D12 的 SampleDesc.Count 为 0 表示 1（管线状态一侧同一口径）。 */
   count = desc->SampleDesc.Count;
   return count == 0 ? 1 : count;
}

/* 绑定的附件的采样数与管线状态是否相符。不符时回真，*out_slot 是槽位号、
 * *out_is_dsv 表示该槽是深度模板、*out_samples 是附件的采样数。空槽跳过。 */
static bool
draw_attachment_sample_mismatch(const struct d3d12_cmd_rt_targets *targets,
                                unsigned pipeline_samples, unsigned *out_slot,
                                bool *out_is_dsv, unsigned *out_samples)
{
   unsigned i;

   if (targets == NULL)
      return false;
   for (i = 0; i < targets->rt_count && i < D3D12_CMD_RT_MAX_RENDER_TARGETS;
        i++) {
      unsigned samples = draw_attachment_samples(&targets->rt[i]);

      if (samples != 0 && samples != pipeline_samples) {
         *out_slot = i;
         *out_is_dsv = false;
         *out_samples = samples;
         return true;
      }
   }
   if (targets->has_dsv) {
      unsigned samples = draw_attachment_samples(&targets->dsv);

      if (samples != 0 && samples != pipeline_samples) {
         *out_slot = 0;
         *out_is_dsv = true;
         *out_samples = samples;
         return true;
      }
   }
   return false;
}

/* 绑定的附件层数是否少于视图掩码选中的最高层加 1。少于时回真，*out_slot 是
 * 槽位号、*out_is_dsv 表示该槽是深度模板、*out_layers 是附件的层数。空槽跳过。
 * 多视图通道的 viewMask 里的每一位都指向附件的一个数组层，层数不够时 Vulkan
 * 的 viewMask 越出附件的层数（renderpass.adoc 的 viewMask-06128）。 */
static bool
draw_layer_count_short(const struct d3d12_cmd_rt_targets *targets,
                       uint32_t needed_layers, unsigned *out_slot, bool *out_is_dsv,
                       unsigned *out_layers)
{
   unsigned i;

   if (targets == NULL)
      return false;
   for (i = 0; i < targets->rt_count && i < D3D12_CMD_RT_MAX_RENDER_TARGETS;
        i++) {
      if (targets->rt[i].view != 0 && targets->rt[i].layer_count < needed_layers) {
         *out_slot = i;
         *out_is_dsv = false;
         *out_layers = (unsigned)targets->rt[i].layer_count;
         return true;
      }
   }
   if (targets->has_dsv && targets->dsv.view != 0 &&
       targets->dsv.layer_count < needed_layers) {
      *out_slot = 0;
      *out_is_dsv = true;
      *out_layers = (unsigned)targets->dsv.layer_count;
      return true;
   }
   return false;
}

/* 把管线状态第 variant 份的图形着色器绑进当前命令缓冲。顶点管线交五段（外壳与
 * 域两段没有细分段时是空指针，外壳与域成对）；网格管线交任务、网格与片元三段
 * （任务段与片元段可空，顶点、外壳、域与几何段为空）。不记"已交"：完整重交时
 * 图形状态还要随后交，记账由调用方在全部成功之后写。后端缺这一项或它失败时写
 * 原因（入口、列表、返回码、管线状态、变体下标与各段指针），按后端失败处理并回
 * 假。 */
static bool
draw_bind_shaders(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                  struct d3d12_cmd_list *list, struct d3d12_device *dev,
                  void *cmdbuf, const void *pipeline, unsigned variant)
{
   const bool has_mesh = d3d12_pipeline_gfx_has_mesh(pipeline);
   void *vertex_shader =
      has_mesh ? NULL
               : d3d12_pipeline_gfx_get_vertex_shader_variant(pipeline, variant);
   void *task_shader =
      has_mesh
         ? d3d12_pipeline_gfx_get_task_shader_variant(pipeline, variant)
         : NULL;
   void *mesh_shader =
      has_mesh
         ? d3d12_pipeline_gfx_get_mesh_shader_variant(pipeline, variant)
         : NULL;
   void *hull_shader =
      has_mesh ? NULL
               : d3d12_pipeline_gfx_get_hull_shader_variant(pipeline, variant);
   void *domain_shader =
      has_mesh ? NULL
               : d3d12_pipeline_gfx_get_domain_shader_variant(pipeline, variant);
   void *geometry_shader =
      has_mesh ? NULL
               : d3d12_pipeline_gfx_get_geometry_shader_variant(pipeline,
                                                                variant);
   void *fragment_shader =
      d3d12_pipeline_gfx_get_fragment_shader_variant(pipeline, variant);
   HRESULT hr;

   if (dev->backend == NULL || dev->backend->cmd->cmd_bind_gfx_shaders == NULL) {
      d3d12_log_once(entry, "draw no bind shaders backend",
                     "%s: command list %p: this build has no backend to bind "
                     "the graphics shaders, the draw is not recorded",
                     entry, (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = dev->backend->cmd->cmd_bind_gfx_shaders(dev, cmdbuf, vertex_shader,
                                           task_shader, mesh_shader,
                                           hull_shader, domain_shader,
                                           geometry_shader, fragment_shader);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "draw bind shaders failed",
                     "%s: command list %p: backend cmd_bind_gfx_shaders "
                     "returned HRESULT 0x%08lx (pipeline state %p, variant "
                     "%u, mesh %d, vertex shader %p, task shader %p, mesh "
                     "shader %p, hull shader %p, domain shader %p, geometry "
                     "shader %p, fragment shader %p), the draw is not recorded",
                     entry, (void *)list, (unsigned long)hr, pipeline,
                     variant, (int)has_mesh, vertex_shader, task_shader,
                     mesh_shader, hull_shader, domain_shader, geometry_shader,
                     fragment_shader);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   return true;
}

/* 逐视图展开换视图：同一份管线状态的另一份着色器。只换五段着色器：各份的图形
 * 状态相同（视图掩码都是 0），命令缓冲里的动态状态、顶点输入与根参数照旧有效。
 * 逐视图展开的管线状态没有流输出（建立时拒绝），换着色器时变换反馈不在活动。 */
enum d3d12_cmd_draw_view_step
d3d12_cmd_draw_next_view(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                         struct d3d12_cmd_list *list, struct d3d12_device *dev,
                         void *cmdbuf, const void *pipeline)
{
   struct d3d12_cmd_draw_state *state = d3d12_cmd_list_draw_state_rw(list);
   unsigned variant;

   if (state == NULL || state->view_loop_next >= state->view_loop_count)
      return D3D12_CMD_DRAW_VIEWS_DONE;
   variant = state->view_loop_variant[state->view_loop_next++];
   if (!draw_bind_shaders(hCommandList, entry, list, dev, cmdbuf, pipeline,
                          variant)) {
      state->view_loop_count = 0;
      state->view_loop_next = 0;
      return D3D12_CMD_DRAW_VIEW_FAILED;
   }
   d3d12_cmd_list_gfx_bound_set(list, pipeline, variant);
   d3d12_log_verbose("%s: command list %p: variant %u of pipeline state %p "
                     "bound for the next per-view draw",
                     entry, (void *)list, variant, pipeline);
   return D3D12_CMD_DRAW_VIEW_BOUND;
}

/* 绘制前的公共准备：三个绘制入口与间接绘制共用的一段。调用方已经取到录制目
 * 标（d3d12_cmd_list_draw_target，不结束通道）并处理过 Bundle；indexed 表示
 * 这次绘制带索引；ovr 是间接执行改状态的签名给出的两处覆盖（直接绘制传空）。
 * 先核拒绝（写原因、跳过、不进出错态），再按次序刷新：管线状
 * 态与两段着色器 → 拓扑与条带切断 → 顶点与索引缓冲 → 动态状态 → 只读 DSV 下
 * 的写入 → 图形根参数上传。视图实例化的有效层掩码与变体下标在拒绝之后、开渲染
 * 通道之前算出（d3d12_vinst_rules.h）：掩码为 0 或附件的层数不足时跳过这次绘
 * 制。开渲染通道在核对之后、刷新之前，带着算出的掩码。每一步成功清它的脏位
 * （或记账），后端失败按 d3d12_cmd_list_backend_failed 处理并停下，后续的脏位
 * 保留给下一次绘制。
 *
 * 函数可能结束并重开渲染通道。回真时通道开着、全部状态已经刷新进当前命令缓
 * 冲，out_pipeline 是这次绘制用的图形管线状态；回假表示这次绘制不录（拒绝或
 * 后端失败），调用方直接返回。 */
bool
d3d12_cmd_draw_prepare(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                       struct d3d12_cmd_list *list, struct d3d12_device *dev,
                       void *cmdbuf, bool indexed,
                       const struct d3d12_cmd_draw_override *ovr,
                       const void **out_pipeline)
{
   const void *pipeline;
   struct d3d12_pipeline_gfx_info info;
   const struct d3d12_vinst_state *vinst;
   struct d3d12_root_state *rsig_state;
   struct d3d12_root_signature_layout list_rsig;
   struct d3d12_cmd_draw_state *state;
   const struct d3d12_cmd_rt_targets *targets;
   enum d3d12_draw_topology_class cls = D3D12_DRAW_TOPOLOGY_UNDEFINED;
   uint32_t view_mask = 0;
   bool layered;
   bool has_mesh;
   unsigned variant = 0;
   unsigned i;
   HRESULT hr;

   /* 管线状态：没有设置，或存下的句柄不是建成的图形管线状态时写原因、跳过。 */
   pipeline = d3d12_cmd_list_pipeline(list);
   if (pipeline == NULL) {
      d3d12_log_once(entry, "draw without pipeline state",
                     "%s: command list %p: no pipeline state is set, the "
                     "draw is skipped",
                     entry, (void *)list);
      return false;
   }
   if (!d3d12_pipeline_gfx_get_info(pipeline, &info)) {
      d3d12_log_once(entry, "draw pipeline state not created",
                     "%s: command list %p: pipeline state %p is not a created "
                     "graphics pipeline state, the draw is skipped",
                     entry, (void *)list, pipeline);
      return false;
   }
   vinst = &info.view_instancing;
   /* 网格管线跳过顶点缓冲、索引缓冲与输入装配（拓扑、条带切断、补丁控制点数与
    * 属性格式替换）：输入布局、IBStripCutValue 与 PrimitiveTopologyType 不参与
    * 网格管线，拓扑由网格段的输出决定。其余准备（根参数、描述符、渲染目标、
    * 视口、谓词、视图实例化与各段着色器）与顶点管线相同。 */
   has_mesh = info.has_mesh;

   /* 图形根签名摘要四项核对（与派发同一口径：按摘要不按对象指针）。 */
   rsig_state = d3d12_cmd_list_gfx_root_state_rw(list);
   if (rsig_state == NULL || rsig_state->signature == NULL) {
      d3d12_log_once(entry, "draw without root signature",
                     "%s: command list %p: no graphics root signature is set, "
                     "the draw is skipped",
                     entry, (void *)list);
      return false;
   }
   if (!d3d12_root_signature_matches_pipeline(rsig_state->signature,
                                              &info.root_signature,
                                              &list_rsig)) {
      d3d12_log_once(entry, "draw root signature mismatch",
                     "%s: command list %p: the root signature summary "
                     "(version=%u, parameters=%u, static samplers=%u, push "
                     "dwords=%u) does not match the pipeline state %p "
                     "(version=%u, parameters=%u, static samplers=%u, push "
                     "dwords=%u), the draw is skipped",
                     entry, (void *)list, list_rsig.version,
                     list_rsig.num_parameters, list_rsig.num_static_samplers,
                     list_rsig.push_constant_dwords, pipeline,
                     info.root_signature.version,
                     info.root_signature.num_parameters,
                     info.root_signature.num_static_samplers,
                     info.root_signature.push_constant_dwords);
      return false;
   }

   /* 绘制状态按需分配：网格管线不读拓扑，下面不再有"没有拓扑"这一项把空状态
    * 挡在前面，因此在这里先确保已分配。顶点管线上状态本来就已分配（设拓扑即分
    * 配），没有状态时的行为与原因串不变。分配失败写原因、这一次绘制不录。 */
   state = draw_state_allocate(list, entry);
   if (state == NULL)
      return false;
   /* 网格管线不读拓扑与索引缓冲，这一整段只在顶点管线上运行。 */
   if (!has_mesh) {
      /* 拓扑：未设、表外取值，与"拓扑类和管线状态的拓扑类型不符"（含补片拓扑配
       * 非细分管线状态、非补片拓扑配细分管线状态、带邻接拓扑配细分管线状态）都在
       * 这里拒绝；带邻接的拓扑另要内部设备启用 geometryShader。补片配补片类型的
       * 管线状态（细分管线，或未细分的补丁送几何段与流输出）、带邻接的线配 LINE、
       * 带邻接的三角形配 TRIANGLE 仍然绘制。几何段声明的输入
       * 图元与拓扑是否相容（例如 triangleadj 输入配不带邻接的三角形列表）不在这里
       * 核（补丁大小是例外：未细分的补丁作几何段输入时，拓扑的每补丁控制点数与几何
       * 段声明的输入补丁大小在下面按 d3d12_draw_patch_fits_geometry 核，不符跳过，
       * 因为几何模拟按声明的大小取顶点，不符时越过绘制的顶点）：D3D12 调试层在建
       * 管线状态时核几何段输入与拓扑类型
       * （D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_GS_INPUT_PRIMITIVE_MISMATCH），
       * 绘制时邻接与否不相容按 D3D11.3 功能规范 22.3.6 是应用的错误（"otherwise an
       * error will result"），vkd3d-proton 同样不核；PanVK 按几何段声明的输入类型
       * 取每图元的顶点数。 */
      if (state == NULL || !state->topology_set) {
         d3d12_log_once(entry, "draw without topology",
                        "%s: command list %p: no topology is set "
                        "(pfnIaSetTopology), the draw is skipped",
                        entry, (void *)list);
         return false;
      }
      cls = d3d12_draw_topology_class_of(state->topology);
      if (d3d12_draw_topology_to_vk(cls) == D3D12_DRAW_TOPOLOGY_VK_INVALID) {
         d3d12_log_once(entry, "draw topology not drawn",
                        "%s: command list %p: topology %u is outside the "
                        "primitive topology table, this driver does not draw "
                        "it, the draw is skipped",
                        entry, (void *)list, (unsigned)state->topology);
         return false;
      }
      if (d3d12_draw_topology_type_of(cls) != info.topology_type) {
         d3d12_log_once(entry, "draw topology type mismatch",
                        "%s: command list %p: topology %u is a %s topology but "
                        "pipeline state %p declares topology type %u, the draw "
                        "is skipped",
                        entry, (void *)list, (unsigned)state->topology,
                        d3d12_draw_topology_type_name(
                           d3d12_draw_topology_type_of(cls)),
                        pipeline, info.topology_type);
         return false;
      }
      /* 未细分的补丁作几何段输入：几何模拟每个图元按几何段声明的输入补丁大小取
       * 顶点，拓扑的每补丁控制点数不同时会按错的个数取（多于拓扑时越过绘制的顶点），
       * 跳过并写原因。补丁直送流输出（没有几何段）与细分管线不在这里核。 */
      if (!d3d12_draw_patch_fits_geometry(state->topology,
                                          info.geometry_patch_vertices)) {
         d3d12_log_once(entry, "draw geometry patch size mismatch",
                        "%s: command list %p: topology %u has %u control points "
                        "but the geometry shader of pipeline state %p takes a "
                        "patch of %u control points, the draw is skipped",
                        entry, (void *)list, (unsigned)state->topology,
                        d3d12_draw_patch_control_points(state->topology),
                        pipeline, info.geometry_patch_vertices);
         return false;
      }
      if (d3d12_draw_topology_has_adjacency(cls) &&
          !draw_adjacency_supported(list, state, entry,
                                    (unsigned)state->topology))
         return false;

      /* 带索引绘制没有索引缓冲：跳过。签名带索引缓冲参数的间接执行例外（索引缓冲
       * 由每条命令自己的参数写进命令缓冲）。 */
      if (indexed && !state->index_set &&
          !(ovr != NULL && ovr->index_buffer)) {
         d3d12_log_once(entry, "draw without index buffer",
                        "%s: command list %p: the draw is indexed but no index "
                        "buffer is set (pfnIASetIndexBuffer), the draw is "
                        "skipped",
                        entry, (void *)list);
         return false;
      }
   }

   /* 视口与裁剪框的个数为 0 不跳过绘制：照 vkd3d-proton，没有视口时刷新一侧设
    * 一个占位视口与空裁剪框（光栅化不产生片元，顶点一侧仍然执行），没有裁剪框
    * 时按空矩形（d3d12_cmd_draw_flush_dynamic）。 */

   targets = d3d12_cmd_list_rt_targets(list);

   /* 采样数：绑定的附件各个与管线状态的采样数相同。 */
   {
      unsigned slot = 0;
      unsigned samples = 0;
      bool is_dsv = false;

      if (draw_attachment_sample_mismatch(targets, info.sample_count, &slot,
                                          &is_dsv, &samples)) {
         d3d12_log_once(entry, "draw sample count mismatch",
                        "%s: command list %p: %s slot %u has sample count %u "
                        "but pipeline state %p has sample count %u, the draw "
                        "is skipped",
                        entry, (void *)list,
                        is_dsv ? "depth stencil" : "render target", slot,
                        samples, pipeline, info.sample_count);
         return false;
      }
   }

   /* 管线状态的顶点输入引用到的槽位要落在本列表记录的 32 个槽之内（下面按它
    * 取 state->vb）。后端能绑的个数（PanVK 的 maxVertexInputBindings，v9 起
    * 32、更早的架构 16）由建图形管线状态时的顶点输入翻译按后端表 gfx_caps 的
    * 回答核对（d3d12_vertex_input_vk.c），这里不另写一个上限。网格管线不读顶点
    * 输入，不核对。 */
   if (!has_mesh) {
      for (i = 0; i < info.vertex_input.binding_count; i++) {
         if (info.vertex_input.bindings[i].binding >=
             D3D12_CMD_DRAW_MAX_VERTEX_BUFFERS) {
            d3d12_log_once(entry, "draw vertex binding over limit",
                           "%s: command list %p: pipeline state %p references "
                           "input slot %u, a command list records %u vertex "
                           "buffer slots, the draw is skipped",
                           entry, (void *)list, pipeline,
                           (unsigned)info.vertex_input.bindings[i].binding,
                           (unsigned)D3D12_CMD_DRAW_MAX_VERTEX_BUFFERS);
            return false;
         }
      }
   }

   /* 渲染目标的格式与管线状态不符：D3D12 规定为未定义，只写一行、仍然绘制。
    * 比对的是应用在 DDI 上声明的格式（declared_render_target_formats），不是
    * 空附件改记之后的格式。没有像素着色器的管线状态没有颜色输出，绑定的渲染
    * 目标不被写，格式是否相符不影响结果（vkd3d-proton 同样不访问渲染目标），
    * 不比对；声明与绑定不同时写一行详细说明，同一管线状态只写第一次（计数键
    * 带管线状态的地址，只在详细开关打开时登记）。 */
   if (targets != NULL) {
      for (i = 0; i < targets->rt_count &&
                  i < D3D12_CMD_RT_MAX_RENDER_TARGETS &&
                  i < info.render_target_count;
           i++) {
         const unsigned declared =
            (unsigned)info.declared_render_target_formats[i];

         if (targets->rt[i].view == 0 || targets->rt[i].format == declared)
            continue;
         if (!info.has_pixel) {
            char key[96];

            if (!d3d12_log_verbose_enabled())
               break;
            snprintf(key, sizeof(key),
                     "draw render target format without pixel shader %p",
                     pipeline);
            if (d3d12_log_count(entry, key) <= 1) {
               d3d12_log_verbose(
                  "%s: command list %p: render target slot %u has format %u "
                  "and pipeline state %p declares format %u, the pipeline "
                  "state has no pixel shader and does not write render "
                  "targets, the formats are not compared",
                  entry, (void *)list, i, targets->rt[i].format, pipeline,
                  declared);
            }
            break;
         }
         d3d12_log_once(entry, "draw render target format mismatch",
                        "%s: command list %p: render target slot %u has "
                        "format %u but pipeline state %p declares format "
                        "%u, the contents are undefined (D3D12 leaves this "
                        "combination undefined)",
                        entry, (void *)list, i, targets->rt[i].format,
                        pipeline, declared);
      }
   }

   /* 视图实例化：有效层掩码与变体下标（规则见 d3d12_vinst_rules.h）。不带视图
    * 实例化的管线掩码 0、下标 0，路径。带时有效掩码取管线摘要与
    * 列表掩码算出：为 0 表示一个视图都不选，这一次绘制跳过（只写详细行，不算
    * 失败、不进出错态，与 vkd3d-proton 相同）；选中的最高层加 1 大于附件的层数
    * 时写一次原因、跳过（多视图通道的 viewMask 指向的数组层必须在附件里）。
    * 这两项都在开通道之前判。
    *
    * 逐视图展开的管线另走一支：通道开成单视图（掩码 0），选中的视图按视图号由小
    * 到大各绑一份着色器。层号不小于这次开出的通道层数
    * （d3d12_cmd_pass_draw_layer_count：附件层数的最小值，不大于帧缓冲上限 256；
    * 没有附件时带视图实例化的管线取上限）的视图按规范落到 0 号层
    * [参考: ext-src/DirectX-Specs/d3d/ViewInstancing.md:133-139]，绑它层号 0 的
    * 一份（d3d12_vinst_view_variant）。第一份在下面绑定，其余记进
    * view_loop_variant 由 d3d12_cmd_draw_next_view 逐个绑定。
    *
    * layered：管线写层号或带视图实例化。没有附件时通道层数按它取（写层号取上限
    * 256，否则取 1，规则与理由见 d3d12_cmd_pass.h），开通道与这里的层号判断用同
    * 一个取值。 */
   layered = info.writes_layer || vinst->view_count != 0;
   state->view_loop_count = 0;
   state->view_loop_next = 1;
   if (vinst->view_count != 0 && vinst->per_view) {
      const uint32_t views =
         d3d12_vinst_loop_views(vinst, state->view_instance_mask);
      const uint32_t pass_layers =
         d3d12_cmd_pass_draw_layer_count(targets, layered);
      unsigned v;

      if (views == 0) {
         d3d12_log_verbose("%s: command list %p: view instance mask 0x%08x "
                           "selects no view of pipeline state %p, the draw is "
                           "skipped",
                           entry, (void *)list,
                           (unsigned)state->view_instance_mask, pipeline);
         return false;
      }
      for (v = 0; v < vinst->view_count && v < D3D12_VINST_MAX_VIEWS; v++) {
         const bool out_of_range = vinst->view_layers[v] >= pass_layers;

         if ((views & (1u << v)) != 0) {
            if (out_of_range)
               d3d12_log_once(entry, "draw per-view layer out of range",
                              "%s: command list %p: view %u of pipeline "
                              "state %p has RenderTargetArrayIndex %u but the "
                              "render pass has %u layer(s), this view is "
                              "drawn into layer 0 (out of range array indices "
                              "go to 0)",
                              entry, (void *)list, v, pipeline,
                              (unsigned)vinst->view_layers[v],
                              (unsigned)pass_layers);
            state->view_loop_variant[state->view_loop_count++] =
               (uint8_t)d3d12_vinst_view_variant(vinst, v, out_of_range);
         }
      }
      variant = state->view_loop_variant[0];
   } else if (vinst->view_count != 0) {
      uint32_t needed = 0;
      uint32_t rest;

      view_mask = d3d12_vinst_effective_mask(vinst, state->view_instance_mask);
      if (view_mask == 0) {
         d3d12_log_verbose("%s: command list %p: view instance mask 0x%08x "
                           "selects no view of pipeline state %p, the draw is "
                           "skipped",
                           entry, (void *)list,
                           (unsigned)state->view_instance_mask, pipeline);
         return false;
      }
      rest = view_mask;
      while (rest != 0) {
         needed++;
         rest >>= 1;
      }
      {
         unsigned slot = 0;
         unsigned layers = 0;
         bool is_dsv = false;

         if (draw_layer_count_short(targets, needed, &slot, &is_dsv, &layers)) {
            d3d12_log_once(entry, "draw view mask exceeds the attachment layers",
                           "%s: command list %p: view mask 0x%08x needs %u "
                           "layer(s) but %s %u has %u, the draw is skipped",
                           entry, (void *)list, (unsigned)view_mask,
                           (unsigned)needed,
                           is_dsv ? "depth stencil view" : "render target slot",
                           slot, layers);
            return false;
         }
      }
      variant = vinst->mask_enabled
                   ? d3d12_vinst_variant_index(vinst->layer_mask, view_mask)
                   : 0u;
   }

   /* 渲染通道：按当前绑定与有效层掩码开（绑定与掩码相同不动、任一不同先结束
    * 再开、没开直接开）。管线状态的强制采样数一并交下：通道里已用的取值与它不
    * 同时先结束再以加载方式重开（一个渲染通道只有一个强制采样数）。没有附件时
    * 通道层数按 layered 取，与开着的通道不同同样先结束再开。开失败按后端失败
    * 处理并已写原因，这一层不再写。 */
   if (!d3d12_cmd_pass_open_for_draw(
          d3d12_cmd_list_pass_rw(list), hCommandList, dev, cmdbuf, targets,
          view_mask, info.fsc.forced, layered))
      return false;

   /* 管线状态与各段着色器：管线状态或视图实例化变体下标与已交给当前命令缓冲
    * 的不同时重交。外壳与域两段随管线状态交（没有细分段时是空指针，外壳与域
    * 成对）。逐视图展开的管线状态已经交过、只是视图不同时只换着色器（上一次
    * 绘制停在最后一个视图上）。 */
   if (vinst->per_view && d3d12_cmd_list_gfx_bound(list) == pipeline &&
       d3d12_cmd_list_gfx_variant(list) != variant) {
      if (!draw_bind_shaders(hCommandList, entry, list, dev, cmdbuf, pipeline,
                             variant))
         return false;
      d3d12_cmd_list_gfx_bound_set(list, pipeline, variant);
   } else if (d3d12_cmd_list_gfx_bound(list) != pipeline ||
              d3d12_cmd_list_gfx_variant(list) != variant) {
      /* 换管线状态之前结束变换反馈：后端不许在变换反馈活动时绑着色器。失败按
       * 后端失败处理（列表进出错态），这一次绘制不录。 */
      if (!d3d12_cmd_so_before_pipeline_change(hCommandList, entry, dev, cmdbuf))
         return false;
      if (dev->backend == NULL || dev->backend->cmd->cmd_set_gfx_state == NULL) {
         d3d12_log_once(entry, "draw no graphics state backend",
                        "%s: command list %p: this build has no backend to "
                        "set the graphics state, the draw is not recorded",
                        entry, (void *)list);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return false;
      }
      if (!draw_bind_shaders(hCommandList, entry, list, dev, cmdbuf, pipeline,
                             variant))
         return false;
      hr = dev->backend->cmd->cmd_set_gfx_state(dev, cmdbuf, &info, view_mask);
      if (FAILED(hr)) {
         d3d12_log_once(entry, "draw set graphics state failed",
                        "%s: command list %p: backend cmd_set_gfx_state "
                        "returned HRESULT 0x%08lx (pipeline state %p, render "
                        "targets %u, samples %u, view mask 0x%08x), the draw "
                        "is not recorded",
                        entry, (void *)list, (unsigned long)hr, pipeline,
                        info.render_target_count, info.sample_count,
                        (unsigned)view_mask);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_cmd_list_gfx_bound_set(list, pipeline, variant);
      /* 图形状态带着顶点输入重交：命令缓冲里此时是这份管线状态的原格式，属
       * 性格式替换的记账按"有效、空集"立起（下面的替换段从空集重新算）；同步
       * 置上顶点缓冲脏位，使新建列表先设管线状态且全程不调
       * pfnIASetVertexBuffers 直接绘制时，也能为引用到的未绑定槽与零绑定绑上
       * 设备级全零顶点缓冲。深度偏移是动态状态，管线状态的静态三值不进命令
       * 缓冲：置上深度偏移脏位，下面的动态状态一步按新管线的值设一次。 */
      state->vaf_set = true;
      state->vaf_location_mask = 0;
      state->dirty |= D3D12_CMD_DRAW_DIRTY_VERTEX_BUFFERS |
                      D3D12_CMD_DRAW_DIRTY_DEPTH_BIAS;
      d3d12_log_verbose("%s: command list %p: graphics state of pipeline "
                        "state %p handed to the command buffer",
                        entry, (void *)list, pipeline);
   }

   /* 流输出的捕获窗口（d3d12_cmd_so.h）：管线状态有流输出表项而变换反馈未活动时
    * 绑四个槽并带计数缓冲开始，没有流输出表项而变换反馈活动时结束。没有流输出的
    * 绘制不调后端、不写日志；后端失败按后端失败处理，这一次绘制不录。 */
   if (!d3d12_cmd_so_prepare_draw(hCommandList, entry, list, dev, cmdbuf,
                                  pipeline))
      return false;

   /* 属性格式与偏移替换：D3D12 的未绑定槽取数全 0、缺失分量不按属性格式补缺省，
    * 而 Mali 硬件对空缓冲描述符固定返回 (0, 0, 0, 1)，且原元素的
    * AlignedByteOffset 可任意大。因此未绑定槽改绑固定大小的设备级全零顶点缓冲，
    * 同时把使用该槽的属性换成取零格式并将偏移置 0，使取数始终落在全零缓冲前 16
    * 字节内。want 是本次的替换集合：顶点输入的每个属性，绑定号不是零绑定（零绑
    * 定上的属性在管线状态里本来就是偏移 0 与取零格式），且该槽上没有绑定（槽的
    * buffer 为空；地址为 0 的视图与查不到的地址也把槽解除）时，属性位置号的位进
    * want。记账有效且 want 与已交的掩码相同时，命令缓冲里已是这份格式与偏移，不
    * 经后端；否则交两者的并集：want 里的属性取取零格式与偏移 0，只在已交集合里
    * 的属性（替换集合缩小，槽重新绑定）恢复管线状态的原格式与原偏移。掩码为 0 时
    * 不调。间接执行改状态的签名改写的槽不进来（覆盖参数，PanVK 一侧按每条命令的
    * 视图改写格式与偏移）。属性位置号越出 32 或槽号越出本列表记录的 32 个槽的输入在建管线状态时
    * 拒绝，走到这里不会越界。网格管线不读顶点输入，这一段跳过。 */
   if (!has_mesh) {
      uint32_t want = 0;
      uint32_t mask;
      uint32_t formats[D3D12_VERTEX_INPUT_MAX_ATTRIBUTES];
      uint32_t offsets[D3D12_VERTEX_INPUT_MAX_ATTRIBUTES];
      unsigned i;

      for (i = 0; i < info.vertex_input.attribute_count; i++) {
         unsigned location = info.vertex_input.attributes[i].location;
         uint32_t binding = info.vertex_input.attributes[i].binding;

         if (location >= D3D12_VERTEX_INPUT_MAX_ATTRIBUTES ||
             binding >= D3D12_CMD_DRAW_MAX_VERTEX_BUFFERS ||
             binding == info.vertex_input.zero_binding ||
             state->vb[binding].buffer != NULL ||
             (ovr != NULL && (ovr->vb_slot_mask & (1u << binding)) != 0))
            continue;
         want |= 1u << location;
      }
      if (!state->vaf_set || want != state->vaf_location_mask) {
         mask = want | state->vaf_location_mask;
         if (mask != 0) {
            memset(formats, 0, sizeof(formats));
            memset(offsets, 0, sizeof(offsets));
            for (i = 0; i < info.vertex_input.attribute_count; i++) {
               unsigned location = info.vertex_input.attributes[i].location;

               if (location >= D3D12_VERTEX_INPUT_MAX_ATTRIBUTES)
                  continue;
               if ((want & (1u << location)) != 0) {
                  formats[location] =
                     (uint32_t)info.vertex_input.attribute_zero_formats[i];
                  offsets[location] = 0;
               } else {
                  formats[location] =
                     (uint32_t)info.vertex_input.attributes[i].format;
                  offsets[location] = info.vertex_input.attributes[i].offset;
               }
            }
            if (dev->backend == NULL ||
                dev->backend->cmd->cmd_set_vertex_attribute_formats == NULL) {
               d3d12_log_once(entry, "draw no attribute format backend",
                              "%s: command list %p: this build has no "
                              "attribute format backend, the draw is not "
                              "recorded",
                              entry, (void *)list);
               d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
               return false;
            }
            hr = dev->backend->cmd->cmd_set_vertex_attribute_formats(
               dev, cmdbuf, mask, formats, offsets);
            if (FAILED(hr)) {
               d3d12_log_once(entry, "draw set attribute formats failed",
                              "%s: command list %p: backend "
                              "cmd_set_vertex_attribute_formats returned "
                              "HRESULT 0x%08lx (location mask 0x%08x), the "
                              "draw is not recorded",
                              entry, (void *)list, (unsigned long)hr,
                              (unsigned)mask);
               d3d12_cmd_list_backend_failed(hCommandList, hr);
               return false;
            }
            d3d12_log_verbose("%s: command list %p: attribute formats "
                              "replaced for unbound slots (mask 0x%08x)",
                              entry, (void *)list, (unsigned)mask);
         }
         state->vaf_location_mask = want;
         state->vaf_set = true;
      }
   }

   /* 拓扑与条带切断。索引缓冲的绑定与格式决定条带切断的相符判定（16 位索引配
    * 0xFFFF、32 位配 0xFFFFFFFF），索引缓冲脏时也重算：同一份管线状态先做非索
    * 引绘制、随后绑上 16 位索引做带索引绘制是 D3D12 的合法用法，只按拓扑脏刷
    * 新时重启会停在关。条带切断的有效值：列表设过（IASetIndexBufferStripCutValue）
    * 取列表的值，否则取管线状态的 IBStripCutValue。 */
   if (!has_mesh &&
       (state->dirty & (D3D12_CMD_DRAW_DIRTY_TOPOLOGY |
                        D3D12_CMD_DRAW_DIRTY_INDEX_BUFFER)) != 0) {
      unsigned index_bits = 0;
      bool restart = false;
      bool mismatch = false;
      unsigned vk_topology;
      unsigned strip_cut = state->strip_cut_set
                              ? state->strip_cut_value
                              : (unsigned)info.ib_strip_cut_value;

      if (state->index_set) {
         index_bits = state->index_type == D3D12_DRAW_INDEX_TYPE_UINT16 ? 16u
                                                                       : 32u;
      }
      d3d12_draw_strip_cut_restart(strip_cut, cls, index_bits, &restart,
                                   &mismatch);
      /* 没有索引缓冲时重启按关处理是正常的（非索引绘制不用条带切断），只有带
       * 索引绘制且值或格式不符才写原因。值的来处一并写出（列表设过还是管线状
       * 态的）。 */
      if (mismatch && indexed) {
         d3d12_log_once(entry, "draw strip cut mismatch",
                        "%s: command list %p: IBStripCutValue=%u (%s) but "
                        "topology %u with %u-bit indices cannot use it, "
                        "primitive restart stays off",
                        entry, (void *)list, strip_cut,
                        state->strip_cut_set
                           ? "set by pfnIASetIndexBufferStripCutValue"
                           : "from the pipeline state",
                        (unsigned)state->topology, index_bits);
      }
      vk_topology = d3d12_draw_topology_to_vk(cls);
      if (dev->backend == NULL || dev->backend->cmd->cmd_set_topology == NULL) {
         d3d12_log_once(entry, "draw no topology backend",
                        "%s: command list %p: this build has no topology "
                        "backend, the draw is not recorded",
                        entry, (void *)list);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return false;
      }
      hr = dev->backend->cmd->cmd_set_topology(dev, cmdbuf, vk_topology, restart);
      if (FAILED(hr)) {
         d3d12_log_once(entry, "draw set topology failed",
                        "%s: command list %p: backend cmd_set_topology returned "
                        "HRESULT 0x%08lx (topology %u, restart %d), the draw "
                        "is not recorded",
                        entry, (void *)list, (unsigned long)hr, vk_topology,
                        (int)restart);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_log_verbose("%s: command list %p: topology %u (restart %d) set",
                        entry, (void *)list, vk_topology, (int)restart);

      /* 补丁拓扑的补丁控制点数（第十项动态状态）：每补丁个数取拓扑减 32
       * （33～64 换 1～32）。只在拓扑或管线状态变化之后设（拓扑脏位清掉之前
       * 判；管线状态的置脏把全部位置上），拓扑与上次相同、只是索引缓冲脏的重
       * 算条带切断时不重设。与外壳段声明的输入控制点数不同时写一次原因、仍然
       * 绘制（拓扑与外壳不同时行为未定义，按拓扑绘制）。 */
      if (cls == D3D12_DRAW_TOPOLOGY_PATCH &&
          (state->dirty & D3D12_CMD_DRAW_DIRTY_TOPOLOGY) != 0) {
         unsigned control_points = state->topology - 32u;

         if (info.has_tessellation &&
             info.hull_input_control_points != control_points) {
            d3d12_log_once(entry, "draw patch control points mismatch",
                           "%s: command list %p: topology %u has %u control "
                           "points, the hull shader declares %u; the draw "
                           "uses the topology",
                           entry, (void *)list, (unsigned)state->topology,
                           control_points, info.hull_input_control_points);
         }
         if (dev->backend == NULL ||
             dev->backend->cmd->cmd_set_patch_control_points == NULL) {
            d3d12_log_once(entry, "draw no patch control points backend",
                           "%s: command list %p: this build has no patch "
                           "control points backend, the draw is not recorded",
                           entry, (void *)list);
            d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
            return false;
         }
         hr = dev->backend->cmd->cmd_set_patch_control_points(dev, cmdbuf,
                                                         control_points);
         if (FAILED(hr)) {
            d3d12_log_once(entry, "draw set patch control points failed",
                           "%s: command list %p: backend "
                           "cmd_set_patch_control_points returned HRESULT "
                           "0x%08lx (topology %u, control points %u), the "
                           "draw is not recorded",
                           entry, (void *)list, (unsigned long)hr,
                           (unsigned)state->topology, control_points);
            d3d12_cmd_list_backend_failed(hCommandList, hr);
            return false;
         }
         d3d12_log_verbose("%s: command list %p: patch control points %u set",
                           entry, (void *)list, control_points);
      }
      state->dirty &= ~(uint32_t)D3D12_CMD_DRAW_DIRTY_TOPOLOGY;
   }

   /* 顶点缓冲：只刷管线状态顶点输入引用到的绑定，逐槽一次（引用到的槽通常不
    * 连续，后端表每次收一段连续的槽；无顶点绑定的管线状态无需后端调用，脏位就
    * 地清掉）。未绑定槽与零绑定改绑设备级全零顶点缓冲（偏移 0、固定大小、步长
    * 0）：Mali 对空缓冲描述符固定返回 (0, 0, 0, 1)，改绑有真实 GPU 地址的全零
    * 缓冲才能与取零格式配合读出 (0, 0, 0, 0)。 */
   if (!has_mesh &&
       (state->dirty & D3D12_CMD_DRAW_DIRTY_VERTEX_BUFFERS) != 0) {
      if (info.vertex_input.binding_count > 0) {
         if (dev->backend == NULL ||
             dev->backend->cmd->cmd_bind_vertex_buffers == NULL) {
            d3d12_log_once(entry, "draw no vertex buffer backend",
                           "%s: command list %p: this build has no vertex buffer "
                           "bind backend, the draw is not recorded",
                           entry, (void *)list);
            d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
            return false;
         }
         for (i = 0; i < info.vertex_input.binding_count; i++) {
            uint32_t slot_index = info.vertex_input.bindings[i].binding;
            const struct d3d12_cmd_draw_vertex_buffer *slot =
               &state->vb[slot_index];
            void *buffer = slot->buffer;
            uint64_t offset;
            uint64_t size;
            uint64_t stride;

            /* 零绑定与未绑定槽一律绑设备级全零顶点缓冲；零绑定忽略应用在该槽上的
             * 绑定，未绑定槽已在上一步把属性格式换成取零格式且偏移置 0。 */
            if (slot_index == info.vertex_input.zero_binding ||
                buffer == NULL) {
               if (dev->zero_vertex_buffer == NULL) {
                  d3d12_log_once(entry, "draw no zero vertex buffer",
                                 "%s: command list %p: device %p has no zero "
                                 "vertex buffer for %s slot %u, the draw is not "
                                 "recorded",
                                 entry, (void *)list, (void *)dev,
                                 slot_index == info.vertex_input.zero_binding
                                    ? "zero-binding"
                                    : "unbound",
                                 (unsigned)slot_index);
                  d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
                  return false;
               }
               buffer = dev->zero_vertex_buffer;
               offset = 0;
               size = D3D12_ZERO_VERTEX_BUFFER_SIZE;
               stride = 0;
            } else {
               offset = slot->offset;
               size = slot->size;
               stride = (uint64_t)slot->stride;
            }

            hr = dev->backend->cmd->cmd_bind_vertex_buffers(
               dev, cmdbuf, slot_index, 1, &buffer, &offset, &size, &stride);
            if (FAILED(hr)) {
               d3d12_log_once(entry, "draw bind vertex buffer failed",
                              "%s: command list %p: backend "
                              "cmd_bind_vertex_buffers returned HRESULT 0x%08lx "
                              "(slot %u, buffer %p, offset %llu, size %llu, "
                              "stride %llu), the draw is not recorded",
                              entry, (void *)list, (unsigned long)hr,
                              (unsigned)slot_index, buffer,
                              (unsigned long long)offset,
                              (unsigned long long)size,
                              (unsigned long long)stride);
               d3d12_cmd_list_backend_failed(hCommandList, hr);
               return false;
            }
         }
      }
      state->dirty &= ~(uint32_t)D3D12_CMD_DRAW_DIRTY_VERTEX_BUFFERS;
      d3d12_log_verbose("%s: command list %p: %u referenced vertex buffers "
                        "bound",
                        entry, (void *)list,
                        (unsigned)info.vertex_input.binding_count);
   }

   /* 索引缓冲：绑着时绑一次；没有绑着时什么也不绑（带索引绘制在此之前已经拒
    * 绝，非索引绘制不用它），脏位就地清掉。 */
   if (!has_mesh && (state->dirty & D3D12_CMD_DRAW_DIRTY_INDEX_BUFFER) != 0) {
      if (state->index_set) {
         if (dev->backend == NULL ||
             dev->backend->cmd->cmd_bind_index_buffer == NULL) {
            d3d12_log_once(entry, "draw no index buffer backend",
                           "%s: command list %p: this build has no index "
                           "buffer bind backend, the draw is not recorded",
                           entry, (void *)list);
            d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
            return false;
         }
         hr = dev->backend->cmd->cmd_bind_index_buffer(
            dev, cmdbuf, state->index_buffer, state->index_offset,
            state->index_size, state->index_type);
         if (FAILED(hr)) {
            d3d12_log_once(entry, "draw bind index buffer failed",
                           "%s: command list %p: backend cmd_bind_index_buffer "
                           "returned HRESULT 0x%08lx (buffer %p, offset %llu, "
                           "size %u, type %u), the draw is not recorded",
                           entry, (void *)list, (unsigned long)hr,
                           state->index_buffer,
                           (unsigned long long)state->index_offset,
                           (unsigned)state->index_size,
                           (unsigned)state->index_type);
            d3d12_cmd_list_backend_failed(hCommandList, hr);
            return false;
         }
      }
      state->dirty &= ~(uint32_t)D3D12_CMD_DRAW_DIRTY_INDEX_BUFFER;
   }

   /* 动态状态（视口、裁剪框、混合系数、深度范围、模板参考值、深度偏移）。裁剪框
    * 钳到渲染区域之内，渲染区域按开通道的同一规则从当前绑定算出；深度偏移在列表
    * 没有设过时取管线状态光栅化描述的三值；深度范围只在管线状态打开测试时刷新。 */
   {
      uint32_t area_width;
      uint32_t area_height;
      const struct d3d12_cmd_draw_depth_bias pso_bias = {
         .constant_factor = info.raster.depth_bias_constant_factor,
         .clamp = info.raster.depth_bias_clamp,
         .slope_factor = info.raster.depth_bias_slope_factor,
      };

      d3d12_cmd_pass_render_area(targets, &area_width, &area_height);
      if (!d3d12_cmd_draw_flush_dynamic(
             state, hCommandList, dev, cmdbuf, area_width, area_height,
             &pso_bias, info.depth_stencil.depth_bounds_test_enable,
             targets != NULL && targets->has_dsv && targets->dsv.view != 0))
         return false;
   }

   /* 只读 DSV 下的写入：深度只读时深度写关、模板只读时模板写掩码为 0，否则取
    * 管线状态的值。与已设进当前命令缓冲的不同（或还没有设过）时设一次。模板
    * 写掩码只有一份（后端按正反两面同值设），取正面；两面不同时以正面为准。 */
   {
      bool depth_write = info.depth_stencil.depth_write_enable;
      uint32_t stencil_mask = info.depth_stencil.front.write_mask;

      if (targets != NULL && targets->has_dsv && targets->dsv.view != 0) {
         if ((targets->dsv.flags &
              (unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH) != 0)
            depth_write = false;
         if ((targets->dsv.flags &
              (unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL) != 0)
            stencil_mask = 0;
      }
      if (!state->ds_write_set || state->ds_depth_write != depth_write ||
          state->ds_stencil_mask != stencil_mask) {
         if (dev->backend == NULL ||
             dev->backend->cmd->cmd_set_depth_stencil_write == NULL) {
            d3d12_log_once(entry, "draw no depth stencil write backend",
                           "%s: command list %p: this build has no depth "
                           "stencil write backend, the draw is not recorded",
                           entry, (void *)list);
            d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
            return false;
         }
         hr = dev->backend->cmd->cmd_set_depth_stencil_write(
            dev, cmdbuf, depth_write, stencil_mask);
         if (FAILED(hr)) {
            d3d12_log_once(entry, "draw set depth stencil write failed",
                           "%s: command list %p: backend "
                           "cmd_set_depth_stencil_write returned HRESULT "
                           "0x%08lx (depth write %d, stencil mask 0x%02x), the "
                           "draw is not recorded",
                           entry, (void *)list, (unsigned long)hr,
                           (int)depth_write, (unsigned)stencil_mask);
            d3d12_cmd_list_backend_failed(hCommandList, hr);
            return false;
         }
         state->ds_write_set = true;
         state->ds_depth_write = depth_write;
         state->ds_stencil_mask = stencil_mask;
         d3d12_log_verbose("%s: command list %p: depth write %d, stencil "
                           "write mask 0x%02x set",
                           entry, (void *)list, (int)depth_write,
                           (unsigned)stencil_mask);
      }
   }

   /* 图形根参数上传（顶点管线阶段 ALL_GRAPHICS，网格管线另加放大与网格两段，
    * 推常量与描述符集按绑定点各自的记账）。 */
   hr = has_mesh
           ? d3d12_root_apply_graphics_mesh(
                dev, d3d12_cmd_list_root_heaps_rw(list), rsig_state, cmdbuf)
           : d3d12_root_apply_graphics(dev, d3d12_cmd_list_root_heaps_rw(list),
                                       rsig_state, cmdbuf);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "draw root upload failed",
                     "%s: command list %p: the graphics root parameter upload "
                     "returned HRESULT 0x%08lx (mesh %d), the draw is not "
                     "recorded",
                     entry, (void *)list, (unsigned long)hr, (int)has_mesh);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }

   *out_pipeline = pipeline;
   return true;
}

static void
draw_record_body(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                 struct d3d12_cmd_list *list, struct d3d12_device *dev,
                 void *cmdbuf, bool indexed, uint32_t count,
                 uint32_t instance_count, uint32_t first, int32_t vertex_offset,
                 uint32_t first_instance);
static bool
draw_record_one(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                struct d3d12_cmd_list *list, struct d3d12_device *dev,
                void *cmdbuf, bool indexed, uint32_t count,
                uint32_t instance_count, uint32_t first, int32_t vertex_offset,
                uint32_t first_instance, const void *pipeline);

/* 两类绘制入口共用的处理。indexed 为假是 pfnDrawInstanced（count 是顶点数、
 * first 是首顶点），为真是 pfnDrawIndexedInstanced（count 是索引数、first 是
 * 首索引、vertex_offset 是带符号的顶点偏移）。取录制目标、处理 Bundle、放弃
 * 个数为 0 的绘制之后开谓词区间，区间里交给 draw_record_body 核对与刷新全部
 * 状态并录绘制，返回之后关区间。 */
static void
draw_record(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry, bool indexed,
            uint32_t count, uint32_t instance_count, uint32_t first,
            int32_t vertex_offset, uint32_t first_instance)
{
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev;
   void *cmdbuf;
   bool begun;

   list = d3d12_cmd_list_draw_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;

   /* Bundle：绘制不在这里校验状态，只把参数录成一个命令包，重放时逐条核对调用
    * 方的状态。Bundle 继承调用方的根签名、根参数与资源绑定（顶点缓冲、索引缓冲
    * 等）；管线状态、图元拓扑与视图实例掩码不继承，绘制要用的管线状态与拓扑要在
    * Bundle 里设（见 d3d12_cmd_bundle.h 的重放一节）。Bundle 不设谓词区间（随调
    * 用方的谓词，在重放时套上）。 */
   if (d3d12_cmd_bundle_record_draw(list, indexed, count, instance_count, first,
                                    vertex_offset, first_instance))
      return;

   /* 个数为 0 什么也不做（D3D12 允许画空）：顶点数（或索引数）与实例数任一为
    * 0 都不录命令，不是拒绝、不写原因。 */
   if (count == 0 || instance_count == 0) {
      d3d12_log_verbose("%s: command list %p: %s count=%u, instances=%u "
                        "contains a zero, nothing recorded",
                        entry, (void *)list, indexed ? "index" : "vertex",
                        (unsigned)count, (unsigned)instance_count);
      return;
   }

   /* 谓词区间：参数核对之后开、录完绘制之后关。cover_meta 假：绘制可能在区间里
    * 结束上一个渲染通道，meta 的加载方式不能统一提到 LOAD。 */
   begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, false);
   draw_record_body(hCommandList, entry, list, dev, cmdbuf, indexed, count,
                    instance_count, first, vertex_offset, first_instance);
   d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
}

/* 绘制的录命令部分：核对与刷新全部状态，然后录绘制。谓词区间由 draw_record 按
 * 开与关（区间可能结束上一个渲染通道，因此 cover_meta 假）；本函数
 * 不碰谓词，谓词不开时录进后端的调用。 */
static void
draw_record_body(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                 struct d3d12_cmd_list *list, struct d3d12_device *dev,
                 void *cmdbuf, bool indexed, uint32_t count,
                 uint32_t instance_count, uint32_t first, int32_t vertex_offset,
                 uint32_t first_instance)
{
   const void *pipeline;

   if (!d3d12_cmd_draw_prepare(hCommandList, entry, list, dev, cmdbuf, indexed,
                               NULL, &pipeline))
      return;

   /* 录绘制；逐视图展开时每个选中的视图各录一次（d3d12_cmd_draw_next_view）。 */
   do {
      if (!draw_record_one(hCommandList, entry, list, dev, cmdbuf, indexed,
                           count, instance_count, first, vertex_offset,
                           first_instance, pipeline))
         return;
   } while (d3d12_cmd_draw_next_view(hCommandList, entry, list, dev, cmdbuf,
                                     pipeline) == D3D12_CMD_DRAW_VIEW_BOUND);
}

/* 录一次直接绘制。后端失败按后端失败处理并回假。 */
static bool
draw_record_one(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                struct d3d12_cmd_list *list, struct d3d12_device *dev,
                void *cmdbuf, bool indexed, uint32_t count,
                uint32_t instance_count, uint32_t first, int32_t vertex_offset,
                uint32_t first_instance, const void *pipeline)
{
   HRESULT hr;

   if (indexed) {
      if (dev->backend == NULL || dev->backend->cmd->cmd_draw_indexed == NULL) {
         d3d12_log_once(entry, "draw no draw backend",
                        "%s: command list %p: this build has no indexed draw "
                        "backend, the draw is not recorded",
                        entry, (void *)list);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return false;
      }
      hr = dev->backend->cmd->cmd_draw_indexed(dev, cmdbuf, count, instance_count,
                                          first, vertex_offset,
                                          first_instance);
      if (FAILED(hr)) {
         d3d12_log_once(entry, "draw indexed backend failed",
                        "%s: command list %p: backend cmd_draw_indexed "
                        "returned HRESULT 0x%08lx (index count %u, instances "
                        "%u, first index %u, vertex offset %d, first instance "
                        "%u), the draw is not recorded",
                        entry, (void *)list, (unsigned long)hr,
                        (unsigned)count, (unsigned)instance_count,
                        (unsigned)first, (int)vertex_offset,
                        (unsigned)first_instance);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_log_verbose("%s: command list %p: indexed draw %u x %u recorded: "
                        "first index %u, vertex offset %d, first instance %u, "
                        "pipeline state %p",
                        entry, (void *)list, (unsigned)count,
                        (unsigned)instance_count, (unsigned)first,
                        (int)vertex_offset, (unsigned)first_instance, pipeline);
   } else {
      if (dev->backend == NULL || dev->backend->cmd->cmd_draw == NULL) {
         d3d12_log_once(entry, "draw no draw backend",
                        "%s: command list %p: this build has no draw backend, "
                        "the draw is not recorded",
                        entry, (void *)list);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return false;
      }
      hr = dev->backend->cmd->cmd_draw(dev, cmdbuf, count, instance_count, first,
                                  first_instance);
      if (FAILED(hr)) {
         d3d12_log_once(entry, "draw backend failed",
                        "%s: command list %p: backend cmd_draw returned "
                        "HRESULT 0x%08lx (vertex count %u, instances %u, first "
                        "vertex %u, first instance %u), the draw is not "
                        "recorded",
                        entry, (void *)list, (unsigned long)hr, (unsigned)count,
                        (unsigned)instance_count, (unsigned)first,
                        (unsigned)first_instance);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_log_verbose("%s: command list %p: draw %u x %u recorded: first "
                        "vertex %u, first instance %u, pipeline state %p",
                        entry, (void *)list, (unsigned)count,
                        (unsigned)instance_count, (unsigned)first,
                        (unsigned)first_instance, pipeline);
   }
   return true;
}

/* 网格绘制的组数上限（MeshShader.md）：每一维不超过 65535，三
 * 维之积不超过 2^22。放大段内部的 DispatchMesh 同样受这两个限制，由 PanVK 一侧
 * 按自己的路径处理。 */
#define D3D12_CMD_DRAW_MESH_MAX_GROUPS_PER_DIM 65535u
#define D3D12_CMD_DRAW_MESH_MAX_GROUPS_TOTAL 4194304u

/* 录一次网格绘制。后端缺这一项或它失败时写原因（三个组数与返回码），按后端失败
 * 处理并回假。 */
static bool
dispatch_mesh_record_one(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                         struct d3d12_cmd_list *list, struct d3d12_device *dev,
                         void *cmdbuf, uint32_t group_count_x,
                         uint32_t group_count_y, uint32_t group_count_z)
{
   HRESULT hr;

   if (dev->backend == NULL || dev->backend->cmd->cmd_draw_mesh == NULL) {
      d3d12_log_once(entry, "mesh dispatch no draw backend",
                     "%s: command list %p: this build has no mesh draw backend, "
                     "the dispatch is not recorded",
                     entry, (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = dev->backend->cmd->cmd_draw_mesh(dev, cmdbuf, group_count_x, group_count_y,
                                    group_count_z);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "mesh dispatch backend failed",
                     "%s: command list %p: backend cmd_draw_mesh returned "
                     "HRESULT 0x%08lx (group counts %u, %u, %u), the dispatch "
                     "is not recorded",
                     entry, (void *)list, (unsigned long)hr, group_count_x,
                     group_count_y, group_count_z);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   d3d12_log_verbose("%s: command list %p: mesh dispatch (%u, %u, %u) "
                     "recorded",
                     entry, (void *)list, group_count_x, group_count_y,
                     group_count_z);
   return true;
}

/* 一次网格绘制的处理（pfnDispatchMesh，命令列表表下标 67）。判定次序如下：
 *   1. 当前管线不是网格管线：写原因丢弃（同一原因只写第一次）。
 *   2. 组数里任一维为 0：不发（D3D12 的合法空绘制，不写原因）；任一维超过
 *      65535 或三维之积超过 2^22：写原因丢弃（三个数与原因串）。
 *   3. 其余交给 d3d12_cmd_draw_prepare（网格管线跳过顶点缓冲、索引缓冲与输入装
 *      配，其余准备与 DrawInstanced 相同），再经内部设备录一次网格绘制。
 * 谓词区间与两类绘制的入口同一写法：准备与录绘制在区间里，区间可能结束上一个渲染通
 * 道。
 */
static void
dispatch_mesh_record(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                     uint32_t group_count_x, uint32_t group_count_y,
                     uint32_t group_count_z)
{
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev;
   struct d3d12_pipeline_gfx_info info;
   const void *pipeline;
   uint64_t total;
   void *cmdbuf;
   bool begun;

   list = d3d12_cmd_list_draw_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;

   /* 1. 管线状态：没有设置、不是建成的图形管线状态或不是网格管线时有网格绘制的
    * 管线状态这一项不成立，写原因丢弃。 */
   pipeline = d3d12_cmd_list_pipeline(list);
   if (pipeline == NULL || !d3d12_pipeline_gfx_get_info(pipeline, &info)) {
      d3d12_log_once(entry, "mesh dispatch without pipeline state",
                     "%s: command list %p: no created graphics pipeline state "
                     "is set (pipeline state %p), the dispatch is skipped",
                     entry, (void *)list, pipeline);
      return;
   }
   if (!info.has_mesh) {
      d3d12_log_once(entry, "mesh dispatch pipeline is not a mesh pipeline",
                     "%s: command list %p: pipeline state %p has no mesh shader "
                     "(vertex shader %p); DispatchMesh needs a mesh pipeline, "
                     "the dispatch is skipped",
                     entry, (void *)list, pipeline,
                     d3d12_pipeline_gfx_get_vertex_shader(pipeline));
      return;
   }

   /* 2. 组数。任一维为 0 是合法的空绘制，什么也不录（不是拒绝，不写原因）。 */
   if (group_count_x == 0 || group_count_y == 0 || group_count_z == 0) {
      d3d12_log_verbose("%s: command list %p: DispatchMesh group counts (%u, "
                        "%u, %u) contain a zero, nothing recorded",
                        entry, (void *)list, group_count_x, group_count_y,
                        group_count_z);
      return;
   }
   total = (uint64_t)group_count_x * (uint64_t)group_count_y *
           (uint64_t)group_count_z;
   if (group_count_x > D3D12_CMD_DRAW_MESH_MAX_GROUPS_PER_DIM ||
       group_count_y > D3D12_CMD_DRAW_MESH_MAX_GROUPS_PER_DIM ||
       group_count_z > D3D12_CMD_DRAW_MESH_MAX_GROUPS_PER_DIM ||
       total > D3D12_CMD_DRAW_MESH_MAX_GROUPS_TOTAL) {
      d3d12_log_once(entry, "DispatchMesh group counts out of range",
                     "%s: command list %p: DispatchMesh group counts (%u, %u, "
                     "%u) (product %llu) are outside the limits: each count "
                     "must be at most 65535 and the product must be at most "
                     "4194304, the dispatch is skipped",
                     entry, (void *)list, group_count_x, group_count_y,
                     group_count_z, (unsigned long long)total);
      return;
   }

   /* 3. 谓词区间里做绘制准备并录一次网格绘制。逐视图展开对网格管线不可达
    * 循环仍照两类绘制的入口写法。 */
   begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, false);
   if (d3d12_cmd_draw_prepare(hCommandList, entry, list, dev, cmdbuf, false,
                              NULL, &pipeline)) {
      do {
         if (!dispatch_mesh_record_one(hCommandList, entry, list, dev, cmdbuf,
                                       group_count_x, group_count_y,
                                       group_count_z))
            break;
      } while (d3d12_cmd_draw_next_view(hCommandList, entry, list, dev, cmdbuf,
                                        pipeline) ==
               D3D12_CMD_DRAW_VIEW_BOUND);
   }
   d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
}

void APIENTRY
d3d12_cmd_list_dispatch_mesh(D3D12DDI_HCOMMANDLIST hCommandList,
                             UINT ThreadGroupCountX, UINT ThreadGroupCountY,
                             UINT ThreadGroupCountZ)
{
   dispatch_mesh_record(hCommandList, "pfnDispatchMesh", ThreadGroupCountX,
                        ThreadGroupCountY, ThreadGroupCountZ);
}

void APIENTRY
d3d12_cmd_list_draw_instanced(D3D12DDI_HCOMMANDLIST hCommandList,
                              UINT VertexCountPerInstance,
                              UINT InstanceCountPerInstance,
                              UINT StartVertexLocation,
                              UINT StartInstanceLocation)
{
   draw_record(hCommandList, "pfnDrawInstanced", false, VertexCountPerInstance,
               InstanceCountPerInstance, StartVertexLocation, 0,
               StartInstanceLocation);
}

void APIENTRY
d3d12_cmd_list_draw_indexed_instanced(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT IndexCountPerInstance,
   UINT InstanceCountPerInstance, UINT StartIndexLocation, INT BaseVertexLocation,
   UINT StartInstanceLocation)
{
   draw_record(hCommandList, "pfnDrawIndexedInstanced", true,
               IndexCountPerInstance, InstanceCountPerInstance,
               StartIndexLocation, BaseVertexLocation, StartInstanceLocation);
}

void
d3d12_cmd_draw_dirty_graphics(struct d3d12_cmd_list *list)
{
   struct d3d12_cmd_draw_state *state = d3d12_cmd_list_draw_state_rw(list);

   /* 状态还没有分配时不动作：没有存过参数的列表没有已刷新的状态，一切按全
    * 脏对待（d3d12_cmd_draw.h）。 */
   if (state != NULL)
      state->dirty |= D3D12_CMD_DRAW_DIRTY_ALL;
}

void
d3d12_cmd_draw_pipeline_changed(struct d3d12_cmd_list *list)
{
   struct d3d12_cmd_draw_state *state = d3d12_cmd_list_draw_state_rw(list);

   /* 两项"自上一次换管线状态以来设过"清为假：深度偏移与条带切断回到取管线状
    * 态的值（VulkanOn12.md"再设同一个管线状态又回到 A"）。状态还没有
    * 分配时不动作（一切按全脏与管线状态的值对待）。 */
   if (state == NULL)
      return;
   state->depth_bias_set = false;
   state->strip_cut_set = false;
}

void
d3d12_cmd_draw_reset(struct d3d12_cmd_draw_state *state)
{
   if (state == NULL)
      return;
   memset(state, 0, sizeof(*state));
   /* 复位取缺省：视口与裁剪框个数 0、模板参考值正反两面 0、深度偏移没设过且
    * 三值为 0、条带切断没设过、视图实例掩码 0（上面的清零），混合系数 1、1、1、
    * 1（SDK 头 d3d12.h 的 D3D12_DEFAULT_BLEND_FACTOR_*，四个分量都是 1），深度
    * 范围 0 与 1。 */
   state->blend_constants[0] = 1.0f;
   state->blend_constants[1] = 1.0f;
   state->blend_constants[2] = 1.0f;
   state->blend_constants[3] = 1.0f;
   state->depth_bounds_min = 0.0f;
   state->depth_bounds_max = 1.0f;
   /* 新命令缓冲里没有拓扑、绑定与设过的动态状态：全部重刷。 */
   state->dirty = D3D12_CMD_DRAW_DIRTY_ALL;
}

bool
d3d12_cmd_draw_flush_dynamic(struct d3d12_cmd_draw_state *state,
                             D3D12DDI_HCOMMANDLIST hCommandList,
                             struct d3d12_device *dev, void *cmdbuf,
                             uint32_t area_width, uint32_t area_height,
                             const struct d3d12_cmd_draw_depth_bias *pso_bias,
                             bool depth_bounds_test_enable,
                             bool depth_stencil_view_bound)
{
   static const float blend_defaults[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
   unsigned dirty;

   /* OMSetRenderTargets 本身不碰绘制状态。DSV 的有无决定实际交列表界限还是恒
    * 通过范围，因此与上一次成功下发相比有变化时必须重发，即使列表界限没脏。 */
   if (state != NULL && depth_bounds_test_enable &&
       state->depth_bounds_dsv_bound != depth_stencil_view_bound)
      state->dirty |= D3D12_CMD_DRAW_DIRTY_DEPTH_BOUNDS;
   dirty = state != NULL ? state->dirty : D3D12_CMD_DRAW_DIRTY_ALL;

   if (state != NULL && (state->scissor_area_width != area_width ||
                         state->scissor_area_height != area_height))
      dirty |= D3D12_CMD_DRAW_DIRTY_SCISSORS;
   const struct d3d12_device_backend *backend;
   HRESULT hr;

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_set_viewports == NULL ||
       dev->backend->cmd->cmd_set_scissors == NULL ||
       dev->backend->cmd->cmd_set_blend_constants == NULL ||
       dev->backend->cmd->cmd_set_stencil_reference == NULL ||
       dev->backend->cmd->cmd_set_depth_bias == NULL) {
      D3D12_LOG_ONCE("flush dynamic no backend",
                     "d3d12_cmd_draw_flush_dynamic: this build has no command "
                     "backend, the dynamic state of command list %p cannot "
                     "be set, report E_FAIL (0x80004005)",
                     hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   backend = dev->backend;

   if ((dirty & D3D12_CMD_DRAW_DIRTY_VIEWPORTS) != 0) {
      /* 视口个数 0 照 vkd3d-proton 设一个 1×1 的占位视口
       * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:8455-8466]：Vulkan 绘制时
       * 视口个数不得为 0，D3D12 的 0 个视口表示不光栅化；裁剪框随之设成空矩形
       * （下一段），光栅化不产生片元，顶点一侧仍然执行。 */
      static const struct d3d12_draw_viewport placeholder = { 0.0f, 0.0f, 1.0f,
                                                              1.0f, 0.0f, 1.0f };
      uint32_t count = state != NULL ? state->viewport_count : 0;
      const struct d3d12_draw_viewport *viewports =
         count > 0 ? state->viewport : &placeholder;

      hr = backend->cmd->cmd_set_viewports(dev, cmdbuf, count > 0 ? count : 1,
                                      viewports);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("flush viewports backend failed",
                        "d3d12_cmd_draw_flush_dynamic: command list %p: "
                        "backend cmd_set_viewports returned HRESULT 0x%08lx",
                        hCommandList.pDrvPrivate, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_log_verbose("d3d12_cmd_draw_flush_dynamic: command list %p: "
                        "viewports set: count=%u%s",
                        hCommandList.pDrvPrivate, (unsigned)count,
                        count > 0 ? "" : " (placeholder 1x1 viewport)");
      if (state != NULL)
         state->dirty &= ~(uint32_t)D3D12_CMD_DRAW_DIRTY_VIEWPORTS;
   }

   if ((dirty & D3D12_CMD_DRAW_DIRTY_SCISSORS) != 0) {
      /* 照 vkd3d-proton：裁剪框个数取视口个数（Vulkan 要求绘制时两者相等），
       * 没有存的裁剪框按空矩形，再钳到视口与渲染区域之内；视口个数 0 时设一个
       * 空矩形，与上一段的占位视口配对。 */
      static const struct d3d12_draw_scissor empty = { 0, 0, 0, 0 };
      struct d3d12_draw_scissor clamped[D3D12_CMD_DRAW_MAX_VIEWPORTS];
      uint32_t count = state != NULL ? state->viewport_count : 0;

      clamped[0] = empty;
      for (uint32_t i = 0; i < count; i++) {
         d3d12_draw_scissor_clamp(
            &state->viewport[i],
            i < state->scissor_count ? &state->scissor[i] : &empty, area_width,
            area_height, &clamped[i]);
      }
      hr = backend->cmd->cmd_set_scissors(dev, cmdbuf, count > 0 ? count : 1,
                                     clamped);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("flush scissors backend failed",
                        "d3d12_cmd_draw_flush_dynamic: command list %p: "
                        "backend cmd_set_scissors returned HRESULT 0x%08lx",
                        hCommandList.pDrvPrivate, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_log_verbose("d3d12_cmd_draw_flush_dynamic: command list %p: "
                        "scissors set: count=%u, first %u,%u %ux%u in render "
                        "area %ux%u",
                        hCommandList.pDrvPrivate, (unsigned)count,
                        (unsigned)clamped[0].x, (unsigned)clamped[0].y,
                        (unsigned)clamped[0].width,
                        (unsigned)clamped[0].height, (unsigned)area_width,
                        (unsigned)area_height);
      if (state != NULL) {
         state->dirty &= ~(uint32_t)D3D12_CMD_DRAW_DIRTY_SCISSORS;
         state->scissor_area_width = area_width;
         state->scissor_area_height = area_height;
      }
   }

   if ((dirty & D3D12_CMD_DRAW_DIRTY_BLEND_CONSTANTS) != 0) {
      const float *constants =
         state != NULL ? state->blend_constants : blend_defaults;

      hr = backend->cmd->cmd_set_blend_constants(dev, cmdbuf, constants);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("flush blend backend failed",
                        "d3d12_cmd_draw_flush_dynamic: command list %p: "
                        "backend cmd_set_blend_constants returned HRESULT "
                        "0x%08lx",
                        hCommandList.pDrvPrivate, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_log_verbose("d3d12_cmd_draw_flush_dynamic: command list %p: "
                        "blend constants set",
                        hCommandList.pDrvPrivate);
      if (state != NULL)
         state->dirty &= ~(uint32_t)D3D12_CMD_DRAW_DIRTY_BLEND_CONSTANTS;
   }

   if ((dirty & D3D12_CMD_DRAW_DIRTY_DEPTH_BOUNDS) != 0 &&
       depth_bounds_test_enable) {
      float min_depth_bounds = state != NULL ? state->depth_bounds_min : 0.0f;
      float max_depth_bounds = state != NULL ? state->depth_bounds_max : 1.0f;

      /* 没有 DSV 时让固定功能的深度范围测试恒通过，同时保留列表里的原值。 */
      if (!depth_stencil_view_bound) {
         min_depth_bounds = -FLT_MAX;
         max_depth_bounds = FLT_MAX;
      }
      if (backend->cmd->cmd_set_depth_bounds == NULL) {
         D3D12_LOG_ONCE("flush depth bounds no backend",
                        "d3d12_cmd_draw_flush_dynamic: command list %p: this "
                        "build has no depth bounds backend, the dynamic state "
                        "cannot be set, report E_FAIL (0x80004005)",
                        hCommandList.pDrvPrivate);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return false;
      }
      hr = backend->cmd->cmd_set_depth_bounds(dev, cmdbuf, min_depth_bounds,
                                         max_depth_bounds);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("flush depth bounds backend failed",
                        "d3d12_cmd_draw_flush_dynamic: command list %p: "
                        "backend cmd_set_depth_bounds returned HRESULT "
                        "0x%08lx (min %g, max %g)",
                        hCommandList.pDrvPrivate, (unsigned long)hr,
                        (double)min_depth_bounds, (double)max_depth_bounds);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_log_verbose("d3d12_cmd_draw_flush_dynamic: command list %p: "
                        "depth bounds set: min %g, max %g (dsv %d)",
                        hCommandList.pDrvPrivate, (double)min_depth_bounds,
                        (double)max_depth_bounds,
                        depth_stencil_view_bound ? 1 : 0);
      if (state != NULL) {
         state->dirty &= ~(uint32_t)D3D12_CMD_DRAW_DIRTY_DEPTH_BOUNDS;
         state->depth_bounds_dsv_bound = depth_stencil_view_bound;
      }
   }

   if ((dirty & D3D12_CMD_DRAW_DIRTY_STENCIL_REFERENCE) != 0) {
      uint32_t front = state != NULL ? state->stencil_ref_front : 0;
      uint32_t back = state != NULL ? state->stencil_ref_back : 0;

      hr = backend->cmd->cmd_set_stencil_reference(dev, cmdbuf, front, back);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("flush stencil backend failed",
                        "d3d12_cmd_draw_flush_dynamic: command list %p: "
                        "backend cmd_set_stencil_reference returned HRESULT "
                        "0x%08lx",
                        hCommandList.pDrvPrivate, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_log_verbose("d3d12_cmd_draw_flush_dynamic: command list %p: "
                        "stencil reference set: front %u, back %u",
                        hCommandList.pDrvPrivate, (unsigned)front,
                        (unsigned)back);
      if (state != NULL)
         state->dirty &= ~(uint32_t)D3D12_CMD_DRAW_DIRTY_STENCIL_REFERENCE;
   }

   /* 深度偏移：列表设过（RSSetDepthBias）取列表的三值，没设过取管线状态的
    * 光栅化三值；开关 = 常数项非 0 或斜率项非 0（钳位单独非 0 不开，与
    * d3d12_rasterizer_vk.c 的规则相同）。浮点按原值交，不钳位。 */
   if ((dirty & D3D12_CMD_DRAW_DIRTY_DEPTH_BIAS) != 0) {
      static const struct d3d12_cmd_draw_depth_bias zero_bias = { 0.0f, 0.0f,
                                                                  0.0f };
      struct d3d12_cmd_draw_depth_bias bias;
      bool enable;

      if (state != NULL && state->depth_bias_set) {
         bias.constant_factor = state->depth_bias_constant;
         bias.clamp = state->depth_bias_clamp;
         bias.slope_factor = state->depth_bias_slope;
      } else {
         bias = pso_bias != NULL ? *pso_bias : zero_bias;
      }
      enable = bias.constant_factor != 0.0f || bias.slope_factor != 0.0f;

      hr = backend->cmd->cmd_set_depth_bias(dev, cmdbuf, enable,
                                       bias.constant_factor, bias.clamp,
                                       bias.slope_factor);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("flush depth bias backend failed",
                        "d3d12_cmd_draw_flush_dynamic: command list %p: "
                        "backend cmd_set_depth_bias returned HRESULT 0x%08lx "
                        "(enable %d, constant %g, clamp %g, slope %g)",
                        hCommandList.pDrvPrivate, (unsigned long)hr,
                        (int)enable, (double)bias.constant_factor,
                        (double)bias.clamp,
                        (double)bias.slope_factor);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_log_verbose("d3d12_cmd_draw_flush_dynamic: command list %p: "
                        "depth bias set: enable %d, constant %g, clamp %g, "
                        "slope %g (list %d)",
                        hCommandList.pDrvPrivate, (int)enable,
                        (double)bias.constant_factor, (double)bias.clamp,
                        (double)bias.slope_factor,
                        state != NULL && state->depth_bias_set ? 1 : 0);
      if (state != NULL)
         state->dirty &= ~(uint32_t)D3D12_CMD_DRAW_DIRTY_DEPTH_BIAS;
   }

   return true;
}
