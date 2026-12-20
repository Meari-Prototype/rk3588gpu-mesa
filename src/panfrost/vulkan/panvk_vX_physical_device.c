/*
 * Copyright © 2021 Collabora Ltd.
 *
 * Derived from tu_device.c which is:
 * Copyright © 2016 Red Hat.
 * Copyright © 2016 Bas Nieuwenhuizen
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

/* rk3588gpu-win：Windows 上没有 fd 共享、dma-buf、DRM 设备号、sysmacros；稀疏绑定要 VM_BIND ASYNC，第一版驱动不支持。
 * 这些扩展/特性在 Windows 下关掉。 */
#ifdef _WIN32
#define PANVK_WIN32 1
#else
#define PANVK_WIN32 0
#include <sys/sysmacros.h>
#endif

#include <string.h>

#include "git_sha1.h"

#include "util/os_misc.h"
#include "util/u_call_once.h"

#include "vk_android.h"
#include "vk_device.h"
#include "vk_limits.h"
#include "vk_shader_module.h"

#include "panvk_instance.h"
#include "panvk_buffer.h"
#include "panvk_cmat_switch.h"
#include "panvk_cmd_draw.h"
#include "panvk_descriptor_set_layout.h"
#include "panvk_device.h"
#include "panvk_lvout.h"
#include "panvk_mesh_caps.h"
#include "panvk_physical_device.h"
#include "panvk_rt_groups.h"
#include "panvk_rt_tuning.h"
#include "panvk_sample_locations.h"
#include "panvk_shader_compile_env.h"
#include "panvk_video_rules.h"
#include "panvk_wsi.h"

#include "pan_format.h"
#include "pan_props.h"
/* 驱动 UUID 的串与取法（与 OpenCL 一侧共用那一份） */
#include "lib/pan_driver_uuid.h"

#ifdef PAN_WDDM
/* 稀疏对象各占一段自己的 GPU 地址预留，报出稀疏前查传输层有没有预留入口 */
#include "lib/kmod/pan_wddm_kmod.h"
/* 键控互斥按硬件调度的状态决定报不报 */
#include "lib/kmod/pan_wddm_fence.h"
/* 稀疏能力的判定与"页表更新由谁排序"，与逻辑设备一侧共用 */
#include "panvk_sparse.h"
#include "panvk_sparse_ops.h"
#endif

/* rk3588gpu-win：RK_VK_RT 开关的判定纯函数，实现在
 * panvk_nir_lower_ray_queries.c */
bool
panvk_rt_switch_from_text(const char *text);

/* We reserve one ubo for push constant, one for sysvals and one per-set for the
 * descriptor metadata  */
#define RESERVED_UBO_COUNT                   6
#define MAX_INLINE_UNIFORM_BLOCK_DESCRIPTORS (32 - RESERVED_UBO_COUNT)

/* 细分限值。生成级别与补丁大小取 Asahi 的 hk（src/asahi/vulkan/
 * hk_physical_device.c:715-722），也就是 Vulkan 要求的最低值 64 与 32；控制点
 * 分量的限值同样照 hk。输出分量用本驱动的 maxVertexOutputComponents（128），
 * 不用 hk 的 116。Vulkan 对八项的最低要求分别是 64、32、64、64、120、2048、
 * 64、64 [网页: https://docs.vulkan.org/spec/latest/chapters/limits.html]。 */
#define PANVK_MAX_TESS_GENERATION_LEVEL 64
#define PANVK_MAX_TESS_PATCH_SIZE 32
#define PANVK_MAX_TESS_CTRL_PER_VERTEX_COMPONENTS 128
#define PANVK_MAX_TESS_CTRL_PER_PATCH_COMPONENTS 120
#define PANVK_MAX_TESS_CTRL_TOTAL_COMPONENTS 4216
#define PANVK_MAX_TESS_OUTPUT_COMPONENTS 128

/* rk3588gpu-win：几何着色器与变换反馈的总开关。第一条命令：
 * RK_VK_GS=0 关闭，其余（含不设）打开；只有 v10 报这些能力。
 *
 * 建物理设备时读一次，进程内复用：get_physical_device_extensions 先调，
 * get_physical_device_features 与 properties 随后调。日志只写一行。 */
static bool gs_enabled;

static void
panvk_gs_enabled_init(void)
{
   const char *env = os_get_option("RK_VK_GS");
   const bool off = env != NULL && strcmp(env, "0") == 0;

   gs_enabled = PAN_ARCH == 10 && !off;

   mesa_logi("panvk: geometry shader support %s (v%u, RK_VK_GS=%s); "
             "geometryShader, shaderTessellationAndGeometryPointSize, "
             "VK_EXT_transform_feedback, VK_EXT_primitives_generated_query, "
             "pipelineStatisticsQuery, "
             "shaderOutputLayer, shaderOutputViewportIndex, "
             "VK_EXT_shader_viewport_index_layer, fragmentShaderBarycentric "
             "and VK_KHR_fragment_shader_barycentric follow this switch; so do "
             "the "
             "multi viewport capabilities "
             "(multiViewport, maxViewports and viewportSubPixelBits), "
             "the clip/cull distance features and limits "
             "(shaderClipDistance, shaderCullDistance, maxClipDistances, "
             "maxCullDistances, maxCombinedClipAndCullDistances), "
             "the polygon mode feature fillModeNonSolid, "
             "and vertexPipelineStoresAndAtomics",
             gs_enabled ? "enabled"
                        : (PAN_ARCH == 10 ? "disabled" : "not supported"),
             PAN_ARCH, env != NULL ? env : "unset");

   /* 细分能力与限值随同一个开关：关掉时全是 0，应用据此看不到细分。上板时
    * 这一行能直接核对报出的八项。 */
   mesa_logi("panvk: tessellation shader support %s (v%u); "
             "tessellationShader=%u, extendedDynamicState2PatchControlPoints=%u, "
             "maxTessellationGenerationLevel=%u, maxTessellationPatchSize=%u, "
             "maxTessellationControlPerVertexInputComponents=%u, "
             "maxTessellationControlPerVertexOutputComponents=%u, "
             "maxTessellationControlPerPatchOutputComponents=%u, "
             "maxTessellationControlTotalOutputComponents=%u, "
             "maxTessellationEvaluationInputComponents=%u, "
             "maxTessellationEvaluationOutputComponents=%u",
             gs_enabled ? "enabled"
                        : (PAN_ARCH == 10 ? "disabled" : "not supported"),
             PAN_ARCH, gs_enabled, gs_enabled,
             gs_enabled ? PANVK_MAX_TESS_GENERATION_LEVEL : 0,
             gs_enabled ? PANVK_MAX_TESS_PATCH_SIZE : 0,
             gs_enabled ? PANVK_MAX_TESS_CTRL_PER_VERTEX_COMPONENTS : 0,
             gs_enabled ? PANVK_MAX_TESS_CTRL_PER_VERTEX_COMPONENTS : 0,
             gs_enabled ? PANVK_MAX_TESS_CTRL_PER_PATCH_COMPONENTS : 0,
             gs_enabled ? PANVK_MAX_TESS_CTRL_TOTAL_COMPONENTS : 0,
             gs_enabled ? PANVK_MAX_TESS_CTRL_PER_VERTEX_COMPONENTS : 0,
             gs_enabled ? PANVK_MAX_TESS_OUTPUT_COMPONENTS : 0);
}

static bool
panvk_has_geometry_shaders(void)
{
   static util_once_flag once = UTIL_ONCE_FLAG_INIT;

   util_call_once(&once, panvk_gs_enabled_init);
   return gs_enabled;
}

/* rk3588gpu-win：加速结构、光线查询与光追管线的总开关。第一条命令：
 * RK_VK_RT=0 关闭，其余（含不设）打开；只有 v10 报这组能力。层级 1.2 的两项
 * （VK_EXT_opacity_micromap 与 VK_EXT_ray_tracing_invocation_reorder）随后者
 * 一起报出，没有自己的开关。取值的判定抽成
 * 纯函数 panvk_rt_switch_from_text（panvk_nir_lower_ray_queries.c，五个输入的
 * 核对在单测 panvk_rt_switch_test 里），布尔组合（架构与开关）留在这里。
 *
 * 建物理设备时读一次，进程内复用：get_physical_device_extensions 先调，
 * get_physical_device_features 与 properties 随后调。日志只写一行。 */
static bool rt_enabled;

static void
panvk_rt_enabled_init(void)
{
   const char *env = os_get_option("RK_VK_RT");

   rt_enabled = PAN_ARCH >= 10 && panvk_rt_switch_from_text(env);

   mesa_logi("panvk: ray tracing support %s (v%u, RK_VK_RT=%s); "
             "VK_KHR_acceleration_structure, VK_KHR_ray_query, "
             "VK_KHR_deferred_host_operations, "
             "VK_KHR_ray_tracing_maintenance1, VK_KHR_ray_tracing_pipeline, "
             "VK_EXT_pipeline_library_group_handles, "
             "VK_EXT_opacity_micromap and VK_EXT_ray_tracing_invocation_reorder "
             "follow this switch; so do the features accelerationStructure, "
             "rayQuery, descriptorBindingAccelerationStructureUpdateAfterBind, "
             "rayTracingMaintenance1, rayTracingPipeline, "
             "rayTracingPipelineTraceRaysIndirect, rayTraversalPrimitiveCulling, "
             "rayTracingPipelineTraceRaysIndirect2, pipelineLibraryGroupHandles, "
             "micromap and rayTracingInvocationReorder",
             rt_enabled ? "enabled"
                        : (PAN_ARCH >= 10 ? "disabled" : "not supported"),
             PAN_ARCH, env != NULL ? env : "unset");
}

static bool
panvk_has_ray_tracing(void)
{
   static util_once_flag once = UTIL_ONCE_FLAG_INIT;

   util_call_once(&once, panvk_rt_enabled_init);
   return rt_enabled;
}

/* rk3588gpu-win：协作矩阵（VK_KHR_cooperative_matrix）的总开关。取值与架构的
 * 判定抽成纯函数 panvk_cmat_enabled_for_arch（panvk_cmat_switch.h，七个输入与
 * 三个架构的核对在单测 panvk_cmat_switch_test 里）。
 *
 * v10 没有 MMUL 指令，cmat_muladd_pan 由 panvk_nir_lower_cmat_emul.c 降成子组
 * 洗牌加乘加，一条 4×4×4 的 fp16 乘加要二十条左右的指令才顶一条 MMUL：报出
 * VK_KHR_cooperative_matrix 会让 ncnn 与 llama.cpp 从它们自己调好的内核换到这条
 * 更慢的路上（板上 T489 实测），所以 v10 缺省不报，RK_VK_CMAT=1 才报；v11 及
 * 以后有 MMUL，缺省报出，RK_VK_CMAT=0 关闭。属性表、特性表与扩展表三处都读这里
 * 的结论。
 *
 * 建物理设备时读一次，进程内复用：get_physical_device_extensions 先调，
 * get_physical_device_features 与 properties 随后调。日志只写一行。 */
static bool cmat_enabled;

static void
panvk_cmat_enabled_init(void)
{
   const char *env = os_get_option("RK_VK_CMAT");

   cmat_enabled = panvk_cmat_enabled_for_arch(PAN_ARCH, env);

   mesa_logi("panvk: cooperative matrix support %s (v%u, RK_VK_CMAT=%s); %s",
             cmat_enabled ? "enabled"
                          : (PAN_ARCH >= 10 ? "disabled" : "not supported"),
             PAN_ARCH, env != NULL ? env : "unset",
             PAN_ARCH >= 11 ? "MMUL is available"
                            : "MMUL is emulated with subgroup shuffles");
}

static bool
panvk_has_cooperative_matrix(void)
{
   static util_once_flag once = UTIL_ONCE_FLAG_INIT;

   util_call_once(&once, panvk_cmat_enabled_init);
   return cmat_enabled;
}

/* rk3588gpu-win：网格着色器（VK_EXT_mesh_shader）的总开关。判定规则与属性的取值见
 * panvk_mesh_caps.h。缺省打开，RK_VK_MESH=0 关闭。与几何着色器一样，建物理设备时
 * 读一次，进程内复用：get_physical_device_extensions 先调，
 * get_physical_device_features 与 get_physical_device_properties 随后调。日志只写
 * 一行，写出开关的取值、结论与随之报出的四个特性。 */
static bool mesh_enabled;

static void
panvk_mesh_enabled_init(void)
{
   const char *env = os_get_option("RK_VK_MESH");
   const bool has_gs = panvk_has_geometry_shaders();

   mesh_enabled = panvk_mesh_shader_enabled(PAN_ARCH, has_gs, env);

   mesa_logi("panvk: mesh shader support %s (v%u, RK_VK_MESH=%s, "
             "geometry shaders %s); meshShader=%u, taskShader=%u, "
             "multiviewMeshShader=%u, meshShaderQueries=%u, "
             "primitiveFragmentShadingRateMeshShader=0",
             mesh_enabled ? "enabled"
                          : (PAN_ARCH == 10 && has_gs ? "disabled"
                                                     : "not supported"),
             PAN_ARCH, env != NULL ? env : "unset",
             has_gs ? "enabled" : "disabled", mesh_enabled, mesh_enabled,
             mesh_enabled, mesh_enabled);
}

static bool
panvk_has_mesh_shaders(void)
{
   static util_once_flag once = UTIL_ONCE_FLAG_INIT;

   util_call_once(&once, panvk_mesh_enabled_init);
   return mesh_enabled;
}

/* 物理设备报告的 subgroupSupportedStages。属性表与 init_shader_caches 都调这个
 * 函数：init_shader_caches 算 pipelineCacheUUID 与 shaderBinaryUUID 时属性表还没有
 * 填，两处由同一个算式得出同一个值。取值的依据见属性表里 subgroupSupportedStages
 * 一项的注释。 */
/* 两组阶段位写成宏，不写成 const 局部变量：下面的 STATIC_ASSERT 要求常量表达式，
 * 标准 C 里 const 变量不是常量表达式，GCC 不接受。 */
#define PANVK_SUBGROUP_BASE_STAGES                                             \
   (VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT)
#define PANVK_SUBGROUP_GS_CHAIN_STAGES                                         \
   (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |    \
    VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT | VK_SHADER_STAGE_GEOMETRY_BIT)
#define PANVK_SUBGROUP_MESH_STAGES                                             \
   (VK_SHADER_STAGE_MESH_BIT_EXT | VK_SHADER_STAGE_TASK_BIT_EXT)

VkShaderStageFlags
panvk_per_arch(subgroup_supported_stages)(void)
{
   /* 编译环境只用一个字节存阶段位：本函数可能报出的位必须都在这个字节内 */
   STATIC_ASSERT(((PANVK_SUBGROUP_BASE_STAGES | PANVK_SUBGROUP_GS_CHAIN_STAGES |
                   PANVK_SUBGROUP_MESH_STAGES) &
                  ~PANVK_SHADER_COMPILE_ENV_STAGES_MASK) == 0);

   return PANVK_SUBGROUP_BASE_STAGES |
          (panvk_has_geometry_shaders() ? PANVK_SUBGROUP_GS_CHAIN_STAGES : 0) |
          (panvk_has_mesh_shaders() ? PANVK_SUBGROUP_MESH_STAGES : 0);
}

#undef PANVK_SUBGROUP_BASE_STAGES
#undef PANVK_SUBGROUP_GS_CHAIN_STAGES
#undef PANVK_SUBGROUP_MESH_STAGES

