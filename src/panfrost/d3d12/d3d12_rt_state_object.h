/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 光线追踪状态对象（模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/）。
 *
 * 九个设备核心表项：pfnCalcPrivateStateObjectSize、pfnCreateStateObject、
 * pfnDestroyStateObject 与四个属性入口 pfnGetShaderIdentifier、
 * pfnGetShaderStackSize、pfnGetPipelineStackSize、pfnSetPipelineStackSize（表内下标
 * 105～113），参数结构是 0054 版 [SDK: um/d3d12umddi.h]；追加的两个
 * pfnCalcPrivateAddToStateObjectSize、pfnAddToStateObject（表内下标 115、116），参数
 * 结构是 0072 版 [SDK: um/d3d12umddi.h]。收取类型 3（光追管线）与类型 0
 * （集合）；类型 4（可执行状态对象）由规则头回 E_NOTIMPL 并写原因。四个属性入口按名字
 * 查导出表、回标识与组栈大小，并读写管线栈大小；它们的做法与拒绝的原因行见
 * d3d12_rt_state_object.c 的实现处。
 *
 * 建成的对象只有一个固定大小的头部，加上堆上的导出表：导出表的每一项是一个导出
 * 的名字、种类、32 字节标识与组栈大小，标识就是后端管线的组句柄（设计见
 * d3d12_rt_backend.h 的光追管线一节，PanVK 一侧的入口见 panvk_d3d12.h 的同名一节）。
 * 导出名与修饰名是指向运行时函数摘要（命中组是命中组子对象）里那两份宽字符串的指针，
 * 不复制：子对象与其中的码流在状态对象存续期间有效
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:9564-9570]。
 *
 * 集合：能立刻编译时建成一条 PanVK 管线库（后端描述的 is_library），导出表里存库内的
 * 组句柄作为标识；带 ALLOW_LOCAL_DEPENDENCIES_ON_EXTERNAL_DEFINITIONS 且摘要里有未
 * 解析的导出、命中组带未解析标志或导入的着色器不在集合里（或缺两个配置之一）时不编译，
 * 只留下整理好的子对象，由引用它的光追管线一并编译。另一个集合标志 ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS 是"允许"
 * 容器状态对象的其余部分依赖集合的导出，不是"要求"，因此仍然收下：依赖在集合内都解开
 * 的集合与不带这个标志时一样编译。只有当集合确实带着解不开的依赖（集合的导出表里没有
 * 定义的导出，或命中组导入的着色器不在集合里）时才拒绝：集合要自洽，而追加补不上这类
 * 定义（追加部分必须自洽，不能引用已有状态对象的内容），此时写原因回 E_INVALIDARG。
 *
 * 光追管线引用集合（EXISTING_COLLECTION）时：已编译的集合一律按
 * VkPipelineLibraryCreateInfoKHR 链接（后端描述的 libraries，管线自己没有阶段与组时也
 * 照旧链接），它们的导出不重新翻译，标识沿用集合对象里的那一份，因此集合与引用它的
 * 管线对同名导出回同一个标识；组栈大小不沿用集合里的那一份（PanVK 对库管线回答的组
 * 栈大小恒为 0），一律按组在最终管线里的组号重新量。延迟编译的集合把它自己的根签名、
 * 命中组与函数摘要里的关联并入本次翻译，导出由这条管线编译。引用两个以上集合时导出
 * 按名字在全部被引用集合的导出表里找（EXISTING_COLLECTION 的 NumExports 为 0 时规则
 * 头只记第一个集合，第二个集合的导出同样要找到）：命中哪个集合就用哪个集合的标识与
 * 它自己的根签名关联；同一个名字出现在两个集合里按同一个导出处理、只取一次，两份码流
 * 不同时写原因回 E_INVALIDARG。集合交出的导出（按 EXISTING_COLLECTION 的导出表，为空
 * 时全部）里管线的函数摘要没有列出的，都追加进管线的导出表：摘要不列命中组，集合的
 * 命中组只能从这里进来。管线自己没有着色器配置或管线配置时取集合的那一份（只由集合
 * 组成的管线），两边都有时取值必须相同，不同时写原因回 E_INVALIDARG。
 *
 * 可追加的光追管线（带 ALLOW_STATE_OBJECT_ADDITIONS，层级 1.1 才有）：建成
 * "库加自链接"两步——先建一条带全部阶段、组与链接的集合库的管线库 L，再建一条只链接
 * L、自己没有阶段与组的最终管线 F。派发与取组栈大小用 F，标识取 L 的组句柄（追加时
 * 链接的是 L，规范要求从库取出的句柄在链接它的管线里相同），对象的销毁次序是 F 先、
 * L 后。子对象建成之后不引用父对象的任何驱动对象：追加部分链接的是父对象的库，而
 * PanVK 把链接进来的库的阶段按引用计数共享、组句柄沿用，父对象先销毁不影响子对象
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:9659-9671；
 * ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:2520-2531、2604-2624]。
 * 不带这一位的光追管线照旧只建一条管线。
 *
 * 追加（pfnAddToStateObject）：追加部分当成一份独立的建立描述整理，它自己也要带
 * ALLOW_STATE_OBJECT_ADDITIONS；父对象必须是建成的光追管线（集合不能当父对象
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:3791-3801]）。子对象建自己的库 L_C
 * （追加部分自己的阶段与组，多链接一条父对象的库 L_P）与只链接 L_C 的最终管线 F_C；
 * 导出表是父对象的导出项（名字指针、阶段与标识照抄：父对象的 DDI 描述由运行时随子
 * 对象保住）加追加部分自己那份，组号换成它在 F_C 里的组号，栈大小按新组号对 F_C 重新
 * 量，当前管线栈大小取父对象此刻的值。两个配置要与父对象一致（追加部分没有时取父
 * 对象的那一份），带标识的导出不能与父对象的导出重名，静态采样器表是父对象那份在前、
 * 追加部分的局部块接在后面。建成之后子对象不持有父对象的任何驱动对象。
 *
 * 拒绝与建成时各写一份运行时交来的建立输入（子对象数组与函数摘要，格式见模块文档
 * reference.md），同一入口、同一结局、同一状态对象类型在进程里只写第一次关键行。
 *
 * 静态采样器（第 3 套）：光线追踪的着色器既要读全局根签名的静态采样器，也要读各
 * 局部根签名的静态采样器，而派发时第 3 套只有一套。状态对象因此建自己的一套，次序
 * 是全局根签名的采样器在前、各局部根签名子对象的块按子对象次序接在后面（块内按声
 * 明次序）；着色器取的绑定号是采样器在自己的根签名里的序号加上它那个块起点，起点
 * 在翻译每个导出时交进去（d3d12_shader_dxil_translate_export 的
 * local_sampler_base）。照参考实现的做法追加在全局之后 [参考:
 * ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c:1747-1793]。
 *
 * 建这套的三种拒绝：全局根签名不止一个而它们的静态采样器表按位置对不上（一套表表达
 * 不了两种序号，回 E_NOTIMPL）；两个局部根签名在同一个空间与寄存器上定义了不同的采
 * 样器（规范要求定义相同，回 E_INVALIDARG [参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:974-983]）；合并后的总数超过静态采样器
 * 上限 2032（回 E_INVALIDARG）。链接进来的已编译集合若自带局部静态采样器，按它的块
 * 起点与本对象合并表的块起点比一次：相同就按库链接（它的着色器已按同一套绑定号译
 * 过），不同就把它改为并入本次翻译、按本对象这套第 3 套重译（集合建库时那一套与本次
 * 合并的表对不上，重译是唯一能同时兼顾两种起点又不丢掉集合库的做法）。对象没有局部
 * 静态采样器时不建这一套，派发时用当前计算根签名的那一套：只有全局静态采样器时两处
 * 的绑定号与内容相同（都从 0 号起），建第二份只多一次 GPU 内存分配。
 *
 * 对象的生死次序：pfnCreateStateObject 失败时不留半个对象，已经建出的后端管线、
 * 第 3 套与堆内存在失败处随倒序收回（PanVK 的管线持有内部逻辑设备上的对象，销毁入
 * 口是不可逆的那一步）；pfnDestroyStateObject 按相反次序拆掉管线、第 3 套、集合保留
 * 的子对象表与导出表。私有内存由运行时分配与释放，驱动只在里面构造对象。
 *
 * 查询函数供命令列表与属性入口取用（导出表的查找、标识与组栈大小的取值、后端管线、
 * 第 3 套、是否已编译、缺省栈大小）。它们都不改对象，指针在对象销毁之前有效。
 *
 * 文档：D12-ADV-RT
 */

