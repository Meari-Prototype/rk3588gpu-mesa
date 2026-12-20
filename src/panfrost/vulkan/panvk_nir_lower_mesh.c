/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 网格着色器主段的 NIR 降低：把应用的网格着色器降成计算着色器，输出按
 * panvk_mesh_layout.h 的布局写进 GPU 队列 poly heap 上的输出槽。
 *
 * 降低前后的对应关系：
 *    - SetMeshOutputsEXT 的两个数量 → 共享内存里的两个字，末尾由本地调用号 0 写进
 *      槽头。未调用时是 0：组的槽头里不能留上一批的旧数量。
 *    - gl_WorkGroupID → 按"本批第一个网格组的线性号 + 派发的工作组号.x"还原成应用
 *      的三轴组号。每批按一维的线性组号派发，应用网格是三轴的；全局调用号由还原后
 *      的组号算出。有任务段时线性号先在任务记录的累计组数上二分查找，组号取自命中
 *      的记录（任务段派生的网格可能每个任务不同）。
 *    - gl_NumWorkGroups → 应用派发的组数；有任务段时取命中记录的三个数。
 *    - gl_DrawID 与 gl_ViewIndex → 控制块的 draw_id、view_index。网格主段与任务主段
 *      都按一维网格以 RUN_COMPUTE 派发，这两个值取不到 preload 里的那一份。
 *    - 每顶点与每图元输出 → 全局内存写：heap 起点 + 槽区起点 + 本组槽起点 + 布局
 *      偏移 + 间接偏移 × 16 + 分量 × 4。
 *    - 剔除位 → 程序开头由本地调用号 0 把本组每个图元的剔除字写成 0；应用写
 *      gl_CullPrimitiveEXT 时随后覆盖成 0 或 1。
 *    - 应用的工作组屏障 → 内存模式加上全局内存：输出数组降低之后在全局内存里。
 *    - 末尾在槽头之后写本组的顶点数（图元数 × 每图元顶点数）到顶点数数组，并把
 *      同一个值加到控制块的 rast_vertices、把工作组调用数与图元数加到两条查询的
 *      地址上。
 *    - 有任务段时读 payload 的指令 → 对命中记录里 payload 的全局内存读。
 *
 * 本次绘制与当前批的参数都从网格控制块读（heap 起点的 struct panvk_mesh_ctrl，
 * 字段偏移见 panvk_mesh_plan.h），由命令流在每一批之前写；sysval 只剩 heap 描述
 * 单元一项。
 *
 * 合成的 NIR 不依赖 PAN_ARCH，也不碰 Vulkan 对象。sysval 取自调用方给的回调：驱动
 * 传图形 sysval，离线单测传常数。每条输出写的槽内常量偏移放在最外层 iadd 的立即数
 * 里，单测按它核对写落在布局的哪个槽。
 */
// 文档：VK-GTS-MESH

#include "panvk_nir_lower_mesh.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>

/* mesa 的 nir_builder.h 有一处缩进告警，与本文件无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "poly/geometry.h"
#include "util/log.h"
#include "util/ralloc.h"
#include "util/u_math.h"

#include "panvk_mesh_plan.h"
#include "panvk_nir_mesh_plan.h"

/* 一个工作组的调用数上限，与报出的 maxMeshWorkGroupInvocations 相同（见
 * panvk_mesh_caps.h）：主段是普通计算作业，受 maxComputeWorkGroupInvocations
 * 限制，Mali 的子组宽 16，128 个调用正好是 8 个子组。 */
#define PANVK_MESH_MAX_INVOCATIONS 128

/* 两个计数字在共享内存里占 8 字节：顶点数、图元数各一个 32 位字。 */
#define PANVK_MESH_COUNT_BYTES 8

/* 硬件的共享内存上限（maxComputeSharedMemorySize）。报出的 maxMeshSharedMemorySize
 * 是 28672，应用最多用这么多，加上本实现的 8 字节仍在硬件上限之内。 */
#define PANVK_MESH_SHARED_MEMORY_LIMIT 32768

struct lower_mesh_state {
   struct panvk_mesh_layout *layout;
   const struct panvk_mesh_sysval_loader *loader;

   /* heap 本体起点：poly_heap 描述符单元的 base 字段。 */
   nir_def *heap_base;

   /* 派发的工作组号与它的 .x（批内组号）。这一条指令留着不换：应用的三轴组号由它
    * 还原，槽地址取它的 .x。 */
   nir_def *dispatched;
   nir_def *group;

   /* 有任务段时编译的是接任务段的那一份：组号与组数按任务记录还原，payload 从记录
    * 读；没有任务段时产出的值是 0。两种编成不同的二进制。 */
   bool has_task;

   /* 控制块里与本段有关的三项：输出槽区起点、顶点数数组起点、本批第一个网格组的
    * 线性号在还原时读。 */
   nir_def *slots_off;
   nir_def *vcount_off;

   /* 应用看到的三轴组号与组数，开头按控制块或任务记录算一次，工作组号与组数的读
    * 都换成它们。 */
   nir_def *app_id;
   nir_def *workgroups;

   /* 有任务段时命中的任务记录起点（heap 起点 + task_off + 记录号 × 步长），
    * payload 的读与记录的还原都从这里算。 */
   nir_def *task_record;

   /* 工作组的调用数（工作组大小之三轴之积），查询计数用。 */
   unsigned invocations;

   /* 共享内存里两个计数字的字节偏移。 */
   unsigned count_vtx_offs;
   unsigned count_prm_offs;

   /* 索引是不是 NV 网格的扁平 uint 数组（图元 × 每图元顶点数 + 角）。 */
   bool flat_primitive_indices;

   /* 同一个槽的分量类型不一致时只写一次详细日志。 */
   bool vtx_type_logged[PANVK_MESH_MAX_SLOTS];
   bool prim_type_logged[PANVK_MESH_MAX_SLOTS];
};

