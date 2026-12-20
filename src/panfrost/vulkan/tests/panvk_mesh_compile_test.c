/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 网格着色器走驱动完整编译链的单测：vkgeom -mesh 的 16 项各编一遍，每一项用开发板
 * 同一份 SPIR-V（mesh_shaders/vkgeom_*.spv，头文件里记着 sha256；vkgeom 打印的着色器
 * 摘要列出其中 13 份，这 13 份的 sha256 前 16 位与摘要相同；其余的 mesh_count、
 * mesh_cull、mesh_lines、mesh_points、mesh_zero 与 mesa/tests/vkgeom/ 下的同名 .spv
 * 逐字节相同；mesh-grid 沿用已有的 mesh_shaders/mesh_grid.spv，它与 vkgeom 的
 * mesh_grid.spv 逐字节相同）、同一个片元段与同一份管线布局（mesh-ssbo 有一个存储缓冲的集合
 * 与 16 字节推送常量，其余项没有描述符）。SPIR-V 经离线设备（开发板的 GPU 参数）转成
 * NIR，再交给驱动的 compile_shader_variants：panvk_lower_nir（含描述符降低）、主段降低、
 * panvk_compile_nir（后处理、sysval 降低、lower_load_push_consts、pan_shader_compile）
 * 与光栅段的生成、编译，一步不另写。每项先编它的片元段，网格段收片元段的
 * noperspective 与图元号两项，与批量入口 compile_shaders 的次序相同。上传要设备内存，
 * 离线设备没有，所以不经批量入口。
 *
 * 编完后核对命令录制要用的几项，并按录制时打包推常量的同一套规则（
 * panvk_vX_cmd_push_constant.c 的 pack_push_uniforms）重算一遍：
 *   - 两段的 sysval 位图只落在图形 sysval 结构之内，打包写出的 64 位字数等于
 *     fau.total_count（录制按 total_count 分配推常量块，写多了就越界）；
 *   - 主段只用到图形 sysval 的 mesh 一组：heap 单元；本次绘制与当前批的其余参数
 *     （起始组号、应用的网格、绘制号）由命令流写进 heap 起点的网格控制块，主段读
 *     全局内存，不再占 sysval 的字；
 *   - 主段的工作组大小等于网格段声明的 local_size，每组调用数不超过硬件按主段
 *     工作寄存器数算出的线程上限；
 *   - 布局的输出上限与图元顶点数等于网格段声明的值，槽大小等于布局函数按同一组
 *     槽算出的值；
 *   - 带描述符的项：主段用到的集合与动态缓冲个数、读到推送常量；
 *   - 二进制非空，FAU 总数不超过硬件的 64 个字。
 * 每项每段打印一行 info，供与开发板读数对照。
 *
 * 最后另编两份任务段（mesh_shaders/task_basic.spv 与 task_big.spv）：核对它编成一个
 * 计算变体、带上 is_task 标记、payload 的字节数（4 与 16384）记在着色器上，sysval
 * 只用到 heap 单元，二进制非空。
 *
 * 再编 vkgeom -mesh2 用到的十一组着色器（mesh_shaders/vkgeom_mesh2_*.spv）：有任务段
 * 的项，网格段按"接任务段"的形状编，核对两段编得出来、payload 的字节数与主段只读
 * heap 单元。
 *
 * 另编一对不用网格与任务着色器的普通程序（mesh_shaders/plain_vs.spv 与 plain_fs.spv），
 * 按普通图形管线的次序编（先片元段，顶点段收它的 varying 信息），序列化后打印二进制的
 * SHA-256。网格与任务阶段的改动不应改变这两个值，两次编译各比对一次。
 *
 * 用例 A（mesh-tri）与用例 B（mesh-batch，声明 256 个顶点、256 个图元、8 个逐顶点
 * 输出）另打印两段编译各步的耗时：spirv_to_nir、驱动预处理、主段降低、主段后端编译、
 * 光栅段生成、光栅段预处理、光栅段后端编译，每步一行。后五步在驱动里完成，耗时与
 * 开始时的 NIR 指令数由驱动的网格一支记下（见 panvk_vX_shader.c 的
 * panvk_per_arch(mesh_profile)），前两步由本文件计时。各步耗时只打印、不判定。
 */
// 文档：VK-GTS-MESH

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "util/bitset.h"
#include "util/os_time.h"
#include "pan_props.h"
#include "panvk_entrypoints.h"
#include "panvk_mesh_plan.h"
#include "panvk_offline.h"
#include "panvk_shader.h"
#include "util/blob.h"
#include "vk_descriptor_set_layout.h"

#include "mesh_shaders/mesh_grid_spv.h"
#include "mesh_shaders/plain_fs_spv.h"
#include "mesh_shaders/plain_vs_spv.h"
#include "mesh_shaders/task_basic_spv.h"
#include "mesh_shaders/task_big_spv.h"
#include "mesh_shaders/vkgeom_mesh2_3d_mesh_spv.h"
#include "mesh_shaders/vkgeom_mesh2_3d_task_spv.h"
#include "mesh_shaders/vkgeom_mesh2_atomic_mesh_spv.h"
#include "mesh_shaders/vkgeom_mesh2_atomic_task_spv.h"
#include "mesh_shaders/vkgeom_mesh2_cond_mesh_spv.h"
#include "mesh_shaders/vkgeom_mesh2_drawid_mesh_spv.h"
#include "mesh_shaders/vkgeom_mesh2_grid_mesh_spv.h"
#include "mesh_shaders/vkgeom_mesh2_grid_task_spv.h"
#include "mesh_shaders/vkgeom_mesh2_many_mesh_spv.h"
#include "mesh_shaders/vkgeom_mesh2_many_task_spv.h"
#include "mesh_shaders/vkgeom_mesh2_one_mesh_spv.h"
#include "mesh_shaders/vkgeom_mesh2_one_task_spv.h"
#include "mesh_shaders/vkgeom_mesh2_order_mesh_spv.h"
#include "mesh_shaders/vkgeom_mesh2_order_task_spv.h"
#include "mesh_shaders/vkgeom_mesh2_payload_mesh_spv.h"
#include "mesh_shaders/vkgeom_mesh2_payload_task_spv.h"
#include "mesh_shaders/vkgeom_mesh2_view_mesh_spv.h"
#include "mesh_shaders/vkgeom_mesh2_view_task_spv.h"
#include "mesh_shaders/vkgeom_mesh2_zero_mesh_spv.h"
#include "mesh_shaders/vkgeom_mesh2_zero_task_spv.h"
#include "mesh_shaders/vkgeom_mesh_batch_spv.h"
#include "mesh_shaders/vkgeom_mesh_clip_spv.h"
#include "mesh_shaders/vkgeom_mesh_col_spv.h"
#include "mesh_shaders/vkgeom_mesh_count_spv.h"
#include "mesh_shaders/vkgeom_mesh_cull_spv.h"
#include "mesh_shaders/vkgeom_mesh_layer_spv.h"
#include "mesh_shaders/vkgeom_mesh_lines_spv.h"
#include "mesh_shaders/vkgeom_mesh_order_spv.h"
#include "mesh_shaders/vkgeom_mesh_perprim_spv.h"
#include "mesh_shaders/vkgeom_mesh_points_spv.h"
#include "mesh_shaders/vkgeom_mesh_ppcol_spv.h"
#include "mesh_shaders/vkgeom_mesh_primid_fs_spv.h"
#include "mesh_shaders/vkgeom_mesh_primid_spv.h"
#include "mesh_shaders/vkgeom_mesh_ssbo_spv.h"
#include "mesh_shaders/vkgeom_mesh_tri_spv.h"
#include "mesh_shaders/vkgeom_mesh_viewport_spv.h"
#include "mesh_shaders/vkgeom_mesh_wg128_spv.h"
#include "mesh_shaders/vkgeom_mesh_zero_spv.h"

