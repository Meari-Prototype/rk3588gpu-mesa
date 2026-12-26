/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-DXIL-HOOK
 *
 * D3D12 前端用的着色器编译入口：把 SPIR-V 经 Vulkan 运行时的公共编译路径交给
 * PanVK 编译成 Mali 二进制。路径与 vkCreateShadersEXT 相同：
 *
 *   码流头检查 → 按内部设备启用的特性与扩展检查 OpCapability → 设备的
 *   shader_ops 取 NIR 与 SPIR-V 选项 → vk_spirv_to_nir →（设备登记了平铺资源
 *   层级 2 的降级回调时）降级 → preprocess_nir → 填 vk_shader_compile_info →
 *   compile。
 *
 * 能力检查的属性与核心版本仍取物理设备；特性与扩展取内部逻辑设备的启用表，
 * 与 Vulkan 按创建着色器模块的逻辑设备判定能力可用性的规则一致。
 * 到 preprocess_nir 为止的前半段是本文件的 panvk_d3d12_shader_spirv_to_nir_raw，
 * 调它再预处理的 panvk_d3d12_shader_spirv_to_nir 是计算与图形
 * （panvk_d3d12_gfx_shader.c）两个编译入口共用的形式，越界口径
 * （panvk_d3d12_shader_robustness）与布局就绪检查
 * （panvk_d3d12_binding_layouts_ready）同样只有一份。光追管线取的光追阶段
 * NIR 走 raw：它由 PanVK 的光追管线在取到 NIR 之后自己预处理一次，这里不重复。
 *
 * 入口名是 SPIR-V 模块里的那个（翻译库输出恒为 main），不是 DXIL 的入口名；
 * vk_spirv_to_nir 按它在码流里找入口。名字不在码流里时 vk_spirv_to_nir 返回
 * 空，编译入口回 VK_ERROR_UNKNOWN（调试版的中断已由
 * skip_os_break_in_debug_build 关掉，见前半段函数的注释）。
 *
 * 绑定布局入口（下方的 create 与 destroy）建四套描述符集布局：第 0 套是
 * CBV/SRV/UAV 堆（可变类型，个数 1,000,000）、第 1 套是采样器堆（个数 4080）、
 * 第 2 套是与堆同下标的辅助数组（一个 SSBO）、第 3 套是静态采样器集合（2032
 * 个绑定，每个绑定 1 个采样器）。前两套的个数取 panvk_d3d12.h 的
 * PANVK_D3D12_MAX_SHADER_VISIBLE_VIEWS 与 _SAMPLERS：它们与前端建描述符堆的上限、
 * 能力 1082 的回答所用的 D3D12_BIND_MAX_SHADER_VISIBLE_*（d3d12_bind_layout.h）
 * 同值，相等由桥 d3d12_shader_panvk.c 的 static_assert 核对，本文件不包含前端的头；
 * 第 3 套的绑定个数与根签名的静态采样器上限一致（PANVK_D3D12_STATIC_SAMPLER_
 * BINDINGS，同样在桥里核对）。
 * 建之前经设备的 GetDescriptorSetLayoutSupport 核对每一套，不支持时写套号、
 * 类型与个数。四套的字节位置与范围映射写在模块文档
 * rk3588gpu-win/docs/d3d12/shaders/resource-lowering/。
 *
 * 越界行为固定：存储缓冲与统一缓冲按 robustBufferAccess、图像按
 * robustImageAccess 编译，空描述符按 well-defined 处理。D3D12 的越界读写不产生
 * 设备丢失，编译期就要把 bounds check 编进去。
 *
 * compile 无论成败都消耗输入的 NIR（vk_shader.h 的约定），调用之后不再碰它。
 * 编译成功时二进制已经上传到 GPU 内存（panvk_compile_shaders 里调
 * panvk_shader_upload），销毁入口放掉这两块 BO。
 *
 * 本文件只被 D3D12 驱动编译（src/panfrost/d3d12/meson.build 的一份静态库），
 * Vulkan 驱动那一档的编译单元与产物不因本文件改变。
 *
 * 函数声明与每个入口的返回值含义在 panvk_d3d12.h（模块文档
 * rk3588gpu-win/docs/d3d12/backend/internal-api/），编译路径的设计选择在模块文档
 * rk3588gpu-win/docs/d3d12/shaders/compile-hook/。
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/macros.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"

#include "vk_alloc.h"
#include "vk_descriptor_set_layout.h"
#include "vk_device.h"
#include "vk_log.h"
#include "vk_nir.h"
#include "vk_physical_device.h"
#include "vk_pipeline.h"
#include "vk_shader.h"
#include "vk_util.h"

#include "compiler/spirv/spirv_info.h"
#include "spirv/nir_spirv.h"

#include "panvk_d3d12.h"

#include "panvk_device.h"
#include "panvk_shader.h"

#ifdef PAN_WDDM

/* 拒绝与失败的原因：同一种原因只写第一次，之后只计数（与设备、内存两节相同）。
 * 码流头与译成 NIR 两项属于两个入口共用的前半段，两个入口共用这两项计数。 */
enum panvk_d3d12_shader_log_reason {
   PANVK_D3D12_SHADER_LOG_PARAMS,
   PANVK_D3D12_SHADER_LOG_STAGE,
   PANVK_D3D12_SHADER_LOG_SPIRV_HEADER,
   PANVK_D3D12_SHADER_LOG_CAPABILITY,
   PANVK_D3D12_SHADER_LOG_CAPABILITY_ALLOC,
   PANVK_D3D12_SHADER_LOG_SPIRV_TO_NIR,
   PANVK_D3D12_SHADER_LOG_COMPILE,
   PANVK_D3D12_SHADER_LOG_COMMENT,
   PANVK_D3D12_SHADER_LOG_LOWERING_PARAMS,
   PANVK_D3D12_SHADER_LOG_LOWERING_ALLOC,
   PANVK_D3D12_SHADER_LOG_COUNT,
};

static uint32_t panvk_d3d12_shader_log_counts[PANVK_D3D12_SHADER_LOG_COUNT];

static uint32_t
panvk_d3d12_shader_log_once(enum panvk_d3d12_shader_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_shader_log_counts[reason]) == 1;
}

/* 能力拒绝按能力编号去重：每一种被拒的能力第一次各写一行（写出能力名），之后
 * 只计数。表里存"编号 + 1"，0 表示空槽；槽用比较交换占用，并发时同一编号只有
 * 一个线程占到。表有 32 个槽，满了之后新出现的编号只计数，不再写行。 */
#define PANVK_D3D12_CAPABILITY_LOG_SLOTS 32
static uint32_t panvk_d3d12_capability_logged[PANVK_D3D12_CAPABILITY_LOG_SLOTS];

