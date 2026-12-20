/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DDI 签名条目合成 DXBC 签名部件（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-container/）。
 *
 * 格式与规则见 d3d12_dxbc_signature.h 的文件头与 design.md 的"签名部件的
 * 合成"一节。部件数据从头到尾是：条目数、保留双字（fxc 与翻译库都写 8，
 * 读回时忽略）、逐条条目（名字偏移相对数据起点，即部件头之后）、逐条条目
 * 的名字（以 0 结尾的字符串，紧随条目之后，不再对齐），数据按 4 字节对齐
 * 补 0xAB（fxc 的写法）。
 *
 * 文档：D12-GSH-DXBC
 */

#include "d3d12_dxbc_signature.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* 部件里的 D3D_NAME：系统值条目按 D3D10_SB_NAME 换成规范名与部件系统值。 */
struct d3d12_dxbc_sysval_name {
   unsigned ddi;         /* D3D10_SB_NAME 的取值（11～22 是单个细分因子） */
   unsigned chunk_value; /* 部件里记的组值（细分因子 6 个组，其余同值） */
   const char *name;     /* 规范名 */
};

static const struct d3d12_dxbc_sysval_name d3d12_dxbc_sysval_names[] = {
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
   /* 细分因子：DDI 交单个因子（四边形边 11～14、四边形内 15～16、三角形边
    * 17～19、三角形内 20、线细节 21、线密度 22），fxc 与翻译库把每组记成一
    * 个系统值、因子号进语义号（dxbc-spirv 的 resolveSignatureSysval）。边的
    * 四边形组与三角形组同名 SV_TessFactor，靠部件系统值区分域。 */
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
   /* 64～70 不在 D3D10_SB_NAME 里（运行时对像素输出交 0，见 design.md），
    * 按部件里的 D3D_NAME 原值收下，防御运行时直接交这些值的情形。 */
   { 64u, 64u, "SV_Target" },
   { 65u, 65u, "SV_Depth" },
   { 66u, 66u, "SV_Coverage" },
   { 67u, 67u, "SV_DepthGreaterEqual" },
   { 68u, 68u, "SV_DepthLessEqual" },
   { 69u, 69u, "SV_StencilRef" },
   { 70u, 70u, "SV_InnerCoverage" },
};

/* 非系统值条目的自定名。阶段之间按寄存器与分量对位，名字不进判等。 */
static const char d3d12_dxbc_sig_custom_name[] = "RKS";

/* 像素输出专有寄存器（oDepth、oMask、oStencilRef 等）在 DDI 条目里是
 * UNDEFINED 加寄存器 -1。名字按分量类型取最可能的一个；确切种类由令牌流
 * 的声明扫描给出，翻译库对这类条目不经签名声明（dxbc_io_map 的专用寄存器
 * 分路），名字不参与查找。 */
static const char d3d12_dxbc_sig_depth_name[] = "SV_Depth";
static const char d3d12_dxbc_sig_coverage_name[] = "SV_Coverage";
static const char d3d12_dxbc_sig_target_name[] = "SV_Target";

static int
d3d12_dxbc_sig_fail(struct d3d12_dxbc_signature_result *result, const char *fmt,
                    ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(result->reason_text, sizeof(result->reason_text), fmt, ap);
   va_end(ap);
   result->reason_text[sizeof(result->reason_text) - 1] = '\0';
   result->reason = result->reason_text;
   return -1;
}

/* 按标签取条目字节数：ISG1、OSG1、PSG1 带流号与最小精度，32 字节；ISGN、OSGN、
 * PCSG 两者都不带，24 字节；OSG5（几何着色器的流输出签名）带流号、不带最小精度，
 * 28 字节。 */
static int
d3d12_dxbc_sig_has_stream(unsigned fourcc)
{
   return fourcc == D3D12_ISG1_FOURCC || fourcc == D3D12_OSG1_FOURCC ||
          fourcc == D3D12_PSG1_FOURCC || fourcc == D3D12_OSG5_FOURCC;
}

