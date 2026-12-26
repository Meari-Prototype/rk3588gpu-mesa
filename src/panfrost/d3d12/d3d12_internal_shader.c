/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-DISP
 */

/*
 * 内部计算着色器的实现（模块文档 rk3588gpu-win/docs/d3d12/commands/dispatch/
 * design.md 的"内部计算着色器"一节）。
 *
 * 十九份计算着色器的 SPIR-V 码流在 d3d12_internal_spirv.h（GLSL 经
 * glslangValidator 离线编出）。每台设备第一次用到时（或调用方经
 * d3d12_internal_shader_prepare 预先要求时）经后端表的 shader_compile 编一次。
 * 已编译的查找只取共享锁，编译在锁外做（两个线程同时第一次用到同一份时各编
 * 一份，登记先到的一份，后到的销毁）。编译结果记在按设备指针查的登记表里，
 * 与 d3d12_shader_panvk.c 的内部绑定布局同一写法（单链表加 SRWLOCK）。拆设备时
 * d3d12_device_destroy 调 d3d12_internal_shaders_destroy 按设备销毁并除名，
 * 早于内部逻辑设备拆除；内部着色器不计入五类未释放计数。
 *
 * 派发助手按固定次序走后端表：绑内部着色器、推常量、派发，成功之后把列表的
 * 重绑记账清空（d3d12_cmd_list_compute_bound_set 交空）并调根参数状态的作废
 * （d3d12_cmd_root_invalidate：两处脏标记置上、已上传的堆代数作废、推常量归
 * 属写成 NONE，下一次应用的派发重新绑定与重传，图形一侧的下一次绘制重新推
 * 送）。内部着色器只经后端表与命令列表一方的访问器，不读写
 * PanVK 对象的字段。
 *
 * 失败回报：编译失败、后端缺失与后端失败都报列表错误（进入出错态并经
 * pfnSetCommandListErrorCb 报一次），原因按"只写第一次再计数"登记，随后
 * 返回失败；下一次用到时编译再试。参数不合法（调用方的编程错误）只写一行
 * 原因、返回 E_INVALIDARG，不动列表状态。
 *
 * 采样器反馈转码的六份另有一张端绑定：图像一端给存储视图的 32 字节描述，
 * 一端是缓冲时给缓冲的 GPU 地址。d3d12_internal_shader_dispatch_sfb 把两份描述
 * 写进命令池的临时缓冲（32 字节对齐），经 cmd_update_buffer 落到 GPU 内存、录
 * 一条传输写→计算读的屏障，再经 heap_set_create 登记成第 0 套的外部描述符集并
 * 绑上；描述随命令池复位回收。
 *
 * d3d12_internal_shader_dispatch_cmdbuf 走同一串绑、推、派发，但没有命令列表：
 * 它给队列工作线程的 W 专用队列录制，不平账、不报列表错误。
 */

#include "d3d12_internal_shader.h"

#include <string.h>

#include "d3d12_bind_layout.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_root.h"
#include "d3d12_device.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_shader_backend.h"
#include "d3d12_internal_spirv.h"
#include "d3d12_log.h"

/* 十九份着色器：登记表里的编译位、码流、码流字节数与名字。 */
#define D3D12_INTERNAL_SHADER_HAVE_CLEAR 0x1u
#define D3D12_INTERNAL_SHADER_HAVE_INDIRECT_COUNT 0x2u
#define D3D12_INTERNAL_SHADER_HAVE_QUERY_GATHER 0x4u
#define D3D12_INTERNAL_SHADER_HAVE_QUERY_BINARY 0x8u
#define D3D12_INTERNAL_SHADER_HAVE_B10_CONVERT 0x10u
#define D3D12_INTERNAL_SHADER_HAVE_VP_BACKGROUND 0x20u
#define D3D12_INTERNAL_SHADER_HAVE_VP_LAYER 0x40u
#define D3D12_INTERNAL_SHADER_HAVE_VP_OUTPUT 0x80u
#define D3D12_INTERNAL_SHADER_HAVE_PREDICATE_RESOLVE 0x100u
#define D3D12_INTERNAL_SHADER_HAVE_VIDEO_COPY_WORDS 0x200u
#define D3D12_INTERNAL_SHADER_HAVE_DEC_HISTOGRAM 0x400u
#define D3D12_INTERNAL_SHADER_HAVE_VIDEO_COPY_ROWS 0x800u
#define D3D12_INTERNAL_SHADER_HAVE_SFB_ENCODE_MIN_MIP 0x1000u
#define D3D12_INTERNAL_SHADER_HAVE_SFB_ENCODE_MIN_MIP_BUFFER 0x2000u
#define D3D12_INTERNAL_SHADER_HAVE_SFB_ENCODE_MIP_USED 0x4000u
#define D3D12_INTERNAL_SHADER_HAVE_SFB_DECODE_MIN_MIP 0x8000u
#define D3D12_INTERNAL_SHADER_HAVE_SFB_DECODE_MIN_MIP_BUFFER 0x10000u
#define D3D12_INTERNAL_SHADER_HAVE_SFB_DECODE_MIP_USED 0x20000u
#define D3D12_INTERNAL_SHADER_HAVE_INDIRECT_RAYS_COUNT 0x40000u

/* 一台设备的十九份内部着色器与它的登记项。登记项在第一次用到时建出，拆设备
 * 时除名并收回；设备对象归运行时的私有内存，本模块只存指针。 */
struct d3d12_internal_shaders_entry {
   struct d3d12_device *dev;
   struct d3d12_internal_shaders_entry *next;
   /* 设备级锁：首次编译与销毁互斥。编译走后端表，同一设备的编译由本锁串行
    * ；不同设备的编译互不阻塞。 */
   SRWLOCK lock;
   uint32_t have;
   /* 按下标存编译出的着色器，没编译过的为 NULL。 */
   void *shaders[D3D12_INTERNAL_SHADER_COUNT];
};

static SRWLOCK d3d12_internal_shaders_lock = SRWLOCK_INIT;
static struct d3d12_internal_shaders_entry *d3d12_internal_shaders;

/* ---- 编译与销毁 ------------------------------------------------------------ */

/* 码流按 32 位字存放（uint32_t 数组按 4 字节对齐，vk_spirv_to_nir 按字读），
 * 大小宏按字节：两者须一致。 */
