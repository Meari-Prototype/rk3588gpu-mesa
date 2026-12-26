/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2024 Arm Ltd.
 *
 * Derived from tu_cmd_buffer.c which is:
 * Copyright © 2016 Red Hat.
 * Copyright © 2016 Bas Nieuwenhuizen
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include "genxml/gen_macros.h"

#include "panvk_buffer.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_meta.h"
#include "panvk_cmd_precomp.h"
#include "panvk_cmd_push_constant.h"
#include "panvk_cmd_query_ts.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_instr.h"
#include "panvk_macros.h"
#include "panvk_meta.h"
#include "panvk_physical_device.h"
#include "panvk_query_pool.h"
#include "panvk_tls_layout.h"
#include "panvk_tracepoints.h"

#include "pan_desc.h"
#include "pan_encoder.h"
#include "pan_props.h"

#include "util/log.h"

#if PAN_ARCH == 10
/* WLS 环的分配回调。仅 v10 经 panvk_wls_alloc_for_subqueue() 复用 WLS 环；
 * 其他架构每次派发直接分配，不使用这个回调，因此不定义，以免产生未使用函数的警告。 */
struct panvk_wls_alloc_ctx {
   struct panvk_cmd_buffer *cmdbuf;
   struct panvk_pool *tls_pool;
};

static uint64_t
panvk_alloc_wls(void *data, uint64_t size)
{
   struct panvk_wls_alloc_ctx *ctx = data;
   return panvk_cmd_alloc_from_pool(
      ctx->cmdbuf, ctx->tls_pool,
      (struct panvk_pool_alloc_info){.size = size, .alignment = 4096}).gpu;
}
#endif

#include "util/u_atomic.h"
/* 推送常量的散列用 xxhash。它在 mesa 里只有头文件，用法照 util/hash_table.c：
 * 先定义 XXH_INLINE_ALL，把实现展开在本编译单元里 */
#define XXH_INLINE_ALL
#include "util/xxhash.h"

/* rk3588gpu-win：RK_VK_TESS_DIAG 打开时写一行这块 WLS 的地址区间、每工作组字节数、
 * 每核实例数与各核分区，供与内核驱动日志里的页错误地址对照（换算见
 * panvk_tls_layout.h 的 panvk_wls_locate）。TLS 一侧同样的行在 emit_tls 的
 * tls_diag（csf/panvk_vX_cmd_buffer.c）。前 16 次与之后每 1024 次写一行。
 *
 * 报的区间是**实际交出的那块**（block_bytes；复用环里的旧槽时比本次要的大），本次
 * 要的字节数也一并写出：页错误地址落在「实际块内、本次要的区间之外」时只有后一个数
 * 解释得通。 */
static void
wls_diag(const struct panvk_cmd_buffer *cmdbuf,
         const struct pan_kmod_dev_props *props, uint64_t base,
         uint64_t block_bytes, uint64_t request_bytes, uint32_t wls_size,
         uint32_t instances, unsigned core_id_range)
{
   static unsigned counter;
   unsigned n = p_atomic_inc_return(&counter);

   /* RK_VK_TLS_DIAG_ALL=1 时不采样：页错误落在第 16 次之后就没法按地址回查 */
   if (!panvk_tls_env()->diag_all && n > 16 && (n % 1024) != 0)
      return;

   /* 每个有核的核号一段：固定上界的缓冲（不用 VLA，MSVC cl 编不过），核数超过上界
    * 时断言；真的写满时补省略标记，不静默截断 */
   const uint64_t present = props->shader_present;
   char regions[PANVK_DIAG_MAX_CORES * PANVK_DIAG_REGION_CHARS + 8];
   size_t len = 0;
   unsigned cores = util_bitcount64(present);

   assert(cores <= PANVK_DIAG_MAX_CORES);
   (void)cores;
   uint64_t mask = present;
   bool truncated = false;

   regions[0] = '\0';
   while (mask) {
      unsigned core = u_bit_scan64(&mask);
      uint64_t start, end;

      panvk_wls_core_region(base, wls_size, instances, core, &start, &end);
      int w = snprintf(regions + len, sizeof(regions) - len,
                       "%score %u [0x%" PRIx64 ", 0x%" PRIx64 ")",
                       len ? ", " : "", core, start, end);
      if (w < 0)
         break;
      if ((size_t)w >= sizeof(regions) - len) {
         truncated = true;
         break;
      }
      len += (size_t)w;
   }

   if (truncated)
      snprintf(regions + len, sizeof(regions) - len, ", ...");

   mesa_logi("panvk: WLS diag: dispatch %p shared WLS [0x%" PRIx64
             ", 0x%" PRIx64 ") %" PRIu64 " bytes (this dispatch asked for %"
             PRIu64 "); %u bytes per workgroup, %u instances per core "
             "(encoded as %u), core_id_range %u, shader_present 0x%" PRIx64
             "; %s (#%u)",
             (void *)cmdbuf, base, base + block_bytes, block_bytes,
             request_bytes, panvk_wls_adjusted_size(wls_size), instances,
             panvk_wls_encoded_instances(instances), core_id_range, present,
             regions, n);
}

#include <vulkan/vulkan_core.h>

static VkResult
prepare_driver_set(struct panvk_cmd_buffer *cmdbuf)
{
   struct panvk_shader_desc_state *cs_desc_state =
      &cmdbuf->state.compute.cs.desc;

   if (!compute_state_dirty(cmdbuf, CS) &&
       !compute_state_dirty(cmdbuf, DESC_STATE))
      return VK_SUCCESS;

   const struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.compute.desc_state;
   const struct panvk_shader_variant *cs =
      panvk_shader_only_variant(cmdbuf->state.compute.shader);
   uint32_t desc_count = cs->desc_info.dyn_bufs.count + 1;
   struct pan_ptr driver_set = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, desc_count * PANVK_DESCRIPTOR_SIZE, PANVK_DESCRIPTOR_SIZE);
   struct panvk_opaque_desc *descs = driver_set.cpu;

   if (!driver_set.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   /* Dummy sampler always comes first. */
   pan_cast_and_pack(&descs[0], SAMPLER, cfg) {
      cfg.clamp_integer_array_indices = false;
   }

   panvk_per_arch(cmd_fill_dyn_bufs)(desc_state, cs,
                                     (struct mali_buffer_packed *)(&descs[1]));

   cs_desc_state->driver_set.dev_addr = driver_set.gpu;
   cs_desc_state->driver_set.size = desc_count * PANVK_DESCRIPTOR_SIZE;
   compute_state_set_dirty(cmdbuf, DESC_STATE);
   return VK_SUCCESS;
}

