/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 多视口的视口数组单测。
 *
 * 用例用 nir_builder 直接在 NIR 上建顶点着色器，不经 SPIR-V：写 gl_Position，
 * 按用例决定写不写 gl_ViewportIndex。建好后按驱动的次序降低：
 *   1. nir_lower_io_vars_to_temporaries（panvk_vX_shader.c）：输出变量转为
 *      临时变量加末尾块的一次拷贝；
 *   2. nir_lower_var_copies 与 nir_lower_vars_to_ssa（bifrost_compile.c）；
 *   3. nir_assign_io_var_locations 与 nir_lower_io（panvk_vX_shader.c）：
 *      末尾块的拷贝变成 store_output；
 *   4. pan_nir_order_position_after_viewport_index 与 nir_lower_viewport_transform
 *      （bifrost_postprocess_nir 的顶点分支）：视口号的写排到位置的写之前，视口变换
 *      在 gl_Position 的 store_output 前面生成 load_viewport_scale/offset。
 * 之后运行 panvk_nir_lower_viewport_index，断言五件事：
 *   1. 没写视口号的程序返回 false，NIR 打印结果逐字不变；
 *   2. 写了视口号的程序两条视口 sysval 消失，换成按地址读全局内存，地址与活动视口
 *      个数各来自一条 sysval 推常量；
 *   3. 视口号越界时用 bcsel 选 0 号视口；
 *   4. 视口个数 1、2、16 与视口号 0、15、16 的组合都能降、降完的 NIR 通过校验、
 *      一条视口 sysval 都不剩；
 *   5. 数组里一条记录的算式与 0 号视口那组 sysval 的算式逐项相同，含高为负、深度
 *      范围倒置与要套下限的深度范围。
 *
 * 片段着色器一侧的三个用例（用例 6、7、8，见下文）：打开多视口
 * 时片段着色器里多出"按视口号取裁剪框、框外丢弃"的一段；不打开时不加，且二进制与
 * 参照编法逐字节相同（用例 7 把能力关闭时的次序冻结成一条基线路径，与当前
 * 驱动路径的镜像编出的二进制比）；逐视口裁剪框的算式单独用一条纯算式用例核对。
 *
 * 用例 9 把一次绘制的全部裁剪框（硬件框、逐视口框、两面剔除）对着规范逐像素核对，
 * 输入是一致性测试扩展动态状态里视口与裁剪框各用例的取值；用例 10 核视口个数与
 * 裁剪框变化时的判脏。
 *
 * 用例 11 核视口号在位置之后才算出的程序；用例 12 核一致性测试里写视口号的两种程序
 * （顶点着色器、几何着色器的光栅化段）走完整个后处理之后按写入的视口号取数组。
 */
// 文档：VK-RAST-VPORT

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "compiler/glsl_types.h"
/* mesa 的 nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "compiler/shader_enums.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
#include "util/ralloc.h"
#include "util/u_dynarray.h"

#include "panvk_clip_cull.h"
#include "panvk_polygon_mode_gs.h"
#include "panvk_viewport_array.h"
#include "panvk_viewport_array_nir.h"

/* 本开发板的 GPU_ID（arch 10、PROD 0x6、VER 0x700） */
#define GPU_ARCH 10u

/* 同一个 GPU_ID 的整数形式，按 v10 编路径与型号表时用（同 panvk_nir_lower_poly_test.c） */
#define BOARD_GPU_ID 0xa8670005u

/* 驱动填 panvk_viewport_array_layout 的来源（panvk_vX_shader.c）：
 *   sysval_base  = SYSVALS_PUSH_CONST_BASE = MAX_PUSH_CONSTANTS_SIZE
 *   addr_offset  = offsetof(struct panvk_graphics_sysvals, viewport_array.addr)
 *   count_offset = offsetof(struct panvk_graphics_sysvals, viewport_array.count)
 *   entry_stride = PANVK_VIEWPORT_ARRAY_ENTRY_SIZE
 * panvk_shader.h 要 vulkan 运行时的一组头，单测不链接它，两个偏移当标签用：驱动按
 * 结构体的 offsetof 填，这里取一对 8 字节对齐的相邻值，核对降出来的每条推常量读取
 * 用的偏移与传进去的这一组一致。
 */
#define TEST_SYSVAL_BASE  128u
#define TEST_ADDR_OFFSET  0x100u
#define TEST_COUNT_OFFSET 0x108u

static const struct panvk_viewport_array_layout layout = {
   .sysval_base = TEST_SYSVAL_BASE,
   .addr_offset = TEST_ADDR_OFFSET,
   .count_offset = TEST_COUNT_OFFSET,
   .entry_stride = PANVK_VIEWPORT_ARRAY_ENTRY_SIZE,
};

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

/* 用例要建的顶点着色器写不写视口号，写的话视口号从哪来 */
enum vp_index_kind {
   VP_INDEX_NONE,
   VP_INDEX_CONST,
   VP_INDEX_FROM_INSTANCE,
};

static int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

/* 建一个顶点着色器。位置写在视口号之前：末尾块里 gl_Position 的拷贝排在
 * gl_ViewportIndex 之前，与 SPIR-V 里 gl_PerVertex 在前、视口号在后的常见次序一致。
 */
static nir_shader *
build_vs(enum vp_index_kind kind, int32_t const_index)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "panvk viewport array");
   nir_shader *nir = b.shader;

   nir->info.outputs_written |= VARYING_BIT_POS;

   nir_variable *pos = nir_variable_create(nir, nir_var_shader_out,
                                           glsl_vec4_type(), "gl_Position");
   pos->data.location = VARYING_SLOT_POS;
   nir_store_var(&b, pos, nir_imm_vec4(&b, 0.5f, -0.25f, 0.75f, 1.0f), 0xf);

   if (kind != VP_INDEX_NONE) {
      nir_variable *vp = nir_variable_create(nir, nir_var_shader_out,
                                             glsl_int_type(),
                                             "gl_ViewportIndex");
      vp->data.location = VARYING_SLOT_VIEWPORT;
      nir->info.outputs_written |= VARYING_BIT_VIEWPORT;

      /* 常数视口号是"应用把号写死"的情形，实例号是"号由数据算出来"的情形：后者
       * 的值定义在入口块，与驱动里 VARYING_SLOT_VIEWPORT 的值来源同形。 */
      nir_def *index = kind == VP_INDEX_FROM_INSTANCE
                          ? nir_load_instance_id(&b)
                          : nir_imm_int(&b, const_index);
      nir_store_var(&b, vp, index, 0x1);
   }

   /* 与驱动同序：应用没写时先补常量 0，再做 I/O lowering。这个组合不能靠
    * outputs_written 把后面的视口变换送进数组路径。 */
   if (kind == VP_INDEX_NONE) {
      CHECK(panvk_nir_init_viewport_index(nir),
            "the driver must initialize a missing viewport index to zero");
   }

   /* 驱动的降低次序，见文件头。输出变量转成 SSA 之前要先做
    * nir_lower_global_vars_to_local（panvk_vX_shader.c），否则 out@…-temp 还是
    * 临时变量，视口号的来源会留在末尾的拷贝里，与驱动看到的不一样。 */
   nir_lower_io_vars_to_temporaries(nir, nir_shader_get_entrypoint(nir),
                                    nir_var_shader_out);
   nir_lower_var_copies(nir);
   nir_lower_global_vars_to_local(nir);
   nir_lower_vars_to_ssa(nir);
   nir_assign_io_var_locations(nir, nir_var_shader_out);
   nir_lower_io(nir, nir_var_shader_out, glsl_type_size, 0);
   pan_nir_order_position_after_viewport_index(nir);
   nir_lower_viewport_transform(nir);

   nir_validate_shader(nir, "after building the test vertex shader");
   return nir;
}

static unsigned
count_intrinsics(nir_shader *nir, nir_intrinsic_op op)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            if (nir_instr_as_intrinsic(instr)->intrinsic == op)
               count++;
         }
      }
   }

   return count;
}

/* 两条视口 sysval 合起来的条数：降过的程序要一条不剩 */
static unsigned
count_viewport_sysvals(nir_shader *nir)
{
   return count_intrinsics(nir, nir_intrinsic_load_viewport_scale) +
          count_intrinsics(nir, nir_intrinsic_load_viewport_offset);
}

/* sysval 推常量读取的条数。偏移对得上才算，顺带记下第一个的位宽：数组地址是
 * 64 位指针，活动视口个数是 32 位整数。 */
static unsigned
count_sysval_load(nir_shader *nir, uint32_t offset, unsigned *bit_size)
{
   unsigned count = 0;

   if (bit_size != NULL)
      *bit_size = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_push_constant)
               continue;
            if (nir_intrinsic_base(intr) != layout.sysval_base)
               continue;
            if (!nir_src_is_const(intr->src[0]) ||
                nir_src_as_uint(intr->src[0]) != offset)
               continue;

            count++;
            if (bit_size != NULL && *bit_size == 0)
               *bit_size = intr->def.bit_size;
         }
      }
   }

   return count;
}

/* 这个值是不是"活动视口个数"那条 sysval 读取。顶点着色器与片段着色器用的是两组不同
 * 的 sysval 位置，偏移由调用方给。
 */
static bool
def_is_count_load(nir_def *def, uint32_t sysval_base, uint32_t count_offset)
{
   nir_instr *instr = nir_def_instr(def);

   if (instr == NULL || instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
   if (intr->intrinsic != nir_intrinsic_load_push_constant)
      return false;
   if (nir_intrinsic_base(intr) != sysval_base)
      return false;

   return nir_src_is_const(intr->src[0]) &&
          nir_src_as_uint(intr->src[0]) == count_offset;
}

struct alu_stats {
   /* 拿活动视口个数当上界的比较：视口号越界判断 */
   unsigned ult_with_count;
   /* 越界时选 0 的那个 bcsel */
   unsigned bcsel_to_zero;
   /* 视口号乘记录长度：记录长度对不上就不是按数组取。记录长度是 2 的幂时
    * nir_imul_imm 出的是 ishl，按移位量核对。
    */
   unsigned scale_by_stride;
};

static void
collect_alu_stats(nir_shader *nir, uint32_t sysval_base, uint32_t count_offset,
                  uint32_t stride, struct alu_stats *stats)
{
   memset(stats, 0, sizeof(*stats));

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);

            switch (alu->op) {
            case nir_op_ult:
               if (def_is_count_load(alu->src[1].src.ssa, sysval_base,
                                     count_offset))
                  stats->ult_with_count++;
               break;
            case nir_op_bcsel:
               if (nir_src_is_const(alu->src[2].src) &&
                   nir_src_as_int(alu->src[2].src) == 0)
                  stats->bcsel_to_zero++;
               break;
            case nir_op_ishl:
               if (nir_src_is_const(alu->src[1].src) &&
                   (1u << nir_src_as_uint(alu->src[1].src)) == stride)
                  stats->scale_by_stride++;
               break;
            case nir_op_imul:
               if (nir_src_is_const(alu->src[1].src) &&
                   nir_src_as_uint(alu->src[1].src) == stride)
                  stats->scale_by_stride++;
               break;
            default:
               break;
            }
         }
      }
   }
}

/* 记录的格式：一个视口一条，前 16 字节 scale、后 16 字节 offset，各是 3 个分量加
 * 一个空分量。降出来的读取按整条 16 字节读，所以记录长度与两个半条的偏移要对。 */
static void
test_record_format(void)
{
   CHECK(PANVK_VIEWPORT_ARRAY_ENTRY_SIZE == 32u,
         "one viewport record must be 32 bytes, got %u",
         (unsigned)PANVK_VIEWPORT_ARRAY_ENTRY_SIZE);
   CHECK(PANVK_VIEWPORT_ARRAY_SCALE_OFFSET == 0u,
         "the scale half must start at offset 0, got %u",
         (unsigned)PANVK_VIEWPORT_ARRAY_SCALE_OFFSET);
   CHECK(PANVK_VIEWPORT_ARRAY_OFFSET_OFFSET == 16u,
         "the offset half must start at offset 16, got %u",
         (unsigned)PANVK_VIEWPORT_ARRAY_OFFSET_OFFSET);
   CHECK(layout.entry_stride == PANVK_VIEWPORT_ARRAY_ENTRY_SIZE,
         "the layout stride must be the record size, got %u",
         layout.entry_stride);
}

/* 开发板把视口、四个距离槽与朝向槽同时打开，再加一个一般颜色 varying。 */
static void
test_varying_slot_count(void)
{
   const uint32_t fixed = VARYING_BIT_VIEWPORT |
                          VARYING_BIT_CLIP_DIST0 | VARYING_BIT_CLIP_DIST1 |
                          VARYING_BIT_CULL_DIST0 | VARYING_BIT_CULL_DIST1 |
                          VARYING_BIT_FACE;

   CHECK(util_bitcount(fixed) == 6,
         "the board input must contain six fixed varying slots");
   CHECK(panvk_varying_slot_count(fixed, 1, 1) == 7,
         "six fixed slots and one colour must occupy seven slots");
   CHECK(panvk_varying_slot_count(fixed, 2, 1) == 8,
         "the larger general varying count must include all fixed slots");
   CHECK(panvk_varying_slot_count(fixed, 0, 0) == 6,
         "a shader without general varyings must still allocate fixed slots");
   CHECK(panvk_varying_slot_count(0, 3, 5) == 5,
         "without fixed slots the legacy max-count rule must be unchanged");
}

/* 用例 5 的输入：一个视口，字段与 VkViewport 里参与算式的几个相同 */
struct test_viewport {
   float x, y, width, height, min_depth, max_depth;
};

/* 这次绘制要不要分配视口数组的判定。开发板实测的一轮
 * 的页错误都出在"有读者、地址没写"：判定只看硬件顶点变体，几何这一侧的
 * 读者（直通着色器搬运视口号槽、应用几何着色器写视口号、多边形模式着色器读缩放）
 * 全部拿到地址 0。这里按走软件几何路径的五类形状与普通绘制钉住判定：顶点段写
 * 视口号；应用几何着色器写视口号；顶点段有副作用与流输出（绑直通着色器）；邻接
 * 拓扑（直通着色器）；多边形画成线/点（多边形模式着色器）。
 *
 * 点列表不单独设用例：它不满足任何内部几何着色器的绑定条件（csf/panvk_vX_cmd_gs.c
 * 的 cmd_gs_bind_passthrough 只管流输出、邻接与写内存，cmd_gs_bind_polygon_mode
 * 只对三角形起作用），照走普通硬件路径，判定与普通绘制同参。开发板
 * clipping.clip_volume.inside.point_list 的 DeviceLost 是同进程前一条
 * polygon_as_points 设备丢失后的连坐（queueSubmit 时设备已丢；outside/
 * depth_clamp/depth_clip 的 point_list 全部 Pass）。 */
static void
test_viewport_array_needed(void)
{
   const uint32_t vs = BITFIELD_BIT(MESA_SHADER_VERTEX);
   const uint32_t tcs = BITFIELD_BIT(MESA_SHADER_TESS_CTRL);
   const uint32_t tes = BITFIELD_BIT(MESA_SHADER_TESS_EVAL);
   const uint32_t gs = BITFIELD_BIT(MESA_SHADER_GEOMETRY);
   const uint32_t fs = BITFIELD_BIT(MESA_SHADER_FRAGMENT);

   /* 普通绘制：单视口、没有阶段读数组，不分配（命令流里不多出指令） */
   CHECK(!panvk_viewport_array_needed(1, 0, false),
         "an ordinary single-viewport draw must not need the viewport array");

   /* 普通多视口绘制：按个数分配 */
   CHECK(panvk_viewport_array_needed(2, 0, false),
         "a draw with more than one viewport must need the viewport array");

   /* raster-vport-vs1：顶点着色器写视口号，硬件顶点变体读数组
     * 开发板实测用例。 */
   CHECK(panvk_viewport_array_needed(1, vs, false),
         "a vertex shader reading the array must force the allocation");

   /* raster-vport-gs1、sidefx-vs-atomic、xfb-fixed、clip_volume 邻接图元与
     * polygon_as_points：读者在几何着色器的某一段（应用几何着色器的 rast 段，
     * 直通着色器搬运的视口号槽，多边形模式着色器的主段）
     * 开发板实测用例。 */
   CHECK(panvk_viewport_array_needed(1, gs, false),
         "a geometry variant reading the array must force the allocation");

   /* dEQP-VK.draw.renderpass.shader_viewport_index.tessellation_shader_1：细分
     * 管线、1 个视口、没有几何着色器，域着色器写 gl_ViewportIndex =
     * gl_PrimitiveID / 2，读者只有域着色器的硬件变体。开发板实测：这一条设备丢失
     * （GPU 页错误），同组 2 个以上视口的 29 条通过。 */
   CHECK(panvk_viewport_array_needed(1, tes, false),
         "a tessellation evaluation variant reading the array with one viewport "
         "must force the allocation");

   /* 判定不看读者在哪个阶段：这次绘制会运行的每个阶段单独当读者都要分配 */
   for (unsigned stage = MESA_SHADER_VERTEX; stage <= MESA_SHADER_FRAGMENT;
        stage++) {
      CHECK(panvk_viewport_array_needed(1, BITFIELD_BIT(stage), false),
            "a reader in graphics stage %u alone must force the allocation",
            stage);
   }

   /* 网格管线、1 个视口、网格着色器写逐图元视口号：读者是网格的光栅段（硬件顶点
     * 阶段），漏算时地址留 0。网格阶段不在上面 VERTEX～FRAGMENT 的循环里，单列。 */
   CHECK(panvk_viewport_array_needed(1, BITFIELD_BIT(MESA_SHADER_MESH), false),
         "a mesh rasterization variant reading the array with one viewport "
         "must force the allocation");
   CHECK(!panvk_viewport_array_needed(1, BITFIELD_BIT(MESA_SHADER_MESH), true),
         "a meta draw must ignore the application's mesh shader");

   /* 元操作的绘制只有顶点与片元阶段：应用留在状态里的外壳、域、几何着色器不
     * 参加这次绘制，它们是读者也不分配；元操作自己的顶点着色器是读者时照样分配 */
   CHECK(!panvk_viewport_array_needed(1, tcs | tes | gs, true),
         "a meta draw must ignore the application's tessellation and geometry "
         "shaders");
   CHECK(panvk_viewport_array_needed(1, vs | tes, true),
         "a meta draw whose vertex shader reads the array must allocate it");
   CHECK(panvk_viewport_array_needed(1, fs, true),
         "a meta draw whose fragment shader reads the array must allocate it");

   /* 多个视口时读者无关紧要：个数一项就够，元操作也一样 */
   CHECK(panvk_viewport_array_needed(16, 0, false) &&
            panvk_viewport_array_needed(16, 0, true),
         "16 viewports must need the array regardless of the readers");
}

