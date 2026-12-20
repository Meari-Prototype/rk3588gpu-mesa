/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCoreVp.h --
 *    D3D11 视频处理器与 D3D9 的 DXVA2 视频处理、DXVA-HD 共用的视频处理绘制层。
 *    三个入口（VideoProcessorBlt.cpp 的 VideoVpBlt、D3D9VideoProcess.cpp 的
 *    VideoProcessBlt 与 VideoProcessBltHD）只把各自的 DDI 入参换成同一组与 D3D
 *    无关的读数（VideoProcessorState.h 的输出状态与每路输入状态、输入的分量视图、
 *    输出的渲染目标面），逐层准备、合成器、颜色管线、着色器与绘制都在本层。
 *
 *    本头给出：
 *      · 一路输入的分量视图（VideoCoreVpChannelsCreate、VideoCoreVpChannelsRelease）：
 *        三个分量各一张单层、单级、把一个通道铺满的采样视图，建输入时建好
 *        （D3D11 建输入视图时，D3D9 第一次把某个表面层当输入时），拆输入时放；
 *      · 逐层准备（VideoCoreVpPrepareLayer）：几何、去隔行、平面 alpha、颜色管线
 *        与色度取样，回判定，由入口按自己的日志格式写拒绝原因；
 *      · 屏的能力核对（VideoCoreVpScreenOk）与合成器的建与拆
 *        （VideoCoreVpEnsureCompositor、VideoCoreVpDestroyCompositor）；
 *      · 一次绘制（VideoCoreVpBlt）与计数的合计行（VideoCoreVpLogTotals）。
 *
 *    绘制在调用方给的 pipe 上下文上进行，画前画后经 VideoCore.h 的
 *    VideoPipeStateSave、VideoPipeStateRestore 保存与还原应用的绑定；合成器自持
 *    顶点着色器、片元着色器、顶点缓冲（每次上传）、常量缓冲（每次上传）与状态
 *    对象，不借用 vl 合成器。本头只给 C++ 文件包含。
 * 文档：VID-D11V-VP
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "VideoFormat.h"          /* vfmtComputeLayout 的布局：表面描述由它算 */
#include "VideoProcessorState.h"
#include "vcore_rga3_route.h"     /* 交 RGA3 的原因码个数：计数的长度 */

struct pipe_context;
struct pipe_screen;
struct pipe_resource;
struct pipe_sampler_view;
struct pipe_surface;
struct VideoResource;
struct VideoNodeCtx;

/* ---- 视频处理硬件（RGA3）的表面与寿命 ---- */

/* 作业对一块表面的跟踪槽：作业提交在 ctx 的监视栅栏上，fence 是本作业的值；
 * va、va_size 与 alloc 是普通纹理为它建立的 32 位映射（视频格式资源用
 * VideoResource 的 map_va，这三项为 0）。同一上下文的时间线按提交次序推进，
 * 此后的作业只记更高的值；换到另一份上下文时记新的（旧上下文的作业在拆设备
 * 时另行等）。 */
struct VideoVpHwUse
{
   struct VideoNodeCtx *ctx;
   uint64_t             fence;
   uint64_t             va;
   uint64_t             va_size;
   uint32_t             alloc;
};

/* 一块表面的跟踪只要 ctx 非空且记过栅栏值时才需要等。 */
static inline bool
VideoVpHwWaitNeeded(const struct VideoVpHwUse *use)
{
   return use != NULL && use->ctx != NULL && use->fence != 0;
}

/* 记一次作业：同一上下文只升不降；换了上下文记新的值与新的上下文。 */
static inline void
VideoVpHwTrackUse(struct VideoVpHwUse *use, struct VideoNodeCtx *ctx,
                  uint64_t fence)
{
   if (use == NULL || ctx == NULL || fence == 0)
      return;
   if (use->ctx != ctx || fence > use->fence)
      use->fence = fence;
   use->ctx = ctx;
}

