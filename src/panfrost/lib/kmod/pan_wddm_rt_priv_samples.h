/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-W32X

/*
 * 运行时私有数据的样本库：开发板上 D3D12 运行时自建的共享对象的运行时私有数据
 * 原文（280 字节，70 个双字），以及 D3D12 用户态驱动为同一对象写的描述块。单测
 * pan_wddm_rt_priv 专用（不进驱动），比对规则在 pan_wddm_rt_priv.h
 * （pan_wddm_rt_priv_compare）。单测核三件事：每行样本按规则比对一致；版本表
 * （pan_wddm_rt_priv_runtime_row）的每一行在这里都有缓冲类与纹理类两类原文；改过
 * 一个要比的双字的样本比出不同。
 *
 * 每份原文一行（pan_wddm_rt_samples[]）：运行时名、ms、ls、取样进程的架构、对象
 * 名、70 个双字、描述块的构造函数，以及这一份原文里本驱动有意写成不同值的偏移与
 * 本驱动的值（偏移必须在 pan_wddm_rt_priv_cmp_own 的表里，原文必须确实不同）。
 *
 * 现有的六行：开发板系统运行时 ARM64X 10.0.26100.9457（System32\D3D12Core.dll）在
 * ARM64 与 x64 两个进程里自建的三类对象，取自 vkxprobe d12share 一组的
 * "rt_bytes=280 dwords=" 行，同一行另打的描述块字段两个进程逐字相同：
 *   - heap：CreateHeap 256 KiB 默认堆，ALLOW_ONLY_BUFFERS（缓冲类）；
 *   - buffer：CreateCommittedResource 64 KiB 缓冲（缓冲类）；
 *   - tex_plain64：CreateCommittedResource 64x64 R8G8B8A8_UNORM，不带资源标志
 *     （纹理类）。
 *
 * 新增样本的做法（x86、Agility 运行时，或开发板 Windows 更新之后的系统运行时）：
 * 跑 d3d12probe -share -rtpriv（判据 VK-DEV-W32X:rt-priv），从
 * "D12P-RTPRIV-RUNTIME" 行抄 ms、ls 与架构，从 share_heap、share_buffer、
 * share_rtpriv_tex64 三行 "D12P-RTPRIV" 的 "dwords=" 之后贴 70 个双字作原文；描述块
 * 按同一行 "res_dwords=" 的第 15 个双字起（资源级私有数据 56 字节头部之后）的
 * 字段构造（现有三个构造函数的取值就是这样来的）。比对一致后，才能在版本表加这
 * 一份运行时的行。
 *
 * 只包含标准头与 pan_wddm_rt_priv.h。
 */

#ifndef PAN_WDDM_RT_PRIV_SAMPLES_H
#define PAN_WDDM_RT_PRIV_SAMPLES_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "pan_wddm_rt_priv.h"

/* ---- 描述块（D3D12 用户态驱动为同一对象写的） ------------------------------- */

/* 三类对象共有的字段：版本 3、64 KiB 堆对齐、L0、CPU 不可访问、单级单层单采样、
 * DDI 布局 ROW_MAJOR（缓冲与按 ROW_MAJOR 答复的纹理都记它） */
static inline void
pan_wddm_rt_sample_desc_common(struct pan_wddm_shared_desc *d)
{
   memset(d, 0, sizeof(*d));
   d->magic = PAN_WDDM_SHARED_DESC_MAGIC;
   d->version = PAN_WDDM_SHARED_DESC_VERSION;
   d->size = (uint16_t)sizeof(*d);
   d->heap_alignment = 65536;
   d->heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   d->heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   d->depth_or_array_size = 1;
   d->mip_levels = 1;
   d->sample_count = 1;
   d->layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
}

/* heap：带资源（覆盖整个堆的缓冲）、256 KiB 堆、DDI 堆标志 0x26、资源标志 0x90。
 * 开发板的描述块没有 buffer_byte_size，缓冲按现行版本的口径记 Width */
static inline void
pan_wddm_rt_sample_desc_heap(struct pan_wddm_shared_desc *d)
{
   pan_wddm_rt_sample_desc_common(d);
   d->flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
   d->heap_byte_size = 262144;
   d->heap_flags = 0x26;
   d->resource_type = PAN_WDDM_SHARED_RT_BUFFER;
   d->width = 262144;
   d->buffer_byte_size = 262144;
   d->height = 1;
   d->resource_flags = 0x90;
}

