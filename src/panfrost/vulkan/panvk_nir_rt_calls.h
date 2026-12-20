/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

#ifndef PANVK_NIR_RT_CALLS_H
#define PANVK_NIR_RT_CALLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "panvk_nir_rt_pipeline.h"
#include "panvk_rt_pipeline.h"

/* 光追管线循环调度路径：切分、段号与栈（panvk_nir_rt_calls_split），以及把切好的段
 * 放进调度循环的整份着色器（panvk_nir_rt_calls_build_loop）。
 *
 * 光线生成、最近命中、未命中与可调用四类阶段各经 nir_lower_shader_calls 切成"开头
 * 段 + 每个调用点之后的恢复段"；每一段分配一个 32 位段号；调用（trace_ray、
 * execute_callable）、恢复（rt_resume）与段末返回（halt）降成暂存区栈上的操作与
 * 段号赋值。调度循环按段号分派到各段，遍历段按命中结果把段号改成最近命中或未命中
 * 的开头段，并在同一趟里接着分派那一段；被调者返回时弹出来的段号不管是哪一段的恢复
 * 段，都在同一趟里接着跑（同趟续跑相，见下面 panvk_nir_rt_calls_build_loop）。
 *
 * 相交与任意命中阶段不切：它们的 report_ray_intersection、ignore_ray_intersection
 * 与 terminate_ray 在遍历回调里内联，切分对这三个指令是未实现的路径。
 */

/* 段号：0 与 1 保留，分配的段号从 2 起。 */
#define PANVK_RT_SEGMENT_EXIT 0u
#define PANVK_RT_SEGMENT_TRAVERSAL 1u
#define PANVK_RT_SEGMENT_FIRST 2u

/* 段的"返回"标记：段结束时 rt.next 仍是这个值，表示这一段没有发出调用，应当弹掉
 * 栈里的返回项并回到记下的恢复段。组句柄在表里查不到目标阶段（零组、组里没有那
 * 类阶段）时也给出这个值，使调用按"没有目标阶段"的方式直接返回。
 *
 * 它与 0、1 及任何分配的段号都不相等，弹栈与段号分派都按它判定。 */
#define PANVK_RT_SEGMENT_RETURN 0xffffffffu

/* 深递归跨提交续跑（只有 is_recursive && maxPipelineRayRecursionDepth >= 8 的循环
 * 调度路径编进着色器与派发侧）。每个应用调用在临时全局状态缓冲里有一条记录：头部
 * 固定 144 字节（状态字、rt.next、栈指针、续跑轮次与全部循环携带状态变量），后面
 * 是当前活栈 [0, stack_ptr)；记录步长按 16 字节对齐。派发侧把一次深层派发录成 4
 * 个连续计算包，前 3 包每包至多走满二叉树总趟数 2^(max_depth+1) 的 1/4（即
 * 2^(max_depth-1)）后存盘退出，第 4 包不再限制，保证任意调用图都能跑完；浅递归与
 * 非递归管线不编续跑代码。 */
#define PANVK_RT_CONTINUATION_MIN_DEPTH 8u
#define PANVK_RT_CONTINUATION_PACKETS 4u
#define PANVK_RT_CONTINUATION_LIMITED_ROUNDS (PANVK_RT_CONTINUATION_PACKETS - 1u)
/* csf/panvk_vX_cmd_dispatch.c 不包含本 NIR 头，本地另有两份同值定义
 * （PANVK_RT_DISPATCH_PACKETS、PANVK_RT_DISPATCH_CONTINUATION_BIT）；两处各加
 * static_assert 锁住当前取值，改动本组宏或标志位必须同步两处。 */
static_assert(PANVK_RT_CONTINUATION_PACKETS == 4u,
              "update panvk_vX_cmd_dispatch.c PANVK_RT_DISPATCH_PACKETS together");
#define PANVK_RT_CONTINUATION_HEADER_SIZE 144u
#define PANVK_RT_CONTINUATION_STATUS_OFFSET 0u
#define PANVK_RT_CONTINUATION_STATUS_FRESH 0u
#define PANVK_RT_CONTINUATION_STATUS_PAUSED 1u
#define PANVK_RT_CONTINUATION_STATUS_DONE 2u
/* 单次 vkCmdTraceRays 给续跑状态缓冲设的上限；本次实际启动的调用者数需要超过它时表里
 * 的状态地址为 0，着色器退回原来的一趟直跑，结果不变。分配失败时
 * panvk_cmd_alloc_dev_mem 已给命令缓冲置 OOM 错，同样返回 0（命令缓冲错误语义不变）。 */
