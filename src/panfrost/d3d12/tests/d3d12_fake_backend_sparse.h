/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * d3d12_fake_backend.h 的稀疏一节（D12-TILE-RSVD 与 D12-TILE-MAP）：记录、块表与失败注入。
 *
 * 从总头按原次序搬出，只经总头末尾包含：本头不含任何头，用到的类型、宏与前面各节的
 * 声明都由总头在包含本头之前给出。各节的记法见总头开头的说明。
 */
// 文档：D12-TEST-UNIT

#ifndef D3D12_FAKE_BACKEND_H
#error "include d3d12_fake_backend.h instead of d3d12_fake_backend_sparse.h"
#endif

#ifndef D3D12_FAKE_BACKEND_SPARSE_H
#define D3D12_FAKE_BACKEND_SPARSE_H

/* ---- 稀疏一节（D12-TILE-RSVD 与 D12-TILE-MAP） ---------------------------- */

/* 本头不引 d3d12_device.h（那几个类型是前端结构），稀疏一节的原型只用它们的
 * 指针：在这里前向声明，定义在 d3d12_device.h。 */
struct d3d12_sparse_image_layout;
struct d3d12_sparse_format_props;
struct d3d12_sparse_features;
struct d3d12_sparse_bind;

/* 记下的调用条数、对象个数与每个对象的块表/图像区域表大小。上限之外的调用只
 * 计数；对象超出上限时建立入口写一行原因并返回 E_FAIL。块表与区域表都按 1024×1024
 * 11 级 R8G8B8A8 的真实保留纹理留余量：标准级 85 块、打包级 7 块。 */
#define D3D12_FAKE_BACKEND_SPARSE_CALLS 32
#define D3D12_FAKE_BACKEND_SPARSE_OBJECTS 8
#define D3D12_FAKE_BACKEND_SPARSE_TILES 128
#define D3D12_FAKE_BACKEND_SPARSE_REGIONS 128

/* 一次稀疏调用。建立两项记对象与参数，绑定两项记个数、排序点与完成点；失败注入
 * 的那一次也记，hr 记返回码。 */
struct d3d12_fake_backend_sparse_call {
   const char *name; /* "sparse:buffer_create"、"sparse:bind" 等 */
   bool image;       /* 对象是图像（图像建立、图像绑定为真） */
   void *object;     /* 建立的两项：交回的对象；绑定：收到的对象 */
   uint32_t usage;   /* 缓冲建立：VkBufferUsageFlags 原值 */
   uint64_t size;    /* 缓冲建立：字节数 */
   uint64_t width;   /* 图像建立：宽 */
   uint32_t height;  /* 图像建立：高 */
   uint32_t mip_levels;   /* 图像建立：mip 级数 */
   uint32_t sample_count; /* 图像建立：采样数 */
   uint32_t format;       /* 图像建立：pipe 格式 */
   uint32_t opaque_count;      /* 绑定：不透明区间个数 */
   uint32_t image_bind_count;  /* 绑定：图像区域个数 */
   uint64_t memory;        /* 重复绑定：整段绑到的内存 */
   uint64_t memory_offset; /* 重复绑定：内存对象内的偏移 */
   uint64_t range;         /* 重复绑定：一段的长度 */
   void *queue;            /* 绑定：调用方给的后端队列 */
   uint64_t after_value;   /* 绑定：调用方给的排序点 */
   uint64_t done;          /* 绑定：交回的完成点 */
   long hr;                /* 交回的返回码 */
};

/* 一个对象的一个不透明区间块（块号 = 段内偏移 / 64 KiB）最后绑到的内存。 */
struct d3d12_fake_backend_sparse_tile {
   bool used;
   uint64_t memory;
   uint64_t memory_offset;
};

/* 一个对象的一项图像区域最后绑到的内存。块号按块形状由起点换算，只记区域起点
 * 那一块；用例核对区域的端点用它换算后的块坐标。 */
