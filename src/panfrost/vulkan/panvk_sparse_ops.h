/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-SPARS

/*
 * 稀疏绑定的换算：一个绑定在稀疏对象的段里落到哪几段地址、各映到内存的哪个偏移。
 *
 * 稀疏驻留图像采用 64 KiB 交错布局（DRM_FORMAT_MOD_ARM_INTERLEAVED_64K）：每级按
 * 64 KiB 的块排成块网格，一块是地址连续的 64 KiB，块的像素宽高等于 Vulkan 标准块
 * 形状。一个图像块因此正好是一段：偏移 = 层号 x 层距 + 该级起点 + z x 切片距 +
 * 块行号 x 块行距 + 块列号 x 65536，长度 65536。规则与上游 PanVK
 * panvk_async_bind.c 的 image_to_mem_bind 相同；csf/panvk_vX_bind_queue.c 的
 * 非 Windows 路径用同一公式。
 *
 * 文件末尾另有三个判定（建立时映不映射、稀疏上下文建立失败的归类、稀疏能力
 * 报不报）与绑定队列一次提交的排程（经回调表调用，主机单测给假回调），同样不
 * 依赖设备对象。
 *
 * 本文件只做换算与判定，只依赖标准头，主机单测直接包含。页表更新按 128 项分块的逻辑在
 * kmod；取 Vulkan 对象、写日志与提交页表更新在 panvk_sparse.c。
 */

#ifndef PANVK_SPARSE_OPS_H
#define PANVK_SPARSE_OPS_H

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 页表更新的目的地址必须按页对齐。Windows 的 GPU 页大小固定为 4 KiB
 * （pan_wddm_kmod.c 的 pan_kmod_vm_init 传 PAN_PGSIZE_4K | PAN_PGSIZE_2M，
 * 取其中较小的一档）。 */
#define PANVK_SPARSE_OPS_ALIGN 4096

/*
 * 一段待映射的地址区间，相对稀疏对象段的起点。
 * size 非 0 且 alloc_size 非 0 时，这一段按 alloc_size 重复映射到同一块内存：
 * 内存里只有 alloc_size 字节，段里每 alloc_size 字节都映到它。
 */
struct panvk_sparse_seg {
   uint64_t offset;
   uint64_t size;
   uint64_t mem_offset;
   uint64_t alloc_size;
   /* 为真时这一段映到黑洞（内存为空）；mem_offset 这时是黑洞内的偏移 */
   bool null;
};

/* 64 KiB 交错布局一块的字节数，也是标准块形状一块的字节数。 */
#define PANVK_SPARSE_OPS_TILE_BYTES 65536

/* 稀疏驻留图像某一级在对象段里的布局（64 KiB 交错）。二维、单平面。 */
struct panvk_sparse_img_layout {
   uint32_t tile_w;        /* 一块的宽，纹素 */
   uint32_t tile_h;        /* 一块的高，纹素 */
   uint32_t tiles_x;       /* 该级块网格的列数 */
   uint32_t tiles_y;       /* 该级块网格的行数 */
   uint32_t tiles_z;       /* 该级的切片数（二维为 1） */
   uint64_t level_offset;  /* 该级起点，相对层起点 */
   uint64_t row_stride;    /* 块行距，字节 */
   uint64_t surface_stride; /* 切片距，字节（二维时不用） */
   uint64_t array_stride;  /* 层距，字节 */
};

/* 一个稀疏图像块。x、y、z 是块左上角的纹素坐标，应是块宽高的整数倍。 */
struct panvk_sparse_img_block {
   uint32_t layer;
   uint32_t x;
   uint32_t y;
   uint32_t z;
   uint64_t mem_offset; /* 这一块映射到的内存起始偏移 */
};

static inline uint32_t
panvk_sparse_ops_div_round_up(uint32_t value, uint32_t divisor)
{
   return (value + divisor - 1) / divisor;
}

/*
 * 把一个图像块换算成一段（偏移见文件头的公式），写入 *out，alloc_size 为 0、null
 * 为假。
 *
 * 块的起点不是块宽高的整数倍，或块坐标越过该级块网格时返回 false，*field 写字段名
 * （"x"、"y"、"z"），*value 写该字段的取值（纹素），调用方据此写原因。
 */
