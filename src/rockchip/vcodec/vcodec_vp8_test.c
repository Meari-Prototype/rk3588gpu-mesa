/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VP8 帧头两层（布尔解码器、帧标记与第一分区帧头走读）的主机单测。
 *
 * 期望值取自参考实现
 * 4 节：布尔解码器在第 0 帧第一分区上的三步状态（初值、读三个 1 位字面量、
 * 再读 filter_type/level/sharpness 三组），frame_tag 对第 0 帧（关键帧）与
 * 第 1 帧（帧间帧）的解出值，五种拒绝（帧长 2 与截到 9、起始码改一位、版本
 * 改 4、第一分区长度改成 655）各核原因码、字段名与取值；hdr_parse 对五帧真
 * 实码流的走读结果（布尔状态、控制分区位、DCT 分区表与滤波、量化、跳块比
 * 对字段），与帧头越出第一分区、分区大小表越出帧、分区终点越出帧、截短后
 * 恰好通过的四种分区判定。
 *
 * 概率表与帧级寄存器的期望取自同一脚本的第 5、6 节：概率表（probs_pack）对
 * 规律输入与 RFC 6386 缺省概率各核整表 CRC32 与分段抽查，NULL 入参不动输出；
 * img_lfq 对不分段、分段差值、分段绝对值与版本 0 四种输入核滤波、量化、分
 * 段、差值各位与六抽头段（版本非 0 时六抽头 11 个寄存器保持 0）。整份映像
 * （img）对四个真实帧用例核全部 109 项——V0 关键帧单分区、V1 帧间帧单分区带
 * 替代帧符号偏置、V1L 同 V1 但帧在码流缓冲偏移 5、V7 两分区版本 1：映像先填
 * 噪声，img_init 整块清 0 后未写的寄存器必须为 0，非 0 项逐项与脚本相同。
 *
 * 码流是本机真实样本 vp80-00-comprehensive-001/007/017.ivf 的帧载荷（脚本生
 * 成，不手改）：关键帧走真起始码与真宽高，拒绝用例在真实帧上只改引起拒绝的
 * 那几个字节或截短帧长。
 *
 * 入口用例用 001 的两帧：端到端 V0（关键帧）核格式号、107 条写表逐条与第 6
 * 节的 V0 映像相同、8 条地址标志、分段图整块清 0、概率表等于 probs_pack 的
 * 输出与出参的帧头；V1（帧间帧）核写表逐条与 V1 映像相同、分段图不变；其余
 * 用例核帧标记四项与关键帧尺寸的拒绝（各核原因码、字段名与取值）、尺寸不符
 * 只报告不拒绝（滤波档位与寄存器 129）、片表与三个地址的对齐、当前与参考表
 * 面、帧头越出第一分区与预留区覆盖概率表。
 * 文档：VID-REG-LEGCY
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vcodec_vp8.h"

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

/* CRC-32（IEEE 802.3，与 zlib 的 crc32 同一算法）：参考实现用 zlib.crc32 算
 * 概率表整表的期望，单测要用同一算法才能比。 */
static uint32_t
crc32_buf (const uint8_t *Buf, uint32_t Len)
{
   uint32_t Crc = 0xFFFFFFFFu;

   for (uint32_t i = 0; i < Len; i++) {
      Crc ^= Buf[i];
      for (uint32_t b = 0; b < 8u; b++)
         Crc = (Crc >> 1) ^ ((Crc & 1u) ? 0xEDB88320u : 0u);
   }
   return Crc ^ 0xFFFFFFFFu;
}

/* 核一个寄存器项（寄存器号 n 在映像里的值）。 */
static void
check_reg (uint32_t Reg, uint32_t Got, uint32_t Want)
{
   CHECK(Got == Want, "R%u 0x%08X, expected 0x%08X",
         (unsigned)Reg, (unsigned)Got, (unsigned)Want);
}

/* RFC 6386 第 13.5 节 default_coeff_probs（单测 P2 的输入），脚本从 rfc6386.txt 抽出，不手改。 */
static const uint8_t vp8_default_coeff_probs[4][8][3][11] = {
   {
      { { 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128 }, { 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128 }, { 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128 } },
      { { 253, 136, 254, 255, 228, 219, 128, 128, 128, 128, 128 }, { 189, 129, 242, 255, 227, 213, 255, 219, 128, 128, 128 }, { 106, 126, 227, 252, 214, 209, 255, 255, 128, 128, 128 } },
      { { 1, 98, 248, 255, 236, 226, 255, 255, 128, 128, 128 }, { 181, 133, 238, 254, 221, 234, 255, 154, 128, 128, 128 }, { 78, 134, 202, 247, 198, 180, 255, 219, 128, 128, 128 } },
      { { 1, 185, 249, 255, 243, 255, 128, 128, 128, 128, 128 }, { 184, 150, 247, 255, 236, 224, 128, 128, 128, 128, 128 }, { 77, 110, 216, 255, 236, 230, 128, 128, 128, 128, 128 } },
      { { 1, 101, 251, 255, 241, 255, 128, 128, 128, 128, 128 }, { 170, 139, 241, 252, 236, 209, 255, 255, 128, 128, 128 }, { 37, 116, 196, 243, 228, 255, 255, 255, 128, 128, 128 } },
      { { 1, 204, 254, 255, 245, 255, 128, 128, 128, 128, 128 }, { 207, 160, 250, 255, 238, 128, 128, 128, 128, 128, 128 }, { 102, 103, 231, 255, 211, 171, 128, 128, 128, 128, 128 } },
      { { 1, 152, 252, 255, 240, 255, 128, 128, 128, 128, 128 }, { 177, 135, 243, 255, 234, 225, 128, 128, 128, 128, 128 }, { 80, 129, 211, 255, 194, 224, 128, 128, 128, 128, 128 } },
      { { 1, 1, 255, 128, 128, 128, 128, 128, 128, 128, 128 }, { 246, 1, 255, 128, 128, 128, 128, 128, 128, 128, 128 }, { 255, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128 } },
   },
   {
      { { 198, 35, 237, 223, 193, 187, 162, 160, 145, 155, 62 }, { 131, 45, 198, 221, 172, 176, 220, 157, 252, 221, 1 }, { 68, 47, 146, 208, 149, 167, 221, 162, 255, 223, 128 } },
      { { 1, 149, 241, 255, 221, 224, 255, 255, 128, 128, 128 }, { 184, 141, 234, 253, 222, 220, 255, 199, 128, 128, 128 }, { 81, 99, 181, 242, 176, 190, 249, 202, 255, 255, 128 } },
      { { 1, 129, 232, 253, 214, 197, 242, 196, 255, 255, 128 }, { 99, 121, 210, 250, 201, 198, 255, 202, 128, 128, 128 }, { 23, 91, 163, 242, 170, 187, 247, 210, 255, 255, 128 } },
      { { 1, 200, 246, 255, 234, 255, 128, 128, 128, 128, 128 }, { 109, 178, 241, 255, 231, 245, 255, 255, 128, 128, 128 }, { 44, 130, 201, 253, 205, 192, 255, 255, 128, 128, 128 } },
      { { 1, 132, 239, 251, 219, 209, 255, 165, 128, 128, 128 }, { 94, 136, 225, 251, 218, 190, 255, 255, 128, 128, 128 }, { 22, 100, 174, 245, 186, 161, 255, 199, 128, 128, 128 } },
      { { 1, 182, 249, 255, 232, 235, 128, 128, 128, 128, 128 }, { 124, 143, 241, 255, 227, 234, 128, 128, 128, 128, 128 }, { 35, 77, 181, 251, 193, 211, 255, 205, 128, 128, 128 } },
      { { 1, 157, 247, 255, 236, 231, 255, 255, 128, 128, 128 }, { 121, 141, 235, 255, 225, 227, 255, 255, 128, 128, 128 }, { 45, 99, 188, 251, 195, 217, 255, 224, 128, 128, 128 } },
      { { 1, 1, 251, 255, 213, 255, 128, 128, 128, 128, 128 }, { 203, 1, 248, 255, 255, 128, 128, 128, 128, 128, 128 }, { 137, 1, 177, 255, 224, 255, 128, 128, 128, 128, 128 } },
   },
   {
      { { 253, 9, 248, 251, 207, 208, 255, 192, 128, 128, 128 }, { 175, 13, 224, 243, 193, 185, 249, 198, 255, 255, 128 }, { 73, 17, 171, 221, 161, 179, 236, 167, 255, 234, 128 } },
      { { 1, 95, 247, 253, 212, 183, 255, 255, 128, 128, 128 }, { 239, 90, 244, 250, 211, 209, 255, 255, 128, 128, 128 }, { 155, 77, 195, 248, 188, 195, 255, 255, 128, 128, 128 } },
      { { 1, 24, 239, 251, 218, 219, 255, 205, 128, 128, 128 }, { 201, 51, 219, 255, 196, 186, 128, 128, 128, 128, 128 }, { 69, 46, 190, 239, 201, 218, 255, 228, 128, 128, 128 } },
      { { 1, 191, 251, 255, 255, 128, 128, 128, 128, 128, 128 }, { 223, 165, 249, 255, 213, 255, 128, 128, 128, 128, 128 }, { 141, 124, 248, 255, 255, 128, 128, 128, 128, 128, 128 } },
      { { 1, 16, 248, 255, 255, 128, 128, 128, 128, 128, 128 }, { 190, 36, 230, 255, 236, 255, 128, 128, 128, 128, 128 }, { 149, 1, 255, 128, 128, 128, 128, 128, 128, 128, 128 } },
      { { 1, 226, 255, 128, 128, 128, 128, 128, 128, 128, 128 }, { 247, 192, 255, 128, 128, 128, 128, 128, 128, 128, 128 }, { 240, 128, 255, 128, 128, 128, 128, 128, 128, 128, 128 } },
      { { 1, 134, 252, 255, 255, 128, 128, 128, 128, 128, 128 }, { 213, 62, 250, 255, 255, 128, 128, 128, 128, 128, 128 }, { 55, 93, 255, 128, 128, 128, 128, 128, 128, 128, 128 } },
      { { 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128 }, { 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128 }, { 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128 } },
   },
   {
      { { 202, 24, 213, 235, 186, 191, 220, 160, 240, 175, 255 }, { 126, 38, 182, 232, 169, 184, 228, 174, 255, 187, 128 }, { 61, 46, 138, 219, 151, 178, 240, 170, 255, 216, 128 } },
      { { 1, 112, 230, 250, 199, 191, 247, 159, 255, 255, 128 }, { 166, 109, 228, 252, 211, 215, 255, 174, 128, 128, 128 }, { 39, 77, 162, 232, 172, 180, 245, 178, 255, 255, 128 } },
      { { 1, 52, 220, 246, 198, 199, 249, 220, 255, 255, 128 }, { 124, 74, 191, 243, 183, 193, 250, 221, 255, 255, 128 }, { 24, 71, 130, 219, 154, 170, 243, 182, 255, 255, 128 } },
      { { 1, 182, 225, 249, 219, 240, 255, 224, 128, 128, 128 }, { 149, 150, 226, 252, 216, 205, 255, 171, 128, 128, 128 }, { 28, 108, 170, 242, 183, 194, 254, 223, 255, 255, 128 } },
      { { 1, 81, 230, 252, 204, 203, 255, 192, 128, 128, 128 }, { 123, 102, 209, 247, 188, 196, 255, 233, 128, 128, 128 }, { 20, 95, 153, 243, 164, 173, 255, 203, 128, 128, 128 } },
      { { 1, 222, 248, 255, 216, 213, 128, 128, 128, 128, 128 }, { 168, 175, 246, 252, 235, 205, 255, 255, 128, 128, 128 }, { 47, 116, 215, 255, 211, 212, 255, 255, 128, 128, 128 } },
      { { 1, 121, 236, 253, 212, 214, 255, 255, 128, 128, 128 }, { 141, 84, 213, 252, 201, 202, 255, 219, 128, 128, 128 }, { 42, 80, 160, 240, 162, 185, 255, 205, 128, 128, 128 } },
      { { 1, 1, 255, 128, 128, 128, 128, 128, 128, 128, 128 }, { 244, 1, 255, 128, 128, 128, 128, 128, 128, 128, 128 }, { 238, 1, 255, 128, 128, 128, 128, 128, 128, 128, 128 } },
   },
};

/* RFC 6386 第 17.2 节 default_mv_context（单测 P2 的输入；[0] 行分量、[1] 列分量），不手改。 */
static const uint8_t vp8_default_mv_probs[2][19] = {
   { 162, 128, 225, 146, 172, 147, 214, 39, 156, 128, 129, 132, 75, 145, 178, 206, 239, 254, 254 },
   { 164, 128, 204, 170, 119, 235, 140, 230, 228, 128, 130, 130, 74, 148, 180, 203, 236, 254, 254 },
};

