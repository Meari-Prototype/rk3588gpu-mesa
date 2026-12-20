/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT
 */

/*
 * rk3588gpu-win：D3D12 加速结构构建的待建批（D12-ADV-RT 的批量合并）。
 *
 * RK_D3D12_RT_BATCH 为 1 时，pfnBuildRaytracingAccelerationStructure 不再每份
 * 各调一次后端，而是把整理好的一份构建（中立描述、目标/草稿/更新源的位置、
 * 内联构建后信息与三段地址区间）追加进命令列表持有的这份待建批；下一次别的
 * 写命令缓冲的命令（或 Close）把整批一次交给后端，后端只调一次
 * vkCmdBuildAccelerationStructuresKHR。旋钮为 0 时照起点立即录，本头不参与。
 *
 * 缺省为 1（D3D12_RT_BATCH_DEFAULT）。依据（开发板实测，GPU 夹在 594 MHz）：16 份
 * 各 8,192 个三角形的底层结构一次调用建完比分 16 次调用快 11.2%（vkray -perf 的
 * build_m64_x16_batch 对 build_m64_x16_calls，两遍都是中位数低 11% 以上且最大值低于
 * 对方的最小值）；旋钮为 1 时 d3d12probe -rtas、-rq、-rtp 与 vkray -strict 全部通过。
 * 未设、空串与非法原文都取缺省；"0" 回到起点的立即录，供复测。
 *
 * 攒批的判据照 vkd3d-proton 与 Vulkan 的构建规则（模块文档
 * rk3588gpu-win/docs/d3d12/advanced/raytracing/ 的"批量合并"）：
 *   - 底层与顶层不同批：vkd3d-proton 为不写 UAV 屏障的游戏把两种类型分开
 *     （ext-src/vkd3d-proton/libs/vkd3d/command.c 的注释）；
 *   - 同一次 vkCmdBuildAccelerationStructuresKHR 里各份的目的、草稿与更新源
 *     互不重叠（VUID-VkAccelerationStructureBuildGeometryInfoKHR-03701～03705）；
 *   - 批里至多 D3D12_RT_BATCH_MAX 份，限住待建批的内存（vkd3d-proton 不设
 *     上限，这里是本驱动的取值）。
 *
 * 地址区间是从地址起、到所在堆末尾的字节数：前端只知道堆的总大小与地址在堆
 * 里的偏移（struct d3d12_rt_build_loc 的 size 是堆的大小），拿不到这份加速
 * 结构的实际字节数（预建信息在应用一侧查询）。用"到堆末尾"作长度只会把不相
 * 交判成交（多冲刷一次），不会漏判。区间端点用 64 位饱和加法算，地址加长度
 * 越过 UINT64_MAX 时取 UINT64_MAX，不回绕。
 *
 * 纯函数 d3d12_rt_batch_can_append 只读批里的类型与三段区间，主机单测直接
 * 包含本头。追加、清空与销毁的实现在 d3d12_cmd_rtas.c（批的存储与拷贝只
 * 那里需要）；命令列表一侧只持有 struct d3d12_rt_batch 的指针。
 */

#ifndef D3D12_RT_BATCH_H
#define D3D12_RT_BATCH_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "d3d12_device.h"
#include "d3d12_rt_rules.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 待建批的份数上限（含）。 */
#define D3D12_RT_BATCH_MAX 64u

/* 一段地址区间：address 起、size 个字节。size 为 0 表示这一段不存在（非更
 * 新构建的更新源）。 */
struct d3d12_rt_batch_range {
   uint64_t address;
   uint64_t size;
};

/* 一份待建的构建：类型（底层与顶层不同批）、三段地址区间、整理好的中立描述
 * 与后端参数，以及本项拥有的几何数组与构建后信息数组（追加时复制，批一冲
 * 刷或清空就释放）。args.desc 指向本项的 desc，args.postbuilds 指向本项的
 * postbuilds；后端在调用期间读这两份。 */
struct d3d12_rt_batch_entry {
   enum d3d12_rt_structure_type type;
   struct d3d12_rt_batch_range ranges[3]; /* 0 目的、1 草稿、2 更新源 */
   struct d3d12_rt_build_desc desc;
   struct d3d12_rt_geometry *geometries;
   struct d3d12_rt_postbuild_info *postbuilds;
   struct d3d12_rt_build_args args;
};

/* 命令列表持有的一份待建批；count 为 0 时没有待建的构建。entries 按 count
 * 连续使用。 */
struct d3d12_rt_batch {
   uint32_t count;
   struct d3d12_rt_batch_entry entries[D3D12_RT_BATCH_MAX];
};

/* 追加的判定结果：APPEND 追加进批，其余三种先冲刷再追加，冲刷的原因就是
 * 这里取的名字。 */
