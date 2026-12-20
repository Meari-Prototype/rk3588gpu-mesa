/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 根签名的对外接口（模块文档 rk3588gpu-win/docs/d3d12/binding/root-signature/）。
 *
 * 三个设备核心表项与按区填表函数在这里声明：pfnCalcPrivateRootSignatureSize 报告
 * 私有内存的大小，pfnCreateRootSignature 把根签名对象就地构造在运行时给的私有
 * 内存里，pfnDestroyRootSignature 先交回根签名自建的静态采样器集合与内嵌 GPU
 * 内存，再减存活计数——对象本身在运行时的私有内存里，驱动不释放它。
 *
 * 根签名对象记的是布局，不是硬件状态：每个根参数换算成推常量里的位置。推常量
 * 分成三段，段内按声明次序。根描述符（CBV、SRV、UAV）在块首，每个占 2 个双字，
 * 放 64 位 GPU 地址；根常量紧随其后，占 Num32BitValues 个双字；描述符表在最后，
 * 每张表占 1 个双字，放堆内偏移。三段合计不得超过 64 双字（256 字节，与 PanVK
 * 的推常量上限相同）。换算表见模块文档 design.md 的"布局"。
 *
 * 根签名带静态采样器时，建立还包含第 3 套外部描述符集合（套号见
 * d3d12_bind_layout.h 的 D3D12_BIND_SET_STATIC_SAMPLERS）：一块 N × 32 字节的
 * 内嵌 GPU 内存（照描述符堆的内嵌写法，存储放在私有内存末段），逐个经
 * d3d12_static_sampler_encode（d3d12_sampler.h）编码写入，再经后端
 * heap_set_create 建集合。集合与内存的句柄记在对象头部；销毁按建立的相反次序
 * 交回；没有静态采样器时三样都不建。
 *
 * 局部根签名（D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE）同样经这条路径
 * 建自己的集合，但光线追踪派发不绑它：一套采样器要同时服务全局与各局部根签名，
 * 合并成的那一套由光线追踪状态对象建（d3d12_rt_state_object.h），根签名这边只交出
 * 描述的副本与"是不是同一个采样器"的判定（本文件末尾的两个查询函数）。
 *
 * 两个直接索引标志（CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED 与
 * SAMPLER_HEAP_DIRECTLY_INDEXED）随布局记下，查询函数
 * d3d12_root_signature_heap_indexing 按位交出。上传一侧据此核对两块堆是否
 * 已设置；与 LOCAL_ROOT_SIGNATURE 同用时建立即拒绝，因为着色器模型 6.6 的
 * 动态资源不允许本地根签名带这两个标志。
 *
 * 对象对外不透明：其他模块经本文件末尾的查询函数取布局，不读对象的字段。查询
 * 函数只接受成功的 pfnCreateRootSignature 传出的句柄。
 *
 * 文档：D12-BIND-RSIG
 */

#ifndef D3D12_ROOT_SIGNATURE_H
#define D3D12_ROOT_SIGNATURE_H

#include "d3d12_adapter.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 根签名对象：字段在 d3d12_root_signature.c，本文件只声明它的标记名。 */
struct d3d12_root_signature;

/* 管线状态记下的根签名摘要（d3d12_pipeline.h），本文件只用到指向它的指针。 */
struct d3d12_pipeline_root_signature;

/* 推常量可用的双字总数：根常量、根描述符与描述符表合计。取 64 的依据见模块
 * 文档 design.md 的"布局"：PanVK 的推常量上限是 256 字节，D3D12 的根签名上限
 * 也是 64 个双字。 */
#define D3D12_RSIG_MAX_DWORDS 64u

/* 根参数个数的上限（D3D12 的根签名上限）。 */
#define D3D12_RSIG_MAX_PARAMETERS 64u

/* 静态采样器个数的上限（D3D12 的根签名上限）。 */
#define D3D12_RSIG_MAX_STATIC_SAMPLERS 2032u

/* 根签名版本。取值为 D3D12DDI_ROOT_SIGNATURE_VERSION：d3d12umddi.h 只列出 1.1
 * （0x2）与 1.2（0x3），没有 1.0 的成员；1.0 的取值 0x1 是 D3D12 API 的
 * D3D_ROOT_SIGNATURE_VERSION_1（与 D3D_ROOT_SIGNATURE_VERSION_1_0 同值，见
 * d3d12.h），驱动一并接受。版本只决定描述符范围与根描述符上的 Flags 是否有意义，
 * 参数结构三版相同。 */
#define D3D12_RSIG_VERSION_1_0 0x1u
#define D3D12_RSIG_VERSION_1_1 0x2u
#define D3D12_RSIG_VERSION_1_2 0x3u

/* 描述符范围与根描述符的 OffsetInDescriptorsFromTableStart 取本值时，表示紧随前
 * 一个范围（D3D12DDI_DESCRIPTOR_RANGE_OFFSET_APPEND）。NumDescriptors 取本值时
 * 表示无界范围，描述符个数由堆内偏移与着色器决定。 */