static bool
panvk_d3d12_capability_log_once(SpvCapability cap)
{
   const uint32_t tag = (uint32_t)cap + 1u;

   p_atomic_inc(&panvk_d3d12_shader_log_counts[PANVK_D3D12_SHADER_LOG_CAPABILITY]);
   for (unsigned i = 0; i < PANVK_D3D12_CAPABILITY_LOG_SLOTS; i++) {
      uint32_t old = p_atomic_read(&panvk_d3d12_capability_logged[i]);

      if (old == tag)
         return false;
      if (old != 0)
         continue;
      old = p_atomic_cmpxchg(&panvk_d3d12_capability_logged[i], 0u, tag);
      if (old == 0)
         return true;
      if (old == tag)
         return false;
   }
   return false;
}

/* 绑定布局的拒绝与失败：四套各自计数，套号不同的原因各写一行。参数那一条只
 * 有一种原因，共用一计数；一套之内的分配失败与建失败共用 create 计数。 */
static uint32_t panvk_d3d12_layout_params_logs;
static uint32_t
   panvk_d3d12_layout_support_logs[PANVK_D3D12_BINDING_LAYOUT_COUNT];
static uint32_t
   panvk_d3d12_layout_create_logs[PANVK_D3D12_BINDING_LAYOUT_COUNT];

/* 四套布局的取值。第 0 套的类型表与 1082 报的视图数一致：可变类型只收能出现
 * 在 D3D12 描述符堆里的 6 种。UPDATE_AFTER_BIND 要求布局带上
 * UPDATE_AFTER_BIND_POOL 标志；PARTIALLY_BOUND 允许只填用到的下标；前两套的
 * 个数是布局允许的最大值（VARIABLE_DESCRIPTOR_COUNT），实际个数在建描述符集
 * 时给出，这两个个数就是着色器可见堆的上限（panvk_d3d12.h 的
 * PANVK_D3D12_MAX_SHADER_VISIBLE_VIEWS / _SAMPLERS，与前端 d3d12_bind_layout.h
 * 的同名上限相等，由 d3d12_shader_panvk.c 在编译期核对）。第 2 套
 * 只有 1 个描述符：辅助数组是这一个 SSBO 里的运行时数组。第 3 套是静态采样器
 * 集合：2032 个绑定、每个绑定 1 个采样器、不带标志，绑定号就是静态采样器在
 * 根签名里的序号；不带 VARIABLE_DESCRIPTOR_COUNT 是因为变长个数只落在最高号
 * 的绑定上，收绑定 2031 的个数会打乱按序号的绑定号映射，集合的描述符个数由
 * 建集合一侧按根签名的静态采样器个数给出。
 *
 * 第 3 套的绑定个数是 panvk_d3d12.h 的 PANVK_D3D12_STATIC_SAMPLER_BINDINGS；它与
 * 根签名的静态采样器上限（../d3d12/d3d12_root_signature.h 的
 * D3D12_RSIG_MAX_STATIC_SAMPLERS）相等，由 d3d12_shader_panvk.c 在编译期核对。 */
#define PANVK_D3D12_AUX_DESCRIPTOR_COUNT 1u

#define PANVK_D3D12_LAYOUT_BINDING_FLAGS                                       \
   (VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |                              \
    VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |                                \
    VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT)

#define PANVK_D3D12_LAYOUT_FLAGS                                               \
   VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT

static const VkDescriptorType panvk_d3d12_mutable_types[] = {
   VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
   VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
   VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
   VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
   VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
   VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
};

struct panvk_d3d12_layout_spec {
   VkDescriptorType type;
   /* 每个绑定装 count 个描述符，布局里共 binding_count 个绑定：前三套是 1 个
    * 绑定装全部个数，第 3 套是 binding_count 个绑定各装 1 个。 */
   uint32_t count;
   uint32_t binding_count;
   VkDescriptorBindingFlags binding_flags;
   VkDescriptorSetLayoutCreateFlags layout_flags;
};

static const struct panvk_d3d12_layout_spec panvk_d3d12_layout_specs[] = {
   {
      .type = VK_DESCRIPTOR_TYPE_MUTABLE_EXT,
      .count = PANVK_D3D12_MAX_SHADER_VISIBLE_VIEWS,
      .binding_count = 1,
      .binding_flags = PANVK_D3D12_LAYOUT_BINDING_FLAGS,
      .layout_flags = PANVK_D3D12_LAYOUT_FLAGS,
   },
   {
      .type = VK_DESCRIPTOR_TYPE_SAMPLER,
      .count = PANVK_D3D12_MAX_SHADER_VISIBLE_SAMPLERS,
      .binding_count = 1,
      .binding_flags = PANVK_D3D12_LAYOUT_BINDING_FLAGS,
      .layout_flags = PANVK_D3D12_LAYOUT_FLAGS,
   },
   {
      .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .count = PANVK_D3D12_AUX_DESCRIPTOR_COUNT,
      .binding_count = 1,
   },
   {
      .type = VK_DESCRIPTOR_TYPE_SAMPLER,
      .count = 1,
      .binding_count = PANVK_D3D12_STATIC_SAMPLER_BINDINGS,
   },
};

static_assert(ARRAY_SIZE(panvk_d3d12_layout_specs) ==
                 PANVK_D3D12_BINDING_LAYOUT_COUNT,
              "one spec per binding layout set");

/* 建一套布局：先经设备分发表问支持，再建。布局的调用经分发表进按架构的入口，
 * 本文件不引用带架构后缀的符号。 */