uint64_t
panvk_per_arch(cmd_dispatch_prepare_tls)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader_variant *cs,
   const struct pan_compute_dim *dim, bool indirect, bool reuse_wls)
{
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(cmdbuf->vk.base.device->physical);

   struct pan_ptr tsd = panvk_cmd_alloc_desc(cmdbuf, LOCAL_STORAGE);
   if (!tsd.gpu)
      return tsd.gpu;

   struct pan_tls_info tlsinfo = {
      .tls.size = cs->info.tls_size,
      .wls.size = cs->info.wls_size,
   };

   if (tlsinfo.wls.size) {
      unsigned core_id_range;
      pan_query_core_count(&phys_dev->kmod.dev->props, &core_id_range);

      tlsinfo.wls.instances = pan_calc_wls_instances(
         &cs->cs.local_size, &phys_dev->kmod.dev->props, indirect ? NULL : dim);

      /* rk3588gpu-win：整块按 64 位算，与描述符给硬件排的布局同口径。
       *
       * 每工作组的字节数取 pan_wls_adjust_size（pan_emit_tls 写进 WLS Size Scale
       * 的正是它的 log2，硬件按 1 << (scale - 1) 得回它），实例数按 WLS Instances
       * 字段（log2）能表达的一档。libpanfrost 的 pan_calc_total_wls_size 是 unsigned
       * 相乘，乘积超过 4 GiB 时截断，截断后的块装不下按描述符排出的布局，末尾的
       * 核号整个落在块外；本板 32 KiB 共享内存 × 16 个实例 × 19 个核号是 9.5 MiB，
       * 碰不到这一支，但共享内存来自着色器，一处只抬了描述符就是一次页错误加
       * 设备丢失 */
      const uint32_t wg_bytes = pan_wls_adjust_size(tlsinfo.wls.size);
      const uint32_t wg_instances =
         panvk_wls_encoded_instances(tlsinfo.wls.instances);
      const uint64_t wls_total_size = (uint64_t)wg_bytes *
                                      (uint64_t)tlsinfo.wls.instances *
                                      (uint64_t)core_id_range;

      /* 描述符口径的布局字节数（编码后的每工作组字节数 × 2^log2 实例数 × 核号范围）：
       * 覆盖核对与拒绝行的「需要」都用它，与「实际交出的块」分开两个数 */
      const uint64_t layout_bytes = panvk_wls_layout_bytes(
         wg_bytes, wg_instances, core_id_range);

#if PAN_ARCH == 10
      /* rk3588gpu-win：按迭代器计分板的格数轮转复用 WLS，安全性的论证见
       * panvk_wls_ring_pick()。每次派发各分一块时，本板一次 32 KiB 共享内存
       * 的矩阵乘法派发就要 32 KiB × 16 个实例 × 19 个核号 = 9.5 MiB，
       * llama.cpp 一张计算图约 200 次，命令缓冲重置前全部占着 GPU VA。
       * v11 及以后由 NEXT_SB_ENTRY 指令选格，它的等待规律没有核实，
       * 仍走每次派发各分一块。
       *
       * dim 是应用的整个网格（panvk_dispatch_wls_dim）：槽里的大小只增不减，问的
       * 大小一变就要换块，换下来的旧块留到命令缓冲重置。拆片时按长方体算会让同一个
       * 派发的每个长方体各要一个大小，一张图因此多换几十块。 */
      struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
      struct panvk_wls_ring *ring = &cmdbuf->state.wls_ring;
      struct panvk_wls_alloc_ctx alloc_ctx = {cmdbuf, &cmdbuf->tls_pool};

      /* panvk_wls_subqueue_uses_ring()（panvk_va_budget.h）按编号 2 识别计算
       * 子队列。该头文件供主机单测使用，不包含 csf/panvk_queue.h。
       * 当两处编号不一致时，计算派发不再复用环，其他子队列的派发可能进入环。
       * 因此，在这里用编译期断言保证两处编号一致。 */
      STATIC_ASSERT(PANVK_SUBQUEUE_COMPUTE == 2);
      uint64_t wls_block_bytes = 0;

      tlsinfo.wls.ptr = panvk_wls_alloc_for_subqueue(
         ring, dev->csf.sb.iter_count,
         reuse_wls ? PANVK_SUBQUEUE_COMPUTE : PANVK_SUBQUEUE_VERTEX_TILER,
         wls_total_size, panvk_alloc_wls, &alloc_ctx, &wls_block_bytes);
      if (!tlsinfo.wls.ptr)
         return 0;

      /* 交出的块与描述符口径的布局比一次：环复用交回的是旧槽，可能比本次要的大，
       * 也可能（槽里记的数与实际分配不一致时）比它小。比的是实际块字节数，不是
       * 本次要的字节数——后者与布局出自同一个公式，恒成立（TLS 一侧同样按实际 BO
       * 大小比，见 get_shared_tls）。覆盖不了就不发作业 */
      if (!panvk_wls_layout_covers(wls_block_bytes, wg_bytes, wg_instances,
                                   core_id_range)) {
         static unsigned reported;

         if (p_atomic_inc_return(&reported) == 1) {
            char line[PANVK_REFUSAL_LINE_MAX];

            panvk_wls_format_refusal(line, sizeof(line), tlsinfo.wls.size,
                                     wg_instances, core_id_range,
                                     layout_bytes, wls_block_bytes);
            mesa_loge("%s", line);
         }

         vk_command_buffer_set_error(&cmdbuf->vk,
                                     VK_ERROR_OUT_OF_DEVICE_MEMORY);
         return 0;
      }

      if (panvk_tls_env()->tess_diag)
         wls_diag(cmdbuf, &phys_dev->kmod.dev->props, tlsinfo.wls.ptr,
                  wls_block_bytes, wls_total_size, tlsinfo.wls.size,
                  tlsinfo.wls.instances, core_id_range);
#else
      /* TODO: Reuse WLS allocation for all dispatch commands in the command
       * buffer, similar to what we do for TLS in draw. As WLS size (and
       * instance count) might differ significantly between dispatch commands,
       * rather than track a single maximum size, we might want to consider
       * multiple allocations for different size buckets. */
      tlsinfo.wls.ptr =
         panvk_cmd_alloc_dev_mem(cmdbuf, tls, wls_total_size, 4096).gpu;
      if (!tlsinfo.wls.ptr)
         return 0;

      /* 与 v10 分支同口径：拿这块**实际交出**的字节数（panvk_cmd_alloc_dev_mem 按请求
       * 分配，池里的子分配不小于请求，取请求字节数是保守的下界）与描述符口径的布局比，
       * 不比「本次要的字节数」——后者与布局出自同一个公式，恒成立 */
      if (!panvk_wls_layout_covers(wls_total_size, wg_bytes, wg_instances,
                                   core_id_range)) {
         static unsigned reported;

         if (p_atomic_inc_return(&reported) == 1) {
            char line[PANVK_REFUSAL_LINE_MAX];

            panvk_wls_format_refusal(line, sizeof(line), tlsinfo.wls.size,
                                     wg_instances, core_id_range, layout_bytes,
                                     wls_total_size);
            mesa_loge("%s", line);
         }

         vk_command_buffer_set_error(&cmdbuf->vk,
                                     VK_ERROR_OUT_OF_DEVICE_MEMORY);
         return 0;
      }

      if (panvk_tls_env()->tess_diag)
         wls_diag(cmdbuf, &phys_dev->kmod.dev->props, tlsinfo.wls.ptr,
                  wls_total_size, wls_total_size, tlsinfo.wls.size,
                  tlsinfo.wls.instances, core_id_range);
#endif
   }

   cmdbuf->state.tls.info.tls.size =
      MAX2(cs->info.tls_size, cmdbuf->state.tls.info.tls.size);

   if (!cmdbuf->state.tls.desc.gpu) {
      cmdbuf->state.tls.desc = panvk_cmd_alloc_desc(cmdbuf, LOCAL_STORAGE);
      if (!cmdbuf->state.tls.desc.gpu)
         return 0;
   }

   GENX(pan_emit_tls)(&tlsinfo, tsd.cpu);

   return tsd.gpu;
}

