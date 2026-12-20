/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-GEOM、VK-GTS-TESS

#ifndef PANVK_CMD_GS_H
#define PANVK_CMD_GS_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include <stdbool.h>
#include <stdint.h>

#include "panvk_macros.h"

#include "compiler/shader_enums.h"

#include "panvk_cmd_gs_params.h"
#include "panvk_cmd_tess.h"

struct panvk_cmd_buffer;
struct panvk_draw_info;
struct panvk_shader;
struct panvk_shader_variant;
struct poly_gs_info;

/* rk3588gpu-win：在顶点/分块命令流上发一次计算。几何着色器的各段与软件顶点
 * 着色器都走这里。
 *
 * spd 是这一段程序的 SHADER_PROGRAM 描述符地址（0 表示没有程序，不派发）：
 * 计算阶段取变体的 spd，软件顶点着色器取它自己的顶点 SPD。res_table 是资源表
 * 地址（0 表示没有资源表），push_uniforms 是推常量缓冲地址，push_uniforms_count
 * 是它的 8 字节个数（写进 FAU 指针的高位）。wg 是工作组大小，grid 是工作组数。
 * allow_merging 只在程序没有栅栏与共享内存时置 true。attribute_offset 写进
 * GLOBAL_ATTRIBUTE_OFFSET。
 *
 * rk3588gpu-win：grid_addr 非 0 代替 grid，表示工作组数在 GPU 内存里（间接
 * 绘制与图元重启由 setup 内核写的 VkDispatchIndirectCommand）。这时在发计算前
 * 才把三个数装进 JOB_SIZE_*：等完上一步计算之后再读，读到的是这次绘制的网格。
 * 不用 RUN_COMPUTE_INDIRECT，见 panvk_vX_cmd_dispatch.c 的说明。
 */
void panvk_per_arch(cmd_gs_launch_compute)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader_variant *shader,
   uint64_t spd, uint64_t res_table, uint64_t push_uniforms,
   unsigned push_uniforms_count, bool allow_merging, unsigned attribute_offset,
   const unsigned wg[3], const unsigned grid[3], uint64_t grid_addr);

/* rk3588gpu-win：计算写与后面的计算或 IDVS 读之间的等待与缓存维护。发过计算
 * 且还没补过时发一次：等这条命令流全部 iter 槽，清 LSC，失效其它只读缓存。
 */
void panvk_per_arch(cmd_gs_compute_barrier)(struct panvk_cmd_buffer *cmdbuf);

/* rk3588gpu-win：计算用了 0～39 号暂存寄存器，把 IDVS 一侧对应的图形状态全部
 * 置脏，下一次绘制重写。逐项对应关系见
 * rk3588gpu-win/docs/vulkan/gs-tess-so/geometry/platform.md。
 */
void panvk_per_arch(cmd_gs_compute_reset_idvs)(struct panvk_cmd_buffer *cmdbuf);

/* rk3588gpu-win：有细分时硬件绘制的是细分器给出的图元，与应用的输入拓扑（补丁列表）
 * 无关：点模式画点，等值线域画线，其余画三角形。外壳与域着色器各有一份静态
 * 信息，这里合并后按域与点模式判，取值照 Asahi 的 hk_gs_in_prim。tcs 为 NULL
 * 表示管线里没有外壳着色器（或调用方按元操作处理），tes 不能为 NULL。
 *
 * 细分链的 rast 与细分接几何着色器时的几何链输入图元都走这一处，两处不再各写
 * 一份判据。
 */
enum mesa_prim panvk_per_arch(cmd_tess_output_prim)(
   const struct panvk_shader *tcs, const struct panvk_shader *tes);

/* rk3588gpu-win：这次绘制的两个参数缓冲、count 缓冲与 rast 索引地址。
 * 地址都在命令缓冲内存或 heap 里。
 *
 * dynamic 为假时数量与地址由 CPU 填好，用 rast_index_count/rast_instance_count
 * 直接画。dynamic 为真（间接绘制或图元重启）时由 setup 内核在 GPU 上填两个
 * 参数缓冲与两个工作组数，rast 从 poly_geometry_params.draw 装寄存器：
 * raster_index_buffer 与 rast_index_count 只对静态索引形状有用，其余形状的
 * 索引地址由形状决定（动态形状指向 heap，非索引形状不索引）。
 */
struct panvk_gs_draw_addrs {
   uint64_t vertex_params;
   uint64_t geometry_params;

   /* 下面两个地址只记下来备查，csf/ 里没有读取点：count 与输出索引缓冲的地址
    * 已经写进 poly_geometry_params，各段从那里读。 */
   uint64_t count_buffer;
   uint64_t output_index_buffer;

   uint64_t raster_index_buffer;
   uint32_t rast_index_count;
   uint32_t rast_instance_count;
   uint32_t input_primitives;