#define D3D12_RSIG_APPEND 0xFFFFFFFFu

/* 根签名带 D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED 与
 * SAMPLER_HEAP_DIRECTLY_INDEXED 的位，供查询函数与上传一侧共用：着色器经
 * ResourceDescriptorHeap 与 SamplerDescriptorHeap 取的句柄要求根签名带对应的
 * 标志（标志取值见 WDK 头）。 */
#define D3D12_RSIG_HEAP_INDEXED_VIEWS 0x1u
#define D3D12_RSIG_HEAP_INDEXED_SAMPLERS 0x2u

/* 一个描述符范围：从 D3D12DDI_DESCRIPTOR_RANGE_0013 复制的字段，另加创建时算出
 * 的在表内的起点。table_offset 已把 APPEND 换算成实际的描述符序号。 */
struct d3d12_rsig_range {
   D3D12DDI_DESCRIPTOR_RANGE_TYPE type;
   UINT num_descriptors;
   UINT base_shader_register;
   UINT register_space;
   D3D12DDI_DESCRIPTOR_RANGE_FLAGS flags;
   UINT table_offset;
};

/* 一个根参数的布局。push_constant_offset 是该参数在三段推常量里的绝对起点
 * （单位：双字），dwords 是它占用的双字数：
 * - DESCRIPTOR_TABLE：dwords 为 1，起点在全部根描述符与根常量之后；
 * - 32BIT_CONSTANTS：dwords 等于 Num32BitValues，起点在全部根描述符之后；
 * - CBV、SRV、UAV：dwords 为 2（64 位 GPU 地址），起点在块首。
 * u.table.num_descriptors 取 D3D12_RSIG_APPEND 表示表里有范围是无界的。 */
struct d3d12_rsig_parameter {
   D3D12DDI_ROOT_PARAMETER_TYPE type;
   D3D12DDI_SHADER_VISIBILITY visibility;
   UINT push_constant_offset;
   UINT dwords;
   union {
      struct {
         UINT num_ranges;
         UINT first_range;
         UINT num_descriptors;
      } table;
      struct {
         UINT shader_register;
         UINT register_space;
         UINT num_32bit_values;
      } constants;
      struct {
         UINT shader_register;
         UINT register_space;
         D3D12DDI_ROOT_DESCRIPTOR_FLAGS flags;
      } descriptor;
   } u;
};

/* 根签名的摘要：查询函数一次给出的布局总量。 */
struct d3d12_root_signature_layout {
   UINT version;
   UINT node_mask;
   D3D12DDI_ROOT_SIGNATURE_FLAGS flags;
   UINT num_parameters;
   UINT num_static_samplers;
   UINT push_constant_dwords;
   SIZE_T private_size;
};

/* pfnCalcPrivateRootSignatureSize 的实现：校验入参后返回私有内存的字节数。入参
 * 不合法时写一行原因并返回 0——返回值装不下错误码，由随后的
 * pfnCreateRootSignature 拒绝。hDevice 只作标识。 */
SIZE_T APIENTRY
d3d12_root_signature_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 *pArgs);

/* pfnCreateRootSignature 的实现。校验失败时写一行写出对象、字段与取值，返回
 * E_INVALIDARG；成功时把根签名对象就地构造在 hRootSignature.pDrvPrivate，并把
 * 进程内的存活根签名数加一。 */
HRESULT APIENTRY
d3d12_root_signature_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 *pArgs,
   D3D12DDI_HROOTSIGNATURE hRootSignature);

/* pfnDestroyRootSignature 的实现：按建立的相反次序拆掉静态采样器集合与内嵌
 * GPU 内存（先经后端 heap_set_destroy 拆集合，再解除映射并销毁内嵌堆），然后
 * 存活根签名数减一，写一行关键行。句柄为空时写一行错误行，不改变计数。对象在
 * 运行时的私有内存里，驱动不释放它本身。 */
void APIENTRY
d3d12_root_signature_destroy(D3D12DDI_HDEVICE hDevice,
                             D3D12DDI_HROOTSIGNATURE hRootSignature);

/* 进程内存活的根签名数，供单测核对建拆是否配平。 */
long
d3d12_root_signature_live_count(void);

/* 根参数类型在日志里的写法（"DESCRIPTOR_TABLE"、"32BIT_CONSTANTS"、"CBV"、
 * "SRV"、"UAV"），表外取值写 "unknown"。根签名与命令列表的根参数入口共用。 */
const char *
d3d12_root_signature_parameter_type_name(D3D12DDI_ROOT_PARAMETER_TYPE type);

/* 取根签名的摘要。rs 为空时不做任何事。 */
void
d3d12_root_signature_get_layout(
   const struct d3d12_root_signature *rs,
   struct d3d12_root_signature_layout *layout);

/* 根签名带哪几个直接索引标志：返回 D3D12_RSIG_HEAP_INDEXED_VIEWS（1）、
 * D3D12_RSIG_HEAP_INDEXED_SAMPLERS（2）的组合，不带或 rs 为空时返回 0。上传
 * 一侧据此核对 CBV/SRV/UAV 堆与采样器堆是否已设置。 */
