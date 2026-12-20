/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 * 文档：D12-GTS-SO
 */

/*
 * 流输出规则头的单测（meson test，套件 d3d12，名称 D12-GTS-SO (rules)；框架约定
 * 见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 只 include d3d12_so_rules.h 逐值输入，用例与用例表逐行对应：
 *   - 常量：七项 D3D 流输出上限的取值（WDK um/d3d12umddi.h 的
 *     const UINT，那一段被 d3d12_adapter.h 的守卫关掉，本头自带一份）。
 *   - 流输出表：各用例的签名、声明与步长按模块文档的用例表填，逐项核对缓冲、
 *     字节偏移、流号、目标、位置号或系统值下标、第一个分量、分量个数，另核四个
 *     步长、每个缓冲写到的末尾偏移、裁剪与剔除的个数。
 *   - 校验：每条拒绝用例核返回码、字段、条目号与取值；放行用例核 S_OK。
 *   - 路由：三个句柄的十种组合与 RasterizedStream 的两个读法。
 *
 * 输入按 DDI 的结构原样填：签名条目带系统值、寄存器、掩码与流号，声明条目带
 * 流号、缓冲槽、寄存器号与掩码。限制：流输出尚无开发板实测，因此按 WDK 与 D3D
 * 的估值各输入一遍：系统值的"无系统值"（D3D10_SB_NAME_UNDEFINED 0）、间隔寄存器
 * 号 0xffffffff、RasterizedStream 的 0xffffffff、以及表外的种类 0 与系统值 6、
 * 8、64。
 */

#include "d3d12_adapter.h"
#include "d3d12_so_rules.h"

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

/* ---- 构造与核对 ------------------------------------------------------------ */

static void
signature_entry(D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry, unsigned system_value,
                unsigned reg, unsigned mask, unsigned stream)
{
   memset(entry, 0, sizeof(*entry));
   entry->SystemValue = (D3D10_SB_NAME)system_value;
   entry->Register = reg;
   entry->Mask = (BYTE)mask;
   entry->Stream = (BYTE)stream;
   entry->RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   entry->MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
}

static void
declaration_entry(D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entry,
                  unsigned stream, unsigned slot, unsigned reg, unsigned mask)
{
   entry->Stream = stream;
   entry->OutputSlot = slot;
   entry->RegisterIndex = reg;
   entry->RegisterMask = (BYTE)mask;
}

/* 内部设备能报的全部能力（PanVK 报的数值：四条流、四个缓冲、每顶点每缓冲 512
 * 字节、每流 2048 字节、步长 2048 字节）。 */
static const struct d3d12_so_limits *
limits_full(void)
{
   static const struct d3d12_so_limits limits = {
      .transform_feedback = true,
      .geometry_streams = true,
      .rasterization_stream_select = true,
      .max_streams = D3D12_SO_MAX_STREAMS,
      .max_buffers = D3D12_SO_MAX_BUFFERS,
      .max_buffer_data_size = D3D12_SO_MAX_WINDOW_BYTES,
      .max_stream_data_size = 2048,
      .max_buffer_data_stride = D3D12_SO_MAX_STRIDE_BYTES,
   };

   return &limits;
}

/* 用例 A：顶点段，一条流，位置、位置 1 的两个半掩码、间隔、交换次序的声明。 */
static void
build_case_a(D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5],
             D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[8],
             struct d3d12_so_desc *desc)
{
   signature_entry(&sig[0], D3D12_SO_SV_POSITION, 0, 0xF, 0);
   signature_entry(&sig[1], D3D12_SO_SV_USER, 1, 0x3, 0);
   signature_entry(&sig[2], D3D12_SO_SV_USER, 1, 0xC, 0);
   signature_entry(&sig[3], D3D12_SO_SV_USER, 2, 0x7, 0);
   signature_entry(&sig[4], D3D12_SO_SV_USER, 3, 0xF, 0);

   declaration_entry(&decl[0], 0, 0, 0, 0xF);
   declaration_entry(&decl[1], 0, 0, 1, 0xF);
   declaration_entry(&decl[2], 0, 1, 2, 0x3);
   declaration_entry(&decl[3], 0, 1, D3D12_SO_GAP_REGISTER, 0x3);
   declaration_entry(&decl[4], 0, 1, 2, 0x4);
   declaration_entry(&decl[5], 0, 1, 3, 0x8);
   declaration_entry(&decl[6], 0, 1, 3, 0x1);

   memset(desc, 0, sizeof(*desc));
   desc->entries = decl;
   desc->entry_count = 7;
   desc->strides[0] = 32;
   desc->strides[1] = 28;
   desc->stride_count = 2;
   desc->rasterized_stream = 0;
}

