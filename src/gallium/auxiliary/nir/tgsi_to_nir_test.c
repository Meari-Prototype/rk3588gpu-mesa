/*
 * tgsi_to_nir_test.c -- tgsi_to_nir 的取数指令翻译单测。
 *
 * 三个用例都断翻译成功、NIR 过 nir_validate_shader；TXD 的梯度源与坐标族
 * 规定长度一致（非数组与坐标等长，数组少一层），带偏移的取数断偏移源同
 * 口径（偏移只看是否数组纹理）。
 *
 * 用例一输入开发板实测的像素着色器 TGSI 全文（逐行取自驱动日志，见
 * g_board_tgsi 的出处标注）：DirectX SDK 示例 ParallaxOcclusionMapping 的
 * ps_3_0 程序，202 条指令里有 1 条 BGNLOOP 内的 TXD 与 8 条 ELSE 分支里的
 * TXD、2 条 TEX。x64 开发板这份程序重翻时曾触发 nir_component_mask 的断言
 * （nir_num_components_valid），同一份文本 x86 与 x64 的首次翻译都通过。
 *
 * 用例二是合成程序：TXD 打在 2D 数组目标上，把坐标族源长度的口径固定。
 * 梯度与偏移的长度在 ttn_tex 按 instr 字段现算（ttn_tex_coord_like_size），
 * 不能经 nir_tex_instr_src_size 读还没赋值的槽：nir_tex_instr_create 用
 * gc_alloc 建 src 数组、不清零，槽里的 src_type 是堆垃圾，恰为 texture/
 * sampler_handle 的枚举值时长度算出 0，nir_trim_vector 里的
 * nir_component_mask 对 0 分量数断言、进程当场结束；取到其余值时长度与
 * instr 字段无关——数组取数的梯度按整层坐标截长，nir 校验按期望长度
 * （坐标减一层）拒绝，用例二在本机垃圾为零时也必拒。
 *
 * 用例三也是合成程序：TEX 打在 2D 数组目标上并带纹理偏移，补上坐标族第
 * 三个槽（offset）的调用点，偏移源按数组口径断成坐标减一层。
 *
 * 其后是输出写、控制点下标、resinfo、相对下标资源、系统值、MEMBAR、输入
 * 校验与声明回错的合成用例（test_* 各函数），走 tgsi_to_nir_noscreen，断解析
 * 后的 NIR 形状与回错原因。MEMBAR 的标志位按 TGSI_MEMBAR_* 的每一位各输入
 * 一遍，另输入不带任何位的 0。test_screen_paths 经假屏走 tgsi_to_nir_reason
 * （含收尾优化），覆盖只在有屏时出现的路径：系统值形式的位置、域着色器输出
 * 改临时变量与原因缓冲区。
 *
 * SPDX-License-Identifier: MIT
 * 文档：D11-SM5-T2N
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/nir/nir.h"
#include "glsl_types.h"
#include "nir/tgsi_to_nir.h"
#include "panfrost/compiler/pan_compiler.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "tgsi/tgsi_parse.h"
#include "tgsi/tgsi_text.h"
#include "util/macros.h"
#include "util/ralloc.h"

static unsigned g_failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);       \
         fprintf(stderr, __VA_ARGS__);                                         \
         fprintf(stderr, "\n");                                                \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 出处标注：DirectX SDK 示例 ParallaxOcclusionMapping 的 ps_3_0 程序，
 * 开发板实测，逐行取自驱动日志。 */