/* 取记录的下标规则，按着色器里实际生成的指令求值：用常量视口号与常量个数调
 * panvk_nir_viewport_array_index，构建器折叠出的常量就是着色器运行时取到的下标。
 * 驱动取号的三处（顶点阶段的视口变换、片元阶段的逐视口裁剪框、多边形模式几何
 * 着色器）都调这个函数，改它的规则这里会失败。
 *
 * 视口号 15 与 16、活动视口 1 个是开发板实测 vkgeom raster-vport-oor 的输入：
 * 两个号都要落到 0 号视口。0xFFFFFFFF 是有符号的 -1，按无符号比较同样越界。
 * 个数 0 是没有活动视口的绘制，下标恒为 0。 */
static void
test_index_rule_nir(void)
{
   static const uint32_t counts[] = { 0, 1, 2, 16 };
   static const uint32_t indices[] = { 0, 1, 15, 16, 0xFFFFFFFFu };

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "panvk viewport index rule");
   b.constant_fold_alu = true;

   for (unsigned c = 0; c < ARRAY_SIZE(counts); c++) {
      for (unsigned i = 0; i < ARRAY_SIZE(indices); i++) {
         const uint32_t expected = indices[i] < counts[c] ? indices[i] : 0u;

         CHECK(panvk_viewport_array_index(indices[i], counts[c]) == expected,
               "viewport index 0x%" PRIx32 " of %" PRIu32
               " must map to record %" PRIu32,
               indices[i], counts[c], expected);

         nir_def *def = panvk_nir_viewport_array_index(
            &b, nir_imm_int(&b, (int32_t)indices[i]),
            nir_imm_int(&b, (int32_t)counts[c]));
         nir_instr *instr = nir_def_instr(def);
         const bool folded =
            instr != NULL && instr->type == nir_instr_type_load_const;

         CHECK(folded,
               "viewport index 0x%" PRIx32 " of %" PRIu32
               ": the shader rule must fold to a constant",
               indices[i], counts[c]);
         if (!folded)
            continue;

         const uint32_t got = nir_instr_as_load_const(instr)->value[0].u32;

         CHECK(got == expected,
               "viewport index 0x%" PRIx32 " of %" PRIu32
               ": the shader picks record %" PRIu32 ", expected %" PRIu32,
               indices[i], counts[c], got, expected);
      }
   }

   ralloc_free(b.shader);
}
/* 两个浮点按单精度比：算式两边算的次序相同，差在舍入。 */
static bool
nearly_equal(float a, float b)
{
   return fabsf(a - b) <= 1.0e-6f;
}

/* 数组里的一条记录，与 panvk_vX_cmd_draw.c 的 panvk_viewport_record 同一格式 */
struct test_viewport_record {
   float scale[4];
   float offset[4];
};

static_assert(sizeof(struct test_viewport_record) ==
                 PANVK_VIEWPORT_ARRAY_ENTRY_SIZE,
              "the test record must have the size of an array entry");
static_assert(offsetof(struct test_viewport_record, offset) ==
                 PANVK_VIEWPORT_ARRAY_OFFSET_OFFSET,
              "the offset half must follow the scale half");

/* 数组里一条记录的算式，照 panvk_vX_cmd_draw.c 的写法 */
static void
make_record(bool depth_clip_enable, bool neg_one_to_one,
            const struct test_viewport *v, struct test_viewport_record *rec)
{
   float z0, z1;

   panvk_viewport_depth_range(depth_clip_enable, v->min_depth, v->max_depth,
                              &z0, &z1);

   rec->scale[0] = 0.5f * v->width;
   rec->scale[1] = 0.5f * v->height;
   rec->scale[2] = neg_one_to_one ? 0.5f * (z1 - z0) : z1 - z0;
   rec->scale[3] = 0.0f;

   rec->offset[0] = (0.5f * v->width) + v->x;
   rec->offset[1] = (0.5f * v->height) + v->y;
   rec->offset[2] = neg_one_to_one ? 0.5f * (z0 + z1) : z0;
   rec->offset[3] = 0.0f;
}

/* 0 号视口那组 sysval 的算式，照 panvk_vX_cmd_draw.c。两边是同一个算式，驱动
 * 分两处写；这里各算一遍再比对，一处改了另一处没改时这条用例报错。
 */
static void
make_sysval(bool depth_clip_enable, bool neg_one_to_one,
            const struct test_viewport *v, float scale[3], float offset[3])
{
   float z0, z1;

   panvk_viewport_depth_range(depth_clip_enable, v->min_depth, v->max_depth,
                              &z0, &z1);

   scale[0] = 0.5f * v->width;
   scale[1] = 0.5f * v->height;
   scale[2] = neg_one_to_one ? 0.5f * (z1 - z0) : z1 - z0;

   offset[0] = (0.5f * v->width) + v->x;
   offset[1] = (0.5f * v->height) + v->y;
   offset[2] = neg_one_to_one ? 0.5f * (z0 + z1) : z0;
}

/* 记录里的深度范围换回 z0 与 z1：负一约定下记录里是半宽与中心，否则是宽度与 z0 */
static void
unpack_depth_range(const struct test_viewport_record *rec, bool neg_one_to_one,
                   float *z0, float *z1)
{
   *z0 = neg_one_to_one ? rec->offset[2] - rec->scale[2] : rec->offset[2];
   *z1 = rec->offset[2] + rec->scale[2];
}

/* 用例 5：记录的算式。输入取规范里会出现的几种视口：常规的、高为负的、深度范围倒置
 * 的、深度范围窄到要套下限的、深度范围相等的；每种都按两种深度约定、开与不开深度
 * 裁剪各算一遍，与 0 号视口那组 sysval 的算式逐项比对。
 */
static void
test_viewport_records(void)
{
   static const struct test_viewport viewports[] = {
      /* 常规 */
      { .x = 0.0f, .y = 0.0f, .width = 640.0f, .height = 480.0f,
        .min_depth = 0.0f, .max_depth = 1.0f },
      /* 高为负：版面按从上往下数，scale.y 为负 */
      { .x = 16.5f, .y = 480.0f, .width = 320.25f, .height = -480.0f,
        .min_depth = 0.0f, .max_depth = 1.0f },
      /* 深度范围倒置：minDepth 大于 maxDepth */
      { .x = -8.0f, .y = -8.0f, .width = 128.0f, .height = 64.0f,
        .min_depth = 1.0f, .max_depth = 0.0f },
      /* 深度范围倒置又窄：要套下限 */
      { .x = 0.0f, .y = 0.0f, .width = 64.0f, .height = 64.0f,
        .min_depth = 0.5f + 1.0e-7f, .max_depth = 0.5f },
      /* 深度范围相等：不套下限时宽度是 0 */
      { .x = 0.0f, .y = 0.0f, .width = 1.0f, .height = 1.0f,
        .min_depth = 0.25f, .max_depth = 0.25f },
   };

   for (unsigned i = 0; i < sizeof(viewports) / sizeof(viewports[0]); i++) {
      for (unsigned neg = 0; neg < 2; neg++) {
         for (unsigned clip = 0; clip < 2; clip++) {
            struct test_viewport_record rec;
            float scale[3], offset[3];
            char what[128];

            snprintf(what, sizeof(what),
                     "viewport %u (negative_one_to_one %u, depth clip %u)", i,
                     neg, clip);

            make_record(clip, neg, &viewports[i], &rec);
            make_sysval(clip, neg, &viewports[i], scale, offset);

            for (unsigned c = 0; c < 3; c++) {
               CHECK(nearly_equal(rec.scale[c], scale[c]),
                     "%s: scale[%u] is %g in the record and %g in the sysval",
                     what, c, rec.scale[c], scale[c]);
               CHECK(nearly_equal(rec.offset[c], offset[c]),
                     "%s: offset[%u] is %g in the record and %g in the sysval",
                     what, c, rec.offset[c], offset[c]);
            }

            CHECK(rec.scale[3] == 0.0f && rec.offset[3] == 0.0f,
                  "%s: the unused fourth component must be 0", what);
         }
      }
   }

   /* 高为负时 scale.y 为负，offset.y 是视口的中间 */
   struct test_viewport_record rec;

   make_record(true, false, &viewports[1], &rec);
   CHECK(rec.scale[1] < 0.0f, "a negative height must give a negative scale.y, "
         "got %g", rec.scale[1]);
   CHECK(nearly_equal(rec.offset[1], 480.0f - 240.0f),
         "offset.y of a negative height viewport must be y - height/2, got %g",
         rec.offset[1]);

   /* 深度范围相等、开了深度裁剪：跨度等于下限，中心不变 */
   for (unsigned neg = 0; neg < 2; neg++) {
      float z0, z1, span;

      make_record(true, neg, &viewports[4], &rec);
      unpack_depth_range(&rec, neg, &z0, &z1);
      span = z1 - z0;

      /* 记录的 z 是换算过的分量，从这里换回来会有单精度的舍入，按百分之一比 */
      CHECK(fabsf(fabsf(span) - PANVK_MIN_DEPTH_CLIP_RANGE) <
               PANVK_MIN_DEPTH_CLIP_RANGE * 1.0e-2f,
            "a depth range narrower than PANVK_MIN_DEPTH_CLIP_RANGE must be "
            "widened to %g (negative_one_to_one %u), got %g",
            (double)PANVK_MIN_DEPTH_CLIP_RANGE, neg, (double)fabsf(span));
      CHECK(nearly_equal(0.5f * (z0 + z1), 0.25f),
            "widening the depth range must keep its center (negative_one_to_one "
            "%u), got %g", neg, (double)(0.5f * (z0 + z1)));
   }

   /* 深度范围相等、不开深度裁剪：原样传下去，跨度是 0 */
   make_record(false, false, &viewports[4], &rec);
   CHECK(rec.scale[2] == 0.0f,
         "without depth clipping a zero depth range must stay %g wide, got %g",
         0.0, (double)rec.scale[2]);

   /* 深度范围倒置又窄：套下限之后仍然倒置，跨度等于下限 */
   {
      float z0, z1;

      make_record(true, false, &viewports[3], &rec);
      unpack_depth_range(&rec, false, &z0, &z1);

      CHECK(viewports[3].min_depth > viewports[3].max_depth,
            "the test input must have an inverted depth range");
      CHECK(z0 > z1, "an inverted depth range must stay inverted, got z0 %g z1 %g",
            (double)z0, (double)z1);
      CHECK(fabsf((z0 - z1) - PANVK_MIN_DEPTH_CLIP_RANGE) <
               PANVK_MIN_DEPTH_CLIP_RANGE * 1.0e-2f,
            "an inverted depth range must also be widened to %g, got %g",
            (double)PANVK_MIN_DEPTH_CLIP_RANGE, (double)(z0 - z1));
   }
}

/* 用例 1：不写视口号。两条视口 sysval 原样留着，NIR 逐字不变。 */
static void
test_no_viewport_index(void)
{
   void *mem_ctx = ralloc_context(NULL);
   nir_shader *nir = build_vs(VP_INDEX_NONE, 0);

   CHECK(count_intrinsics(nir, nir_intrinsic_load_viewport_scale) == 1,
         "the test shader must read the viewport scale once");
   CHECK(count_intrinsics(nir, nir_intrinsic_load_viewport_offset) == 1,
         "the test shader must read the viewport offset once");

   char *before = nir_shader_as_str(nir, mem_ctx);
   bool progress = panvk_nir_lower_viewport_index(nir, &layout, false);
   char *after = nir_shader_as_str(nir, mem_ctx);

   CHECK(!progress,
         "a shader without gl_ViewportIndex must report no progress");
   CHECK(strcmp(before, after) == 0,
         "the NIR of a shader without gl_ViewportIndex must be unchanged");
   CHECK(count_intrinsics(nir, nir_intrinsic_load_viewport_scale) == 1,
         "the viewport scale sysval must still be there");
   CHECK(count_intrinsics(nir, nir_intrinsic_load_viewport_offset) == 1,
         "the viewport offset sysval must still be there");
   CHECK(count_intrinsics(nir, nir_intrinsic_load_global) == 0,
         "no viewport array read may be emitted for such a shader");

   nir_validate_shader(nir,
                       "after lowering a shader without gl_ViewportIndex");

   ralloc_free(nir);
   ralloc_free(mem_ctx);
}

/* 用例 2 与 3：写视口号。两条 sysval 换成按地址读，上界用活动视口个数，越界选 0。 */
static void
test_writes_viewport_index(enum vp_index_kind kind, int32_t const_index,
                           const char *what)
{
   void *mem_ctx = ralloc_context(NULL);
   nir_shader *nir = build_vs(kind, const_index);
   unsigned addr_bits = 0, count_bits = 0;
   struct alu_stats stats;

   bool progress = panvk_nir_lower_viewport_index(nir, &layout, false);

   CHECK(progress, "%s: lowering must report progress", what);
   CHECK(count_viewport_sysvals(nir) == 0,
         "%s: no viewport sysval may be left, %u left", what,
         count_viewport_sysvals(nir));
   CHECK(count_intrinsics(nir, nir_intrinsic_load_global) == 2,
         "%s: the scale and the offset must each become one global load, got %u",
         what, count_intrinsics(nir, nir_intrinsic_load_global));

   /* 地址来自 viewport_array.addr（64 位），个数来自 viewport_array.count（32 位） */
   CHECK(count_sysval_load(nir, layout.addr_offset, &addr_bits) == 2,
         "%s: the array address must be read once per viewport load", what);
   CHECK(addr_bits == 64,
         "%s: the array address must be a 64-bit pointer, got %u bits", what,
         addr_bits);
   CHECK(count_sysval_load(nir, layout.count_offset, &count_bits) == 2,
         "%s: the viewport count must be read once per viewport load", what);
   CHECK(count_bits == 32,
         "%s: the viewport count must be 32 bits, got %u bits", what,
         count_bits);

   collect_alu_stats(nir, layout.sysval_base, layout.count_offset,
                     layout.entry_stride, &stats);
   CHECK(stats.ult_with_count == 2,
         "%s: each viewport load must compare the index against the count, got %u",
         what, stats.ult_with_count);
   CHECK(stats.bcsel_to_zero == 2,
         "%s: an out-of-range index must select viewport 0, got %u", what,
         stats.bcsel_to_zero);
   CHECK(stats.scale_by_stride == 2,
         "%s: each viewport load must scale the index by the record stride, got %u",
         what, stats.scale_by_stride);

   /* 按键值核对过，再从打印文本确认这两条指令真在 NIR 里 */
   char *text = nir_shader_as_str(nir, mem_ctx);
   CHECK(strstr(text, "load_global") != NULL,
         "%s: the lowered NIR must contain a load_global", what);
   CHECK(strstr(text, "bcsel") != NULL,
         "%s: the lowered NIR must contain a bcsel", what);
   CHECK(strstr(text, "load_viewport_scale") == NULL,
         "%s: the lowered NIR must not contain load_viewport_scale", what);
   CHECK(strstr(text, "load_viewport_offset") == NULL,
         "%s: the lowered NIR must not contain load_viewport_offset", what);

   nir_validate_shader(nir, "after lowering a shader with gl_ViewportIndex");

   ralloc_free(nir);
   ralloc_free(mem_ctx);
}

/* 用例 4：视口个数 1、2、16 与视口号 0、15、16 的组合。个数运行时由 sysval 给，
 * 单测按这三种取值核对下标规则，NIR 一侧核对降干净、通过校验。 */
static void
test_index_and_count_table(void)
{
   static const uint32_t counts[] = { 1, 2, 16 };
   static const int32_t indices[] = { 0, 15, 16 };

   for (unsigned c = 0; c < sizeof(counts) / sizeof(counts[0]); c++) {
      for (unsigned i = 0; i < sizeof(indices) / sizeof(indices[0]); i++) {
         uint32_t expected =
            (uint32_t)indices[i] < counts[c] ? (uint32_t)indices[i] : 0u;

         CHECK(panvk_viewport_array_index((uint32_t)indices[i], counts[c]) ==
                  expected,
               "viewport index %" PRId32 " of %" PRIu32
               " must map to record %" PRIu32,
               indices[i], counts[c], expected);

         nir_shader *nir = build_vs(VP_INDEX_CONST, indices[i]);
         bool progress = panvk_nir_lower_viewport_index(nir, &layout, false);

         CHECK(progress == (indices[i] != 0),
               "viewport count %" PRIu32 ", index %" PRId32
               ": only a nonzero constant must take the array path",
               counts[c], indices[i]);
         CHECK(count_viewport_sysvals(nir) == (indices[i] == 0 ? 2u : 0u),
               "viewport count %" PRIu32 ", index %" PRId32
               ": constant zero must keep viewport 0 sysvals",
               counts[c], indices[i]);

         nir_validate_shader(nir, "after lowering a constant viewport index");

         ralloc_free(nir);
      }
   }
}

/* 片元着色器按视口号丢弃。
 *
 * 片元着色器由 nir_builder 建：一个 vec4 的普通 varying 输入加一个颜色输出，按驱动的
 * 次序降低。能力不打开时驱动不调这一步，编出的二进制与不调用时逐字节相同；打开时会多
 * 一个"按视口号取框、框外丢弃"的分支，NIR 里看得到丢弃指令、load_global、
 * load_pixel_coord 与越界选 0 号的 bcsel。
 */

/* 丢弃指令是哪一条。驱动用 nir_discard_if()，它按着色器选项生成两条之一
 * （nir_builder.h 的 nir_discard_if）：panfrost 的选项把 discard 当 demote
 * （bifrost_compile.h 的 discard_is_demote），所以降出来的是 demote_if；
 * 选项关掉时是 terminate_if。两条都算"有丢弃"，按选项取期望的那条。
 */
static nir_intrinsic_op
fs_discard_op(nir_shader *nir)
{
   return nir->options->discard_is_demote ? nir_intrinsic_demote_if
                                          : nir_intrinsic_terminate_if;
}

/* 丢弃指令的条数，两条都数 */
static unsigned
count_fs_discards(nir_shader *nir)
{
   return count_intrinsics(nir, nir_intrinsic_demote_if) +
          count_intrinsics(nir, nir_intrinsic_terminate_if);
}

/* 打印文本里有没有丢弃指令 */
static bool
text_has_discard(const char *text)
{
   return strstr(text, nir_intrinsic_infos[nir_intrinsic_demote_if].name) !=
             NULL ||
          strstr(text, nir_intrinsic_infos[nir_intrinsic_terminate_if].name) !=
             NULL;
}

