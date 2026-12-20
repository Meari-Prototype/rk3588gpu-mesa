/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXIL 位码译成 SPIR-V（模块文档 rk3588gpu-win/docs/d3d12/shaders/dxil-to-nir/）。
 *
 * 输入是 d3d12_dxil_program_read 接受的程序，以及根签名（可以为空）。
 * 输出是一份 SPIR-V、编译后的入口名、工作组三维与第一条错误。
 * SPIR-V 与入口名由调用方用 d3d12_shader_dxil_output_free 释放。
 *
 * SRV、UAV、CBV 与采样器四个重映射回调都安装好：四类都按根签名把资源落到翻译库
 * 的绑定（采样器落表内采样器堆或第 3 套静态采样器），规则在 d3d12_dxil_bindings.h
 * （模块文档 rk3588gpu-win/docs/d3d12/shaders/resource-lowering/ 与 rk3588gpu-win/docs/d3d12/gfx-shaders/
 * gfx-lowering/）。没有根参数覆盖、越过范围或类别不符时写原因拒绝；原因成为这次
 * 翻译的第一条错误。回调从不留空：留空时翻译库按"空间即集、寄存器即绑定"映射，
 * 带资源的着色器能编出但绑定与根签名不一致。
 *
 * 每次调用在本线程上打开并关闭翻译库的线程分配器上下文。
 *
 * 图形阶段的入口 d3d12_shader_dxil_translate_gfx 另见其声明：同一套选项与资源
 * 回调，阶段输入输出的位置号取翻译库的缺省（DXIL 元数据的起始行与起始列）；像素
 * 阶段另设三个输出的翻译选项（降为辅助线程、双源混合、光栅器采样数）。按"本
 * 驱动未报的能力"拒绝的系统值由 d3d12_shader_dxil_check_gfx_sysvals 按 DDI 签名
 * 条目判定。两者共用内部的选项设置。
 *
 * 字节码有两种：DXIL 走 dxil_spv_parse_dxil；DXBC 的令牌流先由
 * d3d12_shader_dxbc.c 合成临时容器，再走 dxil_spv_parse_dxil_blob。取到解析
 * 结果之后的一切由同一份代码做（d3d12_shader_dxil_translate_dxbc 与
 * d3d12_shader_dxil_translate_dxbc_gfx 是 DXBC 两个入口转交进来的那两条），
 * 模块文档见 rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-spirv/。
 *
 * 每段程序只解析一次：资源的覆盖由四个回调在转换时核对，结果里按类别的个数也
 * 由它们在映射成功时累计（计算管线状态的建成行用这几个数）。
 *
 * 光线追踪状态对象里的 DXIL 库按导出翻译，走单独的入口
 * d3d12_shader_dxil_translate_export：一次译出库里的一段着色器，资源的覆盖除全局
 * 根签名外还有这个导出关联的局部根签名（局部描述符表的资源按局部根签名映射到
 * 同一套堆）。
 *
 * 翻译选项分两组：八个通用选项（存储缓冲、标量布局、辅助数组、子组属性与无格式
 * 读）恒设；原生 16 位、8 位点积与反规格化保留三项按设备上判定的着色器能力打开，
 * 能力由调用方经带能力的两个入口（d3d12_shader_dxil_translate_caps 与
 * _translate_gfx_caps）传进来，为空时这三项都不打开。计算阶段在编译之后核对波大小
 * 要求：GPU 的子组宽固定为 D3D12_SHADER_DXIL_SUBGROUP_SIZE，没有要求、恰好是这个
 * 数，或区间含这个数的放行；其余拒绝，原因写出要求的取值与 GPU 的固定值，调用方
 * 按翻译失败返回 E_INVALIDARG。带视图实例化的管线状态另设 VIEW_INSTANCING 选项
 * （见下面的 struct d3d12_shader_dxil_view_instancing 与 d3d12_vinst_rules.h）。
 *
 * 文档：D12-DXIL-NIR
 *
 */

#ifndef D3D12_SHADER_DXIL_H
#define D3D12_SHADER_DXIL_H

#include "d3d12_dxil_bindings.h"
#include "d3d12_dxil_program.h"
#include "d3d12_gfx_caps.h"
#include "d3d12_gfx_shader_key.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader_caps.h"
#include "d3d12_tess_rules.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 第一条错误的上限。调用方读取 out->reason，不另行分配。 */
#define D3D12_SHADER_DXIL_REASON_MAX 512

