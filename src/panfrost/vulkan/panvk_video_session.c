/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

/*
 * panvk_video_session.c --
 *     Vulkan 视频解码会话：建与拆、会话参数、内存绑定，以及公共层接点表里落到
 *     PanVK 一侧的几项（块、CPU 等影子上下文的作业栅栏、写表提交）。
 *
 *     会话对象以 struct vk_video_session 为首成员（vk_video_session_init /
 *     _finish），后面接编码格式号、公共层对象的存放区与 10 位紧凑参考面表；结构
 *     与理由写在 panvk_video.h。
 *
 *     建会话在应用线程上做完公共层的建块（VideoCoreDecBuild，经
 *     panvk_video_dec.h 的入口）：块分配与 32 位映射不需要视频队列，因此没有视频
 *     队列的设备（应用启用了扩展但没建视频队列）照样能建会话，执行不会发生。
 *     建块失败按 VK_ERROR_OUT_OF_DEVICE_MEMORY 返回。
 *
 *     拆会话：应用保证没有在途使用；持会话锁 → VideoCoreDecDestroy（它 CPU 等作业
 *     槽环里最后一个作业，等待在应用线程上直接读影子上下文的栅栏，不经工作线程）
 *     → 放紧凑面 → vk_video_session_finish。
 *
 *     会话内存报 0 个绑定；绑定个数
 *     非 0 时写一行原因并忽略。会话参数走运行时的公共实现。
 *
 *     四个会话入口（建、取内存需求、绑内存、拆）按 profile 的操作类型分成编码与解码
 *     两支：编码的三种操作交给 panvk_video_enc_session.c（编码状态挂在会话对象的
 *     enc 之后），解码的六种操作走本文件。编码会话的会话内存按 maxDpbSlots 报一项或
 *     0 项，解码会话照旧报 0 项。
 *
 *     本文件是 Windows 档的 .c：它包含 kmod 的视频头与 vk_wddm 的同步，只有这一档
 *     有契约头的包含路径（见 panvk_video.h 的实现段）。
 */

/* 本文件要看 panvk_video.h 的会话定义与 panvk_video_queue.h / panvk_video_gpu.h 的
 * 实现段，在包含任何头之前打开实现段的开关。 */
#define PANVK_VIDEO_DEVICE_IMPL 1

/* vk_wddm_sync.h 与 kmod 的视频头会带进 windows.h / d3dkmthk.h，两个宏必须先于任何
 * 可能引入它们的头（照 csf/panvk_vX_gpu_queue.c 与 panvk_video_queue.c 的文件头）。 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef NOMINMAX
#define NOMINMAX 1
#endif

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "vk_alloc.h"
#include "vk_common_entrypoints.h"
#include "vk_device.h"
#include "vk_log.h"
#include "vk_object.h"
#include "vk_queue.h"
#include "vk_video.h"

#include "util/list.h"
#include "util/log.h"
#include "util/macros.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"

#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_video.h"
#include "panvk_video_dec.h"
#include "panvk_video_enc.h"
#include "panvk_video_gpu.h"
#include "panvk_video_queue.h"
#include "panvk_video_rules.h"

/* 会话对象里跟在对象之后的各段按 8 字节对齐（公共层对象只含指针与 64 位量）。 */
static size_t
session_align(size_t bytes)
{
   return (bytes + 7u) & ~(size_t)7u;
}

/* 拒绝与失败的原因。同一原因只在进程里写第一次全文，此后只计数：应用反复建同一
 * 种不合格的会话时日志不被重复行占满。 */
