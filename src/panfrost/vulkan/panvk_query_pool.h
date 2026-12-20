/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_QUERY_POOL_H
#define PANVK_QUERY_POOL_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include <stdbool.h>
#include <stdint.h>

#include "util/macros.h"
#include "panvk_cmd_gs_params.h"
#include "panvk_mempool.h"
#include "vk_query_pool.h"

#if PAN_ARCH >= 10
#include "panvk_cmd_buffer.h"
#endif

struct panvk_query_report {
   uint64_t value;
};

/* 微贴图的两种属性查询：与加速结构的四种属性查询同一存储布局（一条结果 = 一个
 * 64 位报告加一个可用标志）。建池子与结果读取两条路径用同一个判断，单测也用它
 * 核对这两类查询落进同一组。结果语义照 Vulkan 微贴图规范：压缩后大小与序列化
 * 大小，均由 vkCmdWriteMicromapsPropertiesEXT 从微贴图头部搬入。 */
static inline bool
panvk_query_is_micromap_property(VkQueryType type)
{
   return type == VK_QUERY_TYPE_MICROMAP_COMPACTED_SIZE_EXT ||
          type == VK_QUERY_TYPE_MICROMAP_SERIALIZATION_SIZE_EXT;
}

/* rk3588gpu-win：流输出查询（VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT）每条
 * 结果占两个报告，次序按 Vulkan 规范：先写进缓冲的图元数，再需要的图元数。poly 的
 * 两个计数器是 32 位，只写报告的低半部分。
 */
#define PANVK_XFB_QUERY_WRITTEN_REPORT 0
#define PANVK_XFB_QUERY_NEEDED_REPORT  1

/* rk3588gpu-win：管线统计查询。本驱动实现 Vulkan 的核心 11 个计数器（位 0～10）
 * 与 VK_EXT_mesh_shader 的任务、网格调用数两位（位 11、12），次序与
 * VkQueryPipelineStatisticFlagBits 的位序一致；簇剔除着色器的一位不实现，请求它的
 * 池子创建失败。
 *
 * 任务与网格调用数由任务主段与网格主段以 64 位原子加写进结果：命令流把两位的地址
 * 写进网格控制块，着色器按"0 表示不计"判（见 csf/panvk_vX_cmd_mesh.c）。两位的位序
 * 在计算调用之后，所以结果里的槽号仍由 panvk_pipeline_stat_slot 按位从低到高数。 */
#define PANVK_PIPELINE_STATS_SUPPORTED_BITS 0x1fffu

struct panvk_query_available_obj {
#if PAN_ARCH >= 10
   struct panvk_cs_sync32 sync_obj;
#else
   uint32_t value;
#endif
};

static_assert(sizeof(struct panvk_query_report) == 8,
              "panvk_query_report size is expected to be 8");

struct panvk_query_pool {
   struct vk_query_pool vk;

   uint32_t query_stride;
   uint32_t reports_per_query;

   /* rk3588gpu-win：编码反馈查询（VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR）
   * 启用的反馈位与它的位数。feedback_flags 是应用给的位与驱动支持位的交集；池子的
   * 报告个数（reports_per_query）与它一致，只有位一个都不支持时取 1。其余类型的
   * 池子这两项为 0。 */
   VkVideoEncodeFeedbackFlagsKHR feedback_flags;
   uint32_t feedback_count;

   struct panvk_priv_mem mem;
   struct panvk_priv_mem available_mem;

   /* 编码反馈查询的结果状态：每条查询一个 64 位报告，与 pool->mem 里的反馈报告
    * 分开存放（见 panvk_query_result_count 上的说明）。 */
   struct panvk_priv_mem status_mem;

};

/* rk3588gpu-win：编码反馈查询存储的排布。
 *
 * pool->mem 里一条查询放 feedback_count 个 64 位报告，次序是启用的反馈位从低到高
 * （位 0 码流偏移、位 1 字节数、位 2 覆盖位）紧排。这与管线统计查询同一写法：主机
 * 读取与 3D 队列的结果拷贝里，结果值按 feedback_count 搬（0 个反馈值时一个结果值
 * 都不搬），逐条查询的寻址按 pool->query_stride 步进，两者分开算；带 WITH_STATUS
 * 时另从 status_mem 搬一个状态字，写在值之后。
 * 结果状态另存一条报告（status_mem）：它若占 pool->mem 的报告，一条查询的报告个数
 * 就会随读取时给不给 VK_QUERY_RESULT_WITH_STATUS_BIT_KHR 而变，而读取与拷贝搬的
 * 结果值个数是 feedback_count，两边对不上。状态与结果状态查询同款：带符号的 64 位
 * 值，低 32 位是 VkQueryResultStatusKHR 的位模式，高位符号扩展。
 *
 * feedback_count 为 0 是合法用法：encodeFeedbackFlags 是"零位或多位"的掩码
 * （queries.adoc 的 "Video Encode Feedback Queries"），规范只禁止未支持的位
 * （VUID-VkQueryPoolCreateInfo-queryType-07907），没有"不得为 0"的要求。这种池子
 * 没有反馈值可读，只有结果状态与可用位。reports_per_query 取 1 只是保住寻址跨度
 * 非 0（占位报告从不写入、也不读出）：主机读取与 3D 队列拷贝的槽号因此都是 0 号槽
 * （0 个值，状态或可用位紧接其后），两边的字节账一致。 */
