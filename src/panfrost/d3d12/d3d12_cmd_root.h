/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 根参数的状态与上传（模块文档 rk3588gpu-win/docs/d3d12/binding/root-arguments/ 与
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/gfx-root-args/）。
 *
 * 命令列表内嵌一份堆状态与计算、图形各一份根参数状态。命令列表表的九项计算
 * 入口与七项图形入口把命令列表句柄换成对应绑定点的那两份状态，再调用这里的
 * 设置函数。计算一侧的函数名保留，是带入口名的通用版的薄包装；图形入口直接
 * 调通用版并交出入口名。参数从第三个起与 DDI 原型一致。
 *
 * 设置函数只保存状态。d3d12_root_apply_compute 与 d3d12_root_apply_graphics
 * 分别在派发与绘制前把四套外部描述符集绑进命令缓冲，并把推常量交给后端；第
 * 3 套是当前根签名的静态采样器集合，随根签名变化。几个绑定点共用 PanVK 的一
 * 块推常量区，push_owner 记最近一次推送的绑定点，换绑定点上传时按推常量有脏
 * 处理。全零的两份状态就是初始状态。
 *
 * 光追派发（pfnDispatchRays）用计算根签名与计算绑定点的根参数状态，上传到
 * Vulkan 的光追绑定点：d3d12_root_apply_raytracing 的阶段位是六个光追阶段之
 * 或，因此集合与推常量对光追阶段可见。
 *
 * 文档：D12-BIND-RARG
 */

#ifndef D3D12_CMD_ROOT_H
#define D3D12_CMD_ROOT_H

#include "d3d12_descriptor_heap.h"
#include "d3d12_root_signature.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 推常量字有改动或被清零。描述符表的推常量字此时不写，上传时才换算。 */
#define D3D12_ROOT_DIRTY_PUSH 0x1u
/* 描述符表的原始 GPU 句柄有改动或被清零。 */
#define D3D12_ROOT_DIRTY_TABLES 0x2u

/* 已上传的堆代数取本值时，上次上传作废。正常代数从 0 递增，不取本值。 */
#define D3D12_ROOT_GENERATION_INVALID UINT64_MAX

/* 推常量区的最近一次推送归属。PanVK 的推常量只有一块，计算、图形与光追共用；
 * 一个绑定点推送成功后写成自己，另一个绑定点上传时按推常量有脏处理。作废写成
 * NONE：内部计算着色器把推送的参数写进了同一块区，各绑定点已推送的字都不能再
 * 信。光追单独一项：D3D12 的光追用计算根签名，但推常量要按光追阶段位推一次，
 * 计算与光追两边的可见阶段不同，因此不能共用一项。 */
enum d3d12_root_push_owner {
   D3D12_ROOT_PUSH_OWNER_NONE = 0,
   D3D12_ROOT_PUSH_OWNER_COMPUTE = 1,
   D3D12_ROOT_PUSH_OWNER_GRAPHICS = 2,
   D3D12_ROOT_PUSH_OWNER_RAYTRACING = 3,
};

/* 命令列表级。计算与图形共用当前的两块着色器可见堆与推常量归属。generation
 * 在两块指针有一块换成另一块堆时加一。个数为 0 的设置不改这两块指针，也不加
 * 代数。 */
struct d3d12_root_heaps {
   struct d3d12_descriptor_heap *cbv_srv_uav;
   struct d3d12_descriptor_heap *sampler;
   uint64_t generation;
   enum d3d12_root_push_owner push_owner;
};

/* 一个绑定点一份：计算与图形各一份，同一布局。table_handle 按下标存放描述符
 * 表参数的原始 GPU 句柄，下标就是根参数序号。非表参数的槽保持 0。
 * bound_static_set 是最近一次成功绑定时交出的第 3 套指针（根签名的静态采样器集
 * 合，没有时为空）：上传只拿它与当前根签名的集合比指针、不解引用，不同就重
 * 新绑定四套。换根签名不改它，因此堆不变、换成另一个带静态采样器的根签名之
 * 后，下一次上传仍会重绑。
 *
 * 光追派发共用计算那一份根参数（signature、table_handle、push），但在 PanVK 里
 * 落在独立的光追描述符状态（state.rt，与 state.compute 互不共享）：因此光追绑定
 * 点单记 rt_uploaded_generation 与 rt_bound_static_set，避免同一命令列表里光追与
 * 计算交替派发时其中一侧跳过绑定四套描述符集。 */
