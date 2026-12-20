/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-X12-ISTAT、D12-PVK-API
 *
 * D3D12 的 ExecuteIndirect 在内部逻辑设备上的逐条展开：命令签名改根参数、顶点
 * 缓冲、索引缓冲或递增常量时，PanVK 一侧在 CPU 上对 MaxCommandCount 条命令逐条
 * 录一次只含一条命令的间接绘制或间接派发。动作参数是网格派发（DISPATCH_MESH）的
 * 图形签名录的是间接网格绘制（CmdDrawMeshTasksIndirectEXT，条数 1）：网格管线没有
 * 输入装配，补丁表里只有根参数项，三个组数由 GPU 从参数缓冲读、CPU 不读。每条命令
 * 录制时 PanVK 仍然按 CPU 的状态打包推常量块、驱动集与内核参数，打包处读命令缓冲
 * 的间接执行状态（csf/panvk_istat.h），把本条命令的参数补进刚打包的那一份。本文件
 * 只做逐条展开本身与守卫的设置：补丁录在各打包处（推常量、顶点缓冲、索引缓冲），
 * 各自由那一侧的命令流完成。
 *
 * 签名带索引缓冲项时每条命令录两遍：第一遍按 16 位索引、图元重启取签名给的
 * restart16，第二遍按 32 位、restart32。两遍都录，由索引格式守卫按命令里的
 * DXGI_FORMAT 选一遍执行；各读取处按这一遍的常数补地址与元素数。网格派发的签名
 * 不带顶点与索引缓冲项，没有这两遍，也没有图元重启与索引格式的守卫。
 *
 * 本文件只被 D3D12 驱动编译，编进带 -DPAN_ARCH=10 的那份静态库
 * （src/panfrost/d3d12/meson.build 的 d3d12_panvk_dev_shader）：它读写命令缓冲的
 * 状态，布局随架构变化。D3D12 那一档只在 v10 上运行（假 kmod 设备与开发板都是
 * v10），读命令缓冲的入口另核运行中的架构，不是 v10 时写一行原因并拒绝。
 *
 * 函数声明与每个入口的返回值含义在 panvk_d3d12.h（模块文档
 * rk3588gpu-win/docs/d3d12/backend/internal-api/）。
 */

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "util/log.h"
#include "util/u_atomic.h"

#include "panvk_d3d12.h"

#include "panvk_buffer.h"
#include "panvk_device.h"
#include "panvk_physical_device.h"

#include "model/pan_model.h"

/* 这个头在本编译单元里会报未使用的静态函数，以及不带说明的 static_assert。
 * 诊断在头文件里。包含期间忽略这两类诊断，不改那个头。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wc23-extensions"
#include "csf/panvk_cmd_buffer.h"
#pragma clang diagnostic pop

#ifdef PAN_WDDM

/* 每项是一个只写第一次的原因，之后只计数：同一原因重复出现时日志不被同样的
 * 行占满。计数走原子加：录制中的命令列表可能从多个线程调到这里。 */
enum panvk_d3d12_istat_log_reason {
   PANVK_D3D12_ISTAT_LOG_PARAMS = 0,
   PANVK_D3D12_ISTAT_LOG_ARCH,
   PANVK_D3D12_ISTAT_LOG_OPS,
   PANVK_D3D12_ISTAT_LOG_ALIGN,
   PANVK_D3D12_ISTAT_LOG_ACTION,
   PANVK_D3D12_ISTAT_LOG_OP_KIND,
   PANVK_D3D12_ISTAT_LOG_OP_SRC,
   PANVK_D3D12_ISTAT_LOG_OP_DST,
   PANVK_D3D12_ISTAT_LOG_VB_SLOT,
   PANVK_D3D12_ISTAT_LOG_IB_COUNT,
   PANVK_D3D12_ISTAT_LOG_IB_NOT_INDEXED,
   PANVK_D3D12_ISTAT_LOG_DISPATCH_OP,
   PANVK_D3D12_ISTAT_LOG_MESH_OP,
   /* 光线追踪派发一项（panvk_d3d12_internal_cmd_trace_rays_indirect_state）：补丁表
    * 里的顶点与索引缓冲项、间接光追派发要的扩展、特性、分发表入口与缓冲的设备地址
    * 各一条。 */
   PANVK_D3D12_ISTAT_LOG_RAYS_OP,
   PANVK_D3D12_ISTAT_LOG_RAYS_EXT,
   PANVK_D3D12_ISTAT_LOG_RAYS_FEATURE,
   PANVK_D3D12_ISTAT_LOG_RAYS_DISPATCH,
   PANVK_D3D12_ISTAT_LOG_RAYS_ADDRESS,
   PANVK_D3D12_ISTAT_LOG_COUNT,
};

static uint32_t panvk_d3d12_istat_logs[PANVK_D3D12_ISTAT_LOG_COUNT];

static bool
panvk_d3d12_istat_log_once(enum panvk_d3d12_istat_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_istat_logs[reason]) == 1;
}