/* vp80-00-comprehensive-001.ivf 第 0 帧（关键帧）与第 1 帧，原样取自 IVF 帧载荷，脚本生成，不手改。 */
static const uint8_t vp8_001_f0[664] = {
   0x50, 0x1D, 0x00, 0x9D, 0x01, 0x2A, 0xB0, 0x00, 0x90, 0x00, 0x00, 0x07, 0x08, 0x85, 0x85, 0x88,
   0x85, 0x84, 0x88, 0x02, 0x02, 0x03, 0x55, 0xD2, 0x82, 0xF1, 0x8E, 0xD1, 0x00, 0x13, 0xEE, 0x83,
   0x17, 0x70, 0xD0, 0xF8, 0x34, 0xDC, 0x9E, 0x9A, 0x6F, 0x7A, 0x6B, 0xB0, 0x26, 0x33, 0xF7, 0xE1,
   0xBA, 0x59, 0xEF, 0x1E, 0x97, 0xE6, 0xC4, 0x4E, 0x49, 0x72, 0x22, 0x6D, 0x72, 0x1A, 0xEB, 0x53,
   0x48, 0x32, 0x3A, 0x22, 0x44, 0x5A, 0x61, 0xC5, 0x1F, 0xD8, 0xB2, 0xF3, 0x3C, 0xB6, 0x40, 0x7B,
   0x7B, 0x83, 0x74, 0xB8, 0x56, 0xFB, 0xDC, 0xAC, 0x00, 0x01, 0x55, 0xFC, 0x9D, 0xDA, 0x9C, 0x5F,
   0xF0, 0xFE, 0x7A, 0xF1, 0xC4, 0x9A, 0xA9, 0x04, 0x0A, 0xFD, 0x51, 0xE2, 0xCA, 0x64, 0x57, 0xDA,
   0x5C, 0x0C, 0x16, 0x95, 0x54, 0x79, 0x48, 0xDC, 0x2C, 0x26, 0xF9, 0x27, 0x52, 0x1F, 0xC2, 0xD6,
   0x6E, 0xDC, 0xA6, 0xAE, 0x95, 0x02, 0xFF, 0xAF, 0xA7, 0xDD, 0xA1, 0xB1, 0x7E, 0x03, 0x8D, 0x98,
   0x14, 0x6C, 0x80, 0x39, 0x86, 0x65, 0x13, 0x33, 0xAD, 0xDC, 0x2E, 0x84, 0xAA, 0xA8, 0xAA, 0xE4,
   0x93, 0x10, 0x18, 0xCA, 0x31, 0xE8, 0xA2, 0x1B, 0x49, 0x9E, 0xC0, 0xE2, 0x94, 0xC6, 0x80, 0x70,
   0xE0, 0xF8, 0x41, 0x91, 0x92, 0xC4, 0xAB, 0xF1, 0x46, 0xDE, 0x8B, 0xFE, 0x3C, 0x3E, 0x2D, 0xC0,
   0xB4, 0x90, 0xC3, 0x62, 0xEF, 0xC7, 0xFB, 0x8F, 0xE0, 0x13, 0x79, 0x0F, 0x52, 0x64, 0xFB, 0x2B,
   0x65, 0x17, 0x6F, 0x25, 0x2A, 0x9C, 0xFB, 0x98, 0x86, 0xB4, 0x09, 0x8B, 0x37, 0x67, 0x54, 0x32,
   0x7E, 0xCC, 0x07, 0xFF, 0xB4, 0x15, 0xD0, 0x11, 0x30, 0x2E, 0x0F, 0x12, 0xC9, 0xFF, 0xFD, 0x9B,
   0x69, 0x44, 0x65, 0x60, 0xFE, 0xFF, 0xAB, 0x52, 0x8A, 0x9A, 0x31, 0xBD, 0xCC, 0x8D, 0x1E, 0x31,
   0x35, 0x8A, 0x27, 0x32, 0x9D, 0xD2, 0xCA, 0xC8, 0x26, 0x0A, 0xE2, 0x4A, 0x12, 0xBA, 0x3B, 0x8B,
   0x89, 0xA1, 0x3B, 0x05, 0x54, 0x96, 0xCC, 0xE6, 0x6A, 0x56, 0x3E, 0xCD, 0xD6, 0x13, 0x46, 0x40,
   0x21, 0x64, 0x0B, 0xA3, 0xF9, 0x0A, 0x9A, 0xB4, 0x66, 0xE3, 0x5B, 0x36, 0xEA, 0x0A, 0x56, 0xBF,
   0xF3, 0xAC, 0x42, 0xCD, 0x7A, 0x36, 0xCE, 0xC3, 0x4B, 0x15, 0x6B, 0xDB, 0x6E, 0x23, 0x94, 0x69,
   0x44, 0xD4, 0x42, 0x51, 0x8F, 0x21, 0x41, 0x4A, 0x24, 0x15, 0x0D, 0xEA, 0x3B, 0x5F, 0xDD, 0xC2,
   0xF1, 0x0F, 0x9B, 0x73, 0x49, 0x3E, 0x82, 0x16, 0x44, 0x77, 0x0F, 0x80, 0x35, 0x04, 0x1A, 0x7F,
   0xB3, 0x17, 0xAC, 0xF9, 0x38, 0xC9, 0x57, 0x74, 0xCD, 0x03, 0x95, 0xBB, 0xEC, 0xE4, 0x53, 0x2A,
   0x6F, 0xF1, 0x51, 0x12, 0xD7, 0x78, 0xAF, 0x3A, 0x77, 0x86, 0x21, 0xFA, 0xA8, 0x05, 0x99, 0x9A,
   0xC8, 0x9B, 0x4E, 0x72, 0xC9, 0xD5, 0x75, 0x7E, 0x7F, 0x09, 0xDF, 0x02, 0x70, 0x59, 0xC4, 0x28,
   0x04, 0x88, 0x4F, 0x59, 0xE8, 0x30, 0xC9, 0x66, 0xA2, 0x51, 0xEF, 0x40, 0xC5, 0xBC, 0xAC, 0x74,
   0x03, 0xFF, 0x6A, 0xB2, 0xD4, 0x1A, 0x3B, 0x2C, 0x4A, 0x66, 0xA8, 0xED, 0x18, 0x62, 0x93, 0x4A,
   0xCB, 0x07, 0x86, 0x7B, 0x70, 0x0F, 0xB0, 0x5E, 0xA6, 0xDD, 0xE1, 0x1A, 0x99, 0xD3, 0x2A, 0xF7,
   0x98, 0x06, 0x93, 0xBF, 0xA7, 0x8E, 0x13, 0x50, 0x44, 0xBC, 0xCE, 0x36, 0x17, 0x1B, 0x1F, 0x15,
   0xB3, 0x22, 0x3E, 0xD9, 0x88, 0xE3, 0xA4, 0xA1, 0x60, 0xDE, 0x37, 0x53, 0x0B, 0xBE, 0x0C, 0xE8,
   0xD0, 0xFA, 0xDD, 0x1F, 0xA6, 0xDA, 0xF7, 0xB3, 0x97, 0x44, 0xF1, 0x23, 0x29, 0xEE, 0xBF, 0xF6,
   0xF2, 0x1D, 0xD8, 0x58, 0x20, 0xD7, 0x77, 0xA6, 0xF9, 0xB0, 0x6B, 0xCD, 0xDA, 0x06, 0xC0, 0x2F,
   0x50, 0x95, 0xC6, 0x07, 0x2A, 0xBF, 0x46, 0x27, 0x59, 0x52, 0xC3, 0xC7, 0xE6, 0xD7, 0xCB, 0x00,
   0x53, 0x76, 0x3E, 0x44, 0x4F, 0xAB, 0x4D, 0xBD, 0xFF, 0x5D, 0xEA, 0xF3, 0xA9, 0x14, 0x0E, 0x4D,
   0xB9, 0xE4, 0xDE, 0x9E, 0xB0, 0xA7, 0xF1, 0x41, 0x79, 0x30, 0xA4, 0xA8, 0x2E, 0xB5, 0x42, 0x40,
   0x08, 0xF8, 0x00, 0xBF, 0xDC, 0xE4, 0xE0, 0xFF, 0x54, 0x1B, 0x34, 0xE2, 0xED, 0x2C, 0x03, 0x96,
   0x9E, 0xB9, 0xEA, 0x6D, 0x46, 0xA9, 0x51, 0x6C, 0xFF, 0xA2, 0xD1, 0x84, 0x0B, 0xA9, 0xD5, 0xD2,
   0xB5, 0x08, 0x62, 0x17, 0x7F, 0x5C, 0xCC, 0xDB, 0x5C, 0x2B, 0xE1, 0x2A, 0x6D, 0x45, 0xF8, 0xF0,
   0x32, 0x58, 0xB4, 0xC8, 0x36, 0x2C, 0xA6, 0x1B, 0xC4, 0x87, 0x4D, 0x29, 0xE6, 0x2F, 0x3B, 0x2E,
   0xD2, 0x80, 0x75, 0xF9, 0x81, 0x22, 0x2E, 0x5E, 0x61, 0xF7, 0xAC, 0xB0, 0xB6, 0x35, 0xD8, 0x38,
   0xA8, 0xF4, 0xEF, 0xAC, 0xE7, 0x3A, 0x87, 0xFF, 0x0D, 0x84, 0x94, 0x4C, 0x6D, 0x81, 0x01, 0xD0,
   0x83, 0x65, 0x16, 0x57, 0xB4, 0x6C, 0x8E, 0x00,
};
static const uint8_t vp8_001_f1[554] = {
   0x51, 0x0C, 0x00, 0x00, 0x10, 0x10, 0x00, 0x1E, 0xCB, 0x03, 0xDC, 0xC3, 0xED, 0xEF, 0x1D, 0x30,
   0xE3, 0x45, 0xC8, 0x86, 0xA6, 0xA4, 0x9C, 0x8E, 0x72, 0xEE, 0xAE, 0x46, 0x79, 0x53, 0x58, 0x0B,
   0x01, 0xB1, 0xF4, 0x06, 0x5C, 0xC0, 0x18, 0xB8, 0x2B, 0xA0, 0x00, 0x3F, 0x06, 0x9A, 0x28, 0x55,
   0x3B, 0x5F, 0x2B, 0x02, 0x14, 0x03, 0x93, 0xDF, 0x09, 0xE3, 0x22, 0x23, 0x53, 0xD3, 0xA8, 0x84,
   0x34, 0x05, 0x0D, 0xEC, 0xA9, 0x49, 0x72, 0xEE, 0x9F, 0x4A, 0x0E, 0xBE, 0x98, 0xBC, 0x01, 0x08,
   0x9E, 0xD5, 0x6A, 0xB2, 0x47, 0x0C, 0x19, 0xE0, 0x60, 0x3E, 0x3C, 0x75, 0xEF, 0x65, 0xC6, 0x6C,
   0x4F, 0xDB, 0x05, 0x38, 0x40, 0xFD, 0xE0, 0x05, 0x6B, 0xB5, 0x02, 0xC3, 0xEB, 0x8E, 0x18, 0x64,
   0xF9, 0xE7, 0x7C, 0x98, 0x43, 0x2A, 0x5A, 0x80, 0xFB, 0xEA, 0x20, 0x08, 0x98, 0x56, 0x73, 0x16,
   0x26, 0x38, 0x5F, 0x3A, 0x7B, 0x7E, 0xF3, 0x0F, 0xE3, 0xBB, 0xA8, 0x76, 0x58, 0xBC, 0xB6, 0xFD,
   0xA2, 0x66, 0xDB, 0xFF, 0x84, 0x61, 0x29, 0xF4, 0x93, 0x23, 0x7E, 0x78, 0x4C, 0x1C, 0x31, 0x45,
   0xB4, 0x1A, 0xA7, 0x0E, 0x1C, 0xAA, 0x7A, 0xDD, 0x85, 0xDA, 0xE5, 0xA8, 0x92, 0xCA, 0x81, 0xAC,
   0x72, 0x5D, 0xA1, 0x12, 0x18, 0xF9, 0xEE, 0xFD, 0x31, 0xF3, 0xDF, 0x4B, 0x87, 0x75, 0x80, 0x2C,
   0x12, 0x03, 0xB6, 0x1F, 0x08, 0x3C, 0x7B, 0x32, 0x89, 0xE1, 0xAE, 0xA6, 0x41, 0x43, 0x4D, 0xD6,
   0xBB, 0x0D, 0x9C, 0x9D, 0x36, 0x35, 0xC5, 0xA7, 0xF8, 0xEC, 0x18, 0xD2, 0x12, 0x9B, 0x90, 0x84,
   0x9C, 0xD8, 0x92, 0x7E, 0xE9, 0xBA, 0x97, 0x53, 0x53, 0xCB, 0x07, 0xDA, 0x81, 0xD0, 0x5F, 0xD6,
   0x87, 0x94, 0x64, 0xB9, 0xCA, 0x33, 0x2C, 0xB8, 0x14, 0x04, 0x13, 0xE4, 0x1B, 0xE3, 0xB5, 0x1F,
   0xCB, 0xFC, 0xF1, 0x79, 0xC6, 0xC6, 0x32, 0xCF, 0x28, 0x2E, 0x05, 0x8A, 0xE4, 0x57, 0x08, 0x23,
   0xD7, 0x31, 0xEF, 0x81, 0x8A, 0x0A, 0xAB, 0x2E, 0x80, 0x1E, 0x4A, 0x95, 0x78, 0x69, 0xED, 0xF6,
   0x00, 0x55, 0x5C, 0x38, 0x1F, 0x8C, 0xD9, 0x6E, 0x6C, 0x1E, 0xCE, 0x1C, 0xA4, 0xF9, 0x1D, 0xFF,
   0xE6, 0xCD, 0x66, 0xC3, 0x35, 0xE8, 0x84, 0xD7, 0xE4, 0xAC, 0xBF, 0x5B, 0x6F, 0x32, 0x7E, 0x55,
   0x66, 0xB2, 0xA8, 0x1E, 0x8B, 0xCB, 0x70, 0xCF, 0xA1, 0x63, 0xD4, 0xA8, 0xB1, 0xC0, 0x1F, 0xA6,
   0xBF, 0xCF, 0x6B, 0xAF, 0xB4, 0xBC, 0x38, 0x12, 0xBC, 0x1E, 0x72, 0x48, 0x7D, 0xC9, 0xC9, 0xE9,
   0x28, 0xD0, 0xCD, 0xE3, 0xF5, 0x45, 0x91, 0xAD, 0x7B, 0xBA, 0x5B, 0x10, 0xD3, 0x85, 0xAD, 0x49,
   0x15, 0xF6, 0x89, 0x3E, 0x50, 0x21, 0x18, 0xDC, 0x4E, 0xCE, 0xBD, 0x6C, 0xE9, 0xA9, 0x40, 0xF3,
   0x78, 0x97, 0xF9, 0x71, 0xE0, 0x18, 0x32, 0xAD, 0xAC, 0xF8, 0x3F, 0x42, 0xA7, 0x43, 0x2B, 0x32,
   0xBD, 0xAD, 0x77, 0xB5, 0x87, 0xF8, 0xE0, 0xFE, 0x7E, 0x93, 0xB7, 0xFE, 0x40, 0x19, 0x29, 0x4E,
   0x4B, 0x80, 0x77, 0x0F, 0xA8, 0xC0, 0x17, 0xA1, 0xF1, 0xB8, 0x4F, 0x6C, 0xEE, 0x08, 0xE6, 0x78,
   0x98, 0x45, 0x71, 0xBF, 0xEA, 0xE9, 0x34, 0x3A, 0x49, 0x44, 0xC8, 0xB1, 0x79, 0x5C, 0x14, 0x37,
   0xF4, 0x77, 0xF8, 0x8F, 0xDA, 0xE6, 0x8E, 0x6C, 0x20, 0xF7, 0x75, 0x35, 0x8C, 0x43, 0x49, 0x21,
   0x34, 0xB0, 0x19, 0x16, 0x2F, 0x2B, 0x9A, 0x64, 0x8F, 0x39, 0x45, 0x9B, 0x7A, 0x27, 0x96, 0xC6,
   0x4D, 0x95, 0xDC, 0x03, 0x6C, 0xEA, 0xEA, 0x60, 0xA8, 0x16, 0xB4, 0x24, 0xA6, 0x9A, 0x68, 0x49,
   0xCB, 0xF2, 0x22, 0xB5, 0xDA, 0x2D, 0xD2, 0x0C, 0xAD, 0x57, 0xBA, 0x5A, 0x8D, 0xA0, 0x0A, 0x98,
   0x31, 0x64, 0xAD, 0x9A, 0xA0, 0x6B, 0x40, 0xCD, 0x90, 0xBA, 0x16, 0xC5, 0x22, 0x92, 0x70, 0x00,
   0x0E, 0xFD, 0x70, 0x4A, 0x48, 0x58, 0xA7, 0xE6, 0x1C, 0x4A, 0xC3, 0x07, 0xE9, 0xE0, 0x39, 0x1E,
   0x96, 0x38, 0x8C, 0x5E, 0xC1, 0x5B, 0x26, 0x43, 0xD9, 0xC0,
};
/* vp80-00-comprehensive-007.ivf 第 1 帧与 vp80-00-comprehensive-017.ivf 第 0、1 帧，原样取自 IVF 帧载荷，脚本生成，不手改。 */
static const uint8_t vp8_007_f1[225] = {
   0x93, 0x0A, 0x00, 0xE3, 0x93, 0x4F, 0xCD, 0x66, 0x87, 0x2E, 0x80, 0x2E, 0x95, 0xE2, 0x7D, 0x94,
   0xE3, 0x90, 0x4A, 0x06, 0x49, 0x39, 0x49, 0xE6, 0x85, 0xD2, 0x2F, 0x02, 0x44, 0xF5, 0x8C, 0x0E,
   0x22, 0x15, 0x39, 0x73, 0x1D, 0x16, 0xF1, 0x88, 0xD7, 0x8E, 0x0F, 0x5A, 0x01, 0x2F, 0x26, 0x00,
   0x00, 0xFF, 0x9A, 0xAD, 0x77, 0xB9, 0xBD, 0xCF, 0x3D, 0x22, 0xD9, 0x80, 0x16, 0xD7, 0x59, 0xC7,
   0x2A, 0xA5, 0x02, 0x32, 0xB9, 0x8E, 0x22, 0xDD, 0x50, 0x15, 0x6B, 0xD9, 0xD1, 0xAB, 0xB9, 0x9F,
   0x64, 0x1B, 0xD2, 0x94, 0x0F, 0x2B, 0x00, 0x2D, 0x00, 0x00, 0x49, 0xE7, 0x4D, 0x28, 0x2D, 0xF0,
   0x3F, 0xA9, 0x5C, 0x34, 0x95, 0x52, 0xE3, 0x5E, 0x0E, 0xBA, 0x45, 0x9B, 0x1E, 0x24, 0x42, 0xB5,
   0x50, 0xE0, 0xB2, 0x29, 0x18, 0x23, 0x0C, 0x29, 0x9C, 0x6A, 0x9B, 0xAF, 0xF6, 0x04, 0x8B, 0x2F,
   0xBF, 0x05, 0xFA, 0xFA, 0x86, 0x6C, 0x00, 0xFB, 0x9C, 0x86, 0x86, 0xA8, 0x0E, 0x23, 0x10, 0xAE,
   0xD4, 0x3D, 0xE6, 0x5C, 0xE1, 0x81, 0x8E, 0x89, 0x0B, 0xBF, 0x5C, 0x9C, 0x7A, 0x92, 0x13, 0x4A,
   0x1C, 0x1A, 0xA5, 0x96, 0x9C, 0xEE, 0xEC, 0xE0, 0x5A, 0xC2, 0x2E, 0x54, 0xF8, 0x0E, 0x3C, 0xAB,
   0x4D, 0xA3, 0x62, 0xA1, 0x2E, 0x7A, 0x13, 0xB4, 0x48, 0x1F, 0x66, 0x7F, 0x57, 0xEB, 0x65, 0x2C,
   0x05, 0x60, 0xB2, 0xFE, 0xFF, 0x66, 0xA8, 0xA6, 0x54, 0x80, 0x88, 0xC5, 0x94, 0x93, 0xB8, 0x75,
   0xE8, 0x7E, 0x7D, 0x96, 0x7B, 0x43, 0xCD, 0x10, 0x24, 0xA8, 0x74, 0x44, 0xB4, 0xB3, 0x26, 0xD0,
   0x00,
};
static const uint8_t vp8_017_f0[98] = {
   0xF0, 0x08, 0x00, 0x9D, 0x01, 0x2A, 0xB0, 0x00, 0x90, 0x00, 0x0B, 0xC7, 0x08, 0x85, 0x85, 0x88,
   0x85, 0x84, 0x88, 0x74, 0x82, 0x00, 0x06, 0xA6, 0x5F, 0x5A, 0xEA, 0x42, 0x91, 0xAE, 0xF7, 0xB6,
   0xFB, 0x41, 0x22, 0x4F, 0xC7, 0xAC, 0xCB, 0xD6, 0xBA, 0x0C, 0x17, 0x4D, 0x59, 0x0A, 0x3B, 0xD3,
   0x6E, 0x61, 0xB6, 0x2F, 0xD5, 0xE4, 0xA8, 0xF6, 0x14, 0x7B, 0x14, 0xCE, 0x81, 0xB7, 0x98, 0x21,
   0x76, 0xDB, 0x4A, 0xC2, 0x86, 0xD1, 0x69, 0xA4, 0x61, 0xA1, 0x8D, 0xD4, 0x84, 0x82, 0xA8, 0x7F,
   0x00, 0x06, 0x00, 0x00, 0xFE, 0xEC, 0x22, 0xCC, 0x00, 0x00, 0xEB, 0x0D, 0x20, 0x61, 0x77, 0x0F,
   0xE4, 0x00,
};
static const uint8_t vp8_017_f1[57] = {
   0x71, 0x04, 0x00, 0x2F, 0x13, 0xF8, 0x00, 0x18, 0x00, 0x1D, 0xCA, 0xB7, 0xF4, 0x00, 0x01, 0x2F,
   0x2D, 0x0E, 0x45, 0xE5, 0xA1, 0xC4, 0x97, 0xDF, 0xF9, 0x99, 0xE2, 0x46, 0xA7, 0xB1, 0x51, 0x64,
   0x42, 0x10, 0x6B, 0x3F, 0x0D, 0x00, 0x09, 0x00, 0x00, 0xFE, 0xE6, 0xC8, 0x09, 0xFB, 0xFB, 0xA3,
   0x38, 0x00, 0xA8, 0xE3, 0x00, 0xA2, 0x5A, 0x83, 0x40,
};