static int
d3d12_dxbc_sig_has_precision(unsigned fourcc)
{
   return fourcc == D3D12_ISG1_FOURCC || fourcc == D3D12_OSG1_FOURCC ||
          fourcc == D3D12_PSG1_FOURCC;
}

static unsigned
d3d12_dxbc_sig_stride(unsigned fourcc)
{
   if (fourcc == D3D12_OSG5_FOURCC)
      return 28u;
   return d3d12_dxbc_sig_has_stream(fourcc) ? 32u : 24u;
}

/* 查 D3D10_SB_NAME 的规范名与部件系统值。表外取值返回 NULL。 */
static const struct d3d12_dxbc_sysval_name *
d3d12_dxbc_sig_sysval_lookup(unsigned ddi_value)
{
   size_t i;

   for (i = 0;
        i < sizeof(d3d12_dxbc_sysval_names) / sizeof(d3d12_dxbc_sysval_names[0]);
        i++) {
      if (d3d12_dxbc_sysval_names[i].ddi == ddi_value)
         return &d3d12_dxbc_sysval_names[i];
   }
   return NULL;
}

/* 声明掩码最低一位的分量号。掩码为 0 时记 0。 */
static unsigned
d3d12_dxbc_sig_first_component(unsigned mask_byte)
{
   unsigned nibble = mask_byte & 0xfu;
   unsigned i;

   for (i = 0; i < 4u; i++) {
      if (nibble & (1u << i))
         return i;
   }
   return 0u;
}

/* 第 i 条条目的名字。返回 NULL 时条目取自定名（非系统值的一般情形）。 */
static const char *
d3d12_dxbc_sig_entry_name(const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entries,
                          unsigned i, unsigned chunk_fourcc, unsigned kind)
{
   const struct d3d12_dxbc_sysval_name *sysval =
      d3d12_dxbc_sig_sysval_lookup(entries[i].SystemValue);

   /* 像素输出签名的 UNDEFINED 条目：目标寄存器（>= 0）取名 SV_Target，
    * 专有寄存器（-1）按分量类型取名（查证 2 的 fxc 实测：这类条目在 fxc
    * 的 OSGN 里系统值是 0，名字区分目标、深度与覆盖）。 */
   if (sysval == NULL) {
      if (chunk_fourcc == D3D12_OSG1_FOURCC && kind == 0u) {
         if ((int)entries[i].Register >= 0)
            return d3d12_dxbc_sig_target_name;
         if (entries[i].Register == 0xffffffffu &&
             entries[i].Mask == 0x1u &&
             entries[i].RegisterComponentType == 3u)
            return d3d12_dxbc_sig_depth_name;
         if (entries[i].Register == 0xffffffffu &&
             entries[i].Mask == 0x1u &&
             entries[i].RegisterComponentType == 1u)
            return d3d12_dxbc_sig_coverage_name;
      }
      return NULL;
   }
   return sysval->name;
}

/* 每条条目的名字与语义号。语义号：自定名条目按寄存器 × 4 + 声明掩码最低
 * 一位的分量号（寄存器 -1 记 0）；像素输出目标条目按寄存器（查证 2 的 fxc
 * 写法）；其余按同名条目的出现次序（细分因子的因子号、拆分寄存器的裁剪
 * 与剔除距离都落在这一条）。 */
int
d3d12_dxbc_signature_names(const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entries,
                           unsigned count, unsigned chunk_fourcc, unsigned kind,
                           char names[][D3D12_DXBC_SIGNATURE_NAME_MAX],
                           unsigned *indexes,
                           struct d3d12_dxbc_signature_result *result)
{
   unsigned occurrence[D3D12_DXBC_SIGNATURE_MAX_ENTRIES];
   unsigned fixed[D3D12_DXBC_SIGNATURE_MAX_ENTRIES]; /* 语义号不走出现次序 */
   unsigned i;
   unsigned j;

