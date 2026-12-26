/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9VideoResource.cpp --
 *    D3D9 视频格式资源（NV12、P010、YUY2、AYUV）的建、开、放。
 *
 *    与 D3D11 一侧的视频格式资源（VideoResource.cpp）同一套装法：一次
 *    pfnAllocateCb 建整份分配，按 VideoFormat.h 的布局把每个平面导入一个 pipe
 *    资源（平面别名），初始数据按平面写入。布局不在这里算：行距、对齐高度、
 *    平面偏移、层大小与 Compact 区全部经 D3D9VideoState.h 转给
 *    vfmtComputeLayout 取，别名的尺寸经 vfmtPlaneExtent 取。
 *
 *    三种用途（D3D9VideoState.h 的 VideoPurpose）决定对齐高度：
 *      · 设有 DecodeRenderTarget 位的 NV12、P010 按 align(Height, 64) 排（解码
 *        绑定），P010 另带一块紧凑区；子资源数即层数，子资源号即层号。
 *      · 离屏表面、设有 VideoProcessRenderTarget 位的表面与纹理按 Height 排。
 *    不受理的组合（带解码位的 YUY2 与 AYUV、同时置两位、奇数宽高、多 mip、
 *    多重采样、立方体与体纹理）按原因拒绝，日志写对象、字段与取值。
 *
 *    共享：建方把 宽、Height、层数与绑定写进资源级私有数据 RKG_SURF_PRIV，
 *    行距写布局的行距；打开方按同一模板重算布局，行距取创建方写的值
 *    （VideoFormatLayout.h 的 vfmtLayoutWithPitch），布局的总大小不超过打开的分配
 *    大小。
 *
 *    Lock 与压缩缓冲也在这个文件：
 *      · 按逻辑高度排的表面（离屏、纹理、视频处理的渲染目标）直接映射平面
 *        别名，返回亮度起点与行距，程序按 行距 × Height 找色度平面。
 *      · 解码目标按对齐高度排，色度平面在 行距 × align(Height, 64)，与程序
 *        按 Lock 返回的行距算出的位置不同。Lock 时在 3D 上下文按平面把这一层
 *        复制进一份逻辑高度排的暂存（单层，布局函数同建资源），映射暂存；
 *        可写锁在 Unlock 时复制回解码目标的这一层，然后放掉暂存。
 *      · Lock 之前要在 CPU 上等该表面最后一次解码的视频栅栏，等待与判定在
 *        解码一侧（D3D9VideoDecode.cpp 的 D3D9VideoWaitBeforeLock），这里在
 *        复制进暂存之前调它；DoNotWait 的锁遇到未满足的点回"还在画"。
 *      · 压缩缓冲（九种格式之一、设有 DecodeCompressedBuffer 位）任何 Pool
 *        都只建 CPU 后备存储，宽度即字节数；Lock 返回后备存储里的指针，解码
 *        一侧经 D3D9VideoCompressedBufferData 取同一块。
 *
 *    旧格式（VDPU121）原生布局拷贝的目标平面也在这里
 *    （D3D9VideoResourceNativePlanes）：解码目标这一层的 R8 亮度与 R8G8 色度
 *    平面别名。多层数组按层另导一份单层别名（每层一份存在资源上），单层资源
 *    交资源级别名；公共层的拷贝按第 0 层画满整个别名（D3D11 一侧同一做法）。
 * 文档：VID-D9V-DEC
 */

#include "D3D9Private.h"

#include "D3D9Video.h"
#include "D3D9VideoState.h"
#include "Debug.h"
#include "VideoB10State.h"
/* 解码目标的 32 位映射走公共层的同一个入口（VideoCoreMap32），与 D3D11 一侧
 * 的视频表面映射同一份实现。 */
#include "VideoCore.h"
#include "VideoCoreVp.h"
#include "VideoResourceSlot.h"

#include "rk3588gpu_wddm.h"
#include "OpenAllocPriv.h"
#include "frontend/winsys_handle.h"
#include "UmdPolicy.h"       /* DDI_BIND_DECODER 的位值，与 D3D10/11 前端同一处 */

#include "util/u_inlines.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace d3d10umd_d9vstate;

/* 三处格式值同值：本文件的常量（D3D9VideoState.h）、D3D9Private.h 的
 * D3D9_FMT_*、D3D9VideoCaps.h 的 FMT_*。D3D9Adapter.cpp 已核对后两者，这里
 * 核对本文件与 D3D9Private.h。 */
static_assert(FMT_NV12 == (uint32_t)D3D9_FMT_NV12 &&
              FMT_P010 == (uint32_t)D3D9_FMT_P010 &&
              FMT_YUY2 == (uint32_t)D3D9_FMT_YUY2 &&
              FMT_AYUV == (uint32_t)D3D9_FMT_AYUV,
              "video format values match D3D9Private.h");
/* 共享私有数据的绑定位：D3D9VideoState.h 写死，这里对齐 SDK 头的
 * D3D10_DDI_BIND_DECODER。 */
static_assert(BIND_DECODER == d3d10umd_policy::DDI_BIND_DECODER,
              "BIND_DECODER matches UmdPolicy.h");
static_assert(sizeof(RKG_SURF_PRIV) == 56,
              "RKG_SURF_PRIV is 56 bytes (driver/rk3588gpu_wddm.h)");
/* 九种压缩缓冲格式的取值：D3D9VideoState.h 写死 150～158，这里对齐 SDK 头的
 * D3DDDIFORMAT。 */
static_assert(FMT_PICTUREPARAMSDATA == (uint32_t)D3DDDIFMT_PICTUREPARAMSDATA &&
              FMT_MACROBLOCKDATA == (uint32_t)D3DDDIFMT_MACROBLOCKDATA &&
              FMT_RESIDUALDIFFERENCEDATA ==
                 (uint32_t)D3DDDIFMT_RESIDUALDIFFERENCEDATA &&
              FMT_DEBLOCKINGDATA == (uint32_t)D3DDDIFMT_DEBLOCKINGDATA &&
              FMT_INVERSEQUANTIZATIONDATA ==
                 (uint32_t)D3DDDIFMT_INVERSEQUANTIZATIONDATA &&
              FMT_SLICECONTROLDATA == (uint32_t)D3DDDIFMT_SLICECONTROLDATA &&
              FMT_BITSTREAMDATA == (uint32_t)D3DDDIFMT_BITSTREAMDATA &&
              FMT_MOTIONVECTORBUFFER == (uint32_t)D3DDDIFMT_MOTIONVECTORBUFFER &&
              FMT_FILMGRAINBUFFER == (uint32_t)D3DDDIFMT_FILMGRAINBUFFER,
              "compressed buffer formats match d3dukmdt.h");
/* 一个子资源的锁状态。解码目标的锁另有一份逻辑高度排的暂存，Unlock 时放掉；
 * 可写锁在放掉之前复制回解码目标的这一层。notify_count 是这一层还挂着几次
 * notify-only 锁：视频格式表面没有 CPU 后备可交，驻留通知只记次数，解锁时按
 * 次数配对。 */
struct D3D9VideoLayerLock
{
   struct D3D9VideoSurface *staging;
   unsigned                 notify_count;
};

/* 旧格式（VDPU121）原生布局拷贝的目标平面：一个子资源一份单层的 R8 亮度与
 * R8G8 色度别名（多层数组的资源级别名按第 0 层画，画不到别的层）。 */
struct D3D9VideoLayerPlanes
{
   struct pipe_resource *plane[2];
};

/* 一块视频格式资源的布局与平面别名。资源销毁时随之释放。 */
struct D3D9VideoSurface
{
   uint32_t format;      /* D3DDDIFORMAT 原值 */
   uint32_t dxgi_format; /* RKG_SURF_PRIV.Format 里装的值 */
   uint32_t width;       /* 每层的宽与逻辑高度（别名尺寸的输入） */
   uint32_t height;
   uint32_t layers;      /* 子资源数：子资源号即层号 */
   unsigned purpose;     /* d3d10umd_d9vstate::VideoPurpose */
   struct VfmtInfo info;
   struct VfmtLayout layout;
   D3DKMT_HANDLE allocation;
   /* 平面别名：亮度与色度；打包格式只有第 0 项。第 0 项同时是
    * D3D9Resource::pipe_resource 的那一份引用（见 D3D9VideoResourceRelease）。 */
   struct pipe_resource *alias[2];
   /* 紧凑区（只有按解码绑定建的 P010 有）：R8_UINT，解码单元按 32 位地址
    * 写，3D 上下文转换时采样。 */
   struct pipe_resource *compact[2];
   /* YUY2 的全宽取样别名（R8G8_R8B8_UNORM，宽为像素宽，与平面别名同一份分配、
    * 同一行距），视频处理取样用；纹理单元按 4:2:2 还原每个像素的 Y、U、V。其余
    * 格式为空；导入失败时也为空，视频处理按缺别名拒绝。 */
   struct pipe_resource *packed422;
   /* 视频处理的分量视图：每层一组（layers 项），第一次把这一层当视频处理的输入
    * 时建（D3D9VideoResourceChannels），资源释放时放。vp_pipe 是建它们的上下文。 */
   struct VideoCoreVpChannels *vp_channels;
   struct pipe_context        *vp_pipe;
   /* 旧格式原生布局拷贝的按层平面别名：多层数组的解码目标每层一份（layers 项，
    * 第一次作旧格式解码目标时导入，见 D3D9VideoResourceNativePlanes），单层资源
    * 不导入（资源级别名就是单层）。资源释放时放。 */
   struct D3D9VideoLayerPlanes *native_planes;
   /* 每个子资源一项的锁状态（layers 项，第一次 Lock 时分配）。表面数组在程序
    * 看来是多个独立表面，各子资源分别锁、分别判忙；映射本身记在
    * D3D9SubResource::transfer 上。 */
   struct D3D9VideoLayerLock *locks;

   /* 解码目标：整份分配在视频单元一侧的 32 位映射（首次当解码目标用时在
    * map_node 号节点的上下文上映射一次，0 = 还没映射；资源销毁时解映射），以及
    * 最后一次解码写它的视频栅栏值（结束帧提交成功时写）。
    * read_wait_value 是最近一次已经在 3D 上下文上排过等待的值：同一个值不必再排
    * 一次（之后排进 3D 上下文的工作都在那次等待之后）。 */
   uint64_t map_va;
   uint64_t map_size;
   unsigned map_node;
   uint64_t fence_value;
   uint64_t read_wait_value;

   /* 视频处理硬件（RGA3）用过这块表面时记下的上下文与栅栏值（32 位映射沿用上面的
    * map_va：视频单元的地址空间是同一份，解码目标与 RGA3 共用；RGA3 先映射时
    * map_node 记它取的节点，资源销毁时按同一节点解映射）。作业未完成时解映射会
    * 造成视频 IOMMU 页错误，所以销毁与 CPU 访问之前先 CPU 等它。 */
   struct VideoVpHwUse vp_hw;
};

/* 建、开、放与解码取址的拒绝与失败原因，每个原因一位（D3D9VideoLogOncef），
 * 同一原因只写第一次，不同原因各写自己的第一行。建资源与打开共享表面的形态
 * 判定各占一段（同一判定值在两个入口是两个原因）。Lock 与压缩缓冲的原因见本文件
 * 下方的 LockReject 与 CompressedCreateReject。 */
