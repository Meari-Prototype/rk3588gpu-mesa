/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲 UAV 清除规则的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_uav_clear_rules.h（header-only，只依赖描述符堆的视图参数
 * 与格式换算）。用例与模块文档 docs/d3d12/commands/uav-clear/design.md 逐条
 * 对应：
 *   1. 视图参数的核对：三种 UAV 视图各合法与不合法一次；SRV 与 CBV 不是
 *      UAV；原始视图的元素字节数须是 4；结构化视图的格式须是 UNKNOWN、步长
 *      非 0；类型化视图的格式、元素字节数与视图参数须一致，且格式须是未压缩
 *      的 RGBA 格式。
 *   2. 整数图案：原始按 R32_UINT 取第一个值，结构化把第一个值填满整个步长，
 *      类型化按格式逐分量截断。约 30 个类型化缓冲格式逐个核对字与字数（元素
 *      1、2 字节拼满一个字，4～16 字节按字节序拆字，所有字相同时收到一个）。
 *   3. 浮点图案：类型化按 util 的打包函数换算并钳到格式范围（UNORM、SNORM
 *      与半精度各一次）；原始与结构化以及纯整数格式写原因拒绝。
 *   4. 矩形到字节区间：Left、Right 是元素序号，Right 不含在内；越过元素个数
 *      按元素个数截断，Left 不小于元素个数或 Right 不大于 Left 时区间为空，
 *      负值写原因拒绝；首元素不参与换算（区间相对视图起点）。
 *   5. 计划：图案一个字、区间按 4 字节对齐且长度放得进 32 位时走填充；其余
 *      走内部计算着色器，写出首字序号、字数、相位与首尾保留字节；区间为空
 *      时路径为 EMPTY；字数放不进 32 位与偏移加长度溢出各写原因拒绝。
 *   6. 矩形数组的参数核对：个数为 0 时指针可以为空，个数非 0 时指针不能为空。
 *   7. 纹理视图的清除值：整数清除按格式逐分量截断并解码（R32_UINT、R8G8B8A8
 *      的 UNORM 与 SNORM、R16G16_SINT、R16_FLOAT 各一次）；浮点清除原样交四
 *      个值；纯整数格式的浮点清除、11 位浮点、不是纹理视图、无类型与块压缩
 *      格式各写原因拒绝。
 *
 * 输入说明：限制：开发板尚无 UAV 清除的实收参数，视图参数按描述符堆写入的
 * 三种 UAV 视图原样输入（类别、格式、标志、元素字节数、首元素、元素个数）；
 * 不支持的组合取 DXGI 的未定格式（UNKNOWN、R32_TYPELESS）与压缩格式
 * （BC1_UNORM）。矩形取 0、1、2 个与越过两侧的取值。
 * 文档：D12-CMD-UCLR
 */

#include "d3d12_adapter.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_descriptor_heap_rules.h"
#include "d3d12_uav_clear_rules.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 视图参数按描述符堆写入的内容给出：格式、类别、标志、元素字节数、首元素与
 * 元素个数。标志只有原始视图是 RAW（1）。 */
static struct d3d12_descriptor_view
make_view(unsigned kind, unsigned format, unsigned element_bytes,
          uint32_t first_element, uint32_t element_count)
{
   struct d3d12_descriptor_view view;

   memset(&view, 0, sizeof(view));
   view.format = format;
   view.kind = (uint8_t)kind;
   view.flags = kind == D3D12_DESCRIPTOR_VIEW_UAV_RAW ? 1u : 0u;
   view.element_bytes = (uint16_t)element_bytes;
   view.first_element = first_element;
   view.element_count = element_count;
   return view;
}

static void
expect_uint_element(const struct d3d12_descriptor_view *view,
                    const uint32_t values[4], const uint32_t *words,
                    uint32_t word_count, uint32_t element_bytes)
{
   struct d3d12_uav_clear_element element;
   struct d3d12_uav_clear_rules_error err;
   uint32_t i;

   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_element_uint(view, values, &element, &err) == 1);
   CHECK(err.reason[0] == '\0');
   CHECK(element.word_count == word_count);
   CHECK(element.element_bytes == element_bytes);
   for (i = 0; i < word_count; i++) {
      if (element.words[i] != words[i])
         fprintf(stderr, "uint word %u: expected 0x%08x actual 0x%08x\n", i,
                 words[i], element.words[i]);
      CHECK(element.words[i] == words[i]);
   }
}

static void
expect_float_element(const struct d3d12_descriptor_view *view,
                     const float values[4], const uint32_t *words,
                     uint32_t word_count, uint32_t element_bytes)
{
   struct d3d12_uav_clear_element element;
   struct d3d12_uav_clear_rules_error err;
   uint32_t i;

   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_element_float(view, values, &element, &err) == 1);
   CHECK(err.reason[0] == '\0');
   CHECK(element.word_count == word_count);
   CHECK(element.element_bytes == element_bytes);
   for (i = 0; i < word_count; i++) {
      if (element.words[i] != words[i])
         fprintf(stderr, "float word %u: expected 0x%08x actual 0x%08x\n", i,
                 words[i], element.words[i]);
      CHECK(element.words[i] == words[i]);
   }
}

static void
expect_reject_uint(const struct d3d12_descriptor_view *view,
                   const uint32_t values[4], int line)
{
   struct d3d12_uav_clear_element element;
   struct d3d12_uav_clear_rules_error err;

   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_element_uint(view, values, &element, &err) == 0);
   CHECK(err.hr == E_INVALIDARG);
   CHECK(err.reason[0] != '\0');
   fprintf(stderr, "reject at %d: %s\n", line, err.reason);
}

static void
expect_reject_float(const struct d3d12_descriptor_view *view,
                    const float values[4], int line)
{
   struct d3d12_uav_clear_element element;
   struct d3d12_uav_clear_rules_error err;

   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_element_float(view, values, &element, &err) == 0);
   CHECK(err.hr == E_INVALIDARG);
   CHECK(err.reason[0] != '\0');
   fprintf(stderr, "reject at %d: %s\n", line, err.reason);
}

static void
expect_plan(const struct d3d12_uav_clear_plan *plan, unsigned path,
            uint64_t offset, uint64_t size, unsigned head, unsigned tail)
{
   CHECK(plan->path == (enum d3d12_uav_clear_path)path);
   CHECK(plan->offset == offset);
   CHECK(plan->size == size);
   if (path == D3D12_UAV_CLEAR_PATH_EMPTY)
      return;
   CHECK(plan->head_bytes == head);
   CHECK(plan->tail_bytes == tail);
}