enum panvk_video_session_reason {
   PANVK_VIDEO_SESSION_REASON_PROFILE = 0,
   PANVK_VIDEO_SESSION_REASON_STD_VERSION,
   PANVK_VIDEO_SESSION_REASON_EXTENT,
   PANVK_VIDEO_SESSION_REASON_DPB_SLOTS,
   PANVK_VIDEO_SESSION_REASON_ACTIVE_REFS,
   PANVK_VIDEO_SESSION_REASON_PICTURE_FORMAT,
   PANVK_VIDEO_SESSION_REASON_REF_FORMAT,
   PANVK_VIDEO_SESSION_REASON_QUEUE,
   PANVK_VIDEO_SESSION_REASON_SUBMIT,
   PANVK_VIDEO_SESSION_REASON_BIND,
   PANVK_VIDEO_SESSION_REASON_COUNT,
};

static uint32_t session_reason_count[PANVK_VIDEO_SESSION_REASON_COUNT];

static bool
session_reason_first(enum panvk_video_session_reason reason)
{
   return p_atomic_inc_return(&session_reason_count[reason]) == 1;
}

/* 主机单测换上的接点表（NULL = 生产的一份）。只在建会话时读一次。 */
static const struct panvk_video_dec_host *session_test_host;

void
panvk_video_session_test_host(const struct panvk_video_dec_host *host)
{
   session_test_host = host;
}

/* 单测的最小逻辑设备：实例与物理设备只为 vk_error 打日志时的对象链存在，不含
 * 任何 kmod 设备、队列族实例或视频对象。同一时刻只有一个。 */
struct panvk_video_session_test_env {
   struct vk_instance instance;
   struct vk_physical_device physical;
   struct panvk_device device;
};

static struct panvk_video_session_test_env *session_test_env;

VkDevice
panvk_video_session_test_device_create(void)
{
   struct panvk_video_session_test_env *env;

   if (session_test_env != NULL)
      return VK_NULL_HANDLE;
   env = (struct panvk_video_session_test_env *)calloc(1, sizeof(*env));
   if (env == NULL)
      return VK_NULL_HANDLE;

   vk_object_base_instance_init(&env->instance, &env->instance.base,
                                VK_OBJECT_TYPE_INSTANCE);
   env->instance.base.client_visible = true;
   env->instance.alloc = *vk_default_allocator();
   list_inithead(&env->instance.debug_report.callbacks);
   list_inithead(&env->instance.debug_utils.instance_callbacks);

   vk_object_base_instance_init(&env->instance, &env->physical.base,
                                VK_OBJECT_TYPE_PHYSICAL_DEVICE);
   env->physical.instance = &env->instance;

   vk_object_base_init(&env->device.vk, &env->device.vk.base,
                       VK_OBJECT_TYPE_DEVICE);
   env->device.vk.alloc = *vk_default_allocator();
   env->device.vk.physical = &env->physical;
   env->device.video = NULL;

   session_test_env = env;
   return panvk_device_to_handle(&env->device);
}

void
panvk_video_session_test_device_set_lost(VkDevice _device)
{
   struct panvk_device *device = panvk_device_from_handle(_device);

   p_atomic_set(&device->vk._lost.lost, 1);
}

void
panvk_video_session_test_device_destroy(VkDevice _device)
{
   struct panvk_device *device = panvk_device_from_handle(_device);
   struct panvk_video_session_test_env *env = session_test_env;

   if (env == NULL || device != &env->device)
      return;
   vk_object_base_finish(&device->vk.base);
   vk_object_base_finish(&env->physical.base);
   vk_object_base_finish(&env->instance.base);
   free(env);
   session_test_env = NULL;
}

/* ------------------------------------------------------------------ */
/* 接点表里落到 PanVK 一侧的几项                                       */
/* ------------------------------------------------------------------ */

/* 建一块内部块：公共层要的分配句柄、字节数与 32 位地址由它写出。没有视频
 * 对象的设备上无法创建（那类设备不会走到这里，原因已由公共层写出）。 */
