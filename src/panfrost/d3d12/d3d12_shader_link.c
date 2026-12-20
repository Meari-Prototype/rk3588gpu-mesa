/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 阶段链接的实现（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/linkage/）。
 *
 * 输入与输出的口径见 d3d12_shader_link.h。各份键按下面的规则填：
 * - 一张表里的一项对应 DDI 签名副本里的一项，次序与副本相同；
 * - 用户语义：位置号取寄存器号，分量号取掩码里最低的置位（x 为 0）。D3D 规定
 *   两级之间按寄存器直连（"a value written to o3 always goes to v3"，D3D11.3
 *   功能规范 4.4.3.2），DDI 条目的 Mask 是元素占的分量（d3d12umddi.h 的
 *   D3D12DDIARG_SIGNATURE_ENTRY_0012），最低置位就是 DXIL 元数据的起始列；翻译库
 *   不装阶段输入输出回调时按起始行与起始列定位置号与分量号（dxil-spirv 的
 *   dxil_converter.cpp 阶段输入与输出两处），两者因此相同；
 * - 补丁常量表的用户量：位置号取寄存器号加补丁位置偏移。偏移按外壳控制点输出
 *   签名里"寄存器 + 1"的最大值算，与翻译库对外壳段自动算出的是同一个数
 *   （dxil-spirv 的 auto patch location：起始行加行数的最大值；控制点输出的
 *   用户量、SV_Position 都占一行，DDI 条目一行一项）；补丁常量的用户量在 SPIR-V
 *   里与控制点变量共用位置号空间，翻译库对它们发起始行加偏移（dxil_converter.cpp
 *   的 emit_patch_variables），这里算出的位置号与分量号因此也相同；
 * - 系统值（SystemValue 非 0）与不占寄存器的项（Register 为 0xffffffff，像素
 *   输入里的 SV_SampleIndex；补丁常量表里的细分因子与内因子）：翻译库发 Vulkan
 *   的内建变量，不经位置号，键里的位置号与分量记 0，也不参加"上一段没写的
 *   输入"的判断；
 * - 消费者（几何的输入或像素的输入）在上一段的输出里没有同一寄存器的项、或同一
 *   寄存器的输出掩码不覆盖它的掩码时，D3D 规定取值未定义（同一节："the missing
 *   data is undefined"），驱动不补值，写一行日志并计数。链接次序顶点→外壳→域
 *   →几何→像素：外壳的控制点输入对顶点输出，域的控制点输入对外壳的控制点输出，
 *   域的补丁常量输入对外壳的补丁常量输出，几何输入对域输出，像素输入对几何输出
 *   或（没有几何段时）域输出；没有外壳与域段时按三段链"顶点→（几何）→像素"。
 *
 * 拒绝的原因写进 out->reason 并写一行日志；同一类原因只在第一次写出全文。
 *
 * 网格管线的链接是"网格→像素"：网格段没有输入，顶点输出组进网格键的 output、
 * 图元输出组进 patch（两组的寄存器号各自从 0 起编）；像素段的输入按寄存器号与
 * 掩码依次对图元组与顶点组，对到图元组的项记进 primitive_inputs 的位图，供编译
 * 入口把它们标成 per_primitive。DDI 签名条目没有语义名字段，对位沿用五段链接的
 * 寄存器直连规则（见 link_mesh_pixel_inputs 上方的注释）。
 *
 * 文档：D12-GSH-LINK
 */

#include "d3d12_shader_link.h"

#include "d3d12_dxil_program.h"
#include "d3d12_log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* 一张表的项数上限，也是 D3D 一个阶段的输入或输出寄存器上限。 */
#define LINK_MAX_IO D3D12_GFX_SHADER_KEY_MAX_IO

/* 原因串里一份哈希的十六进制长度，加结尾的 0。 */
#define LINK_HASH_HEX 33u

/* 不占寄存器的签名元素在 DDI 签名副本里的寄存器号（开发板实测：像素输入
 * SV_SampleIndex 的 Register 是 0xffffffff）。 */
#define LINK_NO_REGISTER 0xffffffffu

/* SV_PrimitiveID 的系统值编号（D3D10_SB_NAME_PRIMITIVE_ID，与 d3d12_so_rules.h 的
 * D3D12_SO_SV_PRIMITIVE_ID 同一个数）。网格段把它当图元输出写出，像素段读到的
 * 是每图元的一份。 */
