/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DDI 签名条目合成签名部件的单测（meson test，套件 d3d12，名称 D12-GSH-DXBC (signature)）。
 *
 * 被测代码：d3d12_dxbc_signature.c 的两个纯函数。用例：
 *   1. 四份 fxc 语料（cs_5_0、vs_5_0、ps_5_0、vs_5_1）：容器里的 ISGN/OSGN
 *      部件（24 字节条目）逐字段解出，与语料的 DDI 条目合成 ISG1/OSG1、读回
 *      后逐字段对照——流号、语义号、系统值、分量类型、寄存器、掩码双字（含
 *      使用掩码半字节）与最小精度都相同，名字也相同（规范名规则恰好复现 fxc
 *      对这几份语料的写法）；部件头、条目数与保留双字按格式核对。容器的
 *      ISGN/OSGN 部件（含 8 字节部件头）也直接交给读回，与同一份解出结果
 *      逐字段对照（24 字节条目的读回分支）。
 *   2. 条目数：0 个（空部件，cs_5_0 的两组签名就是 0 项）、32 个收下；33 个
 *      拒绝，读回遇到 33 条同样拒绝。
 *   3. 系统值逐个取值：D3D10_SB_NAME 的 0～25 与 64～70 每个取值各合成一条，
 *      部件系统值与规范名按换算表核对（细分因子 11～22 换成 6 个组值，其余
 *      同值）；表外取值（26～63、71、0xFFFFFFFF）拒绝并写原因。
 *   4. 取名与语义号：像素输出签名的 UNDEFINED 条目按寄存器取名（SV_Target
 *      语义号 = 寄存器；寄存器 -1 的浮点 x 记 SV_Depth、无符号 x 记
 *      SV_Coverage）；其余非系统值条目取 RKS，语义号 = 寄存器 × 4 + 最低
 *      分量；同名系统值条目的语义号按出现次序。
 *   5. 掩码方向：输入侧使用掩码 = 声明掩码，输出侧 = 声明之外（fxc 两侧的
 *      含义）；分量类型 0～3 与最小精度 0、1、2、4、5 每个取值收下，表外
 *      取值（分量类型 4～9、最小精度 3 与 6+）拒绝；掩码字节高于 0x0f 拒绝。
 *   6. 读回的拒绝路径：标签不是签名部件、部件头的大小与给定不符、条目数
 *      越出数据、名字偏移越界、名字没有结尾 0、缓冲不足 16 字节。
 *
 * 语料是 fxc（Windows SDK 10.0.26100.0）编出的真实容器与它的 DDI 形式
 * （tests/dxbc/gen_dxbc_corpus.py）。取值按 d3d12TokenizedProgramFormat.hpp 与
 * d3dcommon.h 的取值范围逐个输入。
 * 文档：D12-GSH-DXBC
 */

#include "d3d12_dxbc_signature.h"
#include "d3d12_dxbc_corpus.h"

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

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static unsigned
rd32(const unsigned char *p)
{
   unsigned v;

   memcpy(&v, p, sizeof(v));
   return v;
}

static int
reason_has(const char *reason, const char *part)
{
   return reason != NULL && strstr(reason, part) != NULL;
}

/* 掩码里最低的置位，即合成的语义号里的分量号。掩码为 0 时返回 0。 */
static unsigned
first_component(unsigned mask)
{
   unsigned bit = 0;

   while (bit < 4u && (mask & (1u << bit)) == 0)
      bit++;
   return bit < 4u ? bit : 0u;
}

/* ---- 语料容器里的签名部件 -------------------------------------------------- */

/* 在容器的部分表里找第一个标签相符的部分，返回部分数据的起点与数据字节数。
 * 语料由生成脚本核对过容器头与部分表，这里不做同样的核对。 */
static const unsigned char *
corpus_part(const struct d3d12_dxbc_corpus_entry *e, unsigned fourcc,
            unsigned *payload_size)
{
   const unsigned char *container = e->container;
   unsigned i;

   for (i = 0; i < rd32(container + 28); i++) {
      unsigned off = rd32(container + 32 + 4u * i);

      if (rd32(container + off) != fourcc)
         continue;
      *payload_size = rd32(container + off + 4);
      return container + off + 8;
   }
   return NULL;
}

/* fxc 旧形式（24 字节条目：名字偏移、语义号、系统值、分量类型、寄存器、
 * 掩码）的一条。几何着色器的流输出签名（OSG5）条目是 28 字节：开头一个流号，
 * 其余六项同上，没有最小精度字段。名字留在部件里，DDI 条目不带名字。 */
struct corpus_sig_entry {
   unsigned name_offset;
   unsigned semantic_index;
   unsigned system_value;
   unsigned component_type;
   int register_index;
   unsigned mask;
   char name[32];
};

static int
corpus_sig_parse(const unsigned char *payload, unsigned payload_size,
                 unsigned count, int stream_first,
                 struct corpus_sig_entry *out)
{
   unsigned i;
   const unsigned stride = stream_first ? 28u : 24u;
   const unsigned base = 8u + (stream_first ? 4u : 0u);

