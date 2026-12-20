/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 混合描述翻 Vulkan 颜色混合状态的单测（meson test，套件 d3d12，名称
 * D12-PSO-BLEND；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测函数是 d3d12_blend_vk.h 的纯函数，不建设备、不写日志。用例与模块文档
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/blend/ 的 testing.md 对应：
 *   1. 缺省描述逐字段核对，八个附件都被填成同一个翻译结果。
 *   2. 独立混合：两个渲染目标取不同因子与运算，八个附件各不相同。
 *   3. IndependentBlendEnable=0：RenderTarget[1..7] 的取值不读。
 *   4. 双源：渲染目标 0 开混合、写掩码非 0 且用 SRC1 系列因子，识别为 dual_source，
 *      附件 1 起不混合、写掩码 0（vkd3d-proton 的做法），不拒绝；渲染目标 0 不是
 *      双源时其它附件用 SRC1 系列因子照样翻译。关混合的附件不论 D3D12 填什么因子
 *      与运算，都交出 ONE/ZERO/ADD，也不读表外因子。
 *   5. 逻辑运算：16 个取值逐个映射；混合与逻辑运算同时开、独立混合下开逻辑运算
 *      时拒绝（vkd3d-proton 同样拒绝的两条）；关逻辑运算时不读 LogicOp。
 *   6. alpha 转覆盖：AlphaToCoverageEnable 单独交出。
 *   7. 写掩码 0：附件按不混合交出（vkd3d-proton 要求 BlendEnable 与写掩码都非 0）。
 *   8. 颜色与 alpha 各用一种运算（含 MIN/MAX 与其它运算交叉）都接受、原样交出；
 *      越出枚举的运算按 ADD 翻译并记一条说明。开发板实测的一份独立混合描述原样
 *      输入一遍。
 *   9. 因子与运算表：19 个 D3D12_BLEND 取值在四个位置各映射一次，5 个
 *      D3D12_BLEND_OP 取值逐个映射；开着混合时的表外取值按 ZERO 或 ADD 翻译并记
 *      说明，写掩码只取低 4 位。
 *  10. 被使用的附件个数：NumRenderTargets=2 的独立混合，RT2～7 全 0（因子与运算
 *      都是表外的 0）不读；个数 0（没有像素着色器）时不读任何附件；个数越过 8
 *      拒绝。
 *
 * 输入说明：缺省描述按 SDK 头 d3d12.h 的 D3D12_DEFAULT 取值原样写进用例，属按
 * SDK 头设想的值。case_board_blend 的独立混合描述是开发板实测的
 * pfnCreateBlendState 原值。表外取值按 DDI 的枚举（12、13 保留）与 0、22 输入。
 */
// 文档：D12-PSO-BLEND

#include "d3d12_blend_vk.h"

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

/* 缺省描述（SDK 头 d3d12.h 的 D3D12_DEFAULT 取值，逐项写原值）：两个 BOOL 都是
 * 假；八个渲染目标的 SrcBlend=ONE(2)、DestBlend=ZERO(1)、BlendOp=ADD(1)、
 * SrcBlendAlpha=ONE(2)、DestBlendAlpha=ZERO(1)、BlendOpAlpha=ADD(1)、
 * LogicOp=NOOP(4)、RenderTargetWriteMask=ALL(0xf)，其余字段为 0。 */
static D3D12DDI_BLEND_DESC_0010
default_desc(void)
{
   D3D12DDI_BLEND_DESC_0010 desc;
   unsigned i;

   memset(&desc, 0, sizeof(desc));
   desc.AlphaToCoverageEnable = 0;
   desc.IndependentBlendEnable = 0;
   for (i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
      desc.RenderTarget[i].BlendEnable = 0;
      desc.RenderTarget[i].LogicOpEnable = 0;
      desc.RenderTarget[i].SrcBlend = 2;
      desc.RenderTarget[i].DestBlend = 1;
      desc.RenderTarget[i].BlendOp = 1;
      desc.RenderTarget[i].SrcBlendAlpha = 2;
      desc.RenderTarget[i].DestBlendAlpha = 1;
      desc.RenderTarget[i].BlendOpAlpha = 1;
      desc.RenderTarget[i].LogicOp = 4;
      desc.RenderTarget[i].RenderTargetWriteMask = 0xf;
   }
   return desc;
}

static void
set_target(D3D12DDI_BLEND_DESC_0010 *desc, unsigned index, int blend,
           int logic, unsigned src, unsigned dst, unsigned op, unsigned src_a,
           unsigned dst_a, unsigned op_a, unsigned logic_op, unsigned mask)
{
   D3D12DDI_RENDER_TARGET_BLEND_DESC *rt = &desc->RenderTarget[index];

   rt->BlendEnable = blend;
   rt->LogicOpEnable = logic;
   rt->SrcBlend = (D3D12DDI_BLEND)src;
   rt->DestBlend = (D3D12DDI_BLEND)dst;
   rt->BlendOp = (D3D12DDI_BLEND_OP)op;
   rt->SrcBlendAlpha = (D3D12DDI_BLEND)src_a;
   rt->DestBlendAlpha = (D3D12DDI_BLEND)dst_a;
   rt->BlendOpAlpha = (D3D12DDI_BLEND_OP)op_a;
   rt->LogicOp = (D3D12DDI_LOGIC_OP)logic_op;
   rt->RenderTargetWriteMask = (UINT8)mask;
}

