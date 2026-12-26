/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 渲染通道推断的前端（模块文档 rk3588gpu-win/docs/d3d12/render-targets/pass-inference/）。
 *
 * D3D12 没有渲染通道：应用的命令列表把状态设置、清除、绘制与拷贝按任意次序
 * 录在一起，而 PanVK 在分块渲染 GPU 上画到附件时要把一段录制括在动态渲染的
 * 开与结束之间。本模块在命令列表对象里记通道状态（开着与否、开通道时的附件
 * 快照），按四个时机推进：
 *
 * - 绘制一侧的开通道请求（d3d12_cmd_pass_open_for_binding，绘制入口接上）：
 *   绑定与开通道时的快照相同就不动，不同先结束再按当前绑定开，没开直接开。
 * - 写入命令缓冲的录制入口与关闭：两个公共解析（d3d12_cmd_list_state.c 的
 *   d3d12_cmd_list_recording_target 与 d3d12_cmd_list_dispatch_target）回真之
 *   前结束开着的通道（拷贝、屏障、派发、立即写入、时间戳等不能落在通道里），
 *   关闭在录全屏障之前结束；复位把通道视为已关（新命令缓冲里没有通道）。
 * - 两种清除开的小通道（d3d12_cmd_rt.c 的 rt_clear_begin_pass）：开成之后把
 *   状态记成开着、快照记成只含该视图的一份，随即由清除入口结束。
 *
 * 开与结束都经设备后端表"绘制"一节的 cmd_begin_rendering 与 cmd_end_rendering，
 * 渲染参数按绑定快照算出（规则见 d3d12_cmd_pass.c 的文件头注释）。开或结束失
 * 败按后端失败处理（d3d12_cmd_list_backend_failed：进入出错态并报一次）；只在
 * 详细开关下写通道的开与关（关键行按 d3d12_log 的通行写法）。
 *
 * 文档：D12-RT-PASS
 */

#ifndef D3D12_CMD_PASS_H
#define D3D12_CMD_PASS_H

#include "d3d12_adapter.h"
#include "d3d12_texture_view.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_cmd_list;
struct d3d12_cmd_rt_targets;
struct d3d12_device;
struct d3d12_rpass_plan;

/* 无附件通道的渲染区域边长与层数：设备的帧缓冲上限。PanVK 一侧的取值是编译
 * 期常量（mesa 的 src/panfrost/vulkan/panvk_vX_physical_device.c：
 * maxFramebufferWidth 与 maxFramebufferHeight 为 1 << 14，maxFramebufferLayers
 * 为 256），前端经后端表取不到运行时上限，这里按同值定义；两侧之一改动时
 * 同步改这两个常量。 */
#define D3D12_CMD_PASS_FB_MAX_EXTENT 16384u
#define D3D12_CMD_PASS_FB_MAX_LAYERS 256u

/* ---- 整视图清除的推迟（待清表） -------------------------------------------- */

/* 整视图的清除可以先记下、不立刻开小通道（规则与依据见 d3d12_cmd_pass.c 的文
 * 件头注释"待清"一段）：同一视图再清时合并成一项；与已记的待清或开着的通道
 * 有子资源重叠时先兑现旧的；表满时全部兑现；立即执行的清除（带矩形）之前先
 * 兑现与它子资源重叠且面有交集的项；兑现就是开一个只含该视图、
 * LOAD_OP_CLEAR 的小通道随即结束。"同一视图"：view、resource、format、mip、
 * base_layer、layer_count、plane 七项相等（flags 是 DSV 的只读标志，不参与，
 * 同一个子资源的只读与可写 DSV 是同一个附件）；"子资源重叠"：resource 相等且
 * 非 0、mip 相等、层区间相交（平面不参与，DSV 记录的 plane 恒为 0）。 */

/* 一项待清：一个视图的记录与它的清除值。rec 是被清视图的 56 字节记录
 * （d3d12_texture_view.h），view 非 0；is_dsv 区分颜色与深度模板两种清除；
 * aspects 是要清的面（d3d12_device.h 的 D3D12_IMAGE_ASPECT_*）：颜色恒为
 * COLOR，深度模板为 DEPTH、STENCIL 或两者；颜色清除值按后端表的字段存放
 * （四个 32 位字按位，整数类别按位，d3d12_cmd_rt.c 的 rt_clear_value_bits 同
 * 一写法）。 */
