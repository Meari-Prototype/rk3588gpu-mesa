/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 软件遍历按结点类型分派的主机单测。
 *
 * NIR 遍历（panvk_nir_rt.c）按 bvh/pan_bvh.h 的 PAN_BVH_TEST_* 三个位逐层测试结点号，
 * 嵌套次序与 PAN_BVH_TRAVERSAL_CASE 相同。这里核对：
 *   1. 三角形、box32、实例、AABB、box16 五种类型各自落到同名分支；结点号带不同的
 *      偏移位、绝对结点号带 BVH 基址的高位时结果不变；
 *   2. 三个位与类型编码的关系：第一层的位在三角形里没有、在其余四类里都有；第二层
 *      的位在实例与 AABB 里有、在 box16 与 box32 里没有；第三层（第 0 位）在 box32
 *      与 AABB 里为 1、在 box16 与实例里为 0；
 *   3. f32 到 f16 的保守取整六个例子（正数、负数、0、f16 的最大有限值、超出 f16 范围、
 *      非规格化数）：最小值不大于原值、最大值不小于原值；
 *   4. 用 C 按 pan_bvh.h 的布局手工搭"顶层根 box32 → 实例 → 底层根 box32 → box16 →
 *      三角形"，按 PAN_BVH_TRAVERSAL_CASE 分派做一次参照遍历：射向三角形的光线命中，
 *      t、图元号、实例号与全 box32 的同一棵树相同；偏到三角形之外的光线不命中。另把
 *      第一层换成按 ffs(pan_bvh_node_box32) - 1 推出的第 0 位（曾经的错误写法）再遍历
 *      一次，实例结点因此落进三角形分支，光线不命中，以此说明本测试能挡住这类错误。
 * 参照遍历只用于核对布局与分派，不核对 NIR 的求交细节（水密求交、剔除、栈溢出回溯）。
 * 只测纯计算，不建设备。
 */
// 文档：D12-ADV-RT

#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <vulkan/vulkan.h>

#include "bvh/pan_bvh.h"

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

static const char *const case_names[] = {"triangle", "box32", "instance", "aabb",
                                         "box16"};

/* 曾经的错误写法：第一层测 ffs(pan_bvh_node_box32) - 1，即 box32（5）的最低位第 0 位，
 * 其余两层不变。 */
#define BUGGY_FIRST_LEVEL_BIT (pan_bvh_node_box32 & -pan_bvh_node_box32)
static_assert(BUGGY_FIRST_LEVEL_BIT == 1, "lowest set bit of box32 type");

static unsigned
buggy_case(uint64_t node)
{
   if (!(node & BUGGY_FIRST_LEVEL_BIT))
      return PAN_BVH_CASE_TRIANGLE;
   if (!(node & PAN_BVH_TEST_LEAF))
      return PAN_BVH_CASE_BOX32;
   if (!(node & PAN_BVH_TEST_AABB))
      return PAN_BVH_CASE_INSTANCE;
   return PAN_BVH_CASE_AABB;
}

static unsigned
fixed_case(uint64_t node)
{
   return PAN_BVH_TRAVERSAL_CASE(node);
}

