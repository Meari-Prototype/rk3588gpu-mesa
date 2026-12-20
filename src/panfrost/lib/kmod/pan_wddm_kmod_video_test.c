/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * kmod 视频入口的纯判定 PC 单测（meson test，仅 x64 host）。测
 * pan_wddm_kmod_video.h 的静态内联判定与结构布局：命令缓冲句柄与映射结果的布局、
 * 建上下文参数核对、建上下文私有数据填写、回填私有数据大小核对、映射与解映射参数、
 * 登记表与等不到的在途作业集合。判定不发内核调用、不打日志，直接传入值。0xE08
 * VIDEO_STATE 的读数判定在前端公共层，单测在 d3d10umd 的 VideoCore_test.cpp。
 *
 * 真实输入：私有数据大小取契约头的 RKG_VID_CTX_PRIV_SIZE(16) 与
 * RKG_VID_SUB_PRIV_SIZE(3088)，另传入差 1 的边界。解映射的参数核对与登记表用
 * 开发板实测的首个解码块地址 0x10200000 与四种块大小。
 *
 * 只输出文本，不建窗口，不访问开发板。末行 RESULT PASS，退出码非 0 表示失败。
 * 文档：UMC-KMOD-SUB
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_wddm_kmod_video.h"

static unsigned fails;

static void
check_bool(const char *name, bool got, bool want)
{
   bool pass = got == want;

   printf("%s  %-46s got=%u (want %u)\n", pass ? "PASS" : "FAIL", name,
          (unsigned)got, (unsigned)want);
   if (!pass)
      fails++;
}

static void
check_u32(const char *name, uint32_t got, uint32_t want)
{
   bool pass = got == want;

   printf("%s  %-46s got=0x%08X (want 0x%08X)\n", pass ? "PASS" : "FAIL", name,
          (unsigned)got, (unsigned)want);
   if (!pass)
      fails++;
}

static void
check_int(const char *name, int got, int want)
{
   bool pass = got == want;

   printf("%s  %-46s got=%d (want %d)\n", pass ? "PASS" : "FAIL", name, got,
          want);
   if (!pass)
      fails++;
}

static void
check_u64(const char *name, uint64_t got, uint64_t want)
{
   bool pass = got == want;

   printf("%s  %-46s got=%" PRIu64 " (want %" PRIu64 ")\n",
          pass ? "PASS" : "FAIL", name, got, want);
   if (!pass)
      fails++;
}

/* 登记表的扩容函数：总是失败，模拟内存不足。 */
static void *
video_test_grow_fail(void *ptr, size_t bytes)
{
   (void)ptr;
   (void)bytes;
   return NULL;
}