static bool
reject_reason_set(nir_shader *nir, const char **reject_reason, const char *fmt,
                  ...)
{
   va_list args;

   va_start(args, fmt);
   *reject_reason = ralloc_vasprintf(nir, fmt, args);
   va_end(args);

   /* 原因串用英文：程序输出经 ssh 传回时中文会乱码。 */
   return false;
}

static nir_def *
load_sysval(nir_builder *b, const struct lower_mesh_state *st,
            enum panvk_mesh_sysval sysval, unsigned bit_size)
{
   return st->loader->load(b, sysval, bit_size, st->loader->data);
}

/* 降低前的检查：输出上限、工作组大小、读输出、NV 网格的图元数输出、输出图元
 * 类型，最后按输出掩码建布局（算不出时只剩槽数超过上限一条）。 */
static bool
check_shader(nir_shader *nir, struct panvk_mesh_layout *layout,
             const char **reject_reason)
{
   const unsigned max_vtx = nir->info.mesh.max_vertices_out;
   const unsigned max_prm = nir->info.mesh.max_primitives_out;

   if (max_vtx == 0 || max_vtx > PANVK_MESH_MAX_OUTPUT_VERTICES) {
      return reject_reason_set(
         nir, reject_reason,
         "max_vertices_out is %u, the driver supports 1 to %u", max_vtx,
         PANVK_MESH_MAX_OUTPUT_VERTICES);
   }

   if (max_prm == 0 || max_prm > PANVK_MESH_MAX_OUTPUT_PRIMITIVES) {
      return reject_reason_set(
         nir, reject_reason,
         "max_primitives_out is %u, the driver supports 1 to %u", max_prm,
         PANVK_MESH_MAX_OUTPUT_PRIMITIVES);
   }

   const unsigned wg_threads = nir->info.workgroup_size[0] *
                               nir->info.workgroup_size[1] *
                               nir->info.workgroup_size[2];

   if (wg_threads > PANVK_MESH_MAX_INVOCATIONS) {
      return reject_reason_set(
         nir, reject_reason,
         "workgroup size %u x %u x %u is %u invocations, at most %u",
         nir->info.workgroup_size[0], nir->info.workgroup_size[1],
         nir->info.workgroup_size[2], wg_threads,
         PANVK_MESH_MAX_INVOCATIONS);
   }

   if (nir->info.outputs_written & VARYING_BIT_PRIMITIVE_COUNT) {
      return reject_reason_set(
         nir, reject_reason,
         "output location %u is the NV mesh primitive count, only the EXT "
         "mesh interface is supported",
         VARYING_SLOT_PRIMITIVE_COUNT);
   }

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            switch (intr->intrinsic) {
            case nir_intrinsic_load_per_vertex_output:
            case nir_intrinsic_load_per_primitive_output:
            case nir_intrinsic_load_output:
               return reject_reason_set(
                  nir, reject_reason,
                  "the mesh shader reads its own output (%s at location %u)",
                  nir_intrinsic_infos[intr->intrinsic].name,
                  nir_intrinsic_io_semantics(intr).location);

            case nir_intrinsic_store_per_vertex_output:
            case nir_intrinsic_store_per_primitive_output:
               /* 槽里每个分量一个 32 位字：更宽的值写不下。 */
               if (nir_src_bit_size(intr->src[0]) > 32) {
                  return reject_reason_set(
                     nir, reject_reason,
                     "%s writes %u-bit values at location %u, mesh outputs are "
                     "at most 32 bits",
                     nir_intrinsic_infos[intr->intrinsic].name,
                     nir_src_bit_size(intr->src[0]),
                     nir_intrinsic_io_semantics(intr).location);
               }
               break;

            default:
               break;
            }
         }
      }
   }

   uint32_t prim_verts;

   switch (nir->info.mesh.primitive_type) {
   case MESA_PRIM_POINTS:
      prim_verts = 1;
      break;
   case MESA_PRIM_LINES:
      prim_verts = 2;
      break;
   case MESA_PRIM_TRIANGLES:
      prim_verts = 3;
      break;
   default:
      return reject_reason_set(
         nir, reject_reason,
         "output primitive type %u is not points, lines or triangles",
         nir->info.mesh.primitive_type);
   }

   if (!panvk_mesh_layout_init(layout, nir->info.outputs_written,
                               nir->info.per_primitive_outputs, max_vtx,
                               max_prm, prim_verts)) {
      /* 输出上限与每图元顶点数上面已经查过，这里只剩两侧槽数超过 32 一条。 */
      return reject_reason_set(
         nir, reject_reason,
         "the output masks (outputs 0x%016" PRIx64 ", per-primitive 0x%016"
         PRIx64 ") need more than %u slots on one side",
         nir->info.outputs_written, nir->info.per_primitive_outputs,
         PANVK_MESH_MAX_SLOTS);
   }

   return true;
}

/* 记下一个槽的分量类型。16 位由布局记到掩码里。同一槽出现两种类型时保留第一次
 * 的，并写一行详细日志。 */
static void
record_type(struct lower_mesh_state *st, nir_shader *nir, bool prim,
            unsigned index, nir_alu_type type)
{
   nir_alu_type *types = prim ? st->layout->prim_types : st->layout->vtx_types;
   bool *logged = prim ? st->prim_type_logged : st->vtx_type_logged;

   if (types[index] == nir_type_invalid) {
      if (prim)
         panvk_mesh_layout_set_prim_type(st->layout, index, type);
      else
         panvk_mesh_layout_set_vtx_type(st->layout, index, type);
      return;
   }

   if (types[index] != type && !logged[index]) {
      logged[index] = true;
      mesa_logd("panvk: mesh shader '%s': %s slot %u is written with type %u "
                "and %u, the first one is used",
                nir->info.name ? nir->info.name : "unnamed",
                prim ? "primitive" : "vertex", index, (unsigned)types[index],
                (unsigned)type);
   }
}

