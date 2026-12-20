/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 输入装配、动态状态与两类绘制（模块文档 rk3588gpu-win/docs/d3d12/draw/draws/ 与
 * rk3588gpu-win/docs/d3d12/draw/dynamic-state/）。
 *
 * 命令列表表的三个输入装配入口（拓扑下标 24、索引缓冲 45、顶点缓冲 46）、八
 * 个动态状态入口（视口 25、裁剪框 26、混合系数 27、模板参考值 28、深度范围 51、
 * 正反面模板参考值 70、深度偏移 71、条带切断 72）与视图实例掩码（57）把参数存进命令列表
 * 内嵌的绘制状态
 * （struct d3d12_cmd_draw_state），只存状态，不写命令缓冲、不经后端表：绘制
 * 一侧在绘制前按脏位把它们刷新进当前命令缓冲（动态状态的刷新是本模块的
 * d3d12_cmd_draw_flush_dynamic）。条带切断在绘制一侧按"设过取列表值、否则取
 * 管线状态的值"判图元重启，没有单独的刷新步骤。
 *
 * 三个绘制入口（DrawInstanced 下标 2、DrawIndexedInstanced 下标 3 与网格绘制的
 * DispatchMesh 下标 67）按下面的
 * 次序把状态刷新进当前命令缓冲再录绘制：按管线状态的视图实例化摘要算有效层
 * 掩码与变体下标（不带视图实例化的管线掩码 0、下标 0）→ 开渲染通道（带掩码，
 * d3d12_cmd_pass.h 的开通道请求）→ 管线状态与五段着色器（管线状态或变体下标
 * 与当前不同的重交，外壳与域两段随管线状态交）→ 属性格式与偏移替换（引用到
 * 未绑定槽的属性换成取零格式且偏移置 0，记账见下面状态里的 vaf 两项；间接执
 * 行改状态的签名改写的槽按已绑定处理，见 d3d12_cmd_draw_override）→ 拓扑与
 * 条带切断（补丁拓扑另设
 * 补丁控制点数，个数取拓扑减 32）→ 顶点与索引缓冲（只刷管线状态顶点输入引用到
 * 的绑定，未绑定槽与零绑定改绑设备级全零顶点缓冲）→ 动态状态 → 只读 DSV 下的
 * 深度模板写入 → 图形根参数上传 → 录绘制。绘制的拒绝写原因、跳
 * 过，不进出错态（没有管线状态或不是图形管线状态、图形根签名摘要四项不符、
 * 拓扑未设或表外或与管线状态的拓扑类型不符——补丁拓扑配非细分管线状态、
 * 非补丁拓扑配细分管线状态都是类型不符、带邻接的拓扑而内部设备没有启用
 * geometryShader、带索引绘制没有索引缓冲（签名带索引缓冲
 * 参数的间接执行除外）、管线状态的采样数与绑定的附件不符、有效层掩码为 0、
 * 附件的层数少于掩码选中的最高层加 1）；个数为 0 的绘制什么也不做。视口或裁剪
 * 框个数为 0 不跳过：刷新一侧照 vkd3d-proton 设占位视口与空裁剪框。
 *
 * 状态里存的是换算后的取值：顶点与索引缓冲的 GPU 地址经设备查找表
 * （d3d12_va_map.h）换成后端缓冲与缓冲里的偏移，大小截到登记的区间之内；拓
 * 扑存 DDI 的原值，换算与分类在刷新一侧按 d3d12_draw_rules.h 判；视口与裁剪
 * 框在入口里按 d3d12_draw_rules.h 换算（视口 Y 翻转、深度钳位，裁剪框 RECT
 * 折偏移与宽高）。
 *
 * 十一个入口与设渲染目标（d3d12_cmd_rt.h）同一写法：按转换表核对录制态的先导
 * 是 d3d12_cmd_list_bind_target（d3d12_cmd_list.h），不经命令列表一方的两个
 * 公共解析（存状态不影响当前命令缓冲与开着的渲染通道）；地址查找表在设备对
 * 象上，经 d3d12_cmd_list_bind_device 取。拒绝写对象、字段与取值，同一原因
 * 只写第一次、之后计数（tasks/process.md 第 4 节）。
 *
 * 状态按需堆分配（多数只做计算的列表不必付这一份）：入口第一次存参数时分
 * 配，复位清内容不释放（d3d12_cmd_list.c），销毁时释放；对象只持指针。脏位
 * 在状态里：状态还没有分配（从未存过参数）时一切按"全脏"对待，设管线状态的
 * 置脏（d3d12_cmd_draw_dirty_graphics）在状态没有分配时不动作。
 *
 * 文档：D12-DRAW-DRAW
 */

