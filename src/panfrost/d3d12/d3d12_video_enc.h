/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 编码器与编码器堆的对外接口（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 设备视频表（D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0）的编码六项在本模块实现：
 *   - pfnCalcPrivateVideoEncoderSize、pfnCreateVideoEncoder、pfnDestroyVideoEncoder
 *     （_0082_0）：编码器对象仅保存建时核过的配置，不分配显存；
 *   - pfnCalcPrivateVideoEncoderHeapSize、pfnCreateVideoEncoderHeap、
 *     pfnDestroyVideoEncoderHeap（_0080_2）：编码器堆对象保存分辨率清单副本与
 *     驱动自有内部块（H.264 四块，HEVC 三块）。
 *
 * 驱动内部块（输入副本面、H.264 的 POC 类型 2 暂存两半、元数据暂存、临时重建帧区
 * 与 ROI 配置块）各由一块嵌入式堆交出三个视图：
 *   - d3d12_heap_create_embedded：kmod 分配一块 L0、写合并、专放缓冲的内存，
 *     映射一次并清零，映射保持到拆堆；
 *   - d3d12_heap_video_va32：将该分配映射到 4 GiB 以下的 32 位视频地址（写表
 *     中的输入、暂存与临时重建帧地址均取自此处）；
 *   - d3d12_heap_whole_buffer：在整块分配上创建 VkBuffer，供伴随段缓冲拷贝
 *     （后端表的 cmd_copy_buffer）使用，随堆销毁一起释放。
 * 内部堆对象就地放在编码器堆对象私有内存的后半段（按 16 字节对齐），因此堆对象
 * 的私有内存大小由 pfnCalcPrivateVideoEncoderHeapSize 按编码标准计算：H.264 为
 * 四块（多一块 POC 类型 2 暂存），HEVC 为三块。
 *
 * 本包的其余划分：EncodeFrame 与 ResolveEncoderOutputMetadata 的录制在本头与同名
 * .c 中（一条编码记录、输入直读判定与码率参数换算的纯函数，编码器对象上的码率
 * 状态，解析的一段伴随段拷贝）；一帧编码的执行在 d3d12_video_enc_exec.c；能力答复
 * 在 d3d12_video_caps.c。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_ENC_H
#define D3D12_VIDEO_ENC_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "d3d12_video_aux.h"
#include "d3d12_video_enc_layout.h"
#include "d3d12_video_enc_rules.h"
#include "d3d12_video_res.h"
#include "d3d12_video_enc_map.h"

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;

/* 编码器对象与编码器堆对象：字段在 d3d12_video_enc.c，本文件只声明标记名。 */
struct d3d12_video_enc;
struct d3d12_video_enc_heap;

/* 一块驱动内部块（编码器堆的输入副本面，或 H.264 POC 类型 2 暂存的一半）。
 *   - h_heap：内嵌的堆对象句柄，pDrvPrivate 指向编码器堆对象私有内存里的存储；
 *   - cpu：CPU 映射，保持到拆堆（暂存的那一半要读编码核写进来的片）；
 *   - va32：32 位视频地址，写表里的输入、暂存与重建帧地址用它；
 *   - buffer：整块 VkBuffer（伴随段的缓冲拷贝的源或目的）；
 *   - requested_bytes：建时申请、也是布局函数算出的字节数；
 *   - allocated_bytes：内核按 64 KiB 取整后的分配大小，拷贝不得越过它。
 * 没有建出时六项全 0（h_heap.pDrvPrivate 为空）。H.264 的暂存块是两半合在一块：
 * 前半从 cpu 起，后半从 cpu 加输入副本面的字节数（heap_input_layout 的
 * face_bytes）起。 */
struct d3d12_video_enc_block {
   D3D12DDI_HHEAP h_heap;
   void *cpu;
   uint64_t va32;
   void *buffer;
   uint64_t requested_bytes;
   uint64_t allocated_bytes;
};

/* ---- 编码器 ---------------------------------------------------------------- */

/* pfnCalcPrivateVideoEncoderSize。编码器对象不依赖建参数的大小，pArgs 为空时
 * 写一行原因并返回 0。 */
SIZE_T APIENTRY
d3d12_video_enc_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 *pArgs);

/* 编码器对象的私有内存字节数（单测按它分配，也核对 pfnCalc 的回答）。 */
SIZE_T
d3d12_video_enc_private_size(void);

