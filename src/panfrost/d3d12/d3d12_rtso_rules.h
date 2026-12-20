/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 光追状态对象建立输入的中立化（模块文档
 * rk3588gpu-win/docs/d3d12/advanced/raytracing/）。
 *
 * 把运行时交下的 D3D12DDIARG_CREATE_STATE_OBJECT_0054 与它的子对象数组整理成
 * struct d3d12_rtso_desc：状态对象类型、配置标志、节点掩码、全局与局部根签名、
 * DXIL 库（码流、长度、导出表）、已有集合、命中组、着色器配置与管线配置，以及
 * 运行时生成的函数摘要。检查次序固定，第一处不合格就返回。本头不分配内存、
 * 不写日志、不改模块状态：中立结构由调用方提供，拒绝的原因写进
 * struct d3d12_rtso_result（结果码、出错的子对象与其序号、英文原因串，字段与
 * 取值都写进串里），日志行由状态对象的建立入口写。
 *
 * 子对象的指针原样记进中立结构：运行时的子对象与其中的码流在状态对象存续期间
 * 有效，驱动不必复制 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:9564-9570]。
 * 函数摘要里每个导出的关联子对象按指针认（D3D12DDI_FUNCTION_SUMMARY_NODE_0054
 * 的 ppAssociatedSubobjects [SDK: um/d3d12umddi.h]），因此每个中立项都
 * 带着它来自的子对象指针。
 *
 * 关联规则不在本头里求解。运行时已把 API 一层的子对象关联（含默认关联）折算成
 * 每个导出一条结点：「The runtime also converts any subobject association
 * definitions including default associations into an explicit list of
 * associations for every exported function」
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:9485-9494]。这与
 * vkd3d-proton 不同：它在 API 一层，要自己按默认关联与显式关联求解，因此它的
 * d3d12_state_object_parse_subobject 里有处理 SUBOBJECT_TO_EXPORTS_ASSOCIATION 与
 * DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION 两个分支
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:953-1301]；DDI 一层
 * 收不到这两种子对象（枚举里没有 7、8 [SDK: um/d3d12umddi.h]），本头
 * 按不合格拒绝。子对象按类型的其余分派照那份参考的同名分支
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:953-1301]。
 *
 * 第二部分（d3d12_rtso_export_assoc）把整理结果接上函数摘要：摘要里每个结点是一个
 * 着色器导出，结点的 ppAssociatedSubobjects 列出关联到它的子对象，按指针认
 * [SDK: um/d3d12umddi.h]。规范写明摘要为每个着色器导出（不是函数导出）告诉驱动
 * 关联到它的子对象，因此不列命中组
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:9605-9607]，命中组的未解析标志在
 * 命中组描述 D3D12DDI_HIT_GROUP_DESC_0054 自己的 SummaryFlags 里
 * [SDK: um/d3d12umddi.h]（开发板实测：
 * HelloWorld 的命中组 MyHitGroup 不在摘要里）。摘要里没有结点的命中组因此在导出表
 * 末尾各追加一项（没有结点，也没有关联）。本头把每个导出的关联、它来自哪份 DXIL 库的
 * 哪一项、以及命中组三个位置上的着色器记进 desc->exports 与 desc->hit_groups，
 * 并核对规范里几条必须一致的规则：一份导出关联的全局根签名、局部根签名各只能是一个；
 * 着色器配置与管线配置在整个状态对象里取值一致
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:1925-1927, 3595-3598, 3620-3623]；
 * 命中组与它三个着色器的局部根签名一致
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:1886-1901]。同一个子对象（或引用
 * 同一个根签名对象的两个子对象）在一个导出的关联里出现两次不算冲突：规范把冲突限定
 * 为不同的子对象定义，同一子对象可以被多处关联引用
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:1827-1829, 1842-1844]；运行时把命中
 * 组上的关联折到组内着色器的结点上 [推断]，着色器另有同一份关联时结点里就有两次（开发
 * 板实测：探针的 rtp_hg0_chit 两次都是子对象 7）。
 * 导出名出现在两份 DXIL 库里、库导出的名字在摘要里没有结点、光追管线的导出或命中组
 * 带未解析标志，都按不合格拒绝。
 *
 * 各导出的着色器阶段由调用方经翻译库查询后填入（本头不调翻译库），本头只核对命中组
 * 各位置上的着色器阶段与位置相符（d3d12_rtso_check_export_stages）。名字拆分
 * （d3d12_rtso_split_name）照 vkd3d-proton 的 GetShaderStackSize 做法：按第一个
 * "::" 拆出组名与角色名，角色名只认 intersection、closesthit、anyhit 三种
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:266-277, 330-355]，
 * 与规范的名字形式相同 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5194-5201]。
 *
 * 第三部分是缺省管线栈大小的公式（d3d12_rtso_default_stack_size）：状态对象的建立
 * 把各阶段栈大小的最大值算出来交进去，属性入口回答的就是这个值或后来设定的值
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:2650-2708]。
 *
 * 文档：D12-ADV-RT
 */

#ifndef D3D12_RTSO_RULES_H
#define D3D12_RTSO_RULES_H

#include "d3d12_adapter.h"
#include "d3d12_pipeline_trace.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* 每类子对象的上限。超出时按不合格拒绝并写出类型与上限，不做部分收录：状态对象
 * 少收一个子对象会静默丢掉导出或关联，宁可让建立失败。 */
#define D3D12_RTSO_MAX_ROOT_SIGNATURES 256u
#define D3D12_RTSO_MAX_LIBRARIES 256u
#define D3D12_RTSO_MAX_COLLECTIONS 256u
#define D3D12_RTSO_MAX_HIT_GROUPS 256u

/* 原因串上限。调用方读取 result->reason，不另行分配。 */
#define D3D12_RTSO_REASON_MAX 320

/* DXIL 库长度的上限：头里的长度（容器的总大小，或程序以双字计的长度折成字节）超过
 * 它时按坏头拒绝。取值与读代码时对容器与程序大小的上限同一口径
 * （d3d12_pipeline_trace.c 的 64 MiB），挡住明显不对的头。 */
#define D3D12_RTSO_LIBRARY_MAX (64u * 1024u * 1024u)

/* 着色器配置的属性上限 32 字节，与光线递归深度的上限 31 一样取自规范
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5412, 5420]。 */
#define D3D12_RTSO_MAX_ATTRIBUTE_SIZE 32u
#define D3D12_RTSO_MAX_TRACE_RECURSION_DEPTH 31u

/* 不是某个子对象引起的原因：result->subobject_index 写这个值，result->subobject
 * 为 NULL。 */
#define D3D12_RTSO_NO_SUBOBJECT 0xffffffffu

/* 中立结构里的表没有对应项时的下标。与 D3D12_RTSO_NO_SUBOBJECT 分开：那个是建立
 * 参数里的子对象序号，这个是中立结构里的表下标。 */
#define D3D12_RTSO_NONE 0xffffffffu

/* 一个状态对象收录的导出上限。函数摘要里的导出个数超过它时按不合格拒绝并写出个数与
 * 上限，不做部分收录：少收一个导出会让命中组或着色器表静默指向别的导出。 */
#define D3D12_RTSO_MAX_EXPORTS 256u

/* 容器头里总大小的字节偏移：FourCC 4 字节、摘要 16 字节、主次版本各 2 字节之后
 * （与 d3d12_pipeline_trace.c 读同一个字段）。 */
#define D3D12_RTSO_CONTAINER_SIZE_OFFSET 24u

/* DXIL 程序头里以双字计的长度的字节偏移：程序版本 4 字节之后。其后第 8 字节起是位码
 * 头，以 'DXIL' 开头（d3d12_pipeline_trace.h 的 D3D12_DXIL_BITCODE_HEADER_OFFSET）
 * [参考: ext-src/DirectXShaderCompiler-docs/docs/DXIL.rst:3546-3556]。 */
#define D3D12_RTSO_PROGRAM_SIZE_OFFSET 4u

/* DXIL 库的两种形态。容器是应用交给 API 的整份 DXBC 容器（编译器的产物）；程序是
 * 容器里 DXIL 部分的数据，以 DXIL 程序头开头（程序版本、以双字计的长度，其后是
 * 'DXIL' 位码头与位码）。运行时经 DDI 交给状态对象的是后一种（开发板实测：
 * DXIL_LIBRARY 子对象的首个双字是程序版本 0x00060063，种类 6 的库、着色器模型
 * 6.3），与普通着色器入口收到的代码同一形态。两种形态都收，后续读法相同：翻译时
 * d3d12_dxil_program_read 对容器先取 DXIL 部分，对程序直接读程序头。 */
enum d3d12_rtso_library_form {
   D3D12_RTSO_LIBRARY_CONTAINER = 0,
   D3D12_RTSO_LIBRARY_PROGRAM,
};

/* 结果码。调用方按它折算 DDI 的返回值：OK 回 S_OK，INVALIDARG 回 E_INVALIDARG，
 * NOTIMPL 回 E_NOTIMPL（层级 1.1 的内容与本阶段不收的状态对象类型）。 */
enum d3d12_rtso_code {
   D3D12_RTSO_OK = 0,
   D3D12_RTSO_INVALIDARG,
   D3D12_RTSO_NOTIMPL,
};

/* 拒绝的原因。reason 为 NULL 表示通过，否则指向 reason_text；对象与字段、取值
 * 都写在原因串里，调用方按串去重（同一原因只写第一次日志）。subobject 非空时
 * 调用方还应写出它的类型与导出名（宽字符转成 UTF-8）。 */
struct d3d12_rtso_result {
   enum d3d12_rtso_code code;
   const D3D12DDI_STATE_SUBOBJECT_0054 *subobject;
   unsigned subobject_index;
   char reason_text[D3D12_RTSO_REASON_MAX];
   const char *reason;
};

/* 一个根签名子对象：DDI 交来的句柄（全局的那个在 hGlobalRootSignature、局部的
 * 在 hLocalRootSignature，两者的结构同形），以及它来自的子对象与序号。 */
struct d3d12_rtso_root_signature {
   const D3D12DDI_STATE_SUBOBJECT_0054 *subobject;
   D3D12DDI_HROOTSIGNATURE handle;
   unsigned subobject_index;
};

/* 一份 DXIL 库。库描述只有码流指针、没有长度 [SDK: um/d3d12umddi.h]，
 * 长度按形态从头里取：容器取第 24 字节处的总大小（'DXBC' 4 字节、摘要 16 字节、
 * 主次版本各 2 字节之后）；程序取第 4 字节处以双字计的长度乘 4。form 记形态，
 * blob 与 size 是整份码流（容器或程序），交给翻译时不再区分。导出表原样引用；
 * export_count 为 0 时表示库里的全部导出都被交出
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3502]。 */
struct d3d12_rtso_library {
   const D3D12DDI_STATE_SUBOBJECT_0054 *subobject;
   enum d3d12_rtso_library_form form;
   const unsigned char *blob;
   unsigned size;
   const D3D12DDI_EXPORT_DESC_0054 *exports;
   unsigned export_count;
   unsigned subobject_index;
};

