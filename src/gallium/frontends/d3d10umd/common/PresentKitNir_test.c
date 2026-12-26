/*
 * PresentKitNir_test.c -- 交帧拷贝程序的主机 NIR 与后端编译单测。
 * 变体先过 nir_validate_shader，再核对各自实际读取的偏移与范围（六个基础字，转换
 * 变体另读 32～48 的五个字），最后用开发板 Mali-G610 的 gpu_id 编译。注册在
 * gallium/frontends/d3d10umd/hosttest/meson.build。第三个变体做 10 位缩 8 位。
 *
 * SPDX-License-Identifier: MIT
 * 文档：D3D-PRES-BLT
 */

#include "present_kit/pan_present_kit_nir.h"

#include <stdio.h>

#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
#include "panfrost/model/pan_model.h"
#include "util/macros.h"
#include "util/ralloc.h"
#include "util/u_dynarray.h"

/* 开发板实际 GPU ID（开发板实测）。 */
#define TEST_GPU_ID 0xa8670005u

static unsigned g_failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);      \
         fprintf(stderr, __VA_ARGS__);                                         \
         fprintf(stderr, "\n");                                                \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 每个变体实际读取的 UBO 字：前六个是基础字（开发板六条校验错误原样取的偏移，
 * 开发板实测）；转换变体
 * 另读 GroupCountX/Y/Z、GroupSize 与偏移 48 的目的字节序——中间
 * 32～44 四个字也要读：FAU 从参数块地址起整块载入，编译器只推读过的字，
 * 留空档会把偏移 48 映到错的 FAU 槽上。 */
static void
check_ubo_loads(nir_shader *shader, unsigned variant)
{
   static const unsigned base_offsets[] = {0, 8, 16, 20, 24, 28};
   static const unsigned base_sizes[] = {8, 8, 4, 4, 4, 4};
   static const unsigned conv_extra[] = {32, 36, 40, 44, 48};
   /* 转换变体的读取表 = 基础六字 + 转换五字（顺序即生成顺序） */
   unsigned all_offsets[11];
   unsigned all_sizes[11];
   const unsigned *offsets = base_offsets;
   const unsigned *sizes = base_sizes;
   unsigned count = ARRAY_SIZE(base_offsets);
   unsigned index = 0;
   const char *name = variant == PRESENT_KIT_VARIANT_SWAP_RB ? "swap"
                    : variant == PRESENT_KIT_VARIANT_CONV10 ? "conv10"
                                                             : "straight";

   if (variant == PRESENT_KIT_VARIANT_CONV10) {
      for (unsigned i = 0; i < 6; i++) {
         all_offsets[i] = base_offsets[i];
         all_sizes[i] = base_sizes[i];
      }
      for (unsigned i = 0; i < 5; i++) {
         all_offsets[6 + i] = conv_extra[i];
         all_sizes[6 + i] = 4;
      }
      offsets = all_offsets;
      sizes = all_sizes;
      count = 11;
   }

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *load = nir_instr_as_intrinsic(instr);
            if (load->intrinsic != nir_intrinsic_load_ubo)
               continue;

            CHECK(index < count, "%s has an extra UBO load", name);
            if (index >= count)
               continue;

            CHECK(nir_src_is_const(load->src[0]) &&
                  nir_src_as_uint(load->src[0]) == 0,
                  "%s load %u does not use UBO 0", name, index);
            CHECK(nir_src_is_const(load->src[1]) &&
                  nir_src_as_uint(load->src[1]) == offsets[index],
                  "%s load %u has the wrong offset", name, index);
            CHECK(nir_intrinsic_range_base(load) == offsets[index] &&
                  nir_intrinsic_range(load) == sizes[index],
                  "%s load %u range is [%u, %u], expected [%u, %u]", name,
                  index, nir_intrinsic_range_base(load),
                  nir_intrinsic_range_base(load) + nir_intrinsic_range(load),
                  offsets[index], offsets[index] + sizes[index]);
            ++index;
         }
      }
   }
   CHECK(index == count, "%s has %u UBO loads, expected %u",
         name, index, count);
}

