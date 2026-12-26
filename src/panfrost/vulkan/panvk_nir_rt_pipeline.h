/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

#ifndef PANVK_NIR_RT_PIPELINE_H
#define PANVK_NIR_RT_PIPELINE_H

#include <stdbool.h>
#include <stdint.h>

/* nir_builder.h 的一处缩进在 clang 下报 -Wmisleading-indentation（上游的写法，与本
 * 文件无关），在包含处关掉；本头文件的使用者因此不必各自处理。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "nir/nir_builder.h"
#pragma clang diagnostic pop

#include "panvk_rt_pipeline.h"

/* 光追管线的 NIR 生成。本段是第一个：读派发表、按下标取着色器表项、按组句柄分派、
 * 光追系统值的降低与启动下标的计算。trace_ray 的内联、整管线的编译、切分与循环
 * 调度在后续段里加在本文件末尾。
 *
 * 参考资料见 panvk_nir_rt_pipeline.c 的文件头。
 */

/* 读哪一份着色器表。命令结构 VkTraceRaysIndirectCommand2KHR 里四份表各有一个
 * 64 位地址，地址之后是大小与步长（[参考:
 * ext-src/vulkan-docs/chapters/raytracing.adoc:336-506]）。 */
enum panvk_rt_sbt_table {
   PANVK_RT_SBT_RAYGEN,
   PANVK_RT_SBT_MISS,
   PANVK_RT_SBT_HIT,
   PANVK_RT_SBT_CALLABLE,
};

/* 编译一段光追管线 NIR 时调用方给的标量。本文件不包含 PAN_ARCH 相关的头：
 * sysval_base 是推常量区里驱动 sysval 的基址（panvk_shader.h 的
 * SYSVALS_PUSH_CONST_BASE），table_addr_offset 是
 * struct panvk_compute_sysvals::rt_table_addr 的偏移；两项都由调用方
 * （panvk_vX_rt_pipeline.c）算好交入，写法与 panvk_nir_lower_unaligned_dispatch.c
 * 收 sysval_base 与 limit_offset 相同。 */
struct panvk_rt_compile_options {
   uint32_t sysval_base;
   uint32_t table_addr_offset;
};

/* 光追管线计算着色器里的状态变量。内联的阶段着色器与管线主体共用这套变量：阶段
 * 着色器里由调用方提供的量在内联时改成目标着色器里的同名变量（设计第 2 条），
 * 系统值由 panvk_nir_rt_lower_sysvals 降低成这些变量的读。
 *
 * 字段按 lavapipe 的 lvp_ray_tracing_state 取名（mesa:src/gallium/frontends
 * /lavapipe/lvp_ray_tracing_pipeline.c 第 257～285 行）；那一个把遍历状态与管线
 * 状态分成两个结构，本驱动的遍历变量由 panvk_build_ray_traversal 与
 * panvk_nir_rt_trace_ray_inline 自己建，不在这里。
 *
 * 变量的名字清单（内联阶段着色器时按名字找两个固定名的基址，其余由生成的代码按
 * 字段读写；循环调度路径复用同一套名字）：
 *   rt.shader_record_ptr、rt.tmin、rt.tmax、rt.origin、rt.dir、rt.instance_addr、
 *   rt.instance_id、rt.instance_custom_index、
 *   rt.primitive_id、rt.geometry_id_and_flags、rt.flags、rt.hit_kind、rt.cull_mask、
 *   rt.sbt_offset、rt.sbt_stride、rt.miss_index、rt.sbt_index、rt.accept、
 *   rt.terminate、rt.opaque、rt.hit，以及固定名 rt_payload_base、
 *   rt_hit_attrib_base（PANVK_RT_PAYLOAD_BASE_VAR、PANVK_RT_HIT_ATTRIB_BASE_VAR）。
 *
 * 类型：shader_record_ptr 与 instance_addr 是 64 位，origin 与 dir 是 vec3，布尔
 * 用 glsl_bool_type，其余 32 位；由调用方在整管线编译时随整份着色器一起降低。 */