/* 布尔解码器三步链（脚本第 4 节第 2 行）：初值取第 0 帧第一分区前 4 字节；读
 * 三个 1 位字面量（关键帧的 color_space、clamping_type、segmentation_enabled，
 * 本帧全 0）后核窗口、区间、余位、移出数与并入位置；再读 filter_type(1)、
 * loop_filter_level(6)、sharpness(3) 三组（本帧全 0），核移出数到 12。 */
static void
case_bool (void)
{
   VCODEC_VP8_BOOL B;

   vcodec_vp8_bool_init(&B, vp8_001_f0 + 10, 234u);
   CHECK(B.Value == 0x00070885u, "bool init value 0x%08X, expected 0x00070885",
         (unsigned)B.Value);
   CHECK(B.Range == 255u && B.Count == 8u && B.Shifts == 0u && B.Pos == 4u,
         "bool init state range %u count %u shifts %u pos %u, expected 255 8 0 4",
         (unsigned)B.Range, (unsigned)B.Count, (unsigned)B.Shifts, (unsigned)B.Pos);

   CHECK(vcodec_vp8_bool_literal(&B, 1) == 0u, "literal 1 bit 1 is not 0");
   CHECK(vcodec_vp8_bool_literal(&B, 1) == 0u, "literal 1 bit 2 is not 0");
   CHECK(vcodec_vp8_bool_literal(&B, 1) == 0u, "literal 1 bit 3 is not 0");
   CHECK(B.Value == 0x001C2214u, "after 3 bits value 0x%08X, expected 0x001C2214",
         (unsigned)B.Value);
   CHECK(B.Range == 128u && B.Count == 6u && B.Shifts == 2u && B.Pos == 4u,
         "after 3 bits range %u count %u shifts %u pos %u, expected 128 6 2 4",
         (unsigned)B.Range, (unsigned)B.Count, (unsigned)B.Shifts, (unsigned)B.Pos);

   CHECK(vcodec_vp8_bool_literal(&B, 1) == 0u, "filter_type is not 0");
   CHECK(vcodec_vp8_bool_literal(&B, 6) == 0u, "filter_level is not 0");
   CHECK(vcodec_vp8_bool_literal(&B, 3) == 0u, "sharpness is not 0");
   CHECK(B.Shifts == 12u, "after filter fields shifts %u, expected 12",
         (unsigned)B.Shifts);
}

/* 两张常量更新概率表的项数与抽样项（脚本从 RFC 6386 第 13.4、17.2 节抽出，
 * 与 MPP vp8d_data.h 的 CoeffUpdateProbs、MvUpdateProbs 同一张）：四个块的首
 * 项是帧头走读最先用到的下标，逐项核；mv 两行取首项与每行的收尾段。 */
static void
case_prob_tables (void)
{
   CHECK(sizeof(vcodec_vp8_coeff_update_probs) == 4u * 8u * 3u * 11u,
         "coeff update probs size %u, expected 1056",
         (unsigned)sizeof(vcodec_vp8_coeff_update_probs));
   CHECK(sizeof(vcodec_vp8_mv_update_probs) == 2u * 19u,
         "mv update probs size %u, expected 38",
         (unsigned)sizeof(vcodec_vp8_mv_update_probs));
   CHECK(vcodec_vp8_coeff_update_probs[0][0][0][0] == 255u &&
         vcodec_vp8_coeff_update_probs[1][0][0][0] == 217u &&
         vcodec_vp8_coeff_update_probs[2][0][0][0] == 186u &&
         vcodec_vp8_coeff_update_probs[3][0][0][0] == 248u,
         "coeff update probs block heads %u %u %u %u, expected 255 217 186 248",
         (unsigned)vcodec_vp8_coeff_update_probs[0][0][0][0],
         (unsigned)vcodec_vp8_coeff_update_probs[1][0][0][0],
         (unsigned)vcodec_vp8_coeff_update_probs[2][0][0][0],
         (unsigned)vcodec_vp8_coeff_update_probs[3][0][0][0]);
   CHECK(vcodec_vp8_coeff_update_probs[0][1][0][0] == 176u &&
         vcodec_vp8_coeff_update_probs[1][0][1][0] == 225u,
         "coeff update probs samples %u %u, expected 176 225",
         (unsigned)vcodec_vp8_coeff_update_probs[0][1][0][0],
         (unsigned)vcodec_vp8_coeff_update_probs[1][0][1][0]);
   CHECK(vcodec_vp8_mv_update_probs[0][0] == 237u &&
         vcodec_vp8_mv_update_probs[1][0] == 231u &&
         vcodec_vp8_mv_update_probs[0][18] == 254u &&
         vcodec_vp8_mv_update_probs[1][14] == 251u,
         "mv update probs samples %u %u %u %u, expected 237 231 254 251",
         (unsigned)vcodec_vp8_mv_update_probs[0][0],
         (unsigned)vcodec_vp8_mv_update_probs[1][0],
         (unsigned)vcodec_vp8_mv_update_probs[0][18],
         (unsigned)vcodec_vp8_mv_update_probs[1][14]);
}

/* frame_tag 第 0 帧（关键帧 664 字节）：帧标记四项、起始码后的宽高与缩放、
 * 第一分区偏移 10；走读字段保持清 0（hdr_parse 才填）。 */
static void
case_frame_tag_f0 (void)
{
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_ERROR Err;

   CHECK(vcodec_vp8_frame_tag(vp8_001_f0, sizeof(vp8_001_f0), &Hdr, &Err) ==
         VCODEC_VP8_OK, "f0 frame_tag rejected");
   CHECK(Hdr.KeyFrame == 1u, "f0 KeyFrame %u, expected 1", (unsigned)Hdr.KeyFrame);
   CHECK(Hdr.Version == 0u, "f0 Version %u, expected 0", (unsigned)Hdr.Version);
   CHECK(Hdr.ShowFrame == 1u, "f0 ShowFrame %u, expected 1", (unsigned)Hdr.ShowFrame);
   CHECK(Hdr.FirstPartSize == 234u, "f0 FirstPartSize %u, expected 234",
         (unsigned)Hdr.FirstPartSize);
   CHECK(Hdr.Width == 176u && Hdr.Height == 144u,
         "f0 size %ux%u, expected 176x144", (unsigned)Hdr.Width, (unsigned)Hdr.Height);
   CHECK(Hdr.HorizScale == 0u && Hdr.VertScale == 0u,
         "f0 scale %u %u, expected 0 0", (unsigned)Hdr.HorizScale,
         (unsigned)Hdr.VertScale);
   CHECK(Hdr.FirstPartOffset == 10u, "f0 FirstPartOffset %u, expected 10",
         (unsigned)Hdr.FirstPartOffset);
   CHECK(Hdr.HeaderBits == 0u && Hdr.BoolValue == 0u && Hdr.BoolRange == 0u &&
         Hdr.CtrlBit == 0u && Hdr.Log2Parts == 0u && Hdr.PartCount == 0u &&
         Hdr.PartOffset[0] == 0u && Hdr.PartSize[0] == 0u &&
         Hdr.FilterType == 0u && Hdr.FilterLevel == 0u && Hdr.Sharpness == 0u &&
         Hdr.MbNoCoeffSkip == 0u && Hdr.YAcQi == 0u,
         "f0 walk-through fields not cleared");
   CHECK(Err.Code == VCODEC_VP8_OK && Err.Field == NULL && Err.Value == 0u,
         "f0 frame_tag error struct not cleared");
}

/* frame_tag 第 1 帧（帧间帧 554 字节）：第一分区偏移 3，尺寸字段保持 0。 */
static void
case_frame_tag_f1 (void)
{
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_ERROR Err;

   CHECK(vcodec_vp8_frame_tag(vp8_001_f1, sizeof(vp8_001_f1), &Hdr, &Err) ==
         VCODEC_VP8_OK, "f1 frame_tag rejected");
   CHECK(Hdr.KeyFrame == 0u, "f1 KeyFrame %u, expected 0", (unsigned)Hdr.KeyFrame);
   CHECK(Hdr.Version == 0u, "f1 Version %u, expected 0", (unsigned)Hdr.Version);
   CHECK(Hdr.ShowFrame == 1u, "f1 ShowFrame %u, expected 1", (unsigned)Hdr.ShowFrame);
   CHECK(Hdr.FirstPartSize == 98u, "f1 FirstPartSize %u, expected 98",
         (unsigned)Hdr.FirstPartSize);
   CHECK(Hdr.FirstPartOffset == 3u, "f1 FirstPartOffset %u, expected 3",
         (unsigned)Hdr.FirstPartOffset);
   CHECK(Hdr.Width == 0u && Hdr.Height == 0u && Hdr.HorizScale == 0u &&
         Hdr.VertScale == 0u, "f1 size fields not zero");
}

/* 帧长下限：2 字节连标记都放不下；关键帧截到 9 字节（标记在、7 字节关键帧头
 * 缺 1 字节）。两者同码，Value 是实际的帧长。 */
static void
case_frame_short (void)
{
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_ERROR Err;

   CHECK(vcodec_vp8_frame_tag(vp8_001_f0, 2u, &Hdr, &Err) ==
         VCODEC_VP8_REJ_FRAME_SHORT, "length 2 not FRAME_SHORT");
   CHECK(Err.Code == VCODEC_VP8_REJ_FRAME_SHORT &&
         strcmp(Err.Field, "frame.length") == 0 && Err.Value == 2u,
         "length 2 err %s %u, expected frame.length 2",
         Err.Field, (unsigned)Err.Value);

   CHECK(vcodec_vp8_frame_tag(vp8_001_f0, 9u, &Hdr, &Err) ==
         VCODEC_VP8_REJ_FRAME_SHORT, "truncated to 9 not FRAME_SHORT");
   CHECK(Err.Code == VCODEC_VP8_REJ_FRAME_SHORT &&
         strcmp(Err.Field, "frame.length") == 0 && Err.Value == 9u,
         "length 9 err %s %u, expected frame.length 9",
         Err.Field, (unsigned)Err.Value);
}