static void
check_cases(void)
{
   static const struct {
      uint32_t type;
      unsigned expect;
   } types[] = {
      {pan_bvh_node_triangle, PAN_BVH_CASE_TRIANGLE},
      {pan_bvh_node_box32, PAN_BVH_CASE_BOX32},
      {pan_bvh_node_instance, PAN_BVH_CASE_INSTANCE},
      {pan_bvh_node_aabb, PAN_BVH_CASE_AABB},
      {pan_bvh_node_box16, PAN_BVH_CASE_BOX16},
   };
   /* 结点偏移（相对 BVH 起点）：0、64、128 与接近 32 位结点号上界的一个。 */
   static const uint32_t offsets[] = {0, 64, 128, 0x7fffffc0u};
   /* 绝对结点号 = BVH 起点地址右移 3 位 + 相对结点号，基址取 0、开发板一类的
    * 0x1_0000_0000 与 45 位上界附近的值（都是 64 字节对齐）。 */
   static const uint64_t bases[] = {0, 0x100000000ull >> 3, 0x1fffffffffc0ull >> 3};

   for (unsigned t = 0; t < 5; t++) {
      for (unsigned o = 0; o < 4; o++) {
         for (unsigned b = 0; b < 3; b++) {
            uint32_t rel = PAN_BVH_PACK_NODE_ID(offsets[o], types[t].type);
            uint64_t abs = bases[b] + rel;
            unsigned got_rel = PAN_BVH_TRAVERSAL_CASE(rel);
            unsigned got_abs = PAN_BVH_TRAVERSAL_CASE(abs);
            CHECK(got_rel == types[t].expect,
                  "type %u offset 0x%x: relative node 0x%08x reached %s, expected %s",
                  types[t].type, offsets[o], rel, case_names[got_rel],
                  case_names[types[t].expect]);
            CHECK(got_abs == types[t].expect,
                  "type %u offset 0x%x base 0x%" PRIx64
                  ": absolute node 0x%" PRIx64 " reached %s, expected %s",
                  types[t].type, offsets[o], bases[b], abs, case_names[got_abs],
                  case_names[types[t].expect]);
         }
      }
   }

   CHECK(!(pan_bvh_node_triangle & PAN_BVH_TEST_NOT_TRIANGLE),
         "first-level bit set in triangle type");
   CHECK((pan_bvh_node_box16 & PAN_BVH_TEST_NOT_TRIANGLE) &&
            (pan_bvh_node_box32 & PAN_BVH_TEST_NOT_TRIANGLE) &&
            (pan_bvh_node_instance & PAN_BVH_TEST_NOT_TRIANGLE) &&
            (pan_bvh_node_aabb & PAN_BVH_TEST_NOT_TRIANGLE),
         "first-level bit missing in box16/box32/instance/aabb type");
   CHECK(!(pan_bvh_node_box16 & PAN_BVH_TEST_LEAF) &&
            !(pan_bvh_node_box32 & PAN_BVH_TEST_LEAF),
         "second-level bit set in box16/box32");
   CHECK((pan_bvh_node_instance & PAN_BVH_TEST_LEAF) &&
            (pan_bvh_node_aabb & PAN_BVH_TEST_LEAF),
         "second-level bit missing in instance/aabb");
   CHECK((pan_bvh_node_box32 & PAN_BVH_TEST_BOX32) &&
            !(pan_bvh_node_box16 & PAN_BVH_TEST_BOX32),
         "fourth-level bit does not split box32 from box16");
   CHECK(!(pan_bvh_node_instance & PAN_BVH_TEST_AABB), "third-level bit set in instance");

   /* 错误写法下实例结点落进三角形分支（开发板上所有光线查询读回 0 的根因）。 */
   CHECK(buggy_case(pan_bvh_node_instance) == PAN_BVH_CASE_TRIANGLE,
         "old first-level bit no longer misroutes instance (test is stale)");
}

/* ---- f16 保守取整 ------------------------------------------------------ */

/* 一个例子的两条结论：最小值不大于原值、最大值不小于原值；另外两个都不该是 NaN。
 * 期望的位型另核对，避免"两边都退到 0/Inf 也算通过"的假通过。 */
static void
check_f16_case(const char *name, float value, float expect_min, float expect_max)
{
   const uint16_t min_bits = pan_bvh_f32_to_f16_bits(value, false);
   const uint16_t max_bits = pan_bvh_f32_to_f16_bits(value, true);
   const float min_value = pan_bvh_f16_bits_to_f32(min_bits);
   const float max_value = pan_bvh_f16_bits_to_f32(max_bits);

   CHECK(!isnan(min_value) && !isnan(max_value), "%s: converted to NaN", name);
   CHECK(min_value <= value, "%s: min %f > value %f", name, min_value, value);
   CHECK(max_value >= value, "%s: max %f < value %f", name, max_value, value);
   CHECK(min_value == expect_min, "%s: min %f, expected %f", name, min_value,
         expect_min);
   CHECK(max_value == expect_max, "%s: max %f, expected %f", name, max_value,
         expect_max);
}