/* 子组大小。PanVK 在 Valhall 上报的子组宽是 16，翻译库按这个固定大小生成波操作
 * 与四元组操作（选项 SUBGROUP_PROPERTIES 的上下限都是它）。1004 的波宽与总通道数
 * 按同一个数回答（d3d12_caps.c 的 D3D12_CAPS_SHADER_WAVE_LANES）。 */
#define D3D12_SHADER_DXIL_SUBGROUP_SIZE 16

/* DXIL 库的程序头种类（程序版本的高 16 位）。d3d12_dxil_program.h 的种类枚举只列到
 * 放大，编号 6 到 12 归光线追踪状态对象；库是 6，dxc 对 -T lib_6_3 写出的程序头是
 * 0x00060063。读库码流时把它交给 d3d12_dxil_program_read 的入口种类：库以外的种类
 * （例如计算着色器的 5）在那里拒绝，不必先进翻译库。 */
#define D3D12_SHADER_DXIL_LIBRARY_KIND 6u

/* DXIL 库里的一个导出所属的阶段，即一段光追着色器的种类。数值与翻译库
 * dxil_spv_shader_stage 的同名项相同（dxil_spirv_c.h），因此由
 * dxil_spv_parsed_blob_get_shader_stage_for_entry 取回的阶段可以原样比较；
 * 本头不引翻译库的头。光线追踪状态对象只收这六种。 */
enum d3d12_shader_dxil_ray_stage {
   D3D12_SHADER_DXIL_RAY_STAGE_NONE = 0,
   D3D12_SHADER_DXIL_RAY_STAGE_INTERSECTION = 7,
   D3D12_SHADER_DXIL_RAY_STAGE_CLOSEST_HIT = 8,
   D3D12_SHADER_DXIL_RAY_STAGE_MISS = 9,
   D3D12_SHADER_DXIL_RAY_STAGE_ANY_HIT = 10,
   D3D12_SHADER_DXIL_RAY_STAGE_RAY_GENERATION = 11,
   D3D12_SHADER_DXIL_RAY_STAGE_CALLABLE = 12,
};

/* 翻译库写进 SPIR-V 码流的入口点名字：subprojects/dxil-spirv 的 dxil_converter.cpp
 * 调用 spirv_module.emit_entry_point 时一律传 "main"，与 DXIL 的入口名无关；参考
 * 实现 vkd3d-proton 建管线时也传 "main"（libs/vkd3d/state.c 的 pName），翻译入口
 * 报告的编译后入口名（dxil_spv_converter_get_compiled_entry_point，DXIL 一侧的
 * 名字）仅写入它的调试信息。编译入口要的就是码流里的这个名字：vk_spirv_to_nir
 * 按它查找入口。 */
#define D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT "main"

/* 一次翻译的结果。reason[0] 为 0 表示成功。失败时 spirv 与 entry_point 为空。
 * entry_point 是 DXIL 一侧的名字（运行时对着色器声明的入口，开发板实测的内部
 * 着色器为 "cs"），仅写入日志，管线状态不保存它；交给编译入口的名字是上面的
 * D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT。成功时它可以是空串：fxc 编的外壳省掉
 * 只原样传递控制点的控制点阶段，运行时经 dxilconv 转出的入口元数据是
 * !{null, !"", ...}，翻译库为它生成直通的控制点阶段。
 *
 * stage 是程序头高 16 位的种类（0 像素、1 顶点、2 几何、3 外壳、4 域、5 计算），
 * 计算路径也填；库码流的导出路径填 6（D3D12_SHADER_DXIL_LIBRARY_KIND），这一段
 * 着色器自己的阶段在 export_stage。unsupported 为真表示这次拒绝属于"本段不做"：交给图形入口的
 * 程序不是像素、顶点、几何、外壳与域阶段（归网格与放大的模块）。管线状态据此
 * 返回 E_NOTIMPL；为假时返回 E_INVALIDARG（资源映射失败走这一类，与计算路径相同）。
 * 计算路径恒为假。
 *
 * tess 是外壳与域段的细分信息（D12-GTS-TESS）：译出的 SPIR-V 执行模式按
 * d3d12_tess_info_from_spirv 读出，input_control_points 取翻译库的
 * dxil_spv_converter_get_patch_vertex_count（外壳是声明的输入控制点数，域是
 * 外壳段的输出控制点数）。DXBC 一路域段的这个数不是真实值：翻译库的 DXBC
 * 前端合成 DSState 元数据时写死 32（subprojects/dxil-spirv 的
 * bc/module_dxbc_ir.cpp，注释 "somewhat irrelevant"），判定用的域段输入
 * 控制点数由调用方按外壳段的输出控制点数填（d3d12_tess_check_compat 的
 * 契约，vkd3d-proton 同样取外壳段的元数据）。其余阶段与失败时清零。 */
