/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2025 Arm Ltd.
 * SPDX-License-Identifier: MIT
 */

#include <inttypes.h>

#include "c11/threads.h"
#include "util/log.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/u_atomic.h"
#include "vk_log.h"
#include "vk_util.h"

#include "pan_props.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_query_pool.h"

#include "panvk_cmd_ts.h"

#if PAN_ARCH >= 10
#include "panvk_queue.h"
#endif

#define PANVK_QUERY_TIMEOUT 2000000000ull

/* 视频查询（结果状态、编码反馈）带 WAIT 的读取的总上限（纳秒）：等满它仍是不可用，
 * 写这条查询的那段视频任务不会走完了，按设备丢失回报（见 panvk_query_wait_for_video）。
 * 取 30 秒：一段视频任务在开发板上一帧的整个执行是毫秒级，视频队列自己的每一处等待
 * 另有 10 秒的上限（panvk_video_queue.h 的 PANVK_VIDEO_WAIT_LIMIT_MS），30 秒远在它
 * 之后；同时远小于上板切片一步的预算，应用拿到 VK_ERROR_DEVICE_LOST 而不是让整条
 * 切片等到步骤超时。 */
#define PANVK_QUERY_VIDEO_WAIT_LIMIT 30000000000ull

#if defined(_WIN32)
/* rk3588gpu-win：编码反馈查询的三个反馈位，按位从低到高排列。池子里一条
 * 查询的报告次序、主机读取写进应用缓冲的次序、3D 队列拷贝搬字的次序都是这个。 */
static const VkVideoEncodeFeedbackFlagBitsKHR encode_feedback_bits[] = {
   VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR,
   VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR,
   VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_HAS_OVERRIDES_BIT_KHR,
};

/* 一个反馈位报的取值。覆盖位按规范是布尔值（含覆盖参数集时为 1，否则为 0），
 * 因此取位掩码是否为 0；偏移与字节数是原值。 */
static uint64_t
encode_feedback_value(VkVideoEncodeFeedbackFlagBitsKHR flag, uint32_t offset,
                      uint32_t bytes, uint32_t override_bits)
{
   switch (flag) {
   case VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR:
      return offset;
   case VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR:
      return bytes;
   case VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_HAS_OVERRIDES_BIT_KHR:
      return override_bits != 0 ? 1u : 0u;
   default:
      return 0;
   }
}
#endif /* _WIN32 */

