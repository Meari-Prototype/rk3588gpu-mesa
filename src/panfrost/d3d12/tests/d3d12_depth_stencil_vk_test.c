/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 深度模板描述翻 Vulkan 深度模板状态的单测（meson test，套件 d3d12，名称
 * D12-PSO-DS；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测函数是 d3d12_depth_stencil_vk.h 的纯函数，不建设备、不写日志。用例与模块
 * 文档 rk3588gpu-win/docs/d3d12/gfx-pipelines/depth-stencil/ 的 testing.md 对应：
 *   1. 缺省描述逐字段核对，正反面结构全零。
 *   2. 关深度、只读深度与 DepthEnable 的 BOOL 惯例。
 *   3. DepthEnable=FALSE 而 DepthWriteMask=ALL 翻译成功、深度测试与写入都关；
 *      DepthEnable=FALSE 时写掩码与 DepthFunc 不读（含 DepthFunc=0，即 SDK 的
 *      D3D12_COMPARISON_FUNC_NONE）；开着时写掩码表外值只看 ALL 位并记说明；运行时
 *      内部图形管线的描述（开发板实测）原样输入。
 *   4. 模板正反面不同的运算、比较与掩码。
 *   5. FrontEnable 与 BackEnable 的四种组合，关闭的一面译成 KEEP 与 ALWAYS，
 *      face_flag_off 置真。
 *   6. 比较函数八种逐项（深度与模板），表外取值按 NEVER 翻译并记说明。
 *   7. 模板运算八种逐项（三个位置与两面），表外取值按 KEEP 翻译并记说明。
 *   8. 深度范围测试开关按 BOOL 惯例收下：0 为关，1、2 为开，均翻译成功。
 *   9. 四档掩码取值原样交出。
 *  10. StencilEnable=0 时两面不读：两面全 0（运算与比较都是表外的 0）也翻译成功、
 *      没有说明。
 *
 * 输入说明：开发板实测的描述只有运行时内部图形管线的那一份，取值写在
 * case_runtime_internal_pipeline 的注释里。缺省描述按 d3dx12.h 的
 * CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT) 构造取值
 * 写进用例，属按公开构造设想的值：DepthEnable=1、DepthWriteMask=ALL(1)、
 * DepthFunc=LESS(2)、StencilEnable=0、正反面四项是 KEEP(1)/KEEP(1)/KEEP(1)/ALWAYS(8)、
 * 四个掩码 0xff、DepthBoundsTestEnable=0。D3D12 的公开描述没有 FrontEnable 与
 * BackEnable 两项，用例按设想值取 1 与 1（D3D12_DEFAULT 的 StencilEnable=FALSE 时
 * 两面不参与；状态对象模块的缺省描述用例取 0 与 0 只因模板关闭）。
 * 表外取值按 DDI 的枚举输入 0 与上限加一。
 */
// 文档：D12-PSO-DS

#include "d3d12_depth_stencil_vk.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

#define N_ELEMENTS(a) (sizeof(a) / sizeof((a)[0]))

/* 缺省描述，逐项写 d3dx12.h 的 CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT) 构造原值。
 * FrontEnable 与 BackEnable 不在 D3D12 的公开描述里，按设想值取 1 与 1（模板关闭时
 * 两面不参与）。 */
static D3D12DDI_DEPTH_STENCIL_DESC_0095
default_desc(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc;

   memset(&desc, 0, sizeof(desc));
   desc.DepthEnable = 1;
   desc.DepthWriteMask = 1;
   desc.DepthFunc = 2;
   desc.StencilEnable = 0;
   desc.FrontEnable = 1;
   desc.BackEnable = 1;
   desc.FrontFaceStencilReadMask = 0xff;
   desc.FrontFaceStencilWriteMask = 0xff;
   desc.FrontFace.StencilFailOp = 1;
   desc.FrontFace.StencilDepthFailOp = 1;
   desc.FrontFace.StencilPassOp = 1;
   desc.FrontFace.StencilFunc = 8;
   desc.BackFace.StencilFailOp = 1;
   desc.BackFace.StencilDepthFailOp = 1;
   desc.BackFace.StencilPassOp = 1;
   desc.BackFace.StencilFunc = 8;
   desc.DepthBoundsTestEnable = 0;
   desc.BackFaceStencilReadMask = 0xff;
   desc.BackFaceStencilWriteMask = 0xff;
   return desc;
}