struct d3d12_root_state {
   const struct d3d12_root_signature *signature;
   uint64_t table_handle[D3D12_RSIG_MAX_PARAMETERS];
   uint64_t uploaded_generation;
   void *bound_static_set;
   uint64_t rt_uploaded_generation;
   void *rt_bound_static_set;
   uint32_t push[D3D12_RSIG_MAX_DWORDS];
   uint32_t dirty;
};

/* 设置、清除、重置与作废没有返回值。heaps 或 state 为空时写原因并忽略这次
 * 调用。其余参数不合法时同样写原因（对象是根状态的地址与参数下标，或堆状态的
 * 地址与堆下标；字段与取值写在同一行），不改已有状态。同一原因只写第一次，
 * 之后计数。 */

void
d3d12_cmd_set_descriptor_heaps(struct d3d12_root_heaps *heaps,
                               struct d3d12_root_state *state,
                               UINT NumDescriptorHeaps,
                               D3D12DDI_HDESCRIPTORHEAP *pDescriptorHeaps);

/* 带入口名的通用设置函数：entry 是 DDI 入口名，写进这一行日志行首（例如
 * "pfnSetGraphicsRootSignature"），其余参数与行为按绑定点无关的同一规则。 */
void
d3d12_cmd_set_root_signature(struct d3d12_root_heaps *heaps,
                             struct d3d12_root_state *state,
                             const char *entry,
                             D3D12DDI_HROOTSIGNATURE hRootSignature);

void
d3d12_cmd_set_root_descriptor_table(struct d3d12_root_heaps *heaps,
                                    struct d3d12_root_state *state,
                                    const char *entry, UINT RootParameterIndex,
                                    D3D12DDI_GPU_DESCRIPTOR_HANDLE BaseDescriptor);

void
d3d12_cmd_set_root_32bit_constant(struct d3d12_root_heaps *heaps,
                                  struct d3d12_root_state *state,
                                  const char *entry, UINT RootParameterIndex,
                                  UINT SrcData, UINT DestOffsetIn32BitValues);

void
d3d12_cmd_set_root_32bit_constants(struct d3d12_root_heaps *heaps,
                                   struct d3d12_root_state *state,
                                   const char *entry, UINT RootParameterIndex,
                                   UINT Num32BitValuesToSet, const void *pSrcData,
                                   UINT DestOffsetIn32BitValues);

void
d3d12_cmd_set_root_constant_buffer_view(struct d3d12_root_heaps *heaps,
                                        struct d3d12_root_state *state,
                                        const char *entry,
                                        UINT RootParameterIndex,
                                        D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation);

void
d3d12_cmd_set_root_shader_resource_view(struct d3d12_root_heaps *heaps,
                                        struct d3d12_root_state *state,
                                        const char *entry,
                                        UINT RootParameterIndex,
                                        D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation);

void
d3d12_cmd_set_root_unordered_access_view(struct d3d12_root_heaps *heaps,
                                         struct d3d12_root_state *state,
                                         const char *entry,
                                         UINT RootParameterIndex,
                                         D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation);

/* 计算绑定点的薄包装：行为与日志与改成通用版之前相同。 */
void
d3d12_cmd_set_compute_root_signature(struct d3d12_root_heaps *heaps,
                                     struct d3d12_root_state *state,
                                     D3D12DDI_HROOTSIGNATURE hRootSignature);

void
d3d12_cmd_set_compute_root_descriptor_table(
   struct d3d12_root_heaps *heaps, struct d3d12_root_state *state,
   UINT RootParameterIndex, D3D12DDI_GPU_DESCRIPTOR_HANDLE BaseDescriptor);

void
d3d12_cmd_set_compute_root_32bit_constant(struct d3d12_root_heaps *heaps,
                                          struct d3d12_root_state *state,
                                          UINT RootParameterIndex,
                                          UINT SrcData,
                                          UINT DestOffsetIn32BitValues);

void
d3d12_cmd_set_compute_root_32bit_constants(struct d3d12_root_heaps *heaps,
                                           struct d3d12_root_state *state,
                                           UINT RootParameterIndex,
                                           UINT Num32BitValuesToSet,
                                           const void *pSrcData,
                                           UINT DestOffsetIn32BitValues);

void
d3d12_cmd_set_compute_root_constant_buffer_view(
   struct d3d12_root_heaps *heaps, struct d3d12_root_state *state,
   UINT RootParameterIndex, D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation);

