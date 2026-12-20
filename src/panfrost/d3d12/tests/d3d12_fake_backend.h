/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 假的后端表，只供单测（模块文档 rk3588gpu-win/docs/d3d12/backend/device-mode/testing.md
 * 与 rk3588gpu-win/docs/d3d12/loading/device/）。PC 上没有本驱动的适配器，真的五步（kmod 设备、
 * 内部实例、内部物理设备、内部逻辑设备、内部绑定布局）无法创建。用例经
 * d3d12_device_set_backend_for_test 装上这张表，按次序记录 pfnCreateDevice 与
 * pfnDestroyDevice 调了哪几步，以及交下来的保留地址范围。
 *
 * 五步里建出对象的三步还按 d3d12_device_live_add 记一笔未释放计数，逆操作再减一笔：
 * kmod 设备一个上下文、内部物理设备一个同步对象、内部逻辑设备一个分配。用例据此
 * 核对失败收尾与正常销毁之后五类计数都回到 0。
 *
 * 着色器四项（建布局、拆布局、编译、销毁着色器）只记调用与参数：布局不是上面计数
 * 里的对象，编译成功的着色器记一笔着色器计数、销毁时减一笔。建布局与编译两项能
 * 注入失败；拆布局与销毁着色器没有返回值。
 *
 * 图形着色器两项（两段一起编译、成对销毁）同样只记调用与参数：两段一起编译成功时
 * 记一笔着色器计数（两段合记一笔，与计算路径一笔的记法一致），销毁时减一笔。编译
 * 一项能注入失败，交回的两段字节数与顶点段是否写点大小可由用例换掉。
 *
 * 假后端把内部编译成功的 PanVK 着色器记进 D3D12_DEVICE_LIVE_SHADER 计数，真后端
 * 不这样做：那一项计的是 D3D12 着色器对象。用例核对五类归零时，不要把这一笔当作
 * D3D12 着色器对象的证据。
 *
 * 队列三项（建、拆、提交）另记调用次序与参数，并各有一处失败注入；拆队列另记下
 * 最近一次的 skip_wait。时间戳一项只记调用次数与失败注入；设备丢失一项只回可设的
 * 真假。队列三项在锁内记录：同一队列的提交由前端的队列对象
 * 串行化，不同队列的提交可以并行，用例从两个线程各提交 50 次时记录不串。其余
 * 步骤单线程用，不加锁。
 *
 * 绑定一节（建集合、拆集合、绑定四套、推常量）记调用次序与参数。建立可以按
 * 第几次调用注入失败。集合句柄是哨兵指针，前端不读它。
 *
 * 命令一节（建、复位与拆池，取用与结束命令缓冲，录屏障、拷贝、更新与填充；
 * 建拆查询池，主机复位查询池的一段，录时间戳、开始与结束查询、查询结果复制，
 * 绑计算着色器，录直接与间接派发、一次改状态的间接派发、设或清谓词）记调用次序
 * 与全部参数，建命令池、取用、屏障、建查询池、主机复位查询池、开始查询、结束查询、
 * 设谓词与改状态的间接派发九处可注入
 * 失败。命令池由前端外部同步（同一池的取用、结束与复位由调用方串行化，模块文档
 * rk3588gpu-win/docs/d3d12/commands/cmdbuf-hook/），用例也单线程调，记录不加锁。命令一节
 * 不记未释放计数：池与命令缓冲的记账归前端的命令池模块（D12-CMD-ALLOC），假
 * 后端只回答后端表收到了什么。
 *
 * 纹理一节（查询、建立、销毁、子资源与格式能力）记调用次序、建图像参数（类型、
 * 格式、宽高、深或层、mip、采样数、用途位、建立标志位、布局类别掩码与可转换格式
 * 表）以及交下来的内存对象、偏移与子资源下标。查询交回可设的大小与对齐，建立交回
 * 哨兵图像与 GPU 地址，建立可注入失败。格式能力记被问的 pipe 格式，交回可设的四组
 * 量。图像句柄是哨兵指针，前端不读它。
 *
 * 视图两项（建、拆）记调用次序与视图参数（图像句柄、pipe 格式、视图维度、aspect
 * 位、mip 与层的范围、分量映射）；建交回哨兵视图与两份按位置递增的 32 字节描述
 * （纹理描述从 0x10 起、存储描述从 0x40 起，逐字节加 1），建立可注入失败。视图
 * 句柄是哨兵指针，前端不读它。
 *
 * 绘制一节与解析一项（开与结束渲染通道、通道内清附件、整张清颜色图像、
 * 图像与缓冲之间两个方向的拷贝、图像之间的拷贝、绑顶点与索引缓冲、设拓扑、
 * 设补丁控制点数、视口与裁剪框、混合系数、深度范围、模板参考值（正反两面）、
 * 深度偏移、深度模板写入、两类绘制、间接绘制、改状态的间接绘制、绑图形各段与设图形状态、
 * 改写属性格式）记调用次序与全部入参：渲染参数逐字段（颜色附件按槽位的前几
 * 项、深度与模板两面的加载方式与清除值、只读标志、渲染区域与层数、视图掩
 * 码），清除
 * 的附件与矩形、整张清除的图像、布局、四个 32 位清除值与子资源范围、顶点缓冲
 * 槽、视口与裁剪框、间接绘制的两个缓冲与四个取值、改状态的间接绘制与派发的补丁表
 * （项数与前几项的副本）、拷贝区域的数组取前几项，其余
 * 标量照记。设图形状态记摘要指针与几个标量字段（图形管线状态摘要按指针核对，
 * 整份不解引用）。开通道、设补丁控制点数、纹理拷贝三项、间接绘制与改状态的间接
 * 绘制可注入失败（后端失败时列表进
 * 出错态的用例用）；命令缓冲与视图、缓冲、着色器句柄按不透明指针存，不解引用。
 */
// 文档：D12-TEST-UNIT

#ifndef D3D12_FAKE_BACKEND_H
#define D3D12_FAKE_BACKEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "d3d12_gfx_caps.h"
#include "d3d12_shader_caps.h"
#include "d3d12_so_rules.h"
#include "d3d12_video_backend.h"
#include "d3d12_video_queue_rules.h"

/* 后端表的类型；完整定义在 d3d12_device.h，用例都会包含它。 */
struct d3d12_device_backend;

/* 六个后端步的下标：失败注入按它选步。零顶点缓冲是单独的一步（与
 * d3d12_device.c 的步表一致），因此布局那一步的下标从 4 变成 5。
 *
 * 顺序是这些步在后端表里的顺序，不是步表 steps[] 里的顺序：步表把预留地址范围插
 * 在内部逻辑设备与零顶点缓冲之间，那一项不是后端步、没有下标。 */
enum d3d12_fake_backend_step {
   D3D12_FAKE_STEP_KMOD_DEVICE = 0,
   D3D12_FAKE_STEP_INSTANCE = 1,
   D3D12_FAKE_STEP_PHYSICAL_DEVICE = 2,
   D3D12_FAKE_STEP_LOGICAL_DEVICE = 3,
   D3D12_FAKE_STEP_ZERO_VERTEX_BUFFER = 4,
   D3D12_FAKE_STEP_BINDING_LAYOUTS = 5,
   D3D12_FAKE_STEP_COUNT = 6,
};

/* 记录条数的上限：五步的建立与拆除各 5 条、内存一节的每次调用 1 条、着色器四项的
 * 编译与销毁各 1 条，加每条保留地址范围 2 条，够用到 12 条范围。超出时多出来的
 * 调用只计数、不再记录。 */
#define D3D12_FAKE_BACKEND_STEPS 64
#define D3D12_FAKE_BACKEND_RESERVES 8
#define D3D12_FAKE_BACKEND_MEMORY_CALLS 32
#define D3D12_FAKE_BACKEND_OWNER_CALLS 16
#define D3D12_FAKE_BACKEND_SHADER_CALLS 8

/* 队列三项的记录条数：并发用例在同一队列上提交 100 次，加上建拆各一次。上限之外
 * 的调用只计数、不再记录。 */
#define D3D12_FAKE_BACKEND_QUEUE_CALLS 128

/* 图形着色器两项（两段一起编译、成对销毁）的记录条数。一次图形管线的用例会连续
 * 建拆多份管线，每份各记一笔编译与一笔销毁，因此上限留到 48 条。上限之外的调用
 * 只计数、不再记录。 */
#define D3D12_FAKE_BACKEND_GFX_SHADER_CALLS 48

/* 图形编译成功时交回的两段字节数：缺省取值由假后端自己定，用例按同一组数核对。
 * 顶点段的共享内存为 0，片元段是否写点大小缺省为假。 */
#define D3D12_FAKE_BACKEND_GFX_VERTEX_BINARY_SIZE 2048u
#define D3D12_FAKE_BACKEND_GFX_FRAGMENT_BINARY_SIZE 1024u
#define D3D12_FAKE_BACKEND_GFX_VERTEX_SHARED_SIZE 0u
#define D3D12_FAKE_BACKEND_GFX_FRAGMENT_SHARED_SIZE 0u

/* 绑定一节的记录条数。上限之外的调用只计数、不再记录。 */
#define D3D12_FAKE_BACKEND_BIND_CALLS 64

/* 时间戳一项交回的取值：频率与当前计数各一个固定值，用例据此核对队列建成行里的
 * 两项确实来自后端表（与假 kmod 的 24000000 和计数 1 区分开）。 */
#define D3D12_FAKE_BACKEND_TIMESTAMP_FREQUENCY 24000000ull
#define D3D12_FAKE_BACKEND_TIMESTAMP_COUNTER 4242ull

/* 提交记录里复制的命令缓冲指针条数：前端按列表次序拼接后一次交来，数组在提交
 * 返回后释放，用例不能解引用交来的指针，因此记录前几项的原值。 */
#define D3D12_FAKE_BACKEND_QUEUE_CMDBUFS 8

/* 命令一节的记录条数：建拆复位、取用（含复用）与结束、屏障、两次拷贝、两次
 * 更新与两次填充一次走完约 15 条；查询池建拆、主机复位、时间戳、开始与结束、
 * 结果复制、绑着色器、两次派发、设或清谓词与改状态的间接派发再走约 16 条。上限
 * 之外的调用只计数、不再记录。 */
#define D3D12_FAKE_BACKEND_CMD_CALLS 32

/* 改状态的间接执行一项：记录里存补丁表的前几项。上限与后端表的补丁表上限相同
 * （d3d12_device.h 的 D3D12_ISTAT_MAX_OPS），取零格式的项数也与那边相同
 * （D3D12_ISTAT_ZERO_FORMAT_COUNT）。本头不引 d3d12_device.h，因此在这里另写两个
 * 数；两次相同由 d3d12_fake_backend.c 的编译期断言核对（那个编译单元两边的头都
 * 带）。 */
#define D3D12_FAKE_BACKEND_ISTAT_OPS 128u
#define D3D12_FAKE_BACKEND_ISTAT_ZERO_FORMATS 32u

/* 补丁表的一项：与 d3d12_device.h 的 struct d3d12_istat_op 同布局（种类、这一项
 * 的参数在一条命令里的字节偏移、目的、保留）。本头因此不必引 d3d12_device.h；
 * 两份同布局同样由 d3d12_fake_backend.c 的编译期断言核对。 */
struct d3d12_fake_backend_istat_op {
   uint32_t kind;
   uint32_t src_offset;
   uint32_t dst;
   uint32_t reserved;
};

/* 改状态的间接执行一项的补丁表与空视图参数：补丁项的副本取前几项，其余照记。
 * 绘制、网格派发、派发与光追派发四项共用这一段，各自另有自己的标量字段。 */