#define LINK_SYSTEM_VALUE_PRIMITIVE_ID 7u

/* 掩码里最低的置位，即 Vulkan 的分量号。掩码为 0 时返回 0。 */
static unsigned
link_first_bit(unsigned mask)
{
   unsigned bit = 0;

   mask &= 0xfu;
   while (mask != 0 && (mask & 1u) == 0) {
      mask >>= 1;
      bit++;
   }
   return bit;
}

/* 把 16 字节哈希写成 32 位小写十六进制，用于日志。 */
static void
link_hash_hex(const unsigned char hash[D3D12_DXIL_SHADER_HASH_BYTES],
              char *out, size_t out_size)
{
   unsigned i;
   size_t used = 0;

   if (out_size == 0)
      return;
   out[0] = '\0';
   if (hash == NULL)
      return;
   for (i = 0; i < D3D12_DXIL_SHADER_HASH_BYTES && used + 2 < out_size; i++) {
      int n = snprintf(out + used, out_size - used, "%02x", hash[i]);

      if (n < 0)
         break;
      used += (size_t)n;
   }
}

/* 一项 DDI 签名条目是否由翻译库发内建变量：带系统值的条目，以及不占寄存器的
 * 条目（没有寄存器号就没有位置号可给）。 */
static bool
link_entry_is_builtin(const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry)
{
   return (unsigned)entry->SystemValue != 0 ||
          (unsigned)entry->Register == LINK_NO_REGISTER;
}

/* 把一项 DDI 签名条目写进键里的一行。 */
static void
link_fill_io(struct d3d12_gfx_shader_io *io,
             const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry)
{
   unsigned mask = (unsigned)entry->Mask & 0xfu;

   memset(io, 0, sizeof(*io));
   io->system_value = (unsigned)entry->SystemValue;
   io->reg = (unsigned)entry->Register;
   io->mask = mask;
   io->register_component_type = (unsigned)entry->RegisterComponentType;
   io->min_precision = (unsigned)entry->MinPrecision;
   if (!link_entry_is_builtin(entry)) {
      io->location = (unsigned)entry->Register;
      io->component = link_first_bit(mask);
   }
}

/* 一项消费者输入是否由生产者输出提供：同一寄存器，且输入的掩码是某个输出
 * 掩码的子集。D3D 按寄存器号连接两级，分量按掩码逐位对应。 */
static bool
link_is_provided(const struct d3d12_gfx_shader_io *outputs, unsigned count,
                 const struct d3d12_gfx_shader_io *input)
{
   unsigned i;

   for (i = 0; i < count; i++) {
      if (outputs[i].system_value != 0 || outputs[i].reg != input->reg)
         continue;
      if ((input->mask & ~outputs[i].mask & 0xfu) == 0)
         return true;
   }
   return false;
}

/* 写拒绝原因并返回它的指针。key 是这一类原因的计数键（字符串常量）。 */
static const char *
link_reject(struct d3d12_shader_link_result *out, const char *key,
            const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(out->reason_text, sizeof(out->reason_text), fmt, ap);
   va_end(ap);
   out->reason_text[sizeof(out->reason_text) - 1] = '\0';
   out->reason = out->reason_text;
   d3d12_log_once("d3d12_shader_link_gfx", key,
                  "d3d12_shader_link: graphics shader link rejected: %s",
                  out->reason);
   return out->reason;
}

/* 一份消费者的输入表：逐项填进 table，并按生产者的输出表统计对上与没有的
 * 条数。没有的项写一行日志（原因是取值未定义）。entries 与 count 是消费者
 * 这一侧的签名条目（控制点输入，或补丁常量一段的补丁常量输入）；
 * location_offset 加在用户量的位置号上（补丁常量一段是外壳的补丁位置偏移，
 * 其余段是 0）；producer 与 consumer_name 是日志里的阶段名，key 是这一类
 * 日志的计数键。 */