/* 表面不可用的原因（VideoCoreVpHwSurface::why），判定写日志时用。 */
enum VideoCoreVpHwWhy {
   VIDEO_VP_HW_SURF_OK = 0,
   VIDEO_VP_HW_SURF_NO_ALLOC,   /* 没有分配，或分配没有后备 BO */
   VIDEO_VP_HW_SURF_NOT_LINEAR, /* 不是线性，调用方也不要或不能转线性 */
   VIDEO_VP_HW_SURF_NO_MAP,     /* 32 位映射没建起来（没有可用的视频上下文或映射失败） */
   VIDEO_VP_HW_SURF_LEVEL,      /* 视图取的级或层不在资源里 */
};

static inline const char *
VideoCoreVpHwWhyText(uint32_t why)
{
   switch (why) {
   case VIDEO_VP_HW_SURF_NO_ALLOC:   return "no-alloc";
   case VIDEO_VP_HW_SURF_NOT_LINEAR: return "not-linear";
   case VIDEO_VP_HW_SURF_NO_MAP:     return "no-map";
   case VIDEO_VP_HW_SURF_LEVEL:      return "level";
   default:                          return "ok";
   }
}

/* 一块表面在视频处理硬件上的读数：两个平面的 32 位地址、行距、对齐高度、所属
 * 资源的层号与跟踪槽。valid 为假时 why 给出原因；linear 为假时只有 y 地址的
 * 低两位以外内容不可用（RGA3 只读写线性排布）。 */
struct VideoCoreVpHwSurface
{
   bool                    valid;
   uint32_t                va_y;
   uint32_t                va_c;
   uint32_t                stride;
   uint32_t                aligned_height;
   struct VideoResource   *res;
   uint32_t                layer;
   struct VideoVpHwUse    *use;
   bool                    linear;
   uint32_t                why;
};

/* 由视频格式资源的布局填一块表面：map_va 是整份分配的 32 位基址，layer 是层号。
 * va_y 与 va_c 取布局的两个平面偏移（色度偏移按对齐高度算，不能用行距乘高）。
 * 地址超出 32 位时返回 false。 */
static inline bool
VideoVpHwSurfaceFromLayout(const struct VfmtLayout *layout, uint64_t map_va,
                           uint32_t layer, struct VideoCoreVpHwSurface *out)
{
   out->valid = false;
   if (layout == NULL)
      return false;

   const uint64_t base = map_va + (uint64_t)layer * layout->array_stride;
   const uint64_t y = base + layout->plane_offset[0];
   const uint64_t c = base + layout->plane_offset[1];

   if (y > UINT32_MAX || c > UINT32_MAX || layout->row_pitch > UINT32_MAX)
      return false;

   out->va_y = (uint32_t)y;
   out->va_c = (uint32_t)c;
   out->stride = (uint32_t)layout->row_pitch;
   out->aligned_height = layout->aligned_height;
   out->layer = layer;
   out->linear = true;
   out->valid = true;
   return true;
}

/* 由普通纹理的 panfrost 布局填一块表面：offset 是第 0 层第 0 级的偏移，
 * layer_stride 是层距，row_stride 是行距，height 是逻辑高。单平面纹理没有
 * 色度面，va_c 与 va_y 同值。地址超出 32 位时返回 false。 */
static inline bool
VideoVpHwSurfaceFromRaster(uint64_t map_va, uint32_t layer, uint64_t offset,
                           uint64_t layer_stride, uint32_t row_stride,
                           uint32_t height, struct VideoCoreVpHwSurface *out)
{
   out->valid = false;

   const uint64_t y = map_va + (uint64_t)layer * layer_stride + offset;
   if (y > UINT32_MAX)
      return false;

   out->va_y = (uint32_t)y;
   out->va_c = (uint32_t)y;
   out->stride = row_stride;
   out->aligned_height = height;
   out->layer = layer;
   out->linear = true;
   out->valid = true;
   return true;
}

/* ---- 计数 ---- */

/* 一种绘制组合：输入格式、输出格式、哪一趟（调用处的字面量，按指针比）与着色器。
 * 每种组合第一次绘制时写一行。 */
struct VideoCoreVpDrawKey
{
   uint32_t    in_format;
   uint32_t    out_format;
   uint32_t    shader;
   const char *pass;
};

enum { VIDEO_VP_DRAW_KEYS = 32u };

