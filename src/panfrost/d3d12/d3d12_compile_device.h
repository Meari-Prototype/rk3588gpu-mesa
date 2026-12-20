/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CACH-SHC
 */

/* 不连适配器的编译设备（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/ 的"编译设备"）。
 *
 * 编译器插件必须能在没有适配器的机器上编译：云编译机只有处理器，
 * 没有显示栈，也没有运行时的回调表。本文件给出这样一台前端设备：kmod 设备建在
 * pan_wddm_offline.h 的离线传输上，内部 PanVK 实例、物理设备与逻辑设备与用户态
 * 驱动走同一组入口、启用同一份特性，前端设备对象与用户态驱动的设备对象是同一个
 * 结构（struct d3d12_device），只是没有运行时句柄与运行时回调。
 *
 * 能用的入口（前端设备核心表里可调的部分）：
 *   - 建根签名：pfnCalcPrivateRootSignatureSize / pfnCreateRootSignature /
 *     pfnDestroyRootSignature。
 *   - 建着色器：pfnCalcPrivateShaderSize 与五个 pfnCreateXxxShader 入口、
 *     pfnDestroyShader。
 *   - 建三种图形状态对象与输入布局：六对计算大小与建立、销毁入口。
 *   - 建、拆管线状态：pfnCalcPrivatePipelineStateSize / pfnCreatePipelineState /
 *     pfnDestroyPipelineState（计算与图形两条路径）。
 *   - 查能力：d3d12_compile_device_get_caps，与用户态驱动的 pfnGetCaps 是同一个
 *     回答函数，输入取离线传输的参数。
 * 不能用的入口：其余需要运行时回调或内核往返的入口（运行时堆与资源的建立、
 * 队列、提交、同步、驻留、呈现、显示）。它们要么没有回调可调、要么需要 VidMm，
 * 调用会返回失败并在日志写出原因。
 *
 * 没有运行时回调的处理：
 *   - hRTDevice 为空，核心层回调表除前端建内嵌堆要用的两项外全 0。本文件给设备
 *     一份自己的主机分配器（pfnAllocateCb、pfnDeallocateCb 指向本模块的函数，后端
 *     表的内存四项换成访问同一张表的函数）：前端建根签名时的静态采样器集合是一块
 *     内嵌堆，正常路径要 VidMm 的分配，编译设备没有，这块内存改在主机上分配，GPU
 *     地址取一个固定的假地址。编译只读描述符的编码与布局，不读这块内存的内容，
 *     也不执行 GPU 工作。
 *   - 需报错的地方按"没有 pfnSetErrorCb"写一行原因并交回失败码（建管线状态的入口
 *     有返回值；建着色器与建状态对象没有返回值，只能写日志），不调空指针。
 *   - 着色器缓存视为未启用：设备对象的 shader_cache_enabled 为假，查缓存与存
 *     缓存都不调回调，编译仍然进行。
 *   - 其余要运行时回调或内核往返的入口（堆与资源的建立、队列、提交、同步、驻留、
 *     呈现、显示）没有可调的回调，按失败处理并写原因。
 *
 * 编译出的二进制与能力回答要与开发板参数下的用户态驱动逐字节相同：设备参数只
 * 取离线传输的常量（与 tests/d3d12_fake_kmod.c 的 DEV_QUERY 应答逐字段相同），
 * 内部设备的启用特性取 panvk_d3d12_internal_enabled_features 的交集，前端设备上
 * 的着色器能力与用户态驱动建设备时一样，由后端表的 shader_caps 一项取一次判定。
 */

#ifndef D3D12_COMPILE_DEVICE_H
#define D3D12_COMPILE_DEVICE_H

#include <stdint.h>

#include "d3d12_cache_rules.h"
#include "d3d12_device.h"

/* 编译器的管线状态参数 D3D12DDIARG_COMPILER_COMPILE_PIPELINE_STATE：正式插件头的
 * C 兼容处理与插件同用一份（plugin/d3d12_plugin_ddi.h）。 */
#include "plugin/d3d12_plugin_ddi.h"

#include "lib/kmod/pan_wddm_offline.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 一台编译设备。内部对象不透明：调用方只经本文件的入口使用它。 */
struct d3d12_compile_device;