struct panvk_nir_rt_state {
   /* 记录指针（64 位）：命中、未命中或可调用记录的应用数据起点 */
   nir_variable *shader_record_ptr;
   nir_variable *tmin;
   nir_variable *tmax;
   /* 世界空间的起点与方向 */
   nir_variable *origin;
   nir_variable *dir;
   /* 当前实例结点的 GPU 地址（64 位）；不在实例里时由调用方定 */
   nir_variable *instance_addr;
   /* 当前实例的实例号与应用的实例自定义号。遍历回调在接受命中时从实例结点读出，
    * 命中对象执行着色时按命中对象里记下的值写回；系统值
    * load_ray_instance_custom_index 与 load_instance_id 读这两项，因此从光线查询
    * 记出的命中对象（没有实例地址）也能给最近命中着色器提供这两个值。 */
   nir_variable *instance_id;
   nir_variable *instance_custom_index;
   nir_variable *primitive_id;
   /* 几何号与不透明标志：低 28 位是几何号，最高位是不透明标志 */
   nir_variable *geometry_id_and_flags;
   nir_variable *flags;
   nir_variable *hit_kind;
   /* 可见性掩码的 8 位原值 */
   nir_variable *cull_mask;

   /* trace_ray 的三个下标操作数截位后的值：sbt_offset 与 sbt_stride 只取低 4 位、
    * miss_index 只取低 16 位（lavapipe 第 734～736 行）。 */
   nir_variable *sbt_offset;
   nir_variable *sbt_stride;
   nir_variable *miss_index;

   /* 接受命中时记下的命中记录下标：遍历结束后最近命中按它再取一次命中表的表项
    * （lavapipe 第 706、816 行）。 */
   nir_variable *sbt_index;

   /* 遍历的三个判定与结果：任意命中是否接受、是否要求结束、当前候选是否不透明，
    * 以及本次 trace_ray 是否命中（lavapipe 第 280～282 行与 traversal.hit）。 */
   nir_variable *accept;
   nir_variable *terminate;
   nir_variable *opaque;
   nir_variable *hit;

   /* 载荷与命中属性在暂存区里的字节基址（PANVK_RT_PAYLOAD_BASE_VAR、
    * PANVK_RT_HIT_ATTRIB_BASE_VAR）。阶段着色器里的同名变量在内联时映射到这两项。
    *   - 单体路径：两者都是绝对偏移。命中属性区在暂存区开头，基址 0；载荷基址由
    *     每条 trace_ray 写成调用方载荷变量的地址；
    *   - 循环调度路径：段里的载荷基址是相对本层帧底的偏移（段的暂存区读写按栈
    *     指针平移），命中属性的基址在切分前换成常数 0；遍历段在遍历期间把两者换成
    *     绝对偏移，供内联在遍历里的任意命中与相交阶段使用
    *     （panvk_nir_rt_calls.c）。 */
   nir_variable *payload_base;
   nir_variable *hit_attrib_base;
};

/* 在 shader 里建一套状态变量，填进 state。变量是 nir_var_shader_temp，由调用方在
 * 生成代码后随整份着色器一起降低。 */
void
panvk_nir_rt_state_init(nir_shader *shader, struct panvk_nir_rt_state *state);

/* 读命令结构里的一个字段。返回 bit_size 位、num_components 个分量的一次全局读，
 * field_offset 是字段在 VkTraceRaysIndirectCommand2KHR 里的偏移（用 offsetof），
 * 地址取自推常量区里的 rt_table_addr。launch size 的三个维度是连续三个 32 位字，
 * 一次读三。实现在 panvk_nir_rt_load.c。 */
nir_def *
panvk_nir_rt_load_table(nir_builder *b,
                        const struct panvk_rt_compile_options *opts,
                        uint32_t field_offset, unsigned num_components,
                        unsigned bit_size);