   if (result == NULL)
      return -1;
   memset(result, 0, sizeof(*result));
   if (chunk_fourcc != D3D12_ISG1_FOURCC && chunk_fourcc != D3D12_OSG1_FOURCC &&
       chunk_fourcc != D3D12_PSG1_FOURCC) {
      return d3d12_dxbc_sig_fail(
         result,
         "shader signature: chunk fourcc 0x%08x is not ISG1, OSG1 or PSG1",
         chunk_fourcc);
   }
   if (count > D3D12_DXBC_SIGNATURE_MAX_ENTRIES) {
      return d3d12_dxbc_sig_fail(
         result,
         "shader signature: entry count %u is above the %u-entry limit", count,
         (unsigned)D3D12_DXBC_SIGNATURE_MAX_ENTRIES);
   }
   if (count == 0)
      return 0;
   if (entries == NULL) {
      return d3d12_dxbc_sig_fail(
         result, "shader signature: entry array is NULL with %u entries",
         count);
   }
   if (names == NULL || indexes == NULL) {
      return d3d12_dxbc_sig_fail(
         result, "shader signature: name or index buffer is NULL with %u "
                 "entries", count);
   }

   for (i = 0; i < count; i++) {
      const char *name = d3d12_dxbc_sig_entry_name(entries, i, chunk_fourcc,
                                                   kind);

      occurrence[i] = 0u;
      if (name == NULL) {
         /* 自定名条目的语义号在第一遍就定下（寄存器 × 4 + 最低分量），
          * 不走出现次序。 */
         memcpy(names[i], d3d12_dxbc_sig_custom_name,
                sizeof(d3d12_dxbc_sig_custom_name));
         indexes[i] = ((int)entries[i].Register >= 0)
                         ? entries[i].Register * 4u +
                              d3d12_dxbc_sig_first_component(entries[i].Mask)
                         : 0u;
         fixed[i] = 1u;
         continue;
      }
      memcpy(names[i], name, strlen(name) + 1u);
      /* 像素输出目标条目（UNDEFINED、寄存器 0 以上）的语义号是寄存器本身，
       * 也不走出现次序（查证 2 的 fxc 写法）。 */
      if (chunk_fourcc == D3D12_OSG1_FOURCC && kind == 0u &&
          entries[i].SystemValue == 0u && (int)entries[i].Register >= 0) {
         indexes[i] = entries[i].Register;
         fixed[i] = 1u;
         continue;
      }
      fixed[i] = 0u;
   }

   /* 其余条目按同名条目的出现次序（细分因子的因子号、拆分寄存器的裁剪与
    * 剔除距离都落在这一条）。 */
   for (i = 0; i < count; i++) {
      if (fixed[i])
         continue;
      for (j = 0; j < i; j++) {
         if (!fixed[j] && strcmp(names[i], names[j]) == 0)
            occurrence[i]++;
      }
      indexes[i] = occurrence[i];
   }
   return 0;
}

int
d3d12_dxbc_signature_write(const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entries,
                           unsigned count, unsigned chunk_fourcc,
                           unsigned kind, unsigned char *buf, size_t cap,
                           struct d3d12_dxbc_signature_result *result)
{
   char names[D3D12_DXBC_SIGNATURE_MAX_ENTRIES][D3D12_DXBC_SIGNATURE_NAME_MAX];
   unsigned indexes[D3D12_DXBC_SIGNATURE_MAX_ENTRIES];
   unsigned stride;
   unsigned data_size;
   unsigned total_size;
   unsigned i;
   unsigned char *data;
   unsigned char *pos;

   memset(result, 0, sizeof(*result));

   if (chunk_fourcc != D3D12_ISG1_FOURCC && chunk_fourcc != D3D12_OSG1_FOURCC &&
       chunk_fourcc != D3D12_PSG1_FOURCC) {
      return d3d12_dxbc_sig_fail(
         result,
         "shader signature: chunk fourcc 0x%08x is not ISG1, OSG1 or PSG1",
         chunk_fourcc);
   }
   if (buf == NULL || result == NULL) {
      return d3d12_dxbc_sig_fail(result,
                                 "shader signature: buffer or result is NULL");
   }
   if (count > D3D12_DXBC_SIGNATURE_MAX_ENTRIES) {
      return d3d12_dxbc_sig_fail(
         result,
         "shader signature: entry count %u is above the %u-entry limit", count,
         (unsigned)D3D12_DXBC_SIGNATURE_MAX_ENTRIES);
   }
   if (entries == NULL && count > 0) {
      return d3d12_dxbc_sig_fail(
         result, "shader signature: entry array is NULL with %u entries",
         count);
   }

