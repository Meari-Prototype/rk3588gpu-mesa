/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9VideoProcess.cpp --
 *    D3D9 的 DXVA2 视频处理设备与一帧的绘制（D3D9 设备函数表里
 *    pfnCreateVideoProcessDevice 起的六项）。
 *
 *    建（CreateVideoProcessDevice）：核对设备 GUID（逐行或 bob）、
 *    DXVADDI_VIDEODESC 的主流格式与尺寸、渲染目标格式与声明的子流上限
 *    （0～15 收下），判定在 D3D9VideoState.h 的 VpDeviceVerdictOf；通过后建
 *    一个视频处理设备对象，记下设备 GUID 的序号、主流格式与尺寸、目标格式与
 *    声明的子流上限。合成器随本对象建与
 *    拆（第一次交 GPU 画时建）：一台设备上可以有多个视频处理设备，各持一份合成器，
 *    互不影响。
 *
 *    一帧：VideoProcessBeginFrame 与 VideoProcessEndFrame 只记帧的开合，运行时
 *    的规则是设目标只在两者之外、处理帧只在两者之间 [网页:
 *    processing-video-frames.md]；SetVideoProcessRenderTarget 核对目标资源是六种
 *    输出格式之一、带 VideoProcessRenderTarget 或 RenderTarget 位、子资源号在层数
 *    之内，记下资源与子资源号；VideoProcessBlt 把 DXVA2 的入参换成绘制层的处理
 *    状态（与 D3D11 的视频处理器同一份 VideoProcessorState.h 的结构），逐层准备
 *    与绘制交公共层（VideoCoreVp.h 的 VideoCoreVpPrepareLayer、VideoCoreVpBlt），
 *    与 D3D11 一侧同一份。
 *
 *    主流与最多 7 个子流各占一层，按样本次序叠放（主流在最下）：主流只收四种
 *    视频格式，子流收能力表报的九种（四种视频格式与五种 RGB），每个子流的格式、
 *    矩形与平面 alpha 按自己的样本换算。逐行设备不做去隔行；bob 设备把隔行的
 *    样本按场取行，交错的帧按样本的时刻选一场（见 D3D9VideoState.h 的 VpFieldOf）。
 *    每一路按 DXVA2 的字段填：源的扩展格式（矩阵与标称范围）换成 11.1 版
 *    颜色空间字（RGB 子流按 RGB 范围），源与目标矩形、背景色、alpha 一律取本次
 *    的字段（DDI 结构每次都带全量取值，"已改变"位只是提示），ProcAmp 四项的
 *    16.16 定点换成滤镜的整数取值（只作用于主流），背景色按 AYUV 的 16 位样本
 *    换算。分量视图第一次当输入时建、存在资源上：视频格式表面每层一组
 *    （D3D9VideoResourceChannels），RGB 表面每个子资源一组（VpRgbChannels），
 *    资源释放时放。
 *
 *    绘制在设备的 pipe 上进行，入口持 D3D9PipeLockGuard；绘制前后由公共层保存与
 *    还原 pipe 状态。读解码表面
 *    之前按同步一侧的做法在 3D 上下文上 GPU 等这块表面的视频栅栏
 *    （D3D9VideoWaitBefore3DRead）。
 *
 *    入口的拒绝与不支持写对象、字段与取值，同一原因只写第一次；能力不报的项
 *    （降噪与细节增强滤镜）照收、不参与绘制，每个对象写一次原因。
 *
 *    DXVA-HD 的处理器、状态与绘制也在本文件（pfnCreateVideoProcessor 起的七项）：
 *    CreateVideoProcessor 核对处理器 GUID（两个设备 GUID 之一），建一个处理器
 *    对象；两个设状态的入口按 D3D9VideoState.h 的类别逐项核对并保存 blt 的七类
 *    与流的十九类状态；两个取私有状态的入口一律返回 E_INVALIDARG 并写 GUID（驱动
 *    没有自定的私有状态）；VideoProcessBltHD 把保存的 blt 状态与流状态换成绘制层
 *    的处理状态，与 DXVA2 一侧同一份公共层绘制；DestroyVideoProcessor 放合成器
 *    与对象。入口只返回 S_OK、E_INVALIDARG 与 E_OUTOFMEMORY。
 * 文档：VID-D9V-VP
 */

#include "D3D9Private.h"

#include "D3D9Video.h"
#include "D3D9VideoCaps.h"
#include "D3D9VideoState.h"
#include "Debug.h"
#include "VideoCore.h"
#include "VideoCoreDeint.h"
#include "VideoCoreVp.h"
#include "VideoCoreVpHw.h"

#include "util/u_inlines.h"
#include "util/u_sampler.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

using namespace d3d10umd_d9vstate;
using namespace d3d10umd_d9vcaps;

/* 0xE0C 的入口（pan_wddm_kmod_video.h 的 pan_wddm_kmod_video_iep_result）。按运行
 * 时通道在入口一侧取结果：Escape 的设备句柄由 D3D9 入口持有，公共层只把两个数组
 * 搬出来。原型与 D3D11 一侧（VideoProcessorBlt.cpp）同一份声明。 */
extern "C" int
pan_wddm_kmod_video_iep_result(struct pan_kmod_dev *dev, uint64_t hcontext,
                               uint64_t seq, rkgpu_video_iep_result *out,
                               int32_t *out_nt);

/* ---- 每台设备的 IEP2 去隔行执行状态 ---- */

/* 设备结构在 D3D9Private.h，本模块不为它加字段：状态按设备指针登记在下面这张
 * 进程级的链表里（与 RGB 表面的作业跟踪表同一做法）。条目只放指针与计数，建
 * 设备时登记、关适配器时写合计并释放；绘制入口在设备锁内按指针取。用链表而不是
 * 固定表：设备丢失之后应用反复销毁与重建 D3D9 设备时，旧条目一直留到关适配器，
 * 固定表会被这些旧条目占满。 */
struct D3D9DeintSlot
{
   const D3D9Device        *device;
   HANDLE                   adapter;   /* 登记时的运行时适配器句柄（关适配器时按它选） */
   struct VideoCoreDeintDev d;
   struct D3D9DeintSlot    *next;
};

static struct D3D9DeintSlot *s_deint_list;
static SRWLOCK s_deint_lock = SRWLOCK_INIT;
static volatile LONG s_deint_alloc_failed;

/* 按设备指针查已登记的条目；调用方持锁。 */
static struct D3D9DeintSlot *
DeintSlotOf(const D3D9Device *device)
{
   for (struct D3D9DeintSlot *slot = s_deint_list; slot != NULL;
        slot = slot->next)
      if (slot->device == device)
         return slot;
   return NULL;
}

/* 建 D3D9 设备时登记本设备的执行状态：已有同指针的条目时先把上一份的合计写出来、
 * 再把适配器读数更新为当前这台（设备地址被复用时旧计数不丢也不带进新设备），然后
 * 清零并从头开始；没有条目时在链表头插一项。分配失败时写一行原因，此后本次绘制按
 * 没有状态处理（退返回 bob，不让绘制回错）。 */
void
D3D9VideoDeintDeviceCreate(D3D9Device *device)
{
   struct D3D9DeintSlot *slot;
   struct VideoCoreDeintDev reused;
   bool had_old = false;

   memset(&reused, 0, sizeof reused);
   if (device == NULL)
      return;
   AcquireSRWLockExclusive(&s_deint_lock);
   slot = DeintSlotOf(device);
   if (slot == NULL) {
      slot = (struct D3D9DeintSlot *)calloc(1, sizeof *slot);
      if (slot != NULL) {
         slot->device = device;
         slot->adapter = device->hRTAdapter;
         slot->next = s_deint_list;
         s_deint_list = slot;
      }
   } else {
      /* 走到这里说明上一台设备的 DestroyDevice 没有走到（正常路径由它释放条目）：
       * 先把上一份合计留一份，出锁之后再写，不让打印占着锁。 */
      reused = slot->d;
      had_old = true;
      slot->adapter = device->hRTAdapter;
   }
   if (slot != NULL)
      VideoCoreDeintDevInit(&slot->d);
   ReleaseSRWLockExclusive(&s_deint_lock);
   if (had_old)
      VideoCoreDeintLogTotals(&reused);
   if (slot == NULL &&
       InterlockedCompareExchange(&s_deint_alloc_failed, 1, 0) == 0) {
      D3D9Warnf("video: deint device state object=device device=%p "
                "field=alloc value=%u reason=alloc (the IEP2 deinterlacing "
                "state is not kept; draws through IEP2 fall back to bob)\n",
                (void *)device, (unsigned)sizeof(struct D3D9DeintSlot));
   }
}

/* 拆 D3D9 设备时（D3D9State.cpp 的 D3D9DestroyDevice，在拆 pipe 与视频节点上下文
 * 之前）写这台设备的合计并释放它的条目。取本设备的 pipe 锁：绘制入口在同一个锁内
 * 取槽，因此正在画的那一次走完之后才释放，D3D9VideoDeintState 返回的槽不会悬垂。
 * 建设备失败的四条路径上锁还没有建，守卫按 ready 跳过。 */
void
D3D9VideoDeintDeviceDestroy(D3D9Device *device)
{
   struct D3D9DeintSlot **link;
   struct D3D9DeintSlot *slot = NULL;

   if (device == NULL)
      return;
   D3D9PipeLockGuard pipe_lock(device, "DeintDeviceDestroy");
   AcquireSRWLockExclusive(&s_deint_lock);
   for (link = &s_deint_list; *link != NULL; link = &(*link)->next) {
      if ((*link)->device != device)
         continue;
      slot = *link;
      *link = slot->next;
      break;
   }
   ReleaseSRWLockExclusive(&s_deint_lock);
   if (slot == NULL)
      return;
   VideoCoreDeintLogTotals(&slot->d);
   free(slot);
}

/* 绘制入口取本设备的执行状态；没有登记（分配失败或设备没登记过）时返回 NULL。
 * 调用方持本设备的 pipe 锁（两个绘制入口都持 D3D9PipeLockGuard），销毁取同一把
 * 锁，所以返回的槽在一次绘制期间有效。 */
struct VideoCoreDeintDev *
D3D9VideoDeintState(const D3D9Device *device)
{
   struct D3D9DeintSlot *slot;

   AcquireSRWLockShared(&s_deint_lock);
   slot = DeintSlotOf(device);
   ReleaseSRWLockShared(&s_deint_lock);
   return slot != NULL ? &slot->d : NULL;
}

/* 关适配器时作为最后的处理：把本适配器还留着的条目各写一行合计并释放。正常路径每台设备的
 * 条目已由 D3D9VideoDeintDeviceDestroy 释放，这里只剩设备没有走 DestroyDevice 的
 * 情形（例如运行时中途结束）。别的适配器的条目留给它自己关的时候。 */
void
D3D9VideoDeintDeviceRelease(HANDLE hRTAdapter)
{
   struct D3D9DeintSlot **link;

   AcquireSRWLockExclusive(&s_deint_lock);
   link = &s_deint_list;
   while (*link != NULL) {
      struct D3D9DeintSlot *slot = *link;

      if (slot->adapter != hRTAdapter) {
         link = &slot->next;
         continue;
      }
      VideoCoreDeintLogTotals(&slot->d);
      *link = slot->next;
      free(slot);
   }
   ReleaseSRWLockExclusive(&s_deint_lock);
}

/* 这台适配器的 IEP2 可用性：0xE08 的读数、节点映射与 VideoVpHw 开关取适配器读数
 * （struct D3D9VideoCaps），判定用公共层 VideoCaps.h 的 Iep2Available（与 D3D11
 * 一侧同一份：不要求 VideoEnable 与 Running，IEP2 的上电链有自己的开关）。
 * 能力答复、设备 GUID 列表、DXVA-HD 的处理器计数与绘制入口的去隔行判定都取这一
 * 处，结论因此相同。caps 为 NULL（读不到）时回假。 */
bool
D3D9VideoIep2Available(const D3D9VideoCaps *caps)
{
   d3d10umd_vidcaps::VideoState state = { 0u, 0u, 0u, 0u, 0u };
   d3d10umd_vidcaps::VideoNodeMap map =
      d3d10umd_vidcaps::VideoNodeMapEmpty();

   if (caps == NULL)
      return false;
   state = d3d10umd_vidcaps::VideoStateFromE08(
      caps->e08_ok, caps->e08_size, caps->e08_version, caps->e08_nodes,
      caps->e08_video_enable, caps->e08_running, caps->e08_backfill);
   if (caps->nodes_read) {
      for (uint32_t i = 0; i < (uint32_t)d3d10umd_vidcaps::VIDEO_UNIT_COUNT; i++)
         map.ordinal[i] = caps->node_ordinal[i];
   }
   return d3d10umd_vidcaps::Iep2Available(state, map, (int)caps->vp_hw_kind,
                                          caps->vp_hw_value);
}

/* ---- IEP2 的执行层入口（D3D9 一侧的闭包与调用表） ---- */

/* 结果读回闭包：0xE0C 按（单元 8 上下文，用户序号）取一项结果，所以闭包带那个
 * 上下文与它的 kmod 设备（hcontext 在上下文里）。两台设备各有自己的上下文与
 * 设备，闭包按本次运行填。 */
struct D3D9DeintResultClosure
{
   struct VideoNodeCtx *ctx;
   struct pan_kmod_dev *dev;
};

/* 结果读回口与调用表只在有视频编解码的档里编：表里逐项引用视频核心、kmod 的视频
 * 一层与栅栏原语，结果读回口还引用 0xE0C 的入口，软件档一个都没有。静态表即使不被
 * 调用也会被链接器看到，所以整张表进宏，那一档由末尾给一张空表。 */
#ifdef D3D10UMD_HAVE_VCODEC

/* 执行层的结果读回口（K5，Escape 0xE0C）：读到且 ReadOk 非 0 时把 Status 与两个
 * 数组按同序交给执行层并返回 true；ReadOk 为 0（作业没执行）或 Escape 失败时回
 * false，执行层按"取不到"计 feedback_late、不等待，会话沿用上一份运动矢量表。
 * 结果好坏的判定（bit0 完成、bit4 总线错、bit5 超时）由 iep2_result_ok 做，这里
 * 只搬值。 */
static bool
D3D9DeintResultRead(void *closure, uint64_t user_seq, struct iep2_result *out)
{
   struct D3D9DeintResultClosure *c = (struct D3D9DeintResultClosure *)closure;
   rkgpu_video_iep_result res;
   int32_t nt = 0;

   if (c == NULL || c->ctx == NULL || c->dev == NULL || out == NULL ||
       user_seq == 0u)
      return false;
   memset(&res, 0, sizeof res);
   if (pan_wddm_kmod_video_iep_result(c->dev, c->ctx->hcontext, user_seq, &res,
                                      &nt) != 0)
      return false;
   if (res.ReadOk == 0u)
      return false;
   out->int_sts = res.Status;
   for (uint32_t k = 0; k < IEP2_DECT_WORDS; k++)
      out->dect[k] = res.Dect[k];
   for (uint32_t k = 0; k < IEP2_HIST_WORDS; k++)
      out->mv_hist[k] = res.MvHist[k];
   return true;
}

/* 执行层用到的平台调用表：除结果读回口外与执行层内置的一份相同
 * （VideoCoreDeint.cpp 的 deint_builtin_ops）。内置的一份是那个文件的私有数据，
 * 入口只能自己再填一份同值的表；result_ctx 按本次运行填闭包，所以每次运行拷一份
 * 再改那两项。 */
static const struct VideoCoreDeintOps *
DeintOps(void)
{
   static const struct VideoCoreDeintOps ops = {
      VideoCoreAllocAndMap,
      VideoCoreReleaseBuffer,
      panfrost_wddm_video_resource_written,
      VideoCoreSyncBeforeDecode,
      pan_wddm_fence_read,
      pan_wddm_kmod_video_submit,
      VideoCoreSyncAfterSubmit,
      VideoCoreCpuWait,
      D3D9DeintResultRead,
      NULL,
   };
   return &ops;
}

#else /* !D3D10UMD_HAVE_VCODEC */

/* 纯软件档没有视频单元、0xE0C 的结果读回口与执行层的实体（VideoCoreDeint.cpp 在
 * 那一档退返回 bob）：调用方照旧拷一份表，表是空的，一项都调不到。 */
static const struct VideoCoreDeintOps *
DeintOps(void)
{
   static const struct VideoCoreDeintOps ops = { NULL };
   return &ops;
}

#endif /* D3D10UMD_HAVE_VCODEC */

/* 视频处理的设备对象（D3D9Object 的 payload，同 D3D9DecodeDevice 的放法）。
 * 只放标量与指针，随 D3D9_OBJECT_VIDEO_PROCESS 的对象一起分配与释放；合成器
 * 在第一次交 GPU 画时建，拆本对象时放。 */
struct D3D9VideoProcessDevice
{
   D3D9Device *device;      /* 建它的设备 */
   unsigned    guid_index;  /* 0 逐行（DXVADDI_VideoProcProgressiveDevice），1 bob */
   uint32_t    width;       /* 视频描述的样本宽 */
   uint32_t    height;      /* 视频描述的样本高 */
   uint32_t    format;      /* DXVADDI_VIDEODESC::Format 原值（D3DDDIFORMAT） */
   uint32_t    rt_format;   /* 渲染目标格式原值（D3DDDIFORMAT） */
   uint32_t    max_substreams;   /* 应用声明的子流上限（MaxSubStreams 原值，0～15） */
   bool        frame_open;  /* BeginFrame 之后、EndFrame 之前 */
   HANDLE      target;      /* SetVideoProcessRenderTarget 记下的目标资源 */
   UINT        target_sub;  /* 目标资源上的子资源号（层号） */
   unsigned    blits;       /* 绘制次数（含失败的） */
   struct VideoCoreCompositor *compositor;  /* 第一次交 GPU 画时建 */
   struct VideoCoreVpCounters counters;     /* 本对象绘制的拒绝与绘制计数（公共层记） */
   uint32_t    logged;      /* 本对象的"原因只写第一次"位 */
   /* 本对象的 RGA3 路径已停用：一次提交失败（不是设备丢失）之后由执行层置位，
    * 此后本对象都在 GPU 上画（判定原因 disabled）。 */
   bool        vp_hw_disabled;
   /* 本对象各路输入的 IEP2 会话（按流号：主流是 0，子流不走 IEP2）。MD、MV 记的是
    * 这一路的运动历史，两路共用会互相污染，因此每路一份；会话的四块缓冲与两帧
    * 输出随本对象拆（D3D9DestroyVideoProcessDevice）。 */
   struct VideoCoreDeintSession *deint_sessions[VP_CAP_SUBSTREAMS + 1u];
};

/* 拒绝的限频位，按原因一项（同一个原因只写第一次，之后不再写）。 */
static volatile LONG s_device_reject[VP_DEVICE_VERDICT_COUNT];
static volatile LONG s_target_reject[VP_TARGET_VERDICT_COUNT];
static volatile LONG s_blt_reject[VP_BLT_VERDICT_COUNT];
/* 不属于上面三张判定表的原因各占一个限频槽：帧的开合与两个入口的句柄、目标
 * 表面的重取、设备的 pipe 缺失、绘制层没有该格式与 alpha 填充计划。 */
static volatile LONG s_begin_nested;
static volatile LONG s_end_no_frame;
static volatile LONG s_begin_no_device;
static volatile LONG s_end_no_device;
static volatile LONG s_target_gone;
static volatile LONG s_no_pipe;
static volatile LONG s_format;
static volatile LONG s_alpha_fill;

/* 每个对象各记一次的原因：样本格式与扩展格式的不受理、ProcAmp 与 alpha 的
 * 越界、滤镜不生效、分量视图无法创建、取样尺寸为 0、源或目标矩形不受理、NV12
 * 输出上 alpha 填充不生效、子流的六类不受理、隔行样本的场序与样本的时刻。屏的
 * 能力、合成器与绘制的原因由公共层按本对象的计数写（VideoCoreVpCounters）。
 * 一个原因一个位，先出现的原因不会压掉后面的日志。 */
enum {
   VP_LOG_SAMPLE = 1u << 0,
   VP_LOG_IN_FORMAT = 1u << 1,
   VP_LOG_OUT_FORMAT = 1u << 2,
   VP_LOG_PROCAMP = 1u << 3,
   VP_LOG_ALPHA = 1u << 4,
   VP_LOG_FILTER = 1u << 5,
   VP_LOG_SOURCE_VIEW = 1u << 9,
   VP_LOG_SOURCE_SIZE = 1u << 10,
   VP_LOG_GEOMETRY = 1u << 11,
   VP_LOG_ALPHA_OUT = 1u << 13,
   VP_LOG_SUBSTREAM_NO_RESOURCE = 1u << 14,
   VP_LOG_SUBSTREAM_FORMAT = 1u << 15,
   VP_LOG_SUBSTREAM_SUB = 1u << 16,
   VP_LOG_SUBSTREAM_SAMPLE = 1u << 17,
   VP_LOG_SUBSTREAM_SURFACE = 1u << 18,
   VP_LOG_SUBSTREAM_DRAW_FORMAT = 1u << 19,
   VP_LOG_FIELD_PROGRESSIVE = 1u << 20,
   VP_LOG_FIELD_DEINTERLACE = 1u << 21,
   VP_LOG_FIELD_TIME = 1u << 22,
   VP_LOG_FIELD_REPEAT = 1u << 23,
   VP_LOG_FIELD_TFF = 1u << 24,
   VP_LOG_SAMPLES = 1u << 25,           /* 样本数超过 DXVA2 的 16 个上限 */
   VP_LOG_DEINT_REFS = 1u << 26,        /* 自适应：参考帧不够，退返回 bob */
   VP_LOG_DEINT_HW = 1u << 27,          /* 自适应：IEP2 不可用或状态没登记，退返回 bob */
   VP_LOG_DEINT_FORMAT = 1u << 28,      /* 自适应：输入不是 NV12，退返回 bob */
   VP_LOG_DEINT_SIZE = 1u << 29,        /* 自适应：超出 IEP2 的尺寸，退返回 bob */
};

/* D3D9Object 的 payload 起点（与 D3D9DecodeDevice 同一放法与对齐核对）。 */
static D3D9VideoProcessDevice *
VideoProcessDeviceCast(D3D9Object *object)
{
   static_assert(offsetof(D3D9Object, data) % alignof(void *) == 0,
                 "video process device payload misaligned");
   return (D3D9VideoProcessDevice *)object->data;
}

/* 句柄是不是一个视频处理设备，是就回它的私有数据。句柄不是本类对象时回
 * NULL。 */
static D3D9VideoProcessDevice *
VideoProcessDeviceOf(D3D9Device *device, HANDLE hVideoProcess)
{
   D3D9Object *object = (D3D9Object *)hVideoProcess;

   if (!object || object->kind != D3D9_OBJECT_VIDEO_PROCESS)
      return NULL;
   D3D9VideoProcessDevice *vp = VideoProcessDeviceCast(object);
   return vp->device == device ? vp : NULL;
}

