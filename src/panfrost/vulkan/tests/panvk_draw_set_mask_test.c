/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 一次绘制要上传哪些推送描述符集的单测（panvk_draw_set_mask.h）。
 *
 * 驱动绘制时先按 panvk_draw_push_set_mask 的结果把推送集拷进显存
 * （csf/panvk_vX_cmd_draw.c 的 prepare_draw），再为各着色器段按各自的集合掩码
 * 建资源表。推送集没有上传时地址是 0，panvk_resource_table_entry_calc 返回
 * INVALID_ADDRESS，命令缓冲进入错误状态，vkEndCommandBuffer 返回
 * VK_ERROR_UNKNOWN。这里不建设备，把这两步接起来传入取值。
 *
 * 用例：
 *   1. 开发板失败的形状：一致性测试 image_robustness.push 的顶点用例。顶点
 *      着色器读写推送集 0（binding 0 是写结果的存储图像，binding 1 是被测
 *      图像），管线开了光栅化丢弃、没有片元着色器。顶点着色器写内存，驱动绑定
 *      内部直通几何着色器，它的四段都不读描述符。软件变体建表时集 0 要已上传。
 *      对照：只按硬件顶点阶段、片元与几何、外壳、域硬件变体取掩码时，集 0 不
 *      上传，表项状态是 INVALID_ADDRESS（值 2），地址 0，与开发板日志
 *      "set=0, status=2, address=0x0" 相同。
 *   2. 应用几何着色器只读集 1、顶点着色器只读集 0：两个集都上传。
 *   3. 细分：顶点 0、外壳 1、域硬件变体 2、域软件变体 3、片元 4：五个集都上传。
 *   4. 没有几何着色器与细分：结果是顶点硬件变体与片元的并集。
 *   5. 各段都不读描述符：结果为 0。
 */
// 文档：VK-CMD-GFX

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "panvk_descriptor_calc.h"
#include "panvk_draw_set_mask.h"

/* 开发板的描述符大小（PANVK_DESCRIPTOR_SIZE）。 */
#define BOARD_DESC_SIZE 32u
/* 开发板日志里推送集 0 的描述符个数（采样图像用例）。 */
#define BOARD_PUSH_DESC_COUNT 3u

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         failures++;                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
      }                                                                        \
   } while (0)

/* 照 cmd_prepare_push_descs：在掩码里的推送集拷进显存，得到非 0 地址；不在
 * 掩码里的保持 0。 */
static uint64_t
uploaded_address(uint32_t upload_mask, unsigned set)
{
   return (upload_mask & (1u << set)) ? 0x100000ull + set * 0x1000ull : 0;
}

/* 一个段按自己的掩码为推送集 set 建表项，返回状态。 */
static enum panvk_resource_table_entry_status
segment_entry(uint32_t segment_mask, uint32_t upload_mask, unsigned set)
{
   struct panvk_resource_table_entry entry;

   return panvk_resource_table_entry_calc(
      (segment_mask & (1u << set)) != 0, true,
      uploaded_address(upload_mask, set), BOARD_PUSH_DESC_COUNT,
      BOARD_DESC_SIZE, &entry);
}

/* 对照用的取法：只取硬件顶点阶段、片元、几何四段、外壳与域硬件变体，漏掉顶点
 * 与域着色器的软件变体。只用于用例 1 与用例 4。 */
static uint32_t
old_push_set_mask(const struct panvk_draw_set_masks *m)
{
   return m->hw_vertex | m->fs | m->gs | m->tcs | m->tes_hw;
}

static void
test_board_shape(void)
{
   /* 内部直通几何着色器的 rast 段是硬件顶点阶段，不读描述符；没有片元着色器。 */
   const struct panvk_draw_set_masks m = {
      .hw_vertex = 0,
      .vs_hw = 1u << 0,
      .vs_sw = 1u << 0,
      .fs = 0,
      .gs = 0,
   };
   const uint32_t mask = panvk_draw_push_set_mask(&m);

   CHECK(mask & (1u << 0), "board shape: push set 0 must be uploaded, mask=0x%x",
         mask);
   CHECK(segment_entry(m.vs_sw, mask, 0) == PANVK_RESOURCE_TABLE_ENTRY_OK,
         "board shape: software vertex variant entry for set 0 must be OK");

   const uint32_t old = old_push_set_mask(&m);
   CHECK(old == 0, "board shape: old mask must miss set 0, mask=0x%x", old);
   CHECK(uploaded_address(old, 0) == 0,
         "board shape: old mask leaves set 0 at address 0");
   CHECK(segment_entry(m.vs_sw, old, 0) ==
            PANVK_RESOURCE_TABLE_ENTRY_INVALID_ADDRESS,
         "board shape: old mask must reproduce status=2 (invalid address)");
   CHECK(PANVK_RESOURCE_TABLE_ENTRY_INVALID_ADDRESS == 2,
         "board log prints status=2 for an invalid address");
}

static void
test_app_gs(void)
{
   const struct panvk_draw_set_masks m = {
      .hw_vertex = 1u << 1, /* rast 段属于几何着色器 */
      .vs_hw = 1u << 0,
      .vs_sw = 1u << 0,
      .gs = 1u << 1,
   };
   const uint32_t mask = panvk_draw_push_set_mask(&m);

   CHECK(mask == 0x3u, "app gs: mask=0x%x, expected 0x3", mask);
   CHECK(segment_entry(m.vs_sw, mask, 0) == PANVK_RESOURCE_TABLE_ENTRY_OK,
         "app gs: software vertex variant entry for set 0");
   CHECK(segment_entry(m.gs, mask, 1) == PANVK_RESOURCE_TABLE_ENTRY_OK,
         "app gs: geometry entry for set 1");
}

static void
test_tess(void)
{
   const struct panvk_draw_set_masks m = {
      .hw_vertex = 1u << 2, /* 域着色器的硬件变体 */
      .vs_hw = 1u << 0,
      .vs_sw = 1u << 0,
      .tcs = 1u << 1,
      .tes_hw = 1u << 2,
      .tes_sw = 1u << 3,
      .fs = 1u << 4,
   };
   const uint32_t mask = panvk_draw_push_set_mask(&m);

   CHECK(mask == 0x1fu, "tess: mask=0x%x, expected 0x1f", mask);
   for (unsigned set = 0; set < 5; set++) {
      CHECK(uploaded_address(mask, set) != 0, "tess: set %u must be uploaded",
            set);
   }
}

static void
test_plain_draw(void)
{
   const struct panvk_draw_set_masks m = {
      .hw_vertex = 1u << 0,
      .vs_hw = 1u << 0,
      .fs = (1u << 0) | (1u << 2),
   };
   const uint32_t mask = panvk_draw_push_set_mask(&m);

   CHECK(mask == 0x5u, "plain draw: mask=0x%x, expected 0x5", mask);
   CHECK(mask == old_push_set_mask(&m),
         "plain draw: mask must equal the old mask");
}

static void
test_no_descriptors(void)
{
   const struct panvk_draw_set_masks m = {0};

   CHECK(panvk_draw_push_set_mask(&m) == 0, "no descriptors: mask must be 0");
}

int
main(void)
{
   test_board_shape();
   test_app_gs();
   test_tess();
   test_plain_draw();
   test_no_descriptors();

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