static void
check_attachment(const struct d3d12_vk_blend_attachment *att, bool blend,
                 enum d3d12_vk_blend_factor src,
                 enum d3d12_vk_blend_factor dst, enum d3d12_vk_blend_op op,
                 enum d3d12_vk_blend_factor src_a,
                 enum d3d12_vk_blend_factor dst_a, enum d3d12_vk_blend_op op_a,
                 uint32_t mask)
{
   CHECK(att->blend_enable == blend);
   CHECK(att->src_color_blend_factor == src);
   CHECK(att->dst_color_blend_factor == dst);
   CHECK(att->color_blend_op == op);
   CHECK(att->src_alpha_blend_factor == src_a);
   CHECK(att->dst_alpha_blend_factor == dst_a);
   CHECK(att->alpha_blend_op == op_a);
   CHECK(att->color_write_mask == mask);
}

/* 被使用的附件个数：多数用例按八个渲染目标核对全部附件。空附件掩码缺省为 0。
 * 能力缺省全有（PanVK 在内部设备上启用的一组），缺能力的用例单独改。 */
static unsigned rt_count = D3D12_BLEND_VK_ATTACHMENT_COUNT;
static unsigned null_mask;
static struct d3d12_gfx_caps caps = {
   .logic_op = true,
   .independent_blend = true,
   .dual_src_blend = true,
};

/* 接受一次翻译：返回 NULL，原因串为空，unsupported 为假。 */
static struct d3d12_vk_color_blend_state
accept(const D3D12DDI_BLEND_DESC_0010 *desc)
{
   struct d3d12_vk_color_blend_state out;

   memset(&out, 0xa5, sizeof(out));
   CHECK(d3d12_blend_vk_translate(desc, rt_count, null_mask, &caps, &out) == NULL);
   CHECK(out.reason[0] == '\0');
   CHECK(out.unsupported == false);
   return out;
}

/* 拒绝一次翻译：返回原因串的指针，内容与期望逐字相同，unsupported 为假。 */
static void
reject(const D3D12DDI_BLEND_DESC_0010 *desc, const char *expected)
{
   struct d3d12_vk_color_blend_state out;
   const char *reason;

   memset(&out, 0xa5, sizeof(out));
   reason = d3d12_blend_vk_translate(desc, rt_count, null_mask, &caps, &out);
   CHECK(reason != NULL);
   CHECK(reason == out.reason);
   CHECK(strcmp(reason, expected) == 0);
   CHECK(out.unsupported == false);
}

static void
case_default(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_desc();
   struct d3d12_vk_color_blend_state out = accept(&desc);
   unsigned i;

   CHECK(out.logic_op_enable == false);
   CHECK(out.logic_op == D3D12_VK_LOGIC_OP_NO_OP);
   CHECK(out.attachment_count == D3D12_BLEND_VK_ATTACHMENT_COUNT);
   CHECK(out.alpha_to_coverage_enable == false);
   CHECK(out.independent_blend_enable == false);
   CHECK(out.dual_source == false);
   CHECK(out.uses_blend_factor == false);
   for (i = 0; i < D3D12_BLEND_VK_ATTACHMENT_COUNT; i++)
      check_attachment(&out.attachments[i], false,
                       D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                       D3D12_VK_BLEND_OP_ADD, D3D12_VK_BLEND_FACTOR_ONE,
                       D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD, 0xf);

   /* 空指针：描述为空写原因，输出为空返回一句固定原因。 */
   reject(NULL, "blend: the description is NULL");
   CHECK(strcmp(d3d12_blend_vk_translate(&desc, rt_count, null_mask, &caps, NULL),
                "blend: the output structure is NULL") == 0);
   CHECK(out.note[0] == '\0');
}

/* 接受一次翻译，并要求说明里含 note_part（表外取值按缺省值翻译）。 */
static struct d3d12_vk_color_blend_state
accept_note(const D3D12DDI_BLEND_DESC_0010 *desc, const char *note_part)
{
   struct d3d12_vk_color_blend_state out = accept(desc);

   CHECK(strstr(out.note, note_part) != NULL);
   if (strstr(out.note, note_part) == NULL)
      fprintf(stderr, "  note: \"%s\"\n", out.note);
   return out;
}

/* 独立混合：渲染目标 0 与 1 的因子与运算不同，输出八项各不相同。 */
static void
case_independent(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_desc();
   struct d3d12_vk_color_blend_state out;

   desc.IndependentBlendEnable = 1;
   set_target(&desc, 0, 1, 0, 5, 6, 1, 2, 1, 1, 4, 0xf);
   set_target(&desc, 1, 1, 0, 9, 10, 3, 2, 1, 2, 4, 0x7);
   out = accept(&desc);

   CHECK(out.independent_blend_enable == true);
   CHECK(out.dual_source == false);
   CHECK(out.uses_blend_factor == false);
   CHECK(out.logic_op_enable == false);
   CHECK(out.logic_op == D3D12_VK_LOGIC_OP_NO_OP);
   check_attachment(&out.attachments[0], true,
                    D3D12_VK_BLEND_FACTOR_SRC_ALPHA,
                    D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                    D3D12_VK_BLEND_OP_ADD, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD, 0xf);
   check_attachment(&out.attachments[1], true,
                    D3D12_VK_BLEND_FACTOR_DST_COLOR,
                    D3D12_VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
                    D3D12_VK_BLEND_OP_REVERSE_SUBTRACT,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                    D3D12_VK_BLEND_OP_SUBTRACT, 0x7);
   /* 其余六项取缺省值：BlenEnable=0，因子 ONE/ZERO，运算 ADD，掩码 0xf。 */
   check_attachment(&out.attachments[2], false, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD, 0xf);
   check_attachment(&out.attachments[7], false, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD, 0xf);
}