static const char g_board_tgsi[] =
   "FRAG\n"
   "PROPERTY FS_COORD_ORIGIN UPPER_LEFT\n"
   "PROPERTY FS_COORD_PIXEL_CENTER INTEGER\n"
   "DCL IN[0], TEXCOORD[0], PERSPECTIVE\n"
   "DCL IN[1], TEXCOORD[1], PERSPECTIVE\n"
   "DCL IN[2], TEXCOORD[2], PERSPECTIVE\n"
   "DCL IN[3], TEXCOORD[3], PERSPECTIVE\n"
   "DCL IN[4], TEXCOORD[4], PERSPECTIVE\n"
   "DCL IN[5], TEXCOORD[5], PERSPECTIVE\n"
   "DCL OUT[0], COLOR\n"
   "DCL SAMP[0]\n"
   "DCL SAMP[1]\n"
   "DCL CONST[0][0..13]\n"
   "DCL TEMP[0], LOCAL\n"
   "DCL TEMP[1..7]\n"
   "DCL TEMP[8], LOCAL\n"
   "DCL TEMP[9..12]\n"
   "IMM[0] FLT32 {    0.8800,     0.7700,    -0.8800,    -0.7700}\n"
   "IMM[1] FLT32 {    0.6600,     0.5500,    -0.6600,     4.0000}\n"
   "IMM[2] FLT32 {    6.0000,     0.4400,     0.3300,    -0.4400}\n"
   "IMM[3] FLT32 {    8.0000,    10.0000,     0.2200,    -0.2200}\n"
   "IMM[4] FLT32 {   12.0000,     0.6000,     0.4000,     0.0000}\n"
   "IMM[5] FLT32 {    1.0000,     3.0000,     2.0000,    -1.0000}\n"
   "IMM[6] FLT32 {    0.5000,     0.0000,     1.0000, 340282346638528859811704183484516925440.0000}\n"
   "IMM[7] INT32 {255, 0, -1, 0}\n"
   "IMM[8] FLT32 {-340282346638528859811704183484516925440.0000, 170141173319264429905852091742258462720.0000, -170141173319264429905852091742258462720.0000,     0.0000}\n"
   "  0: DP3 TEMP[0].x, IN[2], IN[2]\n"
   "  1: RSQ TEMP[0].x, TEMP[0].xxxx\n"
   "  2: MIN TEMP[0].x, IMM[6].wwww, TEMP[0].xxxx\n"
   "  3: MUL TEMP[1].xyz, IN[2], TEMP[0].xxxx\n"
   "  4: DP3 TEMP[0].x, IN[1], IN[1]\n"
   "  5: RSQ TEMP[0].x, TEMP[0].xxxx\n"
   "  6: MIN TEMP[0].x, IMM[6].wwww, TEMP[0].xxxx\n"
   "  7: MUL TEMP[2].xyz, IN[1], TEMP[0].xxxx\n"
   "  8: MUL TEMP[3].xy, CONST[0][8], IN[0]\n"
   "  9: DDX TEMP[3].zw, TEMP[3].xyxy\n"
   " 10: DDY TEMP[3].xy, TEMP[3]\n"
   " 11: MUL TEMP[3].xy, TEMP[3], TEMP[3]\n"
   " 12: MAD TEMP[3].xy, TEMP[3].zwzw, TEMP[3].zwzw, TEMP[3]\n"
   " 13: SGE TEMP[0], TEMP[3].xxxx, TEMP[3].yyyy\n"
   " 14: CMP TEMP[1].w, -TEMP[0], TEMP[3].xxxx, TEMP[3].yyyy\n"
   " 15: LG2 TEMP[0].x, |TEMP[1].wwww|\n"
   " 16: MAX TEMP[1].w, IMM[8].xxxx, TEMP[0].xxxx\n"
   " 17: MUL TEMP[1].w, TEMP[1].wwww, IMM[6].xxxx\n"
   " 18: SGE TEMP[0], TEMP[1].wwww, IMM[6].yyyy\n"
   " 19: CMP TEMP[3].x, -TEMP[0], TEMP[1].wwww, IMM[6].yyyy\n"
   " 20: ADD TEMP[1].w, -TEMP[3].xxxx, CONST[0][9].xxxx\n"
   " 21: SGE TEMP[0].x, CONST[0][9].xxxx, TEMP[3].xxxx\n"
   " 22: IF TEMP[0].xxxx :0\n"
   " 23:   DDX TEMP[3].yz, IN[0].xxyw\n"
   " 24:   DDY TEMP[4].xy, IN[0]\n"
   " 25:   DP3 TEMP[0].x, IN[5], IN[5]\n"
   " 26:   RSQ TEMP[0].x, TEMP[0].xxxx\n"
   " 27:   MIN TEMP[0].x, IMM[6].wwww, TEMP[0].xxxx\n"
   " 28:   MUL TEMP[5].xyz, IN[5], TEMP[0].xxxx\n"
   " 29:   DP3 TEMP[0].x, IN[4], IN[4]\n"
   " 30:   RSQ TEMP[0].x, TEMP[0].xxxx\n"
   " 31:   MIN TEMP[0].x, IMM[6].wwww, TEMP[0].xxxx\n"
   " 32:   MUL TEMP[6].xyz, IN[4], TEMP[0].xxxx\n"
   " 33:   DP3 TEMP[3].w, TEMP[5], TEMP[6]\n"
   " 34:   MUL TEMP[4].z, TEMP[3].wwww, CONST[0][12].xxxx\n"
   " 35:   MOV TEMP[5].x, CONST[0][12].xxxx\n"
   " 36:   MAD TEMP[3].w, TEMP[3].wwww, TEMP[5].xxxx, CONST[0][11].xxxx\n"
   " 37:   FRC TEMP[4].z, TEMP[4].zzzz\n"
   " 38:   ADD TEMP[4].w, TEMP[3].wwww, -TEMP[4].zzzz\n"
   " 39:   SGE TEMP[0], -TEMP[4].zzzz, IMM[4].wwww\n"
   " 40:   CMP TEMP[4].z, -TEMP[0], IMM[6].yyyy, IMM[6].zzzz\n"
   " 41:   SGE TEMP[0], TEMP[3].wwww, IMM[4].wwww\n"
   " 42:   CMP TEMP[3].w, -TEMP[0], IMM[6].yyyy, TEMP[4].zzzz\n"
   " 43:   ADD TEMP[3].w, TEMP[3].wwww, TEMP[4].wwww\n"
   " 44:   RCP TEMP[0], TEMP[3].wwww\n"
   " 45:   MIN TEMP[0], IMM[8].yyyy, TEMP[0]\n"
   " 46:   MAX TEMP[4].z, IMM[8].zzzz, TEMP[0]\n"
   " 47:   ADD TEMP[4].w, TEMP[3].wwww, IMM[6].zzzz\n"
   " 48:   MOV TEMP[5].xy, IN[0]\n"
   " 49:   MOV TEMP[5].z, IMM[6].yyyy\n"
   " 50:   MOV TEMP[6].zw, IMM[6].zzzz\n"
   " 51:   MOV TEMP[7], IMM[6].yyyy\n"
   " 52:   MOV TEMP[8].x, IMM[7].xyyy\n"
   " 53:   BGNLOOP :76\n"
   " 54:     ISGE TEMP[0].x, IMM[7].yyyy, TEMP[8].xxxx\n"
   " 55:     UIF TEMP[0].xxxx :57\n"
   " 56:       BRK\n"
   " 57:     ENDIF\n"
   " 58:     MOV TEMP[5].w, TEMP[3].wwww\n"
   " 59:     SGE TEMP[0].x, TEMP[5].zzzz, TEMP[5].wwww\n"
   " 60:     IF TEMP[0].xxxx :62\n"
   " 61:       BRK\n"
   " 62:     ENDIF\n"
   " 63:     MAD TEMP[5].xy, TEMP[4].zzzz, -IN[3], TEMP[5]\n"
   " 64:     TXD TEMP[9], TEMP[5], TEMP[3].yzzw, TEMP[4], SAMP[1], 2D\n"
   " 65:     ADD TEMP[6].x, -TEMP[4].zzzz, TEMP[6].zzzz\n"
   " 66:     ADD TEMP[5].w, -TEMP[9].wwww, TEMP[6].xxxx\n"
   " 67:     ADD TEMP[9].x, TEMP[5].zzzz, IMM[6].zzzz\n"
   " 68:     SGE TEMP[0], TEMP[5].wwww, IMM[4].wwww\n"
   " 69:     CMP TEMP[5].z, -TEMP[0], TEMP[9].xxxx, TEMP[4].wwww\n"
   " 70:     MOV TEMP[6].y, TEMP[9].wwww\n"
   " 71:     SGE TEMP[0], TEMP[5].wwww, IMM[4].wwww\n"
   " 72:     CMP TEMP[7], -TEMP[0], TEMP[7], TEMP[6]\n"
   " 73:     MOV TEMP[6].w, TEMP[9].wwww\n"
   " 74:     MOV TEMP[6].z, TEMP[6].xxxx\n"
   " 75:     UADD TEMP[8].x, TEMP[8], IMM[7].zzzz\n"
   " 76:   ENDLOOP :0\n"
   " 77:   ADD TEMP[3].w, -TEMP[7].wwww, TEMP[7].zzzz\n"
   " 78:   ADD TEMP[4].z, -TEMP[7].yyyy, TEMP[7].xxxx\n"
   " 79:   ADD TEMP[4].w, TEMP[3].wwww, -TEMP[4].zzzz\n"
   " 80:   MUL TEMP[4].z, TEMP[4].zzzz, TEMP[7].zzzz\n"
   " 81:   MAD TEMP[3].w, TEMP[7].xxxx, TEMP[3].wwww, -TEMP[4].zzzz\n"
   " 82:   RCP TEMP[0], TEMP[4].wwww\n"
   " 83:   MIN TEMP[0], IMM[8].yyyy, TEMP[0]\n"
   " 84:   MAX TEMP[4].z, IMM[8].zzzz, TEMP[0]\n"
   " 85:   MAD TEMP[3].w, TEMP[3].wwww, -TEMP[4].zzzz, IMM[6].zzzz\n"
   " 86:   SGE TEMP[0], -|TEMP[4].wwww|, IMM[4].wwww\n"
   " 87:   CMP TEMP[3].w, -TEMP[0], IMM[6].zzzz, TEMP[3].wwww\n"
   " 88:   MOV TEMP[5].xy, IN[0]\n"
   " 89:   MAD TEMP[4].zw, IN[3].xyxy, -TEMP[3].wwww, TEMP[5].xyxy\n"
   " 90:   ADD TEMP[1].w, TEMP[1].wwww, -IMM[6].zzzz\n"
   " 91:   FRC TEMP[3].w, TEMP[3].xxxx\n"
   " 92:   ADD TEMP[3].w, TEMP[3].xxxx, -TEMP[3].wwww\n"
   " 93:   ADD TEMP[3].w, -TEMP[3].wwww, TEMP[3].xxxx\n"
   " 94:   ADD TEMP[5].x, TEMP[3].wwww, TEMP[3].wwww\n"
   " 95:   SGE TEMP[0], IMM[6].zzzz, TEMP[5].xxxx\n"
   " 96:   CMP TEMP[6].x, -TEMP[0], IMM[6].zzzz, TEMP[5].xxxx\n"
   " 97:   MOV TEMP[5].yz, IMM[6].xyzy\n"
   " 98:   SGE TEMP[0], -CONST[0][6].xxxx, IMM[4].wwww\n"
   " 99:   CMP TEMP[5].x, -TEMP[0], TEMP[5].zzzz, TEMP[6].xxxx\n"
   "100:   LRP TEMP[5].zw, TEMP[3].wwww, IN[0].xyxy, TEMP[4]\n"
   "101:   MOV TEMP[6].xyw, IMM[6].zzzz\n"
   "102:   SGE TEMP[0], TEMP[1].wwww, IMM[4].wwww\n"
   "103:   CMP TEMP[6].z, -TEMP[0], IMM[6].zzzz, TEMP[5].xxxx\n"
   "104:   SGE TEMP[0], TEMP[1].wwww, IMM[4].wwww\n"
   "105:   CMP TEMP[5].xz, -TEMP[0], TEMP[4].zyww, TEMP[5].zyww\n"
   "106:   UIF CONST[0][13].xxxx :0\n"
   "107:     MOV TEMP[1].w, IMM[6].zzzz\n"
   "108:   ELSE :162\n"
   "109:     MUL TEMP[7].xy, TEMP[2], CONST[0][5].xxxx\n"
   "110:     TXD TEMP[9], TEMP[4].zwzw, TEMP[3].yzzw, TEMP[4], SAMP[1], 2D\n"
   "111:     MAD TEMP[10], TEMP[7].xyxy, IMM[0].xxyy, TEMP[4].zwzw\n"
   "112:     TXD TEMP[11], TEMP[10], TEMP[3].yzzw, TEMP[4], SAMP[1], 2D\n"
   "113:     ADD TEMP[3].w, -TEMP[9].wwww, TEMP[11].wwww\n"
   "114:     ADD TEMP[3].w, TEMP[3].wwww, IMM[0].zzzz\n"
   "115:     TXD TEMP[10], TEMP[10].zwzw, TEMP[3].yzzw, TEMP[4], SAMP[1], 2D\n"
   "116:     ADD TEMP[5].w, -TEMP[9].wwww, TEMP[10].wwww\n"
   "117:     ADD TEMP[5].w, TEMP[5].wwww, IMM[0].wwww\n"
   "118:     DP2 TEMP[0].x, TEMP[5].wwww, CONST[0][10].xxxx\n"
   "119:     ADD TEMP[5].y, TEMP[5].yyyy, TEMP[0].xxxx\n"
   "120:     MAD TEMP[10], TEMP[7].xyxy, IMM[1].xxyy, TEMP[4].zwzw\n"
   "121:     TXD TEMP[11], TEMP[10], TEMP[3].yzzw, TEMP[4], SAMP[1], 2D\n"
   "122:     ADD TEMP[5].w, -TEMP[9].wwww, TEMP[11].wwww\n"
   "123:     ADD TEMP[5].w, TEMP[5].wwww, IMM[1].zzzz\n"
   "124:     MUL TEMP[5].w, TEMP[5].wwww, CONST[0][10].xxxx\n"
   "125:     MUL TEMP[5].w, TEMP[5].wwww, IMM[1].wwww\n"
   "126:     TXD TEMP[10], TEMP[10].zwzw, TEMP[3].yzzw, TEMP[4], SAMP[1], 2D\n"
   "127:     ADD TEMP[7].z, -TEMP[9].wwww, TEMP[10].wwww\n"
   "128:     ADD TEMP[7].z, TEMP[7].zzzz, -IMM[1].yyyy\n"
   "129:     MUL TEMP[7].z, TEMP[7].zzzz, CONST[0][10].xxxx\n"
   "130:     MUL TEMP[7].z, TEMP[7].zzzz, IMM[2].xxxx\n"
   "131:     MAD TEMP[10], TEMP[7].xyxy, IMM[2].yyzz, TEMP[4].zwzw\n"
   "132:     TXD TEMP[11], TEMP[10], TEMP[3].yzzw, TEMP[4], SAMP[1], 2D\n"
   "133:     ADD TEMP[7].w, -TEMP[9].wwww, TEMP[11].wwww\n"
   "134:     ADD TEMP[7].w, TEMP[7].wwww, IMM[2].wwww\n"
   "135:     MUL TEMP[7].w, TEMP[7].wwww, CONST[0][10].xxxx\n"
   "136:     MUL TEMP[7].w, TEMP[7].wwww, IMM[3].xxxx\n"
   "137:     TXD TEMP[10], TEMP[10].zwzw, TEMP[3].yzzw, TEMP[4], SAMP[1], 2D\n"
   "138:     ADD TEMP[9].x, -TEMP[9].wwww, TEMP[10].wwww\n"
   "139:     ADD TEMP[9].x, TEMP[9].xxxx, -IMM[2].zzzz\n"
   "140:     MUL TEMP[9].x, TEMP[9].xxxx, CONST[0][10].xxxx\n"
   "141:     MUL TEMP[9].x, TEMP[9].xxxx, IMM[3].yyyy\n"
   "142:     MAD TEMP[4].zw, TEMP[7].xyxy, IMM[3].zzzz, TEMP[4]\n"
   "143:     TXD TEMP[4], TEMP[4].zwzw, TEMP[3].yzzw, TEMP[4], SAMP[1], 2D\n"
   "144:     ADD TEMP[3].y, -TEMP[9].wwww, TEMP[4].wwww\n"
   "145:     ADD TEMP[3].y, TEMP[3].yyyy, IMM[3].wwww\n"
   "146:     MUL TEMP[3].yw, TEMP[3], CONST[0][10].xxxx\n"
   "147:     MUL TEMP[3].y, TEMP[3].yyyy, IMM[4].xxxx\n"
   "148:     SGE TEMP[0], TEMP[3].wwww, TEMP[5].yyyy\n"
   "149:     CMP TEMP[4].x, -TEMP[0], TEMP[3].wwww, TEMP[5].yyyy\n"
   "150:     SGE TEMP[0], TEMP[4].xxxx, TEMP[5].wwww\n"
   "151:     CMP TEMP[3].z, -TEMP[0], TEMP[4].xxxx, TEMP[5].wwww\n"
   "152:     SGE TEMP[0], TEMP[3].zzzz, TEMP[7].zzzz\n"
   "153:     CMP TEMP[4].x, -TEMP[0], TEMP[3].zzzz, TEMP[7].zzzz\n"
   "154:     SGE TEMP[0], TEMP[4].xxxx, TEMP[7].wwww\n"
   "155:     CMP TEMP[3].z, -TEMP[0], TEMP[4].xxxx, TEMP[7].wwww\n"
   "156:     SGE TEMP[0], TEMP[3].zzzz, TEMP[9].xxxx\n"
   "157:     CMP TEMP[4].x, -TEMP[0], TEMP[3].zzzz, TEMP[9].xxxx\n"
   "158:     SGE TEMP[0], TEMP[4].xxxx, TEMP[3].yyyy\n"
   "159:     CMP TEMP[5].y, -TEMP[0], TEMP[4].xxxx, TEMP[3].yyyy\n"
   "160:     ADD TEMP[3].y, -TEMP[5].yyyy, IMM[6].zzzz\n"
   "161:     MAD TEMP[1].w, TEMP[3].yyyy, IMM[4].yyyy, IMM[4].zzzz\n"
   "162:   ENDIF\n"
   "163: ELSE :167\n"
   "164:   MOV TEMP[6], IMM[5].xxyx\n"
   "165:   MOV TEMP[5].xz, IN[0].xyyw\n"
   "166:   MOV TEMP[1].w, IMM[6].zzzz\n"
   "167: ENDIF\n"
   "168: TEX TEMP[4], TEMP[5].xzzw, SAMP[1], 2D\n"
   "169: MAD TEMP[4], TEMP[4], IMM[5].zzzz, IMM[5].wwww\n"
   "170: DP4 TEMP[3].y, TEMP[4], TEMP[4]\n"
   "171: RSQ TEMP[0], |TEMP[3].yyyy|\n"
   "172: MIN TEMP[3].y, IMM[6].wwww, TEMP[0]\n"
   "173: MUL TEMP[3].yzw, TEMP[3].yyyy, TEMP[4].xxyz\n"
   "174: TEX TEMP[4], TEMP[5].xzzw, SAMP[0], 2D\n"
   "175: MOV TEMP[2].w, -TEMP[2].yyyy\n"
   "176: DP3_SAT TEMP[2].y, TEMP[3].ywzw, TEMP[2].xzww\n"
   "177: DP3 TEMP[5].x, TEMP[1], TEMP[3].yzww\n"
   "178: ADD TEMP[5].x, TEMP[5].xxxx, TEMP[5].xxxx\n"
   "179: MAD TEMP[1].xyz, TEMP[5].xxxx, TEMP[3].yzww, -TEMP[1]\n"
   "180: DP3 TEMP[0].x, TEMP[1], TEMP[1]\n"
   "181: RSQ TEMP[0].x, TEMP[0].xxxx\n"
   "182: MIN TEMP[0].x, IMM[6].wwww, TEMP[0].xxxx\n"
   "183: MUL TEMP[5].xyz, TEMP[1], TEMP[0].xxxx\n"
   "184: DP3_SAT TEMP[1].x, TEMP[5].xzyw, TEMP[2].xzww\n"
   "185: POW TEMP[0].x, |TEMP[1].xxxx|, CONST[0][3].xxxx\n"
   "186: MIN TEMP[0].x, IMM[8].yyyy, TEMP[0].xxxx\n"
   "187: CMP_SAT TEMP[2].x, -|CONST[0][3].xxxx|, TEMP[0].xxxx, IMM[5].xxxx\n"
   "188: MUL TEMP[5], TEMP[2].xxxx, CONST[0][2]\n"
   "189: MOV TEMP[1].y, IMM[6].yyyy\n"
   "190: SGE TEMP[0], -CONST[0][4].xxxx, IMM[4].wwww\n"
   "191: CMP TEMP[5], -TEMP[0], TEMP[1].yyyy, TEMP[5]\n"
   "192: MOV TEMP[7], CONST[0][1]\n"
   "193: MAD TEMP[2], TEMP[2].yyyy, TEMP[7], CONST[0][0]\n"
   "194: MAD TEMP[2], TEMP[2], TEMP[4], TEMP[5]\n"
   "195: MUL TEMP[1], TEMP[1].wwww, TEMP[2]\n"
   "196: MUL TEMP[2], TEMP[6], TEMP[1]\n"
   "197: SGE TEMP[0], -CONST[0][6].xxxx, IMM[4].wwww\n"
   "198: CMP TEMP[1], -TEMP[0], TEMP[1], TEMP[2]\n"
   "199: SGE TEMP[0], -CONST[0][7].xxxx, IMM[4].wwww\n"
   "200: CMP TEMP[12], -TEMP[0], TEMP[1], TEMP[3].xxxx\n"
   "201: MOV OUT[0], TEMP[12]\n"
   "202: END\n"
   ;

