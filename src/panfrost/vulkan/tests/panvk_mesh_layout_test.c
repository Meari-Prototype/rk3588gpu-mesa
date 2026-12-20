/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 网格输出槽布局的主机单测。
 *
 * 用例的输入是网格着色器真实输出的组合：槽号取 gl_varying_slot 的枚举值
 * （src/compiler/shader_enums.h），每图元输出掩码带索引与剔除位两个槽，与
 * nir_lower_io 之后 panvk 看到的掩码相同。交给布局函数的第一个参数是全部输出的
 * 并集，与 NIR 的 info.outputs_written 相同；第二个参数是其中的每图元部分。
 * 每个用例核对槽的次序、顶点步长、
 * 图元步长、三段偏移、槽大小，以及第 1 个顶点的第 2 个槽、第 1 个图元的索引、
 * 剔除位与第一个每图元槽的偏移。
 *
 * 另测线性组号还原（第 6 节十例）与网格大小核对（第 7 节七例），以及布局算不出时
 * 的五类拒绝。DispatchMesh(4,2,3) 一例（开发板 vkgeom 的 mesh-grid）另核对 24 个
 * 组号与槽偏移。
 * 最后测分量类型的记录与 16 位掩码，输入取 nir_alu_type 的全部枚举值，含
 * nir_type_invalid 这个"类型未定"的取值。
 *
 * 期望值按 panvk_mesh_layout.h 的算式推出：每顶点步长 = 16 × 每顶点槽数，每图元
 * 步长 = 16 × (1 + 每图元槽数)，顶点区从槽头（16 字节）之后起，图元区 = 16 +
 * 最大顶点数 × 顶点步长，槽大小 = align(图元区 + 最大图元数 × 图元步长, 64)，槽序
 * 按 gl_varying_slot 从小到大排。例：A tri-basic 的 4 个顶点、2 个图元与 2 个每顶点
 * 槽得顶点步长 32、图元区 144、槽大小 192。这里只测纯计算，不建设备。
 */
// 文档：VK-GTS-MESH

#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "panvk_mesh_layout.h"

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

#define SLOT_BIT(slot) (UINT64_C(1) << (slot))

/* 每图元输出掩码里始终带索引数组与剔除位两个槽：网格着色器写图元索引，
 * 剔除位在不开 gl_CullPrimitiveEXT 时也占这个槽。 */
#define PRIM_EXTRA_MASK                                                        \
   (SLOT_BIT(VARYING_SLOT_PRIMITIVE_INDICES) |                                 \
    SLOT_BIT(VARYING_SLOT_CULL_PRIMITIVE))

struct layout_case {
   const char *name;
   uint32_t max_vertices, max_primitives, prim_verts;

   /* 输入的每顶点槽与每图元槽，按任意次序给；输出次序由头文件按槽号排。 */
   const uint8_t *vtx_in;
   unsigned vtx_in_count;
   const uint8_t *prim_in;
   unsigned prim_in_count;

   /* 期望的槽次序与各尺寸，按 panvk_mesh_layout.h 的算式推出。 */
   const uint8_t *vtx_order;
   unsigned vtx_order_count;
   const uint8_t *prim_order;
   unsigned prim_order_count;
   uint32_t vtx_stride_B, prim_stride_B, vtx_off_B, prim_off_B, slot_B;
};

/* 布局的七个用例。 */
static const uint8_t a_vtx_in[] = {VARYING_SLOT_POS, VARYING_SLOT_VAR0};
static const uint8_t b_vtx_in[] = {
   VARYING_SLOT_POS, VARYING_SLOT_VAR0, VARYING_SLOT_VAR1, VARYING_SLOT_VAR2,
   VARYING_SLOT_VAR3, VARYING_SLOT_VAR4, VARYING_SLOT_VAR5, VARYING_SLOT_VAR6,
};
static const uint8_t c_vtx_in[] = {VARYING_SLOT_POS};
static const uint8_t c_prim_in[] = {VARYING_SLOT_VAR1, VARYING_SLOT_LAYER,
                                    VARYING_SLOT_PRIMITIVE_ID};
static const uint8_t d_vtx_in[] = {VARYING_SLOT_VAR0, VARYING_SLOT_PSIZ,
                                   VARYING_SLOT_POS};
static const uint8_t e_vtx_in[] = {VARYING_SLOT_POS, VARYING_SLOT_CLIP_DIST0,
                                   VARYING_SLOT_CLIP_DIST1};
static const uint8_t e_prim_in[] = {VARYING_SLOT_VIEWPORT};
static const uint8_t f_vtx_in[] = {VARYING_SLOT_POS, VARYING_SLOT_VAR0};
static const uint8_t f_prim_in[] = {VARYING_SLOT_VAR2};
static const uint8_t g_vtx_in[] = {VARYING_SLOT_POS};

static const uint8_t a_vtx_order[] = {VARYING_SLOT_POS, VARYING_SLOT_VAR0};
static const uint8_t b_vtx_order[] = {
   VARYING_SLOT_POS, VARYING_SLOT_VAR0, VARYING_SLOT_VAR1, VARYING_SLOT_VAR2,
   VARYING_SLOT_VAR3, VARYING_SLOT_VAR4, VARYING_SLOT_VAR5, VARYING_SLOT_VAR6,
};
static const uint8_t c_vtx_order[] = {VARYING_SLOT_POS};
/* 输入按 VAR1、LAYER、PRIMITIVE_ID 给，次序要排成 PRIMITIVE_ID、LAYER、VAR1。 */
static const uint8_t c_prim_order[] = {VARYING_SLOT_PRIMITIVE_ID,
                                       VARYING_SLOT_LAYER, VARYING_SLOT_VAR1};
