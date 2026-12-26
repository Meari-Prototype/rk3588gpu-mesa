/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 文档：D12-PVK-DEV
 *
 * 设备后端表的 PanVK 一侧（d3d12_device_backend_panvk）的公共头：后端表各项
 * 函数的原型、VkResult 到 HRESULT 的折算、"设备与内部逻辑设备都在"的检查、
 * 前端不透明指针与 Vulkan 非分派句柄之间的换算、间接执行补丁描述的换算，以及
 * pipe 格式到 VkFormat 的换算。
 *
 * 包含方：d3d12_device_panvk.c（填后端表）与实现各项的 *_panvk.c。定义文件包含
 * 本头之后，定义与原型的签名不一致时编译失败；后端表的成员类型与原型不一致时，
 * d3d12_device_panvk.c 的初始化同样编译失败。因此后端表某一项改签名时，只改
 * 那一项所在的表头（主表 d3d12_device_backend.h 或五个子表头之一）的成员、本头的
 * 原型与定义三处，编译器核对三处是否一致。
 *
 * 本头只给 libd3d12_panvk_dev 那一份静态库用（src/panfrost/d3d12/meson.build）：
 * 它引 PanVK 的接口头与 Vulkan 头，设备模块与不带 PanVK 的单测不包含它。
 */

#ifndef D3D12_PANVK_BACKEND_H
#define D3D12_PANVK_BACKEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "d3d12_device.h"
#include "d3d12_format.h"
#include "d3d12_log.h"
#include "d3d12_panvk_layouts.h"

/* PanVK 一侧的入口与 Vulkan 类型（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）。 */
#include "panvk_d3d12.h"

#include "vk_format.h"

/* ---- 返回码折算 ------------------------------------------------------------ */

/* VkResult 折算成 HRESULT：VK_SUCCESS 折算成 S_OK，两种内存不足
 * （VK_ERROR_OUT_OF_HOST_MEMORY、VK_ERROR_OUT_OF_DEVICE_MEMORY）折算成
 * E_OUTOFMEMORY，其余失败折算成 E_FAIL。失败的原因（对象、字段与取值）由 PanVK
 * 一侧写出，调用方不重复写原因，只写步名与折算后的返回码。后端各项只用这一份
 * 折算。 */
static inline HRESULT
d3d12_panvk_hr(VkResult result)
{
   if (result == VK_SUCCESS)
      return S_OK;

   return result == VK_ERROR_OUT_OF_HOST_MEMORY ||
                result == VK_ERROR_OUT_OF_DEVICE_MEMORY
             ? E_OUTOFMEMORY
             : E_FAIL;
}

/* ---- 设备检查 -------------------------------------------------------------- */

/* 后端各项的第一道检查：设备对象与内部逻辑设备都在。前端在建设备之后、拆内部
 * 逻辑设备之前调用后端各项，正常路径上两个指针都非空。为空时写出入口名、两个
 * 指针的取值与返回码，返回假，调用方随即返回 E_FAIL（没有返回值的项直接返回）。
 *
 * entry 是调用方的函数名：日志的去重按"调用点 + 原因"计数，调用点取 entry，
 * 因此每个入口的这一类拒绝各写第一次，此后只计数。调用方经下面的宏使用，不直接
 * 调本函数。 */
static inline bool
d3d12_panvk_has_device(const struct d3d12_device *dev, const char *entry)
{
   if (dev != NULL && dev->logical_device != NULL)
      return true;

   d3d12_log_once(entry, "no logical device",
                  "%s: cannot use the internal PanVK device: dev is %p, "
                  "logical device is %p, return E_FAIL (0x80004005)",
                  entry, (const void *)dev,
                  dev != NULL ? (const void *)dev->logical_device : NULL);
   return false;
}

/* 在入口函数里写 if (!D3D12_PANVK_HAS_DEVICE(dev)) return E_FAIL;。日志行的
 * 入口名与去重的调用点都取展开处的 __func__。 */
#define D3D12_PANVK_HAS_DEVICE(dev) d3d12_panvk_has_device((dev), __func__)

/* ---- 句柄换算 -------------------------------------------------------------- */

/* 前端按 void * 存与传 PanVK 的非分派句柄（VkDeviceMemory、VkBuffer、VkImage、
 * VkImageView、VkDescriptorSet）。64 位目标上这些句柄是指针，32 位目标上
 * VK_USE_64_BIT_PTR_DEFINES 为 0，句柄是 uint64_t（vulkan_core.h 的
 * VK_DEFINE_NON_DISPATCHABLE_HANDLE）。
 * 指针与整数之间的隐式转换在 C 中违反约束（clang 的 -Wint-conversion 默认是
 * 错误），因此两个方向一律经 uintptr_t 显式换算。PanVK 的句柄由对象指针经
 * uintptr_t 转成（vk_object.h 的 VK_DEFINE_NONDISP_HANDLE_CASTS），32 位目标上
 * 高 32 位为 0，换回 void * 不丢信息。
 *
 * 句柄数组不能整块强转：32 位目标上 void * 是 4 字节而句柄是 8 字节，数组要逐个
 * 换算到局部的句柄数组（见 d3d12_draw_panvk.c 的绑顶点缓冲与 d3d12_bind_panvk.c
 * 的绑集合）。 */
#define D3D12_PANVK_TO_VK(type, ptr) ((type)(uintptr_t)(ptr))
#define D3D12_PANVK_FROM_VK(handle) ((void *)(uintptr_t)(handle))

/* ---- 补丁描述的换算 -------------------------------------------------------- */