/* 合成用例：最小像素程序，TXD 打在 2D 数组目标上（坐标三分量、梯度两
 * 分量）。 */
static const char g_array_txd_tgsi[] =
   "FRAG\n"
   "PROPERTY FS_COORD_ORIGIN UPPER_LEFT\n"
   "PROPERTY FS_COORD_PIXEL_CENTER INTEGER\n"
   "DCL IN[0], TEXCOORD[0], PERSPECTIVE\n"
   "DCL OUT[0], COLOR\n"
   "DCL SAMP[0]\n"
   "DCL TEMP[0], LOCAL\n"
   "DCL TEMP[1], LOCAL\n"
   "  0: MOV TEMP[0], IN[0]\n"
   "  1: TXD TEMP[1], TEMP[0], TEMP[0], TEMP[0], SAMP[0], 2D_ARRAY\n"
   "  2: MOV OUT[0], TEMP[1]\n"
   "  3: END\n"
   ;

/* 合成用例：最小像素程序，TEX 打在 2D 数组目标上并带纹理偏移（坐标三
 * 分量、偏移两分量），覆盖 ttn_tex_coord_like_size 的 offset 调用点。 */
static const char g_array_tex_offset_tgsi[] =
   "FRAG\n"
   "PROPERTY FS_COORD_ORIGIN UPPER_LEFT\n"
   "PROPERTY FS_COORD_PIXEL_CENTER INTEGER\n"
   "DCL IN[0], TEXCOORD[0], PERSPECTIVE\n"
   "DCL OUT[0], COLOR\n"
   "DCL SAMP[0]\n"
   "DCL TEMP[0], LOCAL\n"
   "DCL TEMP[1], LOCAL\n"
   "  0: MOV TEMP[0], IN[0]\n"
   "  1: TEX TEMP[1], TEMP[0], SAMP[0], 2D_ARRAY, TEMP[0].xyz\n"
   "  2: MOV OUT[0], TEMP[1]\n"
   "  3: END\n"
   ;

static const nir_shader_compiler_options *g_opts;

