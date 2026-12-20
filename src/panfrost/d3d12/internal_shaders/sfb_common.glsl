/*
 * Copyright 2016-2024 the vkd3d-proton project authors (see the file AUTHORS for a
 * complete list)
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * 移植自 vkd3d-proton（提交 8293130ebe37）的 libs/vkd3d/shaders/
 * sampler_feedback_encode.h 与 sampler_feedback_decode.h（编码、解码与
 * MipRegionUsed 的函数、推常量块）。原文件没有文件头，第一行版权照
 * vkd3d-proton 的 COPYING 原样抄录；许可全文见 vkd3d-proton 的 LICENSE。
 * 2026 年 Meari 的改动：两份头文件合成一份、函数名加 sfb_ 前缀；绑定改成两张
 * 无格式存储图像的数组，取四邻由 textureGather 改成 imageLoad 加边缘钳位；推常量
 * 块加缓冲设备地址（GL_EXT_buffer_reference）与反馈图的填充尺寸。
 */

/* 采样器反馈图转码六份计算着色器的公共部分（模块文档
 * rk3588gpu-win/docs/d3d12/advanced/sampler-feedback/）。
 *
 * 反馈图在驱动里是一张私有的 R32G32_UINT 图像，每个纹素 64 位：第 L 级 mip 占
 * 第 4L～4L+3 位，依次是自身、右邻、下邻、对角；最高 4 位是编码进来的最小 mip
 * 加 1，没有请求时为 0（解码成 0xFF）。编码、解码与 MipRegionUsed 的位定义照
 * vkd3d-proton 的 sampler_feedback_encode.h 与 sampler_feedback_decode.h，六份
 * 着色器与它们逐行对照。
 *
 * 绑定：第 0 套 0 号绑定是一个存放两张存储视图的数组，下标 0 是转码的源、
 * 下标 1 是目的。两端都是二维数组存储视图（反馈图、R8_UINT 的解码图），格式由
 * 视图定，本文件不写格式限定符：内部逻辑设备启用了
 * shaderStorageImageReadWithoutFormat 与 shaderStorageImageWriteWithoutFormat。
 * 源或目的只给缓冲的一端按缓冲设备地址读写（GL_EXT_buffer_reference）：一个纹素
 * 一个字节，行宽是 resolution.x、行与行紧密排列，整趟覆盖 width × height 字节。
 * 缓冲一端与图像一端不会被同时用到同一侧。
 *
 * 推常量块两套：编码一趟的字段照 vkd3d-proton 的 encode 参数并另加源缓冲地址，
 * 解码一趟的照 decode 参数并另加目的缓冲地址与填充尺寸。两块与
 * d3d12_internal_shader.h 的两个结构体逐字段一致，由单测
 * d3d12_internal_shader_test.c 对照生成码流的成员偏移核对。
 *
 * 本文件不直接参与构建：由 internal_shaders/gen_internal_spirv.py 经
 *
 * 文档：D12-ADV-SFB
 * glslangValidator 编成 SPIR-V。 */

#ifndef SFB_COMMON_GLSL
#define SFB_COMMON_GLSL

#extension GL_EXT_buffer_reference : require

/* 缓冲一端的元素是 8 位无符号整数：8 位整数类型要这条扩展（容器的成员与读写都
 * 用它）。 */
#extension GL_EXT_shader_explicit_arithmetic_types_int8 : require

/* 图像变量不写格式限定符：格式由视图定（同一数组里放 R32G32_UINT 的反馈图与
 * R8_UINT 的解码图），读与写都靠内部逻辑设备启用的两项 without-format 特性。
 * GLSL 一侧的读取另要这条扩展。 */
#extension GL_EXT_shader_image_load_formatted : require

/* 组 8×8 个调用：一个调用转码一个纹素（解码一趟与编码一趟的 MipRegionUsed
 * 每级各派发一次）。组数由派发助手按解码宽高算，层数作为 z 维（每层一个组）。
 */
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform uimage2DArray SfbImages[2];

/* 缓冲一端按字节寻址：第 i 行第 j 个纹素是 bytes[i * resolution.x + j]。D3D12 的
 * 缓冲转码资源按字节计（一个解码纹素一个字节，vkd3d-proton 用 R8_UINT 的纹素缓
 * 冲视图），因此元素的步长是 1，不是 32 位字。 */
layout(buffer_reference_align = 1, std430, buffer_reference) buffer SfbBytes
{
   uint8_t bytes[];
};

#ifdef SFB_ENCODE
/* 编码一趟的推常量块，与 d3d12_internal_shader.h 的
 * struct d3d12_internal_sfb_encode_push 逐字段一致（std430，成员偏移由该头的
 * 静态断言锁住）：
 *
 * - src_offset、dst_offset：解码坐标系的源矩形起点与反馈图像素坐标系的目
 *   的起点，按纹素计。
 * - resolution：本趟的宽高，按解码纹素计；一行缓冲的字数也是它。
 * - src_mip、dst_mip：编码的源 mip 与目的 mip；目的 mip 决定写入的 4 位。
 *   源 mip 由调用方建视图时选定（存储视图只覆盖一级），本趟不读它。
 * - src_bytes：源为缓冲时的 GPU 地址，一个纹素一个字节；源为图像时为零。 */
