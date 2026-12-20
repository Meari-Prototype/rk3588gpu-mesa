/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-ENC

/*
 * panvk_video_enc_session.c --
 *     Vulkan 视频编码会话：建与拆、会话内存的需求与绑定。编解码共用的四个入口在
 *     panvk_video_session.c，按操作类型分到本文件或解码的一支。
 *
 *     编码会话不带解码的公共层对象与紧凑面表：会话对象只分配自身，编码状态另分配
 *     一份挂在 session->enc 之后。编码状态含编码格式、会话锁、已初始化位、码率状态、
 *     参考状态与只编帧内时的会话内存绑定（结构与理由写在 panvk_video_enc.h）。
 *
 *     建会话的核对次序即判定次序，第一处不过写一行原因并回该处定的返回码：
 *       1. profile 的受理（panvk_video_enc_rules.h 的纯函数：操作、profile 组合、
 *          位深与 profile 的取值范围）；
 *       2. pStdHeaderVersion 的名字与版本都和本格式的能力相同；
 *       3. maxCodedExtent 在能力界内，且宽高为偶数；
 *       4. maxDpbSlots 与 maxActiveReferencePictures 不超过能力，且两者同为 0 或
 *          同为非 0（规范 VUID-VkVideoSessionCreateInfoKHR-maxDpbSlots-04850）；
 *       5. pictureFormat 与 referencePictureFormat 都是 G8_B8R8_2PLANE_420_UNORM；
 *       6. flags 不含量化图的两位，pNext 不含帧内刷新的模式；
 *       7. useMaxLevelIdc 为真时 maxLevelIdc 不大于能力。
 *
 *     会话内存只在 maxDpbSlots 为 0 时报一项（只编帧内的会话，容量是 maxCodedExtent
 *     的一份重建帧，按编码 DPB 图像的布局函数算），其余报 0 项。理由：有 DPB 槽的
 *     会话每帧都要给重建帧的去处，驱动不需要另绑一块；没有槽的会话照 RADV 的
 *     intra_only_dpb（radv_video.c 的 create_intra_only_dpb 与取内存需求的一处）由
 *     应用绑一块内存。
 *
 *     绑内存：只收一项、索引 0、非空句柄，且此前没有绑过。其余情形（个数非 0 而
 *     数组为空、个数不是 1、索引不是 0、句柄为空、重复绑定、有槽的会话给绑定）都是
 *     应用违反了规范的参数约束：各写一行原因后忽略这项绑定并回 VK_SUCCESS。
 *     理由：vkBindVideoSessionMemoryKHR 允许的返回码里没有参数类错误
 *     （VK_ERROR_OUT_OF_HOST_MEMORY、VK_ERROR_OUT_OF_DEVICE_MEMORY、
 *     VK_ERROR_UNKNOWN、VK_ERROR_VALIDATION_FAILED），解码一侧对同类情形也是记一行
 *     后忽略；只编帧内的会话没绑到内存时，执行按回 ERROR 并写原因，不会
 *     静默运行错。
 *
 *     拆会话：应用保证没有在途使用；持会话对象的锁 → 持编码锁放码率与参考状态 →
 *     放编码状态 → vk_video_session_finish。会话内存由应用释放，本模块只丢掉记下的
 *     引用，不解映射它。
 *
 *     本文件是 Windows 档的 .c：它包含 kmod 的视频头（开 PANVK_VIDEO_DEVICE_IMPL），
 *     只有这一档有契约头的包含路径。
 */

#define PANVK_VIDEO_DEVICE_IMPL 1

/* vk_wddm_sync.h 与 kmod 的视频头会带进 windows.h / d3dkmthk.h，两个宏必须先于任何
 * 可能引入它们的头（照 panvk_video_session.c 的文件头）。 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef NOMINMAX
#define NOMINMAX 1
#endif

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "vk_alloc.h"
#include "vk_device.h"
#include "vk_log.h"
#include "vk_object.h"
#include "vk_video.h"

#include "util/log.h"
#include "util/macros.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"

#include "venc_rc.h"

#include "panvk_device.h"
#include "panvk_image.h"
#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_enc.h"
#include "panvk_video_enc_rules.h"
#include "panvk_video_queue.h"

/* 只编帧内时会话内存的对齐：一份重建帧的四块按 4 KiB 对齐，外层取 64 KiB（与编码
 * DPB 图像的内存对齐相同）。 */
