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
 *
 * 声明按族分在本头与五个子头：本头放步骤、内存、属主、着色器、图形着色器、注释、队列、
 * 呈现、GPU 等待与 blit 几节和装表、复位、取表等核心入口；绑定、命令与绘制在
 * d3d12_fake_backend_cmd.h，图像、格式、视图与三项能力在 d3d12_fake_backend_image.h，
 * 视频子表在 d3d12_fake_backend_video.h，稀疏一节在 d3d12_fake_backend_sparse.h，光追两节在
 * d3d12_fake_backend_raytrace.h。子头只经本头末尾包含（直接包含子头报 #error），用例照旧只
 * 包含本头。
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

/* 后端表的类型；完整定义在 d3d12_device_backend.h（经 d3d12_device.h 包含），用例
 * 都会包含它。 */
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
 * 数；两次相同由 d3d12_fake_backend_cmd.c 的编译期断言核对（那个编译单元两边的头都
 * 带）。 */
#define D3D12_FAKE_BACKEND_ISTAT_OPS 128u
#define D3D12_FAKE_BACKEND_ISTAT_ZERO_FORMATS 32u

/* 补丁表的一项：与 d3d12_device.h 的 struct d3d12_istat_op 同布局（种类、这一项
 * 的参数在一条命令里的字节偏移、目的、保留）。本头因此不必引 d3d12_device.h；
 * 两份同布局同样由 d3d12_fake_backend_cmd.c 的编译期断言核对。 */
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
   /* 导入经后端表的 memory_import_ex 一项进来（记录名仍按自选地址与给定地址写
    * "memory:import" 与 "memory:import_at"，缺省口径下读数与旧的两项逐字节相同） */
   bool via_ex;
   /* memory_import_ex 收到的 app_data（运行时交下的应用堆为真） */
   bool app_data;
   /* memory_import_ex 收到的 address（0 表示自选） */
   uint64_t requested_address;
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

struct d3d12_address_stats;

/* 数据窗口径（memory/gpu-va/）。缺省关闭：address_stats 报 data_window_size 0（退路
 * 单窗），memory_import_ex 不论 app_data 都按旧的两项交回（地址 0x102000000 或给定
 * 地址，记录名 "memory:import" / "memory:import_at"），容纳判定、按地址判定、建成
 * 行里的地址与记录名都与加这一项之前相同。打开后 address_stats 报
 * data_window_size 4 GiB、data_window_max 4，app_data 为真的自选导入从假数据窗
 * [0x200000000, 0x300000000) 自顶向下发地址（按对齐取整），out_info 的 heap 写
 * DATA。d3d12_fake_backend_reset 关掉它。 */
void
d3d12_fake_backend_set_data_windows(bool on);

/* 设定 address_stats 报的两个已用量（字节）：首窗 as_used 与数据堆 data_used，峰值
 * 取同值，最大空洞取容量减已用量。数据堆的已用量只在数据窗口径下报（窗数按已用量
 * 向上取整到 4 GiB）。d3d12_fake_backend_reset 清零。 */
void
d3d12_fake_backend_set_address_used(uint64_t as_used, uint64_t data_used);

/* 让 memory_import_ex 返回 hr 且不交回输出（分配管理权回假），out_info 写 fail、heap
 * 与 *stats（为 NULL 时写当前 address_stats 的读数）。hr 传 S_OK（0）恢复。记录照
 * 自选地址与给定地址写 "memory:import" / "memory:import_at"。 */
void
d3d12_fake_backend_inject_import_ex_failure(long hr, uint32_t fail,
                                            uint32_t heap,
                                            const struct d3d12_address_stats *stats);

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

/* 假表本身（与 d3d12_device_backend 同型）。命令一节还没有全部有前端对象可以
 * 经设备创建入口走全程（时间戳与派发各归对应模块），
 * 用例直接取表逐项调用，核对参数与失败注入；纹理一节的用例同样取表直接调用
 * （不经建设备）。安装它给 pfnCreateDevice 的用例仍走
 * d3d12_fake_backend_install。 */
const struct d3d12_device_backend *
d3d12_fake_backend_table(void);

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

/* 五个子头：只经本头包含，次序固定（各自的说明见子头开头）。 */
#include "d3d12_fake_backend_cmd.h"
#include "d3d12_fake_backend_image.h"
#include "d3d12_fake_backend_video.h"
#include "d3d12_fake_backend_sparse.h"
#include "d3d12_fake_backend_raytrace.h"

#endif /* D3D12_FAKE_BACKEND_H */
