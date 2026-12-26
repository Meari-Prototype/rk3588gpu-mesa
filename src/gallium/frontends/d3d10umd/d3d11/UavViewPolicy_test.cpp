/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UavViewPolicy_test.cpp --
 *    rk3588gpu-win D11-UAV-VIEW：可读写资源视图建法判定的 PC 单测。
 *    五组判据：
 *      1. 视图维度的每个枚举值（0～6，含 UNKNOWN）：UAV 只收 BUFFER、
 *         TEXTURE1D、TEXTURE2D、TEXTURE3D；TEXTURECUBE / BUFFEREX 拒绝。
 *      2. 缓冲标志 RAW、APPEND、COUNTER 的全部 8 种组合，以及枚举外的位。
 *      3. 缓冲视图的元素范围：用探针 fl11probe -uav 的实际输入（结构化 64 B
 *         步长 4 的 16 元素、原始 512 字、追加 64 元素、初始计数 8 元素）
 *         与越界、~0u 到末尾各核一遍。
 *      4. 纹理视图：形状相容、MipSlice 与层范围（3D 的 W 切片）。
 *      5. 按规范放开的三项：3D 的层数取 MipSlice 级的深度；有类型缓冲视图的
 *         元素可以是 1、2 字节（R8、R16、R8G8）；立方体资源上的 TEXTURE2D 视图
 *         按二维数组接受。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_uav_view；只
 *    #include 前端目录里的 UavViewPolicy.h，不链别的库。
 * 文档：D11-UAV-VIEW
 */

#include "UavViewPolicy.h"

#include <stdio.h>

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

