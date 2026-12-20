/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * IEP2 写表库（iep2_wtab.c）的主机单测。
 *
 * 核对五组：
 *   - 720 × 480 顶场优先与 1920 × 1080 底场优先两张写表：逐条核对偏移、标志与取值
 *     （次序也核对），地址条目共 15 条，偏移集合等于内核共享头的 60 个可写偏移。
 *   - 真运动矢量表的两个字：两个由直方图算出的表（相互独立的两组取值）。
 *   - 核对次序：cap、尺寸、场序、行距、地址各一次，且不通过时一个条目都不写。
 *   - 尺寸下界与内核自管的偏移：16 × 4 的写表、写表里没有 0x000、0x008、0x020、
 *     0x024、0x028、0x02C、0x050，0x004 不带复位位的任何一位。
 *   - 私有数据的头与用户序号。
 * 文档：VID-D11V-RGA
 */

#include <stdio.h>
#include <string.h>

#include "iep2_wtab.h"
#include "video_wtab.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 一条期望的写表条目。flags 取 RKG_VID_REG_F_IOVA 或 0。 */
struct expect {
   uint16_t reg;
   uint16_t flags;
   uint32_t value;
};

/* 720 × 480、768 / 720 行距、顶场优先的一张表，去掉内核自管的 0x008 之后的 60 条。 */
static const struct expect expect_720[IEP2_WTAB_ENTRIES] = {
   { 0x004u, 0u, 0x00010303u },
   { 0x038u, 0u, 0x01DF02CFu },
   { 0x030u, 0u, 0x00C000C0u },
   { 0x034u, 0u, 0x000000B4u },
   { 0x040u, 0u, 0x0002FF01u },
   { 0x060u, RKG_VID_REG_F_IOVA, 0x01000000u },
   { 0x06Cu, RKG_VID_REG_F_IOVA, 0x01060000u },
   { 0x070u, 0u, 0x00000000u },
   { 0x064u, RKG_VID_REG_F_IOVA, 0x01100000u },
   { 0x074u, RKG_VID_REG_F_IOVA, 0x01160000u },
   { 0x078u, 0u, 0x00000000u },
   { 0x068u, RKG_VID_REG_F_IOVA, 0x01200000u },
   { 0x07Cu, RKG_VID_REG_F_IOVA, 0x01260000u },
   { 0x080u, 0u, 0x00000000u },
   { 0x084u, RKG_VID_REG_F_IOVA, 0x02000000u },
   { 0x088u, RKG_VID_REG_F_IOVA, 0x02200000u },
   { 0x0C0u, RKG_VID_REG_F_IOVA, 0x02000000u },
   { 0x0C4u, RKG_VID_REG_F_IOVA, 0x02200000u },
   { 0x08Cu, RKG_VID_REG_F_IOVA, 0x02210000u },
   { 0x0B0u, RKG_VID_REG_F_IOVA, 0x03000000u },
   { 0x0B8u, RKG_VID_REG_F_IOVA, 0x03054600u },
   { 0x0B4u, RKG_VID_REG_F_IOVA, 0x03100000u },
   { 0x0BCu, RKG_VID_REG_F_IOVA, 0x03154600u },
   { 0x0E0u, 0u, 0x00000164u },
   { 0x0E4u, 0u, 0x3C3C001Eu },
   { 0x0F0u, 0u, 0x00000000u },
   { 0x0F4u, 0u, 0x00000000u },
   { 0x0F8u, 0u, 0x00000000u },
   { 0x0FCu, 0u, 0x00020092u },
   { 0x120u, 0u, 0x001444A5u },
   { 0x124u, 0u, 0x00001B24u },
   { 0x130u, 0u, 0x0000000Cu },
   { 0x134u, 0u, 0x00000001u },
   { 0x100u, 0u, 0x00000000u },
   { 0x104u, 0u, 0x00000000u },
   { 0x108u, 0u, 0x00000000u },
   { 0x10Cu, 0u, 0x00000000u },
   { 0x110u, 0u, 0x00000000u },
   { 0x114u, 0u, 0x00000000u },
   { 0x118u, 0u, 0x00000000u },
   { 0x11Cu, 0u, 0x00000000u },
   { 0x140u, 0u, 0x00000000u },
   { 0x144u, 0u, 0x00000000u },
   { 0x148u, 0u, 0x00000000u },
   { 0x14Cu, 0u, 0x00000000u },
   { 0x150u, 0u, 0x01010000u },
   { 0x154u, 0u, 0x06050302u },
   { 0x158u, 0u, 0x0F0D0A08u },
   { 0x15Cu, 0u, 0x1C191512u },
   { 0x160u, 0u, 0x2B282420u },
   { 0x164u, 0u, 0x3634312Eu },
   { 0x168u, 0u, 0x3D3C3A38u },
   { 0x16Cu, 0u, 0x40403F3Eu },
   { 0x170u, 0u, 0x40404040u },
   { 0x174u, 0u, 0x40404040u },
   { 0x178u, 0u, 0x40404040u },
   { 0x17Cu, 0u, 0x40404040u },
   { 0x128u, 0u, 0x00000000u },
   { 0x12Cu, 0u, 0x00000000u },
   { 0x138u, 0u, 0x001004FFu },
};

