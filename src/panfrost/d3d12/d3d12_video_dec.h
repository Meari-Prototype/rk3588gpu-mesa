/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 解码器与解码器堆两个对象（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 解码器只存配置：profile GUID、公共层的编码格式号、隔行类型与录制计数。解码器
 * 堆存配置（profile、宽高、输出格式、DPB 个数）与跨帧状态：一块 vcore_c_dec_size()
 * 字节的 VideoCoreDecoder 存放区、一把与工作线程互斥的锁、绑定状态（当前队列、
 * 两份影子上下文、建块与否），以及 10 位格式的紧凑参考面表。两个对象都在运行时
 * 给的私有内存里就地构造，创建时清成零值，此后整段私有内存都归本模块。
 *
 * 堆的私有区在对象头之后一次给足存放区与紧凑面表，pfnCalcPrivateVideoDecoderHeapSize
 * 回的和就是这三段：建堆不再分配主机内存，失败路径只有核对。存放区与面表的起点
 * 由对象头算出（下面的两个取址函数），不另存指针。
 *
 * 建块（VideoCoreDecBuild）不在这里：建堆时还不知道堆会在哪条队列上用，第一次
 * 执行时才建。本头另定义一条解码命令的记录与一帧的结果，声明录制入口
 * pfnDecodeFrame、队列销毁时的解绑入口、执行器表里 DECODE_FRAME 一行的实现与工作
 * 线程上执行一帧的三段；录制在 d3d12_video_dec_record.c，执行器那一行与工作线程的
 * 任务在 d3d12_video_dec_exec.c，解绑与其余三段在 d3d12_video_dec_core.cpp。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_DEC_H
#define D3D12_VIDEO_DEC_H

#include "d3d12_adapter.h"
#include "d3d12_video_aux.h"
#include "d3d12_video_dec_rules.h"
#include "d3d12_video_res.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;
struct d3d12_queue;
struct d3d12_heap;
struct d3d12_resource;
struct d3d12_video_worker;
struct d3d12_video_res_layout;
/* 执行器对象与执行函数：一帧的录制入口把这一条记录交给延后段执行，执行函数由
 * 执行器表按记录种类查到（d3d12_video_exec.h）。 */
struct d3d12_video_exec;

/* 两个对象的魔数，取 "VDEC" 与 "VDHP" 的 ASCII 值。 */
#define D3D12_VIDEO_DECODER_MAGIC 0x43454456u
#define D3D12_VIDEO_DECODER_HEAP_MAGIC 0x50484456u

/* 存放区与紧凑面表的起点按 8 字节对齐：对象头由运行时的私有内存给出，至少有
 * 指针的对齐；VideoCoreDecoder 只含指针与 64 位量。 */
#define D3D12_VIDEO_DEC_ALIGN 8u

/* 解码器对象：profile 按 16 字节存（与 GUID 同布局），codec 是公共层的编码格式号
 * （VcoreCCodec，也是 profile 计划的行下标），interlace 取
 * D3D12DDI_VIDEO_CODED_INTERLACE_TYPE_0020 的取值（只建逐行）。frames 是录制
 * 计数，日志与结果里的帧号由它给出。 */
struct d3d12_video_decoder {
   uint32_t magic;
   unsigned char profile[16];
   uint32_t codec;
   uint32_t interlace;
   uint32_t frames;
};

/* 一块驱动自有的视频内存：CPU 可见的堆、它的 32 位视频地址、后端缓冲与 CPU
 * 指针。建法与拆法在 d3d12_video_dec_core.cpp（照命令池的临时缓冲）。视频单元
 * 只认 4 GiB 以下的地址；cpu 常驻映射，map 与 unmap 只是取用它。
 *
 * 10 位格式的紧凑参考面按 DXVA 表面号一项一块，记在解码器堆的面表里；解码时转换
 * 的后处理块与参考纹理为空时的堆内原生面也各是一块，记在堆对象上。 */
struct d3d12_video_dec_block {
   struct d3d12_heap *heap;
   uint64_t va32;
   uint64_t gpu_va;
   void *cpu;
   void *buffer;
   uint64_t size;
};

/* 解码时转换的后处理块里三段的起点：层参数块从块头（0）起，结构 352 字节，前 512
 * 字节留给它（按 256 取整）；输出参数块从 512 起，结构 160 字节；中间缓冲（RGBA16F，
 * 宽 × 高 × 8 字节，按 4096 取整）从 768 起。 */
#define D3D12_VIDEO_DEC_POST_OUTPUT_OFFSET 512u
#define D3D12_VIDEO_DEC_POST_INTER_OFFSET 768u