   if (payload == NULL || payload_size < 8u + stride * count)
      return 0;
   for (i = 0; i < count; i++) {
      const unsigned char *entry = payload + base + stride * i;
      size_t start;
      size_t end;

      out[i].name_offset = rd32(entry);
      out[i].semantic_index = rd32(entry + 4);
      out[i].system_value = rd32(entry + 8);
      out[i].component_type = rd32(entry + 12);
      out[i].register_index = (int)rd32(entry + 16);
      out[i].mask = rd32(entry + 20);
      /* 名字偏移相对部件数据起点（部件头之后），即 payload 本身。 */
      start = (size_t)out[i].name_offset;
      if (start >= payload_size)
         return 0;
      end = start;
      while (end < payload_size && payload[end] != 0u)
         end++;
      if (end == payload_size || end - start >= sizeof(out[i].name))
         return 0;
      memcpy(out[i].name, payload + start, end - start);
      out[i].name[end - start] = '\0';
   }
   return 1;
}

/* 读回结果与 corpus_sig_parse 的解出结果逐字段对照：旧形式没有流号与最小
 * 精度，两边都记 0。strict 非 0 时掩码双字与名字也须相同——基础四份语料
 * （cs_5_0、vs_5_0、ps_5_0、vs_5_1）恰好成立：输入的使用掩码是声明掩码，
 * 输入都是系统值、输出只有目标。strict 为 0（像素语料）时按
 * design.md 的合成规则核对：
 * - 掩码双字：位 0～3 是声明掩码；位 8～11 按方向合成（输入 = 声明，输出
 *   = 声明之外）。fxc 对只读部分分量的输入记实际读取的分量（例如
 *   ps_5_0_depth 的 SV_Position 只读 x，fxc 记 0x010f），与合成的 0x0f0f
 *   不同；方向本身由"fields"一组的用例核对。
 * - 名字：专有输出条目（寄存器 −1）按分量类型取近似名（浮点记 SV_Depth、
 *   无符号记 SV_Coverage，design.md 的"语义名与语义号"——fxc 的
 *   SV_DepthGreaterEqual、SV_StencilRef 一类名字 DDI 分不出，确切种类由
 *   令牌流的声明扫描给出）；非系统值条目取固定的自定名 RKS（fxc 记的
 *   TEXCOORD 一类名字 DDI 同样带不来）；系统值条目与像素输出目标条目与
 *   fxc 相同。
 * - 语义号：非系统值条目按合成的规则算（像素输出的目标条目取寄存器号，
 *   其余取寄存器 × 4 + 声明掩码最低分量）；系统值条目按同名条目的出现
 *   次序，与 fxc 相同。 */
static void
check_entries_match(const struct d3d12_dxbc_sig_entry *got,
                    const struct corpus_sig_entry *want, unsigned count,
                    unsigned chunk, unsigned kind, int strict,
                    const char *label)
{
   unsigned j;

   for (j = 0; j < count; j++) {
      if (got[j].stream != 0u) {
         fprintf(stderr, "FAIL corpus %s: entry %u stream %u\n", label, j,
                 got[j].stream);
         fails++;
      }
      if (got[j].min_precision != 0u) {
         fprintf(stderr, "FAIL corpus %s: entry %u min precision %u\n", label,
                 j, got[j].min_precision);
         fails++;
      }
      if (strict) {
         if (got[j].semantic_index != want[j].semantic_index ||
             got[j].system_value != want[j].system_value ||
             got[j].component_type != want[j].component_type ||
             got[j].register_index != want[j].register_index) {
            fprintf(stderr, "FAIL corpus %s: entry %u fields differ\n", label,
                    j);
            fails++;
         }
         if (got[j].mask != want[j].mask) {
            fprintf(stderr, "FAIL corpus %s: entry %u mask 0x%08x, fxc "
                            "0x%08x\n",
                    label, j, got[j].mask, want[j].mask);
            fails++;
         }
         if (strcmp(got[j].name, want[j].name) != 0) {
            fprintf(stderr, "FAIL corpus %s: entry %u name %s, fxc %s\n",
                    label, j, got[j].name, want[j].name);
            fails++;
         }
         continue;
      }
      /* 松对照的语义号期望：非系统值条目按合成的规则算——像素输出的目标
       * 条目（寄存器 0 以上）取寄存器号，其余取寄存器 × 4 + 声明掩码最低
       * 分量；系统值条目按同名条目的出现次序，与 fxc 相同。 */
      {
         unsigned want_index = want[j].semantic_index;

         if (want[j].system_value == 0u) {
            if (chunk == D3D12_OSG1_FOURCC && kind == 0u &&
                want[j].register_index >= 0)
               want_index = (unsigned)want[j].register_index;
            else if (want[j].register_index >= 0)
               want_index = (unsigned)want[j].register_index * 4u +
                            first_component(want[j].mask & 0xfu);
            else
               want_index = 0u;
         }
         if (got[j].semantic_index != want_index ||
             got[j].system_value != want[j].system_value ||
             got[j].component_type != want[j].component_type ||
             got[j].register_index != want[j].register_index) {
            fprintf(stderr, "FAIL corpus %s: entry %u fields differ\n", label,
                    j);
            fails++;
         }
      }
      {
         unsigned declared = want[j].mask & 0xfu;
         unsigned want_use = (chunk == D3D12_ISG1_FOURCC)
                                ? declared
                                : (~declared) & 0xfu;

         if (got[j].mask != (declared | (want_use << 8))) {
            fprintf(stderr, "FAIL corpus %s: entry %u mask 0x%08x, expected "
                            "0x%08x\n",
                    label, j, got[j].mask, declared | (want_use << 8));
            fails++;
         }
      }
      {
         /* 松对照的名字期望：像素输出的专有条目（寄存器 −1）按分量类型取
          * 近似名（浮点 SV_Depth、无符号 SV_Coverage）；非系统值条目一律取
          * 固定的自定名 RKS（fxc 记的 TEXCOORD 一类名字 DDI 带不来），像素
          * 输出的目标条目例外（寄存器 0 以上，取 SV_Target）；系统值条目与
          * fxc 相同。 */
         const char *want_name = want[j].name;

         if (chunk == D3D12_OSG1_FOURCC && want[j].register_index < 0)
            want_name = (want[j].component_type == 3u) ? "SV_Depth"
                                                       : "SV_Coverage";
         else if (want[j].system_value == 0u &&
                  !(chunk == D3D12_OSG1_FOURCC && kind == 0u &&
                    want[j].register_index >= 0))
            want_name = "RKS";
         if (strcmp(got[j].name, want_name) != 0) {
            fprintf(stderr, "FAIL corpus %s: entry %u name %s, expected %s\n",
                    label, j, got[j].name, want_name);
            fails++;
         }
      }
   }
}