/*
 * pfnCreateVideoEncoder。hEncoder.pDrvPrivate 是运行时给的私有内存，失败路径上
 * 已清零（运行时随后调 pfnDestroyVideoEncoder 时什么也不做）。
 *
 * 核对次序固定，第一处不过即返回 E_INVALIDARG 并写一行对象、字段与取值：
 *   1. 设备、私有内存与 pArgs 非空；NodeMask 只收 0 与 1；Flags 只收 NONE。
 *   2. 编码标准只收 H.264 与 HEVC（AV1 等返回 E_INVALIDARG）。
 *   3. profile 描述与编码标准相符（DataSize 与指针）；该档支持与否由第 6 步的
 *      ps 判，这里不另列档位。
 *   4. InputFormat 只收 NV12。
 *   5. MaxMotionEstimationPrecision 只收 MAXIMUM 与 QUARTER_PIXEL（VEPU580 的
 *      运动矢量按四分之一像素；FULL_PIXEL、HALF_PIXEL 与表外取值返回 E_INVALIDARG）。
 *   6. 编解码配置的 DataSize 与指针与编码标准相符，再按编码库的
 *      venc_d3d12_h264_ps / venc_d3d12_hevc_ps 判 profile 与配置（GOP 与 level
 *      填一组库收的取值，只为调用判定；GOP 在每帧的序列控制里、level 在堆上，
 *      录制与建堆时再核）。
 *   7. 该标准有能力：门槛取自 d3d12_video_rules.h 的 d3d12_video_classes_judge
 *      （按视频事实填一个判定输入，两个编码开关字段都填本标准的开关），否则回
 *      E_INVALIDARG，原因行写出这个开关名。
 *
 * 通过后把配置记进对象（后续的录制按它换算外部参数集）并写一行建成行。
 */
HRESULT APIENTRY
d3d12_video_enc_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 *pArgs,
   D3D12DDI_HVIDEOENCODER_0080 hEncoder);

/* pfnDestroyVideoEncoder。清魔数并写一行销毁行；空句柄与没有建出的对象只写一行
 * 原因，不改变任何计数（编码器与编码器堆不进设备的未释放计数，与查询堆同一
 * 口径）。 */
void APIENTRY
d3d12_video_enc_destroy(D3D12DDI_HDEVICE hDevice,
                        D3D12DDI_HVIDEOENCODER_0080 hEncoder);

/* ---- 编码器堆 -------------------------------------------------------------- */

/* pfnCalcPrivateVideoEncoderHeapSize。大小 = 对象头 + 按编码标准确定的内部堆对象
 * 存储（H.264 四份、HEVC 三份，每份按 16 字节对齐）；pArgs 为空或编码标准不在
 * 两种以内时返回三份的存储（创建时的核对会拒绝），不写日志。 */
SIZE_T APIENTRY
d3d12_video_enc_heap_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 *pArgs);

/* 编码器堆对象的私有内存字节数（单测按此分配与核对）；按编码标准返回 H.264 与
 * HEVC 两种取值。 */
SIZE_T
d3d12_video_enc_heap_private_size(unsigned codec);

/*
 * pfnCreateVideoEncoderHeap。先核设备、私有内存与 pArgs 非空，NodeMask 仅接受
 * 0 与 1；堆描述其余各项经 d3d12_video_enc_rule_heap 核对（与第 39 类
 * ENCODER_HEAP_SIZE 同一函数，同一输入同一结论）：
 *   - 编码标准仅接受 H.264 与 HEVC，Flags 仅接受 NONE；
 *   - profile、level 与 tier 的描述与标准相符，并经编码库核对；
 *   - 分辨率清单恰好一项（本驱动不报 RESOLUTION_RECONFIGURATION_AVAILABLE），
 *     这一项经编码库的布局函数核对（64×64～4096×2304、均为偶数、行距可按 256
 *     对齐容纳）；
 *   - 请求的级别容纳得下这一项的帧大小与边长（帧率、码率不在堆描述里，不核）。
 * 然后核该标准具备能力：门槛取自 d3d12_video_classes_judge，按堆的编码标准核对
 * 对应的开关。
 * 建堆不核 InputFormat 与运动估计精度：这两项仅在建编码器的参数中给出。
 * 随后按清单唯一一项计算输入布局、重建帧布局、ROI 配置块布局与 L0 堆总容量
 * （d3d12_video_enc_heap_bytes），依次创建内部块：输入副本面一块、H.264 的 POC
 * 类型 2 暂存一块（两半：编码核写前半，改写后的片放后半）、元数据暂存与临时重建帧
 * 区一块（16 * 4096 + recon.total_bytes）、ROI 配置块一块（两槽，每槽的基础块与
 * QP 块各按 4096 取整）。任一步失败时按相反次序销毁已建块、释放清单副本，返回失败
 * 的 HRESULT（内存不足返回 E_OUTOFMEMORY，其余返回 E_INVALIDARG）并记录原因。
 *
 * 重建帧一片的布局按这一项计算后存入对象，供后续录制核对资源的每片字节数。
 */
HRESULT APIENTRY
d3d12_video_enc_heap_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 *pArgs,
   D3D12DDI_HVIDEOENCODERHEAP_0080 hHeap);

/* pfnDestroyVideoEncoderHeap。先拆内部块（解除 32 位映射、拆整块 VkBuffer 与
 * 分配），再释放分辨率清单的副本，最后清魔数并写一行销毁行。空句柄与没有建出
 * 的对象只写一行原因。 */
