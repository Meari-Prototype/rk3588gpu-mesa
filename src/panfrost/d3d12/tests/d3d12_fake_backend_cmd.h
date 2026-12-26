/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * d3d12_fake_backend.h 的绑定、命令与绘制几节：绑定与命令两节的记录结构、拷贝区域与
 * 绘制记录（含解析一项）、绑定与命令与绘制的失败注入（含呈现次序、变换反馈与改状态的
 * 间接派发几项），以及各自的访问器。
 *
 * 从总头按原次序搬出，只经总头末尾包含：本头不含任何头，用到的类型、宏与前面各节的
 * 声明都由总头在包含本头之前给出。各节的记法见总头开头的说明。
 */
// 文档：D12-TEST-UNIT

#ifndef D3D12_FAKE_BACKEND_H
#error "include d3d12_fake_backend.h instead of d3d12_fake_backend_cmd.h"
#endif

#ifndef D3D12_FAKE_BACKEND_CMD_H
#define D3D12_FAKE_BACKEND_CMD_H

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

/* 让呈现次序一项（"cmd:present_order"）返回 hr，记录与计数照记。传 S_OK（0）
 * 恢复成功路径。 */
void
d3d12_fake_backend_fail_cmd_present_order(long hr);

/* 呈现次序一项（cmd_present_order）自上次 reset 以来的调用次数（含注入失败的）。 */
int
d3d12_fake_backend_present_order_calls(void);

/* 让变换反馈三项（"cmd:bind_xfb_buffers"、"cmd:begin_xfb"、"cmd:end_xfb"）各自
 * 返回 hr，记录照记。传 S_OK（0）恢复成功路径。 */
void
d3d12_fake_backend_fail_cmd_bind_xfb_buffers(long hr);

void
d3d12_fake_backend_fail_cmd_begin_xfb(long hr);

void
d3d12_fake_backend_fail_cmd_end_xfb(long hr);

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

/* 绘制一节与解析一项的调用条数与第 i 条记录；越界返回 NULL。条数含超出
 * 记录上限的调用。 */
int
d3d12_fake_backend_draw_call_count(void);

const struct d3d12_fake_backend_draw_call *
d3d12_fake_backend_draw_call(int i);

#endif /* D3D12_FAKE_BACKEND_CMD_H */