int
main(void)
{
   /* 0. 命令缓冲句柄的布局：字节数 size 放在分配句柄之后的 4 字节里，64 位与
    *    32 位指针下结构都是 32 字节（前端的镜像 vd_cmdbuf 按同一布局读写）。 */
   check_u32("cmdbuf offsetof(size)",
             (uint32_t)offsetof(struct pan_wddm_kmod_video_cmdbuf, size), 12u);
   check_u32("cmdbuf offsetof(gpu_va)",
             (uint32_t)offsetof(struct pan_wddm_kmod_video_cmdbuf, gpu_va), 16u);
   check_u32("cmdbuf sizeof",
             (uint32_t)sizeof(struct pan_wddm_kmod_video_cmdbuf), 32u);
   check_u32("map_result sizeof",
             (uint32_t)sizeof(struct pan_wddm_kmod_video_map_result), 8u);

   /* 4. 建上下文参数核对：节点序 1～63、单元号 1～5、私有数据整份 16 字节。
    *    不再要求节点序与单元号对应：节点序 1、2、3、5 与单元号 1～5 的每种组合
    *    都过（节点序 3、5 是三个、五个单元都起来时的编码节点与最后一个节点）。 */
   {
      static const uint32_t ords[] = { 1u, 2u, 3u, 5u };
      bool all = true;

      for (unsigned i = 0; i < sizeof(ords) / sizeof(ords[0]); i++) {
         for (uint32_t u = RKG_VID_SUB_UNIT_VDPU381; u <= RKG_VID_SUB_UNIT_RKJPEGD; u++)
            all = all && pan_wddm_kmod_video_ctx_args_ok(ords[i], u, 16);
      }
      check_bool("ctx args nodes 1/2/3/5 x units 1..5", all, true);
   }
   check_bool("ctx args node63 unit1 (upper bound)",
              pan_wddm_kmod_video_ctx_args_ok(63, 1, 16), true);
   check_bool("ctx args node0 (3D)",
              pan_wddm_kmod_video_ctx_args_ok(0, 1, 16), false);
   check_bool("ctx args node64",
              pan_wddm_kmod_video_ctx_args_ok(64, 1, 16), false);
   check_bool("ctx args node 0xFFFFFFFF",
              pan_wddm_kmod_video_ctx_args_ok(0xFFFFFFFFu, 1, 16), false);
   check_bool("ctx args unit0",
              pan_wddm_kmod_video_ctx_args_ok(1, 0, 16), false);
   /* 单元 6 是契约头的 VEPU121（四核 JPEG 编码），不是本层建上下文的五个单元之一。 */
   check_bool("ctx args unit6 (VEPU121)",
              pan_wddm_kmod_video_ctx_args_ok(1, RKG_VID_SUB_UNIT_VEPU121, 16), false);
   /* 单元 7 是 RGA3（视频处理分流的作业上下文），收；单元 8（IEP2，硬件去隔行）
    * 自本包起也收（IEP2 上下文的建与结果读回都要它）；单元 6（VEPU121）与单元 9
    * 及更大的单元号都不收。 */
   check_bool("ctx args unit7 (RGA3)",
              pan_wddm_kmod_video_ctx_args_ok(3, RKG_VID_SUB_UNIT_RGA3, 16), true);
   check_bool("ctx args unit8 (IEP2)",
              pan_wddm_kmod_video_ctx_args_ok(1, RKG_VID_SUB_UNIT_IEP2, 16), true);
   check_bool("ctx args unit9",
              pan_wddm_kmod_video_ctx_args_ok(1, 9u, 16), false);
   check_bool("ctx args priv15",
              pan_wddm_kmod_video_ctx_args_ok(1, 1, 15), false);
   check_bool("ctx args priv17",
              pan_wddm_kmod_video_ctx_args_ok(1, 1, 17), false);
   /* 私有数据大小取契约头，不写死 16。 */
   check_bool("ctx priv size == RKG_VID_CTX_PRIV_SIZE",
              pan_wddm_kmod_video_ctx_args_ok(1, RKG_VID_SUB_UNIT_VDPU381,
                                              RKG_VID_CTX_PRIV_SIZE), true);

   /* 5. 建上下文私有数据填写：魔数、版本、单元、标志、保留逐项核。 */
   {
      RKG_VID_CTX_PRIV p;

      memset(&p, 0xAB, sizeof(p));   /* 脏输入：填完应把所有字段摆正 */
      pan_wddm_kmod_video_fill_ctx_priv_unit(&p, RKG_VID_SUB_UNIT_VDPU381);
      check_u32("priv Magic", p.Magic, (uint32_t)RKG_VID_CTX_PRIV_MAGIC);
      check_u32("priv Version", p.Version, RKG_VID_CTX_PRIV_VERSION);
      check_u32("priv Unit", p.Unit, RKG_VID_SUB_UNIT_VDPU381);
      check_u32("priv Flags", p.Flags, RKG_VID_CTX_FLAGS_NONE);
      check_u32("priv Reserved", p.Reserved, 0);

      /* AV1 的上下文：单元 VDPU981，其余同上。 */
      memset(&p, 0xAB, sizeof(p));
      pan_wddm_kmod_video_fill_ctx_priv_unit(&p, RKG_VID_SUB_UNIT_VDPU981);
      check_u32("priv av1 Magic", p.Magic, (uint32_t)RKG_VID_CTX_PRIV_MAGIC);
      check_u32("priv av1 Unit", p.Unit, RKG_VID_SUB_UNIT_VDPU981);
      check_u32("priv av1 Flags", p.Flags, RKG_VID_CTX_FLAGS_NONE);
      check_u32("priv av1 Reserved", p.Reserved, 0);

      /* AV1 关、编码开时节点 2 是编码核（单元 3）：节点序 2 与单元 3 的组合参数
       * 核对通过，私有数据的单元号是 3，魔数与版本照旧。 */
      check_bool("ctx args node2 unit3 (VEPU580 on node 2)",
                 pan_wddm_kmod_video_ctx_args_ok(2, RKG_VID_SUB_UNIT_VEPU580,
                                                 RKG_VID_CTX_PRIV_SIZE), true);
      memset(&p, 0xAB, sizeof(p));
      pan_wddm_kmod_video_fill_ctx_priv_unit(&p, RKG_VID_SUB_UNIT_VEPU580);
      check_u32("priv node2 unit3 Magic", p.Magic, (uint32_t)RKG_VID_CTX_PRIV_MAGIC);
      check_u32("priv node2 unit3 Version", p.Version, RKG_VID_CTX_PRIV_VERSION);
      check_u32("priv node2 unit3 Unit", p.Unit, 3u);
      check_u32("priv node2 unit3 Flags", p.Flags, RKG_VID_CTX_FLAGS_NONE);
      check_u32("priv node2 unit3 Reserved", p.Reserved, 0);
   }

   /* 6. 回填私有数据大小核对：不小于 RKG_VID_SUB_PRIV_SIZE(3088)。 */
    check_bool("backfill == 3088",
               pan_wddm_kmod_video_backfill_size_ok(RKG_VID_SUB_PRIV_SIZE), true);
    check_bool("backfill 3096",
               pan_wddm_kmod_video_backfill_size_ok(3096), true);
    check_bool("backfill 3087",
               pan_wddm_kmod_video_backfill_size_ok(3087), false);
    check_bool("backfill 0",
               pan_wddm_kmod_video_backfill_size_ok(0), false);

    /* 6b. 提交私有数据的表头与字节数：解码表 3088、编码表 16408，单元与字节数
     *     必须相合（单元 3、6、8 是 16408，其余是 3088）。解码表另有带用户序号的
     *     3096（RKG_VID_SUB_DEC_PRIV，契约头第 21.2 节）：只在用户序号非 0 与单元
     *     是解码单元时接受。 */
    {
       RKG_VID_SUB_PRIV decode;
       RKG_VID_SUB_DEC_PRIV dec_seq;
       RKG_VID_SUB_ENC_PRIV encode;
       const char *field = NULL;
       uint64_t value = 0;

       memset(&decode, 0, sizeof(decode));
       decode.Magic = (uint32_t)RKG_VID_SUB_PRIV_MAGIC;
       decode.Version = (uint16_t)RKG_VID_SUB_PRIV_VERSION;
       decode.Unit = (uint16_t)RKG_VID_SUB_UNIT_VDPU381;
       check_bool("sub priv decode 3088",
                  pan_wddm_kmod_video_sub_priv_check(&decode, 3088, &field,
                                                     &value), true);
       check_bool("sub priv decode 16408",
                  pan_wddm_kmod_video_sub_priv_check(&decode, 16408, &field,
                                                     &value), false);

       /* 不足 16 字节头的私有数据：不读 Magic 等字段，按字节数拒绝。表里放一个
        * 错的 Magic，读了头就会报 Magic 而不是字节数。 */
       decode.Magic = 0u;
       field = NULL;
       value = 0;
       check_bool("sub priv 2 bytes refused",
                  pan_wddm_kmod_video_sub_priv_check(&decode, 2, &field,
                                                     &value), false);
       check_bool("sub priv 2 bytes: field is PrivateDriverDataSize",
                  field != NULL && strcmp(field, "PrivateDriverDataSize") == 0,
                  true);
       check_u64("sub priv 2 bytes: value", value, 2u);
       decode.Magic = (uint32_t)RKG_VID_SUB_PRIV_MAGIC;

       memset(&dec_seq, 0, sizeof(dec_seq));
       dec_seq.Table = decode;
       dec_seq.UserSeq = 1u;
       check_bool("sub priv decode 3096 with user sequence",
                  pan_wddm_kmod_video_sub_priv_check(
                     (const RKG_VID_SUB_PRIV *)&dec_seq,
                     (uint32_t)sizeof(dec_seq), &field, &value),
                  true);
       dec_seq.UserSeq = 0u;
       field = NULL;
       value = 0;
       check_bool("sub priv decode 3096 without user sequence",
                  pan_wddm_kmod_video_sub_priv_check(
                     (const RKG_VID_SUB_PRIV *)&dec_seq,
                     (uint32_t)sizeof(dec_seq), &field, &value),
                  false);
       check_bool("sub priv decode 3096 without user sequence: field is UserSeq",
                  field != NULL && strcmp(field, "UserSeq") == 0, true);
       check_u64("sub priv decode 3096 without user sequence: value", value, 0u);

       dec_seq.UserSeq = 1u;
       dec_seq.Table.Unit = (uint16_t)RKG_VID_SUB_UNIT_VDPU981;
       check_bool("sub priv decode unit2 3096 accepted",
                  pan_wddm_kmod_video_sub_priv_check(
                     (const RKG_VID_SUB_PRIV *)&dec_seq,
                     (uint32_t)sizeof(dec_seq), &field, &value),
                  true);
       dec_seq.Table.Unit = (uint16_t)RKG_VID_SUB_UNIT_VDPU121;
       check_bool("sub priv decode unit4 3096 accepted",
                  pan_wddm_kmod_video_sub_priv_check(
                     (const RKG_VID_SUB_PRIV *)&dec_seq,
                     (uint32_t)sizeof(dec_seq), &field, &value),
                  true);
       dec_seq.Table.Unit = (uint16_t)RKG_VID_SUB_UNIT_RKJPEGD;
       check_bool("sub priv decode unit5 3096 accepted",
                  pan_wddm_kmod_video_sub_priv_check(
                     (const RKG_VID_SUB_PRIV *)&dec_seq,
                     (uint32_t)sizeof(dec_seq), &field, &value),
                  true);
       dec_seq.Table.Unit = (uint16_t)RKG_VID_SUB_UNIT_RGA3;
       check_bool("sub priv RGA3 3096 refused",
                  pan_wddm_kmod_video_sub_priv_check(
                     (const RKG_VID_SUB_PRIV *)&dec_seq,
                     (uint32_t)sizeof(dec_seq), &field, &value),
                  false);

       memset(&encode, 0, sizeof(encode));
       encode.Table.Magic = (uint32_t)RKG_VID_SUB_PRIV_MAGIC;
       encode.Table.Version = (uint16_t)RKG_VID_SUB_PRIV_VERSION;
       encode.Table.Unit = (uint16_t)RKG_VID_SUB_UNIT_VEPU580;
       check_bool("sub priv encode 16408",
                  pan_wddm_kmod_video_sub_priv_check(
                     (const RKG_VID_SUB_PRIV *)&encode, 16408, &field, &value),
                  true);
       check_bool("sub priv encode 3088",
                  pan_wddm_kmod_video_sub_priv_check(
                     (const RKG_VID_SUB_PRIV *)&encode, 3088, &field, &value),
                  false);
       check_bool("sub priv encode 3096 refused",
                  pan_wddm_kmod_video_sub_priv_check(
                     (const RKG_VID_SUB_PRIV *)&encode, 3096, &field, &value),
                  false);
       encode.Table.Unit = (uint16_t)RKG_VID_SUB_UNIT_VEPU121;
       check_bool("sub priv encode unit6 16408",
                  pan_wddm_kmod_video_sub_priv_check(
                     (const RKG_VID_SUB_PRIV *)&encode, 16408, &field, &value),
                  true);
       encode.Table.Unit = (uint16_t)RKG_VID_SUB_UNIT_IEP2;
       check_bool("sub priv encode unit8 16408",
                  pan_wddm_kmod_video_sub_priv_check(
                     (const RKG_VID_SUB_PRIV *)&encode, 16408, &field, &value),
                  true);
    }

    /* 7. 映射参数：size_in_pages 非 0 且 addr_min + size <= addr_max。
     *    开发板三组实测值：
     *    命令缓冲 0x10000 → 16 pages (64 KiB)；预留区起点 0x200000 =
     *    addr_min (0x100000) + 0x100000 (128 pages)；首个解码块 0x10200000 在
     *    addr_max (0xFFE00000) 之内，大小 2 MiB = 512 pages →
     *    0x100000 + 0x200000 = 0x300000 <= 0xFFE00000。 */
    check_bool("map_params 16 pages (64 KiB cmdbuf)",
               pan_wddm_kmod_video_map_params_ok(16), true);
    check_bool("map_params 128 pages (512 KiB, reserved start)",
               pan_wddm_kmod_video_map_params_ok(128), true);
    check_bool("map_params 512 pages (2 MiB, first decode block)",
               pan_wddm_kmod_video_map_params_ok(512), true);
    /* 最大可映射范围：(addr_max - addr_min) / 4096 = 0xFFD00000 / 0x1000
     * = 0xFFD00 = 1047808 pages. */
    check_bool("map_params max (1047808 pages)",
               pan_wddm_kmod_video_map_params_ok(1047808), true);
    check_bool("map_params overflow (1047809 pages)",
               pan_wddm_kmod_video_map_params_ok(1047809), false);
    check_bool("map_params zero pages rejected",
               pan_wddm_kmod_video_map_params_ok(0), false);
    /* 单页 */
    check_bool("map_params 1 page (4 KiB)",
               pan_wddm_kmod_video_map_params_ok(1), true);

    /* 8. 栅栏信号值单调：current + 1。 */
    {
       uint64_t v0 = 0, v1 = 1, v2 = 100;

       check_u64("signal_next from 0",
                 pan_wddm_kmod_video_signal_value_next(v0), v1);
       check_u64("signal_next from 1",
                 pan_wddm_kmod_video_signal_value_next(v1), 2);
       check_u64("signal_next from 100",
                 pan_wddm_kmod_video_signal_value_next(v2), 101);
       check_bool("signal monotonically increasing",
                  pan_wddm_kmod_video_signal_value_next(v0) > v0, true);
       check_bool("signal next(100) > next(1)",
                  pan_wddm_kmod_video_signal_value_next(v2) >
                  pan_wddm_kmod_video_signal_value_next(v1), true);
    }

   /* 9. 解映射参数核对。真实输入（开发板实测）：首个解码块的地址 0x10200000，
    *    配四种块的大小：私有表 28,672、176×144 的码流块 2,097,152、1080p 的
    *    码流块 3,211,264、1080p 两层表面 6,684,672。 */
   {
      const uint64_t va = 0x10200000ull;

      check_u32("unmap board priv 28672",
                pan_wddm_kmod_video_unmap_params_check(va, 28672),
                PAN_WDDM_VIDEO_UNMAP_OK);
      check_u32("unmap board bitstream 2097152",
                pan_wddm_kmod_video_unmap_params_check(va, 2097152),
                PAN_WDDM_VIDEO_UNMAP_OK);
      check_u32("unmap board bitstream 3211264",
                pan_wddm_kmod_video_unmap_params_check(va, 3211264),
                PAN_WDDM_VIDEO_UNMAP_OK);
      check_u32("unmap board surface 6684672",
                pan_wddm_kmod_video_unmap_params_check(va, 6684672),
                PAN_WDDM_VIDEO_UNMAP_OK);

      check_u32("unmap va 0",
                pan_wddm_kmod_video_unmap_params_check(0, 28672),
                PAN_WDDM_VIDEO_UNMAP_VA_ZERO);
      check_u32("unmap va not page aligned",
                pan_wddm_kmod_video_unmap_params_check(va + 0x800, 28672),
                PAN_WDDM_VIDEO_UNMAP_VA_UNALIGNED);
      check_u32("unmap size 0",
                pan_wddm_kmod_video_unmap_params_check(va, 0),
                PAN_WDDM_VIDEO_UNMAP_SIZE_ZERO);
      check_u32("unmap size not page aligned",
                pan_wddm_kmod_video_unmap_params_check(va, 28672 + 1),
                PAN_WDDM_VIDEO_UNMAP_SIZE_UNALIGNED);

      /* 范围的两端：起点等于下界、末尾等于上界通过；低一页、高一页拒绝。
       * 0x1FFFF4000 是 4 GiB 以上的 3D 地址，不是视频映射。 */
      check_u32("unmap at window start",
                pan_wddm_kmod_video_unmap_params_check(
                   PAN_WDDM_VIDEO_ADDR_MIN, 4096),
                PAN_WDDM_VIDEO_UNMAP_OK);
      check_u32("unmap below window start",
                pan_wddm_kmod_video_unmap_params_check(
                   PAN_WDDM_VIDEO_ADDR_MIN - 4096, 4096),
                PAN_WDDM_VIDEO_UNMAP_OUT_OF_RANGE);
      check_u32("unmap ends at window end",
                pan_wddm_kmod_video_unmap_params_check(
                   PAN_WDDM_VIDEO_ADDR_MAX - 2097152, 2097152),
                PAN_WDDM_VIDEO_UNMAP_OK);
      check_u32("unmap crosses window end",
                pan_wddm_kmod_video_unmap_params_check(
                   PAN_WDDM_VIDEO_ADDR_MAX - 2097152 + 4096, 2097152),
                PAN_WDDM_VIDEO_UNMAP_OUT_OF_RANGE);
      check_u32("unmap va above 4 GiB",
                pan_wddm_kmod_video_unmap_params_check(0x1FFFF4000ull, 4096),
                PAN_WDDM_VIDEO_UNMAP_OUT_OF_RANGE);
      check_u32("unmap va + size wraps",
                pan_wddm_kmod_video_unmap_params_check(
                   va, UINT64_MAX - 4095),
                PAN_WDDM_VIDEO_UNMAP_OUT_OF_RANGE);
   }

   /* 10. 字节数折成页数：映射与解映射同一种取整，四个实测大小都是整页。 */
   check_u64("pages 28672", pan_wddm_kmod_video_size_to_pages(28672), 7);
   check_u64("pages 2097152", pan_wddm_kmod_video_size_to_pages(2097152), 512);
   check_u64("pages 3211264", pan_wddm_kmod_video_size_to_pages(3211264), 784);
   check_u64("pages 6684672", pan_wddm_kmod_video_size_to_pages(6684672), 1632);
   check_u64("pages 0", pan_wddm_kmod_video_size_to_pages(0), 0);
   check_u64("pages 1 byte", pan_wddm_kmod_video_size_to_pages(1), 1);
   check_u64("pages 4097 bytes", pan_wddm_kmod_video_size_to_pages(4097), 2);

   /* 11. 登记表：解映射只释放表里有的映射。地址沿用上面的实测值，一个解码器
    *     的 9 块按 4 个作业槽各码流与私有表、再加行缓冲登记。 */
   {
      static const int dev_a = 0, dev_b = 0;
      struct pan_wddm_kmod_video_va_table t;
      const uint64_t base = 0x10200000ull;
      uint64_t recorded = 1;
      bool ok = true;

      memset(&t, 0, sizeof(t));

      /* 空表里什么都摘不到（没映射过的地址不释放）。 */
      check_u32("take from empty table",
                pan_wddm_kmod_video_va_take(&t, &dev_a, base, 28672, &recorded,
                                            NULL),
                PAN_WDDM_VIDEO_VA_ABSENT);
      check_u64("take from empty table reports size 0", recorded, 0);

      for (uint32_t i = 0; i < 9; i++)
         ok &= pan_wddm_kmod_video_va_add(&t, &dev_a, base + i * 0x400000ull,
                                          (i & 1) ? 28672 : 3211264,
                                          0x80002540u + i);
      check_bool("add nine blocks", ok, true);
      check_u32("nine blocks recorded", t.count, 9);

      /* 块中间的地址、别的设备上的同一地址都不是这条映射。 */
      check_u32("take inside a block",
                pan_wddm_kmod_video_va_take(&t, &dev_a, base + 4096, 3211264,
                                            &recorded, NULL),
                PAN_WDDM_VIDEO_VA_ABSENT);
      check_u32("take on another device",
                pan_wddm_kmod_video_va_take(&t, &dev_b, base, 3211264,
                                            &recorded, NULL),
                PAN_WDDM_VIDEO_VA_ABSENT);

      /* 大小与映射时不同：不摘，带出表里的大小。 */
      check_u32("take with another size",
                pan_wddm_kmod_video_va_take(&t, &dev_a, base, 28672, &recorded,
                                            NULL),
                PAN_WDDM_VIDEO_VA_SIZE_MISMATCH);
      check_u64("mismatch reports the mapped size", recorded, 3211264);
      check_u32("mismatch keeps the record", t.count, 9);

      /* 正常解映射摘掉一条；同一地址再来一次摘不到（重复解映射不释放）。 */
      check_u32("take first block",
                pan_wddm_kmod_video_va_take(&t, &dev_a, base, 3211264,
                                            &recorded, NULL),
                PAN_WDDM_VIDEO_VA_TAKEN);
      check_u32("eight blocks left", t.count, 8);
      check_u32("take first block again",
                pan_wddm_kmod_video_va_take(&t, &dev_a, base, 3211264,
                                            &recorded, NULL),
                PAN_WDDM_VIDEO_VA_ABSENT);

      /* 摘掉一条之后其余八条都还查得到。 */
      ok = true;
      for (uint32_t i = 1; i < 9; i++)
         ok &= pan_wddm_kmod_video_va_find(&t, &dev_a,
                                           base + i * 0x400000ull) >= 0;
      check_bool("other eight blocks still recorded", ok, true);

      /* VidMm 把释放的起点再分出去：新映射登记后，按旧大小来的解映射不摘它。 */
      check_bool("re-add the freed address",
                 pan_wddm_kmod_video_va_add(&t, &dev_a, base, 6684672,
                                            0x80002600u), true);
      check_u32("stale unmap with the old size",
                pan_wddm_kmod_video_va_take(&t, &dev_a, base, 3211264,
                                            &recorded, NULL),
                PAN_WDDM_VIDEO_VA_SIZE_MISMATCH);

      /* 同一键再登记是整条覆盖，不多出一条：摘到的是新的大小与分配句柄。 */
      check_bool("add the same key again",
                 pan_wddm_kmod_video_va_add(&t, &dev_a, base, 2097152,
                                            0x80002601u), true);
      check_u32("same key does not add a record", t.count, 9);
      {
         uint32_t alloc = 0;

         check_u32("take sees the new size",
                   pan_wddm_kmod_video_va_take(&t, &dev_a, base, 2097152,
                                               &recorded, &alloc),
                   PAN_WDDM_VIDEO_VA_TAKEN);
         check_u32("take returns the new allocation", alloc, 0x80002601u);
      }

      /* 同一起点在两个设备上是两条。 */
      check_bool("add on another device",
                 pan_wddm_kmod_video_va_add(&t, &dev_b, base + 0x400000ull,
                                            28672, 0x80002602u), true);
      check_u32("two devices two records", t.count, 9);

      /* 超过初始容量正常登记。 */
      ok = true;
      for (uint32_t i = 0; i < 64; i++)
         ok &= pan_wddm_kmod_video_va_add(&t, &dev_b,
                                          0x20000000ull + i * 0x1000ull, 4096,
                                          0x80003000u + i);
      check_bool("add past the first capacity", ok, true);
      check_u32("records after growth", t.count, 73);
      check_u32("take after growth",
                pan_wddm_kmod_video_va_take(&t, &dev_b,
                                            0x20000000ull + 63 * 0x1000ull,
                                            4096, &recorded, NULL),
                PAN_WDDM_VIDEO_VA_TAKEN);

      free(t.recs);
   }

   /* 11b. 登记表没有项数上限，并且每条带回映射的分配句柄（解映射按它解除钉住）。
    *      大小取开发板实测的 640×480 NV12 一份 589824 字节，句柄取开发板实测的
    *      0x80002540 并按 0x40 递增，起点从开发板实测的首块 0x10200000 起按
    *      4 KiB 粒度紧排（开发板上的映射起点 0x12887000 只按 4 KiB 对齐）。
    *      · 70 块全部登记，记 70 项（固定 64 项的旧表在第 65 块失败）；
    *      · 按起点逆序摘 70 块，每块带回原句柄与原大小，表回到 0 项并释放内存；
    *      · 扩容失败：空表的第 1 次与满 32 项时的第 33 次登记回 false，表的
    *        条数、内存与已有的条目都不变；恢复扩容之后正常登记。 */
   {
      static const int dev_a = 0;
      const uint64_t base = 0x10200000ull;
      const uint64_t size = 589824;
      struct pan_wddm_kmod_video_va_table t;
      uint64_t recorded = 0;
      uint32_t alloc = 0;
      bool ok = true;

      memset(&t, 0, sizeof(t));
      for (uint32_t i = 0; i < 70; i++)
         ok &= pan_wddm_kmod_video_va_add(&t, &dev_a, base + i * size, size,
                                          0x80002540u + i * 0x40u);
      check_bool("add 70 blocks of 589824 bytes", ok, true);
      check_u32("70 blocks recorded", t.count, 70);

      ok = true;
      for (uint32_t k = 0; k < 70; k++) {
         const uint32_t i = 69u - k;

         ok &= pan_wddm_kmod_video_va_take(&t, &dev_a, base + i * size, size,
                                           &recorded, &alloc) ==
               PAN_WDDM_VIDEO_VA_TAKEN;
         ok &= alloc == 0x80002540u + i * 0x40u && recorded == size;
         ok &= t.count == i;
      }
      check_bool("take 70 blocks in reverse, each with its handle", ok, true);
      check_u32("table empty after 70 takes", t.count, 0);
      check_bool("empty table released its memory",
                 t.recs == NULL && t.cap == 0, true);

      /* 摘不到时句柄写 0（调用方据此不解除任何钉住）。 */
      alloc = 1;
      check_u32("take from the emptied table",
                pan_wddm_kmod_video_va_take(&t, &dev_a, base, size, &recorded,
                                            &alloc),
                PAN_WDDM_VIDEO_VA_ABSENT);
      check_u32("absent take reports handle 0", alloc, 0);

      t.grow = video_test_grow_fail;
      check_bool("first add with a failing grow",
                 pan_wddm_kmod_video_va_add(&t, &dev_a, base, size,
                                            0x80002540u), false);
      check_bool("failed first add leaves the table empty",
                 t.count == 0 && t.cap == 0 && t.recs == NULL, true);

      t.grow = NULL;
      ok = true;
      for (uint32_t i = 0; i < 32; i++)
         ok &= pan_wddm_kmod_video_va_add(&t, &dev_a, base + i * size, size,
                                          0x80002540u + i * 0x40u);
      check_bool("add 32 blocks", ok, true);
      check_u32("capacity after 32 blocks", t.cap, 32);
      {
         const struct pan_wddm_kmod_video_va_rec *recs = t.recs;

         t.grow = video_test_grow_fail;
         check_bool("33rd add with a failing grow",
                    pan_wddm_kmod_video_va_add(&t, &dev_a, base + 32 * size,
                                               size, 0x80002540u + 32 * 0x40u),
                    false);
         check_bool("failed 33rd add keeps count, capacity and memory",
                    t.count == 32 && t.cap == 32 && t.recs == recs, true);
         check_int("33rd block not recorded",
                   pan_wddm_kmod_video_va_find(&t, &dev_a, base + 32 * size),
                   -1);
         ok = true;
         for (uint32_t i = 0; i < 32; i++) {
            const int at = pan_wddm_kmod_video_va_find(&t, &dev_a,
                                                       base + i * size);

            ok &= at >= 0 && t.recs[at].alloc == 0x80002540u + i * 0x40u &&
                  t.recs[at].size == size;
         }
         check_bool("32 records unchanged after the failed add", ok, true);
      }

      /* 同一键覆盖不扩容，扩容函数失败也正常成功。 */
      check_bool("overwrite with a failing grow",
                 pan_wddm_kmod_video_va_add(&t, &dev_a, base, size,
                                            0x80002541u), true);
      t.grow = NULL;
      check_bool("33rd add after grow recovers",
                 pan_wddm_kmod_video_va_add(&t, &dev_a, base + 32 * size, size,
                                            0x80002540u + 32 * 0x40u), true);
      check_u32("33 blocks recorded", t.count, 33);
      free(t.recs);
   }

   /* ---- 设备销毁时摘掉本设备的全部登记（pan_wddm_kmod_video_va_drop_dev） ----
    * 两个设备交错登记（A 三块、B 两块，大小与句柄同上一组的开发板实测形状），摘 A：
    * 回 3，表里只剩 B 的两块且各自的句柄与大小不变；之后分到同一指针的设备在 A 的
    * 起点上映射，登记的是新的一条，摘到的是新句柄（旧句柄不会被拿去解除钉住）；再
    * 摘 B 与 A，表摘空、内存释放；对空表与没有登记的设备摘，回 0。 */
   {
      static int dev_a, dev_b;
      const uint64_t base = 0x10200000ull;
      const uint64_t size = 589824;
      struct pan_wddm_kmod_video_va_table t;
      uint64_t recorded = 0;
      uint32_t alloc = 0;
      bool ok = true;

      memset(&t, 0, sizeof(t));
      ok &= pan_wddm_kmod_video_va_add(&t, &dev_a, base, size, 0x80002540u);
      ok &= pan_wddm_kmod_video_va_add(&t, &dev_b, base + size, size,
                                       0x80002580u);
      ok &= pan_wddm_kmod_video_va_add(&t, &dev_a, base + 2 * size, size,
                                       0x800025C0u);
      ok &= pan_wddm_kmod_video_va_add(&t, &dev_b, base + 3 * size, size,
                                       0x80002600u);
      ok &= pan_wddm_kmod_video_va_add(&t, &dev_a, base + 4 * size, size,
                                       0x80002640u);
      check_bool("add 3 blocks of device A and 2 of device B", ok, true);

      check_u32("drop device A returns its 3 records",
                pan_wddm_kmod_video_va_drop_dev(&t, &dev_a), 3);
      check_u32("2 records left after dropping device A", t.count, 2);
      ok = true;
      for (uint32_t i = 0; i < t.count; i++)
         ok &= t.recs[i].dev == &dev_b;
      check_bool("only device B's records are left", ok, true);
      {
         const int at1 = pan_wddm_kmod_video_va_find(&t, &dev_b, base + size);
         const int at3 =
            pan_wddm_kmod_video_va_find(&t, &dev_b, base + 3 * size);

         check_bool("device B's records keep handle and size",
                    at1 >= 0 && at3 >= 0 && t.recs[at1].alloc == 0x80002580u &&
                       t.recs[at3].alloc == 0x80002600u &&
                       t.recs[at1].size == size && t.recs[at3].size == size,
                    true);
      }
      check_int("device A's first block is gone",
                pan_wddm_kmod_video_va_find(&t, &dev_a, base), -1);

      /* 同一指针的新设备在同一起点映射：登记新的一条，摘到的是新句柄。 */
      check_bool("new device at A's pointer maps A's old start",
                 pan_wddm_kmod_video_va_add(&t, &dev_a, base, 3342336,
                                            0x80003000u), true);
      check_u32("new device's take of that start",
                pan_wddm_kmod_video_va_take(&t, &dev_a, base, 3342336,
                                            &recorded, &alloc),
                PAN_WDDM_VIDEO_VA_TAKEN);
      check_u32("new device's take carries the new handle", alloc,
                0x80003000u);

      check_u32("drop device B returns its 2 records",
                pan_wddm_kmod_video_va_drop_dev(&t, &dev_b), 2);
      check_bool("table emptied by the drops released its memory",
                 t.count == 0 && t.recs == NULL && t.cap == 0, true);
      check_u32("drop on an empty table returns 0",
                pan_wddm_kmod_video_va_drop_dev(&t, &dev_a), 0);

      ok = pan_wddm_kmod_video_va_add(&t, &dev_b, base, size, 0x80002540u);
      check_u32("drop of a device with no records returns 0",
                pan_wddm_kmod_video_va_drop_dev(&t, &dev_a), 0);
      check_bool("the other device's record stays",
                 ok && t.count == 1 && t.recs[0].dev == &dev_b, true);
      check_u32("drop the last device",
                pan_wddm_kmod_video_va_drop_dev(&t, &dev_b), 1);
      check_bool("table released after the last drop",
                 t.count == 0 && t.recs == NULL && t.cap == 0, true);
   }

   /* ---- 提交之后信号失败：是否留下等不到的在途作业 ----
    * 传入 pan_wddm_fence_signal_from_gpu 的四种返回值：0 成功；-1 是设备移除与
    * 超时之外的 NT 码（系统拒绝信号值时回 0xC000000D，折成 -1）；-ETIMEDOUT；
    * -ENODEV 设备移除。只有设备移除不留在途作业。 */
   check_bool("signal ok strands no job",
              pan_wddm_kmod_video_signal_fail_strands_job(0), false);
   check_bool("signal refused (-1) strands the job",
              pan_wddm_kmod_video_signal_fail_strands_job(-1), true);
   check_bool("signal timeout strands the job",
              pan_wddm_kmod_video_signal_fail_strands_job(-ETIMEDOUT), true);
   check_bool("signal on a removed device strands no job",
              pan_wddm_kmod_video_signal_fail_strands_job(-ENODEV), false);

   /* ---- 有等不到的在途作业的设备集合 ---- */
   {
      struct pan_wddm_kmod_video_stranded_set set;
      int devs[PAN_WDDM_VIDEO_STRANDED_MAX + 2];
      bool ok;

      memset(&set, 0, sizeof(set));
      check_bool("empty set has no device",
                 pan_wddm_kmod_video_stranded_has(&set, &devs[0]), false);
      check_bool("first add is new",
                 pan_wddm_kmod_video_stranded_add(&set, &devs[0]), true);
      check_bool("device is in the set",
                 pan_wddm_kmod_video_stranded_has(&set, &devs[0]), true);
      check_bool("another device is not",
                 pan_wddm_kmod_video_stranded_has(&set, &devs[1]), false);
      check_bool("second add of the same device is not new",
                 pan_wddm_kmod_video_stranded_add(&set, &devs[0]), false);
      check_u32("one device recorded once", set.count, 1);

      /* 放满：每个设备各记一条，没放进去的设备仍不在集合里。 */
      ok = true;
      for (uint32_t i = 1; i < PAN_WDDM_VIDEO_STRANDED_MAX; i++)
         ok &= pan_wddm_kmod_video_stranded_add(&set, &devs[i]);
      check_bool("fill the set", ok, true);
      check_u32("set is full", set.count, PAN_WDDM_VIDEO_STRANDED_MAX);
      check_bool("full set is not overflowed", set.overflow, false);
      check_bool("device outside a full set is not in it",
                 pan_wddm_kmod_video_stranded_has(
                    &set, &devs[PAN_WDDM_VIDEO_STRANDED_MAX]), false);

      /* 放不下：置 overflow，此后任何设备都按"在集合里"，地址一律不释放。 */
      check_bool("add past capacity reports new",
                 pan_wddm_kmod_video_stranded_add(
                    &set, &devs[PAN_WDDM_VIDEO_STRANDED_MAX]), true);
      check_bool("overflow is set", set.overflow, true);
      check_u32("count stays at capacity", set.count,
                PAN_WDDM_VIDEO_STRANDED_MAX);
      check_bool("after overflow every device is in the set",
                 pan_wddm_kmod_video_stranded_has(
                    &set, &devs[PAN_WDDM_VIDEO_STRANDED_MAX + 1]), true);
      check_bool("add after overflow is not new",
                 pan_wddm_kmod_video_stranded_add(
                    &set, &devs[PAN_WDDM_VIDEO_STRANDED_MAX + 1]), false);

      /* 设备销毁时摘掉：摘掉的设备与集合外的设备不再"在集合里"（未溢出的集合）；
       * 溢出之后摘设备不清 overflow。 */
      memset(&set, 0, sizeof(set));
      pan_wddm_kmod_video_stranded_add(&set, &devs[0]);
      pan_wddm_kmod_video_stranded_add(&set, &devs[1]);
      check_bool("drop a device in the set",
                 pan_wddm_kmod_video_stranded_drop(&set, &devs[0]), true);
      check_bool("dropped device is no longer in the set",
                 pan_wddm_kmod_video_stranded_has(&set, &devs[0]), false);
      check_bool("the other device stays in the set",
                 pan_wddm_kmod_video_stranded_has(&set, &devs[1]), true);
      check_bool("drop a device not in the set",
                 pan_wddm_kmod_video_stranded_drop(&set, &devs[0]), false);
      check_u32("one device left", set.count, 1);
      /* 剩 1 个，再放 MAX 个：前 MAX - 1 个放满，最后一个溢出 */
      for (uint32_t i = 2; i <= PAN_WDDM_VIDEO_STRANDED_MAX + 1; i++)
         pan_wddm_kmod_video_stranded_add(&set, &devs[i]);
      check_bool("refill past capacity overflows", set.overflow, true);
      pan_wddm_kmod_video_stranded_drop(&set, &devs[1]);
      check_bool("drop after overflow keeps overflow",
                 set.overflow &&
                    pan_wddm_kmod_video_stranded_has(&set, &devs[1]),
                 true);
   }

   /* 提交之前的分页同步（pan_wddm_kmod_video_paging.h）。
    * 开发板内核日志只写分页操作的栅栏序号（"paging fence 22341"、"22342"），没有写
    * 用户态拿到的分页队列栅栏值；下面的大值组按这两个序号传入，小值组按 5、6、7、3
    * 这些相邻值输入。 */
   {
      /* 判定次序：取点失败 → 不等并计失败；点 0 → 不等；已完成 ≥ 点 → 不等；
       * 其余 → GPU 等。 */
      check_u32("paging: point 0 is not waited",
                pan_wddm_kmod_video_paging_action(true, 0u, 0u),
                PAN_WDDM_VIDEO_PAGING_SKIP);
      check_u32("paging: point 5 completed 5 is not waited",
                pan_wddm_kmod_video_paging_action(true, 5u, 5u),
                PAN_WDDM_VIDEO_PAGING_SKIP);
      check_u32("paging: point 6 completed 5 waits on the GPU",
                pan_wddm_kmod_video_paging_action(true, 6u, 5u),
                PAN_WDDM_VIDEO_PAGING_GPU_WAIT);
      check_u32("paging: unusable record is not waited",
                pan_wddm_kmod_video_paging_action(false, 6u, 5u),
                PAN_WDDM_VIDEO_PAGING_SKIP_FAILED);
      check_u32("paging: unusable record with point 0",
                pan_wddm_kmod_video_paging_action(false, 0u, 0u),
                PAN_WDDM_VIDEO_PAGING_SKIP_FAILED);
      check_u32("paging: board 22342 completed 22341",
                pan_wddm_kmod_video_paging_action(true, 22342u, 22341u),
                PAN_WDDM_VIDEO_PAGING_GPU_WAIT);
      check_u32("paging: board 22341 completed 22342",
                pan_wddm_kmod_video_paging_action(true, 22341u, 22342u),
                PAN_WDDM_VIDEO_PAGING_SKIP);
      check_u32("paging: saturated completed value is not waited",
                pan_wddm_kmod_video_paging_action(true, 22342u, UINT64_MAX),
                PAN_WDDM_VIDEO_PAGING_SKIP);

      /* GPU 等待的结果：排队失败退回 CPU 等，设备丢失不再等。 */
      check_u32("paging: GPU wait queued",
                pan_wddm_kmod_video_paging_after_gpu_wait(0),
                PAN_WDDM_VIDEO_PAGING_GPU_QUEUED);
      check_u32("paging: GPU wait failed -1 falls back to CPU",
                pan_wddm_kmod_video_paging_after_gpu_wait(-1),
                PAN_WDDM_VIDEO_PAGING_CPU_WAIT);
      check_u32("paging: GPU wait -ENOMEM falls back to CPU",
                pan_wddm_kmod_video_paging_after_gpu_wait(-ENOMEM),
                PAN_WDDM_VIDEO_PAGING_CPU_WAIT);
      check_u32("paging: GPU wait -ETIMEDOUT falls back to CPU",
                pan_wddm_kmod_video_paging_after_gpu_wait(-ETIMEDOUT),
                PAN_WDDM_VIDEO_PAGING_CPU_WAIT);
      check_u32("paging: GPU wait -ENODEV is a lost device",
                pan_wddm_kmod_video_paging_after_gpu_wait(-ENODEV),
                PAN_WDDM_VIDEO_PAGING_DEVICE_LOST);

      /* 能否提交：只有确认分页操作完成（GPU 等待已排上，或退回的 CPU 等待等到了
       * 点）时回 0。CPU 等待的 -ETIMEDOUT 与其它失败原样回（记录留到下一次再等）；
       * 本设备记着设备丢失、有不可读的记录或任一等待回 -ENODEV 时回 -ENODEV（无从
       * 确认，按设备丢失上报）。返回值经 pan_wddm_kmod_video_submit 交给调用方。 */
      check_int("paging status: nothing to wait or GPU wait queued",
                pan_wddm_kmod_video_paging_status(false, 0u, 0, 0), 0);
      check_int("paging status: GPU failed, CPU reached the point",
                pan_wddm_kmod_video_paging_status(false, 0u, -EIO, 0), 0);
      check_int("paging status: GPU failed, CPU timed out",
                pan_wddm_kmod_video_paging_status(false, 0u, -EIO, -ETIMEDOUT),
                -ETIMEDOUT);
      check_int("paging status: GPU failed, CPU failed -EIO",
                pan_wddm_kmod_video_paging_status(false, 0u, -EIO, -EIO), -EIO);
      check_int("paging status: GPU failed, CPU failed -ENOMEM",
                pan_wddm_kmod_video_paging_status(false, 0u, -1, -ENOMEM),
                -ENOMEM);
      check_int("paging status: GPU failed, CPU odd positive value",
                pan_wddm_kmod_video_paging_status(false, 0u, -1, 1), -EIO);
      check_int("paging status: unreadable record is a lost device",
                pan_wddm_kmod_video_paging_status(false, 1u, 0, 0), -ENODEV);
      check_int("paging status: two unreadable records",
                pan_wddm_kmod_video_paging_status(false, 2u, 0, 0), -ENODEV);
      check_int("paging status: GPU wait found the device removed",
                pan_wddm_kmod_video_paging_status(false, 0u, -ENODEV, 0),
                -ENODEV);
      check_int("paging status: CPU wait found the device removed",
                pan_wddm_kmod_video_paging_status(false, 0u, -EIO, -ENODEV),
                -ENODEV);
      check_int("paging status: unreadable record and GPU wait lost",
                pan_wddm_kmod_video_paging_status(false, 1u, -ENODEV, 0),
                -ENODEV);

      /* 本设备记着设备丢失（有无从确认完成的点）：一律回 -ENODEV，不看等待结果。 */
      check_int("paging status: lost mark, nothing waited",
                pan_wddm_kmod_video_paging_status(true, 0u, 0, 0), -ENODEV);
      check_int("paging status: lost mark over CPU timeout",
                pan_wddm_kmod_video_paging_status(true, 0u, -EIO, -ETIMEDOUT),
                -ENODEV);
      check_int("paging status: lost mark with unreadable record",
                pan_wddm_kmod_video_paging_status(true, 1u, 0, 0), -ENODEV);

      /* 溢出槽：同一栅栏并入（槽里的点是否完成都并入）；空槽占用；槽里的点已完成
       * （已完成值不小于点，含设备丢失的饱和值）时换掉；被别的未完成栅栏占着时
       * 放不下。点取开发板的分页栅栏序号 22342。 */
      {
         const struct pan_wddm_kmod_video_paging_rec empty = { 0 };
         const struct pan_wddm_kmod_video_paging_rec busy = {
            .handle = 0x40000201u, .point = 22342u,
         };

         check_u32("paging slot: empty slot is taken",
                   pan_wddm_kmod_video_paging_slot_fit(&empty, 0u, 0x40000340u),
                   PAN_WDDM_VIDEO_PAGING_SLOT_TAKE);
         check_u32("paging slot: same fence merges",
                   pan_wddm_kmod_video_paging_slot_fit(&busy, 22341u, 0x40000201u),
                   PAN_WDDM_VIDEO_PAGING_SLOT_MERGE);
         check_u32("paging slot: same fence merges when complete",
                   pan_wddm_kmod_video_paging_slot_fit(&busy, 22342u, 0x40000201u),
                   PAN_WDDM_VIDEO_PAGING_SLOT_MERGE);
         check_u32("paging slot: other fence, slot not complete",
                   pan_wddm_kmod_video_paging_slot_fit(&busy, 22341u, 0x40000340u),
                   PAN_WDDM_VIDEO_PAGING_SLOT_BUSY);
         check_u32("paging slot: other fence, slot complete",
                   pan_wddm_kmod_video_paging_slot_fit(&busy, 22342u, 0x40000340u),
                   PAN_WDDM_VIDEO_PAGING_SLOT_TAKE);
         check_u32("paging slot: other fence, slot fence saturated",
                   pan_wddm_kmod_video_paging_slot_fit(&busy, UINT64_MAX,
                                                       0x40000340u),
                   PAN_WDDM_VIDEO_PAGING_SLOT_TAKE);
      }
   }

   {
      static struct pan_wddm_kmod_video_paging_set set;
      volatile uint64_t vm_fence_page = 0;     /* 进程 VM 分页队列的已完成值 */
      volatile uint64_t cmd_fence_page = 0;    /* 命令缓冲分页队列的已完成值 */
      const int dev_a = 0, dev_b = 0;
      const uint32_t vm_sync = 0x40000201u, cmd_sync = 0x40000340u;
      int i;

      memset(&set, 0, sizeof(set));

      /* 同一分页栅栏取较大的点：驻留点 5 之后映射回 7 → 等 7；驻留点 5 之后
       * 映射回 3 → 等 5。 */
      check_u32("paging note: residency point 5",
                pan_wddm_kmod_video_paging_note(&set, &dev_a, vm_sync,
                                                &vm_fence_page, 5u),
                PAN_WDDM_VIDEO_PAGING_NOTED);
      check_u32("paging note: map value 7 on the same fence",
                pan_wddm_kmod_video_paging_note(&set, &dev_a, vm_sync,
                                                &vm_fence_page, 7u),
                PAN_WDDM_VIDEO_PAGING_NOTED);
      i = pan_wddm_kmod_video_paging_find(&set, &dev_a, vm_sync);
      check_u64("paging note: map 7 after residency 5 waits 7",
                i >= 0 ? set.recs[i].point : 0u, 7u);
      check_u32("paging note: one record per fence", set.count, 1u);

      memset(&set, 0, sizeof(set));
      (void)pan_wddm_kmod_video_paging_note(&set, &dev_a, vm_sync,
                                            &vm_fence_page, 5u);
      (void)pan_wddm_kmod_video_paging_note(&set, &dev_a, vm_sync,
                                            &vm_fence_page, 3u);
      i = pan_wddm_kmod_video_paging_find(&set, &dev_a, vm_sync);
      check_u64("paging note: map 3 after residency 5 waits 5",
                i >= 0 ? set.recs[i].point : 0u, 5u);

      /* 映射走命令缓冲的分页队列，驻留走进程 VM 的分页队列：两个栅栏各一条，
       * 提交之前两条都等（映射 7、驻留 5）。 */
      (void)pan_wddm_kmod_video_paging_note(&set, &dev_a, cmd_sync,
                                            &cmd_fence_page, 7u);
      check_u32("paging note: two fences keep two records", set.count, 2u);
      i = pan_wddm_kmod_video_paging_find(&set, &dev_a, cmd_sync);
      check_u64("paging note: map fence record keeps 7",
                i >= 0 ? set.recs[i].point : 0u, 7u);
      i = pan_wddm_kmod_video_paging_find(&set, &dev_a, vm_sync);
      check_u64("paging note: VM fence record keeps 5",
                i >= 0 ? set.recs[i].point : 0u, 5u);

      /* 另一台设备的同一个句柄值是另一条。 */
      (void)pan_wddm_kmod_video_paging_note(&set, &dev_b, vm_sync,
                                            &vm_fence_page, 22342u);
      check_u32("paging note: another device is another record", set.count, 3u);

      /* 点 0 不记；句柄 0 或没有已完成值映射时拒绝。 */
      check_u32("paging note: point 0 is not recorded",
                pan_wddm_kmod_video_paging_note(&set, &dev_a, 0x40000400u,
                                                &vm_fence_page, 0u),
                PAN_WDDM_VIDEO_PAGING_NOTED);
      check_u32("paging note: point 0 leaves the count", set.count, 3u);
      check_u32("paging note: handle 0 is refused",
                pan_wddm_kmod_video_paging_note(&set, &dev_a, 0u,
                                                &vm_fence_page, 5u),
                PAN_WDDM_VIDEO_PAGING_INVALID);
      check_u32("paging note: no CPU mapping is refused",
                pan_wddm_kmod_video_paging_note(&set, &dev_a, 0x40000400u,
                                                NULL, 5u),
                PAN_WDDM_VIDEO_PAGING_INVALID);

      /* 拆命令缓冲：删这个分页队列的一条；拆最后一个：删这台设备的全部。 */
      pan_wddm_kmod_video_paging_forget(&set, &dev_a, cmd_sync);
      check_u32("paging forget: one fence of the device", set.count, 2u);
      check_bool("paging forget: map fence record gone",
                 pan_wddm_kmod_video_paging_find(&set, &dev_a, cmd_sync) < 0,
                 true);
      pan_wddm_kmod_video_paging_forget(&set, &dev_a, 0u);
      check_u32("paging forget: whole device", set.count, 1u);
      check_bool("paging forget: other device kept",
                 pan_wddm_kmod_video_paging_find(&set, &dev_b, vm_sync) >= 0,
                 true);

      /* 删一条：末条补位。 */
      pan_wddm_kmod_video_paging_drop(&set, 0u);
      check_u32("paging drop: empty", set.count, 0u);
      pan_wddm_kmod_video_paging_drop(&set, 0u);
      check_u32("paging drop: out of range is a no-op", set.count, 0u);

      /* 表满：第 33 个栅栏回 FULL，表不变；已有栅栏仍可并点。 */
      bool ok = true;
      for (uint32_t k = 0; k < PAN_WDDM_VIDEO_PAGING_MAX; k++)
         ok &= pan_wddm_kmod_video_paging_note(&set, &dev_a, 0x40001000u + k,
                                               &vm_fence_page, 22341u) ==
               PAN_WDDM_VIDEO_PAGING_NOTED;
      check_bool("paging full: fill the table", ok, true);
      check_u32("paging full: one more fence is refused",
                pan_wddm_kmod_video_paging_note(&set, &dev_a, 0x40002000u,
                                                &vm_fence_page, 22342u),
                PAN_WDDM_VIDEO_PAGING_FULL);
      check_u32("paging full: count stays", set.count,
                PAN_WDDM_VIDEO_PAGING_MAX);
      check_u32("paging full: merge into an existing fence",
                pan_wddm_kmod_video_paging_note(&set, &dev_a, 0x40001000u,
                                                &vm_fence_page, 22342u),
                PAN_WDDM_VIDEO_PAGING_NOTED);
      i = pan_wddm_kmod_video_paging_find(&set, &dev_a, 0x40001000u);
      check_u64("paging full: merged point",
                i >= 0 ? set.recs[i].point : 0u, 22342u);
   }

   /* VDPU121 作业计数提取（0xE08 VIDEO_STATE 版本 8，1240 字节，开发板实测）：
    * matrixbench 结束后 LegDone=10、LegFail=5、LegLast=0x00001001、LegNode=4；
    * 版本不到 5、回填长度不足或 LegNode=0 时拒。 */
   {
      rkgpu_video_state vs;
      struct pan_wddm_kmod_video_v121_counts c;

      memset(&vs, 0, sizeof(vs));
      vs.Size = (uint32_t)sizeof(vs);
      vs.Version = RKGPU_VIDEO_STATE_VERSION;
      vs.Nodes = 5u;
      vs.VideoEnable = 1u;
      vs.Running = 1u;
      vs.LegSubmit = 10u;
      vs.LegOk = 6u;
      vs.LegStart = 6u;
      vs.LegDone = 10u;
      vs.LegFail = 5u;
      vs.LegTimeout = 0u;
      vs.LegReset = 5u;
      vs.LegReject = 0u;
      vs.LegFault = 0u;
      vs.LegLast = 0x00001001u;
      vs.LegNode = 4u;

      check_bool("v121 counts: board v8 reading accepted",
                 pan_wddm_kmod_video_v121_counts_from_state(
                    &vs, (uint32_t)sizeof(vs), &c),
                 true);
      check_u32("v121 counts: LegOk", c.ok, 6u);
      check_u32("v121 counts: LegStart", c.start, 6u);
      check_u32("v121 counts: LegFail", c.fail, 5u);
      check_u32("v121 counts: LegLast", c.last, 0x00001001u);

      vs.LegNode = 0u;
      check_bool("v121 counts: LegNode=0 refused",
                 pan_wddm_kmod_video_v121_counts_from_state(
                    &vs, (uint32_t)sizeof(vs), &c),
                 false);
      vs.LegNode = 4u;
      check_bool("v121 counts: short args_size refused",
                 pan_wddm_kmod_video_v121_counts_from_state(
                    &vs, (uint32_t)RKGPU_VIDEO_STATE_SIZE_V5 - 4u, &c),
                 false);
      vs.Version = 4u;
      check_bool("v121 counts: version 4 refused",
                 pan_wddm_kmod_video_v121_counts_from_state(
                    &vs, (uint32_t)sizeof(vs), &c),
                 false);
      check_bool("v121 counts: NULL state refused",
                 pan_wddm_kmod_video_v121_counts_from_state(
                    NULL, (uint32_t)sizeof(vs), &c),
                 false);
   }

   /* 0xE0B 出参核对：长度、版本与用户序号。输入取 0xE0B 的出参格式与开发板实测的
    * 一次解码页错误（VDPU381 的 0x380 = 0x00000000，INT_STATUS = 0x00000001，
    * fence 3，读回成功；出处
    * 的 `E vdec: job 3 hit an IOMMU fault (0x380 = 0x00000000, INT_STATUS
    * 0x00000001)`）。判定 4（页错误）按失败处理。 */
   {
      rkgpu_video_dec_result res;
      const char *field = NULL;
      uint64_t value = 0;
      const uint64_t seq = 3u;

      memset(&res, 0, sizeof(res));
      res.Size = (uint32_t)sizeof(res);
      res.Version = (uint32_t)RKGPU_VIDEO_DEC_RESULT_VERSION;
      res.Found = 1u;
      res.Fence = 3u;
      res.Verdict = (uint32_t)RKGPU_VID_DEC_RD_FAULT;
      res.Status = 0u;
      res.MmuStatus = 1u;
      res.ReadOk = 1u;
      res.UserSeq = seq;
      check_bool("dec result: board page fault reading accepted",
                 pan_wddm_kmod_video_dec_result_check(&res, seq, &field, &value),
                 true);

      res.Size = (uint32_t)sizeof(res) - 8u;
      field = NULL;
      value = 0;
      check_bool("dec result: short Size refused",
                 pan_wddm_kmod_video_dec_result_check(&res, seq, &field, &value),
                 false);
      check_bool("dec result: short Size field is Size",
                 field != NULL && strcmp(field, "Size") == 0, true);
      check_u64("dec result: short Size value", value, (uint64_t)sizeof(res) - 8u);

      /* 上一版内核的出参：40 字节、版本 1（不带码流错误三个字段），按长度拒绝 */
      res.Size = 40u;
      res.Version = 1u;
      field = NULL;
      value = 0;
      check_bool("dec result: previous 40-byte layout refused",
                 pan_wddm_kmod_video_dec_result_check(&res, seq, &field, &value),
                 false);
      check_bool("dec result: previous 40-byte layout field is Size",
                 field != NULL && strcmp(field, "Size") == 0, true);
      check_u64("dec result: previous 40-byte layout value", value, 40u);

      res.Size = (uint32_t)sizeof(res);
      res.Version = 1u;
      field = NULL;
      value = 0;
      check_bool("dec result: version 1 refused",
                 pan_wddm_kmod_video_dec_result_check(&res, seq, &field, &value),
                 false);
      check_bool("dec result: version 1 field is Version",
                 field != NULL && strcmp(field, "Version") == 0, true);
      check_u64("dec result: version 1 value", value, 1u);

      /* 下一版：56 字节、版本 3（末尾的保留字改为解过的片数）；本驱动按版本拒绝，
       * 不看那一项 */
      res.Version = 3u;
      field = NULL;
      value = 0;
      check_bool("dec result: version 3 refused",
                 pan_wddm_kmod_video_dec_result_check(&res, seq, &field, &value),
                 false);
      check_bool("dec result: version 3 field is Version",
                 field != NULL && strcmp(field, "Version") == 0, true);
      check_u64("dec result: version 3 value", value, 3u);
      check_u64("dec result: current layout is 56 bytes, version 2",
                (uint64_t)sizeof(res) * 100u + RKGPU_VIDEO_DEC_RESULT_VERSION,
                5602u);

      res.Version = (uint32_t)RKGPU_VIDEO_DEC_RESULT_VERSION;
      res.UserSeq = seq + 1u;
      field = NULL;
      value = 0;
      check_bool("dec result: other user sequence refused",
                 pan_wddm_kmod_video_dec_result_check(&res, seq, &field, &value),
                 false);
      check_bool("dec result: other user sequence field is UserSeq",
                 field != NULL && strcmp(field, "UserSeq") == 0, true);
      check_u64("dec result: other user sequence value", value, seq + 1u);

      res.UserSeq = seq;
      check_bool("dec result: NULL result refused",
                 pan_wddm_kmod_video_dec_result_check(NULL, seq, &field, &value),
                 false);
   }

   /* 14. IEP2 结果出参（0xE0C）的核对：长度 264、版本 1、用户序号。取值按契约头第
    *     21.3 节的结构（Size 264、Version 1、Fence、Verdict、Status = INT_STS 原值、
    *     ReadOk、UserSeq 与三个数组）。ReadOk 为 0 时 Status 与三个数组都是 0，
    *     核对只看长度、版本与用户序号，不看 ReadOk（那一项由会话判定）。 */
   {
      rkgpu_video_iep_result res;
      const char *field = NULL;
      uint64_t value = 0;
      const uint64_t seq = 2u;

      memset(&res, 0, sizeof(res));
      res.Size = (uint32_t)sizeof(res);
      res.Version = (uint32_t)RKGPU_VIDEO_IEP_RESULT_VERSION;
      res.Fence = 7u;
      res.Verdict = (uint32_t)RKGPU_VID_IEP_RD_DONE;
      res.Status = 0x1u;            /* ISR 认领中断时存下的 INT_STS：bit0 帧完成 */
      res.ReadOk = 1u;
      res.UserSeq = seq;
      res.Dect[0] = 0x00000000u;    /* 0x400 的原值 */
      res.MvHist[0] = 0x00050004u;  /* 0x480 的原值，低、高两个 16 位箱 */
      check_bool("iep result: contract reading accepted",
                 pan_wddm_kmod_video_iep_result_check(&res, seq, &field, &value),
                 true);

      /* ReadOk 为 0 的读数（作业没执行）：三项清零，核对照样通过 */
      res.Status = 0u;
      res.ReadOk = 0u;
      res.Dect[0] = 0u;
      res.MvHist[0] = 0u;
      check_bool("iep result: ReadOk 0 reading accepted",
                 pan_wddm_kmod_video_iep_result_check(&res, seq, &field, &value),
                 true);

      res.Size = (uint32_t)sizeof(res) - 8u;
      field = NULL;
      value = 0;
      check_bool("iep result: short Size refused",
                 pan_wddm_kmod_video_iep_result_check(&res, seq, &field, &value),
                 false);
      check_bool("iep result: short Size field is Size",
                 field != NULL && strcmp(field, "Size") == 0, true);
      check_u64("iep result: short Size value", value, (uint64_t)sizeof(res) - 8u);

      res.Size = (uint32_t)sizeof(res);
      res.Version = 0u;
      field = NULL;
      value = 0;
      check_bool("iep result: version 0 refused",
                 pan_wddm_kmod_video_iep_result_check(&res, seq, &field, &value),
                 false);
      check_bool("iep result: version 0 field is Version",
                 field != NULL && strcmp(field, "Version") == 0, true);
      check_u64("iep result: version 0 value", value, 0u);

      res.Version = (uint32_t)RKGPU_VIDEO_IEP_RESULT_VERSION;
      res.UserSeq = seq + 1u;
      field = NULL;
      value = 0;
      check_bool("iep result: other user sequence refused",
                 pan_wddm_kmod_video_iep_result_check(&res, seq, &field, &value),
                 false);
      check_bool("iep result: other user sequence field is UserSeq",
                 field != NULL && strcmp(field, "UserSeq") == 0, true);
      check_u64("iep result: other user sequence value", value, seq + 1u);

      res.UserSeq = seq;
      check_bool("iep result: NULL result refused",
                 pan_wddm_kmod_video_iep_result_check(NULL, seq, &field, &value),
                 false);
      check_u64("iep result: current layout is 264 bytes, version 1",
                (uint64_t)sizeof(res) * 100u + RKGPU_VIDEO_IEP_RESULT_VERSION,
                26401u);
   }

   /* 15. 编码结果出参（0xE0A）的核对：本层按版本 3 的 96 字节要，内核按容量写
    *     版本 3 或版本 2 的 64 字节；本层把内核给出的 Version 原样交给调用方。
    *     八个分块计数取开发板契约头第 21.1 节的偏移，值取设想值（开发板实测待
    *     上板取）。 */
   {
      rkgpu_video_enc_result res;
      const char *field = NULL;
      uint64_t value = 0;
      const uint64_t seq = 9u;

      check_u64("enc result: the layer asks for version 3, 96 bytes",
                (uint64_t)pan_wddm_kmod_video_enc_result_out_size() * 100u +
                   RKGPU_VIDEO_ENC_RESULT_VERSION,
                9603u);

      memset(&res, 0, sizeof(res));
      res.Size = (uint32_t)sizeof(res);
      res.Version = (uint32_t)RKGPU_VIDEO_ENC_RESULT_VERSION;
      res.Verdict = (uint32_t)RKGPU_VID_ENC_RD_DONE;
      res.ReadOk = 1u;
      res.UserSeq = seq;
      res.PnumI16 = 0x1FE0u;
      res.PnumI8 = 0x7Fu;
      res.PnumI4 = 0x1u;
      check_bool("enc result: version 3 accepted",
                 pan_wddm_kmod_video_enc_result_check(&res, seq, &field, &value),
                 true);

      /* 旧内核按最小出参写的 64 字节：收，Version 保持 2（八个计数不在其中）。 */
      res.Size = (uint32_t)RKGPU_VIDEO_ENC_RESULT_V2_SIZE;
      res.Version = 2u;
      res.PnumI16 = 0u;
      res.PnumI8 = 0u;
      res.PnumI4 = 0u;
      check_bool("enc result: version 2, 64 bytes accepted",
                 pan_wddm_kmod_video_enc_result_check(&res, seq, &field, &value),
                 true);
      check_u64("enc result: the kernel version is passed through",
                (uint64_t)res.Version * 100u + res.Size, 264u);

      res.Size = 60u;
      res.Version = (uint32_t)RKGPU_VIDEO_ENC_RESULT_VERSION;
      field = NULL;
      value = 0;
      check_bool("enc result: short Size refused",
                 pan_wddm_kmod_video_enc_result_check(&res, seq, &field, &value),
                 false);
      check_bool("enc result: short Size field is Size",
                 field != NULL && strcmp(field, "Size") == 0, true);
      check_u64("enc result: short Size value", value, 60u);

      res.Size = (uint32_t)sizeof(res);
      res.Version = 2u;
      field = NULL;
      value = 0;
      check_bool("enc result: version 2 with 96 bytes refused",
                 pan_wddm_kmod_video_enc_result_check(&res, seq, &field, &value),
                 false);
      check_bool("enc result: version 2 with 96 bytes field is Version",
                 field != NULL && strcmp(field, "Version") == 0, true);
      check_u64("enc result: version 2 with 96 bytes value", value, 2u);

      res.Version = (uint32_t)RKGPU_VIDEO_ENC_RESULT_VERSION;
      res.UserSeq = seq + 1u;
      field = NULL;
      value = 0;
      check_bool("enc result: other user sequence refused",
                 pan_wddm_kmod_video_enc_result_check(&res, seq, &field, &value),
                 false);
      check_bool("enc result: other user sequence field is UserSeq",
                 field != NULL && strcmp(field, "UserSeq") == 0, true);
      check_u64("enc result: other user sequence value", value, seq + 1u);

      res.UserSeq = seq;
      check_bool("enc result: NULL result refused",
                 pan_wddm_kmod_video_enc_result_check(NULL, seq, &field, &value),
                 false);
   }

   printf("pan_wddm_kmod_video_test: %u check(s) failed\n", fails);
   printf("RESULT %s\n", fails ? "FAIL" : "PASS");
   return fails ? 1 : 0;
}