struct d3d12_shader_dxil_output {
   void *spirv;
   size_t spirv_size;
   char *entry_point;
   unsigned stage;
   bool unsupported;
   unsigned workgroup_x;
   unsigned workgroup_y;
   unsigned workgroup_z;
   struct d3d12_tess_stage_info tess;
   /* 几何段以未细分的补丁为输入（InputPatch）时的控制点数 1～32：翻译库对这种
    * 几何段不写输入图元的执行模式，控制点数取 dxil_spv_converter_get_patch_vertex_count。
    * 其余几何段、其余阶段与失败时为 0。 */
   unsigned geometry_patch_vertices;
   /* 映射成功的资源个数，按类别：程序里声明的每项资源计一次。翻译库对同一项
    * 资源可能调不止一次回调，回调按资源序号去重。uav_counter 是带计数器的
    * UAV，已计入 uav。失败时全部为 0。 */
   unsigned srv;
   unsigned uav;
   unsigned cbv;
   unsigned sampler;
   unsigned uav_counter;
   /* 光线追踪库的导出所属的阶段（enum d3d12_shader_dxil_ray_stage）：只有
    * d3d12_shader_dxil_translate_export 写它，其余入口保持 0。调用方按它把这段
    * 着色器发给光追管线里对应的阶段。 */
   unsigned export_stage;
   char reason[D3D12_SHADER_DXIL_REASON_MAX];
};

/* 把 program 的位码译成 SPIR-V。
 * program 须是 d3d12_dxil_program_read 成功的结果。位码指针在本函数返回前
 * 保持有效。root_signature 为空，或是 pfnCreateRootSignature 成功传出的句柄。
 * 推常量双字数超过 64 时拒绝，不调用翻译库。
 * out 不可为空。成功返回 NULL。失败返回 out->reason。
 * out 为空时返回字面量 "output=NULL"，并写一行日志。 */
const char *
d3d12_shader_dxil_translate(const struct d3d12_dxil_program *program,
                            const struct d3d12_root_signature *root_signature,
                            struct d3d12_shader_dxil_output *out);

/* 计算入口，多带设备上判定的着色器能力（d3d12_shader_caps.h）：翻译按它打开原生
 * 16 位、8 位点积与反规格化保留三项，compute_derivative_group_quads 为真时加四元组
 * 计算导数，shader_quad_control 与 shader_maximal_reconvergence 都为真时加四元组
 * 控制。计算导数一项恒加：NV 扩展记为不支持，KHR 扩展取
 * compute_derivative_group_linear，caps 为空时两项都为假，因此 caps 为空时与上面的
 * 入口相同。不设严格辅助线程选项。管线状态在建管线时传设备对象上那一份
 * （d3d12_device_shader_caps），两个字节码种类里只有 DXIL 走这里（DXBC 由
 * d3d12_shader_dxbc_translate 转交不带能力的入口，SM 5.1 的令牌流没有这些选项所管的
 * 写法）。其余行为与上面的入口完全相同：根签名、资源回调、结果提取、波大小核对与
 * 失败行。 */
const char *
d3d12_shader_dxil_translate_caps(const struct d3d12_dxil_program *program,
                                 const struct d3d12_root_signature *root_signature,
                                 const struct d3d12_shader_caps *caps,
                                 struct d3d12_shader_dxil_output *out);

/* 着色器对象的内容，只取其中的两组 DDI 签名条目（d3d12_shader.h）。 */
struct d3d12_shader_info;

/* 计算阶段 DXBC 令牌流的共用驱动，由 d3d12_shader_dxbc.c 的
 * d3d12_shader_dxbc_translate 调用。与上面的计算入口是同一份实现（选项、根
 * 签名设置、四个重映射回调、结果提取与失败行完全相同），差别只有两处：解析
 * 之前先由调用方合成临时容器，以及 info 交来的两组 DDI 签名条目进容器。
 *
 * info 非空表示这是 DXBC 入口：program 的 bytecode 必须是 DXBC，否则拒绝
 * （原因写出字节码种类）；bytecode 是 DXBC 而 info 为空时同样拒绝（合成容器
 * 需要签名条目）。DXBC 的计算入口只收计算阶段（种类 5）。失败行在计算阶段
 * 的格式上多写 bytecode=DXBC、SM 版本与 translator（失败原因所在的日志缓冲，
 * 翻译库没报错时是驱动补写的那段原因，可能与 reason 相同）。 */