static void
check_f16_conservative(void)
{
   /* 1 与下一个 f16 值 1 + 2^-10 之间取 1 + 2^-12：最近值是 1，最小值不动、最大值
    * 往上走一个 ULP。 */
   const float positive = 1.0f + 0x1p-12f;
   check_f16_case("positive", positive, 1.0f, 1.0f + 0x1p-10f);

   /* 负数的方向相反：最近值是 -1，最小值往下走一个 ULP、最大值不动。 */
   check_f16_case("negative", -positive, -(1.0f + 0x1p-10f), -1.0f);

   /* ±0 保持符号，两个方向都不动。 */
   check_f16_case("zero", 0.0f, 0.0f, 0.0f);
   check_f16_case("negative zero", -0.0f, -0.0f, -0.0f);

   /* f16 的最大有限值精确可表示。 */
   check_f16_case("f16 max finite", 65504.0f, 65504.0f, 65504.0f);

   /* 超出 f16 范围：最小值取最大有限值（不大于原值），最大值取 +Inf（不小于原值）。 */
   check_f16_case("out of f16 range", 1.0e6f, 65504.0f, INFINITY);

   /* 非规格化：2^-25 正好在两个值的中点，最近值按偶数取 0；最小值是 0、最大值是
    * 最小非规格化数 2^-24。 */
   check_f16_case("subnormal", 0x1p-25f, 0.0f, 0x1p-24f);
}

/* ---- 参照遍历 ---------------------------------------------------------- */

/* 模拟的 GPU 地址空间：arena[addr - ARENA_BASE]，基址 64 字节对齐。 */
#define ARENA_BASE 0x100000000ull
#define ARENA_SIZE 2048u
static uint64_t arena_storage[ARENA_SIZE / 8];
#define arena ((uint8_t *)arena_storage)

#define TLAS_ADDR (ARENA_BASE + 0)
#define BLAS_ADDR (ARENA_BASE + 1024)
#define BVH_OFFSET 128u /* 两个结构的 bvh_offset，64 字节对齐 */

static void *
at(uint64_t addr)
{
   return &arena[addr - ARENA_BASE];
}

static vk_aabb
make_aabb(float x0, float y0, float z0, float x1, float y1, float z1)
{
   vk_aabb a = {{x0, y0, z0}, {x1, y1, z1}};
   return a;
}

static void
init_box(struct pan_bvh_box32_node *box, uint32_t child, vk_aabb child_box)
{
   memset(box, 0, sizeof(*box));
   for (unsigned i = 0; i < 4; i++) {
      box->children[i] = PAN_BVH_INVALID_NODE;
      box->coords[i] = make_aabb(NAN, NAN, NAN, NAN, NAN, NAN);
   }
   box->children[0] = child;
   box->coords[0] = child_box;
}

/* box16 结点：无效儿子的六个 f16 写 NaN（位型 0x7e00），有效儿子的包围盒按保守取整
 * 写。 */
static void
init_box16(struct pan_bvh_box16_node *box, uint32_t child, vk_aabb child_box)
{
   memset(box, 0, sizeof(*box));
   for (unsigned i = 0; i < 4; i++) {
      box->children[i] = PAN_BVH_INVALID_NODE;
      box->coords[i].min_x = 0x7e00u;
      box->coords[i].min_y = 0x7e00u;
      box->coords[i].min_z = 0x7e00u;
      box->coords[i].max_x = 0x7e00u;
      box->coords[i].max_y = 0x7e00u;
      box->coords[i].max_z = 0x7e00u;
   }
   box->children[0] = child;
   box->coords[0].min_x = pan_bvh_f32_to_f16_bits(child_box.min.x, false);
   box->coords[0].min_y = pan_bvh_f32_to_f16_bits(child_box.min.y, false);
   box->coords[0].min_z = pan_bvh_f32_to_f16_bits(child_box.min.z, false);
   box->coords[0].max_x = pan_bvh_f32_to_f16_bits(child_box.max.x, true);
   box->coords[0].max_y = pan_bvh_f32_to_f16_bits(child_box.max.y, true);
   box->coords[0].max_z = pan_bvh_f32_to_f16_bits(child_box.max.z, true);
}

static void
set_translate(mat3x4 *m, float tx, float ty, float tz)
{
   memset(m, 0, sizeof(*m));
   m->values[0][0] = m->values[1][1] = m->values[2][2] = 1.0f;
   m->values[0][3] = tx;
   m->values[1][3] = ty;
   m->values[2][3] = tz;
}