#define PANVK_VIDEO_ENC_INTRA_ALIGN 65536u

/* 拒绝、失败与忽略的原因。同一原因只在进程里写第一次全文，此后只计数；不同的原因
 * 各占一项，避免一种原因的日志把另一种盖掉。 */
enum panvk_video_enc_session_reason {
   PANVK_VIDEO_ENC_SESSION_REASON_PROFILE = 0,
   PANVK_VIDEO_ENC_SESSION_REASON_STD_VERSION,
   PANVK_VIDEO_ENC_SESSION_REASON_EXTENT,
   PANVK_VIDEO_ENC_SESSION_REASON_EXTENT_ODD,
   PANVK_VIDEO_ENC_SESSION_REASON_DPB_SLOTS,
   PANVK_VIDEO_ENC_SESSION_REASON_ACTIVE_REFS,
   PANVK_VIDEO_ENC_SESSION_REASON_SLOTS_PAIR,
   PANVK_VIDEO_ENC_SESSION_REASON_PICTURE_FORMAT,
   PANVK_VIDEO_ENC_SESSION_REASON_REF_FORMAT,
   PANVK_VIDEO_ENC_SESSION_REASON_FLAGS,
   PANVK_VIDEO_ENC_SESSION_REASON_INTRA_REFRESH,
   PANVK_VIDEO_ENC_SESSION_REASON_LEVEL_H264,
   PANVK_VIDEO_ENC_SESSION_REASON_LEVEL_H265,
   PANVK_VIDEO_ENC_SESSION_REASON_BIND_ARRAY,
   PANVK_VIDEO_ENC_SESSION_REASON_BIND_COUNT,
   PANVK_VIDEO_ENC_SESSION_REASON_BIND_INDEX,
   PANVK_VIDEO_ENC_SESSION_REASON_BIND_NONE,
   PANVK_VIDEO_ENC_SESSION_REASON_BIND_REBIND,
   PANVK_VIDEO_ENC_SESSION_REASON_BIND_MEMORY,
   PANVK_VIDEO_ENC_SESSION_REASON_LAYOUT,
   PANVK_VIDEO_ENC_SESSION_REASON_COUNT,
};

static uint32_t enc_reason_count[PANVK_VIDEO_ENC_SESSION_REASON_COUNT];

static bool
enc_reason_first(enum panvk_video_enc_session_reason reason)
{
   return p_atomic_inc_return(&enc_reason_count[reason]) == 1;
}

/* 会话的编码状态；解码会话为 NULL。 */
static struct panvk_video_enc_session *
enc_of(const struct panvk_video_session *session)
{
   return (struct panvk_video_enc_session *)session->enc;
}

/* 码率状态的初值：DEFAULT 与编码库的固定 QP。RESET 与拆会话都用它。 */
static void
enc_rc_default(struct panvk_video_enc_rc_state *rc)
{
   memset(rc, 0, sizeof(*rc));
   rc->mode = PANVK_VIDEO_ENC_RC_DEFAULT;
   rc->qp = VENC_RC_CQP_DEFAULT_QP;
}

/* 一份重建帧的字节数：按编码格式与宽高取编码 DPB 图像的每层布局，会话内存取合计
 * （panvk_video_image.c 的 panvk_video_enc_recon_layout，与编码 DPB 图像同一算法、
 * 与合计一致）。不受理时返回那个错误码：宽高不是编码库界内的
 * 偶数，建会话已把界与偶数核过，走到这里说明两者不一致。 */
