/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-CMD-HOOK
 *
 * "命令"一节里要读命令缓冲布局的入口：绑定计算着色器、记下 D3D12 图形管线
 * 状态的强制采样数，与 Blt 呈现的三流模式。它们与本节其余入口分开编：往命令
 * 缓冲的计算状态记着色器要读 struct panvk_shader 的布局（取 vk 成员交给设备的
 * shader_ops），强制采样数与三流模式要写 struct panvk_cmd_buffer 的字段，而这
 * 两个头不定义 PAN_ARCH 就报错，因此本文件与 panvk_d3d12_shader.c 同一份静态库
 * （-DPAN_ARCH=10 的 d3d12_panvk_dev_shader）编译；取 10 不影响读到的字段，理由
 * 见 d3d12/meson.build 里那一份库的注释。读写命令缓冲的入口另核运行中的架构，
 * 不是 v10 时写一行原因并拒绝。
 *
 * 绑定经设备的 shader_ops（panvk_cmd_bind_shaders）把着色器记进命令缓冲的
 * 计算状态，随后的派发入口用它执行；这条路是 PanVK 自己的着色器对象路径，与
 * Vulkan 驱动那一档绑定 vkCmdBindShadersEXT 的公共实现走同一段（vk_shader.c
 * 的 vk_common_CmdBindShadersEXT 最后也调 ops->cmd_bind_shaders）。本驱动不报
 * VK_EXT_shader_object，分发表里没有 CmdBindShadersEXT，因此直接调 ops。
 *
 * 声明、调用规则与所有权在 panvk_d3d12.h（模块文档
 * rk3588gpu-win/docs/d3d12/backend/internal-api/ 与 rk3588gpu-win/docs/d3d12/commands/cmdbuf-hook/）。
 * 本文件只被 D3D12 驱动编译（src/panfrost/d3d12/meson.build 的一份静态库），
 * Vulkan 驱动那一档的编译单元与产物不因本文件改变。
 */

#include <inttypes.h>

#include "util/log.h"
#include "util/u_atomic.h"

#include "vk_alloc.h"
#include "vk_command_buffer.h"
#include "vk_log.h"

#include "panvk_d3d12.h"

#include "panvk_device.h"
#include "panvk_macros.h"
#include "panvk_physical_device.h"
#include "panvk_shader.h"

/* 这个头在本编译单元里会报未使用的静态函数，以及不带说明的 static_assert。
 * 诊断在头文件里。包含期间忽略这两类诊断，不改那个头。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wc23-extensions"
#include "csf/panvk_cmd_buffer.h"
#pragma clang diagnostic pop

#ifdef PAN_WDDM

/* 拒绝的原因只写第一次，之后只计数（与本节其余入口同一规则）。 */
enum panvk_d3d12_cmd_shader_log_reason {
   PANVK_D3D12_CMD_SHADER_LOG_BIND_PARAMS = 0,
   PANVK_D3D12_CMD_SHADER_LOG_FORCED_SAMPLES_PARAMS,
   PANVK_D3D12_CMD_SHADER_LOG_ARCH,
   PANVK_D3D12_CMD_SHADER_LOG_FORCED_SAMPLES_VALUE,
   PANVK_D3D12_CMD_SHADER_LOG_FORCED_SAMPLES_IN_PASS,
   PANVK_D3D12_CMD_SHADER_LOG_PRESENT_ORDER_PARAMS,
   PANVK_D3D12_CMD_SHADER_LOG_COUNT,
};

static uint32_t
   panvk_d3d12_cmd_shader_log_counts[PANVK_D3D12_CMD_SHADER_LOG_COUNT];

static uint32_t
panvk_d3d12_cmd_shader_log_once(enum panvk_d3d12_cmd_shader_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_cmd_shader_log_counts[reason]) == 1;
}

/* 取命令缓冲并按运行中的架构核对。本文件按 v10 编译：struct panvk_cmd_buffer 的
 * 状态布局随架构变化，v10 以外读到的偏移不对。命令缓冲为空时什么也不写（调用方
 * 在参数那一行已经写出），架构不对时写一行原因（what 是入口的说法）。 */
static struct panvk_cmd_buffer *
v10_cmdbuf(VkCommandBuffer cmdbuf, const char *what)
{
   struct panvk_cmd_buffer *cmd;
   struct panvk_physical_device *pdev;
   unsigned arch = 0;

   if (cmdbuf == VK_NULL_HANDLE)
      return NULL;

   VK_FROM_HANDLE(panvk_cmd_buffer, cmd_handle, cmdbuf);
   cmd = cmd_handle;
   pdev = to_panvk_physical_device(cmd->vk.base.device->physical);
   if (pdev->kmod.dev != NULL)
      arch = pan_arch(pdev->kmod.dev->props.gpu_id);

   if (arch != 10) {
      if (panvk_d3d12_cmd_shader_log_once(
             PANVK_D3D12_CMD_SHADER_LOG_ARCH)) {
         mesa_loge("panvk_d3d12: %s rejected: gpu_id 0x%x is arch %u; this "
                   "file reads the v10 command buffer (logged once per process "
                   "for all entries of this file)",
                   what,
                   pdev->kmod.dev == NULL ? 0 : pdev->kmod.dev->props.gpu_id,
                   arch);
      }
      return NULL;
   }

   return cmd;
}

