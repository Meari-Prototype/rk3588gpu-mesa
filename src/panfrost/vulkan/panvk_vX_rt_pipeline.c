/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

/* 光线追踪管线的建立、销毁、组句柄查询与组栈大小查询。
 *
 * 对象与组表照 lavapipe（mesa:src/gallium/frontends/lavapipe/lvp_ray_tracing_pipeline.c
 * 第 18～63 行取组类型到三个下标，第 1122～1213 行建管线与批量入口，第 1216～1237
 * 行取句柄）。与 lavapipe 不同处：
 *   - 用公共运行时的 vk_pipeline 作基类与 vk_pipeline_ops（vk_pipeline_zalloc），
 *     不用公共运行时的 struct vk_rt_pipeline：那一个把阶段编成 vk_shader、靠
 *     write_rt_shader_group 写硬件记录，是 ANV 的硬件调度做法，Mali 没有着色器之间
 *     的调用（设计第 1 条）；
 *   - 组句柄是设备级原子计数器分配的 32 位号（从 1 起，0 留给零组），lavapipe 用
 *     的是设备里的 group_handle_alloc，写法相同；
 *   - 库管线只存各阶段的 NIR 与组表，不编译，组句柄仍然分配；最终管线把各库的阶段
 *     与组收进自己的表再编译（见下面）；
 *   - 句柄查询的 dataSize 不够时先写一行原因再返回 VK_ERROR_OUT_OF_HOST_MEMORY
 *     （lavapipe 直接 memset 与拷贝，不核对 dataSize）。
 *
 * 阶段 NIR 的转换、预处理与两个大小照 lavapipe 同文件第 156～208 行（逐阶段转
 * NIR、命中属性大小、显式布局）与第 97～154 行（载荷与命中属性的解引用换成基址加
 * 偏移、系统值移到入口）；转换与预处理由本文件直接调公共运行时的
 * vk_pipeline_shader_stage_to_nir 与设备的 preprocess_nir，中间的命中对象降低
 * （panvk_nir_lower_hit_objects）排在光线查询的降低之前。命中属性大小与移到入口的
 * 指令集合另照 RADV（mesa:src/amd/vulkan/radv_pipeline_rt.c 第 691～710 行、
 * 第 327～369 行），组栈大小查询照 RADV 同文件第 1460～1500 行。
 *
 * 建好阶段之后选路径（panvk_rt_pipeline_loop_path_reason）：单体路径把整条管线编成
 * 一个计算着色器（panvk_rt_pipeline_compile_monolithic，生成与降低在
 * panvk_nir_rt_pipeline.c），循环调度路径把切好的段放进一个按段号分派的循环
 * （panvk_rt_pipeline_compile_loop，切分与调度循环在 panvk_nir_rt_calls.c）。任意
 * 命中或相交阶段里有 trace_ray 的管线两条路径都编不出来：单体路径会随嵌套层数重复
 * 内联同一个阶段，循环调度路径的遍历段不可挂起、里面的 trace_ray 无法降低；这类
 * 管线在创建时拒绝并写一行原因。
 *
 * 管线库（VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR）只建对象、各阶段的 NIR 与组表，
 * 不编译，组句柄仍然分配（对库调 vkGetRayTracingShaderGroupHandlesKHR 与对最终
 * 管线一样可用）。最终管线经 VkPipelineLibraryCreateInfoKHR 把各库的阶段接在自己
 * 阶段之后、组接在自己组之后：组的四个下标按该库的阶段起点换算
 * （panvk_rt_groups.h 的 panvk_rt_group_rebase），句柄沿用；随后按整条管线编译，
 * 走哪条路径同样按最终管线判断，库本身不判断。库的阶段 NIR 与最终管线共用同一份，
 * 靠引用计数存活（struct panvk_rt_stage::nir_refs），库先销毁不影响最终管线。
 * 照 lavapipe 同文件第 64～94 行（库的组：下标加上前面各库的阶段数、句柄沿用）、
 * 第 196～205 行（阶段引用库的 NIR）、第 1148～1154 行（阶段与组的总数）。库接口
 * 给的两个上限与各库的 maxPipelineRayRecursionDepth 在创建时核对，不符时拒绝并写
 * 原因。
 *
 * 栈：各阶段的栈大小在切分时量出（panvk_nir_rt_calls_stage_stack_size），单体路径
 * 为 0。循环调度路径在生成着色器之前按它们算出栈容量（panvk_rt_stack.h 的
 * panvk_rt_stack_capacity），编进调度循环着色器的暂存区开头，记在管线对象上；缺省
 * 栈大小按规范公式算，与"是否带动态栈大小"一起记在编出的计算着色器的两个字段上。
 * 三者在绑定时抄进命令缓冲，派发时本次的栈大小超过栈容量只写一次警告
 * （csf/panvk_vX_cmd_trace_rays.c）。每线程 TLS 就是编出着色器的 info.tls_size，
 * 派发不改动它。
 *
 * 与两份参考不同处：
 *   - 载荷与命中属性的基址不是 lavapipe 的 load_shader_call_data_offset_lvp 指令与
 *     立即数 0，也不是 RADV 的 *_amd 指令，而是阶段 NIR 里的两个
 *     nir_var_shader_temp 变量（设计第 2 条，本工作流不改 src/compiler）；
 *   - 显式布局后不做 nir_lower_explicit_io：阶段 NIR 还要内联进整管线的着色器，
 *     降到暂存区里的读写留到那时统一做；
 *   - 组栈大小取本驱动自己的阶段栈：单体路径 0（那条路径不用栈），循环调度路径是
 *     本层帧里的局部变量与各调用点的"帧 + 16 字节返回项"中的最大值；遍历的变量是
 *     调度循环着色器的静态变量，不像 RADV 那样另加遍历着色器的栈；
 *   - 缺省栈大小按规范写 2 × callableStackMax；栈容量照 lavapipe 编进暂存区，带动态
 *     栈大小的管线的可调用一项照 lavapipe 取 31 倍（见 panvk_rt_stack.h 的文件头）。
 *
 * 拒绝的原因按 tasks/process.md 第 4 节只写第一次，之后只计数（计数只用来决定是否
 * 已经写过，不再输出）。
 */

#include <assert.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/shader_enums.h"
#include "nir.h"
#include "nir_builder.h"

/* 命令缓冲的光追绑定点状态（state.rt）。这个头里有几个按架构共享的 static inline
 * 函数，本文件用不到，clang 按 -Wunused-function 为它们报警告；本文件只借这个头取
 * 状态的定义，因此在包含处关掉这一类警告。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "panvk_cmd_buffer.h"
#pragma clang diagnostic pop

#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_nir_rt_calls.h"
#include "panvk_nir_rt_pipeline.h"
#include "panvk_rt_pipeline.h"
#include "panvk_rt_stack.h"
#include "panvk_rt_tuning.h"
#include "panvk_shader.h"

#include "vk_alloc.h"
#include "vk_common_entrypoints.h"
#include "vk_pipeline.h"
#include "vk_pipeline_layout.h"
#include "vk_shader_module.h"

#include "spirv/nir_spirv.h"

#include "util/hash_table.h"
#include "util/log.h"
#include "util/macros.h"
#include "util/u_atomic.h"
#include "util/u_math.h"

/* 拒绝原因的种类，每种只写第一次全文 */
enum panvk_rt_pipeline_log_reason {
   PANVK_RT_PIPELINE_LOG_NO_LAYOUT,
   PANVK_RT_PIPELINE_LOG_GROUP_TYPE,
   PANVK_RT_PIPELINE_LOG_HANDLE_SIZE,
   PANVK_RT_PIPELINE_LOG_STAGE_NIR,
   PANVK_RT_PIPELINE_LOG_HIT_ATTRIB_SIZE,
   PANVK_RT_PIPELINE_LOG_GROUP_RANGE,
   /* 链接的库有三种原因各一个计数 */
   PANVK_RT_PIPELINE_LOG_LIBRARY_TYPE,
   PANVK_RT_PIPELINE_LOG_LIBRARY_DEPTH,
   PANVK_RT_PIPELINE_LOG_LIBRARY_INTERFACE,
   /* 循环调度路径的三种原因各一个计数 */
   PANVK_RT_PIPELINE_LOG_LOOP_STAGE_COUNT,
   PANVK_RT_PIPELINE_LOG_LOOP_CALLABLE,
   PANVK_RT_PIPELINE_LOG_LOOP_RECURSIVE,
   /* 两条路径都展开不了：任意命中或相交阶段里有 trace_ray，建管线时拒绝 */
   PANVK_RT_PIPELINE_LOG_NESTED_TRACE_RAY,
   /* 循环调度路径切不出段 */
   PANVK_RT_PIPELINE_LOG_SEGMENTS,
   /* 循环调度路径的栈容量超过上限 */
   PANVK_RT_PIPELINE_LOG_STACK_CAPACITY,
   /* 单体着色器没编出来 */
   PANVK_RT_PIPELINE_LOG_SHADER_COMPILE,
   /* 管线二进制与键查询两个入口拦下光追管线（核定第 3 条） */
   PANVK_RT_PIPELINE_LOG_BINARY,
   PANVK_RT_PIPELINE_LOG_KEY,
   PANVK_RT_PIPELINE_LOG_COUNT,
};

static uint32_t panvk_rt_pipeline_log_counts[PANVK_RT_PIPELINE_LOG_COUNT];

static bool
panvk_rt_pipeline_log_once(enum panvk_rt_pipeline_log_reason reason)
{
   return p_atomic_inc_return(&panvk_rt_pipeline_log_counts[reason]) == 1;
}

