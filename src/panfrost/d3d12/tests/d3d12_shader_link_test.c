/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 阶段链接的单测（meson test，套件 d3d12，名称 D12-GSH-LINK）。
 *
 * 被测函数：d3d12_shader_link_gfx（由两份着色器对象的 DDI 签名算顶点与像素两份
 * 变体键），以及图形翻译入口在不装阶段输入输出回调时译出的位置号。输入是 dxc
 * 编出的真实 DXIL 程序（tests/d3d12_dxil_corpus.h）与 fxc 编出的 DXBC 令牌流
 * （tests/d3d12_dxbc_corpus.h），DDI 签名副本按运行时的规则从各着色器的签名
 * 构造；第一个用例的输出条目取开发板实测的 OSG1 原值（SystemValue=1、寄存器 0、
 * 掩码 0xf、32 位浮点、缺省精度），第 15 项的像素输入取开发板实测的
 * SV_SampleIndex 条目。
 *
 * 用例：
 *   1. 同形的顶点着色器（没有输入、一个 SV_Position 输出）加没有输入的像素
 *      着色器：顶点键记一项系统值、像素键没有输入，两段都能译。
 *   2. 顶点输出两个插值量、像素声明两项只读一项：两侧的位置号与分量号逐项对上
 *      （寄存器 1 的 xy 与 zw 各一项），对上的输入 2 项。
 *   3. 像素多一项顶点输出里没有的输入：取值未定义、写一行，位置号仍按寄存器号，
 *      其余两项对上。
 *   4. 带裁剪与剔除距离的顶点着色器：两项按系统值记入键，翻译后是 Vulkan 的
 *      ClipDistance 与 CullDistance 内建变量。
 *   5. 五种插值方式各一项：插值修饰由翻译库按 DXIL 元数据发出，键里不记。
 *   7. 表项超过 32 项的拒绝（顶点输出与像素输入各一次）。
 *   8. 没有像素着色器的管线：像素键为空，顶点仍然译。
 *   9. 种类不符与空参数的拒绝。
 *  10. DDI 签名是并集：带一项着色器没有的输出的签名仍然算完。
 *  11. 同一份输入算两次得到相同的键，点拓扑与表项参与比较。
 *  12. DXBC 的链接：位置号与分量号与 DXIL 的同形管线逐项相同。
 *  13. DXBC 的插值方式：翻译库按令牌流的声明发插值修饰（五种模式各一份语料）。
 *  14. 两段的字节码种类不同时照链接，两侧按寄存器与分量对位。
 *  15. 开发板实测的像素着色器（探针的 gsh_ps_sampleindex）与它的签名条目：输入
 *      SV_SampleIndex 不占寄存器，条目的 Register 是 0xffffffff；链接成功，翻译后
 *      是 SampleId 内建变量。
 *  16. 像素输入的系统值各一项（SV_Position、SV_IsFrontFace、SV_PrimitiveID 与
 *      SV_SampleIndex）：都记作系统值，不计入对上与未写的计数。
 *  17. 带用户语义的顶点与像素对：译出的 Location 与 Component 等于 DXIL 元数据的
 *      起始行与起始列。
 *  18. 像素着色器读 SV_ClipDistance0：系统值检查放行，翻译出 ClipDistance 输入。
 *  19. 顶点→几何→像素三段：顶点输出对几何输入、几何输出对像素输入，两段的
 *      统计各记一份，几何段的那份译出 Geometry 执行模型与 3 个输出顶点；几何
 *      输出少一项像素读的输入时按现有规则计数并写一行；几何段为空时与两段的
 *      链接结果相同；种类不符时拒绝。
 *  20. 顶点→外壳→域→像素四段（D12-GTS-TESS，语料 gfx_vs_patch、
 *      gfx_hs_patch_consts 与 gfx_ds_patch_consts 的 dumpbin 签名表）：外壳键
 *      记控制点输入与输出加补丁常量输出，域键记控制点输入与输出加补丁常量
 *      输入；补丁位置偏移按外壳控制点输出签名"寄存器 + 1"的最大值取 3，与
 *      翻译库对同一语料取出并交入域段的偏移相同；补丁常量的两个用户量位置号
 *      是寄存器加偏移，细分因子与内因子是系统值，不占位置号、不计入统计；
 *      译出的 Location 与 Component 和两份键的表逐项相同。
 *  21. 加几何段的五段链接：域输出对几何输入，域输出寄存器 1 只有 xy 时几何
 *      读的 zw 计一次未写并写一行；几何输出对像素输入仍然对位。
 *  22. 外壳控制点输出少一个域段读的分量：按现有规则计一次未写并写一行，
 *      寄存器仍在签名里时补丁位置偏移不变。
 *  23. 外壳与域为空时五段入口与旧入口逐字段相同；外壳与域只给一段、种类不符
 *      （顶点段当外壳段、外壳段当域段）按种类或成对拒绝。
 *
 * 日志走输出钩子，不写真实日志文件。
 * 文档：D12-GSH-LINK
 */

#include "d3d12_shader_link.h"

#include "d3d12_dxbc_corpus.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_log.h"
#include "d3d12_shader_dxil.h"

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

/* D3D10_SB_NAME 的取值（d3d12TokenizedProgramFormat.hpp）。 */
#define SV_NONE 0u
#define SV_POSITION 1u
#define SV_CLIP_DISTANCE 2u
#define SV_CULL_DISTANCE 3u

/* D3D10_SB_REGISTER_COMPONENT_FLOAT32 与
 * D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT。 */
#define COMPONENT_FLOAT32 3u
#define MIN_PRECISION_DEFAULT 0u

/* 两份着色器的 ShaderCodeHash，只用于日志行的辨识，不参与结果。 */
static const unsigned char test_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef,
   0xfe, 0xdc, 0xba, 0x98, 0x76, 0x54, 0x32, 0x10,
};

#define SINK_BYTES (64 * 1024)

static char sink_buf[SINK_BYTES];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
   d3d12_log_reset_for_test();
}

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   size_t len = strlen(sub);
   int n = 0;

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

/* 一项 DDI 签名条目。Mask 是低 4 位的分量掩码，Stream 取 0。 */
static void
set_entry(D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry, unsigned system_value,
          unsigned reg, unsigned mask)
{
   memset(entry, 0, sizeof(*entry));
   entry->SystemValue = (D3D10_SB_NAME)system_value;
   entry->Register = reg;
   entry->Mask = (BYTE)mask;
   entry->Stream = 0;
   entry->RegisterComponentType =
      (D3D10_SB_REGISTER_COMPONENT_TYPE)COMPONENT_FLOAT32;
   entry->MinPrecision =
      (D3D11_SB_OPERAND_MIN_PRECISION)MIN_PRECISION_DEFAULT;
}

/* 由语料项与两组签名副本填一份着色器信息。 */
static void
make_info(const struct d3d12_dxil_corpus_entry *e,
          const D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs, unsigned input_count,
          const D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs,
          unsigned output_count, struct d3d12_shader_info *info)
{
   memset(info, 0, sizeof(*info));
   info->kind = e->kind;
   info->code = e->code;
   info->code_size = e->size;
   memcpy(info->hash.Hash, test_hash, sizeof(info->hash.Hash));
   info->input_count = input_count;
   info->input_signature = inputs;
   info->output_count = output_count;
   info->output_signature = outputs;
}

/* 由 DXBC 语料项与两组签名副本填一份着色器信息：代码是令牌流，字节码种类
 * 记 DXBC。签名条目取语料保存的 DDI 形式（fxc 的 ISGN/OSGN 转成）。 */
static void
make_dxbc_info(const struct d3d12_dxbc_corpus_entry *e,
               struct d3d12_shader_info *info)
{
   memset(info, 0, sizeof(*info));
   info->kind = e->kind;
   info->program_version = e->program_version;
   info->bytecode = D3D12_DXBC_BYTECODE_DXBC;
   info->code = e->token;
   info->code_size = e->token_size;
   memcpy(info->hash.Hash, test_hash, sizeof(info->hash.Hash));
   info->input_count = e->input_count;
   info->input_signature = e->input_signature;
   info->output_count = e->output_count;
   info->output_signature = e->output_signature;
}

/* 译一份着色器，像素阶段的两个输出选项取键里的值。失败时记一行并返回假。 */
static int
translate(const struct d3d12_shader_info *info,
          const struct d3d12_gfx_shader_key *key,
          struct d3d12_shader_dxil_output *out)
{
   struct d3d12_dxil_program program;
   const char *reason;

   memset(out, 0, sizeof(*out));
   reason = d3d12_dxil_program_read(info->code, info->code_size, info->kind,
                                    info->hash.Hash, &program);
   if (reason != NULL) {
      fprintf(stderr, "FAIL read shader: %s\n", reason);
      fails++;
      return 0;
   }
   if (info->bytecode == D3D12_DXBC_BYTECODE_DXBC)
      reason = d3d12_shader_dxil_translate_dxbc_gfx(
         &program, info, NULL, key->dual_source_blending, key->sample_count,
         out);
   else
      reason = d3d12_shader_dxil_translate_gfx(&program, NULL,
                                               key->dual_source_blending,
                                               key->sample_count, out);
   if (reason != NULL) {
      fprintf(stderr, "FAIL translate with the link key: %s\n", reason);
      fails++;
      d3d12_shader_dxil_output_free(out);
      return 0;
   }
   return 1;
}

/* SPIR-V 的指令流里有不有把某个 id 标成 decoration 的 OpDecorate。 */
#define SPIRV_OP_DECORATE 71u
#define SPIRV_OP_ENTRY_POINT 15u
#define SPIRV_DECORATION_BUILTIN 11u
#define SPIRV_DECORATION_FLAT 14u
#define SPIRV_DECORATION_NO_PERSPECTIVE 13u
#define SPIRV_DECORATION_CENTROID 16u
#define SPIRV_DECORATION_SAMPLE 17u
#define SPIRV_DECORATION_LOCATION 30u
#define SPIRV_DECORATION_COMPONENT 31u
#define SPIRV_BUILTIN_POSITION 0u
#define SPIRV_BUILTIN_CLIP_DISTANCE 3u
#define SPIRV_BUILTIN_CULL_DISTANCE 4u

static int
spirv_has_decoration(const void *spirv, size_t size, unsigned decoration,
                     unsigned value)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_DECORATE && wc >= 4 &&
          words[i + 2] == decoration && words[i + 3] == value)
         return 1;
      i += wc;
   }
   return 0;
}

/* 指令流里有没有任意一个变量带某个装饰。 */
static int
spirv_uses_decoration(const void *spirv, size_t size, unsigned decoration)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_DECORATE && wc >= 3 &&
          words[i + 2] == decoration)
         return 1;
      i += wc;
   }
   return 0;
}

/* OpEntryPoint（15）的执行模型是否为 model：几何阶段是 3。 */
static int
spirv_has_execution_model(const void *spirv, size_t size, unsigned model)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_ENTRY_POINT && wc >= 3 && words[i + 1] == model)
         return 1;
      i += wc;
   }
   return 0;
}

/* 第 1 项：开发板实测的 OSG1 加没有输入的像素着色器。 */
static void
case_internal_pipeline(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;

   /* 开发板日志里 OSG1 的取值：一个 SV_Position 元素，语义号 0，系统值 1，
    * 32 位浮点，寄存器 0，掩码 0xf。 */
   set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
   make_info(vs, NULL, 0, vs_out, 1, &vs_info);
   make_info(ps, NULL, 0, NULL, 0, &ps_info);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, true, &link) == NULL);
   CHECK(link.reason == NULL);
   CHECK(link.has_pixel);
   CHECK(link.vertex.stage == D3D12_GFX_SHADER_VERTEX);
   CHECK(link.vertex.point_topology);
   CHECK(link.vertex.input_count == 0);
   CHECK(link.vertex.output_count == 1);
   CHECK(link.vertex.output[0].system_value == SV_POSITION);
   CHECK(link.vertex.output[0].reg == 0);
   CHECK(link.vertex.output[0].mask == 0xfu);
   CHECK(link.vertex.output[0].register_component_type == COMPONENT_FLOAT32);
   CHECK(link.vertex.output[0].min_precision == MIN_PRECISION_DEFAULT);
   /* 系统值不经位置号表。 */
   CHECK(link.vertex.output[0].location == 0);
   CHECK(link.vertex.output[0].component == 0);
   CHECK(link.pixel.stage == D3D12_GFX_SHADER_PIXEL);
   CHECK(link.pixel.input_count == 0);
   CHECK(link.pixel.output_count == 0);
   CHECK(link.linked_inputs == 0);
   CHECK(link.unwritten_inputs == 0);

   if (translate(&vs_info, &link.vertex, &out)) {
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_BUILTIN,
                                 SPIRV_BUILTIN_POSITION));
      printf("internal: vertex output SV_Position is the Position builtin\n");
   }
   d3d12_shader_dxil_output_free(&out);
   if (translate(&ps_info, &link.pixel, &out)) {
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_LOCATION, 0));
      printf("internal: pixel without inputs translated, SV_Target0 at "
             "location 0\n");
   }
   d3d12_shader_dxil_output_free(&out);
}

/* 第 2 项：顶点输出两个插值量，像素声明两项只读一项。 */
static void
case_two_outputs_one_read(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[3];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;

   /* 两份着色器的 dumpbin 签名：SV_Position 在寄存器 0，TEXCOORD0 在寄存器 1
    * 的 xy，TEXCOORD1 在寄存器 1 的 zw。 */
   set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
   set_entry(&vs_out[1], SV_NONE, 1, 0x3);
   set_entry(&vs_out[2], SV_NONE, 1, 0xc);
   set_entry(&ps_in[0], SV_POSITION, 0, 0xf);
   set_entry(&ps_in[1], SV_NONE, 1, 0x3);
   set_entry(&ps_in[2], SV_NONE, 1, 0xc);
   make_info(vs, NULL, 0, vs_out, 3, &vs_info);
   make_info(ps, ps_in, 3, NULL, 0, &ps_info);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &link) == NULL);
   CHECK(link.vertex.output_count == 3);
   CHECK(link.pixel.input_count == 3);
   CHECK(link.vertex.output[1].location == 1);
   CHECK(link.vertex.output[1].component == 0);
   CHECK(link.vertex.output[2].location == 1);
   CHECK(link.vertex.output[2].component == 2);
   CHECK(link.pixel.input[1].location == 1);
   CHECK(link.pixel.input[1].component == 0);
   CHECK(link.pixel.input[2].location == 1);
   CHECK(link.pixel.input[2].component == 2);
   CHECK(link.linked_inputs == 2);
   CHECK(link.unwritten_inputs == 0);
   CHECK(sink_count("pixel input") == 0);

   if (translate(&vs_info, &link.vertex, &out)) {
      /* 寄存器 1 的第二项落在分量 2。 */
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_LOCATION, 1));
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_COMPONENT, 2));
      printf("two outputs: vertex writes location 1 components 0 and 2\n");
   }
   d3d12_shader_dxil_output_free(&out);
   if (translate(&ps_info, &link.pixel, &out)) {
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_LOCATION, 1));
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_COMPONENT, 2));
      printf("two outputs: pixel reads location 1 components 0 and 2\n");
   }
   d3d12_shader_dxil_output_free(&out);
}

