/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 内部计算着色器的对外接口（模块文档 rk3588gpu-win/docs/d3d12/commands/dispatch/
 * design.md 的"内部计算着色器"一节）。
 *
 * 十九份内部计算着色器（缓冲 UAV 清除的 clear_buffer、带计数缓冲的间接执行的
 * indirect_count、带计数缓冲的间接光追派发的 indirect_rays_count、查询汇集的
 * query_gather、二值遮挡解析的 query_binary、
 * 10 位解码紧凑面转 P010 的 b10_convert、视频处理的背景 vp_background、一层
 * vp_layer 与输出的 vp_output、谓词解析的 predicate_resolve、视频列表谓词下
 * 按整字拷贝的 video_copy_words、解码直方图的 dec_histogram、视频解码的原生
 * 缓冲按行整字拷贝的 video_copy_rows，以及采样器反馈转码的六份
 * sfb_encode_min_mip、sfb_encode_min_mip_buffer、sfb_encode_mip_used、
 * sfb_decode_min_mip、sfb_decode_min_mip_buffer、sfb_decode_mip_used）的 GLSL
 * 在同目录 internal_shaders/，经
 * internal_shaders/gen_internal_spirv.py 离线编成 SPIR-V，码流存在
 * d3d12_internal_spirv.h。运行时每台设备第一次用到时经后端表的 shader_compile
 * 编一次，拆设备时销毁（d3d12_device.c 的拆除在写未释放行之前调
 * d3d12_internal_shaders_destroy；内部着色器不计入五类未释放计数）。
 *
 * 派发助手给命令入口用：缓冲 UAV 的清除（ClearUnorderedAccessView 的两个
 * DDI）、带计数缓冲的间接执行（ExecuteIndirect）、查询的汇集与二值遮挡的
 * 解析、谓词值的解析（SetPredication），各在命令缓冲里插一次内部着色器的派发。
 * 助手绑内部着色器、
 * 推常量、派发，之后把列表的重绑记账清空（下一次应用的派发重新绑定应用的
 * 着色器）并调根参数状态的作废（推常量同在偏移 0，下一次上传重新写应用的
 * 推常量字）。列表须在录制态：状态核对由调用方的录制入口做过，
 * 助手不再核；后端缺失或失败报列表错误（经 pfnSetCommandListErrorCb，进入
 * 出错态）。
 *
 * 不经 D3D12 命令列表录制的命令缓冲（队列工作线程的 W 专用队列）用
 * d3d12_internal_shader_dispatch_cmdbuf：同样的绑、推、派发，不碰任何列表的
 * 记账与出错态。
 *
 * 文档：D12-CMD-DISP
 */

#ifndef D3D12_INTERNAL_SHADER_H
#define D3D12_INTERNAL_SHADER_H

#include "d3d12_adapter.h"

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 结构 d3d12_cmd_list 定义在 d3d12_cmd_list.h，结构 d3d12_device 定义在
 * d3d12_device.h；按不透明指针传，本头不包含它们。 */
struct d3d12_cmd_list;
struct d3d12_device;

/* 推常量写给计算阶段：取值等于 VkShaderStageFlagBits 的
 * VK_SHADER_STAGE_COMPUTE_BIT（d3d12_cmd_root.c 的 D3D12_ROOT_STAGE_COMPUTE
 * 同值）。相等经真后端的派发用例实证：内部着色器与应用的根参数走同一条
 * cmd_push_root。 */
#define D3D12_INTERNAL_STAGE_COMPUTE 0x00000020u

/* 一份内部着色器的下标，按 d3d12_internal_shader.c 里描述表的次序。
 * d3d12_internal_shader_dispatch_cmdbuf 的调用方按它选着色器。 */
enum d3d12_internal_shader_kind {
   D3D12_INTERNAL_SHADER_CLEAR,
   D3D12_INTERNAL_SHADER_INDIRECT_COUNT,
   D3D12_INTERNAL_SHADER_QUERY_GATHER,
   D3D12_INTERNAL_SHADER_QUERY_BINARY,
   D3D12_INTERNAL_SHADER_B10_CONVERT,
   D3D12_INTERNAL_SHADER_VP_BACKGROUND,
   D3D12_INTERNAL_SHADER_VP_LAYER,
   D3D12_INTERNAL_SHADER_VP_OUTPUT,
   D3D12_INTERNAL_SHADER_PREDICATE_RESOLVE,
   D3D12_INTERNAL_SHADER_VIDEO_COPY_WORDS,
   D3D12_INTERNAL_SHADER_DEC_HISTOGRAM,
   D3D12_INTERNAL_SHADER_VIDEO_COPY_ROWS,
   D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP,
   D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP_BUFFER,
   D3D12_INTERNAL_SHADER_SFB_ENCODE_MIP_USED,
   D3D12_INTERNAL_SHADER_SFB_DECODE_MIN_MIP,
   D3D12_INTERNAL_SHADER_SFB_DECODE_MIN_MIP_BUFFER,
   D3D12_INTERNAL_SHADER_SFB_DECODE_MIP_USED,
   D3D12_INTERNAL_SHADER_INDIRECT_RAYS_COUNT,
   D3D12_INTERNAL_SHADER_COUNT
};