static_assert(D3D12_INTERNAL_SPIRV_CLEAR_BUFFER_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_clear_buffer) ==
                    D3D12_INTERNAL_SPIRV_CLEAR_BUFFER_SIZE,
              "clear_buffer SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_INDIRECT_COUNT_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_indirect_count) ==
                    D3D12_INTERNAL_SPIRV_INDIRECT_COUNT_SIZE,
              "indirect_count SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_QUERY_GATHER_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_query_gather) ==
                    D3D12_INTERNAL_SPIRV_QUERY_GATHER_SIZE,
              "query_gather SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_QUERY_BINARY_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_query_binary) ==
                    D3D12_INTERNAL_SPIRV_QUERY_BINARY_SIZE,
              "query_binary SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_B10_CONVERT_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_b10_convert) ==
                    D3D12_INTERNAL_SPIRV_B10_CONVERT_SIZE,
              "b10_convert SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_VP_BACKGROUND_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_vp_background) ==
                    D3D12_INTERNAL_SPIRV_VP_BACKGROUND_SIZE,
              "vp_background SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_VP_LAYER_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_vp_layer) ==
                    D3D12_INTERNAL_SPIRV_VP_LAYER_SIZE,
              "vp_layer SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_VP_OUTPUT_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_vp_output) ==
                    D3D12_INTERNAL_SPIRV_VP_OUTPUT_SIZE,
              "vp_output SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_PREDICATE_RESOLVE_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_predicate_resolve) ==
                    D3D12_INTERNAL_SPIRV_PREDICATE_RESOLVE_SIZE,
              "predicate_resolve SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_VIDEO_COPY_WORDS_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_video_copy_words) ==
                    D3D12_INTERNAL_SPIRV_VIDEO_COPY_WORDS_SIZE,
              "video_copy_words SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_DEC_HISTOGRAM_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_dec_histogram) ==
                    D3D12_INTERNAL_SPIRV_DEC_HISTOGRAM_SIZE,
              "dec_histogram SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_VIDEO_COPY_ROWS_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_video_copy_rows) ==
                    D3D12_INTERNAL_SPIRV_VIDEO_COPY_ROWS_SIZE,
              "video_copy_rows SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_sfb_encode_min_mip) ==
                    D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_SIZE,
               "sfb_encode_min_mip SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_BUFFER_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_sfb_encode_min_mip_buffer) ==
                    D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_BUFFER_SIZE,
               "sfb_encode_min_mip_buffer SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIP_USED_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_sfb_encode_mip_used) ==
                    D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIP_USED_SIZE,
               "sfb_encode_mip_used SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_sfb_decode_min_mip) ==
                    D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_SIZE,
               "sfb_decode_min_mip SPIR-V is a whole number of words");
static_assert(
   D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_BUFFER_SIZE % 4u == 0 &&
      sizeof(d3d12_internal_spirv_sfb_decode_min_mip_buffer) ==
         D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_BUFFER_SIZE,
   "sfb_decode_min_mip_buffer SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_SFB_DECODE_MIP_USED_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_sfb_decode_mip_used) ==
                    D3D12_INTERNAL_SPIRV_SFB_DECODE_MIP_USED_SIZE,
               "sfb_decode_mip_used SPIR-V is a whole number of words");
static_assert(D3D12_INTERNAL_SPIRV_INDIRECT_RAYS_COUNT_SIZE % 4u == 0 &&
                 sizeof(d3d12_internal_spirv_indirect_rays_count) ==
                    D3D12_INTERNAL_SPIRV_INDIRECT_RAYS_COUNT_SIZE,
              "indirect_rays_count SPIR-V is a whole number of words");

/* 采样器反馈转码的一端是 32 字节的存储视图描述，与 d3d12_device.h 的
 * D3D12_IMAGE_VIEW_DESC_BYTES 同一取值。 */
static_assert(D3D12_INTERNAL_SFB_DESC_BYTES == D3D12_IMAGE_VIEW_DESC_BYTES,
              "the sampler feedback descriptor is 32 bytes");

/* 十九份着色器的描述，按下标取：码流（32 位字）、字节数、推常量字节数、编译
 * 位。名字只进日志。 */