/* 起始码错一位（9D 改 9C）：Value 取实际的三字节，便于对出是哪一位错。 */
static void
case_start_code (void)
{
   uint8_t F[sizeof(vp8_001_f0)];
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_ERROR Err;

   memcpy(F, vp8_001_f0, sizeof(F));
   F[3] = 0x9Cu;
   CHECK(vcodec_vp8_frame_tag(F, sizeof(F), &Hdr, &Err) ==
         VCODEC_VP8_REJ_START_CODE, "start code 9C not rejected");
   CHECK(Err.Code == VCODEC_VP8_REJ_START_CODE &&
         strcmp(Err.Field, "frame.start_code") == 0 && Err.Value == 0x9C012Au,
         "start code err %s 0x%X, expected frame.start_code 0x9C012A",
         Err.Field, (unsigned)Err.Value);
}

/* 版本号 4（RFC 只定义 0～3）：第 1 帧首字节 0x51 改 0x59，类型与显示位不动。 */
static void
case_version (void)
{
   uint8_t F[sizeof(vp8_001_f1)];
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_ERROR Err;

   memcpy(F, vp8_001_f1, sizeof(F));
   F[0] = 0x59u;
   CHECK(vcodec_vp8_frame_tag(F, sizeof(F), &Hdr, &Err) ==
         VCODEC_VP8_REJ_VERSION, "version 4 not rejected");
   CHECK(Err.Code == VCODEC_VP8_REJ_VERSION &&
         strcmp(Err.Field, "frame_tag.version") == 0 && Err.Value == 4u,
         "version err %s %u, expected frame_tag.version 4",
         Err.Field, (unsigned)Err.Value);
}

/* 第一分区长度越出帧：帧标记改 F0 51 00 使 FirstPartSize = 655 = 帧长 − 9，
 * 加上关键帧头的 10 字节就越出 664 字节的帧。 */
static void
case_part_size (void)
{
   uint8_t F[sizeof(vp8_001_f0)];
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_ERROR Err;

   memcpy(F, vp8_001_f0, sizeof(F));
   F[0] = 0xF0u;
   F[1] = 0x51u;
   F[2] = 0x00u;
   CHECK(vcodec_vp8_frame_tag(F, sizeof(F), &Hdr, &Err) ==
         VCODEC_VP8_REJ_PART_SIZE, "first part 655 not rejected");
   CHECK(Err.Code == VCODEC_VP8_REJ_PART_SIZE &&
         strcmp(Err.Field, "frame_tag.first_part_size") == 0 && Err.Value == 655u,
         "part size err %s %u, expected frame_tag.first_part_size 655",
         Err.Field, (unsigned)Err.Value);
}

/* 原因码的短名，0～14 逐个核，15（REJ_TOTAL）与更大的码回 "?"。 */
static void
case_reason_name (void)
{
   static const char *const names[VCODEC_VP8_REJ_TOTAL] = {
      "OK", "POINTER", "FRAME_SHORT", "VERSION", "START_CODE",
      "PART_SIZE", "HDR_OVERRUN", "PARTITION", "SLICE", "SIZE",
      "ALIGN", "TAG", "DIMENSION", "SURFACE", "WTAB",
   };

   for (uint32_t i = 0; i < VCODEC_VP8_REJ_TOTAL; i++)
      CHECK(strcmp(vcodec_vp8_reason_name(i), names[i]) == 0,
            "reason name %u is %s, expected %s", (unsigned)i,
            vcodec_vp8_reason_name(i), names[i]);
   CHECK(strcmp(vcodec_vp8_reason_name(VCODEC_VP8_REJ_TOTAL), "?") == 0,
         "reason name %u is %s, expected ?",
         (unsigned)VCODEC_VP8_REJ_TOTAL, vcodec_vp8_reason_name(VCODEC_VP8_REJ_TOTAL));
}

/* hdr_parse 第 0 帧（关键帧 664 字节，第一分区 234）：走完帧头后的布尔状态、
 * 控制分区续读位、单分区布局与比对字段。 */
static void
case_hdr_f0 (void)
{
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_ERROR Err;
   uint32_t I;

   CHECK(vcodec_vp8_hdr_parse(vp8_001_f0, sizeof(vp8_001_f0), &Hdr, &Err) ==
         VCODEC_VP8_OK, "f0 hdr_parse rejected");
   CHECK(Hdr.KeyFrame == 1u && Hdr.FirstPartSize == 234u &&
         Hdr.FirstPartOffset == 10u,
         "f0 hdr frame fields %u %u %u, expected 1 234 10",
         (unsigned)Hdr.KeyFrame, (unsigned)Hdr.FirstPartSize,
         (unsigned)Hdr.FirstPartOffset);
   CHECK(Hdr.HeaderBits == 183u, "f0 HeaderBits %u, expected 183",
         (unsigned)Hdr.HeaderBits);
   CHECK(Hdr.BoolValue == 0x68u && Hdr.BoolRange == 0xE8u,
         "f0 bool 0x%X 0x%X, expected 0x68 0xE8",
         (unsigned)Hdr.BoolValue, (unsigned)Hdr.BoolRange);
   CHECK(Hdr.CtrlBit == 271u, "f0 CtrlBit %u, expected 271", (unsigned)Hdr.CtrlBit);
   CHECK(Hdr.Log2Parts == 0u && Hdr.PartCount == 1u,
         "f0 partitions log2 %u count %u, expected 0 1",
         (unsigned)Hdr.Log2Parts, (unsigned)Hdr.PartCount);
   CHECK(Hdr.PartOffset[0] == 244u && Hdr.PartSize[0] == 420u,
         "f0 partition 0 %u/%u, expected 244/420",
         (unsigned)Hdr.PartOffset[0], (unsigned)Hdr.PartSize[0]);
   for (I = 1u; I < 8u; I++)
      CHECK(Hdr.PartOffset[I] == 0u && Hdr.PartSize[I] == 0u,
            "f0 partition %u not cleared", (unsigned)I);
   CHECK(Hdr.FilterType == 0u && Hdr.FilterLevel == 0u && Hdr.Sharpness == 0u &&
         Hdr.MbNoCoeffSkip == 1u && Hdr.YAcQi == 4u,
         "f0 compare fields %u %u %u %u %u, expected 0 0 0 1 4",
         (unsigned)Hdr.FilterType, (unsigned)Hdr.FilterLevel,
         (unsigned)Hdr.Sharpness, (unsigned)Hdr.MbNoCoeffSkip,
         (unsigned)Hdr.YAcQi);
   CHECK(Err.Code == VCODEC_VP8_OK && Err.Field == NULL && Err.Value == 0u,
         "f0 hdr_parse error struct not cleared");
}

/* hdr_parse 第 1 帧（帧间帧 554 字节，第一分区 98）：帧间帧多走模式概率与运
 * 动矢量概率更新两段，分区自偏移 101 起到帧尾。 */
static void
case_hdr_f1 (void)
{
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_ERROR Err;

   CHECK(vcodec_vp8_hdr_parse(vp8_001_f1, sizeof(vp8_001_f1), &Hdr, &Err) ==
         VCODEC_VP8_OK, "f1 hdr_parse rejected");
   CHECK(Hdr.KeyFrame == 0u && Hdr.FirstPartSize == 98u &&
         Hdr.FirstPartOffset == 3u,
         "f1 hdr frame fields %u %u %u, expected 0 98 3",
         (unsigned)Hdr.KeyFrame, (unsigned)Hdr.FirstPartSize,
         (unsigned)Hdr.FirstPartOffset);
   CHECK(Hdr.HeaderBits == 139u, "f1 HeaderBits %u, expected 139",
         (unsigned)Hdr.HeaderBits);
   CHECK(Hdr.BoolValue == 0x85u && Hdr.BoolRange == 0x8Eu,
         "f1 bool 0x%X 0x%X, expected 0x85 0x8E",
         (unsigned)Hdr.BoolValue, (unsigned)Hdr.BoolRange);
   CHECK(Hdr.CtrlBit == 171u, "f1 CtrlBit %u, expected 171", (unsigned)Hdr.CtrlBit);
   CHECK(Hdr.Log2Parts == 0u && Hdr.PartCount == 1u &&
         Hdr.PartOffset[0] == 101u && Hdr.PartSize[0] == 453u,
         "f1 partition log2 %u count %u %u/%u, expected 0 1 101/453",
         (unsigned)Hdr.Log2Parts, (unsigned)Hdr.PartCount,
         (unsigned)Hdr.PartOffset[0], (unsigned)Hdr.PartSize[0]);
   CHECK(Hdr.FilterType == 0u && Hdr.FilterLevel == 0u && Hdr.Sharpness == 0u &&
         Hdr.MbNoCoeffSkip == 1u && Hdr.YAcQi == 4u,
         "f1 compare fields %u %u %u %u %u, expected 0 0 0 1 4",
         (unsigned)Hdr.FilterType, (unsigned)Hdr.FilterLevel,
         (unsigned)Hdr.Sharpness, (unsigned)Hdr.MbNoCoeffSkip,
         (unsigned)Hdr.YAcQi);
}

/* hdr_parse 007 第 1 帧（帧间帧 225 字节，版本 1，两个 DCT 分区）：分区大小
 * 表 1 项，分区 0 自大小表之后起、分区 1 起于分区 0 的终点。 */
static void
case_hdr_007_f1 (void)
{
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_ERROR Err;

   CHECK(vcodec_vp8_hdr_parse(vp8_007_f1, sizeof(vp8_007_f1), &Hdr, &Err) ==
         VCODEC_VP8_OK, "007 f1 hdr_parse rejected");
   CHECK(Hdr.KeyFrame == 0u && Hdr.Version == 1u && Hdr.FirstPartSize == 84u,
         "007 f1 frame fields %u %u %u, expected 0 1 84",
         (unsigned)Hdr.KeyFrame, (unsigned)Hdr.Version,
         (unsigned)Hdr.FirstPartSize);
   CHECK(Hdr.HeaderBits == 173u, "007 f1 HeaderBits %u, expected 173",
         (unsigned)Hdr.HeaderBits);
   CHECK(Hdr.BoolValue == 0xBAu && Hdr.BoolRange == 0xBDu,
         "007 f1 bool 0x%X 0x%X, expected 0xBA 0xBD",
         (unsigned)Hdr.BoolValue, (unsigned)Hdr.BoolRange);
   CHECK(Hdr.CtrlBit == 205u, "007 f1 CtrlBit %u, expected 205",
         (unsigned)Hdr.CtrlBit);
   CHECK(Hdr.Log2Parts == 1u && Hdr.PartCount == 2u,
         "007 f1 partitions log2 %u count %u, expected 1 2",
         (unsigned)Hdr.Log2Parts, (unsigned)Hdr.PartCount);
   CHECK(Hdr.PartOffset[0] == 90u && Hdr.PartSize[0] == 45u,
         "007 f1 partition 0 %u/%u, expected 90/45",
         (unsigned)Hdr.PartOffset[0], (unsigned)Hdr.PartSize[0]);
   CHECK(Hdr.PartOffset[1] == 135u && Hdr.PartSize[1] == 90u,
         "007 f1 partition 1 %u/%u, expected 135/90",
         (unsigned)Hdr.PartOffset[1], (unsigned)Hdr.PartSize[1]);
   CHECK(Hdr.FilterType == 1u && Hdr.FilterLevel == 8u && Hdr.Sharpness == 1u &&
         Hdr.MbNoCoeffSkip == 1u && Hdr.YAcQi == 12u,
         "007 f1 compare fields %u %u %u %u %u, expected 1 8 1 1 12",
         (unsigned)Hdr.FilterType, (unsigned)Hdr.FilterLevel,
         (unsigned)Hdr.Sharpness, (unsigned)Hdr.MbNoCoeffSkip,
         (unsigned)Hdr.YAcQi);
}

/* hdr_parse 017 第 0 帧（关键帧 98 字节，第一分区 71，两个 DCT 分区）：两个
 * 分区都很短，分区大小表 1 项在偏移 81。 */
static void
case_hdr_017_f0 (void)
{
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_ERROR Err;

   CHECK(vcodec_vp8_hdr_parse(vp8_017_f0, sizeof(vp8_017_f0), &Hdr, &Err) ==
         VCODEC_VP8_OK, "017 f0 hdr_parse rejected");
   CHECK(Hdr.KeyFrame == 1u && Hdr.FirstPartSize == 71u &&
         Hdr.FirstPartOffset == 10u,
         "017 f0 frame fields %u %u %u, expected 1 71 10",
         (unsigned)Hdr.KeyFrame, (unsigned)Hdr.FirstPartSize,
         (unsigned)Hdr.FirstPartOffset);
   CHECK(Hdr.HeaderBits == 109u, "017 f0 HeaderBits %u, expected 109",
         (unsigned)Hdr.HeaderBits);
   CHECK(Hdr.BoolValue == 0x0Bu && Hdr.BoolRange == 0xC0u,
         "017 f0 bool 0x%X 0x%X, expected 0x0B 0xC0",
         (unsigned)Hdr.BoolValue, (unsigned)Hdr.BoolRange);
   CHECK(Hdr.CtrlBit == 197u, "017 f0 CtrlBit %u, expected 197",
         (unsigned)Hdr.CtrlBit);
   CHECK(Hdr.Log2Parts == 1u && Hdr.PartCount == 2u &&
         Hdr.PartOffset[0] == 84u && Hdr.PartSize[0] == 6u &&
         Hdr.PartOffset[1] == 90u && Hdr.PartSize[1] == 8u,
         "017 f0 partitions %u %u/%u %u/%u, expected 1 84/6 90/8",
         (unsigned)Hdr.Log2Parts, (unsigned)Hdr.PartOffset[0],
         (unsigned)Hdr.PartSize[0], (unsigned)Hdr.PartOffset[1],
         (unsigned)Hdr.PartSize[1]);
   CHECK(Hdr.FilterType == 0u && Hdr.FilterLevel == 47u && Hdr.Sharpness == 0u &&
         Hdr.MbNoCoeffSkip == 1u && Hdr.YAcQi == 105u,
         "017 f0 compare fields %u %u %u %u %u, expected 0 47 0 1 105",
         (unsigned)Hdr.FilterType, (unsigned)Hdr.FilterLevel,
         (unsigned)Hdr.Sharpness, (unsigned)Hdr.MbNoCoeffSkip,
         (unsigned)Hdr.YAcQi);
}

/* hdr_parse 017 第 1 帧（帧间帧 57 字节，两个 DCT 分区）。 */
static void
case_hdr_017_f1 (void)
{
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_ERROR Err;

   CHECK(vcodec_vp8_hdr_parse(vp8_017_f1, sizeof(vp8_017_f1), &Hdr, &Err) ==
         VCODEC_VP8_OK, "017 f1 hdr_parse rejected");
   CHECK(Hdr.KeyFrame == 0u && Hdr.FirstPartSize == 35u,
         "017 f1 frame fields %u %u, expected 0 35",
         (unsigned)Hdr.KeyFrame, (unsigned)Hdr.FirstPartSize);
   CHECK(Hdr.HeaderBits == 86u, "017 f1 HeaderBits %u, expected 86",
         (unsigned)Hdr.HeaderBits);
   CHECK(Hdr.BoolValue == 0x00u && Hdr.BoolRange == 0xB1u,
         "017 f1 bool 0x%X 0x%X, expected 0x00 0xB1",
         (unsigned)Hdr.BoolValue, (unsigned)Hdr.BoolRange);
   CHECK(Hdr.CtrlBit == 118u, "017 f1 CtrlBit %u, expected 118",
         (unsigned)Hdr.CtrlBit);
   CHECK(Hdr.Log2Parts == 1u && Hdr.PartCount == 2u &&
         Hdr.PartOffset[0] == 41u && Hdr.PartSize[0] == 9u &&
         Hdr.PartOffset[1] == 50u && Hdr.PartSize[1] == 7u,
         "017 f1 partitions %u %u/%u %u/%u, expected 1 41/9 50/7",
         (unsigned)Hdr.Log2Parts, (unsigned)Hdr.PartOffset[0],
         (unsigned)Hdr.PartSize[0], (unsigned)Hdr.PartOffset[1],
         (unsigned)Hdr.PartSize[1]);
   CHECK(Hdr.FilterLevel == 47u && Hdr.YAcQi == 126u,
         "017 f1 compare fields %u %u, expected 47 126",
         (unsigned)Hdr.FilterLevel, (unsigned)Hdr.YAcQi);
}