/* ---- 1. 语料：fxc 原部件与合成部件逐字段对照 -------------------------------- */

static void
case_corpus(void)
{
   unsigned i;

   for (i = 0; i < D3D12_DXBC_CORPUS_COUNT; i++) {
      const struct d3d12_dxbc_corpus_entry *e = &d3d12_dxbc_corpus[i];
      unsigned side;

      for (side = 0; side < 2; side++) {
         unsigned fxc_fourcc = side == 0 ? D3D12_ISGN_FOURCC
                            : e->kind == 2u ? D3D12_OSG5_FOURCC
                                            : D3D12_OSGN_FOURCC;
         unsigned chunk = (side == 0) ? D3D12_ISG1_FOURCC : D3D12_OSG1_FOURCC;
         unsigned count = (side == 0) ? e->input_count : e->output_count;
         const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entries =
            (side == 0) ? e->input_signature : e->output_signature;
         unsigned payload_size = 0u;
         const unsigned char *payload;
         struct corpus_sig_entry fxc[8];
         unsigned char buf[D3D12_DXBC_SIGNATURE_MAX_SIZE];
         struct d3d12_dxbc_sig_entry back[D3D12_DXBC_SIGNATURE_MAX_ENTRIES];
         unsigned back_count = 0u;
         struct d3d12_dxbc_signature_result result;
         int ok;

         CHECK(count <= 8u);
         payload = corpus_part(e, fxc_fourcc, &payload_size);
         ok = payload != NULL;
         CHECK(ok);
         if (!ok)
            continue;
         ok = corpus_sig_parse(payload, payload_size, count,
                               side == 1 && e->kind == 2u, fxc);
         CHECK(ok);
         if (!ok)
            continue;

         ok = d3d12_dxbc_signature_write(entries, count, chunk, e->kind, buf,
                                         sizeof(buf), &result) == 0;
         if (!ok) {
            fprintf(stderr, "FAIL corpus %s side %u write: %s\n", e->name,
                    side, result.reason);
            fails++;
            continue;
         }
         CHECK(rd32(buf) == chunk);
         CHECK(rd32(buf + 4) == result.size - 8u);
         CHECK(rd32(buf + 8) == count);
         CHECK(rd32(buf + 12) == 8u); /* 保留双字：fxc 与翻译库都写 8 */

         ok = d3d12_dxbc_signature_read(buf, result.size, back,
                                        ARRAY_SIZE(back), &back_count,
                                        &result) == 0;
         if (!ok) {
            fprintf(stderr, "FAIL corpus %s side %u read: %s\n", e->name, side,
                    result.reason);
            fails++;
            continue;
         }
         CHECK(back_count == count);
         /* 基础四份语料逐字段严格对照；像素语料按合成的两条规则
          * 对照（使用掩码的方向与专有输出的近似名）。 */
         check_entries_match(back, fxc, count, chunk, e->kind,
                             i < D3D12_DXBC_CORPUS_PS_5_0_INTERP_LINEAR,
                             e->name);

         /* fxc 的原部件（container+offset 起，含 8 字节部件头）直接读回：
          * 24 字节条目的读回分支，与 corpus_sig_parse 的解出结果对照。
          * cs_5_0 的部件是 0 条。 */
         ok = d3d12_dxbc_signature_read(payload - 8u, payload_size + 8u, back,
                                        ARRAY_SIZE(back), &back_count,
                                        &result) == 0;
         if (!ok) {
            fprintf(stderr, "FAIL corpus %s side %u read fxc chunk: %s\n",
                    e->name, side, result.reason);
            fails++;
            continue;
         }
         CHECK(back_count == count);
         check_entries_match(back, fxc, count, chunk, e->kind, 1, e->name);
      }
   }
   printf("corpus: %u dxbc entries synthesized, fields match fxc\n",
          (unsigned)D3D12_DXBC_CORPUS_COUNT);
}