/* 视频报不报的一个读数：解码的报告计划（公共层按节点映射、两个开关与 0xE08 给）
 * 叠就绪位 PANVK_VIDEO_CODECS_READY 与 RK_VK_VIDEO 之后哪些解码格式报出，编码按
 * panvk_video_enc_reported_codecs 的同一组门槛（就绪位两位、两个编码开关、VEPU580
 * 节点与 0xE08）算。非 Windows 上没有视频代码，全为 false。扩展、特性与队列族都按
 * 这一个读数报：就绪位全 0 时不报任何视频扩展与特性，驱动行为与没有视频代码的设备
 * 相同。 */
struct panvk_video_reported {
   bool any;
   bool h264;
   bool h265;
   bool vp9;
   bool av1;
   bool enc_any;
   bool enc_h264;
   bool enc_h265;
};

static struct panvk_video_reported
panvk_video_read_reported(const struct panvk_physical_device *device)
{
   struct panvk_video_reported out = {0};

#ifdef _WIN32
   struct panvk_video_report report;
   uint32_t enc_codecs;

   panvk_video_plan(&device->video, PANVK_VIDEO_CODECS_READY, &report);
   out.any = report.reported_count > 0;
   out.h264 = report.rows[PANVK_VIDEO_CODEC_H264].reported;
   out.h265 = report.rows[PANVK_VIDEO_CODEC_H265_MAIN].reported ||
              report.rows[PANVK_VIDEO_CODEC_H265_MAIN10].reported;
   out.vp9 = report.rows[PANVK_VIDEO_CODEC_VP9_PROFILE0].reported ||
             report.rows[PANVK_VIDEO_CODEC_VP9_PROFILE2].reported;
   out.av1 = report.rows[PANVK_VIDEO_CODEC_AV1_MAIN].reported;

   enc_codecs = panvk_video_enc_reported_codecs(&device->video,
                                                PANVK_VIDEO_CODECS_ENC_READY);
   out.enc_any = enc_codecs != 0;
   out.enc_h264 = (enc_codecs & PANVK_VIDEO_CODEC_ENC_H264) != 0;
   out.enc_h265 = (enc_codecs & PANVK_VIDEO_CODEC_ENC_H265) != 0;
#else
   (void)device;
#endif

   return out;
}

#if PANVK_WIN32
/* rk3588gpu-win：Windows 上稀疏绑定、稀疏缓冲与稀疏二维图像驻留、只带
 * VK_QUEUE_SPARSE_BINDING_BIT 的绑定队列族随这一个读数报出。条件依次为：
 *
 *   1. 架构不小于 10（v6、v7 的稀疏绑定没有实现）。
 *   2. RK_VK_SPARSE 不为 0；不设或为其它值时按条件报出。
 *   3. kmod 的传输层有 reserve_gpu_virtual_address 入口：每个稀疏对象要自己的
 *      一段 VidMm 预留，页表更新只能落在这样的段里。运行时没有给
 *      pfnReserveGpuVirtualAddressCb 的回调传输无法创建这段预留。
 *
 * 三项都满足时报出，reason 写页表更新由谁排序：D3D12 前端交入、建在 D3D12
 * 回调传输上的设备由调用方带同步点排序（D3D12 前端的建立与绑定都带同步点，
 * 稀疏缓冲与二维驻留图像都能用；这台设备的 vkQueueBindSparse 没有设备稀疏
 * 上下文，被拒绝），其余设备排在设备稀疏上下文上（第一次用到时建）。判定在
 * panvk_sparse_ops_report，与逻辑设备一侧用同一组条件。
 *
 * 不报时 reason（不为 NULL 时）写第一处不满足的条件，由物理设备初始化处写进
 * 日志。只读设备与环境变量，不写设备状态。其余平台照上游的"架构不小于 10 就
 * 报"，不进本函数。
 */
static bool
panvk_has_sparse_binding(const struct panvk_physical_device *device,
                         char *reason, size_t reason_size)
{
   const enum panvk_sparse_report report = panvk_sparse_ops_report(
      PAN_ARCH, os_get_option("RK_VK_SPARSE"),
      pan_wddm_kmod_dev_has_gpu_va_reserve(device->kmod.dev),
      panvk_sparse_phys_caller_orders_updates(device));

   if (reason) {
      switch (report) {
      case PANVK_SPARSE_REPORT_NO_ARCH:
         snprintf(reason, reason_size, "v%u is below v10", PAN_ARCH);
         break;
      case PANVK_SPARSE_REPORT_NO_ENV:
         snprintf(reason, reason_size, "RK_VK_SPARSE=0");
         break;
      case PANVK_SPARSE_REPORT_NO_RESERVE:
         snprintf(reason, reason_size,
                  "the kmod transport has no reserve_gpu_virtual_address entry");
         break;
      case PANVK_SPARSE_REPORT_CALLER_ORDERS:
         snprintf(reason, reason_size,
                  "page table updates are ordered by the caller with its sync "
                  "points; vkQueueBindSparse has no device sparse context");
         break;
      case PANVK_SPARSE_REPORT_DEVICE_CONTEXT:
         snprintf(reason, reason_size,
                  "page table updates are ordered on the device sparse "
                  "context, built on first use");
         break;
      }
   }

   return panvk_sparse_ops_report_advertised(report);
}

/*
 * VK_KHR_win32_keyed_mutex 报不报。键控互斥的同步对象是旧式栅栏，硬件队列只收
 * 监视栅栏 ；
 * 开发板实测：硬件调度打开时，对它的 CPU 等待与 CPU 信号都返回 0xc000000d，
 * 也排不进硬件队列，因此硬件调度打开时不报这个扩展，不等到提交时才失败。
 * kmod 建设备时已向内核查过硬件调度状态；回调传输建设备时状态未定，按未打开
 * 报，提交路径另有拒绝。不报时写一行原因。
 */
static bool
panvk_has_win32_keyed_mutex(const struct panvk_physical_device *device)
{
   if (!pan_wddm_fence_hw_sch_enabled(device->kmod.dev))
      return true;

   mesa_logi("panvk: VK_KHR_win32_keyed_mutex not advertised: hardware "
             "scheduling is enabled on adapter %016" PRIx64 ", and the keyed "
             "mutex sync object is a legacy fence that hardware queues do not "
             "accept",
             pan_wddm_kmod_dev_get_luid64(device->kmod.dev));
   return false;
}
#endif /* PANVK_WIN32 */

void
panvk_per_arch(get_physical_device_extensions)(
   const struct panvk_physical_device *device,
   struct vk_device_extension_table *ext)
{
   bool has_vk1_1 = PAN_ARCH >= 10;
   bool has_vk1_2 = PAN_ARCH >= 10;
   bool has_gralloc = vk_android_get_ugralloc() != NULL;
   const bool has_gs = panvk_has_geometry_shaders();
   /* rk3588gpu-win：网格着色器（VK_EXT_mesh_shader）。开关规则见 panvk_mesh_caps.h。 */
   const bool has_mesh = panvk_has_mesh_shaders();
   /* 视频解码：按格式报扩展。视频基础的四项随"任一种格式报出"，
    * 每种编码的扩展随它自己的行。 */
   const struct panvk_video_reported video = panvk_video_read_reported(device);
   /* rk3588gpu-win：层号与视口号输出的三项报出项出自同一个判断，与特性那
    * 一侧共用 panvk_lvout.h 的纯函数。扩展这一项不能省：SPIR-V 的
    * ShaderViewportIndexLayerEXT 只由它打开 ，缺了它
    * 应用编出的着色器在 spirv_to_nir 里被拒，开发板建设备资源时崩溃
    * （开发板实测）。 */
   const struct panvk_lvout_caps lvout = panvk_lvout_caps(PAN_ARCH, has_gs);
   /* rk3588gpu-win：加速结构与光线查询一组的开关（判定见
    * panvk_has_ray_tracing）。VK_KHR_pipeline_library 是
    * VK_KHR_acceleration_structure 的依赖（vk.xml），扩展表里已经常报，不随
    * 开关走。光追管线（VK_KHR_ray_tracing_pipeline）随同一
    * 开关报出：它的两个依赖 VK_KHR_spirv_1_4 与 VK_KHR_shader_float_controls
    * 在 v10 及以上都常报（vk.xml 的 depends 一项）。
    * VK_EXT_pipeline_library_group_handles 依赖光追管线与管线库（vk.xml），随光追
    * 管线同一开关报出。 */
   const bool has_rt = panvk_has_ray_tracing();
   /* rk3588gpu-win：协作矩阵的开关（判定见 panvk_has_cooperative_matrix）。v10 起
    * 报出，v10 上 MMUL 由子组洗牌加乘加模拟，v11 及以后用 MMUL。 */
   const bool has_cmat = panvk_has_cooperative_matrix();

