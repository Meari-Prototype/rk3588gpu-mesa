/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD-SUB、VID-D11V-LEGCY、VID-D12V-ENC

/*
 * kmod 的视频入口：建拆视频上下文、命令缓冲与视频监视栅栏，分配的 32 位映射与
 * 解映射，写表提交与 CPU 等栅栏。所有内核调用经 struct pan_wddm_xport 的传输表，
 * 不另写一套 D3DKMT*：建拆视频上下文经 create_context_virtual / destroy_context
 * （节点序与单元号都由调用方给，私有数据 RKG_VID_CTX_PRIV），命令缓冲经
 * create_paging_queue / create_allocation2 / map_gpu_virtual_address / lock2，
 * 监视栅栏经 pan_wddm_fence_*。读 0x VIDEO_STATE 与"视频节点是否可用"的判定
 * 不在本层：前端按自己的转义通道读，判定在前端的公共层。
 *
 * 本头把纯判定写成静态内联，供电脑上的逐值单测（pan_wddm_kmod_video_test.c）
 * 建上下文私有数据的填写与建上下文参数的核对、DmaBufferPrivateDataSize 的核对、
 * 映射与解映射参数的核对、视频映射登记表与"有等不到的在途作业"的设备集合。纯判定
 * 只依赖主仓库契约头（rk3588gpu_wddm.h）与标准头，不发内核调用、不打日志。
 *
 * 视频单元没有命令处理器：一次作业是一张寄存器写表，走提交私有数据
 * RKG_VID_SUB_PRIV（3088 字节），不放进 DMA 缓冲；命令缓冲只为满足系统提交入口
 * 要一个 GPU 虚拟地址与长度。
 */

#pragma once

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "rk3588gpu_wddm.h"  /* RKG_VID_CTX_PRIV、RKG_VID_SUB_PRIV_SIZE、RKG_ALLOC_PRIV2 */

#include "pan_wddm_kmod_video_paging.h"   /* 提交之前要等的分页点 */

