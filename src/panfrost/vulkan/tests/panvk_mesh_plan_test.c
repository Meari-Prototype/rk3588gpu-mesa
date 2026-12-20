/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 网格与任务着色器模拟的控制块、heap 划分、批计划、组数规则与压缩查找的主机单测。
 *
 * 输入取真实绘制的形状：七个应用的网格输出组合的槽大小（192、36928、448、1088、
 * 192、6208、8256 字节）、七种 payload 字节数（0、4、12、16、100、4096、16384）
 * 与两组累计数组（三角每图元 3 个顶点、线每图元 2 个），与 vkgeom 的 mesh 与
 * mesh2 各用例的着色器相同。期望值按 panvk_mesh_plan.h 的算式与 Vulkan 的
 * maxMeshWorkGroupCount / maxMeshWorkGroupTotalCount 推得，不取自仓库外的文件：
 * 无任务段时网格区从 PANVK_MESH_CTRL_B（4096）起，顶点数数组按 64 字节取整，一批
 * 的槽数 B 是 4096 + align(4 × B, 64) + B × slot ≤ PANVK_MESH_HEAP_B（64 MiB）的
 * 最大值（不超过 65535）；有任务段时记录步长 = 16 + align(payload, 16)，任务批
 * T = min(16 MiB / 步长, 1023)，任务区 = align(T × 步长, 64) 紧接控制区、网格区
 * 紧随其后。批计划 n = (total + batch - 1) / batch、末批 = total − (n − 1) × batch；
 * 累计值是各组顶点数顺序相加，任务累计值是各任务派生组数（x × y × z）顺序相加。
 * 关键取值：用例 A（slot 192、B 65535）得顶点数数组 262144 字节、槽区在 266240；
 * payload 16384 得步长 16400、T 1023、任务区 16777216、网格区从 16781312 起。
 *
 * 这里只测纯计算，不建设备。控制块的偏移与两份前缀和参数的位置按 geometry.h 的
 * 字段核对：前缀和内核只读 count_buffer、input_primitives、count_buffer_stride
 * 三项。
 */
// 文档：VK-GTS-MESH

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panvk_mesh_layout.h"
#include "panvk_mesh_plan.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 第 2 节的两个上限与第 2 节开头的四个数值。 */
static void
test_constants(void)
{
   CHECK(PANVK_MESH_CTRL_B == 4096, "control area is %u bytes, want 4096",
         (unsigned)PANVK_MESH_CTRL_B);
   CHECK(PANVK_MESH_TASK_REGION_B == 16u * 1024u * 1024u,
         "task area is %u bytes, want 16777216",
         (unsigned)PANVK_MESH_TASK_REGION_B);
   CHECK(PANVK_MESH_TASK_BATCH_MAX == 1023, "at most %u task groups per batch",
         (unsigned)PANVK_MESH_TASK_BATCH_MAX);
   CHECK(PANVK_MESH_BATCH_MAX == 65535, "at most %u mesh groups per batch",
         (unsigned)PANVK_MESH_BATCH_MAX);
   CHECK(PANVK_MESH_MAX_DIM == 65535, "at most %u groups per dimension",
         (unsigned)PANVK_MESH_MAX_DIM);
   CHECK(PANVK_MESH_MAX_TOTAL == (1u << 22), "at most %u groups in total",
         (unsigned)PANVK_MESH_MAX_TOTAL);
   CHECK(PANVK_MESH_HEAP_B == 64u * 1024u * 1024u,
         "the heap is %u bytes, want 67108864", (unsigned)PANVK_MESH_HEAP_B);

   /* 两个上限与本模块另一份槽布局的常数一致：一批的组数上限相同，判据相同。 */
   CHECK(PANVK_MESH_BATCH_MAX == PANVK_MESH_MAX_BATCH_GROUPS,
         "mesh batches are capped at %u and %u groups", PANVK_MESH_BATCH_MAX,
         PANVK_MESH_MAX_BATCH_GROUPS);
}

/* 前缀和参数在 heap 控制区里的位置。三项偏移是 panlib_gs_prefix_sum 读的字段，
 * 取自 src/poly/geometry.h。偏移在主机与 GPU 两侧相同，原因是 DEVICE 元素在两侧
 * 都占 8 字节：主机侧展开为 uint64_t，GPU 侧展开为指向全局内存的指针。 */