struct d3d12_cmd_pass_clear {
   struct d3d12_texture_target_record rec; /* view 非 0 */
   bool is_dsv;
   uint32_t aspects;
   float color[4];
   float depth;
   uint32_t stencil;
};

/* 待清表的容量：8 个颜色槽加深度模板槽之外留出余量。表满时全部兑现再记新的，
 * 不丢清除。 */
#define D3D12_CMD_PASS_MAX_PENDING_CLEARS 16u

struct d3d12_cmd_pass_pending {
   uint32_t count;
   struct d3d12_cmd_pass_clear clears[D3D12_CMD_PASS_MAX_PENDING_CLEARS];
};

/* 命令列表内嵌的通道状态。binding 是开通道时的附件快照（与渲染目标绑定快照
 * 同一结构 struct d3d12_cmd_rt_targets，d3d12_cmd_rt.h），按需堆分配：首次开
 * 通道时分配（多数只做计算的列表不付这一份），复位清内容不释放，销毁释放；
 * 空指针表示还没有开过通道。open 为真时 binding 非空。字段由本文件的入口维
 * 护，另有两处直接写：两种清除开的小通道（d3d12_cmd_rt.c 的
 * rt_clear_begin_pass）与待清的兑现（d3d12_cmd_pass.c 的
 * cmd_pass_pending_execute）在开成之后写 open 与 binding，与绘制一侧的开通道
 * 请求同一写法。调用方经 d3d12_cmd_list_pass_rw（文件末尾）取读写指针。
 *
 * pending 是待清表：首次推迟清除时按需分配，复位清个数不释放，销毁释放；空
 * 指针表示没有待清。约 1.4 KB，放在堆上——命令列表对象在运行时给的固定大小
 * 私有内存里放不下。
 *
 * 显式通道（pfnBeginRenderPass 开的，d3d12_cmd_rpass.c）另记三个标志。
 * explicit_open 是逻辑状态：从 BeginRenderPass 到 EndRenderPass 一直为真，中途
 * 被屏障、查询等断开 Vulkan 渲染之后仍为真。explicit_depth 与 explicit_stencil
 * 是计划里挂到管线上的两面：断开之后的重开照这两面挂，不受 DSV 格式的平面数
 * 影响（D24S8 的通道只挂深度时，重开不挂模板）。复位与显式通道的结束清这三
 * 个标志。
 *
 * view_mask 是开着（或正在开）的通道的视图掩码（视图实例化的多视图，见
 * d3d12_vinst_rules.h）：开通道请求带着要用的掩码，与开着的通道不同时先结束再
 * 重开（加载一律 LOAD）；单视图通道为 0。显式通道在 BeginRenderPass 处开成 0，
 * 之后按绘制一侧的有效掩码重开；种清除开的小通道与兑现的待清都是 0。复位、
 * 结束与销毁清 0。
 *
 * forced 是本命令缓冲上已交给后端的强制采样数（d3d12_fsc_rules.h 的
 * plan.forced），也是当前通道的取值：一个渲染通道只有一个强制采样数，绘制一侧
 * 在取值变化时结束通道并以加载方式重开（d3d12_cmd_pass_open_for_draw）。0 表示
 * 不强制，命令缓冲新建时就是它，因此第一条取值为 0 的绘制不重复下发。drawn 表示
 * 当前通道里已经绘制过（取值已定下）：刚开的通道里还改取值不算变化，不切分。
 * 通道结束时取值归 0，之后由别的入口开的通道（清除、兑现待清、显式通道）因此不
 * 继承上一个通道的取值。
 *
 * layer_count 是开着的通道交给后端的层数（layerCount）。只在没有附件的通道上
 * 参与"绑定相同"的判断：有附件时层数由附件定下，与绑定同时相同；没有附件时
 * 层数按绑定的管线定（d3d12_cmd_pass_draw_layer_count），与这次绘制要的不同时
 * 先结束再重开（推断与显式两种通道相同）。两种清除开的小通道与兑现的待清都有
 * 附件，不写这一项。复位、结束与销毁清 0。 */
