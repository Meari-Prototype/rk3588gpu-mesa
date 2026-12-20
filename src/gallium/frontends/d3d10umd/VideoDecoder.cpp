/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoDecoder.cpp --
 *    D3D11 解码器的建与毁、解码器输出视图与表面的 32 位地址。
 *
 *    覆盖五个入口（VideoFuncs.cpp 的五版表把它们挂上）：
 *      · CalcPrivateVideoDecoderSize / CreateVideoDecoder / DestroyVideoDecoder；
 *      · VideoDecoderExtension、2.0 的两个下采样入口（Enable / Update）、
 *        VideoDecoderGetHandle——写原因回不支持；
 *      · DestroyVideoDevice 经本文件的 VideoDecoderDestroyDeviceContext 拆视频
 *        上下文。
 *
 *    视频上下文：一个 D3D 设备每个视频单元至多一份上下文（VideoDevice::unit_ctx），
 *    在该单元上第一个 CreateVideoDecoder 时按打开适配器时查到的节点映射取节点序来
 *    建，留到 DestroyDevice。主上下文按格式取（VideoCaps.h 的 CodecHomeUnit）：
 *    VDPU121 的六种旧格式以本单元的那一份作主上下文（主上下文与作业上下文同一个
 *    对象，映射、作业槽环与输出栅栏都在同一处），其余格式用 VDPU381 的那一份；
 *    AV1 另用 VDPU981 的那一份提交作业。节点映射里没有所需单元时不建、写原因，
 *    建解码器失败。应用表面的 32 位映射只发生在 VDPU381 的那一份上（四种
 *    格式的主上下文；旧格式的解码单元只写按表面号的原生缓冲，应用表面由 3D 上下
 *    文写，不映射）。kmod 设备从
 *    panfrost_wddm_video_kmod_dev 取（只当不透明句柄），上下文、命令缓冲与监视
 *    栅栏经公共层的 VideoNodeCtxCreate 建。
 *
 *    解码器级缓冲、作业槽、表面号表与各格式的跨帧状态都在解码器公共层
 *    （vcore_decode.h 的 VideoCoreDecoder，嵌在本解码器的私有区里）：本文件核
 *    描述与配置之后填公共层的输入（屏、pipe、主上下文与作业上下文、编码格式、样本宽高
 *    与输出格式）调 VideoCoreDecBuild，拆时调 VideoCoreDecDestroy（先 CPU 等本解码器
 *    最后一个在途作业，再解映射、放 BO）。D3D9 的 DXVA2 解码设备用同一份。
 *
 *    输出视图：视图私有区记资源与层范围（开始帧经 VideoDecoderOutputViewSurface
 *    取）；表面整份分配在视频单元一侧映射一次、记在 Resource::video（资源销毁时
 *    等作业再解映射，VideoDecoderSurfaceUnmap）。
 *
 *    门控：kmod 视频入口、寄存器库与建缓冲的实体在 D3D10UMD_HAVE_VCODEC 下（该宏
 *    由 meson.build 在 panfrost 档定义，与链入 libpanfrost / lib_rkvcodec 同条件）。
 *    软件档没有视频设备、走不到建解码器，入口一律按原因回不支持。
 * 文档：VID-D11V-DEC
 */

/* 顺序照 VideoResource.cpp：State.h（经 DriverIncludes.h → winddk_compat.h 定好
 * NTSTATUS 与 DDI 头）先于 Video.h（直接 include d3d10umddi.h）。 */
#include "State.h"
#include "Video.h"
#include "Debug.h"

#include "VideoCaps.h"
#include "VideoDecoderState.h"
#include "VideoCore.h"        /* 视频节点上下文、kmod 入口与两向等待 */
#include "vcore_decode.h"      /* 解码器公共层（回调表、节点句柄与结束帧） */

#include "util/u_inlines.h"
#include "util/os_time.h"

#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

/* ---- 解码器私有区（hDecode.pDrvPrivate）----
 * D3D11 一侧只留与运行时相关的几项与提交状态的指针，块与跨帧状态都在公共层的
 * 解码器对象里。两种档下布局相同，CalcPrivateVideoDecoderSize 的 sizeof 一致。 */
struct VideoDecoder
{
   struct VideoDevice *vid;              /* 回指本设备（经它取视频上下文） */
   uint32_t            codec;            /* 编码格式（VideoCaps.h 的 Codec 值） */
   uint32_t            width;            /* 描述给的样本宽 */
   uint32_t            height;           /* 描述给的样本高 */
   uint32_t            output_format;    /* 描述给的 DXGI 输出格式（AV1 按它定位深） */
   int                 owns_ctx;         /* 本解码器是首建者（仅失败回退时据此拆上下文） */

   /* 帧提交的每解码器状态（VideoSubmit.cpp 拥有与解释，这里只存指针）。一块
    * 纯 POD，销毁解码器时整个释放；提交路径经 VideoDecoderBindings 拿到它。 */
   void *submit;

   /* 解码器公共层的解码器对象：块、作业槽、表面号表与各格式的跨帧状态。 */
   struct VideoCoreDecoder core;
};

/* 解码器输出视图的私有区。运行时给表面号（DXVA_PicEntry_H264.Index7Bits）在开始
 * 帧里，视图这里只记资源槽与层范围；开始帧经 VideoDecoderOutputViewSurface 取
 * 资源槽的当前身份，再按 VideoFormat.h 的布局折算亮度的 32 位地址。
 * plane[] 是这一层的亮度与色度平面别名（单层、TEXTURE_2D），只有按旧格式
 * （VDPU121）profile 建在多层数组上的视图才导入（VideoResourceLayerPlanes）：
 * 旧格式原生布局拷贝的目标平面按第 0 层画满整个别名（VideoCore.h 的
 * VideoCoreNativeDesc），多层数组的资源级别名画不到视图的层。单层资源的视图
 * 不导入，拷贝用资源级别名。 */
struct VideoDecoderOutputView
{
   ViewRef   ref;                /* 资源先销毁时由 ResourceDetachViews 摘空 */
   uint32_t  mip_slice;
   uint32_t  first_array_slice;
   uint32_t  array_size;
   struct pipe_resource *plane[2];
};

#ifdef D3D10UMD_HAVE_VCODEC

/* 日志行里 D3D11 一侧的入口名与对象名（公共层按它们拼行）。 */
static const VideoCoreDecNames k_d3d11_dec_names = {
   "CreateVideoDecoder", "DestroyVideoDecoder", "EndFrame", "video decoder"
};

/* 本文件给提交路径与资源路径的入口。VideoDecoderContextFence 供 CPU 访问前等
 * 视频栅栏（视频 → CPU）；VideoSubmitSurfaceClear 在输出视图与资源销毁时清表面
 * 号表；VideoSubmitStateFree 释放提交状态；VideoSubmitLostSink 给解码器与表面
 * 解映射的等待一个设备丢失上报口。后三者定义在 VideoSubmit.cpp。 */
VideoCoreLostSink VideoSubmitLostSink(Device *pDevice);
extern "C" int VideoDecoderContextFence(struct VideoDevice *vid, uint32_t unit,
                                        struct pan_kmod_dev **out_dev,
                                        struct vd_fence **out_fence);
extern "C" void VideoSubmitSurfaceClear(struct VideoDevice *vid,
                                        const Resource *pRes,
                                        uint32_t first_layer,
                                        uint32_t layer_count,
                                        const char *where);
extern "C" void VideoSubmitStateFree(void *state);

