/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9ShaderScan.h --
 *    D3D9 着色器字节码扫描的纯判定（D3D9ShaderTranslate.cpp
 *    调用，单测 D3D9ShaderScan_test.cpp）。三块内容：
 *      1. 运行时代转的固定功能着色器识别：d3d9.dll 把固定功能转成带注释块的
 *         D3D9 着色器再交给驱动，注释块里有两个四字符码 TEXT 与 $FF（来源：
 *         导入的翻译器按这两个码识别，D3D9NineShader.c 所在前端同款逻辑），
 *         只有紧跟版本令牌的连续注释块才算（与本前端移植前的行为一致：遇到
 *         第一条指令或 END 还没见到 $FF 就不是）。
 *      2. 版本令牌解析：版本令牌高 16 位是着色器类型（0xfffe 顶点、0xffff
 *         像素），次高 8 位主版本、低 8 位次版本。主版本超过 3 的按无效算
 *         （翻译器只收 3.0 及以下）。
 *      3. 翻译失败时的诊断：给出该着色器里第一个"翻译器不支持"的操作码——
 *         翻译失败时日志要写版本与首个不支持的操作码
 *         失败写对象、字段与取值）。"不支持"的口径与导入翻译器一致：操作码
 *         不在它的指令表里，或在表里但版本范围不盖本着色器的版本。表按翻译
 *         器的指令表逐行抄（含一码多行的版本分段，查找取"任一行盖住"），
 *         值与 SDK 头的对齐靠 D3D9ShaderTranslate.cpp 的 static_assert 与
 *         单测抽查。
 *    令牌行走：版本 2.0 及以上用指令令牌的长度字段（bit 24-27，不含指令令
 *    牌本身的 DWORD 数），无参指令（ELSE、ENDIF、RET、ENDLOOP、BREAK、NOP）
 *    真实字节码的长度字段就是 0（fxc 实测 ps_3_0 的 else=0x0000002a、
 *    endif=0x0000002b，fxc 实测），按无参数继续
 *    走；版本 1.x 没有长度字段，按表里每码的参数令牌数走
 *    （DCL 多 2 个令牌、DEF/DEFI 多 4 个、DEFB 多 1 个；1.x 的相对寻址不
 *    多占令牌）。这里只收不依赖 windows.h / WDK 头 / gallium 的判定；令牌
 *    值写死并注明出处，碰到截断或带参操作码长度为 0 这类走不下去的流就停
 *    （诊断只在翻译已经失败时才跑，宁可少报不误报）。
 * 文档：D9-SHD-XLAT
 */

#ifndef D3D10UMD_D3D9_SHADER_SCAN_H
#define D3D10UMD_D3D9_SHADER_SCAN_H

#include <stddef.h>
#include <stdint.h>