static void
reset_query_pool(struct panvk_query_pool *pool, uint32_t firstQuery,
                 uint32_t queryCount)
{
   panvk_priv_mem_write_array(pool->available_mem,
                              panvk_query_available_offset(pool, firstQuery),
                              struct panvk_query_available_obj, queryCount,
                              available)
      memset(available, 0, queryCount * sizeof(*available));

#if defined(_WIN32)
   /* rk3588gpu-win：结果状态查询的报告本身就是状态，reset 时一起清零，3D 队列
    * 拷贝与主机读取无需按旧报告猜值；编码反馈查询另存的状态报告
    * （status_mem）也清掉，避免池复用留下上一条查询的状态。feedback 报告与其它
    * 查询类型的结果值不在 reset 时清（不可用的查询不读结果）。 */
   switch (pool->vk.query_type) {
   case VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR:
      panvk_priv_mem_write_array(pool->mem,
                                 panvk_query_offset(pool, firstQuery),
                                 struct panvk_query_report, queryCount, reports)
         memset(reports, 0, queryCount * sizeof(*reports));
      break;
   case VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR:
      panvk_priv_mem_write_array(pool->status_mem,
                                 panvk_query_status_offset(pool, firstQuery),
                                 struct panvk_query_report, queryCount,
                                 statuses)
         memset(statuses, 0, queryCount * sizeof(*statuses));
      break;
   default:
      break;
   }
#endif
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(CreateQueryPool)(VkDevice _device,
                                const VkQueryPoolCreateInfo *pCreateInfo,
                                const VkAllocationCallbacks *pAllocator,
                                VkQueryPool *pQueryPool)
{
   VK_FROM_HANDLE(panvk_device, device, _device);

   struct panvk_query_pool *pool;

   pool =
      vk_query_pool_create(&device->vk, pCreateInfo, pAllocator, sizeof(*pool));
   if (!pool)
      return vk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   uint32_t reports_per_query;
   switch (pCreateInfo->queryType) {
   case VK_QUERY_TYPE_OCCLUSION: {
      /* The counter is per core on Bifrost */
#if PAN_ARCH < 9
      const struct panvk_physical_device *phys_dev =
         to_panvk_physical_device(device->vk.physical);

      pan_query_core_count(&phys_dev->kmod.dev->props, &reports_per_query);
#else
      reports_per_query = 1;
#endif
      break;
   }
#if PAN_ARCH >= 10
   case VK_QUERY_TYPE_TIMESTAMP: {
      /* One value per subqueue + 1 value for metadata. */
      reports_per_query = PANVK_SUBQUEUE_COUNT + 1;
      break;
   }
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
   case VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT: {
      /* rk3588gpu-win：网格图元生成查询（VK_EXT_mesh_shader）与图元生成查询一样，一条结果
       * 一个报告。报告由网格主段的 0 号调用以 64 位原子加写（见
       * csf/panvk_vX_cmd_mesh.c）。 */
      reports_per_query =
         panvk_generated_prims_reports(pCreateInfo->queryType);
      break;
   }
   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT: {
      /* rk3588gpu-win：写进缓冲的图元数与需要的图元数各一个报告。 */
      reports_per_query = 2;
      break;
   }
   case VK_QUERY_TYPE_PIPELINE_STATISTICS: {
      /* rk3588gpu-win：每条结果的计数器个数由池子创建时的启用位决定，次序按
       * VkQueryPipelineStatisticFlagBits 的位序压缩（见 panvk_pipeline_stat_addr）。 */
      reports_per_query =
         panvk_pipeline_stats_reports(pCreateInfo->pipelineStatistics);
      if (reports_per_query == 0) {
         /* rk3588gpu-win：同一个原因只写前 4 次，之后每 1024 次写一次。 */
         static unsigned rejected[2];
         const unsigned why = pCreateInfo->pipelineStatistics == 0;
         unsigned n = p_atomic_inc_return(&rejected[why]);
         if (n <= 4 || (n % 1024) == 0)
            mesa_logw("panvk: query pool for device %p rejected: "
                      "pipelineStatistics 0x%x, supported bits 0x%x; #%u of this kind",
                      (void *)device, pCreateInfo->pipelineStatistics,
                      PANVK_PIPELINE_STATS_SUPPORTED_BITS, n);
         vk_query_pool_destroy(&device->vk, pAllocator, &pool->vk);
         /* 两类请求都违反 valid usage（未报的特性、VUID-VkQueryPoolCreateInfo-
          * queryType-09534）。Vulkan 规范"VkResult Return Codes"一节允许任何
          * 返回 VkResult 的命令在查出违反 valid usage 时返回
          * VK_ERROR_VALIDATION_FAILED，vk.xml 中 vkCreateQueryPool 的
          * errorcodes 也列有该值；原因见上面的日志行 */
         return vk_error(device, VK_ERROR_VALIDATION_FAILED);
      }

      break;
   }
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR:
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_SIZE_KHR:
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_BOTTOM_LEVEL_POINTERS_KHR:
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SIZE_KHR: {
      /* 加速结构的四种属性查询：每条一个 64 位报告加一个可用标志，存储与遮挡
       * 查询同款。报告由 CmdWriteAccelerationStructuresPropertiesKHR 在计算流上
       * 从加速结构头部搬入（见 csf/panvk_vX_cmd_query.c），清零与复制与现有
       * 查询共用同一条路径。 */
      reports_per_query = 1;
      break;
   }
#endif
#if defined(_WIN32)
   case VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR: {
      /* rk3588gpu-win：结果状态查询只写一个报告（报告本身是
       * VkQueryResultStatusKHR 的位模式）与一个可用标志，存储与遮挡查询同款，
       * 因此视频队列写、主机读与 3D 队列的结果拷贝共用同一套布局。 */
      reports_per_query = 1;
      break;
   }
   case VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR: {
      /* rk3588gpu-win：每条查询一个报告对应一个启用的反馈位，次序按位
       * 从低到高（存储说明见 panvk_query_pool.h）。结果状态另存一条报告，不占
       * pool->mem 的报告。
       *
       * 应用给的 encodeFeedbackFlags 里有驱动不支持的位（只剩三个反馈位）时属于
       * 违反 valid usage（VUID-VkQueryPoolCreateInfo-queryType-07907）：写一行
       * 原因，按这些位不存在处理，不另造返回码。位一个都不剩（没有 create info、
       * 或给的位全不支持）也建出来，feedback_count 为 0，读取只得到状态与可用位。
       * 0 位掩码本身合法：规范说 encodeFeedbackFlags 是"零位或多位"的掩码，没有
       * "不得为 0"的 VUID。reports_per_query 仍取 MAX2(feedback_count, 1)：占位
       * 报告只为保住非 0 的寻址跨度，读写路径都不碰它。 */
      const VkVideoEncodeFeedbackFlagsKHR requested =
         pool->vk.encode_feedback_flags;
      const VkVideoEncodeFeedbackFlagsKHR unsupported =
         requested & ~(VkVideoEncodeFeedbackFlagsKHR)PANVK_ENCODE_FEEDBACK_SUPPORTED_BITS;

      if (vk_find_struct_const(pCreateInfo->pNext,
                               QUERY_POOL_VIDEO_ENCODE_FEEDBACK_CREATE_INFO_KHR) ==
          NULL) {
         /* pNext 上没有 VkQueryPoolVideoEncodeFeedbackCreateInfoKHR：应用违反了
          * VUID-VkQueryPoolCreateInfo-queryType-07906。池子照建，只是没有任何反馈
          * 值可取。 */
         static unsigned no_info;
         unsigned n = p_atomic_inc_return(&no_info);
         if (n <= 4 || (n % 1024) == 0)
            mesa_logw("panvk: query pool for device %p: encodeFeedbackFlags is "
                      "0x0 because the pNext chain of VkQueryPoolCreateInfo has "
                      "no VkQueryPoolVideoEncodeFeedbackCreateInfoKHR; the pool "
                      "captures no feedback value; #%u of this kind",
                      (void *)device, n);
      }

      if (unsupported != 0) {
         /* 同一个原因只写前 4 次，之后每 1024 次写一次。 */
         static unsigned rejected;
         unsigned n = p_atomic_inc_return(&rejected);
         if (n <= 4 || (n % 1024) == 0)
            mesa_logw("panvk: query pool for device %p: encodeFeedbackFlags 0x%x "
                      "has unsupported bits 0x%x, supported bits 0x%x; the "
                      "unsupported bits are ignored; #%u of this kind",
                      (void *)device, (unsigned)requested, (unsigned)unsupported,
                      (unsigned)PANVK_ENCODE_FEEDBACK_SUPPORTED_BITS, n);
      }

      pool->feedback_flags =
         requested & (VkVideoEncodeFeedbackFlagsKHR)PANVK_ENCODE_FEEDBACK_SUPPORTED_BITS;
      pool->feedback_count = util_bitcount(pool->feedback_flags);
      reports_per_query = MAX2(pool->feedback_count, 1u);
      break;
   }
#endif
   default:
      /* 微贴图的两种属性查询与加速结构的属性查询同布局：一条结果一个报告加一个
       * 可用标志，报告由 CmdWriteMicromapsPropertiesEXT 在计算流上搬入。 */
      if (panvk_query_is_micromap_property(pCreateInfo->queryType)) {
         reports_per_query = 1;
         break;
      }

      UNREACHABLE("Unsupported query type");
   }

   pool->reports_per_query = reports_per_query;
   pool->query_stride = reports_per_query * sizeof(struct panvk_query_report);

   assert(pool->vk.query_count > 0);

   /* 报告内存。RESULT_STATUS_ONLY 的报告只由命令流搬进搬出，CPU 侧不需要可缓存
    * 映射，放进已有的非缓存池（GPU 一起按不进缓存映射，见 panvk_mempool 的 rw_nc）；
    * 时间戳、遮挡计数等其余类型的报告仍从 rw 取，按应用那一侧的读回约定走。 */
   struct panvk_pool *report_pool =
      pool->vk.query_type == VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR
         ? &device->mempools.rw_nc
         : &device->mempools.rw;

   struct panvk_pool_alloc_info alloc_info = {
      .size = pool->reports_per_query * sizeof(struct panvk_query_report) *
              pool->vk.query_count,
      .alignment = sizeof(struct panvk_query_report),
   };
   pool->mem = panvk_pool_alloc_mem(report_pool, alloc_info);
   if (!pool->mem.bo) {
      vk_query_pool_destroy(&device->vk, pAllocator, &pool->vk);
      return panvk_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
   }

   struct panvk_pool_alloc_info syncobjs_alloc_info = {
      .size = sizeof(struct panvk_query_available_obj) * pool->vk.query_count,
      .alignment = 64,
   };
   pool->available_mem =
      panvk_pool_alloc_mem(&device->mempools.rw_nc, syncobjs_alloc_info);
   if (!pool->available_mem.bo) {
      panvk_pool_free_mem(&pool->mem);
      vk_query_pool_destroy(&device->vk, pAllocator, &pool->vk);
      return panvk_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
   }

#if defined(_WIN32)
   /* rk3588gpu-win：编码反馈查询的结果状态。其余类型的池子不分配：两条
    * 读写路径都不碰它（panvk_query_status_offset 只给这一种类型用）。这一格由
    * query_video_store_encode 的命令流写、CPU 读回，放进非缓存池（GPU 侧同样
    * 不进缓存）：GPU 写不进缓存、CPU 读到的是内存里的值，读写两边都不必再按段
    * 交给内核做同步。 */
   if (pCreateInfo->queryType == VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR) {
      struct panvk_pool_alloc_info status_alloc_info = {
         .size = sizeof(struct panvk_query_report) * pool->vk.query_count,
         .alignment = sizeof(struct panvk_query_report),
      };

      pool->status_mem =
         panvk_pool_alloc_mem(&device->mempools.rw_nc, status_alloc_info);
      if (!pool->status_mem.bo) {
         panvk_pool_free_mem(&pool->available_mem);
         panvk_pool_free_mem(&pool->mem);
         vk_query_pool_destroy(&device->vk, pAllocator, &pool->vk);
         return panvk_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
      }
   }
#endif

   if (pCreateInfo->flags & VK_QUERY_POOL_CREATE_RESET_BIT_KHR)
      reset_query_pool(pool, 0, pool->vk.query_count);

   *pQueryPool = panvk_query_pool_to_handle(pool);

   return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(DestroyQueryPool)(VkDevice _device, VkQueryPool queryPool,
                                 const VkAllocationCallbacks *pAllocator)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   if (!pool)
      return;

   panvk_pool_free_mem(&pool->mem);
   panvk_pool_free_mem(&pool->available_mem);
#if defined(_WIN32)
   /* 只有编码反馈查询的池子分配了状态报告（分配失败或不是这种类型时为 0） */
   if (pool->status_mem.bo != 0)
      panvk_pool_free_mem(&pool->status_mem);
#endif
   vk_query_pool_destroy(&device->vk, pAllocator, &pool->vk);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(ResetQueryPool)(VkDevice device, VkQueryPool queryPool,
                               uint32_t firstQuery, uint32_t queryCount)
{
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);
   reset_query_pool(pool, firstQuery, queryCount);
}

static bool
panvk_query_is_available(struct panvk_query_pool *pool, uint32_t query)
{
   bool res = false;

   panvk_priv_mem_readback(pool->available_mem,
                           panvk_query_available_offset(pool, query),
                           struct panvk_query_available_obj, available) {
#if PAN_ARCH >= 10
      res = p_atomic_read(&available->sync_obj.seqno) != 0;
#else
      res = p_atomic_read(&available->value) != 0;
#endif
   }

   return res;
}

#if defined(_WIN32)
/* rk3588gpu-win：两类视频查询（结果状态、编码反馈）带 WAIT 的等待。
 *
 * 视频查询由视频队列的 CPU 工作线程写（文件末尾的写入入口），不是 GPU 命令：工作
 * 线程按段串行执行，积压的段、码率控制的重编与等分页的 CPU 等待都可以让一条查询在
 * 提交之后超过 2 秒才可用。规范对 WAIT 没有规定超时
 * [参考: ext-src/vulkan-docs/chapters/queries.adoc:1419-1442、1563]，因此这里不按
 * 3D 查询的 2 秒上限置设备丢失：等满 2 秒只写一行原因。工作线程对每条视频命令都写出
 * 结果（执行失败写 ERROR，硬件等待超时由执行一侧按自己的上限判失败），只要查询
 * 已经提交，就一定会变为可用。
 *
 * 但等待有总上限 PANVK_QUERY_VIDEO_WAIT_LIMIT：等满它仍是不可用，说明写这条查询的
 * 那段任务不会走完了（工作线程自己的等待都另有上限，见 panvk_video_queue.h 的
 * PANVK_VIDEO_WAIT_LIMIT_MS）。这时置设备丢失并回 VK_ERROR_DEVICE_LOST，应用拿到
 * 失败而不是永远停在这里。没有这条上限时，同样的故障在开发板上表现为整条切片等到
 * 步骤超时被强杀，内核日志里既没有故障行也没有超时恢复行。
 *
 * 等待不忙转：前 1 毫秒每次检查之间让出处理器（thrd_yield），之后每次睡 1 毫秒。
 * 查询所在的那次提交已经完成时（应用先等了栅栏或信号量，FFmpeg 与 vkvenc 都这样读）
 * 第一次检查即可用，不进入循环。 */
static VkResult
panvk_query_wait_for_video(struct panvk_device *dev,
                           struct panvk_query_pool *pool, uint32_t query)
{
   static uint32_t slow_count;
   const int64_t start_ns = os_time_get_nano();
   bool reported = false;

   for (;;) {
      if (panvk_query_is_available(pool, query))
         return VK_SUCCESS;

      VkResult status = vk_device_check_status(&dev->vk);
      if (status != VK_SUCCESS)
         return status;

      const int64_t waited_ns = os_time_get_nano() - start_ns;

      if (!reported && waited_ns >= (int64_t)PANVK_QUERY_TIMEOUT) {
         const uint32_t n = p_atomic_inc_return(&slow_count);

         reported = true;
         if (n == 1)
            mesa_logw("panvk: query pool %p (type %d): query %u is still "
                      "unavailable after %" PRIu64 " ms of a "
                      "VK_QUERY_RESULT_WAIT_BIT read; video queries are written "
                      "by the video queue's worker thread, so the read keeps "
                      "waiting until the query is available or the device is "
                      "lost (occurrence %u)",
                      (const void *)pool, (int)pool->vk.query_type, query,
                      (uint64_t)(waited_ns / 1000000), n);
      }

      if (waited_ns >= (int64_t)PANVK_QUERY_VIDEO_WAIT_LIMIT)
         return vk_device_set_lost(
            &dev->vk,
            "query pool %p (type %d): video query %u was still unavailable "
            "after %" PRIu64 " ms of a VK_QUERY_RESULT_WAIT_BIT read; the "
            "worker segment that writes it has not run and will not run any "
            "more",
            (const void *)pool, (int)pool->vk.query_type, query,
            (uint64_t)(waited_ns / 1000000));

      if (waited_ns < 1000000)
         thrd_yield();
      else
         os_time_sleep(1000);
   }
}
#endif

static VkResult
panvk_query_wait_for_available(struct panvk_device *dev,
                               struct panvk_query_pool *pool, uint32_t query)
{
#if defined(_WIN32)
   if (pool->vk.query_type == VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR ||
       pool->vk.query_type == VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR)
      return panvk_query_wait_for_video(dev, pool, query);
#endif

   int64_t abs_timeout_ns = os_time_get_absolute_timeout(PANVK_QUERY_TIMEOUT);

   while (os_time_get_nano() < abs_timeout_ns) {
      if (panvk_query_is_available(pool, query))
         return VK_SUCCESS;

      VkResult status = vk_device_check_status(&dev->vk);
      if (status != VK_SUCCESS)
         return status;
   }

   return vk_device_set_lost(&dev->vk, "query timeout");
}

static void
cpu_write_query_result(void *dst, uint32_t idx, VkQueryResultFlags flags,
                       uint64_t result)
{
   if (flags & VK_QUERY_RESULT_64_BIT) {
      uint64_t *dst64 = dst;
      dst64[idx] = result;
   } else {
      uint32_t *dst32 = dst;
      dst32[idx] = result;
   }
}

static void
cpu_write_occlusion_query_result(void *dst, uint32_t idx,
                                 VkQueryResultFlags flags,
                                 const struct panvk_query_report *src,
                                 unsigned core_count)
{
   uint64_t result = 0;

   for (uint32_t core_idx = 0; core_idx < core_count; core_idx++)
      result += src[core_idx].value;

   cpu_write_query_result(dst, idx, flags, result);
}

#if PAN_ARCH >= 10
static void
cpu_write_timestamp_query_result(void *dst, uint32_t idx,
                                 VkQueryResultFlags flags,
                                 const struct panvk_query_report *src,
                                 unsigned input_value_count)
{
   enum panvk_query_ts_op op =
      panvk_timestamp_info_get_op(src[input_value_count - 1].value);
   uint32_t sq_mask =
      panvk_timestamp_info_get_sq_mask(src[input_value_count - 1].value);

   uint64_t result = op == PANVK_QUERY_TS_OP_MIN ? UINT64_MAX : 0;

   for (uint32_t idx = 0; idx < input_value_count - 1; ++idx) {
      if ((sq_mask & BITFIELD_BIT(idx)) == 0)
         continue;
      if (src[idx].value == 0)
         continue;

      if (op == PANVK_QUERY_TS_OP_MIN)
         result = MIN2(result, src[idx].value);
      else
         result = MAX2(result, src[idx].value);
   }

   if (op == PANVK_QUERY_TS_OP_MIN && result == UINT64_MAX)
      result = 0;

   cpu_write_query_result(dst, idx, flags, result);
}
#endif

VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(GetQueryPoolResults)(VkDevice _device, VkQueryPool queryPool,
                                    uint32_t firstQuery, uint32_t queryCount,
                                    size_t dataSize, void *pData,
                                    VkDeviceSize stride,
                                    VkQueryResultFlags flags)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   if (vk_device_is_lost(&device->vk))
      return VK_ERROR_DEVICE_LOST;

   VkResult status = VK_SUCCESS;
   for (uint32_t i = 0; i < queryCount; i++) {
      const uint32_t query = firstQuery + i;

      bool available = panvk_query_is_available(pool, query);

      if (!available && (flags & VK_QUERY_RESULT_WAIT_BIT)) {
         status = panvk_query_wait_for_available(device, pool, query);
         if (status != VK_SUCCESS)
            return status;

         available = true;
      }

      bool write_results = available || (flags & VK_QUERY_RESULT_PARTIAL_BIT);

      assert(i * stride < dataSize);
      void *dst = (char *)pData + i * stride;

      panvk_priv_mem_readback(pool->mem, panvk_query_offset(pool, query),
                              struct panvk_query_report, src) {
         switch (pool->vk.query_type) {
         case VK_QUERY_TYPE_OCCLUSION: {
            if (write_results)
               cpu_write_occlusion_query_result(dst, 0, flags, src,
                                                pool->reports_per_query);
            break;
         }
#if PAN_ARCH >= 10
         case VK_QUERY_TYPE_TIMESTAMP: {
            if (write_results)
               cpu_write_timestamp_query_result(dst, 0, flags, src,
                                                pool->reports_per_query);
            break;
         }
         case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
         case VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT: {
            /* rk3588gpu-win：两种查询都是一个 64 位报告：图元生成、网格图元生成。
             * 后者含被剔除的图元（口径见 csf/panvk_vX_cmd_mesh.c）。 */
            if (write_results)
               cpu_write_query_result(dst, 0, flags, src[0].value);
            break;
         }
         case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT: {
            /* rk3588gpu-win：两个报告都是结果：写进缓冲的图元数、需要的
             * 图元数，按这个次序写进应用的缓冲。 */
            if (write_results) {
               for (uint32_t j = 0; j < pool->reports_per_query; j++)
                  cpu_write_query_result(dst, j, flags, src[j].value);
            }
            break;
         }
         case VK_QUERY_TYPE_PIPELINE_STATISTICS: {
            /* rk3588gpu-win：每个启用的计数器一个结果，按启用位的次序紧排。 */
            if (write_results) {
               for (uint32_t j = 0; j < pool->reports_per_query; j++)
                  cpu_write_query_result(dst, j, flags, src[j].value);
            }
            break;
         }
         case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR:
         case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_SIZE_KHR:
         case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_BOTTOM_LEVEL_POINTERS_KHR:
         case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SIZE_KHR:
         /* 微贴图的两种属性查询同样一条结果一个报告（panvk_query_is_micromap-
          * property），结果由 vkCmdWriteMicromapsPropertiesEXT 搬入。 */
         case VK_QUERY_TYPE_MICROMAP_COMPACTED_SIZE_EXT:
         case VK_QUERY_TYPE_MICROMAP_SERIALIZATION_SIZE_EXT: {
            /* 加速结构与微贴图的属性查询：一个报告就是一个结果，照图元生成查询的
             * 写法。 */
            if (write_results)
               cpu_write_query_result(dst, 0, flags, src[0].value);
            break;
         }
#endif
#if defined(_WIN32)
         case VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR: {
            /* rk3588gpu-win：结果状态查询没有结果值，只有 WITH_STATUS
             * 要的状态（VUID-vkGetQueryPoolResults-queryType-09442 要求带这一位），
             * 写在 0 号槽。报告存带符号的 64 位值（低 32 位是 VkQueryResultStatusKHR
             * 的位模式，高位是符号扩展，见文件末尾的写入入口）；这里按有符号 32 位
             * 扩展一次：32 位读取取低字、64 位读取取整字，ERROR 在两种宽度下都是 -1。
             *
             * 状态与可用位同类：规范（queries.adoc 的 vkGetQueryPoolResults）写
             * "results for all queries ... are copied to pData, along with an extra
             * status value ... A value of zero indicates that the results are not
             * yet available"，因此不可用的查询也写状态，值为 NOT_READY（0），带不
             * 带 PARTIAL 都一样。这一类没有结果值，状态在 0 号槽，与上游 RADV、ANV
             * 相同。 */
            if (write_results || (flags & VK_QUERY_RESULT_WITH_STATUS_BIT_KHR)) {
               const int32_t status =
                  available ? (int32_t)(uint32_t)src[0].value : 0;

               cpu_write_query_result(dst, 0, flags, (uint64_t)(int64_t)status);
            }
            break;
         }
         case VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR: {
            /* rk3588gpu-win：启用的反馈值按位从低到高写在结果的前
             * feedback_count 个槽；池子里的报告已按同一次序紧排（见文件末尾的写入
             * 入口），因此逐个照搬。不可用的查询没有最终值：带 PARTIAL 时写 0，不带
             * 时不写反馈值。
             *
             * 带 WITH_STATUS 时状态接在反馈值之后，即第 feedback_count 个槽；不可用
             * 的查询也写，值为 NOT_READY（0），理由同上一类查询。规范写的是状态
             * "written directly after the results of each query"
             * [参考: ext-src/vulkan-docs/chapters/queries.adoc:1356-1360]，因此不带
             * PARTIAL、反馈值没有写时状态仍在第 feedback_count 个槽，各条查询按
             * stride 定位、互不错位。这一点符合规范，但与上游 RADV、ANV 不同：它们
             * 在不写结果时把状态写在 0 号槽
             * [参考: ext-src/mesa-main/src/amd/vulkan/radv_query.c:2328-2349、
             * ext-src/mesa-main/src/intel/vulkan/genX_query.c:1002-1028]。
             * 状态按有符号 32 位扩展一次：32 位读取取低字、64 位读取符号扩展。 */
            if (write_results) {
               for (uint32_t j = 0; j < pool->feedback_count; j++)
                  cpu_write_query_result(dst, j, flags,
                                         available ? src[j].value : 0);
            }

            if (flags & VK_QUERY_RESULT_WITH_STATUS_BIT_KHR) {
               int32_t query_status = 0;

               if (available) {
                  panvk_priv_mem_readback(
                     pool->status_mem, panvk_query_status_offset(pool, query),
                     struct panvk_query_report, stored) {
                     query_status = (int32_t)(uint32_t)stored->value;
                  }
               }

               cpu_write_query_result(dst, pool->feedback_count, flags,
                                      (uint64_t)(int64_t)query_status);
            }
            break;
         }
#endif
         default:
            UNREACHABLE("Unsupported query type");
         }
      }

      if (!write_results)
         status = VK_NOT_READY;

      if (flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) {
         /* rk3588gpu-win：可用位紧接全部结果值之后：有多个结果的查询（流
          * 输出、管线统计、编码反馈）在第 panvk_query_result_count 个槽，其余查询
          * 在 1 号槽。编码反馈查询的结果值是启用的反馈值（可以是 0 个）。 */
         cpu_write_query_result(dst, panvk_query_result_count(pool), flags,
                                available);
      }
   }

   return status;
}

