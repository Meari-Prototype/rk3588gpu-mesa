/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D3D-PRES-BLT、D12-PRES-FLIP

/*
 * pan_present_kit.h -- Blt 类呈现的 GPU 拷贝程序（两个前端共用）。
 *
 * 内核只在登记过拷贝模板的普通上下文上执行 Blt 类呈现：每个子矩形写一块参数块
 * （RKG_PRESENT_BLT_PARAMS，64 B）与四条指令，CALL 用户态编好的模板流。本头与
 * pan_present_kit.c 做与设备分配方式无关的那一部分：
 *   1. 用 NIR 建三个计算着色器变体（pan_present_kit_nir.h）并经 panfrost 编译器编成
 *      Valhall v10 的机器码，核对参数块整块落进 FAU 推入常量、不用栈与共享内存；
 *   2. 在调用方给的一段 GPU 地址与 CPU 映射里排版：三段机器码、三个
 *      SHADER_PROGRAM、三个 LOCAL_STORAGE 与三段模板流（pan_present_kit_cs.h），
 *      逐项 64 字节对齐，第三段紧跟第二段（内核按 SwapVa + align64(SwapSize) 派生）
 *   3. 按排版结果填登记载荷 RKG_PRESENT_BLT_REG 第 2 版并先核内核会核的几条。
 *
 * 设备分配、映射、驻留与 Escape 0xC41 的发送由各前端按自己的回调做：D3D 用户态
 * 驱动（D3D9 与 D3D10/11）经 D3DDDI 回调建分配、经 pfnEscapeCb 登记给 pipe 交帧用
 * 上下文；D3D12 用户态驱动经 PanVK 的内部 BO 建分配、经 kmod 的组 Escape 登记给
 * 命令队列的上下文。
 *
 * 日志：失败的每一步写一行原因（对象、字段与取值），经调用方给的 log 回调写出，
 * 行尾不带换行。
 */

#ifndef PAN_PRESENT_KIT_H
#define PAN_PRESENT_KIT_H

#include <stdbool.h>
#include <stdint.h>

#include "rk3588gpu_uapi.h"   /* RKG_PRESENT_BLT_REG 与 0xC41 的常量 */