static inline bool
panvk_sparse_ops_image_block(const struct panvk_sparse_img_layout *layout,
                             const struct panvk_sparse_img_block *block,
                             struct panvk_sparse_seg *out, const char **field,
                             uint64_t *value)
{
   if (block->x % layout->tile_w != 0 ||
       block->x / layout->tile_w >= layout->tiles_x) {
      *field = "x";
      *value = block->x;
      return false;
   }

   if (block->y % layout->tile_h != 0 ||
       block->y / layout->tile_h >= layout->tiles_y) {
      *field = "y";
      *value = block->y;
      return false;
   }

   if (block->z >= layout->tiles_z) {
      *field = "z";
      *value = block->z;
      return false;
   }

   *out = (struct panvk_sparse_seg){
      .offset = (uint64_t)block->layer * layout->array_stride +
                layout->level_offset +
                (uint64_t)block->z * layout->surface_stride +
                (uint64_t)(block->y / layout->tile_h) * layout->row_stride +
                (uint64_t)(block->x / layout->tile_w) *
                   PANVK_SPARSE_OPS_TILE_BYTES,
      .size = PANVK_SPARSE_OPS_TILE_BYTES,
      .mem_offset = block->mem_offset,
      .alloc_size = 0,
      .null = false,
   };

   return true;
}

/*
 * 把一段长度 size、起点 offset 的空绑定（内存为空）拆成落到黑洞的段。
 *
 * 黑洞是一个大小固定的分配，同一块内存可以重复映射，因此：
 *   - 段长不超过黑洞时一段，分配范围长度 0（与段长相同）；
 *   - 超过黑洞且是黑洞的整数倍时一段、按黑洞大小重复映射；
 *   - 其余拆成整数倍部分与余下部分两段。
 * 最多两段。size 为 0 时不产生段。黑洞大小为 0 时没有可重复的单位，按一段整映
 * 处理；调用方传入的黑洞大小取自页大小位图，实际不会为 0。
 */
static inline void
panvk_sparse_ops_null(uint64_t offset, uint64_t size, uint64_t blackhole_size,
                      struct panvk_sparse_seg out[2], uint32_t *count)
{
   if (size == 0) {
      *count = 0;
      return;
   }

   if (size <= blackhole_size || blackhole_size == 0) {
      out[0] = (struct panvk_sparse_seg){
         .offset = offset,
         .size = size,
         .mem_offset = 0,
         .alloc_size = 0,
         .null = true,
      };
      *count = 1;
      return;
   }

   const uint64_t whole = size / blackhole_size * blackhole_size;

   out[0] = (struct panvk_sparse_seg){
      .offset = offset,
      .size = whole,
      .mem_offset = 0,
      .alloc_size = blackhole_size,
      .null = true,
   };
   *count = 1;

   if (size != whole) {
      out[1] = (struct panvk_sparse_seg){
         .offset = offset + whole,
         .size = size - whole,
         .mem_offset = 0,
         .alloc_size = 0,
         .null = true,
      };
      *count = 2;
   }
}

/*
 * 核对一段能否提交给页表更新。通过返回 true；不通过返回 false，*field 写不通过的
 * 字段名，*value 写该字段的取值，调用方据此写原因。
 *
 * offset、size 与（非空的段的）mem_offset 是 4 KiB 的整数倍；size 不为 0；
 * offset + size 不溢出、不越过段长；alloc_size 非 0 时整除 size。
 * 溢出的 end 以 UINT64_MAX 作为取值交出。
 */
static inline bool
panvk_sparse_ops_check(const struct panvk_sparse_seg *seg,
                       uint64_t segment_size, const char **field,
                       uint64_t *value)
{
   if (seg->offset % PANVK_SPARSE_OPS_ALIGN != 0) {
      *field = "offset";
      *value = seg->offset;
      return false;
   }

   if (seg->size == 0) {
      *field = "size";
      *value = 0;
      return false;
   }

   if (seg->size % PANVK_SPARSE_OPS_ALIGN != 0) {
      *field = "size";
      *value = seg->size;
      return false;
   }

   if (!seg->null && seg->mem_offset % PANVK_SPARSE_OPS_ALIGN != 0) {
      *field = "mem_offset";
      *value = seg->mem_offset;
      return false;
   }

   const uint64_t end = seg->offset + seg->size;

   if (end < seg->offset) {
      *field = "end";
      *value = UINT64_MAX;
      return false;
   }

   if (end > segment_size) {
      *field = "end";
      *value = end;
      return false;
   }

   if (seg->alloc_size != 0 && seg->size % seg->alloc_size != 0) {
      *field = "alloc_size";
      *value = seg->alloc_size;
      return false;
   }

   return true;
}