/* 一条着色器表的表项：记录里的组句柄与记录指针（应用数据的起点，记录地址加 32）。
 * index 为 NULL 时读表本身的地址（光线生成只有一条记录，没有下标）。 */
struct panvk_rt_sbt_entry {
   nir_def *handle;
   nir_def *record_ptr;
};

struct panvk_rt_sbt_entry
panvk_nir_rt_load_sbt_entry(nir_builder *b,
                            const struct panvk_rt_compile_options *opts,
                            enum panvk_rt_sbt_table table, nir_def *index);

/* 组的挑选与内联动作。select 为 NULL 表示管线里的组全部算。select 与 emit 都收到
 * 组在 pGroups 里的下标与组表项，调用方据此找自己的阶段表。 */
typedef bool (*panvk_rt_group_select_fn)(uint32_t group_index,
                                         const struct panvk_rt_group *group,
                                         void *data);

typedef void (*panvk_rt_group_emit_fn)(nir_builder *b, uint32_t group_index,
                                       const struct panvk_rt_group *group,
                                       void *data);

/* 线性调用下标：(工作组号.y × 组数.x + 工作组号.x) × 工作组大小.x + 本组调用号.x。
 * 组数取 gl_NumWorkGroups，是本次派发的整份网格；工作组号由硬件组号显式加上
 * load_base_workgroup_id（拆片长方体起点），组数是应用的组数，线性下标因此在拆片时
 * 不变（设计第 4 条）。 */
nir_def *
panvk_nir_rt_linear_index(nir_builder *b);

/* 线性下标换算成三个维度的启动下标：x = 下标 % w，y = (下标 / w) % h，
 * z = 下标 / (w × h)。launch_size 是三个维度的 uvec3。旋钮 RK_VK_RT_SWIZZLE 为 1
 * 且 w 与 h 都不小于 4 时按 4×4 小块排布（算式见 panvk_rt_launch.h）。 */
nir_def *
panvk_nir_rt_launch_id(nir_builder *b, nir_def *linear_index,
                       nir_def *launch_size);

/* 越界判定：线性下标不小于三个维度的乘积时返回真，调用方按真直接返回
 * （设计第 4 条）。线性下标折成一维后，越界只能按总数判：按每维比较会漏掉
 * 下标落在网格外但每一维都不超的情形。按 4×4 小块排布时启动下标的任一维不小于
 * 对应维度即越界（小块排布下每个下标都折回网格的一格，逐维比较不漏）。 */
nir_def *
panvk_nir_rt_launch_out_of_bounds(nir_builder *b, nir_def *linear_index,
                                  nir_def *launch_size);

/* 光追系统值的降低：把 load_ray_*、load_shader_record_ptr、load_instance_id、
 * load_primitive_id 与 load_cull_mask 换成读状态变量或读表。返回是否改动。 */
bool
panvk_nir_rt_lower_sysvals(nir_shader *shader,
                           const struct panvk_nir_rt_state *state,
                           const struct panvk_rt_compile_options *opts);

/* trace_ray 内联的接线（单体路径）。
 *
 * state 是目标着色器里的一套状态变量，必须以 panvk_nir_rt_state_init 建在同一份
 * 着色器里；调用方在整管线编译时先给 hit_attrib_base 写好命中属性区的基址，并按
 * 命中属性块不小于 PANVK_RT_MAX_HIT_ATTRIB_SIZE 留出暂存区（三角形命中的两个
 * 重心坐标写在命中属性区的前 8 字节，见 panvk_nir_rt_trace_ray_inline）。
 * payload_base 由每条 trace_ray 改写成调用方载荷变量的地址。
 *
 * flags 是建管线时给的 VkPipelineCreateFlags2KHR。本段只看两位：
 * RAY_TRACING_SKIP_TRIANGLES 与 RAY_TRACING_SKIP_AABBS 不生成对应的遍历回调
 * （lavapipe 第 795～798 行）。四个 RAY_TRACING_NO_NULL_* 位不影响生成的代码：
 * 本驱动按句柄逐组比较，组号从 1 起分配（设计第 1 条），记录里的句柄为 0 时与任何
 * 组都不相等，不调用任何着色器，正是零组的语义，不必另生成判断。 */