struct d3d12_cmd_pass {
   bool open;
   bool explicit_open;
   bool explicit_depth;
   bool explicit_stencil;
   bool drawn;
   uint32_t view_mask;
   uint32_t forced;
   uint32_t layer_count;
   struct d3d12_cmd_rt_targets *binding;
   struct d3d12_cmd_pass_pending *pending;
};

/* 复位命令列表时的通道状态收尾：通道视为已关，快照清内容不释放（下一次开
 * 通道复用这份内存）。pass 为空时什么也不做。 */
void
d3d12_cmd_pass_reset(struct d3d12_cmd_pass *pass);

/* 销毁命令列表时的通道状态收尾：释放快照并把状态清零。pass 为空时什么也不
 * 做。 */
void
d3d12_cmd_pass_cleanup(struct d3d12_cmd_pass *pass);

/* 通道结束之后的附件写入屏障（一条全局内存屏障的四个掩码，位与 Vulkan 的
 * VkPipelineStageFlagBits2、VkAccessFlagBits2 逐位相同，见 d3d12_cmd_rules.h）。
 *
 * D3D12 里同一个渲染目标或深度模板视图上先后的清除与绘制按录制次序生效，不要
 * 应用插屏障；Vulkan 的两个渲染通道之间没有这种隐含次序，PanVK 在 CSF 上把相
 * 邻两个通道的分块作业排进同一条片元队列而不等前一个完成（等待只来自屏障，
 * src/panfrost/vulkan/csf/panvk_vX_cmd_buffer.c 的 collect_cs_deps），后一个通道
 * 以 LOAD 预载的附件可能读到前一个通道还没有写回的内容。做法同 vkd3d-proton
 * 在分块 GPU（含 PanVK）上每个渲染通道结束后的屏障
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:3656-3700]：通道有颜色附件
 * 时颜色输出写 → 颜色输出读写，有深度模板附件时早、晚两段片元测试的深度模板
 * 写 → 深度模板读写。
 *
 * binding 是结束的通道的附件快照；颜色槽里视图非 0 的算颜色附件，has_dsv 且
 * 视图非 0 算深度模板附件。两者都没有（无附件通道或空指针）回假、*out 清零，
 * 不录屏障；否则回真并填 *out。 */
struct d3d12_cmd_pass_end_sync {
   uint64_t src_stages;
   uint64_t src_access;
   uint64_t dst_stages;
   uint64_t dst_access;
};

bool
d3d12_cmd_pass_end_sync_masks(const struct d3d12_cmd_rt_targets *binding,
                              struct d3d12_cmd_pass_end_sync *out);

/* 结束开着的渲染通道：没有开着的通道回真、不调后端。开着时经后端表的
 * cmd_end_rendering 结束，随即按结束的通道的附件录一条附件写入屏障
 * （d3d12_cmd_pass_end_sync_masks）；成功把通道记为已关并回真。结束失败按后端
 * 失败处理（列表进入出错态并报一次）并回假；结束失败的通道保持开着——命令缓
 * 冲里的通道还没有结束，关闭时的收尾再结束一次。屏障失败同样按后端失败处理并
 * 回假，此时通道已经结束、记为已关。hCommandList 是后端失败回报用的句柄，dev
 * 与 cmdbuf 是设备对象与当前命令缓冲。 */
bool
d3d12_cmd_pass_end(struct d3d12_cmd_pass *pass,
                   D3D12DDI_HCOMMANDLIST hCommandList,
                   struct d3d12_device *dev, void *cmdbuf);

/* 绘制一侧的开通道请求：绘制前按当前绑定开通道。targets 是命令列表当前的
 * 渲染目标绑定快照（d3d12_cmd_rt.h 的只读指针；还没有绑定过时传空，按无附
 * 件开）。通道开着且绑定与快照相同回真、不动；绑定不同先结束（结束失败按
 * d3d12_cmd_pass_end 的规则回假）再按当前绑定开；没开直接开。开通道前并入
 * 待清：待清项与本次绑定是同一附件、且覆盖整个渲染区域与全部层时，该附件的
 * 加载方式改为 LOAD_OP_CLEAR 并带清除值、从表里删去；与新附件子资源重叠而不
 * 能并入的项在开通道之前兑现；其余留在表里（规则见 d3d12_cmd_pass.c 的
 * cmd_pass_merge_pending）。开失败按后端失败处理并回假，通道保持已关；快照
 * 的分配失败写一行原因、回假（快照在开通道之前备好，分配失败时通道还没有
 * 开，这一次请求不成立，列表不进出错态）。 */
