/*
 * VideoB10Nir_test.c --
 *    10 位输出转换片元着色器（VideoB10Nir.h）的主机单测。meson test 名
 *    d3d10umd_video_b10_nir，注册在 gallium/frontends/d3d10umd/hosttest/meson.build。
 *
 *    1. 拆包算式逐位核对：把取字节的回调换成按常量下标查表的立即数，打开
 *       nir_builder 的常量折叠，着色器对每个像素的整段算式折叠成常量，与
 *       VideoB10State.h 的 b10Sample 逐个比较。输入与 VideoB10State_test.cpp
 *       相同：开发板实测的 VP9 profile 2 输出面第 0 行字节（亮度与色度），以及
 *       宽除以 4 余 0～3 的手排行；8 位源另用一行 NV12 字节。亮度每像素 1 个
 *       样本、色度每像素 2 个样本两种都算。
 *    2. 驱动用的 8 个变体（平面 × 位深 × 是否数组）过 nir_validate_shader，再用
 *       开发板 Mali-G610 的 gpu_id 照 gallium panfrost 建片元着色器状态与编缺省
 *       变体的次序（pan_shader.c 的 panfrost_create_shader_state 与
 *       panfrost_shader_compile）逐步走到后端编译，确认能出机器码。途中在驱动断言
 *       first_ubo_is_default_ubo 的同一处核这一位：驱动里这一位为假时进程 abort，
 *       这里记失败并跳过这个变体。系统值与资源下标两步用驱动的同一份实现
 *       （pan_nir_lower_sysvals.c、pan_nir_lower_res_indices.c 编进本测试）。
 *
 * SPDX-License-Identifier: MIT
 * 文档：VID-D11V-B10
 */

#include "VideoB10Nir.h"
#include "VideoB10State.h"

#include <stdio.h>
#include <string.h>

#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
#include "panfrost/model/pan_model.h"
#include "pan_context.h"
#include "pan_tess.h"
#include "util/ralloc.h"
#include "util/u_dynarray.h"

/* 开发板实际 GPU ID（与 PresentKitNir_test.c 同一个开发板读数）。 */
#define TEST_GPU_ID 0xa8670005u

static unsigned g_failures;
static unsigned g_checks;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      ++g_checks;                                                              \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);      \
         fprintf(stderr, __VA_ARGS__);                                         \
         fprintf(stderr, "\n");                                                \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 查表取字节：一行源字节；下标不是常量（折叠没成）或越过行宽时记失败、回 0。 */
struct fetch_table {
   const uint8_t *row;
   uint32_t bytes;
   unsigned bad;
};

static nir_def *
fetch_const(nir_builder *b, nir_def *x, nir_def *y, void *data)
{
   struct fetch_table *t = (struct fetch_table *)data;
   nir_scalar sx = nir_get_scalar(x, 0);
   nir_scalar sy = nir_get_scalar(y, 0);
   if (!nir_scalar_is_const(sx) || !nir_scalar_is_const(sy) ||
       nir_scalar_as_uint(sy) != 0 || nir_scalar_as_uint(sx) >= t->bytes) {
      t->bad++;
      return nir_imm_int(b, 0);
   }
   return nir_imm_int(b, t->row[nir_scalar_as_uint(sx)]);
}

/* 一行：每个目标像素折叠成常量，逐分量与 b10Sample 比。 */
static void
check_row(const nir_shader_compiler_options *options, const char *name,
          const uint8_t *row, uint32_t bytes, uint32_t samples,
          unsigned src_bits, unsigned spp)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, options,
                                                  "b10 eval %s", name);
   b.constant_fold_alu = true;
   struct fetch_table t = { row, bytes, 0 };
   unsigned mismatch = 0, notconst = 0;

   for (uint32_t x = 0; x < samples / spp; x++) {
      nir_def *px = b10_nir_pixel(&b, nir_imm_int(&b, (int)x), nir_imm_int(&b, 0),
                                  spp, src_bits, fetch_const, &t);
      for (unsigned c = 0; c < 4; c++) {
         nir_scalar sc = nir_get_scalar(px, c);
         if (!nir_scalar_is_const(sc)) {
            notconst++;
            continue;
         }
         const uint32_t got = (uint32_t)nir_scalar_as_uint(sc);
         const uint32_t want = c < spp ? b10Sample(row, x * spp + c, src_bits) : 0u;
         if (got != want) {
            if (mismatch++ < 4)
               fprintf(stderr, "  %s x=%u c=%u got=0x%X want=0x%X\n", name, x, c,
                       got, want);
         }
      }
   }
   CHECK(t.bad == 0, "%s: %u fetches were not constant or past the row", name,
         t.bad);
   CHECK(notconst == 0, "%s: %u outputs did not fold to constants", name,
         notconst);
   CHECK(mismatch == 0, "%s: %u outputs differ from b10Sample", name, mismatch);
   ralloc_free(b.shader);
}

