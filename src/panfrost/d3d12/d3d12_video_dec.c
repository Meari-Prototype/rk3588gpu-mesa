/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备视频表的解码器与解码器堆两个对象（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 6 个入口分成三对：建参大小、建、拆。建参核对与能力回答同一来源：视频事实、
 * profile 计划与尺寸界都取公共层的 C 外壳（vcore_c.h），判定次序与原因短词在
 * d3d12_video_dec_rules.h。核对只做判断，不建块：解码器堆的块（VideoCoreDecBuild）
 * 在第一次执行时按当时的队列建，这里只备好存放区、锁、绑定状态与紧凑参考面表。
 *
 * 私有区：解码器对象只有对象头；解码器堆的私有区在对象头之后还有
 * vcore_c_dec_size() 字节的存放区与 D3D12_VIDEO_DEC_SURFACE_COUNT 项的紧凑面表，
 * 三段的和由 pfnCalcPrivateVideoDecoderHeapSize 回答（d3d12_video_dec.h 的
 * d3d12_video_dec_heap_size）。
 *
 * 堆对象的登记链是全局一条（建堆挂上、拆堆摘掉），队列销毁时
 * d3d12_video_dec_queue_gone 按链上各堆的绑定队列找出要解绑的那些；链上的操作加
 * 一把静态锁。原因行以 DDI 名开头，写对象、字段与取值，同一原因只写第一次。
 *
 * 队列上的"最近一帧"也在这里：一项一条队列（与队列对象同寿命），延后段的工作
 * 线程写、同一工作线程上的统计查询读，队列销毁时摘掉。
 *
 * 文档：VID-D12V
 */

#include "d3d12_video_dec.h"

#include "d3d12_adapter.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_video_facts.h"

#include "rockchip/vcore/vcore_c.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* d3d12_video_dec_rules.h 的五个解码状态取值与 WDK 头同值：那个头不包含 DDI 头，
 * 两边的取值在这里由编译期核对（与 d3d12_video_dec_record.c 对编码格式号与帧参数
 * 上限的核对同一写法）。 */
_Static_assert((unsigned)D3D12_VIDEO_DEC_STATUS_OK ==
                  (unsigned)D3D12DDI_VIDEO_DECODE_STATUS_0020_OK,
               "decode status OK matches the DDI constant");
_Static_assert((unsigned)D3D12_VIDEO_DEC_STATUS_CONTINUE ==
                  (unsigned)D3D12DDI_VIDEO_DECODE_STATUS_0020_CONTINUE,
               "decode status CONTINUE matches the DDI constant");
_Static_assert((unsigned)D3D12_VIDEO_DEC_STATUS_CONTINUE_SKIP_DISPLAY ==
                  (unsigned)D3D12DDI_VIDEO_DECODE_STATUS_0020_CONTINUE_SKIP_DISPLAY,
               "decode status CONTINUE_SKIP_DISPLAY matches the DDI constant");
_Static_assert((unsigned)D3D12_VIDEO_DEC_STATUS_RESTART ==
                  (unsigned)D3D12DDI_VIDEO_DECODE_STATUS_0020_RESTART,
               "decode status RESTART matches the DDI constant");
_Static_assert((unsigned)D3D12_VIDEO_DEC_STATUS_RATE_EXCEEDED ==
                  (unsigned)D3D12DDI_VIDEO_DECODE_STATUS_0020_RATE_EXCEEDED,
               "decode status RATE_EXCEEDED matches the DDI constant");

/* 建出、尚未拆掉的解码器堆的登记链与它的锁。链上的堆在拆堆或解绑时摘掉；队列
 * 销毁时按每个堆记下的队列指针解绑。 */
static SRWLOCK video_dec_heap_registry_lock = SRWLOCK_INIT;
static struct d3d12_video_decoder_heap *video_dec_heap_registry;

/* 拆堆时放掉堆里的紧凑参考面（d3d12_video_dec_core.cpp 实现；那个文件是 C++，
 * 按 C 的链接名导出，声明写在这里）。 */
void
d3d12_video_dec_heap_surfaces_release(struct d3d12_video_decoder_heap *heap);

/* 一次设备上的 profile 计划：与能力回答（d3d12_video_caps.c 的判定）同一组输入
 * 与同一个 C 外壳入口。能力一侧的计划是那个模块的私有量，这里按同一输入再算
 * 一遍，结果相同。设备没有适配器时计划全零（一行都不报）。 */
