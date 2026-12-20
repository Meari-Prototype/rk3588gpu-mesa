/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ShaderTGSI_test.c --
 *    d3d10umd 着色器翻译链的 PC 单测与离线普查工具。
 *
 *    链路与开发板一致：D3D10 token 流（DDI 收到的 pCode）→ Shader_tgsi_translate
 *    → TGSI 结构检查（相对寻址的临时寄存器必须落在带 ArrayID 的数组里）
 *    → tgsi_to_nir（假 pipe_screen：nir_options / caps 取 panfrost v10 的值，
 *    pan_screen.c）→ nir_validate_shader
 *    → panfrost 的 create_shader_state + shader_compile 两段（pan_shader.c）
 *    → pan_shader_compile（Valhall v10，Mali-G610）。
 *
 *    无参数：运行内置最小用例（手写 token 流），全过返回 0（meson test）。
 *      - 常量下标版：r0.x 来自立即数，tgsi_to_nir 的优化把数组访问折成常量，
 *        直接核输出值 = DXBC 语义（x[imm + r0.x] 的 base + relative）。
 *      - 动态下标版：r0.x 来自 cb0[0].x，核 NIR 里留着非常量下标的数组
 *        load/store，再过 panfrost 编译；大数组版核走了 scratch（tls_size > 0）。
 *      - 立即数常量缓冲 icb[r0.x + n] 的相对读（常量版核值、动态版核编译）。
 *      - 最小精度扩展 token（min16float）：同一程序带扩展 token，结果不变。
 *      - VS 写完输出提前 ret：NIR 里每个输出只在出口块写一次，panfrost 能编。
 *      - 第 257 个 indexable temp 拿不到 ArrayID：TGSI 检查要认出来。
 *      - GS：tgsi_to_nir 翻出 NIR 几何着色器（逐顶点数组输入、emit_vertex /
 *        end_primitive、shader_info.gs、SV_PrimitiveID），先走 mesa 通用的 GS 处理
 *        （nir_lower_io → 输出标量化 → nir_lower_gs_intrinsics，
 *        见 run_gs_pipeline）；核每个 emit 前输出读的是哪个输入的哪个顶点（顶点 / 寄存器
 *        相对下标、带邻接的图元、装在 .y / .z 的 RT 数组下标 / 视口下标），翻不了的回错不崩。
 *      - switch/case：常量选择子核折叠后的输出值（多个 case、default
 *        在中间、连续 case 共用一段、直落、不命中、switch 内 break、嵌套）；
 *        动态选择子与 switch 里的 CONT 核 NIR / panfrost 编译与 continue 的
 *        目标循环（不能落在合成的 switch 循环里）。
 *        另核：直落进 / 出 DEFAULT；循环里执行到的 CONT（不在 switch、
 *        一层 / 两层 switch 里）另做标量化 + 循环展开后核累加值；switch / 循环
 *        配不上的 TGSI（ureg 直接造）回错不崩。
 *      - 双源混合：写 o0 / o1 的 PS 在 dual_src_blend 变体里 o1 成
 *        DATA0 + dual_source_blend_index = 1、后端发 src1；key 为假时不变；
 *        选变体的判据 panfrost_blend_reads_src1（rt0 开混合且读 SRC1）。
 *      - !indirect：SV_VertexID 加 indexable temp 的 VS 整条链
 *        编过；tgsi_to_nir 的 !indirect 一类断言（普通 temp 读 / 写、系统值、
 *        立即数越界、采样器带 indirect，ureg 直接造）回错不崩。
 *      - sysval：每条链 lower 出来的 sysval 都要在
 *        panfrost_analyze_sysvals 的表里（panfrost_sysval_dirty_flags，文件模式同核）；
 *        资源的 sampleinfo / samplepos 出 TEXTURE_SAMPLES 且带纹理脏位。
 *      - 像素着色器的 SV_PrimitiveID：fl11probe tess_primid 的两份像素着色器（fxc 编出的
 *        原样 token）作系统值读（load_primitive_id），不留 PRIMITIVE_ID 的 varying 读与固定槽。
 *      - 几何着色器编译：每个 GS 用例再走驱动 create_gs_state 的 NIR 步骤
 *        （pan_gs.c：poly_nir_lower_gs 拆出主 GS / count / pre-GS / rast VS，*_poly intrinsic，
 *        越界线程判断），各程序进 panfrost 后端，打印寄存器 / 指令 / 字节；静态拓扑的主 GS
 *        编出来是空的（驱动不派发）。GS + 流输出（gs_so）核 rast 程序写流输出。每个 VS
 *        用例另编软件变体（GS 之前当计算程序运行，poly_nir_lower_vs_before_gs）。
 *      - 流输出：probe gs_so_vs 的 VS + 流输出声明（SV_Position + COLOR0，
 *        32 B/顶点）转成 xfb_info；XFB 程序（postprocess 之前克隆）没有 store_output、
 *        有两条 store_global、不读视口（位置是裁剪空间原值），能编；照旧在 postprocess
 *        之后克隆的对照组读视口。做不到的声明（寄存器不是输出、同一分量写两次、步长
 *        超过 2048 字节与元素超出步长）回 false。
 *      - 有类型 UAV 的图像格式（ShaderTGSI_uav.h）：五种返回类型在写入、有类型读、
 *        原子下的格式与枚举外的值逐个核；fl11probe uav_typed 的四个着色器（fxc
 *        编出的原样 token）核 TGSI 的格式、nir_opt_shrink_stores 前后写入的分量数，
 *        再过 panfrost 编译。
 *    有参数：每个参数是一个文件（裸 token 流，或 DXBC 容器取 SHDR/SHEX），逐个
 *      过整条链，打印一行 RESULT（带后端二进制摘要 bin_hash=；末尾
 *      gs=ok/FAIL/-：GS 的通用处理结果；GS 的 pan= 是 poly 拆出的各程序都编过，
 *      末尾另加 poly=<形状> main=… count=… pre_gs=… rast=…；--vs-sw 时 VS 末尾加
 *      vs_sw=…，不带时 VS / PS 的 RESULT 行保持不变；SM5 程序加
 *      model=<主>_<次>，计算阶段再加 group=<x>x<y>x<z>；SM4 行不加字段）。assert
 *      失败时进程直接 abort（退出码 3），普查脚本按文件逐个起进程。--tgsi /
 *      --nir 打印中间结果；--dual-src 按 key.fs.dual_src_blend = true 编 FS。开发板落盘的
 *      C:\rock5t\，可以直接传入进来。
 *    --dump-selftest：手动核 ShaderDump 的转储开关（开关文件
 *      C:\rock5t\ 不存在时成功与失败路径都不写盘；
 *      存在时失败路径写 C:\rock5t\
 *      all 开头时成功路径也写），运行完删掉写出的文件。
 *
 *    构建：本目录 meson.build（with_tests 且 gallium panfrost 时，只 x64 测试档）。
 * 文档：D11-SM5
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ShaderDump.h"
#include "ShaderParse.h"
#include "ShaderTGSI.h"
#include "ShaderTGSI_uav.h"

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_xfb_info.h"
#include "nir/tgsi_to_nir.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "tgsi/tgsi_dump.h"
#include "tgsi/tgsi_parse.h"
#include "tgsi/tgsi_scan.h"
#include "tgsi/tgsi_ureg.h"
#include "util/format/u_format.h"
#include "util/macros.h"
#include "util/mesa-sha1.h"
#include "util/ralloc.h"
#include "util/u_dynarray.h"
#include "util/u_memory.h"
#include "util/u_prim.h"

#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
/* 几何着色器的 NIR 步骤（poly 改写 + 驱动侧 lowering）与 VS 软件变体，
 * 与驱动 create_gs_state / create_vs_state 调同一组函数（pan_gs.c） */
#include "gallium/drivers/panfrost/pan_gs.h"
#include "gallium/drivers/panfrost/pan_tess.h"

#include "ShaderTestHarness.h"


/* ------------------------------------------------------------------------ */
/* 小汇编器：按 WDK d3d10/11TokenizedProgramFormat.hpp 的 ENCODE_* 宏拼 token */
/* ------------------------------------------------------------------------ */

struct prog {
   unsigned t[16384];
   unsigned n;
   unsigned ins;
};

struct ix {
   D3D10_SB_OPERAND_INDEX_REPRESENTATION rep;
   unsigned imm;
   unsigned rel_reg;
   unsigned rel_comp;
};

#define IMM(n)          ((struct ix){D3D10_SB_OPERAND_INDEX_IMMEDIATE32, (n), 0, 0})
#define REL(r, c)       ((struct ix){D3D10_SB_OPERAND_INDEX_RELATIVE, 0, (r), (c)})
#define IMMREL(n, r, c) ((struct ix){D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE, (n), (r), (c)})

#define C4    ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT)
#define MASK(m) (C4 | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) | (m))
#define XYZW  (C4 | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) | \
               ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_Y, \
                                                           D3D10_SB_4_COMPONENT_Z, D3D10_SB_4_COMPONENT_W))
#define SEL1(c) (C4 | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) | \
                 ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(c))
#define M_ALL D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL
#define M_X   D3D10_SB_OPERAND_4_COMPONENT_MASK_X
#define M_YW  (D3D10_SB_OPERAND_4_COMPONENT_MASK_Y | D3D10_SB_OPERAND_4_COMPONENT_MASK_W)
#define OPC(op) ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_##op)

static void
put(struct prog *p, unsigned v)
{
   if (p->n >= ARRAY_SIZE(p->t)) {
      fprintf(stderr, "test program too long\n");
      abort();
   }
   p->t[p->n++] = v;
}

static void
p_begin(struct prog *p, D3D10_SB_TOKENIZED_PROGRAM_TYPE type)
{
   p->n = 0;
   put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(type, 4, 0));
   put(p, 0);
}

static void
p_end(struct prog *p)
{
   p->t[1] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_LENGTH(p->n);
}

static void
i_begin(struct prog *p, unsigned opcode_token)
{
   p->ins = p->n;
   put(p, opcode_token);
}

static void
i_end(struct prog *p)
{
   p->t[p->ins] |= ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(p->n - p->ins);
}

/* 相对下标里的寄存器：r<reg>.<comp>（parse_relative_operand 只收 SELECT_1 + 1D 立即数下标） */
static void
put_rel(struct prog *p, const struct ix *ix)
{
   put(p, SEL1(ix->rel_comp) |
          ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP) |
          ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
          ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
   put(p, ix->rel_reg);
}

/* 非 0 时给 r# / o# / x# 操作数（含 dcl 里的）都带上这个扩展 token：模拟新编译器
 * 给 min16float / min10float 发的最小精度提示（d2d1.dll 的 VS/PS 大量使用）。 */
static unsigned g_ext_token;

static void
put_operand(struct prog *p, unsigned comp_bits, D3D10_SB_OPERAND_TYPE type,
            unsigned dim, const struct ix *ix)
{
   unsigned tok = comp_bits | ENCODE_D3D10_SB_OPERAND_TYPE(type) |
                  ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION((D3D10_SB_OPERAND_INDEX_DIMENSION)dim);
   bool ext = g_ext_token && (type == D3D10_SB_OPERAND_TYPE_TEMP ||
                              type == D3D10_SB_OPERAND_TYPE_OUTPUT ||
                              type == D3D10_SB_OPERAND_TYPE_INDEXABLE_TEMP);

   for (unsigned i = 0; i < dim; i++)
      tok |= ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(i, ix[i].rep);
   if (ext)
      tok |= ENCODE_D3D10_SB_OPERAND_EXTENDED(1);
   put(p, tok);
   if (ext)
      put(p, g_ext_token);
   for (unsigned i = 0; i < dim; i++) {
      if (ix[i].rep != D3D10_SB_OPERAND_INDEX_RELATIVE)
         put(p, ix[i].imm);
      if (ix[i].rep != D3D10_SB_OPERAND_INDEX_IMMEDIATE32)
         put_rel(p, &ix[i]);
   }
}

static void op_r(struct prog *p, unsigned bits, unsigned reg)
{ struct ix i[1] = {IMM(reg)}; put_operand(p, bits, D3D10_SB_OPERAND_TYPE_TEMP, 1, i); }
static void op_o(struct prog *p, unsigned bits, unsigned reg)
{ struct ix i[1] = {IMM(reg)}; put_operand(p, bits, D3D10_SB_OPERAND_TYPE_OUTPUT, 1, i); }
static void op_x(struct prog *p, unsigned bits, unsigned arr, struct ix idx)
{ struct ix i[2] = {IMM(arr), idx}; put_operand(p, bits, D3D10_SB_OPERAND_TYPE_INDEXABLE_TEMP, 2, i); }
static void op_cb(struct prog *p, unsigned bits, unsigned slot, unsigned reg)
{ struct ix i[2] = {IMM(slot), IMM(reg)}; put_operand(p, bits, D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER, 2, i); }
static void op_v(struct prog *p, unsigned bits, struct ix idx)
{ struct ix i[1] = {idx}; put_operand(p, bits, D3D10_SB_OPERAND_TYPE_INPUT, 1, i); }
static void op_icb(struct prog *p, unsigned bits, struct ix idx)
{ struct ix i[1] = {idx}; put_operand(p, bits, D3D10_SB_OPERAND_TYPE_IMMEDIATE_CONSTANT_BUFFER, 1, i); }

static void
op_imm4(struct prog *p, unsigned a, unsigned b, unsigned c, unsigned d)
{
   put(p, MASK(0) | ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
          ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
   put(p, a); put(p, b); put(p, c); put(p, d);
}

static void
op_imm1(struct prog *p, unsigned v)
{
   put(p, ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_1_COMPONENT) |
          ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
          ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
   put(p, v);
}

static unsigned
fbits(float f)
{
   union { float f; unsigned u; } v;
   v.f = f;
   return v.u;
}

static void
dcl_output(struct prog *p, unsigned reg, bool position)
{
   i_begin(p, position ? OPC(DCL_OUTPUT_SIV) : OPC(DCL_OUTPUT));
   op_o(p, MASK(M_ALL), reg);
   if (position)
      put(p, ENCODE_D3D10_SB_NAME(D3D10_SB_NAME_POSITION));
   i_end(p);
}

static void
dcl_temps(struct prog *p, unsigned n)
{
   i_begin(p, OPC(DCL_TEMPS));
   put(p, n);
   i_end(p);
}

static void
dcl_indexable(struct prog *p, unsigned x, unsigned count, unsigned comps)
{
   i_begin(p, OPC(DCL_INDEXABLE_TEMP));
   put(p, x);
   put(p, count);
   put(p, comps);
   i_end(p);
}

static void
dcl_cb(struct prog *p, unsigned slot, unsigned count)
{
   i_begin(p, OPC(DCL_CONSTANT_BUFFER) |
              ENCODE_D3D10_SB_D3D10_SB_CONSTANT_BUFFER_ACCESS_PATTERN(D3D10_SB_CONSTANT_BUFFER_IMMEDIATE_INDEXED));
   op_cb(p, XYZW, slot, count);
   i_end(p);
}

static void
dcl_gs_point(struct prog *p)
{
   i_begin(p, OPC(DCL_GS_INPUT_PRIMITIVE) | ENCODE_D3D10_SB_GS_INPUT_PRIMITIVE(D3D10_SB_PRIMITIVE_POINT));
   i_end(p);
   i_begin(p, OPC(DCL_GS_OUTPUT_PRIMITIVE_TOPOLOGY) |
              ENCODE_D3D10_SB_GS_OUTPUT_PRIMITIVE_TOPOLOGY(D3D10_SB_PRIMITIVE_TOPOLOGY_POINTLIST));
   i_end(p);
   i_begin(p, OPC(DCL_MAX_OUTPUT_VERTEX_COUNT));
   put(p, 1);
   i_end(p);
}

static void
dcl_outputs3(struct prog *p, D3D10_SB_TOKENIZED_PROGRAM_TYPE type)
{
   for (unsigned i = 0; i < 3; i++)
      dcl_output(p, i, i == 0 && type != D3D10_SB_PIXEL_SHADER);
}

/* r0.x = 1（常量版，iadd 走 OF_INT 立即数）或 cb0[0].x（动态版） */
static void
set_index(struct prog *p, bool dynamic)
{
   if (dynamic) {
      i_begin(p, OPC(MOV));
      op_r(p, MASK(M_X), 0);
      op_cb(p, SEL1(D3D10_SB_4_COMPONENT_X), 0, 0);
      i_end(p);
   } else {
      i_begin(p, OPC(IADD));
      op_r(p, MASK(M_X), 0);
      op_imm1(p, 1);
      op_imm1(p, 0);
      i_end(p);
   }
}

static void
ret(struct prog *p)
{
   i_begin(p, OPC(RET));
   i_end(p);
}

/* ------------------------------------------------------------------------ */
/* switch/case 用例的小工具 */
/* ------------------------------------------------------------------------ */

/* 无操作数指令：default / endswitch / break / continue / loop / endloop / endif */
static void
ins0(struct prog *p, unsigned opcode)
{
   i_begin(p, opcode);
   i_end(p);
}

/* r0.x = v：iadd r0.x, l(v), l(0)。iadd 走 OF_INT，常量选择子按整数位模式
 * （fxc 给 switch(常量) 生成的也是整数常量路径）。 */
static void
sel_const(struct prog *p, unsigned v)
{
   i_begin(p, OPC(IADD));
   op_r(p, MASK(M_X), 0);
   op_imm1(p, v);
   op_imm1(p, 0);
   i_end(p);
}

/* r0.x = cb0[0].x（动态选择子；调用前先 dcl_cb(p, 0, 1)） */
static void
sel_dynamic(struct prog *p)
{
   i_begin(p, OPC(MOV));
   op_r(p, MASK(M_X), 0);
   op_cb(p, SEL1(D3D10_SB_4_COMPONENT_X), 0, 0);
   i_end(p);
}

/* switch r0.x */
static void
switch_r0(struct prog *p)
{
   i_begin(p, OPC(SWITCH));
   op_r(p, SEL1(D3D10_SB_4_COMPONENT_X), 0);
   i_end(p);
}

/* case l(v)：CASE 的 1 分量立即数操作数（parser 把它复制到四分量，
 * d3d10umd 按 OF_UINT 走 ureg_imm4u）。 */
static void
case_l(struct prog *p, unsigned v)
{
   i_begin(p, OPC(CASE));
   op_imm1(p, v);
   i_end(p);
}

/* mov o<reg>, l(v)：把 float v 的位模式写进输出。 */
static void
mov_o_val(struct prog *p, unsigned reg, float v)
{
   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_ALL), reg);
   op_imm4(p, fbits(v), fbits(v), fbits(v), fbits(v));
   i_end(p);
}

/*
 *   dcl_temps 3
 *   dcl_indexableTemp x0[x0_count], 4
 *   dcl_indexableTemp x1[3], 4
 *   mov r2, l(100, 101, 102, 103) 普通临时寄存器，核不被数组覆盖
 *   mov x0[i], l(4i+1, 4i+2, 4i+3, 4i+4) 静态写
 *   mov x1[i], l(0, 0, 0, 0)
 *   r0.x = 1 / cb0[0].x
 *   mov x1[r0.x + 1].xyzw, x0[r0.x + 2] 立即数 + 相对：写、读
 *   mov x1[r0.x].yw, x0[r0.x] 纯相对：带部分写掩码的写、读
 *   mov o0, x1[r0.x + 1]                   → (13, 14, 15, 16)
 *   mov o1, x1[r0.x]                       → (0, 6, 0, 8)
 *   add o2, r2, x0[2] 静态读 → (109, 111, 113, 115)
 *   ret
 */
static void
gen_array_prog(struct prog *p, D3D10_SB_TOKENIZED_PROGRAM_TYPE type,
               bool dynamic, unsigned x0_count)
{
   p_begin(p, type);
   if (type == D3D10_SB_GEOMETRY_SHADER)
      dcl_gs_point(p);
   if (dynamic)
      dcl_cb(p, 0, 1);
   dcl_outputs3(p, type);
   dcl_temps(p, 3);
   dcl_indexable(p, 0, x0_count, 4);
   dcl_indexable(p, 1, 3, 4);

   i_begin(p, OPC(MOV));
   op_r(p, MASK(M_ALL), 2);
   op_imm4(p, fbits(100), fbits(101), fbits(102), fbits(103));
   i_end(p);
   for (unsigned i = 0; i < x0_count; i++) {
      i_begin(p, OPC(MOV));
      op_x(p, MASK(M_ALL), 0, IMM(i));
      op_imm4(p, fbits(4 * i + 1), fbits(4 * i + 2), fbits(4 * i + 3), fbits(4 * i + 4));
      i_end(p);
   }
   for (unsigned i = 0; i < 3; i++) {
      i_begin(p, OPC(MOV));
      op_x(p, MASK(M_ALL), 1, IMM(i));
      op_imm4(p, 0, 0, 0, 0);
      i_end(p);
   }
   set_index(p, dynamic);

   i_begin(p, OPC(MOV));
   op_x(p, MASK(M_ALL), 1, IMMREL(1, 0, D3D10_SB_4_COMPONENT_X));
   op_x(p, XYZW, 0, IMMREL(2, 0, D3D10_SB_4_COMPONENT_X));
   i_end(p);
   i_begin(p, OPC(MOV));
   op_x(p, MASK(M_YW), 1, REL(0, D3D10_SB_4_COMPONENT_X));
   op_x(p, XYZW, 0, REL(0, D3D10_SB_4_COMPONENT_X));
   i_end(p);

   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_ALL), 0);
   op_x(p, XYZW, 1, IMMREL(1, 0, D3D10_SB_4_COMPONENT_X));
   i_end(p);
   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_ALL), 1);
   op_x(p, XYZW, 1, REL(0, D3D10_SB_4_COMPONENT_X));
   i_end(p);
   i_begin(p, OPC(ADD));
   op_o(p, MASK(M_ALL), 2);
   op_r(p, XYZW, 2);
   op_x(p, XYZW, 0, IMM(2));
   i_end(p);
   /* GS 的输出在 emit 时才写出（tgsi_to_nir 在每个 EMIT 前存输出） */
   if (type == D3D10_SB_GEOMETRY_SHADER)
      ins0(p, OPC(EMIT));
   ret(p);
   p_end(p);
}

/*
 *   dcl_immediateConstantBuffer { (1,2,3,4), (5,6,7,8), (9,10,11,12) }
 *   r0.x = 1 / cb0[0].x
 *   mov o0, icb[r0.x + 1]    → (9, 10, 11, 12)
 *   mov o1, icb[r0.x]        → (5, 6, 7, 8)
 *   mov o2, icb[0] 静态 → (1, 2, 3, 4)
 */
static void
gen_icb_prog(struct prog *p, D3D10_SB_TOKENIZED_PROGRAM_TYPE type, bool dynamic)
{
   p_begin(p, type);
   put(p, ENCODE_D3D10_SB_CUSTOMDATA_CLASS(D3D10_SB_CUSTOMDATA_DCL_IMMEDIATE_CONSTANT_BUFFER));
   put(p, 2 + 12);
   for (unsigned i = 0; i < 12; i++)
      put(p, fbits(i + 1));
   if (dynamic)
      dcl_cb(p, 0, 1);
   dcl_outputs3(p, type);
   dcl_temps(p, 1);
   set_index(p, dynamic);

   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_ALL), 0);
   op_icb(p, XYZW, IMMREL(1, 0, D3D10_SB_4_COMPONENT_X));
   i_end(p);
   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_ALL), 1);
   op_icb(p, XYZW, REL(0, D3D10_SB_4_COMPONENT_X));
   i_end(p);
   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_ALL), 2);
   op_icb(p, XYZW, IMM(0));
   i_end(p);
   ret(p);
   p_end(p);
}

/*
 * 写完输出就提前返回（d2d1.dll 有一个 VS 这样剔除顶点）：
 *   mov r0.x, cb0[0].x
 *   if_nz r0.x
 *     mov o0/o1/o2, l(1)/l(2)/l(3)
 *     ret
 *   endif
 *   mov o0/o1/o2, l(4)/l(5)/l(6)
 *   ret
 */
static void
gen_early_return_prog(struct prog *p, D3D10_SB_TOKENIZED_PROGRAM_TYPE type)
{
   p_begin(p, type);
   dcl_cb(p, 0, 1);
   dcl_outputs3(p, type);
   dcl_temps(p, 1);
   set_index(p, true);
   i_begin(p, OPC(IF) | ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_NONZERO));
   op_r(p, SEL1(D3D10_SB_4_COMPONENT_X), 0);
   i_end(p);
   for (unsigned pass = 0; pass < 2; pass++) {
      for (unsigned i = 0; i < 3; i++) {
         float v = (float)(pass * 3 + i + 1);
         i_begin(p, OPC(MOV));
         op_o(p, MASK(M_ALL), i);
         op_imm4(p, fbits(v), fbits(v), fbits(v), fbits(v));
         i_end(p);
      }
      ret(p);
      if (pass == 0) {
         i_begin(p, OPC(ENDIF));
         i_end(p);
      }
   }
   p_end(p);
}

/*
 * 输入寄存器的相对寻址（VS，v0..v3 四个输入）：
 *   r0.x = 1 / cb0[0].x
 *   mov o0, v[r0.x]        → 常量版 v1
 *   mov o1, v[2 + r0.x]    → 常量版 v3
 *   mov o2, v0 静态 → v0
 *   ret
 */
static void
gen_input_indirect_prog(struct prog *p, bool dynamic)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   if (dynamic)
      dcl_cb(p, 0, 1);
   for (unsigned i = 0; i < 4; i++) {
      i_begin(p, OPC(DCL_INPUT));
      struct ix ix = IMM(i);
      put_operand(p, MASK(M_ALL), D3D10_SB_OPERAND_TYPE_INPUT, 1, &ix);
      i_end(p);
   }
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   set_index(p, dynamic);

   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_ALL), 0);
   op_v(p, XYZW, REL(0, D3D10_SB_4_COMPONENT_X));
   i_end(p);
   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_ALL), 1);
   op_v(p, XYZW, IMMREL(2, 0, D3D10_SB_4_COMPONENT_X));
   i_end(p);
   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_ALL), 2);
   op_v(p, XYZW, IMM(0));
   i_end(p);
   ret(p);
   p_end(p);
}

/* D3D 里有、d3d10umd 没实现的操作码（ShaderTGSI.c 的 TGSI_LOG_UNSUPPORTED
 * 表项）：翻译要回 NULL，不能 assert。sample_info 已实现（SM 4.1），用例改用 RESERVED0；
 * 只有一个 DWORD、放不下操作数的 sample_info 也要回错（ShaderParse.c 的长度闸），见
 * gen_truncated_op_prog。 */
static void
gen_unsupported_op_prog(struct prog *p)
{
   p_begin(p, D3D10_SB_PIXEL_SHADER);
   dcl_outputs3(p, D3D10_SB_PIXEL_SHADER);
   i_begin(p, ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_RESERVED0));
   i_end(p);
   ret(p);
   p_end(p);
}

/* 长度只有 1、放不下 1 个目的 + 1 个源操作数的 sampleinfo：
 * 解析器不能越过本条去读下一条，要标"没读懂"回错。 */
static void
gen_truncated_op_prog(struct prog *p)
{
   p_begin(p, D3D10_SB_PIXEL_SHADER);
   dcl_outputs3(p, D3D10_SB_PIXEL_SHADER);
   i_begin(p, ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_1_SB_OPCODE_SAMPLE_INFO));
   i_end(p);
   ret(p);
   p_end(p);
}

/* 超过 ureg 的 256 个数组（UREG_MAX_ARRAY_TEMPS，tgsi_ureg.c）：x0..x256 各 1 个元素 */
static void
gen_many_arrays_prog(struct prog *p)
{
   p_begin(p, D3D10_SB_PIXEL_SHADER);
   dcl_outputs3(p, D3D10_SB_PIXEL_SHADER);
   dcl_temps(p, 1);
   for (unsigned i = 0; i < 257; i++)
      dcl_indexable(p, i, 1, 4);
   set_index(p, false);
   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_ALL), 0);
   op_x(p, XYZW, 256, REL(0, D3D10_SB_4_COMPONENT_X));
   i_end(p);
   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_ALL), 1);
   op_x(p, XYZW, 0, REL(0, D3D10_SB_4_COMPONENT_X));
   i_end(p);
   ret(p);
   p_end(p);
}

/* ------------------------------------------------------------------------ */
/* switch/case 的 D3D token 流 */
/* ------------------------------------------------------------------------ */

/*
 *   r0.x = sel
 *   switch r0.x
 *     case 0: mov o0, l(10)  break
 *     case 1: mov o0, l(20)  break
 *     case 2: mov o0, l(30)  break
 *     default: mov o0, l(40)
 *   endswitch
 *   mov o1, l(55)
 *   ret
 * 常量选择子折叠后核 o0 = 命中臂的值、o1 = 55（ENDSWITCH 之后的代码正常）。
 */
static void
gen_switch_multi_prog(struct prog *p, unsigned sel)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   sel_const(p, sel);
   switch_r0(p);
   for (unsigned i = 0; i < 3; i++) {
      case_l(p, i);
      mov_o_val(p, 0, 10.0f * (i + 1));
      ins0(p, OPC(BREAK));
   }
   ins0(p, OPC(DEFAULT));
   mov_o_val(p, 0, 40.0f);
   ins0(p, OPC(ENDSWITCH));
   mov_o_val(p, 1, 55.0f);
   ret(p);
   p_end(p);
}

/* default 在中间：case 2 / default / case 5，各自 break；o1 = 66 收尾。 */
static void
gen_switch_default_mid_prog(struct prog *p, unsigned sel)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   sel_const(p, sel);
   switch_r0(p);
   case_l(p, 2);
   mov_o_val(p, 0, 22.0f);
   ins0(p, OPC(BREAK));
   ins0(p, OPC(DEFAULT));
   mov_o_val(p, 0, 44.0f);
   ins0(p, OPC(BREAK));
   case_l(p, 5);
   mov_o_val(p, 0, 55.0f);
   ins0(p, OPC(BREAK));
   ins0(p, OPC(ENDSWITCH));
   mov_o_val(p, 1, 66.0f);
   ret(p);
   p_end(p);
}

/* 连续 CASE 共用一段：case 2 / case 3 之间没有指令，都进同一段体写 o0 = 23。 */
static void
gen_switch_shared_prog(struct prog *p, unsigned sel)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   sel_const(p, sel);
   switch_r0(p);
   case_l(p, 1);
   mov_o_val(p, 0, 11.0f);
   ins0(p, OPC(BREAK));
   case_l(p, 2);
   case_l(p, 3);
   mov_o_val(p, 0, 23.0f);
   ins0(p, OPC(BREAK));
   ins0(p, OPC(ENDSWITCH));
   mov_o_val(p, 1, 66.0f);
   ret(p);
   p_end(p);
}

/* 直落：case 0 只写 o1 不 break，直落进 case 1 的 o0 = 20。 */
static void
gen_switch_fallthrough_prog(struct prog *p, unsigned sel)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   sel_const(p, sel);
   switch_r0(p);
   case_l(p, 0);
   mov_o_val(p, 1, 10.0f);
   case_l(p, 1);
   mov_o_val(p, 0, 20.0f);
   ins0(p, OPC(BREAK));
   ins0(p, OPC(ENDSWITCH));
   mov_o_val(p, 2, 40.0f);
   ret(p);
   p_end(p);
}

/* 不命中：sel = 9，case {1, 2}，没有 default。不命中也不能挂死，
 * ENDSWITCH 之后的 mov o0, l(55) 要正常执行。 */
static void
gen_switch_nomatch_prog(struct prog *p)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   sel_const(p, 9);
   switch_r0(p);
   case_l(p, 1);
   mov_o_val(p, 0, 11.0f);
   ins0(p, OPC(BREAK));
   case_l(p, 2);
   mov_o_val(p, 0, 22.0f);
   ins0(p, OPC(BREAK));
   ins0(p, OPC(ENDSWITCH));
   mov_o_val(p, 0, 55.0f);
   mov_o_val(p, 1, 77.0f);
   ret(p);
   p_end(p);
}

/* switch 套 switch：外层 switch(3) 的 default 里放内层 switch(3)（case 3 命中）。
 * 预扫描若把内层 CASE 收进外层，外层 any_match 会误判（外层 default 被跳过）。 */
static void
gen_switch_nested_prog(struct prog *p)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   sel_const(p, 3);
   switch_r0(p);                 /* 外层 switch(3) */
   case_l(p, 7);
   mov_o_val(p, 0, 70.0f);
   ins0(p, OPC(BREAK));
   ins0(p, OPC(DEFAULT));
   switch_r0(p);                 /* 内层 switch(3) */
   case_l(p, 3);
   mov_o_val(p, 0, 33.0f);
   ins0(p, OPC(BREAK));
   ins0(p, OPC(DEFAULT));
   mov_o_val(p, 0, 1.0f);
   ins0(p, OPC(ENDSWITCH));      /* 内层 endswitch */
   mov_o_val(p, 1, 88.0f);
   ins0(p, OPC(ENDSWITCH));      /* 外层 endswitch */
   mov_o_val(p, 2, 99.0f);
   ret(p);
   p_end(p);
}

/* switch 套循环：case 2 里放循环，循环里 break 只跳循环，循环后的 mov o1 照写。 */
static void
gen_switch_has_loop_prog(struct prog *p)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   sel_const(p, 2);
   switch_r0(p);
   case_l(p, 2);
   ins0(p, OPC(LOOP));
   mov_o_val(p, 0, 66.0f);
   ins0(p, OPC(BREAK));          /* 跳循环（跳出后又回到 case 体）*/
   ins0(p, OPC(ENDLOOP));
   mov_o_val(p, 1, 67.0f);
   ins0(p, OPC(BREAK));          /* 跳 switch */
   ins0(p, OPC(DEFAULT));
   mov_o_val(p, 0, 68.0f);
   ins0(p, OPC(ENDSWITCH));
   mov_o_val(p, 2, 69.0f);
   ret(p);
   p_end(p);
}

/* 循环里的 switch：case 1 里 break 只跳 switch，switch 之后的 mov o1 必须到。 */
static void
gen_switch_in_loop_prog(struct prog *p)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   sel_const(p, 1);
   ins0(p, OPC(LOOP));
   switch_r0(p);
   case_l(p, 1);
   mov_o_val(p, 0, 42.0f);
   ins0(p, OPC(BREAK));          /* 只跳 switch */
   ins0(p, OPC(DEFAULT));
   mov_o_val(p, 0, 43.0f);
   ins0(p, OPC(ENDSWITCH));
   mov_o_val(p, 1, 77.0f);       /* switch 之后的代码必须到 */
   ins0(p, OPC(BREAK));          /* 跳循环 */
   ins0(p, OPC(ENDLOOP));
   mov_o_val(p, 2, 88.0f);
   ret(p);
   p_end(p);
}

/* 循环里的 switch 里 CONT：选择子动态（cb0[0].x）。case 1 的 cont 要跳到
 * 外面那个 TGSI 循环，不是合成的 switch 循环（结构检查见测试）。 */
static void
gen_loop_switch_cont_prog(struct prog *p)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_cb(p, 0, 1);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   sel_dynamic(p);
   ins0(p, OPC(LOOP));
   switch_r0(p);
   case_l(p, 1);
   ins0(p, OPC(CONTINUE));       /* 外层循环的下一轮 */
   ins0(p, OPC(DEFAULT));
   ins0(p, OPC(BREAK));          /* 不命中：退出 switch */
   ins0(p, OPC(ENDSWITCH));
   mov_o_val(p, 0, 11.0f);
   ins0(p, OPC(BREAK));
   ins0(p, OPC(ENDLOOP));
   mov_o_val(p, 1, 22.0f);
   ret(p);
   p_end(p);
}

/* 普通循环里的 IF / BRK / CONT（现有循环翻译的回归；常量下 cont 不可达）。
 *   r0.x = 1
 *   loop { if r0.x { break } cont } endloop
 *   mov o0, l(5)
 */
static void
gen_loop_if_cont_prog(struct prog *p)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   sel_const(p, 1);
   ins0(p, OPC(LOOP));
   i_begin(p, OPC(IF) | ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_NONZERO));
   op_r(p, SEL1(D3D10_SB_4_COMPONENT_X), 0);
   i_end(p);
   ins0(p, OPC(BREAK));
   ins0(p, OPC(ENDIF));
   ins0(p, OPC(CONTINUE));
   ins0(p, OPC(ENDLOOP));
   mov_o_val(p, 0, 5.0f);
   ret(p);
   p_end(p);
}