struct d3d12_fake_backend_istat_record {
   uint32_t op_count;
   struct d3d12_fake_backend_istat_op ops[D3D12_FAKE_BACKEND_ISTAT_OPS];
   bool restart16;
   bool restart32;
   void *zero_vb;
   uint64_t zero_vb_size;
   uint32_t zero_formats[D3D12_FAKE_BACKEND_ISTAT_ZERO_FORMATS];
};

/* 内存一节的一次调用：记录调的是哪一项、入参与交回的输出。用例据此核对前端按
 * 次序调了哪几项、传了哪些取值。handles 按不透明指针传递，记录里只存指针本身，
 * 不解引用。 */
struct d3d12_fake_backend_memory_call {
   const char *name;              /* "memory:import" 等各项的名字 */
   uint32_t seq;                  /* 与内存、属主两种调用共用的序号，判先后用 */
   uint32_t h_allocation;         /* 导入与打开：运行时分配句柄 */
   void *h_rt_resource;           /* 导入：运行时堆资源句柄 */
   uint64_t size;                 /* 导入、打开与建缓冲：大小 */
   uint64_t alignment;            /* 导入与打开：GPU 地址对齐 */
   uint32_t vk_memory_properties; /* 导入与打开：Vulkan 属性位 */
   uint64_t offset;               /* 建缓冲：内存对象里的偏移 */
   void *memory;                  /* 释放、映射、解除映射、建缓冲：内存对象 */
   void *handle;                  /* 导入与打开交回的内存对象、建缓冲交回的缓冲、
                                   * 释放与解除映射传进的句柄 */
   uint64_t address;              /* 导入、打开与建缓冲交回的 GPU 地址；按给定
                                   * 地址导入（"memory:import_at"）记录收到的地址
                                   * 并原样交回 */
   bool allocation_owned;         /* 导入交回的分配管理权 */
   bool newly_offered;            /* 让出：这次是不是刚刚变成已让出 */
   bool no_mmap;                  /* 打开：不给这块分配建 CPU 映射 */
   bool runtime_residency;        /* 导入：驻留归运行时（kmod 第一次映射不驻留） */
};

/* 分配日志属主一项（"memory:set_log_owner"）的一次调用：内存对象与属主。这一项不
 * 进上面的内存调用记录与步骤表（现有的用例按内存调用条数与步骤数核对次序，属主
 * 一项单独记），序号与内存调用共用，用例按它核对属主是否在放掉内存对象之前清 0。 */
struct d3d12_fake_backend_owner_call {
   void *memory;                  /* 内存对象（导入、打开交回的那一个） */
   uint64_t owner;                /* 属主：0 或运行时私有内存里对象的地址 */
   uint32_t seq;                  /* 与内存调用共用序号 */
};

/* 着色器四项的一次调用：记调的是哪一项、交下来的参数与交回的结果。建布局与拆布局
 * 不带参数，只记进步骤表（"layouts:create" 与 "layouts:destroy"）；编译与销毁着色器
 * 各记一条本记录。用例据此核对前端传了哪些取值、交回的着色器对象是不是编译时交出
 * 的那一个。 */
struct d3d12_fake_backend_shader_call {
   const char *name;            /* "shader:compile" 或 "shader:destroy" */
   const void *spirv;           /* 编译：SPIR-V 码流 */
   size_t spirv_size;           /* 编译：码流字节数 */
   const char *entry_point;     /* 编译：入口名 */
   uint32_t push_constant_size; /* 编译：推常量的字节数 */
   void *handle;                /* 编译交回的着色器对象、销毁传进的句柄 */
   uint32_t binary_size;        /* 编译交回：二进制字节数 */
   uint32_t workgroup[3];       /* 编译交回：工作组三维 */
   uint32_t shared_size;        /* 编译交回：共享内存字节数 */
};

/* 图形着色器两项的一次调用：记调的是哪一项、各段码流与全部入参、交回的各段句柄与
 * 摘要。用例据此核对图形管线状态传给后端的是不是它的翻译结果、状态子集的取值，
 * 以及销毁时成对传回的是不是编译交出的那几个句柄。外壳与域两段成对（细分启用
 * 才有），没有细分段时两段的码流与句柄都是空。 */
struct d3d12_fake_backend_gfx_shader_call {
   const char *name;               /* "gfx_shader:compile" 或 "gfx_shader:destroy" */
   const void *vertex_spirv;       /* 编译：顶点段码流 */
   size_t vertex_spirv_size;
   const char *vertex_entry_point;
   const void *task_spirv;         /* 编译：任务段（放大段）码流，没有时为空 */
   size_t task_spirv_size;
   const char *task_entry_point;
   const void *mesh_spirv;         /* 编译：网格段码流，顶点管线时为空 */
   size_t mesh_spirv_size;
   const char *mesh_entry_point;
   const void *hull_spirv;         /* 编译：外壳段码流，没有细分段时为空 */
   size_t hull_spirv_size;
   const char *hull_entry_point;
   const void *domain_spirv;       /* 编译：域段码流，没有细分段时为空 */
   size_t domain_spirv_size;
   const char *domain_entry_point;
   const void *geometry_spirv;     /* 编译：几何段码流，没有几何段时为空 */
   size_t geometry_spirv_size;
   const char *geometry_entry_point;
   const void *fragment_spirv;     /* 编译：片元段码流，没有片元段时为空 */
   size_t fragment_spirv_size;
   const char *fragment_entry_point;
   uint32_t push_constant_size;    /* 编译：推常量的字节数 */
   uint32_t topology_type;         /* 编译：D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE */
   uint32_t geometry_patch_vertices; /* 编译：几何段输入补丁的控制点数，不是补丁为 0 */
   uint32_t render_target_count;   /* 编译：渲染目标个数 */
   uint32_t render_target_formats[8]; /* 编译：DXGI_FORMAT */
   uint32_t sample_count;          /* 编译：光栅化采样数 */
   uint32_t forced_sample_count;   /* 编译：强制采样数（0 表示不强制） */
   bool alpha_to_coverage_enable;  /* 编译：混合描述的 AlphaToCoverageEnable */
   bool wireframe;                 /* 编译：填充模式是线框 */
   bool depth_bounds;              /* 编译：深度范围测试打开且有深度附件 */
   bool depth_write_enable;        /* 编译：深度写打开（DepthEnable 与写入掩码） */
   uint32_t depth_format;          /* 编译：DSV 的 DXGI_FORMAT */
   bool has_so_plan;               /* 编译：流输出表非空且项数非 0 */
   /* 编译：视图实例化参数的副本（struct d3d12_gfx_view_instancing 的五项）。指针
    * 为空时 has_view_instancing 为假、五项为 0。 */
   bool has_view_instancing;
   uint32_t vi_view_mask;
   uint32_t vi_view_index_to_view_id;
   uint32_t vi_view_id_to_viewport;
   bool vi_viewport_output;
   uint32_t vi_layer;
   unsigned so_item_count;         /* 编译：流输出表的项数 */
   struct d3d12_so_plan_item so_items[D3D12_SO_MAX_ENTRIES]; /* 编译：各项（复制） */
   uint32_t so_strides[D3D12_SO_MAX_BUFFERS]; /* 编译：四个缓冲的步长（复制） */
   unsigned so_clip_count;         /* 编译：裁剪距离个数 */
   unsigned so_cull_count;         /* 编译：剔除距离个数 */
   uint32_t primitive_input_count; /* 编译：像素段按图元取值的输入项数 */
   bool has_primitive_inputs;      /* 编译：每图元像素输入的数组非空 */
   uint32_t stage_mask;            /* 编译交回：描述符集与推送常量的阶段掩码 */
   void *vertex_handle;            /* 编译交回的顶点段、销毁传回的顶点段 */
   void *task_handle;              /* 编译交回的任务段、销毁传回的任务段 */
   void *mesh_handle;              /* 编译交回的网格段、销毁传回的网格段 */
   void *hull_handle;              /* 编译交回的外壳段、销毁传回的外壳段 */
   void *domain_handle;            /* 编译交回的域段、销毁传回的域段 */
   void *geometry_handle;          /* 编译交回的几何段、销毁传回的几何段 */
   void *fragment_handle;          /* 编译交回的片元段、销毁传回的片元段 */
   uint32_t vertex_binary_size;    /* 编译交回：顶点段二进制字节数 */
   uint32_t fragment_binary_size;  /* 编译交回：片元段二进制字节数 */
   uint32_t vertex_shared_size;    /* 编译交回：顶点段共享内存字节数 */
   uint32_t fragment_shared_size;  /* 编译交回：片元段共享内存字节数 */
   bool has_fragment;              /* 编译交回：有没有片元段 */
   bool vertex_writes_point_size;  /* 编译交回：顶点段是否写点大小 */
};

/* 一次带标记提交的标记数据：入参的数组与结构在提交返回后失效，这里深拷贝记下
 * 供用例读。容量按小量的用例定；超出容量的项与低位序号只记原个数，不记取值。 */
#define D3D12_FAKE_BACKEND_MARKER_BATCHES 8
#define D3D12_FAKE_BACKEND_MARKER_LOWS 16

struct d3d12_fake_backend_marker_batch {
   void *rt_command_list;       /* 建列表时的 D3D12DDI_HRTCOMMANDLIST */
   uint32_t apiseq_high;        /* FirstAPISequenceNumberHigh */
   uint32_t apiseq_low_count;   /* 低位数组的元素个数（原值） */
   uint32_t apiseq_low[D3D12_FAKE_BACKEND_MARKER_LOWS]; /* 复制的前几项 */
};

struct d3d12_fake_backend_markers {
   uint32_t log_type;             /* PAN_WDDM_MARKER_LOG_* */
   uint32_t render_cb_sequence;   /* RenderCBSequence */
   uint32_t batch_count;          /* 原值 */
   uint32_t history_buffer_count; /* 原值 */
   uint32_t batches_recorded;     /* 复制进 batches 的项数 */
   struct d3d12_fake_backend_marker_batch
      batches[D3D12_FAKE_BACKEND_MARKER_BATCHES];
   uint32_t history_buffers_recorded; /* 复制进 history_buffers 的个数 */
   uint32_t history_buffers[D3D12_FAKE_BACKEND_MARKER_BATCHES];
};

/* 队列三项的一次调用：记录调的是哪一项与入参、交回的输出。用例据此核对前端按
 * 次序调了哪几项、传了哪些取值。queue 与 cmdbufs 按不透明指针传递，记录里只存
 * 指针本身，不解引用。 */
struct d3d12_fake_backend_queue_call {
   const char *name;              /* "queue:create"、"queue:destroy"、"queue:submit"，带标记的提交为 "queue:submit_markers" */
   void *h_rt_command_queue;      /* 建队列：运行时命令队列句柄 */
   uint32_t priority;             /* 建队列：优先级（VkQueueGlobalPriorityKHR） */
   void *queue;                   /* 建队列交回的队列；拆队列与提交传进的队列 */
   void *const *cmdbufs;          /* 提交：命令缓冲数组（提交返回后失效） */
   uint32_t count;                /* 提交：命令缓冲条数 */
   void *cmdbuf_values[D3D12_FAKE_BACKEND_QUEUE_CMDBUFS]; /* 提交：数组前几项的原值 */
   uint32_t cmdbuf_values_count;  /* 提交：复制进 cmdbuf_values 的条数 */
   uint32_t init_count;           /* 提交：要初始化的查询池个数 */
   void *init_pool_values[D3D12_FAKE_BACKEND_QUEUE_CMDBUFS]; /* 提交：查询池数组前几项 */
   uint32_t init_pool_values_count; /* 提交：复制进 init_pool_values 的条数 */
   uint64_t point;                /* 提交：交回的信号点 */
   bool has_markers;              /* 提交：这次带了标记数据 */
   struct d3d12_fake_backend_markers markers; /* 提交：标记数据的深拷贝 */
};