/* 阶段声明的命中属性块大小：所有 nir_var_ray_hit_attrib 变量里
 * driver_location 加自然大小的最大值，照 RADV（radv_pipeline_rt.c 第 691～695
 * 行）。driver_location 由 nir_lower_vars_to_explicit_types 用同一个尺寸函数按
 * 变量顺序赋值，每个模式的偏移从 0 起算。 */
static uint32_t
panvk_rt_hit_attrib_size(nir_shader *nir)
{
   uint32_t size = 0;

   nir_foreach_variable_with_modes(var, nir, nir_var_ray_hit_attrib) {
      unsigned var_size, var_align;

      glsl_get_natural_size_align_bytes(var->type, &var_size, &var_align);
      size = MAX2(size, var->data.driver_location + var_size);
   }

   return size;
}

/* 阶段声明的载荷块大小：所有 nir_var_shader_call_data 变量里 driver_location 加自然
 * 大小的最大值。建管线时用它与 pLibraryInterface->maxPipelineRayPayloadSize 比较。 */
static uint32_t
panvk_rt_stage_payload_size(nir_shader *nir)
{
   uint32_t size = 0;

   nir_foreach_variable_with_modes(var, nir, nir_var_shader_call_data) {
      unsigned var_size, var_align;

      glsl_get_natural_size_align_bytes(var->type, &var_size, &var_align);
      size = MAX2(size, var->data.driver_location + var_size);
   }

   return size;
}

/* 把载荷与命中属性的访问换成"基址变量 + 偏移"，照 lavapipe 第 97～135 行：先把
 * 这两个模式的引用改成 nir_var_function_temp，再把变量引用换成按基址建的 cast，
 * 后续的显式布局据此降成暂存区里的读写。
 *
 * 基址是阶段 NIR 里的两个 nir_var_shader_temp 变量，入口处各读一次；lavapipe 用
 * load_shader_call_data_offset_lvp 指令与立即数 0，本工作流不改 src/compiler，加
 * 不了指令（设计第 2 条）。内联时调用方按变量名把这两个变量换成自己持有的偏移
 * 变量，基址的值因此属于调用方。
 *
 * 与 lavapipe 的另一处不同：偏移另加变量的 driver_location。规范只允许一个载荷变量
 * 与一个命中属性变量，driver_location 此时为 0；应用的写法不合规范、留下多个变量
 * 时（spirv_to_nir 只删掉没有用到的），各变量的块不会互相覆盖。 */
static bool
panvk_rt_lower_payload_derefs(nir_shader *shader)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(shader);
   struct {
      const char *name;
      nir_variable *var;
      nir_def *base;
   } bases[2] = {
      { PANVK_RT_PAYLOAD_BASE_VAR, NULL, NULL },
      { PANVK_RT_HIT_ATTRIB_BASE_VAR, NULL, NULL },
   };
   bool progress = false;

   nir_foreach_block(block, impl) {
      nir_foreach_instr_safe(instr, block) {
         if (instr->type != nir_instr_type_deref)
            continue;

         nir_deref_instr *deref = nir_instr_as_deref(instr);

         if (!nir_deref_mode_is_one_of(deref, nir_var_shader_call_data |
                                                  nir_var_ray_hit_attrib))
            continue;

         const unsigned which =
            nir_deref_mode_is(deref, nir_var_shader_call_data) ? 0 : 1;

         if (bases[which].var == NULL) {
            nir_builder prologue = nir_builder_at(nir_before_impl(impl));

            bases[which].var =
               nir_variable_create(shader, nir_var_shader_temp, glsl_int_type(),
                                   bases[which].name);
            bases[which].base = nir_load_var(&prologue, bases[which].var);
         }

         deref->modes = nir_var_function_temp;
         progress = true;

         if (deref->deref_type == nir_deref_type_var) {
            nir_builder b = nir_builder_at(nir_before_instr(&deref->instr));
            nir_def *offset = bases[which].base;

            if (deref->var->data.driver_location != 0)
               offset = nir_iadd_imm(&b, offset,
                                     deref->var->data.driver_location);

            nir_deref_instr *replacement = nir_build_deref_cast(
               &b, offset, nir_var_function_temp, deref->var->type, 0);

            nir_def_replace(&deref->def, &replacement->def);
         }
      }
   }

   return nir_progress(progress, impl, nir_metadata_control_flow);
}

/* 移到入口的系统值，照 RADV 第 327～345 行的 should_move_rt_instruction 与第
 * 347～369 行的 move_rt_instructions，按设计第 3 条最后一项扩到图元号、实例号、
 * 实例自定义号、几何号、命中种类、两个变换矩阵与剔除掩码；另加着色器记录地址
 * （lavapipe 第 141 行同）。循环调度路径里这些值在恢复段还要读，嵌套的 trace_ray
 * 会改写它们，移到入口后由切分把值存进栈。单体路径没有恢复段，移与不移等价，
 * 统一做。
 *
 * RADV 那一组里的命中属性不在这里：本驱动的命中属性是暂存区里的变量（见
 * panvk_rt_lower_payload_derefs），不是指令。 */
static bool
panvk_rt_move_sysval_to_entry(nir_builder *b, nir_intrinsic_instr *instr,
                              UNUSED void *data)
{
   switch (instr->intrinsic) {
   case nir_intrinsic_load_shader_record_ptr:
   case nir_intrinsic_load_ray_flags:
   case nir_intrinsic_load_ray_object_origin:
   case nir_intrinsic_load_ray_world_origin:
   case nir_intrinsic_load_ray_t_min:
   case nir_intrinsic_load_ray_object_direction:
   case nir_intrinsic_load_ray_world_direction:
   case nir_intrinsic_load_ray_t_max:
   case nir_intrinsic_load_primitive_id:
   case nir_intrinsic_load_instance_id:
   case nir_intrinsic_load_ray_instance_custom_index:
   case nir_intrinsic_load_ray_geometry_index:
   case nir_intrinsic_load_ray_hit_kind:
   case nir_intrinsic_load_ray_world_to_object:
   case nir_intrinsic_load_ray_object_to_world:
   case nir_intrinsic_load_cull_mask:
      nir_instr_move(nir_before_impl(b->impl), &instr->instr);
      return true;
   default:
      return false;
   }
}

/* 收进一份阶段并共用它的 NIR（最终管线把库的阶段接进自己的阶段表时用）：
 * 两份管线读同一份 NIR。编译时各自先克隆（panvk_nir_rt_calls_split 切分、
 * panvk_nir_rt_inline_stage 内联），不就地改动，因此共用是安全的。 */
static void
panvk_rt_stage_ref(struct panvk_rt_stage *dst, const struct panvk_rt_stage *src)
{
   *dst = *src;

   if (dst->nir_refs != NULL)
      p_atomic_inc(dst->nir_refs);
}

/* 放掉一份阶段：计数归零时释放 NIR，计数随 NIR 一起释放（它是 NIR 的 ralloc
 * 子对象）。 */
static void
panvk_rt_stage_unref(struct panvk_rt_stage *stage)
{
   if (stage->nir == NULL)
      return;

   if (p_atomic_dec_zero(stage->nir_refs))
      ralloc_free(stage->nir);

   stage->nir = NULL;
   stage->nir_refs = NULL;
}

/* 阶段去重：同一管线（如 closedFan2.1024 或 shaderRecordEXT 组表）把相同 SPIR-V
 * 阶段重复传数百～上千次时，只转一次 NIR，其余阶段经 panvk_rt_stage_ref 共用同一
 * nir_shader*。pNext 除内联 VkShaderModuleCreateInfo 外带其他扩展时保守不去重。 */
static bool
panvk_rt_stage_pnext_dedup_ok(const VkPipelineShaderStageCreateInfo *s,
                              const VkShaderModuleCreateInfo **inline_sm)
{
   *inline_sm = NULL;

   vk_foreach_struct_const(ext, s->pNext) {
      if (ext->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO) {
         *inline_sm = (const VkShaderModuleCreateInfo *)ext;
      } else {
         return false;
      }
   }

   return true;
}

static bool
panvk_rt_stage_spec_equal(const VkSpecializationInfo *a,
                          const VkSpecializationInfo *b)
{
   const bool a_empty = a == NULL || a->mapEntryCount == 0;
   const bool b_empty = b == NULL || b->mapEntryCount == 0;

   if (a_empty && b_empty)
      return true;
   if (a_empty != b_empty)
      return false;

   if (a->mapEntryCount != b->mapEntryCount || a->dataSize != b->dataSize)
      return false;

   if (memcmp(a->pMapEntries, b->pMapEntries,
              a->mapEntryCount * sizeof(*a->pMapEntries)) != 0)
      return false;

   if (a->dataSize > 0 && memcmp(a->pData, b->pData, a->dataSize) != 0)
      return false;

   return true;
}

static uint32_t
panvk_rt_stage_info_hash(const VkPipelineShaderStageCreateInfo *s,
                         const VkShaderModuleCreateInfo *inline_sm)
{
   uint32_t h = _mesa_hash_data(&s->flags, sizeof(s->flags));
   h = _mesa_hash_data_with_seed(&s->stage, sizeof(s->stage), h);
   if (s->pName != NULL)
      h = _mesa_hash_data_with_seed(s->pName, strlen(s->pName), h);

   if (s->module != VK_NULL_HANDLE) {
      VK_FROM_HANDLE(vk_shader_module, mod, s->module);
      if (mod->nir == NULL)
         h = _mesa_hash_data_with_seed(mod->hash, sizeof(mod->hash), h);
      else
         h = _mesa_hash_data_with_seed(&s->module, sizeof(s->module), h);
   } else if (inline_sm != NULL && inline_sm->pCode != NULL) {
      h = _mesa_hash_data_with_seed(inline_sm->pCode, inline_sm->codeSize, h);
   }

   if (s->pSpecializationInfo != NULL &&
       s->pSpecializationInfo->mapEntryCount > 0) {
      const VkSpecializationInfo *sp = s->pSpecializationInfo;
      h = _mesa_hash_data_with_seed(
         sp->pMapEntries, sp->mapEntryCount * sizeof(*sp->pMapEntries), h);
      if (sp->dataSize > 0)
         h = _mesa_hash_data_with_seed(sp->pData, sp->dataSize, h);
   }

   return h;
}

