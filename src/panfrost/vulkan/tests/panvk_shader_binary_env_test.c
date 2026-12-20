/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 着色器二进制带编译环境的单测。
 *
 * vkGetShaderBinaryDataEXT 取出的二进制由运行时按 shaderBinaryUUID 判格式；同一
 * 格式下，编译环境（已启用特性、最大着色核号、两个调试开关与子组阶段位，见
 * panvk_shader_compile_env.h）不同的设备编出的二进制不同。驱动序列化时把编译环境
 * 写在阶段号之后，读回时与当前设备逐项比对，不同即返回
 * VK_INCOMPATIBLE_SHADER_BINARY_EXT。本测经离线设备（开发板的 GPU 参数）调驱动的
 * 编译、序列化与反序列化，核对：
 *   1. 编译环境的写与读往返相同，占 PANVK_SHADER_COMPILE_ENV_SIZE 个字节；
 *      逐字节改动时 panvk_shader_compile_env_first_diff 报出那个字节。
 *   2. 一个空的计算着色器在两组真实的特性组合下编译（全部关闭：vkcube 建设备时
 *      不传特性；物理设备支持的全部特性：一致性测试的缺省设备），序列化的数据
 *      第 0 字节是阶段号，随后是编译时的编译环境。
 *   3. 把二进制里编译环境的每个字节分别改掉（相当于在另一种特性、核心配置、
 *      调试开关或阶段位下编出），读回返回 VK_INCOMPATIBLE_SHADER_BINARY_EXT，不出
 *      着色器，读位置停在编译环境之后（没有往下读）。
 *   4. 设备一侧改变：逻辑设备多开或少开一项特性、shader_present 换成最大核号
 *      不同的配置、PANVK_DEBUG 多 polygon_mode_positions、物理设备的
 *      subgroupSupportedStages 换成另一种取值，原样的二进制同样被拒。
 *   5. 编译环境相同的二进制通过比对、往下读：截断在编译环境之后 4 个字节的数据
 *      读过界（离线设备不能上传着色器，所以不读完整的二进制）。
 *   6. pipelineCacheUUID 与 shaderBinaryUUID 的散列输入
 *      （panvk_shader_compile_env_uuid_hash）：最大核号、RK_GS_XFB_TRACE、
 *      PANVK_DEBUG=polygon_mode_positions、subgroupSupportedStages 与三个光线追踪
 *      调优字节任一项不同，摘要不同；最大核号相同而 shader_present 的低位不同，
 *      摘要相同。
 *   7. 只差子组阶段位的两份编译环境：序列化的字节只在阶段位一个字节上不同，
 *      panvk_shader_compile_env_first_diff 报出这个字节与两边的取值，UUID 的散列
 *      不同。只差已启用特性的两份编译环境，UUID 的散列相同。驱动算 UUID 用的
 *      阶段位与属性表报出的相同。
 *   8. 只改一个光线追踪调优旋钮（光追管线的栈、光线查询的栈、排布/box16 的两位）
 *      的两份编译环境：序列化的字节只在那一个字节上不同，first_diff 报出它，UUID
 *      的散列不同。
 * 阶段位按属性表的条件取三种值：0x3f 是几何链可用时（v10 且 RK_VK_GS 不为 0）的
 * 片元、计算与顶点、外壳、域、几何；0x30 是几何链不可用时（RK_VK_GS=0，或 v12、
 * v13）的片元与计算；0xbf 是几何链可用且 RK_VK_MESH=1 时再加网格。
 */
// 文档：UMC-CC-COMP

#include "genxml/gen_macros.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "panvk_nir_lower_gs.h"
#include "panvk_offline.h"
#include "panvk_physical_device.h"
#include "panvk_rt_tuning.h"
#include "panvk_shader.h"
#include "panvk_shader_compile_env.h"
#include "util/blob.h"
#include "util/mesa-sha1.h"

static struct panvk_offline *offline;
static int failures;