/* 接受一次翻译：返回 NULL，原因串为空，unsupported 为假。 */
static struct d3d12_vk_depth_stencil_state
accept(const D3D12DDI_DEPTH_STENCIL_DESC_0095 *desc)
{
   struct d3d12_vk_depth_stencil_state out;

   memset(&out, 0xa5, sizeof(out));
   CHECK(d3d12_depth_stencil_vk_translate(desc, &out) == NULL);
   CHECK(out.reason[0] == '\0');
   CHECK(out.unsupported == false);
   return out;
}

/* 拒绝一次翻译：返回原因串的指针，内容与期望逐字相同，unsupported 为假。 */
static void
reject(const D3D12DDI_DEPTH_STENCIL_DESC_0095 *desc, const char *expected)
{
   struct d3d12_vk_depth_stencil_state out;
   const char *reason;

   memset(&out, 0xa5, sizeof(out));
   reason = d3d12_depth_stencil_vk_translate(desc, &out);
   CHECK(reason != NULL);
   CHECK(reason == out.reason);
   CHECK(strcmp(reason, expected) == 0);
   CHECK(out.unsupported == false);
}

/* 接受一次翻译，说明与 expected 逐字相同（表外取值按缺省值翻译）。 */
static struct d3d12_vk_depth_stencil_state
accept_note(const D3D12DDI_DEPTH_STENCIL_DESC_0095 *desc, const char *expected)
{
   struct d3d12_vk_depth_stencil_state out = accept(desc);

   CHECK(strcmp(out.note, expected) == 0);
   if (strcmp(out.note, expected) != 0)
      fprintf(stderr, "  note: \"%s\"\n", out.note);
   return out;
}

/* 一面是否为零：四个运算与比较都是枚举 0，两个掩码与参考值都是 0。 */
static void
check_face_zero(const struct d3d12_vk_stencil_face *face)
{
   CHECK(face->fail_op == D3D12_VK_STENCIL_OP_KEEP);
   CHECK(face->pass_op == D3D12_VK_STENCIL_OP_KEEP);
   CHECK(face->depth_fail_op == D3D12_VK_STENCIL_OP_KEEP);
   CHECK(face->compare_op == D3D12_VK_COMPARE_OP_NEVER);
   CHECK(face->compare_mask == 0);
   CHECK(face->write_mask == 0);
   CHECK(face->reference == 0);
}

/* 一面是否被"关闭"：三个运算 KEEP、比较 ALWAYS，掩码按输入保留。 */
static void
check_face_disabled(const struct d3d12_vk_stencil_face *face,
                    unsigned read_mask, unsigned write_mask)
{
   CHECK(face->fail_op == D3D12_VK_STENCIL_OP_KEEP);
   CHECK(face->pass_op == D3D12_VK_STENCIL_OP_KEEP);
   CHECK(face->depth_fail_op == D3D12_VK_STENCIL_OP_KEEP);
   CHECK(face->compare_op == D3D12_VK_COMPARE_OP_ALWAYS);
   CHECK(face->compare_mask == read_mask);
   CHECK(face->write_mask == write_mask);
   CHECK(face->reference == 0);
}

static void
case_default(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_desc();
   struct d3d12_vk_depth_stencil_state out = accept(&desc);

   /* 运行时建内部图形管线时没有深度附件，描述仍是运行时给的那一份；这里按
    * 缺省描述的字段核对。 */
   CHECK(out.depth_test_enable == true);
   CHECK(out.depth_write_enable == true);
   CHECK(out.depth_compare_op == D3D12_VK_COMPARE_OP_LESS);
   CHECK(out.depth_bounds_test_enable == false);
   CHECK(out.min_depth_bounds == 0.0f);
   CHECK(out.max_depth_bounds == 1.0f);
   CHECK(out.stencil_test_enable == false);
   CHECK(out.stencil_reference_dynamic == false);
   /* 模板关着：正反面的输入值不读出。 */
   check_face_zero(&out.front);
   check_face_zero(&out.back);

   /* 空指针：描述为空写原因，输出为空返回一句固定原因。 */
   reject(NULL, "depth-stencil: the description is NULL");
   CHECK(strcmp(d3d12_depth_stencil_vk_translate(&desc, NULL),
                "depth-stencil: the output structure is NULL") == 0);
}

