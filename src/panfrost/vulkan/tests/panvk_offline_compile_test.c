/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 离线着色器编译冒烟（meson 套件 offline-compile）。
 *
 * 用途：在没有 GPU 的电脑上，按应用的做法走一遍 PanVK 的建管线入口，把真实样本的
 * SPIR-V 从 spirv_to_nir、驱动的 NIR 降低一直编到 Valhall 二进制，并上传进设备内存。
 * 断言（本构建 b_ndebug=if-release，debugoptimized 档保留 assert 与 NIR 校验）一旦
 * 触发，进程中止，meson 判为失败；全部走完后核对每个阶段编出的指令数与代码字节数
 * 都大于 0。
 *
 * 设备：kmod 设备建在 lib/kmod/pan_wddm_offline.h 的离线传输上（Mali-G610 的开发板
 * 参数，分配是主机内存，GPU 地址从固定区间发放，提交不执行），其上是 PanVK 的
 * 实例、物理设备与逻辑设备。物理设备的建法与 panvk_d3d12_device.c 的
 * physical_device_create 相同（预设 kmod 设备、不开盘上缓存）；逻辑设备不用 D3D12
 * 的特性名单，按本文件要建的四类管线打开所需的扩展与特性，0 个队列。拆设备之后
 * 核对离线传输上没有未归还的分配。
 *
 * 管线与样本（四类各一组，SPIR-V 头在 offline_compile/，由
 * rk3588gpu-win/mesa/tests/tools/spv2h.py 从 dxc 的输出生成，头里记着 .spv 的 sha256）：
 *   - 计算：ei_compute_cs，D3D12ExecuteIndirect 的剔除计算着色器（常量缓冲、两个
 *     只读结构化缓冲、追加缓冲与它的计数器）。
 *   - 图形：hello_texture_vs/ps，HelloTexture 的顶点与像素着色器（两个顶点属性、
 *     纹理加采样器）；particle_draw_vs/gs/ps，D3D12nBodyGravity 的粒子绘制（顶点读
 *     结构化缓冲，几何着色器把点扩成四边形）；vkray_rq_frag，探针 vkray 光线查询组的
 *     片元段管线（rk3588gpu-win/mesa/tests/vkray/rq_quad.vert 与 rq.frag，片元段用光线查询，
 *     加速结构、存储缓冲与 48 字节推常量；SPIR-V 头与 vkray 用的是同一份，放在
 *     rt_spv/）。这个片元段寄存器压力高，要做 SSA 预溢出，溢出进线程栈的 phi 的
 *     字节偏移大于 ssa_alloc，走的正是 va_lower_split_64bit 在预溢出之后的那一遍
 *     （单测见 compiler/bifrost/test/test-lower-split-64bit.c）；调试构建里那一遍的
 *     断言核对表的下标。
 *   - 网格：meshlet_render_ms/ps，D3D12MeshShaders 的 MeshletRender（网格着色器
 *     128 线程、64 顶点、126 三角形，两个常量缓冲与四个只读缓冲）。
 *   - 光线追踪：rt_hello_world_lib，D3D12RaytracingHelloWorld 的着色器库（光线生成、
 *     最近命中与未命中三个入口，加速结构、存储图像与常量缓冲）。
 * 来源文件取自 DirectX-Graphics-Samples（MIT 许可）：
 *
 *   ms-dxgs-d3d12-samples/repo/Samples/Desktop/D3D12ExecuteIndirect/src/compute.hlsl
 *   ms-dxgs-d3d12-samples/repo/Samples/Desktop/D3D12HelloWorld/src/HelloTexture/shaders.hlsl
 *   ms-dxgs-d3d12-samples/repo/Samples/Desktop/D3D12nBodyGravity/src/ParticleDraw.hlsl
 *   ms-dxgs-d3d12-meshshaders/repo/Samples/Desktop/D3D12MeshShaders/src/MeshletRender/MeshletMS.hlsl
 *   ms-dxgs-d3d12-meshshaders/repo/Samples/Desktop/D3D12MeshShaders/src/MeshletRender/MeshletPS.hlsl
 *   ms-dxgs-raytracing/repo/Samples/Desktop/D3D12Raytracing/src/D3D12RaytracingHelloWorld/Raytracing.hlsl
 * offline_compile/ 下九份头里的数组是这些源文件编译出的逐字节产物，按上游许可附带其
 * 版权与许可声明（九份头的开头也各写一遍）。许可原文在三个检出各自的 repo/LICENSE，
 * 三份相同，标题为 "The MIT License (MIT)"：
 *   Copyright (c) 2015 Microsoft
 *   SPDX-License-Identifier: MIT
 * 编译器是 Vulkan SDK 1.4.363.0 的 dxc 1.9.0.5512，每个阶段一条命令，公共参数：
 *   dxc -spirv -fspv-target-env=vulkan1.2 -fvk-b-shift 0 0 -fvk-t-shift 8 0
 *       -fvk-u-shift 16 0 -fvk-s-shift 24 0 -T <档> -E <入口> -Fo <名>.spv <源>
 * 档与入口：cs_6_0 CSMain；vs_6_0 VSMain、ps_6_0 PSMain；vs_6_0 VSParticleDraw、
 * gs_6_0 GSParticleDraw、ps_6_0 PSParticleDraw；ms_6_5 main、ps_6_5 main；
 * lib_6_3（不给 -E）。四组移位让 b、t、u、s 四类寄存器落在集合 0 的不同绑定号上
 * （b 从 0、t 从 8、u 从 16、s 从 24 起），下面各管线的绑定表按此写；没写寄存器的
 * 资源由 dxc 按声明次序取空闲的号（追加缓冲的计数器、粒子绘制的两项）。每份都经
 * spirv-val --target-env vulkan1.2 校验通过。
 *
 * 用法：不带参数时四类全编；带一个参数（compute、graphics、mesh、raytracing）时只编
 * 这一类，meson 按类各登记一项。
 *
 * 结果：每条管线一行 ok 或 FAIL，另有每个可执行体一行 info（指令数与代码字节数）。
 * 离线传输的设备参数是固定的（Mali-G610），四类管线要的扩展与特性都应报出；物理
 * 设备不报其中某项时，这条管线不建，写一行 "FAIL <管线> ...: unsupported, ..."，
 * 写明管线、阶段、缺的项与物理设备名，计为失败。这样某项能力被误关时 meson 判失败，
 * 不会记成跳过而让 meson test 仍以 0 退出。退出码：有 FAIL 为 1；全部 ok 为 0。
 */
