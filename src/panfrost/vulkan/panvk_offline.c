/*
 * Copyright (C) 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：CMP-AI-BENCH、CMP-AI-PERF

#include "genxml/gen_macros.h"

#include "panvk_offline.h"
#include "panvk_shader.h"

#include "nir_serialize.h"
#include "util/blob.h"
#include "util/list.h"
#include "vk_alloc.h"
#include "vk_object.h"
#include "vk_shader.h"

#include "pan_format.h"
#include "pan_props.h"

/* 空的内核设备操作表：物理设备的属性函数查表里有没有某项操作，表本身不能没有。
 * 每一项都是 NULL，离线设备不做任何内核调用。 */
static const struct pan_kmod_ops offline_kmod_ops = {0};

bool
panvk_per_arch(offline_init)(struct panvk_offline *o, uint32_t gpu_id,
                             uint32_t gpu_variant, uint64_t shader_present,
                             char *err, size_t err_size)
{
   memset(o, 0, sizeof(*o));

   if (pan_arch(gpu_id) != PAN_ARCH) {
      snprintf(err, err_size, "gpu_id=0x%08x is arch %u, this build is arch %u",
               gpu_id, pan_arch(gpu_id), (unsigned)PAN_ARCH);
      return false;
   }

   const struct pan_model *model = pan_get_model(gpu_id, gpu_variant);
   if (model == NULL) {
      snprintf(err, err_size,
               "no model for gpu_id=0x%08x gpu_variant=0x%x in the model table",
               gpu_id, gpu_variant);
      return false;
   }

   /* 预处理按 shader_present 的最高位内联核号上限，0 没有意义 */
   if (shader_present == 0) {
      snprintf(err, err_size, "shader_present=0");
      return false;
   }

   /* 实例：只为让运行时的日志函数能走通（它查两张回调表是否为空） */
   vk_object_base_instance_init(&o->instance.vk, &o->instance.vk.base,
                                VK_OBJECT_TYPE_INSTANCE);
   o->instance.vk.alloc = *vk_default_allocator();
   /* 日志函数要求对象是"应用可见"的，否则当成驱动内部错误断言 */
   o->instance.vk.base.client_visible = true;
   list_inithead(&o->instance.vk.debug_report.callbacks);
   list_inithead(&o->instance.vk.debug_utils.instance_callbacks);
   list_inithead(&o->instance.vk.debug_utils.callbacks);

   /* 内核设备：着色器编译只读这三项。其余属性（线程数上限、时间戳等）只进
    * 物理设备上报的限制，不进编译，保持 0。 */
   o->kmod_dev.fd = -1;
   o->kmod_dev.ops = &offline_kmod_ops;
   o->kmod_dev.props.gpu_id = gpu_id;
   o->kmod_dev.props.gpu_variant = gpu_variant;
   o->kmod_dev.props.shader_present = shader_present;

   /* 物理设备：支持的扩展、特性与属性由驱动建物理设备时用的同一组函数填，
    * SPIR-V 的能力集与子组大小都从这里来 */
   vk_object_base_instance_init(&o->instance.vk, &o->pdev.vk.base,
                                VK_OBJECT_TYPE_PHYSICAL_DEVICE);
   o->pdev.vk.base.client_visible = true;
   o->pdev.vk.instance = &o->instance.vk;
   o->pdev.kmod.dev = &o->kmod_dev;
   o->pdev.model = model;
   o->pdev.formats.all = pan_format_table(PAN_ARCH);
   o->pdev.formats.blendable = pan_blendable_format_table(PAN_ARCH);
   panvk_per_arch(get_physical_device_extensions)(
      &o->pdev, &o->pdev.vk.supported_extensions);
   panvk_per_arch(get_physical_device_features)(
      &o->instance, &o->pdev, &o->pdev.vk.supported_features);
   panvk_per_arch(get_physical_device_properties)(&o->instance, &o->pdev,
                                                  &o->pdev.vk.properties);

   /* 应用建实例时申请的 API 版本：按设备支持的最高版本算。运行时用它判断 SPIR-V 的
    * 能力是否可用，不可用时只告警，不改变转出来的 NIR。 */
   o->instance.vk.app_info.api_version = o->pdev.vk.properties.apiVersion;

   /* 逻辑设备：已启用的特性清零，由调用者按应用的做法打开 */
   vk_object_base_init(&o->dev.vk, &o->dev.vk.base, VK_OBJECT_TYPE_DEVICE);
   o->dev.vk.base.client_visible = true;
   o->dev.vk.physical = &o->pdev.vk;
   o->dev.vk.alloc = *vk_default_allocator();
   o->dev.vk.shader_ops = &panvk_per_arch(device_shader_ops);

   return true;
}

VkResult
panvk_per_arch(offline_stage_to_nir)(
   struct panvk_offline *o, const VkPipelineShaderStageCreateInfo *stage_info,
   const void *pipeline_pNext, struct vk_pipeline_robustness_state *rs,
   void (*after_spirv)(const nir_shader *nir, void *data), void *data,
   nir_shader **nir_out)
{
   struct vk_device *device = &o->dev.vk;
   const struct vk_device_shader_ops *ops = device->shader_ops;
   const mesa_shader_stage stage = vk_to_mesa_shader_stage(stage_info->stage);

   vk_pipeline_robustness_state_fill(device, rs, pipeline_pNext,
                                     stage_info->pNext);

   const struct nir_shader_compiler_options *nir_options =
      ops->get_nir_options(device->physical, stage, rs);
   const struct spirv_to_nir_options spirv_options =
      ops->get_spirv_options(device->physical, stage, rs);

   nir_shader *nir;
   VkResult result = vk_pipeline_shader_stage_to_nir(
      device, 0, stage_info, &spirv_options, nir_options, NULL, &nir);
   if (result != VK_SUCCESS)
      return result;

   if (after_spirv != NULL)
      after_spirv(nir, data);

   ops->preprocess_nir(device->physical, nir, rs);

   struct blob blob;
   blob_init(&blob);
   nir_serialize(&blob, nir, false);
   ralloc_free(nir);
   if (blob.out_of_memory) {
      blob_finish(&blob);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   struct blob_reader reader;
   blob_reader_init(&reader, blob.data, blob.size);
   nir = nir_deserialize(NULL, nir_options, &reader);
   const bool overrun = reader.overrun;
   blob_finish(&blob);
   if (overrun) {
      ralloc_free(nir);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   *nir_out = nir;
   return VK_SUCCESS;
}
