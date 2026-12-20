/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2024 Arm Ltd.
 *
 * SPDX-License-Identifier: MIT
 */

#include "panvk_cmd_buffer.h"
#include "panvk_cmd_dispatch.h"

void
panvk_per_arch(cmd_prepare_dispatch_sysvals)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_dispatch_info *info)
{
   const struct panvk_shader_variant *cs =
      panvk_shader_only_variant(cmdbuf->state.compute.shader);

   BITSET_DECLARE(dirty_sysvals, MAX_SYSVAL_FAUS) = {0};

   /* In indirect case, some sysvals are read from the indirect dispatch
    * buffer.
    */
   if (info->indirect.buffer_dev_addr == 0) {
      set_compute_sysval(cmdbuf, dirty_sysvals, num_work_groups.x,
                         info->direct.wg_count.x);
      set_compute_sysval(cmdbuf, dirty_sysvals, num_work_groups.y,
                         info->direct.wg_count.y);
      set_compute_sysval(cmdbuf, dirty_sysvals, num_work_groups.z,
                         info->direct.wg_count.z);
   } else {
      BITSET_SET_RANGE(dirty_sysvals,
                       sysval_fau_start(compute, num_work_groups),
                       sysval_fau_end(compute, num_work_groups));
   }

   /* rk3588gpu-win：拆片时这一条 RUN_COMPUTE 只发长方体，基工作组加上它在网格里的偏移，
    * 着色器据此算出应用看到的编号。num_work_groups 仍是应用的组数 */
   const struct pan_compute_dim job_base = panvk_dispatch_job_base(info);

   set_compute_sysval(cmdbuf, dirty_sysvals, base.x, job_base.x);
   set_compute_sysval(cmdbuf, dirty_sysvals, base.y, job_base.y);
   set_compute_sysval(cmdbuf, dirty_sysvals, base.z, job_base.z);
   set_compute_sysval(cmdbuf, dirty_sysvals, local_group_size.x,
                      cs->cs.local_size.x);
   set_compute_sysval(cmdbuf, dirty_sysvals, local_group_size.y,
                      cs->cs.local_size.y);
   set_compute_sysval(cmdbuf, dirty_sysvals, local_group_size.z,
                      cs->cs.local_size.z);

   /* rk3588gpu-win：非对齐派发的调用者个数。工作组数按组大小向上取整，最后一组里多出
    * 的调用者由着色器入口处的比较挡掉；对齐的派发写 UINT32_MAX，比较恒不成立。 */
   set_compute_sysval(cmdbuf, dirty_sysvals, unaligned_invocations_x,
                      cmdbuf->state.compute.unaligned.enabled
                         ? cmdbuf->state.compute.unaligned.invocations_x
                         : UINT32_MAX);

   /* rk3588gpu-win：光追管线计算着色器读的派发表地址，由 vkCmdTraceRaysKHR
    * 在派发之前写进 state.compute.sysvals（csf/panvk_vX_cmd_trace_rays.c）。
    *
    * 不用 set_compute_sysval：那一个拿新值与字段里的旧值比较，只决定要不要标脏，
    * 而这里的地址已经写在字段里，比较恒相等，永远标不上。改成无条件标脏，由下面
    * 的 BITSET_AND 按着色器实际读的 sysval 过滤：普通计算着色器不读这一项，标了也
    * 会被滤掉，派发行为不变；光追着色器每次都读到本次的地址。 */
   BITSET_SET_RANGE(dirty_sysvals, sysval_fau_start(compute, rt_table_addr),
                    sysval_fau_end(compute, rt_table_addr));

#if PAN_ARCH < 9
   struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.compute.desc_state;
   struct panvk_shader_desc_state *cs_desc_state =
      &cmdbuf->state.compute.cs.desc;

   if (compute_state_dirty(cmdbuf, CS) ||
       compute_state_dirty(cmdbuf, DESC_STATE)) {
      set_compute_sysval(cmdbuf, dirty_sysvals,
                         desc.sets[PANVK_DESC_TABLE_CS_DYN_SSBOS],
                         cs_desc_state->dyn_ssbos);
   }

   for (uint32_t i = 0; i < MAX_SETS; i++) {
      if (cs->desc_info.used_set_mask & BITFIELD_BIT(i)) {
         set_compute_sysval(cmdbuf, dirty_sysvals, desc.sets[i],
                            desc_state->sets[i]->descs.dev);
      }
   }
#endif

   /* Dirty push_uniforms if the used_sysvals/dirty_sysvals overlap. */
   BITSET_AND(dirty_sysvals, dirty_sysvals, cs->fau.used_sysvals);
   if (!BITSET_IS_EMPTY(dirty_sysvals))
      compute_state_set_dirty(cmdbuf, PUSH_UNIFORMS);
}