static VkResult
enc_intra_bytes(uint32_t codec, uint32_t width, uint32_t height,
                uint64_t *out_size)
{
   struct panvk_video_enc_recon_layout layout;
   VkResult result = panvk_video_enc_recon_layout(codec, width, height, &layout);

   if (result != VK_SUCCESS)
      return result;
   *out_size = layout.total_B;
   return VK_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* 建会话                                                              */
/* ------------------------------------------------------------------ */

/* 编码操作及其专用创建结构的核对。次序与返回码见文件头；返回 VK_SUCCESS 时
 * *out_codec 是本会话的编码格式。 */
static VkResult
enc_create_check(const VkVideoSessionCreateInfoKHR *pCreateInfo,
                 enum panvk_video_enc_codec *out_codec)
{
   const VkVideoProfileInfoKHR *profile = pCreateInfo->pVideoProfile;
   const VkVideoEncodeSessionIntraRefreshCreateInfoKHR *intra_refresh;
   const VkVideoEncodeH264SessionCreateInfoKHR *h264_create;
   const VkVideoEncodeH265SessionCreateInfoKHR *h265_create;
   struct panvk_video_enc_caps caps;
   enum panvk_video_enc_codec codec;
   const char *why = NULL;
   VkResult result;

   /* 1. profile 的受理：操作、编码专用的 profile 结构、运行时对 profile 组合的
    * 约束、本硬件的位深与 profile 范围。 */
   result = panvk_video_enc_profile_check(profile, &codec, &why);
   if (result != VK_SUCCESS) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_PROFILE)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=video profile codecOperation=0x%" PRIx64
                   " reason=%s result=0x%x)",
                   (uint64_t)profile->videoCodecOperation,
                   why != NULL ? why : "unknown", (unsigned)result);
      }
      return result;
   }

   panvk_video_enc_caps_get(codec, &caps);

   /* 2. 标头版本：名字与版本都要相符（规范 videocoding.adoc 的
    * vkCreateVideoSessionKHR 一节）。 */
   if (pCreateInfo->pStdHeaderVersion == NULL ||
       strcmp(pCreateInfo->pStdHeaderVersion->extensionName,
              caps.std_header_version_name) != 0 ||
       pCreateInfo->pStdHeaderVersion->specVersion != caps.std_header_version) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_STD_VERSION)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=stdHeaderVersion name=%s version=%u; the profile takes "
                   "%s version %u)",
                   pCreateInfo->pStdHeaderVersion != NULL
                      ? pCreateInfo->pStdHeaderVersion->extensionName
                      : "(null)",
                   pCreateInfo->pStdHeaderVersion != NULL
                      ? (unsigned)pCreateInfo->pStdHeaderVersion->specVersion
                      : 0u,
                   caps.std_header_version_name,
                   (unsigned)caps.std_header_version);
      }
      return VK_ERROR_VIDEO_STD_VERSION_NOT_SUPPORTED_KHR;
   }

   /* 3. 编码尺寸在能力的两份界之间，且宽高为偶数（4:2:0 的两个平面按半个像素
    * 取样，编码库的重建帧布局也只受理偶数，与解码的会话同一口径）。 */
   if (pCreateInfo->maxCodedExtent.width < caps.min_coded_extent.width ||
       pCreateInfo->maxCodedExtent.height < caps.min_coded_extent.height ||
       pCreateInfo->maxCodedExtent.width > caps.max_coded_extent.width ||
       pCreateInfo->maxCodedExtent.height > caps.max_coded_extent.height) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_EXTENT)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=maxCodedExtent value=%ux%u capability=%ux%u..%ux%u "
                   "codec=%u)",
                   pCreateInfo->maxCodedExtent.width,
                   pCreateInfo->maxCodedExtent.height,
                   caps.min_coded_extent.width, caps.min_coded_extent.height,
                   caps.max_coded_extent.width, caps.max_coded_extent.height,
                   (unsigned)codec);
      }
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   if ((pCreateInfo->maxCodedExtent.width & 1u) != 0u ||
       (pCreateInfo->maxCodedExtent.height & 1u) != 0u) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_EXTENT_ODD)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=maxCodedExtent value=%ux%u); the 4:2:0 video images "
                   "require even extents",
                   pCreateInfo->maxCodedExtent.width,
                   pCreateInfo->maxCodedExtent.height);
      }
      return VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR;
   }

   /* 4. DPB 槽与活动参考数不超过能力（PANVK_VIDEO_ENC_MAX_DPB_SLOTS 与 1）。 */
   if (pCreateInfo->maxDpbSlots > caps.max_dpb_slots) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_DPB_SLOTS)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=maxDpbSlots value=%u capability=%u)",
                   pCreateInfo->maxDpbSlots, caps.max_dpb_slots);
      }
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   if (pCreateInfo->maxActiveReferencePictures >
       caps.max_active_reference_pictures) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_ACTIVE_REFS)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=maxActiveReferencePictures value=%u capability=%u)",
                   pCreateInfo->maxActiveReferencePictures,
                   caps.max_active_reference_pictures);
      }
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   /* 两者同为 0 或同为非 0：只有 0 个槽的会话才是只编帧内的会话。 */
   if ((pCreateInfo->maxDpbSlots == 0u) !=
       (pCreateInfo->maxActiveReferencePictures == 0u)) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_SLOTS_PAIR)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=maxDpbSlots value=%u maxActiveReferencePictures=%u); "
                   "both must be zero or both non-zero",
                   pCreateInfo->maxDpbSlots,
                   pCreateInfo->maxActiveReferencePictures);
      }
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 5. 两个图像格式：本实现的 4:2:0 8 位编码只有这一种。 */
   if (pCreateInfo->pictureFormat != VK_FORMAT_G8_B8R8_2PLANE_420_UNORM) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_PICTURE_FORMAT)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=pictureFormat value=0x%x expected=0x%x)",
                   (unsigned)pCreateInfo->pictureFormat,
                   (unsigned)VK_FORMAT_G8_B8R8_2PLANE_420_UNORM);
      }
      return VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR;
   }
   if (pCreateInfo->referencePictureFormat !=
       VK_FORMAT_G8_B8R8_2PLANE_420_UNORM) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_REF_FORMAT)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=referencePictureFormat value=0x%x expected=0x%x)",
                   (unsigned)pCreateInfo->referencePictureFormat,
                   (unsigned)VK_FORMAT_G8_B8R8_2PLANE_420_UNORM);
      }
      return VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR;
   }

   /* 6. 量化图的两位不支持（能力的编码 flags 不报这两项），帧内刷新也不支持：
    * 本模块只编 IDR 与 P 帧。 */
   if ((pCreateInfo->flags &
        (VK_VIDEO_SESSION_CREATE_ALLOW_ENCODE_QUANTIZATION_DELTA_MAP_BIT_KHR |
         VK_VIDEO_SESSION_CREATE_ALLOW_ENCODE_EMPHASIS_MAP_BIT_KHR)) != 0u) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_FLAGS)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=flags value=0x%x mask=0x%x); the quantization map and "
                   "emphasis map are not supported",
                   (unsigned)pCreateInfo->flags,
                   (unsigned)(VK_VIDEO_SESSION_CREATE_ALLOW_ENCODE_QUANTIZATION_DELTA_MAP_BIT_KHR |
                              VK_VIDEO_SESSION_CREATE_ALLOW_ENCODE_EMPHASIS_MAP_BIT_KHR));
      }
      return VK_ERROR_FEATURE_NOT_PRESENT;
   }
   intra_refresh = (const VkVideoEncodeSessionIntraRefreshCreateInfoKHR *)
      panvk_video_enc_find_struct(
         pCreateInfo->pNext,
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_INTRA_REFRESH_CREATE_INFO_KHR);
   if (intra_refresh != NULL &&
       intra_refresh->intraRefreshMode !=
          VK_VIDEO_ENCODE_INTRA_REFRESH_MODE_NONE_KHR) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_INTRA_REFRESH)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=intraRefreshMode value=0x%x); intra refresh is not "
                   "supported",
                   (unsigned)intra_refresh->intraRefreshMode);
      }
      return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   /* 7. useMaxLevelIdc 为真时，应用声明的最高 level 不超过能力报的那一个。
    * INVALID 的取值大于一切有效 level，也走这一条。 */
   h264_create = (const VkVideoEncodeH264SessionCreateInfoKHR *)
      panvk_video_enc_find_struct(
         pCreateInfo->pNext,
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_CREATE_INFO_KHR);
   h265_create = (const VkVideoEncodeH265SessionCreateInfoKHR *)
      panvk_video_enc_find_struct(
         pCreateInfo->pNext,
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_CREATE_INFO_KHR);
   if (codec == PANVK_VIDEO_ENC_CODEC_H264 && h264_create != NULL &&
       h264_create->useMaxLevelIdc &&
       (int32_t)h264_create->maxLevelIdc > (int32_t)caps.max_level_idc) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_LEVEL_H264)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=maxLevelIdc value=%d capability=%d codec=H264)",
                   (int)h264_create->maxLevelIdc, (int)caps.max_level_idc);
      }
      return VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR;
   }
   if (codec == PANVK_VIDEO_ENC_CODEC_H265 && h265_create != NULL &&
       h265_create->useMaxLevelIdc &&
       (int32_t)h265_create->maxLevelIdc > (int32_t)caps.max_level_idc) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_LEVEL_H265)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=maxLevelIdc value=%d capability=%d codec=H265)",
                   (int)h265_create->maxLevelIdc, (int)caps.max_level_idc);
      }
      return VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR;
   }

   *out_codec = codec;
   return VK_SUCCESS;
}

