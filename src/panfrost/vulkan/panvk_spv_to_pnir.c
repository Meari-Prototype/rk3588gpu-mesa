/*
 * Copyright (C) 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-SPV

/*
 * panvk_spv_to_pnir：在电脑上把计算着色器的 SPIR-V 变成着色器转储（.pnir）。
 *
 * 用途：没有开发板时，从应用的着色器源码造出与开发板转储等价的语料，供
 * pan_nir_replay 重放。每个管线由一份"旁注"文件描述（SPIR-V、specialization
 * 常量、描述符绑定、子组大小等，格式见 usage()）。
 *
 * 做法：用离线设备（panvk_offline.h）走驱动建计算管线时的同一条路径，一直到
 * pan_shader_compile；转储由编译入口在设了 PAN_NIR_DUMP_DIR 时自己写出，与开发板
 * 写转储的是同一段代码。本文件不含降低步骤，只负责读旁注、建描述符集布局、
 * 调驱动的函数。
 */

#include "genxml/gen_macros.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "panvk_descriptor_set_layout.h"
#include "panvk_entrypoints.h"
#include "panvk_offline.h"
#include "panvk_shader.h"

#include "compiler/glsl_types.h"
#include "nir.h"
#include "util/ralloc.h"
#include "vk_descriptor_set_layout.h"
#include "vk_extensions.h"
#include "vk_shader.h"

#define XXH_INLINE_ALL
#include "util/xxhash.h"

#define NOTE_MAX_SPEC     64
#define NOTE_MAX_BINDINGS 64
#define NOTE_MAX_SETS     4

struct binding {
   uint32_t set;
   uint32_t binding;
   VkDescriptorType type;
   uint32_t count;
};

/* 一份旁注的内容 */
struct note {
   char name[256];
   char spv_path[1024];
   char entry[64];

   uint32_t spec_count;
   VkSpecializationMapEntry spec_map[NOTE_MAX_SPEC];
   uint32_t spec_data[NOTE_MAX_SPEC];

   uint32_t required_subgroup_size;
   bool full_subgroups;
   bool varying_subgroups;

   /* 没有 buffers 与 binding 行时为 false：绑定按 SPIR-V 的声明取 */
   bool has_bindings;
   uint32_t binding_count;
   struct binding bindings[NOTE_MAX_BINDINGS];

   bool has_robustness;
   VkPipelineRobustnessBufferBehaviorEXT robust_storage;
   VkPipelineRobustnessBufferBehaviorEXT robust_uniform;

   struct vk_features features;
};

/* 影响计算着色器编译的设备特性。别的特性不进编译，旁注里写了就拒绝，避免
 * 使用者以为它生效 */
static const struct {
   const char *name;
   size_t offset;
} feature_table[] = {
   {"nullDescriptor", offsetof(struct vk_features, nullDescriptor)},
   {"robustBufferAccess", offsetof(struct vk_features, robustBufferAccess)},
   {"robustBufferAccess2", offsetof(struct vk_features, robustBufferAccess2)},
   {"robustImageAccess", offsetof(struct vk_features, robustImageAccess)},
   {"robustImageAccess2", offsetof(struct vk_features, robustImageAccess2)},
};

