/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频处理器对象的对外接口（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 处理器只存描述：输出描述一份、输入描述 D3D12_VIDEO_VP_MAX_STREAMS 份（1～8
 * 路），视频特性版本 37 以上时每路另存一份查找表配置。不建 GPU 对象，私有区一
 * 次给足：pfnCalcPrivateVideoProcessorSize 回对象的大小，pfnCreateVideoProcessor
 * 在运行时给的私有内存里就地构造，创建时清成零值。每帧的参数在录制时换算并录进
 * 处理列表背后的命令缓冲，处理器不存常量块（PROCESSOR_SIZE 能力仍答 0）。
 *
 * 每帧的换算（描述与一帧的参数换成两份参数块）在 d3d12_video_vp_state.cpp，
 * 平面信息与绘图计划的结构也在这里声明。每帧的核对、换算与录制在
 * d3d12_video_vp_record.c，分流接入点在 d3d12_video_vp_route.c。
 * 建参核对次序与原因短词在 d3d12_video_vp_rules.h；格式对、颜色空间、尺寸与
 * 立体两级的判定由 d3d12_video_process_pair_check 给出，能力回答与建处理器都调
 * 它，回答与核对不会各写一份。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_VP_H
#define D3D12_VIDEO_VP_H

#include "d3d12_adapter.h"
#include "d3d12_video_lut_rules.h"
#include "d3d12_video_vp_rules.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 处理器对象的魔数，取 "VPRC" 的 ASCII 值。 */
#define D3D12_VIDEO_PROCESSOR_MAGIC 0x43525056u

/* 输入描述的最大路数：与 C 外壳 vcore_c_vp_get_caps 的 max_input_streams
 * （PROCESS_MAX_INPUT_STREAMS 的回答）同值，私有区按它一次给足，不按路数变长。
 * 建参核对拿能力回答的上限逐项比对，二者不同时按能力回答拒绝。 */
#define D3D12_VIDEO_VP_MAX_STREAMS 8u

/* 处理器对象。magic 是上面那个魔数；stream_count 是建参的路数（1～8）；output
 * 与 streams 是运行时给的描述的副本（streams 只用前 stream_count 份）。lut 是
 * 视频特性版本 37 以上每路的查找表配置（同一版本才有的 ConfigurationLUT）；
 * 版本 30 的建参没有这一项，八份全 0。 */
struct d3d12_cmd_list;
struct d3d12_device;
struct d3d12_video_exec;
struct d3d12_vp_hw_seg;
struct d3d12_vp_iep2_session;

struct d3d12_video_processor {
   uint32_t magic;
   uint32_t stream_count;
   D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 output;
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 streams
      [D3D12_VIDEO_VP_MAX_STREAMS];
   struct d3d12_video_lut_config_view lut[D3D12_VIDEO_VP_MAX_STREAMS];
   /* 本处理器上的 RGA3 硬件停用标志与按原因去重的首次日志掩码（录制与执行
    * 共用这一份对象状态）。 */
   int32_t rga3_disabled;
   int32_t rga3_log_mask;
   int32_t rga3_route_fail_mask;
   int32_t rga3_build_fail_mask;
   /* IEP2 去隔行硬件段按原因去重的首次日志掩码。 */
   int32_t iep2_log_mask;
   /* 每路按需建立的 IEP2 去隔行会话（未启用 CUSTOM 的流保持 NULL）。 */
   struct d3d12_vp_iep2_session *iep2_sessions[D3D12_VIDEO_VP_MAX_STREAMS];
};

/* 视频特性版本 37 以上设备视频表的 2 项：建参大小与建（收 _0106 版参数）。
 * 原型照 WDK 头 D3D12DDI_DEVICE_FUNCS_VIDEO_0106 的成员类型。 */
SIZE_T APIENTRY
d3d12_video_vp_calc_private_size_0106(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106 *pArgs);

HRESULT APIENTRY
d3d12_video_vp_create_0106(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106 *pArgs,
   D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor);

/* 把 DDI 的 ConfigurationLUT 填进核对视图（d3d12_video_lut_rules.h 的字段与
 * DDI 结构同名同序）。建立入口与 PROCESSOR_SIZE2 的回答共用。 */
void
d3d12_video_vp_lut_view(struct d3d12_video_lut_config_view *view,
                        const D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_0111_0
                           *lut);