/* 第 3 项：像素多一项顶点输出里没有的输入。 */
static void
case_zero_filled_input(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[4];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_THREE];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;

   set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
   set_entry(&vs_out[1], SV_NONE, 1, 0x3);
   set_entry(&vs_out[2], SV_NONE, 1, 0xc);
   set_entry(&ps_in[0], SV_POSITION, 0, 0xf);
   set_entry(&ps_in[1], SV_NONE, 1, 0x3);
   set_entry(&ps_in[2], SV_NONE, 1, 0xc);
   /* TEXCOORD2 在寄存器 2，顶点输出里没有这一项。 */
   set_entry(&ps_in[3], SV_NONE, 2, 0x3);
   make_info(vs, NULL, 0, vs_out, 3, &vs_info);
   make_info(ps, ps_in, 4, NULL, 0, &ps_info);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &link) == NULL);
   CHECK(link.vertex.output_count == 3);
   CHECK(link.pixel.input_count == 4);
   CHECK(link.linked_inputs == 2);
   CHECK(link.unwritten_inputs == 1);
   CHECK(link.pixel.input[3].reg == 2);
   CHECK(link.pixel.input[3].location == 2);
   CHECK(link.pixel.input[3].component == 0);
   CHECK(sink_count("pixel input 3 at register 2") == 1);
   CHECK(sink_count("its value is undefined by the D3D rule") == 1);
   printf("unwritten: TEXCOORD2 at register 2 has no vertex output, one "
          "line written\n");

   /* 未写的输入仍按寄存器号译，像素着色器仍然译出。 */
   if (translate(&ps_info, &link.pixel, &out)) {
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_LOCATION, 2));
      printf("unwritten: pixel shader translated with location 2\n");
   }
   d3d12_shader_dxil_output_free(&out);
}

/* 第 4 项：带裁剪与剔除距离的顶点着色器。 */
static void
case_clip_distance(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[3];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_CLIP];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;

   /* SV_ClipDistance 与 SV_CullDistance 各一个分量，同在寄存器 1 的 xy 与 zw。 */
   set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
   set_entry(&vs_out[1], SV_CLIP_DISTANCE, 1, 0x1);
   set_entry(&vs_out[2], SV_CULL_DISTANCE, 1, 0x2);
   make_info(vs, NULL, 0, vs_out, 3, &vs_info);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, NULL, false, &link) == NULL);
   CHECK(!link.has_pixel);
   CHECK(link.vertex.output_count == 3);
   CHECK(link.vertex.output[1].system_value == SV_CLIP_DISTANCE);
   CHECK(link.vertex.output[2].system_value == SV_CULL_DISTANCE);
   /* 系统值不经位置号。 */
   CHECK(link.vertex.output[1].location == 0);

   if (translate(&vs_info, &link.vertex, &out)) {
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_BUILTIN,
                                 SPIRV_BUILTIN_CLIP_DISTANCE));
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_BUILTIN,
                                 SPIRV_BUILTIN_CULL_DISTANCE));
      printf("clip: SV_ClipDistance and SV_CullDistance are builtins\n");
   }
   d3d12_shader_dxil_output_free(&out);
}

/* 第 5 项：五种插值方式各一项。 */
static void
case_interpolation_modes(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[6];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[6];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_MODES];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_INTERP_MODES];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;
   unsigned i;

   /* 两份着色器的 dumpbin 签名：位置在寄存器 0，五个插值量各占寄存器 1～5。 */
   set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
   set_entry(&vs_out[1], SV_NONE, 1, 0x3);
   set_entry(&vs_out[2], SV_NONE, 2, 0x7);
   set_entry(&vs_out[3], SV_NONE, 3, 0x3);
   set_entry(&vs_out[4], SV_NONE, 4, 0x3);
   set_entry(&vs_out[5], SV_NONE, 5, 0x3);
   for (i = 0; i < 6; i++)
      ps_in[i] = vs_out[i];
   make_info(vs, NULL, 0, vs_out, 6, &vs_info);
   make_info(ps, ps_in, 6, NULL, 0, &ps_info);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &link) == NULL);
   CHECK(link.vertex.output_count == 6);
   CHECK(link.pixel.input_count == 6);
   CHECK(link.linked_inputs == 5);
   CHECK(link.unwritten_inputs == 0);
   /* 线性、无插值、无透视、质心、按采样：键里不记插值方式，翻译库按 DXIL 元数据
    * 发出修饰（下面逐项核对译出的 SPIR-V）。两侧位置号逐项相同。 */
   for (i = 1; i < 6; i++)
      CHECK(link.pixel.input[i].location == link.vertex.output[i].location);

   if (translate(&vs_info, &link.vertex, &out)) {
      CHECK(spirv_uses_decoration(out.spirv, out.spirv_size,
                                  SPIRV_DECORATION_FLAT));
      CHECK(spirv_uses_decoration(out.spirv, out.spirv_size,
                                  SPIRV_DECORATION_NO_PERSPECTIVE));
      CHECK(spirv_uses_decoration(out.spirv, out.spirv_size,
                                  SPIRV_DECORATION_CENTROID));
      CHECK(spirv_uses_decoration(out.spirv, out.spirv_size,
                                  SPIRV_DECORATION_SAMPLE));
      printf("interpolation: vertex outputs carry four decorations\n");
   }
   d3d12_shader_dxil_output_free(&out);
   if (translate(&ps_info, &link.pixel, &out)) {
      CHECK(spirv_uses_decoration(out.spirv, out.spirv_size,
                                  SPIRV_DECORATION_FLAT));
      CHECK(spirv_uses_decoration(out.spirv, out.spirv_size,
                                  SPIRV_DECORATION_NO_PERSPECTIVE));
      CHECK(spirv_uses_decoration(out.spirv, out.spirv_size,
                                  SPIRV_DECORATION_CENTROID));
      CHECK(spirv_uses_decoration(out.spirv, out.spirv_size,
                                  SPIRV_DECORATION_SAMPLE));
      printf("interpolation: pixel inputs carry four decorations\n");
   }
   d3d12_shader_dxil_output_free(&out);
}

/* 第 7 项：表项超过 32 项的拒绝。 */
static void
case_table_full(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[33];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[33];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   unsigned i;

   for (i = 0; i < 33; i++) {
      set_entry(&vs_out[i], SV_NONE, i, 0x3);
      set_entry(&ps_in[i], SV_NONE, i, 0x3);
   }
   make_info(vs, NULL, 0, vs_out, 33, &vs_info);
   make_info(ps, ps_in, 33, NULL, 0, &ps_info);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &link) != NULL);
   CHECK(link.reason != NULL);
   CHECK(strstr(link.reason, "vertex output signature has 33") != NULL);
   CHECK(strstr(link.reason, "exceeds 32") != NULL);
   CHECK(link.vertex.output_count == 0);
   CHECK(sink_count("vertex output signature has 33") == 1);

   /* 像素输入 33 项：顶点输出取一项合法的，好走到像素这一侧。 */
   {
      D3D12DDIARG_SIGNATURE_ENTRY_0012 one;

      set_entry(&one, SV_POSITION, 0, 0xf);
      make_info(vs, NULL, 0, &one, 1, &vs_info);
   }
   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &link) != NULL);
   CHECK(strstr(link.reason, "pixel input signature has 33") != NULL);
   CHECK(link.pixel.input_count == 0);
   CHECK(sink_count("pixel input signature has 33") == 1);
   printf("table full: 33 vertex outputs and 33 pixel inputs are rejected\n");
}

/* 第 8 项：没有像素着色器的管线。 */
static void
case_no_pixel(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;

   set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
   make_info(vs, NULL, 0, vs_out, 1, &vs_info);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, NULL, true, &link) == NULL);
   CHECK(!link.has_pixel);
   CHECK(link.pixel.input_count == 0);
   CHECK(link.pixel.output_count == 0);
   CHECK(link.pixel.stage == D3D12_GFX_SHADER_PIXEL);
   CHECK(link.pixel.point_topology);
   CHECK(link.linked_inputs == 0 && link.unwritten_inputs == 0);
   if (translate(&vs_info, &link.vertex, &out))
      printf("no pixel: the vertex key alone is enough\n");
   d3d12_shader_dxil_output_free(&out);
}

/* 第 9 项：种类不符与空参数的拒绝。 */
static void
case_reject(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 one;
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION];
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info cs_info;
   struct d3d12_shader_link_result link;

   set_entry(&one, SV_POSITION, 0, 0xf);
   make_info(vs, NULL, 0, &one, 1, &vs_info);
   make_info(cs, NULL, 0, NULL, 0, &cs_info);

   CHECK(strcmp(d3d12_shader_link_gfx(&vs_info, NULL, false, NULL),
                "output=NULL") == 0);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(NULL, NULL, false, &link) != NULL);
   CHECK(strstr(link.reason, "hVertexShader=NULL") != NULL);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(&cs_info, NULL, false, &link) != NULL);
   CHECK(strstr(link.reason, "kind=5 is not vertex (1)") != NULL);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &vs_info, false, &link) != NULL);
   CHECK(strstr(link.reason, "kind=1 is not pixel (0)") != NULL);
   printf("reject: NULL vertex, compute as vertex, vertex as pixel\n");
}

/* 第 10 项：DDI 签名是并集，带一项着色器没有的输出照样算完。 */
static void
case_union_signature(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[2];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;

   /* 第二项在着色器的签名里没有：键照 DDI 条目记，位置号仍取寄存器号。 */
   set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
   set_entry(&vs_out[1], SV_NONE, 3, 0x3);
   make_info(vs, NULL, 0, vs_out, 2, &vs_info);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, NULL, false, &link) == NULL);
   CHECK(link.vertex.output_count == 2);
   CHECK(link.vertex.output[0].system_value == SV_POSITION);
   CHECK(link.vertex.output[1].reg == 3);
   CHECK(link.vertex.output[1].location == 3);
   if (translate(&vs_info, &link.vertex, &out))
      printf("union: an output the shader does not write is still counted\n");
   d3d12_shader_dxil_output_free(&out);
}

/* 第 11 项：同一份输入算两次相同，点拓扑与表项参与比较。 */
static void
case_key_equal(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[3];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result a;
   struct d3d12_shader_link_result b;
   struct d3d12_shader_link_result point;
   unsigned i;

   set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
   set_entry(&vs_out[1], SV_NONE, 1, 0x3);
   set_entry(&vs_out[2], SV_NONE, 1, 0xc);
   for (i = 0; i < 3; i++)
      ps_in[i] = vs_out[i];
   make_info(vs, NULL, 0, vs_out, 3, &vs_info);
   make_info(ps, ps_in, 3, NULL, 0, &ps_info);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &a) == NULL);
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &b) == NULL);
   CHECK(d3d12_gfx_shader_key_equal(&a.vertex, &b.vertex));
   CHECK(d3d12_gfx_shader_key_equal(&a.pixel, &b.pixel));
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, true, &point) == NULL);
   CHECK(!d3d12_gfx_shader_key_equal(&a.vertex, &point.vertex));
   CHECK(!d3d12_gfx_shader_key_equal(&a.pixel, &point.pixel));
   b.pixel.input[1].location = 7;
   CHECK(!d3d12_gfx_shader_key_equal(&a.pixel, &b.pixel));
   printf("key equal: repeated links match, topology and table entries take "
          "part\n");
}

/* 第 12 项：DXBC 的链接。键只取 DDI 签名条目，位置号与分量号与 DXIL 的同形
 * 管线相同。 */
static void
case_dxbc_link(void)
{
   const struct d3d12_dxbc_corpus_entry *vs =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_0_INTERP_TWO];
   const struct d3d12_dxbc_corpus_entry *ps =
      &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0_READ_ONE];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_link_result dxil_link;
   unsigned i;

   make_dxbc_info(vs, &vs_info);
   make_dxbc_info(ps, &ps_info);
   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &link) == NULL);
   CHECK(link.vertex.output_count == 3);
   CHECK(link.pixel.input_count == 3);
   CHECK(link.linked_inputs == 2);
   CHECK(link.unwritten_inputs == 0);
   CHECK(link.vertex.output[0].system_value == SV_POSITION);
   CHECK(link.vertex.output[1].location == 1 && link.vertex.output[1].component == 0);
   CHECK(link.vertex.output[2].location == 1 && link.vertex.output[2].component == 2);
   CHECK(link.pixel.input[1].location == 1 && link.pixel.input[1].component == 0);
   CHECK(link.pixel.input[2].location == 1 && link.pixel.input[2].component == 2);
   printf("dxbc link: locations 1/1 components 0/2\n");

   /* 同形的 DXIL 管线：位置号与分量号逐项相同。 */
   {
      D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[3];
      D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[3];
      struct d3d12_shader_info dxil_vs_info;
      struct d3d12_shader_info dxil_ps_info;

      set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
      set_entry(&vs_out[1], SV_NONE, 1, 0x3);
      set_entry(&vs_out[2], SV_NONE, 1, 0xc);
      for (i = 0; i < 3; i++)
         ps_in[i] = vs_out[i];
      make_info(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO], NULL, 0,
                vs_out, 3, &dxil_vs_info);
      make_info(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE], ps_in, 3,
                NULL, 0, &dxil_ps_info);
      CHECK(d3d12_shader_link_gfx(&dxil_vs_info, &dxil_ps_info, false,
                                  &dxil_link) == NULL);
      CHECK(dxil_link.vertex.output_count == link.vertex.output_count);
      CHECK(dxil_link.pixel.input_count == link.pixel.input_count);
      for (i = 0; i < link.vertex.output_count; i++) {
         CHECK(dxil_link.vertex.output[i].location ==
               link.vertex.output[i].location);
         CHECK(dxil_link.vertex.output[i].component ==
               link.vertex.output[i].component);
      }
      for (i = 0; i < link.pixel.input_count; i++) {
         CHECK(dxil_link.pixel.input[i].location ==
               link.pixel.input[i].location);
         CHECK(dxil_link.pixel.input[i].component ==
               link.pixel.input[i].component);
      }
      printf("dxbc link: the position table equals the DXIL same-shape "
             "pipeline\n");
   }
}

/* 第 13 项：DXBC 的插值方式。键里不记插值方式；翻译库从令牌流的
 * dcl_input_ps 声明发插值修饰：无插值是 Flat，质心是 Centroid，无透视是
 * NoPerspective，按采样是 Sample，线性不带修饰。 */
static void
case_dxbc_interpolation(void)
{
   static const struct {
      enum d3d12_dxbc_corpus_id id;
      unsigned decoration; /* 0 表示不带这四种修饰中的任何一种 */
   } cases[] = {
      { D3D12_DXBC_CORPUS_PS_5_0_INTERP_LINEAR, 0 },
      { D3D12_DXBC_CORPUS_PS_5_0_INTERP_NONE, SPIRV_DECORATION_FLAT },
      { D3D12_DXBC_CORPUS_PS_5_0_INTERP_CENTROID, SPIRV_DECORATION_CENTROID },
      { D3D12_DXBC_CORPUS_PS_5_0_INTERP_NOPERSPECTIVE,
        SPIRV_DECORATION_NO_PERSPECTIVE },
      { D3D12_DXBC_CORPUS_PS_5_0_INTERP_SAMPLE, SPIRV_DECORATION_SAMPLE },
   };
   static const unsigned all[4] = {
      SPIRV_DECORATION_FLAT, SPIRV_DECORATION_CENTROID,
      SPIRV_DECORATION_NO_PERSPECTIVE, SPIRV_DECORATION_SAMPLE,
   };
   struct d3d12_shader_info vs_info;
   unsigned i;
   unsigned j;

   make_dxbc_info(&d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_0], &vs_info);
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct d3d12_shader_info ps_info;
      struct d3d12_shader_link_result link;
      struct d3d12_shader_dxil_output out;

      make_dxbc_info(&d3d12_dxbc_corpus[cases[i].id], &ps_info);
      sink_reset();
      CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &link) == NULL);
      CHECK(link.pixel.input_count == 1);
      if (!translate(&ps_info, &link.pixel, &out))
         continue;
      for (j = 0; j < 4; j++) {
         CHECK(spirv_uses_decoration(out.spirv, out.spirv_size, all[j]) ==
               (all[j] == cases[i].decoration));
      }
      printf("dxbc interpolation %s: decoration %u\n",
             d3d12_dxbc_corpus[cases[i].id].name, cases[i].decoration);
      d3d12_shader_dxil_output_free(&out);
   }
}