enum VideoResourceLog {
   RES_LOG_CREATE_SHAPE = 0,                          /* + ShapeVerdict */
   RES_LOG_OPEN_SHAPE = RES_LOG_CREATE_SHAPE + SHAPE_VERDICT_COUNT,
   RES_LOG_COLLECTION = RES_LOG_OPEN_SHAPE + SHAPE_VERDICT_COUNT,
                                                      /* + CollectionVerdict */
   RES_LOG_CREATE_USER_MEMORY = RES_LOG_COLLECTION + COLLECT_VERDICT_COUNT,
   RES_LOG_INIT_PITCH,          /* 初始数据的 SysMemPitch 放不下一行 */
   RES_LOG_TOTAL_SIZE,          /* 布局总大小超过 32 位 */
   RES_LOG_ALLOCATE,            /* pfnAllocateCb 失败 */
   RES_LOG_DEALLOCATE,          /* 失败清理时 pfnDeallocateCb 失败 */
   RES_LOG_CREATE_IMPORT,       /* 建方的平面别名导入失败 */
   RES_LOG_INIT_MAP,            /* 初始数据的平面映射失败 */
   RES_LOG_OPEN_PRIV,           /* 打开方的 RKG_SURF_PRIV 不可信 */
   RES_LOG_OPEN_PITCH,          /* 打开方：创建方的行距排不下 */
   RES_LOG_OPEN_SIZE,           /* 打开方：布局大于分配 */
   RES_LOG_OPEN_NO_PRIV2,       /* 打开方：分配不带 RKG_ALLOC_PRIV2，拒绝 */
   RES_LOG_OPEN_IMPORT,         /* 打开方的平面别名导入失败 */
   RES_LOG_STAGING_IMPORT,      /* Lock 的暂存导入失败 */
   RES_LOG_COMPRESSED_USER_MEMORY, /* 压缩缓冲带 UserMemory */
   RES_LOG_TARGET_ADDRESS,      /* 不是解码目标或层号越界 */
   RES_LOG_TARGET_MAP,          /* 解码目标的 32 位映射失败 */
   RES_LOG_TARGET_ABOVE_4G,     /* 解码目标一层的起点超过 4 GiB */
   RES_LOG_B10,                 /* P010 转换的前提不成立 */
   RES_LOG_PACKED422,           /* YUY2 的全宽取样别名导入失败 */
   RES_LOG_VP_CHANNELS,         /* 视频处理的分量视图无法创建 */
   RES_LOG_NATIVE_PLANES,       /* 旧格式拷贝的按层平面别名不可用或导入失败 */
   RES_LOG_VP_SURFACE,          /* 视频处理硬件的表面描述不可用（层号、地址） */
   RES_LOG_VP_MAP,              /* 视频处理硬件的 32 位映射失败 */
   RES_LOG_COUNT
};
static volatile LONG s_video_resource_logged[D3D9_VIDEO_LOG_WORDS(RES_LOG_COUNT)];

/* D3D9Video.h 的"同一原因只写第一次"。定义放在本文件：本文件随建资源一路链进
 * 每个用到视频格式资源的单测与驱动，能力查询（D3D9Adapter.cpp、D3D9VideoCaps.cpp）也调它。 */
void
D3D9VideoLogOncef(volatile LONG *logged, unsigned reason, bool warn,
                  const char *format, ...)
{
   char message[512];
   va_list ap;
   const LONG bit = (LONG)(1u << (reason % 32u));

   if (InterlockedOr(&logged[reason / 32u], bit) & bit)
      return;
   va_start(ap, format);
   vsnprintf(message, sizeof message, format, ap);
   va_end(ap);
   message[sizeof(message) - 1] = '\0';
   DebugPrintfV("d3d9ddi: %s", message);
   if (warn)
      DebugPrintf("WARNING: d3d9ddi: %s", message);
   else
      DebugPrintf("d3d9ddi: %s", message);
}

/* 暂存的释放（定义在 Lock 一节；资源销毁时可能还挂着一次没解锁的锁）。 */
static void VideoStagingRelease(D3D9VideoSurface *staging);

/* 形态拒绝：写对象、字段与取值，返回 E_INVALIDARG。 */
static void
VideoRejectShape(D3DDDIARG_CREATERESOURCE *data, const Shape &s,
                 unsigned verdict)
{
   D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_CREATE_SHAPE + verdict, true,
                     "video resource rejected object=CreateResource resource=%p "
                     "format=%u size=%ux%u layers=%u mip=%u samples=%u "
                     "decode-rt=%d video-process-rt=%d texture=%d cube=%d "
                     "volume=%d shared=%d reason=%s\n",
                     data->hResource, s.format, s.width, s.height, s.layers,
                     s.mip_levels, s.sample_count, s.decode_rt ? 1 : 0,
                     s.vp_rt ? 1 : 0, s.texture ? 1 : 0, s.cube ? 1 : 0,
                     s.volume ? 1 : 0, data->Flags.SharedResource ? 1 : 0,
                     ShapeVerdictName(verdict));
}

/* 关键行限频：前 3 个资源各写一行，之后每 256 个一行。 */
static bool
VideoKeyLine(D3D9Device *device)
{
   const unsigned n = device->video_resource_lines++;
   return n < 3 || (n % 256u) == 0;
}

/* 一个平面别名：按布局填 winsys_handle 与 pipe 模板，经显式层距路线导入。
 * height 是逻辑高度，不是对齐高度（原因见 VideoFormat.h 的 vfmtPlaneExtent）。
 * alloc_size 是整份分配的大小：建方交自己请求的 RKG_ALLOC_PRIV2.Size，打开方交
 * 分配私有数据里创建方写的 RKG_ALLOC_PRIV2.Size；panfrost 拿它作 BO 大小并核
 * "平面偏移 + 平面数据"不越出分配。owned 建方 1、打开方 0。 */
static struct pipe_resource *
VideoImportAlias(D3D9Device *device, enum pipe_format format,
                 uint32_t alias_width, uint32_t alias_height, uint64_t offset,
                 uint64_t stride, const struct VfmtLayout *layout,
                 uint32_t layers, UINT bind, uint64_t alloc_size,
                 D3DKMT_HANDLE allocation, HANDLE runtime_handle, int owned)
{
   struct pipe_resource templ;
   struct winsys_handle wh;

   memset(&templ, 0, sizeof templ);
   templ.target = layers > 1 ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D;
   templ.format = format;
   templ.width0 = alias_width;
   templ.height0 = alias_height;
   templ.depth0 = 1;
   templ.array_size = layers;
   templ.last_level = 0;
   templ.nr_samples = 1;
   templ.nr_storage_samples = 1;
   templ.bind = bind;
   templ.usage = PIPE_USAGE_DEFAULT;

   memset(&wh, 0, sizeof wh);
   wh.type = WINSYS_HANDLE_TYPE_WDDM_ALLOCATION;
   wh.handle = (void *)(uintptr_t)allocation;
   wh.stride = (unsigned)stride;
   wh.offset = (unsigned)offset;
   wh.array_stride = (unsigned)layout->array_stride;
   wh.size = alloc_size;
   wh.modifier = (uint64_t)d3d10umd_d9alloc::MODIFIER_LINEAR;
   wh.wddm_owned = (unsigned)owned;
   wh.wddm_hrt_resource = runtime_handle;

   return device->screen->resource_from_handle(device->screen, &templ, &wh,
                                               PIPE_USAGE_DEFAULT);
}

/* 平面与紧凑区的别名一起导入。返回 0 表示失败，已导入的别名由调用方放掉。 */
static int
VideoImportPlanes(D3D9Device *device, D3D9VideoSurface *v, UINT bind,
                  uint64_t alloc_size, D3DKMT_HANDLE allocation,
                  HANDLE runtime_handle, int owned)
{
   for (uint32_t p = 0; p < v->info.num_planes; ++p) {
      uint32_t w = 0, h = 0;
      if (!vfmtPlaneExtent(&v->info, v->width, v->height, p, &w, &h))
         return 0;
      v->alias[p] = VideoImportAlias(device,
                                     d3d10umd_d9vcaps::VideoFormatPlanePipe(
                                        v->format, p),
                                     w, h, v->layout.plane_offset[p],
                                     v->layout.row_pitch, &v->layout, v->layers,
                                     bind, alloc_size, allocation,
                                     runtime_handle, owned);
      if (!v->alias[p])
         return 0;
   }

   if (v->layout.compact_pitch == 0)
      return 1;

   /* 紧凑区只由本驱动读写，两个平面的尺寸与 D3D11 一侧同一口径，取
    * b10CompactExtent：行宽 = 一行宽个 10 位样本的字节数，行数 = 该平面的
    * 逻辑行数（转换只处理有内容的行）。 */
   for (uint32_t p = 0; p < 2u; ++p) {
      uint32_t w = 0, h = 0;
      b10CompactExtent(v->width, v->height, p, &w, &h);
      v->compact[p] = VideoImportAlias(device, PIPE_FORMAT_R8_UINT, w, h,
                                       v->layout.compact_offset[p],
                                       v->layout.compact_pitch, &v->layout,
                                       v->layers, PIPE_BIND_SAMPLER_VIEW,
                                       alloc_size, allocation, runtime_handle,
                                       owned);
      if (!v->compact[p])
         return 0;
   }
   return 1;
}

/* YUY2 的全宽取样别名（D3D9VideoSurface::packed422）：R8G8_R8B8_UNORM，宽为
 * 像素宽，行距与平面别名相同。panfrost 在 v7 以上把这个格式映射为 YUYV8、按
 * 4:2:2 还原色度 [参考: src/panfrost/lib/pan_format.c 的 R8G8_R8B8_UNORM 行]。
 * 别的格式不导入；导入失败不让建资源失败，写一行原因，视频处理按缺别名拒绝。 */
static void
VideoImportPacked422(D3D9Device *device, D3D9VideoSurface *v, uint64_t alloc_size,
                     D3DKMT_HANDLE allocation, HANDLE runtime_handle, int owned,
                     const char *object)
{
   v->packed422 = NULL;
   if (v->dxgi_format != (uint32_t)DXGIF_YUY2)
      return;
   v->packed422 = VideoImportAlias(device, PIPE_FORMAT_R8G8_R8B8_UNORM, v->width,
                                   v->height, v->layout.plane_offset[0],
                                   v->layout.row_pitch, &v->layout, v->layers,
                                   PIPE_BIND_SAMPLER_VIEW, alloc_size, allocation,
                                   runtime_handle, owned);
   if (!v->packed422) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_PACKED422, true,
                        "video resource NOT-APPLIED object=%s field=packed422-alias "
                        "value=NULL fmt=%u %ux%u layers=%u pitch=%llu "
                        "allocation=0x%x (the full-width R8G8_R8B8 alias could not "
                        "be imported; video processing of this YUY2 surface is "
                        "refused)\n", object, v->format, v->width, v->height,
                        v->layers, (unsigned long long)v->layout.row_pitch,
                        allocation);
   }
}

/* 已经导入成功的别名个数（平面、紧凑区与全宽取样别名）。失败收尾按它与归属经
 * VideoResourceSlot.h 的 UnwindReleaseOf 定分配由谁收回：建方的别名按 wddm_owned
 * 导入，最后一个自有 BO 放时 kmod 按 hRTResource 发 Deallocate2。 */
static unsigned
VideoImportedAliasCount(const D3D9VideoSurface *v)
{
   return (v->alias[0] ? 1u : 0u) + (v->alias[1] ? 1u : 0u) +
          (v->compact[0] ? 1u : 0u) + (v->compact[1] ? 1u : 0u) +
          (v->packed422 ? 1u : 0u);
}

static void
VideoReleaseAllocation(D3D9Device *device, HANDLE runtime_handle,
                       D3DKMT_HANDLE allocation);

/* 建资源在分配建成之后失败时的唯一收尾：放掉已导入的别名与紧凑区，分配只销毁
 * 一次。已有自有别名导入成功时，分配随它们的最后一次放由 kmod 按 hRTResource
 * 销毁 [参考: src/panfrost/lib/kmod/pan_wddm_kmod.c 的 bo_free 对
 * PAN_WDDM_BO_IMPORTED_OWNED 的处理]，前端再发 pfnDeallocateCb 会对已销毁的资源
 * 再销毁一次；一个都没导入成功时才由前端显式收回。第 0 个平面别名的引用可能已交
 * 给 resource->pipe_resource，先摘掉再随其余别名一起放。 */
static void
VideoCreateUnwind(D3D9Device *device, D3D9Resource *resource, D3D9VideoSurface *v,
                  HANDLE runtime_handle)
{
   const d3d10umd_vidres::UnwindRelease release =
      d3d10umd_vidres::UnwindReleaseOf(true, VideoImportedAliasCount(v));
   const D3DKMT_HANDLE allocation = v->allocation;
   resource->pipe_resource = NULL;
   pipe_resource_reference(&v->alias[0], NULL);
   resource->video = v;
   D3D9VideoResourceRelease(resource);   /* 放其余别名并释放 v */
   if (release == d3d10umd_vidres::UNWIND_FRONTEND_RELEASES)
      VideoReleaseAllocation(device, runtime_handle, allocation);
}

/* 一次 pfnAllocateCb 建整份分配。资源级私有数据写布局模板的关键项（格式、
 * 宽、Height、行距、层数、绑定），打开方按同一模板重算布局；分配级私有数据
 * RKG_ALLOC_PRIV2 带总大小。
 *
 * object 是日志里的对象名：建资源写 "CreateResource"，Lock 建暂存写
 * "video-staging"；暂存也是自建分配，但它的运行时资源句柄为空，销毁由 kmod
 * 按分配句柄做。 */