static VkResult
panvk_d3d12_layout_create_one(struct panvk_device *device, uint32_t set,
                              VkDescriptorSetLayout *out_layout)
{
   const struct panvk_d3d12_layout_spec *spec = &panvk_d3d12_layout_specs[set];
   const bool variable =
      (spec->binding_flags &
       VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT) != 0;
   /* 一个绑定一条描述：绑定号从 0 递增，阶段标志对四套都是 ALL（计算与图形
    * 两条编译路径共用，PanVK 的布局与描述符降低不读这个标志）。 */
   VkDescriptorSetLayoutBinding *bindings =
      malloc(spec->binding_count * sizeof(*bindings));
   VkMutableDescriptorTypeListEXT mutable_list = {
      .descriptorTypeCount = ARRAY_SIZE(panvk_d3d12_mutable_types),
      .pDescriptorTypes = panvk_d3d12_mutable_types,
   };
   /* 只有第 0 套是可变类型；支持查询要求布局的 pNext 里带类型表，缺了它按
    * 空指针读。 */
   const VkMutableDescriptorTypeCreateInfoEXT mutable_info = {
      .sType = VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT,
      .mutableDescriptorTypeListCount = 1,
      .pMutableDescriptorTypeLists = &mutable_list,
   };
   /* 绑定标志的 pNext 只给带标志的套：它的个数必须与布局的绑定个数一致
    * （公共代码按绑定逐个读标志数组），第 3 套的绑定全不带标志，整条 pNext
    * 不带，标志按 0 处理。 */
   const VkDescriptorSetLayoutBindingFlagsCreateInfo binding_flags = {
      .sType =
         VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
      .pNext = spec->type == VK_DESCRIPTOR_TYPE_MUTABLE_EXT ? &mutable_info
                                                            : NULL,
      .bindingCount = 1,
      .pBindingFlags = &spec->binding_flags,
   };
   VkDescriptorSetLayoutCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .pNext = spec->binding_flags != 0 ? &binding_flags : NULL,
      .flags = spec->layout_flags,
      .bindingCount = spec->binding_count,
      .pBindings = bindings,
   };
   VkDescriptorSetVariableDescriptorCountLayoutSupport variable_support = {
      .sType =
         VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_LAYOUT_SUPPORT,
   };
   VkDescriptorSetLayoutSupport support = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT,
      .pNext = &variable_support,
   };
   const VkDevice handle = panvk_device_to_handle(device);
   /* 日志里的"个数"是整套的描述符总数：前两套是 1 个绑定装全部个数，第 3 套
    * 是 PANVK_D3D12_STATIC_SAMPLER_BINDINGS 个绑定各 1 个。 */
   const uint32_t desc_total = spec->count * spec->binding_count;
   VkResult result;

   /* 分配失败同套号共用 create 计数，原因串写 alloc 以区别于建失败。 */
   if (bindings == NULL) {
      if (p_atomic_inc_return(&panvk_d3d12_layout_create_logs[set]) == 1)
         mesa_loge("panvk_d3d12: binding layout set %u alloc failed: "
                   "descriptor type 0x%x, descriptor count %u",
                   set, (unsigned)spec->type, desc_total);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   for (uint32_t i = 0; i < spec->binding_count; i++) {
      bindings[i] = (VkDescriptorSetLayoutBinding){
         .binding = i,
         .descriptorType = spec->type,
         .descriptorCount = spec->count,
         .stageFlags = VK_SHADER_STAGE_ALL,
      };
   }

   device->vk.dispatch_table.GetDescriptorSetLayoutSupport(handle, &create_info,
                                                           &support);
   if (!support.supported ||
       (variable && variable_support.maxVariableDescriptorCount < spec->count)) {
      if (p_atomic_inc_return(&panvk_d3d12_layout_support_logs[set]) == 1)
         mesa_loge("panvk_d3d12: binding layout set %u rejected: descriptor "
                   "type 0x%x, descriptor count %u; support reports supported "
                   "%u, max variable count %u",
                   set, (unsigned)spec->type, desc_total,
                   (unsigned)support.supported,
                   variable_support.maxVariableDescriptorCount);
      free(bindings);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   result = device->vk.dispatch_table.CreateDescriptorSetLayout(
      handle, &create_info, NULL, out_layout);
   free(bindings);
   if (result != VK_SUCCESS) {
      if (p_atomic_inc_return(&panvk_d3d12_layout_create_logs[set]) == 1)
         mesa_loge("panvk_d3d12: binding layout set %u create failed: "
                   "descriptor type 0x%x, descriptor count %u, VkResult %d",
                   set, (unsigned)spec->type, desc_total, (int)result);
      return result;
   }

   return VK_SUCCESS;
}

void
panvk_d3d12_internal_binding_layouts_destroy(
   struct panvk_device *device, struct panvk_d3d12_binding_layouts *layouts)
{
   if (device == NULL || layouts == NULL)
      return;

   const VkDevice handle = panvk_device_to_handle(device);
   /* 按建的相反次序收回：建布局时从第 0 套往第 3 套建，失败收尾与调用方销毁
    * 都从第 3 套往第 0 套放。 */
   for (uint32_t set = PANVK_D3D12_BINDING_LAYOUT_COUNT; set-- > 0;) {
      if (layouts->set_layouts[set] == VK_NULL_HANDLE)
         continue;
      device->vk.dispatch_table.DestroyDescriptorSetLayout(
         handle, layouts->set_layouts[set], NULL);
      layouts->set_layouts[set] = VK_NULL_HANDLE;
   }
}

VkResult
panvk_d3d12_internal_binding_layouts_create(
   struct panvk_device *device, struct panvk_d3d12_binding_layouts *out_layouts)
{
   if (device == NULL || out_layouts == NULL) {
      if (p_atomic_inc_return(&panvk_d3d12_layout_params_logs) == 1)
         mesa_loge("panvk_d3d12: binding layouts create rejected: device is "
                   "%s, out_layouts is %s; the call needs non-null objects",
                   device == NULL ? "NULL" : "valid",
                   out_layouts == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   memset(out_layouts, 0, sizeof(*out_layouts));

   for (uint32_t set = 0; set < PANVK_D3D12_BINDING_LAYOUT_COUNT; set++) {
      VkResult result = panvk_d3d12_layout_create_one(
         device, set, &out_layouts->set_layouts[set]);
      if (result != VK_SUCCESS) {
         panvk_d3d12_internal_binding_layouts_destroy(device, out_layouts);
         return result;
      }
   }

   return VK_SUCCESS;
}

/* 越界行为固定：存储缓冲与统一缓冲按 robustBufferAccess、图像按
 * robustImageAccess；顶点属性的越界由输入布局与硬件处理，不在着色器编译里，按
 * 关闭处理；空描述符的两项与 vk_robustness_disabled 的默认相同（well-defined，
 * 不依赖 robustness）。D3D12 的越界读写不产生设备丢失，编译期就要把 bounds
 * check 编进去。计算与图形两个入口用同一份。 */
static const struct vk_pipeline_robustness_state panvk_d3d12_robustness = {
   .storage_buffers =
      VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT,
   .uniform_buffers =
      VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT,
   .vertex_inputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
   .images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_ROBUST_IMAGE_ACCESS_EXT,
   .null_uniform_buffer_descriptor = true,
   .null_storage_buffer_descriptor = true,
};

const struct vk_pipeline_robustness_state *
panvk_d3d12_shader_robustness(void)
{
   return &panvk_d3d12_robustness;
}

bool
panvk_d3d12_binding_layouts_ready(
   const struct panvk_d3d12_binding_layouts *binding_layouts)
{
   if (binding_layouts == NULL)
      return false;

   for (uint32_t i = 0; i < PANVK_D3D12_BINDING_LAYOUT_COUNT; i++) {
      if (binding_layouts->set_layouts[i] == VK_NULL_HANDLE)
         return false;
   }

   return true;
}

/* 降级回调的登记表（声明与约定在 panvk_d3d12.h）：每台登记过的内部逻辑设备一项，
 * 单链表，用一把进程内的锁保护。登记、撤销与编译入口取回调都在锁内读写表，取到的
 * 回调复制出来后即放锁：回调是前端的函数，不随设备拆除失效。表只记设备指针，不
 * 读设备的内容；前端在拆逻辑设备之前撤销登记（d3d12_shader_panvk.c 的拆布局一步），
 * 表里因此不留指向已拆设备的项，之后在同一地址建出的设备不会继承登记。 */
struct panvk_d3d12_lowering_entry {
   const struct panvk_device *device;
   panvk_d3d12_nir_lower_fn fn;
   struct panvk_d3d12_lowering_entry *next;
};

static simple_mtx_t panvk_d3d12_lowering_lock = SIMPLE_MTX_INITIALIZER;
static struct panvk_d3d12_lowering_entry *panvk_d3d12_lowering_list;

VkResult
panvk_d3d12_shader_nir_lowering_register(struct panvk_device *device,
                                         panvk_d3d12_nir_lower_fn fn)
{
   struct panvk_d3d12_lowering_entry *entry;

   if (device == NULL || fn == NULL) {
      if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_LOWERING_PARAMS))
         mesa_loge("panvk_d3d12: shader lowering register rejected: device is "
                   "%s, fn is %s; the call needs a device and a callback",
                   device == NULL ? "NULL" : "valid",
                   fn == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 新项在锁外分配，查重与插入在同一段锁内：两次登记同一设备并发时只留一项。
    * 已有该设备的项时改它的回调，新项释放。 */
   struct panvk_d3d12_lowering_entry *fresh = calloc(1, sizeof(*fresh));
   if (fresh == NULL) {
      if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_LOWERING_ALLOC))
         mesa_loge("panvk_d3d12: shader lowering register failed: device %p, "
                   "allocation size %zu",
                   (const void *)device, sizeof(*fresh));
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   fresh->device = device;
   fresh->fn = fn;

   simple_mtx_lock(&panvk_d3d12_lowering_lock);
   for (entry = panvk_d3d12_lowering_list; entry != NULL; entry = entry->next) {
      if (entry->device == device)
         break;
   }
   if (entry != NULL) {
      entry->fn = fn;
   } else {
      fresh->next = panvk_d3d12_lowering_list;
      panvk_d3d12_lowering_list = fresh;
      fresh = NULL;
   }
   simple_mtx_unlock(&panvk_d3d12_lowering_lock);
   free(fresh);
   return VK_SUCCESS;
}

void
panvk_d3d12_shader_nir_lowering_unregister(struct panvk_device *device)
{
   struct panvk_d3d12_lowering_entry **link;
   struct panvk_d3d12_lowering_entry *entry = NULL;

   if (device == NULL)
      return;

   simple_mtx_lock(&panvk_d3d12_lowering_lock);
   for (link = &panvk_d3d12_lowering_list; *link != NULL; link = &(*link)->next) {
      if ((*link)->device == device) {
         entry = *link;
         *link = entry->next;
         break;
      }
   }
   simple_mtx_unlock(&panvk_d3d12_lowering_lock);
   free(entry);
}

/* 这台设备登记的降级回调；没有登记时回空。 */
static panvk_d3d12_nir_lower_fn
panvk_d3d12_lowering_get(const struct panvk_device *device)
{
   panvk_d3d12_nir_lower_fn fn = NULL;

   simple_mtx_lock(&panvk_d3d12_lowering_lock);
   for (const struct panvk_d3d12_lowering_entry *entry =
           panvk_d3d12_lowering_list;
        entry != NULL; entry = entry->next) {
      if (entry->device == device) {
         fn = entry->fn;
         break;
      }
   }
   simple_mtx_unlock(&panvk_d3d12_lowering_lock);
   return fn;
}

/* 码流开头的 OpCapability 逐条与内部逻辑设备启用的 SPIR-V 能力核对。生成函数只
 * 接受物理设备，因此堆上复制一份视图，把特性与扩展的报告换成逻辑设备的启用表；
 * 属性、核心版本与实例仍按原物理设备。Vulkan 的能力可用条件以创建着色器模块的
 * 逻辑设备为准，而 vk_spirv_to_nir 仍按物理设备取能力集：这里先拒绝未启用的能力，
 * 放行后的能力因此同时存在于两份能力集。
 *
 * SPIR-V 规范的模块布局规定 OpCapability 排在全部指令之前，见到第一条别的指令即停。
 * 指令字数为 0 或越过码流末尾时停下、不下结论，交 vk_spirv_to_nir 报解析失败。
 * 全部支持时回 VK_SUCCESS；否则回 VK_ERROR_FEATURE_NOT_PRESENT，*missing 是第一条
 * 不支持的能力。分配视图失败时写原因并回 VK_ERROR_OUT_OF_HOST_MEMORY。码流头已由
 * 调用方核对，按字节读，不要求对齐。lowered 为真（设备登记了降级回调）时另放行
 * SparseResidency 与 MinLod：两项由回调在 NIR 上降级掉，不交给 Mali 的编译器。
 * stage 是这次编译的阶段，决定 MeshShadingEXT 的放行条件（见下）。
 *
 * 层级 1.2 的两项能力（ShaderInvocationReorderEXT 与 RayTracingOpacityMicromapEXT）
 * 不另写例外：能力表按 vk.xml 的 spirvcapability 由扩展表放行，内部设备随物理设备的
 * 报告启用那两个扩展（panvk_d3d12_device.c），这里因此随扩展一起放行。 */
static VkResult
panvk_d3d12_spirv_caps_supported(const struct vk_device *device,
                                 VkShaderStageFlagBits stage,
                                 const void *spirv, size_t spirv_size,
                                 bool lowered, SpvCapability *missing)
{
   struct vk_physical_device *view =
      vk_alloc(&device->alloc, sizeof(*view), 8,
               VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
   if (view == NULL) {
      if (panvk_d3d12_shader_log_once(
             PANVK_D3D12_SHADER_LOG_CAPABILITY_ALLOC))
         mesa_loge("panvk_d3d12: shader compile capability view allocation "
                   "failed: device %p, spirv_size %zu, allocation size %zu",
                   (const void *)device, spirv_size, sizeof(*view));
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   *view = *device->physical;
   view->supported_features = device->enabled_features;
   view->supported_extensions = device->enabled_extensions;
   struct spirv_capabilities caps =
      vk_physical_device_get_spirv_capabilities(view);
   vk_free(&device->alloc, view);

   /* 例外一项：StencilExportEXT（像素着色器写 SV_StencilRef）。设备不报
    * VK_EXT_shader_stencil_export，但 FragStencilRefEXT 到 Mali 二进制的链路
    * 完整，D3D12 前端按 1004 的 ShaderSpecifiedStencilRef 决定写模板参考值的
    * 管线能否建成（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/ps-sysvals/ 的"PanVK
    * 一侧"）。这里放行，判定留给前端。 */
   caps.StencilExportEXT = true;
   /* 例外的第二组：带状态返回的读与逐采样钳制。PanVK 报 shaderResourceResidency 与
    * shaderResourceMinLod 为假，Mali 的纹理单元不给驻留状态、不收逐采样的最小
    * LOD；登记了降级回调的设备由回调按驻留表算状态、把钳制改成偏置或显式 LOD
    * （文档 rk3588gpu-win/docs/d3d12/tiled/tier2/）。spirv_to_nir 对这两项只写一行
    * "Unsupported SPIR-V capability" 的警告，仍然译成 NIR。 */
   if (lowered) {
      caps.SparseResidency = true;
      caps.MinLod = true;
   }
   /* MeshShadingEXT：Vulkan 的能力表（vk.xml）只按 VK_EXT_mesh_shader 扩展放行，
    * 不看特性。VK_EXT_mesh_shader 规定网格段要 meshShader、任务段另要
    * taskShader，这里按内部逻辑设备启用的这两项特性决定：网格段要 meshShader，
    * 任务段要 meshShader 与 taskShader；其余阶段的码流不会声明这项能力，
    * 声明了也按 meshShader 判。 */
   caps.MeshShadingEXT =
      device->enabled_features.meshShader &&
      (stage != VK_SHADER_STAGE_TASK_BIT_EXT ||
       device->enabled_features.taskShader);
   const uint8_t *bytes = spirv;
   const size_t words = spirv_size / 4;

   for (size_t i = 5; i < words;) {
      uint32_t word;
      memcpy(&word, bytes + i * 4, sizeof(word));
      const uint32_t count = word >> 16;
      const uint32_t opcode = word & 0xffffu;

      if (count == 0 || i + count > words || opcode != SpvOpCapability)
         break;
      if (count >= 2) {
         uint32_t cap;
         memcpy(&cap, bytes + (i + 1) * 4, sizeof(cap));
         if (!spirv_capabilities_get(&caps, (SpvCapability)cap)) {
            *missing = (SpvCapability)cap;
            return VK_ERROR_FEATURE_NOT_PRESENT;
         }
      }
      i += count;
   }
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_shader_spirv_to_nir_raw(struct panvk_device *device,
                                    VkShaderStageFlagBits stage,
                                    const void *spirv, size_t spirv_size,
                                    const char *entry_point,
                                    const VkSpecializationInfo *spec_info,
                                    struct nir_shader **out_nir)
{
   *out_nir = NULL;

   /* vk_spirv_to_nir 对长度与魔数用断言把关：不合法的输入在这里先拒绝，不让
    * 断言把进程停下来。魔数 0x07230203 是 SPIR-V 规范的首字；最短的合法码流是
    * 5 个字的头（20 字节）。按字节读首字，不要求调用方指针对齐。 */
   uint32_t first_word = 0;
   if (spirv_size >= sizeof(first_word))
      memcpy(&first_word, spirv, sizeof(first_word));
   if (spirv_size < 20 || spirv_size % 4 != 0 || first_word != 0x07230203u) {
      if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_SPIRV_HEADER))
         mesa_loge("panvk_d3d12: shader compile rejected: stage 0x%x, "
                   "spirv_size %zu, first word 0x%08x; the stream needs at "
                   "least 20 bytes, a multiple of 4 and the SPIR-V magic "
                   "0x07230203",
                   (unsigned)stage, spirv_size, first_word);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const struct vk_device_shader_ops *ops = device->vk.shader_ops;
   struct vk_physical_device *physical = device->vk.physical;
   const mesa_shader_stage mesa_stage = vk_to_mesa_shader_stage(stage);

   /* 码流声明的能力必须由内部逻辑设备启用：spirv_to_nir 对物理设备报告之外的
    * 能力只写一行警告仍然翻译，对物理设备报告、逻辑设备却未启用的能力同样不能
    * 交给后续编译。不进签名的系统值（SV_ViewID、SV_InnerCoverage 一类）只在这里
    * 看得到，前端的签名检查查不到它们。 */
   SpvCapability missing;
   /* 降级回调在这一次编译开头取一次，能力核对与调用用同一份。 */
   const panvk_d3d12_nir_lower_fn lower = panvk_d3d12_lowering_get(device);
   const VkResult caps_result = panvk_d3d12_spirv_caps_supported(
      &device->vk, stage, spirv, spirv_size, lower != NULL, &missing);
   if (caps_result == VK_ERROR_FEATURE_NOT_PRESENT) {
      if (panvk_d3d12_capability_log_once(missing)) {
         struct spirv_capabilities physical_caps =
            vk_physical_device_get_spirv_capabilities(physical);
         physical_caps.StencilExportEXT = true;
         const bool physical_reports =
            spirv_capabilities_get(&physical_caps, missing);
         const char *device_text =
            physical_reports ? "the physical device reports it"
                             : "the physical device does not report it either";
         /* 网格能力的拒绝写出两项特性在内部逻辑设备上的启用值。 */
         char mesh_text[160];
         mesh_text[0] = '\0';
         if (missing == SpvCapabilityMeshShadingEXT) {
            snprintf(mesh_text, sizeof(mesh_text),
                     "; needs meshShader%s, the internal device enables "
                     "meshShader=%u taskShader=%u",
                     stage == VK_SHADER_STAGE_TASK_BIT_EXT
                        ? " and taskShader for a task shader"
                        : "",
                     (unsigned)device->vk.enabled_features.meshShader,
                     (unsigned)device->vk.enabled_features.taskShader);
         }
         /* 层级 1.2 两项的拒绝写出要求的扩展与内部设备的启用值：两项能力都由
          * Vulkan 按扩展放行（vk.xml 的 spirvcapability），物理设备报告扩展、内部
          * 设备才启用它。 */
         char tier12_text[200];
         tier12_text[0] = '\0';
         if (missing == SpvCapabilityShaderInvocationReorderEXT ||
             missing == SpvCapabilityRayTracingOpacityMicromapEXT) {
            const bool ser =
               missing == SpvCapabilityShaderInvocationReorderEXT;
            snprintf(tier12_text, sizeof(tier12_text),
                     "; needs %s, the internal device enables the extension %u",
                     ser ? "VK_EXT_ray_tracing_invocation_reorder"
                         : "VK_EXT_opacity_micromap",
                     (unsigned)(ser
                        ? device->vk.enabled_extensions
                             .EXT_ray_tracing_invocation_reorder
                        : device->vk.enabled_extensions.EXT_opacity_micromap));
         }
         /* 长向量的拒绝要写清要求的能力与扩展。能力名表对未收录的编号回
          * "unknown"（本仓库的 SPIR-V 文法没有 LongVectorEXT 一项）：那种情况按
          * 编号写出，5425 另写 SPIR-V 能力名 LongVectorEXT；两句拼成同一行。 */
         const char *extra_text =
            (unsigned)missing == 5425u
               ? "; needs longVector (VK_EXT_shader_long_vector), not "
                 "supported by the GPU's Vulkan driver"
               : (tier12_text[0] != '\0' ? tier12_text : mesh_text);
         const char *name = spirv_capability_to_string(missing);

         if (strcmp(name, "unknown") != 0) {
            mesa_loge("panvk_d3d12: shader compile rejected: stage 0x%x, "
                      "spirv_size %zu: the module declares OpCapability %s "
                      "(%u), which the internal logical device does not enable "
                      "(%s)%s",
                      (unsigned)stage, spirv_size, name, (unsigned)missing,
                      device_text, extra_text);
         } else if ((unsigned)missing == 5425u) {
            mesa_loge("panvk_d3d12: shader compile rejected: stage 0x%x, "
                      "spirv_size %zu: the module declares capability 5425 "
                      "(LongVectorEXT), which the internal logical device does "
                      "not enable (%s)%s",
                      (unsigned)stage, spirv_size, device_text, extra_text);
         } else {
            mesa_loge("panvk_d3d12: shader compile rejected: stage 0x%x, "
                      "spirv_size %zu: the module declares capability %u, "
                      "which the internal logical device does not enable (%s)%s",
                      (unsigned)stage, spirv_size, (unsigned)missing,
                      device_text, extra_text);
         }
      }
      return caps_result;
   }
   if (caps_result != VK_SUCCESS)
      return caps_result;

   const struct nir_shader_compiler_options *nir_options =
      ops->get_nir_options(physical, mesa_stage, &panvk_d3d12_robustness);
   struct spirv_to_nir_options spirv_options =
      ops->get_spirv_options(physical, mesa_stage, &panvk_d3d12_robustness);
   /* 调试版（NDEBUG 未定义，本机与开发板都是 buildtype=debugoptimized）里
    * spirv_to_nir 的 _vtn_fail 在 longjmp 返回 NULL 之前先调用 os_break
    * （__debugbreak，STATUS_BREAKPOINT 0x80000003），没有调试器时进程停在断点
    * 上。编译在建设备与建管线状态的路径上，解析失败必须返回调用方并折算成
    * 错误。因此按 nir_spirv.h 为这个用途提供的选项跳过 os_break：入口名不在
    * 码流里（spirv_to_nir.c 的"找不到入口点"一条 vtn_fail）与其余解析失败都
    * 在这里返回空而不中断。 */
   spirv_options.skip_os_break_in_debug_build = true;

   nir_shader *nir =
      vk_spirv_to_nir(&device->vk, spirv, spirv_size, mesa_stage, entry_point,
                      spec_info, &spirv_options, nir_options, false, NULL);
   if (nir == NULL) {
      if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_SPIRV_TO_NIR))
         mesa_loge("panvk_d3d12: shader compile rejected: stage 0x%x, "
                   "spirv_size %zu, entry_point \"%s\": translating SPIR-V to "
                   "NIR failed",
                   (unsigned)stage, spirv_size, entry_point);
      return VK_ERROR_UNKNOWN;
   }

   /* 平铺资源层级 2 的降级：在 PanVK 的预处理之前，NIR 里还是 spirv_to_nir 交出的
    * 解引用与描述符形式。码流里没有带状态返回的读与 min_lod 时回调不改任何指令。 */
   if (lower != NULL)
      lower(nir, (uint32_t)spirv_options.ssbo_addr_format);

   *out_nir = nir;
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_shader_spirv_to_nir(struct panvk_device *device,
                                VkShaderStageFlagBits stage,
                                const void *spirv, size_t spirv_size,
                                const char *entry_point,
                                const VkSpecializationInfo *spec_info,
                                struct nir_shader **out_nir)
{
   /* 前半段与 panvk_d3d12_shader_spirv_to_nir_raw 只有一份：码流头检查、能力核对、
    * vk_spirv_to_nir 与层级 2 的降级。预处理只在这里做，走 raw 的调用方自己做
    * （光追管线取到阶段 NIR 之后由 PanVK 的管线预处理）。 */
   const VkResult result = panvk_d3d12_shader_spirv_to_nir_raw(
      device, stage, spirv, spirv_size, entry_point, spec_info, out_nir);
   if (result != VK_SUCCESS)
      return result;

   const struct vk_device_shader_ops *ops = device->vk.shader_ops;
   struct vk_physical_device *physical = device->vk.physical;

   if (ops->preprocess_nir != NULL)
      ops->preprocess_nir(physical, *out_nir, &panvk_d3d12_robustness);

   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_shader_compile(
   struct panvk_device *device, VkShaderStageFlagBits stage,
   const void *spirv, size_t spirv_size, const char *entry_point,
   const struct panvk_d3d12_binding_layouts *binding_layouts,
   uint32_t push_constant_size, bool capture_ir,
   struct panvk_shader **out_shader, struct panvk_d3d12_shader_info *out_info)
{
   /* 四套布局都必须是建好的句柄：编译时按它们算描述符集的信息，缺一套就会
    * 读到空指针。 */
   const bool layouts_ready = panvk_d3d12_binding_layouts_ready(binding_layouts);

   if (device == NULL || spirv == NULL || entry_point == NULL ||
       !layouts_ready || out_shader == NULL || out_info == NULL) {
      if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_PARAMS))
         mesa_loge("panvk_d3d12: shader compile rejected: device is %s, "
                   "spirv is %s, entry_point is %s, binding_layouts is %s "
                   "(set layouts %s), out_shader is %s, out_info is %s; the "
                   "call needs non-null objects and %u built set layouts",
                   device == NULL ? "NULL" : "valid",
                   spirv == NULL ? "NULL" : "valid",
                   entry_point == NULL ? "NULL" : "valid",
                   binding_layouts == NULL ? "NULL" : "valid",
                   layouts_ready ? "valid" : "incomplete",
                   out_shader == NULL ? "NULL" : "valid",
                   out_info == NULL ? "NULL" : "valid",
                   (unsigned)PANVK_D3D12_BINDING_LAYOUT_COUNT);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (stage != VK_SHADER_STAGE_COMPUTE_BIT) {
      if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_STAGE))
         mesa_loge("panvk_d3d12: shader compile rejected: stage 0x%x; only "
                   "VK_SHADER_STAGE_COMPUTE_BIT (0x%x) is supported",
                   (unsigned)stage, (unsigned)VK_SHADER_STAGE_COMPUTE_BIT);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   nir_shader *nir = NULL;
   VkResult result = panvk_d3d12_shader_spirv_to_nir(
      device, stage, spirv, spirv_size, entry_point, NULL, &nir);
   if (result != VK_SUCCESS)
      return result;

   const struct vk_device_shader_ops *ops = device->vk.shader_ops;
   const mesa_shader_stage mesa_stage = vk_to_mesa_shader_stage(stage);

   struct vk_descriptor_set_layout *layouts[PANVK_D3D12_BINDING_LAYOUT_COUNT];
   for (uint32_t i = 0; i < PANVK_D3D12_BINDING_LAYOUT_COUNT; i++)
      layouts[i] = vk_descriptor_set_layout_from_handle(
         binding_layouts->set_layouts[i]);

   /* 推送常量按一条范围交：阶段即 stage、偏移 0、长度 push_constant_size；
    * 为 0 表示没有推送常量，编译器按零长处理。 */
   const VkPushConstantRange push_range = {
      .stageFlags = stage,
      .offset = 0,
      .size = push_constant_size,
   };

   struct vk_shader_compile_info info = {
      .stage = mesa_stage,
      /* 与 vk_shader_compile_info_init 相同：集合布局各自独立，不要求与
       * 管线布局兼容。 */
      .flags = VK_SHADER_CREATE_INDEPENDENT_SETS_BIT_MESA,
      .nir = nir,
      .robustness = &panvk_d3d12_robustness,
      .set_layout_count = PANVK_D3D12_BINDING_LAYOUT_COUNT,
      .set_layouts = layouts,
      .push_constant_range_count = 1,
      .push_constant_ranges = &push_range,
   };
   /* 着色器注释的反汇编（模块文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/）：
    * capture_ir 为真时多留一份文本，PanVK 生成 asm_str 并在反序列化时读回。取值
    * 由调用方按参数给（D3D12 一侧是桥按 RK_D3D12_SHADER_ASM 的快照传），本入口
    * 不读前端的状态。 */
   if (capture_ir)
      info.flags |= VK_SHADER_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_MESA;

   /* state 传 NULL：没有管线状态，编译器按全动态的最保守口径编（vk_shader.h
    * 的约定）。enabled_features 传设备的启用特性表——panvk_d3d12_device.c 建
    * 内部设备时按物理设备报告取的交集（一百零六项，见 panvk_d3d12.h 的
    * panvk_d3d12_internal_enabled_features）——绘制读的
    * dev->vk.enabled_features 是同一份，编译与绘制按同一口径。传空在这里不是
    * 选项：PanVK 的编译回调把空当作全部未启用，编译出的口径会与绘制分岔
    * （写内存的收集、裁剪与剔除距离的固定槽都由这份启用特性决定）。
    * compile 无论成败都消耗 NIR，此后不再读 nir。 */
   struct vk_shader *vk_shader = NULL;
   result =
      ops->compile(&device->vk, 1, &info, NULL, &device->vk.enabled_features,
                   NULL, &vk_shader);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_COMPILE))
         mesa_loge("panvk_d3d12: shader compile failed: stage 0x%x, "
                   "entry_point \"%s\", compiler returned %d",
                   (unsigned)stage, entry_point, result);
      return result;
   }

   struct panvk_shader *shader =
      container_of(vk_shader, struct panvk_shader, vk);
   /* 计算阶段只有一个变体；二进制在编译时已上传，长度与工作组大小从这里取。
    * 共享内存字节数是编译器报的 wls_size（nir 的 shared_size）。空程序
    * （一条指令也没有）的 bin_size 是 0：mesa 的 Valhall 打包器让空程序保持
    * 零字节，PanVK 的 panvk_shader_upload 见到 0 就不上传代码块。 */
   const struct panvk_shader_variant *variant = panvk_shader_only_variant(shader);
   *out_shader = shader;
   *out_info = (struct panvk_d3d12_shader_info){
      .binary_size = variant->bin_size,
      .workgroup_x = variant->cs.local_size.x,
      .workgroup_y = variant->cs.local_size.y,
      .workgroup_z = variant->cs.local_size.z,
      .shared_size = variant->info.wls_size,
   };
   return VK_SUCCESS;
}