void APIENTRY
d3d12_video_enc_heap_destroy(D3D12DDI_HDEVICE hDevice,
                             D3D12DDI_HVIDEOENCODERHEAP_0080 hHeap);

/* ---- 只读查询（供录制、执行与单测使用） ------------------------------------ */

/* 对象是否已经建出（成功返回过 S_OK）。空指针返回 false。 */
bool
d3d12_video_enc_is_created(const struct d3d12_video_enc *enc);

bool
d3d12_video_enc_heap_is_created(const struct d3d12_video_enc_heap *heap);

/* 建时收下的编码标准（D3D12_VIDEO_ENC_CODEC_* 的取值）与 profile（D3D12 的
 * profile 枚举值，见 VENC_D3D12_*）。没有建出时返回 0。 */
unsigned
d3d12_video_enc_codec(const struct d3d12_video_enc *enc);

unsigned
d3d12_video_enc_profile(const struct d3d12_video_enc *enc);

/* 编码器记下的配置模板：H.264 一侧的 GOP 字段填的是库收的占位值，录制时按每帧
 * 的序列控制改写；其它字段与建时相同。不是该标准或没有建出时返回 NULL。 */
const VENC_D3D12_H264_CONFIG *
d3d12_video_enc_h264_config(const struct d3d12_video_enc *enc);

const VENC_D3D12_HEVC_CONFIG *
d3d12_video_enc_hevc_config(const struct d3d12_video_enc *enc);

/* 编码器堆的编码标准、profile、level 与 HEVC 的 tier。没有建出时返回 0。 */
unsigned
d3d12_video_enc_heap_codec(const struct d3d12_video_enc_heap *heap);

unsigned
d3d12_video_enc_heap_profile(const struct d3d12_video_enc_heap *heap);

unsigned
d3d12_video_enc_heap_level(const struct d3d12_video_enc_heap *heap);

unsigned
d3d12_video_enc_heap_tier(const struct d3d12_video_enc_heap *heap);

/* 分辨率清单的副本（录制时核 PictureTargetResolution 在清单里）与它的项数；
 * 第 index 项越界时返回 0 与 0。 */
unsigned
d3d12_video_enc_heap_resolution_count(const struct d3d12_video_enc_heap *heap);

bool
d3d12_video_enc_heap_resolution(const struct d3d12_video_enc_heap *heap,
                                unsigned index, unsigned *width,
                                unsigned *height);

/* 块大小与重建帧布局所按的一项（清单只收一项，即第 0 项）。没有建出时回假。 */
bool
d3d12_video_enc_heap_max_resolution(const struct d3d12_video_enc_heap *heap,
                                    unsigned *width, unsigned *height);

/* 输入副本面、H.264 POC 类型 2 暂存与元数据暂存（HEVC 的 POC 类型 2 为空块，
 * h_heap.pDrvPrivate 为空）。元数据暂存块前 16 槽每槽 4096 字节（录制时取一槽，
 * 工作线程将一帧的不透明元数据写入，伴随段再从该槽拷入应用的元数据缓冲），其后紧接
 * 一份 recon.total_bytes 的临时重建帧区。 */
const struct d3d12_video_enc_block *
d3d12_video_enc_heap_input_block(const struct d3d12_video_enc_heap *heap);

const struct d3d12_video_enc_block *
d3d12_video_enc_heap_poc2_block(const struct d3d12_video_enc_heap *heap);

const struct d3d12_video_enc_block *
d3d12_video_enc_heap_meta_block(const struct d3d12_video_enc_heap *heap);

/* ROI 配置块：两槽（D3D12_VIDEO_ENC_ROI_SLOTS），每槽按 d3d12_video_enc_roi_layout
 * 的 slot_bytes 排列，编码核按槽内的两个 32 位地址读基础块与 QP 块。未创建时前者
 * 返回 NULL、后者返回 false。槽的忙位与取还由执行一侧的入口管（d3d12_video_enc.c），
 * 这里只交出块与布局。 */
const struct d3d12_video_enc_block *
d3d12_video_enc_heap_roi_block(const struct d3d12_video_enc_heap *heap);

bool
d3d12_video_enc_heap_roi_layout(const struct d3d12_video_enc_heap *heap,
                                struct d3d12_video_enc_roi_layout *out);

/* CPU 等一槽 ROI 配置块的上限：与内核的软件超时（2 秒）加余量同口径。 */
#define D3D12_VIDEO_ENC_ROI_SLOT_WAIT_MS 2500u

/* 取一槽 ROI 配置块（执行一帧带 QP 图时）。工作线程在堆的锁里找一槽空闲的，置忙位
 * 并交出这一槽的基础块与 QP 块的 CPU 指针、32 位地址与槽的字节数；两槽都忙时在堆的
 * 条件变量上等，上限 D3D12_VIDEO_ENC_ROI_SLOT_WAIT_MS 毫秒。取到返回 true；超时、
 * 未创建或没有 ROI 块时返回 false，忙位不变。取到的槽由调用方在结果取回之后调
 * d3d12_video_enc_heap_roi_release 还回（含所有失败路径与超标重编的两遍之后）。 */