/* rk3588gpu-win：计算调用统计。直接与间接派发都用 libpan 的
 * panlib_increment_cs_invocations 在 GPU 上算"工作组数的积 × 每组线程数"并累加：
 * 间接派发把应用的间接缓冲给内核，直接派发把工作组数按输入装配统计的直接绘制的
 * 同法写进命令缓冲内存的三个字（panvk_vX_cmd_draw.c 的 update_ia_stats_query），
 * 内核从那里读。两种派发走同一个内核，与图形侧的计数器同一个机制
 *
 *
 * 计数写在顶点/分块命令流上：这条查询的清零、可用位与复制都在那条流上，同一个
 * 子队列保证先后。派发本身在计算子队列上执行，两个子队列的先后不影响求和。
 * 内核经 dispatch_precomp 发射，它自己补这条流上前面计算之间的屏障、把图形状态
 * 置脏并记未同步标志（panvk_vX_cmd_precomp.c），End 的等待链因此等到计数内核
 * 本身。
 *
 * rk3588gpu-win：addr 由 panvk_dispatch_plan_get 给出，调用方保证非 0。
 * 计数只用每组线程数与工作组数，不用着色器的代码，空着色器也照样计。
 */
static void
update_cs_stats_query(struct panvk_cmd_buffer *cmdbuf,
                      const struct panvk_dispatch_info *info,
                      const struct panvk_shader_variant *cs, uint64_t addr)
{
   const uint32_t local_threads = panvk_pipeline_stat_cs_local_threads(
      cs->cs.local_size.x, cs->cs.local_size.y, cs->cs.local_size.z);
   /* rk3588gpu-win：只含 COMPUTE_SHADER_INVOCATIONS_BIT 的统计查询池，计数内核也
    * 发在计算子队列上，与派发同一条流；其余统计查询仍发在顶点/分块流上。 */
   const bool stats_on_compute = panvk_stats_query_is_compute_only(
      cmdbuf->state.pipeline_stats.flags);
   if (!stats_on_compute)
      panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                             PANVK_SUBQUEUE_VERTEX_TILER);
   struct panvk_precomp_ctx precomp =
      stats_on_compute ? panvk_per_arch(precomp_cs)(cmdbuf)
                       : panvk_per_arch(precomp_vt)(cmdbuf);

   if (info->indirect.buffer_dev_addr) {
      panlib_increment_cs_invocations(&precomp, panlib_1d(1),
                                      PANLIB_BARRIER_NONE,
                                      info->indirect.buffer_dev_addr, addr,
                                      local_threads);
      return;
   }

   /* 直接派发：工作组数在 CPU 上。计数内核按"前三个字是工作组数 x、y、z"读
    * （statistics.cl 的 panlib_increment_cs_invocations），写三个字即可。 */
   struct pan_ptr grid =
      panvk_cmd_alloc_dev_mem(cmdbuf, desc, 3 * sizeof(uint32_t), 4);
   if (!grid.gpu)
      return;

   uint32_t *words = grid.cpu;
   words[0] = info->direct.wg_count.x;
   words[1] = info->direct.wg_count.y;
   words[2] = info->direct.wg_count.z;

   panlib_increment_cs_invocations(&precomp, panlib_1d(1),
                                   PANLIB_BARRIER_NONE, grid.gpu, addr,
                                   local_threads);
}

/* rk3588gpu-win：录一条 RUN_COMPUTE。拆片时一次应用的派发会按长方体调这个函数多次，因此
 * 它只管"发这一条"：计算调用统计与要不要拆的判断在 cmd_dispatch 里各做一次。 */
static void
cmd_dispatch_job(struct panvk_cmd_buffer *cmdbuf,
                 const struct panvk_dispatch_info *info)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_COMPUTE);
   const struct panvk_shader_variant *cs =
      panvk_shader_only_variant(cmdbuf->state.compute.shader);
   VkResult result;

   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(cmdbuf->vk.base.device->physical);
   struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.compute.desc_state;
   struct panvk_shader_desc_state *cs_desc_state =
      &cmdbuf->state.compute.cs.desc;
   const struct cs_tracing_ctx *tracing_ctx =
      &cmdbuf->state.cs[PANVK_SUBQUEUE_COMPUTE].tracing;

   /* 拆片时是长方体的尺寸：JOB_SIZE 与分给并行作业的工作组数都按它算。不拆时是
    * 应用的组数，逐条不变 */
   const struct pan_compute_dim dim = panvk_dispatch_job_dim(info);
   /* WLS 的实例数按应用的整个网格算，不按长方体：拆与不拆问的是同一个大小，
    * 复用环的槽因此不会因为拆片反复换块（见 panvk_dispatch_wls_dim） */
   const struct pan_compute_dim wls_dim = panvk_dispatch_wls_dim(info);
   bool indirect = info->indirect.buffer_dev_addr != 0;

   uint64_t tsd = panvk_per_arch(cmd_dispatch_prepare_tls)(cmdbuf, cs, &wls_dim,
                                                           indirect, true);
   if (!tsd)
      return;

   /* Only used for indirect dispatch */
   unsigned wg_per_task = 0;
   if (indirect)
      wg_per_task = pan_calc_workgroups_per_task(&cs->cs.local_size,
                                                 &phys_dev->kmod.dev->props);

   if (compute_state_dirty(cmdbuf, DESC_STATE) ||
       compute_state_dirty(cmdbuf, CS)) {
      result = panvk_per_arch(cmd_prepare_push_descs)(
         cmdbuf, desc_state, cs->desc_info.used_set_mask);
      if (result != VK_SUCCESS)
         return;
   }

   panvk_per_arch(cmd_prepare_dispatch_sysvals)(cmdbuf, info);

   result = prepare_driver_set(cmdbuf);
   if (result != VK_SUCCESS)
      return;

   result = panvk_per_arch(cmd_prepare_push_uniforms)(cmdbuf, cs, 1);
   if (result != VK_SUCCESS)
      return;

   if (compute_state_dirty(cmdbuf, CS) ||
       compute_state_dirty(cmdbuf, DESC_STATE)) {
      result = panvk_per_arch(cmd_prepare_shader_res_table)(
         cmdbuf, desc_state, cs, cs_desc_state, 1);
      if (result != VK_SUCCESS)
         return;
   }

   struct cs_builder *b = panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_COMPUTE);

   /* Copy the global TLS pointer to the per-job TSD. */
   if (cs->info.tls_size) {
      cs_move64_to(b, cs_scratch_reg64(b, 0), cmdbuf->state.tls.desc.gpu);
      cs_load64_to(b, cs_scratch_reg64(b, 2), cs_scratch_reg64(b, 0), 8);
      cs_move64_to(b, cs_scratch_reg64(b, 0), tsd);
      cs_store64(b, cs_scratch_reg64(b, 2), cs_scratch_reg64(b, 0), 8);
      cs_flush_stores(b);
   }

   cs_update_compute_ctx(b) {
      if (compute_state_dirty(cmdbuf, CS) ||
          compute_state_dirty(cmdbuf, DESC_STATE))
         cs_move64_to(b, cs_sr_reg64(b, COMPUTE, SRT_0),
                      cs_desc_state->res_table);

      if (compute_state_dirty(cmdbuf, PUSH_UNIFORMS)) {
         uint64_t fau_ptr = cmdbuf->state.compute.push_uniforms |
                            ((uint64_t)cs->fau.total_count << 56);
         cs_move64_to(b, cs_sr_reg64(b, COMPUTE, FAU_0), fau_ptr);
      }

      if (compute_state_dirty(cmdbuf, CS))
         cs_move64_to(b, cs_sr_reg64(b, COMPUTE, SPD_0),
                      panvk_priv_mem_dev_addr(cs->spd));

      cs_move64_to(b, cs_sr_reg64(b, COMPUTE, TSD_0), tsd);

      /* Global attribute offset */
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, GLOBAL_ATTRIBUTE_OFFSET),
                   0);

      struct mali_compute_size_workgroup_packed wg_size;
      pan_pack(&wg_size, COMPUTE_SIZE_WORKGROUP, cfg) {
         cfg.workgroup_size_x = cs->cs.local_size.x;
         cfg.workgroup_size_y = cs->cs.local_size.y;
         cfg.workgroup_size_z = cs->cs.local_size.z;
         cfg.allow_merging_workgroups = false;
      }
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, WG_SIZE),
                   wg_size.opaque[0]);

      /* global_id and wg_id in NIR are expected to have base_workgroup_id added.
       * Because job offset doesn't apply to wg_id on Mali, we set this to 0.
       * XXX: We could teach nir_lower_system_values how to handle Mali weird
       * case. */
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_OFFSET_X), 0);
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_OFFSET_Y), 0);
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_OFFSET_Z), 0);

      if (indirect) {
         /* Load parameters from indirect buffer and update workgroup count
          * registers and sysvals */
         cs_move64_to(b, cs_scratch_reg64(b, 0),
                      info->indirect.buffer_dev_addr);
         cs_load_to(b, cs_sr_reg_tuple(b, COMPUTE, JOB_SIZE_X, 3),
                    cs_scratch_reg64(b, 0), BITFIELD_MASK(3), 0);
         cs_move64_to(b, cs_scratch_reg64(b, 0),
                      cmdbuf->state.compute.push_uniforms);

         if (shader_uses_sysval(cs, compute, num_work_groups.x)) {
            cs_store32(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_X),
                       cs_scratch_reg64(b, 0),
                       shader_remapped_sysval_offset(
                          cs, sysval_offset(compute, num_work_groups.x)));
         }

         if (shader_uses_sysval(cs, compute, num_work_groups.y)) {
            cs_store32(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Y),
                       cs_scratch_reg64(b, 0),
                       shader_remapped_sysval_offset(
                          cs, sysval_offset(compute, num_work_groups.y)));
         }

         if (shader_uses_sysval(cs, compute, num_work_groups.z)) {
            cs_store32(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Z),
                       cs_scratch_reg64(b, 0),
                       shader_remapped_sysval_offset(
                          cs, sysval_offset(compute, num_work_groups.z)));
         }

         cs_flush_stores(b);
      } else {
         cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_X), dim.x);
         cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Y), dim.y);
         cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Z), dim.z);
      }
   }

   cs_next_iter_sb(cmdbuf, PANVK_SUBQUEUE_COMPUTE,
                   cs_scratch_reg_tuple(b, 0, 2));

   /* 计算作业受条件渲染控制；同步、等待与计分板的发与等留在包装之外（被跳过的
    * 作业对应的计分板槽为空，立即完成）。16、14 号暂存寄存器在发作业之前刚被计算
    * 状态写过，此后到同步之前不再使用。光追借道这里落地时调用处把状态上的
    * suppressed 置真，包装因此不录指令（三条 vkCmdTraceRays* 不受条件渲染控制）。 */
   panvk_cond_render(cmdbuf, b) {
      if (indirect) {
         /* Use run_compute with a set task axis instead of run_compute_indirect as
          * run_compute_indirect has been found to cause intermittent hangs. This
          * is safe, as the task increment will be clamped by the job size along
          * the specified axis.
          * The chosen task axis is potentially suboptimal, as choosing good
          * increment/axis parameters requires knowledge of job dimensions, but
          * this is somewhat offset by run_compute being a native instruction. */
         unsigned task_axis = MALI_TASK_AXIS_X;
         cs_trace_run_compute(b, tracing_ctx, cs_scratch_reg_tuple(b, 0, 4),
                              wg_per_task, task_axis,
                              cs_shader_res_sel(0, 0, 0, 0));
      } else {
         unsigned task_axis = MALI_TASK_AXIS_X;
         unsigned task_increment = 0;
         panvk_per_arch(calculate_task_axis_and_increment)(
            cs, phys_dev, &dim, &task_axis, &task_increment);
         cs_trace_run_compute(b, tracing_ctx, cs_scratch_reg_tuple(b, 0, 4),
                              task_increment, task_axis,
                              cs_shader_res_sel(0, 0, 0, 0));
      }
   }