/* 一路查找表配置与这一路颜色空间的一致性核对（建立入口与 PROCESSOR_SIZE2 的
 * 回答同一来源）。CUSTOM 时必须开 ENABLE（原因 color-space），开了之后按
 * d3d12_video_lut_config_check 的次序核；其余颜色空间必须不带任何位（原因
 * lut-flags：定义了颜色空间的流走既有的颜色管线）。通过返回 1；拒绝返回 0，
 * *why 置原因短词，value 写那一项的取值文字，供拒绝行使用。 */
int
d3d12_video_vp_lut_stream_check(
   uint32_t color_space, const struct d3d12_video_lut_config_view *lut,
   const char **why, char *value, size_t value_size);

/* 走查找表复合级的一路在格式对判定里的输入一侧：输入格式取三维表的格式
 * （Format3DLUT），输入颜色空间取 ColorSpace3DLUTOutput；该空间是 YCbCr 时
 * 输入格式改取 AYUV 作类型核对。一维表与三维表的格式是同一组五种 RGB 格式，
 * 间隔曲线固定 DXGI_FORMAT_R16_FLOAT；拿表的格式配 YCbCr 空间会被共用判定
 * 判成类型不符。共用者是类 52 的能力回答（d3d12_video_caps.c）与 _0106 建
 * 处理器（d3d12_video_vp.c）；类 53 的 PROCESSOR_SIZE2 只调
 * d3d12_video_vp_lut_stream_check，不判格式对。出参是
 * d3d12_video_process_pair_check 的输入格式与输入颜色空间。 */
void
d3d12_video_lut_pair_input(uint32_t format3d, uint32_t color_space3d_out,
                           uint32_t *in_format, uint32_t *in_color_space);

/* 设备视频表的 3 项：建参大小、建、拆。原型照 WDK 头
 * D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 的成员类型（建与建参大小 _0072、拆
 * _0021）。 */
SIZE_T APIENTRY
d3d12_video_vp_calc_private_size(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0072 *pArgs);

HRESULT APIENTRY
d3d12_video_vp_create(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0072 *pArgs,
   D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor);

void APIENTRY
d3d12_video_vp_destroy(D3D12DDI_HDEVICE hDrvDevice,
                       D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor);

/* ---- 每帧的换算与录制之间的接口 ---------------------------------------------- */

/* 一个平面的取用信息，由录制入口按资源布局（NV12、P010 经
 * d3d12_video_res_layout_get，其余格式经纹理对象交回的偏移、行距与布局类别）填：
 *   gpu_va  平面起点的设备地址（已加层号与平面偏移；非线性时是暂存缓冲的地址）；
 *   pitch   一行的字节数；
 *   width   平面的纹素宽；height 平面的纹素高（含对齐出来的行）；
 *   rows    有内容的行数（bob 按场取行用；为 0 时按 height 处理）；
 *   linear  1 可按地址直接读写，0 须经暂存缓冲（只出现在 RGB 纹理上）。
 * 两平面格式用平面 0 与平面 1，其余格式只用平面 0；平面 2 保留为 0。 */
struct d3d12_video_vp_plane {
   uint64_t gpu_va;
   uint32_t pitch;
   uint32_t width;
   uint32_t height;
   float rows;
   int linear;
};

/* 一个面（一路输入或输出一侧）的三个平面。 */
struct d3d12_video_vp_planes {
   struct d3d12_video_vp_plane plane[3];
};

/* 一路本帧走查找表复合级时换算一侧要的三项。enabled 为 0 表示这一路没有复合级
 * （参数块不填、解码半按输入描述构造）；enabled 非 0 时解码半按复合级之后的
 * 值构造：颜色空间取 color_space_out（ColorSpace3DLUTOutput），格式取
 * format_3d（Format3DLUT），二者经 d3d12_video_lut_pair_input 换成核对用的
 * 一对（该空间是 YCbCr 时格式取 AYUV）。输入流自己的格式不参与：NV12 输入配
 * RGB 的输出空间时，若按 NV12 核类型会被判成不符并退回格式缺省的 YCbCr 解码。
 * 色度取样位置取 upsampled_chroma（UpsampledChromaInput）。录制入口按每帧的
 * LUTMode 填，帧入口 _0043 传 NULL。 */
struct d3d12_video_vp_lut_frame {
   uint32_t enabled;
   uint32_t color_space_out;
   uint32_t format_3d;
   uint32_t upsampled_chroma;
};