void
d3d12_cmd_set_compute_root_shader_resource_view(
   struct d3d12_root_heaps *heaps, struct d3d12_root_state *state,
   UINT RootParameterIndex, D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation);

void
d3d12_cmd_set_compute_root_unordered_access_view(
   struct d3d12_root_heaps *heaps, struct d3d12_root_state *state,
   UINT RootParameterIndex, D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation);

void
d3d12_cmd_clear_root_arguments(struct d3d12_root_heaps *heaps,
                               struct d3d12_root_state *state);

/* 回到全零的初始状态。命令列表 Reset 时调用。 */
void
d3d12_cmd_root_reset(struct d3d12_root_heaps *heaps,
                     struct d3d12_root_state *state);

/* 推常量与表句柄保留。两处脏标记都置上，已上传的堆代数作废，推常量归属写成
 * NONE（两个绑定点的下一次上传都重新推送）。换 PanVK 命令缓冲与内部计算着色
 * 器派发之后调用。堆指针、堆代数与根签名不变。 */
void
d3d12_cmd_root_invalidate(struct d3d12_root_heaps *heaps,
                          struct d3d12_root_state *state);

struct d3d12_device;

/* 把当前根参数交给后端，计算与图形两个绑定点各一个入口，规则相同：阶段分别
 * 是 VkShaderStageFlags 的计算阶段与全部图形阶段；推常量归属按各自身份核对。
 * 没有根签名时写原因并返回 E_INVALIDARG。堆代数与已上传的不同，或当前根签
 * 名的静态采样器集合（d3d12_root_signature_static_sampler_set）与最近一次绑定的第
 * 3 套不是同一个指针时，一次绑定四套外部描述符集：第 0、2 套取 CBV/SRV/UAV
 * 堆，第 1 套取采样器堆，第 3 套取根签名的静态采样器集合；没有设置的堆与没有
 * 静态采样器的根签名对应的套是空指针。描述符表的第一个范围是采样器时，偏移用
 * 采样器堆，否则用 CBV/SRV/UAV 堆。没有这类堆、句柄不在堆内或不是 64 的整数
 * 倍时，同一原因只写第一次，偏移写成 0，上传继续。推常量有脏、表偏移变了或
 * 归属不是本绑定点时，上传 [0, push_constant_dwords)。推常量为 0 个双字时不
 * 上传。成功后清掉脏标记，把已上传的堆代数写成当前值、最近一次绑定的第 3 套写
 * 成这次交出的指针，并把归属写成本绑定点。后端失败时返返回它的 HRESULT，脏标
 * 记、归属、已上传的代数与最近一次绑定的第 3 套都保留。cmdbuf
 * 是不透明的命令缓冲指针，原样交给后端。 */
HRESULT
d3d12_root_apply_compute(struct d3d12_device *dev,
                         struct d3d12_root_heaps *heaps,
                         struct d3d12_root_state *state, void *cmdbuf);

HRESULT
d3d12_root_apply_graphics(struct d3d12_device *dev,
                          struct d3d12_root_heaps *heaps,
                          struct d3d12_root_state *state, void *cmdbuf);

/* 网格管线的根参数上传：阶段掩码取全部图形阶段再加放大与网格两段（0xdf），
 * 描述符集与推常量对这两段可见（根签名可见性 6、7 已在根签名校验里）。规则与
 * 拒绝、日志与 d3d12_root_apply_graphics 逐条相同；顶点管线仍用那一入口
 * （0x1f），两个入口的上传记账共用推常量归属的图形一项。 */
HRESULT
d3d12_root_apply_graphics_mesh(struct d3d12_device *dev,
                               struct d3d12_root_heaps *heaps,
                               struct d3d12_root_state *state, void *cmdbuf);

/* 光追派发的根参数上传：阶段掩码取六个光追阶段之或（0x3f00），四套集合与推
 * 常量落到 Vulkan 的光追绑定点。D3D12 的光追用计算根签名，state 是计算绑定点
 * 那一份根参数状态（调用方按当前计算根签名取）。
 *
 * static_sampler_set 是第 3 套要交出的静态采样器集合：交空时取当前根签名的集
 * 合（与另外两个入口相同），交非空时用它代替。规则与拒绝、日志与
 * d3d12_root_apply_compute 逐条相同，推常量归属是光追一项。 */
HRESULT
d3d12_root_apply_raytracing(struct d3d12_device *dev,
                            struct d3d12_root_heaps *heaps,
                            struct d3d12_root_state *state,
                            void *static_sampler_set, void *cmdbuf);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_ROOT_H */