static void
video_dec_plan_build(const struct d3d12_video_facts *f,
                     struct VcoreCProfilePlan *plan)
{
   struct VcoreCVideoState st;
   struct VcoreCNodeMap nodes;
   unsigned i;

   memset(plan, 0, sizeof *plan);
   if (f == NULL)
      return;

   memset(&st, 0, sizeof st);
   memset(&nodes, 0, sizeof nodes);
   st.ok = f->e08_ok;
   st.nt = f->e08_nt;
   st.status = f->e08_status;
   st.backfill = f->e08_backfill;
   st.size = f->e08_size;
   st.version = f->e08_version;
   st.nodes = f->e08_nodes;
   st.video_enable = f->e08_video_enable;
   st.running = f->e08_running;
   for (i = 0; i < D3D12_VIDEO_UNIT_COUNT; ++i)
      nodes.ordinal[i] = f->node_ordinal[i];

   vcore_c_build_profile_plan_d3d12(
      f->sw[0].kind == D3D12_VIDEO_SWITCH_ON ||
         f->sw[0].kind == D3D12_VIDEO_SWITCH_OFF_VALUE,
      f->sw[0].value,
      f->sw[1].kind == D3D12_VIDEO_SWITCH_ON ||
         f->sw[1].kind == D3D12_VIDEO_SWITCH_OFF_VALUE,
      f->sw[1].value, &st, &nodes, plan);
}

/* 计划里 GUID 对应的行；表外的 GUID 返回 NULL。 */
static const struct VcoreCProfileRow *
video_dec_plan_row(const struct VcoreCProfilePlan *plan, const GUID *profile)
{
   unsigned i;

   for (i = 0; i < VCORE_C_CODEC_COUNT; ++i)
      if (memcmp(plan->rows[i].guid, profile, 16) == 0)
         return &plan->rows[i];
   return NULL;
}

/* 计划行到核对用的四个字段。codec 是行下标；建解码器时 is_heap 为 0，尺寸一项
 * 不参与核对。 */
static void
video_dec_row_view(const struct VcoreCProfileRow *row, unsigned codec,
                   uint32_t width, uint32_t height, int is_heap,
                   struct d3d12_video_dec_plan_row *out)
{
   memset(out, 0, sizeof *out);
   if (row == NULL)
      return;
   out->reported = row->reported;
   out->output_format = row->output_format;
   out->output_format_alt = row->output_format_alt;
   out->size_supported = is_heap
                            ? vcore_c_decoder_size_supported(codec, width, height)
                            : 1;
}

/* 配置从建参结构填进核对用的结构。protected_session 取句柄的 pDrvPrivate 是否
 * 非空。 */
static void
video_dec_fill_config(struct d3d12_video_dec_config *cfg,
                      const D3D12DDI_VIDEO_DECODE_CONFIGURATION_0020 *conf,
                      uint32_t node_mask, int protected_session, int is_heap)
{
   memset(cfg, 0, sizeof *cfg);
   memcpy(cfg->profile, &conf->DecodeProfile, 16);
   memcpy(cfg->encryption, &conf->BitstreamEncryption, 16);
   cfg->interlace = (uint32_t)conf->InterlaceType;
   cfg->node_mask = node_mask;
   cfg->protected_session = protected_session;
   cfg->is_heap = is_heap;
}

/* GUID 的文本（00112233-4455-6677-8899-AABBCCDDEEFF），原因行写取值用。guid
 * 按 GUID 的内存布局：前三个字段小端。 */
static const char *
video_dec_guid_text(const unsigned char guid[16], char *buf, size_t cap)
{
   snprintf(buf, cap,
            "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-"
            "%02X%02X%02X%02X%02X%02X",
            guid[3], guid[2], guid[1], guid[0], guid[5], guid[4], guid[7],
            guid[6], guid[8], guid[9], guid[10], guid[11], guid[12], guid[13],
            guid[14], guid[15]);
   return buf;
}

/* 拒绝行：入口名、原因短词、出错的字段取值、profile 名与宽高格式。同一入口、
 * 同一原因只写第一次。entry 是 DDI 名（运行时拼写的串，这里直接调
 * d3d12_log_once，不取函数名）。 */