/* 属性表可能报出的三种子组阶段位，见文件头 */
#define STAGES_GS_ON   0x3fu
#define STAGES_GS_OFF  0x30u
#define STAGES_GS_MESH 0xbfu

/* 编译环境里阶段位一个字节的序号 */
#define STAGES_BYTE (PANVK_COMPILE_FEATURE_COUNT + 3)

/* 三个光线追踪调优字节的序号 */
#define RT_STACK_PIPELINE_BYTE (PANVK_COMPILE_FEATURE_COUNT + 4)
#define RT_STACK_RAY_QUERY_BYTE (PANVK_COMPILE_FEATURE_COUNT + 5)
#define RT_SWIZZLE_BOX16_BYTE (PANVK_COMPILE_FEATURE_COUNT + 6)

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/*
 * 空的计算着色器（GLSL：layout(local_size_x = 1) in; void main() {}），手写的
 * SPIR-V 1.0：OpCapability Shader、OpMemoryModel Logical GLSL450、
 * OpEntryPoint GLCompute %3 "main"、OpExecutionMode %3 LocalSize 1 1 1、
 * %1 = OpTypeVoid、%2 = OpTypeFunction %1、%3 = OpFunction %1 None %2、
 * %4 = OpLabel、OpReturn、OpFunctionEnd。
 */
static const uint32_t empty_cs_spv[] = {
   0x07230203, 0x00010000, 0x00000000, 0x00000005, 0x00000000,
   0x00020011, 0x00000001,
   0x0003000e, 0x00000000, 0x00000001,
   0x0005000f, 0x00000005, 0x00000003, 0x6e69616d, 0x00000000,
   0x00060010, 0x00000003, 0x00000011, 0x00000001, 0x00000001, 0x00000001,
   0x00020013, 0x00000001,
   0x00030021, 0x00000002, 0x00000001,
   0x00050036, 0x00000001, 0x00000003, 0x00000000, 0x00000002,
   0x000200f8, 0x00000004,
   0x000100fd,
   0x00010038,
};

/* 当前设备的编译环境，取法与驱动相同 */
static void
device_env(struct panvk_shader_compile_env *env)
{
   const struct panvk_rt_tuning *tuning = panvk_rt_tuning_get();

   panvk_shader_compile_env_init_rt(
      env, &offline->dev.vk.enabled_features,
      offline->kmod_dev.props.shader_present, panvk_gs_xfb_trace_enabled(),
      PANVK_DEBUG(POLYGON_MODE_POSITIONS),
      offline->pdev.vk.properties.subgroupSupportedStages,
      tuning->stack_pipeline, tuning->stack_ray_query,
      panvk_rt_tuning_swizzle_box16_byte(tuning));
}

/* 编译环境里三个调优字节全取缺省值（private,auto、排布 0、box16 0） */
#define RT_TUNING_DEFAULT 0, 0, 0

/* 第 1 项 */
static void
test_env_round_trip(void)
{
   struct panvk_shader_compile_env env, back;
   struct blob blob;
   struct blob_reader reader;
   uint8_t a, b;

   panvk_shader_compile_env_init_rt(&env, &offline->pdev.vk.supported_features,
                                 0x50005ull, true, false, STAGES_GS_ON,
                                 24, 40, 2);
   blob_init(&blob);
   panvk_shader_compile_env_write(&blob, &env);
   CHECK(!blob.out_of_memory && blob.size == PANVK_SHADER_COMPILE_ENV_SIZE,
         "the compile environment takes %zu bytes, want %u", blob.size,
         (unsigned)PANVK_SHADER_COMPILE_ENV_SIZE);

   blob_reader_init(&reader, blob.data, blob.size);
   panvk_shader_compile_env_read(&reader, &back);
   CHECK(!reader.overrun && reader.current == reader.end,
         "reading the compile environment back did not consume it exactly");
   CHECK(panvk_shader_compile_env_first_diff(&env, &back, &a, &b) < 0,
         "the compile environment changed across write and read");

   for (unsigned i = 0; i < PANVK_SHADER_COMPILE_ENV_SIZE; i++) {
      uint8_t bytes[PANVK_SHADER_COMPILE_ENV_SIZE];
      struct panvk_shader_compile_env other;

      panvk_shader_compile_env_to_bytes(&env, bytes);
      bytes[i] ^= 1;
      panvk_shader_compile_env_from_bytes(&other, bytes);
      CHECK(panvk_shader_compile_env_first_diff(&env, &other, &a, &b) ==
               (int)i,
            "a change in byte %u (%s) was not reported as the first "
            "difference",
            i, panvk_shader_compile_env_byte_name(i));
   }

   blob_reader_init(&reader, blob.data, PANVK_SHADER_COMPILE_ENV_SIZE - 1);
   panvk_shader_compile_env_read(&reader, &back);
   CHECK(reader.overrun, "a truncated compile environment did not overrun");

   blob_finish(&blob);
}