/* 解码器堆对象。profile 与解码器同一份 16 字节；codec 取计划的行下标；width 与
 * height 是建堆时的样本尺寸；format 是 DXGI_FORMAT 的取值；dpb_count 是
 * MaxDecodePictureBufferCount。
 *
 * core_bytes 是 vcore_c_dec_size() 的取值，存放区与面表的起点按它算。lock 只在
 * 工作线程与拆堆之间互斥，录制入口不取它。绑定状态与 built 由执行一侧填：queue
 * 是当前绑定的队列（NULL = 未绑定），node_home 是单元 1 的影子上下文、node_job
 * 是 AV1 用的单元 2 的影子上下文（两者都是不透明的上下文句柄），build_frame 与
 * build_reason 记上一次建块失败的帧号与原因。next 是堆对象的登记链，建堆挂上、
 * 拆堆摘掉，队列销毁时按它找出绑在那条队列上的堆。
 *
 * worker 是正在这个堆上执行一帧的工作线程，只在执行一侧持 lock 的那一段里非空
 * （公共层的提交与接力要用它；struct d3d12_video_worker 只在任务的 run 之内
 * 有效，别处不得保存它）。logged 是本层的限频位（每种原因一位），exec_logged 是
 * 执行一侧的限频位（同样每种原因一位），exec_key_lines 是执行一侧关键行的限频
 * 计数。
 *
 * keep_va 为 1 表示某一次等待没有等到作业完成（队列销毁时解绑发现，且不是设备
 * 丢失）：那些块的 32 位地址不能解映射，拆堆时按公共层的 keep_va 放块，块与驱动
 * 自有的堆都留着，由系统在分配销毁时收回。
 *
 * post_block 是解码时转换的后处理块：层参数块、输出参数块与中间缓冲在同一块里，
 * CPU 常驻映射；post_bytes 是块的大小，post_width 与 post_height 是建块时的输出
 * 宽高（输出宽或高变大时先等这个堆的最后一个作业再拆旧建新，不缩小）。native_surface
 * 是参考纹理为空时解码写入的堆内原生面，布局与同格式、同尺寸的视频资源相同，每堆
 * 一块、与堆同寿命。两块都在拆堆时放。 */
struct d3d12_video_decoder_heap {
   uint32_t magic;
   struct d3d12_device *dev;
   unsigned char profile[16];
   uint32_t codec;
   uint32_t width;
   uint32_t height;
   uint32_t format;
   uint32_t dpb_count;
   size_t core_bytes;
   SRWLOCK lock;
   struct d3d12_queue *queue;
   void *node_home;
   void *node_job;
   int built;
   uint32_t build_frame;
   const char *build_reason;
   struct d3d12_video_worker *worker;
   /* 本帧写表提交的用户序号与那次提交所在的角色（D3D12_VIDEO_ROLE_SHADOW_MAIN
    * 或 SHADOW_AUX）。由提交接点写、由 core_frame 交回结果结构；每一帧在调结束帧
    * 之前清零，没有提交的帧保持 0。解决统计的延后段按这两项读内核的结果环。 */
   uint64_t job_seq;
   uint32_t job_role;
   uint32_t logged;
   uint32_t exec_logged;
   unsigned exec_key_lines;
   int keep_va;
   struct d3d12_video_dec_block *post_block;
   uint64_t post_bytes;
   uint32_t post_width;
   uint32_t post_height;
   struct d3d12_video_dec_block *native_surface;
   struct d3d12_video_decoder_heap *next;
};

/* 一帧解码的结果：执行一侧在延后段的任务里写，此后由解码统计查询读队列上的
 * "最近一帧"。status 取 D3D12DDI_VIDEO_DECODE_STATUS_0020 的取值（设备已移除时
 * 为 D3D12_VIDEO_DEC_STATUS_NONE，没有状态可写），mb_count 是本帧的宏块数
 * （64×64 的超级块按 16×16 折算；失败时为整帧的同一数），fence 是这一帧作业在
 * 影子上下文上的作业值，outcome 是公共层交回的 VideoCoreDecOutcome 取值；
 * seq 与 role 是提交时的用户序号与所在角色（没有提交的帧为 0），解码统计的延后段
 * 按它们到内核的 0xE0B 取这一帧的判定。
 *
 * skipped 为 1 表示这一帧受谓词管且判定为跳过：没有提交、没有解码，status 写
 * D3D12_VIDEO_DEC_STATUS_NONE，解码统计查询按"作业不存在"写全 0。
 *
 * slice_errors、slice_severe 与 missing_mbs 是公共层 VideoCoreDecOutcome 的同名三项
 * （只有 H.264 的帧填）：解码统计把它们与内核读回的解码核读数合在一起回答。 */