/* 遍历输出写，按槽记下分量类型。索引与剔除位不在布局的槽里，不记。 */
static void
collect_output_types(nir_shader *nir, struct lower_mesh_state *st)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            const bool vertex =
               intr->intrinsic == nir_intrinsic_store_per_vertex_output;

            if (!vertex &&
                intr->intrinsic != nir_intrinsic_store_per_primitive_output)
               continue;

            const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);

            if (!vertex && (sem.location == VARYING_SLOT_PRIMITIVE_INDICES ||
                            sem.location == VARYING_SLOT_CULL_PRIMITIVE))
               continue;

            const int base =
               vertex ? panvk_mesh_vtx_slot_index(st->layout, sem.location)
                      : panvk_mesh_prim_slot_index(st->layout, sem.location);

            /* 输出掩码就是从这些写算出来的：查不到只可能是槽数超过上限，前面
             * 已经拒绝过。 */
            assert(base >= 0);
            if (base < 0)
               continue;

            const nir_src *off = nir_get_io_offset_src(intr);
            const nir_alu_type type = nir_intrinsic_src_type(intr);

            if (nir_src_is_const(*off)) {
               record_type(st, nir, !vertex,
                           (unsigned)base + nir_src_as_uint(*off), type);
            } else {
               /* 间接偏移跨变量占的整段槽，整段都是同一种类型。 */
               const unsigned slots = MAX2(sem.num_slots, 1);

               for (unsigned i = 0; i < slots; i++)
                  record_type(st, nir, !vertex, (unsigned)base + i, type);
            }
         }
      }
   }
}

/* 共享内存里一个计数字的读与写。字节偏移放在地址源里，intrinsic 的 base 留 0：
 * bifrost 后端发 load_shared、store_shared 时只取地址源，不读 base（见
 * src/panfrost/compiler/bifrost/bifrost_compile.c 的 bi_emit_load、bi_emit_store），
 * 偏移写在 base 里时两个计数字都落到共享内存的第 0 字，与应用自己的共享变量重叠。
 * 应用的共享变量由 nir_lower_explicit_io 降成同样的形状（偏移在地址源、base 为 0）。 */
static void
store_count_word(nir_builder *b, nir_def *value, unsigned offset_B)
{
   nir_store_shared(b, value, nir_imm_int(b, offset_B), .align_mul = 4);
}

static nir_def *
load_count_word(nir_builder *b, unsigned offset_B)
{
   return nir_load_shared(b, 1, 32, nir_imm_int(b, offset_B), .align_mul = 4);
}

/* SetMeshOutputsEXT 的两个数量进共享内存。两个数都取第一个调用者的值；任一个为 0
 * 时两个都置 0（规范：发出 0 个顶点或 0 个图元的组什么都不发出）。 */
static void
lower_counts(nir_shader *nir, struct lower_mesh_state *st)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_set_vertex_and_primitive_count)
               continue;

            nir_builder b = nir_builder_at(nir_before_instr(instr));

            nir_def *num_vtx = nir_read_first_invocation(&b, intr->src[0].ssa);
            nir_def *num_prm = nir_read_first_invocation(&b, intr->src[1].ssa);
            nir_def *zero = nir_imm_int(&b, 0);
            nir_def *either_zero =
               nir_ieq(&b, nir_umin(&b, num_vtx, num_prm), zero);

            num_vtx = nir_bcsel(&b, either_zero, zero, num_vtx);
            num_prm = nir_bcsel(&b, either_zero, zero, num_prm);

            store_count_word(&b, num_vtx, st->count_vtx_offs);
            store_count_word(&b, num_prm, st->count_prm_offs);

            nir_instr_remove(instr);
         }
      }
   }
}

/* 全局调用号 = 工作组号 × 工作组大小 + 本地调用号，按分量算（Vulkan 的定义）。
 * 这里用的是派发的工作组号；随后工作组号换成应用的三轴组号，全局调用号因此跟着
 * 换成按应用的组号算出来的值。
 *
 * panfrost 的编译器选项 has_cs_global_id 为真，驱动的预处理已经给全局调用号加过
 * 一项 base_workgroup_id × 工作组大小；本条只换里层的 load_global_invocation_id，
 * 外加的那一项不动。 */
static void
lower_global_invocation_id(nir_shader *nir)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_global_invocation_id)
               continue;

            nir_builder b = nir_builder_at(nir_before_instr(instr));

            const unsigned bit_size = intr->def.bit_size;
            nir_def *group_id =
               nir_u2uN(&b, nir_load_workgroup_id(&b), bit_size);
            nir_def *group_size =
               nir_u2uN(&b, nir_load_workgroup_size(&b), bit_size);
            nir_def *local_id =
               nir_u2uN(&b, nir_load_local_invocation_id(&b), bit_size);

            nir_def *global = nir_iadd(&b, nir_imul(&b, group_id, group_size),
                                       local_id);

            nir_def_replace(&intr->def, global);
         }
      }
   }
}

/* 控制块里的一个字段：heap 起点 + 字段偏移。控制块在 heap 本体的起点，字段的次序
 * 与偏移由 panvk_mesh_plan.h 的 struct panvk_mesh_ctrl 唯一定义。 */
static nir_def *
load_ctrl(nir_builder *b, const struct lower_mesh_state *st, size_t field_off,
          unsigned num_components, unsigned bit_size)
{
   return nir_load_global(b, num_components, bit_size,
                          nir_iadd_imm(b, st->heap_base, field_off),
                          .align_mul = bit_size / 8);
}

/* 控制块里的一个 32 位字段。 */
static nir_def *
ctrl_u32(nir_builder *b, const struct lower_mesh_state *st, size_t field_off)
{
   return load_ctrl(b, st, field_off, 1, 32);
}

/* 线性组号还原成应用的三轴组号：x 最快、其次 y、最后 z。与 panvk_mesh_lin_to_xyz
 * 是同一算式；除数来自控制块或任务记录，是运行时的值。 */
static nir_def *
lin_to_xyz(nir_builder *b, nir_def *lin, nir_def *gx, nir_def *gy)
{
   nir_def *qx = nir_udiv(b, lin, gx);

   return nir_vec3(b, nir_umod(b, lin, gx), nir_umod(b, qx, gy),
                   nir_udiv(b, qx, gy));
}

