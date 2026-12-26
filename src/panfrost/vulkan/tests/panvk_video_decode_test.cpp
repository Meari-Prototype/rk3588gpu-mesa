/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 执行一帧的八步单测（panvk_video_decode.c 与 panvk_video_queue.c 的任务执行函数）。
 *
 * 设备用离线设备；队列对象按单测的写法就地建出（只有 video 与 vk.base.device 两项
 * 有用：执行一侧只看设备与"置队列丢失"）；会话的公共层接点表换成假表（块按请求的
 * 字节数常驻 CPU 映射、等待与提交不调内核），与 panvk_video_session 单测同一份做法；
 * 码流拷贝换成直接写本帧作业槽的码流块（真实提交由开发板判据覆盖）。
 * 图像、内存与布局走驱动自身的入口（panvk_CreateImage、panvk_BindImageMemory2、
 * panvk_video_image_fill_layout），内核的 32 位映射换成假入口（与
 * panvk_video_memory 单测同一份做法）。
 *
 * 用例：
 *   1. 三种 8 位格式的真实帧各解一帧（输入取 vcodec_*_vectors_data.h 的 DXVA 参数）：
 *      H.264 176×144（pcm 段第 0 帧，码流按 vcodec_h264_vectors_test.c 的同一做法
 *      由片表组装：真实长度、真实片偏移、起始码与 NAL 头 0x65）、HEVC Main 320×240
 *      与 VP9 profile 0 352×240（真实码流字节）。核对：记录的执行结局为 COMPLETE；
 *      输出目标的两个地址、行距与对齐高度与布局相符；H.264 表面号表写回当前
 *      帧的亮度地址。
 *   2. 录制时标为不合格的记录（走原样的 vkCmdDecodeVideoKHR：本测试没有换算函数）→
 *      ERROR，后面的合格帧仍然执行。
 *   3. 未初始化（BEGIN_CODING 与 DECODE 之间没有 RESET）→ ERROR，不提交。
 *   4. RESET 两次：第二次重建公共层对象（块全部放掉再建），两帧都 COMPLETE。
 *   5. RESET 失败：重建时块分配失败 → 会话标坏，后续帧 ERROR。
 *   6. 槽号越界（setup 槽号 17，H.264 的 maxDpbSlots 是 17）→ ERROR。
 *   7. 槽号重复（setup 与参考同号）→ ERROR。
 *   8. codedOffset 非 0 → ERROR。
 *   9. 参考行距不等于输出行距（参考图像 640×240）→ ERROR。
 *   10. 码流大于作业槽的码流块 → ERROR。
 *   11. 提交失败 → ERROR（会话不标坏，队列不丢失）。
 *   12. 设备丢失（假提交返回 -ENODEV）→ 队列置丢失，本段后面的解码记录不再执行
 *       （它的结局仍是 NONE）。
 *   13. 未指定的输入（没有 pSetupReferenceSlot、参考没有 pPictureResource、
 *       会话句柄为空）各走一遍：前两项仍然 COMPLETE（临时表面号与缺参考由公共层
 *       处理），空会话的帧 ERROR。
 *   14. 作业槽全忙时的 CPU 等待：等待成功的一帧照常提交（COMPLETE），等待失败
 *       的一帧不提交、记录 ERROR（选槽的 CPU 等待与它的返回值）。
 */
// 文档：VID-VKV-DEC

#define PANVK_VIDEO_DEVICE_IMPL 1

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_alloc.h"
#include "vk_command_buffer.h"
#include "vk_command_pool.h"
#include "vk_common_entrypoints.h"
#include "vk_device.h"
#include "vk_object.h"
#include "vk_queue.h"
#include "vk_util.h"
#include "vk_video.h"

#include "util/list.h"
#include "util/macros.h"
#include "util/simple_mtx.h"
#include "util/sparse_array.h"
#include "util/u_atomic.h"

#include "kmod/pan_kmod.h"

#include "panvk_buffer.h"
#include "panvk_device.h"
#include "panvk_device_memory.h"
#include "panvk_entrypoints.h"
#include "panvk_image.h"
#include "panvk_video.h"

/* panvk_offline.h 不带 extern "C"（它的使用者都是 C 的单测）：本文件是 C++，包一层
 * 让 offline_init 取 C 链接名。它带进来的其它头都是 C 的头，再被后面的包含命中
 * 时由包含保护挡住。 */
extern "C" {
#include "panvk_offline.h"
}
#include "panvk_video_cmd.h"
#include "panvk_video_dec.h"
#include "panvk_video_gpu.h"
#include "panvk_video_queue.h"
#include "panvk_video_rules.h"

/* dxva.h 的四段用负值左移（DXVAColorMask），clang-cl 在 C++ 下判为非常量表达式
 * （写法照 VideoDecoderState.h 的文件头）：向量数据的头会包含 dxva.h，先定义这四个
 * 内部包含宏把这几段跳过。 */
#define __DIRECTX_VA_SAMPLEFORMAT__
#define __DIRECTX_VA_DEINTERLACE__
#define __DIRECTX_VA_PROCAMPCONTROL__
#define __DIRECTX_VA_CERTOUTPUTPROTECT__

#include "rockchip/vcodec/vcodec_h264_vectors_data.h"
#include "rockchip/vcodec/vcodec_hevc_vectors_data.h"
#include "rockchip/vcodec/vcodec_vp9_vectors_data.h"
#include "rockchip/vcore/VideoFormat.h"
#include "rockchip/vcore/VideoFormatLayout.h"

static struct panvk_offline *offline;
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
/* 假的内核入口：32 位映射                                       */
/* ------------------------------------------------------------------ */

/* 每块内存的假 32 位基地址：0x10000000 + 句柄 × 8 MiB（句柄是单测给的号，块数远
 * 小于 512，地址都在 4 GiB 以下）。 */
#define FAKE_VA_BASE 0x10000000ull
#define FAKE_VA_STRIDE 0x00800000ull

static uint32_t fake_map32_calls;
static uint32_t fake_cmdbuf_create_calls;

static int
fake_cmdbuf_create(struct pan_kmod_dev *dev,
                   struct pan_wddm_kmod_video_cmdbuf *out)
{
   (void)dev;

   fake_cmdbuf_create_calls++;
   memset(out, 0, sizeof(*out));
   out->paging_queue = 7;
   out->sync_object = 8;
   out->size = 65536;
   return 0;
}

static void
fake_cmdbuf_destroy(struct pan_kmod_dev *dev,
                    struct pan_wddm_kmod_video_cmdbuf *cmdbuf)
{
   (void)dev;
   (void)cmdbuf;
}

static int
fake_map32(struct pan_kmod_dev *dev,
           const struct pan_wddm_kmod_video_cmdbuf *cmdbuf,
           uint32_t alloc_handle, uint64_t size_in_bytes, uint64_t *out_va)
{
   (void)dev;
   (void)size_in_bytes;

   fake_map32_calls++;
   *out_va = FAKE_VA_BASE + (uint64_t)(alloc_handle % 512u) * FAKE_VA_STRIDE;
   (void)cmdbuf;
   return 0;
}

static void
fake_unmap(struct pan_kmod_dev *dev, uint64_t gpu_va, uint64_t size_in_bytes,
           uint32_t paging_queue)
{
   (void)dev;
   (void)gpu_va;
   (void)size_in_bytes;
   (void)paging_queue;
}

static const struct panvk_video_device_ops fake_video_ops = {
   .cmdbuf_create = fake_cmdbuf_create,
   .cmdbuf_destroy = fake_cmdbuf_destroy,
   .map32 = fake_map32,
   .unmap = fake_unmap,
};

/* ------------------------------------------------------------------ */
/* 假的公共层接点表（块、等待、提交）                                  */
/* ------------------------------------------------------------------ */

#define FAKE_BLOCK_MAX 256

/* 失败的原因与开关。 */
static struct {
   /* 第 n 次（1 起）块分配失败；0 = 不失败 */
   uint32_t fail_at;
   /* 一次性的分配失败（RESET 失败的用例用） */
   bool fail_next;
   /* 提交的返回值（0 成功，-1 失败，-ENODEV 设备丢失） */
   int submit_rc;
   /* 等待的返回值（0 成功，-ENODEV 设备丢失） */
   int wait_rc;
   /* 只让这一类等待失败（NULL = 所有等待；"job-slot" 只拦选槽的 CPU 等待） */
   const char *wait_fail_where;
} fake;

static struct {
   uint32_t alloc_calls;
   uint32_t release_calls;
   uint32_t outstanding;
   uint32_t wait_calls;
   uint32_t submit_calls;
   uint64_t fence_seq;
   uint32_t last_frame;
   uint32_t last_slot;
   /* 最近一次假等待收到的节点、等到的点（核对接点表把角色值与点原样传到下面） */
   void *last_wait_node;
   uint64_t last_wait_point;
} stats;

/* 块记录就是 panvk_video_gpu_block：执行一侧与公共层都按它取 CPU 映射、字节数与
 * 32 位地址（生产实现交回 panvk_video_gpu.c 的块，字段相同）。 */
static void *
fake_block_alloc(void *ctx, uint64_t bytes, uint32_t *out_alloc,
                 uint64_t *out_size, uint64_t *out_va)
{
   struct panvk_video_gpu_block *block;

   (void)ctx;
   stats.alloc_calls++;
   if (fake.fail_next) {
      fake.fail_next = false;
      return NULL;
   }
   if (fake.fail_at != 0 && stats.alloc_calls == fake.fail_at)
      return NULL;

   block = (struct panvk_video_gpu_block *)calloc(1, sizeof(*block));
   if (block == NULL)
      return NULL;
   block->cpu = calloc(1, (size_t)bytes);
   if (block->cpu == NULL) {
      free(block);
      return NULL;
   }
   block->size = bytes;
   block->alloc = stats.alloc_calls;
   block->va = FAKE_VA_BASE + (uint64_t)(stats.alloc_calls % 512u) * FAKE_VA_STRIDE;
   block->memory = (VkDeviceMemory)(uintptr_t)stats.alloc_calls;
   block->buffer = (VkBuffer)(uintptr_t)stats.alloc_calls;
   block->mapped = true;
   *out_alloc = block->alloc;
   *out_size = bytes;
   *out_va = block->va;
   stats.outstanding++;
   return block;
}

static void
fake_block_release(void *ctx, void *res, int keep_va)
{
   struct panvk_video_gpu_block *block = (struct panvk_video_gpu_block *)res;

   (void)ctx;
   (void)keep_va;
   if (block == NULL)
      return;
   stats.release_calls++;
   if (stats.outstanding > 0u)
      stats.outstanding--;
   /* keep_va 为真时真实实现把整块留着；单测仍然放掉（没有在途作业） */
   free(block->cpu);
   free(block);
}

static void *
fake_block_cpu(void *ctx, const void *res, uint64_t bytes,
               void **out_transfer)
{
   (void)ctx;
   (void)bytes;
   if (out_transfer != NULL)
      *out_transfer = (void *)res;
   if (res == NULL)
      return NULL;
   return ((const struct panvk_video_gpu_block *)res)->cpu;
}