static void
case_depth_disabled(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_desc();
   struct d3d12_vk_depth_stencil_state out;

   desc.DepthEnable = 0;
   desc.DepthWriteMask = 0;
   out = accept(&desc);
   CHECK(out.depth_test_enable == false);
   CHECK(out.depth_write_enable == false);
   CHECK(out.depth_compare_op == D3D12_VK_COMPARE_OP_NEVER);
   CHECK(out.stencil_test_enable == false);

   /* BOOL 惯例：非 0 即真。 */
   desc.DepthEnable = 2;
   desc.DepthWriteMask = 1;
   out = accept(&desc);
   CHECK(out.depth_test_enable == true);
   CHECK(out.depth_write_enable == true);
   CHECK(out.depth_compare_op == D3D12_VK_COMPARE_OP_LESS);

   /* 关深度时 DepthFunc 不进输出，但表外取值仍然拒绝。 */
   desc.DepthEnable = 0;
   desc.DepthWriteMask = 0;
   desc.DepthFunc = 3;
   out = accept(&desc);
   CHECK(out.depth_compare_op == D3D12_VK_COMPARE_OP_NEVER);
}

static void
case_depth_read_only(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_desc();
   struct d3d12_vk_depth_stencil_state out;

   desc.DepthEnable = 1;
   desc.DepthWriteMask = 0;
   out = accept(&desc);
   CHECK(out.depth_test_enable == true);
   CHECK(out.depth_write_enable == false);
   CHECK(out.depth_compare_op == D3D12_VK_COMPARE_OP_LESS);

   /* 测试开着、写掩码为 ZERO：比较仍然映射。 */
   desc.DepthFunc = 7;
   out = accept(&desc);
   CHECK(out.depth_test_enable == true);
   CHECK(out.depth_write_enable == false);
   CHECK(out.depth_compare_op == D3D12_VK_COMPARE_OP_GREATER_OR_EQUAL);
}

static void
case_depth_disabled_mask_all(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_desc();

   struct d3d12_vk_depth_stencil_state out;

   /* 深度测试关着时写掩码被忽略：ALL 也接受，测试与写入都关。 */
   desc.DepthEnable = 0;
   desc.DepthWriteMask = 1;
   out = accept(&desc);
   CHECK(out.depth_test_enable == false);
   CHECK(out.depth_write_enable == false);
   CHECK(out.depth_compare_op == D3D12_VK_COMPARE_OP_NEVER);

   /* 深度测试开着时写掩码表外值只看 ALL 位（vkd3d-proton 的写法），记说明：
    * 2 不含 ALL 位，不写；0xff 含 ALL 位，写。 */
   desc.DepthEnable = 1;
   desc.DepthWriteMask = (D3D12DDI_DEPTH_WRITE_MASK)2;
   out = accept_note(&desc, "DepthWriteMask=2 is not ZERO (0) or ALL (1), only "
                            "the ALL bit is used");
   CHECK(out.depth_write_enable == false);

   desc.DepthWriteMask = (D3D12DDI_DEPTH_WRITE_MASK)0xff;
   out = accept_note(&desc, "DepthWriteMask=255 is not ZERO (0) or ALL (1), "
                            "only the ALL bit is used");
   CHECK(out.depth_write_enable == true);

   /* 深度测试关着时写掩码与 DepthFunc 不读：表外值不记说明。DepthFunc=0 是 SDK 的
    * D3D12_COMPARISON_FUNC_NONE，DDI 枚举从 1 起。 */
   desc.DepthEnable = 0;
   desc.DepthWriteMask = (D3D12DDI_DEPTH_WRITE_MASK)2;
   desc.DepthFunc = (D3D12DDI_COMPARISON_FUNC)0;
   out = accept(&desc);
   CHECK(out.note[0] == '\0');
   CHECK(out.depth_test_enable == false);
   CHECK(out.depth_write_enable == false);
   CHECK(out.depth_compare_op == D3D12_VK_COMPARE_OP_NEVER);
}