layout(push_constant) uniform Registers
{
   ivec2 src_offset;
   ivec2 dst_offset;
   ivec2 resolution;
   int src_mip;
   int dst_mip;
   SfbBytes src_bytes;
};
#else
/* 解码一趟的推常量块，与 d3d12_internal_shader.h 的
 * struct d3d12_internal_sfb_decode_push 逐字段一致：
 *
 * - src_offset、dst_offset、resolution：与编码一趟同义，尺寸是解码后的宽高。
 * - paired_resolution：配对纹理（编码前的原纹理）的宽高；解码按它把 0 级的
 *   足迹扩到更粗的 mip。
 * - inv_paired_resolution、inv_feedback_resolution：前者的倒数与填充尺寸
 *   （反馈图像的宽高）的倒数，照 vkd3d-proton 的取四邻算式。
 * - feedback_resolution：反馈图像的填充宽高，取四邻时钳位用。
 * - mip_levels、mip_level：配对纹理的 mip 数与这一趟解码的 mip 级
 *   （MipRegionUsed 用 mip_level，MinMip 只用 mip_levels 作扫描上界）。
 * - dst_bytes：目的为缓冲时的 GPU 地址，一个纹素一个字节；目的为图像时为零。 */
layout(push_constant) uniform Registers
{
   ivec2 src_offset;
   ivec2 dst_offset;
   ivec2 resolution;
   ivec2 paired_resolution;
   vec2 inv_paired_resolution;
   vec2 inv_feedback_resolution;
   ivec2 feedback_resolution;
   int mip_levels;
   int mip_level;
   SfbBytes dst_bytes;
};
#endif

#ifdef SFB_ENCODE

/* 编码 MinMip：写一个纹素的最小 mip。大于 14 的值换成没有请求（0xFF），
 * 有请求时把 mip 加 1 放进最高 4 位，其余位为 0。目的坐标为 coord + dst_offset。 */
void
sfb_encode_min_mip(ivec2 coord, int layer, uint value)
{
   uvec2 encoded;

   if (value > 14u)
      value = 0xffu;
   encoded = uvec2(0u, value == 0xffu ? 0u : ((value + 1u) << 28));
   imageStore(SfbImages[1], ivec3(coord + dst_offset, layer), encoded.xyxy);
}

/* 按位清、置 value 的第 bit 位（0～63，低 32 位在 x）。 */
void
sfb_clear_bit(inout uvec2 value, int bit)
{
   if (bit >= 32)
      value.y &= ~(1u << (bit - 32));
   else
      value.x &= ~(1u << bit);
}

void
sfb_set_bit(inout uvec2 value, int bit)
{
   if (bit >= 32)
      value.y |= 1u << (bit - 32);
   else
      value.x |= 1u << bit;
}

/* 编码 MipRegionUsed 的第 dst_mip 级：一次派发编一级。先按 accessed 置或清
 * 自身的 4 位，再清掉邻居位——编码之后只留自身位。四个邻点按 vkd3d-proton 的
 * 同一组条件处理：本纹素的右、下、对角邻位在 coord + 1 仍在 resolution 内时清
 * 掉；左、上、左上的邻位在 coord 与 dst_offset 都大于 0 时清掉。 */
void
sfb_encode_mip_used(ivec2 coord, int layer, bool accessed)
{
   ivec3 at = ivec3(coord + dst_offset, layer);
   uvec2 value = imageLoad(SfbImages[1], at).xy;
   int bit_offset = dst_mip * 4;

   if (accessed)
      sfb_set_bit(value, bit_offset);
   else
      sfb_clear_bit(value, bit_offset);

   if (coord.x + 1 < resolution.x)
      sfb_clear_bit(value, bit_offset + 1);
   if (coord.y + 1 < resolution.y)
      sfb_clear_bit(value, bit_offset + 2);
   if (all(lessThan(coord + 1, resolution)))
      sfb_clear_bit(value, bit_offset + 3);
   imageStore(SfbImages[1], at, value.xyxy);

   if (coord.x > 0 && dst_offset.x > 0) {
      value = imageLoad(SfbImages[1], ivec3(coord + dst_offset - ivec2(1, 0), layer)).xy;
      sfb_clear_bit(value, bit_offset + 1);
      imageStore(SfbImages[1], ivec3(coord + dst_offset - ivec2(1, 0), layer), value.xyxy);
   }

   if (coord.y > 0 && dst_offset.y > 0) {
      value = imageLoad(SfbImages[1], ivec3(coord + dst_offset - ivec2(0, 1), layer)).xy;
      sfb_clear_bit(value, bit_offset + 2);
      imageStore(SfbImages[1], ivec3(coord + dst_offset - ivec2(0, 1), layer), value.xyxy);
   }

   /* 左上邻点：coord 与 dst_offset 的四个分量都大于 0 时才有左上方邻位。 */
   if (all(greaterThan(uvec4(coord, dst_offset), uvec4(0))) ) {
      value = imageLoad(SfbImages[1], ivec3(coord + dst_offset - ivec2(1), layer)).xy;
      sfb_clear_bit(value, bit_offset + 3);
      imageStore(SfbImages[1], ivec3(coord + dst_offset - ivec2(1), layer), value.xyxy);
   }
}