namespace d3d10umd_d9shader {

/* ------------------------------------------------------------------ */
/* 令牌常量 [SDK: shared/d3d9types.h 的 D3DSI_* 与 D3DSIO_*]      */
/* ------------------------------------------------------------------ */

static const uint32_t OPCODE_MASK = 0x0000ffffu;      /* D3DSI_OPCODE_MASK */
static const uint32_t INSTLENGTH_MASK = 0x0f000000u;  /* D3DSI_INSTLENGTH_MASK */
static const uint32_t INSTLENGTH_SHIFT = 24;          /* D3DSI_INSTLENGTH_SHIFT */
static const uint32_t COMMENT_SIZE_MASK = 0x7fff0000u; /* D3DSI_COMMENTSIZE_MASK */
static const uint32_t COMMENT_SIZE_SHIFT = 16;        /* D3DSI_COMMENTSIZE_SHIFT */
static const uint32_t TOKEN_PHASE = 0xfffdu;          /* D3DSIO_PHASE */
static const uint32_t TOKEN_COMMENT = 0xfffeu;        /* D3DSIO_COMMENT */
static const uint32_t TOKEN_END = 0xffffu;            /* D3DSIO_END */

/* 注释块里的四字符码：'TEXT' 与 '$FF\0'，低字节在前（D3D9FourCC 的拼法）。 */
static const uint32_t FOURCC_TEXT = 0x54584554u;
static const uint32_t FOURCC_RUNTIME_FF = 0x00464624u;

/* 版本令牌的类型位 [SDK: shared/d3d9types.h 的 _D3DSHADER_VERSION_*
 * 令牌 0xfffe 顶点、0xffff 像素；主版本 bit 8-15、次版本 bit 0-7]。 */
static const uint16_t VERSION_TYPE_VS = 0xfffeu;
static const uint16_t VERSION_TYPE_PS = 0xffffu;

enum ShaderKind {
   SHADER_NONE = 0,
   SHADER_VERTEX = 1,
   SHADER_PIXEL = 2,
};

struct ShaderVersion {
   uint8_t kind;   /* ShaderKind */
   uint8_t major;
   uint8_t minor;
};

/* ------------------------------------------------------------------ */
/* 版本令牌解析                                                          */
/* ------------------------------------------------------------------ */

/* 解析版本令牌：类型不对或主版本超过 3（翻译器只收 3.0 及以下）返回 false。 */
inline bool
ParseShaderVersion(const uint32_t *tokens, size_t token_count,
                   ShaderVersion *out)
{
   if (!tokens || token_count < 1 || !out)
      return false;

   const uint32_t tok = tokens[0];
   const uint16_t type = (uint16_t)(tok >> 16);
   const uint8_t major = (uint8_t)((tok >> 8) & 0xffu);
   const uint8_t minor = (uint8_t)(tok & 0xffu);

   if (type != VERSION_TYPE_VS && type != VERSION_TYPE_PS)
      return false;
   if (major > 3)
      return false;

   out->kind = (type == VERSION_TYPE_VS) ? SHADER_VERTEX : SHADER_PIXEL;
   out->major = major;
   out->minor = minor;
   return true;
}

/* ------------------------------------------------------------------ */
/* 运行时代转固定功能（$FF）注释识别                                     */
/* ------------------------------------------------------------------ */

/* 紧跟版本令牌的连续注释块里，有一块以 TEXT、$FF 两个四字符码开头的是运行
 * 时代转的固定功能着色器。遇到第一条指令或 END 还没见到就返回 false（移植前
 * 的行为：只有开头的注释块参与识别）。token_count 是 DWORD 数（版本令牌在
 * 内），不足 4 个 DWORD 连"版本 + 一块最小注释"都放不下，直接 false。 */
inline bool
IsRuntimeFixedFunctionComment(const uint32_t *tokens, size_t token_count)
{
   if (!tokens || token_count < 4)
      return false;

   for (size_t i = 1; i < token_count;) {
      const uint32_t token = tokens[i];
      if (token == TOKEN_END)
         return false;
      if ((token & OPCODE_MASK) != TOKEN_COMMENT)
         return false;

      const uint32_t size =
         (token & COMMENT_SIZE_MASK) >> COMMENT_SIZE_SHIFT;
      if (size > token_count - i - 1)
         return false;

      if (size >= 2 &&
          tokens[i + 1] == FOURCC_TEXT &&
          tokens[i + 2] == FOURCC_RUNTIME_FF)
         return true;

      i += 1 + (size_t)size;
   }

   return false;
}

/* ------------------------------------------------------------------ */
/* 字节码哈希                                                            */
/* ------------------------------------------------------------------ */

/* 着色器字节码的 32 位 FNV-1a（整个令牌流逐 DWORD）。只用来在日志里区分
 * 不同着色器（同一着色器在日志里对得上号），不作完整性校验。 */
inline uint32_t
HashShaderTokens(const uint32_t *tokens, size_t token_count)
{
   uint32_t hash = 0x811c9dc5u;   /* FNV-1a 32 位偏移基数 */
   if (!tokens)
      return 0;
   for (size_t i = 0; i < token_count; ++i) {
      hash ^= tokens[i];
      hash *= 0x01000193u;        /* FNV-1a 32 位素数 */
   }
   return hash;
}

/* ------------------------------------------------------------------ */
/* 操作码支持表（按导入翻译器的指令表逐行抄）                            */
/* ------------------------------------------------------------------ */

/* 版本写 (major << 8) | minor，如 1.1 = 0x0101、3.0 = 0x0300。
 * vs_lo/vs_hi 与 ps_lo/ps_hi 是该操作码在顶点 / 像素着色器里的支持版本段
 * （0,0 - 0,0 表示不支持）。dst/src/extra 是版本 1.x 的令牌数：指令后跟
 * dst 个目标参数、src 个源参数、extra 个附加令牌（DCL 的用法令牌 1 个、
 * DEF/DEFI 的 4 个浮点或整数、DEFB 的 1 个 DWORD）；版本 2.0 及以上不用
 * 这三列，走指令令牌的长度字段。 */
struct ShaderOpcodeInfo {
   uint8_t opcode;
   uint16_t vs_lo, vs_hi;
   uint16_t ps_lo, ps_hi;
   uint8_t dst, src;
   uint8_t extra;
};

/* 行序与取值同导入翻译器的 inst_table 与 inst_phase（D3D9NineShader.c）；
 * D3DSIO_* 的数值出处 [SDK: shared/d3d9types.h 的 D3DSIO_*]。DCL/DEF/DEFI/DEFB 的 extra 令牌数出处
 * 是翻译器的立即数解析（DEF/DEFI 4 个、DEFB 1 个）与 DCL 语义读取（2 个）。 */
/* constexpr：D3D9ShaderTranslate.cpp 的 static_assert 要在常量表达式里对行。 */
constexpr ShaderOpcodeInfo ShaderOpcodeTable[] = {
   {  0,     0,  768,     0,  768, 0, 0, 0 },  /* NOP */
   {  1,     0,  768,     0,  768, 1, 1, 0 },  /* MOV */
   {  2,     0,  768,     0,  768, 1, 2, 0 },  /* ADD */
   {  3,     0,  768,     0,  768, 1, 2, 0 },  /* SUB */
   {  4,     0,  768,     0,  768, 1, 3, 0 },  /* MAD */
   {  5,     0,  768,     0,  768, 1, 2, 0 },  /* MUL */
   {  6,     0,  768,     0,  768, 1, 1, 0 },  /* RCP */
   {  7,     0,  768,     0,  768, 1, 1, 0 },  /* RSQ */
   {  8,     0,  768,     0,  768, 1, 2, 0 },  /* DP3 */
   {  9,     0,  768,     0,  768, 1, 2, 0 },  /* DP4 */
   { 10,     0,  768,     0,  768, 1, 2, 0 },  /* MIN */
   { 11,     0,  768,     0,  768, 1, 2, 0 },  /* MAX */
   { 12,     0,  768,     0,  768, 1, 2, 0 },  /* SLT */
   { 13,     0,  768,     0,  768, 1, 2, 0 },  /* SGE */
   { 14,     0,  768,     0,  768, 1, 1, 0 },  /* EXP */
   { 15,     0,  768,     0,  768, 1, 1, 0 },  /* LOG */
   { 16,     0,  768,     0,    0, 1, 1, 0 },  /* LIT（仅顶点） */
   { 17,     0,  768,     0,  768, 1, 2, 0 },  /* DST */
   { 18,     0,  768,     0,  768, 1, 3, 0 },  /* LRP */
   { 19,     0,  768,     0,  768, 1, 1, 0 },  /* FRC */
   { 20,     0,  768,     0,  768, 1, 2, 0 },  /* M4x4 */
   { 21,     0,  768,     0,  768, 1, 2, 0 },  /* M4x3 */
   { 22,     0,  768,     0,  768, 1, 2, 0 },  /* M3x4 */
   { 23,     0,  768,     0,  768, 1, 2, 0 },  /* M3x3 */
   { 24,     0,  768,     0,  768, 1, 2, 0 },  /* M3x2 */
   { 25,   512,  768,   513,  768, 0, 1, 0 },  /* CALL */
   { 26,   512,  768,   513,  768, 0, 2, 0 },  /* CALLNZ */
   { 27,   512,  768,   768,  768, 0, 2, 0 },  /* LOOP */
   { 28,   512,  768,   513,  768, 0, 0, 0 },  /* RET */
   { 29,   512,  768,   768,  768, 0, 0, 0 },  /* ENDLOOP */
   { 30,   512,  768,   513,  768, 0, 1, 0 },  /* LABEL */
   { 31,     0,  768,     0,  768, 0, 0, 2 },  /* DCL */
   { 32,     0,  768,     0,  768, 1, 2, 0 },  /* POW */
   { 33,     0,  768,     0,  768, 1, 2, 0 },  /* CRS */
   { 34,   512,  768,     0,    0, 1, 3, 0 },  /* SGN */
   { 35,     0,  768,     0,  768, 1, 1, 0 },  /* ABS */
   { 36,     0,  768,     0,  768, 1, 1, 0 },  /* NRM */
   { 37,   512,  513,   512,  513, 1, 3, 0 },  /* SINCOS（2.0-2.1 带 2 个常量） */
   { 37,   768,  768,   768,  768, 1, 1, 0 },  /* SINCOS（3.0 不带） */
   { 38,   512,  768,   513,  768, 0, 1, 0 },  /* REP */
   { 39,   512,  768,   513,  768, 0, 0, 0 },  /* ENDREP */
   { 40,   512,  768,   513,  768, 0, 1, 0 },  /* IF */
   { 41,   512,  768,   513,  768, 0, 2, 0 },  /* IFC */
   { 42,   512,  768,   513,  768, 0, 0, 0 },  /* ELSE */
   { 43,   512,  768,   513,  768, 0, 0, 0 },  /* ENDIF */
   { 44,   513,  768,   513,  768, 0, 0, 0 },  /* BREAK */
   { 45,   513,  768,   513,  768, 0, 2, 0 },  /* BREAKC */
   { 46,   512,  768,     0,    0, 1, 1, 0 },  /* MOVA */
   { 47,     0,  768,     0,  768, 1, 0, 1 },  /* DEFB */
   { 48,     0,  768,     0,  768, 1, 0, 4 },  /* DEFI */
   { 64,     0,    0,     0,  259, 1, 0, 0 },  /* TEXCOORD（ps 1.0-1.3） */
   { 64,     0,    0,   260,  260, 1, 1, 0 },  /* TEXCOORD（ps 1.4） */
   { 65,     0,    0,     0,  768, 1, 0, 0 },  /* TEXKILL */
   { 66,     0,    0,     0,  259, 1, 0, 0 },  /* TEX（ps 1.0-1.3） */
   { 66,     0,    0,   260,  260, 1, 1, 0 },  /* TEX（ps 1.4） */
   { 66,     0,    0,   512,  768, 1, 2, 0 },  /* TEX（ps 2.0+，带采样器） */
   { 67,     0,    0,     0,  259, 1, 1, 0 },  /* TEXBEM */
   { 68,     0,    0,     0,  259, 1, 1, 0 },  /* TEXBEML */
   { 69,     0,    0,     0,  259, 1, 1, 0 },  /* TEXREG2AR */
   { 70,     0,    0,     0,  259, 1, 1, 0 },  /* TEXREG2GB */
   { 71,     0,    0,     0,  259, 1, 1, 0 },  /* TEXM3x2PAD */
   { 72,     0,    0,     0,  259, 1, 1, 0 },  /* TEXM3x2TEX */
   { 73,     0,    0,     0,  259, 1, 1, 0 },  /* TEXM3x3PAD */
   { 74,     0,    0,     0,  259, 1, 1, 0 },  /* TEXM3x3TEX */
   { 76,     0,    0,     0,  259, 1, 2, 0 },  /* TEXM3x3SPEC */
   { 77,     0,    0,     0,  259, 1, 1, 0 },  /* TEXM3x3VSPEC */
   { 78,     0,  257,     0,    0, 1, 1, 0 },  /* EXPP（vs 1.0-1.1） */
   { 78,   512,  768,     0,    0, 1, 1, 0 },  /* EXPP（vs 2.0+） */
   { 79,     0,  768,     0,    0, 1, 1, 0 },  /* LOGP（仅顶点） */
   { 80,     0,    0,     0,  260, 1, 3, 0 },  /* CND（ps 1.0-1.4） */
   { 81,     0,  768,     0,  768, 1, 0, 4 },  /* DEF */
   { 82,     0,    0,   258,  259, 1, 1, 0 },  /* TEXREG2RGB */
   { 83,     0,    0,   258,  259, 1, 1, 0 },  /* TEXDP3TEX */
   { 84,     0,    0,   259,  259, 1, 1, 0 },  /* TEXM3x2DEPTH */
   { 85,     0,    0,   258,  259, 1, 1, 0 },  /* TEXDP3 */
   { 86,     0,    0,   258,  259, 1, 1, 0 },  /* TEXM3x3 */
   { 87,     0,    0,   260,  260, 1, 0, 0 },  /* TEXDEPTH */
   { 88,     0,    0,   258,  768, 1, 3, 0 },  /* CMP */
   { 89,     0,    0,   260,  260, 1, 2, 0 },  /* BEM */
   { 90,     0,    0,   512,  768, 1, 3, 0 },  /* DP2ADD */
   { 91,     0,    0,   513,  768, 1, 1, 0 },  /* DSX */
   { 92,     0,    0,   513,  768, 1, 1, 0 },  /* DSY */
   { 93,     0,    0,   513,  768, 1, 4, 0 },  /* TEXLDD */
   { 94,     0,  768,   513,  768, 1, 2, 0 },  /* SETP */
   { 95,   768,  768,   768,  768, 1, 2, 0 },  /* TEXLDL */
   { 96,     0,  768,   513,  768, 0, 1, 0 },  /* BREAKP */
};

static const size_t ShaderOpcodeCount =
   sizeof(ShaderOpcodeTable) / sizeof(ShaderOpcodeTable[0]);

/* 查该着色器类型与版本下这个操作码的支持行：任一行盖住即算支持（翻译器一码
 * 多行时按行序覆盖，"是否支持"取并集）。PHASE 不在表里，单独判。 */
inline const ShaderOpcodeInfo *
LookupOpcode(uint32_t opcode, uint8_t kind, uint16_t version)
{
   for (size_t i = 0; i < ShaderOpcodeCount; ++i) {
      const ShaderOpcodeInfo *row = &ShaderOpcodeTable[i];
      if (row->opcode != opcode)
         continue;
      if (kind == SHADER_VERTEX) {
         if (version >= row->vs_lo && version <= row->vs_hi)
            return row;
      } else {
         if (version >= row->ps_lo && version <= row->ps_hi)
            return row;
      }
   }
   return NULL;
}

/* 操作码的名字（日志用），不在表里的返回 NULL。PHASE / COMMENT / END 由调用
 * 方按令牌常量出名字。 */
inline const char *
OpcodeName(uint32_t opcode)
{
   static const char *const names[] = {
      /* 0 */ "NOP", "MOV", "ADD", "SUB", "MAD", "MUL", "RCP", "RSQ",
      /* 8 */ "DP3", "DP4", "MIN", "MAX", "SLT", "SGE", "EXP", "LOG",
      /* 16 */ "LIT", "DST", "LRP", "FRC", "M4x4", "M4x3", "M3x4",
      /* 23 */ "M3x3", "M3x2", "CALL", "CALLNZ", "LOOP", "RET", "ENDLOOP",
      /* 30 */ "LABEL", "DCL", "POW", "CRS", "SGN", "ABS", "NRM", "SINCOS",
      /* 38 */ "REP", "ENDREP", "IF", "IFC", "ELSE", "ENDIF", "BREAK",
      /* 45 */ "BREAKC", "MOVA", "DEFB", "DEFI",
      /* 49-63: SDK 枚举的空档 */
      NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
      NULL, NULL, NULL, NULL,
      /* 64 */ "TEXCOORD", "TEXKILL", "TEX", "TEXBEM", "TEXBEML",
      /* 69 */ "TEXREG2AR", "TEXREG2GB", "TEXM3x2PAD", "TEXM3x2TEX",
      /* 73 */ "TEXM3x3PAD", "TEXM3x3TEX", NULL, "TEXM3x3SPEC",
      /* 77 */ "TEXM3x3VSPEC", "EXPP", "LOGP", "CND", "DEF",
      /* 82 */ "TEXREG2RGB", "TEXDP3TEX", "TEXM3x2DEPTH", "TEXDP3",
      /* 86 */ "TEXM3x3", "TEXDEPTH", "CMP", "BEM", "DP2ADD", "DSX", "DSY",
      /* 93 */ "TEXLDD", "SETP", "TEXLDL", "BREAKP",
   };
   if (opcode >= sizeof(names) / sizeof(names[0]))
      return NULL;
   return names[opcode];
}

/* ------------------------------------------------------------------ */
/* 首个不支持的操作码                                                    */
/* ------------------------------------------------------------------ */

/* 扫描整个着色器（跳过版本令牌与注释块），回第一个"翻译器不支持"的操作码：
 * 不在表里、表行版本段不盖本版本，或 PHASE 出现在非 ps_1_4。碰到截断或
 * 带参操作码长度字段为 0 这类走不下去的流就停（返回 false，诊断宁可少报不
 * 误报）；无参指令的长度字段本来就是 0，按无参数继续走。
 * 找到时 out_opcode 是操作码值、out_index 是它的令牌下标。 */
inline bool
FindFirstUnsupportedOpcode(const uint32_t *tokens, size_t token_count,
                           const ShaderVersion *ver,
                           uint32_t *out_opcode, size_t *out_index)
{
   if (!tokens || token_count < 1 || !ver ||
       ver->kind == SHADER_NONE || ver->major > 3)
      return false;

   const uint16_t version = (uint16_t)((ver->major << 8) | ver->minor);
   /* PHASE 只在像素着色器 1.4（inst_phase 的版本段）。 */
   const bool phase_ok =
      ver->kind == SHADER_PIXEL && version == 0x0104u;

   size_t i = 1;
   while (i < token_count) {
      const uint32_t token = tokens[i];

      if (token == TOKEN_END)
         return false;

      if ((token & OPCODE_MASK) == TOKEN_COMMENT) {
         const uint32_t size =
            (token & COMMENT_SIZE_MASK) >> COMMENT_SIZE_SHIFT;
         if (size > token_count - i - 1)
            return false;
         i += 1 + (size_t)size;
         continue;
      }

      const uint32_t opcode = token & OPCODE_MASK;

      if (opcode == TOKEN_PHASE) {
         if (!phase_ok) {
            if (out_opcode) *out_opcode = opcode;
            if (out_index) *out_index = i;
            return true;
         }
         i += 1;
         continue;
      }

      const ShaderOpcodeInfo *row = LookupOpcode(opcode, ver->kind, version);
      if (!row) {
         if (out_opcode) *out_opcode = opcode;
         if (out_index) *out_index = i;
         return true;
      }

      if (ver->major >= 2) {
         const uint32_t len =
            (token & INSTLENGTH_MASK) >> INSTLENGTH_SHIFT;
         /* 无参流控指令（ELSE/ENDIF/RET/ENDLOOP/BREAK/NOP）真实字节码的
          * 长度字段就是 0（fxc 实测 ps_3_0 的 else=0x0000002a、endif=
          * 0x0000002b，fxc 实测），按无参数令牌
          * 继续走；带参操作码长度 0 是走不下去的流，仍停。 */
         const size_t params = (size_t)row->dst + row->src + row->extra;
         if (len == 0 && params != 0)
            return false;
         if (len > token_count - i - 1)
            return false;
         i += 1 + (size_t)len;
      } else {
         const size_t params =
            (size_t)row->dst + row->src + row->extra;
         if (params > token_count - i - 1)
            return false;
         i += 1 + params;
      }
   }

   return false;
}

} /* namespace d3d10umd_d9shader */

#endif /* D3D10UMD_D3D9_SHADER_SCAN_H */