/* 动态选择子（cb0[0].x）+ 多个 case + default + break：到不了常量折叠，
 * 核 NIR 过了、panfrost 编得过。 */
static void
gen_switch_dynamic_prog(struct prog *p)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_cb(p, 0, 1);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   sel_dynamic(p);
   switch_r0(p);
   case_l(p, 0);
   mov_o_val(p, 0, 10.0f);
   ins0(p, OPC(BREAK));
   case_l(p, 1);
   mov_o_val(p, 0, 20.0f);
   ins0(p, OPC(BREAK));
   ins0(p, OPC(DEFAULT));
   mov_o_val(p, 0, 40.0f);
   ins0(p, OPC(ENDSWITCH));
   mov_o_val(p, 1, 55.0f);
   ret(p);
   p_end(p);
}

/* 直落进 / 出 DEFAULT、执行到的 CONT（循环与 switch 里）的用例，
 * 期望值按 D3D / C 的 switch 语义手算。 */

#define SWZ_XXXX (C4 | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) | \
                  ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X, \
                                                              D3D10_SB_4_COMPONENT_X, D3D10_SB_4_COMPONENT_X))

/* <opcode> r<d>.x, r<a>.x, l(v)（iadd / ige / ieq） */
static void
alu_rri(struct prog *p, unsigned opcode, unsigned d, unsigned a, unsigned v)
{
   i_begin(p, opcode);
   op_r(p, MASK(M_X), d);
   op_r(p, SEL1(D3D10_SB_4_COMPONENT_X), a);
   op_imm1(p, v);
   i_end(p);
}

/* iadd r<d>.x, r<d>.x, r<a>.x */
static void
iadd_rr(struct prog *p, unsigned d, unsigned a)
{
   i_begin(p, OPC(IADD));
   op_r(p, MASK(M_X), d);
   op_r(p, SEL1(D3D10_SB_4_COMPONENT_X), d);
   op_r(p, SEL1(D3D10_SB_4_COMPONENT_X), a);
   i_end(p);
}

/* r<d>.x = v：iadd r<d>.x, l(v), l(0) */
static void
set_r(struct prog *p, unsigned d, unsigned v)
{
   i_begin(p, OPC(IADD));
   op_r(p, MASK(M_X), d);
   op_imm1(p, v);
   op_imm1(p, 0);
   i_end(p);
}

/* breakc_nz / continuec_nz r<a>.x */
static void
jumpc_nz(struct prog *p, unsigned opcode, unsigned a)
{
   i_begin(p, opcode | ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_NONZERO));
   op_r(p, SEL1(D3D10_SB_4_COMPONENT_X), a);
   i_end(p);
}

/* switch r<a>.x */
static void
switch_r(struct prog *p, unsigned a)
{
   i_begin(p, OPC(SWITCH));
   op_r(p, SEL1(D3D10_SB_4_COMPONENT_X), a);
   i_end(p);
}

/* itof o<o>, r<a>.xxxx */
static void
itof_o(struct prog *p, unsigned o, unsigned a)
{
   i_begin(p, OPC(ITOF));
   op_o(p, MASK(M_ALL), o);
   op_r(p, SWZ_XXXX, a);
   i_end(p);
}

/* default 在开头、直落进后面的 case：
 *   mov o0, l(0)  mov o1, l(0)
 *   switch r0.x
 *     default: mov o1, l(1)            （不 break，直落进 case 1）
 *     case 1:  mov o0, l(10)  break
 *     case 2:  mov o0, l(20)  break
 *   endswitch
 * sel = 9 → o0 = 10、o1 = 1；sel = 1 → 10 / 0；sel = 2 → 20 / 0 */
static void
gen_switch_default_first_prog(struct prog *p, unsigned sel)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   sel_const(p, sel);
   mov_o_val(p, 0, 0.0f);       /* 先写 0：没走到的臂不能靠 undef 折成期望值 */
   mov_o_val(p, 1, 0.0f);
   switch_r0(p);
   ins0(p, OPC(DEFAULT));
   mov_o_val(p, 1, 1.0f);
   case_l(p, 1);
   mov_o_val(p, 0, 10.0f);
   ins0(p, OPC(BREAK));
   case_l(p, 2);
   mov_o_val(p, 0, 20.0f);
   ins0(p, OPC(BREAK));
   ins0(p, OPC(ENDSWITCH));
   ret(p);
   p_end(p);
}

/* 直落进中间的 default：
 *   mov o0, l(0)  mov o1, l(0)
 *   switch r0.x
 *     case 1:  mov o1, l(5)            （不 break，直落进 default）
 *     default: mov o0, l(7)  break
 *     case 2:  mov o0, l(9)  break
 *   endswitch
 * sel = 1 → o0 = 7、o1 = 5；sel = 2 → 9 / 0；sel = 3 → 7 / 0 */
static void
gen_switch_ft_into_default_prog(struct prog *p, unsigned sel)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 1);
   sel_const(p, sel);
   mov_o_val(p, 0, 0.0f);       /* 先写 0：没走到的臂不能靠 undef 折成期望值 */
   mov_o_val(p, 1, 0.0f);
   switch_r0(p);
   case_l(p, 1);
   mov_o_val(p, 1, 5.0f);
   ins0(p, OPC(DEFAULT));
   mov_o_val(p, 0, 7.0f);
   ins0(p, OPC(BREAK));
   case_l(p, 2);
   mov_o_val(p, 0, 9.0f);
   ins0(p, OPC(BREAK));
   ins0(p, OPC(ENDSWITCH));
   ret(p);
   p_end(p);
}

/* 循环里 switch 内执行到的 CONT（levels = 1：一层 switch；2：两层 switch，
 * CONT 在内层，要逐层退两个 switch 再对 TGSI 循环 continue）：
 *   r1.x = 0（轮次）  r2.x = 0（累加）
 *   loop
 *     ige r3.x, r1.x, l(4)   breakc_nz r3.x
 *     iadd r1.x, r1.x, l(1)
 *     switch r1.x
 *       case 2:
 *         [levels = 2: switch r1.x  case 2: continue  default: break  endswitch
 *                      iadd r2.x, r2.x, l(100)  break]
 *         [levels = 1: continue]
 *       default: break
 *     endswitch
 *     iadd r2.x, r2.x, r1.x
 *   endloop
 *   itof o0, r2.xxxx
 * 手算：r1 = 1 → +1；r1 = 2 → continue（两处 iadd 都不到）；r1 = 3 → +3；
 * r1 = 4 → +4；r2 = 8。中间那层 switch 不续退：1 + 100 + 3 + 4 = 108；
 * CONT 打到合成循环：死循环、折不出常量。 */
static void
gen_loop_switch_cont_val_prog(struct prog *p, unsigned levels)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 4);
   set_r(p, 1, 0);
   set_r(p, 2, 0);
   ins0(p, OPC(LOOP));
   alu_rri(p, OPC(IGE), 3, 1, 4);
   jumpc_nz(p, OPC(BREAKC), 3);
   alu_rri(p, OPC(IADD), 1, 1, 1);
   switch_r(p, 1);
   case_l(p, 2);
   if (levels == 2) {
      switch_r(p, 1);
      case_l(p, 2);
      ins0(p, OPC(CONTINUE));
      ins0(p, OPC(DEFAULT));
      ins0(p, OPC(BREAK));
      ins0(p, OPC(ENDSWITCH));
      alu_rri(p, OPC(IADD), 2, 2, 100);
      ins0(p, OPC(BREAK));
   } else {
      ins0(p, OPC(CONTINUE));
   }
   ins0(p, OPC(DEFAULT));
   ins0(p, OPC(BREAK));
   ins0(p, OPC(ENDSWITCH));
   iadd_rr(p, 2, 1);
   ins0(p, OPC(ENDLOOP));
   itof_o(p, 0, 2);
   mov_o_val(p, 1, 55.0f);
   ret(p);
   p_end(p);
}

/* 普通循环里执行到的 CONT（不在 switch 里；现有循环翻译的回归）：
 *   r1.x = 0  r2.x = 0
 *   loop
 *     ige r3.x, r1.x, l(3)   breakc_nz r3.x
 *     iadd r1.x, r1.x, l(1)
 *     ieq r3.x, r1.x, l(2)   continuec_nz r3.x
 *     iadd r2.x, r2.x, r1.x
 *   endloop
 *   itof o0, r2.xxxx
 * 手算：r1 = 1 → +1；r1 = 2 → continue；r1 = 3 → +3；r2 = 4（CONT 当 break：1）。 */
static void
gen_loop_cont_val_prog(struct prog *p)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   dcl_outputs3(p, D3D10_SB_VERTEX_SHADER);
   dcl_temps(p, 4);
   set_r(p, 1, 0);
   set_r(p, 2, 0);
   ins0(p, OPC(LOOP));
   alu_rri(p, OPC(IGE), 3, 1, 3);
   jumpc_nz(p, OPC(BREAKC), 3);
   alu_rri(p, OPC(IADD), 1, 1, 1);
   alu_rri(p, OPC(IEQ), 3, 1, 2);
   jumpc_nz(p, OPC(CONTINUEC), 3);
   iadd_rr(p, 2, 1);
   ins0(p, OPC(ENDLOOP));
   itof_o(p, 0, 2);
   mov_o_val(p, 1, 55.0f);
   ret(p);
   p_end(p);
}


/* ------------------------------------------------------------------------ */
/* 内置用例 */
/* ------------------------------------------------------------------------ */

static void
expect_out(const struct chain_result *r, const char *name, unsigned i,
           float a, float b, float c, float d)
{
   const unsigned want[4] = {fbits(a), fbits(b), fbits(c), fbits(d)};

   CHECK(r->out_const[i], "%s o%u: output is not a folded constant", name, i);
   if (!r->out_const[i])
      return;
   for (unsigned k = 0; k < 4; k++) {
      CHECK(r->out[i][k] == want[k], "%s o%u.%c = 0x%08x, want 0x%08x",
            name, i, "xyzw"[k], r->out[i][k], want[k]);
   }
}

static void
test_array_const(D3D10_SB_TOKENIZED_PROGRAM_TYPE type, const char *name)
{
   static struct prog p;
   struct chain_result r;

   gen_array_prog(&p, type, false, 4);
   run_chain(name, p.t, &r);
   CHECK(r.tgsi.arrays == 2, "%s: arrays=%u", name, r.tgsi.arrays);
   CHECK(r.tgsi.temp_ind_writes == 2 && r.tgsi.temp_ind_reads == 4,
         "%s: temp indirect r/w = %u/%u", name, r.tgsi.temp_ind_reads, r.tgsi.temp_ind_writes);
   CHECK(r.tgsi.bad_temp_ind == 0, "%s: bad_temp_ind=%u", name, r.tgsi.bad_temp_ind);
   CHECK(r.nir_done, "%s: no NIR", name);
   expect_out(&r, name, 0, 13, 14, 15, 16);
   expect_out(&r, name, 1, 0, 6, 0, 8);
   expect_out(&r, name, 2, 109, 111, 113, 115);
   if (type == D3D10_SB_GEOMETRY_SHADER) {
      /* tgsi_to_nir 把 GS 翻成 NIR GS（输出在 emit 前写），走通用 GS 处理 */
      CHECK(r.gs_done && r.gs.ok, "%s: GS lowering failed", name);
      CHECK(r.gs.emits == 1, "%s: emits=%u, want 1", name, r.gs.emits);
      return;
   }
   CHECK(r.pan_ok, "%s: panfrost compile failed", name);
}

/* 同 test_array_const，但所有 r# / o# / x# 操作数都带最小精度扩展 token：结果必须一样 */
static void
test_min_precision(D3D10_SB_TOKENIZED_PROGRAM_TYPE type, const char *name)
{
   static struct prog p;
   struct chain_result r;

   g_ext_token = ENCODE_D3D10_SB_EXTENDED_OPERAND_TYPE(D3D10_SB_EXTENDED_OPERAND_MODIFIER) |
                 ENCODE_D3D11_SB_OPERAND_MIN_PRECISION(D3D11_SB_OPERAND_MIN_PRECISION_FLOAT_16);
   gen_array_prog(&p, type, false, 4);
   g_ext_token = 0;
   run_chain(name, p.t, &r);
   CHECK(r.nir_done, "%s: no NIR", name);
   expect_out(&r, name, 0, 13, 14, 15, 16);
   expect_out(&r, name, 1, 0, 6, 0, 8);
   expect_out(&r, name, 2, 109, 111, 113, 115);
   CHECK(r.pan_ok, "%s: panfrost compile failed", name);
}

static void
test_array_dynamic(D3D10_SB_TOKENIZED_PROGRAM_TYPE type, const char *name,
                   unsigned x0_count, bool want_tls)
{
   static struct prog p;
   struct chain_result r;

   gen_array_prog(&p, type, true, x0_count);
   run_chain(name, p.t, &r);
   CHECK(r.tgsi.bad_temp_ind == 0, "%s: bad_temp_ind=%u", name, r.tgsi.bad_temp_ind);
   CHECK(r.nir_done, "%s: no NIR", name);
   CHECK(r.nir.ind_loads >= 1 && r.nir.ind_stores >= 1,
         "%s: NIR indirect load/store = %u/%u", name, r.nir.ind_loads, r.nir.ind_stores);
   CHECK(r.pan_ok, "%s: panfrost compile failed", name);
   if (want_tls)
      CHECK(r.pan.tls_size > 0, "%s: expected scratch (tls_size > 0)", name);
}

static void
test_icb(D3D10_SB_TOKENIZED_PROGRAM_TYPE type, const char *name, bool dynamic)
{
   static struct prog p;
   struct chain_result r;

   gen_icb_prog(&p, type, dynamic);
   run_chain(name, p.t, &r);
   CHECK(r.tgsi.imm_ind_reads == 2, "%s: imm indirect reads = %u", name, r.tgsi.imm_ind_reads);
   CHECK(r.nir_done, "%s: no NIR", name);
   if (!dynamic) {
      expect_out(&r, name, 0, 9, 10, 11, 12);
      expect_out(&r, name, 1, 5, 6, 7, 8);
      expect_out(&r, name, 2, 1, 2, 3, 4);
   } else {
      CHECK(r.nir.ind_loads >= 1, "%s: NIR indirect loads = %u", name, r.nir.ind_loads);
   }
   CHECK(r.pan_ok, "%s: panfrost compile failed", name);
}

static void
test_early_return(D3D10_SB_TOKENIZED_PROGRAM_TYPE type, const char *name)
{
   static struct prog p;
   struct chain_result r;

   gen_early_return_prog(&p, type);
   run_chain(name, p.t, &r);
   CHECK(r.nir_done, "%s: no NIR", name);
   if (type == D3D10_SB_VERTEX_SHADER) {
      /* tgsi_to_nir 收成每个输出一次写、在出口块（不在控制流里）。o0 是
       * SV_Position，另写一份到 GENERIC[0]（阶段之间按寄存器号对接，D3D11 功能
       * 规范 4.4.3），所以 3 个输出寄存器是 4 次写。 */
      CHECK(r.nir.out_stores == 4 && r.nir.out_stores_in_cf == 0,
            "%s: output stores = %u (in cf %u)", name, r.nir.out_stores, r.nir.out_stores_in_cf);
   }
   CHECK(r.pan_ok, "%s: panfrost compile failed", name);
}

static void
test_many_arrays(void)
{
   static struct prog p;
   struct chain_result r;

   /* 第 257 个数组拿不到 ArrayID：d3d10umd 直接让翻译失败（回 NULL、
    * Create*Shader 回错），不产出相对读不在数组里的 TGSI。 */
   gen_many_arrays_prog(&p);
   run_chain("ps_257_arrays", p.t, &r);
   CHECK(r.xlate_failed, "ps_257_arrays: translate should fail cleanly");
   CHECK(!r.nir_done, "ps_257_arrays: should stop before tgsi_to_nir");
}

/* 输入寄存器相对寻址 */
static void
test_input_indirect(bool dynamic, const char *name)
{
   static struct prog p;
   struct chain_result r;

   gen_input_indirect_prog(&p, dynamic);
   run_chain(name, p.t, &r);
   CHECK(r.nir_done, "%s: no NIR", name);
   if (!dynamic) {
      /* 下标折成常量后各输出直接是对应输入：v[1]、v[2+1]、v[0] */
      CHECK(r.out_input[0] == 1, "%s o0 reads input %d, want 1", name, r.out_input[0]);
      CHECK(r.out_input[1] == 3, "%s o1 reads input %d, want 3", name, r.out_input[1]);
      CHECK(r.out_input[2] == 0, "%s o2 reads input %d, want 0", name, r.out_input[2]);
   } else {
      /* 动态下标：o0 的选择链要读到 v0..v3 全部四个输入 */
      CHECK(r.nir.in_loads >= 4, "%s: input loads = %u, want >= 4", name, r.nir.in_loads);
   }
   CHECK(r.pan_ok, "%s: panfrost compile failed", name);
}

/* D3D VS 的输入在 TGSI / NIR 里没有类型（float vec4），送进 panfrost
 * 后端前要全是 uint32（LD_ATTR.auto），否则整数顶点格式（D2D 画字的 R16G16_SINT /
 * R32_SINT 实例数据）被硬件转成浮点，VS 的 I2F / 位运算全错，文字整段不出。 */
static void
test_vs_input_untyped(void)
{
   static struct prog p;
   struct chain_result r;

   gen_input_indirect_prog(&p, false);
   run_chain("vs_input_untyped", p.t, &r);
   CHECK(r.pan_ok, "vs_input_untyped: panfrost compile failed");
   CHECK(r.pan.vs_in_u32 >= 3 && r.pan.vs_in_f32 == 0,
         "vs_input_untyped: VS load_input u32=%u f32=%u, want u32 >= 3 and f32 == 0",
         r.pan.vs_in_u32, r.pan.vs_in_f32);
   fprintf(stdout, "vs_input_untyped: VS load_input u32=%u f32=%u\n", r.pan.vs_in_u32,
           r.pan.vs_in_f32);
}

/* probe d2d_dualsrc 的 PS（HLSL_PS_DS）：
 *   dcl_output o0.xyzw
 *   dcl_output o1.xyzw          （with_o1 时）
 *   mov o0, l(1, 1, 1, 1)
 *   mov o1, l(0, 0, 0, 0.5)     （with_o1 时）
 *   ret */
static void
gen_dual_src_ps(struct prog *p, bool with_o1)
{
   p_begin(p, D3D10_SB_PIXEL_SHADER);
   dcl_output(p, 0, false);
   if (with_o1)
      dcl_output(p, 1, false);
   mov_o_val(p, 0, 1.0f);
   if (with_o1) {
      i_begin(p, OPC(MOV));
      op_o(p, MASK(M_ALL), 1);
      op_imm4(p, fbits(0.0f), fbits(0.0f), fbits(0.0f), fbits(0.5f));
      i_end(p);
   }
   ret(p);
   p_end(p);
}

/* 双源混合。dual_src_blend 变体里 o1 要成 DATA0 + dual_source_blend_index = 1，
 * 后端发 blend2_pan（blend_src1_type = float32，混合着色器从 r4-r7 拿 src1）；
 * key 为假（混合态不读 SRC1）时不改输出，DATA1 留着、不发 src1；
 * 只写 o0 的 PS 两种 key 编出的二进制逐字节相同。 */
static void
test_ps_dual_src(void)
{
   static struct prog p;
   struct chain_result r0, r1, s0, s1;

   gen_dual_src_ps(&p, true);
   g_dual_src = false;
   run_chain("ps_dual_src(key off)", p.t, &r0);
   g_dual_src = true;
   run_chain("ps_dual_src(key on)", p.t, &r1);
   g_dual_src = false;

   CHECK(r0.pan_ok && r1.pan_ok, "ps_dual_src: panfrost compile failed");
   CHECK(r0.pan.data1_stores == 1 && r0.pan.dual_src_stores == 0 &&
         r0.pan.blend_src1_type == nir_type_invalid,
         "ps_dual_src(key off): DATA1 stores=%u dual-index stores=%u src1 type=0x%x, "
         "want 1 / 0 / invalid (unchanged path)",
         r0.pan.data1_stores, r0.pan.dual_src_stores, r0.pan.blend_src1_type);
   CHECK(r1.pan.data1_stores == 0 && r1.pan.dual_src_stores == 1 &&
         r1.pan.blend_src1_type == nir_type_float32,
         "ps_dual_src(key on): DATA1 stores=%u dual-index stores=%u src1 type=0x%x, "
         "want 0 / 1 / float32 (blend2_pan)",
         r1.pan.data1_stores, r1.pan.dual_src_stores, r1.pan.blend_src1_type);
   CHECK(strcmp(r0.pan.sha1, r1.pan.sha1) != 0,
         "ps_dual_src: key on/off gave the same binary");
   fprintf(stdout, "ps_dual_src: key off DATA1=%u idx1=%u src1=0x%x; key on DATA1=%u idx1=%u src1=0x%x\n",
           r0.pan.data1_stores, r0.pan.dual_src_stores, r0.pan.blend_src1_type,
           r1.pan.data1_stores, r1.pan.dual_src_stores, r1.pan.blend_src1_type);

   gen_dual_src_ps(&p, false);
   g_dual_src = false;
   run_chain("ps_single_out(key off)", p.t, &s0);
   g_dual_src = true;
   run_chain("ps_single_out(key on)", p.t, &s1);
   g_dual_src = false;
   CHECK(s0.pan_ok && s1.pan_ok, "ps_single_out: panfrost compile failed");
   CHECK(s0.pan.sha1[0] && !strcmp(s0.pan.sha1, s1.pan.sha1),
         "ps_single_out: key on changed a PS without o1 (%s vs %s)", s0.pan.sha1, s1.pan.sha1);
   CHECK(s1.pan.blend_src1_type == nir_type_invalid,
         "ps_single_out(key on): src1 type=0x%x, want invalid", s1.pan.blend_src1_type);
}

/* 按 fl11probe opt_sref 的 ps_ref 形态构造像素着色器。ps_5_0 声明 oStencilRef
 * （操作数类型 41，没有寄存器号），mov oStencilRef.x, l(90)，颜色输出 o0 的值与
 * ps_ref 相同（0.25/0.75/0/1）。模板参考值要落成 TGSI 的 STENCIL 输出。 */
static void
gen_ps_stencil_ref(struct prog *p, bool stencil)
{
   p->n = 0;
   put(p, ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(D3D10_SB_PIXEL_SHADER, 5, 0));
   put(p, 0);
   if (stencil) {
      i_begin(p, OPC(DCL_OUTPUT));
      put(p, ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_TYPE(DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
      i_end(p);
   }
   dcl_output(p, 0, false);
   dcl_temps(p, 1);
   if (stencil) {
      i_begin(p, OPC(MOV));
      put(p, ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_TYPE(DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
      op_imm1(p, 90);
      i_end(p);
   }
   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_ALL), 0);
   op_imm4(p, fbits(0.25f), fbits(0.75f), 0, fbits(1.0f));
   i_end(p);
   ret(p);
   p_end(p);
}

/* 扫 TGSI：有没有 STENCIL 输出声明，写这个输出的 MOV 的目的掩码与写入的立即数。
 * 标量输出经临时寄存器落到输出（ShaderTGSI.c 的 scalar_output_dst 先写临时寄存器
 * 的 .x，flush_pending_outputs 再 MOV 到输出），所以写入值按"立即数 → 临时寄存器的
 * .x → 输出"追一层；直接从立即数 MOV 到输出的也认。
 * 返回 false = 没有声明或没有写它的 MOV。 */
static bool
tgsi_stencil_ref_write(const struct tgsi_token *tokens, unsigned *decl_mask,
                       unsigned *write_mask, unsigned *imm)
{
   struct tgsi_parse_context pc;
   bool declared = false, saw_mov = false;
   unsigned reg = 0;
   /* ureg 把立即数令牌统一排在指令之前，先收集，写它的 MOV 里再按源下标与 x 的
    * swizzle 取。 */
   unsigned imm_values[64][4];
   unsigned imm_count = 0;
   /* 各临时寄存器 .x 最近一次由立即数写入的值；0 = 不是立即数。 */
   unsigned temp_x[64] = {0};

   *decl_mask = *write_mask = *imm = 0;
   tgsi_parse_init(&pc, tokens);
   while (!tgsi_parse_end_of_tokens(&pc)) {
      tgsi_parse_token(&pc);
      if (pc.FullToken.Token.Type == TGSI_TOKEN_TYPE_DECLARATION) {
         const struct tgsi_full_declaration *d = &pc.FullToken.FullDeclaration;

         if (d->Declaration.File == TGSI_FILE_OUTPUT &&
             d->Semantic.Name == TGSI_SEMANTIC_STENCIL) {
            declared = true;
            reg = d->Range.First;
            *decl_mask = d->Declaration.UsageMask;
         }
      } else if (pc.FullToken.Token.Type == TGSI_TOKEN_TYPE_INSTRUCTION) {
         const struct tgsi_full_instruction *ins = &pc.FullToken.FullInstruction;
         const struct tgsi_src_register *src = &ins->Src[0].Register;
         unsigned value = 0;

         if (ins->Instruction.Opcode != TGSI_OPCODE_MOV)
            continue;
         if (src->File == TGSI_FILE_IMMEDIATE && src->Index < imm_count)
            value = imm_values[src->Index][src->SwizzleX];
         else if (src->File == TGSI_FILE_TEMPORARY && src->SwizzleX == 0 &&
                  src->Index < ARRAY_SIZE(temp_x))
            value = temp_x[src->Index];

         if (ins->Dst[0].Register.File == TGSI_FILE_TEMPORARY &&
             ins->Dst[0].Register.Index < ARRAY_SIZE(temp_x) &&
             (ins->Dst[0].Register.WriteMask & TGSI_WRITEMASK_X))
            temp_x[ins->Dst[0].Register.Index] = value;

         if (declared && ins->Dst[0].Register.File == TGSI_FILE_OUTPUT &&
             ins->Dst[0].Register.Index == reg) {
            saw_mov = true;
            *write_mask = ins->Dst[0].Register.WriteMask;
            *imm = value;
         }
      } else if (pc.FullToken.Token.Type == TGSI_TOKEN_TYPE_IMMEDIATE &&
                 imm_count < ARRAY_SIZE(imm_values)) {
         for (unsigned c = 0; c < 4; c++)
            imm_values[imm_count][c] = pc.FullToken.FullImmediate.u[c].Uint;
         imm_count++;
      }
   }
   tgsi_parse_free(&pc);
   return declared && saw_mov && *imm != 0;
}

/* 模板参考值写成 .x 时 tgsi_to_nir 取第 1 个分量（.y）读不到，
 * 第一遍的 REPLACE 落成 API 参考值 0，第二遍 EQUAL 90 整片失败（opt_sref）。核
 * 声明与写的掩码都是 .y、写入值是 90；没有 oStencilRef 的像素着色器不产生 STENCIL
 * 输出。 */
static void
test_ps_stencil_ref(void)
{
   static struct prog p;
   struct chain_result r;
   const struct tgsi_token *tokens;
   nir_shader *nir;
   nir_variable *stencil_var = NULL;
   unsigned output_mapping[PIPE_MAX_SHADER_OUTPUTS];
   unsigned decl_mask = 0, write_mask = 0, imm = 0;

   gen_ps_stencil_ref(&p, true);
   run_chain("ps_stencil_ref", p.t, &r);
   CHECK(r.nir_done, "ps_stencil_ref: no NIR");
   CHECK(r.pan_ok, "ps_stencil_ref: panfrost compile failed");
   expect_out(&r, "ps_stencil_ref", 0, 0.25f, 0.75f, 0.0f, 1.0f);

   tokens = Shader_tgsi_translate(p.t, output_mapping);
   CHECK(tokens != NULL, "ps_stencil_ref: translation failed");
   if (tokens) {
      CHECK(tgsi_stencil_ref_write(tokens, &decl_mask, &write_mask, &imm),
            "ps_stencil_ref: no STENCIL output declaration or write");
      CHECK(decl_mask == TGSI_WRITEMASK_Y,
            "ps_stencil_ref: STENCIL declared mask 0x%x, want .y (0x%x)",
            decl_mask, TGSI_WRITEMASK_Y);
      CHECK(write_mask == TGSI_WRITEMASK_Y,
            "ps_stencil_ref: STENCIL write mask 0x%x, want .y (0x%x)",
            write_mask, TGSI_WRITEMASK_Y);
      CHECK(imm == 90, "ps_stencil_ref: STENCIL write value %u, want 90", imm);

      nir = tgsi_to_nir(tokens, &g_screen, false);
      CHECK(nir != NULL, "ps_stencil_ref: tgsi_to_nir failed");
      if (nir) {
         CHECK(nir->info.outputs_written & BITFIELD64_BIT(FRAG_RESULT_STENCIL),
               "ps_stencil_ref: outputs_written 0x%llx has no FRAG_RESULT_STENCIL",
               (unsigned long long)nir->info.outputs_written);
         nir_foreach_shader_out_variable(var, nir) {
            if (var->data.location == FRAG_RESULT_STENCIL)
               stencil_var = var;
         }
         CHECK(stencil_var != NULL, "ps_stencil_ref: no FRAG_RESULT_STENCIL variable");
         ralloc_free(nir);
      }
      fprintf(stdout, "ps_stencil_ref: STENCIL decl mask=0x%x write mask=0x%x value=%u\n",
              decl_mask, write_mask, imm);
      FREE((void *)tokens);
   }

   gen_ps_stencil_ref(&p, false);
   run_chain("ps_no_stencil_ref", p.t, &r);
   CHECK(r.nir_done, "ps_no_stencil_ref: no NIR");
   CHECK(r.pan_ok, "ps_no_stencil_ref: panfrost compile failed");
   tokens = Shader_tgsi_translate(p.t, output_mapping);
   CHECK(tokens != NULL, "ps_no_stencil_ref: translation failed");
   if (tokens) {
      CHECK(!tgsi_stencil_ref_write(tokens, &decl_mask, &write_mask, &imm),
            "ps_no_stencil_ref: produced a STENCIL output");
      nir = tgsi_to_nir(tokens, &g_screen, false);
      CHECK(nir != NULL, "ps_no_stencil_ref: tgsi_to_nir failed");
      if (nir) {
         CHECK(!(nir->info.outputs_written & BITFIELD64_BIT(FRAG_RESULT_STENCIL)),
               "ps_no_stencil_ref: outputs_written has FRAG_RESULT_STENCIL");
         ralloc_free(nir);
      }
      FREE((void *)tokens);
   }
   fprintf(stdout, "ps_no_stencil_ref: no STENCIL output\n");
}

/* fl11probe opt_vprt_vs 的顶点着色器 opt_vs_both：Windows SDK 10.0.26100 的
 * fxc /T vs_5_0 /E opt_vs_both 编出的 SHEX 正文。探针运行时用 d3dcompiler_47 的
 * D3DCompile、标志 0 编同一段 HLSL；fxc 不带选项时的优化级与标志 0 相同（都是
 * D3DCOMPILE_OPTIMIZATION_LEVEL1），开发板上 d3dcompiler_47 的版本不同时指令可能
 * 略有出入 [推断]。o0 位置，o1 颜色；两个系统值装在同一个寄存器：o2.x 写视口号
 * 15 - SV_InstanceID，o2.y 写渲染目标层号 SV_InstanceID。 */
static const unsigned vs_vprt_both[] = {
   0x00010050, 0x0000007f, 0x0100086a, 0x04000060, 0x00101012, 0x00000000,
   0x00000006, 0x04000060, 0x00101012, 0x00000001, 0x00000008, 0x04000067,
   0x001020f2, 0x00000000, 0x00000001, 0x03000065, 0x001020f2, 0x00000001,
   0x04000067, 0x00102012, 0x00000002, 0x00000005, 0x04000067, 0x00102022,
   0x00000002, 0x00000004, 0x02000068, 0x00000001, 0x0a000020, 0x00100032,
   0x00000000, 0x00101006, 0x00000000, 0x00004002, 0x00000001, 0x00000002,
   0x00000000, 0x00000000, 0x0f000037, 0x00102032, 0x00000000, 0x00100046,
   0x00000000, 0x00004002, 0x40400000, 0x40400000, 0x00000000, 0x00000000,
   0x00004002, 0xbf800000, 0xbf800000, 0x00000000, 0x00000000, 0x08000036,
   0x001020c2, 0x00000000, 0x00004002, 0x00000000, 0x00000000, 0x00000000,
   0x3f800000, 0x0b000026, 0x0000d000, 0x00100072, 0x00000000, 0x00101006,
   0x00000001, 0x00004002, 0x00000025, 0x00000053, 0x0000001d, 0x00000000,
   0x0b00004e, 0x0000d000, 0x00100072, 0x00000000, 0x00100246, 0x00000000,
   0x00004002, 0x000000c8, 0x000000be, 0x000000a0, 0x00000000, 0x0a00001e,
   0x00100072, 0x00000000, 0x00100246, 0x00000000, 0x00004002, 0x00000010,
   0x00000020, 0x00000040, 0x00000000, 0x05000056, 0x00100072, 0x00000000,
   0x00100246, 0x00000000, 0x0a000038, 0x00102072, 0x00000001, 0x00100246,
   0x00000000, 0x00004002, 0x3b808081, 0x3b808081, 0x3b808081, 0x00000000,
   0x05000036, 0x00102082, 0x00000001, 0x00004001, 0x3f800000, 0x0800001e,
   0x00102012, 0x00000002, 0x8010100a, 0x00000041, 0x00000001, 0x00004001,
   0x0000000f, 0x05000036, 0x00102022, 0x00000002, 0x0010100a, 0x00000001,
   0x0100003e,
};

/* 只写渲染目标层号的顶点着色器（单遍画立方体六面一类的写法）：同一个 fxc 的
 * /T vs_5_0 编出的 SHEX 正文，o0 位置，o1.x 写层号 SV_InstanceID。不写视口号，建状态
 * 时不改输出。 */
static const unsigned vs_rt_only[] = {
   0x00010050, 0x0000003c, 0x0100086a, 0x04000060, 0x00101012, 0x00000000,
   0x00000006, 0x04000060, 0x00101012, 0x00000001, 0x00000008, 0x04000067,
   0x001020f2, 0x00000000, 0x00000001, 0x04000067, 0x00102012, 0x00000001,
   0x00000004, 0x02000068, 0x00000001, 0x0a000020, 0x00100032, 0x00000000,
   0x00101006, 0x00000000, 0x00004002, 0x00000001, 0x00000002, 0x00000000,
   0x00000000, 0x0f000037, 0x00102032, 0x00000000, 0x00100046, 0x00000000,
   0x00004002, 0x40400000, 0x40400000, 0x00000000, 0x00000000, 0x00004002,
   0xbf800000, 0xbf800000, 0x00000000, 0x00000000, 0x08000036, 0x001020c2,
   0x00000000, 0x00004002, 0x00000000, 0x00000000, 0x00000000, 0x3f800000,
   0x05000036, 0x00102012, 0x00000001, 0x0010100a, 0x00000001, 0x0100003e,
};

/* ShaderTestHarness.c（nir_lower_io 的类型大小，与 pan_shader.c 同一个） */
int glsl_type_size(const struct glsl_type *type, bool bindless);

/* 有使用者的 deref 指令个数。nir_lower_io 之后输出变量的 deref_var 已经没有使用者，
 * 后端的 nir_opt_dce 会删掉，不计；有使用者（还有 load_deref / store_deref 读写变量）的
 * 删不掉，会进 bi_emit_instr。 */
static unsigned
count_live_derefs(nir_shader *nir)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_deref &&
                !nir_def_is_unused(&nir_instr_as_deref(instr)->def))
               n++;
         }
      }
   }
   return n;
}

static nir_intrinsic_instr *
find_store_output(nir_shader *nir, unsigned location)
{
   nir_intrinsic_instr *found = NULL;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_store_output &&
                nir_intrinsic_io_semantics(intr).location == location)
               found = intr;
         }
      }
   }
   return found;
}