// 文档：CMP-AI-BENCH、CMP-AI-PERF

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_alloc.h"

#include "panvk_device.h"
#include "panvk_instance.h"
#include "panvk_physical_device.h"
#include "panvk_rt_pipeline.h"
#include "panvk_shader.h"

#include "lib/kmod/pan_wddm_kmod.h"
#include "lib/kmod/pan_wddm_offline.h"

#include "offline_compile/ei_compute_cs_spv.h"
#include "offline_compile/hello_texture_ps_spv.h"
#include "offline_compile/hello_texture_vs_spv.h"
#include "offline_compile/meshlet_render_ms_spv.h"
#include "offline_compile/meshlet_render_ps_spv.h"
#include "offline_compile/particle_draw_gs_spv.h"
#include "offline_compile/particle_draw_ps_spv.h"
#include "offline_compile/particle_draw_vs_spv.h"
#include "offline_compile/rt_hello_world_lib_spv.h"
#include "rt_spv/rq_frag_spv.h"
#include "rt_spv/rq_quad_vert_spv.h"

/* ICD 入口没有原型（PanVK 的头只经 panvk_entrypoints 取地址），写法与
 * panvk_d3d12_device.c 相同。 */
VKAPI_ATTR VkResult VKAPI_CALL
panvk_CreateInstance(const VkInstanceCreateInfo *pCreateInfo,
                     const VkAllocationCallbacks *pAllocator,
                     VkInstance *pInstance);
VKAPI_ATTR void VKAPI_CALL
panvk_DestroyInstance(VkInstance instance,
                      const VkAllocationCallbacks *pAllocator);
VKAPI_ATTR VkResult VKAPI_CALL
panvk_CreateDevice(VkPhysicalDevice physicalDevice,
                   const VkDeviceCreateInfo *pCreateInfo,
                   const VkAllocationCallbacks *pAllocator, VkDevice *pDevice);
VKAPI_ATTR void VKAPI_CALL
panvk_DestroyDevice(VkDevice device, const VkAllocationCallbacks *pAllocator);

#ifndef PAN_WDDM
#error "the offline transport only exists in the Windows (PAN_WDDM) build"
#endif

static unsigned failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL ");                                                      \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* ---- 管线表 ---------------------------------------------------------------- */

enum oc_kind {
   OC_COMPUTE,
   OC_GRAPHICS,
   OC_MESH,
   OC_RAYTRACING,
   OC_KIND_COUNT,
};

static const char *const oc_kind_names[OC_KIND_COUNT] = {
   "compute",
   "graphics",
   "mesh",
   "raytracing",
};

/* 一个阶段：SPIR-V、入口名与阶段位。光追的三个阶段共用同一份着色器库。 */
struct oc_stage {
   VkShaderStageFlagBits stage;
   const uint32_t *code;
   uint32_t words;
   const char *entry;
};

/* 集合 0 的一项绑定；绑定号由 dxc 的移位参数定（见文件头）。 */
struct oc_binding {
   uint32_t binding;
   VkDescriptorType type;
};

struct oc_vertex_attr {
   uint32_t location;
   VkFormat format;
   uint32_t offset;
};

#define OC_MAX_STAGES   3
#define OC_MAX_BINDINGS 8
#define OC_MAX_ATTRS    2

struct oc_pipeline {
   const char *name;
   enum oc_kind kind;
   const char *source;
   uint32_t stage_count;
   struct oc_stage stages[OC_MAX_STAGES];
   uint32_t binding_count;
   struct oc_binding bindings[OC_MAX_BINDINGS];
   /* 只用于图形管线（网格管线没有顶点输入与图元装配） */
   VkPrimitiveTopology topology;
   uint32_t vertex_stride;
   uint32_t attr_count;
   struct oc_vertex_attr attrs[OC_MAX_ATTRS];
   /* 需要几何着色器特性 */
   bool needs_geometry;
   /* 着色器用光线查询：需要 VK_KHR_ray_query 与 rayQuery */
   bool needs_ray_query;
   /* 推常量的字节数，所有阶段共用一段；0 表示管线布局不带推常量 */
   uint32_t push_size;
};

#define OC_STAGE(bit, arr, entry_name)                                         \
   { .stage = (bit), .code = (arr), .words = ARRAY_SIZE(arr),                  \
     .entry = (entry_name) }