static const struct {
   const uint32_t *spirv;
   size_t spirv_size;
   uint32_t push_bytes;
   uint32_t bit;
   const char *name;
} d3d12_internal_shader_desc[D3D12_INTERNAL_SHADER_COUNT] = {
   {
      d3d12_internal_spirv_clear_buffer,
      D3D12_INTERNAL_SPIRV_CLEAR_BUFFER_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_clear_push),
      D3D12_INTERNAL_SHADER_HAVE_CLEAR,
      "clear buffer",
   },
   {
      d3d12_internal_spirv_indirect_count,
      D3D12_INTERNAL_SPIRV_INDIRECT_COUNT_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_indirect_push),
      D3D12_INTERNAL_SHADER_HAVE_INDIRECT_COUNT,
      "indirect count",
   },
   {
      d3d12_internal_spirv_query_gather,
      D3D12_INTERNAL_SPIRV_QUERY_GATHER_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_query_gather_push),
      D3D12_INTERNAL_SHADER_HAVE_QUERY_GATHER,
      "query gather",
   },
   {
      d3d12_internal_spirv_query_binary,
      D3D12_INTERNAL_SPIRV_QUERY_BINARY_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_query_binary_push),
      D3D12_INTERNAL_SHADER_HAVE_QUERY_BINARY,
      "binary query resolve",
   },
   {
      d3d12_internal_spirv_b10_convert,
      D3D12_INTERNAL_SPIRV_B10_CONVERT_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_b10_push),
      D3D12_INTERNAL_SHADER_HAVE_B10_CONVERT,
      "10-bit compact to P010",
   },
   {
      d3d12_internal_spirv_vp_background,
      D3D12_INTERNAL_SPIRV_VP_BACKGROUND_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_vp_push),
      D3D12_INTERNAL_SHADER_HAVE_VP_BACKGROUND,
      "video process background",
   },
   {
      d3d12_internal_spirv_vp_layer,
      D3D12_INTERNAL_SPIRV_VP_LAYER_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_vp_push),
      D3D12_INTERNAL_SHADER_HAVE_VP_LAYER,
      "video process layer",
   },
   {
      d3d12_internal_spirv_vp_output,
      D3D12_INTERNAL_SPIRV_VP_OUTPUT_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_vp_push),
      D3D12_INTERNAL_SHADER_HAVE_VP_OUTPUT,
      "video process output",
   },
   {
      d3d12_internal_spirv_predicate_resolve,
      D3D12_INTERNAL_SPIRV_PREDICATE_RESOLVE_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_predicate_push),
      D3D12_INTERNAL_SHADER_HAVE_PREDICATE_RESOLVE,
      "predicate resolve",
   },
   {
      d3d12_internal_spirv_video_copy_words,
      D3D12_INTERNAL_SPIRV_VIDEO_COPY_WORDS_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_video_copy_push),
      D3D12_INTERNAL_SHADER_HAVE_VIDEO_COPY_WORDS,
      "video copy words",
   },
   {
      d3d12_internal_spirv_dec_histogram,
      D3D12_INTERNAL_SPIRV_DEC_HISTOGRAM_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_dec_hist_push),
      D3D12_INTERNAL_SHADER_HAVE_DEC_HISTOGRAM,
      "decode histogram",
   },
   {
      d3d12_internal_spirv_video_copy_rows,
      D3D12_INTERNAL_SPIRV_VIDEO_COPY_ROWS_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_video_copy_rows_push),
      D3D12_INTERNAL_SHADER_HAVE_VIDEO_COPY_ROWS,
      "video copy rows",
   },
   {
      d3d12_internal_spirv_sfb_encode_min_mip,
      D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_sfb_encode_push),
      D3D12_INTERNAL_SHADER_HAVE_SFB_ENCODE_MIN_MIP,
      "sampler feedback min mip encode",
   },
   {
      d3d12_internal_spirv_sfb_encode_min_mip_buffer,
      D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_BUFFER_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_sfb_encode_push),
      D3D12_INTERNAL_SHADER_HAVE_SFB_ENCODE_MIN_MIP_BUFFER,
      "sampler feedback min mip encode from a buffer",
   },
   {
      d3d12_internal_spirv_sfb_encode_mip_used,
      D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIP_USED_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_sfb_encode_push),
      D3D12_INTERNAL_SHADER_HAVE_SFB_ENCODE_MIP_USED,
      "sampler feedback mip region used encode",
   },
   {
      d3d12_internal_spirv_sfb_decode_min_mip,
      D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_sfb_decode_push),
      D3D12_INTERNAL_SHADER_HAVE_SFB_DECODE_MIN_MIP,
      "sampler feedback min mip decode",
   },
   {
      d3d12_internal_spirv_sfb_decode_min_mip_buffer,
      D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_BUFFER_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_sfb_decode_push),
      D3D12_INTERNAL_SHADER_HAVE_SFB_DECODE_MIN_MIP_BUFFER,
      "sampler feedback min mip decode to a buffer",
   },
   {
      d3d12_internal_spirv_sfb_decode_mip_used,
      D3D12_INTERNAL_SPIRV_SFB_DECODE_MIP_USED_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_sfb_decode_push),
      D3D12_INTERNAL_SHADER_HAVE_SFB_DECODE_MIP_USED,
      "sampler feedback mip region used decode",
   },
   {
      d3d12_internal_spirv_indirect_rays_count,
      D3D12_INTERNAL_SPIRV_INDIRECT_RAYS_COUNT_SIZE,
      (uint32_t)sizeof(struct d3d12_internal_indirect_push),
      D3D12_INTERNAL_SHADER_HAVE_INDIRECT_RAYS_COUNT,
      "indirect rays count",
   },
};

/* 取一台设备的某一份内部着色器，第一次用到时编译。编译成功交出句柄回真；
 * 设备没有后端、编译入口缺失或编译失败写一行原因回假（编译失败下一次用到
 * 时再试）。 */
static bool
d3d12_internal_shader_get(struct d3d12_device *dev, unsigned which,
                          void **out_shader)
{
   const void *spirv = d3d12_internal_shader_desc[which].spirv;
   size_t spirv_size = d3d12_internal_shader_desc[which].spirv_size;
   uint32_t push_bytes = d3d12_internal_shader_desc[which].push_bytes;
   uint32_t bit = d3d12_internal_shader_desc[which].bit;
   const char *name = d3d12_internal_shader_desc[which].name;
   struct d3d12_internal_shaders_entry *entry = NULL;
   struct d3d12_internal_shaders_entry *fresh = NULL;
   void *shader = NULL;
   struct d3d12_device_shader_info info;
   HRESULT hr;

   AcquireSRWLockShared(&d3d12_internal_shaders_lock);
   for (entry = d3d12_internal_shaders; entry != NULL; entry = entry->next) {
      if (entry->dev == dev)
         break;
   }
   ReleaseSRWLockShared(&d3d12_internal_shaders_lock);

   /* 第一次用到：建登记项。两个线程同时第一次用到同一台设备时，独占锁内再
    * 找一遍，只留一个登记项，多建的那个收回。 */
   if (entry == NULL) {
      fresh = (struct d3d12_internal_shaders_entry *)HeapAlloc(
         GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*fresh));
      if (fresh == NULL) {
         D3D12_LOG_ONCE("internal shaders oom",
                        "d3d12_internal_shader_get: out of memory for the "
                        "internal shader entry of device %p (%llu bytes)",
                        (void *)dev, (unsigned long long)sizeof(*fresh));
         return false;
      }
      fresh->dev = dev;
      InitializeSRWLock(&fresh->lock);

      AcquireSRWLockExclusive(&d3d12_internal_shaders_lock);
      for (entry = d3d12_internal_shaders; entry != NULL; entry = entry->next) {
         if (entry->dev == dev)
            break;
      }
      if (entry == NULL) {
         fresh->next = d3d12_internal_shaders;
         d3d12_internal_shaders = fresh;
         entry = fresh;
         fresh = NULL;
      }
      ReleaseSRWLockExclusive(&d3d12_internal_shaders_lock);
      if (fresh != NULL)
         HeapFree(GetProcessHeap(), 0, fresh);
   }

   /* 已编译的快路径只取共享锁：同一设备的各解码器工作线程与应用线程可以同时
    * 取已编译的着色器。 */
   AcquireSRWLockShared(&entry->lock);
   if ((entry->have & bit) != 0) {
      *out_shader = entry->shaders[which];
      ReleaseSRWLockShared(&entry->lock);
      return true;
   }
   ReleaseSRWLockShared(&entry->lock);

   /* 编译入口要四套内部绑定布局（建设备第 5 步建出），后端表为空或缺入口
    * 时写原因回假。 */
   if (dev->backend == NULL || dev->backend->shader->shader_compile == NULL) {
      D3D12_LOG_ONCE("internal shader no compile backend",
                     "d3d12_internal_shader_get: device %p has no shader "
                     "compile backend, the internal compute shader (%s) is "
                     "not compiled",
                     (void *)dev, name);
      return false;
   }

   /* 编译在锁外做：一次编译要数秒，持锁会拖住同一设备上取别的已编译着色器的
    * 线程。后端的 shader_compile 本来就会被应用线程并发调用（建管线状态）。
    * 两个线程同时第一次用到同一份时各编一份，独占锁内登记先到的一份，后到的
    * 一份销毁。 */
   memset(&info, 0, sizeof(info));
   hr = dev->backend->shader->shader_compile(dev, spirv, spirv_size,
                                     D3D12_INTERNAL_SPIRV_ENTRY_POINT,
                                     push_bytes, &shader, &info);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("internal shader compile failed",
                     "d3d12_internal_shader_get: compiling the internal "
                     "compute shader (%s) on device %p failed with HRESULT "
                     "0x%08lx",
                     name, (void *)dev, (unsigned long)hr);
      return false;
   }
   AcquireSRWLockExclusive(&entry->lock);
   if ((entry->have & bit) != 0) {
      *out_shader = entry->shaders[which];
      ReleaseSRWLockExclusive(&entry->lock);
      if (dev->backend->shader->shader_destroy != NULL)
         dev->backend->shader->shader_destroy(dev, shader);
      return true;
   }
   entry->shaders[which] = shader;
   entry->have |= bit;
   *out_shader = shader;
   ReleaseSRWLockExclusive(&entry->lock);
   return true;
}

