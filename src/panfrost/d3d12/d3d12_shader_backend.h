/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备后端表的 shader 子表（模块文档 rk3588gpu-win/docs/d3d12/backend/device-mode/ 的
 * "后端表的组织"）：
 * 计算着色器与图形各段的编译与销毁（说明在 d3d12_device.h"设备后端"一段的
 * "着色器一节"与"图形着色器两项"），着色器缓存读回的两项摘要，管线描述
 * （pfnRetrieveShaderComment），两段着色器的接口，着色器序列化两项。共 10 项。
 *
 * 装在主表（d3d12_device_backend.h 的 struct d3d12_device_backend）的 shader 一项
 * 里，调用写法 dev->backend->shader->shader_compile(…)。shader 指针在每一份表里都非空，
 * 可以缺的是子表里的表项：调用方照旧只对表项判空，不判子表指针。PanVK 的实例
 * 是 d3d12_device_panvk.c 的 d3d12_panvk_shader_backend（经主表的
 * d3d12_device_backend_panvk.shader 取，不另给 extern），单测的假子表是
 * tests/d3d12_fake_backend.c 的 fake_shader_backend。
 *
 * 表项的名字、签名与注释按在原表里的先后原样搬来；参数结构与 struct d3d12_device
 * 仍在 d3d12_device.h。表项只在结构末尾追加。
 *
 * 文档：D12-DXIL-HOOK
 */

#ifndef D3D12_SHADER_BACKEND_H
#define D3D12_SHADER_BACKEND_H