/* 绑定一节的一次调用。建立失败时 handle 为空。sets 只在绑定那一项里填写。 */
struct d3d12_fake_backend_bind_call {
   const char *name;       /* "bind:heap_set_create" 等各项的名字 */
   uint32_t set_index;     /* 建立：套号 */
   uint64_t gpu_address;   /* 建立：GPU 地址 */
   void *cpu_address;      /* 建立：CPU 映射 */
   uint32_t desc_count;    /* 建立：描述符个数 */
   void *handle;           /* 建立交回的集合；拆集合传进的集合 */
   void *sets[4];          /* 绑定：四套集合（第 3 套当前恒为空） */
   uint32_t stages;        /* 绑定与推常量：阶段 */
   uint32_t dwords;        /* 推常量：双字个数 */
};

/* 命令一节的一次调用：记录调的是哪一项、全部入参与交回的输出。池、命令缓冲、
 * 查询池、缓冲与着色器按不透明指针传递，data 指向的更新数据不复制（用例在调用
 * 返回之前核对），记录里只存指针本身。掩码是后端表 barrier 项的四个 64 位参数，
 * 用例据此核对前端的常量按原样到达后端。变换反馈三项另记四个槽的句柄、偏移与
 * 大小（绑缓冲）或计数偏移（开始与结束）。 */
struct d3d12_fake_backend_cmd_call {
   const char *name;   /* "cmd:pool_create" 等各项的名字 */
   void *pool;         /* 建池交回的池；复位、拆池与取用传进的池 */
   void *reuse;        /* 取用：复用的命令缓冲句柄 */
   void *cmdbuf;       /* 取用交回的命令缓冲；结束与各录制项传进的命令缓冲 */
   void *dst_buffer;   /* 拷贝：目的缓冲；结果复制与间接派发：目的、参数缓冲 */
   void *src_buffer;   /* 拷贝：源缓冲 */
   uint64_t dst_offset; /* 拷贝：目的偏移 */
   uint64_t src_offset; /* 拷贝：源偏移 */
   uint64_t offset;    /* 更新与填充：缓冲里的偏移；结果复制与间接派发：目的、参数偏移 */
   uint64_t size;      /* 拷贝：长度；更新与填充：大小；建查询池：查询个数 */
   const void *data;   /* 更新：CPU 数据；绑着色器：着色器句柄 */
   /* 更新：CPU 数据前 256 字节的副本与副本的字节数（调用方的数据在录制返返回
    * 后可能已释放，真实现同样在录制时拷走）。 */
   uint8_t data_copy[256];
   uint32_t data_copy_bytes;
   /* 录进这条命令的命令缓冲在哪条队列上交出：queue_submit 成功时，给此前记下、
    * 命令缓冲在这一次提交的数组里、还没有交出队列的各条填上（判写表在哪条队列上
    * 交出用）。没有交出时为空。 */
   void *submit_queue;
   uint32_t value;     /* 填充：四字节图案 */
   uint64_t src_stages; /* 屏障：源阶段掩码 */
   uint64_t src_access; /* 屏障：源访问掩码 */
   uint64_t dst_stages; /* 屏障：目的阶段掩码 */
   uint64_t dst_access; /* 屏障：目的访问掩码 */
   void *query_pool;   /* 主机复位、时间戳、开始与结束、结果复制：查询池 */
   uint32_t first;     /* 主机复位：首查询下标；结果复制：首查询下标 */
   uint32_t count;     /* 主机复位与结果复制：查询个数 */
   uint32_t index;     /* 时间戳、开始与结束：查询下标 */
   uint32_t stream;    /* 开始与结束查询：流输出统计的流号 */
   uint32_t query_kind; /* 建查询池：查询类型（D3D12_QUERY_KIND_*） */
   uint32_t statistics; /* 建查询池：统计位 */
   uint64_t stride;    /* 结果复制：一项结果的字节数 */
   bool precise;       /* 开始查询：精确位 */
   bool reset;         /* 开始查询：先复位这一个槽再开始 */
   uint32_t group[3];  /* 直接派发：三维组数 */
   void *predicate_buffer;  /* 设谓词：谓词缓冲（空句柄表示清掉谓词） */
   uint64_t predicate_offset; /* 设谓词：谓词缓冲里的偏移 */
   bool predicate_cover_meta; /* 设谓词：拷贝、清除与解析经的 meta 是否同样受控 */
   uint32_t forced_sample_count; /* 强制采样数一项：命令缓冲里记下的取值 */
   void *xfb_slots[4];   /* 变换反馈三项：四个槽的缓冲或计数缓冲句柄 */
   uint64_t xfb_offsets[4]; /* 绑缓冲：四个槽的缓冲内偏移；开始与结束：计数偏移 */
   uint64_t xfb_sizes[4]; /* 绑缓冲：四个槽的捕获窗口字节数 */
   /* 改状态的间接派发与间接光追派发：动作参数的缓冲、偏移与步长，状态值的缓冲、
    * 偏移与步长，条数上限，以及补丁表与空视图参数。 */
   void *istat_args_buffer;
   uint64_t istat_args_offset;
   uint32_t istat_args_stride;
   void *istat_buffer;
   uint64_t istat_offset;
   uint32_t istat_stride;
   uint32_t istat_max_count;
   struct d3d12_fake_backend_istat_record istat;
};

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

/* 绘制一节与解析一项的记录条数：一次完整绘制（开通道、清两个矩形、绑顶点
 * 与索引缓冲、设拓扑、设补丁控制点数、视口、裁剪框、混合系数、模板参考值、深度
 * 偏移、写入、两类绘制、间接绘制）约 15 条，纹理拷贝三项各一条，加拒绝与注入失败的重试。上限之外的
 * 调用只计数、不再记录。 */
#define D3D12_FAKE_BACKEND_DRAW_CALLS 40

/* 清除的附件与矩形、顶点缓冲槽、视口与裁剪框在记录里存的前几项条数（渲染
 * 参数的颜色附件同用这个上限；颜色附件最多 8 个槽，逐项核对全部槽位的用例
 * 分几次调用）。 */
#define D3D12_FAKE_BACKEND_DRAW_ITEMS 4

/* 纹理拷贝的一项区域：缓冲与图像之间的拷贝记缓冲一侧的字段与图像一侧的
 * 子资源，图像之间的拷贝记两端的子资源与偏移（dst_* 只在图像之间用）。 */
struct d3d12_fake_backend_copy_region {
   uint64_t buffer_offset;
   uint32_t row_length;
   uint32_t image_height;
   uint32_t aspects;
   uint32_t mip_level;
   uint32_t base_layer;
   uint32_t layer_count;
   int32_t offset[3];
   uint32_t extent[3];
   uint32_t dst_aspects;
   uint32_t dst_mip_level;
   uint32_t dst_base_layer;
   uint32_t dst_layer_count;
   int32_t dst_offset[3];
};

/* 绘制一节与解析一项的一次调用：记调的是哪一项与全部入参。命令缓冲、视图、
 * 缓冲与着色器句柄按不透明指针传递，记录里只存指针本身，不解引用；数组取前
 * D3D12_FAKE_BACKEND_DRAW_ITEMS 项。各字段由对应的那一项填写，其余保持 0。 */