/* 一个已有集合子对象：集合的状态对象句柄与导出表（0 表示集合的全部导出）。 */
struct d3d12_rtso_collection {
   const D3D12DDI_STATE_SUBOBJECT_0054 *subobject;
   D3D12DDI_HSTATEOBJECT_0054 handle;
   const D3D12DDI_EXPORT_DESC_0054 *exports;
   unsigned export_count;
   unsigned subobject_index;
};

/* 一个命中组子对象。描述原样引用：名字是宽字符，交回标识与栈大小时要用。三个位置与
 * 命中组自身的导出在 d3d12_rtso_export_assoc 之后填 desc->exports 的下标：
 * export_index 总有值（摘要里没有命中组的结点时是追加的那一项）；三个位置为
 * D3D12_RTSO_NONE 表示描述里没有给那个位置，或导入名在导出表里找不到（只有集合能
 * 留下这种情形）。 */
struct d3d12_rtso_hit_group {
   const D3D12DDI_STATE_SUBOBJECT_0054 *subobject;
   const D3D12DDI_HIT_GROUP_DESC_0054 *desc;
   unsigned subobject_index;
   unsigned export_index;
   unsigned any_hit;
   unsigned closest_hit;
   unsigned intersection;
};

/* 着色器配置。同一个状态对象里可以有多个（运行时按导出关联），本结构记第一个
 * 交来的那份，作为整个状态对象的取值；各导出关联的配置由读函数摘要的一侧按取值与
 * 这一份比，规范要求它们一致 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3595-3598]。
 * 光追管线自己没有、而引用的集合有时，由状态对象的建立入口取集合的那一份。 */
struct d3d12_rtso_shader_config {
   const D3D12DDI_STATE_SUBOBJECT_0054 *subobject;
   unsigned subobject_index;
   unsigned payload_size;
   unsigned attribute_size;
};

/* 管线配置。两版结构按适配器回答的光追层级与 DDI 构建号取：层级 1.0 一律按
 * _0054 读（只有 MaxTraceRecursionDepth），层级 1.1 时 0075 及以后的构建按
 * D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 读（多一项 Flags）[SDK: um/d3d12umddi.h]
 * （选法的依据见 d3d12_rtso_pipeline_config_has_flags）。has_flags 为假时 flags 为
 * 0。flags 里收下 DDI 的完整三位（SKIP_TRIANGLES 0x100、SKIP_PROCEDURAL_PRIMITIVES
 * 0x200 与 ALLOW_OPACITY_MICROMAPS_0110 0x400），原值存进 flags；换成中立描述
 * create_flags 的位由建立入口按名字做（d3d12_rt_state_object.c 的 rtso_create_flags：
 * 两位跳过标志换成同值的 Vulkan 位，0x400 换成
 * VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT，即 Vulkan 的 bit 24，与
 * D3D12 的 0x400 不同值，不能按掩码下传）。第三位是层级 1.2 的不透明度微图标志：
 * 置位后管线才允许 TraceRay 遇到带微贴图的三角形，清位时按规范是未定义行为
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3667, 3679]。这里按名字收下、只核对
 * 它不与其他位冲突；层级 1.2 何时对应用回答由另一单放开（d3d12_caps_rules.h 的层级
 * 回答），在放开之前层级 1.1 下应用不会交这一位。
 * 多份时的规则与着色器配置相同
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3620-3623]。 */
struct d3d12_rtso_pipeline_config {
   const D3D12DDI_STATE_SUBOBJECT_0054 *subobject;
   unsigned subobject_index;
   unsigned max_trace_recursion_depth;
   unsigned flags;
   bool has_flags;
};

/* 命中组内的三个着色器位置，也是 GetShaderStackSize 名字后缀的三种取值
 * （"组名::intersection"、"组名::closesthit"、"组名::anyhit"，大小写敏感）
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5194-5201]。 */
enum d3d12_rtso_name_kind {
   D3D12_RTSO_NAME_UNKNOWN = 0,
   D3D12_RTSO_NAME_INTERSECTION,
   D3D12_RTSO_NAME_CLOSEST_HIT,
   D3D12_RTSO_NAME_ANY_HIT,
};

/* 一个导出经翻译库查询得到的阶段。本头不调翻译库：整理出导出表之后，调用方按导出的
 * 修饰名向翻译库查询各导出的阶段填进 exports[].stage，再调
 * d3d12_rtso_check_export_stages 核对命中组各位置上的着色器阶段与位置相符。命中组自身
 * 的导出不是 DXIL 函数，阶段留 UNKNOWN。 */
enum d3d12_rtso_stage {
   D3D12_RTSO_STAGE_UNKNOWN = 0,
   D3D12_RTSO_STAGE_RAYGEN,
   D3D12_RTSO_STAGE_MISS,
   D3D12_RTSO_STAGE_CALLABLE,
   D3D12_RTSO_STAGE_ANY_HIT,
   D3D12_RTSO_STAGE_CLOSEST_HIT,
   D3D12_RTSO_STAGE_INTERSECTION,
};

/* 一个导出。node 是函数摘要里的结点；name 与 mangled 是它给出的未修饰名与修饰名：
 * 前者对上层的名字（pfnGetShaderIdentifier、pfnGetShaderStackSize 的入参），后者给
 * 翻译库取导出（dxil_spv_converter_set_entry_point 收修饰名
 * [参考: ext-src/dxil-spirv/dxil_spv_c.h]）。摘要里没有结点的导出
 * node 为 NULL：命中组（name 是 HitGroupExport，mangled 为 NULL，关联都是
 * D3D12_RTSO_NONE），以及状态对象的建立入口从被引用集合补进来的导出。
 *
 * 关联到的四个子对象记中立结构里的表下标，没有关联时为 D3D12_RTSO_NONE。
 * library 与 collection 说明导出从哪来：来自 DXIL 库时 library 是库的下标、
 * library_export 是库导出项（库内名见 d3d12_rtso_library_name）；来自已有集合时
 * collection 是集合的下标；命中组的导出由 HIT_GROUP 子对象定义，两者都是
 * D3D12_RTSO_NONE。 */
struct d3d12_rtso_export {
   const D3D12DDI_FUNCTION_SUMMARY_NODE_0054 *node;
   const wchar_t *name;
   const wchar_t *mangled;
   unsigned global_root_signature;
   unsigned local_root_signature;
   unsigned library;
   unsigned collection;
   const D3D12DDI_EXPORT_DESC_0054 *library_export;
   enum d3d12_rtso_stage stage;
   bool has_shader_config;
   bool has_pipeline_config;
};

/* 名字拆分的两半。group 指向原串内部（不复制），group_length 是 "::" 之前的宽字符
 * 个数；kind 是角色名的种类，没有 "::" 或角色名不是三种之一时为
 * D3D12_RTSO_NAME_UNKNOWN。 */
struct d3d12_rtso_split {
   const wchar_t *group;
   unsigned group_length;
   enum d3d12_rtso_name_kind kind;
};

/* 建立输入的整理结果。类型只收集合（0）与光追管线（3）；节点掩码没有子对象时
 * has_node_mask 为假；两个配置都只记第一个，没有时对应的 has_ 为假；函数摘要
 * 是运行时生成的，集合与光追管线都可能带。
 *
 * allow_additions 为真表示任一状态对象配置子对象带了
 * ALLOW_STATE_OBJECT_ADDITIONS（0x4，层级 1.1 才有，层级 1.0 时按未实现拒绝，见
 * d3d12_rtso_add_subobject）。它在两种状态对象上含义不同：光追管线上表示可以被
 * AddToStateObject 追加（建立入口据此把管线建成"库加自链接"两步）；集合上是
 * "带这一位的集合可以被任意可执行状态对象引用，不带这一位的集合只能被同样不带这一位
 * 的可执行状态对象引用"。这一对集合规则由运行时把关：本驱动既不校验也不写原因（与
 * vkd3d-proton 相同），这里只把这一位收下、记下取值。光追管线上的这一位由
 * pfnAddToStateObject 按对象读：父对象与追加部分都要带它
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3385、3791-3794]。
 */
struct d3d12_rtso_desc {
   D3D12DDI_STATE_OBJECT_TYPE type;
   D3D12DDI_STATE_OBJECT_FLAGS config_flags;
   bool allow_additions;

   bool has_node_mask;
   unsigned node_mask;

   unsigned global_root_signature_count;
   struct d3d12_rtso_root_signature global_root_signatures[D3D12_RTSO_MAX_ROOT_SIGNATURES];
   unsigned local_root_signature_count;
   struct d3d12_rtso_root_signature local_root_signatures[D3D12_RTSO_MAX_ROOT_SIGNATURES];

   unsigned library_count;
   struct d3d12_rtso_library libraries[D3D12_RTSO_MAX_LIBRARIES];

   unsigned collection_count;
   struct d3d12_rtso_collection collections[D3D12_RTSO_MAX_COLLECTIONS];

   unsigned hit_group_count;
   struct d3d12_rtso_hit_group hit_groups[D3D12_RTSO_MAX_HIT_GROUPS];

   bool has_shader_config;
   struct d3d12_rtso_shader_config shader_config;

   bool has_pipeline_config;
   struct d3d12_rtso_pipeline_config pipeline_config;

   const D3D12DDI_STATE_SUBOBJECT_0054 *subobjects_base;
   unsigned subobject_count;

   const D3D12DDI_FUNCTION_SUMMARY_0054 *summary;

   /* 导出表由 d3d12_rtso_export_assoc 填：摘要里的每个结点一项，次序与摘要相同；
    * 摘要里没有结点的命中组按命中组的次序接在后面，各一项。 */
   unsigned export_count;
   struct d3d12_rtso_export exports[D3D12_RTSO_MAX_EXPORTS];
};

/* 记一次拒绝并回 0。subobject 可以为空（原因不是某个子对象时），序号写
 * D3D12_RTSO_NO_SUBOBJECT。 */
static inline int
d3d12_rtso_reject(struct d3d12_rtso_result *result, enum d3d12_rtso_code code,
                  const D3D12DDI_STATE_SUBOBJECT_0054 *subobject,
                  unsigned subobject_index, const char *fmt, ...)
{
   va_list ap;

   result->code = code;
   result->subobject = subobject;
   result->subobject_index = subobject_index;
   va_start(ap, fmt);
   vsnprintf(result->reason_text, sizeof(result->reason_text), fmt, ap);
   va_end(ap);
   result->reason_text[sizeof(result->reason_text) - 1] = '\0';
   result->reason = result->reason_text;
   return 0;
}