static int
fake_fence_wait(void *ctx, void *node, uint64_t point, const char *where)
{
   (void)ctx;
   stats.wait_calls++;
   stats.last_wait_node = node;
   stats.last_wait_point = point;
   if (fake.wait_rc != 0 &&
       (fake.wait_fail_where == NULL ||
        (where != NULL && strcmp(where, fake.wait_fail_where) == 0)))
      return fake.wait_rc;
   return 0;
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
   (void)tag;
   stats.submit_calls++;
   stats.last_frame = frame;
   stats.last_slot = slot;
   if (fake.submit_rc != 0)
      return fake.submit_rc;
   if (out_fence != NULL)
      *out_fence = ++stats.fence_seq;
   return 0;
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
/* 环境：离线设备、假视频对象、假内存后端、假队列                       */
/* ------------------------------------------------------------------ */

static struct pan_kmod_dev fake_kmod;
static struct pan_kmod_vm fake_vm;
static struct panvk_video_device fake_video;
static struct panvk_video_queue queue;

/* 假 BO：内存对象里的 bo 由单测填，句柄是 32 位映射的号。 */
static struct pan_kmod_bo fake_bos[FAKE_BLOCK_MAX];
static uint32_t fake_bo_count;

static VkDevice
device_handle(void)
{
   return panvk_device_to_handle(&offline->dev);
}

/* 假的 3D 命令缓冲 ops：只给命令池初始化存一份（视频族的池随后换成视频的一份）。 */
static const struct vk_command_buffer_ops fake_3d_ops = { 0 };

/* 图像表的计数在 env_init 里清零，因此先声明。 */
static uint32_t test_image_count;

static void
env_init(void)
{
   char err[256];

   memset(&fake, 0, sizeof(fake));
   memset(&stats, 0, sizeof(stats));
   fake_map32_calls = 0;
   fake_cmdbuf_create_calls = 0;
   fake_bo_count = 0;
   test_image_count = 0;

   memset(&fake_kmod, 0, sizeof(fake_kmod));
   memset(&fake_vm, 0, sizeof(fake_vm));
   simple_mtx_init(&fake_kmod.handle_to_bo.lock, mtx_plain);
   util_sparse_array_init(&fake_kmod.handle_to_bo.array,
                          sizeof(struct pan_kmod_bo *), 512);
   fake_vm.dev = &fake_kmod;
   fake_vm.flags = PAN_KMOD_VM_FLAG_AUTO_VA;

   if (!panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      printf("FAIL: offline_init: %s\n", err);
      failures++;
      return;
   }

   offline->dev.vk.command_buffer_ops = &fake_3d_ops;
   offline->dev.kmod.dev = &fake_kmod;
   offline->dev.kmod.vm = &fake_vm;

   memset(&fake_video, 0, sizeof(fake_video));
   fake_video.device = &offline->dev;
   fake_video.kmod = &fake_kmod;
   fake_video.ops = &fake_video_ops;
   simple_mtx_init(&fake_video.cmdbuf.lock, mtx_plain);
   offline->dev.video = &fake_video;

   memset(&queue, 0, sizeof(queue));
   queue.video = &fake_video;
   queue.vk.base.device = &offline->dev.vk;

   offline->dev.kmod.dev = &fake_kmod;
   offline->dev.kmod.vm = &fake_vm;

   panvk_video_session_test_host(&fake_host);
   panvk_video_decode_test_stream(NULL, 0u);
}

static void
env_fini(void)
{
   panvk_video_session_test_host(NULL);
   panvk_video_decode_test_stream(NULL, 0u);
   offline->dev.video = NULL;
}

/* ------------------------------------------------------------------ */
/* 会话                                                                */
/* ------------------------------------------------------------------ */

struct profile_case {
   VkVideoProfileInfoKHR profile;
   VkVideoDecodeH264ProfileInfoKHR h264;
   VkVideoDecodeH265ProfileInfoKHR h265;
   VkVideoDecodeVP9ProfileInfoKHR vp9;
   VkVideoDecodeAV1ProfileInfoKHR av1;
   VkVideoCodecOperationFlagBitsKHR op;
   uint32_t level_idc; /* H.264 的 stdProfileIdc（level 的"未定"取值用） */
   bool high10;
   bool level_invalid;
};

static void
profile_init(struct profile_case *pc, VkVideoCodecOperationFlagBitsKHR op,
             bool high10)
{
   memset(pc, 0, sizeof(*pc));
   pc->op = op;
   pc->high10 = high10;

   pc->profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   pc->profile.videoCodecOperation = op;
   pc->profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   pc->profile.lumaBitDepth = high10 ? VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR
                                     : VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   pc->profile.chromaBitDepth = pc->profile.lumaBitDepth;

   switch (op) {
   case VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR:
      pc->h264.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR;
      pc->h264.stdProfileIdc = high10 ? STD_VIDEO_H264_PROFILE_IDC_HIGH_10
                                      : STD_VIDEO_H264_PROFILE_IDC_HIGH;
      pc->h264.pictureLayout = VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR;
      pc->profile.pNext = &pc->h264;
      break;
   case VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR:
      pc->h265.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR;
      pc->h265.stdProfileIdc = high10 ? STD_VIDEO_H265_PROFILE_IDC_MAIN_10
                                      : STD_VIDEO_H265_PROFILE_IDC_MAIN;
      pc->profile.pNext = &pc->h265;
      break;
   case VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR:
      pc->vp9.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR;
      pc->vp9.stdProfile =
         high10 ? STD_VIDEO_VP9_PROFILE_2 : STD_VIDEO_VP9_PROFILE_0;
      pc->profile.pNext = &pc->vp9;
      break;
   case VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR:
      pc->av1.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR;
      pc->av1.stdProfile = STD_VIDEO_AV1_PROFILE_MAIN;
      pc->profile.pNext = &pc->av1;
      break;
   default:
      break;
   }
}

/* 建一个会话：dpb 槽与活动参考数取能力，不另设小值。 */
static VkVideoSessionKHR
session_new(const struct profile_case *pc, uint32_t width, uint32_t height)
{
   VkVideoCapabilitiesKHR caps;
   VkVideoSessionCreateInfoKHR info;
   VkVideoSessionKHR session = VK_NULL_HANDLE;

   memset(&caps, 0, sizeof(caps));
   caps.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
   if (panvk_video_fill_capabilities(&pc->profile, &caps) != VK_SUCCESS) {
      printf("FAIL: capabilities for codec 0x%x\n", (unsigned)pc->op);
      failures++;
      return VK_NULL_HANDLE;
   }

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR;
   info.queueFamilyIndex = PANVK_QUEUE_FAMILY_VIDEO_DECODE;
   info.pVideoProfile = &pc->profile;
   info.pictureFormat = panvk_video_format_for_profile(&pc->profile);
   info.referencePictureFormat = info.pictureFormat;
   info.maxCodedExtent.width = width;
   info.maxCodedExtent.height = height;
   info.maxDpbSlots = caps.maxDpbSlots;
   info.maxActiveReferencePictures = caps.maxActiveReferencePictures;
   info.pStdHeaderVersion = &caps.stdHeaderVersion;

   VkResult result =
      panvk_CreateVideoSessionKHR(device_handle(), &info, NULL, &session);
   CHECK(result == VK_SUCCESS && session != VK_NULL_HANDLE,
         "create session (codec 0x%x %ux%u) returns %d", (unsigned)pc->op,
         width, height, (int)result);
   return session;
}

static struct panvk_video_session *
session_object(VkVideoSessionKHR session)
{
   return (struct panvk_video_session *)vk_video_session_from_handle(session);
}

/* ------------------------------------------------------------------ */
/* 图像与内存                                                          */
/* ------------------------------------------------------------------ */

#define MAX_TEST_IMAGES 8

struct test_image {
   VkImage handle;
   struct panvk_image *pan;
   /* 图像视图的替身：执行一侧按句柄取 struct vk_image_view 的首成员并只读其
    * image（panvk_image_view 以它为第一个成员）。 */
   struct vk_image_view view;
   struct panvk_device_memory *mem;
   uint32_t mem_handle;
   VkFormat format;
   uint32_t width;
   uint32_t height;
   uint32_t layers;
};

static struct test_image test_images[MAX_TEST_IMAGES];

/* 一块假内存：内存对象经运行时的 vk_device_memory_create 建出（与驱动的
 * vkAllocateMemory 同一入口），BO 的句柄与字节数是单测给的。 */
static struct panvk_device_memory *
memory_create(uint64_t size, uint32_t handle)
{
   const VkMemoryAllocateInfo info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = size,
      .memoryTypeIndex = 0,
   };
   struct panvk_device_memory *mem =
      (struct panvk_device_memory *)vk_device_memory_create(
         &offline->dev.vk, &info, NULL, sizeof(*mem));

   if (mem == NULL)
      return NULL;
   if (fake_bo_count >= FAKE_BLOCK_MAX)
      return NULL;
   struct pan_kmod_bo *bo = &fake_bos[fake_bo_count++];

   memset(bo, 0, sizeof(*bo));
   bo->refcnt = 1;
   bo->handle = handle;
   bo->size = size;
   bo->dev = &fake_kmod;
   mem->bo = bo;
   return mem;
}

   /* 一张视频图像：解码布局（带 VIDEO_DECODE_DST|DPB 的用途）、假内存、假图像视图。 */
static struct test_image *
image_new(VkFormat format, uint32_t width, uint32_t height, uint32_t layers)
{
   struct test_image *img;
   VkImageCreateInfo ci;
   struct profile_case chain_src;
   VkVideoProfileListInfoKHR list;
   VkImage image = VK_NULL_HANDLE;
   VkMemoryRequirements reqs;
   VkImageMemoryRequirementsInfo2 reqs_info;
   VkMemoryRequirements2 reqs2;
   VkBindImageMemoryInfo bind;
   VkResult result;

   if (test_image_count >= MAX_TEST_IMAGES)
      return NULL;
   img = &test_images[test_image_count];
   memset(img, 0, sizeof(*img));

   profile_init(&chain_src, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   memset(&list, 0, sizeof(list));
   list.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR;
   list.profileCount = 1;
   list.pProfiles = &chain_src.profile;

   memset(&ci, 0, sizeof(ci));
   ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   ci.pNext = &list;
   ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
              VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
   ci.imageType = VK_IMAGE_TYPE_2D;
   ci.format = format;
   ci.extent = { width, height, 1 };
   ci.mipLevels = 1;
   ci.arrayLayers = layers;
   ci.samples = VK_SAMPLE_COUNT_1_BIT;
   ci.tiling = VK_IMAGE_TILING_OPTIMAL;
   ci.usage = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |
              VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR |
              VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
              VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
   ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

   result = panvk_CreateImage(device_handle(), &ci, NULL, &image);
   CHECK(result == VK_SUCCESS, "create image %ux%u layers %u returns %d",
         width, height, layers, (int)result);
   if (result != VK_SUCCESS)
      return NULL;

   memset(&reqs_info, 0, sizeof(reqs_info));
   reqs_info.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2;
   reqs_info.image = image;
   memset(&reqs2, 0, sizeof(reqs2));
   reqs2.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
   panvk_GetImageMemoryRequirements2(device_handle(), &reqs_info, &reqs2);
   reqs = reqs2.memoryRequirements;

   const uint32_t handle = 1u + test_image_count * 2u;

   img->mem = memory_create(reqs.size, handle);
   CHECK(img->mem != NULL, "no fake memory for the image");
   if (img->mem == NULL) {
      panvk_DestroyImage(device_handle(), image, NULL);
      return NULL;
   }
   memset(&bind, 0, sizeof(bind));
   bind.sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO;
   bind.image = image;
   bind.memory = panvk_device_memory_to_handle(img->mem);
   bind.memoryOffset = 0;
   result = panvk_BindImageMemory2(device_handle(), 1, &bind);
   CHECK(result == VK_SUCCESS, "bind image memory returns %d", (int)result);

   img->handle = image;
   img->pan = panvk_image_from_handle(image);
   img->mem_handle = handle;
   img->format = format;
   img->width = width;
   img->height = height;
   img->layers = layers;
   memset(&img->view, 0, sizeof(img->view));
   /* 执行一侧按句柄取对象基类并核类型（VK_FROM_HANDLE 的断言），因此替身也要
    * 初始化成 IMAGE_VIEW。 */
   vk_object_base_init(&offline->dev.vk, &img->view.base,
                       VK_OBJECT_TYPE_IMAGE_VIEW);
   img->view.image = &img->pan->vk;
   img->view.base_array_layer = 0;
   img->view.layer_count = layers;
   test_image_count++;
   return img;
}

static VkImageView
image_view(const struct test_image *img)
{
   return (VkImageView)(uintptr_t)&img->view;
}

 /* 一张图像的 32 位亮度/色度地址（按平面偏移与行距的公式算出期望值）：假映射的基地址
 * 加绑定偏移（单测绑在 0）加层号 × 层距加平面偏移。 */
static void
image_expected_address(const struct test_image *img, uint32_t layer,
                       uint32_t *out_luma, uint32_t *out_chroma)
{
   const uint64_t base = FAKE_VA_BASE +
                         (uint64_t)(img->mem_handle % 512u) * FAKE_VA_STRIDE;
   const uint64_t layer_bytes = (uint64_t)layer * img->pan->video.array_stride_B;

   *out_luma = (uint32_t)(base + layer_bytes +
                          img->pan->video.plane_offset_B[0]);
   *out_chroma = (uint32_t)(base + layer_bytes +
                            img->pan->video.plane_offset_B[1]);
}

/* ------------------------------------------------------------------ */
/* 命令缓冲与记录                                                      */
/* ------------------------------------------------------------------ */

static VkCommandPool test_pool = VK_NULL_HANDLE;

static struct panvk_video_cmd_buffer *
cmd_buffer_new(void)
{
   const VkCommandPoolCreateInfo pool_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = PANVK_QUEUE_FAMILY_VIDEO_DECODE,
   };
   VkResult result =
      panvk_CreateCommandPool(device_handle(), &pool_info, NULL, &test_pool);

   CHECK(result == VK_SUCCESS, "create command pool returns %d", (int)result);
   if (result != VK_SUCCESS)
      return NULL;

   const VkCommandBufferAllocateInfo alloc_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = test_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer handle = VK_NULL_HANDLE;
   result = vk_common_AllocateCommandBuffers(device_handle(), &alloc_info,
                                             &handle);
   CHECK(result == VK_SUCCESS, "allocate command buffer returns %d",
         (int)result);
   if (result != VK_SUCCESS)
      return NULL;
   return panvk_video_cmd_buffer_from_handle(handle);
}

static void
cmd_buffer_destroy(struct panvk_video_cmd_buffer *cmd)
{
   const VkCommandBuffer handle =
      panvk_video_cmd_buffer_to_handle(cmd);

   vk_common_FreeCommandBuffers(device_handle(), test_pool, 1, &handle);
   panvk_DestroyCommandPool(device_handle(), test_pool, NULL);
   test_pool = VK_NULL_HANDLE;
}

/* 一条记录：与 panvk_video_cmd.c 的 record_new 同一写法（载荷按 8 字节对齐、挂在
 * 链表末尾）。记录的两条而没有公开的追加入口，单测按结构直接挂。 */
static struct panvk_video_cmd_record *
record_append(struct panvk_video_cmd_buffer *cmd, uint32_t kind,
              uint32_t payload_size)
{
   struct vk_command_pool *pool = cmd->vk.pool;
   const uint32_t size = (payload_size + 7u) & ~7u;
   struct panvk_video_cmd_record *record = (struct panvk_video_cmd_record *)
      vk_zalloc2(&pool->base.device->alloc, &pool->alloc,
                 sizeof(*record) + size, 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);

   record->kind = kind;
   record->payload_size = size;
   if (cmd->records.tail != NULL)
      cmd->records.tail->next = record;
   else
      cmd->records.head = record;
   cmd->records.tail = record;
   cmd->records.count++;
   return record;
}

/* BEGIN_CODING 与 CONTROL 走驱动自己的入口；END_CODING 同理。 */
static void
cmd_begin_coding(struct panvk_video_cmd_buffer *cmd, VkVideoSessionKHR session)
{
   const VkVideoBeginCodingInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR,
      .videoSession = session,
      .referenceSlotCount = 0,
      .pReferenceSlots = NULL,
   };

   panvk_video_CmdBeginVideoCodingKHR(panvk_video_cmd_buffer_to_handle(cmd),
                                      &info);
}

static void
cmd_control_reset(struct panvk_video_cmd_buffer *cmd)
{
   const VkVideoCodingControlInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
      .flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR,
   };

   panvk_video_CmdControlVideoCodingKHR(panvk_video_cmd_buffer_to_handle(cmd),
                                        &info);
}

static void
cmd_end_coding(struct panvk_video_cmd_buffer *cmd)
{
   const VkVideoEndCodingInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR,
   };

   panvk_video_CmdEndVideoCodingKHR(panvk_video_cmd_buffer_to_handle(cmd),
                                    &info);
}

/* 录制时标为不合格的一条（走原样的入口：本测试没有换算函数）。 */
static const struct panvk_video_cmd_decode *
cmd_decode_unqualified(struct panvk_video_cmd_buffer *cmd,
                       VkVideoSessionKHR session, VkImageView view)
{
   VkVideoPictureResourceInfoKHR dst = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
      .codedOffset = { 0, 0 },
      .codedExtent = { 320, 240 },
      .baseArrayLayer = 0,
      .imageViewBinding = view,
   };
   VkVideoDecodeInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR,
      .srcBuffer = (VkBuffer)(uintptr_t)0x6000,
      .srcBufferOffset = 0,
      .srcBufferRange = 1024,
      .dstPictureResource = dst,
   };

   (void)session;
   panvk_video_CmdDecodeVideoKHR(panvk_video_cmd_buffer_to_handle(cmd), &info);
   return (const struct panvk_video_cmd_decode *)
      panvk_video_cmd_record_payload(cmd->records.tail);
}
/* 一条按格式换算好的参数块（由换算函数产出，单测直接按同一布局填）：头、
 * 图像参数、量化矩阵、片表依次落位。 */
struct blob_source {
   uint32_t codec;
   const void *pic;
   uint32_t pic_bytes;
   const void *qm;
   uint32_t qm_bytes;
   const void *slices;
   uint32_t slice_size;
   uint32_t slice_count;
   uint32_t stream_bytes;
};

