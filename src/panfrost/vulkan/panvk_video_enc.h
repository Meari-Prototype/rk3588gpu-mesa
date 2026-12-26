/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-ENC

/*
 * panvk_video_enc.h --
 *     Vulkan 视频编码会话在 PanVK 一侧的公共头：编码会话部分的结构、四个会话入口
 *     的实现接口，以及编码执行各段取用的会话状态访问器。
 *
 *     编码会话部分挂在会话对象的 enc 指针之后（见 panvk_video.h 的
 *     struct panvk_video_session），字段只在这里定义：编码格式、会话锁、已初始化位、
 *     码率状态、参考状态，以及只编帧内（maxDpbSlots 为 0）时会话内存的绑定记录。
 *     解码会话的 enc 为 NULL，解码的公共层对象与紧凑面表照旧。
 *
 *     本头不包含 PanVK、kmod 与编码库（src/rockchip/venc）的头，只依赖 Vulkan 头与
 *     工具头：编码格式的枚举在 panvk_video_enc_rules.h，编码库的头只由
 *     panvk_video_enc_*.c 包含。编码代码只在 Windows 那一档编，本头也只被那一档的
 *     源文件与主机单测包含。
 */

#ifndef PANVK_VIDEO_ENC_H
#define PANVK_VIDEO_ENC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "util/simple_mtx.h"

#include "vulkan/vulkan.h"