/* 没有任务段：本批按一维的线性组号派发，线性号 = 控制块的 mesh_first + 派发的工作
 * 组号.x；三轴组号按控制块的 grid 还原，组数就是 grid。 */
static void
lower_plain_group(nir_builder *b, struct lower_mesh_state *st)
{
   nir_def *grid =
      load_ctrl(b, st, offsetof(struct panvk_mesh_ctrl, grid), 3, 32);
   nir_def *first = ctrl_u32(b, st, offsetof(struct panvk_mesh_ctrl, mesh_first));

   st->workgroups = grid;
   st->app_id = lin_to_xyz(b, nir_iadd(b, first, st->group),
                           nir_channel(b, grid, 0), nir_channel(b, grid, 1));
}

/* 有任务段：本批的网格组由本批的任务记录派生，每个任务记录派生的组数不同。
 *
 * 先在 [0, task_groups) 的任务记录第 3 字（累计值）上二分查找累计值大于 L 的第一
 * 条记录，L 是本批第一个网格组的线性号加派发的工作组号.x。判定与
 * panvk_mesh_find_first_greater 相同：中项的累计值大于 L 时把上界移到中项，否则把
 * 下界移到中项之后。上下界放进循环头部的 phi，循环写成 nir_loop；一批不超过 1023
 * 条记录，最多 10 轮。
 *
 * 本地号 = L − 前一条的累计值，三轴组号按命中记录的 x、y 还原（记录的三个字是派生
 * 的网格），payload 从命中记录的头之后读。 */
static void
lower_task_group(nir_builder *b, struct lower_mesh_state *st)
{
   nir_def *task_off = ctrl_u32(b, st, offsetof(struct panvk_mesh_ctrl, task_off));
   nir_def *task_stride =
      ctrl_u32(b, st, offsetof(struct panvk_mesh_ctrl, task_stride));
   nir_def *task_groups =
      ctrl_u32(b, st, offsetof(struct panvk_mesh_ctrl, task_groups));
   nir_def *lin = nir_iadd(
      b, ctrl_u32(b, st, offsetof(struct panvk_mesh_ctrl, mesh_first)),
      st->group);

   /* 上界取 task_groups - 1。本批有网格组时 task_groups 至少是 1，这里仍按不小于
    * 1 夹一次：控制块写入 0 时循环直接结束，不会读到任务区之外。 */
   nir_def *hi_init =
      nir_iadd_imm(b, nir_umax_imm(b, task_groups, 1), -1);
   nir_def *lo_init = nir_imm_int(b, 0);

   /* 上下界放进循环头部的 phi。初值与回边的来源在循环建好之后按循环在控制流里
    * 的位置补上。 */
   nir_phi_instr *lo_phi = nir_phi_instr_create(b->shader);
   nir_def_init(&lo_phi->instr, &lo_phi->def, 1, 32);

   nir_phi_instr *hi_phi = nir_phi_instr_create(b->shader);
   nir_def_init(&hi_phi->instr, &hi_phi->def, 1, 32);

   nir_def *next_lo = NULL;
   nir_def *next_hi = NULL;

   nir_loop *loop = nir_push_loop(b);
   {
      nir_def *lo = &lo_phi->def;
      nir_def *hi = &hi_phi->def;

      /* 上下界重合时就是要找的记录。 */
      nir_break_if(b, nir_uge(b, lo, hi));

      nir_def *mid = nir_ushr_imm(b, nir_iadd(b, lo, hi), 1);
      nir_def *count_off =
         nir_iadd(b, task_off, nir_imul(b, mid, task_stride));
      nir_def *count = nir_load_global(
         b, 1, 32,
         nir_iadd(b, st->heap_base,
                  nir_u2u64(b, nir_iadd_imm(b, count_off,
                                            PANVK_MESH_TASK_COUNT_OFF))),
         .align_mul = 4);
      nir_def *greater = nir_ult(b, lin, count);

      next_lo = nir_bcsel(b, greater, lo, nir_iadd_imm(b, mid, 1));
      next_hi = nir_bcsel(b, greater, mid, hi);
   }

   nir_pop_loop(b, loop);

   /* 两个 phi 放在循环体的第一块：初值从前一块进，回边的来源是循环体的最后一块。
    * 插完把游标放回循环之后，记录还原与 payload 的地址都不在循环里。 */
   nir_block *header = nir_loop_first_block(loop);
   nir_block *back_edge = nir_loop_last_block(loop);
   nir_block *preheader = nir_cf_node_as_block(nir_cf_node_prev(&loop->cf_node));

   nir_phi_instr_add_src(lo_phi, preheader, lo_init);
   nir_phi_instr_add_src(hi_phi, preheader, hi_init);
   nir_phi_instr_add_src(lo_phi, back_edge, next_lo);
   nir_phi_instr_add_src(hi_phi, back_edge, next_hi);

   nir_cursor after_loop = b->cursor;

   b->cursor = nir_before_block(header);
   nir_builder_instr_insert(b, &lo_phi->instr);
   b->cursor = nir_after_instr(&lo_phi->instr);
   nir_builder_instr_insert(b, &hi_phi->instr);

   b->cursor = after_loop;

   nir_def *task = &lo_phi->def;

   /* 命中记录的起点。 */
   st->task_record = nir_iadd(
      b, st->heap_base,
      nir_u2u64(b, nir_iadd(b, task_off, nir_imul(b, task, task_stride))));

   /* 前一条的累计值。t 为 0 时读第 0 条（一定在任务区之内）再把值丢掉，省一条
    * 分支。 */
   nir_def *prev_off =
      nir_iadd(b, task_off,
               nir_imul(b, nir_iadd_imm(b, nir_umax_imm(b, task, 1), -1),
                        task_stride));
   nir_def *prev_count = nir_load_global(
      b, 1, 32,
      nir_iadd(b, st->heap_base,
               nir_u2u64(b, nir_iadd_imm(b, prev_off,
                                         PANVK_MESH_TASK_COUNT_OFF))),
      .align_mul = 4);
   nir_def *local =
      nir_isub(b, lin,
               nir_bcsel(b, nir_ieq_imm(b, task, 0), nir_imm_int(b, 0),
                         prev_count));

   /* 记录的头三个字是这条记录派生的网格。 */
   nir_def *dims = nir_load_global(b, 3, 32, st->task_record, .align_mul = 4);

   st->workgroups = dims;
   st->app_id = lin_to_xyz(b, local, nir_channel(b, dims, 0),
                           nir_channel(b, dims, 1));
}