static void
link_consumer_inputs(const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entries,
                     unsigned count,
                     const struct d3d12_gfx_shader_io *outputs,
                     unsigned output_count, unsigned location_offset,
                     const char *producer, const char *producer_hash,
                     const char *consumer_name, const char *consumer_hash,
                     struct d3d12_gfx_shader_io *table, const char *key,
                     unsigned *linked, unsigned *unwritten)
{
   unsigned i;

   for (i = 0; i < count; i++) {
      const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry = &entries[i];
      struct d3d12_gfx_shader_io *io = &table[i];

      link_fill_io(io, entry);
      if (link_entry_is_builtin(entry))
         continue;
      io->location += location_offset;
      if (link_is_provided(outputs, output_count, io)) {
         (*linked)++;
      } else {
         (*unwritten)++;
         d3d12_log_once("d3d12_shader_link_gfx", key,
                        "d3d12_shader_link: %s input %u at register %u mask "
                        "0x%x has no %s output (%s hash %s, %s hash %s); its "
                        "value is undefined by the D3D rule, the driver does "
                        "not fill it",
                        consumer_name, i, io->reg, io->mask, producer,
                        producer, producer_hash, consumer_name, consumer_hash);
      }
   }
}

/* 外壳段的补丁位置偏移：控制点输出签名里"寄存器 + 1"的最大值，没有控制点
 * 输出时为 0。与翻译库对外壳段自动算出的是同一个数（dxil-spirv 的 auto patch
 * location：起始行加行数的最大值；DDI 条目一行一项）。不占寄存器的项没有
 * 起始行，不计。 */
static unsigned
link_patch_location_offset(const struct d3d12_shader_info *hull)
{
   unsigned offset = 0;
   unsigned i;

   for (i = 0; i < hull->output_count; i++) {
      unsigned reg = (unsigned)hull->output_signature[i].Register;

      if (reg == LINK_NO_REGISTER)
         continue;
      if (reg + 1u > offset)
         offset = reg + 1u;
   }
   return offset;
}

/* 网格管线的"网格→像素"链接：网格段的顶点输出组与图元输出组合起来对像素段的
 * 输入。D3D12DDIARG_SIGNATURE_ENTRY_0012 没有语义名字段（d3d12umddi.h 第
 * 2089～2098 行只有系统值、寄存器、掩码、流、分量类型与精度六项），前端拿不到
 * 语义名，因此对位按寄存器号与掩码做，沿用五段链接的寄存器直连规则。翻译库也不
 * 装阶段输入输出回调（d3d12_shader_dxil.c：只装顶点输入回调），
 * 位置号与分量号由 DXIL 元数据的起始行与起始列决定，与本函数按寄存器号与掩码算
 * 出的位置号与分量号一致，两侧都不经语义名。
 *
 * 局限：网格段的顶点输出组与图元输出组的寄存器号各自从 0 起编，两组可能在同一
 * 寄存器上放不同的语义。本函数先查图元组、再查顶点组：像素段读的是顶点组的语义
 * 而图元组恰有同号不同语义的一项时，这一项被误标成每图元。现有语料的网格段与像
 * 素段在各组用到的寄存器不同，不触发。
 *
 * 像素段读的图元号（SV_PrimitiveID）按图元取值：网格段把它当图元输出写出，像素
 * 段读到的就是本图元那一份，因此同样记进每图元的位图。其余系统值（Position、
 * 层号一类）由光栅器提供，不计入对位统计。 */
static void
link_mesh_pixel_inputs(const struct d3d12_shader_info *pixel,
                       const char *ms_hash, const char *ps_hash,
                       struct d3d12_shader_link_result *out)
{
   unsigned i;

   for (i = 0; i < pixel->input_count; i++) {
      const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry = &pixel->input_signature[i];
      struct d3d12_gfx_shader_io *io = &out->pixel.input[i];

      link_fill_io(io, entry);
      if (link_entry_is_builtin(entry)) {
         if ((unsigned)entry->SystemValue == LINK_SYSTEM_VALUE_PRIMITIVE_ID)
            out->primitive_inputs |= 1u << i;
         continue;
      }

      if (link_is_provided(out->mesh.patch, out->mesh.patch_count, io)) {
         out->primitive_inputs |= 1u << i;
         out->linked_primitive_inputs++;
         out->linked_inputs++;
      } else if (link_is_provided(out->mesh.output, out->mesh.output_count, io)) {
         out->linked_inputs++;
      } else {
         out->unwritten_inputs++;
         d3d12_log_once("d3d12_shader_link_gfx", "pixel input without mesh output",
                        "d3d12_shader_link: pixel input %u at register %u mask "
                        "0x%x has no mesh output (mesh hash %s, pixel hash %s); "
                        "its value is undefined by the D3D rule, the driver does "
                        "not fill it",
                        i, io->reg, io->mask, ms_hash, ps_hash);
      }
   }
   out->pixel.input_count = pixel->input_count;
}