/* 帧头越出第一分区：帧标记改 D0 02 00 使第一分区只有 22 字节，帧头要走 183
 * 位、越出 22 × 8 位，拒绝值是移出数本身。 */
static void
case_hdr_overrun (void)
{
   uint8_t F[sizeof(vp8_001_f0)];
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_ERROR Err;

   memcpy(F, vp8_001_f0, sizeof(F));
   F[0] = 0xD0u;
   F[1] = 0x02u;
   F[2] = 0x00u;
   CHECK(vcodec_vp8_hdr_parse(F, sizeof(F), &Hdr, &Err) ==
         VCODEC_VP8_REJ_HDR_OVERRUN, "first part 22 not HDR_OVERRUN");
   CHECK(Err.Code == VCODEC_VP8_REJ_HDR_OVERRUN &&
         strcmp(Err.Field, "first_partition.bits") == 0 && Err.Value == 183u,
         "overrun err %s %u, expected first_partition.bits 183",
         Err.Field, (unsigned)Err.Value);
}

/* 分区判定：截到 83 字节时大小表（到 84）放不下；截到 89 字节时分区 0 的终
 * 点 90 越出帧；截到 90 字节时恰好通过且最后一个分区长度为 0。 */
static void
case_hdr_partition (void)
{
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_ERROR Err;

   CHECK(vcodec_vp8_hdr_parse(vp8_017_f0, 83u, &Hdr, &Err) ==
         VCODEC_VP8_REJ_PARTITION, "truncated to 83 not PARTITION");
   CHECK(Err.Code == VCODEC_VP8_REJ_PARTITION &&
         strcmp(Err.Field, "partition.table") == 0 && Err.Value == 84u,
         "table err %s %u, expected partition.table 84",
         Err.Field, (unsigned)Err.Value);

   CHECK(vcodec_vp8_hdr_parse(vp8_017_f0, 89u, &Hdr, &Err) ==
         VCODEC_VP8_REJ_PARTITION, "truncated to 89 not PARTITION");
   CHECK(Err.Code == VCODEC_VP8_REJ_PARTITION &&
         strcmp(Err.Field, "partition.size") == 0 && Err.Value == 90u,
         "size err %s %u, expected partition.size 90",
         Err.Field, (unsigned)Err.Value);

   CHECK(vcodec_vp8_hdr_parse(vp8_017_f0, 90u, &Hdr, &Err) == VCODEC_VP8_OK,
         "truncated to 90 rejected");
   CHECK(Hdr.PartOffset[0] == 84u && Hdr.PartSize[0] == 6u &&
         Hdr.PartOffset[1] == 90u && Hdr.PartSize[1] == 0u,
         "truncated to 90 partitions %u/%u %u/%u, expected 84/6 90/0",
         (unsigned)Hdr.PartOffset[0], (unsigned)Hdr.PartSize[0],
         (unsigned)Hdr.PartOffset[1], (unsigned)Hdr.PartSize[1]);
}

/* P1 概率表（脚本第 5 节）：规律输入——跳块与帧内概率 1～4、段树 5～7、亮度
 * 模式 8～11、色度模式 12～14、mv[i][j] = 20+19i+j、系数第 n 项（按
 * [i][j][k][l] 展平）= n % 251 + 1。核整表 CRC32、头三段与 MV 段的散布下
 * 标、系数头尾两档的边界；Pp 为 NULL 时输出保持原样。 */
static void
case_probs_pattern (void)
{
   static const uint8_t Head[24] = {
      1, 2, 3, 4, 5, 6, 7, 0, 8, 9, 10, 11, 12, 13, 14, 0,
      20, 39, 21, 40, 37, 38, 56, 57,
   };
   static const uint8_t Bound[12] = { 42, 43, 44, 45, 5, 6, 7, 8, 9, 10, 11, 0 };
   static const uint8_t CoefHead[8] = { 1, 2, 3, 4, 12, 13, 14, 15 };
   static const uint8_t Tail[8] = { 46, 47, 48, 49, 50, 51, 52, 0 };
   DXVA_PicParams_VP8 Pp;
   uint8_t Out[VCODEC_VP8_PROBS_SIZE];
   uint32_t I, J, K, L;

   memset(&Pp, 0, sizeof(Pp));
   Pp.prob_skip_false = 1u;
   Pp.prob_intra = 2u;
   Pp.prob_last = 3u;
   Pp.prob_golden = 4u;
   Pp.stVP8Segments.mb_segment_tree_probs[0] = 5u;
   Pp.stVP8Segments.mb_segment_tree_probs[1] = 6u;
   Pp.stVP8Segments.mb_segment_tree_probs[2] = 7u;
   for (I = 0u; I < 4u; I++)
      Pp.intra_16x16_prob[I] = (uint8_t)(8u + I);
   for (I = 0u; I < 3u; I++)
      Pp.intra_chroma_prob[I] = (uint8_t)(12u + I);
   for (I = 0u; I < 2u; I++) {
      for (J = 0u; J < 19u; J++)
         Pp.vp8_mv_update_probs[I][J] = (uint8_t)(20u + 19u * I + J);
   }
   for (I = 0u; I < 4u; I++) {
      for (J = 0u; J < 8u; J++) {
         for (K = 0u; K < 3u; K++) {
            for (L = 0u; L < 11u; L++) {
               uint32_t N = (I * 8u + J) * 3u * 11u + K * 11u + L;

               Pp.vp8_coef_update_probs[I][J][K][L] = (uint8_t)(N % 251u + 1u);
            }
         }
      }
   }

   memset(Out, 0xA5u, sizeof(Out));
   vcodec_vp8_probs_pack(&Pp, Out);
   CHECK(crc32_buf(Out, sizeof(Out)) == 0xD7496BCBu,
         "P1 crc32 0x%08X, expected 0xD7496BCB", crc32_buf(Out, sizeof(Out)));
   for (I = 0u; I < 24u; I++)
      CHECK(Out[I] == Head[I], "P1 [%u] %u, expected %u",
            (unsigned)I, (unsigned)Out[I], (unsigned)Head[I]);
   for (I = 0u; I < 8u; I++)
      CHECK(Out[24u + I] == (uint8_t)(29u + I), "P1 [%u] %u, expected %u",
            (unsigned)(24u + I), (unsigned)Out[24u + I], (unsigned)(29u + I));
   for (I = 0u; I < 8u; I++)
      CHECK(Out[32u + I] == (uint8_t)(48u + I), "P1 [%u] %u, expected %u",
            (unsigned)(32u + I), (unsigned)Out[32u + I], (unsigned)(48u + I));
   for (I = 0u; I < 7u; I++)
      CHECK(Out[40u + I] == (uint8_t)(22u + I), "P1 [%u] %u, expected %u",
            (unsigned)(40u + I), (unsigned)Out[40u + I], (unsigned)(22u + I));
   CHECK(Out[47] == 0u, "P1 [47] %u, expected 0", (unsigned)Out[47]);
   for (I = 0u; I < 7u; I++)
      CHECK(Out[48u + I] == (uint8_t)(41u + I), "P1 [%u] %u, expected %u",
            (unsigned)(48u + I), (unsigned)Out[48u + I], (unsigned)(41u + I));
   CHECK(Out[55] == 0u, "P1 [55] %u, expected 0", (unsigned)Out[55]);
   for (I = 0u; I < 8u; I++)
      CHECK(Out[56u + I] == CoefHead[I], "P1 [%u] %u, expected %u",
            (unsigned)(56u + I), (unsigned)Out[56u + I], (unsigned)CoefHead[I]);
   for (I = 0u; I < 12u; I++)
      CHECK(Out[436u + I] == Bound[I], "P1 [%u] %u, expected %u",
            (unsigned)(436u + I), (unsigned)Out[436u + I], (unsigned)Bound[I]);
   for (I = 0u; I < 8u; I++)
      CHECK(Out[1200u + I] == Tail[I], "P1 [%u] %u, expected %u",
            (unsigned)(1200u + I), (unsigned)Out[1200u + I], (unsigned)Tail[I]);

   /* 入参为 NULL 时整表不动（接口约定：什么也不做）。 */
   memset(Out, 0x5Au, sizeof(Out));
   vcodec_vp8_probs_pack(NULL, Out);
   CHECK(Out[0] == 0x5Au && Out[56] == 0x5Au && Out[1207] == 0x5Au,
         "P1 NULL Pp must not touch Out");
}

/* P2 概率表（脚本第 5 节）：RFC 6386 的缺省概率——系数概率用 default_coeff_
 * probs、mv 用 default_mv_context（两张表原样取自脚本的 carrays 输出），亮
 * 度模式 112,86,140,37、色度 162,101,204、段树 255，其余为 0。 */
static void
case_probs_default (void)
{
   DXVA_PicParams_VP8 Pp;
   uint8_t Out[VCODEC_VP8_PROBS_SIZE];
   uint32_t I;

   memset(&Pp, 0, sizeof(Pp));
   Pp.stVP8Segments.mb_segment_tree_probs[0] = 255u;
   Pp.stVP8Segments.mb_segment_tree_probs[1] = 255u;
   Pp.stVP8Segments.mb_segment_tree_probs[2] = 255u;
   Pp.intra_16x16_prob[0] = 112u;
   Pp.intra_16x16_prob[1] = 86u;
   Pp.intra_16x16_prob[2] = 140u;
   Pp.intra_16x16_prob[3] = 37u;
   Pp.intra_chroma_prob[0] = 162u;
   Pp.intra_chroma_prob[1] = 101u;
   Pp.intra_chroma_prob[2] = 204u;
   memcpy(Pp.vp8_mv_update_probs, vp8_default_mv_probs,
          sizeof(vp8_default_mv_probs));
   memcpy(Pp.vp8_coef_update_probs, vp8_default_coeff_probs,
          sizeof(vp8_default_coeff_probs));

   vcodec_vp8_probs_pack(&Pp, Out);
   CHECK(crc32_buf(Out, sizeof(Out)) == 0xFEBCB4EFu,
         "P2 crc32 0x%08X, expected 0xFEBCB4EF", crc32_buf(Out, sizeof(Out)));
   for (I = 56u; I < 60u; I++)
      CHECK(Out[I] == 128u, "P2 [%u] %u, expected 128",
            (unsigned)I, (unsigned)Out[I]);
   for (I = 440u; I < 447u; I++)
      CHECK(Out[I] == 128u, "P2 [%u] %u, expected 128",
            (unsigned)I, (unsigned)Out[I]);
   CHECK(Out[447] == 0u, "P2 [447] %u, expected 0", (unsigned)Out[447]);
}

/* L1～L4 的公共输入：滤波 40、类型 0（循环）、锐度 3、量化基值 100、五个量
 * 化差值 −3、2、−15、15、0，模式差值使能（4、−2、63、−63）与参考差值使能
 * （−1、0、1、2），跳块标志 1，版本 1；分段与版本按用例再改。 */
static void
fill_img_lfq (DXVA_PicParams_VP8 *Pp)
{
   memset(Pp, 0, sizeof(*Pp));
   Pp->filter_level = 40u;
   Pp->sharpness_level = 3u;
   Pp->base_qindex = 100u;
   Pp->y1dc_delta_q = -3;
   Pp->y2dc_delta_q = 2;
   Pp->y2ac_delta_q = -15;
   Pp->uvdc_delta_q = 15;
   Pp->uvac_delta_q = 0;
   Pp->mode_ref_lf_delta_enabled = 1u;
   Pp->mode_lf_deltas[0] = 4;
   Pp->mode_lf_deltas[1] = -2;
   Pp->mode_lf_deltas[2] = 63;
   Pp->mode_lf_deltas[3] = -63;
   Pp->ref_lf_deltas[0] = -1;
   Pp->ref_lf_deltas[1] = 0;
   Pp->ref_lf_deltas[2] = 1;
   Pp->ref_lf_deltas[3] = 2;
   Pp->mb_no_coeff_skip = 1u;
   Pp->version = 1u;
}

/* L1 不分段：段 0 用整帧的滤波与量化，差值全写，版本 1 的六抽头保持 0。 */
static void
case_img_lfq_l1 (void)
{
   DXVA_PicParams_VP8 Pp;
   VCODEC_VDPU121_IMG Img;

   fill_img_lfq(&Pp);
   memset(&Img, 0, sizeof(Img));
   vcodec_vp8_img_lfq(&Pp, &Img);
   check_reg(50, Img.R[VCODEC_VDPU121_IMG_INDEX(50)], 0x00000000u);
   check_reg(121, Img.R[VCODEC_VDPU121_IMG_INDEX(121)], 0x00003000u);
   check_reg(129, Img.R[VCODEC_VDPU121_IMG_INDEX(129)], 0x00A00000u);
   check_reg(130, Img.R[VCODEC_VDPU121_IMG_INDEX(130)], 0xE8832000u);
   check_reg(151, Img.R[VCODEC_VDPU121_IMG_INDEX(151)], 0x8BC00000u);
   check_reg(152, Img.R[VCODEC_VDPU121_IMG_INDEX(152)], 0x00000000u);
   check_reg(132, Img.R[VCODEC_VDPU121_IMG_INDEX(132)], 0x309F9FC1u);
   check_reg(133, Img.R[VCODEC_VDPU121_IMG_INDEX(133)], 0x0FE00082u);
   check_reg(59, Img.R[VCODEC_VDPU121_IMG_INDEX(59)], 0u);
   check_reg(125, Img.R[VCODEC_VDPU121_IMG_INDEX(125)], 0u);
   check_reg(126, Img.R[VCODEC_VDPU121_IMG_INDEX(126)], 0u);
   check_reg(127, Img.R[VCODEC_VDPU121_IMG_INDEX(127)], 0u);
   check_reg(128, Img.R[VCODEC_VDPU121_IMG_INDEX(128)], 0u);
   check_reg(153, Img.R[VCODEC_VDPU121_IMG_INDEX(153)], 0u);
   check_reg(154, Img.R[VCODEC_VDPU121_IMG_INDEX(154)], 0u);
   check_reg(155, Img.R[VCODEC_VDPU121_IMG_INDEX(155)], 0u);
   check_reg(156, Img.R[VCODEC_VDPU121_IMG_INDEX(156)], 0u);
   check_reg(157, Img.R[VCODEC_VDPU121_IMG_INDEX(157)], 0u);
   check_reg(158, Img.R[VCODEC_VDPU121_IMG_INDEX(158)], 0u);
}

/* L2 分段差值：段特征数据加整帧基值后钳到 0～63、0～127（−50 与 −120 钳到
 * 0），差值各位与 L1 相同。 */