/* 用例 B：几何段两条流，签名各流的行数 2 与 2（行偏移 0、2、4、4）。 */
static void
build_case_b(D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[4],
             D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[4],
             struct d3d12_so_desc *desc)
{
   signature_entry(&sig[0], D3D12_SO_SV_POSITION, 0, 0xF, 0);
   signature_entry(&sig[1], D3D12_SO_SV_USER, 1, 0xF, 0);
   signature_entry(&sig[2], D3D12_SO_SV_USER, 0, 0xF, 1);
   signature_entry(&sig[3], D3D12_SO_SV_USER, 1, 0x3, 1);

   declaration_entry(&decl[0], 0, 0, 1, 0xF);
   declaration_entry(&decl[1], 1, 1, 0, 0xF);
   declaration_entry(&decl[2], 1, 1, 1, 0x3);

   memset(desc, 0, sizeof(*desc));
   desc->entries = decl;
   desc->entry_count = 3;
   desc->strides[0] = 16;
   desc->strides[1] = 24;
   desc->stride_count = 2;
   desc->rasterized_stream = 0;
}

/* 用例 C：顶点段，5 个裁剪距离与 1 个剔除距离，加层号。 */
static void
build_case_c(D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5],
             D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[4],
             struct d3d12_so_desc *desc)
{
   signature_entry(&sig[0], D3D12_SO_SV_POSITION, 0, 0xF, 0);
   signature_entry(&sig[1], D3D12_SO_SV_CLIP_DISTANCE, 1, 0xF, 0);
   signature_entry(&sig[2], D3D12_SO_SV_CLIP_DISTANCE, 2, 0x1, 0);
   signature_entry(&sig[3], D3D12_SO_SV_CULL_DISTANCE, 2, 0x2, 0);
   signature_entry(&sig[4], D3D12_SO_SV_LAYER, 3, 0x1, 0);

   declaration_entry(&decl[0], 0, 0, 2, 0x1);
   declaration_entry(&decl[1], 0, 0, 2, 0x2);
   declaration_entry(&decl[2], 0, 0, 1, 0xC);
   declaration_entry(&decl[3], 0, 0, 3, 0x1);

   memset(desc, 0, sizeof(*desc));
   desc->entries = decl;
   desc->entry_count = 4;
   desc->strides[0] = 20;
   desc->stride_count = 1;
   desc->rasterized_stream = 0;
}

/* 用例 D：几何段三条流各一条签名条目，签名各流的行数 1、2、3（行偏移 0、1、3）。 */
static void
build_case_d(D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[3],
             D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[3],
             struct d3d12_so_desc *desc)
{
   signature_entry(&sig[0], D3D12_SO_SV_USER, 0, 0xF, 0);
   signature_entry(&sig[1], D3D12_SO_SV_USER, 1, 0xF, 1);
   signature_entry(&sig[2], D3D12_SO_SV_USER, 2, 0xF, 2);

   declaration_entry(&decl[0], 0, 0, 0, 0xF);
   declaration_entry(&decl[1], 1, 1, 1, 0xF);
   declaration_entry(&decl[2], 2, 2, 2, 0xF);

   memset(desc, 0, sizeof(*desc));
   desc->entries = decl;
   desc->entry_count = 3;
   desc->strides[0] = 16;
   desc->strides[1] = 16;
   desc->strides[2] = 16;
   desc->stride_count = 3;
   desc->rasterized_stream = 0;
}

static void
check_item(const struct d3d12_so_plan *plan, unsigned n, unsigned buffer,
           uint32_t offset, unsigned stream, enum d3d12_so_target target,
           unsigned index, unsigned first_component, unsigned count)
{
   const struct d3d12_so_plan_item *item;

   if (n >= plan->count) {
      fprintf(stderr, "FAIL %d: plan item %u is missing (count %u)\n", __LINE__,
              n, plan->count);
      fails++;
      return;
   }
   item = &plan->items[n];
   CHECK(item->buffer == buffer);
   CHECK(item->offset == offset);
   CHECK(item->stream == stream);
   CHECK(item->target == target);
   CHECK(item->index == index);
   CHECK(item->first_component == first_component);
   CHECK(item->count == count);
}

/* 一个缓冲里写到的末尾偏移（最大的一项的偏移加宽度）。 */
static uint32_t
plan_end_offset(const struct d3d12_so_plan *plan, unsigned buffer)
{
   uint32_t end = 0;
   unsigned i;

   for (i = 0; i < plan->count; i++) {
      const struct d3d12_so_plan_item *item = &plan->items[i];
      const uint32_t item_end = item->offset + 4u * item->count;

      if (item->buffer == buffer && item_end > end)
         end = item_end;
   }
   return end;
}