void
d3d12_internal_shaders_destroy(struct d3d12_device *dev)
{
   struct d3d12_internal_shaders_entry **link;
   struct d3d12_internal_shaders_entry *entry = NULL;
   unsigned which;

   if (dev == NULL) {
      D3D12_LOG_ONCE("internal shaders destroy null device",
                     "d3d12_internal_shaders_destroy: invalid argument: dev "
                     "is NULL");
      return;
   }

   AcquireSRWLockExclusive(&d3d12_internal_shaders_lock);
   for (link = &d3d12_internal_shaders; *link != NULL; link = &(*link)->next) {
      if ((*link)->dev == dev) {
         entry = *link;
         *link = entry->next;
         break;
      }
   }
   ReleaseSRWLockExclusive(&d3d12_internal_shaders_lock);

   /* 没编译过内部着色器的设备没有登记项：正常路径上的大多数设备走到这里。 */
   if (entry == NULL)
      return;

   AcquireSRWLockExclusive(&entry->lock);
   for (which = 0; which < D3D12_INTERNAL_SHADER_COUNT; which++) {
      if (dev->backend != NULL && dev->backend->shader->shader_destroy != NULL &&
          (entry->have & d3d12_internal_shader_desc[which].bit) != 0)
         dev->backend->shader->shader_destroy(dev, entry->shaders[which]);
      entry->shaders[which] = NULL;
   }
   entry->have = 0;
   ReleaseSRWLockExclusive(&entry->lock);
   HeapFree(GetProcessHeap(), 0, entry);
}

/* ---- 派发助手 -------------------------------------------------------------- */

/* 绑、推、派发的公共次序：取内部着色器、绑、推常量、派发。每次后端调用缺
 * 入口或失败都写原因并返回；有命令列表（list 非空）时报列表错误。记账与作废
 * 由调用方在整串成功之后做。what/object 是日志里的对象种类与指针（"command
 * list" 与列表，或 "command buffer" 与命令缓冲）。 */
static HRESULT
d3d12_internal_shader_record(struct d3d12_device *dev, void *cmdbuf,
                             unsigned which, const void *push,
                             uint32_t push_bytes, uint32_t groups_x,
                             uint32_t groups_y, uint32_t groups_z,
                             const char *entry, const char *what,
                             const void *object,
                             D3D12DDI_HCOMMANDLIST hCommandList,
                             struct d3d12_cmd_list *list, void **out_shader)
{
   const char *name = d3d12_internal_shader_desc[which].name;
   void *shader;
   HRESULT hr;

   if (out_shader != NULL)
      *out_shader = NULL;
   if (!d3d12_internal_shader_get(dev, which, &shader)) {
      D3D12_LOG_ONCE("internal shader dispatch compile failed",
                     "%s: %s %p: the internal compute shader (%s) is not "
                     "available, the command is not recorded",
                     entry, what, object, name);
      if (list != NULL)
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return E_FAIL;
   }

   if (dev->backend == NULL || dev->backend->cmd->cmd_bind_compute_shader == NULL) {
      D3D12_LOG_ONCE("internal shader no bind backend",
                     "%s: %s %p: this build has no shader bind backend, the "
                     "internal compute shader (%s) is not bound",
                     entry, what, object, name);
      if (list != NULL)
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return E_FAIL;
   }
   hr = dev->backend->cmd->cmd_bind_compute_shader(dev, cmdbuf, shader);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("internal shader bind failed",
                     "%s: %s %p: backend cmd_bind_compute_shader returned "
                     "HRESULT 0x%08lx (internal shader %p), the command is not "
                     "recorded",
                     entry, what, object, (unsigned long)hr, shader);
      if (list != NULL)
         d3d12_cmd_list_backend_failed(hCommandList, hr);
      return hr;
   }

   if (dev->backend->cmd->cmd_push_root == NULL) {
      D3D12_LOG_ONCE("internal shader no push backend",
                     "%s: %s %p: this build has no push backend, the internal "
                     "compute shader (%s) parameters are not pushed",
                     entry, what, object, name);
      if (list != NULL)
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return E_FAIL;
   }
   hr = dev->backend->cmd->cmd_push_root(dev, cmdbuf, D3D12_INTERNAL_STAGE_COMPUTE,
                                    push, push_bytes / 4);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("internal shader push failed",
                     "%s: %s %p: backend cmd_push_root returned HRESULT "
                     "0x%08lx (%u dwords for the internal shader %p), the "
                     "command is not recorded",
                     entry, what, object, (unsigned long)hr,
                     (unsigned)(push_bytes / 4), shader);
      if (list != NULL)
         d3d12_cmd_list_backend_failed(hCommandList, hr);
      return hr;
   }

   if (dev->backend->cmd->cmd_dispatch == NULL) {
      D3D12_LOG_ONCE("internal shader no dispatch backend",
                     "%s: %s %p: this build has no dispatch backend, the "
                     "internal compute shader (%s) is not dispatched",
                     entry, what, object, name);
      if (list != NULL)
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return E_FAIL;
   }
   hr = dev->backend->cmd->cmd_dispatch(dev, cmdbuf, groups_x, groups_y, groups_z);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("internal shader dispatch failed",
                     "%s: %s %p: backend cmd_dispatch returned HRESULT "
                     "0x%08lx (groups %ux%ux%u for the internal shader %p), the "
                     "command is not recorded",
                     entry, what, object, (unsigned long)hr, (unsigned)groups_x,
                     (unsigned)groups_y, (unsigned)groups_z, shader);
      if (list != NULL)
         d3d12_cmd_list_backend_failed(hCommandList, hr);
      return hr;
   }

   return S_OK;
}