/* 第 14 项：两段的字节码种类不同时照链接，两侧按寄存器与分量对位。 */
static void
case_dxbc_mixed(void)
{
   struct d3d12_shader_info dxbc_vs;
   struct d3d12_shader_info dxbc_ps;
   struct d3d12_shader_info dxil_ps;
   struct d3d12_shader_link_result link;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[3];
   unsigned i;

   make_dxbc_info(&d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_0_INTERP_TWO],
                  &dxbc_vs);
   make_dxbc_info(&d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_PS_5_0_READ_ONE],
                  &dxbc_ps);

   /* DXBC 顶点加 DXIL 像素：像素的签名副本按 DXIL 语料的 dumpbin 形状给。 */
   set_entry(&ps_in[0], SV_POSITION, 0, 0xf);
   set_entry(&ps_in[1], SV_NONE, 1, 0x3);
   set_entry(&ps_in[2], SV_NONE, 1, 0xc);
   make_info(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE], ps_in, 3,
             NULL, 0, &dxil_ps);
   sink_reset();
   CHECK(d3d12_shader_link_gfx(&dxbc_vs, &dxil_ps, false, &link) == NULL);
   CHECK(link.linked_inputs == 2);
   CHECK(link.unwritten_inputs == 0);
   for (i = 1; i < 3; i++) {
      CHECK(link.vertex.output[i].location == link.pixel.input[i].location);
      CHECK(link.vertex.output[i].component == link.pixel.input[i].component);
   }
   printf("dxbc + dxil: linked by register and component\n");

   /* DXIL 顶点加 DXBC 像素：方向相反，位置号照样对上。 */
   {
      D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[3];
      struct d3d12_shader_info dxil_vs;

      set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
      set_entry(&vs_out[1], SV_NONE, 1, 0x3);
      set_entry(&vs_out[2], SV_NONE, 1, 0xc);
      make_info(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO], NULL, 0,
                vs_out, 3, &dxil_vs);
      sink_reset();
      CHECK(d3d12_shader_link_gfx(&dxil_vs, &dxbc_ps, false, &link) == NULL);
      CHECK(link.linked_inputs == 2);
      for (i = 1; i < 3; i++) {
         CHECK(link.vertex.output[i].location == link.pixel.input[i].location);
         CHECK(link.vertex.output[i].component == link.pixel.input[i].component);
      }
      printf("dxil + dxbc: linked by register and component\n");
   }
}

/* D3D10_SB_NAME 里像素输入的三个系统值与无寄存器的寄存器号。无寄存器的条目
 * 由运行时给 Register=0xffffffff（开发板实测）。 */
#define SV_PRIMITIVE_ID 7u
#define SV_IS_FRONT_FACE 9u
#define SV_SAMPLE_INDEX 10u
#define REGISTER_NONE 0xffffffffu
#define COMPONENT_UINT32 1u
#define SPIRV_BUILTIN_SAMPLE_ID 18u

/* 开发板实测的像素着色器：探针 -gsh 的 gsh_ps_sampleindex，运行时交给驱动的
 * DXIL 程序，1240 字节，ShaderCodeHash f0258444c7fd85406d2d36144269c0fd。输入
 * 只有 SV_SampleIndex 一项，它不占寄存器。 */
static const unsigned char board_ps_sampleindex_code[] = {
   0x60, 0x00, 0x00, 0x00, 0x36, 0x01, 0x00, 0x00, 0x44, 0x58, 0x49, 0x4c,
   0x00, 0x01, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0xc0, 0x04, 0x00, 0x00,
   0x42, 0x43, 0xc0, 0xde, 0x21, 0x0c, 0x00, 0x00, 0x2d, 0x01, 0x00, 0x00,
   0x0b, 0x82, 0x20, 0x00, 0x02, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
   0x07, 0x81, 0x23, 0x91, 0x41, 0xc8, 0x04, 0x49, 0x06, 0x10, 0x32, 0x39,
   0x92, 0x01, 0x84, 0x0c, 0x25, 0x05, 0x08, 0x19, 0x1e, 0x04, 0x8b, 0x62,
   0x80, 0x10, 0x45, 0x02, 0x42, 0x92, 0x0b, 0x42, 0x84, 0x10, 0x32, 0x14,
   0x38, 0x08, 0x18, 0x4b, 0x0a, 0x32, 0x42, 0x88, 0x48, 0x90, 0x14, 0x20,
   0x43, 0x46, 0x88, 0xa5, 0x00, 0x19, 0x32, 0x42, 0xe4, 0x48, 0x0e, 0x90,
   0x11, 0x22, 0xc4, 0x50, 0x41, 0x51, 0x81, 0x8c, 0xe1, 0x83, 0xe5, 0x8a,
   0x04, 0x21, 0x46, 0x06, 0x51, 0x18, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,
   0x1b, 0x8c, 0xe0, 0xff, 0xff, 0xff, 0xff, 0x07, 0x40, 0x02, 0xa8, 0x0d,
   0x84, 0xf0, 0xff, 0xff, 0xff, 0xff, 0x03, 0x20, 0x01, 0x00, 0x00, 0x00,
   0x49, 0x18, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x13, 0x82, 0x60, 0x42,
   0x20, 0x00, 0x00, 0x00, 0x89, 0x20, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00,
   0x32, 0x22, 0x08, 0x09, 0x20, 0x64, 0x85, 0x04, 0x13, 0x22, 0xa4, 0x84,
   0x04, 0x13, 0x22, 0xe3, 0x84, 0xa1, 0x90, 0x14, 0x12, 0x4c, 0x88, 0x8c,
   0x0b, 0x84, 0x84, 0x4c, 0x10, 0x30, 0x23, 0x00, 0x25, 0x00, 0x8a, 0x39,
   0x02, 0x30, 0x28, 0xc2, 0x0c, 0xd1, 0x1c, 0x01, 0x32, 0x03, 0x50, 0x0c,
   0x98, 0x19, 0x3b, 0xc2, 0x81, 0x80, 0x14, 0x18, 0x00, 0x00, 0x00, 0x00,
   0x13, 0x14, 0x72, 0xc0, 0x87, 0x74, 0x60, 0x87, 0x36, 0x68, 0x87, 0x79,
   0x68, 0x03, 0x72, 0xc0, 0x87, 0x0d, 0xaf, 0x50, 0x0e, 0x6d, 0xd0, 0x0e,
   0x7a, 0x50, 0x0e, 0x6d, 0x00, 0x0f, 0x7a, 0x30, 0x07, 0x72, 0xa0, 0x07,
   0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x71, 0xa0, 0x07, 0x73, 0x20, 0x07,
   0x6d, 0x90, 0x0e, 0x78, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e,
   0x71, 0x60, 0x07, 0x7a, 0x30, 0x07, 0x72, 0xd0, 0x06, 0xe9, 0x30, 0x07,
   0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x76, 0x40, 0x07,
   0x7a, 0x60, 0x07, 0x74, 0xd0, 0x06, 0xe6, 0x10, 0x07, 0x76, 0xa0, 0x07,
   0x73, 0x20, 0x07, 0x6d, 0x60, 0x0e, 0x73, 0x20, 0x07, 0x7a, 0x30, 0x07,
   0x72, 0xd0, 0x06, 0xe6, 0x60, 0x07, 0x74, 0xa0, 0x07, 0x76, 0x40, 0x07,
   0x6d, 0xe0, 0x0e, 0x78, 0xa0, 0x07, 0x71, 0x60, 0x07, 0x7a, 0x30, 0x07,
   0x72, 0xa0, 0x07, 0x76, 0x40, 0x07, 0x43, 0x9e, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x86, 0x3c, 0x04, 0x10, 0x00,
   0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x79, 0x10, 0x20,
   0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc8, 0x02, 0x01,
   0x0c, 0x00, 0x00, 0x00, 0x32, 0x1e, 0x98, 0x14, 0x19, 0x11, 0x4c, 0x90,
   0x8c, 0x09, 0x26, 0x47, 0xc6, 0x04, 0x43, 0x9a, 0x12, 0x18, 0x01, 0x28,
   0x88, 0x62, 0xa8, 0x81, 0x32, 0x28, 0x0f, 0xb2, 0x52, 0x28, 0x8c, 0x12,
   0xa8, 0x81, 0x92, 0x28, 0x90, 0x11, 0x80, 0x42, 0xa0, 0x1d, 0x4b, 0x00,
   0x08, 0x00, 0x00, 0x00, 0x79, 0x18, 0x00, 0x00, 0x47, 0x00, 0x00, 0x00,
   0x1a, 0x03, 0x4c, 0x90, 0x46, 0x02, 0x13, 0x44, 0x8f, 0x0c, 0x6f, 0xec,
   0xed, 0x4d, 0x0c, 0x24, 0xc6, 0x05, 0xc7, 0x45, 0xa6, 0x06, 0x46, 0xc6,
   0x25, 0x26, 0x06, 0x04, 0x45, 0x66, 0x26, 0x27, 0x47, 0x26, 0xa6, 0x46,
   0x46, 0x26, 0x65, 0x43, 0x10, 0x4c, 0x10, 0x86, 0x61, 0x82, 0x30, 0x10,
   0x1b, 0x84, 0x81, 0x98, 0x20, 0x0c, 0xc5, 0x06, 0x61, 0x30, 0x28, 0xc0,
   0xcd, 0x4d, 0x10, 0x06, 0x63, 0xc3, 0x80, 0x24, 0xc4, 0x04, 0x61, 0x91,
   0x36, 0x04, 0xcb, 0x04, 0x41, 0x00, 0x48, 0xb4, 0x85, 0xa5, 0xb9, 0xd1,
   0x99, 0xb2, 0xfa, 0x9a, 0x0a, 0x6b, 0x83, 0x63, 0x2b, 0x4b, 0x72, 0x23,
   0x2b, 0xc3, 0x9b, 0x20, 0x18, 0xca, 0x04, 0xc1, 0x58, 0x36, 0x04, 0xc4,
   0x04, 0xc1, 0x60, 0x26, 0x08, 0xc3, 0x31, 0x41, 0x30, 0x9a, 0x0d, 0x0b,
   0xf1, 0x40, 0x91, 0x34, 0x0d, 0x13, 0x55, 0x01, 0x1b, 0x02, 0x8b, 0xc9,
   0x94, 0xd5, 0x17, 0x55, 0x98, 0xdc, 0x59, 0x19, 0xdd, 0x04, 0xc1, 0x70,
   0x26, 0x08, 0xc6, 0x33, 0x41, 0x30, 0xa0, 0x09, 0x82, 0x11, 0x4d, 0x10,
   0x06, 0x64, 0x82, 0x30, 0x24, 0x1b, 0x84, 0xce, 0xdb, 0xb0, 0x10, 0x58,
   0xa6, 0x49, 0xdb, 0xc0, 0x11, 0xdb, 0xb7, 0x21, 0x00, 0x83, 0x0d, 0xc3,
   0x15, 0x06, 0xc0, 0x86, 0xa2, 0x71, 0xc4, 0x00, 0x00, 0xaa, 0xb0, 0xb1,
   0xd9, 0xb5, 0xb9, 0xa4, 0x91, 0x95, 0xb9, 0xd1, 0x4d, 0x09, 0x82, 0x2a,
   0x64, 0x78, 0x2e, 0x76, 0x65, 0x72, 0x73, 0x69, 0x6f, 0x6e, 0x53, 0x02,
   0xa2, 0x09, 0x19, 0x9e, 0x8b, 0x5d, 0x18, 0x9b, 0x5d, 0x99, 0xdc, 0x94,
   0xc0, 0xa8, 0x43, 0x86, 0xe7, 0x32, 0x87, 0x16, 0x46, 0x56, 0x26, 0xd7,
   0xf4, 0x46, 0x56, 0xc6, 0x36, 0x25, 0x48, 0xea, 0x90, 0xe1, 0xb9, 0xd8,
   0xa5, 0x95, 0xdd, 0x25, 0x91, 0x4d, 0xd1, 0x85, 0xd1, 0x95, 0x4d, 0x09,
   0x96, 0x3a, 0x64, 0x78, 0x2e, 0x65, 0x6e, 0x74, 0x72, 0x79, 0x50, 0x6f,
   0x69, 0x6e, 0x74, 0x73, 0x53, 0x02, 0x31, 0x00, 0x79, 0x18, 0x00, 0x00,
   0x4c, 0x00, 0x00, 0x00, 0x33, 0x08, 0x80, 0x1c, 0xc4, 0xe1, 0x1c, 0x66,
   0x14, 0x01, 0x3d, 0x88, 0x43, 0x38, 0x84, 0xc3, 0x8c, 0x42, 0x80, 0x07,
   0x79, 0x78, 0x07, 0x73, 0x98, 0x71, 0x0c, 0xe6, 0x00, 0x0f, 0xed, 0x10,
   0x0e, 0xf4, 0x80, 0x0e, 0x33, 0x0c, 0x42, 0x1e, 0xc2, 0xc1, 0x1d, 0xce,
   0xa1, 0x1c, 0x66, 0x30, 0x05, 0x3d, 0x88, 0x43, 0x38, 0x84, 0x83, 0x1b,
   0xcc, 0x03, 0x3d, 0xc8, 0x43, 0x3d, 0x8c, 0x03, 0x3d, 0xcc, 0x78, 0x8c,
   0x74, 0x70, 0x07, 0x7b, 0x08, 0x07, 0x79, 0x48, 0x87, 0x70, 0x70, 0x07,
   0x7a, 0x70, 0x03, 0x76, 0x78, 0x87, 0x70, 0x20, 0x87, 0x19, 0xcc, 0x11,
   0x0e, 0xec, 0x90, 0x0e, 0xe1, 0x30, 0x0f, 0x6e, 0x30, 0x0f, 0xe3, 0xf0,
   0x0e, 0xf0, 0x50, 0x0e, 0x33, 0x10, 0xc4, 0x1d, 0xde, 0x21, 0x1c, 0xd8,
   0x21, 0x1d, 0xc2, 0x61, 0x1e, 0x66, 0x30, 0x89, 0x3b, 0xbc, 0x83, 0x3b,
   0xd0, 0x43, 0x39, 0xb4, 0x03, 0x3c, 0xbc, 0x83, 0x3c, 0x84, 0x03, 0x3b,
   0xcc, 0xf0, 0x14, 0x76, 0x60, 0x07, 0x7b, 0x68, 0x07, 0x37, 0x68, 0x87,
   0x72, 0x68, 0x07, 0x37, 0x80, 0x87, 0x70, 0x90, 0x87, 0x70, 0x60, 0x07,
   0x76, 0x28, 0x07, 0x76, 0xf8, 0x05, 0x76, 0x78, 0x87, 0x77, 0x80, 0x87,
   0x5f, 0x08, 0x87, 0x71, 0x18, 0x87, 0x72, 0x98, 0x87, 0x79, 0x98, 0x81,
   0x2c, 0xee, 0xf0, 0x0e, 0xee, 0xe0, 0x0e, 0xf5, 0xc0, 0x0e, 0xec, 0x30,
   0x03, 0x62, 0xc8, 0xa1, 0x1c, 0xe4, 0xa1, 0x1c, 0xcc, 0xa1, 0x1c, 0xe4,
   0xa1, 0x1c, 0xdc, 0x61, 0x1c, 0xca, 0x21, 0x1c, 0xc4, 0x81, 0x1d, 0xca,
   0x61, 0x06, 0xd6, 0x90, 0x43, 0x39, 0xc8, 0x43, 0x39, 0x98, 0x43, 0x39,
   0xc8, 0x43, 0x39, 0xb8, 0xc3, 0x38, 0x94, 0x43, 0x38, 0x88, 0x03, 0x3b,
   0x94, 0xc3, 0x2f, 0xbc, 0x83, 0x3c, 0xfc, 0x82, 0x3b, 0xd4, 0x03, 0x3b,
   0xb0, 0xc3, 0x0c, 0xc4, 0x21, 0x07, 0x7c, 0x70, 0x03, 0x7a, 0x28, 0x87,
   0x76, 0x80, 0x87, 0x19, 0xd1, 0x43, 0x0e, 0xf8, 0xe0, 0x06, 0xe4, 0x20,
   0x0e, 0xe7, 0xe0, 0x06, 0xf6, 0x10, 0x0e, 0xf2, 0xc0, 0x0e, 0xe1, 0x90,
   0x0f, 0xef, 0x50, 0x0f, 0xf4, 0x00, 0x00, 0x00, 0x71, 0x20, 0x00, 0x00,
   0x0b, 0x00, 0x00, 0x00, 0x16, 0x50, 0x0d, 0x97, 0xef, 0x3c, 0xbe, 0x04,
   0x30, 0xcf, 0x42, 0x88, 0xcd, 0x40, 0x5c, 0x3e, 0x72, 0xdb, 0x26, 0x50,
   0x0d, 0x97, 0xef, 0x3c, 0xbe, 0x34, 0x39, 0x11, 0x81, 0x52, 0xd3, 0x43,
   0x4d, 0x7e, 0x71, 0xdb, 0x06, 0x40, 0x30, 0x00, 0xd2, 0x00, 0x00, 0x00,
   0x61, 0x20, 0x00, 0x00, 0x19, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c,
   0x10, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x34, 0xa5, 0x50, 0xb4,
   0x01, 0x64, 0x45, 0x50, 0x06, 0x74, 0x63, 0x04, 0x20, 0x08, 0x82, 0xe8,
   0x37, 0x46, 0x00, 0x82, 0x20, 0x88, 0x7f, 0x00, 0x23, 0x06, 0x05, 0x00,
   0x82, 0x60, 0x40, 0x60, 0xc5, 0x05, 0x57, 0x16, 0x10, 0xf2, 0x19, 0x31,
   0x48, 0x00, 0x10, 0x04, 0x03, 0x44, 0x4b, 0x30, 0x8c, 0x09, 0x46, 0x0c,
   0x12, 0x00, 0x04, 0xc1, 0x00, 0xd1, 0x12, 0x0c, 0x83, 0x82, 0x11, 0x83,
   0x04, 0x00, 0x41, 0x30, 0x40, 0xb4, 0x04, 0xc3, 0x8e, 0x60, 0xc4, 0x20,
   0x01, 0x40, 0x10, 0x0c, 0x10, 0x2d, 0xc1, 0x30, 0x83, 0x40, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00,
};