/* 网格组号与组数：无任务段时按控制块的 grid，有任务段时按命中的任务记录。 */
static void
lower_group_ids(nir_builder *b, struct lower_mesh_state *st)
{
   if (st->has_task)
      lower_task_group(b, st);
   else
      lower_plain_group(b, st);
}

static void
lower_workgroup_ids(nir_shader *nir, struct lower_mesh_state *st)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_load_num_workgroups) {
               nir_def_replace(&intr->def, st->workgroups);
            } else if (intr->intrinsic == nir_intrinsic_load_workgroup_id &&
                       &intr->def != st->dispatched) {
               /* 换出开头算过的那一份组号：算式里的读取与新指令都是它自己的，改写
                * 这一条的使用时不会碰到它们。这一条随后删掉。 */
               nir_def_replace(&intr->def, st->app_id);
            }
         }
      }
   }
}

/* gl_DrawID 与 gl_ViewIndex 换成控制块的值。命令流在每次绘制之前写 draw_id；多视图
 * 按视图掩码的每一位重放整次绘制，每次写一个 view_index。网格主段以 RUN_COMPUTE
 * 派发，preload 里没有本次绘制的这两个值。 */
static void
lower_draw_and_view_ids(nir_shader *nir, struct lower_mesh_state *st)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            size_t off;

            if (intr->intrinsic == nir_intrinsic_load_draw_id)
               off = offsetof(struct panvk_mesh_ctrl, draw_id);
            else if (intr->intrinsic == nir_intrinsic_load_view_index)
               off = offsetof(struct panvk_mesh_ctrl, view_index);
            else
               continue;

            nir_builder b = nir_builder_at(nir_before_instr(instr));
            nir_def *value = load_ctrl(&b, st, off, 1, 32);

            nir_def_replace(&intr->def,
                            nir_u2uN(&b, value, intr->def.bit_size));
         }
      }
   }
}

/* 读任务 payload 的指令换成对命中记录里 payload 的全局内存读：地址 = 记录起点 +
 * 头 16 字节 + 变量内偏移。没有任务段时这一阶段读到的 payload 按规范是未写入的值，
 * 降低成 0（与 RADV 的 lower_taskmesh_payload_load 相同）。 */
static void
lower_task_payload_loads(nir_shader *nir, struct lower_mesh_state *st)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_task_payload)
               continue;

            nir_builder b = nir_builder_at(nir_before_instr(instr));
            nir_def *value;

            if (!st->has_task) {
               value = nir_imm_zero(&b, intr->def.num_components,
                                    intr->def.bit_size);
            } else {
               nir_def *off = nir_iadd_imm(
                  &b, intr->src[0].ssa,
                  PANVK_MESH_TASK_PAYLOAD_OFF + nir_intrinsic_base(intr));

               value = nir_load_global(
                  &b, intr->def.num_components, intr->def.bit_size,
                  nir_iadd(&b, st->task_record, nir_u2u64(&b, off)));
            }

            nir_def_replace(&intr->def, value);
         }
      }
   }
}

/* 应用的工作组屏障：输出数组降低之后在全局内存里，原有的内存模式把"输出"换成
 * "全局内存"，作用域至少到工作组。 */
static void
lower_barriers(nir_shader *nir)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_barrier)
               continue;

            const unsigned modes = nir_intrinsic_memory_modes(intr);
            if (!(modes & nir_var_shader_out))
               continue;

            nir_intrinsic_set_memory_modes(
               intr, (modes & ~nir_var_shader_out) | nir_var_mem_global);
            nir_intrinsic_set_memory_scope(
               intr, MAX2(nir_intrinsic_memory_scope(intr), SCOPE_WORKGROUP));
            nir_intrinsic_set_execution_scope(
               intr, MAX2(nir_intrinsic_execution_scope(intr), SCOPE_WORKGROUP));
         }
      }
   }
}

/* 本调用是不是工作组里的第 0 个。 */
static nir_def *
local_invocation_zero(nir_builder *b)
{
   /* 本地调用号 (0,0,0) 就是本地线性调用号 0，不用先算线性号（那要取工作组大小）。 */
   return nir_ball_iequal(b, nir_load_local_invocation_id(b),
                          nir_imm_zero(b, 3, 32));
}

/* 本组槽里的一个地址：
 *
 *   heap 起点 + 槽区起点 + 组号 × 槽大小 [+ 下标 × 步长] + 常量偏移
 *     [+ 间接偏移 × 16]
 *
 * 槽区起点随有无任务段与 payload 大小变化，从控制块读；槽大小是编译期已知的，写成
 * 常数。常量偏移是布局偏移、分量偏移与常量槽偏移之和，总放在最外层 iadd 的立即数
 * 里；单测按它核对地址落在布局的哪个槽。输出写、槽头写与剔除位清零共用这一条。 */
static nir_def *
slot_address(struct lower_mesh_state *st, nir_builder *b, nir_def *index,
             uint32_t index_stride_B, uint32_t const_off, nir_def *extra_off)
{
   nir_def *off = nir_imul_imm(b, st->group, st->layout->slot_B);

   off = nir_iadd(b, off, st->slots_off);

   if (index != NULL)
      off = nir_iadd(b, off, nir_imul_imm(b, index, index_stride_B));

   if (extra_off != NULL)
      off = nir_iadd(b, off, extra_off);

   off = nir_iadd_imm(b, off, const_off);

   return nir_iadd(b, st->heap_base, nir_u2u64(b, off));
}