   /* 同一个流上流输出查询与图元生成查询都开着时的计数槽（四个流各
    * PANVK_GS_PRIMS_SLOT_SIZE 字节，在命令缓冲内存里），用不到时为 0。pre-GS 把
    * 各个流生成的图元数加进槽，派发链末尾再分到两份报告上。 */
   uint64_t prims_slots;

   /* 线框与点填充的调试记录（PANVK_DEBUG 含 polygon_mode_positions、
    * polygon_mode_draw 或对照变体时）：这次绘制在命令缓冲 polygon_mode_trace.recs
    * 里的下标加 1，没有记录时为 0。光栅化段那次绘制按它改写索引、存寄存器。 */
   uint32_t polygon_mode_rec;

   /* 细分接几何着色器时细分链的那份地址（cmd_tess_upload_direct_params 填的）：
    * poly_tess_params、四块命令缓冲内存、poly heap 的描述符与起点，以及补丁数。
    * 派发链把整份交给 cmd_tess_launch_chain，细分转储按它拷快照——六段来源少
    * 一段都拷不出完整快照（地址为 0 时转储跳过并写原因）。不是细分接几何链的
    * 绘制整份为 0。 */
   struct panvk_tess_draw_addrs tess;

   /* 下面这些只在 dynamic 为真时有效。 */
   bool dynamic;

   /* 这次绘制是间接绘制（数量在应用的间接缓冲里）。只记下来备查：派发链与
    * rast 按 dynamic 与 restart 分支，应用的间接缓冲地址与步长由
    * panvk_cmd_draw_gs_indirect 直接用 draw->indirect。 */
   bool indirect;

   /* 图元重启：先用 panlib_gs_unroll_restart 展开成不带重启的索引。 */
   bool restart;

   /* setup 内核写的两个 VkDispatchIndirectCommand。 */
   uint64_t vs_wg_count;
   uint64_t gs_wg_count;

   /* 图元重启的输入与输出绘制命令（都是 5 个 u32）。in_draw 在直接绘制时由
    * CPU 填，间接绘制时由命令流从应用的间接缓冲拷进来。 */
   uint64_t unroll_in_draw;
   uint64_t unroll_out_draw;

   /* 应用的间接缓冲地址与步长（indirect 时非 0）。也没有读取点，理由同上面的
    * indirect 字段。 */
   uint64_t indirect_draw;
   uint32_t draw_stride;

   /* heap 的两种地址：heap 是 struct poly_heap 描述符，base 是那 64 MiB 的
    * 起点。展开后的索引缓冲从 base 开始，所以 rast 的索引缓冲也指向 base。 */
   uint64_t heap;
   uint64_t heap_base;

   /* unroll 与 setup 用的索引信息：应用索引缓冲、绑定范围、重启值、索引大小。
    * input_prim 是给 setup 内核与各段计算用的输入图元（图元重启时换成分解后的
    * 图元，因为展开后是列表）；unroll_prim 是应用原有的拓扑，展开内核要按它算
    * 每图元顶点数与条带顺序。 */
   uint64_t index_buffer;
   uint32_t index_buffer_range_el;
   uint32_t index_size_B;
   uint32_t restart_index;
   enum mesa_prim input_prim;
   enum mesa_prim unroll_prim;

   /* input_prim 是 MESA_PRIM_PATCHES（未细分的补丁）时每个补丁的控制点数，
    * setup 内核按它算图元数；其余拓扑为 0。 */
   uint32_t verts_per_patch;
};

/* 图元生成查询这次绘制的计数来源（判据见 panvk_cmd_gs_params.h 的
 * panvk_prims_generated_source）。取绑定状态，所以要在内部几何着色器绑定之后调。
 * 绘制入口按它决定要不要按输入拓扑累加；几何链与细分链按它接 poly 的计数器或发
 * 计数内核。 */
enum panvk_prims_generated_source panvk_per_arch(cmd_prims_generated_source)(
   const struct panvk_cmd_buffer *cmdbuf);

/* rk3588gpu-win：直接绘制时由 CPU 填两个参数缓冲。sw_vs 是软件顶点着色器
 * （取它的输出位），gsi 是几何着色器的 poly_gs_info，input_prim 是输入的
 * mesa 图元。数量超过 32 位、或命令缓冲内存分配失败时返回 false，调用方丢弃
 * 这次绘制；超限会限次写一行英文日志。
 */
bool panvk_per_arch(cmd_gs_upload_direct_params)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
   const struct panvk_shader *sw_vs, const struct poly_gs_info *gsi,
   enum mesa_prim input_prim, uint64_t flat_outputs,
   struct panvk_gs_draw_addrs *out);

/* rk3588gpu-win：间接绘制与图元重启时由 GPU 填两个参数缓冲。CPU 只填常数
 * 部分（poly 的两个 init、汇点、count 缓冲的 stride 与非前缀和的原子计数），
 * 数量、缓冲地址与网格由 panlib_gs_setup_indirect 写；图元重启的索引由
 * panlib_gs_unroll_restart 展开到 heap，再由 setup 内核接着填。
 *
 * indirect 为真表示数量在应用的间接缓冲里（draw->indirect），否则是带图元重启
 * 的直接绘制。input_prim 传应用原有的输入拓扑；图元重启时这里换成分解后的图元
 * 给 setup 内核与各段计算，展开内核仍按原有的拓扑展开。分配失败时返回 false，
 * 调用方丢弃这次绘制。
 */