/* 每设备每单元一份的视频上下文（挂在 VideoDevice::unit_ctx[单元号 - 1]）。该单元上
 * 第一个解码器建，留到 DestroyVideoDevice 才拆。refcount 在各单元自己的那一份上
 * 记以它作主上下文的解码器数（VDPU381 记四种主要格式，VDPU121 记六种旧格式）。 */
struct VideoDecoderCtx : VideoNodeCtx
{
   uint32_t             refcount;      /* 以本上下文作主上下文的解码器数 */
};

static_assert(sizeof(VideoDevice::unit_ctx) / sizeof(VideoDevice::unit_ctx[0]) ==
                 (size_t)d3d10umd_vidcaps::VIDEO_UNIT_COUNT,
              "one video context slot per video unit");

/* ---- 按单元建/拆视频上下文 ---- */

/* 某单元在本设备所在适配器上的节点序（打开适配器时按节点元数据的名字查好，见
 * State.h 的 Adapter::video_node_ordinal）。没有查过、没有该单元的节点或单元号不在
 * 1～VIDEO_UNIT_COUNT 时返回 0。 */
static uint32_t
vd_unit_ordinal(const struct VideoDevice *vid, uint32_t unit)
{
   const Adapter *adapter = vid ? vid->adapter : NULL;
   if (!adapter || !adapter->video_nodes_read || unit < 1u ||
       unit > (uint32_t)d3d10umd_vidcaps::VIDEO_UNIT_COUNT)
      return 0u;
   return adapter->video_node_ordinal[unit - 1u];
}

/* 某单元的上下文；还没建时为空。 */
static struct VideoDecoderCtx *
vd_unit_ctx(const struct VideoDevice *vid, uint32_t unit)
{
   if (unit < 1u || unit > (uint32_t)d3d10umd_vidcaps::VIDEO_UNIT_COUNT)
      return NULL;
   return vid->unit_ctx[unit - 1u];
}

/* 某单元的上下文；unit 为 0 表示写它的单元还没记过，按 VDPU381 取（四种
 * 格式的作业都在那一份上提交，与记 fence_unit 之前的口径相同）。 */
static struct VideoDecoderCtx *
vd_unit_ctx_any(const struct VideoDevice *vid, uint32_t unit)
{
   return vd_unit_ctx(vid, unit != 0u ? unit
                                      : (uint32_t)d3d10umd_vidcaps::VIDEO_UNIT_VDPU381);
}

/* 一个格式的主上下文（CodecHomeUnit）：VDPU121 的六种旧格式是本单元的那一份
 * （主上下文与作业上下文同一个对象），其余格式是 VDPU381 的那一份。 */
static struct VideoDecoderCtx *
vd_home_ctx(const struct VideoDevice *vid, uint32_t codec)
{
   return vd_unit_ctx(vid, d3d10umd_vidcaps::CodecHomeUnit(
                               (d3d10umd_vidcaps::Codec)codec));
}

/* 取 unit 号单元的上下文：已有就沿用；没有时按节点映射的节点序建上下文、命令缓冲
 * 与监视栅栏（VideoNodeCtxCreate）。节点映射里没有该单元时不建，写一行（对象
 * video decoder、字段单元名、取值 0）。失败回空，原因已写；*created 带出这一次是否
 * 新建。 */
static struct VideoDecoderCtx *
vd_unit_ctx_get(struct VideoDevice *vid, struct pan_kmod_dev *dev, uint32_t unit,
                bool *created)
{
   *created = false;
   if (unit < 1u || unit > (uint32_t)d3d10umd_vidcaps::VIDEO_UNIT_COUNT) {
      /* 格式不在能力表里时 CodecUnit 返回 0；能走到这里的格式都在表里，这一支是防御。 */
      DebugPrintf("video: CreateVideoDecoder REJECT object=video decoder field=unit "
                  "value=%u expected=1..%u\n", (unsigned)unit,
                  (unsigned)d3d10umd_vidcaps::VIDEO_UNIT_COUNT);
      return NULL;
   }
   const uint32_t i = unit - 1u;
   /* 单元 6 在名字表里没有名字（编码单元，用户态不用）；走到这里时日志写占位名。 */
   const char *name = d3d10umd_vidcaps::VIDEO_NODE_NAMES[i].name;
   if (name == NULL)
      name = "(unit without a name)";

   if (vid->unit_ctx[i])
      return vid->unit_ctx[i];

   const uint32_t ordinal = vd_unit_ordinal(vid, unit);
   if (ordinal == 0u) {
      /* 按单元号各一个计数：缺不同单元是不同原因，各写第一次。 */
      static unsigned nomap_log[d3d10umd_vidcaps::VIDEO_UNIT_COUNT];
      if (d3d10umd_log_slot(&nomap_log[i])) {
         DebugPrintf("video: CreateVideoDecoder REJECT object=video decoder field=%s "
                     "value=0 (the node map has no node for unit %u; see the "
                     "'node-map' part of the caps summary line)\n", name,
                     (unsigned)unit);
      }
      return NULL;
   }

   VideoDecoderCtx *ctx = (VideoDecoderCtx *)calloc(1, sizeof *ctx);
   if (!ctx) {
      DebugPrintf("video: CreateVideoDecoder out of memory (object=%s video context "
                  "value=%u B)\n", name, (unsigned)sizeof *ctx);
      return NULL;
   }
   if (VideoNodeCtxCreate(dev, ordinal, unit, ctx) != 0) {
      if (unit == d3d10umd_vidcaps::VIDEO_UNIT_VDPU981) {
         DebugPrintf("video: CreateVideoDecoder build AV1 video context failed "
                     "(object=video context field=NodeOrdinal value=%u; node 2 needs "
                     "Parameters\\VideoAv1=1 and a finished AV1 power-on chain, see the "
                     "kernel line 'vdec: node 2 not reported')\n", (unsigned)ordinal);
      }
      free(ctx);
      return NULL;
   }
   vid->unit_ctx[i] = ctx;
   *created = true;
   if (unit == d3d10umd_vidcaps::VIDEO_UNIT_VDPU981) {
      DebugPrintf("video: AV1 video context created (node %u, hcontext=0x%llX)\n",
                  (unsigned)ordinal, (unsigned long long)ctx->hcontext);
   }
   return ctx;
}

/* 拆 unit 号单元的上下文并清空槽位（没有时什么都不做）。 */
static void
vd_unit_ctx_destroy(struct VideoDevice *vid, uint32_t unit)
{
   VideoDecoderCtx *ctx = vid->unit_ctx[unit - 1u];
   if (!ctx)
      return;

   /* 视频处理硬件的作业也提交在这份上下文的监视栅栏上（单元 7）：拆之前先 CPU
    * 等它最后提交的值。表面已先于设备销毁（运行时的约定），等到之后作业不会再
    * 访问已解映射或已归还的地址。 */
   if (unit == (uint32_t)d3d10umd_vidcaps::VIDEO_UNIT_RGA3 &&
       ctx->fence_value != 0u && ctx->fence_value != (uint64_t)UINT64_MAX) {
      const VideoCoreLostSink lost = VideoSubmitLostSink(vid->device);
      const int wr = VideoCoreCpuWait(ctx->dev, &ctx->fence, ctx->fence_value,
                                      &lost, "rga3-context-destroy");
      if (wr != 0) {
         static unsigned wait_log = 0;
         if (d3d10umd_log_slot(&wait_log)) {
            DebugPrintf("video: RGA3 context destroy wait failed ret=%d "
                        "fence=%llu hcontext=0x%llX\n", wr,
                        (unsigned long long)ctx->fence_value,
                        (unsigned long long)ctx->hcontext);
         }
      }
   }

   VideoNodeCtxDestroy(ctx);
   free(ctx);
   vid->unit_ctx[unit - 1u] = NULL;
}