/* 1920 × 1080、1920 / 1920 行距、底场优先的一张表。 */
static const struct expect expect_1920[IEP2_WTAB_ENTRIES] = {
   { 0x004u, 0u, 0x00010303u },
   { 0x038u, 0u, 0x0437077Fu },
   { 0x030u, 0u, 0x01E001E0u },
   { 0x034u, 0u, 0x000001E0u },
   { 0x040u, 0u, 0x0002FF21u },
   { 0x060u, RKG_VID_REG_F_IOVA, 0x04000000u },
   { 0x06Cu, RKG_VID_REG_F_IOVA, 0x041FE000u },
   { 0x070u, 0u, 0x00000000u },
   { 0x064u, RKG_VID_REG_F_IOVA, 0x04400000u },
   { 0x074u, RKG_VID_REG_F_IOVA, 0x045FE000u },
   { 0x078u, 0u, 0x00000000u },
   { 0x068u, RKG_VID_REG_F_IOVA, 0x04800000u },
   { 0x07Cu, RKG_VID_REG_F_IOVA, 0x049FE000u },
   { 0x080u, 0u, 0x00000000u },
   { 0x084u, RKG_VID_REG_F_IOVA, 0x02000000u },
   { 0x088u, RKG_VID_REG_F_IOVA, 0x02200000u },
   { 0x0C0u, RKG_VID_REG_F_IOVA, 0x02000000u },
   { 0x0C4u, RKG_VID_REG_F_IOVA, 0x02200000u },
   { 0x08Cu, RKG_VID_REG_F_IOVA, 0x02210000u },
   { 0x0B0u, RKG_VID_REG_F_IOVA, 0x05000000u },
   { 0x0B8u, RKG_VID_REG_F_IOVA, 0x051FE000u },
   { 0x0B4u, RKG_VID_REG_F_IOVA, 0x05400000u },
   { 0x0BCu, RKG_VID_REG_F_IOVA, 0x055FE000u },
   { 0x0E0u, 0u, 0x00000164u },
   { 0x0E4u, 0u, 0x3C3C001Eu },
   { 0x0F0u, 0u, 0x00000000u },
   { 0x0F4u, 0u, 0x00000000u },
   { 0x0F8u, 0u, 0x00000000u },
   { 0x0FCu, 0u, 0x00020186u },
   { 0x120u, 0u, 0x001444A5u },
   { 0x124u, 0u, 0x00001B24u },
   { 0x130u, 0u, 0x0000000Cu },
   { 0x134u, 0u, 0x00000001u },
   { 0x100u, 0u, 0x00000000u },
   { 0x104u, 0u, 0x00000000u },
   { 0x108u, 0u, 0x00000000u },
   { 0x10Cu, 0u, 0x00000000u },
   { 0x110u, 0u, 0x00000000u },
   { 0x114u, 0u, 0x00000000u },
   { 0x118u, 0u, 0x00000000u },
   { 0x11Cu, 0u, 0x00000000u },
   { 0x140u, 0u, 0x00000000u },
   { 0x144u, 0u, 0x00000000u },
   { 0x148u, 0u, 0x00000000u },
   { 0x14Cu, 0u, 0x00000000u },
   { 0x150u, 0u, 0x01010000u },
   { 0x154u, 0u, 0x06050302u },
   { 0x158u, 0u, 0x0F0D0A08u },
   { 0x15Cu, 0u, 0x1C191512u },
   { 0x160u, 0u, 0x2B282420u },
   { 0x164u, 0u, 0x3634312Eu },
   { 0x168u, 0u, 0x3D3C3A38u },
   { 0x16Cu, 0u, 0x40403F3Eu },
   { 0x170u, 0u, 0x40404040u },
   { 0x174u, 0u, 0x40404040u },
   { 0x178u, 0u, 0x40404040u },
   { 0x17Cu, 0u, 0x40404040u },
   { 0x128u, 0u, 0x00000000u },
   { 0x12Cu, 0u, 0x00000000u },
   { 0x138u, 0u, 0x001004FFu },
};