void
panvk_d3d12_internal_shader_destroy(struct panvk_device *device,
                                    struct panvk_shader *shader)
{
   if (device == NULL || shader == NULL)
      return;

   vk_shader_destroy(&device->vk, &shader->vk, NULL);
}

/* ---- 着色器摘要 --------------------------------------------------------------
 *
 * 把 D3D12 前端要读的着色器字段逐项复制成 struct panvk_d3d12_shader_summary
 * （panvk_d3d12.h），前端因此不必按某个架构展开 panvk_shader.h。本文件按
 * -DPAN_ARCH=10 编，读的偏移（变体数组、变体里的 info、cs、desc_info 与 bin_size）
 * 在 v10、v12、v13 上相同，由 panvk_vX_d3d12_layout_check.c 在每个架构的 PanVK 库里
 * 断言；软件变体 variants[PANVK_VS_VARIANT_SW] 的偏移随变体大小变，只在 v10 上对，
 * 见那个文件的说明。 */

/* 摘要的 varying 表与编译器的表同长、两项都能无损放进 uint32_t。 */
static_assert(PANVK_D3D12_SHADER_SUMMARY_VARYINGS == PAN_MAX_VARYINGS,
              "the summary varying tables have PAN_MAX_VARYINGS entries");
static_assert(sizeof(gl_varying_slot) <= sizeof(uint32_t) &&
                 sizeof(enum pipe_format) <= sizeof(uint32_t),
              "a varying slot and a pipe format fit the summary entry");