/* 组 1：视图参数的核对。 */
static void
case_view_check(void)
{
   struct d3d12_descriptor_view view;
   struct d3d12_uav_clear_rules_error err;

   CHECK(d3d12_uav_clear_view_check(NULL, NULL) == 0);

   /* 不是 UAV 的类别。SRV_TYPED 与 CBV 各一次，其余四种类别逐个。 */
   {
      const unsigned kinds[] = {
         D3D12_DESCRIPTOR_VIEW_NONE,
         D3D12_DESCRIPTOR_VIEW_CBV,
         D3D12_DESCRIPTOR_VIEW_SRV_RAW,
         D3D12_DESCRIPTOR_VIEW_SRV_STRUCTURED,
         D3D12_DESCRIPTOR_VIEW_SRV_TYPED,
      };
      unsigned i;

      for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
         view = make_view(kinds[i], (unsigned)DXGI_FORMAT_R32_UINT, 4, 0, 8);
         memset(&err, 0, sizeof(err));
         CHECK(d3d12_uav_clear_view_check(&view, &err) == 0);
         CHECK(err.reason[0] != '\0');
      }
   }

   /* 原始视图的元素字节数须是 4。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_RAW,
                    (unsigned)DXGI_FORMAT_R32_TYPELESS, 4, 0, 8);
   CHECK(d3d12_uav_clear_view_check(&view, NULL) == 1);
   view.element_bytes = 8;
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_view_check(&view, &err) == 0);
   CHECK(err.reason[0] != '\0');
   view.element_bytes = 0;
   CHECK(d3d12_uav_clear_view_check(&view, NULL) == 0);

   /* 结构化视图：格式须是 UNKNOWN，步长非 0。步长 4、8、12、16、2048
    * 都收（2048 是 D3D12 的结构化缓冲步长上限）。 */
   {
      const unsigned strides[] = { 4, 8, 12, 16, 2048 };
      unsigned i;

      for (i = 0; i < sizeof(strides) / sizeof(strides[0]); i++) {
         view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED,
                          (unsigned)DXGI_FORMAT_UNKNOWN, strides[i], 0, 8);
         CHECK(d3d12_uav_clear_view_check(&view, NULL) == 1);
      }
   }
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED,
                    (unsigned)DXGI_FORMAT_R32_UINT, 8, 0, 8);
   CHECK(d3d12_uav_clear_view_check(&view, NULL) == 0);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED,
                    (unsigned)DXGI_FORMAT_UNKNOWN, 0, 0, 8);
   CHECK(d3d12_uav_clear_view_check(&view, NULL) == 0);

   /* 类型化视图：格式、元素字节数与视图参数一致。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R32_UINT, 4, 0, 8);
   CHECK(d3d12_uav_clear_view_check(&view, NULL) == 1);
   view.element_bytes = 8;
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_view_check(&view, &err) == 0);
   CHECK(err.reason[0] != '\0');
   fprintf(stderr, "element bytes mismatch: %s\n", err.reason);

   /* 未定与表外格式：UNKNOWN、R32_TYPELESS、表外的 0x7FFFFFFF。 */
   {
      const unsigned formats[] = {
         (unsigned)DXGI_FORMAT_UNKNOWN,
         (unsigned)DXGI_FORMAT_R32_TYPELESS,
         0x7fffffffu,
      };
      unsigned i;

      for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
         view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED, formats[i], 4, 0, 8);
         CHECK(d3d12_uav_clear_view_check(&view, NULL) == 0);
      }
   }

   /* 12 字节的类型化格式收；压缩格式与不能作 texel 缓冲的格式不收。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R32G32B32_UINT, 12, 0, 8);
   CHECK(d3d12_uav_clear_view_check(&view, NULL) == 1);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_BC1_UNORM, 8, 0, 8);
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_view_check(&view, &err) == 0);
   CHECK(err.reason[0] != '\0');
   fprintf(stderr, "compressed format: %s\n", err.reason);
}

/* 组 2：整数图案。 */
static void
case_uint_elements(void)
{
   const uint32_t values[4] = { 0x11223344u, 0x55667788u, 0x99aabbccu,
                                0xddeeff11u };
   struct d3d12_descriptor_view view;

   /* 原始视图：按 R32_UINT 取第一个值，其余三个值不用。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_RAW,
                    (unsigned)DXGI_FORMAT_R32_TYPELESS, 4, 0, 16);
   {
      const uint32_t words[] = { 0x11223344u };

      expect_uint_element(&view, values, words, 1, 4);
   }

   /* 结构化视图：整个步长填第一个字，图案只有一个字。 */
   {
      const unsigned strides[] = { 4, 8, 12, 16, 64, 2048 };
      const uint32_t words[] = { 0x11223344u };
      unsigned i;

      for (i = 0; i < sizeof(strides) / sizeof(strides[0]); i++) {
         view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED,
                          (unsigned)DXGI_FORMAT_UNKNOWN, strides[i], 0, 8);
         expect_uint_element(&view, values, words, 1, strides[i]);
      }
   }

   /* 类型化的 4 字节格式。 */
   {
      const uint32_t r32_words[] = { 0x11223344u };
      const uint32_t rgba8_words[] = { 0x11cc8844u };
      const uint32_t bgra8_words[] = { 0x114488ccu };
      const uint32_t rg16_words[] = { 0x77883344u };
      const uint32_t r10g10b10a2_words[] = { 0x7cce2344u };
      const uint32_t r11g11b10_words[] = { 0xf33c4344u };
      /* R9G9B9E5_SHAREDEXP 按 vkd3d-proton 打包：0x144 | 0x188 << 9 |
       * 0x0cc << 18 | (0xddeeff11 & 0x1f) << 27。 */
      const uint32_t r9g9b9e5_words[] = { 0x8f331144u };
      const unsigned typed_4[] = {
         (unsigned)DXGI_FORMAT_R32_UINT,
         (unsigned)DXGI_FORMAT_R32_SINT,
         (unsigned)DXGI_FORMAT_R32_FLOAT,
         (unsigned)DXGI_FORMAT_R8G8B8A8_UINT,
         (unsigned)DXGI_FORMAT_R8G8B8A8_SINT,
         (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM,
         (unsigned)DXGI_FORMAT_R8G8B8A8_SNORM,
         (unsigned)DXGI_FORMAT_R16G16_UINT,
         (unsigned)DXGI_FORMAT_R16G16_UNORM,
         (unsigned)DXGI_FORMAT_R10G10B10A2_UINT,
         (unsigned)DXGI_FORMAT_R10G10B10A2_UNORM,
         (unsigned)DXGI_FORMAT_R11G11B10_FLOAT,
         (unsigned)DXGI_FORMAT_R9G9B9E5_SHAREDEXP,
      };
      unsigned i;

      for (i = 0; i < sizeof(typed_4) / sizeof(typed_4[0]); i++) {
         unsigned format = typed_4[i];

         view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED, format, 4, 0, 16);
         if (format == (unsigned)DXGI_FORMAT_R8G8B8A8_UINT ||
             format == (unsigned)DXGI_FORMAT_R8G8B8A8_SINT ||
             format == (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM ||
             format == (unsigned)DXGI_FORMAT_R8G8B8A8_SNORM)
            expect_uint_element(&view, values, rgba8_words, 1, 4);
         else if (format == (unsigned)DXGI_FORMAT_R16G16_UINT ||
                  format == (unsigned)DXGI_FORMAT_R16G16_UNORM)
            expect_uint_element(&view, values, rg16_words, 1, 4);
         else if (format == (unsigned)DXGI_FORMAT_R10G10B10A2_UINT ||
                  format == (unsigned)DXGI_FORMAT_R10G10B10A2_UNORM)
            expect_uint_element(&view, values, r10g10b10a2_words, 1, 4);
         else if (format == (unsigned)DXGI_FORMAT_R11G11B10_FLOAT)
            expect_uint_element(&view, values, r11g11b10_words, 1, 4);
         else if (format == (unsigned)DXGI_FORMAT_R9G9B9E5_SHAREDEXP)
            expect_uint_element(&view, values, r9g9b9e5_words, 1, 4);
         else
            expect_uint_element(&view, values, r32_words, 1, 4);
      }

      /* B8G8R8A8 的 R 在字节 2、B 在字节 0：取输入分别是 0x44 与 0xCC。 */
      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_B8G8R8A8_UNORM, 4, 0, 16);
      expect_uint_element(&view, values, bgra8_words, 1, 4);
   }

   /* 类型化的 1 字节格式：元素值按字节重复，拼满一个字。 */
   {
      const uint32_t r8_words[] = { 0x44444444u };
      unsigned formats[] = { (unsigned)DXGI_FORMAT_R8_UINT,
                             (unsigned)DXGI_FORMAT_R8_UNORM,
                             (unsigned)DXGI_FORMAT_R8_SINT };
      unsigned i;

      for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
         view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED, formats[i], 1, 0,
                          64);
         expect_uint_element(&view, values, r8_words, 1, 1);
      }
      /* A8 只有 alpha 通道：取第四个值 0x11。 */
      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_A8_UNORM, 1, 0, 64);
      expect_uint_element(&view, values, (const uint32_t[]){ 0x11111111u }, 1,
                          1);
   }

   /* 类型化的 2 字节格式：16 位元素值按两次重复，8 位两分量拼成 16 位后
    * 再重复。 */
   {
      const uint32_t r16_words[] = { 0x33443344u };
      const uint32_t rg8_words[] = { 0x88448844u };
      const uint32_t zero_words[] = { 0u };

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R16_UINT, 2, 0, 64);
      expect_uint_element(&view, values, r16_words, 1, 2);
      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R16_FLOAT, 2, 0, 64);
      expect_uint_element(&view, values, r16_words, 1, 2);
      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R8G8_UINT, 2, 0, 64);
      expect_uint_element(&view, values, rg8_words, 1, 2);
      /* 输入全 0 时图案也是 0。 */
      {
         const uint32_t zero[4] = { 0u, 0u, 0u, 0u };

         expect_uint_element(&view, zero, zero_words, 1, 2);
      }
   }

   /* 类型化的 8 字节格式：两个字，各字不同时字数为 2；两字相同时收到 1。 */
   {
      const uint32_t r32g32_words[] = { 0x11223344u, 0x55667788u };
      const uint32_t r32g32_same[] = { 0x11223344u, 0x11223344u };
      const uint32_t r16x4_words[] = { 0x77883344u, 0xff11bbccu };
      const uint32_t r16x4_same[] = { 0x00050005u, 0x00050005u };
      const uint32_t same[4] = { 0x11223344u, 0x11223344u, 0x11223344u,
                                 0x11223344u };
      const uint32_t five[4] = { 5u, 5u, 5u, 5u };

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R32G32_UINT, 8, 0, 8);
      expect_uint_element(&view, values, r32g32_words, 2, 8);
      expect_uint_element(&view, same, r32g32_same, 1, 8);

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R32G32_FLOAT, 8, 0, 8);
      expect_uint_element(&view, values, r32g32_words, 2, 8);

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R16G16B16A16_UINT, 8, 0, 8);
      expect_uint_element(&view, values, r16x4_words, 2, 8);
      expect_uint_element(&view, five, r16x4_same, 1, 8);

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R16G16B16A16_UNORM, 8, 0, 8);
      expect_uint_element(&view, values, r16x4_words, 2, 8);

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R16G16B16A16_FLOAT, 8, 0, 8);
      expect_uint_element(&view, five, r16x4_same, 1, 8);
   }

   /* 类型化的 12 与 16 字节格式：三个字与四个字。 */
   {
      const uint32_t r32g32b32_words[] = { 0x11223344u, 0x55667788u,
                                           0x99aabbccu };
      const uint32_t r32g32b32a32_words[] = { 0x11223344u, 0x55667788u,
                                              0x99aabbccu, 0xddeeff11u };
      const uint32_t same_value[4] = { 0x11223344u, 0x11223344u, 0x11223344u,
                                       0x11223344u };

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R32G32B32_UINT, 12, 0, 8);
      expect_uint_element(&view, values, r32g32b32_words, 3, 12);
      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R32G32B32_FLOAT, 12, 0, 8);
      expect_uint_element(&view, values, r32g32b32_words, 3, 12);
      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R32G32B32A32_UINT, 16, 0, 8);
      expect_uint_element(&view, values, r32g32b32a32_words, 4, 16);
      expect_uint_element(&view, same_value, same_value, 1, 16);
      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R32G32B32A32_SINT, 16, 0, 8);
      expect_uint_element(&view, values, r32g32b32a32_words, 4, 16);
   }
}