/* 输入按 VAR0、PSIZ、POS 给，次序要排成 POS、PSIZ、VAR0。 */
static const uint8_t d_vtx_order[] = {VARYING_SLOT_POS, VARYING_SLOT_PSIZ,
                                      VARYING_SLOT_VAR0};
static const uint8_t e_vtx_order[] = {VARYING_SLOT_POS, VARYING_SLOT_CLIP_DIST0,
                                      VARYING_SLOT_CLIP_DIST1};
static const uint8_t e_prim_order[] = {VARYING_SLOT_VIEWPORT};
static const uint8_t f_vtx_order[] = {VARYING_SLOT_POS, VARYING_SLOT_VAR0};
static const uint8_t f_prim_order[] = {VARYING_SLOT_VAR2};
static const uint8_t g_vtx_order[] = {VARYING_SLOT_POS};

static const struct layout_case layout_cases[] = {
   {"A tri-basic", 4, 2, 3, a_vtx_in, 2, NULL, 0, a_vtx_order, 2, NULL, 0,
    32, 16, 16, 144, 192},
   {"B batch-big", 256, 256, 3, b_vtx_in, 8, NULL, 0, b_vtx_order, 8, NULL, 0,
    128, 16, 16, 32784, 36928},
   {"C line-perprim", 8, 4, 2, c_vtx_in, 1, c_prim_in, 3, c_vtx_order, 1,
    c_prim_order, 3, 16, 64, 16, 144, 448},
   {"D point-psiz", 16, 16, 1, d_vtx_in, 3, NULL, 0, d_vtx_order, 3, NULL, 0,
    48, 16, 16, 784, 1088},
   {"E clip6", 3, 1, 3, e_vtx_in, 3, e_prim_in, 1, e_vtx_order, 3, e_prim_order,
    1, 48, 32, 16, 160, 192},
   {"F wg128", 128, 64, 3, f_vtx_in, 2, f_prim_in, 1, f_vtx_order, 2, f_prim_order,
    1, 32, 32, 16, 4112, 6208},
   {"G max-256x256-pos", 256, 256, 3, g_vtx_in, 1, NULL, 0, g_vtx_order, 1,
    NULL, 0, 16, 16, 16, 4112, 8256},
};

static uint64_t
mask_of(const uint8_t *slots, unsigned count)
{
   uint64_t mask = 0;

   for (unsigned i = 0; i < count; i++)
      mask |= SLOT_BIT(slots[i]);

   return mask;
}

/* 第 1 个顶点的第 2 个输出槽的偏移（16 + 顶点步长 + 槽序号 × 16）。
 * 没有两个槽的用例写 slot 0xff。 */
struct vtx_off_case {
   const char *name;
   uint8_t slot;
   uint32_t want;
};

static const struct vtx_off_case vtx_offs[] = {
   {"A tri-basic", VARYING_SLOT_VAR0, 64},
   {"B batch-big", VARYING_SLOT_VAR0, 160},
   {"C line-perprim", 0xff, 0},
   {"D point-psiz", VARYING_SLOT_PSIZ, 80},
   {"E clip6", VARYING_SLOT_CLIP_DIST0, 80},
   {"F wg128", VARYING_SLOT_VAR0, 64},
   {"G max-256x256-pos", 0xff, 0},
};

/* 第 1 个图元的索引、剔除位与第一个每图元输出槽的偏移。第一个槽没有时写
 * slot 0xff。 */
struct prim_off_case {
   const char *name;
   uint32_t indices, cull;
   uint8_t slot;
   uint32_t slot_off;
};

static const struct prim_off_case prim_offs[] = {
   {"A tri-basic", 160, 172, 0xff, 0},
   {"B batch-big", 32800, 32812, 0xff, 0},
   {"C line-perprim", 208, 220, VARYING_SLOT_PRIMITIVE_ID, 224},
   {"D point-psiz", 800, 812, 0xff, 0},
   {"E clip6", 192, 204, VARYING_SLOT_VIEWPORT, 208},
   {"F wg128", 4144, 4156, VARYING_SLOT_VAR2, 4160},
   {"G max-256x256-pos", 4128, 4140, 0xff, 0},
};

static const struct layout_case *
find_layout_case(const char *name)
{
   for (unsigned i = 0; i < ARRAY_SIZE(layout_cases); i++) {
      if (strcmp(layout_cases[i].name, name) == 0)
         return &layout_cases[i];
   }

   return NULL;
}

/* 按用例填一份布局。第一个参数是全部输出的并集，即每顶点槽、每图元槽与索引、
 * 剔除位两个槽的并集，与真实 NIR 的 info.outputs_written 相同；第二个参数是其
 * 中的每图元部分，即 per_primitive_outputs。 */
static bool
build_case_layout(const struct layout_case *c, struct panvk_mesh_layout *layout)
{
   const uint64_t vtx_mask = mask_of(c->vtx_in, c->vtx_in_count);
   const uint64_t prim_mask = mask_of(c->prim_in, c->prim_in_count) |
                              PRIM_EXTRA_MASK;

   return panvk_mesh_layout_init(layout, vtx_mask | prim_mask, prim_mask,
                                 c->max_vertices, c->max_primitives,
                                 c->prim_verts);
}