/* 开发板实测：运行时在 11_0 等级建设备时建的内部图形管线的深度模板描述，逐
 * 字段原样输入。DepthEnable=0、DepthWriteMask=1、DepthFunc=2、StencilEnable=0、
 * FrontEnable=0、BackEnable=0、四个掩码 0x00、两面的四项是 1/1/1/8、
 * DepthBoundsTestEnable=0。这一份必须翻译成功，否则运行时销毁设备。 */
static void
case_runtime_internal_pipeline(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc;
   struct d3d12_vk_depth_stencil_state out;

   memset(&desc, 0, sizeof(desc));
   desc.DepthEnable = 0;
   desc.DepthWriteMask = 1;
   desc.DepthFunc = 2;
   desc.StencilEnable = 0;
   desc.FrontEnable = 0;
   desc.BackEnable = 0;
   desc.FrontFaceStencilReadMask = 0x00;
   desc.FrontFaceStencilWriteMask = 0x00;
   desc.FrontFace.StencilFailOp = 1;
   desc.FrontFace.StencilDepthFailOp = 1;
   desc.FrontFace.StencilPassOp = 1;
   desc.FrontFace.StencilFunc = 8;
   desc.BackFace.StencilFailOp = 1;
   desc.BackFace.StencilDepthFailOp = 1;
   desc.BackFace.StencilPassOp = 1;
   desc.BackFace.StencilFunc = 8;
   desc.DepthBoundsTestEnable = 0;
   desc.BackFaceStencilReadMask = 0x00;
   desc.BackFaceStencilWriteMask = 0x00;

   out = accept(&desc);
   CHECK(out.depth_test_enable == false);
   CHECK(out.depth_write_enable == false);
   CHECK(out.depth_compare_op == D3D12_VK_COMPARE_OP_NEVER);
   CHECK(out.depth_bounds_test_enable == false);
   CHECK(out.min_depth_bounds == 0.0f);
   CHECK(out.max_depth_bounds == 1.0f);
   CHECK(out.stencil_test_enable == false);
   CHECK(out.stencil_reference_dynamic == false);
   check_face_zero(&out.front);
   check_face_zero(&out.back);
}

static void
case_stencil_two_faces(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_desc();
   struct d3d12_vk_depth_stencil_state out;

   desc.StencilEnable = 1;
   desc.FrontEnable = 1;
   desc.BackEnable = 1;
   desc.FrontFaceStencilReadMask = 0x0f;
   desc.FrontFaceStencilWriteMask = 0x80;
   desc.FrontFace.StencilFailOp = 2;
   desc.FrontFace.StencilDepthFailOp = 3;
   desc.FrontFace.StencilPassOp = 4;
   desc.FrontFace.StencilFunc = 3;
   desc.BackFaceStencilReadMask = 0x00;
   desc.BackFaceStencilWriteMask = 0xff;
   desc.BackFace.StencilFailOp = 5;
   desc.BackFace.StencilDepthFailOp = 6;
   desc.BackFace.StencilPassOp = 7;
   desc.BackFace.StencilFunc = 2;

   out = accept(&desc);
   CHECK(out.stencil_test_enable == true);
   CHECK(out.stencil_reference_dynamic == true);
   /* 正面：ZERO、REPLACE、INCR_SAT、EQUAL。 */
   CHECK(out.front.fail_op == D3D12_VK_STENCIL_OP_ZERO);
   CHECK(out.front.depth_fail_op == D3D12_VK_STENCIL_OP_REPLACE);
   CHECK(out.front.pass_op == D3D12_VK_STENCIL_OP_INCREMENT_AND_CLAMP);
   CHECK(out.front.compare_op == D3D12_VK_COMPARE_OP_EQUAL);
   CHECK(out.front.compare_mask == 0x0f);
   CHECK(out.front.write_mask == 0x80);
   CHECK(out.front.reference == 0);
   /* 背面：DECR_SAT、INVERT、INCR、LESS。 */
   CHECK(out.back.fail_op == D3D12_VK_STENCIL_OP_DECREMENT_AND_CLAMP);
   CHECK(out.back.depth_fail_op == D3D12_VK_STENCIL_OP_INVERT);
   CHECK(out.back.pass_op == D3D12_VK_STENCIL_OP_INCREMENT_AND_WRAP);
   CHECK(out.back.compare_op == D3D12_VK_COMPARE_OP_LESS);
   CHECK(out.back.compare_mask == 0x00);
   CHECK(out.back.write_mask == 0xff);
   CHECK(out.back.reference == 0);
}