static void
video_dec_reject(const char *entry, const char *why,
                 const struct d3d12_video_dec_config *cfg,
                 const char *profile_name)
{
   char guid[48], value[64];

   switch (why != NULL ? why[0] : 0) {
   case 'n':
      snprintf(value, sizeof value, "%u", cfg->node_mask);
      break;
   case 'p':
      if (why != NULL && strcmp(why, "protected-session") == 0)
         snprintf(value, sizeof value, "1");
      else
         snprintf(value, sizeof value, "%s",
                  video_dec_guid_text(cfg->profile, guid, sizeof guid));
      break;
   case 'e':
      snprintf(value, sizeof value, "%s",
               video_dec_guid_text(cfg->encryption, guid, sizeof guid));
      break;
   case 'i':
      snprintf(value, sizeof value, "%u", cfg->interlace);
      break;
   case 's':
      snprintf(value, sizeof value, "%ux%u", cfg->width, cfg->height);
      break;
   case 'f':
      snprintf(value, sizeof value, "%u", cfg->format);
      break;
   default:
      snprintf(value, sizeof value, "%u", cfg->dpb_count);
      break;
   }

   d3d12_log_once(entry, why != NULL ? why : "reject",
                  "%s: reject field=%s value=%s profile=%s %ux%u fmt=%u, "
                  "return E_INVALIDARG (0x80070057)",
                  entry, why != NULL ? why : "unknown", value, profile_name,
                  cfg->width, cfg->height, cfg->format);
}

/* 建参的 profile 名：计划行的编码格式名，表外为 "unknown"。 */
static const char *
video_dec_profile_name(const struct VcoreCProfileRow *row)
{
   return row != NULL && row->enc != NULL ? row->enc : "unknown";
}

/* 把堆挂上登记链（加静态锁）。 */
static void
video_dec_heap_register(struct d3d12_video_decoder_heap *heap)
{
   AcquireSRWLockExclusive(&video_dec_heap_registry_lock);
   heap->next = video_dec_heap_registry;
   video_dec_heap_registry = heap;
   ReleaseSRWLockExclusive(&video_dec_heap_registry_lock);
}

/* 从登记链摘下这个堆（不在链上时什么都不做）。 */
static void
video_dec_heap_unregister(struct d3d12_video_decoder_heap *heap)
{
   struct d3d12_video_decoder_heap **link;

   AcquireSRWLockExclusive(&video_dec_heap_registry_lock);
   for (link = &video_dec_heap_registry; *link != NULL; link = &(*link)->next) {
      if (*link == heap) {
         *link = heap->next;
         break;
      }
   }
   heap->next = NULL;
   ReleaseSRWLockExclusive(&video_dec_heap_registry_lock);
}

unsigned
d3d12_video_dec_heap_registry_count(void)
{
   const struct d3d12_video_decoder_heap *heap;
   unsigned count = 0;

   AcquireSRWLockShared(&video_dec_heap_registry_lock);
   for (heap = video_dec_heap_registry; heap != NULL; heap = heap->next)
      ++count;
   ReleaseSRWLockShared(&video_dec_heap_registry_lock);
   return count;
}

void
d3d12_video_dec_heap_registry_visit(
   void (*visit)(struct d3d12_video_decoder_heap *heap, void *arg), void *arg)
{
   struct d3d12_video_decoder_heap *heap;

   if (visit == NULL)
      return;
   AcquireSRWLockExclusive(&video_dec_heap_registry_lock);
   for (heap = video_dec_heap_registry; heap != NULL; heap = heap->next)
      visit(heap, arg);
   ReleaseSRWLockExclusive(&video_dec_heap_registry_lock);
}

/* ---- 6 个入口 --------------------------------------------------------------- */

SIZE_T APIENTRY
d3d12_video_dec_calc_private_decoder_size(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_DECODER_0072 *pArgs)
{
   (void)hDrvDevice;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null decoder desc",
                     "pfnCalcPrivateVideoDecoderSize: invalid argument: pArgs "
                     "is NULL, return 0");
      return 0;
   }
   return sizeof(struct d3d12_video_decoder);
}