struct panvk_nir_rt_trace_opts {
   const struct panvk_rt_pipeline *pipeline;
   const struct panvk_rt_compile_options *compile;
   struct panvk_nir_rt_state *state;
   VkPipelineCreateFlags2KHR flags;
};

/* 把一个阶段内联进 b 的当前位置（b->shader 必须是 opts->state 所在的那份着色器）。
 *
 * 做法：把阶段 NIR 克隆成一份临时着色器，按名把 rt_payload_base 与
 * rt_hit_attrib_base 换成 opts->state 里的两项；把 terminate_ray 与
 * ignore_ray_intersection 换成状态变量的写加返回，把相交着色器里的
 * report_ray_intersection 换成"区间判定、任意命中、接受或回滚"（lavapipe 第 480～
 * 551、893～909 行）；返回一律先降成控制流，再整份内联。
 *
 * group 是这段代码所属的组：相交着色器要用它取本组的任意命中，在报告点内联；
 * 其余阶段传 NULL。阶段里没有载荷或命中属性的访问时，缺的基址变量在目标着色器里
 * 补建一个（取值不起作用）。 */
void
panvk_nir_rt_inline_stage(nir_builder *b,
                          const struct panvk_nir_rt_trace_opts *opts,
                          uint32_t stage_index, const struct panvk_rt_group *group);

/* 把一条 trace_ray 指令换成单体路径的代码：写光线参数与下标状态、在加速结构地址
 * 非 0 时遍历（三角形与 AABB 两个回调里内联任意命中与相交着色器），有命中且没设
 * SkipClosestHitShader 时按命中组句柄分派最近命中，否则按未命中下标分派未命中。
 * 生成完删除这条指令，调用方之后不要再读它。
 *
 * 本函数不改写 rt_hit_attrib_base：命中属性区在整份管线里只有一个，由调用方在
 * 最外层阶段之前写好；单体路径没有嵌套的恢复段，最近命中与未命中不会互相覆盖。 */
void
panvk_nir_rt_trace_ray_inline(nir_builder *b,
                              const struct panvk_nir_rt_trace_opts *opts,
                              nir_intrinsic_instr *instr);

/* ===== trace_ray 的两段（单体路径）与命中对象 ===== */

/* trace_ray 降低里的两段，命中对象也复用。两段都读写 opts->state 里的变量：
 * 调用方先把光线参数写进这些变量（panvk_nir_rt_trace_ray_set_args），遍历把结果
 * 留在状态变量里，着色按状态变量分派最近命中或未命中。
 *
 * panvk_nir_rt_trace_ray_inline = set_args + traverse_args + shade。命中对象的
 * hit_object_trace_ray 用 set_args + panvk_nir_rt_trace_ray_traverse，随后把状态
 * 变量拷进命中对象；hit_object_execute_shader 先把命中对象拷回状态变量，再调
 * shade。空命中对象不跑。 */

/* 一条 trace_ray 的光线参数，次序与 trace_ray 的操作数相同。sbt_offset 与
 * sbt_stride 已取低 4 位、miss_index 已取低 16 位。 */
struct panvk_rt_trace_ray_args {
   nir_def *accel;
   nir_def *flags;
   nir_def *cull_mask;
   nir_def *sbt_offset;
   nir_def *sbt_stride;
   nir_def *miss_index;
   nir_def *origin;
   nir_def *tmin;
   nir_def *dir;
   nir_def *tmax;
   /* 载荷变量（被调阶段按"基址 + 偏移"读写的那一块）的地址 */
   nir_def *payload;
};

/* 把一条 trace_ray 的光线参数写进状态变量，并把命中标记置假。 */
void
panvk_nir_rt_trace_ray_set_args(nir_builder *b, struct panvk_nir_rt_state *state,
                                const struct panvk_rt_trace_ray_args *args);