static const struct oc_pipeline oc_pipelines[] = {
   {
      .name = "ei_compute",
      .kind = OC_COMPUTE,
      .source = "D3D12ExecuteIndirect/src/compute.hlsl",
      .stage_count = 1,
      .stages = {
         OC_STAGE(VK_SHADER_STAGE_COMPUTE_BIT, oc_ei_compute_cs_spv, "CSMain"),
      },
      .binding_count = 5,
      .bindings = {
         { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },  /* RootConstants (b0) */
         { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER },  /* outputCommands 的计数器 */
         { 8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER },  /* cbv (t0) */
         { 9, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER },  /* inputCommands (t1) */
         { 16, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER }, /* outputCommands (u0) */
      },
   },
   {
      .name = "hello_texture",
      .kind = OC_GRAPHICS,
      .source = "D3D12HelloWorld/src/HelloTexture/shaders.hlsl",
      .stage_count = 2,
      .stages = {
         OC_STAGE(VK_SHADER_STAGE_VERTEX_BIT, oc_hello_texture_vs_spv,
                  "VSMain"),
         OC_STAGE(VK_SHADER_STAGE_FRAGMENT_BIT, oc_hello_texture_ps_spv,
                  "PSMain"),
      },
      .binding_count = 2,
      .bindings = {
         { 8, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE }, /* g_texture (t0) */
         { 24, VK_DESCRIPTOR_TYPE_SAMPLER },      /* g_sampler (s0) */
      },
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      /* 照样本的输入布局（D3D12HelloTexture.cpp 的 inputElementDescs）：float3
       * 位置在偏移 0、float2 坐标在偏移 12；着色器按 float4 读位置，缺的分量
       * 由顶点取数补 1。 */
      .vertex_stride = 20,
      .attr_count = 2,
      .attrs = {
         { 0, VK_FORMAT_R32G32B32_SFLOAT, 0 },
         { 1, VK_FORMAT_R32G32_SFLOAT, 12 },
      },
   },
   {
      .name = "particle_draw",
      .kind = OC_GRAPHICS,
      .source = "D3D12nBodyGravity/src/ParticleDraw.hlsl",
      .stage_count = 3,
      .stages = {
         OC_STAGE(VK_SHADER_STAGE_VERTEX_BIT, oc_particle_draw_vs_spv,
                  "VSParticleDraw"),
         OC_STAGE(VK_SHADER_STAGE_GEOMETRY_BIT, oc_particle_draw_gs_spv,
                  "GSParticleDraw"),
         OC_STAGE(VK_SHADER_STAGE_FRAGMENT_BIT, oc_particle_draw_ps_spv,
                  "PSParticleDraw"),
      },
      .binding_count = 2,
      .bindings = {
         { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER }, /* g_bufPosVelo */
         { 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER }, /* cb0 */
      },
      .topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
      /* 照样本的输入布局（D3D12nBodyGravity.cpp）：每个粒子一个 float4 颜色，
       * 图元是点 */
      .vertex_stride = 16,
      .attr_count = 1,
      .attrs = {
         { 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0 },
      },
      .needs_geometry = true,
   },
   {
      .name = "vkray_rq_frag",
      .kind = OC_GRAPHICS,
      .source = "gpu-win mesa/tests/vkray/rq_quad.vert, rq.frag",
      .stage_count = 2,
      .stages = {
         OC_STAGE(VK_SHADER_STAGE_VERTEX_BIT, rq_quad_vert_spv, "main"),
         OC_STAGE(VK_SHADER_STAGE_FRAGMENT_BIT, rq_frag_spv, "main"),
      },
      /* 与 vkray 的 rq_create 相同：0 号加速结构，1 号记录缓冲 */
      .binding_count = 2,
      .bindings = {
         { 0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR },
         { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER },
      },
      /* 顶点段按 gl_VertexIndex 取坐标，没有顶点输入 */
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .needs_ray_query = true,
      /* 与 vkray 的管线布局相同：48 字节。rq.frag 的 RqParams 读前 40 字节，
       * 最后 8 字节是只给计算段 rq_addr.comp 用的加速结构地址 */
      .push_size = 48,
   },
   {
      .name = "meshlet_render",
      .kind = OC_MESH,
      .source = "D3D12MeshShaders/src/MeshletRender/MeshletMS.hlsl, "
                "MeshletPS.hlsl",
      .stage_count = 2,
      .stages = {
         OC_STAGE(VK_SHADER_STAGE_MESH_BIT_EXT, oc_meshlet_render_ms_spv,
                  "main"),
         OC_STAGE(VK_SHADER_STAGE_FRAGMENT_BIT, oc_meshlet_render_ps_spv,
                  "main"),
      },
      .binding_count = 6,
      .bindings = {
         { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },  /* Globals (b0) */
         { 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },  /* MeshInfo (b1) */
         { 8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER },  /* Vertices (t0) */
         { 9, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER },  /* Meshlets (t1) */
         { 10, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER }, /* UniqueVertexIndices */
         { 11, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER }, /* PrimitiveIndices (t3) */
      },
   },
   {
      .name = "rt_hello_world",
      .kind = OC_RAYTRACING,
      .source = "D3D12Raytracing/src/D3D12RaytracingHelloWorld/"
                "Raytracing.hlsl",
      .stage_count = 3,
      .stages = {
         OC_STAGE(VK_SHADER_STAGE_RAYGEN_BIT_KHR, oc_rt_hello_world_lib_spv,
                  "MyRaygenShader"),
         OC_STAGE(VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR,
                  oc_rt_hello_world_lib_spv, "MyClosestHitShader"),
         OC_STAGE(VK_SHADER_STAGE_MISS_BIT_KHR, oc_rt_hello_world_lib_spv,
                  "MyMissShader"),
      },
      .binding_count = 3,
      .bindings = {
         { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },             /* g_rayGenCB */
         { 8, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR }, /* Scene (t0) */
         { 16, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE }, /* RenderTarget (u0) */
      },
   },
};

/* ---- 设备 ------------------------------------------------------------------ */

/* 各类管线需要、而物理设备可能不报的项。逻辑设备只打开报了的项，没报的项让对应
 * 的管线不建并计为失败（见 oc_run_pipeline）。 */
struct oc_caps {
   bool exec_props;  /* VK_KHR_pipeline_executable_properties */
   bool dyn_render;  /* dynamicRendering（图形与网格管线不用渲染通道） */
   bool geometry;    /* geometryShader */
   bool mesh;        /* VK_EXT_mesh_shader 与 meshShader */
   bool rt_pipeline; /* VK_KHR_ray_tracing_pipeline 与 rayTracingPipeline */
   bool accel;       /* VK_KHR_acceleration_structure、主机操作扩展与 BDA */
   bool ray_query;   /* VK_KHR_ray_query：dxc 给光追库声明 RayQueryKHR */
};

struct oc_ctx {
   struct pan_wddm_xport *xport;
   struct panvk_instance *instance;
   struct panvk_physical_device *pdev;
   VkDevice device;
   const struct vk_device_dispatch_table *vk;
   struct oc_caps caps;
   unsigned ok;
};

/* kmod 设备结构用的分配器（离线传输的 BO 内存由传输自己分配）；写法与
 * d3d12_compile_device.c 的 compile_kmod_allocator 相同。 */
static void *
oc_kmod_zalloc(const struct pan_kmod_allocator *allocator, size_t size,
               bool transient)
{
   (void)allocator;
   (void)transient;
   return calloc(1, size);
}

