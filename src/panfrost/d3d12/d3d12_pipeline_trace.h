/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器与管线状态的参数日志（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/ 与
 * rk3588gpu-win/docs/d3d12/shaders/compute-pso/）。
 *
 * 着色器对象已由真实实现占用设备核心表的对应项（pipelines 区见
 * d3d12_pipeline_area.c）；管线状态的参数行留给它的实现使用。本模块保留解析与格式化两部分，供实现写参数日志：
 * - 代码的两种头（DXBC 容器与 DXIL 程序头）的解析与识别结果；
 * - 一行或几行的参数文本（设备句柄、对象句柄与参数结构的各字段）；
 * - 详细开关（RK_D3D12_VERBOSE 或 rk_d3d12_verbose.txt）打开时，每项前
 *   D3D12_TRACE_FULL_CALLS 次调用写参数全文，之后只计数，次数由 CloseAdapter
 *   的汇总行写出。参数文本的字段次序与措辞，开头为
 *   "ddi trace: device core <成员名>: call <N>"。
 *
 * 读运行时给的代码只信两处长度：WDK 头把 pShaderCode 标为
 * _In_reads_(pShaderCode[1])（d3d12umddi.h 的 PFND3D12DDI_CREATE_COMPUTE_SHADER_0003
 * 等原型，第 2 个双字是以双字计的长度），DXBC 容器另有头里的总大小。读取前先用
 * VirtualQuery 量出从 pShaderCode 起连续可读的字节数，读取范围不超出它。
 *
 * 解析与各格式化函数是纯函数（可读字节数由调用方给出），单测直接调用。
 *
 * 文档：D12-LOAD-DDI
 */

#ifndef D3D12_PIPELINE_TRACE_H
#define D3D12_PIPELINE_TRACE_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 每项写参数全文的次数，之后只计数。 */
#define D3D12_TRACE_FULL_CALLS 8

/* DXBC 容器头的字节数：FourCC（4）、摘要（16）、主次版本（2+2）、总大小（4）、
 * 部分数（4），其后是每个部分的 4 字节偏移。 */
#define D3D12_DXBC_HEADER_SIZE 32

/* 'DXBC' 与 'DXIL' 按小端读成的 32 位值。 */
#define D3D12_DXBC_FOURCC 0x43425844u
#define D3D12_DXIL_FOURCC 0x4C495844u

/* DXIL 程序头的字节数：程序版本（4）、以双字计的长度（4），其后是位码头：
 * 'DXIL'（4）、DXIL 版本（4）、位码偏移（4，从位码头起算）、位码大小（4）。
 * 布局同 mesa src/microsoft/compiler/dxil_container.c 的 dxil_container_add_module。 */
#define D3D12_DXIL_PROGRAM_HEADER_SIZE 24
#define D3D12_DXIL_BITCODE_HEADER_OFFSET 8

/* 不是 DXBC 容器时写进日志的开头字节数。 */
#define D3D12_TRACE_HEAD_BYTES 64

/* 一行最多列出的部分数；更多的部分只计数，行里写 "+<个数> more"。 */
#define D3D12_TRACE_MAX_PARTS 24

/* 代码长度的上限：超过时不读部分表（挡住明显不对的头）。 */
#define D3D12_TRACE_CONTAINER_MAX (64u * 1024u * 1024u)

/* 按长度落盘的上限：超过时不落盘，写一行原因。 */
#define D3D12_TRACE_DUMP_MAX (1024u * 1024u)

/* 两种头都不认识时落盘的固定字节数。 */
#define D3D12_TRACE_UNKNOWN_DUMP 4096u

/* 代码的格式。 */
enum d3d12_shader_code_kind {
   D3D12_SHADER_CODE_NULL,    /* pShaderCode 为空 */
   D3D12_SHADER_CODE_DXBC,    /* DXBC 容器 */
   D3D12_SHADER_CODE_DXIL,    /* DXIL 程序头开头的 DXIL 程序 */
   D3D12_SHADER_CODE_UNKNOWN, /* 两种头都不是 */
};

struct d3d12_dxbc_part {
   unsigned fourcc;
   unsigned size;
};

/* 从代码开头读出的内容。problem 为 NULL 表示头与其中的长度都合法、都在可读范围
 * 之内；否则是第一处不合法的原因（常量串），其后的内容不再读。 */
struct d3d12_shader_code_info {
   enum d3d12_shader_code_kind kind;
   size_t avail;            /* 调用方给出的、从开头起连续可读的字节数 */
   unsigned head_bytes;     /* head[] 里有效的字节数（不超过 64 与 avail） */
   unsigned char head[D3D12_TRACE_HEAD_BYTES];
   unsigned size;           /* 代码长度：DXBC 的总大小或 DXIL 的长度（字节）；不知道时为 0 */
   /* DXBC 容器 */
   unsigned version_major;
   unsigned version_minor;
   unsigned part_count;
   unsigned parts_listed;   /* parts[] 里有效的个数（不超过 D3D12_TRACE_MAX_PARTS） */
   struct d3d12_dxbc_part parts[D3D12_TRACE_MAX_PARTS];
   /* DXIL 程序头 */
   unsigned program_version; /* (类型 << 16) | (主版本 << 4) | 次版本 */
   unsigned size_in_dwords;
   unsigned dxil_version;
   unsigned bitcode_offset;  /* 从位码头起算 */
   unsigned bitcode_size;
   int bitcode_magic_ok;     /* 位码以 'B' 'C' 0xC0 0xDE 开头 */
   const char *problem;
};