#else

/* 取四邻的一个纹素在第 mip 级的 4 位：第 8 级起取 64 位纹素的 .y 分量，mip
 * 再减 8。坐标钳到 [0, 填充宽高 - 1]（与 vkd3d-proton 的 textureGather 在边
 * 缘的钳位相同），负坐标取 0、越界取宽高减 1。 */
uint
sfb_texel_bits(ivec2 coord, int word_index, int shift, int layer)
{
   ivec2 limit = max(feedback_resolution - ivec2(1), ivec2(0));
   ivec2 clamped = clamp(coord, ivec2(0), limit);
   uvec4 texel = imageLoad(SfbImages[0], ivec3(clamped, layer));
   uint word = word_index == 0 ? texel.x : texel.y;

   return bitfieldExtract(word, shift, 4);
}

/* 从填充图像里按解码坐标取四邻，与 HORIZ、SELF、VERT、DIAG 四位相与：
 * 目标是右下角纹素 (x, y)，四个分量依次是 (x-1, y)、(x, y)、(x, y-1)、(x-1, y-1)。
 * 任一位是 1 即这一级被请求过。 */
bool
sfb_fetch_mip(vec2 coord, int mip, int layer)
{
   ivec2 base = ivec2(coord);
   int word_index = mip >> 3;
   int shift = (mip & 7) * 4;
   uint horiz = sfb_texel_bits(base + ivec2(-1, 0), word_index, shift, layer);
   uint self = sfb_texel_bits(base, word_index, shift, layer);
   uint vert = sfb_texel_bits(base + ivec2(0, -1), word_index, shift, layer);
   uint diag = sfb_texel_bits(base + ivec2(-1, -1), word_index, shift, layer);

   return ((horiz & 2u) | (self & 1u) | (vert & 4u) | (diag & 8u)) != 0u;
}

/* 解码 MinMip 的一个纹素，逐行照 vkd3d-proton 的 sampler_feedback_decode_min_mip：
 * 0 级被请求过就是 0；否则以最高 4 位的编码值作起点，最多扫到 mip_levels，
 * 每一级把 0 级的足迹按配对宽高缩到该级，在左上角（非 2 的幂时另加三个角）
 * 取四邻，第一个被请求过的级就是结果；都没有请求时是 0xFF。EPSILON 让取样
 * 落在角上但不正好压线。 */
int
sfb_decode_min_mip(ivec2 icoord, int layer)
{
   const float EPSILON = 1.0 / (256.0 * 256.0);
   vec2 top_left_coord = vec2(icoord) + EPSILON;
   vec2 bottom_right_coord = top_left_coord + (1.0 - 2.0 * EPSILON);
   vec2 top_left_normalized = top_left_coord * inv_paired_resolution;
   vec2 bottom_right_normalized = bottom_right_coord * inv_paired_resolution;
   int result;
   int scan_mip_levels;
   uint high_bits;

   if (sfb_fetch_mip(vec2(icoord), 0, layer))
      return 0;

   result = 0xff;
   high_bits = imageLoad(SfbImages[0], ivec3(icoord, layer)).y >> 28;
   if (high_bits > 0)
      result = int(high_bits - 1);

   scan_mip_levels = min(mip_levels, result);
   for (int i = 1; i < scan_mip_levels; i++) {
      vec2 mip_resolution = vec2(max(paired_resolution >> i, ivec2(1)));
      vec2 c0 = floor(mip_resolution * top_left_normalized);
      vec2 c1 = floor(mip_resolution * bottom_right_normalized);

      if (sfb_fetch_mip(c0, i, layer)) {
         result = i;
         break;
      }

      /* 非 2 的幂时一个 0 级足迹可能压住更粗一级的 3×3 个纹素：逐角再取。 */
      if (any(notEqual(c0, c1))) {
         if (sfb_fetch_mip(vec2(c1.x, c0.y), i, layer)) {
            result = i;
            break;
         }
         if (sfb_fetch_mip(vec2(c0.x, c1.y), i, layer)) {
            result = i;
            break;
         }
         if (sfb_fetch_mip(vec2(c1.x, c1.y), i, layer)) {
            result = i;
            break;
         }
      }
   }

   return result;
}

#endif

#endif /* SFB_COMMON_GLSL */