static struct panvk_offline *offline;
static int failures;

/* 驱动逐步计时的开关与结果（panvk_vX_shader.c 的网格一支）：关闭时编译步骤与二进制
 * 不受影响，打开后编一次网格着色器记下五项，次序是主段降低、主段后端编译、光栅段
 * 生成、光栅段预处理、光栅段后端编译。每项一个耗时与一个指令数。 */
#define DRIVER_STEP_COUNT 5

extern bool panvk_per_arch(mesh_profile);
extern uint64_t panvk_per_arch(mesh_profile_ns)[DRIVER_STEP_COUNT];
extern unsigned panvk_per_arch(mesh_profile_instrs)[DRIVER_STEP_COUNT];

/* 逐步计时的七步。前两步在本文件计时，后五步取自驱动记下的五项，次序相同。 */
enum mesh_step {
   MESH_STEP_SPIRV_TO_NIR,
   MESH_STEP_PREPROCESS,
   MESH_STEP_MAIN_LOWER,
   MESH_STEP_MAIN_BACKEND,
   MESH_STEP_RAST_GENERATE,
   MESH_STEP_RAST_PREPROCESS,
   MESH_STEP_RAST_BACKEND,
   MESH_STEP_COUNT,
};

/* 每步的耗时（纳秒）与这一步开始时的 NIR 指令数。第一步没有输入的 NIR，记它转出的
 * 条数；光栅段生成一步没有输入的 NIR，记它生成的条数。 */
struct mesh_steps {
   uint64_t ns[MESH_STEP_COUNT];
   unsigned instrs[MESH_STEP_COUNT];
};

static const char *const mesh_step_names[MESH_STEP_COUNT] = {
   "spirv_to_nir", "driver_preprocess", "main_lower", "main_backend",
   "rast_generate", "rast_preprocess", "rast_backend",
};

/* 一份 NIR 的指令数：各函数实现的各块相加。 */
static unsigned
nir_instr_count(const nir_shader *nir)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, (nir_shader *)nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block)
            count++;
      }
   }

   return count;
}

/* spirv_to_nir 结束的时刻与转出的指令数。offline_stage_to_nir 在预处理之前调用它。 */
struct spirv_step {
   uint64_t ns;
   unsigned instrs;
};

static void
record_spirv_step(const nir_shader *nir, void *data)
{
   struct spirv_step *step = data;

   step->ns = os_time_get_nano();
   step->instrs = nir_instr_count(nir);
}

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         fflush(stdout);                                                       \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 硬件的 FAU 字数（panvk_vX_shader.c 的 FAU_WORD_COUNT） */
#define HW_FAU_WORDS 64u

/* 一项用到的管线布局：vkgeom 的 g.pl 没有集合与推送常量；mesh-ssbo 的布局按
 * vkgeom_mesh.h 的 mesh_ssbo_create 建。 */
enum pl_kind {
   PL_EMPTY,
   PL_SSBO,
};

struct spv {
   const char *name;
   const uint32_t *code;
   size_t size;
};

#define SPV(n) {#n, n##_spv, sizeof(n##_spv)}

static const struct spv fs_col = SPV(vkgeom_mesh_col);
static const struct spv fs_ppcol = SPV(vkgeom_mesh_ppcol);
static const struct spv fs_primid = SPV(vkgeom_mesh_primid_fs);
static const struct spv ts_basic = SPV(task_basic);
static const struct spv ts_big = SPV(task_big);
static const struct spv plain_vs = SPV(plain_vs);
static const struct spv plain_fs = SPV(plain_fs);

/* 一项的期望：网格段声明的 local_size_x（各项的 y、z 都是 1）、max_vertices、
 * max_primitives 与输出图元的顶点数，取自 mesa/tests/vkgeom 下同名 .mesh 源码。 */
struct mesh_case {
   const char *name;
   struct spv ms;
   const struct spv *fs;
   enum pl_kind pl;
   uint32_t local_x;
   uint32_t max_vertices;
   uint32_t max_primitives;
   uint32_t prim_verts;
};

/* 开发板 GPU 的线程参数。离线设备的内核属性只填编译要的三项，线程数为 0，这里按
 * 开发板内核驱动启动日志的线程寄存器 "thread 04010000/2048/1024/1024"（开发板实测）
 * 补上，换算同 pan_wddm_kmod.c 的 wddm_dev_query_props：每核线程数 2048，每组线程数
 * 1024，每核寄存器数取 thread_features 低 22 位 0x10000。 */
static struct pan_kmod_dev_props
board_thread_props(void)
{
   struct pan_kmod_dev_props props = offline->kmod_dev.props;

   props.max_threads_per_core = 2048;
   props.max_threads_per_wg = 1024;
   props.num_registers_per_core = 0x04010000u & 0x3fffff;
   return props;
}

/* 编译时交给 compile_shader_variants 的管线状态。缺省为 NULL（没有管线状态的编译）；
 * 多视图用例在编译期间把它指向只带渲染视图掩码的一份状态。 */
static const struct vk_graphics_pipeline_state *compile_state;