bool
d3d12_cmd_pass_open_for_binding(struct d3d12_cmd_pass *pass,
                                D3D12DDI_HCOMMANDLIST hCommandList,
                                struct d3d12_device *dev, void *cmdbuf,
                                const struct d3d12_cmd_rt_targets *targets);

/* 带上视图掩码的开通道请求（视图实例化的绘制一侧用；其余调用处用上面那个，
 * 相当于掩码 0）。规则相同，另有一条：通道记着开通道时的掩码（pass 的
 * view_mask），与这次给的 view_mask 不同时按"绑定不同"处理——先结束再开，重
 * 开的加载一律 LOAD（多视图通道里只有 viewMask 选中的视图有内容，按原样
 * 重开即可）。view_mask 非 0 时渲染参数的 viewMask 取它；0 表示单视图，与
 * 上面的入口逐条相同。 */
bool
d3d12_cmd_pass_open_for_binding_mask(
   struct d3d12_cmd_pass *pass, D3D12DDI_HCOMMANDLIST hCommandList,
   struct d3d12_device *dev, void *cmdbuf,
   const struct d3d12_cmd_rt_targets *targets, uint32_t view_mask);

/* 绘制前的开通道请求：规则与上面两个入口相同，另把这一次绘制用的强制采样数
 * （管线状态的 plan.forced）交给后端。通道里已用的取值与它相同（含都是 0）时不下
 * 发；通道刚开、还没有绘制时把取值改成这一次的；取值不同时先结束当前通道（存储
 * 一律 STORE），再按同一组附件以加载方式（LOAD）重开，然后下发新的取值。一个渲染
 * 通道只有一个强制采样数：后端按通道开始时的取值写帧缓冲描述符、采样位置表与绘制
 * 描述符，通道开成之后改取值会被它拒绝。
 *
 * 显式渲染通道（pfnBeginRenderPass 开着的通道，含被屏障断开之后的重开）里不切分、
 * 不交取值：显式通道的加载与存储由应用指定，驱动中途切分会改变应用指定的存储与
 * 解析时机，通道里沿用开始时的取值。取值不同时写一行原因（命令列表、旧值、新值；
 * 同一对取值只写第一次）。
 *
 * forced 取 0、1、4、8、16（管线状态的计划）；0 表示不强制，也是命令缓冲新建
 * 时的取值。
 *
 * layered 为真表示这一次绘制的管线写层号（最后一个光栅前阶段输出
 * SV_RenderTargetArrayIndex）或带视图实例化。没有附件时通道层数按它取
 * （d3d12_cmd_pass_draw_layer_count）；开着的无附件通道的层数与它要的不同时按
 * "绑定不同"处理：先结束再开，加载一律 LOAD。显式通道同一规则：没有附件时
 * BeginRenderPass 开出 1 层，绘制要的层数不同时结束再开，三个显式标志不变，
 * 重开照显式通道记下的面挂、不交取值；有附件时层数随附件定下，不重开。 */
bool
d3d12_cmd_pass_open_for_draw(struct d3d12_cmd_pass *pass,
                             D3D12DDI_HCOMMANDLIST hCommandList,
                             struct d3d12_device *dev, void *cmdbuf,
                             const struct d3d12_cmd_rt_targets *targets,
                             uint32_t view_mask, unsigned forced, bool layered);

/* 按绑定快照算出的渲染区域（开通道时交给后端的 renderArea，原点 (0, 0)）：宽
 * 与高各取非空附件（颜色与深度模板）该 mip 尺寸的最小值，没有非空附件或
 * targets 为空时取设备的帧缓冲上限 D3D12_CMD_PASS_FB_MAX_EXTENT。开通道与绘制
 * 一侧钳裁剪框（d3d12_cmd_draw.c）共用这一份规则。 */
void
d3d12_cmd_pass_render_area(const struct d3d12_cmd_rt_targets *targets,
                           uint32_t *width, uint32_t *height);