VkResult
panvk_d3d12_internal_cmd_bind_compute_shader(struct panvk_device *device,
                                             void *cmdbuf,
                                             struct panvk_shader *shader)
{
   VK_FROM_HANDLE(vk_command_buffer, vk_cmd, (VkCommandBuffer)cmdbuf);
   const mesa_shader_stage stage = MESA_SHADER_COMPUTE;
   struct vk_shader *vk_shader;

   if (device == NULL || vk_cmd == NULL || shader == NULL) {
      if (panvk_d3d12_cmd_shader_log_once(PANVK_D3D12_CMD_SHADER_LOG_BIND_PARAMS))
         mesa_loge("panvk_d3d12: bind compute shader rejected: logical device "
                   "is %s, command buffer is %s, shader is %s",
                   device == NULL ? "NULL" : "valid",
                   vk_cmd == NULL ? "NULL" : "valid",
                   shader == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 着色器对象由编译入口交出，vk 成员是它的首字段；shader_ops 的绑定入口按
    * vk 指针反取 panvk_shader。绑定只改命令缓冲的计算状态，不增减引用。 */
   vk_shader = &shader->vk;
   device->vk.shader_ops->cmd_bind_shaders(vk_cmd, 1, &stage, &vk_shader);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_set_forced_sample_count(struct panvk_device *device,
                                                 void *cmdbuf, uint32_t count)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_cmd_shader_log_once(
             PANVK_D3D12_CMD_SHADER_LOG_FORCED_SAMPLES_PARAMS)) {
         mesa_loge("panvk_d3d12: set forced sample count rejected: logical "
                   "device is %s, command buffer is %s, requested value %u",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid", count);
      }
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   struct panvk_cmd_buffer *cmd =
      v10_cmdbuf((VkCommandBuffer)cmdbuf, "set forced sample count");

   if (cmd == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;

   /* 功能规范 3.5.6.1 节的合法值是 0、1、4、8、16，其余按不强制记（与 gallium
    * 的 panfrost_rasterizer_set_force_samples 相同）。 */
   const uint32_t recorded = panvk_d3d12_forced_samples_record(count);

   if (recorded != count) {
      if (panvk_d3d12_cmd_shader_log_once(
             PANVK_D3D12_CMD_SHADER_LOG_FORCED_SAMPLES_VALUE)) {
         mesa_logw("panvk_d3d12: set forced sample count: command buffer %p "
                   "requested value %u is not 0, 1, 4, 8 or 16; recorded as 0 "
                   "(logged once per process)",
                   cmdbuf, count);
      }
   }

   /* 一个渲染通道只有一个强制采样数：帧缓冲描述符、采样位置表与绘制描述符在通道
    * 里按通道开始时的取值写一次。通道开始之后收到别的值时保留已有的取值，改取值
    * 要由前端结束这个通道并以新的取值重开一个。 */
   if (cmd->state.gfx.render.in_render_pass &&
       cmd->state.forced_sample_count != recorded) {
      if (panvk_d3d12_cmd_shader_log_once(
             PANVK_D3D12_CMD_SHADER_LOG_FORCED_SAMPLES_IN_PASS)) {
         mesa_logw("panvk_d3d12: set forced sample count: command buffer %p is "
                   "inside a render pass whose ForcedSampleCount is %u; the new "
                   "value %u is not applied, start a new render pass to change "
                   "it (logged once per process)",
                   cmdbuf, cmd->state.forced_sample_count, recorded);
      }
      return VK_SUCCESS;
   }

   cmd->state.forced_sample_count = recorded;
   /* 绘制描述符的两项按它取，换取值要让下一个绘制重发 DCD。帧缓冲描述符在通道
    * 的第一个绘制之前按它填，早于任何 DCD。 */
   gfx_state_set_dirty(cmd, RENDER_STATE);

   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_present_order(struct panvk_device *device,
                                       void *cmdbuf)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_cmd_shader_log_once(
             PANVK_D3D12_CMD_SHADER_LOG_PRESENT_ORDER_PARAMS)) {
         mesa_loge("panvk_d3d12: present order rejected: logical device is %s, "
                   "command buffer is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid");
      }
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   struct panvk_cmd_buffer *cmd =
      v10_cmdbuf((VkCommandBuffer)cmdbuf, "present order");

   if (cmd == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;
   if (cmd->state.force_all_streams)
      return VK_SUCCESS;

   cmd->state.force_all_streams = true;

   /* 置上之前录的屏障可能把对空 VT/片元的等待与缓存刷新推迟进了 pending（三流
    * 模式之外的单流优化）。当场写进各自的流：此后这两条子队列不再推迟，结尾也
    * 不丢 pending，这一刻之前的也要落地。计算子队列从不推迟，不用冲刷。 */
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_VERTEX_TILER);
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_FRAGMENT);
   return VK_SUCCESS;
}

#endif /* PAN_WDDM */