/* 网格管线的各份键与统计。调用时 vertex、外壳、域与几何段都已核对为空。 */
static const char *
link_gfx_mesh(const struct d3d12_shader_info *task,
              const struct d3d12_shader_info *mesh,
              const struct d3d12_shader_info *pixel,
              struct d3d12_shader_link_result *out)
{
   char ts_hash[LINK_HASH_HEX];
   char ms_hash[LINK_HASH_HEX];
   char ps_hash[LINK_HASH_HEX];
   unsigned i;

   if (mesh->kind != D3D12_DXIL_SHADER_MESH) {
      return link_reject(out, "mesh kind",
                         "graphics shader link: mesh shader kind=%u is not "
                         "mesh (13)", mesh->kind);
   }
   if (task != NULL && task->kind != D3D12_DXIL_SHADER_AMPLIFICATION) {
      return link_reject(out, "task kind",
                         "graphics shader link: task shader kind=%u is not "
                         "amplification (14)", task->kind);
   }
   if (pixel != NULL && pixel->kind != D3D12_DXIL_SHADER_PIXEL) {
      return link_reject(out, "pixel kind",
                         "graphics shader link: pixel shader kind=%u is not "
                         "pixel (0)", pixel->kind);
   }

   link_hash_hex(task != NULL ? task->hash.Hash : NULL, ts_hash,
                 sizeof(ts_hash));
   link_hash_hex(mesh->hash.Hash, ms_hash, sizeof(ms_hash));
   link_hash_hex(pixel != NULL ? pixel->hash.Hash : NULL, ps_hash,
                 sizeof(ps_hash));
   if (task == NULL)
      snprintf(ts_hash, sizeof(ts_hash), "(none)");
   if (pixel == NULL)
      snprintf(ps_hash, sizeof(ps_hash), "(none)");

   /* 一个阶段最多 32 个输入或输出寄存器：网格段的两个输出组各自按这个上限核对，
    * 像素段的输入表同样。 */
   if (mesh->output_count > LINK_MAX_IO) {
      return link_reject(out, "mesh output table full",
                         "graphics shader link: mesh vertex output signature "
                         "has %u entries, which exceeds %u (mesh hash %s, pixel "
                         "hash %s)", mesh->output_count, LINK_MAX_IO, ms_hash,
                         ps_hash);
   }
   if (mesh->primitive_count > LINK_MAX_IO) {
      return link_reject(out, "mesh primitive table full",
                         "graphics shader link: mesh primitive output signature "
                         "has %u entries, which exceeds %u (mesh hash %s, pixel "
                         "hash %s)", mesh->primitive_count, LINK_MAX_IO, ms_hash,
                         ps_hash);
   }
   if (task != NULL &&
       (task->input_count > LINK_MAX_IO || task->output_count > LINK_MAX_IO)) {
      return link_reject(out, "task table full",
                         "graphics shader link: task input signature has %u "
                         "entries and its output signature %u, which exceeds %u "
                         "(task hash %s, mesh hash %s)", task->input_count,
                         task->output_count, LINK_MAX_IO, ts_hash, ms_hash);
   }
   if (pixel != NULL && pixel->input_count > LINK_MAX_IO) {
      return link_reject(out, "pixel table full",
                         "graphics shader link: pixel input signature has %u "
                         "entries, which exceeds %u (mesh hash %s, pixel hash "
                         "%s)", pixel->input_count, LINK_MAX_IO, ms_hash, ps_hash);
   }

   /* 任务段的键：放大段的输入与输出两组签名（payload 在输出组，运行时一般给
    * 0 项）。 */
   if (task != NULL) {
      for (i = 0; i < task->input_count; i++)
         link_fill_io(&out->task.input[i], &task->input_signature[i]);
      out->task.input_count = task->input_count;
      for (i = 0; i < task->output_count; i++)
         link_fill_io(&out->task.output[i], &task->output_signature[i]);
      out->task.output_count = task->output_count;
   }