#ifndef D3D12_CMD_DRAW_H
#define D3D12_CMD_DRAW_H

#include "d3d12_adapter.h"
#include "d3d12_device.h"
#include "d3d12_vinst_rules.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_cmd_list;

/* 顶点缓冲槽的个数上限：D3D12 的 32 个输入槽（IASetVertexBuffers 的 StartSlot
 * 加个数不越过的上限；SDK 头没有给这个上限的宏名）。 */
#define D3D12_CMD_DRAW_MAX_VERTEX_BUFFERS 32u

/* 视口与裁剪框的个数上限。D3D12 允许 16 个（SDK 头的
 * D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE），本驱动按这个数定
 * 状态里的数组；实际可用的个数取图形能力的有效上限（multiViewport 启用时为
 * min(16, maxViewports)，未启用时为 1，d3d12_draw_rules.h 的
 * d3d12_draw_viewport_limit）：个数大于有效上限时只存前几个、写一次原因。 */
#define D3D12_CMD_DRAW_MAX_VIEWPORTS 16u

/* 脏位：一类状态一位。复位与存参数置上，绘制一侧刷新成功后清。深度偏移的脏位
 * 在换管线状态后置上：管线状态的静态深度偏移不进命令缓冲（它是动态状态），
 * 换过之后要按新管线的值再设一次。 */
#define D3D12_CMD_DRAW_DIRTY_TOPOLOGY 0x1u
#define D3D12_CMD_DRAW_DIRTY_INDEX_BUFFER 0x2u
#define D3D12_CMD_DRAW_DIRTY_VERTEX_BUFFERS 0x4u
#define D3D12_CMD_DRAW_DIRTY_VIEWPORTS 0x8u
#define D3D12_CMD_DRAW_DIRTY_SCISSORS 0x10u
#define D3D12_CMD_DRAW_DIRTY_BLEND_CONSTANTS 0x20u
#define D3D12_CMD_DRAW_DIRTY_STENCIL_REFERENCE 0x40u
#define D3D12_CMD_DRAW_DIRTY_DEPTH_BIAS 0x80u
#define D3D12_CMD_DRAW_DIRTY_DEPTH_BOUNDS 0x100u
#define D3D12_CMD_DRAW_DIRTY_ALL                                             \
   (D3D12_CMD_DRAW_DIRTY_TOPOLOGY | D3D12_CMD_DRAW_DIRTY_INDEX_BUFFER |      \
    D3D12_CMD_DRAW_DIRTY_VERTEX_BUFFERS | D3D12_CMD_DRAW_DIRTY_VIEWPORTS |   \
    D3D12_CMD_DRAW_DIRTY_SCISSORS | D3D12_CMD_DRAW_DIRTY_BLEND_CONSTANTS |   \
    D3D12_CMD_DRAW_DIRTY_STENCIL_REFERENCE | D3D12_CMD_DRAW_DIRTY_DEPTH_BIAS | \
    D3D12_CMD_DRAW_DIRTY_DEPTH_BOUNDS)

/* 一个顶点缓冲槽的换算结果。buffer 为空是该槽解除（地址为 0 的视图与查不到
 * 的地址都解除；绘制刷新时改绑设备级全零顶点缓冲，偏移 0、步长 0）。 */
struct d3d12_cmd_draw_vertex_buffer {
   void *buffer;    /* 后端缓冲句柄（查找表交出的，前端只存与传） */
   uint64_t offset; /* 缓冲里的偏移（地址减登记区间的起点） */
   uint64_t size;   /* 视图的大小截到登记区间之内的取值 */
   uint32_t stride; /* 视图的步长原值 */
};