static const char *
panvk_d3d12_istat_ptr(const void *ptr)
{
   return ptr == NULL ? "NULL" : "valid";
}

/* 缓冲句柄的日志用词。32 位目标上 VkBuffer 是 uint64_t，与指针不能互相转换，
 * 因此单独判断，照 VK_NULL_HANDLE。 */
static const char *
panvk_d3d12_istat_buffer(VkBuffer buffer)
{
   return buffer == VK_NULL_HANDLE ? "NULL" : "valid";
}

/* 取命令缓冲并按运行中的架构核对。本文件按 v10 编译：struct panvk_cmd_buffer 的
 * 状态布局随架构变化，v10 以外读到的偏移不对。命令缓冲为空时什么也不写（调用方
 * 在参数那一行已经写出），架构不对时写一行原因。 */
static struct panvk_cmd_buffer *
panvk_d3d12_istat_cmdbuf(VkCommandBuffer cmdbuf, const char *entry)
{
   struct panvk_cmd_buffer *cmd;
   struct panvk_physical_device *pdev;
   unsigned arch = 0;

   VK_FROM_HANDLE(panvk_cmd_buffer, cmd_handle, cmdbuf);
   cmd = cmd_handle;
   pdev = to_panvk_physical_device(cmd->vk.base.device->physical);
   if (pdev->kmod.dev != NULL)
      arch = pan_arch(pdev->kmod.dev->props.gpu_id);

   if (arch != 10) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_ARCH))
         mesa_loge("panvk_d3d12: indirect state %s rejected: gpu_id=0x%x "
                   "(is arch %u; this file reads the v10 command buffer state)",
                   entry,
                   pdev->kmod.dev == NULL ? 0 : pdev->kmod.dev->props.gpu_id,
                   arch);
      return NULL;
   }

   return cmd;
}

/* 补丁表一项里的参数字节数。递增常量不占参数缓冲（D3D12 的规范）。 */
static uint32_t
panvk_d3d12_istat_op_bytes(uint32_t kind)
{
   switch (kind) {
   case PANVK_D3D12_ISTAT_PUSH32:
      return 4;
   case PANVK_D3D12_ISTAT_INCR:
      return 0;
   case PANVK_D3D12_ISTAT_VB:
   case PANVK_D3D12_ISTAT_IB:
      return 16;
   default:
      return 0;
   }
}

/* 核对补丁表。entry 是入口的日志用词（draw、mesh draw 或 dispatch），draw 为真时
 * 按绘制的规则核对（带不带索引、动作参数的位置），为假时按派发的规则核对（不接受
 * 顶点与索引缓冲项）。mesh 为真时是网格派发的一支：同样不接受顶点与索引缓冲项
 * （网格管线没有输入装配）。通过回 true。 */