   /* 网格段的键：顶点输出组进 output，图元输出组进 patch（两组的寄存器号各自
    * 从 0 起编，翻译库按 MeshShader.md 的连接规则把图元组的位置号接在顶点组
    * 之后，D3D12 前端的编译按同一顺序发）。 */
   for (i = 0; i < mesh->output_count; i++)
      link_fill_io(&out->mesh.output[i], &mesh->output_signature[i]);
   out->mesh.output_count = mesh->output_count;
   for (i = 0; i < mesh->primitive_count; i++)
      link_fill_io(&out->mesh.patch[i], &mesh->primitive_signature[i]);
   out->mesh.patch_count = mesh->primitive_count;

   if (pixel != NULL)
      link_mesh_pixel_inputs(pixel, ms_hash, ps_hash, out);

   out->reason = NULL;
   out->reason_text[0] = '\0';
   return NULL;
}

/* 五份着色器的 DDI 签名算出各段的变体键，链接次序顶点→外壳→域→几何→像素。 */
const char *
d3d12_shader_link_gfx_stages(const struct d3d12_shader_link_gfx_stages_input *in,
                             struct d3d12_shader_link_result *out)
{
   char vs_hash[LINK_HASH_HEX];
   char hs_hash[LINK_HASH_HEX];
   char ds_hash[LINK_HASH_HEX];
   char gs_hash[LINK_HASH_HEX];
   char ps_hash[LINK_HASH_HEX];
   const struct d3d12_shader_info *vertex;
   const struct d3d12_shader_info *task;
   const struct d3d12_shader_info *mesh;
   const struct d3d12_shader_info *hull;
   const struct d3d12_shader_info *domain;
   const struct d3d12_shader_info *geometry;
   const struct d3d12_shader_info *pixel;
   const struct d3d12_gfx_shader_io *next_outputs;
   unsigned next_output_count;
   const char *next_output_name;
   const char *next_output_hash;
   unsigned patch_offset = 0;
   unsigned i;

   if (out == NULL)
      return "output=NULL";
   if (in == NULL)
      return "input=NULL";
   vertex = in->vertex;
   task = in->task;
   mesh = in->mesh;
   hull = in->hull;
   domain = in->domain;
   geometry = in->geometry;
   pixel = in->pixel;

   memset(out, 0, sizeof(*out));
   d3d12_gfx_shader_key_init(&out->vertex, D3D12_GFX_SHADER_VERTEX,
                             in->point_topology);
   d3d12_gfx_shader_key_init(&out->task, D3D12_GFX_SHADER_TASK,
                             in->point_topology);
   d3d12_gfx_shader_key_init(&out->mesh, D3D12_GFX_SHADER_MESH,
                             in->point_topology);
   d3d12_gfx_shader_key_init(&out->hull, D3D12_GFX_SHADER_HULL,
                             in->point_topology);
   d3d12_gfx_shader_key_init(&out->domain, D3D12_GFX_SHADER_DOMAIN,
                             in->point_topology);
   d3d12_gfx_shader_key_init(&out->geometry, D3D12_DXIL_SHADER_GEOMETRY,
                             in->point_topology);
   d3d12_gfx_shader_key_init(&out->pixel, D3D12_GFX_SHADER_PIXEL,
                             in->point_topology);
   out->has_pixel = pixel != NULL;
   out->has_geometry = geometry != NULL;
   out->has_tessellation = hull != NULL && domain != NULL;
   out->has_mesh = mesh != NULL;
   out->has_task = task != NULL;