HRESULT APIENTRY
d3d12_video_dec_create_decoder(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_DECODER_0072 *pArgs,
   D3D12DDI_HVIDEODECODER_0020 hDrvVideoDecoder)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDrvDevice.pDrvPrivate;
   struct VcoreCProfilePlan plan;
   struct d3d12_video_dec_plan_row view;
   struct d3d12_video_dec_config cfg;
   const struct VcoreCProfileRow *row;
   struct d3d12_video_decoder *decoder;
   const struct d3d12_video_facts *facts;
   const char *why = NULL;
   unsigned codec = 0;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateVideoDecoder: invalid argument: hDevice is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null decoder desc",
                     "pfnCreateVideoDecoder: invalid argument: pArgs is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hDrvVideoDecoder.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null decoder private memory",
                     "pfnCreateVideoDecoder: invalid argument: "
                     "hDrvVideoDecoder.pDrvPrivate is NULL, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }

   facts = dev->adapter != NULL ? d3d12_adapter_video_facts(dev->adapter)
                                : NULL;
   video_dec_plan_build(facts, &plan);
   row = video_dec_plan_row(&plan, &pArgs->Configuration.DecodeProfile);
   if (row != NULL)
      codec = (unsigned)(row - plan.rows);
   video_dec_fill_config(&cfg, &pArgs->Configuration, pArgs->NodeMask,
                         pArgs->hDrvProtectedResourceSession.pDrvPrivate != NULL,
                         0);
   video_dec_row_view(row, codec, 0, 0, 0, &view);

   if (!d3d12_video_dec_check_config(row != NULL ? &view : NULL, &cfg, &why)) {
      video_dec_reject("pfnCreateVideoDecoder", why, &cfg,
                       video_dec_profile_name(row));
      return E_INVALIDARG;
   }

   decoder = (struct d3d12_video_decoder *)hDrvVideoDecoder.pDrvPrivate;
   memset(decoder, 0, sizeof *decoder);
   decoder->magic = D3D12_VIDEO_DECODER_MAGIC;
   memcpy(decoder->profile, cfg.profile, 16);
   decoder->codec = codec;
   decoder->interlace = cfg.interlace;

   d3d12_log("pfnCreateVideoDecoder: decoder %p created: profile=%s codec=%u "
             "interlace=%u",
             (void *)decoder, video_dec_profile_name(row), codec,
             (unsigned)cfg.interlace);
   return S_OK;
}

void APIENTRY
d3d12_video_dec_destroy_decoder(D3D12DDI_HDEVICE hDrvDevice,
                                D3D12DDI_HVIDEODECODER_0020 hDrvVideoDecoder)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDrvDevice.pDrvPrivate;
   struct d3d12_video_decoder *decoder;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnDestroyVideoDecoder: invalid argument: hDevice is "
                     "NULL, the decoder is not destroyed");
      return;
   }
   if (hDrvVideoDecoder.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null decoder private memory",
                     "pfnDestroyVideoDecoder: invalid argument: "
                     "hDrvVideoDecoder.pDrvPrivate is NULL, the decoder is not "
                     "destroyed");
      return;
   }
   decoder = (struct d3d12_video_decoder *)hDrvVideoDecoder.pDrvPrivate;
   if (decoder->magic != D3D12_VIDEO_DECODER_MAGIC) {
      D3D12_LOG_ONCE("decoder not created",
                     "pfnDestroyVideoDecoder: decoder %p was not created "
                     "(magic 0x%08x), the decoder is not destroyed",
                     (void *)decoder, decoder->magic);
      return;
   }

   d3d12_log("pfnDestroyVideoDecoder: decoder %p destroyed: codec=%u frames=%u",
             (void *)decoder, decoder->codec, decoder->frames);
   decoder->magic = 0;
}

SIZE_T APIENTRY
d3d12_video_dec_calc_private_heap_size(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_DECODER_HEAP_0072 *pArgs)
{
   (void)hDrvDevice;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null heap desc",
                     "pfnCalcPrivateVideoDecoderHeapSize: invalid argument: "
                     "pArgs is NULL, return 0");
      return 0;
   }
   return d3d12_video_dec_heap_size(vcore_c_dec_size());
}