/* 读代码开头。code 是 pShaderCode，avail 是从它起连续可读的字节数（驱动里由
 * VirtualQuery 量出，单测给缓冲大小）。读取范围不超过 avail。 */
void
d3d12_shader_code_read_info(const void *code, size_t avail,
                            struct d3d12_shader_code_info *info);

/* 代码的落盘字节数：DXBC 与 DXIL 取 info->size（problem 不为空或超过
 * D3D12_TRACE_DUMP_MAX 时为 0），两种头都不认识时取 D3D12_TRACE_UNKNOWN_DUMP 与
 * 可读字节数中较小者；pShaderCode 为空时为 0。reason 写不落盘或少落盘的原因，
 * 没有时为 NULL。着色器对象不落盘；保留本函数供诊断与单测。 */
size_t
d3d12_shader_code_dump_size(const struct d3d12_shader_code_info *info,
                            const char **reason);

/* FourCC 的文本：4 个字节都是可打印 ASCII 时原样写出，否则写 0x 加 8 位十六
 * 进制。out 至少 11 字节。 */
void
d3d12_trace_fourcc_text(unsigned fourcc, char *out, size_t out_size);

/* 程序版本的文本：类型 0～5 写 ps、vs、gs、hs、ds、cs，其余写 kind<编号>；后接
 * 主次版本，例如 cs_6_0。out 至少 16 字节。 */
void
d3d12_trace_program_text(unsigned version, char *out, size_t out_size);

/* 写出一行正文的回调：驱动里交给日志模块，单测里收集。 */
typedef void (*d3d12_trace_emit_fn)(const char *line, void *user);

/* 着色器参数的一行或几行。member 是成员名；call 是第几次调用；code_avail 是
 * pShaderCode 起连续可读的字节数；hshader 为空表示没有对象句柄
 * （pfnCalcPrivateShaderSize）；result 是末尾的返回值说明（例如 "return 904"），
 * 可以为空。args 为空时写 pArgs=NULL。 */
void
d3d12_trace_shader_lines(d3d12_trace_emit_fn emit, void *user,
                         const char *member, unsigned long call,
                         const void *device,
                         const D3D12DDIARG_CREATE_SHADER_0026 *args,
                         size_t code_avail, const D3D12DDI_HSHADER *hshader,
                         const char *result);

/* 管线状态参数的一行或几行，参数含义同上；hpso 与 hrtpso 为空表示没有对象
 * 句柄（pfnCalcPrivatePipelineStateSize）。 */
void
d3d12_trace_pso_lines(d3d12_trace_emit_fn emit, void *user, const char *member,
                      unsigned long call, const void *device,
                      const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                      const D3D12DDI_HPIPELINESTATE *hpso,
                      const D3D12DDI_HRTPIPELINESTATE *hrtpso,
                      const char *result);

/* 销毁类的一行：设备句柄与被销毁对象的句柄。 */
void
d3d12_trace_destroy_lines(d3d12_trace_emit_fn emit, void *user,
                          const char *member, unsigned long call,
                          const void *device, const char *object_name,
                          const void *object);

/* 着色器的两个创建入口、管线状态的大小与创建入口（计算与图形两条路径共用）与
 * 销毁入口的参数日志：每项每次调用登记计数（调用点 ddi_trace，原因键是成员名），
 * 详细开关打开且是前 D3D12_TRACE_FULL_CALLS 次时写参数全文，其余只计数。驱动代码
 * 用这四个入口，不直接拼行。 */
void
d3d12_trace_shader_call(const char *member, const void *device,
                        const D3D12DDIARG_CREATE_SHADER_0026 *args,
                        size_t code_avail, const D3D12DDI_HSHADER *hshader,
                        const char *result);

void
d3d12_trace_pso_call(const char *member, const void *device,
                     const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                     const D3D12DDI_HPIPELINESTATE *hpso,
                     const D3D12DDI_HRTPIPELINESTATE *hrtpso, const char *result);

void
d3d12_trace_destroy_call(const char *member, const void *device,
                         const char *object_name, const void *object);

/* 十六进制落盘的一行："<8 位偏移>: xx xx ...\n"，n 不超过 16。返回写出的长度；
 * out 装不下时返回 0。 */
size_t
d3d12_trace_hex_line(char *out, size_t out_size, unsigned offset,
                     const unsigned char *bytes, size_t n);

/* 从 p 起最多 want 字节里连续可读的字节数（VirtualQuery 逐个区域核对：已提交，
 * 保护属性可读，不带 PAGE_GUARD）。p 为空时为 0。 */
size_t
d3d12_trace_readable_bytes(const void *p, size_t want);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_PIPELINE_TRACE_H */
