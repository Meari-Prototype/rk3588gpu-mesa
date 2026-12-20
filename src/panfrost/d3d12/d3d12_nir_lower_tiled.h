/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 层级 2 平铺资源的着色器降级（模块文档 rk3588gpu-win/docs/d3d12/tiled/tier2/）。
 *
 * D3D12 的层级 2 要求着色器能查询一次访问是否落在 NULL 块上
 * （CheckAccessFullyMapped）并按采样逐个钳制最小 LOD。翻译库把带状态返回的读译成
 * SPIR-V 的 OpImageSparse* 与 OpImageSparseTexelsResident，把钳制译成 MinLod 操作数；
 * Mali 的纹理单元两者都不提供（PanVK 报 shaderResourceResidency 与
 * shaderResourceMinLod 为假）。本降级在 vk_spirv_to_nir 之后、PanVK 的
 * preprocess_nir 之前改写 NIR：
 *
 * - 带状态返回的读（is_sparse 为真的纹理指令、image_deref_sparse_load）改成普通读，
 *   状态改为按驻留表（d3d12_tile_residency.h）算出的值；状态码的约定是"不为 0 即
 *   全部映射"，取值只有 0 与 1，is_sparse_texels_resident 改成"不等于 0"，
 *   sparse_residency_code_and 改成按位与。NIR 本身不规定状态码的取值（RADV 以 0 为
 *   驻留，Intel 以位 0 为驻留），产生方与全部消费方在这里一起改写，约定只在本降级
 *   之内有效。
 * - nir_tex_src_min_lod：隐式 LOD 的采样（tex、txb）改为 txb，偏置 =
 *   原偏置 + max(min_lod − (计算出的 LOD + 原偏置), 0)，计算出的 LOD 取 nir_texop_lod
 *   的第二分量（未钳制的 λ'）；txl 改为 lod = max(lod, min_lod)；txd 按 nir_lower_tex
 *   的 lower_txd_clamp 一路降成显式 LOD。txb 保留导数，各向异性过滤不退化。
 *
 * 状态的算法（足迹）：
 *
 * 1. 从描述符下标读辅助数组（第 2 套 0 号的 SSBO，每下标 32 字节，位置与编码见
 *    d3d12_bind_layout.h 的 D3D12_DXIL_BINDING_AUX_*_RESIDENCY 与
 *    d3d12_tile_residency.h 的"辅助数组里的取值"）。表地址为 0 表示不是保留资源，
 *    状态恒为 1。
 * 2. 二维纹理（含数组）：按坐标轴分别求可能访问的纹素区间，再取两轴的乘积。
 *    - 点采样、ld 与 UAV 读：一个纹素。
 *    - 双线性：按纹素中心规则取 2×2，权重恰为 0 的纹素不计（规范 5.9.4.5.3）。
 *    - 隐式 LOD 的采样（tex、txb）与 txd：采样器是否打开各向异性在着色器里不可知，
 *      每个半轴另加 0.5 ×（|ddx| + |ddy|）个纹素与 1 个纹素的余量（各向异性的探针
 *      沿足迹平行四边形的长轴分布，探针数取 ceil(η)，覆盖长度至多超出长轴一个短轴
 *      长度，按选中级的一个纹素计），这时不再去掉权重为 0 的纹素。
 *    - gather：恒取 2×2。
 *    - 越出边缘：采样器的寻址方式不可知，越出不超过一个周期时把 clamp、mirror 落到
 *      的纹素并入主区间，把 wrap 落到的纹素记为另一段；越得更远、主区间跨过 2 块以上
 *      或 wrap 那一段跨块时按"未映射"。ld 与 UAV 读越界时不访问内存，按"未映射"。
 *    - 级：tex 取 nir_texop_lod 的第一分量（已钳制的实际级）上下各加
 *      D3D12_TILED_LOD_MARGIN；txb 取第一分量与"第二分量 + 偏置"之间（偏置不小于 0
 *      时取 [第一分量, max(第一分量, 第二分量 + 偏置)]，否则取
 *      [min(第一分量, 第二分量 + 偏置), 第一分量]，λ = clamp(λ' + 偏置) 夹在两者之间），
 *      上下同样加余量；txl 与 txd 的采样器偏置（MipLODBias）与 MinLOD、MaxLOD 在
 *      着色器里不可知（D3D11 规范 7.18.11：由着色器给出或由导数算出的 LOD 都先加
 *      MipLODBias 再按 MinLOD、MaxLOD 钳制），扫 [视图首级, 视图末级]，带 min_lod 时
 *      也从首级扫起：两者的钳制在加采样器偏置之前做，采样器偏置为负时实际级可低于
 *      min_lod；gather 与 UAV 读取视图首级；ld 取它的 lod 操作数。
 *    - 逐级在 NIR 循环里查表、与运算；级落在打包段时读本切片的打包字节；切片号越出
 *      表头、级越出标准级与打包级、块号越出该级的块数时按"未映射"。级的范围为空
 *      （下界大于上界）或上界越出视图末级（ld 的 lod 为负或不小于视图级数）时没有
 *      可查的级，同样按"未映射"，不因循环一次也不执行而回答"全部映射"。
 *    - 立方体、多重采样、一维、三维与其它维度：表地址不为 0 时按"未映射"。
 * 3. 类型化缓冲（texel 缓冲的 ld 与 UAV 读）：NIR 里的下标是"视图下标 + e"（翻译库
 *    从辅助 8～15 字节读 {e, 元素数} 加上 e，越界时换成 UINT32_MAX），先扣掉 e，下标
 *    不小于元素数时按"未映射"；元素字节数（视图格式）在着色器里不可知，对
 *    d3d12_tiled_typed_element_bytes 的每一种各算元素首尾两个字节落在哪一块，全部
 *    查表。原始与结构化缓冲在堆里映射成 SSBO、根描述符是缓冲设备地址，翻译库对这
 *    两种的带反馈读都中止翻译（dxil_buffer.cpp 的 "Cannot use SSBOs and sparse
 *    feedback"、"Cannot use BDA and sparse feedback"），码流到不了这里。
 * 4. 描述符不是第 0 套 0 号绑定（堆）的数组元素时，无法读辅助数组，按"未映射"。
 *
 * 保守性：每一步都只把可能访问的块往大里算，无法确定足迹时回答"未映射"，因此可能把
 * 已映射的访问判为未映射（应用多退一级 mip），不会把访问到 NULL 块的判为已映射（应用
 * 读到 0 而不知道）。已知的限度：
 * - txl 与 txd（带不带 min_lod 都一样）只有视图全部级的足迹都已映射才回答"全部
 *   映射"。
 * - 类型化缓冲按六种元素字节数的并集查块。
 * - 隐式 LOD 的逐采样钳制按 Vulkan 的 MinLod 口径：钳制值与采样器的 MinLOD 取大者
 *   后再按 MaxLOD 钳制。min_lod 大于采样器 MaxLOD 时结果取 MaxLOD，D3D 的口径取
 *   min_lod（D3D11 规范 7.18.11 的 MinLOD 优先，钳制值与 ResourceMinLODClamp 同位）。
 * - 隐式 LOD 改写出的偏置与采样器的 MipLODBias 之和受 maxSamplerLodBias 限制，超出
 *   部分被硬件截掉时实际 LOD 小于钳制值。
 * - txl 与 txd 的钳制在加采样器 MipLODBias 之前做（nir_lower_tex 的 lower_lod 与
 *   lower_txd_clamp 同一口径），采样器偏置为负时实际 LOD 可低于钳制值。
 *
 * 以下四处依赖硬件行为，未查到 Mali 的资料，是推断，须在开发板上核对：
 * - [推断] nir_texop_lod 的两个分量与采样实际用的级一致：第一分量已计入采样器的
 *   MipLODBias、MinLOD、MaxLOD 与各向异性对级的调整，第二分量不计偏置与钳制。若硬件
 *   的查询不计各向异性的调整或采样器偏置，tex 与 txb 的级范围可能漏掉实际访问的级。
 * - [推断] 数组纹理的归一化切片坐标按"就近取整、恰为 .5 时取偶数"选切片
 *   （nir_fround_even）。若硬件对 .5 一律进位，选中的是相邻切片。
 * - [推断] gather 取视图首级。视图的 ResourceMinLODClamp 不为 0 时，若硬件按钳制后的
 *   级做 gather，实际访问的级高于首级。
 * - [推断] 没有导数（txl，与没有隐式导数的阶段里的 tex、txb）时不加各向异性跨度，
 *   双线性去掉"权重恰为 0"的纹素，依赖浮点算出的小数部分与硬件
 *   定点的亚纹素位置同为 0。若硬件的定点舍入使该纹素的权重不为 0，访问会多出一列或
 *   一行纹素，可能落在相邻的块上。
 *
 * 降级只在着色器里出现 is_sparse 读、带状态码的两种内在函数或 min_lod 时改动 NIR；
 * 没有这些时不改任何指令，函数回假，编译产物与没有本降级时逐字节相同。
 *
 * 本文件另给足迹算法的 CPU 版纯函数（单测直接调用）；NIR 构造与 CPU 版共用下面的
 * 常量，算法逐步对应。不包含 Vulkan 头。
 *
 * 文档：D12-TILE-TIER2
 */

#ifndef D3D12_NIR_LOWER_TILED_H
#define D3D12_NIR_LOWER_TILED_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct nir_shader;

/* 级的余量：nir_texop_lod 回答的级与采样实际用的级可能有定点舍入之差，上下各放宽
 * 1/256 级（Mali 的 LOD 是 8 位小数的定点数，推断）。 */
#define D3D12_TILED_LOD_MARGIN (1.0f / 256.0f)
/* 各向异性足迹每个半轴的余量（纹素），理由见文件头第 2 条。 */
#define D3D12_TILED_ANISO_MARGIN 1.0f
/* 浮点坐标换成整数之前的钳制范围：超出时一定越出一个周期，结果按"未映射"，钳制只是
 * 让换算不溢出。 */
#define D3D12_TILED_COORD_LIMIT 16777216.0f
/* 辅助数组的 SSBO 在 Vulkan 里的描述符类型（VK_DESCRIPTOR_TYPE_STORAGE_BUFFER），
 * 写进 vulkan_resource_index 与 load_vulkan_descriptor。本头不包含 Vulkan 头，
 * 取值由 d3d12_shader_panvk.c 在编译期与 Vulkan 的枚举核对。 */
#define D3D12_TILED_AUX_DESC_TYPE 7u

/* 类型化缓冲视图可能的元素字节数：DXGI 可作缓冲视图的格式的每元素字节数（R8 一类
 * 1、R16 与 R8G8 一类 2、32 位一类 4、R32G32 与 R16G16B16A16 一类 8、R32G32B32 一类
 * 12、R32G32B32A32 一类 16）。 */
#define D3D12_TILED_TYPED_ELEMENT_KINDS 6u
static const uint32_t
   d3d12_tiled_typed_element_bytes[D3D12_TILED_TYPED_ELEMENT_KINDS] = {
      1u, 2u, 4u, 8u, 12u, 16u,
   };

/* 一个坐标轴上的过滤方式。 */
enum d3d12_tiled_filter {
   /* 一个纹素：floor(x)。 */
   D3D12_TILED_FILTER_POINT,
   /* 双线性 2×2：权重恰为 0 的纹素不计；span 大于 0 时另加各向异性跨度、不去纹素。 */
   D3D12_TILED_FILTER_LINEAR,
   /* gather：恒取 floor(x − 0.5) 与它的下一个纹素。 */
   D3D12_TILED_FILTER_GATHER,
};

/* 一个坐标轴上可能访问的块：known 为假表示无法确定（按"未映射"）。tile[0] 与
 * tile[1] 是主区间首尾两个纹素所在的块（相同或相邻），tile[2] 是 wrap 那一段所在的
 * 块（没有那一段时等于 tile[0]）。 */
struct d3d12_tiled_axis {
   bool known;
   uint32_t tile[3];
};

/* 一个坐标轴的足迹（CPU 版，NIR 构造逐步对应）。
 * x：纹素空间的坐标（归一化坐标乘本级的纹素数）；span：各向异性跨度（纹素，含
 * 余量，不带各向异性时为 0）；off_lo、off_hi：纹素偏移的最小与最大值（没有偏移时
 * 都为 0）；sampled：经采样器访问（越界时按寻址方式折回）为真，ld 与 UAV 读为假；
 * size：本级这一轴的纹素数（不小于 1）；tile：块在这一轴的纹素数（不小于 1）。 */
void
d3d12_tiled_axis_footprint(float x, float span, int32_t off_lo, int32_t off_hi,
                           enum d3d12_tiled_filter filter, bool sampled,
                           uint32_t size, uint32_t tile,
                           struct d3d12_tiled_axis *out);

/* 二维足迹的块集合（CPU 版）：两轴各求一次再取乘积，去重后按 (x, y) 升序写进
 * tiles（每项两个数，x 在前），至多 9 项。*count 写项数；任一轴无法确定时回假、
 * *count 为 0。 */
bool
d3d12_tiled_footprint_2d(float x, float y, float span_x, float span_y,
                         enum d3d12_tiled_filter filter, bool sampled,
                         uint32_t width, uint32_t height, uint32_t tile_width,
                         uint32_t tile_height, uint32_t tiles[9][2],
                         uint32_t *count);

/* 隐式 LOD 的采样在逐采样钳制之后的偏置（CPU 版）：lod 是 nir_texop_lod 的第二分量
 * （未钳制的计算 LOD），bias 是原偏置（tex 为 0）。改写后的 LOD = lod + 返回值 =
 * max(lod + bias, min_lod)。 */
float
d3d12_tiled_clamp_bias(float min_lod, float lod, float bias);

/* 隐式 LOD 的采样可能访问的级（CPU 版，视图内的级号）：level 是 nir_texop_lod 的
 * 第一分量，lod 是第二分量，bias 是偏置（tex 为 0），last 是视图的末级。 */
void
d3d12_tiled_implicit_levels(float level, float lod, float bias, uint32_t last,
                            uint32_t *lo, uint32_t *hi);

/* 类型化缓冲一次读可能落到的块（CPU 版）：aux 是辅助 0～7 字节的取值（缓冲编码），
 * e 与 count 是辅助 8～15 字节的两个字，index 是 NIR 里的下标（已含 e）。对每种元素
 * 字节数写首尾两个字节所在的块（2 × D3D12_TILED_TYPED_ELEMENT_KINDS 项，有重复）。
 * 下标小于 e 或扣掉 e 之后不小于 count 时回假。 */
bool
d3d12_tiled_typed_buffer_tiles(uint64_t aux, uint32_t e, uint32_t count,
                               uint32_t index,
                               uint32_t tiles[2 * D3D12_TILED_TYPED_ELEMENT_KINDS]);

/* 改写 NIR（见文件头）。ssbo_addr_format 是这次 spirv_to_nir 的 SSBO 地址格式
 * （nir_address_format 的取值），辅助数组按它建描述符的下标与加载。有改动时回真。
 * 签名与 panvk_d3d12.h 的 panvk_d3d12_nir_lower_fn 相同。 */
bool
d3d12_nir_lower_tiled(struct nir_shader *nir, uint32_t ssbo_addr_format);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_NIR_LOWER_TILED_H */