/* 采样器反馈转码的六份着色器在 enum d3d12_internal_shader_kind 里的首项与末项
 * 号，派发助手 d3d12_internal_shader_dispatch_sfb 只收这六个下标。 */
#define D3D12_INTERNAL_SHADER_SFB_FIRST D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP
#define D3D12_INTERNAL_SHADER_SFB_LAST D3D12_INTERNAL_SHADER_SFB_DECODE_MIP_USED

/* 六份之后还排着 D3D12_INTERNAL_SHADER_INDIRECT_RAYS_COUNT：新的一份追加在
 * 枚举末尾，采样器反馈转码这一段不再是最后一段。 */

/* ---- 推常量块 ------------------------------------------------------------- */

/* clear_buffer 的推常量块，与 internal_shaders/clear_buffer.comp 的
 * push_constant 块逐字段一致（生成的码流里各成员的偏移在
 * d3d12_internal_spirv.h，本结构由单测对照码流核对）：
 *
 * - word_unit：重复字图案，按 32 位字给出。元素 1、2 字节的图案由调用方先拼
 *   成 4 字节字（一个元素占不满一个字时按元素值填满整个字），元素 8、12、16
 *   字节的按字节序打包成 2、3、4 个字。
 * - pattern_words：图案的字数，1～4。
 * - phase0：首个触碰字（i = 0）的图案相位；第 i 个触碰字的图案值是
 *   word_unit[(phase0 + i) % pattern_words]。相位相对视图的元素流对齐：
 *   元素 4、8、12、16 字节时取（首字序号 - 视图首字序号）% pattern_words，
 *   元素 1、2 字节的图案整字相同，取 0。
 * - word_count：触碰的字数，≥ 1。
 * - head_bytes：首字开头保留（不清）的字节数，0～3；clear 的字节区间不是
 *   4 字节对齐时大于 0。
 * - tail_bytes：末字结尾保留的字节数，0～3；同一字既是首字又是末字时
 *   head_bytes + tail_bytes ≤ 4。
 * - dst：首个触碰字的 GPU 地址（4 字节对齐），指着目的缓冲里 word_count 个
 *   连续字的第一个。 */
struct d3d12_internal_clear_push {
   uint32_t word_unit[4];
   uint32_t pattern_words;
   uint32_t phase0;
   uint32_t word_count;
   uint32_t head_bytes;
   uint32_t tail_bytes;
   /* GLSL 的指针成员要 8 字节对齐，这里按同样的布局垫一个字。 */
   uint32_t pad;
   uint64_t dst;
};

/* indirect_count 的推常量块，与 internal_shaders/indirect_count.comp 的
 * push_constant 块逐字段一致：
 *
 * - params：参数缓冲首条命令的 GPU 地址（D3D12DDI_EXECUTE_INDIRECT 的
 *   pArgumentBuffer 起始处）。
 * - dst：目的缓冲的 GPU 地址（命令池的临时缓冲里放得下
 *   max_commands * 12 字节的区间）。
 * - count：计数所在的 GPU 地址（D3D12DDI_EXECUTE_INDIRECT 的
 *   pCountBuffer，一个 32 位计数）。
 * - stride_words：命令步长，按 32 位字计（D3D12 的 ByteStride 按 4 字节
 *   对齐，除以 4）。
 * - max_commands：最多展开的条数（ExecuteIndirect 的 MaxCommandCount）。 */
struct d3d12_internal_indirect_push {
   uint64_t params;
   uint64_t dst;
   uint64_t count;
   uint32_t stride_words;
   uint32_t max_commands;
};

/* 推常量块与 GLSL 一致的编译期核对：偏移按 GLSL 的 std430 布局。 */
static_assert(offsetof(struct d3d12_internal_clear_push, word_unit) == 0 &&
                 offsetof(struct d3d12_internal_clear_push, pattern_words) == 16 &&
                 offsetof(struct d3d12_internal_clear_push, phase0) == 20 &&
                 offsetof(struct d3d12_internal_clear_push, word_count) == 24 &&
                 offsetof(struct d3d12_internal_clear_push, head_bytes) == 28 &&
                 offsetof(struct d3d12_internal_clear_push, tail_bytes) == 32 &&
                 offsetof(struct d3d12_internal_clear_push, dst) == 40,
              "d3d12_internal_clear_push must match clear_buffer.comp");
static_assert(sizeof(struct d3d12_internal_clear_push) == 48,
              "d3d12_internal_clear_push must be 48 bytes");
static_assert(offsetof(struct d3d12_internal_indirect_push, params) == 0 &&
                 offsetof(struct d3d12_internal_indirect_push, dst) == 8 &&
                 offsetof(struct d3d12_internal_indirect_push, count) == 16 &&
                 offsetof(struct d3d12_internal_indirect_push, stride_words) == 24 &&
                 offsetof(struct d3d12_internal_indirect_push, max_commands) == 28,
              "d3d12_internal_indirect_push must match indirect_count.comp");
static_assert(sizeof(struct d3d12_internal_indirect_push) == 32,
              "d3d12_internal_indirect_push must be 32 bytes");

