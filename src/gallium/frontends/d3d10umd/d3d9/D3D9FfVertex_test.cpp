/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9FfVertex_test.cpp --
 *    D3D9FfVertex.h（没有顶点着色器、声明带 POSITIONT 时的固定功能顶点处理
 *    规则）的单测。输入按开发板实测的取值（"单测要使用
 *    真实输入"）：
 *      - 声明：TrackMania 逐调用跟踪的 CreateVertexShaderDecl（count=4）：
 *          elem[0] stream=0 offset=0  type=3 (FLOAT4)   usage=9  (POSITIONT) 0
 *          elem[1] stream=0 offset=16 type=4 (D3DCOLOR) usage=10 (COLOR)     0
 *          elem[2] stream=0 offset=20 type=1 (FLOAT2)   usage=5  (TEXCOORD)  0
 *          elem[3] stream=0 offset=28 type=1 (FLOAT2)   usage=5  (TEXCOORD)  1
 *。
 *      - 像素着色器：同一游戏缺省日志里的 `$FF` 识别行（
 *        -t24/d9/umd-logs-c/t48-trackmania/d3d10umd-4676.log）：
 *        hash=0x8a6fea6a version=2.0 ps tokens=17，前 16 个令牌按原样写，第 17 个
 *        是 END（0x0000ffff），哈希与日志一致证明令牌流还原无误。
 *      - 绘制：同一日志的跳过行 `primitive=4 vertices=6 indexed=0
 *        vs=00000000 ps=1059F4C0 decl=10588288`——没有顶点着色器、像素着色器
 *        已翻译。
 *    只含两个纯头，不链接 gallium（注册见 src/gallium/frontends/d3d10umd/hosttest/meson.build）。
 * 文档：D9-DEV-FF
 */
#include "D3D9FfVertex.h"
#include "D3D9ShaderScan.h"

#include <stdio.h>

static int failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++failures; \
      } \
   } while (0)

using namespace d3d10umd_d9ffvtx;

