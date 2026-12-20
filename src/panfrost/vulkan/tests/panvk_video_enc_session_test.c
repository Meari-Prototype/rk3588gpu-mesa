/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频编码会话的主机单测（panvk_video_session.c 四个入口的编码一支与
 * panvk_video_enc_session.c 的实现）。
 *
 * 设备用一个最小的逻辑设备对象（panvk_video_session_test_device_create：没有视频
 * 对象、没有队列族实例与 kmod 设备）。编码会话的建与拆不需要视频对象与队列；解码
 * 会话照旧走公共层接点表，这里与 panvk_video_session 单测同一做法换成假表。
 *
 * 入参照 FFmpeg 的 vulkan_encode.c（建会话处）：maxCodedExtent、maxDpbSlots 与
 * maxActiveReferencePictures 取能力报的值，两个图像格式取编码的颜色格式
 * （G8_B8R8_2PLANE_420_UNORM），pStdHeaderVersion 取能力的标头版本，flags 取
 * VK_VIDEO_SESSION_CREATE_ALLOW_ENCODE_PARAMETER_OPTIMIZATIONS_BIT_KHR。
 *
 * 用例：
 *   1. 两种格式各按 64×64、1920×1080、4096×2304 建与拆（4096×2304 是编码库的
 *      尺寸上界，64×64 是下界，1920×1080 是脚本第 1 节列出的常见尺寸）。
 *   2. maxDpbSlots 0、2、能力上限（FFmpeg 的取法）与上限加 1；
 *      maxActiveReferencePictures 2；两者只有一个为 0。
 *   3. pictureFormat 与 referencePictureFormat 各填一次 10 位格式
 *      （G10X6_B10X6R10X6_2PLANE_420_UNORM）与一次 VK_FORMAT_UNDEFINED（枚举里
 *      "未定"的取值），各核一次拒绝（原因行按原因种类计数，同一原因只写第一次）。
 *   4. stdHeaderVersion 的版本大 1 拒绝。
 *   5. useMaxLevelIdc 取 H.264 5.2（15）与 6.0（16）、H.265 6.0（10）与 6.1（11）；
 *      另两种格式的 LEVEL_IDC_INVALID 各一遍；useMaxLevelIdc 为假时超界的取值被忽略。
 *   6. maxDpbSlots 0 时会话内存报一项：索引 0、对齐 65536、全部内存类型、大小是
 *      参考脚本第 1 节 1920×1080 一行的合计（H.264 3,362,816、H.265 3,551,232）；
 *      有槽的会话报 0 项；数组容量为 0 时返回 VK_INCOMPLETE。
 *   7. 绑定：个数 0 什么都不做；个数非 0 而数组为空、个数 2（报出的是 1 项）、索引
 *      1、句柄为空、重复绑定、有槽的会话给绑定，都是应用违反了规范的参数约束，
 *      驱动各写一行原因后忽略这项绑定并返回 VK_SUCCESS（vkBindVideoSessionMemoryKHR
 *      允许的返回码里没有参数类错误）；只有个数 1、索引 0、非空句柄的第一次绑定
 *      被记下，其后的读取仍是这一份。
 *   8. 两个编码会话同时在。
 *   9. 设备丢失后拆。
 *   10. 解码会话的建与拆照旧、会话内存仍报 0 项、绑定个数非 0 仍被忽略。
 *   11. VK_VIDEO_CODEC_OPERATION_NONE_KHR 走解码一支并按操作不支持拒绝。
 *
 * 绑定用的内存句柄是非零的假值：驱动只记下句柄，不解引用；最小的逻辑设备也分配不
 * 出真的内存（没有 kmod 设备）。
 */
// 文档：VID-VKV-ENC

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_video.h"

#include "panvk_entrypoints.h"
#include "panvk_video.h"
#include "panvk_video_dec.h"
#include "panvk_video_enc.h"
#include "panvk_video_enc_rules.h"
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

/* 参考脚本第 1 节 1920×1080 一行的合计（一份重建帧的字节数），绑定的用例填的就是
 * 这个尺寸的会话上报的值。 */
#define RECON_BYTES_H264_1080P 3362816u

#define INTRA_ALIGN 65536u

/* ------------------------------------------------------------------ */
/* 假接点表（解码会话的建与拆要用）                                    */
/* ------------------------------------------------------------------ */

#define FAKE_BLOCK_MAX 512
#define FAKE_SCRATCH_BYTES (64u * 1024u)

struct fake_block {
   uint32_t index;
};

static uint32_t fake_alloc_calls;
static uint32_t fake_release_calls;
static uint32_t fake_outstanding;
static uint8_t fake_scratch[FAKE_SCRATCH_BYTES];