bool
d3d12_video_enc_heap_roi_acquire(struct d3d12_video_enc_heap *heap,
                                 unsigned *out_slot, void **out_base_cpu,
                                 void **out_qp_cpu, uint64_t *out_base_va32,
                                 uint64_t *out_qp_va32, uint64_t *out_slot_bytes);

/* 还一槽 ROI 配置块：清忙位并唤醒等槽的工作线程。slot 越界或堆未创建时不做动作。 */
void
d3d12_video_enc_heap_roi_release(struct d3d12_video_enc_heap *heap,
                                 unsigned slot);

/* 空闲的 ROI 槽数（只读查询，取锁）。未创建时返回 0。 */
unsigned
d3d12_video_enc_heap_roi_free(struct d3d12_video_enc_heap *heap);

/* 取元数据暂存的下一个槽：槽号按 16 取模轮转，交出槽内的 CPU 指针与偏移以及整块
 * 的 VkBuffer。堆可能被两条列表共用，轮转号在堆锁内获取。未创建或无暂存块时返回
 * false。 */
bool
d3d12_video_enc_heap_meta_slot(struct d3d12_video_enc_heap *heap,
                               unsigned *out_slot, void **out_cpu,
                               void **out_buffer, uint64_t *out_offset);

/* 未置 USED_AS_REFERENCE_PICTURE 且 pReconstructedPicture 为空的帧所用的堆内临时
 * 重建帧 32 位地址（紧接元数据暂存 16 槽之后，容量等于 heap_recon_layout 的
 * total_bytes）。 */
bool
d3d12_video_enc_heap_scratch_recon_va(const struct d3d12_video_enc_heap *heap,
                                      uint64_t *out_va32);

/* 最大一项的重建帧一片布局（录制时核对资源每片的字节数）。未创建时返回 false。 */
bool
d3d12_video_enc_heap_recon_layout(const struct d3d12_video_enc_heap *heap,
                                  struct d3d12_video_enc_recon_layout *out);

/* 建堆时按编码库计算的输入副本面布局（与 d3d12_video_enc_heap_bytes 共用同一输入
 * 布局），供单测与拷贝换算核对。未创建时返回 false。 */
bool
d3d12_video_enc_heap_input_layout(const struct d3d12_video_enc_heap *heap,
                                  struct d3d12_video_enc_input_layout *out);

/* 编码器上码率控制的进度：已结束的帧数与上一帧的帧 QP。供单测核对逐帧的 QP 与
 * 重配置（帧数在重配置后从 0 重新累计），也供诊断读。CQP、还没配置过或编码器
 * 没有建出时回假。只读状态，但取编码器的共享锁。 */
bool
d3d12_video_enc_rc_progress(struct d3d12_video_enc *enc, unsigned *frames,
                            unsigned *last_qp);

/* ---- 编码一帧的录制 -------------------------------------------------------- */

/* 码率参数的公共输入结构 struct d3d12_video_enc_cmd_rc 与拒绝码宏
 * D3D12_VIDEO_ENC_RC_* 定义在 d3d12_video_enc_rules.h，综合能力查询与录制共用。 */

/*
 * 把一条记录的码率参数换算成编码库的码率控制配置（直接委派到规则头的
 * d3d12_video_enc_rule_rc_cfg，与 ENCODER_SUPPORT / ENCODER_SUPPORT1 的码率参数
 * 判定同一份纯函数）。
 */
unsigned
d3d12_video_enc_rc_cfg(const struct d3d12_video_enc_cmd_rc *rc, unsigned width,
                       unsigned height, unsigned gop_length, VENC_RC_CFG *out,
                       VENC_RC_ERROR *err);

/* 一条编码记录里的 GOP（序列控制的拷贝）。H.264 有 POC 类型与 frame_num 的位宽，
 * HEVC 只有 POC 的位宽；另一项在 HEVC 时保持 0。 */
struct d3d12_video_enc_cmd_gop {
   unsigned     length;
   unsigned     p_picture_period;
   unsigned     pic_order_cnt_type;        /* H.264：pic_order_cnt_type */
   unsigned     log2_max_frame_num_minus4; /* H.264 */
   unsigned     log2_max_poc_lsb_minus4;
};