#define PANVK_RT_CONTINUATION_MAX_BYTES (16u * 1024u * 1024u)
/* panvk_rt_dispatch 在 state.rt_dispatch_force_pieces 的高位打的续跑标记，低位仍是
 * 强制拆分片数（csf/panvk_vX_cmd_dispatch.c 对应使用）。 */
#define PANVK_RT_DISPATCH_CONTINUATION_FLAG 0x80000000u
static_assert(PANVK_RT_DISPATCH_CONTINUATION_FLAG == 0x80000000u,
              "update panvk_vX_cmd_dispatch.c PANVK_RT_DISPATCH_CONTINUATION_BIT "
              "together");

/* 命令表的扩展：紧接 VkTraceRaysIndirectCommand2KHR 之后放 64 位续跑状态缓冲地址。 */
struct panvk_rt_trace_table {
   VkTraceRaysIndirectCommand2KHR cmd;
   uint64_t continuation_state;
};

static_assert(offsetof(struct panvk_rt_trace_table, continuation_state) ==
                 sizeof(VkTraceRaysIndirectCommand2KHR),
              "the continuation state address must follow the Vk trace rays command");
#define PANVK_RT_CONTINUATION_TABLE_STATE_OFFSET                                \
   ((uint32_t)offsetof(struct panvk_rt_trace_table, continuation_state))

static inline uint32_t
panvk_rt_continuation_stride(uint32_t stack_capacity)
{
   const uint64_t bytes =
      (uint64_t)PANVK_RT_CONTINUATION_HEADER_SIZE + stack_capacity;

   return (uint32_t)((bytes + 15u) & ~(uint64_t)15u);
}

static inline uint64_t
panvk_rt_continuation_buffer_bytes(uint64_t invocations, uint32_t stack_capacity)
{
   const uint64_t stride = panvk_rt_continuation_stride(stack_capacity);

   if (invocations == 0 || stride == 0 || invocations > UINT64_MAX / stride)
      return 0;

   return invocations * stride;
}

/* 一次直接派发的续跑状态缓冲字节数。记录条数是**实际启动的调用者数**
 * （派发组数 × 每工作组线程数），不是 width × height × depth：swizzle=1 的小块排布
 * 下 4×4 边界外还有越界格子与折行多出来的组，它们的 linear_index 仍落在本次启动范围
 * 内（着色器入口的越界检查会挡掉不写状态，但活跃调用者的 linear_index 也可能超过
 * width × height × depth，如 5×4 的合法下标可到 24、26）。分配不足会让活跃调用者写到
 * 状态缓冲之外。超过 PANVK_RT_CONTINUATION_MAX_BYTES 或维度超限时返回 0（退回直跑）。 */
uint64_t
panvk_rt_continuation_state_bytes(uint32_t width, uint32_t height,
                                  uint32_t depth, bool swizzle,
                                  uint32_t stack_capacity);

/* 前 3 包的每包趟数上限：满二叉树总趟数 2^(max_depth+1) 按 4 包均分，每包
 * 2^(max_depth-1) 趟。上界 16384（对应 max_depth >= 15）防移位溢出。 */
static inline uint32_t
panvk_rt_continuation_step_limit(uint32_t max_depth)
{
   if (max_depth < 2u)
      return 1u;

   const uint32_t shift = max_depth - 1u;

   return shift >= 14u ? 16384u : (1u << shift);
}

/* 栈帧与返回项的对齐字节数。返回项是 32 位段号，按 4 字节对齐存放（一个暂存区
 * 字），与切分时的栈对齐相同。
 *
 * 取 4 而不是 16：帧里的每一项都是 32 位字（载荷、命中属性区、命中对象的字段、
 * 跨调用点的 SSA 溢出槽），暂存区在预处理时拆成 32 位字数组（nir_lower_scratch_to_var
 * 把整段暂存区换成长度 scratch_size / 4 的 uint 数组），自然布局下每个字 4 字节，
 * 因此 4 字节对齐对读写没有额外要求；按 16 对齐只是每一层白占 12 字节的步进空洞。
 * 深度 15 的一条递归光线有 15 层，每层少 12 字节就是容量少 180 字节，落到每线程
 * TLS 上也是 180 字节，直接决定每线程栈落在哪一档 2 的幂（见 panvk_rt_stack.h 的
 * 文件头）。 */