/* 写渲染目标层号（writes_viewport 时还写视口号）的硬件顶点程序：顶点着色器本身，
 * 或域改写成的顶点程序，建状态或改写之后的 NIR。先核 NIR：没有带使用者的 deref，
 * 层号（与视口号）的 store_output 都在，视口号的值是算出来的、不是读临时变量。再按
 * panfrost_shader_compile 的顶点分支（缺省键，IDVS）编：系统值降低、视口变换按号取
 * （写视口号时走驱动的 panfrost_nir_lower_vs_viewport_sysvals，系统值表多出视口数组的
 * 地址与个数；不写时只降系统值）、资源编号与后期纹理降低，编过 v10；按 IDVS 编出，
 * 写层号的位置程序要求扩展位置 FIFO（info.vs.needs_extended_fifo，pan_csf.c 据此选
 * FIFO 格式）。有带使用者的 deref 时不进后端：bi_emit_instr 的断言会让整个测试进程
 * 中止。 */
static void
check_hw_vs_variant(const char *name, nir_shader *nir, bool writes_viewport)
{
   const unsigned derefs = count_live_derefs(nir);
   CHECK(derefs == 0, "%s: %u deref instruction(s) with uses left for the backend",
         name, derefs);

   nir_intrinsic_instr *vp = find_store_output(nir, VARYING_SLOT_VIEWPORT);
   nir_intrinsic_instr *layer = find_store_output(nir, VARYING_SLOT_LAYER);
   CHECK((vp != NULL) == writes_viewport,
         "%s: store_output to VARYING_SLOT_VIEWPORT %s", name,
         writes_viewport ? "missing" : "present without a viewport index");
   CHECK(layer != NULL, "%s: no store_output to VARYING_SLOT_LAYER", name);
   if (vp) {
      nir_def *value = vp->src[0].ssa;

      /* 跳过单分量的 mov，看值从哪里来 */
      while (nir_def_instr(value) != NULL &&
             nir_def_instr(value)->type == nir_instr_type_alu &&
             nir_instr_as_alu(nir_def_instr(value))->op == nir_op_mov)
         value = nir_instr_as_alu(nir_def_instr(value))->src[0].src.ssa;

      nir_instr *def = nir_def_instr(value);
      const bool from_temp =
         def != NULL && def->type == nir_instr_type_intrinsic &&
         nir_instr_as_intrinsic(def)->intrinsic == nir_intrinsic_load_deref;
      CHECK(!from_temp, "%s: the viewport index is read back from a temporary "
                        "variable", name);
   }

   if (derefs != 0)
      return;

   nir_shader *s = nir_shader_clone(NULL, nir);
   struct panfrost_sysvals sysvals = {0};
   bool has_addr = false, has_count = false;
   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .fixed_varying_mask = pan_get_fixed_varying_mask(s->info.outputs_written),
      .pushable_ubos = BITFIELD_BIT(0),
      .robust_descriptors = true,
   };

   nir_inline_sysval(s, nir_intrinsic_load_noperspective_varyings_pan, 0);
   /* 与 panfrost_shader_compile 的顶点分支同一判据：光栅化变体写了视口号才走按号取的
    * 一路，否则只降系统值 */
   if (s->info.outputs_written & VARYING_BIT_VIEWPORT) {
      CHECK(panfrost_nir_lower_vs_viewport_sysvals(s, 10, &sysvals),
            "%s: viewport transform not switched to the viewport index", name);
   } else {
      panfrost_nir_lower_sysvals(s, 10, &sysvals);
   }
   for (unsigned i = 0; i < sysvals.sysval_count; i++) {
      has_addr |= sysvals.sysvals[i] == PAN_SYSVAL_VIEWPORT_ARRAY_ADDR;
      has_count |= sysvals.sysvals[i] == PAN_SYSVAL_VIEWPORT_ARRAY_COUNT;
   }
   CHECK((has_addr && has_count) == writes_viewport,
         "%s: viewport array address/count sysvals %s (%u sysvals)", name,
         writes_viewport ? "missing" : "present", sysvals.sysval_count);
   nir_validate_shader(s, "after the viewport index lowering");

   if (sysvals.sysval_count)
      inputs.pushable_ubos |= BITFIELD_BIT(1); /* PAN_UBO_SYSVALS */
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof info);
   pan_shader_compile(s, &inputs, &binary, &info);
   CHECK(binary.size > 0, "%s: panfrost compile produced no binary", name);
   CHECK(info.vs.idvs, "%s: not compiled as an IDVS vertex program", name);
   CHECK(info.vs.needs_extended_fifo,
         "%s: writes the layer but does not ask for the extended position FIFO",
         name);
   fprintf(stdout, "%s: live derefs=0, %s stores present, "
                   "%u sysvals (viewport array %s), bytes=%u idvs=%d "
                   "extended_fifo=%d\n",
           name, writes_viewport ? "viewport and layer" : "layer",
           sysvals.sysval_count, has_addr && has_count ? "yes" : "no",
           binary.size, info.vs.idvs, info.vs.needs_extended_fifo);
   util_dynarray_fini(&binary);
   ralloc_free(s);
}

/* 顶点着色器写渲染目标层号，writes_viewport 时同时写视口号（opt_vprt_vs）。按驱动
 * 的次序走：建状态时 pan_shader.c 的 panfrost_create_shader_state（预处理、早期纹理
 * 降低、nir_lower_io、克隆几何着色器之前的软件变体、后处理、TGSI 输入改型），软件
 * 变体按 panfrost_gs_compile_vs_sw 编，硬件变体见 check_hw_vs_variant。位置输出排到
 * 视口号之后由编译器做（pan_nir_order_position_after_viewport_index），建状态时不改
 * 输出。
 *
 * 判据：两份 NIR 里都没有带使用者的 deref（后端 bi_emit_instr 不认 deref，遇到就断言
 * "should've been lowered"；开发板上三个架构的探针都在建状态时编软件变体这一处
 * 中止）；硬件变体的判据见 check_hw_vs_variant。 */
static void
run_vs_viewport_layer(const char *name, const unsigned *code,
                      bool writes_viewport)
{
   const struct tgsi_token *tokens = Shader_tgsi_translate(code, NULL);

   CHECK(tokens != NULL, "%s: translation failed (%s)", name,
         dx10_shader_fatal_reason());
   if (!tokens)
      return;

   nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   CHECK(nir != NULL, "%s: tgsi_to_nir failed", name);
   if (!nir)
      return;

   const uint64_t written = nir->info.outputs_written;
   CHECK((written & BITFIELD64_BIT(VARYING_SLOT_LAYER)) &&
            !!(written & BITFIELD64_BIT(VARYING_SLOT_VIEWPORT)) == writes_viewport,
         "%s: outputs_written 0x%llx, want LAYER%s", name,
         (unsigned long long)written, writes_viewport ? " and VIEWPORT" : " only");

   pan_preprocess_nir(nir, TEST_GPU_ID);
   pan_nir_lower_texture_early(nir, TEST_GPU_ID);
   nir_lower_io(nir, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);
   /* 几何着色器之前的软件变体：驱动建状态时就编（panfrost_gs_compile_vs_sw），
    * 在 nir_lower_io 之后、后处理之前克隆。开发板上探针先在这一份上断言。 */
   nir_shader *sw_nir = panfrost_gs_vs_sw_nir(nir, NULL);
   pan_postprocess_nir(nir, TEST_GPU_ID);
   panfrost_nir_retype_tgsi_vs_inputs(nir);
   nir_validate_shader(nir, "after the CSO steps");

   CHECK(sw_nir != NULL, "%s: no software variant NIR", name);
   if (sw_nir) {
      pan_postprocess_nir(sw_nir, TEST_GPU_ID);
      panfrost_nir_retype_tgsi_vs_inputs(sw_nir);
      const unsigned sw_derefs = count_live_derefs(sw_nir);
      CHECK(sw_derefs == 0, "%s: %u deref instruction(s) with uses left in the "
                            "software variant", name, sw_derefs);
      if (sw_derefs == 0) {
         struct pan_result swr;
         CHECK(compile_panfrost_variant_ex(sw_nir, &swr, true) && swr.bytes > 0 &&
                  swr.sysvals_unknown == 0,
               "%s: software variant compile failed", name);
         fprintf(stdout, "%s: software variant live derefs=0 bytes=%u\n", name,
                 swr.bytes);
      }
      ralloc_free(sw_nir);
   }

   check_hw_vs_variant(name, nir, writes_viewport);
   ralloc_free(nir);
}

static void
test_vs_viewport_layer(void)
{
   run_vs_viewport_layer("vs_vprt_both", vs_vprt_both, true);
   run_vs_viewport_layer("vs_rt_only", vs_rt_only, false);
}

/* fl11probe opt_vprt_ds 的域着色器 opt_ds：同一个 fxc 的 /T ds_5_0 /E opt_ds 编出的
 * SHEX 正文（与 vs_vprt_both 同一取法）。三角形域，控制点 0 的 TEXCOORD0 是实例号；
 * 与顶点着色器一样，o2.x 写视口号 15 - 实例号，o2.y 写层号 = 实例号。 */
static const unsigned ds_vprt_both[] = {
   0x00040050, 0x00000083, 0x01001893, 0x01001095, 0x0100086a, 0x0200005f,
   0x0001c072, 0x0400005f, 0x00219072, 0x00000003, 0x00000000, 0x0400005f,
   0x00219012, 0x00000003, 0x00000001, 0x04000067, 0x001020f2, 0x00000000,
   0x00000001, 0x03000065, 0x001020f2, 0x00000001, 0x04000067, 0x00102012,
   0x00000002, 0x00000005, 0x04000067, 0x00102022, 0x00000002, 0x00000004,
   0x02000068, 0x00000001, 0x07000038, 0x00100072, 0x00000000, 0x0001c556,
   0x00219246, 0x00000001, 0x00000000, 0x09000032, 0x00100072, 0x00000000,
   0x00219246, 0x00000000, 0x00000000, 0x0001c006, 0x00100246, 0x00000000,
   0x09000032, 0x00102072, 0x00000000, 0x00219246, 0x00000002, 0x00000000,
   0x0001caa6, 0x00100246, 0x00000000, 0x05000036, 0x00102082, 0x00000000,
   0x00004001, 0x3f800000, 0x0c000026, 0x0000d000, 0x00100072, 0x00000000,
   0x00004002, 0x00000025, 0x00000053, 0x0000001d, 0x00000000, 0x00219006,
   0x00000000, 0x00000001, 0x0b00004e, 0x0000d000, 0x00100072, 0x00000000,
   0x00100246, 0x00000000, 0x00004002, 0x000000c8, 0x000000be, 0x000000a0,
   0x00000000, 0x0a00001e, 0x00100072, 0x00000000, 0x00100246, 0x00000000,
   0x00004002, 0x00000010, 0x00000020, 0x00000040, 0x00000000, 0x05000056,
   0x00100072, 0x00000000, 0x00100246, 0x00000000, 0x0a000038, 0x00102072,
   0x00000001, 0x00100246, 0x00000000, 0x00004002, 0x3b808081, 0x3b808081,
   0x3b808081, 0x00000000, 0x05000036, 0x00102082, 0x00000001, 0x00004001,
   0x3f800000, 0x0900001e, 0x00102012, 0x00000002, 0x00004001, 0x0000000f,
   0x8021900a, 0x00000041, 0x00000000, 0x00000001, 0x06000036, 0x00102022,
   0x00000002, 0x0021900a, 0x00000000, 0x00000001, 0x0100003e,
};

/* 域着色器写视口号与渲染目标层号（opt_vprt_ds）。按驱动的次序走：绘制时
 * pan_tess.c 的 panfrost_tes_compile（pan_tess.h 的 panfrost_tes_compile_nir 把域改写成
 * IDVS 顶点程序，再补预处理、早期纹理降低与后处理），之后与顶点着色器同一个硬件变体
 * 的编法。域没有建状态时的那一步：poly 之后输出已是 store_output，视口号排在视口
 * 变换的读之前。判据同 test_vs_viewport_layer 的硬件变体部分。 */
static void
test_ds_viewport_layer(void)
{
   /* 域走带三段签名的翻译入口，签名按字节码的声明生成（test_translate）。 */
   const struct tgsi_token *tokens = test_translate(ds_vprt_both, NULL, NULL);

   CHECK(tokens != NULL, "ds_vprt_both: translation failed (%s)",
         dx10_shader_fatal_reason());
   if (!tokens)
      return;

   nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   CHECK(nir != NULL, "ds_vprt_both: tgsi_to_nir failed");
   if (!nir)
      return;

   CHECK((nir->info.outputs_written & BITFIELD64_BIT(VARYING_SLOT_VIEWPORT)) &&
            (nir->info.outputs_written & BITFIELD64_BIT(VARYING_SLOT_LAYER)),
         "ds_vprt_both: outputs_written 0x%llx lacks VIEWPORT or LAYER",
         (unsigned long long)nir->info.outputs_written);

   nir = panfrost_tes_compile_nir(nir, false, false);
   pan_preprocess_nir(nir, TEST_GPU_ID);
   pan_nir_lower_texture_early(nir, TEST_GPU_ID);
   pan_postprocess_nir(nir, TEST_GPU_ID);
   nir_validate_shader(nir, "ds_vprt_both: after the hardware variant steps");
   CHECK(nir->info.stage == MESA_SHADER_VERTEX,
         "ds_vprt_both: the hardware variant is not a vertex program");

   check_hw_vs_variant("ds_vprt_both", nir, true);
   ralloc_free(nir);
}

/* 选变体的判据 panfrost_blend_reads_src1（pan_shader.c）：rt0 开混合且四个
 * 因子里有 SRC1_* / INV_SRC1_* 才算；混合关、logicop、只用 SRC_ALPHA、只有 rt1 读 SRC1 都不算 */
static void
test_blend_reads_src1(void)
{
   struct pipe_blend_state b;

   CHECK(!panfrost_blend_reads_src1(NULL), "blend_reads_src1(NULL) = true");

   /* ClearType（D2D）：src = ONE、dst = INV_SRC1_COLOR */
   memset(&b, 0, sizeof b);
   b.rt[0].blend_enable = 1;
   b.rt[0].rgb_func = b.rt[0].alpha_func = PIPE_BLEND_ADD;
   b.rt[0].rgb_src_factor = b.rt[0].alpha_src_factor = PIPE_BLENDFACTOR_ONE;
   b.rt[0].rgb_dst_factor = PIPE_BLENDFACTOR_INV_SRC1_COLOR;
   b.rt[0].alpha_dst_factor = PIPE_BLENDFACTOR_INV_SRC_ALPHA;
   CHECK(panfrost_blend_reads_src1(&b), "blend_reads_src1(rgb dst INV_SRC1_COLOR) = false");

   b.rt[0].rgb_dst_factor = PIPE_BLENDFACTOR_INV_SRC_ALPHA;
   b.rt[0].alpha_dst_factor = PIPE_BLENDFACTOR_SRC1_ALPHA;
   CHECK(panfrost_blend_reads_src1(&b), "blend_reads_src1(alpha dst SRC1_ALPHA) = false");

   b.logicop_enable = 1;
   CHECK(!panfrost_blend_reads_src1(&b), "blend_reads_src1(logicop) = true");
   b.logicop_enable = 0;

   b.rt[0].blend_enable = 0;
   CHECK(!panfrost_blend_reads_src1(&b), "blend_reads_src1(rt0 blend off) = true");

   /* 常规 alpha 混合（dwm 常用）：不读 SRC1 → 变体 key 不变 */
   memset(&b, 0, sizeof b);
   b.rt[0].blend_enable = 1;
   b.rt[0].rgb_src_factor = b.rt[0].alpha_src_factor = PIPE_BLENDFACTOR_SRC_ALPHA;
   b.rt[0].rgb_dst_factor = b.rt[0].alpha_dst_factor = PIPE_BLENDFACTOR_INV_SRC_ALPHA;
   b.rt[1].blend_enable = 1;
   b.rt[1].rgb_src_factor = PIPE_BLENDFACTOR_SRC1_COLOR;
   CHECK(!panfrost_blend_reads_src1(&b), "blend_reads_src1(rt0 SRC_ALPHA, rt1 SRC1) = true");
   fprintf(stdout, "blend_reads_src1: checked\n");
}

/* ------------------------------------------------------------------------ */
/* switch/case 的语义 */
/* ------------------------------------------------------------------------ */

/* 多个 case + 每个 case 里 break + ENDSWITCH 之后继续：sel = 2 → 30 / 55 */
static void
test_switch_multi(void)
{
   static struct prog p;
   struct chain_result r;

   gen_switch_multi_prog(&p, 2);
   run_chain("vs_switch_multi", p.t, &r);
   CHECK(r.nir_done, "vs_switch_multi: no NIR");
   expect_out(&r, "vs_switch_multi", 0, 30, 30, 30, 30);
   expect_out(&r, "vs_switch_multi", 1, 55, 55, 55, 55);
   CHECK(r.pan_ok, "vs_switch_multi: panfrost compile failed");
}

/* default 在中间（case 2 / default / case 5）：sel = 2 → 22、3 → 44、5 → 55 */
static void
test_switch_default_mid(void)
{
   static struct prog p;
   struct chain_result r;
   static const struct { unsigned sel; float want; } cases[] = {
      { 2, 22.0f }, { 3, 44.0f }, { 5, 55.0f },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      char name[64];

      snprintf(name, sizeof name, "vs_switch_default_mid%u", cases[i].sel);
      gen_switch_default_mid_prog(&p, cases[i].sel);
      run_chain(name, p.t, &r);
      CHECK(r.nir_done, "%s: no NIR", name);
      expect_out(&r, name, 0, cases[i].want, cases[i].want, cases[i].want, cases[i].want);
      expect_out(&r, name, 1, 66, 66, 66, 66);
      CHECK(r.pan_ok, "%s: panfrost compile failed", name);
   }
}

/* 连续 CASE 共用一段（case 2 / case 3）：sel = 2 与 3 都 → 23；对照 sel = 1 → 11 */
static void
test_switch_shared(void)
{
   static struct prog p;
   struct chain_result r;
   static const struct { unsigned sel; float want; } cases[] = {
      { 2, 23.0f }, { 3, 23.0f }, { 1, 11.0f },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      char name[64];

      snprintf(name, sizeof name, "vs_switch_shared%u", cases[i].sel);
      gen_switch_shared_prog(&p, cases[i].sel);
      run_chain(name, p.t, &r);
      CHECK(r.nir_done, "%s: no NIR", name);
      expect_out(&r, name, 0, cases[i].want, cases[i].want, cases[i].want, cases[i].want);
      expect_out(&r, name, 1, 66, 66, 66, 66);
      CHECK(r.pan_ok, "%s: panfrost compile failed", name);
   }
}

/* 直落：sel = 0 → case 0 的 o1 = 10 与 case 1 的 o0 = 20 都到；sel = 1 → 只 o0 = 20 */
static void
test_switch_fallthrough(void)
{
   static struct prog p;
   struct chain_result r;

   gen_switch_fallthrough_prog(&p, 0);
   run_chain("vs_switch_fallthrough_sel0", p.t, &r);
   CHECK(r.nir_done, "vs_switch_fallthrough_sel0: no NIR");
   expect_out(&r, "vs_switch_fallthrough_sel0", 0, 20, 20, 20, 20);
   expect_out(&r, "vs_switch_fallthrough_sel0", 1, 10, 10, 10, 10);
   expect_out(&r, "vs_switch_fallthrough_sel0", 2, 40, 40, 40, 40);
   CHECK(r.pan_ok, "vs_switch_fallthrough_sel0: panfrost compile failed");

   gen_switch_fallthrough_prog(&p, 1);
   run_chain("vs_switch_fallthrough_sel1", p.t, &r);
   CHECK(r.nir_done, "vs_switch_fallthrough_sel1: no NIR");
   expect_out(&r, "vs_switch_fallthrough_sel1", 0, 20, 20, 20, 20);
   expect_out(&r, "vs_switch_fallthrough_sel1", 2, 40, 40, 40, 40);
   CHECK(r.pan_ok, "vs_switch_fallthrough_sel1: panfrost compile failed");
}

/* 不命中（sel = 9，无 default）：ENDSWITCH 之后的 mov o0/o1 正常到 */
static void
test_switch_nomatch(void)
{
   static struct prog p;
   struct chain_result r;

   gen_switch_nomatch_prog(&p);
   run_chain("vs_switch_nomatch", p.t, &r);
   CHECK(r.nir_done, "vs_switch_nomatch: no NIR");
   expect_out(&r, "vs_switch_nomatch", 0, 55, 55, 55, 55);
   expect_out(&r, "vs_switch_nomatch", 1, 77, 77, 77, 77);
   CHECK(r.pan_ok, "vs_switch_nomatch: panfrost compile failed");
}

/* switch 套 switch：外层 default 里的内层 case 3 命中 */
static void
test_switch_nested(void)
{
   static struct prog p;
   struct chain_result r;

   gen_switch_nested_prog(&p);
   run_chain("vs_switch_nested", p.t, &r);
   CHECK(r.nir_done, "vs_switch_nested: no NIR");
   expect_out(&r, "vs_switch_nested", 0, 33, 33, 33, 33);
   expect_out(&r, "vs_switch_nested", 1, 88, 88, 88, 88);
   expect_out(&r, "vs_switch_nested", 2, 99, 99, 99, 99);
   CHECK(r.pan_ok, "vs_switch_nested: panfrost compile failed");
}

/* switch 套循环：循环里 break 只跳循环，循环后的 mov o1 照写 */
static void
test_switch_has_loop(void)
{
   static struct prog p;
   struct chain_result r;

   gen_switch_has_loop_prog(&p);
   run_chain("vs_switch_has_loop", p.t, &r);
   CHECK(r.nir_done, "vs_switch_has_loop: no NIR");
   expect_out(&r, "vs_switch_has_loop", 0, 66, 66, 66, 66);
   expect_out(&r, "vs_switch_has_loop", 1, 67, 67, 67, 67);
   expect_out(&r, "vs_switch_has_loop", 2, 69, 69, 69, 69);
   CHECK(r.pan_ok, "vs_switch_has_loop: panfrost compile failed");
}

/* 循环里的 switch：switch 内 break 只跳 switch（switch 之后的 o1 必须到） */
static void
test_switch_in_loop_break(void)
{
   static struct prog p;
   struct chain_result r;

   gen_switch_in_loop_prog(&p);
   run_chain("vs_switch_in_loop_break", p.t, &r);
   CHECK(r.nir_done, "vs_switch_in_loop_break: no NIR");
   expect_out(&r, "vs_switch_in_loop_break", 0, 42, 42, 42, 42);
   expect_out(&r, "vs_switch_in_loop_break", 1, 77, 77, 77, 77);
   expect_out(&r, "vs_switch_in_loop_break", 2, 88, 88, 88, 88);
   CHECK(r.pan_ok, "vs_switch_in_loop_break: panfrost compile failed");
}

/* 循环里的 switch 里 CONT：动态选择子，核 continue 落在 TGSI 循环里
 * （祖先 nir_loop 层数 = 1），而不是合成的 switch 循环里（层数 = 2）。 */
static void
test_loop_switch_cont(void)
{
   static struct prog p;
   struct chain_result r;

   gen_loop_switch_cont_prog(&p);
   run_chain("vs_loop_switch_cont", p.t, &r);
   CHECK(r.nir_done, "vs_loop_switch_cont: no NIR");
   /* 正确的 CONT 跳到 TGSI 循环，动态选择子下最后一整段会被优化掉（反转分支、
    * continue 消失），结果里剩 1 层 nir_loop（TGSI 循环）；错的实现（在
    * switch 里直接 continue）经同一优化器后一个 nir_loop 都不剩（实测 0
    * 层）——max_loop_depth 的 == 1 判据据此（变异 M2 验证）。 */
   CHECK(r.nir.max_loop_depth == 1,
         "vs_loop_switch_cont: max loop depth = %u, want 1 (naive CONT gives 0 here)",
         r.nir.max_loop_depth);
   CHECK(r.nir.cont_jumps == 0 || r.nir.cont_min_loop_depth == 1,
         "vs_loop_switch_cont: continue loop depth = %u, want 1 (TGSI loop, not the synthetic switch loop)",
         r.nir.cont_min_loop_depth);
   CHECK(r.pan_ok, "vs_loop_switch_cont: panfrost compile failed");
}

/* 普通循环里的 IF / BRK / CONT（现有循环翻译的回归） */
static void
test_loop_if_cont(void)
{
   static struct prog p;
   struct chain_result r;

   gen_loop_if_cont_prog(&p);
   run_chain("vs_loop_if_cont", p.t, &r);
   CHECK(r.nir_done, "vs_loop_if_cont: no NIR");
   expect_out(&r, "vs_loop_if_cont", 0, 5, 5, 5, 5);
   CHECK(r.pan_ok, "vs_loop_if_cont: panfrost compile failed");
}

/* 动态选择子（cb0[0].x）：到不了常量折叠，核 NIR 与 panfrost 编译 */
static void
test_switch_dynamic(void)
{
   static struct prog p;
   struct chain_result r;

   gen_switch_dynamic_prog(&p);
   run_chain("vs_switch_dynamic", p.t, &r);
   CHECK(r.nir_done, "vs_switch_dynamic: no NIR");
   CHECK(r.nir.out_stores >= 1, "vs_switch_dynamic: output stores = %u", r.nir.out_stores);
   CHECK(r.pan_ok, "vs_switch_dynamic: panfrost compile failed");
}

/* default 在开头且直落进 case；case 直落进中间的 default */
static void
test_switch_default_fallthrough(void)
{
   static struct prog p;
   struct chain_result r;
   static const struct { bool first; unsigned sel; float o0, o1; } cases[] = {
      { true, 9, 10.0f, 1.0f }, { true, 1, 10.0f, 0.0f }, { true, 2, 20.0f, 0.0f },
      { false, 1, 7.0f, 5.0f }, { false, 2, 9.0f, 0.0f }, { false, 3, 7.0f, 0.0f },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      char name[64];

      snprintf(name, sizeof name, "%s%u",
               cases[i].first ? "vs_switch_default_first" : "vs_switch_ft_into_default",
               cases[i].sel);
      if (cases[i].first)
         gen_switch_default_first_prog(&p, cases[i].sel);
      else
         gen_switch_ft_into_default_prog(&p, cases[i].sel);
      run_chain(name, p.t, &r);
      CHECK(r.nir_done, "%s: no NIR", name);
      expect_out(&r, name, 0, cases[i].o0, cases[i].o0, cases[i].o0, cases[i].o0);
      expect_out(&r, name, 1, cases[i].o1, cases[i].o1, cases[i].o1, cases[i].o1);
      CHECK(r.pan_ok, "%s: panfrost compile failed", name);
   }
}

/* 多轮循环的值。tgsi_to_nir 的寄存器是 vec4，循环分析认不出
 * 归纳变量、不展开；这里在 tgsi_to_nir 的结果上另做标量化 + 循环展开 + 常量折叠
 * （只为求值，不进 panfrost），再读 o0 的折叠值。 */
static bool
eval_out0(const unsigned *code, unsigned *o0)
{
   unsigned output_mapping[PIPE_MAX_SHADER_OUTPUTS];
   const struct tgsi_token *tokens = Shader_tgsi_translate(code, output_mapping);
   unsigned out[4] = {0};
   bool progress, ok;

   if (!tokens)
      return false;
   nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   if (!nir)
      return false;
   do {
      progress = false;
      progress |= nir_lower_alu_to_scalar(nir, NULL, NULL);
      progress |= nir_lower_phis_to_scalar(nir, NULL, NULL);
      progress |= nir_opt_copy_prop(nir);
      progress |= nir_opt_remove_phis(nir);
      progress |= nir_opt_dce(nir);
      progress |= nir_opt_loop(nir);
      progress |= nir_opt_if(nir, nir_opt_if_optimize_phi_true_false);
      progress |= nir_opt_dead_cf(nir);
      progress |= nir_opt_algebraic(nir);
      progress |= nir_opt_constant_folding(nir);
      progress |= nir_opt_loop_unroll(nir);
   } while (progress);
   nir_validate_shader(nir, "S8-44 acceptance: eval_out0");
   if (g_print_nir) {
      fprintf(stdout, "---- eval_out0 NIR\n");
      nir_print_shader(nir, stdout);
   }
   ok = nir_output_value(nir, VARYING_SLOT_POS, out);
   *o0 = out[0];
   ralloc_free(nir);
   return ok;
}

/* 执行到的 CONT，循环展开 + 常量折叠后核累加值 */
static void
test_cont_values(void)
{
   static struct prog p;
   struct chain_result r;
   unsigned o0 = 0;

   for (unsigned levels = 1; levels <= 2; levels++) {
      char name[64];

      snprintf(name, sizeof name, "vs_loop_switch%u_cont_val", levels);
      gen_loop_switch_cont_val_prog(&p, levels);
      run_chain(name, p.t, &r);
      CHECK(r.nir_done, "%s: no NIR", name);
      CHECK(r.pan_ok, "%s: panfrost compile failed", name);
      CHECK(eval_out0(p.t, &o0) && o0 == fbits(8.0f),
            "%s: o0 = 0x%08x, want 0x%08x (8.0)", name, o0, fbits(8.0f));
   }

   gen_loop_cont_val_prog(&p);
   run_chain("vs_loop_cont_val", p.t, &r);
   CHECK(r.nir_done, "vs_loop_cont_val: no NIR");
   CHECK(r.pan_ok, "vs_loop_cont_val: panfrost compile failed");
   CHECK(eval_out0(p.t, &o0) && o0 == fbits(4.0f),
         "vs_loop_cont_val: o0 = 0x%08x, want 0x%08x (4.0)", o0, fbits(4.0f));
}

/* switch / 循环配不上的 TGSI（ureg 直接造）回错不崩 */
enum { SWE_NO_END, SWE_CASE_OUT, SWE_CONT_OUT, SWE_CASE_TEMP, SWE_INTERLEAVE,
       SWE_CONT_SW_NOLOOP, SWE_DEEP, SWE_ENDLOOP_OUT, SWE_BRK_OUT, SWE_COUNT };

static void
test_switch_errors(void)
{
   static const struct { const char *name, *reason; } want[SWE_COUNT] = {
      [SWE_NO_END]         = { "sw_no_endswitch",   "without matching ENDSWITCH" },
      [SWE_CASE_OUT]       = { "sw_case_outside",   "CASE/DEFAULT outside SWITCH" },
      [SWE_CONT_OUT]       = { "sw_cont_outside",   "CONT outside loop" },
      [SWE_CASE_TEMP]      = { "sw_case_temp",      "CASE source" },
      [SWE_INTERLEAVE]     = { "sw_interleave",     "ENDSWITCH outside SWITCH" },
      [SWE_CONT_SW_NOLOOP] = { "sw_cont_no_loop",   "CONT outside loop" },
      [SWE_DEEP]           = { "sw_too_deep",       "nesting too deep" },
      [SWE_ENDLOOP_OUT]    = { "sw_endloop_alone",  "ENDLOOP without matching BGNLOOP" },
      [SWE_BRK_OUT]        = { "sw_brk_outside",    "BRK outside" },
   };

   for (unsigned k = 0; k < SWE_COUNT; k++) {
      struct ureg_program *ureg = ureg_create(MESA_SHADER_VERTEX);
      struct ureg_dst out = ureg_DECL_output(ureg, TGSI_SEMANTIC_POSITION, 0);
      struct ureg_dst tmp = ureg_DECL_temporary(ureg);
      struct ureg_src one = ureg_imm1u(ureg, 1);
      unsigned label, n;

      ureg_MOV(ureg, tmp, one);
      switch (k) {
      case SWE_NO_END:
         ureg_SWITCH(ureg, ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_X));
         ureg_CASE(ureg, one);
         ureg_BRK(ureg);
         break;
      case SWE_CASE_OUT:
         ureg_CASE(ureg, one);
         break;
      case SWE_CONT_OUT:
         ureg_CONT(ureg);
         break;
      case SWE_CASE_TEMP:
         ureg_SWITCH(ureg, ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_X));
         ureg_CASE(ureg, ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_X));
         ureg_BRK(ureg);
         ureg_ENDSWITCH(ureg);
         break;
      case SWE_INTERLEAVE:
         ureg_SWITCH(ureg, ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_X));
         ureg_CASE(ureg, one);
         ureg_BGNLOOP(ureg, &label);
         ureg_ENDSWITCH(ureg);
         ureg_ENDLOOP(ureg, &label);
         break;
      case SWE_CONT_SW_NOLOOP:
         ureg_SWITCH(ureg, ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_X));
         ureg_CASE(ureg, one);
         ureg_CONT(ureg);
         ureg_ENDSWITCH(ureg);
         break;
      case SWE_DEEP:
         for (unsigned i = 0; i < 65; i++)
            ureg_BGNLOOP(ureg, &label);
         for (unsigned i = 0; i < 65; i++) {
            ureg_BRK(ureg);
            ureg_ENDLOOP(ureg, &label);
         }
         break;
      case SWE_ENDLOOP_OUT:
         ureg_ENDLOOP(ureg, &label);
         break;
      case SWE_BRK_OUT:
         ureg_BRK(ureg);
         break;
      }
      ureg_MOV(ureg, out, ureg_src(tmp));
      ureg_END(ureg);

      const struct tgsi_token *tokens = ureg_get_tokens(ureg, &n);
      nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
      const char *why = tgsi_to_nir_last_error();
      fprintf(stdout, "%s: tgsi_to_nir %s: %s\n", want[k].name, nir ? "ok" : "FAILED (clean error)",
              nir ? "-" : (why ? why : "?"));
      CHECK(nir == NULL, "%s: tgsi_to_nir should refuse", want[k].name);
      CHECK(nir != NULL || (why && strstr(why, want[k].reason)), "%s: reason '%s', want '%s'",
            want[k].name, why ? why : "(null)", want[k].reason);
      if (nir)
         ralloc_free(nir);
      ureg_free_tokens(tokens);
      ureg_destroy(ureg);
   }

   /* 对照：64 层（D3D10_COMMONSHADER_FLOWCONTROL_NESTING_LIMIT）循环 / switch 交替嵌套要能翻 */
   {
      struct ureg_program *ureg = ureg_create(MESA_SHADER_VERTEX);
      struct ureg_dst out = ureg_DECL_output(ureg, TGSI_SEMANTIC_POSITION, 0);
      struct ureg_dst tmp = ureg_DECL_temporary(ureg);
      struct ureg_src one = ureg_imm1u(ureg, 1);
      unsigned label, n;

      ureg_MOV(ureg, tmp, one);
      for (unsigned i = 0; i < 64; i++) {
         if (i & 1) {
            ureg_SWITCH(ureg, ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_X));
            ureg_CASE(ureg, one);
         } else {
            ureg_BGNLOOP(ureg, &label);
         }
      }
      for (unsigned i = 64; i-- > 0;) {
         ureg_BRK(ureg);
         if (i & 1)
            ureg_ENDSWITCH(ureg);
         else
            ureg_ENDLOOP(ureg, &label);
      }
      ureg_MOV(ureg, out, ureg_src(tmp));
      ureg_END(ureg);

      const struct tgsi_token *tokens = ureg_get_tokens(ureg, &n);
      nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
      fprintf(stdout, "sw_depth64: tgsi_to_nir %s\n",
              nir ? "ok" : tgsi_to_nir_last_error() ? tgsi_to_nir_last_error() : "?");
      CHECK(nir != NULL, "sw_depth64: 64 nested loops/switches should translate");
      if (nir)
         ralloc_free(nir);
      ureg_free_tokens(tokens);
      ureg_destroy(ureg);
   }
}