static const struct {
   const char *name;
   VkDescriptorType type;
} binding_type_table[] = {
   {"ssbo", VK_DESCRIPTOR_TYPE_STORAGE_BUFFER},
   {"ubo", VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER},
   {"sampler", VK_DESCRIPTOR_TYPE_SAMPLER},
   {"texture", VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE},
   {"combined", VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER},
   {"image", VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
   /* 加速结构描述符：SPIR-V 反射不收这一类（NIR 里是普通 uniform 变量），带光线
    * 查询的着色器要在旁注里逐个写 binding 行 */
   {"accel", VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR},
};

static const struct {
   const char *name;
   VkPipelineRobustnessBufferBehaviorEXT behavior;
} robust_table[] = {
   {"default", VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DEVICE_DEFAULT_EXT},
   {"disabled", VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT},
   {"robust", VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT},
   {"robust2",
    VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT},
};

/* --device-info 写出的物理设备特性与属性：应用按它们选着色器变体、定常量、
 * 拼着色器的前导宏。造语料的脚本读这份输出，不另记一份驱动的取值。 */
#define DEVICE_INFO_FEATURES(X)                                                \
   X(robustBufferAccess)                                                       \
   X(robustBufferAccess2)                                                      \
   X(nullDescriptor)                                                           \
   X(pipelineRobustness)                                                       \
   X(shaderInt16)                                                              \
   X(shaderInt64)                                                              \
   X(shaderInt8)                                                               \
   X(shaderFloat16)                                                            \
   X(storageBuffer16BitAccess)                                                 \
   X(uniformAndStorageBuffer16BitAccess)                                       \
   X(storageBuffer8BitAccess)                                                  \
   X(uniformAndStorageBuffer8BitAccess)                                        \
   X(shaderIntegerDotProduct)                                                  \
   X(shaderSubgroupExtendedTypes)                                              \
   X(subgroupSizeControl)                                                      \
   X(computeFullSubgroups)                                                     \
   X(maintenance4)                                                             \
   X(shaderImageInt64Atomics)                                                  \
   X(storageInputOutput16)

#define DEVICE_INFO_PROPERTIES(X)                                              \
   X(apiVersion)                                                               \
   X(vendorID)                                                                 \
   X(driverID)                                                                 \
   X(subgroupSize)                                                             \
   X(minSubgroupSize)                                                          \
   X(maxSubgroupSize)                                                          \
   X(subgroupSupportedOperations)                                              \
   X(subgroupSupportedStages)                                                  \
   X(requiredSubgroupSizeStages)                                               \
   X(maxComputeSharedMemorySize)                                               \
   X(shaderRoundingModeRTEFloat16)                                             \
   X(shaderDenormPreserveFloat16)                                              \
   X(integerDotProduct4x8BitPackedSignedAccelerated)                           \
   X(integerDotProduct16BitSignedAccelerated)

static void
print_device_info(const struct panvk_offline *o)
{
   const struct vk_features *f = &o->pdev.vk.supported_features;
   const struct vk_properties *p = &o->pdev.vk.properties;

   printf("gpu_id 0x%08x\n", o->kmod_dev.props.gpu_id);
#define X(name) printf("feature " #name " %u\n", (unsigned)f->name);
   DEVICE_INFO_FEATURES(X)
#undef X
#define X(name) printf("property " #name " %u\n", (unsigned)p->name);
   DEVICE_INFO_PROPERTIES(X)
#undef X
   for (unsigned i = 0; i < VK_DEVICE_EXTENSION_COUNT; i++) {
      if (o->pdev.vk.supported_extensions.extensions[i]) {
         printf("extension %s %u\n", vk_device_extensions[i].extensionName,
                vk_device_extensions[i].specVersion);
      }
   }
}

static void
usage(void)
{
   fprintf(stderr,
      "usage: panvk_spv_to_pnir --out <dir> [--gpu-id <hex>] "
      "[--gpu-variant <hex>]\n"
      "                         [--shader-present <hex>] <note>...\n"
      "       panvk_spv_to_pnir --device-info [--gpu-id <hex>] "
      "[--gpu-variant <hex>]\n"
      "\n"
      "--device-info prints the physical device features, properties and\n"
      "extensions the driver reports for this GPU, one per line.\n"
      "\n"
      "Each note file describes one compute pipeline, one item per line:\n"
      "  name <pipeline name>              (required)\n"
      "  spv <file>                        (required, relative to the note)\n"
      "  entry <entry point>               (default: main)\n"
      "  spec <constant id> <u32 value>    (repeatable)\n"
      "  subgroup <requiredSubgroupSize>   (0 or absent: not requested)\n"
      "  full_subgroups <0|1>\n"
      "  varying_subgroups <0|1>\n"
      "  buffers <set> <count>             storage buffers at bindings "
      "0..count-1\n"
      "  binding <set> <binding> "
      "<ssbo|ubo|sampler|texture|combined|image|accel> <count>\n"
      "  robust <storage|uniform> <default|disabled|robust|robust2>\n"
      "  feature <nullDescriptor|robustBufferAccess|robustBufferAccess2|\n"
      "           robustImageAccess|robustImageAccess2> <0|1>\n"
      "Without buffers/binding lines the bindings are taken from the "
      "SPIR-V.\n"
      "Lines starting with # are comments.\n"
      "\n"
      "Output: <dir>/<hash>.pnir and <dir>/index.txt (same as "
      "PAN_NIR_DUMP_DIR on\n"
      "the board), <dir>/pipelines.txt (hash, binary size, pipeline name), "
      "and the\n"
      "same line on stdout.\n");
}

static bool
note_add_binding(struct note *n, uint32_t set, uint32_t binding,
                 VkDescriptorType type, uint32_t count, char *err,
                 size_t err_size)
{
   if (set >= NOTE_MAX_SETS) {
      snprintf(err, err_size, "set=%u, limit is %u", set, NOTE_MAX_SETS - 1);
      return false;
   }
   if (n->binding_count >= NOTE_MAX_BINDINGS) {
      snprintf(err, err_size, "more than %u bindings", NOTE_MAX_BINDINGS);
      return false;
   }
   for (uint32_t i = 0; i < n->binding_count; i++) {
      if (n->bindings[i].set == set && n->bindings[i].binding == binding) {
         snprintf(err, err_size, "set=%u binding=%u given twice", set, binding);
         return false;
      }
   }
   n->bindings[n->binding_count++] = (struct binding){
      .set = set,
      .binding = binding,
      .type = type,
      .count = count,
   };
   return true;
}

/* 读一份旁注。被拒绝时返回 false，err 里是行号、字段与取值 */
static bool
note_read(const char *path, struct note *n, char *err, size_t err_size)
{
   FILE *f = fopen(path, "r");
   if (f == NULL) {
      snprintf(err, err_size, "cannot open note: errno=%d", errno);
      return false;
   }

   memset(n, 0, sizeof(*n));
   strcpy(n->entry, "main");

   /* spv 的路径相对旁注所在的目录 */
   size_t dir_len = 0;
   for (size_t i = 0; path[i] != '\0'; i++) {
      if (path[i] == '/' || path[i] == '\\')
         dir_len = i + 1;
   }

   char line[2048], reason[256] = "";
   unsigned lineno = 0;
   bool ok = true;

   while (ok && fgets(line, sizeof(line), f) != NULL) {
      char key[32], a[1024], b[64], c[64];
      unsigned u0, u1, u2;

      lineno++;
      line[strcspn(line, "\r\n")] = '\0';
      if (line[0] == '\0' || line[0] == '#')
         continue;
      if (sscanf(line, "%31s", key) != 1)
         continue;

      if (strcmp(key, "name") == 0 && sscanf(line, "%*s %255s", a) == 1) {
         strcpy(n->name, a);
      } else if (strcmp(key, "spv") == 0 &&
                 sscanf(line, "%*s %1023[^\n]", a) == 1) {
         const bool absolute =
            a[0] == '/' || a[0] == '\\' || (a[0] != '\0' && a[1] == ':');
         if (snprintf(n->spv_path, sizeof(n->spv_path), "%.*s%s",
                      absolute ? 0 : (int)dir_len, path, a) >=
             (int)sizeof(n->spv_path)) {
            snprintf(reason, sizeof(reason), "spv path too long");
            ok = false;
         }
      } else if (strcmp(key, "entry") == 0 &&
                 sscanf(line, "%*s %63s", a) == 1) {
         strcpy(n->entry, a);
      } else if (strcmp(key, "spec") == 0 &&
                 sscanf(line, "%*s %u %u", &u0, &u1) == 2) {
         if (n->spec_count >= NOTE_MAX_SPEC) {
            snprintf(reason, sizeof(reason), "more than %u spec lines",
                     NOTE_MAX_SPEC);
            ok = false;
         } else {
            n->spec_map[n->spec_count] = (VkSpecializationMapEntry){
               .constantID = u0,
               .offset = n->spec_count * sizeof(uint32_t),
               .size = sizeof(uint32_t),
            };
            n->spec_data[n->spec_count++] = u1;
         }
      } else if (strcmp(key, "subgroup") == 0 &&
                 sscanf(line, "%*s %u", &u0) == 1) {
         if (u0 != 0 && (!util_is_power_of_two_nonzero(u0) || u0 > 128)) {
            snprintf(reason, sizeof(reason),
                     "subgroup=%u, expected 0 or a power of two up to 128", u0);
            ok = false;
         }
         n->required_subgroup_size = u0;
      } else if (strcmp(key, "full_subgroups") == 0 &&
                 sscanf(line, "%*s %u", &u0) == 1) {
         n->full_subgroups = u0 != 0;
      } else if (strcmp(key, "varying_subgroups") == 0 &&
                 sscanf(line, "%*s %u", &u0) == 1) {
         n->varying_subgroups = u0 != 0;
      } else if (strcmp(key, "buffers") == 0 &&
                 sscanf(line, "%*s %u %u", &u0, &u1) == 2) {
         n->has_bindings = true;
         for (unsigned i = 0; ok && i < u1; i++) {
            ok = note_add_binding(n, u0, i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                  1, reason, sizeof(reason));
         }
      } else if (strcmp(key, "binding") == 0 &&
                 sscanf(line, "%*s %u %u %63s %u", &u0, &u1, b, &u2) == 4) {
         unsigned t;
         for (t = 0; t < ARRAY_SIZE(binding_type_table); t++) {
            if (strcmp(b, binding_type_table[t].name) == 0)
               break;
         }
         if (t == ARRAY_SIZE(binding_type_table) || u2 == 0) {
            snprintf(reason, sizeof(reason),
                     "binding type=%s count=%u not accepted", b, u2);
            ok = false;
         } else {
            n->has_bindings = true;
            ok = note_add_binding(n, u0, u1, binding_type_table[t].type, u2,
                                  reason, sizeof(reason));
         }
      } else if (strcmp(key, "robust") == 0 &&
                 sscanf(line, "%*s %63s %63s", b, c) == 2) {
         unsigned t;
         for (t = 0; t < ARRAY_SIZE(robust_table); t++) {
            if (strcmp(c, robust_table[t].name) == 0)
               break;
         }
         if (t == ARRAY_SIZE(robust_table)) {
            snprintf(reason, sizeof(reason), "robust behavior=%s unknown", c);
            ok = false;
         } else if (strcmp(b, "storage") == 0) {
            n->robust_storage = robust_table[t].behavior;
            n->has_robustness = true;
         } else if (strcmp(b, "uniform") == 0) {
            n->robust_uniform = robust_table[t].behavior;
            n->has_robustness = true;
         } else {
            snprintf(reason, sizeof(reason), "robust target=%s unknown", b);
            ok = false;
         }
      } else if (strcmp(key, "feature") == 0 &&
                 sscanf(line, "%*s %63s %u", b, &u0) == 2) {
         unsigned t;
         for (t = 0; t < ARRAY_SIZE(feature_table); t++) {
            if (strcmp(b, feature_table[t].name) == 0)
               break;
         }
         if (t == ARRAY_SIZE(feature_table)) {
            snprintf(reason, sizeof(reason),
                     "feature=%s does not affect compute shader compilation "
                     "or is unknown",
                     b);
            ok = false;
         } else {
            *(VkBool32 *)((char *)&n->features + feature_table[t].offset) =
               u0 != 0;
         }
      } else {
         snprintf(reason, sizeof(reason), "cannot parse \"%.100s\"", line);
         ok = false;
      }
   }
   fclose(f);

   if (ok && n->name[0] == '\0') {
      snprintf(reason, sizeof(reason), "no name line");
      ok = false;
      lineno = 0;
   }
   if (ok && n->spv_path[0] == '\0') {
      snprintf(reason, sizeof(reason), "no spv line");
      ok = false;
      lineno = 0;
   }
   if (!ok)
      snprintf(err, err_size, "line=%u %s", lineno, reason);
   return ok;
}

/* 读整个 SPIR-V 文件。返回的缓冲由调用者 free */
static uint32_t *
spv_read(const char *path, size_t *size_out, char *err, size_t err_size)
{
   FILE *f = fopen(path, "rb");
   if (f == NULL) {
      snprintf(err, err_size, "cannot open spv=%s errno=%d", path, errno);
      return NULL;
   }

   fseek(f, 0, SEEK_END);
   const long size = ftell(f);
   fseek(f, 0, SEEK_SET);

   uint32_t *words = NULL;
   if (size < 20 || size % 4 != 0) {
      snprintf(err, err_size,
               "spv=%s size=%ld, expected a multiple of 4 and at least 20",
               path, size);
   } else {
      words = malloc(size);
      if (words != NULL && fread(words, 1, size, f) != (size_t)size) {
         snprintf(err, err_size, "short read on spv=%s", path);
         free(words);
         words = NULL;
      } else if (words != NULL && words[0] != 0x07230203u) {
         snprintf(err, err_size, "spv=%s magic=0x%08x, expected 0x07230203",
                  path, words[0]);
         free(words);
         words = NULL;
      }
   }
   fclose(f);

   *size_out = (size_t)size;
   return words;
}

struct reflect_ctx {
   struct note *note;
   bool ok;
   char err[256];
};

/* 旁注没给绑定时，按 SPIR-V 声明的资源变量取：应用按着色器反射建布局时得到的
 * 就是这一组。在 SPIR-V 刚转成 NIR 时取，此时还没有任何一步删掉未使用的变量。 */
static void
reflect_bindings(const nir_shader *nir, void *data)
{
   struct reflect_ctx *ctx = data;

   if (ctx->note->has_bindings)
      return;

   nir_foreach_variable_with_modes(var, nir,
                                   nir_var_mem_ubo | nir_var_mem_ssbo |
                                      nir_var_uniform | nir_var_image) {
      const struct glsl_type *type = glsl_without_array(var->type);
      VkDescriptorType vk_type;

      if (var->data.mode == nir_var_mem_ssbo) {
         vk_type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      } else if (var->data.mode == nir_var_mem_ubo) {
         vk_type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      } else if (var->data.mode == nir_var_image) {
         vk_type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      } else if (glsl_type_is_sampler(type)) {
         vk_type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      } else if (glsl_type_is_texture(type)) {
         vk_type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
      } else if (glsl_type_is_bare_sampler(type)) {
         vk_type = VK_DESCRIPTOR_TYPE_SAMPLER;
      } else {
         /* 推常量之外的普通 uniform 在 Vulkan 的 SPIR-V 里不存在 */
         continue;
      }

      const uint32_t count =
         glsl_type_is_array(var->type) ? glsl_get_aoa_size(var->type) : 1;

      if (ctx->ok &&
          !note_add_binding(ctx->note, var->data.descriptor_set,
                            var->data.binding, vk_type, MAX2(count, 1),
                            ctx->err, sizeof(ctx->err)))
         ctx->ok = false;
   }
}

static int
binding_cmp(const void *a, const void *b)
{
   const VkDescriptorSetLayoutBinding *x = a, *y = b;
   return x->binding < y->binding ? -1 : x->binding > y->binding;
}

/* 用驱动的 CreateDescriptorSetLayout 按旁注的绑定建各个集的布局 */
static VkResult
create_set_layouts(struct panvk_offline *o, const struct note *n,
                   struct vk_descriptor_set_layout **layouts,
                   uint32_t *layout_count)
{
   uint32_t set_count = 0;
   for (uint32_t i = 0; i < n->binding_count; i++)
      set_count = MAX2(set_count, n->bindings[i].set + 1);

   for (uint32_t set = 0; set < set_count; set++) {
      VkDescriptorSetLayoutBinding bindings[NOTE_MAX_BINDINGS];
      uint32_t count = 0;

      for (uint32_t i = 0; i < n->binding_count; i++) {
         if (n->bindings[i].set != set)
            continue;
         bindings[count++] = (VkDescriptorSetLayoutBinding){
            .binding = n->bindings[i].binding,
            .descriptorType = n->bindings[i].type,
            .descriptorCount = n->bindings[i].count,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
         };
      }
      qsort(bindings, count, sizeof(bindings[0]), binding_cmp);

      const VkDescriptorSetLayoutCreateInfo info = {
         .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
         .bindingCount = count,
         .pBindings = bindings,
      };
      VkDescriptorSetLayout handle;
      VkResult result = panvk_per_arch(CreateDescriptorSetLayout)(
         panvk_device_to_handle(&o->dev), &info, NULL, &handle);
      if (result != VK_SUCCESS)
         return result;

      layouts[set] = vk_descriptor_set_layout_from_handle(handle);
   }

   *layout_count = set_count;
   return VK_SUCCESS;
}

/* 处理一份旁注：成功时转储已在输出目录里，并写出一行"散列 字节数 管线名" */
static bool
run_note(struct panvk_offline *o, const char *note_path, FILE *pipelines,
         char *err, size_t err_size)
{
   /* 旁注较大（含整份 vk_features），不放在栈上 */
   struct note *n = malloc(sizeof(*n));
   if (n == NULL) {
      snprintf(err, err_size, "out of memory");
      return false;
   }
   if (!note_read(note_path, n, err, err_size)) {
      free(n);
      return false;
   }

   size_t spv_size;
   uint32_t *spv = spv_read(n->spv_path, &spv_size, err, err_size);
   if (spv == NULL) {
      free(n);
      return false;
   }

   /* 已启用的特性是逻辑设备的状态，每份旁注各自一组 */
   o->dev.vk.enabled_features = n->features;

   const VkShaderModuleCreateInfo module_info = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = spv_size,
      .pCode = spv,
   };
   const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo subgroup_info = {
      .sType =
         VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO,
      .pNext = &module_info,
      .requiredSubgroupSize = n->required_subgroup_size,
   };
   const VkSpecializationInfo spec_info = {
      .mapEntryCount = n->spec_count,
      .pMapEntries = n->spec_map,
      .dataSize = n->spec_count * sizeof(uint32_t),
      .pData = n->spec_data,
   };
   const VkPipelineShaderStageCreateInfo stage_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .pNext = n->required_subgroup_size != 0 ? (const void *)&subgroup_info
                                              : (const void *)&module_info,
      .flags =
         (n->full_subgroups
             ? VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT
             : 0) |
         (n->varying_subgroups
             ? VK_PIPELINE_SHADER_STAGE_CREATE_ALLOW_VARYING_SUBGROUP_SIZE_BIT
             : 0),
      .stage = VK_SHADER_STAGE_COMPUTE_BIT,
      .pName = n->entry,
      .pSpecializationInfo = n->spec_count != 0 ? &spec_info : NULL,
   };
   const VkPipelineRobustnessCreateInfoEXT robustness_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT,
      .storageBuffers = n->robust_storage,
      .uniformBuffers = n->robust_uniform,
      .vertexInputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DEVICE_DEFAULT_EXT,
      .images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DEVICE_DEFAULT_EXT,
   };

   struct reflect_ctx reflect = {.note = n, .ok = true};
   struct vk_pipeline_robustness_state rs;
   struct vk_descriptor_set_layout *layouts[NOTE_MAX_SETS] = {NULL};
   uint32_t layout_count = 0;
   struct panvk_shader *shader = NULL;
   nir_shader *nir = NULL;
   bool ok = false;

   VkResult result = panvk_per_arch(offline_stage_to_nir)(
      o, &stage_info, n->has_robustness ? &robustness_info : NULL, &rs,
      reflect_bindings, &reflect, &nir);
   if (result != VK_SUCCESS) {
      snprintf(err, err_size, "spirv to nir failed: spv=%s VkResult=%d",
               n->spv_path, result);
      goto out;
   }
   if (!reflect.ok) {
      snprintf(err, err_size, "bindings declared by spv=%s: %s", n->spv_path,
               reflect.err);
      goto out;
   }

   result = create_set_layouts(o, n, layouts, &layout_count);
   if (result != VK_SUCCESS) {
      snprintf(err, err_size, "descriptor set layout failed: VkResult=%d",
               result);
      goto out;
   }

   /* 转储的 index.txt 与重放的 CSV 按这个名字认管线。开发板的转储没有名字：
    * 应用不给着色器模块起名。名字不进二进制，散列不受影响。 */
   nir->info.name = ralloc_strdup(nir, n->name);

   struct vk_shader_compile_info info = {
      .stage = MESA_SHADER_COMPUTE,
      .nir = nir,
      .robustness = &rs,
      .set_layout_count = layout_count,
      .set_layouts = layouts,
   };
   result = panvk_per_arch(compile_shader_variants)(
      &o->dev, &info, NULL, NULL, NULL, &o->dev.vk.enabled_features, true,
      &o->dev.vk.alloc, &shader);
   if (result != VK_SUCCESS) {
      snprintf(err, err_size, "compile failed: VkResult=%d", result);
      goto out;
   }

   const struct panvk_shader_variant *variant =
      panvk_shader_only_variant(shader);
   const uint64_t hash = XXH64(variant->bin_ptr, variant->bin_size, 0);

   printf("%016" PRIx64 " %u %s\n", hash, variant->bin_size, n->name);
   fflush(stdout);
   if (pipelines != NULL) {
      fprintf(pipelines, "%016" PRIx64 " %u %s\n", hash, variant->bin_size,
              n->name);
      fflush(pipelines);
   }
   ok = true;

