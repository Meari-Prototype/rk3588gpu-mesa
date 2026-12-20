/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频命令列表的记录格式（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 解码与编码列表的录制结果是一串记录，存在命令分配器的 CPU 内存区里
 * （d3d12_cmd_pool_cpu_alloc）：每条记录一个头、紧跟载荷，记录之间按 16 字节
 * 对齐。记录的种类决定载荷的解释：伴随段记录交出这一段的 PanVK 命令缓冲，
 * 其余种类交出该入口的参数块。执行器（提交一侧）按记录次序读这些记录，延后段
 * 的载荷在入队时另拷一份，工作线程不读分配器的内存。
 *
 * 列表对象只记第一条记录、最后一条记录与条数，记录本身不在对象里：应用可以在
 * 执行之后、GPU 完成之前复位列表（3D 列表同一规则），池复位之前记录一直有效。
 *
 * 本头文件只定义记录的数据形状，不含 D3D12 DDI 头，C 与 C++ 都能包含。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_CMD_H
#define D3D12_VIDEO_CMD_H

#include <stddef.h>
#include <stdint.h>

/* 记录的种类。伴随段记录在录制中每次开一段命令缓冲时追加一条；其余种类由各
 * 录制入口各追加一条，载荷是该入口的参数块。 */
enum d3d12_video_cmd_kind {
   D3D12_VIDEO_CMD_COMPANION = 1, /* 伴随段：载荷是 struct d3d12_video_cmd_companion */
   D3D12_VIDEO_CMD_DECODE_FRAME, /* 解码一帧 */
   D3D12_VIDEO_CMD_ENCODE_FRAME, /* 编码一帧 */
   D3D12_VIDEO_CMD_RESOLVE_ENCODER_METADATA, /* 编码元数据的解析 */
   D3D12_VIDEO_CMD_WRITE_BUFFER_IMMEDIATE, /* 立即写入 */
   D3D12_VIDEO_CMD_BEGIN_QUERY, /* 开始查询 */
   D3D12_VIDEO_CMD_END_QUERY, /* 结束查询 */
   D3D12_VIDEO_CMD_RESOLVE_QUERY_DATA, /* 汇集查询数据 */
   D3D12_VIDEO_CMD_SET_PREDICATION, /* 设谓词 */
};

/* 记录之间的对齐：16 字节。记录头按同样的对齐取整，载荷从取整处开始，因此同
 * 一条记录的载荷与下一条记录的载荷都在 16 字节的边界上。 */
#define D3D12_VIDEO_CMD_ALIGN 16u

/* 记录头占用分配的前缀字节数：头的字节数按 D3D12_VIDEO_CMD_ALIGN 向上取整。 */
#define D3D12_VIDEO_CMD_PREFIX_BYTES                                        \
   ((sizeof(struct d3d12_video_cmd_record) + (D3D12_VIDEO_CMD_ALIGN - 1u)) & \
    ~(size_t)(D3D12_VIDEO_CMD_ALIGN - 1u))

/* 记录头：种类、载荷字节数、下一条。下一条为空表示这是列表的最后一条记录。 */
struct d3d12_video_cmd_record {
   enum d3d12_video_cmd_kind kind;
   size_t bytes;
   struct d3d12_video_cmd_record *next;
};

/* 记录的载荷起点。载荷按 D3D12_VIDEO_CMD_ALIGN 对齐。 */
static inline void *
d3d12_video_cmd_payload(const struct d3d12_video_cmd_record *record)
{
   return (uint8_t *)(uintptr_t)record + D3D12_VIDEO_CMD_PREFIX_BYTES;
}

/* 一段伴随队列里最多记几条命令缓冲：一段录制期间按需要开新的命令缓冲，但同
 * 一段伴随记录只放得下先取到的几条；超过时开新的一段。本驱动的一段录制只用
 * 一条命令缓冲，留出余量。 */
#define D3D12_VIDEO_CMD_COMPANION_CMDBUFS 4u

/* 伴随段记录的载荷：这一段取用的命令缓冲数组与条数。命令缓冲属于命令分配器
 * （d3d12_cmd_pool.c），执行器按这些句柄交给后端。 */
struct d3d12_video_cmd_companion {
   uint32_t count;
   void *cmdbufs[D3D12_VIDEO_CMD_COMPANION_CMDBUFS];
};

#endif /* D3D12_VIDEO_CMD_H */
