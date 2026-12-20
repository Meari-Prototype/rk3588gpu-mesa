/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 网格着色（VK_EXT_mesh_shader）的开关与属性的主机单测。
 *
 * 核对三件事：
 *   1. 开关的判定矩阵：架构、几何着色器开关与 RK_VK_MESH 取值三者的组合。v10 且
 *      几何着色器打开时，只有取值正好是 "0" 才关闭。
 *   2. 属性的全部字段：填充函数整体赋值，未写出的字段为 0，逐个核对取值。
 *      maxMeshOutputLayers 与 maxMeshMultiviewViewCount 分别取传入的
 *      maxFramebufferLayers 与 maxMultiviewViewCount，换成另一组数再填一次，其余字段
 *      仍是同一组期望值。
 *   3. 报出项的名字与位号：扩展名与应用查询时用的名字一致，网格阶段的位号是
 *      0x00000080，任务阶段是 0x00000040。
 *
 * 期望值是 Vulkan 规范对 VkPhysicalDeviceMeshShaderPropertiesEXT 的必需下限，取值与
 * 依据见 panvk_mesh_caps.h 的头注释。这里只测纯计算，不建设备。
 */
// 文档：VK-GTS-MESH

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <vulkan/vulkan.h>

#include "panvk_mesh_caps.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 逐字段核对。字段名打印成它自己的名字，与头文件里的初始化项对得上。 */
#define CHECK_FIELD(field, want)                                               \
   CHECK(props.field == (uint32_t)(want), "%s: %u, want %u", #field,           \
         (unsigned)props.field, (unsigned)(want))

/* 三元素数组逐个核对：两个组数与两个组内大小都是这种形状。 */
#define CHECK_DIM3(field, want0, want1, want2)                                 \
   CHECK(props.field[0] == (want0) && props.field[1] == (want1) &&            \
            props.field[2] == (want2),                                         \
         "%s: (%u,%u,%u), want (%u,%u,%u)", #field, (unsigned)props.field[0],  \
         (unsigned)props.field[1], (unsigned)props.field[2], (unsigned)(want0), \
         (unsigned)(want1), (unsigned)(want2))

struct enabled_case {
   const char *name;
   uint32_t arch;
   bool gs_enabled;
   const char *env_value;
   bool expected;
};

static const struct enabled_case enabled_cases[] = {
   /* 缺省打开的组合：开发板的 GPU 是 v10，RK_VK_GS 与 RK_VK_MESH 都不设。 */
   {"v10, gs on, RK_VK_MESH unset", 10, true, NULL, true},
   {"v10, gs on, RK_VK_MESH=1", 10, true, "1", true},
   /* 关闭的唯一取值。 */
   {"v10, gs on, RK_VK_MESH=0", 10, true, "0", false},
   /* 只认正好是 "0"：其余取值都打开，包括 Windows 上 `set RK_VK_MESH=` 留下的空串
    * 与带空白的取值。 */
   {"v10, gs on, RK_VK_MESH empty", 10, true, "", true},
   {"v10, gs on, RK_VK_MESH=2", 10, true, "2", true},
   {"v10, gs on, RK_VK_MESH=' 0'", 10, true, " 0", true},
   {"v10, gs on, RK_VK_MESH='0 '", 10, true, "0 ", true},
   /* 几何着色器关掉时网格也关：两段复用几何链的计算派发与 heap。 */
   {"v10, gs off, RK_VK_MESH unset", 10, false, NULL, false},
   {"v10, gs off, RK_VK_MESH=1", 10, false, "1", false},
   /* 不是 v10 的架构：没有几何链的计算派发与 heap。 */
   {"v9, gs on, RK_VK_MESH=1", 9, true, "1", false},
   {"v12, gs on, RK_VK_MESH unset", 12, true, NULL, false},
   {"v13, gs on, RK_VK_MESH=1", 13, true, "1", false},
};

static void
test_enabled(void)
{
   for (unsigned i = 0; i < sizeof(enabled_cases) / sizeof(enabled_cases[0]);
        i++) {
      const struct enabled_case *c = &enabled_cases[i];
      const bool enabled =
         panvk_mesh_shader_enabled(c->arch, c->gs_enabled, c->env_value);

      CHECK(enabled == c->expected, "%s: enabled %d, want %d", c->name,
            enabled, c->expected);
   }
}

/* 填属性并逐个核对。max_framebuffer_layers 与 max_multiview_view_count 取驱动报出的
 * 设备值（256 与 8），再换一组（2048 与 32）填一次，两次的期望值只有换过的两项不同。 */