#if PAN_ARCH >= 11
   struct cs_index sync_addr = cs_scratch_reg64(b, 0);
   struct cs_index add_val = cs_scratch_reg64(b, 2);

   cs_load64_to(b, sync_addr, cs_subqueue_ctx_reg(b),
                offsetof(struct panvk_cs_subqueue_context, syncobjs));

   cs_add64(b, sync_addr, sync_addr,
            PANVK_SUBQUEUE_COMPUTE * sizeof(struct panvk_cs_sync64));
   cs_move64_to(b, add_val, 1);
   panvk_instr_sync64_add(cmdbuf, PANVK_SUBQUEUE_COMPUTE, true,
                          MALI_CS_SYNC_SCOPE_CSG, add_val, sync_addr,
                          cs_defer_indirect());
#else
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct cs_index sync_addr = cs_scratch_reg64(b, 0);
   struct cs_index add_val = cs_scratch_reg64(b, 2);

   cs_load64_to(b, sync_addr, cs_subqueue_ctx_reg(b),
                offsetof(struct panvk_cs_subqueue_context, syncobjs));

   cs_add64(b, sync_addr, sync_addr,
            PANVK_SUBQUEUE_COMPUTE * sizeof(struct panvk_cs_sync64));
   cs_move64_to(b, add_val, 1);

   /* rk3588gpu-win：同 flush_tiling，v10 延迟 SYNC_ADD64 等全部迭代槽，避免后发
    * 快的计算派发在下一个迭代槽先完成并乱序推进 COMPUTE 同步对象序号。 */
   panvk_instr_sync64_add(cmdbuf, PANVK_SUBQUEUE_COMPUTE, true,
                          MALI_CS_SYNC_SCOPE_CSG, add_val, sync_addr,
                          cs_defer(dev->csf.sb.all_iters_mask,
                                   SB_ID(DEFERRED_SYNC)));
#endif

   /* One logical add, regardless of how many v10 iter_sb match arms emitted
    * the instruction while recording. */
   cmdbuf->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE]++;
   ++cmdbuf->state.cs[PANVK_SUBQUEUE_COMPUTE].relative_sync_point;

   clear_dirty_after_dispatch(cmdbuf);
}

/* 单测钩子（tests/panvk_query_ts_mask_test.c 自带同一原型、按架构名调用）：定义前
 * 先声明一次，Linux 档的 -Werror=missing-prototypes 才不拒绝这个外部定义。 */
void panvk_per_arch(cmd_dispatch_job_for_test)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_dispatch_info *info);

void
panvk_per_arch(cmd_dispatch_job_for_test)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_dispatch_info *info)
{
   cmd_dispatch_job(cmdbuf, info);
}

/*
 * rk3588gpu-win：长派发的拆分。
 *
 * 系统按提交包推进节点的进展：一个包里拆成多个派发不算进展，只有包完成才算，因此
 * 单个派发的 GPU 时间超过 TdrDelay 时，必须把它拆成多个包才不触发复位。估计超过
 * 目标段长时按线性工作组序（x + X·(y + Y·z)）切成多片，每片一段、一个提交包；估计
 * 不超过目标时不拆，只在本段基于实测的累计加上它超过目标时先切段。缺省速率一档
 * （没有实测值）的估时不可信，不计入累计；这样的派发单独成段并实测，读回之后按
 * 实测值走上面的规则（panvk_split_make_plan 的 unmeasured 一支）。
 *
 * 片按整轮（一轮并发）切：片小于一轮时耗时由单个工作组的时长决定，再拆不会更快。
 * 片内一个线性范围最多分成 5 个长方体，每个长方体一条 RUN_COMPUTE——硬件的 JOB_SIZE
 * 是长方体尺寸，sysval num_work_groups 仍是应用的组数，base 加上长方体在网格里的
 * 偏移，应用因此看到与不拆时相同的编号。
 *
 * 语义透明 [推断]：Vulkan 的共享内存、控制屏障与子组的作用域都在工作组以内，工作组
 * 之间没有执行顺序与前进保证；各片依次执行是原派发的一种合法执行顺序，设备内存上
 * 的原子操作仍是原子的。按线性序切片，使"后面的工作组等前面的工作组"这类不可移植
 * 的写法也不会死锁。
 */