/* 在当前设备上把空计算着色器编出来并序列化。失败时返回 false。 */
static bool
compile_and_serialize(struct blob *out)
{
   const VkShaderModuleCreateInfo module_info = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = sizeof(empty_cs_spv),
      .pCode = empty_cs_spv,
   };
   const VkPipelineShaderStageCreateInfo stage_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .pNext = &module_info,
      .stage = VK_SHADER_STAGE_COMPUTE_BIT,
      .pName = "main",
   };
   struct vk_pipeline_robustness_state rs;
   struct panvk_shader *shader = NULL;
   nir_shader *nir = NULL;

   VkResult result = panvk_per_arch(offline_stage_to_nir)(
      offline, &stage_info, NULL, &rs, NULL, NULL, &nir);
   CHECK(result == VK_SUCCESS && nir != NULL, "spirv to nir: VkResult %d",
         result);
   if (result != VK_SUCCESS)
      return false;

   struct vk_shader_compile_info info = {
      .stage = MESA_SHADER_COMPUTE,
      .nir = nir,
      .robustness = &rs,
   };
   result = panvk_per_arch(compile_shader_variants)(
      &offline->dev, &info, NULL, NULL, NULL,
      &offline->dev.vk.enabled_features,
      false /* 计算着色器没有多边形模式 */, &offline->dev.vk.alloc, &shader);
   ralloc_free(nir);
   CHECK(result == VK_SUCCESS && shader != NULL, "compile: VkResult %d",
         result);
   if (result != VK_SUCCESS)
      return false;

   blob_init(out);
   bool ok = shader->vk.ops->serialize(&offline->dev.vk, &shader->vk, out);
   CHECK(ok && !out->out_of_memory, "serialize failed");

   /* 离线设备没有设备内存，着色器只占主机内存；销毁只释放主机内存 */
   shader->vk.ops->destroy(&offline->dev.vk, &shader->vk,
                           &offline->dev.vk.alloc);
   return ok;
}

/* 用驱动的反序列化读 size 个字节。返回 VkResult，*consumed 是读到的位置，
 * *overrun 是是否读过界，*made 是是否出了着色器（出了就销毁）。 */
static VkResult
deserialize(const uint8_t *data, size_t size, size_t *consumed, bool *overrun,
            bool *made)
{
   struct blob_reader reader;
   struct vk_shader *shader = NULL;

   blob_reader_init(&reader, data, size);
   VkResult result = offline->dev.vk.shader_ops->deserialize(
      &offline->dev.vk, &reader, 0, &offline->dev.vk.alloc, &shader);
   *consumed = (size_t)(reader.current - (const uint8_t *)data);
   *overrun = reader.overrun;
   *made = shader != NULL;
   if (shader != NULL)
      shader->ops->destroy(&offline->dev.vk, shader, &offline->dev.vk.alloc);
   return result;
}

/* 被拒的读回：返回 VK_INCOMPATIBLE_SHADER_BINARY_EXT，不出着色器，读位置停在
 * 编译环境之后 */