#ifndef D3D12_RT_STATE_OBJECT_H
#define D3D12_RT_STATE_OBJECT_H

#include "d3d12_device.h"
#include "d3d12_rtso_rules.h"

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 光追状态对象。不透明：前端只持有指针，字段经下面的查询函数取用。 */
struct d3d12_rt_state_object;

/* 导出表里的一项。
 *
 * name 与 mangled 是函数摘要给出的未修饰名与修饰名（后者给翻译库取导出
 * [参考: ext-src/dxil-spirv/dxil_spv_c.h:953-959]）；上层用未修饰名
 * （pfnGetShaderIdentifier、pfnGetShaderStackSize 的入参）。命中组不在函数摘要里，
 * name 是命中组子对象的 HitGroupExport，mangled 为 NULL。
 *
 * stage 是这个导出的六个光追阶段之一，命中组的导出不是 DXIL 函数，取
 * D3D12_RTSO_STAGE_UNKNOWN。has_group 为真表示这个导出有一个后端组可以取标识，
 * group 是这个组在本对象最终管线里的组号：自己的组在前（与建立时的组数组同下标），
 * 链接进来的集合库的组接在它们后面（集合里的组号加上本对象的组数与排在它前面的各库
 * 的组数）。identifier 是这个组的组句柄（D3D12 的着色器标识），带追加的光追管线取的
 * 是它那条库里的句柄。单独的命中着色器（不属于任何命中组）没有组，也就没有标识：
 * D3D12 的标识只给光线生成、命中组、未命中与可调用
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5155-5168]。
 *
 * stack_size 按 D3D12_RT_GROUP_SHADER 的取值索引：通用组量 general，命中组按位置
 * 分别量 closest hit、any hit 与 intersection；组里没有那个着色器时为 0。一个组里
 * 三个着色器的栈大小各不相同，因此分开存
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5182-5198]。所有导出的栈大小都在本
 * 对象最终管线上按 group 量出，链接进来的集合提供的导出也一样：PanVK 对库管线回答的
 * 组栈大小恒为 0，而追加之后整条管线的编译路径可能变。
 */