/* 管线配置按哪一版结构读：返回真时按 _0075 读（多 Flags 一项），假时按 _0054 读
 * （只有 MaxTraceRecursionDepth）。rt_tier 是适配器回答的光追层级
 * （D3D12DDI_RAYTRACING_TIER，d3d12_adapter_rt_tier），ddi_build 是设备与运行时谈定
 * 的构建号。
 *
 * 层级低于 1.1 时一律按 _0054 读，不读 Flags：带 Flags 的 API 结构
 * D3D12_RAYTRACING_PIPELINE_CONFIG1 要求层级 1.1
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3641]，层级 1.0 下应用不能合法地
 * 交来 Flags。开发板实测：驱动报 0118 一档、回答层级 1.0 时按 _0075 读，同一探针
 * 进程两块适配器上第 4 字节起分别读出 0 与 0x287（含 D3D12DDI_RAYTRACING_PIPELINE_FLAGS
 * 定义之外的位），那 4 字节不是运行时写的标志。
 *
 * 层级 1.1 及以上（后端报告光追管线时适配器缺省回答的 1.2 也在其中）时按构建号取：
 * 头里类型 10 的注释只写旧驱动收 _0054、新驱动收 _0075 [SDK: um/d3d12umddi.h]，规范的
 * DDI 一节只列 _0054 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:9513]，运行时按
 * 什么区分没有查到参考。
 * 判据因此是层级不低于 1.1：回答 1.2 的适配器同样按 _0075 读，与回答 1.1 时一致。
 * 开发板实测（第 55 包 30.0.1204.157，两个架构的探针 -rtp 各一份驱动日志）：层级 1.1
 * 下应用交来的管线配置子对象两个架构共 24 行（K 级 4 行、V 级 20 行），第 4 字节起的
 * 双字全为 0x00000000，即这一档读到的两位跳过标志都是 0；两位非 0 的取值按
 * d3d12_rtso_add_subobject 的判定收下或拒绝（管线的遍历行为随它变，由探针与 vkray 的
 * 管线标志项核对）。这里比的是各接口版本自己的构建号（0075 一档是 5，0118 一档是
 * 118），本驱动只报 0110～0118 一档，构建号一项的比较结果恒为真。 */
static inline bool
d3d12_rtso_pipeline_config_has_flags(unsigned ddi_build, unsigned rt_tier)
{
   return rt_tier >= (unsigned)D3D12DDI_RAYTRACING_TIER_1_1 &&
          ddi_build >= D3D12DDI_BUILD_VERSION_0075;
}

/* 把一个子对象收进中立结构。收下返回 1，拒绝返回 0 并写原因。ddi_build 与 rt_tier
 * 的含义见 d3d12_rtso_pipeline_config_has_flags。 */
static inline int
d3d12_rtso_add_subobject(struct d3d12_rtso_desc *out,
                         const D3D12DDI_STATE_SUBOBJECT_0054 *sub,
                         unsigned index, unsigned ddi_build, unsigned rt_tier,
                         struct d3d12_rtso_result *result)
{
   switch (sub->Type) {
   case D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG: {
      const D3D12DDI_STATE_OBJECT_CONFIG_0054 *config =
         (const D3D12DDI_STATE_OBJECT_CONFIG_0054 *)sub->pDesc;
      const unsigned flags = (unsigned)config->Flags;
      /* 层级 1.0 的两个集合标志与层级 1.1 的那一位
       * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3365-3395]。 */
      const unsigned lazy_flag =
         (unsigned)D3D12DDI_STATE_OBJECT_FLAG_ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS;
      const unsigned external_flag =
         (unsigned)D3D12DDI_STATE_OBJECT_FLAG_ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS;
      const unsigned additions_flag =
         (unsigned)D3D12DDI_STATE_OBJECT_FLAG_ALLOW_STATE_OBJECT_ADDITIONS;

      /* 两个集合标志都收下并累加：ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS
       * 表示集合可以延迟编译（集合的一项），ALLOW_EXTERNAL_DEPENDENCIES_ON_
       * LOCAL_DEFINITIONS 表示集合的导出可以被容器状态对象的其余部分调用。两者
       * 都是层级 1.0 的集合标志，是否真正支持由建立集合的一侧判断。
       * ALLOW_STATE_OBJECT_ADDITIONS 属层级 1.1：层级 1.1 及以上（适配器回答的 1.2
       * 也在其中）时收下并记进 allow_additions，层级 1.0 时按未实现拒绝
       * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3385-3395]。 */
      const unsigned tier_1_0_flags = lazy_flag | external_flag;
      const unsigned accepted_flags =
         rt_tier >= (unsigned)D3D12DDI_RAYTRACING_TIER_1_1
            ? (tier_1_0_flags | additions_flag)
            : tier_1_0_flags;

      if ((flags & ~accepted_flags) != 0) {
         if ((flags & additions_flag) != 0)
            return d3d12_rtso_reject(
               result, D3D12_RTSO_NOTIMPL, sub, index,
               "state object config subobject %u has Flags 0x%x: "
               "ALLOW_STATE_OBJECT_ADDITIONS belongs to raytracing tier 1.1 "
               "(AddToStateObject) and the adapter answers tier %u, so the "
               "flag is not accepted",
               index, flags, rt_tier);
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "state object config subobject %u has Flags 0x%x, which are not "
            "state object flags",
            index, flags);
      }
      /* 多个配置子对象的标志按位累积（与 vkd3d-proton 的同名分支同一做法
       * [参考: ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:968-988]）。 */
      out->config_flags =
         (D3D12DDI_STATE_OBJECT_FLAGS)((unsigned)out->config_flags | flags);
      if ((flags & additions_flag) != 0)
         out->allow_additions = true;
      return 1;
   }