static struct panvk_video_dec_params *
blob_new(struct panvk_video_cmd_buffer *cmd, const struct blob_source *src)
{
   struct panvk_video_dec_params header;
   uint64_t total;

   memset(&header, 0, sizeof(header));
   header.codec = src->codec;
   header.pic_bytes = src->pic_bytes;
   header.qm_bytes = src->qm_bytes;
   header.huff_bytes = 0;
   header.slice_size = src->slice_size;
   header.slice_count = src->slice_count;
   header.stream_bytes = src->stream_bytes;
   total = panvk_video_dec_params_bytes(&header);

   struct panvk_video_dec_params *blob =
      (struct panvk_video_dec_params *)panvk_video_decode_test_alloc(cmd,
                                                             (uint32_t)total);
   if (blob == NULL)
      return NULL;
   memset(blob, 0, (size_t)total);
   memcpy(blob, &header, sizeof(header));
   memcpy((uint8_t *)blob + panvk_video_dec_params_pic_offset(blob),
          src->pic, src->pic_bytes);
   if (src->qm_bytes != 0)
      memcpy((uint8_t *)blob + panvk_video_dec_params_qm_offset(blob),
             src->qm, src->qm_bytes);
   if (src->slice_count != 0)
      memcpy((uint8_t *)blob + panvk_video_dec_params_slice_offset(blob),
             src->slices, (size_t)src->slice_size * src->slice_count);
   return blob;
}

/* 一帧的绑定：输出、setup 槽与参考槽。 */
struct frame_bindings {
   const struct test_image *dst;
   uint32_t dst_layer;
   uint32_t coded_offset_x;
   uint32_t coded_offset_y;
   uint32_t coded_width;
   uint32_t coded_height;
   bool has_setup;
   int32_t setup_slot;
   const struct test_image *setup;
   uint32_t setup_layer;
   uint32_t ref_count;
   struct {
      int32_t slot;
      const struct test_image *image; /* NULL = 没有 pPictureResource */
      uint32_t layer;
      /* 绑定上的 codedExtent（0 = 取图像自己的尺寸） */
      uint32_t coded_width;
      uint32_t coded_height;
   } refs[PANVK_VIDEO_DEC_MAX_REFS];
};

static const struct panvk_video_cmd_decode *
cmd_decode(struct panvk_video_cmd_buffer *cmd, const struct blob_source *src,
           const struct frame_bindings *fb)
{
   const uint32_t payload_size =
      sizeof(struct panvk_video_cmd_decode) +
      fb->ref_count * sizeof(struct panvk_video_cmd_slot);
   struct panvk_video_cmd_record *record =
      record_append(cmd, PANVK_VIDEO_CMD_DECODE, payload_size);
   struct panvk_video_cmd_decode *decode =
      (struct panvk_video_cmd_decode *)panvk_video_cmd_record_payload(record);
   uint32_t i;

   memset(decode, 0, payload_size);
   decode->src_buffer = (VkBuffer)(uintptr_t)0x6000;
   decode->src_offset = 0;
   decode->src_range = src->stream_bytes;
   decode->dst.coded_offset.x = (int32_t)fb->coded_offset_x;
   decode->dst.coded_offset.y = (int32_t)fb->coded_offset_y;
   decode->dst.coded_extent.width =
      fb->coded_width != 0 ? fb->coded_width : fb->dst->width;
   decode->dst.coded_extent.height =
      fb->coded_height != 0 ? fb->coded_height : fb->dst->height;
   decode->dst.base_array_layer = fb->dst_layer;
   decode->dst.image_view = image_view(fb->dst);

   if (fb->has_setup) {
      decode->has_setup = true;
      decode->setup.slot_index = fb->setup_slot;
      if (fb->setup != NULL) {
         decode->setup.has_picture = true;
         decode->setup.picture.coded_extent.width = fb->setup->width;
         decode->setup.picture.coded_extent.height = fb->setup->height;
         decode->setup.picture.base_array_layer = fb->setup_layer;
         decode->setup.picture.image_view = image_view(fb->setup);
      }
   }
   decode->ref_count = fb->ref_count;
   for (i = 0; i < fb->ref_count; i++) {
      decode->refs[i].slot_index = fb->refs[i].slot;
      if (fb->refs[i].image != NULL) {
         decode->refs[i].has_picture = true;
         decode->refs[i].picture.coded_extent.width =
            fb->refs[i].coded_width != 0 ? fb->refs[i].coded_width
                                         : fb->refs[i].image->width;
         decode->refs[i].picture.coded_extent.height =
            fb->refs[i].coded_height != 0 ? fb->refs[i].coded_height
                                          : fb->refs[i].image->height;
         decode->refs[i].picture.base_array_layer = fb->refs[i].layer;
         decode->refs[i].picture.image_view = image_view(fb->refs[i].image);
      }
   }
   decode->translated.data = blob_new(cmd, src);
   decode->translated.size = decode->translated.data != NULL
                                ? (uint32_t)panvk_video_dec_params_bytes(
                                     (const struct panvk_video_dec_params *)
                                        decode->translated.data)
                                : 0;
   return decode;
}

/* 一段任务：一条命令缓冲。 */
static struct panvk_video_task
make_task(struct panvk_video_cmd_buffer *cmd)
{
   struct panvk_video_task task;

   memset(&task, 0, sizeof(task));
   task.segment = 1;
   task.command_buffer_count = 1;
   /* 任务只在校验期间有效，命令缓冲的指针数组放在静态格里 */
   static struct vk_command_buffer *command_buffers[1];

   command_buffers[0] = &cmd->vk;
   task.command_buffers = command_buffers;
   return task;
}

static int
run(struct panvk_video_cmd_buffer *cmd)
{
   struct panvk_video_task task = make_task(cmd);
   struct panvk_video_task *task_ptr = &task;

   return panvk_video_decode_test_run(&queue,
                                     (const struct panvk_video_task *)task_ptr);
}

/* ------------------------------------------------------------------ */
/* 真实帧的参数                                                        */
/* ------------------------------------------------------------------ */

/* 三种 8 位格式的真实帧：图像参数、量化矩阵与片表按原样取自 vcodec_*_vectors_data.h；
 * 码流 H.264 按 vcodec_h264_vectors_test.c 的同一做法由片表组装（真实长度与真实片
 * 偏移，起始码 00 00 01 加 NAL 头 0x65），HEVC 与 VP9 取向量里的真实字节。 */
struct frame_source {
   struct blob_source blob;
   const uint8_t *stream;
   uint32_t stream_bytes;
   uint8_t own_stream[40960];
};

static void
frame_h264(struct frame_source *out, uint32_t frame)
{
   const uint32_t streams = k_dump_pcm_176x144_stream_bytes[frame];
   const uint16_t slices = k_dump_pcm_176x144_slice_count[frame];
   const DXVA_Slice_H264_Short *slice =
      (const DXVA_Slice_H264_Short *)&k_dump_pcm_176x144_slices[frame][0][0];

   memset(out, 0, sizeof(*out));
   memset(out->own_stream, 0, sizeof(out->own_stream));
   for (uint32_t i = 0; i < slices; i++) {
      const uint32_t at = slice[i].BSNALunitDataLocation;

      out->own_stream[at] = 0;
      out->own_stream[at + 1u] = 0;
      out->own_stream[at + 2u] = 1;
      /* 第 0 帧的第一片是 IDR（vcodec_h264_vectors_test.c 的同一取值） */
      out->own_stream[at + 3u] = (i == 0u && frame == 0u) ? 0x65u : 0x41u;
   }
   out->stream = out->own_stream;
   out->stream_bytes = streams;
   out->blob.codec = VCORE_C_CODEC_H264;
   out->blob.pic = k_dump_pcm_176x144_pic[frame];
   out->blob.pic_bytes = (uint32_t)sizeof(k_dump_pcm_176x144_pic[frame]);
   out->blob.qm = k_dump_pcm_176x144_qm[frame];
   out->blob.qm_bytes = (uint32_t)sizeof(k_dump_pcm_176x144_qm[frame]);
   out->blob.slices = slice;
   out->blob.slice_size = (uint32_t)sizeof(DXVA_Slice_H264_Short);
   out->blob.slice_count = slices;
   out->blob.stream_bytes = streams;
}

static void
frame_hevc(struct frame_source *out, uint32_t frame)
{
   memset(out, 0, sizeof(*out));
   out->stream = k_dump_hevc_main_320x240_stream_data +
                 k_dump_hevc_main_320x240_stream_off[frame];
   out->stream_bytes = k_dump_hevc_main_320x240_stream_bytes[frame];
   out->blob.codec = VCORE_C_CODEC_HEVC_MAIN;
   out->blob.pic = k_dump_hevc_main_320x240_pic[frame];
   out->blob.pic_bytes = (uint32_t)sizeof(k_dump_hevc_main_320x240_pic[frame]);
   if (k_dump_hevc_main_320x240_qm_present[frame] != 0u) {
      out->blob.qm = k_dump_hevc_main_320x240_qm[frame];
      out->blob.qm_bytes =
         (uint32_t)sizeof(k_dump_hevc_main_320x240_qm[frame]);
   }
   out->blob.slices = &k_dump_hevc_main_320x240_slices[frame][0][0];
   out->blob.slice_size = (uint32_t)sizeof(DXVA_Slice_HEVC_Short);
   out->blob.slice_count = k_dump_hevc_main_320x240_slice_count[frame];
   out->blob.stream_bytes = out->stream_bytes;
}

static void
frame_vp9(struct frame_source *out, uint32_t frame)
{
   memset(out, 0, sizeof(*out));
   out->stream = k_dump_vp9_conf_lf_deltas_stream_data +
                 k_dump_vp9_conf_lf_deltas_stream_off[frame];
   out->stream_bytes = k_dump_vp9_conf_lf_deltas_stream_bytes[frame];
   out->blob.codec = VCORE_C_CODEC_VP9_PROFILE0;
   out->blob.pic = k_dump_vp9_conf_lf_deltas_pic[frame];
   out->blob.pic_bytes =
      (uint32_t)sizeof(k_dump_vp9_conf_lf_deltas_pic[frame]);
   /* VP9 没有量化矩阵 */
   out->blob.slices = k_dump_vp9_conf_lf_deltas_slice[frame];
   out->blob.slice_size = (uint32_t)sizeof(DXVA_Slice_VPx_Short);
   out->blob.slice_count = 1u;
   out->blob.stream_bytes = out->stream_bytes;
}

/* 一帧的绑定：输出图像做 setup 槽（重合），没有参考。 */
static struct frame_bindings
bindings_simple(const struct test_image *dst, int32_t slot)
{
   struct frame_bindings fb;

   memset(&fb, 0, sizeof(fb));
   fb.dst = dst;
   fb.has_setup = true;
   fb.setup_slot = slot;
   fb.setup = dst;
   return fb;
}

/* ------------------------------------------------------------------ */
/* 用例 1：三种 8 位格式的真实帧                                      */
/* ------------------------------------------------------------------ */

static void
check_target(const struct test_image *dst, uint32_t layer)
{
   uint32_t luma = 0, chroma = 0, stride = 0, aligned = 0, compact = 0, dxgi = 0;
   uint32_t want_luma = 0, want_chroma = 0;

   panvk_video_decode_test_target(&luma, &chroma, &stride, &aligned, &compact,
                                  &dxgi);
   image_expected_address(dst, layer, &want_luma, &want_chroma);
   CHECK(luma == want_luma, "target luma 0x%x, T4 layout takes 0x%x", luma,
         want_luma);
   CHECK(chroma == want_chroma, "target chroma 0x%x, T4 layout takes 0x%x",
         chroma, want_chroma);
   CHECK(stride == (uint32_t)dst->pan->video.row_pitch_B,
         "target stride %u, T4 layout takes %llu", stride,
         (unsigned long long)dst->pan->video.row_pitch_B);
   CHECK(aligned == dst->pan->video.aligned_height_px,
         "target aligned height %u, T4 layout takes %u", aligned,
         dst->pan->video.aligned_height_px);
   CHECK(compact == 0, "target compact %u, want 0 for an 8-bit session",
         compact);
   CHECK(dxgi == DXGIF_NV12, "target dxgi %u, want NV12 (%u)", dxgi,
         (unsigned)DXGIF_NV12);
}

static void
test_ok_frames(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;

   env_init();

   /* H.264：176×144，图像两层，输出层 0 */
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 2u);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "H.264: the segment fails");
   const struct panvk_video_cmd_decode *decode =
      (const struct panvk_video_cmd_decode *)
         panvk_video_cmd_record_payload(cmd->records.head->next->next);
   CHECK(panvk_video_decode_record_result(decode) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "H.264: the record result is %u, want COMPLETE",
         panvk_video_decode_record_result(decode));
   CHECK(stats.submit_calls == 1u, "H.264: %u submits, want 1",
         stats.submit_calls);
   check_target(dst, 0u);

   /* 写表：H.264 的表面号表把当前帧（CurrPic）的亮度地址写回 */
   {
      const DXVA_PicParams_H264 *pic =
         (const DXVA_PicParams_H264 *)src.blob.pic;
      uint64_t table_luma = 0;
      uint32_t want_luma = 0, want_chroma = 0;

      CHECK(panvk_video_dec_test_surface_luma(
               session_object(session)->dec,
               (uint32_t)pic->CurrPic.bPicEntry & 0x7fu, &table_luma) == 0,
            "H.264: the surface table has no entry for CurrPic 0x%x",
            (unsigned)pic->CurrPic.bPicEntry);
      image_expected_address(dst, 0u, &want_luma, &want_chroma);
      CHECK(table_luma == want_luma,
            "H.264: the surface table holds 0x%llx, T4 layout takes 0x%x",
            (unsigned long long)table_luma, want_luma);
   }

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();

   /* HEVC Main：320×240，图像一层 */
   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR, false);
   session = session_new(&pc, 320u, 240u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 320u, 240u, 1u);
   frame_hevc(&src, 0u);
   fb = bindings_simple(dst, 0);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "HEVC: the segment fails");
   decode = (const struct panvk_video_cmd_decode *)
      panvk_video_cmd_record_payload(cmd->records.head->next->next);
   CHECK(panvk_video_decode_record_result(decode) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "HEVC: the record result is %u, want COMPLETE",
         panvk_video_decode_record_result(decode));
   check_target(dst, 0u);

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();

   /* VP9 profile 0：352×240，图像一层 */
   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR, false);
   session = session_new(&pc, 352u, 240u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 352u, 240u, 1u);
   frame_vp9(&src, 0u);
   fb = bindings_simple(dst, 0);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "VP9: the segment fails");
   decode = (const struct panvk_video_cmd_decode *)
      panvk_video_cmd_record_payload(cmd->records.head->next->next);
   CHECK(panvk_video_decode_record_result(decode) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "VP9: the record result is %u, want COMPLETE",
         panvk_video_decode_record_result(decode));
   check_target(dst, 0u);

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 2：录制时标为不合格的记录                                      */
/* ------------------------------------------------------------------ */