#if defined(_WIN32)

/* rk3588gpu-win：视频队列上结果状态查询的写入与复位。
 *
 * 存储与遮挡查询同款：pool->mem 里一条结果一个 64 位报告，pool->available_mem
 * 里一个可用标志。报告存带符号的 VkQueryResultStatusKHR：低 32 位是它的位模式，
 * 高位是符号扩展（ERROR 是 -1，报告因此是 0xFFFFFFFFFFFFFFFF；COMPLETE 是 1）。
 * 这样 32 位读取取低字、64 位读取取整字都是同一个带符号值，3D 队列上按报告与可用
 * 标志搬字的结果拷贝也按同一份取（panvk_vX_cmd_query.c 的 copy_result_batch），
 * 主机读取再按有符号 32 位扩展一次（结果不变）。
 *
 * 写入者是视频队列的工作线程（panvk_video_queue.c 按记录解释）：
 *   1. 先写报告并 flush（panvk_priv_mem 的写辅助；报告在 WB 映射里）；
 *   2. 再以带 release 语义的原子写置可用标志（video_query_mark_available）。
 * 主机读取在另一个线程上：先以带 acquire 语义的 p_atomic_read 读可用标志
 * （panvk_query_is_available），再读报告。工作线程写报告与写标志都是普通写时，
 * ARM64 可以把两者重排，读者看到标志时报告可能还是旧值；release 与 acquire 成对，
 * 保证读者看到非 0 标志时报告已是最终值。3D 队列上读结果的着色器先读可用标志、再读
 * 报告（panvk_vX_cmd_query.c 的 copy_result_batch），它在工作线程信号段完成之后
 * 才运行，同样看到最终值。
 *
 * 编码反馈查询走同一个入口家族——query_video_store_encode
 * 写启用的反馈报告（位序）、结果状态报告（status_mem）与可用标志，次序同上；池子
 * 的存储排布见 panvk_query_pool.h。
 *
 * 三个入口只由按架构的这一份实现，工作线程按设备的架构经 panvk_arch_dispatch
 * 调用（写法与 panvk_video_gpu.c 调 create_gpu_queue 相同）。 */