/* RECT 换成绘制层的矩形（同布局：四个 int32）。 */
static d3d10umd_vidvp::Rect
VpRectOfRect(const RECT &rect)
{
   return VpRectOf(rect.left, rect.top, rect.right, rect.bottom);
}

/* 一块表面的平面读数：视频格式表面（四种视频格式）走 D3D9VideoResourcePlanes，
 * RGB 表面走资源自己的 pipe 资源与子资源的宽高。输入（主流与子流）与输出都用
 * 它；layer 是取样或渲染目标面要取的层号，layers 是子资源号的上界。 */
struct VpPlanes
{
   uint32_t format;
   uint32_t width;
   uint32_t height;
   uint32_t sub;          /* 子资源号 */
   uint32_t layer;        /* 取样或渲染目标面取的层号 */
   uint32_t layers;       /* 子资源号的上界 */
   unsigned plane_count;
   struct pipe_resource *plane[2];
};

static bool
VpPlanesOf(D3D9Resource *resource, UINT sub, VpPlanes *out)
{
   memset(out, 0, sizeof *out);
   if (!resource)
      return false;
   out->sub = sub;

   D3D9VideoPlanes video;
   if (D3D9VideoResourcePlanes(resource, &video)) {
      if (sub >= video.layers)
         return false;
      out->format = video.format;
      out->width = video.width;
      out->height = video.height;
      out->layer = sub;
      out->layers = video.layers;
      out->plane_count = video.plane_count;
      out->plane[0] = video.plane[0];
      out->plane[1] = video.plane[1];
      return true;
   }

   if (!resource->pipe_resource || !resource->surfaces ||
       sub >= resource->surf_count)
      return false;
   out->format = (uint32_t)resource->format;
   out->width = resource->surfaces[sub].width;
   out->height = resource->surfaces[sub].height;
   out->layer = D3D9PipeLayer(resource, sub);
   out->layers = resource->surf_count;
   out->plane_count = 1;
   out->plane[0] = resource->pipe_resource;
   return true;
}

/* 资源能不能当视频处理的输出：带 VideoProcessRenderTarget 位，或带 RenderTarget
 * 位（RGB 表面与纹理）。 */
static bool
VpOutputUsageOk(const D3D9Resource *resource)
{
   return resource &&
      (resource->flags.VideoProcessRenderTarget || resource->flags.RenderTarget);
}

/* 输出资源上的子资源号上界：视频格式表面是层数，其余是子资源数。 */
static uint32_t
VpOutputLayers(const D3D9Resource *resource)
{
   D3D9VideoPlanes video;

   if (D3D9VideoResourcePlanes(resource, &video))
      return video.layers;
   return resource ? resource->surf_count : 0;
}

/* 一个平面的渲染目标面：一级、一层，按值填写（不经上下文的 create_surface，
 * 与 D3D11 一侧的输出视图同一做法）。 */
static void
VpInitSurface(struct pipe_surface *surface, struct pipe_resource *plane,
              uint32_t layer)
{
   memset(surface, 0, sizeof *surface);
   pipe_resource_reference(&surface->texture, plane);
   surface->format = plane->format;
   surface->level = 0;
   surface->first_layer = layer;
   surface->last_layer = layer;
}

/* 放掉按值填写的渲染目标面。 */
static void
VpReleaseSurface(struct pipe_surface *surface)
{
   if (surface)
      pipe_resource_reference(&surface->texture, NULL);
}

/* RGB 表面（视频格式以外）一个子资源当输入时的三张分量视图：第一次用到时建，
 * 存在资源上（D3D9Resource::vp_rgb_channels，每个子资源一组），资源释放时放
 * （D3D9VideoRgbChannelsRelease），每次绘制不再另建。建它们的上下文记在
 * vp_rgb_pipe；换了上下文时先放旧的。无法创建时返回 NULL，*out_result 与 *failed
 * 写公共层的结果码与分量号。 */
static const struct VideoCoreVpChannels *
VpRgbChannels(D3D9Device *device, D3D9Resource *res, const VpPlanes &planes,
              uint32_t in_dxgi, enum VideoCoreVpChannelsResult *out_result,
              uint32_t *failed)
{
   *out_result = VIDEO_VP_CHANNELS_NO_PLANE;
   *failed = 0;
   if (!device->pipe || planes.sub >= res->surf_count)
      return NULL;
   if (res->vp_rgb_channels && res->vp_rgb_pipe != device->pipe)
      D3D9VideoRgbChannelsRelease(res);
   if (!res->vp_rgb_channels) {
      res->vp_rgb_channels = (struct VideoCoreVpChannels *)calloc(
         res->surf_count, sizeof *res->vp_rgb_channels);
      if (!res->vp_rgb_channels) {
         *out_result = VIDEO_VP_CHANNELS_NO_VIEW;
         return NULL;
      }
      res->vp_rgb_pipe = device->pipe;
   }
   struct VideoCoreVpChannels *ch = &res->vp_rgb_channels[planes.sub];
   if (ch->view[0] == NULL) {
      *out_result = VideoCoreVpChannelsCreate(device->pipe, in_dxgi, planes.plane,
                                              planes.layer, 0, ch, failed);
      if (*out_result != VIDEO_VP_CHANNELS_OK)
         return NULL;
   }
   *out_result = VIDEO_VP_CHANNELS_OK;
   return ch;
}

/* 普通纹理（D3D9 视频处理的 RGB 输入与输出）在视频处理硬件上的跟踪槽。D3D9Resource
 * 的结构在 D3D9Private.h，所以按资源指针记一张进程内的表：表面第一次交 RGA3 时建
 * 项，资源释放时由 D3D9VideoRgbChannelsRelease 收尾（等作业、解映射、放项）。设备
 * 的 pipe 锁每个设备一把，这张表却是进程级：多个设备会同时改链头，因此另加一把
 * 进程级的锁，只保护链表的增删查。等作业与解映射在这把锁之外进行，它们要等栅栏
 * 并调回调，不占锁。 */
struct VpRgbHwUse
{
   D3D9Resource       *resource;
   struct VideoVpHwUse use;
   struct VpRgbHwUse  *next;
};
static struct VpRgbHwUse *s_rgb_hw_uses;
/* 上表的锁。静态初始化（SRWLOCK_INIT）：不用建、不用释放，各次取用之间没有
 * "谁先建"的竞争。本文件持这把锁的路径不再取它，这样不依赖 SRWLOCK 可重入。 */
static SRWLOCK s_rgb_hw_lock = SRWLOCK_INIT;

/* 一块 RGB 表面的跟踪项：已有就沿用，create 为真时新建。无法创建时写一行原因并
 * 返回 NULL（这一次交 GPU）。链表的增删查在 s_rgb_hw_lock 里，返回的项由调用方在
 * 锁外使用。 */
static struct VpRgbHwUse *
VpRgbHwUseOf(D3D9Resource *resource, bool create)
{
   static volatile LONG s_oom_logged;

   if (resource == NULL)
      return NULL;

   struct VpRgbHwUse *e = NULL;
   AcquireSRWLockExclusive(&s_rgb_hw_lock);
   for (e = s_rgb_hw_uses; e != NULL; e = e->next) {
      if (e->resource == resource)
         break;
   }
   if (e == NULL && create) {
      e = (struct VpRgbHwUse *)calloc(1, sizeof *e);
      if (e != NULL) {
         e->resource = resource;
         e->next = s_rgb_hw_uses;
         s_rgb_hw_uses = e;
      }
   }
   ReleaseSRWLockExclusive(&s_rgb_hw_lock);

   if (e == NULL && create) {
      D3D9WarnOncef(&s_oom_logged,
                    "video: video processing out of memory (object=surface "
                    "field=rga3 tracking value=NULL bytes=%u resource=%p)\n",
                    (unsigned)sizeof *e, (void *)resource);
   }
   return e;
}

void
D3D9VideoRgbChannelsRelease(D3D9Resource *resource)
{
   if (resource && resource->vp_rgb_channels) {
      for (UINT i = 0; i < resource->surf_count; ++i)
         VideoCoreVpChannelsRelease(resource->vp_rgb_pipe,
                                    &resource->vp_rgb_channels[i]);
      free(resource->vp_rgb_channels);
      resource->vp_rgb_channels = NULL;
      resource->vp_rgb_pipe = NULL;
   }

   /* 视频处理硬件用过这块 RGB 表面：先 CPU 等它的最后一个作业（作业未完成时解
    * 映射会造成视频 IOMMU 页错误），再解映射、放跟踪项。这里没有设备指针（资源
    * 释放的调用链不带设备），设备丢失不上报，只写等待失败的原因。 */
   struct VpRgbHwUse *e = VpRgbHwUseOf(resource, false);
   if (e == NULL)
      return;

   D3D9VpHwWaitUse(NULL, &e->use, false, "rgb-surface-destroyed");
#ifdef D3D10UMD_HAVE_VCODEC
   if (e->use.va != 0 && e->use.ctx != NULL && e->use.ctx->dev != NULL)
      pan_wddm_kmod_video_unmap(e->use.ctx->dev, e->use.va, e->use.va_size, 0);
#endif

   AcquireSRWLockExclusive(&s_rgb_hw_lock);
   struct VpRgbHwUse **link = &s_rgb_hw_uses;
   while (*link != NULL && *link != e)
      link = &(*link)->next;
   if (*link == e)
      *link = e->next;
   ReleaseSRWLockExclusive(&s_rgb_hw_lock);
   free(e);
}

/* ---- 视频处理硬件（RGA3）的表面与作业跟踪 ---- */

/* 本设备能不能交 RGA3：开关允许（VideoCaps.h 的 VpHwAllowed）、适配器的节点映射
 * 里有 RGA3、本对象没有因提交失败停用（三项与 D3D11 一侧 VideoCoreVpHwReady 同一
 * 口径）。caps 读不到时按不能。 */
static bool
VpHwReady(D3D9Device *device, bool disabled, bool *out_allowed, bool *out_node)
{
   const D3D9VideoCaps *caps = D3D9VideoCapsOfDevice(device);

   *out_allowed = caps != NULL &&
      d3d10umd_vidcaps::VpHwAllowed(caps->vp_hw_kind, caps->vp_hw_value);
   *out_node = caps != NULL && caps->nodes_read &&
      caps->node_ordinal[d3d10umd_vidcaps::VIDEO_UNIT_RGA3 - 1u] != 0u;
   return !disabled && *out_allowed && *out_node;
}

/* 一块表面在视频处理硬件上的读数：视频格式表面按布局与整份映射
 * （D3D9VideoResourceVpHwSurface），RGB 表面用 panfrost 的布局并按 make_linear 转
 * 线性（输出侧要转，输入侧要求已经是线性）。只在 VpHwReady 为真时由入口调用；
 * 失败时 valid 为假，判定层按 in-surface / out-surface 交 GPU（原因行由本函数与
 * 视频格式表面一侧各写一次）。 */
static int
VpHwSurfaceOf(D3D9Device *device, D3D9Resource *resource, const VpPlanes &planes,
              bool make_linear, unsigned map_node, struct VideoNodeCtx *map_ctx,
              struct VideoCoreVpHwSurface *out)
{
   memset(out, 0, sizeof *out);
   if (!device || !resource)
      return -1;

   if (resource->video != NULL)
      return D3D9VideoResourceVpHwSurface(resource, planes.layer, map_node,
                                          map_ctx, out);

   static volatile LONG s_rgb_logged;
   out->why = VIDEO_VP_HW_SURF_NO_ALLOC;
   if (!device->pipe || resource->pipe_resource == NULL ||
       D3D9PipeMipLevel(resource, planes.sub) != 0) {
      D3D9VideoLogOncef(&s_rgb_logged, 0, true,
                        "video processing surface refused object=surface "
                        "resource=%p field=%s value=%u sub=%u fmt=%u (an RGB "
                        "surface with a level 0 pipe resource is required)\n",
                        (void *)resource,
                        !device->pipe ? "pipe" : "resource/level",
                        D3D9PipeMipLevel(resource, planes.sub), planes.sub,
                        planes.format);
      return -1;
   }

#ifdef D3D10UMD_HAVE_VCODEC
   struct vd_raster raster;
   if (panfrost_wddm_video_resource_raster(device->pipe, resource->pipe_resource,
                                           make_linear, &raster) != 0) {
      out->why = raster.linear ? VIDEO_VP_HW_SURF_NO_ALLOC
                               : VIDEO_VP_HW_SURF_NOT_LINEAR;
      return -1;
   }

   struct VpRgbHwUse *e = VpRgbHwUseOf(resource, true);
   if (e == NULL) {
      out->why = VIDEO_VP_HW_SURF_NO_MAP;
      return -1;
   }

   /* 分配换了（转过线性会换 BO）：先等旧作业、解映射旧的，再映射新的。 */
   if (e->use.va != 0 && e->use.alloc != raster.alloc_handle) {
      D3D9VpHwWaitUse(device, &e->use, false, "surface-remap");
      if (e->use.ctx != NULL && e->use.ctx->dev != NULL)
         pan_wddm_kmod_video_unmap(e->use.ctx->dev, e->use.va, e->use.va_size,
                                   0);
      e->use.va = 0;
      e->use.va_size = 0;
      e->use.alloc = 0;
   }

   if (e->use.va == 0) {
      const uint64_t bytes = vfmtAlignUp(raster.alloc_size, 4096);
      uint64_t va = 0;
      if (map_ctx == NULL || map_ctx->dev == NULL || bytes == 0 ||
          VideoCoreMap32(map_ctx->dev, &map_ctx->cmdbuf, raster.alloc_handle,
                         bytes, &va) != 0) {
         out->why = VIDEO_VP_HW_SURF_NO_MAP;
         D3D9VideoLogOncef(&s_rgb_logged, 1, true,
                           "video processing surface map failed "
                           "object=surface resource=%p alloc=0x%x bytes=%llu "
                           "fmt=%u %ux%u context=%p\n", (void *)resource,
                           raster.alloc_handle, (unsigned long long)bytes,
                           planes.format, planes.width, planes.height,
                           (void *)map_ctx);
         return -1;
      }
      e->use.ctx = map_ctx;
      e->use.va = va;
      e->use.va_size = bytes;
      e->use.alloc = raster.alloc_handle;
   }

   if (!VideoVpHwSurfaceFromRaster(e->use.va, planes.layer, raster.offset,
                                   raster.layer_stride, raster.row_stride,
                                   planes.height, out)) {
      out->why = VIDEO_VP_HW_SURF_NO_MAP;
      return -1;
   }
   out->use = &e->use;

   static unsigned s_raster_log;
   if (d3d10umd_log_slot(&s_raster_log)) {
      DebugPrintf("video: rga3 raster surface fmt=%u layer=%u va=0x%X "
                  "pitch=%u height=%u converted=%d\n", planes.format,
                  (unsigned)planes.layer, out->va_y, out->stride,
                  out->aligned_height, raster.converted ? 1 : 0);
   }
   return 0;
#else
   /* 纯软件构建里 panfrost 的布局入口没有编入：RGB 表面不交视频处理硬件。 */
   (void)make_linear;
   (void)map_node;
   (void)map_ctx;
   return -1;
#endif
}

/* Lock 之前等视频处理硬件的作业：视频格式表面用资源上的跟踪槽，RGB 表面用
 * 上面的表。DoNotWait 的锁遇到未完成的点时返回 false，调用方回"还在画"。entry 是
 * 调用入口的短词（Lock 入口传 rga3-lock），等待失败时写进日志的 where=，便于区分
 * 是哪个入口在等。 */
bool
D3D9VideoWaitBeforeLockVpHw(D3D9Device *device, D3D9Resource *resource,
                            bool do_not_wait, const char *entry)
{
   if (device == NULL || resource == NULL)
      return true;

   struct VideoVpHwUse *use = D3D9VideoResourceVpHwUse(resource);
   if (use == NULL) {
      struct VpRgbHwUse *e = VpRgbHwUseOf(resource, false);
      use = e != NULL ? &e->use : NULL;
   }
   if (!D3D9VpHwWaitUse(device, use, do_not_wait, entry))
      return false;
   return true;
}

/* ---- 自适应去隔行（IEP2）的输入与退回 ---- */

/* 一个视频格式表面的一层换成公共层的输入读数（格式、尺寸、分量视图与 32 位地址）：
 * 主流与参考帧同一做法（与 VpPrepareLayer 取表面的写法相同，只是不等表面的视频
 * 栅栏——参考帧的写者由执行层的 3D → IEP2 等待统一保证）。资源为空、平面取不到
 * 或分量视图无法创建时返回 false（*out 清零），调用方按参考帧取不到退返回 bob。 */
static bool
VpDeintInputOf(D3D9Device *device, D3D9Resource *res, const VpPlanes &planes,
               uint32_t in_dxgi, unsigned map_node, struct VideoNodeCtx *map_ctx,
               bool want_hw, VideoCoreVpInput *out)
{
   enum VideoCoreVpChannelsResult cr = VIDEO_VP_CHANNELS_OK;
   uint32_t failed = 0;

   memset(out, 0, sizeof *out);
   out->format = in_dxgi;
   out->width = planes.width;
   out->height = planes.height;
   if (device == NULL || res == NULL)
      return false;
   if (want_hw)
      VpHwSurfaceOf(device, res, planes, false, map_node, map_ctx, &out->hw);
   if (res->video != NULL) {
      out->channels = D3D9VideoResourceChannels(device, res, planes.layer,
                                                in_dxgi, &cr);
   } else {
      out->channels = VpRgbChannels(device, res, planes, in_dxgi, &cr, &failed);
   }
   return out->channels != NULL;
}

/* 两个绘制入口（VideoProcessBlt、VideoProcessBltHD）共用的逐层准备写日志时用的
 * 对象读数与"原因只写第一次"的位：entry 与 object 是日志里的入口名与对象名，各位
 * 是本入口自己的位（两个入口的位表各自一份）。后四个位是按自适应去隔行建的对象
 * 退返回 bob 的四个原因（参考帧不够、IEP2 不可用、输入格式、尺寸）。 */
struct VpDrawLog
{
   const char *entry;       /* "VideoProcessBlt" 或 "VideoProcessBltHD" */
   const char *object;      /* "video process device" 或 "dxvahd processor" */
   const char *rect_field;  /* 几何拒绝时写的两个矩形字段名 */
   HANDLE      handle;
   uint32_t   *logged;
   uint32_t    bit_view;
   uint32_t    bit_size;
   uint32_t    bit_geometry;
   uint32_t    bit_deint;
   uint32_t    bit_deint_refs;
   uint32_t    bit_deint_hw;
   uint32_t    bit_deint_format;
   uint32_t    bit_deint_size;
};

/* 判定退返回 bob 的一行：每个对象每个原因只写第一次。stream 是层号（这一帧在绘制
 * 里的路号），sample-index 是它在样本数组里的下标——自适应设备的样本数组带参考帧，
 * 两个数可能不同，写出来才能对上入参。原因短词、帧格式、输出帧号、参考帧数、输入
 * 格式与尺寸、IEP2 的可用读数一并写出。执行层内部的退回（上下文、缓冲、提交、
 * 等待）另由公共层写（video: deint fallback 那一组），这里只管判定层的四个原因。 */
static void
VpLogDeintFallback(const VpDrawLog &log, uint32_t stream, uint32_t sample_index,
                   const d3d10umd_vidvp::DeinterlaceHwRequest &req,
                   uint32_t fallback)
{
   uint32_t bit = 0u;
   const char *why;

   switch (fallback) {
   case d3d10umd_vidvp::kFallbackRefsMissing:
      bit = log.bit_deint_refs;
      why = "the adaptive device needs one previous and one future frame";
      break;
   case d3d10umd_vidvp::kFallbackHwUnavailable:
      bit = log.bit_deint_hw;
      why = "no IEP2 node, or the VideoVpHw switch is off";
      break;
   case d3d10umd_vidvp::kFallbackFormat:
      bit = log.bit_deint_format;
      why = "only NV12 input goes through IEP2";
      break;
   case d3d10umd_vidvp::kFallbackSize:
      bit = log.bit_deint_size;
      why = "outside the IEP2 size limits (width 1..1920, height 1..1088)";
      break;
   default:
      return;
   }
   if (!VideoLogOnce(log.logged, bit))
      return;
   D3D9Warnf("video: %s fallback object=%s handle=%p stream=%u "
             "sample-index=%u reason=%s frame-format=%u output-index=%u past=%u "
             "future=%u format=%u size=%ux%u hw=%d (%s) -> bob\n", log.entry,
             log.object, log.handle, stream, sample_index,
             d3d10umd_vidvp::DeinterlaceFallbackText(
                       (d3d10umd_vidvp::DeinterlaceFallback)fallback),
             req.frame_format, req.output_index, req.past_frames,
             req.future_frames, req.input_format, req.width, req.height,
             req.hw_available ? 1 : 0, why);
}

/* 按自适应项建的对象把三帧交给执行层：取单元 8 的上下文（每台设备一份，本次调用
 * 内复用）、本设备的执行状态与两张参考帧的输入读数。三帧齐全时调
 * VideoCoreDeintRun；DONE 时 *io 换成 IEP2 输出的那一帧、*progressive 置真（这一路
 * 的状态要按逐行交给逐层准备），BOB 时原样按 bob 画。上下文、状态或参考帧取不到时
 * 也按 bob（执行层负责写它自己的原因；判定层的四个原因在调用之前已写过）。
 * 设备丢失返回 VIDEO_DEINT_LOST，由调用方照起点的失败处理处置。 */
static enum VideoCoreDeintResult
VpDeintRun(D3D9Device *device, VpDrawLog *log, uint32_t index,
           struct VideoCoreDeintSession **slot, struct VideoCoreDeintDev *d,
           struct VideoNodeCtx **io_ctx, const d3d10umd_vidvp::DeinterlaceHwPlan *plan,
           const VideoCoreVpInput *cur, const VideoCoreVpInput *past,
           const VideoCoreVpInput *future, uint32_t output_index,
           VideoCoreVpInput *io, bool *progressive)
{
   struct VideoNodeCtx *ctx = *io_ctx;
   VideoCoreLostSink lost;

   *progressive = false;
   if (d == NULL) {
      if (VideoLogOnce(log->logged, log->bit_deint_hw))
         D3D9Warnf("video: %s fallback object=%s handle=%p stream=%u "
                   "reason=hw-unavailable field=device-state value=NULL "
                   "(the IEP2 deinterlacing state is not registered) -> bob\n",
                   log->entry, log->object, log->handle, index);
      return VIDEO_DEINT_BOB;
   }
   if (ctx == NULL) {
      ctx = D3D9VideoVpHwCtx(device, d3d10umd_vidcaps::VIDEO_UNIT_IEP2);
      *io_ctx = ctx;
   }
   lost.report = D3D9VpHwLostReport;
   lost.ctx = device;

   VideoCoreDeintOps ops = *DeintOps();
   D3D9DeintResultClosure closure = { ctx, ctx != NULL ? ctx->dev : NULL };
   ops.result_ctx = &closure;

   VideoCoreDeintArgs args;
   memset(&args, 0, sizeof args);
   args.pipe = device->pipe;
   args.dev = ctx != NULL ? ctx->dev : NULL;
   args.ctx = ctx;
   args.d = d;
   args.slot = slot;
   args.plan = plan;
   args.cur = cur;
   args.past = past;
   args.future = future;
   args.output_index = output_index;
   args.stream = index;
   args.lost = &lost;
   args.ops = &ops;

   switch (VideoCoreDeintRun(&args, io)) {
   case VIDEO_DEINT_DONE:
      *progressive = true;
      return VIDEO_DEINT_DONE;
   case VIDEO_DEINT_LOST:
      return VIDEO_DEINT_LOST;
   default:
      return VIDEO_DEINT_BOB;
   }
}