struct d3d12_fake_backend_draw_call {
   const char *name; /* "draw:begin_rendering" 等各项的名字 */
   void *cmdbuf;     /* 各录制项传进的命令缓冲 */
   /* 开通道：渲染参数逐字段。 */
   uint32_t color_count;
   void *color_views[D3D12_FAKE_BACKEND_DRAW_ITEMS];
   uint32_t color_load_ops[D3D12_FAKE_BACKEND_DRAW_ITEMS];
   float color_clears[D3D12_FAKE_BACKEND_DRAW_ITEMS][4];
   void *depth_stencil_view;
   bool depth_attach;
   bool depth_read_only;
   uint32_t depth_load_op;
   float depth_clear;
   bool stencil_attach;
   bool stencil_read_only;
   uint32_t stencil_load_op;
   uint32_t stencil_clear;
   uint32_t area_x; /* 渲染区域：起点与宽高 */
   uint32_t area_y;
   uint32_t area_width;
   uint32_t area_height;
   uint32_t layers;
   /* 清附件：附件的 aspect 位与颜色附件下标、清除值（颜色四个 32 位字按位
    * 存放，深度与模板各一个）与矩形的前几项。 */
   uint32_t attachment_count;
   uint32_t aspects[D3D12_FAKE_BACKEND_DRAW_ITEMS];
   uint32_t clear_slots[D3D12_FAKE_BACKEND_DRAW_ITEMS];
   float clear_colors[D3D12_FAKE_BACKEND_DRAW_ITEMS][4];
   float clear_depths[D3D12_FAKE_BACKEND_DRAW_ITEMS];
   uint32_t clear_stencils[D3D12_FAKE_BACKEND_DRAW_ITEMS];
   uint32_t rect_count;
   uint32_t rects[D3D12_FAKE_BACKEND_DRAW_ITEMS]
                 [6]; /* x、y、宽、高、起始层与层数 */
   /* 整张清颜色图像：图像、布局、四个 32 位清除值与子资源范围（数量与前几项的
    * aspect、mip、级数、起始层、层数）。 */
   void *clear_image;
   uint32_t clear_image_layout;
   uint32_t clear_image_value[4];
   uint32_t clear_image_range_count;
   uint32_t clear_image_range[D3D12_FAKE_BACKEND_DRAW_ITEMS]
                            [5]; /* aspect、mip、级数、起始层、层数 */
   /* 绑顶点缓冲：起点、个数与前几项的四个数组。 */
   uint32_t vb_first;
   uint32_t vb_count;
   void *buffers[D3D12_FAKE_BACKEND_DRAW_ITEMS];
   uint64_t vb_offsets[D3D12_FAKE_BACKEND_DRAW_ITEMS];
   uint64_t vb_sizes[D3D12_FAKE_BACKEND_DRAW_ITEMS];
   uint64_t vb_strides[D3D12_FAKE_BACKEND_DRAW_ITEMS];
   /* 绑索引缓冲。 */
   void *index_buffer;
   uint64_t index_offset;
   uint64_t index_size;
   uint32_t index_type;
   /* 拓扑与图元重启。 */
   uint32_t topology;
   bool restart_enable;
   /* 视口与裁剪框：个数与前几项。 */
   uint32_t viewport_count;
   float viewports[D3D12_FAKE_BACKEND_DRAW_ITEMS]
                  [6]; /* x、y、宽、高、深度下限与上限 */
   uint32_t scissor_count;
   uint32_t scissors[D3D12_FAKE_BACKEND_DRAW_ITEMS][4]; /* x、y、宽、高 */
   /* 绘制一节的视图实例化掩码：开通道（渲染参数）与设图形状态（图形状态）各自
    * 交的那一个。0 表示单视图，与当前实现一致。 */
   uint32_t view_mask;
   uint32_t gfx_view_mask;
   /* 混合系数、深度范围、模板参考值（正反两面）、深度偏移与深度模板写入。深度
    * 偏移记开关与三个值（RSSetDepthBias 与换管线状态后的补设都落到这里）。 */
   float blend_constants[4];
   float depth_bounds_min;
   float depth_bounds_max;
   uint32_t stencil_reference_front;
   uint32_t stencil_reference_back;
   bool depth_bias_enable;
   float depth_bias_constant;
   float depth_bias_clamp;
   float depth_bias_slope;
   bool depth_write_enable;
   uint32_t stencil_write_mask;
   /* 两类绘制：个数（顶点数或索引数）、实例数、首顶点或首索引、顶点偏移
    * （带索引）与首实例。 */
   uint32_t draw_count;
   uint32_t instance_count;
   uint32_t first;
   int32_t vertex_offset;
   uint32_t first_instance;
   /* 网格绘制（DispatchMesh）：三个方向的组数。两种间接网格绘制另记带不带计数、
    * 参数缓冲与偏移、计数缓冲与偏移、条数上限与步长。 */
   uint32_t mesh_group_count[3];
   bool mesh_indirect_counted;
   void *mesh_indirect_buffer;
   uint64_t mesh_indirect_offset;
   void *mesh_indirect_count_buffer;
   uint64_t mesh_indirect_count_offset;
   uint32_t mesh_indirect_max_count;
   uint32_t mesh_indirect_stride;
   /* 绑图形各段：各段着色器的不透明指针（空外壳、域、几何与片元段是合法的，
    * 表示没有该阶段，外壳与域成对）。task_shader 与 mesh_shader 是网格管线的
    * 放大段与网格段，顶点管线两项为空。 */
   void *vertex_shader;
   void *task_shader;
   void *mesh_shader;
   void *hull_shader;
   void *domain_shader;
   void *geometry_shader;
   void *fragment_shader;
   /* 设补丁控制点数：每补丁的控制点个数。 */
   uint32_t patch_control_points;
   /* 设图形状态：摘要指针与几个标量字段（图形管线状态摘要整份按指针核对，
    * 换算处不改它；标量是换算处的输入，供核对到达的摘要是对的）。 */
   const void *gfx_info;
   uint32_t gfx_render_target_count;
   uint32_t gfx_sample_count;
   uint32_t gfx_topology_type;
   bool gfx_has_pixel;
   /* 纹理拷贝三项：区域个数与前几项的区域字段；缓冲与图像句柄按不透明指针
    * 存（缓冲与图像之间只用一个缓冲，图像之间用两个图像）。 */
   uint32_t copy_region_count;
   void *copy_buffer;
   void *copy_src_image;
   void *copy_dst_image;
   struct d3d12_fake_backend_copy_region
      copy_regions[D3D12_FAKE_BACKEND_DRAW_ITEMS];
   /* 解析一项：两个图像、区域（源一侧记在 aspects、mip_level、base_layer、
    * layer_count、offset，目的一侧记在 dst_*，尺寸记在 extent）、两种方式
    * 与转换位。 */
   void *resolve_src_image;
   void *resolve_dst_image;
   struct d3d12_fake_backend_copy_region resolve_region;
   uint32_t resolve_mode;
   uint32_t resolve_stencil_mode;
   uint32_t resolve_flags;
   /* 间接绘制：带索引、参数缓冲与偏移、计数缓冲与偏移（计数缓冲为空表示没有
    * 计数缓冲）、条数上限与步长。 */
   bool indirect_indexed;
   void *indirect_buffer;
   uint64_t indirect_offset;
   void *indirect_count_buffer;
   uint64_t indirect_count_offset;
   uint32_t indirect_max_count;
   uint32_t indirect_stride;
   /* 改写属性格式与字节偏移：位置号掩码与按位置号下标的 32 个 VkFormat 取值
    * （后端表按 32 位无符号整数传，照记）及 32 个字节偏移。 */
   uint32_t vaf_location_mask;
   uint32_t vaf_formats[32];
   uint32_t vaf_offsets[32];
   /* 改状态的间接绘制：带索引、参数缓冲与偏移、步长、动作偏移、条数上限、计数
    * 缓冲与偏移，以及补丁表与空视图参数。 */
   bool istat_indexed;
   void *istat_buffer;
   uint64_t istat_offset;
   uint32_t istat_stride;
   uint32_t istat_action_offset;
   uint32_t istat_max_count;
   void *istat_count_buffer;
   uint64_t istat_count_offset;
   struct d3d12_fake_backend_istat_record istat;
};

/* 装上假表并把记录与失败注入清零。用例在建设备之前调用一次。 */
void
d3d12_fake_backend_install(void);

/* 只把记录与失败注入清零，假表保持装着。 */
void
d3d12_fake_backend_reset(void);

/* 只清步骤、命令与绘制三张调用记录（上限分别是 D3D12_FAKE_BACKEND_STEPS、
 * D3D12_FAKE_BACKEND_CMD_CALLS 与 D3D12_FAKE_BACKEND_DRAW_CALLS），失败注入、
 * 提交点与已完成点保持不变：长用例在核次序之前用它腾出记录。 */
void
d3d12_fake_backend_clear_steps(void);

/* 让第 step 步返回 hr（HRESULT 取值），其余各步仍然建成；step 为 -1 时五步都建成。
 * 失败注入只影响建立那一次调用，不改记录：失败那一步也记一条，用例按记录核对停在
 * 何处。本头不引入 windows.h，返回值按 long 传入。 */
void
d3d12_fake_backend_fail_step(int step, long hr);

/* 让内存导入（"memory:import"）返回 hr 且不交回任何输出，模拟 PanVK 在 BO 被
 * kmod 接管之前失败（out_allocation_owned 为假）。传 S_OK（0）恢复成功路径。
 * 导入失败时前端应调核心层 pfnDeallocateCb 释放分配，记录里能看到那一笔。 */
void
d3d12_fake_backend_fail_memory_import(long hr);

/* 让按给定地址导入（"memory:import_at"）返回 hr 且不交回任何输出，模拟 PanVK
 * 取不到给定的 GPU 地址（地址已被占用、跨预留范围、不在设备的地址堆里）；
 * out_allocation_owned 回假，前端应拆掉分配。传 S_OK（0）恢复成功路径。 */
void
d3d12_fake_backend_fail_memory_import_at(long hr);

/* 让映射（"memory:map"）返回 hr 且不交回指针。传 S_OK（0）恢复成功路径。 */
void
d3d12_fake_backend_fail_memory_map(long hr);

/* 让打开（"memory:open"）返回 hr 且不交回任何输出，模拟 PanVK 借来的 BO 导入失败。
 * 传 S_OK（0）恢复成功路径。 */
void
d3d12_fake_backend_fail_memory_open(long hr);

/* 成功导入时交回的分配管理权。缺省为真：kmod 持有，销毁时前端不调
 * pfnDeallocateCb。传假时前端在释放内存对象之后调 pfnDeallocateCb。 */
void
d3d12_fake_backend_set_import_owned(bool owned);

/* 可写映射。缺省关闭：导入交回同一个内存对象与同一个地址，映射交回一段 1 MiB、
 * 页属性为 PAGE_READONLY 的全 0 内存（其后是只保留、不提交的地址），可以读，写入或
 * 越过 1 MiB 即访问违例；被测代码会写映射内存（例如把内嵌堆清零）的用例必须先打开
 * 本项。打开时每次导入交回不同的内存对象，地址从 0x102000000 起按导入字节数递增，映射交回一块按导入字节数清零的内存；释放内存对象时一并释放这块内存。 */
void
d3d12_fake_backend_set_writable_mapping(int on);

/* 可写映射首次分配的内存里的填充值。缺省 0：映射交回全 0 的内存，与 calloc
 * 的结果逐字节相同。传非 0 值（例如 0xCD）时这块内存按该值填满，调用方不清零
 * 就读到它；用例据此核对清零确实执行过。d3d12_fake_backend_reset 恢复 0。 */
void
d3d12_fake_backend_set_map_fill(unsigned char byte);

/* 让建缓冲（"buffer:create"）返回 hr 且不交回任何输出，模拟 PanVK 在堆的内存
 * 对象上建缓冲失败。传 S_OK（0）恢复成功路径。 */
void
d3d12_fake_backend_fail_buffer_create(long hr);

/* 让从现在起第 call_index 次（从 0 数）收回（"memory:reclaim"）返回 E_FAIL，模拟
 * kmod 清不掉某一块 BO 的已让出位；其余收回仍然成功。传 -1 取消。复位同样取消。 */
void
d3d12_fake_backend_fail_memory_reclaim_at(int call_index);

/* 让编译（"shader:compile"）返回 hr 且不交回任何输出，模拟 PanVK 编译失败。传
 * S_OK（0）恢复成功路径。编译成功时交回的取值：二进制 4096 字节、工作组 8×8×1、
 * 共享内存 1024 字节；着色器对象是一个哨兵指针。 */
void
d3d12_fake_backend_fail_shader_compile(long hr);

/* 下一次编译（"shader:compile"）进入时先调一次 hook(arg)，之后自动清除。用例在钩子
 * 里再取同一份内部着色器，模拟"别的线程在本线程编译期间先编好并登记"。
 * d3d12_fake_backend_reset 清除钩子。 */
void
d3d12_fake_backend_set_shader_compile_hook(void (*hook)(void *arg), void *arg);

/* 换掉编译成功时交回的工作组三维与共享内存字节数，用于在管线状态层触发上限
 * 拒绝；二进制字节数不变。d3d12_fake_backend_reset 恢复缺省的 8×8×1 与 1024
 * 字节。 */
void
d3d12_fake_backend_set_shader_compile_result(uint32_t workgroup_x,
                                             uint32_t workgroup_y,
                                             uint32_t workgroup_z,
                                             uint32_t shared_size);

/* 让图形编译（"gfx_shader:compile"）返回 hr 且不交回任何输出，模拟 PanVK 编译
 * 两段失败。传 S_OK（0）恢复成功路径。 */
void
d3d12_fake_backend_fail_gfx_shader_compile(long hr);

/* 换掉图形编译成功时交回的两段字节数、共享内存与顶点段是否写点大小。
 * d3d12_fake_backend_reset 恢复上面四个常量与假。 */
void
d3d12_fake_backend_set_gfx_shader_compile_result(uint32_t vertex_binary_size,
                                                 uint32_t fragment_binary_size,
                                                 uint32_t vertex_shared_size,
                                                 uint32_t fragment_shared_size,
                                                 bool vertex_writes_point_size);

/* 换掉图形编译交回的片元段五项摘要：写深度、写模板、写覆盖、按采样执行、显式
 * 提前深度测试。没有片元段时这五项由编译入口按假交回，与这里无关。
 * d3d12_fake_backend_reset 恢复全假。 */
void
d3d12_fake_backend_set_gfx_fragment_summary(bool writes_depth,
                                           bool writes_stencil,
                                           bool writes_coverage,
                                           bool sample_shading,
                                           bool early_fragment_tests);

/* 换掉图形编译交回的写内存三项与编译所用设备的写内存特性：顶点段是否写内存、
 * 顶点段是否多编了软件变体、设备是否启用 vertexPipelineStoresAndAtomics、片元段
 * 是否写内存。没有片元段时片元段一位由编译入口按假交回，与这里无关。
 * d3d12_fake_backend_reset 恢复三项假与特性真（正常设备上 PanVK 报这一项）。 */
void
d3d12_fake_backend_set_gfx_vertex_summary(bool writes_memory,
                                          bool software_variant,
                                          bool stores_and_atomics,
                                          bool fragment_writes_memory);

/* 图形着色器两项的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的
 * 调用，与 d3d12_fake_backend_step_count 一样只计数、不再记录。 */
int
d3d12_fake_backend_gfx_shader_call_count(void);