struct d3d12_fake_backend_sparse_region {
   bool used;
   uint32_t mip_level;
   uint32_t array_layer;
   uint32_t tile_x;
   uint32_t tile_y;
   uint64_t memory;
   uint64_t memory_offset;
};

/* 稀疏布局一项（后端表的 sparse_image_layout）交回的取值。缺省：块 128×128×1、
 * standard、mip 尾从第 3 级起、大小 64 KiB、偏移 0、层距 64 KiB、单份 mip 尾与
 * 每切片 1 块（512×512 R8G8B8A8 3 级的稀疏查询回答）。传 NULL 与
 * d3d12_fake_backend_reset 恢复缺省。 */
void
d3d12_fake_backend_set_sparse_layout(
   const struct d3d12_sparse_image_layout *layout);

/* 稀疏格式属性一项的回答。缺省 128×128×1、standard、支持；传 supported 为假
 * 时回答不支持（其余字段为 0）。d3d12_fake_backend_reset 恢复缺省。 */
void
d3d12_fake_backend_set_sparse_format_props(bool supported,
                                           uint32_t granularity_width,
                                           uint32_t granularity_height);

/* 稀疏特性一项的回答。缺省按 v10 与 RK_VK_SPARSE 不设的报告：前四项真、4 倍
 * 采样假、归约过滤的单项格式真。传 NULL 与 d3d12_fake_backend_reset 恢复缺省。 */
void
d3d12_fake_backend_set_sparse_features(
   const struct d3d12_sparse_features *features);

/* 让第 nth 次绑定（两项合起来数，nth 从 1 起，含失败这一次）返回 hr 且不改块表；
 * nth 为 0 或负数时每次都失败。传 0 或 S_OK 恢复成功路径。
 * d3d12_fake_backend_reset 恢复。 */
void
d3d12_fake_backend_fail_sparse_bind(int nth, long hr);

/* 注入的失败那一次按"已排出 queued 项"回答（PanVK 一侧的约定：失败而交回的完成点
 * 不为 0 表示已排出部分的完成点）：*out_done = 排序点 + queued，并把下一个提交点
 * 推进到它。0（缺省）表示一块都没排出，*out_done 为 0。只对给了队列的调用生效，
 * 对两个绑定项都生效。d3d12_fake_backend_reset 恢复 0。 */
void
d3d12_fake_backend_fail_sparse_bind_queued(uint32_t queued);

/* 稀疏一节的调用条数与第 i 条记录；越界返回 NULL。 */
int
d3d12_fake_backend_sparse_call_count(void);

const struct d3d12_fake_backend_sparse_call *
d3d12_fake_backend_sparse_call(int i);

/* 还活着的对象个数与第 i 个对象（is_image 回答种类，tile_count 回答块数）。建立
 * 时登记，销毁后不占位；越界返回 NULL。 */
int
d3d12_fake_backend_sparse_object_count(void);

void *
d3d12_fake_backend_sparse_object(int i, bool *is_image, uint32_t *tile_count);

/* 一个对象当前的块数；不是本假后端建出的对象时返回 0。 */
uint32_t
d3d12_fake_backend_sparse_object_tile_count(void *object);

/* 一个对象第 tile 块最后绑到的内存；没有绑过时返回假，两个输出不写。 */
bool
d3d12_fake_backend_sparse_tile(void *object, uint32_t tile,
                               uint64_t *memory, uint64_t *memory_offset);

/* 一个对象在 (mip_level, array_layer, tile_x, tile_y) 的最后一次区域绑定；没有
 * 绑过时返回假，两个输出不写。 */
bool
d3d12_fake_backend_sparse_region(void *object, uint32_t mip_level,
                                 uint32_t array_layer, uint32_t tile_x,
                                 uint32_t tile_y, uint64_t *memory,
                                 uint64_t *memory_offset);

#endif /* D3D12_FAKE_BACKEND_SPARSE_H */
