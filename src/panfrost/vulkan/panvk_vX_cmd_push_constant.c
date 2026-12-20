/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_entrypoints.h"

#if PAN_ARCH >= 10
#include "csf/panvk_istat.h"

/* 间接执行的状态生效时，把本条命令的推常量值补进刚在 push_addr 打包好的那一份。
 *
 * 子队列按阶段选，与读这一块的作业在同一处：几何、细分、网格与任务各段以及顶点、
 * 片段阶段的推常量由顶点分块子队列上的作业读（这几段是软件变体或计算作业，
 * info.stage 可能是计算，按 panvk_shader_variant_uses_gfx_sysvals 分辨）；其余
 * 计算阶段由计算子队列上的作业读。片段的作业在等分块结束之后才发
 * （issue_fragment_jobs 的 wait_finish_tiling），所以顶点分块子队列上补的这一份对
 * 片段阶段可
 *
 * 三个暂存寄存器在各调用处都不承载别的值：打包处的前后没有把值留在暂存寄存器里、
 * 之后再读的指令；0 与 2 号存两个 64 位地址，4 号存载入的数据。 */
static void
istat_patch_push_uniforms(struct panvk_cmd_buffer *cmdbuf,
                          const struct panvk_shader_variant *shader,
                          uint64_t push_addr)
{
   const struct panvk_istat_state *istat = &cmdbuf->state.istat;

   /* 光追一支只补光追管线的着色器：这一条命令里 CmdTraceRaysIndirect2KHR 先用内部
    * 计算着色器换算三个维度，那只着色器也读推常量，补丁落到它的块上会改掉它的入参
    * （csf/panvk_istat.h 的 rt_variant）。 */
   if (!panvk_istat_push_patch_targets(istat, shader))
      return;

   if (!panvk_istat_push_patch_needed(istat, shader->fau.used_push_consts))
      return;

   const bool compute = shader->info.stage == MESA_SHADER_COMPUTE &&
                        !panvk_shader_variant_uses_gfx_sysvals(shader);
   struct cs_builder *b = panvk_get_cs_builder(
      cmdbuf, compute ? PANVK_SUBQUEUE_COMPUTE : PANVK_SUBQUEUE_VERTEX_TILER);

   panvk_istat_emit_push_patch(
      b, istat->desc, shader->fau.used_push_consts, shader->fau.sysval_count,
      push_addr, istat->cmd_addr, cs_scratch_reg32(b, 4),
      cs_scratch_reg64(b, 0), cs_scratch_reg64(b, 2));
}
#endif

/* 把一段程序的 sysval、用户推常量按它自己的 FAU 布局打包进一块命令缓冲内存，
 * 返回地址写进 push_ptr。sysvals 由调用方按阶段选：计算程序取计算 sysval，
 * 其余取图形 sysval。
 */
static VkResult
pack_push_uniforms(struct panvk_cmd_buffer *cmdbuf,
                   const struct panvk_shader_variant *shader,
                   uint32_t repeat_count, const uint64_t *sysvals,
                   uint64_t *push_ptr)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);

   if (!shader->fau.total_count) {
      *push_ptr = 0;
      return VK_SUCCESS;
   }

   struct pan_ptr push_uniforms = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, shader->fau.total_count * sizeof(uint64_t) * repeat_count,
      sizeof(uint64_t));

   if (!push_uniforms.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   struct panvk_common_sysvals_inner common_inner = {
      .printf_buffer_address = dev->printf.bo->addr.dev,
   };
   uint64_t *common = (uint64_t *)&common_inner;

   uint64_t *push_consts = cmdbuf->state.push_constants.data;
   uint64_t *faus = push_uniforms.cpu;
   uint32_t w, fau = 0;

   for (uint32_t r = 0; r < repeat_count; r++) {
      common_inner.push_uniforms =
         push_uniforms.gpu + r * shader->fau.total_count * sizeof(uint64_t);

      /* After packing, the sysvals come first, followed by the user push
       * constants. The ordering is encoded shader side, so don't re-order
       * these loops. */
      BITSET_FOREACH_SET(w, shader->fau.used_sysvals, MAX_SYSVAL_FAUS) {
         if (w >= SYSVALS_COMMON_START && w < SYSVALS_COMMON_END)
            faus[fau++] = common[w - SYSVALS_COMMON_START];
         else
            faus[fau++] = sysvals[w];
      }

      BITSET_FOREACH_SET(w, shader->fau.used_push_consts, MAX_PUSH_CONST_FAUS)
         faus[fau++] = push_consts[w];

      for (uint32_t i = 0; i < shader->info.fau_consts_count; i += 2) {
         faus[fau++] = (uint64_t)shader->info.fau_consts[i + 1] << 32 |
                       shader->info.fau_consts[i];
      }
      assert(fau % shader->fau.total_count == 0);
   }

   *push_ptr = push_uniforms.gpu;

#if PAN_ARCH >= 10
   /* 间接执行的状态生效时补这一块。逐条展开的入口每条命令只录一条绘制或派发，
    * 所以块只打包一份：块地址的推进（repeat_count）与补丁的落点不能并存。 */
   if (panvk_istat_push_patch_needed(&cmdbuf->state.istat,
                                     shader->fau.used_push_consts))
      assert(repeat_count == 1);

   istat_patch_push_uniforms(cmdbuf, shader, push_uniforms.gpu);
#endif

   return VK_SUCCESS;
}