/* 取这一派发的实测速率：精确键的值与同一二进制别的推送常量的值。速率表在命令缓冲
 * 重置或销毁时更新（见本文件末尾的 cmd_split_harvest），录制时只查。 */

/*
 * 推送常量的散列：只散列着色器实际读的字，范围与 cmd_prepare_push_uniforms 拷贝时
 * 相同（shader->fau.used_push_consts 的每一位是一个 64 位字）。同一着色器没读的推送
 * 常量变了对它的耗时没有影响，不该换成一个新的键。
 */
static uint64_t
cmd_dispatch_pc_hash(const struct panvk_cmd_buffer *cmdbuf,
                     const struct panvk_shader_variant *cs)
{
   const uint64_t *push_consts = cmdbuf->state.push_constants.data;
   uint64_t words[MAX_PUSH_CONST_FAUS];
   unsigned n = 0, w;

   BITSET_FOREACH_SET(w, cs->fau.used_push_consts, MAX_PUSH_CONST_FAUS)
      words[n++] = push_consts[w];

   return n ? XXH64(words, n * sizeof(uint64_t), 0) : 0;
}

/* 计数并写日志。拆成多片或先切段的派发各写一行计划说明，进程内前 16 次写全文、之后
 * 只计数；每种"不拆"的原因（below_wave、capped、间接派发）第一次写一行全文、之后只
 * 计数。capped 已经拆了，但仍写一行，说明每片受一轮并发的下限或片数上限所限、仍超过
 * 目标段长。
 *
 * 没有实测值而单独成段的派发（unmeasured）另计一个数、第一次写一行全文，不占拆分行
 * 的 16 行，也不计入 split：第一次运行的命令缓冲里几乎每个派发都是这一种，计进去会
 * 把真正拆片的那几行挤掉。它之前的切段仍然计入 cuts。 */
static void
cmd_dispatch_split_report(struct panvk_device *dev,
                          const struct panvk_split_dispatch *dispatch,
                          const struct panvk_split_plan *plan)
{
   char line[512];
   bool have_line = false;
   uint32_t *reason_count = NULL;

   switch (plan->reason) {
   case PANVK_SPLIT_REASON_BELOW_WAVE:
      reason_count = &dev->split.stats.below_wave;
      break;
   case PANVK_SPLIT_REASON_CAPPED:
      reason_count = &dev->split.stats.capped;
      break;
   case PANVK_SPLIT_REASON_INDIRECT:
      reason_count = &dev->split.stats.indirect;
      break;
   case PANVK_SPLIT_REASON_UNMEASURED:
      if (p_atomic_inc_return(&dev->split.stats.unmeasured) == 1) {
         panvk_split_format_plan(line, sizeof(line), dispatch, plan,
                                 &dev->split.cfg);
         mesa_logi("panvk: dispatch isolated (unmeasured): %s", line);
      }
      return;
   default:
      break;
   }

   if (reason_count != NULL && p_atomic_inc_return(reason_count) == 1) {
      panvk_split_format_plan(line, sizeof(line), dispatch, plan,
                              &dev->split.cfg);
      have_line = true;
      mesa_logi("panvk: dispatch not split (%s): %s",
                panvk_split_reason_name(plan->reason), line);
   }

   if (plan->pieces <= 1 && !plan->cut_before)
      return;

   p_atomic_inc(&dev->split.stats.split_dispatches);
   p_atomic_add(&dev->split.stats.pieces, plan->pieces);

   if (p_atomic_inc_return(&dev->split.stats.split_lines) >
       PANVK_DISPATCH_SPLIT_LOG_LINES)
      return;

   if (!have_line)
      panvk_split_format_plan(line, sizeof(line), dispatch, plan,
                              &dev->split.cfg);

   mesa_logi("panvk: dispatch split: %s", line);
}

/* 切段。命令缓冲已经记了错误（本次或上一次切段分配失败）时不再切：剩下的片照原
 * 路径录进同一段，只是没有包边界。 */
static void
cmd_dispatch_split_cut(struct panvk_cmd_buffer *cmdbuf,
                       struct panvk_device *dev)
{
   if (vk_command_buffer_has_error(&cmdbuf->vk))
      return;

   panvk_cmdbuf_split_cut(cmdbuf);

   if (vk_command_buffer_has_error(&cmdbuf->vk))
      return;

   p_atomic_inc(&dev->split.stats.cuts);
}

/* 这一片（或这一次）要不要实测，以及实测的键。enabled 为 false 时不写时间戳。 */
struct panvk_split_measure_key {
   bool enabled;
   uint64_t bin_hash;
   uint64_t pc_hash;
   uint32_t local_size;
};

/*
 * 开始测一段：从 desc 池取 16 字节（CPU 先写 0），在命令流里写开始时间戳，并把这一
 * 次的键、调用数与 CPU 指针记进命令缓冲。
 *
 * 用的是构建器最高的两个 scratch 寄存器，派发自己用 0～4，不会互相覆盖。分不到
 * 内存时不实测：派发仍然录制，这一次的耗时学不到，计数一次 measure_skipped，上板
 * 时据此解释"这条派发为什么没学到速率"。
 */
static bool
cmd_dispatch_measure_begin(struct panvk_cmd_buffer *cmdbuf,
                           const struct panvk_split_measure_key *key,
                           uint64_t invocations, bool first_piece,
                           struct panvk_split_measure_rec *rec)
{
   struct pan_ptr ts = panvk_cmd_alloc_dev_mem(cmdbuf, desc,
                                               2 * sizeof(uint64_t),
                                               sizeof(uint64_t));
   if (!ts.cpu) {
      struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);

      p_atomic_inc(&dev->split.stats.measure_skipped);
      return false;
   }

   uint64_t *words = ts.cpu;

   words[0] = 0;
   words[1] = 0;

   struct cs_builder *b = panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_COMPUTE);
   struct cs_index addr = cs_scratch_reg64(b, CS_REG_SCRATCH_COUNT - 2);

   /* 同步写：CS 走到这条指令时记下时刻，即这一段的作业要发出的时刻。切段之后的片
    * 从这里开始，上一个作业已经结束，量到的是它自己的时间；不拆的派发可能与前面的
    * 工作重叠，量出来偏大，按速率更新的衰减最大值处理 */
   cs_move64_to(b, addr, ts.gpu);
   cs_store_state(b, addr, 0, MALI_CS_STATE_TIMESTAMP, cs_now());

   *rec = (struct panvk_split_measure_rec){
      .cpu = words,
      .gpu = ts.gpu,
      .bin_hash = key->bin_hash,
      .pc_hash = key->pc_hash,
      .invocations = invocations,
      .first_piece = first_piece,
   };
   util_dynarray_append(&cmdbuf->split_measure_recs, *rec);

   return true;
}

/*
 * 结束测一段：写结束时间戳，并等全部迭代计分板完成。派发是异步的，不等就记下的是
 * 发出时刻而不是完成时刻。写法照 csf/panvk_vX_cmd_query.c 的时间戳查询。
 *
 * 计分板槽取 LS：这条 STORE_STATE 由 load/store 单元完成，完成时置的是 LS 槽
 * （cs_builder 的 conf.ls_sb_slot 注释），时间戳查询也用它。派发之后那条 SYNC_ADD64
 * 用的 DEFERRED_SYNC 是同步指令自己的槽，等它等不到这次写完成。
 */