static void
test_unqualified(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   const struct panvk_video_cmd_decode *bad;
   const struct panvk_video_cmd_decode *good;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   bad = cmd_decode_unqualified(cmd, session, image_view(dst));
   cmd_control_reset(cmd);
   good = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(bad->unqualified, "the recorded decode is not marked unqualified");
   CHECK(run(cmd) == 0, "the segment fails");
   CHECK(panvk_video_decode_record_result(bad) == PANVK_VIDEO_DEC_RECORD_ERROR,
         "the unqualified record reports %u, want ERROR",
         panvk_video_decode_record_result(bad));
   CHECK(panvk_video_decode_record_result(good) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "the qualified record after it reports %u, want COMPLETE",
         panvk_video_decode_record_result(good));
   CHECK(stats.submit_calls == 1u, "%u submits, want 1 (the unqualified "
         "record is not submitted)", stats.submit_calls);

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 3：未初始化                                                    */
/* ------------------------------------------------------------------ */

static void
test_not_initialized(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   const struct panvk_video_cmd_decode *decode;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   decode = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "the segment fails");
   CHECK(panvk_video_decode_record_result(decode) == PANVK_VIDEO_DEC_RECORD_ERROR,
         "a frame without RESET reports %u, want ERROR",
         panvk_video_decode_record_result(decode));
   CHECK(stats.submit_calls == 0u, "%u submits, want 0", stats.submit_calls);
   CHECK(!session_object(session)->initialized,
         "the session is marked initialized although no RESET ran");

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 4：RESET 两次                                                  */
/* ------------------------------------------------------------------ */

static void
test_reset_twice(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   uint32_t alloc_before, release_before;
   const struct panvk_video_cmd_decode *first, *second;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   first = cmd_decode(cmd, &src.blob, &fb);
   alloc_before = stats.alloc_calls;
   release_before = stats.release_calls;
   cmd_control_reset(cmd);
   second = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "the segment fails");
   CHECK(panvk_video_decode_record_result(first) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "the frame before the second reset reports %u, want COMPLETE",
         panvk_video_decode_record_result(first));
   CHECK(panvk_video_decode_record_result(second) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "the frame after the second reset reports %u, want COMPLETE",
         panvk_video_decode_record_result(second));
   CHECK(stats.submit_calls == 2u, "%u submits, want 2", stats.submit_calls);
   /* 第二次 RESET 重建：块全部放掉再建（放掉的次数不少于重建之前分配的次数） */
   CHECK(stats.release_calls >= alloc_before,
         "the rebuild released %u blocks, %u were allocated before it",
         stats.release_calls, alloc_before);
   CHECK(stats.alloc_calls > alloc_before,
         "the rebuild allocated no block (%u -> %u)", alloc_before,
         stats.alloc_calls);
   CHECK((uint32_t)stats.release_calls >= release_before, "release count went "
         "back from %u to %u", release_before, stats.release_calls);
   CHECK(!session_object(session)->bad, "the session is marked bad");

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 5：RESET 失败标坏                                              */
/* ------------------------------------------------------------------ */

static void
test_reset_failed(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   const struct panvk_video_cmd_decode *first, *second, *third;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   /* 第一段先解一帧（成功）；这一帧会为当前表面号建 colmv 块，因此"下一次分配
    * 失败"的开关要在它执行完之后才打开（第二段在建记录之后、执行之前给）。 */
   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   first = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   CHECK(run(cmd) == 0, "the first segment fails");
   CHECK(panvk_video_decode_record_result(first) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "the frame before the failed reset reports %u, want COMPLETE",
         panvk_video_decode_record_result(first));
   cmd_buffer_destroy(cmd);

   fake.fail_next = true; /* 重建的第一个块分配失败 */
   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   second = cmd_decode(cmd, &src.blob, &fb);
   third = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);

   CHECK(run(cmd) == 0, "the second segment fails");
   CHECK(panvk_video_decode_record_result(second) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "the frame after the failed reset reports %u, want ERROR",
         panvk_video_decode_record_result(second));
   CHECK(panvk_video_decode_record_result(third) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "the second frame after the failed reset reports %u, want ERROR",
         panvk_video_decode_record_result(third));
   CHECK(session_object(session)->bad, "the session is not marked bad");
   CHECK(stats.submit_calls == 1u, "%u submits, want 1", stats.submit_calls);

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 6、7：槽号越界与重复                                           */
/* ------------------------------------------------------------------ */

static void
test_slots(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   const struct panvk_video_cmd_decode *out_of_range, *duplicate, *good;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);

   /* 越界：H.264 的 maxDpbSlots 是 17，0..16 收，17 拒 */
   fb = bindings_simple(dst, 17);
   out_of_range = cmd_decode(cmd, &src.blob, &fb);

   /* 重复：setup 与参考同号 */
   fb = bindings_simple(dst, 3);
   fb.ref_count = 1u;
   fb.refs[0].slot = 3;
   fb.refs[0].image = dst;
   duplicate = cmd_decode(cmd, &src.blob, &fb);

   /* 合格的一帧在两条不合格记录之后仍然执行 */
   fb = bindings_simple(dst, 0);
   good = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "the segment fails");
   CHECK(panvk_video_decode_record_result(out_of_range) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "the out-of-range slot frame reports %u, want ERROR",
         panvk_video_decode_record_result(out_of_range));
   CHECK(panvk_video_decode_record_result(duplicate) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "the duplicate slot frame reports %u, want ERROR",
         panvk_video_decode_record_result(duplicate));
   CHECK(panvk_video_decode_record_result(good) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "the qualified frame reports %u, want COMPLETE",
         panvk_video_decode_record_result(good));
   CHECK(stats.submit_calls == 1u, "%u submits, want 1", stats.submit_calls);

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 7（续）：层号按视图的子资源范围换算                              */
/* ------------------------------------------------------------------ */

/* baseArrayLayer 是相对于视图子资源范围的层号，必须小于视图的 layerCount
 *。两层图像上
 * 一个单层视图、起始层为 1（多层 DPB 每槽一个单层视图的用法）：baseArrayLayer 1
 * 超出视图而拒绝；baseArrayLayer 0 落在图像第 1 层，写出的目标地址是第 1 层的。 */
static void
test_view_base_layer(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   const struct panvk_video_cmd_decode *past_view, *good;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 2u);
   CHECK(dst != NULL, "no two-layer image");
   if (dst == NULL) {
      panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
      env_fini();
      return;
   }
   dst->view.base_array_layer = 1u;
   dst->view.layer_count = 1u;
   frame_h264(&src, 0u);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);

   fb = bindings_simple(dst, 0);
   fb.dst_layer = 1u;
   fb.setup_layer = 1u;
   past_view = cmd_decode(cmd, &src.blob, &fb);

   fb = bindings_simple(dst, 0);
   good = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "the segment fails");
   CHECK(panvk_video_decode_record_result(past_view) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "baseArrayLayer 1 on a one-layer view reports %u, want ERROR",
         panvk_video_decode_record_result(past_view));
   CHECK(panvk_video_decode_record_result(good) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "baseArrayLayer 0 on a view starting at layer 1 reports %u, want "
         "COMPLETE",
         panvk_video_decode_record_result(good));
   CHECK(stats.submit_calls == 1u, "%u submits, want 1", stats.submit_calls);
   check_target(dst, 1u);

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 8：codedOffset 非 0                                            */
/* ------------------------------------------------------------------ */

static void
test_coded_offset(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   const struct panvk_video_cmd_decode *decode;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);
   fb.coded_offset_x = 8u;

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   decode = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "the segment fails");
   CHECK(panvk_video_decode_record_result(decode) == PANVK_VIDEO_DEC_RECORD_ERROR,
         "codedOffset 8 reports %u, want ERROR",
         panvk_video_decode_record_result(decode));
   CHECK(stats.submit_calls == 0u, "%u submits, want 0", stats.submit_calls);

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 9：参考行距不等于输出行距                                      */
/* ------------------------------------------------------------------ */

static void
test_stride_mismatch(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst, *ref;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   const struct panvk_video_cmd_decode *decode;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   /* 参考图像更宽：行距是 768，输出是 256 */
   ref = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 640u, 240u, 1u);
   CHECK(ref->pan->video.row_pitch_B != dst->pan->video.row_pitch_B,
         "the two images have the same row pitch (%llu)",
         (unsigned long long)dst->pan->video.row_pitch_B);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);
   fb.ref_count = 1u;
   fb.refs[0].slot = 1;
   fb.refs[0].image = ref;
   /* 绑定本身在会话的编码尺寸之内，只有图像的行距不同 */
   fb.refs[0].coded_width = 176u;
   fb.refs[0].coded_height = 144u;

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   decode = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "the segment fails");
   CHECK(panvk_video_decode_record_result(decode) == PANVK_VIDEO_DEC_RECORD_ERROR,
         "a reference with another row pitch reports %u, want ERROR",
         panvk_video_decode_record_result(decode));
   CHECK(stats.submit_calls == 0u, "%u submits, want 0", stats.submit_calls);

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* VP9：参考行距与输出不等不拒（VP9 的参考行距按每表面一项写在
 * VCODEC_VP9_SURFACE.Stride，输出与参考各写自己的行距）。 */
static void
test_stride_mismatch_vp9(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst, *ref;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   const struct panvk_video_cmd_decode *decode;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR, false);
   session = session_new(&pc, 352u, 240u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 352u, 240u, 1u);
   ref = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 640u, 240u, 1u);
   CHECK(ref->pan->video.row_pitch_B != dst->pan->video.row_pitch_B,
         "the two VP9 images have the same row pitch (%llu)",
         (unsigned long long)dst->pan->video.row_pitch_B);
   frame_vp9(&src, 0u);
   fb = bindings_simple(dst, 0);
   fb.ref_count = 1u;
   fb.refs[0].slot = 1;
   fb.refs[0].image = ref;
   fb.refs[0].coded_width = 352u;
   fb.refs[0].coded_height = 240u;

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   decode = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "the VP9 segment fails");
   CHECK(panvk_video_decode_record_result(decode) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "VP9 with another reference row pitch reports %u, want COMPLETE",
         panvk_video_decode_record_result(decode));
   CHECK(stats.submit_calls != 0u, "VP9 with another row pitch made no submit");

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* 用例 10：码流大于作业槽的码流块                                      */
/* ------------------------------------------------------------------ */

static void
test_stream_too_big(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   const struct panvk_video_cmd_decode *decode;
   static uint8_t small_stream[4];

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);
   /* 4 MiB 大于公共层给作业槽的码流块（不小于 2 MiB，按 64 KiB 取整） */
   src.blob.stream_bytes = 4u * 1024u * 1024u;
   fb = bindings_simple(dst, 0);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   decode = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(small_stream, sizeof(small_stream));

   CHECK(run(cmd) == 0, "the segment fails");
   CHECK(panvk_video_decode_record_result(decode) == PANVK_VIDEO_DEC_RECORD_ERROR,
         "a bitstream larger than the block reports %u, want ERROR",
         panvk_video_decode_record_result(decode));
   CHECK(stats.submit_calls == 0u, "%u submits, want 0", stats.submit_calls);

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 11：提交失败                                                    */
/* ------------------------------------------------------------------ */

static void
test_submit_failure(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   const struct panvk_video_cmd_decode *first, *second;

   env_init();
   fake.submit_rc = -1; /* 每一次提交都失败（不是设备丢失） */
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   first = cmd_decode(cmd, &src.blob, &fb);
   second = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "a submit failure must not stop the segment");
   CHECK(panvk_video_decode_record_result(first) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "the frame with a failed submit reports %u, want ERROR",
         panvk_video_decode_record_result(first));
   CHECK(panvk_video_decode_record_result(second) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "the second frame with a failed submit reports %u, want ERROR",
         panvk_video_decode_record_result(second));
   CHECK(!session_object(session)->bad,
         "a submit failure marks the session bad");
   CHECK(!vk_queue_is_lost(&queue.vk),
         "a submit failure marks the queue lost");

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 12：设备丢失（后面的记录不再执行）                              */
/* ------------------------------------------------------------------ */

static void
test_device_lost(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   const struct panvk_video_cmd_decode *first, *second;

   env_init();
   fake.submit_rc = -ENODEV;
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   first = cmd_decode(cmd, &src.blob, &fb);
   second = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == -ENODEV, "a lost device must stop the segment");
   CHECK(panvk_video_decode_record_result(first) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "the frame that lost the device reports %u, want ERROR",
         panvk_video_decode_record_result(first));
   CHECK(panvk_video_decode_record_result(second) == PANVK_VIDEO_DEC_RECORD_NONE,
         "the record after the lost frame reports %u, want NONE (it must not "
         "run)", panvk_video_decode_record_result(second));
   CHECK(vk_queue_is_lost(&queue.vk), "the queue is not marked lost");
   CHECK(stats.submit_calls == 1u, "%u submits, want 1", stats.submit_calls);

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 13：未指定的输入                                                */
/* ------------------------------------------------------------------ */

static void
test_unspecified_inputs(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   const struct panvk_video_cmd_decode *no_setup, *no_picture, *no_session;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);

    /* 没有 pSetupReferenceSlot：表面号用会话的临时号 maxDpbSlots */
   memset(&fb, 0, sizeof(fb));
   fb.dst = dst;
   no_setup = cmd_decode(cmd, &src.blob, &fb);

   /* 参考槽没有 pPictureResource：公共层按缺参考处理 */
   fb = bindings_simple(dst, 0);
   fb.ref_count = 1u;
   fb.refs[0].slot = 1;
   fb.refs[0].image = NULL;
   no_picture = cmd_decode(cmd, &src.blob, &fb);

   /* 空会话：BEGIN_CODING 的会话句柄是 VK_NULL_HANDLE 时 DECODE 没有会话可用 */
   cmd_begin_coding(cmd, VK_NULL_HANDLE);
   no_session = cmd_decode(cmd, &src.blob, &fb);

   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "the segment fails");
   CHECK(panvk_video_decode_record_result(no_setup) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "a frame without a setup slot reports %u, want COMPLETE",
         panvk_video_decode_record_result(no_setup));
   CHECK(panvk_video_decode_record_result(no_picture) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "a frame with a picture-less reference reports %u, want COMPLETE",
         panvk_video_decode_record_result(no_picture));
   CHECK(panvk_video_decode_record_result(no_session) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "a frame without a session reports %u, want ERROR",
         panvk_video_decode_record_result(no_session));
   CHECK(stats.submit_calls == 2u, "%u submits, want 2", stats.submit_calls);

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* Uncovered refusals: picture/slot binding errors                     */
/* ------------------------------------------------------------------ */