/* 假屏：tgsi_to_nir_reason() 只读 nir_options、caps 与 shader_caps，
 * finalize_nir 为空时做 tgsi_to_nir 自己的收尾优化。caps 取 panfrost 的
 * 取值：位置、正反面与点坐标是系统值，只原生给整数像素中心，有整数指令；
 * 槽上限取 gallium 的上限。 */
static struct pipe_screen g_screen;

static void
init_screen(void)
{
   struct pipe_caps *caps = (struct pipe_caps *)&g_screen.caps;

   caps->fs_face_is_integer_sysval = true;
   caps->fs_position_is_sysval = true;
   caps->fs_point_is_sysval = true;
   caps->fs_coord_pixel_center_integer = true;
   caps->fs_coord_pixel_center_half_integer = false;
   for (unsigned i = 0; i <= MESA_SHADER_COMPUTE; i++) {
      struct pipe_shader_caps *sc =
         (struct pipe_shader_caps *)&g_screen.shader_caps[i];

      sc->integers = true;
      sc->max_sampler_views = PIPE_MAX_SHADER_SAMPLER_VIEWS;
      sc->max_texture_samplers = PIPE_MAX_SAMPLERS;
      g_screen.nir_options[i] = g_opts;
   }
}

/* 把 TGSI 文本转成令牌，调用方 free()。文本本身不合法算失败。 */
static struct tgsi_token *
ttn_tokens(const char *name, const char *text)
{
   struct tgsi_token *tokens = malloc(4096 * sizeof(*tokens));

   CHECK(tokens != NULL, "%s: out of memory", name);
   if (!tokens)
      return NULL;
   if (!tgsi_text_translate(text, tokens, 4096)) {
      CHECK(false, "%s: tgsi_text_translate rejected the text", name);
      free(tokens);
      return NULL;
   }
   return tokens;
}

/* 把 TGSI 文本翻成 NIR（不经屏，不做收尾优化）。 */
static nir_shader *
ttn_text(const char *name, const char *text)
{
   struct tgsi_token *tokens = ttn_tokens(name, text);
   nir_shader *nir;

   if (!tokens)
      return NULL;
   nir = tgsi_to_nir_noscreen(tokens, g_opts);
   free(tokens);
   return nir;
}

/* 经假屏翻译（含收尾优化），失败原因同时写进 reason。 */
static nir_shader *
ttn_screen_text(const char *name, const char *text, char *reason,
                size_t reason_size)
{
   struct tgsi_token *tokens = ttn_tokens(name, text);
   nir_shader *nir;

   if (!tokens)
      return NULL;
   nir = tgsi_to_nir_reason(tokens, &g_screen, false, reason, reason_size);
   free(tokens);
   return nir;
}

/* 翻译应当成功；失败时记一条并打印原因。 */
static nir_shader *
ttn_expect_ok(const char *name, const char *text)
{
   nir_shader *nir = ttn_text(name, text);

   CHECK(nir != NULL, "%s: tgsi_to_nir failed: %s", name,
         tgsi_to_nir_last_error() ? tgsi_to_nir_last_error() : "(none)");
   if (nir) {
      nir_validate_shader(nir, name);
      CHECK(tgsi_to_nir_last_error() == NULL,
            "%s: a successful translation left the reason \"%s\"", name,
            tgsi_to_nir_last_error());
   }
   return nir;
}

/* 翻译应当失败，原因里含 want。 */
static void
ttn_expect_fail(const char *name, const char *text, const char *want)
{
   nir_shader *nir = ttn_text(name, text);
   const char *why = tgsi_to_nir_last_error();

   CHECK(nir == NULL, "%s: tgsi_to_nir should refuse", name);
   CHECK(why && strstr(why, want), "%s: reason \"%s\", want it to contain "
         "\"%s\"", name, why ? why : "(null)", want);
   if (nir)
      ralloc_free(nir);
}

static unsigned
count_intrinsic(nir_shader *nir, nir_intrinsic_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               n++;
         }
      }
   }
   return n;
}

static unsigned
count_alu(nir_shader *nir, nir_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == op)
               n++;
         }
      }
   }
   return n;
}

/* op 的取数指令里带 nir_tex_src_texture_offset 的条数。 */
static unsigned
count_tex_with_offset(nir_shader *nir, nir_texop op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_tex)
               continue;
            nir_tex_instr *tex = nir_instr_as_tex(instr);
            if (tex->op == op &&
                nir_tex_instr_src_index(tex, nir_tex_src_texture_offset) >= 0)
               n++;
         }
      }
   }
   return n;
}

static unsigned
count_ifs(nir_shader *nir)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_cf_node *parent = block->cf_node.parent;

         if (parent && parent->type == nir_cf_node_if &&
             block == nir_if_first_then_block(nir_cf_node_as_if(parent)))
            n++;
      }
   }
   return n;
}

/* 变量上的 load_deref / store_deref 条数；const_index 不为 NULL 时另数最外层
 * 数组下标是常量的条数。 */
static unsigned
count_var_access(nir_shader *nir, const nir_variable *var,
                 nir_intrinsic_op op, unsigned *const_index)
{
   unsigned n = 0;

   if (const_index)
      *const_index = 0;
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != op)
               continue;
            nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
            if (nir_deref_instr_get_variable(deref) != var)
               continue;
            n++;
            if (const_index && deref->deref_type == nir_deref_type_array &&
                nir_src_is_const(deref->arr.index))
               (*const_index)++;
         }
      }
   }
   return n;
}

/* 输出寄存器的相对下标写：不在 TGSI 数组里的输出在候选输出上条件写，不再
 * 发越界的 store_reg_indirect；外壳的控制点输出写 [调用号][寄存器]，收尾不再
 * 经寄存器存；细分因子带下标的多分量写回错。 */
static void
test_output_writes(void)
{
   nir_shader *nir;

   nir = ttn_expect_ok("vs_relative_output",
      "VERT\n"
      "DCL IN[0]\n"
      "DCL OUT[0], POSITION\n"
      "DCL OUT[1], GENERIC[0]\n"
      "DCL OUT[2], GENERIC[1]\n"
      "DCL ADDR[0]\n"
      "IMM[0] UINT32 {1, 0, 0, 0}\n"
      "  0: MOV OUT[0], IN[0]\n"
      "  1: UARL ADDR[0].x, IMM[0].xxxx\n"
      "  2: MOV OUT[ADDR[0].x+1], IN[0]\n"
      "  3: END\n");
   if (nir) {
      CHECK(count_intrinsic(nir, nir_intrinsic_store_reg_indirect) == 0,
            "vs_relative_output: %u store_reg_indirect, want 0",
            count_intrinsic(nir, nir_intrinsic_store_reg_indirect));
      /* 候选是 OUT[1] 与 OUT[2]，各一个条件写。 */
      CHECK(count_ifs(nir) == 2, "vs_relative_output: %u ifs, want 2",
            count_ifs(nir));
      ralloc_free(nir);
   }

   static const char hs_relative[] =
      "TESS_CTRL\n"
      "PROPERTY TCS_VERTICES_OUT 3\n"
      "DCL OUT[0], GENERIC[0]\n"
      "DCL OUT[1], GENERIC[1]\n"
      "DCL OUT[2], TESSOUTER\n"
      "DCL ADDR[0]\n"
      "IMM[0] UINT32 {1, 0, 0, 0}\n"
      "IMM[1] FLT32 {    1.0000,     2.0000,     3.0000,     4.0000}\n"
      "  0: UARL ADDR[0].x, IMM[0].xxxx\n"
      "  1: MOV OUT[ADDR[0].x+0], IMM[1]\n"
      "  2: MOV OUT[2].x, IMM[1].xxxx\n"
      "  3: END\n";
   nir = ttn_expect_ok("hs_relative_output", hs_relative);
   if (nir) {
      nir_variable *o0 =
         nir_find_variable_with_location(nir, nir_var_shader_out,
                                         VARYING_SLOT_VAR0);
      nir_variable *o1 =
         nir_find_variable_with_location(nir, nir_var_shader_out,
                                         VARYING_SLOT_VAR1);
      nir_variable *outer =
         nir_find_variable_with_location(nir, nir_var_shader_out,
                                         VARYING_SLOT_TESS_LEVEL_OUTER);
      unsigned cst;

      CHECK(o0 && o1 && outer, "hs_relative_output: outputs missing");
      if (o0 && o1 && outer) {
         /* 相对下标选中的是寄存器，控制点下标是调用号，不是常量。 */
         CHECK(count_var_access(nir, o0, nir_intrinsic_store_deref, &cst) == 1 &&
                  cst == 0,
               "hs_relative_output: OUT[0] stores %u (constant cp %u), want "
               "1 (0)", count_var_access(nir, o0, nir_intrinsic_store_deref,
                                         NULL), cst);
         CHECK(count_var_access(nir, o1, nir_intrinsic_store_deref, &cst) == 1 &&
                  cst == 0,
               "hs_relative_output: OUT[1] stores %u (constant cp %u), want "
               "1 (0)", count_var_access(nir, o1, nir_intrinsic_store_deref,
                                         NULL), cst);
         CHECK(count_var_access(nir, outer, nir_intrinsic_store_deref, NULL) == 1,
               "hs_relative_output: %u tessellation factor stores, want 1",
               count_var_access(nir, outer, nir_intrinsic_store_deref, NULL));
      }
      CHECK(count_intrinsic(nir, nir_intrinsic_load_invocation_id) >= 1,
            "hs_relative_output: no load_invocation_id");
      /* 只剩写地址寄存器的那一条；外壳没有输出寄存器。 */
      CHECK(count_intrinsic(nir, nir_intrinsic_store_reg) == 1,
            "hs_relative_output: %u store_reg, want 1 (the address register)",
            count_intrinsic(nir, nir_intrinsic_store_reg));
      ralloc_free(nir);
   }

   ttn_expect_fail("hs_factor_indexed_multi",
      "TESS_CTRL\n"
      "PROPERTY TCS_VERTICES_OUT 3\n"
      "DCL OUT[0], TESSOUTER\n"
      "DCL ADDR[0]\n"
      "IMM[0] UINT32 {1, 0, 0, 0}\n"
      "  0: UARL ADDR[0].x, IMM[0].xxxx\n"
      "  1: MOV OUT[ADDR[0].x+0].xy, IMM[0].xxxx\n"
      "  2: END\n",
      "an indexed factor write takes one component");

   /* 补丁常量各是单独的 vec4 变量，没有数组可按相对下标寻址。 */
   ttn_expect_fail("hs_patch_indirect_write",
      "TESS_CTRL\n"
      "PROPERTY TCS_VERTICES_OUT 3\n"
      "DCL OUT[0], TESSOUTER\n"
      "DCL OUT[1], PATCH[0]\n"
      "DCL OUT[2], PATCH[1]\n"
      "DCL ADDR[0]\n"
      "IMM[0] UINT32 {0, 0, 0, 0}\n"
      "  0: UARL ADDR[0].x, IMM[0].xxxx\n"
      "  1: MOV OUT[ADDR[0].x+1], IMM[0]\n"
      "  2: END\n",
      "indirect write to patch output 1");

   ttn_expect_fail("vs_2d_output",
      "VERT\n"
      "DCL OUT[0], POSITION\n"
      "IMM[0] FLT32 {    1.0000,     2.0000,     3.0000,     4.0000}\n"
      "  0: MOV OUT[1][0], IMM[0]\n"
      "  1: END\n",
      "only hull shader control point outputs take one");
}