static void
check_slots_order(const struct panvk_mesh_layout *layout, const uint8_t *want,
                  unsigned want_count, bool vtx, const char *name)
{
   const unsigned count =
      vtx ? layout->vtx_slot_count : layout->prim_slot_count;

   CHECK(count == want_count, "%s: %s slot count %u, want %u", name,
         vtx ? "vertex" : "primitive", count, want_count);

   for (unsigned i = 0; i < want_count && i < count; i++) {
      const unsigned got = vtx ? layout->vtx_slots[i] : layout->prim_slots[i];

      CHECK(got == want[i], "%s: %s slot %u is %u, want %u", name,
            vtx ? "vertex" : "primitive", i, got, want[i]);
   }
}

static void
test_layout_cases(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(layout_cases); i++) {
      const struct layout_case *c = &layout_cases[i];
      struct panvk_mesh_layout layout;

      CHECK(build_case_layout(c, &layout), "%s: layout refused", c->name);
      if (layout.slot_B == 0)
         continue;

      CHECK(layout.max_vertices == c->max_vertices &&
               layout.max_primitives == c->max_primitives &&
               layout.prim_verts == c->prim_verts,
            "%s: limits %u/%u/%u, want %u/%u/%u", c->name,
            layout.max_vertices, layout.max_primitives, layout.prim_verts,
            c->max_vertices, c->max_primitives, c->prim_verts);

      check_slots_order(&layout, c->vtx_order, c->vtx_order_count, true,
                        c->name);
      check_slots_order(&layout, c->prim_order, c->prim_order_count, false,
                        c->name);

      CHECK(layout.vtx_stride_B == c->vtx_stride_B, "%s: vertex stride %u, want %u",
            c->name, layout.vtx_stride_B, c->vtx_stride_B);
      CHECK(layout.prim_stride_B == c->prim_stride_B,
            "%s: primitive stride %u, want %u", c->name, layout.prim_stride_B,
            c->prim_stride_B);
      CHECK(layout.vtx_off_B == c->vtx_off_B, "%s: vertex offset %u, want %u",
            c->name, layout.vtx_off_B, c->vtx_off_B);
      CHECK(layout.prim_off_B == c->prim_off_B,
            "%s: primitive offset %u, want %u", c->name, layout.prim_off_B,
            c->prim_off_B);
      CHECK(layout.slot_B == c->slot_B, "%s: slot size %u, want %u", c->name,
            layout.slot_B, c->slot_B);

      /* 槽大小的两条性质：三段之后按 64 字节取整，顶点区紧接头部。 */
      const uint32_t end = layout.prim_off_B +
                           layout.max_primitives * layout.prim_stride_B;

      CHECK(layout.slot_B >= end && layout.slot_B - end < 64,
            "%s: slot size %u does not round %u up to 64", c->name,
            layout.slot_B, end);
      CHECK(layout.slot_B % 64 == 0, "%s: slot size %u is not a multiple of 64",
            c->name, layout.slot_B);

      /* 槽内各字段：取第 1 个顶点、第 1 个图元，正常情形下这两项都在槽内。 */
      CHECK(layout.vtx_slot_count > 0, "%s: no vertex slot", c->name);
      CHECK(panvk_mesh_vtx_offset(&layout, 0, 0) == layout.vtx_off_B,
            "%s: first vertex slot offset %u, want %u", c->name,
            panvk_mesh_vtx_offset(&layout, 0, 0), layout.vtx_off_B);
      CHECK(panvk_mesh_prim_index_offset(&layout, 0) == layout.prim_off_B,
            "%s: first primitive index offset %u, want %u", c->name,
            panvk_mesh_prim_index_offset(&layout, 0), layout.prim_off_B);
      CHECK(panvk_mesh_prim_cull_offset(&layout, 0) == layout.prim_off_B + 12,
            "%s: first primitive cull offset %u, want %u", c->name,
            panvk_mesh_prim_cull_offset(&layout, 0), layout.prim_off_B + 12);

      /* 最后一个顶点、最后一个图元的末端都在槽内。 */
      CHECK(panvk_mesh_vtx_offset(&layout, layout.max_vertices - 1,
                                 layout.vtx_slot_count - 1) +
                PANVK_MESH_SLOT_B <=
             layout.prim_off_B,
            "%s: last vertex slot runs past the primitive area", c->name);
      CHECK(panvk_mesh_prim_offset(&layout, layout.max_primitives - 1,
                                  layout.prim_slot_count) <=
             layout.slot_B,
            "%s: last primitive slot runs past the slot", c->name);

      /* 索引数组只占前 3 个字，剔除位在第 3 个字。 */
      CHECK(layout.prim_verts <= 3, "%s: %u vertices per primitive", c->name,
            layout.prim_verts);
      CHECK(panvk_mesh_prim_cull_offset(&layout, 0) -
                  panvk_mesh_prim_index_offset(&layout, 0) ==
               12,
            "%s: index array and cull flag are not 12 bytes apart", c->name);

      /* 查槽序号：两侧的槽都能查到，每顶点槽不会出现在图元一侧。 */
      for (unsigned s = 0; s < layout.vtx_slot_count; s++) {
         CHECK(panvk_mesh_vtx_slot_index(&layout, layout.vtx_slots[s]) == (int)s,
               "%s: vertex slot %u lookup", c->name, s);
         CHECK(panvk_mesh_prim_slot_index(&layout, layout.vtx_slots[s]) < 0,
               "%s: vertex slot %u is also a primitive slot", c->name, s);
      }
      for (unsigned s = 0; s < layout.prim_slot_count; s++)
         CHECK(panvk_mesh_prim_slot_index(&layout, layout.prim_slots[s]) == (int)s,
               "%s: primitive slot %u lookup", c->name, s);

      /* 每图元输出不能出现在每顶点一侧。用例的 outputs_written 含这些槽，
       * 实现若漏减 per_primitive_outputs，这里与上面的槽数核对都会失败。 */
      const uint64_t prim_side =
         mask_of(c->prim_in, c->prim_in_count) | PRIM_EXTRA_MASK;

      for (unsigned slot = 0; slot < 64; slot++) {
         if (!(prim_side & SLOT_BIT(slot)))
            continue;

         CHECK(panvk_mesh_vtx_slot_index(&layout, slot) < 0,
               "%s: per-primitive slot %u is also a vertex slot", c->name,
               slot);
      }

      CHECK(panvk_mesh_vtx_slot_index(&layout, VARYING_SLOT_TESS_LEVEL_INNER) < 0,
            "%s: the index slot must not be a vertex slot", c->name);
      CHECK(panvk_mesh_prim_slot_index(&layout, VARYING_SLOT_PRIMITIVE_INDICES) < 0,
            "%s: the index slot must not be a primitive slot", c->name);
      CHECK(panvk_mesh_prim_slot_index(&layout, VARYING_SLOT_CULL_PRIMITIVE) < 0,
            "%s: the cull slot must not be a primitive slot", c->name);

      /* 类型还没填。 */
      for (unsigned s = 0; s < layout.vtx_slot_count; s++)
         CHECK(layout.vtx_types[s] == nir_type_invalid,
               "%s: vertex slot %u type is not unset", c->name, s);
      for (unsigned s = 0; s < layout.prim_slot_count; s++)
         CHECK(layout.prim_types[s] == nir_type_invalid,
               "%s: primitive slot %u type is not unset", c->name, s);
      CHECK(layout.vtx_io16_mask == 0 && layout.prim_io16_mask == 0,
            "%s: 16-bit masks are not clear", c->name);
   }
}