/* 翻不了的写法回错不崩 */
static void
test_clean_errors(void)
{
   static struct prog p;
   struct chain_result r;

   gen_unsupported_op_prog(&p);
   run_chain("ps_unsupported_opcode", p.t, &r);
   CHECK(r.xlate_failed && !r.nir_done, "ps_unsupported_opcode: translate should fail cleanly");
   CHECK(r.fail_reason && strstr(r.fail_reason, "opcode"), "ps_unsupported_opcode: reason '%s'",
         r.fail_reason ? r.fail_reason : "(null)");

   /* 放不下操作数的 sampleinfo */
   gen_truncated_op_prog(&p);
   run_chain("ps_truncated_sampleinfo", p.t, &r);
   CHECK(r.xlate_failed && !r.nir_done, "ps_truncated_sampleinfo: translate should fail cleanly");
   CHECK(r.fail_reason && strstr(r.fail_reason, "parser"), "ps_truncated_sampleinfo: reason '%s'",
         r.fail_reason ? r.fail_reason : "(null)");

   /* 指令比操作数多一个 dword（解析器不认识的形式，如 ps_4_x 里的 ld_structured） */
   p_begin(&p, D3D10_SB_PIXEL_SHADER);
   dcl_outputs3(&p, D3D10_SB_PIXEL_SHADER);
   dcl_temps(&p, 1);
   i_begin(&p, OPC(ADD));
   op_o(&p, MASK(M_ALL), 0);
   op_r(&p, XYZW, 0);
   op_r(&p, XYZW, 0);
   put(&p, 0xdeadbeef);
   i_end(&p);
   ret(&p);
   p_end(&p);
   run_chain("ps_unparsed_form", p.t, &r);
   CHECK(r.xlate_failed && !r.nir_done, "ps_unparsed_form: translate should fail cleanly");

   /* 非 FS 读输出：TGSI 层直接造（d3d10umd 的 SM4 路径出不来）。
    * mov temp, OUTPUT[0] 在 VS 里：tgsi_to_nir 回 NULL、原因含 "output"。 */
   {
      struct ureg_program *ureg = ureg_create(MESA_SHADER_VERTEX);
      struct ureg_dst out = ureg_DECL_output(ureg, TGSI_SEMANTIC_POSITION, 0);
      struct ureg_dst tmp = ureg_DECL_temporary(ureg);
      unsigned n;

      ureg_MOV(ureg, tmp, ureg_imm4f(ureg, 1, 2, 3, 4));
      ureg_MOV(ureg, out, ureg_src(tmp));
      ureg_MOV(ureg, tmp, ureg_src(out));   /* 读输出 */
      ureg_END(ureg);
      const struct tgsi_token *tokens = ureg_get_tokens(ureg, &n);
      nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
      CHECK(nir == NULL, "vs_read_output: tgsi_to_nir should refuse");
      CHECK(tgsi_to_nir_last_error() && strstr(tgsi_to_nir_last_error(), "output"),
            "vs_read_output: reason '%s'", tgsi_to_nir_last_error() ? tgsi_to_nir_last_error() : "(null)");
      if (nir)
         ralloc_free(nir);
      ureg_free_tokens(tokens);
      ureg_destroy(ureg);
   }
}

/*
 * d3d11.dll 内部 VS 的缩小版（SV_VertexID → SV_Position，dcl_indexableTemp 相对读）：
 *   dcl_input_sgv v0.x, vertex_id
 *   dcl_output_siv o0, position
 *   dcl_temps 1
 *   dcl_indexableTemp x0[4], 4
 *   mov x0[i], l(四个角)
 *   mov r0.x, v0.x
 *   mov o0, x0[r0.x]
 *   ret
 * 把 x0 发成 4 个普通 temp + indirect 时，tgsi_to_nir 对非数组 temp 的
 * 相对读回错。整条链要编过；把数组声明撤回（变异）时要回错而不是 abort。
 */
static void
test_vs_vid_indexable(void)
{
   static struct prog p;
   static const float corner[4][2] = {{-1, -1}, {-1, 1}, {1, -1}, {1, 1}};
   struct chain_result r;
   struct ix v0 = IMM(0);

   p_begin(&p, D3D10_SB_VERTEX_SHADER);
   i_begin(&p, OPC(DCL_INPUT_SGV));
   put_operand(&p, MASK(M_X), D3D10_SB_OPERAND_TYPE_INPUT, 1, &v0);
   put(&p, ENCODE_D3D10_SB_NAME(D3D10_SB_NAME_VERTEX_ID));
   i_end(&p);
   dcl_output(&p, 0, true);
   dcl_temps(&p, 1);
   dcl_indexable(&p, 0, 4, 4);
   for (unsigned i = 0; i < 4; i++) {
      i_begin(&p, OPC(MOV));
      op_x(&p, MASK(M_ALL), 0, IMM(i));
      op_imm4(&p, fbits(corner[i][0]), fbits(corner[i][1]), fbits(0), fbits(1));
      i_end(&p);
   }
   i_begin(&p, OPC(MOV));
   op_r(&p, MASK(M_X), 0);
   op_v(&p, SEL1(D3D10_SB_4_COMPONENT_X), IMM(0));
   i_end(&p);
   i_begin(&p, OPC(MOV));
   op_o(&p, MASK(M_ALL), 0);
   op_x(&p, XYZW, 0, REL(0, D3D10_SB_4_COMPONENT_X));
   i_end(&p);
   ret(&p);
   p_end(&p);

   run_chain("vs_vid_indexable", p.t, &r);
   CHECK(!r.xlate_failed, "vs_vid_indexable: translate failed: %s",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.tgsi.arrays == 1 && r.tgsi.temp_ind_reads == 1 && r.tgsi.bad_temp_ind == 0,
         "vs_vid_indexable: tgsi arrays=%u temp_ind_reads=%u bad_temp_ind=%u",
         r.tgsi.arrays, r.tgsi.temp_ind_reads, r.tgsi.bad_temp_ind);
   CHECK(r.nir_done, "vs_vid_indexable: no NIR (%s)", r.fail_reason ? r.fail_reason : "-");
   CHECK(!r.nir_done || r.nir.ind_loads >= 1,
         "vs_vid_indexable: nir ind loads=%u, want >= 1", r.nir.ind_loads);
   CHECK(!r.pan_done || r.pan_ok, "vs_vid_indexable: panfrost compile failed");
}

/* tgsi_to_nir 对 !indirect 一类写法回错，不断言。TGSI 用 ureg 直接造
 * （d3d10umd 的 SM4 路径出不来）；ind_temp_src 是给 indexable temp 发普通
 * temp + indirect 的写法。每个用例都回错而不是 abort（退出码 3）。 */
enum { IND_TEMP_SRC, IND_TEMP_DST, IND_SYSVAL, IND_IMM_RANGE, IND_SAMPLER, IND_COUNT };

static void
test_indirect_errors(void)
{
   static const struct { const char *name, *reason; } want[IND_COUNT] = {
      [IND_TEMP_SRC]  = { "ind_temp_src",  "indirect read of the non-array temporary TEMP[1]" },
      [IND_TEMP_DST]  = { "ind_temp_dst",  "indirect write to the non-array temporary TEMP[1]" },
      [IND_SYSVAL]    = { "ind_sysval",    "indirect read of system value SV[0]" },
      [IND_IMM_RANGE] = { "ind_imm_range", "IMM[7] is not declared (the highest declared index is 1)" },
      [IND_SAMPLER]   = { "ind_sampler",   "indirect sampler" },
   };

   for (unsigned k = 0; k < IND_COUNT; k++) {
      bool fs = k == IND_SAMPLER;
      struct ureg_program *ureg = ureg_create(fs ? MESA_SHADER_FRAGMENT : MESA_SHADER_VERTEX);
      struct ureg_dst out = ureg_DECL_output(ureg, fs ? TGSI_SEMANTIC_COLOR : TGSI_SEMANTIC_POSITION, 0);
      struct ureg_dst addr = ureg_DECL_temporary(ureg);
      struct ureg_dst tmp = ureg_DECL_temporary(ureg);
      struct ureg_src a = ureg_scalar(ureg_src(addr), TGSI_SWIZZLE_X);
      unsigned n;

      ureg_MOV(ureg, addr, ureg_imm1u(ureg, 0));
      ureg_MOV(ureg, tmp, ureg_imm4f(ureg, 1, 2, 3, 4));
      switch (k) {
      case IND_TEMP_SRC:
         ureg_MOV(ureg, out, ureg_src_indirect(ureg_src(tmp), a));
         break;
      case IND_TEMP_DST:
         ureg_MOV(ureg, ureg_dst_indirect(tmp, a), ureg_imm4f(ureg, 5, 6, 7, 8));
         ureg_MOV(ureg, out, ureg_src(tmp));
         break;
      case IND_SYSVAL:
         ureg_MOV(ureg, out, ureg_src_indirect(
                     ureg_DECL_system_value(ureg, TGSI_SEMANTIC_VERTEXID_NOBASE, 0), a));
         break;
      case IND_IMM_RANGE:
         /* 只有 IMM[0]、IMM[1] 两个立即数，读 IMM[7 + addr] */
         ureg_MOV(ureg, out, ureg_src_indirect(ureg_src_register(TGSI_FILE_IMMEDIATE, 7), a));
         break;
      case IND_SAMPLER: {
         struct ureg_src coord = ureg_DECL_fs_input(ureg, TGSI_SEMANTIC_GENERIC, 0,
                                                    TGSI_INTERPOLATE_PERSPECTIVE);
         struct ureg_src samp = ureg_DECL_sampler(ureg, 0);
         ureg_DECL_sampler_view(ureg, 0, TGSI_TEXTURE_2D, TGSI_RETURN_TYPE_FLOAT,
                                TGSI_RETURN_TYPE_FLOAT, TGSI_RETURN_TYPE_FLOAT,
                                TGSI_RETURN_TYPE_FLOAT);
         ureg_TEX(ureg, out, TGSI_TEXTURE_2D, coord, ureg_src_indirect(samp, a));
         break;
      }
      }
      ureg_END(ureg);

      const struct tgsi_token *tokens = ureg_get_tokens(ureg, &n);
      nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
      const char *why = tgsi_to_nir_last_error();
      fprintf(stdout, "%s: tgsi_to_nir %s: %s\n", want[k].name, nir ? "ok" : "FAILED (clean error)",
              nir ? "-" : (why ? why : "?"));
      CHECK(nir == NULL, "%s: tgsi_to_nir should refuse", want[k].name);
      CHECK(nir != NULL || (why && strstr(why, want[k].reason)), "%s: reason '%s', want '%s'",
            want[k].name, why ? why : "(null)", want[k].reason);
      if (nir)
         ralloc_free(nir);
      ureg_free_tokens(tokens);
      ureg_destroy(ureg);
   }
}

/*
 * SM 4.1（ps_4_1，FL 10_1）指令。下面是 fxc /T ps_4_1 编出的 SHDR
 * token 流（HLSL 与反汇编为 sm41_all.hlsl、sm41_b.hlsl、ps_*.asm）。
 * 要求：整条链（翻译 → tgsi_to_nir → panfrost v10）编过，
 * tgsi_to_nir 之后的 NIR 里见到对应的 tex op / intrinsic / 变量位（个数取下限：
 * 同参数的两条 lod 等会被 CSE 合成一条）。
 */
static const unsigned sm41_gather[] = {   /* gather4 o0, v1.xy, t0, s0.x */
   0x00000041, 0x0000001a, 0x0100086a, 0x0300005a, 0x00106000, 0x00000000,
   0x04001858, 0x00107000, 0x00000000, 0x00005555, 0x03001062, 0x00101032,
   0x00000001, 0x03000065, 0x001020f2, 0x00000000, 0x0900006d, 0x001020f2,
   0x00000000, 0x00101046, 0x00000001, 0x00107e46, 0x00000000, 0x0010600a,
   0x00000000, 0x0100003e,
};
static const unsigned sm41_gather_off[] = {   /* gather4_aoffimmi(1,-1,0) */
   0x00000041, 0x0000001b, 0x0100086a, 0x0300005a, 0x00106000, 0x00000000,
   0x04001858, 0x00107000, 0x00000000, 0x00005555, 0x03001062, 0x00101032,
   0x00000001, 0x03000065, 0x001020f2, 0x00000000, 0x8a00006d, 0x0001e201,
   0x001020f2, 0x00000000, 0x00101046, 0x00000001, 0x00107e46, 0x00000000,
   0x0010600a, 0x00000000, 0x0100003e,
};
static const unsigned sm41_lod[] = {   /* lod o0.x / lod o0.y（clamped / unclamped） */
   0x00000041, 0x0000002b, 0x0100086a, 0x0300005a, 0x00106000, 0x00000000,
   0x04001858, 0x00107000, 0x00000000, 0x00005555, 0x03001062, 0x00101032,
   0x00000001, 0x03000065, 0x001020f2, 0x00000000, 0x0900006c, 0x00102012,
   0x00000000, 0x00101046, 0x00000001, 0x0010700a, 0x00000000, 0x00106000,
   0x00000000, 0x0900006c, 0x00102022, 0x00000000, 0x00101046, 0x00000001,
   0x0010701a, 0x00000000, 0x00106000, 0x00000000, 0x08000036, 0x001020c2,
   0x00000000, 0x00004002, 0x00000000, 0x00000000, 0x00000000, 0x3f800000,
   0x0100003e,
};
static const unsigned sm41_cubearray[] = {   /* 在 texturecubearray t1 上采样 */
   0x00000041, 0x0000001a, 0x0100086a, 0x0300005a, 0x00106000, 0x00000000,
   0x04005058, 0x00107000, 0x00000001, 0x00005555, 0x03001062, 0x001010f2,
   0x00000001, 0x03000065, 0x001020f2, 0x00000000, 0x09000045, 0x001020f2,
   0x00000000, 0x00101e46, 0x00000001, 0x00107e46, 0x00000001, 0x00106000,
   0x00000000, 0x0100003e,
};
static const unsigned sm41_cubearray_gather[] = {   /* gather4 on texturecubearray t1 */
   0x00000041, 0x0000001a, 0x0100086a, 0x0300005a, 0x00106000, 0x00000000,
   0x04005058, 0x00107000, 0x00000001, 0x00005555, 0x03001062, 0x001010f2,
   0x00000001, 0x03000065, 0x001020f2, 0x00000000, 0x0900006d, 0x001020f2,
   0x00000000, 0x00101e46, 0x00000001, 0x00107e46, 0x00000001, 0x0010600a,
   0x00000000, 0x0100003e,
};
static const unsigned sm41_sampleinfo[] = {   /* samplepos t2(4x), l(1)；sampleinfo 被 fxc 折成 4 */
   0x00000041, 0x0000002b, 0x0100086a, 0x04042058, 0x00107000, 0x00000002,
   0x00005555, 0x03000065, 0x001020f2, 0x00000000, 0x02000068, 0x00000001,
   0x0700103d, 0x00100012, 0x00000000, 0x00004001, 0x00000000, 0x00107e46,
   0x00000002, 0x05000056, 0x00100022, 0x00000000, 0x0010000a, 0x00000000,
   0x0800006e, 0x001000c2, 0x00000000, 0x00107406, 0x00000002, 0x00004001,
   0x00000001, 0x00000000, 0x05000036, 0x00100012, 0x00000000, 0x00004001,
   0x40800000, 0x05000036, 0x001020f2, 0x00000000, 0x00100786, 0x00000000,
   0x0100003e,
};
static const unsigned sm41_sampleinfo0[] = {   /* samplepos t0, r0.x（动态）+ sampleinfo t0.x */
   0x00000041, 0x00000036, 0x0100086a, 0x04002058, 0x00107000, 0x00000000,
   0x00005555, 0x04002064, 0x00101012, 0x00000000, 0x00000001, 0x03000065,
   0x001020f2, 0x00000000, 0x02000068, 0x00000002, 0x07000001, 0x00100012,
   0x00000000, 0x0010100a, 0x00000000, 0x00004001, 0x00000003, 0x0800006e,
   0x001000c2, 0x00000000, 0x00107406, 0x00000000, 0x0010000a, 0x00000000,
   0x00000000, 0x0700103d, 0x00100012, 0x00000001, 0x00004001, 0x00000000,
   0x00107e46, 0x00000000, 0x05000056, 0x00100022, 0x00000000, 0x0010000a,
   0x00000001, 0x0500006f, 0x00100012, 0x00000000, 0x0010700a, 0x00000000,
   0x05000036, 0x001020f2, 0x00000000, 0x00100786, 0x00000000, 0x0100003e,
};
static const unsigned sm41_sampleinfo_u[] = {   /* sampleinfo_uint t1.x（uint MS）+ ldms */
   0x00000041, 0x0000002f, 0x0100086a, 0x04002058, 0x00107000, 0x00000001,
   0x00004444, 0x03000065, 0x001020f2, 0x00000000, 0x02000068, 0x00000001,
   0x0700103d, 0x00100032, 0x00000000, 0x00004001, 0x00000000, 0x00107e46,
   0x00000001, 0x05000036, 0x00102062, 0x00000000, 0x00100106, 0x00000000,
   0x0c00002e, 0x00100012, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
   0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x00004001, 0x00000001,
   0x05000036, 0x00102082, 0x00000000, 0x0010000a, 0x00000000, 0x0500086f,
   0x00102012, 0x00000000, 0x0010700a, 0x00000001, 0x0100003e,
};
static const unsigned sm41_raster[] = {   /* samplepos / sampleinfo rasterizer */
   0x00000041, 0x00000016, 0x0100086a, 0x03000065, 0x001020f2, 0x00000000,
   0x0600006e, 0x00102062, 0x00000000, 0x0000e106, 0x00004001, 0x00000002,
   0x0400006f, 0x00102012, 0x00000000, 0x0000e00a, 0x05000036, 0x00102082,
   0x00000000, 0x00004001, 0x3f800000, 0x0100003e,
};
static const unsigned sm41_msdepth[] = {   /* 4 x ldms on a float MS SRV（深度 MSAA 当 SRV） */
   0x00000041, 0x00000056, 0x0100086a, 0x04002058, 0x00107000, 0x00000003,
   0x00005555, 0x04002064, 0x00101032, 0x00000000, 0x00000001, 0x03000065,
   0x001020f2, 0x00000000, 0x02000068, 0x00000002, 0x0500001b, 0x00100032,
   0x00000000, 0x00101046, 0x00000000, 0x08000036, 0x001000c2, 0x00000000,
   0x00004002, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x0900002e,
   0x00100012, 0x00000001, 0x00100f46, 0x00000000, 0x00107e46, 0x00000003,
   0x00004001, 0x00000000, 0x05000036, 0x00102012, 0x00000000, 0x0010000a,
   0x00000001, 0x0900002e, 0x00100012, 0x00000001, 0x00100f46, 0x00000000,
   0x00107e46, 0x00000003, 0x00004001, 0x00000001, 0x05000036, 0x00102022,
   0x00000000, 0x0010000a, 0x00000001, 0x0900002e, 0x00100012, 0x00000001,
   0x00100f46, 0x00000000, 0x00107e46, 0x00000003, 0x00004001, 0x00000002,
   0x0900002e, 0x00100012, 0x00000000, 0x00100e46, 0x00000000, 0x00107e46,
   0x00000003, 0x00004001, 0x00000003, 0x05000036, 0x00102082, 0x00000000,
   0x0010000a, 0x00000000, 0x05000036, 0x00102042, 0x00000000, 0x0010000a,
   0x00000001, 0x0100003e,
};
static const unsigned sm41_sampleindex[] = {   /* ldms t2, SV_SampleIndex */
   0x00000041, 0x0000002b, 0x0100086a, 0x04042058, 0x00107000, 0x00000002,
   0x00005555, 0x04002064, 0x00101032, 0x00000000, 0x00000001, 0x04000863,
   0x00101012, 0x00000001, 0x0000000a, 0x03000065, 0x001020f2, 0x00000000,
   0x02000068, 0x00000001, 0x0500001b, 0x00100032, 0x00000000, 0x00101046,
   0x00000000, 0x08000036, 0x001000c2, 0x00000000, 0x00004002, 0x00000000,
   0x00000000, 0x00000000, 0x00000000, 0x0900002e, 0x001020f2, 0x00000000,
   0x00100e46, 0x00000000, 0x00107e46, 0x00000002, 0x0010100a, 0x00000001,
   0x0100003e,
};
static const unsigned sm41_interp[] = {   /* linear centroid / linear sample / noperspective sample */
   0x00000041, 0x00000020, 0x0100086a, 0x03001862, 0x001010f2, 0x00000001,
   0x03003062, 0x001010f2, 0x00000002, 0x03003862, 0x001010f2, 0x00000003,
   0x03000065, 0x001020f2, 0x00000000, 0x02000068, 0x00000001, 0x07000000,
   0x001000f2, 0x00000000, 0x00101e46, 0x00000001, 0x00101e46, 0x00000002,
   0x07000000, 0x001020f2, 0x00000000, 0x00100e46, 0x00000000, 0x00101e46,
   0x00000003, 0x0100003e,
};
static const unsigned sm41_omask[] = {   /* mov oMask, l(5) */
   0x00000041, 0x00000015, 0x0100086a, 0x03000065, 0x001020f2, 0x00000000,
   0x02000065, 0x0000f000, 0x08000036, 0x001020f2, 0x00000000, 0x00004002,
   0x3f800000, 0x00000000, 0x00000000, 0x3f800000, 0x04000036, 0x0000f001,
   0x00004001, 0x00000005, 0x0100003e,
};

static void
test_sm41(void)
{
   static const struct {
      const char *name;
      const unsigned *code;
      /* NIR 下限：tg4, tg4 带 offset, lod, txf_ms, texture_samples, 立方体数组 tex,
       * load_sample_id, 读 rasterizer CB, centroid 输入, sample 输入, oMask 输出 */
      unsigned tg4, tg4_off, lod, txf_ms, samples, cube_array, sample_id, raster_cb,
               centroid, sample, omask;
   } cases[] = {
      { "ps41_gather",           sm41_gather,           1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { "ps41_gather_off",       sm41_gather_off,       1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
      { "ps41_lod",              sm41_lod,              0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0 },
      { "ps41_cubearray",        sm41_cubearray,        0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0 },
      { "ps41_cubearray_gather", sm41_cubearray_gather, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0 },
      { "ps41_sampleinfo",       sm41_sampleinfo,       0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0 },
      { "ps41_sampleinfo0",      sm41_sampleinfo0,      0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0 },
      { "ps41_sampleinfo_u",     sm41_sampleinfo_u,     0, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0 },
      { "ps41_raster",           sm41_raster,           0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0 },
      { "ps41_msdepth",          sm41_msdepth,          0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0 },
      { "ps41_sampleindex",      sm41_sampleindex,      0, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0 },
      { "ps41_interp",           sm41_interp,           0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 0 },
      { "ps41_omask",            sm41_omask,            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 },
   };

   for (unsigned k = 0; k < ARRAY_SIZE(cases); k++) {
      const char *name = cases[k].name;
      struct chain_result r;

      run_chain(name, cases[k].code, &r);
      CHECK(!r.xlate_failed, "%s: translate failed: %s", name, r.fail_reason ? r.fail_reason : "?");
      CHECK(r.xlate_failed || r.nir_done, "%s: no NIR (%s)", name, r.fail_reason ? r.fail_reason : "-");
      if (!r.nir_done)
         continue;
      fprintf(stdout, "%s: nir tg4=%u(off %u) lod=%u txf_ms=%u samples=%u cube_array=%u sample_id=%u "
              "raster_cb=%u centroid=%u sample=%u omask=%u sample_shading=%d\n",
              name, r.nir.tex_tg4, r.nir.tex_tg4_offset, r.nir.tex_lod, r.nir.tex_txf_ms,
              r.nir.tex_samples, r.nir.tex_cube_array, r.nir.sample_id, r.nir.raster_cb,
              r.nir.in_centroid, r.nir.in_sample, r.nir.out_sample_mask, r.nir.sample_shading);
#define SM41_MIN(field, want) \
      CHECK(r.nir.field >= cases[k].want, "%s: nir %s=%u, want >= %u", name, #field, \
            r.nir.field, cases[k].want)
      SM41_MIN(tex_tg4, tg4);
      SM41_MIN(tex_tg4_offset, tg4_off);
      SM41_MIN(tex_lod, lod);
      SM41_MIN(tex_txf_ms, txf_ms);
      SM41_MIN(tex_samples, samples);
      SM41_MIN(tex_cube_array, cube_array);
      SM41_MIN(sample_id, sample_id);
      SM41_MIN(raster_cb, raster_cb);
      SM41_MIN(in_centroid, centroid);
      SM41_MIN(in_sample, sample);
      SM41_MIN(out_sample_mask, omask);
#undef SM41_MIN
      if (cases[k].sample_id)
         CHECK(r.nir.sample_shading, "%s: SV_SampleIndex should set uses_sample_shading", name);
      CHECK(r.pan_ok, "%s: panfrost compile failed", name);
      /* 资源的 sampleinfo / samplepos 走 TEXTURE_SAMPLES sysval，必须在
       * panfrost_analyze_sysvals 的表里、并随纹理重绑重传（否则开发板
       * fl101_sampleinfo 死在 UNREACHABLE("Invalid sysval")） */
      fprintf(stdout, "%s: pan sysvals=%u unknown=%u tex_samples=%u (texture-dirty %u)\n", name,
              r.pan.sysvals, r.pan.sysvals_unknown, r.pan.sysval_tex_samples,
              r.pan.sysval_tex_samples_dirty);
      if (cases[k].samples) {
         CHECK(r.pan.sysval_tex_samples >= 1, "%s: no TEXTURE_SAMPLES sysval", name);
         CHECK(r.pan.sysval_tex_samples_dirty == r.pan.sysval_tex_samples,
               "%s: TEXTURE_SAMPLES not re-uploaded on a texture rebind (%u of %u)", name,
               r.pan.sysval_tex_samples_dirty, r.pan.sysval_tex_samples);
      }
   }
}

/* ------------------------------------------------------------------------ */
/* 像素着色器读 SV_PrimitiveID。两份 token 是 fl11probe 曲面细分用例 */
/* tess_primid 的像素着色器经 fxc /T ps_5_0 /E ps_pid 编出的原样 SHEX。        */
/* 图元号必须作系统值读（load_primitive_id → 57 号预载寄存器，由 tiler 装值），*/
/* 不能作 VARYING_SLOT_PRIMITIVE_ID 的 varying 读：前一段把号写进位置流，不写 */
/* varying 缓冲，作 varying 读时读到的是没有阶段写的槽。                       */
/* ------------------------------------------------------------------------ */

/* 只声明 SV_Position 与 SV_PrimitiveID：dcl_input_ps_sgv constant v1.x, primitive_id；
 * o0 = ((pid % 3) * 0.25 + 0.25, 0, 0, 1)。开发板上补丁 1 的像素读成 0 号的就是这一份。 */
static const unsigned ps_primid_v1x[] = {
   0x00000050, 0x0000002b, 0x0100086a, 0x04000863, 0x00101012,
   0x00000001, 0x00000007, 0x03000065, 0x001020f2, 0x00000000,
   0x02000068, 0x00000001, 0x0800004e, 0x0000d000, 0x00100012,
   0x00000000, 0x0010100a, 0x00000001, 0x00004001, 0x00000003,
   0x05000056, 0x00100012, 0x00000000, 0x0010000a, 0x00000000,
   0x09000032, 0x00102012, 0x00000000, 0x0010000a, 0x00000000,
   0x00004001, 0x3e800000, 0x00004001, 0x3e800000, 0x08000036,
   0x001020e2, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
   0x00000000, 0x3f800000, 0x0100003e,
};
/* 输入结构与域着色器的输出相同，图元号与补丁号 varying 同在 v2：
 * dcl_input_ps constant v2.x（域输出的补丁号）；dcl_input_ps_sgv constant v2.y,
 * primitive_id；o0 = ((pid % 3) * 0.2 + 0.2, (补丁号 % 3) * 0.2 + 0.2, 0, 1)。 */
static const unsigned ps_primid_v2y[] = {
   0x00000050, 0x00000044, 0x0100086a, 0x03000862, 0x00101012,
   0x00000002, 0x04000863, 0x00101022, 0x00000002, 0x00000007,
   0x03000065, 0x001020f2, 0x00000000, 0x02000068, 0x00000001,
   0x0800004e, 0x0000d000, 0x00100012, 0x00000000, 0x0010101a,
   0x00000002, 0x00004001, 0x00000003, 0x05000056, 0x00100012,
   0x00000000, 0x0010000a, 0x00000000, 0x09000032, 0x00102012,
   0x00000000, 0x0010000a, 0x00000000, 0x00004001, 0x3e4ccccd,
   0x00004001, 0x3e4ccccd, 0x0800004e, 0x0000d000, 0x00100012,
   0x00000000, 0x0010100a, 0x00000002, 0x00004001, 0x00000003,
   0x05000056, 0x00100012, 0x00000000, 0x0010000a, 0x00000000,
   0x09000032, 0x00102022, 0x00000000, 0x0010000a, 0x00000000,
   0x00004001, 0x3e4ccccd, 0x00004001, 0x3e4ccccd, 0x08000036,
   0x001020c2, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
   0x00000000, 0x3f800000, 0x0100003e,
};

static void
test_ps_primitive_id(void)
{
   static const struct {
      const char *name;
      const unsigned *code;
   } cases[] = {
      { "ps_primid_v1x", ps_primid_v1x },
      { "ps_primid_v2y", ps_primid_v2y },
   };

   for (unsigned k = 0; k < ARRAY_SIZE(cases); k++) {
      const char *name = cases[k].name;
      struct chain_result r;

      run_chain(name, cases[k].code, &r);
      CHECK(!r.xlate_failed && r.nir_done, "%s: no NIR (%s)", name,
            r.fail_reason ? r.fail_reason : "-");
      if (!r.nir_done)
         continue;
      fprintf(stdout, "%s: nir load_primitive_id=%u primid_input_loads=%u; pan=%s reads_primid=%d "
              "fixed_varyings=0x%x ld_var_buf=%d\n",
              name, r.nir.prim_id, r.nir.in_primid_loads, r.pan_ok ? "ok" : "FAIL",
              r.pan.fs_reads_primid, r.pan.fs_fixed_varyings, r.pan.fs_ld_var_buf);
      CHECK(r.nir.prim_id >= 1, "%s: no load_primitive_id (SV_PrimitiveID must be read as a "
            "system value)", name);
      CHECK(r.nir.in_primid_loads == 0, "%s: %u load(s) of the VARYING_SLOT_PRIMITIVE_ID input; "
            "no stage writes that varying", name, r.nir.in_primid_loads);
      CHECK(r.pan_ok, "%s: panfrost compile failed", name);
      /* 驱动按 reads_primitive_id 打开 tiler 的图元号供应（Primitive Index Enable） */
      CHECK(r.pan.fs_reads_primid, "%s: info.fs.reads_primitive_id is not set", name);
      /* 固定槽里留着 PRIMITIVE_ID 时片元着色器还在按 varying 排它的槽 */
      CHECK(!(r.pan.fs_fixed_varyings & VARYING_BIT_PRIMITIVE_ID),
            "%s: fixed varyings 0x%x still hold PRIMITIVE_ID", name, r.pan.fs_fixed_varyings);
      CHECK(r.pan.fs_ld_var_buf, "%s: not LD_VAR_BUF: the fragment shader reads a varying "
            "outside VAR0..VAR15", name);
   }
}

/* ------------------------------------------------------------------------ */
/* 几何着色器（D3D10 GS → TGSI → NIR GS → 通用 GS 处理）。                    */
/* 手写 token 流按 fxc 的编码（dcl_input_siv v[n][0] 在 dcl_inputprimitive     */
/* 之前、dcl_input vPrim 是 0 分量操作数、vPrim 作源是 1 分量操作数）。        */
/* 核的是 run_chain 里 scan_gs 记下的东西：shader_info.gs、emit / end 个数、   */
/* 每个 emit 之前输出的值读的是哪个输入的哪个顶点（常量下标折叠之后）。         */
/* ------------------------------------------------------------------------ */

/* v[vtx][reg]：二维输入，两维都可以带相对寻址 */
static void
op_v2(struct prog *p, unsigned bits, struct ix vtx, struct ix reg)
{
   struct ix i[2] = {vtx, reg};
   put_operand(p, bits, D3D10_SB_OPERAND_TYPE_INPUT, 2, i);
}

/* dcl_input v[nverts][reg].mask；name 非 0 时 dcl_input_siv v[nverts][reg].mask, name */
static void
dcl_gs_in(struct prog *p, unsigned nverts, unsigned reg, unsigned mask, D3D10_SB_NAME name)
{
   i_begin(p, name ? OPC(DCL_INPUT_SIV) : OPC(DCL_INPUT));
   op_v2(p, MASK(mask), IMM(nverts), IMM(reg));
   if (name)
      put(p, ENCODE_D3D10_SB_NAME(name));
   i_end(p);
}

/* vPrim：dcl 里 0 分量、作源 1 分量（fxc 的编码，probe gs_primid 的 SHDR 里就是这样） */
static void
op_vprim(struct prog *p, bool dcl)
{
   put(p, ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(dcl ? D3D10_SB_OPERAND_0_COMPONENT : D3D10_SB_OPERAND_1_COMPONENT) |
          ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_INPUT_PRIMITIVEID) |
          ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
}

static void
dcl_gs_prims(struct prog *p, D3D10_SB_PRIMITIVE in, D3D10_SB_PRIMITIVE_TOPOLOGY out, unsigned maxout)
{
   i_begin(p, OPC(DCL_GS_INPUT_PRIMITIVE) | ENCODE_D3D10_SB_GS_INPUT_PRIMITIVE(in));
   i_end(p);
   i_begin(p, OPC(DCL_GS_OUTPUT_PRIMITIVE_TOPOLOGY) | ENCODE_D3D10_SB_GS_OUTPUT_PRIMITIVE_TOPOLOGY(out));
   i_end(p);
   i_begin(p, OPC(DCL_MAX_OUTPUT_VERTEX_COUNT));
   put(p, maxout);
   i_end(p);
}

/* opcode = OPC(DCL_OUTPUT) / OPC(DCL_OUTPUT_SIV) / OPC(DCL_OUTPUT_SGV)（后两个带 name） */
static void
dcl_out(struct prog *p, unsigned opcode, unsigned reg, unsigned mask, D3D10_SB_NAME name)
{
   i_begin(p, opcode);
   op_o(p, MASK(mask), reg);
   if (opcode != OPC(DCL_OUTPUT))
      put(p, ENCODE_D3D10_SB_NAME(name));
   i_end(p);
}

/* mov o<o>.mask, v[vtx][reg]<src_bits> */
static void
mov_o_v2(struct prog *p, unsigned o, unsigned mask, unsigned src_bits, struct ix vtx, struct ix reg)
{
   i_begin(p, OPC(MOV));
   op_o(p, MASK(mask), o);
   op_v2(p, src_bits, vtx, reg);
   i_end(p);
}

/* 三角形进、三角形带出（maxout 3），顶点按 2、0、1 的顺序输出，末尾 cut：
 *   dcl_input_siv v[3][0], position    dcl_input v[3][1]
 *   mov o0, v[k][0]  mov o1, v[k][1]  emit     （k = 2, 0, 1）
 *   cut  ret */
static const unsigned gs_pass_order[3] = {2, 0, 1};

static void
gen_gs_passthru(struct prog *p)
{
   p_begin(p, D3D10_SB_GEOMETRY_SHADER);
   dcl_gs_in(p, 3, 0, M_ALL, D3D10_SB_NAME_POSITION);
   dcl_gs_in(p, 3, 1, M_ALL, 0);
   dcl_gs_prims(p, D3D10_SB_PRIMITIVE_TRIANGLE, D3D10_SB_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, 3);
   dcl_out(p, OPC(DCL_OUTPUT_SIV), 0, M_ALL, D3D10_SB_NAME_POSITION);
   dcl_out(p, OPC(DCL_OUTPUT), 1, M_ALL, 0);
   for (unsigned i = 0; i < 3; i++) {
      mov_o_v2(p, 0, M_ALL, XYZW, IMM(gs_pass_order[i]), IMM(0));
      mov_o_v2(p, 1, M_ALL, XYZW, IMM(gs_pass_order[i]), IMM(1));
      ins0(p, OPC(EMIT));
   }
   ins0(p, OPC(CUT));
   ret(p);
   p_end(p);
}

/* 相对顶点下标（ANGLE 的三角形 GS 在循环里按 v[r0.x] 取顶点）：
 *   r0.x = 1 / cb0[0].x
 *   mov o0, v[r0.x + 1][0]   → 常量版 顶点 2
 *   mov o1, v[r0.x][1]       → 常量版 顶点 1
 *   mov o2, v[r0.x][r0.x]    → 两维都相对（寄存器选择链的每个候选都带顶点下标）：常量版 v[1][1]
 *   emit  ret */
static void
gen_gs_vertex_rel(struct prog *p, bool dynamic)
{
   p_begin(p, D3D10_SB_GEOMETRY_SHADER);
   dcl_gs_in(p, 3, 0, M_ALL, D3D10_SB_NAME_POSITION);
   dcl_gs_in(p, 3, 1, M_ALL, 0);
   dcl_gs_prims(p, D3D10_SB_PRIMITIVE_TRIANGLE, D3D10_SB_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, 1);
   if (dynamic)
      dcl_cb(p, 0, 1);
   dcl_outputs3(p, D3D10_SB_GEOMETRY_SHADER);
   dcl_temps(p, 1);
   set_index(p, dynamic);
   mov_o_v2(p, 0, M_ALL, XYZW, IMMREL(1, 0, D3D10_SB_4_COMPONENT_X), IMM(0));
   mov_o_v2(p, 1, M_ALL, XYZW, REL(0, D3D10_SB_4_COMPONENT_X), IMM(1));
   mov_o_v2(p, 2, M_ALL, XYZW, REL(0, D3D10_SB_4_COMPONENT_X), REL(0, D3D10_SB_4_COMPONENT_X));
   ins0(p, OPC(EMIT));
   ret(p);
   p_end(p);
}

/* 二维输入的相对寄存器下标（选择链带上顶点下标）：点进点出，v[1][0..3]
 *   r0.x = 1 / cb0[0].x
 *   mov o0, v[0][0]
 *   mov o1, v[0][r0.x + 1]   → 常量版 v[0][2]
 *   mov o2, v[0][r0.x]       → 常量版 v[0][1]
 *   emit  ret
 * hole = true：只声明 v[][0] 和 v[][2]（d3d10umd 要回错，不能读错寄存器），o2 改读 v[0][3]（没声明）。 */
static void
gen_gs_reg_rel(struct prog *p, bool dynamic, bool hole)
{
   p_begin(p, D3D10_SB_GEOMETRY_SHADER);
   dcl_gs_in(p, 1, 0, M_ALL, D3D10_SB_NAME_POSITION);
   for (unsigned i = 1; i < 4; i++) {
      if (!hole || i == 2)
         dcl_gs_in(p, 1, i, M_ALL, 0);
   }
   dcl_gs_prims(p, D3D10_SB_PRIMITIVE_POINT, D3D10_SB_PRIMITIVE_TOPOLOGY_POINTLIST, 1);
   if (dynamic)
      dcl_cb(p, 0, 1);
   dcl_outputs3(p, D3D10_SB_GEOMETRY_SHADER);
   dcl_temps(p, 1);
   set_index(p, dynamic);
   mov_o_v2(p, 0, M_ALL, XYZW, IMM(0), IMM(0));
   if (hole) {
      mov_o_v2(p, 1, M_ALL, XYZW, IMM(0), REL(0, D3D10_SB_4_COMPONENT_X));
      mov_o_v2(p, 2, M_ALL, XYZW, IMM(0), IMM(3));
   } else {
      mov_o_v2(p, 1, M_ALL, XYZW, IMM(0), IMMREL(1, 0, D3D10_SB_4_COMPONENT_X));
      mov_o_v2(p, 2, M_ALL, XYZW, IMM(0), REL(0, D3D10_SB_4_COMPONENT_X));
   }
   ins0(p, OPC(EMIT));
   ret(p);
   p_end(p);
}

/* SV_PrimitiveID：输入 vPrim，输出 SV_PrimitiveID（dcl_output_sgv）
 *   dcl_input vPrim
 *   mov o0, v[0][0]  utof o1, vPrim  mov o2.x, vPrim  emit  ret */
static void
gen_gs_primid(struct prog *p)
{
   p_begin(p, D3D10_SB_GEOMETRY_SHADER);
   dcl_gs_in(p, 3, 0, M_ALL, D3D10_SB_NAME_POSITION);
   i_begin(p, OPC(DCL_INPUT));
   op_vprim(p, true);
   i_end(p);
   dcl_gs_prims(p, D3D10_SB_PRIMITIVE_TRIANGLE, D3D10_SB_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, 3);
   dcl_out(p, OPC(DCL_OUTPUT_SIV), 0, M_ALL, D3D10_SB_NAME_POSITION);
   dcl_out(p, OPC(DCL_OUTPUT), 1, M_ALL, 0);
   dcl_out(p, OPC(DCL_OUTPUT_SGV), 2, M_X, D3D10_SB_NAME_PRIMITIVE_ID);
   mov_o_v2(p, 0, M_ALL, XYZW, IMM(0), IMM(0));
   i_begin(p, OPC(UTOF));
   op_o(p, MASK(M_ALL), 1);
   op_vprim(p, false);
   i_end(p);
   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_X), 2);
   op_vprim(p, false);
   i_end(p);
   ins0(p, OPC(EMIT));
   ret(p);
   p_end(p);
}