/*
 * 一条编码记录的载荷（记录种类 D3D12_VIDEO_CMD_ENCODE_FRAME），录制时写进命令
 * 分配器的内存，执行时只读。指针型的 DDI 入参在录制时拷值：应用给的描述符数组与
 * 列表在执行时可能已经释放；描述符表可以有多项（主机管理的 DPB），条目数必须等于
 * PictureControlDesc.ReferenceFrames.NumTexture2Ds（规范 6.1.6 与 6.1.10），驱动
 * 不保存这张表，仅用参考列表第 0 项所指的那一项：参考资源按它的
 * ReconstructedPictureResourceIndex 从参考表里取一次，句柄与子资源都记在下面。
 *
 * 换算结果（ps 与 frame 两个联合体）是外部参数集入口与每帧入口的字段，执行时
 * 直接交给编码库，不再按 D3D12 的结构重算。input_layout 是输入资源建时记下的
 * 布局（行距、色度起点、片大小），input_map_bytes 与 input_resource_offset 是它
 * 所在 32 位映射的大小与资源在映射里的起点：输入要拷时按这三项换算拷贝区域。
 *
 * predicate 是录制时从列表上抄下的谓词快照：active 为真时本条受谓词管，执行一侧
 * 先判定，跳过就不提交、也不录两段拷贝；不跳过时元数据与 POC 类型 2 的片由工作线程
 * 在判定之后用 video_copy_words 拷（不在伴随段里）。不受谓词管时两段拷贝照原包录进
 * 伴随段。poc2_copy_bytes 是受管路径上要拷的片字节数（4 的倍数，0 表示没有 POC
 * 类型 2 的片或不受谓词管），录制时按"暂存一半与应用码流余量"算好。
 */
struct d3d12_video_enc_cmd {
   struct d3d12_video_enc *enc;
   struct d3d12_video_enc_heap *heap;
   unsigned     codec;              /* D3D12_VIDEO_ENC_CODEC_* */

   /* 序列控制的拷贝 */
   unsigned     seq_flags;
   unsigned     subregion_mode;     /* SelectedLayoutMode */
   unsigned     target_width;
   unsigned     target_height;
   unsigned     intra_refresh_mode;
   unsigned     intra_refresh_duration;
   struct d3d12_video_enc_cmd_rc rc;
   VENC_RC_CFG  rc_cfg;             /* 录制时换算出的编码库配置（CBR、VBR 有效） */
   unsigned     rc_enabled;         /* 1 = 本帧经码率控制；0 = 固定 QP */
   struct d3d12_video_enc_cmd_gop gop;

   /* 图像控制的拷贝 */
   unsigned     frame_type;          /* D3D12DDI 的帧类型原值 */
   unsigned     picture_flags;       /* 图像控制标志原值 */
   unsigned     codec_picture_flags; /* 编解码数据的标志原值 */
   unsigned     used_as_reference;   /* 图像控制标志的作参考位 */
   unsigned     poc;
   unsigned     frame_num;           /* FrameDecodingOrderNumber */
   unsigned     idr_pic_id;
   unsigned     list0_count;
   unsigned     list1_count;
   unsigned     descriptor_count;    /* ReferenceFramesReconPictureDescriptorsCount */
   unsigned     ref_descriptor_index;/* 参考列表的第 0 项；IDR 帧为 0 */
   unsigned     ref_resource_index;  /* 参考描述符的 ReconstructedPictureResourceIndex */
   unsigned     ref_poc;             /* HEVC：参考描述符的 PictureOrderCountNumber */
   struct d3d12_video_predicate_snapshot predicate; /* 谓词快照 */
   uint64_t     poc2_copy_bytes;     /* 受管路径上 POC 类型 2 的片要拷的字节数 */

   /* 元数据暂存槽（录制时取定）：槽号、槽在块内的偏移、槽的 CPU 指针与整块
    * VkBuffer。W 写 CPU 指针指向的 4096 字节，伴随段从 VkBuffer 的偏移处拷出。 */
   unsigned     meta_slot;
   uint64_t     meta_slot_offset;
   void        *meta_slot_cpu;
   void        *meta_slot_buffer;

   /* QP 图（录制时按本帧的码率模式与标志核对，通过后拷进本条记录，执行时不读
    * 应用的内存）。qpmap_count 为 0 表示本帧不带图；带图时 qpmap 指向本条记录之后
    * 的 qpmap_count 个 int8_t（d3d12_video_list_append 一次分配）。qpmap_absolute
    * 为 1 是绝对 QP 图（块 QP 就是图值），0 是加在帧 QP 上的调整量。
    * qpmap_frame_qp 是绝对模式的帧 QP（全部取值的四舍五入均值，片头与 0x0300
    * 用它）；qpmap_area_min、qpmap_area_max 是八个区的 QP 上下限：固定 QP 时给
    * 图能表示的 0～51（否则调整量被夹回帧 QP），码率控制开时两项为 0、执行取
    * 码率出参。 */
   unsigned     qpmap_count;
   unsigned     qpmap_absolute;
   unsigned     qpmap_frame_qp;
   unsigned     qpmap_area_min;
   unsigned     qpmap_area_max;
   const int8_t *qpmap;