static void
test_field_offsets(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(vtx_offs); i++) {
      const struct layout_case *c = find_layout_case(vtx_offs[i].name);
      struct panvk_mesh_layout layout;

      CHECK(c != NULL, "%s: no such layout case", vtx_offs[i].name);
      if (!c)
         continue;

      CHECK(build_case_layout(c, &layout), "%s: layout refused",
            vtx_offs[i].name);

      if (vtx_offs[i].slot == 0xff) {
         /* 只有一个顶点槽的用例没有 off(vertex 1, …) 一行；第 1 个顶点的
          * 唯一一槽仍是步长之后。 */
         CHECK(layout.vtx_stride_B == PANVK_MESH_SLOT_B,
               "%s: single vertex slot stride %u", vtx_offs[i].name,
               layout.vtx_stride_B);
         continue;
      }

      const int index = panvk_mesh_vtx_slot_index(&layout, vtx_offs[i].slot);

      CHECK(index >= 0, "%s: no vertex slot %u", vtx_offs[i].name,
            vtx_offs[i].slot);
      if (index < 0)
         continue;

      CHECK(panvk_mesh_vtx_offset(&layout, 1, index) == vtx_offs[i].want,
            "%s: offset(vertex 1, slot %u) %u, want %u", vtx_offs[i].name,
            vtx_offs[i].slot, panvk_mesh_vtx_offset(&layout, 1, index),
            vtx_offs[i].want);
   }

   for (unsigned i = 0; i < ARRAY_SIZE(prim_offs); i++) {
      const struct layout_case *c = find_layout_case(prim_offs[i].name);
      struct panvk_mesh_layout layout;

      CHECK(c != NULL, "%s: no such layout case", prim_offs[i].name);
      if (!c)
         continue;

      CHECK(build_case_layout(c, &layout), "%s: layout refused",
            prim_offs[i].name);

      CHECK(panvk_mesh_prim_index_offset(&layout, 1) == prim_offs[i].indices,
            "%s: offset(primitive 1, indices) %u, want %u", prim_offs[i].name,
            panvk_mesh_prim_index_offset(&layout, 1), prim_offs[i].indices);
      CHECK(panvk_mesh_prim_cull_offset(&layout, 1) == prim_offs[i].cull,
            "%s: offset(primitive 1, cull) %u, want %u", prim_offs[i].name,
            panvk_mesh_prim_cull_offset(&layout, 1), prim_offs[i].cull);

      if (prim_offs[i].slot == 0xff) {
         CHECK(layout.prim_slot_count == 0,
               "%s: primitive slot count %u, want 0", prim_offs[i].name,
               layout.prim_slot_count);
         continue;
      }

      const int index = panvk_mesh_prim_slot_index(&layout, prim_offs[i].slot);

      CHECK(index >= 0, "%s: no primitive slot %u", prim_offs[i].name,
            prim_offs[i].slot);
      if (index < 0)
         continue;

      CHECK(panvk_mesh_prim_offset(&layout, 1, index) == prim_offs[i].slot_off,
            "%s: offset(primitive 1, slot %u) %u, want %u", prim_offs[i].name,
            prim_offs[i].slot, panvk_mesh_prim_offset(&layout, 1, index),
            prim_offs[i].slot_off);
   }
}

/* 线性组号还原。前四行是第二批（起点 10）。 */
struct xyz_case {
   uint32_t lin, x, y, z;
};

static const struct xyz_case xyz_cases[] = {
   {10, 2, 0, 1},
   {11, 3, 0, 1},
   {15, 3, 1, 1},
   {23, 3, 1, 2},
   {0, 0, 0, 0},
   {3, 3, 0, 0},
   {4, 0, 1, 0},
   {7, 3, 1, 0},
   {8, 0, 0, 1},
   {23, 3, 1, 2},
};