static void
check_reject(const struct d3d12_so_desc *desc, enum d3d12_so_stage stage,
             const D3D12DDIARG_SIGNATURE_ENTRY_0012 *sig, unsigned sig_count,
             const struct d3d12_so_limits *limits, HRESULT want_hr,
             const char *want_field, unsigned want_entry, unsigned want_value)
{
   struct d3d12_so_reject rej;
   HRESULT hr;

   rej.why = NULL;
   rej.field = NULL;
   rej.entry = 0xFFFFFFFFu;
   rej.value = 0xFFFFFFFFu;
   hr = d3d12_so_validate(desc, stage, sig, sig_count, limits, &rej);

   if (hr != want_hr || rej.field == NULL || strcmp(rej.field, want_field) != 0 ||
       rej.entry != want_entry || rej.value != want_value) {
      fprintf(stderr,
              "  reject: hr=0x%08lx field=%s entry=%u value=%u why=%s "
              "(want hr=0x%08lx field=%s entry=%u value=%u)\n",
              (unsigned long)hr, rej.field ? rej.field : "(null)", rej.entry,
              rej.value, rej.why ? rej.why : "(null)", (unsigned long)want_hr,
              want_field, want_entry, want_value);
   }
   CHECK(hr == want_hr);
   CHECK(rej.why != NULL);
   CHECK(rej.field != NULL && strcmp(rej.field, want_field) == 0);
   CHECK(rej.entry == want_entry);
   CHECK(rej.value == want_value);
}

static void
check_valid(const struct d3d12_so_desc *desc, enum d3d12_so_stage stage,
            const D3D12DDIARG_SIGNATURE_ENTRY_0012 *sig, unsigned sig_count,
            const struct d3d12_so_limits *limits)
{
   struct d3d12_so_reject rej;

   rej.why = NULL;
   rej.field = NULL;
   CHECK(d3d12_so_validate(desc, stage, sig, sig_count, limits, &rej) == S_OK);
}

/* ---- 常量 ------------------------------------------------------------------ */

static void
test_limits(void)
{
   /* WDK um/d3d12umddi.h 的取值。 */
   CHECK(D3D12_SO_MAX_STREAMS == 4);
   CHECK(D3D12_SO_MAX_BUFFERS == 4);
   CHECK(D3D12_SO_MAX_STRIDE_BYTES == 2048);
   CHECK(D3D12_SO_MAX_WINDOW_BYTES == 512);
   CHECK(D3D12_SO_MAX_STREAM_COMPONENTS == 128);
   CHECK(D3D12_SO_GAP_REGISTER == 0xffffffffu);
   CHECK(D3D12_SO_NO_RASTERIZED == 0xffffffffu);
   CHECK(D3D12_SO_MAX_ENTRIES == 512);
}

/* ---- 流输出表 -------------------------------------------------------------- */

static void
test_plan_a(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[8];
   struct d3d12_so_desc desc;
   struct d3d12_so_plan plan;

   build_case_a(sig, decl, &desc);
   check_valid(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full());
   CHECK(d3d12_so_plan_build(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, &plan));

   CHECK(plan.count == 7);
   CHECK(plan.clip_count == 0);
   CHECK(plan.cull_count == 0);
   CHECK(plan.strides[0] == 32);
   CHECK(plan.strides[1] == 28);
   CHECK(plan.strides[2] == 0);
   CHECK(plan.strides[3] == 0);

   check_item(&plan, 0, 0, 0, 0, D3D12_SO_TARGET_POSITION, 0, 0, 4);
   check_item(&plan, 1, 0, 16, 0, D3D12_SO_TARGET_GENERIC, 1, 0, 2);
   check_item(&plan, 2, 0, 24, 0, D3D12_SO_TARGET_GENERIC, 1, 2, 2);
   check_item(&plan, 3, 1, 0, 0, D3D12_SO_TARGET_GENERIC, 2, 0, 2);
   check_item(&plan, 4, 1, 16, 0, D3D12_SO_TARGET_GENERIC, 2, 2, 1);
   check_item(&plan, 5, 1, 20, 0, D3D12_SO_TARGET_GENERIC, 3, 3, 1);
   check_item(&plan, 6, 1, 24, 0, D3D12_SO_TARGET_GENERIC, 3, 0, 1);

   /* 每个缓冲写到的末尾偏移等于步长。 */
   CHECK(plan_end_offset(&plan, 0) == 32);
   CHECK(plan_end_offset(&plan, 1) == 28);
}