   case D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE: {
      const bool global =
         sub->Type == D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
      const unsigned count =
         global ? out->global_root_signature_count : out->local_root_signature_count;
      struct d3d12_rtso_root_signature *entry;

      if (count >= D3D12_RTSO_MAX_ROOT_SIGNATURES)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "%s root signature subobject %u is number %u; at most %u are "
            "accepted",
            global ? "global" : "local", index, count + 1,
            D3D12_RTSO_MAX_ROOT_SIGNATURES);
      if (global) {
         entry = &out->global_root_signatures[out->global_root_signature_count++];
         entry->handle = ((const D3D12DDI_GLOBAL_ROOT_SIGNATURE_0054 *)sub->pDesc)
                            ->hGlobalRootSignature;
      } else {
         entry = &out->local_root_signatures[out->local_root_signature_count++];
         entry->handle = ((const D3D12DDI_LOCAL_ROOT_SIGNATURE_0054 *)sub->pDesc)
                            ->hLocalRootSignature;
      }
      entry->subobject = sub;
      entry->subobject_index = index;
      return 1;
   }

   case D3D12DDI_STATE_SUBOBJECT_TYPE_NODE_MASK: {
      const D3D12DDI_NODE_MASK_0054 *mask =
         (const D3D12DDI_NODE_MASK_0054 *)sub->pDesc;

      /* 单节点设备：0 与 1 是同一件事，更大的取值指本设备没有的节点
       * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3684-3702]。 */
      if (mask->NodeMask > 1u)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "node mask subobject %u has NodeMask %u; a single node device "
            "accepts 0 and 1",
            index, mask->NodeMask);
      if (out->has_node_mask && out->node_mask != mask->NodeMask)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "node mask subobject %u has NodeMask %u, while an earlier node "
            "mask subobject has %u",
            index, mask->NodeMask, out->node_mask);
      out->has_node_mask = true;
      out->node_mask = mask->NodeMask;
      return 1;
   }

   case D3D12DDI_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY: {
      const D3D12DDI_DXIL_LIBRARY_DESC_0054 *lib =
         (const D3D12DDI_DXIL_LIBRARY_DESC_0054 *)sub->pDesc;
      const unsigned char *blob = (const unsigned char *)lib->pDXILLibrary;
      struct d3d12_rtso_library *entry;
      enum d3d12_rtso_library_form form;
      const char *form_name;
      unsigned first;
      unsigned header;
      unsigned long long length;

      if (lib->NumExports != 0 && lib->pExports == NULL)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "DXIL library subobject %u has NumExports %u with a NULL pExports",
            index, lib->NumExports);
      if (blob == NULL)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "DXIL library subobject %u has a NULL pDXILLibrary", index);
      /* 码流由运行时保证可读（子对象与其中的码流在状态对象存续期间有效），这里只读
       * 头里认形态与取长度的几个双字：容器读到第 28 字节（魔数与总大小），程序读
       * 前 12 字节（程序版本、以双字计的长度与 'DXIL'）。判定次序与普通着色器的
       * 读法 d3d12_shader_code_read_info 相同：先认首个双字是不是 'DXBC'，再认第
       * 8 字节起是不是 'DXIL'。程序的种类（库为 6）与位码由翻译时的
       * d3d12_dxil_program_read 核对，两种形态走同一处。导出名不从码流里取：DDI 的
       * 函数摘要给出每个导出的未修饰名与修饰名
       * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:9605-9616]，翻译库从位码的
       * dx.entryPoints 元数据列出入口、按修饰名或未修饰名找函数
       * [参考: ext-src/dxil-spirv/dxil_spirv_c.cpp:514-538, 590-604]，容器里的运行时
       * 数据部分（RDAT）用不到，因此程序形态不缺导出信息。 */
      memcpy(&first, blob, sizeof(first));
      if (first == D3D12_DXBC_FOURCC) {
         unsigned size;

         memcpy(&size, blob + D3D12_RTSO_CONTAINER_SIZE_OFFSET, sizeof(size));
         form = D3D12_RTSO_LIBRARY_CONTAINER;
         form_name = "DXBC container";
         header = D3D12_DXBC_HEADER_SIZE;
         length = size;
      } else {
         unsigned magic;
         unsigned dwords;

         memcpy(&magic, blob + D3D12_DXIL_BITCODE_HEADER_OFFSET, sizeof(magic));
         if (magic != D3D12_DXIL_FOURCC)
            return d3d12_rtso_reject(
               result, D3D12_RTSO_INVALIDARG, sub, index,
               "DXIL library subobject %u is neither a DXBC container nor a "
               "DXIL program (first dword 0x%08x, dword at byte 8 0x%08x), "
               "length unknown",
               index, first, magic);
         memcpy(&dwords, blob + D3D12_RTSO_PROGRAM_SIZE_OFFSET, sizeof(dwords));
         form = D3D12_RTSO_LIBRARY_PROGRAM;
         form_name = "DXIL program";
         header = D3D12_DXIL_PROGRAM_HEADER_SIZE;
         length = (unsigned long long)dwords * 4u;
      }
      if (length < header)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "DXIL library subobject %u is a %s (first dword 0x%08x) of %llu "
            "bytes, smaller than its %u-byte header",
            index, form_name, first, length, header);
      if (length > D3D12_RTSO_LIBRARY_MAX)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "DXIL library subobject %u is a %s (first dword 0x%08x) of %llu "
            "bytes, above the %u-byte limit",
            index, form_name, first, length, D3D12_RTSO_LIBRARY_MAX);
      if (out->library_count >= D3D12_RTSO_MAX_LIBRARIES)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "DXIL library subobject %u is library %u; at most %u are accepted",
            index, out->library_count + 1, D3D12_RTSO_MAX_LIBRARIES);
      entry = &out->libraries[out->library_count++];
      entry->subobject = sub;
      entry->form = form;
      entry->blob = blob;
      entry->size = (unsigned)length;
      entry->exports = lib->pExports;
      entry->export_count = lib->NumExports;
      entry->subobject_index = index;
      return 1;
   }

   case D3D12DDI_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION: {
      const D3D12DDI_EXISTING_COLLECTION_DESC_0054 *collection =
         (const D3D12DDI_EXISTING_COLLECTION_DESC_0054 *)sub->pDesc;
      struct d3d12_rtso_collection *entry;

      /* 集合不能由集合组成，只有可执行的状态对象（光追管线）能收已有集合
       * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:1697-1699]。 */
      if (out->type == D3D12DDI_STATE_OBJECT_TYPE_COLLECTION)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "subobject %u is an existing collection in a collection state "
            "object; a collection cannot be made out of collections",
            index);
      if (collection->NumExports != 0 && collection->pExports == NULL)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "existing collection subobject %u has NumExports %u with a NULL "
            "pExports",
            index, collection->NumExports);
      if (out->collection_count >= D3D12_RTSO_MAX_COLLECTIONS)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "existing collection subobject %u is collection %u; at most %u are "
            "accepted",
            index, out->collection_count + 1, D3D12_RTSO_MAX_COLLECTIONS);
      entry = &out->collections[out->collection_count++];
      entry->subobject = sub;
      entry->handle = collection->hExistingCollection;
      entry->exports = collection->pExports;
      entry->export_count = collection->NumExports;
      entry->subobject_index = index;
      return 1;
   }

   case D3D12DDI_STATE_SUBOBJECT_TYPE_HIT_GROUP: {
      const D3D12DDI_HIT_GROUP_DESC_0054 *group =
         (const D3D12DDI_HIT_GROUP_DESC_0054 *)sub->pDesc;
      struct d3d12_rtso_hit_group *entry;

      if (group->HitGroupExport == NULL)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "hit group subobject %u has a NULL HitGroupExport", index);
      /* 三角形组不能带相交着色器，程序化组必须带
       * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:802-806, 3569-3575]。 */
      switch (group->Type) {
      case D3D12DDI_HIT_GROUP_TYPE_TRIANGLES:
         if (group->IntersectionShaderImport != NULL)
            return d3d12_rtso_reject(
               result, D3D12_RTSO_INVALIDARG, sub, index,
               "triangle hit group subobject %u (type %u) imports an "
               "intersection shader; a triangle hit group cannot have one",
               index, (unsigned)group->Type);
         break;
      case D3D12DDI_HIT_GROUP_TYPE_PROCEDURAL_PRIMITIVE:
         if (group->IntersectionShaderImport == NULL)
            return d3d12_rtso_reject(
               result, D3D12_RTSO_INVALIDARG, sub, index,
               "procedural hit group subobject %u (type %u) has no "
               "intersection shader; a procedural hit group needs one",
               index, (unsigned)group->Type);
         break;
      default:
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "hit group subobject %u has Type %u, which is not a hit group type",
            index, (unsigned)group->Type);
      }
      if (out->hit_group_count >= D3D12_RTSO_MAX_HIT_GROUPS)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "hit group subobject %u is hit group %u; at most %u are accepted",
            index, out->hit_group_count + 1, D3D12_RTSO_MAX_HIT_GROUPS);
      entry = &out->hit_groups[out->hit_group_count++];
      entry->subobject = sub;
      entry->desc = group;
      entry->subobject_index = index;
      return 1;
   }

   case D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG: {
      const D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 *config =
         (const D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 *)sub->pDesc;

      if (config->MaxAttributeSizeInBytes > D3D12_RTSO_MAX_ATTRIBUTE_SIZE)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "shader config subobject %u has MaxAttributeSizeInBytes %u, above "
            "the %u-byte limit",
            index, config->MaxAttributeSizeInBytes, D3D12_RTSO_MAX_ATTRIBUTE_SIZE);
      if (!out->has_shader_config) {
         out->has_shader_config = true;
         out->shader_config.subobject = sub;
         out->shader_config.subobject_index = index;
         out->shader_config.payload_size = config->MaxPayloadSizeInBytes;
         out->shader_config.attribute_size = config->MaxAttributeSizeInBytes;
      }
      return 1;
   }

   case D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG: {
      const bool has_flags =
         d3d12_rtso_pipeline_config_has_flags(ddi_build, rt_tier);
      /* 两版的 MaxTraceRecursionDepth 都在第 0 字节；Flags 只在按 _0075 读时取，
       * 按 _0054 读时不碰结构之后的内存。 */
      const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0054 *config =
         (const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0054 *)sub->pDesc;
      const unsigned flags =
         has_flags
            ? (unsigned)((const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 *)sub->pDesc)
                 ->Flags
            : 0u;
      const unsigned skip_triangles =
         (unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES;
      const unsigned skip_procedural =
         (unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
      const unsigned skip_both = skip_triangles | skip_procedural;
      const unsigned opacity_micromaps =
         (unsigned)D3D12DDI_RAYTRACING_PIPELINE_FLAG_ALLOW_OPACITY_MICROMAPS_0110;

      if (config->MaxTraceRecursionDepth > D3D12_RTSO_MAX_TRACE_RECURSION_DEPTH)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "pipeline config subobject %u has MaxTraceRecursionDepth %u, above "
            "the limit of %u",
            index, config->MaxTraceRecursionDepth,
            D3D12_RTSO_MAX_TRACE_RECURSION_DEPTH);
      /* Flags 只在按 _0075 读时有。DDI 的枚举三位：两个跳过图元的标志是层级 1.1 的
       * 管线标志 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3212, 3659-3680]，
       * 本驱动都收下、交给 PanVK 的同名管线标志；ALLOW_OPACITY_MICROMAPS_0110
       * （0x400）是层级 1.2 的不透明度微图标志，同样收下并存进
       * out->pipeline_config.flags，换成 Vulkan 位由建立入口按名字做（见
       * rtso_create_flags），因为两个取值不同（D3D12 0x400、Vulkan bit 24）。
       * 适配器回答 1.2 时三位都在层级之内，不另按位判层级；回答低于 1.1 时 flags 按 0
       * 读（见 d3d12_rtso_pipeline_config_has_flags），这一段的判定走不到。两位
       * 同设互斥：等同于给每一次 TraceRay 都同时上两个互相排斥的光线标志 [参考:
       * ext-src/DirectX-Specs/d3d/Raytracing.md:5485-5486]，按不合格拒绝。三位之外
       * 的位不是 DDI 的取值，同样按不合格拒绝：收下猜不出含义的标志会让管线少做
       * 遍历而不报错。 */
      if ((flags & skip_both) == skip_both)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "pipeline config subobject %u has Flags 0x%x: SKIP_TRIANGLES 0x%x "
            "and SKIP_PROCEDURAL_PRIMITIVES 0x%x are mutually exclusive",
            index, flags, skip_triangles, skip_procedural);
      if ((flags & ~(skip_both | opacity_micromaps)) != 0)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "pipeline config subobject %u has Flags 0x%x, which are not "
            "raytracing pipeline flags; the DDI flags are SKIP_TRIANGLES "
            "0x%x, SKIP_PROCEDURAL_PRIMITIVES 0x%x and "
            "ALLOW_OPACITY_MICROMAPS_0110 0x%x",
            index, flags, skip_triangles, skip_procedural,
            opacity_micromaps);
      if (!out->has_pipeline_config) {
         out->has_pipeline_config = true;
         out->pipeline_config.subobject = sub;
         out->pipeline_config.subobject_index = index;
         out->pipeline_config.max_trace_recursion_depth =
            config->MaxTraceRecursionDepth;
         out->pipeline_config.has_flags = has_flags;
         out->pipeline_config.flags = flags;
      }
      return 1;
   }

   case D3D12DDI_STATE_SUBOBJECT_TYPE_SHADER_EXPORT_SUMMARY: {
      const D3D12DDI_FUNCTION_SUMMARY_0054 *summary =
         (const D3D12DDI_FUNCTION_SUMMARY_0054 *)sub->pDesc;

      if (summary->NumExportedFunctions != 0 && summary->pSummaries == NULL)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "shader export summary subobject %u has NumExportedFunctions %u "
            "with a NULL pSummaries",
            index, summary->NumExportedFunctions);
      if (out->summary != NULL)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "subobject %u is a second shader export summary; the runtime sends "
            "one per state object",
            index);
      out->summary = summary;
      return 1;
   }

   case D3D12DDI_STATE_SUBOBJECT_TYPE_WORK_GRAPH:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_BLEND:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_SAMPLE_MASK:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_RASTERIZER:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_SAMPLE_DESC:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_FLAGS:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_GLOBAL_SERIALIZED_ROOT_SIGNATURE:
   case D3D12DDI_STATE_SUBOBJECT_TYPE_LOCAL_SERIALIZED_ROOT_SIGNATURE:
      /* 13 到 31 是图形、网格与可执行状态对象的子对象（工作图、混合、光栅化、
       * 渲染目标格式一类），光追管线与集合里不该出现。 */
      return d3d12_rtso_reject(
         result, D3D12_RTSO_INVALIDARG, sub, index,
         "subobject %u has type %u, which belongs to a graphics or executable "
         "state object, not to a raytracing state object",
         index, (unsigned)sub->Type);

   default:
      /* 7、8 与 12 是 API 一层才有的子对象：7 与 8 是两种关联子对象（运行时把
       * 它们折算进函数摘要），12 是带管线标志的 RAYTRACING_PIPELINE_CONFIG1
       * （层级 1.1 加的，DDI 一层由类型 10 的 _0075 版管线配置带出
       * 标志 [SDK: um/d3d12.h][SDK: um/d3d12umddi.h]）；DDI 一层都
       * 收不到。4、25、27 是两层都跳过的取值。 */
      if ((unsigned)sub->Type == 7u || (unsigned)sub->Type == 8u)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, index,
            "subobject %u has type %u, an API-only subobject association that "
            "the runtime converts into the shader export summary",
            index, (unsigned)sub->Type);
      return d3d12_rtso_reject(
         result, D3D12_RTSO_INVALIDARG, sub, index,
         "subobject %u has type 0x%x, which is not a raytracing state "
         "subobject type",
         index, (unsigned)sub->Type);
   }
}

