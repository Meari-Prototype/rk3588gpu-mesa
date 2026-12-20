/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * rkjpegd 寄存器写表（vcodec_jpeg.h）的主机单测。
 *
 * 霍夫曼派生表一组的输入是 T.81 表 K.3～K.6 的 BITS，本文件按 T.81 附录 K 另抄
 * 一份，不取库里的缺省表；期望值由参考实现按派生算法独立算出，脚本另与 T.81
 * 图 C.1、C.2、F.15 的 MINCODE、VALPTR 对四张表核过。量化表一组的输入是本机测试
 * 图 libjpeg-turbo testorig.jpg 的两张 DQT（Z 字形次序），由参考实现从文件原样
 * 导出，不手改。码流解析一组的输入是同一张图的前 623 字节（SOI 到 SOS 段末），
 * 同样由参考实现原样导出；4:2:0 带重启标记的图本机没有，后续入口一组用这段头部
 * 加手填的重启间隔代替。
 *
 * 表缓冲一组与寄存器一组的期望取自参考实现第 3、4 节，输入在各组注释里写明。
 * 入口一组用 testorig.jpg 与 ycbcr-444.jpg 的完整 DXVA 输入核对 17 条写表、表缓冲、
 * 出参与逐字段拒绝，期望取自参考实现第 2～6 节。
 * 文档：VID-REG-JPEG
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vcodec_jpeg.h"
#include "vcodec_wtab.h"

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

/* testorig.jpg 的两张 DQT（Z 字形次序，表号 0、1），参考实现 carrays 输出，原样。 */
static const uint16_t jpg_testorig_q0[64] = { 8, 6, 6, 7, 6, 5, 8, 7, 7, 7, 9, 9, 8, 10, 12, 20, 13, 12, 11, 11, 12, 25, 18, 19, 15, 20, 29, 26, 31, 30, 29, 26, 28, 28, 32, 36, 46, 39, 32, 34, 44, 35, 28, 28, 40, 55, 41, 44, 48, 49, 52, 52, 52, 31, 39, 57, 61, 56, 50, 60, 46, 51, 52, 50 };
static const uint16_t jpg_testorig_q1[64] = { 9, 9, 9, 12, 11, 12, 24, 13, 13, 24, 50, 33, 28, 33, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50 };

/* testorig.jpg 的前 623 字节（SOI 到 SOS 段末，熵编码段之前），原样，脚本生成，不手改。 */
static const uint8_t jpg_testorig_head[623] = {
   0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01,
   0x00, 0x01, 0x00, 0x00, 0xFF, 0xDB, 0x00, 0x43, 0x00, 0x08, 0x06, 0x06, 0x07, 0x06, 0x05, 0x08,
   0x07, 0x07, 0x07, 0x09, 0x09, 0x08, 0x0A, 0x0C, 0x14, 0x0D, 0x0C, 0x0B, 0x0B, 0x0C, 0x19, 0x12,
   0x13, 0x0F, 0x14, 0x1D, 0x1A, 0x1F, 0x1E, 0x1D, 0x1A, 0x1C, 0x1C, 0x20, 0x24, 0x2E, 0x27, 0x20,
   0x22, 0x2C, 0x23, 0x1C, 0x1C, 0x28, 0x37, 0x29, 0x2C, 0x30, 0x31, 0x34, 0x34, 0x34, 0x1F, 0x27,
   0x39, 0x3D, 0x38, 0x32, 0x3C, 0x2E, 0x33, 0x34, 0x32, 0xFF, 0xDB, 0x00, 0x43, 0x01, 0x09, 0x09,
   0x09, 0x0C, 0x0B, 0x0C, 0x18, 0x0D, 0x0D, 0x18, 0x32, 0x21, 0x1C, 0x21, 0x32, 0x32, 0x32, 0x32,
   0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
   0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
   0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0xFF, 0xC0,
   0x00, 0x11, 0x08, 0x00, 0x95, 0x00, 0xE3, 0x03, 0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11,
   0x01, 0xFF, 0xC4, 0x00, 0x1F, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
   0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05,
   0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7D, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21,
   0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23,
   0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17,
   0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A,
   0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A,
   0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A,
   0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99,
   0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,
   0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5,
   0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1,
   0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFF, 0xC4, 0x00, 0x1F, 0x01, 0x00, 0x03,
   0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
   0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x11, 0x00,
   0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00,
   0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13,
   0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15,
   0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26, 0x27,
   0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
   0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
   0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88,
   0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6,
   0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4,
   0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE2,
   0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9,
   0xFA, 0xFF, 0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00,
};

/* T.81 表 K.3～K.6 的 BITS（码长 1～16 的码字个数）。 */
static const uint8_t k3_bits[16] = { 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0 };
static const uint8_t k4_bits[16] = { 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0 };
static const uint8_t k5_bits[16] = { 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D };
static const uint8_t k6_bits[16] = { 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77 };