static void
test_properties(uint32_t max_framebuffer_layers,
                uint32_t max_multiview_view_count)
{
   VkPhysicalDeviceMeshShaderPropertiesEXT props;

   panvk_mesh_fill_properties(&props, max_framebuffer_layers,
                              max_multiview_view_count);

   CHECK(props.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT,
         "sType: %d", (int)props.sType);
   CHECK(props.pNext == NULL, "pNext is not NULL");

   /* 任务段：规范的最低要求；payload 放 heap，共享内存与网格段共用硬件的 32768
    * 字节。 */
   CHECK_FIELD(maxTaskWorkGroupTotalCount, 4194304);
   CHECK_DIM3(maxTaskWorkGroupCount, 65535, 65535, 65535);
   CHECK_FIELD(maxTaskWorkGroupInvocations, 128);
   CHECK_DIM3(maxTaskWorkGroupSize, 128, 128, 128);
   CHECK_FIELD(maxTaskPayloadSize, 16384);
   CHECK_FIELD(maxTaskSharedMemorySize, 32768);
   CHECK_FIELD(maxTaskPayloadAndSharedMemorySize, 32768);

   /* 网格段。 */
   CHECK_FIELD(maxMeshWorkGroupTotalCount, 4194304);
   CHECK_DIM3(maxMeshWorkGroupCount, 65535, 65535, 65535);
   CHECK_FIELD(maxMeshWorkGroupInvocations, 128);
   CHECK_DIM3(maxMeshWorkGroupSize, 128, 128, 128);
   CHECK_FIELD(maxMeshSharedMemorySize, 28672);
   CHECK_FIELD(maxMeshPayloadAndSharedMemorySize, 28672);
   CHECK_FIELD(maxMeshOutputMemorySize, 32768);
   CHECK_FIELD(maxMeshPayloadAndOutputMemorySize, 48128);
   CHECK_FIELD(maxMeshOutputComponents, 128);
   CHECK_FIELD(maxMeshOutputVertices, 256);
   CHECK_FIELD(maxMeshOutputPrimitives, 256);
   CHECK_FIELD(maxMeshOutputLayers, max_framebuffer_layers);
   CHECK_FIELD(maxMeshMultiviewViewCount, max_multiview_view_count);
   CHECK_FIELD(meshOutputPerVertexGranularity, 32);
   CHECK_FIELD(meshOutputPerPrimitiveGranularity, 32);
   CHECK_FIELD(maxPreferredTaskWorkGroupInvocations, 128);
   CHECK_FIELD(maxPreferredMeshWorkGroupInvocations, 128);
   CHECK_FIELD(prefersLocalInvocationVertexOutput, 0);
   CHECK_FIELD(prefersLocalInvocationPrimitiveOutput, 0);
   CHECK_FIELD(prefersCompactVertexOutput, 0);
   CHECK_FIELD(prefersCompactPrimitiveOutput, 0);

   /* 输出内存与一个组的最大输出对得上：256 个顶点 × 8 个 vec4 = 32768 字节，粒度
    * 32 时按 spec 的算式正好等于 maxMeshOutputMemorySize（见 panvk_mesh_caps.h）。 */
   CHECK(props.maxMeshOutputMemorySize == 256u * 8u * 16u,
         "maxMeshOutputMemorySize is %u, 256 verts × 8 vec4 is %u",
         (unsigned)props.maxMeshOutputMemorySize, 256u * 8u * 16u);
}

static void
test_reported_names(void)
{
   /* 应用与 vkgeom 按这个名字查扩展；报出的名字必须与 SDK 的一致。 */
   CHECK(strcmp(VK_EXT_MESH_SHADER_EXTENSION_NAME, "VK_EXT_mesh_shader") == 0,
         "extension name is \"%s\"", VK_EXT_MESH_SHADER_EXTENSION_NAME);

   /* 网格与任务阶段的位号：subgroupSupportedStages 与各阶段掩码按它算。 */
   CHECK(VK_SHADER_STAGE_MESH_BIT_EXT == 0x00000080u, "mesh stage bit is 0x%x",
         (unsigned)VK_SHADER_STAGE_MESH_BIT_EXT);
   CHECK(VK_SHADER_STAGE_TASK_BIT_EXT == 0x00000040u, "task stage bit is 0x%x",
         (unsigned)VK_SHADER_STAGE_TASK_BIT_EXT);
}

int
main(void)
{
   test_enabled();
   fflush(stdout);
   test_properties(256, 8);
   fflush(stdout);
   test_properties(2048, 32);
   fflush(stdout);
   test_reported_names();
   fflush(stdout);

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