/* 补丁项由前端填（d3d12_device.h 的 struct d3d12_istat_op）、由 PanVK 按同布局读
 * （panvk_d3d12_core.h 的 struct panvk_d3d12_istat_op，经 panvk_d3d12.h 包含）：
 * 下面换算补丁描述时把指向补丁项数组的指针直接转型。字段错开一格就会写错推常量或顶点槽，因此在编译期逐字段钉住；
 * 两边的头改了一处而没改另一处时编译失败。四个字段都是 32 位整数，与指针的宽度
 * 无关，各个目标上都成立。 */
#define D3D12_ISTAT_ASSERT_OP_FIELD(field)                                     \
   _Static_assert(offsetof(struct d3d12_istat_op, field) ==                    \
                     offsetof(struct panvk_d3d12_istat_op, field),             \
                  "istat op " #field " is at the same offset");                \
   _Static_assert(sizeof(((const struct d3d12_istat_op *)0)->field) ==         \
                     sizeof(((const struct panvk_d3d12_istat_op *)0)->field),  \
                  "istat op " #field " has the same width")

D3D12_ISTAT_ASSERT_OP_FIELD(kind);
D3D12_ISTAT_ASSERT_OP_FIELD(src_offset);
D3D12_ISTAT_ASSERT_OP_FIELD(dst);
D3D12_ISTAT_ASSERT_OP_FIELD(reserved);
_Static_assert(sizeof(struct d3d12_istat_op) ==
                  sizeof(struct panvk_d3d12_istat_op),
               "the istat op has the same size");

#undef D3D12_ISTAT_ASSERT_OP_FIELD

/* 两份补丁描述都以 zero_formats 结尾，其后没有别的字段，也没有填充字节。一侧在
 * 末尾追加字段时，这里的断言使编译失败，提醒在 d3d12_panvk_istat_desc 里补上该
 * 字段的赋值：没有赋值时，PanVK 一侧收到的该字段是 0。
 * 限制：断言只接得住末尾追加。字段插在 zero_formats 之前时，zero_formats 仍是
 * 最后一个字段，断言仍然成立，编译器不提醒；这时仍要在换算里补上赋值。 */
#define D3D12_ISTAT_ASSERT_DESC_ENDS_WITH_ZERO_FORMATS(type)                   \
   _Static_assert(offsetof(type, zero_formats) +                               \
                     sizeof(((const type *)0)->zero_formats) ==                \
                  sizeof(type),                                                \
                  "the istat desc ends with zero_formats: a field appended "   \
                  "to it or to the other copy must also be converted in "      \
                  "d3d12_panvk_istat_desc")

D3D12_ISTAT_ASSERT_DESC_ENDS_WITH_ZERO_FORMATS(struct d3d12_istat_desc);
D3D12_ISTAT_ASSERT_DESC_ENDS_WITH_ZERO_FORMATS(struct panvk_d3d12_istat_desc);

#undef D3D12_ISTAT_ASSERT_DESC_ENDS_WITH_ZERO_FORMATS

/* 前端的补丁描述（struct d3d12_istat_desc）换成 PanVK 的一侧（struct
 * panvk_d3d12_istat_desc）。绘制与派发两项转接（d3d12_draw_panvk.c 的
 * d3d12_panvk_cmd_draw_indirect_state、d3d12_cmd_panvk.c 的
 * d3d12_panvk_cmd_dispatch_indirect_state）都只用这一个函数。
 *
 * 两份描述不要求布局相同，逐字段赋值：前端把缓冲句柄按不透明指针（void *）存，
 * PanVK 一侧是 VkBuffer。64 位目标上两者同宽；32 位目标上指针是 4 字节而 VkBuffer
 * 是 8 字节，其后的字段随之错位，整体大小也不同（上面的句柄换算一节）。因此描述
 * 不设布局断言：每个字段在这里按字段名赋值，一侧删去或改名一个字段时编译失败。
 * 一侧新增字段时在这里补上赋值：追加在末尾时上面的断言使编译失败，插在两个已有
 * 字段之间时编译器不提醒。
 * 仍然按字节共用的只有 ops 指向的补丁项数组，同布局由上面的断言核对，指针直接
 * 转型。zero_formats 逐元素拷贝，两边项数相同由函数内的断言核对。
 *
 * desc 非空时调用。desc 与它指向的补丁项数组只在调用期间读取。 */
static inline struct panvk_d3d12_istat_desc
d3d12_panvk_istat_desc(const struct d3d12_istat_desc *desc)
{
   _Static_assert(D3D12_ISTAT_ZERO_FORMAT_COUNT ==
                     PANVK_D3D12_ISTAT_ZERO_FORMAT_COUNT,
                  "the istat zero format count matches PanVK");

   struct panvk_d3d12_istat_desc vk_desc = {
      .op_count = desc->op_count,
      .ops = (const struct panvk_d3d12_istat_op *)desc->ops,
      .restart16 = desc->restart16,
      .restart32 = desc->restart32,
      .zero_vb = D3D12_PANVK_TO_VK(VkBuffer, desc->zero_vb),
      .zero_vb_size = desc->zero_vb_size,
   };

   for (unsigned i = 0; i < PANVK_D3D12_ISTAT_ZERO_FORMAT_COUNT; i++)
      vk_desc.zero_formats[i] = desc->zero_formats[i];

   return vk_desc;
}

/* ---- 格式换算 -------------------------------------------------------------- */

/* pipe 格式换成 VkFormat：后端各项凡是把 pipe 格式交给 PanVK，都经这一个函数。
 *
 * PIPE_FORMAT_B8G8R8X8_UNORM 与 _SRGB 换成 VK_FORMAT_B8G8R8A8_UNORM 与 _SRGB：
 * Vulkan 没有 X8 的格式，mesa 的 vk_format_from_pipe_format 对这两个 pipe 格式
 * 返回 VK_FORMAT_UNDEFINED。vkd3d-proton 对 DXGI_FORMAT_B8G8R8X8_UNORM（88）与
 * _UNORM_SRGB（93）同样取 B8G8R8A8 [参考: ext-src/vkd3d-proton/libs/vkd3d/utils.c:108,112]。
 * 读这类格式的视图把 A 分量固定为 1，由视图的分量映射完成，不在这里。
 *
 * 其余格式经 vk_format_from_pipe_format；没有对应项时返回 VK_FORMAT_UNDEFINED，
 * 由调用方写原因拒绝或按"不支持"回答。 */
static inline VkFormat
d3d12_panvk_vk_format(enum pipe_format format)
{
   switch (format) {
   case PIPE_FORMAT_B8G8R8X8_UNORM:
      return VK_FORMAT_B8G8R8A8_UNORM;
   case PIPE_FORMAT_B8G8R8X8_SRGB:
      return VK_FORMAT_B8G8R8A8_SRGB;
   default:
      return vk_format_from_pipe_format(format);
   }
}

/* 图形管线状态的一个渲染目标格式（DXGI 取值）换成 VkFormat：着色器编译与设
 * 图形状态两处都经这一个函数，与前端建管线状态时的校验同一条换算
 * （d3d12_format_rtv_pipe，再经 d3d12_panvk_vk_format）。DXGI_FORMAT_UNKNOWN
 * 返回 VK_FORMAT_UNDEFINED（空附件）；不能作颜色附件或表外的格式同样回
 * VK_FORMAT_UNDEFINED，调用方区分 UNKNOWN 与其余。 */
static inline VkFormat
d3d12_panvk_rtv_vk_format(uint32_t dxgi_format)
{
   if (dxgi_format == (uint32_t)DXGI_FORMAT_UNKNOWN)
      return VK_FORMAT_UNDEFINED;
   return d3d12_panvk_vk_format(
      d3d12_format_rtv_pipe((DXGI_FORMAT)dxgi_format, NULL));
}

/* 图形管线状态的采样数换成 VkSampleCountFlagBits：着色器编译与设图形状态两处
 * 都经这一个函数。前端只交 1、2、4、8、16（按格式能力收过，见
 * d3d12_pipeline_gfx.c）；其余取值返回 0（不是合法的 VkSampleCountFlagBits），
 * PanVK 一侧的编译入口按参数不合法拒绝。 */
static inline VkSampleCountFlagBits
d3d12_panvk_sample_count(uint32_t sample_count)
{
   switch (sample_count) {
   case 1:
      return VK_SAMPLE_COUNT_1_BIT;
   case 2:
      return VK_SAMPLE_COUNT_2_BIT;
   case 4:
      return VK_SAMPLE_COUNT_4_BIT;
   case 8:
      return VK_SAMPLE_COUNT_8_BIT;
   case 16:
      return VK_SAMPLE_COUNT_16_BIT;
   default:
      return (VkSampleCountFlagBits)0;
   }
}

/* ---- 后端表 ---------------------------------------------------------------- */

/* 后端表本身（d3d12_device_panvk.c）。设备模块（d3d12_device.c）以同一类型另行
 * 声明并取它作默认表。 */
extern const struct d3d12_device_backend d3d12_device_backend_panvk;

/* 编译设备的建法（d3d12_device_panvk.c）：离线编译设备（d3d12_compile_device.c）的
 * 后端建立入口，不是后端表的成员。与 d3d12_device.c 的 pfnCreateDevice 的后端各步
 * 相同，区别只在第 1 步：kmod 设备由调用方在离线传输上建好、经 preset_kmod_device
 * 交进来，本入口不读运行时句柄与两张回调表；也没有预留地址范围那一步。
 *
 * 建成之后 dev->backend 指向 PanVK 后端表、dev->kmod_device 为 NULL（交进内部物理
 * 设备，由它的销毁路径删除）、dev->instance/physical_device/logical_device 三项
 * 非空、零顶点缓冲已分配，四套内部绑定布局登记在 d3d12_shader_panvk.c 的表里。
 * 任一步失败时按建立的逆序拆掉已建成的部分并返回该步的 HRESULT；kmod 设备若还没
 * 交出去（物理设备的结构都无法创建出来），仍归调用方，dev->kmod_device 保持非空。 */
HRESULT
d3d12_panvk_device_create_with_preset(struct d3d12_device *dev,
                                      struct pan_kmod_dev *preset_kmod_device);

/* 以下各节的原型与后端表（主表 d3d12_device_backend.h 与 d3d12_<域>_backend.h 的五个
 * 子表）的同名成员一一对应，行为与调用条件写在那里与各定义文件的文件头注释里。 */

/* 内存（d3d12_memory_panvk.c）。 */
HRESULT
d3d12_panvk_memory_import(struct d3d12_device *dev, uint32_t h_allocation,
                          void *h_rt_resource, uint64_t size,
                          uint64_t va_alignment, uint32_t vk_memory_properties,
                          bool runtime_residency, void **out_memory,
                          uint64_t *out_address, bool *out_allocation_owned);

void
d3d12_panvk_memory_free(struct d3d12_device *dev, void *memory);

HRESULT
d3d12_panvk_memory_map(struct d3d12_device *dev, void *memory,
                       void **out_ptr);

HRESULT
d3d12_panvk_memory_unmap(struct d3d12_device *dev, void *memory);

HRESULT
d3d12_panvk_buffer_create(struct d3d12_device *dev, void *memory,
                          uint64_t offset, uint64_t size, void **out_buffer,
                          uint64_t *out_address);

void
d3d12_panvk_buffer_destroy(struct d3d12_device *dev, void *buffer);

HRESULT
d3d12_panvk_memory_offer(struct d3d12_device *dev, void *memory,
                         bool *out_newly_offered);

HRESULT
d3d12_panvk_memory_reclaim(struct d3d12_device *dev, void *memory);

/* 打开（memory_open）、分配日志的属主（memory_set_log_owner）与按给定地址导入
 * （memory_import_at）三项，次序同 d3d12_device_backend.h 的成员。定义文件与装表处
 * （d3d12_device_panvk.c）都包含本头，签名不一致时编译失败。 */
HRESULT
d3d12_panvk_memory_open(struct d3d12_device *dev, uint32_t h_allocation,
                        uint64_t size, uint64_t va_alignment,
                        uint32_t vk_memory_properties, bool no_mmap,
                        void **out_memory, uint64_t *out_address);

void
d3d12_panvk_memory_set_log_owner(struct d3d12_device *dev, void *memory,
                                 uint64_t owner);

HRESULT
d3d12_panvk_memory_import_at(struct d3d12_device *dev, uint32_t h_allocation,
                             void *h_rt_resource, uint64_t size,
                             uint64_t address, uint64_t va_alignment,
                             uint32_t vk_memory_properties,
                             bool runtime_residency, void **out_memory,
                             uint64_t *out_address, bool *out_allocation_owned);

/* 导入（memory_import_ex）与两个地址堆的统计（address_stats），主表末尾两项，
 * 都在 d3d12_memory_panvk.c：应用堆从数据窗取地址，交回取址来源与失败原因、
 * 水位。 */
bool
d3d12_panvk_address_stats(struct d3d12_device *dev, bool with_largest_free,
                          struct d3d12_address_stats *out);

HRESULT
d3d12_panvk_memory_import_ex(struct d3d12_device *dev, uint32_t h_allocation,
                             void *h_rt_resource, uint64_t size,
                             uint64_t address, uint64_t va_alignment,
                             uint32_t vk_memory_properties,
                             bool runtime_residency, void **out_memory,
                             uint64_t *out_address, bool *out_allocation_owned,
                             bool app_data,
                             struct d3d12_memory_import_info *out_info);

/* 着色器与图形着色器（d3d12_shader_panvk.c）。按设备取四套布局的
 * d3d12_panvk_layouts_get 声明在 d3d12_panvk_layouts.h。 */
HRESULT
d3d12_panvk_binding_layouts_create(struct d3d12_device *dev);

void
d3d12_panvk_binding_layouts_destroy(struct d3d12_device *dev);

HRESULT
d3d12_panvk_shader_compile(struct d3d12_device *dev, const void *spirv,
                           size_t spirv_size, const char *entry_point,
                           uint32_t push_constant_size, void **out_shader,
                           struct d3d12_device_shader_info *out_info);

void
d3d12_panvk_shader_destroy(struct d3d12_device *dev, void *shader);

/* 着色器序列化两项（d3d12_shader_panvk.c，模块文档
 * rk3588gpu-win/docs/d3d12/cache/shader-cache/）：装进后端表的 shader_serialize 与
 * shader_deserialize，转给 panvk_d3d12.h 着色器缓存一节的
 * panvk_d3d12_shader_serialize / _deserialize。设备或内部逻辑设备不在时写一行
 * 原因、返回 E_FAIL；其余返回码经 d3d12_panvk_hr 折算。 */
HRESULT
d3d12_panvk_shader_serialize(struct d3d12_device *dev, void *shader,
                             struct blob *out);

HRESULT
d3d12_panvk_shader_deserialize(struct d3d12_device *dev, const void *data,
                               size_t size, void **out_shader);

HRESULT
d3d12_panvk_gfx_shader_compile(struct d3d12_device *dev,
                               const void *vertex_spirv,
                               size_t vertex_spirv_size,
                               const char *vertex_entry_point,
                               const void *task_spirv, size_t task_spirv_size,
                               const char *task_entry_point,
                               const void *mesh_spirv, size_t mesh_spirv_size,
                               const char *mesh_entry_point,
                               const void *hull_spirv, size_t hull_spirv_size,
                               const char *hull_entry_point,
                               const void *domain_spirv,
                               size_t domain_spirv_size,
                               const char *domain_entry_point,
                               const void *geometry_spirv,
                               size_t geometry_spirv_size,
                               const char *geometry_entry_point,
                               const void *fragment_spirv,
                               size_t fragment_spirv_size,
                               const char *fragment_entry_point,
                               uint32_t push_constant_size,
                               uint32_t topology_type,
                               uint32_t geometry_patch_vertices,
                               const uint32_t *render_target_formats,
                               uint32_t render_target_count,
                               uint32_t sample_count,
                               uint32_t forced_sample_count,
                               bool alpha_to_coverage_enable,
                               bool wireframe,
                               const struct d3d12_so_plan *so,
                               const struct d3d12_gfx_view_instancing *vi,
                               bool depth_bounds, bool depth_write_enable,
                               uint32_t depth_format,
                               const struct panvk_d3d12_gfx_primitive_input *
                                  primitive_inputs,
                               uint32_t primitive_input_count,
                               void **out_vertex_shader,
                               void **out_task_shader,
                               void **out_mesh_shader,
                               void **out_hull_shader,
                               void **out_domain_shader,
                               void **out_geometry_shader,
                               void **out_fragment_shader,
                               struct d3d12_device_gfx_shader_info *out_info);

void
d3d12_panvk_gfx_shader_destroy(struct d3d12_device *dev, void *vertex_shader,
                               void *task_shader, void *mesh_shader,
                               void *hull_shader, void *domain_shader,
                               void *geometry_shader, void *fragment_shader);

/* 读回着色器的摘要两项（d3d12_shader_panvk.c，模块文档
 * rk3588gpu-win/docs/d3d12/cache/shader-cache/）：从缓存反序列化交回的 PanVK 着色器对象取回
 * d3d12_panvk_shader_compile 与 d3d12_panvk_gfx_shader_compile 交回的同一份摘要，
 * 供建管线状态在命中时补回对象需要的信息。前端不读 PanVK 的着色器结构。计算一项
 * 收一个计算着色器对象；图形一项收七段（顶点与网格恰好给一个，放大只与网格同在，
 * 外壳与域同在或同缺，几何与片元可为空），各对象的阶段须各是顶点、任务、网格、
 * 外壳、域、几何与片元那一个。返回码：取到 S_OK；设备或逻辑设备不在、着色器为空、
 * 阶段不对、out_info 为空时 E_FAIL 并写一行原因（同一原因只写第一次）。 */
HRESULT
d3d12_panvk_shader_cache_info(struct d3d12_device *dev, void *shader,
                              struct d3d12_device_shader_info *out_info);

HRESULT
d3d12_panvk_gfx_shader_cache_info(
   struct d3d12_device *dev, void *vertex_shader, void *task_shader,
   void *mesh_shader, void *hull_shader, void *domain_shader,
   void *geometry_shader, void *fragment_shader,
   struct d3d12_device_gfx_shader_info *out_info);

/* 两段着色器的接口（d3d12_shader_panvk.c，模块文档
 * rk3588gpu-win/docs/d3d12/cache/shader-cache/）：从一对 PanVK 着色器对象取顶点段硬件变体写的
 * 一般 varying 槽与位宽、片元段读的槽与位宽、片元段的 noperspective 掩码，供着色器
 * 缓存存顶点段的配对记录与两段都命中时判相容。片元段可为空。返回码：取到 S_OK；
 * 设备或逻辑设备不在、顶点段为空、阶段不对、out 为空时 E_FAIL 并写一行原因（同一
 * 原因只写第一次）。 */
HRESULT
d3d12_panvk_gfx_shader_pair_interface(
   struct d3d12_device *dev, void *vertex_shader, void *fragment_shader,
   struct d3d12_cache_stage_interface *out);

/* 队列与呈现句柄（d3d12_queue_panvk.c）。 */
HRESULT
d3d12_panvk_queue_create(struct d3d12_device *dev, void *h_rt_command_queue,
                         uint32_t priority, void **out_queue);

HRESULT
d3d12_panvk_queue_destroy(struct d3d12_device *dev, void *queue,
                          bool skip_wait);

HRESULT
d3d12_panvk_queue_submit(struct d3d12_device *dev, void *queue,
                         void *const *init_query_pools,
                         uint32_t init_query_pool_count,
                         void *const *cmdbufs, uint32_t count,
                         uint64_t *out_point);

HRESULT
d3d12_panvk_queue_submit_markers(
   struct d3d12_device *dev, void *queue, void *const *init_query_pools,
   uint32_t init_query_pool_count, void *const *cmdbufs, uint32_t count,
   const struct pan_wddm_submit_markers *markers, uint64_t *out_point);

bool
d3d12_panvk_timestamp_info(struct d3d12_device *dev, uint64_t *out_frequency,
                           uint64_t *out_counter);

bool
d3d12_panvk_device_lost(struct d3d12_device *dev);

HRESULT
d3d12_panvk_queue_present_handles(struct d3d12_device *dev, void *queue,
                                 void **out_rt_context, uint64_t *out_hw_queue,
                                 bool *out_has_hw_queue);

HRESULT
d3d12_panvk_present_blt_register(struct d3d12_device *dev, void *queue,
                                 uint32_t *out_nt);

HRESULT
d3d12_panvk_queue_point_done(struct d3d12_device *dev, void *queue,
                             uint64_t point);

void
d3d12_panvk_present_kit_destroy(struct d3d12_device *dev);

/* 呈现一节的 blit 与显示适配器两项（d3d12_present_panvk.c）。 */
HRESULT
d3d12_panvk_cmd_blit_image(struct d3d12_device *dev, void *cmdbuf,
                           void *src_image, void *dst_image,
                           uint32_t region_count,
                           const struct d3d12_present_image_blit *regions,
                           uint32_t filter);

HRESULT
d3d12_panvk_display_adapter(struct d3d12_device *dev, LUID *out_luid,
                            unsigned *out_num_sources);

/* 绑定（d3d12_bind_panvk.c）。 */
HRESULT
d3d12_panvk_heap_set_create(struct d3d12_device *dev, uint32_t set_index,
                            uint64_t gpu_address, void *cpu_address,
                            uint32_t desc_count, void **out);

void
d3d12_panvk_heap_set_destroy(struct d3d12_device *dev, void *set);

HRESULT
d3d12_panvk_cmd_bind_heap_sets(struct d3d12_device *dev, void *cmdbuf,
                               uint32_t stages, void *const sets[4]);

HRESULT
d3d12_panvk_cmd_push_root(struct d3d12_device *dev, void *cmdbuf,
                          uint32_t stages, const uint32_t *push,
                          uint32_t dwords);

/* 命令（d3d12_cmd_panvk.c）。 */
HRESULT
d3d12_panvk_cmd_pool_create(struct d3d12_device *dev, void **out_pool);

HRESULT
d3d12_panvk_cmd_pool_reset(struct d3d12_device *dev, void *pool);

void
d3d12_panvk_cmd_pool_destroy(struct d3d12_device *dev, void *pool);

HRESULT
d3d12_panvk_cmdbuf_acquire(struct d3d12_device *dev, void *pool, void *reuse,
                           void **out_cmdbuf);

HRESULT
d3d12_panvk_cmdbuf_end(struct d3d12_device *dev, void *cmdbuf);

HRESULT
d3d12_panvk_cmd_barrier(struct d3d12_device *dev, void *cmdbuf,
                        uint64_t src_stages, uint64_t src_access,
                        uint64_t dst_stages, uint64_t dst_access);

HRESULT
d3d12_panvk_cmd_copy_buffer(struct d3d12_device *dev, void *cmdbuf,
                            void *dst_buffer, uint64_t dst_offset,
                            void *src_buffer, uint64_t src_offset,
                            uint64_t size);

HRESULT
d3d12_panvk_cmd_update_buffer(struct d3d12_device *dev, void *cmdbuf,
                              void *buffer, uint64_t offset, uint64_t size,
                              const void *data);

HRESULT
d3d12_panvk_cmd_fill_buffer(struct d3d12_device *dev, void *cmdbuf,
                            void *buffer, uint64_t offset, uint64_t size,
                            uint32_t value);

HRESULT
d3d12_panvk_query_pool_create(struct d3d12_device *dev, uint32_t kind,
                              uint32_t count, uint32_t statistics,
                              void **out_pool);

void
d3d12_panvk_query_pool_destroy(struct d3d12_device *dev, void *pool);

HRESULT
d3d12_panvk_query_pool_reset(struct d3d12_device *dev, void *pool,
                             uint32_t first, uint32_t count);

HRESULT
d3d12_panvk_cmd_write_timestamp(struct d3d12_device *dev, void *cmdbuf,
                                void *pool, uint32_t index);

HRESULT
d3d12_panvk_cmd_begin_query(struct d3d12_device *dev, void *cmdbuf, void *pool,
                            uint32_t index, bool precise, bool reset,
                            uint32_t stream);

HRESULT
d3d12_panvk_cmd_end_query(struct d3d12_device *dev, void *cmdbuf, void *pool,
                          uint32_t index, uint32_t stream);

HRESULT
d3d12_panvk_cmd_copy_query_results(struct d3d12_device *dev, void *cmdbuf,
                                   void *pool, uint32_t first, uint32_t count,
                                   void *buffer, uint64_t offset,
                                   uint64_t stride);

HRESULT
d3d12_panvk_cmd_bind_compute_shader(struct d3d12_device *dev, void *cmdbuf,
                                    void *shader);

HRESULT
d3d12_panvk_cmd_dispatch(struct d3d12_device *dev, void *cmdbuf, uint32_t x,
                         uint32_t y, uint32_t z);

HRESULT
d3d12_panvk_cmd_dispatch_indirect(struct d3d12_device *dev, void *cmdbuf,
                                  void *buffer, uint64_t offset);

HRESULT
d3d12_panvk_cmd_dispatch_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, void *args_buffer,
   uint64_t args_offset, uint32_t args_stride, void *buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count, const struct d3d12_istat_desc *desc);

HRESULT
d3d12_panvk_cmd_set_predicate(struct d3d12_device *dev, void *cmdbuf,
                              void *buffer, uint64_t offset, bool cover_meta);

/* 变换反馈三项（d3d12_cmd_panvk.c）：四个槽一次绑、带四个计数缓冲开始与结束。
 * 句柄数组的四项都读；空的槽交给 PanVK 一侧按"不捕获"换成 16 字节空缓冲。 */
HRESULT
d3d12_panvk_cmd_bind_xfb_buffers(struct d3d12_device *dev, void *cmdbuf,
                                 void *const buffers[4],
                                 const uint64_t offsets[4],
                                 const uint64_t sizes[4]);

HRESULT
d3d12_panvk_cmd_begin_xfb(struct d3d12_device *dev, void *cmdbuf,
                          void *const counters[4],
                          const uint64_t counter_offsets[4]);

HRESULT
d3d12_panvk_cmd_end_xfb(struct d3d12_device *dev, void *cmdbuf,
                        void *const counters[4],
                        const uint64_t counter_offsets[4]);

/* 纹理与视图（d3d12_texture_panvk.c）。 */
HRESULT
d3d12_panvk_image_query(struct d3d12_device *dev,
                        const struct d3d12_image_params *params,
                        struct d3d12_texture_info *out_info);

/* 这个形状能不能按显式修饰符建（跨 API 共享的纹理只走这一条路线）。params 的
 * layout_mask 写 D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER、modifier 写计划选出
 * 的那一个、row_pitch 写 0（按只含这一项的修饰符列表判定，与建图像时同一装法）。
 * 返回真表示能用；返回假时 out_reason 指向一句英文原因（静态串或 PanVK 一侧的
 * 原因），本项不写日志。判定全部由 PanVK 一侧回答（panvk_d3d12_image.c 的
 * panvk_d3d12_internal_image_explicit_usable），前端不另写条件表。参数为空、设备
 * 不在或逻辑设备不在时返回假，原因写"the image parameters are not usable"。 */
bool
d3d12_panvk_image_explicit_usable(struct d3d12_device *dev,
                                  const struct d3d12_image_params *params,
                                  const char **out_reason);

HRESULT
d3d12_panvk_image_create(struct d3d12_device *dev,
                         const struct d3d12_image_params *params, void *memory,
                         uint64_t offset, void **out_image,
                         uint64_t *out_address);

void
d3d12_panvk_image_destroy(struct d3d12_device *dev, void *image);

HRESULT
d3d12_panvk_image_subresource(
   struct d3d12_device *dev, void *image, unsigned plane, unsigned mip_level,
   unsigned array_layer, struct d3d12_texture_subresource_info *out_info);

HRESULT
d3d12_panvk_format_features(struct d3d12_device *dev, uint32_t pipe_format,
                            struct d3d12_format_features *out_info);

HRESULT
d3d12_panvk_image_view_create(struct d3d12_device *dev,
                              const struct d3d12_image_view_params *params,
                              void **out_view,
                              struct d3d12_image_view_descs *out_descs);

void
d3d12_panvk_image_view_destroy(struct d3d12_device *dev, void *view);

/* 绘制与解析（d3d12_draw_panvk.c）。 */
HRESULT
d3d12_panvk_cmd_begin_rendering(struct d3d12_device *dev, void *cmdbuf,
                                const struct d3d12_draw_render_params *params);

HRESULT
d3d12_panvk_cmd_end_rendering(struct d3d12_device *dev, void *cmdbuf);

HRESULT
d3d12_panvk_cmd_clear_attachments(
   struct d3d12_device *dev, void *cmdbuf, uint32_t count,
   const struct d3d12_draw_clear_attachment *attachments, uint32_t rect_count,
   const struct d3d12_draw_clear_rect *rects);

HRESULT
d3d12_panvk_cmd_clear_color_image(struct d3d12_device *dev, void *cmdbuf,
                                  void *image, uint32_t layout,
                                  const uint32_t clear_value[4],
                                  const struct d3d12_draw_image_range *range);

HRESULT
d3d12_panvk_cmd_copy_image_to_buffer(
   struct d3d12_device *dev, void *cmdbuf, void *image, void *buffer,
   uint32_t region_count, const struct d3d12_draw_image_copy_region *regions);

HRESULT
d3d12_panvk_cmd_copy_buffer_to_image(
   struct d3d12_device *dev, void *cmdbuf, void *buffer, void *image,
   uint32_t region_count, const struct d3d12_draw_image_copy_region *regions);

HRESULT
d3d12_panvk_cmd_copy_image(struct d3d12_device *dev, void *cmdbuf,
                           void *src_image, void *dst_image,
                           uint32_t region_count,
                           const struct d3d12_draw_image_copy *regions);

HRESULT
d3d12_panvk_cmd_bind_vertex_buffers(struct d3d12_device *dev, void *cmdbuf,
                                    uint32_t first, uint32_t count,
                                    void *const *buffers, const uint64_t *offsets,
                                    const uint64_t *sizes, const uint64_t *strides);

HRESULT
d3d12_panvk_cmd_bind_index_buffer(struct d3d12_device *dev, void *cmdbuf,
                                  void *buffer, uint64_t offset, uint64_t size,
                                  uint32_t index_type);

HRESULT
d3d12_panvk_cmd_set_topology(struct d3d12_device *dev, void *cmdbuf,
                             uint32_t topology, bool restart_enable);

HRESULT
d3d12_panvk_cmd_set_patch_control_points(struct d3d12_device *dev,
                                         void *cmdbuf, uint32_t count);

HRESULT
d3d12_panvk_cmd_set_viewports(struct d3d12_device *dev, void *cmdbuf,
                              uint32_t count,
                              const struct d3d12_draw_viewport *viewports);

HRESULT
d3d12_panvk_cmd_set_scissors(struct d3d12_device *dev, void *cmdbuf,
                             uint32_t count,
                             const struct d3d12_draw_scissor *scissors);

HRESULT
d3d12_panvk_cmd_set_blend_constants(struct d3d12_device *dev, void *cmdbuf,
                                    const float blend_constants[4]);

HRESULT
d3d12_panvk_cmd_set_depth_bounds(struct d3d12_device *dev, void *cmdbuf,
                                 float min_depth_bounds,
                                 float max_depth_bounds);

HRESULT
d3d12_panvk_cmd_set_stencil_reference(struct d3d12_device *dev, void *cmdbuf,
                                      uint32_t front, uint32_t back);

HRESULT
d3d12_panvk_cmd_set_depth_bias(struct d3d12_device *dev, void *cmdbuf,
                               bool depth_bias_enable,
                               float depth_bias_constant,
                               float depth_bias_clamp,
                               float depth_bias_slope);

HRESULT
d3d12_panvk_cmd_set_depth_stencil_write(struct d3d12_device *dev, void *cmdbuf,
                                        bool depth_write_enable,
                                        uint32_t stencil_write_mask);

HRESULT
d3d12_panvk_cmd_draw(struct d3d12_device *dev, void *cmdbuf,
                     uint32_t vertex_count, uint32_t instance_count,
                     uint32_t first_vertex, uint32_t first_instance);

HRESULT
d3d12_panvk_cmd_draw_indexed(struct d3d12_device *dev, void *cmdbuf,
                             uint32_t index_count, uint32_t instance_count,
                             uint32_t first_index, int32_t vertex_offset,
                             uint32_t first_instance);

HRESULT
d3d12_panvk_cmd_draw_mesh(struct d3d12_device *dev, void *cmdbuf,
                          uint32_t group_count_x, uint32_t group_count_y,
                          uint32_t group_count_z);

HRESULT
d3d12_panvk_cmd_draw_mesh_indirect(struct d3d12_device *dev, void *cmdbuf,
                                   void *buffer, uint64_t offset,
                                   uint32_t max_count, uint32_t stride);

HRESULT
d3d12_panvk_cmd_draw_mesh_indirect_count(
   struct d3d12_device *dev, void *cmdbuf, void *buffer, uint64_t offset,
   void *count_buffer, uint64_t count_offset, uint32_t max_count,
   uint32_t stride);

HRESULT
d3d12_panvk_cmd_bind_gfx_shaders(struct d3d12_device *dev, void *cmdbuf,
                                 void *vertex_shader, void *task_shader,
                                 void *mesh_shader, void *hull_shader,
                                 void *domain_shader, void *geometry_shader,
                                 void *fragment_shader);

HRESULT
d3d12_panvk_cmd_set_gfx_state(struct d3d12_device *dev, void *cmdbuf,
                              const struct d3d12_pipeline_gfx_info *info,
                              uint32_t view_mask);

HRESULT
d3d12_panvk_cmd_resolve_image(struct d3d12_device *dev, void *cmdbuf,
                              void *src_image, void *dst_image,
                              const struct d3d12_draw_image_resolve *region);

HRESULT
d3d12_panvk_cmd_draw_indirect(struct d3d12_device *dev, void *cmdbuf,
                              bool indexed, void *buffer, uint64_t offset,
                              void *count_buffer, uint64_t count_offset,
                              uint32_t max_count, uint32_t stride);

/* 间接执行改状态的绘制、网格派发与派发三项：补丁表与空视图参数同前端结构
 * （d3d12_device.h 的 struct d3d12_istat_desc），只在本次调用期间读取。 */
HRESULT
d3d12_panvk_cmd_draw_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, bool indexed, void *buffer,
   uint64_t offset, uint32_t stride, uint32_t action_offset, uint32_t max_count,
   void *count_buffer, uint64_t count_offset,
   const struct d3d12_istat_desc *desc);