static void *
session_block_alloc(void *ctx, uint64_t bytes, uint32_t *out_alloc,
                    uint64_t *out_size, uint64_t *out_va)
{
   struct panvk_video_session *session = (struct panvk_video_session *)ctx;
   struct panvk_video_gpu_block *block = NULL;

   if (session == NULL || session->video == NULL || out_alloc == NULL ||
       out_size == NULL || out_va == NULL)
      return NULL;
   if (panvk_video_gpu_block_create(session->video->device, bytes, &block,
                                    out_alloc, out_size, out_va) != 0)
      return NULL;
   return block;
}

/* 放一块。keep_va 为真时只摘本层的记录、整块留着（32 位地址可能还有在途作业在
 * 访问）。 */
static void
session_block_release(void *ctx, void *res, int keep_va)
{
   struct panvk_video_session *session = (struct panvk_video_session *)ctx;
   struct panvk_video_gpu_block *block = (struct panvk_video_gpu_block *)res;

   if (session == NULL || session->video == NULL || block == NULL)
      return;
   panvk_video_gpu_block_destroy(session->video->device, &block, keep_va != 0);
}

/* 块的常驻 CPU 映射；解映射不做事（映射常驻到拆块）。 */
static void *
session_block_cpu(void *ctx, const void *res, uint64_t bytes,
                  void **out_transfer)
{
   (void)ctx;
   (void)bytes;
   if (out_transfer != NULL)
      *out_transfer = (void *)res;
   if (res == NULL)
      return NULL;
   return panvk_video_gpu_block_cpu(
      (const struct panvk_video_gpu_block *)res);
}

/* CPU 等角色 node 的影子上下文作业栅栏到 point。设备丢失回 -ENODEV 并置队列丢失；
 * 没有绑定的队列（会话还没执行过）回 -1，绝不无限等。等待走队列的
 * panvk_video_queue_wait_fence：等满 PANVK_VIDEO_WAIT_LIMIT_MS 仍未到点回 -ETIMEDOUT
 * （原因行由它写出、队列已置丢失），这里不再等第二次；其它失败回 -1。 */
static int
session_fence_wait(void *ctx, void *node, uint64_t point, const char *where)
{
   struct panvk_video_session *session = (struct panvk_video_session *)ctx;
   const struct panvk_video_ctx_slot *slot;
   uint32_t role = (uint32_t)(uintptr_t)node;
   int ret;

   if (session == NULL)
      return -1;
   if (point == 0u)
      return 0;
   if (session->device != NULL &&
       vk_device_is_lost_no_report(&session->device->vk))
      return -ENODEV;
   if (session->queue == NULL) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_QUEUE)) {
         mesa_logw("panvk: video session %p: cannot wait role %u to fence %" PRIu64
                   ": the session is not bound to a video queue",
                   (void *)session, role, point);
      }
      return -1;
   }
   if (role >= (uint32_t)PANVK_VIDEO_ROLE_COUNT) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_QUEUE)) {
         mesa_logw("panvk: video session %p: cannot wait role %u to fence %" PRIu64
                   ": the role index is out of range (0..%u)",
                   (void *)session, role, point,
                   (uint32_t)PANVK_VIDEO_ROLE_COUNT - 1u);
      }
      return -1;
   }
   slot = &session->queue->ctxs.slot[role];
   /* 角色不在计划里（VDPU981 没有节点）时没有作业可等 */
   if (!slot->created)
      return 0;
   ret = panvk_video_queue_wait_fence(
      session->queue, &slot->ctx.fence, point,
      where != NULL ? where : "video session");
   if (ret == 0)
      return 0;
   if (ret == -ENODEV) {
      vk_queue_set_lost(&session->queue->vk,
                        "video session %p: waiting role %u to fence %" PRIu64
                        " lost the device",
                        (void *)session, role, point);
      return -ENODEV;
   }
   return ret == -ETIMEDOUT ? -ETIMEDOUT : -1;
}

/* 写表提交：工作线程在自己的任务里调。table 是 RKG_VID_SUB_PRIV 的指针（本头按
 * void * 传）。 */