/* 每类拒绝在进程里第一次出现时写全文，此后只计数。 */
enum panvk_video_query_reason {
   PANVK_VIDEO_QUERY_REASON_NULL = 0,
   PANVK_VIDEO_QUERY_REASON_TYPE,
   PANVK_VIDEO_QUERY_REASON_RANGE,
   PANVK_VIDEO_QUERY_REASON_COUNT,
};

static uint32_t video_query_reason_count[PANVK_VIDEO_QUERY_REASON_COUNT];

static bool
video_query_reason_first(enum panvk_video_query_reason reason)
{
   return p_atomic_inc_return(&video_query_reason_count[reason]) == 1;
}

/* 取出池子并核请求的范围。失败时写一行（对象、字段与取值）并回 NULL。
 * encode_feedback_ok 为真时受理编码反馈查询（编码一侧的写入入口），否则只受理
 * 结果状态查询。 */
static struct panvk_query_pool *
video_query_pool_check(VkQueryPool queryPool, uint32_t first_query,
                       uint32_t query_count, bool encode_feedback_ok)
{
   if (queryPool == VK_NULL_HANDLE) {
      if (video_query_reason_first(PANVK_VIDEO_QUERY_REASON_NULL))
         mesa_logw("panvk: video query: queryPool is VK_NULL_HANDLE "
                   "(firstQuery %u, queryCount %u); nothing is written",
                   first_query, query_count);
      return NULL;
   }

   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   if (pool->vk.query_type != VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR &&
       !(encode_feedback_ok &&
         pool->vk.query_type == VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR)) {
      if (video_query_reason_first(PANVK_VIDEO_QUERY_REASON_TYPE))
         mesa_logw("panvk: video query pool %p: query type %d is neither "
                   "VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR%s; the video queue "
                   "writes no result for it (firstQuery %u, queryCount %u)",
                   (const void *)pool, (int)pool->vk.query_type,
                   encode_feedback_ok
                      ? " nor VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR"
                      : "",
                   first_query, query_count);
      return NULL;
   }

   if (first_query >= pool->vk.query_count ||
       query_count > pool->vk.query_count - first_query) {
      if (video_query_reason_first(PANVK_VIDEO_QUERY_REASON_RANGE))
         mesa_logw("panvk: video query pool %p: the range (%u, %u) is outside "
                   "the pool's %u queries; nothing is written",
                   (const void *)pool, first_query, query_count,
                   pool->vk.query_count);
      return NULL;
   }

   return pool;
}