/* 片元着色器的两个 sysval 在图形 sysval 里的位置。与视口布局同一组标签值：驱动
 * 按结构体的 offsetof 填，这里只核对降出来的读取用的偏移是传进去的这一组。
 */
#define TEST_FS_ADDR_OFFSET  0x120u
#define TEST_FS_COUNT_OFFSET 0x128u
#define TEST_FS_MODE_OFFSET  0x130u

static const struct panvk_fs_viewport_scissor_layout fs_scissor_layout = {
   .sysval_base = TEST_SYSVAL_BASE,
   .addr_offset = TEST_FS_ADDR_OFFSET,
   .count_offset = TEST_FS_COUNT_OFFSET,
   .entry_stride = PANVK_FS_VIEWPORT_SCISSOR_ENTRY_SIZE,
};

/* 两个 sysval 的替身值：驱动在 panvk_compile_nir 里把推常量换成 FAU 的读
 * （lower_load_push_consts），这一步在单测里没有，用固定值代替，编出的码与真实取值
 * 同形。个数给 2（两块活动视口），走的是"运行时开关打开"的那一路。
 */
static bool
substitute_fs_scissor_sysvals(nir_builder *b, nir_intrinsic_instr *intr,
                              UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_push_constant)
      return false;
   if (nir_intrinsic_base(intr) != fs_scissor_layout.sysval_base)
      return false;
   if (!nir_src_is_const(intr->src[0]))
      return false;

   uint32_t offset = nir_src_as_uint(intr->src[0]);

   b->cursor = nir_before_instr(&intr->instr);

   if (offset == fs_scissor_layout.count_offset) {
      nir_def_replace(&intr->def, nir_imm_int(b, 2));
      return true;
   }

   if (offset == fs_scissor_layout.addr_offset) {
      /* 数组的设备地址，随便一个 16 字节对齐的值 */
      nir_def_replace(&intr->def, nir_imm_int64(b, 0x1000));
      return true;
   }

   return false;
}

/* 建一个片段着色器：一个 vec4 输入、一个颜色输出。降价前与 SPIR-V 送进来的形状相同
 * （输入输出都是变量，输出由 nir_lower_io_vars_to_temporaries 搬到末尾块）。
 */
static nir_shader *
build_fs(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "panvk fs viewport scissor");
   nir_shader *nir = b.shader;

   nir->info.inputs_read |= VARYING_BIT_VAR(0);
   nir->info.outputs_written |= BITFIELD_BIT(FRAG_RESULT_DATA0);

   nir_variable *color = nir_variable_create(nir, nir_var_shader_in,
                                             glsl_vec4_type(), "color");
   color->data.location = VARYING_SLOT_VAR0;

   nir_variable *out = nir_variable_create(nir, nir_var_shader_out,
                                           glsl_vec4_type(), "frag_color");
   out->data.location = FRAG_RESULT_DATA0;

   nir_store_var(&b, out, nir_load_var(&b, color), 0xf);

   return nir;
}

/* 当前驱动路径：驱动编片段着色器的次序（panvk_vX_shader.c 的 MESA_SHADER_FRAGMENT
 * 一支）。fs 是进驱动预处理之前的一份 NIR，函数结束时释放。
 * 1. 输出搬到临时变量，再走 pan_preprocess_nir；
 * 2. 应用打开 multiViewport 时调 panvk_nir_lower_fs_viewport_scissor。要排在下面
 *    nir_assign_io_var_locations 之前，那一步要给新加的视口号输入分配驱动位置；
 * 3. 分配输入输出的驱动位置，nir_lower_io；
 * 4. 最后按 v10 编一遍。
 *
 * enable_multi_viewport 为假时驱动在整段降低里不碰这两条 sysval，也不加输入。
 *
 * 这一段是驱动那边的镜像：驱动改了就跟着改。用例 7 拿它与下面冻结的基线路径比对，
 * 在能力关闭的路径上多出东西时由那条用例报出来。
 */
static void
fs_compile(nir_shader *fs, bool enable_multi_viewport,
           struct util_dynarray *binary, char **nir_text,
           struct pan_shader_info *info_out, void *mem_ctx)
{
   nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                   nir_var_shader_out);
   pan_preprocess_nir(fs, BOARD_GPU_ID);

   if (enable_multi_viewport)
      (void)panvk_nir_lower_fs_viewport_scissor(fs, &fs_scissor_layout);

   nir_assign_io_var_locations(fs, nir_var_shader_in);
   nir_assign_io_var_locations(fs, nir_var_shader_out);
   nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   pan_nir_lower_fs_outputs(fs, false);

   if (nir_text != NULL)
      *nir_text = nir_shader_as_str(fs, mem_ctx);

   /* 两个 sysval 的替身值：驱动在 panvk_compile_nir 里把推常量换成 FAU 的读，这里没有
    * 那一步，用固定值代替，编出的码与真实取值同形。个数给 2（两块活动视口），开关是
    * 打开的那一路。
    */
   nir_shader_intrinsics_pass(fs, substitute_fs_scissor_sysvals,
                              nir_metadata_control_flow, NULL);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      /* 打开多视口时视口号占 varying 缓冲的固定槽 0，两个阶段都
       * 按这个掩码排（见 panvk_viewport_array.h）。不打开时是 0，编出的就是起点的
       * 二进制。
       */
      .fixed_varying_mask = panvk_fixed_varying_mask(enable_multi_viewport),
   };
   struct pan_shader_info info;

   pan_postprocess_nir(fs, BOARD_GPU_ID);
   pan_shader_compile(fs, &inputs, binary, &info);

   if (info_out != NULL)
      *info_out = info;

   ralloc_free(fs);
}

/* 按当前驱动路径编一份，NIR 自己建 */
static void
fs_compile_for_test(bool enable_multi_viewport, struct util_dynarray *binary,
                    char **nir_text, struct pan_shader_info *info_out,
                    void *mem_ctx)
{
   fs_compile(build_fs(), enable_multi_viewport, binary, nir_text, info_out,
              mem_ctx);
}

/* 用例 7 的基线：能力关闭时驱动编片段着色器的次序，逐条抄在这里并冻结。
 * 这条路径不调视口裁剪降低的任何一步——既不调 panvk_nir_lower_fs_viewport_scissor，也不做
 * 两个 sysval 的替身——掩码给 0，编出来的就是"能力关闭时的起点"。
 *
 * 冻结的意思是不要往这里加调用。驱动在 FS 路径上加了东西，应改上面 fs_compile 的镜像
 * 并让用例 7 报出两边的二进制不同；往这里加一条，等于放行那次改动。
 */
static void
fs_compile_baseline(nir_shader *fs, struct util_dynarray *binary)
{
   nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                   nir_var_shader_out);
   pan_preprocess_nir(fs, BOARD_GPU_ID);

   nir_assign_io_var_locations(fs, nir_var_shader_in);
   nir_assign_io_var_locations(fs, nir_var_shader_out);
   nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   pan_nir_lower_fs_outputs(fs, false);

   /* 不打开 multiViewport，两个阶段排 varying 用的掩码都是 0 */
   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      .fixed_varying_mask = 0,
   };
   struct pan_shader_info info;

   pan_postprocess_nir(fs, BOARD_GPU_ID);
   pan_shader_compile(fs, &inputs, binary, &info);

   ralloc_free(fs);
}

/* 用例 6：打开多视口时，片段着色器里加的东西。
 *
 * 断言六件事：视口号这个输入按平面插值加在 `VARYING_SLOT_VIEWPORT` 槽（编号 23，比
 * 应用的 `VARYING_SLOT_VAR0` 小，分配驱动位置时排在它前面）、片段输入的个数从 1 变成
 * 2、两个 sysval 各读一次、越界选 0 号视口的 bcsel 有一条、丢弃指令在 if 里面（运行时
 * 开关为 0 时整段跳过）、NIR 通过校验。
 */
static void
test_fs_multiviewport_nir(void)
{
   void *mem_ctx = ralloc_context(NULL);
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   char *text = NULL;

   /* 先不编成二进制，留在 NIR 上看结构 */
   nir_shader *fs = build_fs();

   nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                   nir_var_shader_out);
   pan_preprocess_nir(fs, BOARD_GPU_ID);

   /* 只处理片段着色器：别的阶段一条指令都不改 */
   nir_shader *not_fs = nir_builder_init_simple_shader(
                           MESA_SHADER_VERTEX,
                           pan_get_nir_shader_compiler_options(GPU_ARCH),
                           "not a fragment shader")
                           .shader;
   CHECK(!panvk_nir_lower_fs_viewport_scissor(not_fs, &fs_scissor_layout),
         "the pass must not touch a vertex shader");
   ralloc_free(not_fs);

   bool progress = panvk_nir_lower_fs_viewport_scissor(fs, &fs_scissor_layout);
   CHECK(progress, "the pass must report progress on a fragment shader");

   CHECK(fs->info.fs.uses_discard,
         "injecting a discard must set fs.uses_discard");
   CHECK((fs->info.inputs_read & VARYING_BIT_VIEWPORT) != 0,
         "the viewport index must appear in inputs_read");

   /* 视口号这个输入：槽号与顶点着色器写的相同，平面插值（整数 varying） */
   unsigned vp_inputs = 0;
   unsigned vp_flat = 0;

   nir_foreach_variable_with_modes(var, fs, nir_var_shader_in) {
      if (var->data.location != VARYING_SLOT_VIEWPORT)
         continue;
      vp_inputs++;
      if (var->data.interpolation == INTERP_MODE_FLAT)
         vp_flat++;
   }

   CHECK(vp_inputs == 1,
         "the fragment shader must read one input at VARYING_SLOT_VIEWPORT, got %u",
         vp_inputs);
   CHECK(vp_flat == 1, "the viewport index input must be flat, got %u", vp_flat);

   /* 分配驱动位置之后片段输入是两个：用户的 VAR0 与视口号 */
   nir_assign_io_var_locations(fs, nir_var_shader_in);
   nir_assign_io_var_locations(fs, nir_var_shader_out);
   nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   CHECK(fs->num_inputs == 2,
         "the fragment shader must have two inputs after the pass, got %u",
         fs->num_inputs);

   /* 两个 sysval 各读一次：地址 64 位、个数 32 位 */
   unsigned addr_bits = 0, count_bits = 0;

   CHECK(count_sysval_load(fs, fs_scissor_layout.addr_offset, &addr_bits) == 1,
         "the scissor array address must be read once, got %u",
         count_sysval_load(fs, fs_scissor_layout.addr_offset, NULL));
   CHECK(addr_bits == 64,
         "the scissor array address must be a 64-bit pointer, got %u bits",
         addr_bits);
   CHECK(count_sysval_load(fs, fs_scissor_layout.count_offset, &count_bits) == 1,
         "the viewport count must be read once, got %u",
         count_sysval_load(fs, fs_scissor_layout.count_offset, NULL));
   CHECK(count_bits == 32, "the viewport count must be 32 bits, got %u bits",
         count_bits);

   /* 一条框记录按 16 字节读 */
   CHECK(count_intrinsics(fs, nir_intrinsic_load_global) == 1,
         "the box must be read with one global load, got %u",
         count_intrinsics(fs, nir_intrinsic_load_global));
   CHECK(count_intrinsics(fs, nir_intrinsic_load_pixel_coord) == 1,
         "the pixel coordinate must be read once, got %u",
         count_intrinsics(fs, nir_intrinsic_load_pixel_coord));

   struct alu_stats stats;
   collect_alu_stats(fs, fs_scissor_layout.sysval_base,
                     fs_scissor_layout.count_offset,
                     fs_scissor_layout.entry_stride, &stats);
   CHECK(stats.ult_with_count == 1,
         "the index must be compared against the count once, got %u",
         stats.ult_with_count);
   CHECK(stats.bcsel_to_zero == 1,
         "an out-of-range index must select viewport 0, got %u",
         stats.bcsel_to_zero);
   CHECK(stats.scale_by_stride == 1,
         "the index must be scaled by the record stride once, got %u",
         stats.scale_by_stride);

   /* 丢弃指令在 if 里面：运行时开关为 0 时整段跳过。降完之后块结构不变，判丢弃所在
    * 的块不是入口块，且它上面有一层 if。
    */
   const nir_intrinsic_op discard_op = fs_discard_op(fs);
   unsigned discards = 0, discards_in_if = 0;

   nir_foreach_function_impl(impl, fs) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            if (nir_instr_as_intrinsic(instr)->intrinsic != discard_op)
               continue;

            discards++;

            for (nir_cf_node *node = &block->cf_node; node != NULL;
                 node = node->parent) {
               if (node->type == nir_cf_node_if) {
                  discards_in_if++;
                  break;
               }
            }
         }
      }
   }

   CHECK(discards == 1, "exactly one %s must be added, got %u",
         nir_intrinsic_infos[discard_op].name, discards);
   CHECK(count_fs_discards(fs) == 1,
         "exactly one discard instruction must be added, got %u",
         count_fs_discards(fs));
   CHECK(discards_in_if == 1,
         "the discard must sit inside the runtime-switch if, got %u",
         discards_in_if);

   text = nir_shader_as_str(fs, mem_ctx);
   CHECK(text_has_discard(text),
         "the lowered NIR must contain a %s",
         nir_intrinsic_infos[discard_op].name);
   CHECK(strstr(text, "load_pixel_coord") != NULL,
         "the lowered NIR must read the pixel coordinate");
   CHECK(strstr(text, "load_global") != NULL,
         "the lowered NIR must read the scissor box from memory");

   nir_validate_shader(fs, "after lowering a fragment shader for multi viewport");

   ralloc_free(fs);

   /* 顺带核对编出非空的二进制：上面那条 NIR 已经降完，这里只走后面的编译步骤 */
   fs_compile_for_test(true, &binary, NULL, NULL, NULL);
   CHECK(util_dynarray_num_elements(&binary, uint8_t) > 0,
         "the fragment shader with multi viewport must compile to a binary");
   util_dynarray_fini(&binary);

   ralloc_free(mem_ctx);
}

/* 用例 7：能力不打开时片段着色器的二进制与起点逐字节相同。
 *
 * "起点"是能力关闭时驱动的编法：fs_compile_baseline 把次序逐条抄在测试
 * 里并冻结，不运行视口裁剪降低的任何一步，掩码给 0。被核对的是当前驱动路径的镜像 fs_compile 在
 * 不给能力时编出的二进制。两条路径从同一份 NIR 出发（进驱动预处理之前克隆的），差异只能
 * 来自路径本身。
 *
 * 所以这一条挡得住"在 FS 路径上加一条无条件的改动"：哪怕同时把改动抄进 fs_compile 的
 * 镜像，冻结的基线路径不会跟着变，两边的二进制就不同。改前的写法是把同一个函数编两遍
 * 互相 memcmp，那种写法对这种情况是哑的。
 *
 * 同时核对不打开时 NIR 里没有丢弃指令、全局读与像素坐标的读取；打开时同一个着色器多出
 * 上面的那段代码，二进制必须不同。
 */
static void
test_fs_binary_without_multiviewport(void)
{
   void *mem_ctx = ralloc_context(NULL);
   struct util_dynarray baseline = UTIL_DYNARRAY_INIT;
   struct util_dynarray current = UTIL_DYNARRAY_INIT;
   struct util_dynarray on = UTIL_DYNARRAY_INIT;
   char *text_current = NULL;
   char *text_on = NULL;

   /* 进驱动预处理之前的一份，三条路径都从这里出发 */
   nir_shader *fs = build_fs();

   fs_compile_baseline(nir_shader_clone(mem_ctx, fs), &baseline);
   fs_compile(nir_shader_clone(mem_ctx, fs), false, &current, &text_current, NULL,
              mem_ctx);
   fs_compile(nir_shader_clone(mem_ctx, fs), true, &on, &text_on, NULL, mem_ctx);

   ralloc_free(fs);

   const size_t baseline_size = util_dynarray_num_elements(&baseline, uint8_t);
   const size_t current_size = util_dynarray_num_elements(&current, uint8_t);
   const size_t on_size = util_dynarray_num_elements(&on, uint8_t);

   CHECK(baseline_size > 0,
         "the pre-T2 baseline fragment shader must compile to a binary");

   CHECK(current_size == baseline_size && baseline_size > 0 &&
            memcmp(util_dynarray_element(&current, uint8_t, 0),
                   util_dynarray_element(&baseline, uint8_t, 0),
                   baseline_size) == 0,
         "without multi viewport the binary must be byte identical to the pre-T2 "
         "baseline (%zu vs %zu bytes)",
         current_size, baseline_size);

   CHECK(!text_has_discard(text_current),
         "without multi viewport the NIR must not contain a discard");
   CHECK(strstr(text_current, "load_global") == NULL,
         "without multi viewport the NIR must not read global memory");
   CHECK(strstr(text_current, "load_pixel_coord") == NULL,
         "without multi viewport the NIR must not read the pixel coordinate");
   CHECK(strstr(text_current, "VARYING_SLOT_VIEWPORT") == NULL,
         "without multi viewport the NIR must not read the viewport index");

   CHECK(on_size != current_size ||
            memcmp(util_dynarray_element(&current, uint8_t, 0),
                   util_dynarray_element(&on, uint8_t, 0), current_size) != 0,
         "enabling multi viewport must change the binary");
   CHECK(text_has_discard(text_on),
         "with multi viewport the NIR must contain a discard");
   CHECK(strstr(text_on, "load_pixel_coord") != NULL,
         "with multi viewport the NIR must read the pixel coordinate");

   util_dynarray_fini(&baseline);
   util_dynarray_fini(&current);
   util_dynarray_fini(&on);
   ralloc_free(mem_ctx);
}

/* 用例 8：逐视口的裁剪框算式（panvk_viewport_array.h 的 panvk_viewport_scissor_box），
 * 纯算式，不碰 NIR。输入是调用方已经处理过的两个矩形：视口矩形的高为负时上下已换过
 * （panvk_vX_cmd_draw.c），两者都是右开、下开。输出是 min_x、min_y、max_x、max_y 的闭
 * 区间，最大值是框内最后一个像素，已经夹在 [0, 65535] 内。交集里没有像素时返回假，
 * 框是 min 为 1、max 为 0 的反向框。
 */
struct test_scissor_box_case {
   const char *name;
   int32_t vp[4]; /* vp_min_x, vp_min_y, vp_max_x, vp_max_y */
   int32_t sc[4]; /* sc_min_x, sc_min_y, sc_max_x, sc_max_y */
   bool nonempty;
   int32_t expect[4];
};