/* IndependentBlendEnable=0：RenderTarget[1..7] 的取值不读，八项都等于第一项。 */
static void
case_shared(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_desc();
   struct d3d12_vk_color_blend_state out;
   unsigned i;

   /* 第二项放进会被拒绝的取值（双源因子在渲染目标 1、表外因子与表外运算），
    * 不独立混合时这些取值被忽略，翻译仍应成功。 */
   set_target(&desc, 1, 1, 1, 16, 12, 0, 13, 0, 6, 16, 0x10);
   out = accept(&desc);

   CHECK(out.independent_blend_enable == false);
   for (i = 0; i < D3D12_BLEND_VK_ATTACHMENT_COUNT; i++)
      check_attachment(&out.attachments[i], false,
                       D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                       D3D12_VK_BLEND_OP_ADD, D3D12_VK_BLEND_FACTOR_ONE,
                       D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD, 0xf);
}

/* 双源：渲染目标 0 的四个因子各用一个 SRC1 取值。 */
static void
case_dual_source(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_desc();
   struct d3d12_vk_color_blend_state out;
   unsigned i;

   set_target(&desc, 0, 1, 0, 16, 17, 1, 18, 19, 1, 4, 0xf);
   out = accept(&desc);

   CHECK(out.dual_source == true);
   CHECK(out.uses_blend_factor == false);
   CHECK(out.independent_blend_enable == false);
   check_attachment(&out.attachments[0], true,
                    D3D12_VK_BLEND_FACTOR_SRC1_COLOR,
                    D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR,
                    D3D12_VK_BLEND_OP_ADD, D3D12_VK_BLEND_FACTOR_SRC1_ALPHA,
                    D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA,
                    D3D12_VK_BLEND_OP_ADD, 0xf);
   /* 双源时只有附件 0 能写：其余附件不混合、写掩码 0。 */
   for (i = 1; i < D3D12_BLEND_VK_ATTACHMENT_COUNT; i++)
      check_attachment(&out.attachments[i], false, D3D12_VK_BLEND_FACTOR_ONE,
                       D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                       D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                       D3D12_VK_BLEND_OP_ADD, 0);

   /* 独立混合时同样：附件 1 的写掩码置 0。 */
   desc.IndependentBlendEnable = 1;
   out = accept(&desc);
   CHECK(out.dual_source == true);
   check_attachment(&out.attachments[1], false, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD, 0);

   /* 写掩码 0 时渲染目标 0 不混合，不识别为双源。 */
   set_target(&desc, 0, 1, 0, 16, 17, 1, 18, 19, 1, 4, 0);
   out = accept(&desc);
   CHECK(out.dual_source == false);

   /* 关混合时用了双源因子不识别为双源，不限制其余附件；渲染目标 0 交出
    * ONE/ZERO/ADD，不交 SRC1 系列因子。 */
   desc.IndependentBlendEnable = 1;
   set_target(&desc, 0, 0, 0, 16, 17, 1, 18, 19, 1, 4, 0xf);
   set_target(&desc, 1, 1, 0, 5, 6, 1, 2, 1, 1, 4, 0xf);
   out = accept(&desc);
   CHECK(out.dual_source == false);
   check_attachment(&out.attachments[0], false, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                    D3D12_VK_BLEND_OP_ADD, 0xf);
}

/* 渲染目标 0 不是双源时，其它附件的 SRC1 系列因子照样翻译（vkd3d-proton 不拒绝，
 * 内部设备启用 dualSrcBlend）；关混合的附件不读因子；渲染目标 0 是双源时附件 1
 * 开混合也不拒绝，置为不混合、写掩码 0。 */
static void
case_dual_source_others(void)
{
   D3D12DDI_BLEND_DESC_0010 desc;
   struct d3d12_vk_color_blend_state out;

   desc = default_desc();
   desc.IndependentBlendEnable = 1;
   set_target(&desc, 1, 1, 0, 16, 17, 1, 18, 19, 1, 4, 0xf);
   out = accept(&desc);
   CHECK(out.dual_source == false);
   check_attachment(&out.attachments[1], true,
                    D3D12_VK_BLEND_FACTOR_SRC1_COLOR,
                    D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR,
                    D3D12_VK_BLEND_OP_ADD, D3D12_VK_BLEND_FACTOR_SRC1_ALPHA,
                    D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA,
                    D3D12_VK_BLEND_OP_ADD, 0xf);

   /* 渲染目标 1 关着混合时四个因子不被读取，用双源因子也接受，不识别为双源。
    * 交出的因子与运算是 ONE/ZERO/ADD（颜色运算填 MIN、alpha 运算填 MAX 也一样），
    * 写掩码 0x5 照原样。 */
   desc = default_desc();
   desc.IndependentBlendEnable = 1;
   set_target(&desc, 1, 0, 0, 16, 17, 4, 18, 19, 5, 4, 0x5);
   out = accept(&desc);
   CHECK(out.dual_source == false);
   check_attachment(&out.attachments[1], false, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                    D3D12_VK_BLEND_OP_ADD, 0x5);

   /* 关混合的渲染目标不读因子：表外因子也不记说明。 */
   desc = default_desc();
   desc.IndependentBlendEnable = 1;
   set_target(&desc, 1, 0, 0, 2, 1, 1, 2, 12, 1, 4, 0xf);
   out = accept(&desc);
   CHECK(out.note[0] == '\0');

   /* 渲染目标 0 用双源，渲染目标 1 开混合：附件 1 置为不混合、写掩码 0。 */
   desc = default_desc();
   desc.IndependentBlendEnable = 1;
   set_target(&desc, 0, 1, 0, 16, 1, 1, 2, 1, 1, 4, 0xf);
   set_target(&desc, 1, 1, 0, 2, 1, 1, 2, 1, 1, 4, 0xf);
   out = accept(&desc);
   CHECK(out.dual_source == true);
   check_attachment(&out.attachments[1], false, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                    D3D12_VK_BLEND_OP_ADD, 0);
}