const struct d3d12_fake_backend_gfx_shader_call *
d3d12_fake_backend_gfx_shader_call(int i);

/* 着色器注释用的一段：按段散列找到这一段，交回给定统计与反汇编。统计名与值
 * 原文交给 sink；assembly 为 NULL 表示这一段没留反汇编。 */
#define D3D12_FAKE_BACKEND_COMMENT_STATS 8
#define D3D12_FAKE_BACKEND_COMMENT_STAGES 5
struct d3d12_fake_backend_comment_stat {
   const char *name;
   const char *value;
};
struct d3d12_fake_backend_comment_stage {
   uint64_t hash;
   unsigned stat_count;
   const struct d3d12_fake_backend_comment_stat *stats;
   const char *assembly;
};

/* 管线状态描述一项（后端表的 pipeline_describe）的一次调用记录：段数与各段的
 * 名字、散列（复制名字的前 15 字节）。 */
#define D3D12_FAKE_BACKEND_COMMENT_CALLS 8
struct d3d12_fake_backend_comment_call {
   const char *name;     /* "pipeline:describe" */
   void *pipeline;       /* 前端交下的段表指针 */
   unsigned stage_count;
   char stage_names[D3D12_FAKE_BACKEND_COMMENT_STAGES][16];
   uint64_t stage_hashes[D3D12_FAKE_BACKEND_COMMENT_STAGES];
   unsigned stat_count;  /* 交回 sink 的统计项数 */
   unsigned assembly_count; /* 交回 sink 的反汇编次数（每段一次） */
};

/* 设置描述一项逐段交回的内容。stages 按散列查（不看次序），count 不超过
 * D3D12_FAKE_BACKEND_COMMENT_STAGES；传 NULL 或 0 清空（每段只交回段名与散列，
 * 没有统计、反汇编为空）。d3d12_fake_backend_reset 同样清空。 */
void
d3d12_fake_backend_set_shader_comment(
   const struct d3d12_fake_backend_comment_stage *stages, unsigned count);

/* 描述一项的调用条数与第 i 条记录；越界返回 NULL。 */
int
d3d12_fake_backend_comment_call_count(void);

const struct d3d12_fake_backend_comment_call *
d3d12_fake_backend_comment_call(int i);

/* 让建队列（"queue:create"）返回 hr 且不交回队列。传 S_OK（0）恢复成功路径。 */
void
d3d12_fake_backend_fail_queue_create(long hr);

/* 让提交（"queue:submit"）返回 hr 且不交回信号点。传 S_OK（0）恢复成功路径。 */
void
d3d12_fake_backend_fail_queue_submit(long hr);

/* 让拆队列（"queue:destroy"）返回 hr。传 S_OK（0）恢复成功路径。拆队列仍然记一条
 * 调用记录，并记下本次的 skip_wait。 */
void
d3d12_fake_backend_set_queue_destroy_hr(long hr);

/* 最近一次拆队列收到的 skip_wait。还没拆过队列时为假；d3d12_fake_backend_reset
 * 同样恢复为假。 */
bool
d3d12_fake_backend_last_queue_destroy_skip_wait(void);

/* 设备丢失一项（后端表的 device_lost）返回 lost。缺省回假：设备没有移除。
 * d3d12_fake_backend_reset 恢复假。 */
void
d3d12_fake_backend_set_device_lost(bool lost);

/* 让时间戳一项（后端表的 timestamp_info）返回假且不交回两项。传 false 恢复成功
 * 路径。取不到时前端仍须建成队列，只在建成行里写 0 并写一行原因。 */
void
d3d12_fake_backend_fail_timestamp_info(bool fail);

/* 让第 nth 次 heap_set_create 返回 hr，且不交回集合。nth 从 1 起。nth 为 0
 * 时，hr 不是 S_OK 则每一次建立都失败。传 S_OK 恢复成功路径。失败的那一次
 * 也记入调用记录，handle 为空。 */
void
d3d12_fake_backend_fail_heap_set_create(int nth, long hr);

/* 让建命令池（"cmd:pool_create"）返回 hr 且不交回池。传 S_OK（0）恢复成功路径。 */
void
d3d12_fake_backend_fail_cmd_pool_create(long hr);

/* 让取用命令缓冲（"cmd:cmdbuf_acquire"）返回 hr 且不交回命令缓冲。传 S_OK（0）
 * 恢复成功路径。 */
void
d3d12_fake_backend_fail_cmdbuf_acquire(long hr);

/* 让屏障（"cmd:barrier"）返回 hr。传 S_OK（0）恢复成功路径。失败的那一次也记入
 * 调用记录（掩码仍然记下）。 */
void
d3d12_fake_backend_fail_cmd_barrier(long hr);

/* 让建查询池（"cmd:query_pool_create"）返回 hr 且不交回池。传 S_OK（0）恢复
 * 成功路径。 */
void
d3d12_fake_backend_fail_query_pool_create(long hr);

/* 让主机复位查询池（"cmd:query_pool_reset"）返回 hr。传 S_OK（0）恢复成功
 * 路径。 */
void
d3d12_fake_backend_fail_query_pool_reset(long hr);

/* 让开始查询（"cmd:begin_query"）返回 hr，记录照记。传 S_OK（0）恢复成功
 * 路径。 */
void
d3d12_fake_backend_fail_cmd_begin_query(long hr);

/* 让结束查询（"cmd:end_query"）返回 hr，记录照记。传 S_OK（0）恢复成功
 * 路径。 */
void
d3d12_fake_backend_fail_cmd_end_query(long hr);

/* 让设谓词（"cmd:set_predicate"）返回 hr，记录照记。传 S_OK（0）恢复成功
 * 路径。 */
void
d3d12_fake_backend_fail_cmd_set_predicate(long hr);

/* 让变换反馈三项（"cmd:bind_xfb_buffers"、"cmd:begin_xfb"、"cmd:end_xfb"）各自
 * 返回 hr，记录照记。传 S_OK（0）恢复成功路径。 */
void
d3d12_fake_backend_fail_cmd_bind_xfb_buffers(long hr);

void
d3d12_fake_backend_fail_cmd_begin_xfb(long hr);

void
d3d12_fake_backend_fail_cmd_end_xfb(long hr);

/* 记录下来的调用条数与第 i 条的名字（"kmod:create"、"instance:destroy"、
 * "reserve" 等）；越界返回 NULL。 */
int
d3d12_fake_backend_step_count(void);

const char *
d3d12_fake_backend_step(int i);

/* 交下来的保留地址范围条数与第 i 条的两个字段。 */
int
d3d12_fake_backend_reserve_count(void);

void
d3d12_fake_backend_reserve(int i, uint64_t *address, uint64_t *size);

/* 内存一节的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用，
 * 与 d3d12_fake_backend_step_count 一样只计数不记录。 */
int
d3d12_fake_backend_memory_call_count(void);

const struct d3d12_fake_backend_memory_call *
d3d12_fake_backend_memory_call(int i);

/* 分配日志属主一项的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的
 * 调用。这一项不进内存一节的调用记录与步骤表。 */
int
d3d12_fake_backend_owner_call_count(void);

const struct d3d12_fake_backend_owner_call *
d3d12_fake_backend_owner_call(int i);

/* 着色器四项的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用，
 * 与 d3d12_fake_backend_step_count 一样只计数不记录。 */
int
d3d12_fake_backend_shader_call_count(void);

const struct d3d12_fake_backend_shader_call *
d3d12_fake_backend_shader_call(int i);

/* 队列三项的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用，
 * 与 d3d12_fake_backend_step_count 一样只计数不记录。 */
int
d3d12_fake_backend_queue_call_count(void);

const struct d3d12_fake_backend_queue_call *
d3d12_fake_backend_queue_call(int i);

/* 时间戳一项被调用的次数。它不记进队列调用记录：那三项的次序与条数由建拆与提交
 * 的用例逐条核对，时间戳只回答"前端有没有读"。 */
int
d3d12_fake_backend_timestamp_call_count(void);

/* 绑定一节的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_backend_bind_call_count(void);

const struct d3d12_fake_backend_bind_call *
d3d12_fake_backend_bind_call(int i);

/* 命令一节的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用，
 * 与 d3d12_fake_backend_step_count 一样只计数不记录。 */
int
d3d12_fake_backend_cmd_call_count(void);

const struct d3d12_fake_backend_cmd_call *
d3d12_fake_backend_cmd_call(int i);

/* 强制采样数一项最后一次收下的取值（cmd_set_forced_sample_count）。还没有调用过时
 * 为 0；命令一节的用例据此核对绘制前下发的取值，不必逐条翻记录。 */
uint32_t
d3d12_fake_backend_last_forced_sample_count(void);

/* 假表本身（与 d3d12_device_backend 同型）。命令一节还没有全部有前端对象可以
 * 经设备创建入口走全程（时间戳与派发各归对应模块），
 * 用例直接取表逐项调用，核对参数与失败注入；纹理一节的用例同样取表直接调用
 * （不经建设备）。安装它给 pfnCreateDevice 的用例仍走
 * d3d12_fake_backend_install。 */
const struct d3d12_device_backend *
d3d12_fake_backend_table(void);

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
 * d3d12_fake_backend.c 的注释）。d3d12_fake_backend_reset 同样恢复。 */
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

/* 让开通道（"draw:begin_rendering"）返回 hr，模拟 PanVK 一侧开通道失败（后端
 * 失败时列表进出错态的用例用）。传 S_OK（0）恢复成功路径。失败的那一次也
 * 记入调用记录。 */
void
d3d12_fake_backend_fail_cmd_begin_rendering(long hr);

/* 让纹理拷贝三项（"draw:copy_image_to_buffer"、"draw:copy_buffer_to_image"、
 * "draw:copy_image"）各返回 hr，模拟 PanVK 一侧的拷贝失败。传 S_OK（0）恢复
 * 成功路径。失败的那一次也记入调用记录。 */
void
d3d12_fake_backend_fail_cmd_copy_image_to_buffer(long hr);

void
d3d12_fake_backend_fail_cmd_copy_buffer_to_image(long hr);

void
d3d12_fake_backend_fail_cmd_copy_image(long hr);

/* 让解析（"draw:resolve_image"）返回 hr。传 S_OK（0）恢复成功路径。失败的
 * 那一次也记入调用记录。 */
void
d3d12_fake_backend_fail_cmd_resolve_image(long hr);

/* 让间接绘制（"draw:draw_indirect"）返回 hr。传 S_OK（0）恢复成功路径。失败
 * 的那一次也记入调用记录。 */
void
d3d12_fake_backend_fail_cmd_draw_indirect(long hr);

/* 让改状态的间接绘制（"draw:draw_indirect_state"）返回 hr。传 S_OK（0）恢复成功
 * 路径。失败的那一次也记入调用记录（全部入参与补丁表照记）。 */
void
d3d12_fake_backend_fail_cmd_draw_indirect_state(long hr);

/* 让改状态的间接网格绘制（"draw:draw_mesh_indirect_state"）返回 hr。传 S_OK（0）
 * 恢复成功路径。失败的那一次也记入调用记录。 */
void
d3d12_fake_backend_fail_cmd_draw_mesh_indirect_state(long hr);

/* 让绑图形各段（"draw:bind_gfx_shaders"）在先成功 ok_calls 次之后返回 hr（逐视图
 * 展开换视图失败的用例用）。传 S_OK（0）恢复成功路径。失败的那一次也记入调用
 * 记录。 */
void
d3d12_fake_backend_fail_cmd_bind_gfx_shaders(int ok_calls, long hr);