#define PANVK_RT_STACK_ALIGNMENT 4u

/* 两个调度变量的固定名。内联段时按名字找（与载荷、命中属性两个基址变量的做法
 * 相同）。 */
#define PANVK_RT_NEXT_VAR "rt.next"
#define PANVK_RT_STACK_PTR_VAR "rt.stack_ptr"

/* 遍历之后跑不跑最近命中或未命中。普通 trace_ray 置真；命中对象的
 * hit_object_trace_ray 置假，遍历段跑完直接回到调用方的恢复段（它只做遍历，着色由
 * 随后的 hit_object_execute_shader 发起）。是布尔变量而不是整数：这个值直接当 if
 * 的条件用，整数当条件不是合法的 NIR（nir_opt_dead_cf 读它的常量时报
 * nir.h 的 i == 0 || i == -1）。 */
#define PANVK_RT_DISPATCH_VAR "rt.dispatch"

/* 栈的约定，与 RADV 的 CPS 相同，只把 64 位的"恢复着色器地址"换成 32 位段号
 * （mesa:src/amd/vulkan/nir/radv_nir_rt_stage_cps.c 第 151～157、192～258 行）：
 *
 *   每一层（一个阶段的一次执行）的帧从栈指针 S 起：
 *      [S, S + 局部变量)        阶段的局部变量；最近命中阶段的前
 *                               PANVK_RT_MAX_HIT_ATTRIB_SIZE 字节是命中属性。
 *                               命中对象变量也在这里（功能局部变量，切分之前整体
 *                               降到帧里），跨调用点存活、按层各有一份
 *      [S + 局部变量, S + 帧大小) 切分存下的、跨过调用点仍要用的 SSA 值
 *   段里的暂存区读写都是相对 S 的偏移，降低时加上栈指针。
 *
 *   调用点（trace_ray / execute_callable，以及换成这两条的命中对象
 *   hit_object_trace_ray / hit_object_execute_shader）：
 *      stack_ptr = S + 帧大小        帧大小 = align(调用点的栈字节数,
 *                                                PANVK_RT_STACK_ALIGNMENT)
 *      在 stack_ptr 处存返回项（恢复段号），按 PANVK_RT_STACK_ALIGNMENT 对齐
 *      stack_ptr = S + 帧大小 + PANVK_RT_STACK_ALIGNMENT    被调一层的帧底
 *      被调者的载荷基址 = 调用方载荷在本层帧里的偏移 - 帧大小 -
 *                         PANVK_RT_STACK_ALIGNMENT
 *   恢复段开头：stack_ptr -= 帧大小
 *   返回：stack_ptr -= PANVK_RT_STACK_ALIGNMENT，读 stack_ptr 处的返回项，按它继续
 *
 * 于是调用者的局部变量与存下的值在 [S, S+帧大小)，返回项在 S+帧大小，被调者从
 * S+帧大小+PANVK_RT_STACK_ALIGNMENT 开始；被调者按它自己的栈指针加载荷基址读写，
 * 正好落回调用方的载荷变量。被调者结束时弹 PANVK_RT_STACK_ALIGNMENT 得到返回项，
 * 恢复段再弹帧大小回到 S，从 [S, S+帧大小) 取回局部变量与存下的值。
 *
 * 恢复段省掉的只是"独占一趟"：被调者返回时弹出来的段号若是恢复段，调度循环就在同一
 * 趟里接着跑它——弹帧、跑段内代码、段末处置再弹返回项，一路接下去。这条对**所有**
 * 恢复段成立，不看调用点之后还有没有代码（有代码的恢复段跑的就是那段代码，弹帧仍由
 * 段首的 rt_resume 降法做）。栈的约定不变——帧照旧由恢复段弹掉，返回项照旧由段末处
 * 置弹掉，两者只是不再各占一趟（见 panvk_nir_rt_calls.c 的同趟续跑相）。
 * 遍历段在被调一层的位置上运行（栈指针已是被调一层的帧底），命中属性写在这一层的
 * 帧底；任意命中与相交阶段内联在遍历段里，不按栈指针寻址（见
 * panvk_nir_rt_calls.c 的遍历段）。
 *
 * 一个阶段的栈大小是 max(局部变量按 PANVK_RT_STACK_ALIGNMENT 取整, 各调用点的帧大小 +
 * PANVK_RT_STACK_ALIGNMENT)，记在 struct panvk_rt_stage_segments::stack_size，即
 * vkGetRayTracingShaderGroupStackSizeKHR 对它的回答。
 *
 * 两条不变量，调度循环靠它们保证不会无界循环：
 *   1. 段号 0 是退出。任何一段把 rt.next 置成 0 时循环结束，这是唯一的出口。
 *   2. 栈指针不小于初值。每一次压栈至少加 PANVK_RT_STACK_ALIGNMENT，每一次弹栈都对应
 *      先前的一次压栈，因此弹栈不会把栈指针压到初值之下；栈指针与初值相等时不能再
 *      弹栈，此时段结束即回到外层或退出。
 *
 * 同趟续跑相（同一趟里接连跑的恢复段与进入段）同样只靠这两条：每一轮要么弹掉
 * PANVK_RT_STACK_ALIGNMENT 字节的返回项（段正常结束），要么是
 * hit_object_execute_shader 压进一帧；前者以调用深度为界、后者以栈容量为界。发出
 * trace_ray 的恢复段把段号排成遍历段、发出 execute_callable 的排成可调用阶段的开头段，
 * 两者都不在这一相里，因此这两类调用之后这一趟就结束——一趟不会因为递归而变长。
 *
 * 栈占调度循环着色器暂存区开头的"栈容量"字节，栈指针的初值是 0，着色器自己的
 * 静态变量排在栈之后。栈容量在编译期定下（panvk_rt_stack.h 的
 * panvk_rt_stack_capacity），因为 PanVK 的预处理只给编译期声明的暂存区范围分配存储
 * （panvk_rt_stack.h 的文件头）。
 */