/* 视频处理绘制的拒绝与未生效计数，以及已写过一行的绘制组合：同一原因只写第一行
 * （限频经 d3d10umd_log_slot），之后只计数；入口一侧（格式、几何与状态核对）与
 * 本层（合成器、图层与背景）各加自己的项。
 *
 * 一份计数属于一个调用方，本层不持有进程级的计数：D3D11 一侧用一份进程级的
 * （VideoProcessorBlt.cpp 的 VideoCoreVpCounter，拆设备时写一行合计），D3D9 一侧
 * 每个视频处理对象一份。两种 API 的计数与"只写第一行"互不影响。
 *
 * 并发：本层要求同一份计数的写入方已串行（D3D9 在设备锁内；D3D11 的计数被多台
 * 设备共用，运行时只按设备串行，计数之间可能丢次数，只影响日志的条数）。唯一会
 * 越界的写——绘制组合表的追加——在本层用一把文件内的锁保护。 */
struct VideoCoreVpCounters
{
   unsigned reject_graphics;        /* 屏没有图形能力 */
   unsigned reject_save;            /* pipe 状态保存不了 */
   unsigned reject_compositor;      /* 合成器无法创建 */
   unsigned reject_output;          /* 输出视图或表面不可用 */
   unsigned reject_output_format;   /* 输出格式不在表里 */
   unsigned reject_output_colorspace; /* 输出颜色空间不可用 */
   unsigned reject_alpha_fill;      /* alpha 填充模式或流号不可用 */
   unsigned reject_input;           /* 输入视图、几何或取样尺寸不可用 */
   unsigned reject_input_format;    /* 输入格式不在表里 */
   unsigned reject_input_layers;    /* 输入视图不是一层 */
   unsigned reject_deinterlace;     /* 场序或参考帧数不可用 */
   unsigned reject_colorspace;      /* 输入颜色空间不可用或不能换算 */
   unsigned reject_intermediate;    /* NV12 输出的中间表面无法创建 */
   unsigned reject_layer;           /* 分量视图无法创建、顶点或常量上传失败 */
   unsigned reject_layer_shader;    /* 图层片元着色器无法创建 */
   unsigned not_applied_alpha_fill; /* NV12 输出没有 alpha 通道 */
   unsigned not_applied_bg_colorspace; /* YCbCr 背景按缺省颜色空间换算 */
   /* 视频处理硬件（RGA3）的作业数、每个交 GPU 原因的次数（下标是
    * vcore_rga3_route.h 的原因码；通过的那一项恒为 0）与提交失败的次数
    * （失败之后本设备的路径停用）。 */
   unsigned rga3_jobs;
   unsigned rga3_route[VCORE_RGA3_ROUTE_REASON_COUNT];
   unsigned rga3_submit_failed;
   unsigned drawn_backgrounds;
   unsigned drawn_layers;
   struct VideoCoreVpDrawKey drawn_seen[VIDEO_VP_DRAW_KEYS];
   unsigned                  drawn_seen_count;
};

/* 按一份计数写一行视频处理日志合计。 */
void
VideoCoreVpLogTotals(const struct VideoCoreVpCounters *c);

/* 合计行末尾 RGA3 那一段的文字：` rga3-jobs=<n>`、每个非 0 原因一项
 * ` rga3-<原因短词>=<n>`，提交失败非 0 时再加 ` rga3-submit-failed=<n>`。给合计行
 * 与单测共用；out 至少 256 字节。 */
void
VideoCoreVpRga3TotalsText(const struct VideoCoreVpCounters *c, char *out,
                          size_t size);

/* ---- 一路输入的分量视图 ---- */

/* 三个分量（Y、U、V 或 R、G、B）各一张采样视图：取自哪个平面、哪个通道按
 * VideoProcessorState.h 的 InputChannelsOf，视图把这个通道铺满 x、y、z。第一个
 * 分量的视图在 w 交出格式的 alpha 通道（FormatHasAlpha 为真的格式，alpha 与第一
 * 个分量同在平面 0），没有 alpha 的格式与另两张视图的 w 取 1。视图只含一层一级，
 * 目标按二维数组（着色器按层坐标 0 取样）。
 * tex_width、tex_height 是第一个分量所在纹理这一级的宽高，是取样坐标的分母
 * （NormalizeSourceRect）：解码表面的纹理可以多于内容的行数。 */