/* 命令列表内嵌的输入装配与动态状态。dirty 是脏位；topology_set 为假表示拓扑
 * 未设（原值 UNDEFINED 或还没有设过）；index_set 为假表示没有索引缓冲（没设
 * 过、传空视图、地址为 0 与查不到地址都解除）；顶点缓冲槽的 buffer 为空是该
 * 槽解除；视口与裁剪框的个数为 0 是未设。复位写出的初始状态：计数与参考值全
 * 零、混合系数 1、1、1、1（SDK 头 d3d12.h 的 D3D12_DEFAULT_BLEND_FACTOR_*）、
 * 深度范围 0 与 1、深度偏移与条带切断的"设过"为假、脏位全置。
 *
 * ds_write_set 起的三个字段是只读 DSV 下的深度模板写入（绘制前刷新
 * 次序里的一步）的记账：ds_write_set 为假表示当前命令缓冲里还没有设过（复位
 * 之后、或还没有绘制过），绘制一侧按管线状态与 DSV 只读标志算出要设的值，与
 * 记账的不同或还没有设过时经后端表的 cmd_set_depth_stencil_write 设一次并记
 * 下。这是从管线状态与绑定算出的派生值，不在九个脏位之内，复位清掉记账即可
 * （新命令缓冲里没有设过）。
 *
 * vaf_set 与 vaf_location_mask 是属性格式与偏移替换的记账（绘制前刷新次序里
 * "设图形状态"之后的一步）：管线状态引用到的、零绑定以外的槽上没有绑定（槽的
 * buffer 为空）时，使用该槽的属性在绘制前经后端表的
 * cmd_set_vertex_attribute_formats 换成取零格式且字节偏移置 0（配合设备级全零
 * 顶点缓冲使任意 AlignedByteOffset 的元素都从前 16 字节读出全 0）；
 * vaf_location_mask 是上一次交给命令缓冲的替换位置号掩码，vaf_set 为假表示还
 * 没有记过账（复位之后）。与已交的替换集合相同且记账有效时不经后端，缩小时把
 * 移出的属性换回管线状态的原格式与原偏移；重交图形状态（管线状态带着顶点输入
 * 把原格式与原偏移写进命令缓冲）之后按"有效、空集"记。这与深度模板写入的记账
 * 同一类派生值，不在九个脏位之内，复位清掉记账即可。 */
