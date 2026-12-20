/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-PVK-API
 *
 * D3D12 的谓词（SetPredication）在内部逻辑设备上的设置与清除。谓词用 PanVK 的
 * 条件渲染状态表示：设上之后每次发作业之前按条件渲染的包装读一次值、按条件跳过，
 * 值由不调 Vulkan 的两个条件渲染入口写入。谓词区间可以跨渲染通道的开与关，
 * 所以不走 Vulkan 的 CmdBeginConditionalRenderingEXT 与
 * CmdEndConditionalRenderingEXT（它们要求区间完整地在子通道里或通道外）。
 *
 * 本文件只被 D3D12 驱动编译，编进带 -DPAN_ARCH=10 的那份静态库
 * （src/panfrost/d3d12/meson.build 的 d3d12_panvk_dev_shader）：它读命令缓冲的
 * 状态，布局随架构变化。假 kmod 设备与开发板都是 v10，因此只编一次；读命令缓冲
 * 的入口另核运行中的架构，不是 v10 时写一行原因并拒绝。
 *
 * 函数声明与每个入口的返回值含义在 panvk_d3d12.h（模块文档
 * rk3588gpu-win/docs/d3d12/backend/internal-api/）。
 */

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>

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

/* 同一种拒绝只写第一次，之后只计数。 */
enum panvk_d3d12_predicate_log {
   PANVK_D3D12_PREDICATE_LOG_SET_PARAMS,
   PANVK_D3D12_PREDICATE_LOG_SET_ARCH,
   PANVK_D3D12_PREDICATE_LOG_SET_FEATURE,
   PANVK_D3D12_PREDICATE_LOG_SET_ALIGN,
   PANVK_D3D12_PREDICATE_LOG_SET_ADDRESS,
   PANVK_D3D12_PREDICATE_LOG_READBACK_PARAMS,
   PANVK_D3D12_PREDICATE_LOG_READBACK_ARCH,
   PANVK_D3D12_PREDICATE_LOG_COUNT,
};

static uint32_t panvk_d3d12_predicate_logs[PANVK_D3D12_PREDICATE_LOG_COUNT];

static bool
panvk_d3d12_predicate_log_once(enum panvk_d3d12_predicate_log reason)
{
   return p_atomic_inc_return(&panvk_d3d12_predicate_logs[reason]) == 1;
}

static const char *
panvk_d3d12_predicate_ptr(const void *ptr)
{
   return ptr == NULL ? "NULL" : "valid";
}

/* 取命令缓冲并按运行中的架构核对。本文件按 v10 编译：struct panvk_cmd_buffer 的
 * 状态布局随架构变化，v10 以外读到的偏移不对。命令缓冲为空时什么也不写（调用方
 * 在参数那一行已经写出），架构不对时写一行原因。 */
static struct panvk_cmd_buffer *
predicate_cmdbuf(VkCommandBuffer cmdbuf, enum panvk_d3d12_predicate_log arch_reason)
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
      if (panvk_d3d12_predicate_log_once(arch_reason))
         mesa_loge("panvk_d3d12: command buffer predicate state rejected: gpu_id "
                   "0x%x is arch %u; this file reads the v10 command buffer",
                   pdev->kmod.dev == NULL ? 0 : pdev->kmod.dev->props.gpu_id,
                   arch);
      return NULL;
   }

   return cmd;
}