static int
session_submit(void *ctx, const void *table, uint32_t *log_mask,
               uint32_t log_bit, uint32_t frame, uint32_t slot,
               const char *tag, uint64_t *out_fence)
{
   struct panvk_video_session *session = (struct panvk_video_session *)ctx;
   uint32_t role;

   (void)log_mask;
   (void)log_bit;
   if (out_fence != NULL)
      *out_fence = 0;
   if (session == NULL || session->queue == NULL) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_SUBMIT)) {
         mesa_logw("panvk: video session %p: cannot submit (field=queue "
                   "value=NULL frame=%u slot=%u); the session is not bound to "
                   "a video queue", (void *)session, frame, slot);
      }
      return -1;
   }
   role = (uint32_t)(uintptr_t)session->node_job;
   return panvk_video_worker_submit(
      session->queue, (enum panvk_video_role)role,
      (const RKG_VID_SUB_PRIV *)table, frame, slot, tag != NULL ? tag : "",
      out_fence);
}

/* ------------------------------------------------------------------ */
/* 会话参数                                                            */
/* ------------------------------------------------------------------ */

/* 会话参数走运行时的公共实现：参数集的深拷贝、maintenance2 的内联参数与取用都在
 * src/vulkan/runtime/vk_video.c。编码的三种操作按改成"先调
 * 运行时，再按操作类型调覆盖"：建立与更新交给 panvk_video_enc_params.c（外层结构带
 * 各参数集编号的"改过"位图，取回也由它写），解码的参数对象只调运行时。拆对象的
 * 次序与放法两份相同（外层结构与内层结构同址），不分岔。 */
VKAPI_ATTR VkResult VKAPI_CALL
panvk_CreateVideoSessionParametersKHR(
   VkDevice _device, const VkVideoSessionParametersCreateInfoKHR *pCreateInfo,
   const VkAllocationCallbacks *pAllocator,
   VkVideoSessionParametersKHR *pVideoSessionParameters)
{
   VK_FROM_HANDLE(vk_video_session, vk_session, pCreateInfo->videoSession);
   VK_FROM_HANDLE(panvk_device, device, _device);

   if (vk_session != NULL && panvk_video_enc_is_encode_op(vk_session->op))
      return panvk_video_enc_params_create(device, pCreateInfo, pAllocator,
                                           pVideoSessionParameters);

   return vk_common_CreateVideoSessionParametersKHR(
      _device, pCreateInfo, pAllocator, pVideoSessionParameters);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_UpdateVideoSessionParametersKHR(
   VkDevice _device,
   VkVideoSessionParametersKHR videoSessionParameters,
   const VkVideoSessionParametersUpdateInfoKHR *pUpdateInfo)
{
   VK_FROM_HANDLE(vk_video_session_parameters, params, videoSessionParameters);

   if (params != NULL && panvk_video_enc_is_encode_op(params->op))
      return panvk_video_enc_params_update(params, pUpdateInfo);

   return vk_common_UpdateVideoSessionParametersKHR(
      _device, videoSessionParameters, pUpdateInfo);
}

VKAPI_ATTR void VKAPI_CALL
panvk_DestroyVideoSessionParametersKHR(
   VkDevice _device,
   VkVideoSessionParametersKHR videoSessionParameters,
   const VkAllocationCallbacks *pAllocator)
{
   vk_common_DestroyVideoSessionParametersKHR(_device, videoSessionParameters,
                                               pAllocator);
}

/* ------------------------------------------------------------------ */
/* 会话内存                                                            */
/* ------------------------------------------------------------------ */

/* 报 0 个绑定：块由驱动自己分配。编码会话按自己的
 * maxDpbSlots 报一项或 0 项，走编码一侧的函数。 */
VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetVideoSessionMemoryRequirementsKHR(
   VkDevice _device, VkVideoSessionKHR videoSession,
   uint32_t *pMemoryRequirementsCount,
   VkVideoSessionMemoryRequirementsKHR *pMemoryRequirements)
{
   struct vk_video_session *vk_session;
   /* 首成员是 struct vk_video_session，直接转回本模块的对象 */
   struct panvk_video_session *session;

   (void)_device;
   if (pMemoryRequirementsCount == NULL) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_BIND)) {
         mesa_logw("panvk: vkGetVideoSessionMemoryRequirements: refused "
                   "(object=video session field=pMemoryRequirementsCount "
                   "value=NULL)");
      }
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   if (videoSession != VK_NULL_HANDLE) {
      vk_session = vk_video_session_from_handle(videoSession);
      session = (struct panvk_video_session *)vk_session;
      if (session->enc != NULL) {
         return panvk_video_enc_session_memory_requirements(
            session, pMemoryRequirementsCount, pMemoryRequirements);
      }
   }
   *pMemoryRequirementsCount = 0u;
   return VK_SUCCESS;
}