/* query_gather 的推常量块，与 internal_shaders/query_gather.comp 的
 * push_constant 块逐字段一致：
 *
 * - results：各段结果的 GPU 地址，每段一项结果的 field_count 个 uint64（命令池
 *   临时缓冲里由 cmd_copy_query_results 按"一项结果的字节数"复制进来）。一次
 *   派发只覆盖一个堆，各段按该堆的字段数紧接排列。
 * - entries：汇集表的 GPU 地址，每项见下面的 struct
 *   d3d12_internal_query_gather_entry。表的项号从这一堆的第一项起。
 * - heap：堆缓冲的 GPU 地址（遮挡堆建堆时的 Count × 8 字节，流输出统计堆的
 *   Count × 16 字节），一项结果的 field_count 个 uint64。
 * - entry_count：汇集表的项数，即参与汇集的线程数。
 * - field_count：一项结果的字段数：遮挡与二值遮挡 1（样本数），流输出统计 2
 *   （NumPrimitivesWritten、PrimitivesStorageNeeded）。着色器把 0 按 1 算。 */
struct d3d12_internal_query_gather_push {
   uint64_t results;
   uint64_t entries;
   uint64_t heap;
   uint32_t entry_count;
   uint32_t field_count;
};

/* 汇集表的一项，与 internal_shaders/query_gather.comp 的 GatherEntry 逐字段
 * 一致：
 *
 * - dst_index：目的下标，写进堆缓冲的第 dst_index 项。
 * - first：该项的第一个结果号（results 里的下标）。
 * - count：该项的结果个数，≥ 1；各份结果求和后覆盖写进 heap[dst_index]。
 * - pad：补足 16 字节的末字，调用方填 0。 */
struct d3d12_internal_query_gather_entry {
   uint32_t dst_index;
   uint32_t first;
   uint32_t count;
   uint32_t pad;
};

/* query_binary 的推常量块，与 internal_shaders/query_binary.comp 的
 * push_constant 块逐字段一致：
 *
 * - src：源地址，遮挡堆缓冲里首个要解析的项（一项 uint64 的样本数）。
 * - dst：目的地址，应用的目的缓冲里首个写出的项（一项 uint64，0 或 1）。
 * - count：解析的项数，即参与归一的线程数。 */
struct d3d12_internal_query_binary_push {
   uint64_t src;
   uint64_t dst;
   uint32_t count;
};

/* b10_convert 的推常量块，与 internal_shaders/b10_convert.comp 的
 * push_constant 块逐字段一致：
 *
 * - src：紧凑平面这一趟（亮度或色度）第一个样本组的 GPU 地址；行距按 256 对齐，
 *   行起点因此按 4 字节对齐。
 * - dst：P010 平面这一趟第一个样本组的 GPU 地址。
 * - src_stride：紧凑平面一行的字节数（dst_stride 是 P010 平面一行的字节数）。
 * - samples：每行的样本数。亮度为宽，色度为宽（Cb、Cr 交错，一个样本一项）。
 * - rows：行数。亮度为高，色度为高 / 2。
 * - src_bits：源位深，8 或 10。8 位源的紧凑面一个样本一个字节（值左移 8 写入
 *   P010），10 位源按"一行 4 个样本 5 字节"的位串拆包（值左移 6）。 */
struct d3d12_internal_b10_push {
   uint64_t src;
   uint64_t dst;
   uint32_t src_stride;
   uint32_t dst_stride;
   uint32_t samples;
   uint32_t rows;
   uint32_t src_bits;
};

/* 后四份推常量块与汇集表一项的编译期核对（clear 与 indirect_count 在上面）。
 * 偏移按 GLSL 的 std430 布局。 */
static_assert(offsetof(struct d3d12_internal_query_gather_push, results) == 0 &&
                 offsetof(struct d3d12_internal_query_gather_push, entries) == 8 &&
                 offsetof(struct d3d12_internal_query_gather_push, heap) == 16 &&
                 offsetof(struct d3d12_internal_query_gather_push, entry_count) == 24 &&
                 offsetof(struct d3d12_internal_query_gather_push, field_count) == 28,
              "d3d12_internal_query_gather_push must match query_gather.comp");
static_assert(sizeof(struct d3d12_internal_query_gather_push) == 32,
              "d3d12_internal_query_gather_push must be 32 bytes");
static_assert(offsetof(struct d3d12_internal_query_gather_entry, dst_index) == 0 &&
                 offsetof(struct d3d12_internal_query_gather_entry, first) == 4 &&
                 offsetof(struct d3d12_internal_query_gather_entry, count) == 8 &&
                 offsetof(struct d3d12_internal_query_gather_entry, pad) == 12,
              "d3d12_internal_query_gather_entry must match query_gather.comp");
static_assert(sizeof(struct d3d12_internal_query_gather_entry) == 16,
              "d3d12_internal_query_gather_entry must be 16 bytes");
static_assert(offsetof(struct d3d12_internal_query_binary_push, src) == 0 &&
                 offsetof(struct d3d12_internal_query_binary_push, dst) == 8 &&
                 offsetof(struct d3d12_internal_query_binary_push, count) == 16,
              "d3d12_internal_query_binary_push must match query_binary.comp");