struct d3d12_video_dec_result {
   uint32_t status;
   uint32_t skipped;
   uint64_t mb_count;
   uint64_t fence;
   uint32_t outcome;
   uint64_t seq;
   uint32_t role;
   uint32_t slice_errors;
   uint32_t slice_severe;
   uint32_t missing_mbs;
};

/* 队列上的"最近一帧"：延后段的工作线程在写完记录、放堆锁之后调 store，此后
 * d3d12_video_dec_last_result 交出这一帧结果的副本。同一队列上后一帧的结果覆盖
 * 前一帧；队列销毁时 d3d12_video_dec_queue_gone 丢掉这一项（在那之后不访问队列
 * 对象）。
 *
 * 同一队列上的读写在同一个工作线程上按序执行，没有并发。队列对象是跨队列的一张
 * 表，取与放这一项用一把全局的 SRWLOCK，只护表与指针字段，不覆盖任何等待。没有
 * 执行过解码帧的队列返回 0、*out 清零。 */
void
d3d12_video_dec_result_store(struct d3d12_queue *queue,
                             const struct d3d12_video_dec_result *result);

int
d3d12_video_dec_last_result(struct d3d12_queue *queue,
                            struct d3d12_video_dec_result *out);

/* 丢掉队列上的"最近一帧"（队列销毁时调，此后不访问队列对象）。 */
void
d3d12_video_dec_result_drop(struct d3d12_queue *queue);

/* 参考帧的一项：资源、它的子资源，以及应用指着的那一个解码器堆（空表示与本帧
 * 同一个堆）。子资源按平面格式的号记，执行一侧按它算亮度的地址。 */
struct d3d12_video_dec_ref {
   struct d3d12_resource *resource;
   uint32_t subresource;
   struct d3d12_video_decoder_heap *heap;
};

/* 一帧的解码时转换（ConversionArguments 的副本）：解码写 reference，转换读它、
 * 写 output。reference 为空表示解码写进解码器堆自有的原生面（native_internal 为
 * 1），这一帧不作为参考。两个颜色空间与输出尺寸供执行一侧拼处理器描述，解码
 * 一侧的格式与尺寸取解码器堆的。 */
struct d3d12_video_dec_conv {
   int enable;
   struct d3d12_resource *reference;
   uint32_t reference_subresource;
   struct d3d12_resource *output;
   uint32_t output_subresource;
   uint32_t output_width;
   uint32_t output_height;
   uint32_t decode_color_space;
   uint32_t output_color_space;
   int native_internal;
};

/* 一帧的一个直方图分量：缓冲资源与从它起算的字节偏移。资源为空的项不算。 */
struct d3d12_video_dec_hist {
   struct d3d12_resource *resource;
   uint64_t offset;
};

/* 一条解码命令的记录：D3D12_VIDEO_CMD_DECODE_FRAME 记录的载荷，就是
 * d3d12_video_list_append 交回的指针。录制时核对入参之后，图像参数、量化矩阵、
 * 霍夫曼表、片控制与参考数组经 d3d12_video_list_copy 各拷一份，记录里存指针；
 * 副本在命令
 * 分配器复位之前有效，应用要等这一帧的完成栅栏之后才复位分配器。执行一侧在
 * 延后段的任务里读这些字段，写 result。
 *
 * queue 由执行器在调用线程上填（执行器对象上带着本批的队列），延后段的载荷是记录
 * 的一份副本，工作线程按它找本帧所在的队列；同一张列表在另一条队列上执行时改写这
 * 一项。exec_count 是这条记录被执行过几次（关键行只在第一次写，此后按限频），由
 * 工作线程经记录地址加一。predicate 是录制时从列表上抄下的谓词快照：active 为真时
 * 这一条受谓词管，工作线程先判定，跳过就不提交（也不做 10 位转换）。
 *
 * output 与 output_subresource 是解码写入的目标：不开转换时是应用给的目的资源；
 * 开转换时解码写参考纹理（应用给的 hDrvReferenceTexture2D），转换的目的
 * 另记在 conv。开转换且参考纹理为空时 output 为空，执行一侧写进解码器堆自有的
 * 原生面（conv.native_internal 为 1）。hist 是四个直方图分量的缓冲副本。 */