/* 逻辑运算：16 个取值逐个映射，混合与逻辑运算互斥。 */
static void
case_logic_op(void)
{
   static const struct {
      unsigned d3d12;
      enum d3d12_vk_logic_op vk;
   } table[] = {
      { D3D12DDI_LOGIC_OP_CLEAR, D3D12_VK_LOGIC_OP_CLEAR },
      { D3D12DDI_LOGIC_OP_SET, D3D12_VK_LOGIC_OP_SET },
      { D3D12DDI_LOGIC_OP_COPY, D3D12_VK_LOGIC_OP_COPY },
      { D3D12DDI_LOGIC_OP_COPY_INVERTED, D3D12_VK_LOGIC_OP_COPY_INVERTED },
      { D3D12DDI_LOGIC_OP_NOOP, D3D12_VK_LOGIC_OP_NO_OP },
      { D3D12DDI_LOGIC_OP_INVERT, D3D12_VK_LOGIC_OP_INVERT },
      { D3D12DDI_LOGIC_OP_AND, D3D12_VK_LOGIC_OP_AND },
      { D3D12DDI_LOGIC_OP_NAND, D3D12_VK_LOGIC_OP_NAND },
      { D3D12DDI_LOGIC_OP_OR, D3D12_VK_LOGIC_OP_OR },
      { D3D12DDI_LOGIC_OP_NOR, D3D12_VK_LOGIC_OP_NOR },
      { D3D12DDI_LOGIC_OP_XOR, D3D12_VK_LOGIC_OP_XOR },
      { D3D12DDI_LOGIC_OP_EQUIV, D3D12_VK_LOGIC_OP_EQUIVALENT },
      { D3D12DDI_LOGIC_OP_AND_REVERSE, D3D12_VK_LOGIC_OP_AND_REVERSE },
      { D3D12DDI_LOGIC_OP_AND_INVERTED, D3D12_VK_LOGIC_OP_AND_INVERTED },
      { D3D12DDI_LOGIC_OP_OR_REVERSE, D3D12_VK_LOGIC_OP_OR_REVERSE },
      { D3D12DDI_LOGIC_OP_OR_INVERTED, D3D12_VK_LOGIC_OP_OR_INVERTED },
   };
   D3D12DDI_BLEND_DESC_0010 desc;
   unsigned i;

   for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      struct d3d12_vk_color_blend_state out;

      desc = default_desc();
      set_target(&desc, 0, 0, 1, 2, 1, 1, 2, 1, 1, table[i].d3d12, 0xf);
      out = accept(&desc);
      CHECK(out.note[0] == '\0');
      out = accept(&desc);
      CHECK(out.logic_op_enable == true);
      CHECK(out.logic_op == table[i].vk);
      check_attachment(&out.attachments[0], false,
                       D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                       D3D12_VK_BLEND_OP_ADD, D3D12_VK_BLEND_FACTOR_ONE,
                       D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD, 0xf);
   }

   /* 同一渲染目标上混合与逻辑运算不能同时开。 */
   desc = default_desc();
   set_target(&desc, 0, 1, 1, 2, 1, 1, 2, 1, 1, 4, 0xf);
   reject(&desc, "blend: RenderTarget[0].BlendEnable=1 and LogicOpEnable=1 "
                 "cannot both be true");

   /* 独立混合下不允许开逻辑运算（D3D12 的规则）。 */
   desc = default_desc();
   desc.IndependentBlendEnable = 1;
   set_target(&desc, 0, 0, 1, 2, 1, 1, 2, 1, 1, 4, 0xf);
   reject(&desc,
          "blend: RenderTarget[0].LogicOpEnable=1 with IndependentBlendEnable=1; "
          "D3D12 requires IndependentBlendEnable=FALSE when logic operations "
          "are enabled");

   desc = default_desc();
   desc.IndependentBlendEnable = 1;
   set_target(&desc, 1, 0, 1, 2, 1, 1, 2, 1, 1, 4, 0xf);
   reject(&desc,
          "blend: RenderTarget[1].LogicOpEnable=1 with IndependentBlendEnable=1; "
          "D3D12 requires IndependentBlendEnable=FALSE when logic operations "
          "are enabled");

   /* 关逻辑运算时不读 LogicOp：表外值不记说明，输出 NO_OP；开着时表外值按
    * NO_OP 翻译并记说明。 */
   desc = default_desc();
   set_target(&desc, 0, 0, 0, 2, 1, 1, 2, 1, 1, 16, 0xf);
   {
      struct d3d12_vk_color_blend_state out = accept(&desc);

      CHECK(out.note[0] == '\0');
      CHECK(out.logic_op_enable == false);
      CHECK(out.logic_op == D3D12_VK_LOGIC_OP_NO_OP);
   }
   set_target(&desc, 0, 0, 1, 2, 1, 1, 2, 1, 1, 16, 0xf);
   {
      struct d3d12_vk_color_blend_state out =
         accept_note(&desc, "RenderTarget[0].LogicOp=16 is not a "
                            "D3D12DDI_LOGIC_OP value (valid: 0-15), translated "
                            "as NO_OP");

      CHECK(out.logic_op_enable == true);
      CHECK(out.logic_op == D3D12_VK_LOGIC_OP_NO_OP);
   }
}

static void
case_alpha_to_coverage(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_desc();
   struct d3d12_vk_color_blend_state out;

   desc.AlphaToCoverageEnable = 1;
   out = accept(&desc);
   CHECK(out.alpha_to_coverage_enable == true);
   CHECK(out.independent_blend_enable == false);

   /* BOOL 惯例：非 0 即真。 */
   desc.AlphaToCoverageEnable = 2;
   out = accept(&desc);
   CHECK(out.alpha_to_coverage_enable == true);
}