VkResult
panvk_video_enc_session_create(struct panvk_device *device,
                               const VkVideoSessionCreateInfoKHR *pCreateInfo,
                               const VkAllocationCallbacks *pAllocator,
                               VkVideoSessionKHR *pVideoSession)
{
   enum panvk_video_enc_codec codec;
   struct panvk_video_enc_session *enc;
   struct panvk_video_session *session;
   VkResult result;
   size_t total;

   /* 入参的空指针由编解码共用的入口核过。 */
   if (pVideoSession == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;

   result = enc_create_check(pCreateInfo, &codec);
   if (result != VK_SUCCESS)
      return result;

   /* 会话对象只分配自身：编码会话没有解码的公共层对象与紧凑面表。 */
   total = (sizeof(struct panvk_video_session) + 7u) & ~(size_t)7u;
   session = vk_zalloc2(&device->vk.alloc, pAllocator, total, 8,
                        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (session == NULL)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   result = vk_video_session_init(&device->vk, &session->vk, pCreateInfo);
   if (result != VK_SUCCESS) {
      vk_free2(&device->vk.alloc, pAllocator, session);
      return result;
   }

   /* 解码的执行用的字段按"没有"填：编码会话不走解码的执行，这些字段不被读。 */
   session->codec = PANVK_VIDEO_CODEC_COUNT;
   session->width = pCreateInfo->maxCodedExtent.width;
   session->height = pCreateInfo->maxCodedExtent.height;
   session->output_dxgi = 0u;
   session->device = device;
   session->video = device->video;
   /* 编码的作业在影子主上下文上执行，与解码的 node_home 相同；作业在哪个角色上
    * 提交由编码执行一段按它取。 */
   session->node_home = (void *)(uintptr_t)PANVK_VIDEO_ROLE_SHADOW_MAIN;
   session->node_job = session->node_home;
   session->dec = NULL;
   session->compact = NULL;
   simple_mtx_init(&session->lock, mtx_plain);
   session->queue = NULL;
   session->initialized = false;
   session->bad = false;

   enc = vk_zalloc2(&device->vk.alloc, pAllocator,
                    sizeof(struct panvk_video_enc_session), 8,
                    VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (enc == NULL) {
      simple_mtx_destroy(&session->lock);
      vk_video_session_finish(&session->vk);
      vk_free2(&device->vk.alloc, pAllocator, session);
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   enc->codec = (uint32_t)codec;
   enc->dpb_slots = pCreateInfo->maxDpbSlots;
   simple_mtx_init(&enc->lock, mtx_plain);
   enc->initialized = false;
   enc_rc_default(&enc->rc);

   /* 按编码格式装两个函数指针：一帧的换算进录制一侧的表（vkCmdEncodeVideoKHR 在录制
    * 时调它），参考核对、写表、结果判定与参考状态推进进本会话的 ops（工作线程调）。
    * H.264 与 H.265 都已接进来；两种格式以外的会话（AV1 编码）过不了
    * profile 的受理，走不到这里。 */
   if (codec == PANVK_VIDEO_ENC_CODEC_H264) {
      panvk_video_enc_cmd_set_translate((uint32_t)codec,
                                        panvk_video_enc_h264_translate);
      enc->ops = &panvk_video_enc_h264_ops;
   } else if (codec == PANVK_VIDEO_ENC_CODEC_H265) {
      panvk_video_enc_cmd_set_translate((uint32_t)codec,
                                        panvk_video_enc_h265_translate);
      enc->ops = &panvk_video_enc_h265_ops;
   }

   session->enc = enc;

   *pVideoSession = vk_video_session_to_handle(&session->vk);
   return VK_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* 拆会话                                                              */
/* ------------------------------------------------------------------ */

void
panvk_video_enc_session_finish(struct panvk_video_session *session,
                               const VkAllocationCallbacks *pAllocator)
{
   struct panvk_video_enc_session *enc = enc_of(session);
   struct panvk_device *device = session->device;

   if (enc == NULL)
      return;

   /* 持编码锁 → 放码率状态与参考状态。会话内存由应用释放：这里只丢掉记下的引用，
    * 不解映射（解映射由 vkFreeMemory 一侧的内存对象负责）。 */
   simple_mtx_lock(&enc->lock);
   enc_rc_default(&enc->rc);
   memset(&enc->refs, 0, sizeof(enc->refs));
   memset(&enc->intra, 0, sizeof(enc->intra));
   enc->initialized = false;
   simple_mtx_unlock(&enc->lock);
   simple_mtx_destroy(&enc->lock);

   session->enc = NULL;
   vk_free2(&device->vk.alloc, pAllocator, enc);
}

/* ------------------------------------------------------------------ */
/* 会话内存                                                            */
/* ------------------------------------------------------------------ */

VkResult
panvk_video_enc_session_memory_requirements(
   struct panvk_video_session *session, uint32_t *pMemoryRequirementsCount,
   VkVideoSessionMemoryRequirementsKHR *pMemoryRequirements)
{
   struct panvk_video_enc_session *enc = enc_of(session);
   const uint32_t needed = enc != NULL && enc->dpb_slots == 0u ? 1u : 0u;
   uint32_t capacity;
   uint32_t written = 0u;

   /* 空指针由编解码共用的入口核过。 */
   if (pMemoryRequirementsCount == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;

   if (pMemoryRequirements == NULL) {
      *pMemoryRequirementsCount = needed;
      return VK_SUCCESS;
   }

   capacity = *pMemoryRequirementsCount;
   if (capacity > 0u && needed > 0u) {
      uint64_t size = 0u;

      /* 一项：索引 0，容量是 maxCodedExtent 的一份重建帧。内存类型报全部位：本驱动
       * 不按内存位置收窄，应用按设备的内存属性挑类型（VUID-vkBindVideoSessionMemoryKHR-
       * pBindSessionMemoryInfos-07198）。 */
      if (enc_intra_bytes(enc->codec, session->width, session->height, &size) !=
          VK_SUCCESS) {
         if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_LAYOUT)) {
            mesa_logw("panvk: vkGetVideoSessionMemoryRequirements: refused "
                      "(object=video session %p field=maxCodedExtent value=%ux%u "
                      "codec=%u); the reconstruction layout does not take this "
                      "extent", (void *)session, session->width, session->height,
                      enc->codec);
         }
         *pMemoryRequirementsCount = 0u;
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      pMemoryRequirements[0].memoryBindIndex = 0u;
      pMemoryRequirements[0].memoryRequirements.size = size;
      pMemoryRequirements[0].memoryRequirements.alignment =
         PANVK_VIDEO_ENC_INTRA_ALIGN;
      pMemoryRequirements[0].memoryRequirements.memoryTypeBits = ~0u;
      written = 1u;
   }
   *pMemoryRequirementsCount = written;
   return written < needed ? VK_INCOMPLETE : VK_SUCCESS;
}

VkResult
panvk_video_enc_session_bind_memory(
   struct panvk_video_session *session, uint32_t bindSessionMemoryInfoCount,
   const VkBindVideoSessionMemoryInfoKHR *pBindSessionMemoryInfos)
{
   struct panvk_video_enc_session *enc = enc_of(session);

   if (bindSessionMemoryInfoCount == 0u)
      return VK_SUCCESS;

   /* 个数非 0 而数组为空：vk.xml 把数组声明为 len=bindSessionMemoryInfoCount，应用
    * 违反了这一约束。记一行原因后忽略全部绑定（理由见文件头）。 */
   if (pBindSessionMemoryInfos == NULL) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_BIND_ARRAY)) {
         mesa_logw("panvk: vkBindVideoSessionMemory: ignored the bindings "
                   "(object=video session %p field=memoryBindings value=NULL "
                   "count=%u); the count is non-zero but the array is NULL",
                   (void *)session, bindSessionMemoryInfoCount);
      }
      return VK_SUCCESS;
   }
   /* 编解码共用的入口只在 session->enc 非空时转到这里；没有编码状态说明对象已被
    * 破坏，没有可记的去处，忽略这项绑定。 */
   if (enc == NULL)
      return VK_SUCCESS;

   /* 有 DPB 槽的会话不报内存绑定：块由驱动自己的图像管理，应用不需要绑。 */
   if (enc->dpb_slots != 0u) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_BIND_NONE)) {
         mesa_logw("panvk: vkBindVideoSessionMemory: ignored the bindings "
                   "(object=video session %p field=memoryBindings count=%u "
                   "maxDpbSlots=%u); the session reports no memory binding and "
                   "the driver allocates its own blocks",
                   (void *)session, bindSessionMemoryInfoCount, enc->dpb_slots);
      }
      return VK_SUCCESS;
   }
   /* 报出 1 项时应用的绑定个数只能是 1。 */
   if (bindSessionMemoryInfoCount != 1u) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_BIND_COUNT)) {
         mesa_logw("panvk: vkBindVideoSessionMemory: ignored the bindings "
                   "(object=video session %p field=memoryBindings count=%u "
                   "expected=1); the session reports one memory binding",
                   (void *)session, bindSessionMemoryInfoCount);
      }
      return VK_SUCCESS;
   }
   if (pBindSessionMemoryInfos[0].memoryBindIndex != 0u) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_BIND_INDEX)) {
         mesa_logw("panvk: vkBindVideoSessionMemory: ignored the binding "
                   "(object=video session %p field=memoryBindIndex value=%u "
                   "expected=0); the session reports one binding at index 0",
                   (void *)session,
                   pBindSessionMemoryInfos[0].memoryBindIndex);
      }
      return VK_SUCCESS;
   }
   if (pBindSessionMemoryInfos[0].memory == VK_NULL_HANDLE) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_BIND_MEMORY)) {
         mesa_logw("panvk: vkBindVideoSessionMemory: ignored the binding "
                   "(object=video session %p field=memory value=NULL); the "
                   "memory handle is required", (void *)session);
      }
      return VK_SUCCESS;
   }
   if (enc->intra.bound) {
      if (enc_reason_first(PANVK_VIDEO_ENC_SESSION_REASON_BIND_REBIND)) {
         mesa_logw("panvk: vkBindVideoSessionMemory: ignored the binding "
                   "(object=video session %p field=memoryBindings index=0); the "
                   "binding is already backed by a memory object",
                   (void *)session);
      }
      return VK_SUCCESS;
   }

   enc->intra.memory = pBindSessionMemoryInfos[0].memory;
   enc->intra.offset = pBindSessionMemoryInfos[0].memoryOffset;
   enc->intra.size = pBindSessionMemoryInfos[0].memorySize;
   enc->intra.bound = true;
   return VK_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* 编码执行各段取用的状态                                               */