static struct panvk_shader *
compile_stage(const char *name, VkShaderStageFlagBits vk_stage,
              mesa_shader_stage stage, const struct spv *spv,
              VkShaderStageFlags next_stage_mask, uint32_t set_layout_count,
              struct vk_descriptor_set_layout *const *set_layouts,
              uint32_t push_range_count, const VkPushConstantRange *push_ranges,
              const uint32_t *noperspective, const bool *fs_reads_primitive_id,
              bool mesh_has_task, struct mesh_steps *steps)
{
   const VkShaderModuleCreateInfo module_info = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = spv->size,
      .pCode = spv->code,
   };
   const VkPipelineShaderStageCreateInfo stage_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .pNext = &module_info,
      .stage = vk_stage,
      .pName = "main",
   };
   struct vk_pipeline_robustness_state rs;
   struct panvk_shader *shader = NULL;
   nir_shader *nir = NULL;
   struct spirv_step spirv_step = {0};
   const uint64_t t0 = os_time_get_nano();

   VkResult result = panvk_per_arch(offline_stage_to_nir)(
      offline, &stage_info, NULL, &rs,
      steps != NULL ? record_spirv_step : NULL,
      steps != NULL ? &spirv_step : NULL, &nir);
   CHECK(result == VK_SUCCESS && nir != NULL,
         "%s %s: spirv to nir: VkResult %d", name, spv->name, result);
   if (result != VK_SUCCESS || nir == NULL)
      return NULL;

   if (steps != NULL) {
      const uint64_t t1 = os_time_get_nano();

      steps->ns[MESH_STEP_SPIRV_TO_NIR] = spirv_step.ns - t0;
      steps->instrs[MESH_STEP_SPIRV_TO_NIR] = spirv_step.instrs;
      steps->ns[MESH_STEP_PREPROCESS] = t1 - spirv_step.ns;
      steps->instrs[MESH_STEP_PREPROCESS] = spirv_step.instrs;
   }

   struct vk_shader_compile_info info = {
      .stage = stage,
      /* 管线没有任务段时运行时给网格段加这一位（vk_pipeline.c 的 part_stages）；
       * 接任务段的网格段不带它，主段按任务记录还原组号、从记录里读 payload。 */
      .flags = stage == MESA_SHADER_MESH && !mesh_has_task
                  ? VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT
                  : 0,
      .next_stage_mask = next_stage_mask,
      .nir = nir,
      .robustness = &rs,
      .set_layout_count = set_layout_count,
      .set_layouts = set_layouts,
      .push_constant_range_count = push_range_count,
      .push_constant_ranges = push_ranges,
   };
   if (steps != NULL)
      panvk_per_arch(mesh_profile) = true;

   result = panvk_per_arch(compile_shader_variants)(
      &offline->dev, &info, compile_state, noperspective, fs_reads_primitive_id,
      &offline->dev.vk.enabled_features, true, &offline->dev.vk.alloc,
      &shader);

   if (steps != NULL) {
      for (unsigned i = 0; i < DRIVER_STEP_COUNT; i++) {
         steps->ns[MESH_STEP_MAIN_LOWER + i] =
            panvk_per_arch(mesh_profile_ns)[i];
         steps->instrs[MESH_STEP_MAIN_LOWER + i] =
            panvk_per_arch(mesh_profile_instrs)[i];
      }
      panvk_per_arch(mesh_profile) = false;
   }

   ralloc_free(nir);
   CHECK(result == VK_SUCCESS && shader != NULL, "%s %s: compile: VkResult %d",
         name, spv->name, result);
   return result == VK_SUCCESS ? shader : NULL;
}

/* 录制打包推常量时写出的 64 位字数：sysval 位图、用户推常量位图与常量 FAU，规则与
 * pack_push_uniforms 相同。sysval 的下标越出图形 sysval 结构时记一次。
 *
 * 这是驱动规则的一份副本，两处要同步改：驱动侧是
 * src/panfrost/vulkan/panvk_vX_cmd_push_constant.c 的 pack_push_uniforms（三个循环：
 * used_sysvals、used_push_consts、fau_consts 每两个 32 位合一个字）。那个函数是文件内
 * 的静态函数，还要命令缓冲的设备内存分配，离线设备没有，单测调不到。 */
static unsigned
packed_words(const struct panvk_shader_variant *v, const char *name)
{
   unsigned words = 0, w;
   const unsigned gfx_words = sizeof(struct panvk_graphics_sysvals) / 8;

   BITSET_FOREACH_SET(w, v->fau.used_sysvals, MAX_SYSVAL_FAUS) {
      CHECK(w < gfx_words,
            "%s: sysval word %u is outside the graphics sysvals (%u words)",
            name, w, gfx_words);
      words++;
   }
   BITSET_FOREACH_SET(w, v->fau.used_push_consts, MAX_PUSH_CONST_FAUS)
      words++;
   words += DIV_ROUND_UP(v->info.fau_consts_count, 2);
   return words;
}

static bool
uses_word(const struct panvk_shader_variant *v, unsigned offset_B)
{
   return BITSET_TEST(v->fau.used_sysvals, offset_B / 8);
}

static void
print_variant(const char *name, const char *seg,
              const struct panvk_shader_variant *v)
{
   char bits[3 * MAX_SYSVAL_FAUS + 1] = "";
   unsigned w, n = 0;

   BITSET_FOREACH_SET(w, v->fau.used_sysvals, MAX_SYSVAL_FAUS)
      n += snprintf(bits + n, sizeof(bits) - n, "%s%u", n ? "," : "", w);

   printf("info %s %s: stage %s, %u bytes, fau total %u (sysval %u, consts "
          "%u), push.count %u, sysval words {%s}, tls %u, wls %u, work regs "
          "%u\n",
          name, seg, mesa_shader_stage_name(v->info.stage), v->bin_size,
          v->fau.total_count, v->fau.sysval_count, v->info.fau_consts_count,
          v->info.push.count, bits, v->info.tls_size, v->info.wls_size,
          v->info.work_reg_count);
}

/* 用户推送常量的位图，按字号逗号分隔 */
static void
format_push_consts(const struct panvk_shader_variant *v, char *buf,
                   size_t size)
{
   unsigned w, n = 0;

   buf[0] = '\0';
   BITSET_FOREACH_SET(w, v->fau.used_push_consts, MAX_PUSH_CONST_FAUS)
      n += snprintf(buf + n, size - n, "%s%u", n ? "," : "", w);
}

/* 驱动按输出掩码建布局（会补进裁剪距离、视口号等槽），单测拿不到编译时的掩码，所以从
 * 布局取槽号；比较的是"槽大小与这一组槽、上限一致"。 */
static uint32_t
expected_slot_B(const struct panvk_mesh_layout *l)
{
   uint64_t vtx = 0, prim = 0;
   struct panvk_mesh_layout ref;

   for (unsigned i = 0; i < l->vtx_slot_count; i++)
      vtx |= BITFIELD64_BIT(l->vtx_slots[i]);
   for (unsigned i = 0; i < l->prim_slot_count; i++)
      prim |= BITFIELD64_BIT(l->prim_slots[i]);

   if (!panvk_mesh_layout_init(&ref, vtx | prim, prim, l->max_vertices,
                               l->max_primitives, l->prim_verts))
      return 0;
   return ref.slot_B;
}

/* mesh-ssbo 的集合布局：0 号绑定一个存储缓冲，只对网格阶段可见（vkgeom_mesh.h 的
 * mesh_ssbo_create）。 */
static struct vk_descriptor_set_layout *
create_ssbo_set_layout(void)
{
   const VkDescriptorSetLayoutBinding binding = {
      .binding = 0,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .descriptorCount = 1,
      .stageFlags = VK_SHADER_STAGE_MESH_BIT_EXT,
   };
   const VkDescriptorSetLayoutCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 1,
      .pBindings = &binding,
   };
   VkDescriptorSetLayout handle = VK_NULL_HANDLE;

   VkResult result = panvk_per_arch(CreateDescriptorSetLayout)(
      panvk_device_to_handle(&offline->dev), &ci, NULL, &handle);
   CHECK(result == VK_SUCCESS, "mesh-ssbo: CreateDescriptorSetLayout: "
                               "VkResult %d", result);
   return result == VK_SUCCESS ? vk_descriptor_set_layout_from_handle(handle)
                               : NULL;
}

/* 一项两段的编译与核对。timed 为真时另打印各步耗时；expect_slot 不为 0 时核对槽大小
 * 与开发板记录的值相同。 */
