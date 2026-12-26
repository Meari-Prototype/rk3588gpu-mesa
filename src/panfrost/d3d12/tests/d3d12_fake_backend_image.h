/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * d3d12_fake_backend.h 的图像、格式与视图几节：图像四项与显式修饰符一问的常量、记录
 * 与原型，视频平面纹理的回答，格式能力、图形能力、着色器能力与适配器硬件事实几项，
 * 以及视图两项。
 *
 * 从总头按原次序搬出，只经总头末尾包含：本头不含任何头，用到的类型、宏与前面各节的
 * 声明都由总头在包含本头之前给出。各节的记法见总头开头的说明。
 */
// 文档：D12-TEST-UNIT

#ifndef D3D12_FAKE_BACKEND_H
#error "include d3d12_fake_backend.h instead of d3d12_fake_backend_image.h"
#endif

#ifndef D3D12_FAKE_BACKEND_IMAGE_H
#define D3D12_FAKE_BACKEND_IMAGE_H

/* 纹理四项的记录条数：查询、建立、销毁与子资源各记一条。上限之外的调用只计数、
 * 不再记录。 */
#define D3D12_FAKE_BACKEND_IMAGE_CALLS 32

/* 查询缺省交回的量：大小、对齐、布局类别（线性）、平面数、修饰符与"布局与共用
 * 布局函数相同"。用例可用 d3d12_fake_backend_set_image_query_result 换掉前四项、
 * 用 d3d12_fake_backend_set_image_query_layout 换掉后两项。修饰符缺省按格式取
 * PanVK 会选的那一个：压缩格式交 16x16 交错，深度模板交 AFBC 16x16 SPARSE，
 * 其余格式交 0x0800000000000092（一个 AFBC 变体，错位时用例看得出来）；
 * d3d12_fake_backend_set_image_query_layout 显式换上后不再按格式选。 */
#define D3D12_FAKE_BACKEND_IMAGE_SIZE 65536ull
#define D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT 4096ull
#define D3D12_FAKE_BACKEND_IMAGE_LAYOUT 1u
#define D3D12_FAKE_BACKEND_IMAGE_PLANES 1u
#define D3D12_FAKE_BACKEND_IMAGE_MODIFIER 0x0800000000000092ull
#define D3D12_FAKE_BACKEND_IMAGE_MODIFIER_COMPRESSED 0x0810000000000001ull
#define D3D12_FAKE_BACKEND_IMAGE_MODIFIER_DS 0x0800000000000041ull
#define D3D12_FAKE_BACKEND_IMAGE_LAYOUT_MATCH true

/* 子资源缺省交回的量：偏移、大小、行距、片距与层距。 */
#define D3D12_FAKE_BACKEND_IMAGE_SUB_OFFSET 256ull
#define D3D12_FAKE_BACKEND_IMAGE_SUB_SIZE 8192ull
#define D3D12_FAKE_BACKEND_IMAGE_SUB_ROW_PITCH 256ull
#define D3D12_FAKE_BACKEND_IMAGE_SUB_DEPTH_PITCH 8192ull
#define D3D12_FAKE_BACKEND_IMAGE_SUB_ARRAY_PITCH 8192ull

/* 建立交回的 GPU 地址 = 内存对象的基址加偏移；基址取开发板实测的地址堆起点
 * 0x102000000，与内存一节的地址同口径。 */
#define D3D12_FAKE_BACKEND_IMAGE_ADDRESS_BASE 0x102000000ull

/* 一次图像调用（查询、建立、销毁与子资源）：记调的是哪一项、建图像参数、交下来
 * 的内存对象与偏移、子资源的下标，以及交回的图像句柄与 GPU 地址。建图像参数按
 * struct d3d12_image_params 的字段逐项记下（本头不引它的定义）。用例据此核对
 * 四项按次序调用、参数原样交到后端。 */