static void
test_lin_to_xyz(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(xyz_cases); i++) {
      const struct xyz_case *c = &xyz_cases[i];
      uint32_t x = 0, y = 0, z = 0;

      panvk_mesh_lin_to_xyz(c->lin, 4, 2, &x, &y, &z);

      CHECK(x == c->x && y == c->y && z == c->z,
            "lin %u: xyz = (%u, %u, %u), want (%u, %u, %u)", c->lin, x, y, z,
            c->x, c->y, c->z);
   }

   /* 应用网格的任一维为 0 时没有组号可还原。 */
   uint32_t x = 1, y = 1, z = 1;

   panvk_mesh_lin_to_xyz(5, 0, 2, &x, &y, &z);
   CHECK(x == 0 && y == 0 && z == 0, "a zero grid dimension gives (%u, %u, %u)",
         x, y, z);
}

/* 网格大小核对（七例）。 */
struct grid_case {
   uint32_t gx, gy, gz;
   enum panvk_mesh_grid_check want;
};

static const struct grid_case grid_cases[] = {
   {1, 1, 1, PANVK_MESH_GRID_OK},
   {0, 5, 5, PANVK_MESH_GRID_NOOP},
   {65535, 1, 1, PANVK_MESH_GRID_OK},
   {65536, 1, 1, PANVK_MESH_GRID_BAD_DIM},
   {2048, 2048, 1, PANVK_MESH_GRID_OK},
   {2048, 2048, 2, PANVK_MESH_GRID_BAD_TOTAL},
   {4, 2, 3, PANVK_MESH_GRID_OK},
};

static void
test_grid_check(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(grid_cases); i++) {
      const struct grid_case *c = &grid_cases[i];
      const enum panvk_mesh_grid_check got =
         panvk_mesh_check_grid(c->gx, c->gy, c->gz);

      CHECK(got == c->want, "grid (%u, %u, %u): %s, want %s", c->gx, c->gy,
            c->gz, panvk_mesh_grid_check_str(got),
            panvk_mesh_grid_check_str(c->want));
   }

   /* 每一维为 0 都算空绘制，不用先判别的维度。 */
   CHECK(panvk_mesh_check_grid(0, 65536, 65536) == PANVK_MESH_GRID_NOOP,
         "a zero dimension is decided before the dimension limit");
   /* 三轴之积按 64 位算：65535 × 65535 × 65535 不溢出成 32 位的小数。 */
   CHECK(panvk_mesh_check_grid(65535, 65535, 65535) ==
            PANVK_MESH_GRID_BAD_TOTAL,
         "the total is computed in 64 bits");

   const char *str = panvk_mesh_grid_check_str(PANVK_MESH_GRID_BAD_TOTAL);

   CHECK(strcmp(str, "total workgroup count exceeds 4194304") == 0,
         "the total-limit reason is \"%s\"", str);
}

/* DispatchMesh(4,2,3)：vkgeom 的 mesh-grid 在开发板的派发，布局同用例 A（每组
 * 4 顶点、2 个三角，槽 192 字节）。期望值由一份按规范的组号定义编写的算式脚本
 * （mesh_grid_expect.py，脚本与输出不在版本管理内）算出：
 * 24 个线性组号逐个还原成三维组号（x 最快）；24 组放进一批 (0, 24)；光栅段 144 个
 * 顶点，顶点号拆出的组号就是批内组号；批内第 g 组的槽起点是 g × 192。 */