/* 一路不画的原因（struct d3d12_video_vp_layer_plan 的 status）。 */
enum d3d12_video_vp_layer_status {
   D3D12_VIDEO_VP_LAYER_DRAWN = 0,
   /* 源矩形为空（长或宽为 0）：这一路不画，不算错误。 */
   D3D12_VIDEO_VP_LAYER_SOURCE_RECT_EMPTY = 1,
   /* 目标矩形整块落在输出面之外：这一路不画，不算错误。 */
   D3D12_VIDEO_VP_LAYER_OFF_OUTPUT = 2,
   /* 目标矩形与输出目标矩形不相交：这一路不画，不算错误。 */
   D3D12_VIDEO_VP_LAYER_NO_OVERLAP = 3
};

/* 一路的绘制计划。clip 是这一路在中间缓冲坐标里的裁剪框（左与上闭、右与下开），
 * 只对画了的一路有意义；录制入口按它算派发的工作组数与裁剪。 */
struct d3d12_video_vp_layer_plan {
   uint32_t status;
   uint32_t clip[4];
};

/* 换算失败的原因（struct d3d12_video_vp_plan 的 status）。 */
enum d3d12_video_vp_build_status {
   D3D12_VIDEO_VP_BUILD_OK = 0,
   /* 颜色空间不可用（保留值、表外值）或传输特性不能换算（HLG）。 */
   D3D12_VIDEO_VP_BUILD_COLOR_SPACE = 1,
   /* 源矩形反向或超出输入面。 */
   D3D12_VIDEO_VP_BUILD_SOURCE_RECT = 2,
   /* 目标矩形反向或为空。 */
   D3D12_VIDEO_VP_BUILD_DEST_RECT = 3,
   /* 输出目标矩形不能用：换算一侧在反向、为空或整块落在输出面之外时回这一项。
    * 录制入口按这一项整帧不录，列表仍可继续录后续帧：写一行说明、不置列表
    * 出错，这一帧没有命令。 */
   D3D12_VIDEO_VP_BUILD_TARGET_RECT = 4,
   /* 格式不在格式表里。 */
   D3D12_VIDEO_VP_BUILD_FORMAT = 5,
   /* 朝向不在 0～7。 */
   D3D12_VIDEO_VP_BUILD_ORIENTATION = 6,
   /* 去隔行（场类型或输出帧号）不可用。 */
   D3D12_VIDEO_VP_BUILD_DEINTERLACE = 7,
   /* alpha 填充的指定流号超出路数。 */
   D3D12_VIDEO_VP_BUILD_ALPHA_FILL = 8,
   /* 本次的路数与处理器描述的路数不符。 */
   D3D12_VIDEO_VP_BUILD_STREAM_COUNT = 9
};

/* 原因在输出一侧时 struct d3d12_video_vp_plan 的 bad_stream 取
 * D3D12_VIDEO_VP_STREAM_OUTPUT；该常量同样供每帧核对使用，定义在
 * d3d12_video_vp_rules.h。 */

/* 一帧的换算结果：输出目标矩形、每路的绘制计划与失败原因。录制入口按
 * target_* 分配中间缓冲、按每路的 status 决定画不画、按 alpha_stream 决定要不要
 * 再派一趟只写 alpha 的层。layer 只有前 stream_count 项有效（本次的路数），其余
 * 为 0。 */
struct d3d12_video_vp_plan {
   uint32_t status;      /* enum d3d12_video_vp_build_status */
   uint32_t bad_stream;  /* 失败所在的路；输出一侧为 D3D12_VIDEO_VP_STREAM_OUTPUT */
   uint32_t target_x;    /* 输出目标矩形在输出面里的原点与尺寸 */
   uint32_t target_y;
   uint32_t target_width;
   uint32_t target_height;
   int32_t alpha_stream; /* SOURCE_STREAM 指定的流号；不走这一模式时为 -1 */
   struct d3d12_video_vp_layer_plan layer[D3D12_VIDEO_VP_MAX_STREAMS];
};