/* 建一台编译设备：离线传输、kmod 设备、内部 PanVK 实例、物理设备与逻辑设备、
 * 四套内部绑定布局与前端设备对象。props 为空时用 Mali-G610 的参数（T12 的
 * pan_wddm_offline_props_g610）。
 *
 * 失败时按建立的逆序拆掉已建成的部分，写一行原因（哪一步、返回码），*out 置空。
 * 成功时 *out 交出设备，用 d3d12_compile_device_destroy 拆。
 *
 * 内部设备的启用特性取 panvk_d3d12_internal_logical_device_create 的交集，与
 * 用户态驱动的内部设备同一个函数。特性名单里有两项（几何着色器、细分与填充
 * 模式一组）由 PanVK 按进程的 RK_VK_GS 决定，同一个进程里建出的编译设备与用户态
 * 设备取到同一份取值；跨机器使用时两台机器的 RK_VK_GS 必须相同。
 *
 * 返回 S_OK；out 为空时返回 E_INVALIDARG，设备结构或离线传输分配失败时返回
 * E_OUTOFMEMORY。其余各步失败统一返回 E_FAIL：kmod 设备、后端建立的五步（内部
 * 实例、物理设备、逻辑设备、零顶点缓冲与绑定布局）与架构函数表。真实的 HRESULT 写在原因行
 * 里，后端五步的失败由 d3d12_panvk_device_create_with_preset 那一行写出。 */
HRESULT
d3d12_compile_device_create(const struct pan_wddm_offline_props *props,
                            struct d3d12_compile_device **out);

/* 拆一台编译设备：内部绑定布局、逻辑设备、物理设备（含它采用的 kmod 设备）、
 * 实例、离线传输，次序与建立相反；最后写一行离线传输未归还的分配数（应为 0）。
 * dev 为空时什么也不做。 */
void
d3d12_compile_device_destroy(struct d3d12_compile_device *dev);

/* 查能力，与用户态驱动的 pfnGetCaps 走同一个回答函数 d3d12_caps_get：输入是
 * 建立设备时读下的开关快照，其中的适配器硬件事实取离线传输的 GPU 号与着色核
 * 掩码。pCaps 为空、类型不在回答表里或 DataSize 不对时，返回码与原因行与用户态
 * 驱动相同。dev 为空时写一行原因并返回 E_INVALIDARG。 */
HRESULT
d3d12_compile_device_get_caps(struct d3d12_compile_device *dev,
                              const D3D12DDIARG_GETCAPS *pCaps);

/* 前端设备对象：调用方把它的地址放进 D3D12DDI_HDEVICE.pDrvPrivate 之后，即可调
 * 上面"能用的入口"里的设备核心表项。字段只读。dev 为空时返回 NULL。 */
struct d3d12_device *
d3d12_compile_device_device(struct d3d12_compile_device *dev);

/* ---- 由编译器交来的管线状态参数建出管线状态，交出每阶段的键与值 ------------ */

/* 一个阶段的键与目标代码。stage 取 enum d3d12_gfx_shader_stage；计算着色器没有
 * 变体键，记 D3D12_CACHE_STAGE_NONE（0xFF）。key 是与用户态驱动 pfnCreatePipelineState
 * 拼出的同一份键（d3d12_cache_rules.h 的 1884 字节），用户态驱动按它在运行时的
 * 缓存里取值。object_code 是该阶段的 PanVK 序列化字节，不带条目头，与 0118 版的
 * 目标代码值逐字节相同；缓冲由本模块分配，用 d3d12_compile_device_stages_finish
 * 归还。compiler_version 是元数据值末尾的编译器版本（d3d12_asd 的四段数）。
 * pair 是写进元数据条目头的配对记录：顶点段取 d3d12_pipeline_gfx_get_vertex_pair_record
 * （与用户态驱动存缓存时同一个函数，种类 DYNAMIC 或 FIXED 与固化的 noperspective
 * 掩码），像素段与计算着色器为种类 D3D12_CACHE_PAIR_NONE、掩码 0。 */
struct d3d12_compile_device_stage {
   unsigned stage;
   struct d3d12_cache_key key;
   unsigned char *object_code;
   size_t object_code_size;
   uint64_t compiler_version;
   struct d3d12_cache_pair_record pair;
};