static void
expect_rejected(const uint8_t *data, size_t size, const char *what)
{
   size_t consumed;
   bool overrun, made;
   VkResult result = deserialize(data, size, &consumed, &overrun, &made);

   CHECK(result == VK_INCOMPATIBLE_SHADER_BINARY_EXT,
         "%s: VkResult %d, want VK_INCOMPATIBLE_SHADER_BINARY_EXT", what,
         result);
   CHECK(!made, "%s: a shader was created", what);
   CHECK(!overrun && consumed == 1 + PANVK_SHADER_COMPILE_ENV_SIZE,
         "%s: the reader stopped at byte %zu (overrun %d), want right after "
         "the compile environment (%u)",
         what, consumed, overrun, 1u + PANVK_SHADER_COMPILE_ENV_SIZE);
}

static void
test_binary(const char *set_name, const struct vk_features *set)
{
   struct panvk_shader_compile_env env;
   uint8_t want[PANVK_SHADER_COMPILE_ENV_SIZE];
   struct blob blob;
   char what[128];

   offline->dev.vk.enabled_features = *set;
   device_env(&env);
   panvk_shader_compile_env_to_bytes(&env, want);

   if (!compile_and_serialize(&blob))
      return;

   const uint8_t *data = blob.data;

   /* 第 2 项 */
   CHECK(blob.size > 1 + PANVK_SHADER_COMPILE_ENV_SIZE &&
            data[0] == MESA_SHADER_COMPUTE,
         "%s: the serialized data does not start with the stage", set_name);
   bool env_written = blob.size > 1 + PANVK_SHADER_COMPILE_ENV_SIZE &&
                      memcmp(data + 1, want, sizeof(want)) == 0;
   CHECK(env_written,
         "%s: bytes 1..%u of the serialized data are not the compile "
         "environment of the compile",
         set_name, (unsigned)PANVK_SHADER_COMPILE_ENV_SIZE);
   if (!env_written) {
      /* 格式不对时往下读的是别的数据，后面的核对没有意义 */
      blob_finish(&blob);
      return;
   }

   uint8_t *copy = malloc(blob.size);
   if (copy == NULL) {
      CHECK(false, "out of host memory");
      blob_finish(&blob);
      return;
   }

   /* 第 3 项：二进制一侧逐字节改动。核号字节换为另一个真实的最大核号：原值
    * 不是 2 时取 2，是 2 时取 3。阶段位字节换为属性表可能报出的另一种取值：
    * 原值是 0x3f 时取 0x30，否则取 0x3f */
   for (unsigned i = 0; i < PANVK_SHADER_COMPILE_ENV_SIZE; i++) {
      memcpy(copy, data, blob.size);
      if (i == PANVK_COMPILE_FEATURE_COUNT)
         copy[1 + i] = copy[1 + i] == 2 ? 3 : 2;
      else if (i == STAGES_BYTE)
         copy[1 + i] =
            copy[1 + i] == STAGES_GS_ON ? STAGES_GS_OFF : STAGES_GS_ON;
      else
         copy[1 + i] ^= 1;
      snprintf(what, sizeof(what), "%s, binary byte %u (%s) changed",
               set_name, i, panvk_shader_compile_env_byte_name(i));
      expect_rejected(copy, blob.size, what);
   }

   /* 第 4 项：设备一侧改变，二进制原样 */
   for (unsigned i = 0; i < PANVK_COMPILE_FEATURE_COUNT; i++) {
      const size_t off = panvk_compile_feature_at(i)->offset;
      bool *bit = (bool *)((char *)&offline->dev.vk.enabled_features + off);

      *bit = !*bit;
      snprintf(what, sizeof(what), "%s, device feature %s flipped", set_name,
               panvk_compile_feature_at(i)->name);
      expect_rejected(data, blob.size, what);
      *bit = !*bit;
   }

   {
      const uint64_t board = offline->kmod_dev.props.shader_present;

      offline->kmod_dev.props.shader_present = 0x5ull;
      snprintf(what, sizeof(what), "%s, device shader_present 0x5", set_name);
      expect_rejected(data, blob.size, what);
      offline->kmod_dev.props.shader_present = board;
   }

   {
      const uint64_t saved = panvk_debug;

      panvk_debug = saved | PANVK_DEBUG_POLYGON_MODE_POSITIONS;
      snprintf(what, sizeof(what),
               "%s, device PANVK_DEBUG=polygon_mode_positions", set_name);
      expect_rejected(data, blob.size, what);
      panvk_debug = saved;
   }

   {
      static const uint32_t stage_values[] = {STAGES_GS_ON, STAGES_GS_OFF,
                                              STAGES_GS_MESH};
      VkShaderStageFlags *stages =
         &offline->pdev.vk.properties.subgroupSupportedStages;
      const VkShaderStageFlags saved = *stages;

      for (unsigned i = 0; i < ARRAY_SIZE(stage_values); i++) {
         if (stage_values[i] == saved)
            continue;
         *stages = stage_values[i];
         snprintf(what, sizeof(what),
                  "%s, device subgroupSupportedStages 0x%x (binary 0x%x)",
                  set_name, stage_values[i], (unsigned)saved);
         expect_rejected(data, blob.size, what);
      }
      *stages = saved;
   }

   /* 第 5 项：编译环境相同，截断在编译环境之后 4 个字节：通过比对、往下读，
    * 读过界 */
   {
      size_t consumed;
      bool overrun, made;
      const size_t size = 1 + PANVK_SHADER_COMPILE_ENV_SIZE + 4;
      VkResult result = deserialize(data, size, &consumed, &overrun, &made);

      CHECK(result == VK_INCOMPATIBLE_SHADER_BINARY_EXT && overrun && !made,
            "%s: matching compile environment, truncated data: VkResult %d "
            "overrun %d, want the reader to go past the compile environment "
            "and overrun",
            set_name, result, overrun);
   }

   free(copy);
   blob_finish(&blob);
}