static bool
panvk_rt_stage_info_equal(const VkPipelineShaderStageCreateInfo *a,
                          const VkShaderModuleCreateInfo *inline_a,
                          const VkPipelineShaderStageCreateInfo *b,
                          const VkShaderModuleCreateInfo *inline_b)
{
   if (a->flags != b->flags || a->stage != b->stage)
      return false;

   if ((a->pName == NULL) != (b->pName == NULL) ||
       (a->pName != NULL && strcmp(a->pName, b->pName) != 0))
      return false;

   if (!panvk_rt_stage_spec_equal(a->pSpecializationInfo,
                                  b->pSpecializationInfo))
      return false;

   if (a->module != VK_NULL_HANDLE && b->module != VK_NULL_HANDLE) {
      if (a->module == b->module)
         return true;

      VK_FROM_HANDLE(vk_shader_module, ma, a->module);
      VK_FROM_HANDLE(vk_shader_module, mb, b->module);

      return ma->nir == NULL && mb->nir == NULL && ma->size == mb->size &&
             memcmp(ma->hash, mb->hash, sizeof(ma->hash)) == 0 &&
             memcmp(ma->data, mb->data, ma->size) == 0;
   }

   if (a->module == VK_NULL_HANDLE && b->module == VK_NULL_HANDLE &&
       inline_a != NULL && inline_b != NULL && inline_a->pCode != NULL &&
       inline_b->pCode != NULL) {
      return inline_a->codeSize == inline_b->codeSize &&
             memcmp(inline_a->pCode, inline_b->pCode, inline_a->codeSize) == 0;
   }

   return false;
}

/* 把一个阶段转成 NIR，做光追专有的预处理，量出两个大小，存进 stage。失败时
 * stage 里什么都不留，原因写一行（转 NIR 失败的原因由公共运行时写出，这里补上
 * 阶段号）。 */
static VkResult
panvk_rt_pipeline_prepare_stage(struct panvk_device *device,
                                const VkRayTracingPipelineCreateInfoKHR *info,
                                uint32_t index, struct panvk_rt_stage *stage)
{
   const VkPipelineShaderStageCreateInfo *stage_info = &info->pStages[index];
   const mesa_shader_stage shader_stage =
      vk_to_mesa_shader_stage(stage_info->stage);
   struct vk_pipeline_robustness_state rs;

   vk_pipeline_robustness_state_fill(&device->vk, &rs, info->pNext,
                                     stage_info->pNext);

   const struct nir_shader_compiler_options *nir_options =
      device->vk.shader_ops->get_nir_options(device->vk.physical, shader_stage,
                                             &rs);
   const struct spirv_to_nir_options spirv_options =
      device->vk.shader_ops->get_spirv_options(device->vk.physical,
                                               shader_stage, &rs);

   /* 本函数自己做 rt_stage_to_nir 的两步（转换与预处理），中间的命中对象降低
    * 因此排在光线查询的降低之前：hit_object_record_from_query 换成 rq_load 之后，
    * 同一个预处理回调里的光线查询降低把 rq_load 换成状态变量的读写。 */
   nir_shader *nir;
   VkResult result = vk_pipeline_shader_stage_to_nir(
      &device->vk, 0, stage_info, &spirv_options, nir_options, NULL, &nir);

   if (result != VK_SUCCESS) {
      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_STAGE_NIR))
         panvk_errorf(device, result,
                      "ray tracing pipeline create failed: stage %u (stage bit "
                      "0x%08x, %s) did not convert to NIR",
                      index, (unsigned)stage_info->stage,
                      mesa_shader_stage_name(
                         vk_to_mesa_shader_stage(stage_info->stage)));

      return result;
   }

   const struct panvk_rt_compile_options compile_opts = {
      .sysval_base = SYSVALS_PUSH_CONST_BASE,
      .table_addr_offset =
         (uint32_t)offsetof(struct panvk_compute_sysvals, rt_table_addr),
   };

   panvk_nir_lower_hit_objects(nir, &compile_opts);

   if (device->vk.shader_ops->preprocess_nir != NULL)
      device->vk.shader_ops->preprocess_nir(device->vk.physical, nir, &rs);

   /* 显式布局：函数局部变量、载荷与命中属性一起定下类型与偏移，scratch_size 才是
    * 阶段栈大小（lavapipe 第 175～177 行）。不降到暂存区读写，留到整管线编译时做
    * （见文件头）。 */
   NIR_PASS(_, nir, nir_lower_vars_to_explicit_types,
            nir_var_function_temp | nir_var_shader_call_data |
               nir_var_ray_hit_attrib,
            glsl_get_natural_size_align_bytes);

   stage->stage = vk_to_mesa_shader_stage(stage_info->stage);
   stage->scratch_size = nir->scratch_size;
   stage->hit_attrib_size = panvk_rt_hit_attrib_size(nir);

   /* 命中属性块超过物理设备上报的 maxRayHitAttributeSize 属应用的错误。任意命中、
    * 最近命中与相交三类阶段都可以声明命中属性变量，源语言把大小写在变量上，这里
    * 对每个阶段都量，超过就拒绝（规范允许多大由这个属性的下限 32 定，背景知识第
    * 6 条）。 */
   if (stage->hit_attrib_size > PANVK_RT_MAX_HIT_ATTRIB_SIZE) {
      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_HIT_ATTRIB_SIZE))
         panvk_errorf(device, VK_ERROR_INITIALIZATION_FAILED,
                      "ray tracing pipeline create rejected: stage %u (%s) "
                      "declares %u bytes of hit attributes, more than "
                      "maxRayHitAttributeSize %u",
                      index, mesa_shader_stage_name(stage->stage),
                      stage->hit_attrib_size, PANVK_RT_MAX_HIT_ATTRIB_SIZE);

      ralloc_free(nir);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   NIR_PASS(_, nir, panvk_rt_lower_payload_derefs);
   NIR_PASS(_, nir, nir_shader_intrinsics_pass, panvk_rt_move_sysval_to_entry,
            nir_metadata_control_flow, NULL);

   stage->nir = nir;

   /* 共享计数排在 NIR 自己的 ralloc 上下文里，随 NIR 一起释放 */
   stage->nir_refs = ralloc(nir, int);
   *stage->nir_refs = 1;

   return VK_SUCCESS;
}

/* 循环调度路径的四种原因，写进日志的短语（程序输出一律英文） */
static const char *
panvk_rt_loop_path_reason_name(enum panvk_rt_loop_path_reason reason)
{
   switch (reason) {
   case PANVK_RT_LOOP_PATH_LIBRARY:
      return "pipeline library";
   case PANVK_RT_LOOP_PATH_STAGE_COUNT:
      return "50 or more stages";
   case PANVK_RT_LOOP_PATH_CALLABLE:
      return "a callable shader";
   case PANVK_RT_LOOP_PATH_RECURSIVE:
      return "trace_ray in a closest-hit or miss shader";
   case PANVK_RT_LOOP_PATH_NONE:
      break;
   }

   return "no reason";
}

/* 选上循环调度路径时写一行原因（管线、阶段数、组数与判断的原因），同一原因只写
 * 第一次。不是拒绝：这条路径现在编得出来，写这一行是为了在日志里认出管线走的哪条
 * 路径。库管线不选路径、不编译（见 panvk_rt_pipeline_create），不会到这里。 */
static void
panvk_rt_pipeline_log_loop_path(const struct panvk_rt_pipeline *pipeline,
                                enum panvk_rt_loop_path_reason reason,
                                VkPipeline pipeline_handle)
{
   const enum panvk_rt_pipeline_log_reason log_reason =
      reason == PANVK_RT_LOOP_PATH_STAGE_COUNT ? PANVK_RT_PIPELINE_LOG_LOOP_STAGE_COUNT
      : reason == PANVK_RT_LOOP_PATH_CALLABLE  ? PANVK_RT_PIPELINE_LOG_LOOP_CALLABLE
                                               : PANVK_RT_PIPELINE_LOG_LOOP_RECURSIVE;

   if (panvk_rt_pipeline_log_once(log_reason))
      vk_logi(VK_LOG_OBJS(&pipeline->base.base),
              "ray tracing pipeline %p (%u stage(s), %u group(s)) uses the "
              "dispatch loop path because of %s\n",
              (const void *)(uintptr_t)pipeline_handle, pipeline->stage_count,
              pipeline->group_count,
              panvk_rt_loop_path_reason_name(reason));
}

/* 编译一条管线的计算着色器：预处理驱动生成的 NIR，送编译入口编出并上传
 * panvk_shader，放进 pipeline->shader。失败时写一行原因并返回错误。
 *
 * 与内部几何着色器（panvk_vX_internal_gs.c）的次序相同：驱动生成的 NIR 不走
 * vk_pipeline_shader_stage_to_nir，转换的预处理由调用方自己补一次。
 *
 * 两条路径（单体与循环调度）编出的着色器走同一段编译，区别只在生成函数：path_name
 * 与 scratch_size 只用于写原因。 */