struct d3d12_video_dec_cmd {
   struct d3d12_video_decoder *decoder;
   struct d3d12_video_decoder_heap *heap;
   struct d3d12_queue *queue;
   uint32_t codec;
   uint32_t frame;
   unsigned exec_count;
   struct d3d12_video_predicate_snapshot predicate;
   struct d3d12_resource *output;
   uint32_t output_subresource;
   uint32_t output_plane;
   struct d3d12_video_dec_conv conv;
   struct d3d12_video_dec_hist hist[D3D12_VIDEO_DEC_HIST_COMPONENTS];
   struct d3d12_resource *bitstream;
   uint64_t bitstream_offset;
   uint64_t bitstream_size;
   uint32_t ref_count;
   struct d3d12_video_dec_ref *refs;
   const void *pic;
   uint32_t pic_size;
   const void *qm;
   uint32_t qm_size;
   const void *huff;
   uint32_t huff_size;
   void *slices;
   uint32_t slice_count;
   uint32_t slice_size;
   struct d3d12_video_dec_result result;
};

/* 一条 DECODE_FRAME 记录的最近一次执行结果与这一帧所用的解码器堆（只读）。记录的
 * 一方（d3d12_video_dec_run）在返回、信号 X 之前写好 result；解码统计的延后段在
 * 同一个工作线程上按记录次序排在这一帧之后，读到的是这一帧的结果。记录为空时返回 0
 * 并把两个出参清零；记录里没有堆（例如堆已拆）时 *out_heap 为空，其余照读。 */
static inline int
d3d12_video_dec_record_result(const void *payload,
                              struct d3d12_video_dec_result *out,
                              struct d3d12_video_decoder_heap **out_heap)
{
   const struct d3d12_video_dec_cmd *cmd =
      (const struct d3d12_video_dec_cmd *)payload;
   struct d3d12_video_dec_result zero = { 0 };

   if (out != NULL)
      *out = zero;
   if (out_heap != NULL)
      *out_heap = NULL;
   if (cmd == NULL)
      return 0;
   if (out != NULL)
      *out = cmd->result;
   if (out_heap != NULL)
      *out_heap = cmd->heap;
   return 1;
}

/* 把字节数按存放区的对齐取整。 */
static inline size_t
d3d12_video_dec_align(size_t bytes)
{
   return (bytes + (size_t)D3D12_VIDEO_DEC_ALIGN - 1u) &
          ~((size_t)D3D12_VIDEO_DEC_ALIGN - 1u);
}

/* 解码器堆的私有区字节数：对象头、存放区与紧凑面表三段各自按对齐取整之后的和。
 * 调用方传 vcore_c_dec_size()。 */
static inline size_t
d3d12_video_dec_heap_size(size_t core_bytes)
{
   return d3d12_video_dec_align(sizeof(struct d3d12_video_decoder_heap)) +
          d3d12_video_dec_align(core_bytes) +
          (size_t)D3D12_VIDEO_DEC_SURFACE_COUNT *
             sizeof(struct d3d12_video_dec_block);
}

/* 存放区（VideoCoreDecoder 的存放地址）与紧凑面表的起点。堆的 core_bytes 为 0
 * （没建出）时返回 NULL。 */
static inline void *
d3d12_video_dec_heap_core(struct d3d12_video_decoder_heap *heap)
{
   if (heap == NULL || heap->core_bytes == 0u)
      return NULL;
   return (unsigned char *)heap +
          d3d12_video_dec_align(sizeof(*heap));
}

static inline struct d3d12_video_dec_block *
d3d12_video_dec_heap_surfaces(struct d3d12_video_decoder_heap *heap)
{
   if (heap == NULL || heap->core_bytes == 0u)
      return NULL;
   return (struct d3d12_video_dec_block *)
      ((unsigned char *)heap +
       d3d12_video_dec_align(sizeof(*heap)) +
       d3d12_video_dec_align(heap->core_bytes));
}

/* 设备视频表的 6 项：解码器与解码器堆的建参大小、建、拆。原型照 WDK 头
 * D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 的成员类型（解码器 _0072、拆 _0021；堆
 * _0072、拆 _0032）。 */
SIZE_T APIENTRY
d3d12_video_dec_calc_private_decoder_size(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_DECODER_0072 *pArgs);

HRESULT APIENTRY
d3d12_video_dec_create_decoder(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_DECODER_0072 *pArgs,
   D3D12DDI_HVIDEODECODER_0020 hDrvVideoDecoder);

void APIENTRY
d3d12_video_dec_destroy_decoder(D3D12DDI_HDEVICE hDrvDevice,
                                D3D12DDI_HVIDEODECODER_0020 hDrvVideoDecoder);