static HRESULT
VideoAllocate(D3D9Device *device, D3D9VideoSurface *v, uint32_t bind_flags,
              uint32_t misc_flags, HANDLE runtime_handle, const char *object)
{
   RKG_SURF_PRIV surf;
   RKG_ALLOC_PRIV2 priv2;
   D3DDDI_ALLOCATIONINFO2 ai;
   D3DDDICB_ALLOCATE alloc;

   if (!device->callbacks.pfnAllocateCb)
      return E_NOTIMPL;

   memset(&surf, 0, sizeof surf);
   surf.Magic = RKG_SURF_PRIV_MAGIC;
   surf.Version = RKG_SURF_PRIV_VERSION;
   surf.Width = v->width;
   surf.Height = v->height;
   surf.Pitch = (uint32_t)v->layout.row_pitch;
   surf.Format = v->dxgi_format;
   surf.BindFlags = bind_flags;
   surf.MiscFlags = misc_flags;
   surf.MipLevels = 1;
   surf.ArraySize = v->layers;
   surf.SampleCount = 1;
   surf.Modifier = RKG_SURF_MOD_LINEAR;

   memset(&priv2, 0, sizeof priv2);
   priv2.Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   priv2.Base.Version = RKG_ALLOC_PRIV_VERSION_2;
   /* CPU 可见：初始数据与 Lock 要读写它。 */
   priv2.Base.Flags = 0;
   priv2.Size = v->layout.total_size;
   priv2.Alignment = 0;   /* 0 = 4 KiB */

   memset(&ai, 0, sizeof ai);
   ai.pPrivateDriverData = &priv2;
   ai.PrivateDriverDataSize = sizeof priv2;

   memset(&alloc, 0, sizeof alloc);
   alloc.pPrivateDriverData = &surf;
   alloc.PrivateDriverDataSize = sizeof surf;
   alloc.hResource = runtime_handle;
   alloc.NumAllocations = 1;
   alloc.pAllocationInfo2 = &ai;

   const HRESULT hr =
      device->callbacks.pfnAllocateCb(device->hRTDevice, &alloc);
   D3D9DeviceRecordCallback(device, hr, false, "allocate-callback");
   if (FAILED(hr) || !ai.hAllocation) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_ALLOCATE, true,
                        "video resource rejected object=%s resource=%p format=%u "
                        "size=%ux%u layers=%u pitch=%llu size-bytes=%llu "
                        "status=0x%08lx reason=allocate\n",
                        object, runtime_handle, v->format, v->width, v->height,
                        v->layers, (unsigned long long)v->layout.row_pitch,
                        (unsigned long long)v->layout.total_size,
                        (unsigned long)hr);
      return FAILED(hr) ? hr : E_OUTOFMEMORY;
   }
   v->allocation = ai.hAllocation;
   return S_OK;
}

/* 分配的收回：只用于还没有任何别名导入成功的失败收尾。挂着运行时资源的按资源
 * 句柄收回；暂存没有运行时资源，按分配句柄收回（hResource 非空时运行时忽略句柄
 * 表 [WDK: d3dumddi.h 的 D3DDDICB_DEALLOCATE]）。 */
static void
VideoReleaseAllocation(D3D9Device *device, HANDLE runtime_handle,
                       D3DKMT_HANDLE allocation)
{
   D3DDDICB_DEALLOCATE d;
   memset(&d, 0, sizeof d);
   d.hResource = runtime_handle;
   if (!runtime_handle) {
      d.NumAllocations = 1;
      d.HandleList = &allocation;
   }
   const HRESULT hr = device->callbacks.pfnDeallocateCb(device->hRTDevice, &d);
   if (FAILED(hr)) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_DEALLOCATE, true,
                        "video resource cleanup failed object=%s resource=%p "
                        "allocation=0x%x status=0x%08lx "
                        "reason=deallocate-callback\n",
                        runtime_handle ? "CreateResource" : "video-staging",
                        runtime_handle, allocation, (unsigned long)hr);
   }
}

/* 视频字段与别名的释放：第 0 个平面别名的引用归 D3D9Resource::pipe_resource
 * （D3D9FreeResource 放），这里只放其余别名与紧凑区。 */
void
D3D9VideoResourceRelease(D3D9Resource *resource)
{
   D3D9VideoSurface *v = resource ? resource->video : NULL;
   if (!v)
      return;

   for (unsigned p = 1; p < 2u; ++p)
      pipe_resource_reference(&v->alias[p], NULL);
   for (unsigned p = 0; p < 2u; ++p)
      pipe_resource_reference(&v->compact[p], NULL);
   pipe_resource_reference(&v->packed422, NULL);
   if (v->vp_channels) {
      for (uint32_t layer = 0; layer < v->layers; ++layer)
         VideoCoreVpChannelsRelease(v->vp_pipe, &v->vp_channels[layer]);
      free(v->vp_channels);
      v->vp_channels = NULL;
   }
   /* 旧格式拷贝的按层平面别名随资源放（与平面别名同一份分配，BO 在最后一次
    * 放时收回）。 */
   if (v->native_planes) {
      for (uint32_t layer = 0; layer < v->layers; ++layer) {
         pipe_resource_reference(&v->native_planes[layer].plane[0], NULL);
         pipe_resource_reference(&v->native_planes[layer].plane[1], NULL);
      }
      free(v->native_planes);
      v->native_planes = NULL;
   }
   /* 销毁时还挂着没有解锁的锁：各层暂存的平面别名一并放掉（分配由 kmod 在 BO
    * 最后一次放时收回，映射归 gallium）。 */
   if (v->locks) {
      for (uint32_t layer = 0; layer < v->layers; ++layer)
         VideoStagingRelease(v->locks[layer].staging);
      free(v->locks);
   }
   resource->video = NULL;
   free(v);
}

/* 解码目标销毁之前：表面号表里记的是每层亮度起点的 32 位地址（P010 的 H.264、
 * HEVC、VP9 目标记紧凑区的起点，AV1 记平面的起点），两种层内偏移都交给解码一侧
 * 清；随后等视频单元用完、解映射（D3D9VideoDecodeSurfaceDestroy）。别的用途的
 * 视频格式表面不会被设为解码目标，也没有映射。 */
void
D3D9VideoResourceDestroy(D3D9Device *device, D3D9Resource *resource)
{
   D3D9VideoSurface *v = resource ? resource->video : NULL;
   if (!device || !v)
      return;

   /* 视频处理硬件用过这块表面（解码目标也可能被 RGA3 写过、读作输入）：先 CPU
    * 等它的最后一个作业，再解映射。作业未完成时解映射会造成视频 IOMMU 页错误。 */
   D3D9VpHwWaitUse(device, &v->vp_hw, false, "surface-destroyed");

   /* 解码目标以外的视频处理表面：映射是视频处理硬件建的（map_node 记着节点），
    * 按同一节点解一次；节点上下文已拆时地址随分配销毁由系统收回。 */
   if (v->purpose != VP_DECODE) {
      if (v->map_va != 0) {
         D3D9VideoResourceVpHwUnmap(device, v->map_node, v->map_va, v->map_size,
                                    resource);
         v->map_va = 0;
         v->map_size = 0;
      }
      return;
   }

   D3D9DecodeSurfaceMap map;
   memset(&map, 0, sizeof map);
   map.va = v->map_va;
   map.size = v->map_size;
   map.node = v->map_node;
   map.layers = v->layers;
   map.layout = &v->layout;

   D3D9VideoDecodeSurfaceDestroy(device, (HANDLE)resource, &map);
   v->map_va = 0;
   v->map_size = 0;
}

bool
D3D9VideoSharedDxgiFormat(uint32_t dxgi_format)
{
   return FormatOfDxgi(dxgi_format) != 0;
}