/* dxc 编出的像素着色器（ps_6_0），输入依次是 SV_Position、TEXCOORD0（xy）、
 * SV_SampleIndex、SV_IsFrontFace 与 SV_PrimitiveID，五项都被读到：
 *
 *   float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0,
 *               uint index : SV_SampleIndex, uint cov : SV_Coverage,
 *               bool front : SV_IsFrontFace, uint prim : SV_PrimitiveID)
 *      : SV_Target
 *
 * SV_Coverage 作输入不进签名（dxc 的输入签名表里没有它）；SV_IsFrontFace 与
 * SV_PrimitiveID 各占寄存器 2 的 x 与 y；SV_SampleIndex 没有寄存器。 */
static const unsigned char dxc_ps_sysvals_code[] = {
   0x60, 0x00, 0x00, 0x00, 0x8d, 0x01, 0x00, 0x00, 0x44, 0x58, 0x49, 0x4c,
   0x00, 0x01, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x1c, 0x06, 0x00, 0x00,
   0x42, 0x43, 0xc0, 0xde, 0x21, 0x0c, 0x00, 0x00, 0x84, 0x01, 0x00, 0x00,
   0x0b, 0x82, 0x20, 0x00, 0x02, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
   0x07, 0x81, 0x23, 0x91, 0x41, 0xc8, 0x04, 0x49, 0x06, 0x10, 0x32, 0x39,
   0x92, 0x01, 0x84, 0x0c, 0x25, 0x05, 0x08, 0x19, 0x1e, 0x04, 0x8b, 0x62,
   0x80, 0x14, 0x45, 0x02, 0x42, 0x92, 0x0b, 0x42, 0xa4, 0x10, 0x32, 0x14,
   0x38, 0x08, 0x18, 0x4b, 0x0a, 0x32, 0x52, 0x88, 0x48, 0x90, 0x14, 0x20,
   0x43, 0x46, 0x88, 0xa5, 0x00, 0x19, 0x32, 0x42, 0xe4, 0x48, 0x0e, 0x90,
   0x91, 0x22, 0xc4, 0x50, 0x41, 0x51, 0x81, 0x8c, 0xe1, 0x83, 0xe5, 0x8a,
   0x04, 0x29, 0x46, 0x06, 0x51, 0x18, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,
   0x1b, 0x8c, 0xe0, 0xff, 0xff, 0xff, 0xff, 0x07, 0x40, 0x02, 0xa8, 0x0d,
   0x84, 0xf0, 0xff, 0xff, 0xff, 0xff, 0x03, 0x20, 0x01, 0x00, 0x00, 0x00,
   0x49, 0x18, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x13, 0x82, 0x60, 0x42,
   0x20, 0x00, 0x00, 0x00, 0x89, 0x20, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
   0x32, 0x22, 0x48, 0x09, 0x20, 0x64, 0x85, 0x04, 0x93, 0x22, 0xa4, 0x84,
   0x04, 0x93, 0x22, 0xe3, 0x84, 0xa1, 0x90, 0x14, 0x12, 0x4c, 0x8a, 0x8c,
   0x0b, 0x84, 0xa4, 0x4c, 0x10, 0x44, 0x23, 0x00, 0x25, 0x00, 0x14, 0xe6,
   0x08, 0xc0, 0xa0, 0x08, 0x63, 0x10, 0x99, 0x01, 0x98, 0x23, 0x40, 0x8a,
   0x61, 0xc6, 0x18, 0x67, 0x10, 0x2a, 0xc6, 0x18, 0x63, 0x9c, 0x41, 0xaa,
   0x18, 0x60, 0x8c, 0x71, 0x0c, 0xb1, 0x81, 0x80, 0x64, 0x18, 0x73, 0x04,
   0x01, 0x00, 0x00, 0x00, 0x13, 0x14, 0x72, 0xc0, 0x87, 0x74, 0x60, 0x87,
   0x36, 0x68, 0x87, 0x79, 0x68, 0x03, 0x72, 0xc0, 0x87, 0x0d, 0xaf, 0x50,
   0x0e, 0x6d, 0xd0, 0x0e, 0x7a, 0x50, 0x0e, 0x6d, 0x00, 0x0f, 0x7a, 0x30,
   0x07, 0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x71, 0xa0,
   0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x78, 0xa0, 0x07, 0x73, 0x20,
   0x07, 0x6d, 0x90, 0x0e, 0x71, 0x60, 0x07, 0x7a, 0x30, 0x07, 0x72, 0xd0,
   0x06, 0xe9, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90,
   0x0e, 0x76, 0x40, 0x07, 0x7a, 0x60, 0x07, 0x74, 0xd0, 0x06, 0xe6, 0x10,
   0x07, 0x76, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x60, 0x0e, 0x73, 0x20,
   0x07, 0x7a, 0x30, 0x07, 0x72, 0xd0, 0x06, 0xe6, 0x60, 0x07, 0x74, 0xa0,
   0x07, 0x76, 0x40, 0x07, 0x6d, 0xe0, 0x0e, 0x78, 0xa0, 0x07, 0x71, 0x60,
   0x07, 0x7a, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x76, 0x40, 0x07, 0x43, 0x9e,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x86,
   0x3c, 0x04, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x0c, 0x79, 0x08, 0x20, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x18, 0xf2, 0x20, 0x40, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x30, 0xe4, 0x51, 0x80, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x60, 0xc8, 0xc3, 0x00, 0x01, 0x20, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x40, 0x16, 0x08, 0x00, 0x10, 0x00, 0x00, 0x00,
   0x32, 0x1e, 0x98, 0x14, 0x19, 0x11, 0x4c, 0x90, 0x8c, 0x09, 0x26, 0x47,
   0xc6, 0x04, 0x43, 0x1a, 0x25, 0x30, 0x02, 0x50, 0x10, 0xc5, 0x50, 0x06,
   0x45, 0x50, 0x03, 0x85, 0x50, 0x1e, 0x74, 0x4a, 0xa2, 0x0c, 0x0a, 0x61,
   0x04, 0xa0, 0x08, 0x4a, 0xa1, 0x30, 0x4a, 0xa0, 0x06, 0x4a, 0xa3, 0x28,
   0x0a, 0x84, 0xde, 0x58, 0x8c, 0x42, 0x1c, 0x00, 0x00, 0x1c, 0x00, 0x00,
   0x1c, 0x07, 0x00, 0x00, 0x79, 0x18, 0x00, 0x00, 0x68, 0x00, 0x00, 0x00,
   0x1a, 0x03, 0x4c, 0x90, 0x46, 0x02, 0x13, 0x44, 0x8f, 0x0c, 0x6f, 0xec,
   0xed, 0x4d, 0x0c, 0x24, 0xc6, 0x05, 0xc7, 0x45, 0xa6, 0x06, 0x46, 0xc6,
   0x25, 0x26, 0x06, 0x04, 0x45, 0x66, 0x26, 0x27, 0x47, 0x26, 0xa6, 0x46,
   0x46, 0x26, 0x65, 0x43, 0x10, 0x4c, 0x10, 0x06, 0x63, 0x82, 0x30, 0x1c,
   0x1b, 0x84, 0x81, 0x98, 0x20, 0x0c, 0xc8, 0x06, 0x61, 0x30, 0x28, 0xc0,
   0xcd, 0x4d, 0x10, 0x86, 0x64, 0xc3, 0x80, 0x24, 0xc4, 0x04, 0xe1, 0xd9,
   0x36, 0x04, 0xcb, 0x04, 0x41, 0x00, 0x48, 0xb4, 0x85, 0xa5, 0xb9, 0x71,
   0x99, 0xb2, 0xfa, 0x82, 0x7a, 0x9b, 0x4b, 0xa3, 0x4b, 0x7b, 0x73, 0x9b,
   0x20, 0x1c, 0xcf, 0x04, 0xe1, 0x80, 0x36, 0x04, 0xc4, 0x04, 0xe1, 0x88,
   0x26, 0x08, 0x87, 0x34, 0x41, 0x18, 0x94, 0x0d, 0x42, 0x35, 0x6c, 0x58,
   0x88, 0x07, 0x8a, 0xa4, 0x69, 0x98, 0x08, 0xca, 0x22, 0x42, 0x55, 0x84,
   0x35, 0xf4, 0xf4, 0x24, 0x45, 0x34, 0x41, 0x38, 0xa6, 0x0d, 0xcb, 0x80,
   0x41, 0x94, 0x94, 0x0d, 0xd9, 0x40, 0x59, 0x13, 0x84, 0x61, 0xa1, 0x33,
   0x65, 0xf5, 0x35, 0x15, 0xd6, 0x06, 0xc7, 0x56, 0x96, 0xe4, 0x46, 0x56,
   0x86, 0x37, 0x41, 0x38, 0xa8, 0x09, 0xc2, 0x51, 0x4d, 0x10, 0x0e, 0x6b,
   0x82, 0x30, 0x30, 0x13, 0x84, 0xe3, 0xda, 0xb0, 0x6c, 0x5c, 0xe7, 0x49,
   0xdf, 0xf0, 0x81, 0x41, 0x18, 0x00, 0x74, 0xa6, 0xac, 0xbe, 0x92, 0xe6,
   0x8c, 0xe4, 0xde, 0xdc, 0xe8, 0x8c, 0xc2, 0xc6, 0xca, 0x26, 0x08, 0x07,
   0xb6, 0x61, 0xa9, 0xc6, 0xa0, 0x23, 0x03, 0xe9, 0x1b, 0xbe, 0x8d, 0xb2,
   0x26, 0x08, 0x43, 0x43, 0x67, 0xca, 0xea, 0x0b, 0x4a, 0x2e, 0xad, 0x2d,
   0x8d, 0x2e, 0xcd, 0xae, 0x2c, 0x89, 0x68, 0x82, 0x70, 0x64, 0x1b, 0x16,
   0x33, 0x38, 0x83, 0x0e, 0x0d, 0xa4, 0x6f, 0xf8, 0xb6, 0xcf, 0xda, 0x50,
   0x5c, 0x9a, 0x18, 0x94, 0x41, 0x1a, 0x30, 0x99, 0xb2, 0xfa, 0xa2, 0x0a,
   0x93, 0x3b, 0x2b, 0xa3, 0x9b, 0x20, 0x1c, 0xda, 0x04, 0x61, 0x70, 0x36,
   0x08, 0x55, 0x1b, 0x6c, 0x58, 0x88, 0x35, 0x80, 0xd8, 0x40, 0xa2, 0x86,
   0x89, 0xa0, 0xdc, 0x60, 0x43, 0xf0, 0x06, 0x1b, 0x06, 0x35, 0x80, 0x03,
   0x60, 0x43, 0xd1, 0x38, 0x71, 0x00, 0x00, 0x55, 0xd8, 0xd8, 0xec, 0xda,
   0x5c, 0xd2, 0xc8, 0xca, 0xdc, 0xe8, 0xa6, 0x04, 0x41, 0x15, 0x32, 0x3c,
   0x17, 0xbb, 0x32, 0xb9, 0xb9, 0xb4, 0x37, 0xb7, 0x29, 0x01, 0xd1, 0x84,
   0x0c, 0xcf, 0xc5, 0x2e, 0x8c, 0xcd, 0xae, 0x4c, 0x6e, 0x4a, 0x60, 0xd4,
   0x21, 0xc3, 0x73, 0x99, 0x43, 0x0b, 0x23, 0x2b, 0x93, 0x6b, 0x7a, 0x23,
   0x2b, 0x63, 0x9b, 0x12, 0x24, 0x75, 0xc8, 0xf0, 0x5c, 0xec, 0xd2, 0xca,
   0xee, 0x92, 0xc8, 0xa6, 0xe8, 0xc2, 0xe8, 0xca, 0xa6, 0x04, 0x4b, 0x1d,
   0x32, 0x3c, 0x97, 0x32, 0x37, 0x3a, 0xb9, 0x3c, 0xa8, 0xb7, 0x34, 0x37,
   0xba, 0xb9, 0x29, 0x41, 0x1c, 0x00, 0x00, 0x00, 0x79, 0x18, 0x00, 0x00,
   0x4c, 0x00, 0x00, 0x00, 0x33, 0x08, 0x80, 0x1c, 0xc4, 0xe1, 0x1c, 0x66,
   0x14, 0x01, 0x3d, 0x88, 0x43, 0x38, 0x84, 0xc3, 0x8c, 0x42, 0x80, 0x07,
   0x79, 0x78, 0x07, 0x73, 0x98, 0x71, 0x0c, 0xe6, 0x00, 0x0f, 0xed, 0x10,
   0x0e, 0xf4, 0x80, 0x0e, 0x33, 0x0c, 0x42, 0x1e, 0xc2, 0xc1, 0x1d, 0xce,
   0xa1, 0x1c, 0x66, 0x30, 0x05, 0x3d, 0x88, 0x43, 0x38, 0x84, 0x83, 0x1b,
   0xcc, 0x03, 0x3d, 0xc8, 0x43, 0x3d, 0x8c, 0x03, 0x3d, 0xcc, 0x78, 0x8c,
   0x74, 0x70, 0x07, 0x7b, 0x08, 0x07, 0x79, 0x48, 0x87, 0x70, 0x70, 0x07,
   0x7a, 0x70, 0x03, 0x76, 0x78, 0x87, 0x70, 0x20, 0x87, 0x19, 0xcc, 0x11,
   0x0e, 0xec, 0x90, 0x0e, 0xe1, 0x30, 0x0f, 0x6e, 0x30, 0x0f, 0xe3, 0xf0,
   0x0e, 0xf0, 0x50, 0x0e, 0x33, 0x10, 0xc4, 0x1d, 0xde, 0x21, 0x1c, 0xd8,
   0x21, 0x1d, 0xc2, 0x61, 0x1e, 0x66, 0x30, 0x89, 0x3b, 0xbc, 0x83, 0x3b,
   0xd0, 0x43, 0x39, 0xb4, 0x03, 0x3c, 0xbc, 0x83, 0x3c, 0x84, 0x03, 0x3b,
   0xcc, 0xf0, 0x14, 0x76, 0x60, 0x07, 0x7b, 0x68, 0x07, 0x37, 0x68, 0x87,
   0x72, 0x68, 0x07, 0x37, 0x80, 0x87, 0x70, 0x90, 0x87, 0x70, 0x60, 0x07,
   0x76, 0x28, 0x07, 0x76, 0xf8, 0x05, 0x76, 0x78, 0x87, 0x77, 0x80, 0x87,
   0x5f, 0x08, 0x87, 0x71, 0x18, 0x87, 0x72, 0x98, 0x87, 0x79, 0x98, 0x81,
   0x2c, 0xee, 0xf0, 0x0e, 0xee, 0xe0, 0x0e, 0xf5, 0xc0, 0x0e, 0xec, 0x30,
   0x03, 0x62, 0xc8, 0xa1, 0x1c, 0xe4, 0xa1, 0x1c, 0xcc, 0xa1, 0x1c, 0xe4,
   0xa1, 0x1c, 0xdc, 0x61, 0x1c, 0xca, 0x21, 0x1c, 0xc4, 0x81, 0x1d, 0xca,
   0x61, 0x06, 0xd6, 0x90, 0x43, 0x39, 0xc8, 0x43, 0x39, 0x98, 0x43, 0x39,
   0xc8, 0x43, 0x39, 0xb8, 0xc3, 0x38, 0x94, 0x43, 0x38, 0x88, 0x03, 0x3b,
   0x94, 0xc3, 0x2f, 0xbc, 0x83, 0x3c, 0xfc, 0x82, 0x3b, 0xd4, 0x03, 0x3b,
   0xb0, 0xc3, 0x0c, 0xc4, 0x21, 0x07, 0x7c, 0x70, 0x03, 0x7a, 0x28, 0x87,
   0x76, 0x80, 0x87, 0x19, 0xd1, 0x43, 0x0e, 0xf8, 0xe0, 0x06, 0xe4, 0x20,
   0x0e, 0xe7, 0xe0, 0x06, 0xf6, 0x10, 0x0e, 0xf2, 0xc0, 0x0e, 0xe1, 0x90,
   0x0f, 0xef, 0x50, 0x0f, 0xf4, 0x00, 0x00, 0x00, 0x71, 0x20, 0x00, 0x00,
   0x17, 0x00, 0x00, 0x00, 0x26, 0x20, 0x0d, 0x97, 0xef, 0x3c, 0xbe, 0xe0,
   0x54, 0x44, 0x04, 0x18, 0x84, 0x8f, 0xdc, 0xb6, 0x0d, 0x4c, 0xc3, 0xe5,
   0x3b, 0x8f, 0xbf, 0x38, 0xc0, 0x20, 0x36, 0x0f, 0x35, 0xf9, 0xc5, 0x6d,
   0x1b, 0xc1, 0x34, 0x5c, 0xbe, 0xf3, 0xf8, 0x8b, 0x03, 0x0c, 0x62, 0xf3,
   0x50, 0x93, 0x8f, 0xdc, 0xb6, 0x05, 0x54, 0xc3, 0xe5, 0x3b, 0x8f, 0x2f,
   0x01, 0xcc, 0xb3, 0x10, 0x62, 0x33, 0x10, 0x97, 0x8f, 0xdc, 0xb6, 0x15,
   0x54, 0xc3, 0xe5, 0x3b, 0x8f, 0x2f, 0x4d, 0x4e, 0x44, 0xa0, 0xd4, 0xf4,
   0x50, 0x93, 0x5f, 0xdc, 0xb6, 0x01, 0x10, 0x0c, 0x80, 0x34, 0x00, 0x00,
   0x61, 0x20, 0x00, 0x00, 0x31, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c,
   0x10, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x34, 0x66, 0x00, 0x4a,
   0xa1, 0x6c, 0x03, 0x8a, 0x36, 0x80, 0xcc, 0x18, 0x01, 0x08, 0x82, 0x20,
   0xfa, 0x8d, 0x00, 0x8c, 0x11, 0x80, 0x20, 0x08, 0xe2, 0x1f, 0x00, 0x00,
   0x23, 0x06, 0x09, 0x00, 0x82, 0x60, 0xa0, 0x7c, 0x96, 0xc5, 0x45, 0xc7,
   0x88, 0x41, 0x02, 0x80, 0x20, 0x18, 0x28, 0x60, 0x70, 0x69, 0x9d, 0x84,
   0x0c, 0x37, 0x04, 0x5e, 0x18, 0x8c, 0x18, 0x24, 0x00, 0x08, 0x82, 0x01,
   0x32, 0x06, 0x19, 0x18, 0x7c, 0x94, 0x32, 0x62, 0x90, 0x00, 0x20, 0x08,
   0x06, 0x08, 0x19, 0x68, 0x60, 0x00, 0x06, 0xd5, 0x32, 0x62, 0x50, 0x00,
   0x20, 0x08, 0x06, 0x84, 0x19, 0x28, 0x23, 0x06, 0x05, 0x00, 0x82, 0x60,
   0x40, 0xa0, 0x81, 0x52, 0xc2, 0x01, 0x15, 0x08, 0x70, 0x81, 0x29, 0x0b,
   0x1a, 0xf9, 0xd8, 0x81, 0xc0, 0xc7, 0x02, 0x01, 0x3e, 0xd3, 0x0d, 0xc1,
   0xb3, 0x8c, 0x18, 0x24, 0x00, 0x08, 0x82, 0x01, 0xc3, 0x06, 0x94, 0x1a,
   0xa8, 0xc1, 0x17, 0x8c, 0x18, 0x24, 0x00, 0x08, 0x82, 0x01, 0xc3, 0x06,
   0x94, 0x1a, 0xa8, 0xc1, 0x16, 0x8c, 0x18, 0x24, 0x00, 0x08, 0x82, 0x01,
   0xc3, 0x06, 0x94, 0x1a, 0xa8, 0x81, 0x17, 0x8c, 0x18, 0x24, 0x00, 0x08,
   0x82, 0x01, 0xc3, 0x06, 0x94, 0x1a, 0xa8, 0x41, 0x18, 0x3c, 0x08, 0x00,
   0x00, 0x00, 0x00, 0x00,
};