enum d3d12_rt_batch_append {
   D3D12_RT_BATCH_APPEND,
   D3D12_RT_BATCH_FLUSH_TYPE,
   D3D12_RT_BATCH_FLUSH_RANGE,
   D3D12_RT_BATCH_FLUSH_FULL,
};

/* 判定结果的日志写法（冲刷原因）。 */
static inline const char *
d3d12_rt_batch_reason_name(enum d3d12_rt_batch_append why)
{
   switch (why) {
   case D3D12_RT_BATCH_FLUSH_TYPE:
      return "type change";
   case D3D12_RT_BATCH_FLUSH_RANGE:
      return "range overlap";
   case D3D12_RT_BATCH_FLUSH_FULL:
      return "batch full";
   default:
      return "append";
   }
}

/* 区间的右端点：地址加长度，越过 UINT64_MAX 时取 UINT64_MAX，不回绕。 */
static inline uint64_t
d3d12_rt_batch_range_end(uint64_t address, uint64_t size)
{
   if (address > UINT64_MAX - size)
      return UINT64_MAX;
   return address + size;
}

/* 两段区间是否相交。长度为 0 的一段不存在，与任何一段都不相交。 */
static inline bool
d3d12_rt_batch_range_overlap(const struct d3d12_rt_batch_range *a,
                             const struct d3d12_rt_batch_range *b)
{
   if (a->size == 0 || b->size == 0)
      return false;

   return a->address < d3d12_rt_batch_range_end(b->address, b->size) &&
          b->address < d3d12_rt_batch_range_end(a->address, a->size);
}

/* 一份候选构建能否追加进批（"期望值"第 6 条）：
 *   1. 批里已有 D3D12_RT_BATCH_MAX 份 → 先冲刷（batch full）；
 *   2. 批里已有别的类型 → 先冲刷（type change）；
 *   3. 本份的目的、草稿或更新源与批里任一份的三段区间相交 → 先冲刷
 *      （range overlap）；
 *   4. 否则追加。
 * 空批直接追加。 */
static inline enum d3d12_rt_batch_append
d3d12_rt_batch_can_append(const struct d3d12_rt_batch *batch, unsigned type,
                          const struct d3d12_rt_batch_range ranges[3])
{
   uint32_t i;

   if (batch == NULL || ranges == NULL)
      return D3D12_RT_BATCH_FLUSH_FULL;

   if (batch->count >= D3D12_RT_BATCH_MAX)
      return D3D12_RT_BATCH_FLUSH_FULL;

   if (batch->count > 0 && (unsigned)batch->entries[0].type != type)
      return D3D12_RT_BATCH_FLUSH_TYPE;

   for (i = 0; i < batch->count; i++) {
      uint32_t j;

      for (j = 0; j < 3; j++) {
         uint32_t k;

         for (k = 0; k < 3; k++) {
            if (d3d12_rt_batch_range_overlap(&ranges[j],
                                             &batch->entries[i].ranges[k]))
               return D3D12_RT_BATCH_FLUSH_RANGE;
         }
      }
   }

   return D3D12_RT_BATCH_APPEND;
}

/* RK_D3D12_RT_BATCH 的缺省值：1，连续的构建合成一批（依据见文件头） */
#define D3D12_RT_BATCH_DEFAULT 1u

/* 解析 RK_D3D12_RT_BATCH 的原文：未设与空串取缺省值 D3D12_RT_BATCH_DEFAULT；"0"
 * 与 "1" 各取自己；其余原文取缺省值，*invalid 置真（调用方写一行说明）。 */
static inline uint8_t
d3d12_rt_batch_parse_env(const char *text, bool *invalid)
{
   if (invalid != NULL)
      *invalid = false;

   if (text == NULL || text[0] == '\0')
      return (uint8_t)D3D12_RT_BATCH_DEFAULT;

   if (strcmp(text, "0") == 0)
      return 0;
   if (strcmp(text, "1") == 0)
      return 1;

   if (invalid != NULL)
      *invalid = true;
   return (uint8_t)D3D12_RT_BATCH_DEFAULT;
}

/* 建一份空的待建批（调用方在列表第一次追加时建出）；主机内存不足时回 NULL。 */
struct d3d12_rt_batch *
d3d12_rt_batch_create(void);

/* 把一份整理好的构建追加进批（复制中立几何与构建后信息）。批已满、复制失败
 * 或参数不全时回假，批不变。 */
bool
d3d12_rt_batch_append(struct d3d12_rt_batch *batch, unsigned type,
                      const struct d3d12_rt_batch_range ranges[3],
                      const struct d3d12_rt_build_args *info);

/* 丢掉批里的全部构建并释放它们拥有的几何与构建后信息；批对象本身保留。 */
void
d3d12_rt_batch_clear(struct d3d12_rt_batch *batch);

/* 丢掉批里的全部构建并释放批对象；*batch 置 NULL。 */
void
d3d12_rt_batch_destroy(struct d3d12_rt_batch **batch);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_RT_BATCH_H */