static VkResult
panvk_rt_pipeline_compile_shader(
   struct panvk_device *device, struct panvk_rt_pipeline *pipeline,
   const struct vk_pipeline_robustness_state *rs, nir_shader *nir,
   const char *path_name, uint32_t scratch_size,
   const VkAllocationCallbacks *allocator, VkPipeline pipeline_handle)
{
   device->vk.shader_ops->preprocess_nir(device->vk.physical, nir, rs);

   struct vk_shader_compile_info compile_info = {
      .stage = MESA_SHADER_COMPUTE,
      .nir = nir,
      .robustness = rs,
      .set_layout_count = pipeline->layout->set_count,
      .set_layouts = pipeline->layout->set_layouts,
   };
   struct vk_shader *shader = NULL;
   VkResult result = panvk_per_arch(compile_generated_compute)(
      device, &compile_info, allocator, &shader);

   if (result != VK_SUCCESS) {
      /* NIR 已由编译入口释放 */
      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_SHADER_COMPILE))
         panvk_errorf(device, result,
                      "ray tracing pipeline create failed: pipeline %p (%u "
                      "stage(s), %u group(s)) did not compile; the %s "
                      "compute shader needs %u bytes of scratch",
                      (const void *)(uintptr_t)pipeline_handle,
                      pipeline->stage_count,
                      pipeline->group_count, path_name, scratch_size);

      return result;
   }

   pipeline->shader = container_of(shader, struct panvk_shader, vk);

   return VK_SUCCESS;
}

/* 单体路径：生成整条管线的计算着色器 NIR 再编译。生成函数返回 NULL 说明这条管线
 * 展开不了（任意命中或相交阶段里含 trace_ray）：调用方在建管线时已按
 * panvk_rt_pipeline_has_traversal_trace_ray 拒绝这一类管线，走到这里只可能是判据
 * 不同步，按不支持回答并写原因。 */
static VkResult
panvk_rt_pipeline_compile_monolithic(
   struct panvk_device *device, struct panvk_rt_pipeline *pipeline,
   const struct vk_pipeline_robustness_state *rs,
   const struct panvk_rt_compile_options *opts,
   VkPipelineCreateFlags2KHR flags, const VkAllocationCallbacks *allocator,
   VkPipeline pipeline_handle)
{
   const struct nir_shader_compiler_options *nir_options =
      device->vk.shader_ops->get_nir_options(device->vk.physical,
                                             MESA_SHADER_COMPUTE, rs);

   uint32_t scratch_size = 0;
   nir_shader *nir = panvk_nir_rt_build_monolithic(
      pipeline, opts, flags, nir_options, &scratch_size);

   if (nir == NULL) {
      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_NESTED_TRACE_RAY))
         panvk_errorf(device, VK_ERROR_FEATURE_NOT_PRESENT,
                      "ray tracing pipeline create rejected: pipeline %p (%u "
                      "stage(s), %u group(s)) has trace_ray in an any-hit or "
                      "intersection shader; the monolithic path cannot expand "
                      "it",
                      (const void *)(uintptr_t)pipeline_handle,
                      pipeline->stage_count,
                      pipeline->group_count);

      return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   return panvk_rt_pipeline_compile_shader(device, pipeline, rs, nir,
                                           "monolithic", scratch_size,
                                           allocator, pipeline_handle);
}

/* 循环调度路径：切分各阶段、按切分量出的阶段栈大小定栈容量、生成调度循环的整条
 * 着色器再编译。
 *
 * 段表挂在管线对象上（pipeline->segments），内存从 pipeline->segment_ctx 分配，与
 * 管线同寿：写栈大小的一步与查段号的一步之后还要读它，destroy 里整个释放。
 *
 * 一段都切不出来（管线没有可切的阶段：只有相交或任意命中阶段）时写一行原因并返回
 * 错误。栈容量超过 PANVK_RT_MAX_STACK_CAPACITY 时同样拒绝：容量编进着色器的暂存区，
 * 每线程 TLS 随它增长（panvk_rt_stack.h）。depth 与 dynamic_stack 是建管线时给的
 * maxPipelineRayRecursionDepth 与"是否带动态栈大小"。 */
static VkResult
panvk_rt_pipeline_compile_loop(
   struct panvk_device *device, struct panvk_rt_pipeline *pipeline,
   const struct vk_pipeline_robustness_state *rs,
   const struct panvk_rt_compile_options *opts,
   VkPipelineCreateFlags2KHR flags, uint32_t depth, bool dynamic_stack,
   const VkAllocationCallbacks *allocator, VkPipeline pipeline_handle)
{
   const struct nir_shader_compiler_options *nir_options =
      device->vk.shader_ops->get_nir_options(device->vk.physical,
                                             MESA_SHADER_COMPUTE, rs);

   void *mem_ctx = ralloc_context(NULL);

   pipeline->segment_ctx = mem_ctx;

   if (!panvk_nir_rt_calls_split(pipeline, opts, mem_ctx,
                                 &pipeline->segments)) {
      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_SEGMENTS))
         panvk_errorf(device, VK_ERROR_INITIALIZATION_FAILED,
                      "ray tracing pipeline create rejected: pipeline %p (%u "
                      "stage(s), %u group(s)) has no stage that can be split "
                      "for the dispatch loop path; ray generation, closest-hit, "
                      "miss or callable shaders are needed",
                      (const void *)(uintptr_t)pipeline_handle,
                      pipeline->stage_count,
                      pipeline->group_count);

      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const uint32_t stack_capacity =
      panvk_nir_rt_calls_stack_capacity(pipeline, depth, dynamic_stack);

   if (stack_capacity > PANVK_RT_MAX_STACK_CAPACITY) {
      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_STACK_CAPACITY))
         panvk_errorf(device, VK_ERROR_INITIALIZATION_FAILED,
                      "ray tracing pipeline create rejected: pipeline %p (%u "
                      "stage(s), %u group(s), maxPipelineRayRecursionDepth %u, "
                      "dynamic stack size %s) needs a %u-byte ray tracing "
                      "stack, more than the %u bytes one thread can hold",
                      (const void *)(uintptr_t)pipeline_handle,
                      pipeline->stage_count, pipeline->group_count, depth,
                      dynamic_stack ? "yes" : "no", stack_capacity,
                      PANVK_RT_MAX_STACK_CAPACITY);

      return VK_ERROR_INITIALIZATION_FAILED;
   }

   pipeline->stack_capacity = stack_capacity;

   uint32_t scratch_size = 0;
   nir_shader *nir =
      panvk_nir_rt_calls_build_loop(pipeline, opts, flags, nir_options,
                                    stack_capacity, &scratch_size);

   if (nir == NULL) {
      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_SEGMENTS))
         panvk_errorf(device, VK_ERROR_INITIALIZATION_FAILED,
                      "ray tracing pipeline create rejected: pipeline %p (%u "
                      "stage(s), %u group(s)) produced no dispatch segment",
                      (const void *)(uintptr_t)pipeline_handle,
                      pipeline->stage_count,
                      pipeline->group_count);

      return VK_ERROR_INITIALIZATION_FAILED;
   }

   return panvk_rt_pipeline_compile_shader(device, pipeline, rs, nir,
                                           "dispatch loop", scratch_size,
                                           allocator, pipeline_handle);
}

/* ===== 栈大小 ===== */

/* 管线是否要求动态栈大小：VkPipelineDynamicStateCreateInfo 的 pDynamicStates 里有
 * VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR。那份结构可能在
 * VkRayTracingPipelineCreateInfoKHR::pDynamicState，也可能挂在它的 pNext 里的
 * VkPipelineCreateInfoKHR 的 pNext 上（Vulkan 1.4 的第二个位置）。RADV 的
 * radv_rt_pipeline_has_dynamic_stack_size（radv_pipeline_rt.c 第 939～951 行）只
 * 查第一个位置。 */
static bool
panvk_rt_pipeline_has_dynamic_stack_size(
   const VkRayTracingPipelineCreateInfoKHR *info)
{
   const VkPipelineDynamicStateCreateInfo *dynamic = info->pDynamicState;

   if (dynamic == NULL) {
      const VkPipelineCreateInfoKHR *create =
         vk_find_struct_const(info->pNext, PIPELINE_CREATE_INFO_KHR);

      if (create != NULL)
         dynamic = vk_find_struct_const(create->pNext,
                                        PIPELINE_DYNAMIC_STATE_CREATE_INFO);
   }

   if (dynamic == NULL)
      return false;

   for (uint32_t i = 0; i < dynamic->dynamicStateCount; i++) {
      if (dynamic->pDynamicStates[i] ==
          VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR)
         return true;
   }

   return false;
}

/* 管线的缺省栈大小：按阶段种类取各阶段栈大小的最大值，交给规范公式
 * （panvk_rt_default_stack_size）。单体路径各阶段的栈大小都是 0，结果也是 0（理由
 * 见 panvk_nir_rt_calls_stage_stack_size）。 */
static uint32_t
panvk_rt_pipeline_default_stack_size(const struct panvk_rt_pipeline *pipeline,
                                     uint32_t depth)
{
   const struct panvk_rt_kind_stack_sizes sizes =
      panvk_nir_rt_calls_kind_stack_sizes(pipeline);

   return panvk_rt_default_stack_size(sizes.raygen, sizes.closest_hit,
                                      sizes.miss, sizes.intersection,
                                      sizes.any_hit, sizes.callable, depth);
}

/* 组里一个着色器下标的阶段栈大小。VK_SHADER_UNUSED_KHR（0xffffffff）与越界的下标
 * 给 0：组里没有这一类着色器。 */
static uint32_t
panvk_rt_pipeline_group_stage_stack_size(
   const struct panvk_rt_pipeline *pipeline, uint32_t stage_index)
{
   if (stage_index >= pipeline->stage_count)
      return 0;

   return panvk_nir_rt_calls_stage_stack_size(pipeline, stage_index);
}

/* 释放阶段表与各阶段的 NIR（共享计数归零时）、组表、布局引用、编出的计算着色器、
 * 段表与对象本身。公共运行时的 vk_common_DestroyPipeline 经 ops->destroy 调到这里。 */