static_assert(sizeof(struct d3d12_internal_query_binary_push) == 24,
              "d3d12_internal_query_binary_push must be 24 bytes");
static_assert(offsetof(struct d3d12_internal_b10_push, src) == 0 &&
                 offsetof(struct d3d12_internal_b10_push, dst) == 8 &&
                 offsetof(struct d3d12_internal_b10_push, src_stride) == 16 &&
                 offsetof(struct d3d12_internal_b10_push, dst_stride) == 20 &&
                 offsetof(struct d3d12_internal_b10_push, samples) == 24 &&
                 offsetof(struct d3d12_internal_b10_push, rows) == 28 &&
                 offsetof(struct d3d12_internal_b10_push, src_bits) == 32,
              "d3d12_internal_b10_push must match b10_convert.comp");
static_assert(sizeof(struct d3d12_internal_b10_push) == 40,
              "d3d12_internal_b10_push must be 40 bytes");

/* 视频处理三份着色器共用的推常量块，与 internal_shaders/vp_background.comp、
 * vp_layer.comp、vp_output.comp 的 push_constant 块逐字段一致：只放参数块的地址
 * 与趟别（每趟 16 字节），参数本身在参数块里（结构由
 * d3d12_video_vp_rules.h 的静态断言锁住）。
 *
 * - params：参数块的 GPU 地址（16 字节对齐）。背景与输出两趟指向
 *   struct d3d12_video_vp_output_params，层一趟指向
 *   struct d3d12_video_vp_layer_params（超过推常量常见的 128 字节下限，放进
 *   命令池的临时缓冲）。
 * - pass：趟别，取 d3d12_video_vp_rules.h 的 enum d3d12_video_vp_pass。
 * - pad：补足 16 字节，调用方填 0。 */
struct d3d12_internal_vp_push {
   uint64_t params;
   uint32_t pass;
   uint32_t pad;
};

static_assert(offsetof(struct d3d12_internal_vp_push, params) == 0 &&
                 offsetof(struct d3d12_internal_vp_push, pass) == 8 &&
                 offsetof(struct d3d12_internal_vp_push, pad) == 12,
              "d3d12_internal_vp_push must match the vp shaders");
static_assert(sizeof(struct d3d12_internal_vp_push) == 16,
              "d3d12_internal_vp_push must be 16 bytes");

/* predicate_resolve 的推常量块，与 internal_shaders/predicate_resolve.comp 的
 * push_constant 块逐字段一致：
 *
 * - src：应用谓词缓冲里那个 64 位值的 GPU 地址，8 字节对齐。
 * - dst：命令池临时缓冲里写解析结果的位置，4 字节对齐；0 表示其后的命令不执行，
 *   1 表示执行。
 * - invert：0 对应 D3D12_PREDICATION_OP_EQUAL_ZERO，非 0 对应
 *   NOT_EQUAL_ZERO。
 * - pad：补足 6 个双字，调用方填 0（GLSL 的块到 invert 为止，20 字节）。 */
struct d3d12_internal_predicate_push {
   uint64_t src;
   uint64_t dst;
   uint32_t invert;
   uint32_t pad;
};

static_assert(offsetof(struct d3d12_internal_predicate_push, src) == 0 &&
                 offsetof(struct d3d12_internal_predicate_push, dst) == 8 &&
                 offsetof(struct d3d12_internal_predicate_push, invert) == 16 &&
                 offsetof(struct d3d12_internal_predicate_push, pad) == 20,
              "d3d12_internal_predicate_push must match "
              "predicate_resolve.comp");
static_assert(sizeof(struct d3d12_internal_predicate_push) == 24,
              "d3d12_internal_predicate_push must be 24 bytes");

/* video_copy_words 的推常量块，与 internal_shaders/video_copy_words.comp 的
 * push_constant 块逐字段一致：
 *
 * - src：源首字的 GPU 地址，4 字节对齐。
 * - dst：目的首字的 GPU 地址，4 字节对齐。
 * - words：拷贝的字数，1 起；组数取 (words,1,1)（着色器每组一个线程），字节数
 *   向上取整到 4 的倍数由调用方按 d3d12_video_aux_copy_words 算出。 */
struct d3d12_internal_video_copy_push {
   uint64_t src;
   uint64_t dst;
   uint32_t words;
};

static_assert(offsetof(struct d3d12_internal_video_copy_push, src) == 0 &&
                 offsetof(struct d3d12_internal_video_copy_push, dst) == 8 &&
                 offsetof(struct d3d12_internal_video_copy_push, words) == 16,
              "d3d12_internal_video_copy_push must match "
              "video_copy_words.comp");
static_assert(sizeof(struct d3d12_internal_video_copy_push) == 24,
              "d3d12_internal_video_copy_push must be 24 bytes");