struct d3d12_rt_export {
   const wchar_t *name;
   const wchar_t *mangled;
   enum d3d12_rtso_stage stage;
   bool has_group;
   unsigned group;
   unsigned char identifier[D3D12_RT_IDENTIFIER_BYTES];
   uint64_t stack_size[D3D12_RT_GROUP_SHADER_INTERSECTION + 1];
};

/* 对象的摘要。default_stack_size 是当前的管线栈大小：建成时等于按规范公式算出的
 * 缺省值（与建成行里的那个数相同），pfnSetPipelineStackSize 之后是新设的值，派发用
 * 的就是它。集合没有管线栈大小，这里为 0。 */
struct d3d12_rt_state_object_info {
   D3D12DDI_STATE_OBJECT_TYPE type;
   unsigned export_count;
   uint64_t default_stack_size;
};

/* 私有内存的字节数：只有固定头部。导出表与集合保留的子对象表在堆上，因此参数不影响
 * 大小。 */
SIZE_T
d3d12_rt_state_object_private_size(void);

/* pfnCalcPrivateStateObjectSize 的实现。判断与 pfnCreateStateObject 相同（整理
 * 子对象、求关联、并入被引用集合的子对象、核对两个配置与根签名句柄）：接受时返回私有
 * 内存的字节数，拒绝时写一行原因并返回 0——返回值装不下错误码，运行时不分配私有内存，
 * 随后的 pfnCreateStateObject 用同一份判断拒绝并回同一个错误码。 */
SIZE_T APIENTRY
d3d12_rt_state_object_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *pArgs);

/* pfnCreateStateObject 的实现。次序：整理子对象（d3d12_rtso_rules.h 的
 * d3d12_rtso_parse）→ 核对并收集已有的集合子对象、并入它们的根签名与函数摘要里的
 * 关联 → 按函数摘要求每个导出的关联（d3d12_rtso_export_assoc）→ 逐导出译成 SPIR-V
 * （d3d12_shader_dxil_translate_export；来自链接进来的集合库的导出跳过，延迟编译的
 * 集合的导出在这一步编译）→ 核对命中组各位置上的着色器阶段 → 建组 → 经设备后端表的
 * rt_pipeline_create 建一条光追管线或一条管线库（带 ALLOW_STATE_OBJECT_ADDITIONS 的光
 * 追管线建库与只链接它的最终管线两条）→ 取组句柄存为标识 → 链接进来的集合的导出抄集
 * 合里的标识 → 按组在最终管线里的组号取各组栈大小 → 按规范算缺省管线栈大小。
 *
 * 返回码：子对象不合规、根签名句柄为空、命中组导入的着色器不在导出表里、集合句柄
 * 无效、集合的配置与管线的不一致、没有任何组、并进来的命中组与它的着色器对不上回
 * E_INVALIDARG；可执行状态对象、层级 1.0 下的 ALLOW_STATE_OBJECT_ADDITIONS、带
 * ALLOW_EXTERNAL_DEPENDENCIES_ON_LOCAL_DEFINITIONS 的集合里找不到定义的导出或命中组
 * 导入名、没有库来源的导出回 E_NOTIMPL；分配失败与后端的分配失败回 E_OUTOFMEMORY；
 * 翻译失败与其余后端失败回 E_FAIL。每一类拒绝都写一行原因（状态对象、子对象序号与类型、导出名、字段与取值），
 * 同一原因只写第一次。 */