/* 720 × 480 的作业，地址取一组固定的 32 位地址。 */
static struct iep2_job
job_720 (uint32_t field_order)
{
   struct iep2_job job;

   memset(&job, 0, sizeof(job));
   job.width = 720u;
   job.height = 480u;
   job.src_stride = 768u;
   job.dst_stride = 720u;
   job.field_order = field_order;
   job.cur_y = 0x01000000u;
   job.cur_uv = 0x01060000u;
   job.nxt_y = 0x01100000u;
   job.nxt_uv = 0x01160000u;
   job.pre_y = 0x01200000u;
   job.pre_uv = 0x01260000u;
   job.md = 0x02000000u;
   job.mv = 0x02200000u;
   job.roi = 0x02210000u;
   job.top_y = 0x03000000u;
   job.top_c = 0x03054600u;
   job.bot_y = 0x03100000u;
   job.bot_c = 0x03154600u;
   return job;
}

/* 1920 × 1080 的作业。 */
static struct iep2_job
job_1920 (uint32_t field_order)
{
   struct iep2_job job;

   memset(&job, 0, sizeof(job));
   job.width = 1920u;
   job.height = 1080u;
   job.src_stride = 1920u;
   job.dst_stride = 1920u;
   job.field_order = field_order;
   job.cur_y = 0x04000000u;
   job.cur_uv = 0x041FE000u;
   job.nxt_y = 0x04400000u;
   job.nxt_uv = 0x045FE000u;
   job.pre_y = 0x04800000u;
   job.pre_uv = 0x049FE000u;
   job.md = 0x02000000u;
   job.mv = 0x02200000u;
   job.roi = 0x02210000u;
   job.top_y = 0x05000000u;
   job.top_c = 0x051FE000u;
   job.bot_y = 0x05400000u;
   job.bot_c = 0x055FE000u;
   return job;
}

/* 在写表里按偏移找一条，返回下标；找不到返回 -1。 */
static int
find_entry (const RKG_VID_REG_ENTRY *table, uint32_t count, uint16_t reg)
{
   uint32_t i;

   for (i = 0u; i < count; i++) {
      if (table[i].Reg == reg)
         return (int)i;
   }
   return -1;
}

/* 逐条核对一张表：偏移、标志、取值与次序。 */
static void
check_table (const struct iep2_job *job, const struct expect *want,
             uint32_t want_count, const char *name)
{
   RKG_VID_REG_ENTRY table[IEP2_WTAB_ENTRIES];
   enum iep2_build_status status;
   uint32_t count = 0u;
   uint32_t i;
   uint32_t iova = 0u;

   status = iep2_build(job, table, IEP2_WTAB_ENTRIES, &count);
   CHECK(status == IEP2_BUILD_OK, "%s: status %s", name,
         iep2_build_status_text(status));
   CHECK(count == want_count, "%s: %u entries, want %u", name, count, want_count);
   for (i = 0u; i < count && i < want_count; i++) {
      CHECK(table[i].Reg == want[i].reg, "%s entry %u: reg 0x%03X, want 0x%03X",
            name, i, table[i].Reg, want[i].reg);
      CHECK(table[i].Flags == want[i].flags,
            "%s entry %u: flags 0x%X, want 0x%X", name, i,
            table[i].Flags, want[i].flags);
      CHECK(table[i].Value == want[i].value,
            "%s entry %u: value 0x%08X, want 0x%08X", name, i,
            table[i].Value, want[i].value);
      if ((table[i].Flags & RKG_VID_REG_F_IOVA) != 0u)
         iova++;
   }
   CHECK(iova == 15u, "%s: %u address entries, want 15", name, iova);
}