/* 视频处理硬件（RGA3）的上下文（R3）：与解码器共用按单元的槽。已有就回它；
 * 没有时按节点映射的节点序建上下文、命令缓冲与监视栅栏（单元 7）。节点映射
 * 没有该单元时返回 NULL 并写一行（对象 video context、字段单元名、取值 0）。 */
struct VideoNodeCtx *
VideoVpHwCtx(struct VideoDevice *vid, uint32_t unit)
{
   if (!vid)
      return NULL;
   if (unit < 1u || unit > (uint32_t)d3d10umd_vidcaps::VIDEO_UNIT_COUNT) {
      DebugPrintf("video: RGA3 video processing context refused (object=video "
                  "context field=unit value=%u expected=1..%u)\n", (unsigned)unit,
                  (unsigned)d3d10umd_vidcaps::VIDEO_UNIT_COUNT);
      return NULL;
   }

   const uint32_t i = unit - 1u;
   if (vid->unit_ctx[i])
      return vid->unit_ctx[i];

   const char *name = d3d10umd_vidcaps::VIDEO_NODE_NAMES[i].name;
   if (name == NULL)
      name = "(unit without a name)";

   const uint32_t ordinal = vd_unit_ordinal(vid, unit);
   if (ordinal == 0u) {
      static unsigned nomap_log[d3d10umd_vidcaps::VIDEO_UNIT_COUNT];
      if (d3d10umd_log_slot(&nomap_log[i])) {
         DebugPrintf("video: RGA3 video processing context refused (object=video "
                     "context field=%s value=0 (the node map has no node for unit "
                     "%u; see the 'node-map' part of the caps summary line))\n",
                     name, (unsigned)unit);
      }
      return NULL;
   }

   struct pan_kmod_dev *dev = panfrost_wddm_video_kmod_dev(vid->screen);
   if (!dev) {
      static unsigned nodev_log = 0;
      if (d3d10umd_log_slot(&nodev_log)) {
         DebugPrintf("video: RGA3 video processing context refused (object=video "
                     "context field=kmod_dev value=NULL (not CSF or kmod not "
                     "built))\n");
      }
      return NULL;
   }

   VideoDecoderCtx *ctx = (VideoDecoderCtx *)calloc(1, sizeof *ctx);
   if (!ctx) {
      DebugPrintf("video: RGA3 video processing context out of memory "
                  "(object=video context value=%u B)\n", (unsigned)sizeof *ctx);
      return NULL;
   }
   if (VideoNodeCtxCreate(dev, ordinal, unit, ctx) != 0) {
      free(ctx);
      return NULL;
   }
   vid->unit_ctx[i] = ctx;

   /* 单元名写进这一行：RGA3 与 IEP2 都经本入口建上下文，各写第一次。 */
   static unsigned created_log[d3d10umd_vidcaps::VIDEO_UNIT_COUNT];
   if (d3d10umd_log_slot(&created_log[i])) {
      DebugPrintf("video: %s video processing context created (node %u, "
                  "hcontext=0x%llX)\n", name, (unsigned)ordinal,
                  (unsigned long long)ctx->hcontext);
   }
   return ctx;
}

/* 视频处理硬件的 32 位映射用的上下文（选分页队列），次序见 VideoCaps.h 的
 * VpHwMapUnit：有解码主上下文（VDPU381）时用它（与解码同一做法），否则节点映射里
 * 有 RGA3 时用 RGA3 的，再否则有 IEP2 时用 IEP2 的（后两者第一次用到时建）。 */
struct VideoNodeCtx *
VideoVpHwMapCtx(struct VideoDevice *vid)
{
   if (!vid)
      return NULL;
   VideoDecoderCtx *ctx =
      vd_unit_ctx(vid, d3d10umd_vidcaps::VIDEO_UNIT_VDPU381);
   if (ctx)
      return ctx;

   d3d10umd_vidcaps::VideoNodeMap map = d3d10umd_vidcaps::VideoNodeMapEmpty();
   for (uint32_t u = 1u; u <= (uint32_t)d3d10umd_vidcaps::VIDEO_UNIT_COUNT; ++u)
      map.ordinal[u - 1u] = vd_unit_ordinal(vid, u);
   const uint32_t unit = d3d10umd_vidcaps::VpHwMapUnit(false, map);
   if (unit == 0u) {
      static unsigned nomap_log = 0;
      if (d3d10umd_log_slot(&nomap_log)) {
         DebugPrintf("video: video processing map context refused (object=video "
                     "context field=node-map value=0 (no VDPU381 context on this "
                     "device and the node map has neither RGA3 nor IEP2))\n");
      }
      return NULL;
   }
   return VideoVpHwCtx(vid, unit);
}

/* 本设备解码器链的挂与摘（VideoDevice::decoders）。 */
static void
vd_link(struct VideoDevice *vid, struct VideoCoreDecoder *core)
{
   core->next = vid->decoders;
   vid->decoders = core;
}

static void
vd_unlink(struct VideoDevice *vid, struct VideoCoreDecoder *core)
{
   for (struct VideoCoreDecoder **pp = &vid->decoders; *pp; pp = &(*pp)->next) {
      if (*pp == core) {
         *pp = core->next;
         core->next = NULL;
         return;
      }
   }
}

/* ---- 表面的 32 位地址 ---- */

/* 表面的整份分配在视频单元一侧映射一次，地址记在 Resource::video（map_va /
 * map_size）。映射必须在建视频上下文之后做：第一次建上下文时影子页表的首次填充
 * 跳过，此后的映射由叶级同步写进影子（开发板实测）。输出视图早于第一个解码器建立时
 * 没有上下文可映射，返回 1 延后；首次提交时再调本入口。
 * codec 是视图（建视图时按 profile 行）或本帧解码器（提交路径）的编码格式：
 * 旧格式的解码单元只写按表面号的原生缓冲，应用表面由 3D 上下文写，视频单元一侧
 * 不需要映射，直接返回 0（视图与提交路径仍然调本入口）。
 * 返回 0 = 已映射（或本来就有、旧格式不需要），1 = 延后（原因写一次），-1 = 失败
 * （原因已写）。 */
int
VideoDecoderSurfaceMap(struct VideoDevice *vid, uint32_t codec,
                       struct VideoResource *v)
{
   if (!vid || !v)
      return -1;
   if (v->map_va != 0)
      return 0;
   if (d3d10umd_vidcaps::CodecIsVdpu121((d3d10umd_vidcaps::Codec)codec))
      return 0;

   VideoDecoderCtx *ctx = vd_home_ctx(vid, codec);
   if (!ctx) {
      static unsigned defer_log = 0;
      if (d3d10umd_log_slot(&defer_log)) {
         DebugPrintf("video: surface 32-bit map deferred (object=video surface "
                     "field=video context value=NULL; mapped at first decode use)\n");
      }
      return 1;
   }
   if (v->hAllocation == 0 || v->layout.total_size == 0) {
      static unsigned noalloc_log = 0;
      if (d3d10umd_log_slot(&noalloc_log)) {
         DebugPrintf("video: surface 32-bit map failed (object=video surface "
                     "field=hAllocation value=0x%x size=%llu fmt=%u %ux%u)\n",
                     v->hAllocation, (unsigned long long)v->layout.total_size,
                     v->dxgi_format, v->width, v->height);
      }
      return -1;
   }