#define PANVK_ENCODE_FEEDBACK_SUPPORTED_BITS                                  \
   (VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR |                \
    VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR |                \
    VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_HAS_OVERRIDES_BIT_KHR)

VK_DEFINE_NONDISP_HANDLE_CASTS(panvk_query_pool, vk.base, VkQueryPool,
                               VK_OBJECT_TYPE_QUERY_POOL)

static inline uint32_t
panvk_query_available_offset(struct panvk_query_pool *pool, uint32_t query)
{
   assert(query < pool->vk.query_count);
   return query * sizeof(struct panvk_query_available_obj);
}

static inline uint64_t
panvk_query_available_dev_addr(struct panvk_query_pool *pool, uint32_t query)
{
   return panvk_priv_mem_dev_addr(pool->available_mem) +
          panvk_query_available_offset(pool, query);
}

static inline uint64_t
panvk_query_offset(struct panvk_query_pool *pool, uint32_t query)
{
   assert(query < pool->vk.query_count);
   return query * (uint64_t)pool->query_stride;
}

static inline uint64_t
panvk_query_report_dev_addr(struct panvk_query_pool *pool, uint32_t query)
{
   return panvk_priv_mem_dev_addr(pool->mem) + panvk_query_offset(pool, query);
}

/* rk3588gpu-win：一条查询的结果状态报告在 status_mem 里的偏移。每条
 * 查询一个报告，与 pool->mem 的报告个数无关。 */
static inline uint64_t
panvk_query_status_offset(struct panvk_query_pool *pool, uint32_t query)
{
   assert(query < pool->vk.query_count);
   return (uint64_t)query * sizeof(struct panvk_query_report);
}

/* rk3588gpu-win：一条查询的结果状态报告的设备地址。只有编码反馈查询
 * 分配了 status_mem（见 CreateQueryPool）；3D 队列拷贝带 WITH_STATUS 时按它读
 * 状态字。 */
static inline uint64_t
panvk_query_status_dev_addr(struct panvk_query_pool *pool, uint32_t query)
{
   return panvk_priv_mem_dev_addr(pool->status_mem) +
          panvk_query_status_offset(pool, query);
}

/* rk3588gpu-win：应用看到的结果个数，也是可用位在结果里的下标。管线统计与流
 * 输出查询的每个报告都是结果；其余查询在 CPU 上合成一个（遮挡查询在 Bifrost 上
 * 每核一个报告，合起来才是一个结果）。
 *
 * rk3588gpu-win：编码反馈查询的结果是启用的反馈值（每个一个报告，与
 * 池子里的报告次序相同），结果状态另存（见上面的存储说明）。这个个数是主机读取
 * 写进应用缓冲的全部结果值个数（状态与可用位另加），也是 3D 队列结果拷贝按每条
 * 查询搬的结果值个数；它可以是 0（应用给的一个反馈位都不支持或没给 create info，
 * 此时只有状态与可用位可读）。注意它不再是每条查询在查询池里占的报告个数：
 * 编码反馈查询的寻址跨度是 pool->query_stride（feedback_count 为 0 时由占位 1 个
 * 报告保住非 0 的地址与步长），拷贝路径按这个跨度逐条查询步进，与这个个数分开。 */
static inline uint32_t
panvk_query_result_count(const struct panvk_query_pool *pool)
{
   switch (pool->vk.query_type) {
   case VK_QUERY_TYPE_PIPELINE_STATISTICS:
   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
      return pool->reports_per_query;
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
   case VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT:
      /* rk3588gpu-win：两种查询一条结果一个报告（panvk_generated_prims_reports），
       * 结果值就是它。 */
      return pool->reports_per_query;
#if defined(_WIN32)
   case VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR:
      return pool->feedback_count;
#endif
   default:
      return 1;
   }
}