/* ---- 2. 条目数 --------------------------------------------------------------- */

/* 第 i 条测试条目：非系统值、寄存器 i、掩码 x。 */
static void
make_entry(D3D12DDIARG_SIGNATURE_ENTRY_0012 *e, unsigned i)
{
   memset(e, 0, sizeof(*e));
   e->SystemValue = 0u;
   e->Register = i;
   e->Mask = 0x1u;
   e->Stream = 0u;
   e->RegisterComponentType = 3u;
   e->MinPrecision = 0u;
}

static void
case_entry_counts(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 entries[D3D12_DXBC_SIGNATURE_MAX_ENTRIES + 1];
   unsigned char buf[D3D12_DXBC_SIGNATURE_MAX_SIZE];
   struct d3d12_dxbc_sig_entry back[D3D12_DXBC_SIGNATURE_MAX_ENTRIES + 1];
   unsigned back_count = 0u;
   struct d3d12_dxbc_signature_result result;
   unsigned i;
   int ok;

   /* 0 个条目：空部件（部件头加条目数与保留双字，16 字节）。cs_5_0 的两组
    * 签名就是 0 项。 */
   ok = d3d12_dxbc_signature_write(NULL, 0, D3D12_ISG1_FOURCC, 5u, buf,
                                   sizeof(buf), &result) == 0;
   CHECK(ok);
   CHECK(result.size == 16u);
   CHECK(rd32(buf) == D3D12_ISG1_FOURCC && rd32(buf + 4) == 8u);
   ok = d3d12_dxbc_signature_read(buf, result.size, back, ARRAY_SIZE(back),
                                  &back_count, &result) == 0;
   CHECK(ok && back_count == 0u);

   /* 32 个：收下，读回条目号与寄存器一一对上。 */
   for (i = 0; i < 32u; i++)
      make_entry(&entries[i], i);
   ok = d3d12_dxbc_signature_write(entries, 32u, D3D12_OSG1_FOURCC, 5u, buf,
                                   sizeof(buf), &result) == 0;
   CHECK(ok);
   ok = d3d12_dxbc_signature_read(buf, result.size, back, ARRAY_SIZE(back),
                                  &back_count, &result) == 0;
   CHECK(ok && back_count == 32u);
   for (i = 0; i < 32u; i++)
      CHECK(back[i].register_index == (int)i);

   /* 33 个：拒绝。 */
   make_entry(&entries[32u], 32u);
   ok = d3d12_dxbc_signature_write(entries, 33u, D3D12_ISG1_FOURCC, 5u, buf,
                                   sizeof(buf), &result) == 0;
   CHECK(!ok);
   CHECK(reason_has(result.reason, "above the 32-entry limit"));

   /* 读回遇到 33 条：同样拒绝。 */
   ok = d3d12_dxbc_signature_write(entries, 32u, D3D12_ISG1_FOURCC, 5u, buf,
                                   sizeof(buf), &result) == 0;
   CHECK(ok);
   buf[8] = 33;
   ok = d3d12_dxbc_signature_read(buf, result.size, back, ARRAY_SIZE(back),
                                  &back_count, &result) == 0;
   CHECK(!ok);
   CHECK(reason_has(result.reason, "above the 32-entry limit"));

   /* 读回的条目缓冲不足：拒绝。 */
   ok = d3d12_dxbc_signature_write(entries, 32u, D3D12_ISG1_FOURCC, 5u, buf,
                                   sizeof(buf), &result) == 0;
   CHECK(ok);
   ok = d3d12_dxbc_signature_read(buf, result.size, back, 4u, &back_count,
                                  &result) == 0;
   CHECK(!ok);
   CHECK(reason_has(result.reason, "-entry buffer"));

   /* 读回的条目缓冲指针为空而容量非 0：与写回的空数组拒绝对称。 */
   ok = d3d12_dxbc_signature_write(entries, 1u, D3D12_ISG1_FOURCC, 5u, buf,
                                   sizeof(buf), &result) == 0;
   CHECK(ok);
   ok = d3d12_dxbc_signature_read(buf, result.size, NULL, 4u, &back_count,
                                  &result) == 0;
   CHECK(!ok);
   CHECK(reason_has(result.reason, "entry buffer is NULL"));
   printf("entry counts: 0, 32 accepted, 33 rejected\n");
}

/* ---- 3. 系统值逐个取值 -------------------------------------------------------- */