static void
test_plan_b(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[4];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[4];
   struct d3d12_so_desc desc;
   struct d3d12_so_plan plan;

   build_case_b(sig, decl, &desc);
   check_valid(&desc, D3D12_SO_STAGE_GEOMETRY, sig, 4, limits_full());
   CHECK(d3d12_so_plan_build(&desc, D3D12_SO_STAGE_GEOMETRY, sig, 4, &plan));

   CHECK(plan.count == 3);
   CHECK(plan.strides[0] == 16);
   CHECK(plan.strides[1] == 24);

   /* 流 1 的位置号加行偏移 2。 */
   check_item(&plan, 0, 0, 0, 0, D3D12_SO_TARGET_GENERIC, 1, 0, 4);
   check_item(&plan, 1, 1, 0, 1, D3D12_SO_TARGET_GENERIC, 2, 0, 4);
   check_item(&plan, 2, 1, 16, 1, D3D12_SO_TARGET_GENERIC, 3, 0, 2);

   CHECK(plan_end_offset(&plan, 0) == 16);
   CHECK(plan_end_offset(&plan, 1) == 24);

   /* 流号留在表的项里，PanVK 一侧据此填 buffer_to_stream。 */
   CHECK(plan.items[0].stream == 0);
   CHECK(plan.items[1].stream == 1);
}

static void
test_plan_c(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[4];
   struct d3d12_so_desc desc;
   struct d3d12_so_plan plan;

   build_case_c(sig, decl, &desc);
   check_valid(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full());
   CHECK(d3d12_so_plan_build(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, &plan));

   CHECK(plan.count == 4);
   CHECK(plan.clip_count == 5);
   CHECK(plan.cull_count == 1);
   CHECK(plan.strides[0] == 20);

   /* 裁剪第 4 个与剔除第 0 个落在合并数组的 CLIP_DIST1 的第 0、1 个分量。 */
   check_item(&plan, 0, 0, 0, 0, D3D12_SO_TARGET_CLIP_DISTANCE, 4, 0, 1);
   check_item(&plan, 1, 0, 4, 0, D3D12_SO_TARGET_CULL_DISTANCE, 5, 1, 1);
   check_item(&plan, 2, 0, 8, 0, D3D12_SO_TARGET_CLIP_DISTANCE, 2, 2, 2);
   check_item(&plan, 3, 0, 16, 0, D3D12_SO_TARGET_LAYER, 0, 0, 1);

   CHECK(plan_end_offset(&plan, 0) == 20);
}

static void
test_plan_d(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[3];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[3];
   struct d3d12_so_desc desc;
   struct d3d12_so_plan plan;
   uint32_t streams_written = 0;
   unsigned i;

   build_case_d(sig, decl, &desc);
   check_valid(&desc, D3D12_SO_STAGE_GEOMETRY, sig, 3, limits_full());
   CHECK(d3d12_so_plan_build(&desc, D3D12_SO_STAGE_GEOMETRY, sig, 3, &plan));

   CHECK(plan.count == 3);
   CHECK(plan.strides[0] == 16);
   CHECK(plan.strides[1] == 16);
   CHECK(plan.strides[2] == 16);

   /* 行数：流 0 的最大寄存器号 0 加 1 为 1，流 1 的 1 加 1 为 2，流 2 的 2 加 1 为 3。
    * 行偏移：流 0 为 0，流 1 为 rows[0] = 1，流 2 为 rows[0] + rows[1] = 1 + 2 = 3。
    * 位置号 = 寄存器号 + 该流的行偏移：流 1 的寄存器 1 为 1 + 1 = 2，流 2 的
    * 寄存器 2 为 2 + 3 = 5。 */
   check_item(&plan, 0, 0, 0, 0, D3D12_SO_TARGET_GENERIC, 0, 0, 4);
   check_item(&plan, 1, 1, 0, 1, D3D12_SO_TARGET_GENERIC, 2, 0, 4);
   check_item(&plan, 2, 2, 0, 2, D3D12_SO_TARGET_GENERIC, 5, 0, 4);

   /* 三个缓冲各被一条流写满 16 字节。 */
   CHECK(plan_end_offset(&plan, 0) == 16);
   CHECK(plan_end_offset(&plan, 1) == 16);
   CHECK(plan_end_offset(&plan, 2) == 16);

   /* 表里出现的就是三条声明写的流，第 2 位（流 2）在内。 */
   for (i = 0; i < plan.count; i++)
      streams_written |= 1u << (unsigned)plan.items[i].stream;
   CHECK((streams_written & (1u << 2)) != 0);
   CHECK(streams_written == 0x7u);
}

