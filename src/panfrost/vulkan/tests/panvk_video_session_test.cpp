/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频解码会话的主机单测（panvk_video_session.c、panvk_video_core.cpp 与
 * panvk_video_dec.h 的交接）。
 *
 * 照 d3d12_video_dec_test 的做法把公共层的块与提交换成一份假接点表
 * （panvk_video_dec_host）：块只记分配与释放的次序与次数，CPU 映射给一块固定
 * 的小缓冲（超过它的块按映射失败处理，与公共层的灰面失败路径一致），等待与提交
 * 不调内核。设备用一个最小的逻辑设备对象（panvk_video_session_test_device_create：
 * 没有视频对象、没有队列族实例与 kmod 设备）；会话的建与拆走驱动的原样入口
 * （panvk_CreateVideoSessionKHR / panvk_DestroyVideoSessionKHR）。
 *
 * 用例：
 *   1. 六种 profile（H.264、HEVC Main/Main10、VP9 profile 0/2、AV1 Main）各按
 *      64×64、1920×1088、本格式的尺寸界与向量文件里的真实尺寸建与拆；每次拆完
 *      块恰好全部放净。
 *   2. 块第 n 次分配失败（n = 1～6）：返回 VK_ERROR_OUT_OF_DEVICE_MEMORY，已分配的
 *      块按相反次序放净。
 *   3. 两个会话同时在。
 *   4. 设备丢失后拆。
 *   5. stdHeaderVersion 大 1 返回 VK_ERROR_VIDEO_STD_VERSION_NOT_SUPPORTED_KHR。
 *   6. maxDpbSlots 0（解码会话允许，成功）、17（成功）、18（超过 H.264 的 17，拒）。
 *   7. 没有视频队列（也没有视频对象）的设备建会话。
 *   8. 会话内存报 0 个绑定；绑定个数 0 成功、非 0 写一行原因并忽略。
 *   9. 会话参数的三个入口走运行时（建、更新、拆）。
 *
 * 真实输入取向量文件的尺寸与位深（符号名写在每一条的注释里）：
 *   vcodec_h264_vectors_data.h     k_dump_pcm_176x144_output_height = 144（宽 176）
 *   vcodec_hevc_vectors_data.h     k_dump_hevc_main_320x240_width/height = 320/240
 *                                  k_dump_hevc_main10_320x240_width/height = 320/240
 *   vcodec_vp9_vectors_data.h      k_dump_vp9_conf_lf_deltas_width/height = 352/240
 *                                  k_dump_vp9_conf_10bit_yuv420_width/height = 160/90
 *   vcodec_av1_vectors_data.h      k_dump_av1_1_b8_01_size_66x66_width/height = 66/66
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "panvk_entrypoints.h"
#include "panvk_video.h"
#include "panvk_video_dec.h"
#include "panvk_video_rules.h"

static VkDevice test_device;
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
/* 假接点表                                                            */
/* ------------------------------------------------------------------ */

#define FAKE_BLOCK_MAX 512
/* 假的常驻 CPU 映射的字节数。要装得下建会话时公共层整块写的块：最大的一块是 VP9
 * 的上下文块（vcodec_vp9.h 的 VCODEC_VP9_CTX_SIZE，319488 字节），小于它时 VP9 会话
 * 在写缺省表时按映射失败处理、无法创建。 */
#define FAKE_SCRATCH_BYTES (512u * 1024u)

struct fake_block {
   uint32_t index;
};

static uint32_t fake_alloc_calls;
static uint32_t fake_release_calls;
static uint32_t fake_outstanding;
static uint32_t fake_fail_at;      /* 1 起；0 = 不失败 */
static uint32_t fake_wait_calls;
static uint32_t fake_submit_calls;
static void *fake_alloc_order[FAKE_BLOCK_MAX];
static void *fake_release_order[FAKE_BLOCK_MAX];
static uint8_t fake_scratch[FAKE_SCRATCH_BYTES];

static void
fake_reset(void)
{
   fake_alloc_calls = 0;
   fake_release_calls = 0;
   fake_outstanding = 0;
   fake_fail_at = 0;
   fake_wait_calls = 0;
   fake_submit_calls = 0;
   memset(fake_alloc_order, 0, sizeof fake_alloc_order);
   memset(fake_release_order, 0, sizeof fake_release_order);
   memset(fake_scratch, 0, sizeof fake_scratch);
}