/* 顶层：根 box32（相对结点号 5）一个儿子是实例结点（偏移 128）；实例把底层结构平移
 * 到 x + 10。底层：根 box32（偏移 0）一个儿子是中间结点（偏移 128），中间结点是
 * box16 或 box32 二者之一，其一个儿子是三角形 (0,0,0)、(1,0,0)、(0,1,0)（偏移 256）。
 * 两棵树的结点号、图元号与实例号都相同，只有中间结点的类型与包围盒的写法不同。 */
#define INSTANCE_CUSTOM_INDEX 7u
#define TRIANGLE_ID           3u
#define MID_NODE_OFFSET       128u
#define TRIANGLE_OFFSET       256u

static void
build_scene(bool use_box16)
{
   memset(arena, 0, ARENA_SIZE);

   struct pan_accel_struct_header *blas_hdr = at(BLAS_ADDR);
   blas_hdr->bvh_offset = BVH_OFFSET;
   uint64_t blas_bvh = BLAS_ADDR + BVH_OFFSET;
   uint32_t tri_id = PAN_BVH_PACK_NODE_ID(TRIANGLE_OFFSET, pan_bvh_node_triangle);
   uint32_t mid_id =
      PAN_BVH_PACK_NODE_ID(MID_NODE_OFFSET, use_box16 ? pan_bvh_node_box16
                                                      : pan_bvh_node_box32);
   const vk_aabb tri_box = make_aabb(0, 0, 0, 1, 1, 0);

   init_box(at(blas_bvh), mid_id, tri_box);
   if (use_box16)
      init_box16(at(blas_bvh + MID_NODE_OFFSET), tri_id, tri_box);
   else
      init_box(at(blas_bvh + MID_NODE_OFFSET), tri_id, tri_box);

   struct pan_bvh_triangle_node *tri = at(blas_bvh + TRIANGLE_OFFSET);
   const float v[3][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
   memcpy(tri->coords, v, sizeof(v));
   tri->triangle_id = TRIANGLE_ID;
   tri->geometry_id_and_flags = VK_GEOMETRY_OPAQUE;

   struct pan_accel_struct_header *tlas_hdr = at(TLAS_ADDR);
   tlas_hdr->bvh_offset = BVH_OFFSET;
   uint64_t tlas_bvh = TLAS_ADDR + BVH_OFFSET;
   uint32_t inst_id = PAN_BVH_PACK_NODE_ID(128u, pan_bvh_node_instance);
   init_box(at(tlas_bvh), inst_id, make_aabb(10, 0, 0, 11, 1, 0));
   struct pan_bvh_instance_node *inst = at(tlas_bvh + PAN_BVH_ID_TO_OFFSET(inst_id));
   inst->bvh_ptr = PAN_BVH_ADDR_TO_NODE(BLAS_ADDR + blas_hdr->bvh_offset);
   inst->bvh_offset = blas_hdr->bvh_offset;
   inst->custom_instance_and_mask = INSTANCE_CUSTOM_INDEX | (0xffu << 24);
   set_translate(&inst->wto_matrix, -10, 0, 0);
   set_translate(&inst->otw_matrix, 10, 0, 0);
}

struct ray {
   float o[3], d[3];
};

struct hit {
   bool hit;
   float t;
   uint32_t primitive_id;
   uint32_t custom_index;
};

static float
safe_inv(float d)
{
   return d == 0.0f ? FLT_MAX : fminf(fmaxf(1.0f / d, -FLT_MAX), FLT_MAX);
}

static bool
ray_box(const struct ray *r, const vk_aabb *box, float tmax)
{
   const float lo[3] = {box->min.x, box->min.y, box->min.z};
   const float hi[3] = {box->max.x, box->max.y, box->max.z};
   if (isnan(lo[0]))
      return false;
   float t0 = 0.0f, t1 = tmax;
   for (unsigned i = 0; i < 3; i++) {
      float inv = safe_inv(r->d[i]);
      float a = (lo[i] - r->o[i]) * inv, b = (hi[i] - r->o[i]) * inv;
      t0 = fmaxf(t0, fminf(a, b));
      t1 = fminf(t1, fmaxf(a, b));
   }
   return t1 >= t0;
}

/* Möller–Trumbore；参照遍历只需要命中与否和 t，不做水密判定。 */
static bool
ray_triangle(const struct ray *r, const float v[3][3], float *t_out)
{
   float e1[3], e2[3], p[3], s[3], q[3];
   for (unsigned i = 0; i < 3; i++) {
      e1[i] = v[1][i] - v[0][i];
      e2[i] = v[2][i] - v[0][i];
      s[i] = r->o[i] - v[0][i];
   }
   p[0] = r->d[1] * e2[2] - r->d[2] * e2[1];
   p[1] = r->d[2] * e2[0] - r->d[0] * e2[2];
   p[2] = r->d[0] * e2[1] - r->d[1] * e2[0];
   float det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2];
   if (fabsf(det) < 1e-12f)
      return false;
   float u = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) / det;
   q[0] = s[1] * e1[2] - s[2] * e1[1];
   q[1] = s[2] * e1[0] - s[0] * e1[2];
   q[2] = s[0] * e1[1] - s[1] * e1[0];
   float w = (r->d[0] * q[0] + r->d[1] * q[1] + r->d[2] * q[2]) / det;
   if (u < 0 || w < 0 || u + w > 1)
      return false;
   *t_out = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) / det;
   return *t_out >= 0;
}