static void
test_plan_empty(void)
{
   struct d3d12_so_desc desc;
   struct d3d12_so_plan plan;

   memset(&desc, 0, sizeof(desc));
   desc.strides[0] = 16;
   desc.stride_count = 1;

   check_valid(&desc, D3D12_SO_STAGE_VERTEX, NULL, 0, limits_full());
   CHECK(d3d12_so_plan_build(&desc, D3D12_SO_STAGE_VERTEX, NULL, 0, &plan));
   CHECK(plan.count == 0);
   CHECK(plan.clip_count == 0);
   CHECK(plan.cull_count == 0);
   CHECK(plan.strides[0] == 16);
}

/* ---- 校验 ------------------------------------------------------------------ */

static void
test_reject_entries(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[8];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[520];
   struct d3d12_so_desc desc;
   struct d3d12_so_limits limits;
   unsigned i;

   /* 用例 A 加一条与已有的寄存器 1 重叠的声明（同一流、同一寄存器的 .y）。 */
   build_case_a(sig, decl, &desc);
   decl[7].Stream = 0;
   decl[7].OutputSlot = 1;
   decl[7].RegisterIndex = 1;
   decl[7].RegisterMask = 0x2;
   desc.entry_count = 8;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "RegisterMask", 7, 0x2);

   /* 掩码不连续。 */
   build_case_a(sig, decl, &desc);
   decl[1].RegisterMask = 0x5;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "RegisterMask", 1, 0x5);

   /* 掩码不是签名条目掩码之并的子集（寄存器 2 只写 .xyz）。 */
   build_case_a(sig, decl, &desc);
   decl[2].RegisterMask = 0x8;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "RegisterMask", 2, 0x8);

   /* 间隔条目的掩码只有 .x、.xy、.xyz、.xyzw。 */
   build_case_a(sig, decl, &desc);
   decl[3].RegisterMask = 0x2;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "RegisterMask", 3, 0x2);

   /* 顶点段的流号只能为 0。 */
   build_case_a(sig, decl, &desc);
   decl[0].Stream = 1;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "Stream", 0, 1);

   /* 流号越界。 */
   build_case_a(sig, decl, &desc);
   decl[0].Stream = 4;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "Stream", 0, 4);

   /* 缓冲槽越界。 */
   build_case_a(sig, decl, &desc);
   decl[0].OutputSlot = 4;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "OutputSlot", 0, 4);

   /* 寄存器不在该流的输出签名里。 */
   build_case_a(sig, decl, &desc);
   decl[0].RegisterIndex = 9;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "RegisterIndex", 0, 9);

   /* 系统值不能捕获：顶点号 6、实例号 8、像素输出 64。 */
   {
      static const unsigned values[] = { 6, 8, 64 };

      for (i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
         signature_entry(&sig[0], values[i], 0, 0xF, 0);
         declaration_entry(&decl[0], 0, 0, 0, 0x1);
         memset(&desc, 0, sizeof(desc));
         desc.entries = decl;
         desc.entry_count = 1;
         desc.strides[0] = 16;
         desc.stride_count = 1;
         check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 1, limits_full(),
                      E_INVALIDARG, "SystemValue", 0, values[i]);
      }
   }

   /* 图元号只能从几何段捕获。 */
   signature_entry(&sig[0], D3D12_SO_SV_PRIMITIVE_ID, 0, 0x1, 0);
   declaration_entry(&decl[0], 0, 0, 0, 0x1);
   memset(&desc, 0, sizeof(desc));
   desc.entries = decl;
   desc.entry_count = 1;
   desc.strides[0] = 16;
   desc.stride_count = 1;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 1, limits_full(),
                E_INVALIDARG, "SystemValue", 0, D3D12_SO_SV_PRIMITIVE_ID);
   check_valid(&desc, D3D12_SO_STAGE_GEOMETRY, sig, 1, limits_full());

   /* 层号只占一个分量。 */
   signature_entry(&sig[0], D3D12_SO_SV_LAYER, 0, 0x3, 0);
   declaration_entry(&decl[0], 0, 0, 0, 0x3);
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 1, limits_full(),
                E_INVALIDARG, "RegisterMask", 0, 0x3);

   /* 能力不足：没启用变换反馈、没启用几何流。 */
   build_case_a(sig, decl, &desc);
   limits = *limits_full();
   limits.transform_feedback = false;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, &limits, E_NOTIMPL,
                "transformFeedback", 0, 0);
   build_case_b(sig, decl, &desc);
   limits = *limits_full();
   limits.geometry_streams = false;
   check_reject(&desc, D3D12_SO_STAGE_GEOMETRY, sig, 4, &limits, E_NOTIMPL,
                "geometryStreams", 1, 1);

   /* 声明条数与步长条数的上限。 */
   memset(decl, 0, sizeof(decl));
   for (i = 0; i < 513; i++)
      declaration_entry(&decl[i], 0, 0, D3D12_SO_GAP_REGISTER, 0x1);
   memset(&desc, 0, sizeof(desc));
   desc.entries = decl;
   desc.entry_count = 513;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, NULL, 0, limits_full(),
                E_INVALIDARG, "NumEntries", 0, 513);

   build_case_a(sig, decl, &desc);
   desc.stride_count = 5;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "NumStrides", 0, 5);
}