/* 建资源：四种视频格式由 D3D9CreateResource 的建资源入口分流到这里。 */
HRESULT
D3D9VideoResourceCreate(D3D9Device *device, D3DDDIARG_CREATERESOURCE *data,
                        D3D9Resource *resource, bool user_memory)
{
   const D3DDDI_SURFACEINFO *first_surface = &data->pSurfList[0];

   Shape shape;
   shape.format = (uint32_t)data->Format;
   shape.width = first_surface->Width;
   shape.height = first_surface->Height ? first_surface->Height : 1u;
   shape.layers = data->SurfCount;
   shape.mip_levels = data->MipLevels;
   shape.sample_count = data->MultisampleType;
   shape.texture = data->Flags.Texture != 0;
   shape.cube = data->Flags.CubeMap != 0;
   shape.volume = data->Flags.Volume != 0;
   shape.decode_rt = data->Flags.DecodeRenderTarget != 0;
   shape.vp_rt = data->Flags.VideoProcessRenderTarget != 0;

   /* 用户内存资源的存储是程序的内存，与"一份分配、平面别名"的建法不能混：
   * 按原因拒绝（D3D9UserMem.h 的路径只建纯 CPU 资源）。 */
   if (user_memory) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_CREATE_USER_MEMORY, true,
                        "video resource rejected object=CreateResource2 "
                        "resource=%p format=%u size=%ux%u layers=%u shared=%d "
                        "reason=user-memory\n",
                        data->hResource, shape.format, shape.width, shape.height,
                        shape.layers, data->Flags.SharedResource ? 1 : 0);
      return E_INVALIDARG;
   }

   const unsigned verdict = CheckShape(shape);
   if (verdict != SHAPE_OK) {
      VideoRejectShape(data, shape, verdict);
      return E_INVALIDARG;
   }

   /* 子资源集合：每层同宽高、单面。解码目标的表面数组按层排列，子资源号即层
    * 号；布局按第 0 层的几何算一次。 */
   {
      SurfaceGeometry first;
      first.width = shape.width;
      first.height = shape.height;
      first.depth = first_surface->Depth ? first_surface->Depth : 1u;
      for (UINT i = 0; i < data->SurfCount; ++i) {
         SurfaceGeometry layer;
         layer.width = data->pSurfList[i].Width;
         layer.height = data->pSurfList[i].Height;
         layer.depth = data->pSurfList[i].Depth ? data->pSurfList[i].Depth : 1u;
         const unsigned c = CheckCollection(first, layer);
         if (c != COLLECT_OK) {
            D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_COLLECTION + c, true,
                              "video resource rejected object=CreateResource "
                              "resource=%p field=pSurfList[%u] size=%ux%ux%u "
                              "first=%ux%ux%u format=%u layers=%u reason=%s\n",
                              data->hResource, i, layer.width, layer.height,
                              layer.depth, first.width, first.height, first.depth,
                              shape.format, shape.layers,
                              CollectionVerdictName(c));
            return E_INVALIDARG;
         }
      }
   }

   /* 初始数据的核对在建分配之前：每层的 SysMemPitch 放得下平面 0 的一行。
    * 源的排法取 vfmtInitialDataPlane（按调用方的 SysMemPitch 与 Height）。 */
   const struct VfmtInfo *info = InfoOf(shape.format);
   for (UINT i = 0; i < data->SurfCount; ++i) {
      const D3DDDI_SURFACEINFO *surface = &data->pSurfList[i];
      if (!surface->pSysMem)
         continue;
      for (unsigned p = 0; p < (unsigned)info->num_planes; ++p) {
         struct VfmtInitPlane ip;
         const unsigned v = vfmtInitialDataPlane(info, shape.width,
                                                 shape.height,
                                                 surface->SysMemPitch, p, &ip);
         if (v != VFMT_INIT_OK) {
            D3D9VideoLogOncef(
               s_video_resource_logged, RES_LOG_INIT_PITCH, true,
               "video resource rejected object=CreateResource resource=%p "
               "field=pSurfList[%u].%s value=%u layer=%u fmt=%u %ux%u "
               "layers=%u (a row needs %llu bytes)\n",
               data->hResource, i, vfmtInitVerdictField((VfmtInitVerdict)v),
               surface->SysMemPitch, i, shape.format, shape.width,
               shape.height, shape.layers,
               (unsigned long long)(uint64_t)(shape.width /
                                                info->planes[0].width_div) *
                  info->planes[0].bytes_per_pixel);
            return E_INVALIDARG;
         }
      }
   }

   struct VfmtLayout layout;
   ComputeLayout(shape, &layout);
   if (layout.total_size > 0xFFFFFFFFull) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_TOTAL_SIZE, true,
                        "video resource rejected object=CreateResource resource=%p "
                        "field=total-size value=%llu fmt=%u %ux%u layers=%u "
                        "pitch=%llu\n",
                        data->hResource, (unsigned long long)layout.total_size,
                        shape.format, shape.width, shape.height, shape.layers,
                        (unsigned long long)layout.row_pitch);
      return E_INVALIDARG;
   }

   D3D9VideoSurface *v = (D3D9VideoSurface *)calloc(1, sizeof *v);
   if (!v)
      return E_OUTOFMEMORY;
   v->format = shape.format;
   v->dxgi_format = DxgiFormatOf(shape.format);
   v->width = shape.width;
   v->height = shape.height;
   v->layers = shape.layers;
   v->purpose = PurposeOf(shape);
   v->info = *info;
   v->layout = layout;

   /* 共享私有数据的绑定位：解码位决定打开方按对齐高度重算；可采样的表面另
    * 记采样位（与 D3D10/11 前端的 BindFlags 写法同一套值）。 */
   const uint32_t shared_bind =
      (shape.decode_rt ? BIND_DECODER : 0u) |
      (shape.texture ? d3d10umd_d9alloc::BIND_SHADER_RESOURCE : 0u) |
      (shape.vp_rt ? d3d10umd_d9alloc::BIND_RENDER_TARGET : 0u);
   const uint32_t shared_misc =
      data->Flags.SharedResource ? d3d10umd_d9alloc::MISC_SHARED : 0u;

   HRESULT hr = VideoAllocate(device, v, shared_bind, shared_misc,
                              data->hResource, "CreateResource");
   if (FAILED(hr)) {
      free(v);
      return hr;
   }

   /* 平面别名与紧凑区按用途绑位：视频处理的渲染目标要能画（视频处理经 pipe
    * 绘制到它），其余按采样（视频处理与拷贝读它）。 */
   const UINT alias_bind = PIPE_BIND_SAMPLER_VIEW |
      (shape.vp_rt ? PIPE_BIND_RENDER_TARGET : 0);

   /* 分配大小是 VideoAllocate 请求的 RKG_ALLOC_PRIV2.Size（布局总大小）。 */
   if (!VideoImportPlanes(device, v, alias_bind, layout.total_size, v->allocation,
                          data->hResource, 1)) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_CREATE_IMPORT, true,
                        "video resource rejected object=CreateResource "
                        "stage=import resource=%p fmt=%u %ux%u layers=%u "
                        "pitch=%llu chroma=%llu slice=%llu total=%llu "
                        "allocation=0x%x reason=plane-import\n",
                        data->hResource, shape.format, shape.width, shape.height,
                        shape.layers, (unsigned long long)layout.row_pitch,
                        (unsigned long long)layout.plane_offset[1],
                        (unsigned long long)layout.slice_size,
                        (unsigned long long)layout.total_size, v->allocation);
      VideoCreateUnwind(device, resource, v, data->hResource);
      return E_OUTOFMEMORY;
   }
   VideoImportPacked422(device, v, layout.total_size, v->allocation,
                        data->hResource, 1, "CreateResource");

   resource->video = v;
   resource->pipe_resource = v->alias[0];
   resource->own_allocation = true;
   resource->mip_levels = 1;
   resource->surf_count = shape.layers;
   for (UINT i = 0; i < shape.layers; ++i) {
      D3D9SubResource *sub = &resource->surfaces[i];
      sub->width = shape.width;
      sub->height = shape.height;
      sub->depth = 1;
      sub->pitch = (UINT)layout.row_pitch;
      sub->slice_pitch = (UINT)layout.slice_size;
      sub->size = (size_t)layout.slice_size;
      sub->allocation = v->allocation;
   }

   if (VideoKeyLine(device)) {
      DebugPrintf("d3d9ddi: video resource #%u: fmt=%u dxgi=%u %ux%u "
                  "layers=%u purpose=%s pitch=%llu chroma=%llu slice=%llu "
                  "total=%llu compact-pitch=%llu hAllocation=0x%x "
                  "shared=%d\n",
                  device->video_resource_lines, shape.format, v->dxgi_format,
                  shape.width, shape.height, shape.layers,
                  PurposeName(v->purpose), (unsigned long long)layout.row_pitch,
                  (unsigned long long)layout.plane_offset[1],
                  (unsigned long long)layout.slice_size,
                  (unsigned long long)layout.total_size,
                  (unsigned long long)layout.compact_pitch, v->allocation,
                  data->Flags.SharedResource ? 1 : 0);
   }

   /* 初始数据按平面写入：源按调用方的 SysMemPitch 与 Height 排，目标按别名的
    * 行距写；只写逻辑高度的行（对齐出来的行没有源数据）。 */
   if (device->pipe) {
      for (UINT layer = 0; layer < shape.layers; ++layer) {
         const D3DDDI_SURFACEINFO *surface = &data->pSurfList[layer];
         if (!surface->pSysMem)
            continue;
         for (unsigned p = 0; p < (unsigned)info->num_planes; ++p) {
            struct VfmtInitPlane ip;
            /* 入口处已核对过，这里不会被拒绝。 */
            (void)vfmtInitialDataPlane(info, shape.width, shape.height,
                                       surface->SysMemPitch, p, &ip);
            struct pipe_box box;
            box.x = box.y = 0;
            box.z = (int)layer;
            box.width = (int)(shape.width / info->planes[p].width_div);
            box.height = (int)ip.rows;
            box.depth = 1;
            struct pipe_transfer *transfer = NULL;
            void *map = device->pipe->texture_map(
               device->pipe, v->alias[p], 0,
               PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED, &box, &transfer);
            if (!map) {
               D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_INIT_MAP, true,
                                 "video resource initial data failed "
                                 "object=CreateResource resource=%p field=plane "
                                 "value=%u layer=%u fmt=%u %ux%u layers=%u "
                                 "allocation=0x%x reason=map\n",
                                 data->hResource, p, layer, shape.format,
                                 shape.width, shape.height, shape.layers,
                                 v->allocation);
               /* 平面别名都已导入：分配由 kmod 随别名的最后一次放销毁。 */
               VideoCreateUnwind(device, resource, v, data->hResource);
               return E_OUTOFMEMORY;
            }
            const uint8_t *src = (const uint8_t *)surface->pSysMem + ip.offset;
            for (uint32_t y = 0; y < ip.rows; ++y)
               memcpy((uint8_t *)map + (uint64_t)y * transfer->stride,
                      src + (uint64_t)y * surface->SysMemPitch,
                      (size_t)ip.row_bytes);
            pipe_texture_unmap(device->pipe, transfer);
         }
      }
   }

   return S_OK;
}

/* 打开共享的视频格式表面：按 RKG_SURF_PRIV 重算布局、按创建方的行距排平面，
 * 借来的分配记不拥有底层内存。 */
HRESULT
D3D9VideoResourceOpen(D3D9Device *device, D3DDDIARG_OPENRESOURCE *data,
                      D3D9Resource **out_resource)
{
   RKG_SURF_PRIV surf;
   memcpy(&surf, data->pPrivateDriverData, sizeof surf);

   /* 私有数据是跨进程来的，按不可信输入核：魔数、版本、布局（单 mip、单采样、
    * 恒线性）与几何上限，阈值与呈现用表面的打开校验同一套，层数按视频格式资
    * 源的规矩收（ArraySize 可大于 1）。 */
   const unsigned shared_verdict =
      CheckSharedPriv(data->PrivateDriverDataSize, surf.Magic, surf.Version,
                      surf.Width, surf.Height, surf.Pitch, surf.MipLevels,
                      surf.ArraySize, surf.SampleCount, surf.Modifier);
   if (shared_verdict != SHARED_OK) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_OPEN_PRIV, true,
                        "video shared surface rejected object=OpenResource "
                        "resource=%p field=RKG_SURF_PRIV reason=%s magic=0x%08x "
                        "version=%u %ux%u pitch=%u mip=%u array=%u samples=%u "
                        "modifier=0x%llx\n",
                        data->hResource, SharedVerdictName(shared_verdict),
                        surf.Magic, surf.Version, surf.Width, surf.Height,
                        surf.Pitch, surf.MipLevels, surf.ArraySize,
                        surf.SampleCount, (unsigned long long)surf.Modifier);
      return E_OUTOFMEMORY;
   }

   const Shape shape = ShapeFromShared(surf.Format, surf.Width, surf.Height,
                                       surf.ArraySize, surf.BindFlags);
   const unsigned verdict = CheckShape(shape);
   if (verdict != SHAPE_OK) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_OPEN_SHAPE + verdict, true,
                        "video shared surface rejected object=OpenResource "
                        "resource=%p field=RKG_SURF_PRIV format=%u size=%ux%u "
                        "array=%u bind=0x%x pitch=%u reason=%s\n",
                        data->hResource, surf.Format, surf.Width, surf.Height,
                        surf.ArraySize, surf.BindFlags, surf.Pitch,
                        ShapeVerdictName(verdict));
      return E_OUTOFMEMORY;
   }

   const struct VfmtInfo *info = InfoOf(shape.format);
   struct VfmtLayout layout;
   ComputeLayout(shape, &layout);

   /* 行距取创建方写的值：两平面格式的色度起点是行距 × 对齐高度，用别的行距
    * 排会读到别处（亮度正常、颜色错乱）。 */
   if (!vfmtLayoutWithPitch(info, shape.width, shape.layers, surf.Pitch,
                            &layout)) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_OPEN_PITCH, true,
                        "video shared surface rejected object=OpenResource "
                        "resource=%p field=RKG_SURF_PRIV.Pitch value=%u fmt=%u "
                        "%ux%u layers=%u (a row needs %llu bytes, pitch must be a "
                        "multiple of 16)\n",
                        data->hResource, surf.Pitch, shape.format, shape.width,
                        shape.height, shape.layers,
                        (unsigned long long)(uint64_t)(shape.width /
                           info->planes[0].width_div) *
                           info->planes[0].bytes_per_pixel);
      return E_OUTOFMEMORY;
   }

   /* 分配大小取创建方写进分配级 RKG_ALLOC_PRIV2 的 Size：缺它时拒绝，布局总大小
    * 超过它时拒绝（VideoFormat.h 的 vfmtCheckOpenAllocSize）；平面别名按它交给
    * panfrost 作 BO 大小。 */
   uint64_t alloc_size = 0;
   {
      const D3DDDI_OPENALLOCATIONINFO *oai = &data->pOpenAllocationInfo[0];
      const d3d10umd_openpriv::OpenedAllocPriv2 opened =
         d3d10umd_openpriv::OpenedAllocPriv2Of(oai->pPrivateDriverData,
                                               oai->PrivateDriverDataSize);
      const bool has_priv2 = opened.priv2 != NULL;
      alloc_size = has_priv2 ? opened.priv2->Size : 0;
      const enum VfmtOpenSizeVerdict size_verdict =
         vfmtCheckOpenAllocSize(has_priv2, alloc_size, layout.total_size);
      if (size_verdict == VFMT_OPEN_SIZE_NO_PRIV2) {
         D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_OPEN_NO_PRIV2, true,
                           "video shared surface rejected object=OpenResource "
                           "resource=%p field=pOpenAllocationInfo[0]."
                           "pPrivateDriverData value=%u bytes magic=0x%08x "
                           "version=%u (not an RKG_ALLOC_PRIV2; the allocation "
                           "size is unknown) layers=%u total=%llu\n",
                           data->hResource, oai->PrivateDriverDataSize,
                           opened.magic, opened.version, shape.layers,
                           (unsigned long long)layout.total_size);
         return E_OUTOFMEMORY;
      }
      if (size_verdict == VFMT_OPEN_SIZE_SHORT) {
         D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_OPEN_SIZE, true,
                           "video shared surface rejected object=OpenResource "
                           "resource=%p field=RKG_ALLOC_PRIV2.Size value=%llu "
                           "layers=%u total=%llu fmt=%u %ux%u\n",
                           data->hResource, (unsigned long long)alloc_size,
                           shape.layers, (unsigned long long)layout.total_size,
                           shape.format, shape.width, shape.height);
         return E_OUTOFMEMORY;
      }
   }

   const D3DKMT_HANDLE allocation = data->pOpenAllocationInfo[0].hAllocation;
   D3D9VideoSurface *v = (D3D9VideoSurface *)calloc(1, sizeof *v);
   if (!v)
      return E_OUTOFMEMORY;
   v->format = shape.format;
   v->dxgi_format = surf.Format;
   v->width = shape.width;
   v->height = shape.height;
   v->layers = shape.layers;
   v->purpose = PurposeOf(shape);
   v->info = *info;
   v->layout = layout;
   v->allocation = allocation;

   D3D9Resource *resource = (D3D9Resource *)calloc(1, sizeof *resource);
   if (!resource) {
      free(v);
      return E_OUTOFMEMORY;
   }
   resource->surfaces =
      (D3D9SubResource *)calloc(shape.layers, sizeof(*resource->surfaces));
   if (!resource->surfaces) {
      free(v);
      free(resource);
      return E_OUTOFMEMORY;
   }
   resource->runtime_handle = data->hResource;
   resource->format = (D3DDDIFORMAT)shape.format;
   resource->pool = D3DDDIPOOL_VIDEOMEMORY;
   resource->surf_count = shape.layers;
   resource->mip_levels = 1;
   resource->flags.SharedResource = 1;
   resource->video = v;

   const UINT alias_bind = PIPE_BIND_SAMPLER_VIEW;
   if (!VideoImportPlanes(device, v, alias_bind, alloc_size, allocation,
                          data->hResource, 0)) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_OPEN_IMPORT, true,
                        "video shared surface rejected object=OpenResource "
                        "stage=import resource=%p fmt=%u %ux%u layers=%u "
                        "allocation=0x%x reason=plane-import\n",
                        data->hResource, shape.format, shape.width, shape.height,
                        shape.layers, allocation);
      /* 第 0 个平面已导入时它的引用还没交给资源，Release 不认它。 */
      pipe_resource_reference(&v->alias[0], NULL);
      D3D9VideoResourceRelease(resource);
      free(resource->surfaces);
      free(resource);
      return E_OUTOFMEMORY;
   }
   VideoImportPacked422(device, v, alloc_size, allocation, data->hResource, 0,
                        "OpenResource");

   resource->pipe_resource = v->alias[0];
   for (UINT i = 0; i < shape.layers; ++i) {
      D3D9SubResource *sub = &resource->surfaces[i];
      sub->width = shape.width;
      sub->height = shape.height;
      sub->depth = 1;
      sub->pitch = (UINT)layout.row_pitch;
      sub->slice_pitch = (UINT)layout.slice_size;
      sub->size = (size_t)layout.slice_size;
      sub->allocation = allocation;
   }

   if (VideoKeyLine(device)) {
      DebugPrintf("d3d9ddi: video shared surface #%u: fmt=%u dxgi=%u %ux%u "
                  "layers=%u purpose=%s pitch=%llu chroma=%llu total=%llu "
                  "hAllocation=0x%x creator-pitch=%u\n",
                  device->video_resource_lines, shape.format, surf.Format,
                  shape.width, shape.height, shape.layers,
                  PurposeName(v->purpose), (unsigned long long)layout.row_pitch,
                  (unsigned long long)layout.plane_offset[1],
                  (unsigned long long)layout.total_size, allocation,
                  surf.Pitch);
   }

   *out_resource = resource;
   return S_OK;
}