HRESULT APIENTRY
d3d12_video_dec_create_heap(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_DECODER_HEAP_0072 *pArgs,
   D3D12DDI_HVIDEODECODERHEAP_0032 hDrvVideoDecoderHeap)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDrvDevice.pDrvPrivate;
   struct VcoreCProfilePlan plan;
   struct d3d12_video_dec_plan_row view;
   struct d3d12_video_dec_config cfg;
   const struct VcoreCProfileRow *row;
   struct d3d12_video_decoder_heap *heap;
   const struct d3d12_video_facts *facts;
   const char *why = NULL;
   unsigned codec = 0;
   size_t core_bytes;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateVideoDecoderHeap: invalid argument: hDevice is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null heap desc",
                     "pfnCreateVideoDecoderHeap: invalid argument: pArgs is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hDrvVideoDecoderHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null heap private memory",
                     "pfnCreateVideoDecoderHeap: invalid argument: "
                     "hDrvVideoDecoderHeap.pDrvPrivate is NULL, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }

   facts = dev->adapter != NULL ? d3d12_adapter_video_facts(dev->adapter)
                                : NULL;
   video_dec_plan_build(facts, &plan);
   row = video_dec_plan_row(&plan, &pArgs->Configuration.DecodeProfile);
   if (row != NULL)
      codec = (unsigned)(row - plan.rows);
   video_dec_fill_config(&cfg, &pArgs->Configuration, pArgs->NodeMask,
                         pArgs->hDrvProtectedResourceSession.pDrvPrivate != NULL,
                         1);
   cfg.width = pArgs->DecodeWidth;
   cfg.height = pArgs->DecodeHeight;
   cfg.format = (uint32_t)pArgs->Format;
   cfg.dpb_count = pArgs->MaxDecodePictureBufferCount;
   video_dec_row_view(row, codec, cfg.width, cfg.height, 1, &view);

   if (!d3d12_video_dec_check_config(row != NULL ? &view : NULL, &cfg, &why)) {
      video_dec_reject("pfnCreateVideoDecoderHeap", why, &cfg,
                       video_dec_profile_name(row));
      return E_INVALIDARG;
   }

   /* 运行时给的私有内存不清零，建堆按本次回答的整段私有区清零：对象头之后还有
    * VideoCoreDecoder 的存放区与紧凑参考面表，两段里的旧内容（尤其是面表里像
    * 指针的值）会让公共层的建块状态与第一次作 CurrPic 时的"这一项已建"判断出错。
    * VideoCoreDecBuild 不重置作业槽环，面表的每一项是按指针是否为空判"已建"的，
    * 所以必须在这里按整个私有区清，不能只清对象头。
    * 失败路径上运行时可能仍会调 pfnDestroyVideoDecoderHeap：先清零，魔数最后置。
    * 锁在清零之后初始化。 */
   heap = (struct d3d12_video_decoder_heap *)hDrvVideoDecoderHeap.pDrvPrivate;
   core_bytes = vcore_c_dec_size();
   memset(heap, 0, d3d12_video_dec_heap_size(core_bytes));
   InitializeSRWLock(&heap->lock);
   heap->dev = dev;
   memcpy(heap->profile, cfg.profile, 16);
   heap->codec = codec;
   heap->width = cfg.width;
   heap->height = cfg.height;
   heap->format = cfg.format;
   heap->dpb_count = cfg.dpb_count;
   heap->core_bytes = core_bytes;
   heap->magic = D3D12_VIDEO_DECODER_HEAP_MAGIC;
   video_dec_heap_register(heap);

   d3d12_log("pfnCreateVideoDecoderHeap: heap %p created: profile=%s "
             "%ux%u fmt=%u DPB=%u core=%zu bytes private=%zu bytes",
             (void *)heap, video_dec_profile_name(row), heap->width,
             heap->height, heap->format, heap->dpb_count, heap->core_bytes,
             (size_t)d3d12_video_dec_heap_size(heap->core_bytes));
   return S_OK;
}