/* 间接执行改状态的网格派发：动作参数是一条 12 字节的三个组数，其余与上一项同一套
 * （补丁表只在本次调用期间读取，句柄为空表示没有计数缓冲）。 */
HRESULT
d3d12_panvk_cmd_draw_mesh_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, void *buffer, uint64_t offset,
   uint32_t stride, uint32_t action_offset, uint32_t max_count,
   void *count_buffer, uint64_t count_offset,
   const struct d3d12_istat_desc *desc);

/* 改写当前命令缓冲动态顶点输入里若干属性的格式与字节偏移。location_mask 的每
 * 一位是一个属性位置号；formats 与 offsets 按位置号下标各给出 32 项，其中
 * formats 是 VkFormat 取值（后端表不引 Vulkan 头，按 32 位无符号整数传，转接里
 * 换回 VkFormat，两者同宽由 d3d12_draw_panvk.c 的编译期断言核对）。 */
HRESULT
d3d12_panvk_cmd_set_vertex_attribute_formats(struct d3d12_device *dev,
                                             void *cmdbuf,
                                             uint32_t location_mask,
                                             const uint32_t *formats,
                                             const uint32_t *offsets);

/* 深度模板格式换成渲染信息的深度与模板两个附件格式（d3d12_draw_panvk.c），经
 * d3d12_format_dsv 与 d3d12_panvk_vk_format，与前端建管线状态时的校验同一条换算。
 * 不在后端表里：设图形状态一项与单测调用它。 */