/* dec_histogram 的推常量块，与 internal_shaders/dec_histogram.comp 的
 * push_constant 块逐字段一致：
 *
 * - src：这一个分量的可见区里第一个样本的 GPU 地址。亮度是平面 0 的起点；色度
 *   是平面 1 的起点（Cb、Cr 交错），V 的地址再后移 sample_bytes。
 * - dst：应用给这个分量的 256 个 32 位计数（1024 字节），指着它的 Offset。
 * - pitch：源一行的字节数（行距按 256 对齐）。
 * - width、height：可见区的样本列数与行数。亮度取解码宽高，色度各取一半。
 * - mode：0 清零（只有一组 64 个调用参加），1 累计（一个调用一个样本）。
 * - sample_bytes：一个样本的字节数，NV12 为 1，P010 为 2。
 * - sample_stride：相邻样本的字节数，亮度同 sample_bytes，色度为它的两倍。
 * - shift：样本右移的位数，NV12 为 0，P010 为 8（P010 存的是 v10 << 6）。
 * - bins：分箱数，只收 256；其它值时着色器不写（防御）。 */
struct d3d12_internal_dec_hist_push {
   uint64_t src;
   uint64_t dst;
   uint32_t pitch;
   uint32_t width;
   uint32_t height;
   uint32_t mode;
   uint32_t sample_bytes;
   uint32_t sample_stride;
   uint32_t shift;
   uint32_t bins;
};

static_assert(offsetof(struct d3d12_internal_dec_hist_push, src) == 0 &&
                 offsetof(struct d3d12_internal_dec_hist_push, dst) == 8 &&
                 offsetof(struct d3d12_internal_dec_hist_push, pitch) == 16 &&
                 offsetof(struct d3d12_internal_dec_hist_push, width) == 20 &&
                 offsetof(struct d3d12_internal_dec_hist_push, height) == 24 &&
                 offsetof(struct d3d12_internal_dec_hist_push, mode) == 28 &&
                 offsetof(struct d3d12_internal_dec_hist_push,
                          sample_bytes) == 32 &&
                 offsetof(struct d3d12_internal_dec_hist_push,
                          sample_stride) == 36 &&
                 offsetof(struct d3d12_internal_dec_hist_push, shift) == 40 &&
                 offsetof(struct d3d12_internal_dec_hist_push, bins) == 44,
              "d3d12_internal_dec_hist_push must match dec_histogram.comp");
static_assert(sizeof(struct d3d12_internal_dec_hist_push) == 48,
              "d3d12_internal_dec_hist_push must be 48 bytes");
/* video_copy_rows 的推常量块，与 internal_shaders/video_copy_rows.comp 的
 * push_constant 块逐字段一致。一趟派发拷一个矩形的字：第 (x, y) 个调用在
 * x < row_words 且 y < rows 时写 dst[y × dst_pitch / 4 + x]。调用方派发两趟
 * （亮度、色度），组数取 (ceil(row_words / 64), rows, 1)：
 *
 * - src：本趟第一行第一个字的 GPU 地址，4 字节对齐。
 * - dst：本趟目的第一行第一个字的 GPU 地址，4 字节对齐。
 * - src_pitch：源行距，字节，4 的倍数（原生布局的行距是宏块宽 × 16）。
 * - dst_pitch：目的行距，字节，4 的倍数（视频纹理的行距按 256 对齐）。
 * - row_words：每行拷贝的字数，1 起；每行多搬的 0～3 字节落在两边的行距余量里。
 * - rows：行数，1 起。 */
struct d3d12_internal_video_copy_rows_push {
   uint64_t src;
   uint64_t dst;
   uint32_t src_pitch;
   uint32_t dst_pitch;
   uint32_t row_words;
   uint32_t rows;
};

static_assert(offsetof(struct d3d12_internal_video_copy_rows_push, src) == 0 &&
                 offsetof(struct d3d12_internal_video_copy_rows_push, dst) == 8 &&
                 offsetof(struct d3d12_internal_video_copy_rows_push,
                          src_pitch) == 16 &&
                 offsetof(struct d3d12_internal_video_copy_rows_push,
                          dst_pitch) == 20 &&
                 offsetof(struct d3d12_internal_video_copy_rows_push,
                          row_words) == 24 &&
                 offsetof(struct d3d12_internal_video_copy_rows_push, rows) == 28,
              "d3d12_internal_video_copy_rows_push must match "
              "video_copy_rows.comp");
static_assert(sizeof(struct d3d12_internal_video_copy_rows_push) == 32,
              "d3d12_internal_video_copy_rows_push must be 32 bytes");

/* ---- 采样器反馈转码 ---------------------------------------------------------- */

/* 采样器反馈转码的六份着色器（sfb_encode_min_mip、sfb_encode_min_mip_buffer、
 * sfb_encode_mip_used、sfb_decode_min_mip、sfb_decode_min_mip_buffer 与
 * sfb_decode_mip_used）共用两套推常量块与一种一端绑定，字段含义见
 * internal_shaders/sfb_common.glsl 与模块文档 rk3588gpu-win/docs/d3d12/advanced/
 * sampler-feedback/。六份都是 8×8 个调用的工作组：一个调用转码一个纹素，组数
 * 由派发助手按解码宽高与层数算。
 *
 * 一端是图像时给存储视图的 32 字节硬件描述（struct d3d12_image_view_descs 的
 * storage，由纹理视图缓存建出，随资源存活）；一端是缓冲时给缓冲的 GPU 地址，
 * 着色器按缓冲引用读写，一个纹素一个字节、一行是推常量的宽（D3D12 的缓冲转码
 * 资源按字节计）。两端至少有一端是图像：反馈图一定在场，六份着色器至少要读写
 * 它。
 */