static void
check_arithmetic(const nir_shader_compiler_options *options)
{
   /* 开发板实测：VP9 profile 2 关键帧输出面亮度、色度第 0 行前 32 字节，装 25 个
    * 完整样本（与 VideoB10State_test.cpp 同一组）。 */
   static const uint8_t board_y[32] = {
      0xB6u, 0x11u, 0x69u, 0xE9u, 0x6Du, 0x64u, 0x65u, 0x67u, 0xABu, 0xCBu, 0x06u,
      0x57u, 0x7Bu, 0x9Cu, 0x28u, 0x94u, 0x38u, 0x52u, 0x88u, 0x1Fu, 0x78u, 0xD0u,
      0xF1u, 0x06u, 0x1Bu, 0x6Cu, 0xBCu, 0x41u, 0x87u, 0x1Cu, 0x6Au, 0x94u
   };
   static const uint8_t board_uv[32] = {
      0x53u, 0xCDu, 0x27u, 0x15u, 0x79u, 0x5Au, 0x91u, 0x87u, 0x54u, 0x7Cu, 0x49u,
      0xE1u, 0x07u, 0x19u, 0x7Fu, 0xEAu, 0x15u, 0x88u, 0x1Eu, 0x82u, 0xF1u, 0x19u,
      0x18u, 0x1Fu, 0x81u, 0xF1u, 0x11u, 0x18u, 0x1Fu, 0x81u, 0xF1u, 0x11u
   };
   /* 宽除以 4 余 0～3 的手排行（排法见 VideoB10State_test.cpp）。 */
   static const uint8_t w4[5] = { 0x01u, 0x08u, 0x30u, 0x00u, 0x01u };
   static const uint8_t w5[7] = { 0x01u, 0x08u, 0x30u, 0x00u, 0x01u, 0xFFu, 0x03u };
   static const uint8_t w6[8] = { 0xFFu, 0x03u, 0x58u, 0x95u, 0xAAu, 0x01u,
                                  0x00u, 0x04u };
   static const uint8_t w7[9] = { 0x11u, 0x88u, 0x30u, 0x03u, 0x11u, 0x55u,
                                  0x98u, 0xF1u, 0x3Fu };
   static const uint8_t nv12[6] = { 0x00u, 0x01u, 0x80u, 0xFFu, 0x10u, 0xEBu };

   check_row(options, "board-y luma", board_y, 32, 25, 10, 1);
   check_row(options, "board-uv chroma", board_uv, 32, 24, 10, 2);
   check_row(options, "w4 luma", w4, 5, 4, 10, 1);
   check_row(options, "w5 luma", w5, 7, 5, 10, 1);
   check_row(options, "w6 luma", w6, 8, 6, 10, 1);
   check_row(options, "w6 chroma", w6, 8, 6, 10, 2);
   check_row(options, "w7 luma", w7, 9, 7, 10, 1);
   check_row(options, "nv12 luma", nv12, 6, 6, 8, 1);
   check_row(options, "nv12 chroma", nv12, 6, 6, 8, 2);
}

/* 输入输出降低的槽数算法，与 panfrost 建着色器状态时用的相同。 */
static int
type_size(const struct glsl_type *type, bool bindless)
{
   (void)bindless;
   return glsl_count_attribute_slots(type, false);
}

/* 一个驱动变体：校验，再照 gallium panfrost 的次序降低并编出机器码。
 *
 * 建状态（panfrost_create_shader_state）：预处理、早期纹理降低、输入输出降低、
 * 后处理。编缺省变体（panfrost_shader_compile，片元阶段、键全 0）：克隆，v9 起
 * 改写读层号的输入，算固定槽掩码，系统值降低，断言 first_ubo_is_default_ubo，
 * 定可推入常量的 UBO，资源下标降低，晚期纹理降低，v9 起定 LD_VAR_BUF 与描述符
 * 越界保护，后端编译。只对顶点阶段起作用的几步（视口号、层号夹取）不走；键为 0
 * 时不走的几步（片元颜色、双源混合、点精灵、裁剪面、线平滑、强制采样覆盖）也不走。 */