static void
test_viewport_scissor_box(void)
{
   static const struct test_scissor_box_case cases[] = {
      /* 裁剪框在视口内：取裁剪框，最大值各减 1 */
      {"scissor inside the viewport",
       {0, 0, 64, 64},
       {8, 8, 40, 56},
       true,
       {8, 8, 39, 55}},
      /* 高为负：y = 10、height = -4，调用方给的是 6 与 10 */
      {"negative viewport height",
       {10, 6, 74, 10},
       {0, 0, 100, 100},
       true,
       {10, 6, 73, 9}},
      /* 宽为 0：没有像素。收成一个像素宽的闭区间会在 x = 5 画出一列 */
      {"zero viewport width",
       {5, 5, 5, 20},
       {0, 0, 100, 100},
       false,
       {1, 1, 0, 0}},
      /* 高为 0 */
      {"zero viewport height",
       {5, 5, 20, 5},
       {0, 0, 100, 100},
       false,
       {1, 1, 0, 0}},
      /* 裁剪框比视口大：视口把裁剪框切掉，两边各取靠里的那个 */
      {"scissor larger than the viewport",
       {16, 16, 48, 48},
       {0, 0, 64, 64},
       true,
       {16, 16, 47, 47}},
      /* 两个矩形不相交 */
      {"disjoint scissor",
       {0, 0, 16, 16},
       {32, 32, 48, 48},
       false,
       {1, 1, 0, 0}},
      /* 两个矩形只共一条边：64×64 帧缓冲的右半视口配左半裁剪框（一致性测试
       * 2_viewports_switch_clean 的 0 号视口） */
      {"right half viewport, left half scissor",
       {32, 0, 64, 64},
       {0, 0, 32, 64},
       false,
       {1, 1, 0, 0}},
      /* 视口整个在帧缓冲左边之外：夹到 0 之后没有像素，不能留下 x = 0 的一列 */
      {"viewport left of the framebuffer",
       {-100, 0, -50, 64},
       {0, 0, 64, 64},
       false,
       {1, 1, 0, 0}},
      /* 超出寄存器范围的上界夹到 65535 */
      {"clamped to the register range",
       {-8, -8, 70000, 70000},
       {0, 0, 70000, 70000},
       true,
       {0, 0, 65535, 65535}},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const struct test_scissor_box_case *c = &cases[i];
      int32_t box[4];

      const bool nonempty =
         panvk_viewport_scissor_box(c->vp[0], c->vp[1], c->vp[2], c->vp[3],
                                    c->sc[0], c->sc[1], c->sc[2], c->sc[3], box);

      CHECK(nonempty == c->nonempty, "%s: must report %s", c->name,
            c->nonempty ? "pixels" : "no pixels");

      for (unsigned j = 0; j < 4; j++) {
         CHECK(box[j] == c->expect[j], "%s: box[%u] must be %" PRId32
                                       ", got %" PRId32,
               c->name, j, c->expect[j], box[j]);
      }
   }
}

/* 用例 9：一次绘制的全部裁剪框（panvk_viewport_scissor_state），按一致性测试
 * dEQP-VK.pipeline.*.extended_dynamic_state.*.{2_viewports,2_scissors}* 绘制时生效的
 * 视口与裁剪框原样输入（vktPipelineExtendedDynamicStateTests.cpp 的 "Viewport." 与
 * "Scissor." 两段；帧缓冲 64×64，半宽 32）。
 *
 * 判法不核驱动算出的某个数，而是对帧缓冲的每个像素、每个视口比两个结论：
 *   - 规范：像素在"视口矩形 ∩ 该视口的裁剪框"（右开、下开）里，才可能有片元；
 *   - 驱动：没有两面剔除、像素在硬件 SCISSOR_BOX 里、片元着色器的逐视口判断（打开
 *     时）不丢弃它。片元着色器的判断照 panvk_nir_lower_fs_viewport_scissor 的无符号
 *     比较写。
 * 两个结论处处相同才算通过。开发板实测：带 switch_clean 的 16 条用例失败，期望整张
 * 附件是清屏色；那两组状态下每个视口的交集都是空的。
 */
#define CTS_FB_WIDTH   64
#define CTS_FB_HEIGHT  64
#define CTS_HALF_WIDTH 32

#define CTS_VP_FULL  {0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f}
#define CTS_VP_LEFT  {0.0f, 0.0f, 32.0f, 64.0f, 0.0f, 1.0f}
#define CTS_VP_RIGHT {32.0f, 0.0f, 32.0f, 64.0f, 0.0f, 1.0f}
#define CTS_SC_FULL  {{0, 0}, {64, 64}}
#define CTS_SC_LEFT  {{0, 0}, {32, 64}}
#define CTS_SC_RIGHT {{32, 0}, {32, 64}}

struct test_scissor_state_case {
   const char *name;
   unsigned count;
   VkViewport viewports[2];
   VkRect2D scissors[2];
   /* 这次绘制有没有阶段写视口号（多视口的用例由几何着色器写） */
   bool uses_viewport_array;
   /* 应用打开 multiViewport 时片元着色器才带逐视口判断 */
   bool fs_has_scissor_code;
   bool culls_all;
   int32_t hw_box[4];
};

/* 片元着色器对一个像素的判断：小于 min 或大于 max 就丢弃，四个比较都是无符号的 */
static bool
fs_box_keeps_pixel(const int32_t box[4], uint32_t x, uint32_t y)
{
   return !(x < (uint32_t)box[0] || (uint32_t)box[2] < x ||
            y < (uint32_t)box[1] || (uint32_t)box[3] < y);
}

/* 规范：像素在视口矩形与裁剪框的交集里（都是右开、下开） */
static bool
spec_keeps_pixel(const VkViewport *v, const VkRect2D *sc, int x, int y)
{
   const float px = (float)x, py = (float)y;

   return px >= v->x && px < v->x + v->width && py >= v->y &&
          py < v->y + v->height && x >= sc->offset.x &&
          x < sc->offset.x + (int)sc->extent.width && y >= sc->offset.y &&
          y < sc->offset.y + (int)sc->extent.height;
}

static void
test_viewport_scissor_state(void)
{
   static const struct test_scissor_state_case cases[] = {
      /* 2_viewports：两个裁剪框（左、右），动态设两个视口（左、右） */
      {"2_viewports", 2, {CTS_VP_LEFT, CTS_VP_RIGHT},
       {CTS_SC_LEFT, CTS_SC_RIGHT}, true, true, false, {0, 0, 63, 63}},
      /* 同一条用例里不该生效的静态值：一个左半视口 */
      {"2_viewports (static single viewport)", 1, {CTS_VP_LEFT},
       {CTS_SC_LEFT}, false, true, false, {0, 0, 31, 63}},
      {"1_full_viewport", 1, {CTS_VP_FULL}, {CTS_SC_FULL}, false, true, false,
       {0, 0, 63, 63}},
      /* 2_viewports_switch：静态（右、左）换成动态（左、右） */
      {"2_viewports_switch", 2, {CTS_VP_LEFT, CTS_VP_RIGHT},
       {CTS_SC_LEFT, CTS_SC_RIGHT}, true, true, false, {0, 0, 63, 63}},
      /* 2_viewports_switch_clean：裁剪框（左、右），动态视口（右、左）。每个视口
       * 与自己的裁剪框只共 x = 32 这条边，没有像素 */
      {"2_viewports_switch_clean", 2, {CTS_VP_RIGHT, CTS_VP_LEFT},
       {CTS_SC_LEFT, CTS_SC_RIGHT}, true, true, true, {0, 0, 0, 0}},
      /* 2_scissors：两个视口（左、右），动态设两个裁剪框（左、右） */
      {"2_scissors", 2, {CTS_VP_LEFT, CTS_VP_RIGHT},
       {CTS_SC_LEFT, CTS_SC_RIGHT}, true, true, false, {0, 0, 63, 63}},
      {"1_full_scissor", 1, {CTS_VP_FULL}, {CTS_SC_FULL}, false, true, false,
       {0, 0, 63, 63}},
      /* 同一条用例里不该生效的静态值：整帧视口配右半裁剪框 */
      {"1_full_scissor (static right half scissor)", 1, {CTS_VP_FULL},
       {CTS_SC_RIGHT}, false, true, false, {32, 0, 63, 63}},
      /* 2_scissors_switch：静态（右、左）换成动态（左、右） */
      {"2_scissors_switch", 2, {CTS_VP_LEFT, CTS_VP_RIGHT},
       {CTS_SC_LEFT, CTS_SC_RIGHT}, true, true, false, {0, 0, 63, 63}},
      /* 2_scissors_switch_clean：视口（左、右），动态裁剪框（右、左） */
      {"2_scissors_switch_clean", 2, {CTS_VP_LEFT, CTS_VP_RIGHT},
       {CTS_SC_RIGHT, CTS_SC_LEFT}, true, true, true, {0, 0, 0, 0}},

      /* 以下不是一致性测试的取值。一个视口为空、另一个有像素：空的框不进硬件
       * 并集，也不让整次绘制被剔除 */
      {"one empty viewport of two", 2, {CTS_VP_LEFT, CTS_VP_RIGHT},
       {{{48, 0}, {16, 64}}, CTS_SC_RIGHT}, true, true, false,
       {32, 0, 63, 63}},
      /* 只有一个视口、没有阶段写视口号、裁剪框宽为 0：应用打开与没打开
       * multiViewport 两种片元着色器都不能留下像素 */
      {"single viewport, zero-width scissor, multiViewport on", 1,
       {CTS_VP_FULL}, {{{10, 0}, {0, 64}}}, false, true, true, {0, 0, 0, 0}},
      {"single viewport, zero-width scissor, multiViewport off", 1,
       {CTS_VP_FULL}, {{{10, 0}, {0, 64}}}, false, false, true, {0, 0, 0, 0}},
      /* 只有一个视口、裁剪框与视口只共一条边 */
      {"single viewport, scissor sharing one edge", 1, {CTS_VP_LEFT},
       {CTS_SC_RIGHT}, false, false, true, {0, 0, 0, 0}},
      /* 高为负的视口：y = 64、height = -64，覆盖整帧 */
      {"negative-height viewport", 1, {{0.0f, 64.0f, 64.0f, -64.0f, 0.0f, 1.0f}},
       {CTS_SC_LEFT}, false, false, false, {0, 0, 31, 63}},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const struct test_scissor_state_case *c = &cases[i];
      struct panvk_viewport_scissor_state state;

      panvk_viewport_scissor_state_init(&state, c->viewports, c->scissors,
                                        c->count);

      const bool culls_all = panvk_viewport_scissor_culls_all(&state);
      const bool fs_on =
         c->fs_has_scissor_code &&
         panvk_fs_viewport_scissor_needed(&state, c->count,
                                          c->uses_viewport_array);
      unsigned mismatches = 0;

      for (unsigned v = 0; v < c->count; v++) {
         /* 高为负的视口按规范先换成 y 的最小值与高的绝对值 */
         VkViewport vp = c->viewports[v];

         if (vp.height < 0.0f) {
            vp.y += vp.height;
            vp.height = -vp.height;
         }

         for (int y = 0; y < CTS_FB_HEIGHT; y++) {
            for (int x = 0; x < CTS_FB_WIDTH; x++) {
               const bool spec =
                  spec_keeps_pixel(&vp, &c->scissors[v], x, y);
               const bool driver =
                  !culls_all && fs_box_keeps_pixel(state.hw_box, x, y) &&
                  (!fs_on || fs_box_keeps_pixel(state.boxes[v], x, y));

               if (spec != driver) {
                  if (mismatches == 0) {
                     CHECK(false,
                           "%s: viewport %u pixel (%d, %d): spec %s a "
                           "fragment, driver %s it",
                           c->name, v, x, y, spec ? "allows" : "forbids",
                           driver ? "keeps" : "drops");
                  }
                  mismatches++;
               }
            }
         }
      }

      CHECK(mismatches == 0, "%s: %u pixel(s) differ from the spec", c->name,
            mismatches);
      CHECK(culls_all == c->culls_all, "%s: culls_all must be %d", c->name,
            c->culls_all);

      /* 硬件寄存器不能写反向框：最小值不大于最大值，四个数都在 16 位无符号范围内 */
      CHECK(state.hw_box[0] <= state.hw_box[2] &&
               state.hw_box[1] <= state.hw_box[3],
            "%s: the hardware scissor box must not be inverted", c->name);

      for (unsigned j = 0; j < 4; j++) {
         CHECK(state.hw_box[j] == c->hw_box[j],
               "%s: hw_box[%u] must be %" PRId32 ", got %" PRId32, c->name, j,
               c->hw_box[j], state.hw_box[j]);
         CHECK(state.hw_box[j] >= 0 && state.hw_box[j] <= UINT16_MAX,
               "%s: hw_box[%u] must fit the register", c->name, j);
      }
   }

   /* 框里有像素的单视口绘制不打开片元着色器的逐视口判断：命令流与只有硬件框时相同 */
   {
      const VkViewport vp = CTS_VP_FULL;
      const VkRect2D sc = CTS_SC_LEFT;
      struct panvk_viewport_scissor_state state;

      panvk_viewport_scissor_state_init(&state, &vp, &sc, 1);
      CHECK(!panvk_fs_viewport_scissor_needed(&state, 1, false),
            "single non-empty viewport: no per-viewport test in the fs");
      CHECK(panvk_fs_viewport_scissor_needed(&state, 1, true),
            "a stage writes the viewport index: per-viewport test in the fs");
   }
}

/* 用例 10：视口与裁剪框的判脏（panvk_viewports_dirty、panvk_viewport_scissors_dirty）。
 *
 * 脏位按运行时设置动态状态的规则置：个数用 SET_DYN_VALUE（值不同才置），数组用
 * SET_DYN_ARRAY（只比较这次设置覆盖的 count 项，不同才置），两条规则照
 * vk_graphics_state.c 的宏写在下面两个函数里。序列是"两个视口 → 一个 → 原来的
 * 两个"与"只换裁剪框"：一致性测试的 switch 类用例在同一个命令缓冲里先用静态管线的
 * 值、再设动态值，两组值的个数或次序不同。每次绘制之后脏位全部清掉。
 */
static void
test_set_viewports(struct vk_dynamic_graphics_state *dyn, uint32_t count,
                   const VkViewport *viewports)
{
   if (!BITSET_TEST(dyn->set, MESA_VK_DYNAMIC_VP_VIEWPORT_COUNT) ||
       dyn->vp.viewport_count != count) {
      dyn->vp.viewport_count = count;
      BITSET_SET(dyn->set, MESA_VK_DYNAMIC_VP_VIEWPORT_COUNT);
      BITSET_SET(dyn->dirty, MESA_VK_DYNAMIC_VP_VIEWPORT_COUNT);
   }

   if (!BITSET_TEST(dyn->set, MESA_VK_DYNAMIC_VP_VIEWPORTS) ||
       memcmp(dyn->vp.viewports, viewports, sizeof(*viewports) * count)) {
      memcpy(dyn->vp.viewports, viewports, sizeof(*viewports) * count);
      BITSET_SET(dyn->set, MESA_VK_DYNAMIC_VP_VIEWPORTS);
      BITSET_SET(dyn->dirty, MESA_VK_DYNAMIC_VP_VIEWPORTS);
   }
}

static void
test_set_scissors(struct vk_dynamic_graphics_state *dyn, uint32_t count,
                  const VkRect2D *scissors)
{
   if (!BITSET_TEST(dyn->set, MESA_VK_DYNAMIC_VP_SCISSOR_COUNT) ||
       dyn->vp.scissor_count != count) {
      dyn->vp.scissor_count = count;
      BITSET_SET(dyn->set, MESA_VK_DYNAMIC_VP_SCISSOR_COUNT);
      BITSET_SET(dyn->dirty, MESA_VK_DYNAMIC_VP_SCISSOR_COUNT);
   }

   if (!BITSET_TEST(dyn->set, MESA_VK_DYNAMIC_VP_SCISSORS) ||
       memcmp(dyn->vp.scissors, scissors, sizeof(*scissors) * count)) {
      memcpy(dyn->vp.scissors, scissors, sizeof(*scissors) * count);
      BITSET_SET(dyn->set, MESA_VK_DYNAMIC_VP_SCISSORS);
      BITSET_SET(dyn->dirty, MESA_VK_DYNAMIC_VP_SCISSORS);
   }
}

static void
test_viewport_dirty(void)
{
   static const VkViewport vp_lr[2] = {CTS_VP_LEFT, CTS_VP_RIGHT};
   static const VkRect2D sc_lr[2] = {CTS_SC_LEFT, CTS_SC_RIGHT};
   static const VkRect2D sc_rl[2] = {CTS_SC_RIGHT, CTS_SC_LEFT};
   static struct vk_dynamic_graphics_state dyn;

   memset(&dyn, 0, sizeof(dyn));

   /* 第一次绘制：两个视口、两个裁剪框 */
   test_set_viewports(&dyn, 2, vp_lr);
   test_set_scissors(&dyn, 2, sc_lr);
   CHECK(panvk_viewports_dirty(dyn.dirty) &&
            panvk_viewport_scissors_dirty(dyn.dirty),
         "first set: viewports and scissor boxes are dirty");
   BITSET_ZERO(dyn.dirty);

   /* 换成一个视口，内容是原来的 0 号：数组的脏位不置，只有个数的脏位 */
   test_set_viewports(&dyn, 1, vp_lr);
   CHECK(!BITSET_TEST(dyn.dirty, MESA_VK_DYNAMIC_VP_VIEWPORTS),
         "2 -> 1 viewports: the runtime leaves the array bit clean");
   CHECK(panvk_viewports_dirty(dyn.dirty),
         "2 -> 1 viewports: the active viewports changed");
   CHECK(panvk_viewport_scissors_dirty(dyn.dirty),
         "2 -> 1 viewports: the scissor boxes changed");
   BITSET_ZERO(dyn.dirty);

   /* 换回原来的两个：1 号视口的旧值还留在数组里，仍然只有个数的脏位 */
   test_set_viewports(&dyn, 2, vp_lr);
   CHECK(!BITSET_TEST(dyn.dirty, MESA_VK_DYNAMIC_VP_VIEWPORTS),
         "1 -> 2 viewports: the runtime leaves the array bit clean");
   CHECK(panvk_viewports_dirty(dyn.dirty),
         "1 -> 2 viewports: the active viewports changed");
   CHECK(panvk_viewport_scissors_dirty(dyn.dirty),
         "1 -> 2 viewports: the scissor boxes changed");
   BITSET_ZERO(dyn.dirty);

   /* 只换裁剪框的次序（2_scissors_switch_clean 的动态值）：视口没变，框变了 */
   test_set_scissors(&dyn, 2, sc_rl);
   CHECK(!panvk_viewports_dirty(dyn.dirty),
         "scissors only: the viewports did not change");
   CHECK(panvk_viewport_scissors_dirty(dyn.dirty),
         "scissors only: the scissor boxes changed");
   BITSET_ZERO(dyn.dirty);

   /* 原值重设一遍：什么都没变，不重算，命令流里不多出指令 */
   test_set_viewports(&dyn, 2, vp_lr);
   test_set_scissors(&dyn, 2, sc_rl);
   CHECK(!panvk_viewports_dirty(dyn.dirty) &&
            !panvk_viewport_scissors_dirty(dyn.dirty),
         "same values again: nothing is dirty");
}