/* 带邻接的三角形（6 个顶点；0/2/4 是图元本身，1/3/5 是邻接顶点），两条带：
 *   v[0] v[2] v[4] cut  v[1] v[3] v[5]（最后一个用 emit_then_cut） */
static const unsigned gs_adj_order[6] = {0, 2, 4, 1, 3, 5};

static void
gen_gs_adjacency(struct prog *p)
{
   p_begin(p, D3D10_SB_GEOMETRY_SHADER);
   dcl_gs_in(p, 6, 0, M_ALL, D3D10_SB_NAME_POSITION);
   dcl_gs_prims(p, D3D10_SB_PRIMITIVE_TRIANGLE_ADJ, D3D10_SB_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, 6);
   dcl_out(p, OPC(DCL_OUTPUT_SIV), 0, M_ALL, D3D10_SB_NAME_POSITION);
   for (unsigned i = 0; i < 6; i++) {
      mov_o_v2(p, 0, M_ALL, XYZW, IMM(gs_adj_order[i]), IMM(0));
      ins0(p, i == 5 ? OPC(EMITTHENCUT) : OPC(EMIT));
      if (i == 2)
         ins0(p, OPC(CUT));
   }
   ret(p);
   p_end(p);
}

/* 系统值输出装在别的分量里（ANGLE 点 GS 的形状：o1.x 是 texcoord、o1.y 是
 * SV_RenderTargetArrayIndex），再加一个装在 .z 的 SV_ViewportArrayIndex：
 *   dcl_output o1.x  dcl_output_siv o1.y, rendertarget_array_index  dcl_output_siv o2.z, viewport_array_index
 *   汇编：mov o0, v[0][0]  mov o1.x, v[0][1].x  mov o1.y, v[0][1].y  mov o2.z, v[0][1].z  emit  ret */
static void
gen_gs_layer_comp(struct prog *p)
{
   p_begin(p, D3D10_SB_GEOMETRY_SHADER);
   dcl_gs_in(p, 1, 0, M_ALL, D3D10_SB_NAME_POSITION);
   dcl_gs_in(p, 1, 1, M_ALL, 0);
   dcl_gs_prims(p, D3D10_SB_PRIMITIVE_POINT, D3D10_SB_PRIMITIVE_TOPOLOGY_POINTLIST, 1);
   dcl_out(p, OPC(DCL_OUTPUT_SIV), 0, M_ALL, D3D10_SB_NAME_POSITION);
   dcl_out(p, OPC(DCL_OUTPUT), 1, M_X, 0);
   dcl_out(p, OPC(DCL_OUTPUT_SIV), 1, D3D10_SB_OPERAND_4_COMPONENT_MASK_Y,
           D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX);
   dcl_out(p, OPC(DCL_OUTPUT_SIV), 2, D3D10_SB_OPERAND_4_COMPONENT_MASK_Z,
           D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX);
   mov_o_v2(p, 0, M_ALL, XYZW, IMM(0), IMM(0));
   mov_o_v2(p, 1, M_X, SEL1(D3D10_SB_4_COMPONENT_X), IMM(0), IMM(1));
   mov_o_v2(p, 1, D3D10_SB_OPERAND_4_COMPONENT_MASK_Y, SEL1(D3D10_SB_4_COMPONENT_Y), IMM(0), IMM(1));
   mov_o_v2(p, 2, D3D10_SB_OPERAND_4_COMPONENT_MASK_Z, SEL1(D3D10_SB_4_COMPONENT_Z), IMM(0), IMM(1));
   ins0(p, OPC(EMIT));
   ret(p);
   p_end(p);
}

/* 循环里 emit（gs_max_output / ANGLE 三角形 GS 的形状），maxout 8：
 *   r0.x = 0
 *   loop  uge r1.x, r0.x, l(8)  breakc_nz r1.x  mov o0, v[0][0]  emit  iadd r0.x, r0.x, l(1)  endloop
 *   cut  ret */
static void
gen_gs_loop(struct prog *p)
{
   p_begin(p, D3D10_SB_GEOMETRY_SHADER);
   dcl_gs_in(p, 1, 0, M_ALL, D3D10_SB_NAME_POSITION);
   dcl_gs_prims(p, D3D10_SB_PRIMITIVE_POINT, D3D10_SB_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, 8);
   dcl_out(p, OPC(DCL_OUTPUT_SIV), 0, M_ALL, D3D10_SB_NAME_POSITION);
   dcl_temps(p, 2);
   set_r(p, 0, 0);
   ins0(p, OPC(LOOP));
   alu_rri(p, OPC(UGE), 1, 0, 8);
   jumpc_nz(p, OPC(BREAKC), 1);
   mov_o_v2(p, 0, M_ALL, XYZW, IMM(0), IMM(0));
   ins0(p, OPC(EMIT));
   alu_rri(p, OPC(IADD), 0, 0, 1);
   ins0(p, OPC(ENDLOOP));
   ins0(p, OPC(CUT));
   ret(p);
   p_end(p);
}

/* 分支里 emit，emit 之后不重写 o1（emit 读出所有声明的 o# 寄存器；emit 之后
 * o# 是否保留 learn 没写，fxc 编出的 GS 在每个 emit 前都重写全部输出；本实现保留上次写的
 * 值），maxout 3：
 *   mov o0, v[0][0]  mov o1, v[0][1]  emit
 *   mov r0.x, cb0[0].x  if_nz r0.x  mov o0, v[1][0]  emit  endif
 *   汇编：mov o0, v[2][0]  emit  cut  ret */
static void
gen_gs_branch(struct prog *p)
{
   p_begin(p, D3D10_SB_GEOMETRY_SHADER);
   dcl_gs_in(p, 3, 0, M_ALL, D3D10_SB_NAME_POSITION);
   dcl_gs_in(p, 3, 1, M_ALL, 0);
   dcl_gs_prims(p, D3D10_SB_PRIMITIVE_TRIANGLE, D3D10_SB_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, 3);
   dcl_cb(p, 0, 1);
   dcl_out(p, OPC(DCL_OUTPUT_SIV), 0, M_ALL, D3D10_SB_NAME_POSITION);
   dcl_out(p, OPC(DCL_OUTPUT), 1, M_ALL, 0);
   dcl_temps(p, 1);
   mov_o_v2(p, 0, M_ALL, XYZW, IMM(0), IMM(0));
   mov_o_v2(p, 1, M_ALL, XYZW, IMM(0), IMM(1));
   ins0(p, OPC(EMIT));
   set_index(p, true);
   jumpc_nz(p, OPC(IF), 0);
   mov_o_v2(p, 0, M_ALL, XYZW, IMM(1), IMM(0));
   ins0(p, OPC(EMIT));
   ins0(p, OPC(ENDIF));
   mov_o_v2(p, 0, M_ALL, XYZW, IMM(2), IMM(0));
   ins0(p, OPC(EMIT));
   ins0(p, OPC(CUT));
   ret(p);
   p_end(p);
}

/* 越界的相对顶点下标夹到最后一个顶点（NIR 数组访问不能越界），三角形进：
 *   r0.x = 2   mov o0, v[r0.x + 1][0]   → 3 夹成顶点 2
 *   r0.x = -1  mov o1, v[r0.x][1]       → 0xffffffff（无符号）夹成顶点 2
 *              mov o2, v[r0.x + 1][1]   → -1 + 1 = 0，不夹
 *   emit  ret */
static void
gen_gs_vertex_clamp(struct prog *p)
{
   p_begin(p, D3D10_SB_GEOMETRY_SHADER);
   dcl_gs_in(p, 3, 0, M_ALL, D3D10_SB_NAME_POSITION);
   dcl_gs_in(p, 3, 1, M_ALL, 0);
   dcl_gs_prims(p, D3D10_SB_PRIMITIVE_TRIANGLE, D3D10_SB_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, 1);
   dcl_outputs3(p, D3D10_SB_GEOMETRY_SHADER);
   dcl_temps(p, 1);
   set_r(p, 0, 2);
   mov_o_v2(p, 0, M_ALL, XYZW, IMMREL(1, 0, D3D10_SB_4_COMPONENT_X), IMM(0));
   set_r(p, 0, 0xffffffffu);
   mov_o_v2(p, 1, M_ALL, XYZW, REL(0, D3D10_SB_4_COMPONENT_X), IMM(1));
   mov_o_v2(p, 2, M_ALL, XYZW, IMMREL(1, 0, D3D10_SB_4_COMPONENT_X), IMM(1));
   ins0(p, OPC(EMIT));
   ret(p);
   p_end(p);
}

/* 第 k 个 emit 之前，输出 t 的值是不是整读输入 loc 的第 vtx 个顶点（标量输出另核分量 comp） */
static void
expect_gs_src(const struct chain_result *r, const char *name, unsigned k, unsigned t, int loc, int vtx, int comp)
{
   const struct gs_src *s;

   CHECK(k < r->gs.emits && k < TEST_GS_MAX_EMITS, "%s: no emit #%u", name, k);
   if (k >= r->gs.emits || k >= TEST_GS_MAX_EMITS)
      return;
   s = &r->gs.src[k][t];
   CHECK(s->loc == loc && s->vtx == vtx && s->comp == comp,
         "%s: emit #%u output %s reads (loc %d, vertex %d, comp %d), want (loc %d, vertex %d, comp %d)",
         name, k, gl_varying_slot_name_for_stage(gs_tracked_loc[t], MESA_SHADER_GEOMETRY),
         s->loc, s->vtx, s->comp, loc, vtx, comp);
}

static void
expect_gs_info(const struct chain_result *r, const char *name, enum mesa_prim in, unsigned vertices_in,
               enum mesa_prim out, unsigned vertices_out)
{
   CHECK(r->gs_done, "%s: GS not translated", name);
   if (!r->gs_done)
      return;
   CHECK(r->gs.input_primitive == in && r->gs.vertices_in == vertices_in,
         "%s: input %s/%u, want %s/%u", name, u_prim_name(r->gs.input_primitive), r->gs.vertices_in,
         u_prim_name(in), vertices_in);
   CHECK(r->gs.output_primitive == out && r->gs.vertices_out == vertices_out,
         "%s: output %s/%u, want %s/%u", name, u_prim_name(r->gs.output_primitive), r->gs.vertices_out,
         u_prim_name(out), vertices_out);
   CHECK(r->gs.invocations == 1, "%s: invocations=%u", name, r->gs.invocations);
   CHECK(r->gs.active_stream_mask == (r->gs.emits ? 1u : 0u), "%s: active_stream_mask=0x%x",
         name, r->gs.active_stream_mask);
   CHECK(r->gs.ok, "%s: GS lowering failed", name);
}

static void
test_gs(void)
{
   static struct prog p;
   struct chain_result r;

   gen_gs_passthru(&p);
   run_chain("gs_passthru", p.t, &r);
   expect_gs_info(&r, "gs_passthru", MESA_PRIM_TRIANGLES, 3, MESA_PRIM_TRIANGLE_STRIP, 3);
   CHECK(r.gs.emits == 3 && r.gs.ends == 1 && r.gs.uses_end_primitive,
         "gs_passthru: emits=%u ends=%u uses_end_primitive=%d", r.gs.emits, r.gs.ends, r.gs.uses_end_primitive);
   for (unsigned k = 0; k < 3; k++) {
      expect_gs_src(&r, "gs_passthru", k, GS_T_POS, VARYING_SLOT_POS, gs_pass_order[k], -1);
      expect_gs_src(&r, "gs_passthru", k, GS_T_VAR1, VARYING_SLOT_VAR1, gs_pass_order[k], -1);
   }
   CHECK(r.gs.per_vertex_loads >= 6 && r.gs.emits_counter == 3 && r.gs.set_counts >= 1,
         "gs_passthru: lowered per_vertex_loads=%u emit_with_counter=%u set_count=%u",
         r.gs.per_vertex_loads, r.gs.emits_counter, r.gs.set_counts);

   gen_gs_vertex_rel(&p, false);
   run_chain("gs_vertex_rel_const", p.t, &r);
   expect_gs_info(&r, "gs_vertex_rel_const", MESA_PRIM_TRIANGLES, 3, MESA_PRIM_TRIANGLE_STRIP, 1);
   expect_gs_src(&r, "gs_vertex_rel_const", 0, GS_T_POS, VARYING_SLOT_POS, 2, -1);
   expect_gs_src(&r, "gs_vertex_rel_const", 0, GS_T_VAR1, VARYING_SLOT_VAR1, 1, -1);
   expect_gs_src(&r, "gs_vertex_rel_const", 0, GS_T_VAR2, VARYING_SLOT_VAR1, 1, -1);

   gen_gs_vertex_rel(&p, true);
   run_chain("gs_vertex_rel_dynamic", p.t, &r);
   expect_gs_info(&r, "gs_vertex_rel_dynamic", MESA_PRIM_TRIANGLES, 3, MESA_PRIM_TRIANGLE_STRIP, 1);
   CHECK(r.gs.in_loads_dyn_vertex >= 2, "gs_vertex_rel_dynamic: loads with a dynamic vertex index = %u, want >= 2",
         r.gs.in_loads_dyn_vertex);

   gen_gs_reg_rel(&p, false, false);
   run_chain("gs_reg_rel_const", p.t, &r);
   expect_gs_info(&r, "gs_reg_rel_const", MESA_PRIM_POINTS, 1, MESA_PRIM_POINTS, 1);
   expect_gs_src(&r, "gs_reg_rel_const", 0, GS_T_POS, VARYING_SLOT_POS, 0, -1);
   expect_gs_src(&r, "gs_reg_rel_const", 0, GS_T_VAR1, VARYING_SLOT_VAR2, 0, -1);
   expect_gs_src(&r, "gs_reg_rel_const", 0, GS_T_VAR2, VARYING_SLOT_VAR1, 0, -1);

   gen_gs_reg_rel(&p, true, false);
   run_chain("gs_reg_rel_dynamic", p.t, &r);
   expect_gs_info(&r, "gs_reg_rel_dynamic", MESA_PRIM_POINTS, 1, MESA_PRIM_POINTS, 1);
   /* 选择链要读到 v[0][0..3] 四个输入 */
   CHECK(r.gs.in_loads >= 4, "gs_reg_rel_dynamic: input loads = %u, want >= 4", r.gs.in_loads);

   /* 二维输入的相对寄存器下标要查连续性（从 v[][0] 的 TGSI 号起算，
    * 中间有洞时读错寄存器），没声明的 v[n][i] 在 ureg_src_dimension 的
    * assert(reg.File != TGSI_FILE_NULL) 处会 abort。两种都要回错。 */
   gen_gs_reg_rel(&p, false, true);
   run_chain("gs_reg_rel_hole", p.t, &r);
   CHECK(r.xlate_failed && !r.nir_done, "gs_reg_rel_hole: translate should fail cleanly");
   CHECK(r.fail_reason && strstr(r.fail_reason, "non-contiguous"), "gs_reg_rel_hole: reason '%s'",
         r.fail_reason ? r.fail_reason : "(null)");
   {
      /* 只有没声明寄存器的直接读：mov o1, v[0][3] */
      p_begin(&p, D3D10_SB_GEOMETRY_SHADER);
      dcl_gs_in(&p, 1, 0, M_ALL, D3D10_SB_NAME_POSITION);
      dcl_gs_prims(&p, D3D10_SB_PRIMITIVE_POINT, D3D10_SB_PRIMITIVE_TOPOLOGY_POINTLIST, 1);
      dcl_outputs3(&p, D3D10_SB_GEOMETRY_SHADER);
      mov_o_v2(&p, 0, M_ALL, XYZW, IMM(0), IMM(0));
      mov_o_v2(&p, 1, M_ALL, XYZW, IMM(0), IMM(3));
      ins0(&p, OPC(EMIT));
      ret(&p);
      p_end(&p);
      run_chain("gs_undeclared_input", p.t, &r);
      CHECK(r.xlate_failed && !r.nir_done, "gs_undeclared_input: translate should fail cleanly");
      CHECK(r.fail_reason && strstr(r.fail_reason, "not declared"), "gs_undeclared_input: reason '%s'",
            r.fail_reason ? r.fail_reason : "(null)");
   }

   gen_gs_primid(&p);
   run_chain("gs_primid", p.t, &r);
   expect_gs_info(&r, "gs_primid", MESA_PRIM_TRIANGLES, 3, MESA_PRIM_TRIANGLE_STRIP, 3);
   CHECK(r.gs.prim_id_loads >= 1, "gs_primid: no load_primitive_id");
   expect_gs_src(&r, "gs_primid", 0, GS_T_PRIMID, -2, -1, -1);
   CHECK(r.gs.out_type[GS_T_PRIMID] == GLSL_TYPE_INT, "gs_primid: SV_PrimitiveID output type %d, want int",
         r.gs.out_type[GS_T_PRIMID]);

   gen_gs_adjacency(&p);
   run_chain("gs_adjacency", p.t, &r);
   expect_gs_info(&r, "gs_adjacency", MESA_PRIM_TRIANGLES_ADJACENCY, 6, MESA_PRIM_TRIANGLE_STRIP, 6);
   CHECK(r.gs.emits == 6 && r.gs.ends == 2, "gs_adjacency: emits=%u ends=%u, want 6 / 2", r.gs.emits, r.gs.ends);
   for (unsigned k = 0; k < 6; k++)
      expect_gs_src(&r, "gs_adjacency", k, GS_T_POS, VARYING_SLOT_POS, gs_adj_order[k], -1);

   gen_gs_layer_comp(&p);
   run_chain("gs_layer_comp", p.t, &r);
   expect_gs_info(&r, "gs_layer_comp", MESA_PRIM_POINTS, 1, MESA_PRIM_POINTS, 1);
   expect_gs_src(&r, "gs_layer_comp", 0, GS_T_LAYER, VARYING_SLOT_VAR1, 0, 1);
   expect_gs_src(&r, "gs_layer_comp", 0, GS_T_VIEWPORT, VARYING_SLOT_VAR1, 0, 2);
   CHECK(r.gs.out_type[GS_T_LAYER] == GLSL_TYPE_INT && r.gs.out_type[GS_T_VIEWPORT] == GLSL_TYPE_INT,
         "gs_layer_comp: LAYER / VIEWPORT output types %d / %d, want int", r.gs.out_type[GS_T_LAYER],
         r.gs.out_type[GS_T_VIEWPORT]);

   gen_gs_loop(&p);
   run_chain("gs_loop", p.t, &r);
   expect_gs_info(&r, "gs_loop", MESA_PRIM_POINTS, 1, MESA_PRIM_TRIANGLE_STRIP, 8);
   CHECK(r.gs.emits >= 1 && r.gs.ends == 1 && r.gs.emits_counter == r.gs.emits,
         "gs_loop: emits=%u ends=%u emit_with_counter=%u", r.gs.emits, r.gs.ends, r.gs.emits_counter);

   /* if 里的 emit 在 if 里写出两个输出；没重写的 o1 三次都是 v[0][1] */
   gen_gs_branch(&p);
   run_chain("gs_branch", p.t, &r);
   expect_gs_info(&r, "gs_branch", MESA_PRIM_TRIANGLES, 3, MESA_PRIM_TRIANGLE_STRIP, 3);
   CHECK(r.gs.emits == 3 && r.gs.ends == 1 && r.gs.emits_counter == 3,
         "gs_branch: emits=%u ends=%u emit_with_counter=%u", r.gs.emits, r.gs.ends, r.gs.emits_counter);
   /* 每次 emit 写 o0（SV_Position）与 o1，o0 另写一份到 GENERIC[0]（D3D11 功能
    * 规范 4.4.3），三次 emit 共 9 次写；if 里那次 emit 的 3 次写在控制流里。 */
   CHECK(r.nir.out_stores == 9 && r.nir.out_stores_in_cf == 3, "gs_branch: output stores = %u (in cf %u), want 9 (3)",
         r.nir.out_stores, r.nir.out_stores_in_cf);
   for (unsigned k = 0; k < 3; k++) {
      expect_gs_src(&r, "gs_branch", k, GS_T_POS, VARYING_SLOT_POS, k, -1);
      expect_gs_src(&r, "gs_branch", k, GS_T_VAR1, VARYING_SLOT_VAR1, 0, -1);
   }

   gen_gs_vertex_clamp(&p);
   run_chain("gs_vertex_clamp", p.t, &r);
   expect_gs_info(&r, "gs_vertex_clamp", MESA_PRIM_TRIANGLES, 3, MESA_PRIM_TRIANGLE_STRIP, 1);
   expect_gs_src(&r, "gs_vertex_clamp", 0, GS_T_POS, VARYING_SLOT_POS, 2, -1);
   expect_gs_src(&r, "gs_vertex_clamp", 0, GS_T_VAR1, VARYING_SLOT_VAR1, 2, -1);
   expect_gs_src(&r, "gs_vertex_clamp", 0, GS_T_VAR2, VARYING_SLOT_VAR1, 0, -1);
}

/* tgsi_to_nir 对不合法 / 不支持的 GS TGSI 回错不崩（ureg 直接造，d3d10umd 出不来）。
 * 0～3 号流是合法的（SM5 的多流），只超出上限的流号
 * 回错；stream 1 的正向用例在 test_gs_errors 末尾。 */
enum { GSE_STREAM4, GSE_VS_2D, GSE_VS_EMIT, GSE_NO_VERTEX, GSE_VERTEX_OOB, GSE_IN_PRIM, GSE_OUT_PRIM, GSE_COUNT };

static void
test_gs_errors(void)
{
   static const struct { const char *name, *reason; } want[GSE_COUNT] = {
      [GSE_STREAM4]    = { "gse_stream4",    "stream 4 does not exist" },
      [GSE_VS_2D]      = { "gse_vs_2d",      "2D input register outside a geometry shader" },
      [GSE_VS_EMIT]    = { "gse_vs_emit",    "EMIT/ENDPRIM outside a geometry shader" },
      [GSE_NO_VERTEX]  = { "gse_no_vertex",  "without a vertex index" },
      [GSE_VERTEX_OOB] = { "gse_vertex_oob", "vertex index 3 out of range (3 vertices)" },
      [GSE_IN_PRIM]    = { "gse_in_prim",    "unsupported geometry shader input primitive" },
      [GSE_OUT_PRIM]   = { "gse_out_prim",   "unsupported geometry shader output primitive" },
   };

   for (unsigned k = 0; k < GSE_COUNT; k++) {
      bool vs = k == GSE_VS_2D || k == GSE_VS_EMIT;
      struct ureg_program *ureg = ureg_create(vs ? MESA_SHADER_VERTEX : MESA_SHADER_GEOMETRY);
      struct ureg_dst out = ureg_DECL_output(ureg, TGSI_SEMANTIC_POSITION, 0);
      struct ureg_src in;
      unsigned n;

      if (vs) {
         in = ureg_DECL_vs_input(ureg, 0);
      } else {
         ureg_property(ureg, TGSI_PROPERTY_GS_INPUT_PRIM, k == GSE_IN_PRIM ? MESA_PRIM_QUADS : MESA_PRIM_TRIANGLES);
         ureg_property(ureg, TGSI_PROPERTY_GS_OUTPUT_PRIM,
                       k == GSE_OUT_PRIM ? MESA_PRIM_TRIANGLES : MESA_PRIM_TRIANGLE_STRIP);
         ureg_property(ureg, TGSI_PROPERTY_GS_MAX_OUTPUT_VERTICES, 3);
         in = ureg_DECL_input(ureg, TGSI_SEMANTIC_POSITION, 0, 0, 1);
      }
      switch (k) {
      case GSE_VS_2D:
         ureg_MOV(ureg, out, ureg_src_dimension(in, 0));
         break;
      case GSE_NO_VERTEX:
         ureg_MOV(ureg, out, in);
         break;
      case GSE_VERTEX_OOB:
         ureg_MOV(ureg, out, ureg_src_dimension(in, 3));   /* 三角形只有顶点 0..2 */
         break;
      default:
         ureg_MOV(ureg, out, vs ? in : ureg_src_dimension(in, 0));
         break;
      }
      if (k != GSE_VS_2D)
         ureg_EMIT(ureg, ureg_imm1u(ureg, k == GSE_STREAM4 ? 4 : 0));
      ureg_END(ureg);

      const struct tgsi_token *tokens = ureg_get_tokens(ureg, &n);
      nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
      const char *why = tgsi_to_nir_last_error();
      fprintf(stdout, "%s: tgsi_to_nir %s: %s\n", want[k].name, nir ? "ok" : "FAILED (clean error)",
              nir ? "-" : (why ? why : "?"));
      CHECK(nir == NULL, "%s: tgsi_to_nir should refuse", want[k].name);
      CHECK(nir != NULL || (why && strstr(why, want[k].reason)), "%s: reason '%s', want '%s'",
            want[k].name, why ? why : "(null)", want[k].reason);
      if (nir)
         ralloc_free(nir);
      ureg_free_tokens(tokens);
      ureg_destroy(ureg);
   }

   /* 1～3 号流合法。一条 emit 写到流 1，落成
    * emit_vertex 的 stream_id 1，active_stream_mask 是 0x2。 */
   {
      struct ureg_program *ureg = ureg_create(MESA_SHADER_GEOMETRY);
      struct ureg_dst out = ureg_DECL_output(ureg, TGSI_SEMANTIC_POSITION, 0);
      struct ureg_src in = ureg_DECL_input(ureg, TGSI_SEMANTIC_POSITION, 0, 0, 1);
      unsigned n;

      ureg_property(ureg, TGSI_PROPERTY_GS_INPUT_PRIM, MESA_PRIM_TRIANGLES);
      ureg_property(ureg, TGSI_PROPERTY_GS_OUTPUT_PRIM, MESA_PRIM_TRIANGLE_STRIP);
      ureg_property(ureg, TGSI_PROPERTY_GS_MAX_OUTPUT_VERTICES, 3);
      ureg_MOV(ureg, out, ureg_src_dimension(in, 0));
      ureg_EMIT(ureg, ureg_imm1u(ureg, 1));
      ureg_END(ureg);

      const struct tgsi_token *tokens = ureg_get_tokens(ureg, &n);
      nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
      unsigned stream1_emits = 0;

      CHECK(nir != NULL, "gse_stream1: tgsi_to_nir refused: %s",
            tgsi_to_nir_last_error() ? tgsi_to_nir_last_error() : "?");
      if (nir) {
         nir_validate_shader(nir, "D11-SM5.T7 test: GS stream 1");
         nir_foreach_function_impl(impl, nir) {
            nir_foreach_block(block, impl) {
               nir_foreach_instr(instr, block) {
                  if (instr->type == nir_instr_type_intrinsic &&
                      nir_instr_as_intrinsic(instr)->intrinsic ==
                         nir_intrinsic_emit_vertex &&
                      nir_intrinsic_stream_id(nir_instr_as_intrinsic(instr)) == 1)
                     stream1_emits++;
               }
            }
         }
         CHECK(nir->info.gs.active_stream_mask == 0x2,
               "gse_stream1: active_stream_mask = 0x%x, want 0x2",
               nir->info.gs.active_stream_mask);
         CHECK(stream1_emits == 1, "gse_stream1: %u emits on stream 1, want 1",
               stream1_emits);
         fprintf(stdout, "gse_stream1: tgsi_to_nir ok: stream 1 emit, "
                         "active_stream_mask=0x%x\n",
                 nir->info.gs.active_stream_mask);
         ralloc_free(nir);
      }
      ureg_free_tokens(tokens);
      ureg_destroy(ureg);
   }
}

/* probe gs_so_vs 的 VS（HLSL_GS_VS，ANGLE 变换反馈那种 VS）：
 *   dcl_input v0.xy
 *   dcl_input v1.xyzw
 *   dcl_output_siv o0.xyzw, position
 *   dcl_output o1.xyzw
 *   mov o0.xy, v0.xyxx
 *   mov o0.zw, l(0, 0, 0, 1)
 *   mov o1, v1
 *   ret */
static void
gen_so_vs(struct prog *p)
{
   const unsigned m_xy = D3D10_SB_OPERAND_4_COMPONENT_MASK_X | D3D10_SB_OPERAND_4_COMPONENT_MASK_Y;
   const unsigned m_zw = D3D10_SB_OPERAND_4_COMPONENT_MASK_Z | D3D10_SB_OPERAND_4_COMPONENT_MASK_W;

   p_begin(p, D3D10_SB_VERTEX_SHADER);
   for (unsigned i = 0; i < 2; i++) {
      struct ix ix = IMM(i);
      i_begin(p, OPC(DCL_INPUT));
      put_operand(p, MASK(i == 0 ? m_xy : M_ALL), D3D10_SB_OPERAND_TYPE_INPUT, 1, &ix);
      i_end(p);
   }
   dcl_output(p, 0, true);
   dcl_output(p, 1, false);
   i_begin(p, OPC(MOV));
   op_o(p, MASK(m_xy), 0);
   op_v(p, XYZW, IMM(0));
   i_end(p);
   i_begin(p, OPC(MOV));
   op_o(p, MASK(m_zw), 0);
   op_imm4(p, fbits(0.0f), fbits(0.0f), fbits(0.0f), fbits(1.0f));
   i_end(p);
   i_begin(p, OPC(MOV));
   op_o(p, MASK(M_ALL), 1);
   op_v(p, XYZW, IMM(1));
   i_end(p);
   ret(p);
   p_end(p);
}