struct d3d12_fake_backend_image_call {
   const char *name;               /* "image:query" 等四项的名字 */
   uint32_t type;                  /* 建图像参数：资源类型 */
   uint32_t format;                /* 建图像参数：pipe 格式 */
   uint64_t width;                 /* 建图像参数：宽 */
   uint32_t height;                /* 建图像参数：高 */
   uint32_t depth_or_layers;       /* 建图像参数：深或层 */
   uint32_t mip_levels;            /* 建图像参数：mip 级数 */
   uint32_t sample_count;          /* 建图像参数：采样数 */
   uint32_t usage;                 /* 建图像参数：用途位 */
   uint32_t create_flags;          /* 建图像参数：建立标志位 */
   uint32_t layout_mask;           /* 建图像参数：布局类别掩码 */
   uint64_t modifier;              /* 建图像参数：显式修饰符路线的修饰符 */
   const void *castable_formats;   /* 建图像参数：可转换格式表（只存指针） */
   uint32_t castable_format_count; /* 建图像参数：可转换格式表的条数 */
   void *memory;                   /* 建立：内存对象 */
   uint64_t offset;                /* 建立：内存对象里的偏移 */
   unsigned plane;                 /* 子资源：平面 */
   unsigned mip_level;             /* 子资源：mip */
   unsigned array_layer;           /* 子资源：层 */
   void *handle;                   /* 建立交回的图像；销毁与子资源传进的图像 */
   uint64_t address;               /* 建立交回的 GPU 地址 */
   /* 查询交回的两项：修饰符与"布局与共用布局函数相同"，以及为假时的第一处不同
    * 字段名（只存指针）。 */
   uint64_t out_modifier;
   bool shared_layout_match;
   const char *shared_layout_diff;
};

/* 格式能力一项的记录条数。上限之外的调用只计数、不再记录。 */
#define D3D12_FAKE_BACKEND_FORMAT_CALLS 32

/* 格式能力缺省交回的量：最优与线性 tiling 的特性位、缓冲的特性位与二维最优图像的
 * 采样数掩码。四组的取值故意各不相同，字段错位时用例看得出来；数值本身不代表
 * 某一个格式的真实能力（那是 PanVK 的回答，用例经真的后端表核对）。 */
#define D3D12_FAKE_BACKEND_FORMAT_OPTIMAL 0x0000000000000007ull
#define D3D12_FAKE_BACKEND_FORMAT_LINEAR 0x0000000000000005ull
#define D3D12_FAKE_BACKEND_FORMAT_BUFFER 0x0000000000000040ull
#define D3D12_FAKE_BACKEND_FORMAT_SAMPLES 0x00000005u

/* 格式能力一项的一次调用：记被问的 pipe 格式与交回的四组量。用例据此核对前端把
 * 格式原样交到后端、后端交回的量进了前端的结构。 */
struct d3d12_fake_backend_format_call {
   const char *name;      /* "format:features" */
   uint32_t pipe_format;  /* 被问的 pipe 格式（本头不引 enum pipe_format） */
   uint64_t optimal_tiling;
   uint64_t linear_tiling;
   uint64_t buffer;
   uint32_t sample_counts;
};

/* 视图两项的记录条数。上限之外的调用只计数、不再记录。 */
#define D3D12_FAKE_BACKEND_VIEW_CALLS 32

/* 建视图交回的两份 32 字节描述：纹理描述的第 i 字节是 TEXTURE_BASE 加 i，存储
 * 描述的第 i 字节是 STORAGE_BASE 加 i。两份图案不同、逐字节递增，用例据此核对
 * 后端交回的字节原样出现在前端的结构里（前端不重排、不截断）。 */
#define D3D12_FAKE_BACKEND_VIEW_TEXTURE_BASE 0x10u
#define D3D12_FAKE_BACKEND_VIEW_STORAGE_BASE 0x40u
#define D3D12_FAKE_BACKEND_VIEW_DESC_BYTES 32

/* 视图两项的一次调用：记调的是哪一项与全部视图参数，以及建视图交回的句柄。
 * 图像与视图句柄按不透明指针传递，记录里只存指针本身，不解引用。 */
struct d3d12_fake_backend_view_call {
   const char *name;          /* "view:create" 或 "view:destroy" */
   void *image;               /* 建视图：视图的图像 */
   uint32_t format;           /* 建视图：pipe 格式 */
   uint32_t type;             /* 建视图：视图维度 */
   uint32_t aspects;          /* 建视图：aspect 位 */
   uint32_t base_mip_level;   /* 建视图：起始 mip */
   uint32_t level_count;      /* 建视图：mip 个数 */
   uint32_t base_array_layer; /* 建视图：起始层 */
   uint32_t layer_count;      /* 建视图：层个数 */
   uint32_t components[4];    /* 建视图：分量映射，次序 R、G、B、A */
   void *handle;              /* 建视图交回的视图；拆视图传进的视图 */
};