/* 组 3：浮点图案。 */
static void
case_float_elements(void)
{
   struct d3d12_descriptor_view view;
   const float values[4] = { 1.5f, 2.0f, 3.0f, 4.0f };

   /* 4 字节的浮点与 UNORM、SNORM：按格式打包并钳到格式的范围。 */
   {
      const uint32_t r32_words[] = { 0x3fc00000u };
      const uint32_t rgba8_words[] = { 0x00ff00ffu };
      const uint32_t snorm_words[] = { 0x0081007fu };
      const float clamps[4] = { 2.0f, -1.0f, 1.0f, 0.0f };
      const float snorm[4] = { 1.0f, 0.0f, -1.0f, 0.0f };

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R32_FLOAT, 4, 0, 16);
      expect_float_element(&view, values, r32_words, 1, 4);

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM, 4, 0, 16);
      expect_float_element(&view, clamps, rgba8_words, 1, 4);

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R8G8B8A8_SNORM, 4, 0, 16);
      expect_float_element(&view, snorm, snorm_words, 1, 4);

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R10G10B10A2_UNORM, 4, 0, 16);
      expect_float_element(&view, snorm, (const uint32_t[]){ 0x000003ffu },
                           1, 4);
   }

   /* 2 字节与 2 字节两分量。 */
   {
      const uint32_t raw16_words[] = { 0x3c003c00u };
      const uint32_t rg16_words[] = { 0x40003c00u };
      const uint32_t unorm16_words[] = { 0x0000ffffu };
      const float one[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
      const float rg[4] = { 1.0f, 2.0f, 0.0f, 0.0f };
      const float clamp[4] = { 2.0f, -1.0f, 0.0f, 0.0f };

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R16_FLOAT, 2, 0, 32);
      expect_float_element(&view, one, raw16_words, 1, 2);
      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R16G16_FLOAT, 4, 0, 16);
      expect_float_element(&view, rg, rg16_words, 1, 4);
      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R16G16_UNORM, 4, 0, 16);
      expect_float_element(&view, clamp, unorm16_words, 1, 4);
   }

   /* 8 字节：两个字；四个分量相同时收到一个字。 */
   {
      const uint32_t rg32_words[] = { 0x3f800000u, 0x40000000u };
      const uint32_t rgba32_words[] = { 0x3fc00000u, 0x40000000u,
                                        0x40400000u, 0x40800000u };
      const uint32_t one_words[] = { 0x3f800000u };
      const uint32_t r16x4_words[] = { 0x3c003c00u, 0x3c003c00u };
      const float one[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R32G32_FLOAT, 8, 0, 8);
      expect_float_element(&view, (const float[]){ 1.0f, 2.0f, 0.0f, 0.0f },
                           rg32_words, 2, 8);
      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R32G32B32A32_FLOAT, 16, 0, 8);
      expect_float_element(&view, values, rgba32_words, 4, 16);
      expect_float_element(&view, one, one_words, 1, 16);
      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R16G16B16A16_FLOAT, 8, 0, 8);
      expect_float_element(&view, one, r16x4_words, 1, 8);
   }

   /* 全 0 的清除在打包的浮点格式上也是 0。 */
   {
      const uint32_t zero_words[] = { 0u };
      const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R11G11B10_FLOAT, 4, 0, 16);
      expect_float_element(&view, zero, zero_words, 1, 4);
      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R9G9B9E5_SHAREDEXP, 4, 0, 16);
      expect_float_element(&view, zero, zero_words, 1, 4);
   }
}