static void
oc_kmod_free(const struct pan_kmod_allocator *allocator, void *data)
{
   (void)allocator;
   free(data);
}

static const struct pan_kmod_allocator oc_kmod_allocator = {
   .zalloc = oc_kmod_zalloc,
   .free = oc_kmod_free,
};

static bool
oc_instance_create(struct oc_ctx *ctx)
{
   const VkApplicationInfo app_info = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "panvk_offline_compile_test",
      .apiVersion = VK_MAKE_API_VERSION(0, 1, 4, 0),
   };
   const VkInstanceCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app_info,
   };
   VkInstance handle = VK_NULL_HANDLE;
   VkResult result = panvk_CreateInstance(&create_info, NULL, &handle);

   CHECK(result == VK_SUCCESS, "device: vkCreateInstance returned VkResult %d",
         result);
   if (result != VK_SUCCESS)
      return false;
   ctx->instance = panvk_instance_from_handle(handle);
   return true;
}

/* 物理设备：与 panvk_d3d12_device.c 的 physical_device_create 同一组步骤。kmod
 * 设备交进去之后归物理设备，由 panvk_physical_device_finish 删除；init 失败时也由
 * 它的失败路径删除。 */
static bool
oc_physical_device_create(struct oc_ctx *ctx, struct pan_kmod_dev *kmod_dev)
{
   struct panvk_physical_device *pdev =
      vk_zalloc(&ctx->instance->vk.alloc, sizeof(*pdev), 8,
                VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);

   CHECK(pdev != NULL, "device: out of memory for the physical device");
   if (pdev == NULL) {
      pan_kmod_dev_destroy(kmod_dev);
      return false;
   }

   pdev->kmod.dev = kmod_dev;
   pdev->wddm_adapter_luid = pan_wddm_kmod_dev_get_luid64(kmod_dev);
   pdev->skip_disk_cache = true;

   VkResult result = panvk_physical_device_init(pdev, ctx->instance, NULL);
   CHECK(result == VK_SUCCESS,
         "device: panvk_physical_device_init on the offline kmod device "
         "returned VkResult %d",
         result);
   if (result != VK_SUCCESS) {
      vk_free(&ctx->instance->vk.alloc, pdev);
      return false;
   }
   ctx->pdev = pdev;
   return true;
}

static bool
oc_logical_device_create(struct oc_ctx *ctx)
{
   const struct vk_features *sf = &ctx->pdev->vk.supported_features;
   const struct vk_device_extension_table *se =
      &ctx->pdev->vk.supported_extensions;
   struct oc_caps *c = &ctx->caps;

   c->exec_props = se->KHR_pipeline_executable_properties &&
                   sf->pipelineExecutableInfo;
   c->dyn_render = sf->dynamicRendering;
   c->geometry = sf->geometryShader;
   c->mesh = se->EXT_mesh_shader && sf->meshShader;
   c->accel = se->KHR_acceleration_structure &&
              se->KHR_deferred_host_operations &&
              sf->accelerationStructure && sf->bufferDeviceAddress;
   c->rt_pipeline = c->accel && se->KHR_ray_tracing_pipeline &&
                    sf->rayTracingPipeline;
   c->ray_query = c->accel && se->KHR_ray_query && sf->rayQuery;

   VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR exec_props = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR,
      .pipelineExecutableInfo = VK_TRUE,
   };
   VkPhysicalDeviceMeshShaderFeaturesEXT mesh = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT,
      .meshShader = VK_TRUE,
   };
   VkPhysicalDeviceAccelerationStructureFeaturesKHR accel = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
      .accelerationStructure = VK_TRUE,
   };
   VkPhysicalDeviceRayTracingPipelineFeaturesKHR rt_pipeline = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR,
      .rayTracingPipeline = VK_TRUE,
   };
   VkPhysicalDeviceRayQueryFeaturesKHR ray_query = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
      .rayQuery = VK_TRUE,
   };
   VkPhysicalDeviceVulkan12Features vk12 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
      .bufferDeviceAddress = c->accel,
   };
   VkPhysicalDeviceVulkan13Features vk13 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
      .dynamicRendering = c->dyn_render,
   };
   VkPhysicalDeviceFeatures2 features2 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
      .features = {
         .geometryShader = c->geometry,
      },
   };
   const char *extensions[8];
   uint32_t ext_count = 0;
   void **tail = &vk13.pNext;

   features2.pNext = &vk12;
   vk12.pNext = &vk13;
   if (c->exec_props) {
      extensions[ext_count++] =
         VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME;
      *tail = &exec_props;
      tail = &exec_props.pNext;
   }
   if (c->mesh) {
      extensions[ext_count++] = VK_EXT_MESH_SHADER_EXTENSION_NAME;
      *tail = &mesh;
      tail = &mesh.pNext;
   }
   if (c->accel) {
      extensions[ext_count++] = VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME;
      extensions[ext_count++] = VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME;
      *tail = &accel;
      tail = &accel.pNext;
   }
   if (c->rt_pipeline) {
      extensions[ext_count++] = VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME;
      *tail = &rt_pipeline;
      tail = &rt_pipeline.pNext;
   }
   if (c->ray_query) {
      extensions[ext_count++] = VK_KHR_RAY_QUERY_EXTENSION_NAME;
      *tail = &ray_query;
      tail = &ray_query.pNext;
   }
   assert(ext_count <= ARRAY_SIZE(extensions));

   /* 0 个队列：只建管线，不录命令也不提交（与 D3D12 内部逻辑设备同一写法）。 */
   const VkDeviceCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext = &features2,
      .enabledExtensionCount = ext_count,
      .ppEnabledExtensionNames = ext_count > 0 ? extensions : NULL,
   };
   VkResult result =
      panvk_CreateDevice(panvk_physical_device_to_handle(ctx->pdev),
                         &create_info, NULL, &ctx->device);

   CHECK(result == VK_SUCCESS,
         "device: vkCreateDevice on %s (%u extension(s)) returned VkResult %d",
         ctx->pdev->name, ext_count, result);
   if (result != VK_SUCCESS) {
      ctx->device = VK_NULL_HANDLE;
      return false;
   }
   ctx->vk = &panvk_device_from_handle(ctx->device)->vk.dispatch_table;

   printf("info device: %s, gpu id 0x%08x, executable properties %d, dynamic "
          "rendering %d, geometry %d, mesh %d, acceleration structure %d, ray "
          "tracing pipeline %d, ray query %d\n",
          ctx->pdev->name, (unsigned)ctx->pdev->kmod.dev->props.gpu_id,
          c->exec_props, c->dyn_render, c->geometry, c->mesh, c->accel,
          c->rt_pipeline, c->ray_query);
   return true;
}