/* 遍历本体：按六个光线参数跑一遍遍历（两个回调里内联任意命中与相交阶段），结果
 * 留在状态变量里。单体路径的 trace_ray 用这一份；循环调度路径的遍历段与命中对象的
 * 遍历用 panvk_nir_rt_trace_ray_traverse（从状态变量读六个参数）。 */
void
panvk_nir_rt_trace_ray_traverse_args(nir_builder *b,
                                     const struct panvk_nir_rt_trace_opts *opts,
                                     nir_def *accel, nir_def *flags,
                                     nir_def *cull_mask, nir_def *origin,
                                     nir_def *tmin, nir_def *dir);

/* 着色：按状态变量里的命中标记与着色器表下标分派最近命中或未命中，
 * SkipClosestHitShader 置位时两类都不跑。flags 是光线标志：trace_ray 传操作数，
 * 命中对象执行时传状态变量里的值。 */
void
panvk_nir_rt_trace_ray_shade(nir_builder *b,
                             const struct panvk_nir_rt_trace_opts *opts,
                             nir_def *flags);

/* 实例结点的两个 3x4 矩阵（三行行主序，偏移见 bvh/pan_bvh.h 的
 * pan_bvh_instance_node：世界到物体 16、物体到世界 80）。系统值降低与命中对象的
 * 读取方法共用；相乘时起点带平移、方向不带。实现在 panvk_nir_rt_load.c。 */
void
panvk_nir_rt_load_matrix(nir_builder *b, nir_def *instance_addr,
                         uint32_t offset, nir_def *rows[3]);

nir_def *
panvk_nir_rt_load_matrix_column(nir_builder *b, nir_def *instance_addr,
                                uint32_t matrix_offset, unsigned column);

nir_def *
panvk_nir_rt_vec3_mat_mult(nir_builder *b, nir_def *vec, nir_def *matrix[3],
                           bool translation);

/* 命中对象的降低（单体路径）。
 *
 * panvk_nir_lower_hit_objects 在光追管线的阶段预处理里调用，排在光线查询的降低
 * 之前：把 HitObjectEXT 变量换成一份结构体类型的功能局部变量，把记录、读取与改
 * 下标的指令换成这份变量的读写；hit_object_record_from_query 换成读光线查询已
 * 提交状态的 rq_load，随后由光线查询降低换成状态变量的读写。hit_object_reorder
 * 删除（重排是提示，本驱动不重排）。
 * hit_object_trace_ray 与 hit_object_execute_shader 留在阶段 NIR 里，第一源指向
 * 这份结构体变量的解引用，由 panvk_nir_lower_hit_object_calls 在整条管线内联之后
 * 降低：前者 = 遍历 + 把状态拷进命中对象，后者 = 把命中对象拷回状态 + 着色。
 *
 * 这份变量是功能局部变量：循环调度路径在切分之前把它降到本层栈帧里的暂存区，与
 * 载荷同一个做法，命中对象因此跨调用点存活、按层各有一份（栈大小随之把它算进去）。
 * 循环调度路径的调用点按"栈指针 + 帧内偏移"取它的解引用
 * （panvk_nir_rt_hit_object_deref），字段读写与单体路径共用下面三个函数。
 *
 * panvk_nir_lower_hit_objects 返回是否改动。 */
bool
panvk_nir_lower_hit_objects(nir_shader *shader,
                            const struct panvk_rt_compile_options *opts);

/* 实现在 panvk_nir_rt_pipeline.c（整条管线内联之后降低命中对象的 trace_ray 与
 * execute_shader）。 */
void
panvk_nir_lower_hit_object_calls(nir_shader *shader,
                                 const struct panvk_nir_rt_trace_opts *opts);