/* 组 4：矩形到字节区间。 */
static void
case_rect_bytes(void)
{
   struct d3d12_descriptor_view view;
   struct d3d12_uav_clear_rules_error err;
   uint64_t offset;
   uint64_t size;
   RECT rect;

   /* 原始视图：元素 4 字节，首元素 100 不参与换算（区间相对视图起点）。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_RAW,
                    (unsigned)DXGI_FORMAT_R32_TYPELESS, 4, 100, 16);

   rect.left = 0;
   rect.top = 0;
   rect.right = 4;
   rect.bottom = 0;
   CHECK(d3d12_uav_clear_rect_bytes(&view, &rect, &offset, &size, NULL) == 1);
   CHECK(offset == 0);
   CHECK(size == 16);

   rect.left = 4;
   rect.right = 8;
   CHECK(d3d12_uav_clear_rect_bytes(&view, &rect, &offset, &size, NULL) == 1);
   CHECK(offset == 16);
   CHECK(size == 16);

   /* 越过右端按元素个数截断；越过左端与空区间为 0 长度。 */
   rect.left = 12;
   rect.right = 20;
   CHECK(d3d12_uav_clear_rect_bytes(&view, &rect, &offset, &size, NULL) == 1);
   CHECK(offset == 48);
   CHECK(size == 16);

   rect.left = 16;
   rect.right = 20;
   CHECK(d3d12_uav_clear_rect_bytes(&view, &rect, &offset, &size, NULL) == 1);
   CHECK(offset == 0);
   CHECK(size == 0);

   rect.left = 8;
   rect.right = 8;
   CHECK(d3d12_uav_clear_rect_bytes(&view, &rect, &offset, &size, NULL) == 1);
   CHECK(size == 0);

   rect.left = 20;
   rect.right = 12;
   CHECK(d3d12_uav_clear_rect_bytes(&view, &rect, &offset, &size, NULL) == 1);
   CHECK(size == 0);

   /* 负值写原因拒绝。 */
   rect.left = -1;
   rect.right = 4;
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_rect_bytes(&view, &rect, &offset, &size, &err) == 0);
   CHECK(err.reason[0] != '\0');
   fprintf(stderr, "negative rect: %s\n", err.reason);

   rect.left = 0;
   rect.right = -1;
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_rect_bytes(&view, &rect, &offset, &size, &err) == 0);
   CHECK(err.reason[0] != '\0');
   fprintf(stderr, "negative right: %s\n", err.reason);

   /* 空指针各一次。 */
   CHECK(d3d12_uav_clear_rect_bytes(NULL, &rect, &offset, &size, NULL) == 0);
   CHECK(d3d12_uav_clear_rect_bytes(&view, NULL, &offset, &size, NULL) == 0);
   CHECK(d3d12_uav_clear_rect_bytes(&view, &rect, NULL, &size, NULL) == 0);

   /* 元素 2 字节：区间按 2 字节给。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R16_UINT, 2, 0, 32);
   rect.left = 3;
   rect.right = 11;
   CHECK(d3d12_uav_clear_rect_bytes(&view, &rect, &offset, &size, NULL) == 1);
   CHECK(offset == 6);
   CHECK(size == 16);

   /* 矩形数组：个数 0 时指针可以为空，个数非 0 时不能为空。 */
   CHECK(d3d12_uav_clear_rects_check(0, NULL, NULL) == 1);
   {
      RECT rects[2] = { { 0, 0, 4, 0 }, { 5, 0, 7, 0 } };

      CHECK(d3d12_uav_clear_rects_check(2, rects, NULL) == 1);
   }
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_rects_check(1, NULL, &err) == 0);
   CHECK(err.reason[0] != '\0');
   fprintf(stderr, "null rects: %s\n", err.reason);
}