   /* kmod 按页向下取整，调用方给页对齐的字节数（层大小已按 4096 取整，
    * 这里再兜一次）。 */
   const uint64_t bytes = vfmtAlignUp(v->layout.total_size, 4096);
   uint64_t va = 0;
   if (VideoCoreMap32(ctx->dev, &ctx->cmdbuf, v->hAllocation, bytes, &va) != 0) {
      static unsigned vdmap_log = 0;
      if (d3d10umd_log_slot(&vdmap_log)) {
         DebugPrintf("video: surface 32-bit map failed (object=video surface "
                     "field=alloc value=0x%x bytes=%llu fmt=%u %ux%u array=%u)\n",
                     v->hAllocation, (unsigned long long)bytes, v->dxgi_format,
                     v->width, v->height, v->array_size);
      }
      return -1;
   }

   v->map_va = va;
   v->map_size = bytes;
   static unsigned ok_log = 0;
   if (d3d10umd_log_slot(&ok_log)) {
      DebugPrintf("video: surface mapped fmt=%u %ux%u array=%u alloc=0x%x "
                  "va=0x%llX bytes=%llu\n", v->dxgi_format, v->width, v->height,
                  v->array_size, v->hAllocation, (unsigned long long)va,
                  (unsigned long long)bytes);
   }
   return 0;
}

/* 提交路径的取数口：公共层的提交绑定，state 交出本结构里挂提交状态的位置（内容
 * 与释放都由提交路径处理）。解码器没建好（CreateVideoDecoder 中途失败）或没有
 * 视频上下文时返回 false，出参清零。 */
bool
VideoDecoderBindings(struct VideoDecoder *dec, struct d3d10umd_viddec::SubmitBindings *out)
{
   if (!out)
      return false;
   memset(out, 0, sizeof *out);
   if (!dec || !dec->vid || !vd_home_ctx(dec->vid, dec->codec))
      return false;
   if (!VideoCoreDecBindings(&dec->core, out))
      return false;
   out->state = &dec->submit;
   return true;
}

/* 按解码器指针交出它的公共层对象（开始帧选槽与结束帧用）。解码器没建成时回
 * NULL。 */
struct VideoCoreDecoder *
VideoDecoderCore(struct VideoDecoder *dec)
{
   return dec && dec->core.built ? &dec->core : NULL;
}

/* CPU 访问视频格式资源前等视频栅栏时用的取数口（VideoResource.cpp 的
 * VideoSyncBeforeCpuAccess 调）。栅栏取写这份表面的那个单元的那一份（资源的
 * fence_unit）：四种主要格式在 VDPU381，JPEG 类格式在 RKJPEGD；每个单元的
 * 栅栏是各自的时间线，等错了单元的值会等一个到不了的点。unit 为 0 时按 VDPU381
 * 取。旧格式的解码单元不写应用表面
 * （VideoDecoderSurfaceMap 不映射，输出资源的 fence_value 不记视频栅栏值），
 * 它的 CPU 等待走资源记的 3D 提交点（Video.h 的 b10_point）。没有视频上下文
 * 或栅栏没建出来返回 0；成功返回 1 并交出 kmod 设备与视频栅栏。栅栏地址指向上下文
 * 内的对象，上下文随设备存活。 */
extern "C" int
VideoDecoderContextFence(struct VideoDevice *vid, uint32_t unit,
                         struct pan_kmod_dev **out_dev,
                         struct vd_fence **out_fence)
{
   if (out_dev)
      *out_dev = NULL;
   if (out_fence)
      *out_fence = NULL;

   VideoDecoderCtx *ctx = vid ? vd_unit_ctx_any(vid, unit)
                              : NULL;
   if (!ctx || ctx->fence.handle == 0)
      return 0;

   if (out_dev)
      *out_dev = ctx->dev;
   if (out_fence)
      *out_fence = &ctx->fence;
   return 1;
}

#else /* !D3D10UMD_HAVE_VCODEC */

/* 软件档没有视频设备与 kmod 传输，解码器建不起来；保留私有区类型让
 * CalcPrivateVideoDecoderSize 的 sizeof 与建/毁入口在两档下都编得过。
 * 表面入口同样留空实现：软件屏不建视频资源，走不到这里。 */
struct VideoDecoderCtx { uint32_t unused; };

int
VideoDecoderSurfaceMap(struct VideoDevice *vid, uint32_t codec,
                       struct VideoResource *v)
{
   (void)vid;
   (void)codec;
   (void)v;
   return -1;
}

/* 软件档没有视频上下文：两个 RGA3 上下文入口回空（软件屏不建 VideoDevice、
 * 走不到视频处理）。 */
struct VideoNodeCtx *
VideoVpHwCtx(struct VideoDevice *vid, uint32_t unit)
{
   (void)vid;
   (void)unit;
   return NULL;
}

struct VideoNodeCtx *
VideoVpHwMapCtx(struct VideoDevice *vid)
{
   (void)vid;
   return NULL;
}

bool
VideoDecoderBindings(struct VideoDecoder *dec, struct d3d10umd_viddec::SubmitBindings *out)
{
   if (out)
      memset(out, 0, sizeof *out);
   (void)dec;
   return false;
}

struct VideoCoreDecoder *
VideoDecoderCore(struct VideoDecoder *dec)
{
   (void)dec;
   return NULL;
}

extern "C" int
VideoDecoderContextFence(struct VideoDevice *vid, uint32_t unit,
                         struct pan_kmod_dev **out_dev,
                         struct vd_fence **out_fence)
{
   (void)vid;
   (void)unit;
   if (out_dev)
      *out_dev = NULL;
   if (out_fence)
      *out_fence = NULL;
   return 0;
}

#endif /* D3D10UMD_HAVE_VCODEC */


/* ---- GUID / 配置的核对（VideoCaps.h 的现成判定）---- */

static d3d10umd_vidcaps::CapsGuid
guid_to_caps(const GUID &g)
{
   d3d10umd_vidcaps::CapsGuid c;
   c.a = (uint32_t)g.Data1;
   c.b = (uint16_t)g.Data2;
   c.c = (uint16_t)g.Data3;
   for (int i = 0; i < 8; ++i)
      c.d[i] = (uint8_t)g.Data4[i];
   return c;
}

/* 本设备的能力计划（VideoCaps.cpp 的 VideoCapsPlanFor，与能力入口同一份读数与判定）。
 * 取不到时回一份一个 profile 都不报的计划（BuildProfilePlan 对全 0 读数的结果）。 */
bool VideoCapsPlanFor(VideoDevice *vid, d3d10umd_vidcaps::ProfilePlan *out);

static d3d10umd_vidcaps::ProfilePlan
plan_from_video_device(struct VideoDevice *vid)
{
   d3d10umd_vidcaps::ProfilePlan plan;
   if (!VideoCapsPlanFor(vid, &plan)) {
      d3d10umd_vidcaps::VideoState none;
      memset(&none, 0, sizeof none);
      plan = d3d10umd_vidcaps::BuildProfilePlan(false, 0u, false, 0u, none,
                                                d3d10umd_vidcaps::VideoNodeMapEmpty());
   }
   return plan;
}


/* ---- 表面解映射、输出视图的三个入口与取数 ---- */

/* 资源销毁前调：先 CPU 等视频上下文上已提交的最后一个作业，再解映射。解映射
 * 把这段 32 位地址整块释放，所以要等的不只是最后一次写本表面的作业：本表面
 * 还可能是后面某个作业的参考帧，那个作业只记在它自己的输出表面上。视频上下文
 * 按提交次序执行，等到最高的已提交值，用过本表面的作业就都完成了。还没有
 * 作业时为 0，不等；设备丢失的饱和值（UINT64_MAX）不拿来等。视频上下文已拆时
 * 不释放地址（地址随分配销毁由系统收回），只写一行并清记录。未映射
 * （map_va = 0）时什么都不做。 */