static void
test_binding_rejections(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst, *other_format, *setup_img, *plain, *noplane;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   struct panvk_video_cmd_decode *decode;
   const struct panvk_video_cmd_decode *null_view, *no_video, *bad_format;
   const struct panvk_video_cmd_decode *extent, *setup_mismatch;
   const struct panvk_video_cmd_decode *too_many_refs, *ref_range, *ref_dup;
   const struct panvk_video_cmd_decode *no_plane_mem, *good;
   VkFormat old_format;
   bool saved_valid;
   struct panvk_image_plane saved_plane;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   other_format =
      image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   setup_img = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   plain = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   noplane = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   CHECK(dst != NULL && other_format != NULL && setup_img != NULL &&
            plain != NULL && noplane != NULL,
         "could not create the test images");
   frame_h264(&src, 0u);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);

   /* dst has no image view binding. */
   fb = bindings_simple(dst, 0);
   decode = (struct panvk_video_cmd_decode *)cmd_decode(cmd, &src.blob, &fb);
   decode->dst.image_view = VK_NULL_HANDLE;
   null_view = decode;

   /* The image was not created with a video usage, so it has no video
    * layout. */
   saved_valid = plain->pan->video.valid;
   plain->pan->video.valid = false;
   fb = bindings_simple(plain, 0);
   no_video = cmd_decode(cmd, &src.blob, &fb);

   /* The image format is not the session's picture format. */
   old_format = other_format->pan->vk.format;
   other_format->pan->vk.format = VK_FORMAT_R8G8B8A8_UNORM;
   fb = bindings_simple(other_format, 0);
   bad_format = cmd_decode(cmd, &src.blob, &fb);

   /* codedExtent exceeds the session/image size. */
   fb = bindings_simple(dst, 0);
   fb.coded_width = 320u;
   extent = cmd_decode(cmd, &src.blob, &fb);

   /* The setup picture must coincide with the decode output picture. */
   fb = bindings_simple(dst, 0);
   fb.setup = setup_img;
   setup_mismatch = cmd_decode(cmd, &src.blob, &fb);

   /* More reference slots than maxActiveReferencePictures. */
   fb = bindings_simple(dst, 0);
   decode = (struct panvk_video_cmd_decode *)cmd_decode(cmd, &src.blob, &fb);
   decode->ref_count = session_object(session)->vk.max_active_ref_pics + 1u;
   too_many_refs = decode;

   /* Reference slot below zero. */
   fb = bindings_simple(dst, 0);
   fb.ref_count = 1u;
   fb.refs[0].slot = -1;
   fb.refs[0].image = NULL;
   ref_range = cmd_decode(cmd, &src.blob, &fb);

   /* Two references naming the same DPB slot. */
   fb = bindings_simple(dst, 0);
   fb.ref_count = 2u;
   fb.refs[0].slot = 1;
   fb.refs[0].image = NULL;
   fb.refs[1].slot = 1;
   fb.refs[1].image = NULL;
   ref_dup = cmd_decode(cmd, &src.blob, &fb);

   /* A plane without backing memory has no video address. */
   saved_plane = noplane->pan->planes[1];
   noplane->pan->planes[1].mem = NULL;
   fb = bindings_simple(noplane, 0);
   no_plane_mem = cmd_decode(cmd, &src.blob, &fb);

   /* A qualified frame after the rejected records still succeeds. */
   fb = bindings_simple(dst, 0);
   good = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "the binding rejection segment fails");
   const struct {
      const struct panvk_video_cmd_decode *record;
      const char *name;
   } rejected[] = {
      {null_view, "null imageView"},       {no_video, "no video layout"},
      {bad_format, "format mismatch"},     {extent, "codedExtent"},
      {setup_mismatch, "setup mismatch"},  {too_many_refs, "ref count"},
      {ref_range, "ref slot range"},       {ref_dup, "duplicate ref slot"},
      {no_plane_mem, "plane without mem"},
   };
   for (unsigned i = 0; i < ARRAY_SIZE(rejected); i++) {
      CHECK(panvk_video_decode_record_result(rejected[i].record) ==
               PANVK_VIDEO_DEC_RECORD_ERROR,
            "%s reports %u, want ERROR", rejected[i].name,
            panvk_video_decode_record_result(rejected[i].record));
   }
   CHECK(panvk_video_decode_record_result(good) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "the good frame after the rejections reports %u, want COMPLETE",
         panvk_video_decode_record_result(good));
   CHECK(stats.submit_calls == 1u, "%u submits, want 1", stats.submit_calls);

   other_format->pan->vk.format = old_format;
   plain->pan->video.valid = saved_valid;
   noplane->pan->planes[1] = saved_plane;

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* Unbound session and malformed translated parameters                 */
/* ------------------------------------------------------------------ */

static void
test_unbound_and_bad_params(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   VkVideoSessionKHR session;
   const struct panvk_video_cmd_decode *unbound, *bad_params;
   struct panvk_video_session *sobj;
   struct panvk_video_queue *saved_queue;
   void *saved_dec;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);
   sobj = session_object(session);

   /* Call the frame entry directly after binding/resetting the session so the
    * worker's BEGIN_CODING record cannot restore the queue pointer during the
    * run. */
   CHECK(panvk_video_decode_begin(&queue, sobj) == 0,
         "decode_begin failed");
   CHECK(panvk_video_decode_control(
            &queue, sobj, VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR, 0) == 0,
         "decode_control RESET failed");

   /* A session whose queue field does not match the executing queue is
    * refused. */
   cmd = cmd_buffer_new();
   unbound = cmd_decode(cmd, &src.blob, &fb);
   saved_queue = sobj->queue;
   saved_dec = sobj->dec;
   sobj->queue = NULL;
   CHECK(panvk_video_decode_frame(&queue, sobj, unbound) == 0,
         "the unbound frame call fails");
   sobj->queue = saved_queue;
   CHECK(panvk_video_decode_record_result(unbound) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "an unbound session frame reports %u, want ERROR",
         panvk_video_decode_record_result(unbound));
   CHECK(stats.submit_calls == 0u, "%u submits, want 0", stats.submit_calls);
   cmd_buffer_destroy(cmd);

   /* A session without decoder storage is also unbound. */
   cmd = cmd_buffer_new();
   unbound = cmd_decode(cmd, &src.blob, &fb);
   sobj->dec = NULL;
   CHECK(panvk_video_decode_frame(&queue, sobj, unbound) == 0,
         "the dec==NULL frame call fails");
   sobj->dec = saved_dec;
   CHECK(panvk_video_decode_record_result(unbound) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "a session without decoder storage reports %u, want ERROR",
         panvk_video_decode_record_result(unbound));
   CHECK(stats.submit_calls == 0u, "%u submits, want 0", stats.submit_calls);
   cmd_buffer_destroy(cmd);

   /* The translated header is present but describes no picture block. */
   cmd = cmd_buffer_new();
   bad_params = cmd_decode(cmd, &src.blob, &fb);
   {
      struct panvk_video_cmd_decode *mutable_decode =
         (struct panvk_video_cmd_decode *)(uintptr_t)bad_params;
      struct panvk_video_dec_params *params =
         (struct panvk_video_dec_params *)mutable_decode->translated.data;
      params->pic_bytes = 0u;
   }
   CHECK(panvk_video_decode_frame(&queue, sobj, bad_params) == 0,
         "the malformed parameter frame call fails");
   CHECK(panvk_video_decode_record_result(bad_params) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "a frame with pic_bytes 0 reports %u, want ERROR",
         panvk_video_decode_record_result(bad_params));
   CHECK(stats.submit_calls == 0u, "%u submits, want 0", stats.submit_calls);
   cmd_buffer_destroy(cmd);

   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* Decoder glue API guards (panvk_video_core.cpp)                      */
/* ------------------------------------------------------------------ */

static void
test_dec_glue_api_guards(void)
{
   static const struct panvk_video_dec_names names = {
      .create = "test-create",
      .destroy = "test-destroy",
      .end = "test-end",
      .object = "test-object",
   };
   const size_t size = panvk_video_dec_object_size();
   void *storage = calloc(1, size);
   uint32_t slot = 0;
   uint64_t wait = 0, out_size = 0, out_va = 0;
   void *block = NULL;
   struct panvk_video_dec_outcome out;

   CHECK(storage != NULL, "no host memory for the decoder object");
   if (storage == NULL)
      return;

   CHECK(panvk_video_dec_object_create(NULL, &fake_host, NULL, NULL,
                                       VCORE_C_CODEC_H264, 176u, 144u,
                                       DXGIF_NV12, &names) == -1,
         "object_create accepted a NULL storage");
   CHECK(panvk_video_dec_object_create(storage, NULL, NULL, NULL,
                                       VCORE_C_CODEC_H264, 176u, 144u,
                                       DXGIF_NV12, &names) == -1,
         "object_create accepted a NULL host");
   CHECK(panvk_video_dec_object_create(storage, &fake_host, NULL, NULL,
                                       VCORE_C_CODEC_H264, 176u, 144u,
                                       DXGIF_NV12, NULL) == -1,
         "object_create accepted NULL names");
   /* 未建成的对象没有作业槽码流块（可观察行为，取代读取内部 built 标志）。 */
   CHECK(panvk_video_dec_slot_stream(storage, 0, &block, &out_size, &out_va) ==
            -1 && block == NULL,
         "an unbuilt object exposes a slot stream");
   panvk_video_dec_object_destroy(NULL);
   CHECK(panvk_video_dec_object_rebind(NULL, NULL, NULL) == -EINVAL,
         "object_rebind accepted NULL storage");
   CHECK(panvk_video_dec_object_rebuild(NULL) == -1,
         "object_rebuild accepted NULL storage");
   CHECK(panvk_video_dec_object_rebuild(storage) == -1,
         "object_rebuild accepted an unbuilt object");

   CHECK(panvk_video_dec_pick_slot(NULL, &slot, &wait) == -1,
         "pick_slot accepted NULL storage");
   CHECK(panvk_video_dec_pick_slot(storage, NULL, &wait) == -1,
         "pick_slot accepted NULL out_slot");
   CHECK(panvk_video_dec_pick_slot(storage, &slot, NULL) == -1,
         "pick_slot accepted NULL out_wait_fence");
   CHECK(panvk_video_dec_slot_stream(NULL, 0, &block, &out_size, &out_va) == -1,
         "slot_stream accepted NULL storage");
   CHECK(panvk_video_dec_slot_stream(storage, 0, NULL, &out_size, &out_va) == -1,
         "slot_stream accepted NULL out_block");
   CHECK(panvk_video_dec_slot_stream(storage, 0, &block, NULL, &out_va) == -1,
         "slot_stream accepted NULL out_size");
   CHECK(panvk_video_dec_slot_stream(storage, 0, &block, &out_size, NULL) == -1,
         "slot_stream accepted NULL out_va");
   CHECK(panvk_video_dec_surface_set_luma(NULL, 0, 0) == -EINVAL,
         "surface_set_luma accepted NULL storage");
   CHECK(panvk_video_dec_test_surface_luma(NULL, 0, &wait) == -1,
         "test_surface_luma accepted NULL storage");
   CHECK(panvk_video_dec_test_surface_luma(storage, 0, NULL) == -1,
         "test_surface_luma accepted NULL out_luma");

   out.result = 123;
   CHECK(panvk_video_dec_end_frame(NULL, NULL, NULL, &out) == -1,
         "end_frame accepted NULL storage");
   CHECK(out.result == VCORE_C_DEC_FAILED,
         "end_frame left result %d, want VCORE_C_DEC_FAILED (%d)", out.result,
         (int)VCORE_C_DEC_FAILED);

   CHECK(panvk_video_dec_object_create(
            storage, &fake_host,
            (void *)(uintptr_t)PANVK_VIDEO_ROLE_SHADOW_MAIN,
            (void *)(uintptr_t)PANVK_VIDEO_ROLE_SHADOW_MAIN,
            VCORE_C_CODEC_H264, 176u, 144u, DXGIF_NV12, &names) == 0,
         "object_create failed for H.264 176x144");
   /* 建成的对象交出作业槽 0 的码流块（可观察生命周期，取代读取内部 built）。 */
   block = NULL;
   out_size = 0;
   out_va = 0;
   CHECK(panvk_video_dec_slot_stream(storage, 0, &block, &out_size, &out_va) ==
            0 && block != NULL && out_size > 0,
         "the created object does not expose its slot 0 stream");
   CHECK(panvk_video_dec_pick_slot(storage, NULL, &wait) == -1,
         "pick_slot accepted NULL out_slot on a built object");
   CHECK(panvk_video_dec_slot_stream(storage, 0, NULL, &out_size, &out_va) == -1,
         "slot_stream accepted NULL out_block on a built object");
   CHECK(panvk_video_dec_surface_set_luma(storage, 1u << 20, 0) == -EINVAL,
         "surface_set_luma accepted an out-of-range surface index");
   panvk_video_dec_object_destroy(storage);
   free(storage);
}

/* ------------------------------------------------------------------ */
/* 码流缓冲 Clean：Type 3 触发 CLEAN + 设备 flush，Type 0 不映射        */
/* ------------------------------------------------------------------ */

enum panvk_video_decode_stream_sync_op {
   PANVK_VIDEO_DECODE_STREAM_SYNC_CLEAN = 0,
   PANVK_VIDEO_DECODE_STREAM_SYNC_FLUSH,
};

typedef void (*panvk_video_decode_stream_sync_fn)(
   const struct panvk_buffer *buffer, uint64_t offset, uint64_t bytes,
   enum panvk_video_decode_stream_sync_op op);

typedef int (*panvk_video_b10_block_create_fn)(
   struct panvk_device *device, uint64_t bytes,
   struct panvk_video_gpu_block **out_block, uint32_t *out_alloc,
   uint64_t *out_size, uint64_t *out_va);
typedef void (*panvk_video_b10_block_destroy_fn)(
   struct panvk_device *device, struct panvk_video_gpu_block **io_block,
   bool keep_va);
typedef struct panvk_video_gpu *(*panvk_video_decode_gpu_get_fn)(
   struct panvk_video_queue *queue);

extern "C" {
void
panvk_video_decode_test_stream_sync(panvk_video_decode_stream_sync_fn fn);
void
panvk_video_decode_test_gpu_get(panvk_video_decode_gpu_get_fn fn);
void
panvk_video_b10_test_block_hooks(panvk_video_b10_block_create_fn create,
                                 panvk_video_b10_block_destroy_fn destroy);
uint64_t
panvk_video_b10_surface_bytes(uint32_t width, uint32_t height);
}

static uint32_t fake_mmap_calls;
static uint32_t fake_gpu_get_calls;
static uint8_t fake_map_mem[65536];

static void *
fake_bo_mmap(struct pan_kmod_bo *bo, off_t bo_offset, size_t size, int prot,
             int flags, void *host_addr)
{
   (void)bo;
   (void)bo_offset;
   (void)prot;
   (void)flags;
   (void)host_addr;
   fake_mmap_calls++;
   return size <= sizeof(fake_map_mem) ? (void *)fake_map_mem : MAP_FAILED;
}