static void
panvk_d3d12_summary_varyings(const struct pan_shader_varying *src,
                             struct panvk_d3d12_shader_varying *dst)
{
   for (unsigned i = 0; i < PAN_MAX_VARYINGS; i++) {
      dst[i].location = (uint32_t)src[i].location;
      dst[i].format = (uint32_t)src[i].format;
   }
}

void
panvk_d3d12_internal_shader_summary(const struct panvk_shader *shader,
                                    struct panvk_d3d12_shader_summary *out)
{
   const struct panvk_shader_variant *variant;

   if (out == NULL)
      return;
   memset(out, 0, sizeof(*out));
   if (shader == NULL)
      return;

   /* 每个阶段都至少有变体 0：计算阶段只有它（panvk_shader_only_variant），图形各段
    * 的硬件变体也是它（panvk_shader_hw_variant）。 */
   variant = panvk_shader_hw_variant(shader);
   out->stage = (uint32_t)shader->vk.stage;
   out->binary_size = variant->bin_size;
   out->shared_size = variant->info.wls_size;
   out->used_set_mask = variant->desc_info.used_set_mask;
   out->writes_global = variant->info.writes_global;
   out->varyings_noperspective = variant->info.varyings.noperspective;
   panvk_d3d12_summary_varyings(variant->info.varyings.input,
                                out->varyings_input);
   panvk_d3d12_summary_varyings(variant->info.varyings.output,
                                out->varyings_output);