/* ---------------------------------------------------------------- */
/* Lock 与压缩缓冲                                                   */
/* ---------------------------------------------------------------- */

/* Lock/Unlock 的拒绝原因位：同一原因只写第一次。
 * 压缩缓冲的两条建资源拒绝另占一组槽（见下方的压缩缓冲建）。 */
enum LockReject {
   LOCK_REJECT_ACTIVE = 0,      /* 同一子资源上已有未解锁的映射 */
   LOCK_REJECT_NO_PIPE,         /* 设备没有 pipe 或 pipe 缺映射入口 */
   LOCK_REJECT_COPY,            /* 暂存与解码目标之间的平面复制不可用 */
   LOCK_REJECT_MAP,             /* 映射暂存或别名失败 */
   LOCK_REJECT_RANGE,           /* 压缩缓冲的区间越界 */
   LOCK_REJECT_COUNT
};

static volatile LONG s_video_lock_reject[LOCK_REJECT_COUNT];

static const char *
LockRejectName(unsigned reject)
{
   switch (reject) {
   case LOCK_REJECT_ACTIVE:     return "active-lock";
   case LOCK_REJECT_NO_PIPE:    return "no-pipe";
   case LOCK_REJECT_COPY:       return "plane-copy";
   case LOCK_REJECT_MAP:        return "map";
   case LOCK_REJECT_RANGE:      return "range";
   default:                     return "unknown";
   }
}

/* 把视频字段还原成形态：Lock 的路与暂存形态只按形态判（D3D9VideoState.h）。 */
static Shape
VideoShapeOf(const D3D9VideoSurface *v)
{
   Shape s;
   memset(&s, 0, sizeof s);
   s.format = v->format;
   s.width = v->width;
   s.height = v->height;
   s.layers = v->layers;
   s.mip_levels = 1;
   s.sample_count = 1;
   s.decode_rt = v->purpose == VP_DECODE;
   s.vp_rt = v->purpose == VP_VIDEO_PROCESS;
   return s;
}

/* 解码目标在 Lock 之前要在 CPU 上等这个表面最后一次解码的视频栅栏：解码提交在
 * 视频上下文上，CPU 读这份输出之前要知道它已经写完。等待与判定在解码一侧
 * （D3D9VideoDecode.cpp 的 D3D9VideoWaitBeforeLock，判定在 D3D9VideoState.h 的
 * VideoSyncBeforeCpuLock）：栅栏值由解码一侧在提交成功时按目标表面记下。
 * DoNotWait 的锁遇到未满足的点不等（返回 false，调用方回"还在画"）。 */
static bool
VideoLockWaitDecodeFence(D3D9Device *device, D3D9Resource *resource,
                         bool do_not_wait)
{
   return D3D9VideoWaitBeforeLock(device, resource, do_not_wait, "Lock");
}

/* 暂存：与解码目标同格式、同宽高，单层，按逻辑高度排（不带解码绑定）。建法与
 * 建资源同一条：一次分配、按平面导入别名，布局全经 VideoFormat.h 取。暂存不分
 * 享；绑定只要采样（复制从它读）。 */
static D3D9VideoSurface *
VideoStagingCreate(D3D9Device *device, const D3D9VideoSurface *src)
{
   const Shape st = StagingShapeOf(VideoShapeOf(src));
   const struct VfmtInfo *info = InfoOf(st.format);
   if (!info)
      return NULL;

   D3D9VideoSurface *v = (D3D9VideoSurface *)calloc(1, sizeof *v);
   if (!v)
      return NULL;
   v->format = st.format;
   v->dxgi_format = src->dxgi_format;
   v->width = st.width;
   v->height = st.height;
   v->layers = st.layers;
   v->purpose = PurposeOf(st);
   v->info = *info;
   ComputeLayout(st, &v->layout);

   if (FAILED(VideoAllocate(device, v, 0, 0, NULL, "video-staging"))) {
      free(v);
      return NULL;
   }
   if (!VideoImportPlanes(device, v, PIPE_BIND_SAMPLER_VIEW, v->layout.total_size,
                          v->allocation, NULL, 1)) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_STAGING_IMPORT, true,
                        "video staging import failed object=video-staging "
                        "resource=%p fmt=%u %ux%u pitch=%llu total=%llu "
                        "allocation=0x%x reason=plane-import\n",
                        src, st.format, st.width, st.height,
                        (unsigned long long)v->layout.row_pitch,
                        (unsigned long long)v->layout.total_size, v->allocation);
      /* 已有别名导入成功时分配随它们的最后一次放由 kmod 按分配句柄收回；一个都
       * 没导入成功时没有 BO 会收回它，由这里按分配句柄收回。 */
      const d3d10umd_vidres::UnwindRelease release =
         d3d10umd_vidres::UnwindReleaseOf(true, VideoImportedAliasCount(v));
      const D3DKMT_HANDLE allocation = v->allocation;
      VideoStagingRelease(v);
      if (release == d3d10umd_vidres::UNWIND_FRONTEND_RELEASES)
         VideoReleaseAllocation(device, NULL, allocation);
      return NULL;
   }
   return v;
}

/* 暂存的释放：平面别名与紧凑区由它自己持有（建资源时第 0 个别名的引用归
 * D3D9Resource，暂存没有这一层）。分配不在这里发 pfnDeallocateCb：暂存是自建
 * 分配且不带运行时资源句柄，kmod 在 BO 最后一次放时按分配句柄收回。 */
static void
VideoStagingRelease(D3D9VideoSurface *staging)
{
   if (!staging)
      return;
   for (unsigned p = 0; p < 2u; ++p)
      pipe_resource_reference(&staging->alias[p], NULL);
   for (unsigned p = 0; p < 2u; ++p)
      pipe_resource_reference(&staging->compact[p], NULL);
   free(staging);
}

/* 按平面把一层像素从 src 复制到 dst（两边同一套平面别名格式；层号分别给，暂存
 * 恒为第 0 层）。平面尺寸取逻辑高度：对齐出来的行两边都不在程序的口径里。 */
static bool
VideoCopyPlanes(D3D9Device *device, D3D9VideoSurface *dst, uint32_t dst_layer,
                const D3D9VideoSurface *src, uint32_t src_layer)
{
   if (!device->pipe || !device->pipe->resource_copy_region)
      return false;

   const struct VfmtInfo *info = &src->info;
   for (unsigned p = 0; p < info->num_planes; ++p) {
      uint32_t w = 0, h = 0;
      if (!vfmtPlaneExtent(info, src->width, src->height, p, &w, &h))
         return false;
      struct pipe_box box;
      box.x = box.y = 0;
      box.z = (int)src_layer;
      box.width = (int)w;
      box.height = (int)h;
      box.depth = 1;
      device->pipe->resource_copy_region(device->pipe, dst->alias[p], 0, 0, 0,
                                         (int)dst_layer, src->alias[p], 0, &box);
   }
   return true;
}

/* 压缩缓冲的建：任何 Pool 都只建 CPU 后备存储，宽度即字节数。程序 Lock 写入
 * 解码参数，解码一侧按 DXVADDI_DECODEBUFFERDESC 的偏移读出。
 *
 * 两条原因各占一个日志槽：形态不受理、宽度换算得到的字节数为 0 是两个不同的
 * 问题，共用一个槽时后到的那条只剩计数。 */
enum CompressedCreateReject {
   COMPRESSED_CREATE_SHAPE = 0,   /* 带了平面、mip、多重采样或图形用途的位 */
   COMPRESSED_CREATE_SIZE,        /* 宽度换算得到的字节数为 0 */
   COMPRESSED_CREATE_REJECT_COUNT
};

static volatile LONG
   s_video_compressed_create_reject[COMPRESSED_CREATE_REJECT_COUNT];