/* 一层的准备结果：画、这一路没有目标矩形不画、按参数拒绝、分量视图无法创建。 */
enum VpLayerResult {
   VP_LAYER_DRAW = 0,
   VP_LAYER_SKIP,
   VP_LAYER_INVALID,
   VP_LAYER_OUT_OF_MEMORY,
};

/* 一路输入准备成绘制层的一层（两个入口同一做法）：读表面之前等它的视频栅栏，
 * 取这一层的分量视图（视频格式表面与 RGB 表面都取资源上存的那一组，第一次用到
 * 时建），再交公共层的逐层准备（几何、去隔行、平面 alpha、颜色管线与色度取样）。
 * index 是层号、sample_index 是样本或流的下标（日志用），output_index 是场号
 * （DXVA2 按样本时刻选，DXVA-HD 取流数据的 OutputIndex），past_frames 与
 * future_frames 是交公共层的参考帧数（DXVA2 与 DXVA-HD 的自适应处理器为 0；
 * 不为 0 时公共层按多帧去隔行拒绝，与 D3D11 一侧同一判定），opaque 为真的一路
 * 不让像素 alpha 参与混合（DXVA2 的主流）。失败时已写原因。
 * replace 非空时这一路的输入取它（自适应去隔行走 IEP2 时入口已把输入换成 IEP2
 * 输出的那一帧；退返回 bob 时入口已按同一个表面建好读数）：分量视图与 32 位地址都
 * 在它里面，不再按资源重取，否则会把输出的逐行帧又按原表面画一遍。 */
static VpLayerResult
VpPrepareLayer(D3D9Device *device, const VpDrawLog &log, uint32_t index,
               uint32_t sample_index, D3D9Resource *res,
               const VpPlanes &planes, uint32_t in_dxgi,
               uint32_t out_dxgi, const VpPlanes &dst_planes,
               uint32_t output_index, uint32_t past_frames,
               uint32_t future_frames, bool opaque,
               const d3d10umd_vidvp::OutputState &output,
               const d3d10umd_vidvp::StreamState &ss,
               struct VideoCoreVpCounters *counters, bool hw_ready,
               unsigned map_node, struct VideoNodeCtx *map_ctx,
               VideoCoreVpInput *vin, VideoCoreVpLayer *layer,
               const VideoCoreVpInput *replace = NULL)
{
   D3D9VideoWaitBefore3DRead(device, res, log.entry);

   if (replace != NULL) {
      *vin = *replace;
   } else {
      memset(vin, 0, sizeof *vin);
      vin->format = in_dxgi;
      vin->width = planes.width;
      vin->height = planes.height;

      /* 视频处理硬件的输入表面：只在可能交 RGA3 或 IEP2 时取（失败时 valid 为假，
       * 原因已写一行，判定层按 in-surface 交 GPU）。输入要求已经是线性
       * （make_linear 为假）。 */
      if (hw_ready)
         VpHwSurfaceOf(device, res, planes, false, map_node, map_ctx, &vin->hw);

      enum VideoCoreVpChannelsResult cr = VIDEO_VP_CHANNELS_OK;
      uint32_t failed = 0;
      if (res->video) {
         vin->channels = D3D9VideoResourceChannels(device, res, planes.layer, in_dxgi,
                                                   &cr);
      } else {
         vin->channels = VpRgbChannels(device, res, planes, in_dxgi, &cr, &failed);
      }
      if (vin->channels == NULL) {
         if (VideoLogOnce(log.logged, log.bit_view)) {
            D3D9Warnf("video: %s REJECT object=%s handle=%p stream=%u "
                      "sample-index=%u field=component value=%u planes=%u "
                      "format=%u reason=%s (sampler view creation failed) "
                      "-> %s\n", log.entry, log.object, log.handle, index,
                      sample_index, failed, planes.plane_count,
                      planes.format,
                      cr == VIDEO_VP_CHANNELS_NO_PLANE ? "no-plane" : "no-view",
                      cr == VIDEO_VP_CHANNELS_NO_PLANE ? "E_INVALIDARG"
                                                       : "E_OUTOFMEMORY");
         }
         return cr == VIDEO_VP_CHANNELS_NO_PLANE ? VP_LAYER_INVALID
                                                 : VP_LAYER_OUT_OF_MEMORY;
      }
   }

   VideoCoreVpLayerArgs args;
   args.in = vin;
   args.ss = &ss;
   args.index = index;
   args.output = &output;
   args.out_format = out_dxgi;
   args.out_width = dst_planes.width;
   args.out_height = dst_planes.height;
   args.output_index = output_index;
   args.extra_frames =
      d3d10umd_vidvp::DeinterlaceRefFrames(past_frames, future_frames);
   args.opaque = opaque;
   uint32_t status = 0;
   const enum VideoCoreVpLayerVerdict verdict =
      VideoCoreVpPrepareLayer(&args, layer, &status, counters);
   switch (verdict) {
   case VIDEO_VP_LAYER_DRAW:
      return VP_LAYER_DRAW;
   case VIDEO_VP_LAYER_SKIP:
      /* 这一路没有目标矩形：不画，也不占一层。 */
      return VP_LAYER_SKIP;
   case VIDEO_VP_LAYER_NO_SIZE:
      if (VideoLogOnce(log.logged, log.bit_size)) {
         D3D9Warnf("video: %s REJECT object=%s handle=%p stream=%u "
                   "sample-index=%u field=texture-size value=%ux%u surface=%ux%u "
                   "format=%u (the sampled texture has no size) -> E_INVALIDARG\n",
                   log.entry, log.object, log.handle, index, sample_index,
                   vin->channels->tex_width, vin->channels->tex_height,
                   planes.width, planes.height, planes.format);
      }
      return VP_LAYER_INVALID;
   case VIDEO_VP_LAYER_GEOMETRY:
      if (VideoLogOnce(log.logged, log.bit_geometry)) {
         D3D9Warnf("video: %s REJECT object=%s handle=%p stream=%u "
                   "sample-index=%u field=%s value=%d,%d,%d,%d/%d,%d,%d,%d "
                   "surface=%ux%u output=%ux%u status=%u -> E_INVALIDARG\n",
                   log.entry, log.object, log.handle, index, sample_index,
                   log.rect_field, (int)ss.source_rect.left,
                   (int)ss.source_rect.top, (int)ss.source_rect.right,
                   (int)ss.source_rect.bottom, (int)ss.dest_rect.left,
                   (int)ss.dest_rect.top, (int)ss.dest_rect.right,
                   (int)ss.dest_rect.bottom, planes.width, planes.height,
                   dst_planes.width, dst_planes.height, status);
      }
      return VP_LAYER_INVALID;
   case VIDEO_VP_LAYER_DEINTERLACE:
      if (VideoLogOnce(log.logged, log.bit_deint)) {
         D3D9Warnf("video: %s REJECT object=%s handle=%p stream=%u "
                   "sample-index=%u "
                   "field=FrameFormat/OutputIndex/PastFrames/FutureFrames "
                   "value=%u/%u/%u/%u status=%u reason=%s (%s) "
                   "-> E_INVALIDARG\n", log.entry, log.object, log.handle,
                   index, sample_index, ss.frame_format, output_index,
                   past_frames, future_frames, status,
                   d3d10umd_vidvp::DeinterlaceStatusName(status),
                   d3d10umd_vidvp::DeinterlaceStatusText(status));
      }
      return VP_LAYER_INVALID;
   case VIDEO_VP_LAYER_COLORSPACE:
   default:
      /* 颜色空间的拒绝公共层已写一行（计数 reject_colorspace）。 */
      return VP_LAYER_INVALID;
   }
}

/* 建视频处理设备：核对设备 GUID、主流格式与尺寸、目标格式与子流数，建对象。
 * 合成器不在这里建（第一次交 GPU 画时建，见文件头）。 */
HRESULT APIENTRY
D3D9CreateVideoProcessDevice(HANDLE hDevice,
                             D3DDDIARG_CREATEVIDEOPROCESSDEVICE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "CreateVideoProcessDevice");
   D3D9_STATE_GATE(device, "CreateVideoProcessDevice");

   if (!data->pVideoProcGuid) {
      D3D9Warnf("video: CreateVideoProcessDevice REJECT object=video process "
                "device field=pVideoProcGuid value=NULL -> E_INVALIDARG\n");
      return E_INVALIDARG;
   }

   const int guid_index = VpGuidIndex((const uint8_t *)data->pVideoProcGuid);
   const uint32_t format = (uint32_t)data->VideoDesc.Format;
   const uint32_t rt_format = (uint32_t)data->RenderTargetFormat;

   VpDeviceCheck check;
   check.guid_known = guid_index >= 0;
   check.format_ok = VpFormatAccepted(format);
   check.rt_ok = VpRtFormatIndex(rt_format) >= 0;
   check.substreams_ok = VpCreateMaxSubStreamsOk(data->MaxSubStreams);

   const unsigned verdict = VpDeviceVerdictOf(check);
   if (verdict != VP_DEVICE_OK) {
      switch (verdict) {
      case VP_DEVICE_UNKNOWN_GUID:
         D3D9WarnOncef(&s_device_reject[verdict],
                       "video: CreateVideoProcessDevice REJECT object=video "
                       "process device field=pVideoProcGuid value=0x%08lX "
                       "reason=%s (expected the progressive, the bob or the "
                       "adaptive device guid) -> E_INVALIDARG\n",
                       (unsigned long)data->pVideoProcGuid->Data1,
                       VpDeviceVerdictName(verdict));
         break;
      case VP_DEVICE_BAD_FORMAT:
         D3D9WarnOncef(&s_device_reject[verdict],
                       "video: CreateVideoProcessDevice REJECT object=video "
                       "process device field=VideoDesc.Format value=%u(0x%08X) "
                       "reason=%s (NV12, P010, YUY2 and AYUV are accepted) "
                       "-> E_INVALIDARG\n",
                       format, format, VpDeviceVerdictName(verdict));
         break;
      case VP_DEVICE_BAD_RT_FORMAT:
         D3D9WarnOncef(&s_device_reject[verdict],
                       "video: CreateVideoProcessDevice REJECT object=video "
                       "process device field=RenderTargetFormat value=%u(0x%08X) "
                       "reason=%s (six output formats are accepted) "
                       "-> E_INVALIDARG\n",
                       rt_format, rt_format, VpDeviceVerdictName(verdict));
         break;
      default:
         D3D9WarnOncef(&s_device_reject[verdict],
                       "video: CreateVideoProcessDevice REJECT object=video "
                       "process device field=MaxSubStreams value=%u reason=%s "
                       "limit=15 (DXVA2 takes up to 15 substreams) "
                       "-> E_INVALIDARG\n",
                       data->MaxSubStreams, VpDeviceVerdictName(verdict));
         break;
      }
      return E_INVALIDARG;
   }

   D3D9Object *object = D3D9CreateObject(D3D9_OBJECT_VIDEO_PROCESS,
                                         sizeof(D3D9VideoProcessDevice), NULL);
   if (!object) {
      D3D9Warnf("video: CreateVideoProcessDevice out of memory (object=video "
                "process device field=size value=%u)\n",
                (unsigned)sizeof(D3D9VideoProcessDevice));
      return E_OUTOFMEMORY;
   }

   D3D9VideoProcessDevice *vp = VideoProcessDeviceCast(object);

   vp->device = device;
   vp->guid_index = (unsigned)guid_index;
   vp->width = data->VideoDesc.SampleWidth;
   vp->height = data->VideoDesc.SampleHeight;
   vp->format = format;
   vp->rt_format = rt_format;
   vp->max_substreams = data->MaxSubStreams;
   vp->frame_open = false;
   vp->target = NULL;
   vp->target_sub = 0;
   vp->blits = 0;
   vp->compositor = NULL;
   memset(&vp->counters, 0, sizeof vp->counters);
   vp->logged = 0;
   for (unsigned i = 0; i < VP_CAP_SUBSTREAMS + 1u; ++i)
      vp->deint_sessions[i] = NULL;

   D3D9Tracef("video: CreateVideoProcessDevice ok object=video process device "
              "handle=%p device=%s size=%ux%u format=%u rt=%u "
               "max-substreams=%u cap-substreams=%u\n",
               object, guid_index == 1 ? "bob" : (guid_index == 2 ? "adaptive"
                                                                : "progressive"),
               vp->width, vp->height, vp->format, vp->rt_format,
               vp->max_substreams, VP_CAP_SUBSTREAMS);
   data->hVideoProcess = object;
   return S_OK;
}

/* 拆视频处理设备：先放合成器（它的对象都在设备的 pipe 上建），再放对象。运行时
 * 保证视频处理设备先于设备销毁，因此这里不等视频栅栏。句柄不是本设备的 DXVA2
 * 视频处理设备时写一次原因、不放：放了会拆掉别的对象且漏掉它的合成器。 */
HRESULT APIENTRY
D3D9DestroyVideoProcessDevice(HANDLE hDevice, HANDLE hVideoProcess)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   D3D9Tracef("video: DestroyVideoProcessDevice handle=%p\n", hVideoProcess);
   if (!device)
      return S_OK;

   D3D9PipeLockGuard pipe_lock(device, "DestroyVideoProcessDevice");
   D3D9VideoProcessDevice *vp = VideoProcessDeviceOf(device, hVideoProcess);
   if (!vp) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged,
                    "video: DestroyVideoProcessDevice ignored object=video "
                    "process device field=hVideoProcess value=%p kind=%d "
                    "reason=no-device -> S_OK\n",
                    hVideoProcess,
                    hVideoProcess ? (int)((D3D9Object *)hVideoProcess)->kind : -1);
      return S_OK;
   }
   if (vp->compositor && device->pipe)
      VideoCoreVpDestroyCompositor(device->pipe, &vp->compositor);
   /* 本对象各路输入的 IEP2 会话：按流号逐个拆。拆一路先 CPU 等它最后一个作业与
    * 最后一个读两帧输出的作业，再解映射与释放（会话的缓冲在作业未完成时解映射会
    * 造成视频 IOMMU 页错误）。运行时保证视频处理设备先于 D3D9 设备销毁，pipe 在
    * 这里仍然有效。 */
   if (device->pipe) {
      VideoCoreLostSink lost;
      lost.report = D3D9VpHwLostReport;
      lost.ctx = device;
      for (unsigned i = 0; i < VP_CAP_SUBSTREAMS + 1u; ++i)
         VideoCoreDeintSessionDestroy(device->pipe, &lost, NULL,
                                      &vp->deint_sessions[i]);
   }
   D3D9Tracef("video: DestroyVideoProcessDevice object=video process device "
              "handle=%p blits=%u\n", hVideoProcess, vp->blits);
   free(hVideoProcess);
   return S_OK;
}

/* 进入一帧。运行时的规则：设目标与处理帧各在自己的一段里，两者不重叠。 */
HRESULT APIENTRY
D3D9VideoProcessBeginFrame(HANDLE hDevice, HANDLE hVideoProcess)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "VideoProcessBeginFrame");
   D3D9_STATE_GATE(device, "VideoProcessBeginFrame");

   D3D9VideoProcessDevice *vp = VideoProcessDeviceOf(device, hVideoProcess);
   if (!vp) {
      D3D9WarnOncef(&s_begin_no_device,
                    "video: VideoProcessBeginFrame REJECT object=video process "
                    "device handle=%p field=hVideoProcess value=%p "
                    "reason=no-device -> E_INVALIDARG\n", hVideoProcess,
                    hVideoProcess);
      return E_INVALIDARG;
   }
   if (vp->frame_open) {
      D3D9WarnOncef(&s_begin_nested,
                    "video: VideoProcessBeginFrame REJECT object=video process "
                    "device handle=%p field=frame_open value=1 reason=nested "
                    "-> E_INVALIDARG\n", hVideoProcess);
      return E_INVALIDARG;
   }
   vp->frame_open = true;
   return S_OK;
}

/* 结束一帧。pHandleComplete 是 SDK 头标注的保留字段，不写。 */
HRESULT APIENTRY
D3D9VideoProcessEndFrame(HANDLE hDevice,
                         D3DDDIARG_VIDEOPROCESSENDFRAME *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "VideoProcessEndFrame");
   D3D9_STATE_GATE(device, "VideoProcessEndFrame");

   D3D9VideoProcessDevice *vp =
      VideoProcessDeviceOf(device, data->hVideoProcess);
   if (!vp) {
      D3D9WarnOncef(&s_end_no_device,
                    "video: VideoProcessEndFrame REJECT object=video process "
                    "device handle=%p field=hVideoProcess value=%p "
                    "reason=no-device -> E_INVALIDARG\n",
                    data->hVideoProcess, data->hVideoProcess);
      return E_INVALIDARG;
   }
   if (!vp->frame_open) {
      D3D9WarnOncef(&s_end_no_frame,
                    "video: VideoProcessEndFrame REJECT object=video process "
                    "device handle=%p field=frame_open value=0 reason=no-frame "
                    "-> E_INVALIDARG\n", data->hVideoProcess);
      return E_INVALIDARG;
   }
   vp->frame_open = false;
   return S_OK;
}

/* 设视频处理的渲染目标：核对资源的格式是能力表报的六种渲染目标格式之一、用途
 * 是 DDI 文档列的三种合法目标之一（VpOutputUsageOk）、子资源号在层数之内，记下
 * 资源与子资源号。格式不要求等于建设备时的 RenderTargetFormat：DDI 文档只规定
 * 目标表面的种类，没有这一条 [参考: ext-src/windows-driver-docs/windows-driver-docs-pr/display/creating-a-render-target-surface-for-video-processing.md:18-24]。 */
HRESULT APIENTRY
D3D9SetVideoProcessRenderTarget(
   HANDLE hDevice, const D3DDDIARG_SETVIDEOPROCESSRENDERTARGET *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "SetVideoProcessRenderTarget");
   D3D9_STATE_GATE(device, "SetVideoProcessRenderTarget");

   D3D9VideoProcessDevice *vp =
      VideoProcessDeviceOf(device, data->hVideoProcess);
   D3D9Resource *resource = data->hRenderTarget
      ? D3D9CastResource(data->hRenderTarget) : NULL;
   const uint32_t format = resource ? (uint32_t)resource->format : 0u;
   const uint32_t layers = VpOutputLayers(resource);

   VpTargetCheck check;
   check.device = vp != NULL;
   check.frame_open = vp && vp->frame_open;
   check.resource = resource != NULL;
   check.format_ok = VpRtFormatIndex(format) >= 0;
   check.usage_ok = VpOutputUsageOk(resource);
   check.sub_ok = resource != NULL && data->SubResourceIndex < layers;

   const unsigned verdict = VpTargetVerdictOf(check);
   if (verdict != VP_TARGET_OK) {
      switch (verdict) {
      case VP_TARGET_NO_DEVICE:
         D3D9WarnOncef(&s_target_reject[verdict],
                       "video: SetVideoProcessRenderTarget REJECT object=video "
                       "process device handle=%p field=hVideoProcess value=%p "
                       "reason=%s -> E_INVALIDARG\n",
                       data->hVideoProcess, data->hVideoProcess,
                       VpTargetVerdictName(verdict));
         break;
      case VP_TARGET_IN_FRAME:
         D3D9WarnOncef(&s_target_reject[verdict],
                       "video: SetVideoProcessRenderTarget REJECT object=video "
                       "process device handle=%p field=frame_open value=1 "
                       "reason=%s (the target is set outside the frame) "
                       "-> E_INVALIDARG\n",
                       data->hVideoProcess, VpTargetVerdictName(verdict));
         break;
      case VP_TARGET_BAD_FORMAT:
         D3D9WarnOncef(&s_target_reject[verdict],
                       "video: SetVideoProcessRenderTarget REJECT object=video "
                       "process device handle=%p field=RenderTargetFormat "
                       "value=%u device-rt-format=%u reason=%s (six output "
                       "formats are accepted) -> E_INVALIDARG\n",
                       data->hVideoProcess, format, vp->rt_format,
                       VpTargetVerdictName(verdict));
         break;
      case VP_TARGET_BAD_USAGE:
         D3D9WarnOncef(&s_target_reject[verdict],
                       "video: SetVideoProcessRenderTarget REJECT object=video "
                       "process device handle=%p field=Flags value=0x%08X "
                       "reason=%s (VideoProcessRenderTarget or RenderTarget is "
                       "required) -> E_INVALIDARG\n",
                       data->hVideoProcess, resource->flags.Value,
                       VpTargetVerdictName(verdict));
         break;
      case VP_TARGET_BAD_SUB:
         D3D9WarnOncef(&s_target_reject[verdict],
                       "video: SetVideoProcessRenderTarget REJECT object=video "
                       "process device handle=%p field=SubResourceIndex value=%u "
                       "layers=%u reason=%s -> E_INVALIDARG\n",
                       data->hVideoProcess, data->SubResourceIndex, layers,
                       VpTargetVerdictName(verdict));
         break;
      default:
         D3D9WarnOncef(&s_target_reject[verdict],
                       "video: SetVideoProcessRenderTarget REJECT object=video "
                       "process device handle=%p field=hRenderTarget value=%p "
                       "reason=%s -> E_INVALIDARG\n",
                       data->hVideoProcess, data->hRenderTarget,
                       VpTargetVerdictName(verdict));
         break;
      }
      return E_INVALIDARG;
   }

   vp->target = data->hRenderTarget;
   vp->target_sub = data->SubResourceIndex;
   return S_OK;
}