/* 一项无符号整数的 DDI 签名条目。 */
static void
set_uint_entry(D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry, unsigned system_value,
               unsigned reg, unsigned mask)
{
   set_entry(entry, system_value, reg, mask);
   entry->RegisterComponentType =
      (D3D10_SB_REGISTER_COMPONENT_TYPE)COMPONENT_UINT32;
}

/* 由一段 DXIL 程序字节与两组签名副本填一份像素着色器信息。 */
static void
make_pixel_info(const unsigned char *code, unsigned size,
                const D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs,
                unsigned input_count,
                const D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs,
                unsigned output_count, struct d3d12_shader_info *info)
{
   memset(info, 0, sizeof(*info));
   info->kind = D3D12_DXIL_SHADER_PIXEL;
   info->code = code;
   info->code_size = size;
   memcpy(info->hash.Hash, test_hash, sizeof(info->hash.Hash));
   info->input_count = input_count;
   info->input_signature = inputs;
   info->output_count = output_count;
   info->output_signature = outputs;
}

/* 第 15 项：开发板实测的 gsh_ps_sampleindex。签名条目按开发板实测原样输入：
 * in[0] 是 SystemValue=10 Register=4294967295 Mask=0x1 RegisterComponentType=1
 * MinPrecision=0，out[0] 是 SystemValue=0 Register=0 Mask=0xf
 * RegisterComponentType=3 MinPrecision=0；顶点一侧是同形的顶点着色器。 */
static void
case_sample_index_input(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[1];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_out[1];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;

   set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
   set_uint_entry(&ps_in[0], SV_SAMPLE_INDEX, REGISTER_NONE, 0x1);
   set_entry(&ps_out[0], SV_NONE, 0, 0xf);
   make_info(vs, NULL, 0, vs_out, 1, &vs_info);
   make_pixel_info(board_ps_sampleindex_code,
                   sizeof(board_ps_sampleindex_code), ps_in, 1, ps_out, 1,
                   &ps_info);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &link) == NULL);
   CHECK(link.reason == NULL);
   CHECK(sink_count("rejected") == 0);
   CHECK(link.pixel.input_count == 1);
   CHECK(link.pixel.input[0].system_value == SV_SAMPLE_INDEX);
   CHECK(link.pixel.input[0].reg == REGISTER_NONE);
   CHECK(link.pixel.input[0].mask == 0x1u);
   /* 系统值不经位置号表，也不算"顶点没写的输入"。 */
   CHECK(link.pixel.input[0].location == 0);
   CHECK(link.pixel.input[0].component == 0);
   CHECK(link.linked_inputs == 0);
   CHECK(link.unwritten_inputs == 0);
   CHECK(sink_count("undefined by the D3D rule") == 0);

   if (link.reason == NULL && translate(&ps_info, &link.pixel, &out)) {
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_BUILTIN,
                                 SPIRV_BUILTIN_SAMPLE_ID));
      CHECK(!spirv_uses_decoration(out.spirv, out.spirv_size,
                                   SPIRV_DECORATION_LOCATION) ||
            spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_LOCATION, 0));
      printf("sample index input: linked and translated to SampleId\n");
      d3d12_shader_dxil_output_free(&out);
   }
}

/* 第 16 项：像素输入的系统值各一项。有寄存器的三项（SV_Position、
 * SV_IsFrontFace、SV_PrimitiveID）与没有寄存器的 SV_SampleIndex 都记作系统值，
 * 位置号记 0；SV_IsFrontFace 与 SV_PrimitiveID 同在寄存器 2。签名条目按 dxc
 * 写进 ISG1 的次序与取值构造。只核链接，不翻译。 */
static void
case_pixel_system_value_inputs(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[5];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;

   set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
   set_entry(&vs_out[1], SV_NONE, 1, 0x3);
   set_entry(&vs_out[2], SV_NONE, 1, 0xc);
   set_entry(&ps_in[0], SV_POSITION, 0, 0xf);
   set_entry(&ps_in[1], SV_NONE, 1, 0x3);
   set_uint_entry(&ps_in[2], SV_IS_FRONT_FACE, 2, 0x1);
   set_uint_entry(&ps_in[3], SV_PRIMITIVE_ID, 2, 0x2);
   set_uint_entry(&ps_in[4], SV_SAMPLE_INDEX, REGISTER_NONE, 0x1);
   make_info(vs, NULL, 0, vs_out, 3, &vs_info);
   make_pixel_info(dxc_ps_sysvals_code, sizeof(dxc_ps_sysvals_code), ps_in, 5,
                   NULL, 0, &ps_info);

   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &link) == NULL);
   CHECK(link.reason == NULL);
   CHECK(sink_count("rejected") == 0);
   CHECK(link.pixel.input_count == 5);
   CHECK(link.pixel.input[0].system_value == SV_POSITION);
   CHECK(link.pixel.input[1].location == 1);
   CHECK(link.pixel.input[2].system_value == SV_IS_FRONT_FACE);
   CHECK(link.pixel.input[2].location == 0);
   CHECK(link.pixel.input[3].system_value == SV_PRIMITIVE_ID);
   CHECK(link.pixel.input[4].system_value == SV_SAMPLE_INDEX);
   CHECK(link.linked_inputs == 1);
   CHECK(link.unwritten_inputs == 0);
}

/* SPIR-V 里阶段输入或输出变量的 Location 与 Component（没有 Component 修饰时
 * 记 0）。只收带 Location 的 Input（存储类 1）或 Output（存储类 3）变量；内建
 * 变量不带 Location，不收。 */
#define SPIRV_OP_VARIABLE 59u
#define SPIRV_STORAGE_INPUT 1u
#define SPIRV_STORAGE_OUTPUT 3u
#define SPIRV_MAX_IDS 4096u

struct spirv_io_slot {
   unsigned location;
   unsigned component;
};

static unsigned
spirv_io_slots(const void *spirv, size_t size, unsigned storage,
               struct spirv_io_slot *slots, unsigned max)
{
   static int location[SPIRV_MAX_IDS];
   static unsigned component[SPIRV_MAX_IDS];
   static unsigned char is_storage[SPIRV_MAX_IDS];
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;
   unsigned n = 0;
   unsigned id;

   memset(location, 0xff, sizeof(location));
   memset(component, 0, sizeof(component));
   memset(is_storage, 0, sizeof(is_storage));
   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_DECORATE && wc >= 4 &&
          words[i + 1] < SPIRV_MAX_IDS) {
         if (words[i + 2] == SPIRV_DECORATION_LOCATION)
            location[words[i + 1]] = (int)words[i + 3];
         else if (words[i + 2] == SPIRV_DECORATION_COMPONENT)
            component[words[i + 1]] = words[i + 3];
      } else if (opcode == SPIRV_OP_VARIABLE && wc >= 4 &&
                 words[i + 2] < SPIRV_MAX_IDS && words[i + 3] == storage) {
         is_storage[words[i + 2]] = 1;
      }
      i += wc;
   }
   for (id = 0; id < SPIRV_MAX_IDS && n < max; id++) {
      if (!is_storage[id] || location[id] < 0)
         continue;
      slots[n].location = (unsigned)location[id];
      slots[n].component = component[id];
      n++;
   }
   return n;
}