HRESULT
D3D9VideoCompressedBufferCreate(D3D9Device *device,
                                D3DDDIARG_CREATERESOURCE *data,
                                D3D9Resource *resource, bool user_memory)
{
   /* 用户内存资源的存储是程序的内存，与"驱动自己 calloc 的 CPU 后备"不是一回事：
    * 按原因拒绝，不静默换成驱动的后备（与视频格式表面同一立场）。 */
   if (user_memory) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_COMPRESSED_USER_MEMORY, true,
                        "video compressed buffer rejected object=CreateResource2 "
                        "resource=%p format=%u size=%ux%u surfaces=%u "
                        "reason=user-memory\n",
                        data->hResource, data->Format, data->pSurfList[0].Width,
                        data->pSurfList[0].Height, data->SurfCount);
      return E_INVALIDARG;
   }

   /* 这块存储只由 CPU 按字节读写，没有平面、mip、多重采样与图形用途，也不跨进程
    * 共享（共享要在建方与打开方各导一次分配，与"只有 CPU 后备"不是一回事）。形态
    * 带了这些位时按原因拒绝，不静默忽略。 */
   if (data->MipLevels > 1 || data->MultisampleType > 1 || data->Flags.Texture ||
       data->Flags.CubeMap || data->Flags.Volume ||
       data->Flags.RenderTarget || data->Flags.ZBuffer ||
       data->Flags.SharedResource ||
       data->Flags.DecodeRenderTarget || data->Flags.VideoProcessRenderTarget) {
      D3D9WarnOncef(&s_video_compressed_create_reject[COMPRESSED_CREATE_SHAPE],
                    "video compressed buffer rejected object=CreateResource "
                    "resource=%p format=%u size=%ux%u surfaces=%u mip=%u "
                    "samples=%u texture=%d cube=%d volume=%d rt=%d z=%d "
                    "shared=%d decode-rt=%d video-process-rt=%d reason=shape\n",
                    data->hResource, data->Format, data->pSurfList[0].Width,
                    data->pSurfList[0].Height, data->SurfCount,
                    data->MipLevels, data->MultisampleType,
                    data->Flags.Texture ? 1 : 0, data->Flags.CubeMap ? 1 : 0,
                    data->Flags.Volume ? 1 : 0,
                    data->Flags.RenderTarget ? 1 : 0,
                    data->Flags.ZBuffer ? 1 : 0,
                    data->Flags.SharedResource ? 1 : 0,
                    data->Flags.DecodeRenderTarget ? 1 : 0,
                    data->Flags.VideoProcessRenderTarget ? 1 : 0);
      return E_INVALIDARG;
   }

   resource->mip_levels = 1;
   for (UINT i = 0; i < data->SurfCount; ++i) {
      const D3DDDI_SURFACEINFO *surface = &data->pSurfList[i];
      const uint64_t bytes =
         CompressedBufferBytesForPool(surface->Width, (uint32_t)data->Pool);
      if (!bytes) {
         D3D9WarnOncef(&s_video_compressed_create_reject[COMPRESSED_CREATE_SIZE],
                       "video compressed buffer rejected object=CreateResource "
                       "resource=%p field=pSurfList[%u].Width value=%u fmt=%u "
                       "reason=size\n",
                       data->hResource, i, surface->Width, data->Format);
         return E_INVALIDARG;
      }

      D3D9SubResource *sub = &resource->surfaces[i];
      sub->width = surface->Width;
      sub->height = 1;
      sub->depth = 1;
      sub->pitch = surface->Width;
      sub->slice_pitch = surface->Width;
      sub->size = (size_t)bytes;
      sub->data = (uint8_t *)calloc(1, (size_t)bytes);
      if (!sub->data)
         return E_OUTOFMEMORY;
      sub->data_capacity = (size_t)bytes;
      sub->owns_data = true;
      if (surface->pSysMem)
         memcpy(sub->data, surface->pSysMem, (size_t)bytes);
   }

   if (VideoKeyLine(device)) {
      DebugPrintf("d3d9ddi: video compressed buffer #%u: fmt=%u (%s) "
                  "bytes=%u surfaces=%u pool=%u\n",
                  device->video_resource_lines, data->Format,
                  CompressedFormatName((uint32_t)data->Format),
                  data->pSurfList[0].Width, data->SurfCount, data->Pool);
   }
   return S_OK;
}

/* 压缩缓冲的 CPU 后备存储：解码一侧按缓冲描述的偏移与长度在这里取指针（本文件
 * 之外只有这一处入口）。不是压缩缓冲时返回 NULL 并把长度写 0。 */
const void *
D3D9VideoCompressedBufferData(const D3D9Resource *resource,
                              UINT subresource_index, size_t *out_size)
{
   if (out_size)
      *out_size = 0;
   if (!resource || !resource->surfaces ||
       subresource_index >= resource->surf_count)
      return NULL;
   if (!IsCompressedBuffer((uint32_t)resource->format,
                           resource->flags.DecodeCompressedBuffer != 0))
      return NULL;

   const D3D9SubResource *sub = &resource->surfaces[subresource_index];
   if (out_size)
      *out_size = sub->size;
   return sub->data;
}

bool
D3D9VideoResourceIsDecodeTarget(const D3D9Resource *resource,
                                uint32_t *out_layers)
{
   if (out_layers)
      *out_layers = 0;
   if (!resource || !resource->video ||
       resource->video->purpose != VP_DECODE)
      return false;
   if (out_layers)
      *out_layers = resource->video->layers;
   return true;
}

/* 视频格式表面的平面读数：逻辑尺寸、层数、用途与每个平面的 pipe 资源。平面 0
 * 与 D3D9Resource::pipe_resource 是同一份（D3D9VideoResourceCreate 与 Open 把
 * alias[0] 记在它上面），色度平面是 alias[1]。资源不是视频格式表面时返回 false、
 * 出参全 0。 */
bool
D3D9VideoResourcePlanes(const D3D9Resource *resource, D3D9VideoPlanes *out)
{
   if (!out)
      return false;
   memset(out, 0, sizeof *out);
   const D3D9VideoSurface *v = resource ? resource->video : NULL;
   if (!v)
      return false;
   out->format = v->format;
   out->width = v->width;
   out->height = v->height;
   out->layers = v->layers;
   out->purpose = v->purpose;
   out->plane_count = v->info.num_planes;
   if (out->plane_count > 2)
      out->plane_count = 2;
   for (unsigned p = 0; p < out->plane_count; ++p)
      out->plane[p] = v->alias[p];
   return out->plane_count != 0 && out->plane[0] != NULL;
}

/* 视频处理的一层输入的分量视图（三个分量各一张采样视图），第一次把这一层当
 * 输入时按公共层的 VideoCoreVpChannelsCreate 建，存在资源上，资源释放时放：
 * 每次绘制不再另建。YUY2 取全宽取样别名。无法创建时写原因返回 NULL，*out_result
 * 写公共层的结果码。 */
const struct VideoCoreVpChannels *
D3D9VideoResourceChannels(D3D9Device *device, D3D9Resource *resource,
                          uint32_t layer, uint32_t vp_format,
                          enum VideoCoreVpChannelsResult *out_result)
{
   *out_result = VIDEO_VP_CHANNELS_NO_PLANE;
   D3D9VideoSurface *v = resource ? resource->video : NULL;
   if (!device || !device->pipe || !v || layer >= v->layers)
      return NULL;
   if (!v->vp_channels) {
      v->vp_channels = (struct VideoCoreVpChannels *)calloc(
         v->layers, sizeof *v->vp_channels);
      if (!v->vp_channels) {
         *out_result = VIDEO_VP_CHANNELS_NO_VIEW;
         return NULL;
      }
      v->vp_pipe = device->pipe;
   }
   struct VideoCoreVpChannels *c = &v->vp_channels[layer];
   if (c->view[0]) {
      *out_result = VIDEO_VP_CHANNELS_OK;
      return c;
   }
   struct pipe_resource *planes[2] = { v->alias[0], v->alias[1] };
   if (v->dxgi_format == (uint32_t)DXGIF_YUY2) {
      planes[0] = v->packed422;
      planes[1] = NULL;
   }
   uint32_t failed = 0;
   *out_result = VideoCoreVpChannelsCreate(v->vp_pipe, vp_format, planes, layer, 0, c,
                                           &failed);
   if (*out_result != VIDEO_VP_CHANNELS_OK) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_VP_CHANNELS, true,
                        "video resource REJECT object=video processing input "
                        "resource=%p field=component value=%u fmt=%u layer=%u "
                        "plane0=%p plane1=%p reason=%s\n", (void *)resource,
                        failed, v->format, layer, (void *)planes[0],
                        (void *)planes[1],
                        *out_result == VIDEO_VP_CHANNELS_NO_PLANE
                           ? "no-plane" : "no-view");
      return NULL;
   }
   return c;
}

/* 视频格式表面在视频处理硬件上的作业跟踪槽（R6）：作业的上下文与栅栏值记在资源
 * 的 vp_hw 上，映射沿用视频格式资源自己的 map_va。不是视频格式表面时返回 NULL
 * （普通纹理的跟踪槽由 D3D9VideoProcess.cpp 按资源记）。 */
struct VideoVpHwUse *
D3D9VideoResourceVpHwUse(D3D9Resource *resource)
{
   D3D9VideoSurface *v = resource ? resource->video : NULL;
   return v ? &v->vp_hw : NULL;
}

/* 视频格式表面在视频处理硬件上的一块表面（R4）：整份分配在视频单元一侧的 32 位
 * 映射与这一层的两个地址。已经有解码目标的映射（map_va）时沿用同一份（视频单元
 * 的地址空间是同一份，解码与 RGA3 共用）；否则按 map_ctx 的分页队列映射一次，
 * 记在 map_va、map_size 与 map_node 上（资源销毁时按同一节点解映射）。色度地址
 * 取布局的平面偏移（按对齐高度算），不能用行距乘高。 */
int
D3D9VideoResourceVpHwSurface(D3D9Resource *resource, uint32_t layer,
                             unsigned map_node, struct VideoNodeCtx *map_ctx,
                             struct VideoCoreVpHwSurface *out)
{
   if (!out)
      return -1;
   memset(out, 0, sizeof *out);
   D3D9VideoSurface *v = resource ? resource->video : NULL;
   if (!v)
      return -1;   /* 不是视频格式表面：RGB 表面由 D3D9VideoProcess.cpp 取 */

   if (layer >= v->layers || v->allocation == 0 || v->layout.total_size == 0) {
      out->why = VIDEO_VP_HW_SURF_NO_ALLOC;
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_VP_SURFACE, true,
                        "video resource REJECT object=video processing surface "
                        "resource=%p field=layer value=%u layers=%u "
                        "allocation=0x%x layout-total=%llu fmt=%u %ux%u\n",
                        (void *)resource, layer, v->layers, v->allocation,
                        (unsigned long long)v->layout.total_size, v->format,
                        v->width, v->height);
      return -1;
   }

   if (v->map_va == 0) {
      if (!map_ctx || !map_ctx->dev) {
         out->why = VIDEO_VP_HW_SURF_NO_MAP;
         D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_VP_MAP, true,
                           "video resource REJECT object=video processing "
                           "surface resource=%p field=video context value=NULL "
                           "fmt=%u %ux%u\n", (void *)resource, v->format,
                           v->width, v->height);
         return -1;
      }
#ifdef D3D10UMD_HAVE_VCODEC
      const uint64_t bytes = vfmtAlignUp(v->layout.total_size, 4096);
      uint64_t va = 0;
      if (VideoCoreMap32(map_ctx->dev, &map_ctx->cmdbuf, v->allocation, bytes,
                         &va) != 0 || va > 0xFFFFFFFFull) {
         out->why = VIDEO_VP_HW_SURF_NO_MAP;
         D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_VP_MAP, true,
                           "video resource map failed object=video processing "
                           "surface resource=%p alloc=0x%x bytes=%llu fmt=%u "
                           "%ux%u va=0x%llX\n", (void *)resource, v->allocation,
                           (unsigned long long)bytes, v->format, v->width,
                           v->height, (unsigned long long)va);
         return -1;
      }
      v->map_va = va;
      v->map_size = bytes;
      v->map_node = map_node;
      DebugPrintf("video resource video processing surface mapped "
                  "(resource=%p fmt=%u %ux%u layers=%u alloc=0x%x va=0x%llX "
                  "bytes=%llu node=%u)\n", (void *)resource, v->format, v->width,
                  v->height, v->layers, v->allocation, (unsigned long long)va,
                  (unsigned long long)bytes, map_node);
#else
      /* 纯软件档没有视频单元一侧的 32 位映射入口（VideoCoreMap32 随视频核心不编）：
       * 这块表面取不到硬件地址，入口按 in/out-surface 交 GPU。 */
      out->why = VIDEO_VP_HW_SURF_NO_MAP;
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_VP_MAP, true,
                        "video resource map failed object=video processing "
                        "surface resource=%p field=VideoCoreMap32 value=absent "
                        "alloc=0x%x bytes=%llu fmt=%u %ux%u\n", (void *)resource,
                        v->allocation,
                        (unsigned long long)v->layout.total_size, v->format,
                        v->width, v->height);
      (void)map_node;
      return -1;
#endif
   }

   if (!VideoVpHwSurfaceFromLayout(&v->layout, v->map_va, layer, out)) {
      out->why = VIDEO_VP_HW_SURF_NO_MAP;
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_VP_SURFACE, true,
                        "video resource REJECT object=video processing surface "
                        "resource=%p field=layer value=%u layers=%u va=0x%llX "
                        "above 4 GiB\n", (void *)resource, layer, v->layers,
                        (unsigned long long)v->map_va);
      return -1;
   }
   out->use = &v->vp_hw;
   return 0;
}

/* 解码目标一层的 32 位地址。整份分配第一次被解码时映射一次：视频单元按 32 位
 * 地址写，映射经节点上下文的分页队列建，之后各层只按层距折算。映射记录在资源
 * 里（map_va 与所在节点 map_node），资源销毁时由 D3D9VideoResourceDestroy 解。 */