static bool
oc_device_create(struct oc_ctx *ctx)
{
   ctx->xport = pan_wddm_offline_xport_create(NULL);
   CHECK(ctx->xport != NULL, "device: pan_wddm_offline_xport_create failed");
   if (ctx->xport == NULL)
      return false;

   /* 表是离线传输私有结构的第一个成员，xctx 也传它（pan_wddm_offline.h）。 */
   struct pan_kmod_dev *kmod_dev = pan_wddm_kmod_dev_create_with_xport(
      ctx->xport, ctx->xport, 0, 0, 0, 0, &oc_kmod_allocator);
   CHECK(kmod_dev != NULL,
         "device: pan_wddm_kmod_dev_create_with_xport on the offline "
         "transport returned NULL");
   if (kmod_dev == NULL)
      return false;

   return oc_instance_create(ctx) &&
          oc_physical_device_create(ctx, kmod_dev) &&
          oc_logical_device_create(ctx);
}

/* 按建立的逆序拆，最后核对离线传输上没有未归还的分配：逻辑设备、物理设备（连同
 * kmod 设备）拆完之后，主机内存应全部收回。 */
static void
oc_device_destroy(struct oc_ctx *ctx)
{
   if (ctx->device != VK_NULL_HANDLE)
      panvk_DestroyDevice(ctx->device, NULL);
   if (ctx->pdev != NULL) {
      panvk_physical_device_finish(ctx->pdev);
      vk_free(&ctx->instance->vk.alloc, ctx->pdev);
   }
   if (ctx->instance != NULL)
      panvk_DestroyInstance(panvk_instance_to_handle(ctx->instance), NULL);

   if (ctx->xport != NULL) {
      struct pan_wddm_offline_stats stats = {0};

      pan_wddm_offline_counts(ctx->xport, &stats);
      printf("info offline transport: %u allocation(s), %u outstanding after "
             "teardown, %u submission(s)\n",
             stats.allocations, stats.outstanding_allocations,
             stats.submissions);
      if (ctx->device != VK_NULL_HANDLE) {
         CHECK(stats.outstanding_allocations == 0,
               "device: %u allocation(s) on the offline transport were not "
               "returned after the device was destroyed",
               stats.outstanding_allocations);
      }
      pan_wddm_offline_xport_destroy(ctx->xport);
   }
}

/* ---- 能力判定 -------------------------------------------------------------- */

/* 返回这条管线缺的第一项能力的说明，全具备时返回 NULL。 */
static const char *
oc_missing_cap(const struct oc_ctx *ctx, const struct oc_pipeline *p)
{
   const struct oc_caps *c = &ctx->caps;

   switch (p->kind) {
   case OC_COMPUTE:
      if (!c->exec_props)
         return "VK_KHR_pipeline_executable_properties (pipelineExecutableInfo)";
      return NULL;
   case OC_GRAPHICS:
      if (!c->exec_props)
         return "VK_KHR_pipeline_executable_properties (pipelineExecutableInfo)";
      if (!c->dyn_render)
         return "dynamicRendering";
      if (p->needs_geometry && !c->geometry)
         return "geometryShader";
      if (p->needs_ray_query && !c->ray_query)
         return "VK_KHR_ray_query (rayQuery)";
      return NULL;
   case OC_MESH:
      if (!c->exec_props)
         return "VK_KHR_pipeline_executable_properties (pipelineExecutableInfo)";
      if (!c->dyn_render)
         return "dynamicRendering";
      if (!c->mesh)
         return "VK_EXT_mesh_shader (meshShader)";
      return NULL;
   case OC_RAYTRACING:
      if (!c->accel)
         return "VK_KHR_acceleration_structure, "
                "VK_KHR_deferred_host_operations, accelerationStructure and "
                "bufferDeviceAddress";
      if (!c->rt_pipeline)
         return "VK_KHR_ray_tracing_pipeline (rayTracingPipeline)";
      if (!c->ray_query)
         return "VK_KHR_ray_query (rayQuery; dxc declares the RayQueryKHR "
                "capability in the library)";
      return NULL;
   default:
      return "an unknown pipeline kind";
   }
}

/* ---- 编译结果核对 ---------------------------------------------------------- */

/* 一个可执行体的统计里取指令数与代码字节数；没有这两项时取 0。 */
struct oc_exec_size {
   uint64_t instrs;
   uint64_t code_size;
};

static void
oc_stats_size(const VkPipelineExecutableStatisticKHR *stats, uint32_t count,
              struct oc_exec_size *out)
{
   out->instrs = 0;
   out->code_size = 0;
   for (uint32_t i = 0; i < count; i++) {
      if (stats[i].format != VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR)
         continue;
      if (strcmp(stats[i].name, "Instructions") == 0)
         out->instrs = stats[i].value.u64;
      else if (strcmp(stats[i].name, "Code size") == 0)
         out->code_size = stats[i].value.u64;
   }
}

#define OC_MAX_EXECUTABLES 16
#define OC_MAX_STATS       32

/* 非光追管线：经 vkGetPipelineExecutable*KHR 取每个可执行体的统计。每个阶段至少
 * 要有一个指令数与代码字节数都大于 0 的可执行体；可执行体逐个打印 info。 */