static void
cmd_dispatch_measure_end(struct panvk_cmd_buffer *cmdbuf,
                         const struct panvk_split_measure_rec *rec)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct cs_builder *b = panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_COMPUTE);
   struct cs_index addr = cs_scratch_reg64(b, CS_REG_SCRATCH_COUNT - 2);

   cs_move64_to(b, addr, rec->gpu);
   cs_store_state(b, addr, sizeof(uint64_t), MALI_CS_STATE_TIMESTAMP,
                  cs_defer(dev->csf.sb.all_iters_mask, SB_ID(LS)));
}

/* 录一片：按线性序把这个范围分成不超过 5 个长方体，每个长方体一条 RUN_COMPUTE。
 * 每个长方体照不拆时一样做 TLS 分配、sysval、寄存器更新与派发后的计分板推进。 */
static void
cmd_dispatch_split_piece(struct panvk_cmd_buffer *cmdbuf,
                         const struct panvk_dispatch_info *info,
                         const struct panvk_split_plan *plan, uint32_t piece,
                         uint64_t total_wgs,
                         const struct panvk_split_measure_key *measure)
{
   const uint64_t first = (uint64_t)piece * plan->piece_wgs;
   const uint64_t count = panvk_split_piece_wgs(plan, total_wgs, piece);
   struct panvk_split_box boxes[PANVK_SPLIT_BOXES_MAX];
   const unsigned nboxes =
      panvk_split_range_boxes(info->direct.wg_count.x, info->direct.wg_count.y,
                              info->direct.wg_count.z, first, count, boxes);
   struct panvk_split_measure_rec rec;
   const bool measured =
      measure->enabled && count > 0 &&
      cmd_dispatch_measure_begin(
         cmdbuf, measure,
         panvk_split_sat_mul_u64(count, measure->local_size), piece == 0, &rec);

   for (unsigned i = 0; i < nboxes; i++) {
      struct panvk_dispatch_info box_info = *info;

      box_info.box.offset.x = boxes[i].x;
      box_info.box.offset.y = boxes[i].y;
      box_info.box.offset.z = boxes[i].z;
      box_info.box.size.x = boxes[i].w;
      box_info.box.size.y = boxes[i].h;
      box_info.box.size.z = boxes[i].d;

      cmd_dispatch_job(cmdbuf, &box_info);
   }

   if (measured)
      cmd_dispatch_measure_end(cmdbuf, &rec);
}

/* 深递归跨提交续跑的连续计算包数，与 panvk_nir_rt_calls.h 的
 * PANVK_RT_CONTINUATION_PACKETS 相同（csf 不包含 NIR 头，这里保留同一取值；标志位
 * PANVK_RT_DISPATCH_CONTINUATION_FLAG 也相同）。 */
#define PANVK_RT_DISPATCH_PACKETS 4u
#define PANVK_RT_DISPATCH_CONTINUATION_BIT 0x80000000u
/* 与 panvk_nir_rt_calls.h 的同值宏两边各锁一份当前取值；改动任一处要同步另一处。 */
static_assert(PANVK_RT_DISPATCH_PACKETS == 4u,
              "update panvk_nir_rt_calls.h PANVK_RT_CONTINUATION_PACKETS");
static_assert(PANVK_RT_DISPATCH_CONTINUATION_BIT == 0x80000000u,
              "update panvk_nir_rt_calls.h PANVK_RT_DISPATCH_CONTINUATION_FLAG");

static void
cmd_dispatch_split(struct panvk_cmd_buffer *cmdbuf,
                   const struct panvk_dispatch_info *info,
                   const struct panvk_shader_variant *cs)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(cmdbuf->vk.base.device->physical);
   const struct pan_kmod_dev_props *props = &phys_dev->kmod.dev->props;
   const uint32_t force_word = cmdbuf->state.rt_dispatch_force_pieces;
   const bool rt_continuation =
      (force_word & PANVK_RT_DISPATCH_CONTINUATION_BIT) != 0;
   const uint32_t rt_force_pieces = force_word & ~PANVK_RT_DISPATCH_CONTINUATION_BIT;
   const uint32_t packets = rt_continuation ? PANVK_RT_DISPATCH_PACKETS : 1u;

   /* 不生效：录制的命令流与提交的流逐条不变。深递归续跑例外：着色器按包上限暂停，
    * 必须在主命令缓冲切成多个连续包，不能只发一次。 */
   if (!dev->split.enabled) {
      for (uint32_t p = 0; p < packets; p++) {
         if (p > 0)
            cmd_dispatch_split_cut(cmdbuf, dev);
         cmd_dispatch_job(cmdbuf, info);
      }
      return;
   }

   p_atomic_inc(&dev->split.stats.dispatches);

   /* 二级命令缓冲的流由主命令缓冲的 cs_call 执行，切不开 */
   if (cmdbuf->vk.level != VK_COMMAND_BUFFER_LEVEL_PRIMARY) {
      if (p_atomic_inc_return(&dev->split.stats.secondary) == 1)
         mesa_logi("panvk: dispatch not split (secondary): cmdbuf=%p "
                   "wg=%ux%ux%u local=%ux%ux%u",
                   (void *)cmdbuf, info->direct.wg_count.x,
                   info->direct.wg_count.y, info->direct.wg_count.z,
                   cs->cs.local_size.x, cs->cs.local_size.y,
                   cs->cs.local_size.z);

      cmd_dispatch_job(cmdbuf, info);
      return;
   }

   const uint32_t local_size = cs->cs.local_size.x * cs->cs.local_size.y *
                               cs->cs.local_size.z;
   const struct panvk_split_dispatch dispatch = {
      .num_wg = {info->direct.wg_count.x, info->direct.wg_count.y,
                 info->direct.wg_count.z},
      .local_size = local_size,
      .indirect = info->indirect.buffer_dev_addr != 0,
      .wls = cs->info.wls_size != 0,
   };
   const uint32_t wave_wgs = panvk_split_wave_wgs(
      util_bitcount64(phys_dev->compute_core_mask), props->max_threads_per_core,
      props->num_registers_per_core, cs->info.work_reg_count, local_size);
   uint64_t exact_ps = 0, shader_max_ps = 0;
   const uint64_t pc_hash = cmd_dispatch_pc_hash(cmdbuf, cs);

   panvk_dispatch_rate_lookup(dev, cs->bin_hash, pc_hash, &exact_ps,
                              &shader_max_ps);

   struct panvk_split_config split_cfg = dev->split.cfg;
   if (split_cfg.force_pieces == 0 && rt_force_pieces >= 2)
      split_cfg.force_pieces = rt_force_pieces;

   const struct panvk_split_rate rate = panvk_split_pick_rate(
      exact_ps, shader_max_ps, &split_cfg);
   const struct panvk_split_plan plan = panvk_split_make_plan(
      &dispatch, wave_wgs, rate.ps_per_inv, rate.src,
      cmdbuf->state.split_carry_ns, &split_cfg);

   cmd_dispatch_split_report(dev, &dispatch, &plan);

   if (plan.cut_before)
      cmd_dispatch_split_cut(cmdbuf, dev);

   /* 实测：设备能写时间戳、这次是直接派发、且计划要拆、估时超过目标段长或没有实测值
    * 时，才写开始与结束时间戳。拆出的每片各量一次；没有实测值的派发与前后的派发不同
    * 段，不与它们重叠。有实测值、不拆且估时不到目标的派发不量——它们占绝大多数，一次
    * 派发一对时间戳、结束还要等全部迭代完成，开发板检测类模型为此慢十几毫秒。间接派发
    * 录制时不知道组数，算不出调用数，不量 */
   const struct panvk_split_measure_key measure = {
      /* 续跑包每次只做原派发的一部分工作，按整包调用数计时会把速率学低，不测。 */
      .enabled = dev->split.timing && !dispatch.indirect &&
                 !rt_continuation &&
                 panvk_split_should_measure(&plan, dev->split.cfg.target_ms),
      .bin_hash = cs->bin_hash,
      .pc_hash = pc_hash,
      .local_size = local_size,
   };
   const uint64_t total_wgs = panvk_split_sat_mul_u64(
      info->direct.wg_count.x,
      panvk_split_sat_mul_u64(info->direct.wg_count.y,
                              info->direct.wg_count.z));

   if (plan.pieces <= 1) {
      struct panvk_split_measure_rec rec;
      const bool measured =
         measure.enabled &&
         cmd_dispatch_measure_begin(
            cmdbuf, &measure,
            panvk_split_sat_mul_u64(total_wgs, local_size), true, &rec);

      /* 深递归续跑：同一片连续录 packets 个计算包，包间切段，状态跨包存在全局
       * 缓冲里；每包在 shader 侧按趟数预算暂停/续跑，结果与一趟直跑逐比特相同。 */
      for (uint32_t p = 0; p < packets; p++) {
         if (p > 0)
            cmd_dispatch_split_cut(cmdbuf, dev);
         cmd_dispatch_job(cmdbuf, info);
      }

      if (measured)
         cmd_dispatch_measure_end(cmdbuf, &rec);
   } else {
      for (uint32_t i = 0; i < plan.pieces; i++) {
         for (uint32_t p = 0; p < packets; p++) {
            /* 第 2 片起、以及同一片的第 2 个续跑包之前切段：一片（一包）一个提交包 */
            if (i > 0 || p > 0)
               cmd_dispatch_split_cut(cmdbuf, dev);

            cmd_dispatch_split_piece(cmdbuf, info, &plan, i, total_wgs,
                                     &measure);
         }
      }
   }

   cmdbuf->state.split_carry_ns = plan.carry_ns;
}