/* 置一条查询的可用标志（报告已经写完并 flush）。
 *
 * 标志用 p_atomic_set 写：Windows 上 mesa 以 clang-cl 编译，走 u_atomic.h 的 GCC
 * 内建一支（meson 探测到 USE_GCC_ATOMIC_BUILTINS），p_atomic_set 是 __ATOMIC_RELEASE
 * 的存储，
 * 与读端 p_atomic_read 的 __ATOMIC_ACQUIRE 成对：标志之前的报告写入不会排到标志
 * 之后。PAN_ARCH >= 10 的标志是同步对象：先写 error，再以 release 写 seqno（读端只看
 * seqno）。 */
static void
video_query_mark_available(struct panvk_query_pool *pool, uint32_t query)
{
   panvk_priv_mem_write(pool->available_mem,
                        panvk_query_available_offset(pool, query),
                        struct panvk_query_available_obj, available) {
#if PAN_ARCH >= 10
      available->sync_obj.error = 0;
      p_atomic_set(&available->sync_obj.seqno, 1);
#else
      p_atomic_set(&available->value, 1);
#endif
   }
}

/* 写一条结果的状态：报告在前，可用标志在后。query 已在范围内。
 * status 是 VkQueryResultStatusKHR 的有符号取值（ERROR 是 -1）。回 0 写了，
 * -1 拒绝（原因已写）。 */
