/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-PRES-FLIP
 *
 * D3D12 的 Blt 类呈现要用的拷贝程序（panvk_d3d12.h 的"呈现"一节）：内核只在登记
 * 过拷贝模板的普通上下文上执行 Blt 类呈现（Escape 0xC41），模板流 CALL 的计算
 * 着色器与描述符要在本进程的 GPU 地址空间里。本文件做两件事：
 *   - 建：先由两个前端共用的 pan_present_kit_compile
 *     （src/panfrost/present_kit/pan_present_kit.c）核架构与 CSIF 并编译三个变体，
 *     成功后才在内部逻辑设备上申请一块可执行、CPU 可写的内部 BO（16 KiB），由
 *     pan_present_kit_layout 写进代码、描述符与三段模板流，再写回 CPU 缓存。BO 由
 *     kmod 驻留（D3D12 的回调传输不启用驻留老化），随设备拆除释放；拆除时设备上
 *     已没有队列，内核不会再 CALL 进这段地址。
 *   - 登记：按 pan_present_kit_fill_reg 填好的载荷，经 kmod 的组 Escape 登记给
 *     一条队列的内核上下文（组）。每次调用都发一次 Escape：是否已登记由 D3D12
 *     前端按队列记（队列拆掉之后新队列可能复用同一组号，按组号去重会把新上下文
 *     当成已登记）。内核对同一上下文的再次登记覆盖旧副本。
 *
 * D3D 用户态驱动（D3D9 与 D3D10/11）用同一份共用代码，分配与登记经它自己的
 * D3DDDI 回调（src/gallium/frontends/d3d10umd/common/PresentKit.cpp）。
 *
 * 本文件只被 D3D12 驱动编译（src/panfrost/d3d12/meson.build 的一份静态库），
 * Vulkan 驱动那一档的编译单元与产物不因本文件改变。
 */

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "util/log.h"

#include "panvk_d3d12.h"

#include "panvk_device.h"
#include "panvk_priv_bo.h"

#include "present_kit/pan_present_kit.h"
#include "lib/kmod/pan_wddm_kmod.h"
#include "lib/kmod/panthor_kmod.h"
#include "drm-uapi/panthor_drm.h"

#ifdef PAN_WDDM

/* 建好之后只读：登记只读 core 填载荷，几条队列可以同时登记。 */
struct panvk_d3d12_present_kit {
   struct panvk_device *device;
   struct panvk_priv_bo *bo;
   struct pan_present_kit core;
};

/* 共用部分的日志行写进驱动日志。 */
static void
present_kit_log(void *ctx, const char *line)
{
   (void)ctx;
   mesa_logi("panvk_d3d12: %s", line);
}

VkResult
panvk_d3d12_internal_present_kit_create(
   struct panvk_device *device, struct panvk_d3d12_present_kit **out_kit)
{
   const struct drm_panthor_csif_info *csif;
   struct pan_present_kit_program *program;
   struct panvk_d3d12_present_kit *kit;
   struct panvk_priv_bo *bo = NULL;
   uint32_t gpu_id;
   VkResult result;
   bool laid_out;