static void
transform(const mat3x4 *m, const float in[3], float w, float out[3])
{
   for (unsigned r = 0; r < 3; r++)
      out[r] = m->values[r][0] * in[0] + m->values[r][1] * in[1] +
               m->values[r][2] * in[2] + m->values[r][3] * w;
}

/* 栈项：BVH 基址（地址右移 3 位）、相对结点号、是否在底层结构里（决定用哪条光线）。 */
struct stack_entry {
   uint64_t base;
   uint32_t node;
   bool in_blas;
   uint32_t custom_index;
};

static struct hit
reference_traverse(uint64_t tlas_addr, const struct ray *world, float tmax,
                   unsigned (*classify)(uint64_t node))
{
   struct hit h = {false, tmax, 0, 0};
   struct stack_entry stack[16];
   unsigned sp = 0;
   struct ray object = *world;

   const struct pan_accel_struct_header *hdr = at(tlas_addr);
   stack[sp++] = (struct stack_entry){(tlas_addr + hdr->bvh_offset) >> 3,
                                      PAN_BVH_ROOT_NODE, false, 0};

   /* 每个结点至多访问一次，循环次数有上界。 */
   for (unsigned iter = 0; sp > 0 && iter < 64; iter++) {
      struct stack_entry e = stack[--sp];
      uint64_t global = e.base + e.node;
      uint64_t addr = (uint64_t)PAN_BVH_NODE_TO_ADDR(global);
      const struct ray *r = e.in_blas ? &object : world;

      switch (classify(global)) {
      case PAN_BVH_CASE_BOX32: {
         const struct pan_bvh_box32_node *box = at(addr);
         for (unsigned i = 0; i < 4 && sp < 16; i++) {
            if (box->children[i] != PAN_BVH_INVALID_NODE &&
                ray_box(r, &box->coords[i], h.t))
               stack[sp++] = (struct stack_entry){e.base, box->children[i], e.in_blas,
                                                  e.custom_index};
         }
         break;
      }
      case PAN_BVH_CASE_BOX16: {
         const struct pan_bvh_box16_node *box = at(addr);
         for (unsigned i = 0; i < 4 && sp < 16; i++) {
            vk_aabb coords = pan_bvh_aabb16_to_f32(&box->coords[i]);
            if (box->children[i] != PAN_BVH_INVALID_NODE &&
                ray_box(r, &coords, h.t))
               stack[sp++] = (struct stack_entry){e.base, box->children[i], e.in_blas,
                                                  e.custom_index};
         }
         break;
      }
      case PAN_BVH_CASE_INSTANCE: {
         const struct pan_bvh_instance_node *inst = at(addr);
         transform(&inst->wto_matrix, world->o, 1.0f, object.o);
         transform(&inst->wto_matrix, world->d, 0.0f, object.d);
         uint64_t blas_base = inst->bvh_ptr & ((1ull << 45) - 1);
         if (sp < 16)
            stack[sp++] = (struct stack_entry){blas_base, PAN_BVH_ROOT_NODE, true,
                                               inst->custom_instance_and_mask & 0xffffffu};
         break;
      }
      case PAN_BVH_CASE_TRIANGLE: {
         const struct pan_bvh_triangle_node *tri = at(addr);
         float t;
         if (ray_triangle(r, tri->coords, &t) && t < h.t) {
            h.hit = true;
            h.t = t;
            h.primitive_id = tri->triangle_id;
            h.custom_index = e.custom_index;
         }
         break;
      }
      case PAN_BVH_CASE_AABB:
         /* 本场景没有 AABB 叶。 */
         break;
      }
   }
   return h;
}