static void
case_img_lfq_l2 (void)
{
   DXVA_PicParams_VP8 Pp;
   VCODEC_VDPU121_IMG Img;

   fill_img_lfq(&Pp);
   Pp.stVP8Segments.segmentation_enabled = 1u;
   Pp.stVP8Segments.update_mb_segmentation_data = 1u;
   Pp.stVP8Segments.mb_segement_abs_delta = 0u;
   Pp.stVP8Segments.segment_feature_data[1][0] = 10;
   Pp.stVP8Segments.segment_feature_data[1][1] = -50;
   Pp.stVP8Segments.segment_feature_data[1][2] = 30;
   Pp.stVP8Segments.segment_feature_data[1][3] = 0;
   Pp.stVP8Segments.segment_feature_data[0][0] = 20;
   Pp.stVP8Segments.segment_feature_data[0][1] = -120;
   Pp.stVP8Segments.segment_feature_data[0][2] = 40;
   Pp.stVP8Segments.segment_feature_data[0][3] = 0;
   memset(&Img, 0, sizeof(Img));
   vcodec_vp8_img_lfq(&Pp, &Img);
   check_reg(50, Img.R[VCODEC_VDPU121_IMG_INDEX(50)], 0x00000000u);
   check_reg(121, Img.R[VCODEC_VDPU121_IMG_INDEX(121)], 0x00003000u);
   check_reg(129, Img.R[VCODEC_VDPU121_IMG_INDEX(129)], 0x00C80FE8u);
   check_reg(130, Img.R[VCODEC_VDPU121_IMG_INDEX(130)], 0xE883C000u);
   check_reg(151, Img.R[VCODEC_VDPU121_IMG_INDEX(151)], 0x8BC3F864u);
   check_reg(152, Img.R[VCODEC_VDPU121_IMG_INDEX(152)], 0x00000000u);
   check_reg(132, Img.R[VCODEC_VDPU121_IMG_INDEX(132)], 0x309F9FC1u);
   check_reg(133, Img.R[VCODEC_VDPU121_IMG_INDEX(133)], 0x0FE00082u);
}

/* L3 分段绝对值：段特征数据就是各段的值，同样钳位（127 与 64 都在界内），差
 * 值各位与 L1 相同。 */
static void
case_img_lfq_l3 (void)
{
   DXVA_PicParams_VP8 Pp;
   VCODEC_VDPU121_IMG Img;

   fill_img_lfq(&Pp);
   Pp.stVP8Segments.segmentation_enabled = 1u;
   Pp.stVP8Segments.update_mb_segmentation_data = 1u;
   Pp.stVP8Segments.mb_segement_abs_delta = 1u;
   Pp.stVP8Segments.segment_feature_data[1][0] = 10;
   Pp.stVP8Segments.segment_feature_data[1][1] = 63;
   Pp.stVP8Segments.segment_feature_data[1][2] = 0;
   Pp.stVP8Segments.segment_feature_data[1][3] = 5;
   Pp.stVP8Segments.segment_feature_data[0][0] = 20;
   Pp.stVP8Segments.segment_feature_data[0][1] = 127;
   Pp.stVP8Segments.segment_feature_data[0][2] = 0;
   Pp.stVP8Segments.segment_feature_data[0][3] = 64;
   memset(&Img, 0, sizeof(Img));
   vcodec_vp8_img_lfq(&Pp, &Img);
   check_reg(50, Img.R[VCODEC_VDPU121_IMG_INDEX(50)], 0x00000000u);
   check_reg(121, Img.R[VCODEC_VDPU121_IMG_INDEX(121)], 0x00003000u);
   check_reg(129, Img.R[VCODEC_VDPU121_IMG_INDEX(129)], 0x002BF005u);
   check_reg(130, Img.R[VCODEC_VDPU121_IMG_INDEX(130)], 0xE880A07Fu);
   check_reg(151, Img.R[VCODEC_VDPU121_IMG_INDEX(151)], 0x8BC00040u);
   check_reg(152, Img.R[VCODEC_VDPU121_IMG_INDEX(152)], 0x00000000u);
   check_reg(132, Img.R[VCODEC_VDPU121_IMG_INDEX(132)], 0x309F9FC1u);
   check_reg(133, Img.R[VCODEC_VDPU121_IMG_INDEX(133)], 0x0FE00082u);
}

/* L4 版本 0：滤波为 0 关去块、跳块模式关、差值不使能；六抽头 11 个寄存器全
 * 写（10 位主抽头与 128 的两个 2 位边抽头，负系数取补码低位）。 */
static void
case_img_lfq_l4 (void)
{
   DXVA_PicParams_VP8 Pp;
   VCODEC_VDPU121_IMG Img;

   fill_img_lfq(&Pp);
   Pp.version = 0u;
   Pp.filter_level = 0u;
   Pp.mb_no_coeff_skip = 0u;
   Pp.mode_ref_lf_delta_enabled = 0u;
   memset(&Img, 0, sizeof(Img));
   vcodec_vp8_img_lfq(&Pp, &Img);
   check_reg(50, Img.R[VCODEC_VDPU121_IMG_INDEX(50)], 0x00000300u);
   check_reg(121, Img.R[VCODEC_VDPU121_IMG_INDEX(121)], 0x00002000u);
   check_reg(132, Img.R[VCODEC_VDPU121_IMG_INDEX(132)], 0x30000000u);
   check_reg(133, Img.R[VCODEC_VDPU121_IMG_INDEX(133)], 0x00000000u);
   check_reg(59, Img.R[VCODEC_VDPU121_IMG_INDEX(59)], 0x00080000u);
   check_reg(153, Img.R[VCODEC_VDPU121_IMG_INDEX(153)], 0x003FA1ECu);
   check_reg(154, Img.R[VCODEC_VDPU121_IMG_INDEX(154)], 0x033FFFD4u);
   check_reg(155, Img.R[VCODEC_VDPU121_IMG_INDEX(155)], 0x1B024FE0u);
   check_reg(156, Img.R[VCODEC_VDPU121_IMG_INDEX(156)], 0xFDC5D0C8u);
   check_reg(157, Img.R[VCODEC_VDPU121_IMG_INDEX(157)], 0xFEBF0134u);
   check_reg(158, Img.R[VCODEC_VDPU121_IMG_INDEX(158)], 0x137F0FE8u);
   check_reg(125, Img.R[VCODEC_VDPU121_IMG_INDEX(125)], 0x0C85DFDCu);
   check_reg(126, Img.R[VCODEC_VDPU121_IMG_INDEX(126)], 0xFE0241B0u);
   check_reg(127, Img.R[VCODEC_VDPU121_IMG_INDEX(127)], 0xFD7FF030u);
   check_reg(128, Img.R[VCODEC_VDPU121_IMG_INDEX(128)], 0x1EFFA9F6u);
}

/* 核整份映像的全部 109 项：Want 是期望的非 0 项（寄存器号、值）成对排列，
 * 表外的寄存器必须为 0——映像先填噪声，img_init 整块清 0 后未写的寄存器保
 * 持 0，公共段漏清一处就会在这里报出。 */
static void
check_img_full (const VCODEC_VDPU121_IMG *Img,
                const uint32_t Want[][2], uint32_t Count)
{
   uint32_t N, I, Got, Expected;

   for (N = VDPU121_REG_FIRST; N < VDPU121_REG_FIRST + VDPU121_REG_COUNT; N++) {
      Got = Img->R[VCODEC_VDPU121_IMG_INDEX(N)];
      Expected = 0u;
      for (I = 0u; I < Count; I++) {
         if (Want[I][0] == N)
            Expected = Want[I][1];
      }
      CHECK(Got == Expected, "R%u 0x%08X, expected 0x%08X",
            (unsigned)N, (unsigned)Got, (unsigned)Expected);
   }
}

/* V 系列的公共输入（脚本第 6 节的规则）：真实帧先 hdr_parse，DXVA 的滤波、
 * 量化与版本字段取解出值、其余清 0；表面表 1 当前 0x20000000、0 上一帧
 * 0x21000000、2 替代 0x22000000，黄金帧号 0x7F（无效，取当前帧）；Loc 是帧
 * 在码流缓冲里的偏移，BiasAlt 是替代帧的符号偏置；布局按 176×144。 */
static void
case_v_img (const uint8_t *Frame, uint32_t Length, uint32_t Loc,
            uint32_t BiasAlt, const char *Name,
            const uint32_t Want[][2], uint32_t Count)
{
   DXVA_PicParams_VP8 Pp;
   DXVA_Slice_VPx_Short Slice;
   VCODEC_VDPU121_SURFACE Surf[VCODEC_VDPU121_MAX_SURFACES];
   VCODEC_VDPU121_LAYOUT L;
   VCODEC_VDPU121_IMG Img;
   VCODEC_VP8_HDR Hdr;
   VCODEC_VP8_BUILD_IN In;

   CHECK(vcodec_vp8_hdr_parse(Frame, Length, &Hdr, NULL) == VCODEC_VP8_OK,
         "%s hdr_parse rejected", Name);
   memset(&Pp, 0, sizeof(Pp));
   Pp.version = Hdr.Version;
   Pp.filter_type = Hdr.FilterType;
   Pp.filter_level = Hdr.FilterLevel;
   Pp.sharpness_level = Hdr.Sharpness;
   Pp.mb_no_coeff_skip = Hdr.MbNoCoeffSkip;
   Pp.base_qindex = Hdr.YAcQi;
   Pp.width = 176u;
   Pp.height = 144u;
   Pp.ref_frame_sign_bias_altref = BiasAlt;
   Pp.CurrPic.Index7Bits = 1u;
   Pp.lst_fb_idx.Index7Bits = 0u;
   Pp.gld_fb_idx.Index7Bits = 0x7Fu;
   Pp.alt_fb_idx.Index7Bits = 2u;
   memset(&Slice, 0, sizeof(Slice));
   Slice.BSNALunitDataLocation = Loc;
   Slice.SliceBytesInBuffer = Length;
   memset(Surf, 0, sizeof(Surf));
   Surf[0].Luma = 0x21000000u;
   Surf[1].Luma = 0x20000000u;
   Surf[2].Luma = 0x22000000u;
   memset(&In, 0, sizeof(In));
   In.Pp = &Pp;
   In.Slice = &Slice;
   In.StreamGpu = 0x10000000u;
   In.Surfaces = Surf;
   In.ProbGpu = 0x30000000u;
   In.SegmapGpu = 0x31000000u;
   CHECK(vcodec_vdpu121_layout(176u, 144u, &L) == VCODEC_VDPU121_OK,
         "%s layout rejected", Name);
   memset(&Img, 0xA5u, sizeof(Img));
   vcodec_vp8_img(&In, &Hdr, &L, &Img);
   check_img_full(&Img, Want, Count);
}

/* V0（001 第 0 帧：关键帧、单分区、版本 0，Loc 0）：分区 0 起 244、控制分区
 * 位 271，关键帧三个参考与输出都写当前表面，六抽头段全写。 */
static void
case_img_v0 (void)
{
   static const uint32_t Want[][2] = {
      { 50, 0x00000100 }, { 51, 0x000001A8 }, { 53, 0x0000000A },
      { 54, 0x0000003F }, { 56, 0x00100000 }, { 57, 0x00000030 },
      { 59, 0x00080000 }, { 61, 0x30000000 }, { 63, 0x20000000 },
      { 64, 0x100000F0 }, { 120, 0x05804800 }, { 121, 0x00002000 },
      { 122, 0x803C68E8 }, { 124, 0x000000D5 }, { 125, 0x0C85DFDC },
      { 126, 0xFE0241B0 }, { 127, 0xFD7FF030 }, { 128, 0x1EFFA9F6 },
      { 130, 0x00002000 }, { 131, 0x20000000 }, { 136, 0x20000000 },
      { 137, 0x20000000 }, { 145, 0x10000020 }, { 149, 0x31000000 },
      { 153, 0x003FA1EC }, { 154, 0x033FFFD4 }, { 155, 0x1B024FE0 },
      { 156, 0xFDC5D0C8 }, { 157, 0xFEBF0134 }, { 158, 0x137F0FE8 },
   };

   case_v_img(vp8_001_f0, sizeof(vp8_001_f0), 0u, 0u, "V0",
              Want, (uint32_t)(sizeof(Want) / sizeof(Want[0])));
}

/* V1（001 第 1 帧：帧间帧、单分区，替代帧符号偏置 1，Loc 0）：pic_inter_e
 * 置位，替代帧地址低位带符号偏置，六抽头段因版本 0 仍写。 */
static void
case_img_v1 (void)
{
   static const uint32_t Want[][2] = {
      { 50, 0x00000100 }, { 51, 0x000001CA }, { 53, 0x0000000A },
      { 54, 0x0000003F }, { 56, 0x00100000 }, { 57, 0x00004030 },
      { 59, 0x00080000 }, { 61, 0x30000000 }, { 63, 0x20000000 },
      { 64, 0x10000060 }, { 120, 0x05804800 }, { 121, 0x00002000 },
      { 122, 0xA0AC858E }, { 124, 0x00000056 }, { 125, 0x0C85DFDC },
      { 126, 0xFE0241B0 }, { 127, 0xFD7FF030 }, { 128, 0x1EFFA9F6 },
      { 130, 0x00002000 }, { 131, 0x21000000 }, { 136, 0x20000000 },
      { 137, 0x22000001 }, { 145, 0x10000010 }, { 149, 0x31000000 },
      { 153, 0x003FA1EC }, { 154, 0x033FFFD4 }, { 155, 0x1B024FE0 },
      { 156, 0xFDC5D0C8 }, { 157, 0xFEBF0134 }, { 158, 0x137F0FE8 },
   };

   case_v_img(vp8_001_f1, sizeof(vp8_001_f1), 0u, 1u, "V1",
              Want, (uint32_t)(sizeof(Want) / sizeof(Want[0])));
}

/* V1L（同 V1 但帧在码流缓冲偏移 5、符号偏置 0）：一切偏移先加 Loc 再对齐，
 * 三个地址寄存器与起始位、两个长度都随之变，六抽头段因版本 0 仍写。 */
static void
case_img_v1l (void)
{
   static const uint32_t Want[][2] = {
      { 50, 0x00000100 }, { 51, 0x000001C7 }, { 53, 0x0000000A },
      { 54, 0x0000003F }, { 56, 0x00100000 }, { 57, 0x00004030 },
      { 59, 0x00080000 }, { 61, 0x30000000 }, { 63, 0x20000000 },
      { 64, 0x10000068 }, { 120, 0x05804800 }, { 121, 0x00002000 },
      { 122, 0x404C858E }, { 124, 0x00000053 }, { 125, 0x0C85DFDC },
      { 126, 0xFE0241B0 }, { 127, 0xFD7FF030 }, { 128, 0x1EFFA9F6 },
      { 130, 0x00002000 }, { 131, 0x21000000 }, { 136, 0x20000000 },
      { 137, 0x22000000 }, { 145, 0x10000018 }, { 149, 0x31000000 },
      { 153, 0x003FA1EC }, { 154, 0x033FFFD4 }, { 155, 0x1B024FE0 },
      { 156, 0xFDC5D0C8 }, { 157, 0xFEBF0134 }, { 158, 0x137F0FE8 },
   };

   case_v_img(vp8_001_f1, sizeof(vp8_001_f1), 5u, 0u, "V1L",
              Want, (uint32_t)(sizeof(Want) / sizeof(Want[0])));
}