/* 只散列 UUID 的编译环境一段，得出摘要 */
static void
uuid_digest(uint64_t shader_present, bool gs_xfb_trace,
            bool polygon_mode_positions, uint32_t subgroup_stages,
            uint8_t rt_stack_pipeline, uint8_t rt_stack_ray_query,
            uint8_t rt_swizzle_box16, unsigned char out[SHA1_DIGEST_LENGTH])
{
   struct mesa_sha1 ctx;

   _mesa_sha1_init(&ctx);
   panvk_shader_compile_env_uuid_hash(&ctx, shader_present, gs_xfb_trace,
                                      polygon_mode_positions, subgroup_stages,
                                      rt_stack_pipeline, rt_stack_ray_query,
                                      rt_swizzle_box16);
   _mesa_sha1_final(&ctx, out);
}

/* 编译环境里从 PANVK_SHADER_COMPILE_ENV_DEVICE_OFFSET 起的一段的摘要 */
static void
env_device_digest(const struct panvk_shader_compile_env *env,
                  unsigned char out[SHA1_DIGEST_LENGTH])
{
   uint8_t bytes[PANVK_SHADER_COMPILE_ENV_SIZE];
   struct mesa_sha1 ctx;

   panvk_shader_compile_env_to_bytes(env, bytes);
   _mesa_sha1_init(&ctx);
   _mesa_sha1_update(&ctx, bytes + PANVK_SHADER_COMPILE_ENV_DEVICE_OFFSET,
                     PANVK_SHADER_COMPILE_ENV_SIZE -
                        PANVK_SHADER_COMPILE_ENV_DEVICE_OFFSET);
   _mesa_sha1_final(&ctx, out);
}

