/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 协作矩阵布局单测与 NIR 构造共用的常量与位运算。
 *
 * 三组输入（f32 4×4×4、s8 4×4×16、u8 4×4×16）的取值公式、每线程的摆放方式
 * (行, 列) → 线程号 ℓ、四个字节与两个半精度的打包，以及由它算出的朴素矩阵乘加。
 * 主机模型（按 ℓ 摆放后洗牌取数）与 check 2 的 NIR 构造都调这里的函数，两边不会
 * 各写一份。
 *
 * 线程号：MMUL 在 4×4 的线程网格上工作，元素 (行, 列) 放在线程 4 × 行 + 列。
 * 8 位整数沿 K 四个字节打包在一个 32 位寄存器里，字节 p 是 K = 组号 × 4 + p。
 */
// 文档：VK-CMD-CMAT

#ifndef PANVK_CMAT_TEST_COMMON_H
#define PANVK_CMAT_TEST_COMMON_H

#include <stdint.h>

#define CMAT_TEST_DIM 4

/* 元素 (行, 列) 所在的线程号。 */
static inline unsigned
cmat_test_lane(unsigned row, unsigned col)
{
   return row * CMAT_TEST_DIM + col;
}

/* f32 4×4×4 的输入：A[i][k] = 4i + k + 1、B[k][j] = 4k + j + 1、
 * C[i][j] = 4i + j。 */
static inline float
cmat_test_f32_a(unsigned i, unsigned k)
{
   return (float)(4 * i + k + 1);
}

static inline float
cmat_test_f32_b(unsigned k, unsigned j)
{
   return (float)(4 * k + j + 1);
}

static inline float
cmat_test_f32_c(unsigned i, unsigned j)
{
   return (float)(4 * i + j);
}

/* s8 4×4×16 的输入：A[i][k] = ((16i + k) mod 13) − 6、
 * B[k][j] = ((4k + j) mod 11) − 5、C = 0。 */
static inline int8_t
cmat_test_s8_a(unsigned i, unsigned k)
{
   return (int8_t)(((16 * i + k) % 13) - 6);
}

static inline int8_t
cmat_test_s8_b(unsigned k, unsigned j)
{
   return (int8_t)(((4 * k + j) % 11) - 5);
}

/* u8 4×4×16 的输入：A[i][k] = 7(16i + k) mod 256、
 * B[k][j] = 5(4k + j) mod 256、C = 0。 */
static inline uint8_t
cmat_test_u8_a(unsigned i, unsigned k)
{
   return (uint8_t)((7u * (16u * i + k)) % 256u);
}

static inline uint8_t
cmat_test_u8_b(unsigned k, unsigned j)
{
   return (uint8_t)((5u * (4u * k + j)) % 256u);
}

/* 四个沿 K 的 8 位整数打包成一个 32 位寄存器（第 p 个在字节 p）。 */
static inline uint32_t
cmat_test_pack_s8x4(int8_t v0, int8_t v1, int8_t v2, int8_t v3)
{
   return (uint32_t)(uint8_t)v0 | ((uint32_t)(uint8_t)v1 << 8) |
          ((uint32_t)(uint8_t)v2 << 16) | ((uint32_t)(uint8_t)v3 << 24);
}

static inline uint32_t
cmat_test_pack_u8x4(uint8_t v0, uint8_t v1, uint8_t v2, uint8_t v3)
{
   return (uint32_t)v0 | ((uint32_t)v1 << 8) | ((uint32_t)v2 << 16) |
          ((uint32_t)v3 << 24);
}

/* 16 个线程上按 ℓ 摆放的 f32 操作数。 */
static inline void
cmat_test_place_f32(float a_lane[16], float b_lane[16])
{
   for (unsigned lane = 0; lane < 16; lane++) {
      unsigned row = lane / CMAT_TEST_DIM;
      unsigned col = lane % CMAT_TEST_DIM;
      a_lane[lane] = cmat_test_f32_a(row, col);
      b_lane[lane] = cmat_test_f32_b(row, col);
   }
}

/* 16 个线程上按 ℓ 摆放的 8 位整数操作数：线程 4r+s 里是 A[r][s + 4p]（p 为字节
 * 号），线程 4s+c 里是 B[s + 4p][c]。 */
static inline void
cmat_test_place_s8(uint32_t a_lane[16], uint32_t b_lane[16])
{
   for (unsigned lane = 0; lane < 16; lane++) {
      unsigned row = lane / CMAT_TEST_DIM;
      unsigned col = lane % CMAT_TEST_DIM;
      a_lane[lane] = cmat_test_pack_s8x4(
         cmat_test_s8_a(row, col + 0), cmat_test_s8_a(row, col + 4),
         cmat_test_s8_a(row, col + 8), cmat_test_s8_a(row, col + 12));
      b_lane[lane] = cmat_test_pack_s8x4(
         cmat_test_s8_b(row + 0, col), cmat_test_s8_b(row + 4, col),
         cmat_test_s8_b(row + 8, col), cmat_test_s8_b(row + 12, col));
   }
}