/* 写掩码为 0：不当作拒绝，附件按不混合交出（vkd3d-proton 的
 * blend_attachment_from_d3d12 要求 BlendEnable 与写掩码都非 0）。 */
static void
case_write_mask_zero(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_desc();
   struct d3d12_vk_color_blend_state out;
   unsigned i;

   set_target(&desc, 0, 1, 0, 5, 6, 1, 2, 1, 1, 4, 0);
   out = accept(&desc);
   CHECK(out.dual_source == false);
   for (i = 0; i < D3D12_BLEND_VK_ATTACHMENT_COUNT; i++)
      check_attachment(&out.attachments[i], false, D3D12_VK_BLEND_FACTOR_ONE,
                       D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                       D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                       D3D12_VK_BLEND_OP_ADD, 0);
}

/* MIN/MAX 与颜色、alpha 两路运算的组合。 */
static void
case_min_max(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_desc();
   struct d3d12_vk_color_blend_state out;

   /* MIN/MIN 与 MAX/MAX 接受。 */
   set_target(&desc, 0, 1, 0, 2, 1, 4, 2, 1, 4, 4, 0xf);
   out = accept(&desc);
   check_attachment(&out.attachments[0], true, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_MIN,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                    D3D12_VK_BLEND_OP_MIN, 0xf);

   set_target(&desc, 0, 1, 0, 2, 1, 5, 2, 1, 5, 4, 0xf);
   out = accept(&desc);
   CHECK(out.attachments[0].color_blend_op == D3D12_VK_BLEND_OP_MAX);
   CHECK(out.attachments[0].alpha_blend_op == D3D12_VK_BLEND_OP_MAX);

   /* 颜色与 alpha 各用一种运算，两路互不约束，原样交出：颜色 MIN 配 alpha ADD，
    * 颜色 ADD 配 alpha MAX，颜色 MAX 配 alpha MIN，颜色 MAX 配 alpha SUBTRACT。 */
   set_target(&desc, 0, 1, 0, 2, 1, 4, 2, 1, 1, 4, 0xf);
   out = accept(&desc);
   CHECK(out.attachments[0].color_blend_op == D3D12_VK_BLEND_OP_MIN);
   CHECK(out.attachments[0].alpha_blend_op == D3D12_VK_BLEND_OP_ADD);

   set_target(&desc, 0, 1, 0, 2, 1, 1, 2, 1, 5, 4, 0xf);
   out = accept(&desc);
   CHECK(out.attachments[0].color_blend_op == D3D12_VK_BLEND_OP_ADD);
   CHECK(out.attachments[0].alpha_blend_op == D3D12_VK_BLEND_OP_MAX);

   set_target(&desc, 0, 1, 0, 2, 1, 5, 2, 1, 4, 4, 0xf);
   out = accept(&desc);
   CHECK(out.attachments[0].color_blend_op == D3D12_VK_BLEND_OP_MAX);
   CHECK(out.attachments[0].alpha_blend_op == D3D12_VK_BLEND_OP_MIN);

   set_target(&desc, 0, 1, 0, 2, 1, 5, 2, 1, 2, 4, 0xf);
   out = accept(&desc);
   CHECK(out.attachments[0].color_blend_op == D3D12_VK_BLEND_OP_MAX);
   CHECK(out.attachments[0].alpha_blend_op == D3D12_VK_BLEND_OP_SUBTRACT);

   /* 运算越出枚举时按 ADD 翻译并记说明，与另一路是不是 MIN/MAX 无关。 */
   set_target(&desc, 0, 1, 0, 2, 1, 4, 2, 1, 6, 4, 0xf);
   out = accept_note(&desc, "RenderTarget[0].BlendOpAlpha=6 is not a "
                            "D3D12DDI_BLEND_OP value (valid: 1-5), translated "
                            "as ADD");
   CHECK(out.attachments[0].color_blend_op == D3D12_VK_BLEND_OP_MIN);
   CHECK(out.attachments[0].alpha_blend_op == D3D12_VK_BLEND_OP_ADD);
   set_target(&desc, 0, 1, 0, 2, 1, 0, 2, 1, 5, 4, 0xf);
   out = accept_note(&desc, "RenderTarget[0].BlendOp=0 is not a "
                            "D3D12DDI_BLEND_OP value (valid: 1-5), translated "
                            "as ADD");
   CHECK(out.attachments[0].color_blend_op == D3D12_VK_BLEND_OP_ADD);
   CHECK(out.attachments[0].alpha_blend_op == D3D12_VK_BLEND_OP_MAX);
}

/* 开发板实测的一份混合描述（探针 gfx_states 的 blend 一项，运行时交给
 * pfnCreateBlendState 的原值）：IndependentBlendEnable=1；RT[0] 开混合，
 * SrcBlend=5、DestBlend=6、BlendOp=1、SrcBlendAlpha=2、DestBlendAlpha=1、
 * BlendOpAlpha=1；RT[1] 开混合，2/2/1、2/2/5；RT[2] 开混合，11/2/4、6/5/1；
 * RT[3..7] 为缺省值；LogicOp 都是 4，写掩码都是 0x0f。RT[2] 颜色 MIN、alpha ADD。 */
static void
case_board_blend(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_desc();
   struct d3d12_vk_color_blend_state out;

   desc.IndependentBlendEnable = 1;
   set_target(&desc, 0, 1, 0, 5, 6, 1, 2, 1, 1, 4, 0x0f);
   set_target(&desc, 1, 1, 0, 2, 2, 1, 2, 2, 5, 4, 0x0f);
   set_target(&desc, 2, 1, 0, 11, 2, 4, 6, 5, 1, 4, 0x0f);
   out = accept(&desc);

   CHECK(out.independent_blend_enable == true);
   CHECK(out.dual_source == false);
   CHECK(out.uses_blend_factor == false);
   check_attachment(&out.attachments[0], true,
                    D3D12_VK_BLEND_FACTOR_SRC_ALPHA,
                    D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                    D3D12_VK_BLEND_OP_ADD, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD, 0xf);
   check_attachment(&out.attachments[1], true, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_OP_MAX, 0xf);
   check_attachment(&out.attachments[2], true,
                    D3D12_VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_OP_MIN,
                    D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                    D3D12_VK_BLEND_FACTOR_SRC_ALPHA, D3D12_VK_BLEND_OP_ADD,
                    0xf);
   check_attachment(&out.attachments[3], false, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                    D3D12_VK_BLEND_OP_ADD, 0xf);
}