/* 译出的 SPIR-V 里某一存储类的 Location 与 Component 恰好是 want 这几项（次序
 * 不论）。期望值按 DXIL 元数据的起始行与起始列写出：翻译库在不装阶段输入输出
 * 回调时取这两个数，删去回调之前回调写回的也是这两个数（回调按 DDI 条目的
 * 寄存器与掩码最低置位填，两者相同），因此这组期望值同时是删去回调前后都成立
 * 的结果。 */
static int
spirv_io_matches(const struct d3d12_shader_dxil_output *out, unsigned storage,
                 const struct spirv_io_slot *want, unsigned want_count)
{
   struct spirv_io_slot got[D3D12_GFX_SHADER_KEY_MAX_IO];
   unsigned got_count;
   unsigned i;
   unsigned j;

   got_count = spirv_io_slots(out->spirv, out->spirv_size, storage, got,
                              D3D12_GFX_SHADER_KEY_MAX_IO);
   if (got_count != want_count)
      return 0;
   for (i = 0; i < want_count; i++) {
      int found = 0;

      for (j = 0; j < got_count; j++) {
         if (got[j].location == want[i].location &&
             got[j].component == want[i].component)
            found = 1;
      }
      if (!found)
         return 0;
   }
   return 1;
}

/* 第 17 项：带用户语义的顶点与像素对，译出的 Location 与 Component 等于 DXIL
 * 元数据的起始行与起始列（dxc -dumpbin 的签名表：寄存器与掩码）。语料：
 * gfx_vs_interp_two 输出寄存器 1 的 xy 与 zw；gfx_ps_read_one 输入同样两项；
 * gfx_ps_read_three 多一项寄存器 2 的 xy；gfx_vs_interp_modes 与
 * gfx_ps_interp_modes 的五项各占寄存器 1～5 的 x 起。像素输出 SV_Target0 在
 * Location 0。 */
static void
case_locations_from_metadata(void)
{
   static const struct spirv_io_slot two[] = { { 1, 0 }, { 1, 2 } };
   static const struct spirv_io_slot three[] = { { 1, 0 }, { 1, 2 }, { 2, 0 } };
   static const struct spirv_io_slot five[] = {
      { 1, 0 }, { 2, 0 }, { 3, 0 }, { 4, 0 }, { 5, 0 },
   };
   static const struct spirv_io_slot target0[] = { { 0, 0 } };
   static const struct {
      enum d3d12_dxil_corpus_id id;
      unsigned storage;
      const struct spirv_io_slot *want;
      unsigned count;
   } cases[] = {
      { D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO, SPIRV_STORAGE_OUTPUT, two, 2 },
      { D3D12_DXIL_CORPUS_GFX_PS_READ_ONE, SPIRV_STORAGE_INPUT, two, 2 },
      { D3D12_DXIL_CORPUS_GFX_PS_READ_ONE, SPIRV_STORAGE_OUTPUT, target0, 1 },
      { D3D12_DXIL_CORPUS_GFX_PS_READ_THREE, SPIRV_STORAGE_INPUT, three, 3 },
      { D3D12_DXIL_CORPUS_GFX_VS_INTERP_MODES, SPIRV_STORAGE_OUTPUT, five, 5 },
      { D3D12_DXIL_CORPUS_GFX_PS_INTERP_MODES, SPIRV_STORAGE_INPUT, five, 5 },
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[cases[i].id];
      struct d3d12_gfx_shader_key key;
      struct d3d12_shader_info info;
      struct d3d12_shader_dxil_output out;

      make_info(e, NULL, 0, NULL, 0, &info);
      d3d12_gfx_shader_key_init(&key, e->kind, false);
      if (!translate(&info, &key, &out))
         continue;
      CHECK(spirv_io_matches(&out, cases[i].storage, cases[i].want,
                             cases[i].count));
      printf("metadata locations: %s %s carries %u location/component pairs\n",
             e->name, cases[i].storage == SPIRV_STORAGE_INPUT ? "input"
                                                               : "output",
             cases[i].count);
      d3d12_shader_dxil_output_free(&out);
   }
}

/* 第 18 项：像素着色器读 SV_ClipDistance0（gfx_ps_clip，签名条目照 dxc 的
 * 输入签名表：SV_Position 在寄存器 0，SV_ClipDistance 在寄存器 1 的 x）。系统
 * 值检查放行，链接把它记作系统值、不计入对上与未写的两项计数，翻译出 Vulkan
 * 的 ClipDistance 内建输入。 */
static void
case_pixel_clip_input(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_out[1];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_dxil_output out;
   struct d3d12_gfx_caps caps;
   char reason[D3D12_SHADER_DXIL_REASON_MAX];
   const char *key = "unset";

   set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
   set_entry(&vs_out[1], SV_CLIP_DISTANCE, 1, 0x1);
   set_entry(&vs_out[2], SV_CULL_DISTANCE, 1, 0x2);
   set_entry(&ps_in[0], SV_POSITION, 0, 0xf);
   set_entry(&ps_in[1], SV_CLIP_DISTANCE, 1, 0x1);
   set_entry(&ps_out[0], SV_NONE, 0, 0xf);
   make_info(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_CLIP], NULL, 0,
             vs_out, 3, &vs_info);
   make_info(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CLIP], ps_in, 2,
             ps_out, 1, &ps_info);

   /* 开发板实测的内部设备图形能力：四项都是 1。 */
   memset(&caps, 0, sizeof(caps));
   caps.geometry_shader = true;
   caps.multi_viewport = true;
   caps.shader_output_viewport_index = true;
   caps.shader_output_layer = true;
   CHECK(d3d12_shader_dxil_check_gfx_sysvals(&ps_info, &caps, reason,
                                             sizeof(reason), &key) == NULL);
   CHECK(key == NULL);
   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &link) == NULL);
   CHECK(link.pixel.input_count == 2);
   CHECK(link.pixel.input[1].system_value == SV_CLIP_DISTANCE);
   CHECK(link.pixel.input[1].location == 0 && link.pixel.input[1].component == 0);
   CHECK(link.linked_inputs == 0 && link.unwritten_inputs == 0);
   if (translate(&ps_info, &link.pixel, &out)) {
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_BUILTIN,
                                 SPIRV_BUILTIN_CLIP_DISTANCE));
      printf("pixel clip input: SV_ClipDistance0 is the ClipDistance builtin\n");
      d3d12_shader_dxil_output_free(&out);
   }
}

/* 第 19 项：顶点→几何→像素三段链接。顶点与像素的签名取与第 2 项同形的条目，
 * 几何段取 gfx_gs_passthrough（输出与 gfx_ps_read_one 的输入对位）。 */
static void
case_geometry_stage(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 gs_in[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 gs_out[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 quad_out[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 quad_in[1];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO];
   const struct d3d12_dxil_corpus_entry *gs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH];
   const struct d3d12_dxil_corpus_entry *quad =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_POINT_QUAD];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE];
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info gs_info;
   struct d3d12_shader_info quad_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_info cs_info;
   struct d3d12_shader_link_result link;
   struct d3d12_shader_link_result quad_link;
   struct d3d12_shader_link_result plain;
   struct d3d12_shader_dxil_output out;
   unsigned i;

   /* 顶点输出、几何输入、几何输出与像素输入四份签名同形：SV_Position 在寄存器
    * 0，TEXCOORD0 在寄存器 1 的 xy，TEXCOORD1 在寄存器 1 的 zw。 */
   set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
   set_entry(&vs_out[1], SV_NONE, 1, 0x3);
   set_entry(&vs_out[2], SV_NONE, 1, 0xc);
   for (i = 0; i < 3; i++) {
      gs_in[i] = vs_out[i];
      gs_out[i] = vs_out[i];
      ps_in[i] = vs_out[i];
   }
   make_info(vs, NULL, 0, vs_out, 3, &vs_info);
   make_info(gs, gs_in, 3, gs_out, 3, &gs_info);
   make_info(ps, ps_in, 3, NULL, 0, &ps_info);

   sink_reset();
   CHECK(d3d12_shader_link_gfx_with_geometry(&vs_info, &gs_info, &ps_info, false,
                                             &link) == NULL);
   CHECK(link.reason == NULL);
   CHECK(link.has_geometry && link.has_pixel);
   CHECK(link.vertex.output_count == 3);
   CHECK(link.geometry.input_count == 3);
   CHECK(link.geometry.output_count == 3);
   CHECK(link.pixel.input_count == 3);
   CHECK(link.geometry.stage == 2);
   CHECK(link.linked_geometry_inputs == 2);
   CHECK(link.unwritten_geometry_inputs == 0);
   CHECK(link.linked_inputs == 2);
   CHECK(link.unwritten_inputs == 0);
   CHECK(sink_count("d3d12_shader_link:") == 0);

   /* 几何段的键译出 Geometry 执行模型与 3 个输出顶点；像素读位置号 1 的分量 0
    * 与 2（两侧与顶点输出的位置号相同）。 */
   if (translate(&gs_info, &link.geometry, &out)) {
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_BUILTIN, SPIRV_BUILTIN_POSITION));
      CHECK(spirv_has_execution_model(out.spirv, out.spirv_size, 3));
      printf("geometry stage: linked, Geometry execution model, spirv=%u\n",
             (unsigned)out.spirv_size);
   }
   d3d12_shader_dxil_output_free(&out);
   if (translate(&ps_info, &link.pixel, &out)) {
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_LOCATION, 1));
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_COMPONENT, 2));
      printf("geometry stage: pixel reads location 1 components 0 and 2\n");
   }
   d3d12_shader_dxil_output_free(&out);

   /* 几何段是 gfx_gs_point_quad：输出只有 SV_Position 与 TEXCOORD0，像素读的
    * TEXCOORD1 没有产生者，按现有规则计一次未写并写一行。 */
   set_entry(&quad_in[0], SV_POSITION, 0, 0xf);
   set_entry(&quad_out[0], SV_POSITION, 0, 0xf);
   set_entry(&quad_out[1], SV_NONE, 1, 0x3);
   make_info(quad, quad_in, 1, quad_out, 2, &quad_info);
   sink_reset();
   CHECK(d3d12_shader_link_gfx_with_geometry(&vs_info, &quad_info, &ps_info,
                                             false, &quad_link) == NULL);
   CHECK(quad_link.geometry.input_count == 1);
   CHECK(quad_link.geometry.output_count == 2);
   CHECK(quad_link.linked_geometry_inputs == 0);
   CHECK(quad_link.unwritten_geometry_inputs == 0);
   CHECK(quad_link.linked_inputs == 1);
   CHECK(quad_link.unwritten_inputs == 1);
   CHECK(sink_count("pixel input 2 at register 1 mask 0xc") == 1);
   CHECK(sink_count("has no geometry output") == 1);
   CHECK(sink_count("its value is undefined by the D3D rule") == 1);
   printf("geometry stage: TEXCOORD1 has no geometry output, one line written\n");

   /* 几何段为空：新函数与两段的旧函数结果相同（两份键逐项相等，几何键清空）。 */
   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, false, &plain) == NULL);
   CHECK(d3d12_shader_link_gfx_with_geometry(&vs_info, NULL, &ps_info, false,
                                             &link) == NULL);
   CHECK(!link.has_geometry);
   CHECK(link.geometry.stage == 2);
   CHECK(link.geometry.input_count == 0 && link.geometry.output_count == 0);
   CHECK(link.linked_geometry_inputs == 0 &&
         link.unwritten_geometry_inputs == 0);
   CHECK(d3d12_gfx_shader_key_equal(&link.vertex, &plain.vertex));
   CHECK(d3d12_gfx_shader_key_equal(&link.pixel, &plain.pixel));
   CHECK(link.linked_inputs == plain.linked_inputs &&
         link.unwritten_inputs == plain.unwritten_inputs);
   printf("geometry stage: empty geometry key equals the two-stage link\n");

   /* 几何段的种类不符：计算语料当几何段，按种类拒绝。 */
   make_info(cs, NULL, 0, NULL, 0, &cs_info);
   sink_reset();
   CHECK(d3d12_shader_link_gfx_with_geometry(&vs_info, &cs_info, NULL, false,
                                             &link) != NULL);
   CHECK(strstr(link.reason, "kind=5 is not geometry (2)") != NULL);
   printf("geometry stage: a compute shader as geometry is rejected\n");
}

/* ---- 细分阶段（第 20～23 项，D12-GTS-TESS）：细分语料的五段链接 ---- */

/* D3D10_SB_NAME 里细分阶段的三个系统值（d3dcommon.idl 的 D3D_NAME）。三角域
 * 的细分因子是 FINAL_TRI_EDGE_TESSFACTOR（13）与 FINAL_TRI_INSIDE_TESSFACTOR
 * （14），SV_ViewportArrayIndex 是 5。 */
#define SV_TESS_FACTOR_TRI 13u
#define SV_INSIDE_TESS_FACTOR_TRI 14u
#define SV_VIEWPORT_ARRAY_INDEX 5u

/* 语料签名的 DDI 条目，逐项取自 dxc -dumpbin 对语料程序本身的输出
 * （gfx_vs_patch 与 gfx_hs_patch_consts、gfx_ds_patch_consts 的三张表：寄存器、
 * 掩码、系统值与分量类型）。控制点输入与输出：SV_Position 在寄存器 0 的
 * xyzw，TEXCOORD0 在寄存器 1 的 xy，TEXCOORD1 在寄存器 2 的 xyzw（dxc 对
 * float4 才占新的一行）。补丁常量一组六条：SV_TessFactor 三条各占寄存器 0～2
 * 的 w，SV_InsideTessFactor 在寄存器 3 的 x，两个用户量 USER0、USER1 塞在
 * 寄存器 0 的 x 与 y；外壳是补丁常量输出，域是补丁常量输入。 */
static const D3D12DDIARG_SIGNATURE_ENTRY_0012 tess_cp_io[3] = {
   { SV_POSITION, 0, 0xf, 0, COMPONENT_FLOAT32, MIN_PRECISION_DEFAULT },
   { SV_NONE, 1, 0x3, 0, COMPONENT_FLOAT32, MIN_PRECISION_DEFAULT },
   { SV_NONE, 2, 0xf, 0, COMPONENT_FLOAT32, MIN_PRECISION_DEFAULT },
};

static const D3D12DDIARG_SIGNATURE_ENTRY_0012 tess_cp_two[2] = {
   { SV_POSITION, 0, 0xf, 0, COMPONENT_FLOAT32, MIN_PRECISION_DEFAULT },
   { SV_NONE, 1, 0x3, 0, COMPONENT_FLOAT32, MIN_PRECISION_DEFAULT },
};

static const D3D12DDIARG_SIGNATURE_ENTRY_0012 tess_patch[6] = {
   { SV_TESS_FACTOR_TRI, 0, 0x8, 0, COMPONENT_FLOAT32, MIN_PRECISION_DEFAULT },
   { SV_NONE, 0, 0x1, 0, COMPONENT_FLOAT32, MIN_PRECISION_DEFAULT },
   { SV_NONE, 0, 0x2, 0, COMPONENT_FLOAT32, MIN_PRECISION_DEFAULT },
   { SV_TESS_FACTOR_TRI, 1, 0x8, 0, COMPONENT_FLOAT32, MIN_PRECISION_DEFAULT },
   { SV_TESS_FACTOR_TRI, 2, 0x8, 0, COMPONENT_FLOAT32, MIN_PRECISION_DEFAULT },
   { SV_INSIDE_TESS_FACTOR_TRI, 3, 0x1, 0, COMPONENT_FLOAT32,
     MIN_PRECISION_DEFAULT },
};