static void
panvk_rt_pipeline_destroy(struct vk_device *device,
                          struct vk_pipeline *pipeline,
                          const VkAllocationCallbacks *allocator)
{
   struct panvk_rt_pipeline *rt_pipeline =
      container_of(pipeline, struct panvk_rt_pipeline, base);

   if (rt_pipeline->shader != NULL)
      vk_shader_destroy(device, &rt_pipeline->shader->vk, allocator);

   if (rt_pipeline->layout != NULL)
      vk_pipeline_layout_unref(device, rt_pipeline->layout);

   /* 段表的各段的 NIR 与两张子表都从这一个上下文分配 */
   if (rt_pipeline->segment_ctx != NULL)
      ralloc_free(rt_pipeline->segment_ctx);

   /* 从库收进来的阶段与库共用 NIR：这里减计数，最后一个使用者释放 */
   if (rt_pipeline->stages != NULL) {
      for (uint32_t i = 0; i < rt_pipeline->stage_count; i++)
         panvk_rt_stage_unref(&rt_pipeline->stages[i]);

      vk_free2(&device->alloc, allocator, rt_pipeline->stages);
   }

   if (rt_pipeline->groups != NULL)
      vk_free2(&device->alloc, allocator, rt_pipeline->groups);

   vk_pipeline_free(device, allocator, pipeline);
}

/* 绑定光追管线：把管线编出的计算着色器交给命令缓冲的光追绑定点，并标出光追一组
 * 需要重建的脏位。
 *
 * 与计算管线绑定的写法相同（panvk_vX_shader.c 的 panvk_cmd_bind_shader）：着色器
 * 变了才置脏，置的是"着色器代码"与"推常量"两位。资源表一位由调用方在派发时按
 * 描述符状态另置（cmd_dispatch_job 按 CS 与 DESC_STATE 两位重建资源表与 SPD）。
 *
 * 非库管线的 pipeline->shader 是编出的计算着色器，单体路径与循环调度路径都编得出
 * （见 panvk_rt_pipeline_compile_monolithic 与 panvk_rt_pipeline_compile_loop）。
 * 库管线不编译，shader 为 NULL；绑定库管线属应用的错误（规范规定库不能被直接绑定），
 * 这里只把 NULL 交给命令缓冲，vkCmdTraceRaysKHR 到时写一行原因并不派发。 */
static void
panvk_rt_pipeline_cmd_bind(struct vk_command_buffer *cmd_buffer,
                           struct vk_pipeline *pipeline)
{
#if PAN_ARCH >= 10
   struct panvk_cmd_buffer *cmdbuf =
      container_of(cmd_buffer, struct panvk_cmd_buffer, vk);
   struct panvk_rt_pipeline *rt_pipeline =
      container_of(pipeline, struct panvk_rt_pipeline, base);

   if (cmdbuf->state.rt.shader != rt_pipeline->shader) {
      cmdbuf->state.rt.shader = rt_pipeline->shader;
      panvk_cmd_compute_state_set_dirty(&cmdbuf->state.rt,
                                        PANVK_CMD_COMPUTE_DIRTY_CS);
      panvk_cmd_compute_state_set_dirty(&cmdbuf->state.rt,
                                        PANVK_CMD_COMPUTE_DIRTY_PUSH_UNIFORMS);
   }

   /* 栈大小、栈容量与管线句柄记到命令缓冲：派发时本次的栈大小超过编进着色器的栈
    * 容量时写一次警告。管线要求动态栈大小时不写缺省值，保留命令缓冲里已有
    * 的动态值——动态状态跨绑定保留，规范规定 vkCmdSetRayTracingPipelineStackSizeKHR
    * 在后续的光追命令上生效（chapters/pipelines.adoc 第 7952～7962 行）。 */
   uint32_t default_stack_size = 0;
   bool dynamic_stack_size = false;

   if (rt_pipeline->shader != NULL) {
      default_stack_size = (uint32_t)rt_pipeline->shader->vk.stack_size;
      dynamic_stack_size = rt_pipeline->shader->vk.scratch_size != 0;
   }

   cmdbuf->state.rt_pipeline = panvk_rt_pipeline_to_handle(rt_pipeline);
   cmdbuf->state.rt_default_stack_size = default_stack_size;
   cmdbuf->state.rt_stack_capacity = rt_pipeline->stack_capacity;
   cmdbuf->state.rt_stack_size_dynamic = dynamic_stack_size;

   if (!dynamic_stack_size)
      cmdbuf->state.rt_stack_size = default_stack_size;
#else
   /* JM 架构（9 及以下）不报光追，光追管线在这些架构上无法创建，也没有光追绑定点
    * 的状态（jm/panvk_cmd_buffer.h 没有 state.rt）。 */
   UNUSED struct vk_command_buffer *unused_cmd_buffer = cmd_buffer;
   UNUSED struct vk_pipeline *unused_pipeline = pipeline;
#endif
}

/* 公共运行时的三个可执行属性入口直接解引用 ops 里的指针，不判空。光追管线本阶段
 * 没有可执行项，按"0 项"回答。 */
static VkResult
panvk_rt_pipeline_get_executable_properties(
   UNUSED struct vk_device *device, UNUSED struct vk_pipeline *pipeline,
   uint32_t *executable_count,
   UNUSED VkPipelineExecutablePropertiesKHR *properties)
{
   *executable_count = 0;
   return VK_SUCCESS;
}

static VkResult
panvk_rt_pipeline_get_executable_statistics(
   UNUSED struct vk_device *device, UNUSED struct vk_pipeline *pipeline,
   UNUSED uint32_t executable_index, uint32_t *statistic_count,
   UNUSED VkPipelineExecutableStatisticKHR *statistics)
{
   *statistic_count = 0;
   return VK_SUCCESS;
}

static VkResult
panvk_rt_pipeline_get_internal_representations(
   UNUSED struct vk_device *device, UNUSED struct vk_pipeline *pipeline,
   UNUSED uint32_t executable_index, uint32_t *representation_count,
   UNUSED VkPipelineExecutableInternalRepresentationKHR *representations)
{
   *representation_count = 0;
   return VK_SUCCESS;
}

static const struct vk_pipeline_ops panvk_rt_pipeline_ops = {
   .destroy = panvk_rt_pipeline_destroy,
   .get_executable_properties = panvk_rt_pipeline_get_executable_properties,
   .get_executable_statistics = panvk_rt_pipeline_get_executable_statistics,
   .get_internal_representations =
      panvk_rt_pipeline_get_internal_representations,
   .cmd_bind = panvk_rt_pipeline_cmd_bind,
};

/* 取 pLibraryInfo->pLibraries[index] 指向的库管线。不是光追管线、或建的时候没带
 * LIBRARY 位时写一行原因并返回 NULL：规范要求 pLibraries 的每一项都是用
 * VK_PIPELINE_CREATE_LIBRARY_BIT_KHR 建的光追管线（chapters/pipelines.adoc 第
 * 9869～9871 行），不核对就按 panvk_rt_pipeline 取字段会读到别的管线对象。 */
static struct panvk_rt_pipeline *
panvk_rt_pipeline_get_library(struct panvk_device *device,
                              const VkRayTracingPipelineCreateInfoKHR *info,
                              uint32_t index)
{
   const VkPipeline handle = info->pLibraryInfo->pLibraries[index];
   VK_FROM_HANDLE(vk_pipeline, base, handle);

   if (handle == VK_NULL_HANDLE) {
      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_LIBRARY_TYPE))
         panvk_errorf(device, VK_ERROR_INITIALIZATION_FAILED,
                      "ray tracing pipeline create rejected: pLibraries[%u] of "
                      "%u library(ies) is VK_NULL_HANDLE; create info %p", index,
                      info->pLibraryInfo->libraryCount, (const void *)info);

      return NULL;
   }

   if (base->bind_point != VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR ||
       !(base->flags & VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR)) {
      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_LIBRARY_TYPE))
         panvk_errorf(device, VK_ERROR_INITIALIZATION_FAILED,
                      "ray tracing pipeline create rejected: pLibraries[%u] %p "
                      "of %u library(ies) is not a ray tracing pipeline "
                      "library (bind point %d, flags 0x%08x); create info %p",
                      index, (const void *)(uintptr_t)handle,
                      info->pLibraryInfo->libraryCount, (int)base->bind_point,
                      (unsigned)base->flags, (const void *)info);

      return NULL;
   }

   return container_of(base, struct panvk_rt_pipeline, base);
}

/* 把各库接进最终管线：阶段接在自身阶段之后并共用 NIR，组换算下标后接在自身组之后，
 * 句柄沿用（lavapipe 第 64～94、196～205 行）。各库的 maxPipelineRayRecursionDepth
 * 必须与最终管线相等（chapters/pipelines.adoc 第 6972～6975 行），不等时写一行原因
 * 并返回错误。 */
static VkResult
panvk_rt_pipeline_link_libraries(struct panvk_device *device,
                                 struct panvk_rt_pipeline *pipeline,
                                 const VkRayTracingPipelineCreateInfoKHR *info)
{
   uint32_t stage_index = info->stageCount;
   uint32_t group_index = info->groupCount;

   if (info->pLibraryInfo == NULL)
      return VK_SUCCESS;

   for (uint32_t i = 0; i < info->pLibraryInfo->libraryCount; i++) {
      const struct panvk_rt_pipeline *library =
         panvk_rt_pipeline_get_library(device, info, i);

      if (library == NULL)
         return VK_ERROR_INITIALIZATION_FAILED;

      if (library->max_ray_recursion_depth !=
          info->maxPipelineRayRecursionDepth) {
         if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_LIBRARY_DEPTH))
            panvk_errorf(
               device, VK_ERROR_INITIALIZATION_FAILED,
               "ray tracing pipeline create rejected: pLibraries[%u] %p has "
               "maxPipelineRayRecursionDepth %u, not the pipeline's %u (%u "
               "library(ies), create info %p)",
               i, (const void *)(uintptr_t)info->pLibraryInfo->pLibraries[i],
               library->max_ray_recursion_depth,
               info->maxPipelineRayRecursionDepth,
               info->pLibraryInfo->libraryCount, (const void *)info);

         return VK_ERROR_INITIALIZATION_FAILED;
      }

      /* 该库的阶段在最终管线的阶段表里的起点：自身的阶段数加前面各库的阶段数。
       * 组的四个下标按它换算。 */
      const uint32_t stage_base = stage_index;

      for (uint32_t j = 0; j < library->stage_count; j++)
         panvk_rt_stage_ref(&pipeline->stages[stage_index + j],
                            &library->stages[j]);
      stage_index += library->stage_count;

      for (uint32_t j = 0; j < library->group_count; j++)
         panvk_rt_group_rebase(&library->groups[j], stage_base,
                               &pipeline->groups[group_index + j]);
      group_index += library->group_count;
   }

   return VK_SUCCESS;
}