static void
test_mesh(const struct mesh_case *c,
          struct vk_descriptor_set_layout *ssbo_layout, bool timed,
          uint32_t expect_slot)
{
   static const VkPushConstantRange ssbo_push = {
      .stageFlags = VK_SHADER_STAGE_MESH_BIT_EXT,
      .offset = 0,
      .size = 16,
   };
   struct vk_descriptor_set_layout *const *set_layouts = NULL;
   struct mesh_steps steps = {0};
   uint32_t set_count = 0, push_count = 0;
   const VkPushConstantRange *push = NULL;

   if (c->pl == PL_SSBO) {
      if (ssbo_layout == NULL)
         return;
      set_layouts = &ssbo_layout;
      set_count = 1;
      push = &ssbo_push;
      push_count = 1;
   }

   /* 片元段先编，网格段收它的两项（与 compile_shaders 的倒序编译相同） */
   struct panvk_shader *fs =
      compile_stage(c->name, VK_SHADER_STAGE_FRAGMENT_BIT,
                    MESA_SHADER_FRAGMENT, c->fs, 0, set_count, set_layouts,
                    push_count, push, NULL, NULL, false, NULL);
   if (fs == NULL)
      return;

   const struct panvk_shader_variant *fv = panvk_shader_only_variant(fs);
   uint32_t noperspective = fv->info.varyings.noperspective;
   bool fs_reads_primitive_id = fv->info.fs.reads_primitive_id;

   print_variant(c->name, "fs", fv);
   fs->vk.ops->destroy(&offline->dev.vk, &fs->vk, &offline->dev.vk.alloc);

   struct panvk_shader *ms = compile_stage(
      c->name, VK_SHADER_STAGE_MESH_BIT_EXT, MESA_SHADER_MESH, &c->ms,
      VK_SHADER_STAGE_FRAGMENT_BIT, set_count, set_layouts, push_count, push,
      &noperspective, &fs_reads_primitive_id, false, timed ? &steps : NULL);
   if (ms == NULL)
      return;

   const struct panvk_shader_variant *main =
      panvk_shader_ms_variant(ms, PANVK_MS_VARIANT_MAIN);
   const struct panvk_shader_variant *rast =
      panvk_shader_ms_variant(ms, PANVK_MS_VARIANT_RAST);
   const struct panvk_mesh_layout *layout = &ms->mesh_layout;
   const struct pan_kmod_dev_props props = board_thread_props();
   const unsigned max_threads =
      pan_compute_max_thread_count(&props, main->info.work_reg_count);
   const unsigned invocations = main->cs.local_size.x *
                                main->cs.local_size.y * main->cs.local_size.z;
   const uint32_t want_slot_B = expected_slot_B(layout);
   char pc_bits[3 * MAX_PUSH_CONST_FAUS + 1];

   format_push_consts(main, pc_bits, sizeof(pc_bits));

   print_variant(c->name, "main", main);
   print_variant(c->name, "rast", rast);
   printf("info %s layout: slot %u (want %u), vertices %u, primitives %u, "
          "prim verts %u, vtx slots %u, prim slots %u, batch %u groups, "
          "local size %ux%ux%u, max threads %u, sets 0x%x, dyn bufs %u, "
          "push consts {%s}\n",
          c->name, layout->slot_B, want_slot_B, layout->max_vertices,
          layout->max_primitives, layout->prim_verts, layout->vtx_slot_count,
          layout->prim_slot_count,
          panvk_mesh_batch_groups(layout, 64u * 1024u * 1024u),
          main->cs.local_size.x, main->cs.local_size.y, main->cs.local_size.z,
          max_threads, main->desc_info.used_set_mask,
          main->desc_info.dyn_bufs.count, pc_bits);

   CHECK(main->is_mesh && rast->is_mesh, "%s: variants not marked as mesh",
         c->name);
   CHECK(main->info.stage == MESA_SHADER_COMPUTE &&
            rast->info.stage == MESA_SHADER_VERTEX,
         "%s: main stage %s, raster stage %s", c->name,
         mesa_shader_stage_name(main->info.stage),
         mesa_shader_stage_name(rast->info.stage));
   CHECK(main->bin_size > 0 && rast->bin_size > 0,
         "%s: empty binary (main %u, raster %u)", c->name, main->bin_size,
         rast->bin_size);
   CHECK(main->cs.local_size.x == c->local_x && main->cs.local_size.y == 1 &&
            main->cs.local_size.z == 1,
         "%s: main local size %ux%ux%u, want %ux1x1", c->name,
         main->cs.local_size.x, main->cs.local_size.y, main->cs.local_size.z,
         c->local_x);
   CHECK(invocations <= max_threads,
         "%s: %u invocations per group, the hardware runs at most %u with %u "
         "work registers",
         c->name, invocations, max_threads, main->info.work_reg_count);
   CHECK(layout->max_vertices == c->max_vertices &&
            layout->max_primitives == c->max_primitives &&
            layout->prim_verts == c->prim_verts,
         "%s: layout limits %u vertices, %u primitives, %u per primitive, "
         "want %u, %u, %u",
         c->name, layout->max_vertices, layout->max_primitives,
         layout->prim_verts, c->max_vertices, c->max_primitives,
         c->prim_verts);
   CHECK(layout->slot_B != 0 && layout->slot_B == want_slot_B,
         "%s: slot %u bytes, the layout function gives %u", c->name,
         layout->slot_B, want_slot_B);
   if (expect_slot != 0) {
      CHECK(layout->slot_B == expect_slot,
            "%s: slot %u bytes, the recorded layout gives %u", c->name,
            layout->slot_B, expect_slot);
   }
   CHECK(main->info.wls_size >= 8 && main->info.wls_size <= 32768,
         "%s: main shared memory %u bytes", c->name, main->info.wls_size);

   if (timed) {
      for (unsigned i = 0; i < MESH_STEP_COUNT; i++)
         printf("info %s %s %.3f ms nir_instrs=%u\n", c->name,
                mesh_step_names[i], steps.ns[i] / 1e6, steps.instrs[i]);
   }

   const unsigned main_words = packed_words(main, c->name);
   const unsigned rast_words = packed_words(rast, c->name);

   CHECK(main_words == main->fau.total_count,
         "%s: recording packs %u words for main, the block holds %u", c->name,
         main_words, main->fau.total_count);
   CHECK(rast_words == rast->fau.total_count,
         "%s: recording packs %u words for raster, the block holds %u",
         c->name, rast_words, rast->fau.total_count);
   CHECK(main->fau.total_count <= HW_FAU_WORDS &&
            rast->fau.total_count <= HW_FAU_WORDS,
         "%s: FAU total main %u, raster %u, the hardware has %u", c->name,
         main->fau.total_count, rast->fau.total_count, HW_FAU_WORDS);

   const unsigned heap_cell =
      offsetof(struct panvk_graphics_sysvals, mesh.heap_cell);

   /* 主段只从图形 sysval 取 heap 描述单元。本次绘制与当前批的参数（起始组号、应用
    * 的网格、绘制号）由命令流写进 heap 起点的网格控制块，主段按 panvk_mesh_plan.h
    * 的偏移读全局内存，不占 sysval 的字；控制块的偏移由
    * panvk_nir_lower_mesh_test 的用例核对。 */
   CHECK(uses_word(main, heap_cell), "%s: main does not read mesh.heap_cell",
         c->name);
   CHECK(main->fau.sysval_count == 1,
         "%s: main reads %u sysval words, want the heap cell only", c->name,
         main->fau.sysval_count);

   if (c->pl == PL_SSBO) {
      CHECK(main->desc_info.used_set_mask == 0x1,
            "%s: main uses sets 0x%x, want 0x1", c->name,
            main->desc_info.used_set_mask);
      CHECK(main->desc_info.dyn_bufs.count == 0,
            "%s: main has %u dynamic buffers, want 0", c->name,
            main->desc_info.dyn_bufs.count);
      CHECK(!BITSET_IS_EMPTY(main->fau.used_push_consts),
            "%s: main reads no push constants", c->name);
   }

   ms->vk.ops->destroy(&offline->dev.vk, &ms->vk, &offline->dev.vk.alloc);
}