/* 一次 VideoProcessBlt：把 DXVA2 的入参换成绘制层的处理状态，交给公共层画。 */
HRESULT APIENTRY
D3D9VideoProcessBlt(HANDLE hDevice, const D3DDDIARG_VIDEOPROCESSBLT *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "VideoProcessBlt");
   D3D9_STATE_GATE(device, "VideoProcessBlt");

   if (!device->pipe) {
      D3D9WarnOncef(&s_no_pipe,
                    "video: VideoProcessBlt REJECT object=device field=pipe "
                    "value=NULL reason=no-pipe -> E_INVALIDARG\n");
      return E_INVALIDARG;
   }

   D3D9VideoProcessDevice *vp =
      VideoProcessDeviceOf(device, data->hVideoProcess);
   /* 样本数组与主流样本：逐行与 bob 设备只取第 0 个；自适应设备按 TargetFrame 从
    * 主流样本里选当前帧，过去与将来帧各取前后一个（D3D9VideoState.h 的
    * D3D9PickRefSamples）。参考样本也占数组位置（DXVA2 的约定），因此自适应设备的
    * 数组是"参考帧 + 当前帧 + 参考帧 + 子流"，主流样本不止一个。DXVA2 一次最多 16
    * 个样本，超过时不看数组内容（下面的核对据此拒绝）。 */
   const bool adaptive = vp != NULL && vp->guid_index == 2u;
   D3D9SampleView views[16];
   D3D9DeintPick pick = { 0, -1, -1 };
   uint32_t main_count = 1u;
   const uint32_t sample_count = data->pSrcSurfaces ? data->NumSrcSurfaces : 0u;
   if (vp != NULL && sample_count > 16u) {
      if (VideoLogOnce(&vp->logged, VP_LOG_SAMPLES)) {
         D3D9Warnf("video: VideoProcessBlt REJECT object=video process device "
                   "handle=%p field=NumSrcSurfaces value=%u limit=16 (DXVA2 takes "
                   "at most 16 samples) -> E_INVALIDARG\n", data->hVideoProcess,
                   data->NumSrcSurfaces);
      }
      return E_INVALIDARG;
   }
   if (adaptive && data->pSrcSurfaces && sample_count != 0u) {
      for (uint32_t i = 0; i < sample_count; ++i) {
         views[i].sample_format =
            VpExtSampleFormat(data->pSrcSurfaces[i].SampleFormat.Value);
         views[i].start = (int64_t)data->pSrcSurfaces[i].Start;
         views[i].end = (int64_t)data->pSrcSurfaces[i].End;
      }
      main_count = D3D9MainStreamCount(views, sample_count);
      pick = D3D9PickRefSamples(views, sample_count, (int64_t)data->TargetFrame);
   }
   const uint32_t main_index =
      adaptive ? (uint32_t)(pick.cur >= 0 ? pick.cur : 0) : 0u;
   const DXVADDI_VIDEOSAMPLE *sample =
      (sample_count != 0u && data->pSrcSurfaces && main_index < sample_count)
         ? &data->pSrcSurfaces[main_index] : NULL;
   D3D9Resource *src = sample && sample->SrcResource
      ? D3D9CastResource(sample->SrcResource) : NULL;
   D3D9VideoPlanes src_planes;
   const bool src_video = D3D9VideoResourcePlanes(src, &src_planes);

   VpBltCheck check;
   check.device = vp != NULL;
   check.frame_open = vp && vp->frame_open;
   check.target = vp && vp->target != NULL;
   check.sources = sample != NULL;
   check.source_ok = src_video && VpFormatAccepted(src_planes.format);
   check.source_sub_ok = src_video &&
      sample->SrcSubResourceIndex < src_planes.layers;
   /* 子流数按数组里主流之后的部分算：参考帧不是图层，不占 8 路的份额。 */
   const uint32_t substream_count =
      sample_count > main_count ? sample_count - main_count : 0u;
   check.substreams = vp && VpSubStreamCountOk(1u + substream_count,
                                               VP_CAP_SUBSTREAMS);

   const unsigned verdict = VpBltVerdictOf(check);
   if (verdict != VP_BLT_OK) {
      switch (verdict) {
      case VP_BLT_NO_DEVICE:
         D3D9WarnOncef(&s_blt_reject[verdict],
                       "video: VideoProcessBlt REJECT object=video process "
                       "device field=hVideoProcess value=%p reason=%s "
                       "-> E_INVALIDARG\n",
                       data->hVideoProcess, VpBltVerdictName(verdict));
         break;
      case VP_BLT_NO_FRAME:
         D3D9WarnOncef(&s_blt_reject[verdict],
                       "video: VideoProcessBlt REJECT object=video process "
                       "device handle=%p field=frame_open value=0 reason=%s "
                       "(frames are processed between BeginFrame and "
                       "EndFrame) -> E_INVALIDARG\n",
                       data->hVideoProcess, VpBltVerdictName(verdict));
         break;
      case VP_BLT_NO_TARGET:
         D3D9WarnOncef(&s_blt_reject[verdict],
                       "video: VideoProcessBlt REJECT object=video process "
                       "device handle=%p field=hRenderTarget value=NULL "
                       "reason=%s (SetVideoProcessRenderTarget comes first) "
                       "-> E_INVALIDARG\n",
                       data->hVideoProcess, VpBltVerdictName(verdict));
         break;
      case VP_BLT_NO_SOURCE:
         D3D9WarnOncef(&s_blt_reject[verdict],
                       "video: VideoProcessBlt REJECT object=video process "
                       "device handle=%p field=NumSrcSurfaces value=%u "
                       "sources=%p reason=%s -> E_INVALIDARG\n",
                       data->hVideoProcess, data->NumSrcSurfaces,
                       (const void *)data->pSrcSurfaces,
                       VpBltVerdictName(verdict));
         break;
      case VP_BLT_SOURCE_SUB:
         D3D9WarnOncef(&s_blt_reject[verdict],
                       "video: VideoProcessBlt REJECT object=video process "
                       "device handle=%p field=SrcSubResourceIndex value=%u "
                       "layers=%u reason=%s -> E_INVALIDARG\n",
                       data->hVideoProcess, sample->SrcSubResourceIndex,
                       src_planes.layers, VpBltVerdictName(verdict));
         break;
      case VP_BLT_SUBSTREAMS:
         D3D9WarnOncef(&s_blt_reject[verdict],
                       "video: VideoProcessBlt REJECT object=video process "
                       "device handle=%p field=NumSrcSurfaces value=%u "
                       "substreams=%u cap=%u reason=%s (the compositor "
                       "composites the main stream plus at most %u "
                       "substreams; the declared MaxSubStreams is not the "
                       "limit) -> E_INVALIDARG\n",
                       data->hVideoProcess, data->NumSrcSurfaces,
                       substream_count, VP_CAP_SUBSTREAMS,
                       VpBltVerdictName(verdict), VP_CAP_SUBSTREAMS);
         break;
      default:
         D3D9WarnOncef(&s_blt_reject[verdict],
                       "video: VideoProcessBlt REJECT object=video process "
                       "device handle=%p field=SrcResource value=%p reason=%s "
                       "(a video format surface is required) -> E_INVALIDARG\n",
                       data->hVideoProcess, sample ? sample->SrcResource : NULL,
                       VpBltVerdictName(verdict));
         break;
      }
      return E_INVALIDARG;
   }

   /* 输出：目标资源与子资源号在设目标时核对过，这里重取平面读数。 */
   D3D9Resource *dst = D3D9CastResource(vp->target);
   VpPlanes dst_planes;
   if (!VpPlanesOf(dst, vp->target_sub, &dst_planes)) {
      D3D9WarnOncef(&s_target_gone,
                    "video: VideoProcessBlt REJECT object=video process device "
                    "handle=%p field=hRenderTarget value=%p reason=no-resource "
                    "(the target surface is gone) -> E_INVALIDARG\n",
                    data->hVideoProcess, vp->target);
      return E_INVALIDARG;
   }

   const uint32_t src_dxgi = VpDxgiFormatOf(src_planes.format);
   const uint32_t out_dxgi = VpDxgiFormatOf(dst_planes.format);
   if (src_dxgi == 0 || out_dxgi == 0) {
      D3D9WarnOncef(&s_format,
                    "video: VideoProcessBlt REJECT object=video process device "
                    "handle=%p field=format source=%u target=%u reason=format "
                    "(the drawing layer has no format for it) -> E_INVALIDARG\n",
                    data->hVideoProcess, src_planes.format, dst_planes.format);
      return E_INVALIDARG;
   }

   /* 主流的样本格式：逐行与隔行都收，7 是子流、其余不在枚举里。 */
   const uint32_t sample_format = VpExtSampleFormat(sample->SampleFormat.Value);
   const unsigned sample_verdict = VpSampleVerdictOf(sample_format);
   if (sample_verdict != VP_SAMPLE_OK) {
      if (VideoLogOnce(&vp->logged, VP_LOG_SAMPLE)) {
         D3D9Warnf("video: VideoProcessBlt REJECT object=video process device "
                   "handle=%p field=SampleFormat.SampleFormat value=%u "
                   "reason=%s (the main stream is a progressive or an "
                   "interlaced frame) -> E_INVALIDARG\n",
                   data->hVideoProcess, sample_format,
                   VpSampleVerdictName(sample_verdict));
      }
      return E_INVALIDARG;
   }

   /* 场序与时刻：逐行设备不做去隔行；bob 设备与自适应设备按样本的时刻选一场
    * （自适应设备的场序交给 IEP2 的判定，退返回 bob 时用这里的场号）。 */
   const VpFieldPlan field =
      VpFieldOf(sample_format, vp->guid_index >= 1u, (int64_t)sample->Start,
                (int64_t)sample->End, (int64_t)data->TargetFrame);
   if (!field.valid) {
      if (VideoLogOnce(&vp->logged, VP_LOG_FIELD_PROGRESSIVE)) {
         D3D9Warnf("video: VideoProcessBlt REJECT object=video process device "
                   "handle=%p field=SampleFormat.SampleFormat value=%u "
                   "device=%s reason=%s (the progressive device does not "
                   "deinterlace) -> E_INVALIDARG\n",
                   data->hVideoProcess, sample_format,
                   vp->guid_index == 1u ? "bob" : "progressive",
                   VpFieldVerdictName(field.verdict));
      }
      return E_INVALIDARG;
   }
   /* 交错的帧按时刻选场：时长不大于 0 时取第一场，写一次未生效。 */
   if (field.no_duration && VideoLogOnce(&vp->logged, VP_LOG_FIELD_TIME)) {
      D3D9Warnf("video: VideoProcessBlt NOT-APPLIED object=video process device "
                "handle=%p field=Start/End value=%lld/%lld (the sample has no "
                "duration; the first field is taken)\n",
                data->hVideoProcess, (long long)sample->Start,
                (long long)sample->End);
   }
   /* 场序提示：RFF_TFF_PRESENT 为 0 时 RFF 与 TFF 无效；为 1 时重复第一场不做，
    * TFF 与样本格式的场序不一致时以样本格式为准。 */
   const uint32_t sample_data = VpSampleData(sample->SampleFlags.Value);
   const bool sample_data_present = VpSampleDataPresent(sample_data);
   if (field.interleaved && sample_data_present &&
       VpSampleDataRepeat(sample_data) &&
       VideoLogOnce(&vp->logged, VP_LOG_FIELD_REPEAT)) {
      D3D9Warnf("video: VideoProcessBlt NOT-APPLIED object=video process device "
                "handle=%p field=SampleFlags.SampleData value=0x%04X (the first "
                "field is not repeated; one output frame per field)\n",
                data->hVideoProcess, sample_data);
   }
   if (field.interleaved && sample_data_present &&
       !VpSampleDataAgrees(sample_data, field.frame_format) &&
       VideoLogOnce(&vp->logged, VP_LOG_FIELD_TFF)) {
      D3D9Warnf("video: VideoProcessBlt NOT-APPLIED object=video process device "
                "handle=%p field=SampleFlags.SampleData value=0x%04X "
                "sample-format=%u (TFF disagrees with the field order; the "
                "sample format is used)\n",
                data->hVideoProcess, sample_data, sample_format);
   }

   /* 源与目标的扩展格式：矩阵与标称范围换成 11.1 版颜色空间字。 */
   const VpExtColorSpace in_cs =
      VpExtColorSpaceOf(sample->SampleFormat.Value);
   if (!in_cs.valid) {
      if (VideoLogOnce(&vp->logged, VP_LOG_IN_FORMAT)) {
         D3D9Warnf("video: VideoProcessBlt REJECT object=video process device "
                   "handle=%p field=SampleFormat value=0x%08X reason=%s "
                   "(matrix=%u range=%u) -> E_INVALIDARG\n",
                   data->hVideoProcess, sample->SampleFormat.Value,
                   VpExtVerdictName(in_cs.verdict),
                   VpExtTransferMatrix(sample->SampleFormat.Value),
                   VpExtNominalRange(sample->SampleFormat.Value));
      }
      return E_INVALIDARG;
   }
   const VpExtColorSpace out_cs = VpExtColorSpaceOf(data->DestFormat.Value);
   if (!out_cs.valid) {
      if (VideoLogOnce(&vp->logged, VP_LOG_OUT_FORMAT)) {
         D3D9Warnf("video: VideoProcessBlt REJECT object=video process device "
                   "handle=%p field=DestFormat value=0x%08X reason=%s "
                   "(matrix=%u range=%u) -> E_INVALIDARG\n",
                   data->hVideoProcess, data->DestFormat.Value,
                   VpExtVerdictName(out_cs.verdict),
                   VpExtTransferMatrix(data->DestFormat.Value),
                   VpExtNominalRange(data->DestFormat.Value));
      }
      return E_INVALIDARG;
   }

   /* 绘制层的输出状态：目标矩形、背景色、alpha 填充与颜色空间，一律取本次的
    * 字段（D3D9VideoState.h 的 VpOutputStateOf）。 */
   d3d10umd_vidvp::OutputState output;
   d3d10umd_vidvp::InitOutputState(&output);
   VpBltOutputFields out_fields;
   out_fields.colorSpace = out_cs.color_space11;
   out_fields.targetRect = VpRectOfRect(data->TargetRect);
   out_fields.backgroundY = data->BackgroundColor.Y;
   out_fields.backgroundCb = data->BackgroundColor.Cb;
   out_fields.backgroundCr = data->BackgroundColor.Cr;
   out_fields.alpha = data->Alpha.ll;
   if (VpOutputStateOf(out_fields, &output) &&
       VideoLogOnce(&vp->logged, VP_LOG_ALPHA)) {
      D3D9Warnf("video: VideoProcessBlt NOT-APPLIED object=video process "
                "device handle=%p field=Alpha value=%d clamped=%f (the "
                "alpha is clamped to [0, 1])\n",
                data->hVideoProcess, data->Alpha.ll,
                (double)output.background_color.a);
   }

   /* 输出目标矩形：未启用时写整幅输出，启用时裁到表面内；空或整块在外时不
    * 写。与 D3D11 一侧同一处置。 */
   const d3d10umd_vidvp::RectResult target =
      d3d10umd_vidvp::TargetRect(output.target_rect_enable,
                                 output.target_rect, dst_planes.width,
                                 dst_planes.height);
   if (!target.draw || d3d10umd_vidvp::RectEmpty(target.rect))
      return S_OK;

   /* 两个绘制入口共用的步骤（屏的能力、逐层准备、合成器）写日志用的读数。 */
   VpDrawLog draw_log;
   draw_log.entry = "VideoProcessBlt";
   draw_log.object = "video process device";
   draw_log.rect_field = "SourceRect/DestRect";
   draw_log.handle = data->hVideoProcess;
   draw_log.logged = &vp->logged;
   draw_log.bit_view = VP_LOG_SOURCE_VIEW;
   draw_log.bit_size = VP_LOG_SOURCE_SIZE;
   draw_log.bit_geometry = VP_LOG_GEOMETRY;
   draw_log.bit_deint = VP_LOG_FIELD_DEINTERLACE;
   draw_log.bit_deint_refs = VP_LOG_DEINT_REFS;
   draw_log.bit_deint_hw = VP_LOG_DEINT_HW;
   draw_log.bit_deint_format = VP_LOG_DEINT_FORMAT;
   draw_log.bit_deint_size = VP_LOG_DEINT_SIZE;

   if (!VideoCoreVpScreenOk(device->screen, &vp->counters))
      return E_FAIL;

   /* ProcAmp 只作用于主流：四项换成滤镜的整数取值，中性取值不启用。子流的
    * 滤镜取中性值（InitStreamState 的缺省）。 */
   d3d10umd_vidvp::FilterState main_filters[d3d10umd_vidvp::kFilterIndexCount];
   {
      d3d10umd_vidvp::StreamState neutral;
      d3d10umd_vidvp::InitStreamState(&neutral);
      memcpy(main_filters, neutral.filters, sizeof main_filters);
   }
   ProcAmpFixed procamp_fixed;
   procamp_fixed.brightness = data->ProcAmpValues.Brightness.ll;
   procamp_fixed.contrast = data->ProcAmpValues.Contrast.ll;
   procamp_fixed.hue = data->ProcAmpValues.Hue.ll;
   procamp_fixed.saturation = data->ProcAmpValues.Saturation.ll;
   const VpProcAmp procamp = VpProcAmpOf(procamp_fixed);
   if (procamp.clamped && VideoLogOnce(&vp->logged, VP_LOG_PROCAMP)) {
      D3D9Warnf("video: VideoProcessBlt NOT-APPLIED object=video process "
                "device handle=%p field=ProcAmpValues value=%d,%d,%d,%d "
                "levels=%d,%d,%d,%d (the values are clamped to the reported "
                "ranges)\n",
                data->hVideoProcess, procamp_fixed.brightness,
                procamp_fixed.contrast, procamp_fixed.hue,
                procamp_fixed.saturation, procamp.brightness, procamp.contrast,
                procamp.hue, procamp.saturation);
   }
   /* 中性取值不启用滤镜：YUV 输入画到 YUV 输出时绘制层不并入滤镜，启用中性
    * 值会多写一行"未生效"。 */
   if (procamp.brightness != 0)
      main_filters[d3d10umd_vidvp::kFilterIndexBrightness] =
         { true, procamp.brightness };
   if (procamp.contrast != 100)
      main_filters[d3d10umd_vidvp::kFilterIndexContrast] =
         { true, procamp.contrast };
   if (procamp.hue != 0)
      main_filters[d3d10umd_vidvp::kFilterIndexHue] = { true, procamp.hue };
   if (procamp.saturation != 100)
      main_filters[d3d10umd_vidvp::kFilterIndexSaturation] =
         { true, procamp.saturation };

   /* 降噪与细节增强不报能力，取值照收、不参与绘制，每个对象写一次。 */
   if ((data->NoiseFilterLuma.Level.ll != 0 ||
        data->NoiseFilterChroma.Level.ll != 0 ||
        data->DetailFilterLuma.Level.ll != 0 ||
        data->DetailFilterChroma.Level.ll != 0) &&
       VideoLogOnce(&vp->logged, VP_LOG_FILTER)) {
      D3D9Warnf("video: VideoProcessBlt NOT-APPLIED object=video process device "
                "handle=%p field=NoiseFilter/DetailFilter value=%d,%d,%d,%d "
                "(the noise and detail filters are not reported)\n",
                data->hVideoProcess, data->NoiseFilterLuma.Level.ll,
                data->NoiseFilterChroma.Level.ll,
                data->DetailFilterLuma.Level.ll,
                data->DetailFilterChroma.Level.ll);
   }

   const bool out_yuv = d3d10umd_vidvp::FormatIsYuv(out_dxgi);

   /* 视频处理硬件可能用到时才取单元 7 的上下文与映射用的上下文（开关允许、节点
    * 映射有 RGA3、本对象没有停用）：表面描述与映射由逐层准备与下面的输出一侧各
    * 取一次。三项读数（开关、节点、停用）交给执行层，由判定第 1 步统一写原因。 */
   bool hw_allowed = false, hw_node = false;
   const bool hw_ready =
      VpHwReady(device, vp->vp_hw_disabled, &hw_allowed, &hw_node);
   /* 自适应去隔行（IEP2）：设备 GUID 是第三个时按它填判定层的速率转换项；可用性
    * 取 D3D9VideoIep2Available（与能力答复同一份读数）。IEP2 的输入也要 32 位地址
    * 与参考帧的输入读数，所以映射用的上下文在 IEP2 可用时也要取。 */
   const bool deint_adaptive = vp->guid_index == 2u;
   const D3D9VideoCaps *caps = D3D9VideoCapsAcquire(device->hRTAdapter, false, 0u, 0u);
   const bool iep2_ok = D3D9VideoIep2Available(caps);
   const bool want_hw = hw_ready || iep2_ok;
   struct VideoNodeCtx *iep2_ctx = NULL;
   struct VideoCoreDeintDev *deint_dev =
      deint_adaptive ? D3D9VideoDeintState(device) : NULL;
   struct VideoNodeCtx *vp_ctx = NULL, *map_ctx = NULL;
   unsigned map_node = 0;
   if (hw_ready)
      vp_ctx = D3D9VideoVpHwCtx(device, d3d10umd_vidcaps::VIDEO_UNIT_RGA3);
   if (want_hw)
      map_ctx = D3D9VideoVpHwMapCtx(device, &map_node);

   /* 逐层：主流在上面核过，子流在这里核资源、格式、子资源号与样本格式。每层
    * 按自己的格式与矩形建采样视图、算几何、颜色矩阵与平面 alpha，按样本次序
    * 叠放（主流在最下）。 */
   struct pipe_context *pipe = device->pipe;
   VideoCoreVpInput inputs[8];
   VideoCoreVpLayer layers[8];
   d3d10umd_vidvp::StreamState stream_states[8];
   /* 交 IEP2 的流按逐行交给逐层准备用的状态拷贝（按层号一项）：准备出来的层存的是
    * 状态指针，层活到本次绘制结束（RGA3 的判定还要读它），所以拷贝必须与
    * stream_states 一样声明在循环外，不能是循环体内的局部。 */
   d3d10umd_vidvp::StreamState deint_states[8];
   for (unsigned i = 0; i < 8; ++i) {
      d3d10umd_vidvp::InitStreamState(&stream_states[i]);
      d3d10umd_vidvp::InitStreamState(&deint_states[i]);
   }
   uint32_t enabled = 0;

   for (uint32_t i = 0; i < data->NumSrcSurfaces; ++i) {
      const DXVADDI_VIDEOSAMPLE *s = &data->pSrcSurfaces[i];
      const bool main = i == main_index;
      D3D9Resource *res =
         s->SrcResource ? D3D9CastResource(s->SrcResource) : NULL;
      VpPlanes planes;

      /* 自适应设备的样本数组里，当前帧之外的其它主流样本是参考帧：它们不作图层
       * （参考帧只进 IEP2 的三帧）。 */
      if (adaptive && i < main_count && !main)
         continue;

      if (!main) {
         VpSubStreamCheck sc;
         sc.resource = res != NULL;
         sc.format_ok = res != NULL &&
            VpSubStreamFormatAccepted((uint32_t)res->format);
         sc.sub_ok = res != NULL &&
            s->SrcSubResourceIndex < VpOutputLayers(res);
         sc.sample_ok =
            VpSubStreamSampleOk(VpExtSampleFormat(s->SampleFormat.Value));
         const unsigned sv = VpSubStreamVerdictOf(sc);
         if (sv != VP_SUBSTREAM_OK) {
            switch (sv) {
            case VP_SUBSTREAM_NO_RESOURCE:
               if (VideoLogOnce(&vp->logged, VP_LOG_SUBSTREAM_NO_RESOURCE)) {
                  D3D9Warnf("video: VideoProcessBlt REJECT object=video process "
                            "device handle=%p stream=%u field=SrcResource "
                            "value=%p reason=%s (the substream surface is gone) "
                            "-> E_INVALIDARG\n",
                            data->hVideoProcess, i, s->SrcResource,
                            VpSubStreamVerdictName(sv));
               }
               break;
            case VP_SUBSTREAM_BAD_FORMAT:
               if (VideoLogOnce(&vp->logged, VP_LOG_SUBSTREAM_FORMAT)) {
                  D3D9Warnf("video: VideoProcessBlt REJECT object=video process "
                            "device handle=%p stream=%u field=format value=%u "
                            "reason=%s (a substream is a video format or an RGB "
                            "surface) -> E_INVALIDARG\n",
                            data->hVideoProcess, i, (uint32_t)res->format,
                            VpSubStreamVerdictName(sv));
               }
               break;
            case VP_SUBSTREAM_BAD_SUB:
               if (VideoLogOnce(&vp->logged, VP_LOG_SUBSTREAM_SUB)) {
                  D3D9Warnf("video: VideoProcessBlt REJECT object=video process "
                            "device handle=%p stream=%u "
                            "field=SrcSubResourceIndex value=%u layers=%u "
                            "reason=%s -> E_INVALIDARG\n",
                            data->hVideoProcess, i, s->SrcSubResourceIndex,
                            VpOutputLayers(res), VpSubStreamVerdictName(sv));
               }
               break;
            default:
               if (VideoLogOnce(&vp->logged, VP_LOG_SUBSTREAM_SAMPLE)) {
                  D3D9Warnf("video: VideoProcessBlt REJECT object=video process "
                            "device handle=%p stream=%u "
                            "field=SampleFormat.SampleFormat value=%u "
                            "reason=%s (a substream has sample format 7) "
                            "-> E_INVALIDARG\n",
                            data->hVideoProcess, i,
                            VpExtSampleFormat(s->SampleFormat.Value),
                            VpSubStreamVerdictName(sv));
               }
               break;
            }
            return E_INVALIDARG;
         }
      }

      if (!VpPlanesOf(res, s->SrcSubResourceIndex, &planes)) {
         if (VideoLogOnce(&vp->logged, VP_LOG_SUBSTREAM_SURFACE)) {
            D3D9Warnf("video: VideoProcessBlt REJECT object=video process "
                      "device handle=%p stream=%u field=SrcResource value=%p "
                      "sub-resource=%u reason=no-resource (the surface is gone) "
                      "-> E_INVALIDARG\n",
                      data->hVideoProcess, i, s->SrcResource,
                      s->SrcSubResourceIndex);
         }
         return E_INVALIDARG;
      }

      const uint32_t in_dxgi = VpDxgiFormatOf(planes.format);
      if (in_dxgi == 0) {
         if (main) {
            D3D9WarnOncef(&s_format,
                          "video: VideoProcessBlt REJECT object=video process "
                          "device handle=%p field=format source=%u target=%u "
                          "reason=format (the drawing layer has no format for "
                          "it) -> E_INVALIDARG\n",
                          data->hVideoProcess, planes.format,
                          dst_planes.format);
         } else if (VideoLogOnce(&vp->logged, VP_LOG_SUBSTREAM_DRAW_FORMAT)) {
            D3D9Warnf("video: VideoProcessBlt REJECT object=video process "
                      "device handle=%p stream=%u field=format value=%u "
                      "reason=format (the drawing layer has no format for it) "
                      "-> E_INVALIDARG\n",
                      data->hVideoProcess, i, planes.format);
         }
         return E_INVALIDARG;
      }

      /* 这一路的颜色空间：主流的扩展格式在上面核过，子流的在这里核。RGB 子流
       * 按 RGB 范围换算（矩阵位不参与）。 */
      VpExtColorSpace cs = in_cs;
      if (!main) {
         cs = VpExtColorSpaceOf(s->SampleFormat.Value,
                                !d3d10umd_vidvp::FormatIsYuv(in_dxgi));
         if (!cs.valid) {
            if (VideoLogOnce(&vp->logged, VP_LOG_IN_FORMAT)) {
               D3D9Warnf("video: VideoProcessBlt REJECT object=video process "
                         "device handle=%p stream=%u field=SampleFormat "
                         "value=0x%08X reason=%s (matrix=%u range=%u) "
                         "-> E_INVALIDARG\n",
                         data->hVideoProcess, i, s->SampleFormat.Value,
                         VpExtVerdictName(cs.verdict),
                         VpExtTransferMatrix(s->SampleFormat.Value),
                         VpExtNominalRange(s->SampleFormat.Value));
            }
            return E_INVALIDARG;
         }
      }

      /* 这一路的流状态按层号存（参考帧不占层，样本号与层号因此可能不同）：源矩形、
       * 目标矩形与平面 alpha 一律取本次的字段（D3D9VideoState.h 的
       * VpSampleStreamStateOf）。 */
      d3d10umd_vidvp::StreamState &ss = stream_states[enabled];
      if (VpSampleStreamStateOf(
             main ? field.frame_format
                  : (uint32_t)d3d10umd_vidvp::kFrameFormatProgressive,
             cs.color_space11, VpRectOfRect(s->SrcRect),
             VpRectOfRect(s->DstRect), s->PlanarAlpha.ll, &ss) &&
          VideoLogOnce(&vp->logged, VP_LOG_ALPHA)) {
         D3D9Warnf("video: VideoProcessBlt NOT-APPLIED object=video process "
                   "device handle=%p stream=%u sample-index=%u field=PlanarAlpha "
                   "value=%d clamped=%f (the alpha is clamped to [0, 1])\n",
                   data->hVideoProcess, enabled, i, s->PlanarAlpha.ll,
                   (double)ss.alpha);
      }
      if (main)
         memcpy(ss.filters, main_filters, sizeof ss.filters);

      /* 主流的像素总是不透明，子流的像素 alpha 参与混合 [网页:
       * https://learn.microsoft.com/en-us/windows/win32/medfound/
       * dxva-video-processing]。子流的像素 alpha 与 PlanarAlpha 相乘，按 D3D11 与
       * DXVA-HD 的公式取 （DXVA2 的页面没有写两者的组合方式）[推断]。 */

      /* 自适应去隔行：按 TargetFrame 选出的三帧交执行层。判定在公共层的
       * ResolveDeinterlaceHw（逐行不处理；参考帧不够、IEP2 不可用、输入不是 NV12、
       * 尺寸超出上界时退返回 bob，每个对象每个原因写一行）。不用 IEP2 的流（逐行
       * 样本、退回）保持起点的绘制，只是多写一行原因。 */
      uint32_t layer_index = main ? field.output_index : 0u;
      const d3d10umd_vidvp::StreamState *layer_ss = &ss;
      const VideoCoreVpInput *replace = NULL;
      VideoCoreVpInput cur_in;
      VideoCoreVpInput iep2_in;

      if (main && deint_adaptive) {
         /* 主流的输入先建成与逐层准备同一份读数：IEP2 要它的 32 位地址，退返回 bob
          * 时也直接用这一份（不再按表面重取一次）。建成后本次绘制都用它，DONE 时
          * 换成执行层填的输出帧。 */
         const bool cur_built =
            VpDeintInputOf(device, res, planes, in_dxgi, map_node, map_ctx,
                           want_hw, &cur_in);
         d3d10umd_vidvp::DeinterlaceHwRequest dreq;
         memset(&dreq, 0, sizeof dreq);
         dreq.kind = (uint32_t)d3d10umd_vidvp::kRateKindAdaptive;
         dreq.frame_format = field.frame_format;
         dreq.output_index = field.output_index;
         dreq.past_frames = pick.past >= 0 ? 1u : 0u;
         dreq.future_frames = pick.future >= 0 ? 1u : 0u;
         dreq.input_format = in_dxgi;
         dreq.width = planes.width;
         dreq.height = planes.height;
         dreq.hw_available = iep2_ok;
         const d3d10umd_vidvp::DeinterlaceHwPlan dplan =
            d3d10umd_vidvp::ResolveDeinterlaceHw(dreq);

         if (cur_built)
            replace = &cur_in;
         if (cur_built && dplan.use_iep2) {
            /* 过去帧取当前帧前一个主流样本、将来帧取后一个：两张表面的读数按主
             * 流同一做法建。任一帧读不出来时按参考帧不够退返回 bob。 */
            const DXVADDI_VIDEOSAMPLE *past_s = pick.past >= 0
               ? &data->pSrcSurfaces[pick.past] : NULL;
            const DXVADDI_VIDEOSAMPLE *future_s = pick.future >= 0
               ? &data->pSrcSurfaces[pick.future] : NULL;
            D3D9Resource *past_res = past_s && past_s->SrcResource
               ? D3D9CastResource(past_s->SrcResource) : NULL;
            D3D9Resource *future_res = future_s && future_s->SrcResource
               ? D3D9CastResource(future_s->SrcResource) : NULL;
            VpPlanes past_planes, future_planes;
            VideoCoreVpInput past_in, future_in;
            const bool past_ok = past_res != NULL &&
               VpPlanesOf(past_res, past_s->SrcSubResourceIndex, &past_planes) &&
               VpDeintInputOf(device, past_res, past_planes,
                              VpDxgiFormatOf(past_planes.format), map_node,
                              map_ctx, want_hw, &past_in);
            const bool future_ok = future_res != NULL &&
               VpPlanesOf(future_res, future_s->SrcSubResourceIndex,
                          &future_planes) &&
               VpDeintInputOf(device, future_res, future_planes,
                              VpDxgiFormatOf(future_planes.format), map_node,
                              map_ctx, want_hw, &future_in);

            if (!past_ok || !future_ok) {
               VpLogDeintFallback(draw_log, enabled, i, dreq,
                                  d3d10umd_vidvp::kFallbackRefsMissing);
            } else {
               bool progressive = false;
               const enum VideoCoreDeintResult dr = VpDeintRun(
                  device, &draw_log, enabled, &vp->deint_sessions[0], deint_dev,
                  &iep2_ctx, &dplan, &cur_in, &past_in, &future_in,
                  field.output_index, &iep2_in, &progressive);
               if (dr == VIDEO_DEINT_LOST)
                  return E_FAIL;
               if (dr == VIDEO_DEINT_DONE && progressive) {
                  /* IEP2 的输出已经是逐行帧：这一路的状态按逐行交给逐层准备，
                   * 输出帧号取 0、参考帧 0（否则逐层准备会把输出再按场取一遍）。 */
                  deint_states[enabled] = ss;
                  deint_states[enabled].frame_format =
                     (uint32_t)d3d10umd_vidvp::kFrameFormatProgressive;
                  layer_ss = &deint_states[enabled];
                  layer_index = 0u;
                  replace = &iep2_in;
               }
            }
         } else if (!dplan.use_iep2 &&
                    dplan.fallback != d3d10umd_vidvp::kFallbackNone) {
            VpLogDeintFallback(draw_log, enabled, i, dreq, dplan.fallback);
         }
      }

      const VpLayerResult lr = VpPrepareLayer(
         device, draw_log, enabled, i, res, planes, in_dxgi, out_dxgi,
         dst_planes, layer_index, 0u, 0u, main, output, *layer_ss,
         &vp->counters, want_hw, map_node, map_ctx, &inputs[enabled],
         &layers[enabled], replace);
      if (lr == VP_LAYER_SKIP)
         continue;
      if (lr != VP_LAYER_DRAW) {
         return lr == VP_LAYER_OUT_OF_MEMORY ? E_OUTOFMEMORY : E_INVALIDARG;
      }
      enabled++;
   }

   /* alpha 填充：DXVA2 没有填充模式，按上面填的"取背景 alpha"或 OPAQUE。 */
   const d3d10umd_vidvp::AlphaPlan alpha_plan =
      d3d10umd_vidvp::ResolveAlphaFill(output, stream_states);
   if (!alpha_plan.valid) {
      D3D9WarnOncef(&s_alpha_fill,
                    "video: VideoProcessBlt REJECT object=output "
                    "field=AlphaFillMode value=%u status=%u reason=alpha-fill "
                    "-> E_INVALIDARG\n",
                    output.alpha_fill_mode, alpha_plan.status);
      return E_INVALIDARG;
   }

   if (d3d10umd_vidvp::AlphaFillNotApplied(alpha_plan, !out_yuv) &&
       VideoLogOnce(&vp->logged, VP_LOG_ALPHA_OUT)) {
      D3D9Warnf("video: VideoProcessBlt NOT-APPLIED object=video process device "
                "handle=%p field=AlphaFillMode value=%u alpha=%f (an NV12 output "
                "has no alpha channel)\n", data->hVideoProcess,
                output.alpha_fill_mode, (double)alpha_plan.alpha);
   }

   /* 输出表面的渲染目标面：RGB 输出一个平面，NV12 输出两个。 */
   struct pipe_surface out_surfaces[2];
   memset(out_surfaces, 0, sizeof out_surfaces);
   const unsigned out_planes = dst_planes.plane_count;
   for (unsigned p = 0; p < out_planes && p < 2; ++p)
      VpInitSurface(&out_surfaces[p], dst_planes.plane[p], dst_planes.layer);

   VideoCoreVpBltDesc desc;
   memset(&desc, 0, sizeof desc);
   desc.output = &output;
   desc.alpha_fill = &alpha_plan;
   desc.background = d3d10umd_vidvp::ResolveBackgroundColor(output);
   desc.out_format = out_dxgi;
   desc.out_width = dst_planes.width;
   desc.out_height = dst_planes.height;
   desc.out_surfaces = out_surfaces;
   desc.target = target.rect;
   desc.layers = layers;
   desc.layer_count = enabled;

   /* 输出表面的视频处理硬件读数：RGB 输出要转线性（make_linear 为真），视频格式
    * 表面映射整份分配，记在同一份 desc 里。只在可能交 RGA3 时取。 */
   if (hw_ready)
      VpHwSurfaceOf(device, dst, dst_planes, true, map_node, map_ctx,
                    &desc.out_hw);

   vp->blits++;

   /* 视频处理硬件：判定通过时交 RGA3，这一次不建合成器、不在 GPU 上画。三项读数
    * 总是交给执行层，开关关上、没有节点或已停用时它写一行原因并回"交 GPU"。设备
    * 丢失由执行层上报（与解码同一路），这里照起点的失败处理返回 E_FAIL。 */
   enum VideoCoreVpHwResult hw = VIDEO_VP_HW_USE_GPU;
   {
      VideoCoreLostSink lost;
      lost.report = D3D9VpHwLostReport;
      lost.ctx = device;
      VideoCoreVpHwBind bind;
      memset(&bind, 0, sizeof bind);
      bind.pipe = pipe;
      bind.ctx = vp_ctx;
      bind.dev = vp_ctx != NULL ? vp_ctx->dev : NULL;
      bind.disabled = &vp->vp_hw_disabled;
      bind.allowed = hw_allowed;
      bind.node = hw_node;
      bind.counters = &vp->counters;
      bind.lost = &lost;
      hw = VideoCoreVpHwBlt(&bind, &desc);
   }
   if (hw == VIDEO_VP_HW_HANDLED) {
      for (unsigned p = 0; p < out_planes && p < 2; ++p)
         VpReleaseSurface(&out_surfaces[p]);
      return S_OK;
   }
   if (hw == VIDEO_VP_HW_LOST) {
      for (unsigned p = 0; p < out_planes && p < 2; ++p)
         VpReleaseSurface(&out_surfaces[p]);
      return E_FAIL;
   }

   if (!VideoCoreVpEnsureCompositor(pipe, &vp->counters, &vp->compositor)) {
      for (unsigned p = 0; p < out_planes && p < 2; ++p)
         VpReleaseSurface(&out_surfaces[p]);
      return E_OUTOFMEMORY;
   }

   const enum VideoCoreVpBltResult result =
      VideoCoreVpBlt(pipe, vp->compositor, &desc);

   for (unsigned p = 0; p < out_planes && p < 2; ++p)
      VpReleaseSurface(&out_surfaces[p]);

   switch (result) {
   case VIDEO_VP_BLT_OK:
      return S_OK;
   case VIDEO_VP_BLT_INVALID:
      return E_INVALIDARG;
   default:
      return E_FAIL;
   }
}