static void
test_control_block(void)
{
   const uint32_t params_B = (uint32_t)sizeof(struct poly_geometry_params);

   CHECK(params_B == 336, "the prefix sum parameters take %u bytes, want 336",
         params_B);
   CHECK(offsetof(struct poly_geometry_params, count_buffer) == 0,
         "count_buffer is at offset %u",
         (unsigned)offsetof(struct poly_geometry_params, count_buffer));
   CHECK(offsetof(struct poly_geometry_params, input_primitives) == 300,
         "input_primitives is at offset %u, want 300",
         (unsigned)offsetof(struct poly_geometry_params, input_primitives));
   CHECK(offsetof(struct poly_geometry_params, count_buffer_stride) == 308,
         "count_buffer_stride is at offset %u, want 308",
         (unsigned)offsetof(struct poly_geometry_params, count_buffer_stride));

   /* 两份参数互不重叠，都在控制区之内，偏移按 256 字节对齐。 */
   CHECK(PANVK_MESH_PREFIX_VCOUNT_OFF % 256 == 0,
         "the vertex-count parameters are at %u, not 256-byte aligned",
         (unsigned)PANVK_MESH_PREFIX_VCOUNT_OFF);
   CHECK(PANVK_MESH_PREFIX_TASK_OFF % 256 == 0,
         "the task parameters are at %u, not 256-byte aligned",
         (unsigned)PANVK_MESH_PREFIX_TASK_OFF);
   CHECK(PANVK_MESH_PREFIX_VCOUNT_OFF + params_B <= PANVK_MESH_PREFIX_TASK_OFF,
         "the parameter blocks overlap: %u + %u > %u",
         (unsigned)PANVK_MESH_PREFIX_VCOUNT_OFF, params_B,
         (unsigned)PANVK_MESH_PREFIX_TASK_OFF);
   CHECK(PANVK_MESH_PREFIX_TASK_OFF + params_B <= PANVK_MESH_CTRL_B,
         "the task parameters end at %u, past the %u-byte control area",
         (unsigned)(PANVK_MESH_PREFIX_TASK_OFF + params_B),
         (unsigned)PANVK_MESH_CTRL_B);
   CHECK(sizeof(struct panvk_mesh_ctrl) <= PANVK_MESH_PREFIX_VCOUNT_OFF,
         "the control block takes %u bytes, past the vertex-count parameters at "
         "%u",
         (unsigned)sizeof(struct panvk_mesh_ctrl),
         (unsigned)PANVK_MESH_PREFIX_VCOUNT_OFF);

   /* 三个查询地址是 8 字节，着色器按 64 位读写，因此在结构内 8 字节对齐。 */
   CHECK(offsetof(struct panvk_mesh_ctrl, task_inv_addr) % 8 == 0 &&
            offsetof(struct panvk_mesh_ctrl, mesh_inv_addr) % 8 == 0 &&
            offsetof(struct panvk_mesh_ctrl, mesh_prims_addr) % 8 == 0,
         "a query address is not 8-byte aligned");

   /* 字段互不重叠：相邻字段的偏移逐个增加，size 覆盖末一个字段。 */
   CHECK(offsetof(struct panvk_mesh_ctrl, grid) == 0,
         "grid is at offset %u",
         (unsigned)offsetof(struct panvk_mesh_ctrl, grid));
   CHECK(offsetof(struct panvk_mesh_ctrl, total) == 12,
         "total is at offset %u, want 12",
         (unsigned)offsetof(struct panvk_mesh_ctrl, total));
   CHECK(offsetof(struct panvk_mesh_ctrl, slots_off) ==
            offsetof(struct panvk_mesh_ctrl, vcount_off) + 4,
         "slots_off is at offset %u, want %u",
         (unsigned)offsetof(struct panvk_mesh_ctrl, slots_off),
         (unsigned)offsetof(struct panvk_mesh_ctrl, vcount_off) + 4);
   CHECK(offsetof(struct panvk_mesh_ctrl, mesh_batch) ==
            offsetof(struct panvk_mesh_ctrl, slot_B) + 4,
         "mesh_batch is at offset %u, want %u",
         (unsigned)offsetof(struct panvk_mesh_ctrl, mesh_batch),
         (unsigned)offsetof(struct panvk_mesh_ctrl, slot_B) + 4);
   CHECK(offsetof(struct panvk_mesh_ctrl, mesh_prims_addr) + 8 <=
            sizeof(struct panvk_mesh_ctrl),
         "mesh_prims_addr runs past the control block");
}