/* 控制点下标：常量越界回错并写下标；外壳合并阶段读自己的细分因子拼成
 * 四分量（四个元素各载入一次）。 */
static void
test_control_points(void)
{
   nir_shader *nir;

   ttn_expect_fail("hs_output_cp_oob",
      "TESS_CTRL\n"
      "PROPERTY TCS_VERTICES_OUT 3\n"
      "DCL OUT[0], GENERIC[0]\n"
      "DCL OUT[1], GENERIC[1]\n"
      "  0: MOV OUT[1], OUT[5][0]\n"
      "  1: END\n",
      "vertex index 5 out of range (3 vertices)");

   nir = ttn_expect_ok("hs_read_factors",
      "TESS_CTRL\n"
      "PROPERTY TCS_VERTICES_OUT 3\n"
      "DCL OUT[0], GENERIC[0]\n"
      "DCL OUT[1], TESSOUTER\n"
      "IMM[0] FLT32 {    1.0000,     2.0000,     3.0000,     4.0000}\n"
      "  0: MOV OUT[1].x, IMM[0].xxxx\n"
      "  1: MOV OUT[1].y, IMM[0].yyyy\n"
      "  2: MOV OUT[0], OUT[1].yyyy\n"
      "  3: END\n");
   if (nir) {
      nir_variable *outer =
         nir_find_variable_with_location(nir, nir_var_shader_out,
                                         VARYING_SLOT_TESS_LEVEL_OUTER);
      CHECK(outer && count_var_access(nir, outer, nir_intrinsic_load_deref,
                                      NULL) == 4,
            "hs_read_factors: %u factor loads, want 4 (one per element)",
            outer ? count_var_access(nir, outer, nir_intrinsic_load_deref,
                                     NULL) : 0);
      ralloc_free(nir);
   }
}

/* resinfo 越界 mip 归零（lod >= 级数的比较）；相对下标的 resinfo、
 * sampleinfo、samplepos 的尺寸与采样数查询带 texture_offset；相对下标取数的
 * t#、s# 登记到 D3D 的槽上限（没有屏时 128、16）。 */
static void
test_resources(void)
{
   nir_shader *nir;

   nir = ttn_expect_ok("ps_resinfo",
      "FRAG\n"
      "DCL OUT[0], COLOR\n"
      "DCL SVIEW[0], 2D, FLOAT\n"
      "DCL TEMP[0]\n"
      "IMM[0] UINT32 {3, 0, 0, 0}\n"
      "  0: SVIEWINFO TEMP[0], IMM[0].xxxx, SVIEW[0]\n"
      "  1: MOV OUT[0], TEMP[0]\n"
      "  2: END\n");
   if (nir) {
      CHECK(count_alu(nir, nir_op_uge) >= 1,
            "ps_resinfo: no lod >= levels comparison");
      ralloc_free(nir);
   }

   /* 相对下标的 resinfo：txs 与 query_levels 各带一个动态偏移，从基址起的槽
    * 都登记进 textures_used。 */
   nir = ttn_expect_ok("ps_indirect_resinfo",
      "FRAG\n"
      "DCL OUT[0], COLOR\n"
      "DCL SVIEW[2], 2D, FLOAT\n"
      "DCL ADDR[0]\n"
      "DCL TEMP[0]\n"
      "IMM[0] UINT32 {1, 0, 0, 0}\n"
      "  0: UARL ADDR[0].x, IMM[0].xxxx\n"
      "  1: SVIEWINFO TEMP[0], IMM[0].xxxx, SVIEW[ADDR[0].x+2]\n"
      "  2: MOV OUT[0], TEMP[0]\n"
      "  3: END\n");
   if (nir) {
      CHECK(count_tex_with_offset(nir, nir_texop_txs) == 1,
            "ps_indirect_resinfo: %u txs with a texture offset, want 1",
            count_tex_with_offset(nir, nir_texop_txs));
      CHECK(count_tex_with_offset(nir, nir_texop_query_levels) == 1,
            "ps_indirect_resinfo: %u query_levels with a texture offset, "
            "want 1", count_tex_with_offset(nir, nir_texop_query_levels));
      CHECK(BITSET_TEST(nir->info.textures_used, 2) &&
               BITSET_TEST(nir->info.textures_used, 127) &&
               !BITSET_TEST(nir->info.textures_used, 1),
            "ps_indirect_resinfo: textures_used must cover t2..t127 only");
      ralloc_free(nir);
   }

   /* 相对下标的 sampleinfo 与 samplepos 作用于多重采样视图：采样数查询带
    * 动态偏移。 */
   {
      static const char *const queries[] = {
         "SAMPLE_INFO TEMP[0], SVIEW[ADDR[0].x+0].xxxx, IMM[0].xxxx",
         "SAMPLE_POS TEMP[0], SVIEW[ADDR[0].x+0].xyzw, IMM[0].xxxx",
      };
      static const char *const names[] = {
         "ps_indirect_sampleinfo",
         "ps_indirect_samplepos",
      };
      for (unsigned k = 0; k < ARRAY_SIZE(queries); k++) {
         char text[512];

         snprintf(text, sizeof text,
                  "FRAG\n"
                  "DCL OUT[0], COLOR\n"
                  "DCL SVIEW[0], 2D_MSAA, FLOAT\n"
                  "DCL ADDR[0]\n"
                  "DCL TEMP[0]\n"
                  "IMM[0] UINT32 {1, 0, 0, 0}\n"
                  "  0: UARL ADDR[0].x, IMM[0].xxxx\n"
                  "  1: %s\n"
                  "  2: MOV OUT[0], TEMP[0]\n"
                  "  3: END\n", queries[k]);
         nir = ttn_expect_ok(names[k], text);
         if (!nir)
            continue;
         CHECK(count_tex_with_offset(nir, nir_texop_texture_samples) == 1,
               "%s: %u texture_samples with a texture offset, want 1",
               names[k], count_tex_with_offset(nir, nir_texop_texture_samples));
         ralloc_free(nir);
      }
   }

   nir = ttn_expect_ok("ps_indirect_sample",
      "FRAG\n"
      "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
      "DCL OUT[0], COLOR\n"
      "DCL SAMP[0]\n"
      "DCL SVIEW[0], 2D, FLOAT\n"
      "DCL ADDR[0]\n"
      "DCL TEMP[0]\n"
      "IMM[0] UINT32 {1, 0, 0, 0}\n"
      "  0: UARL ADDR[0].x, IMM[0].xxxx\n"
      "  1: SAMPLE TEMP[0], IN[0], SVIEW[ADDR[0].x+0], SAMP[ADDR[0].x+0]\n"
      "  2: MOV OUT[0], TEMP[0]\n"
      "  3: END\n");
   if (nir) {
      CHECK(BITSET_LAST_BIT(nir->info.textures_used) == 128,
            "ps_indirect_sample: textures_used ends at %u, want 128",
            (unsigned)BITSET_LAST_BIT(nir->info.textures_used));
      CHECK(BITSET_LAST_BIT(nir->info.samplers_used) == 16,
            "ps_indirect_sample: samplers_used ends at %u, want 16",
            (unsigned)BITSET_LAST_BIT(nir->info.samplers_used));
      ralloc_free(nir);
   }
}