/* ------------------------------------------------------------------ */

uint32_t
panvk_video_enc_session_codec(const struct panvk_video_session *session)
{
   const struct panvk_video_enc_session *enc = session->enc;

   return enc != NULL ? enc->codec : (uint32_t)PANVK_VIDEO_ENC_CODEC_H264;
}

struct panvk_video_enc_rc_state *
panvk_video_enc_session_rc(struct panvk_video_session *session)
{
   struct panvk_video_enc_session *enc = enc_of(session);

   return enc != NULL ? &enc->rc : NULL;
}

struct panvk_video_enc_ref_state *
panvk_video_enc_session_refs(struct panvk_video_session *session)
{
   struct panvk_video_enc_session *enc = enc_of(session);

   return enc != NULL ? &enc->refs : NULL;
}

bool
panvk_video_enc_session_initialized(const struct panvk_video_session *session)
{
   const struct panvk_video_enc_session *enc = session->enc;

   return enc != NULL && enc->initialized;
}

void
panvk_video_enc_session_reset(struct panvk_video_session *session)
{
   struct panvk_video_enc_session *enc = enc_of(session);

   if (enc == NULL)
      return;
   enc_rc_default(&enc->rc);
   memset(&enc->refs, 0, sizeof(enc->refs));
   enc->initialized = true;
}

bool
panvk_video_enc_session_intra_memory(const struct panvk_video_session *session,
                                     VkDeviceMemory *out_memory,
                                     uint64_t *out_offset, uint64_t *out_size)
{
   const struct panvk_video_enc_session *enc = session->enc;

   if (enc == NULL || !enc->intra.bound)
      return false;
   if (out_memory != NULL)
      *out_memory = enc->intra.memory;
   if (out_offset != NULL)
      *out_offset = enc->intra.offset;
   if (out_size != NULL)
      *out_size = enc->intra.size;
   return true;
}

void
panvk_video_enc_session_lock(struct panvk_video_session *session)
{
   struct panvk_video_enc_session *enc = enc_of(session);

   if (enc != NULL)
      simple_mtx_lock(&enc->lock);
}

void
panvk_video_enc_session_unlock(struct panvk_video_session *session)
{
   struct panvk_video_enc_session *enc = enc_of(session);

   if (enc != NULL)
      simple_mtx_unlock(&enc->lock);
}