/* 无任务段时网格区从 4096 起，B 个槽各占 slot 字节，
 * 顶点数数组按 64 字节取整。 */
struct no_task_case {
   const char *name;
   uint32_t slot_B;
   uint32_t mesh_batch;
   uint32_t vcount_B;
   uint32_t slots_off;
   uint32_t end;
};

static const struct no_task_case no_task_cases[] = {
   {"A tri-basic", 192, 65535, 262144, 266240, 12848960},
   {"B batch-big", 36928, 1816, 7296, 11392, 67072640},
   {"C line-perprim", 448, 65535, 262144, 266240, 29625920},
   {"D point-psiz", 1088, 61451, 245824, 249920, 67108608},
   {"E clip6", 192, 65535, 262144, 266240, 12848960},
   {"F wg128", 6208, 10802, 43264, 47360, 67106176},
   {"G max-256x256-pos", 8256, 8124, 32512, 36608, 67108352},
};

static void
test_heap_no_task(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(no_task_cases); i++) {
      const struct no_task_case *c = &no_task_cases[i];
      const struct panvk_mesh_heap_plan plan =
         panvk_mesh_heap_plan(c->slot_B, 0);
      const uint32_t vcount_B = plan.slots_off - plan.vcount_off;
      const uint32_t end = plan.slots_off + plan.mesh_batch * c->slot_B;

      CHECK(plan.task_off == 0 && plan.task_batch == 0,
            "%s: a mesh draw without tasks has task_off %u and task_batch %u",
            c->name, plan.task_off, plan.task_batch);
      CHECK(plan.vcount_off == PANVK_MESH_CTRL_B,
            "%s: the mesh area starts at %u, want %u", c->name, plan.vcount_off,
            (unsigned)PANVK_MESH_CTRL_B);
      CHECK(plan.mesh_batch == c->mesh_batch, "%s: B = %u, want %u", c->name,
            plan.mesh_batch, c->mesh_batch);
      CHECK(vcount_B == c->vcount_B, "%s: vertex-count array %u bytes, want %u",
            c->name, vcount_B, c->vcount_B);
      CHECK(plan.slots_off == c->slots_off,
            "%s: slots start at %u, want %u", c->name, plan.slots_off,
            c->slots_off);
      CHECK(end == c->end, "%s: the slots end at %u, want %u", c->name, end,
            c->end);

      /* 划分的两条性质：区起点按 64 字节对齐，全部槽在 heap 之内，再加一个槽
       * 就放不下（B 是最大值）。 */
      CHECK(plan.vcount_off % 64 == 0 && plan.slots_off % 64 == 0,
            "%s: the areas start at %u and %u, not 64-byte aligned", c->name,
            plan.vcount_off, plan.slots_off);
      CHECK(end <= PANVK_MESH_HEAP_B, "%s: the slots end at %u, past the heap",
            c->name, end);
      CHECK(c->mesh_batch == PANVK_MESH_BATCH_MAX ||
               end + c->slot_B + 64 > PANVK_MESH_HEAP_B,
            "%s: B = %u is not the largest batch that fits", c->name,
            c->mesh_batch);
   }
}

/* 有任务段时控制区之后是任务区，网格区紧随其后。
 * 网格槽取用例 A（192 字节）与 B（36928 字节）。 */
struct task_case {
   uint32_t payload_B;
   uint32_t stride;
   uint32_t task_batch;
   uint32_t task_region_B;
   uint32_t mesh_base;
   uint32_t batch_a;
   uint32_t batch_b;
};

static const struct task_case task_cases[] = {
   {0, 16, 1023, 16384, 20480, 65535, 1816},
   {4, 32, 1023, 32768, 36864, 65535, 1816},
   {12, 32, 1023, 32768, 36864, 65535, 1816},
   {16, 32, 1023, 32768, 36864, 65535, 1816},
   {100, 128, 1023, 130944, 135040, 65535, 1813},
   {4096, 4112, 1023, 4206592, 4210688, 65535, 1703},
   {16384, 16400, 1023, 16777216, 16781312, 65535, 1362},
};

