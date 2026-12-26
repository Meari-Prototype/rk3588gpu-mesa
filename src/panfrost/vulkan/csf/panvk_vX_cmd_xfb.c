/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-GTS-GEOM、VK-GTS-STATS
 */

/* 变换反馈缓冲绑定与 Begin/End 命令入口。原在 panvk_vX_cmd_gs.c。
 * include 列表沿用 panvk_vX_cmd_gs.c，使编译上下文与原处一致。 */

#include "genxml/gen_macros.h"

/* rk3588gpu-win：setup 内核在本文件手工派发，FAU 块（sysvals + 内核
 * 入参）的排布用这份头。 */
#include "bifrost/bifrost_compile.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "panvk_bary_route.h"
#include "panvk_buffer.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_dispatch.h"
#include "panvk_cmd_gs.h"
#include "panvk_cmd_gs_indirect.h"
#include "panvk_cmd_gs_params.h"
#include "panvk_cmd_precomp.h"
#include "panvk_cmd_tess.h"
#include "panvk_cmd_tess_chain.h"
#include "panvk_cmd_tess_indirect.h"
#include "panvk_cmd_tess_params.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_macros.h"
#include "panvk_mempool.h"
#include "panvk_nir_lower_gs.h"
#include "panvk_nir_lower_poly.h"
#include "panvk_passthrough_gs.h"
#include "panvk_physical_device.h"
#include "panvk_polygon_mode_draw.h"
#include "panvk_polygon_mode_gs.h"
#include "panvk_precomp_cache.h"
#include "panvk_query_pool.h"
#include "panvk_shader.h"
#include "panvk_tess.h"
#include "panvk_tls_layout.h"
#include "panvk_vs_sidefx.h"

#include "pan_desc.h"
#include "pan_encoder.h"
#include "pan_props.h"

#include "util/os_misc.h"
#include "util/u_atomic.h"

#include "compiler/shader_enums.h"
#include "util/u_math.h"
#include "vk_util.h"

#include "panvk_cmd_gs_priv.h"

/* rk3588gpu-win：绑定缓冲或计数缓冲没有设备地址的两类原因。每类各记一个计数器，
 * 前 4 次写一行，之后每 1024 次写一次，写法照 cmd_gs.c 的 gs_skip：写对象（命令缓冲）、
 * 字段（哪一类、哪个绑定、地址、大小）与取值。 */
enum panvk_xfb_bad_buffer_reason {
   /* 绑定的流输出缓冲没有设备地址。 */
   PANVK_XFB_BAD_BINDING_BUFFER,

   /* 计数缓冲没有设备地址。 */
   PANVK_XFB_BAD_COUNTER_BUFFER,

   PANVK_XFB_BAD_BUFFER_REASON_COUNT,
};

static const char *
xfb_bad_buffer_reason_str(enum panvk_xfb_bad_buffer_reason reason)
{
   switch (reason) {
   case PANVK_XFB_BAD_BINDING_BUFFER:
      return "buffer";
   case PANVK_XFB_BAD_COUNTER_BUFFER:
      return "counter buffer";
   default:
      return "unknown";
   }
}

/* rk3588gpu-win：范围非 0 但没有设备地址：这一路写不出去。范围是 0 是应用合法的
 * "不捕获"，调用方不调用本函数。 */
static void
xfb_skip_bad_buffer(struct panvk_cmd_buffer *cmdbuf,
                    enum panvk_xfb_bad_buffer_reason reason, unsigned binding,
                    uint64_t addr, uint64_t size)
{
   static unsigned counter[PANVK_XFB_BAD_BUFFER_REASON_COUNT];
   unsigned n = p_atomic_inc_return(&counter[reason]);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: transform feedback %s %u on command buffer %p cannot be "
             "accessed (device address 0x%" PRIx64 ", size %" PRIu64
             " bytes); writes to this stream are discarded; #%u of this kind",
             xfb_bad_buffer_reason_str(reason), binding, (void *)cmdbuf, addr,
             size, n);
}

/* rk3588gpu-win：绑定流输出缓冲。四个绑定各记设备地址与字节数，绘制时填进
 * poly_geometry_params 的 xfb_base_original 与 xfb_size。
 *
 * 地址加上绑定时给的偏移，范围按 VkBuffer 的大小截断；pSizes 为空或给
 * VK_WHOLE_SIZE 时取剩余的全部。poly 的 xfb_size 是 32 位，容量上限报的就是
 * UINT32_MAX，超出部分截掉。 */
VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBindTransformFeedbackBuffersEXT)(
   VkCommandBuffer commandBuffer, uint32_t firstBinding, uint32_t bindingCount,
   const VkBuffer *pBuffers, const VkDeviceSize *pOffsets,
   const VkDeviceSize *pSizes)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   for (uint32_t i = 0; i < bindingCount; i++) {
      VK_FROM_HANDLE(panvk_buffer, buffer, pBuffers[i]);
      const unsigned binding = firstBinding + i;
      const uint64_t offset = pOffsets ? pOffsets[i] : 0;
      const uint64_t buf_size = buffer->vk.size;
      uint64_t size = 0;

      if (offset < buf_size) {
         size = pSizes && pSizes[i] != VK_WHOLE_SIZE ? pSizes[i]
                                                     : buf_size - offset;
         size = MIN2(size, buf_size - offset);
      }

      uint64_t addr = size ? panvk_buffer_gpu_ptr(buffer, offset) : 0;

      if (size && !addr) {
         xfb_skip_bad_buffer(cmdbuf, PANVK_XFB_BAD_BINDING_BUFFER, binding,
                             addr, size);
         size = 0;
      }

      cmdbuf->state.gfx.xfb.bufs[binding] = (struct panvk_xfb_binding){
         .addr = addr,
         .size = (uint32_t)MIN2(size, (uint64_t)UINT32_MAX),
      };
   }
}

/* rk3588gpu-win：Begin 与 End 用到的偏移槽，第一次用时在命令缓冲内存里分。
 * 四个流各一个 u32，放一起便于 End 一次拷回。 */
static bool
xfb_get_offsets(struct panvk_cmd_buffer *cmdbuf)
{
   if (cmdbuf->state.gfx.xfb.offsets)
      return true;

   struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, MAX_XFB_BUFFERS * sizeof(uint32_t), sizeof(uint32_t));

   if (!mem.gpu)
      return false;

   cmdbuf->state.gfx.xfb.offsets = mem.gpu;
   return true;
}

/* rk3588gpu-win：一次 32 位拷贝，源与目的都是设备地址。装载后等 LS 记分板，
 * 才能改写地址寄存器与数据寄存器；存储后再等一次，下一次循环才敢重用它们。 */
static void
xfb_copy_word(struct cs_builder *b, struct cs_index addr, struct cs_index value,
              uint64_t src, uint64_t dst)
{
   cs_move64_to(b, addr, src);
   cs_load32_to(b, value, addr, 0);
   cs_flush_loads(b);

   cs_move64_to(b, addr, dst);
   cs_store32(b, value, addr, 0);
   cs_flush_stores(b);
}

/* rk3588gpu-win：计数缓冲与偏移槽之间的拷贝，写在顶点/分块命令流上。
 *
 * begin 为真时从这一路给的计数缓冲读进槽，没给的槽填 0（Vulkan 规定没给计数
 * 缓冲时按 0 字节偏移算）；否则把槽写回给了的计数缓冲，没给的不管。hk 用
 * libagx_copy_xfb_counters 内核做这件事，libpan 没有这个内核。这里用命令流的装载
 * 与存储指令代它：每个槽一到两次，次数固定为四个，不值得为它加一个内核。
 *
 * 次序要求：Begin 的写在 pre-GS 读之前要失效只读缓存，所以拷贝之后置
 * gs_compute_unsynced，下一次派发前的屏障补等待与缓存维护；End 的读在 pre-GS 写
 * 之后，由调用方先补一次计算屏障。
 */