/* 偏移集合等于内核共享头的可写表：每个偏移出现一次，表里没有表外的偏移。 */
static void
check_writable_set (const struct iep2_job *job, const char *name)
{
   RKG_VID_REG_ENTRY table[IEP2_WTAB_ENTRIES];
   uint32_t count = 0u;
   uint32_t seg;
   uint32_t off;
   uint32_t i;
   int ix;

   CHECK(iep2_build(job, table, IEP2_WTAB_ENTRIES, &count) == IEP2_BUILD_OK,
         "%s: build failed", name);
   for (seg = 0u; seg < RKG_VID_VALID_IEP2_WRITABLE_SEGS; seg++) {
      for (off = RkgVidValidIep2Writable[seg].First;
           off <= RkgVidValidIep2Writable[seg].Last; off += 4u) {
         ix = find_entry(table, count, (uint16_t)off);
         CHECK(ix >= 0, "%s: writable offset 0x%03X missing", name, off);
      }
   }
   for (i = 0u; i < count; i++) {
      int found = 0;

      for (seg = 0u; seg < RKG_VID_VALID_IEP2_WRITABLE_SEGS; seg++) {
         if (table[i].Reg >= RkgVidValidIep2Writable[seg].First &&
             table[i].Reg <= RkgVidValidIep2Writable[seg].Last) {
            found = 1;
            break;
         }
      }
      CHECK(found != 0, "%s entry %u: reg 0x%03X is not in the writable table",
            name, i, table[i].Reg);
   }
}

/* 内核自管的偏移不在表里；0x004 不带复位与保护位。 */
static void
check_kernel_offsets (const struct iep2_job *job)
{
   static const uint16_t managed[] = {
      0x000u, 0x008u, 0x020u, 0x024u, 0x028u, 0x02Cu, 0x050u,
   };
   RKG_VID_REG_ENTRY table[IEP2_WTAB_ENTRIES];
   uint32_t count = 0u;
   uint32_t i;
   int ix;
   enum iep2_build_status status;

   status = iep2_build(job, table, IEP2_WTAB_ENTRIES, &count);
   CHECK(status == IEP2_BUILD_OK, "managed offsets: status %s",
         iep2_build_status_text(status));
   for (i = 0u; i < sizeof(managed) / sizeof(managed[0]); i++) {
      ix = find_entry(table, count, managed[i]);
      CHECK(ix < 0, "managed offset 0x%03X is in the table", managed[i]);
   }
   ix = find_entry(table, count, 0x004u);
   CHECK(ix >= 0, "0x004 is missing");
   if (ix >= 0) {
      CHECK((table[ix].Value & RKG_VID_VALID_IEP2_CONFIG0_RESET) == 0u,
            "0x004 has a reset bit: 0x%08X", table[ix].Value);
   }
}

/* 一张核对不过的作业：状态码、条目数为 0、出参缓冲一个字节都不动。 */
static void
check_reject (const struct iep2_job *job, uint32_t cap,
              enum iep2_build_status want, const char *name)
{
   RKG_VID_REG_ENTRY table[IEP2_WTAB_ENTRIES];
   uint32_t count = 99u;
   enum iep2_build_status status;
   uint32_t i;
   int untouched = 1;

   memset(table, 0xA5, sizeof(table));
   status = iep2_build(job, table, cap, &count);
   CHECK(status == want, "%s: status %s, want %s", name,
         iep2_build_status_text(status), iep2_build_status_text(want));
   CHECK(count == 0u, "%s: entry count %u, want 0", name, count);
   for (i = 0u; i < (uint32_t)sizeof(table); i++) {
      if (((const unsigned char *)table)[i] != 0xA5u) {
         untouched = 0;
         break;
      }
   }
   CHECK(untouched != 0, "%s: the output buffer was written", name);
}

static void
test_tables (void)
{
   struct iep2_job job;

   job = job_720(IEP2_FIELD_TFF);
   check_table(&job, expect_720, IEP2_WTAB_ENTRIES, "720x480 TFF");
   check_writable_set(&job, "720x480 TFF");
   check_kernel_offsets(&job);

   job = job_1920(IEP2_FIELD_BFF);
   check_table(&job, expect_1920, IEP2_WTAB_ENTRIES, "1920x1080 BFF");
   check_writable_set(&job, "1920x1080 BFF");
}