HRESULT
d3d12_panvk_draw_dsv_formats(uint32_t dxgi_format, VkFormat *depth,
                             VkFormat *stencil);

/* 稀疏一节（d3d12_tile_panvk.c，模块文档 rk3588gpu-win/docs/d3d12/tiled/reserved/ 与
 * rk3588gpu-win/docs/d3d12/tiled/tile-mappings/）。原型与 d3d12_sparse_backend.h 的同名成员一一对应，
 * 行为与调用条件写在那里。 */
HRESULT
d3d12_panvk_sparse_buffer_create(struct d3d12_device *dev, uint32_t usage,
                                 uint64_t size, void **out_buffer,
                                 struct d3d12_sparse_buffer_info *out_info);

void
d3d12_panvk_sparse_buffer_destroy(struct d3d12_device *dev, void *buffer);

HRESULT
d3d12_panvk_sparse_image_create(struct d3d12_device *dev,
                                const struct d3d12_image_params *params,
                                void **out_image, uint64_t *out_address);

void
d3d12_panvk_sparse_image_destroy(struct d3d12_device *dev, void *image);

HRESULT
d3d12_panvk_sparse_image_layout(struct d3d12_device *dev, void *image,
                                struct d3d12_sparse_image_layout *out);

HRESULT
d3d12_panvk_sparse_format_props(struct d3d12_device *dev, uint32_t pipe_format,
                                uint32_t sample_count, uint32_t usage,
                                struct d3d12_sparse_format_props *out);

bool
d3d12_panvk_sparse_features(struct d3d12_device *dev,
                            struct d3d12_sparse_features *out);

HRESULT
d3d12_panvk_sparse_bind(struct d3d12_device *dev, void *queue,
                        uint64_t after_value,
                        const struct d3d12_sparse_bind *batch,
                        uint64_t *out_done);

HRESULT
d3d12_panvk_sparse_bind_repeat(struct d3d12_device *dev, void *queue,
                               uint64_t after_value, void *buffer, void *image,
                               void *memory, uint64_t memory_offset,
                               uint64_t range, uint64_t *out_done);

#endif /* D3D12_PANVK_BACKEND_H */