/* 命中对象的种类，即结构体 KIND 字段的取值。 */
enum panvk_hit_object_kind {
   PANVK_HIT_OBJECT_EMPTY = 0,
   PANVK_HIT_OBJECT_MISS = 1,
   PANVK_HIT_OBJECT_HIT = 2,
};

/* 命中对象结构体的类型：一份命中对象在暂存区里的布局（字段与大小）。 */
const struct glsl_type *
panvk_nir_rt_hit_object_type(void);

/* 按暂存区地址取命中对象的解引用。addr 是命中对象在本层栈帧里的地址（栈指针加
 * 帧内偏移）；单体路径不经过它，直接用变量的解引用。 */
nir_deref_instr *
panvk_nir_rt_hit_object_deref(nir_builder *b, nir_def *addr);

/* 状态变量 → 命中对象：一次遍历之后把结果（种类、光线参数、命中信息、着色器表下标
 * 与命中属性）写进命中对象。循环调度路径在遍历段返回之后的恢复段里调。 */
void
panvk_nir_rt_hit_object_store_state(nir_builder *b, nir_deref_instr *object,
                                    struct panvk_nir_rt_state *state);

/* 命中对象 → 状态变量：拷回种类、光线参数、命中信息与着色器表下标，把命中属性写回
 * 命中属性区，载荷基址写成 payload。返回命中对象的种类，调用方据此决定跑不跑着色、
 * 按哪一类表项跑（空对象不跑）。 */
nir_def *
panvk_nir_rt_hit_object_load_state(nir_builder *b, nir_deref_instr *object,
                                   struct panvk_nir_rt_state *state,
                                   nir_def *payload);

/* ===== 第三段：整条管线的编译（单体路径） ===== */

/* 单体路径计算着色器的工作组大小：一维 16，等于 Mali 的子组大小（设计第 4 条）。
 * 组数由驱动按线性下标折算（设计第 6 条），这里只定工作组的大小。 */
#define PANVK_RT_MONOLITHIC_LOCAL_SIZE 16

/* 不能走单体路径的原因，取判定次序里第一个成立的一项。整条管线按循环调度路径编
 * （design 第 3 条）时用它写日志：四种原因各写第一次全文。 */
enum panvk_rt_loop_path_reason {
   /* 可以走单体路径 */
   PANVK_RT_LOOP_PATH_NONE = 0,
   /* 库管线：只存各阶段的 NIR，链接时才编 */
   PANVK_RT_LOOP_PATH_LIBRARY,
   /* 阶段数不少于 50：整份内联的着色器过大 */
   PANVK_RT_LOOP_PATH_STAGE_COUNT,
   /* 有可调用阶段：可调用着色器经暂存区栈调度，不能静态内联 */
   PANVK_RT_LOOP_PATH_CALLABLE,
   /* 最近命中或未命中里有 trace_ray 或命中对象的调用：这两类阶段静态内联后又要
    * 发起遍历、或按组句柄分派到最近命中与未命中 */
   PANVK_RT_LOOP_PATH_RECURSIVE,
};

/* 按设计的次序判定管线走哪条路径：库 → 否；阶段数不少于 50 → 否；有可调用阶段 →
 * 否；最近命中或未命中里有 trace_ray 或命中对象的调用（hit_object_trace_ray、
 * hit_object_execute_shader）→ 否；其余 → 是（RADV 的 can_inline 与
 * can_use_monolithic，mesa:src/amd/vulkan/radv_pipeline_rt.c 第 587～634 行与第
 * 671～738 行）。
 *
 * 任意命中、相交与光线生成三个阶段里的 trace_ray 不挡单体路径：那三个阶段经遍历
 * 回调或入口进入，不构成跨阶段调用。任意命中与相交里的 trace_ray 与命中对象的调用
 * 另由 panvk_rt_pipeline_has_traversal_trace_ray 判定，调用方据此拒绝。 */
enum panvk_rt_loop_path_reason
panvk_rt_pipeline_loop_path_reason(const struct panvk_rt_pipeline *pipeline,
                                   VkPipelineCreateFlags2KHR flags);