/* 片元着色器能不能用 LD_VAR_BUF_IMM：最后一个槽的起始字节偏移要放进 8 位立即数。
 * 固定槽按 CTS 在开发板打开的全部能力取（多视口、裁剪与剔除距离、非实心多边形），共
 * 8 个；开发板 dEQP-VK.spirv_assembly.instruction.graphics.variable_init.output.floatarray
 * 的片元着色器导出里 VAR1 排在第 144 字节、VAR9 排在第 272 字节（开发板实测）。 */
static void
test_ld_var_buf_imm_fits(void)
{
   const uint32_t fixed = panvk_fixed_varying_mask(true) |
                          panvk_clip_cull_fixed_varying_mask(true, true) |
                          panvk_polygon_mode_fixed_varying_mask(true);

   CHECK(util_bitcount(fixed) == 8,
         "the board input must contain eight fixed varying slots, got %u",
         util_bitcount(fixed));
   CHECK(panvk_varying_byte_offset(VARYING_SLOT_VAR1, fixed) == 144 &&
            panvk_varying_byte_offset(VARYING_SLOT_VAR9, fixed) == 272,
         "VAR1 and VAR9 must sit at bytes 144 and 272 as on the board");

   /* floatarray：vec4 在 VAR1，float[8] 在 VAR2～VAR9，只有 9 个一般输入，
    * 末两个元素排在第 256、272 字节，放不进 8 位。 */
   CHECK(!panvk_fs_ld_var_buf_imm_fits(fixed, BITFIELD64_RANGE(1, 9)),
         "VAR1..VAR9 behind eight fixed slots must not use LD_VAR_BUF_IMM");
   /* 同组的 vec4：VAR1、VAR2 */
   CHECK(panvk_fs_ld_var_buf_imm_fits(fixed, BITFIELD64_RANGE(1, 2)),
         "VAR1..VAR2 behind eight fixed slots must use LD_VAR_BUF_IMM");

   /* 边界：8 个固定槽加 VAR0～VAR7 共 16 槽，最后一槽起始 240；再加 VAR8 是 256。
    * 只读一个远处的槽也按位置算。 */
   CHECK(panvk_fs_ld_var_buf_imm_fits(fixed, BITFIELD64_MASK(8)),
         "sixteen slots must fit");
   CHECK(!panvk_fs_ld_var_buf_imm_fits(fixed, BITFIELD64_MASK(9)),
         "seventeen slots must not fit");
   CHECK(!panvk_fs_ld_var_buf_imm_fits(fixed, BITFIELD64_BIT(8)),
         "a single input at VAR8 behind eight fixed slots must not fit");

   /* 没有固定槽：16 个一般槽放得下，17 个放不下；不读一般 varying 时都放得下。 */
   CHECK(panvk_fs_ld_var_buf_imm_fits(0, BITFIELD64_MASK(16)),
         "sixteen general slots without fixed slots must fit");
   CHECK(!panvk_fs_ld_var_buf_imm_fits(0, BITFIELD64_MASK(17)),
         "seventeen general slots without fixed slots must not fit");
   CHECK(panvk_fs_ld_var_buf_imm_fits(0, 0) &&
            panvk_fs_ld_var_buf_imm_fits(fixed, 0),
         "a shader without general varyings must fit");
}

/* 用例：没写视口号的顶点、域、几何着色器都由驱动在视口号槽里补写 0。
 *
 * 片元着色器按这个槽里的号取裁剪框。视口多于一个时逐视口判断一定执行
 * （panvk_viewport_array_needed 为真，片元一侧的个数不是 0），槽里没人写就按缓冲里
 * 的旧值取框。细分管线没有几何着色器时写 varying 的是域着色器，有几何着色器时是
 * 它的 rast 段，两处都要补。 */

/* 建一个只写位置的着色器。几何着色器发射 emit_count 个顶点，每个顶点前写一次位置。 */
static nir_shader *
build_stage_without_viewport(mesa_shader_stage stage, unsigned emit_count)
{
   nir_builder b = nir_builder_init_simple_shader(
      stage, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "panvk stage without viewport index");
   nir_shader *nir = b.shader;

   nir->info.internal = false;

   if (stage == MESA_SHADER_FRAGMENT || stage == MESA_SHADER_TESS_CTRL)
      return nir;

   nir->info.outputs_written |= VARYING_BIT_POS;

   nir_variable *pos = nir_variable_create(nir, nir_var_shader_out,
                                           glsl_vec4_type(), "gl_Position");
   pos->data.location = VARYING_SLOT_POS;

   if (stage != MESA_SHADER_GEOMETRY) {
      nir_store_var(&b, pos, nir_imm_vec4(&b, 0.5f, -0.25f, 0.75f, 1.0f), 0xf);
      return nir;
   }

   nir->info.gs.input_primitive = MESA_PRIM_TRIANGLES;
   nir->info.gs.output_primitive = MESA_PRIM_TRIANGLE_STRIP;
   nir->info.gs.vertices_in = 3;
   nir->info.gs.vertices_out = emit_count;
   nir->info.gs.invocations = 1;
   nir->info.gs.active_stream_mask = 1;

   for (unsigned i = 0; i < emit_count; i++) {
      nir_store_var(&b, pos, nir_imm_vec4(&b, (float)i, 0.0f, 0.0f, 1.0f),
                    0xf);
      nir_emit_vertex(&b, .stream_id = 0);
   }

   nir_end_primitive(&b, .stream_id = 0);

   return nir;
}

/* 这条指令是不是"视口号输出变量 = 常量 0"的 store_deref。 */
static bool
instr_stores_viewport_zero(const nir_instr *instr)
{
   if (instr == NULL || instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
   if (intr->intrinsic != nir_intrinsic_store_deref)
      return false;

   nir_variable *var = nir_intrinsic_get_var(intr, 0);

   return var != NULL && var->data.mode == nir_var_shader_out &&
          var->data.location == VARYING_SLOT_VIEWPORT &&
          var->data.interpolation == INTERP_MODE_FLAT &&
          glsl_get_base_type(var->type) == GLSL_TYPE_INT &&
          nir_src_is_const(intr->src[1]) && nir_src_as_int(intr->src[1]) == 0;
}

static unsigned
count_viewport_zero_stores(nir_shader *nir)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr_stores_viewport_zero(instr))
               count++;
         }
      }
   }

   return count;
}

static void
test_init_viewport_index_stages(void)
{
   /* 前提：两个视口、没有任何阶段读视口数组的绘制也要逐视口判（片元一侧的个数
    * 是 2）；一个视口时不判。 */
   CHECK(panvk_viewport_array_needed(2, 0, false),
         "two viewports must enable the per-viewport scissor test");
   CHECK(!panvk_viewport_array_needed(1, 0, false),
         "one viewport without readers must not enable it");

   /* 顶点与域着色器：入口块开头一条。 */
   static const mesa_shader_stage entry_stages[] = {MESA_SHADER_VERTEX,
                                                    MESA_SHADER_TESS_EVAL};

   for (unsigned i = 0; i < ARRAY_SIZE(entry_stages); i++) {
      const char *what = _mesa_shader_stage_to_string(entry_stages[i]);
      nir_shader *nir = build_stage_without_viewport(entry_stages[i], 0);

      CHECK(panvk_nir_init_viewport_index(nir),
            "%s shader without gl_ViewportIndex must get viewport 0", what);
      CHECK(nir->info.outputs_written & VARYING_BIT_VIEWPORT,
            "%s shader: the viewport slot must be marked written", what);
      CHECK(count_viewport_zero_stores(nir) == 1,
            "%s shader: exactly one store of viewport 0 expected, got %u", what,
            count_viewport_zero_stores(nir));

      nir_block *start = nir_start_block(nir_shader_get_entrypoint(nir));
      bool at_start = false;

      /* 入口块里排在应用的指令之前：只允许常量与变量引用排在它前面。 */
      nir_foreach_instr(instr, start) {
         if (instr_stores_viewport_zero(instr)) {
            at_start = true;
            break;
         }
         if (instr->type != nir_instr_type_load_const &&
             instr->type != nir_instr_type_deref)
            break;
      }
      CHECK(at_start, "%s shader: viewport 0 must be stored at the entry", what);

      CHECK(!panvk_nir_init_viewport_index(nir),
            "%s shader: a second call must not add another store", what);
      nir_validate_shader(nir, "after initializing the viewport index");

      /* 降 I/O 之后写进视口号槽的仍是常量 0：硬件变体的视口变换据此留在 0 号
       * 视口的 sysval 上，不读视口数组。 */
      nir_assign_io_var_locations(nir, nir_var_shader_out);
      nir_lower_io(nir, nir_var_shader_out, glsl_type_size, 0);

      unsigned zero_outputs = 0;

      nir_foreach_function_impl(impl, nir) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type != nir_instr_type_intrinsic)
                  continue;

               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
               if (intr->intrinsic != nir_intrinsic_store_output ||
                   nir_intrinsic_io_semantics(intr).location !=
                      VARYING_SLOT_VIEWPORT)
                  continue;

               if (nir_src_is_const(intr->src[0]) &&
                   nir_src_as_int(intr->src[0]) == 0)
                  zero_outputs++;
            }
         }
      }

      CHECK(zero_outputs == 1,
            "%s shader: one store_output of constant 0 to the viewport slot "
            "expected, got %u",
            what, zero_outputs);

      ralloc_free(nir);
   }

   /* 几何着色器：每条发射顶点的指令前一条，发射 3 个与 6 个顶点各一遍。 */
   static const unsigned emit_counts[] = {3, 6};

   for (unsigned i = 0; i < ARRAY_SIZE(emit_counts); i++) {
      nir_shader *nir =
         build_stage_without_viewport(MESA_SHADER_GEOMETRY, emit_counts[i]);

      CHECK(panvk_nir_init_viewport_index(nir),
            "geometry shader without gl_ViewportIndex must get viewport 0");
      CHECK(nir->info.outputs_written & VARYING_BIT_VIEWPORT,
            "geometry shader: the viewport slot must be marked written");
      CHECK(count_viewport_zero_stores(nir) == emit_counts[i],
            "geometry shader: %u stores of viewport 0 expected, got %u",
            emit_counts[i], count_viewport_zero_stores(nir));

      unsigned emits = 0, covered = 0;

      nir_foreach_function_impl(impl, nir) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type != nir_instr_type_intrinsic ||
                   nir_instr_as_intrinsic(instr)->intrinsic !=
                      nir_intrinsic_emit_vertex)
                  continue;

               emits++;
               if (instr_stores_viewport_zero(nir_instr_prev(instr)))
                  covered++;
            }
         }
      }

      CHECK(emits == emit_counts[i] && covered == emits,
            "geometry shader: each of the %u emitted vertices must be preceded "
            "by a store of viewport 0, got %u of %u",
            emit_counts[i], covered, emits);

      nir_validate_shader(nir, "after initializing the viewport index in a "
                               "geometry shader");
      ralloc_free(nir);
   }

   /* 自己写了视口号的域着色器不动。 */
   {
      void *mem_ctx = ralloc_context(NULL);
      nir_shader *nir = build_stage_without_viewport(MESA_SHADER_TESS_EVAL, 0);
      nir_builder b = nir_builder_at(
         nir_after_impl(nir_shader_get_entrypoint(nir)));
      nir_variable *vp = nir_variable_create(nir, nir_var_shader_out,
                                             glsl_int_type(),
                                             "gl_ViewportIndex");

      vp->data.location = VARYING_SLOT_VIEWPORT;
      nir->info.outputs_written |= VARYING_BIT_VIEWPORT;
      nir_store_var(&b, vp, nir_imm_int(&b, 15), 0x1);

      char *before = nir_shader_as_str(nir, mem_ctx);

      CHECK(!panvk_nir_init_viewport_index(nir),
            "a tessellation evaluation shader that writes gl_ViewportIndex "
            "must be left alone");
      CHECK(strcmp(before, nir_shader_as_str(nir, mem_ctx)) == 0,
            "its NIR must be unchanged");

      ralloc_free(nir);
      ralloc_free(mem_ctx);
   }

   /* 外壳与片元着色器不写 varying，不补。 */
   static const mesa_shader_stage other_stages[] = {MESA_SHADER_TESS_CTRL,
                                                    MESA_SHADER_FRAGMENT};

   for (unsigned i = 0; i < ARRAY_SIZE(other_stages); i++) {
      nir_shader *nir = build_stage_without_viewport(other_stages[i], 0);

      CHECK(!panvk_nir_init_viewport_index(nir),
            "%s shader must not get a viewport index output",
            _mesa_shader_stage_to_string(other_stages[i]));
      CHECK(!(nir->info.outputs_written & VARYING_BIT_VIEWPORT),
            "%s shader: outputs_written must be untouched",
            _mesa_shader_stage_to_string(other_stages[i]));
      ralloc_free(nir);
   }
}

/* 用例 11：视口号在位置之后才算出、来源是内存读或分支。
 *
 * 程序直接按后处理看到的形态建（I/O 已降成 store_output）：先写位置，再算视口号、写
 * 视口号。视口号来自 load_ssbo 时，后处理开头的 nir_opt_sink/nir_opt_move 会把这条读
 * 挪到视口号的写旁边，也就是位置的写之后；视口变换若插在位置的写之前，读视口参数
 * 时视口号还没算出来。按后处理的次序运行完之后，两条视口读都要换成按号取，NIR 要通过
 * 校验（校验含"定义支配使用"），末尾块里视口号的写排在位置的写之前。
 *
 * 四种形态：视口号来自 load_ssbo；来自分支里两条不同的写（一条是 load_ssbo，一条是
 * 常数）；位置与视口号都写在分支里；视口号是常数 0（不改）。 */
enum vp_late_kind {
   VP_LATE_SSBO,
   VP_LATE_BRANCH,
   VP_LATE_BRANCH_POS,
   VP_LATE_ZERO,
};

static void
store_pos_io(nir_builder *b, nir_def *value)
{
   nir_store_output(b, value, nir_imm_int(b, 0), .base = 0, .write_mask = 0xf,
                    .component = 0, .src_type = nir_type_float32,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1);
}

static void
store_vp_io(nir_builder *b, nir_def *value)
{
   nir_store_output(b, value, nir_imm_int(b, 0), .base = 1, .write_mask = 0x1,
                    .component = 0, .src_type = nir_type_int32,
                    .io_semantics.location = VARYING_SLOT_VIEWPORT,
                    .io_semantics.num_slots = 1);
}

static nir_def *
load_index_from_ssbo(nir_builder *b)
{
   return nir_load_ssbo(b, 1, 32, nir_imm_int(b, 0), nir_imm_int(b, 4),
                        .align_mul = 4, .align_offset = 0);
}

static nir_shader *
build_vs_late_index(enum vp_late_kind kind)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "panvk viewport index after position");
   nir_shader *nir = b.shader;
   nir_def *pos = nir_imm_vec4(&b, 0.5f, -0.25f, 0.75f, 1.0f);

   nir->info.outputs_written |= VARYING_BIT_POS | VARYING_BIT_VIEWPORT;

   switch (kind) {
   case VP_LATE_SSBO:
      store_pos_io(&b, pos);
      store_vp_io(&b, load_index_from_ssbo(&b));
      break;
   case VP_LATE_BRANCH:
      store_pos_io(&b, pos);
      nir_push_if(&b, nir_ieq_imm(&b, nir_load_instance_id(&b), 0));
      store_vp_io(&b, load_index_from_ssbo(&b));
      nir_push_else(&b, NULL);
      store_vp_io(&b, nir_imm_int(&b, 2));
      nir_pop_if(&b, NULL);
      break;
   case VP_LATE_BRANCH_POS:
      nir_push_if(&b, nir_ieq_imm(&b, nir_load_instance_id(&b), 0));
      store_pos_io(&b, pos);
      store_vp_io(&b, load_index_from_ssbo(&b));
      nir_push_else(&b, NULL);
      store_pos_io(&b, nir_imm_vec4(&b, -0.5f, 0.25f, 0.0f, 1.0f));
      store_vp_io(&b, nir_imm_int(&b, 1));
      nir_pop_if(&b, NULL);
      break;
   case VP_LATE_ZERO:
      store_pos_io(&b, pos);
      store_vp_io(&b, nir_imm_int(&b, 0));
      break;
   }

   nir_validate_shader(nir, "after building the late viewport index shader");
   return nir;
}

/* 末尾块里最后两条 store_output：视口号在前、位置在后 */
static bool
end_block_stores_viewport_then_position(nir_shader *nir)
{
   nir_block *last = nir_impl_last_block(nir_shader_get_entrypoint(nir));
   gl_varying_slot seen[2] = { VARYING_SLOT_MAX, VARYING_SLOT_MAX };
   unsigned n = 0;

   nir_foreach_instr_reverse(instr, last) {
      if (instr->type != nir_instr_type_intrinsic)
         continue;

      nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
      if (intr->intrinsic != nir_intrinsic_store_output)
         continue;

      seen[n++] = nir_intrinsic_io_semantics(intr).location;
      if (n == 2)
         break;
   }

   return n == 2 && seen[0] == VARYING_SLOT_POS &&
          seen[1] == VARYING_SLOT_VIEWPORT;
}