/* 命令列表一侧的派发：上面的一串，加上成功之后的重绑记账清空与根参数作废。 */
static HRESULT
d3d12_internal_shader_dispatch(D3D12DDI_HCOMMANDLIST hCommandList,
                               struct d3d12_cmd_list *list,
                               struct d3d12_device *dev, void *cmdbuf,
                               const char *entry, unsigned which,
                               const void *push, uint32_t push_bytes,
                               uint32_t groups_x, uint32_t groups_y,
                               uint32_t groups_z)
{
   void *shader;
   HRESULT hr;

   hr = d3d12_internal_shader_record(dev, cmdbuf, which, push, push_bytes,
                                      groups_x, groups_y, groups_z, entry,
                                      "command list", (const void *)list,
                                      hCommandList, list, &shader);
   if (FAILED(hr))
      return hr;

   /* 之后的第一次应用派发要重绑与重传：记账清空（当前命令缓冲里绑着的是
    * 内部着色器），根参数状态作废（推常量同在偏移 0，已写的应用推常量字
    * 不能再信）。 */
   d3d12_cmd_list_compute_bound_set(list, NULL);
   d3d12_cmd_root_invalidate(d3d12_cmd_list_root_heaps_rw(list),
                             d3d12_cmd_list_root_state_rw(list));
   d3d12_log_verbose("%s: command list %p: internal compute shader %p "
                     "dispatched (groups %ux%ux%u), the compute state will be "
                     "rebound",
                     entry, (void *)list, shader, (unsigned)groups_x,
                     (unsigned)groups_y, (unsigned)groups_z);
   return S_OK;
}

bool
d3d12_internal_shader_groups(uint64_t threads, uint32_t *out_x, uint32_t *out_y)
{
   /* 每组 64 个线程（四份 GLSL 的 local_size_x），x 维至多 65535 组，y 维
    * 接其余的线程。线程总数还受四份 GLSL 的 32 位 uint 线程号限制：超过
    * UINT32_MAX 的线程号会回绕，线程数一并收到这里。 */
   const uint64_t per_group = 64;
   const uint64_t max_x = 65535;
   const uint64_t max_threads = 0xffffffffull;
   uint64_t x;
   uint64_t y;

   if (out_x == NULL || out_y == NULL)
      return false;
   if (threads == 0 || threads > max_threads)
      return false;

   x = (threads + per_group - 1) / per_group;
   if (x > max_x)
      x = max_x;
   y = (threads + x * per_group - 1) / (x * per_group);
   *out_x = (uint32_t)x;
   *out_y = (uint32_t)y;
   return true;
}

HRESULT
d3d12_internal_shader_dispatch_clear(D3D12DDI_HCOMMANDLIST hCommandList,
                                     struct d3d12_cmd_list *list,
                                     struct d3d12_device *dev, void *cmdbuf,
                                     const char *entry,
                                     const struct d3d12_internal_clear_push *push,
                                     uint32_t groups_x, uint32_t groups_y)
{
   if (list == NULL || dev == NULL || push == NULL || entry == NULL ||
       groups_x == 0 || groups_y == 0) {
      D3D12_LOG_ONCE("internal shader clear bad args",
                     "d3d12_internal_shader_dispatch_clear: invalid argument: "
                     "list is %p, dev is %p, push is %p, groups %ux%u, "
                     "return E_INVALIDARG (0x80070057)",
                     (void *)list, (void *)dev, (const void *)push,
                     (unsigned)groups_x, (unsigned)groups_y);
      return E_INVALIDARG;
   }
   return d3d12_internal_shader_dispatch(
      hCommandList, list, dev, cmdbuf, entry, 0, push,
      (uint32_t)sizeof(*push), groups_x, groups_y, 1);
}

HRESULT
d3d12_internal_shader_dispatch_indirect_count(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_cmd_list *list,
   struct d3d12_device *dev, void *cmdbuf, const char *entry,
   const struct d3d12_internal_indirect_push *push, uint32_t groups_x,
   uint32_t groups_y)
{
   if (list == NULL || dev == NULL || push == NULL || entry == NULL ||
       groups_x == 0 || groups_y == 0) {
      D3D12_LOG_ONCE("internal shader indirect bad args",
                     "d3d12_internal_shader_dispatch_indirect_count: invalid "
                     "argument: list is %p, dev is %p, push is %p, groups "
                     "%ux%u, return E_INVALIDARG (0x80070057)",
                     (void *)list, (void *)dev, (const void *)push,
                     (unsigned)groups_x, (unsigned)groups_y);
      return E_INVALIDARG;
   }
   return d3d12_internal_shader_dispatch(
      hCommandList, list, dev, cmdbuf, entry, 1, push,
      (uint32_t)sizeof(*push), groups_x, groups_y, 1);
}

