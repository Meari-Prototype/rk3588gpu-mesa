/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoNativeNir.h --
 *    旧格式原生布局拷贝片元着色器的 NIR（只用 nir_builder 与标准头）。
 *
 *    目标像素 (x, y) 的第 c 个分量取原生块从线性下标开始的第 c 个字节：
 *      亮度（plane 0）：下标 y × Pitch + x，每像素 1 字节；
 *      色度（plane 1）：下标 ChromaOffset + y × Pitch + 2x，每像素 Cb、Cr
 *      相邻的 2 字节。
 *    取法与 VideoNativeState.h 的 nativeByteIndex、nativeSample 逐字节相同：
 *    源按 R8_UINT 的 texel buffer 取（txf，不过滤、不归一化），目标按
 *    R8_UINT / R8G8_UINT 写，全程 32 位无符号整数运算，不经过浮点。
 *
 *    Pitch 与 ChromaOffset 不是编进着色器的立即数：原生块按解码器尺寸算，
 *    尺寸一多编一份变体一个。两个常量从 0 号常量缓冲读（nir_load_ubo，
 *    块 0 的字节偏移 0 与 4，内容 {Pitch, ChromaOffset}）：panfrost 按 GL 的
 *    约定把 0 号 UBO 当缺省 uniform 块，常数下标的 UBO0 读在编译期推入
 *    FAU 常量（pan_compile_inputs 的 pushable_ubos），不生成内存读。拷贝在
 *    应用的帧之间进行，常量缓冲的绑定落在 VideoPipeStateSave/Restore 之间
 *    （panfrost_wddm_video_state_save 存 PAN_SAVE_FRAGMENT_CONSTANT）。
 *
 *    取字节的一步做成回调：驱动里是对 texel buffer 的 txf
 *    （VideoCore.cpp 的建着色器处），单测里换成按常量下标查表的立即数；两个
 *    常量同样走回调，单测里换成立即数。靠 nir_builder 的常量折叠把整段算式
 *    折成常量，与 nativeSample 逐点比较（VideoNativeNir_test.c）。片元坐标取
 *    load_pixel_coord（整数像素坐标），不取 load_frag_coord 再截断：后者带
 *    半个像素的中心偏移，经浮点换算。
 * 文档：VID-D11V-LEGCY
 */
#pragma once

#include "compiler/nir/nir_builder.h"

/* 两个源常量：which 0 = Pitch、1 = ChromaOffset（32 位无符号）。 */
typedef nir_def *(*native_nir_const_fn)(nir_builder *b, unsigned which,
                                        void *data);

/* 取源第 index 个字节，返回 32 位无符号整数。 */
typedef nir_def *(*native_nir_fetch_fn)(nir_builder *b, nir_def *index,
                                        void *data);

/* 驱动的两个常量：0 号 UBO 的字节偏移 which × 4（内容 {Pitch, ChromaOffset}）。
 * range 是 NIR 对 load_ubo 的要求（range_base + range 圈定这条读的范围，校验
 * 不为 0）；4 字节读按 4 对齐（偏移是 4 的倍数）。 */
static inline nir_def *
native_nir_const_ubo(nir_builder *b, unsigned which, void *data)
{
   return nir_load_ubo(b, 1, 32, nir_imm_int(b, 0),
                       nir_imm_int(b, which * 4u),
                       .align_mul = 4u, .align_offset = 0u,
                       .range_base = which * 4u, .range = 4u);
}

/* 驱动的取字节：R8_UINT texel buffer 源视图的 txf。buffer 维的坐标是一个
 * 线性元素号（这里是一个字节），没有二维坐标与层号。 */
static inline nir_def *
native_nir_fetch_txf(nir_builder *b, nir_def *index, void *data)
{
   nir_def *texel = nir_txf(b, index, .texture_index = 0,
                            .dim = GLSL_SAMPLER_DIM_BUF,
                            .dest_type = nir_type_uint32);
   return nir_channel(b, texel, 0);
}