/* 组 5：计划。 */
static void
case_plans(void)
{
   struct d3d12_descriptor_view view;
   struct d3d12_uav_clear_element element;
   struct d3d12_uav_clear_plan plan;
   struct d3d12_uav_clear_rules_error err;
   const uint32_t values[4] = { 0x11223344u, 0x55667788u, 0x99aabbccu,
                                0xddeeff11u };
   RECT rects[2];

   /* 原始视图：整段与逐个矩形都走填充。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_RAW,
                    (unsigned)DXGI_FORMAT_R32_TYPELESS, 4, 0, 16);
   CHECK(d3d12_uav_clear_element_uint(&view, values, &element, NULL) == 1);
   CHECK(d3d12_uav_clear_view_plan(&view, &element, 0, &plan, NULL) == 1);
   expect_plan(&plan, D3D12_UAV_CLEAR_PATH_FILL, 0, 64, 0, 0);
   CHECK(plan.pattern_words == 1);
   CHECK(plan.pattern[0] == 0x11223344u);

   rects[0].left = 1;
   rects[0].top = 0;
   rects[0].right = 3;
   rects[0].bottom = 0;
   rects[1].left = 5;
   rects[1].top = 0;
   rects[1].right = 7;
   rects[1].bottom = 0;
   CHECK(d3d12_uav_clear_rect_plan(&view, &element, &rects[0], 0, &plan,
                                   NULL) == 1);
   expect_plan(&plan, D3D12_UAV_CLEAR_PATH_FILL, 4, 8, 0, 0);
   CHECK(d3d12_uav_clear_rect_plan(&view, &element, &rects[1], 0, &plan,
                                   NULL) == 1);
   expect_plan(&plan, D3D12_UAV_CLEAR_PATH_FILL, 20, 8, 0, 0);

   /* 元素 1 字节：区间按 4 字节对齐时填充，不对齐时交给内部计算着色器，
    * 写出首字、字数、首尾保留字节。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R8_UINT, 1, 0, 64);
   CHECK(d3d12_uav_clear_element_uint(&view, values, &element, NULL) == 1);
   CHECK(d3d12_uav_clear_view_plan(&view, &element, 0, &plan, NULL) == 1);
   expect_plan(&plan, D3D12_UAV_CLEAR_PATH_FILL, 0, 64, 0, 0);
   CHECK(plan.pattern[0] == 0x44444444u);

   rects[0].left = 1;
   rects[0].right = 14;
   CHECK(d3d12_uav_clear_rect_plan(&view, &element, &rects[0], 0, &plan,
                                   NULL) == 1);
   expect_plan(&plan, D3D12_UAV_CLEAR_PATH_SHADER, 1, 13, 1, 2);
   CHECK(plan.first_word == 0);
   CHECK(plan.word_count == 4);
   CHECK(plan.phase0 == 0);

   rects[0].left = 0;
   rects[0].right = 1;
   CHECK(d3d12_uav_clear_rect_plan(&view, &element, &rects[0], 0, &plan,
                                   NULL) == 1);
   expect_plan(&plan, D3D12_UAV_CLEAR_PATH_SHADER, 0, 1, 0, 3);
   CHECK(plan.word_count == 1);

   /* 一个字、多字图案：两字图案走内部计算着色器，相位由首字序号算出。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R32G32_UINT, 8, 0, 8);
   CHECK(d3d12_uav_clear_element_uint(&view, values, &element, NULL) == 1);
   CHECK(d3d12_uav_clear_view_plan(&view, &element, 0, &plan, NULL) == 1);
   expect_plan(&plan, D3D12_UAV_CLEAR_PATH_SHADER, 0, 64, 0, 0);
   CHECK(plan.pattern_words == 2);
   CHECK(plan.word_count == 16);
   CHECK(plan.phase0 == 0);

   rects[0].left = 1;
   rects[0].right = 2;
   CHECK(d3d12_uav_clear_rect_plan(&view, &element, &rects[0], 0, &plan,
                                   NULL) == 1);
   expect_plan(&plan, D3D12_UAV_CLEAR_PATH_SHADER, 8, 8, 0, 0);
   CHECK(plan.first_word == 2);
   CHECK(plan.phase0 == 0);
   CHECK(plan.word_count == 2);

   /* 直接给区间：偏移 4（字序号 1）时相位是 1；偏移 3 越过元素边界（本驱动
    * 的矩形不会给出，留着覆盖首字保留字节的计算）。 */
   CHECK(d3d12_uav_clear_range_plan(&element, 4, 8, &plan, NULL) == 1);
   CHECK(plan.path == D3D12_UAV_CLEAR_PATH_SHADER);
   CHECK(plan.first_word == 1);
   CHECK(plan.phase0 == 1);
   CHECK(plan.word_count == 2);
   CHECK(d3d12_uav_clear_range_plan(&element, 3, 5, &plan, NULL) == 1);
   CHECK(plan.head_bytes == 3);
   CHECK(plan.tail_bytes == 0);
   CHECK(plan.word_count == 2);

   /* 8 字节元素但四个分量相同时：图案一个字，走填充。 */
   {
      const uint32_t same[4] = { 5u, 5u, 5u, 5u };

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R16G16B16A16_UINT, 8, 0, 8);
      CHECK(d3d12_uav_clear_element_uint(&view, same, &element, NULL) == 1);
      CHECK(d3d12_uav_clear_view_plan(&view, &element, 0, &plan, NULL) == 1);
      expect_plan(&plan, D3D12_UAV_CLEAR_PATH_FILL, 0, 64, 0, 0);
      CHECK(plan.pattern_words == 1);
      CHECK(plan.pattern[0] == 0x00050005u);
   }

   /* 结构化视图的步长不是 4 的倍数：整段区间的末尾落在字内，走内部计算
    * 着色器，末字保留字节按长度算出。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED,
                    (unsigned)DXGI_FORMAT_UNKNOWN, 6, 0, 3);
   CHECK(d3d12_uav_clear_element_uint(&view, values, &element, NULL) == 1);
   CHECK(d3d12_uav_clear_view_plan(&view, &element, 0, &plan, NULL) == 1);
   expect_plan(&plan, D3D12_UAV_CLEAR_PATH_SHADER, 0, 18, 0, 2);
   CHECK(plan.pattern_words == 1);
   CHECK(plan.word_count == 5);

   /* 空区间：路径为 EMPTY，不写首字与字数。 */
   CHECK(d3d12_uav_clear_range_plan(&element, 0, 0, &plan, NULL) == 1);
   CHECK(plan.path == D3D12_UAV_CLEAR_PATH_EMPTY);
   CHECK(plan.size == 0);
   CHECK(plan.word_count == 0);

   /* 字数放不进 32 位与偏移加长度溢出：写原因拒绝。 */
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_range_plan(&element, 0, 0x400000000ull, &plan, &err) ==
         0);
   CHECK(err.reason[0] != '\0');
   fprintf(stderr, "words overflow: %s\n", err.reason);
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_range_plan(&element, UINT64_MAX - 3u, 8, &plan,
                                    &err) == 0);
   CHECK(err.reason[0] != '\0');
   fprintf(stderr, "range overflow: %s\n", err.reason);

   /* 空元素与空计划指针各一次。 */
   CHECK(d3d12_uav_clear_range_plan(NULL, 0, 0, &plan, NULL) == 0);
   CHECK(d3d12_uav_clear_range_plan(&element, 0, 0, NULL, NULL) == 0);
}

