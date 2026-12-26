/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * d3d12_fake_backend.h 的光线追踪与光追管线两节（D12-ADV-RT）：记录与失败注入。
 *
 * 从总头按原次序搬出，只经总头末尾包含：本头不含任何头，用到的类型、宏与前面各节的
 * 声明都由总头在包含本头之前给出。各节的记法见总头开头的说明。
 */
// 文档：D12-TEST-UNIT

#ifndef D3D12_FAKE_BACKEND_H
#error "include d3d12_fake_backend.h instead of d3d12_fake_backend_raytrace.h"
#endif

#ifndef D3D12_FAKE_BACKEND_RAYTRACE_H
#define D3D12_FAKE_BACKEND_RAYTRACE_H

/* ---- 光线追踪一节（D12-ADV-RT） -------------------------------------------- */

/* 本头不引 d3d12_device.h（那几个类型是前端结构，含 DDI 的头）：光线追踪一节
 * 的原型在后端表的 rt 子表（d3d12_rt_backend.h）里，记录里的位置与构建后信息用这里的同形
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

#endif /* D3D12_FAKE_BACKEND_RAYTRACE_H */