/* 程序开头：读 heap 本体起点（之后所有输出写从它起算）、派发的工作组号，算一次应用
 * 的三轴组号与组数（组号与组数按控制块或任务记录还原），由本地调用号 0 把两个共享计
 * 数字清零，再接一条工作组屏障。未调用 SetMeshOutputsEXT 的组输出 0 个图元，槽头里
 * 不能留上一批的旧数量。
 *
 * 同一段清零里还要把本组每个图元的剔除字写成 0，必须在下面那条屏障之前。理由：
 * heap 是每条 GPU 队列一块、不复位；应用没写 gl_CullPrimitiveEXT 时该位按规范为
 * false（GLSL_EXT_mesh_shader.txt："If not written to, it defaults to false."），
 * 光栅段无条件读这一字；不清零就会读到上一次绘制留下的 1，丢掉本应画出的图元。
 * 清零排在屏障之前，应用自己的剔除位写随应用代码落在它之后。 */
static void
emit_preamble(nir_shader *nir, struct lower_mesh_state *st)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_at(nir_before_impl(impl));

   nir_def *cell = load_sysval(&b, st, PANVK_MESH_SYSVAL_HEAP_CELL, 64);

   /* 堆描述符单元的 base 字段保存 heap 本体的起点，清零命令流在执行时补写。 */
   st->heap_base = nir_load_global(
      &b, 1, 64,
      nir_iadd_imm(&b, cell, offsetof(struct poly_heap, base)), .align_mul = 8);

   /* 这一条读的是派发的工作组号，工作组号的降低跳过它：应用的组号从它还原，槽地址
    * 取它的 .x。 */
   st->dispatched = nir_load_workgroup_id(&b);
   st->group = nir_channel(&b, st->dispatched, 0);

   /* 槽区与顶点数数组的起点随有无任务段与 payload 大小变化，由命令流在录制时按
    * panvk_mesh_heap_plan 写进控制块。 */
   st->slots_off = ctrl_u32(&b, st, offsetof(struct panvk_mesh_ctrl, slots_off));
   st->vcount_off = ctrl_u32(&b, st, offsetof(struct panvk_mesh_ctrl, vcount_off));

   lower_group_ids(&b, st);

   nir_push_if(&b, local_invocation_zero(&b));
   store_count_word(&b, nir_imm_int(&b, 0), st->count_vtx_offs);
   store_count_word(&b, nir_imm_int(&b, 0), st->count_prm_offs);

   /* 清零本组每个图元的剔除字，条数为编译期的最大图元数。 */
   nir_def *zero = nir_imm_int(&b, 0);

   for (unsigned p = 0; p < st->layout->max_primitives; p++) {
      nir_def *addr = slot_address(st, &b, NULL, 0,
                                   panvk_mesh_prim_cull_offset(st->layout, p),
                                   NULL);

      nir_store_global(&b, zero, addr, .write_mask = 0x1, .align_mul = 4);
   }
   nir_pop_if(&b, NULL);

   nir_barrier(&b, .execution_scope = SCOPE_WORKGROUP,
               .memory_scope = SCOPE_WORKGROUP,
               .memory_semantics = NIR_MEMORY_ACQ_REL,
               .memory_modes = nir_var_mem_shared | nir_var_mem_global);
}

/* 16 位的值按位零扩展成 32 位再写：槽里每个分量一个 32 位字，光栅段读 32 位后取
 * 低 16 位还原。浮点 16 位的位模式同样直接扩展。 */
static nir_def *
widen_store_value(nir_builder *b, nir_def *value)
{
   return value->bit_size == 16 ? nir_u2u32(b, value) : value;
}

static void
lower_vertex_store(nir_builder *b, struct lower_mesh_state *st,
                   nir_intrinsic_instr *intr)
{
   const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   const int index = panvk_mesh_vtx_slot_index(st->layout, sem.location);

   assert(index >= 0);

   const nir_src *off = nir_get_io_offset_src(intr);
   uint32_t const_off = panvk_mesh_vtx_offset(st->layout, 0, (unsigned)index) +
                        nir_intrinsic_component(intr) * 4;
   nir_def *extra_off = NULL;

   if (nir_src_is_const(*off)) {
      const_off += nir_src_as_uint(*off) * PANVK_MESH_SLOT_B;
   } else {
      extra_off = nir_imul_imm(b, off->ssa, PANVK_MESH_SLOT_B);
   }

   nir_def *addr =
      slot_address(st, b, intr->src[1].ssa, st->layout->vtx_stride_B, const_off,
                   extra_off);

   nir_store_global(b, widen_store_value(b, intr->src[0].ssa), addr,
                    .write_mask = nir_intrinsic_write_mask(intr), .align_mul = 4);
}

static void
lower_primitive_store(nir_builder *b, struct lower_mesh_state *st,
                      nir_intrinsic_instr *intr)
{
   const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   const nir_src *off = nir_get_io_offset_src(intr);
   const unsigned component = nir_intrinsic_component(intr);

   nir_def *index = intr->src[1].ssa;
   nir_def *extra_off = NULL;
   nir_def *value = intr->src[0].ssa;
   uint32_t const_off;

   if (sem.location == VARYING_SLOT_PRIMITIVE_INDICES) {
      if (st->flat_primitive_indices) {
         /* NV 网格：索引是扁平的 uint 数组，下标是"图元 × 每图元顶点数 +
          * 角"，先拆成图元与角再定址。 */
         const uint32_t prim_verts = st->layout->prim_verts;

         index = nir_udiv_imm(b, index, prim_verts);
         extra_off = nir_imul_imm(
            b, nir_umod_imm(b, intr->src[1].ssa, prim_verts), 4);
         const_off = st->layout->prim_off_B + component * 4;
      } else {
         const_off = panvk_mesh_prim_index_offset(st->layout, 0) + component * 4;
      }
   } else if (sem.location == VARYING_SLOT_CULL_PRIMITIVE) {
      /* 剔除位写 0 或 1。源是 32 位的布尔，真值不是 1，换成整数 1。 */
      value = nir_bcsel(b, nir_ine_imm(b, value, 0), nir_imm_int(b, 1),
                        nir_imm_int(b, 0));
      const_off = panvk_mesh_prim_cull_offset(st->layout, 0) + component * 4;
   } else {
      const int slot = panvk_mesh_prim_slot_index(st->layout, sem.location);

      assert(slot >= 0);

      const_off =
         panvk_mesh_prim_offset(st->layout, 0, (unsigned)slot) + component * 4;
   }

   if (extra_off == NULL) {
      if (nir_src_is_const(*off))
         const_off += nir_src_as_uint(*off) * PANVK_MESH_SLOT_B;
      else
         extra_off = nir_imul_imm(b, off->ssa, PANVK_MESH_SLOT_B);
   }

   nir_def *addr = slot_address(st, b, index, st->layout->prim_stride_B,
                                const_off, extra_off);

   nir_store_global(b, widen_store_value(b, value), addr,
                    .write_mask = nir_intrinsic_write_mask(intr), .align_mul = 4);
}