int
D3D9VideoResourceDecodeTargetAddress(D3D9Resource *resource,
                                     uint32_t subresource_index,
                                     struct VideoNodeCtx *ctx, unsigned node,
                                     int direct,
                                     D3D9DecodeTargetAddress *out)
{
   if (!out)
      return -1;
   memset(out, 0, sizeof *out);
   D3D9VideoSurface *v = resource ? resource->video : NULL;
   if (!v || v->purpose != VP_DECODE || subresource_index >= v->layers ||
       !ctx || !ctx->dev) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_TARGET_ADDRESS, true,
                        "video resource decode target address refused "
                        "(object=decode target resource=%p purpose=%s layers=%u "
                        "SubResourceIndex=%u video-context=%p)\n",
                        resource, v ? PurposeName(v->purpose) : "none",
                        v ? v->layers : 0u, subresource_index,
                        ctx ? (void *)ctx : NULL);
      return -1;
   }

   if (v->map_va == 0) {
#ifdef D3D10UMD_HAVE_VCODEC
      const uint64_t bytes = vfmtAlignUp(v->layout.total_size, 4096);
      uint64_t va = 0;
      if (VideoCoreMap32(ctx->dev, &ctx->cmdbuf, v->allocation, bytes, &va) != 0 ||
          va > 0xFFFFFFFFull) {
         D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_TARGET_MAP, true,
                           "video resource decode target map failed "
                           "(object=decode target resource=%p alloc=0x%x "
                           "bytes=%llu fmt=%u %ux%u layers=%u va=0x%llX)\n",
                           resource, v->allocation, (unsigned long long)bytes,
                           v->format, v->width, v->height, v->layers,
                           (unsigned long long)va);
         return -1;
      }
      v->map_va = va;
      v->map_size = bytes;
      v->map_node = node;
      DebugPrintf("video resource decode target mapped (resource=%p fmt=%u "
                  "%ux%u layers=%u alloc=0x%x va=0x%llX bytes=%llu)\n",
                  resource, v->format, v->width, v->height, v->layers,
                  v->allocation, (unsigned long long)va,
                  (unsigned long long)bytes);
#else
      /* 纯软件档没有视频单元一侧的 32 位映射入口（VideoCoreMap32 随视频核心不编）：
       * 解码目标取不到地址，调用方按失败返回。 */
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_TARGET_MAP, true,
                        "video resource decode target map failed "
                        "(object=decode target resource=%p field=VideoCoreMap32 "
                        "value=absent alloc=0x%x bytes=%llu fmt=%u %ux%u "
                        "layers=%u)\n", resource, v->allocation,
                        (unsigned long long)v->layout.total_size, v->format,
                        v->width, v->height, v->layers);
      (void)node;
      return -1;
#endif
   }

   /* 层距 × 层号 + 层内亮度偏移。P010 解码目标的解码单元写紧凑区（direct 为假），
    * 转换在解完之后做；AV1 的后处理器直接写两个 P010 平面（direct 为真）。两种
    * 起点都要落在 32 位地址以内：视频单元只取 32 位地址，截断后的地址指向别的
    * 内存。 */
   const bool compact = !direct && v->layout.compact_pitch != 0;
   const uint64_t luma =
      DecodeSurfaceLumaAt(v->map_va, v->layout, subresource_index,
                          compact ? DEC_LUMA_COMPACT : DEC_LUMA_PLANE);
   if (luma > 0xFFFFFFFFull) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_TARGET_ABOVE_4G, true,
                        "video resource decode target above 4 GiB "
                        "(object=decode target resource=%p SubResourceIndex=%u "
                        "layer-stride=%llu va=0x%llX)\n",
                        resource, subresource_index,
                        (unsigned long long)v->layout.array_stride,
                        (unsigned long long)luma);
      return -1;
   }

   out->va = luma;
   out->row_pitch = compact ? v->layout.compact_pitch : v->layout.row_pitch;
   out->aligned_height = v->layout.aligned_height;
   out->compact = compact;
   return 0;
}

int
D3D9VideoResourceB10Convert(D3D9Device *device, D3D9Resource *resource,
                            uint32_t layer, uint32_t src_bits)
{
   D3D9VideoSurface *v = resource ? resource->video : NULL;
   if (!device || !device->pipe || !v || v->layout.compact_pitch == 0 ||
       layer >= v->layers) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_B10, true,
                        "video: P010 convert REJECT object=decode target "
                        "resource=%p field=%s value=%u layers=%u compactPitch=%llu "
                        "format=%u (needs a P010 decode target and a layer inside "
                        "it)\n",
                        resource, !v ? "resource" : "layer", layer,
                        v ? v->layers : 0u,
                        (unsigned long long)(v ? v->layout.compact_pitch : 0u),
                        v ? v->format : 0u);
      return -1;
   }

   struct VideoCoreB10Desc desc;
   desc.layout = &v->layout;
   desc.dxgi_format = v->dxgi_format;
   desc.width = v->width;
   desc.height = v->height;
   desc.array_size = v->layers;
   desc.layer = layer;
   desc.src_bits = src_bits;
   desc.hAllocation = v->allocation;
   desc.compact[0] = v->compact[0];
   desc.compact[1] = v->compact[1];
   desc.dst[0] = v->alias[0];
   desc.dst[1] = v->alias[1];

   /* 公共层回答的提交点不留：转换之后的 Lock 与 3D 读取不单独等它，Lock 的暂存
    * 复制与 3D 读取都排在同一 3D 上下文上、在转换之后执行。 */
   uint64_t point = 0u;
   return VideoCoreB10Convert(
      device->pipe, (struct VideoCoreB10 **)&device->video_b10, &desc, &point);
}

/* 解码目标这一层的 R8、R8G8 平面别名（旧格式原生布局拷贝的目标平面，VideoCore.h
 * 的 VideoCoreNativeDesc.dst）。多层数组的资源级别名按第 0 层画（公共层的拷贝
 * 不取层号），画不到解码目标的那一层；本入口按层的平面偏移（平面偏移 + 层距 ×
 * 层号）另导一份层数为 1 的别名，每层一份存在资源上（第一次用到这一层时导入，
 * 资源释放时放），同一分配在建资源时已导入过（alias[0]），按句柄去重为同一个
 * BO。单层资源不导入（别名本来就是单层），借用引用交出。写法照
 * VideoImportAlias 与 D3D11 一侧的 VideoResourceLayerPlanes：同一布局公式、同一
 * 分配句柄，格式按平面取。返回 0 成功；层号越界或导入失败放掉已导入的、out 两项
 * 清空并回非 0（原因已写）。 */
int
D3D9VideoResourceNativePlanes(D3D9Device *device, D3D9Resource *resource,
                              uint32_t layer, struct pipe_resource *out[2])
{
   out[0] = out[1] = NULL;
   D3D9VideoSurface *v = resource ? resource->video : NULL;
   if (!device || !device->screen || !v || layer >= v->layers ||
       v->allocation == 0) {
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_NATIVE_PLANES, true,
                        "video resource native planes refused "
                        "(object=decode target resource=%p purpose=%s "
                        "layers=%u SubResourceIndex=%u screen=%p)\n",
                        resource, v ? PurposeName(v->purpose) : "none",
                        v ? v->layers : 0u, layer,
                        device ? (void *)device->screen : NULL);
      return -1;
   }

   /* 单层资源的别名就是单层（VideoImportAlias 的层数为 1 时建 TEXTURE_2D）：
    * 借用引用交出，公共层的拷贝只在当帧用它。 */
   if (v->alias[0] && v->alias[0]->target == PIPE_TEXTURE_2D) {
      out[0] = v->alias[0];
      out[1] = v->alias[1];
      return 0;
   }

   if (!v->native_planes) {
      v->native_planes = (struct D3D9VideoLayerPlanes *)calloc(
         v->layers, sizeof *v->native_planes);
      if (!v->native_planes) {
         D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_NATIVE_PLANES, true,
                           "video resource native planes out of memory "
                           "(object=decode target resource=%p layers=%u "
                           "bytes=%u)\n", resource, v->layers,
                           (unsigned)(v->layers * sizeof *v->native_planes));
         return -1;
      }
   }
   struct D3D9VideoLayerPlanes *lp = &v->native_planes[layer];
   if (lp->plane[0]) {
      out[0] = lp->plane[0];
      out[1] = lp->plane[1];
      return 0;
   }

   for (uint32_t p = 0; p < 2u; ++p) {
      uint32_t w = 0, h = 0;
      if (!vfmtPlaneExtent(&v->info, v->width, v->height, p, &w, &h))
         break;
      const uint64_t offset = v->layout.plane_offset[p] +
                              (uint64_t)layer * v->layout.array_stride;
      lp->plane[p] = VideoImportAlias(
         device, d3d10umd_d9vcaps::VideoFormatPlanePipe(v->format, p), w, h,
         offset, v->layout.row_pitch, &v->layout, 1u, PIPE_BIND_SAMPLER_VIEW,
         v->layout.total_size, v->allocation, NULL, 0);
      if (!lp->plane[p])
         break;
   }
   if (!lp->plane[0] || !lp->plane[1]) {
      pipe_resource_reference(&lp->plane[0], NULL);
      pipe_resource_reference(&lp->plane[1], NULL);
      D3D9VideoLogOncef(s_video_resource_logged, RES_LOG_NATIVE_PLANES, true,
                        "video resource native planes import failed "
                        "(object=decode target resource=%p layer=%u fmt=%u "
                        "%ux%u reason=plane-import)\n", resource, layer,
                        v->format, v->width, v->height);
      return -1;
   }
   out[0] = lp->plane[0];
   out[1] = lp->plane[1];
   return 0;
}

void
D3D9VideoResourceRecordFence(const D3D9Resource *resource, uint64_t fence_value)
{
   if (resource && resource->video)
      resource->video->fence_value = fence_value;
}

uint64_t
D3D9VideoResourceFenceValue(const D3D9Resource *resource)
{
   if (resource && resource->video)
      return resource->video->fence_value;
   return 0u;
}

bool
D3D9VideoResourceNoteReadWait(D3D9Resource *resource, uint64_t fence_value)
{
   if (!resource || !resource->video || fence_value == 0u)
      return false;
   if (resource->video->read_wait_value == fence_value)
      return false;
   resource->video->read_wait_value = fence_value;
   return true;
}

uint64_t
D3D9VideoResourceReadWaitValue(const D3D9Resource *resource)
{
   if (resource && resource->video)
      return resource->video->read_wait_value;
   return 0u;
}

bool
D3D9VideoResourceHandlesLock(const D3D9Resource *resource)
{
   if (!resource)
      return false;
   if (resource->video)
      return true;
   return IsCompressedBuffer((uint32_t)resource->format,
                             resource->flags.DecodeCompressedBuffer != 0);
}

/* 压缩缓冲的 Lock：只有 CPU 后备，返回后备存储里的指针。行距与层距回本次锁出
 * 的字节数（整块锁是后备的字节数，区间锁是区间长度）：DXVA2 运行时按
 * "行距 × 高 1" 得 GetBuffer 的可读写长度，压缩缓冲建成的表面高是 1，返回 0 时
 * 运行时算出的长度就是 0。区间按 Range.Offset / Range.Size 收，超过后备即拒绝。 */
static HRESULT
VideoCompressedBufferLock(D3D9Device *device, D3D9Resource *resource,
                          D3DDDIARG_LOCK *data, UINT subresource_index)
{
   (void)device;
   D3D9SubResource *sub = &resource->surfaces[subresource_index];

   /* 越界拒绝；判定的口径（先核偏移再定长度、Size 为 0 到后备末尾）在
    * D3D9VideoState.h 的 CompressedLockSpanOf。 */
   CompressedLockSpan span;
   if (!CompressedLockSpanOf(data->Flags.RangeValid != 0, data->Range.Offset,
                             data->Range.Size, sub->size, &span)) {
      D3D9WarnOncef(&s_video_lock_reject[LOCK_REJECT_RANGE],
                    "video compressed buffer lock rejected "
                    "object=Lock resource=%p sub=%u format=%u "
                    "Range.Offset=%u Range.Size=%u bytes=%zu reason=%s\n",
                    resource, subresource_index, resource->format,
                    data->Range.Offset, data->Range.Size, sub->size,
                    LockRejectName(LOCK_REJECT_RANGE));
      return E_INVALIDARG;
   }

   if (!data->Flags.NotifyOnly) {
      if (sub->cpu_locked) {
         D3D9WarnOncef(&s_video_lock_reject[LOCK_REJECT_ACTIVE],
                       "video compressed buffer lock rejected "
                       "object=Lock resource=%p sub=%u flags=0x%08x reason=%s\n",
                       resource, subresource_index, data->Flags.Value,
                       LockRejectName(LOCK_REJECT_ACTIVE));
         return E_INVALIDARG;
      }
      sub->cpu_locked = true;
      sub->cpu_lock_write = !data->Flags.ReadOnly;
   }

   data->pSurfData = sub->data + span.offset;
   data->Pitch = (UINT)span.pitch;
   data->SlicePitch = (UINT)span.slice_pitch;
   D3D9Tracef("video compressed buffer lock resource=%p sub=%u format=%u "
              "bytes=%zu flags=0x%08x offset=%zu size=%zu pitch=%u\n",
              resource, subresource_index, resource->format, sub->size,
              data->Flags.Value, span.offset, span.size, data->Pitch);
   return S_OK;
}