/* 循环调度路径的三个调度变量。它们是 nir_var_shader_temp 变量，与阶段的状态变量
 * 一样按名字或指针在段内联时接到外层着色器上。 */
struct panvk_nir_rt_call_state {
   /* 当前段的下一段：分配的段号、遍历段（1）、退出（0）或返回标记 */
   nir_variable *next;

   /* 暂存区栈的字节偏移，当前一层的帧底。调度循环的入口置 0 */
   nir_variable *stack_ptr;

   /* 遍历之后跑不跑最近命中或未命中（布尔，见 PANVK_RT_DISPATCH_VAR） */
   nir_variable *dispatch;
};

/* 在 shader 里建两个调度变量，填进 state。 */
void
panvk_nir_rt_call_state_init(nir_shader *shader,
                             struct panvk_nir_rt_call_state *state);

/* 遍历段的入口：用状态变量里存下的本次光线参数跑一遍遍历，两个回调里内联任意命中
 * 与相交阶段，结果留在状态变量里（rt.hit、rt.sbt_index 等）。它不内联最近命中与
 * 未命中：循环调度路径按命中结果把段号排到那两类阶段的开头段。
 *
 * 实现在 panvk_nir_rt_pipeline.c（两个回调用的是那里的内联与报告点降低）。声明放在
 * 本头是因为那一份头按"段"划分，这一边的使用者只包含本头。 */
void
panvk_nir_rt_trace_ray_traverse(nir_builder *b,
                                const struct panvk_nir_rt_trace_opts *opts);

/* 一个切出来的段。 */
struct panvk_rt_segment {
   /* 段号：开头段是所在阶段的首段号，恢复段按调用点的次序排在其后 */
   uint32_t number;

   /* 这一段的 NIR。开头段是原阶段着色器切分后的样子，恢复段是切分给出的副本 */
   nir_shader *nir;