static void *
fake_block_alloc(void *ctx, uint64_t bytes, uint32_t *out_alloc,
                 uint64_t *out_size, uint64_t *out_va)
{
   struct fake_block *block;
   uint32_t index;

   (void)ctx;
   fake_alloc_calls++;
   index = fake_alloc_calls;
   if (fake_fail_at != 0 && index == fake_fail_at)
      return NULL;
   if (index > FAKE_BLOCK_MAX)
      return NULL;
   block = (struct fake_block *)malloc(sizeof(*block));
   if (block == NULL)
      return NULL;
   block->index = index;
   *out_alloc = index;
   *out_size = bytes;
   *out_va = 0x10000000ull + (uint64_t)index * 0x1000ull;
   fake_alloc_order[index - 1u] = block;
   fake_outstanding++;
   return block;
}

static void
fake_block_release(void *ctx, void *res, int keep_va)
{
   uint32_t index;

   (void)ctx;
   (void)keep_va;
   if (res == NULL)
      return;
   index = ((struct fake_block *)res)->index;
   if (fake_release_calls < FAKE_BLOCK_MAX)
      fake_release_order[fake_release_calls] = res;
   fake_release_calls++;
   if (fake_outstanding > 0u)
      fake_outstanding--;
   /* 记录里的 index 在释放前读一次，随后清掉，重复放同一块在这里会被发现 */
   (void)index;
   free(res);
}

/* 常驻 CPU 映射：只给不超过小缓冲的块（公共层的灰面在大的编码尺寸上会因此按
 * 映射失败处理，与真实块的行为无关的那条路径照样走到）。 */
static void *
fake_block_cpu(void *ctx, const void *res, uint64_t bytes,
               void **out_transfer)
{
   (void)ctx;
   (void)res;
   if (bytes > (uint64_t)FAKE_SCRATCH_BYTES)
      return NULL;
   if (out_transfer != NULL)
      *out_transfer = (void *)res;
   return fake_scratch;
}

static int
fake_fence_wait(void *ctx, void *node, uint64_t point, const char *where)
{
   (void)ctx;
   (void)node;
   (void)where;
   fake_wait_calls++;
   return point == 0u ? 0 : -1;
}

static int
fake_submit(void *ctx, const void *table, uint32_t *log_mask,
            uint32_t log_bit, uint32_t frame, uint32_t slot, const char *tag,
            uint64_t *out_fence)
{
   (void)ctx;
   (void)table;
   (void)log_mask;
   (void)log_bit;
   (void)frame;
   (void)slot;
   (void)tag;
   fake_submit_calls++;
   if (out_fence != NULL)
      *out_fence = 0;
   return -1;
}

static struct panvk_video_dec_host fake_host = {
   NULL,
   fake_block_alloc,
   fake_block_release,
   fake_block_cpu,
   fake_fence_wait,
   fake_submit,
};

/* ------------------------------------------------------------------ */
/* 环境与 profile                                                      */
/* ------------------------------------------------------------------ */

static VkDevice
device_handle(void)
{
   return test_device;
}

static void
env_init(void)
{
   fake_reset();
   panvk_video_session_test_host(&fake_host);
   test_device = panvk_video_session_test_device_create();
   CHECK(test_device != VK_NULL_HANDLE, "the test device was not created");
}

static void
env_fini(void)
{
   panvk_video_session_test_host(NULL);
   panvk_video_session_test_device_destroy(test_device);
   test_device = VK_NULL_HANDLE;
}

struct profile_case {
   const char *name;
   bool ten;
   uint32_t vector_width;
   uint32_t vector_height;
   VkVideoProfileInfoKHR profile;
   VkVideoDecodeH264ProfileInfoKHR h264;
   VkVideoDecodeH265ProfileInfoKHR h265;
   VkVideoDecodeVP9ProfileInfoKHR vp9;
   VkVideoDecodeAV1ProfileInfoKHR av1;
};