/* 视频格式表面的 Lock：解码目标经暂存复制，其余直接映射。
 *
 * 两条路都返回该层的亮度起点与行距，程序按 行距 × Height 找色度平面：
 *   · 按逻辑高度排的表面，别名里的色度平面本来就在 行距 × Height；
 *   · 解码目标的色度平面在 行距 × align(Height, 64)，所以映射的是按逻辑高度排
 *     的暂存，色度平面在暂存里的位置正是 行距 × Height。
 * 锁区（Area/Box）不改变起点：返回的是整层的亮度起点，程序按自己的矩形加偏移；
 * 色度平面的位置只由行距与 Height 决定。 */
static HRESULT
VideoSurfaceLock(D3D9Device *device, D3D9Resource *resource,
                 D3DDDIARG_LOCK *data, UINT subresource_index)
{
   D3D9VideoSurface *v = resource->video;
   D3D9SubResource *sub = &resource->surfaces[subresource_index];

   if (!device->pipe || !device->pipe->texture_map ||
       !device->pipe->texture_unmap) {
      D3D9WarnOncef(&s_video_lock_reject[LOCK_REJECT_NO_PIPE],
                    "video surface lock rejected object=Lock resource=%p "
                    "sub=%u flags=0x%08x pipe=%p reason=%s\n",
                    resource, subresource_index, data->Flags.Value,
                    (void *)device->pipe, LockRejectName(LOCK_REJECT_NO_PIPE));
      return E_NOTIMPL;
   }

   if (!v->locks) {
      v->locks = (D3D9VideoLayerLock *)calloc(v->layers, sizeof *v->locks);
      if (!v->locks)
         return E_OUTOFMEMORY;
   }
   D3D9VideoLayerLock *lock = &v->locks[subresource_index];
   const unsigned lock_verdict =
      VideoLayerLockVerdictOf(sub->transfer != NULL, sub->cpu_locked,
                              data->Flags.NotifyOnly != 0);

   if (lock_verdict == VIDEO_LOCK_BUSY) {
      D3D9WarnOncef(&s_video_lock_reject[LOCK_REJECT_ACTIVE],
                    "video surface lock rejected object=Lock resource=%p "
                    "sub=%u flags=0x%08x transfer=%p reason=%s\n",
                    resource, subresource_index, data->Flags.Value,
                    (void *)sub->transfer, LockRejectName(LOCK_REJECT_ACTIVE));
      return E_INVALIDARG;
   }

   if (lock_verdict == VIDEO_LOCK_NOTIFY) {
      /* 视频格式表面没有 CPU 后备可交，驻留通知只记账：本子资源加一，Unlock
       * 按同一计数配对（D3D9VideoState.h 的 NotifyLockTaken）。 */
      NotifyLockTaken(lock->notify_count);
      data->pSurfData = NULL;
      data->Pitch = 0;
      data->SlicePitch = 0;
      D3D9Tracef("video surface notify-only lock resource=%p sub=%u "
                 "flags=0x%08x depth=%u\n",
                 resource, subresource_index, data->Flags.Value,
                 lock->notify_count);
      return S_OK;
   }

   const unsigned path = LockPathOf(VideoShapeOf(v));
   D3D9VideoSurface *map_surface = v;
   uint32_t map_layer = subresource_index;
   D3D9VideoSurface *staging = NULL;

   if (path == LOCK_PATH_STAGING) {
      if (!VideoLockWaitDecodeFence(device, resource,
                                    data->Flags.DoNotWait != 0)) {
         D3D9Tracef("video surface lock would block resource=%p sub=%u "
                    "flags=0x%08x path=%s fence=%llu reason=decode-fence "
                    "-> D3DDDIERR_WASSTILLDRAWING\n",
                    resource, subresource_index, data->Flags.Value,
                    LockPathName(path),
                    (unsigned long long)D3D9VideoResourceFenceValue(resource));
         return (HRESULT)d3d10umd_d9lock::MapFailureStatus(true);
      }
      staging = VideoStagingCreate(device, v);
      if (!staging)
         return E_OUTOFMEMORY;
      if (!VideoCopyPlanes(device, staging, 0, v, subresource_index)) {
         D3D9WarnOncef(&s_video_lock_reject[LOCK_REJECT_COPY],
                       "video surface lock rejected object=Lock resource=%p "
                       "sub=%u fmt=%u %ux%u path=%s reason=%s\n",
                       resource, subresource_index, v->format, v->width,
                       v->height, LockPathName(path),
                       LockRejectName(LOCK_REJECT_COPY));
         VideoStagingRelease(staging);
         return E_NOTIMPL;
      }
      map_surface = staging;
      map_layer = 0;
   }

   /* 映射整层的亮度平面。映射暂存时去掉丢弃位与 DONTBLOCK（原因见
    * D3D9VideoState.h 的 LockUsageKeepContents）：DoNotWait 已在上面对解码栅栏
    * 兑现，暂存的映射按同步映射等本次复制完成。直接映射的路照锁标志走。 */
   unsigned usage = d3d10umd_d9lock::PipeMapUsage(data->Flags.Value, false);
   if (staging)
      usage = LockUsageKeepContents(usage);

   struct pipe_box box;
   box.x = box.y = 0;
   box.z = (int)map_layer;
   box.width = (int)(v->width / v->info.planes[0].width_div);
   box.height = (int)(v->height / v->info.planes[0].height_div);
   box.depth = 1;

   struct pipe_transfer *transfer = NULL;
   void *map = device->pipe->texture_map(device->pipe, map_surface->alias[0], 0,
                                        usage, &box, &transfer);
   if (!map || !transfer) {
      if (data->Flags.DoNotWait && !staging) {
         D3D9Tracef("video surface lock would block resource=%p sub=%u "
                    "flags=0x%08x path=%s -> D3DDDIERR_WASSTILLDRAWING\n",
                    resource, subresource_index, data->Flags.Value,
                    LockPathName(path));
         VideoStagingRelease(staging);
         return (HRESULT)d3d10umd_d9lock::MapFailureStatus(true);
      }
      D3D9WarnOncef(&s_video_lock_reject[LOCK_REJECT_MAP],
                    "video surface lock rejected object=Lock resource=%p "
                    "sub=%u fmt=%u %ux%u flags=0x%08x path=%s usage=0x%x "
                    "reason=%s\n",
                    resource, subresource_index, v->format, v->width, v->height,
                    data->Flags.Value, LockPathName(path), usage,
                    LockRejectName(LOCK_REJECT_MAP));
      VideoStagingRelease(staging);
      return D3D9DeviceFailureResult(
         device, (HRESULT)d3d10umd_d9lock::MapFailureStatus(false), "Lock");
   }

   lock->staging = staging;
   /* 写标志记在子资源的映射字段上：Unlock 按它决定要不要把暂存复制回解码目标，
    * 设备丢失与销毁路径看的是同一组字段。判定的口径见 D3D9VideoState.h 的
    * LockCopiesBack（只读与两位都不置的缺省锁以外照锁标志走，与映射的 usage
    * 同源）。 */
   sub->transfer = transfer;
   sub->transfer_map = map;
   sub->transfer_write = LockCopiesBack(data->Flags.Value);
   sub->transfer_box = box;

   data->pSurfData = map;
   data->Pitch = (UINT)transfer->stride;
   data->SlicePitch = (UINT)map_surface->layout.slice_size;
   D3D9Tracef("video surface lock resource=%p sub=%u fmt=%u %ux%u "
              "flags=0x%08x path=%s layer=%u pitch=%u slice=%u chroma=%llu\n",
              resource, subresource_index, v->format, v->width, v->height,
              data->Flags.Value, LockPathName(path), map_layer, data->Pitch,
              data->SlicePitch,
              (unsigned long long)map_surface->layout.plane_offset[1]);
   return S_OK;
}

/* 视频格式表面的 Unlock：先解映射，解码目标的可写锁再把暂存复制回这一层，然后
 * 放掉暂存。只读锁只放暂存。 */
static HRESULT
VideoSurfaceUnlock(D3D9Device *device, D3D9Resource *resource,
                   const D3DDDIARG_UNLOCK *data, UINT subresource_index)
{
   D3D9VideoSurface *v = resource->video;
   D3D9SubResource *sub = &resource->surfaces[subresource_index];

   /* 本子资源从没锁过时没有锁状态，按找不到活动锁拒绝。 */
   if (!v->locks) {
      D3D9Tracef("video surface unlock without mapping resource=%p sub=%u "
                 "flags=0x%08x\n",
                 resource, subresource_index, data->Flags.Value);
      return E_INVALIDARG;
   }
   D3D9VideoLayerLock *lock = &v->locks[subresource_index];

   /* notify-only 的锁没有映射，解锁只按本子资源的次数配对；既没有映射也没有待
    * 配对的次数时按找不到活动锁拒绝。 */
   if (!sub->transfer) {
      if (!NotifyUnlockTaken(lock->notify_count)) {
         D3D9Tracef("video surface unlock without mapping resource=%p sub=%u "
                    "flags=0x%08x\n",
                    resource, subresource_index, data->Flags.Value);
         return E_INVALIDARG;
      }
      D3D9Tracef("video surface notify-only unlock resource=%p sub=%u "
                 "flags=0x%08x depth=%u\n",
                 resource, subresource_index, data->Flags.Value,
                 lock->notify_count);
      return S_OK;
   }

   if (!device->pipe || !device->pipe->texture_unmap) {
      D3D9WarnOncef(&s_video_lock_reject[LOCK_REJECT_NO_PIPE],
                    "video surface unlock rejected object=Unlock resource=%p "
                    "sub=%u reason=%s\n",
                    resource, subresource_index,
                    LockRejectName(LOCK_REJECT_NO_PIPE));
      return E_NOTIMPL;
   }

   device->pipe->texture_unmap(device->pipe, sub->transfer);
   sub->transfer = NULL;
   sub->transfer_map = NULL;
   const bool write = sub->transfer_write;
   sub->transfer_write = false;
   memset(&sub->transfer_box, 0, sizeof(sub->transfer_box));

   D3D9VideoSurface *staging = lock->staging;
   lock->staging = NULL;
   if (!staging)
      return S_OK;

   if (write && !VideoCopyPlanes(device, v, subresource_index, staging, 0)) {
      D3D9WarnOncef(&s_video_lock_reject[LOCK_REJECT_COPY],
                    "video surface unlock rejected object=Unlock resource=%p "
                    "sub=%u fmt=%u %ux%u reason=%s\n",
                    resource, subresource_index, v->format, v->width, v->height,
                    LockRejectName(LOCK_REJECT_COPY));
      VideoStagingRelease(staging);
      return E_NOTIMPL;
   }

   VideoStagingRelease(staging);
   D3D9Tracef("video surface unlock resource=%p sub=%u write=%u\n", resource,
              subresource_index, write ? 1 : 0);
   return S_OK;
}

HRESULT
D3D9VideoResourceLock(D3D9Device *device, D3D9Resource *resource,
                      D3DDDIARG_LOCK *data, UINT subresource_index)
{
   if (!resource || !data || subresource_index >= resource->surf_count)
      return E_INVALIDARG;
   if (!resource->video)
      return VideoCompressedBufferLock(device, resource, data,
                                       subresource_index);
   return VideoSurfaceLock(device, resource, data, subresource_index);
}

HRESULT
D3D9VideoResourceUnlock(D3D9Device *device, D3D9Resource *resource,
                        const D3DDDIARG_UNLOCK *data, UINT subresource_index)
{
   if (!resource || !data || subresource_index >= resource->surf_count)
      return E_INVALIDARG;

   if (!resource->video) {
      D3D9SubResource *sub = &resource->surfaces[subresource_index];
      sub->cpu_locked = false;
      sub->cpu_lock_write = false;
      D3D9Tracef("video compressed buffer unlock resource=%p sub=%u\n",
                 resource, subresource_index);
      return S_OK;
   }
   return VideoSurfaceUnlock(device, resource, data, subresource_index);
}