static void
test_true_mv (void)
{
   struct iep2_job job;
   RKG_VID_REG_ENTRY table[IEP2_WTAB_ENTRIES];
   uint32_t count = 0u;
   int ix;
   enum iep2_build_status status;

   /* 直方图的第二组取值算出的表。 */
   job = job_720(IEP2_FIELD_TFF);
   job.mv_list[0] = 3;
   job.mv_list[1] = -2;
   job.mv_list[2] = -5;
   job.mv_vld[0] = 1u;
   job.mv_vld[1] = 1u;
   job.mv_vld[2] = 1u;
   status = iep2_build(&job, table, IEP2_WTAB_ENTRIES, &count);
   CHECK(status == IEP2_BUILD_OK, "true mv 3b: status %s",
         iep2_build_status_text(status));
   ix = find_entry(table, count, IEP2_R_MV_TRU_LIST(0u));
   CHECK(ix >= 0 && table[ix].Value == 0x00EDF90Du, "0x128 = 0x%08X, want 0x00EDF90D",
         ix >= 0 ? table[ix].Value : 0u);
   ix = find_entry(table, count, IEP2_R_MV_TRU_LIST(1u));
   CHECK(ix >= 0 && table[ix].Value == 0x00000000u, "0x12C = 0x%08X, want 0",
         ix >= 0 ? table[ix].Value : 0u);

   /* 直方图的第三组取值算出的表：八项全有效。 */
   job = job_1920(IEP2_FIELD_BFF);
   job.mv_list[0] = 2;
   job.mv_list[1] = -3;
   job.mv_list[2] = 5;
   job.mv_list[3] = 6;
   job.mv_list[4] = -28;
   job.mv_list[5] = 27;
   job.mv_list[6] = -1;
   job.mv_list[7] = 4;
   memset(job.mv_vld, 1, sizeof(job.mv_vld));
   status = iep2_build(&job, table, IEP2_WTAB_ENTRIES, &count);
   CHECK(status == IEP2_BUILD_OK, "true mv 3c: status %s",
         iep2_build_status_text(status));
   ix = find_entry(table, count, IEP2_R_MV_TRU_LIST(0u));
   CHECK(ix >= 0 && table[ix].Value == 0x1915F509u, "0x128 = 0x%08X, want 0x1915F509",
         ix >= 0 ? table[ix].Value : 0u);
   ix = find_entry(table, count, IEP2_R_MV_TRU_LIST(1u));
   CHECK(ix >= 0 && table[ix].Value == 0x11FD6D91u, "0x12C = 0x%08X, want 0x11FD6D91",
         ix >= 0 ? table[ix].Value : 0u);
}

static void
test_reject_order (void)
{
   struct iep2_job job;

   job = job_720(IEP2_FIELD_TFF);

   check_reject(&job, IEP2_WTAB_ENTRIES - 1u, IEP2_BUILD_CAP, "cap 59");

   {
      struct iep2_job bad = job;
      bad.width = 1921u;
      check_reject(&bad, IEP2_WTAB_ENTRIES, IEP2_BUILD_SIZE, "width 1921");
   }
   {
      struct iep2_job bad = job;
      bad.height = 1089u;
      check_reject(&bad, IEP2_WTAB_ENTRIES, IEP2_BUILD_SIZE, "height 1089");
   }
   {
      struct iep2_job bad = job;
      bad.width = 0u;
      check_reject(&bad, IEP2_WTAB_ENTRIES, IEP2_BUILD_SIZE, "width 0");
   }
   {
      struct iep2_job bad = job;
      bad.field_order = 2u;
      check_reject(&bad, IEP2_WTAB_ENTRIES, IEP2_BUILD_FIELD, "field 2");
   }
   {
      struct iep2_job bad = job;
      bad.src_stride = 766u;
      check_reject(&bad, IEP2_WTAB_ENTRIES, IEP2_BUILD_STRIDE, "src stride 766");
   }
   {
      struct iep2_job bad = job;
      bad.src_stride = 704u;
      check_reject(&bad, IEP2_WTAB_ENTRIES, IEP2_BUILD_STRIDE, "src stride 704");
   }
   {
      struct iep2_job bad = job;
      bad.dst_stride = 0x40000u;
      check_reject(&bad, IEP2_WTAB_ENTRIES, IEP2_BUILD_STRIDE, "dst stride 0x40000");
   }
   {
      struct iep2_job bad = job;
      bad.nxt_uv = 0u;
      check_reject(&bad, IEP2_WTAB_ENTRIES, IEP2_BUILD_ADDR, "next uv 0");
   }
}