static void
fake_reset(void)
{
   fake_alloc_calls = 0;
   fake_release_calls = 0;
   fake_outstanding = 0;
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
   if (index > FAKE_BLOCK_MAX)
      return NULL;
   block = (struct fake_block *)malloc(sizeof(*block));
   if (block == NULL)
      return NULL;
   block->index = index;
   *out_alloc = index;
   *out_size = bytes;
   *out_va = 0x10000000ull + (uint64_t)index * 0x1000ull;
   fake_outstanding++;
   return block;
}

static void
fake_block_release(void *ctx, void *res, int keep_va)
{
   (void)ctx;
   (void)keep_va;
   if (res == NULL)
      return;
   fake_release_calls++;
   if (fake_outstanding > 0u)
      fake_outstanding--;
   free(res);
}

/* 常驻 CPU 映射：只给不超过小缓冲的块（大的编码尺寸上公共层按映射失败处理，与
 * 本测试无关的那条路径照样走到）。 */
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
   if (out_fence != NULL)
      *out_fence = 0;
   return -1;
}

static const struct panvk_video_dec_host fake_host = {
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

/* 一份编码 profile：编码操作的 profile 信息结构与 profile 主结构。 */
struct enc_case {
   const char *name;
   enum panvk_video_enc_codec codec;
   VkVideoProfileInfoKHR info;
   union {
      VkVideoEncodeH264ProfileInfoKHR h264;
      VkVideoEncodeH265ProfileInfoKHR h265;
      VkVideoDecodeH264ProfileInfoKHR dec_h264;
   } prof;
};

static void
enc_case_init(struct enc_case *tc, enum panvk_video_enc_codec codec)
{
   memset(tc, 0, sizeof(*tc));
   tc->codec = codec;
   tc->info.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   tc->info.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   tc->info.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   tc->info.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;

   if (codec == PANVK_VIDEO_ENC_CODEC_H264) {
      tc->name = "H.264";
      tc->info.videoCodecOperation =
         VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR;
      tc->prof.h264.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR;
      tc->prof.h264.stdProfileIdc = STD_VIDEO_H264_PROFILE_IDC_HIGH;
      tc->info.pNext = &tc->prof.h264;
   } else {
      tc->name = "H.265";
      tc->info.videoCodecOperation =
         VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR;
      tc->prof.h265.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR;
      tc->prof.h265.stdProfileIdc = STD_VIDEO_H265_PROFILE_IDC_MAIN;
      tc->info.pNext = &tc->prof.h265;
   }
}

/* 建一个编码会话：pNext 给创建专用的结构（编码的会话创建信息、帧内刷新），
 * version_delta 给标头版本加一个量。 */
static VkResult
create_encode(const struct enc_case *tc, uint32_t width, uint32_t height,
              uint32_t dpb_slots, uint32_t active_refs, VkFormat picture_format,
              int32_t version_delta, const void *session_pnext,
              VkVideoSessionKHR *out_session)
{
   struct panvk_video_enc_caps caps;
   VkExtensionProperties header;
   VkVideoSessionCreateInfoKHR info;

   panvk_video_enc_caps_get(tc->codec, &caps);

   memset(&header, 0, sizeof(header));
   snprintf(header.extensionName, sizeof(header.extensionName), "%s",
            caps.std_header_version_name);
   header.specVersion =
      (uint32_t)((int32_t)caps.std_header_version + version_delta);

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR;
   info.pNext = session_pnext;
   info.queueFamilyIndex = 0u;
   info.flags =
      VK_VIDEO_SESSION_CREATE_ALLOW_ENCODE_PARAMETER_OPTIMIZATIONS_BIT_KHR;
   info.pVideoProfile = &tc->info;
   info.pictureFormat = picture_format;
   info.referencePictureFormat = picture_format;
   info.maxCodedExtent.width = width;
   info.maxCodedExtent.height = height;
   info.maxDpbSlots = dpb_slots;
   info.maxActiveReferencePictures = active_refs;
   info.pStdHeaderVersion = &header;

   *out_session = VK_NULL_HANDLE;
   return panvk_CreateVideoSessionKHR(test_device, &info, NULL, out_session);
}

/* FFmpeg 的填法：DPB 槽与活动参考数取能力报的值，格式取 8 位 4:2:0 的编码格式。 */
static VkResult
create_encode_default(const struct enc_case *tc, uint32_t width,
                      uint32_t height, VkVideoSessionKHR *out_session)
{
   struct panvk_video_enc_caps caps;

   panvk_video_enc_caps_get(tc->codec, &caps);
   return create_encode(tc, width, height, caps.max_dpb_slots,
                        caps.max_active_reference_pictures,
                        VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, NULL,
                        out_session);
}

static void
destroy_session(VkVideoSessionKHR session)
{
   panvk_DestroyVideoSessionKHR(test_device, session, NULL);
}

/* 取会话内存需求：count 作入参（数组容量），pReqs 可为 NULL。 */
static VkResult
session_memory_requirements(VkVideoSessionKHR session, uint32_t *count,
                            VkVideoSessionMemoryRequirementsKHR *reqs)
{
   return panvk_GetVideoSessionMemoryRequirementsKHR(test_device, session,
                                                     count, reqs);
}

static VkResult
bind_session_memory(VkVideoSessionKHR session, uint32_t count,
                    const VkBindVideoSessionMemoryInfoKHR *infos)
{
   return panvk_BindVideoSessionMemoryKHR(test_device, session, count, infos);
}

/* ------------------------------------------------------------------ */
/* 用例 1：两种格式的建与拆                                            */
/* ------------------------------------------------------------------ */

static void
test_formats_and_extents(void)
{
   static const VkExtent2D sizes[] = {
      {64u, 64u}, {1920u, 1080u}, {4096u, 2304u},
   };

   env_init();
   for (uint32_t c = 0; c < (uint32_t)PANVK_VIDEO_ENC_CODEC_COUNT; c++) {
      struct enc_case tc;
      VkVideoSessionKHR session;

      enc_case_init(&tc, (enum panvk_video_enc_codec)c);
      for (uint32_t s = 0; s < 3u; s++) {
         VkResult result = create_encode_default(&tc, sizes[s].width,
                                                sizes[s].height, &session);

         CHECK(result == VK_SUCCESS, "%s %ux%u: create returns %d", tc.name,
               sizes[s].width, sizes[s].height, (int)result);
         if (result != VK_SUCCESS)
            continue;
         CHECK(session != VK_NULL_HANDLE, "%s %ux%u: handle is NULL", tc.name,
               sizes[s].width, sizes[s].height);
         destroy_session(session);
      }
      CHECK(fake_alloc_calls == 0u,
            "%s: the encode session allocated %u decoder block(s)", tc.name,
            fake_alloc_calls);
   }
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 2：DPB 槽与活动参考数                                          */
/* ------------------------------------------------------------------ */

static void
test_slots_and_refs(void)
{
   struct enc_case tc;
   VkVideoSessionKHR session;
   VkResult result;

   env_init();
   enc_case_init(&tc, PANVK_VIDEO_ENC_CODEC_H264);

   /* 只编帧内：0 槽 0 参考 */
   result = create_encode(&tc, 1920u, 1080u, 0u, 0u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, NULL,
                         &session);
   CHECK(result == VK_SUCCESS, "dpb 0 refs 0: create returns %d", (int)result);
   if (result == VK_SUCCESS)
      destroy_session(session);

   /* 1 个参考（本次的会话上限） */
   result = create_encode(&tc, 1920u, 1080u, 2u, 1u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, NULL,
                         &session);
   CHECK(result == VK_SUCCESS, "dpb 2 refs 1: create returns %d", (int)result);
   if (result == VK_SUCCESS)
      destroy_session(session);

   /* 槽数取能力上限、活动参考 1：FFmpeg 建会话时两项都取能力报的值
    * （libavcodec/vulkan_encode.c 的 session_create.maxDpbSlots）。 */
   result = create_encode(&tc, 1920u, 1080u, PANVK_VIDEO_ENC_MAX_DPB_SLOTS, 1u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, NULL,
                         &session);
   CHECK(result == VK_SUCCESS, "dpb %u refs 1: create returns %d",
         (unsigned)PANVK_VIDEO_ENC_MAX_DPB_SLOTS, (int)result);
   if (result == VK_SUCCESS)
      destroy_session(session);

   /* 槽数超过能力上限 */
   result = create_encode(&tc, 1920u, 1080u, PANVK_VIDEO_ENC_MAX_DPB_SLOTS + 1u,
                         1u, VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, NULL,
                         &session);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "dpb %u: create returns %d, expected VK_ERROR_INITIALIZATION_FAILED",
         (unsigned)(PANVK_VIDEO_ENC_MAX_DPB_SLOTS + 1u), (int)result);

   /* 2 个活动参考超过能力（1） */
   result = create_encode(&tc, 1920u, 1080u, 2u, 2u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, NULL,
                         &session);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "refs 2: create returns %d, expected VK_ERROR_INITIALIZATION_FAILED",
         (int)result);

   /* 两者只有一个为 0 */
   result = create_encode(&tc, 1920u, 1080u, 0u, 1u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, NULL,
                         &session);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "dpb 0 refs 1: create returns %d", (int)result);
   result = create_encode(&tc, 1920u, 1080u, 2u, 0u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, NULL,
                         &session);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "dpb 2 refs 0: create returns %d", (int)result);

   /* 宽为奇数：4:2:0 的两个平面按半个像素取样，不受理 */
   result = create_encode(&tc, 1921u, 1080u, 2u, 1u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, NULL,
                         &session);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR,
         "width 1921: create returns %d", (int)result);

   /* 超出编码库的尺寸上界（4096×2304） */
   result = create_encode(&tc, 4098u, 2304u, 2u, 1u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, NULL,
                         &session);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "width 4098: create returns %d", (int)result);

   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 3：图像格式                                                    */