HRESULT
d3d12_internal_shader_dispatch_indirect_rays_count(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_cmd_list *list,
   struct d3d12_device *dev, void *cmdbuf, const char *entry,
   const struct d3d12_internal_indirect_push *push, uint32_t groups_x,
   uint32_t groups_y)
{
   if (list == NULL || dev == NULL || push == NULL || entry == NULL ||
       groups_x == 0 || groups_y == 0) {
      D3D12_LOG_ONCE("internal shader indirect rays bad args",
                     "d3d12_internal_shader_dispatch_indirect_rays_count: "
                     "invalid argument: list is %p, dev is %p, push is %p, "
                     "groups %ux%u, return E_INVALIDARG (0x80070057)",
                     (void *)list, (void *)dev, (const void *)push,
                     (unsigned)groups_x, (unsigned)groups_y);
      return E_INVALIDARG;
   }
   return d3d12_internal_shader_dispatch(
      hCommandList, list, dev, cmdbuf, entry,
      D3D12_INTERNAL_SHADER_INDIRECT_RAYS_COUNT, push, (uint32_t)sizeof(*push),
      groups_x, groups_y, 1);
}

HRESULT
d3d12_internal_shader_dispatch_query_gather(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_cmd_list *list,
   struct d3d12_device *dev, void *cmdbuf, const char *entry,
   const struct d3d12_internal_query_gather_push *push, uint32_t groups_x,
   uint32_t groups_y)
{
   if (list == NULL || dev == NULL || push == NULL || entry == NULL ||
       groups_x == 0 || groups_y == 0) {
      D3D12_LOG_ONCE("internal shader gather bad args",
                     "d3d12_internal_shader_dispatch_query_gather: invalid "
                     "argument: list is %p, dev is %p, push is %p, groups "
                     "%ux%u, return E_INVALIDARG (0x80070057)",
                     (void *)list, (void *)dev, (const void *)push,
                     (unsigned)groups_x, (unsigned)groups_y);
      return E_INVALIDARG;
   }
   return d3d12_internal_shader_dispatch(
      hCommandList, list, dev, cmdbuf, entry, D3D12_INTERNAL_SHADER_QUERY_GATHER,
      push, (uint32_t)sizeof(*push), groups_x, groups_y, 1);
}

HRESULT
d3d12_internal_shader_dispatch_query_binary(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_cmd_list *list,
   struct d3d12_device *dev, void *cmdbuf, const char *entry,
   const struct d3d12_internal_query_binary_push *push, uint32_t groups_x,
   uint32_t groups_y)
{
   if (list == NULL || dev == NULL || push == NULL || entry == NULL ||
       groups_x == 0 || groups_y == 0) {
      D3D12_LOG_ONCE("internal shader binary bad args",
                     "d3d12_internal_shader_dispatch_query_binary: invalid "
                     "argument: list is %p, dev is %p, push is %p, groups "
                     "%ux%u, return E_INVALIDARG (0x80070057)",
                     (void *)list, (void *)dev, (const void *)push,
                     (unsigned)groups_x, (unsigned)groups_y);
      return E_INVALIDARG;
   }
   return d3d12_internal_shader_dispatch(
      hCommandList, list, dev, cmdbuf, entry, D3D12_INTERNAL_SHADER_QUERY_BINARY,
      push, (uint32_t)sizeof(*push), groups_x, groups_y, 1);
}

HRESULT
d3d12_internal_shader_dispatch_predicate_resolve(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_cmd_list *list,
   struct d3d12_device *dev, void *cmdbuf, const char *entry,
   const struct d3d12_internal_predicate_push *push)
{
   /* 一份 64 位值只解析一次：着色器每组 1 个线程，派发固定一个工作组。 */
   if (list == NULL || dev == NULL || push == NULL || entry == NULL) {
      D3D12_LOG_ONCE("internal shader predicate bad args",
                     "d3d12_internal_shader_dispatch_predicate_resolve: "
                     "invalid argument: list is %p, dev is %p, push is %p, "
                     "return E_INVALIDARG (0x80070057)",
                     (void *)list, (void *)dev, (const void *)push);
      return E_INVALIDARG;
   }
   return d3d12_internal_shader_dispatch(
      hCommandList, list, dev, cmdbuf, entry,
      D3D12_INTERNAL_SHADER_PREDICATE_RESOLVE, push, (uint32_t)sizeof(*push),
      1, 1, 1);
}

HRESULT
d3d12_internal_shader_dispatch_cmdbuf(struct d3d12_device *dev, void *cmdbuf,
                                      unsigned which, const void *push,
                                      uint32_t push_bytes, uint32_t groups_x,
                                      uint32_t groups_y)
{
   /* 参数不合法是调用方的编程错误：只写一行原因，不碰任何状态。 */
   if (dev == NULL || cmdbuf == NULL || push == NULL ||
       push_bytes == 0u || (push_bytes & 3u) != 0u || groups_x == 0u ||
       groups_y == 0u || which >= D3D12_INTERNAL_SHADER_COUNT) {
      D3D12_LOG_ONCE("internal shader cmdbuf bad args",
                     "d3d12_internal_shader_dispatch_cmdbuf: invalid argument: "
                     "dev is %p, cmdbuf is %p, which is %u of %u, push is %p, "
                     "push bytes is %u, groups %ux%u, return E_INVALIDARG "
                     "(0x80070057)",
                     (void *)dev, cmdbuf, which,
                     (unsigned)D3D12_INTERNAL_SHADER_COUNT, push,
                     (unsigned)push_bytes, (unsigned)groups_x,
                     (unsigned)groups_y);
      return E_INVALIDARG;
   }
   return d3d12_internal_shader_record(
      dev, cmdbuf, which, push, push_bytes, groups_x, groups_y, 1,
      "d3d12_internal_shader_dispatch_cmdbuf", "command buffer", cmdbuf,
      (D3D12DDI_HCOMMANDLIST){ 0 }, NULL, NULL);
}


/* which 是六份采样器反馈转码着色器之一时回它那一套推常量块的字节数，不是这
 * 六项时返回 0。 */
static uint32_t
d3d12_internal_shader_sfb_push_bytes(enum d3d12_internal_shader_kind which)
{
   switch (which) {
   case D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP:
   case D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP_BUFFER:
   case D3D12_INTERNAL_SHADER_SFB_ENCODE_MIP_USED:
      return (uint32_t)sizeof(struct d3d12_internal_sfb_encode_push);
   case D3D12_INTERNAL_SHADER_SFB_DECODE_MIN_MIP:
   case D3D12_INTERNAL_SHADER_SFB_DECODE_MIN_MIP_BUFFER:
   case D3D12_INTERNAL_SHADER_SFB_DECODE_MIP_USED:
      return (uint32_t)sizeof(struct d3d12_internal_sfb_decode_push);
   default:
      return 0;
   }
}