/* rk3588gpu-win：一次管线统计请求能不能建池子，建出来一条查询有几个报告。返回 0 表示
 * 请求不合法：一位都没请求，或者请求了驱动不支持的位（VUID-VkQueryPoolCreateInfo-
 * queryType-09534 一类）。建池子与主机单测共用这一个判断，避免两处各写一份位掩码。
 *
 * 结果的报告数与请求的位数相同：结果按位从低到高压缩排列，每个启用的计数器一个
 * 64 位报告（算式见 panvk_cmd_gs_params.h 的 panvk_pipeline_stat_slot）。 */
static inline uint32_t
panvk_pipeline_stats_reports(VkQueryPipelineStatisticFlags flags)
{
   if (flags == 0 || (flags & ~PANVK_PIPELINE_STATS_SUPPORTED_BITS) != 0)
      return 0;

   return util_bitcount(flags);
}

/* rk3588gpu-win：图元生成与网格图元生成两种查询一条结果有几个报告。两者的报告都是一个
 * 64 位值：前者按顶点流分开（报告地址随流号记在图形状态里），后者只有流 0。
 * 其余查询类型返回 0，报告个数由各自的存法决定。 */
static inline uint32_t
panvk_generated_prims_reports(VkQueryType type)
{
   switch (type) {
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
   case VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT:
      return 1;
   default:
      return 0;
   }
}

/* rk3588gpu-win：一条结果的字节数，不含可用位。带 VK_QUERY_RESULT_WITH_AVAILABILITY_BIT
 * 时可用位紧接全部结果值之后，另加一个 64 位的值。 */
static inline uint32_t
panvk_query_result_bytes(const struct panvk_query_pool *pool)
{
   return panvk_query_result_count(pool) * (uint32_t)sizeof(struct panvk_query_report);
}

/* rk3588gpu-win：管线统计一条结果里第 bit 个计数器的地址。结果缓冲按启用的
 * 计数器压缩排列：比它低的启用位数就是它的槽号。没启用的计数器返回 0，libpan 的
 * 计数内核把空指针当"不写"。与着色器里的 panvk_nir_stat_query_address 是同一个
 * 算式（那个函数在着色器里按 sysval 算）。
 *
 * rk3588gpu-win：算式搬到了 panvk_cmd_gs_params.h（本文件顶上包含），
 * 主机单测能在不起设备的情况下按开发板的池子形状核对。报告大小按 8 字节算，
 * 与 struct panvk_query_report 的 static_assert 对应。
 */

#if defined(_WIN32)

/* rk3588gpu-win：视频队列上结果状态查询
 * （VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR）的写入与复位。实现在
 * panvk_vX_query_pool.c；执行一侧的 panvk_video_queue.c 是架构无关的一份 TU，看不到
 * 本头（它不带 PAN_ARCH），那边按架构各声明一遍这两个原型再经 panvk_arch_dispatch
 * 调用。这里的两项给主机单测直接核对拒绝的返回值。
 *
 * query_video_store：报告在前（写后 flush）、可用标志在后。status 是
 * VkQueryResultStatusKHR 的有符号取值。query 越界、池子为空、类型不是结果状态查询
 * 时写一行原因并回 -1，否则回 0。
 * query_video_reset：清请求范围的可用标志（报告不动），回值与拒绝同上一项。 */
int
panvk_per_arch(query_video_store)(VkQueryPool queryPool, uint32_t query,
                                  int32_t status);
int
panvk_per_arch(query_video_reset)(VkQueryPool queryPool, uint32_t first_query,
                                  uint32_t query_count);

/* rk3588gpu-win：编码一侧的写入入口。结果状态查询与编码反馈查询共用
 * 这一个入口：结果状态查询写一条状态报告；编码反馈查询按池子的 feedback_flags 写
 * 反馈报告（offset 是码流在 dstBufferOffset 之后的字节偏移、bytes 是写进缓冲的
 * 字节数、override_bits 是覆盖位的位掩码，非 0 即报覆盖位为 1），再写状态与可用
 * 标志。四项取自换算块的头（panvk_video_encode_feedback），不另算。
 *
 * 次序与上一项相同：报告 → flush → 状态 → flush → 可用标志，因此读到非 0 可用
 * 标志时全部报告都是最终值。状态不是 COMPLETE 时反馈报告写 0（规范对失败一帧的
 * 其余值未定义，写 0 便于诊断）。拒绝（池子为空、类型不对、范围越界）时写一行原因
 * 并回 -1。 */
int
panvk_per_arch(query_video_store_encode)(VkQueryPool queryPool, uint32_t query,
                                         int32_t status, uint32_t offset,
                                         uint32_t bytes,
                                         uint32_t override_bits);

#endif /* _WIN32 */

#endif