/* 一端给图像的描述字节数。与 d3d12_device.h 的 D3D12_IMAGE_VIEW_DESC_BYTES
 * 相等，由 d3d12_internal_shader.c 的编译期断言核对（本头不包含
 * d3d12_device.h：设备结构按不透明指针传）。 */
#define D3D12_INTERNAL_SFB_DESC_BYTES 32u

/* 一次转码的一端。图像一端的描述是调用方从视图缓存取出的那一份的副本，助手把
 * 两端的两份描述写进命令池的临时缓冲，登记成第 0 套的外部描述符集；缓冲一端
 * 的地址由助手写进推常量的源/目的地址字段。 */
struct d3d12_internal_sfb_target {
   /* 图像一端的存储视图描述（D3D12_INTERNAL_SFB_DESC_BYTES 字节）；这一端是
    * 缓冲时为空。 */
   const uint8_t *image_desc;
   /* 缓冲一端的 GPU 地址，4 字节对齐；这一端是图像时为 0。 */
   uint64_t buffer_address;
};

/* 编码一趟（MinMip 的图像源与缓冲源、MipRegionUsed 的一级）的推常量块，与
 * internal_shaders/sfb_common.glsl 的编码块逐字段一致：
 *
 * - src_x、src_y：源矩形在解码坐标系里的起点，按纹素计。
 * - dst_x、dst_y：目的矩形在反馈图像素坐标系里的起点，按纹素计。
 * - width、height：本趟的宽高，按解码纹素计；缓冲一端一个纹素一个字节，一行
 *   也是 width 个字节。
 * - src_mip：编码的源 mip。存储视图只覆盖一级，源级由调用方建视图时选定，本趟
 *   不读它。
 * - dst_mip：编码的目的 mip，决定写进反馈图纹素的哪 4 位（0～15）。
 * - src_buffer：源为缓冲时的 GPU 地址（一个纹素一个字节，紧密排列）；源为图像
 *   时为 0，由派发助手填。 */
struct d3d12_internal_sfb_encode_push {
   int32_t src_x;
   int32_t src_y;
   int32_t dst_x;
   int32_t dst_y;
   int32_t width;
   int32_t height;
   int32_t src_mip;
   int32_t dst_mip;
   uint64_t src_buffer;
};

/* 解码一趟（MinMip 解到图像与缓冲、MipRegionUsed 解到图像）的推常量块，与
 * internal_shaders/sfb_common.glsl 的解码块逐字段一致：
 *
 * - src_x、src_y：源矩形在解码坐标系里的起点。
 * - dst_x、dst_y：目的矩形在解码坐标系里的起点（解码目的与源同一坐标系）。
 * - width、height：本趟解码的宽高，按纹素计；缓冲一端一个纹素一个字节，一行
 *   也是 width 个字节，整趟覆盖 width × height 字节。
 * - paired_width、paired_height：配对纹理的宽高，解码按它把 0 级的足迹扩到
 *   更粗的 mip。
 * - inv_paired_width、inv_paired_height：配对宽高的倒数。
 * - inv_feedback_width、inv_feedback_height：反馈图填充宽高的倒数。
 * - feedback_width、feedback_height：反馈图的填充宽高，取四邻时钳位用。
 * - mip_levels、mip_level：配对纹理的 mip 数与这一趟解码的级（MinMip 只用
 *   mip_levels 作扫描上界，MipRegionUsed 用 mip_level）。
 * - dst_buffer：目的为缓冲时的 GPU 地址（一个纹素一个字节，紧密排列）；目的为
 *   图像时为 0，由派发助手填。 */
struct d3d12_internal_sfb_decode_push {
   int32_t src_x;
   int32_t src_y;
   int32_t dst_x;
   int32_t dst_y;
   int32_t width;
   int32_t height;
   int32_t paired_width;
   int32_t paired_height;
   float inv_paired_width;
   float inv_paired_height;
   float inv_feedback_width;
   float inv_feedback_height;
   int32_t feedback_width;
   int32_t feedback_height;
   int32_t mip_levels;
   int32_t mip_level;
   uint64_t dst_buffer;
};

static_assert(offsetof(struct d3d12_internal_sfb_encode_push, src_x) == 0 &&
                 offsetof(struct d3d12_internal_sfb_encode_push, src_y) == 4 &&
                 offsetof(struct d3d12_internal_sfb_encode_push, dst_x) == 8 &&
                 offsetof(struct d3d12_internal_sfb_encode_push, dst_y) == 12 &&
                 offsetof(struct d3d12_internal_sfb_encode_push, width) == 16 &&
                 offsetof(struct d3d12_internal_sfb_encode_push, height) == 20 &&
                 offsetof(struct d3d12_internal_sfb_encode_push, src_mip) == 24 &&
                 offsetof(struct d3d12_internal_sfb_encode_push, dst_mip) == 28 &&
                 offsetof(struct d3d12_internal_sfb_encode_push, src_buffer) == 32,
              "d3d12_internal_sfb_encode_push must match the sfb encode block");