/* 这一个变体要求推入常量盖到的字节数（口径同 pan_present_kit.c 的
 * kit_push_needed_bytes）：转换变体读到偏移 48，要盖满 52 字节。 */
static unsigned
test_push_needed_bytes(unsigned variant)
{
   return variant == PRESENT_KIT_VARIANT_CONV10 ? PRESENT_KIT_ORDER_OFFSET + 4u
                                                : PRESENT_KIT_PARAM_BYTES / 2u;
}

static void
compile_on_board_gpu(nir_shader *nir, unsigned variant)
{
   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .robust_descriptors = true,
      .pushable_ubos = BITFIELD_BIT(0),
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   nir_shader *s = nir_shader_clone(NULL, nir);
   const char *name = variant == PRESENT_KIT_VARIANT_SWAP_RB ? "swap"
                    : variant == PRESENT_KIT_VARIANT_CONV10 ? "conv10"
                                                             : "straight";

   CHECK(s != NULL, "%s clone returned NULL", name);
   if (!s)
      return;

   /* 此程序没有 Gallium sysval；UBO 0 的资源句柄也是 0，两个 Gallium 下标降低
    * 对它都不改写。其余步骤与 pan_present_kit.c 的 kit_compile 保持一致。 */
   pan_preprocess_nir(s, TEST_GPU_ID);
   pan_nir_lower_texture_early(s, TEST_GPU_ID);
   pan_postprocess_nir(s, TEST_GPU_ID);
   pan_nir_lower_texture_late(s, TEST_GPU_ID);

   CHECK(s->info.first_ubo_is_default_ubo,
         "%s lost first_ubo_is_default_ubo", name);
   pan_shader_compile(s, &inputs, &binary, &info);

   CHECK(binary.size != 0, "%s produced no GPU code", name);
   CHECK(info.push.count * 4u >= test_push_needed_bytes(variant),
         "%s pushed %u bytes, expected at least %u", name,
         info.push.count * 4u, test_push_needed_bytes(variant));
   CHECK(info.tls_size == 0 && info.wls_size == 0,
         "%s requires tls=%u wls=%u", name, info.tls_size, info.wls_size);
   printf("PresentKitNir_test: variant=%s gpu_id=0x%08x code=%u B push=%u B\n",
          name, TEST_GPU_ID, (unsigned)binary.size, info.push.count * 4u);

   util_dynarray_fini(&binary);
   ralloc_free(s);
}

int
main(void)
{
   const nir_shader_compiler_options *options =
      pan_get_nir_shader_compiler_options(pan_arch(TEST_GPU_ID));

   CHECK(pan_arch(TEST_GPU_ID) == 10, "board GPU is not Valhall v10");
   CHECK(options != NULL, "panfrost returned no compiler options");
   if (!options)
      return 1;

   for (unsigned i = 0; i < 3; ++i) {
      const char *variant = i == PRESENT_KIT_VARIANT_SWAP_RB ? "swap"
                          : i == PRESENT_KIT_VARIANT_CONV10 ? "conv10"
                                                            : "straight";
      nir_shader *nir = PresentKitBuildNir(NULL, options, i);

      CHECK(nir != NULL, "%s builder returned NULL", variant);
      if (!nir)
         continue;

      nir_validate_shader(nir, "S13-35 host present copy program");
      CHECK(nir->info.workgroup_size[0] == PRESENT_KIT_GROUP_SIZE &&
            nir->info.workgroup_size[1] == 1 &&
            nir->info.workgroup_size[2] == 1,
            "%s has the wrong workgroup size", variant);
      check_ubo_loads(nir, i);
      compile_on_board_gpu(nir, i);
      ralloc_free(nir);
   }

   if (g_failures) {
      fprintf(stderr, "PresentKitNir_test: %u check(s) failed\n", g_failures);
      return 1;
   }

   printf("PresentKitNir_test: OK (3 variants validated and compiled)\n");
   return 0;
}