static void
test_heap_with_task(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(task_cases); i++) {
      const struct task_case *c = &task_cases[i];
      const uint32_t stride = panvk_mesh_task_stride(c->payload_B);
      const struct panvk_mesh_heap_plan plan_a =
         panvk_mesh_heap_plan(192, stride);
      const struct panvk_mesh_heap_plan plan_b =
         panvk_mesh_heap_plan(36928, stride);

      CHECK(stride == c->stride, "payload %u: stride %u, want %u",
            c->payload_B, stride, c->stride);
      CHECK(panvk_mesh_task_batch(stride) == c->task_batch,
            "payload %u: T = %u, want %u", c->payload_B,
            panvk_mesh_task_batch(stride), c->task_batch);
      CHECK(plan_a.task_off == PANVK_MESH_CTRL_B,
            "payload %u: the task area starts at %u, want %u", c->payload_B,
            plan_a.task_off, (unsigned)PANVK_MESH_CTRL_B);
      CHECK(plan_a.task_batch == c->task_batch,
            "payload %u: the plan holds %u task groups, want %u", c->payload_B,
            plan_a.task_batch, c->task_batch);
      CHECK(plan_a.vcount_off - PANVK_MESH_CTRL_B == c->task_region_B,
            "payload %u: the task area holds %u bytes, want %u", c->payload_B,
            plan_a.vcount_off - PANVK_MESH_CTRL_B, c->task_region_B);
      CHECK(plan_a.vcount_off == c->mesh_base,
            "payload %u: the mesh area starts at %u, want %u", c->payload_B,
            plan_a.vcount_off, c->mesh_base);
      CHECK(plan_a.vcount_off % 64 == 0,
            "payload %u: the mesh area starts at %u, not 64-byte aligned",
            c->payload_B, plan_a.vcount_off);
      CHECK(plan_a.mesh_batch == c->batch_a,
            "payload %u: B(slot 192) = %u, want %u", c->payload_B,
            plan_a.mesh_batch, c->batch_a);
      CHECK(plan_b.mesh_batch == c->batch_b,
            "payload %u: B(slot 36928) = %u, want %u", c->payload_B,
            plan_b.mesh_batch, c->batch_b);

      /* 两个用例的槽区都在 heap 之内，且 B 是最大值。 */
      const uint32_t end_a =
         plan_a.slots_off + plan_a.mesh_batch * 192;
      const uint32_t end_b =
         plan_b.slots_off + plan_b.mesh_batch * 36928;

      CHECK(end_a <= PANVK_MESH_HEAP_B && end_b <= PANVK_MESH_HEAP_B,
            "payload %u: the slots end at %u and %u, past the heap",
            c->payload_B, end_a, end_b);
   }

   /* 没有任务段时任务批为 0；任务区上限小于一个记录时放不下任何任务组。 */
   CHECK(panvk_mesh_task_batch(0) == 0, "a zero stride holds %u task groups",
         panvk_mesh_task_batch(0));
   CHECK(panvk_mesh_task_batch(PANVK_MESH_TASK_REGION_B + 16) == 0,
         "a record larger than the task area holds %u task groups",
         panvk_mesh_task_batch(PANVK_MESH_TASK_REGION_B + 16));
}

/* 批计划（总组数, 一批的组数 -> 批数, 末批组数）。 */
struct plan_case {
   uint32_t total, batch, n, last;
};

static const struct plan_case plan_cases[] = {
   {0, 1816, 0, 0},
   {1, 1816, 1, 1},
   {1816, 1816, 1, 1816},
   {1817, 1816, 2, 1},
   {4096, 1816, 3, 464},
   {4194304, 1816, 2310, 1160},
   {4194304, 65535, 65, 64},
   {4096, 1023, 5, 4},
   {1, 1023, 1, 1},
};