/* 把建立参数整理成中立结构。收下返回 1，拒绝返回 0 并写原因。ddi_build 是设备
 * 与运行时谈定的 DDI 构建号（D3D12DDI_BUILD_VERSION_*），rt_tier 是适配器回答的
 * 光追层级（D3D12DDI_RAYTRACING_TIER），两者一起定管线配置的结构版本
 * （d3d12_rtso_pipeline_config_has_flags）。out 与 result 由调用方提供，成功时
 * result->reason 为 NULL。 */
static inline int
d3d12_rtso_parse(const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *args,
                 unsigned ddi_build, unsigned rt_tier,
                 struct d3d12_rtso_desc *out, struct d3d12_rtso_result *result)
{
   unsigned i;

   memset(result, 0, sizeof(*result));
   result->code = D3D12_RTSO_OK;
   result->subobject_index = D3D12_RTSO_NO_SUBOBJECT;

   if (args == NULL)
      return d3d12_rtso_reject(result, D3D12_RTSO_INVALIDARG, NULL,
                               D3D12_RTSO_NO_SUBOBJECT,
                               "the create state object arguments are NULL");
   if (args->NumSubobjects != 0 && args->pSubobjects == NULL)
      return d3d12_rtso_reject(
         result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
         "the create state object arguments have NumSubobjects %u with a NULL "
         "pSubobjects",
         args->NumSubobjects);

   switch (args->Type) {
   case D3D12DDI_STATE_OBJECT_TYPE_COLLECTION:
   case D3D12DDI_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE:
      break;
   case D3D12DDI_STATE_OBJECT_TYPE_EXECUTABLE:
      /* 4 是通用程序与工作图用的可执行状态对象 [SDK: um/d3d12umddi.h]，
       * 本阶段不收。 */
      return d3d12_rtso_reject(
         result, D3D12_RTSO_NOTIMPL, NULL, D3D12_RTSO_NO_SUBOBJECT,
         "state object type %u is an executable state object (generic programs "
         "and work graphs), which is not implemented",
         (unsigned)args->Type);
   default:
      return d3d12_rtso_reject(
         result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
         "state object type %u is not a state object type",
         (unsigned)args->Type);
   }

   memset(out, 0, sizeof(*out));
   out->type = args->Type;
   out->subobjects_base = args->pSubobjects;
   out->subobject_count = args->NumSubobjects;

   for (i = 0; i < args->NumSubobjects; i++) {
      /* pSubobjects 是子对象结构体的数组（不是指针数组），函数摘要的
       * ppAssociatedSubobjects 指的就是这里每个元素的地址，因此中立结构里记的
       * 子对象指针就是它。 */
      const D3D12DDI_STATE_SUBOBJECT_0054 *sub = &args->pSubobjects[i];

      if (sub->pDesc == NULL)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, sub, i,
            "subobject %u of type 0x%x has a NULL pDesc", i,
            (unsigned)sub->Type);
      if (!d3d12_rtso_add_subobject(out, sub, i, ddi_build, rt_tier, result))
         return 0;
   }

   return 1;
}

/* 把宽字符名转成 UTF-8 写进 dst，最多 cap 字节（含结尾的 0），返回写出的字节数。
 * 原因串是窄字符，拒绝时要写出导出名与命中组名，宽字符塞不进去。宽字符在 Windows 上
 * 是 UTF-16：代理对合成一个码位，孤立的代理写 U+FFFD。名字放不下时截断在码位边界上，
 * 不留半个字符。 */
static inline unsigned
d3d12_rtso_utf8_from_wide(const wchar_t *src, char *dst, unsigned cap)
{
   unsigned written = 0;
   unsigned i = 0;

   if (cap == 0)
      return 0;
   dst[0] = '\0';
   if (src == NULL)
      return 0;

   while (src[i] != L'\0') {
      unsigned code = (unsigned)(uint16_t)src[i];
      unsigned extra;

      i++;
      if (code >= 0xd800u && code <= 0xdbffu) {
         const unsigned low = (unsigned)(uint16_t)src[i];

         if (low >= 0xdc00u && low <= 0xdfffu) {
            code = 0x10000u + ((code - 0xd800u) << 10) + (low - 0xdc00u);
            i++;
            extra = 3;
         } else {
            code = 0xfffdu;
            extra = 2;
         }
      } else if (code >= 0xdc00u && code <= 0xdfffu) {
         code = 0xfffdu;
         extra = 2;
      } else if (code < 0x80u) {
         extra = 0;
      } else if (code < 0x800u) {
         extra = 1;
      } else {
         extra = 2;
      }

      /* extra + 1 个字节的数据，另留结尾的 0。 */
      if (written + extra + 2 > cap)
         break;

      switch (extra) {
      case 3:
         dst[written++] = (char)(0xf0u | (code >> 18));
         dst[written++] = (char)(0x80u | ((code >> 12) & 0x3fu));
         dst[written++] = (char)(0x80u | ((code >> 6) & 0x3fu));
         dst[written++] = (char)(0x80u | (code & 0x3fu));
         break;
      case 2:
         dst[written++] = (char)(0xe0u | (code >> 12));
         dst[written++] = (char)(0x80u | ((code >> 6) & 0x3fu));
         dst[written++] = (char)(0x80u | (code & 0x3fu));
         break;
      case 1:
         dst[written++] = (char)(0xc0u | (code >> 6));
         dst[written++] = (char)(0x80u | (code & 0x3fu));
         break;
      default:
         dst[written++] = (char)code;
         break;
      }
   }

   dst[written] = '\0';
   return written;
}

/* 两个宽字符名逐字符比较（大小写敏感，导出名与命中组名都不折叠大小写）。NULL 与任何
 * 名字都不相等。 */
static inline bool
d3d12_rtso_wide_equal(const wchar_t *a, const wchar_t *b)
{
   return a != NULL && b != NULL && wcscmp(a, b) == 0;
}

/* 位置与阶段的名字，拒绝原因里写字符串比写枚举值容易读。 */
static inline const char *
d3d12_rtso_name_kind_text(enum d3d12_rtso_name_kind kind)
{
   const char *text = "unknown";

   switch (kind) {
   case D3D12_RTSO_NAME_INTERSECTION:
      text = "intersection";
      break;
   case D3D12_RTSO_NAME_CLOSEST_HIT:
      text = "closesthit";
      break;
   case D3D12_RTSO_NAME_ANY_HIT:
      text = "anyhit";
      break;
   case D3D12_RTSO_NAME_UNKNOWN:
      break;
   }
   return text;
}

/* 一个位置对应的着色器阶段：任意命中位置必须是任意命中阶段，其余两个同理。 */
static inline enum d3d12_rtso_stage
d3d12_rtso_stage_of_name_kind(enum d3d12_rtso_name_kind kind)
{
   enum d3d12_rtso_stage stage = D3D12_RTSO_STAGE_UNKNOWN;

   switch (kind) {
   case D3D12_RTSO_NAME_ANY_HIT:
      stage = D3D12_RTSO_STAGE_ANY_HIT;
      break;
   case D3D12_RTSO_NAME_CLOSEST_HIT:
      stage = D3D12_RTSO_STAGE_CLOSEST_HIT;
      break;
   case D3D12_RTSO_NAME_INTERSECTION:
      stage = D3D12_RTSO_STAGE_INTERSECTION;
      break;
   case D3D12_RTSO_NAME_UNKNOWN:
      break;
   }
   return stage;
}

static inline const char *
d3d12_rtso_stage_text(enum d3d12_rtso_stage stage)
{
   const char *text = "unknown";

   switch (stage) {
   case D3D12_RTSO_STAGE_RAYGEN:
      text = "raygen";
      break;
   case D3D12_RTSO_STAGE_MISS:
      text = "miss";
      break;
   case D3D12_RTSO_STAGE_CALLABLE:
      text = "callable";
      break;
   case D3D12_RTSO_STAGE_ANY_HIT:
      text = "anyhit";
      break;
   case D3D12_RTSO_STAGE_CLOSEST_HIT:
      text = "closesthit";
      break;
   case D3D12_RTSO_STAGE_INTERSECTION:
      text = "intersection";
      break;
   case D3D12_RTSO_STAGE_UNKNOWN:
      break;
   }
   return text;
}

/* 把"局部根签名子对象 N"或"没有局部根签名"写进 buf，供拒绝原因用。 */
static inline const char *
d3d12_rtso_local_root_signature_text(const struct d3d12_rtso_desc *desc,
                                     unsigned index, char *buf, unsigned cap)
{
   if (index == D3D12_RTSO_NONE)
      snprintf(buf, cap, "no local root signature");
   else
      snprintf(buf, cap, "local root signature subobject %u",
               desc->local_root_signatures[index].subobject_index);
   return buf;
}

/* 名字拆分：按第一个 "::" 拆出组名与角色名（组名是原串的前缀，不复制），角色名只认
 * intersection、closesthit、anyhit 三种，大小写不符按未知
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:266-277, 330-355]。
 * 与参考的差别：参考先按第一个 ':' 切、再把后半整串与 "::xxx" 比，等价于按第一个
 * "::" 切；这里照它的做法，好让组名里带 ':' 的写法两边结果相同。没有 "::" 时整串
 * 是组名，角色名未知（不带后缀的命中组名查栈大小时回 0xffffffff）。组名为空（"::"
 * 打头）时角色名也算未知。 */
static inline void
d3d12_rtso_split_name(const wchar_t *name, struct d3d12_rtso_split *out)
{
   unsigned length = 0;
   unsigned split = 0;
   bool found = false;
   const wchar_t *role;

   memset(out, 0, sizeof(*out));
   out->kind = D3D12_RTSO_NAME_UNKNOWN;
   if (name == NULL)
      return;
   out->group = name;

   while (name[length] != L'\0') {
      if (name[length] == L':' && name[length + 1] == L':') {
         split = length;
         found = true;
         break;
      }
      length++;
   }
   out->group_length = length;
   if (!found)
      return;

   /* 组名为空（"::" 打头）时不算命中组名字：角色名未知。 */
   if (split == 0)
      return;

   role = name + split + 2;
   if (wcscmp(role, L"intersection") == 0)
      out->kind = D3D12_RTSO_NAME_INTERSECTION;
   else if (wcscmp(role, L"closesthit") == 0)
      out->kind = D3D12_RTSO_NAME_CLOSEST_HIT;
   else if (wcscmp(role, L"anyhit") == 0)
      out->kind = D3D12_RTSO_NAME_ANY_HIT;
}

