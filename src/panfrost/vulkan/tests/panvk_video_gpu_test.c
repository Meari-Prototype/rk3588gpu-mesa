/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频工作线程 Mali 一侧的纯逻辑单测（panvk_video_gpu.c）。
 *
 * 真实提交（建内部 GPU 队列、录拷贝、提交与 CPU 等完成）由开发板判据覆盖；
 * 这里只核不碰内核与设备的两块：
 *
 *   1. 内部命令缓冲的状态机：首次取用；上一次取用没有交出（任务返回时仍打开）时
 *      下一次取用报出这一点并留在 RECORDING；交出之后回到 UNUSED；等完成超时之后
 *      记"在途"，此后取用一律拒绝（拆除时据此保留命令池）。
 *   2. 码流拷贝的范围判定：长度 0、等于块大小、小 1 字节都合法；大 1 字节按块大小
 *      拒绝；VK_WHOLE_SIZE 按"必须显式给出长度"拒绝。
 *
 * 输入取公共层作业槽码流块的真实下限与一段真实码流长度：块大小取 2 MiB
 *（VideoCaps.h 的 BitstreamBufferSize 取 max(按宽高估算的字节数, 2 MiB) 再按 64 KiB
 * 向上取整，小分辨率因此是 2 MiB；vcodec_layout_stream_size 再按 16 字节对齐，2 MiB
 * 已对齐；vcore_decode.cpp 把 layout.StreamSize 交给 core_build_slots）。码流长度取
 * vcodec_hevc_vectors_data.h 的 k_dump_hevc_main_320x240_stream_size = 864。不建设备，
 * 不建窗口，不碰开发板。
 */
// 文档：VID-VKV-DEC

#define PANVK_VIDEO_DEVICE_IMPL 1

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panvk_video_gpu.h"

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

/* ------------------------------------------------------------------ */
/* 用例 1：内部命令缓冲的状态机                                        */
/* ------------------------------------------------------------------ */

static void
test_cmdbuf_state(void)
{
   struct panvk_video_gpu gpu;

   memset(&gpu, 0, sizeof(gpu));
   CHECK(gpu.cmd.state == PANVK_VIDEO_GPU_CMDBUF_UNUSED,
         "the state starts at %d, want UNUSED",
         (int)gpu.cmd.state);

   /* 首次取用：报"没有未交出的缓冲"，状态进入录制中 */
   bool open = true;

   CHECK(panvk_video_gpu_cmdbuf_take(&gpu, &open) == 0,
         "the first take is refused");
   CHECK(!open, "the first take reports an open command buffer");
   CHECK(gpu.cmd.state == PANVK_VIDEO_GPU_CMDBUF_RECORDING,
         "the first take leaves state %d, want RECORDING",
         (int)gpu.cmd.state);

   /* 任务返回时仍打开：第二次取用报出上一次没有交出，状态仍是录制中 */
   open = false;
   CHECK(panvk_video_gpu_cmdbuf_take(&gpu, &open) == 0,
         "the second take is refused");
   CHECK(open, "the second take does not report the still-open command buffer");
   CHECK(gpu.cmd.state == PANVK_VIDEO_GPU_CMDBUF_RECORDING,
         "the second take leaves state %d, want RECORDING",
         (int)gpu.cmd.state);

   /* 交出：回到 UNUSED；下一次取用不再报打开 */
   panvk_video_gpu_cmdbuf_handover(&gpu);
   CHECK(gpu.cmd.state == PANVK_VIDEO_GPU_CMDBUF_UNUSED,
         "the handover leaves state %d, want UNUSED", (int)gpu.cmd.state);

   open = true;
   CHECK(panvk_video_gpu_cmdbuf_take(&gpu, &open) == 0,
         "the take after a handover is refused");
   CHECK(!open, "the take after a handover reports an open command buffer");
   CHECK(gpu.cmd.state == PANVK_VIDEO_GPU_CMDBUF_RECORDING,
         "the take after a handover leaves state %d, want RECORDING",
         (int)gpu.cmd.state);

   /* 等完成超时：记"在途"，此后取用一律拒绝；交出不会把它退回 UNUSED */
   panvk_video_gpu_cmdbuf_in_flight(&gpu);
   CHECK(panvk_video_gpu_cmdbuf_is_in_flight(&gpu),
         "the command buffer is not in flight after the mark");
   CHECK(gpu.cmd.state == PANVK_VIDEO_GPU_CMDBUF_IN_FLIGHT,
         "the mark leaves state %d, want IN_FLIGHT", (int)gpu.cmd.state);

   open = true;
   CHECK(panvk_video_gpu_cmdbuf_take(&gpu, &open) == -1,
         "the take of an in-flight command buffer is accepted");
   CHECK(!open, "the refused take reports an open command buffer");
   CHECK(panvk_video_gpu_cmdbuf_is_in_flight(&gpu),
         "a refused take clears the in-flight mark");

   panvk_video_gpu_cmdbuf_handover(&gpu);
   CHECK(panvk_video_gpu_cmdbuf_is_in_flight(&gpu),
         "a handover clears the in-flight mark");

   CHECK(panvk_video_gpu_cmdbuf_is_in_flight(NULL) == false,
         "a NULL queue reports in flight");
   CHECK(panvk_video_gpu_cmdbuf_take(NULL, &open) == -1,
         "the take of a NULL queue is accepted");
}