/* ------------------------------------------------------------------ */

/* 主格式填对、参考格式填 label 指的那一个：期望拒绝（两个格式各自核一次）。 */
static void
check_reference_format(const struct enc_case *tc, VkFormat format,
                       const char *label)
{
   struct panvk_video_enc_caps caps;
   VkExtensionProperties header;
   VkVideoSessionCreateInfoKHR info;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkResult result;

   panvk_video_enc_caps_get(tc->codec, &caps);
   memset(&header, 0, sizeof(header));
   snprintf(header.extensionName, sizeof(header.extensionName), "%s",
            caps.std_header_version_name);
   header.specVersion = caps.std_header_version;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR;
   info.pVideoProfile = &tc->info;
   info.pictureFormat = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
   info.referencePictureFormat = format;
   info.maxCodedExtent.width = 1920u;
   info.maxCodedExtent.height = 1080u;
   info.maxDpbSlots = 2u;
   info.maxActiveReferencePictures = 1u;
   info.pStdHeaderVersion = &header;

   result = panvk_CreateVideoSessionKHR(test_device, &info, NULL, &session);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR,
         "referencePictureFormat %s: create returns %d", label, (int)result);
}

static void
test_picture_formats(void)
{
   struct enc_case tc;
   VkVideoSessionKHR session;
   VkResult result;

   env_init();
   enc_case_init(&tc, PANVK_VIDEO_ENC_CODEC_H264);

   /* 编码只收 G8_B8R8_2PLANE_420_UNORM；G10X6（10 位）在本 profile 上不受理。 */
   result = create_encode(&tc, 1920u, 1080u, 2u, 1u,
                         VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16,
                         0, NULL, &session);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR,
         "pictureFormat G10X6: create returns %d", (int)result);

   /* VK_FORMAT_UNDEFINED 是枚举里"未定"的取值，同样不受理。 */
   result = create_encode(&tc, 1920u, 1080u, 2u, 1u, VK_FORMAT_UNDEFINED, 0,
                          NULL, &session);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR,
         "pictureFormat UNDEFINED: create returns %d", (int)result);
   env_fini();

   /* referencePictureFormat 单独填错：主格式对，参考格式是 10 位或未定。 */
   env_init();
   enc_case_init(&tc, PANVK_VIDEO_ENC_CODEC_H265);
   check_reference_format(&tc,
      VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16, "G10X6");
   check_reference_format(&tc, VK_FORMAT_UNDEFINED, "UNDEFINED");
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 4：标头版本                                                    */
/* ------------------------------------------------------------------ */

