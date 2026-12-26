/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 两个前端共用的拷贝程序（pan_present_kit.c）的主机单测：按开发板的取值编译三个
 * 变体、在一块本地缓冲里排版，核对排版与登记载荷；再核几种放弃建的情形。
 *
 * 开发板实测的取值：gpu_id 0xa8670005（Mali-G610，v10）、CSIF 的 cs_reg_count 96
 * 与 unpreserved_cs_reg_count 4（参数指针 92:93）、D3D 用户态驱动建出的拷贝程序
 * 起点 va=0x1ee000、分配 16 KiB。机器码长度随编译器版本变化，只核排版的规则：
 * 逐项 64 字节对齐、三段模板流各 144 字节且第三段在内核的派生地址上、整体放得下。
 * 文档：D3D-PRES-BLT
 */

#include "pan_present_kit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_GPU_ID 0xa8670005u
#define TEST_BASE_VA 0x1ee000ull

/* 本用例按契约自己数出的推入下界，与 pan_present_kit.c 的 kit_push_needed_bytes
 * 同一算术：普通与红蓝交换变体读到偏移 28 的 Height，要 32 字节；10 位转换变体
 * 另读偏移 48 的目的字节序（pan_present_kit_nir.h 的 PRESENT_KIT_ORDER_OFFSET），
 * 要盖满 52 字节。 */
#define TEST_PUSH_MIN_BYTES         32u
#define TEST_PUSH_MIN_BYTES_CONV10  52u

static unsigned failures;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         failures++;                                                         \
      }                                                                      \
   } while (0)

static unsigned log_lines;
static char last_line[512];

static void
test_log(void *ctx, const char *line)
{
   (void)ctx;
   log_lines++;
   snprintf(last_line, sizeof(last_line), "%s", line);
}

static int
contains(const char *needle)
{
   return strstr(last_line, needle) != NULL;
}

/* 编译与排版两步连着做；编译失败时不排版（out 清零）。 */
static bool
build(uint32_t gpu_id, uint32_t cs_reg_count, uint32_t unpreserved,
      uint64_t base_va, void *cpu, uint32_t size, struct pan_present_kit *out)
{
   struct pan_present_kit_program *program =
      pan_present_kit_compile(gpu_id, cs_reg_count, unpreserved, test_log, NULL);
   bool ok;

   if (program == NULL) {
      memset(out, 0, sizeof(*out));
      return false;
   }
   ok = pan_present_kit_layout(program, base_va, cpu, size, out, test_log,
                               NULL);
   pan_present_kit_program_free(program);
   return ok;
}

