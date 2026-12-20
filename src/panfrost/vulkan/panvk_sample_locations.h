/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * rk3588gpu-win：自定义采样位置表（VK_EXT_sample_locations）。
 *
 * 帧缓冲参数的 Sample Locations 指向一张采样位置表 ，
 * 硬件按采样号从表里取点。片元着色器的 gl_SamplePosition 读的也是这一张表：
 * 编译器把表地址交给 FAU 的 Sample 项，逐项解码 8:8 定点
 * （见 src/panfrost/compiler/bifrost/bifrost_compile.c 与
 * src/panfrost/compiler/pan_nir_lower_sample_position.c），
 * 驱动只换帧缓冲参数里这一个指针，光栅化取点与 gl_SamplePosition 自动一致。
 *
 * 表的格式与 src/panfrost/lib/pan_samples.c 的固定表相同：每点 x、y 各一个
 * 16 位、8:8 定点，单位 1/256 像素；第 32 项（下标 32）是原点 (0.5, 0.5)，
 * 硬件与按表取中心值的路径读它（见 src/panfrost/lib/pan_samples.c 与
 * src/panfrost/compiler/pan_nir_lower_sample_position.c）；
 * 整表 64 项 256 字节，与固定表的一种模式同大。换算函数在这里，驱动与离线
 * 单测共用一份。
 *
 * 表在渲染通道第一次建帧缓冲描述符时生成一次，写进命令缓冲内存，帧缓冲参数的
 * Sample Locations 指向它（`csf/panvk_vX_cmd_draw.c` 的 `get_fb_descs`）。
 * 一个渲染通道实例内不变：驱动报 `variableSampleLocations = false`。
 */
// 文档：VK-RAST-SLOC

#ifndef PANVK_SAMPLE_LOCATIONS_H
#define PANVK_SAMPLE_LOCATIONS_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "util/macros.h"
#include "vulkan/vulkan_core.h"

/* 一个采样点 4 字节：x、y 各一个 16 位的 8:8 定点。两个 16 位成员之间没有
 * 填充，大小由下面的静态断言钉住。 */
struct panvk_sample_location {
   uint16_t x, y;
};

#define PANVK_SAMPLE_LOCATION_ENTRY_SIZE 4u

/* 采样点槽位 32 个；下标 32 是原点项；后面还有 31 个填充项，整表 64 项
 * 256 字节，与 pan_samples.c 的 struct mali_sample_positions 同布局。 */
#define PANVK_SAMPLE_LOCATION_TABLE_ENTRIES 32u
#define PANVK_SAMPLE_LOCATION_ORIGIN_INDEX  32u
#define PANVK_SAMPLE_LOCATION_TABLE_SIZE \
   (PANVK_SAMPLE_LOCATION_ENTRY_SIZE * 64u)

/* 硬件按地址读表，没有对齐字段；与固定表一种模式的步长对齐（pan_samples.c
 * 里每种模式 256 字节），取 256。 */
#define PANVK_SAMPLE_LOCATION_TABLE_ALIGN 256u

/* 原点项的取值：固定表每种模式的原点都是 (0.5, 0.5)，即 (128, 128)。 */
#define PANVK_SAMPLE_LOCATION_ORIGIN_RAW 128u

/* 8:8 定点的换算。0 到 255/256（0.99609375）一一对应，两端的边界值夹住：
 * 坐标小于等于 0（含 NaN）取 0，坐标达到 1 取 255。sampleLocationCoordinateRange
 * 报的 [0, 255/256] 与这个换算范围一致。
 *
 * 先判上界再转整数：坐标是无穷大或远大于 1 时，浮点转无符号整数越界，结果
 * 由编译器决定（C 标准里是未定义行为）。 */
static inline uint16_t
panvk_sample_location_encode(float coord)
{
   const float scaled = coord * 256.0f;

   /* NaN 在这里也走这一支：NaN 与任何数比较都为假。 */
   if (!(scaled > 0.0f))
      return 0;

   if (scaled >= 255.0f)
      return 255;

   return (uint16_t)(uint32_t)(scaled + 0.5f);
}

/* 解码按片元着色器的读法镜像：bifrost 的降低把表项当 16 位有符号整数转浮点
 * 再乘 1/256 。
 * 表项取值不超过 255，按有无符号解码结果相同。 */
static inline float
panvk_sample_location_decode(uint16_t raw)
{
   return (float)(int16_t)raw * (1.0f / 256.0f);
}

/* 按应用的坐标数组生成一张表：前 count 项逐点换算，其余槽位清零，下标 32
 * 写原点。count 超过 32 时截到 32（调用侧已按帧缓冲采样数挡住，不会到这里）。 */
static inline void
panvk_sample_locations_fill(void *table, const VkSampleLocationEXT *locations,
                            uint32_t count)
{
   struct panvk_sample_location *entries = table;

   memset(table, 0, PANVK_SAMPLE_LOCATION_TABLE_SIZE);

   for (uint32_t i = 0; i < count && i < PANVK_SAMPLE_LOCATION_TABLE_ENTRIES; i++) {
      entries[i].x = panvk_sample_location_encode(locations[i].x);
      entries[i].y = panvk_sample_location_encode(locations[i].y);
   }

   entries[PANVK_SAMPLE_LOCATION_ORIGIN_INDEX] =
      (struct panvk_sample_location){
         .x = PANVK_SAMPLE_LOCATION_ORIGIN_RAW,
         .y = PANVK_SAMPLE_LOCATION_ORIGIN_RAW,
      };
}

/* 总开关：VK_EXT_sample_locations 只在 v10 且两个开关都打开时报。硬件是否按这
 * 张表光栅化未确认，先挂在开关后面，开发板判。
 *
 * - `RK_VK_SAMPLE_LOCATIONS=1` 打开采样位置本身，缺省关闭。
 * - `RK_VK_GS=0` 关掉本实现新报的全部能力，采样位置也在内：这样上板时用同一个
 *   环境变量就能把本实现新报的能力整体关掉，与不启用时逐字节对照。
 *
 * RK_VK_GS 的取值规则有两份：这里一份，`panvk_vX_physical_device.c` 的
 * `panvk_gs_enabled_init` 一份（"只有 0 关闭，其余含不设打开"）。两处必须同步：
 * 改一处要同时改另一处，否则采样位置与其它光栅化补齐能力会按不同的开关走。
 *
 * 两个环境变量都在第一次建物理设备时读一次并写一行日志，进程内复用。
 *
 * 判定本身写成纯函数，单测按 5 个架构 × 两个开关的组合逐个核对；
 * `panvk_has_sample_locations` 只负责读环境变量。 */
static inline bool
panvk_sample_locations_enabled(unsigned arch, bool gs_on, bool env_on)
{
   return arch == 10 && gs_on && env_on;
}

bool
panvk_has_sample_locations(unsigned arch);

#endif /* PANVK_SAMPLE_LOCATIONS_H */