static void
test_grid_423(void)
{
   static const uint8_t want_xyz[24][3] = {
      {0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {3, 0, 0}, {0, 1, 0}, {1, 1, 0},
      {2, 1, 0}, {3, 1, 0}, {0, 0, 1}, {1, 0, 1}, {2, 0, 1}, {3, 0, 1},
      {0, 1, 1}, {1, 1, 1}, {2, 1, 1}, {3, 1, 1}, {0, 0, 2}, {1, 0, 2},
      {2, 0, 2}, {3, 0, 2}, {0, 1, 2}, {1, 1, 2}, {2, 1, 2}, {3, 1, 2},
   };

   CHECK(panvk_mesh_check_grid(4, 2, 3) == PANVK_MESH_GRID_OK,
         "grid (4, 2, 3) is not accepted");

   for (uint32_t lin = 0; lin < 24; lin++) {
      uint32_t x = 0, y = 0, z = 0;

      panvk_mesh_lin_to_xyz(lin, 4, 2, &x, &y, &z);
      CHECK(x == want_xyz[lin][0] && y == want_xyz[lin][1] &&
               z == want_xyz[lin][2],
            "(4,2,3) lin %u: xyz = (%u, %u, %u), want (%u, %u, %u)", lin, x, y,
            z, want_xyz[lin][0], want_xyz[lin][1], want_xyz[lin][2]);
   }

   const struct layout_case *lc = find_layout_case("A tri-basic");
   struct panvk_mesh_layout layout;

   CHECK(lc != NULL && build_case_layout(lc, &layout),
         "A tri-basic: layout refused");
   if (!lc || layout.slot_B == 0)
      return;

   CHECK(layout.slot_B == 192, "(4,2,3): slot %u bytes, want 192",
         layout.slot_B);

   /* 第 4 节：批内第 g 组的槽起点与第 0 个顶点位置、第 1 个图元索引的偏移（批内
    * 0 号与 23 号两组）。 */
   CHECK(panvk_mesh_vtx_offset(&layout, 0, 0) == 16 &&
            panvk_mesh_vtx_offset(&layout, 0, 1) == 32 &&
            panvk_mesh_prim_index_offset(&layout, 0) == 144 &&
            panvk_mesh_prim_cull_offset(&layout, 0) == 156 &&
            panvk_mesh_prim_index_offset(&layout, 1) == 160,
         "(4,2,3): slot-relative offsets differ from section 4");
   CHECK(23u * layout.slot_B + panvk_mesh_vtx_offset(&layout, 0, 0) == 4432 &&
            23u * layout.slot_B + panvk_mesh_prim_index_offset(&layout, 1) ==
               4576,
         "(4,2,3): group 23 offsets %u and %u, want 4432 and 4576",
         23u * layout.slot_B + panvk_mesh_vtx_offset(&layout, 0, 0),
         23u * layout.slot_B + panvk_mesh_prim_index_offset(&layout, 1));
}

/* 布局算不出时不填，调用方据此写原因。 */
static void
test_refusals(void)
{
   struct panvk_mesh_layout layout;
   const uint64_t one_vtx = SLOT_BIT(VARYING_SLOT_POS);
   const uint64_t prim_extra = PRIM_EXTRA_MASK;
   const uint64_t vtx_one = one_vtx | prim_extra;

   /* 先填一份有效布局，再把同一结构交给被拒绝的输入：失败后槽大小为 0。
    * 第一个参数是全部输出的并集，第二个参数是其中的每图元部分。 */
   CHECK(panvk_mesh_layout_init(&layout, vtx_one, prim_extra, 4, 2, 3),
         "a one-slot layout is refused");
   CHECK(layout.slot_B != 0, "a one-slot layout has no slot size");
   CHECK(!panvk_mesh_layout_init(&layout, vtx_one, prim_extra, 0, 2, 3),
         "no output vertices is accepted");
   CHECK(layout.slot_B == 0, "a refused layout keeps the old slot size %u",
         layout.slot_B);
   CHECK(!panvk_mesh_layout_init(&layout, vtx_one, prim_extra, 257, 2, 3),
         "257 output vertices is accepted");
   CHECK(!panvk_mesh_layout_init(&layout, vtx_one, prim_extra, 4, 0, 3),
         "no output primitives is accepted");
   CHECK(!panvk_mesh_layout_init(&layout, vtx_one, prim_extra, 4, 257, 3),
         "257 output primitives is accepted");
   CHECK(!panvk_mesh_layout_init(&layout, vtx_one, prim_extra, 4, 2, 0),
         "0 vertices per primitive is accepted");
   CHECK(!panvk_mesh_layout_init(&layout, vtx_one, prim_extra, 4, 2, 4),
         "4 vertices per primitive is accepted");

   /* 每图元槽 33 个：PRIMITIVE_ID 与 32 个通用槽，去掉索引与剔除位之后仍是 33。 */
   uint64_t prim_33 = SLOT_BIT(VARYING_SLOT_PRIMITIVE_ID) | PRIM_EXTRA_MASK;

   for (unsigned v = 0; v < 32; v++)
      prim_33 |= SLOT_BIT(VARYING_SLOT_VAR0 + v);

   const uint64_t prim_32 = prim_33 & ~SLOT_BIT(VARYING_SLOT_VAR0 + 31);

   CHECK(!panvk_mesh_layout_init(&layout, one_vtx | prim_33, prim_33, 4, 2, 3),
         "33 primitive slots are accepted");
   CHECK(panvk_mesh_layout_init(&layout, one_vtx | prim_32, prim_32, 4, 2, 3),
         "32 primitive slots are refused");

   /* 每顶点槽 33 个：POS 与 32 个通用槽。 */
   uint64_t vtx_33 = SLOT_BIT(VARYING_SLOT_POS);

   for (unsigned v = 0; v < 32; v++)
      vtx_33 |= SLOT_BIT(VARYING_SLOT_VAR0 + v);

   const uint64_t vtx_32 = vtx_33 & ~SLOT_BIT(VARYING_SLOT_VAR0 + 31);

   CHECK(!panvk_mesh_layout_init(&layout, vtx_33 | PRIM_EXTRA_MASK,
                                 PRIM_EXTRA_MASK, 4, 2, 3),
         "33 vertex slots are accepted");
   CHECK(panvk_mesh_layout_init(&layout, vtx_32 | PRIM_EXTRA_MASK,
                                PRIM_EXTRA_MASK, 4, 2, 3),
         "32 vertex slots are refused");

   /* 255 与 256 两个边界都收，257 拒绝：上限就是报告的 256。 */
   CHECK(panvk_mesh_layout_init(&layout, one_vtx | PRIM_EXTRA_MASK,
                                PRIM_EXTRA_MASK, 255, 255, 3),
         "255 output vertices and primitives are refused");
   CHECK(panvk_mesh_layout_init(&layout, one_vtx | PRIM_EXTRA_MASK,
                                PRIM_EXTRA_MASK, 256, 256, 3),
         "256 output vertices and primitives are refused");
}

/* 分量类型的记录与 16 位掩码。输入是 nir_alu_type 的全部枚举值，含
 * nir_type_invalid 这个"类型未定"的取值与四种基类型。 */
static void
test_types(void)
{
   struct panvk_mesh_layout layout;
   const uint64_t prim_in =
      SLOT_BIT(VARYING_SLOT_PRIMITIVE_ID) | PRIM_EXTRA_MASK;

   CHECK(panvk_mesh_layout_init(&layout,
                                SLOT_BIT(VARYING_SLOT_POS) |
                                   SLOT_BIT(VARYING_SLOT_VAR0) | prim_in,
                                prim_in, 4, 2, 3),
         "the two-slot layout is refused");
   CHECK(layout.vtx_slot_count == 2 && layout.prim_slot_count == 1,
         "the two-slot layout has %u vertex and %u primitive slots",
         layout.vtx_slot_count, layout.prim_slot_count);

   static const nir_alu_type types[] = {
      nir_type_invalid,
      nir_type_int,   nir_type_uint,   nir_type_bool,   nir_type_float,
      nir_type_bool1, nir_type_bool8,  nir_type_bool16, nir_type_bool32,
      nir_type_int1,  nir_type_int8,   nir_type_int16,  nir_type_int32,
      nir_type_int64, nir_type_uint1,  nir_type_uint8,  nir_type_uint16,
      nir_type_uint32, nir_type_uint64, nir_type_float16, nir_type_float32,
      nir_type_float64,
   };

   for (unsigned i = 0; i < ARRAY_SIZE(types); i++) {
      const nir_alu_type type = types[i];
      const bool is16 = nir_alu_type_get_type_size(type) == 16;

      layout.vtx_io16_mask = 0;
      layout.prim_io16_mask = 0;
      panvk_mesh_layout_set_vtx_type(&layout, 0, type);
      panvk_mesh_layout_set_vtx_type(&layout, 1, nir_type_float32);
      panvk_mesh_layout_set_prim_type(&layout, 0, type);

      CHECK(layout.vtx_types[0] == type, "vertex type %d recorded as %d",
            (int)type, (int)layout.vtx_types[0]);
      CHECK(layout.vtx_types[1] == nir_type_float32,
            "vertex type 1 recorded as %d", (int)layout.vtx_types[1]);
      CHECK(layout.prim_types[0] == type, "primitive type %d recorded as %d",
            (int)type, (int)layout.prim_types[0]);
      CHECK(((layout.vtx_io16_mask & 1u) != 0) == is16,
            "vertex 16-bit mask bit 0 is %u for type %d",
            (layout.vtx_io16_mask & 1u) != 0, (int)type);
      CHECK((layout.vtx_io16_mask & 2u) == 0,
            "vertex 16-bit mask bit 1 set by float32");
      CHECK(((layout.prim_io16_mask & 1u) != 0) == is16,
            "primitive 16-bit mask bit 0 is %u for type %d",
            (layout.prim_io16_mask & 1u) != 0, (int)type);
   }

   /* 同一份布局上按位置位、不覆盖别的槽。 */
   layout.vtx_io16_mask = 0;
   layout.prim_io16_mask = 0;
   panvk_mesh_layout_set_vtx_type(&layout, 0, nir_type_uint16);
   panvk_mesh_layout_set_vtx_type(&layout, 1, nir_type_float16);
   CHECK(layout.vtx_io16_mask == 3u, "both vertex slots are 16-bit: mask 0x%x",
         layout.vtx_io16_mask);
   CHECK(layout.vtx_types[0] == nir_type_uint16 &&
            layout.vtx_types[1] == nir_type_float16,
         "two 16-bit types %d %d", (int)layout.vtx_types[0],
         (int)layout.vtx_types[1]);

   /* 每顶点输出的 gl_Position 是 float32，与网格着色器的真实类型一致。 */
   layout.vtx_io16_mask = 0;
   panvk_mesh_layout_set_vtx_type(&layout, 0, nir_type_float32);
   CHECK(layout.vtx_types[0] == nir_type_float32 && layout.vtx_io16_mask == 0,
         "gl_Position stays a 32-bit float");
}

/* 布局的序列化与读回。用例 C 与 F 各存一份再读回：逐字段相同，类型与 16 位掩码也
 * 按写前填的那一份核对。读回的一侧先整块填 0xff，读到的字段必须覆盖它。 */
static void
check_layout_same(const struct panvk_mesh_layout *a,
                  const struct panvk_mesh_layout *b, const char *name)
{
   CHECK(a->max_vertices == b->max_vertices &&
            a->max_primitives == b->max_primitives &&
            a->prim_verts == b->prim_verts,
         "%s: limits %u/%u/%u read back as %u/%u/%u", name, a->max_vertices,
         a->max_primitives, a->prim_verts, b->max_vertices, b->max_primitives,
         b->prim_verts);
   CHECK(a->vtx_slot_count == b->vtx_slot_count &&
            a->prim_slot_count == b->prim_slot_count,
         "%s: slot counts %u/%u read back as %u/%u", name, a->vtx_slot_count,
         a->prim_slot_count, b->vtx_slot_count, b->prim_slot_count);
   CHECK(a->vtx_stride_B == b->vtx_stride_B &&
            a->prim_stride_B == b->prim_stride_B &&
            a->vtx_off_B == b->vtx_off_B && a->prim_off_B == b->prim_off_B &&
            a->slot_B == b->slot_B,
         "%s: strides and offsets %u/%u/%u/%u/%u read back as "
         "%u/%u/%u/%u/%u",
         name, a->vtx_stride_B, a->prim_stride_B, a->vtx_off_B, a->prim_off_B,
         a->slot_B, b->vtx_stride_B, b->prim_stride_B, b->vtx_off_B,
         b->prim_off_B, b->slot_B);
   CHECK(a->vtx_io16_mask == b->vtx_io16_mask &&
            a->prim_io16_mask == b->prim_io16_mask,
         "%s: 16-bit masks 0x%x/0x%x read back as 0x%x/0x%x", name,
         a->vtx_io16_mask, a->prim_io16_mask, b->vtx_io16_mask,
         b->prim_io16_mask);

   for (unsigned i = 0; i < PANVK_MESH_MAX_SLOTS; i++) {
      CHECK(a->vtx_slots[i] == b->vtx_slots[i],
            "%s: vertex slot %u is %u after reading back, want %u", name, i,
            b->vtx_slots[i], a->vtx_slots[i]);
      CHECK(a->prim_slots[i] == b->prim_slots[i],
            "%s: primitive slot %u is %u after reading back, want %u", name, i,
            b->prim_slots[i], a->prim_slots[i]);
      CHECK(a->vtx_types[i] == b->vtx_types[i],
            "%s: vertex type %u is %d after reading back, want %d", name, i,
            (int)b->vtx_types[i], (int)a->vtx_types[i]);
      CHECK(a->prim_types[i] == b->prim_types[i],
            "%s: primitive type %u is %d after reading back, want %d", name, i,
            (int)b->prim_types[i], (int)a->prim_types[i]);
   }
}

static void
test_serialize(void)
{
   /* 两份都带两类槽：C 有每顶点与每图元槽，F 也有；类型按槽填两种，其中一项 16 位。 */
   static const char *names[] = {"C line-perprim", "F wg128"};

   for (unsigned c = 0; c < ARRAY_SIZE(names); c++) {
      const struct layout_case *lc = find_layout_case(names[c]);

      CHECK(lc != NULL, "%s: no such layout case", names[c]);
      if (!lc)
         continue;

      struct panvk_mesh_layout layout;

      CHECK(build_case_layout(lc, &layout), "%s: layout refused", names[c]);

      for (unsigned s = 0; s < layout.vtx_slot_count; s++)
         panvk_mesh_layout_set_vtx_type(&layout, s,
                                        s == 1 ? nir_type_float16
                                               : nir_type_float32);
      for (unsigned s = 0; s < layout.prim_slot_count; s++)
         panvk_mesh_layout_set_prim_type(&layout, s,
                                         s == 0 ? nir_type_uint16
                                                : nir_type_uint32);

      struct blob blob;

      blob_init(&blob);
      panvk_mesh_layout_serialize(&blob, &layout);

      /* 网格着色器的这一段在布局之后是裁剪与剔除距离个数两个字节，再一个
       * 字节"有无任务段"（panvk_shader 的 mesh_has_task，写法见 panvk_vX_shader.c
       * 的序列化）。这里按同一层次序写同一串字节再读回，钉住它们的先后与取值。 */
      blob_write_uint8(&blob, 1);
      blob_write_uint8(&blob, 2);
      blob_write_uint8(&blob, 1);
      CHECK(blob.size == sizeof(layout) + 3,
            "%s: the layout and the three bytes after it take %u bytes",
            names[c], (unsigned)blob.size);
      CHECK(!blob.out_of_memory, "%s: writing the layout ran out of memory",
            names[c]);

      struct blob_reader reader;
      struct panvk_mesh_layout back;

      blob_reader_init(&reader, blob.data, blob.size);
      memset(&back, 0xff, sizeof(back));
      panvk_mesh_layout_deserialize(&reader, &back);
      CHECK(!reader.overrun, "%s: reading the layout back overran the blob",
            names[c]);
      check_layout_same(&layout, &back, names[c]);

      const uint8_t clip_count = blob_read_uint8(&reader);
      const uint8_t cull_count = blob_read_uint8(&reader);
      const uint8_t has_task = blob_read_uint8(&reader);

      CHECK(!reader.overrun && clip_count == 1 && cull_count == 2,
            "%s: the distance counts read back as %u and %u, want 1 and 2",
            names[c], (unsigned)clip_count, (unsigned)cull_count);
      CHECK(!reader.overrun && has_task == 1,
            "%s: the has-task byte reads back as %u, want 1", names[c],
            (unsigned)has_task);
      CHECK((size_t)(reader.current - reader.data) == sizeof(layout) + 3,
            "%s: the three bytes end at %u, want %u", names[c],
            (unsigned)(reader.current - reader.data),
            (unsigned)(sizeof(layout) + 3));
      blob_finish(&blob);

      /* 另一个取值同样原样读回：两个取值都是驱动的合法取值（0 无任务段、1 有）。 */
      blob_init(&blob);
      panvk_mesh_layout_serialize(&blob, &layout);
      blob_write_uint8(&blob, 0);
      blob_write_uint8(&blob, 0);
      blob_write_uint8(&blob, 0);
      blob_reader_init(&reader, blob.data, blob.size);
      panvk_mesh_layout_deserialize(&reader, &back);
      blob_read_uint8(&reader);
      blob_read_uint8(&reader);
      CHECK(!reader.overrun && blob_read_uint8(&reader) == 0,
            "%s: the has-task byte reads back wrong for the value 0", names[c]);
      blob_finish(&blob);

      /* 少一个字节的数据读到一半就 overrun：调用方据此拒绝。 */
      struct blob short_blob;

      blob_init(&short_blob);
      panvk_mesh_layout_serialize(&short_blob, &layout);
      blob_reader_init(&reader, short_blob.data, short_blob.size - 1);
      memset(&back, 0xff, sizeof(back));
      panvk_mesh_layout_deserialize(&reader, &back);
      CHECK(reader.overrun, "%s: a short blob is accepted", names[c]);
      blob_finish(&short_blob);
   }
}

int
main(void)
{
   test_layout_cases();
   fflush(stdout);
   test_field_offsets();
   fflush(stdout);
   test_lin_to_xyz();
   fflush(stdout);
   test_grid_check();
   fflush(stdout);
   test_grid_423();
   fflush(stdout);
   test_refusals();
   fflush(stdout);
   test_types();
   fflush(stdout);
   test_serialize();
   fflush(stdout);

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