static bool
panvk_d3d12_istat_desc_valid(const char *entry,
                             const struct panvk_d3d12_istat_desc *desc,
                             uint32_t stride, bool indexed, bool draw,
                             bool mesh)
{
   if (desc->op_count > PANVK_D3D12_ISTAT_MAX_OPS ||
       (desc->op_count != 0 && desc->ops == NULL)) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_OPS))
         mesa_loge("panvk_d3d12: indirect state %s rejected: op_count=%u, "
                   "ops=%s (at most %u items are accepted, and a non-zero "
                   "count needs the table)",
                   entry, desc->op_count, panvk_d3d12_istat_ptr(desc->ops),
                   PANVK_D3D12_ISTAT_MAX_OPS);
      return false;
   }

   unsigned index_buffers = 0;

   for (uint32_t i = 0; i < desc->op_count; i++) {
      const struct panvk_d3d12_istat_op *op = &desc->ops[i];
      const uint32_t bytes = panvk_d3d12_istat_op_bytes(op->kind);

      switch (op->kind) {
      case PANVK_D3D12_ISTAT_PUSH32:
      case PANVK_D3D12_ISTAT_INCR:
      case PANVK_D3D12_ISTAT_VB:
      case PANVK_D3D12_ISTAT_IB:
         break;

      default:
         if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_OP_KIND))
            mesa_loge("panvk_d3d12: indirect state %s rejected: op%u.kind=%u "
                      "(is not one of PUSH32 %u, INCR %u, VB %u, IB %u)",
                      entry, i, op->kind, PANVK_D3D12_ISTAT_PUSH32,
                      PANVK_D3D12_ISTAT_INCR, PANVK_D3D12_ISTAT_VB,
                      PANVK_D3D12_ISTAT_IB);
         return false;
      }

      if ((op->src_offset & 3u) != 0 ||
          (uint64_t)op->src_offset + bytes > stride) {
         if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_OP_SRC))
            mesa_loge("panvk_d3d12: indirect state %s rejected: op%u."
                      "src_offset=%u, %u byte(s) (is not 4-byte aligned, or "
                      "runs past stride %u)",
                      entry, i, op->src_offset, bytes, stride);
         return false;
      }

      if ((op->kind == PANVK_D3D12_ISTAT_PUSH32 ||
           op->kind == PANVK_D3D12_ISTAT_INCR) &&
          op->dst >= 64) {
         if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_OP_DST))
            mesa_loge("panvk_d3d12: indirect state %s rejected: op%u.dst=%u "
                      "(is not below the 64 push constant dwords)",
                      entry, i, op->dst);
         return false;
      }

      if (op->kind == PANVK_D3D12_ISTAT_VB && op->dst >= MAX_VBS) {
         if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_VB_SLOT))
            mesa_loge("panvk_d3d12: indirect state %s rejected: op%u.dst=%u "
                      "(vertex buffer slot is not below %u)",
                      entry, i, op->dst, MAX_VBS);
         return false;
      }

      if (mesh && (op->kind == PANVK_D3D12_ISTAT_VB ||
                   op->kind == PANVK_D3D12_ISTAT_IB)) {
         if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_MESH_OP))
            mesa_loge("panvk_d3d12: indirect state %s rejected: op%u.kind=%u "
                      "(a mesh dispatch signature cannot change vertex or "
                      "index buffers)",
                      entry, i, op->kind);
         return false;
      }

      if (!draw && (op->kind == PANVK_D3D12_ISTAT_VB ||
                    op->kind == PANVK_D3D12_ISTAT_IB)) {
         /* 计算签名与光追派发各用一句：计算那一行的原文逐字不变，光追派发另写一句、
          * 另记一个原因（entry 就是入口的日志用词，见本函数头）。 */
         if (strcmp(entry, "ray dispatch") == 0) {
            if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_RAYS_OP))
               mesa_loge("panvk_d3d12: indirect state %s rejected: "
                         "op%u.kind=%u (a ray dispatch signature cannot "
                         "change vertex or index buffers)",
                         entry, i, op->kind);
         } else if (panvk_d3d12_istat_log_once(
                       PANVK_D3D12_ISTAT_LOG_DISPATCH_OP)) {
            mesa_loge("panvk_d3d12: indirect state %s rejected: op%u.kind=%u "
                      "(a dispatch signature cannot change vertex or index "
                      "buffers)",
                      entry, i, op->kind);
         }
         return false;
      }

      if (op->kind == PANVK_D3D12_ISTAT_IB) {
         index_buffers++;

         if (index_buffers > 1) {
            if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_IB_COUNT))
               mesa_loge("panvk_d3d12: indirect state %s rejected: op%u "
                         "(has more than one index buffer argument)",
                         entry, i);
            return false;
         }

         if (!indexed) {
            if (panvk_d3d12_istat_log_once(
                   PANVK_D3D12_ISTAT_LOG_IB_NOT_INDEXED))
               mesa_loge("panvk_d3d12: indirect state %s rejected: op%u.kind="
                         "IB (the signature has an index buffer but the draw "
                         "is not indexed)",
                         entry, i);
            return false;
         }
      }
   }

   return true;
}

/* 补丁表里有没有顶点缓冲项。有的话每条命令的驱动集都要重新打包：补丁写进本条命
 * 令自己的一份，别的绘制还要读的驱动集不被改到。走到这里的补丁表已经核过类型与项
 * 数。 */
static bool
panvk_d3d12_istat_has_vb_op(const struct panvk_d3d12_istat_desc *desc)
{
   for (uint32_t i = 0; i < desc->op_count; i++) {
      if (desc->ops[i].kind == PANVK_D3D12_ISTAT_VB)
         return true;
   }

   return false;
}

/* 补丁表里有没有索引缓冲项。有的话每条命令录两遍（16 位与 32 位索引各一遍），每遍
 * 设命令缓冲的索引缓冲占位与图元重启。走到这里的补丁表已经核过类型与项数。 */
static bool
panvk_d3d12_istat_has_ib_op(const struct panvk_d3d12_istat_desc *desc)
{
   return panvk_istat_ib_op_src(desc) >= 0;
}

/* 推常量区里递增常量项的落点（双字号），没有时回 -1。签名一侧已核最多一个。 */
static int
panvk_d3d12_istat_incrementing_dst(const struct panvk_d3d12_istat_desc *desc)
{
   for (uint32_t i = 0; i < desc->op_count; i++) {
      if (desc->ops[i].kind == PANVK_D3D12_ISTAT_INCR)
         return (int)desc->ops[i].dst;
   }

   return -1;
}

/* 第 i 条命令的某一遍录制之前设状态：间接执行状态、本遍的索引字节数与格式守卫，
 * 以及有计数缓冲时的计数守卫。索引缓冲的占位与图元重启由调用处在设完状态之后写：
 * 它们属于命令缓冲的状态，要在每条命令之间复原。 */
static void
panvk_d3d12_istat_begin_command(struct panvk_cmd_buffer *cmd,
                                const struct panvk_d3d12_istat_desc *desc,
                                uint64_t cmd_addr, uint32_t index,
                                bool has_count, uint64_t count_addr)
{
   cmd->state.istat = (struct panvk_istat_state){
      .active = true,
      .desc = desc,
      .cmd_addr = cmd_addr,
      .index = index,
   };

   /* 守卫与谓词共用条件渲染的状态：计数那三项按本条命令设，索引格式那一项由
    * 改索引缓冲的签名在自己的两遍录制里另设。 */
   memset(&cmd->state.cond_render.guard, 0,
          sizeof(cmd->state.cond_render.guard));
   cmd->state.cond_render.guard.count = has_count;
   cmd->state.cond_render.guard.count_addr = count_addr;
   cmd->state.cond_render.guard.index = index;
}