static bool
oc_check_pipeline_binaries(struct oc_ctx *ctx, const struct oc_pipeline *p,
                           VkPipeline pipeline)
{
   VkPipelineExecutablePropertiesKHR props[OC_MAX_EXECUTABLES];
   const VkPipelineInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR,
      .pipeline = pipeline,
   };
   uint32_t count = 0;
   VkShaderStageFlags nonempty = 0;
   VkResult result;
   bool ok = true;

   result = ctx->vk->GetPipelineExecutablePropertiesKHR(ctx->device, &info,
                                                        &count, NULL);
   CHECK(result == VK_SUCCESS && count > 0 && count <= OC_MAX_EXECUTABLES,
         "%s: vkGetPipelineExecutablePropertiesKHR returned VkResult %d with "
         "%u executable(s) (want 1 to %u)",
         p->name, result, count, (unsigned)OC_MAX_EXECUTABLES);
   if (result != VK_SUCCESS || count == 0 || count > OC_MAX_EXECUTABLES)
      return false;

   for (uint32_t i = 0; i < count; i++) {
      props[i] = (VkPipelineExecutablePropertiesKHR){
         .sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR,
      };
   }
   result = ctx->vk->GetPipelineExecutablePropertiesKHR(ctx->device, &info,
                                                        &count, props);
   CHECK(result == VK_SUCCESS,
         "%s: vkGetPipelineExecutablePropertiesKHR (fill) returned VkResult %d",
         p->name, result);
   if (result != VK_SUCCESS)
      return false;

   for (uint32_t i = 0; i < count; i++) {
      VkPipelineExecutableStatisticKHR stats[OC_MAX_STATS];
      const VkPipelineExecutableInfoKHR exec_info = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR,
         .pipeline = pipeline,
         .executableIndex = i,
      };
      uint32_t stat_count = OC_MAX_STATS;
      struct oc_exec_size size;

      for (uint32_t s = 0; s < OC_MAX_STATS; s++) {
         stats[s] = (VkPipelineExecutableStatisticKHR){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR,
         };
      }
      result = ctx->vk->GetPipelineExecutableStatisticsKHR(
         ctx->device, &exec_info, &stat_count, stats);
      CHECK(result == VK_SUCCESS || result == VK_INCOMPLETE,
            "%s: vkGetPipelineExecutableStatisticsKHR for executable %u (%s) "
            "returned VkResult %d",
            p->name, i, props[i].name, result);
      if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
         ok = false;
         continue;
      }

      oc_stats_size(stats, stat_count, &size);
      printf("info %s executable %u \"%s\" (stages 0x%x): %" PRIu64
             " instruction(s), %" PRIu64 " byte(s)\n",
             p->name, i, props[i].name, (unsigned)props[i].stages, size.instrs,
             size.code_size);
      if (size.instrs > 0 && size.code_size > 0)
         nonempty |= props[i].stages;
   }

   for (uint32_t s = 0; s < p->stage_count; s++) {
      CHECK((nonempty & p->stages[s].stage) != 0,
            "%s: stage 0x%x (entry %s) has no executable with a non-empty "
            "binary",
            p->name, (unsigned)p->stages[s].stage, p->stages[s].entry);
      if ((nonempty & p->stages[s].stage) == 0)
         ok = false;
   }
   return ok;
}

/* 光追管线：PanVK 把整条管线编成一个计算着色器（panvk_rt_pipeline.h 的 shader），
 * 管线对象的可执行体查询回答 0 个，因此直接问这个着色器的 vk_shader_ops。至少要
 * 有一个指令数与代码字节数都大于 0 的可执行体。 */
static bool
oc_check_rt_binary(struct oc_ctx *ctx, const struct oc_pipeline *p,
                   VkPipeline pipeline)
{
   struct panvk_device *dev = panvk_device_from_handle(ctx->device);
   struct panvk_rt_pipeline *rt = panvk_rt_pipeline_from_handle(pipeline);
   VkPipelineExecutablePropertiesKHR props[OC_MAX_EXECUTABLES];
   uint32_t count = OC_MAX_EXECUTABLES;
   bool nonempty = false;
   VkResult result;

   CHECK(rt->shader != NULL,
         "%s: the ray tracing pipeline has no compiled shader", p->name);
   if (rt->shader == NULL)
      return false;

   struct vk_shader *shader = &rt->shader->vk;

   for (uint32_t i = 0; i < OC_MAX_EXECUTABLES; i++) {
      props[i] = (VkPipelineExecutablePropertiesKHR){
         .sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR,
      };
   }
   result =
      shader->ops->get_executable_properties(&dev->vk, shader, &count, props);
   CHECK(result == VK_SUCCESS && count > 0,
         "%s: get_executable_properties on the pipeline shader returned "
         "VkResult %d with %u executable(s)",
         p->name, result, count);
   if (result != VK_SUCCESS || count == 0)
      return false;

   for (uint32_t i = 0; i < count; i++) {
      VkPipelineExecutableStatisticKHR stats[OC_MAX_STATS];
      uint32_t stat_count = OC_MAX_STATS;
      struct oc_exec_size size;

      for (uint32_t s = 0; s < OC_MAX_STATS; s++) {
         stats[s] = (VkPipelineExecutableStatisticKHR){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR,
         };
      }
      result = shader->ops->get_executable_statistics(&dev->vk, shader, i,
                                                      &stat_count, stats);
      CHECK(result == VK_SUCCESS || result == VK_INCOMPLETE,
            "%s: get_executable_statistics for executable %u returned "
            "VkResult %d",
            p->name, i, result);
      if (result != VK_SUCCESS && result != VK_INCOMPLETE)
         continue;

      oc_stats_size(stats, stat_count, &size);
      printf("info %s executable %u \"%s\" (%s path, %u stage(s), %u "
             "group(s)): %" PRIu64 " instruction(s), %" PRIu64 " byte(s)\n",
             p->name, i, props[i].name,
             rt->stack_capacity > 0 ? "loop" : "monolithic", rt->stage_count,
             rt->group_count, size.instrs, size.code_size);
      if (size.instrs > 0 && size.code_size > 0)
         nonempty = true;
   }

   CHECK(nonempty, "%s: the pipeline shader has no non-empty executable",
         p->name);
   return nonempty;
}

/* ---- 建管线 ---------------------------------------------------------------- */