static void
lower_output_stores(nir_shader *nir, struct lower_mesh_state *st)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_per_vertex_output &&
                intr->intrinsic != nir_intrinsic_store_per_primitive_output)
               continue;

            nir_builder b = nir_builder_at(nir_before_instr(instr));

            if (intr->intrinsic == nir_intrinsic_store_per_vertex_output)
               lower_vertex_store(&b, st, intr);
            else
               lower_primitive_store(&b, st, intr);

            nir_instr_remove(instr);
         }
      }
   }
}

/* 程序末尾：先接一条工作组屏障（所有调用都到达，计数与输出写都完成），再由本地
 * 调用号 0 把共享内存里的两个数量写进槽头。槽头 16 字节一次写完，后两个字写 0，
 * 与布局的约定一致。
 *
 * 槽头之后写本组的顶点数（图元数 × 每图元顶点数，顶点数或图元数为 0 的组写 0）到
 * 顶点数数组，并把同一个值加到控制块的 rast_vertices：光栅段的光栅化顶点数与顶点号
 * 的归属都从这两处取。最后按查询地址加工作组调用数与图元数，地址为 0 表示这条查询
 * 没开。计数排在所有调用的写之后，屏障已经在前面。
 *
 * 查询面积里的调用数取静态的工作组大小：每个网格工作组加一次，与 RADV 的
 * ms_invocation_query 相同。图元数含被剔除的图元，与 RADV 的 ms_prim_gen_query
 * 同一口径（剔除位是逐图元的，压掉要再加一次前缀和）。 */
static void
emit_tail(nir_shader *nir, struct lower_mesh_state *st)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_at(nir_after_impl(impl));

   nir_barrier(&b, .execution_scope = SCOPE_WORKGROUP,
               .memory_scope = SCOPE_WORKGROUP,
               .memory_semantics = NIR_MEMORY_ACQ_REL,
               .memory_modes = nir_var_mem_shared | nir_var_mem_global);

   nir_push_if(&b, local_invocation_zero(&b));
   {
      nir_def *num_vtx = load_count_word(&b, st->count_vtx_offs);
      nir_def *num_prm = load_count_word(&b, st->count_prm_offs);
      nir_def *header = nir_vec4(&b, num_vtx, num_prm, nir_imm_int(&b, 0),
                                 nir_imm_int(&b, 0));
      nir_def *addr = slot_address(st, &b, NULL, 0, 0, NULL);

      nir_store_global(&b, header, addr, .write_mask = 0xf, .align_mul = 4);

      /* 本组压缩后的顶点数。每图元顶点数是编译期的常数，写成显式的乘法：k 为 1 时
       * 也要留下乘数，单测按它核对布局的每图元顶点数。 */
      nir_def *zero = nir_imm_int(&b, 0);
      nir_def *no_output = nir_ior(&b, nir_ieq(&b, num_vtx, zero),
                                   nir_ieq(&b, num_prm, zero));
      nir_def *verts = nir_bcsel(
         &b, no_output, zero,
         nir_imul(&b, num_prm, nir_imm_int(&b, st->layout->prim_verts)));

      /* 顶点数数组第 g 项：g 是本批内的组号，数组从控制块的 vcount_off 起、每组
       * 一个 32 位字。 */
      nir_def *vcount_addr = nir_iadd(
         &b, st->heap_base,
         nir_u2u64(&b, nir_iadd(&b, nir_imul_imm(&b, st->group, 4),
                                st->vcount_off)));

      nir_store_global(&b, verts, vcount_addr, .align_mul = 4);

      /* 本网格批压缩后的顶点数：光栅段的顶点数寄存器取它。 */
      nir_global_atomic(
         &b, 32,
         nir_iadd_imm(&b, st->heap_base,
                      offsetof(struct panvk_mesh_ctrl, rast_vertices)),
         verts, .atomic_op = nir_atomic_op_iadd);

      /* 网格段的工作组调用数。 */
      nir_def *inv_addr =
         load_ctrl(&b, st, offsetof(struct panvk_mesh_ctrl, mesh_inv_addr), 1, 64);

      nir_push_if(&b, nir_ine(&b, inv_addr, nir_imm_zero(&b, 1, 64)));
      nir_global_atomic(&b, 64, inv_addr,
                        nir_imm_intN_t(&b, st->invocations, 64),
                        .atomic_op = nir_atomic_op_iadd);
      nir_pop_if(&b, NULL);

      /* 网格段生成的图元数。 */
      nir_def *prims_addr = load_ctrl(
         &b, st, offsetof(struct panvk_mesh_ctrl, mesh_prims_addr), 1, 64);

      nir_push_if(&b, nir_ine(&b, prims_addr, nir_imm_zero(&b, 1, 64)));
      nir_global_atomic(&b, 64, prims_addr, nir_u2u64(&b, num_prm),
                        .atomic_op = nir_atomic_op_iadd);
      nir_pop_if(&b, NULL);
   }
   nir_pop_if(&b, NULL);
}