/* 任务段：编成一个计算变体，payload 的字节数记在着色器上，命令录制按它算任务记录的
 * 步长。两份输入取自 mesh_shaders 下同名的 .task：task-basic 的 payload 是一个 uint
 * （4 字节），task-big 取规范允许的上限 16384 字节。
 *
 * sysval 只有一项：图形 sysval 的 heap 单元。基础工作组号与工作组大小由驱动代成常数
 * （派发的组号从 0 起，见 panvk_lower_compute_dispatch_sysvals），所以任务段不读计算
 * sysval 的字，推常量按图形 sysval 打包。 */
static void
test_task(const char *name, const struct spv *spv, uint32_t want_payload_B)
{
   struct panvk_shader *ts =
      compile_stage(name, VK_SHADER_STAGE_TASK_BIT_EXT, MESA_SHADER_TASK, spv, 0,
                    0, NULL, 0, NULL, NULL, NULL, false, NULL);
   if (ts == NULL)
      return;

   const struct panvk_shader_variant *main_v =
      &ts->variants[PANVK_TS_VARIANT_MAIN];
   const unsigned heap_cell =
      offsetof(struct panvk_graphics_sysvals, mesh.heap_cell);
   const unsigned packed = packed_words(main_v, name);

   print_variant(name, "main", main_v);

   CHECK(ts->task_payload_B == want_payload_B, "%s: payload %u bytes, want %u",
         name, ts->task_payload_B, want_payload_B);
   CHECK(main_v->is_task, "%s: the variant is not marked as a task", name);
   CHECK(main_v->info.stage == MESA_SHADER_COMPUTE,
         "%s: main stage %s, want compute", name,
         mesa_shader_stage_name(main_v->info.stage));
   CHECK(main_v->bin_size > 0, "%s: empty binary", name);
   CHECK(main_v->fau.sysval_count == 1 && uses_word(main_v, heap_cell),
         "%s: the task shader reads %u sysval words, want the heap cell only",
         name, main_v->fau.sysval_count);

   /* 一个 sysval 字，落在图形 sysval 的 heap 单元上（第 45 个字，即偏移 360 的
    * 八分之一）：推常量按图形 sysval 打包。计算 sysval 的字（基础工作组号与工作组
    * 大小）由驱动代成常数，一处也不读，所以不落在计算 sysval 的几个字上。 */
   unsigned sysval_words = 0, w;

   BITSET_FOREACH_SET(w, main_v->fau.used_sysvals, MAX_SYSVAL_FAUS) {
      sysval_words++;
      CHECK(w == heap_cell / 8,
            "%s: sysval word %u is not the graphics heap cell (word %u)", name,
            w, (unsigned)(heap_cell / 8));
   }
   CHECK(sysval_words == 1, "%s: reads %u sysval words, want 1", name,
         sysval_words);
   CHECK(packed == main_v->fau.total_count,
         "%s: recording packs %u words, the block holds %u", name, packed,
         main_v->fau.total_count);
   CHECK(main_v->fau.total_count <= HW_FAU_WORDS,
         "%s: FAU total %u, the hardware has %u", name,
         main_v->fau.total_count, HW_FAU_WORDS);

   ts->vk.ops->destroy(&offline->dev.vk, &ts->vk, &offline->dev.vk.alloc);
}

/* vkgeom -mesh2 的一项：任务段（没有时为 NULL）与网格段各走一遍驱动的完整编译链，
 * 用开发板同一份 SPIR-V（mesh_shaders/vkgeom_mesh2_*.spv 与 mesa/tests/vkgeom/ 下
 * 的同名 .spv 逐字节相同）。有任务段的项，网格段按"接任务段"的形状编，与运行时
 * 相同：这一支在主段降低里读任务记录与 payload，-mesh 的 16 项走不到。
 *
 * local_x 是网格段声明的 local_size_x；payload_B 是 taskPayloadSharedEXT 变量按
 * panvk_mesh_payload_type_info 排出的字节数（uint 为 4，vec3 为 12，uint[4096] 为
 * 16384，没有声明时为 0），取自同名 .task 源码；push 为真时布局带网格阶段的 4 字节
 * 推送常量（vkgeom_mesh2.h 条件渲染一项的布局）。 */
struct mesh2_case {
   const char *name;
   const struct spv *ts;
   struct spv ms;
   uint32_t local_x;
   uint32_t payload_B;
   bool push;
};