/* 同上，只回答能不能走单体路径。 */
bool
panvk_rt_pipeline_can_be_monolithic(const struct panvk_rt_pipeline *pipeline,
                                    VkPipelineCreateFlags2KHR flags);

/* 管线的最近命中或未命中阶段里是否含 trace_ray 或命中对象的调用（递归光追管线）。 */
bool
panvk_rt_pipeline_is_recursive(const struct panvk_rt_pipeline *pipeline);

/* 遍历阶段（任意命中与相交）里有没有 trace_ray 或命中对象的调用。有的话两条路径都
 * 不支持：单体路径会把同一个遍历阶段随嵌套层数重复内联，循环调度路径不切这两类
 * 阶段、把它们内联进遍历回调，而遍历段不可挂起与恢复，残留的调用没有路径能降低，
 * 最终进 bifrost 编译器会命中 "Unhandled intrinsic" 断言。调用方在管线创建时拒绝
 * 这一类管线并写原因。
 *
 * stages 是管线对象里的阶段表；stage_count 为 0 时返回假。只看阶段种类与阶段 NIR
 * （没有 NIR 的阶段跳过），不读管线对象的其余字段，便于单测。 */
bool
panvk_rt_pipeline_has_traversal_trace_ray(const struct panvk_rt_stage *stages,
                                          uint32_t stage_count);

/* 第一个在任意命中或相交阶段里含 trace_ray 或命中对象的调用的阶段：返回它在 stages
 * 里的下标，没有这样的阶段时返回 stage_count。*trace_ray_count 给它里面的调用条数，
 * 没有时为 0；不需要时传 NULL。拒绝时用它写原因里的阶段号与条数。 */
uint32_t
panvk_rt_pipeline_traversal_trace_ray_stage(const struct panvk_rt_stage *stages,
                                            uint32_t stage_count,
                                            uint32_t *trace_ray_count);

/* 单体路径：把整条管线生成一个计算着色器的 NIR。
 *
 * 做事：建 MESA_SHADER_COMPUTE 的空着色器，工作组 16×1×1；入口算线性下标、越界
 * 返回；读光线生成表项并按组句柄分派，把光线生成阶段内联进入口；跑 T25、T26 的
 * 降低（光追系统值与 trace_ray 的内联）；随后降返回、内联函数、全局变量降成局部、
 * 暂存区按显式布局降到 scratch。
 *
 * 载荷不另留存储区：每条 trace_ray 把调用方载荷变量（光线生成里的一个函数局部
 * 变量）的地址交给被调阶段（panvk_nir_rt_trace_ray_inline），最近命中与未命中按
 * "基址 + 偏移"读写的就是这个变量。命中属性区是暂存区开头的
 * PANVK_RT_MAX_HIT_ATTRIB_SIZE 字节，基址为 0。暂存区的总字节数写进
 * *scratch_size_out，只用于写原因。
 *
 * nir_options 来自设备（panvk_shader.h 的 get_nir_options），生成与编译用同一份。
 * 返回的 NIR 还没预处理，调用方要走一次 preprocess_nir 再送编译入口。
 *
 * 返回 NULL 表示这条管线单体路径展开不了：任意命中或相交阶段里再有 trace_ray 时，
 * 内联会在每一层重新展开同一个阶段，编出的代码随嵌套层数无界增长。路径判定不管这
 * 一项：调用方在创建时按 panvk_rt_pipeline_has_traversal_trace_ray 拒绝这一类管线
 * 并写原因（单体与循环两条路径都不支持）。 */
nir_shader *
panvk_nir_rt_build_monolithic(
   const struct panvk_rt_pipeline *pipeline,
   const struct panvk_rt_compile_options *opts, VkPipelineCreateFlags2KHR flags,
   const struct nir_shader_compiler_options *nir_options,
   uint32_t *scratch_size_out);

#endif /* PANVK_NIR_RT_PIPELINE_H */