   /* 网格管线：网格段必须有，顶点、外壳、域与几何段必须为空，任务段可空。 */
   if (mesh != NULL) {
      if (vertex != NULL || hull != NULL || domain != NULL || geometry != NULL) {
         return link_reject(out, "mesh with other stages",
                            "graphics shader link: mesh stage given with vertex "
                            "%s, hull %s, domain %s, geometry %s; a mesh "
                            "pipeline has no vertex, hull, domain or geometry "
                            "stage",
                            vertex != NULL ? "given" : "NULL",
                            hull != NULL ? "given" : "NULL",
                            domain != NULL ? "given" : "NULL",
                            geometry != NULL ? "given" : "NULL");
      }
      return link_gfx_mesh(task, mesh, pixel, out);
   }
   if (task != NULL) {
      return link_reject(out, "task without mesh",
                         "graphics shader link: task (amplification) shader "
                         "given without a mesh shader");
   }
   if (vertex == NULL)
      return link_reject(out, "vertex shader",
                         "graphics shader link: hVertexShader=NULL");
   if (vertex->kind != D3D12_DXIL_SHADER_VERTEX) {
      return link_reject(out, "vertex kind",
                         "graphics shader link: vertex shader kind=%u is not "
                         "vertex (1)", vertex->kind);
   }
   if ((hull != NULL) != (domain != NULL)) {
      return link_reject(out, "hull domain pairing",
                         "graphics shader link: hull and domain stages must be "
                         "given together (hull=%s, domain=%s)",
                         hull != NULL ? "given" : "NULL",
                         domain != NULL ? "given" : "NULL");
   }
   if (hull != NULL && hull->kind != D3D12_DXIL_SHADER_HULL) {
      return link_reject(out, "hull kind",
                         "graphics shader link: hull shader kind=%u is not "
                         "hull (3)", hull->kind);
   }
   if (domain != NULL && domain->kind != D3D12_DXIL_SHADER_DOMAIN) {
      return link_reject(out, "domain kind",
                         "graphics shader link: domain shader kind=%u is not "
                         "domain (4)", domain->kind);
   }
   if (geometry != NULL && geometry->kind != D3D12_DXIL_SHADER_GEOMETRY) {
      return link_reject(out, "geometry kind",
                         "graphics shader link: geometry shader kind=%u is not "
                         "geometry (2)", geometry->kind);
   }
   if (pixel != NULL && pixel->kind != D3D12_DXIL_SHADER_PIXEL) {
      return link_reject(out, "pixel kind",
                         "graphics shader link: pixel shader kind=%u is not "
                         "pixel (0)", pixel->kind);
   }
   link_hash_hex(vertex->hash.Hash, vs_hash, sizeof(vs_hash));
   link_hash_hex(hull != NULL ? hull->hash.Hash : NULL, hs_hash,
                 sizeof(hs_hash));
   link_hash_hex(domain != NULL ? domain->hash.Hash : NULL, ds_hash,
                 sizeof(ds_hash));
   link_hash_hex(geometry != NULL ? geometry->hash.Hash : NULL, gs_hash,
                 sizeof(gs_hash));
   link_hash_hex(pixel != NULL ? pixel->hash.Hash : NULL, ps_hash,
                 sizeof(ps_hash));
   if (hull == NULL)
      snprintf(hs_hash, sizeof(hs_hash), "(none)");
   if (domain == NULL)
      snprintf(ds_hash, sizeof(ds_hash), "(none)");
   if (geometry == NULL)
      snprintf(gs_hash, sizeof(gs_hash), "(none)");
   if (pixel == NULL)
      snprintf(ps_hash, sizeof(ps_hash), "(none)");