VkResult
panvk_per_arch(cmd_prepare_push_uniforms)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader_variant *shader,
   uint32_t repeat_count)
{
   /* rk3588gpu-win：几何着色器四段。四段的 info.stage 是计算（主 GS、count、
    * pre-GS）或顶点（rast），不能按阶段选状态：sysvals 与用户推常量都取图形状态，
    * 地址按段存。四段每绘制重打包：参数缓冲与统计地址每绘制都变。
    */
   if (shader->is_poly_gs) {
      assert(shader->poly_gs_variant < PANVK_GS_VARIANTS);

      return pack_push_uniforms(
         cmdbuf, shader, repeat_count,
         (const uint64_t *)&cmdbuf->state.gfx.sysvals,
         &cmdbuf->state.gfx.gs.push_uniforms[shader->poly_gs_variant]);
   }

   /* rk3588gpu-win：细分两个阶段。外壳与域着色器都读图形 sysval（参数缓冲、统计与
    * 动态状态），info.stage 却是计算（外壳与域着色器的软件变体）或顶点（域
    * 着色器的硬件变体），不能按它选状态。推常量按阶段与变体各取一个槽，与几何
    * 着色器一样每绘制重打包：参数缓冲地址与统计地址每绘制都变。
    */
   if (shader->is_poly_tcs || shader->is_poly_tes) {
      uint64_t *push_ptr = shader->is_poly_tcs
                              ? &cmdbuf->state.gfx.tcs.push_uniforms
                              : &cmdbuf->state.gfx
                                    .tes.push_uniforms[shader->poly_tess_variant];

      return pack_push_uniforms(cmdbuf, shader, repeat_count,
                                (const uint64_t *)&cmdbuf->state.gfx.sysvals,
                                push_ptr);
   }

   /* rk3588gpu-win：网格着色器的两段与任务段。三段都读图形 sysval，info.stage 却是计算
    * （网格主段、任务段）或顶点（光栅段），不能按它选状态与槽。推常量按变体各存一个
    * 地址：网格主段在每批派发之前重打包，光栅段在绘制准备里重打包，任务段在每批派发
    * 之前重打包。
    *
    * 三段都不看脏位：槽里只放"这一次发起要用的地址"，由发起语句在打包之后立刻取走，
    * 不承载跨段或跨批的状态；按脏位跳过时，这一段就会用上另一段留下的地址与字数。
    * 任务段没有自己的槽，与网格主段共用主段那一个：两者都是这条管线的主段计算作业，
    * 都在自己的发起之前打包，槽在两次打包之间不会被读。
    */
   if (shader->is_mesh || shader->is_task) {
      const bool main_stage = shader->info.stage == MESA_SHADER_COMPUTE;
      uint64_t *push_ptr = &cmdbuf->state.gfx.ms.push_uniforms[
         main_stage ? PANVK_MS_VARIANT_MAIN : PANVK_MS_VARIANT_RAST];

      return pack_push_uniforms(cmdbuf, shader, repeat_count,
                                (const uint64_t *)&cmdbuf->state.gfx.sysvals,
                                push_ptr);
   }

   uint64_t *push_ptr;

   switch (shader->info.stage) {
   case MESA_SHADER_COMPUTE:
      if (!compute_state_dirty(cmdbuf, PUSH_UNIFORMS))
         return VK_SUCCESS;
      push_ptr = &cmdbuf->state.compute.push_uniforms;
      break;
   case MESA_SHADER_VERTEX:
      if (!gfx_state_dirty(cmdbuf, VS_PUSH_UNIFORMS))
         return VK_SUCCESS;
      push_ptr = &cmdbuf->state.gfx.vs.push_uniforms;
      break;
   case MESA_SHADER_FRAGMENT:
      if (!gfx_state_dirty(cmdbuf, FS_PUSH_UNIFORMS))
         return VK_SUCCESS;
      push_ptr = &cmdbuf->state.gfx.fs.push_uniforms;
      break;
   default:
      assert(!"Invalid stage");
      return VK_SUCCESS;
   }

   return pack_push_uniforms(
      cmdbuf, shader, repeat_count,
      shader->info.stage == MESA_SHADER_COMPUTE
         ? (const uint64_t *)&cmdbuf->state.compute.sysvals
         : (const uint64_t *)&cmdbuf->state.gfx.sysvals,
      push_ptr);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdPushConstants2KHR)(
   VkCommandBuffer commandBuffer,
   const VkPushConstantsInfoKHR *pPushConstantsInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   if (pPushConstantsInfo->stageFlags & VK_SHADER_STAGE_VERTEX_BIT)
      gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);

   /* rk3588gpu-win：网格阶段不在 VK_SHADER_STAGE_ALL_GRAPHICS 里（该值是 5 个图形阶段位的
    * 合成）。主段与光栅段都读用户推常量，两段的推常量由顶点分块子队列上的作业读，
    * 与顶点阶段同一份脏位。任务段同样在这条子队列上执行，一并置上。
    */
   if (pPushConstantsInfo->stageFlags &
       (VK_SHADER_STAGE_MESH_BIT_EXT | VK_SHADER_STAGE_TASK_BIT_EXT))
      gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);

   if (pPushConstantsInfo->stageFlags & VK_SHADER_STAGE_FRAGMENT_BIT)
      gfx_state_set_dirty(cmdbuf, FS_PUSH_UNIFORMS);

   if (pPushConstantsInfo->stageFlags & VK_SHADER_STAGE_COMPUTE_BIT)
      compute_state_set_dirty(cmdbuf, PUSH_UNIFORMS);

   uint8_t *data =
      (uint8_t *)cmdbuf->state.push_constants.data + pPushConstantsInfo->offset;

   memcpy(data, pPushConstantsInfo->pValues, pPushConstantsInfo->size);
}