   *ext = (struct vk_device_extension_table){
      .KHR_8bit_storage = true,
      .KHR_16bit_storage = true,
      .KHR_shader_atomic_int64 = PAN_ARCH >= 9,
      .KHR_acceleration_structure = has_rt,
      .KHR_bind_memory2 = true,
      .KHR_buffer_device_address = true,
      .KHR_calibrated_timestamps =
         device->kmod.dev->props.gpu_can_query_timestamp,
      .KHR_compute_shader_derivatives = PAN_ARCH >= 10,
      .KHR_cooperative_matrix = has_cmat,
      .KHR_copy_commands2 = true,
      .KHR_copy_memory_indirect = PAN_ARCH >= 10,
      .KHR_create_renderpass2 = true,
      .KHR_deferred_host_operations = has_rt,
      .KHR_dedicated_allocation = true,
      .KHR_descriptor_update_template = true,
      .KHR_depth_clamp_zero_one = true,
      .KHR_depth_stencil_resolve = true,
      .KHR_device_group = true,
      .KHR_draw_indirect_count = PAN_ARCH >= 10,
      .KHR_driver_properties = true,
      .KHR_dynamic_rendering = true,
      .KHR_dynamic_rendering_local_read = true,
      .KHR_external_fence = true,
      .KHR_external_fence_fd = !PANVK_WIN32,
      /* 栅栏的 Win32 句柄（OPAQUE_WIN32）：vk_wddm_sync 的共享栅栏类型只在 Windows
       * 档登记；依赖 VK_KHR_external_fence 与 1.1，与两个 Win32 扩展同一条件 */
      .KHR_external_fence_win32 = PANVK_WIN32 && has_vk1_1,
      .KHR_external_memory = true,
      .KHR_external_memory_fd = !PANVK_WIN32,
      /* rk3588gpu-win：Windows 上按 NT 句柄导入 D3D11 共享纹理。扩展依赖
       * VK_VERSION_1_1，v6、v7 的设备只报 1.0，不挂。 */
      .KHR_external_memory_win32 = PANVK_WIN32 && has_vk1_1,
      .KHR_external_semaphore = true,
      .KHR_external_semaphore_fd = !PANVK_WIN32,
      /* 时间线信号量的 Win32 句柄（OPAQUE_WIN32 与 D3D12_FENCE）：vk_wddm_sync 的
       * 三个回调只在 Windows 档编；依赖 VK_KHR_external_semaphore 与 1.1，与
       * KHR_external_memory_win32 同一条件（v6、v7 的设备只报 1.0，不挂） */
      .KHR_external_semaphore_win32 = PANVK_WIN32 && has_vk1_1,
      /* 键控互斥：提交时对按 D3D11 纹理导入的内存按键取得与释放。依赖导入的
       * 两个句柄与 VK_KHR_external_memory_win32，条件同它；系统打开硬件调度时
       * 不报（见 panvk_has_win32_keyed_mutex） */
#if PANVK_WIN32
      .KHR_win32_keyed_mutex =
         has_vk1_1 && panvk_has_win32_keyed_mutex(device),
#endif
      .KHR_format_feature_flags2 = true,
      /* rk3588gpu-win：重心坐标没有硬件来源（Mali 的 Valhall 第 10 代没有重心坐标特殊
       * varying，见 rk3588gpu-win/docs/vulkan/gs-tess-so/），按几何链模拟：rast 段按图元展开写
       * 单位向量与副本（见 panvk_bary_route.h）。只在 v10 及以上、几何链可用时报，
       * 与 geometryShader 特性同一条件。 */
      .KHR_fragment_shader_barycentric = has_gs && PAN_ARCH >= 10,
      .KHR_get_memory_requirements2 = true,
      .KHR_global_priority = true,
      .KHR_image_format_list = true,
      .KHR_imageless_framebuffer = true,
      .KHR_index_type_uint8 = true,
      .KHR_line_rasterization = true,
      .KHR_load_store_op_none = true,
      .KHR_maintenance1 = true,
      .KHR_maintenance2 = true,
      .KHR_maintenance3 = true,
      .KHR_maintenance4 = has_vk1_1,
      .KHR_maintenance5 = has_vk1_1,
      .KHR_maintenance6 = has_vk1_1,
      .KHR_maintenance7 = has_vk1_1,
      .KHR_maintenance8 = has_vk1_1,
      .KHR_maintenance9 = true,
      .KHR_map_memory2 = true,
      .KHR_multiview = true,
      .KHR_pipeline_binary = true,
      .KHR_pipeline_executable_properties = true,
      .KHR_pipeline_library = true,
      .KHR_push_descriptor = true,
      .KHR_ray_query = has_rt,
      .KHR_ray_tracing_maintenance1 = has_rt,
      .KHR_ray_tracing_pipeline = has_rt,
      .KHR_relaxed_block_layout = true,
      .KHR_robustness2 = PAN_ARCH >= 10,
      .KHR_sampler_mirror_clamp_to_edge = true,
      .KHR_sampler_ycbcr_conversion = true,
      .KHR_separate_depth_stencil_layouts = true,
      .KHR_shader_clock = device->kmod.dev->props.gpu_can_query_timestamp,
      .KHR_shader_draw_parameters = true,
      .KHR_shader_expect_assume = true,
      .KHR_shader_float_controls = true,
      .KHR_shader_float_controls2 = has_vk1_1,
      .KHR_shader_float16_int8 = true,
      .KHR_shader_integer_dot_product = true,
      .KHR_shader_maximal_reconvergence = has_vk1_1,
      .KHR_shader_non_semantic_info = true,
      .KHR_shader_quad_control = has_vk1_2,
      .KHR_shader_relaxed_extended_instruction = true,
      .KHR_shader_subgroup_extended_types = has_vk1_1,
      .KHR_shader_subgroup_rotate = true,
      .KHR_shader_subgroup_uniform_control_flow = has_vk1_1,
      .KHR_shader_terminate_invocation = true,
      /* Bifrost（v6、v7）上 8 位向量经无类型指针读取与 16 位存储合用有问题
       * （上游 6333bf359 的提交说明），v9 起报。 */
      .KHR_shader_untyped_pointers = PAN_ARCH >= 9,
      .KHR_spirv_1_4 = PAN_ARCH >= 10,
      .KHR_storage_buffer_storage_class = true,
#ifdef PANVK_USE_WSI_PLATFORM
      /* 呈现标识与等待。二代两个各平台都报；一代两个只在 Windows 报：本树只有
       * Win32 后端接通了呈现等待，其它后端没有实现。 */
      .KHR_present_id = PANVK_WIN32,
      .KHR_present_id2 = true,
      .KHR_present_wait = PANVK_WIN32,
      .KHR_present_wait2 = true,
      .KHR_swapchain = true,
      /* 交换链维护扩展：释放图像、呈现栅栏与逐帧换模式由公共 WSI 与 Win32 后端
       * 实现。两个版本都报，设备的特性在
       * 下面同一段。 */
      .KHR_swapchain_maintenance1 = true,
      .EXT_swapchain_maintenance1 = true,
      /* 新呈现模式只在 Win32 报：只有 Win32 后端把这一模式映射成"间隔 0、不
       * 撕裂、交帧前等拷贝"。 */
      .KHR_present_mode_fifo_latest_ready = PANVK_WIN32,
      /* 全屏独占：四个入口、两个第 2 版查询与表面能力都由 Win32 后端提供。
       * 扩展依赖 VK_KHR_get_surface_capabilities2（实例扩展已报）。 */
      .EXT_full_screen_exclusive = PANVK_WIN32,
#endif
      .KHR_synchronization2 = true,
      .KHR_timeline_semaphore = true,
      .KHR_unified_image_layouts = true,
      .KHR_uniform_buffer_standard_layout = true,
      .KHR_variable_pointers = true,
      .KHR_vertex_attribute_divisor = true,
      /* 工作组内存的显式布局与别名：前端（vtn 与 nir_lower_explicit_io）已有，
       * 驱动只管共享内存的布局与大小（降低之后共享变量只排一次位置）。四个
       * 特性位在特性表里全为真。 */
      .KHR_workgroup_memory_explicit_layout = true,
      /* 视频。VK_KHR_video_queue 的依赖是 VK_VERSION_1_1 + VK_KHR_
       * synchronization2（vk.xml），两项都报；maintenance1、maintenance2 挂在它上面。
       * 解码四种编码的扩展与它自己的格式行一起报，编码的三种（队列、H.264、H.265）
       * 随两个编码格式的报告门槛报（两位就绪位都不置时逐项与起点
       * 相同）。基础三项与 maintenance1、2 在解码与编码任一侧报出时都报：编码队列
       * 扩展依赖视频队列；编码输入图像带 VIDEO_PROFILE_INDEPENDENT 建图像位，这一位
       * 要求 videoMaintenance1 的特性开着（resources.adoc 的 VUID 08328）。 */
      .KHR_video_queue = video.any || video.enc_any,
      .KHR_video_decode_queue = video.any,
      .KHR_video_decode_h264 = video.h264,
      .KHR_video_decode_h265 = video.h265,
      .KHR_video_decode_vp9 = video.vp9,
      .KHR_video_decode_av1 = video.av1,
      .KHR_video_encode_queue = video.enc_any,
      .KHR_video_encode_h264 = video.enc_h264,
      .KHR_video_encode_h265 = video.enc_h265,
      .KHR_video_maintenance1 = video.any || video.enc_any,
      .KHR_video_maintenance2 = video.any || video.enc_any,
      .KHR_vulkan_memory_model = true,
      .KHR_zero_initialize_workgroup_memory = true,
      .EXT_4444_formats = true,
      .EXT_border_color_swizzle = true,
      .EXT_buffer_device_address = true,
      .EXT_calibrated_timestamps =
         device->kmod.dev->props.gpu_can_query_timestamp,
      /* 条件渲染。跳过包装见 csf/panvk_cond_render.h，只在 v10 实现。 */
      .EXT_conditional_rendering = PAN_ARCH >= 10,
      .EXT_custom_border_color = true,
      .EXT_depth_bias_control = true,
      .EXT_depth_clamp_zero_one = true,
      .EXT_depth_clip_enable = true,
      .EXT_depth_clip_control = true,
      .EXT_device_memory_report = true,
#ifdef VK_USE_PLATFORM_DISPLAY_KHR
      .EXT_display_control = true,
#endif
      .EXT_descriptor_indexing = PAN_ARCH >= 9,
      .EXT_extended_dynamic_state = true,
      .EXT_extended_dynamic_state2 = true,
      .EXT_external_memory_acquire_unmodified = true,
      .EXT_external_memory_dma_buf = !PANVK_WIN32,
      .EXT_global_priority = true,
      .EXT_global_priority_query = true,
      .EXT_graphics_pipeline_library = true,
      .EXT_hdr_metadata = true,
      .EXT_host_image_copy = true,
      .EXT_host_query_reset = true,
      .EXT_image_2d_view_of_3d = true,
      /* EXT_image_drm_format_modifier depends on KHR_sampler_ycbcr_conversion */
      .EXT_image_drm_format_modifier = true,
      .EXT_image_robustness = true,
      .EXT_index_type_uint8 = true,
      .EXT_line_rasterization = true,
      .EXT_load_store_op_none = true,
      /* rk3588gpu-win：网格着色器在计算上模拟。扩展与 meshShader 特性随 RK_VK_MESH 与
       * 几何着色器总开关报，缺省关闭（理由见 panvk_mesh_caps.h）。SPIR-V 的
       * MeshShadingEXT 能力由这个扩展打开，不看 meshShader 特性：
       * vk_physical_device_get_spirv_capabilities 按扩展表置这一位。 */
      .EXT_mesh_shader = has_mesh,
      .EXT_non_seamless_cube_map = true,
      /* rk3588gpu-win：不透明度微图。随光追总开关 RK_VK_RT 与架构号报出（层级 1.2
       * 的两项都常开）；主机端命令不实现（micromapHostCommands 报假，两个主机入口
       * 不注册）。 */
      .EXT_opacity_micromap = has_rt,
      /* rk3588gpu-win：着色器执行重排。随光追总开关与架构号报出；重排本身是空操作
       * （提示报 VK_RAY_TRACING_INVOCATION_REORDER_MODE_NONE_EXT），命中对象的
       * 遍历、记录与执行完整支持。 */
      .EXT_ray_tracing_invocation_reorder = has_rt,
      .EXT_mutable_descriptor_type = PAN_ARCH >= 9,
      .EXT_multisampled_render_to_single_sampled = true,
      .EXT_physical_device_drm = !PANVK_WIN32,
      .EXT_pipeline_creation_cache_control = true,
      .EXT_pipeline_creation_feedback = true,
      /* rk3588gpu-win：从光追管线库直接取组句柄。随光追管线报出，依据见特性表里
       * pipelineLibraryGroupHandles 一项。 */
      .EXT_pipeline_library_group_handles = has_rt,
      .EXT_pipeline_robustness = true,
      .EXT_private_data = true,
      .EXT_primitive_topology_list_restart = true,
      /* 图元生成查询。计数在光栅化之前取，按顶点流分开，可以与同一个流上的流输出
       * 查询同时开；计数的三种来源见 panvk_cmd_gs_params.h 的
       * panvk_prims_generated_source。非 0 流的图元只有带流的几何着色器能产生，
       * 所以随几何与流输出的总开关走，条件与 VK_EXT_transform_feedback 相同。 */
      .EXT_primitives_generated_query = has_gs,
      .EXT_provoking_vertex = true,
      .EXT_queue_family_foreign = true,
      .EXT_robustness2 = PAN_ARCH >= 10,
      /* rk3588gpu-win：采样位置。硬件是否按表光栅化未确认，扩展只在
       * RK_VK_SAMPLE_LOCATIONS=1 且 RK_VK_GS 非 0 时于 v10 报（两个开关都在
       * panvk_sample_locations.c 里读），开发板判。 */
      .EXT_sample_locations = panvk_has_sample_locations(PAN_ARCH),
      .EXT_sampler_filter_minmax = PAN_ARCH >= 10,
      .EXT_scalar_block_layout = true,
      .EXT_separate_stencil_usage = true,
      .EXT_shader_image_atomic_int64 = PAN_ARCH >= 9,
      /* 长向量全部在 SPIR-V 前端变成数组与逐分量循环，后端只看到普通的数组与
       * 循环，与 GPU 代际无关，所以各架构都报。 */
      .EXT_shader_long_vector = true,
      .EXT_shader_module_identifier = true,
      .EXT_shader_demote_to_helper_invocation = true,
      .EXT_shader_replicated_composites = true,
      .EXT_shader_subgroup_ballot = true,
      .EXT_shader_subgroup_vote = true,
      /* rk3588gpu-win：层号与视口号输出。扩展本身没有特性结构体，作用是
       * 打开 SPIR-V 的 ShaderViewportIndexLayerEXT（5254）；
       * Vulkan 1.2 起是核心能力，这里按报出
       * 的 Vulkan 1.2 两个特性一起给。 */
      .EXT_shader_viewport_index_layer = lvout.shader_viewport_index_layer_ext,
      .EXT_subgroup_size_control = has_vk1_1,
      .EXT_texel_buffer_alignment = true,
      .EXT_texture_compression_astc_hdr = true,
      .EXT_tooling_info = true,
      /* rk3588gpu-win：扩展与 transformFeedback、geometryStreams 两个
       * 特性都随 RK_VK_GS 走。rk3588gpu-win：流输出查询与按字节数绘制也实现了，
       * 扩展的全部特性都随总开关走。 */
      .EXT_transform_feedback = has_gs,
      .EXT_vertex_attribute_divisor = true,
      .EXT_vertex_input_dynamic_state = true,
      .EXT_ycbcr_2plane_444_formats = PAN_ARCH >= 10,
      .EXT_ycbcr_image_arrays = PAN_ARCH >= 10,
      .EXT_inline_uniform_block = true,
      .ANDROID_external_memory_android_hardware_buffer = has_gralloc,
      .ANDROID_native_buffer = has_gralloc,
      .GOOGLE_decorate_string = true,
      .GOOGLE_hlsl_functionality1 = true,
      .GOOGLE_user_type = true,

      .ARM_shader_core_builtins = PAN_ARCH >= 9,
      .ARM_shader_core_properties = has_vk1_1,
   };
}

static bool
has_compressed_formats(const struct panvk_physical_device *physical_device,
                       const uint32_t required_formats)
{
   uint32_t supported_compr_fmts =
      pan_query_compressed_formats(&physical_device->kmod.dev->props);

   return (supported_compr_fmts & required_formats) == required_formats;
}

static bool
has_texture_compression_etc2(const struct panvk_physical_device *physical_device)
{
   return has_compressed_formats(physical_device,
      BITFIELD_BIT(MALI_ETC2_RGB8) |
      BITFIELD_BIT(MALI_ETC2_RGB8A1) | BITFIELD_BIT(MALI_ETC2_RGBA8) |
      BITFIELD_BIT(MALI_ETC2_R11_UNORM) | BITFIELD_BIT(MALI_ETC2_R11_SNORM) |
      BITFIELD_BIT(MALI_ETC2_RG11_UNORM) | BITFIELD_BIT(MALI_ETC2_RG11_SNORM));
}

static bool
has_texture_compression_astc_ldr(const struct panvk_physical_device *physical_device)
{
   return has_compressed_formats(physical_device, BITFIELD_BIT(MALI_ASTC_2D_LDR));
}

static bool
has_texture_compression_astc_hdr(const struct panvk_physical_device *physical_device)
{
   return has_compressed_formats(physical_device, BITFIELD_BIT(MALI_ASTC_2D_HDR));
}

static bool
has_texture_compression_bc(const struct panvk_physical_device *physical_device)
{
   return has_compressed_formats(physical_device,
      BITFIELD_BIT(MALI_BC1_UNORM) | BITFIELD_BIT(MALI_BC2_UNORM) |
      BITFIELD_BIT(MALI_BC3_UNORM) | BITFIELD_BIT(MALI_BC4_UNORM) |
      BITFIELD_BIT(MALI_BC4_SNORM) | BITFIELD_BIT(MALI_BC5_UNORM) |
      BITFIELD_BIT(MALI_BC5_SNORM) | BITFIELD_BIT(MALI_BC6H_SF16) |
      BITFIELD_BIT(MALI_BC6H_UF16) | BITFIELD_BIT(MALI_BC7_UNORM));
}