static void
test_late_viewport_index(enum vp_late_kind kind, const char *what)
{
   nir_shader *nir = build_vs_late_index(kind);

   /* bifrost_postprocess_nir 顶点分支的次序 */
   const nir_move_options move_all =
      nir_move_const_undef | nir_move_load_ubo | nir_move_comparisons |
      nir_move_copies | nir_move_load_ssbo;

   nir_opt_sink(nir, move_all);
   nir_opt_move(nir, move_all);
   const bool ordered = pan_nir_order_position_after_viewport_index(nir);
   nir_lower_viewport_transform(nir);
   nir_validate_shader(nir, "after ordering and the viewport transform");

   const bool progress = panvk_nir_lower_viewport_index(nir, &layout, false);
   nir_validate_shader(nir, "after lowering a late viewport index");

   if (kind == VP_LATE_ZERO) {
      CHECK(!ordered && !progress,
            "%s: a constant zero viewport index must leave the shader alone",
            what);
      CHECK(count_viewport_sysvals(nir) == 2,
            "%s: viewport 0 sysvals must stay, %u left", what,
            count_viewport_sysvals(nir));
      ralloc_free(nir);
      return;
   }

   CHECK(ordered, "%s: the output order must be changed", what);
   CHECK(progress, "%s: lowering must report progress", what);
   CHECK(count_viewport_sysvals(nir) == 0,
         "%s: no viewport sysval may be left, %u left", what,
         count_viewport_sysvals(nir));
   CHECK(count_intrinsics(nir, nir_intrinsic_store_output) == 2,
         "%s: one position store and one viewport index store must remain, "
         "got %u", what, count_intrinsics(nir, nir_intrinsic_store_output));
   CHECK(end_block_stores_viewport_then_position(nir),
         "%s: the end block must store the viewport index before the position",
         what);
   CHECK(count_sysval_load(nir, layout.addr_offset, NULL) == 2,
         "%s: the array address must be read once per viewport load", what);

   ralloc_free(nir);
}

/* 用例 12：一致性测试里写视口号的两种程序，走完整的后处理之后，两条视口读按写入的
 * 视口号取数组。
 *
 * 后处理（pan_postprocess_nir）在视口变换之后还有两步改动输出的写：
 * pan_nir_lower_noperspective_vs 把位置写之前的输出写挪到位置写之后（程序写了普通
 * varying 时才做），pan_nir_lower_store_component 在每条输出写之前插一条重拼源的
 * mov。于是视口号那条 store_output 的源是一条排在两条视口读之后的 mov；降低要顺着
 * mov 取到之前算好的值，不能因"不支配"而让两条读留成 0 号视口。
 *
 * 两种程序按驱动送到后处理时的形态用 nir_builder 建（I/O 已降成 store_output）：
 *   1. 顶点着色器写视口号：一致性测试 shader_viewport_index.vertex_shader_N 与
 *      fragment_shader_N 的顶点着色器
 *：
 *      gl_ViewportIndex = gl_VertexIndex / 6，gl_Position 与 out_color 取两个顶点
 *      属性；三条写按源码次序是视口号、颜色、位置。细分评估着色器
 *      （tessellation_shader_N，gl_ViewportIndex = gl_PrimitiveID / 2，同文件 569
 *      行）的硬件变体改成顶点程序之后也是"视口号、位置、一个普通 varying"三条写，
 *      与这一形态相同。
 *   2. 几何着色器的光栅化段写视口号：一致性测试 dynamic_state.*.vp_state.viewport_array
 *      的几何着色器
 *：
 *      gl_ViewportIndex = int(round(gl_in[i].gl_Position.z * 3.0))，每个输入顶点发射
 *      一次。光栅化段（poly 生成的硬件顶点程序）按本线程要输出的顶点号，从顶点输出
 *      缓冲读回三个输入顶点的位置与颜色（四分量的全局读），逐个顶点算出视口号，再用
 *      bcsel 选出本顶点的那一组值。
 * 开发板实测：本降低在这两种程序上报 "a viewport scale/offset load is not dominated
 * by the viewport index"，程序名分别是 "(unnamed)" 与 "gs rast"，整组 61 条用例失败。
 */
enum vp_cts_kind {
   VP_CTS_VERTEX,
   VP_CTS_GS_RAST,
};

static void
store_output_io(nir_builder *b, nir_def *value, unsigned base,
                gl_varying_slot slot, nir_alu_type type)
{
   nir_store_output(b, value, nir_imm_int(b, 0), .base = base,
                    .write_mask = nir_component_mask(value->num_components),
                    .component = 0, .src_type = type,
                    .io_semantics.location = slot,
                    .io_semantics.num_slots = 1);
}

static nir_def *
load_vertex_attrib(nir_builder *b, unsigned base)
{
   return nir_load_input(b, 4, 32, nir_imm_int(b, 0), .base = base,
                         .component = 0, .dest_type = nir_type_float32,
                         .io_semantics.location = VERT_ATTRIB_GENERIC0 + base,
                         .io_semantics.num_slots = 1);
}

/* 光栅化段从顶点输出缓冲读一个输入顶点的一项（四分量）。地址是常数加偏移，与 poly
 * 生成的"参数缓冲里的基址 + 顶点号 × 步长"同为一条四分量全局读。 */
static nir_def *
load_gs_input(nir_builder *b, unsigned vertex, unsigned item)
{
   return nir_load_global(b, 4, 32,
                          nir_imm_int64(b, 0x10000000ull + vertex * 32u +
                                              item * 16u),
                          .align_mul = 16, .align_offset = 0);
}

static nir_shader *
build_vs_cts_shape(enum vp_cts_kind kind)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(GPU_ARCH),
      kind == VP_CTS_VERTEX ? "(unnamed)" : "gs rast");
   nir_shader *nir = b.shader;

   nir->info.outputs_written |=
      VARYING_BIT_POS | VARYING_BIT_VIEWPORT | VARYING_BIT_VAR(0);

   if (kind == VP_CTS_VERTEX) {
      nir_def *index = nir_idiv(&b, nir_load_vertex_id(&b), nir_imm_int(&b, 6));

      store_output_io(&b, index, 1, VARYING_SLOT_VIEWPORT, nir_type_int32);
      store_output_io(&b, load_vertex_attrib(&b, 1), 2, VARYING_SLOT_VAR0,
                      nir_type_float32);
      store_output_io(&b, load_vertex_attrib(&b, 0), 0, VARYING_SLOT_POS,
                      nir_type_float32);
   } else {
      /* 本线程要输出的是三角形的第几个顶点 */
      nir_def *out_vertex = nir_load_vertex_id(&b);
      nir_def *pos = nir_undef(&b, 4, 32);
      nir_def *color = nir_undef(&b, 4, 32);
      nir_def *index = nir_undef(&b, 1, 32);

      for (unsigned i = 0; i < 3; i++) {
         nir_def *in_pos = load_gs_input(&b, i, 0);
         nir_def *in_color = load_gs_input(&b, i, 1);
         nir_def *vp = nir_f2i32(
            &b, nir_fround_even(&b, nir_fmul_imm(&b, nir_channel(&b, in_pos, 2),
                                                 3.0)));
         nir_def *hit = nir_ieq_imm(&b, out_vertex, i);

         pos = nir_bcsel(&b, hit, in_pos, pos);
         color = nir_bcsel(&b, hit, in_color, color);
         index = nir_bcsel(&b, hit, vp, index);
      }

      store_output_io(&b, pos, 0, VARYING_SLOT_POS, nir_type_float32);
      store_output_io(&b, index, 1, VARYING_SLOT_VIEWPORT, nir_type_uint32);
      store_output_io(&b, color, 2, VARYING_SLOT_VAR0, nir_type_float32);
   }

   nir_validate_shader(nir, "after building a CTS-shaped vertex program");
   return nir;
}

static nir_intrinsic_instr *
find_viewport_store(nir_shader *nir)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_store_output &&
                nir_intrinsic_io_semantics(intr).location ==
                   VARYING_SLOT_VIEWPORT)
               return intr;
         }
      }
   }

   return NULL;
}

/* 视口号写的源是一条 mov，且排在视口缩放读之后：这正是降低要顺着 mov 取值的形态。
 * 后处理以后若不再这样排，本用例就不再覆盖那一支，这里先报出来。 */
static bool
viewport_store_src_is_mov_after_loads(nir_intrinsic_instr *store)
{
   nir_instr *src = nir_def_instr(store->src[0].ssa);

   if (src->type != nir_instr_type_alu ||
       nir_instr_as_alu(src)->op != nir_op_mov)
      return false;

   for (nir_instr *it = nir_instr_prev(src); it != NULL; it = nir_instr_prev(it)) {
      if (it->type == nir_instr_type_intrinsic &&
          nir_instr_as_intrinsic(it)->intrinsic ==
             nir_intrinsic_load_viewport_scale)
         return true;
   }

   return false;
}

static bool
scalar_equal(nir_scalar a, nir_scalar b)
{
   return a.def == b.def && a.comp == b.comp;
}

/* 越界判断（index < count）与越界选 0（bcsel(…, index, 0)）里的视口号，顺着 mov
 * 是不是 written。两条视口读各一组。 */
static void
count_index_uses(nir_shader *nir, nir_scalar written, unsigned *ult_same,
                 unsigned *bcsel_same)
{
   *ult_same = 0;
   *bcsel_same = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);
            nir_scalar idx = nir_scalar_chase_movs(
               nir_get_scalar(alu->src[0].src.ssa, alu->src[0].swizzle[0]));

            if (alu->op == nir_op_ult &&
                def_is_count_load(alu->src[1].src.ssa, layout.sysval_base,
                                  layout.count_offset) &&
                scalar_equal(idx, written))
               (*ult_same)++;

            if (alu->op != nir_op_bcsel || !nir_src_is_const(alu->src[2].src) ||
                nir_src_as_int(alu->src[2].src) != 0)
               continue;

            nir_scalar val = nir_scalar_chase_movs(
               nir_get_scalar(alu->src[1].src.ssa, alu->src[1].swizzle[0]));
            if (scalar_equal(val, written))
               (*bcsel_same)++;
         }
      }
   }
}

static void
test_cts_viewport_index_shape(enum vp_cts_kind kind, const char *what)
{
   nir_shader *nir = build_vs_cts_shape(kind);

   /* 驱动的 panvk_compile_nir 在这一步之前调 panvk_nir_postprocess，硬件变体里它只
    * 多一步片元阶段的处理，顶点程序等于 pan_postprocess_nir */
   pan_postprocess_nir(nir, BOARD_GPU_ID);
   nir_validate_shader(nir, "after the postprocess of a CTS-shaped program");

   nir_intrinsic_instr *store = find_viewport_store(nir);
   CHECK(store != NULL, "%s: the viewport index store must survive", what);
   if (store == NULL) {
      ralloc_free(nir);
      return;
   }

   CHECK(count_viewport_sysvals(nir) == 2,
         "%s: the viewport transform must read the scale and the offset, %u "
         "reads", what, count_viewport_sysvals(nir));
   CHECK(viewport_store_src_is_mov_after_loads(store),
         "%s: the postprocess no longer feeds the viewport index store through "
         "a mov placed after the viewport loads; this case no longer covers "
         "that shape", what);

   const nir_scalar written =
      nir_scalar_chase_movs(nir_get_scalar(store->src[0].ssa, 0));

   const bool progress = panvk_nir_lower_viewport_index(nir, &layout, false);
   nir_validate_shader(nir, "after lowering a CTS-shaped program");

   CHECK(progress, "%s: lowering must report progress", what);
   CHECK(count_viewport_sysvals(nir) == 0,
         "%s: no viewport sysval may be left (a load kept viewport 0), %u left",
         what, count_viewport_sysvals(nir));
   CHECK(count_sysval_load(nir, layout.addr_offset, NULL) == 2,
         "%s: the array address must be read once per viewport load", what);

   unsigned ult_same, bcsel_same;
   count_index_uses(nir, written, &ult_same, &bcsel_same);
   CHECK(ult_same == 2,
         "%s: both range checks must use the written viewport index, %u do",
         what, ult_same);
   CHECK(bcsel_same == 2,
         "%s: both record selects must use the written viewport index, %u do",
         what, bcsel_same);

   ralloc_free(nir);
}

/* ---- 用例 13：多视图渲染里的顶点程序按视图取视口号 ---------------------------
 *
 * 探针 vinst_vp 在开发板第 1 层 4096 个像素里 2048 个不符，第 0 层正确。位置表是
 * {视口 0, 层 0} 与 {视口 1, 层 1}，两个视口各占目标的一半。读回的第 1 层全黑：第 1 个
 * 视图的位置变换用了 0 号视口（四边形落在左半），片元段按第 1 个视图写的视口号 1 取
 * 右半的裁剪框，把左半的四边形全丢掉。
 *
 * 原因在本降低。nir_lower_multiview 之后每个视图各写一份位置（store_per_view_output），
 * 不分视图的那一段只认不分视图的写：这种程序在它看来没有视口号写，各视图的视口读都
 * 留在 0 号视口的系统值上。按视图的那一段由 panvk_nir_lower_viewport_index 的第三个
 * 实参（per_view）打开。
 *
 * 程序按翻译库译出的形状建（dxil_geometry.cpp 的 build_view_instance_id 与
 * build_viewport_offset_id，两张表已按特化常量代入）：ViewIndex 按视图号表反查视图号，
 * 视图号按视口表取视口号，写 ViewportIndex；位置是常数。驱动的编译次序镜像在
 * lower_vs_per_view_for_driver。四组输入：开发板实测的 vinst_vp、同两个视图视口表反过来、
 * 规则头的 b 例与 c 例。
 *
 * 断言：
 *   1. per_view 为假（Vulkan 驱动建的设备的取值）时降低返回 false、每个视图两条视口读
 *      都在、NIR 逐字不变；
 *   2. per_view 为真（D3D12 内部设备的取值）时返回 true、一条视口读不剩；
 *   3. 之后把按视图的循环展开、常量折叠，每条位置写用到的两条记录读（缩放与偏移）在
 *      视口数组里的字节偏移按"活动视口个数"求值：个数够时是该视图的视口号 × 记录长度
 *      加半条的偏移；个数只有 1 时越界的视口号落到 0 号视口；
 *   4. 视口表为 0（探针 vinst_two 的管线状态，全部视图都在 0 号视口）时 per_view 为真
 *      也返回 false、视口读都在。
 */

struct per_view_case {
   const char *name;
   uint32_t view_mask; /* 层掩码：第 i 位是视图 i（Vulkan 的视图号就是层号） */
   uint32_t id_table; /* 视图号表：第 i 个视图的编号写在层号 × 2 起的两位 */
   uint32_t viewport_table; /* 视口表：第 i 个视图的视口号写在 8 × i 起的八位 */
};

static const struct per_view_case per_view_cases[] = {
   /* 开发板实测：探针 vinst_vp 的管线状态，建成行 vinst views=2 mask=0x3 id=0x4
    * vp=0x00000100 vp-out=1 variants=1 */
   { "vinst_vp: locations (viewport 0, layer 0) and (viewport 1, layer 1)",
     0x3u, 0x4u, 0x100u },
   /* 同两个视图，视口表反过来：视图 0 进 1 号视口、视图 1 进 0 号视口 */
   { "the same two views with viewports 1 and 0", 0x3u, 0x4u, 0x1u },
   /* 规则头的 b 例：视图 0 在层 1 进 0 号视口，视图 1 在层 0 进 1 号视口 */
   { "rules case b: view 0 in layer 1, view 1 in layer 0", 0x3u, 0x1u,
     0x100u },
   /* 规则头的 c 例：四个视图在层 0、2、4、6，依次进 0～3 号视口 */
   { "rules case c: four views in layers 0, 2, 4, 6", 0x55u, 0x3210u,
     0x03020100u },
};

static nir_shader *
build_vs_per_view_viewport(uint32_t id_table, uint32_t viewport_table)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "panvk per-view viewport index");
   nir_shader *nir = b.shader;
   nir_variable *pos = nir_variable_create(nir, nir_var_shader_out,
                                           glsl_vec4_type(), "gl_Position");

   pos->data.location = VARYING_SLOT_POS;
   nir->info.outputs_written |= VARYING_BIT_POS;
   nir_store_var(&b, pos, nir_imm_vec4(&b, 0.5f, -0.25f, 0.75f, 1.0f), 0xf);

   if (viewport_table != 0) {
      nir_variable *vp = nir_variable_create(nir, nir_var_shader_out,
                                             glsl_int_type(),
                                             "gl_ViewportIndex");
      /* 视图号 = (视图号表 >> (ViewIndex × 2)) & 3 */
      nir_def *view_id =
         nir_iand_imm(&b,
                      nir_ushr(&b, nir_imm_int(&b, id_table),
                               nir_imul_imm(&b, nir_load_view_index(&b), 2)),
                      3);

      /* 视口号 = (视口表 >> (视图号 × 8)) & 0xff */
      vp->data.location = VARYING_SLOT_VIEWPORT;
      nir->info.outputs_written |= VARYING_BIT_VIEWPORT;
      nir_store_var(&b, vp,
                    nir_iand_imm(&b,
                                 nir_ushr(&b, nir_imm_int(&b, viewport_table),
                                          nir_imul_imm(&b, view_id, 8)),
                                 0xff),
                    0x1);
   }

   return nir;
}

/* 驱动编硬件变体到视口降低之前的次序（panvk_vX_shader.c 的顶点一支、panvk_lower_nir
 * 与 panvk_compile_nir）：多视图降低、输出转临时变量、全局临时变量转局部、没写视口号
 * 时补写 0、分配输出位置并降 I/O、后处理。描述符与内存访问的降低这里没有，测试的程序
 * 不读内存。驱动改了就跟着改。 */