struct VideoCoreVpChannels
{
   struct pipe_sampler_view *view[3];
   uint32_t                  tex_width;
   uint32_t                  tex_height;
};

/* 底层类型写明为 int：D3D9Video.h 不包含本头，按不透明枚举声明它。 */
enum VideoCoreVpChannelsResult : int {
   VIDEO_VP_CHANNELS_OK = 0,
   VIDEO_VP_CHANNELS_NO_PLANE,   /* 分量所在的平面没有 pipe 资源 */
   VIDEO_VP_CHANNELS_NO_VIEW,    /* 采样视图无法创建 */
};

/* 建一路输入的三张分量视图。format 是视频处理器格式表的值（VideoProcessorState.h
 * 的 DxgiFormat）；planes 是平面 0 与平面 1 的 pipe 资源（YUY2 的平面 0 传全宽
 * 取样别名 VideoResource::packed422，单平面格式的平面 1 为 NULL）；layer 与
 * level 是视图取的层与级。失败时已建的视图放掉，*out 清零，*failed 写出哪个
 * 分量（0～2）。原因由调用方写。 */
enum VideoCoreVpChannelsResult
VideoCoreVpChannelsCreate(struct pipe_context *pipe, uint32_t format,
                          struct pipe_resource *const planes[2], uint32_t layer,
                          uint32_t level, struct VideoCoreVpChannels *out,
                          uint32_t *failed);

/* 放三张分量视图并清零。 */
void
VideoCoreVpChannelsRelease(struct pipe_context *pipe, struct VideoCoreVpChannels *c);

/* ---- 逐层准备 ---- */

/* 一路输入在绘制时要知道的读数（与 D3D 无关）：格式、视图的逻辑尺寸与分量
 * 视图，以及视频处理硬件要用的一块表面（入口按资源填；不交 RGA3 时为 0）。 */
struct VideoCoreVpInput
{
   uint32_t                          format;
   uint32_t                          width;
   uint32_t                          height;
   const struct VideoCoreVpChannels *channels;
   struct VideoCoreVpHwSurface       hw;
};

/* 一路图层取样坐标的夹取范围：源矩形的两端先按大小排好，再按内缩半个纹素的规则
 * 给出上下界（规则见 VideoFormat.h 的 vfmtSampleClampOf）。
 * 镜像时 PlanLayer 把源矩形的两端对调（VideoProcessorState.h 的 SwapRectEnds），
 * 取样坐标 u 或 v 由大到小沿输出走。夹取范围是取样坐标的一段区间，与取样方向无
 * 关，必须先按大小排好：不排，vfmtSampleClampOf 把交叉的两端当成"不足一个纹素"
 * 的退化矩形，上下界都收到矩形中心，着色器于是每个像素都取同一个纹素——开发板实测
 * vp_mirror 水平镜像整幅一色（每列同色）、垂直镜像每列一色（每行同色）。纯函数。 */
static inline struct VfmtSampleClamp
VideoCoreVpSampleClampOf(const d3d10umd_vidvp::SampleRect &src,
                         uint32_t tex_width, uint32_t tex_height)
{
   const float u0 = src.left < src.right ? src.left : src.right;
   const float u1 = src.left < src.right ? src.right : src.left;
   const float v0 = src.top < src.bottom ? src.top : src.bottom;
   const float v1 = src.top < src.bottom ? src.bottom : src.top;
   return vfmtSampleClampOf(u0, v0, u1, v1, tex_width, tex_height);
}

/* 一路启用的输入在本次绘制里的取值：输入读数、处理器状态与这一路的换算结果。
 * primaries 是原色矩阵（3×3，第四列为 0），只在 color.convert 时用。 */
struct VideoCoreVpLayer
{
   const struct VideoCoreVpInput     *in;
   const d3d10umd_vidvp::StreamState *ss;
   uint32_t                           index;       /* 流号，写日志用 */
   d3d10umd_vidvp::LayerPlan          geom;
   d3d10umd_vidvp::DeinterlacePlan    deint;
   d3d10umd_vidvp::ChromaSampling     chroma;
   float                              alpha;       /* 平面 alpha，未启用为 1.0 */
   bool                               pixel_alpha; /* 每像素 alpha 乘进混合系数 */
   bool                               source_alpha; /* 这一路有 alpha 数据（格式带 alpha 且
                                                       不是 opaque 的一路），alpha 填充
                                                       SOURCE_STREAM 按它取输出 alpha */
   d3d10umd_vidvp::ColorPipeline      color;
   d3d10umd_vidvp::ColorMatrix        primaries;
};