/* 让改状态的间接派发（"cmd:dispatch_indirect_state"）返回 hr。传 S_OK（0）恢复
 * 成功路径。失败的那一次也记入调用记录。 */
void
d3d12_fake_backend_fail_cmd_dispatch_indirect_state(long hr);

/* 让改状态的间接光追派发（"cmd:trace_rays_indirect_state"）返回 hr。传 S_OK（0）
 * 恢复成功路径。失败的那一次也记入调用记录。 */
void
d3d12_fake_backend_fail_cmd_trace_rays_indirect_state(long hr);

/* 让改写属性格式（"draw:set_vertex_attribute_formats"）返回 hr。传 S_OK（0）
 * 恢复成功路径。失败的那一次也记入调用记录。 */
void
d3d12_fake_backend_fail_cmd_set_vertex_attribute_formats(long hr);

/* 让设补丁控制点数（"draw:set_patch_control_points"）返回 hr。传 S_OK（0）恢复
 * 成功路径。失败的那一次也记入调用记录（个数照记）。 */
void
d3d12_fake_backend_fail_cmd_set_patch_control_points(long hr);

/* 建内部逻辑设备时交出的设备级全零顶点缓冲哨兵指针（独立于 fake_buffer_create，
 * 不计入内存调用记录）。用例据此核对未绑定槽与零绑定收到的是这块全零缓冲。 */
void *
d3d12_fake_backend_zero_vertex_buffer(void);

/* 全零顶点缓冲那一步取到的 GPU 地址；还没建时返回 0。假后端把地址分配器模拟成
 * "从几个候选起点里挑第一个不落在已预留窗口里的"：预留先占住的窗口，零顶点缓冲
 * 不会再去用，据此核对它排在预留之后。 */
uint64_t
d3d12_fake_backend_zero_vertex_buffer_address(void);

/* 让建全零顶点缓冲的那一步失败并返回 hr（写一行原因、不留下全零缓冲）。传
 * S_OK（0）恢复成功路径；d3d12_fake_backend_reset 同样恢复。 */
void
d3d12_fake_backend_fail_zero_vertex_buffer_create(long hr);

/* 绘制一节与解析一项的调用条数与第 i 条记录；越界返回 NULL。条数含超出
 * 记录上限的调用。 */
int
d3d12_fake_backend_draw_call_count(void);

const struct d3d12_fake_backend_draw_call *
d3d12_fake_backend_draw_call(int i);

/* 呈现一项（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/）：取队列的运行时上下文与
 * 硬件队列。记录条数之外只计数。 */
#define D3D12_FAKE_BACKEND_PRESENT_CALLS 8

/* 缺省交回的两个句柄：都非 0 且互不相同，并且都不是调用方交下的队列指针，用例据
 * 此判前端把后端交回的值原样转交。运行时上下文取一个 64 位哨兵，指针宽度上
 * 截断就看得出来。 */
#define D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT                                 \
   ((void *)(uintptr_t)0x1a2b3c4d5e6f7788ull)
#define D3D12_FAKE_BACKEND_PRESENT_HW_QUEUE 0x0000000badc0ffeeull

/* 一次呈现句柄调用的记录：记交下来的队列与交回的三项。失败注入时 returned 为
 * 假、三项按真实后端的做法清零。 */
struct d3d12_fake_backend_present_call {
   const char *name;      /* "present:queue_handles" */
   void *queue;           /* 交下来的队列（不透明指针，不解引用） */
   void *rt_context;      /* 交回的运行时上下文 HANDLE */
   uint64_t hw_queue;     /* 交回的硬件队列句柄；没有时为 0 */
   bool has_hw_queue;     /* 交回的"有没有硬件队列" */
   bool returned;         /* 这一次查询运行完了没有 */
};

/* 换掉交回的两项句柄与 has_hw_queue。缺省取上面的常量与真；d3d12_fake_backend_reset
 * 恢复缺省值。 */
void
d3d12_fake_backend_set_present_handles(void *rt_context, uint64_t hw_queue,
                                       bool has_hw_queue);

/* 让取句柄返回 hr 且三项都清零，模拟 PanVK 一侧判参数不合法。传 S_OK（0）恢复
 * 成功路径。失败的那一次也记入调用记录，returned 为假。 */
void
d3d12_fake_backend_fail_present_handles(long hr);

/* Blt 呈现的拷贝模板登记（后端表的 present_blt_register）：hr 为失败码时登记回
 * 它，*out_nt 写 nt；传 S_OK 恢复成功。d3d12_fake_backend_reset 恢复成功。 */
void
d3d12_fake_backend_fail_present_blt_register(long hr, uint32_t nt);

/* 登记一项的调用次数（含失败的）。 */
int
d3d12_fake_backend_present_blt_register_calls(void);

/* 提交点是否完成（后端表的 queue_point_done）：不大于 point 的点返回 S_OK，更大的
 * 返回 S_FALSE。缺省 UINT64_MAX（都已完成）；d3d12_fake_backend_reset 恢复缺省。 */
void
d3d12_fake_backend_set_completed_point(uint64_t point);

/* 让 queue_point_done 对任何点都返回 hr（例如 DXGI_ERROR_DEVICE_REMOVED 或 E_FAIL）；
 * 传 S_OK 恢复按已完成点回答。d3d12_fake_backend_reset 恢复。 */
void
d3d12_fake_backend_set_queue_point_done_hr(long hr);

/* queue_point_done 的调用次数。 */
int
d3d12_fake_backend_queue_point_done_calls(void);

/* 接下来 count 次 queue_point_done 不论点是多少都返回 S_FALSE，之后照
 * d3d12_fake_backend_set_completed_point 回答（模拟"这一次查时还没完成、下一次查
 * 时已完成"）。d3d12_fake_backend_reset 清零。 */
void
d3d12_fake_backend_set_point_pending_queries(int count);

/* 最后一次 queue_point_done 收到的队列与点；没有调用过时写 NULL 与 0。 */
void
d3d12_fake_backend_last_point_done(void **out_queue, uint64_t *out_point);

/* 跨队列 GPU 等待（后端表的 queue_gpu_wait_queue）的一次调用：本队列、等的
 * 队列与点，调用前后的 *inout_point 与返回码。point 为 0 与参数不合的调用不记。
 * 记录上限之外只计数。 */
#define D3D12_FAKE_BACKEND_GPU_WAIT_CALLS 16

struct d3d12_fake_backend_gpu_wait_call {
   void *queue;
   void *other;
   uint64_t point;
   uint64_t point_before;
   uint64_t point_after;
   long hr;
};

/* 调用条数（含上限之外的）与第 i 条记录；越界返回 NULL。每次调用也记进步骤表，
 * 名字是 "queue:gpu_wait_queue"。d3d12_fake_backend_reset 清零。 */
int
d3d12_fake_backend_gpu_wait_call_count(void);

const struct d3d12_fake_backend_gpu_wait_call *
d3d12_fake_backend_gpu_wait_call(int i);

/* 让此后每次跨队列 GPU 等待都返回 hr、*inout_point 不变；传 S_OK 恢复成功路径。
 * d3d12_fake_backend_reset 恢复。 */
void
d3d12_fake_backend_fail_gpu_wait_queue(long hr);

/* 建队列交回的哨兵：distinct 为真时按建立次序轮流交回 4 个不同的哨兵，为假时
 * 每次交回同一个（缺省）。d3d12_fake_backend_reset 恢复缺省。 */
void
d3d12_fake_backend_set_distinct_queues(bool distinct);

/* 各队列不同时，已拆的哨兵收到 queue_point_done 的次数（每次返回 E_FAIL）：前端
 * 访问了已释放的队列。d3d12_fake_backend_reset 与
 * d3d12_fake_backend_set_distinct_queues 清零。 */
int
d3d12_fake_backend_gone_queue_point_done_calls(void);

/* 呈现一项的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_backend_present_call_count(void);

const struct d3d12_fake_backend_present_call *
d3d12_fake_backend_present_call(int i);

/* 呈现一节的 blit 一项（模块文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/ 的 Blt 一节）：记下
 * 每次调用交下来的两个图像、区域个数、过滤方式与前几项区域字段。上限之外的调用
 * 只计数。 */
#define D3D12_FAKE_BACKEND_BLIT_CALLS 8
#define D3D12_FAKE_BACKEND_BLIT_REGIONS 4

/* 一次 blit 区域：两端的子资源与矩形角点，逐字段对应前端的
 * struct d3d12_present_image_blit。 */
struct d3d12_fake_backend_blit_region {
   uint32_t src_aspects;
   uint32_t src_mip_level;
   uint32_t src_base_layer;
   uint32_t src_layer_count;
   int32_t src_rect[2][3]; /* 源矩形的起点与终点：x、y、z */
   uint32_t dst_aspects;
   uint32_t dst_mip_level;
   uint32_t dst_base_layer;
   uint32_t dst_layer_count;
   int32_t dst_rect[2][3]; /* 目的矩形的起点与终点：x、y、z */
};

/* 一次 blit 调用的记录。图像句柄按不透明指针存，不解引用；区域取前
 * D3D12_FAKE_BACKEND_BLIT_REGIONS 项。 */
struct d3d12_fake_backend_blit_call {
   const char *name; /* "present:blit_image" */
   void *cmdbuf;
   void *src_image;
   void *dst_image;
   uint32_t region_count;
   uint32_t filter; /* 前端交下的 VkFilter 原值 */
   struct d3d12_fake_backend_blit_region
      regions[D3D12_FAKE_BACKEND_BLIT_REGIONS];
};

/* 让 blit（"present:blit_image"）返回 hr，模拟 PanVK 一侧判参数不合法。传
 * S_OK（0）恢复成功路径。失败的那一次也记入调用记录。 */
void
d3d12_fake_backend_fail_blit_image(long hr);

/* blit 一项的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_backend_blit_call_count(void);

const struct d3d12_fake_backend_blit_call *
d3d12_fake_backend_blit_call(int i);

/* 视频子表两项（map32 与 unmap32）的记录条数。上限之外的调用只计数。 */
#define D3D12_FAKE_BACKEND_VIDEO_CALLS 16

/* map32 缺省交回的地址：按成功映射的次序从 0x10000000 起每次加 0x100000，用例
 * 据此核对每个堆第一次映射得到的地址；用例可用
 * d3d12_fake_backend_set_video_map32_va 换成固定值（越界用例用 0xFFFF0000）。 */
#define D3D12_FAKE_BACKEND_VIDEO_VA32_BASE 0x10000000ull
#define D3D12_FAKE_BACKEND_VIDEO_VA32_STEP 0x100000ull

/* 视频子表的一次调用：记调的是哪一项、分配句柄与字节数，以及 map32 交回（或
 * unmap32 传进）的地址。用例据此核对映射只做一次、地址与字节数与映射时相同。 */
struct d3d12_fake_backend_video_call {
   const char *name;      /* "video:map32" 或 "video:unmap32" */
   uint32_t h_allocation; /* map32：分配句柄 */
   uint64_t bytes;        /* 两项：字节数 */
   uint64_t va32;         /* map32 交回的地址；unmap32 传进的地址 */
   bool returned;         /* map32：这一次是否成功 */
};

/* 让第 nth 次 map32 返回 hr 且不交回地址（nth 从 1 起按调用次序计，含失败的
 * 这次）；nth 为负数时每一次都失败。传 0（或 hr 为 S_OK）恢复成功路径。失败的
 * 那一次也记入调用记录，returned 为假。 */
void
d3d12_fake_backend_fail_video_map32(int nth, long hr);