const char *
d3d12_shader_dxil_translate_dxbc(const struct d3d12_dxil_program *program,
                                 const struct d3d12_shader_info *info,
                                 const struct d3d12_root_signature *root_signature,
                                 struct d3d12_shader_dxil_output *out);

/* 光线追踪状态对象里的 DXIL 库按导出翻译：把库里名为 mangled_name（找不到时
 * plain_name）的那一段着色器译成 SPIR-V，阶段取翻译库按名字查到的阶段，写进
 * out->export_stage。
 *
 * library 与 size 是 DXIL_LIBRARY 子对象交来的库码流（d3d12umddi.h 的
 * D3D12DDI_DXIL_LIBRARY_DESC_0054 的 pDXILLibrary）与它可读的字节数：容器或
 * 直接的程序头都收，读法与另外几个入口相同，入口种类是库（种类 6）。库码流没有
 * 运行时的 ShaderCodeHash（该子对象只有码流指针，没有哈希），失败行的哈希因此是
 * 16 个 0。
 *
 * 两个名字取自函数摘要（d3d12umddi.h 的 D3D12DDI_FUNCTION_SUMMARY_NODE_0054 的
 * ExportNameMangled 与 ExportNameUnmangled），先按 mangled_name 查、查不到再按
 * plain_name 查，两者都可以为空。原因：翻译库的入口表对非重载的导出记的是函数名
 * 本身，对重载的导出记的是修饰名（dxc 的 lib_6_3 输出即如此），只给一个名字时
 * 有一类导出查不到。
 *
 * 阶段不是光线生成、未命中、命中组的三种与可调用之一时拒绝：光追状态对象只收
 * 这六种，计算与图形阶段属于别的对象。两个名字都不在库里同样拒绝。两种原因的对象
 * 都是库码流，并写出导出名与（查到时）阶段。
 *
 * 资源按两份根签名映射：先按 global（这个导出关联的全局根签名，缺省是空根签名）
 * 的根参数与静态采样器；global 没有覆盖时再按 local（这个导出的局部根签名，可以
 * 为空）映射一次，局部描述符表的资源与全局表一样落到第 0、1、2 套的堆，由翻译库
 * 从着色器记录里的 64 位句柄取描述符。两份都没有覆盖时拒绝，原因写全局那一次与
 * 局部那一次各一条。
 *
 * 局部根签名的静态采样器按 local_sampler_base 落到第 3 套：绑定号是它在 local 里
 * 的序号加这个起点。光线追踪状态对象把全局与各局部根签名的静态采样器合并成自己的
 * 一套，各局部根签名在合并表里的块起点不同，由状态对象算出后从这里交进来
 * （d3d12_rt_state_object.h 的静态采样器一节）；全局根签名的静态采样器恒从 0 号
 * 起，不用这个参数。local 为空时它不起作用。
 *
 * local 非空时按 d3d12_dxil_bindings.h 的计划（d3d12_dxil_bindings_local_root_plan）
 * 把局部根参数逐项交给翻译库，并设着色器索引大小的对数（SBT_DESCRIPTOR_SIZE_LOG2，
 * 视图与采样器两项都是 6，即 64 字节，与着色器可见堆的 GPU 句柄编码一致）。通用
 * 选项与计算入口相同，不带设备能力（原生 16 位、8 位点积与反规格化保留三项按没有
 * 能力处理）。
 *
 * 翻译选项逐项的来源（与 add_common_options、add_sbt_options 的实现一一对应）：
 * - 八个恒设项与计算导数：与计算入口的通用选项相同（PHYSICAL_STORAGE_BUFFER、
 *   SSBO_ALIGNMENT、SCALAR_BLOCK_LAYOUT、BINDLESS_TYPED_BUFFER_OFFSETS、
 *   BINDLESS_OFFSET_BUFFER_LAYOUT、PHYSICAL_ADDRESS_DESCRIPTOR_INDEXING、
 *   SUBGROUP_PROPERTIES、TYPED_UAV_READ_WITHOUT_FORMAT 与
 *   COMPUTE_SHADER_DERIVATIVES，两个能力项按没有设备能力处理）。
 * - SHADER_RAY_TRACING_PRIMITIVE_CULLING：恒设（同通用选项里的说明）。
 * - SBT_DESCRIPTOR_SIZE_LOG2：恒设，见上一段（视图与采样器都是 6）。
 * - OPACITY_MICROMAP：trace_ray_enabled 取 allow_opacity_micromaps，即这条管线
 *   的管线配置带不带 D3D12 的 ALLOW_OPACITY_MICROMAPS_0110（0x400）；另一项
 *   ray_query_force_omm_execution_mode_in_legacy_sm 恒为假（用 EXT 版扩展，光线
 *   查询侧不需要 OpacityMicromapIdKHR 执行模式，理由见实现处的注释）。
 *
 * allow_opacity_micromaps 由调用方按管线配置算一次交进来（状态对象的建立入口在
 * rtso_translate_exports 里按 desc->pipeline_config.flags 算出，整条状态对象一份
 * 配置）；没有管线配置的调用方传 false，行为与加这一项之前相同。返回 NULL 与原因
 * 的规则见下。
 *
 * out 不可为空。成功返回 NULL。失败返回 out->reason，失败行与另外几个入口同格式。
 */