static void
case_system_values(void)
{
   static const struct {
      unsigned ddi;         /* D3D10_SB_NAME 的取值 */
      unsigned chunk;       /* 部件里记的 D3D_NAME */
      const char *name;
   } table[] = {
      { 1u, 1u, "SV_Position" },
      { 2u, 2u, "SV_ClipDistance" },
      { 3u, 3u, "SV_CullDistance" },
      { 4u, 4u, "SV_RenderTargetArrayIndex" },
      { 5u, 5u, "SV_ViewportArrayIndex" },
      { 6u, 6u, "SV_VertexID" },
      { 7u, 7u, "SV_PrimitiveID" },
      { 8u, 8u, "SV_InstanceID" },
      { 9u, 9u, "SV_IsFrontFace" },
      { 10u, 10u, "SV_SampleIndex" },
      { 11u, 11u, "SV_TessFactor" },
      { 12u, 11u, "SV_TessFactor" },
      { 13u, 11u, "SV_TessFactor" },
      { 14u, 11u, "SV_TessFactor" },
      { 15u, 12u, "SV_InsideTessFactor" },
      { 16u, 12u, "SV_InsideTessFactor" },
      { 17u, 13u, "SV_TessFactor" },
      { 18u, 13u, "SV_TessFactor" },
      { 19u, 13u, "SV_TessFactor" },
      { 20u, 14u, "SV_InsideTessFactor" },
      { 21u, 15u, "SV_LineDetailTessFactor" },
      { 22u, 16u, "SV_LineDensityTessFactor" },
      { 23u, 23u, "SV_Barycentrics" },
      { 24u, 24u, "SV_ShadingRate" },
      { 25u, 25u, "SV_CullPrimitive" },
      { 64u, 64u, "SV_Target" },
      { 65u, 65u, "SV_Depth" },
      { 66u, 66u, "SV_Coverage" },
      { 67u, 67u, "SV_DepthGreaterEqual" },
      { 68u, 68u, "SV_DepthLessEqual" },
      { 69u, 69u, "SV_StencilRef" },
      { 70u, 70u, "SV_InnerCoverage" },
   };
   static const unsigned outside[] = { 26u, 27u, 32u, 63u, 71u, 72u, 255u };
   D3D12DDIARG_SIGNATURE_ENTRY_0012 entries[4];
   unsigned char buf[D3D12_DXBC_SIGNATURE_MAX_SIZE];
   struct d3d12_dxbc_sig_entry back[4];
   unsigned back_count = 0u;
   struct d3d12_dxbc_signature_result result;
   unsigned i;
   int ok;

   /* 表内每个取值：部件系统值与规范名按换算表；两条同名条目（裁剪距离）的
    * 语义号按出现次序 0、1。 */
   for (i = 0; i < ARRAY_SIZE(table); i++) {
      memset(entries, 0, sizeof(entries));
      entries[0].SystemValue = table[i].ddi;
      entries[0].Register = 2u;
      entries[0].Mask = 0x1u;
      entries[0].RegisterComponentType = 3u;
      ok = d3d12_dxbc_signature_write(entries, 1u, D3D12_ISG1_FOURCC, 5u, buf,
                                      sizeof(buf), &result) == 0;
      if (!ok) {
         fprintf(stderr, "FAIL sysval %u write: %s\n", table[i].ddi,
                 result.reason);
         fails++;
         continue;
      }
      ok = d3d12_dxbc_signature_read(buf, result.size, back, ARRAY_SIZE(back),
                                     &back_count, &result) == 0;
      CHECK(ok && back_count == 1u);
      CHECK(back[0].system_value == table[i].chunk);
      CHECK(strcmp(back[0].name, table[i].name) == 0);
      CHECK(back[0].semantic_index == 0u);
   }

   /* 同名条目的出现次序：SV_ClipDistance 两条记 0、1。 */
   memset(entries, 0, sizeof(entries));
   entries[0].SystemValue = 2u;
   entries[0].Register = 0u;
   entries[0].Mask = 0xfu;
   entries[0].RegisterComponentType = 3u;
   entries[1].SystemValue = 3u;
   entries[1].Register = 1u;
   entries[1].Mask = 0x1u;
   entries[1].RegisterComponentType = 3u;
   entries[2].SystemValue = 2u;
   entries[2].Register = 1u;
   entries[2].Mask = 0x2u;
   entries[2].RegisterComponentType = 3u;
   ok = d3d12_dxbc_signature_write(entries, 3u, D3D12_ISG1_FOURCC, 1u, buf,
                                   sizeof(buf), &result) == 0;
   CHECK(ok);
   ok = d3d12_dxbc_signature_read(buf, result.size, back, ARRAY_SIZE(back),
                                  &back_count, &result) == 0;
   CHECK(ok && back_count == 3u);
   CHECK(back[0].semantic_index == 0u && back[2].semantic_index == 1u);
   CHECK(back[1].semantic_index == 0u);

   /* 表外取值：拒绝并写原因。 */
   memset(entries, 0, sizeof(entries));
   entries[0].Register = 0u;
   entries[0].Mask = 0x1u;
   entries[0].RegisterComponentType = 3u;
   for (i = 0; i < ARRAY_SIZE(outside); i++) {
      entries[0].SystemValue = outside[i];
      ok = d3d12_dxbc_signature_write(entries, 1u, D3D12_ISG1_FOURCC, 5u, buf,
                                      sizeof(buf), &result) == 0;
      CHECK(!ok);
      CHECK(reason_has(result.reason, "outside the D3D10_SB_NAME values"));
   }
   entries[0].SystemValue = 0xffffffffu;
   ok = d3d12_dxbc_signature_write(entries, 1u, D3D12_ISG1_FOURCC, 5u, buf,
                                   sizeof(buf), &result) == 0;
   CHECK(!ok);
   CHECK(reason_has(result.reason, "outside the D3D10_SB_NAME values"));
   printf("system values: 0-25 and 64-70 accepted, outside values rejected\n");
}