out:
   /* 着色器对象只占主机内存，进程结束时一并归还 */
   ralloc_free(nir);
   for (uint32_t i = 0; i < layout_count; i++) {
      if (layouts[i] != NULL)
         vk_descriptor_set_layout_unref(&o->dev.vk, layouts[i]);
   }
   free(spv);
   free(n);
   return ok;
}

static bool
parse_hex(const char *s, uint64_t *out)
{
   char *end;

   errno = 0;
   *out = strtoull(s, &end, 16);
   return errno == 0 && end != s && *end == '\0';
}

int
main(int argc, char **argv)
{
   const char *out_dir = NULL;
   uint64_t gpu_id = PANVK_OFFLINE_BOARD_GPU_ID;
   uint64_t gpu_variant = PANVK_OFFLINE_BOARD_GPU_VARIANT;
   uint64_t shader_present = PANVK_OFFLINE_BOARD_SHADER_PRESENT;
   int first_note = argc;
   bool device_info = false;

   for (int i = 1; i < argc; i++) {
      const bool has_value = i + 1 < argc;

      if (strcmp(argv[i], "--out") == 0 && has_value) {
         out_dir = argv[++i];
      } else if (strcmp(argv[i], "--device-info") == 0) {
         device_info = true;
      } else if (strcmp(argv[i], "--gpu-id") == 0 && has_value &&
                 parse_hex(argv[i + 1], &gpu_id)) {
         i++;
      } else if (strcmp(argv[i], "--gpu-variant") == 0 && has_value &&
                 parse_hex(argv[i + 1], &gpu_variant)) {
         i++;
      } else if (strcmp(argv[i], "--shader-present") == 0 && has_value &&
                 parse_hex(argv[i + 1], &shader_present)) {
         i++;
      } else if (argv[i][0] == '-') {
         fprintf(stderr, "panvk_spv_to_pnir: bad option or value: %s\n",
                 argv[i]);
         usage();
         return 2;
      } else {
         first_note = i;
         break;
      }
   }

   if (!device_info && (out_dir == NULL || first_note == argc)) {
      usage();
      return 2;
   }

   /* 转储由编译入口写：它只认这个环境变量，并且只读一次，所以要在第一次编译
    * 之前设好 */
   if (out_dir != NULL) {
#ifdef _WIN32
      _putenv_s("PAN_NIR_DUMP_DIR", out_dir);
#else
      setenv("PAN_NIR_DUMP_DIR", out_dir, 1);
#endif
   }

   glsl_type_singleton_init_or_ref();

   char err[512] = "";
   struct panvk_offline *o = malloc(sizeof(*o));
   if (o == NULL ||
       !panvk_per_arch(offline_init)(o, (uint32_t)gpu_id, (uint32_t)gpu_variant,
                                     shader_present, err, sizeof(err))) {
      fprintf(stderr, "panvk_spv_to_pnir: rejected: %s\n",
              o == NULL ? "out of memory" : err);
      return 1;
   }

   if (device_info) {
      print_device_info(o);
      free(o);
      glsl_type_singleton_decref();
      return 0;
   }

   char pipelines_path[1100];
   snprintf(pipelines_path, sizeof(pipelines_path), "%s/pipelines.txt",
            out_dir);
   FILE *pipelines = fopen(pipelines_path, "a");
   if (pipelines == NULL) {
      fprintf(stderr,
              "panvk_spv_to_pnir: rejected: cannot append to %s: errno=%d\n",
              pipelines_path, errno);
      return 1;
   }

   int ret = 0;
   for (int i = first_note; i < argc; i++) {
      if (!run_note(o, argv[i], pipelines, err, sizeof(err))) {
         fprintf(stderr, "panvk_spv_to_pnir: rejected: note=%s %s\n", argv[i],
                 err);
         ret = 1;
      }
   }

   fclose(pipelines);
   free(o);
   glsl_type_singleton_decref();
   return ret;
}
