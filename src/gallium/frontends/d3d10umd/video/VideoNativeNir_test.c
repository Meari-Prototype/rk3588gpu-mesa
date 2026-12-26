/*
 * VideoNativeNir_test.c --
 *    旧格式原生布局拷贝片元着色器（VideoNativeNir.h）的主机单测。meson test 名
 *    d3d10umd_video_native_nir，注册在 gallium/frontends/d3d10umd/hosttest/meson.build。
 *
 *    1. 下标算式逐点核对：两个源常量（Pitch、ChromaOffset）与取字节的回调都换成
 *       立即数，打开 nir_builder 的常量折叠，着色器对每个像素的整段算式折叠成
 *       常量，与 VideoNativeState.h 的 nativeSample 逐点比较。输入是一块
 *       176 × 144 的假数据（每字节取下标的低 8 位，与 VideoNativeState_test.cpp
 *       同一块）：亮度 144 行、色度 72 行逐像素全扫。
 *    2. 驱动用的 2 个变体（亮度、色度）过 nir_validate_shader，再用开发板 Mali-G610
 *       的 gpu_id 照 gallium panfrost 建片元着色器状态与编缺省变体的次序
 *       （pan_shader.c 的 panfrost_create_shader_state 与 panfrost_shader_compile）
 *       逐步走到后端编译，确认能出机器码。途中在驱动断言
 *       first_ubo_is_default_ubo 的同一处核这一位；编完核两个源常量确实被推入
 *       FAU（{Pitch, ChromaOffset} 在 0 号 UBO 的字 0、1，info.push 里有这两项），
 *       不留内存读。系统值与资源下标两步用驱动的同一份实现
 *       （pan_nir_lower_sysvals.c、pan_nir_lower_res_indices.c 编进本测试）。
 *
 * SPDX-License-Identifier: MIT
 * 文档：VID-D11V-LEGCY
 */

#include "VideoNativeNir.h"
#include "VideoNativeState.h"

#include <stdio.h>
#include <string.h>

#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
#include "panfrost/model/pan_model.h"
#include "pan_context.h"
#include "pan_tess.h"
#include "util/ralloc.h"
#include "util/u_dynarray.h"

/* 开发板实际 GPU ID（与 VideoB10Nir_test.c 同一个开发板读数）。 */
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

/* 假数据块与它的布局：与 VideoNativeState_test.cpp 同一块（每字节取下标的
 * 低 8 位），40,960 字节是 176 × 144 的 FrameSize。 */
#define FAKE_PITCH         176u
#define FAKE_CHROMA_OFFSET 25344u
#define FAKE_FRAME_SIZE    40960u
#define FAKE_WIDTH         176u
#define FAKE_HEIGHT        144u

static uint8_t fake_block[FAKE_FRAME_SIZE];

/* 源常量查表：换成立即数（折叠用）。 */
static nir_def *
const_imm(nir_builder *b, unsigned which, void *data)
{
   const uint32_t *v = (const uint32_t *)data;
   return nir_imm_int(b, v[which]);
}

/* 查表取字节：下标不是常量（折叠没成）或越过块尾时记失败、回 0。 */
struct fetch_table {
   const uint8_t *buf;
   uint32_t bytes;
   unsigned bad;
};

static nir_def *
fetch_const(nir_builder *b, nir_def *index, void *data)
{
   struct fetch_table *t = (struct fetch_table *)data;
   nir_scalar si = nir_get_scalar(index, 0);
   if (!nir_scalar_is_const(si) || nir_scalar_as_uint(si) >= t->bytes) {
      t->bad++;
      return nir_imm_int(b, 0);
   }
   return nir_imm_int(b, t->buf[nir_scalar_as_uint(si)]);
}

/* 一行：每个目标像素折叠成常量，逐分量与 nativeSample 比。 */
static void
check_row(const nir_shader_compiler_options *options, unsigned plane, uint32_t y)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, options,
                                                  "native eval %s row %u",
                                                  plane == 0 ? "luma" : "chroma",
                                                  y);
   b.constant_fold_alu = true;
   const uint32_t consts[2] = { FAKE_PITCH, FAKE_CHROMA_OFFSET };
   struct fetch_table t = { fake_block, FAKE_FRAME_SIZE, 0 };
   const uint32_t width = plane == 0 ? FAKE_WIDTH : FAKE_WIDTH / 2u;
   const uint32_t spp = plane == 0 ? 1u : 2u;
   unsigned mismatch = 0, notconst = 0;

   for (uint32_t x = 0; x < width; x++) {
      nir_def *px = native_nir_pixel(&b, nir_imm_int(&b, (int)x),
                                     nir_imm_int(&b, (int)y), plane, const_imm,
                                     (void *)consts, fetch_const, &t);
      const uint32_t want = nativeSample(fake_block, FAKE_PITCH,
                                         FAKE_CHROMA_OFFSET, plane, x, y);
      for (unsigned c = 0; c < 4; c++) {
         nir_scalar sc = nir_get_scalar(px, c);
         if (!nir_scalar_is_const(sc)) {
            notconst++;
            continue;
         }
         const uint32_t got = (uint32_t)nir_scalar_as_uint(sc);
         /* 亮度第 0 分量是字节；色度第 0、1 分量是 Cb、Cr（nativeSample 低、
          * 次 8 位）；其余分量为 0。 */
         const uint32_t want_c = c < spp ? (c == 0 ? (want & 0xFFu) : (want >> 8))
                                         : 0u;
         if (got != want_c) {
            if (mismatch++ < 4)
               fprintf(stderr, "  %s y=%u x=%u c=%u got=0x%X want=0x%X\n",
                       plane == 0 ? "luma" : "chroma", y, x, c, got, want_c);
         }
      }
   }
   CHECK(t.bad == 0, "%s y=%u: %u fetches were not constant or past the block",
         plane == 0 ? "luma" : "chroma", y, t.bad);
   CHECK(notconst == 0, "%s y=%u: %u outputs did not fold to constants",
         plane == 0 ? "luma" : "chroma", y, notconst);
   CHECK(mismatch == 0, "%s y=%u: %u outputs differ from nativeSample",
         plane == 0 ? "luma" : "chroma", y, mismatch);
   ralloc_free(b.shader);
}