static_assert(sizeof(struct d3d12_internal_sfb_encode_push) == 40,
              "d3d12_internal_sfb_encode_push must be 40 bytes");
static_assert(offsetof(struct d3d12_internal_sfb_decode_push, src_x) == 0 &&
                 offsetof(struct d3d12_internal_sfb_decode_push, src_y) == 4 &&
                 offsetof(struct d3d12_internal_sfb_decode_push, dst_x) == 8 &&
                 offsetof(struct d3d12_internal_sfb_decode_push, dst_y) == 12 &&
                 offsetof(struct d3d12_internal_sfb_decode_push, width) == 16 &&
                 offsetof(struct d3d12_internal_sfb_decode_push, height) == 20 &&
                 offsetof(struct d3d12_internal_sfb_decode_push, paired_width) == 24 &&
                 offsetof(struct d3d12_internal_sfb_decode_push,
                          paired_height) == 28 &&
                 offsetof(struct d3d12_internal_sfb_decode_push,
                          inv_paired_width) == 32 &&
                 offsetof(struct d3d12_internal_sfb_decode_push,
                          inv_paired_height) == 36 &&
                 offsetof(struct d3d12_internal_sfb_decode_push,
                          inv_feedback_width) == 40 &&
                 offsetof(struct d3d12_internal_sfb_decode_push,
                          inv_feedback_height) == 44 &&
                 offsetof(struct d3d12_internal_sfb_decode_push,
                          feedback_width) == 48 &&
                 offsetof(struct d3d12_internal_sfb_decode_push,
                          feedback_height) == 52 &&
                 offsetof(struct d3d12_internal_sfb_decode_push, mip_levels) == 56 &&
                 offsetof(struct d3d12_internal_sfb_decode_push, mip_level) == 60 &&
                 offsetof(struct d3d12_internal_sfb_decode_push, dst_buffer) == 64,
              "d3d12_internal_sfb_decode_push must match the sfb decode block");
static_assert(sizeof(struct d3d12_internal_sfb_decode_push) == 72,
              "d3d12_internal_sfb_decode_push must be 72 bytes");

/* ---- 派发助手 -------------------------------------------------------------- */

/* 按线程数算工作组数（四份 GLSL 的线性化同一公式：x 维排满后再进 y 维，
 * 每组 64 个线程）。可用范围是 1 到 UINT32_MAX：四份 GLSL 用 32 位 uint
 * 线性化线程号，再多的线程号会回绕。threads 为 0 或超过 UINT32_MAX 时回
 * 假；其余回真并写 *out_x 与 *out_y。 */
bool
d3d12_internal_shader_groups(uint64_t threads, uint32_t *out_x, uint32_t *out_y);

/* clear_buffer 的派发：写 word_count 个字（线程数 = word_count，组数由调用方
 * 经 d3d12_internal_shader_groups 算出后传入）。成功返回 S_OK；编译或后端失败
 * 报列表错误（出错态）并把失败折成 E_FAIL 或后端的 HRESULT 回来。push 为空
 * 或组数为 0 是调用方的错误：写一行原因、返回 E_INVALIDARG，不动列表状态。 */
HRESULT
d3d12_internal_shader_dispatch_clear(D3D12DDI_HCOMMANDLIST hCommandList,
                                     struct d3d12_cmd_list *list,
                                     struct d3d12_device *dev, void *cmdbuf,
                                     const char *entry,
                                     const struct d3d12_internal_clear_push *push,
                                     uint32_t groups_x, uint32_t groups_y);

/* indirect_count 的派发：展开 max_commands 条参数（线程数 = max_commands，
 * 组数同上）。返回值与错误回报同上。 */
HRESULT
d3d12_internal_shader_dispatch_indirect_count(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_cmd_list *list,
   struct d3d12_device *dev, void *cmdbuf, const char *entry,
   const struct d3d12_internal_indirect_push *push, uint32_t groups_x,
   uint32_t groups_y);

/* indirect_rays_count 的派发：按计数把前 min(计数, max_commands) 条光追派发参数
 * 整份（104 字节、26 个 32 位字）复制成连续的 104 字节，其余条写 0（线程数 =
 * max_commands，组数同上）。推常量块与 indirect_count 是同一个
 * struct d3d12_internal_indirect_push（stride_words 是签名步长 / 4）。返回值与
 * 错误回报同上。 */
HRESULT
d3d12_internal_shader_dispatch_indirect_rays_count(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_cmd_list *list,
   struct d3d12_device *dev, void *cmdbuf, const char *entry,
   const struct d3d12_internal_indirect_push *push, uint32_t groups_x,
   uint32_t groups_y);

/* query_gather 的派发：汇集 entry_count 项，每项按 push 里的 field_count 个
 * 字段求和（线程数 = entry_count，组数同上）。返回值与错误回报同上。 */