int
main(void)
{
   using namespace d3d10umd_uavview;

   /* 1. 维度逐值 [SDK: um/d3d10umddi.h 的 D3D10DDIRESOURCE_TYPE]。BUFFER / 1D / 2D / 3D 各配
    *    能对上的形状；UNKNOWN(0)、TEXTURECUBE(5)、BUFFEREX(6) 一律拒绝。 */
   {
      static const struct {
         unsigned dim;
         unsigned shape;
         ViewVerdict verdict;
      } dims[] = {
         { 0u, SHAPE_TEXTURE2D, VIEW_REJECT_DIMENSION },  /* UNKNOWN */
         /* BUFFER 走缓冲判定（第 2、3 节）；纹理判定不认它。 */
         { 1u, SHAPE_BUFFER, VIEW_REJECT_DIMENSION },     /* BUFFER */
         { 2u, SHAPE_TEXTURE1D, VIEW_OK },                /* TEXTURE1D */
         { 3u, SHAPE_TEXTURE2D, VIEW_OK },                /* TEXTURE2D */
         { 4u, SHAPE_TEXTURE3D, VIEW_OK },                /* TEXTURE3D */
         { 5u, SHAPE_TEXTURECUBE, VIEW_REJECT_DIMENSION },/* TEXTURECUBE */
         { 6u, SHAPE_OTHER, VIEW_REJECT_DIMENSION },      /* BUFFEREX */
      };

      for (unsigned i = 0; i < sizeof dims / sizeof dims[0]; i++) {
         unsigned first = 0, last = 0;
         /* 每维给合法的 MipSlice / 层范围，只有维度本身决定结果。 */
         CHECK(CheckTextureView(dims[i].dim, dims[i].shape, 0u, 1u, 0u, 1u,
                                4u, &first, &last) == dims[i].verdict);
      }

      /* 维度名与枚举值对齐，日志不会把 0 写成 BUFFER */
      CHECK(DimensionText(DIM_UNKNOWN)[0] == 'U');
      CHECK(DimensionText(DIM_BUFFER)[0] == 'B');
      CHECK(DimensionText(DIM_TEXTURE1D)[0] == 'T');
      CHECK(DimensionText(DIM_TEXTURE2D)[0] == 'T');
      CHECK(DimensionText(DIM_TEXTURE3D)[0] == 'T');
      CHECK(DimensionText(DIM_TEXTURECUBE)[0] == 'T');
      CHECK(DimensionText(DIM_BUFFEREX)[0] == 'B');

      /* 形状对不上：1D / 2D / 3D 各一条 */
      unsigned first = 0, last = 0;
      CHECK(CheckTextureView(DIM_TEXTURE1D, SHAPE_TEXTURE1D_ARRAY, 0u, 1u, 2u,
                             2u, 4u, &first, &last) == VIEW_OK);
      CHECK(CheckTextureView(DIM_TEXTURE1D, SHAPE_BUFFER, 0u, 1u, 0u, 1u, 1u,
                             &first, &last) == VIEW_REJECT_SHAPE);
      CHECK(CheckTextureView(DIM_TEXTURE2D, SHAPE_TEXTURE2D, 0u, 1u, 0u, 1u,
                             1u, &first, &last) == VIEW_OK);
      CHECK(CheckTextureView(DIM_TEXTURE2D, SHAPE_TEXTURE2D_ARRAY, 0u, 1u, 1u,
                             3u, 4u, &first, &last) == VIEW_OK);
      /* 立方体资源上的 TEXTURE2D 视图按二维数组接受（第 5 组） */
      CHECK(CheckTextureView(DIM_TEXTURE2D, SHAPE_TEXTURECUBE, 0u, 1u, 0u, 1u,
                             6u, &first, &last) == VIEW_OK);
      CHECK(CheckTextureView(DIM_TEXTURE3D, SHAPE_TEXTURE3D, 0u, 1u, 0u, 4u,
                             4u, &first, &last) == VIEW_OK);
      CHECK(first == 0u && last == 3u);
      CHECK(CheckTextureView(DIM_TEXTURE3D, SHAPE_TEXTURE2D, 0u, 1u, 0u, 1u,
                             1u, &first, &last) == VIEW_REJECT_SHAPE);
   }

   /* 2. 缓冲标志的全部组合。flags 0～7 各一遍，底稿是探针 fl11probe -uav
    *    的结构化缓冲（格式 UNKNOWN、64 B、步长 4、16 元素）：
    *      - 0 / 2 / 4 / 6：结构化视图，追加与计数标志本身合法；
    *      - 1（只有 RAW）：RAW 指向带步长的资源，资源种类不符；
    *      - 3 / 5 / 7：RAW 与追加 / 计数标志组合，标志本身非法。 */
   {
      static const struct {
         unsigned flags;
         ViewVerdict verdict;
      } combos[] = {
         { 0u, VIEW_OK },                          /* 结构化 */
         { 1u, VIEW_REJECT_BUFFER_KIND },          /* RAW */
         { 2u, VIEW_OK },                          /* APPEND */
         { 3u, VIEW_REJECT_FLAGS },                /* RAW|APPEND */
         { 4u, VIEW_OK },                          /* COUNTER */
         { 5u, VIEW_REJECT_FLAGS },                /* RAW|COUNTER */
         { 6u, VIEW_OK },                          /* APPEND|COUNTER */
         { 7u, VIEW_REJECT_FLAGS },                /* 三者全叠 */
      };

      for (unsigned i = 0; i < sizeof combos / sizeof combos[0]; i++) {
         BufferView plan;
         const ViewVerdict v = CheckBufferView(combos[i].flags, true, false, 0u,
                                               4u, 64u, 0u, 16u, &plan);
         CHECK(v == combos[i].verdict);
         if (v == VIEW_OK) {
            CHECK(plan.first_byte == 0u);
            CHECK(plan.size_bytes == 64u);
            CHECK(plan.element_size == 4u);
            CHECK(plan.num_elements == 16u);
            CHECK(plan.wants_counter == ((combos[i].flags & 6u) != 0));
            CHECK(plan.raw == ((combos[i].flags & 1u) != 0));
            CHECK(plan.structured);
         }
      }

      /* 枚举外的位拒绝 */
      CHECK(CheckBufferView(0x8u, true, false, 0u, 4u, 64u, 0u, 16u, NULL) ==
            VIEW_REJECT_FLAGS);
      CHECK(CheckBufferView(0x80000000u, true, false, 0u, 4u, 64u, 0u, 16u,
                            NULL) == VIEW_REJECT_FLAGS);
      /* APPEND|COUNTER 叠在步长 8 的缓冲上：按位判定与次序无关 */
      {
         BufferView plan;
         CHECK(CheckBufferView(6u, true, false, 0u, 8u, 128u, 0u, 16u,
                               &plan) == VIEW_OK);
         CHECK(plan.size_bytes == 128u && plan.element_size == 8u);
         CHECK(plan.num_elements == 16u && plan.wants_counter);
      }

      /* RAW 的正确输入：格式 R32_TYPELESS、普通缓冲（步长 0）。探针
       * uav_raw 用 512 个字的缓冲。 */
      BufferView raw;
      CHECK(CheckBufferView(1u, false, true, 4u, 0u, 2048u, 0u, 512u, &raw) ==
            VIEW_OK);
      CHECK(raw.raw && !raw.structured && !raw.wants_counter);
      CHECK(raw.first_byte == 0u && raw.size_bytes == 2048u);
      CHECK(raw.element_size == 4u && raw.num_elements == 512u);
      /* RAW 带的格式不是 TYPELESS / UNKNOWN：拒绝 */
      CHECK(CheckBufferView(1u, false, false, 4u, 0u, 2048u, 0u, 512u, &raw) ==
            VIEW_REJECT_FORMAT);
      /* RAW 指向结构化资源：拒绝 */
      CHECK(CheckBufferView(1u, false, true, 4u, 16u, 2048u, 0u, 128u, &raw) ==
            VIEW_REJECT_BUFFER_KIND);
   }

   /* 3. 元素范围。ADDEND / COUNTER 的用例取自探针：追加 64 元素（256 B 的
    *    步长 4 缓冲）、初始计数 8 元素。另核有类型视图与越界。 */
   {
      BufferView plan;

      /* 结构化首元素与个数按步长折成字节 */
      CHECK(CheckBufferView(0u, true, false, 0u, 16u, 2048u, 2u, 4u, &plan) ==
            VIEW_OK);
      CHECK(plan.first_byte == 32u && plan.size_bytes == 64u);
      CHECK(plan.element_size == 16u && plan.num_elements == 4u);
      /* ~0u：到缓冲末尾 */
      CHECK(CheckBufferView(0u, true, false, 0u, 16u, 2048u, 2u, 0xffffffffu,
                            &plan) == VIEW_OK);
      CHECK(plan.first_byte == 32u && plan.size_bytes == 2016u);
      CHECK(plan.num_elements == 126u);
      /* 追加 64 元素 × 步长 4 = 256 B */
      CHECK(CheckBufferView(2u, true, false, 0u, 4u, 256u, 0u, 64u, &plan) ==
            VIEW_OK);
      CHECK(plan.size_bytes == 256u && plan.num_elements == 64u);
      CHECK(plan.wants_counter);
      /* 初始计数 8 元素 × 步长 4 */
      CHECK(CheckBufferView(2u, true, false, 0u, 4u, 32u, 0u, 8u, &plan) ==
            VIEW_OK);
      CHECK(plan.size_bytes == 32u && plan.num_elements == 8u);

      /* 有类型 R32_UINT：128 元素 × 4 B（探针 uav_typed） */
      CHECK(CheckBufferView(0u, false, false, 4u, 0u, 512u, 0u, 128u, &plan) ==
            VIEW_OK);
      CHECK(plan.size_bytes == 512u && plan.num_elements == 128u);
      CHECK(!plan.structured && !plan.raw && !plan.wants_counter);
      /* 有类型视图不能带计数标志 */
      CHECK(CheckBufferView(2u, false, false, 4u, 0u, 512u, 0u, 128u, &plan) ==
            VIEW_REJECT_FLAGS);
      /* 有类型视图指向结构化资源 */
      CHECK(CheckBufferView(0u, false, false, 4u, 16u, 512u, 0u, 32u, &plan) ==
            VIEW_REJECT_BUFFER_KIND);
      /* 格式字节数 0（翻不出）拒绝；2 字节的有类型格式收下（第 5 组） */
      CHECK(CheckBufferView(0u, false, false, 0u, 0u, 512u, 0u, 128u, &plan) ==
            VIEW_REJECT_FORMAT);
      CHECK(CheckBufferView(0u, false, false, 2u, 0u, 512u, 0u, 128u, &plan) ==
            VIEW_OK);

      /* 步长 0 或不是 4 的倍数 */
      CHECK(CheckBufferView(0u, true, false, 0u, 0u, 512u, 0u, 32u, &plan) ==
            VIEW_REJECT_FORMAT);
      CHECK(CheckBufferView(0u, true, false, 0u, 6u, 512u, 0u, 32u, &plan) ==
            VIEW_REJECT_FORMAT);

      /* 元素数 0、首元素越过、范围越过 */
      CHECK(CheckBufferView(0u, true, false, 0u, 4u, 64u, 0u, 0u, &plan) ==
            VIEW_REJECT_RANGE);
      CHECK(CheckBufferView(0u, true, false, 0u, 4u, 64u, 17u, 1u, &plan) ==
            VIEW_REJECT_RANGE);
      CHECK(CheckBufferView(0u, true, false, 0u, 4u, 64u, 0u, 17u, &plan) ==
            VIEW_REJECT_RANGE);
      /* 首元素恰好到末尾、~0u 折出 0 字节：拒绝（空视图没有意义） */
      CHECK(CheckBufferView(0u, true, false, 0u, 4u, 64u, 16u, 0xffffffffu,
                            &plan) == VIEW_REJECT_RANGE);
      /* 拒绝的文字不是 "ok" */
      CHECK(ViewVerdictText(VIEW_REJECT_RANGE)[0] == 't');
      CHECK(ViewVerdictText(VIEW_REJECT_DIMENSION)[0] == 't');
      CHECK(ViewVerdictText(VIEW_OK)[0] == 'o');
   }

   /* 4. 纹理切片的边界：MipSlice 与层范围。3D 的 W 切片整深与单层两种
    *    （rk3588gpu-win/mesa/tests/fl11probe/fl11probe.c 的 mk_uav_tex3d）。 */
   {
      unsigned first = 0, last = 0;
      /* 3D 4 层全深 */
      CHECK(CheckTextureView(DIM_TEXTURE3D, SHAPE_TEXTURE3D, 0u, 1u, 0u, 4u,
                             4u, &first, &last) == VIEW_OK);
      CHECK(first == 0u && last == 3u);
      /* 3D 单层 W 切片 */
      CHECK(CheckTextureView(DIM_TEXTURE3D, SHAPE_TEXTURE3D, 0u, 1u, 2u, 1u,
                             4u, &first, &last) == VIEW_OK);
      CHECK(first == 2u && last == 2u);
      /* WSize 越过深度 */
      CHECK(CheckTextureView(DIM_TEXTURE3D, SHAPE_TEXTURE3D, 0u, 1u, 3u, 2u,
                             4u, &first, &last) == VIEW_REJECT_SLICE);
      /* 2D 数组 4 层 */
      CHECK(CheckTextureView(DIM_TEXTURE2D, SHAPE_TEXTURE2D_ARRAY, 0u, 1u, 0u,
                             4u, 4u, &first, &last) == VIEW_OK);
      CHECK(CheckTextureView(DIM_TEXTURE2D, SHAPE_TEXTURE2D_ARRAY, 0u, 1u, 1u,
                             4u, 4u, &first, &last) == VIEW_REJECT_SLICE);
      /* MipSlice 越过 mip 数 */
      CHECK(CheckTextureView(DIM_TEXTURE2D, SHAPE_TEXTURE2D, 1u, 1u, 0u, 1u,
                             1u, &first, &last) == VIEW_REJECT_SLICE);
      /* ArraySize 0 */
      CHECK(CheckTextureView(DIM_TEXTURE2D, SHAPE_TEXTURE2D, 0u, 1u, 0u, 0u,
                             1u, &first, &last) == VIEW_REJECT_SLICE);
   }

   /* 5. 按功能规范放开的三项。 */
   {
      unsigned first = 0, last = 0;

      /* 3D：层数取 MipSlice 级的深度 [参考: D3D11_3_FunctionalSpec.htm]。
       * 深度 8 的资源：0 级 8、1 级 4、2 级 2、3 级 1，更深的级仍是 1。 */
      CHECK(TextureViewLayers(SHAPE_TEXTURE3D, 1u, 8u, 0u) == 8u);
      CHECK(TextureViewLayers(SHAPE_TEXTURE3D, 1u, 8u, 1u) == 4u);
      CHECK(TextureViewLayers(SHAPE_TEXTURE3D, 1u, 8u, 2u) == 2u);
      CHECK(TextureViewLayers(SHAPE_TEXTURE3D, 1u, 8u, 3u) == 1u);
      CHECK(TextureViewLayers(SHAPE_TEXTURE3D, 1u, 8u, 5u) == 1u);
      CHECK(TextureViewLayers(SHAPE_TEXTURE3D, 1u, 5u, 1u) == 2u);
      CHECK(TextureViewLayers(SHAPE_TEXTURE3D, 1u, 8u, 32u) == 1u);
      CHECK(TextureViewLayers(SHAPE_TEXTURE3D, 1u, 8u, 0xffffffffu) == 1u);
      /* 非 3D 取 array_size，与 MipSlice 无关 */
      CHECK(TextureViewLayers(SHAPE_TEXTURE2D_ARRAY, 6u, 1u, 3u) == 6u);
      CHECK(TextureViewLayers(SHAPE_TEXTURECUBE_ARRAY, 12u, 1u, 0u) == 12u);
      /* 1 级上 WSize 4 正好用满；改动前按 depth0 = 8 核会放过 WSize 8、越过该级 */
      CHECK(CheckTextureView(DIM_TEXTURE3D, SHAPE_TEXTURE3D, 1u, 4u, 0u, 4u,
                             TextureViewLayers(SHAPE_TEXTURE3D, 1u, 8u, 1u),
                             &first, &last) == VIEW_OK);
      CHECK(first == 0u && last == 3u);
      CHECK(CheckTextureView(DIM_TEXTURE3D, SHAPE_TEXTURE3D, 1u, 4u, 0u, 8u,
                             TextureViewLayers(SHAPE_TEXTURE3D, 1u, 8u, 1u),
                             &first, &last) == VIEW_REJECT_SLICE);
      CHECK(CheckTextureView(DIM_TEXTURE3D, SHAPE_TEXTURE3D, 3u, 4u, 1u, 1u,
                             TextureViewLayers(SHAPE_TEXTURE3D, 1u, 8u, 3u),
                             &first, &last) == VIEW_REJECT_SLICE);
      /* 探针 mk_uav_tex3d 的 4 层单级资源：结果与改动前相同 */
      CHECK(CheckTextureView(DIM_TEXTURE3D, SHAPE_TEXTURE3D, 0u, 1u, 0u, 4u,
                             TextureViewLayers(SHAPE_TEXTURE3D, 1u, 4u, 0u),
                             &first, &last) == VIEW_OK);

      /* 有类型缓冲：R8（1 字节）、R16 / R8G8（2 字节）收下，元素数按格式字节数折
       * [参考: D3D11_3_FunctionalSpec.htm]；开发板判据用这三种格式。 */
      BufferView plan;
      CHECK(CheckBufferView(0u, false, false, 1u, 0u, 256u, 0u, 256u, &plan) ==
            VIEW_OK);
      CHECK(plan.element_size == 1u && plan.size_bytes == 256u);
      CHECK(plan.num_elements == 256u && !plan.raw && !plan.structured);
      CHECK(CheckBufferView(0u, false, false, 2u, 0u, 256u, 3u, 0xffffffffu,
                            &plan) == VIEW_OK);
      CHECK(plan.first_byte == 6u && plan.size_bytes == 250u);
      CHECK(plan.num_elements == 125u);
      CHECK(CheckBufferView(0u, false, false, 2u, 0u, 256u, 0u, 129u, &plan) ==
            VIEW_REJECT_RANGE);
      /* 原始与结构化仍要求 4 字节：步长 2 的结构化拒绝 */
      CHECK(CheckBufferView(0u, true, false, 0u, 2u, 256u, 0u, 16u, &plan) ==
            VIEW_REJECT_FORMAT);
      /* 1 字节有类型视图不能带计数标志 */
      CHECK(CheckBufferView(2u, false, false, 1u, 0u, 256u, 0u, 16u, &plan) ==
            VIEW_REJECT_FLAGS);

      /* 立方体资源（6 面）与立方体数组（12 面）上的 TEXTURE2D 视图：整段、单面、
       * 越界；TEXTURE1D 与 TEXTURE3D 维度在立方体上仍拒绝。 */
      CHECK(CheckTextureView(DIM_TEXTURE2D, SHAPE_TEXTURECUBE, 0u, 1u, 0u, 6u,
                             6u, &first, &last) == VIEW_OK);
      CHECK(first == 0u && last == 5u);
      CHECK(CheckTextureView(DIM_TEXTURE2D, SHAPE_TEXTURECUBE_ARRAY, 0u, 1u, 7u,
                             1u, 12u, &first, &last) == VIEW_OK);
      CHECK(first == 7u && last == 7u);
      CHECK(CheckTextureView(DIM_TEXTURE2D, SHAPE_TEXTURECUBE, 0u, 1u, 5u, 2u,
                             6u, &first, &last) == VIEW_REJECT_SLICE);
      CHECK(CheckTextureView(DIM_TEXTURE1D, SHAPE_TEXTURECUBE, 0u, 1u, 0u, 1u,
                             6u, &first, &last) == VIEW_REJECT_SHAPE);
      CHECK(CheckTextureView(DIM_TEXTURE3D, SHAPE_TEXTURECUBE, 0u, 1u, 0u, 1u,
                             6u, &first, &last) == VIEW_REJECT_SHAPE);
      /* TEXTURECUBE 维度本身仍不是 UAV 维度 */
      CHECK(CheckTextureView(DIM_TEXTURECUBE, SHAPE_TEXTURECUBE, 0u, 1u, 0u, 6u,
                             6u, &first, &last) == VIEW_REJECT_DIMENSION);
   }

   if (g_failures) {
      fprintf(stderr, "UavViewPolicy_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("UavViewPolicy_test: all passed\n");
   return 0;
}