/* 一次编译取出的阶段。计算管线状态一段；图形管线状态取顶点段，应用给了像素着色器
 * （且没有被流输出丢弃）时再取像素段，按阶段号升序（像素 0 在前，顶点 1 在后）。
 * 深度范围测试补的那份只有序言的片元段没有键，不取。几何、外壳与域三段不单独
 * 取：它们的二进制与顶点、像素段链接在一起编出，键也只在顶点与像素两段里。
 * 网格管线状态不取任何阶段：has_mesh 时阶段数为 0、stages_cacheable 为假，插件
 * 不为它存段条目。 */
#define D3D12_COMPILE_DEVICE_MAX_STAGES 2u

/* 后五项取自建出的那条管线状态（d3d12_pipeline_gfx_get_info），与用户态驱动建
 * 同一条管线状态时判定不查不存缓存的五项是同一份取值：几何段、外壳与域段、流输出
 * 表项、视图实例化与"深度范围测试而应用没有像素着色器、补了只有序言的片元段"。
 * stages_cacheable 是 d3d12_cache_pso_stages_cacheable 对这五项的回答；为假时
 * 各段的键与值仍然交出，调用方（编译器插件）不应按段存它们。计算管线状态五项
 * 全假、stages_cacheable 为真。 */
struct d3d12_compile_device_stages {
   unsigned count;
   struct d3d12_compile_device_stage stage[D3D12_COMPILE_DEVICE_MAX_STAGES];
   bool has_geometry;
   bool has_tessellation;
   bool has_stream_output;
   bool view_instancing;
   bool depth_bounds_empty_pixel;
   bool stages_cacheable;
};

/* 按编译器交来的参数在本设备的内部逻辑设备上建出整条管线状态，再交出每阶段的键
 * 与序列化字节。
 *
 * 建的对象与用户态驱动 pfnCreatePipelineState 的同一组：根签名、各阶段着色器、
 * 图形管线的混合、深度模板、光栅器三类状态对象与输入布局，最后是管线状态。对象
 * 就地建在本模块从进程堆上取得的私有内存里，返回前按建成的逆序全部拆掉，设备上
 * 不留半个对象。
 *
 * 参数：args 按正式插件头的语义读——每个阶段带 pShaderCode（DXIL 容器）、
 * ShaderCodeHash、IO 签名与 Flags，根签名、混合、光栅器、深度模板与元素布局各是
 * 值结构。网格与放大着色器本驱动没有通路，出现时返回 E_NOTIMPL。计算与图形两类
 * 着色器同时出现、都没有、根签名为空、外壳与域只给一段时返回 E_INVALIDARG。
 *
 * 返回：成功时 S_OK，*out 带 1～2 个阶段（count 与次序见上）。args 或 out 为空时
 * 返回 E_INVALIDARG。建对象失败时回前端入口给出的码（E_INVALIDARG、E_NOTIMPL 或
 * E_OUTOFMEMORY），统一归成 E_FAIL 之前的这几种，并写一行原因（哪个阶段、哪一步
 * 与前端写的字段）。序列化失败、目标代码为 0 字节或取不到顶点段的配对记录时
 * 返回 E_FAIL 并写原因。
 *
 * 成功之后调用方用 d3d12_compile_device_stages_finish 归还各阶段的缓冲。 */
HRESULT
d3d12_compile_device_compile(struct d3d12_compile_device *dev,
                             const D3D12DDIARG_COMPILER_COMPILE_PIPELINE_STATE *args,
                             struct d3d12_compile_device_stages *out);

/* 归还 d3d12_compile_device_compile 给出的各阶段缓冲，count 与各项清零。stages
 * 为空时什么也不做。 */
void
d3d12_compile_device_stages_finish(struct d3d12_compile_device_stages *stages);

/* 只供单测（框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）：最近
 * 一次 d3d12_compile_device_destroy 在拆掉 kmod 设备之后读到的离线传输未归还
 * 分配数。0 表示设备建出的分配全部收回。驱动不使用。 */
uint32_t
d3d12_compile_device_last_outstanding_for_test(void);

/* 只供单测（框架约定同上）：前端主机分配器当前仍登记的表项数与总字节数。这份
 * 登记表供前端建根签名的静态采样器集合（内嵌堆）使用，两个数都为 0 表示这块主机
 * 内存全部收回。指针为空的一项不写。驱动不使用。 */
void
d3d12_compile_device_host_allocations_for_test(uint32_t *out_entries,
                                               uint64_t *out_bytes);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_COMPILE_DEVICE_H */