/*
 * 一个稀疏图像区域：层号、区域起点（纹素）、尺寸与内存起始偏移。区域被切成块，
 * mip 边缘不足一块的区域也按整块映射（一块对应内存里的一个完整块，与上游
 * 相同）。
 */
struct panvk_sparse_img_region {
   uint32_t layer;
   uint32_t x;
   uint32_t y;
   uint32_t z;
   uint32_t width;
   uint32_t height;
   uint32_t depth;
   uint64_t mem_offset;
};

/*
 * 把一个图像区域按块形状切成块，按 z、y、x 的次序写入 out[0..*count-1]。
 * block_w、block_h、block_d 是块形状（纹素，都不为 0），block_bytes 是一块的
 * 字节数；块的内存偏移按 block_bytes 依次递增。
 *
 * 返回 false 表示 cap 不够，此时 out 不写，*count 是需要的块数。
 */
static inline bool
panvk_sparse_ops_region_blocks(const struct panvk_sparse_img_region *region,
                               uint32_t block_w, uint32_t block_h,
                               uint32_t block_d, uint64_t block_bytes,
                               struct panvk_sparse_img_block *out, uint32_t cap,
                               uint32_t *count)
{
   const uint32_t nx = panvk_sparse_ops_div_round_up(region->width, block_w);
   const uint32_t ny = panvk_sparse_ops_div_round_up(region->height, block_h);
   const uint32_t nz = panvk_sparse_ops_div_round_up(region->depth, block_d);
   const uint32_t total = nx * ny * nz;

   *count = total;
   if (cap < total)
      return false;

   uint32_t i = 0;
   for (uint32_t z = 0; z < nz; z++) {
      for (uint32_t y = 0; y < ny; y++) {
         for (uint32_t x = 0; x < nx; x++) {
            out[i] = (struct panvk_sparse_img_block){
               .layer = region->layer,
               .x = region->x + x * block_w,
               .y = region->y + y * block_h,
               .z = region->z + z * block_d,
               .mem_offset = region->mem_offset + (uint64_t)i * block_bytes,
            };
            i++;
         }
      }
   }

   return true;
}

/* 稀疏驻留图像第 0 平面某一级的读数，取自 pan_image_layout_init 的结果。 */
struct panvk_sparse_level {
   uint32_t width;  /* 该级宽，纹素 */
   uint32_t height; /* 该级高，纹素 */
   uint64_t offset; /* 该级起点，相对层起点 */
};

/* vkGetImageSparseMemoryRequirements2 的 mip 尾四项。 */
struct panvk_sparse_mip_tail {
   uint32_t first_lod;
   uint64_t offset;
   uint64_t size;
   uint64_t stride;
};

/*
 * 算稀疏驻留图像的 mip 尾。block_w、block_h 是块形状（imageGranularity，纹素），
 * array_stride 是层距（建图时按 64 KiB 对齐）。
 *
 * 驱动报 VK_SPARSE_IMAGE_FORMAT_ALIGNED_MIP_SIZE_BIT 与 residencyAlignedMipSize。
 * 按 sparsemem.adoc 的 mip 尾定义："any mip level which has dimensions that are not
 * integer multiples of the corresponding dimensions of the sparse image block, and
 * all subsequent mip levels, are also included in the mip tail region"。所以起点是
 * 第一个宽或高不是块形状整数倍的级；比块小的级必然不是整数倍，同时满足"比块小的
 * 级进尾"。
 *
 * 有 mip 尾时：偏移是起点级的偏移，大小是层距减去偏移，步长是层距。64K 布局下各级
 * 起点都是 64 KiB 的整数倍，层距也是，偏移与大小因此按块对齐。没有 mip 尾（各级
 * 都是块形状的整数倍）时 first_lod 等于级数，另三项为 0，与 RADV 的报法相同。
 *
 * 与上游不同：上游把最后一个起点按 64 KiB 对齐的级记作尾起点，64K 布局下尾总是
 * 最后一级，比块小的级不进尾，单级的图像整幅成为尾。这里照规范的定义，起点与
 * D3D12 平铺层级 1 的打包起点（第一个有一边不是块尺寸整数倍的级）相同。
 */