void
VideoDecoderSurfaceUnmap(struct VideoDevice *vid, struct VideoResource *v)
{
   if (!v || v->map_va == 0)
      return;

#ifdef D3D10UMD_HAVE_VCODEC
   /* 等待与解映射在写这份表面的那个单元的上下文上做（资源的 fence_unit：四种已
    * 上板格式在 VDPU381，JPEG 类格式在 RKJPEGD；每个单元的栅栏是各自的时间线）。
    * 旧格式的应用表面不映射，map_va 为 0 在上面已经返回。 */
   const uint32_t unit = v->fence_unit;
   VideoDecoderCtx *ctx = vid ? vd_unit_ctx_any(vid, unit)
                              : NULL;
   if (ctx) {
      const uint64_t last = ctx->fence_value > v->fence_value ? ctx->fence_value
                                                              : v->fence_value;
      bool keep_va = false;
      if (last != 0 && last != (uint64_t)UINT64_MAX) {
         const VideoCoreLostSink lost = VideoSubmitLostSink(vid->device);
         const int wr = VideoCoreCpuWait(ctx->dev, &ctx->fence, last, &lost,
                                         "surface-unmap");
         if (wr != 0) {
            /* 设备丢失（-ENODEV）时视频单元不再运行，仍然释放地址。其它失败
             * 说明没有等到作业完成：地址不释放，留到分配销毁时由系统收回。 */
            keep_va = wr != -ENODEV;
            static unsigned wait_log = 0;
            if (d3d10umd_log_slot(&wait_log)) {
               DebugPrintf("video: surface unmap wait fence ret=%d fence=%llu "
                           "fmt=%u %ux%u (object=video surface field=32-bit "
                           "address value=%s va=0x%llX)\n", wr,
                           (unsigned long long)last, v->dxgi_format, v->width,
                           v->height, keep_va ? "kept" : "released",
                           (unsigned long long)v->map_va);
            }
         }
      }
      if (!keep_va)
         pan_wddm_kmod_video_unmap(ctx->dev, v->map_va, v->map_size,
                                   ctx->cmdbuf.paging_queue);
   } else {
      static unsigned noctx_log = 0;
      if (d3d10umd_log_slot(&noctx_log)) {
         DebugPrintf("video: surface 32-bit unmap skipped (object=video surface "
                     "field=video context value=NULL va=0x%llX)\n",
                     (unsigned long long)v->map_va);
      }
   }
#else
   (void)vid;
#endif

   v->map_va = 0;
   v->map_size = 0;
}

/* 开始帧由输出视图取资源与层范围。返回 0 成功；视图为空或没建好回 -1。 */
int
VideoDecoderOutputViewSurface(D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView,
                              Resource **out_res, uint32_t *out_first_slice,
                              uint32_t *out_slice_count)
{
   if (out_res)
      *out_res = NULL;
   if (out_first_slice)
      *out_first_slice = 0;
   if (out_slice_count)
      *out_slice_count = 0;

   const VideoDecoderOutputView *view =
      (const VideoDecoderOutputView *)hView.pDrvPrivate;
   Resource *res = view ? view->ref.owner : NULL;
   if (!view || !res || !res->resource) {
      static unsigned rej_detached = 0;
      if (d3d10umd_log_slot(&rej_detached)) {
         DebugPrintf("video: VideoDecoderOutputViewSurface REJECT object=output "
                     "view view=%p field=resource value=%p pipe-resource=%p "
                     "(the resource was detached or has no current identity)\n",
                     (void *)view, (void *)res,
                     res ? (void *)res->resource : NULL);
      }
      return -1;
   }

   if (out_res)
      *out_res = res;
   if (out_first_slice)
      *out_first_slice = view->first_array_slice;
   if (out_slice_count)
      *out_slice_count = view->array_size;
   return 0;
}

/* 开始帧由输出视图取这一层的亮度与色度平面别名（旧格式原生布局拷贝的目标平面，
 * VideoCore.h 的 VideoCoreNativeDesc.dst）。多层数组是建视图时按层另导的单层别名
 * （VideoResourceLayerPlanes，记在视图里），单层资源是资源级别名；多层数组而视图
 * 不是按旧格式的 profile 建的（没有按层的别名）回空——公共层的拷贝画第 0 层，
 * 这一层的目标拿不到。别名是借用引用（视图与资源活着就有效），调用方只在当帧用。
 * 返回 0 成功；视图为空或没建好回 -1（out 两项清空）。 */
int
VideoDecoderOutputViewPlanes(D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView,
                             struct pipe_resource *out_planes[2])
{
   out_planes[0] = out_planes[1] = NULL;

   const VideoDecoderOutputView *view =
      (const VideoDecoderOutputView *)hView.pDrvPrivate;
   Resource *res = view ? view->ref.owner : NULL;
   if (!view || !res || !res->video)
      return -1;

   const struct VideoResource *v = res->video;
   for (uint32_t p = 0; p < 2u; ++p) {
      if (view->plane[p]) {
         out_planes[p] = view->plane[p];
         continue;
      }
      struct pipe_resource *alias = v->alias[p];
      /* 多层数组的资源级别名按第 0 层画：没有按层另导的别名时这一层的目标拿不到。 */
      out_planes[p] = alias && alias->target == PIPE_TEXTURE_2D_ARRAY ? NULL : alias;
   }
   return 0;
}

SIZE_T APIENTRY
VideoDecOutputViewCalcSize(
   D3D10DDI_HDEVICE hDevice,
   CONST D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *pCreateView)
{
   (void)hDevice;
   (void)pCreateView;
   return sizeof(VideoDecoderOutputView);
}

/* 建解码器输出视图：核 profile 与资源格式相符、资源带 BIND_DECODER、是二维
 * 纹理（含二维数组）、层范围在资源内（D3D11.3 §5.3.11 的
 * 视频视图只对 Video Resource 成立）。不符写对象、字段与取值，返回 E_INVALIDARG。
 * 通过后把资源与层范围记进视图私有区，并给表面的整份分配映射 32 位地址
 * （视频上下文未建时延后，首次提交再映射）。 */