/* 录一条命令的一遍之前写命令缓冲的索引缓冲状态与图元重启：两遍的位宽与重启是签名
 * 按管线状态给出、CPU 已知的常数，格式守卫按命令里的 DXGI_FORMAT 选一遍。索引缓冲
 * 写占位（地址 0x1000、字节数 0）：各读取处从本条命令补真实的地址与大小，占位使
 * CPU 这一侧算出的元素数都是 0，补丁不改的地方读到的也是空视图。 */
static void
panvk_d3d12_istat_begin_pass(struct panvk_cmd_buffer *cmd,
                             const struct panvk_d3d12_istat_desc *desc,
                             unsigned pass, uint64_t cmd_addr)
{
   const int src = panvk_istat_ib_op_src(desc);
   const uint32_t size_B = panvk_istat_ib_pass_size(pass);

   cmd->state.gfx.ib.dev_addr = PANVK_ISTAT_EMPTY_IB_ADDR;
   cmd->state.gfx.ib.size = 0;
   cmd->state.gfx.ib.index_size = size_B;
   gfx_state_set_dirty(cmd, IB);

   cmd->vk.dynamic_graphics_state.ia.primitive_restart_enable =
      panvk_istat_ib_pass_restart(desc, pass);
   BITSET_SET(cmd->vk.dynamic_graphics_state.dirty,
              MESA_VK_DYNAMIC_IA_PRIMITIVE_RESTART_ENABLE);

   cmd->state.istat.ib_size_B = size_B;

   cmd->state.cond_render.guard.fmt = true;
   cmd->state.cond_render.guard.fmt_addr = cmd_addr + (uint64_t)src + 12;
   cmd->state.cond_render.guard.want32 = panvk_istat_ib_pass_32(pass);
}

/* 全部命令录完之后清状态：之后的绘制与派发不再补参数，守卫不再生效。 */
static void
panvk_d3d12_istat_end_commands(struct panvk_cmd_buffer *cmd)
{
   cmd->state.istat = (struct panvk_istat_state){0};
   memset(&cmd->state.cond_render.guard, 0,
          sizeof(cmd->state.cond_render.guard));
}