static unsigned
count_intrinsic(const nir_shader *s, nir_intrinsic_op op)
{
   unsigned n = 0;
   nir_foreach_function_impl(impl, s) {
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
count_viewport_loads(const nir_shader *s)
{
   return count_intrinsic(s, nir_intrinsic_load_viewport_scale) +
          count_intrinsic(s, nir_intrinsic_load_viewport_offset);
}

/* d3d10umd CreateStreamOutVs 的换算：D3D 输出寄存器号 → TGSI 输出号（找不到回 -1） */
static int
tgsi_output_of(const struct tgsi_token *tokens, const unsigned *mapping, unsigned reg)
{
   struct tgsi_shader_info info;
   tgsi_scan_shader(tokens, &info);
   for (unsigned j = 0; j < info.num_outputs; j++) {
      if (mapping[j] == reg)
         return (int)j;
   }
   return -1;
}

static void
test_vs_stream_output(void)
{
   static struct prog p;
   unsigned mapping[PIPE_MAX_SHADER_OUTPUTS];

   gen_so_vs(&p);
   memset(mapping, 0xff, sizeof mapping);   /* 同 d3d10umd CreateVertexShader */
   const struct tgsi_token *tokens = Shader_tgsi_translate(p.t, mapping);
   CHECK(tokens != NULL, "so_vs: translate failed");
   if (!tokens)
      return;
   if (g_print_tgsi)
      tgsi_dump_to_file(tokens, 0, stdout);

   const int o0 = tgsi_output_of(tokens, mapping, 0), o1 = tgsi_output_of(tokens, mapping, 1);
   CHECK(o0 >= 0 && o1 >= 0, "so_vs: D3D o0 / o1 -> TGSI %d / %d", o0, o1);

   /* probe 的声明：{ SV_Position xyzw, COLOR0 xyzw }，单缓冲 32 B/顶点（d3d10umd 换算后） */
   struct pipe_stream_output_info so;
   memset(&so, 0, sizeof so);
   so.num_outputs = 2;
   so.output[0].register_index = o0;
   so.output[0].num_components = 4;
   so.output[1].register_index = o1;
   so.output[1].num_components = 4;
   so.output[1].dst_offset = 4;
   for (unsigned b = 0; b < PIPE_MAX_SO_BUFFERS; b++)
      so.stride[b] = 8;

   /* 1. 声明 → xfb_info */
   nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
   CHECK(nir != NULL, "so_vs: tgsi_to_nir failed");
   if (!nir) {
      FREE((void *)tokens);
      return;
   }
   const bool ok = panfrost_nir_xfb_from_stream_output(nir, &so);
   CHECK(ok && nir->xfb_info && nir->info.has_transform_feedback_varyings,
         "so_vs: stream output declaration not converted");
   if (ok) {
      const nir_xfb_info *x = nir->xfb_info;
      CHECK(x->output_count == 2 && x->buffers_written == 1 && x->buffers[0].stride == 32,
            "so_vs: xfb_info outputs=%u buffers=0x%x stride0=%u", x->output_count,
            x->buffers_written, x->buffers[0].stride);
      CHECK(x->output_count == 2 && x->outputs[0].location == VARYING_SLOT_POS &&
               x->outputs[0].offset == 0 && x->outputs[0].component_mask == 0xf &&
               x->outputs[1].location == VARYING_SLOT_VAR1 && x->outputs[1].offset == 16 &&
               x->outputs[1].component_mask == 0xf,
            "so_vs: xfb outputs wrong (loc %u/%u, offset %u/%u)", x->outputs[0].location,
            x->outputs[1].location, x->outputs[0].offset, x->outputs[1].offset);
   }

   /* 2. panfrost_create_shader_state 的顺序：I/O lowering 后克隆 XFB 程序，两份各自 postprocess */
   pan_preprocess_nir(nir, TEST_GPU_ID);
   pan_nir_lower_texture_early(nir, TEST_GPU_ID);
   nir_lower_io(nir, nir_var_shader_in | nir_var_shader_out,
                glsl_type_size, nir_lower_io_use_interpolated_input_intrinsics);
   nir_shader *xfb = ok ? panfrost_nir_clone_for_xfb(nir, NULL, 10) : NULL;
   /* RK_GS=1 时带流输出的 VS 也另编软件变体（不带流输出，pan_gs.c） */
   nir_shader *sw = panfrost_gs_vs_sw_nir(nir, NULL);
   pan_postprocess_nir(nir, TEST_GPU_ID);
   panfrost_nir_retype_tgsi_vs_inputs(nir);
   {
      struct pan_result rs;
      pan_postprocess_nir(sw, TEST_GPU_ID);
      panfrost_nir_retype_tgsi_vs_inputs(sw);
      const bool oks = compile_panfrost_variant_ex(sw, &rs, true);
      /* 软件变体把全部输出写进内存，含 o0 另写到 GENERIC[0] 的那一份（另写份只在
       * 光栅化变体里按像素着色器的输入删），所以是 3 次 store_global。 */
      CHECK(oks && rs.sysvals_unknown == 0 && !sw->xfb_info &&
               count_intrinsic(sw, nir_intrinsic_store_global) == 3,
            "so_vs: VS software variant (ok %d, store_global %u)", oks,
            count_intrinsic(sw, nir_intrinsic_store_global));
      fprintf(stdout, "so_vs: vs_sw pan=%s regs=%u instrs=%u bytes=%u\n", oks ? "ok" : "FAIL",
              rs.work_regs, rs.instrs, rs.bytes);
      ralloc_free(sw);
   }
   if (xfb) {
      pan_postprocess_nir(xfb, TEST_GPU_ID);
      panfrost_nir_retype_tgsi_vs_inputs(xfb);
      nir_validate_shader(xfb, "S10-8 test: XFB clone");

      const unsigned outs = count_intrinsic(xfb, nir_intrinsic_store_output);
      const unsigned globs = count_intrinsic(xfb, nir_intrinsic_store_global);
      const unsigned vp = count_viewport_loads(xfb);
      CHECK(outs == 0 && globs == 2 && vp == 0,
            "so_vs: XFB program store_output=%u store_global=%u viewport loads=%u "
            "(want 0 / 2 / 0)", outs, globs, vp);

      /* 硬件 XFB 程序只在几何着色器模拟关着时用，按上游 panfrost_launch_xfb 的写法
       * 逐顶点派发、属性正常 load_input 读；不再有 CPU 拆出的顶点表（没有
       * load_attribute_pan，也没有读顶点表的 load_global）。主程序不动。 */
      const unsigned ins = count_intrinsic(xfb, nir_intrinsic_load_input);
      const unsigned attrs = count_intrinsic(xfb, nir_intrinsic_load_attribute_pan);
      const unsigned lists = count_intrinsic(xfb, nir_intrinsic_load_global);
      const unsigned main_ins = count_intrinsic(nir, nir_intrinsic_load_input);
      const unsigned main_attrs = count_intrinsic(nir, nir_intrinsic_load_attribute_pan);
      CHECK(ins > 0 && ins == main_ins && attrs == 0 && main_attrs == 0 && lists == 0,
            "so_vs: XFB program load_input=%u load_attribute_pan=%u load_global=%u, main "
            "load_input=%u load_attribute_pan=%u (want main / 0 / 0, main / 0)", ins, attrs,
            lists, main_ins, main_attrs);

      /* 对照：在 postprocess 之后克隆再降 XFB，位置已被改写为屏幕坐标（读视口） */
      nir_shader *old = nir_shader_clone(NULL, nir);
      nir_opt_constant_folding(old);
      nir_io_add_intrinsic_xfb_info(old);
      pan_nir_lower_xfb(old);
      const unsigned old_vp = count_viewport_loads(old);
      CHECK(old_vp > 0, "so_vs: control (clone after postprocess) has no viewport load");
      ralloc_free(old);

      /* 3. XFB 程序与光栅化用的主程序都能编（pan_shader.c：编完主程序清掉 XFB 标记） */
      struct pan_result rx, rm;
      const bool okx = compile_panfrost_variant(xfb, &rx);
      nir->info.has_transform_feedback_varyings = false;
      const bool okm = compile_panfrost_variant(nir, &rm);
      CHECK(okx && rx.sysvals_unknown == 0, "so_vs: XFB program compile failed (sysvals %u, unknown %u)",
            rx.sysvals, rx.sysvals_unknown);
      CHECK(okm, "so_vs: main program compile failed");
      CHECK(rx.vs_attr_pan == attrs && rx.vs_attr_pan_bad_table == 0,
            "so_vs: XFB program load_attribute_pan=%u, %u not in the attribute table (want %u / 0)",
            rx.vs_attr_pan, rx.vs_attr_pan_bad_table, attrs);
      fprintf(stdout, "so_vs: xfb_info outputs=%u; XFB program store_global=%u viewport loads=%u "
              "(control %u) load_attribute_pan=%u load_global=%u bytes=%u sysvals=%u; main bytes=%u\n",
              nir->xfb_info ? nir->xfb_info->output_count : 0, globs, vp, old_vp, attrs, lists,
              rx.bytes, rx.sysvals, rm.bytes);
      ralloc_free(xfb);
   }
   ralloc_free(nir);

   /* 4. panfrost 表达不了的声明：回 false，不 assert，不留 xfb_info */
   struct pipe_stream_output_info bad = so;
   bad.output[1].register_index = 7;   /* 不是输出 */
   nir = tgsi_to_nir(tokens, &g_screen, false);
   if (nir) {
      CHECK(!panfrost_nir_xfb_from_stream_output(nir, &bad) && !nir->xfb_info,
            "so_vs: a register that is not an output must be rejected");
      ralloc_free(nir);
   }
   bad = so;
   bad.output[1] = so.output[0];        /* 同一分量写两次 */
   bad.output[1].dst_offset = 4;
   nir = tgsi_to_nir(tokens, &g_screen, false);
   if (nir) {
      CHECK(!panfrost_nir_xfb_from_stream_output(nir, &bad) && !nir->xfb_info,
            "so_vs: the same component streamed twice must be rejected");
      ralloc_free(nir);
   }
   /* 步长上限是 D3D11_SO_BUFFER_MAX_STRIDE_IN_BYTES = 2048 字节（512 dword）：513 拒收，
    * 512 原样收进 xfb_info 的字节步长（硬件 XFB 程序与几何链都按它算地址）；元素超出
    * 步长时 XFB 程序会写出 CPU 算的容量，也要拒收 */
   bad = so;
   for (unsigned b = 0; b < PIPE_MAX_SO_BUFFERS; b++)
      bad.stride[b] = 513;
   nir = tgsi_to_nir(tokens, &g_screen, false);
   if (nir) {
      CHECK(!panfrost_nir_xfb_from_stream_output(nir, &bad) && !nir->xfb_info,
            "so_vs: a 2052-byte buffer stride must be rejected");
      ralloc_free(nir);
   }
   for (unsigned b = 0; b < PIPE_MAX_SO_BUFFERS; b++)
      bad.stride[b] = 512;
   nir = tgsi_to_nir(tokens, &g_screen, false);
   if (nir) {
      const bool ok512 = panfrost_nir_xfb_from_stream_output(nir, &bad);
      CHECK(ok512 && nir->xfb_info->buffers[0].stride == 2048,
            "so_vs: a 512-dword buffer stride must be accepted as is (ok %d, stride %u)",
            ok512, ok512 ? nir->xfb_info->buffers[0].stride : 0);
      ralloc_free(nir);
   }
   bad = so;
   for (unsigned b = 0; b < PIPE_MAX_SO_BUFFERS; b++)
      bad.stride[b] = 7;                /* COLOR0 在 dword 4..7，超出 7 个 dword 的步长 */
   nir = tgsi_to_nir(tokens, &g_screen, false);
   if (nir) {
      CHECK(!panfrost_nir_xfb_from_stream_output(nir, &bad) && !nir->xfb_info,
            "so_vs: an element past the buffer stride must be rejected");
      ralloc_free(nir);
   }
   FREE((void *)tokens);
}

/* GS 加流输出（probe gs_streamout 的形状：SV_Position + COLOR0，32 B/顶点）。
 * 与驱动 create_gs_state 一样先转 xfb_info，再走 poly：rast 程序里要有写流输出的
 * store_global，pre-GS 更新偏移，各程序都能编 */
static void
test_gs_stream_output(void)
{
   static struct prog p;
   unsigned mapping[PIPE_MAX_SHADER_OUTPUTS];

   gen_gs_passthru(&p);
   memset(mapping, 0xff, sizeof mapping);
   const struct tgsi_token *tokens = Shader_tgsi_translate(p.t, mapping);
   CHECK(tokens != NULL, "gs_so: translate failed");
   if (!tokens)
      return;

   const int o0 = tgsi_output_of(tokens, mapping, 0), o1 = tgsi_output_of(tokens, mapping, 1);
   CHECK(o0 >= 0 && o1 >= 0, "gs_so: D3D o0 / o1 -> TGSI %d / %d", o0, o1);

   struct pipe_stream_output_info so;
   memset(&so, 0, sizeof so);
   so.num_outputs = 2;
   so.output[0].register_index = o0;
   so.output[0].num_components = 4;
   so.output[1].register_index = o1;
   so.output[1].num_components = 4;
   so.output[1].dst_offset = 4;
   for (unsigned b = 0; b < PIPE_MAX_SO_BUFFERS; b++)
      so.stride[b] = 8;

   nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   CHECK(nir != NULL, "gs_so: tgsi_to_nir failed");
   if (!nir)
      return;
   const bool ok = panfrost_nir_xfb_from_stream_output(nir, &so);
   CHECK(ok && nir->xfb_info, "gs_so: stream output declaration not converted");

   struct gs_pan_result gp;
   char progs[256];
   compile_gs_panfrost(nir, &gp);
   format_gs_programs(&gp, progs, sizeof progs);
   fprintf(stdout, "gs_so: poly shape=%s xfb=%d prefix_sum=%d rast_store_global=%u ->%s pan_gs=%s\n",
           panfrost_gs_shape_name(gp.info.shape), gp.info.xfb, gp.info.prefix_sum,
           gp.rast_store_global, progs, gp.ok ? "ok" : "FAIL");
   CHECK(gp.ok, "gs_so: geometry shader programs did not all compile");
   CHECK(gp.info.xfb && gp.rast_store_global >= 2,
         "gs_so: xfb=%d rast store_global=%u (want 1 / >= 2: POSITION + COLOR0)", gp.info.xfb,
         gp.rast_store_global);
   ralloc_free(nir);
}

/* uavs_vs 的顶点着色器：探针按 vs_5_0、D3DCompile 缺省标志编出的 SHEX。
 * 原始缓冲上的原子加与 Store 写外部内存；绘制是三角形列表。直通几何着色器
 * 按分解后的三角形生成，再走与驱动相同的 poly 拆分和 panfrost 编译。 */
static const unsigned uavs_vs_tokens[] = {
   0x00010050, 0x0000005f, 0x0100086a, 0x0300009d, 0x0011e000, 0x00000000,
   0x04000060, 0x00101012, 0x00000000, 0x00000006, 0x04000067, 0x001020f2,
   0x00000000, 0x00000001, 0x02000068, 0x00000001, 0x070000ad, 0x0011e000,
   0x00000000, 0x00004001, 0x00000000, 0x00004001, 0x00000001, 0x07000029,
   0x00100012, 0x00000000, 0x0010100a, 0x00000000, 0x00004001, 0x00000002,
   0x0700001e, 0x00100012, 0x00000000, 0x0010000a, 0x00000000, 0x00004001,
   0x00000004, 0x09000023, 0x00100022, 0x00000000, 0x0010100a, 0x00000000,
   0x00004001, 0x00000007, 0x00004001, 0x00000003, 0x070000a6, 0x0011e012,
   0x00000000, 0x0010000a, 0x00000000, 0x0010001a, 0x00000000, 0x0800004e,
   0x0000d000, 0x00100012, 0x00000000, 0x0010100a, 0x00000000, 0x00004001,
   0x00000003, 0x0a000020, 0x00100032, 0x00000000, 0x00100006, 0x00000000,
   0x00004002, 0x00000001, 0x00000002, 0x00000000, 0x00000000, 0x0f000037,
   0x00102032, 0x00000000, 0x00100046, 0x00000000, 0x00004002, 0x3f000000,
   0x3f000000, 0x00000000, 0x00000000, 0x00004002, 0xbf000000, 0xbf000000,
   0x00000000, 0x00000000, 0x08000036, 0x001020c2, 0x00000000, 0x00004002,
   0x00000000, 0x00000000, 0x00000000, 0x3f800000, 0x0100003e,
};

static int
passthrough_vs_slot_count(const struct glsl_type *type, bool bindless)
{
   (void)bindless;
   return glsl_count_attribute_slots(type, false);
}

/* 与 panfrost_nir_writes_external_memory 同一判据：图像与着色器缓冲的存储、
 * 原子算写外部内存。建 CSO 时在预处理之前扫，这里也在降级之前扫。 */
static bool
vs_writes_external_memory(const nir_shader *nir)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_intrinsic_writes_external_memory(nir_instr_as_intrinsic(instr)))
               return true;
         }
      }
   }
   return false;
}

static void
test_uavs_vs_passthrough_gs(void)
{
   unsigned mapping[PIPE_MAX_SHADER_OUTPUTS];
   const struct tgsi_token *tokens;
   nir_shader *vs, *gs;
   struct gs_pan_result gp;
   char progs[256];
   bool writes;

   memset(mapping, 0xff, sizeof mapping);
   tokens = Shader_tgsi_translate(uavs_vs_tokens, mapping);
   CHECK(tokens != NULL, "uavs_vs passthrough: translate failed");
   if (!tokens)
      return;

   vs = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   CHECK(vs != NULL && vs->info.stage == MESA_SHADER_VERTEX,
         "uavs_vs passthrough: tgsi_to_nir failed");
   if (!vs)
      return;

   writes = vs_writes_external_memory(vs);
   CHECK(writes, "uavs_vs passthrough: vertex shader does not write external memory");

   /* 与 create_shader_state 交给直通几何着色器的顶点 NIR 同一形态：建时降级、
    * I/O 降成 store_output（输出变量还在）、后处理、TGSI 输入改无类型。 */
   pan_preprocess_nir(vs, TEST_GPU_ID);
   pan_nir_lower_texture_early(vs, TEST_GPU_ID);
   nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out, passthrough_vs_slot_count,
                nir_lower_io_use_interpolated_input_intrinsics);
   pan_postprocess_nir(vs, TEST_GPU_ID);
   panfrost_nir_retype_tgsi_vs_inputs(vs);

   gs = panfrost_gs_passthrough_from_vs(
      vs, g_screen.nir_options[MESA_SHADER_GEOMETRY], MESA_PRIM_TRIANGLES);
   ralloc_free(vs);
   CHECK(gs != NULL && gs->info.stage == MESA_SHADER_GEOMETRY &&
            gs->info.gs.input_primitive == MESA_PRIM_TRIANGLES &&
            gs->info.outputs_written != 0,
         "uavs_vs passthrough: geometry shader was not created");
   if (!gs)
      return;

   compile_gs_panfrost(gs, &gp);
   format_gs_programs(&gp, progs, sizeof progs);
   fprintf(stdout,
           "uavs_vs passthrough: writes_memory=%d poly=%s in=%s out=%s ->%s pan_gs=%s%s%s\n",
           writes, panfrost_gs_shape_name(gp.info.shape),
           u_prim_name(gs->info.gs.input_primitive),
           u_prim_name(gs->info.gs.output_primitive), progs,
           gp.ok ? "ok" : "FAIL", gp.bad ? " unsupported=" : "",
           gp.bad ? gp.bad : "");
   CHECK(gp.ok, "uavs_vs passthrough: geometry shader programs did not all compile (%s)",
         gp.bad ? gp.bad : "see the line above");
   ralloc_free(gs);
}

/* fl11probe opt_vp16 的两个几何着色器：探针运行时的做法（d3dcompiler_47 的 D3DCompile、
 * /T gs_5_0、标志 0）在本机编出的 SHEX 正文，开发板上 d3dcompiler_47 的版本不同时
 * 指令可能略有出入 [推断]。输入 v[3][0] 位置、v[3][1].x 实例号；输出 o0 位置、o1 颜色、
 * o2.x 视口号。opt_gs_vp 写 v[0][1].x（实例号 0～15），opt_gs_vp16 写常量 16。 */
static const unsigned gs_vp_index_tokens[] = {
   0x00020050, 0x0000009f, 0x0100086a, 0x05000061, 0x002010f2, 0x00000003,
   0x00000000, 0x00000001, 0x0400005f, 0x00201012, 0x00000003, 0x00000001,
   0x02000068, 0x00000001, 0x0100185d, 0x0300008f, 0x00110000, 0x00000000,
   0x0100285c, 0x04000067, 0x001020f2, 0x00000000, 0x00000001, 0x03000065,
   0x001020f2, 0x00000001, 0x04000067, 0x00102012, 0x00000002, 0x00000005,
   0x0200005e, 0x00000003, 0x06000036, 0x001020f2, 0x00000000, 0x00201e46,
   0x00000000, 0x00000000, 0x0c000026, 0x0000d000, 0x00100072, 0x00000000,
   0x00004002, 0x00000025, 0x00000053, 0x0000001d, 0x00000000, 0x00201006,
   0x00000000, 0x00000001, 0x0b00004e, 0x0000d000, 0x00100072, 0x00000000,
   0x00100246, 0x00000000, 0x00004002, 0x000000c8, 0x000000be, 0x000000a0,
   0x00000000, 0x0a00001e, 0x00100072, 0x00000000, 0x00100246, 0x00000000,
   0x00004002, 0x00000010, 0x00000020, 0x00000040, 0x00000000, 0x05000056,
   0x00100072, 0x00000000, 0x00100246, 0x00000000, 0x0a000038, 0x00100072,
   0x00000000, 0x00100246, 0x00000000, 0x00004002, 0x3b808081, 0x3b808081,
   0x3b808081, 0x00000000, 0x05000036, 0x00102072, 0x00000001, 0x00100246,
   0x00000000, 0x05000036, 0x00102082, 0x00000001, 0x00004001, 0x3f800000,
   0x06000036, 0x00102012, 0x00000002, 0x0020100a, 0x00000000, 0x00000001,
   0x03000075, 0x00110000, 0x00000000, 0x06000036, 0x001020f2, 0x00000000,
   0x00201e46, 0x00000001, 0x00000000, 0x05000036, 0x00102072, 0x00000001,
   0x00100246, 0x00000000, 0x05000036, 0x00102082, 0x00000001, 0x00004001,
   0x3f800000, 0x06000036, 0x00102012, 0x00000002, 0x0020100a, 0x00000000,
   0x00000001, 0x03000075, 0x00110000, 0x00000000, 0x06000036, 0x001020f2,
   0x00000000, 0x00201e46, 0x00000002, 0x00000000, 0x05000036, 0x00102072,
   0x00000001, 0x00100246, 0x00000000, 0x05000036, 0x00102082, 0x00000001,
   0x00004001, 0x3f800000, 0x06000036, 0x00102012, 0x00000002, 0x0020100a,
   0x00000000, 0x00000001, 0x03000075, 0x00110000, 0x00000000, 0x03000076,
   0x00110000, 0x00000000, 0x0100003e,
};

static const unsigned gs_vp_index16_tokens[] = {
   0x00020050, 0x00000064, 0x0100086a, 0x05000061, 0x002010f2, 0x00000003,
   0x00000000, 0x00000001, 0x0400005f, 0x00201012, 0x00000003, 0x00000001,
   0x0100185d, 0x0300008f, 0x00110000, 0x00000000, 0x0100285c, 0x04000067,
   0x001020f2, 0x00000000, 0x00000001, 0x03000065, 0x001020f2, 0x00000001,
   0x04000067, 0x00102012, 0x00000002, 0x00000005, 0x0200005e, 0x00000003,
   0x06000036, 0x001020f2, 0x00000000, 0x00201e46, 0x00000000, 0x00000000,
   0x08000036, 0x001020f2, 0x00000001, 0x00004002, 0x3f50d0d1, 0x3f5cdcdd,
   0x3f50d0d1, 0x3f800000, 0x05000036, 0x00102012, 0x00000002, 0x00004001,
   0x00000010, 0x03000075, 0x00110000, 0x00000000, 0x06000036, 0x001020f2,
   0x00000000, 0x00201e46, 0x00000001, 0x00000000, 0x08000036, 0x001020f2,
   0x00000001, 0x00004002, 0x3f50d0d1, 0x3f5cdcdd, 0x3f50d0d1, 0x3f800000,
   0x05000036, 0x00102012, 0x00000002, 0x00004001, 0x00000010, 0x03000075,
   0x00110000, 0x00000000, 0x06000036, 0x001020f2, 0x00000000, 0x00201e46,
   0x00000002, 0x00000000, 0x08000036, 0x001020f2, 0x00000001, 0x00004002,
   0x3f50d0d1, 0x3f5cdcdd, 0x3f50d0d1, 0x3f800000, 0x05000036, 0x00102012,
   0x00000002, 0x00004001, 0x00000010, 0x03000075, 0x00110000, 0x00000000,
   0x03000076, 0x00110000, 0x00000000, 0x0100003e,
};

static unsigned
count_vp_transform_loads(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            const nir_intrinsic_op op = nir_instr_as_intrinsic(instr)->intrinsic;
            if (op == nir_intrinsic_load_viewport_scale ||
                op == nir_intrinsic_load_viewport_offset)
               n++;
         }
      }
   }
   return n;
}

/* 几何着色器写视口号时几何链 rast 段（硬件顶点程序）的视口变换按视口号取视口数组。
 * 按驱动的次序走：pan_gs.c 的 panfrost_gs_prepare_nir 与 panfrost_gs_lower_nir（poly
 * 拆分、rast 段的预处理与后处理），再按 panfrost_shader_compile 的顶点分支（缺省键，
 * IDVS）降系统值：写视口号走 panfrost_nir_lower_vs_viewport_sysvals。
 *
 * rast 段从顶点输出缓冲按四分量读回 v[0][1]，视口号是其中的 .x。后处理在视口变换之后
 * 把视口号的写挪到位置的写之后、并在写之前插一条取分量的 mov，这条 mov 排在视口变换
 * 两条读之后；降低要顺着 mov 取到之前算好的值，否则两条读留成 0 号视口的系统值，
 * 16 个实例都画进 0 号视口（开发板实测 opt_vp16：1 号格子左上角读到 0x00、期望 0x35，
 * 日志 "a viewport scale/offset load is not dominated by the viewport index"）。
 *
 * 判据：拆分形态是 static-per-instance（开发板实测的 GS draw 行）；降低返回真、两条
 * 读一条不剩、系统值表里有视口数组的地址与个数；编过 v10、按 IDVS 编。 */
static void
run_gs_viewport_index(const char *name, const unsigned *code)
{
   const struct tgsi_token *tokens = Shader_tgsi_translate(code, NULL);

   CHECK(tokens != NULL, "%s: translation failed (%s)", name,
         dx10_shader_fatal_reason());
   if (!tokens)
      return;

   nir_shader *gs = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   CHECK(gs != NULL && gs->info.stage == MESA_SHADER_GEOMETRY,
         "%s: tgsi_to_nir failed", name);
   if (!gs)
      return;
   CHECK(gs->info.outputs_written & BITFIELD64_BIT(VARYING_SLOT_VIEWPORT),
         "%s: outputs_written 0x%llx lacks VIEWPORT", name,
         (unsigned long long)gs->info.outputs_written);

   panfrost_gs_prepare_nir(gs, TEST_GPU_ID);

   struct panfrost_gs_nir g;
   panfrost_gs_lower_nir(nir_shader_clone(NULL, gs), TEST_GPU_ID, &g);
   ralloc_free(gs);

   CHECK(g.info.shape == POLY_GS_SHAPE_STATIC_PER_INSTANCE,
         "%s: poly shape %s, want static-per-instance", name,
         panfrost_gs_shape_name(g.info.shape));
   CHECK(g.rast != NULL, "%s: no rast program", name);

   if (g.rast) {
      nir_shader *s = g.rast;
      struct panfrost_sysvals sysvals = {0};
      bool has_addr = false, has_count = false;

      CHECK(s->info.outputs_written & VARYING_BIT_VIEWPORT,
            "%s: rast does not write the viewport index", name);
      CHECK(count_vp_transform_loads(s) == 2,
            "%s: rast has %u viewport scale/offset loads before lowering, want 2",
            name, count_vp_transform_loads(s));

      /* 与 panfrost_shader_compile 的顶点分支同序：缺省键不按无透视插值 */
      nir_inline_sysval(s, nir_intrinsic_load_noperspective_varyings_pan, 0);
      const bool by_index = panfrost_nir_lower_vs_viewport_sysvals(s, 10, &sysvals);
      const unsigned left = count_vp_transform_loads(s);

      for (unsigned i = 0; i < sysvals.sysval_count; i++) {
         has_addr |= sysvals.sysvals[i] == PAN_SYSVAL_VIEWPORT_ARRAY_ADDR;
         has_count |= sysvals.sysvals[i] == PAN_SYSVAL_VIEWPORT_ARRAY_COUNT;
      }
      CHECK(by_index, "%s: viewport transform not switched to the viewport index", name);
      CHECK(left == 0, "%s: %u viewport scale/offset load(s) left on viewport 0",
            name, left);
      CHECK(has_addr && has_count,
            "%s: viewport array address/count sysvals missing (%u sysvals)", name,
            sysvals.sysval_count);
      nir_validate_shader(s, "after the rast viewport index lowering");

      struct pan_compile_inputs inputs = {
         .gpu_id = TEST_GPU_ID,
         .fixed_varying_mask = pan_tess_varying_fixed_mask(s->info.outputs_written),
         .pushable_ubos = BITFIELD_BIT(0),
         .robust_descriptors = true,
      };
      if (sysvals.sysval_count)
         inputs.pushable_ubos |= BITFIELD_BIT(1); /* PAN_UBO_SYSVALS */
      panfrost_nir_lower_res_indices(s, &inputs);
      pan_nir_lower_texture_late(s, inputs.gpu_id);

      struct util_dynarray binary = UTIL_DYNARRAY_INIT;
      struct pan_shader_info info;
      memset(&info, 0, sizeof info);
      pan_shader_compile(s, &inputs, &binary, &info);
      CHECK(binary.size > 0, "%s: rast compile produced no binary", name);
      CHECK(info.vs.idvs, "%s: rast not compiled as an IDVS vertex program", name);
      fprintf(stdout, "%s: rast viewport transform by index=%d, %u loads left on "
                      "viewport 0, %u sysvals (viewport array %s), bytes=%u idvs=%d\n",
              name, by_index, left, sysvals.sysval_count,
              has_addr && has_count ? "yes" : "no", binary.size, info.vs.idvs);
      util_dynarray_fini(&binary);
   }

   ralloc_free(g.main);
   ralloc_free(g.count);
   ralloc_free(g.pre_gs);
   ralloc_free(g.rast);
}

static void
test_gs_viewport_index(void)
{
   run_gs_viewport_index("gs_vp_index", gs_vp_index_tokens);
   run_gs_viewport_index("gs_vp_index16", gs_vp_index16_tokens);
}

/* ------------------------------------------------------------------------ */
/* 有类型 UAV 的图像格式（ShaderTGSI_uav.h）：五种返回类型在写入、有类型读、 */
/* 原子三种用法下的格式；fl11probe uav_typed 的着色器经整条链后写入的分量数 */
/* ------------------------------------------------------------------------ */

static void
test_uav_typed_format_table(void)
{
   /* 写入恒为 NONE；读按返回类型：浮点与归一化不带格式（由图像描述符按视图
    * 格式转换），整数两种带四个分量的纯整数格式（NONE 的数据类型是 float；
    * 单分量的 R32 会让同槽先读后写的写入被截成一个分量）。atomic 为
    * NONE 的行不允许原子。 */
   static const struct {
      unsigned ret;
      enum pipe_format load, atomic;
   } valid[] = {
      { D3D10_SB_RETURN_TYPE_FLOAT, PIPE_FORMAT_NONE, PIPE_FORMAT_NONE },
      { D3D10_SB_RETURN_TYPE_UINT, PIPE_FORMAT_R32G32B32A32_UINT,
        PIPE_FORMAT_R32_UINT },
      { D3D10_SB_RETURN_TYPE_SINT, PIPE_FORMAT_R32G32B32A32_SINT,
        PIPE_FORMAT_R32_SINT },
      { D3D10_SB_RETURN_TYPE_UNORM, PIPE_FORMAT_NONE, PIPE_FORMAT_NONE },
      { D3D10_SB_RETURN_TYPE_SNORM, PIPE_FORMAT_NONE, PIPE_FORMAT_NONE },
   };
   /* 枚举里其余的值与枚举外的值：三种用法都不行 */
   static const unsigned invalid[] = {
      0, D3D10_SB_RETURN_TYPE_MIXED, D3D11_SB_RETURN_TYPE_DOUBLE,
      D3D11_SB_RETURN_TYPE_CONTINUED, D3D11_SB_RETURN_TYPE_UNUSED, 10, ~0u,
   };
   enum pipe_format f;
   bool ok;

   for (unsigned i = 0; i < ARRAY_SIZE(valid); i++) {
      unsigned t = valid[i].ret;

      f = PIPE_FORMAT_COUNT;
      ok = uav_typed_format(UAV_TYPED_STORE, t, &f);
      CHECK(ok && f == PIPE_FORMAT_NONE, "ret %u store: ok=%d fmt=%s", t, ok,
            util_format_name(f));
      f = PIPE_FORMAT_COUNT;
      ok = uav_typed_format(UAV_TYPED_LOAD, t, &f);
      CHECK(ok && f == valid[i].load, "ret %u load: ok=%d fmt=%s, want %s", t,
            ok, util_format_name(f), util_format_name(valid[i].load));
      f = PIPE_FORMAT_COUNT;
      ok = uav_typed_format(UAV_TYPED_ATOMIC, t, &f);
      CHECK(ok == (valid[i].atomic != PIPE_FORMAT_NONE) && f == valid[i].atomic,
            "ret %u atomic: ok=%d fmt=%s, want %s", t, ok, util_format_name(f),
            util_format_name(valid[i].atomic));
   }

   for (unsigned i = 0; i < ARRAY_SIZE(invalid); i++) {
      for (unsigned use = UAV_TYPED_STORE; use <= UAV_TYPED_ATOMIC; use++) {
         f = PIPE_FORMAT_COUNT;
         ok = uav_typed_format((enum uav_typed_use)use, invalid[i], &f);
         CHECK(!ok && f == PIPE_FORMAT_NONE, "ret %u use %u: ok=%d fmt=%s",
               invalid[i], use, ok, util_format_name(f));
      }
   }
   fprintf(stdout, "uav typed format table: %u valid x 3 uses, %u invalid\n",
           (unsigned)ARRAY_SIZE(valid), (unsigned)ARRAY_SIZE(invalid));
}

/* fxc 10.1 按 cs_5_0、缺省优化（与 fl11probe 的 D3DCompile 同版本、同标志）编
 * fl11probe.c 的 HLSL_UAV_TW_RGBA8 / TW_RGBA16F / TW_R32U / TRW_R32S，取 SHEX
 * 块。前两个就是开发板上 uav_typed 失败的两个变体。 */
static const unsigned uav_tw_rgba8[79] = {
   0x00050050, 0x0000004f, 0x0100086a, 0x0400189c, 0x0011e000, 0x00000000,
   0x00005555, 0x0200005f, 0x00020032, 0x02000068, 0x00000001, 0x0400009b,
   0x00000008, 0x00000008, 0x00000001, 0x06000029, 0x00100012, 0x00000000,
   0x0002001a, 0x00004001, 0x00000003, 0x0600001e, 0x00100012, 0x00000000,
   0x0010000a, 0x00000000, 0x0002000a, 0x0f000023, 0x00100072, 0x00000000,
   0x00100006, 0x00000000, 0x00004002, 0x00000007, 0x0000000d, 0x0000001d,
   0x00000000, 0x00004002, 0x0000000b, 0x0000001d, 0x00000047, 0x00000000,
   0x0a000001, 0x00100072, 0x00000000, 0x00100246, 0x00000000, 0x00004002,
   0x000000ff, 0x000000ff, 0x000000ff, 0x00000000, 0x05000056, 0x00100072,
   0x00000000, 0x00100246, 0x00000000, 0x0a000038, 0x00100072, 0x00000000,
   0x00100246, 0x00000000, 0x00004002, 0x3b808081, 0x3b808081, 0x3b808081,
   0x00000000, 0x05000036, 0x00100082, 0x00000000, 0x00004001, 0x3f800000,
   0x060000a4, 0x0011e0f2, 0x00000000, 0x00020546, 0x00100e46, 0x00000000,
   0x0100003e,
};
static const unsigned uav_tw_rgba16f[64] = {
   0x00050050, 0x00000040, 0x0100086a, 0x0400189c, 0x0011e000, 0x00000000,
   0x00005555, 0x0200005f, 0x00020032, 0x02000068, 0x00000002, 0x0400009b,
   0x00000008, 0x00000008, 0x00000001, 0x06000029, 0x00100012, 0x00000000,
   0x0002001a, 0x00004001, 0x00000003, 0x0600001e, 0x00100012, 0x00000000,
   0x0010000a, 0x00000000, 0x0002000a, 0x07000001, 0x00100012, 0x00000000,
   0x0010000a, 0x00000000, 0x00004001, 0x0000003f, 0x0800001e, 0x00100022,
   0x00000000, 0x8010000a, 0x00000041, 0x00000000, 0x00004001, 0x00004000,
   0x0a00001e, 0x001000d2, 0x00000000, 0x00100006, 0x00000000, 0x00004002,
   0x00003800, 0x00000000, 0x00003c00, 0x0000bc00, 0x05000083, 0x001000f2,
   0x00000001, 0x00100d86, 0x00000000, 0x060000a4, 0x0011e0f2, 0x00000000,
   0x00020546, 0x00100e46, 0x00000001, 0x0100003e,
};
static const unsigned uav_tw_r32u[41] = {
   0x00050050, 0x00000029, 0x0100086a, 0x0400189c, 0x0011e000, 0x00000000,
   0x00004444, 0x0200005f, 0x00020032, 0x02000068, 0x00000001, 0x0400009b,
   0x00000008, 0x00000008, 0x00000001, 0x06000029, 0x00100012, 0x00000000,
   0x0002001a, 0x00004001, 0x00000003, 0x0600001e, 0x00100012, 0x00000000,
   0x0010000a, 0x00000000, 0x0002000a, 0x0700001e, 0x00100012, 0x00000000,
   0x0010000a, 0x00000000, 0x00004001, 0x12340000, 0x060000a4, 0x0011e0f2,
   0x00000000, 0x00020546, 0x00100006, 0x00000000, 0x0100003e,
};
static const unsigned uav_trw_r32s[37] = {
   0x00050050, 0x00000025, 0x0100086a, 0x0400189c, 0x0011e000, 0x00000000,
   0x00003333, 0x0200005f, 0x00020032, 0x02000068, 0x00000001, 0x0400009b,
   0x00000008, 0x00000008, 0x00000001, 0x880000a3, 0x800000c2, 0x000cccc3,
   0x00100012, 0x00000000, 0x00020546, 0x0011ee46, 0x00000000, 0x0700001e,
   0x00100012, 0x00000000, 0x0010000a, 0x00000000, 0x00004001, 0xfffffc18,
   0x060000a4, 0x0011e0f2, 0x00000000, 0x00020546, 0x00100006, 0x00000000,
   0x0100003e,
};