static inline void
panvk_sparse_ops_mip_tail(const struct panvk_sparse_level *levels,
                          uint32_t level_count, uint32_t block_w,
                          uint32_t block_h, uint64_t array_stride,
                          struct panvk_sparse_mip_tail *out)
{
   uint32_t first = 0;

   while (first < level_count && levels[first].width % block_w == 0 &&
          levels[first].height % block_h == 0)
      first++;

   out->first_lod = first;
   if (first == level_count) {
      out->offset = 0;
      out->size = 0;
      out->stride = 0;
      return;
   }

   const uint64_t begin = levels[first].offset;

   out->offset = begin;
   out->size = array_stride > begin ? array_stride - begin : 0;
   out->stride = array_stride;
}

/*
 * 下面三个函数是 Windows 上稀疏对象建立、稀疏上下文与能力报告的判定。
 *
 * "页表更新由调用方排序"的设备：D3D12 前端交入、建在 D3D12 回调传输上的设备。
 * 这条传输只在 D3D12 命令队列的区段内建得出上下文，建稀疏对象的入口不带队列，
 * 设备自己因此没有可用的排序上下文；页表更新都由调用方带它队列的同步点（上下文、
 * 监视栅栏与点）发起。
 */

/* 建稀疏对象时对整段做什么。 */
enum panvk_sparse_create_map {
   /* 不映射：段保持预留时的状态，由后续绑定映射 */
   PANVK_SPARSE_CREATE_MAP_NONE,
   /* 建立时把整段映到黑洞（与上游相同） */
   PANVK_SPARSE_CREATE_MAP_BLACKHOLE,
   /* 建立时不映射，整段由调用方在 GPU 首次访问之前带同步点绑定 */
   PANVK_SPARSE_CREATE_MAP_CALLER,
};

/*
 * residency：对象带稀疏驻留位；force_blackhole：调试开关要求所有稀疏对象映到
 * 黑洞；caller_orders：设备的页表更新由调用方排序。
 *
 * 两者都不要求时不映射。要求映射而页表更新由调用方排序时，设备在建立时没有
 * 能排这次更新的上下文，映射留给调用方；前提是调用方在 GPU 首次访问对象之前
 * 绑定整段（D3D12 前端把保留资源整份绑到零页）。其余在建立时映到黑洞。
 */
static inline enum panvk_sparse_create_map
panvk_sparse_ops_create_map(bool residency, bool force_blackhole,
                            bool caller_orders)
{
   if (!residency && !force_blackhole)
      return PANVK_SPARSE_CREATE_MAP_NONE;

   return caller_orders ? PANVK_SPARSE_CREATE_MAP_CALLER
                        : PANVK_SPARSE_CREATE_MAP_BLACKHOLE;
}

/* 稀疏上下文（绑定队列用的与建对象用的两个，归类相同）建立失败时归入的类别，
 * PanVK 一侧换成 VkResult。 */
enum panvk_sparse_ctx_fail {
   PANVK_SPARSE_CTX_FAIL_DEVICE_LOST,   /* VK_ERROR_DEVICE_LOST */
   PANVK_SPARSE_CTX_FAIL_OUT_OF_MEMORY, /* VK_ERROR_OUT_OF_DEVICE_MEMORY */
   PANVK_SPARSE_CTX_FAIL_UNKNOWN,       /* VK_ERROR_UNKNOWN */
};

/*
 * ret 是建组或建监视栅栏回的非 0 值，约定为 -ENODEV（设备已移除）、-EACCES
 * （内核拒绝）、-ENOMEM（显存或主机内存不足）与 -1（其余失败）；device_removed
 * 是内核设备已移除的查询结果，优先于 ret。
 *
 * *out_cache 为真时调用方缓存这个结果，此后直接返回它；为假时（内存不足）调用方
 * 不缓存，下一次需要上下文时重建。约定以外的值归为未知并缓存。
 */
static inline enum panvk_sparse_ctx_fail
panvk_sparse_ops_ctx_fail(int ret, bool device_removed, bool *out_cache)
{
   if (device_removed || ret == -ENODEV) {
      *out_cache = true;
      return PANVK_SPARSE_CTX_FAIL_DEVICE_LOST;
   }

   if (ret == -ENOMEM) {
      *out_cache = false;
      return PANVK_SPARSE_CTX_FAIL_OUT_OF_MEMORY;
   }

   *out_cache = true;
   return PANVK_SPARSE_CTX_FAIL_UNKNOWN;
}