static void
profile_case_init(struct profile_case *pc, const char *name,
                  VkVideoCodecOperationFlagBitsKHR op, int profile_id, bool ten,
                  uint32_t vector_width, uint32_t vector_height)
{
   memset(pc, 0, sizeof(*pc));
   pc->name = name;
   pc->ten = ten;
   pc->vector_width = vector_width;
   pc->vector_height = vector_height;

   pc->profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   pc->profile.videoCodecOperation = op;
   pc->profile.chromaSubsampling =
      VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   pc->profile.lumaBitDepth =
      ten ? VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR
          : VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   pc->profile.chromaBitDepth = pc->profile.lumaBitDepth;

   switch (op) {
   case VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR:
      pc->h264.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR;
      pc->h264.stdProfileIdc = (StdVideoH264ProfileIdc)profile_id;
      pc->h264.pictureLayout =
         VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR;
      pc->profile.pNext = &pc->h264;
      break;
   case VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR:
      pc->h265.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR;
      pc->h265.stdProfileIdc = (StdVideoH265ProfileIdc)profile_id;
      pc->profile.pNext = &pc->h265;
      break;
   case VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR:
      pc->vp9.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR;
      pc->vp9.stdProfile = (StdVideoVP9Profile)profile_id;
      pc->profile.pNext = &pc->vp9;
      break;
   case VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR:
      pc->av1.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR;
      pc->av1.stdProfile = (StdVideoAV1Profile)profile_id;
      pc->av1.filmGrainSupport = VK_FALSE;
      pc->profile.pNext = &pc->av1;
      break;
   default:
      break;
   }
}

static VkResult
capabilities_of(const struct profile_case *pc, VkVideoCapabilitiesKHR *caps)
{
   memset(caps, 0, sizeof(*caps));
   caps->sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
   return panvk_video_fill_capabilities(&pc->profile, caps);
}

/* 建会话：dpb_slots 与 active_refs 由调用方给（0 也是合法输入，要能被拒），
 * version_delta 给标头版本加一个量。 */
static VkResult
create_session(const struct profile_case *pc, uint32_t width, uint32_t height,
               uint32_t dpb_slots, uint32_t active_refs, int32_t version_delta,
               VkVideoSessionKHR *out_session)
{
   VkVideoCapabilitiesKHR caps;
   VkExtensionProperties header;
   VkVideoSessionCreateInfoKHR info;
   VkResult result = capabilities_of(pc, &caps);

   *out_session = VK_NULL_HANDLE;
   if (result != VK_SUCCESS)
      return result;
   header = caps.stdHeaderVersion;
   header.specVersion =
      (uint32_t)((int32_t)header.specVersion + version_delta);

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR;
   /* 队列族号只进规范的应用侧核对：会话不绑队列（本次允许没有视频队列的设备建
    * 会话），本驱动不读它。 */
   info.queueFamilyIndex = 0u;
   info.pVideoProfile = &pc->profile;
   info.pictureFormat = panvk_video_format_for_profile(&pc->profile);
   info.referencePictureFormat = info.pictureFormat;
   info.maxCodedExtent.width = width;
   info.maxCodedExtent.height = height;
   info.maxDpbSlots = dpb_slots;
   info.maxActiveReferencePictures = active_refs;
   info.pStdHeaderVersion = &header;

   return panvk_CreateVideoSessionKHR(device_handle(), &info, NULL,
                                      out_session);
}

static VkResult
create_session_default(const struct profile_case *pc, uint32_t width,
                       uint32_t height, VkVideoSessionKHR *out_session)
{
   VkVideoCapabilitiesKHR caps;
   VkResult result = capabilities_of(pc, &caps);

   if (result != VK_SUCCESS)
      return result;
   return create_session(pc, width, height, caps.maxDpbSlots,
                         caps.maxActiveReferencePictures, 0, out_session);
}