void
panvk_per_arch(get_physical_device_features)(
   const struct panvk_instance *instance,
   const struct panvk_physical_device *device, struct vk_features *features)
{
#if PANVK_WIN32
   /* 稀疏三项与绑定队列族另由 RK_VK_SPARSE 与传输层的预留入口决定（见
    * panvk_has_sparse_binding）。 */
   bool has_sparse = panvk_has_sparse_binding(device, NULL, 0);
#else
   bool has_sparse = PAN_ARCH >= 10 && !PANVK_WIN32;
#endif
   /* rk3588gpu-win：几何两项与扩展存在。rk3588gpu-win：变换反馈的两项特性
    * 已实现（绑定、Begin、End、偏移槽、流输出参数），把它打开。rk3588gpu-win：
    * 9 个计数器的累加位置都接上了（输入装配、顶点、几何、裁剪、片元、计算），
    * 打开管线统计查询。三项都与总开关相与。 */
   const bool has_gs = panvk_has_geometry_shaders();
   /* rk3588gpu-win：网格着色器（VK_EXT_mesh_shader）。开关规则见 panvk_mesh_caps.h。 */
   const bool has_mesh = panvk_has_mesh_shaders();
   /* rk3588gpu-win：加速结构与光线查询一组的开关（判定见
    * panvk_has_ray_tracing）。 */
   const bool has_rt = panvk_has_ray_tracing();
   /* rk3588gpu-win：协作矩阵的开关（判定见 panvk_has_cooperative_matrix）。 */
   const bool has_cmat = panvk_has_cooperative_matrix();
   const bool has_transform_feedback = true;
   const bool has_pipeline_stats = true;     /* 管线统计 */
   /* 视频解码：与扩展同一个读数（panvk_video_read_reported）。maintenance1、2 随
    * 任一种格式报出，videoDecodeVP9 随 VP9 的两行。 */
   const struct panvk_video_reported video = panvk_video_read_reported(device);
   /* rk3588gpu-win：层号与视口号输出的三项报出项出自同一个判断（见
    * panvk_lvout.h），扩展那一项在 get_physical_device_extensions 里填。这两项特性
    * 打开 SPIR-V 1.5 的 ShaderLayer（69）与 ShaderViewportIndex（70）。
    */
   const struct panvk_lvout_caps lvout = panvk_lvout_caps(PAN_ARCH, has_gs);

   *features = (struct vk_features){
      /* Vulkan 1.0 */
      .robustBufferAccess = true,
      .fullDrawIndexUint32 = true,
      .imageCubeArray = true,
      .independentBlend = true,
      .geometryShader = has_gs,
      /* rk3588gpu-win：细分照几何着色器在计算上运行。只在 v10 且
       * RK_VK_GS 非 0 时报，与几何着色器同一个开关。 */
      .tessellationShader = has_gs,
      .sampleRateShading = true,
      .dualSrcBlend = true,
      .logicOp = true,
      .multiDrawIndirect = PAN_ARCH >= 10,
      .drawIndirectFirstInstance = true,
      .depthClamp = true,
      .depthBiasClamp = true,
      /* rk3588gpu-win：线框与点填充。硬件没有填充模式，LINE 与 POINT 按内部
       * 多边形模式几何着色器走计算路径（键、朝向与输出见 panvk_polygon_mode_gs.h，
       * 绘制选路见 csf/panvk_vX_cmd_gs.c 的 cmd_gs_bind_polygon_mode）。只在 v10
       * 且 RK_VK_GS 打开时报，与多视口同一个开关。 */
      .fillModeNonSolid = has_gs,
      .depthBounds = false,
      .wideLines = true,
      .largePoints = true,
      .alphaToOne = false,
      /* rk3588gpu-win：多视口。硬件没有视口结构，视口变换在顶点着色器里按视口
       * 号做，各视口的裁剪框在片元着色器里判（见 panvk_viewport_array.h）。只在 v10
       * 且 RK_VK_GS 打开时报，与其它新报的能力同一个开关。 */
      .multiViewport = has_gs,
      .samplerAnisotropy = true,
      .textureCompressionETC2 = has_texture_compression_etc2(device),
      .textureCompressionASTC_LDR = has_texture_compression_astc_ldr(device),
      .textureCompressionBC = has_texture_compression_bc(device),
      .occlusionQueryPrecise = true,
      .pipelineStatisticsQuery = has_gs && has_pipeline_stats,
      /* On v13+, the hardware isn't speculatively referencing to invalid
         indices anymore. */
      /* rk3588gpu-win：v10 上顶点阶段写内存的顶点着色器走计算路径（见
       * panvk_vs_sidefx.h），几何着色器自己的写在主 GS（计算）里每次调用执行一遍、
       * rast 里不留（见 src/poly/nir/poly_nir_lower_gs.c 的 strip_rast_app_writes），
       * 所以 v10 也能报这一位。与其它新报的能力同一个开关。 */
      .vertexPipelineStoresAndAtomics =
         (PAN_ARCH >= 13 && instance->enable_vertex_pipeline_stores_atomics) ||
         has_gs || instance->force_enable_shader_atomics,
      .fragmentStoresAndAtomics =
         (PAN_ARCH >= 10) || instance->force_enable_shader_atomics,
      .shaderTessellationAndGeometryPointSize = has_gs,
      .shaderImageGatherExtended = true,
      .shaderStorageImageExtendedFormats = true,
      /* Valhall 的存储图像描述符写 sample_count、采样号放在坐标里
       * （bifrost_compile.c 的 va_emit_image_coord），多重采样存储图像可以
       * 读写；Bifrost 由 pan_nir_lower_image_ms 把采样平面叠在 y 方向，图像
       * 高度因此限在 4k 以内，不满足 Vulkan 的上限，所以只在架构 10 及以上
       * 报这一位。 */
      .shaderStorageImageMultisample = PAN_ARCH >= 10,
      .shaderStorageImageReadWithoutFormat = true,
      .shaderStorageImageWriteWithoutFormat = true,
      .shaderUniformBufferArrayDynamicIndexing = true,
      .shaderSampledImageArrayDynamicIndexing = true,
      .shaderStorageBufferArrayDynamicIndexing = true,
      .shaderStorageImageArrayDynamicIndexing = true,
      /* rk3588gpu-win：裁剪与剔除距离。硬件没有裁剪平面，判断在片元着色器里
       * 做（见 rk3588gpu-win/docs/vulkan/raster/clip-cull/）；剔除距离照 Asahi 用插值量。两个能力
       * 只在 v10 且 RK_VK_GS 打开时报，与多视口同一个开关。 */
      .shaderClipDistance = has_gs,
      .shaderCullDistance = has_gs,
      .shaderFloat64 = false,
      .shaderInt64 = true,
      .shaderInt16 = true,
      .shaderResourceResidency = false,
      .shaderResourceMinLod = false,
      .sparseBinding = has_sparse,
      .sparseResidencyBuffer = has_sparse,
      .sparseResidencyImage2D = has_sparse,
      .sparseResidencyImage3D = false, /* https://gitlab.freedesktop.org/panfrost/mesa/-/issues/242 */
      .sparseResidency2Samples = false,
      .sparseResidency4Samples = false,
      .sparseResidency8Samples = false,
      .sparseResidency16Samples = false,
      .sparseResidencyAliased = false, /* https://gitlab.freedesktop.org/panfrost/mesa/-/issues/237 */
      .variableMultisampleRate = false,
      .inheritedQueries = false,

      /* Vulkan 1.1 */
      .storageBuffer16BitAccess = true,
      .uniformAndStorageBuffer16BitAccess = true,
      .storagePushConstant16 = true,
      .storageInputOutput16 = true,
      .multiview = true,
      .multiviewGeometryShader = false,
      /* rk3588gpu-win：多视图靠顶点着色器降低写每视图位置，细分没有对应的
       * 做法（域着色器的硬件变体由 IDVS 直接画，不经过多视图降低），所以不报。
       * 带细分的多视图渲染通道不在支持范围内。 */
      .multiviewTessellationShader = false,
      .variablePointersStorageBuffer = true,
      .variablePointers = true,
      .protectedMemory = false,
      .samplerYcbcrConversion = true,
      .shaderDrawParameters = true,

      /* Vulkan 1.2 */
      .samplerMirrorClampToEdge = true,
      .drawIndirectCount = PAN_ARCH >= 10,
      .storageBuffer8BitAccess = true,
      .uniformAndStorageBuffer8BitAccess = true,
      .storagePushConstant8 = true,
      .shaderBufferInt64Atomics = PAN_ARCH >= 9,
      /* 图像的 64 位原子与缓冲原子共用同一套指令，稀疏图像原子不支持。 */
      .shaderImageInt64Atomics = PAN_ARCH >= 9,
      .sparseImageInt64Atomics = false,
      .shaderSharedInt64Atomics = PAN_ARCH >= 9,
      .shaderFloat16 = PAN_ARCH >= 10,
      .shaderInt8 = true,
      /* In theory, update-after-bind is supported on bifrost, but the
       * descriptor limits would be too low for the descriptorIndexing feature.
       */
      .descriptorIndexing = PAN_ARCH >= 9,
      .shaderInputAttachmentArrayDynamicIndexing = true,
      .shaderUniformTexelBufferArrayDynamicIndexing = true,
      .shaderStorageTexelBufferArrayDynamicIndexing = true,
      .shaderUniformBufferArrayNonUniformIndexing = true,
      .shaderSampledImageArrayNonUniformIndexing = true,
      .shaderStorageBufferArrayNonUniformIndexing = true,
      .shaderStorageImageArrayNonUniformIndexing = true,
      .shaderInputAttachmentArrayNonUniformIndexing = true,
      .shaderUniformTexelBufferArrayNonUniformIndexing = true,
      .shaderStorageTexelBufferArrayNonUniformIndexing = true,
      .descriptorBindingUniformBufferUpdateAfterBind = PAN_ARCH >= 9,
      .descriptorBindingSampledImageUpdateAfterBind = PAN_ARCH >= 9,
      .descriptorBindingStorageImageUpdateAfterBind = PAN_ARCH >= 9,
      .descriptorBindingStorageBufferUpdateAfterBind = PAN_ARCH >= 9,
      .descriptorBindingUniformTexelBufferUpdateAfterBind = PAN_ARCH >= 9,
      .descriptorBindingStorageTexelBufferUpdateAfterBind = PAN_ARCH >= 9,
      .descriptorBindingUpdateUnusedWhilePending = PAN_ARCH >= 9,
      .descriptorBindingPartiallyBound = PAN_ARCH >= 9,
      .descriptorBindingVariableDescriptorCount = true,
      .runtimeDescriptorArray = true,
      .samplerFilterMinmax = PAN_ARCH >= 10,
      .scalarBlockLayout = true,
      .imagelessFramebuffer = true,
      .uniformBufferStandardLayout = true,
      .shaderSubgroupExtendedTypes = true,
      .separateDepthStencilLayouts = true,
      .hostQueryReset = true,
      .timelineSemaphore = true,
      .bufferDeviceAddress = true,
      .bufferDeviceAddressCaptureReplay = false,
      .bufferDeviceAddressMultiDevice = false,
      .vulkanMemoryModel = true,
      .vulkanMemoryModelDeviceScope = true,
      .vulkanMemoryModelAvailabilityVisibilityChains = true,
      /* rk3588gpu-win：顶点段写层号与视口号。硬件直接支持：层号由编译器写
       * 进扩展位置 FIFO，绘制时按顶点着色器的输出位置位 layer_index_enable；视口
       * 号当普通 varying，走多视口那套。缺的分层的间接绘制已补：层数超过 8 时按
       * tiler 描述符循环发 RUN_IDVS（见 csf/panvk_vX_cmd_draw.c 的 emit_idvs）。
       * 只在 v10 且 RK_VK_GS 打开时报，与多视口同一个开关。
       * rk3588gpu-win：两项与 VK_EXT_shader_viewport_index_layer 一起由
       * panvk_lvout_caps() 判定。 */
      .shaderOutputViewportIndex = lvout.shader_output_viewport_index,
      .shaderOutputLayer = lvout.shader_output_layer,
      .subgroupBroadcastDynamicId = true,

      /* Vulkan 1.3 */
      .robustImageAccess = true,
      .inlineUniformBlock = true,
      .descriptorBindingInlineUniformBlockUpdateAfterBind = true,
      .pipelineCreationCacheControl = true,
      .privateData = true,
      .shaderDemoteToHelperInvocation = true,
      .shaderTerminateInvocation = true,
      .subgroupSizeControl = true,
      .computeFullSubgroups = true,
      .synchronization2 = true,
      .textureCompressionASTC_HDR = has_texture_compression_astc_hdr(device),
      .shaderZeroInitializeWorkgroupMemory = true,
      .dynamicRendering = true,
      .shaderIntegerDotProduct = true,
      .maintenance4 = true,

      /* Vulkan 1.4 */
      .globalPriorityQuery = true,
      .shaderSubgroupRotate = true,
      .shaderSubgroupRotateClustered = true,
      .shaderFloatControls2 = true,
      .shaderExpectAssume = true,
      .rectangularLines = true,
      .bresenhamLines = true,
      /* rk3588gpu-win：不报平滑线。Mali 的光栅化没有按覆盖率给线加 alpha 的硬件路径；
       * 着色器算覆盖率的做法（gallium 的 nir_lower_poly_line_smooth）要按线光栅化
       * 方式（动态状态）另编片元段变体，并把光栅化强制成 16 采样；采样数是渲染
       * 通道一级的设置，同一渲染通道里的绘制不能逐次改变。说明见
       * rk3588gpu-win/docs/vulkan/raster/fill-mode/design.md 的"平滑线"。 */
      .smoothLines = false,
      .stippledRectangularLines = false,
      .stippledBresenhamLines = false,
      .stippledSmoothLines = false,
      .vertexAttributeInstanceRateDivisor = true,
      .vertexAttributeInstanceRateZeroDivisor = true,
      .indexTypeUint8 = true,
      .dynamicRenderingLocalRead = true,
      .maintenance5 = true,
      .maintenance6 = true,
      .pipelineProtectedAccess = false,
      .pipelineRobustness = true,
      .hostImageCopy = true,
      .pushDescriptor = true,

      /* VK_KHR_depth_clamp_zero_one */
      .depthClampZeroOne = true,

      /* VK_KHR_maintenance7 */
      .maintenance7 = true,

      /* VK_KHR_maintenance8 */
      .maintenance8 = true,

      /* VK_KHR_maintenance9 */
      .maintenance9 = true,

      /* VK_KHR_video_maintenance1 / VK_KHR_video_maintenance2。两项随任一种视频格式
       * 报出（解码或编码），就绪位全 0 时不报。 */
      .videoMaintenance1 = video.any || video.enc_any,
      .videoMaintenance2 = video.any || video.enc_any,

      /* VK_KHR_video_decode_vp9。只有 VP9 的两行报出时才开。 */
      .videoDecodeVP9 = video.vp9,

      /* VK_EXT_graphics_pipeline_library */
      .graphicsPipelineLibrary = true,

      /* VK_EXT_vertex_input_dynamic_state */
      .vertexInputDynamicState = true,

      /* VK_EXT_depth_bias_control */
      .depthBiasControl = true,
      .leastRepresentableValueForceUnormRepresentation = false,
      .floatRepresentation = false,
      .depthBiasExact = true,

      /* VK_EXT_depth_clip_control */
      .depthClipControl = true,

      /* VK_EXT_depth_clip_enable */
      .depthClipEnable = true,

      /* VK_KHR_copy_memory_indirect。只做内存到内存（libpan 的间接拷贝内核，
       * 命令流按 64 位大小算组数）；到图像的一支没有实现，特性为假。 */
      .indirectMemoryCopy = PAN_ARCH >= 10,
      .indirectMemoryToImageCopy = false,

      /* VK_EXT_conditional_rendering */
      .conditionalRendering = PAN_ARCH >= 10,
      .inheritedConditionalRendering = PAN_ARCH >= 10,

      /* VK_EXT_extended_dynamic_state */
      .extendedDynamicState = true,

      /* VK_EXT_extended_dynamic_state2 */
      .extendedDynamicState2 = true,
      .extendedDynamicState2LogicOp = true,
      /* rk3588gpu-win：报出补丁控制点数的动态状态。驱动每次绘制都从动态
       * 图形状态取它（poly_tess_params::input_patch_size 与每实例补丁数），
       * 取值路径与参数填法不依赖管线里的静态值，所以打开这一位不用另做。只在
       * 报细分时给：没有细分的设备上这一位没有意义。 */
      .extendedDynamicState2PatchControlPoints = has_gs,

      /* VK_EXT_4444_formats */
      .formatA4R4G4B4 = true,
      .formatA4B4G4R4 = true,

      /* VK_EXT_custom_border_color */
      .customBorderColors = true,

      /* VK_EXT_border_color_swizzle */
      .borderColorSwizzle = true,
      .borderColorSwizzleFromImage = true,

      /* VK_EXT_image_2d_view_of_3d */
      .image2DViewOf3D = true,
      .sampler2DViewOf3D = true,

      /* VK_EXT_primitive_topology_list_restart */
      .primitiveTopologyListRestart = true,
      /* rk3588gpu-win：补丁列表的图元重启不报，与 hk 相同
       * （src/asahi/vulkan/hk_physical_device.c:582）。补丁列表的输入按补丁
       * 控制点数整块取，重启索引没有可展开的位置；细分器也不需要分隔值。 */
      .primitiveTopologyPatchListRestart = false,

      /* VK_EXT_provoking_vertex */
      .provokingVertexLast = true,
      .transformFeedbackPreservesProvokingVertex = false,

      /* VK_KHR_fragment_shader_barycentric。rk3588gpu-win：按几何链模拟，条件与扩展表
       * 相同（v10 及以上、几何链可用）。片元段读 BaryCoordKHR、BaryCoordNoPerspKHR
       * 或带 PerVertexKHR 的输入时，绘制经 rast 段，见 panvk_bary_route.h。 */
      .fragmentShaderBarycentric = has_gs && PAN_ARCH >= 10,

      /* VK_EXT_transform_feedback。rk3588gpu-win：两个特性都受 RK_VK_GS 管，
       * 本张起打开；查询与按字节数绘制两项仍为 false。 */
      .transformFeedback = has_gs && has_transform_feedback,
      .geometryStreams = has_gs && has_transform_feedback,

      /* VK_EXT_primitives_generated_query。三项与扩展同一个条件：计数不经过
       * 光栅化，光栅化丢弃时仍然计数；查询的流号直接对应 poly 的按流计数器。 */
      .primitivesGeneratedQuery = has_gs && has_transform_feedback,
      .primitivesGeneratedQueryWithRasterizerDiscard =
         has_gs && has_transform_feedback,
      .primitivesGeneratedQueryWithNonZeroStreams =
         has_gs && has_transform_feedback,

      /* v7 doesn't support AFBC(BGR). We need to tweak the texture swizzle to
       * make it work, which forces us to apply the same swizzle on the border
       * color, meaning we need to know the format when preparing the border
       * color.
       */
      .customBorderColorWithoutFormat = PAN_ARCH != 7,

      /* VK_KHR_pipeline_binary */
      .pipelineBinaries = true,

      /* VK_KHR_pipeline_executable_properties */
      .pipelineExecutableInfo = true,

      /* VK_KHR_robustness2 */
      .robustBufferAccess2 = PAN_ARCH >= 11,
      .robustImageAccess2 = false,
      .nullDescriptor = PAN_ARCH >= 10,

      /* VK_KHR_shader_clock */
      .shaderSubgroupClock = device->kmod.dev->props.gpu_can_query_timestamp,
      .shaderDeviceClock = device->kmod.dev->props.timestamp_device_coherent,

      /* VK_KHR_compute_shader_derivatives。两条依据如下。
       *
       * 线性组：PanVK 在计算着色器里按局部调用序号线性排通道，子组号的降低
       * 就是局部调用序号除以子组宽（bifrost_compile.c 的 bi_lower_subgroups）。
       * 硬件求导用 CLPER 取通道号异或 1、异或 2 的值（bi_emit_derivative），
       * 四个连续通道正是一个四元组，与 DerivativeGroupLinearKHR 的规定相同。
       *
       * 计算 LOD：计算着色器里的隐式 LOD 采样用硬件的计算 LOD
       * （BI_VA_LOD_MODE_COMPUTED_LOD），不改写成显式梯度。硬件由同一四元组的
       * 其它通道取坐标算 LOD，与着色阶段无关。这一条由 D3D12 探针在开发板上
       * 核对。 */
      .computeDerivativeGroupQuads = PAN_ARCH >= 10,
      .computeDerivativeGroupLinear = PAN_ARCH >= 10,

      /* VK_KHR_cooperative_matrix。v10 起且开关打开时报；健壮缓冲访问不报，
       * 与上游 PanVK 相同（越界的矩阵元素按普通全局访问的规则处理）。 */
      .cooperativeMatrix = has_cmat,
      .cooperativeMatrixRobustBufferAccess = false,

      /* VK_KHR_shader_quad_control */
      .shaderQuadControl = true,

      /* VK_KHR_shader_relaxed_extended_instruction */
      .shaderRelaxedExtendedInstruction = true,

      /* VK_KHR_shader_maximal_reconvergence */
      .shaderMaximalReconvergence = true,

      /* VK_KHR_shader_subgroup_uniform_control_flow */
      .shaderSubgroupUniformControlFlow = true,

      /* VK_KHR_shader_untyped_pointers。Bifrost（v6、v7）的 8 位向量经无类型
       * 指针读取与 16 位存储合用有问题，v9 起报（上游 6333bf359）。 */
      .shaderUntypedPointers = PAN_ARCH >= 9,

      /* VK_KHR_workgroup_memory_explicit_layout。四个特性位全为真：显式布局的
       * 共享内存由前端降成显式 IO，驱动只排布与算大小（显式布局、scalar 块
       * 布局、8 位与 16 位访问都在同一降低里）。 */
      .workgroupMemoryExplicitLayout = true,
      .workgroupMemoryExplicitLayoutScalarBlockLayout = true,
      .workgroupMemoryExplicitLayout8BitAccess = true,
      .workgroupMemoryExplicitLayout16BitAccess = true,

      /* VK_EXT_shader_long_vector */
      .longVector = true,

      /* VK_EXT_shader_module_identifier */
      .shaderModuleIdentifier = true,

      /* VK_EXT_shader_replicated_composites */
      .shaderReplicatedComposites = true,

      /* VK_EXT_texel_buffer_alignment */
      .texelBufferAlignment = true,

      /* VK_EXT_ycbcr_2plane_444_formats */
      .ycbcr2plane444Formats = PAN_ARCH >= 10,

      /* VK_EXT_ycbcr_image_arrays */
      .ycbcrImageArrays = PAN_ARCH >= 10,

      /* VK_EXT_non_seamless_cube_map */
      .nonSeamlessCubeMap = true,

      /* VK_KHR_unified_image_layouts */
      .unifiedImageLayouts = true,
      /* Video is not currently supported, so set to false */
      .unifiedImageLayoutsVideo = false,

      /* VK_EXT_mutable_descriptor_type */
      .mutableDescriptorType = PAN_ARCH >= 9,

#ifdef PANVK_USE_WSI_PLATFORM
      /* 与扩展表同一判定：二代两个各平台都有，一代两个只在 Windows 有。 */
      .presentId = PANVK_WIN32,
      .presentId2 = true,
      .presentWait = PANVK_WIN32,
      .presentWait2 = true,
      /* 交换链维护扩展两个版本共用一个特性；新呈现模式只在 Win32 报。 */
      .swapchainMaintenance1 = true,
      .presentModeFifoLatestReady = PANVK_WIN32,
#endif

      /* VK_EXT_device_memory_report */
      .deviceMemoryReport = true,

      /* VK_ARM_shader_core_builtins */
      .shaderCoreBuiltins = PAN_ARCH >= 9,

      /* VK_EXT_multisampled_render_to_single_sampled */
      .multisampledRenderToSingleSampled = true,

      /* VK_EXT_mesh_shader。rk3588gpu-win：网格主段与任务主段都降成计算着色器执行，网格
       * 光栅段是驱动生成的顶点着色器。四项随 RK_VK_MESH 与几何着色器总开关（见
       * panvk_mesh_caps.h）：网格、任务、多视图网格与网格查询一起报出。片元着色率
       * 与网格合用不报：本驱动不报可变速率着色。 */
      .meshShader = has_mesh,
      .taskShader = has_mesh,
      .multiviewMeshShader = has_mesh,
      .primitiveFragmentShadingRateMeshShader = false,
      .meshShaderQueries = has_mesh,

      /* rk3588gpu-win：VK_KHR_acceleration_structure 与
       * VK_KHR_ray_query 的特性。三项为真；CaptureReplay、
       * IndirectBuild、HostCommands 为假（HostCommands：Turnip 与 RADV 缺省同为
       * 假，本驱动的拷贝与属性查询走计算着色器，不另做主机入口）。这一项为假是
       * CTS 里 dEQP-VK.ray_query.helper_invocations.cpu.*（36 条，按
       * VK_ACCELERATION_STRUCTURE_BUILD_TYPE_HOST_KHR 建结构）报 NotSupported 的
       * 唯一原因：vktRayQueryMiscTests.cpp 的 HelperInvocationsCase::checkSupport 在
       * 用例要求主机端构建命令、而这里报假时按不支持返回。它与本驱动报出的其余光追
       * 特性不矛盾——同一组用例的 gpu.* 变体照常运行。
       * VK_KHR_ray_tracing_maintenance1 的 rayTracingMaintenance1 为真
       * （Turnip 同）；traceRaysIndirect2 随光追管线报真。
       * descriptorBindingAccelerationStructureUpdateAfterBind 为真，描述符一侧
       * 按 32 字节描述符与可变类型表支持更新后绑定。
       *
       * rk3588gpu-win：VK_KHR_ray_tracing_pipeline 的五项特性照
       * lavapipe（mesa:src/gallium/frontends/lavapipe/lvp_device.c:639-643）与
       * RADV（mesa:src/amd/vulkan/radv_physical_device.c:1211-1215）。管线直接
       * 编成一个计算着色器，三个阶段入口都在同一个着色器里，因此
       * rayTracingPipeline 与间接派发为真；遍历无条件做相交测试之外的原语剔除，
       * rayTraversalPrimitiveCulling 为真。两个捕获重放特性为假：组句柄是设备级
       * 原子计数器分配的号，不能由应用给定，置零后属性里的
       * shaderGroupHandleCaptureReplaySize 一并为 0。 */
      .accelerationStructure = has_rt,
      .accelerationStructureCaptureReplay = false,
      .accelerationStructureIndirectBuild = false,
      .accelerationStructureHostCommands = false,
      .descriptorBindingAccelerationStructureUpdateAfterBind = has_rt,
      .rayQuery = has_rt,
      .rayTracingMaintenance1 = has_rt,
      .rayTracingPipeline = has_rt,
      .rayTracingPipelineShaderGroupHandleCaptureReplay = false,
      .rayTracingPipelineShaderGroupHandleCaptureReplayMixed = false,
      .rayTracingPipelineTraceRaysIndirect = has_rt,
      .rayTraversalPrimitiveCulling = has_rt,
      .rayTracingPipelineTraceRaysIndirect2 = has_rt,

      /* rk3588gpu-win：VK_EXT_pipeline_library_group_handles 的特性，照 lavapipe
       * （mesa:src/gallium/frontends/lavapipe/lvp_device.c 的 lvp_get_features）随光追
       * 管线报真。
       * 规范要求库里查到的组句柄与链接它的管线里同一组的句柄逐位相同：句柄是建库时
       * 设备级计数器分配的号（panvk_vX_rt_pipeline.c 的 rt_group_handle_alloc），
       * 链接时 panvk_rt_group_rebase（panvk_rt_groups.h）只换算阶段下标、句柄原样
       * 复制，库再链进别的库或管线时同样原样复制，任意层数都不变。对库调
       * vkGetRayTracingShaderGroupHandlesKHR 本来就按组表读出。捕获重放仍为假，
       * 与上面两项一致。 */
      .pipelineLibraryGroupHandles = has_rt,

      /* rk3588gpu-win：VK_EXT_opacity_micromap 的特性。micromap 随光追总开关与
       * 架构号报（层级 1.2 的两项都常开）；捕获重放与主机端命令为假（本驱动不做，
       * 因此为假）。 */
      .micromap = has_rt,
      .micromapCaptureReplay = false,
      .micromapHostCommands = false,

      /* rk3588gpu-win：VK_EXT_ray_tracing_invocation_reorder 的特性。重排不做，
       * 特性仍为真：命中对象的遍历、记录与执行是完整实现。 */
      .rayTracingInvocationReorder = has_rt,
   };
}