const char *
d3d12_shader_dxil_translate_export(
   const void *library, size_t size, const char *mangled_name,
   const char *plain_name, const struct d3d12_root_signature *global,
   const struct d3d12_root_signature *local, unsigned local_sampler_base,
   bool allow_opacity_micromaps, struct d3d12_shader_dxil_output *out);

/* 补丁位置偏移的"不设"取值：域段的翻译入口用它表示这一次没有外壳段算出的
 * 偏移可交（翻译拒绝）；外壳段忽略它，偏移由翻译库按控制点输出签名的
 * "起始行 + 行数"最大值自动算出，翻完经 patch_location_offset_out 取出。 */
#define D3D12_SHADER_DXIL_PATCH_OFFSET_NONE 0xffffffffu

/* 视图实例化占位元描述符的描述符集号：本驱动的绑定布局只用前几个集号，这个号不会
 * 与真的绑定混淆。译出的码流里出现它，表示翻译库改读了动态视图实例化的常量缓冲。 */
#define D3D12_SHADER_DXIL_VINST_OFFSETS_SET 0xffffu

/* 视图实例化的翻译选项（D12-X12-VINST）：与变体无关的几项。view_mask 非 0（多
 * 视图路径）或 per_view 为真（逐视图展开，view_mask 为 0）时各图形阶段设翻译库
 * 的 VIEW_INSTANCING 选项：选项打开，最后一个光栅化前的阶段（has_geometry 时是
 * 几何段，否则 has_domain 时是域段，否则顶点段）置
 * last_pre_rasterization_stage，号 D3D12_VINST_SPEC_ID_VIEW_INDEX_TO_VIEW_ID
 * 的取值是 view_index_to_view_id；viewport_output 为真时另设号
 * D3D12_VINST_SPEC_ID_VIEW_ID_TO_VIEWPORT（取值 view_id_to_viewport），否则
 * 视口号写 UINT32_MAX、翻译库不写 ViewportIndex 输出。照 vkd3d-proton 另设一个
 * 占位的 DYNAMIC_VIEW_INSTANCING_OFFSETS 元描述符，避免翻译库在动态路径上报错
 * [参考: ext-src/vkd3d-proton/libs/vkd3d-shader/dxil.c:1390-1421]。两项表与
 * 变体的关系见 d3d12_vinst_rules.h。
 *
 * 本驱动不绑这个元描述符的常量缓冲。某一段声明了 SV_RenderTargetArrayIndex 输出时
 * 翻译库对这一段改走动态路径：读 SV_ViewID 改读这个缓冲，作为最后一个光栅化前的
 * 阶段写层号时再加缓冲里的偏移。译出的码流用到占位集号时，图形入口按"本段不做"
 * 拒绝（unsupported 置真，管线状态返回 E_NOTIMPL），原因写阶段与语义。
 *
 * 图形入口的 vi 为空，或 view_mask 为 0 且 per_view 为假时不设这个选项，翻译结果
 * 。
 * 两个 DXBC 图形入口（d3d12_shader_dxil_translate_dxbc_gfx 与 _patch）不收这个
 * 参数：它们的转交方（d3d12_shader_dxbc.c）不在本模块，带视图实例化的管线状态
 * 用 DXBC 着色器时由管线一侧拒绝（D12-X12-VINST）。 */
struct d3d12_shader_dxil_view_instancing {
   uint32_t view_mask;
   uint32_t view_index_to_view_id;
   uint32_t view_id_to_viewport;
   bool viewport_output;
   bool per_view;
   bool has_geometry;
   bool has_domain;
};