VkResult
panvk_d3d12_internal_cmd_set_predicate(struct panvk_device *device, void *cmdbuf,
                                       VkBuffer buffer, uint64_t offset,
                                       bool cover_meta)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_predicate_log_once(PANVK_D3D12_PREDICATE_LOG_SET_PARAMS))
         mesa_loge("panvk_d3d12: set predicate rejected: logical device is %s, "
                   "command buffer is %s, buffer is %s, offset 0x%016" PRIx64
                   ", cover_meta %d; the call needs a non-null logical device "
                   "and a recording command buffer",
                   panvk_d3d12_predicate_ptr(device),
                   panvk_d3d12_predicate_ptr(cmdbuf),
                   /* VkBuffer 是非分派句柄，32 位下是 uint64_t 而不是指针，
                    * 因此直接与 VK_NULL_HANDLE 比较，不经取指针的辅助函数 */
                   buffer == VK_NULL_HANDLE ? "NULL" : "valid", offset,
                   (unsigned)cover_meta);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   struct panvk_cmd_buffer *cmd =
      predicate_cmdbuf((VkCommandBuffer)cmdbuf,
                       PANVK_D3D12_PREDICATE_LOG_SET_ARCH);

   if (cmd == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;

   /* 缓冲为空：清掉谓词，之后的作业仍然执行。地址与执行条件保留最后一次的取值，
   * 不再被读取。 */
   if (buffer == VK_NULL_HANDLE) {
      cmd->state.cond_render.enabled = false;
      cmd->state.cond_render.inherited = false;
      cmd->state.cond_render_cover_meta = false;
      return VK_SUCCESS;
   }

   if (!device->vk.enabled_features.conditionalRendering) {
      if (panvk_d3d12_predicate_log_once(PANVK_D3D12_PREDICATE_LOG_SET_FEATURE))
         mesa_loge("panvk_d3d12: set predicate rejected: the internal logical "
                   "device did not enable conditionalRendering (the physical "
                   "device %s report VK_EXT_conditional_rendering, the device "
                   "extension is %s, the feature is %s); buffer is valid, "
                   "offset 0x%016" PRIx64 ", cover_meta %d",
                   device->vk.physical->supported_extensions
                           .EXT_conditional_rendering
                      ? "does"
                      : "does not",
                   device->vk.enabled_extensions.EXT_conditional_rendering
                      ? "enabled"
                      : "not enabled",
                   device->vk.enabled_features.conditionalRendering
                      ? "enabled"
                      : "not enabled",
                   offset, (unsigned)cover_meta);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* GPU 读的是 32 位值：偏移按 4 字节对齐。 */
   if ((offset & 3) != 0) {
      if (panvk_d3d12_predicate_log_once(PANVK_D3D12_PREDICATE_LOG_SET_ALIGN))
         mesa_loge("panvk_d3d12: set predicate rejected: offset 0x%016" PRIx64
                   " is not 4-byte aligned (the GPU loads a 32-bit predicate); "
                   "buffer is valid, cover_meta %d",
                   offset, (unsigned)cover_meta);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   VK_FROM_HANDLE(panvk_buffer, buf, buffer);
   const uint64_t addr = panvk_buffer_gpu_ptr(buf, offset);

   if (addr == 0) {
      if (panvk_d3d12_predicate_log_once(PANVK_D3D12_PREDICATE_LOG_SET_ADDRESS))
         mesa_loge("panvk_d3d12: set predicate rejected: the predicate buffer "
                   "has no GPU address (offset 0x%016" PRIx64
                   " of buffer %p, cover_meta %d); the GPU would load from "
                   "address 0",
                   offset, (void *)buf, (unsigned)cover_meta);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 解析后的 32 位值非零即执行、为零即跳过，因此执行条件是 NEQUAL。谓词由调用方
    * 在设置之前解析进这块缓冲，本入口不读它的内容。 */
   cmd->state.cond_render.enabled = true;
   cmd->state.cond_render.inherited = false;
   cmd->state.cond_render.addr = addr;
   cmd->state.cond_render.exec_cond = MALI_CS_CONDITION_NEQUAL;
   cmd->state.cond_render_cover_meta = cover_meta;
   return VK_SUCCESS;
}

bool
panvk_d3d12_internal_cmd_predicate_for_test(VkCommandBuffer cmdbuf,
                                            bool *out_enabled,
                                            uint64_t *out_addr,
                                            bool *out_cover_meta)
{
   if (cmdbuf == VK_NULL_HANDLE || out_enabled == NULL || out_addr == NULL ||
       out_cover_meta == NULL) {
      if (panvk_d3d12_predicate_log_once(
             PANVK_D3D12_PREDICATE_LOG_READBACK_PARAMS))
         mesa_loge("panvk_d3d12: predicate readback rejected: command buffer is "
                   "%s, out_enabled is %s, out_addr is %s, out_cover_meta is %s",
                   cmdbuf == VK_NULL_HANDLE ? "NULL" : "valid",
                   panvk_d3d12_predicate_ptr(out_enabled),
                   panvk_d3d12_predicate_ptr(out_addr),
                   panvk_d3d12_predicate_ptr(out_cover_meta));
      return false;
   }

   struct panvk_cmd_buffer *cmd =
      predicate_cmdbuf(cmdbuf, PANVK_D3D12_PREDICATE_LOG_READBACK_ARCH);

   if (cmd == NULL)
      return false;

   /* 次级命令缓冲继承的谓词同样算开着（D3D12 前端只在主命令缓冲上设，这里如实
    * 交出状态）。 */
   *out_enabled = cmd->state.cond_render.enabled ||
                  cmd->state.cond_render.inherited;
   *out_addr = cmd->state.cond_render.addr;
   *out_cover_meta = cmd->state.cond_render_cover_meta;
   return true;
}

#endif /* PAN_WDDM */