HRESULT APIENTRY
d3d12_rt_state_object_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *pArgs,
   D3D12DDI_HSTATEOBJECT_0054 hStateObject,
   D3D12DDI_HRTSTATEOBJECT_0054 hRTStateObject);

/* pfnCalcPrivateAddToStateObjectSize 的实现。判断与 pfnAddToStateObject 相同（参数与
 * 父对象、追加部分的类型、把追加部分当成一份建立描述整理、两个配置与父对象比、第 3
 * 套接在父对象表之后）：接受时返回私有内存的字节数，拒绝时写一行原因并返回 0。
 *
 * 只有一处例外：带标识的导出与父对象重名要在逐导出翻译之后才看得见（标识按阶段与
 * 命中组定，链接进来的集合要查它自己的导出表），而运行时的次序是先要大小、再调建立，
 * 在 CalcPrivate 阶段为这一类回 0 不现实；因此那一类只有 pfnAddToStateObject 拒绝，
 * 本入口仍然回私有内存的字节数，随后的建立调用拒绝、运行时不建对象。 */
SIZE_T APIENTRY
d3d12_rt_state_object_calc_private_add_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 *pArgs);

/* pfnAddToStateObject 的实现。次序：参数、父对象（建成、类型 3、带 0x4）、追加部分的
 * 类型（3）、把追加部分整理成一份建立描述（d3d12_rtso_parse 与 rtso_check，含它自己
 * 也必须带 0x4）→ 两个配置与父对象比（求不出时取父对象的）→ 逐导出翻译与建组 → 带
 * 标识的导出与父对象的导出重名时拒绝 → 建库 L_C 与只链接它的最终管线 F_C → 从 L_C 取
 * 自己的组句柄，父对象的导出照抄父对象的标识 → 按组号对 F_C 取组栈大小（父对象的导出
 * 也重新量）→ 第 3 套（父对象的表在前）→ 当前管线栈大小取父对象的值。
 *
 * 返回码：父对象不合格、追加部分的类型不是 3、不带 0x4、两个配置与父对象不同、带标识
 * 的导出重名、子对象不合规回 E_INVALIDARG；分配失败回 E_OUTOFMEMORY；只剩第 3 套的
 * 全局静态采样器与父对象按位置对不上一类回 E_NOTIMPL；翻译与后端失败回 E_FAIL。每一类
 * 拒绝都写一行原因（父对象句柄、子对象序号与类型、导出名、字段与取值），同一原因只写
 * 第一次。失败时已建的 F_C 与 L_C 按倒序销毁，父对象不受影响。 */
HRESULT APIENTRY
d3d12_rt_state_object_add(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 *pArgs,
   D3D12DDI_HSTATEOBJECT_0054 hStateObject,
   D3D12DDI_HRTSTATEOBJECT_0054 hRTStateObject);

/* pfnDestroyStateObject 的实现：先按相反次序把后端管线交回 rt_pipeline_destroy（带
 * 追加的光追管线是最终管线在前、库在后），再释放集合保留的子对象表、第 3 套的描述表与
 * 堆上的导出表，最后清建成标记。对象没有建成标记（建立没有成功）时写一行原因，什么也
 * 不释放。对象在运行时的私有内存里，驱动不释放它本身。 */
void APIENTRY
d3d12_rt_state_object_destroy(D3D12DDI_HDEVICE hDevice,
                              D3D12DDI_HSTATEOBJECT_0054 hStateObject);

/* 取对象的摘要。so 为空或没有建成标记时返回假，不写 out。 */
bool
d3d12_rt_state_object_get_info(const struct d3d12_rt_state_object *so,
                               struct d3d12_rt_state_object_info *out);

/* 取后端管线的不透明句柄（后端表的 rt_pipeline_create 交回的那一个；集合的是它的
 * 管线库；带 ALLOW_STATE_OBJECT_ADDITIONS 的光追管线是那条只链接库的最终管线）。so
 * 为空、没有建成标记或集合还没有编译时返回空。绑定、派发与别的管线把它当库链接时经
 * 后端表使用它，前端不解引用。 */