#ifdef __cplusplus
extern "C" {
#endif

struct panvk_device;
struct panvk_video_session;
struct panvk_video_cmd_buffer;
struct panvk_video_cmd_control;
struct panvk_video_cmd_encode;
struct panvk_video_cmd_translated;
struct panvk_video_queue;

/* ---- 码率状态 ---------------------------------------------------------------- */

/* 码率控制模式：DISABLED 取应用给的 constantQp，DEFAULT
 * 取固定 QP 26，CBR 与 VBR 走码率模块。RESET 把模式置回 DEFAULT。 */
enum panvk_video_enc_rc_mode {
   PANVK_VIDEO_ENC_RC_DISABLED = 0,
   PANVK_VIDEO_ENC_RC_DEFAULT,
   PANVK_VIDEO_ENC_RC_CBR,
   PANVK_VIDEO_ENC_RC_VBR,
};

/* 码率模型的状态在会话里按字节容量内嵌：vcore 编码公共层（vcore_encode.h）的
 * struct vcore_enc_rc 与 struct vcore_enc_rc_frame 不能出现在本头（本头不带编码库与
 * vcore 的头，见文件开头的说明）。容量 8576 字节 = struct vcore_enc_rc 8496 字节
 * （VENC_RC_STATE 8488 字节加 configured 1 字节，按 8 字节对齐；VENC_RC_STATE 在
 * x64、arm64 与 x86 上同值：三个环形窗口里最大的 StatBits 占 8192，另有 QpDeltaIp
 * 之后与 IBits 之前各 4 字节的对齐填充）加 struct vcore_enc_rc_frame 64 字节
 * （VENC_RC_FRAME 56 字节加 started、reencoded 两个标志，按 8 字节对齐），合计
 * 8560 字节，余 16 字节。panvk_video_enc_rc.c 用编译期核对保证装得下：这两个结构
 * 变大时先在那里报错，再改这个数。 */
#define PANVK_VIDEO_ENC_RC_MODEL_BYTES 8576

/* 码率状态：会话状态的一份。RESET 之后回 DEFAULT 与固定 QP，可选字段回 0。录制时
 * 按应用给的码率控制参数填（VkVideoEncodeRateControlInfoKHR、它的第 0 层与编码专用
 * 的码率控制结构），执行时换算成编码库的码率配置。
 *
 * 前一组字段是应用给的值，录制时整份复制（字节数见 PANVK_VIDEO_ENC_RC_PARAMS_BYTES）；
 * 其后是编码库的模型状态与执行一帧的进度，只由 panvk_video_enc_rc.c 读写。 */
struct panvk_video_enc_rc_state {
   enum panvk_video_enc_rc_mode mode;
   int32_t qp;               /* DISABLED 的 constantQp、DEFAULT 的固定 QP */
   uint64_t average_bitrate; /* CBR、VBR 的目标码率（比特/秒） */
   uint64_t peak_bitrate;    /* VBR 的峰值码率（比特/秒） */
   uint32_t gop_length;      /* 一个 GOP 的帧数（gopFrameCount） */
   uint32_t idr_period;      /* 两个 IDR 之间的帧数（idrPeriod） */

   /* 以下五项与应用的码率控制结构逐项对应，换算的取用见
    * panvk_video_enc_rc_cfg 的注释。 */
   uint32_t layer_count;     /* VkVideoEncodeRateControlInfoKHR::layerCount */
   uint32_t frame_rate_num;  /* 第 0 层的 frameRateNumerator */
   uint32_t frame_rate_den;  /* 第 0 层的 frameRateDenominator */
   uint32_t virtual_buffer_ms; /* VkVideoEncodeRateControlInfoKHR 的同名字段 */
   bool use_min_qp;
   bool use_max_qp;
   int32_t min_qp_i;         /* useMinQp 时第 0 层的 minQp.qpI */
   int32_t min_qp_p;         /* useMinQp 时第 0 层的 minQp.qpP */
   int32_t max_qp_i;         /* useMaxQp 时第 0 层的 maxQp.qpI */
   int32_t max_qp_p;         /* useMaxQp 时第 0 层的 maxQp.qpP */

   /* struct vcore_enc_rc（模型状态与"已写过初值"的标志），其后按 8 字节对齐放
    * struct vcore_enc_rc_frame（当前帧的决定与"本帧已开始""本帧已重编一次"两个
    * 标志）。只由 panvk_video_enc_rc.c 读写，单测经下面两个只读访问函数看标志。 */
   uint64_t model[PANVK_VIDEO_ENC_RC_MODEL_BYTES / 8];
};

/* 录制时复制的那部分：结构开头到模型状态之前的字节数。模型状态是会话自己的进度，
 * 录制不记，也不随 CONTROL 记录复制。 */
#define PANVK_VIDEO_ENC_RC_PARAMS_BYTES \
   offsetof(struct panvk_video_enc_rc_state, model)

/* 码率状态的两个只读访问（实现在 panvk_video_enc_rc.c，给单测用）：模型是否已按
 * 配置写过初值；是否有一帧已经帧开始、还没有帧结束或丢帧。RC 为空时回假。 */
bool
panvk_video_enc_rc_model_ready(const struct panvk_video_enc_rc_state *rc);

bool
panvk_video_enc_rc_frame_started(const struct panvk_video_enc_rc_state *rc);

/* ---- 参考状态 ---------------------------------------------------------------- */

/* 一个参考槽的核对状态。本实现只编 IDR 与 P 帧、最多一个参考。picture
 * 是驱动记下的应用参考图像的记录，slot_index 是它在会话里的 DPB 槽号，poc 与
 * frame_num 是那一帧的 PicOrderCnt 与 frame_num，valid 为真表示这一项可用作下一帧的
 * 参考。
 *
 * 三项一起记：H.264 的 P 片按"解码次序里最近一个参考帧"取参考，解码端按缺省参考
 * 列表拿到的就是它，驱动逐帧核对参考槽的槽号、PicOrderCnt 与 FrameNum 是否都等于
 * 记下的这一项（H.265 用槽号与 POC 两项，frame_num 记 0 不比）。 */
struct panvk_video_enc_ref_slot {
   void *picture;
   uint32_t slot_index;
   uint32_t poc;
   uint32_t frame_num;
   bool valid;
};

/* 参考状态：会话状态的一份。RESET 清空；一帧记成参考之后由参考核对一段填。
 *
 * 表里两项：H.264 只填第一项（只编 IDR 与 P、最多一个参考，解码端按最近一个参考帧
 * 取）；H.265 的解码端 DPB 在默认操作下是两项（本帧的参考与本帧作参考时，脚本第 6
 * 节的 H.265 一列），两项都要逐帧核对，因此表长取 2。count 是有效项的个数。 */
struct panvk_video_enc_ref_state {
   uint32_t count; /* 有效项的个数 */
   struct panvk_video_enc_ref_slot slots[2];
};

/* ---- DPB 槽的实际写入尺寸 ------------------------------------------------------ */

/* 一个 DPB 槽最近一次实际写进去的帧的编码尺寸（换算块头的 coded_width/coded_height，
 * 即那一帧的 codedExtent）。DPB 图像按 maxCodedExtent 建：一层可以比那一帧大得多，
 * 图片资源报的 codedExtent 也可能一直是全尺寸（CTS 的 resolution_change_dpb_* 就是
 * 在同一个全尺寸 DPB 上编小尺寸的 GOP）。判"这一槽里的帧能不能作下一帧的参考"因
 * 此不能只看 codedExtent，要看那一帧实际按多大写进去；硬件不缩放参考，实际写入的
 * 尺寸必须与当前帧相同。valid 为假表示这一槽在本次 RESET 之后还没编进过任何一帧。 */
struct panvk_video_enc_slot_extent {
   uint32_t width;
   uint32_t height;
   bool valid;
};

/* 槽表容量。本头不包含 panvk_video_enc_rules.h（那会带进编码库的头），常量在这里
 * 独立给出，容积不小于会话的 maxDpbSlots 由 panvk_video_enc_exec.c 的编译期核对保证。 */
#define PANVK_VIDEO_ENC_DPB_SLOTS_MAX 16u

/* ---- 只编帧内时的会话内存 ------------------------------------------------------ */

/* maxDpbSlots 为 0 的会话报一项内存绑定，容量是 maxCodedExtent 的
 * 一份重建帧。绑定时只记下内存对象与偏移；32 位地址在执行时经解码模块的内存对象
 * 懒建，与绑定时无关。拆会话不解除这块内存的映射：内存由应用释放，解映射由
 * vkFreeMemory 一侧负责；会话只丢掉记下的引用。 */
struct panvk_video_enc_intra_memory {
   VkDeviceMemory memory;
   uint64_t offset;
   uint64_t size;
   bool bound;
};

/* ---- 编码一帧的执行 ------------------------------------------------------------ */

/* 一帧的地址、QP 与帧类型：工作线程算好之后交格式一侧的写表接点。地址都是 4 GiB
 * 以下的 32 位视频地址；H.264 没有同位运动矢量块，cmv_* 三项不被库的入参取用。
 * rc_frame 是码率
 * 模型给出的本帧决定（编码库的 VENC_RC_FRAME），DEFAULT 与 DISABLED 为 NULL。
 * frame_type 取编码库的取值（VENC_FRAME_IDR 0、VENC_FRAME_P 1、VENC_FRAME_I 2），
 * qp 是本帧的帧 QP。 */
struct panvk_video_enc_frame {
   uint32_t frame_type;
   uint32_t qp;
   uint32_t non_ref; /* 1 = 本帧不作参考 */
   uint32_t width;   /* 本帧的 codedExtent（编码库的配置值） */
   uint32_t height;
   uint32_t src_luma;
   uint32_t src_chroma;
   uint32_t src_stride;
   uint32_t recn_write;
   uint32_t thumb_write;
   uint32_t cmv_write;
   uint32_t recn_ref;
   uint32_t thumb_ref;
   uint32_t cmv_ref;
   uint32_t stream;
   uint32_t stream_cap;
   const struct VENC_RC_FRAME *rc_frame;
};

/* 一遍的结果：片 NAL 的字节数（结果判定通过之后）、硬件读回的 QP 和与结果换算给出
 * 的块数（换算被拒时为 0）以及码率模型的实际位数。 */
struct panvk_video_enc_pass {
   uint32_t bytes;
   uint32_t qp_sum;
   uint32_t qp_blocks;
   uint64_t frame_bits;
};

/* 写表接点交回的库出参（布局、参数集、一帧的出参）的存放字节数。这几个结构都属于
 * 编码库，本头不包含它们的定义；容量由 panvk_video_enc_exec.c 的编译期核对保证。 */
#define PANVK_VIDEO_ENC_PASS_BYTES 512u

/* 一种编码格式的执行接点：H.264 与 H.265 在建会话时填进会话的 ops。
 * 四个接点都由工作线程在编码锁里调，只读记录里的换算块与上面的一帧参数，只写接点
 * 给出的出参：
 *   · ref_check：参考核对。不过时把原因写进 why 并回非 0，会话的参考状态不动；
 *   · build：按一帧的地址与 QP 出写表，写进 priv（写表 16400 字节，即
 *     RKG_VID_SUB_ENC_PRIV 的前一段）；库的出参写进 out，字节数不超过 out_size。
 *     被拒时把库的原因短名、字段与取值写进 why 并回非 0；
 *   · finish：按 0xE0A 的三个读数（状态、码流字节数、写指针）、容量与硬件读回的 QP
 *     和判本帧，写 *pass；库的 OVERFLOW 与 LENGTH_MAX 回 1（码流范围不够），其余
 *     拒绝回 -1，通过回 0。被拒时把原因写进 why；
 *   · ref_update：帧通过之后推进会话的参考状态；
 *   · rewrite（可省）：结果判定通过之后改写码流缓冲里的片 NAL。stream 是码流缓冲的
 *     CPU 映射（写合并、不经缓存），stream_cap 是码流容量；scratch 是调用方分配的
 *     主机工作区，scratch_cap 是它的字节数，大小按 vcore_enc_h264_poc2_host_bytes 取。
 *     改写在工作区的副本上做（改写不能原地做：改写后可能变长），通过后结果已经在
 *     stream 里，字节数与码率位数写回 *pass。容量不够回 1，其余拒绝回 -1，通过回 0；
 *     被拒时把原因写进 why。只有换算块的头置了 slice_rewrite 的帧才调它。
 * 前四个接点必须都在（缺一个时执行一帧按 ERROR 处理）：少了 ref_update 的格式会编出
 * P 帧但参考状态不推进，下一帧就按错的参考编。头里要求改写而 rewrite 为 NULL 时
 * 同样按 ERROR 处理。ops 为 NULL 表示这一种格式还没有接进来，执行一帧同样按 ERROR
 * 处理。 */
struct panvk_video_enc_ops {
   int (*ref_check)(struct panvk_video_session *session, const void *translated,
                    uint32_t size, char *why, size_t why_size);
   int (*build)(struct panvk_video_session *session, const void *translated,
                uint32_t size, const struct panvk_video_enc_frame *frame,
                void *priv, uint32_t priv_size, void *out, uint32_t out_size,
                char *why, size_t why_size);
   int (*finish)(struct panvk_video_session *session, const void *out,
                 uint32_t out_size, uint32_t status, uint32_t stream_bytes,
                 uint32_t write_ptr, uint32_t stream_cap, uint32_t qp_sum,
                 struct panvk_video_enc_pass *pass, char *why, size_t why_size);
   void (*ref_update)(struct panvk_video_session *session,
                      const void *translated, uint32_t size,
                      const struct panvk_video_enc_frame *frame);
   int (*rewrite)(struct panvk_video_session *session, const void *out,
                  uint32_t out_size, uint8_t *stream, uint32_t stream_cap,
                  uint8_t *scratch, uint32_t scratch_cap,
                  struct panvk_video_enc_pass *pass, char *why, size_t why_size);
};

/* H.264 的换算函数与执行接点（panvk_video_enc_h264.c）：换算的形状与
 * panvk_video_cmd.h 的 panvk_video_enc_translate_fn 相同（同一个签名，那个头定义
 * 的类型与之互换），接点表见上面的 struct panvk_video_enc_ops。两者都由建会话
 * 一处按编码格式装：换算进录制的表，接点进会话的 ops。 */
bool
panvk_video_enc_h264_translate(struct panvk_video_cmd_buffer *cmd,
                               VkVideoSessionKHR session,
                               VkVideoSessionParametersKHR parameters,
                               uint32_t codec,
                               const VkVideoEncodeInfoKHR *pEncodeInfo,
                               struct panvk_video_cmd_translated *out,
                               char *why, size_t why_size);

extern const struct panvk_video_enc_ops panvk_video_enc_h264_ops;

/* H.265 的换算函数与执行接点（panvk_video_enc_h265.c），与 H.264 的两条同形：换算的
 * 签名与 panvk_video_enc_translate_fn 相同，接点表见上面的 struct
 * panvk_video_enc_ops。两者都由建会话一处按编码格式装：换算进录制的表，接点进会话的
 * ops。 */
bool
panvk_video_enc_h265_translate(struct panvk_video_cmd_buffer *cmd,
                               VkVideoSessionKHR session,
                               VkVideoSessionParametersKHR parameters,
                               uint32_t codec,
                               const VkVideoEncodeInfoKHR *pEncodeInfo,
                               struct panvk_video_cmd_translated *out,
                               char *why, size_t why_size);

extern const struct panvk_video_enc_ops panvk_video_enc_h265_ops;

/* 换算块的头：格式的换算函数经 panvk_video_enc_translate_alloc 取块，头的四项
 * 由换算填；格式自己的结构接在头之后。工作线程执行
 * 一帧时读头的四项、写回结局与反馈的三项，查询与反馈查询从这里取。这与
 * 解码一侧把结局写在换算块头里的做法相同：记录复位或销毁时换算块随之放掉，因此不
 * 需要按记录地址另记表。 */
struct panvk_video_enc_exec_head {
   /* 换算时填 */
   uint32_t frame_type;  /* VENC_FRAME_IDR、_P 或 _I */
   uint32_t non_ref;     /* 1 = 本帧不作参考 */
   uint32_t coded_width; /* 本帧的 codedExtent */
   uint32_t coded_height;
   /* 编码核编的图像尺寸，交编码库作编码宽高、算重建帧的布局：H.264 等于 codedExtent
    * （库按宏块取整，SPS 的宏块数与裁剪在换算时已与它核过）；H.265 是 SPS 的
    * pic_width/height_in_luma_samples（见 panvk_video_enc_rules.h 的
    * panvk_video_enc_h265_coded_size）。 */
   uint32_t enc_width;
   uint32_t enc_height;
   /* 1 = 本帧的片 NAL 要在结果判定之后经格式的 rewrite 接点改写（H.264 的 SPS 是
    * POC 类型 2，硬件按类型 0 写片头）。 */
   uint32_t slice_rewrite;
   /* 执行时填 */
   int32_t status;           /* VK_QUERY_RESULT_STATUS_* */
   uint32_t feedback_offset; /* 恒 0：码流从 dstBufferOffset 起写 */
   uint32_t feedback_bytes;  /* 结果判定给的片 NAL 字节数 */
   uint32_t override_bits;   /* 覆盖位（记录里的值原样带出） */
};

/* 一次换算的块：头加格式自己的 bytes 字节，经 panvk_video_cmd_alloc 申请（随记录
 * 释放）。out->data 是整块的起点（记录释放时按它释放），out->size 是头加格式的字节
 * 数；函数回格式结构的起点（data 之后 sizeof(head) 处）。申请失败时回 NULL，命令
 * 缓冲已置 VK_ERROR_OUT_OF_HOST_MEMORY。 */
void *
panvk_video_enc_translate_alloc(struct panvk_video_cmd_buffer *cmd,
                                uint32_t bytes,
                                struct panvk_video_cmd_translated *out);

/* 换算块的头；块不存在或小于头时回 NULL。 */
struct panvk_video_enc_exec_head *
panvk_video_enc_translate_head(const struct panvk_video_cmd_translated *translated);

/* ---- 编码会话部分 ------------------------------------------------------------- */

struct panvk_video_enc_session {
   /* 取值是 enum panvk_video_enc_codec（panvk_video_enc_rules.h）。本头不包含那个
    * 头，以免把编码库的头带进包含本头的源文件。 */
   uint32_t codec;

   /* 编码执行与拆会话之间互斥。取得次序固定为会话对象的 lock → 本锁：拆会话在
    * 会话对象的锁里调 panvk_video_enc_session_finish，本锁由该函数自己取。 */
   simple_mtx_t lock;

   bool initialized; /* 第一个 RESET 之后为真；此前执行编码记录按 ERROR */
   uint32_t dpb_slots;

   struct panvk_video_enc_rc_state rc;
   struct panvk_video_enc_ref_state refs;
   struct panvk_video_enc_intra_memory intra;

   /* 每个 DPB 槽最近一次实际写进去的帧尺寸（见 struct
    * panvk_video_enc_slot_extent）。编码完成一帧时按 setup 槽的槽号写；CONTROL 的
    * RESET 与参考状态一起清空。只有工作线程在编码锁里读写。 */
   struct panvk_video_enc_slot_extent slot_written[PANVK_VIDEO_ENC_DPB_SLOTS_MAX];

   /* 编码格式的执行接点（见 struct panvk_video_enc_ops）：建会话时按格式填；NULL 或
    * 四个接点缺一个时执行一帧按 ERROR 处理。 */
   const struct panvk_video_enc_ops *ops;

   /* 写表接点交回的库出参（布局、参数集、一帧的出参）的存放区。只有工作线程在编码
    * 锁里读写，重编的第二遍覆盖它。容量 PANVK_VIDEO_ENC_PASS_BYTES，按 8 字节对齐
    * 放（库的结构里有 64 位字段）。 */
   uint64_t pass[PANVK_VIDEO_ENC_PASS_BYTES / 8];
};

/* ---- 四个会话入口 ------------------------------------------------------------- */

/* 建编码会话：核对入参（次序见 .c 的注释）、分配会话对象与编码状态，成功后写
 * *pVideoSession。失败时原因已写一行，会话对象与编码状态都已放净。 */
VkResult
panvk_video_enc_session_create(struct panvk_device *device,
                               const VkVideoSessionCreateInfoKHR *pCreateInfo,
                               const VkAllocationCallbacks *pAllocator,
                               VkVideoSessionKHR *pVideoSession);

/* 拆编码会话部分：调用方持会话对象的 lock。持本锁 → 放码率状态与参考状态 →
 * 解锁 → 放编码状态。pAllocator 与建会话时给的那一份相同（编码状态按它分配）。
 * 会话内存由应用释放，本函数不解映射它。 */
void
panvk_video_enc_session_finish(struct panvk_video_session *session,
                               const VkAllocationCallbacks *pAllocator);

/* 会话内存需求：maxDpbSlots 为 0 时报一项（索引 0、一份重建帧、对齐 65536、全部
 * 内存类型），其余报 0 项。pMemoryRequirements 为 NULL 时只写个数；数组装不下时
 * 回 VK_INCOMPLETE。 */
VkResult
panvk_video_enc_session_memory_requirements(
   struct panvk_video_session *session, uint32_t *pMemoryRequirementsCount,
   VkVideoSessionMemoryRequirementsKHR *pMemoryRequirements);

/* 绑会话内存：受理索引 0 的一项，记下内存对象、偏移与字节数，此后由编码使用。
 * 下列六类情形都是应用违反了规范的参数约束（未定义行为）：个数非 0 而数组为空、
 * 个数不是 1、索引不为 0、句柄为空、重复绑定、有 DPB 槽的会话（maxDpbSlots 非 0）
 * 给了绑定。出现任一类时写一行原因（对象、字段与取值；同一原因只写第一次）、忽略
 * 这项绑定，回 VK_SUCCESS。
 * 理由：vkBindVideoSessionMemoryKHR 的 errorcodes 只有 VK_ERROR_OUT_OF_HOST_MEMORY、
 * VK_ERROR_OUT_OF_DEVICE_MEMORY、VK_ERROR_UNKNOWN 与 VK_ERROR_VALIDATION_FAILED，
 * 没有可用于参数错误的返回码；解码会话一侧对同类情形同样记一行后忽略。只编帧内的
 * 会话最终没绑上内存时不会静默运行错：执行一帧回错误并写一行原因。 */
VkResult
panvk_video_enc_session_bind_memory(
   struct panvk_video_session *session, uint32_t bindSessionMemoryInfoCount,
   const VkBindVideoSessionMemoryInfoKHR *pBindSessionMemoryInfos);

/* ---- 会话参数的覆盖与取回 ------------------------------------------------------ */

/* 一次覆盖里改过的一项：字段名（与标准结构的成员同名）、原值与新值。 */
struct panvk_video_enc_ps_change {
   const char *field;
   int64_t before;
   int64_t after;
};

/* 一份参数集覆盖的结果（覆盖函数的出参，单测与日志用）：
 *   · changed：至少有一项被改过，决定该参数集编号的"改过"位；
 *   · unsupported_field 与 unsupported_value：应用给的取值规范未定义（例如
 *     profile_idc、pic_order_cnt_type 的 INVALID），这类取值不改，由调用方写一行
 *     原因；没有时为 NULL 与 0；
 *   · changes 与 count：改过的字段与前后取值，按覆盖表的次序，装不下时 count 停在
 *     上限（某个表能改的项数远小于上限，见 panvk_video_enc_params.c 的注释）。 */
#define PANVK_VIDEO_ENC_PS_MAX_CHANGES 32

struct panvk_video_enc_ps_override {
   bool changed;
   const char *unsupported_field;
   int64_t unsupported_value;
   uint32_t count;
   struct panvk_video_enc_ps_change changes[PANVK_VIDEO_ENC_PS_MAX_CHANGES];
};

/* 覆盖一份参数集：把硬件不能照办的字段改成编码库的取值。纯函数——只写参数结构与
 * 出参，不写日志、不分配内存、没有全局状态。每一项的依据写在
 * panvk_video_enc_params.c 的表里。
 *
 * profile_idc 是编码 profile（H.264 的 PPS 两项按它定：transform_8x8_mode_flag 只在
 * 100 保留，entropy_coding_mode_flag 在 66 置 0）。out 可为 NULL，此时只写结构。 */
void
panvk_video_enc_override_h264_sps(StdVideoH264SequenceParameterSet *sps,
                                  struct panvk_video_enc_ps_override *out);

void
panvk_video_enc_override_h264_pps(StdVideoH264PictureParameterSet *pps,
                                  StdVideoH264ProfileIdc profile_idc,
                                  struct panvk_video_enc_ps_override *out);

void
panvk_video_enc_override_h265_vps(StdVideoH265VideoParameterSet *vps,
                                  struct panvk_video_enc_ps_override *out);

void
panvk_video_enc_override_h265_sps(StdVideoH265SequenceParameterSet *sps,
                                  struct panvk_video_enc_ps_override *out);

void
panvk_video_enc_override_h265_pps(StdVideoH265PictureParameterSet *pps,
                                  struct panvk_video_enc_ps_override *out);

/* ---- 覆盖位的位 --------------------------------------------------------------- */

/* 一帧的覆盖位：本帧用到的参数集与片头里被驱动改过的项。编码反馈查询的
 * BITSTREAM_HAS_OVERRIDES 与命令记录的 override_bits（panvk_video_cmd.h）按这一套
 * 位算，参数集一侧的查询（下面的 panvk_video_enc_params_override_bits）也回这一套位，
 * 两处不各立一套语义。
 *
 * 每一位对应什么：
 *   · PARAMETER_SET：本帧用到的参数集里有被驱动改过的一份。H.264 看 SPS 与 PPS，
 *     H.265 看 VPS、SPS 与 PPS；任一份改过就置这一位。不按参数集种类分成几位：覆盖位
 *     要回答的只是"这一帧的参数集或片头被驱动改过"，分种类的位没有地方用。
 *   · 其余各位是片头比较：应用的片头（H.265 另有 picture info 的两个标志）与硬件
 *     写的取值不同的那一项。置位由 panvk_video_enc_cmd.c 的两个纯函数做。 */
enum panvk_video_enc_cmd_override_bit {
   /* 本帧用的参数集被驱动改过（H.264：SPS 或 PPS；H.265：VPS、SPS 或 PPS） */
   PANVK_VIDEO_ENC_CMD_OVERRIDE_PARAMETER_SET = 1u << 0,
   /* H.264 与 H.265：num_ref_idx_active_override_flag */
   PANVK_VIDEO_ENC_CMD_OVERRIDE_REF_IDX = 1u << 1,
   /* H.264：cabac_init_idc */
   PANVK_VIDEO_ENC_CMD_OVERRIDE_CABAC_INIT = 1u << 2,
   /* H.265：slice_temporal_mvp_enabled_flag（在 picture info 的 flags 里） */
   PANVK_VIDEO_ENC_CMD_OVERRIDE_TMVP = 1u << 3,
   /* H.265：short_term_ref_pic_set_sps_flag（同上） */
   PANVK_VIDEO_ENC_CMD_OVERRIDE_RPS = 1u << 4,
   /* H.265：collocated_from_l0_flag */
   PANVK_VIDEO_ENC_CMD_OVERRIDE_COLLOCATED = 1u << 5,
   /* H.265：MaxNumMergeCand */
   PANVK_VIDEO_ENC_CMD_OVERRIDE_MERGE = 1u << 6,
};

/* 本帧用到的参数集里哪些被驱动改过，按上面的位给出：改过就回 PARAMETER_SET 一位，
 * 否则回 0。
 *
 * params 是 BEGIN_CODING 绑定的参数对象（VK_NULL_HANDLE 也可以）；codec 取
 * enum panvk_video_enc_codec；三个编号是本帧的参数集编号，H.264 用 sps_id 与 pps_id
 * （vps_id 不看），H.265 三个都看。
 *
 * 这是查询，不是拒绝：句柄为空、对象不是编码对象、对象与 codec 的编码格式不符、编号
 * 超出该种类的取值域、对象里没有该编号的参数集，都回 0 且不写原因。原因：调用方在
 * 录制时查出这一帧的位，不合格的帧另有拒绝路径写原因，这一处再写会把同一条原因写两
 * 遍。
 *
 * 取值在调用时刻读出：录制时查完，此后参数对象被更新不影响已经记下的记录（设计第 10
 * 条）。 */
uint32_t
panvk_video_enc_params_override_bits(
   const struct vk_video_session_parameters *params, uint32_t codec,
   uint32_t vps_id, uint32_t sps_id, uint32_t pps_id);

/* 建编码的会话参数对象：外层结构带各参数集种类的"改过"位图，运行时建好之后对每个
 * 参数集调覆盖函数。以另一个参数对象作模板时位图随模板复制。失败时写完原因并放净。 */
VkResult
panvk_video_enc_params_create(
   struct panvk_device *device,
   const VkVideoSessionParametersCreateInfoKHR *pCreateInfo,
   const VkAllocationCallbacks *pAllocator,
   VkVideoSessionParametersKHR *pVideoSessionParameters);

/* 更新编码的会话参数对象：先调运行时追加，再对全部参数集重运行覆盖（已覆盖过的不再
 * 变），新出现的改动按编号置位。 */
VkResult
panvk_video_enc_params_update(
   struct vk_video_session_parameters *vk_params,
   const VkVideoSessionParametersUpdateInfoKHR *pUpdateInfo);

/* vkGetEncodedVideoSessionParametersKHR 的实现：按取回信息写出改过的参数集码流，
 * 覆盖位按该编号的"改过"位如实填。 */
VkResult
panvk_video_enc_params_get_encoded(
   VkDevice device,
   const VkVideoEncodeSessionParametersGetInfoKHR *pVideoSessionParametersInfo,
   VkVideoEncodeSessionParametersFeedbackInfoKHR *pFeedbackInfo,
   size_t *pDataSize, void *pData);

/* ---- 编码执行各段取用的状态 ---------------------------------------------------- */

/* 编码格式（enum panvk_video_enc_codec 的取值）。 */
uint32_t
panvk_video_enc_session_codec(const struct panvk_video_session *session);

/* 码率状态与参考状态。指针在本会话存活期间不变，调用方持编码锁之后再读写。 */
struct panvk_video_enc_rc_state *
panvk_video_enc_session_rc(struct panvk_video_session *session);

struct panvk_video_enc_ref_state *
panvk_video_enc_session_refs(struct panvk_video_session *session);

/* 会话是否已初始化：第一个 RESET 之前为假，此时编码记录按 ERROR 处理。 */
bool
panvk_video_enc_session_initialized(const struct panvk_video_session *session);

/* RESET：码率状态回 DEFAULT 与固定 QP、参考状态清空、置已初始化。调用方持编码锁。 */
void
panvk_video_enc_session_reset(struct panvk_video_session *session);

/* 只编帧内的会话内存：未绑定时回 false；绑定时写出内存对象、偏移与字节数，供执行
 * 时经解码模块的内存对象取 32 位地址。没有这份绑定的会话（maxDpbSlots 非 0）也回
 * false。 */
bool
panvk_video_enc_session_intra_memory(const struct panvk_video_session *session,
                                     VkDeviceMemory *out_memory,
                                     uint64_t *out_offset, uint64_t *out_size);

/* 编码锁：执行一帧期间由工作线程持，RESET 与读码率、参考状态也在此锁里。 */
void
panvk_video_enc_session_lock(struct panvk_video_session *session);

void
panvk_video_enc_session_unlock(struct panvk_video_session *session);

/* ---- 码率控制的换算与接点 ------------------------------------------------------ */

/* 下面几个结构定义在编码库的 venc_rc.h 里，本头只用指针，所以只声明标签：定义这些
 * 结构的是包含 venc_rc.h 的 panvk_video_enc_*.c（以及主机单测），它们与这里的标签
 * 是同一个类型。调用方要声明 VENC_RC_CFG、VENC_RC_RESULT 一类对象，须自己包含
 * venc_rc.h。 */

struct VENC_RC_CFG;
struct VENC_RC_ERROR;
struct VENC_RC_FRAME;
struct VENC_RC_RESULT;

/* panvk_video_enc_rc_cfg 的结论。CBR、VBR 给出编码库的配置（MODEL）；DEFAULT 与
 * DISABLED 不进库的模型，没有配置（FIXED_QP）；参数被拒（REJECTED），原因在 err，
 * 已写一行日志。 */
enum panvk_video_enc_rc_cfg_result {
   PANVK_VIDEO_ENC_RC_CFG_REJECTED = 0,
   PANVK_VIDEO_ENC_RC_CFG_MODEL,
   PANVK_VIDEO_ENC_RC_CFG_FIXED_QP,
};

/* 把应用的码率控制参数换算成编码库的码率配置，不写会话状态、不分配内存、没有全局
 * 可写状态，任何线程可调（录制时由 vkCmdEncodeVideoKHR 的录制一段调）。
 *
 * rc 是录制时填的那份码率状态（只读 model 之前的字段，见
 * PANVK_VIDEO_ENC_RC_PARAMS_BYTES），width 与 height 是编码的 codedExtent。
 *
 * 换算的取值：
 *   · DEFAULT 与 DISABLED 不进库的模型，cfg 全 0；
 *   · CBR 写 Mode = VENC_RC_MODE_CBR；VBR 写 Mode = VENC_RC_MODE_PEAK_VBR 与
 *     PeakBps = 峰值；
 *   · TargetBps = 目标码率，收 1 kbit/s～800 Mbit/s；VBR 的峰值收 目标码率～
 *     800 Mbit/s；
 *   · FpsNum、FpsDen = 第 0 层的帧率，收 0 以外的值、分母不超过 65535、帧率不小于
 *     1 帧/秒；
 *   · GopLen = gopFrameCount；
 *   · QpInit = VENC_RC_QP_AUTO（库对首个 I 帧按目标位数查表）；
 *   · QpDeltaIp = 2（MPP 编码工具的缺省，与 D3D12 一侧相同）；
 *   · useMinQp 为真时 QpMinI、QpMinP 取第 0 层 minQp 的 qpI 与 qpP，否则都取库的
 *     缺省下限 10；useMaxQp 为真时 QpMaxI、QpMaxP 取 maxQp 的两项，否则都取 51；
 *   · virtualBufferSizeInMs 只有库的低延迟模式用，本实现的两种模式不用：非 0 时写一
 *     行日志、不写 BufferMs。
 * 最后调 venc_rc_check_config 核一遍。被拒时 err 给出库的原因码、字段名与取值。 */
enum panvk_video_enc_rc_cfg_result
panvk_video_enc_rc_cfg(const struct panvk_video_enc_rc_state *rc,
                       uint32_t width, uint32_t height,
                       struct VENC_RC_CFG *cfg,
                       struct VENC_RC_ERROR *err);

/* 以下接点都由工作线程在编码锁里调（执行 CONTROL 记录与执行一帧各在其中），返回 0
 * 表示成功、-EINVAL 表示这次调用作废（原因已写一行日志，同一原因只写第一次）。
 * 队列绑定了工作线程之后，不在工作线程上的调用回 -EINVAL；队列还没有绑定时
 * （建会话之后、第一次执行之前）不判定线程，主机单测因此不必建队列。 */

/* CONTROL 记录里的码率部分：把录制时复制的那份状态记进会话，并按 cfg 写模型初值。
 * recorded 是录制时填的那份（只读 model 之前的字段）；cfg 是该份状态经
 * panvk_video_enc_rc_cfg 换算的结果，DEFAULT 与 DISABLED 传 NULL（不进模型，模型
 * 清空）。会话此前有模型时按 venc_rc_reinit 重建（保留 I 帧附加修正），没有时
 * venc_rc_init。被拒时会话的码率状态与模型都保持调用前的样子，写一行原因。 */
int
panvk_video_enc_rc_control(struct panvk_video_session *session,
                           const struct panvk_video_enc_rc_state *recorded,
                           const struct VENC_RC_CFG *cfg);

/* 帧开始：写出本帧的帧 QP 与（CBR、VBR 时）本帧的决定。
 *
 * frame_type 取编码库的帧类型 VENC_FRAME_IDR（0）、VENC_FRAME_P（1）、VENC_FRAME_I
 * （2），库按它换成码率模型的 I 帧与 P 帧。constant_qp 是本帧的
 * VkVideoEncodeH264NaluSliceInfoKHR::constantQp（H.265 是同名的
 * VkVideoEncodeH265SliceSegmentInfoKHR::constantQp），只有 DISABLED 用它。
 *
 * *qp：DEFAULT 回会话的固定 QP（VENC_RC_CQP_DEFAULT_QP = 26）；DISABLED 回
 * constant_qp，超出 0～51 时拒绝；CBR、VBR 回模型给出的帧 QP。
 *
 * *frame：CBR、VBR 时指向会话里的本帧决定，交给 venc_h264_build_ext（H.265 是
 * venc_h265_build_ext）的 In->Rc 与下面的重编、帧结束使用；DEFAULT、DISABLED 时为
 * NULL（库的固定 QP 路径不接收本帧的决定）。指针在下一帧开始或 RESET 之前有效。
 *
 * 重编之后的第二遍不要为本帧再调本函数：panvk_video_enc_rc_reencode 已就地更新会话里
 * 的本帧决定，第二遍直接用它；再调本函数会清掉"已重编过一次"的标志并按状态重算 QP，
 * 既丢重编后的 QP，也可能超过两遍。 */
int
panvk_video_enc_rc_frame_start(struct panvk_video_session *session,
                               uint32_t frame_type, int32_t constant_qp,
                               uint32_t *qp, struct VENC_RC_FRAME **frame);

/* 帧结束：把本帧的结果交给模型推进状态。result 是库换算出的实际位数、宏块 QP 之和
 * 与块数（venc_h264_rc_result 或 venc_h265_rc_result 的出参）；preceding_bytes 是
 * 应用写在本帧之前的外部编码字节数（VkVideoEncodeH264NaluSliceInfoKHR 的
 * precedingExternallyEncodedBytes，一张一片时就是本帧的），按 8 位加进位数。
 *
 * 只在该帧确实执行完并换算成功之后调一次；没有走完的帧调
 * panvk_video_enc_rc_skip，不进模型。DEFAULT、DISABLED 没有模型，调用什么都不做。 */
int
panvk_video_enc_rc_frame_end(struct panvk_video_session *session,
                             const struct VENC_RC_RESULT *result,
                             uint32_t preceding_bytes);

/* 单帧超标重编判定：第一遍执行完之后调。库判定这一遍的位数触发超标、且帧 QP 还低于
 * 上限时就地更新本帧的决定（Qp、Ratio、CurScaleQp），*qp 写出重编要用的帧 QP，回 1；
 * 不触发时回 0，*qp 不动。库拒绝这个结果时回 0 并写一行原因（保留第一遍）。本帧已
 * 重编过一次时回 0（重编最多两遍）并写一行原因。结果或会话缺失、会话没有编码状态、
 * 本帧没有开始或已经结束、不在工作线程上时回 -EINVAL（原因已写一行，调用方按"保留
 * 第一遍"处理）。重编之后要再调一次 panvk_video_enc_rc_frame_end，交的是第二遍的
 * 结果。DEFAULT、DISABLED 回 0。
 *
 * 第二遍不要再调 panvk_video_enc_rc_frame_start：本函数已就地更新会话里的本帧决定
 * （VENC_RC_FRAME），第二遍用这一份；再调帧开始会清掉"已重编过一次"的标志并按状态
 * 重算 QP，既丢重编后的 QP，也可能超过两遍。 */
int
panvk_video_enc_rc_reencode(struct panvk_video_session *session,
                            const struct VENC_RC_RESULT *result,
                            uint32_t *qp);

/* 没有走完的帧（写表被拒、提交失败、等待栏失败、结果取不到或不属于本帧、结果判定不
 * 通过、结果换算失败等）：不调帧结束，写一行原因，本帧不进模型。step 是失败的一步的
 * 短名（例如 "build"、"submit"），只用于日志。下一帧的帧开始因此拿到与"这一帧不存
 * 在"相同的决定。
 *
 * 等栅栏超时不在这一类里：超时之后仍取一次结果，判定为"完成"时按成功帧结束——那一帧
 * 确实编完、位数已经花掉，把它当失败帧跳过会让码率模型的位数与实际不符（与 D3D12 一
 * 侧相同）；判定为超时、失败一类时才在这里跳过。 */
int
panvk_video_enc_rc_skip(struct panvk_video_session *session, const char *step);

/* ---- 执行 ENCODE 与 CONTROL 记录（工作线程，panvk_video_enc_exec.c） ---------- */

/* 执行一帧（14 步见 panvk_video_enc_exec.c 的文件头；次序即判定次序）：取会话锁、
 * 核绑定、参考核对、取地址、码率帧开始、写表、提交、CPU 等、按用户序号经 0xE0A 取
 * 结果、结果判定、重编、参考状态与反馈、每帧一行日志。结局写进记录的执行上下文
 * （换算块的头），查询由调用方在返回之后写。回 0 继续执行后面的记录，-ENODEV 设备
 * 丢失（已置队列丢失，本段后面的记录都不执行）。 */
int
panvk_video_encode_frame(struct panvk_video_queue *queue,
                         struct panvk_video_session *session,
                         const struct panvk_video_cmd_encode *encode);

/* 一条 ENCODE 记录的执行结局（VK_QUERY_RESULT_STATUS_COMPLETE_KHR 等）：与解码一侧
 * 的 panvk_video_decode_record_result 同一口径——录制时标为不合格、换算块缺失或还
 * 没有执行过的记录回 ERROR。 */
int32_t
panvk_video_encode_status(const struct panvk_video_cmd_encode *encode);

/* 一条 ENCODE 记录的执行上下文（状态与反馈三项）：执行过的记录回 true 并写出换算
 * 块的头，其余回 false（*out 清零）。编码反馈查询从这里取偏移、字节数、覆盖位与
 * 状态。 */
bool
panvk_video_encode_feedback(const struct panvk_video_cmd_encode *encode,
                            struct panvk_video_enc_exec_head *out);

/* 执行一条 CONTROL 记录（工作线程）：RESET 把会话的码率状态置回 DEFAULT 与固定 QP、
 * 清空参考状态并置"已初始化"；ENCODE_RATE_CONTROL 按记录的码率副本与它在本会话的
 * maxCodedExtent 上换算出的配置写进会话（录制时被拒的记录不改会话状态，只写一行）；
 * ENCODE_QUALITY_LEVEL 只有 0 级，不做事。回 0。 */
int
panvk_video_enc_control(struct panvk_video_queue *queue,
                        struct panvk_video_session *session,
                        const struct panvk_video_cmd_control *control);

/* 编码操作（H.264、H.265 与 AV1 三种编码操作）的判定：建会话入口按它把编码与解码
 * 分成两支。AV1 编码也走编码一支，由编码的 profile 规则拒绝（本模块只做两种格式）。 */
static inline bool
panvk_video_enc_is_encode_op(VkVideoCodecOperationFlagsKHR op)
{
   return (op & (VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR |
                 VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR |
                 VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR)) != 0u;
}

#ifdef __cplusplus
}
#endif

#endif /* PANVK_VIDEO_ENC_H */