static void
test_reject_buffers(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[6];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[8];
   struct d3d12_so_desc desc;
   struct d3d12_so_limits limits;

   /* 用例 C 的步长改 16：末尾 20 大于步长。 */
   build_case_c(sig, decl, &desc);
   desc.strides[0] = 16;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "BufferStridesInBytes", 0, 16);

   /* 步长 30 不是 4 的倍数、2052 超过 2048。 */
   build_case_a(sig, decl, &desc);
   desc.strides[0] = 30;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "BufferStridesInBytes", 0, 30);
   build_case_a(sig, decl, &desc);
   desc.strides[0] = 2052;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "BufferStridesInBytes", 0, 2052);

   /* 步长为 0。 */
   build_case_a(sig, decl, &desc);
   desc.strides[0] = 0;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "BufferStridesInBytes", 0, 0);

   /* 缓冲 2 被写而 NumStrides 是 2：另加一个寄存器 4 的签名条目，避开用例 A 里
    * 已有的寄存器。 */
   build_case_a(sig, decl, &desc);
   signature_entry(&sig[5], D3D12_SO_SV_USER, 4, 0xF, 0);
   declaration_entry(&decl[7], 0, 2, 4, 0x1);
   desc.entry_count = 8;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 6, limits_full(),
                E_INVALIDARG, "NumStrides", 2, 2);

   /* 设备报的上限更小：步长与写窗口。 */
   build_case_a(sig, decl, &desc);
   limits = *limits_full();
   limits.max_buffer_data_stride = 28;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, &limits, E_NOTIMPL,
                "maxTransformFeedbackBufferDataStride", 0, 32);
   limits = *limits_full();
   limits.max_buffer_data_size = 16;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, &limits, E_NOTIMPL,
                "maxTransformFeedbackBufferDataSize", 0, 32);
}

static void
test_reject_two_streams(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[4];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[2];
   struct d3d12_so_desc desc;

   /* 同一个缓冲 1 被流 0 与流 1 各写一段。 */
   signature_entry(&sig[0], D3D12_SO_SV_USER, 0, 0xF, 1);
   signature_entry(&sig[1], D3D12_SO_SV_USER, 1, 0xF, 0);
   declaration_entry(&decl[0], 0, 1, 1, 0x1);
   declaration_entry(&decl[1], 1, 1, 0, 0x1);
   memset(&desc, 0, sizeof(desc));
   desc.entries = decl;
   desc.entry_count = 2;
   desc.strides[0] = 16;
   desc.strides[1] = 16;
   desc.stride_count = 2;
   check_reject(&desc, D3D12_SO_STAGE_GEOMETRY, sig, 2, limits_full(),
                E_INVALIDARG, "OutputSlot", 1, 1);
}

static void
test_reject_rasterized(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[8];
   struct d3d12_so_desc desc;
   struct d3d12_so_limits limits;

   /* RasterizedStream 不是 0～3 也不是 0xffffffff。 */
   build_case_a(sig, decl, &desc);
   desc.rasterized_stream = 4;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "RasterizedStream", 0, 4);
   build_case_a(sig, decl, &desc);
   desc.rasterized_stream = 0x80000000u;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full(),
                E_INVALIDARG, "RasterizedStream", 0, 0x80000000u);

   /* 要求光栅化流 1～3 而设备不能选流。 */
   build_case_a(sig, decl, &desc);
   desc.rasterized_stream = 3;
   limits = *limits_full();
   limits.rasterization_stream_select = false;
   check_reject(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, &limits, E_NOTIMPL,
                "rasterizationStreamSelect", 0, 3);
}

static void
test_accept(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 sig[5];
   D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl[8];
   struct d3d12_so_desc desc;
   static const unsigned rasterized[] = { 0, 3, D3D12_SO_NO_RASTERIZED };
   static const unsigned gaps[] = { 0x1, 0x3, 0x7, 0xF };
   unsigned i;

   /* RasterizedStream 的三种放行取值。 */
   for (i = 0; i < sizeof(rasterized) / sizeof(rasterized[0]); i++) {
      build_case_a(sig, decl, &desc);
      desc.rasterized_stream = rasterized[i];
      check_valid(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full());
   }

   /* 间隔条目的四种掩码。间隔占 1～4 个分量，缓冲 1 的末尾偏移随掩码变宽，
    * 这里给一个四种掩码都放得下的步长，只核间隔掩码本身。 */
   for (i = 0; i < sizeof(gaps) / sizeof(gaps[0]); i++) {
      build_case_a(sig, decl, &desc);
      decl[3].RegisterMask = (BYTE)gaps[i];
      desc.strides[1] = 36;
      check_valid(&desc, D3D12_SO_STAGE_VERTEX, sig, 5, limits_full());
   }
}