/* ---- 4. 取名与语义号 ---------------------------------------------------------- */

static void
make_pixel_entry(D3D12DDIARG_SIGNATURE_ENTRY_0012 *e, unsigned system_value,
                 unsigned reg, unsigned mask, unsigned component_type)
{
   memset(e, 0, sizeof(*e));
   e->SystemValue = system_value;
   e->Register = reg;
   e->Mask = mask;
   e->RegisterComponentType = component_type;
}

static int
write_and_read(D3D12DDIARG_SIGNATURE_ENTRY_0012 *entries, unsigned count,
               unsigned chunk, unsigned kind, struct d3d12_dxbc_sig_entry *back,
               unsigned back_cap, unsigned *back_count,
               struct d3d12_dxbc_signature_result *result)
{
   unsigned char buf[D3D12_DXBC_SIGNATURE_MAX_SIZE];

   if (d3d12_dxbc_signature_write(entries, count, chunk, kind, buf, sizeof(buf),
                                  result) != 0)
      return 0;
   if (d3d12_dxbc_signature_read(buf, result->size, back, back_cap, back_count,
                                 result) != 0)
      return 0;
   return 1;
}

static void
case_naming(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 entries[4];
   struct d3d12_dxbc_sig_entry back[4];
   unsigned back_count = 0u;
   struct d3d12_dxbc_signature_result result;
   int ok;

   /* 像素输出：目标条目按寄存器取名记号；专有寄存器按分量类型。 */
   make_pixel_entry(&entries[0], 0u, 3u, 0xfu, 3u);
   ok = write_and_read(entries, 1u, D3D12_OSG1_FOURCC, 0u, back, 4u,
                       &back_count, &result);
   CHECK(ok && back_count == 1u);
   CHECK(back[0].semantic_index == 3u);
   CHECK(strcmp(back[0].name, "SV_Target") == 0);

   make_pixel_entry(&entries[0], 0u, 0xffffffffu, 0x1u, 3u);
   ok = write_and_read(entries, 1u, D3D12_OSG1_FOURCC, 0u, back, 4u,
                       &back_count, &result);
   CHECK(ok);
   CHECK(strcmp(back[0].name, "SV_Depth") == 0 && back[0].semantic_index == 0u);

   make_pixel_entry(&entries[0], 0u, 0xffffffffu, 0x1u, 1u);
   ok = write_and_read(entries, 1u, D3D12_OSG1_FOURCC, 0u, back, 4u,
                       &back_count, &result);
   CHECK(ok);
   CHECK(strcmp(back[0].name, "SV_Coverage") == 0);

   /* 专有寄存器但掩码不是 x、或分量类型对不上：按自定名。 */
   make_pixel_entry(&entries[0], 0u, 0xffffffffu, 0x3u, 3u);
   ok = write_and_read(entries, 1u, D3D12_OSG1_FOURCC, 0u, back, 4u,
                       &back_count, &result);
   CHECK(ok);
   CHECK(strcmp(back[0].name, "RKS") == 0 && back[0].semantic_index == 0u);
   make_pixel_entry(&entries[0], 0u, 0xffffffffu, 0x1u, 2u);
   ok = write_and_read(entries, 1u, D3D12_OSG1_FOURCC, 0u, back, 4u,
                       &back_count, &result);
   CHECK(ok);
   CHECK(strcmp(back[0].name, "RKS") == 0);

   /* 同一条 UNDEFINED 条目在别的阶段与别的部件：自定名，语义号 = 寄存器 × 4
    * + 最低分量。 */
   make_pixel_entry(&entries[0], 0u, 0u, 0xfu, 3u);
   ok = write_and_read(entries, 1u, D3D12_ISG1_FOURCC, 0u, back, 4u,
                       &back_count, &result);
   CHECK(ok);
   CHECK(strcmp(back[0].name, "RKS") == 0 && back[0].semantic_index == 0u);
   ok = write_and_read(entries, 1u, D3D12_OSG1_FOURCC, 1u, back, 4u,
                       &back_count, &result);
   CHECK(ok);
   CHECK(strcmp(back[0].name, "RKS") == 0 && back[0].semantic_index == 0u);
   entries[0].Register = 5u;
   entries[0].Mask = 0x2u;
   ok = write_and_read(entries, 1u, D3D12_ISG1_FOURCC, 0u, back, 4u,
                       &back_count, &result);
   CHECK(ok);
   CHECK(back[0].semantic_index == 21u); /* 5 × 4 + 1 */

   /* 系统值条目在像素输出签名：走规范名（不按寄存器）。 */
   make_pixel_entry(&entries[0], 1u, 0u, 0xfu, 3u);
   ok = write_and_read(entries, 1u, D3D12_OSG1_FOURCC, 0u, back, 4u,
                       &back_count, &result);
   CHECK(ok);
   CHECK(strcmp(back[0].name, "SV_Position") == 0 &&
         back[0].semantic_index == 0u);
   printf("naming: pixel targets by register, dedicated by type, RKS with "
          "register*4+component\n");
}