static void
test_mesh2(const struct mesh2_case *c)
{
   static const VkPushConstantRange cond_push = {
      .stageFlags = VK_SHADER_STAGE_MESH_BIT_EXT,
      .offset = 0,
      .size = 4,
   };
   const VkPushConstantRange *push = c->push ? &cond_push : NULL;
   const uint32_t push_count = c->push ? 1 : 0;
   const unsigned heap_cell =
      offsetof(struct panvk_graphics_sysvals, mesh.heap_cell);

   struct panvk_shader *fs =
      compile_stage(c->name, VK_SHADER_STAGE_FRAGMENT_BIT,
                    MESA_SHADER_FRAGMENT, &fs_col, 0, 0, NULL, push_count, push,
                    NULL, NULL, false, NULL);
   if (fs == NULL)
      return;

   const struct panvk_shader_variant *fv = panvk_shader_only_variant(fs);
   uint32_t noperspective = fv->info.varyings.noperspective;
   bool fs_reads_primitive_id = fv->info.fs.reads_primitive_id;

   fs->vk.ops->destroy(&offline->dev.vk, &fs->vk, &offline->dev.vk.alloc);

   /* 网格段先于任务段编，与 compile_shaders 的倒序编译相同。 */
   struct panvk_shader *ms = compile_stage(
      c->name, VK_SHADER_STAGE_MESH_BIT_EXT, MESA_SHADER_MESH, &c->ms,
      VK_SHADER_STAGE_FRAGMENT_BIT, 0, NULL, push_count, push, &noperspective,
      &fs_reads_primitive_id, c->ts != NULL, NULL);
   if (ms == NULL)
      return;

   const struct panvk_shader_variant *main =
      panvk_shader_ms_variant(ms, PANVK_MS_VARIANT_MAIN);
   const struct panvk_shader_variant *rast =
      panvk_shader_ms_variant(ms, PANVK_MS_VARIANT_RAST);

   print_variant(c->name, "main", main);
   print_variant(c->name, "rast", rast);

   CHECK(ms->mesh_has_task == (c->ts != NULL),
         "%s: the mesh shader is compiled with has_task %d, want %d", c->name,
         ms->mesh_has_task, c->ts != NULL);
   CHECK(main->is_mesh && rast->is_mesh, "%s: variants not marked as mesh",
         c->name);
   CHECK(main->info.stage == MESA_SHADER_COMPUTE &&
            rast->info.stage == MESA_SHADER_VERTEX,
         "%s: main stage %s, raster stage %s", c->name,
         mesa_shader_stage_name(main->info.stage),
         mesa_shader_stage_name(rast->info.stage));
   CHECK(main->bin_size > 0 && rast->bin_size > 0,
         "%s: empty binary (main %u, raster %u)", c->name, main->bin_size,
         rast->bin_size);
   CHECK(main->cs.local_size.x == c->local_x && main->cs.local_size.y == 1 &&
            main->cs.local_size.z == 1,
         "%s: main local size %ux%ux%u, want %ux1x1", c->name,
         main->cs.local_size.x, main->cs.local_size.y, main->cs.local_size.z,
         c->local_x);
   CHECK(ms->mesh_layout.max_vertices == 4 &&
            ms->mesh_layout.max_primitives == 2 &&
            ms->mesh_layout.prim_verts == 3,
         "%s: layout limits %u vertices, %u primitives, %u per primitive, "
         "want 4, 2, 3",
         c->name, ms->mesh_layout.max_vertices, ms->mesh_layout.max_primitives,
         ms->mesh_layout.prim_verts);
   CHECK(main->fau.sysval_count == 1 && uses_word(main, heap_cell),
         "%s: main reads %u sysval words, want the heap cell only", c->name,
         main->fau.sysval_count);
   CHECK(packed_words(main, c->name) == main->fau.total_count &&
            packed_words(rast, c->name) == rast->fau.total_count,
         "%s: recording packs a different word count than the FAU block holds "
         "(main %u, raster %u)",
         c->name, main->fau.total_count, rast->fau.total_count);
   if (c->push) {
      CHECK(!BITSET_IS_EMPTY(main->fau.used_push_consts),
            "%s: main reads no push constants", c->name);
   }

   ms->vk.ops->destroy(&offline->dev.vk, &ms->vk, &offline->dev.vk.alloc);

   if (c->ts == NULL)
      return;

   struct panvk_shader *ts =
      compile_stage(c->name, VK_SHADER_STAGE_TASK_BIT_EXT, MESA_SHADER_TASK,
                    c->ts, VK_SHADER_STAGE_MESH_BIT_EXT, 0, NULL, push_count,
                    push, NULL, NULL, false, NULL);
   if (ts == NULL)
      return;

   const struct panvk_shader_variant *task_v =
      &ts->variants[PANVK_TS_VARIANT_MAIN];

   print_variant(c->name, "task", task_v);

   CHECK(ts->task_payload_B == c->payload_B, "%s: payload %u bytes, want %u",
         c->name, ts->task_payload_B, c->payload_B);
   CHECK(task_v->is_task && task_v->info.stage == MESA_SHADER_COMPUTE &&
            task_v->bin_size > 0,
         "%s: the task variant is_task %d, stage %s, binary %u bytes", c->name,
         task_v->is_task, mesa_shader_stage_name(task_v->info.stage),
         task_v->bin_size);
   CHECK(task_v->fau.sysval_count == 1 && uses_word(task_v, heap_cell),
         "%s: the task shader reads %u sysval words, want the heap cell only",
         c->name, task_v->fau.sysval_count);

   ts->vk.ops->destroy(&offline->dev.vk, &ts->vk, &offline->dev.vk.alloc);
}

/* 本文件只用一个稳定的摘要比对编出的二进制：mesa 树里只有 SHA-1（util/mesa-sha1.h），
 * 这里带一份最小的 SHA-256（FIPS 180-4）。实现由两处自校：标准里的 "abc" 向量，
 * 与 spv2h.py 写进头文件的 SPIR-V 文件摘要（那一份是外部的 python hashlib 算出的）。
 */
struct test_sha256 {
   uint32_t h[8];
   uint64_t bytes;
   uint8_t block[64];
   unsigned fill;
};

