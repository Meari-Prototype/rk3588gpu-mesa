/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 驱动的准备内核：一次网格绘制开头在 GPU 上算本次绘制的组数与批计划，写进 GPU 队列
 * poly heap 起点的控制块。
 *
 * 只从控制块读参数（heap 起点 + offsetof），除 heap 描述符单元的地址外不读 sysval。
 * 直接绘制与间接绘制、网格批与任务批因此共用同一份内核：命令流在每一批之前把参数写
 * 进控制块，作业再读。
 *
 * 两支的判定与算式：
 *   - DRAW：读 grid 三轴组数，按组数规则（与 panvk_mesh_emit_count 同一判定）算本次
 *     绘制的组数写 total，再按 plan_B 写 plan_n = ceil(total ÷ plan_B) 与
 *     plan_last = total − (plan_n − 1) × plan_B；
 *   - AFTER_TASK：读任务主段原子加到 mesh_total 的组数，按 plan_B 写同一份批计划。
 *   组数与批计划的 NIR 由 panvk_nir_mesh_plan.h 生成，判定与 panvk_mesh_plan.h 的
 *   panvk_mesh_emit_count、panvk_mesh_batch_plan 相同，由单测逐值对照。
 *
 * 合成的 NIR 不依赖 PAN_ARCH，也不碰 Vulkan 对象。控制块的偏移仍只从
 * panvk_mesh_plan.h 取，这里只按 offsetof 读或写字段。
 */
// 文档：VK-GTS-MESH

#include "panvk_nir_mesh_setup.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

/* mesa 的 nir_builder.h 有一处缩进告警，与本文件无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "panvk_mesh_plan.h"
#include "panvk_nir_mesh_plan.h"
#include "poly/geometry.h"

/* 内核在调试输出里的名字。 */
#define PANVK_MESH_SETUP_NAME "panvk mesh setup"

/* 控制块一个字段的地址：heap 起点 + offsetof。偏移留在 iadd 的立即数里，单测按它
 * 核对读或写的是哪个字段。 */
static nir_def *
ctrl_address(nir_builder *b, nir_def *heap, size_t off)
{
   return nir_iadd_imm(b, heap, off);
}

static nir_def *
ctrl_load_u32(nir_builder *b, nir_def *heap, size_t off)
{
   return nir_load_global(b, 1, 32, ctrl_address(b, heap, off), .align_mul = 4);
}

static void
ctrl_store_u32(nir_builder *b, nir_def *heap, size_t off, nir_def *value)
{
   nir_store_global(b, value, ctrl_address(b, heap, off),
                    .write_mask = nir_component_mask(1), .align_mul = 4);
}

/* 批计划：批数与末批组数的算式由 panvk_nir_mesh_plan.h 的
 * panvk_nir_mesh_batch_plan 生成，判定与 panvk_mesh_batch_plan 相同；这里只把两个值
 * 写进控制块。 */
static void
store_batch_plan(nir_builder *b, nir_def *heap, nir_def *total, nir_def *batch)
{
   nir_def *plan_n;
   nir_def *plan_last;

   panvk_nir_mesh_batch_plan(b, total, batch, &plan_n, &plan_last);

   ctrl_store_u32(b, heap, offsetof(struct panvk_mesh_ctrl, plan_n), plan_n);
   ctrl_store_u32(b, heap, offsetof(struct panvk_mesh_ctrl, plan_last),
                  plan_last);
}

nir_shader *
panvk_nir_build_mesh_setup(const struct nir_shader_compiler_options *options,
                           const struct panvk_mesh_sysval_loader *loader)
{
   assert(loader != NULL && loader->load != NULL);

   nir_builder b =
      nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, options,
                                     PANVK_MESH_SETUP_NAME);
   nir_shader *s = b.shader;

   /* 一个工作组、一个调用：控制块只有一份，组数与批计划只算一次。 */
   s->info.workgroup_size[0] = 1;
   s->info.workgroup_size[1] = 1;
   s->info.workgroup_size[2] = 1;

   /* heap 描述符单元的 base 字段保存 heap 本体的起点，命令流在执行时补写。 */
   nir_def *cell =
      loader->load(&b, PANVK_MESH_SYSVAL_HEAP_CELL, 64, loader->data);

   nir_def *heap = nir_load_global(
      &b, 1, 64, nir_iadd_imm(&b, cell, offsetof(struct poly_heap, base)),
      .align_mul = 8);

   nir_def *mode =
      ctrl_load_u32(&b, heap, offsetof(struct panvk_mesh_ctrl, mode));
   nir_def *batch =
      ctrl_load_u32(&b, heap, offsetof(struct panvk_mesh_ctrl, plan_B));

   nir_if *if_draw =
      nir_push_if(&b, nir_ieq_imm(&b, mode, PANVK_MESH_SETUP_DRAW));

   {
      /* DRAW：派发的三轴组数按组数规则算成本次绘制的组数。直接绘制时 CPU 也算同一
       * 份；间接绘制与任务网格的组数只有 GPU 知道。 */
      const size_t grid_off = offsetof(struct panvk_mesh_ctrl, grid);
      nir_def *x = ctrl_load_u32(&b, heap, grid_off);
      nir_def *y = ctrl_load_u32(&b, heap, grid_off + sizeof(uint32_t));
      nir_def *z = ctrl_load_u32(&b, heap, grid_off + 2 * sizeof(uint32_t));
      nir_def *total = panvk_nir_mesh_emit_count(&b, x, y, z);

      ctrl_store_u32(&b, heap, offsetof(struct panvk_mesh_ctrl, total), total);
      store_batch_plan(&b, heap, total, batch);
   }

   nir_push_else(&b, if_draw);

   {
      /* AFTER_TASK：本次绘制的组数是任务批派生的网格组数之和，任务主段已经原子加到
       * mesh_total；这里只按网格一批的组数分批。 */
      nir_if *if_after_task = nir_push_if(
         &b, nir_ieq_imm(&b, mode, PANVK_MESH_SETUP_AFTER_TASK));

      {
         nir_def *total = ctrl_load_u32(
            &b, heap, offsetof(struct panvk_mesh_ctrl, mesh_total));

         store_batch_plan(&b, heap, total, batch);
      }

      /* 其余取值什么都不写：命令流只写上面两种模式。 */
      nir_pop_if(&b, if_after_task);
   }

   nir_pop_if(&b, if_draw);

   return s;
}