   /* 每条条目的字段核对放在写出之前：拒绝时一个字节都不写。 */
   for (i = 0; i < count; i++) {
      const D3D12DDIARG_SIGNATURE_ENTRY_0012 *e = &entries[i];

      if (e->Mask > 0xfu) {
         return d3d12_dxbc_sig_fail(
            result,
            "shader signature: entry %u mask=0x%02x is above 0x0f (4 LSBs "
            "are xyzw)",
            i, e->Mask);
      }
      /* SystemValue 为 0（UNDEFINED）是普通的非系统值条目，不是表外值。 */
      if (e->RegisterComponentType > 3u) {
         return d3d12_dxbc_sig_fail(
            result,
            "shader signature: entry %u component type %u is outside 0 "
            "(unknown) to 3 (float32)",
            i, e->RegisterComponentType);
      }
      if (e->MinPrecision != 0u && e->MinPrecision != 1u &&
          e->MinPrecision != 2u && e->MinPrecision != 4u &&
          e->MinPrecision != 5u) {
         return d3d12_dxbc_sig_fail(
            result,
            "shader signature: entry %u min precision %u is not 0, 1, 2, 4 "
            "or 5",
            i, e->MinPrecision);
      }
      if (e->SystemValue != 0u &&
          d3d12_dxbc_sig_sysval_lookup(e->SystemValue) == NULL) {
         return d3d12_dxbc_sig_fail(
            result,
            "shader signature: entry %u system value %u is outside the "
            "D3D10_SB_NAME values 0-25 and 64-70",
            i, e->SystemValue);
      }
   }

   /* 名字与语义号的规则只在一处（d3d12_dxbc_signature_names）。 */
   if (d3d12_dxbc_signature_names(entries, count, chunk_fourcc, kind, names,
                                  indexes, result) != 0)
      return -1;

   /* 数据大小：条目数与保留双字 8 字节加条目与名字；按 4 字节对齐补 0xAB
    * （fxc 的写法，部分放进容器时也在 4 字节边界）。 */
   stride = d3d12_dxbc_sig_stride(chunk_fourcc);
   data_size = 8u + stride * count;
   for (i = 0; i < count; i++)
      data_size += (unsigned)strlen(names[i]) + 1u;
   data_size = (data_size + 3u) & ~3u;
   total_size = 8u + data_size;
   if (total_size > D3D12_DXBC_SIGNATURE_MAX_SIZE) {
      return d3d12_dxbc_sig_fail(
         result,
         "shader signature: chunk needs %u bytes, above the %u-byte limit",
         total_size, (unsigned)D3D12_DXBC_SIGNATURE_MAX_SIZE);
   }
   if (cap < total_size) {
      return d3d12_dxbc_sig_fail(
         result, "shader signature: chunk needs %u bytes, capacity is %llu",
         total_size, (unsigned long long)cap);
   }

   /* 部件头：标签与数据大小。 */
   memcpy(buf, &chunk_fourcc, sizeof(chunk_fourcc));
   memcpy(buf + 4, &data_size, sizeof(data_size));

   /* 数据头：条目数与保留双字（写 8，与 fxc 及翻译库相同）。 */
   data = buf + 8;
   pos = data;
   memcpy(pos, &count, sizeof(count));
   {
      unsigned reserved = 8u;

      memcpy(pos + 4u, &reserved, sizeof(reserved));
   }
   pos = data + 8u;