static void
case_factor_table(void)
{
   static const struct {
      unsigned d3d12;
      enum d3d12_vk_blend_factor vk;
      bool dynamic;
   } table[] = {
      { D3D12DDI_BLEND_ZERO, D3D12_VK_BLEND_FACTOR_ZERO, false },
      { D3D12DDI_BLEND_ONE, D3D12_VK_BLEND_FACTOR_ONE, false },
      { D3D12DDI_BLEND_SRC_COLOR, D3D12_VK_BLEND_FACTOR_SRC_COLOR, false },
      { D3D12DDI_BLEND_INV_SRC_COLOR,
        D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, false },
      { D3D12DDI_BLEND_SRC_ALPHA, D3D12_VK_BLEND_FACTOR_SRC_ALPHA, false },
      { D3D12DDI_BLEND_INV_SRC_ALPHA,
        D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, false },
      { D3D12DDI_BLEND_DEST_ALPHA, D3D12_VK_BLEND_FACTOR_DST_ALPHA, false },
      { D3D12DDI_BLEND_INV_DEST_ALPHA,
        D3D12_VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, false },
      { D3D12DDI_BLEND_DEST_COLOR, D3D12_VK_BLEND_FACTOR_DST_COLOR, false },
      { D3D12DDI_BLEND_INV_DEST_COLOR,
        D3D12_VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, false },
      { D3D12DDI_BLEND_SRC_ALPHASAT,
        D3D12_VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, false },
      { D3D12DDI_BLEND_BLEND_FACTOR, D3D12_VK_BLEND_FACTOR_CONSTANT_COLOR,
        true },
      { D3D12DDI_BLEND_INVBLEND_FACTOR,
        D3D12_VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR, true },
      { D3D12DDI_BLEND_SRC1_COLOR, D3D12_VK_BLEND_FACTOR_SRC1_COLOR, false },
      { D3D12DDI_BLEND_INV_SRC1_COLOR,
        D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR, false },
      { D3D12DDI_BLEND_SRC1_ALPHA, D3D12_VK_BLEND_FACTOR_SRC1_ALPHA, false },
      { D3D12DDI_BLEND_INV_SRC1_ALPHA,
        D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA, false },
      { D3D12DDI_BLEND_ALPHA_FACTOR, D3D12_VK_BLEND_FACTOR_CONSTANT_ALPHA,
        true },
      { D3D12DDI_BLEND_INV_ALPHA_FACTOR,
        D3D12_VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, true },
   };
   unsigned i;

   /* 每一对同时设进颜色与 alpha 的源、目的因子：四个位置都取同一个值，19 个
    * 因子逐一过一遍。渲染目标 0 用双源因子是允许的。 */
   for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      D3D12DDI_BLEND_DESC_0010 desc = default_desc();
      struct d3d12_vk_color_blend_state out;

      set_target(&desc, 0, 1, 0, table[i].d3d12, table[i].d3d12, 1,
                 table[i].d3d12, table[i].d3d12, 1, 4, 0xf);
      out = accept(&desc);
      check_attachment(&out.attachments[0], true, table[i].vk, table[i].vk,
                       D3D12_VK_BLEND_OP_ADD, table[i].vk, table[i].vk,
                       D3D12_VK_BLEND_OP_ADD, 0xf);
      CHECK(out.uses_blend_factor == table[i].dynamic);
   }
}

static void
case_op_table(void)
{
   static const struct {
      unsigned d3d12;
      enum d3d12_vk_blend_op vk;
   } table[] = {
      { D3D12DDI_BLEND_OP_ADD, D3D12_VK_BLEND_OP_ADD },
      { D3D12DDI_BLEND_OP_SUBTRACT, D3D12_VK_BLEND_OP_SUBTRACT },
      { D3D12DDI_BLEND_OP_REV_SUBTRACT, D3D12_VK_BLEND_OP_REVERSE_SUBTRACT },
      { D3D12DDI_BLEND_OP_MIN, D3D12_VK_BLEND_OP_MIN },
      { D3D12DDI_BLEND_OP_MAX, D3D12_VK_BLEND_OP_MAX },
   };
   D3D12DDI_BLEND_DESC_0010 desc;
   unsigned i;

   /* 颜色与 alpha 用同一个运算，5 个取值各映射一次。 */
   for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      struct d3d12_vk_color_blend_state out;

      desc = default_desc();
      set_target(&desc, 0, 1, 0, 2, 1, table[i].d3d12, 2, 1,
                 table[i].d3d12, 4, 0xf);
      out = accept(&desc);
      check_attachment(&out.attachments[0], true, D3D12_VK_BLEND_FACTOR_ONE,
                       D3D12_VK_BLEND_FACTOR_ZERO, table[i].vk,
                       D3D12_VK_BLEND_FACTOR_ONE,
                       D3D12_VK_BLEND_FACTOR_ZERO, table[i].vk, 0xf);
   }
}

/* 表外取值：枚举的保留值、0 与上限加一。开着混合的附件按 vkd3d-proton 取缺省
 * 值（因子 ZERO、运算 ADD），翻译成功，说明写出渲染目标、字段与原值；写掩码只取
 * 低 4 位。开发板实测运行时对建管线状态的拒绝移除设备，因此不拒绝。 */