/* 把像素（0）、顶点（1）、几何（2）、外壳（3）或域（4）阶段的位码译成
 * SPIR-V。计算阶段走上面的入口；两者共用内部的选项设置。阶段输入输出不装
 * 位置号回调：翻译库按 DXIL 元数据的起始行与起始列定位置号与分量号，与 D3D
 * 的寄存器直连规则一致（阶段链接的模块文档
 * rk3588gpu-win/docs/d3d12/gfx-shaders/linkage/）；顶点输入回调照 vkd3d-proton 只回起始行。
 * SV_Position 在两端都是 Vulkan 的内建变量，像素的 SV_Target 位置号就是语义
 * 索引。
 *
 * dual_source_blending 与 sample_count 是像素阶段的两个输出选项，取值与变体键
 * 的同名字段一致（管线组装把混合状态与采样描述填进键后一并传入）。
 * dual_source_blending 为真表示混合状态的目标 0 用了双源混合因子，翻译库据此把
 * SV_Target0 与 SV_Target1 发成位置号 0 的 Index 0 与 1；为假时不设该选项。
 * sample_count 非 0 时光栅器采样数按立即数交给翻译库（它用这个数回答
 * GetRenderTargetSampleCount 与 GetSamplePosition）；0 时不设该选项。两个参数
 * 只对像素阶段起作用；其余阶段忽略。像素阶段恒设降为辅助线程（discard
 * 译成 OpDemoteToHelperInvocation）。几何、外壳与域阶段的
 * SV_ViewportArrayIndex 与 SV_RenderTargetArrayIndex 输出由翻译库发成
 * ViewportIndex 与 Layer 内建变量（外壳与域的输出另声明
 * ShaderViewportIndexLayerEXT），本驱动不另处理；顶点的 SV_Position 与
 * 几何的 SV_Position 都是 Position 内建。
 *
 * 外壳与域阶段的补丁位置偏移走下面的三个带 patch 的入口：本入口不交偏移
 * （等价于 patch_location_offset_in 为 D3D12_SHADER_DXIL_PATCH_OFFSET_NONE、
 * patch_location_offset_out 为空），域段经它翻译按"必须先翻外壳"拒绝。
 *
 * 资源按根签名映射：回调把翻译库在绑定里给出的阶段交给映射函数，各阶段按
 * 可见性为 ALL 或本阶段（几何是 GEOMETRY，外壳与域是 HULL 与 DOMAIN）的根
 * 参数与静态采样器取绑定，规则与计算路径相同（见 d3d12_dxil_bindings.h）；
 * 映射失败走翻译失败的一般路径，unsupported 保持为假。阶段不是像素、顶点、
 * 几何、外壳与域时拒绝，unsupported 置真。
 * out 不可为空。成功返回 NULL。失败返回 out->reason。 */
const char *
d3d12_shader_dxil_translate_gfx(const struct d3d12_dxil_program *program,
                                const struct d3d12_root_signature *root_signature,
                                bool dual_source_blending,
                                unsigned sample_count,
                                struct d3d12_shader_dxil_output *out);

/* 图形入口，多带设备上判定的着色器能力，取选项的规则与上面的计算入口相同；
 * caps 为空时与上面的入口相同。五种图形阶段（像素、顶点、几何、外壳与域）
 * 各传一次；外壳与域的补丁位置偏移同上，走带 patch 的入口。 */
const char *
d3d12_shader_dxil_translate_gfx_caps(
   const struct d3d12_dxil_program *program,
   const struct d3d12_root_signature *root_signature,
   const struct d3d12_shader_caps *caps,
   bool dual_source_blending, unsigned sample_count,
   const struct d3d12_shader_dxil_view_instancing *vi,
   struct d3d12_shader_dxil_output *out);

/* 带补丁位置偏移的图形入口（D12-GTS-TESS），与 d3d12_shader_dxil_translate_gfx
 * 同形，多两个参数：
 * - patch_location_offset_in 是域段（4）用的偏移：外壳段翻完后由调用方交来
 *   （与翻译库的
 *   dxil_spv_converter_set_patch_location_offset 一致）；为
 *   D3D12_SHADER_DXIL_PATCH_OFFSET_NONE 时写原因拒绝（必须先翻外壳）。
 *   外壳与其余阶段忽略它，外壳段不设偏移，翻译库自动按控制点输出签名算。
 * - patch_location_offset_out 是外壳段（3）的输出：翻完取出翻译库算好的偏移
 *   （dxil_spv_converter_get_patch_location_offset），交给域段的
 *   patch_location_offset_in；为空时不取。其余阶段不写它。
 * 其余行为（选项、根签名、回调、结果提取与失败行）与不带 patch 的两个入口
 * 完全相同；结果里的细分信息见 struct d3d12_shader_dxil_output 的 tess。 */