void APIENTRY
d3d12_video_dec_destroy_heap(
   D3D12DDI_HDEVICE hDrvDevice,
   D3D12DDI_HVIDEODECODERHEAP_0032 hDrvVideoDecoderHeap)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDrvDevice.pDrvPrivate;
   struct d3d12_video_decoder_heap *heap;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnDestroyVideoDecoderHeap: invalid argument: hDevice is "
                     "NULL, the decoder heap is not destroyed");
      return;
   }
   if (hDrvVideoDecoderHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null heap private memory",
                     "pfnDestroyVideoDecoderHeap: invalid argument: "
                     "hDrvVideoDecoderHeap.pDrvPrivate is NULL, the decoder "
                     "heap is not destroyed");
      return;
   }
   heap = (struct d3d12_video_decoder_heap *)hDrvVideoDecoderHeap.pDrvPrivate;
   if (heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC) {
      D3D12_LOG_ONCE("heap not created",
                     "pfnDestroyVideoDecoderHeap: decoder heap %p was not "
                     "created (magic 0x%08x), the decoder heap is not destroyed",
                     (void *)heap, heap->magic);
      return;
   }

   /* 持锁：工作线程可能正在这个堆上执行一帧。等到锁时没有在途的帧（一帧的 run 在
    * 放锁之前已经等到本帧作业完成），随后公共层的拆除再等作业槽环里最后一个栅栏
    * 值——sync_after 一类失败后没有等到完成的路径由它兜住。等待失败且不是设备丢失
    * 时公共层置 keep_va，块不释放 32 位地址，避免在途作业访问到已经分给别的映射的
    * 地址。 */
   AcquireSRWLockExclusive(&heap->lock);
   if (heap->built) {
      d3d12_video_dec_heap_core_destroy(heap);
      heap->built = 0;
   }
   /* 10 位格式的紧凑参考面：公共层的块已放（上面一步），这里逐项放驱动自有的
    * 面。keep_va 为 1 时与公共层的块同一口径，面与地址都留着。 */
   d3d12_video_dec_heap_surfaces_release(heap);
   /* 解码时转换的后处理块与参考纹理为空时的堆内原生面：同一口径，随堆一起放。 */
   d3d12_video_dec_heap_post_release(heap);
   heap->queue = NULL;
   heap->node_home = NULL;
   heap->node_job = NULL;
   heap->worker = NULL;
   /* 魔数在锁里清：此后队列销毁的解绑遍历不再认这个堆。 */
   heap->magic = 0;
   ReleaseSRWLockExclusive(&heap->lock);
   /* 摘链放在堆锁之外：登记链锁与堆锁从不同时持有（队列销毁的遍历是链锁 → 堆锁，
    * 反着持有会成环）。 */
   video_dec_heap_unregister(heap);

   d3d12_log("pfnDestroyVideoDecoderHeap: decoder heap %p destroyed: "
             "%ux%u fmt=%u DPB=%u",
             (void *)heap, heap->width, heap->height, heap->format,
             heap->dpb_count);
}

/* ---- 队列上的"最近一帧" ---------------------------------------------------- */

/* 一项：一条队列与它最近一帧的结果。项按需分配、与队列对象同寿命：视频队列的
 * 条数由应用定，不设上限；队列销毁时摘掉这一项，此后不再解引用队列指针。 */
struct video_dec_last {
   struct d3d12_queue *queue;
   struct d3d12_video_dec_result result;
   struct video_dec_last *next;
};

static SRWLOCK video_dec_last_lock = SRWLOCK_INIT;
static struct video_dec_last *video_dec_last_list;

/* 查一项；调用方持锁。 */
static struct video_dec_last *
video_dec_last_find(struct d3d12_queue *queue)
{
   struct video_dec_last *entry;

   for (entry = video_dec_last_list; entry != NULL; entry = entry->next)
      if (entry->queue == queue)
         return entry;
   return NULL;
}

void
d3d12_video_dec_result_store(struct d3d12_queue *queue,
                             const struct d3d12_video_dec_result *result)
{
   struct video_dec_last *entry;

   if (queue == NULL || result == NULL)
      return;
   AcquireSRWLockExclusive(&video_dec_last_lock);
   entry = video_dec_last_find(queue);
   if (entry == NULL) {
      entry = (struct video_dec_last *)calloc(1, sizeof *entry);
      if (entry == NULL) {
         ReleaseSRWLockExclusive(&video_dec_last_lock);
         D3D12_LOG_ONCE("video decode last result",
                        "video: DecodeFrame queue %p: no memory for the last "
                        "frame result, the statistics query of this queue sees "
                        "the previous frame", (void *)queue);
         return;
      }
      entry->queue = queue;
      entry->next = video_dec_last_list;
      video_dec_last_list = entry;
   }
   entry->result = *result;
   ReleaseSRWLockExclusive(&video_dec_last_lock);
}

int
d3d12_video_dec_last_result(struct d3d12_queue *queue,
                            struct d3d12_video_dec_result *out)
{
   struct video_dec_last *entry;

   if (out == NULL)
      return 0;
   memset(out, 0, sizeof *out);
   if (queue == NULL)
      return 0;
   AcquireSRWLockShared(&video_dec_last_lock);
   entry = video_dec_last_find(queue);
   if (entry != NULL)
      *out = entry->result;
   ReleaseSRWLockShared(&video_dec_last_lock);
   return entry != NULL;
}

void
d3d12_video_dec_result_drop(struct d3d12_queue *queue)
{
   struct video_dec_last **link, *entry;

   if (queue == NULL)
      return;
   AcquireSRWLockExclusive(&video_dec_last_lock);
   for (link = &video_dec_last_list; *link != NULL; link = &(*link)->next) {
      if ((*link)->queue == queue) {
         entry = *link;
         *link = entry->next;
         free(entry);
         break;
      }
   }
   ReleaseSRWLockExclusive(&video_dec_last_lock);
}