/* 库内名：导出时改名的话是 ExportToRename（修饰或未修饰皆可），否则就是 Name
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3489-3502]。翻译库从码流里按修饰名
 * 取导出，调用方拿到库内名之后要按码流的入口表换成修饰名
 * [参考: ext-src/dxil-spirv/dxil_spv_c.h:953-959]。 */
static inline const wchar_t *
d3d12_rtso_library_name(const D3D12DDI_EXPORT_DESC_0054 *export)
{
   if (export == NULL)
      return NULL;
   return export->ExportToRename != NULL ? export->ExportToRename : export->Name;
}

/* 按未修饰名在导出表里找（大小写敏感）。命中组的导入名与 GetShaderStackSize 的组名
 * 都按未修饰名比。找不到回 D3D12_RTSO_NONE。 */
static inline unsigned
d3d12_rtso_find_export(const struct d3d12_rtso_desc *desc, const wchar_t *name)
{
   unsigned i;

   if (name == NULL)
      return D3D12_RTSO_NONE;
   for (i = 0; i < desc->export_count; i++) {
      if (d3d12_rtso_wide_equal(desc->exports[i].name, name))
         return i;
   }
   return D3D12_RTSO_NONE;
}

/* 按库导出项的名字在导出表里找：没有改名时 Name 可能是修饰名或未修饰名（重载时用
 * 修饰名区分），两个名字都对一遍 [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:3489-3502]。 */
static inline unsigned
d3d12_rtso_find_export_by_export_name(const struct d3d12_rtso_desc *desc,
                                      const wchar_t *name)
{
   unsigned i;

   if (name == NULL)
      return D3D12_RTSO_NONE;
   for (i = 0; i < desc->export_count; i++) {
      if (d3d12_rtso_wide_equal(desc->exports[i].name, name))
         return i;
   }
   for (i = 0; i < desc->export_count; i++) {
      if (d3d12_rtso_wide_equal(desc->exports[i].mangled, name))
         return i;
   }
   return D3D12_RTSO_NONE;
}

/* 按子对象指针在根签名表里找下标，找不到回 D3D12_RTSO_NONE。 */
static inline unsigned
d3d12_rtso_find_root_signature(const struct d3d12_rtso_root_signature *table,
                               unsigned count,
                               const D3D12DDI_STATE_SUBOBJECT_0054 *subobject)
{
   unsigned i;

   for (i = 0; i < count; i++) {
      if (table[i].subobject == subobject)
         return i;
   }
   return D3D12_RTSO_NONE;
}

/* 根签名表的两个下标是不是同一个根签名：同一项，或两项引用同一个根签名对象（两个
 * 子对象的句柄相同，定义因此相同）。只有一个是 D3D12_RTSO_NONE 时不同，两个都是时
 * 相同。 */
static inline bool
d3d12_rtso_same_root_signature(const struct d3d12_rtso_root_signature *table,
                               unsigned a, unsigned b)
{
   if (a == b)
      return true;
   if (a == D3D12_RTSO_NONE || b == D3D12_RTSO_NONE)
      return false;
   return table[a].handle.pDrvPrivate == table[b].handle.pDrvPrivate;
}

/* 名字是不是某个命中组子对象的导出名：命中组的导出由 HIT_GROUP 子对象定义，不在任何
 * DXIL 库或已有集合的导出表里。 */
static inline bool
d3d12_rtso_is_hit_group_export(const struct d3d12_rtso_desc *desc,
                               const wchar_t *name)
{
   unsigned i;

   for (i = 0; i < desc->hit_group_count; i++) {
      if (d3d12_rtso_wide_equal(desc->hit_groups[i].desc->HitGroupExport, name))
         return true;
   }
   return false;
}

/* 在导出表末尾追加一个摘要里没有结点的导出（node 为 NULL，关联与来源都是
 * D3D12_RTSO_NONE，由调用方再填），回它的下标。表满时拒绝：原因写出名字、追加后的
 * 个数与上限，subobject 与 subobject_index 是引出这个导出的子对象（命中组或已有
 * 集合）；此时回 D3D12_RTSO_NONE。 */
static inline unsigned
d3d12_rtso_append_export(struct d3d12_rtso_desc *desc, const wchar_t *name,
                         const wchar_t *mangled,
                         const D3D12DDI_STATE_SUBOBJECT_0054 *subobject,
                         unsigned subobject_index,
                         struct d3d12_rtso_result *result)
{
   struct d3d12_rtso_export *entry;

   if (desc->export_count >= D3D12_RTSO_MAX_EXPORTS) {
      char text[96];

      d3d12_rtso_utf8_from_wide(name, text, sizeof(text));
      d3d12_rtso_reject(
         result, D3D12_RTSO_INVALIDARG, subobject, subobject_index,
         "export \"%s\" of subobject %u would be export %u of the state object; "
         "at most %u are accepted",
         text, subobject_index, desc->export_count + 1, D3D12_RTSO_MAX_EXPORTS);
      return D3D12_RTSO_NONE;
   }
   entry = &desc->exports[desc->export_count];
   memset(entry, 0, sizeof(*entry));
   entry->node = NULL;
   entry->name = name;
   entry->mangled = mangled;
   entry->global_root_signature = D3D12_RTSO_NONE;
   entry->local_root_signature = D3D12_RTSO_NONE;
   entry->library = D3D12_RTSO_NONE;
   entry->collection = D3D12_RTSO_NONE;
   entry->library_export = NULL;
   entry->stage = D3D12_RTSO_STAGE_UNKNOWN;
   return desc->export_count++;
}

/* 收一个导出结点关联的子对象。收下返回 1，拒绝返回 0 并写原因。
 *
 * 可关联的子对象只有四类：全局根签名、局部根签名、着色器配置、管线配置
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:1912-1934]（同一张表里的节点掩码与
 * 状态对象配置对整个状态对象生效，摘要里列出它们时不影响本驱动，取值已由解析一侧
 * 核对）。
 *
 * 冲突按子对象的定义判，不按出现次数判：同一个子对象可以被多处关联引用，只有不同的
 * 子对象定义落到同一个导出上才是冲突 [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:1827-1829, 1842-1844]。因此
 * - 根签名：同一个子对象，或引用同一个根签名对象的两个子对象，再出现时照收；两个
 *   不同的根签名对象按不合格拒绝（一处导出只能用一套根参数）；
 * - 两个配置：按取值与状态对象的那一份比（规范要求整个状态对象取值一致，「they
 *   must all match」[参考: ext-src/DirectX-Specs/d3d/Raytracing.md:1925-1927,
 *   3595-3598, 3620-3623]），值相同的子对象出现几次都照收，值不同时拒绝。 */
static inline unsigned
d3d12_rtso_subobject_index(const struct d3d12_rtso_desc *desc,
                           const D3D12DDI_STATE_SUBOBJECT_0054 *sub,
                           unsigned fallback)
{
   if (desc->subobjects_base != NULL && sub >= desc->subobjects_base &&
       (size_t)(sub - desc->subobjects_base) < desc->subobject_count)
      return (unsigned)(sub - desc->subobjects_base);
   return fallback;
}

static inline int
d3d12_rtso_assoc_export(struct d3d12_rtso_desc *desc, unsigned export_index,
                        bool *seen_shader_config, bool *seen_pipeline_config,
                        struct d3d12_rtso_result *result)
{
   struct d3d12_rtso_export *entry = &desc->exports[export_index];
   const D3D12DDI_FUNCTION_SUMMARY_NODE_0054 *node = entry->node;
   char name[96];
   unsigned j;

   d3d12_rtso_utf8_from_wide(entry->name, name, sizeof(name));

   for (j = 0; j < node->NumAssociatedSubobjects; j++) {
      const D3D12DDI_STATE_SUBOBJECT_0054 *sub = node->ppAssociatedSubobjects[j];
      unsigned index;

      if (sub == NULL)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
            "export \"%s\" is associated with a NULL subobject (association %u)",
            name, j);

      index = d3d12_rtso_find_root_signature(desc->global_root_signatures,
                                             desc->global_root_signature_count, sub);
      if (index != D3D12_RTSO_NONE) {
         const unsigned held = entry->global_root_signature;

         if (held != D3D12_RTSO_NONE &&
             !d3d12_rtso_same_root_signature(desc->global_root_signatures, held,
                                             index))
            return d3d12_rtso_reject(
               result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
               "export \"%s\" is associated with two global root signatures "
               "(subobject %u and %u) that reference different root signature "
               "objects (%p and %p)",
               name, desc->global_root_signatures[held].subobject_index,
               desc->global_root_signatures[index].subobject_index,
               desc->global_root_signatures[held].handle.pDrvPrivate,
               desc->global_root_signatures[index].handle.pDrvPrivate);
         if (held == D3D12_RTSO_NONE)
            entry->global_root_signature = index;
         continue;
      }

      index = d3d12_rtso_find_root_signature(desc->local_root_signatures,
                                             desc->local_root_signature_count, sub);
      if (index != D3D12_RTSO_NONE) {
         const unsigned held = entry->local_root_signature;

         if (held != D3D12_RTSO_NONE &&
             !d3d12_rtso_same_root_signature(desc->local_root_signatures, held,
                                             index))
            return d3d12_rtso_reject(
               result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
               "export \"%s\" is associated with two local root signatures "
               "(subobject %u and %u) that reference different root signature "
               "objects (%p and %p)",
               name, desc->local_root_signatures[held].subobject_index,
               desc->local_root_signatures[index].subobject_index,
               desc->local_root_signatures[held].handle.pDrvPrivate,
               desc->local_root_signatures[index].handle.pDrvPrivate);
         if (held == D3D12_RTSO_NONE)
            entry->local_root_signature = index;
         continue;
      }