const char *
d3d12_shader_dxil_translate_gfx_patch(
   const struct d3d12_dxil_program *program,
   const struct d3d12_root_signature *root_signature,
   bool dual_source_blending, unsigned sample_count,
   unsigned patch_location_offset_in,
   unsigned *patch_location_offset_out,
   struct d3d12_shader_dxil_output *out);

/* 上面的入口带设备上判定的着色器能力，取选项的规则与计算入口相同；caps 为空
 * 时与不带 caps 的带 patch 入口相同。生产路径（图形管线状态）走这里。 */
const char *
d3d12_shader_dxil_translate_gfx_caps_patch(
   const struct d3d12_dxil_program *program,
   const struct d3d12_root_signature *root_signature,
   const struct d3d12_shader_caps *caps,
   bool dual_source_blending, unsigned sample_count,
   unsigned patch_location_offset_in,
   unsigned *patch_location_offset_out,
   const struct d3d12_shader_dxil_view_instancing *vi,
   struct d3d12_shader_dxil_output *out);

/* 图形阶段（外壳与域）的 DXBC 带 patch 入口：与上面的 DXBC 图形入口同形，
 * 多补丁位置偏移的两个参数（见 d3d12_shader_dxil_translate_gfx_patch 的
 * 注释），行为与 DXIL 的带 patch 入口共用一份实现（DXBC 一路不带着色器能力，
 * 与不带 caps 的 DXIL 入口相同）。d3d12_shader_dxbc.h 的
 * d3d12_shader_dxbc_translate_gfx_patch 转交到这里。 */
const char *
d3d12_shader_dxil_translate_dxbc_gfx_patch(
   const struct d3d12_dxil_program *program,
   const struct d3d12_shader_info *info,
   const struct d3d12_root_signature *root_signature,
   bool dual_source_blending, unsigned sample_count,
   unsigned patch_location_offset_in,
   unsigned *patch_location_offset_out,
   struct d3d12_shader_dxil_output *out);

/* 图形阶段（像素、顶点、几何、外壳与域）的 DXBC 入口，与上面的 DXIL 图形入口
 * 同形，多带着色器对象的内容（合成容器要用三组 DDI 签名条目）。两个入口共用
 * 同一份实现：回调、选项、根签名设置、结果提取与失败行都相同，差别只有解析
 * 结果怎么来。程序种类不是图形的五种阶段时拒绝，unsupported 置真；外壳与域的
 * 补丁位置偏移走 d3d12_shader_dxbc.h 的带 patch 入口。
 * out 不可为空。成功返回 NULL。失败返回 out->reason。 */
const char *
d3d12_shader_dxil_translate_dxbc_gfx(
   const struct d3d12_dxil_program *program,
   const struct d3d12_shader_info *info,
   const struct d3d12_root_signature *root_signature,
   bool dual_source_blending, unsigned sample_count,
   struct d3d12_shader_dxil_output *out);

/* 图形着色器的系统值检查：按 DDI 签名条目的 SystemValue（D3D10_SB_NAME），两种
 * 字节码同一张表。24 可变速率着色、25 剔除图元两项无条件拒绝（本驱动不报对应的
 * 能力）；23 重心坐标只在图形能力结构的 fragment_shader_barycentric 为假时拒绝
 * （启用了之后翻译库译成 BaryCoordKHR 等内建，放行），caps 为空时按未启用处理。
 * 4 SV_RenderTargetArrayIndex 与 5 SV_ViewportArrayIndex 按翻译库
 * 要声明的 SPIR-V 能力判定：每项一项基础能力（4 要 Geometry，要 geometryShader；
 * 5 要 MultiViewport，要 multiViewport），输出且阶段不是几何段时再声明
 * ShaderViewportIndexLayerEXT（4 另要 shaderOutputLayer，5 另要
 * shaderOutputViewportIndex）；要求的字段任一为假时拒绝。输入、输出与补丁常量
 * 三组都查（D12-GTS-TESS：外壳与域的第三组签名；补丁常量一组的方向随阶段——
 * 外壳是输出，域是输入），其余取值放行：细分因子（11～22）、SV_DomainLocation
 * 与 SV_OutputControlPointID（走专用寄存器，不进签名）与 SV_PrimitiveID 都不在
 * 拒绝表里。不进签名的系统值与像素输入的裁剪、剔除距离由 PanVK 编译入口按
 * SPIR-V 能力核对。info 不可为空（三组条目可以为空）；caps 为内部设备的图形能力，
 * 为空时按"graphics capabilities unavailable"拒绝查到的视口号或层号条目。
 * 放行返回 NULL、*key 置空；拒绝时把原因（阶段、方向、条目序号、寄存器、
 * 掩码、取值与名字、译出要声明的能力、要求的字段、为假的字段与实际取值）写进
 * reason 并返回它，*key 置为这一类拒绝的日志计数键（字符串常量）。本函数不写日志。 */