   /* 一个阶段最多 32 个输入或输出寄存器，表按这个上限定长。 */
   if (vertex->output_count > LINK_MAX_IO) {
      return link_reject(out, "vertex table full",
                         "graphics shader link: vertex output signature has "
                         "%u entries, which exceeds %u (vs hash %s, hs hash %s, "
                         "ds hash %s, gs hash %s, ps hash %s)",
                         vertex->output_count, LINK_MAX_IO, vs_hash, hs_hash,
                         ds_hash, gs_hash, ps_hash);
   }
   if (hull != NULL) {
      if (hull->input_count > LINK_MAX_IO) {
         return link_reject(out, "hull input table full",
                            "graphics shader link: hull input signature has "
                            "%u entries, which exceeds %u (vs hash %s, hs hash "
                            "%s, ds hash %s, gs hash %s, ps hash %s)",
                            hull->input_count, LINK_MAX_IO, vs_hash, hs_hash,
                            ds_hash, gs_hash, ps_hash);
      }
      if (hull->output_count > LINK_MAX_IO) {
         return link_reject(out, "hull output table full",
                            "graphics shader link: hull output signature has "
                            "%u entries, which exceeds %u (vs hash %s, hs hash "
                            "%s, ds hash %s, gs hash %s, ps hash %s)",
                            hull->output_count, LINK_MAX_IO, vs_hash, hs_hash,
                            ds_hash, gs_hash, ps_hash);
      }
      if (hull->patch_count > LINK_MAX_IO) {
         return link_reject(out, "hull patch table full",
                            "graphics shader link: hull patch constant "
                            "signature has %u entries, which exceeds %u (vs "
                            "hash %s, hs hash %s, ds hash %s, gs hash %s, ps "
                            "hash %s)", hull->patch_count, LINK_MAX_IO,
                            vs_hash, hs_hash, ds_hash, gs_hash, ps_hash);
      }
      if (domain->input_count > LINK_MAX_IO) {
         return link_reject(out, "domain input table full",
                            "graphics shader link: domain input signature has "
                            "%u entries, which exceeds %u (vs hash %s, hs hash "
                            "%s, ds hash %s, gs hash %s, ps hash %s)",
                            domain->input_count, LINK_MAX_IO, vs_hash, hs_hash,
                            ds_hash, gs_hash, ps_hash);
      }
      if (domain->output_count > LINK_MAX_IO) {
         return link_reject(out, "domain output table full",
                            "graphics shader link: domain output signature has "
                            "%u entries, which exceeds %u (vs hash %s, hs hash "
                            "%s, ds hash %s, gs hash %s, ps hash %s)",
                            domain->output_count, LINK_MAX_IO, vs_hash, hs_hash,
                            ds_hash, gs_hash, ps_hash);
      }
      if (domain->patch_count > LINK_MAX_IO) {
         return link_reject(out, "domain patch table full",
                            "graphics shader link: domain patch constant "
                            "signature has %u entries, which exceeds %u (vs "
                            "hash %s, hs hash %s, ds hash %s, gs hash %s, ps "
                            "hash %s)", domain->patch_count, LINK_MAX_IO,
                            vs_hash, hs_hash, ds_hash, gs_hash, ps_hash);
      }
   }
   if (geometry != NULL) {
      if (geometry->input_count > LINK_MAX_IO) {
         return link_reject(out, "geometry input table full",
                            "graphics shader link: geometry input signature "
                            "has %u entries, which exceeds %u (vs hash %s, hs "
                            "hash %s, ds hash %s, gs hash %s, ps hash %s)",
                            geometry->input_count, LINK_MAX_IO, vs_hash,
                            hs_hash, ds_hash, gs_hash, ps_hash);
      }
      if (geometry->output_count > LINK_MAX_IO) {
         return link_reject(out, "geometry output table full",
                            "graphics shader link: geometry output signature "
                            "has %u entries, which exceeds %u (vs hash %s, hs "
                            "hash %s, ds hash %s, gs hash %s, ps hash %s)",
                            geometry->output_count, LINK_MAX_IO, vs_hash,
                            hs_hash, ds_hash, gs_hash, ps_hash);
      }
   }
   if (pixel != NULL && pixel->input_count > LINK_MAX_IO) {
      return link_reject(out, "pixel table full",
                         "graphics shader link: pixel input signature has "
                         "%u entries, which exceeds %u (vs hash %s, hs hash %s, "
                         "ds hash %s, gs hash %s, ps hash %s)",
                         pixel->input_count, LINK_MAX_IO, vs_hash, hs_hash,
                         ds_hash, gs_hash, ps_hash);
   }

   for (i = 0; i < vertex->output_count; i++)
      link_fill_io(&out->vertex.output[i], &vertex->output_signature[i]);
   out->vertex.output_count = vertex->output_count;