   /* 这一段里建的状态变量与调度变量。把这一段内联进调度循环时按指针映射到外层
    * 着色器的同名变量（与阶段内联时的映射同一套）；这一段没有用到的变量也一并
    * 映射，避免克隆进外层。 */
   struct panvk_nir_rt_state state;
   struct panvk_nir_rt_call_state calls;
};

/* 一个调用点在切分之前的原样。
 *
 * 命中对象的两条调用（hit_object_trace_ray、hit_object_execute_shader）在切分之前
 * 换成切分认识的通用调用（trace_ray、execute_callable），调用点因此与普通的两条走
 * 同一条切分与压栈路径。换掉的原样记在这里，按 call_idx 排（切分按块与块内指令的
 * 次序给 call_idx，两者同一套次序）：
 *   - hit_object_trace：遍历之后不配色，恢复段开头把遍历结果写进命中对象；
 *   - hit_object_execute：调用点按命中对象的种类与着色器表下标选下一段。
 * 两者都要命中对象在调用方帧里的偏移（显式布局给的值，对象已整体降到帧里）。
 *
 * 两条紧邻、对象只被它们引用、两条交同一个载荷时，它们先融合成一条普通 trace_ray
 * （见 panvk_nir_rt_calls.c 的 panvk_rt_calls_fuse_hit_object_calls）：表里只留一个
 * 调用点，两项都为假、object_offset 为 0，对象也不再占帧里的地方。 */
struct panvk_rt_call_site {
   /* 命中对象在调用方帧里的字节偏移；不是命中对象的调用为 0 */
   uint32_t object_offset;

   /* 这次调用是 hit_object_trace_ray */
   bool hit_object_trace;

   /* 这次调用是 hit_object_execute_shader */
   bool hit_object_execute;
};

/* 一个阶段的全部段。相交与任意命中阶段不切，段数为 0。 */
struct panvk_rt_stage_segments {
   /* 阶段在 pipeline->stages 里的下标 */
   uint32_t stage_index;

   /* 阶段的种类 */
   mesa_shader_stage kind;

   /* 段数：1 + 恢复段数；不切的阶段为 0 */
   uint32_t segment_count;

   /* 开头段的段号；不切的阶段为 0 */
   uint32_t first_segment;

   /* segment_count 个段，第 i 个的段号是 first_segment + i；不切的阶段为 NULL */
   struct panvk_rt_segment *segments;

   /* 阶段的栈大小（字节，见上面的栈约定）；不切的阶段为 0 */
   uint32_t stack_size;

   /* 切分之前的调用点，按 call_idx 排（见 struct panvk_rt_call_site）；不切的阶段
    * 为 NULL */
   struct panvk_rt_call_site *call_sites;
   uint32_t call_count;
};

/* 组句柄到开头段号的表项：一个组里每一类能从段进入的阶段各一项。一般组的那一个
 * 阶段（光线生成、未命中或可调用）与命中组的最近命中各一项；任意命中与相交不从
 * 段进入（它们在遍历段里内联），没有表项。 */
struct panvk_rt_segment_entry {
   uint32_t handle;

   /* 目标阶段的种类（mesa_shader_stage 的值） */
   uint32_t stage;

   /* 目标阶段开头段的段号 */
   uint32_t enter_segment;
};

/* 整条管线的段号表（struct panvk_rt_segments）在 panvk_rt_pipeline.h：管线对象按值
 * 持有它，这一边只填它、读它。 */

/* 切分一条管线并降调用、恢复与段末返回，填 segments。
 *
 * 做事：按 pipeline->stages 的次序逐个阶段克隆 NIR、把恢复后仍要读的系统值移到
 * 入口、把局部变量与载荷、命中属性的访问降成相对帧底的暂存区读写（照 RADV 的
 * radv_nir_lower_rt_io_cps），跑 nir_lower_shader_calls（选项照 RADV：32 位偏移、
 * PANVK_RT_STACK_ALIGNMENT 字节栈对齐、局部化读）；然后按"阶段次序 × (1 + 该阶段的
 * 恢复段数)"从 2 起连续分配段号；再按组表
 * 建句柄到段号的表；最后逐段建状态变量与调度变量，把 trace_ray、execute_callable
 * 降成压栈加光线参数加段号赋值，把恢复段的 rt_resume 降成弹帧，把 halt 换成
 * return，并在每段进入处把 rt.next 置成返回标记。
 *
 * pipeline->stages 里的 NIR 不被改动：每个阶段先克隆一份。mem_ctx 持有切出的
 * 着色器与两张表，与管线对象同寿。阶段没有 NIR（库管线的记录）或不属于可切的四类
 * 时不切，段数为 0，段号也不占。
 *
 * opts 只用一项：可调用阶段的着色器表项地址（panvk_nir_rt_load_sbt_entry）。
 * 返回 false 表示没有一个阶段切出段（管线没有可切的阶段，或它们都没有 NIR）。 */