static void
check_reference_traversal(void)
{
   /* 世界空间 (10.25, 0.25, -1) 沿 +z 射向平移后的三角形，t = 1。
    * 落在实例包围盒内、三角形斜边之外：(10.75, 0.75)。 */
   const struct ray hit_ray = {{10.25f, 0.25f, -1.0f}, {0, 0, 1}};
   const struct ray miss_ray = {{10.75f, 0.75f, -1.0f}, {0, 0, 1}};

   /* 底层根 box32 → box16 → 三角形：命中的 t、图元号与实例号应当与全 box32 的同一
    * 棵树相同。 */
   build_scene(true);
   struct hit h16 = reference_traverse(TLAS_ADDR, &hit_ray, 100.0f, fixed_case);
   CHECK(h16.hit, "box16 reference traversal: ray toward triangle did not hit");
   CHECK(h16.hit && fabsf(h16.t - 1.0f) < 1e-6f,
         "box16 reference traversal: t=%f, expected 1", h16.t);
   CHECK(h16.primitive_id == TRIANGLE_ID,
         "box16 reference traversal: primitive_id=%u, expected %u", h16.primitive_id,
         TRIANGLE_ID);
   CHECK(h16.custom_index == INSTANCE_CUSTOM_INDEX,
         "box16 reference traversal: custom index=%u, expected %u", h16.custom_index,
         INSTANCE_CUSTOM_INDEX);

   struct hit h16_miss =
      reference_traverse(TLAS_ADDR, &miss_ray, 100.0f, fixed_case);
   CHECK(!h16_miss.hit, "box16 reference traversal: ray beside triangle hit (t=%f)",
         h16_miss.t);

   build_scene(false);
   struct hit h32 = reference_traverse(TLAS_ADDR, &hit_ray, 100.0f, fixed_case);
   CHECK(h32.hit, "box32 reference traversal: ray toward triangle did not hit");
   CHECK(h32.hit && fabsf(h32.t - 1.0f) < 1e-6f,
         "box32 reference traversal: t=%f, expected 1", h32.t);
   CHECK(h32.primitive_id == TRIANGLE_ID,
         "box32 reference traversal: primitive_id=%u, expected %u", h32.primitive_id,
         TRIANGLE_ID);
   CHECK(h32.custom_index == INSTANCE_CUSTOM_INDEX,
         "box32 reference traversal: custom index=%u, expected %u", h32.custom_index,
         INSTANCE_CUSTOM_INDEX);

   struct hit h32_miss =
      reference_traverse(TLAS_ADDR, &miss_ray, 100.0f, fixed_case);
   CHECK(!h32_miss.hit, "box32 reference traversal: ray beside triangle hit (t=%f)",
         h32_miss.t);

   CHECK(h16.hit == h32.hit && h16.t == h32.t &&
            h16.primitive_id == h32.primitive_id &&
            h16.custom_index == h32.custom_index,
         "box16 tree gives a different hit than the all-box32 tree");

   /* 错误的第一层位：实例结点按三角形求交，进不了底层结构。 */
   struct hit h = reference_traverse(TLAS_ADDR, &hit_ray, 100.0f, buggy_case);
   CHECK(!h.hit, "old first-level bit still reached the triangle (test is stale)");
}

int
main(void)
{
   check_cases();
   check_f16_conservative();
   check_reference_traversal();

   printf("panvk_rt_dispatch_test: %s (%d checks failed)\n",
          failures == 0 ? "PASS" : "FAIL", failures);

   return failures == 0 ? 0 : 1;
}