struct d3d12_cmd_draw_state {
   uint32_t dirty;
   bool topology_set;
   uint32_t topology; /* DDI 的原值（1～6、10～13、33～64 与表外取值） */
   bool index_set;
   void *index_buffer;
   uint64_t index_offset;
   uint32_t index_size; /* 截到登记区间之内 */
   uint32_t index_type; /* d3d12_device.h 的 D3D12_DRAW_INDEX_TYPE_* */
   struct d3d12_cmd_draw_vertex_buffer vb[D3D12_CMD_DRAW_MAX_VERTEX_BUFFERS];
   /* 动态状态：八个入口存、刷新入口交后端表"绘制"一节。视口与裁剪框是换算
    * 后的取值（Y 翻转、深度钳位、RECT 折偏移与宽高，d3d12_draw_rules.h），
    * 数组按个数上限定长（上限之外的取值在入口里丢弃）。 */
   struct d3d12_draw_viewport viewport[D3D12_CMD_DRAW_MAX_VIEWPORTS];
   uint32_t viewport_count;
   struct d3d12_draw_scissor scissor[D3D12_CMD_DRAW_MAX_VIEWPORTS];
   uint32_t scissor_count;
   /* 视口与裁剪框的有效上限：第一次用到这两个入口时向后端取一次图形能力算出
    * （d3d12_draw_rules.h 的 d3d12_draw_viewport_limit），之后按同一份判个数。
    * 0 表示还没有取过；复位清零后重新取。 */
   uint32_t viewport_limit;
   /* 最近一次交给后端的裁剪框所钳的渲染区域。交给后端的裁剪框还要钳到视口
    * 与渲染区域之内，渲染区域随渲染目标的绑定变化：与本次绘制的渲染区域不
    * 同时，刷新按裁剪框有脏处理。复位清零，第一次绘制总会设一次。 */
   uint32_t scissor_area_width;
   uint32_t scissor_area_height;
   float blend_constants[4];
   /* 深度范围测试的两个界限：懒分配与复位都为 0 与 1，入口原样存（不钳位、不换
    * NaN）。只在当前 PSO 打开深度范围时刷新；无 DSV 时实际交 −FLT_MAX 与 +FLT_MAX。
    * depth_bounds_dsv_bound 记上一次成功下发时的 DSV 绑定情况；绑定有无变化要按
    * 深度范围有脏处理，以便解绑时发恒通过范围、绑回时恢复上面保存的列表界限。 */
   float depth_bounds_min;
   float depth_bounds_max;
   bool depth_bounds_dsv_bound;
   /* 模板参考值分正反两面：OMSetStencilRef 写两值相同（D3D12 只有一个参考值），
    * OMSetFrontAndBackStencilRef 写两面的值。复位两值都为 0。 */
   uint32_t stencil_ref_front;
   uint32_t stencil_ref_back;
   /* 深度偏移的三个值（RSSetDepthBias 写）与"自上一次换管线状态以来设过没有"。
    * 设过取这三值，没设过取管线状态光栅化描述的三值（d3d12_cmd_draw_flush_dynamic
    * 的 shadow 参数）；开关由常数项或斜率项是否非 0 定，钳位单独非 0 不开（与
    * d3d12_rasterizer_vk.c 的规则相同）。复位 depth_bias_set 为假、三值为 0。 */
   bool depth_bias_set;
   float depth_bias_constant;
   float depth_bias_clamp;
   float depth_bias_slope;
   /* 条带切断的值（IASetIndexBufferStripCutValue 写）与"自上一次换管线状态以来
    * 设过没有"。设过取这个值（DDI 的原值 0～2，表外取值照存），没设过取管线状
    * 态的 IBStripCutValue（d3d12_cmd_draw_prepare 里读 info.ib_strip_cut_value），
    * 之后照 d3d12_draw_rules.h 的 d3d12_draw_strip_cut_restart 判图元重启。复位
    * strip_cut_set 为假、值为 0。 */
   bool strip_cut_set;
   uint32_t strip_cut_value;
   /* 视图实例掩码（pfnSetViewInstanceMask 写，全部 32 位照存）：带
    * ENABLE_VIEW_INSTANCE_MASKING 标志的管线状态在绘制前按它算有效层掩码，
    * 只看低 ViewInstanceCount 位（d3d12_vinst_rules.h 的
    * d3d12_vinst_effective_mask）。复位为 0（缺省全部视图关）。Bundle 里设过
    * 的值带出到调用方，重放开始前把调用方的值置 0（d3d12_cmd_bundle.c）。 */
   uint32_t view_instance_mask;
   /* 逐视图展开（d3d12_vinst_rules.h）的这一次绘制要依次绑的变体下标：
    * d3d12_cmd_draw_prepare 按选中的视图与层号越界与否填 view_loop_variant 的前
    * view_loop_count 项、绑好第 0 项，d3d12_cmd_draw_next_view 从第
    * view_loop_next 项起逐个绑。其余管线状态 view_loop_count 为 0。 */
   uint8_t view_loop_variant[D3D12_VINST_MAX_VIEWS];
   uint8_t view_loop_count;
   uint8_t view_loop_next;
   /* 图形能力（后端表 gfx_caps）的缓存：第一次用到时取一次，之后按同一份判。
    * gfx_caps_status 0 表示还没有取过，1 表示 gfx_caps 有效，2 表示取不到（原因
    * 已写）。复位清零后重新取。 */
   uint8_t gfx_caps_status;
   struct d3d12_gfx_caps gfx_caps;
   bool ds_write_set; /* 深度模板写入的记账有效（见上面的说明） */
   bool ds_depth_write; /* 上一次设进命令缓冲的深度写开关 */
   uint32_t ds_stencil_mask; /* 上一次设进命令缓冲的模板写掩码 */
   bool vaf_set; /* 属性格式替换的记账有效（见上面的说明） */
   uint32_t vaf_location_mask; /* 上一次交给命令缓冲的替换位置号掩码 */
};

/* ---- 命令列表表的三项输入装配入口 ------------------------------------------ */

/* pfnIaSetTopology（下标 24，_0003 版原型）。录制态存拓扑原值：UNDEFINED（0）
 * 记"未设"，其余取值（含带邻接、补片与表外）照存，分类、换算与拒绝在刷新与
 * 绘制一侧。状态还没有时先分配，分配失败写一行原因、忽略这一次调用。 */
void APIENTRY
d3d12_cmd_list_ia_set_topology(D3D12DDI_HCOMMANDLIST hCommandList,
                               D3D12DDI_PRIMITIVE_TOPOLOGY Topology);

/* pfnIASetIndexBuffer（下标 45），照 vkd3d-proton 的 IASetIndexBuffer：pDesc
 * 为空或 SizeInBytes 为 0 都是解除；格式 R16_UINT 与 R32_UINT 分别是 16 与
 * 32 位，其余取值写一行格式取值、按 16 位处理；地址为 0 的视图按解除处理（与
 * 顶点缓冲的空槽同一规则）；地址不在任何建出的缓冲里写一行原因、解除。 */