static void
test_uuid_inputs(void)
{
   /* 开发板实测 shader_present 0x50005（核 0、2、16、18，最大核号 18）；
    * 0x5 是只有核 0、2 的配置（最大核号 2）；0x40005 的最大核号同为 18 */
   unsigned char base[SHA1_DIGEST_LENGTH], other[SHA1_DIGEST_LENGTH];

   uuid_digest(0x50005, false, false, STAGES_GS_ON, RT_TUNING_DEFAULT, base);

   uuid_digest(0x50005, false, false, STAGES_GS_ON, RT_TUNING_DEFAULT, other);
   CHECK(memcmp(base, other, sizeof(base)) == 0,
         "same inputs give a different UUID digest");

   uuid_digest(0x5, false, false, STAGES_GS_ON, RT_TUNING_DEFAULT, other);
   CHECK(memcmp(base, other, sizeof(base)) != 0,
         "max core id 18 and 2 give the same UUID digest");

   uuid_digest(0x40005, false, false, STAGES_GS_ON, RT_TUNING_DEFAULT, other);
   CHECK(memcmp(base, other, sizeof(base)) == 0,
         "shader_present 0x50005 and 0x40005 (same max core id) give "
         "different UUID digests");

   uuid_digest(0x50005, true, false, STAGES_GS_ON, RT_TUNING_DEFAULT, other);
   CHECK(memcmp(base, other, sizeof(base)) != 0,
         "RK_GS_XFB_TRACE does not change the UUID digest");

   uuid_digest(0x50005, false, true, STAGES_GS_ON, RT_TUNING_DEFAULT, other);
   CHECK(memcmp(base, other, sizeof(base)) != 0,
         "PANVK_DEBUG=polygon_mode_positions does not change the UUID digest");

   uuid_digest(0x50005, false, false, STAGES_GS_OFF, RT_TUNING_DEFAULT, other);
   CHECK(memcmp(base, other, sizeof(base)) != 0,
         "subgroupSupportedStages 0x3f and 0x30 give the same UUID digest");

   uuid_digest(0x50005, false, false, STAGES_GS_MESH, RT_TUNING_DEFAULT, other);
   CHECK(memcmp(base, other, sizeof(base)) != 0,
         "subgroupSupportedStages 0x3f and 0xbf give the same UUID digest");

   /* 三个光线追踪调优字节各一项 */
   uuid_digest(0x50005, false, false, STAGES_GS_ON, 16, 0, 0, other);
   CHECK(memcmp(base, other, sizeof(base)) != 0,
         "RK_VK_RT_STACK's pipeline item does not change the UUID digest");

   uuid_digest(0x50005, false, false, STAGES_GS_ON, 0, 32, 0, other);
   CHECK(memcmp(base, other, sizeof(base)) != 0,
         "RK_VK_RT_STACK's ray query item does not change the UUID digest");

   uuid_digest(0x50005, false, false, STAGES_GS_ON, 0, 0, 3, other);
   CHECK(memcmp(base, other, sizeof(base)) != 0,
         "RK_VK_RT_SWIZZLE/RK_VK_RT_BOX16 does not change the UUID digest");
}