/* ---------------------------------------------------------------- */
/* DXVA-HD：处理器、状态与绘制                                       */
/* ---------------------------------------------------------------- */

/* 本文件接七个 DXVA-HD 入口（CreateVideoProcessor、两个设状态、两个取私有状态、
 * VideoProcessBltHD、DestroyVideoProcessor）。入口只返回 S_OK、E_INVALIDARG 与
 * E_OUTOFMEMORY，因此不按
 * D3D9_STATE_GATE 回设备丢失码：设备丢失由 3D 入口上报，这里只按参数核对回
 * E_INVALIDARG。
 *
 * 运行时自己保存 blt 与流状态，取状态只走两个 Private 入口（应用层的
 * GetVideoProcessBltState 与 GetVideoProcessStreamState 折到这里 [网页:
 * dxva-hd-ddi-programming-considerations.md]）；驱动没有自定的私有状态，两个
 * Private 入口一律返回 E_INVALIDARG 并写 GUID。
 *
 * 状态按 D3D9VideoState.h 的 HdBltStateClassOf、HdStreamStateClassOf 归类，每个
 * 状态的字段由那里的 Hd*VerdictOf 核；本文件只写原因、存状态。FeatureCaps 不报
 * 的功能按原文在设状态时拒绝：启用的收缩与亮度键、有不透明以外项的调色板、不透明
 * 以外的 alpha 填充（报了 ALPHA_FILL 时四种都收）。原文没有要求拒绝的项（不报的
 * 三种滤镜、像素宽高比、非正常的输出速率）照收、不参与绘制，每个状态写一次
 * NOT-APPLIED。VideoProcessBltHD 把存下的 blt 状态与流状态按
 * 那里的 HdOutputStateOf、HdStreamStateOf 换成绘制层的处理状态，与 DXVA2 一侧
 * 同一份公共层绘制（VideoCore.h 的 VideoCoreVpBlt）。 */

/* 三个返回码与 SDK 的值对齐（本头的 HdHrValue 按数值写，不引 windows.h）。 */
static_assert(d3d10umd_d9vstate::HdHrValue(HD_HR_OK) == 0u,
              "dxvahd S_OK drift");
static_assert(d3d10umd_d9vstate::HdHrValue(HD_HR_INVALIDARG) ==
                 (uint32_t)E_INVALIDARG, "dxvahd E_INVALIDARG drift");
static_assert(d3d10umd_d9vstate::HdHrValue(HD_HR_OUTOFMEMORY) ==
                 (uint32_t)E_OUTOFMEMORY, "dxvahd E_OUTOFMEMORY drift");

/* 一个 DXVA-HD 处理器（D3D9Object 的 payload）。blt_set 与 stream_set 记哪些
 * 状态设过（按类别的位），绘制时没设过的取缺省值；blt 与 stream 的结构、缺省值
 * 与到绘制层处理状态的换算在 D3D9VideoState.h（HdBltState、HdStreamState、
 * HdOutputStateOf、HdStreamStateOf）。合成器在第一次交 GPU 画时建，拆本对象时放。 */
struct D3D9VideoHdProcessor
{
   D3D9Device *device;
   unsigned    guid_index;    /* 0 逐行，1 bob，2 自适应 */
   unsigned    blt_sets;      /* 设过几次 blt 状态（含被拒的） */
   unsigned    stream_sets;   /* 设过几次流状态（含被拒的） */
   uint32_t    blt_set;       /* 设过的 blt 状态位（按 HdBltStateClass） */
   uint32_t    stream_set[HD_MAX_STREAMS];  /* 每路设过的流状态位 */
   unsigned    blits;         /* 绘制次数（含失败的） */
   struct VideoCoreCompositor *compositor;  /* 第一次交 GPU 画时建 */
   struct VideoCoreVpCounters counters;     /* 本对象绘制的拒绝与绘制计数（公共层记） */
   uint32_t    logged;        /* 本对象的"原因只写第一次"位 */
   /* 本对象的 RGA3 路径已停用：一次提交失败（不是设备丢失）之后由执行层置位。 */
   bool        vp_hw_disabled;
   HdBltState  blt;
   HdStreamState stream[HD_MAX_STREAMS];
   /* 本处理器各路的 IEP2 会话（按流号）。自适应处理器把每路的当前帧与过去、将来
    * 帧交 IEP2；会话的四块缓冲与两帧输出随本对象拆
    * （D3D9DestroyVideoProcessor）。 */
   struct VideoCoreDeintSession *deint_sessions[HD_MAX_STREAMS];
};

/* D3D9Object 的 payload 起点（与 D3D9VideoProcessDevice 同一放法与对齐核对）。 */
static D3D9VideoHdProcessor *
HdProcessorCast(D3D9Object *object)
{
   static_assert(offsetof(D3D9Object, data) % alignof(void *) == 0,
                 "dxvahd processor payload misaligned");
   return (D3D9VideoHdProcessor *)object->data;
}

/* 句柄是不是一个 DXVA-HD 处理器，是就回它的私有数据。句柄不是本类对象（含 DXVA2
 * 的视频处理设备）或属于另一台设备时返回 NULL。 */
static D3D9VideoHdProcessor *
HdProcessorOf(D3D9Device *device, HANDLE hVideoProcessor)
{
   D3D9Object *object = (D3D9Object *)hVideoProcessor;

   if (!object || object->kind != D3D9_OBJECT_DXVAHD_PROCESSOR)
      return NULL;
   D3D9VideoHdProcessor *p = HdProcessorCast(object);
   return p->device == device ? p : NULL;
}

/* 全局限频槽：每个状态类别的成功行、取值拒绝行与"未生效"行各一个（blt 的类别
 * 占前七个，流的类别接在后面），另有入口一级的几项。同一个状态同一个原因只写
 * 第一次，之后只计数。 */
enum { HD_STATE_SLOTS = HD_BLT_CLASS_COUNT + HD_STREAM_CLASS_COUNT };
static volatile LONG s_hd_state_ok[HD_STATE_SLOTS];
static volatile LONG s_hd_state_bad[HD_STATE_SLOTS];
static volatile LONG s_hd_state_na[HD_STATE_SLOTS];
static volatile LONG s_hd_no_device;
static volatile LONG s_hd_no_guid;
static volatile LONG s_hd_unknown_guid;
static volatile LONG s_hd_bad_size;
static volatile LONG s_hd_blt_private;
static volatile LONG s_hd_stream_private;
static volatile LONG s_hd_stream_number;
static volatile LONG s_hd_oom;

/* 状态类别在全局限频槽里的位置。 */
static unsigned
HdBltSlot(unsigned cls)
{
   return cls;
}

static unsigned
HdStreamSlot(unsigned cls)
{
   return (unsigned)HD_BLT_CLASS_COUNT + cls;
}

/* 日志行里 " stream=<n>" 一段；没有流号时为空串。 */
static void
HdStreamText(int stream, char *buf, size_t cap)
{
   if (stream >= 0)
      snprintf(buf, cap, " stream=%d", stream);
   else
      buf[0] = '\0';
}