/* 查询交回的大小、对齐、布局类别与平面数。缺省取上面的常量；建立与其他两项不动。
 * d3d12_fake_backend_reset 恢复缺省值。 */
void
d3d12_fake_backend_set_image_query_result(uint64_t size, uint64_t alignment,
                                          uint32_t layout, uint32_t plane_count);

/* 查询交回的修饰符与"布局与共用布局函数相同"两项（以及为假时的第一处不同字段名）。
 * 缺省取上面的常量；d3d12_fake_backend_reset 恢复缺省值。 */
void
d3d12_fake_backend_set_image_query_layout(uint64_t modifier,
                                          bool shared_layout_match);

/* 让建立（"image:create"）返回 hr 且不交回任何输出，模拟 PanVK 建图像失败。传
 * S_OK（0）恢复成功路径。 */
void
d3d12_fake_backend_fail_image_create(long hr);

/* 让布局掩码等于 mask 的那一次图像查询返回 hr，其余掩码仍然交回。mask 为 0 时
 * 恢复（任何查询都不注入失败）。用于"判定能用但 0x40 查询失败"一类注入：只让
 * 显式修饰符掩码（D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER）的那次查询失败，
 * 计划那一次（普通掩码）仍然成功。d3d12_fake_backend_reset 同样恢复。 */
void
d3d12_fake_backend_fail_image_query_mask(uint32_t mask, long hr);

/* "能否用显式修饰符"一项的回答。usable 为 0 或 1 时强制回答（reason 为不能用时
 * 的原因串，只存指针，必须比这一次注入活得久）；为 -1 时恢复按条件回答（条件见
 * d3d12_fake_backend_image.c 的注释）。d3d12_fake_backend_reset 同样恢复。 */
void
d3d12_fake_backend_set_image_explicit_usable(int usable, const char *reason);

/* "能否用显式修饰符"一项的调用记录。记建图像参数（前端交下的类型、格式、尺寸、
 * mip、采样、掩码与修饰符）、回答与原因串（只存指针）；上限之外的调用只计数。 */
#define D3D12_FAKE_BACKEND_EXPLICIT_CALLS 64

struct d3d12_fake_backend_explicit_call {
   const char *name;         /* "image:explicit" */
   uint32_t type;            /* 建图像参数：资源类型 */
   uint32_t format;          /* 建图像参数：pipe 格式 */
   uint64_t width;           /* 建图像参数：宽 */
   uint32_t height;          /* 建图像参数：高 */
   uint32_t depth_or_layers; /* 建图像参数：深或层 */
   uint32_t mip_levels;      /* 建图像参数：mip 级数 */
   uint32_t sample_count;    /* 建图像参数：采样数 */
   uint32_t layout_mask;     /* 建图像参数：布局类别掩码 */
   uint64_t modifier;        /* 建图像参数：显式修饰符路线的修饰符 */
   bool usable;              /* 这一问的回答 */
   const char *reason;       /* 不能用时的原因串（只存指针） */
};

int
d3d12_fake_backend_explicit_call_count(void);

const struct d3d12_fake_backend_explicit_call *
d3d12_fake_backend_explicit_call(int i);

/* 把表里的查询、建立与子资源三项换成视频平面纹理（NV12、P010，显式线性布局，两个
 * 平面同一个行距）的回答。三项仍先经假后端的同名入口记下调用，交回的量按建图像
 * 参数的行距、平面起点、层距与平面高度（色度平面是半高）算，与 PanVK 的口径相同：
 * 子资源的大小是一个平面自己的 行距 × 平面高度，查询的大小是全部平面与层的末尾。
 * 这两个量必须来自同一个算法：前端建成纹理之后核对"各平面的末尾的最大值等于查询
 * 的大小"，不等时不建。子资源按最近一次建立的图像回答。 */
struct d3d12_device_backend;
void
d3d12_fake_backend_video_images(struct d3d12_device_backend *table);

/* 四项图像调用：查询、建立、销毁与子资源的调用条数与第 i 条记录；越界返回 NULL。
 * 条数含超出记录上限的调用。 */
int
d3d12_fake_backend_image_call_count(void);

const struct d3d12_fake_backend_image_call *
d3d12_fake_backend_image_call(int i);