static void
case_out_of_table(void)
{
   D3D12DDI_BLEND_DESC_0010 desc;
   struct d3d12_vk_color_blend_state out;

   desc = default_desc();
   set_target(&desc, 0, 1, 0, 0, 1, 1, 2, 1, 1, 4, 0xf);
   out = accept_note(&desc, "RenderTarget[0].SrcBlend=0 is not a "
                            "D3D12DDI_BLEND value (valid: 1-11 and 14-21), "
                            "translated as ZERO");
   CHECK(out.attachments[0].src_color_blend_factor ==
         D3D12_VK_BLEND_FACTOR_ZERO);

   desc = default_desc();
   set_target(&desc, 0, 1, 0, 12, 1, 1, 2, 1, 1, 4, 0xf);
   accept_note(&desc, "RenderTarget[0].SrcBlend=12 is not a D3D12DDI_BLEND");

   desc = default_desc();
   set_target(&desc, 0, 1, 0, 2, 13, 1, 2, 1, 1, 4, 0xf);
   accept_note(&desc, "RenderTarget[0].DestBlend=13 is not a D3D12DDI_BLEND");

   desc = default_desc();
   set_target(&desc, 0, 1, 0, 2, 1, 1, 22, 1, 1, 4, 0xf);
   out = accept_note(&desc, "RenderTarget[0].SrcBlendAlpha=22 is not a "
                            "D3D12DDI_BLEND");
   CHECK(out.attachments[0].src_alpha_blend_factor ==
         D3D12_VK_BLEND_FACTOR_ZERO);

   desc = default_desc();
   set_target(&desc, 0, 1, 0, 2, 1, 1, 2, 0, 1, 4, 0xf);
   accept_note(&desc, "RenderTarget[0].DestBlendAlpha=0 is not a "
                      "D3D12DDI_BLEND");

   desc = default_desc();
   set_target(&desc, 0, 1, 0, 2, 1, 0, 2, 1, 1, 4, 0xf);
   accept_note(&desc, "RenderTarget[0].BlendOp=0 is not a D3D12DDI_BLEND_OP");

   desc = default_desc();
   set_target(&desc, 0, 1, 0, 2, 1, 1, 2, 1, 6, 4, 0xf);
   accept_note(&desc, "RenderTarget[0].BlendOpAlpha=6 is not a "
                      "D3D12DDI_BLEND_OP");

   /* 写掩码 0x10 只取低 4 位得 0：附件不混合、写掩码 0。0xff 取低 4 位得 0xf。 */
   desc = default_desc();
   set_target(&desc, 0, 1, 0, 2, 1, 1, 2, 1, 1, 4, 0x10);
   out = accept(&desc);
   check_attachment(&out.attachments[0], false, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                    D3D12_VK_BLEND_OP_ADD, 0);

   desc = default_desc();
   desc.IndependentBlendEnable = 1;
   set_target(&desc, 7, 1, 0, 2, 1, 1, 2, 1, 1, 4, 0xff);
   out = accept(&desc);
   check_attachment(&out.attachments[7], true, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                    D3D12_VK_BLEND_OP_ADD, 0xf);
}

/* 被使用的附件个数。独立混合、NumRenderTargets=2：RT2～7 全 0（BlendEnable=1、
 * 因子与运算都是表外的 0、LogicOpEnable 与 BlendEnable 同开）不读，翻译成功、没有
 * 说明，附件 2 起为零。没有像素着色器时个数为 0：一个附件也不读。 */
static void
case_used_targets(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_desc();
   struct d3d12_vk_color_blend_state out;
   unsigned i;

   desc.IndependentBlendEnable = 1;
   set_target(&desc, 0, 1, 0, 5, 6, 1, 2, 1, 1, 4, 0xf);
   set_target(&desc, 1, 0, 0, 2, 1, 1, 2, 1, 1, 4, 0x3);
   for (i = 2; i < D3D12_BLEND_VK_ATTACHMENT_COUNT; i++)
      set_target(&desc, i, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0);
   rt_count = 2;
   out = accept(&desc);
   CHECK(out.note[0] == '\0');
   CHECK(out.attachment_count == 2);
   check_attachment(&out.attachments[0], true,
                    D3D12_VK_BLEND_FACTOR_SRC_ALPHA,
                    D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                    D3D12_VK_BLEND_OP_ADD, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD, 0xf);
   check_attachment(&out.attachments[1], false, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                    D3D12_VK_BLEND_OP_ADD, 0x3);
   for (i = 2; i < D3D12_BLEND_VK_ATTACHMENT_COUNT; i++)
      CHECK(out.attachments[i].blend_enable == false &&
            out.attachments[i].color_write_mask == 0);

   /* 双源、NumRenderTargets=2、RT1 开混合：附件 1 置为不混合、写掩码 0。 */
   set_target(&desc, 0, 1, 0, 16, 1, 1, 2, 1, 1, 4, 0xf);
   set_target(&desc, 1, 1, 0, 2, 1, 1, 2, 1, 1, 4, 0xf);
   out = accept(&desc);
   CHECK(out.dual_source == true);
   CHECK(out.attachments[1].blend_enable == false &&
         out.attachments[1].color_write_mask == 0);

   /* 个数 0：RT0 的两条拒绝也不判（vkd3d-proton 的循环一项都不走），逻辑运算的
    * 开关仍取 RT0。 */
   desc = default_desc();
   set_target(&desc, 0, 1, 1, 0, 0, 0, 0, 0, 0, 4, 0xf);
   rt_count = 0;
   out = accept(&desc);
   CHECK(out.attachment_count == 0);
   CHECK(out.note[0] == '\0');
   CHECK(out.logic_op_enable == true);
   CHECK(out.logic_op == D3D12_VK_LOGIC_OP_NO_OP);

   /* 个数越过 8：前端不会交下，写原因拒绝。 */
   rt_count = 9;
   reject(&desc, "blend: render target count 9 exceeds the 8 render target "
                 "slots");
   rt_count = D3D12_BLEND_VK_ATTACHMENT_COUNT;
}