/* ------------------------------------------------------------------ */
/* 用例 2：码流拷贝的范围判定                                          */
/* ------------------------------------------------------------------ */

static void
test_copy_range(void)
{
   /* 目的块的大小取公共层作业槽码流块的真实下限：BitstreamBufferSize（VideoCaps.h
    * 的 BitstreamBufferSize）取 max(按宽高估算的字节数, 2 MiB) 再按 64 KiB 向上取整；
    * vcodec_layout_stream_size（vcodec_layout.h 与 vcodec_layout.c）按 16 字节对齐，
    * 2 MiB 已对齐。vcore_decode.cpp 把 layout.StreamSize 交给 core_build_slots。 */
   const uint64_t block_size = 2ull * 1024ull * 1024ull;
   /* 一段真实的码流长度：vcodec_hevc_vectors_data.h 的
    * k_dump_hevc_main_320x240_stream_size = 864（已按 16 字节对齐）。 */
   const uint64_t real_stream = 864ull;
   const char *why = NULL;

   /* 0 字节：不拷，合法 */
   CHECK(panvk_video_gpu_copy_range_valid(0, block_size, &why) == true,
         "an empty range is rejected");
   CHECK(why == NULL, "an empty range carries reason %s", why != NULL ? why : "?");

   /* 等于块大小：合法 */
   why = "unset";
   CHECK(panvk_video_gpu_copy_range_valid(block_size, block_size, &why) == true,
         "a range equal to the block size is rejected");
   CHECK(why == NULL, "a range equal to the block size carries reason %s",
         why != NULL ? why : "?");

   /* 大 1 字节：按块大小拒绝 */
   why = NULL;
   CHECK(panvk_video_gpu_copy_range_valid(block_size + 1, block_size, &why) ==
            false,
         "a range of block size + 1 is accepted");
   CHECK(why != NULL && strcmp(why, "block-size") == 0,
         "the reason of block size + 1 is %s", why != NULL ? why : "?");

   /* VK_WHOLE_SIZE：按"必须显式给出长度"拒绝 */
   why = NULL;
   CHECK(panvk_video_gpu_copy_range_valid(VK_WHOLE_SIZE, block_size, &why) ==
            false,
         "VK_WHOLE_SIZE is accepted");
   CHECK(why != NULL && strcmp(why, "whole-size") == 0,
         "the reason of VK_WHOLE_SIZE is %s", why != NULL ? why : "?");

   /* 小 1 字节与一段真实码流长度：合法 */
   why = "unset";
   CHECK(panvk_video_gpu_copy_range_valid(block_size - 1, block_size, &why) ==
            true,
         "a range of block size - 1 is rejected");
   CHECK(why == NULL, "a range of block size - 1 carries reason %s",
         why != NULL ? why : "?");

   why = "unset";
   CHECK(panvk_video_gpu_copy_range_valid(real_stream, block_size, &why) == true,
         "the 864-byte HEVC 320x240 picture bitstream is rejected");
   CHECK(why == NULL, "the 864-byte HEVC 320x240 picture bitstream carries reason "
         "%s", why != NULL ? why : "?");

   /* 块大小为 0 时只有 0 字节合法 */
   why = NULL;
   CHECK(panvk_video_gpu_copy_range_valid(0, 0, &why) == true,
         "an empty range into a 0-byte block is rejected");
   CHECK(panvk_video_gpu_copy_range_valid(1, 0, &why) == false,
         "a 1-byte range into a 0-byte block is accepted");
}

int
main(void)
{
   test_cmdbuf_state();
   test_copy_range();

   if (failures == 0)
      printf("panvk_video_gpu: all checks passed\n");
   else
      printf("panvk_video_gpu: %d check(s) failed\n", failures);

   return failures ? 1 : 0;
}
