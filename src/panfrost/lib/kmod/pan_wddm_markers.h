/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D12-INTG-ETW

/*
 * D3D12 的 ETW 标记数据。一次提交可以带若干张命令列表
 * API 序号数组与对应的历史缓冲句柄，运行时把 GPU 时间戳从历史缓冲取出写进
 * ETW。
 *
 * 三个使用方共用这份定义：前端（一张带 ENABLE_MARKERS 的列表一项）、PanVK
 * （挂在一次提交的最后一个提交包上）与 kmod（核一遍再交给传输）。本头是纯 C：
 * 不引 Vulkan 头、kmod 内部结构与 WDK 头（写法同同目录的 pan_wddm_umdetw.h）。
 *
 * 布局照 WDK 10.0.26100.6584 的 um/d3dumddi.h 逐字段誊写：
 * D3DDDI_BATCHEDMARKERDATA 在 ，D3DDDICB_SUBMITCOMMAND 的标记尾部
 * 在 。类型用中立的 C 类型（void * 与 uint32_t）运行时列表句柄是
 * 指针宽的 HANDLE，历史缓冲句柄与低位数组是 32 位的 D3DKMT_HANDLE 与 UINT。
 * 大小与低位数组的偏移在下面按 64 位与 32 位两种布局各核一次。
 */

#pragma once

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

/* 标记日志类型，取值同 D3DDDI_MARKERLOGTYPE [SDK: um/d3dumddi.h]。
 * D3D12 只用 NONE 与 BATCHED：PROFILE（1）与 FT_PROFILE（2）是 D3D9、D3D11
 * SetMarkerMode 模式，D3D12 没有这个入口。 */
#define PAN_WDDM_MARKER_LOG_NONE    0u
#define PAN_WDDM_MARKER_LOG_BATCHED 3u

/*
 * 批量模式下的一项，成员次序与类型同 D3DDDI_BATCHEDMARKERDATA
 * [SDK: um/d3dumddi.h]：
 *   hRTCommandListHandle          建列表时运行时的 D3D12DDI_HRTCOMMANDLIST
 *   FirstAPISequenceNumberHigh    这一批 API 序号的高 32 位
 *   CompletedAPISequenceNumberLowSize 低位数组的元素个数
 *   pCompletedAPISequenceNumberLow 低 32 位数组（元素个数同上）
 * 每项对应一张命令列表与一块历史缓冲，二者同序同数。
 */
struct pan_wddm_batched_marker {
   void *rt_command_list;
   uint32_t apiseq_high;
   uint32_t apiseq_low_count;
   const uint32_t *apiseq_low;
};

/*
 * 一次提交的标记数据。字段与 D3DDDICB_SUBMITCOMMAND 的标记尾部一一对应
 * [SDK: um/d3dumddi.h]：
 *   log_type              MarkerLogType（PAN_WDDM_MARKER_LOG_*）
 *   render_cb_sequence    RenderCBSequence，每台设备从 1、每次带标记的提交
 *                         加一，同一个值写进本次每块历史缓冲的头
 *   batch_count           BatchedMarkerDataCount，batches 的元素个数
 *   batches               pBatchedMarkerData，按列表次序
 *   history_buffer_count  NumHistoryBuffers，等于 batch_count
 *   history_buffers       HistoryBufferArray，D3DKMT_HANDLE 数组，与 batches
 *                         同序同数
 * 数组与结构由调用方持有，pfnSubmitCommandCb 同步返回之前一直有效。
 */
struct pan_wddm_submit_markers {
   uint32_t log_type;
   uint32_t render_cb_sequence;
   uint32_t batch_count;
   const struct pan_wddm_batched_marker *batches;
   uint32_t history_buffer_count;
   const uint32_t *history_buffers;
};

/* D3DDDI_BATCHEDMARKERDATA 在 64 位（x64、ARM64）下 24 字节、低位数组在偏移
 * 16；32 位（x86）下 16 字节、低位数组在偏移 12。偏移随指针宽度变化，用
 * sizeof(void *) 选那一组。 */
static_assert(sizeof(struct pan_wddm_batched_marker) ==
              (sizeof(void *) == 8 ? 24u : 16u),
              "pan_wddm_batched_marker 的大小与 D3DDDI_BATCHEDMARKERDATA 不同");

static_assert(offsetof(struct pan_wddm_batched_marker, apiseq_high) ==
              (sizeof(void *) == 8 ? 8u : 4u),
              "pan_wddm_batched_marker 的高 32 位偏移不对");

static_assert(offsetof(struct pan_wddm_batched_marker, apiseq_low) ==
              (sizeof(void *) == 8 ? 16u : 12u),
              "pan_wddm_batched_marker 的低位数组偏移不对");