static void
xfb_copy_counters(struct panvk_cmd_buffer *cmdbuf, uint32_t first,
                  uint32_t count, const VkBuffer *pCounterBuffers,
                  const VkDeviceSize *pCounterBufferOffsets, bool begin)
{
   struct panvk_cmd_graphics_state *gfx = &cmdbuf->state.gfx;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b = get_vt_builder(cmdbuf);
   struct cs_index addr = cs_scratch_reg64(b, 0);
   struct cs_index value = cs_scratch_reg32(b, 2);

   for (unsigned i = 0; i < MAX_XFB_BUFFERS; i++) {
      const uint64_t slot = gfx->xfb.offsets + i * sizeof(uint32_t);
      /* pCounterBuffers 可以为空：规范只要求它不为空时数组有效。为空时所有槽按
       * 没有计数缓冲处理，Begin 填 0，End 不拷。 */
      const bool given = pCounterBuffers != NULL && i >= first &&
                         i - first < count &&
                         pCounterBuffers[i - first] != VK_NULL_HANDLE;
      uint64_t counter = 0; /* 0 表示这一路没有可用的计数缓冲 */

      if (given) {
         VK_FROM_HANDLE(panvk_buffer, buffer, pCounterBuffers[i - first]);
         const uint64_t offset =
            pCounterBufferOffsets ? pCounterBufferOffsets[i - first] : 0;

         counter = panvk_buffer_gpu_ptr(buffer, offset);

         if (!counter) {
            const uint64_t buf_size = buffer->vk.size;
            xfb_skip_bad_buffer(cmdbuf, PANVK_XFB_BAD_COUNTER_BUFFER, i,
                                counter,
                                offset < buf_size ? buf_size - offset : 0);
         }
      }

      if (counter) {
         if (begin)
            xfb_copy_word(b, addr, value, counter, slot);
         else
            xfb_copy_word(b, addr, value, slot, counter);
      } else if (begin) {
         /* 没给计数缓冲：这一路从 0 字节开始。 */
         cs_move32_to(b, value, 0);
         cs_move64_to(b, addr, slot);
         cs_store32(b, value, addr, 0);
         cs_flush_stores(b);
      }
   }
}

/* rk3588gpu-win：vkCmdBeginTransformFeedbackEXT 与 vkCmdEndTransformFeedbackEXT
 * 的公共部分。次序与 hk 的 hk_begin_end_xfb 相同，只是拷贝用命令流做。
 *
 * End 之前先补一次计算屏障：上一次绘制的 pre-GS 写的是同一个偏移槽，不等就会
 * 读到旧值。Begin 之后的一次派发由 gs_compute_unsynced 带出屏障。
 *
 * 状态按命令缓冲记：执行次级命令缓冲时不继承主命令缓冲的变换反馈状态，所以应用
 * 要在需要写流输出的命令缓冲里自己 Begin 与 End。这里只改录制的命令缓冲自己的
 * 状态，执行次级命令缓冲时不清。
 */
static void
panvk_cmd_begin_end_xfb(VkCommandBuffer commandBuffer,
                        uint32_t firstCounterBuffer, uint32_t counterBufferCount,
                        const VkBuffer *pCounterBuffers,
                        const VkDeviceSize *pCounterBufferOffsets, bool begin)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_cmd_graphics_state *gfx = &cmdbuf->state.gfx;

   if (!begin && !gfx->xfb.active)
      return;

   if (!xfb_get_offsets(cmdbuf))
      return;

   if (!begin)
      panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   xfb_copy_counters(cmdbuf, firstCounterBuffer, counterBufferCount,
                     pCounterBuffers, pCounterBufferOffsets, begin);

   gfx->xfb.active = begin;

   /* 偏移槽刚被命令流写过：后面的计算读它之前要失效只读缓存。End 也置上，
    * 下一次绘制读到的是拷回去之后的值，与应用的计数缓冲一致。 */
   cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].gs_compute_unsynced = true;
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBeginTransformFeedbackEXT)(
   VkCommandBuffer commandBuffer, uint32_t firstCounterBuffer,
   uint32_t counterBufferCount, const VkBuffer *pCounterBuffers,
   const VkDeviceSize *pCounterBufferOffsets)
{
   panvk_cmd_begin_end_xfb(commandBuffer, firstCounterBuffer, counterBufferCount,
                           pCounterBuffers, pCounterBufferOffsets, true);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdEndTransformFeedbackEXT)(
   VkCommandBuffer commandBuffer, uint32_t firstCounterBuffer,
   uint32_t counterBufferCount, const VkBuffer *pCounterBuffers,
   const VkDeviceSize *pCounterBufferOffsets)
{
   panvk_cmd_begin_end_xfb(commandBuffer, firstCounterBuffer, counterBufferCount,
                           pCounterBuffers, pCounterBufferOffsets, false);
}