/* ---- 5. 掩码方向与字段取值 ------------------------------------------------------ */

static void
case_fields(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 entries[2];
   struct d3d12_dxbc_sig_entry back[2];
   unsigned back_count = 0u;
   struct d3d12_dxbc_signature_result result;
   unsigned i;
   int ok;

   /* 掩码方向：输入侧使用 = 声明，输出侧使用 = 声明之外（fxc 两侧的含义：
    * 输入的位 8～11 是实际读取的分量，输出的是未写的分量）。 */
   memset(entries, 0, sizeof(entries));
   entries[0].SystemValue = 1u;
   entries[0].Register = 0u;
   entries[0].Mask = 0x5u;
   entries[0].RegisterComponentType = 3u;
   ok = write_and_read(entries, 1u, D3D12_ISG1_FOURCC, 5u, back, 2u,
                       &back_count, &result);
   CHECK(ok);
   CHECK(back[0].mask == 0x00000505u);

   entries[0].SystemValue = 0u;
   entries[0].Register = 4u;
   ok = write_and_read(entries, 1u, D3D12_OSG1_FOURCC, 5u, back, 2u,
                       &back_count, &result);
   CHECK(ok);
   CHECK(back[0].mask == 0x00000a05u); /* 未写 = 声明之外的 yw */

   ok = write_and_read(entries, 1u, D3D12_PSG1_FOURCC, 3u, back, 2u,
                       &back_count, &result);
   CHECK(ok);
   CHECK(back[0].mask == 0x00000a05u);

   /* 流号原样：ISG1 的条目带流号字段。 */
   entries[0].Stream = 3u;
   ok = write_and_read(entries, 1u, D3D12_ISG1_FOURCC, 2u, back, 2u,
                       &back_count, &result);
   CHECK(ok);
   CHECK(back[0].stream == 3u);

   /* 分量类型 0～3 与最小精度 0、1、2、4、5：逐个收下。 */
   for (i = 0; i <= 3u; i++) {
      entries[0].RegisterComponentType = i;
      ok = write_and_read(entries, 1u, D3D12_ISG1_FOURCC, 5u, back, 2u,
                          &back_count, &result);
      CHECK(ok && back[0].component_type == i);
   }
   entries[0].RegisterComponentType = 3u;
   {
      static const unsigned prec[] = { 0u, 1u, 2u, 4u, 5u };

      for (i = 0; i < ARRAY_SIZE(prec); i++) {
         entries[0].MinPrecision = prec[i];
         ok = write_and_read(entries, 1u, D3D12_ISG1_FOURCC, 5u, back, 2u,
                             &back_count, &result);
         CHECK(ok && back[0].min_precision == prec[i]);
      }
      entries[0].MinPrecision = 0u;
   }

   /* 表外取值：分量类型 4～9、最小精度 3 与 6、掩码高于 0x0f，各拒绝一次。 */
   for (i = 4u; i <= 9u; i++) {
      entries[0].RegisterComponentType = i;
      ok = write_and_read(entries, 1u, D3D12_ISG1_FOURCC, 5u, back, 2u,
                          &back_count, &result);
      CHECK(!ok);
      CHECK(reason_has(result.reason, "component type"));
   }
   entries[0].RegisterComponentType = 3u;
   entries[0].MinPrecision = 3u;
   ok = write_and_read(entries, 1u, D3D12_ISG1_FOURCC, 5u, back, 2u,
                       &back_count, &result);
   CHECK(!ok);
   CHECK(reason_has(result.reason, "min precision"));
   entries[0].MinPrecision = 6u;
   ok = write_and_read(entries, 1u, D3D12_ISG1_FOURCC, 5u, back, 2u,
                       &back_count, &result);
   CHECK(!ok);
   entries[0].MinPrecision = 0u;
   entries[0].Mask = 0x10u;
   ok = write_and_read(entries, 1u, D3D12_ISG1_FOURCC, 5u, back, 2u,
                       &back_count, &result);
   CHECK(!ok);
   CHECK(reason_has(result.reason, "mask=0x10 is above 0x0f"));

   /* 空指针与空数组：条目数组为空且个数为 0 收下；个数非 0 的空数组拒绝。 */
   ok = write_and_read(NULL, 0u, D3D12_OSG1_FOURCC, 0u, back, 2u, &back_count,
                       &result);
   CHECK(ok);
   ok = write_and_read(NULL, 1u, D3D12_OSG1_FOURCC, 0u, back, 2u, &back_count,
                       &result);
   CHECK(!ok);
   printf("fields: mask direction, streams, component types, precisions ok\n");
}