/* 一层的准备结果。 */
enum VideoCoreVpLayerVerdict {
   VIDEO_VP_LAYER_DRAW = 0,
   VIDEO_VP_LAYER_SKIP,          /* 没有目标矩形：不画，也不占一层 */
   VIDEO_VP_LAYER_NO_SIZE,       /* 取样纹理的宽或高为 0 */
   VIDEO_VP_LAYER_GEOMETRY,      /* 源或目标矩形、旋转不可接受（status 取 RectStatus） */
   VIDEO_VP_LAYER_DEINTERLACE,   /* 场序、输出场号或参考帧数（status 取 DeinterlaceStatus） */
   VIDEO_VP_LAYER_COLORSPACE,    /* 颜色空间不可用或不能换算（本层已写原因） */
};

/* 准备一层的入参。output_index 是输出场号（D3D11 的 OutputIndex，D3D9 按样本
 * 时刻选的场号，DXVA-HD 的 OutputIndex）；extra_frames 非 0 表示调用方给了过去
 * 或将来的参考帧，公共层只看它是否为 0，调用方用 VideoProcessorState.h 的
 * DeinterlaceRefFrames 换算（DXVA2 恒为 0）；
 * opaque 为真的一路不让像素 alpha 参与混合（DXVA2 的主流，见
 * VideoProcessorState.h 的 StreamPixelAlpha）。
 *
 * 参考帧不进本结构。判定为 IEP2 时，执行层（VideoCoreDeint.h）先用过去与将来两帧
 * 交一次 IEP2 作业，把这一路的输入换成它输出的逐行帧；随后逐层准备拿到的 in 就是
 * 那一帧，output_index 为 0、extra_frames 为 0，deint 按逐行不处理。退返回 bob 时 in
 * 是调用方原来的输入帧，extra_frames 照样传 0（bob 的场选择与参考帧数无关），场序
 * 与输出帧号取判定结果的 base。逐层准备因此不读、也不核参考帧数组：参考帧只传入
 * IEP2 的作业，不参与绘制。 */
struct VideoCoreVpLayerArgs
{
   const struct VideoCoreVpInput      *in;
   const d3d10umd_vidvp::StreamState  *ss;
   uint32_t                            index;
   const d3d10umd_vidvp::OutputState  *output;
   uint32_t                            out_format;
   uint32_t                            out_width;
   uint32_t                            out_height;
   uint32_t                            output_index;
   uint32_t                            extra_frames;
   bool                                opaque;
};

/* 一路输入准备成绘制层的一层（三个入口同一做法）：几何（源矩形按这一路输入的
 * 逻辑尺寸核、目标矩形按输出表面的逻辑尺寸核、旋转与镜像按流状态）、去隔行、
 * 平面 alpha 与每像素 alpha、颜色管线（输入颜色空间到绘制目标，见 VideoProcessorState.h 的
 * BuildColorPipeline）与色度取样。*status 回几何或去隔行的原因码。颜色空间的
 * 拒绝由本层写一行（计数 reject_colorspace），其余由调用方写。 */
enum VideoCoreVpLayerVerdict
VideoCoreVpPrepareLayer(const struct VideoCoreVpLayerArgs *a,
                        struct VideoCoreVpLayer *out, uint32_t *status,
                        struct VideoCoreVpCounters *counters);

/* ---- 合成器 ---- */

/* 视频处理绘制的合成器：每个设备（D3D11）或每个视频处理对象（D3D9）一份，第一次
 * 绘制时建，拆设备或对象之前放掉。结构在 VideoCoreVp.cpp。 */
struct VideoCoreCompositor;

/* 屏能不能画：要有图形能力（caps.graphics）。不能时写一行原因（计数
 * reject_graphics）并返回 false。screen 为 NULL 时不核。 */
bool
VideoCoreVpScreenOk(const struct pipe_screen *screen,
                    struct VideoCoreVpCounters *counters);