   if (out_kit != NULL)
      *out_kit = NULL;
   if (device == NULL || out_kit == NULL || device->kmod.dev == NULL) {
      mesa_loge("panvk_d3d12: present kit not built: logical device is %s, "
                "kmod device is %s, out_kit is %s",
                device == NULL ? "NULL" : "valid",
                (device != NULL && device->kmod.dev != NULL) ? "valid" : "NULL",
                out_kit == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   gpu_id = device->kmod.dev->props.gpu_id;
   csif = panthor_kmod_get_csif_props(device->kmod.dev);
   if (csif == NULL) {
      mesa_loge("panvk_d3d12: present kit not built: kmod device %p gave no "
                "CSIF props (cs_reg_count unknown)", (void *)device->kmod.dev);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 先核架构与 CSIF、编译三个变体，再申请 BO：不合格时不白建分配。编译失败的
    * 输入（GPU、CSIF、编译器）每次相同，回 VK_ERROR_INITIALIZATION_FAILED，调用方
    * 据此不再重建。 */
   program = pan_present_kit_compile(gpu_id, csif->cs_reg_count,
                                     csif->unpreserved_cs_reg_count,
                                     present_kit_log, NULL);
   if (program == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;   /* 原因由共用部分写出 */

   kit = calloc(1, sizeof(*kit));
   if (kit == NULL) {
      mesa_loge("panvk_d3d12: present kit not built: calloc(%u B) failed",
                (unsigned)sizeof(*kit));
      pan_present_kit_program_free(program);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   /* 代码段要从这里取指：可执行；CPU 写入走写合并映射（用户态没有缓存维护指令时
    * adjust_internal 会剥掉回写映射，写完仍由提交路径把这一段交给内核）。 */
   result = panvk_priv_bo_create_labeled(
      device, PAN_PRESENT_KIT_ALLOC_BYTES,
      panvk_device_adjust_internal_bo_flags(device, PAN_KMOD_BO_FLAG_EXECUTABLE |
                                                     PAN_KMOD_BO_FLAG_WB_MMAP),
      VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, "D3D12 present copy program", &bo);
   if (result != VK_SUCCESS || bo == NULL || bo->addr.dev == 0 ||
       bo->addr.host == NULL) {
      if (result == VK_SUCCESS)
         result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      mesa_loge("panvk_d3d12: present kit not built: the %u-byte BO for the "
                "copy program was not allocated (VkResult %d, GPU address "
                "0x%" PRIx64 ", CPU address %p)",
                PAN_PRESENT_KIT_ALLOC_BYTES, (int)result,
                bo != NULL ? bo->addr.dev : 0,
                bo != NULL ? bo->addr.host : NULL);
      panvk_priv_bo_unref(bo);
      pan_present_kit_program_free(program);
      free(kit);
      return result;
   }

   laid_out = pan_present_kit_layout(program, bo->addr.dev, bo->addr.host,
                                     PAN_PRESENT_KIT_ALLOC_BYTES, &kit->core,
                                     present_kit_log, NULL);
   pan_present_kit_program_free(program);
   if (!laid_out) {
      /* 原因由共用部分写出。 */
      panvk_priv_bo_unref(bo);
      free(kit);
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   panvk_priv_bo_flush(bo, 0, PAN_PRESENT_KIT_ALLOC_BYTES);

   kit->device = device;
   kit->bo = bo;
   *out_kit = kit;
   return VK_SUCCESS;
}

void
panvk_d3d12_internal_present_kit_destroy(struct panvk_d3d12_present_kit *kit)
{
   if (kit == NULL)
      return;
   panvk_priv_bo_unref(kit->bo);
   free(kit);
}

VkResult
panvk_d3d12_internal_present_kit_register(struct panvk_d3d12_present_kit *kit,
                                          uint32_t group, uint32_t *out_nt)
{
   RKG_PRESENT_BLT_REG reg;
   const char *why;
   int rc;

   if (out_nt != NULL)
      *out_nt = 0;
   if (kit == NULL || group == 0 || out_nt == NULL) {
      mesa_loge("panvk_d3d12: present kit register rejected: kit is %s, group "
                "%u (group ids start at 1), out_nt is %s",
                kit == NULL ? "NULL" : "valid", group,
                out_nt == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   why = pan_present_kit_fill_reg(&kit->core, &reg);
   if (why != NULL) {
      mesa_loge("panvk_d3d12: present kit register refused: %s: template "
                "%" PRIx64 "/%u swap %" PRIx64 "/%u conv %" PRIx64 "/%u "
                "(limit %u), group %u",
                why, (uint64_t)reg.TemplateVa, reg.TemplateSize,
                (uint64_t)reg.SwapVa, reg.SwapSize, kit->core.tpl[2].va,
                reg.Reserved, RKG_PRESENT_BLT_TEMPLATE_MAX, group);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   rc = pan_wddm_kmod_group_present_blt_register(kit->device->kmod.dev, group,
                                                 &reg, (uint32_t)sizeof(reg),
                                                 out_nt);
   if (rc != 0) {
      /* 原因行由前端写（按队列只写第一次）。 */
      return rc == -ENOMEM   ? VK_ERROR_OUT_OF_HOST_MEMORY
             : rc == -ENODEV ? VK_ERROR_DEVICE_LOST
                             : VK_ERROR_INITIALIZATION_FAILED;
   }

   mesa_logi("panvk_d3d12: present kit: registered with group %u version=%u "
             "template=%" PRIx64 "/%u swap=%" PRIx64 "/%u conv=%" PRIx64 "/%u "
             "group size=%u src_fmt=%u",
             group, (unsigned)reg.Version, (uint64_t)reg.TemplateVa,
             reg.TemplateSize, (uint64_t)reg.SwapVa, reg.SwapSize,
             kit->core.tpl[2].va, reg.Reserved, reg.GroupSize,
             (unsigned)reg.SrcFormat);
   return VK_SUCCESS;
}

#endif /* PAN_WDDM */