/* 0 个绑定的会话：个数为 0 时成功；非 0 写一行原因并忽略（块已由驱动分配）。
 * 编码会话的绑定走编码一侧的函数。 */
VKAPI_ATTR VkResult VKAPI_CALL
panvk_BindVideoSessionMemoryKHR(
   VkDevice _device, VkVideoSessionKHR videoSession,
   uint32_t bindSessionMemoryInfoCount,
   const VkBindVideoSessionMemoryInfoKHR *pBindSessionMemoryInfos)
{
   struct vk_video_session *vk_session;
   /* 首成员是 struct vk_video_session，直接转回本模块的对象 */
   struct panvk_video_session *session;

   (void)_device;
   if (videoSession != VK_NULL_HANDLE) {
      vk_session = vk_video_session_from_handle(videoSession);
      session = (struct panvk_video_session *)vk_session;
      if (session->enc != NULL) {
         return panvk_video_enc_session_bind_memory(
            session, bindSessionMemoryInfoCount, pBindSessionMemoryInfos);
      }
   }
   if (bindSessionMemoryInfoCount != 0u &&
       session_reason_first(PANVK_VIDEO_SESSION_REASON_BIND)) {
      mesa_logw("panvk: vkBindVideoSessionMemory: ignored a binding "
                "(object=video session field=memoryBindings value=%u); the "
                "session reports no memory bindings and the driver allocates "
                "its own blocks", bindSessionMemoryInfoCount);
   }
   return VK_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* 建会话                                                              */
/* ------------------------------------------------------------------ */

/* 生产用的接点表：函数指针只填一次，ctx 在建每个会话时换成该会话。 */
static const struct panvk_video_dec_host session_host_template = {
   .ctx = NULL,
   .block_alloc = session_block_alloc,
   .block_release = session_block_release,
   .block_cpu = session_block_cpu,
   .fence_wait = session_fence_wait,
   .submit = session_submit,
};

static const struct panvk_video_dec_names session_names = {
   .create = "vkCreateVideoSession",
   .destroy = "vkDestroyVideoSession",
   .end = "vkCmdDecodeVideo",
   .object = "video session",
};

VKAPI_ATTR VkResult VKAPI_CALL
panvk_CreateVideoSessionKHR(VkDevice _device,
                            const VkVideoSessionCreateInfoKHR *pCreateInfo,
                            const VkAllocationCallbacks *pAllocator,
                            VkVideoSessionKHR *pVideoSession)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   struct panvk_video_session *session;
   struct panvk_video_dec_host host;
   VkVideoCapabilitiesKHR caps;
   enum panvk_video_codec codec;
   const VkVideoProfileInfoKHR *profile;
   const char *why = NULL;
   VkResult result;
   size_t dec_bytes;
   size_t base;
   size_t total;

   if (pCreateInfo == NULL || pVideoSession == NULL ||
       pCreateInfo->pVideoProfile == NULL) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_PROFILE)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=createInfo value=NULL)");
      }
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   profile = pCreateInfo->pVideoProfile;

   /* 编码的三种操作交给编码的一支：分派只看 videoCodecOperation，不另判编码就绪位
    * （PANVK_VIDEO_CODECS_ENC_READY）。那里的 profile 规则只收 H.264 与 H.265 编码，
    * 其余编码操作回 VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR。就绪位全 0
    * 时物理设备不报编码扩展与编码队列族，应用拿不到 VK_KHR_video_encode_*，正常路径
    * 走不到这里；应用未报扩展仍按编码操作调用属未定义用法，驱动按这一支受理。不加
    * 就绪位判据，主机单测才能在就绪位为 0 的假设备上直接建编码会话。编码会话不带
    * 解码的公共层对象与紧凑面表，编码状态挂在会话对象的 enc 之后。 */
   if (panvk_video_enc_is_encode_op(profile->videoCodecOperation)) {
      return panvk_video_enc_session_create(device, pCreateInfo, pAllocator,
                                            pVideoSession);
   }

   /* profile 受理：操作、运行时对组合的约束、编码专用参数与格式参数（软件能
    * 受理的四种格式在 panvk_video_rules.h）。就绪位不在这里判：会话的块在应用
    * 线程上建，位为 0 时应用取不到扩展、走不到这里。 */
   result = panvk_video_profile_check(profile, &codec, &why);
   if (result != VK_SUCCESS) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_PROFILE)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=video profile codecOperation=0x%x reason=%s "
                   "result=0x%x)",
                   (unsigned)profile->videoCodecOperation,
                   why != NULL ? why : "unknown", (unsigned)result);
      }
      return result;
   }

   /* 能力：尺寸界、DPB 槽与活动参考数、两个图像格式与标头版本都取本硬件按 profile
    * 报的那一份（物理设备同一函数）。 */
   memset(&caps, 0, sizeof caps);
   caps.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
   caps.pNext = NULL;
   result = panvk_video_fill_capabilities(profile, &caps);
   if (result != VK_SUCCESS) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_PROFILE)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=capabilities result=0x%x)", (unsigned)result);
      }
      return result;
   }

   /* 标头版本：名字与版本都要相符（规范 videocoding.adoc 的 vkCreateVideoSession
    * 一段），不符回 VK_ERROR_VIDEO_STD_VERSION_NOT_SUPPORTED_KHR。 */
   if (pCreateInfo->pStdHeaderVersion == NULL ||
       strcmp(pCreateInfo->pStdHeaderVersion->extensionName,
              caps.stdHeaderVersion.extensionName) != 0 ||
       pCreateInfo->pStdHeaderVersion->specVersion !=
          caps.stdHeaderVersion.specVersion) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_STD_VERSION)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=stdHeaderVersion name=%s version=%u; the profile "
                   "takes %s version %u)",
                   pCreateInfo->pStdHeaderVersion != NULL
                      ? pCreateInfo->pStdHeaderVersion->extensionName
                      : "(null)",
                   pCreateInfo->pStdHeaderVersion != NULL
                      ? (unsigned)pCreateInfo->pStdHeaderVersion->specVersion
                      : 0u,
                   caps.stdHeaderVersion.extensionName,
                   (unsigned)caps.stdHeaderVersion.specVersion);
      }
      return VK_ERROR_VIDEO_STD_VERSION_NOT_SUPPORTED_KHR;
   }

   /* 编码尺寸：在两份界之间且公共层的布局函数收（H.264 还要求偶数）。4:2:0 的
    * 两种图像格式要求宽高为偶数，其它格式另判一次。 */
   if (pCreateInfo->maxCodedExtent.width < caps.minCodedExtent.width ||
       pCreateInfo->maxCodedExtent.height < caps.minCodedExtent.height ||
       pCreateInfo->maxCodedExtent.width > caps.maxCodedExtent.width ||
       pCreateInfo->maxCodedExtent.height > caps.maxCodedExtent.height ||
       !panvk_video_decoder_size_supported(codec, pCreateInfo->maxCodedExtent.width,
                                           pCreateInfo->maxCodedExtent.height)) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_EXTENT)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=maxCodedExtent value=%ux%u capability=%ux%u codec=%u)",
                   pCreateInfo->maxCodedExtent.width,
                   pCreateInfo->maxCodedExtent.height,
                   caps.maxCodedExtent.width, caps.maxCodedExtent.height,
                   (unsigned)codec);
      }
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   if ((pCreateInfo->maxCodedExtent.width & 1u) != 0u ||
       (pCreateInfo->maxCodedExtent.height & 1u) != 0u) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_EXTENT)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=maxCodedExtent value=%ux%u); the 4:2:0 video images "
                   "require even extents", pCreateInfo->maxCodedExtent.width,
                   pCreateInfo->maxCodedExtent.height);
      }
      return VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR;
   }

   /* 解码会话允许 maxDpbSlots 为 0：应用可以只用输出图像、不建 DPB（CTS 的
    * separated 组与 FFmpeg 的会话都这么建）。上限照旧。 */
   if (pCreateInfo->maxDpbSlots > caps.maxDpbSlots) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_DPB_SLOTS)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=maxDpbSlots value=%u capability=%u)",
                   pCreateInfo->maxDpbSlots, caps.maxDpbSlots);
      }
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   if (pCreateInfo->maxActiveReferencePictures >
       caps.maxActiveReferencePictures) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_ACTIVE_REFS)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=maxActiveReferencePictures value=%u capability=%u)",
                   pCreateInfo->maxActiveReferencePictures,
                   caps.maxActiveReferencePictures);
      }
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 两图像格式必须是本 profile 的能力格式（能力结构里没单列 pictureFormat 的两
    * 项；同一个函数按 profile 与位深给的就是它，见 panvk_video_rules.h 的
    * panvk_video_format_for_profile）。DPB 与输出相同。 */
   if (pCreateInfo->pictureFormat != panvk_video_format_for_profile(profile)) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_PICTURE_FORMAT)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=pictureFormat value=0x%x expected=0x%x)",
                   (unsigned)pCreateInfo->pictureFormat,
                   (unsigned)panvk_video_format_for_profile(profile));
      }
      return VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR;
   }
   if (pCreateInfo->referencePictureFormat !=
       panvk_video_format_for_profile(profile)) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_REF_FORMAT)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=referencePictureFormat value=0x%x expected=0x%x)",
                   (unsigned)pCreateInfo->referencePictureFormat,
                   (unsigned)panvk_video_format_for_profile(profile));
      }
      return VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR;
   }

   /* 没有视频对象（一个格式都没报出）的设备上块无法创建；单测换上假接点表时不判
    * （它不需要设备上的块）。 */
   if (device->video == NULL && session_test_host == NULL) {
      if (session_reason_first(PANVK_VIDEO_SESSION_REASON_QUEUE)) {
         mesa_logw("panvk: vkCreateVideoSession: refused (object=video session "
                   "field=device video value=NULL); this device reports no "
                   "video format");
      }
      return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   /* 一段分配：对象头 + 公共层对象的存放区 + 紧凑面表，8 字节对齐。 */
   dec_bytes = panvk_video_dec_object_size();
   base = session_align(sizeof(struct panvk_video_session));
   total = base + session_align(dec_bytes) +
           (size_t)PANVK_VIDEO_SURFACE_COUNT *
              sizeof(struct panvk_video_gpu_block *);
   session = vk_zalloc2(&device->vk.alloc, pAllocator, total, 8,
                        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (session == NULL)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   result = vk_video_session_init(&device->vk, &session->vk, pCreateInfo);
   if (result != VK_SUCCESS) {
      vk_free2(&device->vk.alloc, pAllocator, session);
      return result;
   }

   session->codec = codec;
   session->width = pCreateInfo->maxCodedExtent.width;
   session->height = pCreateInfo->maxCodedExtent.height;
   session->output_dxgi = profile->lumaBitDepth ==
                                 VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR
                             ? DXGIF_P010
                             : DXGIF_NV12;
   session->device = device;
   session->video = device->video;
   /* node_home 恒为 SHADOW_MAIN；AV1 的作业在 SHADOW_AUX，其余与主上下文相同。 */
   session->node_home =
      (void *)(uintptr_t)PANVK_VIDEO_ROLE_SHADOW_MAIN;
   session->node_job =
      codec == PANVK_VIDEO_CODEC_AV1_MAIN
         ? (void *)(uintptr_t)PANVK_VIDEO_ROLE_SHADOW_AUX
         : session->node_home;
   session->dec = (unsigned char *)session + base;
   session->compact = (struct panvk_video_gpu_block **)(
      (unsigned char *)session + base + session_align(dec_bytes));
   simple_mtx_init(&session->lock, mtx_plain);
   session->queue = NULL;
   session->initialized = false;
   session->bad = false;

   host = session_test_host != NULL ? *session_test_host
                                    : session_host_template;
   host.ctx = session;

   if (panvk_video_dec_object_create(
          session->dec, &host, session->node_home, session->node_job,
          (uint32_t)codec, session->width, session->height,
          session->output_dxgi, &session_names) != 0) {
      mesa_loge("panvk: vkCreateVideoSession: refused (object=video session "
                "%p field=video blocks value=failed codec=%u %ux%u; one of the "
                "decoder blocks was not created, returning "
                "VK_ERROR_OUT_OF_DEVICE_MEMORY)",
                (void *)session, (unsigned)codec, session->width,
                session->height);
      panvk_video_dec_object_destroy(session->dec);
      simple_mtx_destroy(&session->lock);
      vk_video_session_finish(&session->vk);
      vk_free2(&device->vk.alloc, pAllocator, session);
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }

   *pVideoSession = vk_video_session_to_handle(&session->vk);
   return VK_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* 拆会话                                                              */
/* ------------------------------------------------------------------ */

VKAPI_ATTR void VKAPI_CALL
panvk_DestroyVideoSessionKHR(VkDevice _device,
                             VkVideoSessionKHR videoSession,
                             const VkAllocationCallbacks *pAllocator)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   struct vk_video_session *vk_session;
   /* 首成员是 struct vk_video_session，直接转回本模块的对象 */
   struct panvk_video_session *session;
   uint32_t i;

   if (videoSession == VK_NULL_HANDLE)
      return;
   vk_session = vk_video_session_from_handle(videoSession);
   session = (struct panvk_video_session *)vk_session;

   /* 次序按持锁 → 放编码或解码的状态 → 运行时收尾。应用
    * 保证没有在途使用。
    *
    * 编码会话：持会话锁 → 持编码锁放码率与参考状态 → 放编码状态。会话内存由应用
    * 释放，本模块只丢掉记下的引用，不解映射。
    * 解码会话：持锁 → 公共层拆（CPU 等作业槽环最后一个作业）→ 放紧凑面。 */
   simple_mtx_lock(&session->lock);
   if (session->enc != NULL) {
      panvk_video_enc_session_finish(session, pAllocator);
   } else {
      panvk_video_dec_object_destroy(session->dec);
      session->dec = NULL;
      for (i = 0; i < PANVK_VIDEO_SURFACE_COUNT; i++) {
         if (session->compact != NULL && session->compact[i] != NULL &&
             session->video != NULL) {
            panvk_video_gpu_block_destroy(session->video->device,
                                          &session->compact[i], false);
         }
      }
      session->compact = NULL;
   }
   simple_mtx_unlock(&session->lock);
   simple_mtx_destroy(&session->lock);

   vk_video_session_finish(&session->vk);
   vk_free2(&device->vk.alloc, pAllocator, session);
}