#include "d3d12_device.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* shader 子表。装在 struct d3d12_device_backend 的 shader 一项里。 */
struct d3d12_shader_backend {
   /* 着色器一节（计算着色器的编译与销毁）与图形着色器两项（各段一起编译与一起
    * 销毁）的说明在 d3d12_device.h"设备后端"一段；建、拆内部绑定布局两项在主表。 */
   HRESULT (*shader_compile)(struct d3d12_device *dev, const void *spirv,
                             size_t spirv_size, const char *entry_point,
                             uint32_t push_constant_size, void **out_shader,
                             struct d3d12_device_shader_info *out_info);
   void (*shader_destroy)(struct d3d12_device *dev, void *shader);
   HRESULT (*gfx_shader_compile)(
      struct d3d12_device *dev, const void *vertex_spirv,
      size_t vertex_spirv_size, const char *vertex_entry_point,
      const void *task_spirv, size_t task_spirv_size,
      const char *task_entry_point, const void *mesh_spirv,
      size_t mesh_spirv_size, const char *mesh_entry_point,
      const void *hull_spirv, size_t hull_spirv_size,
      const char *hull_entry_point, const void *domain_spirv,
      size_t domain_spirv_size, const char *domain_entry_point,
      const void *geometry_spirv, size_t geometry_spirv_size,
      const char *geometry_entry_point, const void *fragment_spirv,
      size_t fragment_spirv_size, const char *fragment_entry_point,
      uint32_t push_constant_size, uint32_t topology_type,
      uint32_t geometry_patch_vertices,
      const uint32_t *render_target_formats, uint32_t render_target_count,
      uint32_t sample_count, uint32_t forced_sample_count,
      bool alpha_to_coverage_enable, bool wireframe,
      const struct d3d12_so_plan *so,
      const struct d3d12_gfx_view_instancing *vi,
      bool depth_bounds, bool depth_write_enable, uint32_t depth_format,
      const struct panvk_d3d12_gfx_primitive_input *primitive_inputs,
      uint32_t primitive_input_count,
      void **out_vertex_shader, void **out_task_shader,
      void **out_mesh_shader, void **out_hull_shader,
      void **out_domain_shader, void **out_geometry_shader,
      void **out_fragment_shader,
      struct d3d12_device_gfx_shader_info *out_info);
   void (*gfx_shader_destroy)(struct d3d12_device *dev, void *vertex_shader,
                              void *task_shader, void *mesh_shader,
                              void *hull_shader, void *domain_shader,
                              void *geometry_shader, void *fragment_shader);
   /* 读回着色器的摘要两项（，模块文档
    * rk3588gpu-win/docs/d3d12/cache/shader-cache/）：从缓存反序列化交回的 PanVK 着色器对象取回
    * 编译摘要，前端不读 PanVK 的结构。回答与 shader_compile、gfx_shader_compile
    * 交回的摘要同口径：序列化时写进着色器对象的 pan_shader_info 与各变体在反序列
    * 化时都读回，因此命中时能按原值补回管线状态需要的每一项（计算的工作组、共享
    * 内存与二进制字节数；图形的两段二进制与共享内存、有没有片元段、写点大小与写
    * 内存的各位与片元段的五项）。图形一项的 vertex_stores_and_atomics 取内部逻辑
    * 设备当前的启用特性：反序列化已核过编译环境，命中时与编译那一刻相同。
    * 返回码：取到 S_OK；设备或逻辑设备不在、着色器为空、阶段不对、out_info 为空
    * 时 E_FAIL（原因由 PanVK 一侧写出）。实现是 d3d12_shader_panvk.c。 */
   HRESULT (*shader_cache_info)(struct d3d12_device *dev, void *shader,
                                struct d3d12_device_shader_info *out_info);
   /* 图形的读回摘要收七段：顶点与网格恰好给一个，放大只与网格同在，外壳与域同在
    * 或同缺，几何与片元可空。各对象的阶段必须分别是顶点、任务、网格、外壳、域、
    * 几何与片元的那一个，不符时写一行原因（入口、第几个对象、期望与实际的阶段）
    * 并返回 E_FAIL。多段条目命中时七段一次交回；字段的读法与编译入口相同，另补齐
    * stage_mask（顶点管线为 VK_SHADER_STAGE_ALL_GRAPHICS，网格管线为全图形加任务
    * 与网格两位的 0xdf）。 */
   HRESULT (*gfx_shader_cache_info)(
      struct d3d12_device *dev, void *vertex_shader, void *task_shader,
      void *mesh_shader, void *hull_shader, void *domain_shader,
      void *geometry_shader, void *fragment_shader,
      struct d3d12_device_gfx_shader_info *out_info);
   /* 管线一节（模块文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/ 与
    * rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）：取一条建成的管线状态各段的可执行
    * 文件属性、统计与反汇编，交给 pfnRetrieveShaderComment。
    *
    * pipeline 指向前端在栈上建的 struct d3d12_shader_comment_pipeline：段名、各段
    * 的散列与 PanVK 着色器对象（不透明指针，前端只存与传）。后端逐段取这个着色器
    * 对象的可执行文件统计与内部表示（VK_PIPELINE_EXECUTABLE_STATISTIC_KHR 与
    * "Assembly" 一项），经 sink 的三个回调把段名、散列、统计项与反汇编文本交回；
    * sink 的缓冲归前端，后端不分配前端的内存。段表与 sink 只在本次调用期间有效。
    *
    * 返回码：全部段都取到 S_OK；设备或内部逻辑设备不在、某一段的着色器对象为空或
    * 取属性失败 E_FAIL（原因由 PanVK 一侧写出）；内存不足 E_OUTOFMEMORY。实现是
    * d3d12_device_panvk.c 的 d3d12_panvk_pipeline_describe，转给 PanVK 一侧管线一节
    * 的 panvk_d3d12_internal_pipeline_describe。 */
   HRESULT (*pipeline_describe)(struct d3d12_device *dev, void *pipeline,
                                struct d3d12_shader_comment_sink *sink);
   /* 两段着色器的接口（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/ 的"两段的配对"）：
    * 从一对 PanVK 着色器对象（刚编出的或从缓存读回的）取顶点段硬件变体写的一般
    * varying 槽与每槽的分量位宽、片元段读的槽与位宽、片元段的 noperspective
    * 掩码，写进 d3d12_cache_rules.h 的 struct d3d12_cache_stage_interface。建管线
    * 状态存缓存时由它取顶点段的配对记录，两段都命中时由它取接口交给
    * d3d12_cache_pair_check。fragment_shader 可为空（管线状态没有片元段），此时
    * has_pixel 为假、片元一侧全 0。
    *
    * 返回码：取到 S_OK；设备或逻辑设备不在、顶点段为空、阶段不对、out 为空时
    * E_FAIL 并写一行原因（同一原因只写第一次）。实现是 d3d12_shader_panvk.c。 */
   HRESULT (*gfx_shader_pair_interface)(
      struct d3d12_device *dev, void *vertex_shader, void *fragment_shader,
      struct d3d12_cache_stage_interface *out);
   /* 着色器序列化两项（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/ 与
    * rk3588gpu-win/docs/d3d12/cache/pipeline-library/）：着色器缓存的值与管线库的
    * 条目都取这一份字节。前端库（d3d12_shader_cache.c、d3d12_pipeline.c、
    * d3d12_pipeline_gfx.c、d3d12_pipeline_library.c）只经这两项序列化与读回，不点名
    * 调 PanVK 一侧的入口。
    *
    * shader_serialize 把 shader（本表编译入口或 shader_deserialize 交出的对象）序列化
    * 成运行时的字节，追加到 out（已初始化的 blob）的末尾；shader_deserialize 从
    * data/size 读回一个新的着色器对象，经 out_shader 交出（失败时写空），对象归
    * 调用方，用本表的 shader_destroy 或 gfx_shader_destroy 拆。
    *
    * 调用条件：建设备之后、拆逻辑设备之前。返回码：成功 S_OK；设备或内部逻辑设备
    * 不在时 E_FAIL 并写一行原因；参数为空、序列化为 0 字节、字节被截断或改过、编译
    * 环境与这台设备不同时 E_FAIL（PanVK 一侧不打印，原因由调用方按自己的对象写）；
    * 内存不足 E_OUTOFMEMORY。实现是 d3d12_shader_panvk.c 的
    * d3d12_panvk_shader_serialize / _deserialize，转给 panvk_d3d12.h 着色器缓存一节；
    * 单测的假后端转给 d3d12_device_backend_panvk 的同名两项。表项为空（不带 PanVK
    * 的档）时调用方按"没有 PanVK 一侧"处理：查缓存按未命中、存缓存不存。 */
   HRESULT (*shader_serialize)(struct d3d12_device *dev, void *shader,
                               struct blob *out);
   HRESULT (*shader_deserialize)(struct d3d12_device *dev, const void *data,
                                 size_t size, void **out_shader);
};

#ifdef __cplusplus
}
#endif

#endif /* D3D12_SHADER_BACKEND_H */