/* 改成计算阶段：工作组大小取应用网格的，其余输入与输出信息清零，去掉已经写完的
 * 输出变量，重新收集一次。 */
static void
finish_shader(nir_shader *nir)
{
   const unsigned workgroup_size[3] = {
      nir->info.workgroup_size[0],
      nir->info.workgroup_size[1],
      nir->info.workgroup_size[2],
   };

   nir->info.stage = MESA_SHADER_COMPUTE;
   nir->info.next_stage = MESA_SHADER_NONE;
   memset(&nir->info.cs, 0, sizeof(nir->info.cs));
   nir->info.workgroup_size[0] = workgroup_size[0];
   nir->info.workgroup_size[1] = workgroup_size[1];
   nir->info.workgroup_size[2] = workgroup_size[2];
   nir->info.workgroup_size_variable = false;
   nir->info.inputs_read = 0;
   nir->info.outputs_written = 0;
   nir->info.outputs_read = 0;
   nir->info.has_transform_feedback_varyings = false;
   nir->xfb_info = NULL;

   /* nir_lower_io 把输出写改成 intrinsic 之后，原有的 deref 指令没有人再用，却让
    * remove_dead_variables 以为输出变量还活着；先删掉不再使用的指令与 deref，再去
    * 掉已经写完的输出变量与已经换成全局读的任务 payload 变量，最后按计算阶段重新
    * 收集一次。payload 变量不删的话，计算阶段带着 task_payload 变量过不了校验。 */
   nir_opt_dce(nir);
   nir_remove_dead_variables(nir, nir_var_shader_out, NULL);
   nir_remove_dead_variables(nir, nir_var_mem_task_payload, NULL);
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
}

/* 降低之后调试构建的断言：网格的输出指令、任务 payload 的读与原有的系统值读法都
 * 不再留下。留下的一条 load_workgroup_id 是开头那条派发组号，只许取它的 .x（批内
 * 组号）。 */
static void
check_lowered(nir_shader *nir)
{
#ifndef NDEBUG
   unsigned workgroup_ids = 0;
   bool bad_use = false;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            switch (intr->intrinsic) {
            case nir_intrinsic_store_per_vertex_output:
            case nir_intrinsic_store_per_primitive_output:
            case nir_intrinsic_set_vertex_and_primitive_count:
            case nir_intrinsic_load_per_vertex_output:
            case nir_intrinsic_load_per_primitive_output:
            case nir_intrinsic_load_output:
            case nir_intrinsic_load_num_workgroups:
            case nir_intrinsic_load_task_payload:
               assert(!"mesh output intrinsic left after lowering");
               break;

            case nir_intrinsic_load_draw_id:
            case nir_intrinsic_load_view_index:
               assert(!"the draw id or view index is left after lowering");
               break;

            case nir_intrinsic_load_workgroup_id: {
               workgroup_ids++;

               /* 只许取 .x：三轴组号的读法必须换掉，留 .x 的是批内组号。 */
               nir_foreach_use(use_src, &intr->def) {
                  if (nir_src_is_if(use_src)) {
                     bad_use = true;
                     continue;
                  }

                  const nir_instr *use = nir_src_parent_instr(use_src);

                  if (use->type != nir_instr_type_alu ||
                      nir_instr_as_alu(use)->op != nir_op_mov ||
                      nir_instr_as_alu(use)->def.num_components != 1)
                     bad_use = true;
               }
               break;
            }

            default:
               break;
            }
         }
      }
   }

   assert(workgroup_ids == 1 && !bad_use);
   nir_validate_shader(nir, "after the mesh main lowering");
#else
   (void)nir;
#endif
}

bool
panvk_nir_lower_mesh_main(nir_shader *nir,
                          const struct panvk_mesh_sysval_loader *loader,
                          bool has_task, struct panvk_mesh_layout *layout_out,
                          const char **reject_reason)
{
   assert(nir->info.stage == MESA_SHADER_MESH);
   assert(loader != NULL && loader->load != NULL);

   struct lower_mesh_state st = {
      .layout = layout_out,
      .loader = loader,
      .has_task = has_task,
      .invocations = nir->info.workgroup_size[0] *
                     nir->info.workgroup_size[1] *
                     nir->info.workgroup_size[2],
      .count_vtx_offs = align(nir->info.shared_size, 4),
      .count_prm_offs = align(nir->info.shared_size, 4) + 4,
      .flat_primitive_indices = nir->info.mesh.nv,
   };

   /* 读 payload 的访问到这里仍是变量形式（load_deref）：先降成 load_task_payload，
    * lower_task_payload_loads 才认得它。没有任务段的网格着色器声明了 payload 时
    * 同样要降，那些读随后换成 0。 */
   panvk_nir_lower_task_payload_to_explicit(nir);

   if (!check_shader(nir, layout_out, reject_reason))
      return false;

   collect_output_types(nir, &st);

   /* 两个计数字放在应用共享内存之后的 8 字节。这里直接写共享内存的显式偏移，不加
    * NIR 变量：降低运行在 panvk_lower_nir 之后，后加的共享变量不会再被降成显式地址。
    * 报出的 maxMeshSharedMemorySize 已给主段留出这 8 字节的余量（见
    * panvk_mesh_caps.h）。 */
   nir->info.shared_size = st.count_vtx_offs + PANVK_MESH_COUNT_BYTES;
   assert(nir->info.shared_size <= PANVK_MESH_SHARED_MEMORY_LIMIT);

   emit_preamble(nir, &st);
   lower_counts(nir, &st);
   lower_global_invocation_id(nir);
   lower_workgroup_ids(nir, &st);
   lower_draw_and_view_ids(nir, &st);
   lower_output_stores(nir, &st);
   lower_task_payload_loads(nir, &st);
   lower_barriers(nir);
   emit_tail(nir, &st);

   finish_shader(nir);
   check_lowered(nir);

   return true;
}