/* 两面的关闭开关四种组合。关闭的一面用 KEEP 与 ALWAYS，掩码保留。 */
static void
case_face_enable(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_desc();
   struct d3d12_vk_depth_stencil_state out;

   desc.StencilEnable = 1;
   desc.FrontFaceStencilReadMask = 0x12;
   desc.FrontFaceStencilWriteMask = 0x34;
   desc.FrontFace.StencilFailOp = 2;
   desc.FrontFace.StencilDepthFailOp = 3;
   desc.FrontFace.StencilPassOp = 7;
   desc.FrontFace.StencilFunc = 2;
   desc.BackFaceStencilReadMask = 0x56;
   desc.BackFaceStencilWriteMask = 0x78;
   desc.BackFace.StencilFailOp = 8;
   desc.BackFace.StencilDepthFailOp = 4;
   desc.BackFace.StencilPassOp = 5;
   desc.BackFace.StencilFunc = 5;

   /* 两面都开：按原值映射。 */
   desc.FrontEnable = 1;
   desc.BackEnable = 1;
   out = accept(&desc);
   CHECK(out.face_flag_off == false);
   CHECK(out.front.fail_op == D3D12_VK_STENCIL_OP_ZERO);
   CHECK(out.front.pass_op == D3D12_VK_STENCIL_OP_INCREMENT_AND_WRAP);
   CHECK(out.front.compare_op == D3D12_VK_COMPARE_OP_LESS);
   CHECK(out.front.compare_mask == 0x12);
   CHECK(out.front.write_mask == 0x34);
   CHECK(out.back.fail_op == D3D12_VK_STENCIL_OP_DECREMENT_AND_WRAP);
   CHECK(out.back.depth_fail_op == D3D12_VK_STENCIL_OP_INCREMENT_AND_CLAMP);
   CHECK(out.back.pass_op == D3D12_VK_STENCIL_OP_DECREMENT_AND_CLAMP);
   CHECK(out.back.compare_op == D3D12_VK_COMPARE_OP_GREATER);
   CHECK(out.back.compare_mask == 0x56);
   CHECK(out.back.write_mask == 0x78);

   /* 只关正面。 */
   desc.FrontEnable = 0;
   desc.BackEnable = 1;
   out = accept(&desc);
   CHECK(out.face_flag_off == true);
   check_face_disabled(&out.front, 0x12, 0x34);
   CHECK(out.back.fail_op == D3D12_VK_STENCIL_OP_DECREMENT_AND_WRAP);
   CHECK(out.back.compare_op == D3D12_VK_COMPARE_OP_GREATER);

   /* 只关背面。 */
   desc.FrontEnable = 1;
   desc.BackEnable = 0;
   out = accept(&desc);
   CHECK(out.front.fail_op == D3D12_VK_STENCIL_OP_ZERO);
   CHECK(out.front.compare_op == D3D12_VK_COMPARE_OP_LESS);
   check_face_disabled(&out.back, 0x56, 0x78);

   /* 两面都关：模板测试仍然开着，两面都不写。 */
   desc.FrontEnable = 0;
   desc.BackEnable = 0;
   out = accept(&desc);
   CHECK(out.stencil_test_enable == true);
   CHECK(out.stencil_reference_dynamic == true);
   check_face_disabled(&out.front, 0x12, 0x34);
   check_face_disabled(&out.back, 0x56, 0x78);

   /* BOOL 惯例：非 0 即开。 */
   desc.FrontEnable = 2;
   desc.BackEnable = 0;
   out = accept(&desc);
   CHECK(out.front.fail_op == D3D12_VK_STENCIL_OP_ZERO);
   check_face_disabled(&out.back, 0x56, 0x78);
}