const char *
d3d12_shader_dxil_check_gfx_sysvals(const struct d3d12_shader_info *info,
                                    const struct d3d12_gfx_caps *caps,
                                    char *reason, size_t reason_size,
                                    const char **key);

/* 释放 spirv 与 entry_point，并把二者与 spirv_size 清零。不改 reason。
 * out 为空时不做任何事。 */
void
d3d12_shader_dxil_output_free(struct d3d12_shader_dxil_output *out);

/* 以下一项只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。"同一
 * 资源只写一次"与"同一原因的失败只写一次"的计数在日志模块里，单测用
 * d3d12_log_reset_for_test 清空。 */

/* 用一条计算阶段的绑定调用四个重映射回调之一。
 * class_id：0 SRV，1 UAV，2 CBV，3 采样器。其余值写一行并返回 -1。
 * rs 是这次翻译用的根签名，可以为空。range_size 与 alignment 原样交给映射
 * 函数（无界数组取 0xFFFFFFFF）。阶段固定为 COMPUTE（绑定结构里的阶段由本
 * 函数填）。回调返回假时本函数返回 0；返回真时返回 1，并把回调交给翻译库的
 * 绑定复制进 out_bindings（非空时；采样器是表内堆或静态采样的那份绑定）。 */
int
d3d12_shader_dxil_remap_for_test(unsigned class_id, unsigned kind,
                                 unsigned space, unsigned reg,
                                 unsigned range_size, unsigned alignment,
                                 int has_counter,
                                 const struct d3d12_root_signature *rs,
                                 struct d3d12_dxil_binding_output *out_bindings);

/* 以下两项只供单测：核对按设备能力挑出的翻译选项。选项由翻译库在转换时读走，
 * 翻译结果里看不出来（原生 16 位的选项对本来就带 16 位运算的着色器不改变码流），
 * 所以单测按编号查最近一次翻译加成功的选项。
 *
 * d3d12_shader_dxil_record_options_for_test(true) 打开记录，此后每次翻译开始时清空
 * 记录；false 关闭记录（缺省关闭，多线程的翻译用例不记录）。编号是翻译库的
 * dxil_spv_option 取值，本头不引翻译库的头，单测按数字查（例如原生 16 位是 16、
 * 8 位点积是 17、反规格化保留是 26）。 */
void
d3d12_shader_dxil_record_options_for_test(bool enable);

/* 最近一次翻译里是否加成功了编号为 type 的选项。记录没有打开时恒为假。 */
bool
d3d12_shader_dxil_option_added_for_test(unsigned type);

/* 最近一次翻译里编号为 type 的选项拿到的载荷（按位记录，各位的含义见下面的
 * D3D12_SHADER_DXIL_OPTION_BITS_*）。记录没有打开、这一项没有加成功、或这一项没有
 * 载荷的记录时返回 0，所以先按 d3d12_shader_dxil_option_added_for_test 确认加过。
 * 载荷由模块在写选项结构之后按结构里的字段算出，取值写反或写死都会改变这里。 */
unsigned
d3d12_shader_dxil_option_bits_for_test(unsigned type);

/* 编号 53（翻译库的 DXIL_SPV_OPTION_OPACITY_MICROMAP）的载荷记录：第 0 位是
 * trace_ray_enabled，第 1 位是 ray_query_force_omm_execution_mode_in_legacy_sm。
 * 前者的来源是管线配置的 ALLOW_OPACITY_MICROMAPS_0110（0x400），后者恒假（见
 * d3d12_shader_dxil.c 里 add_opacity_micromap_option 一段的说明）。 */
#define D3D12_SHADER_DXIL_OPTION_BITS_OPACITY_MICROMAP_TRACE_RAY 0x1u
#define D3D12_SHADER_DXIL_OPTION_BITS_OPACITY_MICROMAP_LEGACY_SM 0x2u

#ifdef __cplusplus
}
#endif

#endif /* D3D12_SHADER_DXIL_H */