/* ycbcr-444.jpg 的 DQT（Z 字形）与 DHT（BITS 与 HUFFVAL），按 DXVA 结构的表号排列。 */
static const uint16_t jpg_ycbcr444_q0[64] = { 5, 3, 4, 4, 4, 3, 5, 4, 4, 4, 5, 5, 5, 6, 7, 12, 8, 7, 7, 7, 7, 15, 11, 11, 9, 12, 17, 15, 18, 18, 17, 15, 17, 17, 19, 22, 28, 23, 19, 20, 26, 21, 17, 17, 24, 33, 24, 26, 29, 29, 31, 31, 31, 19, 23, 34, 36, 34, 30, 36, 28, 30, 31, 30 };
static const uint16_t jpg_ycbcr444_q1[64] = { 5, 5, 5, 7, 6, 7, 14, 8, 8, 14, 30, 20, 17, 20, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30 };
static const uint8_t jpg_ycbcr444_dc0_bits[16] = { 1, 0, 2, 2, 3, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
static const uint8_t jpg_ycbcr444_dc0_vals[9] = { 5, 1, 4, 2, 8, 3, 6, 7, 9 };
static const uint8_t jpg_ycbcr444_dc1_bits[16] = { 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
static const uint8_t jpg_ycbcr444_dc1_vals[7] = { 4, 6, 3, 7, 8, 9, 5 };
static const uint8_t jpg_ycbcr444_ac0_bits[16] = { 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0 };
static const uint8_t jpg_ycbcr444_ac0_vals[12] = { 4, 0, 1, 3, 33, 49, 2, 17, 34, 97, 18, 81 };
static const uint8_t jpg_ycbcr444_ac1_bits[16] = { 0, 2, 3, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
static const uint8_t jpg_ycbcr444_ac1_vals[9] = { 0, 2, 1, 3, 4, 17, 33, 18, 49 };
/* ycbcr-444.jpg 全文件（Chromium 测试图，99x99 4:4:4），原样，脚本生成，不手改。 */
static const uint8_t jpg_ycbcr444[1889] = {
   0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x01, 0x00, 0x48,
   0x00, 0x48, 0x00, 0x00, 0xFF, 0xFE, 0x00, 0x13, 0x43, 0x72, 0x65, 0x61, 0x74, 0x65, 0x64, 0x20,
   0x77, 0x69, 0x74, 0x68, 0x20, 0x47, 0x49, 0x4D, 0x50, 0xFF, 0xDB, 0x00, 0x43, 0x00, 0x05, 0x03,
   0x04, 0x04, 0x04, 0x03, 0x05, 0x04, 0x04, 0x04, 0x05, 0x05, 0x05, 0x06, 0x07, 0x0C, 0x08, 0x07,
   0x07, 0x07, 0x07, 0x0F, 0x0B, 0x0B, 0x09, 0x0C, 0x11, 0x0F, 0x12, 0x12, 0x11, 0x0F, 0x11, 0x11,
   0x13, 0x16, 0x1C, 0x17, 0x13, 0x14, 0x1A, 0x15, 0x11, 0x11, 0x18, 0x21, 0x18, 0x1A, 0x1D, 0x1D,
   0x1F, 0x1F, 0x1F, 0x13, 0x17, 0x22, 0x24, 0x22, 0x1E, 0x24, 0x1C, 0x1E, 0x1F, 0x1E, 0xFF, 0xDB,
   0x00, 0x43, 0x01, 0x05, 0x05, 0x05, 0x07, 0x06, 0x07, 0x0E, 0x08, 0x08, 0x0E, 0x1E, 0x14, 0x11,
   0x14, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E,
   0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E,
   0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E,
   0x1E, 0x1E, 0x1E, 0xFF, 0xC0, 0x00, 0x11, 0x08, 0x00, 0x63, 0x00, 0x63, 0x03, 0x01, 0x11, 0x00,
   0x02, 0x11, 0x01, 0x03, 0x11, 0x01, 0xFF, 0xC4, 0x00, 0x1C, 0x00, 0x01, 0x00, 0x02, 0x02, 0x03,
   0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x01, 0x04, 0x02, 0x08,
   0x03, 0x06, 0x07, 0x09, 0xFF, 0xC4, 0x00, 0x1F, 0x10, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01,
   0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x01, 0x03, 0x21, 0x31, 0x02,
   0x11, 0x22, 0x61, 0x12, 0x51, 0xFF, 0xC4, 0x00, 0x1A, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
   0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x06, 0x03, 0x07, 0x08, 0x09,
   0x05, 0xFF, 0xC4, 0x00, 0x1C, 0x11, 0x00, 0x02, 0x03, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x01, 0x03, 0x04, 0x11, 0x21, 0x12, 0x31, 0xFF,
   0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00, 0xD7, 0x40, 0xC6,
   0xCA, 0x5E, 0xB2, 0xD5, 0xA4, 0xFC, 0x25, 0x51, 0xA0, 0xC6, 0xCA, 0x53, 0xDA, 0xB4, 0x9A, 0xC2,
   0x8D, 0x06, 0x36, 0x52, 0x9D, 0xD5, 0xA4, 0xD9, 0x54, 0x68, 0x31, 0xB2, 0x94, 0xF6, 0xAD, 0x26,
   0xAA, 0xA3, 0x41, 0x8D, 0x94, 0xA7, 0x75, 0x69, 0x36, 0x58, 0x1A, 0x08, 0x6C, 0xA5, 0x3B, 0xAB,
   0x51, 0xAA, 0xC0, 0xD0, 0x63, 0x65, 0x29, 0xDD, 0x5A, 0x4D, 0xA2, 0x06, 0x83, 0x1B, 0x29, 0x4F,
   0x6A, 0xD4, 0x6B, 0x0A, 0x34, 0x18, 0xD9, 0x4A, 0x77, 0x56, 0x93, 0x68, 0x81, 0xA0, 0xC6, 0xCA,
   0x53, 0xDA, 0xB4, 0x9A, 0xAC, 0x0D, 0x06, 0x36, 0x52, 0x9D, 0xD5, 0xA8, 0xD9, 0x54, 0x60, 0x68,
   0x1B, 0x8E, 0x7F, 0xAE, 0x94, 0xFE, 0x8B, 0xE5, 0xA7, 0x90, 0x6A, 0xAA, 0x72, 0x3C, 0xCC, 0xCF,
   0xE3, 0x22, 0xFC, 0x08, 0x8A, 0xCF, 0x9F, 0x21, 0x8D, 0x94, 0xBE, 0xAC, 0xEA, 0xD2, 0x40, 0x2A,
   0x8D, 0x04, 0x36, 0x52, 0x9E, 0xD5, 0xA4, 0xD9, 0x54, 0x68, 0x31, 0xB2, 0x94, 0xEE, 0xAD, 0x26,
   0xAB, 0x03, 0x41, 0x8D, 0x94, 0xA7, 0x75, 0x6A, 0x36, 0x55, 0x1A, 0x0C, 0x6C, 0xA5, 0x3D, 0xAB,
   0x51, 0xAA, 0xA8, 0xD0, 0x43, 0x65, 0x29, 0xDD, 0x5A, 0x4D, 0xA1, 0x46, 0x83, 0x1B, 0x29, 0x4E,
   0xEA, 0xD4, 0x6A, 0xAA, 0x34, 0x18, 0xD9, 0x4A, 0x7B, 0x56, 0x93, 0x65, 0x51, 0x90, 0xC6, 0xCA,
   0x53, 0xBA, 0xB4, 0x9A, 0xAA, 0x8D, 0x06, 0x36, 0x52, 0x9D, 0xD5, 0xA4, 0xD9, 0x54, 0x64, 0x68,
   0x39, 0xE3, 0x9F, 0x7A, 0x6F, 0x19, 0x4F, 0xE8, 0xD1, 0x2D, 0x3C, 0x83, 0x55, 0x52, 0x09, 0x9B,
   0xC6, 0xF1, 0xB1, 0x60, 0x88, 0x2E, 0xBA, 0xCA, 0x3D, 0x4F, 0xF4, 0xF6, 0x91, 0x08, 0x2E, 0x2B,
   0x34, 0x94, 0x31, 0xB2, 0x97, 0xD2, 0xDD, 0x5A, 0x8E, 0x70, 0xAA, 0x36, 0x18, 0xD9, 0x4A, 0x77,
   0x56, 0x93, 0x55, 0x51, 0xA0, 0xC6, 0xCA, 0x53, 0xDA, 0x75, 0x1B, 0x42, 0x8C, 0x86, 0x36, 0x52,
   0x9D, 0xD5, 0xA8, 0xD5, 0x54, 0x68, 0x21, 0xB2, 0x94, 0xEE, 0xAD, 0x46, 0xD1, 0x03, 0x41, 0x8D,
   0x94, 0xA7, 0xB5, 0x69, 0x35, 0x58, 0x1B, 0x0C, 0x6C, 0xA5, 0x3B, 0xAB, 0x51, 0xB2, 0xA8, 0xC8,
   0x63, 0x65, 0x29, 0xDD, 0x5A, 0x8D, 0x55, 0x46, 0x83, 0x1B, 0x29, 0x4F, 0x6A, 0xD2, 0x6C, 0xB0,
   0x32, 0x34, 0x0D, 0xC7, 0x3F, 0xD7, 0x4A, 0x7F, 0x46, 0x89, 0x69, 0xE4, 0x1A, 0xAA, 0x90, 0x4C,
   0xCC, 0xCD, 0xE3, 0x23, 0xA2, 0x74, 0x5D, 0x75, 0x86, 0x13, 0x3E, 0xDA, 0x5A, 0x20, 0xEA, 0xEB,
   0x28, 0x75, 0x3F, 0xD3, 0xDA, 0x44, 0x20, 0xB8, 0xAF, 0xC3, 0x54, 0xC3, 0x1B, 0x29, 0x7D, 0x01,
   0xD5, 0xA4, 0xE5, 0xF1, 0x03, 0x41, 0x8D, 0x94, 0xA7, 0x74, 0xE9, 0x36, 0x55, 0x1A, 0x0C, 0x6C,
   0xA5, 0x3B, 0xAB, 0x49, 0xAC, 0x28, 0xD0, 0x63, 0x65, 0x29, 0xED, 0x3A, 0x4D, 0x55, 0x46, 0x83,
   0x1B, 0x29, 0x4E, 0xE9, 0xD2, 0x6C, 0xAA, 0x34, 0x10, 0xD9, 0x4A, 0x77, 0x56, 0x93, 0x65, 0x51,
   0xA0, 0xC6, 0xCA, 0x53, 0xDA, 0x75, 0x1A, 0xC2, 0x8D, 0x06, 0x36, 0x52, 0x9D, 0xD5, 0xA8, 0xDA,
   0x14, 0x64, 0x68, 0x1B, 0x8E, 0x7D, 0x76, 0xA5, 0x3F, 0xA3, 0x44, 0xB4, 0xF2, 0x0D, 0x55, 0x48,
   0x22, 0x66, 0x66, 0xF1, 0xB1, 0x1D, 0x53, 0xA2, 0xEB, 0xAC, 0x30, 0x99, 0xF6, 0xD2, 0xD1, 0x07,
   0x57, 0x58, 0x61, 0x33, 0xED, 0xA5, 0xA2, 0x0E, 0xAE, 0xB0, 0xFE, 0xA7, 0xFA, 0x7B, 0x48, 0x84,
   0x15, 0x15, 0xF8, 0x78, 0x08, 0x43, 0x65, 0x2F, 0x6A, 0x6A, 0xD2, 0x72, 0x88, 0x81, 0xA0, 0xC6,
   0xCA, 0x53, 0xDA, 0xB4, 0x9A, 0xAA, 0x8D, 0x06, 0x36, 0x52, 0x9D, 0xD5, 0xA4, 0xD5, 0x54, 0x68,
   0x31, 0xB2, 0x94, 0xEE, 0x9D, 0x26, 0xCA, 0xA3, 0x41, 0x0D, 0x94, 0xA7, 0xB5, 0x69, 0x35, 0x55,
   0x1A, 0x0C, 0x6C, 0xA5, 0x3B, 0xAB, 0x49, 0xB2, 0xA8, 0xD0, 0x63, 0x65, 0x29, 0xDD, 0x5A, 0x4D,
   0x55, 0x46, 0x05, 0x81, 0xB9, 0xE7, 0xD7, 0xC5, 0x3F, 0xA3, 0x44, 0xB4, 0xF2, 0x0D, 0x95, 0x49,
   0x22, 0x66, 0x66, 0xF1, 0xB1, 0x1D, 0x57, 0xA2, 0xEB, 0xAC, 0x30, 0x99, 0xF6, 0xD2, 0x91, 0x06,
   0xD7, 0x58, 0x59, 0x33, 0xED, 0xA6, 0x22, 0x0F, 0xAE, 0xB0, 0xB2, 0xA7, 0xDB, 0x4B, 0x44, 0x1D,
   0x5D, 0x65, 0x0E, 0xA7, 0xFA, 0x7B, 0x48, 0x84, 0x15, 0x15, 0xF8, 0x79, 0x70, 0x63, 0x65, 0x2F,
   0x54, 0x6A, 0xD4, 0x71, 0xF5, 0x51, 0xA0, 0x86, 0xCA, 0x53, 0xBA, 0xB5, 0x1A, 0xAA, 0x8D, 0x06,
   0x36, 0x52, 0x9E, 0xD5, 0xA4, 0xD9, 0x54, 0x64, 0x31, 0xB2, 0x94, 0xEE, 0xAD, 0x26, 0xAA, 0xA3,
   0x61, 0x8D, 0x94, 0xA7, 0x75, 0x6A, 0x36, 0x55, 0x1A, 0x0C, 0x6C, 0xA5, 0x3D, 0xAB, 0x51, 0xAA,
   0xC0, 0xC0, 0xB0, 0x37, 0x1C, 0xFA, 0xF8, 0xA7, 0xF4, 0x68, 0x96, 0x9E, 0x41, 0xB2, 0xA9, 0x24,
   0x4C, 0xCC, 0xDE, 0x36, 0x23, 0x22, 0x74, 0x55, 0x75, 0x86, 0x13, 0x3E, 0xDA, 0x52, 0x20, 0xEA,
   0xEB, 0x0B, 0x26, 0x7D, 0xB4, 0xC4, 0x41, 0xD5, 0xD6, 0x16, 0x54, 0xFB, 0x69, 0x68, 0x83, 0xAB,
   0xAC, 0x30, 0x99, 0xF6, 0xD2, 0xD1, 0x07, 0xD7, 0x58, 0x7F, 0x53, 0xFD, 0x3D, 0xA4, 0x42, 0x0A,
   0x8A, 0xFC, 0x3A, 0xE0, 0x63, 0x65, 0x2E, 0xF9, 0xAB, 0x49, 0xC5, 0xD5, 0x46, 0x43, 0x1B, 0x29,
   0x4E, 0xEA, 0xD2, 0x6A, 0xAA, 0x34, 0x18, 0xD9, 0x4A, 0x77, 0x56, 0xA3, 0x55, 0x51, 0xA0, 0xC6,
   0xCA, 0x53, 0xDA, 0xB4, 0x9B, 0x42, 0x8D, 0x06, 0x36, 0x52, 0x9D, 0xD3, 0xA4, 0xD5, 0x54, 0x64,
   0x58, 0x1B, 0x8E, 0x7D, 0x7C, 0x53, 0xFA, 0x34, 0x4B, 0x4F, 0x20, 0xD9, 0x54, 0x92, 0x26, 0x66,
   0x6F, 0x1B, 0x11, 0x91, 0x7A, 0x2A, 0xBA, 0xC3, 0x09, 0x9F, 0x6D, 0x29, 0x10, 0x75, 0x75, 0x85,
   0x93, 0x3E, 0xDA, 0x5A, 0x20, 0xEA, 0xEB, 0x0B, 0x2A, 0x7D, 0xB4, 0xC4, 0x41, 0xD5, 0xD6, 0x18,
   0x4C, 0xFB, 0x69, 0x68, 0x83, 0xAB, 0xAC, 0x2C, 0x99, 0xF6, 0xD2, 0xD1, 0x07, 0xD7, 0x59, 0x43,
   0xA9, 0xFE, 0x9E, 0xD2, 0x61, 0x05, 0xC5, 0x7E, 0x16, 0x43, 0x1B, 0x29, 0x74, 0xED, 0x5A, 0x8E,
   0x1A, 0xAA, 0x34, 0x18, 0xD9, 0x4A, 0x7B, 0x56, 0xA3, 0x55, 0x51, 0xA0, 0xC6, 0xCA, 0x53, 0xBA,
   0x75, 0x1B, 0x2C, 0x0D, 0x06, 0x36, 0x52, 0x9D, 0xD5, 0xA8, 0xD6, 0x14, 0x64, 0x58, 0x1B, 0x9E,
   0x7D, 0x76, 0xA5, 0x3F, 0xA3, 0x44, 0xCC, 0xF2, 0x0D, 0x95, 0x49, 0x22, 0x66, 0x66, 0xF1, 0xB1,
   0x19, 0x57, 0xBF, 0xA2, 0xAB, 0xAC, 0x30, 0x99, 0xF6, 0xD2, 0x91, 0x07, 0x57, 0x58, 0x59, 0x53,
   0xED, 0xA5, 0xA2, 0x0E, 0xAE, 0xB0, 0xC2, 0x67, 0xDB, 0x4C, 0x44, 0x1D, 0x5D, 0x61, 0x64, 0xCF,
   0xB6, 0x96, 0x88, 0x3A, 0xBA, 0xC2, 0xCA, 0x9F, 0x6D, 0x2D, 0x10, 0x75, 0x75, 0x85, 0x93, 0x3E,
   0xDA, 0x5A, 0x20, 0xFA, 0xEB, 0x28, 0x75, 0x3F, 0xD3, 0xDA, 0x4C, 0x20, 0xA8, 0xAC, 0xEE, 0xE1,
   0x8D, 0x94, 0xA8, 0xB5, 0x69, 0x38, 0x2A, 0xA8, 0xD0, 0x63, 0x65, 0x29, 0xDD, 0x5A, 0x8D, 0x95,
   0x46, 0x83, 0x1B, 0x29, 0x4F, 0x6A, 0xD2, 0x6A, 0xAA, 0x30, 0x2C, 0x0D, 0xCF, 0x3E, 0xBD, 0x32,
   0x9E, 0xD1, 0xA2, 0x66, 0x79, 0x06, 0xCA, 0xA6, 0x44, 0x4C, 0xCC, 0xDE, 0x36, 0x22, 0xAA, 0xF6,
   0x7B, 0x22, 0xAB, 0xAC, 0x30, 0x99, 0xF6, 0xD2, 0xD1, 0x07, 0x57, 0x58, 0x61, 0x53, 0xED, 0xA5,
   0xA2, 0x0E, 0xAE, 0xB0, 0xB2, 0x67, 0xDB, 0x4B, 0x44, 0x1D, 0x5D, 0x61, 0x64, 0xCF, 0xB6, 0x98,
   0x88, 0x3A, 0xBA, 0xC2, 0xC9, 0x9F, 0x6D, 0x2D, 0x10, 0x75, 0x75, 0x86, 0x13, 0x3E, 0xDA, 0x5A,
   0x20, 0xEA, 0xEB, 0x0B, 0x26, 0x7D, 0xB4, 0xB4, 0x41, 0xD5, 0xD6, 0x50, 0xEA, 0x7F, 0xA7, 0xB4,
   0x88, 0x41, 0x71, 0x5F, 0x87, 0xB2, 0x06, 0x36, 0x52, 0x36, 0xAD, 0x27, 0x9F, 0x55, 0x46, 0x83,
   0x1B, 0x29, 0x4E, 0xEA, 0xD2, 0x6B, 0x0A, 0x30, 0x2C, 0x0D, 0xCF, 0x3E, 0xBA, 0x9F, 0xD1, 0xA2,
   0x66, 0x79, 0x06, 0xCA, 0xA6, 0x64, 0x4C, 0xCC, 0xDE, 0x35, 0x32, 0x22, 0xAF, 0x7D, 0x91, 0x55,
   0xD6, 0x16, 0x54, 0xFF, 0x00, 0xA9, 0x68, 0x83, 0xAB, 0xAC, 0x30, 0xA9, 0xF6, 0xD2, 0xD1, 0x07,
   0x57, 0x58, 0x59, 0x33, 0xED, 0xA5, 0xA2, 0x0E, 0xAE, 0xB0, 0xB2, 0x67, 0xDB, 0x4C, 0x44, 0x1D,
   0x5D, 0x61, 0x85, 0x4F, 0xB6, 0x96, 0x88, 0x3A, 0xBA, 0xC2, 0xC9, 0x9F, 0x6D, 0x2D, 0x10, 0x75,
   0x75, 0x85, 0x93, 0x3E, 0xDA, 0x5A, 0x20, 0xEA, 0xEB, 0x0B, 0x26, 0x7D, 0xB4, 0xB4, 0x41, 0xD5,
   0xD6, 0x50, 0xEA, 0x7F, 0xA7, 0xB4, 0x88, 0x41, 0x71, 0x5F, 0x86, 0xC8, 0x86, 0x36, 0x52, 0x89,
   0xD5, 0xA4, 0xF3, 0xA2, 0xA8, 0xC8, 0xA3, 0xB7, 0x2D, 0xEB, 0xD2, 0x9F, 0xD1, 0xA2, 0x66, 0x79,
   0x06, 0xCA, 0xA6, 0x64, 0x4C, 0xDC, 0xB7, 0x8D, 0x88, 0x8A, 0xBD, 0x9E, 0xC8, 0xAA, 0xEB, 0x0C,
   0x2A, 0x7F, 0xD4, 0xB4, 0x41, 0xD5, 0xD6, 0x16, 0x54, 0xFB, 0x69, 0x68, 0x83, 0xAB, 0xAC, 0x2C,
   0x99, 0xF6, 0xD2, 0xD1, 0x07, 0x57, 0x58, 0x61, 0x33, 0xED, 0xA5, 0xA2, 0x0E, 0xAE, 0xB0, 0xB2,
   0x67, 0xDB, 0x4C, 0x44, 0x1D, 0x5D, 0x61, 0x64, 0xCF, 0xB6, 0x96, 0x88, 0x3A, 0xBA, 0xC2, 0xC9,
   0x9F, 0x6D, 0x2D, 0x10, 0x75, 0x75, 0x85, 0x95, 0x3F, 0xEA, 0x5A, 0x20, 0xEA, 0xEB, 0x0C, 0x26,
   0x7D, 0xB4, 0xB4, 0x41, 0xD5, 0xD6, 0x1F, 0xD4, 0xFF, 0x00, 0x4F, 0x69, 0x10, 0x82, 0xE2, 0xBF,
   0x0D, 0xBE, 0x14, 0x76, 0xE5, 0xBD, 0x76, 0xA5, 0xC7, 0xB4, 0x68, 0x99, 0x9E, 0x41, 0xE6, 0xC5,
   0x53, 0x39, 0xE5, 0x66, 0x6F, 0x1A, 0x99, 0x11, 0x56, 0x66, 0x7B, 0x22, 0x6B, 0xAC, 0x30, 0xA9,
   0xF6, 0xD2, 0xD1, 0x07, 0x57, 0x58, 0x59, 0x33, 0xED, 0xA5, 0xA2, 0x0F, 0xAE, 0xB0, 0xB2, 0x67,
   0xDB, 0x4B, 0x44, 0x1D, 0x5D, 0x61, 0x85, 0x4F, 0xB6, 0x96, 0x88, 0x3A, 0xBA, 0xC2, 0xC9, 0x9F,
   0xF5, 0x2D, 0x10, 0x75, 0x75, 0x85, 0x93, 0x3E, 0xDA, 0x62, 0x20, 0xEA, 0xEB, 0x0B, 0x26, 0x7D,
   0xB4, 0xB4, 0x41, 0xD5, 0xD6, 0x18, 0x54, 0xFB, 0x69, 0x68, 0x83, 0xAB, 0xAC, 0x2C, 0x99, 0xF6,
   0xD2, 0xD1, 0x07, 0x57, 0x58, 0x59, 0x33, 0xFE, 0xA5, 0xA2, 0x0E, 0xAE, 0xB2, 0x87, 0x53, 0xFD,
   0x3D, 0xA4, 0xC2, 0x0B, 0x8A, 0xFC, 0x37, 0x62, 0x7A, 0xE5, 0x99, 0xA9, 0xBC, 0x5C, 0x15, 0x7D,
   0x9F, 0x4F, 0x32, 0x24, 0x06, 0x95, 0xD3, 0xDD, 0xA5, 0x24, 0x0E, 0xAE, 0x02, 0xC9, 0x77, 0xBB,
   0x4B, 0xAE, 0x07, 0x57, 0x01, 0x64, 0xF4, 0xFF, 0x00, 0xEA, 0x5A, 0x40, 0xEA, 0xE2, 0x02, 0xCA,
   0xE9, 0xFF, 0x00, 0xD4, 0xC4, 0x81, 0xF5, 0xC4, 0x06, 0x13, 0xD3, 0xFF, 0x00, 0xA9, 0x69, 0x03,
   0x6B, 0x88, 0x0B, 0x27, 0xA7, 0xBB, 0x4B, 0x48, 0x1D, 0x5C, 0x40, 0x59, 0x5D, 0x3D, 0xDA, 0x5A,
   0x40, 0xFA, 0xE2, 0x02, 0xC9, 0x77, 0xBB, 0x4B, 0x48, 0x1D, 0x5C, 0x40, 0x61, 0x3D, 0x3D, 0xDA,
   0x5A, 0x40, 0xEA, 0xE0, 0x2C, 0x9E, 0x9E, 0xED, 0x2D, 0x20, 0x75, 0x70, 0x16, 0x4F, 0x4F, 0x76,
   0x98, 0x90, 0x3A, 0xB8, 0x28, 0x75, 0xD3, 0xFF, 0x00, 0x4F, 0x69, 0x11, 0x02, 0xA2, 0x0F, 0xFF,
   0xD9,
};

/* 逐项比较派生表的 16 项；Name 是表名，出错时写出下标、实际值与期望。 */
static void
check_min_code (const char *Name, const uint16_t Got[16], const uint16_t Exp[16])
{
   for (uint32_t j = 0; j < 16u; j++)
      CHECK(Got[j] == Exp[j], "%s MinCode[%u] = 0x%04X, expected 0x%04X",
            Name, j, Got[j], Exp[j]);
}

static void
check_acc (const char *Name, const uint8_t Got[16], const uint8_t Exp[16])
{
   for (uint32_t j = 0; j < 16u; j++)
      CHECK(Got[j] == Exp[j], "%s Acc[%u] = %u, expected %u", Name, j, Got[j], Exp[j]);
}

/* 表 K.3：16 项全核（参考实现 §1）。 */
static void
case_huff_k3 (void)
{
   static const uint16_t ExpMin[16] = {
      0xFF80, 0x0000, 0x0002, 0x000E, 0x001E, 0x003E, 0x007E, 0x00FE,
      0x01FE, 0x03FE, 0x07FC, 0x0FF8, 0x1FF0, 0x3FE0, 0x7FC0, 0xFF80,
   };
   static const uint8_t ExpAcc[16] = { 0, 1, 6, 7, 8, 9, 10, 11, 12, 12, 12, 12, 12, 12, 12, 12 };
   uint16_t MinCode[16];
   uint8_t Acc[16];

   memset(MinCode, 0xCC, sizeof(MinCode));
   memset(Acc, 0xCC, sizeof(Acc));
   vcodec_jpeg_huff_derive(k3_bits, MinCode, Acc);
   check_min_code("K.3", MinCode, ExpMin);
   check_acc("K.3", Acc, ExpAcc);
}

/* 表 K.4：MinCode 核 0、2、12、15 四项，Acc 全核（参考实现 §1）。 */
static void
case_huff_k4 (void)
{
   static const uint8_t ExpAcc[16] = { 0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 12, 12, 12, 12, 12 };
   uint16_t MinCode[16];
   uint8_t Acc[16];

   vcodec_jpeg_huff_derive(k4_bits, MinCode, Acc);
   CHECK(MinCode[0] == 0xFFE0u, "K.4 MinCode[0] = 0x%04X, expected 0xFFE0", MinCode[0]);
   CHECK(MinCode[2] == 0x0006u, "K.4 MinCode[2] = 0x%04X, expected 0x0006", MinCode[2]);
   CHECK(MinCode[12] == 0x1FFCu, "K.4 MinCode[12] = 0x%04X, expected 0x1FFC", MinCode[12]);
   CHECK(MinCode[15] == 0xFFE0u, "K.4 MinCode[15] = 0x%04X, expected 0xFFE0", MinCode[15]);
   check_acc("K.4", Acc, ExpAcc);
}

/* 表 K.5：16 项全核（参考实现 §1）。码长 16 有 125 个码字，MinCode[0] 是
 * 0xFF82 + 125 − 1 截成 16 位。 */
static void
case_huff_k5 (void)
{
   static const uint16_t ExpMin[16] = {
      0xFFFE, 0x0000, 0x0004, 0x000A, 0x001A, 0x003A, 0x0078, 0x00F8,
      0x01F6, 0x03F6, 0x07F6, 0x0FF4, 0x1FF0, 0x3FE0, 0x7FC0, 0xFF82,
   };
   static const uint8_t ExpAcc[16] = { 0, 2, 3, 6, 9, 11, 15, 18, 23, 28, 32, 36, 36, 36, 37, 162 };
   uint16_t MinCode[16];
   uint8_t Acc[16];

   vcodec_jpeg_huff_derive(k5_bits, MinCode, Acc);
   check_min_code("K.5", MinCode, ExpMin);
   check_acc("K.5", Acc, ExpAcc);
}

/* 表 K.6：MinCode 核 4、14、15 三项，Acc 核 13、15 两项（参考实现 §1）。 */
static void
case_huff_k6 (void)
{
   uint16_t MinCode[16];
   uint8_t Acc[16];

   vcodec_jpeg_huff_derive(k6_bits, MinCode, Acc);
   CHECK(MinCode[4] == 0x0018u, "K.6 MinCode[4] = 0x%04X, expected 0x0018", MinCode[4]);
   CHECK(MinCode[14] == 0x7FC2u, "K.6 MinCode[14] = 0x%04X, expected 0x7FC2", MinCode[14]);
   CHECK(MinCode[15] == 0xFF88u, "K.6 MinCode[15] = 0x%04X, expected 0xFF88", MinCode[15]);
   CHECK(Acc[13] == 41u, "K.6 Acc[13] = %u, expected 41", Acc[13]);
   CHECK(Acc[15] == 162u, "K.6 Acc[15] = %u, expected 162", Acc[15]);
}

/* testorig.jpg 的两张 DQT 转光栅：核光栅前 8 项（参考实现 §3）；Z 字形前 8 项
 * 先核一遍，确认嵌入的数组就是脚本导出的那张。 */
static void
case_qtbl_raster (void)
{
   static const uint16_t ExpZz0[8] = { 8, 6, 6, 7, 6, 5, 8, 7 };
   static const uint16_t ExpRaster0[8] = { 8, 6, 5, 8, 12, 20, 26, 31 };
   static const uint16_t ExpRaster1[8] = { 9, 9, 12, 24, 50, 50, 50, 50 };
   uint16_t Raster[64];

   for (uint32_t i = 0; i < 8u; i++)
      CHECK(jpg_testorig_q0[i] == ExpZz0[i], "testorig q0 zigzag[%u] = %u, expected %u",
            i, jpg_testorig_q0[i], ExpZz0[i]);

   memset(Raster, 0, sizeof(Raster));
   vcodec_jpeg_qtbl_raster(jpg_testorig_q0, Raster);
   for (uint32_t i = 0; i < 8u; i++)
      CHECK(Raster[i] == ExpRaster0[i], "testorig q0 raster[%u] = %u, expected %u",
            i, Raster[i], ExpRaster0[i]);
   /* Z 字形最后一项与光栅最后一项是同一位置（63）。 */
   CHECK(Raster[63] == jpg_testorig_q0[63], "testorig q0 raster[63] = %u, expected %u",
         Raster[63], jpg_testorig_q0[63]);

   memset(Raster, 0, sizeof(Raster));
   vcodec_jpeg_qtbl_raster(jpg_testorig_q1, Raster);
   for (uint32_t i = 0; i < 8u; i++)
      CHECK(Raster[i] == ExpRaster1[i], "testorig q1 raster[%u] = %u, expected %u",
            i, Raster[i], ExpRaster1[i]);
}

/* 原因码 0～15 的短名是原因码名去掉前缀 VCODEC_JPEG_ / VCODEC_JPEG_REJ_；
 * 16（REJ_TOTAL）与更大的码回 "?"。 */
static void
case_reason_name (void)
{
   static const struct {
      uint32_t    Code;
      const char *Name;
   } Exp[] = {
      { VCODEC_JPEG_OK, "OK" },
      { VCODEC_JPEG_REJ_POINTER, "POINTER" },
      { VCODEC_JPEG_REJ_COMPONENTS, "COMPONENTS" },
      { VCODEC_JPEG_REJ_BIT_DEPTH, "BIT_DEPTH" },
      { VCODEC_JPEG_REJ_SIZE, "SIZE" },
      { VCODEC_JPEG_REJ_SAMPLING, "SAMPLING" },
      { VCODEC_JPEG_REJ_OUTPUT, "OUTPUT" },
      { VCODEC_JPEG_REJ_MULTI_SCAN, "MULTI_SCAN" },
      { VCODEC_JPEG_REJ_ALIGN, "ALIGN" },
      { VCODEC_JPEG_REJ_SCAN, "SCAN" },
      { VCODEC_JPEG_REJ_SOS_PARAM, "SOS_PARAM" },
      { VCODEC_JPEG_REJ_SOF, "SOF" },
      { VCODEC_JPEG_REJ_QTABLE, "QTABLE" },
      { VCODEC_JPEG_REJ_HUFFMAN, "HUFFMAN" },
      { VCODEC_JPEG_REJ_STREAM_TAIL, "STREAM_TAIL" },
      { VCODEC_JPEG_REJ_WTAB, "WTAB" },
      { VCODEC_JPEG_REJ_TOTAL, "?" },
      { 0xFFFFFFFFu, "?" },
   };

   for (uint32_t i = 0; i < sizeof(Exp) / sizeof(Exp[0]); i++) {
      const char *Got = vcodec_jpeg_reason_name(Exp[i].Code);
      CHECK(Got != NULL && strcmp(Got, Exp[i].Name) == 0,
            "reason_name(%u) = %s, expected %s", Exp[i].Code, Got ? Got : "(null)", Exp[i].Name);
   }
}

/*
 * 码流解析一组（参考实现 §2）。testorig.jpg 全文件 5770 字节，SOS 在 609，熵编码
 * 段起于 623，EOI 在末尾两字节。单测只嵌入前 623 字节：[623, 5768) 填 0 代替熵
 * 编码数据（全 0 里没有 FF，不影响往前找 EOI），[5768] = FF、[5769] = D9。
 * 缓冲按 5800 字节留出补 EOI 的余量。
 */
#define TESTORIG_LEN   5770u
#define TESTORIG_SOS   609u
#define TESTORIG_E     623u
#define TESTORIG_CAP   5800u

static uint8_t stream_buf[TESTORIG_CAP];

static void
make_testorig (uint8_t *Buf)
{
   memset(Buf, 0, TESTORIG_CAP);
   memcpy(Buf, jpg_testorig_head, sizeof(jpg_testorig_head));
   Buf[TESTORIG_LEN - 2u] = 0xFFu;
   Buf[TESTORIG_LEN - 1u] = 0xD9u;
}

/* 出错结构的原因码、字段名与取值逐项核。 */
static void
check_err (const char *Name, uint32_t Ret, const VCODEC_JPEG_ERROR *Err, uint32_t Code,
           const char *Field, uint32_t Value)
{
   CHECK(Ret == Code, "%s ret = %u, expected %u", Name, Ret, Code);
   CHECK(Err->Code == Code, "%s Err.Code = %u, expected %u", Name, Err->Code, Code);
   CHECK(Err->Field != NULL && strcmp(Err->Field, Field) == 0, "%s Err.Field = %s, expected %s",
         Name, Err->Field ? Err->Field : "(null)", Field);
   CHECK(Err->Value == Value, "%s Err.Value = %u, expected %u", Name, Err->Value, Value);
}

/* testorig 的 SOS：三分量，亮度用表 0、两个色度用表 1，基线的 Ss/Se/AhAl。 */
static void
case_sos_parse (void)
{
   static const uint8_t ExpCs[3] = { 1, 2, 3 };
   static const uint8_t ExpTdTa[3] = { 0x00, 0x11, 0x11 };
   VCODEC_JPEG_SOS Sos;
   VCODEC_JPEG_ERROR Err;

   make_testorig(stream_buf);
   memset(&Sos, 0xCC, sizeof(Sos));
   memset(&Err, 0, sizeof(Err));
   uint32_t Ret = vcodec_jpeg_sos_parse(stream_buf, TESTORIG_LEN, TESTORIG_SOS, &Sos, &Err);
   CHECK(Ret == VCODEC_JPEG_OK, "sos_parse(609) ret = %u, expected OK", Ret);
   CHECK(Sos.Ls == 12u, "sos Ls = %u, expected 12", Sos.Ls);
   CHECK(Sos.Ns == 3u, "sos Ns = %u, expected 3", Sos.Ns);
   for (uint32_t j = 0; j < 3u; j++) {
      CHECK(Sos.Cs[j] == ExpCs[j], "sos Cs[%u] = %u, expected %u", j, Sos.Cs[j], ExpCs[j]);
      CHECK(Sos.TdTa[j] == ExpTdTa[j], "sos TdTa[%u] = 0x%02X, expected 0x%02X",
            j, Sos.TdTa[j], ExpTdTa[j]);
   }
   CHECK(Sos.Ss == 0u, "sos Ss = %u, expected 0", Sos.Ss);
   CHECK(Sos.Se == 63u, "sos Se = %u, expected 63", Sos.Se);
   CHECK(Sos.AhAl == 0u, "sos AhAl = %u, expected 0", Sos.AhAl);
   CHECK(Sos.EntropyOffset == TESTORIG_E, "sos EntropyOffset = %u, expected 623",
         Sos.EntropyOffset);
}

/* 三种读不出 SOS 的情况：偏移处不是 FF DA；段越出缓冲；偏移 + 4 越出缓冲。 */
static void
case_sos_reject (void)
{
   VCODEC_JPEG_SOS Sos;
   VCODEC_JPEG_ERROR Err;
   uint32_t Ret;

   make_testorig(stream_buf);

   memset(&Err, 0, sizeof(Err));
   Ret = vcodec_jpeg_sos_parse(stream_buf, TESTORIG_LEN, 608u, &Sos, &Err);
   check_err("sos_parse(608)", Ret, &Err, VCODEC_JPEG_REJ_SCAN, "sos.marker",
             ((uint32_t)stream_buf[608] << 8) | stream_buf[609]);

   memset(&Err, 0, sizeof(Err));
   Ret = vcodec_jpeg_sos_parse(stream_buf, 620u, TESTORIG_SOS, &Sos, &Err);
   check_err("sos_parse(len 620)", Ret, &Err, VCODEC_JPEG_REJ_SCAN, "sos.length", 12u);

   memset(&Err, 0, sizeof(Err));
   Ret = vcodec_jpeg_sos_parse(stream_buf, TESTORIG_LEN, 5768u, &Sos, &Err);
   check_err("sos_parse(5768)", Ret, &Err, VCODEC_JPEG_REJ_SCAN, "pp.scan_offset", 5768u);
}

/* 核 SOF 的分量：testorig 是 4:2:0，(C,H,V) = (1,2,2)、(2,1,1)、(3,1,1)。 */
static void
check_sof_420 (const char *Name, const VCODEC_JPEG_SOF *Sof)
{
   static const uint8_t ExpC[3] = { 1, 2, 3 };
   static const uint8_t ExpH[3] = { 2, 1, 1 };
   static const uint8_t ExpV[3] = { 2, 1, 1 };

   CHECK(Sof->Marker == 0xC0u, "%s Marker = 0x%02X, expected 0xC0", Name, Sof->Marker);
   CHECK(Sof->Precision == 8u, "%s Precision = %u, expected 8", Name, Sof->Precision);
   CHECK(Sof->Nf == 3u, "%s Nf = %u, expected 3", Name, Sof->Nf);
   for (uint32_t i = 0; i < 3u; i++)
      CHECK(Sof->C[i] == ExpC[i] && Sof->H[i] == ExpH[i] && Sof->V[i] == ExpV[i],
            "%s comp %u = (%u,%u,%u), expected (%u,%u,%u)", Name, i,
            Sof->C[i], Sof->H[i], Sof->V[i], ExpC[i], ExpH[i], ExpV[i]);
}

/* SOF 逐段走读：原图；SOI 后插一段内容含 FF C0 的 APP1，仍取到真 SOF；缓冲不从
 * SOI 起与走读越过 ScanOffset 时回 0。 */
static void
case_sof_walk (void)
{
   /* 一段 APP1：段长 8，内容 FF C0 00 11 08 00 形似 SOF0 的开头。 */
   static const uint8_t App1[10] = { 0xFF, 0xE1, 0x00, 0x08, 0xFF, 0xC0, 0x00, 0x11, 0x08, 0x00 };
   static uint8_t Shifted[TESTORIG_E + sizeof(App1)];
   VCODEC_JPEG_SOF Sof;
   uint32_t Ret;

   make_testorig(stream_buf);
   memset(&Sof, 0xCC, sizeof(Sof));
   Ret = vcodec_jpeg_sof_walk(stream_buf, TESTORIG_SOS, &Sof);
   CHECK(Ret == 1u, "sof_walk(609) = %u, expected 1", Ret);
   check_sof_420("sof_walk(609)", &Sof);

   memcpy(Shifted, jpg_testorig_head, 2);
   memcpy(Shifted + 2, App1, sizeof(App1));
   memcpy(Shifted + 2 + sizeof(App1), jpg_testorig_head + 2, sizeof(jpg_testorig_head) - 2u);
   memset(&Sof, 0xCC, sizeof(Sof));
   Ret = vcodec_jpeg_sof_walk(Shifted, TESTORIG_SOS + (uint32_t)sizeof(App1), &Sof);
   CHECK(Ret == 1u, "sof_walk(app1, 619) = %u, expected 1", Ret);
   check_sof_420("sof_walk(app1, 619)", &Sof);

   Ret = vcodec_jpeg_sof_walk(stream_buf + TESTORIG_SOS, 0u, &Sof);
   CHECK(Ret == 0u, "sof_walk(from SOS, 0) = %u, expected 0", Ret);

   Ret = vcodec_jpeg_sof_walk(stream_buf, 600u, &Sof);
   CHECK(Ret == 0u, "sof_walk(600) = %u, expected 0", Ret);
}

/* 码流尾：有 EOI、缺 EOI 补进去、余量不够、EOI 之后有多余字节、补的位置早于
 * 熵编码段。DXVA 没写码流与 scanSize 含不含 EOI，各情况都要有确定的结果。 */
static void
case_tail (void)
{
   static uint8_t Ref[TESTORIG_CAP];
   VCODEC_JPEG_ERROR Err;
   uint32_t DataEnd, Appended, Ret;

   /* 末尾就是 EOI：数据末尾 5770，不补，缓冲不变。 */
   make_testorig(stream_buf);
   memcpy(Ref, stream_buf, sizeof(Ref));
   DataEnd = Appended = 0xCCCCCCCCu;
   Ret = vcodec_jpeg_tail(stream_buf, TESTORIG_LEN, TESTORIG_CAP, TESTORIG_E, TESTORIG_LEN,
                          &DataEnd, &Appended, &Err);
   CHECK(Ret == VCODEC_JPEG_OK, "tail(eoi) ret = %u, expected OK", Ret);
   CHECK(DataEnd == 5770u && Appended == 0u, "tail(eoi) DataEnd %u Appended %u, expected 5770 0",
         DataEnd, Appended);
   CHECK(memcmp(stream_buf, Ref, sizeof(Ref)) == 0, "tail(eoi) changed the buffer");

   /* 去掉末尾两字节：在 5768 补 FF D9，[5770, 5776) 清 0（基址 608 起 16 字节对齐）。 */
   make_testorig(stream_buf);
   stream_buf[5768] = 0;
   stream_buf[5769] = 0;
   memset(stream_buf + 5770, 0x5A, 16);
   Ret = vcodec_jpeg_tail(stream_buf, 5768u, TESTORIG_CAP, TESTORIG_E, 5768u,
                          &DataEnd, &Appended, &Err);
   CHECK(Ret == VCODEC_JPEG_OK, "tail(append) ret = %u, expected OK", Ret);
   CHECK(DataEnd == 5770u && Appended == 1u, "tail(append) DataEnd %u Appended %u, expected 5770 1",
         DataEnd, Appended);
   CHECK(stream_buf[5768] == 0xFFu && stream_buf[5769] == 0xD9u,
         "tail(append) [5768..5769] = %02X %02X, expected FF D9", stream_buf[5768], stream_buf[5769]);
   for (uint32_t i = 5770; i < 5776u; i++)
      CHECK(stream_buf[i] == 0u, "tail(append) [%u] = 0x%02X, expected 0", i, stream_buf[i]);
   CHECK(stream_buf[5776] == 0x5Au, "tail(append) [5776] = 0x%02X, expected untouched 0x5A",
         stream_buf[5776]);

   /* 同上但容量 5769：补到 16 字节对齐要 5776 字节，拒绝，缓冲不变。 */
   make_testorig(stream_buf);
   stream_buf[5768] = 0;
   stream_buf[5769] = 0;
   memcpy(Ref, stream_buf, sizeof(Ref));
   memset(&Err, 0, sizeof(Err));
   Ret = vcodec_jpeg_tail(stream_buf, 5768u, 5769u, TESTORIG_E, 5768u, &DataEnd, &Appended, &Err);
   check_err("tail(cap 5769)", Ret, &Err, VCODEC_JPEG_REJ_STREAM_TAIL, "stream.capacity", 5776u);
   CHECK(memcmp(stream_buf, Ref, sizeof(Ref)) == 0, "tail(cap 5769) changed the buffer");

   /* EOI 之后接 6 个 0：数据末尾仍是 5770，多余的字节不计入。 */
   make_testorig(stream_buf);
   Ret = vcodec_jpeg_tail(stream_buf, 5776u, TESTORIG_CAP, TESTORIG_E, 5776u,
                          &DataEnd, &Appended, &Err);
   CHECK(Ret == VCODEC_JPEG_OK, "tail(trailing) ret = %u, expected OK", Ret);
   CHECK(DataEnd == 5770u && Appended == 0u,
         "tail(trailing) DataEnd %u Appended %u, expected 5770 0", DataEnd, Appended);

   /* 缺 EOI，补的位置 600 早于熵编码段起点 623。 */
   make_testorig(stream_buf);
   stream_buf[5768] = 0;
   stream_buf[5769] = 0;
   memset(&Err, 0, sizeof(Err));
   Ret = vcodec_jpeg_tail(stream_buf, 5768u, TESTORIG_CAP, TESTORIG_E, 600u,
                          &DataEnd, &Appended, &Err);
   check_err("tail(at 600)", Ret, &Err, VCODEC_JPEG_REJ_STREAM_TAIL, "stream.tail", 600u);
}

/* CRC-32（多项式 0xEDB88320，初值与终值取反），与参考实现的 zlib.crc32 相同。 */
static uint32_t
crc32_buf (const uint8_t *P, uint32_t N)
{
   uint32_t C = 0xFFFFFFFFu;
   for (uint32_t i = 0; i < N; i++) {
      C ^= P[i];
      for (uint32_t k = 0; k < 8u; k++)
         C = (C >> 1) ^ (0xEDB88320u & (0u - (C & 1u)));
   }
   return ~C;
}

static uint16_t
le16 (const uint8_t *P)
{
   return (uint16_t)(P[0] | (P[1] << 8));
}

/* 表缓冲一组（参考实现 §3）。Pp 只填表缓冲函数读的分量数与量化表选择子；Sos 取
 * testorig 解出的那份，后两例只改 TdTa。testorig 的四张 DHT 与表 K.3～K.6 逐项
 * 相同（脚本 §3 核过），因此用 Huff 为 NULL 代替文件的 DHT。 */
static void
case_tbl_write (void)
{
   static DXVA_QMatrix_MJPEG Qm;
   static uint8_t Tbl[VCODEC_JPEG_TABLE_SIZE];
   static const uint8_t ExpMin[6] = { 128, 255, 0, 0, 2, 0 };
   static const uint8_t ExpVal0[4] = { 0, 1, 2, 3 };
   static const uint8_t ExpVal16[4] = { 1, 2, 3, 0 };
   DXVA_PicParams_MJPEG Pp;
   VCODEC_JPEG_SOS Sos;
   VCODEC_JPEG_ERROR Err;
   uint32_t Crc;

   make_testorig(stream_buf);
   CHECK(vcodec_jpeg_sos_parse(stream_buf, TESTORIG_LEN, TESTORIG_SOS, &Sos, &Err) == VCODEC_JPEG_OK,
         "tbl: sos_parse(609) failed");

   memset(&Pp, 0, sizeof(Pp));
   Pp.numComponents = 3;
   Pp.quantizationTableSelector[0] = 0;
   Pp.quantizationTableSelector[1] = 1;
   Pp.quantizationTableSelector[2] = 1;
   memset(&Qm, 0, sizeof(Qm));
   memcpy(Qm.quantvals[0], jpg_testorig_q0, sizeof(jpg_testorig_q0));
   memcpy(Qm.quantvals[1], jpg_testorig_q1, sizeof(jpg_testorig_q1));

   /* 用例一：文件的两张 DQT，缺省霍夫曼表。 */
   memset(Tbl, 0xCC, sizeof(Tbl));
   vcodec_jpeg_tbl_write(&Pp, &Qm, NULL, &Sos, Tbl);
   Crc = crc32_buf(Tbl, sizeof(Tbl));
   CHECK(Crc == 0xDBE88BCCu, "tbl T1 CRC32 = 0x%08X, expected 0xDBE88BCC", Crc);
   CHECK(le16(Tbl + 0) == 8u, "tbl T1 word[0] = %u, expected 8", le16(Tbl + 0));
   CHECK(le16(Tbl + 128) == 9u, "tbl T1 word[64] = %u, expected 9", le16(Tbl + 128));
   CHECK(le16(Tbl + 256) == 9u, "tbl T1 word[128] = %u, expected 9", le16(Tbl + 256));
   for (uint32_t i = 0; i < 6u; i++)
      CHECK(Tbl[384 + i] == ExpMin[i], "tbl T1 [%u] = %u, expected %u", 384 + i, Tbl[384 + i], ExpMin[i]);
   for (uint32_t i = 0; i < 4u; i++) {
      CHECK(Tbl[704 + i] == ExpVal0[i], "tbl T1 [%u] = %u, expected %u", 704 + i, Tbl[704 + i], ExpVal0[i]);
      CHECK(Tbl[720 + i] == ExpVal16[i], "tbl T1 [%u] = %u, expected %u", 720 + i, Tbl[720 + i], ExpVal16[i]);
   }

   /* 用例二：Qm、Huff 都为 NULL，量化表取 K.1、K.2。 */
   vcodec_jpeg_tbl_write(&Pp, NULL, NULL, &Sos, Tbl);
   Crc = crc32_buf(Tbl, sizeof(Tbl));
   CHECK(Crc == 0xFED8FA07u, "tbl T2 CRC32 = 0x%08X, expected 0xFED8FA07", Crc);
   CHECK(le16(Tbl + 0) == 16u, "tbl T2 word[0] = %u, expected 16", le16(Tbl + 0));
   CHECK(le16(Tbl + 2) == 11u, "tbl T2 word[1] = %u, expected 11", le16(Tbl + 2));
   CHECK(le16(Tbl + 128) == 17u, "tbl T2 word[64] = %u, expected 17", le16(Tbl + 128));

   /* 用例三：单分量，只写第 0 组，其余组保持 0。 */
   {
      DXVA_PicParams_MJPEG Pg = Pp;
      VCODEC_JPEG_SOS Sg = Sos;
      uint32_t Stray = 0;

      Pg.numComponents = 1;
      Pg.quantizationTableSelector[1] = 0;
      Pg.quantizationTableSelector[2] = 0;
      Sg.Ns = 1;
      Sg.TdTa[0] = 0x00;
      Sg.TdTa[1] = 0;
      Sg.TdTa[2] = 0;
      memset(Tbl, 0xCC, sizeof(Tbl));
      vcodec_jpeg_tbl_write(&Pg, NULL, NULL, &Sg, Tbl);
      Crc = crc32_buf(Tbl, sizeof(Tbl));
      CHECK(Crc == 0xDAEDD5CDu, "tbl T3 CRC32 = 0x%08X, expected 0xDAEDD5CD", Crc);
      for (uint32_t i = 128; i < VCODEC_JPEG_TABLE_SIZE; i++)
         if (Tbl[i] != 0u && !((i >= 384u && i < 480u) || (i >= 704u && i < 896u)))
            Stray++;
      CHECK(Stray == 0u, "tbl T3 %u non-zero byte(s) outside group 0", Stray);
   }

   /* 用例四：Cr 用表 0，第三组与第一组的 min code 相同。 */
   {
      VCODEC_JPEG_SOS Sc = Sos;

      Sc.TdTa[2] = 0x00;
      vcodec_jpeg_tbl_write(&Pp, NULL, NULL, &Sc, Tbl);
      Crc = crc32_buf(Tbl, sizeof(Tbl));
      CHECK(Crc == 0x8DB78E25u, "tbl T4 CRC32 = 0x%08X, expected 0x8DB78E25", Crc);
      CHECK(memcmp(Tbl + 576, Tbl + 384, 6) == 0 && memcmp(Tbl + 384, ExpMin, 6) == 0,
            "tbl T4 [576..581] differs from [384..389]");
   }
}

/*
 * 寄存器一组（参考实现 §4）。三个 GPU 地址取 StreamGpu 0x10000000、TableGpu
 * 0x30000000、OutputGpu 0x40000000。R1 是 testorig.jpg 本身；R2～R5 取本机测试图
 * ycbcr-444.jpg、ticket267.jpg、image_small.jpg 的尺寸、采样、重启间隔、熵编码段
 * 起点与文件长度（脚本 §4 从文件读出）；R6 是自造的单分量图；R7 把 Cr 改用表 0；
 * R1D 在 R1 上手填 restartInterval 4，代替本机没有的 4:2:0 带重启标记的图。
 */
static const uint32_t regs_r1[17] = {
   0x0000000Cu, 0x01000000u, 0x009400E2u, 0x00002302u, 0x00100010u, 0x0000C000u,
   0x00170B17u, 0x0000142Fu, 0x30000000u, 0x30000180u, 0x300002C0u, 0x10000260u,
   0x40000000u, 0x00000141u, 0x00000000u, 0x000000FFu, 0x00000000u,
};

static void
check_regs (const char *Name, const VCODEC_JPEG_BUILD_IN *In, const VCODEC_JPEG_SOS *Sos,
            uint32_t DataEnd, const uint32_t Exp[17])
{
   uint32_t Regs[17];

   memset(Regs, 0xCC, sizeof(Regs));
   vcodec_jpeg_regs(In, Sos, DataEnd, Regs);
   for (uint32_t i = 0; i < 17u; i++)
      CHECK(Regs[i] == Exp[i], "%s reg 0x%03X = 0x%08X, expected 0x%08X",
            Name, 4u * (i + 1u), Regs[i], Exp[i]);
}

/* 寄存器 n 在 Exp[n − 1]。 */
#define SET_REG(Exp, n, v) ((Exp)[(n) - 1] = (v))

static void
case_regs (void)
{
   DXVA_PicParams_MJPEG Pp;
   VCODEC_JPEG_BUILD_IN In;
   VCODEC_JPEG_SOS Sos;
   VCODEC_JPEG_ERROR Err;
   uint32_t Exp[17];

   make_testorig(stream_buf);
   CHECK(vcodec_jpeg_sos_parse(stream_buf, TESTORIG_LEN, TESTORIG_SOS, &Sos, &Err) == VCODEC_JPEG_OK,
         "regs: sos_parse(609) failed");

   memset(&Pp, 0, sizeof(Pp));
   Pp.width = 227;
   Pp.height = 149;
   Pp.numComponents = 3;
   Pp.bitDepth = 8;
   Pp.restartInterval = 0;
   memset(&In, 0, sizeof(In));
   In.Pp = &Pp;
   In.Sampling = VCODEC_JPEG_SAMP_420;
   In.StreamGpu = 0x10000000u;
   In.TableGpu = 0x30000000u;
   In.OutputGpu = 0x40000000u;
   In.OutputPitch = 256;
   In.OutputChromaOffset = 49152;
   In.OutputFormat = VCODEC_JPEG_OUT_NV12;

   /* R1：testorig 4:2:0 → NV12。 */
   check_regs("R1", &In, &Sos, TESTORIG_LEN, regs_r1);

   /* R1D：同 R1，restartInterval 4。 */
   Pp.restartInterval = 4;
   memcpy(Exp, regs_r1, sizeof(Exp));
   SET_REG(Exp, 4, 0x0003A302u);
   check_regs("R1D", &In, &Sos, TESTORIG_LEN, Exp);
   Pp.restartInterval = 0;

   /* R7：Cr 用表 0，HTABLES_SEL 写 3。 */
   {
      VCODEC_JPEG_SOS Sc = Sos;
      Sc.TdTa[2] = 0x00;
      memcpy(Exp, regs_r1, sizeof(Exp));
      SET_REG(Exp, 4, 0x00003302u);
      SET_REG(Exp, 7, 0x00231117u);
      check_regs("R7", &In, &Sc, TESTORIG_LEN, Exp);
   }

   /* R2：ycbcr-444.jpg 4:4:4 → NV12，99×99，熵编码段起于 333，文件 1889 字节。 */
   {
      VCODEC_JPEG_SOS S2 = Sos;
      S2.EntropyOffset = 333;
      Pp.width = 99;
      Pp.height = 99;
      In.Sampling = VCODEC_JPEG_SAMP_444;
      In.OutputChromaOffset = 32768;
      memcpy(Exp, regs_r1, sizeof(Exp));
      SET_REG(Exp, 2, 0x1B000000u);
      SET_REG(Exp, 3, 0x00620062u);
      SET_REG(Exp, 4, 0x00002305u);
      SET_REG(Exp, 6, 0x00008000u);
      SET_REG(Exp, 8, 0x0000062Du);
      SET_REG(Exp, 12, 0x10000140u);
      check_regs("R2", &In, &S2, 1889u, Exp);
   }

   /* R3：ticket267.jpg 4:2:2 → NV12，1280×720，DRI 10，熵编码段起于 640，文件
    * 97462 字节。 */
   {
      VCODEC_JPEG_SOS S3 = Sos;
      S3.EntropyOffset = 640;
      Pp.width = 1280;
      Pp.height = 720;
      Pp.restartInterval = 10;
      In.Sampling = VCODEC_JPEG_SAMP_422;
      In.OutputPitch = 1280;
      In.OutputChromaOffset = 983040;
      memcpy(Exp, regs_r1, sizeof(Exp));
      SET_REG(Exp, 2, 0x19000000u);
      SET_REG(Exp, 3, 0x02CF04FFu);
      SET_REG(Exp, 4, 0x0009A303u);
      SET_REG(Exp, 5, 0x00500050u);
      SET_REG(Exp, 6, 0x000F0000u);
      SET_REG(Exp, 8, 0x00017A30u);
      SET_REG(Exp, 12, 0x10000280u);
      check_regs("R3", &In, &S3, 97462u, Exp);

      /* R4：同 R3 → YUY2，行距 2560，色度偏移 0。 */
      In.OutputFormat = VCODEC_JPEG_OUT_YUY2;
      In.OutputPitch = 2560;
      In.OutputChromaOffset = 0;
      SET_REG(Exp, 2, 0x20000000u);
      SET_REG(Exp, 5, 0x000000A0u);
      SET_REG(Exp, 6, 0u);
      check_regs("R4", &In, &S3, 97462u, Exp);
   }

   /* R5：image_small.jpg 4:2:2 → YUY2，400×225（高 % 16 = 1，置 FILL_DOWN_E），
    * 熵编码段起于 10118，文件 46095 字节。 */
   {
      VCODEC_JPEG_SOS S5 = Sos;
      S5.EntropyOffset = 10118;
      Pp.width = 400;
      Pp.height = 225;
      Pp.restartInterval = 0;
      In.Sampling = VCODEC_JPEG_SAMP_422;
      In.OutputFormat = VCODEC_JPEG_OUT_YUY2;
      In.OutputPitch = 1024;
      In.OutputChromaOffset = 0;
      memcpy(Exp, regs_r1, sizeof(Exp));
      SET_REG(Exp, 2, 0x21000000u);
      SET_REG(Exp, 3, 0x00E0018Fu);
      SET_REG(Exp, 4, 0x00002303u);
      SET_REG(Exp, 5, 0x00000040u);
      SET_REG(Exp, 6, 0u);
      SET_REG(Exp, 8, 0x00008C86u);
      SET_REG(Exp, 12, 0x10002780u);
      check_regs("R5", &In, &S5, 46095u, Exp);
   }

   /* R6：自造单分量 64×48 → NV12，熵编码段起于 300，数据末尾 1000。 */
   {
      VCODEC_JPEG_SOS S6 = Sos;
      S6.Ns = 1;
      S6.TdTa[0] = 0x00;
      S6.TdTa[1] = 0;
      S6.TdTa[2] = 0;
      S6.EntropyOffset = 300;
      Pp.width = 64;
      Pp.height = 48;
      Pp.numComponents = 1;
      In.Sampling = VCODEC_JPEG_SAMP_420;
      In.OutputFormat = VCODEC_JPEG_OUT_NV12;
      In.OutputPitch = 256;
      In.OutputChromaOffset = 16384;
      memcpy(Exp, regs_r1, sizeof(Exp));
      SET_REG(Exp, 2, 0u);
      SET_REG(Exp, 3, 0x002F003Fu);
      SET_REG(Exp, 4, 0x00001100u);
      SET_REG(Exp, 5, 0x00000010u);
      SET_REG(Exp, 6, 0x00004000u);
      SET_REG(Exp, 7, 0x000B0507u);
      SET_REG(Exp, 8, 0x000002CCu);
      SET_REG(Exp, 12, 0x10000120u);
      check_regs("R6", &In, &S6, 1000u, Exp);
   }
}

/* 入口一组使用与上面相同的 DXVA 输入与 GPU 地址。每个用例重建输入，避免前一个
 * 用例的拒绝字段泄漏到下一个；真实测试图的数组均由参考实现原样导出。 */
#define YCBCR_SOS 319u
#define YCBCR_E   333u
#define YCBCR_CAP 1920u

static uint8_t ycbcr_stream[YCBCR_CAP];

typedef struct JPEG_BUILD_FIXTURE {
   DXVA_PicParams_MJPEG    Pp;
   DXVA_QMatrix_MJPEG      Qm;
   DXVA_HuffmanTable_MJPEG Huff;
   VCODEC_JPEG_BUILD_IN    In;
   uint8_t                 Table[VCODEC_JPEG_TABLE_SIZE];
} JPEG_BUILD_FIXTURE;

static void
setup_build_testorig (JPEG_BUILD_FIXTURE *F)
{
   memset(F, 0, sizeof(*F));
   make_testorig(stream_buf);

   F->Pp.width = 227;
   F->Pp.height = 149;
   F->Pp.numComponents = 3;
   F->Pp.bitDepth = 8;
   F->Pp.quantizationTableSelector[0] = 0;
   F->Pp.quantizationTableSelector[1] = 1;
   F->Pp.quantizationTableSelector[2] = 1;
   F->Pp.scanOffset[0] = TESTORIG_SOS;
   F->Pp.scanSize[0] = TESTORIG_LEN - TESTORIG_SOS;
   F->Pp.componentIdentifier[0] = 1;
   F->Pp.componentIdentifier[1] = 2;
   F->Pp.componentIdentifier[2] = 3;
   memcpy(F->Qm.quantvals[0], jpg_testorig_q0, sizeof(jpg_testorig_q0));
   memcpy(F->Qm.quantvals[1], jpg_testorig_q1, sizeof(jpg_testorig_q1));

   F->In.Pp = &F->Pp;
   F->In.Qm = &F->Qm;
   F->In.Huff = NULL;
   F->In.Sampling = VCODEC_JPEG_SAMP_420;
   F->In.StreamGpu = 0x10000000u;
   F->In.StreamCpu = stream_buf;
   F->In.StreamLength = TESTORIG_LEN;
   F->In.StreamCapacity = TESTORIG_CAP;
   F->In.TableGpu = 0x30000000u;
   F->In.TableCpu = F->Table;
   F->In.OutputGpu = 0x40000000u;
   F->In.OutputPitch = 256;
   F->In.OutputChromaOffset = 49152;
   F->In.OutputFormat = VCODEC_JPEG_OUT_NV12;
}

static void
setup_build_ycbcr (JPEG_BUILD_FIXTURE *F)
{
   memset(F, 0, sizeof(*F));
   memset(ycbcr_stream, 0, sizeof(ycbcr_stream));
   memcpy(ycbcr_stream, jpg_ycbcr444, sizeof(jpg_ycbcr444));

   F->Pp.width = 99;
   F->Pp.height = 99;
   F->Pp.numComponents = 3;
   F->Pp.bitDepth = 8;
   F->Pp.quantizationTableSelector[0] = 0;
   F->Pp.quantizationTableSelector[1] = 1;
   F->Pp.quantizationTableSelector[2] = 1;
   F->Pp.scanOffset[0] = YCBCR_SOS;
   F->Pp.scanSize[0] = (uint32_t)sizeof(jpg_ycbcr444) - YCBCR_SOS;
   F->Pp.componentIdentifier[0] = 1;
   F->Pp.componentIdentifier[1] = 2;
   F->Pp.componentIdentifier[2] = 3;
   memcpy(F->Qm.quantvals[0], jpg_ycbcr444_q0, sizeof(jpg_ycbcr444_q0));
   memcpy(F->Qm.quantvals[1], jpg_ycbcr444_q1, sizeof(jpg_ycbcr444_q1));
   memcpy(F->Huff.bits_dc[0], jpg_ycbcr444_dc0_bits, sizeof(jpg_ycbcr444_dc0_bits));
   memcpy(F->Huff.bits_dc[1], jpg_ycbcr444_dc1_bits, sizeof(jpg_ycbcr444_dc1_bits));
   memcpy(F->Huff.bits_ac[0], jpg_ycbcr444_ac0_bits, sizeof(jpg_ycbcr444_ac0_bits));
   memcpy(F->Huff.bits_ac[1], jpg_ycbcr444_ac1_bits, sizeof(jpg_ycbcr444_ac1_bits));
   memcpy(F->Huff.table_dc[0], jpg_ycbcr444_dc0_vals, sizeof(jpg_ycbcr444_dc0_vals));
   memcpy(F->Huff.table_dc[1], jpg_ycbcr444_dc1_vals, sizeof(jpg_ycbcr444_dc1_vals));
   memcpy(F->Huff.table_ac[0], jpg_ycbcr444_ac0_vals, sizeof(jpg_ycbcr444_ac0_vals));
   memcpy(F->Huff.table_ac[1], jpg_ycbcr444_ac1_vals, sizeof(jpg_ycbcr444_ac1_vals));

   F->In.Pp = &F->Pp;
   F->In.Qm = &F->Qm;
   F->In.Huff = &F->Huff;
   F->In.Sampling = VCODEC_JPEG_SAMP_444;
   F->In.StreamGpu = 0x10000000u;
   F->In.StreamCpu = ycbcr_stream;
   F->In.StreamLength = (uint32_t)sizeof(jpg_ycbcr444);
   F->In.StreamCapacity = YCBCR_CAP;
   F->In.TableGpu = 0x30000000u;
   F->In.TableCpu = F->Table;
   F->In.OutputGpu = 0x40000000u;
   F->In.OutputPitch = 256;
   F->In.OutputChromaOffset = 32768;
   F->In.OutputFormat = VCODEC_JPEG_OUT_NV12;
}

/* 成功时逐条核 17 个寄存器与地址标志。正常输入的五个地址都非 0，地址标志应正好
 * 出现在 0x024～0x034；表 CRC 与寄存器期望分别取自参考实现第 3、4、6 节。 */
static void
check_build_ok (const char *Name, const VCODEC_JPEG_BUILD_IN *In, const uint32_t Exp[17],
                uint32_t TableCrc, uint32_t Gray, uint32_t Entropy, uint32_t Appended)
{
   RKG_VID_SUB_PRIV Priv;
   VCODEC_JPEG_BUILD_OUT Out;
   VCODEC_JPEG_ERROR Err;
   uint32_t AddrCount = 0;

   memset(&Priv, 0xCC, sizeof(Priv));
   memset(&Out, 0xCC, sizeof(Out));
   memset(&Err, 0xCC, sizeof(Err));
   uint32_t Ret = vcodec_jpeg_build(In, &Priv, &Out, &Err);
   CHECK(Ret == VCODEC_JPEG_OK && Err.Code == VCODEC_JPEG_OK,
         "%s ret = %u, Err.Code = %u, expected OK", Name, Ret, Err.Code);
   CHECK(Priv.Unit == VCODEC_WTAB_UNIT_RKJPEGD && Priv.Format == VCODEC_WTAB_FMT_JPEG,
         "%s unit/format = %u/0x%X, expected 5/0x300", Name, Priv.Unit, Priv.Format);
   CHECK(Priv.Count == 17u, "%s count = %u, expected 17", Name, Priv.Count);

   for (uint32_t i = 0; i < 17u; i++) {
      uint32_t Reg = 4u * (i + 1u);
      uint32_t IsAddr = Reg >= 0x024u && Reg <= 0x034u && Exp[i] != 0u;
      uint32_t ExpFlags = IsAddr ? RKG_VID_REG_F_IOVA : 0u;

      CHECK(Priv.Entry[i].Reg == Reg && Priv.Entry[i].Value == Exp[i],
            "%s entry %u = 0x%03X/0x%08X, expected 0x%03X/0x%08X",
            Name, i, Priv.Entry[i].Reg, Priv.Entry[i].Value, Reg, Exp[i]);
      CHECK(Priv.Entry[i].Flags == ExpFlags,
            "%s reg 0x%03X flags = 0x%X, expected 0x%X", Name, Reg,
            Priv.Entry[i].Flags, ExpFlags);
      AddrCount += IsAddr;
   }
   CHECK(AddrCount == 5u, "%s address count = %u, expected 5", Name, AddrCount);
   CHECK(crc32_buf(In->TableCpu, VCODEC_JPEG_TABLE_SIZE) == TableCrc,
         "%s table CRC32 = 0x%08X, expected 0x%08X", Name,
         crc32_buf(In->TableCpu, VCODEC_JPEG_TABLE_SIZE), TableCrc);
   CHECK(Out.Gray == Gray && Out.EntropyOffset == Entropy && Out.EoiAppended == Appended,
         "%s out = %u/%u/%u, expected %u/%u/%u", Name, Out.Gray, Out.EntropyOffset,
         Out.EoiAppended, Gray, Entropy, Appended);
}

/* 非写表拒绝不写 Reg 与 SubCode；出参在入口开始清零，拒绝时不带半份结果。 */
static void
check_build_reject (const char *Name, const VCODEC_JPEG_BUILD_IN *In, uint32_t Code,
                    const char *Field, uint32_t Value)
{
   RKG_VID_SUB_PRIV Priv;
   VCODEC_JPEG_BUILD_OUT Out;
   VCODEC_JPEG_ERROR Err;

   memset(&Priv, 0xCC, sizeof(Priv));
   memset(&Out, 0xCC, sizeof(Out));
   memset(&Err, 0xCC, sizeof(Err));
   uint32_t Ret = vcodec_jpeg_build(In, &Priv, &Out, &Err);
   check_err(Name, Ret, &Err, Code, Field, Value);
   CHECK(Err.Reg == 0u && Err.SubCode == 0u,
         "%s Reg/SubCode = 0x%X/%u, expected 0/0", Name, Err.Reg, Err.SubCode);
   CHECK(Out.Gray == 0u && Out.EntropyOffset == 0u && Out.EoiAppended == 0u,
         "%s rejection left non-zero output", Name);
}

static void
case_build_ok (void)
{
   JPEG_BUILD_FIXTURE F;
   uint32_t Exp[17];

   setup_build_testorig(&F);
   check_build_ok("build testorig", &F.In, regs_r1, 0xDBE88BCCu, 0u, TESTORIG_E, 0u);

   /* scanSize 为 0 表示未指定；缺 EOI 时在码流长度处补，DataEnd 不变。 */
   setup_build_testorig(&F);
   stream_buf[TESTORIG_LEN - 2u] = 0;
   stream_buf[TESTORIG_LEN - 1u] = 0;
   F.In.StreamLength = TESTORIG_LEN - 2u;
   F.Pp.scanSize[0] = 0;
   check_build_ok("build append EOI", &F.In, regs_r1, 0xDBE88BCCu, 0u, TESTORIG_E, 1u);
   CHECK(stream_buf[5768] == 0xFFu && stream_buf[5769] == 0xD9u,
         "build append EOI marker = %02X %02X, expected FF D9", stream_buf[5768], stream_buf[5769]);
   for (uint32_t i = 5770; i < 5776u; i++)
      CHECK(stream_buf[i] == 0u, "build append EOI [%u] = 0x%02X, expected 0", i, stream_buf[i]);

   setup_build_ycbcr(&F);
   memcpy(Exp, regs_r1, sizeof(Exp));
   SET_REG(Exp, 2, 0x1B000000u);
   SET_REG(Exp, 3, 0x00620062u);
   SET_REG(Exp, 4, 0x00002305u);
   SET_REG(Exp, 6, 0x00008000u);
   SET_REG(Exp, 8, 0x0000062Du);
   SET_REG(Exp, 12, 0x10000140u);
   check_build_ok("build ycbcr444", &F.In, Exp, 0x2B0B5D91u, 0u, YCBCR_E, 0u);
}

/* 先给四张用到的霍夫曼表填合法 BITS；各项拒绝再只改目标表，避免被更早的空表
 * 拒绝遮住。HUFFVAL 不参与这些只读核对。 */
static void
setup_valid_huffman (JPEG_BUILD_FIXTURE *F)
{
   memset(&F->Huff, 0, sizeof(F->Huff));
   memcpy(F->Huff.bits_dc[0], k3_bits, sizeof(k3_bits));
   memcpy(F->Huff.bits_dc[1], k4_bits, sizeof(k4_bits));
   memcpy(F->Huff.bits_ac[0], k5_bits, sizeof(k5_bits));
   memcpy(F->Huff.bits_ac[1], k6_bits, sizeof(k6_bits));
   F->In.Huff = &F->Huff;
}

static void
case_build_reject (void)
{
   JPEG_BUILD_FIXTURE F;
   static uint8_t Ref[TESTORIG_CAP];

   check_build_reject("build null in", NULL, VCODEC_JPEG_REJ_POINTER, "in", 0u);

   setup_build_testorig(&F);
   F.In.Pp = NULL;
   check_build_reject("build null pp", &F.In, VCODEC_JPEG_REJ_POINTER, "pp", 0u);

   setup_build_testorig(&F);
   F.In.StreamCpu = NULL;
   check_build_reject("build null stream", &F.In, VCODEC_JPEG_REJ_POINTER, "stream.cpu", 0u);

   setup_build_testorig(&F);
   F.In.TableCpu = NULL;
   check_build_reject("build null table", &F.In, VCODEC_JPEG_REJ_POINTER, "table.cpu", 0u);

   {
      VCODEC_JPEG_BUILD_OUT Out;
      VCODEC_JPEG_ERROR Err;

      setup_build_testorig(&F);
      memset(&Out, 0xCC, sizeof(Out));
      memset(&Err, 0xCC, sizeof(Err));
      uint32_t Ret = vcodec_jpeg_build(&F.In, NULL, &Out, &Err);
      check_err("build null priv", Ret, &Err, VCODEC_JPEG_REJ_POINTER, "priv", 0u);
   }

   setup_build_testorig(&F);
   F.Pp.numComponents = 2;
   check_build_reject("build components 2", &F.In, VCODEC_JPEG_REJ_COMPONENTS,
                      "pp.num_components", 2u);
   F.Pp.numComponents = 4;
   check_build_reject("build components 4", &F.In, VCODEC_JPEG_REJ_COMPONENTS,
                      "pp.num_components", 4u);

   setup_build_testorig(&F);
   F.Pp.bitDepth = 12;
   check_build_reject("build depth 12", &F.In, VCODEC_JPEG_REJ_BIT_DEPTH, "pp.bit_depth", 12u);

   setup_build_testorig(&F);
   F.Pp.width = 15;
   check_build_reject("build width 15", &F.In, VCODEC_JPEG_REJ_SIZE, "pp.width", 15u);
   F.Pp.width = 227;
   F.Pp.height = 4097;
   check_build_reject("build height 4097", &F.In, VCODEC_JPEG_REJ_SIZE, "pp.height", 4097u);

   setup_build_testorig(&F);
   F.In.Sampling = 3;
   check_build_reject("build sampling 3", &F.In, VCODEC_JPEG_REJ_SAMPLING, "sampling", 3u);

   setup_build_testorig(&F);
   F.In.OutputFormat = VCODEC_JPEG_OUT_YUY2;
   check_build_reject("build 420 YUY2", &F.In, VCODEC_JPEG_REJ_OUTPUT, "output_format",
                      VCODEC_JPEG_OUT_YUY2);

   setup_build_testorig(&F);
   F.In.OutputFormat = 0;
   check_build_reject("build output 0", &F.In, VCODEC_JPEG_REJ_OUTPUT, "output_format", 0u);

   setup_build_testorig(&F);
   F.In.OutputGpu = 0x40000020u;
   check_build_reject("build output gpu align", &F.In, VCODEC_JPEG_REJ_OUTPUT,
                      "output_gpu", 0x40000020u);

   setup_build_testorig(&F);
   F.In.OutputPitch = 224;
   check_build_reject("build pitch 224", &F.In, VCODEC_JPEG_REJ_OUTPUT, "output_pitch", 224u);
   F.In.OutputPitch = 255;
   check_build_reject("build pitch 255", &F.In, VCODEC_JPEG_REJ_OUTPUT, "output_pitch", 255u);
   F.In.OutputPitch = 0x10000000u;
   check_build_reject("build pitch large", &F.In, VCODEC_JPEG_REJ_OUTPUT,
                      "output_pitch", 0x10000000u);

   setup_build_testorig(&F);
   F.In.OutputChromaOffset = 32768;
   check_build_reject("build chroma 32768", &F.In, VCODEC_JPEG_REJ_OUTPUT,
                      "output_chroma_offset", 32768u);
   F.In.OutputChromaOffset = 49153;
   check_build_reject("build chroma align", &F.In, VCODEC_JPEG_REJ_OUTPUT,
                      "output_chroma_offset", 49153u);

   setup_build_testorig(&F);
   F.In.Sampling = VCODEC_JPEG_SAMP_422;
   F.In.OutputFormat = VCODEC_JPEG_OUT_YUY2;
   F.In.OutputPitch = 512;
   F.In.OutputChromaOffset = 16;
   check_build_reject("build YUY2 chroma", &F.In, VCODEC_JPEG_REJ_OUTPUT,
                      "output_chroma_offset", 16u);

   setup_build_testorig(&F);
   F.Pp.scanSize[1] = 7;
   F.Pp.scanSize[2] = 5;
   check_build_reject("build scan 1", &F.In, VCODEC_JPEG_REJ_MULTI_SCAN, "pp.scan_size", 1u);
   F.Pp.scanSize[1] = 0;
   check_build_reject("build scan 2", &F.In, VCODEC_JPEG_REJ_MULTI_SCAN, "pp.scan_size", 2u);

   setup_build_testorig(&F);
   F.In.StreamGpu = 0x10000008u;
   check_build_reject("build stream gpu align", &F.In, VCODEC_JPEG_REJ_ALIGN,
                      "stream_gpu", 0x10000008u);
   F.In.StreamGpu = 0x10000000u;
   F.In.TableGpu = 0x30000020u;
   check_build_reject("build table gpu align", &F.In, VCODEC_JPEG_REJ_ALIGN,
                      "table_gpu", 0x30000020u);

   setup_build_testorig(&F);
   F.Pp.scanOffset[0] = 608;
   check_build_reject("build SOS marker", &F.In, VCODEC_JPEG_REJ_SCAN, "sos.marker", 0xFAFFu);

   setup_build_testorig(&F);
   stream_buf[611] = 0;
   stream_buf[612] = 10;
   stream_buf[613] = 2;
   check_build_reject("build SOS ns", &F.In, VCODEC_JPEG_REJ_SOS_PARAM, "sos.ns", 2u);

   setup_build_testorig(&F);
   stream_buf[620] = 1;
   check_build_reject("build SOS ss", &F.In, VCODEC_JPEG_REJ_SOS_PARAM, "sos.ss", 1u);
   stream_buf[620] = 0;
   stream_buf[621] = 62;
   check_build_reject("build SOS se", &F.In, VCODEC_JPEG_REJ_SOS_PARAM, "sos.se", 62u);
   stream_buf[621] = 63;
   stream_buf[622] = 1;
   check_build_reject("build SOS ahal", &F.In, VCODEC_JPEG_REJ_SOS_PARAM, "sos.ahal", 1u);

   setup_build_testorig(&F);
   F.Pp.componentIdentifier[1] = 5;
   check_build_reject("build SOS component", &F.In, VCODEC_JPEG_REJ_SOS_PARAM,
                      "sos.component_id", 2u);

   setup_build_testorig(&F);
   stream_buf[615] = 0x20;
   check_build_reject("build SOS table", &F.In, VCODEC_JPEG_REJ_SOS_PARAM, "sos.table", 0x20u);

   /* 原数组的 FF C0 在 158，标记字节 159 是 C0；改成 C9 表示算术编码 SOF。 */
   CHECK(jpg_testorig_head[158] == 0xFFu && jpg_testorig_head[159] == 0xC0u,
         "testorig SOF bytes = %02X %02X, expected FF C0", jpg_testorig_head[158],
         jpg_testorig_head[159]);
   setup_build_testorig(&F);
   stream_buf[159] = 0xC9;
   check_build_reject("build SOF C9", &F.In, VCODEC_JPEG_REJ_SOF, "sof.marker", 0xC9u);

   setup_build_testorig(&F);
   stream_buf[162] = 12;
   check_build_reject("build SOF precision", &F.In, VCODEC_JPEG_REJ_SOF, "sof.precision", 12u);

   setup_build_testorig(&F);
   F.In.Sampling = VCODEC_JPEG_SAMP_422;
   check_build_reject("build SOF sampling", &F.In, VCODEC_JPEG_REJ_SOF, "sof.sampling", 0x2211u);

   setup_build_testorig(&F);
   F.Pp.quantizationTableSelector[0] = 4;
   check_build_reject("build qselector 4", &F.In, VCODEC_JPEG_REJ_QTABLE,
                      "pp.qtable_selector", 4u);

   setup_build_testorig(&F);
   F.Pp.quantizationTableSelector[1] = 2;
   F.In.Qm = NULL;
   check_build_reject("build default qselector 2", &F.In, VCODEC_JPEG_REJ_QTABLE,
                      "pp.qtable_selector", 2u);

   /* 缺 EOI 的晚期拒绝不得提前补码流尾。 */
   setup_build_testorig(&F);
   memset(F.Qm.quantvals[1], 0, sizeof(F.Qm.quantvals[1]));
   stream_buf[TESTORIG_LEN - 2u] = 0;
   stream_buf[TESTORIG_LEN - 1u] = 0;
   F.In.StreamLength = TESTORIG_LEN - 2u;
   F.Pp.scanSize[0] = 0;
   memcpy(Ref, stream_buf, sizeof(Ref));
   check_build_reject("build qmatrix empty", &F.In, VCODEC_JPEG_REJ_QTABLE, "qmatrix.empty", 1u);
   CHECK(memcmp(stream_buf, Ref, sizeof(Ref)) == 0, "build qmatrix empty changed the stream");

   setup_build_testorig(&F);
   setup_valid_huffman(&F);
   memset(F.Huff.bits_ac[1], 0, sizeof(F.Huff.bits_ac[1]));
   check_build_reject("build AC empty", &F.In, VCODEC_JPEG_REJ_HUFFMAN, "huffman.empty", 0x11u);

   setup_build_testorig(&F);
   setup_valid_huffman(&F);
   memset(F.Huff.bits_dc[0], 0, sizeof(F.Huff.bits_dc[0]));
   check_build_reject("build DC empty", &F.In, VCODEC_JPEG_REJ_HUFFMAN, "huffman.empty", 0u);

   setup_build_testorig(&F);
   setup_valid_huffman(&F);
   memset(F.Huff.bits_dc[0], 0, sizeof(F.Huff.bits_dc[0]));
   F.Huff.bits_dc[0][0] = 13;
   check_build_reject("build DC count", &F.In, VCODEC_JPEG_REJ_HUFFMAN,
                      "huffman.dc_count", 13u);

   setup_build_testorig(&F);
   setup_valid_huffman(&F);
   memset(F.Huff.bits_ac[0], 0, sizeof(F.Huff.bits_ac[0]));
   F.Huff.bits_ac[0][0] = 163;
   check_build_reject("build AC count", &F.In, VCODEC_JPEG_REJ_HUFFMAN,
                      "huffman.ac_count", 163u);

   setup_build_testorig(&F);
   stream_buf[TESTORIG_LEN - 2u] = 0;
   stream_buf[TESTORIG_LEN - 1u] = 0;
   F.In.StreamLength = TESTORIG_LEN - 2u;
   F.Pp.scanSize[0] = 1;
   memcpy(Ref, stream_buf, sizeof(Ref));
   check_build_reject("build tail before entropy", &F.In, VCODEC_JPEG_REJ_STREAM_TAIL,
                      "stream.tail", 610u);
   CHECK(memcmp(stream_buf, Ref, sizeof(Ref)) == 0, "build tail rejection changed the stream");

   setup_build_testorig(&F);
   stream_buf[TESTORIG_LEN - 2u] = 0;
   stream_buf[TESTORIG_LEN - 1u] = 0;
   F.In.StreamLength = TESTORIG_LEN - 2u;
   F.In.StreamCapacity = 5769;
   F.Pp.scanSize[0] = 0;
   memcpy(Ref, stream_buf, sizeof(Ref));
   check_build_reject("build tail capacity", &F.In, VCODEC_JPEG_REJ_STREAM_TAIL,
                      "stream.capacity", 5776u);
   CHECK(memcmp(stream_buf, Ref, sizeof(Ref)) == 0, "build capacity rejection changed the stream");
}

static void
case_build_wtab_reject (void)
{
   JPEG_BUILD_FIXTURE F;
   RKG_VID_SUB_PRIV Priv;
   VCODEC_JPEG_BUILD_OUT Out;
   VCODEC_JPEG_ERROR Err;

   setup_build_testorig(&F);
   F.In.ResvStart = 0x40000000u;
   F.In.ResvSize = 0x1000u;
   memset(&Priv, 0xCC, sizeof(Priv));
   memset(&Out, 0xCC, sizeof(Out));
   memset(&Err, 0xCC, sizeof(Err));
   uint32_t Ret = vcodec_jpeg_build(&F.In, &Priv, &Out, &Err);
   check_err("build reserved output", Ret, &Err, VCODEC_JPEG_REJ_WTAB,
             "entry.value", 0x40000000u);
   CHECK(Err.SubCode == VCODEC_WTAB_REJ_IOVA_RESV && Err.Reg == 0x034u,
         "build reserved output SubCode/Reg = %u/0x%X, expected %u/0x034",
         Err.SubCode, Err.Reg, VCODEC_WTAB_REJ_IOVA_RESV);
   CHECK(Priv.Count == 17u, "build reserved output count = %u, expected 17", Priv.Count);
}

int
main(void)
{
   case_huff_k3();
   case_huff_k4();
   case_huff_k5();
   case_huff_k6();
   case_qtbl_raster();
   case_reason_name();
   case_sos_parse();
   case_sos_reject();
   case_sof_walk();
   case_tail();
   case_tbl_write();
   case_regs();
   case_build_ok();
   case_build_reject();
   case_build_wtab_reject();

   if (failures) {
      printf("vcodec_jpeg: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_jpeg: all passed\n");
   return 0;
}