/* 一分量系统值在非 x 分量上读：复制成四分量后 swizzle 不越界（NIR 校验）。 */
static void
test_system_values(void)
{
   nir_shader *nir;

   nir = ttn_expect_ok("ps_samplemask_yyyy",
      "FRAG\n"
      "DCL SV[0], SAMPLEMASK\n"
      "DCL SV[1], SAMPLEID\n"
      "DCL OUT[0], COLOR\n"
      "DCL TEMP[0]\n"
      "  0: MOV TEMP[0].x, SV[0].yyyy\n"
      "  1: MOV TEMP[0].y, SV[1].wwww\n"
      "  2: U2F OUT[0], TEMP[0]\n"
      "  3: END\n");
   if (nir)
      ralloc_free(nir);
}

static nir_intrinsic_instr *
first_barrier(nir_shader *nir)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic ==
                   nir_intrinsic_barrier)
               return nir_instr_as_intrinsic(instr);
         }
      }
   }
   return NULL;
}

/* MEMBAR：只有 THREAD_GROUP 带工作组执行范围；缓冲给 ssbo 与全局内存，图像给
 * nir_var_image，共享内存给 nir_var_mem_shared。每一位与 0 各输入一遍。 */
static void
test_membar(void)
{
   static const struct {
      unsigned flags;
      mesa_scope exec;
      nir_variable_mode modes;
   } cases[] = {
      {0, SCOPE_NONE, 0},
      {TGSI_MEMBAR_SHADER_BUFFER, SCOPE_NONE,
       nir_var_mem_ssbo | nir_var_mem_global},
      {TGSI_MEMBAR_ATOMIC_BUFFER, SCOPE_NONE,
       nir_var_mem_ssbo | nir_var_mem_global},
      {TGSI_MEMBAR_SHADER_IMAGE, SCOPE_NONE, nir_var_image},
      {TGSI_MEMBAR_SHARED, SCOPE_NONE, nir_var_mem_shared},
      {TGSI_MEMBAR_THREAD_GROUP, SCOPE_WORKGROUP, 0},
      {TGSI_MEMBAR_THREAD_GROUP | TGSI_MEMBAR_SHARED, SCOPE_WORKGROUP,
       nir_var_mem_shared},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      char text[512], name[32];
      nir_shader *nir;

      snprintf(name, sizeof(name), "cs_membar_0x%x", cases[i].flags);
      snprintf(text, sizeof(text),
               "COMP\n"
               "PROPERTY CS_FIXED_BLOCK_WIDTH 8\n"
               "PROPERTY CS_FIXED_BLOCK_HEIGHT 1\n"
               "PROPERTY CS_FIXED_BLOCK_DEPTH 1\n"
               "IMM[0] UINT32 {%u, 0, 0, 0}\n"
               "  0: MEMBAR IMM[0].xxxx\n"
               "  1: END\n", cases[i].flags);
      nir = ttn_expect_ok(name, text);
      if (!nir)
         continue;
      nir_intrinsic_instr *bar = first_barrier(nir);
      CHECK(bar != NULL, "%s: no barrier", name);
      if (bar) {
         CHECK(nir_intrinsic_execution_scope(bar) == cases[i].exec,
               "%s: execution scope %u, want %u", name,
               nir_intrinsic_execution_scope(bar), cases[i].exec);
         CHECK(nir_intrinsic_memory_modes(bar) == cases[i].modes,
               "%s: memory modes 0x%x, want 0x%x", name,
               nir_intrinsic_memory_modes(bar), cases[i].modes);
      }
      ralloc_free(nir);
   }
}

/* 输入校验：未声明的采样视图、采样器操作数不是采样器、TXQ 的相对下标采样器
 * 都回错并写取值；失败之后的一次成功翻译不再留着上一次的原因。 */
static void
test_validation(void)
{
   nir_shader *nir;

   ttn_expect_fail("ps_undeclared_sview",
      "FRAG\n"
      "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
      "DCL OUT[0], COLOR\n"
      "DCL SAMP[0]\n"
      "DCL SVIEW[0], 2D, FLOAT\n"
      "DCL TEMP[0]\n"
      "  0: SAMPLE TEMP[0], IN[0], SVIEW[5], SAMP[0]\n"
      "  1: MOV OUT[0], TEMP[0]\n"
      "  2: END\n",
      "SVIEW[5] is not declared (the highest declared index is 0)");

   ttn_expect_fail("ps_sample_without_sampler",
      "FRAG\n"
      "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
      "DCL OUT[0], COLOR\n"
      "DCL SVIEW[0], 2D, FLOAT\n"
      "DCL TEMP[0]\n"
      "  0: SAMPLE TEMP[0], IN[0], SVIEW[0], IN[0]\n"
      "  1: MOV OUT[0], TEMP[0]\n"
      "  2: END\n",
      "it must be a SAMP register");

   /* 旧式取数与 TXQ 的采样器号用作 c->samplers 的下标：操作数不是采样器时
    * 回错，不按别的文件的号取表。 */
   ttn_expect_fail("ps_tex_without_sampler",
      "FRAG\n"
      "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
      "DCL OUT[0], COLOR\n"
      "DCL TEMP[0]\n"
      "  0: TEX TEMP[0], IN[0], TEMP[0], 2D\n"
      "  1: MOV OUT[0], TEMP[0]\n"
      "  2: END\n",
      "instruction 0 (TEX): source 1 is a TEMP register (file 4), it must be "
      "a SAMP register");

   ttn_expect_fail("ps_txd_without_sampler",
      "FRAG\n"
      "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
      "DCL OUT[0], COLOR\n"
      "DCL SAMP[0]\n"
      "DCL TEMP[0]\n"
      "  0: TXD TEMP[0], IN[0], IN[0], IN[0], TEMP[0], 2D\n"
      "  1: MOV OUT[0], TEMP[0]\n"
      "  2: END\n",
      "instruction 0 (TXD): source 3 is a TEMP register");

   ttn_expect_fail("ps_txq_without_sampler",
      "FRAG\n"
      "DCL OUT[0], COLOR\n"
      "DCL TEMP[0]\n"
      "IMM[0] UINT32 {0, 0, 0, 0}\n"
      "  0: TXQ TEMP[0], IMM[0].xxxx, TEMP[0], 2D\n"
      "  1: MOV OUT[0], TEMP[0]\n"
      "  2: END\n",
      "instruction 0 (TXQ): source 1 is a TEMP register");

   ttn_expect_fail("ps_txq_indirect_sampler",
      "FRAG\n"
      "DCL OUT[0], COLOR\n"
      "DCL SAMP[0]\n"
      "DCL ADDR[0]\n"
      "DCL TEMP[0]\n"
      "IMM[0] UINT32 {0, 0, 0, 0}\n"
      "  0: UARL ADDR[0].x, IMM[0].xxxx\n"
      "  1: TXQ TEMP[0], IMM[0].xxxx, SAMP[ADDR[0].x+0], 2D\n"
      "  2: MOV OUT[0], TEMP[0]\n"
      "  3: END\n",
      "indirect sampler / resource index (TXQ on SAMP[0])");

   nir = ttn_expect_ok("ps_after_failure",
      "FRAG\n"
      "DCL OUT[0], COLOR\n"
      "IMM[0] FLT32 {    1.0000,     2.0000,     3.0000,     4.0000}\n"
      "  0: MOV OUT[0], IMM[0]\n"
      "  1: END\n");
   if (nir)
      ralloc_free(nir);
}

/* 动态控制点下标：外壳与域的输入控制点下标先夹到 load_patch_vertices_in - 1，
 * 再夹到数组长度减一。 */
static void
test_dynamic_control_points(void)
{
   static const char *const names[] = {"hs_dynamic_cp", "ds_dynamic_cp"};
   static const char *const texts[] = {
      "TESS_CTRL\n"
      "PROPERTY TCS_VERTICES_OUT 3\n"
      "DCL IN[][0], GENERIC[0]\n"
      "DCL OUT[0], GENERIC[0]\n"
      "DCL ADDR[0]\n"
      "IMM[0] UINT32 {1, 0, 0, 0}\n"
      "  0: UARL ADDR[0].x, IMM[0].xxxx\n"
      "  1: MOV OUT[0], IN[ADDR[0].x+1][0]\n"
      "  2: END\n",
      "TESS_EVAL\n"
      "PROPERTY TES_PRIM_MODE 4\n"
      "DCL IN[][0], GENERIC[0]\n"
      "DCL OUT[0], POSITION\n"
      "DCL ADDR[0]\n"
      "IMM[0] UINT32 {1, 0, 0, 0}\n"
      "  0: UARL ADDR[0].x, IMM[0].xxxx\n"
      "  1: MOV OUT[0], IN[ADDR[0].x+1][0]\n"
      "  2: END\n",
   };

   for (unsigned k = 0; k < ARRAY_SIZE(texts); k++) {
      nir_shader *nir = ttn_expect_ok(names[k], texts[k]);

      if (!nir)
         continue;
      CHECK(count_intrinsic(nir, nir_intrinsic_load_patch_vertices_in) == 1,
            "%s: %u load_patch_vertices_in, want 1", names[k],
            count_intrinsic(nir, nir_intrinsic_load_patch_vertices_in));
      CHECK(count_alu(nir, nir_op_umin) == 2,
            "%s: %u umin, want 2 (patch size and array length)", names[k],
            count_alu(nir, nir_op_umin));
      ralloc_free(nir);
   }
}