SIZE_T APIENTRY
d3d12_video_dec_calc_private_heap_size(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_DECODER_HEAP_0072 *pArgs);

HRESULT APIENTRY
d3d12_video_dec_create_heap(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_DECODER_HEAP_0072 *pArgs,
   D3D12DDI_HVIDEODECODERHEAP_0032 hDrvVideoDecoderHeap);

void APIENTRY
d3d12_video_dec_destroy_heap(
   D3D12DDI_HDEVICE hDrvDevice,
   D3D12DDI_HVIDEODECODERHEAP_0032 hDrvVideoDecoderHeap);

/* 队列销毁时的解绑（实现在 d3d12_video_dec_core.cpp，队列销毁函数在排空延后段
 * 之后、拆上下文之前调一行）：沿堆的登记链把绑在这条队列上的堆逐个解绑，此后
 * 那些堆的接点表 node 为空，等待一律按"全部完成"回答。 */
void
d3d12_video_dec_queue_gone(struct d3d12_queue *queue);

/* 遍历已建出的解码器堆（实现在 d3d12_video_dec.c，持登记链锁）：对链上每个堆调用
 * visit，visit 里取那个堆的锁。队列销毁的解绑经它找出绑在那条队列上的堆。 */
void
d3d12_video_dec_heap_registry_visit(
   void (*visit)(struct d3d12_video_decoder_heap *heap, void *arg), void *arg);

/* 接点表看到的"全部完成"值：node 为空（堆已解绑）时栅栏读与等待回它。取饱和值
 * 减一，公共层不会把它当设备丢失。 */
#define D3D12_VIDEO_DEC_FENCE_ALL_DONE (UINT64_MAX - 1u)

/* 把堆绑到一条解码队列并（第一次）建块（实现在 d3d12_video_dec_core.cpp）。绑定
 * 状态为空时填公共层的解码器对象、按角色句柄换上下文、挂链；绑在另一条队列上时
 * 经 VideoCoreDecRebind 先等旧队列上的最后一个作业再换；绑在同一条队列上时什么都不
 * 做。之后 built 为 0 时建块，失败保持为 0（下一帧重试）并写一行原因。
 *
 * 本入口自取堆锁，供不是工作线程的调用方使用（单测）。工作线程在任务的 run 内已经
 * 持堆锁，改用 d3d12_video_dec_heap_bind_locked，否则同一把 SRWLOCK 会自锁。
 *
 * 返回 S_OK 成功；E_INVALIDARG 参数、队列类型或队列的设备不对；E_FAIL 建块失败；
 * DXGI_ERROR_DEVICE_REMOVED 设备已丢失（换队列时的等待发现）。*out_why 非空时写
 * 原因短词（"queue-type"、"queue-device"、"rebind-wait"、"build"），供调用方的原因
 * 行使用。 */
HRESULT
d3d12_video_dec_heap_bind(struct d3d12_video_decoder_heap *heap,
                          struct d3d12_queue *queue, const char **out_why);

/* 同上，调用方已持 heap->lock。工作线程的帧执行入口用它；调用方可以先把本帧的
 * 帧号写进 heap->build_frame，建块失败的日志里由执行一侧写出。 */
HRESULT
d3d12_video_dec_heap_bind_locked(struct d3d12_video_decoder_heap *heap,
                                 struct d3d12_queue *queue,
                                 const char **out_why);

/* 拆除堆的公共层对象（实现在 d3d12_video_dec_core.cpp）：heap->keep_va 为 1 时让
 * 公共层保留 32 位地址，块随后的放块只摘本层的记录、不解映射也不拆堆。调用方持
 * 堆锁（pfnDestroyVideoDecoderHeap 在锁里调它）。 */
void
d3d12_video_dec_heap_core_destroy(struct d3d12_video_decoder_heap *heap);

/* 拆堆时放掉堆里的全部紧凑参考面（d3d12_video_dec.c 在公共层的拆除之后调）。实现
 * 在 d3d12_video_dec_core.cpp（C++，按 C 的链接名导出）；堆为空或魔数不对时什么
 * 也不做。 */
void
d3d12_video_dec_heap_surfaces_release(struct d3d12_video_decoder_heap *heap);

/* 后处理块：保证有一块的输出宽与高都不小于 width 与 height（实现在
 * d3d12_video_dec_core.cpp，调用方持堆锁）。已有一块的宽高都够时直接成功；否则
 * 先 CPU 等这个堆的最后一个作业，再拆旧建新。等待失败时旧块与地址都留着，回它的
 * 返回值；建块失败返回 E_FAIL。成功返回 S_OK。*out_why 写原因短词（"argument"、
 * "lost"、"wait"、"block" 或建块时的短词）。 */