void APIENTRY
d3d12_cmd_list_ia_set_index_buffer(D3D12DDI_HCOMMANDLIST hCommandList,
                                   const D3D12DDI_INDEX_BUFFER_VIEW *pDesc);

/* pfnIASetVertexBuffers（下标 46，_0003 版原型）。个数为 0 什么也不存（合法
 * 的空操作）；数组为空但个数大于 0 写一行原因、忽略；起点不小于 32 写一行原
 * 因、忽略；起点加个数越过 32 写一行原因、只存放进 32 个槽的部分。逐视图：
 * 地址为 0 的视图解除该槽；地址不在任何建出的缓冲里写一行原因、解除该槽；
 * 查得到的存缓冲、偏移、截到区间之内的大小与步长。 */
void APIENTRY
d3d12_cmd_list_ia_set_vertex_buffers(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT StartSlot, UINT NumViews,
   const D3D12DDI_VERTEX_BUFFER_VIEW *pViews);

/* ---- 命令列表表的八个动态状态入口 -------------------------------------------- */

/* pfnRsSetViewports（下标 25，_0003 版原型）。逐个视口按 d3d12_draw_rules.h
 * 换算（Y 翻转、宽度不大于 0 写 1×0、深度范围钳到 [0, 1]）后存进状态，视口与
 * 裁剪框两个脏位都置上（交给后端的裁剪框要钳到视口之内）；个数为 0 是合法的
 * 未设（状态已分配时把个数记 0，没有分配时无事可做）；个数大于有效上限
 * （图形能力的 multiViewport 与 maxViewports 算出，见上面状态里的 viewport_limit）
 * 写一行原因、只存前"上限"个；数组为空但个数大于 0 写一行原因、忽略。 */
void APIENTRY
d3d12_cmd_list_rs_set_viewports(D3D12DDI_HCOMMANDLIST hCommandList, UINT Count,
                                const D3D12DDI_VIEWPORT *pViewports);

/* pfnRsSetScissorRects（下标 26，_0003 版原型）。逐个 RECT 按
 * d3d12_draw_rules.h 折成非负的偏移与宽高（负的左上角钳到 0 并缩短宽高，倒置
 * 的折 0）后存进状态；个数与空数组的规则与视口同一（共用同一份有效上限）。 */
void APIENTRY
d3d12_cmd_list_rs_set_scissor_rects(D3D12DDI_HCOMMANDLIST hCommandList,
                                    UINT Count, const D3D12DDI_RECT *pRects);

/* pfnOmSetBlendFactor（下标 27）。四个浮点照存（D3D12 不钳位，Vulkan 的混合
 * 系数原样收）；pBlendFactor 为空写一行原因、忽略（已存的值不动）。 */
void APIENTRY
d3d12_cmd_list_om_set_blend_factor(D3D12DDI_HCOMMANDLIST hCommandList,
                                   const FLOAT pBlendFactor[4]);

/* pfnOMSetDepthBounds（下标 51）。两个浮点原样照存（不钳位、不换 NaN，Min > Max
 * 也不改），置深度范围脏位；只在当前管线状态打开深度范围测试时刷新，无 DSV 时
 * 实际交 −FLT_MAX 与 +FLT_MAX。Bundle 上允许，录成命令包。 */
void APIENTRY
d3d12_cmd_list_om_set_depth_bounds(D3D12DDI_HCOMMANDLIST hCommandList,
                                   FLOAT Min, FLOAT Max);

/* pfnOmSetStencilRef（下标 28）。参考值照存（无值核对）；正反两面共用这一份
 * （写进两值，Vulkan 一侧两面相等时录一条 FRONT_AND_BACK）。 */
void APIENTRY
d3d12_cmd_list_om_set_stencil_ref(D3D12DDI_HCOMMANDLIST hCommandList,
                                  UINT StencilRef);

/* pfnOmSetFrontAndBackStencilRef（下标 70，_0095 版原型）。正反两面的参考值各
 * 存一份（无值核对），置模板参考值脏位。OMSetStencilRef 写两值相同，本入口写
 * 两面的值；Vulkan 一侧两面相等时录一条 FRONT_AND_BACK、不同录两条。Bundle 上
 * 允许（照 pfnOmSetStencilRef），录成命令包。 */
void APIENTRY
d3d12_cmd_list_om_set_front_and_back_stencil_ref(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT FrontStencilRef,
   UINT BackStencilRef);