VkResult
panvk_d3d12_internal_cmd_draw_indirect_state(
   struct panvk_device *device, void *cmdbuf, bool indexed, VkBuffer buffer,
   uint64_t offset, uint32_t stride, uint32_t action_offset, uint32_t max_count,
   VkBuffer count_buffer, uint64_t count_offset,
   const struct panvk_d3d12_istat_desc *desc)
{
   const VkCommandBuffer cmdbuf_handle = (VkCommandBuffer)cmdbuf;
   const bool has_count = count_buffer != VK_NULL_HANDLE;
   /* 一条动作参数的字节数：VkDrawIndirectCommand 16、VkDrawIndexedIndirectCommand
    * 20（D3D12 的绘制参数四个双字，带索引的多一个起点的顶点号）。 */
   const uint32_t command_bytes = indexed ? 20u : 16u;

   if (device == NULL || cmdbuf == NULL || buffer == VK_NULL_HANDLE ||
       desc == NULL) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_PARAMS))
         mesa_loge("panvk_d3d12: indirect state draw rejected: device=%s, "
                   "command buffer=%s, buffer=%s, desc=%s (the call needs all "
                   "four)",
                   panvk_d3d12_istat_ptr(device), panvk_d3d12_istat_ptr(cmdbuf),
                   panvk_d3d12_istat_buffer(buffer),
                   panvk_d3d12_istat_ptr(desc));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if ((offset & 3u) != 0 || (stride & 3u) != 0 ||
       (action_offset & 3u) != 0 || (has_count && (count_offset & 3u) != 0)) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_ALIGN))
         mesa_loge("panvk_d3d12: indirect state draw rejected: offset=0x%"
                   PRIx64 ", stride=%u, action_offset=%u, count_offset=0x%" PRIx64
                   " (an offset or stride is not a multiple of 4)",
                   offset, stride, action_offset, count_offset);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if ((uint64_t)action_offset + command_bytes > stride) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_ACTION))
         mesa_loge("panvk_d3d12: indirect state draw rejected: action_offset="
                   "%u, command_bytes=%u, stride=%u (the action parameter does "
                   "not fit in one command stride)",
                   action_offset, command_bytes, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   struct panvk_cmd_buffer *cmd = NULL;

   if (!panvk_d3d12_istat_desc_valid("draw", desc, stride, indexed, true,
                                     false))
      return VK_ERROR_INITIALIZATION_FAILED;

   /* 条数为 0：什么也不录（与不改状态的入口同一规则）。 */
   if (max_count == 0)
      return VK_SUCCESS;

   cmd = panvk_d3d12_istat_cmdbuf(cmdbuf_handle, "draw");

   if (cmd == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;

   VK_FROM_HANDLE(panvk_buffer, buf, buffer);
   const uint64_t base = panvk_buffer_gpu_ptr(buf, offset);
   uint64_t count_addr = 0;

   if (has_count) {
      VK_FROM_HANDLE(panvk_buffer, count_buf, count_buffer);
      count_addr = panvk_buffer_gpu_ptr(count_buf, count_offset);
   }

   const int incr = panvk_d3d12_istat_incrementing_dst(desc);
   const bool has_vb = panvk_d3d12_istat_has_vb_op(desc);
   const bool has_ib = panvk_d3d12_istat_has_ib_op(desc);
   const unsigned passes = has_ib ? PANVK_ISTAT_IB_PASS_COUNT : 1u;
   uint32_t *push = (uint32_t *)cmd->state.push_constants.data;
   const uint32_t incr_saved = incr >= 0 ? push[incr] : 0;

   /* 索引缓冲状态与图元重启在全部命令录完之后复原：每条命令的两遍各设一次，之后
    * 的绘制按调用方原有的值走。执行之后的复位由运行时的 DDI 调用完成，这里只保证
    * 驱动内的记账与交出去的一致。 */
   const uint64_t ib_addr_saved = cmd->state.gfx.ib.dev_addr;
   const uint64_t ib_size_saved = cmd->state.gfx.ib.size;
   const uint8_t ib_index_size_saved = cmd->state.gfx.ib.index_size;
   const VkBool32 restart_saved =
      cmd->vk.dynamic_graphics_state.ia.primitive_restart_enable;

   for (uint32_t i = 0; i < max_count; i++) {
      const uint64_t cmd_addr = base + (uint64_t)i * stride;
      const uint64_t draw_offset =
         offset + (uint64_t)i * stride + action_offset;

      for (unsigned pass = 0; pass < passes; pass++) {
         panvk_d3d12_istat_begin_command(cmd, desc, cmd_addr, i, has_count,
                                         count_addr);

         if (has_ib)
            panvk_d3d12_istat_begin_pass(cmd, desc, pass, cmd_addr);

         /* 递增常量取命令序号；推常量置脏位，使本条命令的块重新打包，补丁落在
          * 本条命令自己的块上。 */
         if (incr >= 0)
            push[incr] = i;

         gfx_state_set_dirty(cmd, VS_PUSH_UNIFORMS);
         gfx_state_set_dirty(cmd, FS_PUSH_UNIFORMS);

         /* 签名带顶点缓冲项时驱动集也每条命令重新打包：缓冲描述符与属性步长的补丁
          * 落在本条命令自己的一份上。 */
         if (has_vb)
            gfx_state_set_dirty(cmd, VB);

         /* 条数为 1，Vulkan 忽略步长。 */
         if (indexed)
            device->vk.dispatch_table.CmdDrawIndexedIndirect(
               cmdbuf_handle, buffer, draw_offset, 1, 0);
         else
            device->vk.dispatch_table.CmdDrawIndirect(cmdbuf_handle, buffer,
                                                      draw_offset, 1, 0);
      }
   }

   panvk_d3d12_istat_end_commands(cmd);

   if (has_ib) {
      cmd->state.gfx.ib.dev_addr = ib_addr_saved;
      cmd->state.gfx.ib.size = ib_size_saved;
      cmd->state.gfx.ib.index_size = ib_index_size_saved;
      gfx_state_set_dirty(cmd, IB);

      cmd->vk.dynamic_graphics_state.ia.primitive_restart_enable = restart_saved;
      BITSET_SET(cmd->vk.dynamic_graphics_state.dirty,
                 MESA_VK_DYNAMIC_IA_PRIMITIVE_RESTART_ENABLE);
   }

   /* 推常量数据回到调用方交来的值：执行之后的复位由运行时的 DDI 调用完成，
    * 这里只保证驱动内的记账与交出去的一致。 */
   if (incr >= 0)
      push[incr] = incr_saved;

   gfx_state_set_dirty(cmd, VS_PUSH_UNIFORMS);
   gfx_state_set_dirty(cmd, FS_PUSH_UNIFORMS);

   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_draw_mesh_indirect_state(
   struct panvk_device *device, void *cmdbuf, VkBuffer buffer, uint64_t offset,
   uint32_t stride, uint32_t action_offset, uint32_t max_count,
   VkBuffer count_buffer, uint64_t count_offset,
   const struct panvk_d3d12_istat_desc *desc)
{
   const VkCommandBuffer cmdbuf_handle = (VkCommandBuffer)cmdbuf;
   const bool has_count = count_buffer != VK_NULL_HANDLE;
   /* 一条动作参数的字节数：VkDrawMeshTasksIndirectCommandEXT 是三个组数
    * （D3D12 的 D3D12DDI_DISPATCH_MESH_ARGUMENTS 同为 12 字节）。 */
   const uint32_t command_bytes =
      (uint32_t)sizeof(VkDrawMeshTasksIndirectCommandEXT);

   if (device == NULL || cmdbuf == NULL || buffer == VK_NULL_HANDLE ||
       desc == NULL) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_PARAMS))
         mesa_loge("panvk_d3d12: indirect state mesh draw rejected: device=%s, "
                   "command buffer=%s, buffer=%s, desc=%s (the call needs all "
                   "four)",
                   panvk_d3d12_istat_ptr(device), panvk_d3d12_istat_ptr(cmdbuf),
                   panvk_d3d12_istat_buffer(buffer),
                   panvk_d3d12_istat_ptr(desc));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if ((offset & 3u) != 0 || (stride & 3u) != 0 ||
       (action_offset & 3u) != 0 || (has_count && (count_offset & 3u) != 0)) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_ALIGN))
         mesa_loge("panvk_d3d12: indirect state mesh draw rejected: offset=0x%"
                   PRIx64 ", stride=%u, action_offset=%u, count_offset=0x%" PRIx64
                   " (an offset or stride is not a multiple of 4)",
                   offset, stride, action_offset, count_offset);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if ((uint64_t)action_offset + command_bytes > stride) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_ACTION))
         mesa_loge("panvk_d3d12: indirect state mesh draw rejected: "
                   "action_offset=%u, command_bytes=%u, stride=%u (the action "
                   "parameter does not fit in one command stride)",
                   action_offset, command_bytes, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   struct panvk_cmd_buffer *cmd = NULL;

   if (!panvk_d3d12_istat_desc_valid("mesh draw", desc, stride, false, true,
                                     true))
      return VK_ERROR_INITIALIZATION_FAILED;

   /* 条数为 0：什么也不录。 */
   if (max_count == 0)
      return VK_SUCCESS;

   cmd = panvk_d3d12_istat_cmdbuf(cmdbuf_handle, "mesh draw");

   if (cmd == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;

   VK_FROM_HANDLE(panvk_buffer, buf, buffer);
   const uint64_t base = panvk_buffer_gpu_ptr(buf, offset);
   uint64_t count_addr = 0;

   if (has_count) {
      VK_FROM_HANDLE(panvk_buffer, count_buf, count_buffer);
      count_addr = panvk_buffer_gpu_ptr(count_buf, count_offset);
   }

   const int incr = panvk_d3d12_istat_incrementing_dst(desc);
   uint32_t *push = (uint32_t *)cmd->state.push_constants.data;
   const uint32_t incr_saved = incr >= 0 ? push[incr] : 0;

   for (uint32_t i = 0; i < max_count; i++) {
      const uint64_t cmd_addr = base + (uint64_t)i * stride;
      const uint64_t draw_offset =
         offset + (uint64_t)i * stride + action_offset;

      panvk_d3d12_istat_begin_command(cmd, desc, cmd_addr, i, has_count,
                                      count_addr);

      /* 递增常量取命令序号；推常量置脏位，使本条命令的块重新打包，补丁落在本条
       * 命令自己的块上（网格主段与光栅段的推常量各自由打包处补）。 */
      if (incr >= 0)
         push[incr] = i;

      gfx_state_set_dirty(cmd, VS_PUSH_UNIFORMS);
      gfx_state_set_dirty(cmd, FS_PUSH_UNIFORMS);

      /* 条数为 1，Vulkan 忽略步长。 */
      device->vk.dispatch_table.CmdDrawMeshTasksIndirectEXT(
         cmdbuf_handle, buffer, draw_offset, 1, 0);
   }

   panvk_d3d12_istat_end_commands(cmd);

   /* 推常量数据回到调用方交来的值：执行之后的复位由运行时的 DDI 调用完成，
    * 这里只保证驱动内的记账与交出去的一致。 */
   if (incr >= 0)
      push[incr] = incr_saved;

   gfx_state_set_dirty(cmd, VS_PUSH_UNIFORMS);
   gfx_state_set_dirty(cmd, FS_PUSH_UNIFORMS);

   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_dispatch_indirect_state(
   struct panvk_device *device, void *cmdbuf, VkBuffer args_buffer,
   uint64_t args_offset, uint32_t args_stride, VkBuffer buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count,
   const struct panvk_d3d12_istat_desc *desc)
{
   const VkCommandBuffer cmdbuf_handle = (VkCommandBuffer)cmdbuf;

   if (device == NULL || cmdbuf == NULL || args_buffer == VK_NULL_HANDLE ||
       buffer == VK_NULL_HANDLE || desc == NULL) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_PARAMS))
         mesa_loge("panvk_d3d12: indirect state dispatch rejected: device=%s, "
                   "command buffer=%s, args_buffer=%s, buffer=%s, desc=%s (the "
                   "call needs all five)",
                   panvk_d3d12_istat_ptr(device), panvk_d3d12_istat_ptr(cmdbuf),
                   panvk_d3d12_istat_buffer(args_buffer),
                   panvk_d3d12_istat_buffer(buffer),
                   panvk_d3d12_istat_ptr(desc));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if ((offset & 3u) != 0 || (stride & 3u) != 0 ||
       (args_offset & 3u) != 0 || (args_stride & 3u) != 0) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_ALIGN))
         mesa_loge("panvk_d3d12: indirect state dispatch rejected: "
                   "offset=0x%" PRIx64 ", stride=%u, args_offset=0x%" PRIx64
                   ", args_stride=%u (an offset or stride is not a multiple "
                   "of 4)",
                   offset, stride, args_offset, args_stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   struct panvk_cmd_buffer *cmd = NULL;

   if (!panvk_d3d12_istat_desc_valid("dispatch", desc, stride, false, false,
                                     false))
      return VK_ERROR_INITIALIZATION_FAILED;

   if (max_count == 0)
      return VK_SUCCESS;

   cmd = panvk_d3d12_istat_cmdbuf(cmdbuf_handle, "dispatch");

   if (cmd == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;

   VK_FROM_HANDLE(panvk_buffer, buf, buffer);
   const uint64_t base = panvk_buffer_gpu_ptr(buf, offset);

   const int incr = panvk_d3d12_istat_incrementing_dst(desc);
   uint32_t *push = (uint32_t *)cmd->state.push_constants.data;
   const uint32_t incr_saved = incr >= 0 ? push[incr] : 0;

   for (uint32_t i = 0; i < max_count; i++) {
      panvk_d3d12_istat_begin_command(cmd, desc,
                                      base + (uint64_t)i * stride, i, false, 0);

      if (incr >= 0)
         push[incr] = i;

      compute_state_set_dirty(cmd, PUSH_UNIFORMS);

      device->vk.dispatch_table.CmdDispatchIndirect(
         cmdbuf_handle, args_buffer, args_offset + (uint64_t)i * args_stride);
   }

   panvk_d3d12_istat_end_commands(cmd);

   if (incr >= 0)
      push[incr] = incr_saved;

   compute_state_set_dirty(cmd, PUSH_UNIFORMS);

   return VK_SUCCESS;
}

/* 改状态的光线追踪派发：照上面计算那一项逐条展开，每条命令先把本条命令的状态值补进
 * 光追绑定点在用的推常量块，再调 vkCmdTraceRaysIndirect2KHR。
 *
 * 补丁的落点：光追绑定点与计算绑定点共用同一份推常量（规范规定推常量是命令缓冲级的
 * 状态），派发时两组整份互换，因此置的是光追一组的推常量脏位，打包处按它重新打包本
 * 条命令的块、把补丁录进那一份。补丁只落在光追管线自己的着色器上：每条命令里
 * CmdTraceRaysIndirect2KHR 先用内部计算着色器把三个维度换算成组数，那只着色器也读
 * 推常量，补丁落到它的块上会改掉它的入参（启动地址、组数地址与表地址）。因此把光追
 * 管线的着色器变体记进间接执行状态，打包处按它筛。
 *
 * 条数之外（带计数缓冲时由前端改写临时缓冲，多出的条目整份是 0）的命令三个维度为 0，
 * 换算着色器写 0 个组，不派发；状态值仍然从参数缓冲按签名步长读。
 *
 * 扩展、特性与入口三项的检查与 panvk_d3d12_internal_cmd_trace_rays_indirect2 相同，
 * 原因各写一次（本文件另有计数，与该入口各算一份）。 */
VkResult
panvk_d3d12_internal_cmd_trace_rays_indirect_state(
   struct panvk_device *device, VkCommandBuffer cmdbuf, VkBuffer args_buffer,
   uint64_t args_offset, uint32_t args_stride, VkBuffer buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count,
   const struct panvk_d3d12_istat_desc *desc)
{
   static const char entry[] = "ray dispatch";

   if (device == NULL || cmdbuf == NULL || args_buffer == VK_NULL_HANDLE ||
       buffer == VK_NULL_HANDLE || desc == NULL) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_PARAMS))
         mesa_loge("panvk_d3d12: indirect state %s rejected: device=%s, "
                   "command buffer=%s, args_buffer=%s, buffer=%s, desc=%s (the "
                   "call needs all five)",
                   entry, panvk_d3d12_istat_ptr(device),
                   panvk_d3d12_istat_ptr(cmdbuf),
                   panvk_d3d12_istat_buffer(args_buffer),
                   panvk_d3d12_istat_buffer(buffer),
                   panvk_d3d12_istat_ptr(desc));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if ((offset & 3u) != 0 || (stride & 3u) != 0 ||
       (args_offset & 3u) != 0 || (args_stride & 3u) != 0) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_ALIGN))
         mesa_loge("panvk_d3d12: indirect state %s rejected: offset=0x%" PRIx64
                   ", stride=%u, args_offset=0x%" PRIx64 ", args_stride=%u (an "
                   "offset or stride is not a multiple of 4)",
                   entry, offset, stride, args_offset, args_stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   struct panvk_cmd_buffer *cmd = NULL;

   if (!panvk_d3d12_istat_desc_valid(entry, desc, stride, false, false, false))
      return VK_ERROR_INITIALIZATION_FAILED;

   /* 条数为 0：什么也不录。 */
   if (max_count == 0)
      return VK_SUCCESS;

   /* 间接派发一项要 VK_KHR_ray_tracing_maintenance1 的
    * rayTracingPipelineTraceRaysIndirect2 特性：内部逻辑设备只在物理设备报告它时
    * 启用；没有启用时写一行原因、不录。 */
   if (!device->vk.enabled_extensions.KHR_ray_tracing_pipeline ||
       !device->vk.enabled_extensions.KHR_ray_tracing_maintenance1) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_RAYS_EXT))
         mesa_loge("panvk_d3d12: indirect state %s rejected: device %p has "
                   "VK_KHR_ray_tracing_pipeline %s and "
                   "VK_KHR_ray_tracing_maintenance1 %s (the physical device does "
                   "not report them, or the test switch RK_VK_RT is off), %u "
                   "command(s)",
                   entry, (void *)device,
                   device->vk.enabled_extensions.KHR_ray_tracing_pipeline
                      ? "enabled"
                      : "not enabled",
                   device->vk.enabled_extensions.KHR_ray_tracing_maintenance1
                      ? "enabled"
                      : "not enabled",
                   max_count);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (!device->vk.enabled_features.rayTracingPipelineTraceRaysIndirect2) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_RAYS_FEATURE))
         mesa_loge("panvk_d3d12: indirect state %s rejected: "
                   "rayTracingPipelineTraceRaysIndirect2 is not enabled on "
                   "device %p (the physical device does not report it), %u "
                   "command(s)",
                   entry, (void *)device, max_count);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (device->vk.dispatch_table.CmdTraceRaysIndirect2KHR == NULL) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_RAYS_DISPATCH))
         mesa_loge("panvk_d3d12: indirect state %s rejected: "
                   "CmdTraceRaysIndirect2KHR on device %p is NULL, %u command(s)",
                   entry, (void *)device, max_count);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   cmd = panvk_d3d12_istat_cmdbuf(cmdbuf, entry);

   if (cmd == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;

   VK_FROM_HANDLE(panvk_buffer, args_buf, args_buffer);
   VK_FROM_HANDLE(panvk_buffer, buf, buffer);
   /* 动作参数的起点是参数缓冲（或改写过的临时缓冲）的设备地址加偏移，状态值的起点
    * 是参数缓冲的设备地址加偏移。两处都取不到地址时写一行原因、不录。 */
   const uint64_t args_address = panvk_buffer_gpu_ptr(args_buf, args_offset);
   const uint64_t base = panvk_buffer_gpu_ptr(buf, offset);

   if (args_address == 0 || base == 0) {
      if (panvk_d3d12_istat_log_once(PANVK_D3D12_ISTAT_LOG_RAYS_ADDRESS))
         mesa_loge("panvk_d3d12: indirect state %s rejected: the device address "
                   "of args_buffer %p at offset 0x%" PRIx64 " is 0x%" PRIx64 ", "
                   "of buffer %p at offset 0x%" PRIx64 " is 0x%" PRIx64,
                   entry, (void *)(uintptr_t)args_buffer, args_offset,
                   args_address, (void *)(uintptr_t)buffer, offset, base);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const int incr = panvk_d3d12_istat_incrementing_dst(desc);
   uint32_t *push = (uint32_t *)cmd->state.push_constants.data;
   const uint32_t incr_saved = incr >= 0 ? push[incr] : 0;
   /* 光追管线的着色器变体：补丁只落在它那一块上（见文件头）。没有绑光追管线时为空，
    * 打包处按空指针筛，补丁一条指令也不录。 */
   const struct panvk_shader_variant *const rt_variant =
      panvk_shader_only_variant(cmd->state.rt.shader);

   for (uint32_t i = 0; i < max_count; i++) {
      panvk_d3d12_istat_begin_command(cmd, desc,
                                      base + (uint64_t)i * stride, i, false, 0);

      /* 递增常量取本条命令的序号（帮助函数写，单测在 panvk_istat_test）；推常量置
       * 脏位，使本条命令的块重新打包，补丁落在本条命令自己的块上。 */
      panvk_istat_push_set_incrementing(&cmd->state.istat, push);

      cmd->state.istat.rt_variant = rt_variant;
      panvk_cmd_compute_state_set_dirty(&cmd->state.rt,
                                        PANVK_CMD_COMPUTE_DIRTY_PUSH_UNIFORMS);

      device->vk.dispatch_table.CmdTraceRaysIndirect2KHR(
         cmdbuf, args_address + (uint64_t)i * args_stride);
   }

   panvk_d3d12_istat_end_commands(cmd);

   if (incr >= 0)
      push[incr] = incr_saved;

   panvk_cmd_compute_state_set_dirty(&cmd->state.rt,
                                     PANVK_CMD_COMPUTE_DIRTY_PUSH_UNIFORMS);

   return VK_SUCCESS;
}

#endif /* PAN_WDDM */