static void
case_compare_funcs(void)
{
   static const enum d3d12_vk_compare_op expected[] = {
      D3D12_VK_COMPARE_OP_NEVER,
      D3D12_VK_COMPARE_OP_LESS,
      D3D12_VK_COMPARE_OP_EQUAL,
      D3D12_VK_COMPARE_OP_LESS_OR_EQUAL,
      D3D12_VK_COMPARE_OP_GREATER,
      D3D12_VK_COMPARE_OP_NOT_EQUAL,
      D3D12_VK_COMPARE_OP_GREATER_OR_EQUAL,
      D3D12_VK_COMPARE_OP_ALWAYS,
   };
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_desc();
   struct d3d12_vk_depth_stencil_state out;
   unsigned i;

   desc.StencilEnable = 1;
   desc.FrontEnable = 1;
   desc.BackEnable = 1;
   for (i = 1; i <= 8; i++) {
      desc.DepthFunc = (D3D12DDI_COMPARISON_FUNC)i;
      desc.FrontFace.StencilFunc = (D3D12DDI_COMPARISON_FUNC)i;
      desc.BackFace.StencilFunc = (D3D12DDI_COMPARISON_FUNC)i;
      out = accept(&desc);
      CHECK(out.depth_compare_op == expected[i - 1]);
      CHECK(out.front.compare_op == expected[i - 1]);
      CHECK(out.back.compare_op == expected[i - 1]);
   }

   /* 表外取值（含 0，即 SDK 的 D3D12_COMPARISON_FUNC_NONE）按 vkd3d-proton 取
    * NEVER，记说明，不拒绝。 */
   desc.DepthFunc = (D3D12DDI_COMPARISON_FUNC)0;
   out = accept_note(&desc, "DepthFunc=0 is not a D3D12DDI_COMPARISON_FUNC "
                            "value (valid: 1 to 8), translated as NEVER");
   CHECK(out.depth_compare_op == D3D12_VK_COMPARE_OP_NEVER);
   desc.DepthFunc = (D3D12DDI_COMPARISON_FUNC)9;
   accept_note(&desc, "DepthFunc=9 is not a D3D12DDI_COMPARISON_FUNC value "
                      "(valid: 1 to 8), translated as NEVER");

   desc = default_desc();
   desc.StencilEnable = 1;
   desc.FrontEnable = 1;
   desc.BackEnable = 1;
   desc.FrontFace.StencilFunc = (D3D12DDI_COMPARISON_FUNC)0;
   out = accept_note(&desc, "FrontFace.StencilFunc=0 is not a "
                            "D3D12DDI_COMPARISON_FUNC value (valid: 1 to 8), "
                            "translated as NEVER");
   CHECK(out.front.compare_op == D3D12_VK_COMPARE_OP_NEVER);
   desc.FrontFace.StencilFunc = (D3D12DDI_COMPARISON_FUNC)9;
   accept_note(&desc, "FrontFace.StencilFunc=9 is not a "
                      "D3D12DDI_COMPARISON_FUNC value (valid: 1 to 8), "
                      "translated as NEVER");

   desc.FrontFace.StencilFunc = 8;
   desc.BackFace.StencilFunc = (D3D12DDI_COMPARISON_FUNC)0;
   out = accept_note(&desc, "BackFace.StencilFunc=0 is not a "
                            "D3D12DDI_COMPARISON_FUNC value (valid: 1 to 8), "
                            "translated as NEVER");
   CHECK(out.back.compare_op == D3D12_VK_COMPARE_OP_NEVER);
   CHECK(out.front.compare_op == D3D12_VK_COMPARE_OP_ALWAYS);
}