static void
test_std_header_version(void)
{
   struct enc_case tc;
   VkVideoSessionKHR session;
   VkResult result;

   env_init();
   enc_case_init(&tc, PANVK_VIDEO_ENC_CODEC_H264);
   result = create_encode(&tc, 1920u, 1080u, 2u, 1u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 1, NULL,
                         &session);
   CHECK(result == VK_ERROR_VIDEO_STD_VERSION_NOT_SUPPORTED_KHR,
         "version +1: create returns %d", (int)result);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 5：useMaxLevelIdc                                              */
/* ------------------------------------------------------------------ */

static void
test_max_level_idc(void)
{
   struct enc_case tc;
   VkVideoEncodeH264SessionCreateInfoKHR h264_create;
   VkVideoEncodeH265SessionCreateInfoKHR h265_create;
   VkVideoSessionKHR session;
   VkResult result;

   /* H.264：能力报 5.2（15）；5.2 收、6.0（16）与 INVALID 拒。 */
   env_init();
   enc_case_init(&tc, PANVK_VIDEO_ENC_CODEC_H264);
   memset(&h264_create, 0, sizeof(h264_create));
   h264_create.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_CREATE_INFO_KHR;
   h264_create.useMaxLevelIdc = VK_TRUE;

   h264_create.maxLevelIdc = STD_VIDEO_H264_LEVEL_IDC_5_2;
   result = create_encode(&tc, 1920u, 1080u, 2u, 1u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, &h264_create,
                         &session);
   CHECK(result == VK_SUCCESS, "level 5.2: create returns %d", (int)result);
   if (result == VK_SUCCESS)
      destroy_session(session);

   h264_create.maxLevelIdc = STD_VIDEO_H264_LEVEL_IDC_6_0;
   result = create_encode(&tc, 1920u, 1080u, 2u, 1u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, &h264_create,
                         &session);
   CHECK(result == VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR,
         "level 6.0: create returns %d", (int)result);

   h264_create.maxLevelIdc = STD_VIDEO_H264_LEVEL_IDC_INVALID;
   result = create_encode(&tc, 1920u, 1080u, 2u, 1u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, &h264_create,
                         &session);
   CHECK(result == VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR,
         "level INVALID: create returns %d", (int)result);

   /* useMaxLevelIdc 为假时 maxLevelIdc 不参与判定 */
   h264_create.useMaxLevelIdc = VK_FALSE;
   h264_create.maxLevelIdc = STD_VIDEO_H264_LEVEL_IDC_6_0;
   result = create_encode(&tc, 1920u, 1080u, 2u, 1u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, &h264_create,
                         &session);
   CHECK(result == VK_SUCCESS,
         "level 6.0 without useMaxLevelIdc: create returns %d", (int)result);
   if (result == VK_SUCCESS)
      destroy_session(session);
   env_fini();

   /* H.265：能力报 6.0（10）；6.0 收、6.1（11）与 INVALID 拒。 */
   env_init();
   enc_case_init(&tc, PANVK_VIDEO_ENC_CODEC_H265);
   memset(&h265_create, 0, sizeof(h265_create));
   h265_create.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_CREATE_INFO_KHR;
   h265_create.useMaxLevelIdc = VK_TRUE;

   h265_create.maxLevelIdc = STD_VIDEO_H265_LEVEL_IDC_6_0;
   result = create_encode(&tc, 1920u, 1080u, 2u, 1u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, &h265_create,
                         &session);
   CHECK(result == VK_SUCCESS, "level 6.0: create returns %d", (int)result);
   if (result == VK_SUCCESS)
      destroy_session(session);

   h265_create.maxLevelIdc = STD_VIDEO_H265_LEVEL_IDC_6_1;
   result = create_encode(&tc, 1920u, 1080u, 2u, 1u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, &h265_create,
                         &session);
   CHECK(result == VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR,
         "level 6.1: create returns %d", (int)result);

   h265_create.maxLevelIdc = STD_VIDEO_H265_LEVEL_IDC_INVALID;
   result = create_encode(&tc, 1920u, 1080u, 2u, 1u,
                         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, &h265_create,
                         &session);
   CHECK(result == VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR,
         "level INVALID: create returns %d", (int)result);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 6：会话内存需求                                                */
/* ------------------------------------------------------------------ */

static void
check_intra_memory(const struct enc_case *tc, uint32_t width, uint32_t height,
                   uint64_t expected_bytes)
{
   VkVideoSessionKHR session;
   VkVideoSessionMemoryRequirementsKHR req;
   VkResult result;
   uint32_t count;

   result = create_encode(tc, width, height, 0u, 0u,
                          VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, NULL,
                          &session);
   CHECK(result == VK_SUCCESS, "%s %ux%u dpb 0: create returns %d", tc->name,
         width, height, (int)result);
   if (result != VK_SUCCESS)
      return;

   /* 只查个数 */
   count = 0u;
   result = session_memory_requirements(session, &count, NULL);
   CHECK(result == VK_SUCCESS && count == 1u,
         "%s %ux%u dpb 0: count query returns %d count=%u", tc->name, width,
         height, (int)result, count);

   /* 容量 0 时返回 VK_INCOMPLETE，个数写 0 */
   count = 0u;
   result = session_memory_requirements(session, &count, &req);
   CHECK(result == VK_INCOMPLETE && count == 0u,
         "%s %ux%u dpb 0: zero-capacity query returns %d count=%u", tc->name,
         width, height, (int)result, count);

   /* 容量 1：索引 0、一份重建帧、对齐 65536、全部内存类型 */
   memset(&req, 0, sizeof(req));
   req.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR;
   count = 1u;
   result = session_memory_requirements(session, &count, &req);
   CHECK(result == VK_SUCCESS && count == 1u,
         "%s %ux%u dpb 0: one-element query returns %d count=%u", tc->name,
         width, height, (int)result, count);
   CHECK(req.memoryBindIndex == 0u, "%s %ux%u: memoryBindIndex is %u",
         tc->name, width, height, req.memoryBindIndex);
   CHECK(req.memoryRequirements.size == expected_bytes,
         "%s %ux%u: size is %" PRIu64 ", expected %" PRIu64, tc->name, width,
         height, (uint64_t)req.memoryRequirements.size, expected_bytes);
   CHECK(req.memoryRequirements.alignment == INTRA_ALIGN,
         "%s %ux%u: alignment is %" PRIu64, tc->name, width, height,
         (uint64_t)req.memoryRequirements.alignment);
   CHECK(req.memoryRequirements.memoryTypeBits == ~0u,
         "%s %ux%u: memoryTypeBits is 0x%x", tc->name, width, height,
         (unsigned)req.memoryRequirements.memoryTypeBits);

   destroy_session(session);
}

/* 有 DPB 槽的会话不报内存绑定项。 */
static void
check_slotted_memory(const struct enc_case *tc)
{
   VkVideoSessionKHR session;
   VkVideoSessionMemoryRequirementsKHR req;
   VkResult result;
   uint32_t count;

   result = create_encode_default(tc, 1920u, 1080u, &session);
   CHECK(result == VK_SUCCESS, "%s dpb 2: create returns %d", tc->name,
         (int)result);
   if (result != VK_SUCCESS)
      return;
   count = 0u;
   result = session_memory_requirements(session, &count, NULL);
   CHECK(result == VK_SUCCESS && count == 0u,
         "%s dpb 2: count query returns %d count=%u", tc->name, (int)result,
         count);
   count = 1u;
   result = session_memory_requirements(session, &count, &req);
   CHECK(result == VK_SUCCESS && count == 0u,
         "%s dpb 2: array query returns %d count=%u", tc->name, (int)result,
         count);
   destroy_session(session);
}

static void
test_session_memory(void)
{
   /* 参考脚本第 1 节的三行合计（64×64、1920×1080、4096×2304）。 */
   static const struct {
      uint32_t width;
      uint32_t height;
      uint64_t h264;
      uint64_t h265;
   } rows[] = {
      {64u, 64u, 24576u, 28672u},
      {1920u, 1080u, 3362816u, 3551232u},
      {4096u, 2304u, 15007744u, 15540224u},
   };
   struct enc_case tc;

   env_init();
   enc_case_init(&tc, PANVK_VIDEO_ENC_CODEC_H264);
   for (uint32_t i = 0; i < 3u; i++)
      check_intra_memory(&tc, rows[i].width, rows[i].height, rows[i].h264);
   check_slotted_memory(&tc);
   env_fini();

   env_init();
   enc_case_init(&tc, PANVK_VIDEO_ENC_CODEC_H265);
   for (uint32_t i = 0; i < 3u; i++)
      check_intra_memory(&tc, rows[i].width, rows[i].height, rows[i].h265);
   check_slotted_memory(&tc);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 7：绑定会话内存                                                */
/* ------------------------------------------------------------------ */

/* 取编码会话记下的帧内内存绑定：未绑定时返回 false，绑定时写出内存句柄。 */
static bool
enc_intra_memory(VkVideoSessionKHR session, VkDeviceMemory *out_memory)
{
   struct panvk_video_session *s =
      (struct panvk_video_session *)vk_video_session_from_handle(session);

   return panvk_video_enc_session_intra_memory(s, out_memory, NULL, NULL);
}

/* 绑定会话内存：应用违反规范对参数的约束时，驱动写一行原因后忽略这项绑定并回
 * VK_SUCCESS。理由：vkBindVideoSessionMemoryKHR 允许的返回码里没有参数类错误
 * （VK_ERROR_OUT_OF_HOST_MEMORY、VK_ERROR_OUT_OF_DEVICE_MEMORY、VK_ERROR_UNKNOWN、
 * VK_ERROR_VALIDATION_FAILED），解码一侧对同类情形也是记一行后忽略。 */
static void
test_bind_memory(void)
{
   struct enc_case tc;
   VkVideoSessionKHR session;
   VkBindVideoSessionMemoryInfoKHR info;
   VkResult result;
   VkDeviceMemory bound = VK_NULL_HANDLE;
   /* 驱动只记下句柄，不解引用；最小的逻辑设备分配不出真的内存。 */
   const VkDeviceMemory fake_memory = (VkDeviceMemory)(uintptr_t)0x1000u;
   const VkDeviceMemory other_memory = (VkDeviceMemory)(uintptr_t)0x2000u;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR;
   info.memoryBindIndex = 0u;
   info.memory = fake_memory;
   info.memoryOffset = 0u;
   info.memorySize = RECON_BYTES_H264_1080P;

   env_init();
   enc_case_init(&tc, PANVK_VIDEO_ENC_CODEC_H264);
   result = create_encode(&tc, 1920u, 1080u, 0u, 0u,
                          VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, NULL,
                          &session);
   CHECK(result == VK_SUCCESS, "dpb 0: create returns %d", (int)result);
   if (result == VK_SUCCESS) {
      /* 个数 0：什么都不绑，成功 */
      result = bind_session_memory(session, 0u, NULL);
      CHECK(result == VK_SUCCESS, "count 0: bind returns %d", (int)result);
      CHECK(!enc_intra_memory(session, &bound),
            "count 0: a binding was recorded");

      /* 个数非 0 而数组为空：应用违反 VUID（数组长度必须等于个数），记一行后忽略 */
      result = bind_session_memory(session, 1u, NULL);
      CHECK(result == VK_SUCCESS, "count 1 array NULL: bind returns %d",
            (int)result);
      CHECK(!enc_intra_memory(session, &bound),
            "count 1 array NULL: a binding was recorded");

      /* 个数 2：报出的项只有 1 项，记一行后忽略 */
      {
         VkBindVideoSessionMemoryInfoKHR two[2];

         two[0] = info;
         two[1] = info;
         two[1].memoryBindIndex = 1u;
         result = bind_session_memory(session, 2u, two);
         CHECK(result == VK_SUCCESS, "count 2: bind returns %d", (int)result);
         CHECK(!enc_intra_memory(session, &bound),
               "count 2: a binding was recorded");
      }

      /* 索引 1：报出的索引只有 0 */
      {
         VkBindVideoSessionMemoryInfoKHR bad = info;

         bad.memoryBindIndex = 1u;
         result = bind_session_memory(session, 1u, &bad);
         CHECK(result == VK_SUCCESS, "index 1: bind returns %d", (int)result);
         CHECK(!enc_intra_memory(session, &bound),
               "index 1: a binding was recorded");
      }

      /* 句柄为空 */
      {
         VkBindVideoSessionMemoryInfoKHR bad = info;

         bad.memory = VK_NULL_HANDLE;
         result = bind_session_memory(session, 1u, &bad);
         CHECK(result == VK_SUCCESS, "memory NULL: bind returns %d",
               (int)result);
         CHECK(!enc_intra_memory(session, &bound),
               "memory NULL: a binding was recorded");
      }

      /* 索引 0、一项、非空句柄：记下内存与偏移 */
      result = bind_session_memory(session, 1u, &info);
      CHECK(result == VK_SUCCESS, "index 0: bind returns %d", (int)result);
      CHECK(enc_intra_memory(session, &bound) && bound == fake_memory,
            "index 0: the binding was not recorded");

      /* 同一索引再绑一次（换一块内存）：仍记着第一块 */
      {
         VkBindVideoSessionMemoryInfoKHR again = info;

         again.memory = other_memory;
         result = bind_session_memory(session, 1u, &again);
         CHECK(result == VK_SUCCESS, "rebind: bind returns %d", (int)result);
         CHECK(enc_intra_memory(session, &bound) && bound == fake_memory,
               "rebind: the recorded binding changed");
      }

      destroy_session(session);
   }

   /* 有 DPB 槽的会话不报绑定：给一项即记一行后忽略 */
   result = create_encode_default(&tc, 1920u, 1080u, &session);
   CHECK(result == VK_SUCCESS, "dpb 2: create returns %d", (int)result);
   if (result == VK_SUCCESS) {
      result = bind_session_memory(session, 1u, &info);
      CHECK(result == VK_SUCCESS, "dpb 2: bind returns %d", (int)result);
      CHECK(!enc_intra_memory(session, &bound),
            "dpb 2: a binding was recorded");
      destroy_session(session);
   }
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 8：两个会话同时在                                              */
/* ------------------------------------------------------------------ */

static void
test_two_sessions(void)
{
   struct enc_case h264, h265;
   VkVideoSessionKHR a = VK_NULL_HANDLE;
   VkVideoSessionKHR b = VK_NULL_HANDLE;
   VkResult ra, rb;

   env_init();
   enc_case_init(&h264, PANVK_VIDEO_ENC_CODEC_H264);
   enc_case_init(&h265, PANVK_VIDEO_ENC_CODEC_H265);

   ra = create_encode_default(&h264, 1920u, 1080u, &a);
   rb = create_encode_default(&h265, 4096u, 2304u, &b);
   CHECK(ra == VK_SUCCESS && rb == VK_SUCCESS,
         "two sessions: create returns %d and %d", (int)ra, (int)rb);
   CHECK(a != VK_NULL_HANDLE && b != VK_NULL_HANDLE && a != b,
         "two sessions: handles are %p and %p", (void *)a, (void *)b);

   if (a != VK_NULL_HANDLE)
      destroy_session(a);
   if (b != VK_NULL_HANDLE)
      destroy_session(b);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 9：设备丢失后拆                                                */
/* ------------------------------------------------------------------ */

static void
test_destroy_after_device_lost(void)
{
   struct enc_case tc;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkResult result;

   env_init();
   enc_case_init(&tc, PANVK_VIDEO_ENC_CODEC_H265);
   result = create_encode(&tc, 1920u, 1080u, 0u, 0u,
                          VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 0, NULL,
                          &session);
   CHECK(result == VK_SUCCESS, "dpb 0: create returns %d", (int)result);

   panvk_video_session_test_device_set_lost(test_device);
   if (session != VK_NULL_HANDLE) {
      /* 拆会话不调设备：丢失后仍然拆完，不挂 */
      destroy_session(session);
   }
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 10：解码会话照旧                                               */
/* ------------------------------------------------------------------ */

static void
test_decode_session_unchanged(void)
{
   VkVideoProfileInfoKHR profile;
   VkVideoDecodeH264ProfileInfoKHR h264;
   VkVideoCapabilitiesKHR caps;
   VkVideoSessionCreateInfoKHR info;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionMemoryRequirementsKHR req;
   VkBindVideoSessionMemoryInfoKHR bind;
   VkResult result;
   uint32_t count;

   env_init();

   /* 解码的 profile：尺寸取向量文件里的真实尺寸 176×144（宽 176）。 */
   memset(&profile, 0, sizeof(profile));
   profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR;
   profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   memset(&h264, 0, sizeof(h264));
   h264.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR;
   h264.stdProfileIdc = STD_VIDEO_H264_PROFILE_IDC_HIGH;
   h264.pictureLayout = VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR;
   profile.pNext = &h264;

   memset(&caps, 0, sizeof(caps));
   caps.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
   result = panvk_video_fill_capabilities(&profile, &caps);
   CHECK(result == VK_SUCCESS, "decode: capability query returns %d",
         (int)result);
   if (result != VK_SUCCESS) {
      env_fini();
      return;
   }

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR;
   info.queueFamilyIndex = 0u;
   info.pVideoProfile = &profile;
   info.pictureFormat = panvk_video_format_for_profile(&profile);
   info.referencePictureFormat = info.pictureFormat;
   info.maxCodedExtent.width = 176u;
   info.maxCodedExtent.height = 144u;
   info.maxDpbSlots = caps.maxDpbSlots;
   info.maxActiveReferencePictures = caps.maxActiveReferencePictures;
   info.pStdHeaderVersion =
      &caps.stdHeaderVersion;

   result = panvk_CreateVideoSessionKHR(test_device, &info, NULL, &session);
   CHECK(result == VK_SUCCESS, "decode: create returns %d", (int)result);
   CHECK(fake_alloc_calls > 0u, "decode: the session built no blocks");
   if (result != VK_SUCCESS) {
      env_fini();
      return;
   }

   /* 会话内存仍报 0 项 */
   count = 0u;
   result = session_memory_requirements(session, &count, NULL);
   CHECK(result == VK_SUCCESS && count == 0u,
         "decode: count query returns %d count=%u", (int)result, count);
   count = 1u;
   memset(&req, 0, sizeof(req));
   req.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR;
   result = session_memory_requirements(session, &count, &req);
   CHECK(result == VK_SUCCESS && count == 0u,
         "decode: array query returns %d count=%u", (int)result, count);

   /* 绑定个数非 0 仍被忽略并成功 */
   memset(&bind, 0, sizeof(bind));
   bind.sType = VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR;
   bind.memoryBindIndex = 0u;
   bind.memory = (VkDeviceMemory)(uintptr_t)0x2000u;
   bind.memoryOffset = 0u;
   bind.memorySize = 4096u;
   result = bind_session_memory(session, 1u, &bind);
   CHECK(result == VK_SUCCESS, "decode: bind returns %d", (int)result);

   destroy_session(session);
   CHECK(fake_outstanding == 0u, "decode: %u block(s) left after destroy",
         fake_outstanding);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 11：未定的编码操作                                             */
/* ------------------------------------------------------------------ */

static void
test_none_operation(void)
{
   struct enc_case tc;
   VkVideoCapabilitiesKHR caps;
   VkVideoSessionCreateInfoKHR info;
   VkVideoSessionKHR session;
   VkResult result;

   env_init();
   enc_case_init(&tc, PANVK_VIDEO_ENC_CODEC_H264);
   tc.info.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_NONE_KHR;
   tc.info.pNext = NULL;

   memset(&caps, 0, sizeof(caps));
   caps.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR;
   info.pVideoProfile = &tc.info;
   info.pictureFormat = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
   info.referencePictureFormat = info.pictureFormat;
   info.maxCodedExtent.width = 1920u;
   info.maxCodedExtent.height = 1080u;
   info.maxDpbSlots = 2u;
   info.maxActiveReferencePictures = 1u;
   info.pStdHeaderVersion = &caps.stdHeaderVersion;

   result = panvk_CreateVideoSessionKHR(test_device, &info, NULL, &session);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
         "NONE operation: create returns %d", (int)result);
   env_fini();
}

int
main(void)
{
   test_formats_and_extents();
   test_slots_and_refs();
   test_picture_formats();
   test_std_header_version();
   test_max_level_idc();
   test_session_memory();
   test_bind_memory();
   test_two_sessions();
   test_destroy_after_device_lost();
   test_decode_session_unchanged();
   test_none_operation();

   if (failures != 0) {
      printf("panvk_video_enc_session: %d check(s) failed\n", failures);
      return 1;
   }
   printf("panvk_video_enc_session: all checks passed\n");
   return 0;
}