/* 稀疏三项报不报，以及报或不报的原因。 */
enum panvk_sparse_report {
   /* 不报：架构小于 10，v6、v7 的稀疏绑定没有实现 */
   PANVK_SPARSE_REPORT_NO_ARCH,
   /* 不报：RK_VK_SPARSE=0 */
   PANVK_SPARSE_REPORT_NO_ENV,
   /* 不报：传输层没有 reserve_gpu_virtual_address 入口，无法创建对象的预留段 */
   PANVK_SPARSE_REPORT_NO_RESERVE,
   /* 报：页表更新由调用方带同步点排序；vkQueueBindSparse 没有设备稀疏上下文 */
   PANVK_SPARSE_REPORT_CALLER_ORDERS,
   /* 报：页表更新排在设备稀疏上下文上（第一次用到时建） */
   PANVK_SPARSE_REPORT_DEVICE_CONTEXT,
};

/*
 * arch 是 GPU 架构号，env 是 RK_VK_SPARSE 的取值（未设为 NULL，只有 "0" 关闭），
 * has_reserve 是传输层有没有预留入口，caller_orders 同上。按上面枚举的次序
 * 取第一处不满足的条件。
 */
static inline enum panvk_sparse_report
panvk_sparse_ops_report(unsigned arch, const char *env, bool has_reserve,
                        bool caller_orders)
{
   if (arch < 10)
      return PANVK_SPARSE_REPORT_NO_ARCH;
   if (env != NULL && env[0] == '0' && env[1] == '\0')
      return PANVK_SPARSE_REPORT_NO_ENV;
   if (!has_reserve)
      return PANVK_SPARSE_REPORT_NO_RESERVE;

   return caller_orders ? PANVK_SPARSE_REPORT_CALLER_ORDERS
                        : PANVK_SPARSE_REPORT_DEVICE_CONTEXT;
}

/* 报出时为真。 */
static inline bool
panvk_sparse_ops_report_advertised(enum panvk_sparse_report report)
{
   return report == PANVK_SPARSE_REPORT_CALLER_ORDERS ||
          report == PANVK_SPARSE_REPORT_DEVICE_CONTEXT;
}

/*
 * 绑定队列一次提交的排程（Windows 的 vkQueueBindSparse）。
 *
 * 一次提交的等待、页表更新与信号全部排在设备稀疏上下文上，提交线程不在 CPU 上
 * 等任何一步。上下文里的工作按排入的次序执行，次序如下：
 * 1. 有等待对象时，GPU 等全部等待对象（一次调用带全部对象）。
 * 2. 有等待对象且有要绑定的对象时，GPU 信号稀疏上下文自己的监视栅栏到下一个点
 *    N（当前点加一）。页表更新由分页上下文执行，只排在同步点的栅栏到达
 *    FenceValue 之后，不经过渲染上下文里的 GPU 等待；先信号 N，再以 N 为同步点，
 *    页表更新才排在第 1 步的等待之后。
 * 3. 每个要绑定的对象一次页表更新，同步点是（稀疏上下文，它的栅栏，当前点）。
 *    回调只排队、不在 CPU 上等，并在同一上下文上 GPU 等栅栏到达交回的完成点 D；
 *    下一个对象以 D 为同步点，因此各对象依次执行。
 * 4. 有信号对象时，GPU 信号全部信号对象。它们排在第 3 步的 GPU 等待之后，所以等
 *    它们的一方看到信号时页表更新已经完成。
 *
 * 回调返回 0 表示成功，非 0 是失败（调用方在 data 里记下自己的返回码）。bind 的
 * *done 在失败时也可能大于 after：已有部分更新交给系统，栅栏会到达 *done。
 *
 * *inout_point 进出都是稀疏上下文栅栏的当前点：本次提交排出的工作让栅栏到达的
 * 最高值。失败时同样写回已经排出的部分对应的点，调用方此后在这块栅栏上的信号
 * 从它加一起，否则与已排出的信号重复或倒序。
 */
enum panvk_sparse_queue_step {
   PANVK_SPARSE_QUEUE_STEP_NONE,        /* 成功 */
   PANVK_SPARSE_QUEUE_STEP_WAIT,        /* 第 1 步：GPU 等等待对象 */
   PANVK_SPARSE_QUEUE_STEP_POINT,       /* 第 2 步：当前点已到上限，没有下一个点 */
   PANVK_SPARSE_QUEUE_STEP_CTX_SIGNAL,  /* 第 2 步：GPU 信号稀疏上下文的栅栏 */
   PANVK_SPARSE_QUEUE_STEP_BIND,        /* 第 3 步：页表更新或其后的 GPU 等待 */
   PANVK_SPARSE_QUEUE_STEP_SIGNAL,      /* 第 4 步：GPU 信号信号对象 */
};