HRESULT
d3d12_internal_shader_dispatch_query_gather(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_cmd_list *list,
   struct d3d12_device *dev, void *cmdbuf, const char *entry,
   const struct d3d12_internal_query_gather_push *push, uint32_t groups_x,
   uint32_t groups_y);

/* query_binary 的派发：归一 count 项（线程数 = count，组数同上）。返回值与
 * 错误回报同上。 */
HRESULT
d3d12_internal_shader_dispatch_query_binary(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_cmd_list *list,
   struct d3d12_device *dev, void *cmdbuf, const char *entry,
   const struct d3d12_internal_query_binary_push *push, uint32_t groups_x,
   uint32_t groups_y);

/* predicate_resolve 的派发：解析一个 64 位谓词值（一个线程，一个工作组）。
 * 返回值与错误回报同上；push 为空或入口名为空是调用方的错误：写一行原因、
 * 返回 E_INVALIDARG，不动列表状态。 */
HRESULT
d3d12_internal_shader_dispatch_predicate_resolve(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_cmd_list *list,
   struct d3d12_device *dev, void *cmdbuf, const char *entry,
   const struct d3d12_internal_predicate_push *push);

/* 采样器反馈转码六份着色器的派发：which 是 D3D12_INTERNAL_SHADER_SFB_FIRST 到
 * D3D12_INTERNAL_SHADER_SFB_LAST 之间的一个下标，push 指向
 * struct d3d12_internal_sfb_encode_push 或 struct d3d12_internal_sfb_decode_push
 * （push_bytes 是它的字节数），width、height 是本趟的解码宽高、layers 是层数。
 * src 与 dst 是转码的两端，至少一端是图像。
 *
 * 次序：按解码宽高把组数算成 ((width + 7) / 8, (height + 7) / 8, layers)；有图像
 * 一端时从命令池的临时缓冲取 64 字节（32 字节对齐）写两端的两份存储视图描述，
 * 经 cmd_update_buffer 把它们写进 GPU 内存、再录一条传输写→计算读的屏障，接着
 * 经 heap_set_create 登记成第 0 套的外部描述符集、经 cmd_bind_heap_sets 绑上；
 * 然后绑内部着色器、推常量、派发；最后拆掉这个外部描述符集（它的描述在临时
 * 缓冲里，随命令池复位回收，GPU 在派发时从那里读）。整串成功之后与其它内部
 * 派发助手一样清重绑记账并作废根参数状态。
 *
 * 返回与错误回报同其它派发助手：编译或后端失败报列表错误并把失败折成 E_FAIL
 * 或后端的 HRESULT 回来；参数不合法（which 不在六项之内、push 为空、
 * push_bytes 与那一套结构不符、宽高或层数为 0、任一组数超过 65535、两端都为空
 * 或都是缓冲、图像一端的描述为空）写一行原因、返回 E_INVALIDARG，不动列表状态。 */
HRESULT
d3d12_internal_shader_dispatch_sfb(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_cmd_list *list,
   struct d3d12_device *dev, void *cmdbuf, const char *entry,
   enum d3d12_internal_shader_kind which, const void *push,
   uint32_t push_bytes, uint32_t width, uint32_t height, uint32_t layers,
   const struct d3d12_internal_sfb_target *src,
   const struct d3d12_internal_sfb_target *dst);

/* 在命令缓冲 cmdbuf 上绑 which 号内部计算着色器、推 push（push_bytes 字节，
 * 4 的倍数）、派发 groups_x × groups_y × 1 个工作组。不碰任何命令列表的记账：
 * 给不经 D3D12 命令列表录制的命令缓冲（W 专用队列、视频处理列表的内部派发）用。
 * 成功返回 S_OK；着色器取不到或后端失败写一行原因并返回 E_FAIL 或后端的 HRESULT。
 * push 为空、push_bytes 不是 4 的倍数、组数为 0 或 which 越界是调用方的错误：
 * 写一行原因、返回 E_INVALIDARG。 */
HRESULT
d3d12_internal_shader_dispatch_cmdbuf(struct d3d12_device *dev, void *cmdbuf,
                                      unsigned which, const void *push,
                                      uint32_t push_bytes, uint32_t groups_x,
                                      uint32_t groups_y);

/* 预先编译 which 号内部计算着色器（已编译过时立即回真）。编译可能要数秒（视频
 * 处理的背景、层、输出三份在开发板上合计约 8～11 秒），给在应用线程上、不持任何
 * 视频锁的入口调用，避免第一次派发落在持堆锁的工作线程上。编译成功回真；设备为空、which 越界、后端缺编译入口或编译失败写一行原因
 * 回假，下一次用到时再试。 */
bool
d3d12_internal_shader_prepare(struct d3d12_device *dev, unsigned which);

/* ---- 拆设备---------------------------------------------------------------- */

/* 销毁一台设备的内部计算着色器（编译过几份销毁几份），从设备登记表里除名。
 * d3d12_device_destroy 在拆 PanVK 一侧之前调用：着色器对象建在内部逻辑设备
 * 上，必须早于逻辑设备销毁；没编译过时什么也不做。 */
void
d3d12_internal_shaders_destroy(struct d3d12_device *dev);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_INTERNAL_SHADER_H */