bool
panvk_nir_rt_calls_split(const struct panvk_rt_pipeline *pipeline,
                         const struct panvk_rt_compile_options *opts,
                         void *mem_ctx, struct panvk_rt_segments *segments);

/* 按组句柄取目标阶段的开头段号，生成一串比较与选择。kind 是目标阶段的种类（光线
 * 生成、最近命中、未命中或可调用）；表里没有匹配的句柄或这一类阶段时给出返回
 * 标记（PANVK_RT_SEGMENT_RETURN），使调用方按"没有目标阶段"直接返回。 */
nir_def *
panvk_nir_rt_calls_segment_for_handle(
   nir_builder *b, const struct panvk_rt_segments *segments, nir_def *handle,
   mesa_shader_stage kind);

/* 一个阶段用的栈大小（字节），作为缺省栈大小公式与栈容量的一项，也是
 * vkGetRayTracingShaderGroupStackSizeKHR 对该阶段着色器的回答。
 *
 * 循环调度路径取切分时量出的值（struct panvk_rt_stage_segments::stack_size，见上面
 * 的栈约定）。相交与任意命中不切段（内联在遍历段里，局部变量是调度循环着色器的
 * 静态变量），回答 0；它们写的命中属性在栈容量里另有预留。单体路径与库管线没有
 * 段表，回答 0：单体路径把全部阶段内联成一个直线程序，没有压栈、没有栈指针。
 * stage_index 越界时回答 0。 */
uint32_t
panvk_nir_rt_calls_stage_stack_size(const struct panvk_rt_pipeline *pipeline,
                                    uint32_t stage_index);

/* 各类阶段的栈大小在同一种类里的最大值，即规范的栈大小公式里的六项。 */
struct panvk_rt_kind_stack_sizes {
   uint32_t raygen;
   uint32_t closest_hit;
   uint32_t miss;
   uint32_t intersection;
   uint32_t any_hit;
   uint32_t callable;
};

struct panvk_rt_kind_stack_sizes
panvk_nir_rt_calls_kind_stack_sizes(const struct panvk_rt_pipeline *pipeline);

/* 每层帧开头留的命中属性区字节数：管线各阶段声明的命中属性块大小的最大值，按
 * PANVK_RT_STACK_ALIGNMENT 取整；下限 8（三角形的两个重心坐标总要写进被调一层的
 * 帧底，见 panvk_rt_hit_attrib_deref），上限 PANVK_RT_MAX_HIT_ATTRIB_SIZE（物理设备
 * 报告的 maxRayHitAttributeSize，建管线时已按它拒绝过超大的声明）。各阶段的命中属
 * 性变量排在它之后，因此它不小于任何一个阶段自己要读的那一块。
 *
 * 早先每层一律留 PANVK_RT_MAX_HIT_ATTRIB_SIZE 字节：应用只声明 8 字节（两个重心
 * 坐标）或完全不声明命中属性时白占 16～24 字节。这一块乘递归深度就是栈容量与实际
 * 需要的差：栈容量在 Valhall 暂存区里按 4 字节字降到每线程 TLS（panvk_rt_stack.h 的
 * 文件头），深度 15 时 16 字节之差是 60 字节的暂存区，落到每线程 TLS 上是下一档
 * 2 的幂，整块 TLS 因此翻倍。对齐从 16 降到 4 之后这里的上限也按 4 取整，8 字节的
 * 声明就停在 8 字节，不再被抬到 16。 */