HRESULT
d3d12_video_dec_heap_post_ensure(struct d3d12_video_decoder_heap *heap,
                                 uint32_t width, uint32_t height,
                                 const char **out_why);

/* 放掉后处理块与堆内原生面（拆堆时 d3d12_video_dec.c 在放紧凑面之后调，调用方持
 * 堆锁）：keep_va 为 1 时与其它块同一口径，只摘记录，不解映射也不拆驱动自有的堆。 */
void
d3d12_video_dec_heap_post_release(struct d3d12_video_decoder_heap *heap);

/* 堆内原生面（实现在 d3d12_video_dec_core.cpp，调用方持堆锁）：参考纹理为空时解码
 * 写进这一块。第一次要时按堆的格式与宽高建一块，布局取 RES 的布局函数（与同格式、
 * 同尺寸的视频资源相同），之后一直回同一块（格式与尺寸跟着堆，不随帧变）。成功回
 * 0 并写 *out_block 与 *out_layout；失败返回 -1、*out_why 写原因短词。 */
int
d3d12_video_dec_heap_native_surface(struct d3d12_video_decoder_heap *heap,
                                    struct d3d12_video_dec_block **out_block,
                                    struct d3d12_video_res_layout *out_layout,
                                    const char **out_why);

/* 一帧解码原生输出（转换之前的那一份画面）的位置。base 是本帧那一层的起点：
 * 应用资源时是资源的 GPU 地址加层距，堆内原生面时是该块的 32 位地址；平面 i 的起点
 * 是 base + layout.plane_offset[i]，行距是 layout.row_pitch，格式是 layout.format。
 * internal 为 1 表示堆内原生面。 */
struct d3d12_video_dec_native_out {
   uint64_t base;
   struct d3d12_video_res_layout layout;
   uint32_t layer;
   int internal;
};

/* 取一帧解码原生输出的位置（实现在 d3d12_video_dec_post.c，调用方持堆锁）。解码
 * 单元的输出目标（10 位非直写的紧凑面除外）、10 位紧凑面转换的目的、旧格式的原生
 * 缓冲拷贝、JPEG 灰度图的色度填充、直方图与解码时转换都按它定位同一份画面：
 * 开转换时是参考纹理（参考纹理为空时是堆内原生面），不开时是应用的输出纹理。
 * 成功返回 1；取不到时返回 0、*out_why 写原因短词（"output"、"layout"、
 * "subresource"、"address" 或建堆内原生面时的短词）。 */
int
d3d12_video_dec_native_output(struct d3d12_video_decoder_heap *heap,
                              const struct d3d12_video_dec_cmd *cmd,
                              struct d3d12_video_dec_native_out *out,
                              const char **out_why);

/* 解码列表表的 pfnDecodeFrame（实现在 d3d12_video_dec_record.c）：先按录制先导
 * 核对列表可录，再逐项核对入参，通过后把参数副本记进一条
 * D3D12_VIDEO_CMD_DECODE_FRAME 记录。不合时列表进入出错态并写一行原因，同一句
 * 原因只写第一次。帧号按解码器的录制计数，记录成功时加一。 */
void APIENTRY
d3d12_video_dec_decode_frame(
   D3D12DDI_HCOMMANDLIST hDrvCommandList,
   D3D12DDI_HVIDEODECODER_0020 hDrvDecoder,
   const D3D12DDI_VIDEO_DECODE_OUTPUT_STREAM_ARGUMENTS_0041_1 *
      pOutputStreamParameters,
   const D3D12DDI_VIDEO_DECODE_INPUT_STREAM_ARGUMENTS_0032 *
      pInputStreamParameters);

/* 执行器表里 DECODE_FRAME 一行的实现（实现在 d3d12_video_dec_exec.c，由视频区
 * 装解码列表表时换进表里）：只填一份 d3d12_video_job 交给延后段，不碰公共层，
 * 也不在调用线程上做 CPU 等待。整帧的执行在工作线程的任务里。 */
HRESULT
d3d12_video_dec_exec_execute(struct d3d12_video_exec *ex, const void *payload);

/* 一帧作业槽的码流块：拷码流的目标。buffer 是块的后端缓冲（覆盖整块），size 是
 * VideoCoreDecBindings 交回的 bitstream_size，va 是视频单元一侧的 32 位地址。 */
struct d3d12_video_dec_stream {
   void *buffer;
   uint64_t size;
   uint64_t va;
};