/* TGSI 里图像声明、STORE、LOAD 的格式（PIPE_FORMAT_COUNT = 没有这条）；
 * tgsi_to_nir 之后与 nir_opt_shrink_stores 之后 image_store 的分量数。
 * 后者就是 panfrost 的 bi_optimize_nir 截分量的那一步。 */
static void
check_uav_typed_chain(const char *name, const unsigned *code,
                      enum pipe_format want_store, enum pipe_format want_load,
                      unsigned want_comps)
{
   unsigned output_mapping[PIPE_MAX_SHADER_OUTPUTS];
   enum pipe_format decl = PIPE_FORMAT_COUNT, store = PIPE_FORMAT_COUNT;
   enum pipe_format load = PIPE_FORMAT_COUNT;
   unsigned comps = 0, comps_shrunk = 0;
   nir_alu_type src_type = nir_type_invalid;
   struct tgsi_parse_context ctx;
   struct chain_result r;
   const struct tgsi_token *tokens = Shader_tgsi_translate(code, output_mapping);

   CHECK(tokens != NULL, "%s: translation failed (%s)", name,
         dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
   if (!tokens)
      return;

   tgsi_parse_init(&ctx, tokens);
   while (!tgsi_parse_end_of_tokens(&ctx)) {
      tgsi_parse_token(&ctx);
      if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_DECLARATION &&
          ctx.FullToken.FullDeclaration.Declaration.File == TGSI_FILE_IMAGE)
         decl = ctx.FullToken.FullDeclaration.Image.Format;
      if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_INSTRUCTION) {
         const struct tgsi_full_instruction *in = &ctx.FullToken.FullInstruction;

         if (in->Instruction.Opcode == TGSI_OPCODE_STORE &&
             in->Dst[0].Register.File == TGSI_FILE_IMAGE)
            store = in->Memory.Format;
         if (in->Instruction.Opcode == TGSI_OPCODE_LOAD &&
             in->Src[0].Register.File == TGSI_FILE_IMAGE)
            load = in->Memory.Format;
      }
   }
   tgsi_parse_free(&ctx);

   nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   CHECK(nir != NULL, "%s: tgsi_to_nir failed (%s)", name, tgsi_to_nir_last_error());
   if (!nir)
      return;

   for (unsigned pass = 0; pass < 2; pass++) {
      if (pass)
         nir_opt_shrink_stores(nir, true);
      nir_foreach_function_impl(impl, nir) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type != nir_instr_type_intrinsic)
                  continue;
               nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
               if (in->intrinsic != nir_intrinsic_image_store)
                  continue;
               if (pass) {
                  comps_shrunk = in->num_components;
               } else {
                  comps = in->num_components;
                  src_type = nir_intrinsic_src_type(in);
               }
            }
         }
      }
   }
   ralloc_free(nir);

   CHECK(decl == PIPE_FORMAT_NONE, "%s: DCL IMAGE format %s, want NONE", name,
         util_format_name(decl));
   CHECK(store == want_store, "%s: STORE format %s, want %s", name,
         util_format_name(store), util_format_name(want_store));
   CHECK(load == want_load, "%s: LOAD format %s, want %s", name,
         util_format_name(load), util_format_name(want_load));
   CHECK(comps == 4, "%s: image_store has %u components after tgsi_to_nir, want 4",
         name, comps);
   CHECK(comps_shrunk == want_comps,
         "%s: image_store has %u components after nir_opt_shrink_stores, want %u",
         name, comps_shrunk, want_comps);
   /* NONE 的数据类型是 float，整数 UAV 也一样。Valhall 的图像写入用 AUTO
    * 寄存器格式，按描述符转换，不看这个类型（bifrost_compile.c 的
    * bi_emit_image_store）。 */
   CHECK(src_type == nir_type_float32, "%s: image_store src_type 0x%x, want float32",
         name, src_type);

   run_chain(name, code, &r);
   CHECK(r.pan_done && r.pan_ok && r.pan.bytes > 0,
         "%s: panfrost compile failed (bytes=%u)", name, r.pan.bytes);
   fprintf(stdout, "%s: dcl=%s store=%s load=%s comps=%u shrunk=%u pan=%s bytes=%u\n",
           name, util_format_name(decl), util_format_name(store),
           load == PIPE_FORMAT_COUNT ? "-" : util_format_name(load), comps,
           comps_shrunk, r.pan_ok ? "ok" : "FAIL", r.pan.bytes);
}

/* -------------------------------------------------------------------------
 * 裁剪与剔除距离：真实字节码的整链判据。
 *
 * vprt7_p49_vs / vprt7_p49_gs：开发板上 opt_culldist 落盘的字节码
 *（顶点 548 字节、几何 748 字节），
 * 1 个 SV_ClipDistance + 2 个 SV_CullDistance。NUM_CULLDIST_ENABLED 由
 * tgsi_to_nir 接受，不回 "unsupported TGSI property"。
 * vprt7_ps_clipread / vprt7_ps_clipread1：fxc 按探针 opt_clip_psread 的 HLSL
 *（fl11probe_opt.h 的 OPT_HLSL_CLIPREAD）编出，psread1 只读第二个裁剪寄存器，
 * 输入签名仍是上游接口的两条 CLIPDST 条目（v2.xyzw、v3.xy）。
 * ------------------------------------------------------------------------- */

static const unsigned vprt7_p49_vs[] = {
   0x00010050, 0x00000089, 0x0100086a, 0x04000060, 0x00101012, 0x00000000,
   0x00000006, 0x04000060, 0x00101012, 0x00000001, 0x00000008, 0x04000067,
   0x001020f2, 0x00000000, 0x00000001, 0x03000065, 0x001020f2, 0x00000001,
   0x03000065, 0x001020f2, 0x00000002, 0x04000067, 0x00102012, 0x00000003,
   0x00000002, 0x04000067, 0x00102062, 0x00000003, 0x00000003, 0x02000068,
   0x00000002, 0x08000036, 0x001020c2, 0x00000000, 0x00004002, 0x00000000,
   0x00000000, 0x00000000, 0x3f800000, 0x0a000020, 0x001000f2, 0x00000000,
   0x00101006, 0x00000000, 0x00004002, 0x00000002, 0x00000001, 0x00000001,
   0x00000002, 0x0f000037, 0x001000f2, 0x00000001, 0x00100e46, 0x00000000,
   0x00004002, 0x40400000, 0x40400000, 0x3f800000, 0x3f800000, 0x00004002,
   0xbf800000, 0xbf800000, 0xc0400000, 0xc0400000, 0x09000037, 0x00102012,
   0x00000003, 0x0010002a, 0x00000000, 0x00004001, 0x40600000, 0x00004001,
   0xbf000000, 0x05000036, 0x00102032, 0x00000000, 0x00100516, 0x00000001,
   0x0f000037, 0x001020f2, 0x00000001, 0x00101006, 0x00000001, 0x00004002,
   0x3f5cdcdd, 0x3f34b4b5, 0x3df0f0f1, 0x3f800000, 0x00004002, 0x3e808081,
   0x3f008081, 0x3f40c0c1, 0x3f800000, 0x0f000037, 0x001020f2, 0x00000002,
   0x00101006, 0x00000001, 0x00004002, 0x3d20a0a1, 0x3f66e6e7, 0x3e70f0f1,
   0x3f800000, 0x00004002, 0x3f48c8c9, 0x3e20a0a1, 0x3ec8c8c9, 0x3f800000,
   0x05000036, 0x00100022, 0x00000000, 0x0010003a, 0x00000001, 0x09000037,
   0x00100022, 0x00000001, 0x0010100a, 0x00000000, 0x00004001, 0xc0400000,
   0x00004001, 0x3f800000, 0x05000036, 0x00100042, 0x00000000, 0x00004001,
   0xbf800000, 0x09000037, 0x00102062, 0x00000003, 0x00101006, 0x00000001,
   0x00100656, 0x00000000, 0x00100656, 0x00000001, 0x0100003e,
};

static const unsigned vprt7_p49_gs[] = {
   0x00020050, 0x000000bb, 0x0100086a, 0x05000061, 0x002010f2, 0x00000003,
   0x00000000, 0x00000001, 0x0400005f, 0x00201012, 0x00000003, 0x00000001,
   0x02000068, 0x00000004, 0x0100185d, 0x0300008f, 0x00110000, 0x00000000,
   0x0100285c, 0x04000067, 0x001020f2, 0x00000000, 0x00000001, 0x03000065,
   0x001020f2, 0x00000001, 0x03000065, 0x001020f2, 0x00000002, 0x04000067,
   0x00102012, 0x00000003, 0x00000002, 0x04000067, 0x00102062, 0x00000003,
   0x00000003, 0x0200005e, 0x00000003, 0x10000037, 0x001000f2, 0x00000000,
   0x00201006, 0x00000000, 0x00000001, 0x00004002, 0x3f5cdcdd, 0x3f34b4b5,
   0x3df0f0f1, 0x3f800000, 0x00004002, 0x3e808081, 0x3f008081, 0x3f40c0c1,
   0x3f800000, 0x10000037, 0x001000f2, 0x00000001, 0x00201006, 0x00000000,
   0x00000001, 0x00004002, 0x3d20a0a1, 0x3f66e6e7, 0x3e70f0f1, 0x3f800000,
   0x00004002, 0x3f48c8c9, 0x3e20a0a1, 0x3ec8c8c9, 0x3f800000, 0x05000036,
   0x00100082, 0x00000002, 0x00004001, 0xbf800000, 0x05000036, 0x00100012,
   0x00000003, 0x00004001, 0x00000000, 0x01000030, 0x07000050, 0x00100022,
   0x00000003, 0x0010000a, 0x00000003, 0x00004001, 0x00000003, 0x03040003,
   0x0010001a, 0x00000003, 0x09000000, 0x00100022, 0x00000003, 0x00004001,
   0x3f000000, 0x00a0100a, 0x0010000a, 0x00000003, 0x00000000, 0x09000037,
   0x00100012, 0x00000002, 0x0010000a, 0x00000003, 0x00004001, 0xc0400000,
   0x00004001, 0x3f800000, 0x0a000020, 0x001000c2, 0x00000003, 0x00100006,
   0x00000003, 0x00004002, 0x00000000, 0x00000000, 0x00000001, 0x00000002,
   0x0f000037, 0x00100062, 0x00000002, 0x00100ba6, 0x00000003, 0x00004002,
   0x00000000, 0x3f800000, 0x3f800000, 0x00000000, 0x00004002, 0x00000000,
   0xc0400000, 0xc0400000, 0x00000000, 0x0a000037, 0x00100032, 0x00000002,
   0x00201006, 0x00000000, 0x00000001, 0x00100ae6, 0x00000002, 0x00100046,
   0x00000002, 0x07000036, 0x001020f2, 0x00000000, 0x00a01e46, 0x0010000a,
   0x00000003, 0x00000000, 0x05000036, 0x001020f2, 0x00000001, 0x00100e46,
   0x00000000, 0x05000036, 0x001020f2, 0x00000002, 0x00100e46, 0x00000001,
   0x05000036, 0x00102012, 0x00000003, 0x0010001a, 0x00000003, 0x05000036,
   0x00102062, 0x00000003, 0x00100106, 0x00000002, 0x03000075, 0x00110000,
   0x00000000, 0x0700001e, 0x00100012, 0x00000003, 0x0010000a, 0x00000003,
   0x00004001, 0x00000001, 0x01000016, 0x03000076, 0x00110000, 0x00000000,
   0x0100003e,
};

static const unsigned vprt7_ps_clipread[] = {
   0x00000050, 0x00000026, 0x0100086a, 0x03001062, 0x00101012, 0x00000001,
   0x04001064, 0x00101042, 0x00000002, 0x00000002, 0x04001064, 0x00101012,
   0x00000003, 0x00000002, 0x03000065, 0x001020f2, 0x00000000, 0x05000036,
   0x00102012, 0x00000000, 0x0010100a, 0x00000001, 0x05000036, 0x00102022,
   0x00000000, 0x0010100a, 0x00000003, 0x05000036, 0x00102042, 0x00000000,
   0x0010102a, 0x00000002, 0x05000036, 0x00102082, 0x00000000, 0x00004001,
   0x3f800000, 0x0100003e,
};

static const unsigned vprt7_ps_clipread1[] = {
   0x00000050, 0x00000018, 0x0100086a, 0x04001064, 0x00101032, 0x00000003,
   0x00000002, 0x03000065, 0x001020f2, 0x00000000, 0x05000036, 0x00102032,
   0x00000000, 0x00101046, 0x00000003, 0x08000036, 0x001020c2, 0x00000000,
   0x00004002, 0x00000000, 0x00000000, 0x3ef0f0f1, 0x3f800000, 0x0100003e,
};

/* gs_clipread_full / gs_clipread_hole：fxc（gs_5_0）按探针 opt_clip_gs_read 的 HLSL
 *（fl11probe_opt.h 的 OPT_HLSL_GS_CLIPREAD）编出的几何着色器，上游是 opt_vs_clipread
 *（o2 SV_ClipDistance0、o3.xy SV_ClipDistance1）。full 的输入签名是完整上游接口，读
 * v[][3].xy 与 v[][2].z；hole 的输入签名在 v2 放 TEXCOORD7、v3.xy 是 SV_ClipDistance1，
 * 读 v[][3].xy。fxc 把两者的距离输入都写成不带名字的 dcl_input v[3][r]。
 * gs_clipread_siv：hole 的字节码把 dcl_input v[3][3].xy 换成 dcl_input_siv
 * v[3][3].xy, clip_distance（按 WDK 头 d3d10TokenizedProgramFormat.hpp 的格式，长度
 * 记号随之加 1），其余不变。 */
static const unsigned gs_clipread_full[] = {
   0x00020050, 0x0000005a, 0x0100086a, 0x05000061, 0x002010f2, 0x00000003,
   0x00000000, 0x00000001, 0x0400005f, 0x002010f2, 0x00000003, 0x00000001,
   0x0400005f, 0x002010f2, 0x00000003, 0x00000002, 0x0400005f, 0x00201032,
   0x00000003, 0x00000003, 0x02000068, 0x00000001, 0x0100185d, 0x0300008f,
   0x00110000, 0x00000000, 0x0100285c, 0x04000067, 0x001020f2, 0x00000000,
   0x00000001, 0x03000065, 0x001020f2, 0x00000001, 0x0200005e, 0x00000003,
   0x05000036, 0x00100012, 0x00000000, 0x00004001, 0x00000000, 0x01000030,
   0x07000050, 0x00100022, 0x00000000, 0x0010000a, 0x00000000, 0x00004001,
   0x00000003, 0x03040003, 0x0010001a, 0x00000000, 0x07000036, 0x001020f2,
   0x00000000, 0x00a01e46, 0x0010000a, 0x00000000, 0x00000000, 0x07000036,
   0x00102032, 0x00000001, 0x00a01046, 0x0010000a, 0x00000000, 0x00000003,
   0x07000036, 0x00102042, 0x00000001, 0x00a0102a, 0x0010000a, 0x00000000,
   0x00000002, 0x05000036, 0x00102082, 0x00000001, 0x00004001, 0x3f800000,
   0x03000075, 0x00110000, 0x00000000, 0x0700001e, 0x00100012, 0x00000000,
   0x0010000a, 0x00000000, 0x00004001, 0x00000001, 0x01000016, 0x0100003e,
};

static const unsigned gs_clipread_hole[] = {
   0x00020050, 0x00000056, 0x0100086a, 0x05000061, 0x002010f2, 0x00000003,
   0x00000000, 0x00000001, 0x0400005f, 0x002010f2, 0x00000003, 0x00000001,
   0x0400005f, 0x002010f2, 0x00000003, 0x00000002, 0x0400005f, 0x00201032,
   0x00000003, 0x00000003, 0x02000068, 0x00000001, 0x0100185d, 0x0300008f,
   0x00110000, 0x00000000, 0x0100285c, 0x04000067, 0x001020f2, 0x00000000,
   0x00000001, 0x03000065, 0x001020f2, 0x00000001, 0x0200005e, 0x00000003,
   0x05000036, 0x00100012, 0x00000000, 0x00004001, 0x00000000, 0x01000030,
   0x07000050, 0x00100022, 0x00000000, 0x0010000a, 0x00000000, 0x00004001,
   0x00000003, 0x03040003, 0x0010001a, 0x00000000, 0x07000036, 0x001020f2,
   0x00000000, 0x00a01e46, 0x0010000a, 0x00000000, 0x00000000, 0x07000036,
   0x00102032, 0x00000001, 0x00a01046, 0x0010000a, 0x00000000, 0x00000003,
   0x08000036, 0x001020c2, 0x00000001, 0x00004002, 0x00000000, 0x00000000,
   0x3ef0f0f1, 0x3f800000, 0x03000075, 0x00110000, 0x00000000, 0x0700001e,
   0x00100012, 0x00000000, 0x0010000a, 0x00000000, 0x00004001, 0x00000001,
   0x01000016, 0x0100003e,
};

static const unsigned gs_clipread_siv[] = {
   0x00020050, 0x00000057, 0x0100086a, 0x05000061, 0x002010f2, 0x00000003,
   0x00000000, 0x00000001, 0x0400005f, 0x002010f2, 0x00000003, 0x00000001,
   0x0400005f, 0x002010f2, 0x00000003, 0x00000002, 0x05000061, 0x00201032,
   0x00000003, 0x00000003, 0x00000002, 0x02000068, 0x00000001, 0x0100185d,
   0x0300008f, 0x00110000, 0x00000000, 0x0100285c, 0x04000067, 0x001020f2,
   0x00000000, 0x00000001, 0x03000065, 0x001020f2, 0x00000001, 0x0200005e,
   0x00000003, 0x05000036, 0x00100012, 0x00000000, 0x00004001, 0x00000000,
   0x01000030, 0x07000050, 0x00100022, 0x00000000, 0x0010000a, 0x00000000,
   0x00004001, 0x00000003, 0x03040003, 0x0010001a, 0x00000000, 0x07000036,
   0x001020f2, 0x00000000, 0x00a01e46, 0x0010000a, 0x00000000, 0x00000000,
   0x07000036, 0x00102032, 0x00000001, 0x00a01046, 0x0010000a, 0x00000000,
   0x00000003, 0x08000036, 0x001020c2, 0x00000001, 0x00004002, 0x00000000,
   0x00000000, 0x3ef0f0f1, 0x3f800000, 0x03000075, 0x00110000, 0x00000000,
   0x0700001e, 0x00100012, 0x00000000, 0x0010000a, 0x00000000, 0x00004001,
   0x00000001, 0x01000016, 0x0100003e,
};

/* ureg 的立即数只有 4096 个 vec4，超出时它改用内部的静态错误令牌。翻译在取令牌
 * 之前查询（ureg_has_error），回错写原因，不把静态数组当成令牌交给建入口
 *（建入口随后会 FREE 它）。两种形状：
 *   - 立即数常量缓冲本身 4097 个 vec4：块声明之前回错，写块的大小；
 *   - 立即数常量缓冲 4096 个 vec4 加一个字面量：ureg 在字面量上越界。
 * 形状按 WDK 头的格式手写（fxc 编不出超过上限的着色器）。 */
static void
test_ureg_overflow(void)
{
   static const struct {
      unsigned icb_vec4s;
      const char *reason;
   } cases[] = {
      {4097, "immediate constant buffer of 16388 dwords"},
      {4096, "the TGSI builder ran out of room"},
   };

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      const unsigned dwords = cases[c].icb_vec4s * 4;
      const unsigned total = 2 + 2 + dwords + 3 + 8 + 1;
      unsigned *code = calloc(total, sizeof(unsigned));
      const struct tgsi_token *tokens;
      const char *reason;
      unsigned n = 0;

      if (!code) {
         CHECK(false, "ureg overflow %u: no memory for the test program",
               cases[c].icb_vec4s);
         continue;
      }
      code[n++] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
         D3D10_SB_VERTEX_SHADER, 4, 0);
      code[n++] = total;
      code[n++] = ENCODE_D3D10_SB_CUSTOMDATA_CLASS(
         D3D10_SB_CUSTOMDATA_DCL_IMMEDIATE_CONSTANT_BUFFER);
      code[n++] = 2 + dwords;
      n += dwords;
      /* dcl_output o0.xyzw；mov o0, l(1, 2, 3, 4)；ret */
      code[n++] = 0x03000065;
      code[n++] = 0x001020f2;
      code[n++] = 0;
      code[n++] = 0x08000036;
      code[n++] = 0x001020f2;
      code[n++] = 0;
      code[n++] = 0x00004002;
      code[n++] = fbits(1.0f);
      code[n++] = fbits(2.0f);
      code[n++] = fbits(3.0f);
      code[n++] = fbits(4.0f);
      code[n++] = 0x0100003e;

      tokens = Shader_tgsi_translate(code, NULL);
      reason = dx10_shader_fatal_reason();
      CHECK(!tokens && reason && strstr(reason, cases[c].reason),
            "ureg overflow with a %u-vec4 immediate constant buffer: tokens "
            "%p, reason \"%s\"", cases[c].icb_vec4s, (const void *)tokens,
            reason ? reason : "?");
      if (tokens)
         ureg_free_tokens(tokens);
      free(code);
   }

   fprintf(stdout, "ureg overflow: an oversized immediate constant buffer and "
                   "the immediate limit fail the shader with a reason\n");
}

/* 操作数的下标与类型由字节码决定，翻译按声明核对，不成立时整条着色器回错并写
 * 原因（发布构建里断言不生效）。手写顶点着色器，按 WDK 头的格式：
 *   - mov o0, v3：v3 没有 dcl_input；
 *   - icb 3 个 vec4，mov o0, icb[3]：下标越过块；
 *   - 没有 icb，mov o0, icb[0]；
 *   - mov o0, icb[vThreadID.x + 0]、mov o0, icb[v0.x + 0]：相对下标的寄存器
 *     类型不受理（线程编号与输入寄存器各一例）；
 *   - mov vPrim, l(0)：vPrim 作目的。 */
enum operand_reject_shape {
   REJ_UNDECLARED_INPUT,
   REJ_ICB_PAST_END,
   REJ_ICB_UNDECLARED,
   REJ_RELATIVE_TYPE,
   REJ_RELATIVE_INPUT,
   REJ_VPRIM_DST,
};

static void
gen_operand_reject_prog(struct prog *p, enum operand_reject_shape shape)
{
   p_begin(p, D3D10_SB_VERTEX_SHADER);
   if (shape == REJ_ICB_PAST_END || shape == REJ_RELATIVE_TYPE ||
       shape == REJ_RELATIVE_INPUT) {
      put(p, ENCODE_D3D10_SB_CUSTOMDATA_CLASS(D3D10_SB_CUSTOMDATA_DCL_IMMEDIATE_CONSTANT_BUFFER));
      put(p, 2 + 12);
      for (unsigned i = 0; i < 12; i++)
         put(p, fbits(i + 1));
   }
   if (shape == REJ_RELATIVE_INPUT) {
      struct ix ix = IMM(0);

      i_begin(p, OPC(DCL_INPUT));
      put_operand(p, MASK(M_ALL), D3D10_SB_OPERAND_TYPE_INPUT, 1, &ix);
      i_end(p);
   }
   dcl_output(p, 0, true);

   switch (shape) {
   case REJ_UNDECLARED_INPUT:
      i_begin(p, OPC(MOV));
      op_o(p, MASK(M_ALL), 0);
      op_v(p, XYZW, IMM(3));
      i_end(p);
      break;
   case REJ_ICB_PAST_END:
      i_begin(p, OPC(MOV));
      op_o(p, MASK(M_ALL), 0);
      op_icb(p, XYZW, IMM(3));
      i_end(p);
      break;
   case REJ_ICB_UNDECLARED:
      i_begin(p, OPC(MOV));
      op_o(p, MASK(M_ALL), 0);
      op_icb(p, XYZW, IMM(0));
      i_end(p);
      break;
   case REJ_RELATIVE_TYPE:
      /* 相对下标的寄存器写成 vThreadID（类型 32，1 维下标 0）。 */
      i_begin(p, OPC(MOV));
      op_o(p, MASK(M_ALL), 0);
      put(p, XYZW | ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE_CONSTANT_BUFFER) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE));
      put(p, 0);
      put(p, SEL1(D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_TYPE(D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
      put(p, 0);
      i_end(p);
      break;
   case REJ_RELATIVE_INPUT:
      /* 相对下标的寄存器写成已声明的 v0（类型 1，1 维下标 0）。 */
      i_begin(p, OPC(MOV));
      op_o(p, MASK(M_ALL), 0);
      put(p, XYZW | ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE_CONSTANT_BUFFER) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE));
      put(p, 0);
      put(p, SEL1(D3D10_SB_4_COMPONENT_X) |
             ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_INPUT) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
             ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
      put(p, 0);
      i_end(p);
      break;
   case REJ_VPRIM_DST:
      i_begin(p, OPC(MOV));
      put(p, ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_1_COMPONENT) |
             ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_INPUT_PRIMITIVEID) |
             ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D));
      op_imm1(p, 0);
      i_end(p);
      i_begin(p, OPC(MOV));
      op_o(p, MASK(M_ALL), 0);
      op_imm4(p, 0, 0, 0, fbits(1.0f));
      i_end(p);
      break;
   }
   ret(p);
   p_end(p);
}

static void
test_operand_rejects(void)
{
   static const struct {
      enum operand_reject_shape shape;
      const char *name;
      const char *reason;
   } cases[] = {
      {REJ_UNDECLARED_INPUT, "undeclared v3", "input register v3 read without dcl_input"},
      {REJ_ICB_PAST_END, "icb[3] of 3 vec4", "icb index 3 is past the 3 vec4"},
      {REJ_ICB_UNDECLARED, "icb[0] without icb", "read without an immediate constant buffer"},
      {REJ_RELATIVE_TYPE, "icb[vThreadID.x]", "relative-address operand type 32"},
      {REJ_RELATIVE_INPUT, "icb[v0.x]", "relative-address operand type 1 (register 0)"},
      {REJ_VPRIM_DST, "vPrim destination", "unsupported destination operand type 11"},
   };
   static struct prog p;

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      const struct tgsi_token *tokens;
      const char *reason;

      gen_operand_reject_prog(&p, cases[c].shape);
      tokens = Shader_tgsi_translate(p.t, NULL);
      reason = dx10_shader_fatal_reason();
      CHECK(!tokens && reason && strstr(reason, cases[c].reason),
            "operand reject %s: tokens %p, reason \"%s\", want \"%s\"",
            cases[c].name, (const void *)tokens, reason ? reason : "?",
            cases[c].reason);
      if (tokens)
         ureg_free_tokens(tokens);
   }

   fprintf(stdout, "operand rejects: undeclared inputs, icb bounds, relative "
                   "index types and vPrim as a destination fail the shader "
                   "with a reason\n");
}

/* 剔除距离排在裁剪距离之前（手写，按 WDK 头的格式；fxc 的排列见下方说明）：
 *   dcl_output_siv o0.xyzw, position
 *   dcl_output_siv o1.x, cull_distance
 *   dcl_output_siv o2.x, clip_distance
 *   mov o0, l(0, 0, 0, 1)；mov o1.x, l(-1.0)；mov o2.x, l(1.0)
 * 合并数组是 [o2.x 裁剪, o1.x 剔除]，裁剪与剔除各 1 个。 */
static const unsigned clipcull_vs_cull_low[] = {
   0x00010050, 0x00000021,
   0x04000067, 0x001020f2, 0x00000000, 0x00000001,
   0x04000067, 0x00102012, 0x00000001, 0x00000003,
   0x04000067, 0x00102012, 0x00000002, 0x00000002,
   0x08000036, 0x001020f2, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
   0x00000000, 0x3f800000,
   0x05000036, 0x00102012, 0x00000001, 0x00004001, 0xbf800000,
   0x05000036, 0x00102012, 0x00000002, 0x00004001, 0x3f800000,
   0x0100003e,
};

/* 同一寄存器里剔除在 .x、裁剪在 .y：dcl_output_siv o1.x, cull_distance；
 * dcl_output_siv o1.y, clip_distance。合并数组是 [o1.y, o1.x]。 */
static const unsigned clipcull_vs_same_reg[] = {
   0x00010050, 0x00000021,
   0x04000067, 0x001020f2, 0x00000000, 0x00000001,
   0x04000067, 0x00102012, 0x00000001, 0x00000003,
   0x04000067, 0x00102022, 0x00000001, 0x00000002,
   0x08000036, 0x001020f2, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
   0x00000000, 0x3f800000,
   0x05000036, 0x00102012, 0x00000001, 0x00004001, 0xbf800000,
   0x05000036, 0x00102022, 0x00000001, 0x00004001, 0x3f800000,
   0x0100003e,
};

/* 像素着色器读上一段的两个距离：dcl_input_ps_siv linear v1.x, cull_distance；
 * dcl_input_ps_siv linear v2.x, clip_distance；o0.x = v2.x、o0.y = v1.x。
 * 签名同上（v1.x 剔除、v2.x 裁剪）。像素着色器按寄存器号读上一段另写的
 * GENERIC[1]、GENERIC[2]。 */
static const unsigned clipcull_ps_cull_low[] = {
   0x00000050, 0x00000020,
   0x04001064, 0x00101012, 0x00000001, 0x00000003,
   0x04001064, 0x00101012, 0x00000002, 0x00000002,
   0x03000065, 0x001020f2, 0x00000000,
   0x05000036, 0x00102012, 0x00000000, 0x0010100a, 0x00000002,
   0x05000036, 0x00102022, 0x00000000, 0x0010100a, 0x00000001,
   0x08000036, 0x001020c2, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
   0x00000000, 0x3f800000,
   0x0100003e,
};

/* 裁剪与剔除距离的合并编号按（寄存器号，分量）先排裁剪、再排剔除，与它们
 * 在寄存器里的先后无关：两个个数在剔除排在前面时仍正确，像素着色器按签名读
 * 到同一个合并数组里的位置。 */
static void
test_clip_cull_order(void)
{
   static D3D10DDIARG_SIGNATURE_ENTRY entries[2];
   static D3D10DDIARG_STAGE_IO_SIGNATURES sig;
   static const struct {
      const char *name;
      const unsigned *code;
   } vs_cases[] = {
      {"clipcull_vs_cull_low", clipcull_vs_cull_low},
      {"clipcull_vs_same_reg", clipcull_vs_same_reg},
   };
   struct chain_result r;

   for (unsigned i = 0; i < ARRAY_SIZE(vs_cases); i++) {
      run_chain(vs_cases[i].name, vs_cases[i].code, &r);
      CHECK(!r.xlate_failed && r.nir_done,
            "%s: translation failed (%s)", vs_cases[i].name,
            r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir.clip_distance_count == 1 && r.nir.cull_distance_count == 1,
            "%s: clip/cull counts %u/%u, want 1/1", vs_cases[i].name,
            r.nir.clip_distance_count, r.nir.cull_distance_count);
      CHECK(r.pan_done && r.pan_ok, "%s: panfrost compile failed",
            vs_cases[i].name);
   }

   entries[0].SystemValue = D3D10_SB_NAME_CULL_DISTANCE;
   entries[0].Register = 1;
   entries[0].Mask = 0x1;
   entries[1].SystemValue = D3D10_SB_NAME_CLIP_DISTANCE;
   entries[1].Register = 2;
   entries[1].Mask = 0x1;
   sig.pInputSignature = entries;
   sig.NumInputSignatureEntries = 2;
   sig.pOutputSignature = NULL;
   sig.NumOutputSignatureEntries = 0;

   g_ps_signatures = &sig;
   run_chain("clipcull_ps_cull_low", clipcull_ps_cull_low, &r);
   g_ps_signatures = NULL;
   CHECK(!r.xlate_failed && r.nir_done,
         "clipcull_ps_cull_low: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   /* 像素着色器按寄存器号读上游另写的 GENERIC[1]、GENERIC[2]，不读 CLIPDIST。 */
   CHECK(r.nir.clip_input_mask == 0 &&
         (r.nir.generic_input_mask & 0x6) == 0x6,
         "clipcull_ps_cull_low: clip input mask 0x%x, generic input mask 0x%x, "
         "want 0 and GENERIC[1], GENERIC[2] (read by register)",
         r.nir.clip_input_mask, r.nir.generic_input_mask);
   CHECK(r.pan_done && r.pan_ok, "clipcull_ps_cull_low: panfrost compile failed");

   fprintf(stdout, "clip/cull order: a cull distance before a clip distance "
                   "keeps 1 clip + 1 cull; the pixel shader reads both by "
                   "register from GENERIC[1] and GENERIC[2]\n");
}

/* 几何着色器读裁剪距离按寄存器号对接（功能规范 4.4.3.2 节），与像素着色器同一规则：
 * v[][r] 读上游 o<r> 另写的 GENERIC[r]，不按几何着色器自己的签名求 CLIPDIST 的合并
 * 编号。探针 opt_clip_gs_read 在 WARP 上核过三种接口：full 读到 (200,220,120)，hole
 * 读到上游 o3 的 (200,220)。三份字节码都带 DDI 输入签名翻译，判据是输入里没有
 * CLIP_DIST、读的寄存器落在 GENERIC[r]，几何着色器整条链正常编过。 */
static void
test_gs_clip_input_by_register(void)
{
   static D3D10DDIARG_SIGNATURE_ENTRY full_in[4], hole_in[4], out[2];
   static D3D10DDIARG_STAGE_IO_SIGNATURES full_sig, hole_sig;
   static const struct {
      const char *name;
      const unsigned *code;
      bool full;
      uint32_t generic_want;
   } cases[] = {
      {"gs_clipread_full", gs_clipread_full, true, 0xc},
      {"gs_clipread_hole", gs_clipread_hole, false, 0x8},
      {"gs_clipread_siv", gs_clipread_siv, false, 0x8},
   };
   struct chain_result r;

   /* full：v0 SV_Position、v1 COLOR0、v2.xyzw SV_ClipDistance0、v3.xy SV_ClipDistance1。 */
   full_in[0].SystemValue = D3D10_SB_NAME_POSITION;
   full_in[0].Register = 0;
   full_in[0].Mask = 0xf;
   full_in[1].SystemValue = D3D10_SB_NAME_UNDEFINED;
   full_in[1].Register = 1;
   full_in[1].Mask = 0xf;
   full_in[2].SystemValue = D3D10_SB_NAME_CLIP_DISTANCE;
   full_in[2].Register = 2;
   full_in[2].Mask = 0xf;
   full_in[3].SystemValue = D3D10_SB_NAME_CLIP_DISTANCE;
   full_in[3].Register = 3;
   full_in[3].Mask = 0x3;
   /* hole：v2 是普通输入 TEXCOORD7，签名里没有 SV_ClipDistance0。 */
   hole_in[0] = full_in[0];
   hole_in[1] = full_in[1];
   hole_in[2].SystemValue = D3D10_SB_NAME_UNDEFINED;
   hole_in[2].Register = 2;
   hole_in[2].Mask = 0xf;
   hole_in[3] = full_in[3];
   out[0].SystemValue = D3D10_SB_NAME_POSITION;
   out[0].Register = 0;
   out[0].Mask = 0xf;
   out[1].SystemValue = D3D10_SB_NAME_UNDEFINED;
   out[1].Register = 1;
   out[1].Mask = 0xf;
   full_sig.pInputSignature = full_in;
   full_sig.NumInputSignatureEntries = 4;
   full_sig.pOutputSignature = out;
   full_sig.NumOutputSignatureEntries = 2;
   hole_sig = full_sig;
   hole_sig.pInputSignature = hole_in;

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      g_ps_signatures = cases[i].full ? &full_sig : &hole_sig;
      run_chain(cases[i].name, cases[i].code, &r);
      g_ps_signatures = NULL;
      CHECK(!r.xlate_failed && r.nir_done, "%s: translation failed (%s)",
            cases[i].name, r.fail_reason ? r.fail_reason : "?");
      CHECK(r.nir.clip_input_mask == 0 &&
            (r.nir.generic_input_mask & cases[i].generic_want) ==
               cases[i].generic_want,
            "%s: clip input mask 0x%x, generic input mask 0x%x, want 0 and "
            "GENERIC bits 0x%x (read by register)", cases[i].name,
            r.nir.clip_input_mask, r.nir.generic_input_mask,
            cases[i].generic_want);
      CHECK(r.gs_done && r.gs.ok && r.gsp.ok,
            "%s: geometry shader pipeline failed", cases[i].name);
   }

   fprintf(stdout, "gs clip input: the geometry shader reads clip distances "
                   "from the upstream GENERIC[r] mirror by register, with and "
                   "without dcl_input_siv\n");
}