   /* 有外壳与域段时先链"顶点→外壳→域"：外壳的控制点输入对顶点输出，外壳的
    * 控制点输出与补丁常量输出进外壳键，域的控制点输入对外壳的控制点输出、
    * 补丁常量输入对外壳的补丁常量输出，补丁常量的位置号加补丁位置偏移。 */
   if (hull != NULL && domain != NULL) {
      patch_offset = link_patch_location_offset(hull);
      out->patch_location_offset = patch_offset;

      link_consumer_inputs(hull->input_signature, hull->input_count,
                           out->vertex.output, out->vertex.output_count,
                           0, "vertex", vs_hash, "hull", hs_hash,
                           out->hull.input, "hull input without vertex output",
                           &out->linked_hull_inputs, &out->unwritten_hull_inputs);
      out->hull.input_count = hull->input_count;
      for (i = 0; i < hull->output_count; i++)
         link_fill_io(&out->hull.output[i], &hull->output_signature[i]);
      out->hull.output_count = hull->output_count;
      /* 外壳的补丁常量输出表：全部条目进键，用户量的位置号加偏移。 */
      for (i = 0; i < hull->patch_count; i++) {
         link_fill_io(&out->hull.patch[i], &hull->patch_signature[i]);
         if (!link_entry_is_builtin(&hull->patch_signature[i]))
            out->hull.patch[i].location += patch_offset;
      }
      out->hull.patch_count = hull->patch_count;

      link_consumer_inputs(domain->input_signature, domain->input_count,
                           out->hull.output, out->hull.output_count,
                           0, "hull", hs_hash, "domain", ds_hash,
                           out->domain.input, "domain input without hull output",
                           &out->linked_domain_inputs,
                           &out->unwritten_domain_inputs);
      out->domain.input_count = domain->input_count;
      for (i = 0; i < domain->output_count; i++)
         link_fill_io(&out->domain.output[i], &domain->output_signature[i]);
      out->domain.output_count = domain->output_count;
      /* 域的补丁常量输入表：消费者一侧的签名是补丁常量一组，生产者一侧是
       * 外壳的补丁常量输出，用户量的位置号加同一偏移；细分因子与内因子是
       * 系统值，不计入对位统计。 */
      link_consumer_inputs(domain->patch_signature, domain->patch_count,
                           out->hull.patch, out->hull.patch_count,
                           patch_offset, "hull", hs_hash, "domain patch",
                           ds_hash, out->domain.patch,
                           "patch input without hull output",
                           &out->linked_patch_inputs,
                           &out->unwritten_patch_inputs);
      out->domain.patch_count = domain->patch_count;

      next_outputs = out->domain.output;
      next_output_count = out->domain.output_count;
      next_output_name = "domain";
      next_output_hash = ds_hash;
   } else {
      next_outputs = out->vertex.output;
      next_output_count = out->vertex.output_count;
      next_output_name = "vertex";
      next_output_hash = vs_hash;
   }

   /* 几何的输入表：与上一段（域，没有外壳与域段时是顶点）的输出按寄存器号
    * 对上，位置号因此一致；上一段输出里没有的项取值未定义，仍按寄存器号给
    * 位置号。 */
   if (geometry != NULL) {
      link_consumer_inputs(geometry->input_signature, geometry->input_count,
                           next_outputs, next_output_count, 0,
                           next_output_name, next_output_hash, "geometry",
                           gs_hash, out->geometry.input,
                           hull != NULL ? "geometry input without domain output"
                                        : "geometry input without vertex output",
                           &out->linked_geometry_inputs,
                           &out->unwritten_geometry_inputs);
      out->geometry.input_count = geometry->input_count;
      for (i = 0; i < geometry->output_count; i++)
         link_fill_io(&out->geometry.output[i], &geometry->output_signature[i]);
      out->geometry.output_count = geometry->output_count;
      next_outputs = out->geometry.output;
      next_output_count = out->geometry.output_count;
      next_output_name = "geometry";
      next_output_hash = gs_hash;
   }

   /* 像素的输入表：与上一段（几何，没有几何段时是域或顶点）的输出按寄存器号
    * 对上。 */
   if (pixel != NULL) {
      link_consumer_inputs(pixel->input_signature, pixel->input_count,
                           next_outputs, next_output_count, 0,
                           next_output_name, next_output_hash, "pixel", ps_hash,
                           out->pixel.input,
                           hull != NULL
                              ? "pixel input without domain output"
                              : (geometry != NULL
                                    ? "pixel input without geometry output"
                                    : "pixel input without vertex output"),
                           &out->linked_inputs, &out->unwritten_inputs);
      out->pixel.input_count = pixel->input_count;
   }

   out->reason = NULL;
   out->reason_text[0] = '\0';
   return NULL;
}

const char *
d3d12_shader_link_gfx_with_geometry(const struct d3d12_shader_info *vertex,
                                    const struct d3d12_shader_info *geometry,
                                    const struct d3d12_shader_info *pixel,
                                    bool point_topology,
                                    struct d3d12_shader_link_result *out)
{
   struct d3d12_shader_link_gfx_stages_input in;

   memset(&in, 0, sizeof(in));
   in.vertex = vertex;
   in.geometry = geometry;
   in.pixel = pixel;
   in.point_topology = point_topology;
   return d3d12_shader_link_gfx_stages(&in, out);
}

const char *
d3d12_shader_link_gfx(const struct d3d12_shader_info *vertex,
                      const struct d3d12_shader_info *pixel,
                      bool point_topology,
                      struct d3d12_shader_link_result *out)
{
   return d3d12_shader_link_gfx_with_geometry(vertex, NULL, pixel,
                                              point_topology, out);
}