int
main(void)
{
   /* 开发板实测的声明，加 D3DDECL_END 结尾元素与结尾之后的一项垃圾值（结尾
    * 之后的内容不得参与判定）。 */
   static const DeclElement board_decl[] = {
      { 0, 0, 3, 0, 9, 0 },
      { 0, 16, 4, 0, 10, 0 },
      { 0, 20, 1, 0, 5, 0 },
      { 0, 28, 1, 0, 5, 1 },
      { 0xff, 0, 17, 0, 0, 0 },
      { 0, 36, 4, 0, 10, 1 },
   };
   const unsigned board_count = sizeof(board_decl) / sizeof(board_decl[0]);

   CHECK(sizeof(DeclElement) == 8u);
   CHECK(DeclHasUsage(board_decl, board_count, DECLUSAGE_POSITIONT, 0));
   CHECK(DeclHasUsage(board_decl, board_count, DECLUSAGE_COLOR, 0));
   CHECK(DeclHasUsage(board_decl, board_count, DECLUSAGE_TEXCOORD, 0));
   CHECK(DeclHasUsage(board_decl, board_count, DECLUSAGE_TEXCOORD, 1));
   /* COLOR1 只出现在结尾元素之后，不算。 */
   CHECK(!DeclHasUsage(board_decl, board_count, DECLUSAGE_COLOR, 1));
   CHECK(!DeclHasUsage(board_decl, board_count, DECLUSAGE_POSITIONT, 1));
   CHECK(!DeclHasUsage(NULL, 4, DECLUSAGE_POSITIONT, 0));

   /* 开发板实测的 `$FF` 像素着色器：ps_2_0，mov_sat_pp r0, v0；
    * mov_pp r1, r0；mov_pp oC0, r1——只读 v0（漫反射）。 */
   static const uint32_t board_ps[] = {
      0xffff0200u, 0x0002fffeu, 0x54584554u, 0x00464624u,
      0x0200001fu, 0x80000000u, 0x900f0000u, 0x02000001u,
      0x803f0000u, 0x90e40000u, 0x02000001u, 0x802f0001u,
      0x80e40000u, 0x02000001u, 0x802f0800u, 0x80e40001u,
      0x0000ffffu,
   };
   const size_t ps_count = sizeof(board_ps) / sizeof(board_ps[0]);
   CHECK(ps_count == 17u);
   CHECK(d3d10umd_d9shader::HashShaderTokens(board_ps, ps_count) ==
         0x8a6fea6au);
   CHECK(d3d10umd_d9shader::IsRuntimeFixedFunctionComment(board_ps, ps_count));
   d3d10umd_d9shader::ShaderVersion ver = { 0, 0, 0 };
   CHECK(d3d10umd_d9shader::ParseShaderVersion(board_ps, ps_count, &ver));
   CHECK(ver.kind == d3d10umd_d9shader::SHADER_PIXEL && ver.major == 2);

   /* 规则 1：开发板实测的那一笔绘制要生成顶点阶段（改前在这里被跳过）。 */
   const bool board_position_t =
      DeclHasUsage(board_decl, board_count, DECLUSAGE_POSITIONT, 0);
   CHECK(RuntimePsNeedsPositionTVs(false, true,
         d3d10umd_d9shader::IsRuntimeFixedFunctionComment(board_ps, ps_count),
         board_position_t));
   /* 四个条件逐个去掉。 */
   CHECK(!RuntimePsNeedsPositionTVs(true, true, true, true));
   CHECK(!RuntimePsNeedsPositionTVs(false, false, true, true));
   CHECK(!RuntimePsNeedsPositionTVs(false, true, false, true));
   CHECK(!RuntimePsNeedsPositionTVs(false, true, true, false));
   /* 声明不带 POSITIONT（未变换顶点，运行时会另交 `$FF` 顶点着色器）。 */
   static const DeclElement xyz_decl[] = {
      { 0, 0, 2, 0, 0, 0 },
      { 0, 12, 4, 0, 10, 0 },
      { 0xff, 0, 17, 0, 0, 0 },
   };
   CHECK(!DeclHasUsage(xyz_decl, 3, DECLUSAGE_POSITIONT, 0));

   /* 规则 2：开发板实测的声明带 COLOR0，漫反射照声明取；去掉 COLOR0
    * （D3DFVF_XYZRHW | D3DFVF_TEX1 一类）时漫反射取白色。 */
   CHECK(MissingInputFor(DECLUSAGE_COLOR, 0) == MISSING_ONE);
   CHECK(MissingInputFor(DECLUSAGE_COLOR, 1) == MISSING_ZERO);
   CHECK(MissingInputFor(DECLUSAGE_TEXCOORD, 0) == MISSING_ZERO);
   CHECK(MissingInputFor(DECLUSAGE_POSITIONT, 0) == MISSING_ZERO);
   static const DeclElement rhw_tex_decl[] = {
      { 0, 0, 3, 0, 9, 0 },
      { 0, 16, 1, 0, 5, 0 },
      { 0xff, 0, 17, 0, 0, 0 },
   };
   CHECK(!DeclHasUsage(rhw_tex_decl, 3, DECLUSAGE_COLOR, 0));

   /* 规则 3：顶点雾。D3DFOG_NONE 0、EXP 1、EXP2 2、LINEAR 3
    * [SDK: shared/d3d9types.h 的 D3DFOG_*]；雾表模式只看低 2 位。 */
   CHECK(VertexFogFromSpecular(true, 0u, 2u));
   CHECK(VertexFogFromSpecular(true, 0u, 1u));
   CHECK(!VertexFogFromSpecular(false, 0u, 2u));
   CHECK(!VertexFogFromSpecular(true, 1u, 2u));
   CHECK(!VertexFogFromSpecular(true, 3u, 2u));
   CHECK(!VertexFogFromSpecular(true, 0u, 3u));
   CHECK(VertexFogFromSpecular(true, 0x7ffffffcu, 2u));
   /* 渲染状态的"未定"取值：D3DFOG_FORCE_DWORD（0x7fffffff）的低 2 位是 3，
    * 按 LINEAR 处理、不由顶点给雾。 */
   CHECK(!VertexFogFromSpecular(true, 0x7fffffffu, 2u));

   if (failures) {
      fprintf(stderr, "FAIL %d check(s)\n", failures);
      return 1;
   }
   printf("D3D9FfVertex_test: ok\n");
   return 0;
}