static void
cmd_dispatch_body(struct panvk_cmd_buffer *cmdbuf,
                  struct panvk_dispatch_info *info)
{
   const struct panvk_shader_variant *cs =
      panvk_shader_only_variant(cmdbuf->state.compute.shader);
   const struct panvk_dispatch_plan plan = panvk_dispatch_plan_get(
      cmdbuf->state.pipeline_stats.base, cmdbuf->state.pipeline_stats.flags,
      panvk_priv_mem_check_alloc(cs->spd));

   /* rk3588gpu-win：计算调用统计发在"空着色器跳过派发"之前。空主体的
    * 着色器没有 SPD，下面直接返回；计数此前写在函数末尾，被这一步一起跳过，
    * 开发板 vkgeom 的空主体 stats_cs 因此计数恒为 0。计数写在顶点/分块命令流上，
    * 查询窗口的先后由那条流保证（清零、可用位也在那里），与派发的执行时刻无关，
    * 所以放在派发前后都对。拆片时也只在这一次调用里做：统计的是应用的整个网格。 */
   if (plan.cs_invocations_addr)
      update_cs_stats_query(cmdbuf, info, cs, plan.cs_invocations_addr);

   /* If there's no compute shader, we can skip the dispatch. */
   if (!plan.run_job)
      return;

   cmd_dispatch_split(cmdbuf, info, cs);
}

/* 条件渲染：录制这次派发期间发出的预编译内核（计算调用统计）受谓词控制，
 * 由 dispatch_precomp 包上。派发自身的 RUN_COMPUTE 在 cmd_dispatch_job 里包装。 */
static void
cmd_dispatch(struct panvk_cmd_buffer *cmdbuf,
             struct panvk_dispatch_info *info)
{
   const bool cover_precomp_prev =
      panvk_cond_render_cover_precomp_begin(cmdbuf);

   cmd_dispatch_body(cmdbuf, info);
   panvk_cond_render_cover_precomp_end(cmdbuf, cover_precomp_prev);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDispatchBase)(VkCommandBuffer commandBuffer,
                                uint32_t baseGroupX, uint32_t baseGroupY,
                                uint32_t baseGroupZ, uint32_t groupCountX,
                                uint32_t groupCountY, uint32_t groupCountZ)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   const struct panvk_shader_variant *shader =
      panvk_shader_only_variant(cmdbuf->state.compute.shader);
   struct panvk_dispatch_info info = {
      .wg_base = {baseGroupX, baseGroupY, baseGroupZ},
      .direct.wg_count = {groupCountX, groupCountY, groupCountZ},
   };

   panvk_per_arch(panvk_instr_begin_work)(PANVK_SUBQUEUE_COMPUTE, cmdbuf,
                                          PANVK_INSTR_WORK_TYPE_DISPATCH);

   cmd_dispatch(cmdbuf, &info);

   struct panvk_instr_end_args instr_info = {
      .dispatch = {
         .base_group_x = baseGroupX,
         .base_group_y = baseGroupY,
         .base_group_z = baseGroupZ,
         .group_count_x = groupCountX,
         .group_count_y = groupCountY,
         .group_count_z = groupCountZ,
         .group_size_x = shader->cs.local_size.x,
         .group_size_y = shader->cs.local_size.y,
         .group_size_z = shader->cs.local_size.z,
      }};
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   panvk_per_arch(panvk_instr_end_work_async)(
      PANVK_SUBQUEUE_COMPUTE, cmdbuf, PANVK_INSTR_WORK_TYPE_DISPATCH,
      &instr_info, cs_defer(dev->csf.sb.all_iters_mask, 0));
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDispatchIndirect)(VkCommandBuffer commandBuffer,
                                    VkBuffer _buffer, VkDeviceSize offset)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);
   uint64_t buffer_gpu = panvk_buffer_gpu_ptr(buffer, offset);
   struct panvk_dispatch_info info = {
      .indirect.buffer_dev_addr = buffer_gpu,
   };

   panvk_per_arch(panvk_instr_begin_work)(
      PANVK_SUBQUEUE_COMPUTE, cmdbuf, PANVK_INSTR_WORK_TYPE_DISPATCH_INDIRECT);

   cmd_dispatch(cmdbuf, &info);

   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct panvk_instr_end_args instr_info = {.dispatch_indirect = {
                                                .buffer_gpu = buffer_gpu,
                                             }};
   panvk_per_arch(panvk_instr_end_work_async)(
      PANVK_SUBQUEUE_COMPUTE, cmdbuf, PANVK_INSTR_WORK_TYPE_DISPATCH_INDIRECT,
      &instr_info, cs_defer(dev->csf.sb.all_iters_mask, 0));
}

/* rk3588gpu-win：按设备地址的间接计算派发，与上面的 CmdDispatchIndirect 逐条
 * 相同，只有地址的来源不同：光追的组数由内部换算着色器写进命令缓冲内存，没有一个
 * VkBuffer 可以交给那个入口（csf/panvk_vX_cmd_trace_rays.c）。
 *
 * 组数的地址由调用方保证按 4 字节对齐、三个字依次是 x、y、z，与 vkCmdDispatchIndirect
 * 读的间接缓冲同一格式。 */