/* 私有状态的拒绝行：驱动没有自定的私有状态，两个 Private 入口一律回
 * E_INVALIDARG。行里写 GUID（前三段与尾段前两字节，与能力表的拒绝行同一写法）、
 * DataSize 与 pData。pData 按 DXVAHDDDI_BLT_STATE_PRIVATE_DATA 读（DDI 头只写
 * pData 指向该状态的入参，未写结构的类型）[推断]。 */
static void
HdPrivateReject(volatile LONG *slot, const char *entry, HANDLE handle,
                int stream, const void *pData, uint32_t size)
{
   char where[32];
   char guid_text[40];

   HdStreamText(stream, where, sizeof where);
   if (!pData || size < sizeof(GUID)) {
      D3D9WarnOncef(slot,
                    "video: %s REJECT object=dxvahd processor handle=%p%s "
                    "field=pData value=%p size=%u reason=private (the driver "
                    "has no private state) -> E_INVALIDARG\n",
                    entry, handle, where, pData, size);
      return;
   }

   const DXVAHDDDI_BLT_STATE_PRIVATE_DATA *priv =
      (const DXVAHDDDI_BLT_STATE_PRIVATE_DATA *)pData;
   snprintf(guid_text, sizeof guid_text, "%08lx-%04x-%04x-%02x%02x",
            (unsigned long)priv->Guid.Data1, (unsigned)priv->Guid.Data2,
            (unsigned)priv->Guid.Data3, (unsigned)priv->Guid.Data4[0],
            (unsigned)priv->Guid.Data4[1]);
   D3D9WarnOncef(slot,
                 "video: %s REJECT object=dxvahd processor handle=%p%s "
                 "field=Guid value=%s size=%u reason=private (the driver has "
                 "no private state) -> E_INVALIDARG\n",
                 entry, handle, where, guid_text, size);
}

/* 一个状态的 DataSize 够不够该状态的结构。不够时写一行原因（全局限频），回假。
 * pData 为空也按 DataSize 不足处理：两者都是"这一项没有可读的入参"。 */
static bool
HdStateSizeOk(volatile LONG *slot, const char *entry, HANDLE handle, int stream,
              uint32_t state, const char *name, const void *pData,
              uint32_t size, size_t need)
{
   if (pData && size >= need)
      return true;

   char where[32];
   HdStreamText(stream, where, sizeof where);
   D3D9WarnOncef(slot,
                 "video: %s REJECT object=dxvahd processor handle=%p%s "
                 "state=%u (%s) field=DataSize value=%u need=%u pData=%p "
                 "reason=bad-size -> E_INVALIDARG\n",
                 entry, handle, where, state, name, size, (unsigned)need,
                 pData);
   return false;
}

/* 一个状态第一次被设时写一行（详细行，带状态值、类别名与第一项），供开发板取回
 * 调用次序与入参。同一状态只写第一次。 */
static void
HdBltStateTraceOnce(volatile LONG *slot, HANDLE handle, uint32_t state,
                    const char *name, uint32_t size, uint32_t value)
{
   if (InterlockedCompareExchange(slot, 1, 0) != 0)
      return;
   D3D9Tracef("video: SetVideoProcessBltState object=dxvahd processor "
              "handle=%p state=%u (%s) size=%u value=0x%08X\n",
              handle, state, name, size, value);
}

static void
HdStreamStateTraceOnce(volatile LONG *slot, HANDLE handle, uint32_t stream,
                       uint32_t state, const char *name, uint32_t size,
                       uint32_t value)
{
   if (InterlockedCompareExchange(slot, 1, 0) != 0)
      return;
   D3D9Tracef("video: SetVideoProcessStreamState object=dxvahd processor "
              "handle=%p stream=%u state=%u (%s) size=%u value=0x%08X\n",
              handle, stream, state, name, size, value);
}

/* 建 DXVA-HD 的处理器：核对处理器 GUID（两个设备 GUID 之一，与能力表报的
 * DXVAHD_GETVPCAPS 同一对），建对象。流状态按缺省值初始化（与 D3D11 视频处理器
 * 的 InitStreamState 同一组缺省：逐行、正常速率、矩形与 alpha 不启用、滤镜取
 * 范围的缺省值）。 */
HRESULT APIENTRY
D3D9CreateVideoProcessor(HANDLE hDevice,
                         D3DDDIARG_DXVAHD_CREATEVIDEOPROCESSOR *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "CreateVideoProcessor");

   if (!data->pVPGuid) {
      D3D9WarnOncef(&s_hd_no_guid,
                    "video: CreateVideoProcessor REJECT object=dxvahd "
                    "processor field=pVPGuid value=NULL reason=no-guid "
                    "-> E_INVALIDARG\n");
      return E_INVALIDARG;
   }

   const int guid_index = VpGuidIndex((const uint8_t *)data->pVPGuid);
   if (guid_index < 0) {
      D3D9WarnOncef(&s_hd_unknown_guid,
                    "video: CreateVideoProcessor REJECT object=dxvahd "
                    "processor field=pVPGuid value=0x%08lX reason=unknown-guid "
                    "(expected the progressive, bob, or adaptive processor guid) "
                    "-> E_INVALIDARG\n", (unsigned long)data->pVPGuid->Data1);
      return E_INVALIDARG;
   }

   D3D9Object *object = D3D9CreateObject(D3D9_OBJECT_DXVAHD_PROCESSOR,
                                         sizeof(D3D9VideoHdProcessor), NULL);
   if (!object) {
      D3D9WarnOncef(&s_hd_oom,
                    "video: CreateVideoProcessor out of memory (object=dxvahd "
                    "processor field=size value=%u) -> E_OUTOFMEMORY\n",
                    (unsigned)sizeof(D3D9VideoHdProcessor));
      return E_OUTOFMEMORY;
   }

   D3D9VideoHdProcessor *p = HdProcessorCast(object);

   p->device = device;
   p->guid_index = (unsigned)guid_index;
   p->blt_sets = 0;
   p->stream_sets = 0;
   p->blt_set = 0;
   memset(p->stream_set, 0, sizeof p->stream_set);
   p->blits = 0;
   p->compositor = NULL;
   memset(&p->counters, 0, sizeof p->counters);
   p->logged = 0;
   HdInitBltState(&p->blt);
   for (unsigned i = 0; i < HD_MAX_STREAMS; ++i) {
      HdInitStreamState(&p->stream[i]);
      p->deint_sessions[i] = NULL;
   }

   D3D9Tracef("video: CreateVideoProcessor ok object=dxvahd processor "
              "handle=%p device=%s streams=%u\n", object,
              guid_index == 1 ? "bob"
                              : (guid_index == 2 ? "adaptive" : "progressive"),
              (unsigned)HD_MAX_STREAMS);
   data->hVideoProcessor = object;
   return S_OK;
}

/* 拆 DXVA-HD 的处理器：先放合成器（它的对象都在设备的 pipe 上建），再放对象。
 * 运行时保证处理器先于 D3D9 设备销毁，因此这里不等视频栅栏。句柄不是本设备的
 * DXVA-HD 处理器时写一次原因、不放。 */
HRESULT APIENTRY
D3D9DestroyVideoProcessor(HANDLE hDevice, HANDLE hVideoProcessor)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   D3D9Tracef("video: DestroyVideoProcessor handle=%p\n", hVideoProcessor);
   if (!device)
      return S_OK;

   D3D9PipeLockGuard pipe_lock(device, "DestroyVideoProcessor");
   D3D9VideoHdProcessor *p = HdProcessorOf(device, hVideoProcessor);
   if (!p) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged,
                    "video: DestroyVideoProcessor ignored object=dxvahd "
                    "processor field=hVideoProcessor value=%p kind=%d "
                    "reason=no-device -> S_OK\n",
                    hVideoProcessor,
                    hVideoProcessor ? (int)((D3D9Object *)hVideoProcessor)->kind
                                    : -1);
      return S_OK;
   }
   if (p->compositor && device->pipe)
      VideoCoreVpDestroyCompositor(device->pipe, &p->compositor);
   /* 本处理器各路的 IEP2 会话：按流号逐个拆（先 CPU 等最后一个作业与最后一个读
    * 两帧输出的作业，再解映射与释放）。运行时保证处理器先于 D3D9 设备销毁，pipe
    * 在这里仍然有效。 */
   if (device->pipe) {
      VideoCoreLostSink lost;
      lost.report = D3D9VpHwLostReport;
      lost.ctx = device;
      for (unsigned i = 0; i < HD_MAX_STREAMS; ++i)
         VideoCoreDeintSessionDestroy(device->pipe, &lost, NULL,
                                      &p->deint_sessions[i]);
   }
   D3D9Tracef("video: DestroyVideoProcessor object=dxvahd processor "
              "handle=%p blt-sets=%u stream-sets=%u blits=%u\n",
              hVideoProcessor, p->blt_sets, p->stream_sets, p->blits);
   free(hVideoProcessor);
   return S_OK;
}

/* 设一个 blt 状态：按状态值归类，核 DataSize 与字段，通过后存进处理器对象。
 * 拒绝写对象、状态、字段与取值，同一状态同一原因只写第一次。 */
HRESULT APIENTRY
D3D9SetVideoProcessBltState(
   HANDLE hDevice, const D3DDDIARG_DXVAHD_SETVIDEOPROCESSBLTSTATE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "SetVideoProcessBltState");
   D3D9VideoHdProcessor *p = HdProcessorOf(device, data->hVideoProcessor);
   if (!p) {
      D3D9WarnOncef(&s_hd_no_device,
                    "video: SetVideoProcessBltState REJECT object=dxvahd "
                    "processor handle=%p field=hVideoProcessor value=%p "
                    "reason=no-device -> E_INVALIDARG\n",
                    data->hVideoProcessor, data->hVideoProcessor);
      return E_INVALIDARG;
   }

   const unsigned cls = HdBltStateClassOf((uint32_t)data->State);
   const uint32_t value = data->pData && data->DataSize >= 4u
      ? *(const uint32_t *)data->pData : 0u;

   if (cls == HD_BLT_PRIVATE) {
      HdPrivateReject(&s_hd_blt_private, "SetVideoProcessBltState",
                      data->hVideoProcessor, -1, data->pData, data->DataSize);
      return E_INVALIDARG;
   }
   if (cls == HD_BLT_UNKNOWN) {
      D3D9WarnOncef(&s_hd_state_bad[HdBltSlot(cls)],
                    "video: SetVideoProcessBltState REJECT object=dxvahd "
                    "processor handle=%p field=State value=%u reason=state "
                    "(not a DXVAHDDDI_BLT_STATE value) -> E_INVALIDARG\n",
                    data->hVideoProcessor, (unsigned)data->State);
      return E_INVALIDARG;
   }

   p->blt_sets++;
   const char *name = HdBltStateName(cls);
   unsigned verdict = HD_STATE_OK;

   switch (cls) {
   case HD_BLT_TARGET_RECT: {
      const DXVAHDDDI_BLT_STATE_TARGET_RECT_DATA *st =
         (const DXVAHDDDI_BLT_STATE_TARGET_RECT_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessBltState",
                         data->hVideoProcessor, -1, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      verdict = HdRectVerdictOf(st->Enable != FALSE, st->TargetRect.left,
                                st->TargetRect.top, st->TargetRect.right,
                                st->TargetRect.bottom);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdBltSlot(cls)],
                       "video: SetVideoProcessBltState REJECT object=dxvahd "
                       "processor handle=%p state=%u (%s) field=TargetRect "
                       "value=%ld,%ld,%ld,%ld enable=%u reason=%s "
                       "-> E_INVALIDARG\n",
                       data->hVideoProcessor, (unsigned)data->State, name,
                       (long)st->TargetRect.left, (long)st->TargetRect.top,
                       (long)st->TargetRect.right, (long)st->TargetRect.bottom,
                       (unsigned)(st->Enable != FALSE),
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      p->blt.target_rect_enable = st->Enable != FALSE;
      p->blt.target_rect = VpRectOfRect(st->TargetRect);
      break;
   }
   case HD_BLT_BACKGROUND_COLOR: {
      const DXVAHDDDI_BLT_STATE_BACKGROUND_COLOR_DATA *st =
         (const DXVAHDDDI_BLT_STATE_BACKGROUND_COLOR_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessBltState",
                         data->hVideoProcessor, -1, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      const bool ycbcr = st->YCbCr != FALSE;
      const float c0 = ycbcr ? st->BackgroundColor.YCbCr.Y
                             : st->BackgroundColor.RGB.R;
      const float c1 = ycbcr ? st->BackgroundColor.YCbCr.Cb
                             : st->BackgroundColor.RGB.G;
      const float c2 = ycbcr ? st->BackgroundColor.YCbCr.Cr
                             : st->BackgroundColor.RGB.B;
      const float a = ycbcr ? st->BackgroundColor.YCbCr.A
                            : st->BackgroundColor.RGB.A;
      verdict = HdBackgroundColorVerdictOf(c0, c1, c2, a);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdBltSlot(cls)],
                       "video: SetVideoProcessBltState REJECT object=dxvahd "
                       "processor handle=%p state=%u (%s) "
                       "field=BackgroundColor value=%f,%f,%f,%f ycbcr=%u "
                       "reason=%s -> E_INVALIDARG\n",
                       data->hVideoProcessor, (unsigned)data->State, name,
                       (double)c0, (double)c1, (double)c2, (double)a,
                       (unsigned)ycbcr, HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      p->blt.background_ycbcr = ycbcr;
      p->blt.background[0] = c0;
      p->blt.background[1] = c1;
      p->blt.background[2] = c2;
      p->blt.background[3] = a;
      break;
   }
   case HD_BLT_OUTPUT_COLOR_SPACE: {
      const DXVAHDDDI_BLT_STATE_OUTPUT_COLOR_SPACE_DATA *st =
         (const DXVAHDDDI_BLT_STATE_OUTPUT_COLOR_SPACE_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessBltState",
                         data->hVideoProcessor, -1, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      verdict = HdColorSpaceVerdictOf(st->Value);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdBltSlot(cls)],
                       "video: SetVideoProcessBltState REJECT object=dxvahd "
                       "processor handle=%p state=%u (%s) "
                       "field=OutputColorSpace value=0x%08X reason=%s "
                       "(xvYCC is not reported, Nominal_Range 3 is reserved, "
                       "the reserved bits must be zero) -> E_INVALIDARG\n",
                       data->hVideoProcessor, (unsigned)data->State, name,
                       st->Value, HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      p->blt.output_color_space = st->Value;
      break;
   }
   case HD_BLT_ALPHA_FILL: {
      const DXVAHDDDI_BLT_STATE_ALPHA_FILL_DATA *st =
         (const DXVAHDDDI_BLT_STATE_ALPHA_FILL_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessBltState",
                         data->hVideoProcessor, -1, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      verdict = HdAlphaFillVerdictOf(d3d10umd_d9vcaps::HD_FEATURE_CAPS,
                                     (uint32_t)st->Mode, st->StreamNumber);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdBltSlot(cls)],
                       "video: SetVideoProcessBltState REJECT object=dxvahd "
                       "processor handle=%p state=%u (%s) "
                       "field=Mode/StreamNumber value=%u/%u feature-caps=0x%X "
                       "reason=%s (without ALPHA_FILL only the opaque mode is "
                       "accepted) -> E_INVALIDARG\n",
                       data->hVideoProcessor, (unsigned)data->State, name,
                       (unsigned)st->Mode, st->StreamNumber,
                       (unsigned)d3d10umd_d9vcaps::HD_FEATURE_CAPS,
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      p->blt.alpha_fill_mode = (uint32_t)st->Mode;
      p->blt.alpha_fill_stream = st->StreamNumber;
      break;
   }
   case HD_BLT_CONSTRICTION: {
      const DXVAHDDDI_BLT_STATE_CONSTRICTION_DATA *st =
         (const DXVAHDDDI_BLT_STATE_CONSTRICTION_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessBltState",
                         data->hVideoProcessor, -1, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      /* FeatureCaps 不报 CONSTRICTION：启用收缩的设状态按原因拒绝，不启用的
       * 照收。 */
      verdict = HdConstrictionVerdictOf(d3d10umd_d9vcaps::HD_FEATURE_CAPS,
                                        st->Enable != FALSE, st->Size.cx,
                                        st->Size.cy);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdBltSlot(cls)],
                       "video: SetVideoProcessBltState REJECT object=dxvahd "
                       "processor handle=%p state=%u (%s) field=Enable/Size "
                       "value=%u/%ldx%ld feature-caps=0x%X reason=%s "
                       "(constriction is not reported) -> E_INVALIDARG\n",
                       data->hVideoProcessor, (unsigned)data->State, name,
                       (unsigned)(st->Enable != FALSE), (long)st->Size.cx,
                       (long)st->Size.cy,
                       (unsigned)d3d10umd_d9vcaps::HD_FEATURE_CAPS,
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      p->blt.constriction_enable = st->Enable != FALSE;
      p->blt.constriction_width =
         st->Enable != FALSE ? (uint32_t)st->Size.cx : 0u;
      p->blt.constriction_height =
         st->Enable != FALSE ? (uint32_t)st->Size.cy : 0u;
      break;
   }
   default:
      break;
   }

   p->blt_set |= 1u << cls;
   HdBltStateTraceOnce(&s_hd_state_ok[HdBltSlot(cls)], data->hVideoProcessor,
                       (uint32_t)data->State, name, data->DataSize, value);
   return S_OK;
}

/* 取一个 blt 私有状态：驱动没有自定的私有状态，一律返回 E_INVALIDARG 并写 GUID。
 * 应用层的 GetVideoProcessBltState 只在这一项上折到本入口 [网页:
 * dxva-hd-ddi-programming-considerations.md]。 */
HRESULT APIENTRY
D3D9GetVideoProcessBltStatePrivate(
   HANDLE hDevice, D3DDDIARG_DXVAHD_GETVIDEOPROCESSBLTSTATEPRIVATE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "GetVideoProcessBltStatePrivate");
   D3D9VideoHdProcessor *p = HdProcessorOf(device, data->hVideoProcessor);
   if (!p) {
      D3D9WarnOncef(&s_hd_no_device,
                    "video: GetVideoProcessBltStatePrivate REJECT object=dxvahd "
                    "processor handle=%p field=hVideoProcessor value=%p "
                    "reason=no-device -> E_INVALIDARG\n",
                    data->hVideoProcessor, data->hVideoProcessor);
      return E_INVALIDARG;
   }

   HdPrivateReject(&s_hd_blt_private, "GetVideoProcessBltStatePrivate",
                   data->hVideoProcessor, -1, data->pData,
                   data->pData ? data->pData->DataSize : 0u);
   return E_INVALIDARG;
}

/* 设一路的流状态：核流号、状态值、DataSize 与字段，通过后存进处理器对象。
 * 拒绝写对象、流号、状态、字段与取值，同一状态同一原因只写第一次。 */