static inline void
cmat_test_place_u8(uint32_t a_lane[16], uint32_t b_lane[16])
{
   for (unsigned lane = 0; lane < 16; lane++) {
      unsigned row = lane / CMAT_TEST_DIM;
      unsigned col = lane % CMAT_TEST_DIM;
      a_lane[lane] = cmat_test_pack_u8x4(
         cmat_test_u8_a(row, col + 0), cmat_test_u8_a(row, col + 4),
         cmat_test_u8_a(row, col + 8), cmat_test_u8_a(row, col + 12));
      b_lane[lane] = cmat_test_pack_u8x4(
         cmat_test_u8_b(row + 0, col), cmat_test_u8_b(row + 4, col),
         cmat_test_u8_b(row + 8, col), cmat_test_u8_b(row + 12, col));
   }
}

/* 朴素矩阵乘加。 */
static inline void
cmat_test_naive_f32(float d[4][4])
{
   for (unsigned i = 0; i < 4; i++) {
      for (unsigned j = 0; j < 4; j++) {
         float sum = cmat_test_f32_c(i, j);
         for (unsigned k = 0; k < 4; k++)
            sum += cmat_test_f32_a(i, k) * cmat_test_f32_b(k, j);
         d[i][j] = sum;
      }
   }
}

static inline void
cmat_test_naive_s8(int32_t d[4][4])
{
   for (unsigned i = 0; i < 4; i++) {
      for (unsigned j = 0; j < 4; j++) {
         int32_t sum = 0;
         for (unsigned k = 0; k < 16; k++)
            sum += (int32_t)cmat_test_s8_a(i, k) * (int32_t)cmat_test_s8_b(k, j);
         d[i][j] = sum;
      }
   }
}

static inline void
cmat_test_naive_u8(uint32_t d[4][4])
{
   for (unsigned i = 0; i < 4; i++) {
      for (unsigned j = 0; j < 4; j++) {
         uint32_t sum = 0;
         for (unsigned k = 0; k < 16; k++)
            sum += (uint32_t)cmat_test_u8_a(i, k) * (uint32_t)cmat_test_u8_b(k, j);
         d[i][j] = sum;
      }
   }
}

/* 符号扩展一个打包字节。 */
static inline int32_t
cmat_test_s8_byte(uint32_t packed, unsigned p)
{
   int8_t v = (int8_t)((packed >> (8 * p)) & 0xff);
   return v;
}

static inline uint32_t
cmat_test_u8_byte(uint32_t packed, unsigned p)
{
   return (packed >> (8 * p)) & 0xff;
}

/* 模拟第 2 步的取法：按 ℓ 摆放每线程的值，再按 (r, k)、(k, c) 洗牌取 a_k、b_k，
 * 逐 k 乘加。与 panvk_nir_lower_cmat_emul.c 的循环一一对应。 */
static inline void
cmat_test_sim_f32(float d[4][4])
{
   float a_lane[16], b_lane[16];

   cmat_test_place_f32(a_lane, b_lane);

   for (unsigned lane = 0; lane < 16; lane++) {
      unsigned row = lane / CMAT_TEST_DIM;
      unsigned col = lane % CMAT_TEST_DIM;
      float acc = cmat_test_f32_c(row, col);

      for (unsigned k = 0; k < 4; k++) {
         float a_k = a_lane[cmat_test_lane(row, k)];
         float b_k = b_lane[cmat_test_lane(k, col)];
         acc += a_k * b_k;
      }
      d[row][col] = acc;
   }
}

static inline void
cmat_test_sim_s8(int32_t d[4][4])
{
   uint32_t a_lane[16], b_lane[16];

   cmat_test_place_s8(a_lane, b_lane);

   for (unsigned lane = 0; lane < 16; lane++) {
      unsigned row = lane / CMAT_TEST_DIM;
      unsigned col = lane % CMAT_TEST_DIM;
      int32_t acc = 0;

      for (unsigned s = 0; s < 4; s++) {
         uint32_t a_packed = a_lane[cmat_test_lane(row, s)];
         uint32_t b_packed = b_lane[cmat_test_lane(s, col)];
         for (unsigned p = 0; p < 4; p++)
            acc += cmat_test_s8_byte(a_packed, p) *
                   cmat_test_s8_byte(b_packed, p);
      }
      d[row][col] = acc;
   }
}

static inline void
cmat_test_sim_u8(uint32_t d[4][4])
{
   uint32_t a_lane[16], b_lane[16];

   cmat_test_place_u8(a_lane, b_lane);

   for (unsigned lane = 0; lane < 16; lane++) {
      unsigned row = lane / CMAT_TEST_DIM;
      unsigned col = lane % CMAT_TEST_DIM;
      uint32_t acc = 0;

      for (unsigned s = 0; s < 4; s++) {
         uint32_t a_packed = a_lane[cmat_test_lane(row, s)];
         uint32_t b_packed = b_lane[cmat_test_lane(s, col)];
         for (unsigned p = 0; p < 4; p++)
            acc += cmat_test_u8_byte(a_packed, p) *
                   cmat_test_u8_byte(b_packed, p);
      }
      d[row][col] = acc;
   }
}

#endif