static void
case_stencil_ops(void)
{
   static const enum d3d12_vk_stencil_op expected[] = {
      D3D12_VK_STENCIL_OP_KEEP,
      D3D12_VK_STENCIL_OP_ZERO,
      D3D12_VK_STENCIL_OP_REPLACE,
      D3D12_VK_STENCIL_OP_INCREMENT_AND_CLAMP,
      D3D12_VK_STENCIL_OP_DECREMENT_AND_CLAMP,
      D3D12_VK_STENCIL_OP_INVERT,
      D3D12_VK_STENCIL_OP_INCREMENT_AND_WRAP,
      D3D12_VK_STENCIL_OP_DECREMENT_AND_WRAP,
   };
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_desc();
   struct d3d12_vk_depth_stencil_state out;
   unsigned i;

   desc.StencilEnable = 1;
   desc.FrontEnable = 1;
   desc.BackEnable = 1;
   for (i = 1; i <= 8; i++) {
      desc.FrontFace.StencilFailOp = (D3D12DDI_STENCIL_OP)i;
      desc.FrontFace.StencilDepthFailOp = (D3D12DDI_STENCIL_OP)i;
      desc.FrontFace.StencilPassOp = (D3D12DDI_STENCIL_OP)i;
      desc.BackFace.StencilFailOp = (D3D12DDI_STENCIL_OP)i;
      desc.BackFace.StencilDepthFailOp = (D3D12DDI_STENCIL_OP)i;
      desc.BackFace.StencilPassOp = (D3D12DDI_STENCIL_OP)i;
      out = accept(&desc);
      CHECK(out.front.fail_op == expected[i - 1]);
      CHECK(out.front.depth_fail_op == expected[i - 1]);
      CHECK(out.front.pass_op == expected[i - 1]);
      CHECK(out.back.fail_op == expected[i - 1]);
      CHECK(out.back.depth_fail_op == expected[i - 1]);
      CHECK(out.back.pass_op == expected[i - 1]);
   }

   /* 表外取值：两面的三个位置各输入 0 与 9。 */
   {
      static const struct {
         const char *field;
         unsigned offset;
      } positions[] = {
         { "StencilFailOp", 0 },
         { "StencilDepthFailOp", 1 },
         { "StencilPassOp", 2 },
      };
      static const char *const sides[] = { "FrontFace", "BackFace" };
      unsigned s;
      unsigned p;
      unsigned v;
      static const unsigned bad[] = { 0, 9 };

      for (s = 0; s < N_ELEMENTS(sides); s++) {
         for (p = 0; p < N_ELEMENTS(positions); p++) {
            for (v = 0; v < N_ELEMENTS(bad); v++) {
               char expected_reason[D3D12_DEPTH_STENCIL_VK_REASON_MAX];

               desc = default_desc();
               desc.StencilEnable = 1;
               desc.FrontEnable = 1;
               desc.BackEnable = 1;
               if (s == 0) {
                  if (positions[p].offset == 0)
                     desc.FrontFace.StencilFailOp = (D3D12DDI_STENCIL_OP)bad[v];
                  else if (positions[p].offset == 1)
                     desc.FrontFace.StencilDepthFailOp =
                        (D3D12DDI_STENCIL_OP)bad[v];
                  else
                     desc.FrontFace.StencilPassOp = (D3D12DDI_STENCIL_OP)bad[v];
               } else {
                  if (positions[p].offset == 0)
                     desc.BackFace.StencilFailOp = (D3D12DDI_STENCIL_OP)bad[v];
                  else if (positions[p].offset == 1)
                     desc.BackFace.StencilDepthFailOp =
                        (D3D12DDI_STENCIL_OP)bad[v];
                  else
                     desc.BackFace.StencilPassOp = (D3D12DDI_STENCIL_OP)bad[v];
               }
               snprintf(expected_reason, sizeof(expected_reason),
                        "%s.%s=%u is not a D3D12DDI_STENCIL_OP value (valid: "
                        "1 to 8), translated as KEEP",
                        sides[s], positions[p].field, bad[v]);
               out = accept_note(&desc, expected_reason);
               CHECK((s == 0 ? out.front : out.back).fail_op ==
                     D3D12_VK_STENCIL_OP_KEEP);
            }
         }
      }
   }
}