static const D3D12DDIARG_SIGNATURE_ENTRY_0012 tess_ds_out[3] = {
   { SV_POSITION, 0, 0xf, 0, COMPONENT_FLOAT32, MIN_PRECISION_DEFAULT },
   { SV_NONE, 1, 0x3, 0, COMPONENT_FLOAT32, MIN_PRECISION_DEFAULT },
   { SV_VIEWPORT_ARRAY_INDEX, 2, 0x1, 0, COMPONENT_UINT32,
     MIN_PRECISION_DEFAULT },
};

/* 由语料项与三组签名副本填一份外壳或域着色器信息。 */
static void
make_tess_info(const struct d3d12_dxil_corpus_entry *e,
               const D3D12DDIARG_SIGNATURE_ENTRY_0012 *inputs,
               unsigned input_count,
               const D3D12DDIARG_SIGNATURE_ENTRY_0012 *outputs,
               unsigned output_count,
               const D3D12DDIARG_SIGNATURE_ENTRY_0012 *patch,
               unsigned patch_count,
               struct d3d12_shader_info *info)
{
   make_info(e, inputs, input_count, outputs, output_count, info);
   info->patch_count = patch_count;
   info->patch_signature = patch;
}

/* 两份链接结果的逐字段比较：五份键按 d3d12_gfx_shader_key_equal，标志、统计
 * 与补丁位置偏移直接比。 */
static int
link_results_equal(const struct d3d12_shader_link_result *a,
                   const struct d3d12_shader_link_result *b)
{
   return d3d12_gfx_shader_key_equal(&a->vertex, &b->vertex) &&
          d3d12_gfx_shader_key_equal(&a->hull, &b->hull) &&
          d3d12_gfx_shader_key_equal(&a->domain, &b->domain) &&
          d3d12_gfx_shader_key_equal(&a->geometry, &b->geometry) &&
          d3d12_gfx_shader_key_equal(&a->pixel, &b->pixel) &&
          a->has_pixel == b->has_pixel &&
          a->has_geometry == b->has_geometry &&
          a->has_tessellation == b->has_tessellation &&
          a->linked_inputs == b->linked_inputs &&
          a->unwritten_inputs == b->unwritten_inputs &&
          a->linked_geometry_inputs == b->linked_geometry_inputs &&
          a->unwritten_geometry_inputs == b->unwritten_geometry_inputs &&
          a->linked_hull_inputs == b->linked_hull_inputs &&
          a->unwritten_hull_inputs == b->unwritten_hull_inputs &&
          a->linked_domain_inputs == b->linked_domain_inputs &&
          a->unwritten_domain_inputs == b->unwritten_domain_inputs &&
          a->linked_patch_inputs == b->linked_patch_inputs &&
          a->unwritten_patch_inputs == b->unwritten_patch_inputs &&
          a->patch_location_offset == b->patch_location_offset &&
          a->reason == b->reason;
}

/* 第 20 项：顶点→外壳→域→像素四段链接。补丁位置偏移按外壳控制点输出签名
 * "寄存器 + 1"的最大值取 3（SV_Position 寄存器 0、TEXCOORD0 寄存器 1、
 * TEXCOORD1 寄存器 2），与翻译库对同一语料取出并交入域段的偏移相同；补丁
 * 常量的两个用户量都在寄存器 0，位置号是寄存器加偏移的 3（分量 0 与 1），
 * 细分因子与内因子是系统值，不占位置号、不计入统计。链接之后用同一偏移
 * 翻译外壳（自动算偏移）与域，译出的 Location 与 Component 和两份键的控制
 * 点与补丁常量用户量逐项相同。dxil-spirv 对外壳与域两段按"HS <-> DS 忽略
 * 系统值"把 SV_Position 当用户量发在起始行（位置号 0），补丁常量表里的
 * 细分因子仍是内建变量（不带 Location）。 */
static void
case_tessellation_stages(void)
{
   static const struct spirv_io_slot hull_want[] = {
      { 0, 0 }, { 1, 0 }, { 2, 0 }, { 3, 0 }, { 3, 1 },
   };
   static const struct spirv_io_slot domain_want[] = {
      { 0, 0 }, { 1, 0 }, { 2, 0 }, { 3, 0 }, { 3, 1 },
   };
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH];
   const struct d3d12_dxil_corpus_entry *hs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_PATCH_CONSTS];
   const struct d3d12_dxil_corpus_entry *ds =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_PATCH_CONSTS];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE];
   struct d3d12_shader_link_gfx_stages_input in;
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info hs_info;
   struct d3d12_shader_info ds_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   unsigned hull_offset = 0;
   const char *reason;

   memset(&in, 0, sizeof(in));
   make_info(vs, NULL, 0, tess_cp_two, 2, &vs_info);
   make_tess_info(hs, tess_cp_two, 2, tess_cp_io, 3, tess_patch, 6, &hs_info);
   make_tess_info(ds, tess_cp_io, 3, tess_ds_out, 3, tess_patch, 6, &ds_info);
   make_info(ps, tess_cp_two, 2, NULL, 0, &ps_info);
   in.vertex = &vs_info;
   in.hull = &hs_info;
   in.domain = &ds_info;
   in.pixel = &ps_info;

   sink_reset();
   CHECK(d3d12_shader_link_gfx_stages(&in, &link) == NULL);
   CHECK(link.reason == NULL);
   CHECK(sink_count("d3d12_shader_link:") == 0);
   CHECK(link.has_tessellation);
   CHECK(!link.has_geometry && link.has_pixel);
   CHECK(link.patch_location_offset == 3);
   CHECK(link.hull.stage == D3D12_GFX_SHADER_HULL);
   CHECK(link.hull.input_count == 2);
   CHECK(link.hull.output_count == 3);
   CHECK(link.hull.patch_count == 6);
   CHECK(link.hull.input[1].location == 1);
   CHECK(link.hull.output[2].location == 2 && link.hull.output[2].component == 0);
   /* 补丁常量输出表：细分因子与内因子是系统值，位置号 0；用户量的位置号是
    * 寄存器 0 加偏移 3。 */
   CHECK(link.hull.patch[0].system_value == SV_TESS_FACTOR_TRI);
   CHECK(link.hull.patch[0].location == 0 && link.hull.patch[0].component == 0);
   CHECK(link.hull.patch[1].reg == 0 && link.hull.patch[1].location == 3 &&
         link.hull.patch[1].component == 0);
   CHECK(link.hull.patch[2].reg == 0 && link.hull.patch[2].location == 3 &&
         link.hull.patch[2].component == 1);
   CHECK(link.hull.patch[3].system_value == SV_TESS_FACTOR_TRI);
   CHECK(link.hull.patch[5].system_value == SV_INSIDE_TESS_FACTOR_TRI);
   CHECK(link.hull.patch[5].location == 0);
   CHECK(link.domain.stage == D3D12_GFX_SHADER_DOMAIN);
   CHECK(link.domain.input_count == 3);
   CHECK(link.domain.output_count == 3);
   CHECK(link.domain.patch_count == 6);
   /* 域的控制点输入位置号是寄存器号，不加偏移；补丁常量输入加同一偏移。 */
   CHECK(link.domain.input[0].system_value == SV_POSITION);
   CHECK(link.domain.input[2].location == 2);
   CHECK(link.domain.patch[1].location == 3 && link.domain.patch[1].component == 0);
   CHECK(link.domain.patch[2].location == 3 && link.domain.patch[2].component == 1);
   CHECK(link.domain.output[2].system_value == SV_VIEWPORT_ARRAY_INDEX);
   /* 统计：控制点输入与输出各按用户量计（SV_Position 是系统值），补丁常量
    * 只计两个用户量，像素输入由域输出提供 TEXCOORD0 一项。 */
   CHECK(link.linked_hull_inputs == 1 && link.unwritten_hull_inputs == 0);
   CHECK(link.linked_domain_inputs == 2 && link.unwritten_domain_inputs == 0);
   CHECK(link.linked_patch_inputs == 2 && link.unwritten_patch_inputs == 0);
   CHECK(link.linked_inputs == 1 && link.unwritten_inputs == 0);

   /* 链接算出的偏移与翻译库取出的一致；译出的 Location 与 Component 和键的
    * 表逐项相同：外壳的控制点输出在位置号 0、1 与 2，补丁常量的用户量在 3；
    * 域的控制点输入同样在 0、1 与 2，补丁常量的用户量在 3。 */
   reason = d3d12_dxil_program_read(hs->code, hs->size, hs->kind,
                                    hs_info.hash.Hash, &prog);
   CHECK(reason == NULL);
   reason = d3d12_shader_dxil_translate_gfx_patch(
      &prog, NULL, false, 0u, D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, &hull_offset,
      &out);
   CHECK(reason == NULL);
   CHECK(hull_offset == link.patch_location_offset);
   CHECK(spirv_io_matches(&out, SPIRV_STORAGE_OUTPUT, hull_want, 5));
   d3d12_shader_dxil_output_free(&out);
   reason = d3d12_dxil_program_read(ds->code, ds->size, ds->kind,
                                    ds_info.hash.Hash, &prog);
   CHECK(reason == NULL);
   reason = d3d12_shader_dxil_translate_gfx_patch(&prog, NULL, false, 0u,
                                                  link.patch_location_offset,
                                                  NULL, &out);
   CHECK(reason == NULL);
   CHECK(spirv_io_matches(&out, SPIRV_STORAGE_INPUT, domain_want, 5));
   d3d12_shader_dxil_output_free(&out);
   printf("tess stages: vs-hs-ds-ps linked, patch offset %u matches the "
          "translator\n", link.patch_location_offset);
}

/* 第 21 项：加几何段的五段链接。域输出对几何输入：域输出寄存器 1 只有 xy，
 * 几何读的 TEXCOORD1（寄存器 1 的 zw）没有产生者，按现有规则计一次未写并
 * 写一行；几何输出对像素输入仍然对位。 */
static void
case_tessellation_geometry(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 gs_in[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 gs_out[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[3];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH];
   const struct d3d12_dxil_corpus_entry *hs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_PATCH_CONSTS];
   const struct d3d12_dxil_corpus_entry *ds =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_PATCH_CONSTS];
   const struct d3d12_dxil_corpus_entry *gs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE];
   struct d3d12_shader_link_gfx_stages_input in;
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info hs_info;
   struct d3d12_shader_info ds_info;
   struct d3d12_shader_info gs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   unsigned i;

   /* 几何的输入与输出、像素的输入与第 19 项同形：SV_Position 在寄存器 0，
    * TEXCOORD0 在寄存器 1 的 xy，TEXCOORD1 在寄存器 1 的 zw。 */
   gs_in[0] = tess_cp_io[0];
   gs_in[1] = tess_cp_io[1];
   set_entry(&gs_in[2], SV_NONE, 1, 0xc);
   for (i = 0; i < 3; i++) {
      gs_out[i] = gs_in[i];
      ps_in[i] = gs_in[i];
   }
   memset(&in, 0, sizeof(in));
   make_info(vs, NULL, 0, tess_cp_two, 2, &vs_info);
   make_tess_info(hs, tess_cp_two, 2, tess_cp_io, 3, tess_patch, 6, &hs_info);
   make_tess_info(ds, tess_cp_io, 3, tess_ds_out, 3, tess_patch, 6, &ds_info);
   make_info(gs, gs_in, 3, gs_out, 3, &gs_info);
   make_info(ps, ps_in, 3, NULL, 0, &ps_info);
   in.vertex = &vs_info;
   in.hull = &hs_info;
   in.domain = &ds_info;
   in.geometry = &gs_info;
   in.pixel = &ps_info;

   sink_reset();
   CHECK(d3d12_shader_link_gfx_stages(&in, &link) == NULL);
   CHECK(link.reason == NULL);
   CHECK(link.has_tessellation && link.has_geometry && link.has_pixel);
   CHECK(link.linked_geometry_inputs == 1);
   CHECK(link.unwritten_geometry_inputs == 1);
   CHECK(sink_count("geometry input 2 at register 1 mask 0xc has no domain "
                    "output") == 1);
   CHECK(sink_count("its value is undefined by the D3D rule") == 1);
   CHECK(link.linked_inputs == 2);
   CHECK(link.unwritten_inputs == 0);
   CHECK(link.linked_domain_inputs == 2 && link.unwritten_domain_inputs == 0);
   CHECK(link.linked_patch_inputs == 2 && link.unwritten_patch_inputs == 0);
   printf("tess geometry: domain output feeds geometry, TEXCOORD1 unwritten "
          "once\n");
}

/* 第 22 项：外壳控制点输出少一个域段读的分量：控制点输出表把寄存器 2 的
 * 掩码改成 xy，域读的 TEXCOORD1（xyzw）掩码不被覆盖，按现有规则计一次未写
 * 并写一行；寄存器 2 仍在签名里，补丁位置偏移与补丁常量用户量的位置号
 * 不变。 */
static void
case_tessellation_unwritten(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 hs_out[3];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH];
   const struct d3d12_dxil_corpus_entry *hs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_PATCH_CONSTS];
   const struct d3d12_dxil_corpus_entry *ds =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_PATCH_CONSTS];
   struct d3d12_shader_link_gfx_stages_input in;
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info hs_info;
   struct d3d12_shader_info ds_info;
   struct d3d12_shader_link_result link;

   hs_out[0] = tess_cp_io[0];
   hs_out[1] = tess_cp_io[1];
   set_entry(&hs_out[2], SV_NONE, 2, 0x3);
   memset(&in, 0, sizeof(in));
   make_info(vs, NULL, 0, tess_cp_two, 2, &vs_info);
   make_tess_info(hs, tess_cp_two, 2, hs_out, 3, tess_patch, 6, &hs_info);
   make_tess_info(ds, tess_cp_io, 3, tess_ds_out, 3, tess_patch, 6, &ds_info);
   in.vertex = &vs_info;
   in.hull = &hs_info;
   in.domain = &ds_info;

   sink_reset();
   CHECK(d3d12_shader_link_gfx_stages(&in, &link) == NULL);
   CHECK(link.reason == NULL);
   CHECK(link.patch_location_offset == 3);
   CHECK(link.linked_domain_inputs == 1);
   CHECK(link.unwritten_domain_inputs == 1);
   CHECK(sink_count("domain input 2 at register 2 mask 0xf has no hull "
                    "output") == 1);
   CHECK(sink_count("its value is undefined by the D3D rule") == 1);
   /* 未写的输入仍按寄存器号给位置号；补丁常量的用户量位置号不变。 */
   CHECK(link.domain.input[2].location == 2);
   CHECK(link.domain.patch[1].location == 3);
   printf("tess unwritten: domain input TEXCOORD1 has no hull output, offset "
          "still 3\n");
}

/* 第 23 项：外壳与域为空时五段入口与旧入口逐字段相同；外壳与域只给一段、
 * 种类不符（顶点段当外壳段、外壳段当域段）按成对或种类拒绝。 */