int
main(void)
{
   static uint8_t image[PAN_PRESENT_KIT_ALLOC_BYTES];
   struct pan_present_kit kit;
   RKG_PRESENT_BLT_REG reg;
   const char *why;
   unsigned i;

   /* 开发板的取值：建成，排版逐项 64 字节对齐，三段模板流 144 字节。 */
   CHECK(build(TEST_GPU_ID, 96, 4, TEST_BASE_VA, image, sizeof(image), &kit));
   CHECK(kit.ready && kit.gpu_id == TEST_GPU_ID && kit.base_va == TEST_BASE_VA);
   CHECK(kit.used_bytes <= sizeof(image));
   CHECK(contains("present kit: ready gpu_id=0xa8670005"));
   for (i = 0; i < PAN_PRESENT_KIT_VARIANTS; i++) {
      const struct pan_present_kit_variant *v = &kit.variant[i];

      CHECK(v->code_size != 0);
      CHECK((v->code_va & 63u) == 0 && (v->spd_va & 63u) == 0 &&
            (v->tsd_va & 63u) == 0 && (kit.tpl[i].va & 63u) == 0);
      CHECK(v->code_va >= TEST_BASE_VA &&
            kit.tpl[i].va + kit.tpl[i].size <= TEST_BASE_VA + sizeof(image));
      CHECK(v->group_size == PRESENT_KIT_GROUP_SIZE && v->push_words == 8);
      CHECK(v->swap_rb == (i == 1));
      CHECK(kit.tpl[i].size == 144);
      /* SHADER_PROGRAM 描述符的可观察字段（v10.xml 的位定义）：TYPE = 0:3
       * （SHADER=8）、STAGE = 4:7（COMPUTE=1）、FLUSH_TO_ZERO_MODE = 17:18
       * （PRESERVE_SUBNORMALS=0、DX11=1、ALWAYS=2、ABRUPT=3）。计算程序不用
       * 浮点，两个 ftz 位都是 0；BINARY（字 2/3）指向这个变体的机器码。 */
      {
         const uint32_t *spd =
            (const uint32_t *)(image + (v->spd_va - TEST_BASE_VA));

         CHECK((spd[0] & 0xfu) == 8u);            /* MALI_DESCRIPTOR_TYPE_SHADER */
         CHECK(((spd[0] >> 4) & 0xfu) == 1u);     /* MALI_SHADER_STAGE_COMPUTE */
         CHECK(((spd[0] >> 17) & 0x3u) == 0u);    /* PRESERVE_SUBNORMALS */
         CHECK(spd[2] == (uint32_t)v->code_va &&
               spd[3] == (uint32_t)(v->code_va >> 32));
      }
      /* 机器码已写进缓冲：第一个字节不全是 0。 */
      CHECK(memcmp(image + (v->code_va - TEST_BASE_VA), image + sizeof(image) - 16,
                   16) != 0);
   }
   /* 推入常量的门槛（kit_push_needed_bytes，pan_present_kit.c:125-130）：普通与
    * 红蓝交换要盖到偏移 28 的 Height，即 32 字节；10 位转换变体另读偏移 48 的
    * 目的字节序，要盖满 52 字节。上面两个宏是本用例按契约自己数出的最小值；这里
    * 按这个最小值钉住实际建成的推入字数——实测正好是 8/8/13 个 32 位字 =
    * 32/32/52 B，与门槛逐字节相等，所以按相等断言（"正好必须建成"），不是笼统
    * 的下界：多推一个字也说明编译器或门槛的算术变了，与少推一样要暴露出来。
    *
    * 向上（含"少一个字节必须建不成"）可检出：门槛只被 kit_compile 内部的
    * `pushed_bytes < needed_bytes`（pan_present_kit.c:190-199）用一次，门槛一抬高
    * （32→33、52→53）编译步骤就放弃整个程序，build() 回 false，下面的
    * CHECK(build(…)) 与这条相等断言立刻打红。实测：把 32 改成 33 重编后本用例
    * 打红。
    *
    * 向下不可检出（准确理由，不是"没写"）：needed_bytes 不进任何结构或返回值，
    * 函数是 pan_present_kit.c 的 static，测试即使与它同编一个可执行文件也取不到；
    * 日志里只在门槛不满足时写 needed，成功路径不写。而 pushed_bytes 由编译器按
    * 着色器读过的字算出（这里就是 8/8/13），测试改不了它，也就构造不出一个落在
    * "调低后的门槛"与真值之间的推入字数。结论：把该函数改成恒返 0、或把 32/52
    * 调低到 <= 实测推入字数，本套断言全绿（实测恒返 0：本用例 0 Fail，与派单时
    * 测得的 30 Ok / 0 Fail 同色）。要真正检出向下，只能改生产代码（例如把门槛
    * 暴露给调用方、或让调用方传入期望字节数再取 max），本测试改到那一步时这两条
    * 断言要跟着换。 */
   CHECK(kit.variant[0].push_count * 4u == TEST_PUSH_MIN_BYTES &&
         kit.variant[1].push_count * 4u == TEST_PUSH_MIN_BYTES &&
         kit.variant[2].push_count * 4u == TEST_PUSH_MIN_BYTES_CONV10);
   CHECK(kit.variant[0].push_count == kit.variant[1].push_count);
   CHECK(kit.variant[2].push_count > kit.variant[0].push_count);
   CHECK(kit.tpl[2].va ==
         pan_present_kit_conv_va(kit.tpl[1].va, kit.tpl[1].size));
   /* 代码 → 描述符 → 模板流依次排。 */
   CHECK(kit.variant[2].code_va < kit.variant[0].spd_va &&
         kit.variant[2].spd_va < kit.variant[0].tsd_va &&
         kit.variant[2].tsd_va < kit.tpl[0].va);

   /* 释放后再编一份：机器码与排版逐字节相同（编译结果确定、释放不留下悬挂
    * 状态；每一个 build() 结束时都由 pan_present_kit_program_free 放掉三个变体
    * 的二进制与程序本身）。 */
   {
      static uint8_t image2[PAN_PRESENT_KIT_ALLOC_BYTES];
      struct pan_present_kit kit2;

      CHECK(build(TEST_GPU_ID, 96, 4, TEST_BASE_VA, image2, sizeof(image2), &kit2));
      CHECK(kit2.ready && kit2.used_bytes == kit.used_bytes &&
            kit2.gpu_id == kit.gpu_id);
      for (i = 0; i < PAN_PRESENT_KIT_VARIANTS; i++) {
         CHECK(kit2.variant[i].code_size == kit.variant[i].code_size);
         CHECK(memcmp(image2 + (kit2.variant[i].code_va - TEST_BASE_VA),
                      image + (kit.variant[i].code_va - TEST_BASE_VA),
                      kit.variant[i].code_size) == 0);
         CHECK(kit2.tpl[i].size == kit.tpl[i].size &&
               kit2.tpl[i].va == kit.tpl[i].va);
         CHECK(memcmp(image2 + (kit2.tpl[i].va - TEST_BASE_VA),
                      image + (kit.tpl[i].va - TEST_BASE_VA),
                      kit.tpl[i].size) == 0);
      }
   }

   /* 登记载荷：第 2 版、组 64、源格式 21、三段长度、两段地址。 */
   why = pan_present_kit_fill_reg(&kit, &reg);
   CHECK(why == NULL);
   CHECK(reg.Magic == RKG_PRESENT_BLT_REG_MAGIC &&
         reg.Version == RKG_PRESENT_BLT_REG_VERSION_2 && reg.SrcFormat == 21 &&
         reg.Flags == 0 && reg.GroupSize == 64 && reg.QueueIndex == 0);
   CHECK(reg.TemplateSize == 144 && reg.SwapSize == 144 &&
         reg.Reserved == 144);
   CHECK(reg.TemplateVa == kit.tpl[0].va && reg.SwapVa == kit.tpl[1].va);

   /* 没建出的拷贝程序不填载荷。 */
   {
      struct pan_present_kit empty;

      memset(&empty, 0, sizeof(empty));
      CHECK(pan_present_kit_fill_reg(&empty, &reg) != NULL);
   }

   /* kit_variant_name（pan_present_kit.c:107-119）没有非日志观察点：它只作为失败
    * 行里的 %s 槽出现（"…: <变体名>: …; not building the copy program" 那几行），
    * 没有返回值或状态可核。只能按日志覆盖，故本用例不为它补日志断言；改名字时
    * 日志文本跟着变，下面的断言只核原因字段，不受影响。 */

   /* 编译一步不要分配：架构不是 v10 与 CSIF 保留寄存器不足在编译时就放弃，前端
    * 因此不会先建分配再发现不合格。每种都写一行原因。 */
   log_lines = 0;
   CHECK(pan_present_kit_compile(0xc8700005u, 96, 4, test_log, NULL) == NULL);
   CHECK(contains("gpu_id=0xc8700005 is arch") &&
         contains("only built for arch 10"));
   CHECK(pan_present_kit_compile(TEST_GPU_ID, 96, 3, test_log, NULL) == NULL);
   CHECK(contains("CSIF props unusable: cs_reg_count=96 "
                  "unpreserved_cs_reg_count=3"));
   CHECK(log_lines == 2);

   /* 排版一步放弃的情形：分配放不下、没有分配、没有编译结果。每种都写一行原因、
    * out 清零。 */
   log_lines = 0;
   CHECK(!build(TEST_GPU_ID, 96, 4, TEST_BASE_VA, image, 1024, &kit));
   CHECK(!kit.ready && contains("do not fit in 1024 bytes"));
   CHECK(!build(TEST_GPU_ID, 96, 4, 0, image, sizeof(image), &kit));
   CHECK(contains("no allocation to lay out the copy program"));
   CHECK(!pan_present_kit_layout(NULL, TEST_BASE_VA, image, sizeof(image), &kit,
                                 test_log, NULL));
   CHECK(!kit.ready && contains("no compiled copy program to lay out"));
   CHECK(log_lines == 3);
   pan_present_kit_program_free(NULL);

   if (failures != 0) {
      fprintf(stderr, "pan_present_kit_test: %u check(s) failed\n", failures);
      return 1;
   }
   printf("pan_present_kit_test: PASS (0 checks failed)\n");
   return 0;
}