void
panvk_per_arch(cmd_dispatch_indirect_addr)(struct panvk_cmd_buffer *cmdbuf,
                                           uint64_t groups_dev_addr)
{
   struct panvk_dispatch_info info = {
      .indirect.buffer_dev_addr = groups_dev_addr,
   };

   panvk_per_arch(panvk_instr_begin_work)(
      PANVK_SUBQUEUE_COMPUTE, cmdbuf, PANVK_INSTR_WORK_TYPE_DISPATCH_INDIRECT);

   cmd_dispatch(cmdbuf, &info);

   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct panvk_instr_end_args instr_info = {.dispatch_indirect = {
                                                .buffer_gpu = groups_dev_addr,
                                             }};
   panvk_per_arch(panvk_instr_end_work_async)(
      PANVK_SUBQUEUE_COMPUTE, cmdbuf, PANVK_INSTR_WORK_TYPE_DISPATCH_INDIRECT,
      &instr_info, cs_defer(dev->csf.sb.all_iters_mask, 0));
}

/*
 * 表满时先给这个键腾出 home 那一项，再交给 panvk_dispatch_rate_learn。
 *
 * 为什么不能直接交给它：两张表都是开放寻址、线性探测 PANVK_SPLIT_RATE_PROBES 项，
 * 而 panvk_split_rate_reserve 在探测范围里没有空位时把新项写到轮换位置
 * （victim % 项数）。查找只从 home 起探测，占到探测范围以外的项永远查不到，学到
 * 的速率于是用不上：这次派发仍按缺省速率估、被当成第一次运行再切一遍，表满之后
 * 每张计算图都重来一次。这里先占 home，reserve 随后在探测范围里找到这一项。
 *
 * 占 home 会顶掉 home 上原有的键。线性探测的查找在第一个空位处停下，把一项换成
 * 另一项不产生空位，别的键的探测链因此不受影响；被顶掉的键下一次出现时按缺省速率
 * 估一次，代价与原来相同。
 */
static void
cmd_split_rate_make_room(struct panvk_split_rate_entry *entries,
                         uint32_t capacity, uint64_t bin_hash,
                         uint64_t pc_hash)
{
   const uint32_t home = panvk_split_rate_home(bin_hash, pc_hash, capacity);

   for (uint32_t i = 0; i < PANVK_SPLIT_RATE_PROBES; i++) {
      const struct panvk_split_rate_entry *e = &entries[(home + i) % capacity];

      /* 有空位或已经有这一项：reserve 自己会走到正确的位置 */
      if (!e->used || (e->bin_hash == bin_hash && e->pc_hash == pc_hash))
         return;
   }

   entries[home] = (struct panvk_split_rate_entry){
      .bin_hash = bin_hash,
      .pc_hash = pc_hash,
      .ps_per_inv = 0,
      .used = true,
   };
}

/*
 * 学到一次实测值，两张表都更新，返回精确键的新值，旧值经 old_ps 返回给日志。
 *
 * 规则与 panvk_dispatch_rate_learn 相同（衰减最大值），只在它之前给两张表各腾一次
 * 位置，使学到的值在表满之后仍查得到。learn 自己持 split.lock，因此这里分两次取锁。
 *
 * 分两次取锁留下一个窗口：make_room 之后、learn 取锁之前，另一个线程可能学到同一个
 * home 的另一个键并把它顶掉。这时 reserve 在探测范围里找不到空位，仍写到轮换位置，
 * 这一次学到的值查不到，下一次出现时再按缺省速率估一次。窗口很短，下一次出现还会再
 * 腾一次，因此不合并成一次取锁。
 */
static uint64_t
cmd_split_rate_learn(struct panvk_device *dev, uint64_t bin_hash,
                     uint64_t pc_hash, uint64_t measured_ps,
                     uint64_t *old_ps)
{
   simple_mtx_lock(&dev->split.lock);

   cmd_split_rate_make_room(dev->split.exact, PANVK_SPLIT_RATE_EXACT_CAPACITY,
                            bin_hash, pc_hash);
   cmd_split_rate_make_room(dev->split.shader, PANVK_SPLIT_RATE_SHADER_CAPACITY,
                            bin_hash, 0);

   simple_mtx_unlock(&dev->split.lock);

   return panvk_dispatch_rate_learn(dev, bin_hash, pc_hash, measured_ps,
                                    old_ps);
}

/*
 * 读回速率实测的时间戳，算成每次调用的皮秒数并更新设备的速率表。
 *
 * 在命令缓冲重置或销毁时、内存池回收之前调用：时间戳写在 desc 池的内存里。这个后端
 * 的 CPU 映射是写合并（pan_wddm_kmod.c 的设备属性注释），读之前先作废映射，与 TRACE
 * 路径相同。
 *
 * 开始为 0 的记录跳过：命令缓冲没有提交过。结束不大于开始也跳过：设备已丢失（结束
 * 没有写进去），或计时器回绕。命令缓冲记了错误的整份跳过，原因见下面。
 */
void
panvk_per_arch(cmd_split_harvest)(struct panvk_cmd_buffer *cmdbuf)
{
   const unsigned n = util_dynarray_num_elements(
      &cmdbuf->split_measure_recs, struct panvk_split_measure_rec);

   if (!n)
      return;

   /* 命令缓冲记了错误就一份都不学：cmd_dispatch_job 中途分配失败时在发出
    * RUN_COMPUTE 之前就返回，而开始与结束时间戳照样写进命令流，量到的是这一小段没
    * 干活的时间，学到的速率偏小；偏小会少拆，方向不安全。不逐条判断哪一条记录对应
    * 一次没发出的派发：失败之后的记录也可能没有执行。 */
   if (vk_command_buffer_has_error(&cmdbuf->vk))
      return;

   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(cmdbuf->vk.base.device->physical);
   const uint64_t freq = phys_dev->kmod.dev->props.timestamp_frequency;
   const struct panvk_split_measure_rec *recs =
      cmdbuf->split_measure_recs.data;

   panvk_pool_invalidate_maps(&cmdbuf->desc_pool);

   for (unsigned i = 0; i < n; i++) {
      const struct panvk_split_measure_rec *rec = &recs[i];
      const uint64_t begin = rec->cpu[0];
      const uint64_t end = rec->cpu[1];

      if (begin == 0 || end == 0 || end <= begin)
         continue;

      const uint64_t ns = panvk_split_ticks_to_ns(end - begin, freq);
      const uint64_t ps = panvk_split_ps_per_inv(ns, rec->invocations);

      if (ps == 0)
         continue;

      p_atomic_inc(&dev->split.stats.measured);

      /* 按着色器累计：销毁设备时按 GPU 时间合计写前 10 名。与上面的速率表分开持锁，
       * 因为 panvk_dispatch_rate_learn 自己持 split.lock */
      simple_mtx_lock(&dev->split.lock);
      const bool replaced =
         panvk_split_shader_note(&dev->split.shader_top, rec->bin_hash,
                                 rec->first_piece, rec->invocations, ns);
      simple_mtx_unlock(&dev->split.lock);

      if (replaced)
         p_atomic_inc(&dev->split.stats.top_replaced);

      uint64_t old_ps = 0;
      const uint64_t new_ps = cmd_split_rate_learn(
         dev, rec->bin_hash, rec->pc_hash, ps, &old_ps);

      if (p_atomic_inc_return(&dev->split.stats.rates_learned) <=
          PANVK_DISPATCH_SPLIT_LOG_LINES) {
         mesa_logi("panvk: dispatch rate learned: bin=%016" PRIx64
                   " pc=%016" PRIx64 " inv=%" PRIu64 " gpu_us=%" PRIu64
                   " ps_per_inv=%" PRIu64 "->%" PRIu64,
                   rec->bin_hash, rec->pc_hash, rec->invocations, ns / 1000,
                   old_ps, new_ps);
      }
   }
}