static struct panvk_video_gpu *
fake_decode_gpu_get(struct panvk_video_queue *queue)
{
   (void)queue;
   fake_gpu_get_calls++;
   return NULL;
}

static struct pan_kmod_ops fake_bo_ops;

static struct {
   uint32_t clean_calls;
   uint32_t flush_calls;
   const struct panvk_device_memory *mem;
   uint64_t offset;
   uint64_t bytes;
} stream_sync_log;

static void
fake_decode_stream_sync(const struct panvk_buffer *buffer, uint64_t offset,
                        uint64_t bytes,
                        enum panvk_video_decode_stream_sync_op op)
{
   if (op == PANVK_VIDEO_DECODE_STREAM_SYNC_CLEAN) {
      stream_sync_log.clean_calls++;
      stream_sync_log.mem = buffer != NULL ? buffer->mem : NULL;
      stream_sync_log.offset = offset;
      stream_sync_log.bytes = bytes;
   } else {
      stream_sync_log.flush_calls++;
   }
}

struct test_src_buffer {
   struct panvk_buffer buffer;
   struct panvk_device_memory mem;
   struct pan_kmod_bo bo;
};

/* 走一帧的执行路径（码流拷贝换成真实路径，故 Clean/直拷在 gpu_get 之前执行）。
 * flags 是码流 BO 的位；mem_offset 是缓冲在 BO 内的偏移；src_offset 是本帧
 * srcBufferOffset；bo_size 是 BO 的字节数。fill/fill_size 非空时把源码流字节放到
 * fake_map_mem 的 off 处（其余填 0x5A，填充区清零）供直拷核对；out_result 收到记录
 * 的执行结局；out_match 收到码流块前 stream_bytes 字节是否与 fill 逐字节相同。
 * 返回 run() 的结果。 */
static int
run_src_clean_frame(uint32_t flags, uint64_t mem_offset, uint64_t src_offset,
                    uint64_t bo_size, uint32_t *out_stream_bytes,
                    const uint8_t *fill, uint32_t fill_size,
                    uint32_t *out_result, bool *out_match)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_decode *decode;
   VkVideoSessionKHR session;
   static struct test_src_buffer sbuf;
   struct panvk_video_dec_params *params;
   int ret;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   decode = (struct panvk_video_cmd_decode *)panvk_video_cmd_record_payload(
      cmd->records.head->next->next);
   params = (struct panvk_video_dec_params *)decode->translated.data;

   memset(&sbuf, 0, sizeof(sbuf));
   vk_object_base_init(&offline->dev.vk, &sbuf.buffer.vk.base,
                       VK_OBJECT_TYPE_BUFFER);
   sbuf.bo.size = bo_size;
   sbuf.bo.refcnt = 1;
   sbuf.bo.flags = (uint32_t)flags;
   sbuf.bo.dev = &fake_kmod;
   sbuf.mem.bo = &sbuf.bo;
   sbuf.buffer.mem = &sbuf.mem;
   sbuf.buffer.mem_offset = mem_offset;
   decode->src_buffer = panvk_buffer_to_handle(&sbuf.buffer);
   decode->src_offset = src_offset;
   if (out_stream_bytes != NULL)
      *out_stream_bytes = params->stream_bytes;

   memset(fake_map_mem, 0x5A, sizeof(fake_map_mem));
   if (fill != NULL && fill_size != 0u) {
      const uint64_t off = mem_offset + src_offset;
      if (off <= sizeof(fake_map_mem) && fill_size <= sizeof(fake_map_mem) - off) {
         memset(fake_map_mem + off, 0, fill_size);
         memcpy(fake_map_mem + off, fill, fill_size);
      }
   }

   memset(&stream_sync_log, 0, sizeof(stream_sync_log));
   memset(&fake_bo_ops, 0, sizeof(fake_bo_ops));
   fake_bo_ops.bo_mmap = fake_bo_mmap;
   fake_kmod.ops = &fake_bo_ops;
   fake_mmap_calls = 0;
   fake_gpu_get_calls = 0;
   panvk_video_decode_test_stream_sync(fake_decode_stream_sync);
   panvk_video_decode_test_gpu_get(fake_decode_gpu_get);
   /* 清掉测试码流替身：走真实拷贝路径（Clean/直拷在取内部 GPU 队列之前）。 */
   panvk_video_decode_test_stream(NULL, 0u);

   ret = run(cmd);

   if (out_result != NULL)
      *out_result = panvk_video_decode_record_result(decode);
   if (out_match != NULL) {
      bool match = false;

      if (fill != NULL && fill_size != 0u) {
         for (uint32_t slot = 0; slot < 4u && !match; slot++) {
            void *blk = NULL;
            uint64_t bsz = 0, bva = 0;

            if (panvk_video_dec_slot_stream(session_object(session)->dec, slot,
                                            &blk, &bsz, &bva) == 0 &&
                blk != NULL) {
               const uint8_t *bc = (const uint8_t *)panvk_video_gpu_block_cpu(
                  (const struct panvk_video_gpu_block *)blk);

               if (bc != NULL && memcmp(bc, fill, fill_size) == 0)
                  match = true;
            }
         }
      }
      *out_match = match;
   }

   panvk_video_decode_test_stream_sync(NULL);
   panvk_video_decode_test_gpu_get(NULL);
   fake_kmod.ops = NULL;
   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
   return ret;
}

static void
test_src_buffer_cache_clean(void)
{
   uint32_t stream_bytes = 0;
   uint32_t result = 0;
   const uint64_t mem_offset = 64u;
   const uint64_t src_offset = 16u;
   const uint64_t bo_size = 80u + 2048u;

   /* Type 3（WB_MMAP | WB_MMAP_COHERENT）：mmap 一次、CLEAN 一次、设备 flush 一次，
    * 范围按 BO 尾夹取；偏移含内存对象内的绑定偏移。仍走内部 GPU 队列回退。 */
   CHECK(run_src_clean_frame(PAN_KMOD_BO_FLAG_WB_MMAP |
                                PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT,
                             mem_offset, src_offset, bo_size, &stream_bytes,
                             NULL, 0u, &result, NULL) == 0,
         "Type 3: the segment fails");
   CHECK(fake_gpu_get_calls == 1u,
         "Type 3: %u GPU queue gets, want 1", fake_gpu_get_calls);
   CHECK(result == PANVK_VIDEO_DEC_RECORD_ERROR,
         "Type 3: record result %u, want ERROR", result);
   {
      const uint64_t off = mem_offset + src_offset;
      const uint64_t clipped = stream_bytes < bo_size - off ? stream_bytes
                                                            : bo_size - off;

      CHECK(fake_mmap_calls == 1u, "Type 3: %u mmaps, want 1", fake_mmap_calls);
      CHECK(stream_sync_log.clean_calls == 1u,
            "Type 3: %u CLEAN calls, want 1", stream_sync_log.clean_calls);
      CHECK(stream_sync_log.flush_calls == 1u,
            "Type 3: %u device flush calls, want 1",
            stream_sync_log.flush_calls);
      CHECK(stream_sync_log.mem != NULL && stream_sync_log.mem->bo != NULL,
            "Type 3: CLEAN has no buffer memory");
      CHECK(stream_sync_log.offset == off,
            "Type 3: CLEAN offset is %" PRIu64 ", want %" PRIu64,
            stream_sync_log.offset, off);
      CHECK(stream_sync_log.bytes == clipped,
            "Type 3: CLEAN bytes %" PRIu64 ", want clipped %" PRIu64,
            stream_sync_log.bytes, clipped);
   }

   /* Type 0（NO_MMAP）：不 mmap、不做 CLEAN、也不 flush，仍回退 GPU 队列。 */
   CHECK(run_src_clean_frame(PAN_KMOD_BO_FLAG_NO_MMAP, 0u, 0u, 4096u,
                             &stream_bytes, NULL, 0u, &result, NULL) == 0,
         "Type 0: the segment fails");
   CHECK(fake_mmap_calls == 0u, "Type 0 NO_MMAP: %u mmaps, want 0",
         fake_mmap_calls);
   CHECK(fake_gpu_get_calls == 1u,
         "Type 0 NO_MMAP: %u GPU queue gets, want 1", fake_gpu_get_calls);
   CHECK(result == PANVK_VIDEO_DEC_RECORD_ERROR,
         "Type 0 NO_MMAP: record result %u, want ERROR", result);
   CHECK(stream_sync_log.clean_calls == 0u,
         "Type 0 NO_MMAP: %u CLEAN calls, want 0",
         stream_sync_log.clean_calls);
   CHECK(stream_sync_log.flush_calls == 0u,
         "Type 0 NO_MMAP: %u flush calls, want 0",
         stream_sync_log.flush_calls);

   /* Type 2（WB_MMAP 无 COHERENT）：不做 CLEAN，但设备 flush 仍做（清出应用显式
    * flush 的排队条目），仍回退 GPU 队列。 */
   CHECK(run_src_clean_frame(PAN_KMOD_BO_FLAG_WB_MMAP, 0u, 0u, 4096u,
                             &stream_bytes, NULL, 0u, &result, NULL) == 0,
         "Type 2: the segment fails");
   CHECK(fake_mmap_calls == 0u, "Type 2: %u mmaps, want 0", fake_mmap_calls);
   CHECK(fake_gpu_get_calls == 1u,
         "Type 2: %u GPU queue gets, want 1", fake_gpu_get_calls);
   CHECK(result == PANVK_VIDEO_DEC_RECORD_ERROR,
         "Type 2: record result %u, want ERROR", result);
   CHECK(stream_sync_log.clean_calls == 0u,
         "Type 2: %u CLEAN calls, want 0", stream_sync_log.clean_calls);
   CHECK(stream_sync_log.flush_calls == 1u,
         "Type 2: %u flush calls, want 1", stream_sync_log.flush_calls);
}

/* WC 可映射码流（flags 无 NO_MMAP 且无 WB_MMAP）：CPU 直拷进作业槽码流块，
 * 不碰内部 GPU 队列、不做缓存维护，字节逐一相等且本帧 COMPLETE；BO 太大导致
 * mmap 失败、NO_MMAP 与 WB_MMAP 仍回退原路径。 */
static void
test_src_buffer_wc_cpu_copy(void)
{
   struct frame_source src;
   uint32_t stream_bytes = 0;
   uint32_t result = PANVK_VIDEO_DEC_RECORD_NONE;
   const uint64_t mem_offset = 64u;
   const uint64_t src_offset = 16u;
   const uint64_t off = mem_offset + src_offset;
   uint64_t bo_size;
   bool match = false;

   frame_h264(&src, 0u);
   bo_size = off + ((uint64_t)src.stream_bytes + 64u);
   CHECK(bo_size <= sizeof(fake_map_mem), "WC test BO %" PRIu64 " too large",
         bo_size);

   CHECK(run_src_clean_frame(0u, mem_offset, src_offset, bo_size,
                             &stream_bytes, src.stream, src.stream_bytes,
                             &result, &match) == 0,
         "WC: the segment fails");
   CHECK(stream_bytes == src.stream_bytes,
         "WC: stream bytes %u, want %u", stream_bytes, src.stream_bytes);
   CHECK(fake_mmap_calls == 1u, "WC: %u mmaps, want 1", fake_mmap_calls);
   CHECK(fake_gpu_get_calls == 0u, "WC: %u GPU queue gets, want 0",
         fake_gpu_get_calls);
   CHECK(stream_sync_log.clean_calls == 0u && stream_sync_log.flush_calls == 0u,
         "WC: %u CLEAN / %u flush calls, want 0/0",
         stream_sync_log.clean_calls, stream_sync_log.flush_calls);
   CHECK(result == PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "WC: record result %u, want COMPLETE", result);
   CHECK(match, "WC: stream block bytes differ from the source");

   /* flags 仍是 WC，但 BO 大于假映射区让 mmap 返回 MAP_FAILED：无缝回退 GPU 队列。 */
   CHECK(run_src_clean_frame(0u, mem_offset, src_offset,
                             sizeof(fake_map_mem) + 4096u, &stream_bytes,
                             NULL, 0u, &result, NULL) == 0,
         "WC mmap fail: the segment fails");
   CHECK(fake_mmap_calls == 1u, "WC mmap fail: %u mmaps, want 1",
         fake_mmap_calls);
   CHECK(fake_gpu_get_calls == 1u,
         "WC mmap fail: %u GPU queue gets, want 1", fake_gpu_get_calls);
   CHECK(result == PANVK_VIDEO_DEC_RECORD_ERROR,
         "WC mmap fail: record result %u, want ERROR", result);
}

/* ------------------------------------------------------------------ */
/* 10 位：帧实际尺寸的紧凑面与参考跳过 SetLuma / map32                  */
/* ------------------------------------------------------------------ */

static struct {
   uint64_t bytes[4];
   uint32_t created;
   uint32_t destroyed;
} fake_b10_blocks;

static int
fake_b10_create(struct panvk_device *device, uint64_t bytes,
                struct panvk_video_gpu_block **out_block, uint32_t *out_alloc,
                uint64_t *out_size, uint64_t *out_va)
{
   struct panvk_video_gpu_block *block;

   (void)device;
   if (fake_b10_blocks.created >= ARRAY_SIZE(fake_b10_blocks.bytes))
      return -1;
   block = (struct panvk_video_gpu_block *)calloc(1, sizeof(*block));
   if (block == NULL)
      return -1;
   block->size = bytes;
   block->va = 0x30000000ull +
               (uint64_t)fake_b10_blocks.created * 0x1000000ull;
   block->alloc = fake_b10_blocks.created + 1u;
   fake_b10_blocks.bytes[fake_b10_blocks.created++] = bytes;
   *out_block = block;
   if (out_alloc != NULL)
      *out_alloc = block->alloc;
   if (out_size != NULL)
      *out_size = block->size;
   if (out_va != NULL)
      *out_va = block->va;
   return 0;
}

static void
fake_b10_destroy(struct panvk_device *device,
                 struct panvk_video_gpu_block **io_block, bool keep_va)
{
   (void)device;
   (void)keep_va;
   if (io_block == NULL || *io_block == NULL)
      return;
   fake_b10_blocks.destroyed++;
   free(*io_block);
   *io_block = NULL;
}

static void
cleanup_compact_blocks(struct panvk_video_session *session)
{
   uint32_t i;

   if (session == NULL || session->compact == NULL)
      return;
   for (i = 0; i < PANVK_VIDEO_SURFACE_COUNT; i++) {
      if (session->compact[i] != NULL)
         fake_b10_destroy(NULL, &session->compact[i], false);
   }
}

static void
set_p010_image_extent(struct test_image *img, uint64_t gpu_base)
{
   img->mem->addr.dev = gpu_base;
}