static void
check_one_variant(const nir_shader_compiler_options *options, unsigned spp,
                  unsigned bits, unsigned arr)
{
   nir_shader *nir = b10_nir_build_fs(options, spp, bits, arr != 0);
   CHECK(nir != NULL, "spp=%u bits=%u array=%u builder NULL", spp, bits, arr);
   if (!nir)
      return;
   nir_validate_shader(nir, "d3d10umd video p010 host test");
   CHECK(BITSET_TEST(nir->info.textures_used, 0),
         "spp=%u bits=%u array=%u texture 0 not marked", spp, bits, arr);

   /* 建状态 */
   pan_preprocess_nir(nir, TEST_GPU_ID);
   pan_nir_lower_texture_early(nir, TEST_GPU_ID);
   /* 直接调用而不经 NIR_PASS：这个宏在本编译器上对它内部的局部变量报未使用告警。
    * 校验在后面单独做。 */
   (void)nir_lower_io(nir, nir_var_shader_in | nir_var_shader_out, type_size,
                      nir_lower_io_use_interpolated_input_intrinsics);
   nir_validate_shader(nir, "d3d10umd video p010 host test: after nir_lower_io");
   pan_postprocess_nir(nir, TEST_GPU_ID);

   /* 编缺省变体 */
   nir_shader *s = nir_shader_clone(NULL, nir);
   ralloc_free(nir);
   struct pan_compile_inputs inputs;
   memset(&inputs, 0, sizeof inputs);
   inputs.gpu_id = TEST_GPU_ID;
   if (pan_arch(TEST_GPU_ID) >= 9)
      (void)panfrost_nir_lower_fs_layer_input(s);
   inputs.fixed_varying_mask = pan_get_fixed_varying_mask(s->info.inputs_read);

   struct panfrost_sysvals sysvals;
   memset(&sysvals, 0, sizeof sysvals);
   panfrost_nir_lower_sysvals(s, pan_arch(TEST_GPU_ID), &sysvals);

   /* 驱动在这里 assert(s->info.first_ubo_is_default_ubo)。 */
   CHECK(s->info.first_ubo_is_default_ubo,
         "spp=%u bits=%u array=%u first_ubo_is_default_ubo is false "
         "(panfrost_shader_compile asserts it and aborts the process)",
         spp, bits, arr);
   if (!s->info.first_ubo_is_default_ubo) {
      ralloc_free(s);
      return;
   }
   inputs.pushable_ubos = BITFIELD_BIT(0);
   if (sysvals.sysval_count != 0)
      inputs.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);
   if (pan_arch(TEST_GPU_ID) >= 9) {
      inputs.valhall.use_ld_var_buf =
         pan_fs_use_ld_var_buf_linked(s->info.inputs_read, false);
      inputs.robust_descriptors = true;
   }
   nir_validate_shader(s, "d3d10umd video p010 host test: before the backend");

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof info);
   pan_shader_compile(s, &inputs, &binary, &info);
   CHECK(binary.size != 0, "spp=%u bits=%u array=%u produced no code", spp,
         bits, arr);
   /* 驱动编完核 assert(req_local_mem >= wls_size)，片元着色器的 req_local_mem 是 0。 */
   CHECK(info.wls_size == 0, "spp=%u bits=%u array=%u wls_size=%u", spp, bits,
         arr, info.wls_size);
   printf("VideoB10Nir_test: spp=%u bits=%u array=%u code=%u B textures=%u "
          "sysvals=%u\n", spp, bits, arr, (unsigned)binary.size,
          info.texture_count, sysvals.sysval_count);
   util_dynarray_fini(&binary);
   ralloc_free(s);
}

static void
check_variants(const nir_shader_compiler_options *options)
{
   for (unsigned spp = 1; spp <= 2; spp++)
      for (unsigned bits = 8; bits <= 10; bits += 2)
         for (unsigned arr = 0; arr < 2; arr++)
            check_one_variant(options, spp, bits, arr);
}

int
main(void)
{
   const nir_shader_compiler_options *options =
      pan_get_nir_shader_compiler_options(pan_arch(TEST_GPU_ID));
   CHECK(options != NULL, "panfrost returned no compiler options");
   if (!options)
      return 1;

   check_arithmetic(options);
   check_variants(options);

   if (g_failures) {
      fprintf(stderr, "VideoB10Nir_test: %u of %u check(s) failed\n", g_failures,
              g_checks);
      return 1;
   }
   printf("VideoB10Nir_test: OK (%u checks)\n", g_checks);
   return 0;
}