static void
test_lower_bound (void)
{
   struct iep2_job job;
   RKG_VID_REG_ENTRY table[IEP2_WTAB_ENTRIES];
   uint32_t count = 0u;
   int ix;
   enum iep2_build_status status;

   job = job_720(IEP2_FIELD_TFF);
   job.width = 16u;
   job.height = 4u;
   job.src_stride = 16u;
   job.dst_stride = 16u;
   status = iep2_build(&job, table, IEP2_WTAB_ENTRIES, &count);
   CHECK(status == IEP2_BUILD_OK, "16x4: status %s", iep2_build_status_text(status));
   ix = find_entry(table, count, IEP2_R_SRC_IMG_SIZE);
   CHECK(ix >= 0 && table[ix].Value == 0x0003000Fu, "16x4: 0x038 = 0x%08X, want 0x0003000F",
         ix >= 0 ? table[ix].Value : 0u);
}

static void
test_priv (void)
{
   RKG_VID_SUB_ENC_PRIV priv;
   uint64_t seq;

   iep2_fill_priv(&priv, IEP2_WTAB_ENTRIES, 7u);
   CHECK(sizeof(priv) == RKG_VID_SUB_ENC_PRIV_SIZE, "private data is %u bytes, want %u",
         (unsigned)sizeof(priv), (unsigned)RKG_VID_SUB_ENC_PRIV_SIZE);
   CHECK(priv.Table.Magic == RKG_VID_SUB_PRIV_MAGIC, "magic 0x%08X",
         (unsigned)priv.Table.Magic);
   CHECK(priv.Table.Version == RKG_VID_SUB_PRIV_VERSION, "version %u",
         (unsigned)priv.Table.Version);
   CHECK(priv.Table.Unit == RKG_VID_SUB_UNIT_IEP2, "unit %u, want %u",
         (unsigned)priv.Table.Unit, (unsigned)RKG_VID_SUB_UNIT_IEP2);
   CHECK(priv.Table.Format == RKG_VID_SUB_FMT_IEP2, "format 0x%03X, want 0x%03X",
         (unsigned)priv.Table.Format, (unsigned)RKG_VID_SUB_FMT_IEP2);
   CHECK(priv.Table.Count == IEP2_WTAB_ENTRIES, "count %u", (unsigned)priv.Table.Count);
   CHECK(priv.Table.Flags == 0u, "header flags 0x%X", (unsigned)priv.Table.Flags);
   seq = priv.UserSeq;
   CHECK(seq == 7u, "user seq %llu, want 7", (unsigned long long)seq);
}

static void
test_status_text (void)
{
   CHECK(strcmp(iep2_build_status_text(IEP2_BUILD_OK), "ok") == 0, "text of ok");
   CHECK(strcmp(iep2_build_status_text(IEP2_BUILD_CAP), "cap") == 0, "text of cap");
   CHECK(strcmp(iep2_build_status_text(IEP2_BUILD_SIZE), "size") == 0, "text of size");
   CHECK(strcmp(iep2_build_status_text(IEP2_BUILD_FIELD), "field") == 0, "text of field");
   CHECK(strcmp(iep2_build_status_text(IEP2_BUILD_STRIDE), "stride") == 0, "text of stride");
   CHECK(strcmp(iep2_build_status_text(IEP2_BUILD_ADDR), "addr") == 0, "text of addr");
}

int
main (void)
{
   test_tables();
   test_true_mv();
   test_reject_order();
   test_lower_bound();
   test_priv();
   test_status_text();

   if (failures != 0) {
      printf("rkiep2_wtab: %d check(s) failed\n", failures);
      return 1;
   }
   printf("rkiep2_wtab: all checks passed\n");
   return 0;
}