   /* info 的 vs/fs 与变体的 cs/fs 都是按阶段解释的联合，只读本阶段的那一支。 */
   switch (shader->vk.stage) {
   case MESA_SHADER_COMPUTE:
      out->workgroup_x = variant->cs.local_size.x;
      out->workgroup_y = variant->cs.local_size.y;
      out->workgroup_z = variant->cs.local_size.z;
      break;
   case MESA_SHADER_VERTEX:
      out->vertex_writes_point_size = variant->info.vs.writes_point_size;
      out->vertex_software_binary_size =
         shader->variants[PANVK_VS_VARIANT_SW].bin_size;
      break;
   case MESA_SHADER_FRAGMENT:
      out->fragment_writes_depth = variant->info.fs.writes_depth;
      out->fragment_writes_stencil = variant->info.fs.writes_stencil;
      out->fragment_writes_coverage = variant->info.fs.writes_coverage;
      out->fragment_sample_shading = variant->info.fs.sample_shading;
      out->fragment_early_fragment_tests =
         variant->info.fs.early_fragment_tests;
      break;
   default:
      break;
   }
}

/* ---- 管线一节：着色器注释的逐段统计与反汇编 --------------------------------- */

/* 一项可执行文件统计的值换成文本（按 VkPipelineExecutableStatisticKHR 的格式：
 * 布尔写 0/1，整数原值，浮点按 %g）。 */