/* 把处理器描述与一帧的参数换成两份参数块（实现在 d3d12_video_vp_state.cpp，
 * C++；颜色、几何、alpha、滤镜与色度的每个数都取 VideoProcessorState.h 的函数）：
 *   proc   建处理器时存下的描述（流数、格式、颜色空间、尺寸范围、滤镜位、alpha
 *          填充模式）；
 *   out    这一帧的输出参数（输出面、目标矩形）；
 *   in     这一帧的 n 路输入参数（纹理、源与目标矩形、朝向、场类型、滤镜取值、
 *          alpha 混合）；
 *   n      本次的路数，须等于 proc->stream_count；
 *   planes 共 n + 1 项：前 n 项是各路输入的三个平面，最后一项是输出的平面
 *          （NV12 输出的平面 1 是色度，其余输出只用平面 0）。
 * 层参数块按输入次序填进 layer[0..n-1]；输出的两份参数块填进 output。中间缓冲的
 * 两个地址（layer[].inter_addr 与 output->inter_addr）、两处行距与层参数块的
 * lut_params 不在本函数填，录制入口分配缓冲之后按同一块缓冲补上。失败时把
 * plan->status 与 plan->bad_stream 置成原因，两份参数块的内容不作保证；成功时
 * status 为 D3D12_VIDEO_VP_BUILD_OK。录制入口在 plan->status 不为 OK 时按原因拒绝
 * 这一帧，原因行由它写（本函数只在颜色空间回落与平面 alpha 越界时各写一次说明）。
 * 本入口给没有查找表一项的帧用（解码时转换与 _0043 入口），等价于 lut 传 NULL 的
 * d3d12_video_vp_build_params_lut。 */
int
d3d12_video_vp_build_params(
   const struct d3d12_video_processor *proc,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, uint32_t n,
   const struct d3d12_video_vp_planes *planes,
   struct d3d12_video_vp_layer_params *layer,
   struct d3d12_video_vp_output_params *output,
   struct d3d12_video_vp_plan *plan);

/* 同上，多一个每路的查找表项（lut 为 n 项，可为 NULL）。走复合级的一路在解码半
 * 上用 lut[i] 的两个颜色空间（见 struct d3d12_video_vp_lut_frame）。 */
int
d3d12_video_vp_build_params_lut(
   const struct d3d12_video_processor *proc,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, uint32_t n,
   const struct d3d12_video_vp_lut_frame *lut,
   const struct d3d12_video_vp_planes *planes,
   struct d3d12_video_vp_layer_params *layer,
   struct d3d12_video_vp_output_params *output,
   struct d3d12_video_vp_plan *plan);

/* 每帧核对用的路数上限与本文件的对象容量同值（规则头不包含本头，关系在这里
 * 锁住）。 */
static_assert(D3D12_VIDEO_VP_FRAME_MAX_STREAMS == D3D12_VIDEO_VP_MAX_STREAMS,
              "the frame check holds as many streams as the processor object");

/* ---- 处理列表的录制与分流 ---------------------------------------------------- */

/* 录制入口：pfnProcessFrame（处理列表背后是 3D 列表对象，P1）。次序：录制态
 * 核对 → 每帧核对 → 每路的查找表核对 → 分流 → 取平面信息 → 换算 → 分配临时
 * 缓冲（含查找表的暂存）→ 录派发与屏障 → 关键行。核对或换算失败时列表进入出错
 * 态并写一行原因；目标矩形整块落在输出面之外时整帧不录、写一行说明、不置出错。
 * 实现在 d3d12_video_vp_record.c。
 *
 * 两个入口共用同一个核心：_0043 版（视频特性 30）没有查找表一项，核心的 lut 传
 * NULL；_0106 版（版本 44）把每路的 LUTMode 交给核心，核心逐帧核对配置与三张表
 * 的资源、把表拷进命令分配器的临时缓冲、填每路的查找表参数块。 */
void APIENTRY
d3d12_video_vp_process_frame(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *pOutputParameters,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *pInputStreamParameters,
   UINT NumInputStreams);

void APIENTRY
d3d12_video_vp_process_frame_0106(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *pOutputParameters,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106 *pInputStreamParameters,
   UINT NumInputStreams);

/* 一路的分流去向。本包只返回 PANVK（本驱动的计算路径）；RGA3 与 IEP2 一路的
 * 写单者加别的取值与它自己的录制入口。实现在 d3d12_video_vp_route.c。 */
enum d3d12_video_vp_route {
   D3D12_VIDEO_VP_ROUTE_PANVK = 0,
   D3D12_VIDEO_VP_ROUTE_RGA3 = 1,
};

/* 分流接入点：录制入口在每帧核对、查找表核对与取平面信息之后调一次。
 * dev 与 proc 是所属设备与处理器，out、in、n 与 planes 是这一帧的输入输出与
 * 平面布局，lut_composite 为真表示本帧有流启用了查找表复合级（必须走 PanVK）。
 * *why 交出选这一路的说明，始终非空。 */