static void
lower_vs_per_view_for_driver(nir_shader *nir, uint32_t view_mask)
{
   const nir_lower_multiview_options options = {
      .view_mask = view_mask,
      .allowed_per_view_outputs = ~0,
   };

   (void)nir_lower_returns(nir);
   nir_lower_multiview(nir, options);
   nir_lower_io_vars_to_temporaries(nir, nir_shader_get_entrypoint(nir),
                                    nir_var_shader_out);
   nir_split_var_copies(nir);
   nir_lower_var_copies(nir);
   nir_lower_global_vars_to_local(nir);

   if (!(nir->info.outputs_written & VARYING_BIT_VIEWPORT))
      (void)panvk_nir_init_viewport_index(nir);

   nir_assign_io_var_locations(nir, nir_var_shader_out);
   nir_lower_var_copies(nir);
   nir_lower_indirect_derefs_to_if_else_trees(
      nir, nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
   nir_lower_io(nir, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);
   pan_postprocess_nir(nir, BOARD_GPU_ID);
}

/* 按无符号数求一个标量的值：常数；加、乘、左移、无符号小于与按条件选择；位宽转换与
 * 布尔转整数取同一个值（优化把"下标为 1 的选择"改写成布尔转整数）；图形 sysval 里
 * "活动视口个数"那一条按 viewport_count 代入。数组地址与其余读不求，遇到时返回假。 */
static bool
eval_uint(nir_scalar s, uint32_t viewport_count, uint64_t *out)
{
   s = nir_scalar_chase_movs(s);

   if (nir_scalar_is_const(s)) {
      *out = nir_scalar_as_uint(s);
      return true;
   }

   if (nir_scalar_as_intrinsic(s) != NULL) {
      if (s.comp != 0 ||
          !def_is_count_load(s.def, layout.sysval_base, layout.count_offset))
         return false;
      *out = viewport_count;
      return true;
   }

   nir_alu_instr *alu = nir_scalar_as_alu(s);

   if (alu == NULL || s.comp != 0)
      return false;

   nir_scalar src[3] = { { NULL, 0 }, { NULL, 0 }, { NULL, 0 } };
   const unsigned n = MIN2(nir_op_infos[alu->op].num_inputs, 3);
   uint64_t a = 0, b = 0;

   for (unsigned i = 0; i < n; i++)
      src[i] = nir_scalar_chase_alu_src(s, i);

   switch (alu->op) {
   case nir_op_u2u64:
   case nir_op_u2u32:
   case nir_op_b2i32:
      return eval_uint(src[0], viewport_count, out);
   case nir_op_iadd:
   case nir_op_imul:
   case nir_op_ishl:
   case nir_op_ult:
      if (!eval_uint(src[0], viewport_count, &a) ||
          !eval_uint(src[1], viewport_count, &b))
         return false;
      if (alu->op == nir_op_iadd)
         *out = a + b;
      else if (alu->op == nir_op_imul)
         *out = a * b;
      else if (alu->op == nir_op_ishl)
         *out = b < 64 ? a << b : 0;
      else
         *out = a < b ? 1 : 0;
      return true;
   case nir_op_bcsel:
      if (!eval_uint(src[0], viewport_count, &a))
         return false;
      return eval_uint(a ? src[1] : src[2], viewport_count, out);
   default:
      return false;
   }
}

/* 视图 view 写 slot 这一项输出的那条按视图的写 */
static nir_intrinsic_instr *
find_per_view_store(nir_shader *nir, gl_varying_slot slot, uint32_t view)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_store_per_view_output ||
                nir_intrinsic_io_semantics(intr).location != slot ||
                !nir_src_is_const(intr->src[1]) ||
                nir_src_as_uint(intr->src[1]) != view)
               continue;

            return intr;
         }
      }
   }

   return NULL;
}

/* 视图 view 的那条位置写 */
static nir_intrinsic_instr *
find_position_store(nir_shader *nir, uint32_t view)
{
   return find_per_view_store(nir, VARYING_SLOT_POS, view);
}

/* 从位置的写的源往上游走（只经过 ALU）遇到的全局读，最多记两条。每条位置写的视口变换
 * 读两条记录（缩放与偏移）。 */
static unsigned
gather_record_loads(nir_def *root, nir_intrinsic_instr *loads[2])
{
   nir_def *stack[256];
   unsigned top = 0, count = 0;

   stack[top++] = root;

   for (unsigned head = 0; head < top; head++) {
      nir_instr *instr = nir_def_instr(stack[head]);

      if (instr->type != nir_instr_type_alu) {
         if (instr->type == nir_instr_type_intrinsic && count < 2) {
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_load_global)
               loads[count++] = intr;
         }
         continue;
      }

      nir_alu_instr *alu = nir_instr_as_alu(instr);

      for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; i++) {
         nir_def *src = alu->src[i].src.ssa;
         bool seen = false;

         for (unsigned j = 0; j < top; j++)
            seen |= stack[j] == src;
         if (!seen && top < ARRAY_SIZE(stack))
            stack[top++] = src;
      }
   }

   return count;
}

/* 这个值是不是"视口数组地址"那条 sysval 读取。 */
static bool
def_is_array_addr_load(nir_def *def)
{
   nir_instr *instr = nir_def_instr(def);

   if (instr == NULL || instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

   return intr->intrinsic == nir_intrinsic_load_push_constant &&
          nir_intrinsic_base(intr) == layout.sysval_base &&
          nir_src_is_const(intr->src[0]) &&
          nir_src_as_uint(intr->src[0]) == layout.addr_offset;
}

/* 一条记录读在视口数组里的字节偏移（下标 × 记录长度 + 半条在记录里的偏移），按活动
 * 视口个数求值。地址是"数组地址 + 32 位偏移换成的 64 位数"，只求第二项；下标折叠成 0
 * 且是缩放半条时地址化简成数组地址本身。 */
static bool
record_load_offset(nir_intrinsic_instr *load, uint32_t viewport_count,
                   uint32_t *offset)
{
   nir_scalar addr = nir_scalar_chase_movs(nir_get_scalar(load->src[0].ssa, 0));
   uint64_t value;

   if (addr.comp == 0 && def_is_array_addr_load(addr.def)) {
      *offset = 0;
      return true;
   }

   if (nir_scalar_as_alu(addr) == NULL ||
       nir_scalar_alu_op(addr) != nir_op_iadd ||
       !eval_uint(nir_scalar_chase_alu_src(addr, 1), viewport_count, &value) ||
       value > UINT32_MAX)
      return false;

   *offset = (uint32_t)value;
   return true;
}

/* 视图 view 的位置变换读的两条记录在视口数组里的字节偏移。三条都成立时返回
 * RECORDS_OK：找得到这条位置写、它读两条记录、两条的偏移都求得出值。why 是不成立
 * 的那一步。 */
/* 后端编译开头的优化（bifrost_compile.c 的 bi_optimize_loop_nir 里与循环有关的几步）：
 * 把按视图的循环展开、临时变量化成 SSA、常量折叠。之后各视图的视口号是常数，记录读
 * 的偏移可以求值。 */
static void
unroll_per_view_loop(nir_shader *nir)
{
   const nir_opt_peephole_select_options peephole = {
      .limit = 64,
      .expensive_alu_ok = true,
   };
   bool progress;

   /* 直接调各步而不用 NIR_PASS：那个宏在 clang-cl 下每处报一条内部变量未使用。 */
   do {
      progress = false;
      progress |= nir_split_array_vars(nir, nir_var_function_temp);
      progress |= nir_opt_deref(nir);
      progress |= nir_lower_vars_to_ssa(nir);
      progress |= nir_opt_copy_prop_vars(nir);
      progress |= nir_opt_copy_prop(nir);
      progress |= nir_opt_dce(nir);
      progress |= nir_opt_cse(nir);
      progress |= nir_opt_peephole_select(nir, &peephole);
      progress |= nir_opt_algebraic(nir);
      progress |= nir_opt_constant_folding(nir);
      progress |= nir_opt_dead_cf(nir);
      progress |= nir_opt_loop(nir);
      progress |= nir_opt_if(
         nir, nir_opt_if_optimize_phi_true_false |
                 nir_opt_if_avoid_64bit_phis);
      progress |= nir_opt_loop_unroll(nir);
      progress |= nir_opt_remove_phis(nir);
   } while (progress);
}

enum record_offsets_status {
   RECORDS_OK,
   RECORDS_NO_STORE,
   RECORDS_WRONG_COUNT,
   RECORDS_NOT_CONSTANT,
};

static enum record_offsets_status
view_record_offsets(nir_shader *nir, uint32_t view, uint32_t viewport_count,
                    uint32_t offsets[2], const char **why, unsigned *found)
{
   nir_intrinsic_instr *store = find_position_store(nir, view);
   nir_intrinsic_instr *loads[2] = { NULL, NULL };
   unsigned n;

   offsets[0] = offsets[1] = 0xffffffffu;
   *found = 0;
   if (store == NULL) {
      *why = "has no position store";
      return RECORDS_NO_STORE;
   }

   n = gather_record_loads(store->src[0].ssa, loads);
   *found = n;
   if (n != 2) {
      *why = "reads an unexpected number of viewport records";
      return RECORDS_WRONG_COUNT;
   }

   for (unsigned i = 0; i < 2; i++) {
      if (!record_load_offset(loads[i], viewport_count, &offsets[i])) {
         *why = "reads a viewport record through an address that does not "
                "evaluate";
         return RECORDS_NOT_CONSTANT;
      }
   }
   return RECORDS_OK;
}

static void
test_per_view_viewport_index(void)
{
   void *mem_ctx = ralloc_context(NULL);
   char what[320];

   /* 多视图降低把输出换成数组类型：数组类型从 glsl 的类型缓存里取，缓存要先登记一个
    * 使用者。本文件其余用例只用标量与向量，用不到缓存。 */
   glsl_type_singleton_init_or_ref();

   for (unsigned c = 0; c < ARRAY_SIZE(per_view_cases); c++) {
      const struct per_view_case *pc = &per_view_cases[c];
      const uint32_t count = util_bitcount(pc->view_mask);
      nir_shader *nir =
         build_vs_per_view_viewport(pc->id_table, pc->viewport_table);
      bool progress;

      lower_vs_per_view_for_driver(nir, pc->view_mask);
      nir_validate_shader(nir, "after the driver's vertex passes with a "
                               "per-view viewport index");

      /* 1. per_view 为假（Vulkan 驱动建的设备的取值）。每个视图的视口变换两条视口读，
       *    全部留在 0 号视口的系统值上。 */
      {
         nir_shader *plain = nir_shader_clone(NULL, nir);
         char *before = nir_shader_as_str(plain, mem_ctx);

         progress = panvk_nir_lower_viewport_index(plain, &layout, false);
         snprintf(what, sizeof(what),
                  "%s: the lowering without per-view viewport indices does "
                  "nothing, keeps the %u viewport sysvals and leaves the "
                  "NIR unchanged", pc->name, 2 * count);
         CHECK(!progress && count_viewport_sysvals(plain) == 2 * count &&
                  strcmp(before, nir_shader_as_str(plain, mem_ctx)) == 0,
               "%s", what);
         ralloc_free(plain);
      }

      /* 2. per_view 为真（D3D12 内部设备的取值）。 */
      progress = panvk_nir_lower_viewport_index(nir, &layout, true);
      nir_validate_shader(nir, "after lowering a per-view viewport index");
      snprintf(what, sizeof(what),
               "%s: the per-view lowering reports progress and no viewport "
               "sysval is left", pc->name);
      CHECK(progress && count_viewport_sysvals(nir) == 0, "%s", what);

      /* 3. 按视图的循环展开、常量折叠（后端编译开头的那几步）：各视图的视口号这时是
       *    常数，记录读的偏移可以求值。 */
      unroll_per_view_loop(nir);
      nir_validate_shader(nir, "after unrolling the per-view loop");

      u_foreach_bit (view, pc->view_mask) {
         const uint32_t view_id = (pc->id_table >> (2 * view)) & 3u;
         const uint32_t viewport =
            (pc->viewport_table >> (8 * view_id)) & 0xffu;
         const uint32_t record = viewport < count ? viewport : 0u;
         uint32_t offsets[2];
         const char *why = "";
         unsigned found = 0;

         if (view_record_offsets(nir, view, count, offsets, &why, &found) !=
             RECORDS_OK) {
            snprintf(what, sizeof(what),
                     "%s: the position store of view %u %s (%u found)", pc->name,
                     view, why, found);
            CHECK(false, "%s", what);
            continue;
         }

         snprintf(what, sizeof(what),
                  "%s: view %u writes viewport index %u, its position must "
                  "be transformed with records at bytes %u and %u, got %u "
                  "and %u",
                  pc->name, view, viewport, record * PAN_NIR_VIEWPORT_RECORD_SIZE,
                  record * PAN_NIR_VIEWPORT_RECORD_SIZE +
                     PAN_NIR_VIEWPORT_RECORD_OFFSET,
                  offsets[0], offsets[1]);
         CHECK(MIN2(offsets[0], offsets[1]) ==
                   record * PAN_NIR_VIEWPORT_RECORD_SIZE &&
               MAX2(offsets[0], offsets[1]) ==
                   record * PAN_NIR_VIEWPORT_RECORD_SIZE +
                      PAN_NIR_VIEWPORT_RECORD_OFFSET,
               "%s", what);
      }

      /* 活动视口只有 1 个：越界的视口号落到 0 号视口，与不分视图时同一条规则。 */
      u_foreach_bit (view, pc->view_mask) {
         uint32_t offsets[2];
         const char *why = "";
         unsigned found = 0;

         if (view_record_offsets(nir, view, 1, offsets, &why, &found) !=
             RECORDS_OK) {
            snprintf(what, sizeof(what),
                     "%s: with one active viewport the position store of "
                     "view %u %s (%u found)",
                     pc->name, view, why, found);
            CHECK(false, "%s", what);
            continue;
         }

         snprintf(what, sizeof(what),
                  "%s: with one active viewport view %u must use viewport 0 "
                  "(records at bytes 0 and %u), got %u and %u",
                  pc->name, view, PAN_NIR_VIEWPORT_RECORD_OFFSET, offsets[0],
                  offsets[1]);
         CHECK(MIN2(offsets[0], offsets[1]) == 0 &&
                   MAX2(offsets[0], offsets[1]) == PAN_NIR_VIEWPORT_RECORD_OFFSET,
               "%s", what);
      }

      ralloc_free(nir);
   }

   /* 4. 视口表为 0：全部视图都在 0 号视口，per_view 为真也不改。 */
   {
      nir_shader *nir = build_vs_per_view_viewport(0x4u, 0x0u);
      bool progress;

      lower_vs_per_view_for_driver(nir, 0x3u);
      progress = panvk_nir_lower_viewport_index(nir, &layout, true);
      CHECK(!progress && count_viewport_sysvals(nir) == 4,
            "vinst_two's pipeline state (no viewport table): the per-view "
            "lowering does nothing and keeps the four viewport sysvals");
      ralloc_free(nir);
   }

   ralloc_free(mem_ctx);
   glsl_type_singleton_decref();
}

/* ---- 用例 14：视口号的 deref 链照无法创建来时那两条视口读不改 ------------------
 *
 * 按视图的一段在视口读之前照着视口号的 deref 链再读一次（编译器的 rebuild_deref）。驱动
 * 编出来的程序里这条链只有变量与常量下标的数组元素；链出现别的形态时必须交回空，让那
 * 条读不改、按 0 号视口的系统值降，不能读错元素，也不能带着空的父节点往下建。
 *
 * 把编好的程序改坏一处来验（vinst_vp 的输入，视图 1 的视口号写所读的那个数组元素换成
 * 从一个二维临时数组读）：
 *   - 最下面一层的下标不是常量：这一层自己无法创建来；
 *   - 最下面一层的下标不是常量，外层还接在它后面：外层的父节点是空的。
 * 两种情形下视图 0 的两条读仍然换成记录读，视图 1 的两条读留下，NIR 通过校验。
 */
enum broken_deref_kind {
   BROKEN_DEREF_INNER, /* 最下面一层的下标不是常量 */
   BROKEN_DEREF_OUTER, /* 最下面一层的下标不是常量，外层接在它后面 */
};

static void
test_per_view_broken_deref(enum broken_deref_kind kind, const char *what)
{
   void *mem_ctx = ralloc_context(NULL);
   nir_shader *nir = build_vs_per_view_viewport(0x4u, 0x100u);
   char why[192];
   bool progress;
   nir_intrinsic_instr *read = NULL;

   glsl_type_singleton_init_or_ref();
   lower_vs_per_view_for_driver(nir, 0x3u);

   /* 视图 1 的视口号写：源是从临时数组读出的一条 load_deref。 */
   nir_intrinsic_instr *store =
      find_per_view_store(nir, VARYING_SLOT_VIEWPORT, 1);

   snprintf(why, sizeof(why),
            "%s: the viewport index store of view 1 reads a function temp",
            what);
   if (store != NULL) {
      nir_scalar src =
         nir_scalar_chase_movs(nir_get_scalar(store->src[0].ssa, 0));

      read = nir_scalar_as_intrinsic(src);
   }
   CHECK(read != NULL && read->intrinsic == nir_intrinsic_load_deref, "%s",
         why);
   if (read == NULL || read->intrinsic != nir_intrinsic_load_deref)
      goto out;

   {
      nir_function_impl *impl = nir_shader_get_entrypoint(nir);
      nir_builder b = nir_builder_at(nir_before_instr(&read->instr));
      /* 一个二维数组：1 行，每行 2 个 uint */
      nir_variable *outer = nir_local_variable_create(
         impl,
         glsl_array_type(glsl_array_type(glsl_uint_type(), 2, 0), 1, 0),
         "broken");
      nir_deref_instr *var = nir_build_deref_var(&b, outer);
      nir_deref_instr *row;
      nir_deref_instr *elem;

      if (kind == BROKEN_DEREF_INNER) {
         /* 第 0 行，行里用非常量的下标 */
         row = nir_build_deref_array_imm(&b, var, 0);
         elem = nir_build_deref_array(&b, row, nir_load_view_index(&b));
      } else {
         /* 用非常量的下标选行，再取那一行的第 0 个 */
         row = nir_build_deref_array(&b, var, nir_load_view_index(&b));
         elem = nir_build_deref_array_imm(&b, row, 0);
      }
      nir_src_rewrite(&read->src[0], &elem->def);
   }
   nir_validate_shader(nir, "after breaking the viewport index deref");

   progress = panvk_nir_lower_viewport_index(nir, &layout, true);
   nir_validate_shader(nir, "after lowering an unusable viewport index deref");

   snprintf(why, sizeof(why),
            "%s: view 0 keeps its two record reads and view 1 keeps its two "
            "viewport sysvals (progress %d, sysvals %u, record reads %u)",
            what, (int)progress, count_viewport_sysvals(nir),
            count_intrinsics(nir, nir_intrinsic_load_global));
   CHECK(progress && count_viewport_sysvals(nir) == 2 &&
            count_intrinsics(nir, nir_intrinsic_load_global) == 2,
         "%s", why);

out:
   ralloc_free(nir);
   glsl_type_singleton_decref();
   ralloc_free(mem_ctx);
}

/* 一个视口的深度范围替身：矩形不看，只看 minDepth 与 maxDepth */
static VkViewport
depth_vp(float min_depth, float max_depth)
{
   VkViewport vp = {0.0f, 0.0f, 32.0f, 32.0f, min_depth, max_depth};

   return vp;
}

/* 夹一段深度值的 C 写法，与片元着色器那段（先夹上界、再夹下界）同形 */
static float
clamp_depth(float depth, float lo, float hi)
{
   return fmaxf(fminf(depth, hi), lo);
}

/* 深度是否落在闭区间之外，与片元着色器裁剪那一侧（两个方向都比"小于"）同形 */
static bool
depth_outside(float depth, float lo, float hi)
{
   return depth < lo || hi < depth;
}

/* 与常量 value 相乘的 alu 条数：按视口号取记录时下标乘记录步长。步长是 2 的幂时
 * 编译器把乘换成左移，两种写法都算。 */
static unsigned
count_mul_by(nir_shader *nir, uint32_t value)
{
   const bool pow2 = util_is_power_of_two_nonzero(value);
   const unsigned shift = util_logbase2(value);
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);

            if (alu->op == nir_op_imul) {
               for (unsigned i = 0; i < 2; i++) {
                  if (nir_src_is_const(alu->src[i].src) &&
                      nir_src_as_uint(alu->src[i].src) == value) {
                     count++;
                     break;
                  }
               }
            } else if (pow2 && alu->op == nir_op_ishl) {
               if (nir_src_is_const(alu->src[1].src) &&
                   nir_src_as_uint(alu->src[1].src) == shift)
                  count++;
            }
         }
      }
   }

   return count;
}