static void
panvk_d3d12_comment_stat_value(const VkPipelineExecutableStatisticKHR *stat,
                               char *out, size_t size)
{
   switch (stat->format) {
   case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
      snprintf(out, size, "%u", stat->value.b32 ? 1u : 0u);
      break;
   case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
      snprintf(out, size, "%lld", (long long)stat->value.i64);
      break;
   case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
      snprintf(out, size, "%llu", (unsigned long long)stat->value.u64);
      break;
   case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR:
      snprintf(out, size, "%g", stat->value.f64);
      break;
   default:
      snprintf(out, size, "?");
      break;
   }
}

/* 一段的统计与内部表示：第 0 个可执行文件（顶点段的硬件变体，与绘制用的一份
 * 相同）。反汇编取内部表示里名为 "Assembly" 的一项；没留反汇编时传 NULL。 */
static VkResult
panvk_d3d12_comment_stage_describe(struct panvk_device *device,
                                   struct vk_shader *shader,
                                   struct panvk_d3d12_comment_sink *sink,
                                   const char *stage_name)
{
   const struct vk_shader_ops *ops = shader->ops;
   VkPipelineExecutableStatisticKHR *stats = NULL;
   VkPipelineExecutableInternalRepresentationKHR *irs = NULL;
   char *assembly = NULL;
   uint32_t count = 0;
   uint32_t filled = 0;
   VkResult result;
   unsigned i;

   if (ops == NULL || ops->get_executable_statistics == NULL ||
       ops->get_executable_internal_representations == NULL) {
      if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_COMMENT))
         mesa_loge("panvk_d3d12: shader comment: stage \"%s\" shader %p has no "
                   "executable statistics or internal representations entry",
                   stage_name, (void *)shader);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   result = ops->get_executable_statistics(&device->vk, shader, 0, &count, NULL);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_COMMENT))
         mesa_loge("panvk_d3d12: shader comment: stage \"%s\" shader %p, "
                   "executable 0 statistics count failed: %d",
                   stage_name, (void *)shader, (int)result);
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   if (count != 0) {
      stats = calloc(count, sizeof(*stats));
      if (stats == NULL)
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      /* 第二次调用的计数是数组的容量（VK_OUTARRAY 按它写），交回时改成写了几项；
       * 传 0 时一项也不写、回 VK_INCOMPLETE。 */
      filled = count;
      result = ops->get_executable_statistics(&device->vk, shader, 0, &filled,
                                              stats);
      if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
         free(stats);
         if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_COMMENT))
            mesa_loge("panvk_d3d12: shader comment: stage \"%s\" shader %p, "
                      "statistics of executable 0 failed: %d",
                      stage_name, (void *)shader, (int)result);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      for (i = 0; i < filled; i++) {
         char value[64];

         panvk_d3d12_comment_stat_value(&stats[i], value, sizeof(value));
         sink->stat(sink->context, stats[i].name, value);
      }
      free(stats);
   }

   count = 0;
   result = ops->get_executable_internal_representations(
      &device->vk, shader, 0, &count, NULL);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_COMMENT))
         mesa_loge("panvk_d3d12: shader comment: stage \"%s\" shader %p, "
                   "internal representation count failed: %d", stage_name,
                   (void *)shader, (int)result);
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   if (count != 0) {
      irs = calloc(count, sizeof(*irs));
      if (irs == NULL)
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      /* 同上：容量是 count。第三次调用沿用这次交回的项数。 */
      filled = count;
      result = ops->get_executable_internal_representations(
         &device->vk, shader, 0, &filled, irs);
      if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
         free(irs);
         if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_COMMENT))
            mesa_loge("panvk_d3d12: shader comment: stage \"%s\" shader %p, "
                      "internal representations of executable 0 failed: %d",
                      stage_name, (void *)shader, (int)result);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      for (i = 0; i < filled; i++) {
         if (strcmp(irs[i].name, "Assembly") != 0)
            continue;
         if (irs[i].isText == VK_FALSE || irs[i].dataSize == 0)
            break;
         assembly = malloc(irs[i].dataSize);
         if (assembly == NULL) {
            free(irs);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
         }
         irs[i].pData = assembly;
         result = ops->get_executable_internal_representations(
            &device->vk, shader, 0, &filled, irs);
         if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
            free(assembly);
            assembly = NULL;
         }
         break;
      }
      free(irs);
   }

   sink->assembly(sink->context, assembly);
   free(assembly);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_pipeline_describe(
   struct panvk_device *device,
   const struct panvk_d3d12_comment_pipeline *pipeline,
   struct panvk_d3d12_comment_sink *sink)
{
   unsigned i;