   /* 资源 */
   D3D12DDI_HRESOURCE input;
   unsigned     input_subresource;
   D3D12DDI_HRESOURCE bitstream;
   uint64_t     bitstream_offset;    /* 压缩码流的 Offset */
   D3D12DDI_HRESOURCE recon;
   unsigned     recon_subresource;
   D3D12DDI_HRESOURCE reference;
   unsigned     reference_subresource;
   D3D12DDI_HRESOURCE metadata;
   uint64_t     metadata_offset;

   /* 换算结果 */
   union {
      VENC_H264_EXT_PS h264;
      VENC_H265_EXT_PS hevc;
   } ps;
   union {
      VENC_D3D12_H264_FRAME h264;
      VENC_D3D12_HEVC_FRAME hevc;
   } frame;

   /* 输入直读的判定依据 */
   struct d3d12_video_res_layout input_layout;
   uint64_t     input_map_bytes;
   uint64_t     input_resource_offset;
   bool         input_direct;
};

/*
 * pfnEncodeFrame（_0082_0）的录制：核对参数、解析资源、换算成编码库的入参，把
 * 一条 d3d12_video_enc_cmd 追加进列表。不调库、不提交、不建映射。
 *
 * 核对次序固定，第一处不过即置列表错误（E_INVALIDARG）、写一行对象、字段与取值，
 * 本条不录：
 *   1. 录制态（列表的录制入口）、编码器与编码器堆的魔数、两者编码标准与 profile
 *      相同、两个入参指针非空。
 *   2. 序列控制：子区域方式 FULL_FRAME、目标分辨率在堆的分辨率清单里、序列标志
 *      只收 RATE_CONTROL_CHANGE、帧内刷新为 NONE、GOP 的 DataSize 与指针与编码
 *      标准相符、码率模式经 venc_d3d12_rc_mode 判（ABSOLUTE_QP_MAP 没有常数 QP；
 *      CQP 的三个 QP 核 0～51），其余码率参数经 d3d12_video_enc_rc_cfg 换算并核对。
 *   3. 换算：编码器的配置按本帧的 GOP 与 PPS 编号调 venc_d3d12_*_ps，图像控制调
 *      venc_d3d12_*_frame（P 帧的参考列表恰好一项，且第 0 项落在描述符表内；IDR 帧
 *      不带参考；描述符表的条目数不限）。
 *   4. QP 图（d3d12_video_enc_rule_qpmap）：码率模式为 ABSOLUTE_QP_MAP 或码率标志
 *      含 ENABLE_DELTA_QP 时，QPMapValuesCount 须等于每 16×16 一项的期望数、指针
 *      非空、每一项在范围内（相对 −51～51、绝对 0～51），否则置列表错误；通过后
 *      把图拷进本条记录（最多 36,864 字节），绝对模式另算帧 QP。两项都不成立而
 *      图像控制带了图时不置错误、图不使用，写一行原因。
 *   5. 资源：输入纹理（NV12、尺寸等于目标分辨率、子资源在范围内）、码流缓冲
 *      （是缓冲、Offset 按 D3D12_VIDEO_ENC_BITSTREAM_ALIGN 对齐且小于缓冲宽度）、
 *      重建帧与 P 帧的参考（带 VIDEO_ENCODE_REFERENCE_ONLY、每片字节数不小于堆的
 *      重建帧合计）、不透明元数据缓冲（是缓冲、Offset 加元数据大小不越过宽度、
 *      Offset 按 D3D12_VIDEO_ENC_METADATA_ALIGN 对齐）。
 *   6. 输入直读的判定（下面一个函数）；不能直读时仍录这一条，由执行时的伴随段
 *      把输入拷进堆内的副本面。
 */
void APIENTRY
d3d12_video_enc_record_frame(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOENCODER_0080 hEncoder,
   D3D12DDI_HVIDEOENCODERHEAP_0080 hEncoderHeap,
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0082_0 *pInput,
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0080_2 *pOutput);

/* 不能直读的原因；前三个按判定的次序，LAYOUT 是编码库拒绝这个宽高或行距。 */
enum d3d12_video_enc_direct_reason {
   D3D12_VIDEO_ENC_DIRECT_OK = 0,
   D3D12_VIDEO_ENC_DIRECT_STRIDE_ALIGN,
   D3D12_VIDEO_ENC_DIRECT_LUMA_OVERRUN,
   D3D12_VIDEO_ENC_DIRECT_CHROMA_OVERRUN,
   D3D12_VIDEO_ENC_DIRECT_LAYOUT,
};

/* 输入直读判定的结论与原因。读到的末尾都相对资源所在的 32 位映射的起点。 */
struct d3d12_video_enc_direct {
   bool         direct;
   unsigned     reason;         /* enum d3d12_video_enc_direct_reason */
   unsigned     aligned_height; /* 编码库的对齐高度（亮度读这么多行，色度读一半） */
   uint64_t     luma_end;
   uint64_t     chroma_end;
   uint64_t     map_bytes;
};