int
panvk_per_arch(query_video_store)(VkQueryPool queryPool, uint32_t query,
                                  int32_t status)
{
   struct panvk_query_pool *pool =
      video_query_pool_check(queryPool, query, 1, false);

   if (pool == NULL)
      return -1;

   panvk_priv_mem_write(pool->mem, panvk_query_offset(pool, query),
                        struct panvk_query_report, report) {
      report->value = (uint64_t)(int64_t)status;
   }

   /* 报告写完并 flush 之后才置可用标志（次序见上面的说明） */
   video_query_mark_available(pool, query);

   return 0;
}

/* 编码一侧的写入入口：结果状态查询写一条状态报告；编码反馈查询按池子的
 * feedback_flags 写反馈报告（次序按位从低到高），再写状态与可用标志。四项取自
 * 换算块的头（panvk_video_encode_feedback），不在查询池一侧另算。
 *
 * 状态不是 COMPLETE 时反馈报告写 0：规范对失败一帧的其余值未定义（queries.adoc 的
 * "If the result status of a video encode feedback query is negative, then the
 * results of all enabled video encode feedback values will be undefined"），写 0
 * 便于诊断，也不让上一次的取值留在池子里。 */
int
panvk_per_arch(query_video_store_encode)(VkQueryPool queryPool, uint32_t query,
                                         int32_t status, uint32_t offset,
                                         uint32_t bytes,
                                         uint32_t override_bits)
{
   struct panvk_query_pool *pool =
      video_query_pool_check(queryPool, query, 1, true);

   if (pool == NULL)
      return -1;

   if (pool->vk.query_type == VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR) {
      const bool complete = status == (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR;

      if (pool->feedback_count != 0) {
         uint32_t slot = 0;

         panvk_priv_mem_write_array(pool->mem, panvk_query_offset(pool, query),
                                    struct panvk_query_report,
                                    pool->feedback_count, reports) {
            for (uint32_t bit = 0; bit < ARRAY_SIZE(encode_feedback_bits); bit++) {
               const VkVideoEncodeFeedbackFlagBitsKHR flag =
                  encode_feedback_bits[bit];

               if ((pool->feedback_flags & flag) == 0)
                  continue;

               reports[slot].value =
                  complete ? encode_feedback_value(flag, offset, bytes,
                                                   override_bits)
                           : 0u;
               slot++;
            }
         }
      }

      /* 状态报告写完并 flush 之后才置可用标志 */
      panvk_priv_mem_write(pool->status_mem,
                           panvk_query_status_offset(pool, query),
                           struct panvk_query_report, report) {
         report->value = (uint64_t)(int64_t)status;
      }
   } else {
      /* 结果状态查询：一个报告就是状态（与 query_video_store 同一布局） */
      panvk_priv_mem_write(pool->mem, panvk_query_offset(pool, query),
                           struct panvk_query_report, report) {
         report->value = (uint64_t)(int64_t)status;
      }
   }

   video_query_mark_available(pool, query);

   return 0;
}

/* 清请求范围内的可用标志（视频队列上的 RESET_QUERY 记录）。报告不变：不可用的
 * 查询不读报告（主机读取按可用标志取，见 GetQueryPoolResults）。回 0 清了，
 * -1 拒绝（原因已写）。 */
int
panvk_per_arch(query_video_reset)(VkQueryPool queryPool, uint32_t first_query,
                                  uint32_t query_count)
{
   struct panvk_query_pool *pool =
      video_query_pool_check(queryPool, first_query, query_count, true);

   if (pool == NULL)
      return -1;

   reset_query_pool(pool, first_query, query_count);

   return 0;
}

#endif /* _WIN32 */