enum d3d12_video_vp_route
d3d12_video_vp_route_of(
   struct d3d12_device *dev, struct d3d12_video_processor *proc,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, UINT n,
   const struct d3d12_video_vp_planes *planes, bool lut_composite,
   const char **why);

/* 录制阶段由 d3d12_vp_rga3.c 调用公共层的只读入口，与上面签名同口，供分流
 * 入口直接转调。 */
enum d3d12_video_vp_route
d3d12_vp_rga3_route_check(
   struct d3d12_device *dev, struct d3d12_video_processor *proc,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, UINT n,
   const struct d3d12_video_vp_planes *planes, bool lut_composite,
   const char **why);

/* RGA3 硬件段开启：把中立帧描述（基址清 0）与表面句柄、面内偏移打包进段记录，
 * 并调 d3d12_vp_hw_seg_begin 切出后备命令缓冲。 */
HRESULT
d3d12_video_vp_rga3_seg_begin(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_device *dev,
   struct d3d12_video_processor *proc,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, UINT n,
   const struct d3d12_video_vp_planes *planes, void **out_cmdbuf);

/* 同尺寸 NV12 到 NV12 的内部 bob 去隔行录制入口：在指定的命令缓冲上把源平面
 * src 按给定的场 field（0 顶场、1 底场）写入目标平面 dst；参数块与中间缓冲均
 * 从命令池临时缓冲分配，各趟通过既有派发入口录制。失败按后端失败处理并返回 0，
 * 成功返回 1。 */
int
d3d12_video_vp_record_bob(struct d3d12_cmd_list *list,
                          D3D12DDI_HCOMMANDLIST hCommandList,
                          struct d3d12_device *dev, void *cmdbuf,
                          const struct d3d12_video_vp_planes *src, int field,
                          const struct d3d12_video_vp_planes *dst);

/* IEP2 硬件段随命令缓冲保存的一路录制参数：当前帧与两张参考帧资源句柄及子资源
 * 下标、场序、输出帧号与输入流标志；处理器指针与流尺寸由段头及会话持有。 */
struct d3d12_vp_iep2_rec {
   uint32_t stream;
   uint32_t width;
   uint32_t height;
   D3D12DDI_HRESOURCE cur_res;
   uint32_t cur_subresource;
   D3D12DDI_HRESOURCE past_res;
   uint32_t past_subresource;
   D3D12DDI_HRESOURCE future_res;
   uint32_t future_subresource;
   uint32_t field_order;
   uint32_t output_index;
   uint32_t flags;
};

/* IEP2 硬件段开启、执行与执行表登记入口（实现在 d3d12_vp_iep2.c 与
 * d3d12_vp_hw.c）。前端库的录制经视频子表的 iep2_seg_begin 调段开启
 * （d3d12_video_backend.h），不点名直调；执行表回调只在 d3d12_vp_hw.c 按地址登记，
 * 无 PanVK 档不登记，其余调用点不引入未定义符号。 */
HRESULT
d3d12_video_vp_iep2_seg_begin(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_video_processor *proc,
   uint32_t stream, uint32_t width, uint32_t height,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *arg,
   uint32_t field_order, uint32_t past_index, uint32_t future_index,
   void **out_cmdbuf);

HRESULT
d3d12_vp_iep2_run(struct d3d12_video_exec *ex, const struct d3d12_vp_hw_seg *s);

void
d3d12_vp_hw_iep2_register(void);

/* 输入输出样本的格式对判定（实现在 d3d12_video_caps.c，PROCESS_SUPPORT 的
 * 回答与建处理器的核对都用它）：输入格式可作输入、输出格式可作输出、两侧都不
 * 是立体、两侧颜色空间与各自格式的类型相符、宽高在 1～D3D12_VIDEO_PROCESS_MAX_
 * SIZE。stereo 非 0 表示要求立体（PROCESS_SUPPORT 的输入或输出立体格式不是
 * MONO，建处理器时的每路立体格式）。通过返回 1、*why 置 NULL；拒绝返回 0、*why 置
 * 原因短词 "input-format"、"output-format"、"stereo"、"color-space"、"size"
 * （与能力回答的原因行同字）。 */
int
d3d12_video_process_pair_check(uint32_t in_format, uint32_t in_color_space,
                               uint32_t out_format, uint32_t out_color_space,
                               uint32_t width, uint32_t height, int stereo,
                               const char **why);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VIDEO_VP_H */