/*
 * 输入能否直接交给编码核：编码核按编码库的对齐高度读亮度、读一半行数的色度，
 * 两个平面都落在资源所在的 32 位映射之内时能直读，否则执行时要先拷进堆内的副本
 * 面。layout 是输入资源建时记下的布局（行距、两个平面的起点与片大小），
 * resource_offset 是资源在这块映射里的起点，map_bytes 是映射的字节数（堆的分配
 * 大小）。编码库拒绝这个宽高或行距时返回 D3D12_VIDEO_ENC_DIRECT_LAYOUT。
 *
 * 回 direct 的结论并写 *out（可为空）。不能直读时写一行原因（行距、两个平面读
 * 到的末尾与映射的大小），同一原因只写第一次：这一行是开发板上判定"是否走了输入
 * 副本面"的依据。
 */
bool
d3d12_video_enc_input_direct(unsigned codec, unsigned profile, unsigned width,
                             unsigned height,
                             const struct d3d12_video_res_layout *layout,
                             uint64_t resource_offset, uint64_t map_bytes,
                             struct d3d12_video_enc_direct *out);

/* 与上一个入口相同，另在不能直读的原因行里写出输入资源的指针。录制入口用它；
 * 保留上一个入口供已有的单测直接调用。 */
bool
d3d12_video_enc_input_direct_resource(
   unsigned codec, unsigned profile, unsigned width, unsigned height,
   const struct d3d12_video_res_layout *layout, uint64_t resource_offset,
   uint64_t map_bytes, const void *resource,
   struct d3d12_video_enc_direct *out);

/* ---- 编码元数据的解析 ------------------------------------------------------ */

/* 可读布局的字节数：不透明元数据的前 96 字节（72 字节的
 * D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0，之后紧跟一项 24 字节的
 * D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_METADATA_0083_0；本驱动一帧一片）。
 * 解析入口只拷这么多字节；能力答复的 MaxEncoderOutputMetadataBufferSize 是不透明
 * 一侧的大小，与它无关。 */
#define D3D12_VIDEO_ENC_METADATA_READABLE_BYTES \
   ((uint64_t)offsetof(struct d3d12_video_enc_metadata, Verdict))

/*
 * pfnResolveEncoderOutputMetadata（_0082_0）的录制：核对参数，在列表里录一段
 * 伴随段，把不透明元数据的前 96 字节拷到应用的可读布局缓冲；不提交、不调库。
 *
 * 规范要求驱动自己把不透明元数据翻成可读布局（应用读不懂驱动的布局），解析后的
 * 成员在内存里连续，且按 64 位访问以配合 SetPredication。本驱动的不透明布局前
 * 96 字节与可读布局逐字节相同（d3d12_video_enc_layout.h），所以解析就是这 96
 * 字节的缓冲拷贝，不需要换算着色器。
 *
 * 核对次序固定，第一处不过即置列表错误（E_INVALIDARG）、写一行对象、字段与取值，
 * 本条不录：
 *   1. 录制态（列表的录制入口）、列表对象有设备（伴随段的拷贝要设备上的后端表）、
 *      两个入参指针非空。
 *   2. 编码标准只收 H.264 与 HEVC（AV1 与表外取值拒绝）。
 *   3. 不透明元数据缓冲：是缓冲、Offset 按 D3D12_VIDEO_ENC_METADATA_ALIGN 对齐、
 *      Offset 加不透明元数据的字节数不越过缓冲宽度。
 *   4. 可读元数据缓冲：是缓冲、Offset 按同一对齐、Offset 加 96 不越过缓冲宽度。
 * 分辨率、profile 与输入格式不核：解析只搬字节，与编码时的配置无关。它们写进
 * 详细日志，便于核对应用传的是哪一帧。
 *
 * 本条不录一条解析记录：执行器不录命令，拷贝因此在录制时录进伴随段的命令缓冲，
 * 执行时由伴随段那一行按"主上下文信号 P、伴随队列等 P、拷 96 字节、信号 Q、主
 * 上下文等 Q"走一段，不经工作线程。录成的记录因此只有那一段伴随段。
 *
 * 受谓词管时相反：本条录一条 RESOLVE_ENCODER_METADATA 记录（struct
 * d3d12_video_enc_resolve_cmd，两端的 GPU 地址、96 字节与谓词快照，不录伴随段），
 * 执行器把它交延后段；工作线程判定为不跳过时用 video_copy_words 拷 96 字节，跳过
 * 时什么都不做（解析命令没有执行，应用的可读缓冲保持原内容）。
 */
void APIENTRY
d3d12_video_enc_record_resolve_metadata(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0080_2 *pInput,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0082_0 *pOutput);

/* 一条解析记录的载荷（记录种类 D3D12_VIDEO_CMD_RESOLVE_ENCODER_METADATA）。受
 * 谓词管时录制，拷贝由工作线程在判定之后做：src_va 是应用不透明元数据缓冲里那 96
 * 字节的 GPU 地址，dst_va 是可读布局缓冲里目的位置的 GPU 地址，bytes 是
 * D3D12_VIDEO_ENC_METADATA_READABLE_BYTES；predicate 是谓词快照。两个资源指针
 * 只进日志。 */