/* 换掉 map32 交回的地址（0 恢复按次序递增的缺省值）；d3d12_fake_backend_reset
 * 同样恢复。 */
void
d3d12_fake_backend_set_video_map32_va(uint64_t va);

/* 视频子表的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_backend_video_call_count(void);

const struct d3d12_fake_backend_video_call *
d3d12_fake_backend_video_call(int i);

/* 视频子表的上下文组三项（建组、拆组与只读查询）。建组按计划模拟每一步（每个
 * 视频上下文、三条栅栏、伴随队列），可让第 n 步失败（n 从 1 起，按上下文、栅栏、
 * 伴随队列的次序数）；失败时把已建的步骤按相反次序记为拆除，成功建出的组在拆时
 * 同样记拆除。用例按建拆次数配对核对没有残留。计划原样记下，用例与纯函数算出的
 * 计划逐项对照；group_info 交回假的上下文句柄、节点序与单元号，伴随队列是一个
 * 哨兵指针。 */
#define D3D12_FAKE_BACKEND_GROUP_CALLS 16

struct d3d12_fake_backend_group_call {
   const char *name;                   /* "video:group_create" 或 "_destroy" */
   struct d3d12_video_group_plan plan; /* 建组收到的计划；拆组时为那一组的计划 */
   uint32_t priority;                  /* 建组收到的优先级 */
   void *group;                        /* 建组交回的组；拆组收到的组 */
   bool skip_wait;                     /* 拆组收到的 skip_wait */
   bool returned;                      /* 建组是否成功 */
};

/* 假后端按步骤记的建拆次数：上下文、栅栏、伴随队列与 W 专用队列。 */
struct d3d12_fake_backend_group_stats {
   uint32_t context_creates;
   uint32_t context_destroys;
   uint32_t fence_creates;
   uint32_t fence_destroys;
   uint32_t companion_creates;
   uint32_t companion_destroys;
   uint32_t worker_queue_creates;
   uint32_t worker_queue_destroys;
};

/* 让建组在第 nth_step 步失败（从 1 起；0 取消），失败返回 hr。步骤按上下文、三条
 * 栅栏、伴随队列、W 专用队列的次序数。hr 为 S_OK 时不注入。 */
void
d3d12_fake_backend_fail_group_create(int nth_step, long hr);

/* 延后段 CPU 等的失败注入：非 0 时 group_cpu_wait 直接回它（例如
 * DXGI_ERROR_WAIT_TIMEOUT）。传 S_OK 恢复成功路径。 */
void
d3d12_fake_backend_fail_group_cpu_wait(long hr);

/* 上下文组三项的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_backend_group_call_count(void);

const struct d3d12_fake_backend_group_call *
d3d12_fake_backend_group_call(int i);

/* 假后端按步骤记的建拆次数；指针指向静态结构，下一次调用会覆盖。 */
const struct d3d12_fake_backend_group_stats *
d3d12_fake_backend_group_stats(void);

/* 建组时交回的伴随队列指针（按组指针找回）；group 不是本假后端建出的组时返回
 * NULL。用例据此核对前端把伴随队列当成了队列的后端队列。 */
void *
d3d12_fake_backend_group_companion(void *group);

/* 视频子表执行器用的五项（写表提交、GPU 等与信号、读组栅栏、一段伴随段）：按
 * 调用次序各记一条操作串，用例逐条比对。串的写法：
 *   `MAIN signal P=1`、`AUX wait P>=1`、`AUX submit`、`MAIN wait AUX>=100`、
 *   `COMPANION wait P>=1`、`COMPANION submit 1`、`COMPANION signal Q=1`、
 *   `MAIN wait Q>=1`。
 * 栅栏名 P、X、Q 是三条组栅栏，角色的作业栅栏写角色名。group_submit 交回可设的
 * 作业值（缺省 D3D12_FAKE_BACKEND_VIDEO_JOB_FENCE），group_fence_read 交回该组
 * 栅栏最后一次信号的值。上限之外的调用只计数。
 *
 * 延后段的四项（CPU 信号、CPU 等、暂存块）另记 CPU 信号与等待两条操作串
 * （`cpu signal X=1`、`cpu wait SHADOW_MAIN>=100`）；CPU 等真的等到值或超时，因此
 * 多线程用例可以靠它同步。暂存块交回一块静态缓冲，不记操作串。
 *
 * W 专用队列的两项另记两条操作串（`WORKER submit 1`、`WORKER wait point>=1`）；
 * 点从 1 起每次加 1，等待立即回成功（假后端不模拟执行）。 */
#define D3D12_FAKE_BACKEND_VIDEO_OPS 128
#define D3D12_FAKE_BACKEND_VIDEO_OP_CHARS 48
#define D3D12_FAKE_BACKEND_VIDEO_JOB_FENCE 100ull

/* 假暂存块的字节数与交回的 GPU 地址：16 格 × 4 KiB，与暂存块的常量一致。 */
#define D3D12_FAKE_BACKEND_VIDEO_SCRATCH (16u * 4096u)
#define D3D12_FAKE_BACKEND_VIDEO_SCRATCH_VA 0x30000000ull

/* 换掉 group_submit 交回的作业值；d3d12_fake_backend_reset 恢复缺省值。 */
void
d3d12_fake_backend_set_video_job_fence(uint64_t value);

/* 换掉或读取一条组栅栏的当前值（模拟伴随队列的 GPU 信号与拆队列时的排空）。
 * d3d12_fake_backend_reset 把三条组栅栏都恢复成 0。which_fence 不是组栅栏时
 * 设置无效、读取返回 0。 */
void
d3d12_fake_backend_set_video_group_fence(
   enum d3d12_video_fence_select which_fence, uint64_t value);

uint64_t
d3d12_fake_backend_video_group_fence(
   enum d3d12_video_fence_select which_fence);

/* 等工作线程用：操作串与栅栏值的变化计数，以及等它离开 seen。用法是先取计数、
 * 再查条件，条件不满足时调 d3d12_fake_backend_video_wait_change(计数, 上限)，
 * 醒来后重新取计数再查。计数变化（返回 1）或等满 timeout_ms（返回 0）时返回。
 * 查条件之后才发生的变化不会漏掉：那次变化已让计数离开 seen。 */
unsigned
d3d12_fake_backend_video_changes(void);

int
d3d12_fake_backend_video_wait_change(unsigned seen, unsigned timeout_ms);

/* 在角色的上下文上 GPU 等一条 PanVK 队列（group_gpu_wait_queue）记一条操作串
 * `MAIN wait queue 0xa0>=7`（队列按指针的十六进制写，point 为 0 时不记）。让此后
 * 每次调用都返回 hr（照记操作串）；传 S_OK 恢复，d3d12_fake_backend_reset 同样恢复。 */
void
d3d12_fake_backend_fail_video_gpu_wait_queue(long hr);

/* 五项的操作串条数与第 i 条；越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_backend_video_op_count(void);

const char *
d3d12_fake_backend_video_op(int i);

/* 最近一次视频 group_submit 交进来的私有数据字节数与表头的 Format。用例据此
 * 核对编码表（16408 字节、Format 0x100/0x101）。 */
uint32_t
d3d12_fake_backend_video_submit_bytes(void);

uint32_t
d3d12_fake_backend_video_submit_format(void);

/* 最近一次编码表（16408 字节）里值为 value 的条目数。用来核对写表里的重建帧、
 * 缩略帧与同位运动矢量地址。不是编码表时返回 0。 */
uint32_t
d3d12_fake_backend_video_table_value_count(uint32_t value);

/* 最近一次提交的私有数据里寄存器 reg（参数是寄存器号，条目里记的是 reg × 4 的
 * 字节偏移）的值；没有这一项、表头不成立或还没有提交时返回 0。解码表的表头同样是
 * 16 字节（条目数在偏移 10，条目在偏移 16、每项 8 字节，寄存器在项首 16 位）。 */
uint32_t
d3d12_fake_backend_video_submit_reg(uint32_t reg);

/* 让第 nth 次 worker_queue_submit / worker_queue_wait 返回 hr（nth 从 1 起，含失败的
 * 这一次；nth 为 0 或负数时每一次都失败）。传 0 或 S_OK 恢复成功路径。
 * d3d12_fake_backend_reset 同样恢复。 */
void
d3d12_fake_backend_fail_video_worker_submit(int nth, long hr);

void
d3d12_fake_backend_fail_video_worker_wait(int nth, long hr);

/* VDPU121 的七项作业计数（旧格式每帧提交前后各读一次）：按调用次序交回 list 里的
 * 快照（至多 8 项，取完之后一直用最后一项）；list 为空或 count 为 0 时按调用次数
 * 递增（ok 与 start 每次加 1，模拟正常执行）。用例按"提交前后三项增量都为 0"判
 * 复位窗口内的延迟完成。失败注入非 0 时每一次都回它（旧格式按计数不可用处理）。
 * present 为假时把这一项从子表摘掉，模拟没有这一项的后端。三者都可由
 * d3d12_fake_backend_reset 恢复。 */
void
d3d12_fake_backend_set_video_v121_counts(
   const struct d3d12_video_v121_counts *list, unsigned count);

void
d3d12_fake_backend_fail_video_v121_counts(long hr);

/* 计数一项的调用次数（含失败的那几次）；d3d12_fake_backend_reset 清零。 */
unsigned
d3d12_fake_backend_video_v121_count_calls(void);

void
d3d12_fake_backend_set_video_v121_counts_present(bool present);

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

/* ---- 光线追踪一节（D12-ADV-RT） -------------------------------------------- */

/* 本头不引 d3d12_device.h（那几个类型是前端结构，含 DDI 的头）：光线追踪一节
 * 的原型在 d3d12_device.h 的后端表里，记录里的位置与构建后信息用这里的同形
 * 镜像结构（字段名与设备头的相同，用例按字段名核对）。 */
struct d3d12_rt_build_desc;
struct d3d12_rt_build_loc;
struct d3d12_rt_build_sizes;
struct d3d12_rt_postbuild_info;
struct d3d12_rt_build_args;
struct d3d12_rt_copy_args;
struct d3d12_rt_postbuild_args;

/* 一次记录里复制的内联构建后信息与构建后信息源的条数上限；超出时多出来的
 * 只计数、不再复制。 */
#define D3D12_FAKE_BACKEND_RT_POSTBUILDS 8
#define D3D12_FAKE_BACKEND_RT_SOURCES 8
/* 一次记录里复制的几何份数上限；超出时只计数、不再复制。 */
#define D3D12_FAKE_BACKEND_RT_GEOMETRIES 4

/* 驱动匹配标识一项交回的 32 字节（逐字节递增的固定模式，用例据此核对前端把
 * 后端交回的字节写进了 DDI 的标识）。 */
#define D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES 32u

/* 取构建大小一项交回的三项固定取值（非 0，用例据此核对前端把后端交回的三项
 * 写进了 DDI 的预建信息）。 */
#define D3D12_FAKE_BACKEND_RT_RESULT_SIZE 4096ull
#define D3D12_FAKE_BACKEND_RT_BUILD_SCRATCH_SIZE 8192ull
#define D3D12_FAKE_BACKEND_RT_UPDATE_SCRATCH_SIZE 2048ull

/* OMM 数组的取构建大小一项交回的两项（更新草稿为 0），与加速结构的三个常量不同，
 * 用例据此核对 OMM 一条路走的是 rt_omm_build_sizes。 */
#define D3D12_FAKE_BACKEND_RT_OMM_RESULT_SIZE 512ull
#define D3D12_FAKE_BACKEND_RT_OMM_BUILD_SCRATCH_SIZE 104ull