/* 目标像素 (x, y) 的第一个源字节下标（VideoNativeState.h 的
 * nativeByteIndex 同式）：亮度 y × Pitch + x；色度 ChromaOffset + y × Pitch
 * + 2x。plane 0 亮度、1 色度。 */
static inline nir_def *
native_nir_base(nir_builder *b, nir_def *x, nir_def *y, unsigned plane,
                native_nir_const_fn cfn, void *cdata)
{
   nir_def *row = nir_imul(b, y, cfn(b, 0, cdata));
   if (plane == 0)
      return nir_iadd(b, row, x);
   return nir_iadd(b, cfn(b, 1, cdata),
                   nir_iadd(b, row, nir_ishl_imm(b, x, 1)));
}

/* 目标像素 (x, y) 的四个输出分量（未用的分量为 0）：亮度第 0 分量是字节，
 * 色度第 0、1 分量是 Cb、Cr。 */
static inline nir_def *
native_nir_pixel(nir_builder *b, nir_def *x, nir_def *y, unsigned plane,
                 native_nir_const_fn cfn, void *cdata,
                 native_nir_fetch_fn fetch, void *fdata)
{
   nir_def *base = native_nir_base(b, x, y, plane, cfn, cdata);
   const unsigned spp = plane == 0 ? 1u : 2u;
   nir_def *comp[4] = { nir_imm_int(b, 0), nir_imm_int(b, 0),
                        nir_imm_int(b, 0), nir_imm_int(b, 0) };
   for (unsigned c = 0; c < spp; c++)
      comp[c] = fetch(b, nir_iadd_imm(b, base, (int)c), fdata);
   return nir_vec(b, comp, 4);
}

/* 整个片元着色器。plane 0 亮度、1 色度。输出变量是 uvec4、位置
 * FRAG_RESULT_DATA0；纹理按下标 0 直接引用，不建采样器变量（写法同
 * VideoB10Nir.h 与 panfrost 自己的帧缓冲预载着色器）。 */
static inline nir_shader *
native_nir_build_fs(const nir_shader_compiler_options *options, unsigned plane)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, options, "d3d10umd video native %s",
      plane == 0 ? "luma" : "chroma");

   nir_variable *out = nir_variable_create(
      b.shader, nir_var_shader_out, glsl_vector_type(GLSL_TYPE_UINT, 4),
      "native");
   out->data.location = FRAG_RESULT_DATA0;
   out->data.driver_location = 0;
   b.shader->num_outputs = 1;

   nir_def *pixel = nir_load_pixel_coord(&b);
   nir_def *x = nir_u2u32(&b, nir_channel(&b, pixel, 0));
   nir_def *y = nir_u2u32(&b, nir_channel(&b, pixel, 1));
   nir_store_var(&b, out,
                 native_nir_pixel(&b, x, y, plane, native_nir_const_ubo, NULL,
                                  native_nir_fetch_txf, NULL),
                 0xF);

   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   /* 收集信息不按下标记纹理，这里记上，驱动按它给纹理与采样器描述符表定长。 */
   BITSET_SET(b.shader->info.textures_used, 0);
   BITSET_SET(b.shader->info.textures_used_by_txf, 0);
   BITSET_SET(b.shader->info.samplers_used, 0);
   /* gallium 驱动收到的 NIR 按 GL 的约定把 0 号 UBO 当缺省 uniform 块：TGSI 来的
    * 着色器经 tgsi_to_nir 末尾的 nir_lower_uniforms_to_ubo 置这一位，panfrost 的
    * panfrost_shader_compile 在选可推入常量的 UBO 之前断言它为真（不为真时进程
    * abort）。本着的色器读 0 号 UBO 的 {Pitch, ChromaOffset}，置位声明这条约定。 */
   b.shader->info.first_ubo_is_default_ubo = true;
   return b.shader;
}