/* 声明一侧的回错：语义号越过 GENERIC 的 32 个槽、采样视图的返回类型不同、
 * FS_DEPTH_LAYOUT 越过枚举、顶点着色器输入越过 32 个属性。D3D11 的 32 个输入
 * 寄存器 IN[0]～IN[31] 都能翻译：location 为 VERT_ATTRIB_GENERIC0 加寄存器号，
 * driver_location 为寄存器号。 */
static void
test_declaration_errors(void)
{
   ttn_expect_fail("vs_generic_32",
      "VERT\n"
      "DCL IN[0]\n"
      "DCL OUT[0], POSITION\n"
      "DCL OUT[1], GENERIC[32]\n"
      "  0: MOV OUT[0], IN[0]\n"
      "  1: MOV OUT[1], IN[0]\n"
      "  2: END\n",
      "OUT[1..1] declared with semantic GENERIC[32..32]: GENERIC has 32 "
      "slots");

   /* tgsi_text 把最后一个返回类型之后的三个分量都设为第一个的类型，文本里
    * 写不出四个分量不同的声明；这里在令牌里把 y 分量设为 UINT。采样视图的
    * 声明是 declaration、range、sampler_view 三个令牌。 */
   {
      struct tgsi_token *tokens = ttn_tokens("ps_mixed_return_types",
         "FRAG\n"
         "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
         "DCL OUT[0], COLOR\n"
         "DCL SAMP[0]\n"
         "DCL SVIEW[0], 2D, FLOAT\n"
         "DCL TEMP[0]\n"
         "  0: SAMPLE TEMP[0], IN[0], SVIEW[0], SAMP[0]\n"
         "  1: MOV OUT[0], TEMP[0]\n"
         "  2: END\n");
      struct tgsi_parse_context parse;
      bool patched = false;

      if (tokens && tgsi_parse_init(&parse, tokens) == TGSI_PARSE_OK) {
         while (!patched && !tgsi_parse_end_of_tokens(&parse)) {
            const unsigned pos = parse.Position;

            tgsi_parse_token(&parse);
            if (parse.FullToken.Token.Type == TGSI_TOKEN_TYPE_DECLARATION &&
                parse.FullToken.FullDeclaration.Declaration.File ==
                   TGSI_FILE_SAMPLER_VIEW) {
               struct tgsi_declaration_sampler_view *sv =
                  (struct tgsi_declaration_sampler_view *)&tokens[pos + 2];
               if (sv->Resource == TGSI_TEXTURE_2D &&
                   sv->ReturnTypeY == TGSI_RETURN_TYPE_FLOAT) {
                  sv->ReturnTypeY = TGSI_RETURN_TYPE_UINT;
                  patched = true;
               }
            }
         }
         tgsi_parse_free(&parse);
      }
      CHECK(patched, "ps_mixed_return_types: sampler view token not found");
      if (patched) {
         nir_shader *nir = tgsi_to_nir_noscreen(tokens, g_opts);
         const char *why = tgsi_to_nir_last_error();

         CHECK(nir == NULL, "ps_mixed_return_types: tgsi_to_nir should "
               "refuse");
         CHECK(why && strstr(why, "SVIEW[0..0] declared with mixed return "
                                  "types 4/3/4/4"),
               "ps_mixed_return_types: reason \"%s\"", why ? why : "(null)");
         if (nir)
            ralloc_free(nir);
      }
      free(tokens);
   }

   ttn_expect_fail("ps_depth_layout_9",
      "FRAG\n"
      "PROPERTY FS_DEPTH_LAYOUT 9\n"
      "DCL OUT[0], COLOR\n"
      "IMM[0] FLT32 {    1.0000,     2.0000,     3.0000,     4.0000}\n"
      "  0: MOV OUT[0], IMM[0]\n"
      "  1: END\n",
      "invalid FS_DEPTH_LAYOUT property value 9");

   {
      static const unsigned regs[] = {16, 31};
      for (unsigned k = 0; k < ARRAY_SIZE(regs); k++) {
         const unsigned r = regs[k];
         char name[32], text[256];

         snprintf(name, sizeof name, "vs_input_%u", r);
         snprintf(text, sizeof text,
                  "VERT\n"
                  "DCL IN[%u]\n"
                  "DCL OUT[0], POSITION\n"
                  "  0: MOV OUT[0], IN[%u]\n"
                  "  1: END\n", r, r);
         nir_shader *nir = ttn_expect_ok(name, text);
         if (!nir)
            continue;
         nir_variable *in = NULL;
         nir_foreach_shader_in_variable(var, nir)
            in = var;
         CHECK(in && in->data.location == (int)(VERT_ATTRIB_GENERIC0 + r) &&
                  in->data.driver_location == r,
               "%s: input at location %d driver_location %u, want %u and %u",
               name, in ? in->data.location : -1,
               in ? in->data.driver_location : ~0u,
               (unsigned)(VERT_ATTRIB_GENERIC0 + r), r);
         CHECK(nir->info.inputs_read ==
                  BITFIELD64_BIT(VERT_ATTRIB_GENERIC0 + r),
               "%s: inputs_read 0x%llx", name,
               (unsigned long long)nir->info.inputs_read);
         ralloc_free(nir);
      }
   }

   ttn_expect_fail("vs_input_32",
      "VERT\n"
      "DCL IN[32]\n"
      "DCL OUT[0], POSITION\n"
      "  0: MOV OUT[0], IN[32]\n"
      "  1: END\n",
      "IN[32] is past the 32 vertex attributes");
}

/* 经屏翻译的路径（含收尾优化）：
 * - 系统值形式的位置按采样插值时置 uses_sample_shading、读 load_sample_pos，
 *   按像素中心插值时两者都没有；
 * - 域着色器早返回之后，每个输出只在出口存一次，不留在控制流里；
 * - tgsi_to_nir_reason 成功时把缓冲区写成空串，失败时写原因，超长截断。 */
static void
test_screen_paths(void)
{
   static const char ps_pos_sample[] =
      "FRAG\n"
      "DCL IN[0], POSITION, LINEAR, SAMPLE\n"
      "DCL OUT[0], COLOR\n"
      "  0: MOV OUT[0], IN[0]\n"
      "  1: END\n";
   static const char ps_pos_center[] =
      "FRAG\n"
      "DCL IN[0], POSITION, LINEAR\n"
      "DCL OUT[0], COLOR\n"
      "  0: MOV OUT[0], IN[0]\n"
      "  1: END\n";
   static const char ds_early_return[] =
      "TESS_EVAL\n"
      "PROPERTY TES_PRIM_MODE 4\n"
      "DCL SV[0], TESSCOORD\n"
      "DCL OUT[0], POSITION\n"
      "DCL OUT[1], GENERIC[0]\n"
      "IMM[0] FLT32 {    1.0000,     2.0000,     3.0000,     4.0000}\n"
      "  0: MOV OUT[0], IMM[0]\n"
      "  1: MOV OUT[1], SV[0]\n"
      "  2: IF SV[0].xxxx :0\n"
      "  3:   RET\n"
      "  4: ENDIF\n"
      "  5: MOV OUT[0], SV[0]\n"
      "  6: END\n";
   static const char ps_bad[] =
      "FRAG\n"
      "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
      "DCL OUT[0], COLOR\n"
      "DCL SAMP[0]\n"
      "DCL SVIEW[0], 2D, FLOAT\n"
      "DCL TEMP[0]\n"
      "  0: SAMPLE TEMP[0], IN[0], SVIEW[5], SAMP[0]\n"
      "  1: MOV OUT[0], TEMP[0]\n"
      "  2: END\n";
   char reason[256];
   nir_shader *nir;

   strcpy(reason, "stale");
   nir = ttn_screen_text("ps_pos_sample", ps_pos_sample, reason,
                         sizeof(reason));
   CHECK(nir != NULL, "ps_pos_sample: tgsi_to_nir failed: %s", reason);
   CHECK(reason[0] == '\0', "ps_pos_sample: success left \"%s\" in the buffer",
         reason);
   if (nir) {
      CHECK(nir->info.fs.uses_sample_shading,
            "ps_pos_sample: uses_sample_shading is not set");
      CHECK(count_intrinsic(nir, nir_intrinsic_load_sample_pos) >= 1,
            "ps_pos_sample: no load_sample_pos");
      ralloc_free(nir);
   }

   nir = ttn_screen_text("ps_pos_center", ps_pos_center, reason,
                         sizeof(reason));
   CHECK(nir != NULL, "ps_pos_center: tgsi_to_nir failed: %s", reason);
   if (nir) {
      CHECK(!nir->info.fs.uses_sample_shading,
            "ps_pos_center: uses_sample_shading is set");
      CHECK(count_intrinsic(nir, nir_intrinsic_load_sample_pos) == 0,
            "ps_pos_center: %u load_sample_pos, want 0",
            count_intrinsic(nir, nir_intrinsic_load_sample_pos));
      ralloc_free(nir);
   }

   nir = ttn_screen_text("ds_early_return", ds_early_return, reason,
                         sizeof(reason));
   CHECK(nir != NULL, "ds_early_return: tgsi_to_nir failed: %s", reason);
   if (nir) {
      nir_function_impl *impl = nir_shader_get_entrypoint(nir);
      unsigned stores = 0, nested = 0;

      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_deref ||
                !nir_deref_mode_is(nir_src_as_deref(intr->src[0]),
                                   nir_var_shader_out))
               continue;
            stores++;
            if (block->cf_node.parent != &impl->cf_node)
               nested++;
         }
      }
      CHECK(stores == 2 && nested == 0,
            "ds_early_return: %u output stores (%u inside control flow), "
            "want 2 (0)", stores, nested);
      ralloc_free(nir);
   }

   nir = ttn_screen_text("ps_bad_reason", ps_bad, reason, sizeof(reason));
   CHECK(nir == NULL, "ps_bad_reason: tgsi_to_nir should refuse");
   CHECK(strstr(reason, "SVIEW[5] is not declared") != NULL,
         "ps_bad_reason: buffer holds \"%s\"", reason);
   if (nir)
      ralloc_free(nir);

   char small[16];
   nir = ttn_screen_text("ps_bad_truncated", ps_bad, small, sizeof(small));
   CHECK(nir == NULL, "ps_bad_truncated: tgsi_to_nir should refuse");
   CHECK(strlen(small) == sizeof(small) - 1 && tgsi_to_nir_last_error() &&
            strncmp(small, tgsi_to_nir_last_error(), sizeof(small) - 1) == 0,
         "ps_bad_truncated: buffer holds \"%s\", want the first %u bytes of "
         "\"%s\"", small, (unsigned)sizeof(small) - 1,
         tgsi_to_nir_last_error() ? tgsi_to_nir_last_error() : "(null)");
   if (nir)
      ralloc_free(nir);
}