/* 按绑定快照开出的通道层数（交给后端的 layerCount）：非空附件（颜色与深度模板）
 * 的层数取最小，再不大于设备的帧缓冲上限 D3D12_CMD_PASS_FB_MAX_LAYERS；没有非空
 * 附件或 targets 为空时取这个上限。开通道请求
 * （d3d12_cmd_pass_open_for_binding）以它为层数；
 * d3d12_cmd_pass_draw_layer_count 在有附件时取它，绘制一侧判逐视图展开的层号
 * 越界（d3d12_cmd_draw.c）经后者使用这一结果：着色器写的层号不小于通道层数时
 * Vulkan 不保证画进哪一层，Mali 的层号输出只取低 8 位。 */
uint32_t
d3d12_cmd_pass_layer_count(const struct d3d12_cmd_rt_targets *targets);

/* 绘制一侧开出的通道层数：有非空附件时与 d3d12_cmd_pass_layer_count 相同；没有
 * 非空附件（或 targets 为空）时，layered 为真取上限
 * D3D12_CMD_PASS_FB_MAX_LAYERS，为假取 1。
 *
 * 不写层号、不带视图实例化的管线只画进 0 号层（Vulkan："If the last active
 * pre-rasterization shader stage shader entry point's interface does not include
 * a variable decorated with Layer, then the first layer is used"），无附件时层数
 * 取 1 不改变结果。平铺架构上平铺器为每层建分块列表，堆的占用随层数线性增长，
 * 256 层的无附件通道会把平铺器堆用满。写层号的管线保持上限：规范对不小于通道
 * 层数的层号只写 "may"（primitives may still be rasterized, fragment shaders
 * may be executed），不保证片元着色器执行，取 1 会丢掉写进其余层的片元的
 * UAV 写入。推断与显式两种通道的开通道、绘制一侧判逐视图展开的层号越界
 * （d3d12_cmd_draw.c）共用这一份规则；显式通道开通道时还没有管线，按 layered
 * 为假取。vkd3d-proton 无附件时一律取上限，见 d3d12_cmd_pass.c 的文件头。 */
uint32_t
d3d12_cmd_pass_draw_layer_count(const struct d3d12_cmd_rt_targets *targets,
                                bool layered);

/* 显式渲染通道的开通道（pfnBeginRenderPass，d3d12_cmd_rpass.c 调用）：渲染参
 * 数先从绑定快照算出（与绘制一侧的开通道请求同一份规则：颜色按槽位、加载
 * LOAD、深度模板按 DSV 格式的平面挂），再按计划改：各颜色槽与深度模板两面的
 * 加载方式与清除值取计划，挂到管线上的面取计划（不挂的面从 params 里去掉，两
 * 面都不挂时视图一并去掉）。层数取 d3d12_cmd_pass_draw_layer_count(targets,
 * false)：有附件时是附件层数，没有附件时是 1（之后的绘制按绑定的管线结束再开，
 * 见 d3d12_cmd_pass_open_for_draw）。随即经后端表的 cmd_begin_rendering 开
 * Vulkan 渲染，成功之后把快照记进 pass->binding、记下三种显式状态标志。
 *
 * 待清不并入：调用方经 d3d12_cmd_list_recording_target 已经兑现全部待清，显式
 * 通道的加载方式只由应用的开始访问决定。开失败按后端失败处理（列表进入出错
 * 态并报一次）并回假，通道保持已关、显式状态不复位。快照的分配失败写一行原
 * 因、回假，列表不进出错态（快照在开通道之前备好，这一次请求不成立）。 */
bool
d3d12_cmd_pass_open_explicit(struct d3d12_cmd_pass *pass,
                             D3D12DDI_HCOMMANDLIST hCommandList,
                             struct d3d12_device *dev, void *cmdbuf,
                             const struct d3d12_cmd_rt_targets *targets,
                             const struct d3d12_rpass_plan *plan);

/* 显式渲染通道结束时的状态收尾（pfnEndRenderPass 收掉 Vulkan 渲染之后调用）：
 * 三个显式标志清零、开通道时的快照清内容（RTV、DSV 不传播出通道）。待清表不
 * 动。pass 为空时什么也不做。 */
void
d3d12_cmd_pass_explicit_end(struct d3d12_cmd_pass *pass);

/* ---- 整视图清除的推迟（待清表） -------------------------------------------- */

/* 两条记录是否同一视图：view、resource、format、mip、base_layer、layer_count、
 * plane 七项相等（flags 不比）。a 或 b 为 NULL 指针、或任一条的 view 为 0
 * （空记录）时回假。 */