   /* 全部条目先写（名字偏移先记 0），名字随后写在条目之后并回填偏移。 */
   for (i = 0; i < count; i++) {
      unsigned zero_offset = 0u;
      unsigned value;
      unsigned use_mask;
      unsigned mask;

      if (d3d12_dxbc_sig_has_stream(chunk_fourcc)) {
         /* Stream 在 DDI 结构里是一个字节，先升成双字再写（直接按双字长
          * memcpy 会把后面的填充与分量类型字节带进部件）。 */
         unsigned stream_value = entries[i].Stream;

         memcpy(pos, &stream_value, sizeof(stream_value));
         pos += 4u;
      }
      memcpy(pos, &zero_offset, sizeof(zero_offset));
      pos += 4u;
      memcpy(pos, &indexes[i], sizeof(indexes[i]));
      pos += 4u;
      {
         const struct d3d12_dxbc_sysval_name *sysval =
            d3d12_dxbc_sig_sysval_lookup(entries[i].SystemValue);

         value = (sysval != NULL) ? sysval->chunk_value : 0u;
      }
      memcpy(pos, &value, sizeof(value));
      pos += 4u;
      memcpy(pos, &entries[i].RegisterComponentType, sizeof(unsigned));
      pos += 4u;
      memcpy(pos, &entries[i].Register, sizeof(entries[i].Register));
      pos += 4u;
      /* 位 0～3 是声明掩码；位 8～11 输入侧记全部声明分量为已读，输出侧记
       * 声明之外的分量为未写（fxc 在两侧的含义，见 design.md）。 */
      use_mask = (chunk_fourcc == D3D12_ISG1_FOURCC) ? entries[i].Mask
                                                     : (~entries[i].Mask) & 0xfu;
      mask = entries[i].Mask | (use_mask << 8);
      memcpy(pos, &mask, sizeof(mask));
      pos += 4u;
      if (d3d12_dxbc_sig_has_precision(chunk_fourcc)) {
         memcpy(pos, &entries[i].MinPrecision, sizeof(unsigned));
         pos += 4u;
      }
   }

   /* 名字与回填：第 i 条条目的第 2 个双字（流号之后）是名字偏移，相对数据
    * 起点（部件头之后）；名字紧随全部条目之后，不再对齐。 */
   for (i = 0; i < count; i++) {
      unsigned char *entry_base = data + 8u + stride * i;
      unsigned char *name_offset_at =
         entry_base + (d3d12_dxbc_sig_has_stream(chunk_fourcc) ? 4u : 0u);
      unsigned length = (unsigned)strlen(names[i]) + 1u;
      unsigned offset = (unsigned)(pos - data);

      memcpy(name_offset_at, &offset, sizeof(offset));
      memcpy(pos, names[i], length);
      pos += length;
   }
   /* 4 字节对齐补 0xAB。 */
   while ((unsigned)(pos - data) < data_size)
      *pos++ = 0xabu;

   result->size = total_size;
   result->reason = NULL;
   return 0;
}

/* 读一个以 0 结尾的名字，放进 out（buf 有 D3D12_DXBC_SIGNATURE_NAME_MAX
 * 字节）。部件里没有结尾 0，或名字放不进缓冲时拒绝。 */
static int
d3d12_dxbc_sig_read_name(const unsigned char *chunk, size_t chunk_size,
                         size_t name_offset, char *out,
                         struct d3d12_dxbc_signature_result *result, unsigned i)
{
   size_t start = 8u + name_offset; /* 名字偏移相对数据起点，即部件头之后。 */
   size_t j;

   if (start >= chunk_size) {
      return d3d12_dxbc_sig_fail(
         result, "shader signature: entry %u name offset %llu is outside the "
                 "%llu-byte chunk",
         i, (unsigned long long)name_offset, (unsigned long long)chunk_size);
   }
   for (j = start; j < chunk_size; j++) {
      if (chunk[j] != 0u)
         continue;
      if (j - start >= D3D12_DXBC_SIGNATURE_NAME_MAX) {
         return d3d12_dxbc_sig_fail(
            result,
            "shader signature: entry %u name is %llu bytes, buffer holds %u",
            i, (unsigned long long)(j - start),
            (unsigned)D3D12_DXBC_SIGNATURE_NAME_MAX);
      }
      memcpy(out, chunk + start, j - start);
      out[j - start] = '\0';
      return 0;
   }
   return d3d12_dxbc_sig_fail(
      result,
      "shader signature: entry %u name has no terminating 0 in the chunk", i);
}