#ifdef __cplusplus
extern "C" {
#endif

struct pan_kmod_dev;          /* 只当不透明句柄传给下面的入口（fence.h 同款约定） */
struct pan_wddm_fence;        /* 视频监视栅栏快照（pan_wddm_fence.h） */

/* 视频上下文可用的节点序上限：一个适配器至多 64 个节点（节点序 0～63），节点 0
 * 是 3D。哪个单元在哪个节点上随内核开关变化（AV1 关、编码开时节点 2 是编码核），
 * 本层不知道这层对应，节点序与单元号都由前端按节点元数据的名字查出后给进来。 */
#define PAN_WDDM_VIDEO_NODE_ORDINAL_MAX 63u

/* 命令缓冲一块 64 KiB：视频单元不读它，系统的提交入口只要一个 GPU 虚拟地址与
 * 长度。字节数随命令缓冲句柄交出（pan_wddm_kmod_video_cmdbuf.size），调用方提交时
 * 取那一项，不另记这个值。 */
#define PAN_WDDM_VIDEO_CMD_BYTES (64u * 1024u)

/* ---- 纯判定（静态内联，单测直接传入值，不进内核） ---- */

/* 建上下文私有数据 RKG_VID_CTX_PRIV 的填写：魔数、版本、单元号、标志与保留。
 * 单元号由调用方给；内核要求它等于该节点序在节点表里的单元号，不等时拒绝并写
 * 原因（受理条件见契约头）。 */
static inline void
pan_wddm_kmod_video_fill_ctx_priv_unit(RKG_VID_CTX_PRIV *priv, uint32_t unit)
{
   if (!priv)
      return;
   priv->Magic = (uint32_t)RKG_VID_CTX_PRIV_MAGIC;
   priv->Version = (uint16_t)RKG_VID_CTX_PRIV_VERSION;
   priv->Unit = (uint16_t)unit;
   priv->Flags = RKG_VID_CTX_FLAGS_NONE;
   priv->Reserved = 0u;
}

/* 建上下文参数核对：节点序 1～63（不是 3D 节点，不超出节点上限），单元号是契约头
 * 视频单元之一：五个解码与编码单元（RKG_VID_SUB_UNIT_VDPU381～RKJPEGD，1～5）、
 * RGA3（7）与 IEP2（8，硬件去隔行）。单元 6（VEPU121，四核 JPEG 编码）与 9 以上
 * 都不收。私有数据整份 RKG_VID_CTX_PRIV（16 字节）。只核范围，不核节点序与单元号的
 * 对应：那层对应只有前端的节点映射知道，由内核按节点表最终核对。 */
static inline bool
pan_wddm_kmod_video_ctx_args_ok(uint32_t node_ordinal, uint32_t unit,
                                uint32_t priv_size)
{
   if (node_ordinal < 1u || node_ordinal > PAN_WDDM_VIDEO_NODE_ORDINAL_MAX ||
       priv_size != (uint32_t)RKG_VID_CTX_PRIV_SIZE)
      return false;
   if (unit >= (uint32_t)RKG_VID_SUB_UNIT_VDPU381 &&
       unit <= (uint32_t)RKG_VID_SUB_UNIT_RKJPEGD)
      return true;
   return unit == (uint32_t)RKG_VID_SUB_UNIT_RGA3 ||
          unit == (uint32_t)RKG_VID_SUB_UNIT_IEP2;
}

/* 建上下文报告的 DmaBufferPrivateDataSize 必须容得下一次提交的私有数据
 * RKG_VID_SUB_PRIV（3088 字节）小了写表放不下，整次提交都到不了驱动。 */
static inline bool
pan_wddm_kmod_video_backfill_size_ok(uint32_t dma_buffer_private_data_size)
{
   return dma_buffer_private_data_size >= (uint32_t)RKG_VID_SUB_PRIV_SIZE;
}

/* 一次提交的私有数据字节数：单元 3（VEPU580）、6（VEPU121）、8（IEP2）用写表
 * 之后接用户序号的那一份（16408），其余解码单元用 3088。取值同契约头。
 * 解码单元另有带用户序号的 3096 形式，由下面的核对接受；本函数仍回 3088。 */
static inline uint32_t
pan_wddm_kmod_video_sub_priv_bytes(uint32_t unit)
{
   return unit == (uint32_t)RKG_VID_SUB_UNIT_VEPU580 ||
                  unit == (uint32_t)RKG_VID_SUB_UNIT_VEPU121 ||
                  unit == (uint32_t)RKG_VID_SUB_UNIT_IEP2
             ? (uint32_t)RKG_VID_SUB_ENC_PRIV_SIZE
             : (uint32_t)RKG_VID_SUB_PRIV_SIZE;
}

/* 提交私有数据的表头与字节数核对：magic、版本、单元号与字节数相合。table 可以是
 * 3088 或 16408 字节的表，只读前 16 字节的头；不足 16 字节时不读头，按字节数
 * 不符拒绝。不符时写 *field 与 *value（都可为空）。 */
static inline bool
pan_wddm_kmod_video_sub_priv_check(const RKG_VID_SUB_PRIV *table,
                                   uint32_t bytes, const char **field,
                                   uint64_t *value)
{
   uint32_t expect;

   if (field != NULL)
      *field = "PrivateDriverDataSize";
   if (value != NULL)
      *value = bytes;
   if (table == NULL || bytes < (uint32_t)offsetof(RKG_VID_SUB_PRIV, Entry))
      return false;
   if (table->Magic != (uint32_t)RKG_VID_SUB_PRIV_MAGIC) {
      if (field != NULL)
         *field = "Magic";
      if (value != NULL)
         *value = table->Magic;
      return false;
   }
   if (table->Version != (uint16_t)RKG_VID_SUB_PRIV_VERSION) {
      if (field != NULL)
         *field = "Version";
      if (value != NULL)
         *value = table->Version;
      return false;
   }
   expect = pan_wddm_kmod_video_sub_priv_bytes(table->Unit);
   if (bytes == expect)
      return true;
   if (bytes == (uint32_t)RKG_VID_SUB_DEC_PRIV_SIZE &&
       expect == (uint32_t)RKG_VID_SUB_PRIV_SIZE &&
       RkgpuVidIsDecUnit(table->Unit) != 0u) {
      const RKG_VID_SUB_DEC_PRIV *dec_priv =
         (const RKG_VID_SUB_DEC_PRIV *)table;

      if (dec_priv->UserSeq != 0u)
         return true;
      if (field != NULL)
         *field = "UserSeq";
      if (value != NULL)
         *value = dec_priv->UserSeq;
      return false;
   }
   if (field != NULL)
      *field = "PrivateDriverDataSize";
   if (value != NULL)
      *value = bytes;
   return false;
}

/* ---- 命令缓冲句柄（纯类型，测试与前端都只带这个结构，不引 Windows 头） ---- */

struct pan_wddm_kmod_video_cmdbuf {
   uint32_t paging_queue;   /* 分页队列句柄（D3DKMT_HANDLE，0 = 无效/已拆） */
   uint32_t sync_object;    /* 分页队列的同步对象句柄，映射后 CPU 等它 */
   uint32_t allocation;     /* 命令缓冲分配句柄 */
   uint32_t size;           /* 命令缓冲的字节数，提交时填进 CommandLength */
   uint64_t gpu_va;         /* 命令缓冲的 GPU 虚拟地址，提交时填进 Commands */
   void    *cpu;            /* Lock2 拿到的 CPU 指针（清零用；单元不读它） */
};

/* ---- 32 位地址映射（"做法"） ---- */

#define PAN_WDDM_VIDEO_ADDR_MIN ((uint64_t)0x100000ull)
#define PAN_WDDM_VIDEO_ADDR_MAX ((uint64_t)0xFFE00000ull)
#define PAN_WDDM_VIDEO_PAGE_SIZE ((uint64_t)4096ull)

/* 映射结果：分配的 32 位 GPU 地址。 */
struct pan_wddm_kmod_video_map_result {
   uint64_t gpu_va;
};

/* ---- 纯判定（静态内联，单测直接传入值，不进内核） ---- */

/* 映射参数判定：size_in_pages 非 0 且 MinimumAddress + size <= MaximumAddress；
 * 对齐到页。对开发板预留区 [0x200000,0x10200000) 的三组实测值都给出通过。 */
static inline bool
pan_wddm_kmod_video_map_params_ok(uint64_t size_in_pages)
{
   uint64_t span;

   if (size_in_pages == 0)
      return false;
   span = size_in_pages * PAN_WDDM_VIDEO_PAGE_SIZE;
   return PAN_WDDM_VIDEO_ADDR_MIN + span <= PAN_WDDM_VIDEO_ADDR_MAX;
}

/* 字节数折成 4 KiB 页数，不足一页的尾数算一页。映射与解映射都用它，两边的
 * 页数因此相同。 */
static inline uint64_t
pan_wddm_kmod_video_size_to_pages(uint64_t size_in_bytes)
{
   return size_in_bytes / PAN_WDDM_VIDEO_PAGE_SIZE +
          ((size_in_bytes % PAN_WDDM_VIDEO_PAGE_SIZE) != 0 ? 1u : 0u);
}

/* 解映射参数的核对结果：OK 之外的每一项对应一个不符的字段。 */
enum pan_wddm_kmod_video_unmap_check {
   PAN_WDDM_VIDEO_UNMAP_OK = 0,
   PAN_WDDM_VIDEO_UNMAP_VA_ZERO,          /* 地址为 0 */
   PAN_WDDM_VIDEO_UNMAP_VA_UNALIGNED,     /* 地址不是 4 KiB 的倍数 */
   PAN_WDDM_VIDEO_UNMAP_SIZE_ZERO,        /* 大小为 0 */
   PAN_WDDM_VIDEO_UNMAP_SIZE_UNALIGNED,   /* 大小不是 4 KiB 的倍数 */
   PAN_WDDM_VIDEO_UNMAP_OUT_OF_RANGE,     /* 区间越出视频映射的地址范围 */
};

/* 解映射参数核对：地址非 0 且页对齐，大小非 0 且页对齐，[地址, 地址 + 大小)
 * 落在 [PAN_WDDM_VIDEO_ADDR_MIN, PAN_WDDM_VIDEO_ADDR_MAX] 里。视频映射只在这个
 * 范围里选址，范围之外的地址不是视频映射，释放它会放掉 3D 一侧的映射。 */
static inline enum pan_wddm_kmod_video_unmap_check
pan_wddm_kmod_video_unmap_params_check(uint64_t gpu_va, uint64_t size_in_bytes)
{
   if (gpu_va == 0)
      return PAN_WDDM_VIDEO_UNMAP_VA_ZERO;
   if ((gpu_va % PAN_WDDM_VIDEO_PAGE_SIZE) != 0)
      return PAN_WDDM_VIDEO_UNMAP_VA_UNALIGNED;
   if (size_in_bytes == 0)
      return PAN_WDDM_VIDEO_UNMAP_SIZE_ZERO;
   if ((size_in_bytes % PAN_WDDM_VIDEO_PAGE_SIZE) != 0)
      return PAN_WDDM_VIDEO_UNMAP_SIZE_UNALIGNED;
   if (gpu_va < PAN_WDDM_VIDEO_ADDR_MIN || gpu_va > PAN_WDDM_VIDEO_ADDR_MAX ||
       size_in_bytes > PAN_WDDM_VIDEO_ADDR_MAX - gpu_va)
      return PAN_WDDM_VIDEO_UNMAP_OUT_OF_RANGE;
   return PAN_WDDM_VIDEO_UNMAP_OK;
}

/* 核对结果对应的字段名与原因，写日志用。 */
static inline const char *
pan_wddm_kmod_video_unmap_check_name(enum pan_wddm_kmod_video_unmap_check check)
{
   switch (check) {
   case PAN_WDDM_VIDEO_UNMAP_OK:             return "ok";
   case PAN_WDDM_VIDEO_UNMAP_VA_ZERO:        return "BaseAddress zero";
   case PAN_WDDM_VIDEO_UNMAP_VA_UNALIGNED:   return "BaseAddress not page aligned";
   case PAN_WDDM_VIDEO_UNMAP_SIZE_ZERO:      return "Size zero";
   case PAN_WDDM_VIDEO_UNMAP_SIZE_UNALIGNED: return "Size not page aligned";
   case PAN_WDDM_VIDEO_UNMAP_OUT_OF_RANGE:   return "range outside video window";
   }
   return "unknown";
}

/* 一条活着的视频映射：哪个 kmod 设备、VidMm 给的起点、映射的字节数（页数 ×
 * 4 KiB）、映射的分配句柄。映射成功时登记，解映射时按 (设备,点) 查到并核对
 * 大小后才释放。钉住与解除钉住都按分配句柄，而解映射只有 GPU 地址，所以分配
 * 句柄随映射一起记在这里，解映射摘掉这一条时带出它去解除钉住。 */
struct pan_wddm_kmod_video_va_rec {
   const void *dev;
   uint64_t    va;
   uint64_t    size;
   uint32_t    alloc;
};

/* 登记表扩容用的分配函数，参数与返回值同 realloc；表的内存最后由 free 释放，
 * 所以替换的函数必须返回 free 能释放的内存。 */
typedef void *(*pan_wddm_kmod_video_va_grow_fn)(void *ptr, size_t bytes);

/* 活着的视频映射登记表。解映射按起点整块释放地址，而地址释放后 VidMm 可能
 * 立即把它分给别的映射；对同一个起点再释放一次，放掉的就是别人的映射。所以
 * 映射成功时登记，解映射只释放表里有的那一条并当场摘掉。
 *
 * 表按需增长，没有固定的项数上限：同时活着的映射数由应用决定（Vulkan 应用的
 * 帧池、每帧一份的输入图像），真正的上限是 32 位视频地址窗口与驻留，二者各有
 * 自己的拒绝路径。容量从 32按倍增长；表摘空时释放内存，容量回到 0。
 * grow 为 NULL 时用 realloc；主机单测换成会失败的函数，模拟内存不足。
 * 下面几个函数不加锁，由调用方串行化。清零的表是空表。 */
struct pan_wddm_kmod_video_va_table {
   struct pan_wddm_kmod_video_va_rec *recs;
   uint32_t count;
   uint32_t cap;
   pan_wddm_kmod_video_va_grow_fn grow;
};

/* 在登记表里找 (dev, va)：回下标，没有回 -1。 */
static inline int
pan_wddm_kmod_video_va_find(const struct pan_wddm_kmod_video_va_table *t,
                            const void *dev, uint64_t va)
{
   for (uint32_t i = 0; i < t->count; i++) {
      if (t->recs[i].dev == dev && t->recs[i].va == va)
         return (int)i;
   }
   return -1;
}

/* 登记一条映射。同一键已有时整条覆盖（大小与分配句柄都换成新值）VidMm 又
 * 给出这个起点，说明表里那一条的映射已经不在了（映射没解除就销毁了分配）。
 * 容量用尽时先扩容；扩容失败（内存不足）或容量到了 uint32_t 的上限时回 false，
 * 表不变。 */
static inline bool
pan_wddm_kmod_video_va_add(struct pan_wddm_kmod_video_va_table *t,
                           const void *dev, uint64_t va, uint64_t size,
                           uint32_t alloc)
{
   int i = pan_wddm_kmod_video_va_find(t, dev, va);

   if (i < 0) {
      if (t->count == t->cap) {
         uint32_t cap;
         void *p;

         if (t->cap > UINT32_MAX / 2u)
            return false;
         cap = t->cap ? t->cap * 2u : 32u;
         p = t->grow ? t->grow(t->recs, (size_t)cap * sizeof(*t->recs))
                     : realloc(t->recs, (size_t)cap * sizeof(*t->recs));
         if (!p)
            return false;
         t->recs = (struct pan_wddm_kmod_video_va_rec *)p;
         t->cap = cap;
      }
      i = (int)t->count++;
   }
   t->recs[i].dev = dev;
   t->recs[i].va = va;
   t->recs[i].size = size;
   t->recs[i].alloc = alloc;
   return true;
}

enum pan_wddm_kmod_video_va_take {
   PAN_WDDM_VIDEO_VA_TAKEN = 0,       /* 表里有且大小相同，已摘掉 */
   PAN_WDDM_VIDEO_VA_ABSENT,          /* 表里没有这个 (设备,点) */
   PAN_WDDM_VIDEO_VA_SIZE_MISMATCH,   /* 表里有但大小不同，表项保留 */
};

/* 摘掉一条映射。大小不同时不摘：调用方手里的地址可能已经过期，而同一个起点
 * 现在属于另一条视频映射。*out_recorded 带出表里记的大小（没有时为 0）
 * out_alloc 不为 NULL 时，摘掉的那一条的分配句柄写进 *out_alloc（没有摘掉时
 * 写 0）。摘空时释放表的内存。 */
static inline enum pan_wddm_kmod_video_va_take
pan_wddm_kmod_video_va_take(struct pan_wddm_kmod_video_va_table *t,
                            const void *dev, uint64_t va, uint64_t size,
                            uint64_t *out_recorded, uint32_t *out_alloc)
{
   int i = pan_wddm_kmod_video_va_find(t, dev, va);

   *out_recorded = 0;
   if (out_alloc != NULL)
      *out_alloc = 0;
   if (i < 0)
      return PAN_WDDM_VIDEO_VA_ABSENT;
   *out_recorded = t->recs[i].size;
   if (t->recs[i].size != size)
      return PAN_WDDM_VIDEO_VA_SIZE_MISMATCH;
   if (out_alloc != NULL)
      *out_alloc = t->recs[i].alloc;
   t->recs[i] = t->recs[--t->count];
   if (t->count == 0) {
      free(t->recs);
      t->recs = NULL;
      t->cap = 0;
   }
   return PAN_WDDM_VIDEO_VA_TAKEN;
}

/* 摘掉一个设备的全部登记（kmod 设备销毁时）。只删簿记，不解除钉住、不释放地址：
 * 钉住计数记在设备的驻留管理里，随设备一起释放；映射的分配随设备销毁（运行时
 * 回调传输下由运行时销毁），地址由系统随分配收回。留着这些表项，之后分到同一个
 * 设备指针的新设备会在同一起点上误摘它们、按旧句柄解除钉住，表也摘不空。回摘掉的
 * 条数；摘空时释放表的内存。 */
static inline uint32_t
pan_wddm_kmod_video_va_drop_dev(struct pan_wddm_kmod_video_va_table *t,
                                const void *dev)
{
   uint32_t dropped = 0;
   uint32_t i = 0;

   while (i < t->count) {
      if (t->recs[i].dev == dev) {
         t->recs[i] = t->recs[--t->count];
         dropped++;
      } else {
         i++;
      }
   }
   if (t->count == 0 && t->recs != NULL) {
      free(t->recs);
      t->recs = NULL;
      t->cap = 0;
   }
   return dropped;
}

/* 提交之后的 GPU 信号失败，是否留下一个等不到的在途作业。
 * 提交已经成功，作业会在视频单元上运行；信号没有排进去，这个作业就没有
 * 栅栏值可等，调用方无从知道它何时不再访问映射的地址。设备移除（-ENODEV）
 * 除外：视频单元不再运行。signal_ret 是 pan_wddm_fence_signal_from_gpu 的
 * 返回值。 */
static inline bool
pan_wddm_kmod_video_signal_fail_strands_job(int signal_ret)
{
   return signal_ret != 0 && signal_ret != -ENODEV;
}

/* 有等不到的在途作业的 kmod 设备的集合。设备进了集合之后，它的视频映射在
 * 解映射时不再释放地址：地址留到分配销毁时由系统收回，在途作业访问到的
 * 仍是原来的映射。设备活着时集合只增不减：没有哪个栅栏值能证明那个作业已经
 * 完成。设备销毁时把它摘掉（pan_wddm_kmod_video_stranded_drop）它的分配随
 * 设备销毁，集合再也保护不到什么；留着的话，之后分到同一个设备指针的新设备会被
 * 当成有在途作业，解映射一律不释放地址。放不下时置 overflow，此后对任何设备都回
 * "在集合里"，摘设备不清 overflow。
 * 下面三个函数不加锁，由调用方串行化。清零的集合是空集。 */
#define PAN_WDDM_VIDEO_STRANDED_MAX 8u

struct pan_wddm_kmod_video_stranded_set {
   const void *dev[PAN_WDDM_VIDEO_STRANDED_MAX];
   uint32_t    count;
   bool        overflow;
};

static inline bool
pan_wddm_kmod_video_stranded_has(const struct pan_wddm_kmod_video_stranded_set *s,
                                 const void *dev)
{
   if (s->overflow)
      return true;
   for (uint32_t i = 0; i < s->count; i++) {
      if (s->dev[i] == dev)
         return true;
   }
   return false;
}

/* 把设备放进集合。已经在集合里时不变。回 true 表示这一次新放进去（或这一次
 * 才溢出），调用方据此只写一行日志。 */
static inline bool
pan_wddm_kmod_video_stranded_add(struct pan_wddm_kmod_video_stranded_set *s,
                                 const void *dev)
{
   if (pan_wddm_kmod_video_stranded_has(s, dev))
      return false;
   if (s->count == PAN_WDDM_VIDEO_STRANDED_MAX) {
      s->overflow = true;
      return true;
   }
   s->dev[s->count++] = dev;
   return true;
}

/* 把设备从集合里摘掉（设备销毁时）。不在集合里时不变。回 true 表示摘掉了。 */
static inline bool
pan_wddm_kmod_video_stranded_drop(struct pan_wddm_kmod_video_stranded_set *s,
                                  const void *dev)
{
   for (uint32_t i = 0; i < s->count; i++) {
      if (s->dev[i] == dev) {
         s->dev[i] = s->dev[--s->count];
         return true;
      }
   }
   return false;
}

/* 视频栅栏信号值单调递增：返回 next = current + 1。 */
static inline uint64_t
pan_wddm_kmod_video_signal_value_next(uint64_t current)
{
   return current + 1;
}

/* ---- 经传输表的入口（实现见 pan_wddm_kmod_video.c） ---- */

/* 在 node_ordinal 号节点上建 unit 号单元的视频上下文：私有数据 RKG_VID_CTX_PRIV
 * 单元号填 unit，经传输表，不经 panfrost 的组。节点序与单元号由调用方按节点
 * 映射给出（pan_wddm_kmod_video_ctx_args_ok 只核范围）。成功把上下文句柄写
 * *out_hcontext 并回 0；失败回负 errno（-EINVAL 参数核对不过、-1 其它），失败写
 * 对象、字段（节点序、单元号）与 NT 码。 */
int
pan_wddm_kmod_video_create_context_node(struct pan_kmod_dev *dev,
                                        uint32_t node_ordinal, uint32_t unit,
                                        uint64_t *out_hcontext);

/* 拆视频上下文（经传输表）。hcontext 为 0 时什么都不做；失败尽力清理并写一行。
 * 拆之前写一行本上下文提交前的分页等待汇总（GPU 等待、退回 CPU 等待、CPU 等待超时
 * 与取点失败各几次）。 */
void
pan_wddm_kmod_video_destroy_context(struct pan_kmod_dev *dev, uint64_t hcontext);

/* 建一块 64 KiB 命令缓冲：建分页队列 → 建分配 → 映射 GPU 虚拟地址 → Lock2 并
 * 清零 → 登记分页队列。成功填 *out（含字节数 size）回 0；失败回 -1、写原因并
 * 就地把已做的步骤回退（Unlock2、销毁分配、拆分页队列，摘掉登记），*out 保持
 * 清零。登记是把分页队列的同步对象与已完成值映射记进本模块的分页队列表：经它做的
 * 视频映射的分页点按这一项记，不当场 CPU 等。命令缓冲自身映射的分页点同样记下，
 * 由此后本设备的视频提交等，不当场等。分页队列表满、没有登记时，这个点在这里
 * CPU 等，上限 PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS，超时或失败时建命令缓冲失败；
 * 分页队列没有同步对象而映射有分页点时同样失败。 */
int
pan_wddm_kmod_video_cmdbuf_create(struct pan_kmod_dev *dev,
                                  struct pan_wddm_kmod_video_cmdbuf *out);

/* 拆命令缓冲：Unlock2 → 拆分配 → 拆分页队列。best-effort，失败各写一行。
 * 拆分页队列之前删掉待等分页点里这个分页队列的记录；这是本设备最后一个命令缓冲时，
 * 本设备的记录全部删掉（不再有视频上下文提交）。 */
void
pan_wddm_kmod_video_cmdbuf_destroy(struct pan_kmod_dev *dev,
                                   struct pan_wddm_kmod_video_cmdbuf *cmdbuf);

/* 建视频监视栅栏（初值 0，pan_wddm_fence_create）。成功填 *out 回 0，失败回负值。 */
int
pan_wddm_kmod_video_fence_create(struct pan_kmod_dev *dev,
                                 struct pan_wddm_fence *out);

/* 拆视频监视栅栏（pan_wddm_fence_destroy，尽力清理）。失败写一行。 */
void
pan_wddm_kmod_video_fence_destroy(struct pan_kmod_dev *dev,
                                  const struct pan_wddm_fence *fence);

/* ---- 32 位映射、提交与 CPU 等栅栏 ---- */

/* kmod 设备销毁时调（wddm_dev_destroy，在设备内存释放之前）在登记表的锁下摘掉
 * 本设备全部的映射登记与"有等不到的在途作业"记号，只删簿记（理由见
 * pan_wddm_kmod_video_va_drop_dev 与 pan_wddm_kmod_video_stranded_set）。还有登记
 * 时写一行（设备、条数、首条的起点与分配句柄）应用没有释放视频用的内存就销毁了
 * 设备。回摘掉的登记条数。 */
uint32_t
pan_wddm_kmod_video_dev_destroyed(struct pan_kmod_dev *dev);

/* kmod 设备销毁时调（wddm_dev_destroy，紧接 pan_wddm_kmod_video_dev_destroyed）在
 * 分页登记的锁下摘掉本设备在分页队列表、待等表与上下文计数表里的全部项，只删
 * 簿记。应用没拆视频命令缓冲与视频上下文就销毁设备时，留着的项指向已释放的设备
 * 与已解除映射的已完成值：别的设备删已完成记录时会读到这些地址，按上下文句柄
 * 取解码结果时会取到已释放的设备。还有项时写一行（设备、分页队列与上下文的
 * 个数）。 */
void
pan_wddm_kmod_video_dev_paging_destroyed(struct pan_kmod_dev *dev);

/* 给分配句柄映射到 [MinimumAddress, MaximumAddress) 的 32 位地址：经已有的分页
 * 队列调 MapGpuVirtualAddress。成功填 *out 回 0；失败回 -1、写对象字段与 NT 码。
 * allocation_handle 是已建好的分配句柄；size_in_bytes 按 4 KiB 向上取整成页数。
 * paging_queue / sync_object 由调用方给（通常用 cmdbuf 的分页队列）。
 * 映射回的分页栅栏值与受管导入分配再驻留回的分页点都不在这里等，而是记进本
 * 设备的待等分页点（pan_wddm_kmod_video_paging.h，待等表满时记为溢出点），由此后
 * 本设备的视频提交在视频上下文上 GPU 等。溢出槽也记不下时本设备记上设备丢失，
 * 映射失败。映射有分页点而 sync_object 为 0 时映射失败。sync_object 不是本设备
 * 登记的命令缓冲分页队列（分页队列表满时建的命令缓冲没有登记，读不到它的已完成
 * 值）时，在这里 CPU 等分页点，上限 PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS，超时或
 * 失败按映射失败处理。
 * 本入口不调 MakeResident，只接受已经驻留的分配：视频映射的分配都是
 * panfrost 的 BO（建 BO 与导入时都立即做 3D 映射，pan_wddm_kmod.c 的
 * wddm_vm_bind 在第一次映射时驻留）带 PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY 的
 * BO（D3D12 运行时的堆）由运行时驻留，应用按 D3D12 的规则在提交引用它的命令
 * 之前保持它驻留。驻留可能还排在进程 VM 的分页队列里没有
 * 执行：持有 VM 的一方经 pan_wddm_kmod_video_note_paging 把 VM 的分页点交给
 * 视频提交去等，本入口不假定驻留已经完成。不再驻留的原因：驻留按引用计数，每次 MakeResident
 * 加一、每次 Evict 减一
 * [网页: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dukmdt/ns-d3dukmdt-d3dddi_makeresident]
 * [网页: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmthk/ns-d3dkmthk-_d3dkmt_evict]；
 * 3D 一侧（kmod 或运行时）的那一次已使分配留在驻留名单里，让出再收回时系统按
 * 名单自动换入，不需要再驻留
 * [网页: https://learn.microsoft.com/en-us/windows-hardware/drivers/display/offer-and-reclaim-changes]。
 * 视频映射再驻留一次只会让计数多一，解映射又没有对应的 Evict；对运行时的堆，
 * 多出的一份还会使应用的逐出失效。
 * 映射是 VidMm 在范围内自选起点的独立块，不在 3D 一侧的预留区里。成功时把
 * (设备,点, 字节数, 分配句柄) 记进本模块的登记表（表按需增长，没有项数
 * 上限）映射之后的任一步失败时，本函数先解除钉住、释放刚得到的地址再回 -1，
 * *out 的 gpu_va 为 0。 */
int
pan_wddm_kmod_video_map(struct pan_kmod_dev *dev, uint32_t allocation_handle,
                        uint64_t size_in_bytes, uint32_t paging_queue,
                        uint32_t sync_object,
                        struct pan_wddm_kmod_video_map_result *out);

/* 解映射：经传输表的 free_gpu_virtual_address 按映射起点把整块地址放掉。
 * VidMm 的 Free 只接受块的起点并整块释放；视频映射是独立块，所以用 Free。
 * NoAccess 重新映射只在预留区里被接受，对独立块回失败，不能用在这里。
 * 调用前提：视频单元不再访问这段地址，即调用方已 CPU 等到用过它的最后一个
 * 作业；地址释放后可能立即被 VidMm 分给别的映射。
 * gpu_va 为 0 表示没有映射，什么都不做。其余情况只释放登记表里有的映射：
 * 参数核对不过、(设备,点) 没有登记（没映射过或已经解映射）、大小与映射时
 * 不同，都不调内核，各写一行原因。size_in_bytes 给映射时的字节数。
 * paging_queue 不使用（Free 不经分页队列），保留是为了不改调用方。
 * 设备上有等不到的在途作业时（pan_wddm_kmod_video_submit 的说明）同样不调
 * 内核：摘掉登记、保留地址，写一行原因。 */
void
pan_wddm_kmod_video_unmap(struct pan_kmod_dev *dev, uint64_t gpu_va,
                          uint64_t size_in_bytes, uint32_t paging_queue);

/* 换掉进程级视频映射登记表的扩容函数，回原来的函数；NULL 恢复 realloc。只供
 * 主机单测模拟内存不足，驱动不调用。 */
pan_wddm_kmod_video_va_grow_fn
pan_wddm_kmod_video_set_va_grow(pan_wddm_kmod_video_va_grow_fn grow);

/* 在视频上下文上提交一帧：D3DKMTSubmitCommand 的 Commands 填 cmd_buf_va、
 * CommandLength 填 cmd_buf_len（命令缓冲句柄的 size），私有数据 RKG_VID_SUB_PRIV；提交之后在视频上下文上
 * GPU 信号视频栅栏到下一个值。成功回 0 并把本次栅栏值写 *out_fence_value；
 * 失败回负值。
 * 提交之前先等本设备尚未完成的分页点（pan_wddm_kmod_video_paging.h）在 hcontext
 * 上 GPU 等；排不上时 CPU 等，上限 PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS。分页点没有
 * 确认完成（CPU 等待超时或失败）时不调 SubmitCommand，回负值（超时为
 * -ETIMEDOUT），记录留到下一次提交再等；等待中发现设备丢失，或本设备有无从确认
 * 完成的点（记录的栅栏不可读、栅栏无效、待等表与溢出槽都记不下，见
 * pan_wddm_kmod_video_paging.h 文件头）时回 -ENODEV，调用方按设备丢失上报；两种
 * 情况 *out_nt 都为 0、*out_fence_value 不变，各写一行原因。D3D11、D3D9 与 D3D12 的视频提交都经本入口，
 * 因此都在这里等。等待次数按上下文计数，拆上下文时写一行汇总。
 * 提交成功而信号失败时回信号的返回值，*out_fence_value 不变。此时作业已在
 * 视频单元上排队，却没有栅栏值可等；除设备移除外，本函数把设备记成"有等
 * 不到的在途作业"，此后这个设备的视频映射在解映射时不释放地址
 * （pan_wddm_kmod_video_stranded_set）。
 * sub_priv / sub_priv_size 是调用方填好的写表（通常 sizeof(RKG_VID_SUB_PRIV)）
 * hcontext 是建好的视频上下文句柄；fence 是建好的视频监视栅栏。
 * out_nt（可为 NULL）带出提交调用返回的 NT 码：调用方据此区分设备类失败
 * （STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE 0xC01E0200、STATUS_DEVICE_REMOVED
 * 0xC00002B6）与其它失败——返回值本身只分成功/失败，不重复 NT 码的分类。 */
int
pan_wddm_kmod_video_submit(struct pan_kmod_dev *dev, uint64_t hcontext,
                           uint64_t cmd_buf_va, uint32_t cmd_buf_len,
                           const void *sub_priv, uint32_t sub_priv_size,
                           const struct pan_wddm_fence *fence,
                           uint64_t current_fence_value,
                           uint64_t *out_fence_value, int32_t *out_nt);

/* CPU 等视频栅栏到 *point。成功回 0；超时回 -ETIMEDOUT；设备移除回 -ENODEV。 */
int
pan_wddm_kmod_video_wait_fence(struct pan_kmod_dev *dev,
                               const struct pan_wddm_fence *fence,
                               uint64_t point, uint64_t abs_timeout_ns);

/* ---- 编码作业的结果读回（0xE0A） ---- */

/* 本层向 0xE0A 要的出参字节数：版本 3 的结构 96 字节（八个分块计数）。内核按出参
 * 容量写：容量不小于 96 时写版本 3，否则写版本 2 的前 64 字节。 */
static inline uint32_t
pan_wddm_kmod_video_enc_result_out_size(void)
{
   return (uint32_t)sizeof(rkgpu_video_enc_result);
}

/* 出参核对的纯判定：长度、版本与用户序号。两种版面都收：版本 3 的 96 字节（含八个
 * 分块计数）与版本 2 的 64 字节（旧内核按最小出参写）。不符时写 *field 与 *value
 * （都可为空）。单测直接传入值。 */
static inline bool
pan_wddm_kmod_video_enc_result_check(const rkgpu_video_enc_result *result,
                                     uint64_t seq, const char **field,
                                     uint64_t *value)
{
   if (field != NULL)
      *field = "Size";
   if (value != NULL)
      *value = result != NULL ? result->Size : 0u;
   if (result == NULL ||
       (result->Size != (uint32_t)sizeof(*result) &&
        result->Size != (uint32_t)RKGPU_VIDEO_ENC_RESULT_V2_SIZE))
      return false;
   if (!((result->Size == (uint32_t)sizeof(*result) &&
          result->Version == (uint32_t)RKGPU_VIDEO_ENC_RESULT_VERSION) ||
         (result->Size == (uint32_t)RKGPU_VIDEO_ENC_RESULT_V2_SIZE &&
          result->Version == 2u))) {
      if (field != NULL)
         *field = "Version";
      if (value != NULL)
         *value = result->Version;
      return false;
   }
   if (result->UserSeq != seq) {
      if (field != NULL)
         *field = "UserSeq";
      if (value != NULL)
         *value = result->UserSeq;
      return false;
   }
   return true;
}

/* 经传输表的 Escape 0xE0A 取回 hcontext 上用户序号为 seq 的一项结果。出参按版本 3
 * 96 字节要（pan_wddm_kmod_video_enc_result_out_size），内核按容量写版本 3 或版本
 * 2 的 64 字节；本层把内核给出的 Version 原样交给调用方（版本 2 时八个分块计数为
 * 0）。出参的长度、版本与用户序号不符时回失败并写字段与取值。成功回 0 并写 *out；
 * 内核拒绝或设备移除回 -1，*out_nt 带出 NT 码（可为 NULL）。 */
int
pan_wddm_kmod_video_enc_result(struct pan_kmod_dev *dev, uint64_t hcontext,
                               uint64_t seq, rkgpu_video_enc_result *out,
                               int32_t *out_nt);

/* ---- IEP2 作业的结果读回（0xE0C） ----
 *
 * IEP2 上下文提交私有数据取 RKG_VID_SUB_ENC_PRIV（与编码单元同一份，含 8 字节
 * UserSeq）且用户序号非 0 时，内核在每个作业结束（DPC）读回检测寄存器，把一块
 * 264 字节的寄存器原值放进该上下文的 16 项结果环（契约头）。本层按
 * （上下文，用户序号）取回一项，判定与 0xE0A 相同：出参的长度、版本与用户序号不
 * 符时拒绝并写字段与取值。 */

/* 出参核对的纯判定：长度、版本与用户序号。不符时写 *field 与 *value（都可为空）。
 * 单测直接传入值。 */
static inline bool
pan_wddm_kmod_video_iep_result_check(const rkgpu_video_iep_result *result,
                                     uint64_t seq, const char **field,
                                     uint64_t *value)
{
   if (field != NULL)
      *field = "Size";
   if (value != NULL)
      *value = result != NULL ? result->Size : 0u;
   if (result == NULL || result->Size != (uint32_t)sizeof(*result))
      return false;
   if (result->Version != (uint32_t)RKGPU_VIDEO_IEP_RESULT_VERSION) {
      if (field != NULL)
         *field = "Version";
      if (value != NULL)
         *value = result->Version;
      return false;
   }
   if (result->UserSeq != seq) {
      if (field != NULL)
         *field = "UserSeq";
      if (value != NULL)
         *value = result->UserSeq;
      return false;
   }
   return true;
}

/* 经传输表的 Escape 0xE0C 取回 hcontext 上用户序号为 seq 的一项 IEP2 结果。入参
 * 复用 0xE0A 的 rkgpu_esc_video_enc_result_in（用户序号与保留字），出参 264 字节的
 * rkgpu_video_iep_result。hcontext 必须是 IEP2 上下文的，不是 3D 设备的。
 * ReadOk 为 0 时出参里的 Status 与三个数组都是 0，调用方不得据此做反馈。
 * 成功回 0 并写 *out；出参的长度、版本或用户序号不符、内核拒绝或设备移除时回 -1，
 * *out_nt 带出 NT 码（可为 NULL）。 */
int
pan_wddm_kmod_video_iep_result(struct pan_kmod_dev *dev, uint64_t hcontext,
                               uint64_t seq, rkgpu_video_iep_result *out,
                               int32_t *out_nt);

/* ---- VDPU121 作业计数快照（0x VIDEO_STATE 的旧格式段） ----
 *
 * VDPU121 作业报错或超时后，内核先上报该作业的完成栅栏，再在后台工作项里做单元复位；
 * 复位进行期间到达的新提交被内核登记为"不执行的延迟完成"（不计 LegOk、不计 LegStart，
 * 复位结束后补报完成栅栏）。旧格式前端在同步等完栅栏后对比前后的快照，识别"落在复位
 * 窗口内未执行"的提交并在复位完成后补提一次。 */
struct pan_wddm_kmod_video_v121_counts {
   uint32_t ok;       /* LegOk：通过核对并入队执行的提交数 */
   uint32_t start;    /* LegStart：启动写寄存器的作业数 */
   uint32_t fail;     /* LegFail：硬件报错或硬件超时的作业数 */
   uint32_t timeout;  /* LegTimeout：软件超时的作业数 */
   uint32_t fault;    /* LegFault：IOMMU 页错误的作业数 */
   uint32_t reject;   /* LegReject：写表核对拒绝的提交数 */
   uint32_t last;     /* LegLast：最近一次判定的 0x4DC 原值 */
};

/* 由一次 0x 出参提取 VDPU121 段的七项读数。版本或回填字节数不到版本 5、或本次
 * 启动没有 VDPU121 节点（LegNode 为 0）时回 false，*out 清零。单测直接传入值。 */
static inline bool
pan_wddm_kmod_video_v121_counts_from_state(
   const rkgpu_video_state *vs, uint32_t args_size,
   struct pan_wddm_kmod_video_v121_counts *out)
{
   if (out != NULL)
      *out = (struct pan_wddm_kmod_video_v121_counts){ 0 };
   if (vs == NULL || out == NULL)
      return false;
   if (args_size < (uint32_t)RKGPU_VIDEO_STATE_SIZE_V5 ||
       vs->Version < (uint32_t)RKGPU_VIDEO_STATE_VERSION_5 ||
       vs->Size < (uint32_t)RKGPU_VIDEO_STATE_SIZE_V5 || vs->LegNode == 0u)
      return false;
   out->ok = vs->LegOk;
   out->start = vs->LegStart;
   out->fail = vs->LegFail;
   out->timeout = vs->LegTimeout;
   out->fault = vs->LegFault;
   out->reject = vs->LegReject;
   out->last = vs->LegLast;
   return true;
}

/* 经传输表的 Escape 0x 取一次 VDPU121 作业计数快照。成功回 0 并写 *out；
 * 设备为空、通道失败或版本不到版本 5 时回负值，*out 清零。 */
int
pan_wddm_kmod_video_v121_counts_read(
   struct pan_kmod_dev *dev, struct pan_wddm_kmod_video_v121_counts *out);

/* ---- 解码作业的结果读回（0xE0B） ----
 *
 * 解码上下文的提交私有数据为 3096 字节（RKG_VID_SUB_DEC_PRIV）且用户序号非 0 时，
 * 内核在判定之后把这一项的判定与硬件读数写进该上下文的 16 项结果环（契约头第
 * 21.2 节）。本层按用户序号取回一项，判定与 0xE0A 相同：出参的长度、版本与用户
 * 序号不符时拒绝并写字段与取值。 */

/* 出参核对的纯判定：长度、版本与用户序号。不符时写 *field 与 *value（都可为空）。
 * Found 为 0 是内核的正常回答（环里没有这一项），不算不符。单测直接传入值。 */
static inline bool
pan_wddm_kmod_video_dec_result_check(const rkgpu_video_dec_result *result,
                                     uint64_t seq, const char **field,
                                     uint64_t *value)
{
   if (field != NULL)
      *field = "Size";
   if (value != NULL)
      *value = result != NULL ? result->Size : 0u;
   if (result == NULL || result->Size != (uint32_t)sizeof(*result))
      return false;
   if (result->Version != (uint32_t)RKGPU_VIDEO_DEC_RESULT_VERSION) {
      if (field != NULL)
         *field = "Version";
      if (value != NULL)
         *value = result->Version;
      return false;
   }
   if (result->UserSeq != seq) {
      if (field != NULL)
         *field = "UserSeq";
      if (value != NULL)
         *value = result->UserSeq;
      return false;
   }
   return true;
}

/* 经传输表的 Escape 0xE0B 取回 dev 上下文 hcontext 中用户序号为 seq 的一项解码
 * 结果，与编码、IEP2 的读回入口一样由调用方给出 kmod 设备。只接受解码单元建出的
 * 上下文（内核按设备与上下文核对，不符时按信封拒绝）。
 * 成功回 0 并写 *out（Found 为 0 也回 0）dev、out 为空或 hcontext、seq 为 0 时
 * 写一行原因回 -1；内核拒绝或设备移除回 -1，*out_nt 带出 NT 码（可为 NULL，其余
 * 情况为 0）。
 * 出参的长度、版本或用户序号不符（内核驱动与用户态驱动的结果布局不同，例如两者不
 * 是同一个驱动包里的）时回 PAN_WDDM_KMOD_VIDEO_DEC_RESULT_LAYOUT：*out 写内核实际
 * 写回的字节（不足 sizeof(*out) 的部分为 0），调用者用
 * pan_wddm_kmod_video_dec_result_check 取不符的字段与取值；*out_nt 为 0。 */
#define PAN_WDDM_KMOD_VIDEO_DEC_RESULT_LAYOUT (-2)
int
pan_wddm_kmod_video_dec_result_dev(struct pan_kmod_dev *dev, uint64_t hcontext,
                                   uint64_t seq, rkgpu_video_dec_result *out,
                                   int32_t *out_nt);

/* 同上，不给设备：按上下文句柄找建它的 kmod 设备（登记表在上下文建与拆、设备
 * 销毁时维护）。回调传输的上下文句柄只在一台设备内唯一：同一进程两台设备的视频
 * 上下文同号时无法判定设备，按"没有这样的上下文"拒绝并写原因，不发 Escape。
 * 没有这样的上下文时回 -1，*out_nt 不改。持有 kmod 设备的调用方用
 * pan_wddm_kmod_video_dec_result_dev。 */
int
pan_wddm_kmod_video_dec_result(uint64_t hcontext, uint64_t seq,
                               rkgpu_video_dec_result *out, int32_t *out_nt);

#ifdef __cplusplus
}
#endif

#endif /* PAN_WDDM */