HRESULT APIENTRY
VideoDecOutputViewCreate(
   D3D10DDI_HDEVICE hDevice,
   CONST D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *pCreateView,
   D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView,
   D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW hRTView)
{
   (void)hRTView;

   Device *pDevice = CastDevice(hDevice);
   VideoDecoderOutputView *view = (VideoDecoderOutputView *)hView.pDrvPrivate;
   if (view)
      memset(view, 0, sizeof *view);

   if (!pDevice || !pDevice->video || !pCreateView || !view) {
      static unsigned rej_dev = 0;
      if (d3d10umd_log_slot(&rej_dev)) {
         DebugPrintf("video: CreateVideoDecoderOutputView REJECT object=output view "
                     "field=VideoDevice value=%p (entry only for panfrost D3D11.1+ "
                     "devices)\n", pDevice ? (void *)pDevice->video : NULL);
      }
      return E_INVALIDARG;
   }
   struct VideoDevice *vid = pDevice->video;

   Resource *pRes = CastResource(pCreateView->hDrvResource);
   if (!pRes || !pRes->video || pRes->video->is_buffer) {
      static unsigned rej_res = 0;
      if (d3d10umd_log_slot(&rej_res)) {
         DebugPrintf("video: CreateVideoDecoderOutputView REJECT object=output view "
                     "field=hDrvResource value=%p (not a video texture)\n",
                     pCreateView->hDrvResource.pDrvPrivate);
      }
      return E_INVALIDARG;
   }
   struct VideoResource *v = pRes->video;

   /* profile 必须是本设备要报的，且资源格式等于该 profile 的输出格式。 */
   const d3d10umd_vidcaps::CapsGuid prof =
      guid_to_caps(pCreateView->DecodeProfile);
   const d3d10umd_vidcaps::ProfilePlan plan = plan_from_video_device(vid);
   const d3d10umd_vidcaps::ProfileRow *row =
      d3d10umd_vidcaps::FindProfile(prof);
   bool reported = false;
   for (uint32_t i = 0; i < plan.reportedCount; ++i)
      if (d3d10umd_vidcaps::GuidEqual(plan.reportedGuids[i], prof))
         reported = true;
   if (!reported) {
      static unsigned rej_prof = 0;
      if (d3d10umd_log_slot(&rej_prof)) {
         DebugPrintf("video: CreateVideoDecoderOutputView REJECT object=output view "
                     "field=DecodeProfile value=0x%08lx reason=%s\n",
                     (unsigned long)pCreateView->DecodeProfile.Data1,
                     row ? "profile-not-reported" : "unknown-profile");
      }
      return E_INVALIDARG;
   }
   if (row && !d3d10umd_vidcaps::ProfileAcceptsOutput(*row, v->dxgi_format)) {
      static unsigned rej_fmt = 0;
      if (d3d10umd_log_slot(&rej_fmt)) {
         DebugPrintf("video: CreateVideoDecoderOutputView REJECT object=output view "
                     "field=resource.Format value=%u expected=%u or %u (profile %s)\n",
                     v->dxgi_format, row->outputFormat, row->outputFormatAlt, row->enc);
      }
      return E_INVALIDARG;
   }

   /* 只有按解码布局排的表面能建输出视图：带 BIND_DECODER 且 CPU 映射不到
    * （is_decoder，判定见 vfmtDecoderLayout；带 BIND_DECODER 的纹理只收 NV12、
    * P010 与 YUY2）。可映射的纹理按 Height 排，色度起点不满足解码单元的 64 行
    * 对齐。 */
   if (!v->is_decoder) {
      static unsigned rej_bind = 0;
      if (d3d10umd_log_slot(&rej_bind)) {
         DebugPrintf("video: CreateVideoDecoderOutputView REJECT object=output view "
                     "field=BindFlags value=0x%x expected=BIND_DECODER on a texture "
                     "without CPU access (a CPU-mappable texture is laid out with "
                     "its Height, not the 64-row aligned height)\n",
                     pRes->BindFlags);
      }
      return E_INVALIDARG;
   }

   /* 二维纹理或二维数组：建视频格式资源时只按这两种导入平面别名，其余维度无法创建
    * 资源。 */
   struct pipe_resource *alias = v->alias[0];
   if (!alias || (alias->target != PIPE_TEXTURE_2D &&
                  alias->target != PIPE_TEXTURE_2D_ARRAY)) {
      static unsigned rej_dim = 0;
      if (d3d10umd_log_slot(&rej_dim)) {
         DebugPrintf("video: CreateVideoDecoderOutputView REJECT object=output view "
                     "field=resource.Target value=%u expected=TEXTURE2D or "
                     "TEXTURE2D_ARRAY\n", alias ? (unsigned)alias->target : 0u);
      }
      return E_INVALIDARG;
   }

   /* 层号在范围内：视频格式资源只收 MipLevels 为 1，层范围须落在数组内。 */
   if (pCreateView->MipSlice != 0) {
      static unsigned rej_mip = 0;
      if (d3d10umd_log_slot(&rej_mip)) {
         DebugPrintf("video: CreateVideoDecoderOutputView REJECT object=output view "
                     "field=MipSlice value=%u expected=0\n", pCreateView->MipSlice);
      }
      return E_INVALIDARG;
   }
   if (pCreateView->ArraySize == 0 ||
       pCreateView->FirstArraySlice >= v->array_size ||
       pCreateView->ArraySize > v->array_size - pCreateView->FirstArraySlice) {
      static unsigned rej_layer = 0;
      if (d3d10umd_log_slot(&rej_layer)) {
         DebugPrintf("video: CreateVideoDecoderOutputView REJECT object=output view "
                     "field=FirstArraySlice value=%u ArraySize=%u expected<=%u "
                     "(array=%u)\n", pCreateView->FirstArraySlice,
                     pCreateView->ArraySize, v->array_size, v->array_size);
      }
      return E_INVALIDARG;
   }

#ifdef D3D10UMD_HAVE_VCODEC
   /* 表面的 32 位地址：映射失败这一帧就解不了，建视图时报错。旧格式的解码单元
    * 不写应用表面，VideoDecoderSurfaceMap 对旧格式不映射。 */
   const d3d10umd_vidcaps::Codec view_codec =
      row ? row->codec : d3d10umd_vidcaps::CODEC_H264;
   if (VideoDecoderSurfaceMap(vid, (uint32_t)view_codec, v) < 0)
      return E_FAIL;

   /* 旧格式的拷贝目标：多层数组的资源级别名按第 0 层画（公共层的拷贝不取层号），
    * 本层另导一份单层的平面别名记在视图里（VideoResourceLayerPlanes）；导入失败
    * 旧格式没有可画的层，建视图时报错。单层资源不导入，拷贝用资源级别名。 */
   if (d3d10umd_vidcaps::CodecIsVdpu121(view_codec) && v->alias[0] &&
       v->alias[0]->target == PIPE_TEXTURE_2D_ARRAY &&
       VideoResourceLayerPlanes(vid->screen, v, pCreateView->FirstArraySlice,
                                view->plane) != 0) {
      static unsigned rej_alias = 0;
      if (d3d10umd_log_slot(&rej_alias)) {
         DebugPrintf("video: CreateVideoDecoderOutputView REJECT object=output view "
                     "field=planeAlias value=NULL layer=%u fmt=%u %ux%u array=%u "
                     "(the legacy native copy needs this layer's R8 and R8G8 plane "
                     "aliases)\n", pCreateView->FirstArraySlice, v->dxgi_format,
                     v->width, v->height, v->array_size);
      }
      return E_FAIL;
   }
#endif

   view->mip_slice = pCreateView->MipSlice;
   view->first_array_slice = pCreateView->FirstArraySlice;
   view->array_size = pCreateView->ArraySize;
   ViewRefLink(&view->ref, pRes, VIEW_VIDEO, view);
   return S_OK;
}

/* 拆输出视图：先取仍有效的资源槽清表面号表，再摘下 ViewRef。该视图层范围对应
 * 的表面号项从各解码器的表面号表里清掉——视图拆掉后这一号可能被复用成别的
 * 资源，留着已解映射的地址会让后续帧拿它当参考。原因写
 * "output-view-destroyed"。旧格式的表项存的是按号的原生块地址（按亮度地址
 * 清不到），VideoSubmitSurfaceClear 对旧格式解码器改按号清（D3D11 的表面号与
 * 视图层同号，与 D3D9 一侧解码目标的子资源号同一口径）。按层另导的平面别名
 * 随视图放掉。之后清私有区。 */
VOID APIENTRY
VideoDecOutputViewDestroy(D3D10DDI_HDEVICE hDevice,
                          D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView)
{
   VideoDecoderOutputView *view = (VideoDecoderOutputView *)hView.pDrvPrivate;
   Resource *res = view ? view->ref.owner : NULL;
   if (view && res) {
#ifdef D3D10UMD_HAVE_VCODEC
      /* 无编解码时没有表面号表：提交状态与表面映射在 VideoSubmit.cpp 里随
       * D3D10UMD_HAVE_VCODEC 不编，这里没有要清的项。 */
      Device *pDevice = CastDevice(hDevice);
      if (pDevice && pDevice->video) {
         VideoSubmitSurfaceClear(pDevice->video, res,
                                 view->first_array_slice, view->array_size,
                                 "output-view-destroyed");
      }
#else
      (void)hDevice;
#endif
   }
   if (view) {
      ViewRefUnlink(&view->ref);
      pipe_resource_reference(&view->plane[0], NULL);
      pipe_resource_reference(&view->plane[1], NULL);
      memset(view, 0, sizeof *view);
   }
}