HRESULT APIENTRY
D3D9SetVideoProcessStreamState(
   HANDLE hDevice, const D3DDDIARG_DXVAHD_SETVIDEOPROCESSSTREAMSTATE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "SetVideoProcessStreamState");
   D3D9VideoHdProcessor *p = HdProcessorOf(device, data->hVideoProcessor);
   if (!p) {
      D3D9WarnOncef(&s_hd_no_device,
                    "video: SetVideoProcessStreamState REJECT object=dxvahd "
                    "processor handle=%p field=hVideoProcessor value=%p "
                    "reason=no-device -> E_INVALIDARG\n",
                    data->hVideoProcessor, data->hVideoProcessor);
      return E_INVALIDARG;
   }
   if (data->StreamNumber >= HD_MAX_STREAMS) {
      D3D9WarnOncef(&s_hd_stream_number,
                    "video: SetVideoProcessStreamState REJECT object=dxvahd "
                    "processor handle=%p field=StreamNumber value=%u limit=%u "
                    "reason=stream -> E_INVALIDARG\n",
                    data->hVideoProcessor, data->StreamNumber,
                    (unsigned)HD_MAX_STREAMS);
      return E_INVALIDARG;
   }

   const unsigned cls = HdStreamStateClassOf((uint32_t)data->State);
   const uint32_t value = data->pData && data->DataSize >= 4u
      ? *(const uint32_t *)data->pData : 0u;
   const int stream = (int)data->StreamNumber;

   if (cls == HD_STREAM_PRIVATE) {
      HdPrivateReject(&s_hd_stream_private, "SetVideoProcessStreamState",
                      data->hVideoProcessor, stream, data->pData,
                      data->DataSize);
      return E_INVALIDARG;
   }
   if (cls == HD_STREAM_UNKNOWN) {
      D3D9WarnOncef(&s_hd_state_bad[HdStreamSlot(cls)],
                    "video: SetVideoProcessStreamState REJECT object=dxvahd "
                    "processor handle=%p stream=%u field=State value=%u "
                    "reason=state (not a DXVAHDDDI_STREAM_STATE value) "
                    "-> E_INVALIDARG\n",
                    data->hVideoProcessor, data->StreamNumber,
                    (unsigned)data->State);
      return E_INVALIDARG;
   }

   p->stream_sets++;
   const char *name = HdStreamStateName(cls);
   HdStreamState &s = p->stream[data->StreamNumber];
   unsigned verdict = HD_STATE_OK;

   switch (cls) {
   case HD_STREAM_FRAME_FORMAT: {
      const DXVAHDDDI_STREAM_STATE_FRAME_FORMAT_DATA *st =
         (const DXVAHDDDI_STREAM_STATE_FRAME_FORMAT_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessStreamState",
                         data->hVideoProcessor, stream, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      verdict = HdFrameFormatVerdictOf((uint32_t)st->FrameFormat);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdStreamSlot(cls)],
                       "video: SetVideoProcessStreamState REJECT object=dxvahd "
                       "processor handle=%p stream=%u state=%u (%s) "
                       "field=FrameFormat value=%u reason=%s -> E_INVALIDARG\n",
                       data->hVideoProcessor, data->StreamNumber,
                       (unsigned)data->State, name, (unsigned)st->FrameFormat,
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      s.frame_format = (uint32_t)st->FrameFormat;
      break;
   }
   case HD_STREAM_INPUT_COLOR_SPACE: {
      const DXVAHDDDI_STREAM_STATE_INPUT_COLOR_SPACE_DATA *st =
         (const DXVAHDDDI_STREAM_STATE_INPUT_COLOR_SPACE_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessStreamState",
                         data->hVideoProcessor, stream, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      verdict = HdColorSpaceVerdictOf(st->Value);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdStreamSlot(cls)],
                       "video: SetVideoProcessStreamState REJECT object=dxvahd "
                       "processor handle=%p stream=%u state=%u (%s) "
                       "field=InputColorSpace value=0x%08X reason=%s "
                       "(xvYCC is not reported, Nominal_Range 3 is reserved, "
                       "the reserved bits must be zero) -> E_INVALIDARG\n",
                       data->hVideoProcessor, data->StreamNumber,
                       (unsigned)data->State, name, st->Value,
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      s.input_color_space = st->Value;
      break;
   }
   case HD_STREAM_OUTPUT_RATE: {
      const DXVAHDDDI_STREAM_STATE_OUTPUT_RATE_DATA *st =
         (const DXVAHDDDI_STREAM_STATE_OUTPUT_RATE_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessStreamState",
                         data->hVideoProcessor, stream, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      verdict = HdOutputRateVerdictOf((uint32_t)st->OutputRate,
                                      st->CustomRate.Numerator,
                                      st->CustomRate.Denominator);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdStreamSlot(cls)],
                       "video: SetVideoProcessStreamState REJECT object=dxvahd "
                       "processor handle=%p stream=%u state=%u (%s) "
                       "field=OutputRate/CustomRate value=%u/%u/%u reason=%s "
                       "-> E_INVALIDARG\n",
                       data->hVideoProcessor, data->StreamNumber,
                       (unsigned)data->State, name, (unsigned)st->OutputRate,
                       st->CustomRate.Numerator, st->CustomRate.Denominator,
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      s.output_rate_repeat = st->RepeatFrame != FALSE;
      s.output_rate = (uint32_t)st->OutputRate;
      s.custom_rate_num =
         st->OutputRate == DXVAHDDDI_OUTPUT_RATE_CUSTOM
            ? st->CustomRate.Numerator : 0u;
      s.custom_rate_den =
         st->OutputRate == DXVAHDDDI_OUTPUT_RATE_CUSTOM
            ? st->CustomRate.Denominator : 0u;
      if ((s.output_rate != (uint32_t)d3d10umd_vidvp::kOutputRateNormal ||
           s.output_rate_repeat) &&
          InterlockedCompareExchange(&s_hd_state_na[HdStreamSlot(cls)], 1,
                                     0) == 0) {
         D3D9Warnf("video: SetVideoProcessStreamState NOT-APPLIED "
                   "object=dxvahd processor handle=%p stream=%u state=%u (%s) "
                   "field=OutputRate/RepeatFrame value=%u/%u (frame rate "
                   "conversion is not reported; stored, not used in drawing)\n",
                   data->hVideoProcessor, data->StreamNumber,
                   (unsigned)data->State, name, s.output_rate,
                   (unsigned)s.output_rate_repeat);
      }
      break;
   }
   case HD_STREAM_SOURCE_RECT:
   case HD_STREAM_DESTINATION_RECT: {
      /* 两个矩形状态的结构相同（BOOL 加 RECT），按同一份读。 */
      const DXVAHDDDI_STREAM_STATE_SOURCE_RECT_DATA *st =
         (const DXVAHDDDI_STREAM_STATE_SOURCE_RECT_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessStreamState",
                         data->hVideoProcessor, stream, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      verdict = HdRectVerdictOf(st->Enable != FALSE, st->SourceRect.left,
                                st->SourceRect.top, st->SourceRect.right,
                                st->SourceRect.bottom);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdStreamSlot(cls)],
                       "video: SetVideoProcessStreamState REJECT object=dxvahd "
                       "processor handle=%p stream=%u state=%u (%s) "
                       "field=SourceRect/DestinationRect value=%ld,%ld,%ld,%ld "
                       "enable=%u reason=%s -> E_INVALIDARG\n",
                       data->hVideoProcessor, data->StreamNumber,
                       (unsigned)data->State, name,
                       (long)st->SourceRect.left, (long)st->SourceRect.top,
                       (long)st->SourceRect.right, (long)st->SourceRect.bottom,
                       (unsigned)(st->Enable != FALSE),
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      const d3d10umd_vidvp::Rect rect = VpRectOfRect(st->SourceRect);
      if (cls == HD_STREAM_SOURCE_RECT) {
         s.source_rect_enable = st->Enable != FALSE;
         s.source_rect = rect;
      } else {
         s.dest_rect_enable = st->Enable != FALSE;
         s.dest_rect = rect;
      }
      break;
   }
   case HD_STREAM_ALPHA: {
      const DXVAHDDDI_STREAM_STATE_ALPHA_DATA *st =
         (const DXVAHDDDI_STREAM_STATE_ALPHA_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessStreamState",
                         data->hVideoProcessor, stream, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      verdict = HdAlphaVerdictOf(st->Enable != FALSE, st->Alpha);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdStreamSlot(cls)],
                       "video: SetVideoProcessStreamState REJECT object=dxvahd "
                       "processor handle=%p stream=%u state=%u (%s) "
                       "field=Alpha value=%f enable=%u reason=%s "
                       "-> E_INVALIDARG\n",
                       data->hVideoProcessor, data->StreamNumber,
                       (unsigned)data->State, name, (double)st->Alpha,
                       (unsigned)(st->Enable != FALSE),
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      s.alpha_enable = st->Enable != FALSE;
      s.alpha = st->Alpha;
      break;
   }
   case HD_STREAM_PALETTE: {
      const DXVAHDDDI_STREAM_STATE_PALETTE_DATA *st =
         (const DXVAHDDDI_STREAM_STATE_PALETTE_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessStreamState",
                         data->hVideoProcessor, stream, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      verdict = HdPaletteVerdictOf(st->Count, st->pEntries != NULL);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdStreamSlot(cls)],
                       "video: SetVideoProcessStreamState REJECT object=dxvahd "
                       "processor handle=%p stream=%u state=%u (%s) "
                       "field=Count/pEntries value=%u/%p reason=%s "
                       "-> E_INVALIDARG\n",
                       data->hVideoProcessor, data->StreamNumber,
                       (unsigned)data->State, name, st->Count,
                       (const void *)st->pEntries,
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      /* FeatureCaps 不报 ALPHA_PALETTE：各项都要不透明（alpha 0xFF），有一项
       * 不是就按原因拒绝。全部不透明的调色板照收；绘制层不画调色板格式
       * （能力表不报调色板格式的输入），调色板只存下项数。 */
      uint32_t bad_entry = 0u;
      verdict = HdPaletteAlphaVerdictOf(d3d10umd_d9vcaps::HD_FEATURE_CAPS,
                                        (const uint32_t *)st->pEntries, st->Count,
                                        &bad_entry);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdStreamSlot(cls)],
                       "video: SetVideoProcessStreamState REJECT object=dxvahd "
                       "processor handle=%p stream=%u state=%u (%s) "
                       "field=pEntries[%u] value=0x%08X count=%u "
                       "feature-caps=0x%X reason=%s (without ALPHA_PALETTE "
                       "every entry must have alpha 0xFF) -> E_INVALIDARG\n",
                       data->hVideoProcessor, data->StreamNumber,
                       (unsigned)data->State, name, bad_entry,
                       (unsigned)st->pEntries[bad_entry], st->Count,
                       (unsigned)d3d10umd_d9vcaps::HD_FEATURE_CAPS,
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      s.palette_count = st->Count;
      break;
   }
   case HD_STREAM_LUMA_KEY: {
      const DXVAHDDDI_STREAM_STATE_LUMA_KEY_DATA *st =
         (const DXVAHDDDI_STREAM_STATE_LUMA_KEY_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessStreamState",
                         data->hVideoProcessor, stream, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      /* FeatureCaps 不报 LUMA_KEY：启用亮度键的设状态按原因拒绝，不启用的
       * 照收。 */
      verdict = HdLumaKeyVerdictOf(d3d10umd_d9vcaps::HD_FEATURE_CAPS,
                                   st->Enable != FALSE, st->Lower, st->Upper);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdStreamSlot(cls)],
                       "video: SetVideoProcessStreamState REJECT object=dxvahd "
                       "processor handle=%p stream=%u state=%u (%s) "
                       "field=Enable/Lower/Upper value=%u/%f/%f "
                       "feature-caps=0x%X reason=%s (luma keying is not "
                       "reported) -> E_INVALIDARG\n",
                       data->hVideoProcessor, data->StreamNumber,
                       (unsigned)data->State, name,
                       (unsigned)(st->Enable != FALSE), (double)st->Lower,
                       (double)st->Upper,
                       (unsigned)d3d10umd_d9vcaps::HD_FEATURE_CAPS,
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      s.luma_key_enable = st->Enable != FALSE;
      s.luma_lower = st->Lower;
      s.luma_upper = st->Upper;
      break;
   }
   case HD_STREAM_ASPECT_RATIO: {
      const DXVAHDDDI_STREAM_STATE_ASPECT_RATIO_DATA *st =
         (const DXVAHDDDI_STREAM_STATE_ASPECT_RATIO_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessStreamState",
                         data->hVideoProcessor, stream, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      verdict = HdAspectRatioVerdictOf(
         st->Enable != FALSE, st->SourceAspectRatio.Numerator,
         st->SourceAspectRatio.Denominator,
         st->DestinationAspectRatio.Numerator,
         st->DestinationAspectRatio.Denominator);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdStreamSlot(cls)],
                       "video: SetVideoProcessStreamState REJECT object=dxvahd "
                       "processor handle=%p stream=%u state=%u (%s) "
                       "field=Source/DestinationAspectRatio "
                       "value=%u/%u,%u/%u enable=%u reason=%s "
                       "-> E_INVALIDARG\n",
                       data->hVideoProcessor, data->StreamNumber,
                       (unsigned)data->State, name,
                       st->SourceAspectRatio.Numerator,
                       st->SourceAspectRatio.Denominator,
                       st->DestinationAspectRatio.Numerator,
                       st->DestinationAspectRatio.Denominator,
                       (unsigned)(st->Enable != FALSE),
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      s.aspect_ratio_enable = st->Enable != FALSE;
      s.source_aspect_num = st->SourceAspectRatio.Numerator;
      s.source_aspect_den = st->SourceAspectRatio.Denominator;
      s.dest_aspect_num = st->DestinationAspectRatio.Numerator;
      s.dest_aspect_den = st->DestinationAspectRatio.Denominator;
      if (s.aspect_ratio_enable &&
          InterlockedCompareExchange(&s_hd_state_na[HdStreamSlot(cls)], 1,
                                     0) == 0) {
         D3D9Warnf("video: SetVideoProcessStreamState NOT-APPLIED "
                   "object=dxvahd processor handle=%p stream=%u state=%u (%s) "
                   "field=Source/DestinationAspectRatio value=%u/%u,%u/%u "
                   "(pixel aspect ratio is not applied; stored, not used in "
                   "drawing)\n", data->hVideoProcessor, data->StreamNumber,
                   (unsigned)data->State, name, s.source_aspect_num,
                   s.source_aspect_den, s.dest_aspect_num, s.dest_aspect_den);
      }
      break;
   }
   case HD_STREAM_ROTATION: {
      const DXVAHDDDI_STREAM_STATE_ROTATION_DATA *st =
         (const DXVAHDDDI_STREAM_STATE_ROTATION_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessStreamState",
                         data->hVideoProcessor, stream, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      verdict = HdRotationVerdictOf(st->Enable != FALSE,
                                    (uint32_t)st->Rotation);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdStreamSlot(cls)],
                       "video: SetVideoProcessStreamState REJECT object=dxvahd "
                       "processor handle=%p stream=%u state=%u (%s) "
                       "field=Rotation value=%u enable=%u reason=%s "
                       "-> E_INVALIDARG\n",
                       data->hVideoProcessor, data->StreamNumber,
                       (unsigned)data->State, name, (unsigned)st->Rotation,
                       (unsigned)(st->Enable != FALSE),
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      s.rotation_enable = st->Enable != FALSE;
      s.rotation = (uint32_t)st->Rotation;
      break;
   }
   default: {
      /* 七个滤镜状态（100～106）：序号是类别减去亮度那一项。 */
      const DXVAHDDDI_STREAM_STATE_FILTER_DATA *st =
         (const DXVAHDDDI_STREAM_STATE_FILTER_DATA *)data->pData;
      if (!HdStateSizeOk(&s_hd_bad_size, "SetVideoProcessStreamState",
                         data->hVideoProcessor, stream, (uint32_t)data->State,
                         name, data->pData, data->DataSize, sizeof *st))
         return E_INVALIDARG;
      const uint32_t filter = cls - HD_STREAM_FILTER_BRIGHTNESS;
      verdict = HdFilterVerdictOf(filter, st->Enable != FALSE, st->Level);
      if (verdict != HD_STATE_OK) {
         D3D9WarnOncef(&s_hd_state_bad[HdStreamSlot(cls)],
                       "video: SetVideoProcessStreamState REJECT object=dxvahd "
                       "processor handle=%p stream=%u state=%u (%s) "
                       "field=Level value=%ld enable=%u filter=%u (%s) "
                       "reason=%s -> E_INVALIDARG\n",
                       data->hVideoProcessor, data->StreamNumber,
                       (unsigned)data->State, name, (long)st->Level,
                       (unsigned)(st->Enable != FALSE), filter,
                       d3d10umd_d9vcaps::HdFilterName(filter),
                       HdStateVerdictName(verdict));
         return E_INVALIDARG;
      }
      if (filter < 4u) {
         s.filter_enable[filter] = st->Enable != FALSE;
         s.filter_level[filter] = st->Level;
      } else if (st->Enable != FALSE &&
                 InterlockedCompareExchange(&s_hd_state_na[HdStreamSlot(cls)],
                                            1, 0) == 0) {
         D3D9Warnf("video: SetVideoProcessStreamState NOT-APPLIED "
                   "object=dxvahd processor handle=%p stream=%u state=%u (%s) "
                   "field=Level value=%ld filter=%u (%s) (the filter is not "
                   "reported; stored, not used in drawing)\n",
                   data->hVideoProcessor, data->StreamNumber,
                   (unsigned)data->State, name, (long)st->Level, filter,
                   d3d10umd_d9vcaps::HdFilterName(filter));
      }
      break;
   }
   }

   p->stream_set[data->StreamNumber] |= 1u << cls;
   HdStreamStateTraceOnce(&s_hd_state_ok[HdStreamSlot(cls)],
                          data->hVideoProcessor, data->StreamNumber,
                          (uint32_t)data->State, name, data->DataSize, value);
   return S_OK;
}

/* 取一路的流私有状态：驱动没有自定的私有状态，一律返回 E_INVALIDARG 并写 GUID。 */
HRESULT APIENTRY
D3D9GetVideoProcessStreamStatePrivate(
   HANDLE hDevice, D3DDDIARG_DXVAHD_GETVIDEOPROCESSSTREAMSTATEPRIVATE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "GetVideoProcessStreamStatePrivate");
   D3D9VideoHdProcessor *p = HdProcessorOf(device, data->hVideoProcessor);
   if (!p) {
      D3D9WarnOncef(&s_hd_no_device,
                    "video: GetVideoProcessStreamStatePrivate REJECT "
                    "object=dxvahd processor handle=%p field=hVideoProcessor "
                    "value=%p reason=no-device -> E_INVALIDARG\n",
                    data->hVideoProcessor, data->hVideoProcessor);
      return E_INVALIDARG;
   }
   if (data->StreamNumber >= HD_MAX_STREAMS) {
      D3D9WarnOncef(&s_hd_stream_number,
                    "video: GetVideoProcessStreamStatePrivate REJECT "
                    "object=dxvahd processor handle=%p field=StreamNumber "
                    "value=%u limit=%u reason=stream -> E_INVALIDARG\n",
                    data->hVideoProcessor, data->StreamNumber,
                    (unsigned)HD_MAX_STREAMS);
      return E_INVALIDARG;
   }

   HdPrivateReject(&s_hd_stream_private, "GetVideoProcessStreamStatePrivate",
                   data->hVideoProcessor, (int)data->StreamNumber, data->pData,
                   data->pData ? data->pData->DataSize : 0u);
   return E_INVALIDARG;
}

/* ---------------------------------------------------------------- */
/* DXVA-HD：一次绘制                                                 */
/* ---------------------------------------------------------------- */

/* VideoProcessBltHD 的限频位：每个处理器对象一份（p->logged），入口一级的两项
 * （句柄不是本类对象、设备的 pipe 缺失）各占一个全局槽。一个原因一个位，先出现
 * 的原因不会压掉后面的日志。 */
enum {
   HD_BLT_LOG_OUT_RESOURCE = 1u << 0,   /* 输出表面：资源为空 */
   HD_BLT_LOG_OUT_SUB = 1u << 1,        /* 输出表面：子资源号越过层数 */
   HD_BLT_LOG_OUT_ALLOC = 1u << 2,      /* 输出表面：没有分配 */
   HD_BLT_LOG_OUT_FORMAT = 1u << 3,     /* 输出表面：格式不是六种输出格式之一 */
   HD_BLT_LOG_OUT_USAGE = 1u << 4,      /* 输出表面：用途位 */
   HD_BLT_LOG_STREAMS = 1u << 5,        /* 流数 */
   HD_BLT_LOG_IN_RESOURCE = 1u << 6,    /* 输入表面：资源为空 */
   HD_BLT_LOG_IN_SUB = 1u << 7,         /* 输入表面：子资源号越过层数 */
   HD_BLT_LOG_IN_ALLOC = 1u << 8,       /* 输入表面：没有分配 */
   HD_BLT_LOG_IN_FORMAT = 1u << 9,      /* 输入表面：格式不受理 */
   HD_BLT_LOG_INTERLACED = 1u << 11,    /* 逐行处理器收到隔行输入（按 bob 画） */
   HD_BLT_LOG_DEINT = 1u << 12,         /* 帧格式、输出帧号与参考帧数换不出去隔行计划 */
   HD_BLT_LOG_GEOMETRY = 1u << 13,      /* 源与目标矩形、旋转 */
   HD_BLT_LOG_VIEW = 1u << 14,          /* 采样视图无法创建 */
   HD_BLT_LOG_SIZE = 1u << 15,          /* 取样尺寸为 0 */
   HD_BLT_LOG_ALPHA = 1u << 16,         /* alpha 填充计划 */
   HD_BLT_LOG_ALPHA_OUT = 1u << 17,     /* NV12 输出上 alpha 填充不生效 */
   HD_BLT_LOG_SAMPLES = 1u << 18,       /* 过去与将来帧的数组与计数对不上 */
   HD_BLT_LOG_DEINT_REFS = 1u << 19,    /* 自适应：参考帧不够，退返回 bob */
   HD_BLT_LOG_DEINT_HW = 1u << 20,      /* 自适应：IEP2 不可用或状态没登记 */
   HD_BLT_LOG_DEINT_FORMAT = 1u << 21,  /* 自适应：输入不是 NV12，退返回 bob */
   HD_BLT_LOG_DEINT_SIZE = 1u << 22,    /* 自适应：超出 IEP2 的尺寸，退返回 bob */
};

static volatile LONG s_hd_blt_no_pipe;

/* 一次 VideoProcessBltHD：把保存的 blt 状态与流状态换成绘制层的处理状态，交给
 * 公共层画（与 DXVA2 一侧同一份 VideoCoreVpBlt）。输出表面是 DDI 文档列的三种
 * 视频处理目标之一（带 VideoProcessRenderTarget 位的表面、带 RenderTarget 位的
 * RGB 表面或纹理，判定与 DXVA2 一侧同一个 VpOutputUsageOk），格式是能力表报的
 * 六种输出格式之一（五种 RGB 与 NV12，与 DXVA2 的渲染目标格式同一组）。
 *
 * 绘制在设备的 pipe 上进行，入口持 D3D9PipeLockGuard；pipe 状态的保存与还原在
 * 公共层 VideoCoreVpBlt 内部（VideoPipeStateSave、VideoPipeStateRestore）。合成器
 * 在交 GPU 画时才建，建在 VideoCoreVpBlt 之前；建对象不改绑定，不需要保存与还原。
 * 读输入表面之前按同步一侧的做法在 3D 上下文上 GPU 等它的视频栅栏
 * （D3D9VideoWaitBefore3DRead）。
 *
 * 入口只返回 S_OK、E_INVALIDARG 与 E_OUTOFMEMORY：参数与状态核对不过、图层没画成
 * 返回 E_INVALIDARG，合成器分配不出来返回 E_OUTOFMEMORY。 */