static void
check_arithmetic(const nir_shader_compiler_options *options)
{
   for (uint32_t i = 0; i < FAKE_FRAME_SIZE; i++)
      fake_block[i] = (uint8_t)(i & 0xFFu);

   /* 亮度全部 144 行、色度全部 72 行逐像素与 nativeSample 比较。 */
   for (uint32_t y = 0; y < FAKE_HEIGHT; y++)
      check_row(options, 0, y);
   for (uint32_t y = 0; y < FAKE_HEIGHT / 2u; y++)
      check_row(options, 1, y);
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
 * 定可推入常量的 UBO，资源下标降低，晚期纹理降低（texel buffer 的 txf 在这一步
 * 换成按描述符的内存读），后端编译。只对顶点阶段起作用的几步（视口号、层号夹取）
 * 不走；键为 0 时不走的几步（片元颜色、双源混合、点精灵、裁剪面、线平滑、强制
 * 采样覆盖）也不走。 */
static void
check_one_variant(const nir_shader_compiler_options *options, unsigned plane)
{
   nir_shader *nir = native_nir_build_fs(options, plane);
   CHECK(nir != NULL, "plane=%u builder NULL", plane);
   if (!nir)
      return;
   nir_validate_shader(nir, "d3d10umd video native host test");
   CHECK(BITSET_TEST(nir->info.textures_used, 0),
         "plane=%u texture 0 not marked", plane);

   /* 建状态 */
   pan_preprocess_nir(nir, TEST_GPU_ID);
   pan_nir_lower_texture_early(nir, TEST_GPU_ID);
   /* 直接调用而不经 NIR_PASS：这个宏在本编译器上对它内部的局部变量报未使用告警。
    * 校验在后面单独做。 */
   (void)nir_lower_io(nir, nir_var_shader_in | nir_var_shader_out, type_size,
                      nir_lower_io_use_interpolated_input_intrinsics);
   nir_validate_shader(nir, "d3d10umd video native host test: after nir_lower_io");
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
         "plane=%u first_ubo_is_default_ubo is false (panfrost_shader_compile "
         "asserts it and aborts the process)", plane);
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
   nir_validate_shader(s, "d3d10umd video native host test: before the backend");

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof info);
   pan_shader_compile(s, &inputs, &binary, &info);
   CHECK(binary.size != 0, "plane=%u produced no code", plane);
   /* 驱动编完核 assert(req_local_mem >= wls_size)，片元着色器的 req_local_mem 是 0。 */
   CHECK(info.wls_size == 0, "plane=%u wls_size=%u", plane, info.wls_size);

   /* 源常量被推入 FAU：亮度变体只用 Pitch（0 号 UBO 字 0），色度变体用
    * Pitch 与 ChromaOffset（字 0 与字 1）；没用的那个常量的读已被死代码消除，
    * 推送里没有。片元着色器的推送里另有系统值 UBO 的混合常量四字
    * （pan_nir_lower_sysvals 为混合常量保留 1 号 UBO 的字 0），不计。 */
   unsigned pitch_word = UINT_MAX, chroma_word = UINT_MAX;
   for (unsigned i = 0; i < info.push.count; i++) {
      if (info.push.words[i].ubo == 0 && info.push.words[i].offset == 0)
         pitch_word = i;
      if (info.push.words[i].ubo == 0 && info.push.words[i].offset == 4)
         chroma_word = i;
   }
   CHECK(pitch_word != UINT_MAX,
         "plane=%u push word for UBO0 Pitch missing (count=%u)", plane,
         info.push.count);
   if (plane == 0)
      CHECK(chroma_word == UINT_MAX,
            "plane=0 has a push word for UBO0 ChromaOffset it never reads "
            "(count=%u)", info.push.count);
   else
      CHECK(chroma_word != UINT_MAX && chroma_word != pitch_word,
            "plane=1 push word for UBO0 ChromaOffset missing (count=%u)",
            info.push.count);

   printf("VideoNativeNir_test: plane=%u code=%u B textures=%u sysvals=%u "
          "push=%u\n", plane, (unsigned)binary.size, info.texture_count,
          sysvals.sysval_count, info.push.count);
   util_dynarray_fini(&binary);
   ralloc_free(s);
}

static void
check_variants(const nir_shader_compiler_options *options)
{
   for (unsigned plane = 0; plane <= 1; plane++)
      check_one_variant(options, plane);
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
      fprintf(stderr, "VideoNativeNir_test: %u of %u check(s) failed\n", g_failures,
              g_checks);
      return 1;
   }
   printf("VideoNativeNir_test: OK (%u checks)\n", g_checks);
   return 0;
}