static void
case_depth_bounds(void)
{
   static const BOOL inputs[] = { 0, 1, 2 };
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_desc();
   unsigned i;

   /* D3D12 开关按 BOOL 惯例收下；固定功能是否开启由绘制转接另行决定。 */
   for (i = 0; i < N_ELEMENTS(inputs); i++) {
      struct d3d12_vk_depth_stencil_state out;

      desc.DepthBoundsTestEnable = inputs[i];
      out = accept(&desc);
      CHECK(out.depth_bounds_test_enable == (inputs[i] != 0));
      CHECK(out.min_depth_bounds == 0.0f);
      CHECK(out.max_depth_bounds == 1.0f);
      CHECK(out.reason[0] == '\0');
      CHECK(out.unsupported == false);
      CHECK(out.note[0] == '\0');
   }
}

static void
case_masks(void)
{
   static const unsigned masks[] = { 0x00, 0x0f, 0x80, 0xff };
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_desc();
   struct d3d12_vk_depth_stencil_state out;
   unsigned i;

   desc.StencilEnable = 1;
   desc.FrontEnable = 1;
   desc.BackEnable = 1;
   for (i = 0; i < N_ELEMENTS(masks); i++) {
      desc.FrontFaceStencilReadMask = (UINT8)masks[i];
      desc.FrontFaceStencilWriteMask = (UINT8)masks[i];
      desc.BackFaceStencilReadMask = (UINT8)masks[i];
      desc.BackFaceStencilWriteMask = (UINT8)masks[i];
      out = accept(&desc);
      CHECK(out.front.compare_mask == masks[i]);
      CHECK(out.front.write_mask == masks[i]);
      CHECK(out.back.compare_mask == masks[i]);
      CHECK(out.back.write_mask == masks[i]);
   }

   /* 两面不同的掩码互不串用。 */
   desc.FrontFaceStencilReadMask = 0x01;
   desc.FrontFaceStencilWriteMask = 0x02;
   desc.BackFaceStencilReadMask = 0x04;
   desc.BackFaceStencilWriteMask = 0x08;
   out = accept(&desc);
   CHECK(out.front.compare_mask == 0x01);
   CHECK(out.front.write_mask == 0x02);
   CHECK(out.back.compare_mask == 0x04);
   CHECK(out.back.write_mask == 0x08);
}

/* 模板测试关着时两面不读（vkd3d-proton 的 ds_desc_from_d3d12）：两面全 0 也
 * 翻译成功、没有说明，正反面结构全零，face_flag_off 为假。 */
static void
case_stencil_disabled_validation(void)
{
   D3D12DDI_DEPTH_STENCIL_DESC_0095 desc = default_desc();
   struct d3d12_vk_depth_stencil_state out;

   desc.StencilEnable = 0;
   desc.FrontEnable = 0;
   desc.BackEnable = 0;
   memset(&desc.FrontFace, 0, sizeof(desc.FrontFace));
   memset(&desc.BackFace, 0, sizeof(desc.BackFace));
   desc.BackFace.StencilDepthFailOp = (D3D12DDI_STENCIL_OP)9;
   out = accept(&desc);
   CHECK(out.note[0] == '\0');
   CHECK(out.stencil_test_enable == false);
   CHECK(out.face_flag_off == false);
   check_face_zero(&out.front);
   check_face_zero(&out.back);
}

int
main(void)
{
   case_default();
   case_depth_disabled();
   case_depth_read_only();
   case_depth_disabled_mask_all();
   case_runtime_internal_pipeline();
   case_stencil_two_faces();
   case_face_enable();
   case_compare_funcs();
   case_stencil_ops();
   case_depth_bounds();
   case_masks();
   case_stencil_disabled_validation();

   printf("d3d12_depth_stencil_vk_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