static const uint32_t test_sha256_k[64] = {
   0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
   0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
   0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
   0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
   0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
   0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
   0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
   0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
   0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
   0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
   0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static uint32_t
test_rotr32(uint32_t x, unsigned n)
{
   return (x >> n) | (x << (32 - n));
}

static void
test_sha256_block(struct test_sha256 *s, const uint8_t *p)
{
   uint32_t w[64], a, b, c, d, e, f, g, h;

   for (unsigned i = 0; i < 16; i++) {
      w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
             (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
   }

   for (unsigned i = 16; i < 64; i++) {
      const uint32_t s0 = test_rotr32(w[i - 15], 7) ^
                          test_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = test_rotr32(w[i - 2], 17) ^
                          test_rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);

      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
   }

   a = s->h[0];
   b = s->h[1];
   c = s->h[2];
   d = s->h[3];
   e = s->h[4];
   f = s->h[5];
   g = s->h[6];
   h = s->h[7];

   for (unsigned i = 0; i < 64; i++) {
      const uint32_t s1 =
         test_rotr32(e, 6) ^ test_rotr32(e, 11) ^ test_rotr32(e, 25);
      const uint32_t ch = (e & f) ^ (~e & g);
      const uint32_t t1 = h + s1 + ch + test_sha256_k[i] + w[i];
      const uint32_t s0 =
         test_rotr32(a, 2) ^ test_rotr32(a, 13) ^ test_rotr32(a, 22);
      const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t t2 = s0 + maj;

      h = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b;
      b = a;
      a = t1 + t2;
   }

   s->h[0] += a;
   s->h[1] += b;
   s->h[2] += c;
   s->h[3] += d;
   s->h[4] += e;
   s->h[5] += f;
   s->h[6] += g;
   s->h[7] += h;
}

static void
test_sha256_init(struct test_sha256 *s)
{
   static const uint32_t h0[8] = {
      0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
      0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
   };

   memcpy(s->h, h0, sizeof(h0));
   s->bytes = 0;
   s->fill = 0;
}

static void
test_sha256_update(struct test_sha256 *s, const void *data, size_t size)
{
   const uint8_t *p = data;

   s->bytes += size;

   while (size > 0) {
      const unsigned room = 64 - s->fill;
      const unsigned n = size < room ? (unsigned)size : room;

      memcpy(s->block + s->fill, p, n);
      s->fill += n;
      p += n;
      size -= n;

      if (s->fill == 64) {
         test_sha256_block(s, s->block);
         s->fill = 0;
      }
   }
}

static void
test_sha256_final(struct test_sha256 *s, uint8_t out[32])
{
   const uint64_t bits = s->bytes * 8;
   uint8_t pad[64] = {0x80};
   const unsigned pad_n = s->fill < 56 ? 56 - s->fill : 120 - s->fill;

   test_sha256_update(s, pad, pad_n);

   for (unsigned i = 0; i < 8; i++)
      pad[i] = (uint8_t)(bits >> (56 - 8 * i));

   test_sha256_update(s, pad, 8);

   for (unsigned i = 0; i < 8; i++) {
      out[4 * i + 0] = (uint8_t)(s->h[i] >> 24);
      out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
      out[4 * i + 2] = (uint8_t)(s->h[i] >> 8);
      out[4 * i + 3] = (uint8_t)s->h[i];
   }
}

static void
test_sha256_hex(const uint8_t digest[32], char out[65])
{
   static const char hex[] = "0123456789abcdef";

   for (unsigned i = 0; i < 32; i++) {
      out[2 * i] = hex[digest[i] >> 4];
      out[2 * i + 1] = hex[digest[i] & 0xf];
   }
   out[64] = '\0';
}

/* 摘要与 want 相同即通过。data 是待散列的原始字节，want 由外部工具算出。 */
static void
check_sha256(const char *what, const void *data, size_t size, const char *want)
{
   struct test_sha256 s;
   uint8_t digest[32];
   char hex[65];

   test_sha256_init(&s);
   test_sha256_update(&s, data, size);
   test_sha256_final(&s, digest);
   test_sha256_hex(digest, hex);
   CHECK(strcmp(hex, want) == 0, "%s: sha256 is %s, want %s", what, hex, want);
}

/* FIPS 180-4 的 "abc" 向量：实现本身的自校 */
static void
test_sha256_self_check(void)
{
   check_sha256(
      "\"abc\"", "abc", 3,
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

   /* 两份新的 SPIR-V 与头文件里 spv2h.py 记下的摘要 */
   check_sha256("plain_vs.spv", plain_vs_spv, sizeof(plain_vs_spv),
                PLAIN_VS_SPV_SHA256);
   check_sha256("plain_fs.spv", plain_fs_spv, sizeof(plain_fs_spv),
                PLAIN_FS_SPV_SHA256);
}

/* 一份着色器的序列化二进制与它的 SHA-256。字节含阶段号、编译环境与各变体的代码，
 * 同一台机器、同一份 SPIR-V 上稳定。 */
static void
print_binary_digest(const char *name, const char *seg,
                    struct panvk_shader *shader)
{
   struct blob blob;
   struct test_sha256 s;
   uint8_t digest[32];
   char hex[65];

   blob_init(&blob);
   const bool ok =
      shader->vk.ops->serialize(&offline->dev.vk, &shader->vk, &blob);

   CHECK(ok && !blob.out_of_memory && blob.size > 0,
         "%s %s: serializing the binary failed", name, seg);

   if (ok && !blob.out_of_memory && blob.size > 0) {
      test_sha256_init(&s);
      test_sha256_update(&s, blob.data, blob.size);
      test_sha256_final(&s, digest);
      test_sha256_hex(digest, hex);
      printf("info %s %s binary: %zu bytes, sha256 %s\n", name, seg, blob.size,
             hex);
   }

   blob_finish(&blob);
}

/* 不用网格与任务着色器的顶点与片元程序：按普通图形管线的次序编（先片元段，顶点段
 * 收它的 varying 信息），各打印一个二进制的 SHA-256。网格与任务阶段的改动不应改变
 * 这两个值。
 */
static void
test_plain(void)
{
   struct panvk_shader *fs = compile_stage(
      "plain", VK_SHADER_STAGE_FRAGMENT_BIT, MESA_SHADER_FRAGMENT, &plain_fs, 0, 0,
      NULL, 0, NULL, NULL, NULL, false, NULL);
   if (fs == NULL)
      return;

   const struct panvk_shader_variant *fv = panvk_shader_only_variant(fs);
   uint32_t noperspective = fv->info.varyings.noperspective;
   bool fs_reads_primitive_id = fv->info.fs.reads_primitive_id;

   print_variant("plain", "fs", fv);
   print_binary_digest("plain", "fs", fs);
   fs->vk.ops->destroy(&offline->dev.vk, &fs->vk, &offline->dev.vk.alloc);

   struct panvk_shader *vs = compile_stage(
      "plain", VK_SHADER_STAGE_VERTEX_BIT, MESA_SHADER_VERTEX, &plain_vs,
      VK_SHADER_STAGE_FRAGMENT_BIT, 0, NULL, 0, NULL, &noperspective,
      &fs_reads_primitive_id, false, NULL);
   if (vs == NULL)
      return;

   print_variant("plain", "vs",
                 panvk_shader_vs_variant(vs, PANVK_VS_VARIANT_HW));
   print_binary_digest("plain", "vs", vs);
   vs->vk.ops->destroy(&offline->dev.vk, &vs->vk, &offline->dev.vk.alloc);
}

int
main(void)
{
   char err[256] = "";

   glsl_type_singleton_init_or_ref();

   offline = malloc(sizeof(*offline));
   if (offline == NULL ||
       !panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      fprintf(stderr, "offline_init failed: %s\n", err);
      free(offline);
      glsl_type_singleton_decref();
      return 1;
   }

   /* 应用（vkgeom）打开的网格特性 */
   offline->dev.vk.enabled_features.meshShader = true;

   printf("info graphics sysvals: %u bytes, mesh.heap_cell at %u\n",
          (unsigned)sizeof(struct panvk_graphics_sysvals),
          (unsigned)offsetof(struct panvk_graphics_sysvals, mesh.heap_cell));

   /* 次序与 vkgeom -mesh 的 16 项相同；mesh-grid 的 SPIR-V 与已有的
    * mesh_shaders/mesh_grid.spv 逐字节相同，沿用那一份。 */
   static const struct mesh_case cases[] = {
      {"mesh-tri", SPV(vkgeom_mesh_tri), &fs_col, PL_EMPTY, 4, 4, 2, 3},
      {"mesh-grid", SPV(mesh_grid), &fs_col, PL_EMPTY, 4, 4, 2, 3},
      {"mesh-perprim", SPV(vkgeom_mesh_perprim), &fs_ppcol, PL_EMPTY, 4, 4,
       2, 3},
      {"mesh-cull", SPV(vkgeom_mesh_cull), &fs_col, PL_EMPTY, 16, 16, 8, 3},
      {"mesh-count", SPV(vkgeom_mesh_count), &fs_col, PL_EMPTY, 12, 12, 16,
       3},
      {"mesh-zero", SPV(vkgeom_mesh_zero), &fs_col, PL_EMPTY, 4, 4, 2, 3},
      {"mesh-lines", SPV(vkgeom_mesh_lines), &fs_col, PL_EMPTY, 8, 8, 4, 2},
      {"mesh-points", SPV(vkgeom_mesh_points), &fs_col, PL_EMPTY, 8, 8, 8, 1},
      {"mesh-layer", SPV(vkgeom_mesh_layer), &fs_col, PL_EMPTY, 16, 16, 8, 3},
      {"mesh-viewport", SPV(vkgeom_mesh_viewport), &fs_col, PL_EMPTY, 16, 16,
       8, 3},
      {"mesh-primid", SPV(vkgeom_mesh_primid), &fs_primid, PL_EMPTY, 32, 32,
       16, 3},
      {"mesh-clip", SPV(vkgeom_mesh_clip), &fs_col, PL_EMPTY, 4, 4, 2, 3},
      {"mesh-wg128", SPV(vkgeom_mesh_wg128), &fs_col, PL_EMPTY, 128, 128, 64,
       3},
      {"mesh-ssbo", SPV(vkgeom_mesh_ssbo), &fs_col, PL_SSBO, 16, 16, 8, 3},
      {"mesh-batch", SPV(vkgeom_mesh_batch), &fs_col, PL_EMPTY, 4, 256, 256,
       3},
      {"mesh-order", SPV(vkgeom_mesh_order), &fs_col, PL_EMPTY, 8, 8, 4, 3},
   };

   struct vk_descriptor_set_layout *ssbo_layout = create_ssbo_set_layout();

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      /* 用例 A（mesh-tri）与用例 B（mesh-batch）另打印各步耗时作对照。两项的槽大小
       * 取自第一阶段的 mesh_expect.txt 第 2 节（A 192、B 36928）。 */
      bool timed = false;
      uint32_t expect_slot = 0;

      if (strcmp(cases[i].name, "mesh-tri") == 0) {
         timed = true;
         expect_slot = 192;
      } else if (strcmp(cases[i].name, "mesh-batch") == 0) {
         timed = true;
         expect_slot = 36928;
      }

      test_mesh(&cases[i], ssbo_layout, timed, expect_slot);
      fflush(stdout);
   }

   /* 任务段：payload 4 字节与规范上限 16384 字节各编一次 */
   test_task("task-basic", &ts_basic, 4);
   test_task("task-big", &ts_big, 16384);

   /* vkgeom -mesh2 用到的十一组着色器。many 与 order 两项的任务段是同一份
    * SPIR-V。 */
   static const struct spv m2_one_ts = SPV(vkgeom_mesh2_one_task);
   static const struct spv m2_grid_ts = SPV(vkgeom_mesh2_grid_task);
   static const struct spv m2_zero_ts = SPV(vkgeom_mesh2_zero_task);
   static const struct spv m2_3d_ts = SPV(vkgeom_mesh2_3d_task);
   static const struct spv m2_payload_ts = SPV(vkgeom_mesh2_payload_task);
   static const struct spv m2_atomic_ts = SPV(vkgeom_mesh2_atomic_task);
   static const struct spv m2_order_ts = SPV(vkgeom_mesh2_order_task);
   static const struct spv m2_many_ts = SPV(vkgeom_mesh2_many_task);
   static const struct spv m2_view_ts = SPV(vkgeom_mesh2_view_task);
   static const struct mesh2_case cases2[] = {
      {"mesh2-one", &m2_one_ts, SPV(vkgeom_mesh2_one_mesh), 4, 12, false},
      {"mesh2-grid", &m2_grid_ts, SPV(vkgeom_mesh2_grid_mesh), 4, 4, false},
      {"mesh2-zero", &m2_zero_ts, SPV(vkgeom_mesh2_zero_mesh), 4, 4, false},
      {"mesh2-3d", &m2_3d_ts, SPV(vkgeom_mesh2_3d_mesh), 4, 0, false},
      {"mesh2-payload", &m2_payload_ts, SPV(vkgeom_mesh2_payload_mesh), 128,
       16384, false},
      {"mesh2-atomic", &m2_atomic_ts, SPV(vkgeom_mesh2_atomic_mesh), 32, 4,
       false},
      {"mesh2-order", &m2_order_ts, SPV(vkgeom_mesh2_order_mesh), 4, 4, false},
      {"mesh2-many", &m2_many_ts, SPV(vkgeom_mesh2_many_mesh), 4, 4, false},
      {"mesh2-drawid", NULL, SPV(vkgeom_mesh2_drawid_mesh), 4, 0, false},
      {"mesh2-view", &m2_view_ts, SPV(vkgeom_mesh2_view_mesh), 4, 0, false},
      {"mesh2-cond", NULL, SPV(vkgeom_mesh2_cond_mesh), 4, 0, true},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases2); i++) {
      test_mesh2(&cases2[i]);
      fflush(stdout);
   }

   /* vkgeom -mesh2 的多视图一项在视图掩码 0x3 的渲染里编：光栅段按视图各写一份输出
    * （store_per_view_output），后端按渲染的视图掩码定位置 FIFO 的格式。 */
   {
      static const struct vk_render_pass_state mv_rp = {
         .view_mask = 0x3,
      };
      static const struct vk_graphics_pipeline_state mv_state = {
         .rp = &mv_rp,
      };
      const struct mesh2_case mv_case = {
         "mesh2-view multiview 0x3", &m2_view_ts, SPV(vkgeom_mesh2_view_mesh), 4,
         0, false,
      };

      compile_state = &mv_state;
      test_mesh2(&mv_case);
      compile_state = NULL;
      fflush(stdout);
   }

   /* 开发板 vkgeom 建设备时打开的光栅特性（vkgeom.c：设备报出就打开）：多视口、
    * 裁剪与剔除距离、非实心填充。打开多视口之后，没写视口号的网格着色器由驱动补写
    * 一条每图元的视口号（panvk_nir_init_mesh_viewport_index），输出槽因此每个图元多
    * 16 字节：mesh-batch 声明 256 个图元，槽从 36928 字节变成 41024 字节，一批放得下
    * 的组数从 1816 变成 1635。开发板的批记录按后一组取值，4096 组分成
    * (0,1635)、(1635,1635)、(3270,826)。-mesh2 的十一组在同一组特性下再编一遍。 */
   offline->dev.vk.enabled_features.multiViewport = true;
   offline->dev.vk.enabled_features.shaderClipDistance = true;
   offline->dev.vk.enabled_features.shaderCullDistance = true;
   offline->dev.vk.enabled_features.fillModeNonSolid = true;

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      if (strcmp(cases[i].name, "mesh-batch") == 0)
         test_mesh(&cases[i], ssbo_layout, false, 41024);
   }

   static const struct {
      uint32_t slot_B;
      uint32_t batch;
      uint32_t batches;
      uint32_t last;
   } batch_expect[] = {
      {36928, 1816, 3, 464},
      {41024, 1635, 3, 826},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(batch_expect); i++) {
      const struct panvk_mesh_heap_plan plan =
         panvk_mesh_heap_plan(batch_expect[i].slot_B, 0);
      uint32_t n = 0, last = 0;

      /* mesh-batch 一次绘制 4096 个网格工作组。 */
      panvk_mesh_batch_plan(4096, plan.mesh_batch, &n, &last);
      CHECK(plan.mesh_batch == batch_expect[i].batch &&
               n == batch_expect[i].batches && last == batch_expect[i].last,
            "mesh-batch slot %u: %u groups per batch, %u batches, last %u; "
            "want %u, %u, %u",
            batch_expect[i].slot_B, plan.mesh_batch, n, last,
            batch_expect[i].batch, batch_expect[i].batches,
            batch_expect[i].last);
   }

   for (unsigned i = 0; i < ARRAY_SIZE(cases2); i++) {
      test_mesh2(&cases2[i]);
      fflush(stdout);
   }

   offline->dev.vk.enabled_features.multiViewport = false;
   offline->dev.vk.enabled_features.shaderClipDistance = false;
   offline->dev.vk.enabled_features.shaderCullDistance = false;
   offline->dev.vk.enabled_features.fillModeNonSolid = false;

   /* 普通程序：摘要实现的自校与两份二进制的 SHA-256 */
   test_sha256_self_check();
   test_plain();

   if (ssbo_layout != NULL)
      vk_descriptor_set_layout_unref(&offline->dev.vk, ssbo_layout);

   free(offline);
   glsl_type_singleton_decref();

   printf("panvk_mesh_compile: %s\n",
          failures == 0 ? "all checks passed" : "FAILED");
   return failures == 0 ? 0 : 1;
}