struct d3d12_video_enc_resolve_cmd {
   uint64_t src_va;
   uint64_t dst_va;
   uint64_t bytes;
   struct d3d12_video_predicate_snapshot predicate;
   const void *src_resource;
   const void *dst_resource;
};

/* 执行器表 RESOLVE_ENCODER_METADATA 一行：载荷是 struct d3d12_video_enc_resolve_cmd。
 * 交一段延后段，工作线程先判定谓词，不跳过时用 video_copy_words 拷 bytes 字节。
 * 拷贝失败时写一行原因并置设备移除（可读缓冲里留着上一次的结果，不能当作本次的
 * 结果交给应用）；本段仍然信号 X。 */
HRESULT
d3d12_video_enc_exec_resolve_metadata(struct d3d12_video_exec *ex,
                                      const void *payload);

/* ---- 编码记录的执行 -------------------------------------------------------- */

struct d3d12_video_exec;
/* vcore_encode.h 的一帧进度（本帧决定加两个标志）；本头不包含 vcore 的头（它被很多
 * 单测与前端文件包含），按指针传。 */
struct vcore_enc_rc_frame;

/*
 * 一帧的帧开始与帧结束（CBR、VBR 用；CQP 不走码率控制，执行时按记录里的常数 QP
 * 编，不调这两个入口）。模型在编码器对象里（struct vcore_enc_rc），锁在函数内取，
 * 工作线程调用；本帧进度 *frame 在调用方（工作线程的栈上）。
 *
 * 帧开始：第一帧、记录带 RATE_CONTROL_CHANGE、或本帧的配置与编码器上的不同时先
 * 按本帧的配置重建模型（vcore_enc_rc_configure：第一帧 venc_rc_init，此后
 * venc_rc_reinit，保留 I 帧附加修正），再取本帧的决定（frame->decision 与 *qp，qp 即
 * 写表的 QP）。成功回真；被拒时写 *err（编码库的原因码与字段）并回假。
 *
 * 帧结束：把本帧的实际位数与硬件读回的 QP 和交给模型，推进状态，本帧随之结束。作业
 * 失败的帧不调（下一帧的帧开始由此得到与"上一帧不存在"相同的结果）。成功回真；被拒
 * 时写 *err 并回假，状态不动。
 */
bool
d3d12_video_enc_rc_frame_start(struct d3d12_video_enc *enc,
                               const struct d3d12_video_enc_cmd *cmd, int intra,
                               struct vcore_enc_rc_frame *frame, uint32_t *qp,
                               VENC_RC_ERROR *err);

/*
 * HEVC 一帧的参考核对与推进（规则见 venc_h265.h 的 VENC_H265_DPB），工作线程
 * 按执行次序调用，锁在函数内取。核对：把编码器上的状态拷进 *dpb（供调用方写日志），
 * 帧内帧通过，P 帧的参考不在其中时写 *err 并回假。推进：本帧编成之后调，失败的帧
 * 不调。
 */
bool
d3d12_video_enc_hevc_ref_check(struct d3d12_video_enc *enc,
                               const VENC_D3D12_HEVC_FRAME *frame,
                               VENC_D3D12_HEVC_DPB *dpb, VENC_D3D12_ERROR *err);

void
d3d12_video_enc_hevc_ref_done(struct d3d12_video_enc *enc,
                              const VENC_D3D12_HEVC_FRAME *frame);

/* 单帧超标重编核对：第一遍硬件编码完成后调用，只读编码器上的码率模型；需要重编时
 * 就地提升 frame->decision 的 QP 并置 *reencode = 1、更新 *qp（vcore_enc_rc_reencode
 * 的 REENCODE）。不重编（OK）与本帧已重编过一次（LIMIT）回真、*reencode = 0；库拒绝
 * 或本帧没有开始时写 *err 并回假，调用方保留第一遍。 */
bool
d3d12_video_enc_rc_reencode(struct d3d12_video_enc *enc,
                            const struct d3d12_video_enc_cmd *cmd,
                            struct vcore_enc_rc_frame *frame,
                            const VENC_RC_RESULT *result, uint32_t *qp,
                            int *reencode, VENC_RC_ERROR *err);

bool
d3d12_video_enc_rc_frame_end(struct d3d12_video_enc *enc,
                             const struct d3d12_video_enc_cmd *cmd,
                             struct vcore_enc_rc_frame *frame,
                             const VENC_RC_RESULT *result, VENC_RC_ERROR *err);

/* 执行器表里编码记录一行：把记录载荷交给延后段，由工作线程在影子上下文上执行
 * 一帧。记录里已含录制时取定的元数据槽；执行时另取影子上下文的内核句柄。 */
HRESULT
d3d12_video_enc_exec_encode_frame(struct d3d12_video_exec *ex,
                                  const void *payload);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VIDEO_ENC_H */