static void
test_b10_prepare_uses_image_extent_not_max_coded(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   const struct panvk_video_cmd_decode *decode;
   struct panvk_video_session *sess;
   VkVideoSessionKHR session;
   struct VfmtLayout surf;
   uint32_t luma = 0, chroma = 0, stride = 0, aligned = 0, compact = 0, dxgi = 0;
   uint64_t small_bytes;
   uint64_t full_bytes;

   env_init();
   memset(&fake_b10_blocks, 0, sizeof(fake_b10_blocks));
   panvk_video_b10_test_block_hooks(fake_b10_create, fake_b10_destroy);

   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, true);
   session = session_new(&pc, 8192u, 4352u);
   dst = image_new(VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16,
                   416u, 240u, 1u);
   set_p010_image_extent(dst, 0x20000000ull);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   decode = cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "10-bit prepare: the segment fails");
   panvk_video_decode_test_target(&luma, &chroma, &stride, &aligned, &compact,
                                  &dxgi);
   memset(&surf, 0, sizeof(surf));
   vfmtComputeLayout(vfmtGetInfo(DXGIF_P010), 416u, 240u, 1, 1, &surf);
   small_bytes = panvk_video_b10_surface_bytes(416u, 240u);
   full_bytes = panvk_video_b10_surface_bytes(8192u, 4352u);

   CHECK(compact == 1u, "10-bit prepare: target compact is %u, want 1",
         compact);
   CHECK(dxgi == (uint32_t)DXGIF_P010, "10-bit prepare: target dxgi %u",
         dxgi);
   CHECK(stride == (uint32_t)surf.compact_pitch,
         "10-bit prepare: target stride %u, want image-extent pitch %u",
         stride, (unsigned)surf.compact_pitch);
   CHECK(aligned == surf.aligned_height,
         "10-bit prepare: target aligned height %u, want image-extent %u",
         aligned, surf.aligned_height);
   CHECK(fake_b10_blocks.created == 1u,
         "10-bit prepare: %u compact blocks created, want 1",
         fake_b10_blocks.created);
   if (fake_b10_blocks.created >= 1u) {
      CHECK(fake_b10_blocks.bytes[0] == small_bytes,
            "10-bit prepare: compact bytes %" PRIu64 ", want image-extent %"
            PRIu64 " (not maxCoded %" PRIu64 ")",
            fake_b10_blocks.bytes[0], small_bytes, full_bytes);
      CHECK(fake_b10_blocks.bytes[0] != full_bytes,
            "10-bit prepare: compact surface allocated for maxCodedExtent");
   }
   (void)decode;

   sess = session_object(session);
   cleanup_compact_blocks(sess);
   panvk_video_b10_test_block_hooks(NULL, NULL);
   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

static void
mutate_frame_pic(struct panvk_video_cmd_decode *decode, uint8_t curr_entry,
                 uint8_t bit_depth_minus8)
{
   struct panvk_video_dec_params *params =
      (struct panvk_video_dec_params *)decode->translated.data;
   DXVA_PicParams_H264 *pic = (DXVA_PicParams_H264 *)panvk_video_dec_params_at(
      params, panvk_video_dec_params_pic_offset(params));

   pic->CurrPic.bPicEntry = curr_entry;
   pic->bit_depth_luma_minus8 = bit_depth_minus8;
   pic->bit_depth_chroma_minus8 = bit_depth_minus8;
}

static void
test_b10_refs_skip_set_luma_and_map32(void)
{
   struct profile_case pc;
   struct frame_source src0, src1;
   struct frame_bindings fb0, fb1;
   struct test_image *dst, *ref;
   struct panvk_video_cmd_buffer *cmd;
   const struct panvk_video_cmd_decode *decode0, *decode1;
   struct panvk_video_session *sess;
   VkVideoSessionKHR session;
   uint32_t ref_luma32 = 0, ref_chroma32 = 0;
   uint64_t table_luma = 0;

   env_init();
   memset(&fake_b10_blocks, 0, sizeof(fake_b10_blocks));
   panvk_video_b10_test_block_hooks(fake_b10_create, fake_b10_destroy);

   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, true);
   session = session_new(&pc, 416u, 240u);
   dst = image_new(VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16,
                   416u, 240u, 1u);
   ref = image_new(VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16,
                   416u, 240u, 1u);
   set_p010_image_extent(dst, 0x20000000ull);
   set_p010_image_extent(ref, 0x24000000ull);
   image_expected_address(ref, 0u, &ref_luma32, &ref_chroma32);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);

   /* 帧 0：写入表面表项 5（紧凑面槽 5），后续帧 5 作参考。 */
   frame_h264(&src0, 0u);
   fb0 = bindings_simple(dst, 5);
   decode0 = cmd_decode(cmd, &src0.blob, &fb0);
   mutate_frame_pic((struct panvk_video_cmd_decode *)decode0, 5u, 2u);

   /* 帧 1：setup 槽 6，参考槽 5 指向应用 P010 参考图。 */
   frame_h264(&src1, 0u);
   fb1 = bindings_simple(dst, 6);
   fb1.ref_count = 1u;
   fb1.refs[0].slot = 5;
   fb1.refs[0].image = ref;
   decode1 = cmd_decode(cmd, &src1.blob, &fb1);
   mutate_frame_pic((struct panvk_video_cmd_decode *)decode1, 7u, 2u);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src0.stream, src0.stream_bytes);
   panvk_video_decode_test_stream_sync(NULL);

   /* 参考槽地址在帧 1 的校验之后只走 dst 的平面映射：dst 两平面共用一个内存对象
    * （只映射一次），参考图在另一个内存对象上、修复后不再映射（map32 只增加 1，
    * 修前会把参考也映射成第 2 次），也不做 SetLuma。 */
   CHECK(run(cmd) == 0, "10-bit refs: the segment fails");
   CHECK(fake_map32_calls == 1u,
         "10-bit refs: %u map32 calls, want 1 (only dst memory; refs skipped)",
         fake_map32_calls);

   /* 转换失败一侧：紧凑面转 P010 由 dec_sink_convert 转交 panvk_video_b10_convert；
    * 本用例的假紧凑块没有内存对象，转换在"没有 GPU 地址"处回 -1，公共层把这一帧
    * 报 FAILED（stage "P010"）→ 记录的执行结局是 ERROR（帧已提交，紧凑面与参考
    * 仍然有效）。dec_sink_convert 恒回 0 时两帧都会报 COMPLETE。 */
   CHECK(panvk_video_decode_record_result(decode0) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "10-bit refs: frame 0 reports %u, want ERROR (the P010 conversion "
         "failed)", panvk_video_decode_record_result(decode0));
   CHECK(panvk_video_decode_record_result(decode1) ==
            PANVK_VIDEO_DEC_RECORD_ERROR,
         "10-bit refs: frame 1 reports %u, want ERROR (the P010 conversion "
         "failed)", panvk_video_decode_record_result(decode1));
   CHECK(stats.submit_calls == 2u,
         "10-bit refs: %u submits, want 2 (the conversion failure comes after "
         "the submit)", stats.submit_calls);

   sess = session_object(session);
   if (panvk_video_dec_test_surface_luma(sess->dec, 5u, &table_luma) == 0) {
      CHECK(table_luma == 0x30000000u,
            "10-bit refs: surface table entry 5 is 0x%" PRIx64
            ", want compact luma 0x30000000 (SetLuma must not overwrite)",
            table_luma);
      CHECK(table_luma != (uint64_t)ref_luma32,
            "10-bit refs: surface table entry 5 was overwritten with P010 ref "
            "luma 0x%x",
            ref_luma32);
   } else {
      /* 帧 0 若因 10 位流不完整未进表，仍要保证参考的 P010 地址没被写进去。 */
      CHECK(false, "10-bit refs: surface table has no entry 5 after frame 0");
   }

   /* 再走一次结束帧，直接看公共层交回的结局（panvk_video_dec_end_frame 的 out）：
    * P010 转换失败时 result 不是 OK（0）、stage 是 "P010"；dec_sink_convert 恒回 0
    * 时这两项分别是 OK 与空串。 */
   {
      const struct panvk_video_dec_params *params =
         (const struct panvk_video_dec_params *)decode1->translated.data;
      const uint64_t slice_bytes =
         (uint64_t)params->slice_size * params->slice_count;
      uint8_t *slices = (uint8_t *)malloc((size_t)slice_bytes);
      struct panvk_video_dec_frame in;
      struct panvk_video_dec_target target;
      struct panvk_video_dec_outcome outcome;

      CHECK(slices != NULL, "10-bit refs: no host memory for the slice copy");
      if (slices != NULL) {
         memcpy(slices,
                panvk_video_dec_params_at(
                   params, panvk_video_dec_params_slice_offset(params)),
                (size_t)slice_bytes);
         memset(&in, 0, sizeof in);
         in.slot = stats.last_slot;
         in.frame = stats.last_frame + 1u;
         in.stream_bytes = params->stream_bytes;
         in.slice_cap = params->slice_count;
         in.pic = panvk_video_dec_params_at(
            params, panvk_video_dec_params_pic_offset(params));
         in.pic_bytes = params->pic_bytes;
         in.qm = params->qm_bytes != 0u
                    ? panvk_video_dec_params_at(
                         params, panvk_video_dec_params_qm_offset(params))
                    : NULL;
         in.qm_bytes = params->qm_bytes;
         in.slices = slices;
         in.slice_size = params->slice_size;
         in.slice_count = params->slice_count;
         in.av1_tile_size_bytes = params->av1_tile_size_bytes;

         memset(&target, 0, sizeof target);
         panvk_video_decode_test_target(&target.luma, &target.chroma,
                                        &target.stride, &target.aligned_height,
                                        &target.compact, &target.dxgi);
         memset(&outcome, 0, sizeof outcome);
         CHECK(panvk_video_dec_end_frame(sess->dec, &in, &target, &outcome) == 0,
               "10-bit refs: the end-frame outcome call fails");
         CHECK(outcome.result != 0,
               "10-bit refs: the end frame reports result %d, want a failure "
               "(the P010 conversion failed)",
               (int)outcome.result);
         CHECK(strcmp(outcome.stage, "P010") == 0,
               "10-bit refs: the end frame reports stage \"%s\", want \"P010\"",
               outcome.stage);
         free(slices);
      }
   }

   cleanup_compact_blocks(sess);
   panvk_video_b10_test_block_hooks(NULL, NULL);
   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 帧号与提交后的 CPU 等待（dec_next_frame 与 op_bindings_wait）        */
/* ------------------------------------------------------------------ */

/* 两帧连续的帧号差 1、每次提交之后在主场台上 CPU 等到本帧栅栏：帧号由
 * panvk_video_decode.c 的 dec_next_frame 给、点与角色由 op_bindings_wait 传给下面。 */
static void
test_frame_numbers_and_submit_wait(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   const struct panvk_video_cmd_decode *decode;
   VkVideoSessionKHR session;
   uint32_t frame1 = 0, frame2 = 0;
   uint32_t waits1 = 0, waits2 = 0;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   fb = bindings_simple(dst, 0);
   cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "the first frame fails");
   decode = (const struct panvk_video_cmd_decode *)panvk_video_cmd_record_payload(
      cmd->records.head->next->next);
   CHECK(panvk_video_decode_record_result(decode) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "the first frame result is %u, want COMPLETE",
         panvk_video_decode_record_result(decode));
   CHECK(stats.submit_calls == 1u, "%u submits after the first frame, want 1",
         stats.submit_calls);
   frame1 = stats.last_frame;
   waits1 = stats.wait_calls;
   /* 帧号在整个测试进程里递增，第一帧没有可写的常量帧号；判据放在第二帧的
    * frame2 == frame1 + 1 上，这里不再留一条恒真的前置。 */
   CHECK(waits1 == 1u && stats.last_wait_point == 1u &&
            stats.last_wait_node ==
               (void *)(uintptr_t)PANVK_VIDEO_ROLE_SHADOW_MAIN,
         "the first frame performed %u wait(s) on node %p point %llu (want 1 on "
         "SHADOW_MAIN at 1)",
         waits1, stats.last_wait_node, (unsigned long long)stats.last_wait_point);

   cmd_buffer_destroy(cmd);

   /* 第二帧：同一会话（不再 RESET），日志里的帧号与提交的帧号都是递增的。 */
   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 1);
   {
      const struct panvk_video_cmd_decode *decode2 =
         cmd_decode(cmd, &src.blob, &fb);

      /* 第二帧换一个表面号（0 已经由上一帧作当前帧写过），避免同一号在未重置的
       * 解码器上按同一份 POC 再解一次。 */
      mutate_frame_pic((struct panvk_video_cmd_decode *)decode2, 1u, 0u);
   }
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "the second frame fails");
   decode = (const struct panvk_video_cmd_decode *)panvk_video_cmd_record_payload(
      cmd->records.head->next);
   CHECK(panvk_video_decode_record_result(decode) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "the second frame result is %u, want COMPLETE",
         panvk_video_decode_record_result(decode));
   CHECK(stats.submit_calls == 2u, "%u submits after two frames, want 2",
         stats.submit_calls);
   frame2 = stats.last_frame;
   waits2 = stats.wait_calls;
   CHECK(frame2 == frame1 + 1u,
         "the consecutive frame numbers are %u then %u, want a step of 1", frame1,
         frame2);
   CHECK(waits2 == waits1 + 1u && stats.last_wait_point == 2u,
         "the second frame carried %u wait(s) (total %u) at point %llu, want one "
         "more at 2",
         waits2 - waits1, waits2, (unsigned long long)stats.last_wait_point);

   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 作业槽全忙时的 CPU 等待（op_cpu_wait 的转发与返回值）               */
/* ------------------------------------------------------------------ */

/* 四个作业槽（JOB_SLOT_COUNT）都忙之后，选槽之前先 CPU 等最早完成的一槽：公共层的
 * VideoCoreDecPickSlot 经 op_cpu_wait 等主上下文的作业栅栏。等待成功时这一帧照常
 * 提交（记 COMPLETE）；等待失败时本帧不提交、记录的执行结局不是 COMPLETE
 * （panvk_video_decode.c 第 7 步按 jobSlot 拒绝这一帧）。op_cpu_wait 不转发、恒回 0
 * 时，失败那一帧会被放行并提交：等待次数与结局两处断言都会变红。 */