/* 库接口给的两个上限：每个阶段声明的载荷与命中属性都不能超过
 * VkRayTracingPipelineInterfaceCreateInfoKHR 的值（chapters/pipelines.adoc 第
 * 7333～7350 行）。库管线按自己的阶段核；最终管线把库的阶段一起核——规范另要求各
 * 库的这两个上限与最终管线相等（第 6981～6985 行），库声明的量超过最终管线的上限
 * 从这里挡下，原因里写出阶段号、实际大小与上限。pLibraryInterface 为 NULL 时不核。
 */
static VkResult
panvk_rt_pipeline_check_library_interface(
   struct panvk_device *device, const struct panvk_rt_pipeline *pipeline,
   const VkRayTracingPipelineInterfaceCreateInfoKHR *interface)
{
   if (interface == NULL)
      return VK_SUCCESS;

   for (uint32_t i = 0; i < pipeline->stage_count; i++) {
      const struct panvk_rt_stage *stage = &pipeline->stages[i];

      if (stage->nir == NULL)
         continue;

      const uint32_t payload_size = panvk_rt_stage_payload_size(stage->nir);

      if (payload_size > interface->maxPipelineRayPayloadSize) {
         if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_LIBRARY_INTERFACE))
            panvk_errorf(
               device, VK_ERROR_INITIALIZATION_FAILED,
               "ray tracing pipeline create rejected: stage %u (%s) declares %u "
               "byte(s) of payload, more than maxPipelineRayPayloadSize %u from "
               "pLibraryInterface (%u stage(s), %u group(s))",
               i, mesa_shader_stage_name(stage->stage), payload_size,
               interface->maxPipelineRayPayloadSize, pipeline->stage_count,
               pipeline->group_count);

         return VK_ERROR_INITIALIZATION_FAILED;
      }

      if (stage->hit_attrib_size > interface->maxPipelineRayHitAttributeSize) {
         if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_LIBRARY_INTERFACE))
            panvk_errorf(
               device, VK_ERROR_INITIALIZATION_FAILED,
               "ray tracing pipeline create rejected: stage %u (%s) declares %u "
               "byte(s) of hit attributes, more than "
               "maxPipelineRayHitAttributeSize %u from pLibraryInterface (%u "
               "stage(s), %u group(s))",
               i, mesa_shader_stage_name(stage->stage),
               stage->hit_attrib_size,
               interface->maxPipelineRayHitAttributeSize, pipeline->stage_count,
               pipeline->group_count);

         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   return VK_SUCCESS;
}

/* 建一条光追管线：对象、布局引用、组表与组号、各阶段的 NIR。库管线（带 LIBRARY
 * 位）到此为止，不编译；最终管线把各库的阶段与组收进自己的表之后再按整条管线编译。
 * 失败时释放已建的部分并返回错误，原因由各拒绝点写出。 */
