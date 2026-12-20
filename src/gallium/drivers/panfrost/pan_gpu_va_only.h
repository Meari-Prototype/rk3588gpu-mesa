/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 只有 GPU 地址的资源在发射路径与批次跟踪上的两条判定。
 *
 * 这类资源是平铺资源（D3D11 平铺资源 Tier 1）的身份分配：panfrost_resource 的
 * gpu_va_only 为真、bo 为 NULL，plane.base 是建立时向 VidMm 预留的那段 GPU 地址的
 * 起点。块落在平铺池的哪一块由页表决定，未映射的块落在占位分配上，因此整段地址
 * 随时可访问。资源本身没有普通 BO，由此有两条规则：
 *   - 纹理视图、缓冲视图与存储缓冲描述符的地址一律取 plane.base，不取 bo->ptr.gpu。
 *     普通资源的 plane.base 与 bo->ptr.gpu 相同（换 BO 时两者一起改），两类资源因此
 *     走同一行代码。
 *   - 批次的 BO 表里没有它（平铺池的分配也不在表里），无从判断哪个批次读写过它，
 *     按"每个批次都可能用到"处理：写它之前提交其它批次，按资源刷新时提交全部批次。
 *     多提交几次批次只影响性能，不影响结果；漏提交会让后一个批次读到前一个批次
 *     尚未写完的内容。
 *
 * 纯函数，只依赖标准头。pan_cmdstream.c 与 pan_job.c 调用这里的函数，
 * pan_gpu_va_only_test.c 用同一份。
 */
// 文档：D11-OPT-TGVA

#ifndef PAN_GPU_VA_ONLY_H
#define PAN_GPU_VA_ONLY_H

#include <stdbool.h>
#include <stdint.h>

/* 资源能否建纹理视图或缓冲视图：有普通 BO，或只有 GPU 地址且段起点非 0。 */
static inline bool
pan_rsrc_view_address_ok(bool has_bo, bool gpu_va_only, uint64_t plane_base)
{
   if (has_bo)
      return true;
   return gpu_va_only && plane_base != 0;
}

/* 批次是否可能用到资源。has_bo 为假时批次表里没有这个资源，恒返回真；否则返回 BO 表
 * 里的访问位（table_access）。 */
static inline bool
pan_batch_may_use_rsrc(bool has_bo, bool table_access)
{
   return has_bo ? table_access : true;
}

#endif /* PAN_GPU_VA_ONLY_H */
