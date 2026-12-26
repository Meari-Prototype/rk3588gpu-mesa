/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 描述符绑定的布局常量（模块文档 rk3588gpu-win/docs/d3d12/binding/descriptor-heaps/
 * 与 rk3588gpu-win/docs/d3d12/shaders/resource-lowering/、rk3588gpu-win/docs/d3d12/
 * gfx-shaders/gfx-lowering/）。
 *
 * 只有宏：四套描述符集的套号、两个着色器可见堆的上限、硬件描述符字节数，以及
 * 辅助数组每个下标的字节位置。资源绑定头包含本文件，名字与取值仍由使用方按
 * 原名引用。不包含其它头。
 *
 * 文档：D12-BIND-DHEAP
 */

#ifndef D3D12_BIND_LAYOUT_H
#define D3D12_BIND_LAYOUT_H

/* 辅助数组：第 2 套 0 号绑定，与第 0 套的堆同下标的一个 SSBO。每个下标的
 * 32 字节分四段，段内按 8 字节一对的 32 位字排。翻译库的两个选项以 8 字节为
 * 单位（它把这个 SSBO 声明成 uvec2 的数组）：BINDLESS_OFFSET_BUFFER_LAYOUT 的
 * stride 是下标跨过几个 8 字节、typed_offset 是类型化缓冲那一对在段内的序号，
 * PHYSICAL_ADDRESS_DESCRIPTOR_INDEXING 的 element_stride 与 element_offset
 * 同样以下标为单位定位计数器地址那一对。d3d12_shader_dxil.c 按这里的定义给
 * 翻译库设选项，取值必须与 design.md 的"辅助数组"一节一致。 */
#define D3D12_DXIL_BINDING_AUX_SET 2
#define D3D12_DXIL_BINDING_AUX_BINDING 0
/* 翻译库两个选项的单位：辅助数组里一对 32 位字。 */
#define D3D12_DXIL_BINDING_AUX_UNIT_BYTES 8
#define D3D12_DXIL_BINDING_AUX_SLOT_BYTES 32
#define D3D12_DXIL_BINDING_AUX_RAW_OFFSET 0
#define D3D12_DXIL_BINDING_AUX_TYPED_OFFSET 8
#define D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS 16
/* 加速结构 SRV 的 64 位地址与 UAV 计数器地址是同一格（别名，不是另一段）：
 * 加速结构 SRV 没有计数器、也不带驻留表（它不指向资源，只有一份裸地址），一个
 * 下标不会同时是两者。翻译库读加速结构地址用的是计数器地址同一对选项
 * （PHYSICAL_ADDRESS_DESCRIPTOR_INDEXING 的 element_stride 与 element_offset）。 */
#define D3D12_DXIL_BINDING_AUX_RTAS_ADDRESS \
   D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS
/* 换算出两个选项的取值：偏移数组的 untyped_offset、typed_offset 与 stride，
 * 计数器地址的 element_stride 与 element_offset。 */
#define D3D12_DXIL_BINDING_AUX_LAYOUT_UNTYPED \
   (D3D12_DXIL_BINDING_AUX_RAW_OFFSET / D3D12_DXIL_BINDING_AUX_UNIT_BYTES)
#define D3D12_DXIL_BINDING_AUX_LAYOUT_TYPED \
   (D3D12_DXIL_BINDING_AUX_TYPED_OFFSET / D3D12_DXIL_BINDING_AUX_UNIT_BYTES)
#define D3D12_DXIL_BINDING_AUX_LAYOUT_STRIDE \
   (D3D12_DXIL_BINDING_AUX_SLOT_BYTES / D3D12_DXIL_BINDING_AUX_UNIT_BYTES)
#define D3D12_DXIL_BINDING_AUX_LAYOUT_COUNTER \
   (D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS / D3D12_DXIL_BINDING_AUX_UNIT_BYTES)
#define D3D12_DXIL_BINDING_AUX_LAYOUT_RTAS \
   (D3D12_DXIL_BINDING_AUX_RTAS_ADDRESS / D3D12_DXIL_BINDING_AUX_UNIT_BYTES)

/* 保留资源的驻留表（表的格式见 d3d12_tile_residency.h）。每个视图在辅助数组里有
 * 8 字节的驻留取值，编码分纹理视图与缓冲视图两种，都写在 d3d12_tile_residency.h
 * 文件头的"辅助数组里的取值"与 D3D12_TILE_RESIDENCY_AUX_*、
 * D3D12_TILE_RESIDENCY_BUFFER_AUX_* 宏；不是保留资源时整 8 字节为 0。三类视图各
 * 放在自己不被翻译库读取的那 8 字节里：
 * - 纹理视图（SRV、UAV）：0～7 字节，纹理视图的编码（表地址 | 起始 mip | 起始
 *   切片 << 4）。纹理不建偏移数组，翻译库不读辅助数组的任何字节
 *   （dxil_converter.cpp 的 get_ssbo_offset_buffer_id 对非缓冲种类直接返回）。
 * - 原始与结构化缓冲视图：8～15 字节，缓冲视图的编码（起点余数 | 起点块号 |
 *   表地址 >> 16）。这两种按 untyped_offset 读 0～7 字节，不读类型化那一对
 *   （dxil_resources.cpp 的 build_load_buffer_offset 按存储类别与种类二选一）。
 * - 类型化缓冲视图：0～7 字节，缓冲视图的编码。这一种按 typed_offset 读 8～15
 *   字节，不读原始那一对。
 * 16～23 字节的计数器地址只有带计数器的缓冲 UAV 写，加速结构 SRV 的 64 位地址
 * （D3D12_DXIL_BINDING_AUX_RTAS_ADDRESS，同一格的别名）也在这 8 字节里，两者都
 * 与三处不重叠。着色器降级以 8 字节为单位定位，取值是下面三个
 * *_LAYOUT_RESIDENCY_*（与翻译库两个选项同一单位）。 */