static VkResult
panvk_rt_pipeline_create(struct panvk_device *device,
                         const VkRayTracingPipelineCreateInfoKHR *info,
                         const VkAllocationCallbacks *allocator,
                         VkPipeline *out_pipeline)
{
   const VkPipelineCreateFlags2KHR flags = vk_rt_pipeline_create_flags(info);
   const bool is_library = (flags & VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR) != 0;

   /* 库不编译，布局可以为 NULL：规范只要求最终管线与库的布局相容（chapters/
    * pipelines.adoc 第 6976～6980 行）。最终管线编译时要按布局降描述符，为 NULL
    * 时拒绝。 */
   if (info->layout == VK_NULL_HANDLE && !is_library) {
      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_NO_LAYOUT))
         return panvk_errorf(device, VK_ERROR_INITIALIZATION_FAILED,
                             "ray tracing pipeline create rejected: layout is "
                             "VK_NULL_HANDLE (%u stage(s), %u group(s), flags "
                             "0x%08x)",
                             info->stageCount, info->groupCount,
                             (unsigned)flags);

      return VK_ERROR_INITIALIZATION_FAILED;
   }

   VK_FROM_HANDLE(vk_pipeline_layout, layout, info->layout);

   /* 阶段与组的总数：自身的加上各库的（lavapipe 第 1146～1154 行）。数的时候顺带
    * 核对每一项都是光追管线库，不是时写原因并拒绝。 */
   uint32_t stage_count = info->stageCount;
   uint32_t group_count = info->groupCount;

   if (info->pLibraryInfo != NULL) {
      for (uint32_t i = 0; i < info->pLibraryInfo->libraryCount; i++) {
         const struct panvk_rt_pipeline *library =
            panvk_rt_pipeline_get_library(device, info, i);

         if (library == NULL)
            return VK_ERROR_INITIALIZATION_FAILED;

         stage_count += library->stage_count;
         group_count += library->group_count;
      }
   }

   struct panvk_rt_pipeline *pipeline = vk_pipeline_zalloc(
      &device->vk, &panvk_rt_pipeline_ops, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR,
      flags, allocator, sizeof(*pipeline));
   if (pipeline == NULL)
      return vk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   if (layout != NULL)
      pipeline->layout = vk_pipeline_layout_ref(layout);

   pipeline->is_library = is_library;
   pipeline->max_ray_recursion_depth = info->maxPipelineRayRecursionDepth;
   pipeline->group_count = group_count;

   /* 启动下标的排布：编光线生成的那一份（panvk_nir_rt_pipeline.c）与这里读同一个
    * 进程内只读一次的旋钮，派发算组数时按这里记下的值（panvk_rt_pipeline.h） */
   pipeline->launch_swizzle = panvk_rt_tuning_get()->swizzle != 0;

   if (group_count > 0) {
      pipeline->groups =
         vk_zalloc2(&device->vk.alloc, allocator,
                    group_count * sizeof(*pipeline->groups), 8,
                    VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
      if (pipeline->groups == NULL) {
         panvk_rt_pipeline_destroy(&device->vk, &pipeline->base, allocator);
         return vk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
      }
   }

   for (uint32_t i = 0; i < info->groupCount; i++) {
      const VkRayTracingShaderGroupCreateInfoKHR *group_info =
         &info->pGroups[i];
      struct panvk_rt_group *group = &pipeline->groups[i];

      if (!panvk_rt_group_from_info(group_info->type,
                                    group_info->generalShader,
                                    group_info->closestHitShader,
                                    group_info->anyHitShader,
                                    group_info->intersectionShader, group)) {
         if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_GROUP_TYPE))
            panvk_errorf(device, VK_ERROR_INITIALIZATION_FAILED,
                         "ray tracing pipeline create rejected: group %u has "
                         "type %d; expected GENERAL(0), TRIANGLES_HIT_GROUP(1) "
                         "or PROCEDURAL_HIT_GROUP(2)",
                         i, (int)group_info->type);

         panvk_rt_pipeline_destroy(&device->vk, &pipeline->base, allocator);
         return VK_ERROR_INITIALIZATION_FAILED;
      }

      group->handle = p_atomic_inc_return(&device->rt_group_handle_alloc);
   }

   /* 组表里的下标指向阶段表，阶段先转好 NIR，编译时按组内联 */
   pipeline->stage_count = stage_count;

   if (stage_count > 0) {
      pipeline->stages =
         vk_zalloc2(&device->vk.alloc, allocator,
                    stage_count * sizeof(*pipeline->stages), 8,
                    VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
      if (pipeline->stages == NULL) {
         panvk_rt_pipeline_destroy(&device->vk, &pipeline->base, allocator);
         return vk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
      }
   }

   if (info->stageCount > 0) {
      const uint32_t cap = util_next_power_of_two(MAX2(info->stageCount * 2, 8));
      const uint32_t mask = cap - 1;
      uint32_t *buckets =
         vk_alloc2(&device->vk.alloc, allocator, cap * sizeof(*buckets), 8,
                   VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
      uint32_t *hashes =
         vk_alloc2(&device->vk.alloc, allocator,
                   info->stageCount * sizeof(*hashes), 8,
                   VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
      const VkShaderModuleCreateInfo **inline_sms =
         vk_alloc2(&device->vk.alloc, allocator,
                   info->stageCount * sizeof(*inline_sms), 8,
                   VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);

      if (buckets != NULL && hashes != NULL && inline_sms != NULL)
         memset(buckets, 0xff, cap * sizeof(*buckets));

      for (uint32_t i = 0; i < info->stageCount; i++) {
         const VkPipelineShaderStageCreateInfo *si = &info->pStages[i];
         const VkShaderModuleCreateInfo *inline_sm = NULL;
         bool can_dedup = buckets != NULL && hashes != NULL &&
                          inline_sms != NULL &&
                          panvk_rt_stage_pnext_dedup_ok(si, &inline_sm);
         uint32_t matched = UINT32_MAX;
         uint32_t h = 0;

         if (can_dedup) {
            inline_sms[i] = inline_sm;
            h = panvk_rt_stage_info_hash(si, inline_sm);
            hashes[i] = h;

            uint32_t slot = h & mask;
            while (buckets[slot] != UINT32_MAX) {
               const uint32_t prev = buckets[slot];
               if (hashes[prev] == h &&
                   panvk_rt_stage_info_equal(&info->pStages[prev],
                                             inline_sms[prev], si, inline_sm)) {
                  matched = prev;
                  break;
               }
               slot = (slot + 1) & mask;
            }

            if (matched == UINT32_MAX)
               buckets[slot] = i;
         }

         if (matched != UINT32_MAX) {
            panvk_rt_stage_ref(&pipeline->stages[i],
                               &pipeline->stages[matched]);
            continue;
         }

         VkResult result = panvk_rt_pipeline_prepare_stage(
            device, info, i, &pipeline->stages[i]);

         if (result != VK_SUCCESS) {
            vk_free2(&device->vk.alloc, allocator, buckets);
            vk_free2(&device->vk.alloc, allocator, hashes);
            vk_free2(&device->vk.alloc, allocator, inline_sms);
            panvk_rt_pipeline_destroy(&device->vk, &pipeline->base, allocator);
            return result;
         }
      }

      vk_free2(&device->vk.alloc, allocator, buckets);
      vk_free2(&device->vk.alloc, allocator, hashes);
      vk_free2(&device->vk.alloc, allocator, inline_sms);
   }

   /* 各库的阶段与组接在自身之后 */
   VkResult link_result =
      panvk_rt_pipeline_link_libraries(device, pipeline, info);

   if (link_result != VK_SUCCESS) {
      panvk_rt_pipeline_destroy(&device->vk, &pipeline->base, allocator);
      return link_result;
   }

   /* 库接口的两个上限，库管线与最终管线都核 */
   link_result = panvk_rt_pipeline_check_library_interface(
      device, pipeline, info->pLibraryInterface);

   if (link_result != VK_SUCCESS) {
      panvk_rt_pipeline_destroy(&device->vk, &pipeline->base, allocator);
      return link_result;
   }

   /* 库管线到此为止：不选路径、不编译，组句柄仍然可查 */
   if (is_library) {
      *out_pipeline = panvk_rt_pipeline_to_handle(pipeline);

      return VK_SUCCESS;
   }

   /* 描述符按管线的布局降：内联进来的阶段用到的绑定要在布局里查。健壮性状态取
    * VkRayTracingPipelineCreateInfoKHR::pNext 里的那一份（rt_stage_to_nir 同）。推常
    * 量区里两个偏移都是 PanVK 的布局，本文件（按架构编）算好交给与架构无关的生成
    * 函数：驱动 sysval 的基址与命令结构地址一项的偏移。 */
   struct vk_pipeline_robustness_state rs;

   vk_pipeline_robustness_state_fill(&device->vk, &rs, info->pNext, NULL);

   const struct panvk_rt_compile_options opts = {
      .sysval_base = SYSVALS_PUSH_CONST_BASE,
      .table_addr_offset =
         (uint32_t)offsetof(struct panvk_compute_sysvals, rt_table_addr),
   };
   const bool dynamic_stack = panvk_rt_pipeline_has_dynamic_stack_size(info);

   /* 选路径：不是库、阶段数少于 50、没有可调用阶段、最近命中与未命中里没有
    * trace_ray 时走单体路径；其余走循环调度路径。任意命中与相交阶段里含 trace_ray
    * 时两条路径都不支持，建管线时拒绝（见下面）。 */
   const enum panvk_rt_loop_path_reason loop_reason =
      panvk_rt_pipeline_loop_path_reason(pipeline, flags);
   pipeline->is_recursive = panvk_rt_pipeline_is_recursive(pipeline);
   const VkPipeline pipeline_handle = panvk_rt_pipeline_to_handle(pipeline);
   VkResult result;

   /* 任意命中与相交阶段不切段（设计第 3 条）。单体路径把它们内联进遍历回调，内联
    * 会在每一层嵌套里重复展开同一个阶段；循环调度路径也把它们内联进遍历回调，而
    * 遍历段不可挂起与恢复，里面残留的 trace_ray 没有路径能降低，编到 bifrost 会命中
    * "Unhandled intrinsic" 断言。这是本阶段的限制：待后续阶段把遍历段也切分之后再
    * 支持。 */
   uint32_t traversal_trace_ray_count = 0;
   const uint32_t traversal_stage = panvk_rt_pipeline_traversal_trace_ray_stage(
      pipeline->stages, pipeline->stage_count, &traversal_trace_ray_count);

   if (traversal_stage < pipeline->stage_count) {
      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_NESTED_TRACE_RAY))
         panvk_errorf(
            device, VK_ERROR_FEATURE_NOT_PRESENT,
            "ray tracing pipeline create rejected: pipeline %p stage %u (%s) "
            "has %u trace_ray or hit object call(s); any-hit and intersection "
            "shaders "
            "are inlined into the traversal callback of both paths, the "
            "traversal segment cannot be suspended or resumed, so trace_ray "
            "there cannot be lowered in this build (flags 0x%08x, %u stage(s), "
            "%u group(s))",
            (const void *)(uintptr_t)pipeline_handle, traversal_stage,
            mesa_shader_stage_name(pipeline->stages[traversal_stage].stage),
            traversal_trace_ray_count, (unsigned)flags, pipeline->stage_count,
            pipeline->group_count);

      result = VK_ERROR_FEATURE_NOT_PRESENT;
   } else if (loop_reason == PANVK_RT_LOOP_PATH_NONE) {
      result = panvk_rt_pipeline_compile_monolithic(
         device, pipeline, &rs, &opts, flags, allocator, pipeline_handle);
   } else {
      panvk_rt_pipeline_log_loop_path(pipeline, loop_reason, pipeline_handle);

      result = panvk_rt_pipeline_compile_loop(
         device, pipeline, &rs, &opts, flags,
         info->maxPipelineRayRecursionDepth, dynamic_stack, allocator,
         pipeline_handle);
   }

   if (result != VK_SUCCESS) {
      panvk_rt_pipeline_destroy(&device->vk, &pipeline->base, allocator);
      return result;
   }

   /* 栈大小：缺省值按规范公式算好，与"是否要求动态栈"一起记在管线编出的计算着色器
    * 的两个字段上，绑定时由 cmd_bind 抄进命令缓冲；栈容量在编译循环调度路径时已记在
    * 管线对象上（pipeline->stack_capacity）。派发时本次的栈大小超过栈容量只写一次
    * 警告。
    *
    * vk_shader::stack_size 的定义就是 RT 着色器的栈大小（src/vulkan/runtime/
    * vk_shader.h 的注释是 "Stack size for RT shaders"），vk_shader::scratch_size 只在
    * 公共运行时的 vk_rt_pipeline 那一路上用到；本驱动不用那一路，计算派发与光追派发
    * 都不读它们（全树读这两个字段的只有 src/vulkan/runtime/vk_pipeline.c 的
    * vk_rt_pipeline 一族）。
    *
    * 单体路径的栈大小与栈容量都是 0，也不认动态栈：那条路径没有栈（见
    * panvk_nir_rt_calls_stage_stack_size）。 */
   const bool monolithic = loop_reason == PANVK_RT_LOOP_PATH_NONE;

   pipeline->shader->vk.stack_size = panvk_rt_pipeline_default_stack_size(
      pipeline, info->maxPipelineRayRecursionDepth);
   pipeline->shader->vk.scratch_size = (!monolithic && dynamic_stack) ? 1 : 0;

   *out_pipeline = panvk_rt_pipeline_to_handle(pipeline);

   return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(CreateRayTracingPipelinesKHR)(
   VkDevice _device, UNUSED VkDeferredOperationKHR deferredOperation,
   UNUSED VkPipelineCache pipelineCache, uint32_t createInfoCount,
   const VkRayTracingPipelineCreateInfoKHR *pCreateInfos,
   const VkAllocationCallbacks *pAllocator, VkPipeline *pPipelines)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VkResult result = VK_SUCCESS;

   /* 延迟主机操作与管线缓存本阶段都不参与：PanVK 不实现延迟主机操作，光追管线也
    * 不进 VkPipelineCache（核定第 3 条）。 */
   memset(pPipelines, 0, createInfoCount * sizeof(*pPipelines));

   uint32_t i = 0;
   for (; i < createInfoCount; i++) {
      VkResult tmp_result = panvk_rt_pipeline_create(
         device, &pCreateInfos[i], pAllocator, &pPipelines[i]);

      if (tmp_result != VK_SUCCESS) {
         result = tmp_result;
         pPipelines[i] = VK_NULL_HANDLE;

         if (vk_rt_pipeline_create_flags(&pCreateInfos[i]) &
             VK_PIPELINE_CREATE_2_EARLY_RETURN_ON_FAILURE_BIT_KHR)
            break;
      }
   }

   for (; i < createInfoCount; i++)
      pPipelines[i] = VK_NULL_HANDLE;

   return result;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(GetRayTracingShaderGroupHandlesKHR)(
   VkDevice _device, VkPipeline _pipeline, uint32_t firstGroup,
   uint32_t groupCount, size_t dataSize, void *pData)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VK_FROM_HANDLE(panvk_rt_pipeline, pipeline, _pipeline);
   uint8_t *data = pData;

   /* 库管线同样可用：库的组表与句柄在建库时就分配好了，这里只按表读出。最终管线
    * 里的库组沿用同一批句柄。 */

   /* 规范要求 dataSize 至少 groupCount × 32（VKS raytracing.adoc 第 835～862 行）。
    * 不够属应用错误，写一行原因后按规范唯一可用的返回码回答。 */
   const size_t needed = (size_t)groupCount * PANVK_RT_GROUP_HANDLE_SIZE;

   if (dataSize < needed) {
      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_HANDLE_SIZE))
         return panvk_errorf(
            device, VK_ERROR_OUT_OF_HOST_MEMORY,
            "ray tracing shader group handles rejected: dataSize %zu is "
            "smaller than groupCount %u x %u bytes = %zu (firstGroup %u, "
            "pipeline %p)",
            dataSize, groupCount, PANVK_RT_GROUP_HANDLE_SIZE, needed,
            firstGroup, (const void *)(uintptr_t)_pipeline);

      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   /* firstGroup 与 groupCount 越界是应用的错误，按公共运行时的同类入口一样断言。 */
   assert((size_t)firstGroup + groupCount <= pipeline->group_count);

   for (uint32_t i = 0; i < groupCount; i++)
      panvk_rt_write_handle(pipeline->groups[firstGroup + i].handle,
                            data + i * PANVK_RT_GROUP_HANDLE_SIZE);

   return VK_SUCCESS;
}