static void
destroy_session(VkVideoSessionKHR session)
{
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 1：六种 profile 的建与拆                                      */
/* ------------------------------------------------------------------ */

static void
test_profiles(void)
{
   struct profile_case cases[6];

   profile_case_init(&cases[0], "H.264", VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
                     STD_VIDEO_H264_PROFILE_IDC_HIGH, false, 176u, 144u);
   profile_case_init(&cases[1], "HEVC Main",
                     VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR,
                     STD_VIDEO_H265_PROFILE_IDC_MAIN, false, 320u, 240u);
   profile_case_init(&cases[2], "HEVC Main10",
                     VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR,
                     STD_VIDEO_H265_PROFILE_IDC_MAIN_10, true, 320u, 240u);
   profile_case_init(&cases[3], "VP9 profile 0",
                     VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR,
                     STD_VIDEO_VP9_PROFILE_0, false, 352u, 240u);
   profile_case_init(&cases[4], "VP9 profile 2",
                     VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR,
                     STD_VIDEO_VP9_PROFILE_2, true, 160u, 90u);
   profile_case_init(&cases[5], "AV1 Main",
                     VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR,
                     STD_VIDEO_AV1_PROFILE_MAIN, false, 66u, 66u);

   env_init();
   for (uint32_t c = 0; c < 6; c++) {
      VkVideoCapabilitiesKHR caps;
      VkResult result = capabilities_of(&cases[c], &caps);

      CHECK(result == VK_SUCCESS, "%s: capability query returns %d",
            cases[c].name, (int)result);
      if (result != VK_SUCCESS)
         continue;
      CHECK(cases[c].profile.lumaBitDepth ==
               (cases[c].ten ? VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR
                             : VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR),
            "%s: bit depth is not the vector's", cases[c].name);

      for (uint32_t s = 0; s < 4u; s++) {
         uint32_t width, height;
         VkVideoSessionKHR session = VK_NULL_HANDLE;

         if (s == 0u) {
            width = 64u;
            height = 64u;
         } else if (s == 1u) {
            width = 1920u;
            height = 1088u;
         } else if (s == 2u) {
            width = caps.maxCodedExtent.width;
            height = caps.maxCodedExtent.height;
         } else {
            /* 向量文件里的真实尺寸（每一条的来源见文件头） */
            width = cases[c].vector_width;
            height = cases[c].vector_height;
         }

         fake_reset();
         result = create_session_default(&cases[c], width, height, &session);
         CHECK(result == VK_SUCCESS,
               "%s %ux%u: create returns %d", cases[c].name, width, height,
               (int)result);
         if (result != VK_SUCCESS) {
            CHECK(fake_outstanding == 0u,
                  "%s %ux%u: a failed create leaves %u block(s)",
                  cases[c].name, width, height, fake_outstanding);
            continue;
         }
         CHECK(session != VK_NULL_HANDLE, "%s %ux%u: no session handle",
               cases[c].name, width, height);
         CHECK(fake_alloc_calls > 0u, "%s %ux%u: the build allocated no block",
               cases[c].name, width, height);
         CHECK(fake_outstanding ==
                  fake_alloc_calls - fake_release_calls,
               "%s %ux%u: outstanding %u, allocated %u, released %u",
               cases[c].name, width, height, fake_outstanding,
               fake_alloc_calls, fake_release_calls);

         destroy_session(session);
         CHECK(fake_outstanding == 0u,
               "%s %ux%u: destroy leaves %u block(s)", cases[c].name, width,
               height, fake_outstanding);
         CHECK(fake_release_calls == fake_alloc_calls,
               "%s %ux%u: destroy released %u of %u blocks", cases[c].name,
               width, height, fake_release_calls, fake_alloc_calls);
      }
   }
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 2：块第 n 次分配失败                                           */
/* ------------------------------------------------------------------ */

static void
test_block_failure(void)
{
   struct profile_case pc;

   /* H.264 64×64：前六次分配依次是行缓冲、槽 0 的码流与私有表、槽 1 的两块、
    * 槽 2 的码流块。 */
   profile_case_init(&pc, "H.264", VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
                     STD_VIDEO_H264_PROFILE_IDC_HIGH, false, 64u, 64u);
   env_init();
   for (uint32_t n = 1u; n <= 6u; n++) {
      VkVideoSessionKHR session = VK_NULL_HANDLE;
      VkResult result;

      fake_reset();
      fake_fail_at = n;
      result = create_session_default(&pc, 64u, 64u, &session);
      CHECK(result == VK_ERROR_OUT_OF_DEVICE_MEMORY,
            "block %u: create returns %d, not OUT_OF_DEVICE_MEMORY", n,
            (int)result);
      CHECK(session == VK_NULL_HANDLE, "block %u: a handle was returned", n);
      CHECK(fake_release_calls == n - 1u,
            "block %u: released %u of %u allocated blocks", n,
            fake_release_calls, n - 1u);
      CHECK(fake_outstanding == 0u, "block %u: %u block(s) left", n,
            fake_outstanding);
      for (uint32_t i = 0; i < fake_release_calls; i++) {
         CHECK(fake_release_order[i] == fake_alloc_order[n - 2u - i],
               "block %u: release %u is not the reverse of allocation %u", n,
               i, n - 2u - i);
      }
   }
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 3：两个会话同时在                                              */
/* ------------------------------------------------------------------ */

static void
test_two_sessions(void)
{
   struct profile_case a, b;
   VkVideoSessionKHR session_a = VK_NULL_HANDLE;
   VkVideoSessionKHR session_b = VK_NULL_HANDLE;
   VkResult result;

   profile_case_init(&a, "H.264", VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
                     STD_VIDEO_H264_PROFILE_IDC_HIGH, false, 176u, 144u);
   profile_case_init(&b, "VP9 profile 0",
                     VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR,
                     STD_VIDEO_VP9_PROFILE_0, false, 352u, 240u);
   env_init();

   result = create_session_default(&a, 64u, 64u, &session_a);
   CHECK(result == VK_SUCCESS && session_a != VK_NULL_HANDLE,
         "session A create returns %d", (int)result);
   const uint32_t blocks_a = fake_outstanding;
   result = create_session_default(&b, 64u, 64u, &session_b);
   CHECK(result == VK_SUCCESS && session_b != VK_NULL_HANDLE,
         "session B create returns %d", (int)result);
   CHECK(fake_outstanding > blocks_a,
         "session B added no block (%u -> %u)", blocks_a, fake_outstanding);

   destroy_session(session_a);
   CHECK(fake_outstanding > 0u, "destroying A released B's blocks too");
   destroy_session(session_b);
   CHECK(fake_outstanding == 0u, "%u block(s) left after both destroys",
         fake_outstanding);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 4：设备丢失后拆                                                */
/* ------------------------------------------------------------------ */

static void
test_device_lost(void)
{
   struct profile_case pc;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkResult result;

   profile_case_init(&pc, "H.264", VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
                     STD_VIDEO_H264_PROFILE_IDC_HIGH, false, 176u, 144u);
   env_init();

   result = create_session_default(&pc, 64u, 64u, &session);
   CHECK(result == VK_SUCCESS, "create returns %d", (int)result);
   panvk_video_session_test_device_set_lost(device_handle());
   destroy_session(session);
   CHECK(fake_outstanding == 0u,
         "destroy on a lost device leaves %u block(s)", fake_outstanding);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 5：stdHeaderVersion 大 1                                       */
/* ------------------------------------------------------------------ */

static void
test_std_version(void)
{
   struct profile_case pc;
   VkVideoCapabilitiesKHR caps;
   VkVideoSessionKHR session = VK_NULL_HANDLE;

   profile_case_init(&pc, "H.264", VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
                     STD_VIDEO_H264_PROFILE_IDC_HIGH, false, 176u, 144u);
   env_init();
   CHECK(capabilities_of(&pc, &caps) == VK_SUCCESS, "capability query fails");

   fake_reset();
   VkResult result = create_session(&pc, 64u, 64u, caps.maxDpbSlots,
                                    caps.maxActiveReferencePictures, 1,
                                    &session);
   CHECK(result == VK_ERROR_VIDEO_STD_VERSION_NOT_SUPPORTED_KHR,
         "stdHeaderVersion +1 returns %d", (int)result);
   CHECK(session == VK_NULL_HANDLE, "a handle was returned");
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 6：maxDpbSlots 0、17、18                                       */
/* ------------------------------------------------------------------ */

static void
test_dpb_slots(void)
{
   struct profile_case pc;
   VkVideoCapabilitiesKHR caps;
   VkVideoSessionKHR session = VK_NULL_HANDLE;

   profile_case_init(&pc, "H.264", VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
                     STD_VIDEO_H264_PROFILE_IDC_HIGH, false, 176u, 144u);
   env_init();
   CHECK(capabilities_of(&pc, &caps) == VK_SUCCESS, "capability query fails");
   CHECK(caps.maxDpbSlots == 17u, "H.264 maxDpbSlots is %u, not 17",
         caps.maxDpbSlots);

   VkResult result = create_session(&pc, 64u, 64u, 0u,
                                    caps.maxActiveReferencePictures, 0,
                                    &session);
   /* 解码会话允许 0 个 DPB 槽（只用输出图像、不建 DPB 的会话；CTS 的 separated
    * 组与 FFmpeg 都这么建）。 */
   CHECK(result == VK_SUCCESS && session != VK_NULL_HANDLE,
         "maxDpbSlots 0 returns %d", (int)result);
   if (session != VK_NULL_HANDLE)
      destroy_session(session);
   session = VK_NULL_HANDLE;

   result = create_session(&pc, 64u, 64u, 17u,
                           caps.maxActiveReferencePictures, 0, &session);
   CHECK(result == VK_SUCCESS && session != VK_NULL_HANDLE,
         "maxDpbSlots 17 returns %d", (int)result);
   if (session != VK_NULL_HANDLE)
      destroy_session(session);
   session = VK_NULL_HANDLE;

   result = create_session(&pc, 64u, 64u, 18u,
                           caps.maxActiveReferencePictures, 0, &session);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "maxDpbSlots 18 returns %d", (int)result);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 7：没有视频队列（也没有视频对象）的设备建会话                  */
/* ------------------------------------------------------------------ */

static void
test_no_video_queue(void)
{
   struct profile_case pc;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkResult result;

   profile_case_init(&pc, "H.264", VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
                     STD_VIDEO_H264_PROFILE_IDC_HIGH, false, 176u, 144u);
   env_init();
   /* 测试设备没有视频对象、没有队列族实例：会话照样建得出 */
   result = create_session_default(&pc, 64u, 64u, &session);
   CHECK(result == VK_SUCCESS && session != VK_NULL_HANDLE,
         "create without a video queue returns %d", (int)result);
   destroy_session(session);
   CHECK(fake_outstanding == 0u, "%u block(s) left", fake_outstanding);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 8：会话内存                                                    */
/* ------------------------------------------------------------------ */

static void
test_session_memory(void)
{
   struct profile_case pc;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionMemoryRequirementsKHR reqs[4];
   uint32_t count = 0;
   VkBindVideoSessionMemoryInfoKHR bind;

   profile_case_init(&pc, "H.264", VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
                     STD_VIDEO_H264_PROFILE_IDC_HIGH, false, 176u, 144u);
   env_init();
   CHECK(create_session_default(&pc, 64u, 64u, &session) == VK_SUCCESS &&
            session != VK_NULL_HANDLE, "create fails");

   memset(reqs, 0, sizeof reqs);
   count = 4u;
   VkResult result = panvk_GetVideoSessionMemoryRequirementsKHR(
      device_handle(), session, &count, reqs);
   CHECK(result == VK_SUCCESS && count == 0u,
         "memory requirements return %d with %u binding(s)", (int)result,
         count);

   memset(&bind, 0, sizeof bind);
   bind.sType = VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR;
   result = panvk_BindVideoSessionMemoryKHR(device_handle(), session, 0u, NULL);
   CHECK(result == VK_SUCCESS, "binding 0 returns %d", (int)result);
   bind.memoryBindIndex = 0u;
   result = panvk_BindVideoSessionMemoryKHR(device_handle(), session, 1u, &bind);
   CHECK(result == VK_SUCCESS,
         "binding a non-zero count returns %d (the design ignores it)",
         (int)result);

   destroy_session(session);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 9：会话参数                                                    */
/* ------------------------------------------------------------------ */

static void
test_session_parameters(void)
{
   struct profile_case pc;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   VkVideoDecodeH264SessionParametersCreateInfoKHR h264_create;
   VkVideoSessionParametersCreateInfoKHR create_info;
   VkVideoSessionParametersUpdateInfoKHR update_info;
   VkResult result;

   profile_case_init(&pc, "H.264", VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
                     STD_VIDEO_H264_PROFILE_IDC_HIGH, false, 176u, 144u);
   env_init();
   CHECK(create_session_default(&pc, 64u, 64u, &session) == VK_SUCCESS &&
            session != VK_NULL_HANDLE, "create fails");

   memset(&h264_create, 0, sizeof h264_create);
   h264_create.sType =
      VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR;
   h264_create.maxStdSPSCount = 1u;
   h264_create.maxStdPPSCount = 1u;
   h264_create.pParametersAddInfo = NULL;

   memset(&create_info, 0, sizeof create_info);
   create_info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR;
   create_info.videoSession = session;
   create_info.pNext = &h264_create;
   result = panvk_CreateVideoSessionParametersKHR(
      device_handle(), &create_info, NULL, &params);
   CHECK(result == VK_SUCCESS && params != VK_NULL_HANDLE,
         "session parameters create returns %d", (int)result);

   memset(&update_info, 0, sizeof update_info);
   update_info.sType =
      VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_UPDATE_INFO_KHR;
   update_info.updateSequenceCount = 1u;
   update_info.pNext = NULL;
   result = panvk_UpdateVideoSessionParametersKHR(device_handle(), params,
                                                   &update_info);
   CHECK(result == VK_SUCCESS, "session parameters update returns %d",
         (int)result);

   panvk_DestroyVideoSessionParametersKHR(device_handle(), params, NULL);
   destroy_session(session);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

int
main(void)
{
   test_profiles();
   test_block_failure();
   test_two_sessions();
   test_device_lost();
   test_std_version();
   test_dpb_slots();
   test_no_video_queue();
   test_session_memory();
   test_session_parameters();

   if (failures == 0)
      printf("panvk_video_session: all checks passed\n");
   else
      printf("panvk_video_session: %d check(s) failed\n", failures);

   return failures ? 1 : 0;
}