/* buffer：64 KiB 提交缓冲，DDI 堆标志 0xA6（提交资源另带隐含堆位） */
static inline void
pan_wddm_rt_sample_desc_buffer(struct pan_wddm_shared_desc *d)
{
   pan_wddm_rt_sample_desc_common(d);
   d->flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
   d->heap_byte_size = 65536;
   d->heap_flags = 0xa6;
   d->resource_type = PAN_WDDM_SHARED_RT_BUFFER;
   d->width = 65536;
   d->buffer_byte_size = 65536;
   d->height = 1;
   d->resource_flags = 0x90;
}

/* tex_plain64：64x64 R8G8B8A8_UNORM（格式 28），资源标志 0x10（SHADER_RESOURCE），
 * 头部有效、可跨 API（flags 0x7），行距 256、图像 16384 字节 */
static inline void
pan_wddm_rt_sample_desc_tex_plain64(struct pan_wddm_shared_desc *d)
{
   pan_wddm_rt_sample_desc_common(d);
   d->flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
              PAN_WDDM_SHARED_DESC_F_CROSS_API |
              PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   d->heap_byte_size = 65536;
   d->heap_flags = 0xa6;
   d->resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   d->format = 28;
   d->width = 64;
   d->height = 64;
   d->resource_flags = 0x10;
   d->plane_count = 1;
   d->image_size = 16384;
   d->row_pitch = 256;
}

/* ---- 原文（开发板 ARM64X 10.0.26100.9457） ----------------------------------- */

