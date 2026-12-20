/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 推送常量从真缓冲取数时的绑定范围。pan_cmdstream.c 的 panfrost_emit_const_buf
 * 与 pan_push_const_test 调同一份。
 *
 * 推送字的偏移来自着色器的推送分析，只受着色器声明的常量缓冲大小约束，不受应用
 * 绑定的窗口约束。D3D11.1 允许绑定比着色器声明小的窗口（VSSetConstantBuffers1
 * 的 FirstConstant、NumConstants）；越界读按绑定的大小判定，结果为 0
 * [参考: D3D11.3 功能规范
 * "Out of bounds access to ConstantBuffers returns 0 in all components. Out of
 * bounds behavior is always with respect to the size of the buffer bound at that
 * slot."]。直接按偏移读 BO 会读到窗口外的数据，窗口落在缓冲尾部时还会读到 BO
 * 末尾之外。
 *
 * 与 gallium 头无关：主机单测不带驱动也能编。
 */
// 文档：D3D-LOAD-D111

#ifndef PAN_PUSH_CONST_H
#define PAN_PUSH_CONST_H

#include <stdbool.h>
#include <stdint.h>

/* 绑定窗口里可读的字节数：窗口长度，再截到资源的末尾（gallium 的
 * pipe_constant_buffer 不保证 buffer_offset + buffer_size 不超过资源长度）。
 * 窗口起点在资源之外时为 0 */
static inline uint64_t
pan_push_const_window(uint64_t buffer_offset, uint64_t buffer_size,
                      uint64_t resource_size)
{
   if (buffer_offset >= resource_size)
      return 0;

   const uint64_t rest = resource_size - buffer_offset;

   return buffer_size < rest ? buffer_size : rest;
}

/* 窗口内偏移 word_offset 处的一个 32 位推送字是否整个落在窗口里。不在时这个
 * 字按 0 推送 */
static inline bool
pan_push_const_word_in_window(uint32_t word_offset, uint64_t window)
{
   return (uint64_t)word_offset + 4 <= window;
}

/* 推送字的来源缓冲在 CPU 上能不能读。推送字在发绘制时由 CPU 从缓冲的映射里取，
 * 没有 CPU 映射的缓冲取不到：
 *   - 只有 GPU 地址的平铺缓冲（panfrost_resource 的 gpu_va_only，没有 BO）；
 *   - 导入时标了 PIPE_RESOURCE_FLAG_UNMAPPABLE 的分配（pan_bo_is_unmappable_import）。
 * 着色器读哪几个字由编译时的推送分析定（pan_shader.c 把 UBO 0 设为可推送），编好的
 * 程序从推送区读这些字、不再经 UBO 读，所以发绘制时不能临时改回 UBO 读取；这两类
 * 缓冲作 UBO 0 时推送字按 0 推送，调用方写一行原因。按 D3D11 的规则这两类都不会
 * 作常量缓冲：平铺资源不允许常量缓冲绑定（功能规范 5.9.2.3 "Supported Bind
 * Flags ... (not _CONSTANT_BUFFER ...)"，panfrost_resource_create_gpu_va_buffer
 * 同样拒绝这一绑定），不可映射的共享分配只有二维纹理（d3d10umd 的 Resource.cpp 只对
 * 可显示候选的纹理置这一标志）。 */
enum pan_push_const_source {
   PAN_PUSH_CONST_SOURCE_MAPPED = 0,  /* 有 CPU 映射（或映射失败另行处理） */
   PAN_PUSH_CONST_SOURCE_GPU_VA_ONLY, /* 只有 GPU 地址，没有 BO */
   PAN_PUSH_CONST_SOURCE_UNMAPPABLE,  /* 导入的不可映射分配 */
};

static inline enum pan_push_const_source
pan_push_const_source_of(bool has_bo, bool gpu_va_only, bool unmappable_import)
{
   if (gpu_va_only || !has_bo)
      return PAN_PUSH_CONST_SOURCE_GPU_VA_ONLY;
   if (unmappable_import)
      return PAN_PUSH_CONST_SOURCE_UNMAPPABLE;
   return PAN_PUSH_CONST_SOURCE_MAPPED;
}

static inline const char *
pan_push_const_source_name(enum pan_push_const_source s)
{
   switch (s) {
   case PAN_PUSH_CONST_SOURCE_MAPPED:
      return "cpu-mapped";
   case PAN_PUSH_CONST_SOURCE_GPU_VA_ONLY:
      return "gpu-va-only (tiled buffer, no BO)";
   case PAN_PUSH_CONST_SOURCE_UNMAPPABLE:
      return "unmappable import (PIPE_RESOURCE_FLAG_UNMAPPABLE)";
   }
   return "unknown";
}

#endif /* PAN_PUSH_CONST_H */
