/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoB10Nir.h --
 *    10 位输出转换片元着色器的 NIR（只用 nir_builder 与标准头）。
 *
 *    目标像素 (x, y) 的第 c 个分量取紧凑区第 y 行的第 x × samples_per_pixel + c
 *    个样本（亮度每像素 1 个，色度每像素 Cb、Cr 2 个）。取法与 VideoB10State.h
 *    的 b10Sample 逐位相同：
 *      10 位：bit = 10 × s，读第 bit >> 3 与 (bit >> 3) + 1 两个字节拼成 16 位，
 *             右移 bit & 7、取低 10 位，左移 6 位；
 *      8 位（紧凑区按 NV12 写）：读第 s 个字节，左移 8 位。
 *    全程是 32 位无符号整数运算，源按 R8_UINT 取（txf，不过滤、不归一化），目标
 *    按 R16_UINT / R16G16_UINT 写，结果不经过浮点。
 *
 *    取字节的一步做成回调：驱动里是 txf（VideoCore.cpp 的 B10CreateFs），单测里换成按常量
 *    下标查表的立即数，再靠 nir_builder 的常量折叠把整段算成常量，与 b10Sample
 *    逐个比较（VideoB10Nir_test.c）。片元坐标取 load_pixel_coord（整数像素坐标），
 *    不取 load_frag_coord 再截断：后者带半个像素的中心偏移，经浮点换算。
 * 文档：VID-D11V-B10
 */
#pragma once

#include "compiler/nir/nir_builder.h"

/* 取源第 y 行第 x 个字节，返回 32 位无符号整数。 */
typedef nir_def *(*b10_nir_fetch_fn)(nir_builder *b, nir_def *x, nir_def *y,
                                     void *data);

/* 第 y 行第 s 个样本的 P010 样值（16 位值放在 32 位里）。 */
static inline nir_def *
b10_nir_sample(nir_builder *b, nir_def *s, nir_def *y, unsigned src_bits,
               b10_nir_fetch_fn fetch, void *data)
{
   if (src_bits == 8)
      return nir_ishl_imm(b, fetch(b, s, y, data), 8);

   nir_def *bit = nir_imul_imm(b, s, 10);
   nir_def *byte = nir_ushr_imm(b, bit, 3);
   nir_def *lo = fetch(b, byte, y, data);
   nir_def *hi = fetch(b, nir_iadd_imm(b, byte, 1), y, data);
   nir_def *two = nir_ior(b, lo, nir_ishl_imm(b, hi, 8));
   nir_def *v = nir_iand_imm(b, nir_ushr(b, two, nir_iand_imm(b, bit, 7)),
                             0x3FF);
   return nir_ishl_imm(b, v, 6);
}

/* 目标像素 x 的四个输出分量（未用的分量为 0）。 */
static inline nir_def *
b10_nir_pixel(nir_builder *b, nir_def *x, nir_def *y,
              unsigned samples_per_pixel, unsigned src_bits,
              b10_nir_fetch_fn fetch, void *data)
{
   nir_def *zero = nir_imm_int(b, 0);
   nir_def *comp[4] = { zero, zero, zero, zero };
   for (unsigned c = 0; c < samples_per_pixel; c++) {
      nir_def *s = nir_iadd_imm(b, nir_imul_imm(b, x, samples_per_pixel), c);
      comp[c] = b10_nir_sample(b, s, y, src_bits, fetch, data);
   }
   return nir_vec(b, comp, 4);
}

/* 驱动的取字节：R8_UINT 源视图的 txf。视图只含一层，数组纹理的层坐标 0 就是
 * 这一层。data 非空表示源是二维数组。 */
static inline nir_def *
b10_nir_fetch_txf(nir_builder *b, nir_def *x, nir_def *y, void *data)
{
   const bool is_array = data != NULL;
   nir_def *coord = is_array ? nir_vec3(b, x, y, nir_imm_int(b, 0))
                             : nir_vec2(b, x, y);
   nir_def *texel = nir_txf(b, coord, .texture_index = 0,
                            .dim = GLSL_SAMPLER_DIM_2D, .is_array = is_array,
                            .dest_type = nir_type_uint32);
   return nir_channel(b, texel, 0);
}

/* 整个片元着色器。输出变量是 uvec4、位置 FRAG_RESULT_DATA0；纹理按下标 0 直接
 * 引用，不建采样器变量（写法同 panfrost 自己的帧缓冲预载着色器）。 */
static inline nir_shader *
b10_nir_build_fs(const nir_shader_compiler_options *options,
                 unsigned samples_per_pixel, unsigned src_bits, bool is_array)
{
   static int array_tag;
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, options, "d3d10umd video p010 %s %u-bit%s",
      samples_per_pixel == 1 ? "luma" : "chroma", src_bits,
      is_array ? " array" : "");

   nir_variable *out = nir_variable_create(
      b.shader, nir_var_shader_out, glsl_vector_type(GLSL_TYPE_UINT, 4), "p010");
   out->data.location = FRAG_RESULT_DATA0;
   out->data.driver_location = 0;
   b.shader->num_outputs = 1;

   nir_def *pixel = nir_load_pixel_coord(&b);
   nir_def *x = nir_u2u32(&b, nir_channel(&b, pixel, 0));
   nir_def *y = nir_u2u32(&b, nir_channel(&b, pixel, 1));
   nir_store_var(&b, out,
                 b10_nir_pixel(&b, x, y, samples_per_pixel, src_bits,
                               b10_nir_fetch_txf,
                               is_array ? (void *)&array_tag : NULL),
                 0xF);

   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   /* 收集信息不按下标记纹理，这里记上，驱动按它给纹理与采样器描述符表定长。 */
   BITSET_SET(b.shader->info.textures_used, 0);
   BITSET_SET(b.shader->info.textures_used_by_txf, 0);
   BITSET_SET(b.shader->info.samplers_used, 0);
   /* gallium 驱动收到的 NIR 按 GL 的约定把 0 号 UBO 当缺省 uniform 块：TGSI 来的
    * 着色器经 tgsi_to_nir 末尾的 nir_lower_uniforms_to_ubo 置这一位，panfrost 的
    * panfrost_shader_compile 在选可推入常量的 UBO 之前断言它为真（不为真时进程
    * abort）。本着色器不读 UBO，置位只声明这条约定，生成的机器码不变。 */
   b.shader->info.first_ubo_is_default_ubo = true;
   return b.shader;
}