   if (device == NULL || pipeline == NULL || sink == NULL ||
       pipeline->stage_count == 0 || pipeline->stages == NULL ||
       sink->stage == NULL || sink->stat == NULL || sink->assembly == NULL) {
      if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_COMMENT))
         mesa_loge("panvk_d3d12: shader comment: invalid argument: device %p, "
                   "pipeline %p, sink %p, stage count %u, stage table %p, "
                   "callbacks %p/%p/%p",
                   (void *)device, (const void *)pipeline, (void *)sink,
                   pipeline != NULL ? pipeline->stage_count : 0u,
                   pipeline != NULL ? (const void *)pipeline->stages : NULL,
                   sink != NULL ? (void *)sink->stage : NULL,
                   sink != NULL ? (void *)sink->stat : NULL,
                   sink != NULL ? (void *)sink->assembly : NULL);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   for (i = 0; i < pipeline->stage_count; i++) {
      const struct panvk_d3d12_comment_stage *stage = &pipeline->stages[i];
      const char *name = stage->name != NULL ? stage->name : "(unnamed)";
      struct panvk_shader *shader = stage->shader;
      VkResult result;

      if (shader == NULL) {
         if (panvk_d3d12_shader_log_once(PANVK_D3D12_SHADER_LOG_COMMENT))
            mesa_loge("panvk_d3d12: shader comment: stage \"%s\" hash "
                      "0x%016llx has a NULL PanVK shader object",
                      name, (unsigned long long)stage->hash);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      sink->stage(sink->context, name, stage->hash);
      result = panvk_d3d12_comment_stage_describe(device, &shader->vk, sink,
                                                 name);
      if (result != VK_SUCCESS)
         return result;
   }
   return VK_SUCCESS;
}

#endif /* PAN_WDDM */