      switch (sub->Type) {
      case D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG: {
         const D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 *config =
            (const D3D12DDI_RAYTRACING_SHADER_CONFIG_0054 *)sub->pDesc;
         struct d3d12_rtso_shader_config *state = &desc->shader_config;

         if (state->subobject == NULL)
            return d3d12_rtso_reject(
               result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
               "export \"%s\" is associated with a shader config subobject "
               "(max payload %u, max attribute %u), while the state object has "
               "no shader config subobject",
               name, config->MaxPayloadSizeInBytes,
               config->MaxAttributeSizeInBytes);
         if (!*seen_shader_config) {
            state->subobject = sub;
            state->subobject_index =
               d3d12_rtso_subobject_index(desc, sub, state->subobject_index);
            state->payload_size = config->MaxPayloadSizeInBytes;
            state->attribute_size = config->MaxAttributeSizeInBytes;
            *seen_shader_config = true;
         } else if (sub != state->subobject &&
                    (config->MaxPayloadSizeInBytes != state->payload_size ||
                     config->MaxAttributeSizeInBytes != state->attribute_size))
            return d3d12_rtso_reject(
               result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
               "export \"%s\" uses a shader config subobject (max payload %u, "
               "max attribute %u) but the state object's shader config is "
               "subobject %u (max payload %u, max attribute %u); the shader "
               "configs of a state object have to match",
               name, config->MaxPayloadSizeInBytes,
               config->MaxAttributeSizeInBytes, state->subobject_index,
               state->payload_size, state->attribute_size);
         entry->has_shader_config = true;
         break;
      }

      case D3D12DDI_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG: {
         const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0054 *config =
            (const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0054 *)sub->pDesc;
         struct d3d12_rtso_pipeline_config *state = &desc->pipeline_config;
         /* 按 _0075 读时另比 Flags（两个跳过图元的标志改了管线的遍历行为，与递归
          * 深度一样要整个状态对象一致）；按 _0054 读时不碰结构之后的 4 字节，flags
          * 为 0 也不比。 */
         const unsigned flags =
            state->has_flags
               ? (unsigned)((const D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075 *)
                               sub->pDesc)
                    ->Flags
               : 0u;

         if (state->subobject == NULL)
            return d3d12_rtso_reject(
               result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
               "export \"%s\" is associated with a pipeline config subobject "
               "(MaxTraceRecursionDepth %u), while the state object has no "
               "pipeline config subobject",
               name, config->MaxTraceRecursionDepth);
         if (!*seen_pipeline_config) {
            state->subobject = sub;
            state->subobject_index =
               d3d12_rtso_subobject_index(desc, sub, state->subobject_index);
            state->max_trace_recursion_depth = config->MaxTraceRecursionDepth;
            state->flags = flags;
            *seen_pipeline_config = true;
         } else {
            if (sub != state->subobject &&
                config->MaxTraceRecursionDepth !=
                   state->max_trace_recursion_depth)
               return d3d12_rtso_reject(
                  result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
                  "export \"%s\" uses a pipeline config subobject "
                  "(MaxTraceRecursionDepth %u) but the state object's pipeline "
                  "config is subobject %u (MaxTraceRecursionDepth %u); the "
                  "pipeline configs of a state object have to match",
                  name, config->MaxTraceRecursionDepth,
                  state->subobject_index, state->max_trace_recursion_depth);
            if (state->has_flags && sub != state->subobject &&
                flags != state->flags)
               return d3d12_rtso_reject(
                  result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
                  "export \"%s\" uses a pipeline config subobject with Flags "
                  "0x%x but the state object's pipeline config is subobject %u "
                  "with Flags 0x%x; the pipeline configs of a state object "
                  "have to match",
                  name, flags, state->subobject_index, state->flags);
         }
         entry->has_pipeline_config = true;
         break;
      }

      case D3D12DDI_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG:
      case D3D12DDI_STATE_SUBOBJECT_TYPE_NODE_MASK:
         /* 这两类对整个状态对象生效（Match scope 是 Full state object
          * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:1930-1934]），摘要里列出它们
          * 不影响单个导出；整体取值已由 d3d12_rtso_parse 核对。 */
         break;

      default:
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
            "export \"%s\" is associated with a subobject of type 0x%x, which "
            "cannot be associated with an export",
            name, (unsigned)sub->Type);
      }
   }

   return 1;
}

/* 把整理结果接上函数摘要与子对象表：建导出表、把导出对到它来自的 DXIL 库或已有集合、
 * 核对命中组与它的着色器。收下返回 1，拒绝返回 0 并写原因。
 *
 * 摘要是运行时生成的（每个着色器导出一条结点），本函数只读它，不按子对象到导出的
 * 关联规则自行求解。没有摘要子对象时导出表只有各命中组追加的那几项，命中组的三个
 * 位置留 D3D12_RTSO_NONE（光追管线里按导入名找不到拒绝）。 */
static inline int
d3d12_rtso_export_assoc(struct d3d12_rtso_desc *desc,
                        struct d3d12_rtso_result *result)
{
   const D3D12DDI_FUNCTION_SUMMARY_0054 *summary = desc->summary;
   unsigned all_exports_library = D3D12_RTSO_NONE;
   unsigned all_exports_collection = D3D12_RTSO_NONE;
   unsigned i, j;

   memset(result, 0, sizeof(*result));
   result->code = D3D12_RTSO_OK;
   result->subobject_index = D3D12_RTSO_NO_SUBOBJECT;

   desc->export_count = 0;
   for (i = 0; i < desc->hit_group_count; i++) {
      desc->hit_groups[i].export_index = D3D12_RTSO_NONE;
      desc->hit_groups[i].any_hit = D3D12_RTSO_NONE;
      desc->hit_groups[i].closest_hit = D3D12_RTSO_NONE;
      desc->hit_groups[i].intersection = D3D12_RTSO_NONE;
   }

