/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 按 GPU 架构编译的模板的对外接口（模块文档
 * rk3588gpu-win/docs/d3d12/backend/static-link/）。
 *
 * 与架构有关的代码放 d3d12_vX_*.c：一个源文件按 -DPAN_ARCH=10、12、13 各编一份，
 * 文件里用 d3d12_per_arch() 宏把标识符展开成 d3d12_v10_*、d3d12_v12_*、
 * d3d12_v13_* 三套互不冲突的名字，做法同 PanVK 的 panvk_vX_*.c 与它的
 * panvk_per_arch()（mesa 的 src/panfrost/vulkan/panvk_macros.h）。
 *
 * 本文件给出选表的两步与一张表：
 *   1. d3d12_arch_from_gpu_id()：GPU 号换算成架构号，规则同 panfrost 的
 *      pan_arch()（mesa 的 src/panfrost/model/pan_model.h），PanVK 判架构也用它；
 *   2. d3d12_arch_get()：架构号取函数表，本前端没有编表的架构返回 NULL。
 * 建设备时在建出内核设备之后，按内核报的 GPU 号经这两步选出表，存在设备对象里
 * （d3d12_device.h 的 arch_funcs）。
 *
 * 只有 CSF 的三个架构（v10、v12、v13）编表：本前端只运行需要 CSF 指令流的 GPU，
 * JM 的 v6、v7、v9 与 Midgard 没有对应的表。架构无关的调用方不直接引用带架构
 * 后缀的名字，一律经 d3d12_arch_get() 取表。
 *
 * 文档：D12-PVK-LINK
 */

#ifndef D3D12_ARCH_H
#define D3D12_ARCH_H

#include <stdbool.h>
#include <stdint.h>

#include "panfrost/model/pan_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 本前端编出函数表的架构号，取值就是 PanVK 的 PAN_ARCH。 */
#define D3D12_ARCH_V10 10
#define D3D12_ARCH_V12 12
#define D3D12_ARCH_V13 13

/* 一个架构的函数表。表里的项按架构各实现一份。缓冲描述符的编码在
 * d3d12_vX_views.c，采样器的在 d3d12_vX_sampler.c，表在 d3d12_vX_arch.c 里
 * 填。架构无关的调用方经 d3d12_arch_get() 取表，不引用带架构后缀的名字。
 *
 * out 指向一条硬件描述符，长度是 D3D12_BIND_HW_DESCRIPTOR_BYTES（32）。
 * pipe_format 的取值是 util/format/u_formats.h 里的 enum pipe_format。 */

/* 采样器参数（d3d12_sampler_rules.h 的 struct d3d12_sampler_params）。表里
 * 只存指针，本文件不引入 DDI 头；需要其定义的调用方各自包含规则头。 */
struct d3d12_sampler_params;

struct d3d12_arch_funcs {
   /* 架构号，与 PAN_ARCH 相同。 */
   unsigned arch;
   /* 架构名，例如 "v10"。 */
   const char *(*name)(void);
   /* 缓冲描述符：地址与字节数。CBV、原始缓冲、结构化缓冲与辅助数组的
    * SSBO 描述符用它。字节数是 32 位；v12、v13 的 Size hi 保持 0。 */
   void (*pack_buffer)(uint64_t address, uint32_t size, void *out);
   /* 空描述符。32 字节全为 0。 */
   void (*pack_null)(void *out);
   /* 类型化缓冲。elements 是元素个数。字节数、步长与格式由该架构的
    * pan_buffer_texture_emit 写入。 */
   void (*pack_texel_buffer)(unsigned pipe_format, uint64_t address,
                             uint32_t elements, void *out);
   /* pipe 格式能否做 texel 缓冲。能则返回 true。 */
   bool (*texel_buffer_format_supported)(unsigned pipe_format);
   /* 采样器描述符：过滤、寻址、比较、归约、各向异性、LOD 与边框色。
    * params 是 d3d12_sampler_rules.h 的 struct d3d12_sampler_params。 */
   void (*pack_sampler)(const struct d3d12_sampler_params *params, void *out);
};

/* 带架构后缀的标识符：d3d12_arch_name(arch_funcs, v10) 是
 * d3d12_v10_arch_funcs。 */
#define d3d12_arch_name(name, version) d3d12_##version##_##name

/* 每个架构各编一份 d3d12_vX_arch.c，用 PAN_ARCH 决定后缀。其余取值在预编译期
 * 报错：编出表来的架构必须在这里有一支，否则取表时会漏掉它。 */
#ifdef PAN_ARCH
#if PAN_ARCH == 10
#define d3d12_per_arch(name) d3d12_arch_name(name, v10)
#define D3D12_ARCH_VERSION "v10"
#elif PAN_ARCH == 12
#define d3d12_per_arch(name) d3d12_arch_name(name, v12)
#define D3D12_ARCH_VERSION "v12"
#elif PAN_ARCH == 13
#define d3d12_per_arch(name) d3d12_arch_name(name, v13)
#define D3D12_ARCH_VERSION "v13"
#else
#error "d3d12: only the CSF architectures 10, 12 and 13 have a per-arch file"
#endif

/* 定义在 d3d12_vX_views.c。只在按架构编译的文件里可见。 */
void d3d12_per_arch(pack_buffer)(uint64_t address, uint32_t size, void *out);
void d3d12_per_arch(pack_null)(void *out);
void d3d12_per_arch(pack_texel_buffer)(unsigned pipe_format, uint64_t address,
                                      uint32_t elements, void *out);
bool d3d12_per_arch(texel_buffer_format_supported)(unsigned pipe_format);
/* 定义在 d3d12_vX_sampler.c。只在按架构编译的文件里可见。 */
void d3d12_per_arch(pack_sampler)(const struct d3d12_sampler_params *params,
                                  void *out);
#endif

/* 三个架构各一份，定义在 d3d12_vX_arch.c 里。 */
extern const struct d3d12_arch_funcs d3d12_v10_arch_funcs;
#ifndef PAN_D3D12_V10_ONLY
extern const struct d3d12_arch_funcs d3d12_v12_arch_funcs;
extern const struct d3d12_arch_funcs d3d12_v13_arch_funcs;
#endif

/* 架构号取函数表；本前端没有编表的架构返回 NULL，由调用方写原因。 */
static inline const struct d3d12_arch_funcs *
d3d12_arch_get(unsigned arch)
{
   switch (arch) {
   case D3D12_ARCH_V10:
      return &d3d12_v10_arch_funcs;
#ifndef PAN_D3D12_V10_ONLY
   case D3D12_ARCH_V12:
      return &d3d12_v12_arch_funcs;
   case D3D12_ARCH_V13:
      return &d3d12_v13_arch_funcs;
#endif
   default:
      return NULL;
   }
}

/* GPU 号换算成架构号。规则与 pan_arch() 相同：Bifrost 与 Valhall 起，GPU 号的
 * 高 4 位就是架构号；Midgard 的 0x600、0x620、0x720 算 v4，0x750、0x820、
 * 0x830、0x860、0x880 算 v5。 */
static inline unsigned
d3d12_arch_from_gpu_id(uint32_t gpu_id)
{
   return pan_arch(gpu_id);
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_ARCH_H */