/* ---- 五个入口 ---- */

SIZE_T APIENTRY
VideoDecCalcPrivateSize(D3D10DDI_HDEVICE hDevice,
                        CONST D3D11_1DDIARG_CREATEVIDEODECODER *pCreateVideoDecoder)
{
   (void)hDevice;
   (void)pCreateVideoDecoder;
   return sizeof(VideoDecoder);
}

HRESULT APIENTRY
VideoDecCreate(D3D10DDI_HDEVICE hDevice,
               CONST D3D11_1DDIARG_CREATEVIDEODECODER *pCreateVideoDecoder,
               D3D11_1DDI_HDECODE hDecode,
               D3D11_1DDI_HRTDECODE hRTDecode)
{
   (void)hRTDecode;

   Device *pDevice = CastDevice(hDevice);
   if (!pDevice || !pDevice->video) {
      DebugPrintf("video: CreateVideoDecoder REJECT object=video decoder "
                  "field=VideoDevice value=NULL (entry only for panfrost "
                  "D3D11.1+ devices)\n");
      return E_INVALIDARG;
   }
   struct VideoDevice *vid = pDevice->video;

   VideoDecoder *dec = (VideoDecoder *)hDecode.pDrvPrivate;
   memset(dec, 0, sizeof *dec);
   dec->vid = vid;

   const D3D11_1DDI_VIDEO_DECODER_DESC &desc = pCreateVideoDecoder->Desc;
   const D3D11_1DDI_VIDEO_DECODER_CONFIG &cfg = pCreateVideoDecoder->Config;
   dec->width = (uint32_t)desc.SampleWidth;
   dec->height = (uint32_t)desc.SampleHeight;

   /* 描述与配置按 VideoCaps.h 核（与能力表同一组判定，不另写一份）。 */
   const d3d10umd_vidcaps::CapsGuid prof = guid_to_caps(desc.Guid);
   const d3d10umd_vidcaps::ProfilePlan plan = plan_from_video_device(vid);
   const d3d10umd_vidcaps::ProfileRow *row = d3d10umd_vidcaps::FindProfile(prof);

   bool reported = false;
   for (uint32_t i = 0; i < plan.reportedCount; ++i)
      if (d3d10umd_vidcaps::GuidEqual(plan.reportedGuids[i], prof))
         reported = true;
   if (!reported) {
      DebugPrintf("video: CreateVideoDecoder REJECT object=video decoder "
                  "field=profile.guid value=0x%08lx reason=%s\n",
                  (unsigned long)desc.Guid.Data1,
                  row ? "profile-not-reported" : "unknown-profile");
      return E_INVALIDARG;
   }
   /* 输出格式与尺寸按该 profile 的行核：H.264、VP9 profile 0、HEVC Main 只收
    * NV12，HEVC Main10 与 VP9 profile 2 只收 P010，AV1 Main 收 NV12（8 位码流）与
    * P010（10 位码流）；尺寸按格式的界。 */
   const d3d10umd_vidcaps::Codec codec = row ? row->codec : d3d10umd_vidcaps::CODEC_H264;
   const bool format_ok = row
      ? d3d10umd_vidcaps::ProfileAcceptsOutput(*row, (uint32_t)desc.OutputFormat)
      : (uint32_t)desc.OutputFormat == (uint32_t)d3d10umd_vidcaps::OUTPUT_FORMAT_NV12;
   if (!format_ok) {
      DebugPrintf("video: CreateVideoDecoder REJECT object=video decoder "
                  "field=OutputFormat value=%u expected=%u or %u (profile %s)\n",
                  (unsigned)desc.OutputFormat,
                  row ? (unsigned)row->outputFormat : 103u,
                  row ? (unsigned)row->outputFormatAlt : 0u,
                  row ? row->enc : "?");
      return E_INVALIDARG;
   }
   dec->output_format = (uint32_t)desc.OutputFormat;
   if (!d3d10umd_vidcaps::DecoderSizeSupportedFor(codec, dec->width, dec->height)) {
      const d3d10umd_vidcaps::CodecLimits lim = d3d10umd_vidcaps::LimitsForCodec(codec);
      DebugPrintf("video: CreateVideoDecoder REJECT object=video decoder "
                  "field=size value=%ux%u expected=%u..%ux%u..%u%s (profile %s)\n",
                  dec->width, dec->height, lim.minWidth, lim.maxWidth,
                  lim.minHeight, lim.maxHeight, lim.evenOnly ? " even" : "",
                  row ? row->enc : "?");
      return E_INVALIDARG;
   }
   dec->codec = (uint32_t)codec;
   {
      /* 四项逐项比，不符时写那一项自己的字段名与取值（加密 GUID 写第一个分量，
       * 应取值是 DXVA_NoEncrypt）。次序与 D3D9 一侧的 DecodeConfigFirstDiff 相同：
       * 三个加密 GUID 在前，ConfigBitstreamRaw 在后。 */
      d3d10umd_vidcaps::DecoderConfigSpec spec =
         d3d10umd_vidcaps::DecoderConfigSpecForProfile(prof, plan);
      const struct {
         const char *field;
         const GUID *given;
         d3d10umd_vidcaps::CapsGuid expected;
      } guids[3] = {
         { "ConfigBitstreamEncryption", &cfg.guidConfigBitstreamEncryption,
           spec.guidConfigBitstreamEncryption },
         { "ConfigMBcontrolEncryption", &cfg.guidConfigMBcontrolEncryption,
           spec.guidConfigMBcontrolEncryption },
         { "ConfigResidDiffEncryption", &cfg.guidConfigResidDiffEncryption,
           spec.guidConfigResidDiffEncryption },
      };
      for (unsigned i = 0; i < 3; ++i) {
         if (!d3d10umd_vidcaps::GuidEqual(guid_to_caps(*guids[i].given),
                                          guids[i].expected)) {
            DebugPrintf("video: CreateVideoDecoder REJECT object=video decoder "
                        "field=%s value=0x%08lX expected=NoEncrypt profile=%s\n",
                        guids[i].field, (unsigned long)guids[i].given->Data1,
                        row ? row->enc : "?");
            return E_INVALIDARG;
         }
      }
      if (cfg.ConfigBitstreamRaw != spec.configBitstreamRaw) {
         DebugPrintf("video: CreateVideoDecoder REJECT object=video decoder "
                     "field=ConfigBitstreamRaw value=%u expected=%u profile=%s\n",
                     (unsigned)cfg.ConfigBitstreamRaw,
                     (unsigned)spec.configBitstreamRaw, row ? row->enc : "?");
         return E_INVALIDARG;
      }
   }

#ifdef D3D10UMD_HAVE_VCODEC
   struct pan_kmod_dev *dev = panfrost_wddm_video_kmod_dev(vid->screen);
   if (!dev) {
      DebugPrintf("video: CreateVideoDecoder REJECT object=video decoder "
                  "field=kmod_dev value=NULL (not CSF or kmod not built)\n");
      return E_INVALIDARG;
   }

   /* 主上下文按格式取（CodecHomeUnit）：VDPU121 的六种旧格式以本单元的那一份作
    * 主上下文，其余格式是 VDPU381 的那一份（32 位映射走它的分页队列）；作业上下文
    * 是该格式所在单元（CodecUnit）的那一份。旧格式的主上下文与作业上下文是同一个
    * 对象（映射、作业槽环与输出栅栏都在同一处，不需要每帧接力栅栏），H.264、HEVC
    * 与 VP9 的作业单元也是主上下文，AV1 的作业单元是 VDPU981。主上下文先建；节点
    * 序都取打开适配器时查到的节点映射。 */
   const uint32_t home_unit =
      d3d10umd_vidcaps::CodecHomeUnit((d3d10umd_vidcaps::Codec)dec->codec);
   const uint32_t job_unit =
      d3d10umd_vidcaps::CodecUnit((d3d10umd_vidcaps::Codec)dec->codec);
   bool home_created = false;
   VideoDecoderCtx *home = vd_unit_ctx_get(vid, dev, home_unit, &home_created);
   if (!home)
      return E_FAIL;
   dec->owns_ctx = home_created ? 1 : 0;
   home->refcount++;

   bool job_created = false;
   VideoDecoderCtx *job = job_unit == home_unit
      ? home : vd_unit_ctx_get(vid, dev, job_unit, &job_created);

   /* 公共层的解码器：块按主上下文映射，作业在作业上下文上提交。 */
   struct VideoCoreDecoder *core = &dec->core;
   memset(core, 0, sizeof *core);
   /* 接点表与它的上下文：表按解码器取一份模板，上下文是本设备的 3D 上下文（公共层
    * 的映射、两向等待与日志都按它做）。 */
   core->ops = *VideoCoreDecodeOps();
   core->ops.ctx = vid->pipe;
   core->node_home = home;
   core->node_job = job;
   core->codec = dec->codec;
   core->width = dec->width;
   core->height = dec->height;
   core->output_dxgi = dec->output_format;
   core->names = &k_d3d11_dec_names;
   core->lost = VideoSubmitLostSink(pDevice);

   /* 作业上下文无法创建时原因已在 vd_unit_ctx_get 写过。已建成的作业上下文留到
    * DestroyVideoDevice，同一单元的下一个解码器沿用；这里只拆本解码器首建的主
    * 上下文。 */
   if (!job || VideoCoreDecBuild(core) != 0) {
      if (home->refcount)
         home->refcount--;
      if (dec->owns_ctx)
         vd_unit_ctx_destroy(vid, home_unit);
      return E_FAIL;
   }
   vd_link(vid, core);
   return S_OK;
#else
   DebugPrintf("video: CreateVideoDecoder REJECT object=video decoder "
               "field=vcodec value=absent (built without register library)\n");
   return E_NOTIMPL;
#endif
}