/* 动态混合因子：四个取值映射到 CONSTANT 因子，并记 uses_blend_factor。 */
static void
case_dynamic_factor(void)
{
   D3D12DDI_BLEND_DESC_0010 desc = default_desc();
   struct d3d12_vk_color_blend_state out;

   set_target(&desc, 0, 1, 0, 14, 15, 1, 20, 21, 1, 4, 0xf);
   out = accept(&desc);
   CHECK(out.uses_blend_factor == true);
   check_attachment(&out.attachments[0], true,
                    D3D12_VK_BLEND_FACTOR_CONSTANT_COLOR,
                    D3D12_VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
                    D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_CONSTANT_ALPHA,
                    D3D12_VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
                    D3D12_VK_BLEND_OP_ADD, 0xf);

   /* 关混合时因子被 Vulkan 忽略，不要求动态状态，交出 ONE/ZERO/ADD。 */
   set_target(&desc, 0, 0, 0, 14, 15, 1, 20, 21, 1, 4, 0xf);
   out = accept(&desc);
   CHECK(out.uses_blend_factor == false);
   check_attachment(&out.attachments[0], false, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                    D3D12_VK_BLEND_OP_ADD, 0xf);
}

/* 空附件与内部设备的能力。空附件（null_attachment_mask 的位）清零：不混合、写掩码
 * 0。缺 logicOp、dualSrcBlend、independentBlend 时，用到的写法写原因拒绝并置
 * unsupported；附件都相同时不要 independentBlend。 */
static void
case_null_and_caps(void)
{
   D3D12DDI_BLEND_DESC_0010 desc;
   struct d3d12_vk_color_blend_state out;
   const char *reason;

   /* 空附件：槽 0 是空附件，槽 1 仍然混合。 */
   desc = default_desc();
   desc.IndependentBlendEnable = 1;
   set_target(&desc, 0, 1, 0, 5, 6, 1, 2, 1, 1, 4, 0xf);
   set_target(&desc, 1, 1, 0, 5, 6, 1, 2, 1, 1, 4, 0xf);
   rt_count = 2;
   null_mask = 0x1;
   out = accept(&desc);
   check_attachment(&out.attachments[0], false, D3D12_VK_BLEND_FACTOR_ONE,
                    D3D12_VK_BLEND_FACTOR_ZERO, D3D12_VK_BLEND_OP_ADD,
                    D3D12_VK_BLEND_FACTOR_ONE, D3D12_VK_BLEND_FACTOR_ZERO,
                    D3D12_VK_BLEND_OP_ADD, 0);
   CHECK(out.attachments[1].blend_enable == true);
   null_mask = 0;

   /* 缺 logicOp：开逻辑运算拒绝。 */
   caps.logic_op = false;
   desc = default_desc();
   set_target(&desc, 0, 0, 1, 2, 1, 1, 2, 1, 1, 4, 0xf);
   memset(&out, 0, sizeof(out));
   reason = d3d12_blend_vk_translate(&desc, rt_count, null_mask, &caps, &out);
   CHECK(reason != NULL && out.unsupported == true &&
         strstr(reason, "needs the logicOp feature") != NULL);
   caps.logic_op = true;

   /* 缺 dualSrcBlend：SRC1 系列因子拒绝。 */
   caps.dual_src_blend = false;
   desc = default_desc();
   set_target(&desc, 0, 1, 0, 16, 1, 1, 2, 1, 1, 4, 0xf);
   reason = d3d12_blend_vk_translate(&desc, rt_count, null_mask, &caps, &out);
   CHECK(reason != NULL && out.unsupported == true &&
         strstr(reason, "needs the dualSrcBlend feature") != NULL);
   caps.dual_src_blend = true;

   /* 缺 independentBlend：附件不同拒绝，附件都相同（不独立混合、没有空附件）
    * 照建。 */
   caps.independent_blend = false;
   desc = default_desc();
   desc.IndependentBlendEnable = 1;
   set_target(&desc, 1, 1, 0, 5, 6, 1, 2, 1, 1, 4, 0xf);
   reason = d3d12_blend_vk_translate(&desc, rt_count, null_mask, &caps, &out);
   CHECK(reason != NULL && out.unsupported == true &&
         strstr(reason, "attachment 1 differs from attachment 0") != NULL);
   desc = default_desc();
   set_target(&desc, 0, 1, 0, 5, 6, 1, 2, 1, 1, 4, 0xf);
   out = accept(&desc);
   CHECK(out.attachments[1].blend_enable == true);
   caps.independent_blend = true;

   /* 能力为空：写原因拒绝。 */
   reason = d3d12_blend_vk_translate(&desc, rt_count, null_mask, NULL, &out);
   CHECK(reason != NULL &&
         strcmp(reason, "blend: the graphics capabilities are NULL") == 0);
   rt_count = D3D12_BLEND_VK_ATTACHMENT_COUNT;
}

int
main(void)
{
   case_default();
   case_independent();
   case_shared();
   case_dual_source();
   case_dual_source_others();
   case_logic_op();
   case_alpha_to_coverage();
   case_write_mask_zero();
   case_min_max();
   case_board_blend();
   case_factor_table();
   case_op_table();
   case_out_of_table();
   case_used_targets();
   case_dynamic_factor();
   case_null_and_caps();

   printf("d3d12_blend_vk_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