struct panvk_sparse_queue_ops {
   /* 第 1 步。 */
   int (*wait_all)(void *data);
   /* 第 2 步：value 是 N。 */
   int (*signal_ctx)(void *data, uint64_t value);
   /* 第 3 步：第 index 个对象，after 是同步点的值，成功时 *done 是完成点。 */
   int (*bind)(void *data, uint32_t index, uint64_t after, uint64_t *done);
   /* 第 4 步。 */
   int (*signal_all)(void *data);
};

/* 当前点的上限。监视栅栏的 UINT64_MAX 是 TDR 时系统写入的饱和值，信号到它会被
 * 当成设备丢失；页表更新每块再加一，留出余量。 */
#define PANVK_SPARSE_QUEUE_POINT_MAX (UINT64_MAX - (1ull << 32))

/*
 * 按上面的次序调回调。wait_count、bind_count、signal_count 是等待对象数、要
 * 绑定的对象数（缓冲、图像不透明区间、图像区域三类之和）与信号对象数。成功时返回
 * 0、*out_step 为 NONE；失败时返回回调的非 0 值（或 -ERANGE：当前点已到上限），
 * *out_step 是失败的一步，*out_index 是第 3 步失败时的对象下标（其余为 0）。
 * 失败时不再调后面的回调。
 */
static inline int
panvk_sparse_queue_run(const struct panvk_sparse_queue_ops *ops, void *data,
                       uint32_t wait_count, uint32_t bind_count,
                       uint32_t signal_count, uint64_t *inout_point,
                       enum panvk_sparse_queue_step *out_step,
                       uint32_t *out_index)
{
   uint64_t point = *inout_point;
   int ret;

   *out_step = PANVK_SPARSE_QUEUE_STEP_NONE;
   *out_index = 0;

   if (wait_count > 0) {
      ret = ops->wait_all(data);
      if (ret) {
         *out_step = PANVK_SPARSE_QUEUE_STEP_WAIT;
         return ret;
      }

      /* 没有页表更新时不需要这个点：第 4 步的信号与第 1 步的等待在同一上下文
       * 里，次序已由上下文保证。 */
      if (bind_count > 0) {
         if (point >= PANVK_SPARSE_QUEUE_POINT_MAX) {
            *out_step = PANVK_SPARSE_QUEUE_STEP_POINT;
            return -ERANGE;
         }

         ret = ops->signal_ctx(data, point + 1);
         if (ret) {
            *out_step = PANVK_SPARSE_QUEUE_STEP_CTX_SIGNAL;
            return ret;
         }
         point++;
         *inout_point = point;
      }
   }

   for (uint32_t i = 0; i < bind_count; i++) {
      uint64_t done = point;

      ret = ops->bind(data, i, point, &done);
      if (done > point) {
         point = done;
         *inout_point = point;
      }
      if (ret) {
         *out_step = PANVK_SPARSE_QUEUE_STEP_BIND;
         *out_index = i;
         return ret;
      }
   }

   if (signal_count > 0) {
      ret = ops->signal_all(data);
      if (ret) {
         *out_step = PANVK_SPARSE_QUEUE_STEP_SIGNAL;
         return ret;
      }
   }

   return 0;
}

/* 失败一步的名字，写进原因行。 */
static inline const char *
panvk_sparse_queue_step_name(enum panvk_sparse_queue_step step)
{
   switch (step) {
   case PANVK_SPARSE_QUEUE_STEP_NONE:
      return "none";
   case PANVK_SPARSE_QUEUE_STEP_WAIT:
      return "GPU wait for the wait semaphores";
   case PANVK_SPARSE_QUEUE_STEP_POINT:
      return "next point of the sparse context fence";
   case PANVK_SPARSE_QUEUE_STEP_CTX_SIGNAL:
      return "GPU signal of the sparse context fence";
   case PANVK_SPARSE_QUEUE_STEP_BIND:
      return "queued page table update";
   case PANVK_SPARSE_QUEUE_STEP_SIGNAL:
      return "GPU signal of the signal semaphores and fence";
   default:
      return "unknown";
   }
}

#endif /* PANVK_SPARSE_OPS_H */