/* 第 7 项 */
static void
test_subgroup_stages(void)
{
   static const struct {
      uint32_t a, b;
   } pairs[] = {
      {STAGES_GS_ON, STAGES_GS_OFF},
      {STAGES_GS_ON, STAGES_GS_MESH},
      {STAGES_GS_OFF, STAGES_GS_MESH},
   };
   const struct vk_features *supported = &offline->pdev.vk.supported_features;

   CHECK(strcmp(panvk_shader_compile_env_byte_name(STAGES_BYTE),
                "subgroupSupportedStages") == 0,
         "byte %u is named %s, want subgroupSupportedStages",
         (unsigned)STAGES_BYTE, panvk_shader_compile_env_byte_name(STAGES_BYTE));

   for (unsigned p = 0; p < ARRAY_SIZE(pairs); p++) {
      struct panvk_shader_compile_env ea, eb;
      uint8_t ba[PANVK_SHADER_COMPILE_ENV_SIZE];
      uint8_t bb[PANVK_SHADER_COMPILE_ENV_SIZE];
      unsigned char da[SHA1_DIGEST_LENGTH], db[SHA1_DIGEST_LENGTH];
      uint8_t va = 0, vb = 0;

      panvk_shader_compile_env_init_rt(&ea, supported, 0x50005ull, false, false,
                                    pairs[p].a, RT_TUNING_DEFAULT);
      panvk_shader_compile_env_init_rt(&eb, supported, 0x50005ull, false, false,
                                    pairs[p].b, RT_TUNING_DEFAULT);
      panvk_shader_compile_env_to_bytes(&ea, ba);
      panvk_shader_compile_env_to_bytes(&eb, bb);

      for (unsigned i = 0; i < PANVK_SHADER_COMPILE_ENV_SIZE; i++) {
         CHECK((ba[i] != bb[i]) == (i == STAGES_BYTE),
               "stages 0x%x vs 0x%x: byte %u (%s) is %u and %u", pairs[p].a,
               pairs[p].b, i, panvk_shader_compile_env_byte_name(i), ba[i],
               bb[i]);
      }

      const int diff = panvk_shader_compile_env_first_diff(&ea, &eb, &va, &vb);
      CHECK(diff == STAGES_BYTE && va == pairs[p].a && vb == pairs[p].b,
            "stages 0x%x vs 0x%x: first difference is byte %d (%u, %u), want "
            "byte %u with 0x%x and 0x%x",
            pairs[p].a, pairs[p].b, diff, va, vb, (unsigned)STAGES_BYTE,
            pairs[p].a, pairs[p].b);

      uuid_digest(0x50005, false, false, pairs[p].a, RT_TUNING_DEFAULT, da);
      uuid_digest(0x50005, false, false, pairs[p].b, RT_TUNING_DEFAULT, db);
      CHECK(memcmp(da, db, sizeof(da)) != 0,
            "stages 0x%x vs 0x%x give the same UUID digest", pairs[p].a,
            pairs[p].b);
   }

   /* 只差已启用特性：两份编译环境不同，UUID 散列的一段相同，并且与
    * panvk_shader_compile_env_uuid_hash 的结果相同 */
   {
      struct panvk_shader_compile_env e_none, e_all;
      unsigned char dn[SHA1_DIGEST_LENGTH], ds[SHA1_DIGEST_LENGTH];
      unsigned char dref[SHA1_DIGEST_LENGTH];
      uint8_t va = 0, vb = 0;

      panvk_shader_compile_env_init_rt(&e_none, NULL, 0x50005ull, false, false,
                                    STAGES_GS_ON, RT_TUNING_DEFAULT);
      panvk_shader_compile_env_init_rt(&e_all, supported, 0x50005ull, false,
                                    false, STAGES_GS_ON, RT_TUNING_DEFAULT);
      env_device_digest(&e_none, dn);
      env_device_digest(&e_all, ds);
      uuid_digest(0x50005, false, false, STAGES_GS_ON, RT_TUNING_DEFAULT, dref);

      CHECK(panvk_shader_compile_env_first_diff(&e_none, &e_all, &va, &vb) >=
               0,
            "all features off and all supported features give the same "
            "compile environment");
      CHECK(memcmp(dn, ds, sizeof(dn)) == 0 &&
               memcmp(dn, dref, sizeof(dn)) == 0,
            "compile environments that differ only in enabled features give "
            "different UUID digests");
   }

   /* 驱动算 UUID 时取阶段位的函数与属性表报出的值相同 */
   CHECK(panvk_per_arch(subgroup_supported_stages)() ==
            offline->pdev.vk.properties.subgroupSupportedStages,
         "subgroup_supported_stages() is 0x%x, the property table reports 0x%x",
         (unsigned)panvk_per_arch(subgroup_supported_stages)(),
         (unsigned)offline->pdev.vk.properties.subgroupSupportedStages);
}

/* 第 8 项：只改一个光线追踪调优旋钮，序列化的字节只在一个字节上不同，first_diff
 * 报出它，UUID 的散列不同 */