/* heap 的 ARM64 原文 */
static const uint32_t f6_heap_arm64[PAN_WDDM_RT_PRIV_DWORDS] = {
   0x00000068u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x01000014u, 0x00000000u, 0x00000001u, 0x00000000u,
   0x00000000u, 0x0033004eu, 0x00550032u, 0x0044002eu, 0x004c004cu, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000048u, 0x00000006u, 0x00000000u, 0x00000000u,
   0x00040000u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00000000u, 0x00000001u,
   0x00000001u, 0x00000001u, 0x00010000u, 0x00000000u, 0x000000c1u, 0x00000000u,
   0x00000002u, 0x00000000u, 0x00000068u, 0x00000006u, 0x00000001u, 0x00000000u,
   0x00000001u, 0x00007ff9u, 0x00010000u, 0x00000000u, 0x00040000u, 0x00000000u,
   0x00000001u, 0x00010001u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00000001u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000002u, 0xffffc015u,
};
/* buffer 的 ARM64 原文 */
static const uint32_t f6_buffer_arm64[PAN_WDDM_RT_PRIV_DWORDS] = {
   0x00000068u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00001e80u,
   0x00000000u, 0x00000000u, 0x73f0e0c0u, 0x000000d2u, 0x00000001u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00010000u, 0x00000000u, 0x00010000u, 0x00000000u,
   0x00000001u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00000001u, 0x00000000u,
   0x00010000u, 0x00000000u, 0x00000048u, 0x00000006u, 0x00000000u, 0x00000000u,
   0x00010000u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00000000u, 0x00000001u,
   0x00000001u, 0x00000001u, 0x00010000u, 0x00000000u, 0x000000c1u, 0x00000000u,
   0x10000102u, 0x00000000u, 0x00000068u, 0x00000006u, 0x00000001u, 0x00000000u,
   0x00000001u, 0x00007ff9u, 0x00010000u, 0x00000000u, 0x00010000u, 0x00000000u,
   0x00000001u, 0x00010001u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00000001u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
};
/* tex_plain64 的 ARM64 原文 */
static const uint32_t f6_tex_plain64_arm64[PAN_WDDM_RT_PRIV_DWORDS] = {
   0x00000068u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x7e6b6ca0u, 0x00007ff9u, 0x00000001u, 0x00000000u,
   0x00000000u, 0x00001e80u, 0x00000001u, 0x00000000u, 0x00010000u, 0x00000000u,
   0x00000009u, 0x00000000u, 0x7f1441f0u, 0x00000283u, 0x00000001u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000048u, 0x00000006u, 0x00000000u, 0x000000d2u,
   0x00010000u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00000000u, 0x00000001u,
   0x00000001u, 0x00000001u, 0x00010000u, 0x00000000u, 0x00000045u, 0x00000000u,
   0x10000102u, 0x00000000u, 0x00000068u, 0x00000006u, 0x00000001u, 0x00000000u,
   0x00000003u, 0x00007ff9u, 0x00010000u, 0x00000000u, 0x00000040u, 0x00000000u,
   0x00000040u, 0x00010001u, 0x0000001cu, 0x00000001u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
};
/* heap 的 x64 原文 */
static const uint32_t f6_heap_x64[PAN_WDDM_RT_PRIV_DWORDS] = {
   0x00000068u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x728fac8au, 0xffff28a3u, 0x00000001u, 0x00000000u,
   0x00000000u, 0x00007ff8u, 0xf6723ae0u, 0x00007ff9u, 0xf66f0000u, 0x00007ff9u,
   0x00000001u, 0x00000000u, 0xfaa84000u, 0x00007ff9u, 0xf66f0000u, 0x00007ff9u,
   0x0000f7e0u, 0x00000000u, 0x00000048u, 0x00000006u, 0x00000000u, 0x00000000u,
   0x00040000u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00000000u, 0x00000001u,
   0x00000001u, 0x00000001u, 0x00010000u, 0x00000000u, 0x000000c1u, 0x00000000u,
   0x00000002u, 0x00000000u, 0x00000068u, 0x00000006u, 0x00000001u, 0x000000b1u,
   0x00000001u, 0x00007ff9u, 0x00010000u, 0x00000000u, 0x00040000u, 0x00000000u,
   0x00000001u, 0x00010001u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00000001u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000002u, 0x00000000u,
};
/* buffer 的 x64 原文 */
static const uint32_t f6_buffer_x64[PAN_WDDM_RT_PRIV_DWORDS] = {
   0x00000068u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x7d8c568bu, 0x00007ff9u, 0x00000001u, 0x00000000u,
   0x00000000u, 0x0000023cu, 0x00000026u, 0x00000000u, 0xbb8fdf60u, 0x000000b1u,
   0x00000001u, 0x00007ff7u, 0xbb8fe3e0u, 0x000000b1u, 0x0000000fu, 0x00000207u,
   0x00000000u, 0x00000000u, 0x00000048u, 0x00000006u, 0x00000000u, 0x00000000u,
   0x00010000u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00000000u, 0x00000001u,
   0x00000001u, 0x00000001u, 0x00010000u, 0x00000000u, 0x000000c1u, 0x00000000u,
   0x10000102u, 0x000000b1u, 0x00000068u, 0x00000006u, 0x00000001u, 0x00010001u,
   0x00000001u, 0x00007ff9u, 0x00010000u, 0x00000000u, 0x00010000u, 0x00000000u,
   0x00000001u, 0x00010001u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00000001u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x000000b1u,
};
/* tex_plain64 的 x64 原文 */
static const uint32_t f6_tex_plain64_x64[PAN_WDDM_RT_PRIV_DWORDS] = {
   0x00000068u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00007ff9u,
   0x00000000u, 0x00000000u, 0x7d8c568bu, 0x00007ff9u, 0x00000001u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000026u, 0x00000000u, 0xbb8fdf60u, 0x000000b1u,
   0x00000001u, 0x00007ff7u, 0xbb8fe3e0u, 0x000000b1u, 0x00000014u, 0x00000207u,
   0x00000000u, 0x00000000u, 0x00000048u, 0x00000006u, 0x00000000u, 0x00000000u,
   0x00010000u, 0x00000000u, 0x00000001u, 0x00000000u, 0x00000000u, 0x00000001u,
   0x00000001u, 0x00000001u, 0x00010000u, 0x00000000u, 0x00000045u, 0x00000000u,
   0x10000102u, 0x0000023du, 0x00000068u, 0x00000006u, 0x00000001u, 0x00010001u,
   0x00000003u, 0x00007ff9u, 0x00010000u, 0x00000000u, 0x00000040u, 0x00000000u,
   0x00000040u, 0x00010001u, 0x0000001cu, 0x00000001u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x000000b1u,
};

/* ---- 样本表 ---------------------------------------------------------------- */

/* 一份原文里本驱动有意写成不同值的一个双字：偏移与本驱动的值 */
struct pan_wddm_rt_sample_own {
   uint32_t off;
   uint32_t mine;
};