/* W 上执行一帧的三段（实现在 d3d12_video_dec_core.cpp；调用方已持堆锁，工作线程
 * 已把自己的 d3d12_video_worker 记进 heap->worker、帧号记进 heap->build_frame）：
 *   _core_begin：参考改记（本帧的参考数组按资源的视频布局与 32 位地址算成亮度地址
 *   改记进表面号表）与选作业槽。返回 0 成功；-ENODEV 设备丢失（已上报）；其它非 0
 *   失败。*out_why 写原因短词（"argument"、"build"、"ref-resource"、"ref-va32"、
 *   "ref-layout"、"ref-subresource"、"slot-wait"、"lost"）。
 *   _core_stream：本帧作业槽的码流块，拷码流之前取。
 *   _core_frame：填 VideoCoreFrameIn 与 VideoCoreFrameSink 并调结束帧；片控制的
 *   工作副本在这里拷一份（H.264 的片表就地改排），结束后释放。out 写 outcome 与
 *   fence，*out_stage 是公共层报出的那一步（解码状态的映射要用它）。返回 S_OK 成功
 *   （不论这一帧解没解成），E_OUTOFMEMORY 是工作副本分配失败。 */
int
d3d12_video_dec_core_begin(struct d3d12_video_decoder_heap *heap,
                           const struct d3d12_video_dec_cmd *cmd,
                           uint32_t *out_slot, const char **out_why);

HRESULT
d3d12_video_dec_core_stream(struct d3d12_video_decoder_heap *heap,
                            uint32_t slot, struct d3d12_video_dec_stream *out);

HRESULT
d3d12_video_dec_core_frame(struct d3d12_video_decoder_heap *heap,
                           const struct d3d12_video_dec_cmd *cmd, uint32_t slot,
                           struct d3d12_video_dec_result *out,
                           const char **out_stage);

/* 堆绑定的队列的上下文组里有没有某个角色（role 是 enum d3d12_video_role 的数值）：
 * 工作线程（d3d12_video_dec_exec.c）按格式的两个角色各问一次。实现在
 * d3d12_video_dec_core.cpp（C++，按 C 的链接名导出）。返回 1 有、0 没有。 */
int
d3d12_video_dec_core_queue_has_role(struct d3d12_queue *queue, uint32_t role);

/* 解码之后的后处理（实现在 d3d12_video_dec_post.c）：工作线程的一帧在结束帧之后、
 * 放堆锁之前调它。记录里给了直方图缓冲的分量在 W 专用队列上清零与累计两趟内部
 * 计算着色器；解码时转换由同一入口的另一段接上。结局不是 OK 时不派发、只写一行
 * 原因；取命令缓冲、派发、屏障与提交失败时把结局改 FAILED（设备丢失改
 * DEVICE_LOST）、*stage 写 "post"。调用方已持堆锁、heap->worker 有效。 */
void
d3d12_video_dec_post_run(struct d3d12_video_decoder_heap *heap,
                         const struct d3d12_video_dec_cmd *cmd,
                         struct d3d12_video_dec_result *result,
                         const char **stage);

/* 后处理要用的内部计算着色器在录制时编好（实现在 d3d12_video_dec_post.c）：开了
 * 转换时编视频处理的背景、层、输出三份，给了直方图缓冲时编直方图一份。只在应用
 * 线程上、不持堆锁时调（pfnDecodeFrame 追加记录之后）。编译失败只写一行原因，
 * 工作线程用到时再编。 */
void
d3d12_video_dec_post_prepare(struct d3d12_video_decoder_heap *heap,
                             const struct d3d12_video_dec_cmd *cmd);

/* ---- 以下只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），----
 * ---- 驱动代码不使用。 ------------------------------------------------------ */

/* 已建出、尚未拆掉的解码器堆个数（登记链的长度）。 */
unsigned
d3d12_video_dec_heap_registry_count(void);

/* 接点表的调用次数：建块、建块失败、换队列的重绑、CPU 等待、块与驱动自有堆的建拆
 * 次数，keep_va 为 1 时留下的块数，以及跨堆参考导入 VP9 表的次数。 */
struct d3d12_video_dec_core_counts {
   unsigned long build_calls;
   unsigned long build_failures;
   unsigned long rebinds;
   unsigned long waits;
   unsigned long blocks;
   unsigned long releases;
   unsigned long heaps;
   unsigned long heap_destroys;
   unsigned long kept;
   unsigned long ref_imports;
};

void
d3d12_video_dec_core_counts_get(struct d3d12_video_dec_core_counts *out);

void
d3d12_video_dec_core_counts_reset(void);