static void
test_batch_plan(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(plan_cases); i++) {
      const struct plan_case *c = &plan_cases[i];
      uint32_t n = 0xffffffffu, last = 0xffffffffu;

      panvk_mesh_batch_plan(c->total, c->batch, &n, &last);
      CHECK(n == c->n && last == c->last,
            "(%u, %u) -> n=%u last=%u, want n=%u last=%u", c->total, c->batch, n,
            last, c->n, c->last);

      if (c->total != 0 && c->batch != 0) {
         /* 批数 cover 全部组数，末批不超过一批，倒数第二批是满批。 */
         CHECK(last >= 1 && last <= c->batch,
               "(%u, %u): last batch has %u groups", c->total, c->batch, last);
         CHECK((uint64_t)(n - 1) * c->batch + last == c->total,
               "(%u, %u): %u batches of %u end at %" PRIu64, c->total, c->batch,
               n, c->batch, (uint64_t)(n - 1) * c->batch + last);
      }
   }

   /* 一批为 0 时算不出批计划，两个输出都要写 0，不留下调用方的旧值。 */
   uint32_t n = 7, last = 7;

   panvk_mesh_batch_plan(4096, 0, &n, &last);
   CHECK(n == 0 && last == 0, "a zero batch gives n=%u last=%u", n, last);
}

/* 顶点数数组的前缀和与顶点号查找（三角每图元 3 顶点、线每图元 2 顶点）。 */
static const uint32_t tri_incl[] = {6, 6, 15, 18, 24};
static const uint32_t line_incl[] = {8, 16, 16, 18};

struct compact_case {
   const uint32_t *incl;
   uint32_t n, prim_verts, v, group, prim, corner;
};

static const struct compact_case compact_cases[] = {
   {tri_incl, 5, 3, 0, 0, 0, 0},
   {tri_incl, 5, 3, 5, 0, 1, 2},
   {tri_incl, 5, 3, 6, 2, 0, 0},
   {tri_incl, 5, 3, 14, 2, 2, 2},
   {tri_incl, 5, 3, 15, 3, 0, 0},
   {tri_incl, 5, 3, 17, 3, 0, 2},
   {tri_incl, 5, 3, 18, 4, 0, 0},
   {tri_incl, 5, 3, 23, 4, 1, 2},
   {line_incl, 4, 2, 0, 0, 0, 0},
   {line_incl, 4, 2, 7, 0, 3, 1},
   {line_incl, 4, 2, 8, 1, 0, 0},
   {line_incl, 4, 2, 15, 1, 3, 1},
   {line_incl, 4, 2, 16, 3, 0, 0},
   {line_incl, 4, 2, 17, 3, 0, 1},
};

static void
test_compact_lookup(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(compact_cases); i++) {
      const struct compact_case *c = &compact_cases[i];
      uint32_t g = 0xffffffffu, p = 0xffffffffu, corner = 0xffffffffu;

      panvk_mesh_decode_compact(c->incl, c->n, c->v, c->prim_verts, &g, &p,
                                &corner);
      CHECK(g == c->group && p == c->prim && corner == c->corner,
            "v=%u -> g=%u p=%u c=%u, want g=%u p=%u c=%u", c->v, g, p, corner,
            c->group, c->prim, c->corner);
   }

   /* 着色器里的循环与本函数同一判定：对每个顶点号，上一组的累计值不大于它、
    * 本组的累计值大于它；角在 [0, 每图元顶点数) 内，图元在组内。 */
   for (uint32_t v = 0; v < tri_incl[4]; v++) {
      const uint32_t g = panvk_mesh_find_first_greater(tri_incl, 5, v);

      CHECK(tri_incl[g] > v && (g == 0 || tri_incl[g - 1] <= v),
            "v=%u is in group %u, whose inclusive count is %u and the previous "
            "is %u",
            v, g, tri_incl[g], g > 0 ? tri_incl[g - 1] : 0);

      uint32_t gg = 0, p = 0, corner = 0;

      panvk_mesh_decode_compact(tri_incl, 5, v, 3, &gg, &p, &corner);
      CHECK(gg == g && p < 3 && corner < 3,
            "v=%u: (g,p,c) = (%u, %u, %u)", v, gg, p, corner);
   }
}

/* 每个任务派生的网格 -> 前缀和 -> 网格线性号的归属。
 * 四个任务的三轴组数，以及累计值。 */
static const uint32_t task_gx[] = {2, 0, 3, 1};
static const uint32_t task_gy[] = {1, 5, 2, 1};
static const uint32_t task_incl[] = {2, 2, 8, 9};