bool
d3d12_cmd_pass_record_same(const struct d3d12_texture_target_record *a,
                           const struct d3d12_texture_target_record *b);

/* 两条记录的子资源是否重叠：resource 相等且非 0、mip 相等、层区间相交（按
 * 64 位算，覆盖回绕）。a 或 b 为 NULL 指针、或任一条的 view 为 0（空记录）
 * 时回假。 */
bool
d3d12_cmd_pass_record_overlap(const struct d3d12_texture_target_record *a,
                              const struct d3d12_texture_target_record *b);

/* 一项待清是否要在一次立即执行的清除之前先执行：两条记录的子资源重叠
 * （d3d12_cmd_pass_record_overlap，同一视图也算重叠）且要清的面有交集
 * （pending_aspects 与 aspects 按位与非 0，面位是 d3d12_device.h 的
 * D3D12_IMAGE_ASPECT_*）。例：同一 DSV 只挂着深度（0x2）时，只清模板（0x4）的
 * 立即清除回假，深度与模板一起清回真。纯判定，不读命令列表。 */
bool
d3d12_cmd_pass_pending_overlaps(
   const struct d3d12_texture_target_record *pending_rec,
   uint32_t pending_aspects, const struct d3d12_texture_target_record *rec,
   uint32_t aspects);

/* 把一项整视图清除记为待清（规则见 .c）。回真表示已处理（已记下，或途中后端
 * 失败、列表已进出错态）；回假只在待清表分配失败时，调用方照旧立即清除。 */
bool
d3d12_cmd_pass_defer_clear(struct d3d12_cmd_pass *pass,
                           D3D12DDI_HCOMMANDLIST hCommandList,
                           struct d3d12_device *dev, void *cmdbuf,
                           const struct d3d12_cmd_pass_clear *clear);

/* 兑现全部待清：先结束开着的通道，再按记下的次序逐项开 LOAD_OP_CLEAR 的小通
 * 道并结束。成功回真、表清空；任一步后端失败回假、表清空（列表已进出错态）。
 * 没有待清时回真、不调后端、不结束通道。 */
bool
d3d12_cmd_pass_flush_pending(struct d3d12_cmd_pass *pass,
                             D3D12DDI_HCOMMANDLIST hCommandList,
                             struct d3d12_device *dev, void *cmdbuf);

/* 立即执行的清除（带矩形、或视图在开着的通道之外而不能推迟）开小通道之前调
 * 用：按记下的次序执行与本次清除重叠的待清项（判定为
 * d3d12_cmd_pass_pending_overlaps，rec 与 aspects 是本次清除的视图记录与要清
 * 的面），不重叠的项按原次序留在表里，以免失去并入下一个渲染通道的机会。
 * D3D12 命令列表里的操作按录制次序生效，挂起的整视图清除录在前，必须在后录的
 * 矩形清除之前落到命令缓冲里，否则会盖掉矩形。有要执行的项时先结束开着的通
 * 道；每执行一项写一行详细日志（entry 是触发的入口名）。没有重叠的项时回真、
 * 不调后端、不结束通道；执行成功回真；任一步后端失败回假、表清空（列表已进出
 * 错态）。pass、待清表或 rec 为空时回真。 */
bool
d3d12_cmd_pass_flush_overlapping(struct d3d12_cmd_pass *pass,
                                 D3D12DDI_HCOMMANDLIST hCommandList,
                                 struct d3d12_device *dev, void *cmdbuf,
                                 const char *entry,
                                 const struct d3d12_texture_target_record *rec,
                                 uint32_t aspects);

/* 丢掉全部待清、不调后端（出错态的关闭用）。pass 为空时什么也不做。 */
void
d3d12_cmd_pass_drop_pending(struct d3d12_cmd_pass *pass);

/* 命令列表内嵌通道状态的读写指针：绘制一侧的开通道请求与单测经它取状态。
 * 没有建出的列表回空。实现在 d3d12_cmd_list_state.c（对象字段在私有头
 * d3d12_cmd_list_state.h，对外不透明）。 */
struct d3d12_cmd_pass *
d3d12_cmd_list_pass_rw(struct d3d12_cmd_list *list);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_PASS_H */