static inline uint32_t
panvk_nir_rt_calls_hit_attrib_reserve(const struct panvk_rt_pipeline *pipeline)
{
   uint32_t size = 0;

   for (uint32_t i = 0; i < pipeline->stage_count; i++)
      size = MAX2(size, pipeline->stages[i].hit_attrib_size);

   /* 三角形的两个重心坐标总要写进被调一层的帧底（panvk_rt_hit_attrib_deref），因此
    * 下限是 8 字节；帧按 PANVK_RT_STACK_ALIGNMENT 排，8 字节的声明就停在 8。 */
   size = align(MAX2(size, 8u), PANVK_RT_STACK_ALIGNMENT);

   return MIN2(size, (uint32_t)PANVK_RT_MAX_HIT_ATTRIB_SIZE);
}

/* 循环调度路径编进着色器的栈容量（字节）：按各类阶段的栈大小交给
 * panvk_rt_stack.h 的 panvk_rt_stack_capacity，栈顶预留命中属性区
 * （panvk_nir_rt_calls_hit_attrib_reserve）。depth 是 maxPipelineRayRecursionDepth，
 * dynamic 表示管线带 VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR。要在
 * panvk_nir_rt_calls_split 之后调用。 */
uint32_t
panvk_nir_rt_calls_stack_capacity(const struct panvk_rt_pipeline *pipeline,
                                  uint32_t depth, bool dynamic);

/* 循环调度路径的整份着色器：把切好的段放进一个按段号分派的循环。
 *
 * 做事：建 MESA_SHADER_COMPUTE 的空着色器，工作组 16×1×1；入口算线性下标、越界
 * 返回；读光线生成表项、按组句柄算出第一段的段号（结果不在已分配的段号里时置 0）；
 * 随后是调度循环，一趟三步——段号为 0 时退出、为 1 时跑遍历段，否则按段号逐个 if
 * 内联第一相表里的段（进入分派前先置 0，没有段命中即退出）；随后是同趟续跑相，段号
 * 落在最近命中/未命中的开头段或任意恢复段上时就地接着跑，跑完再判，直到段号不在那一
 * 批里。段末的返回标记用暂存区里的返回项处理（见上面的栈约定）；最后跑系统值降低与
 * 收尾的几遍（降返回、全局变量降成局部、暂存区按显式布局降到 scratch）。
 *
 * 同趟续跑相是"一次 trace_ray 只占一趟"的来由：遍历段与它选出的最近命中或未命中开头
 * 段在同一趟里跑完，随后展开链上每一层的恢复段也在同一趟里接着跑（弹帧、跑段内代码、
 * 弹返回项），模型上整条光线只占 trav+2 趟（主机解释器实测深度 15 的一条光线 17 趟，
 * 见 tests/panvk_rt_spv_test.c 的 trips_max）。改之前进入段独占一趟、恢复段各独占一趟，
 * 一次 trace_ray 要走三趟（3×trav+2）；上一轮把进入段折进遍历趟（2×trav+2）；本轮把
 * 恢复段也折进来（trav+2）。每一段的代码在两张表里都只出现一次，两张表恰好分区且都按段
 * 号递增（主机编译期断言，见 panvk_rt_calls_check_partition）。
 *
 * segments 是 panvk_nir_rt_calls_split 填好的表（pipeline->segments）。
 * nir_options 来自设备，生成与编译用同一份。返回的 NIR 还没预处理，调用方要走一次
 * preprocess_nir 再送编译入口。
 *
 * stack_capacity 是栈容量（字节，panvk_rt_stack.h 的 panvk_rt_stack_capacity）：栈
 * 占暂存区开头这么多字节，栈指针从 0 起算，着色器自己的静态变量排在它之后。载荷
 * 不另留存储区，光线生成交给 trace_ray 的载荷就是它帧里的局部变量。
 * *scratch_size_out 给出暂存区总量（栈容量加静态变量），只用于写原因与日志。
 *
 * 返回 NULL 表示段表里一段都没有（管线没有可切的阶段）。 */
nir_shader *
panvk_nir_rt_calls_build_loop(
   const struct panvk_rt_pipeline *pipeline,
   const struct panvk_rt_compile_options *opts, VkPipelineCreateFlags2KHR flags,
   const struct nir_shader_compiler_options *nir_options,
   uint32_t stack_capacity, uint32_t *scratch_size_out);

#endif /* PANVK_NIR_RT_CALLS_H */