/* 组 6：不支持的组合。 */
static void
case_rejects(void)
{
   const uint32_t uints[4] = { 1u, 2u, 3u, 4u };
   const float floats[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
   struct d3d12_descriptor_view view;

   /* SRV 与 CBV 的视图不是 UAV。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_SRV_TYPED,
                    (unsigned)DXGI_FORMAT_R32_UINT, 4, 0, 8);
   expect_reject_uint(&view, uints, __LINE__);
   view = make_view(D3D12_DESCRIPTOR_VIEW_CBV,
                    (unsigned)DXGI_FORMAT_UNKNOWN, 1, 0, 8);
   expect_reject_uint(&view, uints, __LINE__);

   /* 类型化视图的格式不能作 texel 缓冲：未定与压缩格式。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R32_TYPELESS, 4, 0, 8);
   expect_reject_uint(&view, uints, __LINE__);
   expect_reject_float(&view, floats, __LINE__);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_BC1_UNORM, 8, 0, 8);
   expect_reject_uint(&view, uints, __LINE__);

   /* 原始与结构化视图没有格式：浮点清除拒绝（vkd3d-proton 同样拒绝）。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_RAW,
                    (unsigned)DXGI_FORMAT_R32_TYPELESS, 4, 0, 8);
   expect_reject_float(&view, floats, __LINE__);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED,
                    (unsigned)DXGI_FORMAT_UNKNOWN, 8, 0, 8);
   expect_reject_float(&view, floats, __LINE__);

   /* 纯整数格式上的浮点清除拒绝。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R32_UINT, 4, 0, 8);
   expect_reject_float(&view, floats, __LINE__);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R32_SINT, 4, 0, 8);
   expect_reject_float(&view, floats, __LINE__);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R8G8B8A8_UINT, 4, 0, 8);
   expect_reject_float(&view, floats, __LINE__);

   /* 元素字节数与格式不符的类型化视图。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R32_UINT, 8, 0, 8);
   expect_reject_uint(&view, uints, __LINE__);

   /* 空指针各一次。 */
   CHECK(d3d12_uav_clear_element_uint(NULL, uints, NULL, NULL) == 0);
   CHECK(d3d12_uav_clear_element_float(NULL, floats, NULL, NULL) == 0);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_RAW,
                    (unsigned)DXGI_FORMAT_R32_TYPELESS, 4, 0, 8);
   CHECK(d3d12_uav_clear_element_uint(&view, NULL, NULL, NULL) == 0);
   CHECK(d3d12_uav_clear_element_float(&view, NULL, NULL, NULL) == 0);
   CHECK(d3d12_uav_clear_view_plan(NULL, NULL, 0, NULL, NULL) == 0);
}