   if (summary != NULL && summary->NumExportedFunctions != 0) {
      if (summary->NumExportedFunctions > D3D12_RTSO_MAX_EXPORTS)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
            "the function summary lists %u exports; at most %u are accepted",
            summary->NumExportedFunctions, D3D12_RTSO_MAX_EXPORTS);
      if (summary->pSummaries == NULL)
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
            "the function summary lists %u exports with a NULL pSummaries",
            summary->NumExportedFunctions);

      for (i = 0; i < summary->NumExportedFunctions; i++) {
         const D3D12DDI_FUNCTION_SUMMARY_NODE_0054 *node =
            &summary->pSummaries[i];
         struct d3d12_rtso_export *entry = &desc->exports[i];
         char name[96];

         if (node->ExportNameUnmangled == NULL)
            return d3d12_rtso_reject(
               result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
               "export %u of the function summary has a NULL "
               "ExportNameUnmangled", i);
         d3d12_rtso_utf8_from_wide(node->ExportNameUnmangled, name,
                                   sizeof(name));
         if (node->NumAssociatedSubobjects != 0 &&
             node->ppAssociatedSubobjects == NULL)
            return d3d12_rtso_reject(
               result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
               "export \"%s\" has NumAssociatedSubobjects %u with a NULL "
               "ppAssociatedSubobjects",
               name, node->NumAssociatedSubobjects);
         /* 未解析的导出只能在集合里：集合带
          * ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS 时留到引用它的光追管线
          * 再编译；光追管线必须全部解析完才能建。
          * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:1673-1694, 9485-9494] */
         if (node->Flags != D3D12DDI_EXPORT_SUMMARY_FLAG_NONE &&
             desc->type != D3D12DDI_STATE_OBJECT_TYPE_COLLECTION)
            return d3d12_rtso_reject(
               result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
               "export \"%s\" has unresolved flags 0x%x; a raytracing pipeline "
               "state object has to be fully resolved, so unresolved exports "
               "are only allowed in a collection",
               name, (unsigned)node->Flags);

         entry->node = node;
         entry->name = node->ExportNameUnmangled;
         entry->mangled = node->ExportNameMangled;
         entry->global_root_signature = D3D12_RTSO_NONE;
         entry->local_root_signature = D3D12_RTSO_NONE;
         entry->library = D3D12_RTSO_NONE;
         entry->collection = D3D12_RTSO_NONE;
         entry->library_export = NULL;
         entry->stage = D3D12_RTSO_STAGE_UNKNOWN;
         entry->has_shader_config = false;
         entry->has_pipeline_config = false;
      }
      desc->export_count = summary->NumExportedFunctions;

      {
         bool seen_shader_config = false;
         bool seen_pipeline_config = false;

         for (i = 0; i < desc->export_count; i++) {
            if (!d3d12_rtso_assoc_export(desc, i, &seen_shader_config,
                                         &seen_pipeline_config, result))
               return 0;
         }
      }
   }

   /* 库导出到导出表：逐项核对库交出的导出名在摘要里有结点，再挂上它来自哪一项。
    * NumExports 为 0 表示库里全部函数都被交出，没有可逐项核对的表，记下给它回填。
    * 没有摘要的结点（运行时没发摘要子对象，或摘要为空）时整段跳过：关联由运行时
    * 解析，驱动没有可以对照的表。 */
   if (desc->export_count != 0) {
      for (i = 0; i < desc->library_count; i++) {
         const struct d3d12_rtso_library *library = &desc->libraries[i];

         if (library->export_count == 0 || library->exports == NULL) {
            if (all_exports_library == D3D12_RTSO_NONE)
               all_exports_library = i;
            continue;
         }
         for (j = 0; j < library->export_count; j++) {
            const D3D12DDI_EXPORT_DESC_0054 *export = &library->exports[j];
            char name[96];
            unsigned found;

            d3d12_rtso_utf8_from_wide(export->Name, name, sizeof(name));
            if (export->Name == NULL)
               return d3d12_rtso_reject(
                  result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
                  "export %u of DXIL library subobject %u has a NULL Name", j,
                  library->subobject_index);
            found = d3d12_rtso_find_export_by_export_name(desc, export->Name);
            if (found == D3D12_RTSO_NONE)
               return d3d12_rtso_reject(
                  result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
                  "export \"%s\" of DXIL library subobject %u is not in the "
                  "function summary",
                  name, library->subobject_index);
            if (desc->exports[found].library != D3D12_RTSO_NONE)
               return d3d12_rtso_reject(
                  result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
                  "export \"%s\" is surfaced by DXIL library subobject %u and "
                  "again by DXIL library subobject %u; the names of a state "
                  "object have to be unique",
                  name,
                  desc->libraries[desc->exports[found].library].subobject_index,
                  library->subobject_index);
            if (desc->exports[found].collection != D3D12_RTSO_NONE)
               return d3d12_rtso_reject(
                  result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
                  "export \"%s\" is surfaced by existing collection subobject %u "
                  "and by DXIL library subobject %u; the names of a state object "
                  "have to be unique",
                  name,
                  desc->collections[desc->exports[found].collection].subobject_index,
                  library->subobject_index);
            desc->exports[found].library = i;
            desc->exports[found].library_export = export;
         }
      }
   }

   /* 剩下的导出：按已有集合的导出表找，全部导出都被交出的库或集合也认它；都不认时
    * 拒绝——光追管线的每个导出总得来自某份 DXIL 库、某个已有集合或某个命中组。 */
   for (i = 0; i < desc->export_count; i++) {
      struct d3d12_rtso_export *entry = &desc->exports[i];
      unsigned found = D3D12_RTSO_NONE;
      char name[96];

      if (entry->library != D3D12_RTSO_NONE ||
          entry->collection != D3D12_RTSO_NONE)
         continue;
      if (d3d12_rtso_is_hit_group_export(desc, entry->name))
         continue;
      for (j = 0; j < desc->collection_count; j++) {
         const struct d3d12_rtso_collection *collection = &desc->collections[j];
         unsigned k;

         if (collection->export_count == 0 || collection->exports == NULL) {
            if (all_exports_collection == D3D12_RTSO_NONE)
               all_exports_collection = j;
            continue;
         }
         for (k = 0; k < collection->export_count; k++) {
            if (d3d12_rtso_wide_equal(collection->exports[k].Name,
                                      entry->name) ||
                d3d12_rtso_wide_equal(collection->exports[k].Name,
                                      entry->mangled)) {
               found = j;
               break;
            }
         }
         if (found != D3D12_RTSO_NONE)
            break;
      }
      if (found != D3D12_RTSO_NONE) {
         entry->collection = found;
         continue;
      }
      if (all_exports_library != D3D12_RTSO_NONE) {
         entry->library = all_exports_library;
         continue;
      }
      if (all_exports_collection != D3D12_RTSO_NONE) {
         entry->collection = all_exports_collection;
         continue;
      }
      d3d12_rtso_utf8_from_wide(entry->name, name, sizeof(name));
      return d3d12_rtso_reject(
         result, D3D12_RTSO_INVALIDARG, NULL, D3D12_RTSO_NO_SUBOBJECT,
         "export \"%s\" is not in any DXIL library or existing collection of "
         "the state object",
         name);
   }

   /* 命中组：摘要只列着色器导出，命中组没有结点时在导出表末尾追加一项
    * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:9605-9607]；三个导入名按未修饰名
    * 在导出表里找，找不到时只有集合能留到后再解析。命中组与它三个着色器的局部根签名
    * 必须一致，一份着色器记录只有一套局部根参数
    * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:1886-1899]。判据取命中组自己的
    * 关联（摘要里有它的结点时）；没有时取组内第一个着色器的关联。命中组的未解析标志
    * 在描述的 SummaryFlags 里 [SDK: um/d3d12umddi.h]，与结点的 Flags 同一
    * 规则：只有集合能带 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:9632-9636]。 */
   for (i = 0; i < desc->hit_group_count; i++) {
      struct d3d12_rtso_hit_group *group = &desc->hit_groups[i];
      const D3D12DDI_HIT_GROUP_DESC_0054 *hit = group->desc;
      /* 三个位置按命中组描述里的次序：任意命中、最近命中、相交。 */
      static const enum d3d12_rtso_name_kind kinds[3] = {
         D3D12_RTSO_NAME_ANY_HIT,
         D3D12_RTSO_NAME_CLOSEST_HIT,
         D3D12_RTSO_NAME_INTERSECTION,
      };
      const wchar_t *imports[3];
      unsigned positions[3];
      unsigned reference = D3D12_RTSO_NONE;
      bool has_reference = false;
      unsigned k;

      imports[0] = hit->AnyHitShaderImport;
      imports[1] = hit->ClosestHitShaderImport;
      imports[2] = hit->IntersectionShaderImport;
      for (k = 0; k < 3; k++)
         positions[k] = D3D12_RTSO_NONE;

      if (hit->SummaryFlags != D3D12DDI_EXPORT_SUMMARY_FLAG_NONE &&
          desc->type != D3D12DDI_STATE_OBJECT_TYPE_COLLECTION) {
         char group_name[96];

         d3d12_rtso_utf8_from_wide(hit->HitGroupExport, group_name,
                                   sizeof(group_name));
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, group->subobject,
            group->subobject_index,
            "hit group \"%s\" (subobject %u) has SummaryFlags 0x%x; a raytracing "
            "pipeline state object has to be fully resolved, so unresolved hit "
            "groups are only allowed in a collection",
            group_name, group->subobject_index, (unsigned)hit->SummaryFlags);
      }

      group->export_index = d3d12_rtso_find_export(desc, hit->HitGroupExport);
      if (group->export_index == D3D12_RTSO_NONE) {
         group->export_index = d3d12_rtso_append_export(
            desc, hit->HitGroupExport, NULL, group->subobject,
            group->subobject_index, result);
         if (group->export_index == D3D12_RTSO_NONE)
            return 0;
      }
      /* 命中组自己有局部根签名时以它为准；没有时（含没有摘要结点）按规范仍要求组内
       * 着色器彼此一致：命中组没有某类关联时，组内全部着色器的这类关联必须相同。
       * 因此改用组内第一个着色器的关联做判据 [参考:
       * ext-src/DirectX-Specs/d3d/Raytracing.md:1886-1899]。 */
      reference = desc->exports[group->export_index].local_root_signature;
      has_reference = reference != D3D12_RTSO_NONE;

      for (k = 0; k < 3; k++) {
         const enum d3d12_rtso_name_kind kind = kinds[k];
         unsigned index;

         if (imports[k] == NULL)
            continue;
         index = d3d12_rtso_find_export(desc, imports[k]);
         if (index == D3D12_RTSO_NONE) {
            char group_name[96];
            char import_name[96];

            if (desc->type == D3D12DDI_STATE_OBJECT_TYPE_COLLECTION)
               continue;
            d3d12_rtso_utf8_from_wide(hit->HitGroupExport, group_name,
                                      sizeof(group_name));
            d3d12_rtso_utf8_from_wide(imports[k], import_name,
                                      sizeof(import_name));
            return d3d12_rtso_reject(
               result, D3D12_RTSO_INVALIDARG, group->subobject,
               group->subobject_index,
               "hit group \"%s\" imports \"%s\" as its %s shader, which is not "
               "in the function summary",
               group_name, import_name, d3d12_rtso_name_kind_text(kind));
         }
         positions[k] = index;
         if (desc->exports[index].local_root_signature == D3D12_RTSO_NONE)
            continue;
         if (!has_reference) {
            reference = desc->exports[index].local_root_signature;
            has_reference = true;
         } else if (!d3d12_rtso_same_root_signature(
                       desc->local_root_signatures,
                       desc->exports[index].local_root_signature, reference)) {
            char group_name[96];
            char import_name[96];
            char mine[64];
            char other[64];

            d3d12_rtso_utf8_from_wide(hit->HitGroupExport, group_name,
                                      sizeof(group_name));
            d3d12_rtso_utf8_from_wide(imports[k], import_name,
                                      sizeof(import_name));
            d3d12_rtso_local_root_signature_text(
               desc, desc->exports[index].local_root_signature, mine,
               sizeof(mine));
            d3d12_rtso_local_root_signature_text(desc, reference, other,
                                                 sizeof(other));
            return d3d12_rtso_reject(
               result, D3D12_RTSO_INVALIDARG, group->subobject,
               group->subobject_index,
               "hit group \"%s\" and its %s shader \"%s\" disagree on the local "
               "root signature (%s against %s); a hit group and its shaders "
               "have to agree",
               group_name, d3d12_rtso_name_kind_text(kind), import_name, mine,
               other);
         }
      }

      group->any_hit = positions[0];
      group->closest_hit = positions[1];
      group->intersection = positions[2];
   }

   return 1;
}

/* 核对命中组各位置上的着色器阶段：任意命中位置上的导出必须是任意命中阶段，closesthit
 * 与 intersection 同理。阶段由调用方经翻译库查询后填进 desc->exports[].stage；没填
 * （UNKNOWN）或填了别的阶段都按不合格拒绝，原因写出命中组、着色器与两个阶段的取值。 */
static inline int
d3d12_rtso_check_export_stages(const struct d3d12_rtso_desc *desc,
                               struct d3d12_rtso_result *result)
{
   unsigned i, k;

   memset(result, 0, sizeof(*result));
   result->code = D3D12_RTSO_OK;
   result->subobject_index = D3D12_RTSO_NO_SUBOBJECT;

   for (i = 0; i < desc->hit_group_count; i++) {
      const struct d3d12_rtso_hit_group *group = &desc->hit_groups[i];
      static const enum d3d12_rtso_name_kind kinds[3] = {
         D3D12_RTSO_NAME_ANY_HIT,
         D3D12_RTSO_NAME_CLOSEST_HIT,
         D3D12_RTSO_NAME_INTERSECTION,
      };
      const unsigned indices[3] = { group->any_hit, group->closest_hit,
                                    group->intersection };

      for (k = 0; k < 3; k++) {
         const enum d3d12_rtso_name_kind kind = kinds[k];
         const struct d3d12_rtso_export *entry;
         char group_name[96];
         char shader_name[96];

         if (indices[k] == D3D12_RTSO_NONE)
            continue;
         entry = &desc->exports[indices[k]];
         if (entry->stage == d3d12_rtso_stage_of_name_kind(kind))
            continue;
         d3d12_rtso_utf8_from_wide(entry->name, shader_name,
                                   sizeof(shader_name));
         d3d12_rtso_utf8_from_wide(group->desc->HitGroupExport, group_name,
                                   sizeof(group_name));
         return d3d12_rtso_reject(
            result, D3D12_RTSO_INVALIDARG, group->subobject,
            group->subobject_index,
            "hit group \"%s\" imports \"%s\" as its %s shader, but that "
            "export's stage is %s",
            group_name, shader_name, d3d12_rtso_name_kind_text(kind),
            d3d12_rtso_stage_text(entry->stage));
      }
   }

   return 1;
}

/* 缺省管线栈大小，按规范的公式 [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:2650-2708]：
 *
 *   RGSMax + max(CHSMax, MSMax, ISMax + AHSMax) * min(1, depth)
 *          + max(CHSMax, MSMax) * max(depth - 1, 0) + 2 * CSMax
 *
 * 六个参数是各阶段栈大小在全部导出里的最大值（光线生成 RGS、未命中 MS、可调用
 * CS、最近命中 CHS、任意命中 AHS、相交 IS；命中组的三个位置取命中组导出的那一份，
 * 单独的命中着色器没有组、不参与）；depth 是管线配置里的最大递归深度。取最大值由
 * 调用方做：本函数只管公式，单测按规范的算例逐个核对。深度为 0 时只有光线生成的
 * 栈大小计入，与规范「depth 为 0 的管线不递归」一致。 */
static inline uint64_t
d3d12_rtso_default_stack_size(uint64_t raygen_max, uint64_t miss_max,
                              uint64_t callable_max, uint64_t closest_hit_max,
                              uint64_t any_hit_max, uint64_t intersection_max,
                              unsigned max_trace_recursion_depth)
{
   const uint64_t depth = max_trace_recursion_depth;
   const uint64_t hit = closest_hit_max > miss_max ? closest_hit_max : miss_max;
   uint64_t first = intersection_max + any_hit_max;

   if (hit > first)
      first = hit;
   return raygen_max + first * (depth > 0 ? 1 : 0) +
          hit * (depth > 1 ? depth - 1 : 0) + 2 * callable_max;
}

#endif /* D3D12_RTSO_RULES_H */