/* 流输出按 D3D 寄存器与分量取值（D3D11 功能规范的流输出声明）。CLIPDIST 按合并
 * 编号跨寄存器压紧，分量不对应 D3D 寄存器的分量，所以距离寄存器在输出映射表里
 * 指向另写份 GENERIC[r]（保持 D3D 布局）。两种布局：
 *   - clipcull_vs_cull_low：o1.x 剔除、o2.x 裁剪，合并数组是 [o2.x, o1.x]；
 *   - clipcull_vs_same_reg：o1.x 剔除、o1.y 裁剪，合并数组是 [o1.y, o1.x]。
 * 每个距离分量各流出一个元素，xfb_info 落到 VAR0 + r 的同一分量。 */
static void
test_clip_cull_stream_output(void)
{
   static const struct {
      const char *name;
      const unsigned *code;
      unsigned regs[2];
      unsigned comps[2];
   } cases[] = {
      {"clipcull_vs_cull_low", clipcull_vs_cull_low, {1, 2}, {0, 0}},
      {"clipcull_vs_same_reg", clipcull_vs_same_reg, {1, 1}, {0, 1}},
   };

   for (unsigned k = 0; k < ARRAY_SIZE(cases); k++) {
      unsigned mapping[PIPE_MAX_SHADER_OUTPUTS];
      struct pipe_stream_output_info so;
      struct tgsi_shader_info scan;

      memset(mapping, 0xff, sizeof mapping);
      const struct tgsi_token *tokens = Shader_tgsi_translate(cases[k].code, mapping);
      CHECK(tokens != NULL, "%s so: translate failed (%s)", cases[k].name,
            dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
      if (!tokens)
         continue;

      tgsi_scan_shader(tokens, &scan);
      memset(&so, 0, sizeof so);
      so.num_outputs = 2;
      so.stride[0] = 2;
      for (unsigned e = 0; e < 2; e++) {
         const unsigned reg = cases[k].regs[e], comp = cases[k].comps[e];
         const int o = tgsi_output_of(tokens, mapping, reg);

         CHECK(o >= 0 && scan.output_semantic_name[o] == TGSI_SEMANTIC_GENERIC &&
                  scan.output_semantic_index[o] == reg &&
                  (scan.output_usagemask[o] & (1u << comp)),
               "%s so: register %u maps to TGSI output %d (semantic %d index %d "
               "usage 0x%x), want GENERIC[%u] with component %u",
               cases[k].name, reg, o, o >= 0 ? scan.output_semantic_name[o] : -1,
               o >= 0 ? scan.output_semantic_index[o] : -1,
               o >= 0 ? scan.output_usagemask[o] : 0, reg, comp);
         so.output[e].register_index = o >= 0 ? (unsigned)o : 0;
         so.output[e].start_component = comp;
         so.output[e].num_components = 1;
         so.output[e].dst_offset = e;
      }

      nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
      CHECK(nir != NULL, "%s so: tgsi_to_nir failed", cases[k].name);
      if (nir) {
         const bool ok = panfrost_nir_xfb_from_stream_output(nir, &so);

         CHECK(ok && nir->xfb_info && nir->xfb_info->output_count == 2,
               "%s so: stream output declaration not converted", cases[k].name);
         for (unsigned e = 0; ok && nir->xfb_info && e < nir->xfb_info->output_count &&
                              e < 2; e++) {
            const nir_xfb_output_info *x = &nir->xfb_info->outputs[e];

            CHECK(x->location == VARYING_SLOT_VAR0 + cases[k].regs[e] &&
                     x->component_mask == (1u << cases[k].comps[e]) &&
                     x->offset == 4 * e,
                  "%s so: element %u at location %u mask 0x%x offset %u, want "
                  "VAR%u mask 0x%x offset %u", cases[k].name, e, x->location,
                  x->component_mask, x->offset, cases[k].regs[e],
                  1u << cases[k].comps[e], 4 * e);
         }
         ralloc_free(nir);
      }
      FREE((void *)tokens);
   }

   fprintf(stdout, "clip/cull stream output: distance registers stream out of "
                   "their GENERIC[r] mirror in the D3D register layout\n");
}

/* opt_clip_psread 与 opt_clip_psread1 的 DDI 输入签名：上游接口两条 CLIPDST
 * 条目（v2.xyzw 的 SV_ClipDistance0、v3.xy 的 SV_ClipDistance1，见
 * fl11probe_opt.h 的 OPT_HLSL_CLIPREAD），psread1 的字节码只声明 v3。 */
/* 阶段之间按寄存器号对接（D3D11 功能规范 4.4.3）：顶点与几何着色器里带系统值的
 * 输出寄存器另写一份到 GENERIC[r]，info.register_mirrors 置位 r。第 49 包的两份
 * 字节码（开发板实测）：o0 是 SV_Position，o3.x 是 SV_ClipDistance、o3.yz 是
 * SV_CullDistance，o1、o2 是普通输出，所以另写 GENERIC[0] 与 GENERIC[3]，表是
 * 0x9。流输出按寄存器号找输出（Shader.cpp 的 ShaderLookupOutput）时，寄存器 0 仍
 * 对到 POSITION 那一个输出，不对到另写份。像素着色器的输出不另写。
 * mirror_clip_o0_pos_o1：开发板判据的布局，o0 是 SV_ClipDistance、o1 是
 * SV_Position（fxc 10.1 /T vs_5_0 编出，HLSL 见下面数组的注释），两个寄存器都
 * 另写，表是 0x3，两份另写份的分量掩码都是 xyzw，寄存器 1 对到 POSITION。 */
/* struct O { float4 c : SV_ClipDistance0; float4 p : SV_Position; };
 * O main(float4 a : A) { O o; o.c = a; o.p = a.yzwx; return o; } */
static const unsigned mirror_clip_o0_pos_o1_vs[] = {
   0x00010050, 0x00000019, 0x0100086a, 0x0300005f, 0x001010f2, 0x00000000,
   0x04000067, 0x001020f2, 0x00000000, 0x00000002, 0x04000067, 0x001020f2,
   0x00000001, 0x00000001, 0x05000036, 0x001020f2, 0x00000000, 0x00101e46,
   0x00000000, 0x05000036, 0x001020f2, 0x00000001, 0x00101396, 0x00000000,
   0x0100003e,
};

static void
test_register_mirrors(void)
{
   static const struct {
      const char *name;
      const unsigned *code;
      uint32_t want;
      /* 写 SV_Position 的寄存器；want 为 0 时不核 */
      unsigned pos_reg;
   } cases[] = {
      {"vprt7_p49_vs", vprt7_p49_vs, 0x9, 0},
      {"vprt7_p49_gs", vprt7_p49_gs, 0x9, 0},
      {"vprt7_ps_clipread", vprt7_ps_clipread, 0x0, 0},
      {"mirror_clip_o0_pos_o1", mirror_clip_o0_pos_o1_vs, 0x3, 1},
   };

   for (unsigned k = 0; k < ARRAY_SIZE(cases); k++) {
      unsigned mapping[PIPE_MAX_SHADER_OUTPUTS];
      struct Shader_tgsi_info info;

      memset(mapping, 0xff, sizeof mapping);
      const struct tgsi_token *tokens =
         Shader_tgsi_translate_info(cases[k].code, mapping, &info);
      CHECK(tokens != NULL, "%s: translate failed", cases[k].name);
      if (!tokens)
         continue;

      CHECK(info.register_mirrors == cases[k].want,
            "%s: register mirrors 0x%x, want 0x%x", cases[k].name,
            info.register_mirrors, cases[k].want);

      struct tgsi_shader_info scan;
      tgsi_scan_shader(tokens, &scan);
      uint32_t generic = 0;
      unsigned generic_mask[32] = {0};
      int pos_out = -1;
      for (unsigned j = 0; j < scan.num_outputs; j++) {
         if (scan.output_semantic_name[j] == TGSI_SEMANTIC_GENERIC &&
             scan.output_semantic_index[j] < 32) {
            generic |= 1u << scan.output_semantic_index[j];
            generic_mask[scan.output_semantic_index[j]] |=
               scan.output_usagemask[j];
         }
         if (scan.output_semantic_name[j] == TGSI_SEMANTIC_POSITION)
            pos_out = (int)j;
      }
      if (cases[k].want) {
         const unsigned r = cases[k].pos_reg;

         CHECK((generic & cases[k].want) == cases[k].want,
               "%s: GENERIC outputs 0x%x miss the mirrors 0x%x", cases[k].name,
               generic, cases[k].want);
         CHECK(pos_out >= 0 && tgsi_output_of(tokens, mapping, r) == pos_out,
               "%s: register %u maps to TGSI output %d, want the POSITION "
               "output %d", cases[k].name, r, tgsi_output_of(tokens, mapping, r),
               pos_out);
      }
      if (cases[k].code == mirror_clip_o0_pos_o1_vs) {
         CHECK(generic_mask[0] == TGSI_WRITEMASK_XYZW &&
                  generic_mask[1] == TGSI_WRITEMASK_XYZW,
               "%s: mirror write masks GENERIC[0] 0x%x GENERIC[1] 0x%x, want "
               "0xf 0xf (the full clip distance and position registers)",
               cases[k].name, generic_mask[0], generic_mask[1]);
      }
      FREE((void *)tokens);
   }
}

/* 另写份在 panfrost 编译一层的去留（pan_shader.c 的 panfrost_shader_compile 对
 * 顶点着色器的做法，单测基座 compile_panfrost_variant_ex 照它编）：光栅化变体按
 * key.vs.mirror_strip 删片段着色器不读的另写份，软件变体（几何着色器与外壳之前
 * 两种键编的是同一份 NIR，都不走 IDVS）全留。输入是开发板判据的布局
 * mirror_clip_o0_pos_o1（另写 GENERIC[0] 与 GENERIC[1]）；像素着色器只读 v0 时
 * 驱动算出的 mirror_strip 是 0x2（删寄存器 1 的另写份）。 */
static void
test_register_mirror_strip(void)
{
   static const struct {
      uint32_t strip;
      bool raster_var1;
   } cases[] = {
      {0x2, false}, /* 像素着色器只读 v0 */
      {0x0, true},  /* 像素着色器两个都读 */
   };

   for (unsigned k = 0; k < ARRAY_SIZE(cases); k++) {
      struct chain_result r;
      const uint64_t var0 = BITFIELD64_BIT(VARYING_SLOT_VAR0);
      const uint64_t var1 = BITFIELD64_BIT(VARYING_SLOT_VAR1);

      g_vs_mirror_strip = cases[k].strip;
      run_chain("mirror_clip_o0_pos_o1_strip", mirror_clip_o0_pos_o1_vs, &r);
      g_vs_mirror_strip = 0;

      CHECK(r.pan_done && r.pan_ok && r.vs_sw_done && r.vs_sw_ok,
            "mirror strip 0x%x: compile failed (raster %d/%d, software %d/%d)",
            cases[k].strip, r.pan_done, r.pan_ok, r.vs_sw_done, r.vs_sw_ok);
      CHECK((r.pan.vs_outputs_written & var0) &&
               !!(r.pan.vs_outputs_written & var1) == cases[k].raster_var1,
            "mirror strip 0x%x: rasterized variant outputs 0x%" PRIx64
            ", want VAR0 kept and VAR1 %s",
            cases[k].strip, r.pan.vs_outputs_written,
            cases[k].raster_var1 ? "kept" : "removed");
      CHECK((r.vs_sw.vs_outputs_written & (var0 | var1)) == (var0 | var1),
            "mirror strip 0x%x: software variant outputs 0x%" PRIx64
            ", want VAR0 and VAR1 kept",
            cases[k].strip, r.vs_sw.vs_outputs_written);
   }

   fprintf(stdout, "register mirror strip: the rasterized variant drops the "
                   "mirrors in mirror_strip, the software variant keeps all\n");
}

static void
test_clip_cull_distances(void)
{
   struct chain_result r;
   static D3D10DDIARG_SIGNATURE_ENTRY entries[2];
   static D3D10DDIARG_STAGE_IO_SIGNATURES sig;

   entries[0].SystemValue = D3D10_SB_NAME_CLIP_DISTANCE;
   entries[0].Register = 2;
   entries[0].Mask = 0xf;
   entries[1].SystemValue = D3D10_SB_NAME_CLIP_DISTANCE;
   entries[1].Register = 3;
   entries[1].Mask = 0x3;
   sig.pInputSignature = entries;
   sig.NumInputSignatureEntries = 2;
   sig.pOutputSignature = NULL;
   sig.NumOutputSignatureEntries = 0;

   /* 第 49 包的顶点着色器（开发板实测）：tgsi_to_nir 认剔除距离个数后整链
    * 编过；光栅化变体写 2 个剔除插值量（.xy），软件变体不写。 */
   run_chain("vprt7_p49_vs", vprt7_p49_vs, &r);
   CHECK(!r.xlate_failed && r.nir_done,
         "vprt7_p49_vs: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir.clip_distance_count == 1 && r.nir.cull_distance_count == 2,
         "vprt7_p49_vs: clip/cull counts %u/%u, want 1/2",
         r.nir.clip_distance_count, r.nir.cull_distance_count);
   CHECK(r.pan_done && r.pan_ok,
         "vprt7_p49_vs: panfrost compile failed");
   CHECK(r.pan.cull_inside_stores == 1 && r.pan.cull_inside_mask[0] == 0x3,
         "vprt7_p49_vs: %u cull inside store(s) mask 0x%x, want 1 store mask 0x3",
         r.pan.cull_inside_stores, r.pan.cull_inside_mask[0]);
   CHECK(r.vs_sw_done && r.vs_sw_ok && r.vs_sw.cull_inside_stores == 0,
         "vprt7_p49_vs: the software variant must not write cull inside (%u stores)",
         r.vs_sw.cull_inside_stores);

   /* 第 49 包的几何着色器（开发板实测）：poly 拆出的 rast 段同样写剔除
    * 插值量（.xy）。 */
   run_chain("vprt7_p49_gs", vprt7_p49_gs, &r);
   CHECK(!r.xlate_failed && r.nir_done,
         "vprt7_p49_gs: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir.clip_distance_count == 1 && r.nir.cull_distance_count == 2,
         "vprt7_p49_gs: clip/cull counts %u/%u, want 1/2",
         r.nir.clip_distance_count, r.nir.cull_distance_count);
   CHECK(r.gs_done && r.gs.ok && r.gsp.ok,
         "vprt7_p49_gs: geometry shader pipeline failed");
   CHECK(r.gsp.prog[GSP_RAST].cull_inside_stores == 1 &&
         r.gsp.prog[GSP_RAST].cull_inside_mask[0] == 0x3,
         "vprt7_p49_gs: rast program has %u cull inside store(s) mask 0x%x, "
         "want 1 store mask 0x3",
         r.gsp.prog[GSP_RAST].cull_inside_stores,
         r.gsp.prog[GSP_RAST].cull_inside_mask[0]);

   /* opt_clip_psread 的像素着色器（读两个寄存器）：打开 6 个裁剪面的变体
    * 编译不再命中 nir_lower_clip.c 的 compact 断言（进程不中止即为本条
    * 判据的一部分）。距离输入按寄存器号读上游另写的 GENERIC[2]、GENERIC[3]
    *（v1 是普通 varying），不读 CLIPDIST。 */
   g_fs_clip_plane_enable = 0x3f;
   g_ps_signatures = &sig;
   run_chain("vprt7_ps_clipread", vprt7_ps_clipread, &r);
   g_ps_signatures = NULL;
   g_fs_clip_plane_enable = 0;
   CHECK(!r.xlate_failed && r.nir_done,
         "vprt7_ps_clipread: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.pan_done && r.pan_ok,
         "vprt7_ps_clipread: clip-plane variant compile failed");
   CHECK(r.nir.clip_input_mask == 0 &&
         (r.nir.generic_input_mask & 0xe) == 0xe,
         "vprt7_ps_clipread: clip input mask 0x%x, generic input mask 0x%x, "
         "want 0 and GENERIC[1..3] (distances read by register)",
         r.nir.clip_input_mask, r.nir.generic_input_mask);

   /* opt_clip_psread1 的像素着色器（只读第二个寄存器 v3.xy）：按寄存器号读
    * GENERIC[3]，与像素着色器的签名里有没有 v2 无关（探针 opt_clip_ps_partial
    * 在 WARP 上核过这种对接）。 */
   g_ps_signatures = &sig;
   run_chain("vprt7_ps_clipread1", vprt7_ps_clipread1, &r);
   g_ps_signatures = NULL;
   CHECK(!r.xlate_failed && r.nir_done,
         "vprt7_ps_clipread1: translation failed (%s)",
         r.fail_reason ? r.fail_reason : "?");
   CHECK(r.nir.clip_input_mask == 0 && r.nir.generic_input_mask == 0x8,
         "vprt7_ps_clipread1: clip input mask 0x%x, generic input mask 0x%x, "
         "want 0 and GENERIC[3] only", r.nir.clip_input_mask,
         r.nir.generic_input_mask);
   CHECK(r.pan_done && r.pan_ok,
         "vprt7_ps_clipread1: panfrost compile failed");

   /* 同一个距离寄存器读 8 次（vprt7_ps_clipread1 的 mov o0.xy, v3.xyxx 重复
    * 8 遍）：像素着色器把距离寄存器当普通输入 GENERIC[3] 读，不拼值，TGSI 里
    * 不用临时寄存器（几何、外壳与域着色器读距离时拼值用的临时寄存器在每条
    * 指令收尾时释放）。 */
   {
      static const unsigned ps_clipread_x8[] = {
         0x00000050, 0x0000003b, 0x0100086a,
         0x04001064, 0x00101032, 0x00000003, 0x00000002,
         0x03000065, 0x001020f2, 0x00000000,
         0x05000036, 0x00102032, 0x00000000, 0x00101046, 0x00000003,
         0x05000036, 0x00102032, 0x00000000, 0x00101046, 0x00000003,
         0x05000036, 0x00102032, 0x00000000, 0x00101046, 0x00000003,
         0x05000036, 0x00102032, 0x00000000, 0x00101046, 0x00000003,
         0x05000036, 0x00102032, 0x00000000, 0x00101046, 0x00000003,
         0x05000036, 0x00102032, 0x00000000, 0x00101046, 0x00000003,
         0x05000036, 0x00102032, 0x00000000, 0x00101046, 0x00000003,
         0x05000036, 0x00102032, 0x00000000, 0x00101046, 0x00000003,
         0x08000036, 0x001020c2, 0x00000000, 0x00004002, 0x00000000,
         0x00000000, 0x3ef0f0f1, 0x3f800000, 0x0100003e,
      };
      const struct tgsi_token *tokens = Shader_tgsi_translate(ps_clipread_x8, NULL);
      struct tgsi_shader_info scan;

      CHECK(tokens != NULL, "ps_clipread_x8: translate failed (%s)",
            dx10_shader_fatal_reason() ? dx10_shader_fatal_reason() : "?");
      if (tokens) {
         tgsi_scan_shader(tokens, &scan);
         CHECK(scan.file_max[TGSI_FILE_TEMPORARY] < 0,
               "ps_clipread_x8: highest temporary %d, want none (the pixel "
               "shader reads the distance register as GENERIC[3])",
               scan.file_max[TGSI_FILE_TEMPORARY]);
         ureg_free_tokens(tokens);
      }
   }

   fprintf(stdout, "clip/cull distances: p49 vertex and geometry shaders "
                   "(board dump) and the pixel shaders (fxc) translate and "
                   "compile with clip/cull counts and register mapping intact\n");
}

static void
test_uav_typed(void)
{
   test_uav_typed_format_table();
   /* 只写的 float4：四个分量都送到图像描述符，按视图格式转换。 */
   check_uav_typed_chain("uav_tw_rgba8", uav_tw_rgba8, PIPE_FORMAT_NONE,
                         PIPE_FORMAT_COUNT, 4);
   check_uav_typed_chain("uav_tw_rgba16f", uav_tw_rgba16f, PIPE_FORMAT_NONE,
                         PIPE_FORMAT_COUNT, 4);
   /* 只写的 uint：同样四个分量，视图 R32_UINT 时描述符只写红通道。 */
   check_uav_typed_chain("uav_tw_r32u", uav_tw_r32u, PIPE_FORMAT_NONE,
                         PIPE_FORMAT_COUNT, 4);
   /* 读改写：先读后写。读带四个分量的 R32G32B32A32_SINT（纯整数、四分量），
    * tgsi_to_nir 的图像变量由第一条访问建，写入不带格式时取变量的格式；
    * 变量是四分量，nir_opt_shrink_stores 不截，写入保留四个分量，由图像描述符
    * 按视图格式转换（1 个分量的整数视图只写红通道，2 个以上分量的整数视图
    * 四个分量都写）。 */
   check_uav_typed_chain("uav_trw_r32s", uav_trw_r32s, PIPE_FORMAT_NONE,
                         PIPE_FORMAT_R32G32B32A32_SINT, 4);
}

static int
run_builtin(void)
{
   g_vs_sw = true;   /* 每个 VS 用例都另编软件变体 */

   test_array_const(D3D10_SB_VERTEX_SHADER, "vs_array_const");
   test_array_const(D3D10_SB_PIXEL_SHADER, "ps_array_const");
   test_array_const(D3D10_SB_GEOMETRY_SHADER, "gs_array_const");
   test_array_dynamic(D3D10_SB_VERTEX_SHADER, "vs_array_dynamic", 4, false);
   test_array_dynamic(D3D10_SB_PIXEL_SHADER, "ps_array_dynamic", 4, false);
   test_array_dynamic(D3D10_SB_PIXEL_SHADER, "ps_array_dynamic_big", 40, true);
   test_icb(D3D10_SB_PIXEL_SHADER, "ps_icb_const", false);
   test_icb(D3D10_SB_VERTEX_SHADER, "vs_icb_const", false);
   test_icb(D3D10_SB_PIXEL_SHADER, "ps_icb_dynamic", true);
   test_min_precision(D3D10_SB_PIXEL_SHADER, "ps_min_precision");
   test_min_precision(D3D10_SB_VERTEX_SHADER, "vs_min_precision");
   test_early_return(D3D10_SB_VERTEX_SHADER, "vs_early_return");
   test_early_return(D3D10_SB_PIXEL_SHADER, "ps_early_return");
   test_many_arrays();
   test_input_indirect(false, "vs_input_indirect_const");
   test_input_indirect(true, "vs_input_indirect_dynamic");
   test_vs_input_untyped();
   test_ps_dual_src();
   test_ps_stencil_ref();
   test_vs_viewport_layer();
   test_ds_viewport_layer();
   test_blend_reads_src1();
   test_clean_errors();
   test_vs_vid_indexable();
   test_indirect_errors();
   test_sm41();
   test_ps_primitive_id();
   test_gs();
   test_gs_errors();
   test_vs_stream_output();
   test_gs_stream_output();
   test_uavs_vs_passthrough_gs();
   test_gs_viewport_index();

   /* switch/case */
   test_switch_multi();
   test_switch_default_mid();
   test_switch_shared();
   test_switch_fallthrough();
   test_switch_nomatch();
   test_switch_nested();
   test_switch_has_loop();
   test_switch_in_loop_break();
   test_loop_switch_cont();
   test_loop_if_cont();
   test_switch_dynamic();
   test_switch_default_fallthrough();
   test_cont_values();
   test_switch_errors();

   test_uav_typed();
   test_clip_cull_distances();
   test_register_mirrors();
   test_register_mirror_strip();
   test_clip_cull_order();
   test_gs_clip_input_by_register();
   test_clip_cull_stream_output();
   test_ureg_overflow();
   test_operand_rejects();

   fprintf(stdout, "%s: %u failure(s)\n", g_failures ? "FAILED" : "PASSED", g_failures);
   return g_failures ? 1 : 0;
}

/* ------------------------------------------------------------------------ */
/* --dump-selftest：ShaderDump 的转储开关与落盘路径（手动运行；开关打开时会在 */
/* 转储目录写一个文件再删掉；meson test 不运行）                                */
/* ------------------------------------------------------------------------ */

static int
run_dump_selftest(void)
{
   static struct prog p;
   const char *dir = DX10_SHADER_DUMP_DIR;
   bool dir_existed = GetFileAttributesA(dir) != INVALID_FILE_ATTRIBUTES;
   const enum dx10_shader_dump_mode mode = dx10_shader_dump_mode();
   const char *line;
   char path[MAX_PATH] = "";

   gen_array_prog(&p, D3D10_SB_PIXEL_SHADER, false, 4);
   fprintf(stdout, "dump switch %s: mode %s\n", DX10_SHADER_DUMP_SWITCH_PATH,
           mode == DX10_SHADER_DUMP_OFF ? "off"
           : mode == DX10_SHADER_DUMP_FAILURES ? "failures" : "all");

   /* 成功路径（begin/end 之间没有失败）：只有 all 才写，其余不建目录、不写盘 */
   dx10_shader_dump_begin(p.t, "pixel");
   dx10_shader_dump_end();
   if (!dir_existed && mode != DX10_SHADER_DUMP_ALL)
      CHECK(GetFileAttributesA(dir) == INVALID_FILE_ATTRIBUTES, "dump dir created on the success path");

   /* 失败路径（abort 钩子用的那个入口） */
   dx10_shader_dump_begin(p.t, "pixel");
   line = dx10_shader_dump_abort();
   fprintf(stdout, "dump 1: %s\n", line ? line : "(null)");
   if (mode == DX10_SHADER_DUMP_OFF) {
      /* 缺省关：只写说明行，不建目录、不写盘 */
      CHECK(line && strstr(line, "stage=pixel dump=off") && !strstr(line, "path="), "dump with the switch off");
      if (!dir_existed)
         CHECK(GetFileAttributesA(dir) == INVALID_FILE_ATTRIBUTES, "dump dir created with the switch off");
   } else {
      /* 开着：第一次 created（all 模式下成功路径已写过，是 duplicate），第二次 duplicate */
      CHECK(line && strstr(line, "stage=pixel dump=") && strstr(line, "path=" DX10_SHADER_DUMP_DIR "\\"), "first dump");
      if (mode == DX10_SHADER_DUMP_FAILURES)
         CHECK(line && strstr(line, "dump=created"), "first dump should be created");
      if (line && strstr(line, "path="))
         snprintf(path, sizeof path, "%s", strstr(line, "path=") + 5);
      line = dx10_shader_dump_abort();
      fprintf(stdout, "dump 2: %s\n", line ? line : "(null)");
      CHECK(line && strstr(line, "dump=duplicate"), "second dump should be a duplicate");
   }
   dx10_shader_dump_end();
   CHECK(dx10_shader_dump_abort() == NULL, "no dump outside Create*Shader");

   if (path[0]) {
      FILE *f = fopen(path, "rb");
      long size = -1;
      if (f) {
         fseek(f, 0, SEEK_END);
         size = ftell(f);
         fclose(f);
      }
      fprintf(stdout, "dump file %s: %ld bytes (token stream %u dwords)\n", path, size, p.t[1]);
      CHECK(size == (long)(p.t[1] * 4), "dump file size");
      DeleteFileA(path);
   }
   if (!dir_existed)
      RemoveDirectoryA(dir);
   fprintf(stdout, "%s: %u failure(s)\n", g_failures ? "FAILED" : "PASSED", g_failures);
   return g_failures ? 1 : 0;
}

/* ------------------------------------------------------------------------ */
/* 文件模式（离线普查）                                                      */
/* ------------------------------------------------------------------------ */

static unsigned *
load_code(const char *path, size_t *ndw)
{
   FILE *f = fopen(path, "rb");
   unsigned char *buf;
   long size;

   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   size = ftell(f);
   fseek(f, 0, SEEK_SET);
   buf = malloc(size + 4);
   if (!buf || fread(buf, 1, size, f) != (size_t)size) {
      fclose(f);
      free(buf);
      return NULL;
   }
   fclose(f);

   if (size >= 32 && !memcmp(buf, "DXBC", 4)) {
      unsigned nchunks, i;
      memcpy(&nchunks, buf + 28, 4);
      for (i = 0; i < nchunks && 32 + 4 * i + 4 <= (unsigned)size; i++) {
         unsigned off, csize;
         memcpy(&off, buf + 32 + 4 * i, 4);
         if (off + 8 > (unsigned)size)
            break;
         memcpy(&csize, buf + off + 4, 4);
         if ((!memcmp(buf + off, "SHDR", 4) || !memcmp(buf + off, "SHEX", 4)) &&
             off + 8 + csize <= (unsigned)size) {
            unsigned *code = malloc(csize + 4);
            memcpy(code, buf + off + 8, csize);
            *ndw = csize / 4;
            free(buf);
            return code;
         }
      }
      free(buf);
      return NULL;
   }
   *ndw = size / 4;
   return (unsigned *)buf;
}

static int
run_files(int argc, char **argv, int first)
{
   int rc = 0;

   for (int i = first; i < argc; i++) {
      size_t ndw = 0;
      unsigned *code = load_code(argv[i], &ndw);
      struct chain_result r;
      unsigned type, major, minor;

      if (!code || ndw < 2 || code[1] > ndw) {
         fprintf(stdout, "RESULT %s LOAD-ERROR\n", argv[i]);
         rc = 1;
         free(code);
         continue;
      }
      fprintf(stdout, "BEGIN %s pid=%lu\n", argv[i], (unsigned long)GetCurrentProcessId());
      run_chain(argv[i], code, &r);

      /* GS 末尾加 poly 拆出的程序（形状、各程序寄存器 / 指令 / 字节）；--vs-sw 时
       * VS 末尾加软件变体。别的情况什么都不加，RESULT 行逐字节不变 */
      char extra[320] = "";
      if (r.gs_done && r.pan_done) {
         char progs[256];
         format_gs_programs(&r.gsp, progs, sizeof progs);
         snprintf(extra, sizeof extra, " poly=%s%s%s%s", panfrost_gs_shape_name(r.gsp.info.shape),
                  progs, r.gsp.bad ? " unsupported=" : "", r.gsp.bad ? r.gsp.bad : "");
      } else if (r.vs_sw_done) {
         snprintf(extra, sizeof extra, " vs_sw=%s/%ur/%ui/%uB", r.vs_sw_ok ? "ok" : "FAIL",
                  r.vs_sw.work_regs, r.vs_sw.instrs, r.vs_sw.bytes);
      }

      /* SM5 与计算阶段才加字段。SM4 的 RESULT 行必须逐字节不变，
       * 59 个 dwm 着色器的基线比对靠这一条。 */
      char sm5[96] = "";
      type = DECODE_D3D10_SB_TOKENIZED_PROGRAM_TYPE(code[0]);
      major = DECODE_D3D10_SB_TOKENIZED_PROGRAM_MAJOR_VERSION(code[0]);
      minor = DECODE_D3D10_SB_TOKENIZED_PROGRAM_MINOR_VERSION(code[0]);
      if (major >= 5)
         snprintf(sm5, sizeof sm5, " model=%u_%u", major, minor);
      if (type == D3D11_SB_COMPUTE_SHADER) {
         size_t n = strlen(sm5);
         if (r.nir_done)
            snprintf(sm5 + n, sizeof sm5 - n, " group=%ux%ux%u",
                     r.nir.workgroup_size[0], r.nir.workgroup_size[1],
                     r.nir.workgroup_size[2]);
         else
            snprintf(sm5 + n, sizeof sm5 - n, " group=-");
      }

      /* 0 字节说明程序里没有要编的指令（例如只有无标志的 sync），不是编译失败。
       * 与单测的 pan=empty 写法一致。 */
      const char *pan_state = !r.pan_done ? "skip" : r.pan_ok ? "ok" :
                              r.pan.bytes ? "FAIL" : "empty";

      fprintf(stdout, "RESULT %s stage=%s tgsi_bad=%u nir=%s pan=%s tls=%u regs=%u bytes=%u "
                      "temp_ind=%u/%u imm_ind=%u out_stores=%u/%u bin_hash=%s gs=%s%s%s\n",
              argv[i], r.stage, r.tgsi.bad_temp_ind,
              r.xlate_failed ? "xlate-fail" : r.nir_failed ? "fail" : r.nir_done ? "ok" : "skip",
              pan_state,
              r.pan.tls_size, r.pan.work_regs, r.pan.bytes,
              r.tgsi.temp_ind_reads, r.tgsi.temp_ind_writes, r.tgsi.imm_ind_reads,
              r.nir.out_stores, r.nir.out_stores_in_cf,
              r.pan.sha1[0] ? r.pan.sha1 : "-",
              !r.gs_done ? "-" : r.gs.ok ? "ok" : "FAIL",   /* GS 的通用处理 */
              extra, sm5);
      if (r.tgsi.bad_temp_ind || (r.pan_done && !r.pan_ok && r.pan.bytes) ||
          r.pan.sysvals_unknown ||
          (r.gs_done && !r.gs.ok) || (r.vs_sw_done && !r.vs_sw_ok))
         rc = 1;
      free(code);
   }
   return rc;
}

int
main(int argc, char **argv)
{
   int first = 1, rc;

   /* 不弹 WER / abort 对话框：assert 失败直接退出码 3，普查脚本据此记失败 */
   _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
   SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
   setvbuf(stdout, NULL, _IONBF, 0);

   while (first < argc && argv[first][0] == '-' && argv[first][1] == '-') {
      if (!strcmp(argv[first], "--tgsi"))
         g_print_tgsi = true;
      else if (!strcmp(argv[first], "--nir"))
         g_print_nir = true;
      else if (!strcmp(argv[first], "--dual-src"))
         g_dual_src = true;
      else if (!strcmp(argv[first], "--fs-clip") && first + 1 < argc) {
         g_fs_clip_plane_enable = (unsigned)strtoul(argv[first + 1], NULL, 0);
         first++;
      } else if (!strcmp(argv[first], "--vs-sw"))
         g_vs_sw = true;
      else if (!strcmp(argv[first], "--dump-selftest"))
         return run_dump_selftest();
      first++;
   }

   glsl_type_singleton_init_or_ref();
   init_screen();
   if (first < argc) {
      rc = run_files(argc, argv, first);
   } else {
      char log[MAX_PATH];

      rc = run_builtin();
      /* ps_257_arrays 的 LOG_UNSUPPORTED 经 DebugPrintf 写日志（Debug.cpp：
       * C:\rock5t\tmp 在时才写）。内置用例运行完删掉本进程那一份；句柄带
       * FILE_SHARE_DELETE，进程退出时文件消失。文件模式留着给普查脚本读。 */
      _snprintf(log, sizeof log, "C:\\rock5t\\tmp\\d3d10umd-%lu.log",
                (unsigned long)GetCurrentProcessId());
      log[sizeof log - 1] = '\0';
      DeleteFileA(log);
   }
   glsl_type_singleton_decref();
   return rc;
}