int
main(void)
{
   /* NIR 的变量类型走 glsl 类型单例，独立程序先建再还。 */
   glsl_type_singleton_init_or_ref();

   const nir_shader_compiler_options *opts =
      pan_get_nir_shader_compiler_options(10);
   CHECK(opts != NULL, "no compiler options for Valhall v10");
   g_opts = opts;
   init_screen();

   test_output_writes();
   test_control_points();
   test_dynamic_control_points();
   test_resources();
   test_system_values();
   test_membar();
   test_validation();
   test_declaration_errors();
   test_screen_paths();

   /* 裁剪与剔除距离的个数属性：NUM_CULLDIST_ENABLED 若落进"不支持的 TGSI
    * 属性"，带这条属性的顶点与几何着色器无法创建。只带属性的合成语料核对
    * 个数写进了 shader_info：clip-only、cull-only、1+2（开发板实测收到的
    * 组合）与跨两个寄存器的 4+4。 */
   {
      static const char *const clip_cull_cases[] = {
         "VERT\n"
         "PROPERTY NUM_CLIPDIST_ENABLED 3\n"
         "DCL OUT[0], POSITION\n"
         "DCL TEMP[0], LOCAL\n"
         "  0: MOV OUT[0], TEMP[0]\n"
         "  1: END\n",
         "VERT\n"
         "PROPERTY NUM_CLIPDIST_ENABLED 0\n"
         "PROPERTY NUM_CULLDIST_ENABLED 2\n"
         "DCL OUT[0], POSITION\n"
         "DCL TEMP[0], LOCAL\n"
         "  0: MOV OUT[0], TEMP[0]\n"
         "  1: END\n",
         "VERT\n"
         "PROPERTY NUM_CLIPDIST_ENABLED 1\n"
         "PROPERTY NUM_CULLDIST_ENABLED 2\n"
         "DCL OUT[0], POSITION\n"
         "DCL TEMP[0], LOCAL\n"
         "  0: MOV OUT[0], TEMP[0]\n"
         "  1: END\n",
         "VERT\n"
         "PROPERTY NUM_CLIPDIST_ENABLED 4\n"
         "PROPERTY NUM_CULLDIST_ENABLED 4\n"
         "DCL OUT[0], POSITION\n"
         "DCL TEMP[0], LOCAL\n"
         "  0: MOV OUT[0], TEMP[0]\n"
         "  1: END\n",
      };
      static const unsigned want_clip[] = {3, 0, 1, 4};
      static const unsigned want_cull[] = {0, 2, 2, 4};

      for (unsigned c = 0; c < ARRAY_SIZE(clip_cull_cases); c++) {
         struct tgsi_token *tokens = malloc(4096 * sizeof(*tokens));
         nir_shader *nir;

         CHECK(tokens != NULL, "clip/cull case %u: out of memory", c);
         if (!tokens)
            break;
         CHECK(tgsi_text_translate(clip_cull_cases[c], tokens, 4096),
               "clip/cull case %u: tgsi_text_translate rejected the text", c);
         nir = tgsi_to_nir_noscreen(tokens, opts);
         if (!nir) {
            CHECK(false, "clip/cull case %u: tgsi_to_nir failed: %s", c,
                  tgsi_to_nir_last_error());
            free(tokens);
            continue;
         }
         CHECK(nir->info.clip_distance_array_size == want_clip[c] &&
                  nir->info.cull_distance_array_size == want_cull[c],
               "clip/cull case %u: counts %u/%u, want %u/%u", c,
               nir->info.clip_distance_array_size,
               nir->info.cull_distance_array_size, want_clip[c], want_cull[c]);
         ralloc_free(nir);
         free(tokens);
      }
   }

   const unsigned max_tokens = 4096;
   const char *cases[] = {g_board_tgsi, g_array_txd_tgsi,
                          g_array_tex_offset_tgsi};
   const unsigned expected_tex[] = {11, 1, 1};
   const unsigned expected_txd[] = {9, 1, 0};
   const unsigned expected_offset[] = {0, 0, 1};

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      struct tgsi_token *tokens = malloc(max_tokens * sizeof(*tokens));
      CHECK(tokens != NULL, "case %u: out of memory for %u tokens", c,
            max_tokens);
      if (!tokens)
         break;

      CHECK(tgsi_text_translate(cases[c], tokens, max_tokens),
            "case %u: tgsi_text_translate rejected the text", c);

      nir_shader *nir = tgsi_to_nir_noscreen(tokens, opts);
      if (!nir) {
         CHECK(false, "case %u: tgsi_to_nir_noscreen failed: %s", c,
               tgsi_to_nir_last_error());
         free(tokens);
         continue;
      }

      nir_validate_shader(nir, "tgsi_to_nir test");

      unsigned tex_count = 0, txd_count = 0, offset_count = 0;
      nir_foreach_function_impl(impl, nir) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type != nir_instr_type_tex)
                  continue;
               nir_tex_instr *tex = nir_instr_as_tex(instr);
               ++tex_count;
               /* 偏移口径：只看是否数组纹理（此处与梯度口径同值），见
                * ttn_tex_coord_like_size 的 offset 调用点。任何取数都可能带
                * 偏移，扫描放在 TXD 分支之前。 */
               const unsigned want_offset =
                  tex->coord_components - (tex->is_array ? 1u : 0u);
               for (unsigned i = 0; i < tex->num_srcs; i++) {
                  if (tex->src[i].src_type != nir_tex_src_offset)
                     continue;
                  ++offset_count;
                  CHECK(tex->src[i].src.ssa->num_components == want_offset,
                        "case %u: texture offset has %u components, want %u",
                        c, tex->src[i].src.ssa->num_components, want_offset);
               }
               if (tex->op != nir_texop_txd)
                  continue;
               ++txd_count;
               /* 坐标族长度：非数组与坐标等长，数组少一层（梯度的口径，
                * 见 ttn_tex_coord_like_size）。 */
               const unsigned want_ddxy =
                  tex->coord_components - (tex->is_array ? 1u : 0u);
               bool saw_ddx = false, saw_ddy = false;
               for (unsigned i = 0; i < tex->num_srcs; i++) {
                  if (tex->src[i].src_type == nir_tex_src_ddx) {
                     saw_ddx = true;
                     CHECK(tex->src[i].src.ssa->num_components == want_ddxy,
                           "case %u: TXD ddx has %u components, want %u", c,
                           tex->src[i].src.ssa->num_components, want_ddxy);
                  }
                  if (tex->src[i].src_type == nir_tex_src_ddy) {
                     saw_ddy = true;
                     CHECK(tex->src[i].src.ssa->num_components == want_ddxy,
                           "case %u: TXD ddy has %u components, want %u", c,
                           tex->src[i].src.ssa->num_components, want_ddxy);
                  }
               }
               CHECK(saw_ddx && saw_ddy,
                     "case %u: TXD is missing ddx/ddy sources", c);
            }
         }
      }
      CHECK(tex_count == expected_tex[c],
            "case %u: translated %u texture fetches, want %u", c, tex_count,
            expected_tex[c]);
      CHECK(txd_count == expected_txd[c],
            "case %u: translated %u TXD fetches, want %u", c, txd_count,
            expected_txd[c]);
      CHECK(offset_count == expected_offset[c],
            "case %u: translated %u texture offsets, want %u", c,
            offset_count, expected_offset[c]);

      ralloc_free(nir);
      free(tokens);
   }

   glsl_type_singleton_decref();

   printf("tgsi_to_nir_txd_test: %s (%u check(s) failed)\n",
          g_failures ? "FAIL" : "all passed", g_failures);
   return g_failures ? 1 : 0;
}