#define D3D12_DXIL_BINDING_AUX_TEXTURE_RESIDENCY 0
#define D3D12_DXIL_BINDING_AUX_RAW_RESIDENCY 8
#define D3D12_DXIL_BINDING_AUX_TYPED_RESIDENCY 0
#define D3D12_DXIL_BINDING_AUX_LAYOUT_RESIDENCY_TEXTURE \
   (D3D12_DXIL_BINDING_AUX_TEXTURE_RESIDENCY / D3D12_DXIL_BINDING_AUX_UNIT_BYTES)
#define D3D12_DXIL_BINDING_AUX_LAYOUT_RESIDENCY_RAW \
   (D3D12_DXIL_BINDING_AUX_RAW_RESIDENCY / D3D12_DXIL_BINDING_AUX_UNIT_BYTES)
#define D3D12_DXIL_BINDING_AUX_LAYOUT_RESIDENCY_TYPED \
   (D3D12_DXIL_BINDING_AUX_TYPED_RESIDENCY / D3D12_DXIL_BINDING_AUX_UNIT_BYTES)

/* 四套描述符集的套号。第 2 套与 D3D12_DXIL_BINDING_AUX_SET 是同一个数，数值
 * 只写在那个宏上。第 3 套是当前根签名的静态采样器集合：每个根签名一套，随根
 * 签名建拆，根签名没有静态采样器时为空。绑定 i 就是根签名里第 i 个静态采样器
 * （声明次序，从 0 起），着色器把静态采样器按序号直接映射到绑定号，不用堆；
 * 布局的绑定个数与根签名的静态采样器上限相同（2032，d3d12_root_signature.h 的
 * D3D12_RSIG_MAX_STATIC_SAMPLERS），每个绑定 1 个采样器、不带 UPDATE_AFTER_BIND，
 * 布局在 PanVK 一侧建（panvk_d3d12_shader.c）。 */
#define D3D12_BIND_SET_CBV_SRV_UAV 0
#define D3D12_BIND_SET_SAMPLER 1
#define D3D12_BIND_SET_AUX D3D12_DXIL_BINDING_AUX_SET
#define D3D12_BIND_SET_STATIC_SAMPLERS 3

/* 着色器可见堆的个数上限。三处用同一组数：内部绑定布局前两套的个数
 * （src/panfrost/vulkan/panvk_d3d12_shader.c）、建描述符堆的校验
 * （d3d12_descriptor_heap_rules.h）、能力 1082 的回答（d3d12_caps.c）。CPU 侧堆
 * 不受这些数限制。PanVK 一侧不包含本头，在 panvk_d3d12.h 另有同值的
 * PANVK_D3D12_MAX_SHADER_VISIBLE_VIEWS 与 PANVK_D3D12_MAX_SHADER_VISIBLE_SAMPLERS
 * （布局前两套的个数用它们），两组相等由 d3d12_shader_panvk.c 的 static_assert
 * 在编译期核对。
 * - 视图 1000000：同 d3d12.h 的
 *   D3D12_MAX_SHADER_VISIBLE_DESCRIPTOR_HEAP_SIZE_TIER_1。
 * - 采样器 4080：d3d12.h 的 D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE（2048）
 *   加根签名的静态采样器个数上限（2032）。运行时在功能等级 11_0 及以上要求
 *   1082 的 MaxSamplerDescriptorHeapSize 不小于 4000，否则建设备回
 *   DXGI_ERROR_DRIVER_INTERNAL_ERROR（0x887A0020，d3d12_caps.c 的
 *   caps_options_0102）。硬件每套的
 *   采样器描述符上限是 2^24，PanVK 每套报 2^20
 *   （panvk_descriptor_set_layout.h 的 MAX_PER_SET_SAMPLERS）。
 * - 根签名带静态采样器时的采样器堆 2048：1082 的
 *   MaxSamplerDescriptorHeapSizeWithStaticSamplers，运行时的下限也是 2048。 */
#define D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS 1000000u
#define D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS 4080u
#define D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS_WITH_STATIC 2048u

/* 一条硬件描述符的字节数。Valhall 的 Buffer 描述符是 32 字节；辅助数组每个
 * 下标也是 32 字节（D3D12_DXIL_BINDING_AUX_SLOT_BYTES），两处相等，各有各的名字。 */
#define D3D12_BIND_HW_DESCRIPTOR_BYTES 32u

#endif /* D3D12_BIND_LAYOUT_H */