/* 六份里哪三份用编码块：它们把源缓冲的地址写进推常量的 src_buffer，解码三份把
 * 目的缓冲的地址写进 dst_buffer。 */
static bool
d3d12_internal_shader_sfb_encodes(enum d3d12_internal_shader_kind which)
{
   return which == D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP ||
          which == D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP_BUFFER ||
          which == D3D12_INTERNAL_SHADER_SFB_ENCODE_MIP_USED;
}

HRESULT
d3d12_internal_shader_dispatch_sfb(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_cmd_list *list,
   struct d3d12_device *dev, void *cmdbuf, const char *entry,
   enum d3d12_internal_shader_kind which, const void *push,
   uint32_t push_bytes, uint32_t width, uint32_t height, uint32_t layers,
   const struct d3d12_internal_sfb_target *src,
   const struct d3d12_internal_sfb_target *dst)
{
   union {
      struct d3d12_internal_sfb_encode_push encode;
      struct d3d12_internal_sfb_decode_push decode;
   } local;
   uint8_t descs[2 * D3D12_INTERNAL_SFB_DESC_BYTES];
   uint8_t *mirror;
   void *buffer = NULL;
   void *set = NULL;
   void *sets[4] = { NULL, NULL, NULL, NULL };
   struct d3d12_cmd_pool *pool;
   uint64_t offset = 0;
   uint64_t address = 0;
   uint32_t expected;
   uint32_t groups_x;
   uint32_t groups_y;
   uint32_t groups_z;
   bool has_image;
   HRESULT hr;

   /* 参数不合法都是调用方的编程错误：写一行原因、返回 E_INVALIDARG，不动列表
    * 状态。push_bytes 要与 which 所属的那一套一致，两端各只能给图像描述或缓
    * 冲地址之一，且至少一端是图像（六份着色器都至少要读写反馈图）。 */
   expected = d3d12_internal_shader_sfb_push_bytes(which);
   if (expected == 0u || push == NULL || push_bytes != expected || src == NULL ||
       dst == NULL || list == NULL || dev == NULL || cmdbuf == NULL ||
       entry == NULL || width == 0u || height == 0u || layers == 0u) {
      D3D12_LOG_ONCE("sfb bad args",
                     "%s: list %p: invalid argument: which is %u (the six "
                     "sampler feedback shaders are %u to %u), push is %p, push "
                     "bytes is %u of %u, src is %p, dst is %p, %ux%ux%u, return "
                     "E_INVALIDARG (0x80070057)",
                     entry, (void *)list, (unsigned)which,
                     (unsigned)D3D12_INTERNAL_SHADER_SFB_FIRST,
                     (unsigned)D3D12_INTERNAL_SHADER_SFB_LAST,
                     (const void *)push, (unsigned)push_bytes,
                     (unsigned)expected, (const void *)src, (const void *)dst,
                     (unsigned)width, (unsigned)height, (unsigned)layers);
      return E_INVALIDARG;
   }
   if ((src->image_desc == NULL && src->buffer_address == 0u) ||
       (dst->image_desc == NULL && dst->buffer_address == 0u) ||
       (src->image_desc != NULL && src->buffer_address != 0u) ||
       (dst->image_desc != NULL && dst->buffer_address != 0u)) {
      D3D12_LOG_ONCE("sfb bad targets",
                     "%s: list %p: invalid argument: src is %s 0x%016llx, dst "
                     "is %s 0x%016llx, a side is either an image descriptor or a "
                     "buffer address, return E_INVALIDARG (0x80070057)",
                     entry, (void *)list,
                     src->image_desc != NULL ? "an image" : "a buffer",
                     (unsigned long long)src->buffer_address,
                     dst->image_desc != NULL ? "an image" : "a buffer",
                     (unsigned long long)dst->buffer_address);
      return E_INVALIDARG;
   }
   has_image = src->image_desc != NULL || dst->image_desc != NULL;
   if (!has_image) {
      D3D12_LOG_ONCE("sfb no image side",
                     "%s: list %p: invalid argument: both sides are buffers "
                     "(src 0x%016llx, dst 0x%016llx), the feedback map must be "
                     "one side, return E_INVALIDARG (0x80070057)",
                     entry, (void *)list,
                     (unsigned long long)src->buffer_address,
                     (unsigned long long)dst->buffer_address);
      return E_INVALIDARG;
   }

   /* 组数：一个调用一个纹素，每组 8×8；层数作为 z 维。超过 65535 的组数后端
    * 收不下，按调用方的编程错误拒绝。 */
   groups_x = (width + 7u) / 8u;
   groups_y = (height + 7u) / 8u;
   groups_z = layers;
   if (groups_x > 65535u || groups_y > 65535u || groups_z > 65535u) {
      D3D12_LOG_ONCE("sfb groups too large",
                     "%s: list %p: invalid argument: %ux%u decoded at %ux%u "
                     "layers needs groups %ux%ux%u, more than 65535 in a "
                     "dimension, return E_INVALIDARG (0x80070057)",
                     entry, (void *)list, (unsigned)width, (unsigned)height,
                     (unsigned)layers, (unsigned)groups_x, (unsigned)groups_y,
                     (unsigned)groups_z);
      return E_INVALIDARG;
   }

   /* 推常量取一份副本，由本助手填缓冲一端的地址：着色器不读一端是图像时的那
    * 个字段，调用方不必自己填。 */
   memcpy(&local, push, expected);
   if (d3d12_internal_shader_sfb_encodes(which))
      local.encode.src_buffer = src->buffer_address;
   else
      local.decode.dst_buffer = dst->buffer_address;

   /* 第 0 套描述符集的两个 32 字节描述：下标 0 是源、下标 1 是目的。某一端是缓
    * 冲时那一槽放另一端的描述：着色器不访问那一槽。 */
   memcpy(descs, src->image_desc != NULL ? src->image_desc : dst->image_desc,
          D3D12_INTERNAL_SFB_DESC_BYTES);
   memcpy(descs + D3D12_INTERNAL_SFB_DESC_BYTES,
          dst->image_desc != NULL ? dst->image_desc : src->image_desc,
          D3D12_INTERNAL_SFB_DESC_BYTES);

   pool = d3d12_cmd_list_pool(list);
   if (pool == NULL) {
      D3D12_LOG_ONCE("sfb no command pool",
                     "%s: list %p: it has no command pool, the descriptor set "
                     "of the sampler feedback transcode is not recorded",
                     entry, (void *)list);
      hr = E_FAIL;
      goto fail;
   }

   /* 描述要 GPU 读得到：命令池的临时缓冲（随池复位回收）给 64 字节的 GPU 内存，
    * 由 cmd_update_buffer 把 CPU 写下的两份描述落到那里。 */
   hr = d3d12_cmd_pool_scratch(pool, sizeof(descs), D3D12_INTERNAL_SFB_DESC_BYTES,
                               &buffer, &offset, &address);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("sfb scratch failed",
                     "%s: list %p: d3d12_cmd_pool_scratch returned HRESULT "
                     "0x%08lx for %u bytes, the sampler feedback transcode is "
                     "not recorded",
                     entry, (void *)list, (unsigned long)hr,
                     (unsigned)sizeof(descs));
      goto fail;
   }

   /* 外部描述符集还要一份 CPU 侧的镜像：与 GPU 内存里的两份描述同值，只是
    * heap_set_create 要求一个非空的 32 字节对齐地址。池的 CPU 内存区按 16 字节
    * 对齐，这里多要 32 字节再往里对齐。 */
   mirror = d3d12_cmd_pool_cpu_alloc(pool, sizeof(descs) + 32u, 16u);
   if (mirror == NULL) {
      D3D12_LOG_ONCE("sfb mirror failed",
                     "%s: list %p: the command pool has no CPU memory for the "
                     "%u byte descriptor mirror, the sampler feedback transcode "
                     "is not recorded",
                     entry, (void *)list, (unsigned)sizeof(descs));
      hr = E_OUTOFMEMORY;
      goto fail;
   }
   mirror = (uint8_t *)(((uintptr_t)mirror + 31u) & ~(uintptr_t)31u);
   memcpy(mirror, descs, sizeof(descs));

   if (dev->backend == NULL || dev->backend->cmd->cmd_update_buffer == NULL ||
       dev->backend->cmd->cmd_barrier == NULL ||
       dev->backend->heap_set_create == NULL ||
       dev->backend->cmd->cmd_bind_heap_sets == NULL) {
      D3D12_LOG_ONCE("sfb no descriptor backend",
                     "%s: list %p: this build has no update buffer, barrier, "
                     "heap set create or bind heap sets backend (update buffer "
                     "%p, barrier %p, set create %p, bind sets %p), the sampler "
                     "feedback transcode is not recorded",
                     entry, (void *)list,
                     dev->backend != NULL ? (void *)dev->backend->cmd->cmd_update_buffer : NULL,
                     dev->backend != NULL ? (void *)dev->backend->cmd->cmd_barrier : NULL,
                     dev->backend != NULL ? (void *)dev->backend->heap_set_create : NULL,
                     dev->backend != NULL ? (void *)dev->backend->cmd->cmd_bind_heap_sets : NULL);
      hr = E_FAIL;
      goto fail;
   }

   hr = dev->backend->cmd->cmd_update_buffer(dev, cmdbuf, buffer, offset,
                                        (uint64_t)sizeof(descs), descs);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("sfb update buffer failed",
                     "%s: list %p: backend cmd_update_buffer returned HRESULT "
                     "0x%08lx for the two descriptors at 0x%016llx, the sampler "
                     "feedback transcode is not recorded",
                     entry, (void *)list, (unsigned long)hr,
                     (unsigned long long)address);
      goto fail;
   }

   /* 描述由传输写落到 GPU 内存，派发在计算阶段读它们：一条传输写→计算读的
    * 屏障保证可见。 */
   hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf, D3D12_CMD_STAGE_ALL_TRANSFER,
                                  D3D12_CMD_ACCESS_TRANSFER_WRITE,
                                  D3D12_CMD_STAGE_COMPUTE_SHADER,
                                  D3D12_CMD_ACCESS_SHADER_READ);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("sfb barrier failed",
                     "%s: list %p: backend cmd_barrier returned HRESULT 0x%08lx "
                     "before the sampler feedback transcode, it is not recorded",
                     entry, (void *)list, (unsigned long)hr);
      goto fail;
   }

   hr = dev->backend->heap_set_create(dev, D3D12_BIND_SET_CBV_SRV_UAV, address,
                                      mirror, 2u, &set);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("sfb set create failed",
                     "%s: list %p: backend heap_set_create returned HRESULT "
                     "0x%08lx for the set over 0x%016llx, the sampler feedback "
                     "transcode is not recorded",
                     entry, (void *)list, (unsigned long)hr,
                     (unsigned long long)address);
      goto fail;
   }

   sets[0] = set;
   hr = dev->backend->cmd->cmd_bind_heap_sets(dev, cmdbuf,
                                         D3D12_INTERNAL_STAGE_COMPUTE, sets);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("sfb bind sets failed",
                     "%s: list %p: backend cmd_bind_heap_sets returned HRESULT "
                     "0x%08lx for set %p, the sampler feedback transcode is not "
                     "recorded",
                     entry, (void *)list, (unsigned long)hr, set);
      goto fail;
   }

   hr = d3d12_internal_shader_dispatch(
      hCommandList, list, dev, cmdbuf, entry, which, &local, expected,
      groups_x, groups_y, groups_z);
   goto done;

fail:
   d3d12_cmd_list_backend_failed(hCommandList, hr);
done:
   /* 描述符集只在录制时要用：命令缓冲在录制这一刻从集合的 GPU 地址与两份描述
    * 建资源表，描述本身留在命令池的临时缓冲里，随池复位回收。 */
   if (set != NULL && dev != NULL && dev->backend != NULL &&
       dev->backend->heap_set_destroy != NULL)
      dev->backend->heap_set_destroy(dev, set);
   return hr;
}

bool
d3d12_internal_shader_prepare(struct d3d12_device *dev, unsigned which)
{
   void *shader = NULL;

   if (dev == NULL || which >= D3D12_INTERNAL_SHADER_COUNT) {
      D3D12_LOG_ONCE("internal shader prepare bad args",
                     "d3d12_internal_shader_prepare: invalid argument: dev is "
                     "%p, which is %u of %u, nothing is compiled",
                     (void *)dev, which, (unsigned)D3D12_INTERNAL_SHADER_COUNT);
      return false;
   }
   /* 编译失败的原因由 d3d12_internal_shader_get 写。 */
   return d3d12_internal_shader_get(dev, which, &shader);
}