static VkResult
oc_create_compute(struct oc_ctx *ctx, const struct oc_pipeline *p,
                  const VkPipelineShaderStageCreateInfo *stages,
                  VkPipelineLayout layout, VkPipeline *out)
{
   (void)p;
   const VkComputePipelineCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR,
      .stage = stages[0],
      .layout = layout,
   };
   return ctx->vk->CreateComputePipelines(ctx->device, VK_NULL_HANDLE, 1, &info,
                                          NULL, out);
}

/* 图形与网格管线：动态渲染（一个 RGBA8 颜色附件），视口与裁剪是动态状态，其余
 * 取常见值。网格管线没有顶点输入与图元装配。 */
static VkResult
oc_create_graphics(struct oc_ctx *ctx, const struct oc_pipeline *p,
                   const VkPipelineShaderStageCreateInfo *stages,
                   VkPipelineLayout layout, VkPipeline *out)
{
   const bool mesh = p->kind == OC_MESH;
   VkVertexInputAttributeDescription attrs[OC_MAX_ATTRS];
   const VkFormat color_format = VK_FORMAT_R8G8B8A8_UNORM;

   for (uint32_t i = 0; i < p->attr_count; i++) {
      attrs[i] = (VkVertexInputAttributeDescription){
         .location = p->attrs[i].location,
         .binding = 0,
         .format = p->attrs[i].format,
         .offset = p->attrs[i].offset,
      };
   }

   const VkVertexInputBindingDescription vb = {
      .binding = 0,
      .stride = p->vertex_stride,
      .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
   };
   const VkPipelineVertexInputStateCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
      .vertexBindingDescriptionCount = p->attr_count > 0 ? 1 : 0,
      .pVertexBindingDescriptions = &vb,
      .vertexAttributeDescriptionCount = p->attr_count,
      .pVertexAttributeDescriptions = attrs,
   };
   const VkPipelineInputAssemblyStateCreateInfo ia = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = p->topology,
   };
   const VkPipelineViewportStateCreateInfo vp = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .scissorCount = 1,
   };
   const VkPipelineRasterizationStateCreateInfo rs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode = VK_CULL_MODE_NONE,
      .frontFace = VK_FRONT_FACE_CLOCKWISE,
      .lineWidth = 1.0f,
   };
   const VkPipelineMultisampleStateCreateInfo ms = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   };
   const VkPipelineColorBlendAttachmentState cba = {
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
   };
   const VkPipelineColorBlendStateCreateInfo cb = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &cba,
   };
   const VkDynamicState dyn_states[] = {
      VK_DYNAMIC_STATE_VIEWPORT,
      VK_DYNAMIC_STATE_SCISSOR,
   };
   const VkPipelineDynamicStateCreateInfo dyn = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount = ARRAY_SIZE(dyn_states),
      .pDynamicStates = dyn_states,
   };
   const VkPipelineRenderingCreateInfo rendering = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
      .colorAttachmentCount = 1,
      .pColorAttachmentFormats = &color_format,
   };
   const VkGraphicsPipelineCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .pNext = &rendering,
      .flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR,
      .stageCount = p->stage_count,
      .pStages = stages,
      .pVertexInputState = mesh ? NULL : &vi,
      .pInputAssemblyState = mesh ? NULL : &ia,
      .pViewportState = &vp,
      .pRasterizationState = &rs,
      .pMultisampleState = &ms,
      .pColorBlendState = &cb,
      .pDynamicState = &dyn,
      .layout = layout,
   };
   return ctx->vk->CreateGraphicsPipelines(ctx->device, VK_NULL_HANDLE, 1,
                                           &info, NULL, out);
}

/* 光追管线：组表照样本（D3D12RaytracingHelloWorld 的 CreateRaytracingPipelineStateObject）：
 * 光线生成与未命中各一个通用组，最近命中一个三角形命中组；递归深度 1。 */
static VkResult
oc_create_raytracing(struct oc_ctx *ctx, const struct oc_pipeline *p,
                     const VkPipelineShaderStageCreateInfo *stages,
                     VkPipelineLayout layout, VkPipeline *out)
{
   VkRayTracingShaderGroupCreateInfoKHR groups[OC_MAX_STAGES];

   for (uint32_t i = 0; i < p->stage_count; i++) {
      const bool hit = p->stages[i].stage == VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR;

      groups[i] = (VkRayTracingShaderGroupCreateInfoKHR){
         .sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR,
         .type = hit ? VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR
                     : VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR,
         .generalShader = hit ? VK_SHADER_UNUSED_KHR : i,
         .closestHitShader = hit ? i : VK_SHADER_UNUSED_KHR,
         .anyHitShader = VK_SHADER_UNUSED_KHR,
         .intersectionShader = VK_SHADER_UNUSED_KHR,
      };
   }

   const VkRayTracingPipelineCreateInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR,
      .flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR,
      .stageCount = p->stage_count,
      .pStages = stages,
      .groupCount = p->stage_count,
      .pGroups = groups,
      .maxPipelineRayRecursionDepth = 1,
      .layout = layout,
   };
   return ctx->vk->CreateRayTracingPipelinesKHR(ctx->device, VK_NULL_HANDLE,
                                                VK_NULL_HANDLE, 1, &info, NULL,
                                                out);
}

static const char *
oc_create_entry_name(enum oc_kind kind)
{
   switch (kind) {
   case OC_COMPUTE:
      return "vkCreateComputePipelines";
   case OC_RAYTRACING:
      return "vkCreateRayTracingPipelinesKHR";
   default:
      return "vkCreateGraphicsPipelines";
   }
}