/* 格式能力交回的四组量。缺省取上面的常量；d3d12_fake_backend_reset 恢复缺省值。 */
void
d3d12_fake_backend_set_format_features(uint64_t optimal_tiling,
                                       uint64_t linear_tiling, uint64_t buffer,
                                       uint32_t sample_counts);

/* 按被问的 pipe 格式改写交回的四组量：格式能力一项先填上面的四组量，再把 pipe
 * 格式与这份结果交给 fn 改写，让不同格式交回不同的特性（核对族内交集与答复表）。
 * 传 NULL 恢复；d3d12_fake_backend_reset 同样恢复。 */
struct d3d12_format_features;
typedef void (*d3d12_fake_backend_format_fn)(uint32_t pipe_format,
                                             struct d3d12_format_features *inout);
void
d3d12_fake_backend_set_format_fn(d3d12_fake_backend_format_fn fn);

/* 让格式能力查询先仍然回答 after 次，再连续 count 次返回 E_FAIL、不写输出（调用
 * 仍然记录与计数），模拟后端查询失败。count 传 0 恢复；d3d12_fake_backend_reset
 * 同样恢复。 */
void
d3d12_fake_backend_fail_format_features(int after, int count);

/* 图形能力一项（后端表的 gfx_caps）交回的取值。传 NULL 恢复缺省值；
 * d3d12_fake_backend_reset 同样恢复。缺省值由 d3d12_fake_backend_default_gfx_caps
 * 交出（PanVK 在 v10、几何着色器开关打开时的一组）。 */
void
d3d12_fake_backend_set_gfx_caps(const struct d3d12_gfx_caps *caps);

/* 让图形能力一项回答"没有几何段、没有多视口"：geometry_shader、multi_viewport 与
 * 两项输出能力为假，max_viewports 为 1（PanVK 在 v9 或几何着色器开关关掉时的报告），
 * 其余字段照用例换上的取值或缺省值。传 false 恢复；d3d12_fake_backend_reset 同样
 * 恢复。 */
void
d3d12_fake_backend_set_gfx_caps_no_geometry(bool no_geometry);

struct d3d12_gfx_caps
d3d12_fake_backend_default_gfx_caps(void);

/* 着色器能力一项（后端表的 shader_caps）交回的取值。传 NULL 恢复缺省值；
 * d3d12_fake_backend_reset 同样恢复。缺省值由
 * d3d12_fake_backend_default_shader_caps 交出：判定用到的字段等于按架构 10 的表值
 * （d3d12_sm_rules.h 的 d3d12_sm_inputs_for_arch），判定结果是 6.8，没有不满足的
 * 条件。 */
void
d3d12_fake_backend_set_shader_caps(const struct d3d12_shader_caps *caps);

struct d3d12_shader_caps
d3d12_fake_backend_default_shader_caps(void);

/* 让着色器能力一项返回假且不写输出，模拟内部逻辑设备不在或取不到能力。传 false
 * 恢复成功路径；d3d12_fake_backend_reset 同样恢复。 */
void
d3d12_fake_backend_fail_shader_caps(bool fail);

/* 适配器硬件事实一项（后端表的 adapter_hw）交回的取值。传 NULL 恢复缺省值；
 * d3d12_fake_backend_reset 同样恢复。缺省值是开发板实测：valid 为 1、gpu_id
 * 0xa8670005（架构 10）、shader_present 0x50005，适配器回答 6.8。用例把 valid
 * 置 0 模拟适配器私有信息没有硬件事实。 */
void
d3d12_fake_backend_set_adapter_hw(const struct d3d12_caps_adapter_hw *hw);

/* 格式能力一项的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_backend_format_call_count(void);

const struct d3d12_fake_backend_format_call *
d3d12_fake_backend_format_call(int i);

/* 让建视图（"view:create"）返回 hr 且不交回视图与描述，模拟 PanVK 建视图失败。
 * 传 S_OK（0）恢复成功路径。失败的那一次也记入调用记录，handle 为空。 */
void
d3d12_fake_backend_fail_image_view_create(long hr);

/* 视图两项的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_backend_view_call_count(void);

const struct d3d12_fake_backend_view_call *
d3d12_fake_backend_view_call(int i);

#endif /* D3D12_FAKE_BACKEND_IMAGE_H */