/* 组里一个着色器要的栈大小。
 *
 * 分支照 RADV（radv_pipeline_rt.c 第 1469～1487 行）：一般与最近命中取组里的对应
 * 着色器；任意命中在组里有相交着色器时返回 0（任意命中内联在相交着色器里，栈记在
 * 相交阶段上）；相交取相交着色器；表外值返回 0。组里没有这个着色器时同样返回 0，
 * RADV 此时取到 stages[VK_SHADER_UNUSED_KHR]，本驱动显式判掉。分支抽成
 * panvk_rt_stack.h 的纯函数 panvk_rt_group_stack_size，单测按
 * VkShaderGroupShaderKHR 的每个取值与表外值各输入一遍。
 *
 * 值由 panvk_nir_rt_calls_stage_stack_size 给出：单体路径 0，循环调度路径是本层帧里
 * 的局部变量与各调用点的"帧 + 16 字节返回项"中的最大值。RADV 另加遍历着色器的栈
 * （第 1490～1497 行）：它的遍历是单独编出的着色器，遍历要用的栈要应用在每一个可被
 * 遍历调用的阶段上留出来。本驱动的遍历内联在调度循环的计算着色器里，遍历的变量是
 * 那个着色器的静态变量，不需要应用另留，因此不加。
 *
 * 与应用自己算栈大小时用的值一致：缺省栈大小公式的各项（
 * panvk_rt_pipeline_default_stack_size）与这里回答的是同一个函数算出的同一批值。 */
VKAPI_ATTR VkDeviceSize VKAPI_CALL
panvk_per_arch(GetRayTracingShaderGroupStackSizeKHR)(
   UNUSED VkDevice _device, VkPipeline _pipeline, uint32_t group,
   VkShaderGroupShaderKHR groupShader)
{
   VK_FROM_HANDLE(panvk_rt_pipeline, pipeline, _pipeline);

   /* 组号越界是应用的错误。本入口只返回大小、没有错误码，按规范唯一可行的回答是 0，
    * 写一行原因。 */
   if (group >= pipeline->group_count) {
      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_GROUP_RANGE))
         mesa_loge("ray tracing shader group stack size rejected: group %u is "
                   "not smaller than the pipeline's group count %u (pipeline "
                   "%p)",
                   group, pipeline->group_count,
                   (const void *)(uintptr_t)_pipeline);

      return 0;
   }

   const struct panvk_rt_group *rt_group = &pipeline->groups[group];
   const struct panvk_rt_group_stack_sizes sizes = {
      .general =
         panvk_rt_pipeline_group_stage_stack_size(pipeline, rt_group->general),
      .closest_hit = panvk_rt_pipeline_group_stage_stack_size(
         pipeline, rt_group->closest_hit),
      .any_hit =
         panvk_rt_pipeline_group_stage_stack_size(pipeline, rt_group->any_hit),
      .intersection = panvk_rt_pipeline_group_stage_stack_size(
         pipeline, rt_group->intersection),
      .has_intersection = rt_group->intersection != VK_SHADER_UNUSED_KHR,
   };

   return panvk_rt_group_stack_size(groupShader, &sizes);
}

/* 光追管线的管线二进制与键查询：两个入口都在光追对象上拦下并写一行原因。
 *
 * 本驱动不为光追管线出二进制（核定第 3 条）：光追管线不进管线缓存，也没有可取出
 * 的二进制。规范规定内部缓存缺少对应项时返回 VK_PIPELINE_BINARY_MISSING_KHR
 * （chapters/pipelines.adoc 第 9373 行），这是本驱动重试光追管线时唯一可给的回答。
 *
 * 另一个原因是公共实现在光追对象上按 vk_rt_pipeline 读字段。公共的
 * VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR 分支与
 * vk_get_rt_pipeline_compile_info 的库分支把对象当 struct vk_rt_pipeline 取
 * stage_count 与 stages（container_of），而 panvk_rt_pipeline 的字段顺序不同
 * （layout、group_count、groups……）：读出的阶段数落在别的字段上，随后按这个数取
 * 阶段表即访问无效地址。因此在入口处判出光追对象，交给公共实现之前返回。
 */

/* 创建信息 pNext 链里的光追管线创建信息，找到时返回该结构，否则返回 NULL。KHR 与
 * NV 两种都认：两者都是光追管线。 */
static const VkBaseInStructure *
panvk_rt_pipeline_find_create_info(const VkPipelineCreateInfoKHR *create_info)
{
   if (create_info == NULL)
      return NULL;

   vk_foreach_struct_const(s, create_info->pNext) {
      switch (s->sType) {
      case VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR:
      case VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_NV:
         return s;
      default:
         break;
      }
   }

   return NULL;
}

/* 写一行"光追管线不出二进制"的原因，同一原因只写第一次，返回规范给这个情形的
 * VK_PIPELINE_BINARY_MISSING_KHR。rt_info 是创建信息里找到的光追结构；经管线句柄
 * 判出光追时为 NULL，此时 sType 打印二进制创建信息自身的值。 */
static VkResult
panvk_rt_pipeline_reject_binary(struct panvk_device *device,
                                const VkPipelineBinaryCreateInfoKHR *create_info,
                                const VkBaseInStructure *rt_info)
{
   const bool via_pipeline = create_info->pipeline != VK_NULL_HANDLE;

   if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_BINARY))
      return panvk_errorf(
         device, VK_PIPELINE_BINARY_MISSING_KHR,
         "pipeline binary create rejected: %s %p is a ray tracing pipeline "
         "(pipeline %p, pPipelineCreateInfo %p, sType 0x%08x); this driver "
         "does not produce pipeline binaries for ray tracing pipelines, so the "
         "internal cache has no entry",
         via_pipeline ? "pipeline" : "create info",
         via_pipeline ? (const void *)(uintptr_t)create_info->pipeline
                      : (const void *)create_info,
         (const void *)(uintptr_t)create_info->pipeline,
         (const void *)create_info->pPipelineCreateInfo,
         (unsigned)(rt_info != NULL ? rt_info->sType : create_info->sType));

   return VK_PIPELINE_BINARY_MISSING_KHR;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(CreatePipelineBinariesKHR)(
   VkDevice _device, const VkPipelineBinaryCreateInfoKHR *pCreateInfo,
   const VkAllocationCallbacks *pAllocator,
   VkPipelineBinaryHandlesInfoKHR *pBinaries)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   const VkBaseInStructure *rt_info = NULL;
   bool is_rt_pipeline;

   if (pCreateInfo->pipeline != VK_NULL_HANDLE) {
      VK_FROM_HANDLE(vk_pipeline, pipeline, pCreateInfo->pipeline);

      is_rt_pipeline =
         pipeline->bind_point == VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR;
   } else {
      rt_info =
         panvk_rt_pipeline_find_create_info(pCreateInfo->pPipelineCreateInfo);
      is_rt_pipeline = rt_info != NULL;
   }

   if (is_rt_pipeline)
      return panvk_rt_pipeline_reject_binary(device, pCreateInfo, rt_info);

   return vk_common_CreatePipelineBinariesKHR(_device, pCreateInfo, pAllocator,
                                              pBinaries);
}

/* 查询键同样不提供：本驱动不为光追管线出二进制，没有可返回的键。返回
 * VK_ERROR_FEATURE_NOT_PRESENT 并在原因里写明否定的是哪一种光追创建信息、库里是
 * 否有管线。pLibraryInfo 不为空的一支若交给公共实现，会经
 * vk_get_rt_pipeline_compile_info 按 vk_rt_pipeline 读库对象（见上面的原因），
 * 同样不能在入口处放行。 */
VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(GetPipelineKeyKHR)(
   VkDevice _device, const VkPipelineCreateInfoKHR *pPipelineCreateInfo,
   VkPipelineBinaryKeyKHR *pPipelineKey)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   const VkBaseInStructure *rt_info =
      panvk_rt_pipeline_find_create_info(pPipelineCreateInfo);

   if (rt_info != NULL) {
      const bool has_library_info =
         rt_info->sType == VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR &&
         ((const VkRayTracingPipelineCreateInfoKHR *)rt_info)->pLibraryInfo != NULL;

      if (panvk_rt_pipeline_log_once(PANVK_RT_PIPELINE_LOG_KEY))
         return panvk_errorf(
            device, VK_ERROR_FEATURE_NOT_PRESENT,
            "pipeline key query rejected: create info %p lists a ray tracing "
            "pipeline (sType 0x%08x, pLibraryInfo %s); this driver does not "
            "produce pipeline binaries for ray tracing pipelines, so there is "
            "no key to return",
            (const void *)pPipelineCreateInfo, (unsigned)rt_info->sType,
            has_library_info ? "set" : "NULL");

      return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   return vk_common_GetPipelineKeyKHR(_device, pPipelineCreateInfo,
                                      pPipelineKey);
}