static uint32_t
get_api_version()
{
   const uint32_t version_override = vk_get_version_override();
   if (version_override)
      return version_override;

   if (PAN_ARCH >= 10)
      return VK_MAKE_API_VERSION(0, 1, 4, VK_HEADER_VERSION);

   return VK_MAKE_API_VERSION(0, 1, 0, VK_HEADER_VERSION);
}

static VkConformanceVersion
get_conformance_version()
{
   if (PAN_ARCH == 10)
      return (VkConformanceVersion){1, 4, 1, 2};

   return (VkConformanceVersion){0, 0, 0, 0};
}

void
panvk_per_arch(get_physical_device_properties)(
   const struct panvk_instance *instance,
   const struct panvk_physical_device *device, struct vk_properties *properties)
{
   unsigned max_tib_size = pan_query_tib_size(device->model);
   const unsigned max_cbuf_format = 16; /* R32G32B32A32 */

   unsigned max_cbuf_atts = pan_get_max_cbufs(PAN_ARCH, max_tib_size);
   VkSampleCountFlags sample_counts =
       panvk_get_sample_counts(PAN_ARCH, max_tib_size, max_cbuf_atts,
                               max_cbuf_format);

   uint64_t os_page_size = 4096;
   os_get_page_size(&os_page_size);

   const bool has_disk_cache = device->vk.disk_cache != NULL;
   /* rk3588gpu-win：限制只在报几何着色器的 v10 上给非 0 值。数值照 hk
    * 的 maxGeometry* 一组；输出分量用本驱动的 maxVertexOutputComponents。 */
   const bool has_gs = panvk_has_geometry_shaders();
   /* rk3588gpu-win：流输出查询与按字节数绘制已实现。查询的两个计数器由 pre-GS
    * 写进 poly_geometry_params 指的报告，按字节数绘制用 panlib_xfb_draw_byte_count
    * 在 GPU 上算顶点数。两项都随几何路径一起开关。 */
   const bool has_xfb_queries = true;
   const bool has_xfb_draw = true;
   /* rk3588gpu-win：采样位置（VK_EXT_sample_locations）。随
    * RK_VK_SAMPLE_LOCATIONS 与 RK_VK_GS 两个开关报，见 panvk_sample_locations.c。 */
   const bool has_sloc = panvk_has_sample_locations(PAN_ARCH);
   /* rk3588gpu-win：网格着色器（VK_EXT_mesh_shader）。开关规则与属性的取值见
    * panvk_mesh_caps.h。 */
   const bool has_mesh = panvk_has_mesh_shaders();
   /* rk3588gpu-win：加速结构与光线查询一组的开关（判定见
    * panvk_has_ray_tracing）。 */
   const bool has_rt = panvk_has_ray_tracing();
   /* rk3588gpu-win：协作矩阵的开关（判定见 panvk_has_cooperative_matrix）。 */
   const bool has_cmat = panvk_has_cooperative_matrix();

   /* Ensure that the max threads count per workgroup is valid for Bifrost */
   assert(PAN_ARCH > 8 || device->kmod.dev->props.max_threads_per_wg <= 1024);

   float pointSizeRangeMin;
   float pointSizeRangeMax;

   /* On v13+, point size handling changed entirely */
   if (PAN_ARCH >= 13) {
      pointSizeRangeMin = 1.0;
      pointSizeRangeMax = 1024.0;
   } else {
      pointSizeRangeMin = 0.125;
      pointSizeRangeMax = 4095.9375;
   }

   *properties = (struct vk_properties){
      .apiVersion = get_api_version(),
      .driverVersion = vk_get_driver_version(),
      .vendorID =
         instance->force_vk_vendor ? instance->force_vk_vendor : ARM_VENDOR_ID,
      .deviceID = device->kmod.dev->props.gpu_id,
      .deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU,

      /* Vulkan 1.0 limits */
      /* Maximum texture dimension is 2^16. */
      .maxImageDimension1D = (1 << 16),
      .maxImageDimension2D = (1 << 16),
      .maxImageDimension3D = (1 << 16),
      .maxImageDimensionCube = (1 << 16),
      .maxImageArrayLayers = (1 << 16),
      /* Pre-v11 is limited to 2^27 elements of 16 byte formats due to
         size fields of 32 bits. */
      .maxTexelBufferElements =
         PAN_ARCH >= 11 ? PANVK_MAX_BUFFER_SIZE : (1 << 27),
      /* Each uniform entry is 16-byte and the number of entries is encoded in a
       * 12-bit field, with the minus(1) modifier, which gives 2^20.
       */
      .maxUniformBufferRange = 1 << 20,
      /* Storage buffer access is lowered to globals, so there's no limit here,
       * except for the SW-descriptor we use to encode storage buffer
       * descriptors, where the size is a 32-bit field.
       */
      .maxStorageBufferRange = UINT32_MAX,
      /* Vulkan 1.4 minimum. We currently implement push constants in terms of
       * FAUs so we're limited by how many user-defined FAUs the hardware
       * offers, minus driver-internal needs. If we ever need go to higher,
       * we'll have to implement push constants in terms of both FAUs and global
       * loads.
       */
      .maxPushConstantsSize = 256,
      /* On our kernel drivers we're limited by the available memory rather
       * than available allocations. This is better expressed through memory
       * properties and budget queries, and by returning
       * VK_ERROR_OUT_OF_DEVICE_MEMORY when applicable, rather than
       * this limit.
       */
      .maxMemoryAllocationCount = UINT32_MAX,
      /* On Mali, VkSampler objects do not use any resources other than host
       * memory and host address space, availability of which can change
       * significantly over time.
       */
      .maxSamplerAllocationCount = UINT32_MAX,
      /* A cache line. */
      .bufferImageGranularity = 64,
      /* The entire user-allocatable VA range. */
      .sparseAddressSpaceSize =
         pan_kmod_dev_query_user_va_range(device->kmod.dev).size,
      .maxBoundDescriptorSets = MAX_SETS,
      .maxPerStageDescriptorSamplers = MAX_PER_STAGE_SAMPLERS,
      .maxPerStageDescriptorUniformBuffers = MAX_PER_STAGE_UNIFORM_BUFFERS,
      .maxPerStageDescriptorStorageBuffers = MAX_PER_STAGE_STORAGE_BUFFERS,
      .maxPerStageDescriptorSampledImages = MAX_PER_STAGE_SAMPLED_IMAGES,
      .maxPerStageDescriptorStorageImages = MAX_PER_STAGE_STORAGE_IMAGES,
      .maxPerStageDescriptorInputAttachments = MAX_PER_STAGE_INPUT_ATTACHMENTS,
      .maxPerStageResources = MAX_PER_STAGE_RESOURCES,
      .maxDescriptorSetSamplers = MAX_PER_SET_SAMPLERS,
      .maxDescriptorSetUniformBuffers = MAX_PER_SET_UNIFORM_BUFFERS,
      /* Software limit to keep VkCommandBuffer tracking sane. */
      .maxDescriptorSetUniformBuffersDynamic = MAX_DYNAMIC_UNIFORM_BUFFERS,
      .maxDescriptorSetStorageBuffers = MAX_PER_SET_STORAGE_BUFFERS,
      /* Software limit to keep VkCommandBuffer tracking sane. */
      .maxDescriptorSetStorageBuffersDynamic = MAX_DYNAMIC_STORAGE_BUFFERS,
      .maxDescriptorSetSampledImages = MAX_PER_SET_SAMPLED_IMAGES,
      .maxDescriptorSetStorageImages = MAX_PER_SET_STORAGE_IMAGES,
      .maxDescriptorSetInputAttachments = MAX_PER_SET_INPUT_ATTACHMENTS,
      /* Software limit to keep VkCommandBuffer tracking sane. The HW supports
       * up to 2^9 vertex attributes.
       */
      .maxVertexInputAttributes = MAX_VS_ATTRIBS,
      .maxVertexInputBindings = MAX_VBS,
      /* MALI_ATTRIBUTE::offset is 32-bit. */
      .maxVertexInputAttributeOffset = UINT32_MAX,
      /* MALI_ATTRIBUTE_BUFFER::stride is 32-bit. */
      .maxVertexInputBindingStride = MESA_VK_MAX_VERTEX_BINDING_STRIDE,
      /* 32 vec4 varyings. */
      .maxVertexOutputComponents = 128,
      /* rk3588gpu-win：细分的八项限值随细分能力开关。数值与最低要求见文件
       * 头的宏；输出分量用本驱动的 maxVertexOutputComponents，不抄 hk 的 116。 */
      .maxTessellationGenerationLevel =
         has_gs ? PANVK_MAX_TESS_GENERATION_LEVEL : 0,
      .maxTessellationPatchSize = has_gs ? PANVK_MAX_TESS_PATCH_SIZE : 0,
      .maxTessellationControlPerVertexInputComponents =
         has_gs ? PANVK_MAX_TESS_CTRL_PER_VERTEX_COMPONENTS : 0,
      .maxTessellationControlPerVertexOutputComponents =
         has_gs ? PANVK_MAX_TESS_CTRL_PER_VERTEX_COMPONENTS : 0,
      .maxTessellationControlPerPatchOutputComponents =
         has_gs ? PANVK_MAX_TESS_CTRL_PER_PATCH_COMPONENTS : 0,
      .maxTessellationControlTotalOutputComponents =
         has_gs ? PANVK_MAX_TESS_CTRL_TOTAL_COMPONENTS : 0,
      .maxTessellationEvaluationInputComponents =
         has_gs ? PANVK_MAX_TESS_CTRL_PER_VERTEX_COMPONENTS : 0,
      .maxTessellationEvaluationOutputComponents =
         has_gs ? PANVK_MAX_TESS_OUTPUT_COMPONENTS : 0,
      /* rk3588gpu-win： geometry shaders are reported on v10 only. */
      .maxGeometryShaderInvocations = has_gs ? 32 : 0,
      .maxGeometryInputComponents = has_gs ? 128 : 0,
      .maxGeometryOutputComponents = has_gs ? 128 : 0,
      .maxGeometryOutputVertices = has_gs ? 1024 : 0,
      .maxGeometryTotalOutputComponents = has_gs ? 1024 : 0,
      /* 32 vec4 varyings. */
      .maxFragmentInputComponents = 128,
      /* 8 render targets. */
      .maxFragmentOutputAttachments = MAX_RTS,
      .maxFragmentDualSrcAttachments = max_cbuf_atts,
      /* 8 render targets, 2^12 storage buffers and 2^8 storage images (see
       * above).
       */
      .maxFragmentCombinedOutputResources = MAX_RTS + (1 << 12) + (1 << 8),
      /* MALI_LOCAL_STORAGE::wls_size_{base,scale} allows us to have up to
       * (7 << 30) bytes of shared memory, but we cap it to 32K as it doesn't
       * really make sense to expose this amount of memory, especially since
       * it's backed by global memory anyway.
       */
      .maxComputeSharedMemorySize = 32768,
      /* Software limit to meet Vulkan 1.0 requirements. We split the
       * dispatch in several jobs if it's too big.
       */
      .maxComputeWorkGroupCount = {65535, 65535, 65535},
      /* We could also split into serveral jobs but this has many limitations.
       * As such we limit to the max threads per workgroup supported by the GPU.
       */
      .maxComputeWorkGroupInvocations =
         device->kmod.dev->props.max_threads_per_wg,
      .maxComputeWorkGroupSize = {device->kmod.dev->props.max_threads_per_wg,
                                  device->kmod.dev->props.max_threads_per_wg,
                                  device->kmod.dev->props.max_threads_per_wg},
      /* 8-bit subpixel precision. */
      .subPixelPrecisionBits = 8,
      .subTexelPrecisionBits = 8,
      .mipmapPrecisionBits = 8,
      /* Software limit. */
      .maxDrawIndexedIndexValue = UINT32_MAX,
      .maxDrawIndirectCount = PAN_ARCH >= 10 ? UINT32_MAX : 1,
      .maxSamplerLodBias = (float)INT16_MAX / 256.0f,
      .maxSamplerAnisotropy = 16,
      /* rk3588gpu-win：多视口。硬件没有视口结构，上限来自 Vulkan 运行时自己那
       * 两组动态状态数组（MESA_VK_MAX_VIEWPORTS，src/vulkan/runtime/vk_limits.h:76），
       * 报告的值不能超过它，取它的 16。RK_VK_GS=0 时仍是原有的 1。
       */
      .maxViewports = has_gs ? MESA_VK_MAX_VIEWPORTS : 1,
      /* Same as the framebuffer limit. */
      .maxViewportDimensions = {(1 << 14), (1 << 14)},
      /* Encoded in a 16-bit signed integer. rk3588gpu-win：这一项在多视口之前
       * 就报这个值，已经覆盖规范要求的 [-2 × maxViewportDimensions[0],
       * 2 × maxViewportDimensions[0] - 1]，即 [-32768, 32767]，所以多视口打开与否都报
       * 同一个值。
       */
      .viewportBoundsRange = {INT16_MIN, INT16_MAX},
      /* rk3588gpu-win：视口变换在顶点着色器里按浮点算，光栅化按 1/256 像素取整，
       * 与下面的 subPixelPrecisionBits 同一个来路。
       */
      .viewportSubPixelBits = has_gs ? 8 : 0,
      /* Align on a page. */
      .minMemoryMapAlignment = os_page_size,
      /* Some compressed texture formats require 128-byte alignment. */
      .minTexelBufferOffsetAlignment = 64,
      /* Always aligned on a uniform slot (vec4). */
      .minUniformBufferOffsetAlignment = 16,
      /* Lowered to global accesses, which happen at the 32-bit granularity. */
      .minStorageBufferOffsetAlignment = 4,
      /* Signed 4-bit value. */
      .minTexelOffset = -8,
      .maxTexelOffset = 7,
      .minTexelGatherOffset = -8,
      .maxTexelGatherOffset = 7,
      .minInterpolationOffset = -0.5,
      .maxInterpolationOffset = 0.5,
      .subPixelInterpolationOffsetBits = 8,
      .maxFramebufferWidth = (1 << 14),
      .maxFramebufferHeight = (1 << 14),
      .maxFramebufferLayers = 256,
      .framebufferColorSampleCounts = sample_counts,
      .framebufferDepthSampleCounts = sample_counts,
      .framebufferStencilSampleCounts = sample_counts,
      .framebufferNoAttachmentsSampleCounts = sample_counts,
      .maxColorAttachments = max_cbuf_atts,
      .sampledImageColorSampleCounts = sample_counts,
      .sampledImageIntegerSampleCounts = sample_counts,
      .sampledImageDepthSampleCounts = sample_counts,
      .sampledImageStencilSampleCounts = sample_counts,
      /* 存储图像与彩色图像报同一组采样数：架构 10 及以上的存储描述符带采样
       * 数，只有存储用途的多重采样图像也能建出（依据见特性表
       * shaderStorageImageMultisample 一处）。Bifrost 的存储图像仍是单采样。 */
      .storageImageSampleCounts =
         PAN_ARCH >= 10 ? sample_counts : VK_SAMPLE_COUNT_1_BIT,
      .maxSampleMaskWords = 1,
      .timestampComputeAndGraphics =
         PAN_ARCH >= 10 && device->kmod.dev->props.gpu_can_query_timestamp,
      .timestampPeriod =
         PAN_ARCH >= 10 ? panvk_get_gpu_system_timestamp_period(device) : 0,
      /* rk3588gpu-win：裁剪与剔除距离的上限。两组各 8 个（顶点阶段 vec4 槽
        * 各两个），合计 8 个。合计这个数同时是编译侧的形状前提：裁剪加剔除一共最多
        * 8 个，恰好装进 CLIP_DIST0/1 与 CULL_DIST0/1 四个槽里各占的位。只在 v10 且
        * RK_VK_GS 打开时报，与多视口同一个开关。 */
      .maxClipDistances = has_gs ? 8 : 0,
      .maxCullDistances = has_gs ? 8 : 0,
      .maxCombinedClipAndCullDistances = has_gs ? 8 : 0,
      .discreteQueuePriorities = 2,
      .pointSizeRange = {pointSizeRangeMin, pointSizeRangeMax},
      .lineWidthRange = {0.0, 7.9921875},
      .pointSizeGranularity = (1.0 / 16.0),
      .lineWidthGranularity = (1.0 / 128.0),
      .strictLines = true,
      .standardSampleLocations = true,
      .optimalBufferCopyOffsetAlignment = 64,
      .optimalBufferCopyRowPitchAlignment = 64,

      /* If we can't detect the cacheline size, assume 64 bytes cachelines. */
      .nonCoherentAtomSize = util_has_cache_ops() ? util_cache_granularity() : 64,

      /* Vulkan 1.0 sparse properties */
      .sparseResidencyNonResidentStrict = false,
      /* 宽高不是块形状整数倍的级放进 mip 尾，各格式的稀疏属性都带
       * VK_SPARSE_IMAGE_FORMAT_ALIGNED_MIP_SIZE_BIT（panvk_image.c 的
       * panvk_get_sparse_image_fmt_props）。 */
      .sparseResidencyAlignedMipSize = true,
      .sparseResidencyStandard2DBlockShape = true,
      .sparseResidencyStandard2DMultisampleBlockShape = false,
      .sparseResidencyStandard3DBlockShape = false,

      /* Vulkan 1.1 properties */
      .subgroupSize = pan_subgroup_size(PAN_ARCH),
      /* We only support VS, FS, and CS.
       *
       * The HW may spawn VS invocations for non-existing indices, which could
       * be observed through subgroup ops (though the user can observe them
       * through infinte loops anyway), so subgroup ops can't be supported in
       * VS.
       */
      /* rk3588gpu-win：上面是上游的原注释。硬件顶点着色（IDVS）上的子组运算有两个
       * 问题：一是上游所说的投机执行，无效索引也占通道；二是 IDVS 把同一份程序
       * 拆成位置段与 varying 段两次执行，两次的通道组成可以不同，由子组运算得出
       * 的位置与 varying 因此不一致。
       *
       * 几何链可用时（panvk_has_geometry_shaders：只在 v10 且 RK_VK_GS 不为 0），
       * 顶点、外壳、域、几何四个阶段的子组运算都在计算上执行，通道对应真实的
       * 调用，所以这四个阶段一起报：
       *   - 顶点与域着色器用了结果取决于通道组成的子组运算时，编译时多编软件
       *     变体，绘制时绑直通几何着色器，由派发链的第一步执行（panvk_vs_sidefx.h
       *     的 panvk_vs_compute_route_needed，编译与绘制都读这里的阶段位）；
       *     接细分或应用的几何着色器时它们本来就按软件变体执行。
       *   - 外壳着色器一个补丁是一个工作组、调用是组内的线程，不合并工作组
       *     （src/poly/nir/poly_nir_lower_tess.c）。输出控制点超过 16 个（波宽）
       *     时，一个补丁的调用跨两个子组。D3D12 前端的补丁常量段由翻译库
       *     dxil-spirv 放在 0 号调用里执行，这一段的波里只有 1 个活动通道。
       *   - 几何着色器的 count 段与主 GS 是计算；rast 段在 IDVS 里重运行几何着色器，
       *     子组运算的结果由主 GS 转交给 rast 段（src/poly/nir/poly_nir_lower_gs.c）。
       * 两个细分阶段与 tessellationShader 用同一个开关，开关关着时细分不报，两个
       * 细分阶段的位也不报。
       *
       * 几何链不可用时（v12、v13，或 RK_VK_GS=0）只报片元与计算：没有在计算上
       * 执行顶点阶段的路。
       *
       * 网格与任务两段的主段都是普通计算作业，子组操作与计算着色器相同，所以网格与
       * 任务两个阶段随 meshShader 一起报。 */
      .subgroupSupportedStages = panvk_per_arch(subgroup_supported_stages)(),
      .subgroupSupportedOperations =
         VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT |
         VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT |
         VK_SUBGROUP_FEATURE_SHUFFLE_BIT |
         VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT |
         VK_SUBGROUP_FEATURE_CLUSTERED_BIT | VK_SUBGROUP_FEATURE_QUAD_BIT |
         VK_SUBGROUP_FEATURE_ROTATE_BIT |
         VK_SUBGROUP_FEATURE_ROTATE_CLUSTERED_BIT,
      .subgroupQuadOperationsInAllStages = false,
      .pointClippingBehavior = VK_POINT_CLIPPING_BEHAVIOR_ALL_CLIP_PLANES,
      .maxMultiviewViewCount = 8,
      .maxMultiviewInstanceIndex = UINT32_MAX,
      .protectedNoFault = false,
      .maxPerSetDescriptors = UINT16_MAX,
      /* Our buffer size fields allow only this much */
      .maxMemoryAllocationSize = UINT32_MAX,

      /* Vulkan 1.2 properties */
      /* rk3588gpu-win：这几项在后面的 VK_EXT 段已有同值初始化，删掉这里的重复，
       * 避免编译报 initializer overrides。 */
      /* VK_KHR_driver_properties */
      .driverID = VK_DRIVER_ID_MESA_PANVK,
      .conformanceVersion = get_conformance_version(),
      .denormBehaviorIndependence =
         PAN_ARCH >= 9 ? VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE
                       : VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_ALL,
      .roundingModeIndependence = VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_ALL,
      .shaderSignedZeroInfNanPreserveFloat16 = true,
      .shaderSignedZeroInfNanPreserveFloat32 = true,
      .shaderSignedZeroInfNanPreserveFloat64 = false,
      .shaderDenormPreserveFloat16 = true,
      .shaderDenormPreserveFloat32 = true,
      .shaderDenormPreserveFloat64 = true,
      .shaderDenormFlushToZeroFloat16 = true,
      .shaderDenormFlushToZeroFloat32 = true,
      .shaderDenormFlushToZeroFloat64 = true,
      .shaderRoundingModeRTEFloat16 = true,
      .shaderRoundingModeRTEFloat32 = true,
      .shaderRoundingModeRTEFloat64 = false,
      .shaderRoundingModeRTZFloat16 = true,
      .shaderRoundingModeRTZFloat32 = true,
      .shaderRoundingModeRTZFloat64 = false,
      /* VK_EXT_descriptor_indexing */
      .maxUpdateAfterBindDescriptorsInAllPools = PAN_ARCH >= 9 ? UINT32_MAX : 0,
      .shaderUniformBufferArrayNonUniformIndexingNative = false,
      .shaderSampledImageArrayNonUniformIndexingNative = false,
      .shaderStorageBufferArrayNonUniformIndexingNative = false,
      .shaderStorageImageArrayNonUniformIndexingNative = false,
      .shaderInputAttachmentArrayNonUniformIndexingNative = false,
      .robustBufferAccessUpdateAfterBind = PAN_ARCH >= 9,
      .quadDivergentImplicitLod = false,
      .maxPerStageDescriptorUpdateAfterBindSamplers =
         PAN_ARCH >= 9 ? MAX_PER_STAGE_SAMPLERS : 0,
      .maxPerStageDescriptorUpdateAfterBindUniformBuffers =
         PAN_ARCH >= 9 ? MAX_PER_STAGE_UNIFORM_BUFFERS : 0,
      .maxPerStageDescriptorUpdateAfterBindStorageBuffers =
         PAN_ARCH >= 9 ? MAX_PER_STAGE_STORAGE_BUFFERS : 0,
      .maxPerStageDescriptorUpdateAfterBindSampledImages =
         PAN_ARCH >= 9 ? MAX_PER_STAGE_SAMPLED_IMAGES : 0,
      .maxPerStageDescriptorUpdateAfterBindStorageImages =
         PAN_ARCH >= 9 ? MAX_PER_STAGE_STORAGE_IMAGES : 0,
      .maxPerStageDescriptorUpdateAfterBindInputAttachments =
         PAN_ARCH >= 9 ? MAX_PER_STAGE_INPUT_ATTACHMENTS : 0,
      .maxPerStageUpdateAfterBindResources =
         PAN_ARCH >= 9 ? MAX_PER_STAGE_RESOURCES : 0,
      .maxDescriptorSetUpdateAfterBindSamplers =
         PAN_ARCH >= 9 ? MAX_PER_SET_SAMPLERS : 0,
      .maxDescriptorSetUpdateAfterBindUniformBuffers =
         PAN_ARCH >= 9 ? MAX_PER_SET_UNIFORM_BUFFERS : 0,
      .maxDescriptorSetUpdateAfterBindUniformBuffersDynamic =
         PAN_ARCH >= 9 ? MAX_DYNAMIC_UNIFORM_BUFFERS : 0,
      .maxDescriptorSetUpdateAfterBindStorageBuffers =
         PAN_ARCH >= 9 ? MAX_PER_SET_STORAGE_BUFFERS : 0,
      .maxDescriptorSetUpdateAfterBindStorageBuffersDynamic =
         PAN_ARCH >= 9 ? MAX_DYNAMIC_STORAGE_BUFFERS : 0,
      .maxDescriptorSetUpdateAfterBindSampledImages =
         PAN_ARCH >= 9 ? MAX_PER_SET_SAMPLED_IMAGES : 0,
      .maxDescriptorSetUpdateAfterBindStorageImages =
         PAN_ARCH >= 9 ? MAX_PER_SET_STORAGE_IMAGES : 0,
      .maxDescriptorSetUpdateAfterBindInputAttachments =
         PAN_ARCH >= 9 ? MAX_PER_SET_INPUT_ATTACHMENTS : 0,
      .supportedDepthResolveModes = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT |
                                    VK_RESOLVE_MODE_AVERAGE_BIT |
                                    VK_RESOLVE_MODE_MIN_BIT |
                                    VK_RESOLVE_MODE_MAX_BIT,
      .supportedStencilResolveModes = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT |
                                      VK_RESOLVE_MODE_MIN_BIT |
                                      VK_RESOLVE_MODE_MAX_BIT,
      .independentResolveNone = true,
      .independentResolve = true,
      .filterMinmaxSingleComponentFormats = PAN_ARCH >= 10,
      .filterMinmaxImageComponentMapping = PAN_ARCH >= 10,
      .maxTimelineSemaphoreValueDifference = INT64_MAX,
      .framebufferIntegerColorSampleCounts = sample_counts,

      /* Vulkan 1.3 properties */
      .minSubgroupSize = pan_subgroup_size(PAN_ARCH),
      .maxSubgroupSize = pan_subgroup_size(PAN_ARCH),
      .maxComputeWorkgroupSubgroups =
         device->kmod.dev->props.max_threads_per_wg /
         pan_subgroup_size(PAN_ARCH),
      .requiredSubgroupSizeStages = VK_SHADER_STAGE_COMPUTE_BIT,
      .maxInlineUniformBlockSize = MAX_INLINE_UNIFORM_BLOCK_SIZE,
      .maxPerStageDescriptorInlineUniformBlocks =
         MAX_INLINE_UNIFORM_BLOCK_DESCRIPTORS,
      .maxPerStageDescriptorUpdateAfterBindInlineUniformBlocks =
         MAX_INLINE_UNIFORM_BLOCK_DESCRIPTORS,
      .maxDescriptorSetInlineUniformBlocks =
         MAX_INLINE_UNIFORM_BLOCK_DESCRIPTORS,
      .maxDescriptorSetUpdateAfterBindInlineUniformBlocks =
         MAX_INLINE_UNIFORM_BLOCK_DESCRIPTORS,
      .maxInlineUniformTotalSize =
         MAX_INLINE_UNIFORM_BLOCK_DESCRIPTORS * MAX_INLINE_UNIFORM_BLOCK_SIZE,
      .integerDotProduct8BitUnsignedAccelerated = false,
      .integerDotProduct8BitSignedAccelerated = false,
      .integerDotProduct8BitMixedSignednessAccelerated = false,
      .integerDotProduct4x8BitPackedUnsignedAccelerated = PAN_ARCH >= 9,
      .integerDotProduct4x8BitPackedSignedAccelerated = PAN_ARCH >= 9,
      .integerDotProduct16BitUnsignedAccelerated = false,
      .integerDotProduct16BitSignedAccelerated = false,
      .integerDotProduct16BitMixedSignednessAccelerated = false,
      .integerDotProduct32BitUnsignedAccelerated = false,
      .integerDotProduct32BitSignedAccelerated = false,
      .integerDotProduct32BitMixedSignednessAccelerated = false,
      .integerDotProduct64BitUnsignedAccelerated = false,
      .integerDotProduct64BitSignedAccelerated = false,
      .integerDotProduct64BitMixedSignednessAccelerated = false,
      .integerDotProductAccumulatingSaturating8BitUnsignedAccelerated = false,
      .integerDotProductAccumulatingSaturating8BitSignedAccelerated = false,
      .integerDotProductAccumulatingSaturating8BitMixedSignednessAccelerated = false,
      .integerDotProductAccumulatingSaturating4x8BitPackedUnsignedAccelerated = PAN_ARCH >= 9,
      .integerDotProductAccumulatingSaturating4x8BitPackedSignedAccelerated = PAN_ARCH >= 9,
      .integerDotProductAccumulatingSaturating4x8BitPackedMixedSignednessAccelerated = false,
      .integerDotProductAccumulatingSaturating16BitUnsignedAccelerated = false,
      .integerDotProductAccumulatingSaturating16BitSignedAccelerated = false,
      .integerDotProductAccumulatingSaturating16BitMixedSignednessAccelerated = false,
      .integerDotProductAccumulatingSaturating32BitUnsignedAccelerated = false,
      .integerDotProductAccumulatingSaturating32BitSignedAccelerated = false,
      .integerDotProductAccumulatingSaturating32BitMixedSignednessAccelerated = false,
      .integerDotProductAccumulatingSaturating64BitUnsignedAccelerated = false,
      .integerDotProductAccumulatingSaturating64BitSignedAccelerated = false,
      .integerDotProductAccumulatingSaturating64BitMixedSignednessAccelerated = false,
      .storageTexelBufferOffsetAlignmentBytes = 64,
      .storageTexelBufferOffsetSingleTexelAlignment = false,
      .uniformTexelBufferOffsetAlignmentBytes = 4,
      .uniformTexelBufferOffsetSingleTexelAlignment = true,
      .maxBufferSize = PANVK_MAX_BUFFER_SIZE,

      /* Vulkan 1.4 properties */
      .lineSubPixelPrecisionBits = 8,
      /* We will have to restrict this a bit for multiview */
      .maxVertexAttribDivisor = UINT32_MAX,
      .supportsNonZeroFirstInstance = true,
      .maxPushDescriptors = MAX_PUSH_DESCS,
      .dynamicRenderingLocalReadDepthStencilAttachments = true,
      .dynamicRenderingLocalReadMultisampledAttachments = true,
      .earlyFragmentMultisampleCoverageAfterSampleCounting = true,
      .earlyFragmentSampleMaskTestBeforeSampleCounting = true,
      .depthStencilSwizzleOneSupport = true,
      .polygonModePointSize = false,
      .nonStrictSinglePixelWideLinesUseParallelogram = false,
      .nonStrictWideLinesUseParallelogram = false,
      .blockTexelViewCompatibleMultipleLayers = true,
      .maxCombinedImageSamplerDescriptorCount = 1,
      /* We don't implement VK_KHR_fragment_shading_rate */
      .fragmentShadingRateClampCombinerInputs = false,
      .defaultRobustnessStorageBuffers =
         VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT,
      .defaultRobustnessUniformBuffers =
         VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT,
      .defaultRobustnessVertexInputs =
         VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT,
      .defaultRobustnessImages =
         VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_ROBUST_IMAGE_ACCESS_EXT,
      .identicalMemoryTypeRequirements = true,

      /* rk3588gpu-win：VK_KHR_acceleration_structure 的属性（设计第 5
       * 条）。三个上限与 D3D12 的三项相同
       * （D3D12_RAYTRACING_MAX_GEOMETRIES_PER_BOTTOM_LEVEL_ACCELERATION_STRUCTURE
       * 与 MAX_INSTANCES_PER_TOP_LEVEL_、MAX_PRIMITIVES_PER_BOTTOM_LEVEL_，
       * 2^24/2^24/2^29）；四个描述符上限取存储缓冲同组
       * 的上限（panvk_shader.h 的 MAX_PER_STAGE_STORAGE_BUFFERS 与
       * panvk_descriptor_set_layout.h 的 MAX_PER_SET_STORAGE_BUFFERS，v10 上都
       * 是 2^20）。草稿偏移的对齐取 128：与 Turnip 相同
       * （src/freedreno/vulkan/tu_device.cc:1489）；RADV 取 256（为了 DOOM 的
       * 兼容），D3D12 的 256 是 128 的倍数，不影响换算。 */
      .maxGeometryCount = 1ull << 24,
      .maxInstanceCount = 1ull << 24,
      .maxPrimitiveCount = 1ull << 29,
      .maxPerStageDescriptorAccelerationStructures =
         has_rt ? MAX_PER_STAGE_STORAGE_BUFFERS : 0,
      .maxPerStageDescriptorUpdateAfterBindAccelerationStructures =
         has_rt ? MAX_PER_STAGE_STORAGE_BUFFERS : 0,
      .maxDescriptorSetAccelerationStructures =
         has_rt ? MAX_PER_SET_STORAGE_BUFFERS : 0,
      .maxDescriptorSetUpdateAfterBindAccelerationStructures =
         has_rt ? MAX_PER_SET_STORAGE_BUFFERS : 0,
      .minAccelerationStructureScratchOffsetAlignment = has_rt ? 128 : 0,

      /* rk3588gpu-win：VK_KHR_ray_tracing_pipeline 的属性（取值照 lavapipe
       * 与 RADV：
       * mesa:src/gallium/frontends/lavapipe/lvp_device.c:1306-1315 与 RADV
       * mesa:src/amd/vulkan/radv_physical_device.c:2016-2025）。不报光追时八项
       * 全 0：扩展不报，应用不会读它们；写 0 避免留下看似可用的上限。
       *
       * - shaderGroupHandleSize 取 PANVK_RT_GROUP_HANDLE_SIZE（32），规范要求
       *   恰为 32，也是 GetRayTracingShaderGroupHandlesKHR 每组的步长。
       * - maxRayRecursionDepth 31：规范下限即 1，DXR 的上限也是 31；栈大小的
       *   公式（panvk_rt_stack.h）按它算最坏情况。
       * - maxShaderGroupStride 16384 与 shaderGroupHandleAlignment 16 照两家
       *   参考；规范的下限 4096 与上限 32。
       * - shaderGroupBaseAlignment 32：规范上限 64，两家参考取 32（lavapipe 的
       *   注释写明 Doom Eternal 在更小的对齐下出错）。
       * - maxRayDispatchInvocationCount 取规范下限 2^30（limits.adoc），派发的
       *   拒绝判据用同一个数（panvk_rt_launch.h 的
       *   PANVK_RT_MAX_DISPATCH_INVOCATIONS）。
       * - maxRayHitAttributeSize 32：命中属性按 32 字节的记录布局（规范下限 32）。
       * - shaderGroupHandleCaptureReplaySize 0：不报捕获重放特性，lavapipe 同。 */
      .shaderGroupHandleSize = has_rt ? PANVK_RT_GROUP_HANDLE_SIZE : 0,
      .maxRayRecursionDepth = has_rt ? 31 : 0,
      .maxShaderGroupStride = has_rt ? 16384 : 0,
      .shaderGroupBaseAlignment = has_rt ? 32 : 0,
      .shaderGroupHandleCaptureReplaySize = 0,
      .maxRayDispatchInvocationCount = has_rt ? (1u << 30) : 0,
      .shaderGroupHandleAlignment = has_rt ? 16 : 0,
      .maxRayHitAttributeSize = has_rt ? 32 : 0,

      /* rk3588gpu-win：VK_EXT_opacity_micromap 的属性。两项细分级上限取
       * DXR 的上限 12（DXR 第 5430 行），确实能构建到；不报扩展时写 0。 */
      .maxOpacity2StateSubdivisionLevel = has_rt ? 12 : 0,
      .maxOpacity4StateSubdivisionLevel = has_rt ? 12 : 0,

      /* rk3588gpu-win：VK_EXT_ray_tracing_invocation_reorder 的属性。重排提示报
       * 规范的空操作取值；着色器表下标是 32 位操作数，值守规范下限 2^28-1
       * （limits.adoc）。不报扩展时写 0。 */
      .rayTracingInvocationReorderReorderingHint =
         has_rt ? VK_RAY_TRACING_INVOCATION_REORDER_MODE_NONE_EXT : 0,
      .maxShaderBindingTableRecordIndex = has_rt ? (1u << 28) - 1 : 0,

      /* VK_KHR_pipeline_binary */
      .pipelineBinaryInternalCache = has_disk_cache,
      .pipelineBinaryInternalCacheControl = has_disk_cache,
      .pipelineBinaryPrefersInternalCache = has_disk_cache,
      .pipelineBinaryPrecompiledInternalCache = has_disk_cache,
      .pipelineBinaryCompressedData = false,

      /* VK_KHR_robustness2 */
      .robustStorageBufferAccessSizeAlignment = 1,
      .robustUniformBufferAccessSizeAlignment = 1,

      /* VK_EXT_shader_object */
      /* We do not currently support VK_EXT_shader_object but this is used
       * internally by vk_shader
       */
      .shaderBinaryVersion = 0,

      /* VK_KHR_maintenance7 */
      /* We don't implement VK_KHR_fragment_shading_rate */
      .robustFragmentShadingRateAttachmentAccess = false,
      .separateDepthStencilAttachmentAccess = false,
      .maxDescriptorSetTotalUniformBuffersDynamic = MAX_DYNAMIC_UNIFORM_BUFFERS,
      .maxDescriptorSetTotalStorageBuffersDynamic = MAX_DYNAMIC_STORAGE_BUFFERS,
      .maxDescriptorSetTotalBuffersDynamic = MAX_DYNAMIC_BUFFERS,
      .maxDescriptorSetUpdateAfterBindTotalUniformBuffersDynamic =
         PAN_ARCH >= 9 ? MAX_DYNAMIC_UNIFORM_BUFFERS : 0,
      .maxDescriptorSetUpdateAfterBindTotalStorageBuffersDynamic =
         PAN_ARCH >= 9 ? MAX_DYNAMIC_STORAGE_BUFFERS : 0,
      .maxDescriptorSetUpdateAfterBindTotalBuffersDynamic =
         PAN_ARCH >= 9 ? MAX_DYNAMIC_BUFFERS : 0,

      /* VK_KHR_maintenance9 */
      /* Sparse binding not supported yet. */
      .image2DViewOf3DSparse = false,
      .defaultVertexAttributeValue = VK_DEFAULT_VERTEX_ATTRIBUTE_VALUE_ZERO_ZERO_ZERO_ZERO_KHR,

      /* VK_EXT_custom_border_color */
      .maxCustomBorderColorSamplers = 32768,

      /* VK_EXT_graphics_pipeline_library */
      .graphicsPipelineLibraryFastLinking = true,
      .graphicsPipelineLibraryIndependentInterpolationDecoration = true,

      /* VK_EXT_provoking_vertex */
      .provokingVertexModePerPipeline = false,
      .transformFeedbackPreservesTriangleFanProvokingVertex = false,

      /* VK_KHR_fragment_shader_barycentric。rk3588gpu-win：rast 段的展开按首顶点的次序表
       * 取角（poly_rast_corner_offset 没有 provoking 入参），两种 provoking 模式
       * 用同一张表，所以报真：规范说这一位为真表示 last-vertex 模式的奇数条带也按
       * 首顶点表的次序 [参考: ext-src/vulkan-docs/chapters/limits.adoc:4879-4887；
       * 次序表 last-vertex 一行的条件见同目录 chapters/primsrast.adoc:2497-2510]。
       * 报假会让 provokingVertexLast 的奇数条带按第二张表取角，与 rast 段写的
       * 单位向量错位。 */
      .triStripVertexOrderIndependentOfProvokingVertex = VK_TRUE,

      /* VK_EXT_transform_feedback。rk3588gpu-win：扩展报存在，限制照 hk 填；
       * rk3588gpu-win：流输出查询与按字节数绘制实现后，后四项报 true。 */
      .maxTransformFeedbackStreams = has_gs ? 4 : 0,
      .maxTransformFeedbackBuffers = has_gs ? 4 : 0,
      .maxTransformFeedbackBufferSize = has_gs ? UINT32_MAX : 0,
      .maxTransformFeedbackStreamDataSize = has_gs ? 2048 : 0,
      .maxTransformFeedbackBufferDataSize = has_gs ? 512 : 0,
      .maxTransformFeedbackBufferDataStride = has_gs ? 2048 : 0,
      .transformFeedbackQueries = has_gs && has_xfb_queries,
      .transformFeedbackStreamsLinesTriangles = has_gs,
      .transformFeedbackRasterizationStreamSelect = has_gs,
      .transformFeedbackDraw = has_gs && has_xfb_draw,

      /* VK_ANDROID_native_buffer */
      .sharedImage = vk_android_get_front_buffer_usage() != 0,

      /* VK_ARM_shader_core_properties */
      .pixelRate = device->model->rates.pixel,
      .texelRate = device->model->rates.texel,
      .fmaRate = device->model->rates.fma,

      /* VK_KHR_compute_shader_derivatives。这一项描述网格与任务着色器能否使用四元组组
       * 与线性组两个导数执行方式，随网格开关报出。两个主段都降成计算着色器，求导走
       * 计算的线性组；四元组组由 NIR 把局部调用号重排成 2x2 块（panvk_vX_shader.c 的
       * shuffle_local_ids_for_quad_derivatives），重排之后的线性组与计算着色器同一
       * 代码生成。主段的输出槽按派发的工作组号定址、0 号调用仍是 0 号调用，重排不影响
       * 槽头与任务记录头的写，两段的降低与重排不冲突。 */
      .meshAndTaskShaderDerivatives = has_mesh,

      /* VK_ARM_shader_core_builtins */
      .shaderCoreMask = device->kmod.dev->props.shader_present,
      .shaderCoreCount = util_bitcount(device->kmod.dev->props.shader_present),
      .shaderWarpsPerCore = device->kmod.dev->props.max_threads_per_core /
                            (pan_subgroup_size(PAN_ARCH) * 2),

      /* VK_KHR_copy_memory_indirect。间接拷贝用计算子队列派发内核，命令流也
       * 由图形与计算两条队列都能发；不支持这一扩展时保持 0。 */
      .supportedQueues =
         PAN_ARCH >= 10 ? (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT) : 0,

      /* VK_KHR_cooperative_matrix。规范要求这一项只能有计算位；开关关着时
       * 保持 0，扩展也不报。 */
      .cooperativeMatrixSupportedStages =
         has_cmat ? VK_SHADER_STAGE_COMPUTE_BIT : 0,
   };

   /* rk3588gpu-win：网格着色（VK_EXT_mesh_shader）的属性。运行时的属性结构把各扩展的
    * 属性结构按字段平铺（生成的 vk_physical_device_properties.h），网格这一组的
    * 字段名与 VkPhysicalDeviceMeshShaderPropertiesEXT 相同，所以取值只有
    * panvk_mesh_fill_properties 一处，这里逐项抄写。开关关着时不填，各字段保持上面
    * 的缺省 0，与没有网格支持相同。NV 网格的属性和网格这一侧有同名字段，那几个字段
    * 随之取同值；VK_NV_mesh_shader 不报，应用查不到。 */
   if (has_mesh) {
      VkPhysicalDeviceMeshShaderPropertiesEXT mesh_props;

      panvk_mesh_fill_properties(&mesh_props, properties->maxFramebufferLayers,
                                 properties->maxMultiviewViewCount);

      properties->maxTaskWorkGroupTotalCount =
         mesh_props.maxTaskWorkGroupTotalCount;
      memcpy(properties->maxTaskWorkGroupCount, mesh_props.maxTaskWorkGroupCount,
             sizeof(mesh_props.maxTaskWorkGroupCount));
      properties->maxTaskWorkGroupInvocations =
         mesh_props.maxTaskWorkGroupInvocations;
      memcpy(properties->maxTaskWorkGroupSize, mesh_props.maxTaskWorkGroupSize,
             sizeof(mesh_props.maxTaskWorkGroupSize));
      properties->maxTaskPayloadSize = mesh_props.maxTaskPayloadSize;
      properties->maxTaskSharedMemorySize = mesh_props.maxTaskSharedMemorySize;
      properties->maxTaskPayloadAndSharedMemorySize =
         mesh_props.maxTaskPayloadAndSharedMemorySize;

      properties->maxMeshWorkGroupTotalCount =
         mesh_props.maxMeshWorkGroupTotalCount;
      memcpy(properties->maxMeshWorkGroupCount, mesh_props.maxMeshWorkGroupCount,
             sizeof(mesh_props.maxMeshWorkGroupCount));
      properties->maxMeshWorkGroupInvocations =
         mesh_props.maxMeshWorkGroupInvocations;
      memcpy(properties->maxMeshWorkGroupSize, mesh_props.maxMeshWorkGroupSize,
             sizeof(mesh_props.maxMeshWorkGroupSize));
      properties->maxMeshSharedMemorySize = mesh_props.maxMeshSharedMemorySize;
      properties->maxMeshPayloadAndSharedMemorySize =
         mesh_props.maxMeshPayloadAndSharedMemorySize;
      properties->maxMeshOutputMemorySize = mesh_props.maxMeshOutputMemorySize;
      properties->maxMeshPayloadAndOutputMemorySize =
         mesh_props.maxMeshPayloadAndOutputMemorySize;
      properties->maxMeshOutputComponents = mesh_props.maxMeshOutputComponents;
      properties->maxMeshOutputVertices = mesh_props.maxMeshOutputVertices;
      properties->maxMeshOutputPrimitives = mesh_props.maxMeshOutputPrimitives;
      properties->maxMeshOutputLayers = mesh_props.maxMeshOutputLayers;
      properties->maxMeshMultiviewViewCount =
         mesh_props.maxMeshMultiviewViewCount;
      properties->meshOutputPerVertexGranularity =
         mesh_props.meshOutputPerVertexGranularity;
      properties->meshOutputPerPrimitiveGranularity =
         mesh_props.meshOutputPerPrimitiveGranularity;

      properties->maxPreferredTaskWorkGroupInvocations =
         mesh_props.maxPreferredTaskWorkGroupInvocations;
      properties->maxPreferredMeshWorkGroupInvocations =
         mesh_props.maxPreferredMeshWorkGroupInvocations;
      properties->prefersLocalInvocationVertexOutput =
         mesh_props.prefersLocalInvocationVertexOutput;
      properties->prefersLocalInvocationPrimitiveOutput =
         mesh_props.prefersLocalInvocationPrimitiveOutput;
      properties->prefersCompactVertexOutput =
         mesh_props.prefersCompactVertexOutput;
      properties->prefersCompactPrimitiveOutput =
         mesh_props.prefersCompactPrimitiveOutput;
   }

   snprintf(properties->deviceName, sizeof(properties->deviceName), "%s",
            device->name);

   memcpy(properties->pipelineCacheUUID, device->cache_uuid, VK_UUID_SIZE);
   memcpy(properties->shaderBinaryUUID, device->cache_uuid, VK_UUID_SIZE);

   const struct {
      uint16_t vendor_id;
      uint32_t device_id;
      uint8_t pad[8];
   } dev_uuid = {
      .vendor_id = ARM_VENDOR_ID,
      .device_id = properties->deviceID,
   };

   STATIC_ASSERT(sizeof(dev_uuid) == VK_UUID_SIZE);
   memcpy(properties->deviceUUID, &dev_uuid, VK_UUID_SIZE);
   /* rk3588gpu-win：driverUUID 与 OpenCL 一侧（gallium 的
    * src/gallium/drivers/panfrost/pan_screen.c 的 panfrost_get_driver_uuid）
    * 同一串、同一取法，两侧对同一棵树算出的 16 字节相同。串与取法只有一份实现，
    * 在 src/panfrost/lib/pan_driver_uuid.h：PACKAGE_VERSION 与 MESA_GIT_SHA1
    * 直接相接，取摘要（本版 mesa 是 BLAKE3）的前 16 字节，不含编译时刻与构建目录。
    * 不取 driver_build_sha：那串由 PANVK_WIN_BUILD_ID_SEED 与五个架构的着色器
    * 布局快照派生（panvk_cache_uuid.h），OpenCL 一侧没有同样的输入，两个 DLL 的
    * 值永不相等。pipelineCacheUUID、shaderBinaryUUID 与
    * optimalTilingLayoutUUID 仍由 driver_build_sha 派生，见本函数上面与
    * 下面的赋值。 */
   pan_driver_uuid(NULL, 0, PACKAGE_VERSION, MESA_GIT_SHA1,
                   properties->driverUUID);

   snprintf(properties->driverName, VK_MAX_DRIVER_NAME_SIZE, "panvk");
   snprintf(properties->driverInfo, VK_MAX_DRIVER_INFO_SIZE,
            "Mesa " PACKAGE_VERSION MESA_GIT_SHA1);

   /* VK_EXT_sample_locations。rk3588gpu-win：属性只随开关给值，扩展不报时
    * 这些成员保持 0，应用查不到（没启用扩展就不能传查询结构）。表的 32 个槽位
    * 只够每像素一张表，网格报 1×1；坐标是 8:8 定点（1/256 像素），范围取换算
    * 一一对应的 0～255/256，见 panvk_sample_locations.h。sampleLocationSampleCounts
    * 与设备实际支持的采样数相与，只含 v10 有固定模式的采样数（pan_desc.h 的
    * pan_sample_pattern 没有 2 倍模式）。一个渲染通道实例内采样位置不变，
    * variableSampleLocations 报 false。 */
   if (has_sloc) {
      const VkSampleCountFlags pattern_counts =
         VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT |
         VK_SAMPLE_COUNT_8_BIT | VK_SAMPLE_COUNT_16_BIT;

      properties->sampleLocationSampleCounts = sample_counts & pattern_counts;
      properties->maxSampleLocationGridSize = (VkExtent2D){1, 1};
      properties->sampleLocationCoordinateRange[0] = 0.0f;
      properties->sampleLocationCoordinateRange[1] = 255.0f / 256.0f;
      properties->sampleLocationSubPixelBits = 8;
      properties->variableSampleLocations = false;
   }

#if !PANVK_WIN32
   /* VK_EXT_physical_device_drm */
   if (device->drm.primary_rdev) {
      properties->drmHasPrimary = true;
      properties->drmPrimaryMajor = major(device->drm.primary_rdev);
      properties->drmPrimaryMinor = minor(device->drm.primary_rdev);
   }
   if (device->drm.render_rdev) {
      properties->drmHasRender = true;
      properties->drmRenderMajor = major(device->drm.render_rdev);
      properties->drmRenderMinor = minor(device->drm.render_rdev);
   }
#endif

   /* VK_EXT_shader_module_identifier */
   STATIC_ASSERT(sizeof(vk_shaderModuleIdentifierAlgorithmUUID) ==
                 sizeof(properties->shaderModuleIdentifierAlgorithmUUID));
   memcpy(properties->shaderModuleIdentifierAlgorithmUUID,
          vk_shaderModuleIdentifierAlgorithmUUID,
          sizeof(properties->shaderModuleIdentifierAlgorithmUUID));

   /* VK_EXT_shader_long_vector：取规范规定的最小值 1024（limits.adoc 的
    * Required Limits 表）。panvk_get_spirv_options 把这项交给 SPIR-V 前端作为
    * 长向量分量数的上限，前端在 LongVectorEXT 打开时要求它不小于 1024。 */
   properties->maxVectorComponents = 1024;

   /* VK_EXT_host_image_copy */
   /* We don't use image layouts, advertise all of them */
   static VkImageLayout supported_host_copy_layouts[] = {
      VK_IMAGE_LAYOUT_GENERAL,
      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
      VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      VK_IMAGE_LAYOUT_PREINITIALIZED,

      /* Only if vk1.1+ is supported */
#if PAN_ARCH >= 10
      /*  Vulkan 1.1 */
      VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL,
      VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL,

      /*  Vulkan 1.2 */
      VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
      VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL,
      VK_IMAGE_LAYOUT_STENCIL_ATTACHMENT_OPTIMAL,
      VK_IMAGE_LAYOUT_STENCIL_READ_ONLY_OPTIMAL,

      /* Vulkan 1.3 */
      VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
      VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,

      /* Vulkan 1.4 */
      VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ,
#endif
   };
   properties->pCopySrcLayouts = supported_host_copy_layouts;
   properties->copySrcLayoutCount = ARRAY_SIZE(supported_host_copy_layouts);
   properties->pCopyDstLayouts = supported_host_copy_layouts;
   properties->copyDstLayoutCount = ARRAY_SIZE(supported_host_copy_layouts);
   /* All HW has the same tiling layout, key off build hash only */
   STATIC_ASSERT(sizeof(instance->driver_build_sha) >= VK_UUID_SIZE);
   memcpy(properties->optimalTilingLayoutUUID, instance->driver_build_sha,
          VK_UUID_SIZE);

   if (PANVK_DEBUG(STARTUP)) {
      mesa_logi("%s (%s) %s", properties->driverName, properties->deviceName,
                properties->driverInfo);
   }

   /* rk3588gpu-win：稀疏三项与绑定队列族报不报，每个物理设备写一行。报出时写页表
    * 更新由谁排序；不报时写第一处不满足的条件（架构、开关、传输层没有预留
    * 入口），上板据此核对。 */
#if PANVK_WIN32
   char sparse_reason[128] = "";

   if (panvk_has_sparse_binding(device, sparse_reason, sizeof(sparse_reason))) {
      mesa_logi("panvk: %s: sparse binding, sparse buffer and 2D image "
                "residency advertised (v%u): %s",
                properties->deviceName, PAN_ARCH, sparse_reason);
   } else {
      mesa_logi("panvk: %s: sparse binding not advertised: %s",
                properties->deviceName, sparse_reason);
   }
#endif
}