#ifdef __cplusplus
extern "C" {
#endif

/* 参数块字节数（64）、每个调用拷的像素数（4）与工作组的调用数（64）。
 * pan_present_kit_nir.h 在没有本头时自定义同样的值。 */
#define PRESENT_KIT_PARAM_BYTES 64u
#define PRESENT_KIT_PIXELS_PER_CALL 4u
#define PRESENT_KIT_GROUP_SIZE 64u

/* 变体个数：0 = 普通，1 = 红蓝交换，2 = 10 位缩 8 位。 */
#define PAN_PRESENT_KIT_VARIANTS 3u

/* 拷贝程序要的一段设备分配：三个变体约 6.3 KB，一页放不下，申请四页。 */
#define PAN_PRESENT_KIT_ALLOC_BYTES 16384u

/* 一段模板流的指令上限（64 条 = 512 B；契约头给内核的上限是 4 KiB）。 */
#define PAN_PRESENT_KIT_TPL_INSTRS_MAX 64u

/* 一个变体在 GPU 地址空间中的位置与模板流要的几项。 */
struct pan_present_kit_variant {
   uint64_t code_va;        /* 机器码 */
   uint32_t code_size;      /* 字节 */
   uint64_t spd_va;         /* SHADER_PROGRAM 描述符（SPD_0） */
   uint64_t tsd_va;         /* LOCAL_STORAGE 描述符（TSD_0） */
   uint32_t wg_size_word;   /* COMPUTE_SIZE_WORKGROUP 打包字（WG_SIZE） */
   uint32_t group_size;     /* 工作组调用数 */
   uint32_t push_words;     /* 参数块的 64 位字数（FAU_0 的高 8 位） */
   uint32_t push_count;     /* 编译器推入 FAU 的 32 位字数（日志用） */
   uint32_t work_reg_count; /* 每线程寄存器数 */
   uint32_t swap_rb;        /* 1 = 逐像素交换红蓝 */
};

/* 一段模板流的 GPU 地址与字节数。 */
struct pan_present_kit_template {
   uint64_t va;
   uint32_t size;
};

/* 排版好的拷贝程序：base_va alloc_size 字节里放着三段机器码、六个描述符与三段
 * 模板流（索引同 variant）。ready 为假时其余字段无意义。 */
struct pan_present_kit {
   bool ready;
   uint32_t gpu_id;
   uint64_t base_va;
   uint32_t alloc_size;
   uint32_t used_bytes;
   struct pan_present_kit_variant variant[PAN_PRESENT_KIT_VARIANTS];
   struct pan_present_kit_template tpl[PAN_PRESENT_KIT_VARIANTS];
};

/* 日志回调：line 是一行英文原因，不带换行。ctx 原样传回。 */
typedef void (*pan_present_kit_log_fn)(void *ctx, const char *line);

/* 编译好的三个变体（不透明，pan_present_kit.c 持有机器码与编译信息）。 */
struct pan_present_kit_program;

/* 第一步：核 GPU 架构与 CSIF 取值，编译三个变体。不需要设备分配：调用方先编译，
 * 成功之后再申请分配，架构、CSIF 或编译不合格时不会白建分配。cs_reg_count 与
 * unpreserved_cs_reg_count 取自 CSIF（panthor_kmod_get_csif_props），模板流读参数
 * 块指针的寄存器号按 cs_reg_count − unpreserved_cs_reg_count 算，与内核的
 * JsParamsFromCsif 同一条式子。
 *
 * 成功回编译结果（用完经 pan_present_kit_program_free 释放）以下情形写一行原因、
 * 回 NULL：GPU 架构不是 v10、CSIF 取值放不下参数指针那一对、取不到编译选项、结果
 * 结构分配失败、NIR 或编译失败、参数块没有全推进 FAU、要栈或共享内存。 */
struct pan_present_kit_program *
pan_present_kit_compile(uint32_t gpu_id, uint32_t cs_reg_count,
                        uint32_t unpreserved_cs_reg_count,
                        pan_present_kit_log_fn log, void *log_ctx);

/* 第二步：在 cpu（映射到 base_va 的 alloc_size 字节）里写好机器码、描述符与模板
 * 流。成功回 true 并填 out（ready 为真）以下情形写一行原因、回 false、out 清零：
 * 没有编译结果、没有分配（cpu 为空、base_va 或 alloc_size 为 0）、模板流建不成或
 * 超过 4096 字节、转换模板流不在内核的派生地址、排版放不下 alloc_size。 */
bool
pan_present_kit_layout(const struct pan_present_kit_program *program,
                       uint64_t base_va, void *cpu, uint32_t alloc_size,
                       struct pan_present_kit *out, pan_present_kit_log_fn log,
                       void *log_ctx);

/* 释放编译结果；program 为空时什么也不做。排版写出的字节不依赖它。 */
void
pan_present_kit_program_free(struct pan_present_kit_program *program);

/* 按排版结果填第 2 版登记载荷。登记时还不知道源后备缓冲的格式，SrcFormat 填最常用
 * 21（D3DDDIFMT_A8R8G8B8）内核按每帧两块表面的实际格式选模板，这一项只过
 * "是不是 32 位 RGB"的核对与日志。
 *
 * 先核内核会核的几条：两段模板流地址非 0、三段长度 1～4096、转换模板流在派生
 * 地址上。都成立回 NULL；不成立时回原因串（英文，与内核日志的字段名一致），out
 * 照样填好供调用方写进原因行。 */
const char *
pan_present_kit_fill_reg(const struct pan_present_kit *kit,
                         RKG_PRESENT_BLT_REG *out);

/* 第三段（10 位转换）模板流的地址：与内核 RkgDispCalcPBltConvVa 同一条式子。 */
static inline uint64_t
pan_present_kit_conv_va(uint64_t swap_va, uint32_t swap_size)
{
   const uint64_t align = RKG_PRESENT_BLT_TEMPLATE_ALIGN;

   return (swap_va + swap_size + align - 1u) & ~(align - 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* PAN_PRESENT_KIT_H */