/* *io 为空时建合成器：顶点着色器、状态对象与背景着色器一次建齐，图层着色器与
 * NV12 输出的中间表面在第一次用到时建。建对象不改绑定，不需要保存与还原。
 * counters 记进合成器，之后的绘制把本层的计数记在这里；它的寿命不短于合成器。
 * 失败写一行原因（计数 reject_compositor）并返回 false。 */
bool
VideoCoreVpEnsureCompositor(struct pipe_context *pipe,
                            struct VideoCoreVpCounters *counters,
                            struct VideoCoreCompositor **io);

/* 拆合成器：放图层着色器、中间表面与状态对象。*io 置空。 */
void
VideoCoreVpDestroyCompositor(struct pipe_context *pipe,
                             struct VideoCoreCompositor **io);

/* ---- 一次绘制 ---- */

/* 一次绘制的计划：输出状态与 alpha 填充、背景色（未换算的原值）、输出格式与
 * 尺寸、输出表面的一到两个渲染目标面（NV12 两个）、输出目标矩形（已裁到输出
 * 表面内）、启用的输入（按叠放次序，最下的在前），以及视频处理硬件要写的
 * 输出表面（入口按资源填；不交 RGA3 时为 0）。 */
struct VideoCoreVpBltDesc
{
   const d3d10umd_vidvp::OutputState *output;
   const d3d10umd_vidvp::AlphaPlan   *alpha_fill;
   d3d10umd_vidvp::Color              background;
   uint32_t                           out_format;
   uint32_t                           out_width;
   uint32_t                           out_height;
   struct pipe_surface               *out_surfaces;
   d3d10umd_vidvp::Rect               target;
   const struct VideoCoreVpLayer     *layers;
   uint32_t                           layer_count;
   struct VideoCoreVpHwSurface        out_hw;
};

/* 一次绘制的结果：OK 画完；FAILED 没画成（原因已写，调用方返回 E_FAIL）；
 * INVALID 输出颜色空间不可用（原因已写，调用方返回 E_INVALIDARG）。 */
enum VideoCoreVpBltResult {
   VIDEO_VP_BLT_OK,
   VIDEO_VP_BLT_FAILED,
   VIDEO_VP_BLT_INVALID,
};

/* 本次绘制怎样写输出的 alpha（VideoCoreVpBlt 按它画）：bg_alpha 为真时背景连同
 * alpha 写（取 AlphaPlan 的 alpha 一项），为假时背景只写颜色；fill_layer 不为
 * NULL 时叠完各层后把这一层再画一遍、只写 alpha（alpha 填充 SOURCE_STREAM 且
 * 指定的一路本次画了、带 alpha）。layers 是本次要画的各层。纯函数。 */
struct VideoCoreVpAlphaDraw
{
   bool                           bg_alpha;
   const struct VideoCoreVpLayer *fill_layer;
};

struct VideoCoreVpAlphaDraw
VideoCoreVpAlphaDrawOf(const d3d10umd_vidvp::AlphaPlan &plan,
                       const struct VideoCoreVpLayer *layers, uint32_t layer_count);

/* 按计划画一次。RGB 输出：保存 pipe 状态，在输出目标矩形上画背景，再按次序叠
 * 每一层（平面 alpha 小于 1 或每像素 alpha 参与的一层按 SRC_ALPHA /
 * INV_SRC_ALPHA 混合，片段 alpha 是两者之积；图层只写 RGB，输出的 alpha 由背景按
 * alpha 填充模式写；SOURCE_STREAM 且指定的一路带 alpha 时，叠完各层后把这一路
 * 再画一遍、只写 alpha，见 VideoProcessorState.h 的 ResolveAlphaFill），画完
 * 还原。
 * NV12 输出：同样的背景与各层先合成到与输出目标矩形同尺寸的 RGBA16F 中间表面
 * （与输出同原色、同传输特性的全范围 RGB），再按输出的 YCbCr 矩阵与范围画亮度、
 * 色度两趟。没有启用的输入时只画背景。 */
enum VideoCoreVpBltResult
VideoCoreVpBlt(struct pipe_context *pipe, struct VideoCoreCompositor *comp,
               const struct VideoCoreVpBltDesc *desc);