/* V7（007 第 1 帧：帧间帧、2 个分区、版本 1，Loc 0）：分区 0 走 64 与 122、
 * 分区 1 走 140 与 121 的 DCT1 位；版本 1 无六抽头、滤波非 0 不关去块，量化
 * 基值取解出的 y_ac_qi 12。 */
static void
case_img_v7 (void)
{
   static const uint32_t Want[][2] = {
      { 51, 0x0000008C }, { 53, 0x0000000A }, { 54, 0x0000003F },
      { 56, 0x00100000 }, { 57, 0x00004030 }, { 61, 0x30000000 },
      { 63, 0x20000000 }, { 64, 0x10000058 }, { 120, 0x05804800 },
      { 121, 0xE0003000 }, { 122, 0x4034BABD }, { 124, 0x01000040 },
      { 129, 0x00200000 }, { 130, 0x00006000 }, { 131, 0x21000000 },
      { 132, 0x90000000 }, { 136, 0x20000000 }, { 137, 0x22000000 },
      { 140, 0x10000080 }, { 145, 0x10000018 }, { 149, 0x31000000 },
   };

   case_v_img(vp8_007_f1, sizeof(vp8_007_f1), 0u, 0u, "V7",
              Want, (uint32_t)(sizeof(Want) / sizeof(Want[0])));
}

/* 在排好序的写表里按偏移找一条；找不到回 NULL。 */
static const RKG_VID_REG_ENTRY *
entry_by_reg (const RKG_VID_SUB_PRIV *P, uint32_t Reg)
{
   for (uint32_t i = 0; i < P->Count; i++) {
      if ((uint32_t)P->Entry[i].Reg == Reg)
         return &P->Entry[i];
   }
   return NULL;
}

/*
 * 入口用例的公共输入：真实帧先 hdr_parse，DXVA 的帧标记四项、宽高、分区数、
 * 滤波与量化字段取解出值，其余清 0；表面 1 当前 0x20000000、0 上一帧
 * 0x21000000、2 替代 0x22000000，黄金帧号 0x7F（无效）；码流 0x10000000、
 * 概率表 0x30000000、分段图 0x31000000，帧长等于片的字节数。Loc 是帧在码流
 * 缓冲里的偏移，BiasAlt 是替代帧的符号偏置。返回帧头解析的结果。 */
static uint32_t
fill_build_in (const uint8_t *Frame, uint32_t Length, uint32_t Loc,
               uint32_t BiasAlt, DXVA_PicParams_VP8 *Pp,
               DXVA_Slice_VPx_Short *Slice, VCODEC_VDPU121_SURFACE *Surf,
               VCODEC_VP8_BUILD_IN *In, uint8_t *Prob, uint8_t *Segmap,
               uint32_t SegmapSize, VCODEC_VP8_HDR *Hdr)
{
   uint32_t Ret;

   memset(Hdr, 0, sizeof(*Hdr));
   Ret = vcodec_vp8_hdr_parse(Frame, Length, Hdr, NULL);

   memset(Pp, 0, sizeof(*Pp));
   Pp->frame_type = (Hdr->KeyFrame != 0u) ? 0u : 1u;
   Pp->version = Hdr->Version;
   Pp->show_frame = Hdr->ShowFrame;
   Pp->first_part_size = Hdr->FirstPartSize;
   Pp->width = (Hdr->KeyFrame != 0u) ? Hdr->Width : 176u;
   Pp->height = (Hdr->KeyFrame != 0u) ? Hdr->Height : 144u;
   Pp->log2_nbr_of_dct_partitions = Hdr->Log2Parts;
   Pp->filter_type = Hdr->FilterType;
   Pp->filter_level = Hdr->FilterLevel;
   Pp->sharpness_level = Hdr->Sharpness;
   Pp->mb_no_coeff_skip = Hdr->MbNoCoeffSkip;
   Pp->base_qindex = Hdr->YAcQi;
   Pp->ref_frame_sign_bias_altref = BiasAlt;
   Pp->CurrPic.Index7Bits = 1u;
   Pp->lst_fb_idx.Index7Bits = 0u;
   Pp->gld_fb_idx.Index7Bits = 0x7Fu;
   Pp->alt_fb_idx.Index7Bits = 2u;

   memset(Slice, 0, sizeof(*Slice));
   Slice->BSNALunitDataLocation = Loc;
   Slice->SliceBytesInBuffer = Length;

   memset(Surf, 0, VCODEC_VDPU121_MAX_SURFACES * sizeof(VCODEC_VDPU121_SURFACE));
   Surf[0].Luma = 0x21000000u;
   Surf[1].Luma = 0x20000000u;
   Surf[2].Luma = 0x22000000u;

   memset(In, 0, sizeof(*In));
   In->Pp = Pp;
   In->Slice = Slice;
   In->StreamGpu = 0x10000000u;
   In->StreamCpu = Frame;
   In->StreamLength = Length;
   In->Surfaces = Surf;
   In->ProbGpu = 0x30000000u;
   In->ProbCpu = Prob;
   In->SegmapGpu = 0x31000000u;
   In->SegmapCpu = Segmap;
   In->SegmapSize = SegmapSize;

   return Ret;
}

/*
 * 核入口发出的写表：107 条覆盖寄存器 50～158 除 55、58 的全部，偏移升序；每
 * 条的值与期望的映像逐条相同（Exp 是寄存器号与值的成对表，其余寄存器为 0）；
 * 地址标志只加在值非 0、且在单元 4 的 VP8 地址表里的条目上，条数为
 * ExpectAddrs。头按格式 0x20A 初始化。
 */
static void
check_build_table (const char *Name, const RKG_VID_SUB_PRIV *P,
                   const uint32_t *Exp, uint32_t ExpCount,
                   uint32_t ExpectAddrs)
{
   static const uint32_t addr_regs[15] = {
      61u, 63u, 64u, 131u, 136u, 137u, 140u, 141u, 142u, 143u, 144u, 145u,
      146u, 147u, 149u,
   };
   uint32_t Val[VDPU121_REG_COUNT];
   uint32_t Reg, N = 0u;

   memset(Val, 0, sizeof(Val));
   for (uint32_t k = 0; k + 1u < ExpCount; k += 2u)
      Val[VCODEC_VDPU121_IMG_INDEX(Exp[k])] = Exp[k + 1u];

   CHECK(P->Magic == RKG_VID_SUB_PRIV_MAGIC, "%s magic 0x%X", Name, P->Magic);
   CHECK(P->Version == RKG_VID_SUB_PRIV_VERSION, "%s version %u", Name,
         (unsigned)P->Version);
   CHECK(P->Unit == VCODEC_WTAB_UNIT_VDPU121, "%s unit %u, expected 4", Name,
         (unsigned)P->Unit);
   CHECK(P->Format == VCODEC_WTAB_FMT_VP8, "%s format 0x%X, expected 0x20A",
         Name, (unsigned)P->Format);
   CHECK(P->Flags == 0u, "%s header flags 0x%X", Name, P->Flags);
   CHECK(P->Count == 107u, "%s count %u, expected 107", Name, (unsigned)P->Count);

   for (Reg = VDPU121_REG_FIRST; Reg <= VDPU121_REG_LAST; Reg++) {
      if (Reg == 55u || Reg == 58u)
         continue;
      CHECK(entry_by_reg(P, Reg * 4u) != NULL,
            "%s missing register %u", Name, (unsigned)Reg);
   }

   for (uint32_t i = 0; i < P->Count; i++) {
      uint32_t Off = (uint32_t)P->Entry[i].Reg;
      uint32_t Val2;
      uint32_t IsAddr = 0u;

      CHECK((Off & 3u) == 0u, "%s offset 0x%X not aligned", Name, Off);
      Reg = Off / 4u;
      CHECK(Reg >= VDPU121_REG_FIRST && Reg <= VDPU121_REG_LAST,
            "%s entry %u offset 0x%X out of range", Name, (unsigned)i, Off);
      CHECK(Reg != 55u && Reg != 58u, "%s writes the kernel-owned register %u",
            Name, (unsigned)Reg);
      if (i != 0u)
         CHECK((uint32_t)P->Entry[i - 1u].Reg < Off,
               "%s entry %u offset 0x%X not ascending", Name, (unsigned)i, Off);

      Val2 = Val[VCODEC_VDPU121_IMG_INDEX(Reg)];
      CHECK(P->Entry[i].Value == Val2, "%s reg %u value 0x%08X, expected 0x%08X",
            Name, (unsigned)Reg, (unsigned)P->Entry[i].Value, (unsigned)Val2);

      for (uint32_t k = 0; k < 15u; k++) {
         if (addr_regs[k] == Reg && Val2 != 0u)
            IsAddr = 1u;
      }
      CHECK((uint32_t)P->Entry[i].Flags == (IsAddr ? RKG_VID_REG_F_IOVA : 0u),
            "%s reg %u flags 0x%X, expected 0x%X", Name, (unsigned)Reg,
            (unsigned)P->Entry[i].Flags, (unsigned)(IsAddr ? RKG_VID_REG_F_IOVA : 0u));
      N += IsAddr;
   }
   CHECK(N == ExpectAddrs, "%s %u flagged addresses, expected %u", Name,
         (unsigned)N, (unsigned)ExpectAddrs);
}

/* 核一次拒绝：原因码、字段名与取值三项，另核 Reg 与 SubCode 为 0（不是写表
 * 拒绝）、出参没有被填（Mismatch 仍为初值）。 */
static void
check_build_reject (const char *Name, VCODEC_VP8_BUILD_IN *In,
                    uint32_t Code, const char *Field, uint32_t Value)
{
   VCODEC_VP8_ERROR     Err;
   VCODEC_VP8_BUILD_OUT Out;
   RKG_VID_SUB_PRIV     P;
   uint32_t             Ret;

   memset(&Err, 0, sizeof(Err));
   memset(&Out, 0xAA, sizeof(Out));
   memset(&P, 0, sizeof(P));
   Ret = vcodec_vp8_build(In, &P, &Out, &Err);
   CHECK(Ret == Code, "%s returned %s, expected %s", Name,
         vcodec_vp8_reason_name(Ret), vcodec_vp8_reason_name(Code));
   CHECK(Err.Code == Code, "%s err code %s, expected %s", Name,
         vcodec_vp8_reason_name(Err.Code), vcodec_vp8_reason_name(Code));
   CHECK(Err.Field != NULL && strcmp(Err.Field, Field) == 0,
         "%s field %s, expected %s", Name,
         Err.Field != NULL ? Err.Field : "(null)", Field);
   CHECK(Err.Value == Value, "%s value %u, expected %u", Name,
         (unsigned)Err.Value, (unsigned)Value);
   CHECK(Err.Reg == 0u && Err.SubCode == 0u,
         "%s reg 0x%X subcode %u, expected 0 and 0", Name,
         (unsigned)Err.Reg, (unsigned)Err.SubCode);
   CHECK(Out.Mismatch != NULL, "%s filled the output on a reject", Name);
}

/* 核写表核对失败的拒绝：原因码、SubCode 与出错条目的偏移，另核核对层给的
 * 字段名与取值原样带出。 */
static void
check_build_wtab (const char *Name, VCODEC_VP8_BUILD_IN *In,
                  uint32_t SubCode, uint32_t Reg, const char *Field,
                  uint32_t Value)
{
   VCODEC_VP8_ERROR     Err;
   VCODEC_VP8_BUILD_OUT Out;
   RKG_VID_SUB_PRIV     P;
   uint32_t             Ret;

   memset(&Err, 0, sizeof(Err));
   memset(&Out, 0xAA, sizeof(Out));
   memset(&P, 0, sizeof(P));
   Ret = vcodec_vp8_build(In, &P, &Out, &Err);
   CHECK(Ret == VCODEC_VP8_REJ_WTAB, "%s returned %s, expected WTAB", Name,
         vcodec_vp8_reason_name(Ret));
   CHECK(Err.Code == VCODEC_VP8_REJ_WTAB, "%s err code %s, expected WTAB", Name,
         vcodec_vp8_reason_name(Err.Code));
   CHECK(Err.SubCode == SubCode, "%s subcode %s, expected %s", Name,
         vcodec_wtab_reason_name(Err.SubCode), vcodec_wtab_reason_name(SubCode));
   CHECK(Err.Reg == Reg, "%s reg 0x%X, expected 0x%X", Name,
         (unsigned)Err.Reg, (unsigned)Reg);
   CHECK(Err.Field != NULL && strcmp(Err.Field, Field) == 0,
         "%s field %s, expected %s", Name,
         Err.Field != NULL ? Err.Field : "(null)", Field);
   CHECK(Err.Value == Value, "%s value 0x%08X, expected 0x%08X", Name,
         (unsigned)Err.Value, (unsigned)Value);
   CHECK(Out.Mismatch != NULL, "%s filled the output on a reject", Name);
}

/* 端到端 V0：001 第 0 帧（关键帧、单分区、版本 0），分段图先填 0xA5。 */
static void
case_build_v0 (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x000001A8u, 53, 0x0000000Au, 54, 0x0000003Fu,
      56, 0x00100000u, 57, 0x00000030u, 59, 0x00080000u, 61, 0x30000000u,
      63, 0x20000000u, 64, 0x100000F0u, 120, 0x05804800u, 121, 0x00002000u,
      122, 0x803C68E8u, 124, 0x000000D5u, 125, 0x0C85DFDCu, 126, 0xFE0241B0u,
      127, 0xFD7FF030u, 128, 0x1EFFA9F6u, 130, 0x00002000u, 131, 0x20000000u,
      136, 0x20000000u, 137, 0x20000000u, 145, 0x10000020u, 149, 0x31000000u,
      153, 0x003FA1ECu, 154, 0x033FFFD4u, 155, 0x1B024FE0u, 156, 0xFDC5D0C8u,
      157, 0xFEBF0134u, 158, 0x137F0FE8u,
   };
   DXVA_PicParams_VP8 Pp;
   DXVA_Slice_VPx_Short Slice;
   VCODEC_VDPU121_SURFACE Surf[VCODEC_VDPU121_MAX_SURFACES];
   VCODEC_VP8_BUILD_IN In;
   VCODEC_VP8_BUILD_OUT Out;
   VCODEC_VP8_ERROR Err;
   VCODEC_VP8_HDR Hdr;
   RKG_VID_SUB_PRIV P;
   uint8_t Prob[VCODEC_VP8_PROBS_SIZE];
   uint8_t Prob2[VCODEC_VP8_PROBS_SIZE];
   uint8_t Segmap[64];
   uint32_t Ret;

   memset(Segmap, 0xA5, sizeof(Segmap));
   memset(&P, 0xAA, sizeof(P));
   memset(&Out, 0xA5, sizeof(Out));
   Ret = fill_build_in(vp8_001_f0, sizeof(vp8_001_f0), 0u, 0u, &Pp, &Slice,
                       Surf, &In, Prob, Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   CHECK(Ret == VCODEC_VP8_OK, "V0 build input rejected by hdr_parse");
   Ret = vcodec_vp8_build(&In, &P, &Out, &Err);
   CHECK(Ret == VCODEC_VP8_OK, "V0 build returned %s",
         vcodec_vp8_reason_name(Ret));
   CHECK(Err.Code == VCODEC_VP8_OK && Err.Field == NULL && Err.Value == 0u,
         "V0 err code %s field %s value %u", vcodec_vp8_reason_name(Err.Code),
         Err.Field != NULL ? Err.Field : "(null)", (unsigned)Err.Value);
   check_build_table("V0", &P, Exp,
                     (uint32_t)(sizeof(Exp) / sizeof(Exp[0])), 8u);

   for (uint32_t i = 0; i < sizeof(Segmap); i++)
      CHECK(Segmap[i] == 0u, "V0 segmap[%u] 0x%02X, expected 0", (unsigned)i,
            (unsigned)Segmap[i]);

   memset(Prob2, 0x5A, sizeof(Prob2));
   vcodec_vp8_probs_pack(&Pp, Prob2);
   CHECK(memcmp(Prob, Prob2, sizeof(Prob)) == 0,
         "V0 probability table differs from probs_pack");

   CHECK(Out.Mismatch == NULL, "V0 mismatch %s, expected NULL",
         Out.Mismatch != NULL ? Out.Mismatch : "(null)");
   CHECK(Out.MismatchHdr == 0u && Out.MismatchDxva == 0u,
         "V0 mismatch values %u and %u, expected 0 and 0",
         (unsigned)Out.MismatchHdr, (unsigned)Out.MismatchDxva);
   CHECK(memcmp(&Out.Hdr, &Hdr, sizeof(Hdr)) == 0,
         "V0 output header differs from the parsed header");
}