static void
test_job_slot_wait_result(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst;
   struct panvk_video_cmd_buffer *cmd;
   const struct panvk_video_cmd_decode *decode;
   VkVideoSessionKHR session;
   uint32_t i;
   uint32_t waits = 0;
   uint32_t submits = 0;

   /* 四帧把作业槽环填满（假栅栏读出恒为 0，槽永不退休）。 */
   const uint32_t fill_frames = 4u;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);

   for (i = 0u; i < fill_frames; i++) {
      cmd = cmd_buffer_new();
      cmd_begin_coding(cmd, session);
      if (i == 0u)
         cmd_control_reset(cmd);
      decode = cmd_decode(cmd, &src.blob, &fb);
      /* 表面号逐帧换新：同一号在未重置的解码器上不按同一份 POC 再解一次。 */
      mutate_frame_pic((struct panvk_video_cmd_decode *)(uintptr_t)decode,
                       (uint8_t)i, 0u);
      cmd_end_coding(cmd);
      panvk_video_decode_test_stream(src.stream, src.stream_bytes);

      CHECK(run(cmd) == 0, "job-slot fill frame %u fails the segment", i);
      CHECK(panvk_video_decode_record_result(decode) ==
               PANVK_VIDEO_DEC_RECORD_COMPLETE,
            "job-slot fill frame %u result is %u, want COMPLETE", i,
            panvk_video_decode_record_result(decode));
      cmd_buffer_destroy(cmd);
   }
   CHECK(stats.submit_calls == fill_frames,
         "%u submits after the fill frames, want %u", stats.submit_calls,
         fill_frames);
   waits = stats.wait_calls;
   submits = stats.submit_calls;

   /* 第五帧：环已满，选槽要 CPU 等最早一槽（栅栏 1）。等到后照常提交，这一帧
    * 因此有两次等待（选槽一次、提交之后的 bindings_wait 一次）。 */
   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   decode = cmd_decode(cmd, &src.blob, &fb);
   mutate_frame_pic((struct panvk_video_cmd_decode *)(uintptr_t)decode, 4u, 0u);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);
   CHECK(fake.wait_rc == 0, "the fake wait starts failed");
   CHECK(run(cmd) == 0, "the job-slot wait frame fails the segment");
   CHECK(panvk_video_decode_record_result(decode) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "the job-slot wait frame result is %u, want COMPLETE",
         panvk_video_decode_record_result(decode));
   CHECK(stats.submit_calls == submits + 1u,
         "the job-slot wait frame: %u submits, want %u", stats.submit_calls,
         submits + 1u);
   CHECK(stats.wait_calls == waits + 2u,
         "the job-slot wait frame carried %u wait(s), want the slot wait plus "
         "the submit wait",
         stats.wait_calls - waits);
   cmd_buffer_destroy(cmd);
   waits = stats.wait_calls;
   submits = stats.submit_calls;

   /* 第六帧：环仍满，选槽的等待失败（假 host 只让 "job-slot" 这一类等待回 -EIO，
    * 提交之后的 bindings_wait 仍成功）→ 本帧不提交、记录不是 COMPLETE；等的点是
    * 环里最早一槽（此时为栅栏 2）。 */
   fake.wait_rc = -EIO;
   fake.wait_fail_where = "job-slot";
   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   decode = cmd_decode(cmd, &src.blob, &fb);
   mutate_frame_pic((struct panvk_video_cmd_decode *)(uintptr_t)decode, 5u, 0u);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);
   CHECK(run(cmd) == 0, "the job-slot wait failure frame fails the segment");
   CHECK(panvk_video_decode_record_result(decode) !=
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "a frame whose job-slot wait failed reports %u, want ERROR",
         panvk_video_decode_record_result(decode));
   CHECK(stats.submit_calls == submits,
         "the frame whose job-slot wait failed was submitted (%u submits, want "
         "%u)", stats.submit_calls, submits);
   CHECK(stats.wait_calls == waits + 1u && stats.last_wait_point == 2u &&
            stats.last_wait_node ==
               (void *)(uintptr_t)PANVK_VIDEO_ROLE_SHADOW_MAIN,
         "the failed wait carried %u wait(s) at point %llu on node %p, want one "
         "at 2 on SHADOW_MAIN",
         stats.wait_calls - waits, (unsigned long long)stats.last_wait_point,
         stats.last_wait_node);
   fake.wait_rc = 0;
   fake.wait_fail_where = NULL;
   cmd_buffer_destroy(cmd);

   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* AV1 会话：参考跳过行距核对、带胶片颗粒的 setup 不同图不拒            */
/* ------------------------------------------------------------------ */

/* AV1 会话的解码在公共层里另走一支：应用的参考行距不参与核对，带
 * film_grain.apply_grain 的帧允许 setup 图像与输出图像不同。两处都落在"算出输出目标"
 * 之前/之后：拒绝时不写目标，放行时写目标。这里用 4 MiB 的码流长度让帧在选槽之后、
 * 结束帧之前按"码流大于作业槽"拒绝，避免 AV1 库输入（本测试不带真实 AV1 参数）。 */
static void
test_av1_grain_and_stride_progress(void)
{
   struct profile_case pc;
   struct blob_source blob;
   struct frame_bindings fb;
   struct test_image *spare, *dst, *ref, *setup;
   struct panvk_video_cmd_buffer *cmd;
   DXVA_PicParams_AV1 pic;
   DXVA_Tile_AV1 tile;
   VkVideoSessionKHR session;
   uint32_t luma = 0, chroma = 0, want_luma = 0, want_chroma = 0;
   uint32_t stale_luma = 0, stale_chroma = 0;
   uint32_t spare_luma = 0, spare_chroma = 0;
   const uint32_t huge_stream = 4u << 20;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR, false);
   session = session_new(&pc, 320u, 240u);
   /* 先建一张留给第二帧的图：它当第二帧的输出，拒绝时目标停在第一帧的地址，错误放行
    * 时会把目标写成这张图的地址（放行帧要到选槽之后才按"码流大于作业槽"拒绝），两种
    * 情形因此可区分。它同时让第一帧的输出占下一个内存句柄，目标的亮度地址与上一用例
    * 留下的值不同。 */
   spare = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   ref = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 320u, 240u, 1u);
   setup = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   image_expected_address(dst, 0u, &want_luma, &want_chroma);
   image_expected_address(spare, 0u, &spare_luma, &spare_chroma);
   CHECK(spare_luma != want_luma,
         "the spare image and the first frame's output share the luma address "
         "0x%x; a frame accepted by the grain rule could not be told apart from "
         "a refused one",
         spare_luma);

   memset(&pic, 0, sizeof(pic));
   pic.film_grain.apply_grain = 1;
   memset(&tile, 0, sizeof(tile));
   memset(&blob, 0, sizeof(blob));
   blob.codec = VCORE_C_CODEC_AV1_MAIN;
   blob.pic = &pic;
   blob.pic_bytes = (uint32_t)sizeof(pic);
   blob.slices = &tile;
   blob.slice_size = (uint32_t)sizeof(tile);
   blob.slice_count = 1u;
   blob.stream_bytes = huge_stream;

   fb = bindings_simple(dst, 0);
   fb.setup = setup; /* 与输出不是同一张图：只有带颗粒的帧才允许 */
   fb.ref_count = 1u;
   fb.refs[0].slot = 1;
   fb.refs[0].image = ref; /* 行距与输出不同：AV1 参考不核这一条 */

   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   cmd_decode(cmd, &blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(NULL, 0u);

   CHECK(run(cmd) == 0, "the AV1 grain frame fails the segment");
   panvk_video_decode_test_target(&luma, &chroma, NULL, NULL, NULL, NULL);
   CHECK(luma == want_luma && chroma == want_chroma,
         "the AV1 grain frame did not reach the output target (luma 0x%x chroma "
         "0x%x, want 0x%x/0x%x): the grain frame or the AV1 stride rule was refused",
         luma, chroma, want_luma, want_chroma);
   stale_luma = luma;
   stale_chroma = chroma;
   /* 命令缓冲的池是单测的一份：先放掉上一帧的命令缓冲与其池，再建第二段的。 */
   cmd_buffer_destroy(cmd);

   /* 同一会话第二帧：不带给颗粒的位（pic 复用但 apply_grain 清零）、setup 仍是另一
    * 张图、输出换成本用例开头留的那张备用图 → 按"DPB 与输出必须重合"拒绝，目标停在
    * 第一帧的值（而不是第二帧自己那张备用图的地址）。 */
   pic.film_grain.apply_grain = 0;
   fb.dst = spare;
   fb.setup = setup;
   {
      struct panvk_video_cmd_buffer *cmd2 = cmd_buffer_new();
      const struct panvk_video_cmd_decode *decode;

      cmd_begin_coding(cmd2, session);
      cmd_decode(cmd2, &blob, &fb);
      cmd_end_coding(cmd2);
      CHECK(run(cmd2) == 0, "the AV1 non-grain frame fails the segment");
      decode = (const struct panvk_video_cmd_decode *)
         panvk_video_cmd_record_payload(cmd2->records.head->next);
      CHECK(panvk_video_decode_record_result(decode) !=
               PANVK_VIDEO_DEC_RECORD_COMPLETE,
            "a setup picture different from the output was accepted without "
            "film grain");
      panvk_video_decode_test_target(&luma, &chroma, NULL, NULL, NULL, NULL);
      CHECK(luma == stale_luma && chroma == stale_chroma,
            "the refused AV1 frame wrote the output target (luma 0x%x chroma 0x%x, "
            "want the previous 0x%x/0x%x): a frame let through by the grain rule "
            "would have recorded its own output 0x%x/0x%x",
            luma, chroma, stale_luma, stale_chroma, spare_luma, spare_chroma);
      CHECK(stats.submit_calls == 0u,
            "%u submits after the refused frame, want 0 (neither the grain frame "
            "nor the refused one reaches the end of the segment)",
            stats.submit_calls);
      cmd_buffer_destroy(cmd2);
   }

   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* H.264 单色会话：单平面图像按一个平面核对（dec_session_is_mono）      */
/* ------------------------------------------------------------------ */

/* 单色会话的图只要求一个平面（真分支）；同一张单平面图在非单色会话上被拒（对照）。
 * NV12 图像总是两个平面，因此把图像记录的平面数改成 1 来区分两支持有 true 与 false
 * 的接点（生产代码不改，测试自己改图像记录）。 */
static void
test_mono_plane_count_progress(void)
{
   struct profile_case pc;
   struct frame_source src;
   struct frame_bindings fb;
   struct test_image *dst, *other, *spare;
   struct panvk_video_cmd_buffer *cmd;
   const struct panvk_video_cmd_decode *decode;
   VkVideoSessionKHR session;
   uint32_t luma = 0, chroma = 0, want_luma = 0, want_chroma = 0;
   uint32_t other_luma = 0, other_chroma = 0;

   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   pc.profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_MONOCHROME_BIT_KHR;
   session = session_new(&pc, 176u, 144u);
   dst = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   image_expected_address(dst, 0u, &want_luma, &want_chroma);
   if (dst != NULL)
      dst->pan->video.plane_count = 1u;

   frame_h264(&src, 0u);
   fb = bindings_simple(dst, 0);
   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "the monochrome frame fails the segment");
   decode = (const struct panvk_video_cmd_decode *)panvk_video_cmd_record_payload(
      cmd->records.head->next->next);
   CHECK(panvk_video_decode_record_result(decode) ==
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "the monochrome frame result is %u, want COMPLETE (a one-plane image is "
         "refused as a two-plane picture)",
         panvk_video_decode_record_result(decode));
   panvk_video_decode_test_target(&luma, &chroma, NULL, NULL, NULL, NULL);
   CHECK(luma == want_luma && chroma == want_chroma,
         "the monochrome frame did not reach the output target (luma 0x%x chroma "
         "0x%x, want 0x%x/0x%x)",
         luma, chroma, want_luma, want_chroma);
   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);

   /* 对照：同一张单平面图在 4:2:0 会话上按两个平面核对 → 拒绝，目标不写。 */
   env_init();
   profile_init(&pc, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false);
   session = session_new(&pc, 176u, 144u);
   /* env_init 重置了图像表的计数：先占一张图，让对照图的地址与第一段输出的地址
    * 错开，错误放行时写的是别的地址，前面的"目标没被写"才拦得住。 */
   spare = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   (void)spare;
   other = image_new(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, 176u, 144u, 1u);
   if (other != NULL) {
      other->pan->video.plane_count = 1u;
      image_expected_address(other, 0u, &other_luma, &other_chroma);
      CHECK(other_luma != want_luma,
            "the control image and the first frame's output share the luma "
            "address 0x%x; a frame let through by the plane rule could not be "
            "told apart", other_luma);
   }
   frame_h264(&src, 0u);
   fb = bindings_simple(other, 0);
   cmd = cmd_buffer_new();
   cmd_begin_coding(cmd, session);
   cmd_control_reset(cmd);
   cmd_decode(cmd, &src.blob, &fb);
   cmd_end_coding(cmd);
   panvk_video_decode_test_stream(src.stream, src.stream_bytes);

   CHECK(run(cmd) == 0, "the 4:2:0 control frame fails the segment");
   decode = (const struct panvk_video_cmd_decode *)panvk_video_cmd_record_payload(
      cmd->records.head->next->next);
   CHECK(panvk_video_decode_record_result(decode) !=
            PANVK_VIDEO_DEC_RECORD_COMPLETE,
         "a one-plane image was accepted by a 4:2:0 session");
   panvk_video_decode_test_target(&luma, &chroma, NULL, NULL, NULL, NULL);
   CHECK(luma == want_luma && chroma == want_chroma,
         "the refused 4:2:0 frame wrote the output target (luma 0x%x chroma 0x%x, "
         "want the previous 0x%x/0x%x)",
         luma, chroma, want_luma, want_chroma);
   cmd_buffer_destroy(cmd);
   panvk_DestroyVideoSessionKHR(device_handle(), session, NULL);
   env_fini();
}

int
main(void)
{
   offline = (struct panvk_offline *)calloc(1, sizeof(*offline));
   if (offline == NULL) {
      printf("FAIL: cannot allocate the offline device\n");
      return 1;
   }

   glsl_type_singleton_init_or_ref();

   test_ok_frames();
   test_unqualified();
   test_not_initialized();
   test_reset_twice();
   test_reset_failed();
   test_slots();
   test_view_base_layer();
   test_coded_offset();
   test_stride_mismatch();
   test_stride_mismatch_vp9();
   test_stream_too_big();
   test_submit_failure();
   test_device_lost();
   test_unspecified_inputs();
   test_binding_rejections();
   test_unbound_and_bad_params();
   test_dec_glue_api_guards();
   test_src_buffer_cache_clean();
   test_src_buffer_wc_cpu_copy();
   test_b10_prepare_uses_image_extent_not_max_coded();
   test_b10_refs_skip_set_luma_and_map32();

   test_frame_numbers_and_submit_wait();
   test_job_slot_wait_result();
   test_av1_grain_and_stride_progress();
   test_mono_plane_count_progress();

   glsl_type_singleton_decref();
   free(offline);

   if (failures == 0)
      printf("panvk_video_decode: all checks passed\n");
   else
      printf("panvk_video_decode: %d check(s) failed\n", failures);

   return failures ? 1 : 0;
}