/* pfnRSSetDepthBias（下标 71，_0099 版原型：常数项、钳位、斜率项）。三个浮点照
 * 存（浮点不核，NaN 照交，与 vkd3d-proton 相同），depth_bias_set 立起，置深度偏
 * 移脏位。之后换管线状态（pfnSetPipelineState）时清掉 depth_bias_set，再按管线
 * 状态的三值设一次。Bundle 上允许，录成命令包。 */
void APIENTRY
d3d12_cmd_list_rs_set_depth_bias(D3D12DDI_HCOMMANDLIST hCommandList,
                                 FLOAT DepthBias, FLOAT DepthBiasClamp,
                                 FLOAT SlopeScaledDepthBias);

/* pfnIASetIndexBufferStripCutValue（下标 72，_0099 版原型）。值照存（0 禁用、1
 * 是 0xFFFF、2 是 0xFFFFFFFF），strip_cut_set 立起，置拓扑脏位（条带切断在绘制
 * 前的拓扑一步判）。值不在 0～2 时写一次原因、照存：绘制一侧按现有判定把表外
 * 值当"不重启、不符"处理。Bundle 上允许，录成命令包。 */
void APIENTRY
d3d12_cmd_list_ia_set_index_buffer_strip_cut_value(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE IBStripCutValue);

/* pfnSetViewInstanceMask（下标 57，_0033 版原型）。掩码全部 32 位照存（取有效
 * 层掩码时只看低 ViewInstanceCount 位），复位为 0。管线状态带
 * ENABLE_VIEW_INSTANCE_MASKING 标志时置图形脏：下一次绘制按新掩码重选变体，
 * 与已交给命令缓冲的（管线状态，变体下标）不同时重交五段与图形状态。Bundle 上
 * 允许，录成命令包。 */
void APIENTRY
d3d12_cmd_list_set_view_instance_mask(D3D12DDI_HCOMMANDLIST hCommandList,
                                      UINT Mask);

/* ---- 命令列表表的三个绘制入口 ------------------------------------------------ */

/* pfnDrawInstanced（下标 2，_0000 版原型：个数为顶点数）。按文件头的
 * 次序刷新状态后录一次非索引绘制；刷新与拒绝的规则见文件头的说明。个数为 0
 * （顶点数或实例数任一）的绘制什么也不做（不是拒绝：D3D12 允许画空）。 */
void APIENTRY
d3d12_cmd_list_draw_instanced(D3D12DDI_HCOMMANDLIST hCommandList,
                              UINT VertexCountPerInstance,
                              UINT InstanceCountPerInstance,
                              UINT StartVertexLocation,
                              UINT StartInstanceLocation);

/* pfnDrawIndexedInstanced（下标 3，_0000 版原型：BaseVertexLocation 是带符号的
 * 顶点偏移）。按同一份次序刷新后录一次带索引绘制；没有索引缓冲的带索引绘制
 * 写原因、跳过。 */
void APIENTRY
d3d12_cmd_list_draw_indexed_instanced(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT IndexCountPerInstance,
   UINT InstanceCountPerInstance, UINT StartIndexLocation,
   INT BaseVertexLocation, UINT StartInstanceLocation);

/* pfnDispatchMesh（下标 67，_0074 版原型：三个方向的组数）。判定次序：当前管线
 * 不是网格管线写原因丢弃（同一原因只写第一次）；组数里任一维为 0 不发（合法的
 * 空绘制）；任一维超过 65535 或三维之积超过 2^22 写原因丢弃（三个数与原因串）；
 * 其余按两类绘制的同一份准备（网格管线跳过顶点缓冲、索引缓冲、拓扑与属性格式
 * 替换，根参数、描述符、渲染目标、视口、谓词与视图实例化照做）刷新状态，再经
 * 内部设备录一次网格绘制。谓词区间与两类绘制相同。 */
void APIENTRY
d3d12_cmd_list_dispatch_mesh(D3D12DDI_HCOMMANDLIST hCommandList,
                             UINT ThreadGroupCountX, UINT ThreadGroupCountY,
                             UINT ThreadGroupCountZ);

/* ---- 绘制前的公共准备 -------------------------------------------------------- */