/* 端到端 V1：001 第 1 帧（帧间帧、单分区，替代帧符号偏置 1）；段图跨帧不变。 */
static void
case_build_v1 (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x000001CAu, 53, 0x0000000Au, 54, 0x0000003Fu,
      56, 0x00100000u, 57, 0x00004030u, 59, 0x00080000u, 61, 0x30000000u,
      63, 0x20000000u, 64, 0x10000060u, 120, 0x05804800u, 121, 0x00002000u,
      122, 0xA0AC858Eu, 124, 0x00000056u, 125, 0x0C85DFDCu, 126, 0xFE0241B0u,
      127, 0xFD7FF030u, 128, 0x1EFFA9F6u, 130, 0x00002000u, 131, 0x21000000u,
      136, 0x20000000u, 137, 0x22000001u, 145, 0x10000010u, 149, 0x31000000u,
      153, 0x003FA1ECu, 154, 0x033FFFD4u, 155, 0x1B024FE0u, 156, 0xFDC5D0C8u,
      157, 0xFEBF0134u, 158, 0x137F0FE8u,
   };
   DXVA_PicParams_VP8 Pp;
   DXVA_Slice_VPx_Short Slice;
   VCODEC_VDPU121_SURFACE Surf[VCODEC_VDPU121_MAX_SURFACES];
   VCODEC_VP8_BUILD_IN In;
   VCODEC_VP8_BUILD_OUT Out;
   VCODEC_VP8_ERROR Err;
   VCODEC_VP8_HDR Hdr;
   RKG_VID_SUB_PRIV P;
   uint8_t Prob[VCODEC_VP8_PROBS_SIZE];
   uint8_t Segmap[64];
   uint32_t Ret;

   memset(Segmap, 0xA5, sizeof(Segmap));
   memset(&P, 0xAA, sizeof(P));
   memset(&Out, 0xA5, sizeof(Out));
   Ret = fill_build_in(vp8_001_f1, sizeof(vp8_001_f1), 0u, 1u, &Pp, &Slice,
                       Surf, &In, Prob, Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   CHECK(Ret == VCODEC_VP8_OK, "V1 build input rejected by hdr_parse");
   Ret = vcodec_vp8_build(&In, &P, &Out, &Err);
   CHECK(Ret == VCODEC_VP8_OK, "V1 build returned %s",
         vcodec_vp8_reason_name(Ret));
   check_build_table("V1", &P, Exp, (uint32_t)(sizeof(Exp) / sizeof(Exp[0])),
                     8u);

   for (uint32_t i = 0; i < sizeof(Segmap); i++)
      CHECK(Segmap[i] == 0xA5u, "V1 segmap[%u] 0x%02X, expected 0xA5",
            (unsigned)i, (unsigned)Segmap[i]);

   CHECK(Out.Mismatch == NULL, "V1 mismatch %s, expected NULL",
         Out.Mismatch != NULL ? Out.Mismatch : "(null)");
}

/* 帧标记四项与关键帧尺寸的拒绝，以及尺寸不符只报告、不拒绝的一例。 */
static void
case_build_tag_dim (void)
{
   DXVA_PicParams_VP8 Pp;
   DXVA_Slice_VPx_Short Slice;
   VCODEC_VDPU121_SURFACE Surf[VCODEC_VDPU121_MAX_SURFACES];
   VCODEC_VP8_BUILD_IN In;
   VCODEC_VP8_BUILD_OUT Out;
   VCODEC_VP8_ERROR Err;
   VCODEC_VP8_HDR Hdr;
   RKG_VID_SUB_PRIV P;
   uint8_t Prob[VCODEC_VP8_PROBS_SIZE];
   uint8_t Segmap[64];
   uint32_t Ret;

   /* 帧间帧的第一分区长度交 97，码流解出 98。 */
   fill_build_in(vp8_001_f1, sizeof(vp8_001_f1), 0u, 1u, &Pp, &Slice, Surf,
                 &In, Prob, Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   Pp.first_part_size = 97u;
   check_build_reject("TAG first_part_size", &In, VCODEC_VP8_REJ_TAG,
                      "first_part_size", 98u);

   /* 帧间帧的帧类型交 0（关键帧），码流是帧间帧 1。 */
   fill_build_in(vp8_001_f1, sizeof(vp8_001_f1), 0u, 1u, &Pp, &Slice, Surf,
                 &In, Prob, Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   Pp.frame_type = 0u;
   check_build_reject("TAG frame_type", &In, VCODEC_VP8_REJ_TAG, "frame_type",
                      1u);

   /* 显示标志交 0，码流是 1。 */
   fill_build_in(vp8_001_f1, sizeof(vp8_001_f1), 0u, 1u, &Pp, &Slice, Surf,
                 &In, Prob, Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   Pp.show_frame = 0u;
   check_build_reject("TAG show_frame", &In, VCODEC_VP8_REJ_TAG, "show_frame",
                      1u);

   /* 关键帧的宽交 160、高交 128，码流是 176×144。 */
   fill_build_in(vp8_001_f0, sizeof(vp8_001_f0), 0u, 0u, &Pp, &Slice, Surf,
                 &In, Prob, Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   Pp.width = 160u;
   check_build_reject("DIMENSION width", &In, VCODEC_VP8_REJ_DIMENSION, "width",
                      176u);

   fill_build_in(vp8_001_f0, sizeof(vp8_001_f0), 0u, 0u, &Pp, &Slice, Surf,
                 &In, Prob, Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   Pp.height = 128u;
   check_build_reject("DIMENSION height", &In, VCODEC_VP8_REJ_DIMENSION,
                      "height", 144u);

   /* 滤波档位与 DXVA 不符只报告：寄存器 129 取 DXVA 的 5，寄存器 50 的关去块
    * 位随非 0 的档位清 0。 */
   fill_build_in(vp8_001_f1, sizeof(vp8_001_f1), 0u, 1u, &Pp, &Slice, Surf,
                 &In, Prob, Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   Pp.filter_level = 5u;
   memset(&Out, 0xA5, sizeof(Out));
   memset(&P, 0, sizeof(P));
   Ret = vcodec_vp8_build(&In, &P, &Out, &Err);
   CHECK(Ret == VCODEC_VP8_OK, "MISMATCH build returned %s",
         vcodec_vp8_reason_name(Ret));
   CHECK(Out.Mismatch != NULL && strcmp(Out.Mismatch, "filter_level") == 0,
         "MISMATCH field %s, expected filter_level",
         Out.Mismatch != NULL ? Out.Mismatch : "(null)");
   CHECK(Out.MismatchHdr == 0u && Out.MismatchDxva == 5u,
         "MISMATCH values %u and %u, expected 0 and 5",
         (unsigned)Out.MismatchHdr, (unsigned)Out.MismatchDxva);
   CHECK(entry_by_reg(&P, 129u * 4u) != NULL &&
         entry_by_reg(&P, 129u * 4u)->Value == 0x00140000u,
         "MISMATCH R129 0x%08X, expected 0x00140000",
         entry_by_reg(&P, 129u * 4u) != NULL
            ? (unsigned)entry_by_reg(&P, 129u * 4u)->Value : 0u);
   CHECK(entry_by_reg(&P, 50u * 4u) != NULL &&
         entry_by_reg(&P, 50u * 4u)->Value == 0u,
         "MISMATCH R50 0x%08X, expected 0",
         entry_by_reg(&P, 50u * 4u) != NULL
            ? (unsigned)entry_by_reg(&P, 50u * 4u)->Value : 0u);
}

/* 片表、对齐与写表核对的拒绝。 */
static void
case_build_slice_align (void)
{
   DXVA_PicParams_VP8 Pp;
   DXVA_Slice_VPx_Short Slice;
   VCODEC_VDPU121_SURFACE Surf[VCODEC_VDPU121_MAX_SURFACES];
   VCODEC_VP8_BUILD_IN In;
   VCODEC_VP8_HDR Hdr;
   uint8_t Prob[VCODEC_VP8_PROBS_SIZE];
   uint8_t Segmap[64];
   const uint32_t Length = (uint32_t)sizeof(vp8_001_f0);

   /* 片的字节数比码流缓冲多 1。 */
   fill_build_in(vp8_001_f0, Length, 0u, 0u, &Pp, &Slice, Surf, &In, Prob,
                 Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   In.StreamLength = Length - 1u;
   check_build_reject("SLICE bytes", &In, VCODEC_VP8_REJ_SLICE,
                      "slice.bytes_in_buffer", Length);

   /* 片被切开。 */
   fill_build_in(vp8_001_f0, Length, 0u, 0u, &Pp, &Slice, Surf, &In, Prob,
                 Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   Slice.wBadSliceChopping = 1u;
   check_build_reject("SLICE chop", &In, VCODEC_VP8_REJ_SLICE,
                      "slice.bad_slice_chopping", 1u);

   /* 三个地址各自的 8、64 字节对齐。 */
   fill_build_in(vp8_001_f0, Length, 0u, 0u, &Pp, &Slice, Surf, &In, Prob,
                 Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   In.StreamGpu = 0x10000004u;
   check_build_reject("ALIGN stream", &In, VCODEC_VP8_REJ_ALIGN, "stream_gpu",
                      0x10000004u);

   fill_build_in(vp8_001_f0, Length, 0u, 0u, &Pp, &Slice, Surf, &In, Prob,
                 Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   In.ProbGpu = 0x30000010u;
   check_build_reject("ALIGN prob", &In, VCODEC_VP8_REJ_ALIGN, "prob_gpu",
                      0x30000010u);

   fill_build_in(vp8_001_f0, Length, 0u, 0u, &Pp, &Slice, Surf, &In, Prob,
                 Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   In.SegmapGpu = 0x31000004u;
   check_build_reject("ALIGN segmap", &In, VCODEC_VP8_REJ_ALIGN, "segmap_gpu",
                      0x31000004u);

   /* 预留区 [0x30000000, 0x30001000) 覆盖概率表（寄存器 61）。 */
   fill_build_in(vp8_001_f0, Length, 0u, 0u, &Pp, &Slice, Surf, &In, Prob,
                 Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   In.ResvStart = 0x30000000u;
   In.ResvSize = 0x1000u;
   check_build_wtab("WTAB reserved", &In, VCODEC_WTAB_REJ_IOVA_RESV, 0x0F4u,
                    "entry.value", 0x30000000u);
}

/* 表面：当前表面没有原生缓冲；帧间帧的黄金帧号有效（3）而没有原生缓冲。 */
static void
case_build_surface (void)
{
   DXVA_PicParams_VP8 Pp;
   DXVA_Slice_VPx_Short Slice;
   VCODEC_VDPU121_SURFACE Surf[VCODEC_VDPU121_MAX_SURFACES];
   VCODEC_VP8_BUILD_IN In;
   VCODEC_VP8_HDR Hdr;
   uint8_t Prob[VCODEC_VP8_PROBS_SIZE];
   uint8_t Segmap[64];

   fill_build_in(vp8_001_f1, sizeof(vp8_001_f1), 0u, 1u, &Pp, &Slice, Surf,
                 &In, Prob, Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   Surf[1].Luma = 0u;
   check_build_reject("SURFACE current", &In, VCODEC_VP8_REJ_SURFACE,
                      "CurrPic.Index7Bits", 1u);

   fill_build_in(vp8_001_f1, sizeof(vp8_001_f1), 0u, 1u, &Pp, &Slice, Surf,
                 &In, Prob, Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   Pp.gld_fb_idx.Index7Bits = 3u;
   Surf[3].Luma = 0u;
   check_build_reject("SURFACE golden", &In, VCODEC_VP8_REJ_SURFACE,
                      "gld_fb_idx", 3u);
}

/* 帧头截短：001 第 0 帧帧标记改 D0 02 00（第一分区 22 字节），走读越出第一
 * 分区，解析层的原因码、字段名与取值原样带出。 */
static void
case_build_overrun (void)
{
   DXVA_PicParams_VP8 Pp;
   DXVA_Slice_VPx_Short Slice;
   VCODEC_VDPU121_SURFACE Surf[VCODEC_VDPU121_MAX_SURFACES];
   VCODEC_VP8_BUILD_IN In;
   VCODEC_VP8_HDR Hdr;
   uint8_t Prob[VCODEC_VP8_PROBS_SIZE];
   uint8_t Segmap[64];
   uint8_t Bad[664];

   memcpy(Bad, vp8_001_f0, sizeof(Bad));
   Bad[0] = 0xD0u;
   Bad[1] = 0x02u;
   Bad[2] = 0x00u;
   fill_build_in(Bad, (uint32_t)sizeof(Bad), 0u, 0u, &Pp, &Slice, Surf, &In,
                 Prob, Segmap, (uint32_t)sizeof(Segmap), &Hdr);
   check_build_reject("HDR_OVERRUN", &In, VCODEC_VP8_REJ_HDR_OVERRUN,
                      "first_partition.bits", 183u);
}

int
main(void)
{
   case_bool();
   case_prob_tables();
   case_frame_tag_f0();
   case_frame_tag_f1();
   case_frame_short();
   case_start_code();
   case_version();
   case_part_size();
   case_reason_name();
   case_hdr_f0();
   case_hdr_f1();
   case_hdr_007_f1();
   case_hdr_017_f0();
   case_hdr_017_f1();
   case_hdr_overrun();
   case_hdr_partition();
   case_probs_pattern();
   case_probs_default();
   case_img_lfq_l1();
   case_img_lfq_l2();
   case_img_lfq_l3();
   case_img_lfq_l4();
   case_img_v0();
   case_img_v1();
   case_img_v1l();
   case_img_v7();
   case_build_v0();
   case_build_v1();
   case_build_tag_dim();
   case_build_slice_align();
   case_build_surface();
   case_build_overrun();

   if (failures) {
      printf("vcodec_vp8: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_vp8: all passed\n");
   return 0;
}