unsigned
d3d12_root_signature_heap_indexing(const struct d3d12_root_signature *rs);

/* 命令列表当前的根签名与管线状态记下的根签名摘要是否相符：版本、参数个数、
 * 静态采样器个数与推常量双字数四项都相同时回真。按摘要不按对象指针核对：同一
 * 序列化内容可以建出两个根签名对象，按指针核对会错拒 [推断]。派发、间接执行与
 * 绘制三处都调这一个函数，摘要的字段增加时只改这里。out 非空时写成 rs 的摘要
 * （调用方写原因行用）；rs 或 pso 为空时回假，out 非空时清零。 */
bool
d3d12_root_signature_matches_pipeline(
   const struct d3d12_root_signature *rs,
   const struct d3d12_pipeline_root_signature *pso,
   struct d3d12_root_signature_layout *out);

/* 取第 index 个根参数的布局；index 越界或 rs 为空时返回 NULL。 */
const struct d3d12_rsig_parameter *
d3d12_root_signature_parameter(const struct d3d12_root_signature *rs,
                               UINT index);

/* 取第 param_index 个根参数的描述符表里第 range_index 个范围；任何下标越界、
 * 参数不是描述符表或 rs 为空时返回 NULL。 */
const struct d3d12_rsig_range *
d3d12_root_signature_parameter_range(const struct d3d12_root_signature *rs,
                                     UINT param_index, UINT range_index);

/* 取第 index 个静态采样器；index 越界或 rs 为空时返回 NULL。 */
const D3D12DDI_STATIC_SAMPLER_0100 *
d3d12_root_signature_static_sampler(const struct d3d12_root_signature *rs,
                                    UINT index);

/* 取根签名里静态采样器的份数，并把前 capacity 项复制到 out。返回份数：它可能大
 * 于 capacity，此时只复制了前 capacity 项。rs 为空时返回 0，out 非空时不动它。
 * 光线追踪状态对象要把全局与各局部根签名的静态采样器合并成自己的一套（比较定义
 * 是否一致、逐个编码写入那套的内存），按这张表一次取出比逐个走
 * d3d12_root_signature_static_sampler 少查一遍摘要。描述由本函数复制，调用方的
 * 数组与根签名不再相关。 */
UINT
d3d12_root_signature_static_sampler_copy(const struct d3d12_root_signature *rs,
                                         D3D12DDI_STATIC_SAMPLER_0100 *out,
                                         UINT capacity);

/* 两个静态采样器描述是不是同一个采样器的同一个定义：十四个字段逐个相同才回真。
 * 不按字节比较（结构里的填塞字节没有定义）。任何一方为空时回假。规范的
 * "同一采样器必须定义相同"按它判定 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:
 * 974-983]。 */
bool
d3d12_root_signature_static_sampler_same(const D3D12DDI_STATIC_SAMPLER_0100 *a,
                                         const D3D12DDI_STATIC_SAMPLER_0100 *b);

/* 取第 3 套外部描述符集（静态采样器集合）的不透明指针。命令列表上传根参数时
 * 把第 3 套设为本查询的结果，与上次绑定的指针不同时重新绑定四套（模块文档
 * rk3588gpu-win/docs/d3d12/binding/heap-tables/ 的"绑定与推常量"）。指针由后端
 * heap_set_create 交出（集合是 VkDescriptorSet），前端不解引用。根签名没有静
 * 态采样器，或集合没有建立时返回空。rs 为空时同样返回空。
 *
 * 集合随根签名建立与销毁：根签名在 pfnDestroyRootSignature 之后指针失效，绑定
 * 一侧不得再持有。集合里的绑定 i 在集合内存的第 i × 32 字节，对应根签名里第
 * i 个静态采样器（声明次序，从 0 起）。 */
void *
d3d12_root_signature_static_sampler_set(const struct d3d12_root_signature *rs);

/* 第 index 个参数是第几个根描述符（声明次序，从 0 起）。根描述符从块首连续
 * 排列，每个 2 个双字，序号等于推常量起点除以 2。翻译库把这个序号直接当作
 * 根描述符的 root_constant_index。参数不是 CBV、SRV、UAV，下标越界，或 rs、
 * ordinal 为空时返回 false，不写 ordinal。 */
bool
d3d12_root_signature_root_descriptor_index(
   const struct d3d12_root_signature *rs, UINT index, UINT *ordinal);

/* 第 index 个参数在根描述符之后的字序号，从 0 起。根常量返回自己第一个字；
 * 描述符表返回表偏移所在的那个字。翻译库把这个值直接当作描述符表的
 * root_constant_index，或根常量的 offset_in_words，再自行加上根描述符的个数。
 * 参数是根描述符，下标越界，或 rs、word 为空时返回 false，不写 word。 */
bool
d3d12_root_signature_root_constant_word(const struct d3d12_root_signature *rs,
                                        UINT index, UINT *word);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_ROOT_SIGNATURE_H */