static void
oc_run_pipeline(struct oc_ctx *ctx, const struct oc_pipeline *p)
{
   VkShaderModule modules[OC_MAX_STAGES] = {VK_NULL_HANDLE};
   VkPipelineShaderStageCreateInfo stages[OC_MAX_STAGES];
   VkDescriptorSetLayoutBinding bindings[OC_MAX_BINDINGS];
   VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
   VkPipelineLayout layout = VK_NULL_HANDLE;
   VkPipeline pipeline = VK_NULL_HANDLE;
   VkShaderStageFlags all_stages = 0;
   const unsigned failures_before = failures;
   VkResult result;

   /* 离线设备的参数固定，四类管线要的能力都应报出：缺一项说明能力被误关，计为失败，
    * 不记成跳过。 */
   const char *missing = oc_missing_cap(ctx, p);
   CHECK(missing == NULL,
         "%s (%s pipeline, %s): unsupported, stage 0x%x (entry %s) needs %s, "
         "which the physical device %s does not report; the pipeline was not "
         "created",
         p->name, oc_kind_names[p->kind], p->source,
         (unsigned)p->stages[p->stage_count - 1].stage,
         p->stages[p->stage_count - 1].entry, missing, ctx->pdev->name);
   if (missing != NULL)
      return;

   for (uint32_t i = 0; i < p->stage_count; i++) {
      const VkShaderModuleCreateInfo module_info = {
         .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
         .codeSize = (size_t)p->stages[i].words * sizeof(uint32_t),
         .pCode = p->stages[i].code,
      };

      result = ctx->vk->CreateShaderModule(ctx->device, &module_info, NULL,
                                           &modules[i]);
      CHECK(result == VK_SUCCESS,
            "%s: vkCreateShaderModule for stage 0x%x (entry %s, %u words) "
            "returned VkResult %d",
            p->name, (unsigned)p->stages[i].stage, p->stages[i].entry,
            p->stages[i].words, result);
      if (result != VK_SUCCESS)
         goto out;

      stages[i] = (VkPipelineShaderStageCreateInfo){
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = p->stages[i].stage,
         .module = modules[i],
         .pName = p->stages[i].entry,
      };
      all_stages |= p->stages[i].stage;
   }

   for (uint32_t i = 0; i < p->binding_count; i++) {
      bindings[i] = (VkDescriptorSetLayoutBinding){
         .binding = p->bindings[i].binding,
         .descriptorType = p->bindings[i].type,
         .descriptorCount = 1,
         .stageFlags = all_stages,
      };
   }
   const VkDescriptorSetLayoutCreateInfo set_info = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = p->binding_count,
      .pBindings = bindings,
   };
   result = ctx->vk->CreateDescriptorSetLayout(ctx->device, &set_info, NULL,
                                               &set_layout);
   CHECK(result == VK_SUCCESS,
         "%s: vkCreateDescriptorSetLayout (%u binding(s)) returned VkResult %d",
         p->name, p->binding_count, result);
   if (result != VK_SUCCESS)
      goto out;

   const VkPushConstantRange push_range = {
      .stageFlags = all_stages,
      .offset = 0,
      .size = p->push_size,
   };
   const VkPipelineLayoutCreateInfo layout_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &set_layout,
      .pushConstantRangeCount = p->push_size > 0 ? 1 : 0,
      .pPushConstantRanges = p->push_size > 0 ? &push_range : NULL,
   };
   result =
      ctx->vk->CreatePipelineLayout(ctx->device, &layout_info, NULL, &layout);
   CHECK(result == VK_SUCCESS, "%s: vkCreatePipelineLayout returned VkResult %d",
         p->name, result);
   if (result != VK_SUCCESS)
      goto out;

   switch (p->kind) {
   case OC_COMPUTE:
      result = oc_create_compute(ctx, p, stages, layout, &pipeline);
      break;
   case OC_RAYTRACING:
      result = oc_create_raytracing(ctx, p, stages, layout, &pipeline);
      break;
   default:
      result = oc_create_graphics(ctx, p, stages, layout, &pipeline);
      break;
   }
   CHECK(result == VK_SUCCESS && pipeline != VK_NULL_HANDLE,
         "%s: %s (%u stage(s), source %s) returned VkResult %d; the driver "
         "log above gives the reason",
         p->name, oc_create_entry_name(p->kind), p->stage_count, p->source,
         result);
   if (result != VK_SUCCESS || pipeline == VK_NULL_HANDLE)
      goto out;

   if (p->kind == OC_RAYTRACING)
      oc_check_rt_binary(ctx, p, pipeline);
   else
      oc_check_pipeline_binaries(ctx, p, pipeline);

out:
   if (pipeline != VK_NULL_HANDLE)
      ctx->vk->DestroyPipeline(ctx->device, pipeline, NULL);
   if (layout != VK_NULL_HANDLE)
      ctx->vk->DestroyPipelineLayout(ctx->device, layout, NULL);
   if (set_layout != VK_NULL_HANDLE)
      ctx->vk->DestroyDescriptorSetLayout(ctx->device, set_layout, NULL);
   for (uint32_t i = 0; i < p->stage_count; i++) {
      if (modules[i] != VK_NULL_HANDLE)
         ctx->vk->DestroyShaderModule(ctx->device, modules[i], NULL);
   }

   if (failures == failures_before) {
      printf("ok %s (%s pipeline, %u stage(s), %s)\n", p->name,
             oc_kind_names[p->kind], p->stage_count, p->source);
      ctx->ok++;
   }
}

int
main(int argc, char **argv)
{
   struct oc_ctx ctx = {0};
   int only = -1;

   if (argc > 2) {
      printf("usage: panvk_offline_compile_test [compute|graphics|mesh|"
             "raytracing]\n");
      return 1;
   }
   if (argc == 2) {
      for (int k = 0; k < OC_KIND_COUNT; k++) {
         if (strcmp(argv[1], oc_kind_names[k]) == 0)
            only = k;
      }
      if (only < 0) {
         printf("FAIL unknown pipeline kind '%s' (want compute, graphics, mesh "
                "or raytracing)\n",
                argv[1]);
         return 1;
      }
   }

#ifdef NDEBUG
   printf("info this build defines NDEBUG: assertions are compiled out, only "
          "the return values and the binary sizes are checked\n");
#endif

   if (oc_device_create(&ctx)) {
      for (uint32_t i = 0; i < ARRAY_SIZE(oc_pipelines); i++) {
         if (only >= 0 && oc_pipelines[i].kind != (enum oc_kind)only)
            continue;
         oc_run_pipeline(&ctx, &oc_pipelines[i]);
      }
   }
   oc_device_destroy(&ctx);

   printf("offline-compile%s%s: %u ok, %u failure(s)\n", only >= 0 ? " " : "",
          only >= 0 ? oc_kind_names[only] : "", ctx.ok, failures);
   return failures > 0 ? 1 : 0;
}