/* 间接执行改状态的签名对绘制前核对的两处覆盖。一次 indirect 绘制的每条命令都带
 * 自己的顶点缓冲与索引缓冲，它们在执行时才写进命令缓冲，而 D3D12 的绑定状态仍
 * 是列表上的（签名改过之后由运行时在执行之后复位）。绘制前的核对因此不按列表的
 * 绑定拒绝它们：
 * - vb_slot_mask：签名改写的顶点缓冲槽（第 n 位是槽 n），按"已绑定"处理——这些槽
 *   上的属性不换成取零格式（PanVK 一侧按每条命令的视图改写格式与偏移）；
 * - index_buffer：签名带索引缓冲参数，带索引绘制不要求列表上已绑定索引缓冲。
 * 两项都为 0 与空指针同义（直接绘制传空）。 */
struct d3d12_cmd_draw_override {
   uint32_t vb_slot_mask;
   bool index_buffer;
};

/* 绘制前核对与刷新的公共函数：两类绘制入口与间接绘制共用。调用方已经取到录制
 * 目标（d3d12_cmd_list_draw_target，不结束通道）并处理过 Bundle；indexed 表示
 * 这次绘制是否带索引；entry 是写日志用的入口名；ovr 是上面那两处覆盖，直接绘制
 * 传空。函数可能结束并重开渲染通道：回真时通道开着、全部状态已经刷新进当前命令
 * 缓冲，*out_pipeline 是这次绘制用的图形管线状态。回假表示这次绘制不录——拒绝
 * （写原因、跳过、不进出错态）或后端失败（已经按 d3d12_cmd_list_backend_failed
 * 处理），调用方直接返回，后续的脏位保留给下一次绘制。
 *
 * 管线状态走视图实例化的逐视图展开时，回真时绑着的是第一个选中视图的着色器，
 * 调用方录完一次绘制后调 d3d12_cmd_draw_next_view，返回 D3D12_CMD_DRAW_VIEW_BOUND
 * 就再录同一次绘制，直到它回别的值（写法：do { 录绘制 } while (next_view(...) ==
 * D3D12_CMD_DRAW_VIEW_BOUND)）。其余管线状态下 next_view 第一次就回
 * D3D12_CMD_DRAW_VIEWS_DONE，只录一次。 */
bool
d3d12_cmd_draw_prepare(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                       struct d3d12_cmd_list *list, struct d3d12_device *dev,
                       void *cmdbuf, bool indexed,
                       const struct d3d12_cmd_draw_override *ovr,
                       const void **out_pipeline);

/* d3d12_cmd_draw_next_view 的结果：下一个视图已绑好（再录一次）、没有剩下的视图
 * （这次绘制录完），或绑定失败（已按后端失败处理，列表进出错态；调用方不再写成功
 * 行）。 */
enum d3d12_cmd_draw_view_step {
   D3D12_CMD_DRAW_VIEWS_DONE = 0,
   D3D12_CMD_DRAW_VIEW_BOUND,
   D3D12_CMD_DRAW_VIEW_FAILED,
};

/* 逐视图展开的下一个视图：取 d3d12_cmd_draw_prepare 记下的下一个变体，把管线状态
 * 里的这一份着色器绑进当前命令缓冲（只换着色器：各份的图形状态相同，动态状态、
 * 顶点输入与根参数不变）。pipeline 是 prepare 交出的管线状态。 */
enum d3d12_cmd_draw_view_step
d3d12_cmd_draw_next_view(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                         struct d3d12_cmd_list *list, struct d3d12_device *dev,
                         void *cmdbuf, const void *pipeline);

/* ---- 状态的访问器与生命周期 ------------------------------------------------- */

/* 设管线状态的置脏（管线状态影响条带切断的判定与要刷新的顶
 * 点绑定集合，换了管线状态之后这些要在下一次绘制前重刷）。状态已分配时置上
 * 全部脏位；还没有分配时不动作——没有存过参数的列表没有任何已刷新的状态，
 * 一切按全脏对待。实现在 d3d12_cmd_draw.c。 */
void
d3d12_cmd_draw_dirty_graphics(struct d3d12_cmd_list *list);

/* 换管线状态的收尾（pfnSetPipelineState 在录制态、非 Bundle 时紧跟着置脏调
 * 用）：把深度偏移与条带切断两项"自上一次换管线状态以来设过"清为假。此后绘制
 * 一侧取管线状态的值，直到列表再调 RSSetDepthBias 或
 * IASetIndexBufferStripCutValue。理由：VulkanOn12.md的语义——设管线状
 * 态 A、RSSetDepthBias 设 B、再设同一个 A，深度偏移回到 A 的值。状态没有分配
 * 时不动作（一切按全脏与管线状态的值对待）。 */
void
d3d12_cmd_draw_pipeline_changed(struct d3d12_cmd_list *list);

