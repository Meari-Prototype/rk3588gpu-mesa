/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-COMP

/* 非对齐派发的降低：在计算着色器的入口处加一条比较，gl_GlobalInvocationID.x
 * 不小于派发给出的调用者个数时直接返回。
 *
 * 公共 BVH 构建代码（mesa:src/vulkan/runtime/vk_acceleration_structure.c）经
 * vk_device 的 cmd_dispatch_unaligned 钩子派发叶结点、莫顿码与 LBVH 的着色器，
 * 调用者个数是图元数或结点数，不是工作组大小的倍数；这几份管线带
 * VK_PIPELINE_CREATE_2_UNALIGNED_DISPATCH_BIT_MESA 创建。着色器按"恰好有这么多
 * 调用者"写成，叶结点与莫顿码两份不判越界。硬件的计算作业以工作组为单位，
 * 最后一组里多出的调用者由这一步降低挡掉。
 *
 * 做法照 ANV 的 mesa:src/intel/vulkan/anv_nir_lower_unaligned_dispatch.c。与 ANV
 * 不同处：调用者个数从推常量区里的驱动 sysval 读（sysval_base 加 limit_offset
 * 处的一个 32 位字），不是 Intel 的内联数据。
 *
 * 比较用的调用者号是"硬件的全局调用号 + 基工作组号 × 工作组大小"：panfrost 的编译器
 * 选项 has_cs_global_id 为真，硬件的全局调用号从本次派发（或拆片派发的这一片）的
 * 0 号工作组算起，与驱动预处理对 gl_GlobalInvocationID 的降低相同。基工作组号与
 * 工作组大小随后由驱动的 sysval 降低换成 sysval 或常数。
 *
 * 调用方在这一步之后要做 nir_lower_returns（入口处的 return 换成结构化控制流）。
 * 本文件不依赖架构。
 */

#include <stdbool.h>
#include <stdint.h>

/* nir_builder.h 的一处缩进在 clang 下报 -Wmisleading-indentation（上游的写法，与本
 * 文件无关）；其它包含它的文件同样在包含处关掉这一条。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

bool panvk_nir_lower_unaligned_dispatch(nir_shader *shader,
                                        uint32_t sysval_base,
                                        uint32_t limit_offset);

bool
panvk_nir_lower_unaligned_dispatch(nir_shader *shader, uint32_t sysval_base,
                                   uint32_t limit_offset)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(shader);
   nir_builder b = nir_builder_at(nir_before_impl(impl));

   /* 本步在驱动预处理之后运行，预处理的 nir_lower_compute_system_values 已经给原有的
    * 调用者号加过基工作组号。这里直接写出同一算式（硬件的全局调用号 + 基工作组号 ×
    * 工作组大小），不再运行那一步降低：再运行一次会给原有的调用者号重复加一次。 */
   nir_def *hw_x = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0);
   nir_def *base_x = nir_channel(&b, nir_load_base_workgroup_id(&b, 32), 0);
   nir_def *size_x = nir_channel(&b, nir_load_workgroup_size(&b), 0);
   nir_def *global_x = nir_iadd(&b, hw_x, nir_imul(&b, base_x, size_x));
   nir_def *limit = nir_load_push_constant(
      &b, 1, 32, nir_imm_int(&b, (int32_t)limit_offset), .base = sysval_base);

   nir_push_if(&b, nir_uge(&b, global_x, limit));
   {
      nir_jump(&b, nir_jump_return);
   }
   nir_pop_if(&b, NULL);

   return nir_progress(true, impl, nir_metadata_none);
}