/* 片元着色器里按视口号夹深度的条数 */
static unsigned
count_depth_stores(nir_shader *nir)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_store_output &&
                nir_intrinsic_io_semantics(intr).location == FRAG_RESULT_DEPTH)
               count++;
         }
      }
   }

   return count;
}

/* 一段片元程序里 fmin、fmax 的条数 */
static void
count_min_max(nir_shader *nir, unsigned *fmin, unsigned *fmax)
{
   *fmin = 0;
   *fmax = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);

            if (alu->op == nir_op_fmin)
               (*fmin)++;
            if (alu->op == nir_op_fmax)
               (*fmax)++;
         }
      }
   }
}

/* 逐视口深度范围与片元着色器里按视口号判深度那一段。三件事各一组用例：
 * 同范围只写寄存器、范围不同时片元着色器那一位置上（夹取与裁剪两个方向）、
 * 判取值按所属视口。 */
static void
test_viewport_depth_clamp(void)
{
   const struct panvk_fs_viewport_depth_clamp_layout layout = {
      .sysval_base = TEST_SYSVAL_BASE,
      .addr_offset = TEST_FS_ADDR_OFFSET,
      .count_offset = TEST_FS_COUNT_OFFSET,
      .mode_offset = TEST_FS_MODE_OFFSET,
      .entry_stride = PANVK_FS_VIEWPORT_DEPTH_ENTRY_SIZE,
   };
   struct panvk_viewport_depth_state st;

   /* 一、同范围：3 个视口都是 [0.25, 0.75]，只写硬件那组寄存器 */
   {
      VkViewport same[3] = {depth_vp(0.25f, 0.75f), depth_vp(0.25f, 0.75f),
                            depth_vp(0.25f, 0.75f)};

      panvk_viewport_depth_state_init(&st, false, same, 3);
      CHECK(!st.per_viewport,
            "equal depth ranges must not ask for a per-viewport clamp");
      CHECK(st.union_lo == 0.25f && st.union_hi == 0.75f,
            "the union of equal ranges must be that range, got [%f, %f]",
            (double)st.union_lo, (double)st.union_hi);
      CHECK(st.lo[0] == 0.25f && st.lo[2] == 0.25f && st.hi[2] == 0.75f,
            "every viewport must keep its own range in the state");
      CHECK(panvk_fs_viewport_depth_mode(&st, 3, false) ==
               PANVK_FS_VIEWPORT_DEPTH_MODE_NONE,
            "equal ranges must use the clamp registers only");
      CHECK(panvk_fs_viewport_depth_mode(&st, 3, true) ==
               PANVK_FS_VIEWPORT_DEPTH_MODE_NONE,
            "equal ranges need no per-viewport clip either");
   }

   /* 二、范围不同：视口 0 是 [0, 0.25]、视口 1 是 [0.75, 1] */
   {
      VkViewport diff[2] = {depth_vp(0.0f, 0.25f), depth_vp(0.75f, 1.0f)};

      panvk_viewport_depth_state_init(&st, false, diff, 2);
      CHECK(st.per_viewport,
            "different depth ranges must ask for a per-viewport clamp");
      CHECK(st.union_lo == 0.0f && st.union_hi == 1.0f,
            "the union must cover both ranges, got [%f, %f]",
            (double)st.union_lo, (double)st.union_hi);
      CHECK(panvk_fs_viewport_depth_mode(&st, 2, false) ==
               PANVK_FS_VIEWPORT_DEPTH_MODE_CLAMP,
            "two viewports, different ranges, depth clamping on: the fragment "
            "shader must clamp to the viewport's own range");
      CHECK(panvk_fs_viewport_depth_mode(&st, 2, true) ==
               PANVK_FS_VIEWPORT_DEPTH_MODE_DISCARD,
            "depth clipping on: the fragment shader must discard what is "
            "outside the viewport's own range");
      CHECK(panvk_fs_viewport_depth_mode(&st, 1, false) ==
               PANVK_FS_VIEWPORT_DEPTH_MODE_NONE,
            "a single viewport is covered by the clamp registers");
      CHECK(panvk_fs_viewport_depth_mode(&st, 1, true) ==
               PANVK_FS_VIEWPORT_DEPTH_MODE_NONE,
            "a single viewport needs no per-viewport clip either");

      /* 三、夹取值按所属视口：记录由这份状态写出，下标就是视口号 */
      float recs[2 * 2];

      for (unsigned i = 0; i < 2; i++) {
         recs[2 * i + 0] = st.lo[i];
         recs[2 * i + 1] = st.hi[i];
      }

      CHECK(clamp_depth(0.5f, recs[0], recs[1]) == 0.25f,
            "depth 0.5 in viewport 0 must clamp to 0.25, got %f",
            (double)clamp_depth(0.5f, recs[0], recs[1]));
      CHECK(clamp_depth(0.5f, recs[2], recs[3]) == 0.75f,
            "depth 0.5 in viewport 1 must clamp to 0.75, got %f",
            (double)clamp_depth(0.5f, recs[2], recs[3]));
      CHECK(clamp_depth(0.5f, st.union_lo, st.union_hi) == 0.5f,
            "the union clamp leaves 0.5 alone, so the two results differ");
      CHECK(clamp_depth(0.1f, recs[0], recs[1]) == 0.1f,
            "a depth inside viewport 0's range must not move");
      CHECK(clamp_depth(0.9f, recs[2], recs[3]) == 0.9f,
            "a depth inside viewport 1's range must not move");
   }

   /* 二之二、裁剪一侧用上板那笔的数目：视口 0 是 [0, 0.5]、视口 1 是 [0.5, 1]，顶点
    * z 1.5 换出的深度在视口 0 是 0.75、在视口 1 是 1.25。并集 [0, 1] 只裁掉后者，前者
    * 落在自己视口范围之外却还在并集里，硬件按并集裁时它活着——左半因此画成红色。 */
   {
      VkViewport clip[2] = {depth_vp(0.0f, 0.5f), depth_vp(0.5f, 1.0f)};

      panvk_viewport_depth_state_init(&st, true, clip, 2);
      CHECK(st.per_viewport,
            "the two viewports of the board case do differ in depth range");
      CHECK(st.union_lo == 0.0f && st.union_hi == 1.0f,
            "the union of [0, 0.5] and [0.5, 1] is [0, 1], got [%f, %f]",
            (double)st.union_lo, (double)st.union_hi);
      CHECK(panvk_fs_viewport_depth_mode(&st, 2, true) ==
               PANVK_FS_VIEWPORT_DEPTH_MODE_DISCARD,
            "depth clipping with two different ranges must discard");
      CHECK(depth_outside(0.75f, st.lo[0], st.hi[0]),
            "depth 0.75 is outside viewport 0's [0, 0.5] and must be discarded");
      CHECK(!depth_outside(0.75f, st.union_lo, st.union_hi),
            "the union keeps 0.75, so the hardware alone cannot clip it away");
      CHECK(depth_outside(1.25f, st.union_lo, st.union_hi),
            "depth 1.25 is outside the union, so the hardware does clip it");
      CHECK(!depth_outside(0.25f, st.lo[0], st.hi[0]),
            "a depth inside viewport 0's range must survive the clip side");
      CHECK(!depth_outside(0.5f, st.lo[0], st.hi[0]) &&
               !depth_outside(0.5f, st.lo[1], st.hi[1]),
            "the shared end of the two ranges belongs to both viewports");
   }

   /* 倒置的范围按小到大取，与视口变换读到的深度范围一致 */
   {
      VkViewport inv[2] = {depth_vp(1.0f, 0.5f), depth_vp(1.0f, 0.9f)};

      panvk_viewport_depth_state_init(&st, false, inv, 2);
      CHECK(st.lo[0] == 0.5f && st.hi[0] == 1.0f,
            "an inverted range must be swapped, got [%f, %f]", (double)st.lo[0],
            (double)st.hi[0]);
      CHECK(st.per_viewport, "swapped ranges still differ between viewports");
   }

   /* minDepth 与 maxDepth 相等且开深度裁剪时套 37.7E-06 的下限 */
   {
      VkViewport flat[1] = {depth_vp(0.5f, 0.5f)};

      panvk_viewport_depth_state_init(&st, true, flat, 1);
      CHECK(fabsf(st.hi[0] - st.lo[0]) >= PANVK_MIN_DEPTH_CLIP_RANGE - 1e-9f,
            "a flat range must get the minimum clip range, got width %f",
            (double)(st.hi[0] - st.lo[0]));

      panvk_viewport_depth_state_init(&st, false, flat, 1);
      CHECK(st.lo[0] == 0.5f && st.hi[0] == 0.5f,
            "without depth clipping a flat range stays flat");
   }

   /* 四、片元着色器里那一段：没写深度的程序补一条夹过的深度输出 */
   {
      void *mem_ctx = ralloc_context(NULL);
      nir_shader *fs = build_fs();
      unsigned fmin, fmax, global_components = 0;

      nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                       nir_var_shader_out);

      nir_shader *not_fs = nir_builder_init_simple_shader(
                              MESA_SHADER_VERTEX,
                              pan_get_nir_shader_compiler_options(GPU_ARCH),
                              "not a fragment shader")
                              .shader;

      CHECK(!panvk_nir_lower_fs_viewport_depth_clamp(not_fs, &layout),
            "the depth clamp pass must not touch a vertex shader");
      ralloc_free(not_fs);

      CHECK(panvk_nir_lower_fs_viewport_depth_clamp(fs, &layout),
            "the depth clamp pass must report progress on a fragment shader");

      CHECK((fs->info.outputs_written & BITFIELD64_BIT(FRAG_RESULT_DEPTH)) != 0,
            "the depth output must be marked written");
      CHECK(BITSET_TEST(fs->info.system_values_read, SYSTEM_VALUE_FRAG_COORD),
            "the interpolated depth comes from the fragment coordinate");
      CHECK(count_depth_stores(fs) == 1,
            "the program must end with one depth store, got %u",
            count_depth_stores(fs));
      CHECK(count_intrinsics(fs, nir_intrinsic_load_frag_coord) == 1,
            "the fragment coordinate must be read once, got %u",
            count_intrinsics(fs, nir_intrinsic_load_frag_coord));
      CHECK(count_intrinsics(fs, nir_intrinsic_load_global) == 1,
            "the depth range must be read with one global load, got %u",
            count_intrinsics(fs, nir_intrinsic_load_global));
      CHECK(count_intrinsics(fs, nir_intrinsic_load_push_constant) == 3,
            "the three sysvals must be read once each, got %u",
            count_intrinsics(fs, nir_intrinsic_load_push_constant));
      CHECK(count_sysval_load(fs, TEST_FS_ADDR_OFFSET, NULL) == 1,
            "the array address must come from the address sysval");
      CHECK(count_sysval_load(fs, TEST_FS_COUNT_OFFSET, NULL) == 1,
            "the viewport count must come from the count sysval");
      CHECK(count_sysval_load(fs, TEST_FS_MODE_OFFSET, NULL) == 1,
            "the clamp-or-discard mode must come from the mode sysval");
      CHECK(count_fs_discards(fs) == 1,
            "the clip side must discard fragments outside their viewport's "
            "range, got %u discard(s)", count_fs_discards(fs));
      CHECK(fs->info.fs.uses_discard,
            "the inserted discard must mark the program as discarding");

      nir_foreach_function_impl(impl, fs) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type != nir_instr_type_intrinsic)
                  continue;

               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

               if (intr->intrinsic == nir_intrinsic_load_global)
                  global_components = intr->def.num_components;
            }
         }
      }

      count_min_max(fs, &fmin, &fmax);
      CHECK(fmin == 1 && fmax == 1,
            "the clamp must be one min plus one max, got %u and %u", fmin, fmax);
      CHECK(global_components == 2,
            "one record is two floats (lo, hi), got %u components",
            global_components);
      CHECK(count_mul_by(fs, PANVK_FS_VIEWPORT_DEPTH_ENTRY_SIZE) == 1,
            "the viewport index must be scaled by the record size once, got %u",
            count_mul_by(fs, PANVK_FS_VIEWPORT_DEPTH_ENTRY_SIZE));

      ralloc_free(fs);
      ralloc_free(mem_ctx);
   }

   /* 五、程序自己写深度：每条写都写进临时变量，末尾只剩一条夹过的写 */
   {
      void *mem_ctx = ralloc_context(NULL);
      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(GPU_ARCH),
         "panvk fs depth output");
      nir_shader *fs = b.shader;

      nir_variable *depth = nir_variable_create(fs, nir_var_shader_out,
                                                glsl_float_type(), "depth");
      depth->data.location = FRAG_RESULT_DEPTH;
      nir_variable *out = nir_variable_create(fs, nir_var_shader_out,
                                              glsl_vec4_type(), "frag_color");
      out->data.location = FRAG_RESULT_DATA0;

      nir_store_var(&b, depth, nir_imm_float(&b, 0.5f), 0x1);
      nir_store_var(&b, out, nir_imm_vec4(&b, 1.0f, 0.0f, 0.0f, 1.0f), 0xf);

      fs->info.outputs_written |= BITFIELD64_BIT(FRAG_RESULT_DEPTH) |
                                  BITFIELD64_BIT(FRAG_RESULT_DATA0);

      nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                       nir_var_shader_out);

      CHECK(panvk_nir_lower_fs_viewport_depth_clamp(fs, &layout),
            "the depth clamp pass must handle a shader that writes depth");
      CHECK(count_intrinsics(fs, nir_intrinsic_load_frag_coord) == 0,
            "a shader that writes depth must not read the fragment coordinate");
      CHECK(count_depth_stores(fs) == 1,
            "the program's own depth store must be folded into the clamped one, "
            "got %u stores",
            count_depth_stores(fs));

      ralloc_free(fs);
      ralloc_free(mem_ctx);
   }

   /* 六、提前片元测试打开时后端把片元写深度丢掉，这一段不做 */
   {
      void *mem_ctx = ralloc_context(NULL);
      nir_shader *fs = build_fs();

      nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                       nir_var_shader_out);
      fs->info.fs.early_fragment_tests = true;

      CHECK(!panvk_nir_lower_fs_viewport_depth_clamp(fs, &layout),
            "early fragment tests make a fragment depth write useless");
      CHECK((fs->info.outputs_written & BITFIELD64_BIT(FRAG_RESULT_DEPTH)) == 0,
            "the pass must not add a depth output when early tests are on");

      ralloc_free(fs);
      ralloc_free(mem_ctx);
   }

   /* 七、形态不认识的深度写（16 位）整段不做：pass 返回假，程序原样，不加数组读，
    * 也不多一条取临时变量的深度输出 */
   {
      void *mem_ctx = ralloc_context(NULL);
      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(GPU_ARCH),
         "panvk fs half depth output");
      nir_shader *fs = b.shader;

      nir_store_output(&b, nir_imm_float16(&b, 0.5f), nir_imm_int(&b, 0),
                       .src_type = nir_type_float16,
                       .io_semantics.location = FRAG_RESULT_DEPTH);
      fs->info.outputs_written |= BITFIELD64_BIT(FRAG_RESULT_DEPTH);

      const unsigned stores_before = count_depth_stores(fs);

      CHECK(!panvk_nir_lower_fs_viewport_depth_clamp(fs, &layout),
            "a 16-bit depth store is an unsupported form: the whole pass must "
            "report no progress");
      CHECK(count_depth_stores(fs) == stores_before,
            "an unsupported depth store must be left alone, got %u stores "
            "instead of %u",
            count_depth_stores(fs), stores_before);
      CHECK(count_intrinsics(fs, nir_intrinsic_load_global) == 0,
            "nothing may read the depth range array when the pass bails out");
      CHECK(count_intrinsics(fs, nir_intrinsic_load_push_constant) == 0,
            "nothing may read the sysvals when the pass bails out");

      ralloc_free(fs);
      ralloc_free(mem_ctx);
   }
}

int
main(void)
{
   test_record_format();
   fflush(stdout);
   test_varying_slot_count();
   fflush(stdout);
   test_ld_var_buf_imm_fits();
   fflush(stdout);
   test_viewport_array_needed();
   fflush(stdout);
   test_viewport_records();
   fflush(stdout);
   test_no_viewport_index();
   fflush(stdout);
   test_writes_viewport_index(VP_INDEX_CONST, 3, "constant viewport 3");
   fflush(stdout);
   test_writes_viewport_index(VP_INDEX_CONST, 16,
                              "constant viewport 16 (out of range)");
   fflush(stdout);
   test_writes_viewport_index(VP_INDEX_FROM_INSTANCE, 0,
                              "viewport index from the instance id");
   fflush(stdout);
   test_index_and_count_table();
   fflush(stdout);
   test_index_rule_nir();
   fflush(stdout);
   test_fs_multiviewport_nir();
   fflush(stdout);
   test_fs_binary_without_multiviewport();
   fflush(stdout);
   test_viewport_scissor_box();
   fflush(stdout);
   test_viewport_scissor_state();
   fflush(stdout);
   test_viewport_dirty();
   fflush(stdout);
   test_init_viewport_index_stages();
   fflush(stdout);
   test_viewport_depth_clamp();
   fflush(stdout);
   test_late_viewport_index(VP_LATE_SSBO, "index read from an SSBO after the position");
   fflush(stdout);
   test_late_viewport_index(VP_LATE_BRANCH, "index stored in both branches");
   fflush(stdout);
   test_late_viewport_index(VP_LATE_BRANCH_POS,
                            "position and index stored in both branches");
   fflush(stdout);
   test_late_viewport_index(VP_LATE_ZERO, "constant zero index after the position");
   fflush(stdout);
   test_cts_viewport_index_shape(VP_CTS_VERTEX,
                                 "vertex shader writes gl_VertexIndex / 6");
   fflush(stdout);
   test_cts_viewport_index_shape(VP_CTS_GS_RAST,
                                 "gs rast selects round(z * 3) per vertex");
   fflush(stdout);
   test_per_view_viewport_index();
   fflush(stdout);
   test_per_view_broken_deref(BROKEN_DEREF_INNER,
                              "inner array index not constant");
   fflush(stdout);
   test_per_view_broken_deref(BROKEN_DEREF_OUTER,
                              "outer element on a non-constant index");
   fflush(stdout);

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