/* ---- 6. 读回的拒绝路径 ---------------------------------------------------------- */

static void
case_read_rejects(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 entries[1];
   unsigned char buf[D3D12_DXBC_SIGNATURE_MAX_SIZE];
   struct d3d12_dxbc_sig_entry back[1];
   unsigned back_count = 0u;
   struct d3d12_dxbc_signature_result result;
   unsigned size;
   unsigned i;
   int ok;

   memset(entries, 0, sizeof(entries));
   entries[0].SystemValue = 1u;
   entries[0].Register = 0u;
   entries[0].Mask = 0xfu;
   entries[0].RegisterComponentType = 3u;
   ok = d3d12_dxbc_signature_write(entries, 1u, D3D12_ISG1_FOURCC, 5u, buf,
                                   sizeof(buf), &result) == 0;
   CHECK(ok);
   size = result.size;

   /* 标签不是签名部件。 */
   buf[0] = 'S';
   buf[1] = 'T';
   buf[2] = 'A';
   buf[3] = 'T';
   ok = d3d12_dxbc_signature_read(buf, size, back, 1u, &back_count, &result) ==
        0;
   CHECK(!ok);
   CHECK(reason_has(result.reason, "is not a signature chunk"));
   ok = d3d12_dxbc_signature_write(entries, 1u, D3D12_ISGN_FOURCC, 5u, buf,
                                   sizeof(buf), &result) == 0;
   CHECK(!ok);
   CHECK(reason_has(result.reason, "is not ISG1, OSG1 or PSG1"));
   ok = d3d12_dxbc_signature_write(entries, 1u, D3D12_ISG1_FOURCC, 5u, buf,
                                   sizeof(buf), &result) == 0;
   CHECK(ok);

   /* 部件头声明的大小与给定不符：截断与超长各一次。 */
   ok = d3d12_dxbc_signature_read(buf, size - 1u, back, 1u, &back_count,
                                  &result) == 0;
   CHECK(!ok);
   CHECK(reason_has(result.reason, "declares"));
   ok = d3d12_dxbc_signature_read(buf, size + 1u, back, 1u, &back_count,
                                  &result) == 0;
   CHECK(!ok);

   /* 不足 16 字节：部件头加条目数与保留双字读不全。 */
   ok = d3d12_dxbc_signature_read(buf, 15u, back, 1u, &back_count, &result) ==
        0;
   CHECK(!ok);
   CHECK(reason_has(result.reason, "smaller than the 8-byte header"));

   /* 条目数越出数据：条目数取 32，部件里只有 1 条的数据。 */
   buf[8] = 32u;
   ok = d3d12_dxbc_signature_read(buf, size, back, 1u, &back_count, &result) ==
        0;
   CHECK(!ok);
   CHECK(reason_has(result.reason, "need"));
   ok = d3d12_dxbc_signature_write(entries, 1u, D3D12_ISG1_FOURCC, 5u, buf,
                                   sizeof(buf), &result) == 0;
   CHECK(ok);

   /* 名字偏移越界与名字没有结尾 0。 */
   buf[8 + 8u + 4u] = 0xf0;
   buf[8 + 8u + 5u] = 0xff;
   buf[8 + 8u + 6u] = 0xff;
   buf[8 + 8u + 7u] = 0xff;
   ok = d3d12_dxbc_signature_read(buf, size, back, 1u, &back_count, &result) ==
        0;
   CHECK(!ok);
   CHECK(reason_has(result.reason, "name offset"));
   ok = d3d12_dxbc_signature_write(entries, 1u, D3D12_ISG1_FOURCC, 5u, buf,
                                   sizeof(buf), &result) == 0;
   CHECK(ok);
   for (i = size - 4u; i < size; i++)
      buf[i] = 0xabu; /* 抹掉结尾 0（SV_Position 12 字节落在最后 4 字节里） */
   ok = d3d12_dxbc_signature_read(buf, size, back, 1u, &back_count, &result) ==
        0;
   CHECK(!ok);
   CHECK(reason_has(result.reason, "no terminating 0"));
   printf("read rejects: tag, size, bounds, name offset and terminator ok\n");
}

int
main(void)
{
   case_corpus();
   case_entry_counts();
   case_system_values();
   case_naming();
   case_fields();
   case_read_rejects();
   if (fails != 0) {
      fprintf(stderr, "d3d12_dxbc_signature_test: %d failures\n", fails);
      return 1;
   }
   printf("d3d12_dxbc_signature_test: ok\n");
   return 0;
}
