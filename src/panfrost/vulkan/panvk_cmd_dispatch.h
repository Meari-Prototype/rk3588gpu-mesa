/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_DISPATCH_H
#define PANVK_CMD_DISPATCH_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include "pan_desc.h"

enum panvk_cmd_compute_dirty_state {
   PANVK_CMD_COMPUTE_DIRTY_CS,
   PANVK_CMD_COMPUTE_DIRTY_DESC_STATE,
   PANVK_CMD_COMPUTE_DIRTY_PUSH_UNIFORMS,
   PANVK_CMD_COMPUTE_DIRTY_STATE_COUNT,
};

struct panvk_cmd_compute_state {
   struct panvk_descriptor_state desc_state;
   const struct panvk_shader *shader;
   struct panvk_compute_sysvals sysvals;
   /* rk3588gpu-win：下一次派发是不是非对齐派发，以及它在 x 方向的调用者个数。公共 BVH
    * 构建的 cmd_dispatch_unaligned 钩子在调 CmdDispatch 之前置上、之后清掉；派发
    * 准备据此写 sysval unaligned_invocations_x。 */
   struct {
      bool enabled;
      uint32_t invocations_x;
   } unaligned;
   uint64_t push_uniforms;
   struct {
      struct panvk_shader_desc_state desc;
   } cs;
   BITSET_DECLARE(dirty, PANVK_CMD_COMPUTE_DIRTY_STATE_COUNT);
};

#define compute_state_dirty(__cmdbuf, __name)                                  \
   BITSET_TEST((__cmdbuf)->state.compute.dirty,                                \
               PANVK_CMD_COMPUTE_DIRTY_##__name)

#define compute_state_set_dirty(__cmdbuf, __name)                              \
   BITSET_SET((__cmdbuf)->state.compute.dirty, PANVK_CMD_COMPUTE_DIRTY_##__name)

#define compute_state_clear_all_dirty(__cmdbuf)                                \
   BITSET_ZERO((__cmdbuf)->state.compute.dirty)

#define clear_dirty_after_dispatch(__cmdbuf)                                   \
   do {                                                                        \
      compute_state_clear_all_dirty(__cmdbuf);                                 \
   } while (0)

#define set_compute_sysval(__cmdbuf, __dirty, __name, __val)                   \
   do {                                                                        \
      struct panvk_compute_sysvals __new_sysval;                               \
      __new_sysval.__name = (__val);                                           \
      if (memcmp(&(__cmdbuf)->state.compute.sysvals.__name,                    \
                 &__new_sysval.__name, sizeof(__new_sysval.__name))) {         \
         (__cmdbuf)->state.compute.sysvals.__name = __new_sysval.__name;       \
         BITSET_SET_RANGE(__dirty, sysval_fau_start(compute, __name),          \
                          sysval_fau_end(compute, __name));                    \
      }                                                                        \
   } while (0)

struct panvk_dispatch_info {
   struct {
      uint32_t x, y, z;
   } wg_base;

   struct {
      struct {
         uint32_t x, y, z;
      } wg_count;
   } direct;

   struct {
      uint64_t buffer_dev_addr;
   } indirect;

   /* rk3588gpu-win：拆片时这一条 RUN_COMPUTE 覆盖的长方体——它在应用网格里的起始工作组
    * 与尺寸。尺寸全 0 表示整次派发（不拆的情形），此时用 direct.wg_count。
    *
    * 硬件的 JOB_SIZE 是长方体的尺寸，而 sysval num_work_groups 仍是应用的组数：
    * 着色器按"应用的网格"算出的编号才是应用看到的编号。 */
   struct {
      struct {
         uint32_t x, y, z;
      } offset;
      struct {
         uint32_t x, y, z;
      } size;
   } box;
};

/* rk3588gpu-win：这一条 RUN_COMPUTE 实际发的工作组数：拆片时是长方体的尺寸，不拆时是
 * 应用的组数。 */
static inline struct pan_compute_dim
panvk_dispatch_job_dim(const struct panvk_dispatch_info *info)
{
   if (info->box.size.x || info->box.size.y || info->box.size.z) {
      return (struct pan_compute_dim){
         info->box.size.x, info->box.size.y, info->box.size.z,
      };
   }

   return (struct pan_compute_dim){
      info->direct.wg_count.x, info->direct.wg_count.y, info->direct.wg_count.z,
   };
}

/* rk3588gpu-win：算 WLS 实例数用的网格。取应用的整个网格，不取长方体。
 *
 * 实例数是"这一核上最多同时用到几份共享内存"，按整个网格算是上限，硬件只会少用、
 * 不会多用（pan_calc_wls_instances 的注释）。不按长方体算的理由在复用上：同一个
 * 派发的各片、各长方体算出的实例数各不相同，WLS 复用环的槽因此反复换块，换下来的
 * 旧块要留到命令缓冲重置才还给地址堆。按整个网格算时拆与不拆问的是同一个大小。
 */
static inline struct pan_compute_dim
panvk_dispatch_wls_dim(const struct panvk_dispatch_info *info)
{
   return (struct pan_compute_dim){
      info->direct.wg_count.x, info->direct.wg_count.y, info->direct.wg_count.z,
   };
}

/* rk3588gpu-win：这一条 RUN_COMPUTE 的基工作组 = 应用的基工作组 + 长方体在网格里的偏移。
 * 着色器把 base_workgroup_id 加进工作组号与全局调用号，应用因此看到与不拆时相同的
 * 编号。 */
static inline struct pan_compute_dim
panvk_dispatch_job_base(const struct panvk_dispatch_info *info)
{
   return (struct pan_compute_dim){
      info->wg_base.x + info->box.offset.x,
      info->wg_base.y + info->box.offset.y,
      info->wg_base.z + info->box.offset.z,
   };
}

void panvk_per_arch(cmd_prepare_dispatch_sysvals)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_dispatch_info *info);

/* rk3588gpu-win：按设备地址的间接计算派发，与 vkCmdDispatchIndirect 逐条相同，
 * 只是组数来自命令缓冲内存里的三个字而非一个 VkBuffer（光追的间接派发由内部换算
 * 着色器写组数，见 csf/panvk_vX_cmd_trace_rays.c）。地址须按 4 字节对齐，三个字依次
 * 是 x、y、z。 */
void panvk_per_arch(cmd_dispatch_indirect_addr)(
   struct panvk_cmd_buffer *cmdbuf, uint64_t groups_dev_addr);

/* dim 只用来定 WLS 的实例数，传应用的整个网格（panvk_dispatch_wls_dim）；间接派发
 * 传什么都被忽略，实例数取每核的上限 */
uint64_t panvk_per_arch(cmd_dispatch_prepare_tls)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader_variant *shader,
   const struct pan_compute_dim *dim, bool indirect, bool reuse_wls);

#endif