struct map_case {
   uint32_t lin, task, local, x, y, z;
};

static const struct map_case map_cases[] = {
   {0, 0, 0, 0, 0, 0},
   {1, 0, 1, 1, 0, 0},
   {2, 2, 0, 0, 0, 0},
   {3, 2, 1, 1, 0, 0},
   {4, 2, 2, 2, 0, 0},
   {5, 2, 3, 0, 1, 0},
   {6, 2, 4, 1, 1, 0},
   {7, 2, 5, 2, 1, 0},
   {8, 3, 0, 0, 0, 0},
};

static void
test_task_map(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(map_cases); i++) {
      const struct map_case *c = &map_cases[i];
      uint32_t t = 0xffffffffu, local = 0xffffffffu;
      uint32_t x = 0, y = 0, z = 0;

      panvk_mesh_task_map(task_incl, ARRAY_SIZE(task_incl), c->lin, &t, &local);
      CHECK(t == c->task && local == c->local,
            "L=%u -> task=%u local=%u, want task=%u local=%u", c->lin, t, local,
            c->task, c->local);

      if (c->task >= ARRAY_SIZE(task_incl))
         continue;

      /* 本地号按派发它的任务的三轴组数还原，与着色器的算式相同。 */
      panvk_mesh_lin_to_xyz(local, task_gx[c->task], task_gy[c->task], &x, &y,
                            &z);
      CHECK(x == c->x && y == c->y && z == c->z,
            "L=%u: xyz = (%u, %u, %u), want (%u, %u, %u)", c->lin, x, y, z, c->x,
            c->y, c->z);
   }

   /* 每个网格线性号都落在累计值大于它的第一条记录里。 */
   for (uint32_t lin = 0; lin < task_incl[3]; lin++) {
      const uint32_t t = panvk_mesh_find_first_greater(task_incl, 4, lin);

      CHECK(task_incl[t] > lin && (t == 0 || task_incl[t - 1] <= lin),
            "L=%u is in task %u, whose inclusive count is %u", lin, t,
            task_incl[t]);
   }
}

/* EmitMeshTasksEXT 的组数（任务记录第 3 字）。 */
struct emit_case {
   uint32_t x, y, z, count;
};

static const struct emit_case emit_cases[] = {
   {1, 1, 1, 1},
   {0, 4, 4, 0},
   {4, 0, 4, 0},
   {65535, 1, 1, 65535},
   {65536, 1, 1, 0},
   {2048, 2048, 1, 4194304},
   {2048, 2049, 1, 0},
   {65535, 65535, 65535, 0},
   {3, 2, 2, 12},
};

static void
test_emit_count(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(emit_cases); i++) {
      const struct emit_case *c = &emit_cases[i];

      CHECK(panvk_mesh_emit_count(c->x, c->y, c->z) == c->count,
            "(%u, %u, %u) -> %u, want %u", c->x, c->y, c->z,
            panvk_mesh_emit_count(c->x, c->y, c->z), c->count);
   }

   /* 总数的边界：2^22 收，2^22 + 1 拒；三轴之积按 64 位算，32 位溢出不成小数。 */
   CHECK(panvk_mesh_emit_count(256, 256, 64) == PANVK_MESH_MAX_TOTAL,
         "256 x 256 x 64 groups is not accepted");
   CHECK(panvk_mesh_emit_count(256, 256, 65) == 0,
         "256 x 256 x 65 groups is not refused");
   CHECK(panvk_mesh_emit_count(65535, 65535, 65535) == 0,
         "65535 x 65535 x 65535 groups is not refused");
   /* 一维超过 65535 时先按维拒，即使三轴之积不超过 2^22。 */
   CHECK(panvk_mesh_emit_count(65536, 1, 1) == 0,
         "65536 groups in one dimension does not return 0");
}

int
main(void)
{
   test_constants();
   fflush(stdout);
   test_control_block();
   fflush(stdout);
   test_heap_no_task();
   fflush(stdout);
   test_heap_with_task();
   fflush(stdout);
   test_batch_plan();
   fflush(stdout);
   test_compact_lookup();
   fflush(stdout);
   test_task_map();
   fflush(stdout);
   test_emit_count();
   fflush(stdout);

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