bool panvk_per_arch(cmd_gs_prepare_gpu_params)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
   const struct panvk_shader *sw_vs, const struct poly_gs_info *gsi,
   enum mesa_prim input_prim, uint64_t flat_outputs, bool indirect,
   struct panvk_gs_draw_addrs *out);

/* rk3588gpu-win：几何路径的派发链，次序照 Asahi 的 hk_launch_gs_prerast：
 * 先把参数缓冲备好（间接绘制与图元重启：展开重启、setup 内核填参数），再发软件
 * VS →（panvk_gs_count_needed 为真时）count → 前缀和 → pre-GS → 主 GS。各段都发在
 * 顶点/分块命令流上，发完由调用方重写 IDVS 寄存器、发 rast 的 IDVS。
 *
 * addrs 是 cmd_gs_upload_direct_params 或 cmd_gs_prepare_gpu_params 填好的地址与
 * 数量。返回 false 表示这次绘制到此为止：没有输入图元、动态形状的主 GS 编出空
 * 二进制、CPU 能算的数量超过 32 位、heap 无法创建或算出的用量上界超过 heap
 * （后四种已写日志）。
 */
bool panvk_per_arch(cmd_gs_launch_chain)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader *gs,
   const struct panvk_shader *sw_vs, const struct panvk_draw_info *draw,
   const struct panvk_gs_draw_addrs *addrs);

/* rk3588gpu-win：没有应用的几何着色器时，按需生成并绑定内部直通几何着色器。
 * 三种情形：顶点着色器带流输出信息；输入是邻接拓扑；顶点着色器写内存。
 * 键照 hk 的 hk_handle_passthrough_gs，
 * 第一次遇到时编译（设备级缓存加锁）。应用绑了几何着色器时什么都不做；上一次绑了
 * 直通几何着色器、这次不需要时解绑。
 *
 * 多视图渲染通道里照绑：绑了几何着色器的多视图绘制由绘制入口拆成每个视图一遍
 * （见 panvk_view_index.h）。
 *
 * 返回 false 表示需要直通几何着色器但编不出来（已限次写日志），调用方丢弃这次
 * 绘制。普通绘制在这里只判几个标志，命令流不变。
 */
bool panvk_per_arch(cmd_gs_bind_passthrough)(struct panvk_cmd_buffer *cmdbuf);

/* rk3588gpu-win：多边形模式 LINE/POINT 的绘制选路。设备打开 fillModeNonSolid
 * 且这次绘制的 polygonMode 是 LINE/POINT、拓扑分解后是三角形时，生成并绑定多边形
 * 模式几何着色器（设备级按键缓存，键见 panvk_polygon_mode_gs.h）。应用绑了几何
 * 着色器、顶点着色器带流输出、邻接拓扑或多视图渲染通道时按填充画并限次写日志。
 * 选路本身不区分直接与间接：间接细分同样接几何链。indirect 是这次绘制来自间接
 * 入口的标记，draw 是这次绘制：数量在 CPU 上的直接绘制另判换法之后的几何着色器的
 * 光栅化段索引放不放得下 32 位，放不下时按填充画并写原因。
 * 要在 cmd_gs_bind_passthrough 之前调：两套内部几何着色器共用一个绑定槽，这一边
 * 把绑定完全定下来，那一边见到绑着的多边形模式几何着色器就跳过。
 *
 * 返回 false 表示要选路但几何着色器编不出来（已限次写日志），调用方丢弃这次绘制。
 * 能力没报或模式是 FILL 的绘制在这里只判几个标志，命令流不变。
 */
bool panvk_per_arch(cmd_gs_bind_polygon_mode)(struct panvk_cmd_buffer *cmdbuf,
                                              const struct panvk_draw_info *draw,
                                              bool indirect);

/* RK_GS_XFB_TRACE：读回本命令缓冲留下的流输出写记录并写日志，随后清空记录。在命令
 * 缓冲重置或销毁、内存池回收之前调用。Vulkan 规定重置与销毁时命令缓冲不在执行中，
 * 记录此时已写完；命令缓冲没有提交过时，记录是空的。开关关着时什么都不做。
 */
void panvk_per_arch(cmd_xfb_trace_flush)(struct panvk_cmd_buffer *cmdbuf);

/* PANVK_DEBUG=polygon_mode_positions：读回本命令缓冲留下的线框与点填充的位置记录
 * 并写日志，随后清空记录。调用的时机与 cmd_xfb_trace_flush 相同。开关关着时没有
 * 记录，什么都不做。 */
void panvk_per_arch(cmd_polygon_mode_trace_flush)(
   struct panvk_cmd_buffer *cmdbuf);

#endif