/* 组 7：拒绝的类别、计划函数收视图起点的字节偏移、共享指数格式的打包。 */
static void
case_codes_and_view_start(void)
{
   const uint32_t uints[4] = { 1u, 2u, 3u, 4u };
   const float floats[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
   struct d3d12_descriptor_view view;
   struct d3d12_uav_clear_element element;
   struct d3d12_uav_clear_plan plan;
   struct d3d12_uav_clear_rules_error err;
   RECT rect;

   /* 类别：调用方按它取日志键，不看原因串的措辞。 */
   memset(&err, 0, sizeof(err));
   view = make_view(D3D12_DESCRIPTOR_VIEW_SRV_TYPED,
                    (unsigned)DXGI_FORMAT_R32_UINT, 4, 0, 8);
   CHECK(d3d12_uav_clear_element_uint(&view, uints, &element, &err) == 0);
   CHECK(err.code == D3D12_UAV_CLEAR_REASON_NOT_UAV_VIEW);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_RAW,
                    (unsigned)DXGI_FORMAT_R32_TYPELESS, 8, 0, 8);
   CHECK(d3d12_uav_clear_element_uint(&view, uints, &element, &err) == 0);
   CHECK(err.code == D3D12_UAV_CLEAR_REASON_RAW_ELEMENT_BYTES);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED,
                    (unsigned)DXGI_FORMAT_R32_UINT, 8, 0, 8);
   CHECK(d3d12_uav_clear_element_uint(&view, uints, &element, &err) == 0);
   CHECK(err.code == D3D12_UAV_CLEAR_REASON_STRUCTURED_FORMAT);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED,
                    (unsigned)DXGI_FORMAT_UNKNOWN, 0, 0, 8);
   CHECK(d3d12_uav_clear_element_uint(&view, uints, &element, &err) == 0);
   CHECK(err.code == D3D12_UAV_CLEAR_REASON_STRUCTURED_STRIDE);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R32_UINT, 8, 0, 8);
   CHECK(d3d12_uav_clear_element_uint(&view, uints, &element, &err) == 0);
   CHECK(err.code == D3D12_UAV_CLEAR_REASON_TYPED_ELEMENT_BYTES);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_RAW,
                    (unsigned)DXGI_FORMAT_R32_TYPELESS, 4, 0, 8);
   CHECK(d3d12_uav_clear_element_float(&view, floats, &element, &err) == 0);
   CHECK(err.code == D3D12_UAV_CLEAR_REASON_FLOAT_WITHOUT_FORMAT);
   CHECK(d3d12_uav_clear_element_uint(&view, NULL, &element, &err) == 0);
   CHECK(err.code == D3D12_UAV_CLEAR_REASON_VALUES_NULL);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R32_UINT, 4, 0, 8);
   CHECK(d3d12_uav_clear_element_float(&view, floats, &element, &err) == 0);
   CHECK(err.code == D3D12_UAV_CLEAR_REASON_FLOAT_INTEGER_FORMAT);
   CHECK(d3d12_uav_clear_rects_check(2, NULL, &err) == 0);
   CHECK(err.code == D3D12_UAV_CLEAR_REASON_RECT_ARRAY);
   rect.left = -1;
   rect.top = 0;
   rect.right = 2;
   rect.bottom = 0;
   CHECK(d3d12_uav_clear_element_uint(&view, uints, &element, &err) == 1);
   CHECK(d3d12_uav_clear_rect_plan(&view, &element, &rect, 0, &plan, &err) ==
         0);
   CHECK(err.code == D3D12_UAV_CLEAR_REASON_RECT_NEGATIVE);

   /* 视图起点加矩形偏移回绕。 */
   rect.left = 1;
   rect.right = 2;
   CHECK(d3d12_uav_clear_rect_plan(&view, &element, &rect, UINT64_MAX - 2u,
                                   &plan, &err) == 0);
   CHECK(err.code == D3D12_UAV_CLEAR_REASON_PLAN_OVERFLOW);

   /* 两字图案的字数超过 32 位：16 GiB 的区间。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R32G32_UINT, 8, 0, 8);
   CHECK(d3d12_uav_clear_element_uint(&view, uints, &element, &err) == 1);
   CHECK(element.word_count == 2);
   CHECK(d3d12_uav_clear_range_plan(&element, 0, 0x400000000ull, &plan,
                                    &err) == 0);
   CHECK(err.code == D3D12_UAV_CLEAR_REASON_PLAN_WORDS);

   /* 视图起点：R8_UINT、首元素 1（视图起点 1 字节）。整个视图从资源偏移 1 起，
    * 不按 4 字节对齐，走内部计算着色器：首字 0、首字保留 1 字节、末字保留 3
    * 字节、17 个字。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R8_UINT, 1, 1, 64);
   CHECK(d3d12_uav_clear_element_uint(&view, uints, &element, &err) == 1);
   CHECK(d3d12_uav_clear_view_plan(&view, &element, 1, &plan, &err) == 1);
   expect_plan(&plan, D3D12_UAV_CLEAR_PATH_SHADER, 1, 64, 1, 3);
   CHECK(plan.first_word == 0 && plan.word_count == 17);
   CHECK(plan.pattern[0] == 0x01010101u);

   /* 同一视图的矩形 3～7：相对视图是 3～7 字节，绝对是 4～8，按 4 字节对齐，
    * 走填充。 */
   rect.left = 3;
   rect.right = 7;
   CHECK(d3d12_uav_clear_rect_plan(&view, &element, &rect, 1, &plan, &err) ==
         1);
   expect_plan(&plan, D3D12_UAV_CLEAR_PATH_FILL, 4, 4, 0, 0);

   /* R32_UINT、首元素 3：视图起点 12，整个视图填充 12 起的 32 字节。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R32_UINT, 4, 3, 8);
   CHECK(d3d12_uav_clear_element_uint(&view, uints, &element, &err) == 1);
   CHECK(d3d12_uav_clear_view_plan(&view, &element, 12, &plan, &err) == 1);
   expect_plan(&plan, D3D12_UAV_CLEAR_PATH_FILL, 12, 32, 0, 0);

   /* R32G32_UINT、首元素 1：视图起点 8（字序号 2），相位按资源里的字序号取模
    * 为 0；矩形 1～2 在资源里是 16～24 字节，字序号 4，相位仍是 0。 */
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R32G32_UINT, 8, 1, 4);
   CHECK(d3d12_uav_clear_element_uint(&view, uints, &element, &err) == 1);
   rect.left = 1;
   rect.right = 2;
   CHECK(d3d12_uav_clear_rect_plan(&view, &element, &rect, 8, &plan, &err) ==
         1);
   expect_plan(&plan, D3D12_UAV_CLEAR_PATH_SHADER, 16, 8, 0, 0);
   CHECK(plan.first_word == 4 && plan.phase0 == 0 && plan.word_count == 2);

   /* R9G9B9E5_SHAREDEXP：四个值全 1 时整字是 1；第四个值只取低 5 位。 */
   {
      const uint32_t ones[4] = { 0xffffffffu, 0xffffffffu, 0xffffffffu,
                                 0xffffffffu };
      const uint32_t exponent_only[4] = { 0x1ffu, 0u, 0u, 0x3fu };
      const uint32_t ones_words[] = { 0xffffffffu };
      const uint32_t exponent_words[] = { 0xf80001ffu };

      view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                       (unsigned)DXGI_FORMAT_R9G9B9E5_SHAREDEXP, 4, 0, 16);
      expect_uint_element(&view, ones, ones_words, 1, 4);
      expect_uint_element(&view, exponent_only, exponent_words, 1, 4);
   }
}

/* ---- 7. 纹理视图的清除值 ---------------------------------------------------- */

/* 一张纹理视图。mip 与层的范围在 element_bytes、first_element 与 element_count
 * 里，清除值的换算不看这三项，按一条单层单 mip 的视图给。 */
static struct d3d12_descriptor_view
make_texture_view(unsigned format)
{
   return make_view(D3D12_DESCRIPTOR_VIEW_UAV_TEXTURE, format, 1, 0, 1);
}

static uint32_t
float_bits(float value)
{
   uint32_t bits;

   memcpy(&bits, &value, sizeof(bits));
   return bits;
}

static void
expect_texture_value(const struct d3d12_descriptor_view *view,
                     const uint32_t values[4], int is_float,
                     enum d3d12_uav_clear_value_class cls,
                     const uint32_t bits[4], int line)
{
   struct d3d12_uav_clear_value value;
   struct d3d12_uav_clear_rules_error err;
   uint32_t i;

   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_texture_value(view, values, is_float, &value, &err) ==
         1);
   if (value.cls != cls || err.reason[0] != '\0') {
      fprintf(stderr, "line %d: texture value expected class %u, actual %u "
                      "(reason \"%s\")\n",
              line, (unsigned)cls, (unsigned)value.cls, err.reason);
   }
   CHECK(value.cls == cls);
   for (i = 0; i < 4; i++) {
      if (value.bits[i] != bits[i])
         fprintf(stderr, "line %d: texture value %u: expected 0x%08x actual "
                         "0x%08x\n",
                 line, i, bits[i], value.bits[i]);
      CHECK(value.bits[i] == bits[i]);
   }
}