static void
test_rt_tuning_bytes(void)
{
   static const struct {
      uint8_t pipeline, ray_query, flags;
      unsigned byte;
   } cases[] = {
      {16, 0, 0, RT_STACK_PIPELINE_BYTE},
      {0, 32, 0, RT_STACK_RAY_QUERY_BYTE},
      {0, 0, 3, RT_SWIZZLE_BOX16_BYTE},
   };
   const struct vk_features *supported = &offline->pdev.vk.supported_features;
   unsigned char base[SHA1_DIGEST_LENGTH], other[SHA1_DIGEST_LENGTH];

   CHECK(strcmp(panvk_shader_compile_env_byte_name(RT_STACK_PIPELINE_BYTE),
                "RK_VK_RT_STACK (pipeline)") == 0,
         "byte %u is named %s", (unsigned)RT_STACK_PIPELINE_BYTE,
         panvk_shader_compile_env_byte_name(RT_STACK_PIPELINE_BYTE));
   CHECK(strcmp(panvk_shader_compile_env_byte_name(RT_STACK_RAY_QUERY_BYTE),
                "RK_VK_RT_STACK (ray query)") == 0,
         "byte %u is named %s", (unsigned)RT_STACK_RAY_QUERY_BYTE,
         panvk_shader_compile_env_byte_name(RT_STACK_RAY_QUERY_BYTE));
   CHECK(strcmp(panvk_shader_compile_env_byte_name(RT_SWIZZLE_BOX16_BYTE),
                "RK_VK_RT_SWIZZLE/RK_VK_RT_BOX16") == 0,
         "byte %u is named %s", (unsigned)RT_SWIZZLE_BOX16_BYTE,
         panvk_shader_compile_env_byte_name(RT_SWIZZLE_BOX16_BYTE));

   uuid_digest(0x50005, false, false, STAGES_GS_ON, RT_TUNING_DEFAULT, base);

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      struct panvk_shader_compile_env ea, eb, back;
      uint8_t ba[PANVK_SHADER_COMPILE_ENV_SIZE];
      uint8_t bb[PANVK_SHADER_COMPILE_ENV_SIZE];
      uint8_t va = 0, vb = 0;
      int diff;

      panvk_shader_compile_env_init_rt(&ea, supported, 0x50005ull, false, false,
                                    STAGES_GS_ON, RT_TUNING_DEFAULT);
      panvk_shader_compile_env_init_rt(&eb, supported, 0x50005ull, false, false,
                                    STAGES_GS_ON, cases[c].pipeline,
                                    cases[c].ray_query, cases[c].flags);
      panvk_shader_compile_env_to_bytes(&ea, ba);
      panvk_shader_compile_env_to_bytes(&eb, bb);

      for (unsigned i = 0; i < PANVK_SHADER_COMPILE_ENV_SIZE; i++) {
         CHECK((ba[i] != bb[i]) == (i == cases[c].byte),
               "case %u: byte %u (%s) is %u and %u, want only byte %u to "
               "differ",
               c, i, panvk_shader_compile_env_byte_name(i), ba[i], bb[i],
               cases[c].byte);
      }

      diff = panvk_shader_compile_env_first_diff(&ea, &eb, &va, &vb);
      CHECK(diff == (int)cases[c].byte && va == ba[cases[c].byte] &&
               vb == bb[cases[c].byte],
            "case %u: first difference is byte %d (%u, %u), want byte %u",
            c, diff, va, vb, cases[c].byte);

      panvk_shader_compile_env_from_bytes(&back, bb);
      CHECK(panvk_shader_compile_env_first_diff(&eb, &back, &va, &vb) < 0,
            "case %u: the tuning byte changed across a byte round trip", c);

      uuid_digest(0x50005, false, false, STAGES_GS_ON, cases[c].pipeline,
                  cases[c].ray_query, cases[c].flags, other);
      CHECK(memcmp(base, other, sizeof(base)) != 0,
            "case %u: one tuning knob alone gives the same UUID digest", c);
   }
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

   struct vk_features none;
   memset(&none, 0, sizeof(none));

   test_env_round_trip();
   test_uuid_inputs();
   test_subgroup_stages();
   test_rt_tuning_bytes();
   test_binary("all features off", &none);
   test_binary("all supported features", &offline->pdev.vk.supported_features);

   free(offline);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_shader_binary_env: all checks passed\n");
   else
      printf("panvk_shader_binary_env: %d failure(s)\n", failures);
   return failures ? 1 : 0;
}
