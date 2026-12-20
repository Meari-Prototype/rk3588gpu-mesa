/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D12-CACH-PLUG

/*
 * 不连适配器的 pan_wddm 传输：编译器插件与离线编译用的 kmod 后端。
 *
 * 用途：编译器插件必须能在没有适配器、没有显示栈的机器上编译着色器（云端编译机
 * 只有处理器）。这张传输把 kmod 用到的内核调用换成主机内存与假句柄：设备查询回
 * 开发板实测的参数，分配是主机内存，GPU 虚拟地址从一个固定区间按页递增发放，
 * 提交只计数、不执行。
 *
 * 用法：pan_wddm_offline_xport_create() 建一张表，把返回的指针原样作为 xctx 交给
 * pan_wddm_kmod_dev_create_with_xport()（表是传输私有结构的第一个成员，私有状态
 * 与表在同一个地址）。设备销毁之后调 pan_wddm_offline_xport_destroy() 放掉表。
 *
 * 提交不执行，读回的 GPU 写入内容不可信：这份数据只供编译使用，不能当作 GPU
 * 执行过的结果。
 */

#pragma once

#include <stdint.h>

#include "pan_wddm_xport.h"

#ifdef PAN_WDDM

/* 一张离线传输的参数表。取值与单测假 kmod（tests/d3d12_fake_kmod.c）的
 * DEV_QUERY 应答逐字段相同：GPU 号、核心掩码等为开发板实测，其余是那张假表里
 * 假设值（逐项说明见该文件）。编译出的二进制只由这些参数与变体号决定，同一
 * 产品号的芯片共用一份。
 *
 * GPU 号（gpu_id）的高 16 位是产品号（0xa867 = Mali-G610），低 16 位是版本号。
 * 插件与用户态驱动按产品号选适配器族。 */
struct pan_wddm_offline_props {
   uint32_t gpu_id;
   uint32_t gpu_rev;
   uint32_t tiler_features;
   uint32_t mem_features;
   uint32_t mmu_features;
   uint32_t thread_features;
   uint32_t max_threads;
   uint32_t thread_max_workgroup_size;
   uint32_t thread_max_barrier_size;
   uint64_t shader_present;
   uint64_t l2_present;
   uint64_t tiler_present;
   uint32_t csg_slot_count;
   uint32_t cs_slot_count;
   uint32_t cs_reg_count;
   uint32_t scoreboard_slot_count;
   uint64_t timestamp_frequency;
   uint64_t current_timestamp;
   uint8_t allowed_group_priorities;
};

/* Mali-G610（RK3588）的参数表，常驻，不归调用方。 */
const struct pan_wddm_offline_props *
pan_wddm_offline_props_g610(void);

/* 建一张离线传输。props 为空时用 Mali-G610 的参数。返回的指针用作传输表，也用作
 * 传给 pan_wddm_kmod_dev_create_with_xport() 的 xctx。失败返回 NULL。 */
struct pan_wddm_xport *
pan_wddm_offline_xport_create(const struct pan_wddm_offline_props *props);

/* 放掉传输与其中仍未归还的分配、栅栏。设备必须先销毁。xport 为空时什么都不做；
 * 不是离线传输时写一行原因、什么都不做。 */
void
pan_wddm_offline_xport_destroy(struct pan_wddm_xport *xport);

/* 传输的计数。reason_lines 是按"同一原因只写第一行"写出的原因行数，单测按它
 * 核对只写一次；内存不足一类直接写出的失败行不计入。submission_reason_lines 是
 * "submission <n> is not executed (no GPU)" 实际写出的行数：提交只记第一次，
 * 单测按它核对提交多次只写一行。out 或 xport 为空时什么都不做；xport 不是离线
 * 传输时写一行原因、什么都不做（out 不动）。 */
struct pan_wddm_offline_stats {
   uint32_t submissions;
   uint32_t allocations;
   uint32_t outstanding_allocations;
   uint32_t reason_lines;
   uint32_t submission_reason_lines;
};

void
pan_wddm_offline_counts(const struct pan_wddm_xport *xport,
                        struct pan_wddm_offline_stats *out);

#endif /* PAN_WDDM */