/* OMM 格式的驱动匹配标识一项交回的 32 字节（逐字节递增的另一组固定模式，前 16
 * 字节与加速结构的不同，用例据此区分两个入口）。 */
#define D3D12_FAKE_BACKEND_RT_OMM_IDENTIFIER_BYTES 32u

/* 记录里的一份位置与一项构建后信息（与 d3d12_device.h 的
 * struct d3d12_rt_build_loc、struct d3d12_rt_postbuild_info 同形）。 */
struct d3d12_fake_backend_rt_loc {
   void *buffer;
   uint64_t offset;
   uint64_t size;
};

struct d3d12_fake_backend_rt_postbuild {
   unsigned info_type;
   void *dest_buffer;
   uint64_t dest_offset;
};

/* 记录里的一份几何（与 d3d12_rt_rules.h 的 struct d3d12_rt_geometry 同形，字段名
 * 与取值都按那一份）。六个 omm_* 字段是 OMM 链接（D12-ADV-RT 的 T89）：OMM 数组
 * 的地址、索引缓冲的地址与步长、索引类型与 BaseLocation。上层结构见下面
 * D3D12_FAKE_BACKEND_RT_GEOMETRIES。 */
struct d3d12_fake_backend_rt_geometry {
   unsigned type;
   unsigned flags;
   unsigned vertex_format;
   uint64_t vertex_stride;
   uint32_t vertex_count;
   uint64_t vertex_address;
   unsigned index_type;
   uint64_t index_address;
   uint64_t transform_address;
   uint64_t aabb_stride;
   uint64_t aabb_address;
   uint32_t primitive_count;
   uint32_t max_vertex;
   bool omm_linked;
   uint64_t omm_array_address;
   uint64_t omm_index_address;
   uint64_t omm_index_stride;
   unsigned omm_index_type;
   uint32_t omm_base_location;
};

/* 一次光线追踪调用。记录里复制描述的要点（类型、标志、更新位、几何个数、实例
 * 个数、实例地址与实例布局）与前四份几何的逐字段内容：构建入口交下来的几何数组
 * 逐份核对用（OMM 链接的六个字段也在里面，D12-ADV-RT 的 T89）。实例描述的内容
 * （含六个实例标志）前端不读，记录里只有它的地址与个数。 */
struct d3d12_fake_backend_rt_call {
   const char *name;  /* "rt:build_sizes"、"cmd:rt_build" 等 */
   void *cmdbuf;      /* 构建与拷贝两项：调用方给的命令缓冲 */
   /* 描述的要点（构建大小与构建两项）。 */
   unsigned type;            /* d3d12_rt_structure_type 的取值 */
   unsigned flags;           /* 已知八位构建标志 */
   bool update;              /* PERFORM_UPDATE */
   uint32_t geometry_count;
   uint32_t instance_count;
   uint64_t instance_address;
   bool instance_array_of_pointers;
   /* 前 D3D12_FAKE_BACKEND_RT_GEOMETRIES 份几何的逐字段内容（geometry_recorded
    * 是记下的份数）。 */
   uint32_t geometry_recorded;
   struct d3d12_fake_backend_rt_geometry
      geometries[D3D12_FAKE_BACKEND_RT_GEOMETRIES];
   /* 取构建大小一项交回的三项（构建大小一项）。 */
   uint64_t result_size;
   uint64_t build_scratch_size;
   uint64_t update_scratch_size;
   /* 目标、草稿与源的位置（构建一项）；拷贝一项记源与目标的两个位置。 */
   struct d3d12_fake_backend_rt_loc dest;
   struct d3d12_fake_backend_rt_loc scratch;
   struct d3d12_fake_backend_rt_loc src;
   struct d3d12_fake_backend_rt_loc src_as;
   struct d3d12_fake_backend_rt_loc dst_as;
   /* 内联构建后信息（构建一项，按上限复制）。 */
   uint32_t postbuild_count;
   /* 构建一项：这一次后端调用收下的份数与本份在这批里的下标。每份记一条
    * cmd:rt_build，同一次调用的各条记录 info_count 相同。 */
   uint32_t info_count;
   uint32_t info_index;
   struct d3d12_fake_backend_rt_postbuild
      postbuilds[D3D12_FAKE_BACKEND_RT_POSTBUILDS];
   /* 拷贝一项：模式与内存一侧的两个地址。 */
   unsigned mode;
   uint64_t src_address;
   uint64_t dst_address;
   /* 构建后信息一项：类型、目的地与源（按上限复制）。 */
   unsigned info_type;
   void *dest_buffer;
   uint64_t dest_offset;
   uint32_t source_count;
   struct d3d12_fake_backend_rt_loc sources[D3D12_FAKE_BACKEND_RT_SOURCES];
   /* 驱动匹配标识一项：交回的 32 字节与真假。 */
   bool identifier_ok;
   unsigned char identifier[D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES];
   /* OMM 数组的构建大小与构建两项（rt:omm_build_sizes 与 cmd:rt_omm_build）：描述
    * 的要点（类型固定为 2）。 */
   uint32_t omm_triangle_count;
   uint64_t omm_input_buffer;
   uint64_t omm_desc_address;
   uint64_t omm_desc_stride;
   long hr; /* 大小、构建、拷贝与构建后信息四项交回的返回码 */
};

/* 光线追踪一节的调用条数与第 i 条记录；越界返回 NULL。上限之外的调用只计数、
 * 不再记录。 */
#define D3D12_FAKE_BACKEND_RT_CALLS 32

int
d3d12_fake_backend_rt_call_count(void);

const struct d3d12_fake_backend_rt_call *
d3d12_fake_backend_rt_call(int i);

/* ---- 光追管线一节（D12-ADV-RT） -------------------------------------------- */

/* 同样不引 d3d12_device.h：建管线一项的中立描述在 d3d12_device.h 里，记录里的阶段、
 * 组与库用本头的同形镜像结构（字段名与设备头的相同，用例按字段名核对）。 */
struct d3d12_rt_pipeline_desc;

/* 一条记录里复制的阶段、组、库与组句柄的上限；超出时只计数、不再复制。 */
#define D3D12_FAKE_BACKEND_RT_PIPELINE_STAGES 8
#define D3D12_FAKE_BACKEND_RT_PIPELINE_GROUPS 8
#define D3D12_FAKE_BACKEND_RT_PIPELINE_LIBRARIES 4
#define D3D12_FAKE_BACKEND_RT_PIPELINE_SETS 4
#define D3D12_FAKE_BACKEND_RT_PIPELINE_HANDLE_GROUPS 4

/* 取组栈大小一项没有配置时交回的字节数（非 0，用例据此核对前端把后端交回的字节数
 * 写进了导出表）。 */
#define D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE 128u

/* 记录里复制的阶段、组与组句柄（与 d3d12_device.h 的 struct d3d12_rt_stage、
 * struct d3d12_rt_group 同形，句柄按 D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES 复制）。 */
struct d3d12_fake_backend_rt_pipeline_stage {
   unsigned stage;
   const void *spirv;
   uint64_t spirv_size;
   const char *entry_point;
};

struct d3d12_fake_backend_rt_pipeline_group {
   unsigned type;
   uint32_t general;
   uint32_t closest_hit;
   uint32_t any_hit;
   uint32_t intersection;
};

/* 一块着色器表（与 d3d12_device.h 的 struct d3d12_rt_region 同形）。 */
struct d3d12_fake_backend_rt_region {
   uint64_t address;
   uint64_t size;
   uint64_t stride;
};

/* TraceRays 一项记下的四块表：光线生成、未命中、命中组、可调用，次序与
 * struct d3d12_rt_trace_rays 的字段相同。 */
#define D3D12_FAKE_BACKEND_RT_PIPELINE_REGIONS 4

/* 一次光追管线调用。建一项记下全部输入与交回的管线；取组句柄一项记下管线、组号范围、
 * 数据大小与写进去的几个句柄；取栈大小一项记下管线、组、着色器种类与交回的字节数；
 * 销毁一项只记管线；命令三项记下命令缓冲，绑管线一项另记管线，设栈大小一项记字节数，
 * TraceRays 一项记四块表与三维。 */
struct d3d12_fake_backend_rt_pipeline_call {
   const char *name; /* "rt:rt_pipeline_create" 等 */
   /* 建一项：阶段、组与库的要点（按上限复制）。 */
   uint32_t stage_count;
   struct d3d12_fake_backend_rt_pipeline_stage
      stages[D3D12_FAKE_BACKEND_RT_PIPELINE_STAGES];
   uint32_t group_count;
   struct d3d12_fake_backend_rt_pipeline_group
      groups[D3D12_FAKE_BACKEND_RT_PIPELINE_GROUPS];
   uint32_t max_recursion_depth;
   bool is_library;
   uint32_t library_count;
   const void *libraries[D3D12_FAKE_BACKEND_RT_PIPELINE_LIBRARIES];
   const void *set_layouts[D3D12_FAKE_BACKEND_RT_PIPELINE_SETS];
   uint32_t push_constant_size;
   uint32_t max_payload_size;
   uint32_t max_hit_attribute_size;
   /* 建一项的 create_flags（管线配置的两个跳过图元标志换成的中立编号）。 */
   uint32_t create_flags;
   /* 建一项交回的管线；取两项、销毁一项与命令三项收到的管线。 */
   void *pipeline;
   /* 取组句柄一项：组号范围、数据大小与写进去的句柄。 */
   uint32_t first_group;
   uint32_t handle_groups;
   uint32_t data_size;
   unsigned char
      handles[D3D12_FAKE_BACKEND_RT_PIPELINE_HANDLE_GROUPS]
             [D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES];
   /* 取栈大小一项：组、着色器种类与交回的字节数。 */
   uint32_t group;
   unsigned group_shader;
   uint64_t stack_size;
   /* 命令三项：三项都记命令缓冲（下一项）；绑管线一项记上面 pipeline 字段；设栈大小
    * 一项记字节数；TraceRays 一项记四块表与三维线程数。 */
   void *cmdbuf;
   uint64_t stack_size_bytes;
   struct d3d12_fake_backend_rt_region
      regions[D3D12_FAKE_BACKEND_RT_PIPELINE_REGIONS];
   uint32_t width;
   uint32_t height;
   uint32_t depth;
   /* 间接光追派发一项（"rt:cmd_trace_rays_indirect2"）：缓冲与缓冲内的字节偏移。 */
   void *indirect_buffer;
   uint64_t indirect_offset;
   /* 建与取组句柄两项交回的返回码。 */
   long hr;
};

/* 光追管线一节的调用条数与第 i 条记录；越界返回 NULL。上限之外的调用只计数、不再
 * 记录。 */
#define D3D12_FAKE_BACKEND_RT_PIPELINE_CALLS 16

int
d3d12_fake_backend_rt_pipeline_call_count(void);

const struct d3d12_fake_backend_rt_pipeline_call *
d3d12_fake_backend_rt_pipeline_call(int i);

/* 建管线一项交回的返回码（缺省 S_OK）；不是 S_OK 时按真实后端失败的做法不交管线。 */
void
d3d12_fake_backend_set_rt_pipeline_create_hr(long hr);

/* 取组句柄一项交回的返回码（缺省 S_OK）；不是 S_OK 时按真实后端失败的做法不写
 * data。 */
void
d3d12_fake_backend_set_rt_pipeline_handles_hr(long hr);

/* 取组栈大小一项交回的字节数（缺省 D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE）。 */
void
d3d12_fake_backend_set_rt_pipeline_stack_size(uint64_t bytes);

#endif /* D3D12_FAKE_BACKEND_H */