/* ---- 路由 ------------------------------------------------------------------ */

static void
test_route(void)
{
   struct d3d12_so_route_input in[3];
   struct d3d12_so_route_result out;

   /* 只有几何句柄带流输出，种类是几何。 */
   memset(in, 0, sizeof(in));
   in[1].present = true;
   in[1].stream_output = true;
   in[1].stage = D3D12_SO_STAGE_GEOMETRY;
   in[1].code_hash = 0x11;
   CHECK(d3d12_so_route(in, &out) == S_OK);
   CHECK(out.stage == D3D12_SO_STAGE_GEOMETRY);
   CHECK(out.carrier == D3D12_SO_CARRIER_GEOMETRY);
   CHECK(!out.hash_mismatch);
   CHECK(out.why == NULL);

   /* 种类是顶点：流输出加在顶点段，顶点句柄同哈希。 */
   in[1].stage = D3D12_SO_STAGE_VERTEX;
   in[0].present = true;
   in[0].code_hash = 0x11;
   CHECK(d3d12_so_route(in, &out) == S_OK);
   CHECK(out.stage == D3D12_SO_STAGE_VERTEX);
   CHECK(out.carrier == D3D12_SO_CARRIER_GEOMETRY);
   CHECK(!out.hash_mismatch);

   /* 顶点句柄的哈希不同：仍取几何句柄的对象，置 hash_mismatch。 */
   in[0].code_hash = 0x22;
   CHECK(d3d12_so_route(in, &out) == S_OK);
   CHECK(out.stage == D3D12_SO_STAGE_VERTEX);
   CHECK(out.carrier == D3D12_SO_CARRIER_GEOMETRY);
   CHECK(out.hash_mismatch);

   /* 顶点句柄为空。 */
   in[0].present = false;
   in[0].code_hash = 0;
   CHECK(d3d12_so_route(in, &out) == S_OK);
   CHECK(out.stage == D3D12_SO_STAGE_VERTEX);
   CHECK(!out.hash_mismatch);

   /* 种类是域。 */
   in[1].stage = D3D12_SO_STAGE_DOMAIN;
   CHECK(d3d12_so_route(in, &out) == S_OK);
   CHECK(out.stage == D3D12_SO_STAGE_DOMAIN);
   CHECK(out.carrier == D3D12_SO_CARRIER_GEOMETRY);

   /* 种类是域，域句柄也非空而两份代码相同：仍取几何句柄的对象，不置 hash_mismatch。 */
   in[2].present = true;
   in[2].code_hash = in[1].code_hash;
   CHECK(d3d12_so_route(in, &out) == S_OK);
   CHECK(out.stage == D3D12_SO_STAGE_DOMAIN);
   CHECK(out.carrier == D3D12_SO_CARRIER_GEOMETRY);
   CHECK(!out.hash_mismatch);

   /* 种类是域而域句柄的代码不同：仍取几何句柄的对象，置 hash_mismatch。 */
   in[2].code_hash = 0x33;
   CHECK(d3d12_so_route(in, &out) == S_OK);
   CHECK(out.stage == D3D12_SO_STAGE_DOMAIN);
   CHECK(out.hash_mismatch);
   in[2].present = false;
   in[2].code_hash = 0;

   /* 种类是表外取值 0（未定）。 */
   in[1].stage = (enum d3d12_so_stage)0;
   CHECK(d3d12_so_route(in, &out) == E_INVALIDARG);
   CHECK(out.why != NULL);

   /* 几何句柄只带声明，源取最后一个光栅化前的实际阶段。 */
   in[1].stage = D3D12_SO_STAGE_NO_PROGRAM;
   CHECK(d3d12_so_route(in, &out) == E_INVALIDARG);
   CHECK(out.why != NULL);
   in[0].present = true;
   in[0].stage = D3D12_SO_STAGE_VERTEX;
   CHECK(d3d12_so_route(in, &out) == S_OK);
   CHECK(out.stage == D3D12_SO_STAGE_VERTEX);
   CHECK(out.carrier == D3D12_SO_CARRIER_GEOMETRY_NULL && !out.hash_mismatch);
   in[2].present = true;
   in[2].stage = D3D12_SO_STAGE_DOMAIN;
   CHECK(d3d12_so_route(in, &out) == S_OK);
   CHECK(out.stage == D3D12_SO_STAGE_DOMAIN);
   CHECK(out.carrier == D3D12_SO_CARRIER_GEOMETRY_NULL && !out.hash_mismatch);
   in[1].stream_output = false;
   CHECK(d3d12_so_route(in, &out) == E_INVALIDARG);
   CHECK(out.why != NULL);

   memset(in, 0, sizeof(in));
   in[0].present = true;
   in[0].stream_output = true;
   in[0].stage = D3D12_SO_STAGE_NO_PROGRAM;
   CHECK(d3d12_so_route(in, &out) == E_INVALIDARG);
   CHECK(out.why != NULL);
   in[2] = in[0];
   in[0].stream_output = false;
   in[0].stage = D3D12_SO_STAGE_VERTEX;
   CHECK(d3d12_so_route(in, &out) == E_INVALIDARG);
   CHECK(out.why != NULL);

   /* 只有顶点句柄带流输出，几何与域句柄为空。 */
   memset(in, 0, sizeof(in));
   in[0].present = true;
   in[0].stream_output = true;
   in[0].stage = D3D12_SO_STAGE_VERTEX;
   CHECK(d3d12_so_route(in, &out) == S_OK);
   CHECK(out.stage == D3D12_SO_STAGE_VERTEX);
   CHECK(out.carrier == D3D12_SO_CARRIER_VERTEX);

   /* 只有顶点句柄带流输出而几何句柄非空：拒绝。 */
   in[1].present = true;
   in[1].stage = D3D12_SO_STAGE_GEOMETRY;
   CHECK(d3d12_so_route(in, &out) == E_INVALIDARG);
   CHECK(out.why != NULL);

   /* 顶点句柄的对象的种类不是顶点：拒绝。 */
   memset(in, 0, sizeof(in));
   in[0].present = true;
   in[0].stream_output = true;
   in[0].stage = D3D12_SO_STAGE_DOMAIN;
   CHECK(d3d12_so_route(in, &out) == E_INVALIDARG);
   CHECK(out.why != NULL);

   /* 只有域句柄带流输出而几何句柄非空：拒绝。 */
   memset(in, 0, sizeof(in));
   in[2].present = true;
   in[2].stream_output = true;
   in[2].stage = D3D12_SO_STAGE_DOMAIN;
   in[1].present = true;
   in[1].stage = D3D12_SO_STAGE_GEOMETRY;
   CHECK(d3d12_so_route(in, &out) == E_INVALIDARG);
   CHECK(out.why != NULL);

   /* 只有域句柄带流输出，几何句柄为空：接受。 */
   in[1].present = false;
   CHECK(d3d12_so_route(in, &out) == S_OK);
   CHECK(out.stage == D3D12_SO_STAGE_DOMAIN);
   CHECK(out.carrier == D3D12_SO_CARRIER_DOMAIN);

   /* 两个句柄都带流输出：拒绝。 */
   in[2].present = true;
   in[2].stream_output = true;
   in[2].stage = D3D12_SO_STAGE_DOMAIN;
   in[0].present = true;
   in[0].stream_output = true;
   in[0].stage = D3D12_SO_STAGE_VERTEX;
   CHECK(d3d12_so_route(in, &out) == E_INVALIDARG);
   CHECK(out.why != NULL);

   /* 都不带流输出。 */
   memset(in, 0, sizeof(in));
   in[0].present = true;
   in[1].present = true;
   in[1].stage = D3D12_SO_STAGE_GEOMETRY;
   CHECK(d3d12_so_route(in, &out) == S_OK);
   CHECK(out.stage == 0);
   CHECK(out.carrier == D3D12_SO_CARRIER_NONE);
   CHECK(out.why == NULL);
}

/* ---- RasterizedStream 的两个读法 ------------------------------------------- */

static void
test_rasterized_reads(void)
{
   CHECK(d3d12_so_rasterizer_discard(D3D12_SO_NO_RASTERIZED));
   CHECK(!d3d12_so_rasterizer_discard(0));
   CHECK(!d3d12_so_rasterizer_discard(3));
   CHECK(!d3d12_so_rasterizer_discard(4));

   CHECK(d3d12_so_rasterization_stream(0) == 0);
   CHECK(d3d12_so_rasterization_stream(3) == 3);
   CHECK(d3d12_so_rasterization_stream(D3D12_SO_NO_RASTERIZED) == 0);
   CHECK(d3d12_so_rasterization_stream(4) == 0);
}

int
main(void)
{
   test_limits();
   test_plan_a();
   test_plan_b();
   test_plan_c();
   test_plan_d();
   test_plan_empty();
   test_reject_entries();
   test_reject_buffers();
   test_reject_two_streams();
   test_reject_rasterized();
   test_accept();
   test_route();
   test_rasterized_reads();

   printf("d3d12_so_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