/* 一份样本最多几个有意不同的双字（own 以 off 为 0 的一项结束） */
#define PAN_WDDM_RT_SAMPLE_OWN_MAX 6

struct pan_wddm_rt_sample {
   const char *runtime; /* 运行时名，同 pan_wddm_rt_known_runtime.name */
   uint32_t ms, ls;     /* 取样进程装载的 D3D12Core.dll 的版本 */
   const char *process; /* 取样进程的架构：arm64、x64、x86 */
   const char *object;  /* heap、buffer、tex_plain64 */
   const uint32_t *dwords;
   void (*desc)(struct pan_wddm_shared_desc *d);
   struct pan_wddm_rt_sample_own own[PAN_WDDM_RT_SAMPLE_OWN_MAX];
};

#define PAN_WDDM_RT_SAMPLE_ARM64X_9457 "ARM64X 10.0.26100.9457", 0x000A0000u, 0x65F424F1u

/* 有意不同的取值：0xA0 本驱动写 SHARED（1）；0xA8 缓冲写 0、纹理写隐含堆位；
 * 0x110 缓冲写 OPEN_AS_HEAP（2，提交缓冲的原文为 0，堆的原文也是 2，不列）；
 * 0xC8 ROW_MAJOR 纹理写 0（原文 65536）；0xEC 照描述块写 ROW_MAJOR（原文是 API 的
 * UNKNOWN）。理由见 pan_wddm_rt_priv_cmp_own_row */
#define PAN_WDDM_RT_SAMPLE_OWN_HEAP                                            \
   { { 0xA0u, PAN_WDDM_RT_HEAP_FLAG_SHARED }, { 0xA8u, 0u }, { 0u, 0u } }
#define PAN_WDDM_RT_SAMPLE_OWN_BUFFER                                          \
   { { 0xA0u, PAN_WDDM_RT_HEAP_FLAG_SHARED }, { 0xA8u, 0u },                   \
     { 0x110u, PAN_WDDM_RT_RES_INTERNAL_OPEN_AS_HEAP }, { 0u, 0u } }
#define PAN_WDDM_RT_SAMPLE_OWN_TEX                                             \
   { { 0xA0u, PAN_WDDM_RT_HEAP_FLAG_SHARED },                                  \
     { 0xA8u, PAN_WDDM_RT_HEAP_INTERNAL_IMPLICIT }, { 0xC8u, 0u },             \
     { 0xECu, PAN_WDDM_RT_LAYOUT_ROW_MAJOR }, { 0u, 0u } }

static const struct pan_wddm_rt_sample pan_wddm_rt_samples[] = {
   { PAN_WDDM_RT_SAMPLE_ARM64X_9457, "arm64", "heap", f6_heap_arm64,
     pan_wddm_rt_sample_desc_heap, PAN_WDDM_RT_SAMPLE_OWN_HEAP },
   { PAN_WDDM_RT_SAMPLE_ARM64X_9457, "arm64", "buffer", f6_buffer_arm64,
     pan_wddm_rt_sample_desc_buffer, PAN_WDDM_RT_SAMPLE_OWN_BUFFER },
   { PAN_WDDM_RT_SAMPLE_ARM64X_9457, "arm64", "tex_plain64",
     f6_tex_plain64_arm64, pan_wddm_rt_sample_desc_tex_plain64,
     PAN_WDDM_RT_SAMPLE_OWN_TEX },
   { PAN_WDDM_RT_SAMPLE_ARM64X_9457, "x64", "heap", f6_heap_x64,
     pan_wddm_rt_sample_desc_heap, PAN_WDDM_RT_SAMPLE_OWN_HEAP },
   { PAN_WDDM_RT_SAMPLE_ARM64X_9457, "x64", "buffer", f6_buffer_x64,
     pan_wddm_rt_sample_desc_buffer, PAN_WDDM_RT_SAMPLE_OWN_BUFFER },
   { PAN_WDDM_RT_SAMPLE_ARM64X_9457, "x64", "tex_plain64", f6_tex_plain64_x64,
     pan_wddm_rt_sample_desc_tex_plain64, PAN_WDDM_RT_SAMPLE_OWN_TEX },
};

#define PAN_WDDM_RT_SAMPLE_COUNT                                               \
   (sizeof(pan_wddm_rt_samples) / sizeof(pan_wddm_rt_samples[0]))

#endif /* PAN_WDDM_RT_PRIV_SAMPLES_H */