/* 复位的收尾：内容清零、动态状态写缺省（视口与裁剪框个数 0、混合系数 1、1、
 * 1、1、深度范围 0 与 1、模板参考值正反两面 0、深度偏移与条带切断没设过）、
 * 全部脏位置上（新命令缓冲里没有绑定、拓扑与设过的动态状态，绘制前全部重刷）。
 * state 为空（从未存过参数）时什么也不做。 */
void
d3d12_cmd_draw_reset(struct d3d12_cmd_draw_state *state);

/* 管线状态的静态深度偏移三值（光栅化描述翻出的 depth_bias_constant_factor、
 * depth_bias_clamp 与 depth_bias_slope_factor，d3d12_pipeline_gfx_info 的 raster）。
 * 列表自上一次换管线状态以来没有设过深度偏移时，刷新按这三值设。 */
struct d3d12_cmd_draw_depth_bias {
   float constant_factor;
   float clamp;
   float slope_factor;
};

/* 动态状态的刷新（绘制前刷新次序的"动态状态"一步，绘制一侧在录制绘制之前
 * 调）：按脏位把视口、裁剪框、混合系数、深度范围、模板参考值（正反两面）与深度
 * 偏移经后端表"绘制"一节设进当前命令缓冲，一类一次，发送成功清该类脏位。裁剪框照
 * vkd3d-proton 交视口个数个：第 i 个取存下的第 i 个裁剪框（没有存的按空矩形），经
 * d3d12_draw_scissor_clamp 钳到第 i 个视口与渲染区域（area_width ×
 * area_height，d3d12_cmd_pass_render_area 按当前绑定算出）之内；渲染区域与
 * 最近一次交裁剪框时的不同也按裁剪框有脏处理。深度范围只在
 * depth_bounds_test_enable 为真时刷新，depth_stencil_view_bound 为假时实际交
 * −FLT_MAX 与 +FLT_MAX；管线状态未打开测试时保持它的脏位；深度模板视图绑定的
 * 有无与上一次成功下发不同时，即使界限未脏也刷新一次（解绑发恒通过范围、绑回
 * 恢复列表界限）。深度偏移取值 = 列表设过
 * （depth_bias_set）时的三值，否则 pso_bias 的三值（pso_bias 为空时按三值 0）；
 * 开关 = 常数项非 0 或斜率项非 0。个数与脏位的核对都按状态（还没有分配的状态按
 * 全脏与缺省对待：混合系数交 1、1、1、1、深度范围交 0 与 1、模板参考值交 0，
 * 深度偏移取 pso_bias 的三值，视口个数 0 时视口与裁剪框都没有可设的，绘制一侧按
 * "个数为 0"拒绝）。后端失败写一行原因、按后端失败处理
 * （d3d12_cmd_list_backend_failed：进入出错态并报一次）、保持该类脏位并回假，
 * 调用方不再往下走；成功回真。hCommandList 是后端失败回报用的句柄，dev 与 cmdbuf
 * 是设备对象与当前命令缓冲。 */
bool
d3d12_cmd_draw_flush_dynamic(struct d3d12_cmd_draw_state *state,
                             D3D12DDI_HCOMMANDLIST hCommandList,
                             struct d3d12_device *dev, void *cmdbuf,
                             uint32_t area_width, uint32_t area_height,
                             const struct d3d12_cmd_draw_depth_bias *pso_bias,
                             bool depth_bounds_test_enable,
                             bool depth_stencil_view_bound);

/* 状态的读写指针：三个入口经它存参数，绘制一侧与单测经它取状态。没有建出的
 * 列表回空；建出但还没有存过输入装配参数的列表也回空（状态还没有分配）。 */
struct d3d12_cmd_draw_state *
d3d12_cmd_list_draw_state_rw(struct d3d12_cmd_list *list);

/* 登记分配出的状态（首次存参数时由 d3d12_cmd_draw.c 调用）：列表对象从此持有
 * 它，销毁时释放。list 没有建出时不登记。 */
void
d3d12_cmd_list_draw_state_set(struct d3d12_cmd_list *list,
                              struct d3d12_cmd_draw_state *state);

/* 状态的只读指针，供单测与绘制一侧核对。空指针与上面同义：没有建出，或建出
 * 但还没有存过输入装配参数。 */
const struct d3d12_cmd_draw_state *
d3d12_cmd_list_draw_state(const struct d3d12_cmd_list *list);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_DRAW_H */