/* 按公共层的取数次序核对接点表没有改写调用方填的字段：VideoCoreDecBindings 先填
 * slot_count、slot[]、ring、rowbuf_va、colmv_size、codec/width/height，最后才调
 * node_bindings；本入口调一次 VideoCoreDecBindings，再逐项与解码器对象比。
 * 返回 0 表示逐项相同，非 0 是不同项的位图（1 slot_count、2 ring、4 slot[]、
 * 8 rowbuf_va、16 codec/width/height/colmv_size）。堆没建成返回 -1。 */
int
d3d12_video_dec_core_test_bindings(struct d3d12_video_decoder_heap *heap);

/* 让这个堆看起来已经提交了一帧：作业槽环里给 slot 记一个忙槽与栅栏值（与提交接点
 * 成功之后做的一步相同），用于核对拆堆与解绑的等待路径。fence 取 1～饱和值减一。 */
void
d3d12_video_dec_core_test_mark_job(struct d3d12_video_decoder_heap *heap,
                                   uint32_t slot, uint64_t fence);

/* 让接下来的 count 次 CPU 等待各直接返回 hr、不进内核（0 恢复）：核对等待的返回值与
 * "等待失败时保留地址"的路径。hr 为 S_OK 时按成功处理（核对返回值而不真的等），
 * hr 为 DXGI_ERROR_DEVICE_REMOVED 时按设备丢失处理。 */
void
d3d12_video_dec_core_test_fail_wait(int count, long hr);

/* 按接点表的调用形态调一次接力，交出它的返回值与它置过的 *last_submitted。
 * 用于核对 AV1 的作业值不进主上下文：成功返回 0、*last_submitted 置 0。堆没建出返回 0
 * 且不改两个出参。 */
uint64_t
d3d12_video_dec_core_test_chain(struct d3d12_video_decoder_heap *heap,
                                uint64_t wait_value,
                                uint64_t *out_last_submitted, int *out_lost);

/* 只供单测：把 alias 堆对象的公共层对象接成 heap 的那一份的"另一个堆"（共用同一个
 * 格式状态与 VP9 表），用于跨堆参考的用例。返回 0 成功，-1 表示 heap 没建成或两个
 * 对象的魔数不对。 */
int
d3d12_video_dec_core_test_alias(struct d3d12_video_decoder_heap *alias,
                                struct d3d12_video_decoder_heap *heap);

/* 表面号表里 index 号的亮度地址：与结束帧组库输入读的是同一项（H.264 的表），用
 * 来核对参考改记。这一号没有记入、不是 H.264 的堆或堆没建成时返回 -1、不写
 * *out_luma。HEVC 与 VP9 的表在公共层的格式结构里，本入口够不到。 */
int
d3d12_video_dec_core_test_surface_luma(struct d3d12_video_decoder_heap *heap,
                                       uint32_t index, uint64_t *out_luma);

/* 把 src 的 bytes 字节写进 slot 号作业槽的码流块（块的 CPU 映射），从 offset 起。
 * 假后端的缓冲拷贝只记调用、不搬字节，用例用它把真实的码流放进码流块：HEVC 的解码
 * 库核对片的起始码，VP9 的解码库解析帧头。返回 0 成功；堆没建成、槽越界、块没有
 * CPU 映射或范围越过块时返回 -1。 */
int
d3d12_video_dec_core_test_write_stream(struct d3d12_video_decoder_heap *heap,
                                       uint32_t slot, uint64_t offset,
                                       const void *src, size_t bytes);

/* 后处理填过的一份直方图推常量：分量号（Y、U、V、A 的 0～3）、趟别（0 清零、1
 * 累计）与着色器读到的量，用于核对几何与分箱的取值。 */
struct d3d12_video_dec_post_test_hist {
   uint32_t component;
   uint32_t mode;
   uint64_t src;
   uint64_t dst;
   uint32_t pitch;
   uint32_t width;
   uint32_t height;
   uint32_t sample_bytes;
   uint32_t sample_stride;
   uint32_t shift;
   uint32_t bins;
};

/* 打开后每填好一份直方图的推常量就存一份副本（并清空上一次的），供用例在一帧
 * 执行完之后逐份核对。关掉（传 0）时不再存。 */
void
d3d12_video_dec_post_test_capture(int on);

/* 打开之后存下的份数。 */
unsigned
d3d12_video_dec_post_test_hist_count(void);

/* 第 index 份（从 0 起）。越界或 out 为空时返回 0，成功返回 1 并写出 out。 */
int
d3d12_video_dec_post_test_hist_at(unsigned index,
                                  struct d3d12_video_dec_post_test_hist *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VIDEO_DEC_H */
