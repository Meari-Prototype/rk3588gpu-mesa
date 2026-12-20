/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-RAST-SLOC

#include "panvk_sample_locations.h"

#include <string.h>

/* panvk_GetPhysicalDeviceMultisamplePropertiesEXT 的原型在生成的入口头里 */
#include "panvk_entrypoints.h"

#include "util/log.h"
#include "util/os_misc.h"
#include "util/u_call_once.h"
#include "vk_physical_device.h"
#include "vk_util.h"

/* rk3588gpu-win：采样位置扩展的总开关。两个环境变量在第一次查扩展时各读
 * 一次，进程内复用；日志只写一行。硬件是否按采样位置表光栅化未确认，扩展缺省
 * 不报，设 RK_VK_SAMPLE_LOCATIONS=1 才报；RK_VK_GS=0 时随本实现的其它能力一起
 * 关掉（只对 v10 生效）。开发板判。 */
static bool sample_locations_env_on;

static bool geometry_shaders_env_on;

static util_once_flag sample_locations_once = UTIL_ONCE_FLAG_INIT;

static void
panvk_sample_locations_env_init(void)
{
   const char *sloc_env = os_get_option("RK_VK_SAMPLE_LOCATIONS");
   const char *gs_env = os_get_option("RK_VK_GS");

   sample_locations_env_on = sloc_env != NULL && strcmp(sloc_env, "1") == 0;
   /* 与 panvk_vX_physical_device.c 的 panvk_gs_enabled_init 同一个规则：只有
    * RK_VK_GS=0 关闭，其余（含不设）打开。两个文件各读一次，避免依赖设备侧的
    * 静态状态；改一处要同时改另一处，见 panvk_sample_locations.h 的说明。 */
   geometry_shaders_env_on = gs_env == NULL || strcmp(gs_env, "0") != 0;

   mesa_logi("panvk: sample locations %s (RK_VK_SAMPLE_LOCATIONS=%s, "
             "RK_VK_GS=%s); VK_EXT_sample_locations is advertised on v10 only "
             "and follows both switches, the hardware rasterizer honoring the "
             "table is unconfirmed",
             sample_locations_env_on && geometry_shaders_env_on ? "requested"
                                                                : "off",
             sloc_env != NULL ? sloc_env : "unset",
             gs_env != NULL ? gs_env : "unset");
}

bool
panvk_has_sample_locations(unsigned arch)
{
   util_call_once(&sample_locations_once, panvk_sample_locations_env_init);

   return panvk_sample_locations_enabled(arch, geometry_shaders_env_on,
                                         sample_locations_env_on);
}

/* rk3588gpu-win：VK_EXT_sample_locations 的网格上限查询。表的 32 个槽位
 * 只够每像素一张表，网格报 1×1；采样数不在报出的 sampleLocationSampleCounts
 * 里时按规范回 0×0。照 hk 的写法。
 *
 * 这里按基类 vk_physical_device 取属性：PanVK 的物理设备把 vk_physical_device
 * 放在第一个成员 vk 里，查询只用基类的属性表，不必知道派生类型。 */
VKAPI_ATTR void VKAPI_CALL
panvk_GetPhysicalDeviceMultisamplePropertiesEXT(
   VkPhysicalDevice physicalDevice, VkSampleCountFlagBits samples,
   VkMultisamplePropertiesEXT *pMultisampleProperties)
{
   VK_FROM_HANDLE(vk_physical_device, pdev, physicalDevice);

   if (samples & pdev->properties.sampleLocationSampleCounts)
      pMultisampleProperties->maxSampleLocationGridSize = (VkExtent2D){1, 1};
   else
      pMultisampleProperties->maxSampleLocationGridSize = (VkExtent2D){0, 0};
}