int
d3d12_dxbc_signature_read(const unsigned char *buf, size_t size,
                          struct d3d12_dxbc_sig_entry *entries, unsigned cap,
                          unsigned *count_out,
                          struct d3d12_dxbc_signature_result *result)
{
   unsigned fourcc;
   unsigned declared;
   unsigned count;
   unsigned stride;
   unsigned i;

   memset(result, 0, sizeof(*result));

   if (buf == NULL || count_out == NULL || result == NULL) {
      return d3d12_dxbc_sig_fail(
         result, "shader signature: buffer, count or result is NULL");
   }
   *count_out = 0;
   if (size < 16u) {
      return d3d12_dxbc_sig_fail(
         result,
         "shader signature: chunk is %llu bytes, smaller than the 8-byte "
         "header plus the entry count and the reserved dword",
         (unsigned long long)size);
   }
   memcpy(&fourcc, buf, sizeof(fourcc));
   if (fourcc != D3D12_ISGN_FOURCC && fourcc != D3D12_OSGN_FOURCC &&
       fourcc != D3D12_ISG1_FOURCC && fourcc != D3D12_OSG1_FOURCC &&
       fourcc != D3D12_PSG1_FOURCC && fourcc != D3D12_PCSG_FOURCC &&
       fourcc != D3D12_OSG5_FOURCC) {
      return d3d12_dxbc_sig_fail(
         result, "shader signature: chunk fourcc 0x%08x is not a signature "
                 "chunk",
         fourcc);
   }
   memcpy(&declared, buf + 4, sizeof(declared));
   if (declared + 8u != size) {
      return d3d12_dxbc_sig_fail(
         result,
         "shader signature: chunk header declares %u data bytes, %llu bytes "
         "given",
         declared, (unsigned long long)size);
   }
   memcpy(&count, buf + 8, sizeof(count));
   stride = d3d12_dxbc_sig_stride(fourcc);
   if (count > D3D12_DXBC_SIGNATURE_MAX_ENTRIES) {
      return d3d12_dxbc_sig_fail(
         result,
         "shader signature: entry count %u is above the %u-entry limit", count,
         (unsigned)D3D12_DXBC_SIGNATURE_MAX_ENTRIES);
   }
   if (8u + stride * count > declared) {
      return d3d12_dxbc_sig_fail(
         result,
         "shader signature: %u entries need %u bytes, the chunk declares %u",
         count, 8u + stride * count, declared);
   }
   if (count > cap) {
      return d3d12_dxbc_sig_fail(
         result, "shader signature: entry count %u is above the %u-entry "
                 "buffer",
         count, cap);
   }
   if (entries == NULL && cap > 0) {
      return d3d12_dxbc_sig_fail(
         result, "shader signature: entry buffer is NULL with %u-entry "
                 "capacity",
         cap);
   }

   for (i = 0; i < count; i++) {
      const unsigned char *entry = buf + 8u + 8u + stride * i;
      struct d3d12_dxbc_sig_entry *out = &entries[i];
      unsigned name_offset = 0u;
      unsigned pos = 0u;

      memset(out, 0, sizeof(*out));
      if (d3d12_dxbc_sig_has_stream(fourcc)) {
         memcpy(&out->stream, entry + pos, sizeof(out->stream));
         pos += 4u;
      }
      memcpy(&name_offset, entry + pos, sizeof(name_offset));
      pos += 4u;
      memcpy(&out->semantic_index, entry + pos, sizeof(out->semantic_index));
      pos += 4u;
      memcpy(&out->system_value, entry + pos, sizeof(out->system_value));
      pos += 4u;
      memcpy(&out->component_type, entry + pos, sizeof(out->component_type));
      pos += 4u;
      memcpy(&out->register_index, entry + pos, sizeof(out->register_index));
      pos += 4u;
      memcpy(&out->mask, entry + pos, sizeof(out->mask));
      pos += 4u;
      if (d3d12_dxbc_sig_has_precision(fourcc))
         memcpy(&out->min_precision, entry + pos, sizeof(out->min_precision));
      if (d3d12_dxbc_sig_read_name(buf, size, name_offset, out->name, result,
                                   i) != 0)
         return -1;
   }

   *count_out = count;
   result->reason = NULL;
   return 0;
}