void *
d3d12_rt_state_object_pipeline(const struct d3d12_rt_state_object *so);

/* 取带 ALLOW_STATE_OBJECT_ADDITIONS 的光追管线那条库的不透明句柄，供追加
 * （AddToStateObject）当库链接；其他对象（不带这一位的光追管线、集合）与没建成的对象
 * 返回空。与 d3d12_rt_state_object_pipeline 同一条访问口径。 */
void *
d3d12_rt_state_object_library(const struct d3d12_rt_state_object *so);

/* 取状态对象自己的第 3 套（静态采样器集合）的不透明指针，含义与
 * d3d12_root_signature_static_sampler_set 的交出物相同：集合是 VkDescriptorSet，
 * 前端不解引用。光线追踪派发把它交给 d3d12_root_apply_raytracing；对象没有局部静
 * 态采样器（没有建这一套）、或不是建成的对象时返回空，派发按空处理，用当前计算根
 * 签名的那一套。集合里的绑定号：全局根签名的第 i 个静态采样器在 i 号，各局部根签
 * 名的第 j 个在它的块起点加 j（块起点在翻译时已交给翻译库，见上面的静态采样器一
 * 节）。对象销毁后指针失效。 */
void *
d3d12_rt_state_object_static_sampler_set(const struct d3d12_rt_state_object *so);

/* 集合是否已编译成管线库。延迟编译的集合、光追管线与没有建成标记的对象都回假。 */
bool
d3d12_rt_state_object_is_compiled(const struct d3d12_rt_state_object *so);

/* 取导出表里下标为 index 的一项；下标越界、so 为空或没有建成标记时返回空。 */
const struct d3d12_rt_export *
d3d12_rt_state_object_export(const struct d3d12_rt_state_object *so,
                             unsigned index);

/* 按未修饰名在导出表里找（大小写敏感，与命中组的导入名同一口径）。找不到时返回
 * 导出表的项数。 */
unsigned
d3d12_rt_state_object_find_export(const struct d3d12_rt_state_object *so,
                                  const wchar_t *name);

/* pfnGetShaderIdentifier 的实现：按未修饰名（导出改过名时是改名后的名字）或修饰名找
 * 导出，回它那 32 字节的标识地址——标识在对象的私有内存里，寿命同对象。只有光线生成、
 * 命中组、未命中与可调用四种导出有标识（它们各有后端组；集合能编译时用的是库内的组
 * 句柄）；单独的命中着色器、还没编译的集合与名字里带 "::" 的形式回空。名字不在导出表
 * 里、名字为空、对象没建成也回空，并写一行原因。 */
void * APIENTRY
d3d12_rt_state_object_get_shader_identifier(
   D3D12DDI_HSTATEOBJECT_0054 hStateObject, LPCWSTR pExportName);

/* pfnGetShaderStackSize 的实现：通用组（光线生成、未命中、可调用）按导出名问它自己的
 * 栈大小；命中组按 "组名::closesthit"、"::anyhit"、"::intersection" 三种后缀问组里那
 * 个位置的栈大小（大小写敏感）。名字不在导出表里、名字为空、对象没建成、命中组不带后
 * 缀、后缀不是组里有的那个位置时回 0xffffffff；取到 0 字节是合法回答。 */
UINT APIENTRY
d3d12_rt_state_object_get_shader_stack_size(
   D3D12DDI_HSTATEOBJECT_0054 hStateObject, LPCWSTR pExportName);

/* pfnGetPipelineStackSize 的实现：光追管线回当前的管线栈大小（建成时是缺省值，设定之
 * 后是新值）；集合与其他非可执行状态对象没有管线栈大小，回 0。对象没建成时回 0 并写
 * 一行原因。 */
UINT APIENTRY
d3d12_rt_state_object_get_pipeline_stack_size(
   D3D12DDI_HSTATEOBJECT_0054 hStateObject);

/* pfnSetPipelineStackSize 的实现：改对象里的当前管线栈大小，下一次派发用它。取值原样
 * 收下、不做判断（规范规定运行时丢弃大于等于 0xffffffff 的设定值）。集合与其他非可
 * 执行状态对象写一行原因后忽略，对象没建成同样只写原因。 */
void APIENTRY
d3d12_rt_state_object_set_pipeline_stack_size(
   D3D12DDI_HSTATEOBJECT_0054 hStateObject, UINT stack_size_in_bytes);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_RT_STATE_OBJECT_H */