HRESULT APIENTRY
D3D9VideoProcessBltHD(HANDLE hDevice,
                      const D3DDDIARG_DXVAHD_VIDEOPROCESSBLTHD *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;

   if (!device || !data)
      return E_INVALIDARG;

   D3D9PipeLockGuard pipe_lock(device, "VideoProcessBltHD");
   D3D9VideoHdProcessor *p = HdProcessorOf(device, data->hVideoProcessor);
   if (!p) {
      D3D9WarnOncef(&s_hd_no_device,
                    "video: VideoProcessBltHD REJECT object=dxvahd processor "
                    "handle=%p field=hVideoProcessor value=%p reason=no-device "
                    "-> E_INVALIDARG\n",
                    data->hVideoProcessor, data->hVideoProcessor);
      return E_INVALIDARG;
   }
   if (!device->pipe) {
      D3D9WarnOncef(&s_hd_blt_no_pipe,
                    "video: VideoProcessBltHD REJECT object=device field=pipe "
                    "value=NULL reason=no-pipe -> E_INVALIDARG\n");
      return E_INVALIDARG;
   }

   /* 输出表面：资源非空、子资源号在层数之内、格式是六种输出格式之一、用途是
    * 三种视频处理目标之一（VpOutputUsageOk）。 */
   D3D9Resource *dst = data->OutputSurface.hResource
      ? D3D9CastResource(data->OutputSurface.hResource) : NULL;
   const uint32_t dst_layers = VpOutputLayers(dst);

   if (!dst) {
      if (VideoLogOnce(&p->logged, HD_BLT_LOG_OUT_RESOURCE)) {
         D3D9Warnf("video: VideoProcessBltHD REJECT object=dxvahd processor "
                   "handle=%p field=OutputSurface.hResource value=%p "
                   "sub-resource=%u reason=no-resource (the output surface is "
                   "gone) -> E_INVALIDARG\n",
                   data->hVideoProcessor, data->OutputSurface.hResource,
                   data->OutputSurface.SubResourceIndex);
      }
      return E_INVALIDARG;
   }
   if (data->OutputSurface.SubResourceIndex >= dst_layers) {
      if (VideoLogOnce(&p->logged, HD_BLT_LOG_OUT_SUB)) {
         D3D9Warnf("video: VideoProcessBltHD REJECT object=dxvahd processor "
                   "handle=%p field=OutputSurface.SubResourceIndex value=%u "
                   "layers=%u reason=SubResourceIndex -> E_INVALIDARG\n",
                   data->hVideoProcessor, data->OutputSurface.SubResourceIndex,
                   dst_layers);
      }
      return E_INVALIDARG;
   }

   /* 子资源号在层数之内之后才取平面读数；取不到说明表面没有分配。 */
   VpPlanes dst_planes;
   if (!VpPlanesOf(dst, data->OutputSurface.SubResourceIndex, &dst_planes)) {
      if (VideoLogOnce(&p->logged, HD_BLT_LOG_OUT_ALLOC)) {
         D3D9Warnf("video: VideoProcessBltHD REJECT object=dxvahd processor "
                   "handle=%p field=OutputSurface.hResource value=%p "
                   "sub-resource=%u reason=no-resource (the output surface has "
                   "no allocation) -> E_INVALIDARG\n",
                   data->hVideoProcessor, data->OutputSurface.hResource,
                   data->OutputSurface.SubResourceIndex);
      }
      return E_INVALIDARG;
   }
   const uint32_t dst_format = dst_planes.format;
   const uint32_t out_dxgi = VpDxgiFormatOf(dst_format);
   if (!HdOutputFormatAccepted(dst_format) || out_dxgi == 0u) {
      if (VideoLogOnce(&p->logged, HD_BLT_LOG_OUT_FORMAT)) {
         D3D9Warnf("video: VideoProcessBltHD REJECT object=dxvahd processor "
                   "handle=%p field=OutputSurface format=%u(0x%08X) "
                   "reason=output-format (A8R8G8B8, X8R8G8B8, A8B8G8R8, "
                   "A2B10G10R10, A16B16G16R16F and NV12 are accepted) "
                   "-> E_INVALIDARG\n",
                   data->hVideoProcessor, dst_format, dst_format);
      }
      return E_INVALIDARG;
   }
   if (!VpOutputUsageOk(dst)) {
      if (VideoLogOnce(&p->logged, HD_BLT_LOG_OUT_USAGE)) {
         D3D9Warnf("video: VideoProcessBltHD REJECT object=dxvahd processor "
                   "handle=%p field=OutputSurface.Flags value=0x%08X "
                   "reason=surface-usage (VideoProcessRenderTarget or "
                   "RenderTarget is required) -> E_INVALIDARG\n",
                   data->hVideoProcessor, dst->flags.Value);
      }
      return E_INVALIDARG;
   }

   /* 流数：一路以上、不超过能力报的 8 路（主流加 7 个子流）。 */
   if (data->StreamCount == 0u || data->StreamCount > HD_MAX_STREAMS ||
       !data->pStreams) {
      if (VideoLogOnce(&p->logged, HD_BLT_LOG_STREAMS)) {
         D3D9Warnf("video: VideoProcessBltHD REJECT object=dxvahd processor "
                   "handle=%p field=StreamCount value=%u streams=%p limit=%u "
                   "reason=streams -> E_INVALIDARG\n",
                   data->hVideoProcessor, data->StreamCount,
                   (const void *)data->pStreams, (unsigned)HD_MAX_STREAMS);
      }
      return E_INVALIDARG;
   }

   /* 状态换成绘制层的处理状态：blt 状态一份，八路流状态各一份（没设过的取
    * 缺省值）。输出帧号 OutputFrame 不用：帧率转换不报能力。 */
   d3d10umd_vidvp::OutputState output;
   d3d10umd_vidvp::InitOutputState(&output);
   HdOutputStateOf(p->blt, &output);

   d3d10umd_vidvp::StreamState stream_states[HD_MAX_STREAMS];
   for (unsigned i = 0; i < HD_MAX_STREAMS; ++i) {
      d3d10umd_vidvp::InitStreamState(&stream_states[i]);
      HdStreamStateOf(p->stream[i], &stream_states[i]);
   }

   /* 输出目标矩形：未启用时写整幅输出，启用时裁到表面内；空或整块在外时不
    * 写。与 DXVA2 一侧同一处置。 */
   const d3d10umd_vidvp::RectResult target =
      d3d10umd_vidvp::TargetRect(output.target_rect_enable, output.target_rect,
                                 dst_planes.width, dst_planes.height);
   if (!target.draw || d3d10umd_vidvp::RectEmpty(target.rect))
      return S_OK;

   /* 与 DXVA2 一侧共用的步骤（屏的能力、逐层准备、合成器）写日志用的读数。 */
   VpDrawLog draw_log;
   draw_log.entry = "VideoProcessBltHD";
   draw_log.object = "dxvahd processor";
   draw_log.rect_field = "SourceRect/DestinationRect";
   draw_log.handle = data->hVideoProcessor;
   draw_log.logged = &p->logged;
   draw_log.bit_view = HD_BLT_LOG_VIEW;
   draw_log.bit_size = HD_BLT_LOG_SIZE;
   draw_log.bit_geometry = HD_BLT_LOG_GEOMETRY;
   draw_log.bit_deint = HD_BLT_LOG_DEINT;
   draw_log.bit_deint_refs = HD_BLT_LOG_DEINT_REFS;
   draw_log.bit_deint_hw = HD_BLT_LOG_DEINT_HW;
   draw_log.bit_deint_format = HD_BLT_LOG_DEINT_FORMAT;
   draw_log.bit_deint_size = HD_BLT_LOG_DEINT_SIZE;

   if (!VideoCoreVpScreenOk(device->screen, &p->counters))
      return E_INVALIDARG;

   /* 视频处理硬件可能用到时才取单元 7 的上下文与映射用的上下文（开关允许、节点
    * 映射有 RGA3、本对象没有停用）。三项读数交给执行层，由判定第 1 步统一写原因。
    * 自适应处理器还要单元 8 的上下文与参考帧的 32 位映射：IEP2 可用时也取映射用的
    * 上下文。 */
   bool hw_allowed = false, hw_node = false;
   const bool hw_ready =
      VpHwReady(device, p->vp_hw_disabled, &hw_allowed, &hw_node);
   const bool deint_adaptive = p->guid_index == 2u;
   const D3D9VideoCaps *caps = D3D9VideoCapsAcquire(device->hRTAdapter, false, 0u, 0u);
   const bool iep2_ok = D3D9VideoIep2Available(caps);
   const bool want_hw = hw_ready || iep2_ok;
   struct VideoNodeCtx *iep2_ctx = NULL;
   struct VideoCoreDeintDev *deint_dev =
      deint_adaptive ? D3D9VideoDeintState(device) : NULL;
   struct VideoNodeCtx *vp_ctx = NULL, *map_ctx = NULL;
   unsigned map_node = 0;
   if (hw_ready)
      vp_ctx = D3D9VideoVpHwCtx(device, d3d10umd_vidcaps::VIDEO_UNIT_RGA3);
   if (want_hw)
      map_ctx = D3D9VideoVpHwMapCtx(device, &map_node);

   /* 逐路：没启用的流不画。每路按自己的格式与矩形建采样视图、算几何、颜色
    * 矩阵与平面 alpha，按流号次序叠放（0 号在最下）。 */
   struct pipe_context *pipe = device->pipe;
   VideoCoreVpInput inputs[HD_MAX_STREAMS];
   VideoCoreVpLayer layers[HD_MAX_STREAMS];
   /* 交 IEP2 的流按逐行交给逐层准备用的状态拷贝（按流号一项）：准备出来的层存
    * 的是状态指针，层活到本次绘制结束，因此拷贝声明在循环外。 */
   d3d10umd_vidvp::StreamState deint_states[HD_MAX_STREAMS];
   for (unsigned i = 0; i < HD_MAX_STREAMS; ++i)
      d3d10umd_vidvp::InitStreamState(&deint_states[i]);
   uint32_t enabled = 0;

   for (uint32_t i = 0; i < data->StreamCount; ++i) {
      const DXVAHDDDI_STREAM_DATA *s = &data->pStreams[i];
      if (!s->Enable)
         continue;

      D3D9Resource *res = s->InputSurface.hResource
         ? D3D9CastResource(s->InputSurface.hResource) : NULL;
      if (!res) {
         if (VideoLogOnce(&p->logged, HD_BLT_LOG_IN_RESOURCE)) {
            D3D9Warnf("video: VideoProcessBltHD REJECT object=dxvahd processor "
                      "handle=%p stream=%u field=InputSurface.hResource value=%p "
                      "sub-resource=%u reason=no-resource (the input surface is "
                      "gone) -> E_INVALIDARG\n",
                      data->hVideoProcessor, i, s->InputSurface.hResource,
                      s->InputSurface.SubResourceIndex);
         }
         return E_INVALIDARG;
      }
      const uint32_t in_layers = VpOutputLayers(res);
      if (s->InputSurface.SubResourceIndex >= in_layers) {
         if (VideoLogOnce(&p->logged, HD_BLT_LOG_IN_SUB)) {
            D3D9Warnf("video: VideoProcessBltHD REJECT object=dxvahd processor "
                      "handle=%p stream=%u field=InputSurface.SubResourceIndex "
                      "value=%u layers=%u reason=SubResourceIndex "
                      "-> E_INVALIDARG\n",
                      data->hVideoProcessor, i,
                      s->InputSurface.SubResourceIndex, in_layers);
         }
         return E_INVALIDARG;
      }

      /* 子资源号在层数之内之后才取平面读数；取不到说明表面没有分配。 */
      VpPlanes planes;
      if (!VpPlanesOf(res, s->InputSurface.SubResourceIndex, &planes)) {
         if (VideoLogOnce(&p->logged, HD_BLT_LOG_IN_ALLOC)) {
            D3D9Warnf("video: VideoProcessBltHD REJECT object=dxvahd processor "
                      "handle=%p stream=%u field=InputSurface.hResource value=%p "
                      "sub-resource=%u reason=no-resource (the input surface has "
                      "no allocation) -> E_INVALIDARG\n",
                      data->hVideoProcessor, i, s->InputSurface.hResource,
                      s->InputSurface.SubResourceIndex);
         }
         return E_INVALIDARG;
      }

      const uint32_t in_dxgi = VpDxgiFormatOf(planes.format);
      if (!HdInputFormatAccepted(planes.format) || in_dxgi == 0u) {
         if (VideoLogOnce(&p->logged, HD_BLT_LOG_IN_FORMAT)) {
            D3D9Warnf("video: VideoProcessBltHD REJECT object=dxvahd processor "
                      "handle=%p stream=%u field=InputSurface format=%u(0x%08X) "
                      "reason=format (four video formats and two 32-bit RGB "
                      "formats are accepted) -> E_INVALIDARG\n",
                      data->hVideoProcessor, i, planes.format, planes.format);
         }
         return E_INVALIDARG;
      }

      /* 去隔行与参考帧数：逐行与 bob 处理器交公共层的逐层准备（ResolveDeinterlace，
       * 与 D3D11 一侧同一判定）：过去或将来帧不为 0 按多帧去隔行拒绝；隔行帧在这
       * 两个处理器上都按 bob 取场（场号取 OutputIndex）。自适应处理器报的是过去 1、
       * 将来 1，参考帧数组按时间次序排（过去取最后一项、将来取第一项），多于一项
       * 时只取最近的各一帧，不拒绝；参考帧已交 IEP2，交公共层的参考帧数为 0。 */

      /* 自适应处理器带了参考帧数但数组为空：运行时的入参与计数对不上，写原因拒绝
       * （逐行与 bob 处理器的参考帧数交公共层判定，不为 0 时按多帧去隔行拒绝）。 */
      if (deint_adaptive &&
          ((s->PastFrames != 0u && s->pPastSurfaces == NULL) ||
           (s->FutureFrames != 0u && s->pFutureSurfaces == NULL))) {
         if (VideoLogOnce(&p->logged, HD_BLT_LOG_SAMPLES)) {
            D3D9Warnf("video: VideoProcessBltHD REJECT object=dxvahd processor "
                      "handle=%p stream=%u field=PastSurfaces/FutureSurfaces "
                      "value=%p/%p past=%u future=%u reason=frames (the "
                      "reference frame count is not zero but the array is "
                      "NULL) -> E_INVALIDARG\n", data->hVideoProcessor, i,
                      (const void *)s->pPastSurfaces,
                      (const void *)s->pFutureSurfaces, s->PastFrames,
                      s->FutureFrames);
         }
         return E_INVALIDARG;
      }

      const d3d10umd_vidvp::StreamState &ss = stream_states[i];

      /* 自适应去隔行：当前帧、过去帧与将来帧交执行层。判定在公共层的
       * ResolveDeinterlaceHw（逐行不处理；参考帧不够、IEP2 不可用、输入不是 NV12、
       * 尺寸超出上界时退返回 bob，每个对象每个原因写一行）。 */
      uint32_t layer_index = s->OutputIndex;
      const d3d10umd_vidvp::StreamState *layer_ss = &ss;
      const VideoCoreVpInput *replace = NULL;
      VideoCoreVpInput cur_in;
      VideoCoreVpInput iep2_in;
      if (deint_adaptive) {
         const bool cur_built =
            VpDeintInputOf(device, res, planes, in_dxgi, map_node, map_ctx,
                           want_hw, &cur_in);
         d3d10umd_vidvp::DeinterlaceHwRequest dreq;
         memset(&dreq, 0, sizeof dreq);
         dreq.kind = (uint32_t)d3d10umd_vidvp::kRateKindAdaptive;
         dreq.frame_format = ss.frame_format;
         dreq.output_index = s->OutputIndex;
         dreq.past_frames = s->PastFrames;
         dreq.future_frames = s->FutureFrames;
         dreq.input_format = in_dxgi;
         dreq.width = planes.width;
         dreq.height = planes.height;
         dreq.hw_available = iep2_ok;
         const d3d10umd_vidvp::DeinterlaceHwPlan dplan =
            d3d10umd_vidvp::ResolveDeinterlaceHw(dreq);

         if (cur_built)
            replace = &cur_in;
         if (cur_built && dplan.use_iep2) {
            /* 过去帧取 pPastSurfaces[PastFrames-1]、将来帧取 pFutureSurfaces[0]
             * （HdPickRefFrames：参考帧数组按时间次序排）。下标缺失时那一侧不取。 */
            uint32_t past_index = kHdRefMissing;
            uint32_t future_index = kHdRefMissing;
            const bool refs_present =
               HdPickRefFrames(s->PastFrames, s->FutureFrames, &past_index,
                               &future_index);
            const DXVAHDDDI_SURFACE *past_s = past_index != kHdRefMissing
               ? &s->pPastSurfaces[past_index] : NULL;
            const DXVAHDDDI_SURFACE *future_s = future_index != kHdRefMissing
               ? &s->pFutureSurfaces[future_index] : NULL;
            D3D9Resource *past_res = past_s && past_s->hResource
               ? D3D9CastResource(past_s->hResource) : NULL;
            D3D9Resource *future_res = future_s && future_s->hResource
               ? D3D9CastResource(future_s->hResource) : NULL;
            VpPlanes past_planes, future_planes;
            VideoCoreVpInput past_in, future_in;
            const bool past_ok = refs_present && past_res != NULL &&
               VpPlanesOf(past_res, past_s->SubResourceIndex, &past_planes) &&
               VpDeintInputOf(device, past_res, past_planes,
                              VpDxgiFormatOf(past_planes.format), map_node,
                              map_ctx, want_hw, &past_in);
            const bool future_ok = refs_present && future_res != NULL &&
               VpPlanesOf(future_res, future_s->SubResourceIndex,
                          &future_planes) &&
               VpDeintInputOf(device, future_res, future_planes,
                              VpDxgiFormatOf(future_planes.format), map_node,
                              map_ctx, want_hw, &future_in);

            if (!past_ok || !future_ok) {
               VpLogDeintFallback(draw_log, i, i, dreq,
                                  d3d10umd_vidvp::kFallbackRefsMissing);
            } else {
               bool progressive = false;
               const enum VideoCoreDeintResult dr = VpDeintRun(
                  device, &draw_log, i, &p->deint_sessions[i], deint_dev,
                  &iep2_ctx, &dplan, &cur_in, &past_in, &future_in,
                  s->OutputIndex, &iep2_in, &progressive);
               if (dr == VIDEO_DEINT_LOST)
                  return E_INVALIDARG;
               if (dr == VIDEO_DEINT_DONE && progressive) {
                  /* IEP2 的输出已经是逐行帧：这一路的状态按逐行交给逐层准备，
                   * 输出帧号取 0。 */
                  deint_states[i] = ss;
                  deint_states[i].frame_format =
                     (uint32_t)d3d10umd_vidvp::kFrameFormatProgressive;
                  layer_ss = &deint_states[i];
                  layer_index = 0u;
                  replace = &iep2_in;
               }
            }
         } else if (!dplan.use_iep2 &&
                    dplan.fallback != d3d10umd_vidvp::kFallbackNone) {
            VpLogDeintFallback(draw_log, i, i, dreq, dplan.fallback);
         }
      }

      const VpLayerResult lr = VpPrepareLayer(
         device, draw_log, i, i, res, planes, in_dxgi, out_dxgi, dst_planes,
         layer_index, deint_adaptive ? 0u : s->PastFrames,
         deint_adaptive ? 0u : s->FutureFrames, false, output, *layer_ss,
         &p->counters, want_hw, map_node, map_ctx, &inputs[enabled],
         &layers[enabled], replace);
      if (lr == VP_LAYER_SKIP)
         continue;
      if (lr != VP_LAYER_DRAW) {
         return lr == VP_LAYER_OUT_OF_MEMORY ? E_OUTOFMEMORY : E_INVALIDARG;
      }

      /* 逐行处理器的 ProcessorCaps 不含去隔行，收到隔行帧仍按 bob 画（DXVA-HD 的
       * 每一路都可以是逐行或隔行，接口说明没有规定逐行处理器要拒绝隔行输入），
       * 每个处理器写第一次未按能力处理。按已建处理器序号查能力（HdProcessorCapsOf），
       * 自适应处理器（guid_index 2，ProcessorCaps 0xE）退返回 bob 时不误记为逐行处理器。 */
      const uint32_t proc_caps = HdProcessorCapsOf(p->guid_index);
      if (d3d10umd_vidvp::DeinterlaceBeyondCaps(layers[enabled].deint, proc_caps) &&
          VideoLogOnce(&p->logged, HD_BLT_LOG_INTERLACED)) {
         D3D9Warnf("video: VideoProcessBltHD NOT-APPLIED object=dxvahd processor "
                   "handle=%p stream=%u field=FrameFormat value=%u "
                   "OutputIndex=%u processor=progressive ProcessorCaps=0x%x "
                   "(the processor reports no deinterlacing; the frame is drawn "
                   "as bob, %s field)\n",
                   data->hVideoProcessor, i, ss.frame_format, s->OutputIndex,
                   proc_caps,
                   layers[enabled].deint.mode ==
                         (uint32_t)d3d10umd_vidvp::kBltDeinterlaceBobTop
                      ? "top" : "bottom");
      }
      enabled++;
   }

   /* alpha 填充：四种模式与流号来自 blt 状态，取某一路流的 alpha 时按那一路的
    * 平面 alpha。 */
   const d3d10umd_vidvp::AlphaPlan alpha_plan =
      d3d10umd_vidvp::ResolveAlphaFill(output, stream_states);
   if (!alpha_plan.valid) {
      if (VideoLogOnce(&p->logged, HD_BLT_LOG_ALPHA)) {
         D3D9Warnf("video: VideoProcessBltHD REJECT object=output "
                   "field=AlphaFillMode value=%u status=%u reason=alpha-fill "
                   "-> E_INVALIDARG\n",
                   output.alpha_fill_mode, alpha_plan.status);
      }
      return E_INVALIDARG;
   }

   /* NV12 输出没有 alpha 通道：要写的 alpha 小于 1.0 时写一次未生效（与 DXVA2
    * 一侧同一判定）。 */
   if (d3d10umd_vidvp::AlphaFillNotApplied(alpha_plan,
                                           !d3d10umd_vidvp::FormatIsYuv(out_dxgi)) &&
       VideoLogOnce(&p->logged, HD_BLT_LOG_ALPHA_OUT)) {
      D3D9Warnf("video: VideoProcessBltHD NOT-APPLIED object=dxvahd processor "
                "handle=%p field=AlphaFillMode value=%u alpha=%f (an NV12 output "
                "has no alpha channel)\n", data->hVideoProcessor,
                output.alpha_fill_mode, (double)alpha_plan.alpha);
   }

   /* 输出表面的渲染目标面：RGB 输出一个平面，NV12 输出两个。 */
   struct pipe_surface out_surfaces[2];
   memset(out_surfaces, 0, sizeof out_surfaces);
   const unsigned out_planes = dst_planes.plane_count;
   for (unsigned pl = 0; pl < out_planes && pl < 2; ++pl)
      VpInitSurface(&out_surfaces[pl], dst_planes.plane[pl], dst_planes.layer);

   VideoCoreVpBltDesc desc;
   memset(&desc, 0, sizeof desc);
   desc.output = &output;
   desc.alpha_fill = &alpha_plan;
   desc.background = d3d10umd_vidvp::ResolveBackgroundColor(output);
   desc.out_format = out_dxgi;
   desc.out_width = dst_planes.width;
   desc.out_height = dst_planes.height;
   desc.out_surfaces = out_surfaces;
   desc.target = target.rect;
   desc.layers = layers;
   desc.layer_count = enabled;

   /* 输出表面的视频处理硬件读数：RGB 输出要转线性，视频格式表面映射整份分配。 */
   if (hw_ready)
      VpHwSurfaceOf(device, dst, dst_planes, true, map_node, map_ctx,
                    &desc.out_hw);

   p->blits++;

   /* 视频处理硬件：判定通过时交 RGA3，这一次不建合成器、不在 GPU 上画。设备丢失
    * 由执行层上报（与解码同一路）；DXVA-HD 的入口只许回三种码，按起点映射回
    * E_INVALIDARG。 */
   enum VideoCoreVpHwResult hw = VIDEO_VP_HW_USE_GPU;
   {
      VideoCoreLostSink lost;
      lost.report = D3D9VpHwLostReport;
      lost.ctx = device;
      VideoCoreVpHwBind bind;
      memset(&bind, 0, sizeof bind);
      bind.pipe = pipe;
      bind.ctx = vp_ctx;
      bind.dev = vp_ctx != NULL ? vp_ctx->dev : NULL;
      bind.disabled = &p->vp_hw_disabled;
      bind.allowed = hw_allowed;
      bind.node = hw_node;
      bind.counters = &p->counters;
      bind.lost = &lost;
      hw = VideoCoreVpHwBlt(&bind, &desc);
   }
   if (hw == VIDEO_VP_HW_HANDLED) {
      for (unsigned pl = 0; pl < out_planes && pl < 2; ++pl)
         VpReleaseSurface(&out_surfaces[pl]);
      return S_OK;
   }
   if (hw == VIDEO_VP_HW_LOST) {
      for (unsigned pl = 0; pl < out_planes && pl < 2; ++pl)
         VpReleaseSurface(&out_surfaces[pl]);
      return E_INVALIDARG;
   }

   if (!VideoCoreVpEnsureCompositor(pipe, &p->counters, &p->compositor)) {
      for (unsigned pl = 0; pl < out_planes && pl < 2; ++pl)
         VpReleaseSurface(&out_surfaces[pl]);
      return E_OUTOFMEMORY;
   }

   const enum VideoCoreVpBltResult result =
      VideoCoreVpBlt(pipe, p->compositor, &desc);

   for (unsigned pl = 0; pl < out_planes && pl < 2; ++pl)
      VpReleaseSurface(&out_surfaces[pl]);

   /* 图层没画成按参数无效回：DXVA-HD 的入口只许回三种码。 */
   return result == VIDEO_VP_BLT_OK ? S_OK : E_INVALIDARG;
}