static void
expect_texture_reject(const struct d3d12_descriptor_view *view,
                      const uint32_t values[4], int is_float, int line)
{
   struct d3d12_uav_clear_value value;
   struct d3d12_uav_clear_rules_error err;

   memset(&err, 0, sizeof(err));
   CHECK(d3d12_uav_clear_texture_value(view, values, is_float, &value, &err) ==
         0);
   if (err.reason[0] == '\0')
      fprintf(stderr, "line %d: the reject has no reason\n", line);
   CHECK(err.reason[0] != '\0');
}

static void
case_texture_values(void)
{
   struct d3d12_descriptor_view view;
   const uint32_t uint_bits[4] = { 0xcafebabeu, 0, 0, 0 };
   const uint32_t sint_bits[4] = { 0xffff8000u, 0x7fffu, 0, 0 };

   /* R32_UINT 的整数清除：第一个值的位串原样放进第一个分量，其余分量是常量
    * 0。 */
   view = make_texture_view((unsigned)DXGI_FORMAT_R32_UINT);
   expect_texture_value(&view, uint_bits, 0, D3D12_UAV_CLEAR_VALUE_UINT,
                        uint_bits, __LINE__);

   /* R8G8B8A8_UNORM 的整数清除：四个值截断成 8 位再解码成浮点。 */
   {
      const uint32_t values[4] = { 0x140u, 0x80u, 0xbfu, 0xffu };
      uint32_t bits[4];

      bits[0] = float_bits(64.0f / 255.0f);
      bits[1] = float_bits(128.0f / 255.0f);
      bits[2] = float_bits(191.0f / 255.0f);
      bits[3] = float_bits(1.0f);
      view = make_texture_view((unsigned)DXGI_FORMAT_R8G8B8A8_UNORM);
      expect_texture_value(&view, values, 0, D3D12_UAV_CLEAR_VALUE_FLOAT, bits,
                           __LINE__);
   }

   /* R8G8B8A8_SNORM 的整数清除：符号扩展后除以 127，小于 -1 的钳到 -1。 */
   {
      const uint32_t values[4] = { 0x40u, 0x80u, 0xffu, 0x7fu };
      uint32_t bits[4];

      bits[0] = float_bits(64.0f / 127.0f);
      bits[1] = float_bits(-1.0f);
      bits[2] = float_bits(-1.0f / 127.0f);
      bits[3] = float_bits(1.0f);
      view = make_texture_view((unsigned)DXGI_FORMAT_R8G8B8A8_SNORM);
      expect_texture_value(&view, values, 0, D3D12_UAV_CLEAR_VALUE_FLOAT, bits,
                           __LINE__);
   }

   /* R16G16_SINT 的整数清除：截断成 16 位、符号扩展成 int32。 */
   view = make_texture_view((unsigned)DXGI_FORMAT_R16G16_SINT);
   expect_texture_value(&view, sint_bits, 0, D3D12_UAV_CLEAR_VALUE_SINT,
                        sint_bits, __LINE__);

   /* R16_FLOAT 的整数清除：16 位的半精度位串解码成 float32（0x3c00 是 1.0）。
    * 格式只有一个分量，其余三个分量是常量，清除值里写 0。 */
   {
      const uint32_t values[4] = { 0x3c00u, 0x4000u, 0, 0 };
      uint32_t one_half[4];

      one_half[0] = float_bits(1.0f);
      one_half[1] = 0;
      one_half[2] = 0;
      one_half[3] = 0;
      view = make_texture_view((unsigned)DXGI_FORMAT_R16_FLOAT);
      expect_texture_value(&view, values, 0, D3D12_UAV_CLEAR_VALUE_FLOAT,
                           one_half, __LINE__);
   }

   /* 浮点清除：四个值按浮点原样交（R8G8B8A8_UNORM 与 R32_FLOAT 各一次）。 */
   {
      const float floats[4] = { 64.0f / 255.0f, 0.5f, 1.0f, 0.0f };
      uint32_t bits[4];

      bits[0] = float_bits(floats[0]);
      bits[1] = float_bits(floats[1]);
      bits[2] = float_bits(floats[2]);
      bits[3] = float_bits(floats[3]);
      view = make_texture_view((unsigned)DXGI_FORMAT_R8G8B8A8_UNORM);
      expect_texture_value(&view, (const uint32_t *)floats, 1,
                           D3D12_UAV_CLEAR_VALUE_FLOAT, bits, __LINE__);
      view = make_texture_view((unsigned)DXGI_FORMAT_R32_FLOAT);
      expect_texture_value(&view, (const uint32_t *)floats, 1,
                           D3D12_UAV_CLEAR_VALUE_FLOAT, bits, __LINE__);
   }

   /* 拒绝：纯整数格式的浮点清除、11 位浮点分量的整数清除、不是纹理视图、
    * 无类型格式、换不出 pipe 格式的取值。 */
   view = make_texture_view((unsigned)DXGI_FORMAT_R32_UINT);
   expect_texture_reject(&view, uint_bits, 1, __LINE__);
   view = make_texture_view((unsigned)DXGI_FORMAT_R11G11B10_FLOAT);
   expect_texture_reject(&view, uint_bits, 0, __LINE__);
   view = make_view(D3D12_DESCRIPTOR_VIEW_UAV_TYPED,
                    (unsigned)DXGI_FORMAT_R32_UINT, 4, 0, 1);
   expect_texture_reject(&view, uint_bits, 0, __LINE__);
   view = make_texture_view((unsigned)DXGI_FORMAT_R32_TYPELESS);
   expect_texture_reject(&view, uint_bits, 0, __LINE__);
   view = make_texture_view((unsigned)DXGI_FORMAT_BC1_UNORM);
   expect_texture_reject(&view, uint_bits, 0, __LINE__);
}

int
main(void)
{
   case_view_check();
   case_uint_elements();
   case_float_elements();
   case_rect_bytes();
   case_plans();
   case_rejects();
   case_codes_and_view_start();
   case_texture_values();

   printf("d3d12_uav_clear_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