VOID APIENTRY
VideoDecDestroy(D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecode)
{
   (void)hDevice;
   VideoDecoder *dec = (VideoDecoder *)hDecode.pDrvPrivate;
   if (!dec || !dec->vid)
      return;

#ifdef D3D10UMD_HAVE_VCODEC
   /* 公共层先 CPU 等本解码器最后一个在途作业（AV1 另等作业上下文上的），再解映射并
    * 放掉全部块；视频上下文留到 DestroyVideoDevice，不在这里拆。解码器计数记在
    * 它自己的主上下文（CodecHomeUnit）那一项上。 */
   vd_unlink(dec->vid, &dec->core);
   VideoCoreDecDestroy(&dec->core);
   VideoDecoderCtx *ctx = vd_home_ctx(dec->vid, dec->codec);
   if (ctx && ctx->refcount)
      ctx->refcount--;

   /* 帧提交的每解码器状态（VideoSubmit.cpp 建的一块 POD）随解码器释放；
    * 无编解码时没有这块状态（VideoSubmit.cpp 随 D3D10UMD_HAVE_VCODEC 不编），
    * 也就没有要释放的。 */
   VideoSubmitStateFree(dec->submit);
   dec->submit = NULL;
#else
   (void)dec;
#endif
}

HRESULT APIENTRY
VideoDecExtension(D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecode,
                  CONST D3D11_1DDIARG_VIDEODECODEREXTENSION *pExtension)
{
   (void)hDevice;
   (void)hDecode;
   static unsigned cnt = 0;
   if (d3d10umd_log_slot(&cnt)) {
      DebugPrintf("video: VideoDecoderExtension unsupported (object=video decoder "
                  "field=Function value=%u)\n",
                  pExtension ? (unsigned)pExtension->Function : 0u);
   }
   return E_NOTIMPL;
}

HRESULT APIENTRY
VideoDecGetHandle(D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecode,
                  HANDLE *pContentProtectionHandle)
{
   (void)hDevice;
   (void)hDecode;
   if (pContentProtectionHandle)
      *pContentProtectionHandle = NULL;
   static unsigned cnt = 0;
   if (d3d10umd_log_slot(&cnt)) {
      DebugPrintf("video: VideoDecoderGetHandle unsupported (object=video decoder "
                  "field=contentProtection reason=no-protected-path)\n");
   }
   /* 本驱动没有受保护内容的通路：只写原因、出参清零，回不支持。 */
   return E_NOTIMPL;
}

HRESULT APIENTRY
VideoDecEnableDownsampling(D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecode,
                           D3DDDI_COLOR_SPACE_TYPE InputColorSpace,
                           CONST D3D11_1DDI_VIDEO_DECODER_DESC *pOutputDesc,
                           D3DDDI_COLOR_SPACE_TYPE OutputColorSpace,
                           UINT ReferenceFrameCount)
{
   (void)hDevice;
   (void)hDecode;
   (void)InputColorSpace;
   (void)pOutputDesc;
   (void)OutputColorSpace;
   (void)ReferenceFrameCount;
   /* 下采样三种查询答不支持：入口写原因回不支持。 */
   static unsigned cnt = 0;
   if (d3d10umd_log_slot(&cnt)) {
      DebugPrintf("video: VideoDecoderEnableDownsampling unsupported "
                  "(object=video decoder field=downsampling reason=not-advertised)\n");
   }
   return E_NOTIMPL;
}

HRESULT APIENTRY
VideoDecUpdateDownsampling(D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecode,
                           CONST D3D11_1DDI_VIDEO_DECODER_DESC *pOutputDesc,
                           D3DDDI_COLOR_SPACE_TYPE OutputColorSpace)
{
   (void)hDevice;
   (void)hDecode;
   (void)pOutputDesc;
   (void)OutputColorSpace;
   static unsigned cnt = 0;
   if (d3d10umd_log_slot(&cnt)) {
      DebugPrintf("video: VideoDecoderUpdateDownsampling unsupported "
                  "(object=video decoder field=downsampling reason=not-advertised)\n");
   }
   return E_NOTIMPL;
}


/* ---- 设备级拆除（DestroyVideoDevice 调）---- */

void
VideoDecoderDestroyDeviceContext(struct VideoDevice *vid)
{
#ifdef D3D10UMD_HAVE_VCODEC
   if (!vid)
      return;
   /* 每个解码器应先于设备销毁（DestroyVideoDecoder 已放各自缓冲），这里拆上下文
    * 本体：栅栏 → 命令缓冲 → 上下文。各单元的作业上下文先拆，VDPU381 的主上下文
    * 最后拆：32 位映射在主上下文的分页队列上。 */
   for (uint32_t unit = (uint32_t)d3d10umd_vidcaps::VIDEO_UNIT_COUNT;
        unit > (uint32_t)d3d10umd_vidcaps::VIDEO_UNIT_VDPU381; --unit)
      vd_unit_ctx_destroy(vid, unit);
   vd_unit_ctx_destroy(vid, d3d10umd_vidcaps::VIDEO_UNIT_VDPU381);
#else
   (void)vid;
#endif
}