static void
case_tessellation_plain_and_reject(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 gs_in[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 gs_out[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[3];
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO];
   const struct d3d12_dxil_corpus_entry *gs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE];
   const struct d3d12_dxil_corpus_entry *hs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_PATCH_CONSTS];
   struct d3d12_shader_link_gfx_stages_input in;
   struct d3d12_shader_info vs_info;
   struct d3d12_shader_info gs_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_info hs_info;
   struct d3d12_shader_link_result a;
   struct d3d12_shader_link_result b;
   unsigned i;

   /* 第 19 项的形状：SV_Position 在寄存器 0，TEXCOORD0 与 TEXCOORD1 在寄存器
    * 1 的 xy 与 zw。 */
   set_entry(&vs_out[0], SV_POSITION, 0, 0xf);
   set_entry(&vs_out[1], SV_NONE, 1, 0x3);
   set_entry(&vs_out[2], SV_NONE, 1, 0xc);
   for (i = 0; i < 3; i++) {
      gs_in[i] = vs_out[i];
      gs_out[i] = vs_out[i];
      ps_in[i] = vs_out[i];
   }
   make_info(vs, NULL, 0, vs_out, 3, &vs_info);
   make_info(gs, gs_in, 3, gs_out, 3, &gs_info);
   make_info(ps, ps_in, 3, NULL, 0, &ps_info);

   /* 三段：旧入口与五段入口逐字段相同（外壳与域两份键清空、阶段记 3 与 4、
    * has_tessellation 为假、补丁位置偏移为 0）。 */
   memset(&in, 0, sizeof(in));
   in.vertex = &vs_info;
   in.geometry = &gs_info;
   in.pixel = &ps_info;
   sink_reset();
   CHECK(d3d12_shader_link_gfx_with_geometry(&vs_info, &gs_info, &ps_info,
                                             false, &a) == NULL);
   CHECK(d3d12_shader_link_gfx_stages(&in, &b) == NULL);
   CHECK(link_results_equal(&a, &b));
   CHECK(!b.has_tessellation);
   CHECK(b.hull.stage == D3D12_GFX_SHADER_HULL && b.domain.stage ==
         D3D12_GFX_SHADER_DOMAIN);
   CHECK(b.hull.input_count == 0 && b.hull.output_count == 0 &&
         b.hull.patch_count == 0);
   CHECK(b.domain.input_count == 0 && b.domain.output_count == 0 &&
         b.domain.patch_count == 0);
   CHECK(b.patch_location_offset == 0);

   /* 两段：同样逐字段相同。 */
   memset(&in, 0, sizeof(in));
   in.vertex = &vs_info;
   in.pixel = &ps_info;
   sink_reset();
   CHECK(d3d12_shader_link_gfx(&vs_info, &ps_info, true, &a) == NULL);
   in.point_topology = true;
   CHECK(d3d12_shader_link_gfx_stages(&in, &b) == NULL);
   CHECK(link_results_equal(&a, &b));
   CHECK(b.vertex.point_topology && b.pixel.point_topology);
   printf("tess plain: empty hull and domain match the three-stage entries "
          "field by field\n");

   /* 外壳与域只给一段：按成对拒绝。 */
   make_tess_info(hs, tess_cp_two, 2, tess_cp_io, 3, tess_patch, 6, &hs_info);
   memset(&in, 0, sizeof(in));
   in.vertex = &vs_info;
   in.hull = &hs_info;
   sink_reset();
   CHECK(d3d12_shader_link_gfx_stages(&in, &b) != NULL);
   CHECK(strstr(b.reason, "hull and domain stages must be given together") !=
         NULL);
   CHECK(sink_count("graphics shader link rejected") == 1);

   /* 顶点段当外壳段：按种类拒绝。 */
   memset(&in, 0, sizeof(in));
   in.vertex = &vs_info;
   in.hull = &vs_info;
   in.domain = &hs_info;
   sink_reset();
   CHECK(d3d12_shader_link_gfx_stages(&in, &b) != NULL);
   CHECK(strstr(b.reason, "kind=1 is not hull (3)") != NULL);
   CHECK(sink_count("graphics shader link rejected") == 1);

   /* 外壳段当域段：按种类拒绝。 */
   memset(&in, 0, sizeof(in));
   in.vertex = &vs_info;
   in.hull = &hs_info;
   in.domain = &hs_info;
   sink_reset();
   CHECK(d3d12_shader_link_gfx_stages(&in, &b) != NULL);
   CHECK(strstr(b.reason, "kind=3 is not domain (4)") != NULL);
   CHECK(sink_count("graphics shader link rejected") == 1);
   printf("tess reject: unpaired hull, vertex as hull, hull as domain\n");
}

/* 第 24 项：网格管线的"网格→像素"链接。签名照语料的 dxc -dumpbin 输入与输出
 * 签名表填（语料即由同一个 dxc 编出；运行时把着色器的签名原样交给驱动的 DDI
 * 签名副本）：
 *   - ms_tri 的顶点输出组是 SV_Position（寄存器 0）与 COLOR0（寄存器 1），
 *     ps_mesh_color 读的 COLOR0 在寄存器 1；
 *   - ms_prim 的顶点输出组只有 SV_Position；图元输出组是 SV_PrimitiveID（寄存器
 *     0）、PRIMCOLOR0（寄存器 1）与 SV_CullPrimitive（系统值，不占寄存器行）；
 *     ps_mesh_prim 读 SV_Position（寄存器 0）、PRIMCOLOR0（寄存器 1）与
 *     SV_PrimitiveID（寄存器 2）。
 * 系统值一项不参加寄存器直连，像素签名里 SV_Position 与 SV_PrimitiveID 的寄存器
 * 号因此不影响对位结果，这里照 dxc 写出的值填。断言：COLOR0 对上顶点组、不按
 * 图元取值；PRIMCOLOR0 对上图元组、按图元取值；SV_PrimitiveID 是系统值，网格段
 * 把它当图元输出写出，也按图元取值。任务段的输入与输出（payload）进任务键。
 * 网格段与顶点段一起给出、以及任务段没有网格段时拒绝。
 *
 * 另有一组人为构造的签名核对当前规则的局限：顶点组与图元组的寄存器号各自从 0
 * 起编，同一个寄存器号上可以放不同的语义；规则先查图元组（见
 * d3d12_shader_link.c 的 link_mesh_pixel_inputs 上方的注释），因此像素段读这个
 * 寄存器时按图元取值。 */
static void
case_mesh_stages(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 tri_out[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 color_in[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 mesh_out[1];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 mesh_prim[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 ps_in[3];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 task_out[1];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 collide_out[2];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 collide_prim[1];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 collide_in[2];
   const struct d3d12_dxil_corpus_entry *tri =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_TRI];
   const struct d3d12_dxil_corpus_entry *ms =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_PRIM];
   const struct d3d12_dxil_corpus_entry *as =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_AS_BASIC];
   const struct d3d12_dxil_corpus_entry *color_ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_PS_MESH_COLOR];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_PS_MESH_PRIM];
   struct d3d12_shader_link_gfx_stages_input in;
   struct d3d12_shader_info tri_info;
   struct d3d12_shader_info color_ps_info;
   struct d3d12_shader_info collide_ms_info;
   struct d3d12_shader_info collide_ps_info;
   struct d3d12_shader_info as_info;
   struct d3d12_shader_info ms_info;
   struct d3d12_shader_info ps_info;
   struct d3d12_shader_link_result link;
   unsigned i;

   /* ms_tri 的顶点输出组与 ps_mesh_color 的输入：两项的寄存器号与掩码相同。 */
   set_entry(&tri_out[0], SV_POSITION, 0, 0xf);
   set_entry(&tri_out[1], SV_NONE, 1, 0xf);
   set_entry(&color_in[0], SV_POSITION, 0, 0xf);
   set_entry(&color_in[1], SV_NONE, 1, 0xf);

   /* ms_prim 的顶点输出组一项、图元输出组三项；SV_CullPrimitive 的系统值编号是
    * 25，不占寄存器行（寄存器写全 1）。 */
   set_entry(&mesh_out[0], SV_POSITION, 0, 0xf);
   set_entry(&mesh_prim[0], SV_PRIMITIVE_ID, 0, 0x1);
   set_entry(&mesh_prim[1], SV_NONE, 1, 0xf);
   set_entry(&mesh_prim[2], 25u, 0xffffffffu, 0);
   set_entry(&ps_in[0], SV_POSITION, 0, 0xf);
   set_entry(&ps_in[1], SV_NONE, 1, 0xf);
   set_entry(&ps_in[2], SV_PRIMITIVE_ID, 2, 0x1);
   set_entry(&task_out[0], SV_NONE, 0, 0xf);

   /* 人为构造的碰撞：顶点组的 COLOR0 与图元组的 PRIMCOLOR0 同在寄存器 0，语义
    * 不同；像素段的 COLOR0 在这个寄存器上。COLOR1 只在顶点组的寄存器 1 上。 */
   set_entry(&collide_out[0], SV_NONE, 0, 0xf);
   set_entry(&collide_out[1], SV_NONE, 1, 0xf);
   set_entry(&collide_prim[0], SV_NONE, 0, 0xf);
   set_entry(&collide_in[0], SV_NONE, 0, 0xf);
   set_entry(&collide_in[1], SV_NONE, 1, 0xf);

   /* ms_prim 与 ps_mesh_prim：图元输出组三项，像素段的三项输入按寄存器号与掩码
    * 对位。 */
   memset(&in, 0, sizeof(in));
   make_info(as, NULL, 0, task_out, 1, &as_info);
   make_info(ms, NULL, 0, mesh_out, 1, &ms_info);
   ms_info.primitive_count = 3;
   ms_info.primitive_signature = mesh_prim;
   make_info(ps, ps_in, 3, NULL, 0, &ps_info);
   in.task = &as_info;
   in.mesh = &ms_info;
   in.pixel = &ps_info;

   sink_reset();
   CHECK(d3d12_shader_link_gfx_stages(&in, &link) == NULL);
   CHECK(link.reason == NULL);
   CHECK(link.has_mesh && link.has_task && link.has_pixel);
   CHECK(!link.has_tessellation && !link.has_geometry);
   CHECK(link.mesh.stage == D3D12_GFX_SHADER_MESH);
   CHECK(link.task.stage == D3D12_GFX_SHADER_TASK);
   CHECK(link.mesh.output_count == 1 && link.mesh.patch_count == 3);
   CHECK(link.mesh.output[0].system_value == SV_POSITION);
   CHECK(link.mesh.patch[0].system_value == SV_PRIMITIVE_ID);
   CHECK(link.mesh.patch[1].reg == 1 && link.mesh.patch[1].location == 1);
   CHECK(link.task.output_count == 1);
   CHECK(link.pixel.input_count == 3);
   /* 第 0 项是 SV_Position（系统值，不按图元取值），第 1 项是 PRIMCOLOR0（对到
    * 图元组），第 2 项是 SV_PrimitiveID（系统值，网格段把它当图元输出写出）。 */
   CHECK((link.primitive_inputs & 1u) == 0);
   CHECK((link.primitive_inputs & 2u) != 0);
   CHECK((link.primitive_inputs & 4u) != 0);
   CHECK(link.linked_inputs == 1 && link.unwritten_inputs == 0);
   CHECK(link.linked_primitive_inputs == 1);
   printf("mesh stages: PRIMCOLOR0 at register 1 and SV_PrimitiveID per "
          "primitive, SV_Position not\n");

   /* 每项像素输入照签名条目记下寄存器号与掩码，用户量的位置号取寄存器号、分量号
    * 取掩码最低的置位；系统值不经位置号，两项记 0。 */
   for (i = 0; i < 3; i++) {
      CHECK(link.pixel.input[i].reg == (unsigned)ps_in[i].Register);
      CHECK(link.pixel.input[i].mask == ((unsigned)ps_in[i].Mask & 0xfu));
   }
   CHECK(link.pixel.input[0].location == 0 && link.pixel.input[0].component == 0);
   CHECK(link.pixel.input[1].location == 1 && link.pixel.input[1].component == 0);

   /* ms_tri 与 ps_mesh_color：COLOR0 对上顶点组的寄存器 1，不按图元取值。 */
   memset(&in, 0, sizeof(in));
   make_info(tri, NULL, 0, tri_out, 2, &tri_info);
   make_info(color_ps, color_in, 2, NULL, 0, &color_ps_info);
   in.mesh = &tri_info;
   in.pixel = &color_ps_info;

   sink_reset();
   CHECK(d3d12_shader_link_gfx_stages(&in, &link) == NULL);
   CHECK(link.mesh.output_count == 2 && link.mesh.patch_count == 0);
   CHECK(link.pixel.input_count == 2);
   CHECK(link.primitive_inputs == 0);
   CHECK(link.linked_inputs == 1 && link.unwritten_inputs == 0);
   CHECK(link.linked_primitive_inputs == 0);
   CHECK(sink_count("pixel input without mesh output") == 0);
   printf("mesh stages: COLOR0 at register 1 from the vertex group, not per "
          "primitive\n");

   /* 人为构造的碰撞：顶点组的 COLOR0 与图元组的 PRIMCOLOR0 同在寄存器 0，语义
    * 不同。规则先查图元组，所以像素段的这一项按图元取值（当前规则的局限）；寄存器
    * 1 只在顶点组上有，按顶点取值。 */
   memset(&in, 0, sizeof(in));
   make_info(ms, NULL, 0, collide_out, 2, &collide_ms_info);
   collide_ms_info.primitive_count = 1;
   collide_ms_info.primitive_signature = collide_prim;
   make_info(ps, collide_in, 2, NULL, 0, &collide_ps_info);
   in.mesh = &collide_ms_info;
   in.pixel = &collide_ps_info;

   sink_reset();
   CHECK(d3d12_shader_link_gfx_stages(&in, &link) == NULL);
   CHECK((link.primitive_inputs & 1u) != 0);
   CHECK((link.primitive_inputs & 2u) == 0);
   CHECK(link.linked_inputs == 2 && link.unwritten_inputs == 0);
   CHECK(link.linked_primitive_inputs == 1);
   printf("mesh stages: the primitive group wins on register 0 (both groups "
          "number their registers from 0)\n");

   /* 网格段与顶点段一起给出：拒绝。 */
   memset(&in, 0, sizeof(in));
   in.vertex = &ms_info;
   in.mesh = &ms_info;
   in.pixel = &ps_info;
   CHECK(d3d12_shader_link_gfx_stages(&in, &link) != NULL);
   CHECK(link.reason != NULL);

   /* 只给任务段、没有网格段：拒绝。 */
   memset(&in, 0, sizeof(in));
   in.task = &as_info;
   CHECK(d3d12_shader_link_gfx_stages(&in, &link) != NULL);
   CHECK(link.reason != NULL);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   case_internal_pipeline();
   case_two_outputs_one_read();
   case_zero_filled_input();
   case_clip_distance();
   case_interpolation_modes();
   case_table_full();
   case_no_pixel();
   case_reject();
   case_union_signature();
   case_key_equal();
   case_dxbc_link();
   case_dxbc_interpolation();
   case_dxbc_mixed();
   case_sample_index_input();
   case_pixel_system_value_inputs();
   case_locations_from_metadata();
   case_pixel_clip_input();
   case_geometry_stage();
   case_tessellation_stages();
   case_tessellation_geometry();
   case_tessellation_unwritten();
   case_tessellation_plain_and_reject();
   case_mesh_stages();
   d3d12_log_set_sink(NULL, NULL);
   printf("d3d12_shader_link_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
