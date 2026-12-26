/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-PVK-DEV
 *
 * 内部设备的 PC 单测（meson test，只 x64 host）：PanVK 的内部实例、物理设备与逻辑
 * 设备怎样由 D3D12 前端建。用真的 panvk 与真的 kmod 设备（传输换成
 * d3d12_fake_kmod.c 那张假表），只输出文本，不建窗口，不碰开发板。
 *
 * 覆盖：
 *   1. 内部实例不经加载器能建出来、能销毁；建出来的实例挂的是 PanVK 的适配器枚举钩子。
 *   2. 预设 kmod 设备时物理设备直接用它：设备交给物理设备之后被 PanVK 按销毁路径
 *      回收（分配器收到该指针的 free），期间没有再用它向内核查任何东西。
 *      这一条正是"预设时不调 pan_wddm_kmod_dev_create"的判据：按 LUID 另建的路径会
 *      覆盖 device->kmod.dev，那个指针就永远到不了分配器的 free。
 *   3. 不预设时仍按 LUID 建（开发板实测 LUID 0x00000000004455BA），
 *      PC 上没有本驱动的适配器，返回 VK_ERROR_INCOMPATIBLE_DRIVER 且 kmod.dev 仍为
 *      NULL；此时预设用的那个假设备没有被碰到，预设记号也没有被置上。
 *   4. 带 out_adopted 的那个入口：预设设备被采用之后失败，out_adopted 为真（kmod
 *      设备已由物理设备的失败路径销毁）；参数为空时 out_adopted 为假、预设设备没有
 *      被访问，管理权仍在调用方。
 *   5. 假适配器回开发板实测的 DEV_QUERY 应答时物理设备能建成；其上的逻辑设备沿用
 *      同一个 kmod 设备（kmod.dev 仍是预设那一个指针、没有多出 DEV_QUERY 的 Escape、
 *      dev_owned 为假），拆逻辑设备时这个设备一次也没有被销毁，最后由物理设备销毁。
 *      内部物理设备不打开盘上缓存：skip_disk_cache 为真、vk.disk_cache 为空（D3D12
 *      的着色器缓存走运行时的回调；本档构建打开了盘上缓存，不置这个记号时会建出
 *      缓存对象）。
 *   6. 启用特性：交集函数逐项核对（报告为真、为假，名单之外的
 *      特性不启用，参数为空拒绝）；假 kmod 设备上建出的内部逻辑设备，其
 *      enabled_features 与物理设备的报告按交集一致（一百零六项，含线框、深度钳制与
 *      裁剪、逻辑运算、独立混合、宽线、两种线、两项按实例步进率、maintenance8、
 *      maintenance9、longVector、fragmentShaderBarycentric、五项光线追踪的
 *      accelerationStructure、rayQuery、加速结构描述符的更新后绑定、
 *      rayTracingPipeline 与 rayTraversalPrimitiveCulling，以及末四项
 *      网格着色的 meshShader、taskShader、meshShaderQueries 与 multiviewMeshShader，
 *      二十六个设备扩展随之启用，第 21～38 项是着色器特性（含图像的 64 位原子），
 *      其后的三项是查询特性，再后
 *      五项是几何与多视口，再后是间接绘制、条件渲染、细分与变换反馈，再后三项是
 *      动态深度偏移、视图实例化与动态渲染，末三项是绘制路径的 maintenance5、
 *      extendedDynamicState 与 extendedDynamicState2，最后五项是计算导数的两项、
 *      shaderQuadControl、shaderMaximalReconvergence 与
 *      shaderStorageImageMultisample，第 94 项是 maintenance9，第 95 项是
 *      longVector，第 96 项是 fragmentShaderBarycentric，第 97～101 项是光线追踪的
 *      五项），
 *      几何与多视口那五项（geometryShader、shaderTessellationAndGeometryPointSize、
 *      multiViewport、shaderOutputViewportIndex、shaderOutputLayer）在 v10 且
 *      RK_VK_GS 不设时启用，查询三项（occlusionQueryPrecise、
 *      pipelineStatisticsQuery、hostQueryReset）随之启用，间接绘制与条件渲染四项
 *      （multiDrawIndirect、drawIndirectFirstInstance、drawIndirectCount、
 *      conditionalRendering）与变换反馈两项（transformFeedback、geometryStreams）
 *      在 v10 上启用，名单之外的特性（平滑线、
 *      细分）即使报告为真也没有启用；
 *      robustness2 的特性随 VK_KHR_robustness2 启用：第一台逻辑设备的名单里有这个
 *      扩展而没有 VK_EXT_robustness2，nullDescriptor 启用；
 *      特性报告为真而扩展不报告时的降级：对 VK_KHR_robustness2、VK_KHR_maintenance5、
 *      VK_EXT_extended_dynamic_state 与 VK_EXT_extended_dynamic_state2 逐个把物理
 *      设备对该扩展的报告暂时改为不报告，各建一台：名单里没有这个扩展，随它的
 *      特性结构交的项（nullDescriptor；maintenance5；extendedDynamicState；
 *      extendedDynamicState2 与 extendedDynamicState2PatchControlPoints）不启用
 *      （并写一行原因），其余各项与第一台相同；不报告
 *      VK_KHR_shader_maximal_reconvergence 时，依赖它的 VK_KHR_shader_quad_control
 *      也不启用，两项特性收成假，判定停在 6.6；不报告 VK_EXT_shader_long_vector
 *      时 longVector 不启用，着色器能力回到假与 4 个分量，判定停在 6.8，条件名
 *      longVector；
 *      图形能力的查询与启用表、物理设备的顶点输入属性一致（max_viewports 为 16）；
 *      着色器能力的查询与启用表、物理设备的子组与反规格化属性一致；
 *      后端表（d3d12_device_panvk.c 装出的 d3d12_device_backend_panvk）的
 *      shader_caps 一项在同一个逻辑设备上回真、波宽 16，交回的判定输入与按架构
 *      10 的表值逐字段相同，设备为空时回假；变换反馈三项与流输出统计查询经同一张
 *      表在渲染通道内绑四个空槽、开始与结束，并在流输出统计池上按流号 1 开始与
 *      结束一次查询；
 *      三个可选顶点缓冲格式在 v10 真设备上的能力与建管线一致性：RGBA4_UNORM 四种
 *      16 位 4444 格式支持采样与渲染目标但缓冲特性不含 VERTEX_BUFFER，
 *      DXGI_FORMAT_B4G4R4A4_UNORM 经 pfnCheckFormatSupport 回答无 VERTEX_BUFFER、
 *      建读取该格式的图形管线以 E_NOTIMPL 拒绝并写入原因行；B5G6R5_UNORM 与
 *      B5G5R5A1_UNORM 缓冲特性含 VERTEX_BUFFER，能力回答有该位且图形管线建成。
 *   7. 视频子表的实例（d3d12_video_res_panvk.c 装出的 d3d12_panvk_video_backend）
 *      把延后段的四项都装上：CPU 信号、CPU 等待、暂存块的建与拆都非空。不需要设备。
 *   8. 多重采样存储图像：假 kmod 设备是 v10，PanVK 报
 *      shaderStorageImageMultisample，storageImageSampleCounts 取彩色图像那一组；
 *      二维最优格式带存储用途时，能做存储图像的格式报多重采样，不能做存储图像的
 *      格式报单采样；4 倍 8x8 的 R32_UINT 存储图像与它的存储视图能建出。
 *   9. 计算着色器导数：假 kmod 设备是 v10，物理设备报告
 *      VK_KHR_compute_shader_derivatives 扩展与它的两个特性
 *      computeDerivativeGroupQuads、computeDerivativeGroupLinear；属性
 *      meshAndTaskShaderDerivatives、扩展 VK_EXT_mesh_shader 与特性 meshShader、
 *      taskShader、meshShaderQueries、multiviewMeshShader 随 PanVK 的网格开关报出
 *      （缺省打开，RK_VK_MESH=0 关闭），内部设备随报告启用这个扩展与这四个特性；子组阶段在网格开关打开时多出任务与网格两位，
 *      判定只用顶点、外壳、域、几何、片元与计算六位。
 *  10. GPU 地址的两本账（模块文档 memory/gpu-va/）：另建一台内部逻辑设备，
 *      memory_import_ex 的 APP_DATA 地址在首窗外的数据窗里、INTERNAL 在首窗里，
 *      放掉后两个堆的已用量回到原值；address_stats 的各字段，最大空洞只在要求时
 *      填；首窗外另一个 4 GiB 窗里的预留范围按地址开出数据窗、按给定地址导入来源
 *      POOL，放掉后回预留池；4 GiB 以下的范围丢弃但回真、不占地址。
 *
 * 第 2、4 条那一档走不到建成的日志行：假传输回的是全 0 的 DEV_QUERY 应答，
 * props.gpu_id 为 0，物理设备在查 GPU 型号处停下（"Unknown gpu_id"），返返回
 * VK_ERROR_INCOMPATIBLE_DRIVER。这正是那几条要看的：create_kmod_dev 已经采用预设
 * 设备、返回成功，后面的失败与此无关。
 *
 * 不预设时逻辑设备的建拆在 PC 上走不到：create_device 要调 pan_wddm_kmod_dev_create，
 * 本机没有本驱动的适配器，它在开适配器处就失败。那一档按代码结构
 * 与 vulkan_panfrost.dll 的导出一致性核对，这里只核物理设备的记号。
 *
 * 末行 RESULT PASS，退出码非 0 表示失败。
 */

#include <stdio.h>

#include "vk_alloc.h"

#include "panvk_instance.h"
#include "panvk_physical_device.h"
#include "panvk_device.h"

/* rk3588gpu-win：完整 vk_queue（遍历设备的队列链表读 poly heap 地址）
 * 与 pan_arch（按架构分派读地址的原型）。 */
#include "pan_model.h"
#include "vk_queue.h"

/* 跨队列 GPU 等待的用例按后端同一取法读队列完成时间线的监视栅栏句柄。 */
#include "vk_semaphore.h"
#include "vk_wddm_sync.h"

/* 被本模块调用的入口。原型在 panvk_d3d12.h（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/），
 * 用例按那个头包含，不自行声明：原型改了，这里跟着编译期报错。 */
#include "panvk_d3d12.h"

/* 前端设备对象（d3d12_device.h）与后端表（d3d12_device_backend_panvk）：经表核对
 * 装出的着色器能力一项与三个可选顶点缓冲格式的能力、建管线一致性。 */
#include "d3d12_device.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_present_backend.h"
#include "d3d12_rt_backend.h"
#include "d3d12_shader_backend.h"
#include "d3d12_sparse_backend.h"
#include "d3d12_layout_rules.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_dxil_program.h"
#include "d3d12_element_layout.h"
#include "d3d12_format_support.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_root_signature.h"
#include "d3d12_caps_rules.h"
#include "d3d12_shader.h"
#include "d3d12_state_objects.h"
#include "d3d12_sm_rules.h"

#include <assert.h>

/* 判定输入的子组阶段位与 Vulkan 的位值相同：内部设备把 subgroupSupportedStages
 * 原样交给判定，表值按这组常量写。 */
static_assert(D3D12_SM_STAGE_VERTEX == VK_SHADER_STAGE_VERTEX_BIT,
              "vertex stage bit");
static_assert(D3D12_SM_STAGE_TESS_CTRL ==
                 VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
              "tess control stage bit");
static_assert(D3D12_SM_STAGE_TESS_EVAL ==
                 VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
              "tess eval stage bit");
static_assert(D3D12_SM_STAGE_GEOMETRY == VK_SHADER_STAGE_GEOMETRY_BIT,
              "geometry stage bit");

VKAPI_ATTR void VKAPI_CALL
panvk_GetPhysicalDeviceFormatProperties2(VkPhysicalDevice physicalDevice,
                                         VkFormat format,
                                         VkFormatProperties2 *pFormatProperties);

/* 图像格式查询（采样数掩码）：PanVK 的物理设备报告的 storageImageSampleCounts
 * 与这一入口出自同一份实现。PanVK 的头只经 panvk_entrypoints 取地址、不给原型，
 * 用例直接调用，因此与上面那个入口同样在此声明。 */
VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceImageFormatProperties2(
   VkPhysicalDevice physicalDevice,
   const VkPhysicalDeviceImageFormatInfo2 *pImageFormatInfo,
   VkImageFormatProperties2 *pImageFormatProperties);

/* 视频子表的定义与它的 PanVK 实例 d3d12_panvk_video_backend：核对延后段的四项。 */
#include "d3d12_video_backend.h"

/* 假 kmod 设备（原在本文件里，编译接入的单测也要用，移到公共模块）。
 * 状态里有 1 MiB 的假映射区，放静态区不放栈上。 */
#include "d3d12_fake_kmod.h"

/* 假后端（后端表层）：稀疏一节的记录与失败注入。 */
#include "d3d12_fake_backend.h"

/* 假 kmod 设备的队列与同步部分，以及它上面的 PanVK 队列用例（模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/）。 */
#include "d3d12_fake_kmod_queue.h"

/* 视频上下文的私有数据（RKG_VID_CTX_PRIV）与它的魔数：视频队列用例的记录按它
 * 认出视频上下文。 */
#include "rk3588gpu_wddm.h"

int d3d12_queue_panvk_cases(struct panvk_device *ldev);

/* 呈现要的两个句柄的用例（D12-PRES-FLIP 的 PanVK 一侧，模块文档
 * rk3588gpu-win/docs/d3d12/present/flip-present/）。 */
int d3d12_present_panvk_cases(struct panvk_device *ldev);
int d3d12_bind_panvk_cases(struct panvk_device *ldev);
int d3d12_texture_panvk_cases(struct panvk_device *ldev);

/* 渲染通道三项入口的用例（D12-RT-PASS 的 PanVK 一侧，模块文档
 * rk3588gpu-win/docs/d3d12/render-targets/pass-inference/）。 */
int d3d12_draw_panvk_cases(struct panvk_device *ldev);

/* 命令池与命令缓冲的用例（D12-CMD-HOOK 的 PanVK 一侧，模块文档
 * rk3588gpu-win/docs/d3d12/commands/cmdbuf-hook/）。 */
int d3d12_cmd_panvk_cases(struct panvk_device *ldev);

static struct d3d12_fake_kmod fk;

static int failures;

#define CHECK(cond, what)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   %s\n", what);                                          \
      } else {                                                                 \
         printf("  FAIL %s\n", what);                                          \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* PanVK 两个总开关在本进程的结论。按驱动的规则算，不读驱动的结论：假 kmod 设备是
 * v10；几何着色器开关（RK_VK_GS）只有取值正好是 "0" 才关闭，未设与其它取值都打开
 * （panvk_vX_physical_device.c 的 panvk_gs_enabled_init）；网格着色开关
 * （RK_VK_MESH）同样只有取值正好是 "0" 才关闭，并且要 v10 与几何着色器开关打开
 * （panvk_mesh_caps.h 的 panvk_mesh_shader_enabled）。 */
static bool
panvk_gs_switch_on(void)
{
   const char *env = getenv("RK_VK_GS");

   return env == NULL || strcmp(env, "0") != 0;
}

static bool
panvk_mesh_switch_on(void)
{
   const char *env = getenv("RK_VK_MESH");

   return panvk_gs_switch_on() && (env == NULL || strcmp(env, "0") != 0);
}

/* 公共假 kmod 设备 full_xport 自带的 Escape（DEV_QUERY 应答与 fk.escapes 记账），
 * 挂上队列部分之前从表里取下，队列部分不认领的 Escape 交给它。 */
static NTSTATUS (*fk_escape)(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext);

static NTSTATUS
queue_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   /* 队列与同步部分的 Escape（tiler heap 建毁、组状态）先交给它；它认领时
    * 不再计入 DEV_QUERY 次数。 */
   if (d3d12_fake_kmod_queue_escape(ctx, args, hcontext))
      return 0;
   return fk_escape(ctx, args, hcontext);
}

/* ---- 视频上下文的记录（视频队列用例用） ------------------------------------ */

/* 第 15 条视频队列用例要核对四个视频上下文的节点序、单元号与拆除次序。建拆上下文
 * 走假传输的 create_context_virtual 与 destroy_context；这里在队列部分的假实现
 * 外面再包一层，只记 RKG_VID_CTX_PRIV 认出的视频上下文（PanVK 队列自己的上下文
 * 不记，按句柄与记录的对照过滤）。 */
#define VIDEO_CTX_RECORDS 16

static struct {
   uint32_t node;
   uint32_t unit;
   uint64_t hcontext;
} video_ctx_log[VIDEO_CTX_RECORDS];
static int video_ctx_create_count;
static uint64_t video_ctx_destroy_log[VIDEO_CTX_RECORDS];
static int video_ctx_destroy_count;
static NTSTATUS (*video_ctx_create_orig)(void *ctx,
                                         D3DKMT_CREATECONTEXTVIRTUAL *args,
                                         uint64_t *out_hcontext);
static NTSTATUS (*video_ctx_destroy_orig)(void *ctx, uint64_t hcontext);
static NTSTATUS (*video_ctx_map_orig)(void *ctx,
                                      D3DDDI_MAPGPUVIRTUALADDRESS *args);

/* 第 16 条用例的注入：从下一次建上下文起，第 nth 次调用 create_context_virtual
 * （从 1 起，视频上下文与 PanVK 队列的上下文一起数）返回 STATUS_INSUFFICIENT_RESOURCES。
 * 用这个码而不是 STATUS_INVALID_PARAMETER：kmod 对后者有 EngineAffinity 重试，注入
 * 会被重试掩掉。nth 为 0 取消。 */
#define VIDEO_CTX_FAIL_STATUS ((NTSTATUS)0xC000009AL)

static int video_ctx_fail_create_nth;
static int video_ctx_fail_create_calls;

void
d3d12_panvk_device_fail_context_create_nth(int nth)
{
   video_ctx_fail_create_nth = nth;
   video_ctx_fail_create_calls = 0;
}

static NTSTATUS
video_ctx_record_create(void *ctx, D3DKMT_CREATECONTEXTVIRTUAL *args,
                        uint64_t *out_hcontext)
{
   NTSTATUS nt;

   if (video_ctx_fail_create_nth > 0 &&
       ++video_ctx_fail_create_calls == video_ctx_fail_create_nth) {
      if (out_hcontext != NULL)
         *out_hcontext = 0;
      return VIDEO_CTX_FAIL_STATUS;
   }

   nt = video_ctx_create_orig(ctx, args, out_hcontext);

   if (nt == 0 && args != NULL && args->pPrivateDriverData != NULL &&
       args->PrivateDriverDataSize >= sizeof(RKG_VID_CTX_PRIV) &&
       ((const RKG_VID_CTX_PRIV *)args->pPrivateDriverData)->Magic ==
          RKG_VID_CTX_PRIV_MAGIC) {
      const RKG_VID_CTX_PRIV *priv = args->pPrivateDriverData;

      if (video_ctx_create_count < VIDEO_CTX_RECORDS) {
         video_ctx_log[video_ctx_create_count].node = args->NodeOrdinal;
         video_ctx_log[video_ctx_create_count].unit = priv->Unit;
         video_ctx_log[video_ctx_create_count].hcontext =
            out_hcontext != NULL ? *out_hcontext : 0;
      }
      video_ctx_create_count++;
   }
   return nt;
}

static NTSTATUS
video_ctx_record_destroy(void *ctx, uint64_t hcontext)
{
   NTSTATUS nt = video_ctx_destroy_orig(ctx, hcontext);
   int i;

   if (nt == 0) {
      for (i = 0; i < video_ctx_create_count && i < VIDEO_CTX_RECORDS; i++) {
         if (video_ctx_log[i].hcontext == hcontext) {
            if (video_ctx_destroy_count < VIDEO_CTX_RECORDS)
               video_ctx_destroy_log[video_ctx_destroy_count] = hcontext;
            video_ctx_destroy_count++;
            break;
         }
      }
   }
   return nt;
}

void
d3d12_panvk_device_video_ctx_reset(void)
{
   memset(video_ctx_log, 0, sizeof(video_ctx_log));
   memset(video_ctx_destroy_log, 0, sizeof(video_ctx_destroy_log));
   video_ctx_create_count = 0;
   video_ctx_destroy_count = 0;
}

int
d3d12_panvk_device_video_ctx_create_count(void)
{
   return video_ctx_create_count;
}

uint32_t
d3d12_panvk_device_video_ctx_create_node(int i)
{
   return i >= 0 && i < video_ctx_create_count && i < VIDEO_CTX_RECORDS
             ? video_ctx_log[i].node
             : 0;
}

uint32_t
d3d12_panvk_device_video_ctx_create_unit(int i)
{
   return i >= 0 && i < video_ctx_create_count && i < VIDEO_CTX_RECORDS
             ? video_ctx_log[i].unit
             : 0;
}

uint64_t
d3d12_panvk_device_video_ctx_create_handle(int i)
{
   return i >= 0 && i < video_ctx_create_count && i < VIDEO_CTX_RECORDS
             ? video_ctx_log[i].hcontext
             : 0;
}

int
d3d12_panvk_device_video_ctx_destroy_count(void)
{
   return video_ctx_destroy_count;
}

uint64_t
d3d12_panvk_device_video_ctx_destroy_handle(int i)
{
   return i >= 0 && i < video_ctx_destroy_count && i < VIDEO_CTX_RECORDS
             ? video_ctx_destroy_log[i]
             : 0;
}

/* 假 VidMm 映射命令缓冲时回的地址：d3d12_fake_kmod.c 的 map_gpu_virtual_address 照
 * 原样返回 BaseAddress（0），而 kmod 的视频一层按"0 不是合法地址"判失败，4 个视频
 * 上下文因此无法创建。这里只对视频命令缓冲那一种映射（16 页、NOEXEC、可写）补一个
 * 非 0 的假地址，其它映射不变。 */
static uint64_t video_map_next_va = 0x40000000u;

static NTSTATUS
video_map_record(void *ctx, D3DDDI_MAPGPUVIRTUALADDRESS *args)
{
   NTSTATUS nt = video_ctx_map_orig(ctx, args);

   if (nt == 0 && args != NULL && args->VirtualAddress == 0 &&
       args->SizeInPages == 16 && args->DriverProtection == RKG_PROT_NOEXEC) {
      args->VirtualAddress = video_map_next_va;
      video_map_next_va += 0x10000u;
   }
   return nt;
}

/* 把队列与同步部分挂到 fk.full_xport 上：建拆上下文、提交、监视栅栏、GPU/CPU
 * 信号与等待、tiler heap 与组状态的 Escape，以及按分配的内存映射。只给第 5 条
 * 用；公共假 kmod 设备本身不带队列部分，编译接入的单测不受影响。 */
static void
attach_queue_part(void)
{
   fk_escape = fk.full_xport.escape;
   fk.full_xport.escape = queue_escape;
   d3d12_fake_kmod_queue_fill(&fk.full_xport);
   /* 视频上下文的记录包在队列部分的假实现外面；视频命令缓冲的映射补一个非 0 的
    * 假地址。 */
   video_ctx_create_orig = fk.full_xport.create_context_virtual;
   video_ctx_destroy_orig = fk.full_xport.destroy_context;
   fk.full_xport.create_context_virtual = video_ctx_record_create;
   fk.full_xport.destroy_context = video_ctx_record_destroy;
   video_ctx_map_orig = fk.full_xport.map_gpu_virtual_address;
   fk.full_xport.map_gpu_virtual_address = video_map_record;
}

/* ---- 启用特性 ------------------------------------------- */

/* 交集名单的项数。与 panvk_d3d12.h 的 PANVK_D3D12_ENABLED_FEATURE_COUNT 相同，
 * 这里单写一份：名单改了而本文件没跟着改时，case_enabled_features_intersect
 * 开头的核对失败。 */
#define WISHLIST_COUNT 106u

/* 交集名单的一百零六项在 vk_features 里的字段的地址，次序同
 * panvk_d3d12_enabled_feature_values。逐项核交集：报告为真才启用。 */
static bool *
wishlist_field(struct vk_features *f, uint32_t i)
{
   bool *const fields[WISHLIST_COUNT] = {
      &f->nullDescriptor,
      &f->vertexPipelineStoresAndAtomics,
      &f->fragmentStoresAndAtomics,
      &f->shaderClipDistance,
      &f->shaderCullDistance,
      &f->sampleRateShading,
      &f->shaderStorageImageReadWithoutFormat,
      &f->shaderStorageImageWriteWithoutFormat,
      &f->dualSrcBlend,
      &f->fillModeNonSolid,
      &f->depthClamp,
      &f->independentBlend,
      &f->logicOp,
      &f->wideLines,
      &f->depthClipEnable,
      &f->rectangularLines,
      &f->bresenhamLines,
      &f->vertexAttributeInstanceRateDivisor,
      &f->vertexAttributeInstanceRateZeroDivisor,
      &f->maintenance8,
      &f->shaderInt64,
      &f->shaderInt16,
      &f->shaderFloat16,
      &f->shaderInt8,
      &f->storageBuffer16BitAccess,
      &f->uniformAndStorageBuffer16BitAccess,
      &f->storageBuffer8BitAccess,
      &f->uniformAndStorageBuffer8BitAccess,
      &f->shaderBufferInt64Atomics,
      &f->shaderSharedInt64Atomics,
      &f->shaderImageInt64Atomics,
      &f->scalarBlockLayout,
      &f->uniformBufferStandardLayout,
      &f->shaderSubgroupExtendedTypes,
      &f->subgroupSizeControl,
      &f->computeFullSubgroups,
      &f->shaderIntegerDotProduct,
      &f->shaderDemoteToHelperInvocation,
      &f->occlusionQueryPrecise,
      &f->pipelineStatisticsQuery,
      &f->hostQueryReset,
      &f->geometryShader,
      &f->shaderTessellationAndGeometryPointSize,
      &f->multiViewport,
      &f->shaderOutputViewportIndex,
      &f->shaderOutputLayer,
      &f->shaderImageGatherExtended,
      &f->imageCubeArray,
      &f->shaderUniformBufferArrayDynamicIndexing,
      &f->shaderSampledImageArrayDynamicIndexing,
      &f->shaderStorageBufferArrayDynamicIndexing,
      &f->shaderStorageImageArrayDynamicIndexing,
      &f->shaderDrawParameters,
      &f->runtimeDescriptorArray,
      &f->shaderUniformTexelBufferArrayDynamicIndexing,
      &f->shaderStorageTexelBufferArrayDynamicIndexing,
      &f->shaderUniformBufferArrayNonUniformIndexing,
      &f->shaderSampledImageArrayNonUniformIndexing,
      &f->shaderStorageBufferArrayNonUniformIndexing,
      &f->shaderStorageImageArrayNonUniformIndexing,
      &f->shaderUniformTexelBufferArrayNonUniformIndexing,
      &f->shaderStorageTexelBufferArrayNonUniformIndexing,
      &f->bufferDeviceAddress,
      &f->vulkanMemoryModel,
      &f->vulkanMemoryModelDeviceScope,
      &f->descriptorBindingUniformBufferUpdateAfterBind,
      &f->descriptorBindingSampledImageUpdateAfterBind,
      &f->descriptorBindingStorageImageUpdateAfterBind,
      &f->descriptorBindingStorageBufferUpdateAfterBind,
      &f->descriptorBindingUniformTexelBufferUpdateAfterBind,
      &f->descriptorBindingStorageTexelBufferUpdateAfterBind,
      &f->descriptorBindingPartiallyBound,
      &f->descriptorBindingVariableDescriptorCount,
      &f->mutableDescriptorType,
      &f->multiDrawIndirect,
      &f->drawIndirectFirstInstance,
      &f->drawIndirectCount,
      &f->conditionalRendering,
      &f->tessellationShader,
      &f->extendedDynamicState2PatchControlPoints,
      &f->transformFeedback,
      &f->geometryStreams,
      &f->depthBiasClamp,
      &f->multiview,
      &f->dynamicRendering,
      &f->maintenance5,
      &f->extendedDynamicState,
      &f->extendedDynamicState2,
      &f->computeDerivativeGroupLinear,
      &f->computeDerivativeGroupQuads,
      &f->shaderQuadControl,
      &f->shaderMaximalReconvergence,
      &f->shaderStorageImageMultisample,
      &f->maintenance9,
      &f->longVector,
      &f->fragmentShaderBarycentric,
      &f->accelerationStructure,
      &f->rayQuery,
      &f->descriptorBindingAccelerationStructureUpdateAfterBind,
      &f->rayTracingPipeline,
      &f->rayTracingPipelineTraceRaysIndirect2,
      &f->rayTraversalPrimitiveCulling,
      &f->meshShader,
      &f->taskShader,
      &f->meshShaderQueries,
      &f->multiviewMeshShader,
   };

   return fields[i];
}

static void
set_wishlist(struct vk_features *f, bool value)
{
   for (uint32_t i = 0; i < WISHLIST_COUNT; i++)
      *wishlist_field(f, i) = value;
}

/* 交集的一百零六项取值，按 panvk_d3d12_enabled_feature_values 的次序读出。 */
static void
read_intersection(const struct panvk_d3d12_enabled_features *f,
                  bool values[WISHLIST_COUNT])
{
   values[0] = f->null_descriptor;
   values[1] = f->core.vertexPipelineStoresAndAtomics;
   values[2] = f->core.fragmentStoresAndAtomics;
   values[3] = f->core.shaderClipDistance;
   values[4] = f->core.shaderCullDistance;
   values[5] = f->core.sampleRateShading;
   values[6] = f->core.shaderStorageImageReadWithoutFormat;
   values[7] = f->core.shaderStorageImageWriteWithoutFormat;
   values[8] = f->core.dualSrcBlend;
   values[9] = f->core.fillModeNonSolid;
   values[10] = f->core.depthClamp;
   values[11] = f->core.independentBlend;
   values[12] = f->core.logicOp;
   values[13] = f->core.wideLines;
   values[14] = f->depth_clip_enable;
   values[15] = f->rectangular_lines;
   values[16] = f->bresenham_lines;
   values[17] = f->vertex_attribute_instance_rate_divisor;
   values[18] = f->vertex_attribute_instance_rate_zero_divisor;
   values[19] = f->maintenance8;
   values[20] = f->core.shaderInt64;
   values[21] = f->core.shaderInt16;
   values[22] = f->shader_float16;
   values[23] = f->shader_int8;
   values[24] = f->storage_buffer_16bit_access;
   values[25] = f->uniform_and_storage_buffer_16bit_access;
   values[26] = f->storage_buffer_8bit_access;
   values[27] = f->uniform_and_storage_buffer_8bit_access;
   values[28] = f->shader_buffer_int64_atomics;
   values[29] = f->shader_shared_int64_atomics;
   values[30] = f->shader_image_int64_atomics;
   values[31] = f->scalar_block_layout;
   values[32] = f->uniform_buffer_standard_layout;
   values[33] = f->shader_subgroup_extended_types;
   values[34] = f->subgroup_size_control;
   values[35] = f->compute_full_subgroups;
   values[36] = f->shader_integer_dot_product;
   values[37] = f->shader_demote_to_helper_invocation;
   values[38] = f->core.occlusionQueryPrecise;
   values[39] = f->core.pipelineStatisticsQuery;
   values[40] = f->host_query_reset;
   values[41] = f->core.geometryShader;
   values[42] = f->core.shaderTessellationAndGeometryPointSize;
   values[43] = f->core.multiViewport;
   values[44] = f->shader_output_viewport_index;
   values[45] = f->shader_output_layer;
   values[46] = f->core.shaderImageGatherExtended;
   values[47] = f->core.imageCubeArray;
   values[48] = f->core.shaderUniformBufferArrayDynamicIndexing;
   values[49] = f->core.shaderSampledImageArrayDynamicIndexing;
   values[50] = f->core.shaderStorageBufferArrayDynamicIndexing;
   values[51] = f->core.shaderStorageImageArrayDynamicIndexing;
   values[52] = f->shader_draw_parameters;
   values[53] = f->runtime_descriptor_array;
   values[54] = f->shader_uniform_texel_buffer_array_dynamic_indexing;
   values[55] = f->shader_storage_texel_buffer_array_dynamic_indexing;
   values[56] = f->shader_uniform_buffer_array_non_uniform_indexing;
   values[57] = f->shader_sampled_image_array_non_uniform_indexing;
   values[58] = f->shader_storage_buffer_array_non_uniform_indexing;
   values[59] = f->shader_storage_image_array_non_uniform_indexing;
   values[60] = f->shader_uniform_texel_buffer_array_non_uniform_indexing;
   values[61] = f->shader_storage_texel_buffer_array_non_uniform_indexing;
   values[62] = f->buffer_device_address;
   values[63] = f->vulkan_memory_model;
   values[64] = f->vulkan_memory_model_device_scope;
   values[65] = f->descriptor_binding_uniform_buffer_update_after_bind;
   values[66] = f->descriptor_binding_sampled_image_update_after_bind;
   values[67] = f->descriptor_binding_storage_image_update_after_bind;
   values[68] = f->descriptor_binding_storage_buffer_update_after_bind;
   values[69] = f->descriptor_binding_uniform_texel_buffer_update_after_bind;
   values[70] = f->descriptor_binding_storage_texel_buffer_update_after_bind;
   values[71] = f->descriptor_binding_partially_bound;
   values[72] = f->descriptor_binding_variable_descriptor_count;
   values[73] = f->mutable_descriptor_type;
   values[74] = f->multi_draw_indirect;
   values[75] = f->draw_indirect_first_instance;
   values[76] = f->draw_indirect_count;
   values[77] = f->conditional_rendering;
   values[78] = f->core.tessellationShader;
   values[79] = f->extended_dynamic_state2_patch_control_points;
   values[80] = f->transform_feedback;
   values[81] = f->geometry_streams;
   values[82] = f->core.depthBiasClamp;
   values[83] = f->multiview;
   values[84] = f->dynamic_rendering;
   values[85] = f->maintenance5;
   values[86] = f->extended_dynamic_state;
   values[87] = f->extended_dynamic_state2;
   values[88] = f->compute_derivative_group_linear;
   values[89] = f->compute_derivative_group_quads;
   values[90] = f->shader_quad_control;
   values[91] = f->shader_maximal_reconvergence;
   values[92] = f->core.shaderStorageImageMultisample;
   values[93] = f->maintenance9;
   values[94] = f->long_vector;
   values[95] = f->fragment_shader_barycentric;
   values[96] = f->acceleration_structure;
   values[97] = f->ray_query;
   values[98] = f->descriptor_binding_acceleration_structure_update_after_bind;
   values[99] = f->ray_tracing_pipeline;
   values[100] = f->ray_tracing_pipeline_trace_rays_indirect2;
   values[101] = f->ray_traversal_primitive_culling;
   values[102] = f->mesh_shader;
   values[103] = f->task_shader;
   values[104] = f->mesh_shader_queries;
   values[105] = f->multiview_mesh_shader;
}

static const char *const wishlist_names[WISHLIST_COUNT] = {
   "nullDescriptor",
   "vertexPipelineStoresAndAtomics",
   "fragmentStoresAndAtomics",
   "shaderClipDistance",
   "shaderCullDistance",
   "sampleRateShading",
   "shaderStorageImageReadWithoutFormat",
   "shaderStorageImageWriteWithoutFormat",
   "dualSrcBlend",
   "fillModeNonSolid",
   "depthClamp",
   "independentBlend",
   "logicOp",
   "wideLines",
   "depthClipEnable",
   "rectangularLines",
   "bresenhamLines",
   "vertexAttributeInstanceRateDivisor",
   "vertexAttributeInstanceRateZeroDivisor",
   "maintenance8",
   "shaderInt64",
   "shaderInt16",
   "shaderFloat16",
   "shaderInt8",
   "storageBuffer16BitAccess",
   "uniformAndStorageBuffer16BitAccess",
   "storageBuffer8BitAccess",
   "uniformAndStorageBuffer8BitAccess",
   "shaderBufferInt64Atomics",
   "shaderSharedInt64Atomics",
   "shaderImageInt64Atomics",
   "scalarBlockLayout",
   "uniformBufferStandardLayout",
   "shaderSubgroupExtendedTypes",
   "subgroupSizeControl",
   "computeFullSubgroups",
   "shaderIntegerDotProduct",
   "shaderDemoteToHelperInvocation",
   "occlusionQueryPrecise",
   "pipelineStatisticsQuery",
   "hostQueryReset",
   "geometryShader",
   "shaderTessellationAndGeometryPointSize",
   "multiViewport",
   "shaderOutputViewportIndex",
   "shaderOutputLayer",
   "shaderImageGatherExtended",
   "imageCubeArray",
   "shaderUniformBufferArrayDynamicIndexing",
   "shaderSampledImageArrayDynamicIndexing",
   "shaderStorageBufferArrayDynamicIndexing",
   "shaderStorageImageArrayDynamicIndexing",
   "shaderDrawParameters",
   "runtimeDescriptorArray",
   "shaderUniformTexelBufferArrayDynamicIndexing",
   "shaderStorageTexelBufferArrayDynamicIndexing",
   "shaderUniformBufferArrayNonUniformIndexing",
   "shaderSampledImageArrayNonUniformIndexing",
   "shaderStorageBufferArrayNonUniformIndexing",
   "shaderStorageImageArrayNonUniformIndexing",
   "shaderUniformTexelBufferArrayNonUniformIndexing",
   "shaderStorageTexelBufferArrayNonUniformIndexing",
   "bufferDeviceAddress",
   "vulkanMemoryModel",
   "vulkanMemoryModelDeviceScope",
   "descriptorBindingUniformBufferUpdateAfterBind",
   "descriptorBindingSampledImageUpdateAfterBind",
   "descriptorBindingStorageImageUpdateAfterBind",
   "descriptorBindingStorageBufferUpdateAfterBind",
   "descriptorBindingUniformTexelBufferUpdateAfterBind",
   "descriptorBindingStorageTexelBufferUpdateAfterBind",
   "descriptorBindingPartiallyBound",
   "descriptorBindingVariableDescriptorCount",
   "mutableDescriptorType",
   "multiDrawIndirect",
   "drawIndirectFirstInstance",
   "drawIndirectCount",
   "conditionalRendering",
   "tessellationShader",
   "extendedDynamicState2PatchControlPoints",
   "transformFeedback",
   "geometryStreams",
   "depthBiasClamp",
   "multiview",
   "dynamicRendering",
   "maintenance5",
   "extendedDynamicState",
   "extendedDynamicState2",
   "computeDerivativeGroupLinear",
   "computeDerivativeGroupQuads",
   "shaderQuadControl",
   "shaderMaximalReconvergence",
   "shaderStorageImageMultisample",
   "maintenance9",
   "longVector",
   "fragmentShaderBarycentric",
   "accelerationStructure",
   "rayQuery",
   "descriptorBindingAccelerationStructureUpdateAfterBind",
   "rayTracingPipeline",
   "rayTracingPipelineTraceRaysIndirect2",
   "rayTraversalPrimitiveCulling",
   "meshShader",
   "taskShader",
   "meshShaderQueries",
   "multiviewMeshShader",
};

/* 交集函数逐项：报告全为真、全为假、逐项只留一个为真，以及名单之外的特性
 * （smoothLines、primitiveFragmentShadingRateMeshShader 等）报告为真也不启用；参数为空时
 * 拒绝。纯函数，不需要真设备。 */
static void
case_enabled_features_intersect(void)
{
   struct vk_features report;
   struct panvk_d3d12_enabled_features out;
   bool values[WISHLIST_COUNT];

   printf("  -- enabled features: intersection\n");

   CHECK(WISHLIST_COUNT == PANVK_D3D12_ENABLED_FEATURE_COUNT,
         "the wishlist of this test has as many entries as panvk_d3d12.h");

   /* 参数为空。 */
   memset(&report, 0, sizeof(report));
   CHECK(panvk_d3d12_internal_enabled_features(NULL, &out) ==
            VK_ERROR_INITIALIZATION_FAILED,
         "null report rejected");
   CHECK(panvk_d3d12_internal_enabled_features(&report, NULL) ==
            VK_ERROR_INITIALIZATION_FAILED,
         "null output rejected");

   /* 报告全为假：一百零六项全不启用。 */
   memset(&report, 0, sizeof(report));
   CHECK(panvk_d3d12_internal_enabled_features(&report, &out) == VK_SUCCESS,
         "all-false report accepted");
   read_intersection(&out, values);
   for (uint32_t i = 0; i < WISHLIST_COUNT; i++) {
      CHECK(!values[i], "all-false report enables nothing");
   }

   /* 报告全为真：一百零六项全启用。 */
   memset(&report, 0, sizeof(report));
   set_wishlist(&report, true);
   CHECK(panvk_d3d12_internal_enabled_features(&report, &out) == VK_SUCCESS,
         "all-true report accepted");
   read_intersection(&out, values);
   for (uint32_t i = 0; i < WISHLIST_COUNT; i++) {
      CHECK(values[i], "all-true report enables every wishlist feature");
   }

   /* 逐项：只留一项为真，交集恰好只有这一项。第 8 项 dualSrcBlend 是双源混合
    * 因子（SRC1 系列）要启用的特性。 */
   for (uint32_t i = 0; i < WISHLIST_COUNT; i++) {
      bool one[WISHLIST_COUNT];

      memset(&report, 0, sizeof(report));
      *wishlist_field(&report, i) = true;
      CHECK(panvk_d3d12_internal_enabled_features(&report, &out) == VK_SUCCESS,
            "single-feature report accepted");
      read_intersection(&out, one);
      for (uint32_t j = 0; j < WISHLIST_COUNT; j++) {
         CHECK(one[j] == (i == j), wishlist_names[j]);
      }
   }

   /* 名单之外：报告为真也不启用（这是交集而非"报告照抄"）。 */
   memset(&report, 0, sizeof(report));
   report.primitiveFragmentShadingRateMeshShader = true;
   report.smoothLines = true;
   report.robustBufferAccess2 = true;
   report.extendedDynamicState2LogicOp = true;
   CHECK(panvk_d3d12_internal_enabled_features(&report, &out) == VK_SUCCESS,
         "out-of-wishlist report accepted");
   read_intersection(&out, values);
   for (uint32_t i = 0; i < WISHLIST_COUNT; i++) {
      CHECK(!values[i], "out-of-wishlist features stay disabled");
   }
}

/* 假 kmod 设备（开发板实测应答）建出的物理设备上建内部逻辑设备，核对设备的
 * 启用特性：名单一百零六项与物理设备的报告一致（交集；PanVK 报告的二十六个扩展
 * 随之启用），名单之外的特性即使报告为真也没有启用；图形能力与着色器能力的查询与
 * 启用表一致。 */
static void
case_enabled_features_on_device(struct panvk_physical_device *phys,
                                struct panvk_device *ldev)
{
   struct panvk_d3d12_gfx_caps caps;

   printf("  -- enabled features: on the internal logical device\n");
   printf("  info sizeof(struct vk_physical_device): %zu bytes\n",
          sizeof(struct vk_physical_device));

   for (uint32_t i = 0; i < WISHLIST_COUNT; i++) {
      CHECK(*wishlist_field(&ldev->vk.enabled_features, i) ==
               *wishlist_field(&phys->vk.supported_features, i),
            wishlist_names[i]);
   }
   /* PanVK 的按架构文件报告这几项为真，内部设备因此启用它们。 */
   CHECK(ldev->vk.enabled_features.dualSrcBlend,
         "dualSrcBlend is reported by PanVK and enabled");
   CHECK(ldev->vk.enabled_features.depthClamp &&
            ldev->vk.enabled_features.depthClipEnable &&
            ldev->vk.enabled_features.independentBlend &&
            ldev->vk.enabled_features.logicOp &&
            ldev->vk.enabled_features.wideLines &&
            ldev->vk.enabled_features.rectangularLines &&
            ldev->vk.enabled_features.bresenhamLines,
         "depth clamp and clip, independent blend, logic op, wide, rectangular "
         "and Bresenham lines are reported by PanVK and enabled");
   CHECK(ldev->vk.enabled_extensions.EXT_depth_clip_enable &&
            ldev->vk.enabled_extensions.KHR_line_rasterization &&
            ldev->vk.enabled_extensions.KHR_vertex_attribute_divisor &&
            ldev->vk.enabled_extensions.KHR_maintenance8 &&
            ldev->vk.enabled_extensions.EXT_mutable_descriptor_type,
         "the extension features and mutable descriptors have their device "
         "extensions enabled");
   /* robustness2：它的特性结构只在它的扩展启用时挂进特性链，nullDescriptor 因此
    * 随 VK_KHR_robustness2 一起启用。VK_EXT_robustness2 已提升为这个扩展，本设备
    * 不经加载器与层，只启用提升后的名字。 */
   CHECK(ldev->vk.enabled_extensions.KHR_robustness2 &&
            !ldev->vk.enabled_extensions.EXT_robustness2 &&
            ldev->vk.enabled_features.nullDescriptor,
         "nullDescriptor is enabled together with VK_KHR_robustness2, and "
         "VK_EXT_robustness2 is not enabled");
   CHECK(ldev->vk.enabled_extensions.EXT_shader_viewport_index_layer ==
            (ldev->vk.enabled_features.shaderOutputViewportIndex &&
             ldev->vk.enabled_features.shaderOutputLayer),
         "the viewport-layer extension requires both Vulkan 1.2 output "
         "features");
   /* maintenance8：PanVK 在 Vulkan 1.1 起报告（panvk_vX_physical_device.c），
    * 纹理拷贝的深度模板与颜色之间的拷贝要用它。 */
   CHECK(ldev->vk.enabled_features.maintenance8,
         "maintenance8 is reported by PanVK and enabled");
   /* maintenance9：PanVK 同样报告它与扩展 VK_KHR_maintenance9（6.9 一级的 16 位与
    * 64 位位运算的向量形式要它），内部设备随扩展一起启用；建成行的启用特性倒数
    * 第二项是 maintenance9=1。 */
   CHECK(phys->vk.supported_extensions.KHR_maintenance9 &&
            ldev->vk.enabled_extensions.KHR_maintenance9 &&
            ldev->vk.enabled_features.maintenance9,
         "maintenance9 is reported by PanVK, enabled with "
         "VK_KHR_maintenance9");
   /* 长向量：PanVK 在各架构报告扩展 VK_EXT_shader_long_vector、特性 longVector 与
    * 属性 maxVectorComponents = 1024，内部设备随扩展一起启用 longVector；建成行的
    * 启用特性末项是 longVector=1。 */
   CHECK(phys->vk.supported_extensions.EXT_shader_long_vector &&
            phys->vk.supported_features.longVector &&
            phys->vk.properties.maxVectorComponents == 1024 &&
            ldev->vk.enabled_extensions.EXT_shader_long_vector &&
            ldev->vk.enabled_features.longVector,
         "longVector is reported by PanVK with 1024 vector components, enabled "
         "with VK_EXT_shader_long_vector (the built line ends with "
         "longVector=1)");

   /* 计算着色器导数：假 kmod 设备是 v10，PanVK 报告扩展
    * VK_KHR_compute_shader_derivatives 与它的两个特性。属性
    * meshAndTaskShaderDerivatives 随 PanVK 的网格开关报出：网格与任务两个主段都
    * 降成计算着色器，求导与计算着色器同一写法；开关缺省打开，RK_VK_MESH=0 或几何
    * 开关关闭时为假。扩展 VK_EXT_mesh_shader 与特性 meshShader、taskShader、
    * meshShaderQueries、multiviewMeshShader 随同一个开关。内部设备按交集随扩展
    * 启用这四个特性：开关打开时都启用（假 kmod 设备是 v10，几何开关缺省打开，
    * multiview、shaderOutputViewportIndex 与 multiViewport 也都启用，
    * multiviewMeshShader 因此启用），开关关闭时扩展与四项都不启用。每图元着色
    * 速率一项不在名单里，不启用。内部设备按交集启用两个计算导数特性、启用
    * VK_KHR_compute_shader_derivatives。四元组控制、最大重汇合与多重采样存储图像同在 PAN_ARCH >= 10 报告
    * （三项扩展的两个特性与 core 的一项），内部设备同样启用；建成行的启用特性
    * 一段含 computeDerivativeGroupLinear=1、computeDerivativeGroupQuads=1、
    * shaderQuadControl=1、shaderMaximalReconvergence=1、
    * shaderStorageImageMultisample=1。 */
   CHECK(phys->vk.supported_extensions.KHR_compute_shader_derivatives,
         "PanVK (v10) reports VK_KHR_compute_shader_derivatives");
   CHECK(phys->vk.supported_features.computeDerivativeGroupQuads &&
            phys->vk.supported_features.computeDerivativeGroupLinear,
         "PanVK (v10) reports computeDerivativeGroupQuads and "
         "computeDerivativeGroupLinear");
   {
      const bool mesh_on = panvk_mesh_switch_on();

      CHECK(phys->vk.properties.meshAndTaskShaderDerivatives == mesh_on,
            mesh_on ? "meshAndTaskShaderDerivatives is true (the PanVK mesh "
                      "switch is on: v10, RK_VK_GS and RK_VK_MESH are not "
                      "\"0\")"
                    : "meshAndTaskShaderDerivatives is false (the PanVK mesh "
                      "switch is off: RK_VK_MESH=0 or RK_VK_GS=0)");
      CHECK(phys->vk.supported_extensions.EXT_mesh_shader == mesh_on &&
               phys->vk.supported_features.meshShader == mesh_on &&
               phys->vk.supported_features.taskShader == mesh_on &&
               phys->vk.supported_features.meshShaderQueries == mesh_on &&
               phys->vk.supported_features.multiviewMeshShader == mesh_on,
            "VK_EXT_mesh_shader, meshShader, taskShader, meshShaderQueries and "
            "multiviewMeshShader are reported by PanVK exactly when the mesh "
            "switch is on");
      CHECK(ldev->vk.enabled_extensions.EXT_mesh_shader == mesh_on &&
               ldev->vk.enabled_features.meshShader == mesh_on &&
               ldev->vk.enabled_features.taskShader == mesh_on &&
               ldev->vk.enabled_features.meshShaderQueries == mesh_on,
            "the internal device enables VK_EXT_mesh_shader, meshShader, "
            "taskShader and meshShaderQueries exactly when PanVK reports them");
      CHECK(ldev->vk.enabled_features.multiviewMeshShader ==
               (mesh_on && ldev->vk.enabled_features.multiview &&
                ldev->vk.enabled_features.shaderOutputViewportIndex &&
                ldev->vk.enabled_features.multiViewport),
            "multiviewMeshShader is enabled exactly when the mesh features and "
            "the three view instancing features are enabled");
      CHECK(!ldev->vk.enabled_features.primitiveFragmentShadingRateMeshShader,
            "primitiveFragmentShadingRateMeshShader is not enabled");
   }
   CHECK(ldev->vk.enabled_features.computeDerivativeGroupLinear &&
            ldev->vk.enabled_features.computeDerivativeGroupQuads,
         "the two compute derivative features are enabled (the built line "
         "lists computeDerivativeGroupLinear=1, "
         "computeDerivativeGroupQuads=1)");
   CHECK(ldev->vk.enabled_extensions.KHR_compute_shader_derivatives,
         "VK_KHR_compute_shader_derivatives is enabled together with its two "
         "features");
   CHECK(phys->vk.supported_extensions.KHR_shader_maximal_reconvergence &&
            phys->vk.supported_extensions.KHR_shader_quad_control,
         "PanVK (v10) reports VK_KHR_shader_maximal_reconvergence and "
         "VK_KHR_shader_quad_control");
   CHECK(ldev->vk.enabled_features.shaderMaximalReconvergence &&
            ldev->vk.enabled_features.shaderQuadControl,
         "shaderMaximalReconvergence and shaderQuadControl are enabled (the "
         "built line lists shaderMaximalReconvergence=1, shaderQuadControl=1)");
   CHECK(ldev->vk.enabled_extensions.KHR_shader_maximal_reconvergence &&
            ldev->vk.enabled_extensions.KHR_shader_quad_control,
         "the maximal reconvergence and quad control extensions are enabled "
         "with their features");
   /* 重心坐标（rk3588gpu-win）：假 kmod 设备是 v10 且 RK_VK_GS 缺省打开（几何链可用），
    * PanVK 报告 VK_KHR_fragment_shader_barycentric 与 fragmentShaderBarycentric，
    * 条件与 geometryShader 相同；属性 triStripVertexOrderIndependentOfProvokingVertex
    * 报 VK_TRUE（rast 段的展开按首顶点的次序表取角，两种 provoking 模式用同一张
    * 表）。内部设备随报告启用同名特性与扩展，建成行的扩展清单里有
    * VK_KHR_fragment_shader_barycentric、启用特性一段有
    * fragmentShaderBarycentric=1。关掉 RK_VK_GS 时两项与 geometryShader 一起为假
    * ——几何开关是进程内一次的读数，同一进程改不了，按"两者同条件"核对。 */
   CHECK(phys->vk.supported_extensions.KHR_fragment_shader_barycentric,
          "PanVK (v10, RK_VK_GS unset) reports "
          "VK_KHR_fragment_shader_barycentric");
   CHECK(phys->vk.supported_features.fragmentShaderBarycentric,
          "PanVK (v10, RK_VK_GS unset) reports fragmentShaderBarycentric");
   CHECK(phys->vk.supported_features.fragmentShaderBarycentric ==
            phys->vk.supported_features.geometryShader,
          "fragmentShaderBarycentric follows geometryShader (with RK_VK_GS off "
          "both are reported false)");
   CHECK(phys->vk.properties.triStripVertexOrderIndependentOfProvokingVertex ==
            VK_TRUE,
          "triStripVertexOrderIndependentOfProvokingVertex is VK_TRUE: the rast "
          "expansion uses the first-vertex order table for both provoking modes");
   CHECK(ldev->vk.enabled_extensions.KHR_fragment_shader_barycentric,
          "the internal device enables VK_KHR_fragment_shader_barycentric");
   CHECK(ldev->vk.enabled_features.fragmentShaderBarycentric,
          "fragmentShaderBarycentric is enabled (the built line lists "
          "fragmentShaderBarycentric=1)");

   CHECK(ldev->vk.enabled_features.shaderStorageImageMultisample,
         "shaderStorageImageMultisample is reported by PanVK (v10) and "
         "enabled (the built line lists shaderStorageImageMultisample=1)");

   /* 光线追踪：假 kmod 设备是 v10 且 RK_VK_RT 缺省打开，PanVK 报告五个扩展与五项
    * 特性（加速结构的三项为真，CaptureReplay、IndirectBuild 与 HostCommands 为假；
    * 光追管线两项 rayTracingPipeline 与 rayTraversalPrimitiveCulling 为真，四组
    * 句柄的捕获重放两项与间接派发为假；管线库扩展没有特性），内部设备随报告启用，
    * 建成行的扩展清单里有五个光线追踪扩展、启用特性一段有
    * accelerationStructure=1、rayQuery=1、
    * descriptorBindingAccelerationStructureUpdateAfterBind=1、
    * rayTracingPipeline=1 与 rayTraversalPrimitiveCulling=1。关掉 RK_VK_RT 时五个
    * 扩展与五项一起为假（开关是进程内一次的读数，同一进程改不了，按"报告与启用
    * 一致"核对）。 */
   CHECK(phys->vk.supported_extensions.KHR_acceleration_structure &&
            phys->vk.supported_extensions.KHR_ray_query &&
            phys->vk.supported_extensions.KHR_deferred_host_operations &&
            phys->vk.supported_extensions.KHR_ray_tracing_maintenance1 &&
            phys->vk.supported_extensions.KHR_ray_tracing_pipeline &&
            phys->vk.supported_extensions.KHR_pipeline_library,
         "PanVK (v10) reports the five raytracing extensions and the pipeline "
         "library extension");
   CHECK(phys->vk.supported_features.accelerationStructure &&
            phys->vk.supported_features.rayQuery &&
            phys->vk.supported_features
               .descriptorBindingAccelerationStructureUpdateAfterBind &&
            phys->vk.supported_features.rayTracingPipeline &&
            phys->vk.supported_features.rayTraversalPrimitiveCulling,
         "PanVK (v10) reports the five raytracing features");
   CHECK(ldev->vk.enabled_extensions.KHR_acceleration_structure &&
            ldev->vk.enabled_extensions.KHR_ray_query &&
            ldev->vk.enabled_extensions.KHR_deferred_host_operations &&
            ldev->vk.enabled_extensions.KHR_ray_tracing_maintenance1 &&
            ldev->vk.enabled_extensions.KHR_ray_tracing_pipeline &&
            ldev->vk.enabled_extensions.KHR_pipeline_library,
         "the five raytracing extensions and VK_KHR_pipeline_library are "
         "enabled on the internal logical device");
   CHECK(ldev->vk.enabled_features.accelerationStructure &&
            ldev->vk.enabled_features.rayQuery &&
            ldev->vk.enabled_features
               .descriptorBindingAccelerationStructureUpdateAfterBind &&
            ldev->vk.enabled_features.rayTracingPipeline &&
            ldev->vk.enabled_features.rayTraversalPrimitiveCulling,
         "the five raytracing features are enabled (the built line lists "
         "accelerationStructure=1, rayQuery=1, "
         "descriptorBindingAccelerationStructureUpdateAfterBind=1, "
         "rayTracingPipeline=1, rayTraversalPrimitiveCulling=1)");

   /* 查询三项：假 kmod 设备是 v10 且 RK_VK_GS 缺省打开，PanVK 报
    * occlusionQueryPrecise、pipelineStatisticsQuery（随 has_gs）与 hostQueryReset
    * 为真，内部设备因此启用它们。建成行按同一份名单逐项写出，这三项在那里是
    * occlusionQueryPrecise=1, pipelineStatisticsQuery=1, hostQueryReset=1。 */
   CHECK(ldev->vk.enabled_features.occlusionQueryPrecise,
         "occlusionQueryPrecise is reported by PanVK and enabled");
   CHECK(ldev->vk.enabled_features.pipelineStatisticsQuery,
         "pipelineStatisticsQuery is reported by PanVK and enabled");
   CHECK(ldev->vk.enabled_features.hostQueryReset,
         "hostQueryReset is reported by PanVK and enabled");

   /* 线框：假 kmod 设备是 v10 且几何开关缺省打开，fillModeNonSolid 被报告并启用。
    * 启用之后 PanVK 对所有绘制把朝向槽排进固定 varying 槽，编译与绘制读同一份
    * 启用表；本程序后面的图形编译用例在这台设备上仍然编出两段。 */
   CHECK(ldev->vk.enabled_features.fillModeNonSolid ==
            phys->vk.supported_features.fillModeNonSolid,
         "fillModeNonSolid follows the report (wireframe for D3D12)");

   /* 几何与多视口：假 kmod 设备是 v10、RK_VK_GS 不设（打开），PanVK 因此报告
    * geometryShader、shaderTessellationAndGeometryPointSize 与 multiViewport，
    * 内部设备按交集启用；建成行含这三项为 1。层号与视口号输出的两项由
    * panvk_lvout_caps 判，同一开关下也为真。平滑线不报告也不启用。 */
   CHECK(ldev->vk.enabled_features.geometryShader &&
            ldev->vk.enabled_features.shaderTessellationAndGeometryPointSize &&
            ldev->vk.enabled_features.multiViewport,
          "geometryShader, shaderTessellationAndGeometryPointSize and "
          "multiViewport are reported by PanVK and enabled (the built line "
          "lists geometryShader=1, shaderTessellationAndGeometryPointSize=1, "
          "multiViewport=1)");
   CHECK(ldev->vk.enabled_features.shaderOutputViewportIndex &&
            ldev->vk.enabled_features.shaderOutputLayer,
          "shaderOutputViewportIndex and shaderOutputLayer are reported by "
          "PanVK and enabled");
   CHECK(!ldev->vk.enabled_features.smoothLines,
         "smoothLines stays disabled (not on the wishlist)");

   /* 间接绘制与条件渲染：假 kmod 设备是 v10，PanVK 报告 multiDrawIndirect、
    * drawIndirectFirstInstance 与 drawIndirectCount（drawIndirectCount 只在
    * PAN_ARCH >= 10 报），以及 conditionalRendering 与
    * VK_EXT_conditional_rendering（两者都只在 PAN_ARCH >= 10 报）。内部设备按交集
    * 启用，建成行的启用特性一段含这四项为 1，设备扩展清单里含
    * VK_EXT_conditional_rendering。 */
   CHECK(ldev->vk.enabled_features.multiDrawIndirect &&
            ldev->vk.enabled_features.drawIndirectFirstInstance &&
            ldev->vk.enabled_features.drawIndirectCount &&
            ldev->vk.enabled_features.conditionalRendering,
         "multiDrawIndirect, drawIndirectFirstInstance, drawIndirectCount and "
         "conditionalRendering are reported by PanVK (v10) and enabled (the "
         "built line lists multiDrawIndirect=1, drawIndirectFirstInstance=1, "
         "drawIndirectCount=1, conditionalRendering=1)");
   CHECK(ldev->vk.enabled_extensions.EXT_conditional_rendering,
         "VK_EXT_conditional_rendering is reported by PanVK (v10) and enabled");

   /* 细分：假 kmod 设备是 v10 且 RK_VK_GS 不设（打开），PanVK 报告
    * tessellationShader 与 extendedDynamicState2PatchControlPoints（后者只在
    * v10 报）与扩展 VK_EXT_extended_dynamic_state2，内部设备按交集启用；建成行
    * 的启用特性一段含这两项为 1。 */
   CHECK(ldev->vk.enabled_features.tessellationShader &&
            ldev->vk.enabled_features.extendedDynamicState2PatchControlPoints,
         "tessellationShader and extendedDynamicState2PatchControlPoints are "
         "reported by PanVK (v10) and enabled (the built line lists "
         "tessellationShader=1, extendedDynamicState2PatchControlPoints=1)");
   CHECK(ldev->vk.enabled_extensions.EXT_extended_dynamic_state2,
         "VK_EXT_extended_dynamic_state2 is reported by PanVK (v10) and "
         "enabled together with its patch-control-points feature");

   /* 变换反馈：假 kmod 设备是 v10 且 RK_VK_GS 不设（打开），PanVK 报告
    * VK_EXT_transform_feedback 与 transformFeedback、geometryStreams 两项，内部
    * 设备按交集启用；建成行的启用特性一段含 transformFeedback=1,
    * geometryStreams=1，设备扩展清单里含 VK_EXT_transform_feedback。 */
   CHECK(ldev->vk.enabled_features.transformFeedback &&
            ldev->vk.enabled_features.geometryStreams,
         "transformFeedback and geometryStreams are reported by PanVK (v10, "
         "RK_VK_GS unset) and enabled (the built line lists "
         "transformFeedback=1, geometryStreams=1)");
   CHECK(ldev->vk.enabled_extensions.EXT_transform_feedback,
         "VK_EXT_transform_feedback is reported by PanVK (v10) and enabled "
         "together with its two features");

   /* 动态深度偏移、视图实例化与动态渲染：假 kmod 设备是 v10（apiVersion 1.4），
    * PanVK 报 depthBiasClamp（core）、multiview（Vulkan 1.1）与 dynamicRendering
    * （Vulkan 1.3），内部设备按交集启用；建成行的启用特性一段含
    * depthBiasClamp=1, multiview=1, dynamicRendering=1。三项都不挂扩展。 */
   CHECK(ldev->vk.enabled_features.depthBiasClamp &&
            ldev->vk.enabled_features.multiview &&
            ldev->vk.enabled_features.dynamicRendering,
         "depthBiasClamp, multiview and dynamicRendering are reported by PanVK "
         "(v10) and enabled (the built line lists depthBiasClamp=1, "
         "multiview=1, dynamicRendering=1)");

   /* 绘制路径：PanVK 报 maintenance5、extendedDynamicState、extendedDynamicState2
    * 与它们的扩展 VK_KHR_maintenance5、VK_EXT_extended_dynamic_state、
    * VK_EXT_extended_dynamic_state2（panvk_vX_physical_device.c），内部设备按交集
    * 启用；建成行含 maintenance5=1, extendedDynamicState=1,
    * extendedDynamicState2=1。逻辑运算的动态状态不在名单，保持关闭；平滑线 PanVK
    * 不报，也不启用（上面已核）。 */
   CHECK(phys->vk.supported_features.maintenance5 &&
            phys->vk.supported_features.extendedDynamicState &&
            phys->vk.supported_features.extendedDynamicState2,
         "PanVK (v10) reports maintenance5, extendedDynamicState and "
         "extendedDynamicState2");
   CHECK(ldev->vk.enabled_features.maintenance5 &&
            ldev->vk.enabled_features.extendedDynamicState &&
            ldev->vk.enabled_features.extendedDynamicState2,
         "maintenance5, extendedDynamicState and extendedDynamicState2 are "
         "enabled (the built line lists maintenance5=1, "
         "extendedDynamicState=1, extendedDynamicState2=1)");
   CHECK(ldev->vk.enabled_extensions.KHR_maintenance5 &&
            ldev->vk.enabled_extensions.EXT_extended_dynamic_state &&
            ldev->vk.enabled_extensions.EXT_extended_dynamic_state2,
         "VK_KHR_maintenance5, VK_EXT_extended_dynamic_state and "
         "VK_EXT_extended_dynamic_state2 are enabled together with their "
         "features");
   CHECK(!ldev->vk.enabled_features.extendedDynamicState2LogicOp &&
            !ldev->vk.enabled_features.smoothLines,
         "extendedDynamicState2LogicOp and smoothLines stay disabled");

   /* 图形能力的查询：十二项取启用表、平滑线恒为假，顶点输入四项取物理设备的
    * 属性。 */
   CHECK(!panvk_d3d12_internal_gfx_caps(NULL, &caps) &&
            !panvk_d3d12_internal_gfx_caps(ldev, NULL),
         "graphics capabilities reject a NULL device or output");
   CHECK(panvk_d3d12_internal_gfx_caps(ldev, &caps),
         "graphics capabilities are read from the internal device");
   CHECK(caps.fill_mode_non_solid ==
               ldev->vk.enabled_features.fillModeNonSolid &&
            caps.depth_clamp == ldev->vk.enabled_features.depthClamp &&
            caps.depth_clip_enable ==
               ldev->vk.enabled_features.depthClipEnable &&
            caps.logic_op == ldev->vk.enabled_features.logicOp &&
            caps.independent_blend ==
               ldev->vk.enabled_features.independentBlend &&
            caps.dual_src_blend == ldev->vk.enabled_features.dualSrcBlend &&
            caps.rectangular_lines ==
               ldev->vk.enabled_features.rectangularLines &&
            caps.bresenham_lines == ldev->vk.enabled_features.bresenhamLines &&
            !caps.smooth_lines &&
            caps.wide_lines == ldev->vk.enabled_features.wideLines &&
            caps.maintenance8 == ldev->vk.enabled_features.maintenance8,
         "graphics capabilities match the enabled features");
   CHECK(caps.max_vertex_input_bindings ==
               phys->vk.properties.maxVertexInputBindings &&
            caps.max_vertex_input_attributes ==
               phys->vk.properties.maxVertexInputAttributes &&
            caps.max_vertex_input_binding_stride ==
               phys->vk.properties.maxVertexInputBindingStride &&
            caps.max_vertex_attrib_divisor ==
               phys->vk.properties.maxVertexAttribDivisor,
         "vertex input limits come from the physical device");
   /* 假 kmod 设备是 v10（Valhall 起 MAX_VBS 与 MAX_VS_ATTRIBS 都是 32），与 D3D12 的
    * 32 个输入槽、32 个输入寄存器相同。 */
   CHECK(caps.max_vertex_input_bindings == 32 &&
            caps.max_vertex_input_attributes == 32,
         "v10 reports 32 vertex input bindings and 32 attributes");
   /* 末五项：两项取启用表，max_viewports 在多视口启用时取物理设备的
    * maxViewports（v10 与 RK_VK_GS 打开时报 16，见 panvk_vX_physical_device.c 取
    * MESA_VK_MAX_VIEWPORTS 的那一处），层号与视口号输出的两项取启用表。 */
   CHECK(caps.geometry_shader == ldev->vk.enabled_features.geometryShader &&
            caps.multi_viewport == ldev->vk.enabled_features.multiViewport &&
            caps.shader_output_viewport_index ==
               ldev->vk.enabled_features.shaderOutputViewportIndex &&
            caps.shader_output_layer ==
               ldev->vk.enabled_features.shaderOutputLayer,
          "geometry and viewport-output capabilities match the enabled "
          "features");
   CHECK(caps.max_viewports ==
            (ldev->vk.enabled_features.multiViewport
                ? phys->vk.properties.maxViewports
                : 1u),
          "max_viewports follows multiViewport from the physical device");
   CHECK(caps.multi_viewport && caps.max_viewports == 16,
          "the board device (v10, RK_VK_GS on) allows 16 viewports");
   /* 多视图四项：multiview 取启用表，max_multiview_view_count 在它启用时取物理
    * 设备的 maxMultiviewViewCount（v10 报 8）；两项多视图着色器特性是物理设备的
    * 报告值，PanVK 在 v10 上都报假，编译入口按它们拒绝带视图掩码的几何段与细分段。 */
   CHECK(caps.multiview == ldev->vk.enabled_features.multiview &&
            caps.multiview_geometry_shader ==
               phys->vk.supported_features.multiviewGeometryShader &&
            caps.multiview_tessellation_shader ==
               phys->vk.supported_features.multiviewTessellationShader,
         "the multiview capabilities follow the enabled feature and the "
         "physical device reports");
   CHECK(caps.multiview && caps.max_multiview_view_count == 8,
         "the board device (v10) reports 8 multiview views");
   CHECK(!caps.multiview_geometry_shader &&
            !caps.multiview_tessellation_shader,
         "PanVK does not report the multiview geometry and tessellation "
         "shader features on this device");
   /* 末三项是细分：启用取启用表；假 kmod 设备是 v10 且 RK_VK_GS 不设（打开），
    * PanVK 报 maxTessellationPatchSize 32（PANVK_MAX_TESS_PATCH_SIZE）与
    * maxTessellationGenerationLevel 64（PANVK_MAX_TESS_GENERATION_LEVEL），
    * 这里按物理设备的属性取值并核对这两个数。 */
   CHECK(caps.tessellation_shader ==
               ldev->vk.enabled_features.tessellationShader &&
            caps.max_tess_patch_size == 32 &&
            caps.max_tess_generation_level == 64,
          "tessellation capabilities follow the enabled feature with the "
          "physical limits (max patch size 32, max generation level 64)");
   CHECK(caps.max_tess_patch_size == phys->vk.properties.maxTessellationPatchSize &&
            caps.max_tess_generation_level ==
               phys->vk.properties.maxTessellationGenerationLevel,
          "the tessellation limits come from the physical device");

   /* 末十一项是变换反馈：两项取启用表，其余九项取物理设备的属性。假 kmod 设备是
    * v10 且 RK_VK_GS 不设（打开），PanVK 报 4 条流、4 个缓冲、缓冲大小
    * UINT32_MAX、流数据 2048、缓冲数据 512、数据步长 2048，查询、光栅化流号与
    * 流-线-三角形三项为真。 */
   CHECK(caps.transform_feedback == ldev->vk.enabled_features.transformFeedback &&
            caps.geometry_streams == ldev->vk.enabled_features.geometryStreams,
         "transform feedback capabilities follow the enabled features");
   CHECK(caps.xfb_queries && caps.xfb_rasterization_stream_select &&
            caps.xfb_streams_lines_triangles,
         "the board device (v10, RK_VK_GS on) supports stream output queries, "
         "the rasterization stream and lines with triangles");
   CHECK(caps.max_xfb_streams == 4 && caps.max_xfb_buffers == 4 &&
            caps.max_xfb_buffer_size == UINT32_MAX &&
            caps.max_xfb_stream_data_size == 2048 &&
            caps.max_xfb_buffer_data_size == 512 &&
            caps.max_xfb_buffer_data_stride == 2048,
         "the transform feedback limits come from the physical device (4 "
         "streams, 4 buffers, UINT32_MAX buffer size, 2048/512/2048 data limits)");
   CHECK(caps.max_xfb_streams == phys->vk.properties.maxTransformFeedbackStreams &&
            caps.max_xfb_buffers == phys->vk.properties.maxTransformFeedbackBuffers &&
            caps.max_xfb_buffer_size ==
               phys->vk.properties.maxTransformFeedbackBufferSize,
         "the transform feedback counts and buffer size come from the physical "
         "device");
}

/* 着色器能力：十七项特性在假 kmod 设备（v10）上全部由 PanVK 报告并启用，逐项与
 * 启用表相同；子组大小、子组阶段与操作、反规格化的属性取物理设备的属性表；四项
 * 不在启用名单的特性为假。
 *
 * 判定着色器模型的输入（struct d3d12_sm_inputs）的逐字段核对在
 * case_backend_shader_caps 里做：那一处经后端表再取一次，与按架构 10 的表值
 * 比对。 */
static void
case_shader_caps(struct panvk_physical_device *phys, struct panvk_device *ldev)
{
   struct panvk_d3d12_shader_caps caps;

   printf("  -- shader capabilities\n");

   CHECK(!panvk_d3d12_internal_shader_caps(NULL, &caps) &&
            !panvk_d3d12_internal_shader_caps(ldev, NULL),
         "shader capabilities reject a NULL device or output");
   CHECK(panvk_d3d12_internal_shader_caps(ldev, &caps),
         "shader capabilities are read from the internal device");

   /* 十七项着色器特性：v10 的 PanVK 全部报告，启用表里因此为真；能力位与启用表
    * 逐项相同（报的是建设备时启用的那一份，不是物理设备的报告照抄）。 */
   {
      const bool *const bits[] = {
         &caps.shader_int64,
         &caps.shader_int16,
         &caps.shader_float16,
         &caps.shader_int8,
         &caps.storage_buffer_16bit_access,
         &caps.uniform_and_storage_buffer_16bit_access,
         &caps.storage_buffer_8bit_access,
         &caps.uniform_and_storage_buffer_8bit_access,
         &caps.shader_buffer_int64_atomics,
         &caps.shader_shared_int64_atomics,
         &caps.scalar_block_layout,
         &caps.uniform_buffer_standard_layout,
         &caps.shader_subgroup_extended_types,
         &caps.subgroup_size_control,
         &caps.compute_full_subgroups,
         &caps.shader_integer_dot_product,
         &caps.shader_demote_to_helper_invocation,
      };

      for (uint32_t i = 0; i < (uint32_t)(sizeof(bits) / sizeof(bits[0]));
           i++) {
         /* 启用表在两项缓冲/共享的 64 位原子之后多了图像的 64 位原子（索引
          * 30），这十七项的能力结构没有它，其后的序号因此加一。 */
         const uint32_t idx = 20u + i + (i >= 10u ? 1u : 0u);

         CHECK(*bits[i] &&
                  *bits[i] == *wishlist_field(&ldev->vk.enabled_features, idx),
               wishlist_names[idx]);
      }
      /* 图像的 64 位原子（名单索引 30）由能力结构单独核对，此后依次是查询三项、
       * 几何与多视口五项，以及描述符、地址、内存模型与描述符布局的 19 + 9 项，
       * 再是间接绘制与条件渲染四项、细分的两项、变换反馈的两项、动态深度偏移、
       * 视图实例化、动态渲染的三项、绘制路径的三项，以及计算导数、四元组控制、
       * 最大重汇合与多重采样存储图像五项，都不在这十七项的能力结构里；名单的
       * maintenance9、longVector 与 fragment_shader_barycentric 三项，以及光线
       * 追踪的六项（accelerationStructure、rayQuery、加速结构描述符的更新后
       * 绑定、rayTracingPipeline、rayTracingMaintenance1 的
       * rayTracingPipelineTraceRaysIndirect2 与 rayTraversalPrimitiveCulling）与
       * 网格着色的四项也不在。 */
      CHECK(sizeof(bits) / sizeof(bits[0]) == 17u &&
               WISHLIST_COUNT ==
                   20u + sizeof(bits) / sizeof(bits[0]) + 1u + 3u + 5u + 19u +
                      9u + 4u + 2u + 2u + 3u + 3u + 5u + 1u + 1u + 1u + 6u +
                      4u,
            "the seventeen shader features plus the image atomics start at "
            "item 20 of the wishlist");
   }

   /* 计算导数、四元组控制、最大重汇合与多重采样存储图像：v10 的 PanVK 全部报告，
    * 内部设备启用，能力位为真；图像 64 位原子在 v9 起由 PanVK 报告，随
    * VK_EXT_shader_image_atomic_int64 启用后为真。末项 maintenance9 随
    * VK_KHR_maintenance9 启用。 */
   CHECK(caps.compute_derivative_group_linear &&
            caps.compute_derivative_group_quads && caps.shader_quad_control &&
            caps.shader_maximal_reconvergence &&
            caps.shader_storage_image_multisample && caps.shader_draw_parameters &&
            caps.maintenance8 && caps.maintenance9 &&
            caps.fragment_shader_barycentric,
         "the compute derivative, quad control, maximal reconvergence, "
         "multisampled storage image, maintenance9 and barycentric features are "
         "enabled");
   /* 长向量：long_vector 取启用的 longVector（随 VK_EXT_shader_long_vector 启用），
    * 分量上限取物理设备的 maxVectorComponents（PanVK 报 1024）；判定因此不再停在
    * 6.9 的 longVector 一条。 */
   CHECK(caps.long_vector &&
            caps.long_vector == ldev->vk.enabled_features.longVector &&
            caps.max_vector_components == 1024 &&
            caps.max_vector_components ==
               phys->vk.properties.maxVectorComponents,
         "long vectors are enabled (VK_EXT_shader_long_vector), the vector "
         "limit is the physical maxVectorComponents 1024");
   CHECK(caps.shader_image_int64_atomics,
         "image int64 atomics are reported by PanVK and enabled");
   CHECK(caps.storage_image_sample_counts ==
            caps.sampled_image_color_sample_counts,
         "the storage image sample counts equal the sampled colour counts");
   CHECK(caps.storage_image_sample_counts ==
            (uint32_t)phys->vk.properties.storageImageSampleCounts &&
            caps.sampled_image_color_sample_counts ==
               (uint32_t)phys->vk.properties.sampledImageColorSampleCounts,
         "both sample count masks come from the physical device");

   /* 子组与反规格化：取物理设备的属性。v10 的子组大小是 16。子组阶段按 PanVK 的
    * 两个开关（panvk_vX_physical_device.c 的 subgroup_supported_stages）：片元与
    * 计算恒有（0x30）；几何开关打开时加顶点、外壳、域、几何四个阶段（0x0f，这四个
    * 阶段改在计算上执行）；网格开关打开时加任务与网格两个阶段（0xc0，两个主段都是
    * 计算作业）。两个开关都不设时是 0xff，RK_VK_MESH=0 时是 0x3f，RK_VK_GS=0 时
    * 不论 RK_VK_MESH 取值都是 0x30。必需子组大小只支持计算阶段。 */
   {
      const uint32_t want_stages =
         VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT |
         (panvk_gs_switch_on()
             ? (VK_SHADER_STAGE_VERTEX_BIT |
                VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |
                VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT |
                VK_SHADER_STAGE_GEOMETRY_BIT)
             : 0u) |
         (panvk_mesh_switch_on()
             ? (VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT)
             : 0u);

      static_assert((VK_SHADER_STAGE_FRAGMENT_BIT |
                     VK_SHADER_STAGE_COMPUTE_BIT) == 0x30 &&
                       (VK_SHADER_STAGE_TASK_BIT_EXT |
                        VK_SHADER_STAGE_MESH_BIT_EXT) == 0xc0,
                    "fragment, compute, task and mesh stage bits");
      printf("  info subgroup stages: reported 0x%02x, expected 0x%02x "
             "(geometry switch %s, mesh switch %s)\n",
             caps.subgroup_supported_stages, want_stages,
             panvk_gs_switch_on() ? "on" : "off",
             panvk_mesh_switch_on() ? "on" : "off");
      CHECK(caps.subgroup_supported_stages == want_stages,
            "subgroup stages are fragment and compute, plus vertex, tess "
            "control, tess eval and geometry with the geometry switch on, plus "
            "task and mesh with the mesh switch on");
   }
   CHECK(caps.min_subgroup_size == 16 && caps.max_subgroup_size == 16,
         "subgroup size is 16 on v10");
   CHECK(caps.min_subgroup_size == phys->vk.properties.minSubgroupSize &&
            caps.max_subgroup_size == phys->vk.properties.maxSubgroupSize,
         "subgroup size limits come from the physical device");
   CHECK(caps.required_subgroup_size_in_compute,
         "required subgroup size stages contain compute");
   CHECK((caps.subgroup_supported_stages &
          PANVK_D3D12_SHADER_STAGE_COMPUTE_BIT) != 0 &&
            (caps.subgroup_supported_stages &
             PANVK_D3D12_SHADER_STAGE_FRAGMENT_BIT) != 0 &&
            caps.subgroup_supported_stages ==
               phys->vk.properties.subgroupSupportedStages,
         "subgroup stages contain compute and fragment, as the device "
         "reports");
   CHECK(caps.subgroup_supported_operations ==
            phys->vk.properties.subgroupSupportedOperations,
         "subgroup operations come from the physical device");
   CHECK(caps.denorm_behavior_independence ==
               (uint32_t)phys->vk.properties.denormBehaviorIndependence &&
            caps.shader_denorm_preserve_float32 &&
            caps.shader_denorm_flush_to_zero_float32,
         "float control properties come from the physical device");
}

/* 后端表的着色器能力一项：设备对象只填内部逻辑设备，经 d3d12_device_panvk.c 装出
 * 的表调一次，回真；波宽、子组阶段与十七项着色器特性都与 case_shader_caps 读到的
 * 同一份。判定函数的输入与按架构 10 的表值逐字段比对，两处相等。设备或逻辑设备
 * 为空时回假。 */
/* 驻留归属：经导入入口建内存对象，runtime_residency 为真（运行时建的堆、着色器
 * 可见描述符堆的内嵌堆）时 BO 带 PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY，kmod 第一次
 * 映射不调驻留回调；为假（驱动内部的堆）时调一次；打开入口一律不调。分配句柄
 * 0x40000a40 与 0x400011c0、运行时堆资源句柄 0x195911156A0 取开发板实测值
 * （d3d12probe -mem 的两块 64 KiB 提交缓冲）；打开的句柄取相邻值，进程内唯一。 */
static void
case_import_residency(struct panvk_device *ldev)
{
   const uint32_t props = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
   VkDeviceMemory mem = VK_NULL_HANDLE;
   uint64_t addr = 0;
   bool owned = false;
   int before;
   VkResult result;

   before = fk.make_residents;
   result = panvk_d3d12_internal_memory_import(
      ldev, 0x40000a40u, (void *)(uintptr_t)0x195911156A0ull, 65536, 65536,
      props, true, &mem, &addr, &owned);
   CHECK(result == VK_SUCCESS && mem != VK_NULL_HANDLE && addr != 0 && owned,
         "runtime heap imported");
   CHECK(fk.make_residents == before,
         "runtime heap: the first GPU mapping made no kmod residency call");
   if (mem != VK_NULL_HANDLE)
      panvk_d3d12_internal_memory_free(ldev, mem);

   mem = VK_NULL_HANDLE;
   before = fk.make_residents;
   result = panvk_d3d12_internal_memory_import(
      ldev, 0x400011c0u, NULL, 65536, 65536, props, false, &mem, &addr,
      &owned);
   CHECK(result == VK_SUCCESS && mem != VK_NULL_HANDLE,
         "driver-internal heap imported");
   CHECK(fk.make_residents == before + 1,
         "driver-internal heap: the first GPU mapping made one kmod residency "
         "call");
   if (mem != VK_NULL_HANDLE)
      panvk_d3d12_internal_memory_free(ldev, mem);

   mem = VK_NULL_HANDLE;
   before = fk.make_residents;
   result = panvk_d3d12_internal_memory_open(ldev, 0x400011c1u, 65536, 65536,
                                             props, false, &mem, &addr);
   CHECK(result == VK_SUCCESS && mem != VK_NULL_HANDLE, "opened heap imported");
   CHECK(fk.make_residents == before,
         "opened heap: the first GPU mapping made no kmod residency call");
   if (mem != VK_NULL_HANDLE)
      panvk_d3d12_internal_memory_free(ldev, mem);
}

/* 预留范围表里是否有恰好 [start, end) 的一条（case_gva 用）。 */
static bool
gva_find_reserved(const struct panvk_device *ldev, uint64_t start,
                  uint64_t end)
{
   for (uint32_t i = 0; i < ldev->as.replay.count; i++) {
      if (ldev->as.replay.ranges[i].start == start &&
          ldev->as.replay.ranges[i].end == end)
         return true;
   }
   return false;
}

/* GPU 地址的两本账（D12-MEM-GVA，模块文档 memory/gpu-va/）：在 phys 上另建一台
 * 内部逻辑设备。假 kmod 的预留入口回请求的起点，PanVK 认作能扩数据窗。
 *   - memory_import_ex：APP_DATA 的地址在首窗外（数据窗），INTERNAL 的在首窗里，
 *     两者放掉之后两个堆的已用量回到原值；
 *   - address_stats：首窗与数据堆各字段，最大空洞只在要求时非 0；
 *   - 首窗外另一个 4 GiB 窗里的预留范围：address_reserve 回真，as.data 多出这个窗，
 *     按给定地址导入成功、来源 POOL，放掉之后这段回预留池（再按地址导入一次仍
 *     成功）；
 *   - 数据窗顶部 64 KiB 隔离段：盖住窗顶的范围裁到隔离段之下，整段落在隔离段里的
 *     丢弃；窗底的一段照常预留，按地址导入成功、来源 POOL；
 *   - 整段落在开不了窗的位置（4 GiB 以下）：address_reserve 回真、不占地址。 */
static void
case_gva(struct panvk_physical_device *phys)
{
   const uint32_t props = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
   /* 首窗外一个空的 4 GiB 窗（128 GiB 处），里面的一段预留范围 */
   const uint64_t far_window = 0x2000000000ull;
   const uint64_t far_start = far_window + 0x100000ull;
   const uint64_t far_size = 0x40000ull;
   struct panvk_device *ldev = NULL;
   struct panvk_d3d12_address_stats st0, st1, st;
   struct panvk_d3d12_import_info info;
   VkDeviceMemory app_mem = VK_NULL_HANDLE, int_mem = VK_NULL_HANDLE;
   VkDeviceMemory at_mem = VK_NULL_HANDLE;
   uint64_t app_addr = 0, int_addr = 0, at_addr = 0;
   bool owned = false;
   uint32_t windows_before, ranges_before;
   VkResult result;

   printf("  -- GPU address heaps: application heaps in data windows\n");
   result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   CHECK(result == VK_SUCCESS && ldev != NULL,
         "a logical device for the GPU address heap cases");
   if (ldev == NULL)
      return;

   /* 统计：不要最大空洞时两项最大空洞为 0 */
   memset(&st0, 0xA5, sizeof(st0));
   CHECK(panvk_d3d12_internal_address_stats(ldev, false, &st0),
         "address_stats answers on a live device");
   CHECK(st0.as_start == ldev->as.start && st0.as_size == ldev->as.size &&
            st0.as_size != 0,
         "address_stats reports the first-window heap of the device");
   CHECK(st0.as_largest_free == 0 && st0.data_largest_free == 0,
         "the largest free blocks are 0 when not asked for");
   CHECK(st0.data_window_max == PANVK_AS_DATA_WINDOW_MAX &&
            st0.data_window_size == PANVK_AS_DATA_WINDOW_USABLE,
         "data heap: 4 windows at most, 4 GiB less the 64 KiB guard each");
   CHECK(st0.as_used <= st0.as_size && st0.as_peak >= st0.as_used,
         "first-window used and peak are consistent");
   memset(&st, 0, sizeof(st));
   CHECK(panvk_d3d12_internal_address_stats(ldev, true, &st) &&
            st.as_largest_free != 0 &&
            st.as_largest_free <= st.as_size - st.as_used,
         "the first-window largest free block is filled when asked for");
   CHECK(!panvk_d3d12_internal_address_stats(ldev, true, NULL),
         "address_stats rejects a NULL output");

   /* 应用堆：地址在首窗外，来源 DATA */
   memset(&info, 0xA5, sizeof(info));
   result = panvk_d3d12_internal_memory_import_ex(
      ldev, 0x40000b40u, (void *)(uintptr_t)0x195911156A0ull, 65536, 0, 65536,
      props, true, PANVK_D3D12_VA_APP_DATA, &app_mem, &app_addr, &owned,
      &info);
   CHECK(result == VK_SUCCESS && app_mem != VK_NULL_HANDLE && owned,
         "an application heap is imported");
   CHECK(app_addr != 0 && (app_addr < st0.as_start ||
                           app_addr >= st0.as_start + st0.as_size),
         "the application heap's address is outside the first window");
   CHECK(info.fail == PANVK_D3D12_IMPORT_FAIL_OK &&
            info.heap == PANVK_D3D12_VA_HEAP_DATA,
         "out_info: no failure, the address came from the data heap");
   CHECK(panvk_data_va_contains(&ldev->as.data, app_addr, 65536),
         "the application heap's address is inside a data window");

   /* 驱动自建的堆：地址在首窗里，来源 FIRST */
   memset(&info, 0xA5, sizeof(info));
   result = panvk_d3d12_internal_memory_import_ex(
      ldev, 0x40000b41u, NULL, 65536, 0, 65536, props, false,
      PANVK_D3D12_VA_INTERNAL, &int_mem, &int_addr, &owned, &info);
   CHECK(result == VK_SUCCESS && int_mem != VK_NULL_HANDLE,
         "a driver-internal heap is imported");
   CHECK(int_addr >= st0.as_start &&
            int_addr + 65536 <= st0.as_start + st0.as_size,
         "the driver-internal heap's address is in the first window");
   CHECK(info.heap == PANVK_D3D12_VA_HEAP_FIRST,
         "out_info: the internal heap's address came from the first window");

   memset(&st1, 0, sizeof(st1));
   CHECK(panvk_d3d12_internal_address_stats(ldev, false, &st1) &&
            st1.data_used >= st0.data_used + 65536 &&
            st1.as_used >= st0.as_used + 65536 && st1.data_windows >= 1,
         "both heaps count the two imports");
   if (app_mem != VK_NULL_HANDLE)
      panvk_d3d12_internal_memory_free(ldev, app_mem);
   if (int_mem != VK_NULL_HANDLE)
      panvk_d3d12_internal_memory_free(ldev, int_mem);
   memset(&st, 0, sizeof(st));
   CHECK(panvk_d3d12_internal_address_stats(ldev, false, &st) &&
            st.as_used == st0.as_used && st.data_used == st0.data_used,
         "after freeing, both heaps' used bytes are back to where they were");

   /* 首窗外另一个窗里的预留范围：按地址开数据窗 */
   windows_before = ldev->as.data.windows;
   ranges_before = ldev->as.replay.count;
   CHECK(panvk_d3d12_internal_address_reserve(ldev, far_start, far_size),
         "a reserve range outside the first window is accepted");
   CHECK(ldev->as.data.windows == windows_before + 1 &&
            panvk_data_va_has_window(&ldev->as.data, far_window),
         "the data heap opened the 4 GiB window that holds the range");
   CHECK(ldev->as.replay.count == ranges_before + 1,
         "the range is in the reserved-range table");
   memset(&info, 0xA5, sizeof(info));
   result = panvk_d3d12_internal_memory_import_ex(
      ldev, 0x40000b42u, (void *)(uintptr_t)0x195911156A8ull, far_size,
      far_start, 65536, props, true, PANVK_D3D12_VA_INTERNAL, &at_mem, &at_addr,
      &owned, &info);
   CHECK(result == VK_SUCCESS && at_addr == far_start,
         "import at the reserved address outside the first window succeeds");
   CHECK(info.heap == PANVK_D3D12_VA_HEAP_POOL,
         "out_info: the address came from the reserve pool");
   if (at_mem != VK_NULL_HANDLE)
      panvk_d3d12_internal_memory_free(ldev, at_mem);
   at_mem = VK_NULL_HANDLE;
   at_addr = 0;
   result = panvk_d3d12_internal_memory_import_ex(
      ldev, 0x40000b43u, (void *)(uintptr_t)0x195911156A8ull, far_size,
      far_start, 65536, props, true, PANVK_D3D12_VA_INTERNAL, &at_mem, &at_addr,
      &owned, &info);
   CHECK(result == VK_SUCCESS && at_addr == far_start,
         "after freeing, the range went back to the reserve pool and can be "
         "taken at its address again");
   if (at_mem != VK_NULL_HANDLE)
      panvk_d3d12_internal_memory_free(ldev, at_mem);

   /* 数据窗顶部的隔离段（PANVK_AS_DATA_WINDOW_GUARD）不分给任何对象，也不进预留：
    * 盖住窗顶的范围裁到它下面，整段落在里面的丢弃；窗底的一段照常预留 */
   {
      const uint64_t guard = PANVK_AS_DATA_WINDOW_GUARD;
      const uint64_t top = far_window + PANVK_AS_DATA_WINDOW_SIZE;

      windows_before = ldev->as.data.windows;
      ranges_before = ldev->as.replay.count;
      CHECK(panvk_d3d12_internal_address_reserve(ldev, top - 2 * guard,
                                                 2 * guard),
            "a reserve range covering the top of a data window is accepted");
      CHECK(ldev->as.replay.count == ranges_before + 1 &&
               ldev->as.data.windows == windows_before &&
               gva_find_reserved(ldev, top - 2 * guard, top - guard),
            "the range is clipped below the 64 KiB guard at the window top");
      at_mem = VK_NULL_HANDLE;
      at_addr = 0;
      memset(&info, 0xA5, sizeof(info));
      result = panvk_d3d12_internal_memory_import_ex(
         ldev, 0x40000b44u, (void *)(uintptr_t)0x195911156B0ull, guard,
         top - 2 * guard, 65536, props, true, PANVK_D3D12_VA_INTERNAL, &at_mem,
         &at_addr, &owned, &info);
      CHECK(result == VK_SUCCESS && at_addr == top - 2 * guard &&
               info.heap == PANVK_D3D12_VA_HEAP_POOL,
            "import just below the window-top guard comes from the reserve "
            "pool");
      /* 这段还占着时再按同一地址导入：失败，失败说明写本该取址的预留池 */
      {
         VkDeviceMemory dup_mem = VK_NULL_HANDLE;
         uint64_t dup_addr = 0;
         bool dup_imported = true;

         memset(&info, 0xA5, sizeof(info));
         result = panvk_d3d12_internal_memory_import_ex(
            ldev, 0x40000b46u, (void *)(uintptr_t)0x195911156C0ull, guard,
            top - 2 * guard, 65536, props, true, PANVK_D3D12_VA_INTERNAL,
            &dup_mem, &dup_addr, &dup_imported, &info);
         CHECK(result != VK_SUCCESS && dup_mem == VK_NULL_HANDLE &&
                  !dup_imported &&
                  info.fail == PANVK_D3D12_IMPORT_FAIL_VA_AT &&
                  info.heap == PANVK_D3D12_VA_HEAP_POOL,
               "a second import at a taken reserved address fails and names "
               "the reserve pool");
      }
      if (at_mem != VK_NULL_HANDLE)
         panvk_d3d12_internal_memory_free(ldev, at_mem);

      ranges_before = ldev->as.replay.count;
      CHECK(panvk_d3d12_internal_address_reserve(ldev, top - guard, guard),
            "a reserve range inside the window-top guard is answered true");
      CHECK(ldev->as.replay.count == ranges_before,
            "the range inside the window-top guard is dropped");

      CHECK(panvk_d3d12_internal_address_reserve(ldev, far_window, guard),
            "a reserve range at the bottom of a data window is accepted");
      CHECK(ldev->as.replay.count == ranges_before + 1 &&
               gva_find_reserved(ldev, far_window, far_window + guard),
            "the window bottom is reserved whole: the guard is not there");
      at_mem = VK_NULL_HANDLE;
      at_addr = 0;
      memset(&info, 0xA5, sizeof(info));
      result = panvk_d3d12_internal_memory_import_ex(
         ldev, 0x40000b45u, (void *)(uintptr_t)0x195911156B8ull, guard,
         far_window, 65536, props, true, PANVK_D3D12_VA_INTERNAL, &at_mem,
         &at_addr, &owned, &info);
      CHECK(result == VK_SUCCESS && at_addr == far_window &&
               info.heap == PANVK_D3D12_VA_HEAP_POOL,
            "import at the window start comes from the reserve pool");
      if (at_mem != VK_NULL_HANDLE)
         panvk_d3d12_internal_memory_free(ldev, at_mem);
   }

   /* 4 GiB 以下：开不了窗，整段丢弃，回真，不占地址 */
   windows_before = ldev->as.data.windows;
   ranges_before = ldev->as.replay.count;
   memset(&st1, 0, sizeof(st1));
   panvk_d3d12_internal_address_stats(ldev, false, &st1);
   CHECK(panvk_d3d12_internal_address_reserve(ldev, 0x10000000ull, 0x10000),
         "a reserve range below 4 GiB is dropped but answered true");
   memset(&st, 0, sizeof(st));
   panvk_d3d12_internal_address_stats(ldev, false, &st);
   CHECK(ldev->as.data.windows == windows_before &&
            ldev->as.replay.count == ranges_before &&
            st.as_used == st1.as_used && st.data_used == st1.data_used,
         "the dropped range takes no address and opens no window");

   panvk_d3d12_internal_logical_device_destroy(ldev);
}

static void
case_backend_shader_caps(struct panvk_device *ldev)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   struct d3d12_device dev;
   struct d3d12_shader_caps caps;

   printf("  -- backend table: shader capabilities\n");

   memset(&dev, 0, sizeof(dev));
   dev.logical_device = ldev;
   memset(&caps, 0, sizeof(caps));

   CHECK(backend->shader_caps != NULL,
         "the backend table has the shader capabilities item");
   CHECK(backend->shader_caps(&dev, &caps),
         "shader capabilities are read through the backend table");
   CHECK(caps.min_subgroup_size == 16 && caps.max_subgroup_size == 16,
         "subgroup size is 16 through the backend table");
   CHECK((caps.subgroup_supported_stages &
          PANVK_D3D12_SHADER_STAGE_COMPUTE_BIT) != 0 &&
            (caps.subgroup_supported_stages &
             PANVK_D3D12_SHADER_STAGE_FRAGMENT_BIT) != 0,
         "subgroup stages contain compute and fragment");
   CHECK(caps.shader_int16 && caps.shader_float16 && caps.shader_int8 &&
            caps.storage_buffer_16bit_access &&
            caps.shader_buffer_int64_atomics &&
            caps.shader_integer_dot_product,
         "the shader features are enabled through the backend table");

   /* 判定函数的输入与按架构 10 的表值逐字段相同（守住"表值等于 PanVK 的实际
    * 报告"）：表里为真的各项目前都由内部设备启用，两处因此相等。
    *
    * 子组阶段只比前端有常量的六位（顶点、外壳、域、几何、片元与计算）：表值按这
    * 六位写，判定只要求其中的片元与计算（D3D12_SM_STAGES_REQUIRED）。PanVK 在网格
    * 开关打开时另报任务与网格两位，前端没有这两位的常量，表值不含它们；这两位
    * 单独核对：六位之外正好是网格开关给出的两位，没有别的位。 */
   {
      const uint32_t frontend_stages =
         D3D12_SM_STAGES_PRE_RASTER | D3D12_SM_STAGES_REQUIRED;
      const uint32_t mesh_stages =
         panvk_mesh_switch_on()
            ? (VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT)
            : 0u;
      struct d3d12_sm_inputs in;
      struct d3d12_sm_inputs arch;

      d3d12_shader_caps_sm_inputs(&caps, &in);
      CHECK(d3d12_sm_inputs_for_arch(D3D12_ARCH_V10, &arch),
            "the per-arch table has the arch 10 values");
      CHECK((in.subgroup_stages & ~frontend_stages) == mesh_stages,
            "outside the six stages of the judgement the device reports "
            "exactly the task and mesh stages of the PanVK mesh switch");
      CHECK(in.min_subgroup_size == arch.min_subgroup_size &&
               in.max_subgroup_size == arch.max_subgroup_size &&
               in.subgroup_ops == arch.subgroup_ops &&
               (in.subgroup_stages & frontend_stages) == arch.subgroup_stages &&
               in.scalar_block_layout == arch.scalar_block_layout &&
               in.uniform_buffer_standard_layout ==
                  arch.uniform_buffer_standard_layout &&
               in.shader_int16 == arch.shader_int16 &&
               in.shader_float16 == arch.shader_float16 &&
               in.shader_int8 == arch.shader_int8 &&
               in.storage_buffer_16bit == arch.storage_buffer_16bit &&
               in.denorm_preserve_f32 == arch.denorm_preserve_f32 &&
               in.denorm_ftz_f32 == arch.denorm_ftz_f32 &&
               in.compute_derivative_linear == arch.compute_derivative_linear &&
               in.compute_derivative_quads == arch.compute_derivative_quads &&
               in.storage_image_multisample == arch.storage_image_multisample &&
               in.shader_draw_parameters == arch.shader_draw_parameters &&
               in.buffer_int64_atomics == arch.buffer_int64_atomics &&
               in.shared_int64_atomics == arch.shared_int64_atomics &&
               in.image_int64_atomics == arch.image_int64_atomics &&
               in.required_subgroup_size_compute ==
                  arch.required_subgroup_size_compute &&
               in.maximal_reconvergence == arch.maximal_reconvergence &&
               in.quad_control == arch.quad_control &&
               in.integer_dot_product == arch.integer_dot_product &&
               in.shader_int64 == arch.shader_int64 &&
               in.maintenance9 == arch.maintenance9 &&
               in.long_vector == arch.long_vector &&
               in.max_vector_components == arch.max_vector_components,
            "the judgement inputs equal the arch 10 table");
      /* 内部设备启用了长向量：判定输入两项为真与 1024，判到 6.9 正式版。 */
      {
         const char *unmet = NULL;

         CHECK(in.long_vector && in.max_vector_components == 1024 &&
                  d3d12_sm_rules_highest(&in, &unmet) ==
                     (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118 &&
                  unmet == NULL,
               "the internal device answers shader model 6.9 with no unmet "
               "condition");
      }
   }

   CHECK(!backend->shader_caps(NULL, &caps) &&
            !backend->shader_caps(&dev, NULL),
         "shader capabilities reject a NULL device or output");
}

/* 绑定层级表值与 PanVK 报告的对照：从假 kmod 设备建出的物理设备读资源绑定层级 3
 * 要的七项特性（nullDescriptor、mutableDescriptorType、四项
 * descriptorBinding*UpdateAfterBind 与 descriptorBindingPartiallyBound）与三项每阶段
 * UPDATE_AFTER_BIND 上限，填成判定输入，与按架构 10 的表值逐字段相等。等级取本驱动
 * 的回答 11_0（数值 10）：表值只把这个等级原样带走，等级不来自 PanVK。三项上限的
 * 读数另写一行，供核对报告里的数值。 */
static void
case_bind_tier_table(struct panvk_physical_device *phys)
{
   struct d3d12_caps_bind_tier_inputs panvk;
   struct d3d12_caps_bind_tier_inputs table;
   const struct vk_features *f = &phys->vk.supported_features;
   const struct vk_properties *props = &phys->vk.properties;

   printf("  -- resource binding tier: the PanVK report equals the arch 10 "
          "table\n");

   panvk = (struct d3d12_caps_bind_tier_inputs){
      .null_descriptor = f->nullDescriptor,
      .mutable_descriptor_type = f->mutableDescriptorType,
      .uab_uniform_buffer = f->descriptorBindingUniformBufferUpdateAfterBind,
      .uab_storage_buffer = f->descriptorBindingStorageBufferUpdateAfterBind,
      .uab_storage_image = f->descriptorBindingStorageImageUpdateAfterBind,
      .uab_storage_texel_buffer =
         f->descriptorBindingStorageTexelBufferUpdateAfterBind,
      .partially_bound = f->descriptorBindingPartiallyBound,
      .max_uab_uniform_buffers =
         props->maxPerStageDescriptorUpdateAfterBindUniformBuffers,
      .max_uab_storage_buffers =
         props->maxPerStageDescriptorUpdateAfterBindStorageBuffers,
      .max_uab_storage_images =
         props->maxPerStageDescriptorUpdateAfterBindStorageImages,
      .level = D3D12_CAPS_LEVEL_11_0,
   };
   CHECK(d3d12_caps_bind_tier_inputs_for_arch(D3D12_ARCH_V10,
                                              D3D12_CAPS_LEVEL_11_0, &table),
         "the per-arch table has the arch 10 values");

   /* 三项上限是层级 3 的"整个堆"，读数不该为 0；先确认非 0，再逐字段比对。 */
   CHECK(panvk.max_uab_uniform_buffers != 0 &&
            panvk.max_uab_storage_buffers != 0 &&
            panvk.max_uab_storage_images != 0,
         "the UpdateAfterBind per-stage limits are non-zero on the device");
   printf("  info maxPerStageDescriptorUpdateAfterBind: uniform buffers %u, "
          "storage buffers %u, storage images %u\n",
          panvk.max_uab_uniform_buffers, panvk.max_uab_storage_buffers,
          panvk.max_uab_storage_images);

   CHECK(panvk.null_descriptor == table.null_descriptor,
         "nullDescriptor matches the arch 10 table");
   CHECK(panvk.mutable_descriptor_type == table.mutable_descriptor_type,
         "mutableDescriptorType matches the arch 10 table");
   CHECK(panvk.uab_uniform_buffer == table.uab_uniform_buffer,
         "descriptorBindingUniformBufferUpdateAfterBind matches the arch 10 "
         "table");
   CHECK(panvk.uab_storage_buffer == table.uab_storage_buffer,
         "descriptorBindingStorageBufferUpdateAfterBind matches the arch 10 "
         "table");
   CHECK(panvk.uab_storage_image == table.uab_storage_image,
         "descriptorBindingStorageImageUpdateAfterBind matches the arch 10 "
         "table");
   CHECK(panvk.uab_storage_texel_buffer == table.uab_storage_texel_buffer,
         "descriptorBindingStorageTexelBufferUpdateAfterBind matches the arch 10 "
         "table");
   CHECK(panvk.partially_bound == table.partially_bound,
         "descriptorBindingPartiallyBound matches the arch 10 table");
   CHECK(panvk.max_uab_uniform_buffers == table.max_uab_uniform_buffers &&
            panvk.max_uab_storage_buffers == table.max_uab_storage_buffers &&
            panvk.max_uab_storage_images == table.max_uab_storage_images,
         "the three UpdateAfterBind per-stage limits match the arch 10 table");
}

/* 后端表的变换反馈三项与流输出统计查询：设备对象只填内部逻辑设备，经
 * d3d12_device_panvk.c 装出的表在渲染通道内绑四个空槽（大小 0，即四个槽都不捕获）、
 * 带四个空计数缓冲开始与结束，通道之外在流输出统计池上按流号 1 开始与结束一次
 * 查询，最后正常结束命令缓冲。空槽与空计数缓冲都是 Vulkan 允许的写法：PanVK 一侧
 * 把空缓冲换成内部设备的 16 字节空缓冲、按大小 0 当"不捕获"。 */
static void
case_backend_stream_output(struct panvk_device *ldev)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   struct d3d12_device dev;
   struct d3d12_draw_render_params render;
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer cmdbuf = VK_NULL_HANDLE;
   void *query_pool = NULL;
   void *slots[4] = {NULL, NULL, NULL, NULL};
   const uint64_t offsets[4] = {0, 0, 0, 0};
   const uint64_t sizes[4] = {0, 0, 0, 0};
   VkResult result;
   HRESULT hr;

   printf("  -- backend table: transform feedback and stream output queries\n");

   memset(&dev, 0, sizeof(dev));
   dev.logical_device = ldev;

   CHECK(backend->cmd->cmd_bind_xfb_buffers != NULL &&
            backend->cmd->cmd_begin_xfb != NULL && backend->cmd->cmd_end_xfb != NULL,
         "the backend table has the three transform feedback items");

   {
      const VkCommandPoolCreateInfo pool_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
         .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
         .queueFamilyIndex = PANVK_QUEUE_FAMILY_GPU,
      };
      const VkCommandBufferAllocateInfo alloc_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
         .commandBufferCount = 1,
      };
      const VkCommandBufferBeginInfo begin_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      };
      const VkDevice device = panvk_device_to_handle(ldev);

      result = ldev->vk.dispatch_table.CreateCommandPool(device, &pool_info, NULL,
                                                         &pool);
      CHECK(result == VK_SUCCESS && pool != VK_NULL_HANDLE,
            "the command pool for the stream output case is created");
      if (result == VK_SUCCESS) {
         VkCommandBufferAllocateInfo alloc = alloc_info;

         alloc.commandPool = pool;
         result = ldev->vk.dispatch_table.AllocateCommandBuffers(device, &alloc,
                                                                 &cmdbuf);
         CHECK(result == VK_SUCCESS && cmdbuf != VK_NULL_HANDLE,
               "the command buffer for the stream output case is allocated");
      }

      if (cmdbuf != VK_NULL_HANDLE) {
         result = ldev->vk.dispatch_table.BeginCommandBuffer(cmdbuf,
                                                             &begin_info);
         CHECK(result == VK_SUCCESS,
               "the command buffer for the stream output case begins");
      }

      if (cmdbuf != VK_NULL_HANDLE && result == VK_SUCCESS) {
         /* 流输出统计池：建池收流输出统计类型，开始与结束带流号 1。变换反馈
          * 查询在通道外开始与结束（Vulkan 的规定）。顺序放在开通道之前：同一张
          * 命令缓冲先关掉一个没有附件的通道、再录这个查询时，PanVK 一侧在查询
          * 收尾时把堆写坏（进程以 0xC0000374 退出）；本用例只核前端表，把查询
          * 录在通道之前。 */
         hr = backend->query_pool_create(
            &dev, D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM, 2, 0,
            &query_pool);
         CHECK(hr == S_OK && query_pool != NULL,
               "the stream output statistics pool is created through the "
               "backend table");
         if (hr == S_OK && query_pool != NULL) {
            CHECK(backend->cmd->cmd_begin_query(&dev, cmdbuf, query_pool, 0, false,
                                           false, 1) == S_OK,
                  "the stream output statistics query begins on stream 1");
            CHECK(backend->cmd->cmd_end_query(&dev, cmdbuf, query_pool, 0, 1) ==
                     S_OK,
                  "the stream output statistics query ends on stream 1");
         }

         /* 无附件的通道：只核变换反馈在通道内的绑定、开始与结束。 */
         memset(&render, 0, sizeof(render));
         render.area_width = 64;
         render.area_height = 64;
         render.layer_count = 1;

         CHECK(backend->cmd->cmd_begin_rendering(&dev, cmdbuf, &render) == S_OK,
               "the channel opens through the backend table");
         CHECK(backend->cmd->cmd_bind_xfb_buffers(&dev, cmdbuf, slots, offsets,
                                             sizes) == S_OK,
               "four empty stream output slots are bound through the backend "
               "table");
         CHECK(backend->cmd->cmd_begin_xfb(&dev, cmdbuf, slots, offsets) == S_OK,
               "transform feedback begins through the backend table");
         CHECK(backend->cmd->cmd_end_xfb(&dev, cmdbuf, slots, offsets) == S_OK,
               "transform feedback ends through the backend table");
         CHECK(backend->cmd->cmd_end_rendering(&dev, cmdbuf) == S_OK,
               "the channel closes through the backend table");

         result = ldev->vk.dispatch_table.EndCommandBuffer(cmdbuf);
         CHECK(result == VK_SUCCESS,
               "the command buffer for the stream output case ends");

         if (query_pool != NULL)
            backend->query_pool_destroy(&dev, query_pool);
      }

      if (cmdbuf != VK_NULL_HANDLE)
         ldev->vk.dispatch_table.FreeCommandBuffers(device, pool, 1, &cmdbuf);
      if (pool != VK_NULL_HANDLE)
         ldev->vk.dispatch_table.DestroyCommandPool(device, pool, NULL);
   }
}

/* rk3588gpu-win：读一条 GPU 队列的 poly heap 两个地址。按架构各编
 * 一份的函数只有 CSF 架构（v10 及以后）有实现，JM 的队列在 Windows 上无法创建
 * （jm/panvk_vX_gpu_queue.c 的桩），非 CSF 架构写 0。 */
static void
queue_poly_heap_addrs(unsigned arch, const struct vk_queue *vk_queue,
                      uint64_t *state, uint64_t *buffer)
{
   void panvk_v10_gpu_queue_poly_heap_addrs(const struct vk_queue *vk_queue,
                                            uint64_t *state, uint64_t *buffer);
#ifndef PAN_V10_ONLY
   void panvk_v12_gpu_queue_poly_heap_addrs(const struct vk_queue *vk_queue,
                                            uint64_t *state, uint64_t *buffer);
   void panvk_v13_gpu_queue_poly_heap_addrs(const struct vk_queue *vk_queue,
                                            uint64_t *state, uint64_t *buffer);
#endif

   if (arch == 10)
      panvk_v10_gpu_queue_poly_heap_addrs(vk_queue, state, buffer);
#ifndef PAN_V10_ONLY
   else if (arch == 12)
      panvk_v12_gpu_queue_poly_heap_addrs(vk_queue, state, buffer);
   else if (arch == 13)
      panvk_v13_gpu_queue_poly_heap_addrs(vk_queue, state, buffer);
#endif
   else {
      *state = 0;
      *buffer = 0;
   }
}

/* ---- 稀疏一节（D12-TILE-RSVD 与 D12-TILE-MAP） ---------------------------- */

/* 假 kmod 的立即映射、预留与释放的记录。假传输没有页表更新入口时
 * panvk_sparse_update 退回立即映射（一次调用逐段落到 map_gpu_virtual_address），
 * 因此这一组记录就是绑定实际落的地址、长度与内存偏移。上限之外的调用只计数。 */
#define SPARSE_MAP_RECORDS 32

struct sparse_map_record {
   uint64_t address;
   uint64_t pages;
   uint32_t allocation;
   uint64_t offset_pages;
};

static struct sparse_map_record sparse_map_records[SPARSE_MAP_RECORDS];
static uint32_t sparse_map_count;
static uint64_t sparse_reserve_sizes[SPARSE_MAP_RECORDS];
static uint32_t sparse_reserve_count;
static uint32_t sparse_free_count;

static NTSTATUS (*sparse_map_orig)(void *ctx,
                                   D3DDDI_MAPGPUVIRTUALADDRESS *args);
static NTSTATUS (*sparse_reserve_orig)(
   void *ctx, D3DDDI_RESERVEGPUVIRTUALADDRESS *args);
static NTSTATUS (*sparse_free_orig)(void *ctx,
                                    D3DKMT_FREEGPUVIRTUALADDRESS *args);

static NTSTATUS
sparse_map_record(void *ctx, D3DDDI_MAPGPUVIRTUALADDRESS *args)
{
   const uint32_t index = sparse_map_count;
   NTSTATUS nt = sparse_map_orig(ctx, args);

   if (nt == 0 && index < SPARSE_MAP_RECORDS) {
      sparse_map_records[index] = (struct sparse_map_record){
         .address = args->VirtualAddress != 0 ? args->VirtualAddress
                                              : args->BaseAddress,
         .pages = args->SizeInPages,
         .allocation = args->hAllocation,
         .offset_pages = args->OffsetInPages,
      };
   }
   sparse_map_count++;
   return nt;
}

/* 假传输的预留回请求的起点（0），kmod 把 0 当作"没有拿到地址"而判失败；这里在
 * 原回调之后补一个每段递增的非 0 起点，模拟内核按 VidMm 取一段地址。片段长度照
 * 实记下。 */
static NTSTATUS
sparse_reserve_record(void *ctx, D3DDDI_RESERVEGPUVIRTUALADDRESS *args)
{
   const uint32_t index = sparse_reserve_count;
   NTSTATUS nt = sparse_reserve_orig(ctx, args);

   if (nt == 0 && args->VirtualAddress == 0)
      args->VirtualAddress = 0x30000000000ull + (uint64_t)index * 0x1000000ull;
   if (index < SPARSE_MAP_RECORDS)
      sparse_reserve_sizes[index] = args->Size;
   sparse_reserve_count++;
   return nt;
}

static NTSTATUS
sparse_free_record(void *ctx, D3DKMT_FREEGPUVIRTUALADDRESS *args)
{
   sparse_free_count++;
   return sparse_free_orig(ctx, args);
}

/* 页表更新入口的记录：记下第一次调用的上下文、栅栏、栅栏值与 Flags.DoNotWait，
 * 以及每次调用的操作（上限之外只计数）。
 *
 * 上下文是 sparse_update_ok_hcontext（用例建的队列的组）时回成功：前端带队列的
 * 绑定只排队、不在 CPU 上等，假传输的监视栅栏不被推进也不会卡住；用例据记下的
 * 操作核对绑定落的地址、长度与内存偏移。其它上下文（建立时映黑洞用的设备稀疏
 * 上下文，返回前要 CPU 等完成点）返回 STATUS_NOT_SUPPORTED，让 kmod 照没有更新
 * 入口时那样退回立即映射：假传输的监视栅栏不会被分页上下文推进，回成功时那里
 * 等完成点会一直等不到。 */
#define SPARSE_UPDATE_OPS 16

struct sparse_update_op_record {
   uint32_t type;
   uint64_t address;
   uint64_t size;
   uint32_t allocation;
   uint64_t offset;
   uint64_t alloc_size;
};

static uint32_t sparse_update_count;
static uint64_t sparse_update_hcontext;
static uint32_t sparse_update_fence;
static uint64_t sparse_update_fence_value;
static bool sparse_update_do_not_wait;
static uint64_t sparse_update_ok_hcontext;
static struct sparse_update_op_record sparse_update_ops[SPARSE_UPDATE_OPS];
static uint32_t sparse_update_op_count;
/* 失败注入：sparse_update_ok_hcontext 上的第几次调用返回 STATUS_UNSUCCESSFUL
 * （从 1 起，0 表示不注入）；sparse_update_ok_calls 是该上下文上的调用次数。 */
static uint32_t sparse_update_fail_call;
static uint32_t sparse_update_ok_calls;

static NTSTATUS
sparse_update_record(void *ctx, const struct pan_wddm_update_va_args *args)
{
   (void)ctx;
   if (sparse_update_count == 0) {
      sparse_update_hcontext = args->hcontext;
      sparse_update_fence = args->fence_handle;
      sparse_update_fence_value = args->fence_value;
      sparse_update_do_not_wait = args->do_not_wait;
   }
   sparse_update_count++;
   if (sparse_update_ok_hcontext == 0 ||
       args->hcontext != sparse_update_ok_hcontext)
      return (NTSTATUS)0xC00000BBL; /* STATUS_NOT_SUPPORTED */

   sparse_update_ok_calls++;
   if (sparse_update_fail_call != 0 &&
       sparse_update_ok_calls == sparse_update_fail_call)
      return (NTSTATUS)0xC0000001L; /* STATUS_UNSUCCESSFUL */

   for (uint32_t i = 0; i < args->op_count; i++) {
      const struct pan_kmod_va_update_op *op = &args->ops[i];

      if (sparse_update_op_count < SPARSE_UPDATE_OPS) {
         sparse_update_ops[sparse_update_op_count] =
            (struct sparse_update_op_record){
               .type = (uint32_t)op->type,
               .address = op->va.start,
               .size = op->va.size,
               .allocation = op->map.bo != NULL ? op->map.bo->handle : 0,
               .offset = op->map.offset,
               .alloc_size = op->map.alloc_size,
            };
      }
      sparse_update_op_count++;
   }
   return 0;
}

/* 清掉页表更新的记录，第一次调用的栅栏值置为 UINT64_MAX（与 0 区分）。 */
static void
sparse_update_reset(void)
{
   sparse_update_count = 0;
   sparse_update_hcontext = 0;
   sparse_update_fence = 0;
   sparse_update_fence_value = UINT64_MAX;
   sparse_update_do_not_wait = true;
   sparse_update_op_count = 0;
   sparse_update_fail_call = 0;
   sparse_update_ok_calls = 0;
}

/* 最近一次排队的绑定之后是否在 group 上下文上 GPU 等了 fence 到达 done：
 * 从 d3d12_fake_kmod_queue_events_reset 之后的记录里找。 */
static bool
sparse_gpu_wait_seen(uint64_t group, uint32_t fence, uint64_t done)
{
   for (int i = 0; i < d3d12_fake_kmod_queue_event_count(); i++) {
      const struct d3d12_fake_kmod_queue_event *ev =
         d3d12_fake_kmod_queue_event(i);

      if (ev->kind == D3D12_FAKE_KMOD_QUEUE_EVENT_GPU_WAIT &&
          ev->hcontext == group && ev->object == fence && ev->value == done)
         return true;
   }
   return false;
}

/* 稀疏一节的用例（模块文档 rk3588gpu-win/docs/d3d12/tiled/reserved/ 与
 * rk3588gpu-win/docs/d3d12/tiled/tile-mappings/）：经后端表在内部逻辑设备上建 200000 字节的
 * 保留缓冲与 512×512 R8G8B8A8 3 级的保留纹理，取布局、格式属性与特性；把缓冲的
 * 一块与图像的一块绑到 64 KiB 的内存，再整段绑回零页；拆除后预留与释放的条数
 * 配平。建立时的黑洞映射经立即映射落地；带队列的绑定只排队：用例核对交给页表
 * 更新入口的操作（地址、长度与内存偏移）、Flags.DoNotWait 为 0、完成点，以及
 * 排出之后在队列的上下文上有一次 GPU 等待，等这条队列的完成栅栏到达完成点。
 * 同步点为 0 与非 0 各一例。 */
static void
case_sparse(struct panvk_device *ldev)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   struct d3d12_device dev;
   struct d3d12_sparse_buffer_info buffer_info;
   struct d3d12_sparse_image_layout layout;
   struct d3d12_sparse_format_props format_props;
   struct d3d12_sparse_features features;
   const struct d3d12_image_params params = {
      .type = D3D12DDI_RT_TEXTURE2D,
      .format = PIPE_FORMAT_R8G8B8A8_UNORM,
      .width = 512,
      .height = 512,
      .depth_or_layers = 1,
      .mip_levels = 3,
      .sample_count = 1,
      .usage = D3D12_IMAGE_USAGE_TRANSFER_SRC | D3D12_IMAGE_USAGE_TRANSFER_DST |
               D3D12_IMAGE_USAGE_SAMPLED | D3D12_IMAGE_USAGE_STORAGE,
   };
   void *buffer = NULL;
   void *image = NULL;
   uint64_t image_address = 0;
   VkDeviceMemory mem_a = VK_NULL_HANDLE;
   VkDeviceMemory mem_zero = VK_NULL_HANDLE;
   uint64_t done = 0;
   uint64_t group = 0;
   uint32_t maps_before;
   uint32_t gpu_waits_before;
   void *queue = NULL;
   NTSTATUS (*update_orig)(void *, const struct pan_wddm_update_va_args *);
   HRESULT hr;

   printf("  -- sparse: reserved buffer and image, layout, format and bindings\n");

   /* 只在本用例内包装假 kmod 的三项：用例前后其它用例看到的传输表不变。 */
   sparse_map_orig = fk.full_xport.map_gpu_virtual_address;
   sparse_reserve_orig = fk.full_xport.reserve_gpu_virtual_address;
   sparse_free_orig = fk.full_xport.free_gpu_virtual_address;
   fk.full_xport.map_gpu_virtual_address = sparse_map_record;
   fk.full_xport.reserve_gpu_virtual_address = sparse_reserve_record;
   fk.full_xport.free_gpu_virtual_address = sparse_free_record;
   sparse_map_count = 0;
   sparse_reserve_count = 0;
   sparse_free_count = 0;

   memset(&dev, 0, sizeof(dev));
   dev.logical_device = ldev;

   /* 绑定一律带队列：D3D12 传输上的设备没有设备稀疏上下文，前端的绑定两项收到
    * 空队列时拒绝。这条队列还没有提交过，完成时间线停在 0，绑定的同步点取 0。 */
   update_orig = fk.full_xport.update_gpu_virtual_address;
   fk.full_xport.update_gpu_virtual_address = sparse_update_record;
   sparse_update_count = 0;
   hr = backend->queue_create(&dev, (void *)0x1234,
                              (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR,
                              &queue);
   CHECK(hr == S_OK && queue != NULL,
         "the queue that orders the sparse bindings is created");
   if (queue != NULL)
      group = panvk_d3d12_internal_queue_group_handle(
         (struct panvk_d3d12_queue *)queue);

   /* 保留缓冲：200000 字节 → 4 块，段按 64 KiB 取整为 262144。 */
   hr = backend->sparse->sparse_buffer_create(
      &dev, (VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
             VK_BUFFER_USAGE_TRANSFER_DST_BIT |
             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT),
      200000, &buffer, &buffer_info);
   CHECK(hr == S_OK && buffer != NULL && buffer_info.address != 0 &&
            buffer_info.tile_count == 4,
         "the reserved buffer is created with 4 tiles of 64 KiB");
   CHECK(sparse_reserve_count == 1 &&
            sparse_reserve_sizes[0] == 262144,
         "the buffer reservation is the size rounded up to 64 KiB blocks");
   if (buffer != NULL) {
      /* 建立时整段映到设备的黑洞（未驻留部分的确定字节），至少一次映射。 */
      CHECK(sparse_map_count >= 1,
            "the reserved buffer is mapped to the device blackhole when created");
   }

   /* 保留纹理：512×512 R8G8B8A8 3 级。 */
   hr = backend->sparse->sparse_image_create(&dev, &params, &image, &image_address);
   CHECK(hr == S_OK && image != NULL && image_address != 0,
         "the reserved 512x512 R8G8B8A8 3-mip image is created");
   CHECK(sparse_reserve_count == 2,
         "the image reservation is a segment of its own");
   if (image != NULL) {
      hr = backend->sparse->sparse_image_layout(&dev, image, &layout);
      CHECK(hr == S_OK && layout.granularity_width == 128 &&
               layout.granularity_height == 128 &&
               layout.granularity_depth == 1 && layout.standard &&
               layout.packed_tiles_per_slice == 0,
            "the image layout reports a 128x128 standard block and no packed "
            "tile");
      /* 512×512 3 级的三级宽高都是 128×128 块的整数倍：PanVK 按规范把这样的级
       * 单独绑定，不放进 mip 尾，起点报级数 3、尾大小 0，与层级 1 规则算出的打包
       * 起点 3 相同。 */
      CHECK(layout.mip_tail_first_lod == 3 && layout.mip_tail_size == 0,
            "the image layout has no mip tail, as the tier-1 rule wants");
      printf("     sparse layout: miptail first lod %u size %" PRIu64
             " offset %" PRIu64 " stride %" PRIu64
             " (tier-1 rule wants 3: no level is a partial block)\n",
             layout.mip_tail_first_lod, layout.mip_tail_size,
             layout.mip_tail_offset, layout.mip_tail_stride);
   }

   hr = backend->sparse->sparse_format_props(
      &dev, PIPE_FORMAT_R8G8B8A8_UNORM, 1,
      (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
       VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT),
      &format_props);
   CHECK(hr == S_OK && format_props.supported &&
            format_props.granularity_width == 128 &&
            format_props.granularity_height == 128,
         "the sparse format query accepts R8G8B8A8 with one sample");
   hr = backend->sparse->sparse_format_props(
      &dev, PIPE_FORMAT_R8G8B8A8_UNORM, 4,
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      &format_props);
   CHECK(hr == S_OK && !format_props.supported,
         "the sparse format query rejects four samples");

   CHECK(backend->sparse->sparse_features(&dev, &features),
         "the sparse feature report is read through the backend table");
   CHECK(features.sparse_binding &&
            features.sparse_residency_buffer &&
            features.sparse_residency_image_2d &&
            features.residency_standard_2d_block_shape &&
            !features.sparse_residency_4_samples &&
            features.filter_minmax_single_component_formats,
         "the feature report matches PanVK on v10: sparse binding, buffer and "
         "2D image, standard 2D blocks, no 4 samples, min/max filtering");

   /* 两块 64 KiB 的驱动内部内存：一块当堆块，一块当零页。 */
   {
      uint64_t address = 0;

      if (panvk_d3d12_internal_memory_import(
             ldev, 0x40003040u, NULL, 65536, 65536,
             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false, &mem_a, &address,
             NULL) != VK_SUCCESS)
         mem_a = VK_NULL_HANDLE;
      CHECK(mem_a != VK_NULL_HANDLE && address != 0,
            "the 64 KiB heap block memory is imported");

      address = 0;
      if (panvk_d3d12_internal_memory_import(
             ldev, 0x40003041u, NULL, 65536, 65536,
             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false, &mem_zero, &address,
             NULL) != VK_SUCCESS)
         mem_zero = VK_NULL_HANDLE;
      CHECK(mem_zero != VK_NULL_HANDLE && address != 0,
            "the 64 KiB zero page memory is imported");
   }

   if (buffer != NULL && mem_a != VK_NULL_HANDLE) {
      /* 后端表按 void * 收内存句柄；32 位目标上 VkDeviceMemory 是 uint64_t，按
       * d3d12_panvk_backend.h 的 D3D12_PANVK_FROM_VK 经 uintptr_t 换算。 */
      const struct d3d12_sparse_opaque_bind op = {
         .resource_offset = 0,
         .size = 65536,
         .memory = (void *)(uintptr_t)mem_a,
         .memory_offset = 0,
      };
      const struct d3d12_sparse_bind batch = {
         .buffer = buffer,
         .opaque = &op,
         .opaque_count = 1,
      };

      /* 空队列：前端写原因拒绝，不交给 PanVK。建立时的黑洞映射已经调过页表
       * 更新入口（这台测试设备的传输不属于"由调用方排序"，建立时照旧映射），
       * 计数从这里清零，只看绑定两项。 */
      sparse_update_reset();
      maps_before = sparse_map_count;
      hr = backend->sparse->sparse_bind(&dev, NULL, 0, &batch, &done);
      CHECK(hr == E_INVALIDARG && sparse_map_count == maps_before &&
               sparse_update_count == 0,
            "a sparse bind without a queue is rejected with E_INVALIDARG "
            "before PanVK");
      hr = backend->sparse->sparse_bind_repeat(&dev, NULL, 0, buffer, NULL,
                                       (void *)(uintptr_t)mem_a, 0, 65536,
                                       &done);
      CHECK(hr == E_INVALIDARG && sparse_map_count == maps_before &&
               sparse_update_count == 0,
            "a repeat bind without a queue is rejected with E_INVALIDARG");

      /* 带队列的绑定：同步点为 0（队列还没有提交过）。一项操作一块，完成点
       * 为 0 + 1。 */
      sparse_update_reset();
      sparse_update_ok_hcontext = group;
      d3d12_fake_kmod_queue_events_reset();
      gpu_waits_before = d3d12_fake_kmod_queue_stats()->gpu_waits;
      maps_before = sparse_map_count;
      done = 0;
      hr = backend->sparse->sparse_bind(&dev, queue, 0, &batch, &done);
      printf("     buffer bind: HRESULT 0x%08lx, done %" PRIu64 ", page table "
             "update context %" PRIu64 " fence 0x%x value %" PRIu64
             " DoNotWait %u, GPU waits %u\n",
             (unsigned long)hr, done, sparse_update_hcontext,
             sparse_update_fence, sparse_update_fence_value,
             (unsigned)sparse_update_do_not_wait,
             d3d12_fake_kmod_queue_stats()->gpu_waits - gpu_waits_before);
      CHECK(hr == S_OK && done == 1,
            "the first buffer tile is queued after point 0 of the queue and "
            "completes at point 1");
      CHECK(sparse_update_count == 1 && sparse_update_hcontext == group &&
               group != 0 && sparse_update_fence != 0 &&
               sparse_update_fence_value == 0,
            "a queue with point 0 still gives the sync point: the page table "
            "update names the queue's context and fence with value 0");
      CHECK(!sparse_update_do_not_wait,
            "the queued page table update keeps Flags.DoNotWait at 0, so the "
            "system waits for the sync point on the GPU");
      CHECK(d3d12_fake_kmod_queue_stats()->gpu_waits == gpu_waits_before + 1 &&
               sparse_gpu_wait_seen(group, sparse_update_fence, 1),
            "after queueing, the queue's context waits on the GPU for its "
            "completion fence to reach point 1");
      CHECK(sparse_map_count == maps_before && sparse_update_op_count == 1 &&
               sparse_update_ops[0].type == PAN_KMOD_VA_UPDATE_MAP &&
               sparse_update_ops[0].address == buffer_info.address &&
               sparse_update_ops[0].size == 65536 &&
               sparse_update_ops[0].allocation == 0x40003040u &&
               sparse_update_ops[0].offset == 0,
            "the binding queues one MAP of 64 KiB at the buffer segment start "
            "from the heap block's offset 0, with no immediate mapping");

      if (mem_zero != VK_NULL_HANDLE) {
         /* 同步点非 0：排在上一次绑定的完成点 1 之后，完成点为 2。 */
         const uint64_t after = done;

         maps_before = sparse_map_count;
         sparse_update_reset();
         d3d12_fake_kmod_queue_events_reset();
         gpu_waits_before = d3d12_fake_kmod_queue_stats()->gpu_waits;
         hr = backend->sparse->sparse_bind_repeat(&dev, queue, after, buffer, NULL,
                                          (void *)(uintptr_t)mem_zero, 0,
                                          65536, &done);
         CHECK(hr == S_OK && after == 1 && done == 2,
               "the whole buffer segment is queued to the zero page after "
               "point 1 and completes at point 2");
         CHECK(sparse_update_count == 1 && sparse_update_hcontext == group &&
                  sparse_update_fence != 0 && sparse_update_fence_value == 1 &&
                  !sparse_update_do_not_wait,
               "a repeat bind after point 1 names the queue's context and fence "
               "with value 1 and Flags.DoNotWait 0");
         CHECK(d3d12_fake_kmod_queue_stats()->gpu_waits ==
                     gpu_waits_before + 1 &&
                  sparse_gpu_wait_seen(group, sparse_update_fence, 2),
               "after the repeat bind, the queue's context waits on the GPU "
               "for its completion fence to reach point 2");
         printf("     repeat bind: %u op(s), first address 0x%" PRIx64
                " size 0x%" PRIx64 " allocation 0x%x offset %" PRIu64
                " alloc size 0x%" PRIx64 "\n", sparse_update_op_count,
                sparse_update_ops[0].address, sparse_update_ops[0].size,
                sparse_update_ops[0].allocation, sparse_update_ops[0].offset,
                sparse_update_ops[0].alloc_size);
         CHECK(sparse_map_count == maps_before && sparse_update_op_count == 1 &&
                  sparse_update_ops[0].address == buffer_info.address &&
                  sparse_update_ops[0].size == 262144 &&
                  sparse_update_ops[0].allocation == 0x40003041u &&
                  sparse_update_ops[0].offset == 0 &&
                  sparse_update_ops[0].alloc_size == 65536,
               "the repeat binding queues one MAP of the whole segment that "
               "repeats the zero page from offset 0");
      }

      /* 第二块回错：129 项（同一块重复绑 129 次，一项一个操作）分两块，第一块
       * 128 项排出后第二块回错。分页上下文会把栅栏信号到 after + 1，所以入口
       * 返回失败，同时在队列上下文上 GPU 等 after + 1，交回 after + 1，队列的
       * 下一个信号点从 after + 2 起（空提交交回的点）。 */
      {
         static struct d3d12_sparse_opaque_bind ops129[129];
         struct d3d12_sparse_bind batch129 = {
            .buffer = buffer,
            .opaque = ops129,
            .opaque_count = 129,
         };
         uint64_t after = 0, next = 0;

         for (unsigned i = 0; i < 129; i++)
            ops129[i] = op;

         hr = backend->queue_submit(&dev, queue, NULL, 0, NULL, 0, &after);
         CHECK(hr == S_OK && after != 0,
               "an empty submission gives the sync point for the failing bind");

         sparse_update_reset();
         sparse_update_fail_call = 2;
         d3d12_fake_kmod_queue_events_reset();
         gpu_waits_before = d3d12_fake_kmod_queue_stats()->gpu_waits;
         maps_before = sparse_map_count;
         done = 0;
         hr = backend->sparse->sparse_bind(&dev, queue, after, &batch129, &done);
         printf("     second chunk fails: HRESULT 0x%08lx, after %" PRIu64
                ", done %" PRIu64 ", %u update call(s), GPU waits %u\n",
                (unsigned long)hr, after, done, sparse_update_count,
                d3d12_fake_kmod_queue_stats()->gpu_waits - gpu_waits_before);
         CHECK(hr != S_OK && sparse_update_count == 2 &&
                  sparse_update_fence_value == after &&
                  sparse_map_count == maps_before,
               "the second chunk of 129 operations fails after the first chunk "
               "is queued at the sync point, with no immediate mapping");
         CHECK(done == after + 1,
               "the failing bind still returns the completion point of the "
               "queued first chunk");
         CHECK(d3d12_fake_kmod_queue_stats()->gpu_waits ==
                     gpu_waits_before + 1 &&
                  sparse_gpu_wait_seen(group, sparse_update_fence, after + 1),
               "the queue's context waits on the GPU for the queued first "
               "chunk's completion point");

         hr = backend->queue_submit(&dev, queue, NULL, 0, NULL, 0, &next);
         CHECK(hr == S_OK && next == after + 2,
               "the next submission signals one past the queued chunk's "
               "completion point");
      }
   }

   if (image != NULL && mem_a != VK_NULL_HANDLE) {
      const struct d3d12_sparse_image_bind bind = {
         .memory = (void *)(uintptr_t)mem_a,
         .memory_offset = 0,
         .mip_level = 0,
         .array_layer = 0,
         .width = 128,
         .height = 128,
         .depth = 1,
      };
      const struct d3d12_sparse_bind batch = {
         .image = image,
         .image_binds = &bind,
         .image_bind_count = 1,
      };

      maps_before = sparse_map_count;
      sparse_update_reset();
      hr = backend->sparse->sparse_bind(&dev, queue, 0, &batch, &done);
      CHECK(hr == S_OK,
            "the first image block is queued after point 0 of the queue");
      CHECK(sparse_map_count == maps_before && sparse_update_op_count >= 1 &&
               sparse_update_ops[0].address >= image_address &&
               sparse_update_ops[0].address <
                  image_address + sparse_reserve_sizes[1] &&
               sparse_update_ops[0].allocation == 0x40003040u,
            "the image block is queued inside the image segment from the heap "
            "block");

      if (mem_zero != VK_NULL_HANDLE) {
         hr = backend->sparse->sparse_bind_repeat(&dev, queue, 0, NULL, image,
                                          (void *)(uintptr_t)mem_zero, 0,
                                          65536, &done);
         CHECK(hr == S_OK,
               "the whole image segment is mapped to the zero page");
      }
   }

   if (image != NULL)
      backend->sparse->sparse_image_destroy(&dev, image);
   if (buffer != NULL)
      backend->sparse->sparse_buffer_destroy(&dev, buffer);

   CHECK(sparse_free_count == sparse_reserve_count,
         "the reservations are released once per sparse object");

   if (mem_a != VK_NULL_HANDLE)
      panvk_d3d12_internal_memory_free(ldev, mem_a);
   if (mem_zero != VK_NULL_HANDLE)
      panvk_d3d12_internal_memory_free(ldev, mem_zero);
   if (queue != NULL)
      backend->queue_destroy(&dev, queue, true);

   sparse_update_ok_hcontext = 0;
   fk.full_xport.update_gpu_virtual_address = update_orig;
   fk.full_xport.map_gpu_virtual_address = sparse_map_orig;
   fk.full_xport.reserve_gpu_virtual_address = sparse_reserve_orig;
   fk.full_xport.free_gpu_virtual_address = sparse_free_orig;
}

/* 一条队列完成时间线的 WDDM 监视栅栏句柄（取法与后端一致：信号量的当前 vk_sync
 * 经 vk_wddm_sync_resolve 换成监视栅栏）。取不到时返回 0。 */
static uint32_t
queue_completion_fence(void *queue)
{
   const VkSemaphore completion =
      panvk_d3d12_internal_queue_completion((struct panvk_d3d12_queue *)queue);
   struct vk_wddm_sync *wsync = NULL;
   uint64_t value = 0;

   if (completion == VK_NULL_HANDLE)
      return 0;

   VK_FROM_HANDLE(vk_semaphore, sem, completion);

   if (vk_wddm_sync_resolve(vk_semaphore_get_active_sync(sem), 1, &wsync,
                            &value) != VK_SUCCESS ||
       wsync == NULL)
      return 0;
   return wsync->fence.handle;
}

/* 后端表的跨队列 GPU 等待（queue_gpu_wait_queue，模块文档
 * rk3588gpu-win/docs/d3d12/tiled/reserved/ 的"其它队列的次序"）：经真的后端表在内部逻辑设备上
 * 建两条队列 A、B。参数不合时拒绝；点 0 不发等待；B 等 A 的点 5（未到）时，在 B
 * 的上下文上有一次 GPU 等待（对象是 A 的完成栅栏、值 5），随后一次 GPU 信号，B 的
 * 点从 0 加到 1；A 再等 B 的点 1 时它已到（假 kmod 的 GPU 信号立即写值），不发
 * 等待与信号。 */
static void
case_queue_gpu_wait_queue(struct panvk_device *ldev)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   struct d3d12_device dev;
   void *queue_a = NULL;
   void *queue_b = NULL;
   uint64_t group_b = 0;
   uint32_t fence_a = 0;
   uint32_t waits_before, signals_before;
   uint64_t point = 0;
   bool seen = false;
   HRESULT hr;

   printf("  -- queue GPU wait on another queue\n");

   memset(&dev, 0, sizeof(dev));
   dev.logical_device = ldev;

   CHECK(backend->queue_gpu_wait_queue != NULL,
         "the backend table has the cross-queue GPU wait");
   if (backend->queue_gpu_wait_queue == NULL)
      return;
   hr = backend->queue_create(&dev, (void *)0x1234,
                              (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR,
                              &queue_a);
   CHECK(hr == S_OK && queue_a != NULL, "queue A is created");
   hr = backend->queue_create(&dev, (void *)0x1234,
                              (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR,
                              &queue_b);
   CHECK(hr == S_OK && queue_b != NULL, "queue B is created");
   if (queue_a == NULL || queue_b == NULL)
      goto out;
   group_b = panvk_d3d12_internal_queue_group_handle(
      (struct panvk_d3d12_queue *)queue_b);
   fence_a = queue_completion_fence(queue_a);
   CHECK(group_b != 0 && fence_a != 0,
         "queue B has a kernel context and queue A a completion fence");

   point = 0;
   hr = backend->queue_gpu_wait_queue(&dev, queue_b, NULL, 5, &point);
   CHECK(hr == E_INVALIDARG && point == 0,
         "a wait without the other queue is rejected with E_INVALIDARG");
   hr = backend->queue_gpu_wait_queue(&dev, queue_b, queue_b, 5, &point);
   CHECK(hr == E_INVALIDARG && point == 0,
         "a queue waiting on itself is rejected with E_INVALIDARG");

   waits_before = d3d12_fake_kmod_queue_stats()->gpu_waits;
   signals_before = d3d12_fake_kmod_queue_stats()->gpu_signals;
   hr = backend->queue_gpu_wait_queue(&dev, queue_b, queue_a, 0, &point);
   CHECK(hr == S_OK && point == 0 &&
            d3d12_fake_kmod_queue_stats()->gpu_waits == waits_before &&
            d3d12_fake_kmod_queue_stats()->gpu_signals == signals_before,
         "point 0 issues no GPU wait and no signal");

   d3d12_fake_kmod_queue_events_reset();
   hr = backend->queue_gpu_wait_queue(&dev, queue_b, queue_a, 5, &point);
   for (int i = 0; i < d3d12_fake_kmod_queue_event_count(); i++) {
      const struct d3d12_fake_kmod_queue_event *ev =
         d3d12_fake_kmod_queue_event(i);

      if (ev->kind == D3D12_FAKE_KMOD_QUEUE_EVENT_GPU_WAIT &&
          ev->hcontext == group_b && ev->object == fence_a && ev->value == 5)
         seen = true;
   }
   printf("     wait: HRESULT 0x%08lx, point %" PRIu64 ", GPU waits %u, "
          "GPU signals %u\n", (unsigned long)hr, point,
          d3d12_fake_kmod_queue_stats()->gpu_waits - waits_before,
          d3d12_fake_kmod_queue_stats()->gpu_signals - signals_before);
   CHECK(hr == S_OK && point == 1,
         "queue B waits for point 5 of queue A and its own point goes to 1");
   CHECK(seen && d3d12_fake_kmod_queue_stats()->gpu_waits == waits_before + 1,
         "the GPU wait is on queue B's context for queue A's completion fence "
         "at 5");
   CHECK(d3d12_fake_kmod_queue_stats()->gpu_signals == signals_before + 1,
         "queue B's completion timeline is signalled once after the wait");

   /* B 的时间线已被信号到 1：A 等 B 的点 1 时直接回成功。 */
   waits_before = d3d12_fake_kmod_queue_stats()->gpu_waits;
   signals_before = d3d12_fake_kmod_queue_stats()->gpu_signals;
   point = 0;
   hr = backend->queue_gpu_wait_queue(&dev, queue_a, queue_b, 1, &point);
   CHECK(hr == S_OK && point == 0 &&
            d3d12_fake_kmod_queue_stats()->gpu_waits == waits_before &&
            d3d12_fake_kmod_queue_stats()->gpu_signals == signals_before,
         "a point that is already reached issues no GPU wait and no signal");

out:
   if (queue_a != NULL)
      backend->queue_destroy(&dev, queue_a, true);
   if (queue_b != NULL)
      backend->queue_destroy(&dev, queue_b, true);
}

/* 假后端的稀疏一节：记对象、块目标与失败注入。用表直接调用，不经设备（模块
 * 文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/ 的假后端约定）。 */
static void
case_sparse_fake_backend(void)
{
   const struct d3d12_device_backend *table;
   struct d3d12_device dev;
   struct d3d12_sparse_buffer_info info;
   struct d3d12_sparse_image_layout layout;
   struct d3d12_sparse_format_props format_props;
   struct d3d12_sparse_features features;
   const struct d3d12_image_params params = {
      .type = D3D12DDI_RT_TEXTURE2D,
      .format = PIPE_FORMAT_R8G8B8A8_UNORM,
      .width = 512,
      .height = 512,
      .depth_or_layers = 1,
      .mip_levels = 3,
      .sample_count = 1,
   };
   const struct d3d12_sparse_opaque_bind op0 = {
      .resource_offset = 0,
      .size = 65536,
      .memory = (void *)(uintptr_t)0x5001,
      .memory_offset = 0,
   };
   const struct d3d12_sparse_opaque_bind op1 = {
      .resource_offset = 65536,
      .size = 65536,
      .memory = (void *)(uintptr_t)0x5002,
      .memory_offset = 0,
   };
   struct d3d12_sparse_bind batch = {
      .opaque = &op0,
      .opaque_count = 1,
   };
   void *buffer = NULL;
   void *image = NULL;
   void *fake_queue = (void *)(uintptr_t)0x7000;
   uint64_t done = 0;
   uint64_t memory = 0;
   uint64_t memory_offset = 0;
   HRESULT hr;

   printf("  -- sparse: the fake backend records block targets and rejects a "
          "binding\n");

   d3d12_fake_backend_reset();
   table = d3d12_fake_backend_table();
   memset(&dev, 0, sizeof(dev));

   hr = table->sparse->sparse_buffer_create(&dev, 0x1u, 200000, &buffer, &info);
   CHECK(hr == S_OK && buffer != NULL && info.tile_count == 4 &&
            info.address != 0,
         "the fake backend creates a reserved buffer of 4 tiles");
   if (buffer != NULL) {
      batch.buffer = buffer;

      /* queue 为空而 after_value 非 0：拒绝，块表与完成点都不变。 */
      hr = table->sparse->sparse_bind(&dev, NULL, 4, &batch, &done);
      CHECK(hr == E_INVALIDARG && done == 0 &&
               !d3d12_fake_backend_sparse_tile(buffer, 0, &memory,
                                               &memory_offset),
            "a NULL queue with a nonzero after value is rejected");
      hr = table->sparse->sparse_bind_repeat(&dev, NULL, 4, buffer, NULL,
                                     (void *)(uintptr_t)0x6000, 0, 65536,
                                     &done);
      CHECK(hr == E_INVALIDARG && done == 0,
            "the repeat binding rejects a NULL queue with a nonzero after "
            "value");

      hr = table->sparse->sparse_bind(&dev, fake_queue, 4, &batch, &done);
      CHECK(hr == S_OK && done == 5,
            "the fake backend answers the completion point of the binding");
      CHECK(d3d12_fake_backend_sparse_tile(buffer, 0, &memory, &memory_offset) &&
               memory == 0x5001u && memory_offset == 0,
            "the fake backend records the target of tile 0");

      /* 第 2 次绑定注入失败：块表不改。 */
      d3d12_fake_backend_fail_sparse_bind(2, E_FAIL);
      batch.opaque = &op1;
      hr = table->sparse->sparse_bind(&dev, fake_queue, 5, &batch, &done);
      CHECK(hr == E_FAIL &&
               !d3d12_fake_backend_sparse_tile(buffer, 1, &memory,
                                               &memory_offset),
            "a failed binding leaves the block table unchanged");
      d3d12_fake_backend_fail_sparse_bind(0, 0);

      hr = table->sparse->sparse_bind_repeat(&dev, fake_queue, 5, buffer, NULL,
                                     (void *)(uintptr_t)0x6000, 0, 65536,
                                     &done);
      CHECK(hr == S_OK && done == 6,
            "the fake backend answers the repeat binding's point");
   }

   hr = table->sparse->sparse_image_create(&dev, &params, &image, &(uint64_t){0});
   CHECK(hr == S_OK && image != NULL,
         "the fake backend creates a reserved image");
   if (image != NULL) {
      hr = table->sparse->sparse_image_layout(&dev, image, &layout);
      CHECK(hr == S_OK && layout.granularity_width == 128 &&
               layout.standard && layout.mip_tail_first_lod == 3,
            "the fake backend answers the configured sparse layout");
   }
   hr = table->sparse->sparse_format_props(&dev, PIPE_FORMAT_R8G8B8A8_UNORM, 1, 0,
                                   &format_props);
   CHECK(hr == S_OK && format_props.supported,
         "the fake backend answers the configured format properties");
   CHECK(table->sparse->sparse_features(&dev, &features) && features.sparse_binding,
         "the fake backend answers the configured sparse features");

   if (image != NULL)
      table->sparse->sparse_image_destroy(&dev, image);
   if (buffer != NULL)
      table->sparse->sparse_buffer_destroy(&dev, buffer);
   CHECK(d3d12_fake_backend_sparse_object_count() == 0,
         "the fake backend holds no sparse object after the two destroys");
}

/* rk3588gpu-win：同一台内部逻辑设备上的两条直接队列各持一块 poly
 * heap。堆在队列创建时分配（csf/panvk_vX_gpu_queue.c），描述符与堆本体的地址写
 * 进子队列上下文；两条队列的堆地址必须都非零且互不相同，各提交一批之后地址不变
 * （分配不随提交推迟）。这样两条 D3D12 直接队列并发画几何、细分或多边形模式时
 * 互不覆盖。 */
static void
case_queue_poly_heaps(struct panvk_device *ldev,
                      struct panvk_physical_device *phys)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   struct d3d12_device dev;
   void *queues[2] = {0};
   struct vk_queue *vk_queues[2] = {0};
   uint64_t addrs[2][2] = {{0}};
   uint64_t addrs_after[2][2] = {{0}};
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer cmdbuf = VK_NULL_HANDLE;
   const unsigned arch = pan_arch(phys->kmod.dev->props.gpu_id);
   int existing = 0;
   unsigned index = 0;
   VkResult result;
   HRESULT hr;
   uint64_t point = 0;

   printf("  -- two direct queues hold one poly heap each\n");

   list_for_each_entry(struct vk_queue, q, &ldev->vk.queues, link)
      existing++;

   memset(&dev, 0, sizeof(dev));
   dev.logical_device = ldev;

   hr = backend->queue_create(&dev, (void *)0x1234,
                              (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR,
                              &queues[0]);
   CHECK(hr == S_OK && queues[0] != NULL,
         "the first direct queue is created");
   hr = backend->queue_create(&dev, (void *)0x1234,
                              (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR,
                              &queues[1]);
   CHECK(hr == S_OK && queues[1] != NULL,
         "the second direct queue is created");

   list_for_each_entry(struct vk_queue, q, &ldev->vk.queues, link) {
      existing--;
      if (existing < 0 && index < 2) {
         /* 新建的队列按创建次序排在链表尾部，最后两个就是这一次建的。 */
         vk_queues[index++] = q;
      }
   }
   CHECK(index == 2,
         "both new queues hang on the device queue list");

   for (unsigned i = 0; i < 2; i++)
      queue_poly_heap_addrs(arch, vk_queues[i], &addrs[i][0], &addrs[i][1]);

   CHECK(addrs[0][1] != 0 && addrs[1][1] != 0,
         "both queues hold a poly heap buffer");
   CHECK(addrs[0][0] != 0 && addrs[1][0] != 0,
         "both queues hold a poly heap descriptor");
   CHECK(addrs[0][1] != addrs[1][1],
         "the two queues' heap buffers are different");
   CHECK(addrs[0][0] != addrs[1][0],
         "the two queues' heap descriptors are different");

   /* 各提交一批：堆在创建时已分配，提交之后地址不变。两条队列各有自己的完成
    * 时间线，各自的第一次提交都在点 1。 */
   {
      const VkCommandPoolCreateInfo pool_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
         .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
         .queueFamilyIndex = PANVK_QUEUE_FAMILY_GPU,
      };
      const VkCommandBufferBeginInfo begin_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      };
      const VkCommandBufferAllocateInfo alloc_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
         .commandBufferCount = 1,
      };
      const VkDevice device = panvk_device_to_handle(ldev);

      result = ldev->vk.dispatch_table.CreateCommandPool(
         device, &pool_info, NULL, &pool);
      CHECK(result == VK_SUCCESS, "the command pool for the two queues is "
            "created");
      if (result == VK_SUCCESS) {
         VkCommandBufferAllocateInfo alloc = alloc_info;

         alloc.commandPool = pool;
         result = ldev->vk.dispatch_table.AllocateCommandBuffers(
            device, &alloc, &cmdbuf);
         CHECK(result == VK_SUCCESS,
               "one command buffer is allocated for both queues");
      }
      if (result == VK_SUCCESS && cmdbuf != VK_NULL_HANDLE) {
         result = ldev->vk.dispatch_table.BeginCommandBuffer(cmdbuf,
                                                             &begin_info);
         if (result == VK_SUCCESS)
            result = ldev->vk.dispatch_table.EndCommandBuffer(cmdbuf);
         CHECK(result == VK_SUCCESS, "the empty command buffer is recorded");
      }
   }

   if (pool != VK_NULL_HANDLE && cmdbuf != VK_NULL_HANDLE) {
      hr = backend->queue_submit(&dev, queues[0], NULL, 0,
                                 (void *const *)&cmdbuf, 1, &point);
      CHECK(hr == S_OK && point == 1,
            "the first queue takes the command buffer at point 1");
      hr = backend->queue_submit(&dev, queues[1], NULL, 0,
                                 (void *const *)&cmdbuf, 1, &point);
      CHECK(hr == S_OK && point == 1,
            "the second queue takes the command buffer at its point 1");

      for (unsigned i = 0; i < 2; i++)
         queue_poly_heap_addrs(arch, vk_queues[i], &addrs_after[i][0],
                               &addrs_after[i][1]);

      CHECK(addrs_after[0][1] == addrs[0][1] &&
               addrs_after[1][1] == addrs[1][1],
         "the heap buffer addresses do not change after submissions");
   }

   backend->queue_destroy(&dev, queues[0], true);
   backend->queue_destroy(&dev, queues[1], true);
   if (pool != VK_NULL_HANDLE)
      ldev->vk.dispatch_table.DestroyCommandPool(
         panvk_device_to_handle(ldev), pool, NULL);
}

/* 可选顶点缓冲格式在真实 PanVK v10 设备上的能力与建管线核对：
 * 收集日志的静态缓冲，用于验证拒绝原因行，测试结束前恢复为空钩子。 */
static char opt_vb_log_buf[16384];
static size_t opt_vb_log_len;

static void
opt_vb_log_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (opt_vb_log_len + n + 1 <= sizeof(opt_vb_log_buf)) {
      memcpy(opt_vb_log_buf + opt_vb_log_len, line, n + 1);
      opt_vb_log_len += n;
   }
}

/* 验证 v10 物理与逻辑设备上 4444 格式不含 VERTEX_BUFFER 缓冲特性，B5G6R5_UNORM 与
 * B5G5R5A1_UNORM 含 VERTEX_BUFFER 缓冲特性，且 D3D12 的能力查询与图形管线建立一致。 */
static void
case_optional_vertex_formats(struct panvk_physical_device *phys,
                             struct panvk_device *ldev)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   static const VkFormat vk_4444_formats[] = {
      VK_FORMAT_R4G4B4A4_UNORM_PACK16,
      VK_FORMAT_B4G4R4A4_UNORM_PACK16,
      VK_FORMAT_A4R4G4B4_UNORM_PACK16,
      VK_FORMAT_A4B4G4R4_UNORM_PACK16,
   };
   static const struct {
      VkFormat vk;
      DXGI_FORMAT dxgi;
      const char *name;
   } opt_ok[] = {
      {VK_FORMAT_R5G6B5_UNORM_PACK16, DXGI_FORMAT_B5G6R5_UNORM,
       "B5G6R5_UNORM (85)"},
      {VK_FORMAT_A1R5G5B5_UNORM_PACK16, DXGI_FORMAT_B5G5R5A1_UNORM,
       "B5G5R5A1_UNORM (86)"},
   };
   static const unsigned char shader_hash[16] = {
      0xd4, 0xd9, 0x71, 0xd3, 0x37, 0x63, 0xaf, 0x7a,
      0x23, 0x54, 0xfa, 0x0e, 0x16, 0x14, 0xdc, 0x04,
   };
   static _Alignas(16) unsigned char rs_mem[4096];
   static _Alignas(8) unsigned char vs_mem[8192];
   static _Alignas(16) unsigned char blend_mem[1024];
   static _Alignas(16) unsigned char rast_mem[1024];
   static _Alignas(16) unsigned char ds_mem[1024];
   static _Alignas(16) unsigned char layout_mem[1024];
   static _Alignas(16) unsigned char pso_mem[16384];
   struct d3d12_device dev;
   D3D12DDI_HDEVICE hDev;
   UINT bits = 0;

   printf("  -- real v10 format features: optional vertex buffer formats\n");

   /* 1. PanVK 物理设备查询与内部入口：四个 4444 PACK16 格式支持采样与渲染目标，
    * 但缓冲特性均不含 VERTEX_BUFFER。 */
   for (unsigned i = 0; i < ARRAY_SIZE(vk_4444_formats); i++) {
      VkFormatProperties3 props3 = {
         .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3,
      };
      VkFormatProperties2 props = {
         .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2,
         .pNext = &props3,
      };
      struct panvk_d3d12_format_features ff;

      panvk_GetPhysicalDeviceFormatProperties2(
         panvk_physical_device_to_handle(phys), vk_4444_formats[i], &props);
      memset(&ff, 0, sizeof(ff));
      CHECK(panvk_d3d12_internal_format_features(ldev, vk_4444_formats[i],
                                                 &ff) == VK_SUCCESS,
            "internal format features query succeeds for 4444 format");
      CHECK((props3.optimalTilingFeatures &
             (VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT |
              VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT)) ==
               (VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT |
                VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT) &&
               ff.optimal_tiling == props3.optimalTilingFeatures,
            "v10 4444 format keeps sampled image and color attachment bits");
      CHECK((props.formatProperties.bufferFeatures &
             VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) == 0 &&
               (props3.bufferFeatures &
                VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT) == 0 &&
               (ff.buffer & VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT) == 0,
            "v10 4444 format buffer features omit VERTEX_BUFFER");
   }

   /* 2. 另外两个可选格式 B5G6R5_UNORM 与 B5G5R5A1_UNORM 含 VERTEX_BUFFER。 */
   for (unsigned i = 0; i < ARRAY_SIZE(opt_ok); i++) {
      VkFormatProperties3 props3 = {
         .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3,
      };
      VkFormatProperties2 props = {
         .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2,
         .pNext = &props3,
      };
      struct panvk_d3d12_format_features ff;

      panvk_GetPhysicalDeviceFormatProperties2(
         panvk_physical_device_to_handle(phys), opt_ok[i].vk, &props);
      memset(&ff, 0, sizeof(ff));
      CHECK(panvk_d3d12_internal_format_features(ldev, opt_ok[i].vk, &ff) ==
               VK_SUCCESS,
            opt_ok[i].name);
      CHECK((props.formatProperties.bufferFeatures &
             VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) != 0 &&
               (props3.bufferFeatures &
                VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT) != 0 &&
               (ff.buffer & VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT) != 0,
            "v10 optional 565/5551 format buffer features include VERTEX_BUFFER");
   }

   /* 3. D3D12 pfnCheckFormatSupport 与 pfnCreatePipelineState 在真后端上核对。 */
   memset(&dev, 0, sizeof(dev));
   dev.physical_device = phys;
   dev.logical_device = ldev;
   dev.backend = backend;
   dev.arch_funcs = d3d12_arch_get(D3D12_ARCH_V10);
   memset(&hDev, 0, sizeof(hDev));
   hDev.pDrvPrivate = &dev;

   opt_vb_log_len = 0;
   opt_vb_log_buf[0] = '\0';
   d3d12_log_reset_for_test();
   d3d12_log_set_sink(opt_vb_log_collect, NULL);

   bits = 0;
   d3d12_format_check_support(hDev, DXGI_FORMAT_B4G4R4A4_UNORM, &bits);
   CHECK((bits & (D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                  D3D12DDI_FORMAT_SUPPORT_RENDERTARGET |
                  D3D12DDI_FORMAT_SUPPORT_BLENDABLE)) ==
            (D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
             D3D12DDI_FORMAT_SUPPORT_RENDERTARGET |
             D3D12DDI_FORMAT_SUPPORT_BLENDABLE) &&
            (bits & D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER) == 0,
         "pfnCheckFormatSupport omits VERTEX_BUFFER for B4G4R4A4_UNORM (115)");

   for (unsigned i = 0; i < ARRAY_SIZE(opt_ok); i++) {
      bits = 0;
      d3d12_format_check_support(hDev, opt_ok[i].dxgi, &bits);
      CHECK((bits & D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER) != 0,
            "pfnCheckFormatSupport reports VERTEX_BUFFER for 85 and 86");
   }

   if (backend->binding_layouts_create(&dev) == S_OK) {
      D3D12DDI_ROOT_SIGNATURE_0100 rs_desc;
      D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 rs_args;
      D3D12DDI_HROOTSIGNATURE hRs = {rs_mem};
      D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_in[1];
      D3D12DDIARG_SIGNATURE_ENTRY_0012 vs_out[1];
      D3D12DDIARG_STAGE_IO_SIGNATURES vs_sig;
      D3D12DDIARG_CREATE_SHADER_0026 vs_args;
      D3D12DDI_HSHADER hVs = {vs_mem};
      D3D12DDI_BLEND_DESC_0010 blend_desc;
      D3D12DDI_RASTERIZER_DESC_0102 rast_desc;
      D3D12DDI_DEPTH_STENCIL_DESC_0095 ds_desc;
      D3D12DDI_HBLENDSTATE hBlend = {blend_mem};
      D3D12DDI_HRASTERIZERSTATE hRast = {rast_mem};
      D3D12DDI_HDEPTHSTENCILSTATE hDs = {ds_mem};
      D3D12DDIARG_INPUT_ELEMENT_DESC elem;
      D3D12DDIARG_CREATEELEMENTLAYOUT_0010 layout_args;
      D3D12DDI_HELEMENTLAYOUT hLayout = {layout_mem};
      D3D12DDIARG_CREATE_PIPELINE_STATE_0099 pso_args;
      D3D12DDI_HPIPELINESTATE hPso = {pso_mem};
      D3D12DDI_HRTPIPELINESTATE hRtPso = {NULL};
      HRESULT hr;

      memset(&rs_desc, 0, sizeof(rs_desc));
      memset(&rs_args, 0, sizeof(rs_args));
      rs_args.Version = D3D12_RSIG_VERSION_1_2;
      rs_args.pRootSignature_1_2 = &rs_desc;
      rs_args.NodeMask = 1;
      memset(rs_mem, 0, sizeof(rs_mem));
      CHECK(d3d12_root_signature_create(hDev, &rs_args, hRs) == S_OK,
            "empty root signature created on real v10 device");

      memset(vs_in, 0, sizeof(vs_in));
      vs_in[0].SystemValue = (D3D10_SB_NAME)0;
      vs_in[0].Register = 0;
      vs_in[0].Mask = 0xf;
      vs_in[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
      memset(vs_out, 0, sizeof(vs_out));
      vs_out[0].SystemValue = (D3D10_SB_NAME)1;
      vs_out[0].Register = 0;
      vs_out[0].Mask = 0xf;
      vs_out[0].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
      memset(&vs_sig, 0, sizeof(vs_sig));
      vs_sig.pInputSignature = vs_in;
      vs_sig.NumInputSignatureEntries = 1;
      vs_sig.pOutputSignature = vs_out;
      vs_sig.NumOutputSignatureEntries = 1;
      memset(&vs_args, 0, sizeof(vs_args));
      vs_args.hRootSignature = hRs;
      vs_args.pShaderCode =
         (const UINT *)d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION].code;
      vs_args.IOSignatures.Standard = &vs_sig;
      memcpy(vs_args.ShaderCodeHash.Hash, shader_hash, sizeof(shader_hash));
      memset(vs_mem, 0, sizeof(vs_mem));
      d3d12_shader_create_vertex(hDev, &vs_args, hVs);

      memset(&blend_desc, 0, sizeof(blend_desc));
      for (unsigned r = 0; r < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; r++) {
         blend_desc.RenderTarget[r].SrcBlend = 2;
         blend_desc.RenderTarget[r].DestBlend = 1;
         blend_desc.RenderTarget[r].BlendOp = 1;
         blend_desc.RenderTarget[r].SrcBlendAlpha = 2;
         blend_desc.RenderTarget[r].DestBlendAlpha = 1;
         blend_desc.RenderTarget[r].BlendOpAlpha = 1;
         blend_desc.RenderTarget[r].LogicOp = 4;
         blend_desc.RenderTarget[r].RenderTargetWriteMask = 0xf;
      }
      memset(blend_mem, 0, sizeof(blend_mem));
      d3d12_blend_state_create(hDev, &blend_desc, hBlend);

      memset(&rast_desc, 0, sizeof(rast_desc));
      rast_desc.FillMode = 3;
      rast_desc.CullMode = 1;
      rast_desc.DepthClipEnable = 1;
      memset(rast_mem, 0, sizeof(rast_mem));
      d3d12_rasterizer_state_create(hDev, &rast_desc, hRast);

      memset(&ds_desc, 0, sizeof(ds_desc));
      memset(ds_mem, 0, sizeof(ds_mem));
      d3d12_depth_stencil_state_create(hDev, &ds_desc, hDs);

      memset(&elem, 0, sizeof(elem));
      elem.InputSlot = 0;
      elem.AlignedByteOffset = 0;
      elem.Format = DXGI_FORMAT_B4G4R4A4_UNORM;
      elem.InputSlotClass = D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA;
      elem.InputRegister = 0;
      memset(&layout_args, 0, sizeof(layout_args));
      layout_args.pVertexElements = &elem;
      layout_args.NumElements = 1;
      memset(layout_mem, 0, sizeof(layout_mem));
      d3d12_element_layout_create(hDev, &layout_args, hLayout);

      memset(&pso_args, 0, sizeof(pso_args));
      pso_args.hVertexShader = hVs;
      pso_args.hRootSignature = hRs;
      pso_args.hBlendState = hBlend;
      pso_args.SampleMask = 0xffffffffu;
      pso_args.hRasterizerState = hRast;
      pso_args.hDepthStencilState = hDs;
      pso_args.hElementLayout = hLayout;
      pso_args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT;
      pso_args.SampleDesc.Count = 1;
      pso_args.NodeMask = 1;

      opt_vb_log_len = 0;
      opt_vb_log_buf[0] = '\0';
      d3d12_log_reset_for_test();
      memset(pso_mem, 0, sizeof(pso_mem));
      hr = d3d12_pipeline_create(hDev, &pso_args, hPso, hRtPso);
      CHECK(hr == E_NOTIMPL,
            "pfnCreatePipelineState rejects B4G4R4A4_UNORM (115) with E_NOTIMPL "
            "on real v10 device");
      CHECK(strstr(opt_vb_log_buf, "elements[0].Format=115") != NULL &&
               strstr(opt_vb_log_buf,
                      "D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER") != NULL,
            "rejection log records Format=115 and VERTEX_BUFFER reason");
      d3d12_element_layout_destroy(hDev, hLayout);

      for (unsigned i = 0; i < ARRAY_SIZE(opt_ok); i++) {
         elem.Format = opt_ok[i].dxgi;
         memset(layout_mem, 0, sizeof(layout_mem));
         d3d12_element_layout_create(hDev, &layout_args, hLayout);
         memset(pso_mem, 0, sizeof(pso_mem));
         hr = d3d12_pipeline_create(hDev, &pso_args, hPso, hRtPso);
         CHECK(hr == S_OK,
               "pfnCreatePipelineState builds optional 565/5551 format on real "
               "v10 device");
         if (hr == S_OK)
            d3d12_pipeline_destroy(hDev, hPso);
         d3d12_element_layout_destroy(hDev, hLayout);
      }

      d3d12_depth_stencil_state_destroy(hDev, hDs);
      d3d12_rasterizer_state_destroy(hDev, hRast);
      d3d12_blend_state_destroy(hDev, hBlend);
      d3d12_shader_destroy(hDev, hVs);
      d3d12_root_signature_destroy(hDev, hRs);
      backend->binding_layouts_destroy(&dev);
   } else {
      CHECK(false, "binding_layouts_create succeeded for optional vertex check");
   }

   d3d12_log_set_sink(NULL, NULL);
}

/* 视频子表的实例：延后段的四项与 W 专用队列的两项都装上（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/queue/）。执行器在缺项时拒收整批，工作线程的 CPU
 * 信号、CPU 等待、暂存块与 W 专用队列的提交与等待也各自要一项；这一核对把漏装变成
 * 编出来就能复现的失败，不必等开发板上的一条队列运行到那一项。表是静态常量，不需要
 * 设备。 */
static void
case_video_backend_items(void)
{
   printf("  -- backend table: video subtable\n");

   CHECK(d3d12_panvk_video_backend.group_cpu_signal != NULL,
         "the video subtable has group_cpu_signal");
   CHECK(d3d12_panvk_video_backend.group_cpu_wait != NULL,
         "the video subtable has group_cpu_wait");
   CHECK(d3d12_panvk_video_backend.scratch_create != NULL,
         "the video subtable has scratch_create");
   CHECK(d3d12_panvk_video_backend.scratch_destroy != NULL,
         "the video subtable has scratch_destroy");
   CHECK(d3d12_panvk_video_backend.worker_queue_submit != NULL,
         "the video subtable has worker_queue_submit");
   CHECK(d3d12_panvk_video_backend.worker_queue_wait != NULL,
         "the video subtable has worker_queue_wait");
}

/* 后端表按域的五个子表（d3d12_device_backend.h 主表里五个子表指针前的说明）：
 * PanVK 真表 d3d12_device_backend_panvk 与单测假表 d3d12_fake_backend_table() 的
 * cmd、shader、rt、sparse、present 五个指针都非空，每个子表抽一项也非空（真表取各
 * 子表结构的第一项，假表取 cmd_draw、shader_compile、rt_build_sizes、sparse_bind、
 * queue_present_handles）。前端只对表项判空、不判子表指针，哪一份表漏挂一个子表，
 * 这里先报一条失败，而不是在后面的用例里解引用空指针。两份表都是静态常量，不需要
 * 设备，main 里放在经表走用例的各块之前。 */
static void
case_backend_subtables(void)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *real = &d3d12_device_backend_panvk;
   const struct d3d12_device_backend *fake = d3d12_fake_backend_table();

   printf("  -- backend table: five domain subtables\n");

   CHECK(real->cmd != NULL, "the PanVK table has the cmd subtable");
   CHECK(real->shader != NULL, "the PanVK table has the shader subtable");
   CHECK(real->rt != NULL, "the PanVK table has the rt subtable");
   CHECK(real->sparse != NULL, "the PanVK table has the sparse subtable");
   CHECK(real->present != NULL, "the PanVK table has the present subtable");
   CHECK(real->cmd != NULL && real->cmd->cmd_bind_heap_sets != NULL,
         "the PanVK cmd subtable has cmd_bind_heap_sets");
   CHECK(real->shader != NULL && real->shader->shader_compile != NULL,
         "the PanVK shader subtable has shader_compile");
   CHECK(real->rt != NULL && real->rt->cmd_trace_rays_indirect_state != NULL,
         "the PanVK rt subtable has cmd_trace_rays_indirect_state");
   CHECK(real->sparse != NULL && real->sparse->sparse_buffer_create != NULL,
         "the PanVK sparse subtable has sparse_buffer_create");
   CHECK(real->present != NULL && real->present->cmd_present_order != NULL,
         "the PanVK present subtable has cmd_present_order");

   CHECK(fake != NULL, "the fake backend table is there");
   if (fake == NULL)
      return;
   CHECK(fake->cmd != NULL, "the fake table has the cmd subtable");
   CHECK(fake->shader != NULL, "the fake table has the shader subtable");
   CHECK(fake->rt != NULL, "the fake table has the rt subtable");
   CHECK(fake->sparse != NULL, "the fake table has the sparse subtable");
   CHECK(fake->present != NULL, "the fake table has the present subtable");
   CHECK(fake->cmd != NULL && fake->cmd->cmd_draw != NULL,
         "the fake cmd subtable has cmd_draw");
   CHECK(fake->shader != NULL && fake->shader->shader_compile != NULL,
         "the fake shader subtable has shader_compile");
   CHECK(fake->rt != NULL && fake->rt->rt_build_sizes != NULL,
         "the fake rt subtable has rt_build_sizes");
   CHECK(fake->sparse != NULL && fake->sparse->sparse_bind != NULL,
         "the fake sparse subtable has sparse_bind");
   CHECK(fake->present != NULL && fake->present->queue_present_handles != NULL,
         "the fake present subtable has queue_present_handles");
}

/* 图像格式查询的采样数掩码：只取这一项，其余字段不参与核对。 */
static VkResult
query_sample_counts(VkPhysicalDevice phys, VkFormat format,
                    VkImageUsageFlags usage, VkImageCreateFlags flags,
                    VkSampleCountFlags *out_counts)
{
   const VkPhysicalDeviceImageFormatInfo2 info = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
      .format = format,
      .type = VK_IMAGE_TYPE_2D,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
      .flags = flags,
   };
   VkImageFormatProperties2 props = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
   };

   VkResult result =
      panvk_GetPhysicalDeviceImageFormatProperties2(phys, &info, &props);
   *out_counts = props.imageFormatProperties.sampleCounts;
   return result;
}

/* 多重采样存储图像：物理设备的报告、格式查询与建图建视图三组。
 *
 * "格式不能做存储图像"的例子用 VK_FORMAT_A2B10G10R10_SINT_PACK32：它能作渲染
 * 目标、不能作存储图像。带 EXTENDED_USAGE 位时查询不按用途拒掉格式，因此能核到
 * 采样数掩码本身。压缩格式在本机的假设备上一律不支持（texture_features 全 0），
 * 用不了。 */
static void
case_multisampled_storage_image(struct panvk_physical_device *phys,
                                struct panvk_device *ldev)
{
   const VkPhysicalDevice handle = vk_physical_device_to_handle(&phys->vk);
   const VkImageUsageFlags storage_and_sampled =
      VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
   VkSampleCountFlags counts = 0;
   VkResult result;

   printf("  -- multisampled storage images\n");

   /* 物理设备的报告：特性为真，存储图像的采样数与彩色图像同一组。 */
   CHECK(phys->vk.supported_features.shaderStorageImageMultisample,
         "PanVK (v10) reports shaderStorageImageMultisample");
   CHECK(phys->vk.properties.storageImageSampleCounts ==
            phys->vk.properties.sampledImageColorSampleCounts,
         "storageImageSampleCounts equals sampledImageColorSampleCounts");
   CHECK(phys->vk.properties.storageImageSampleCounts & VK_SAMPLE_COUNT_4_BIT,
         "storageImageSampleCounts contains 4 samples");

   /* 格式查询：能做存储图像的两种格式带 4 倍采样。 */
   for (unsigned i = 0; i < 2; i++) {
      const VkFormat format =
         i == 0 ? VK_FORMAT_R32_UINT : VK_FORMAT_R8G8B8A8_UNORM;
      char what[128];

      result = query_sample_counts(handle, format, storage_and_sampled, 0,
                                   &counts);
      snprintf(what, sizeof(what),
               "format %d with storage and sampled reports 4 samples", (int)format);
      CHECK(result == VK_SUCCESS && (counts & VK_SAMPLE_COUNT_4_BIT), what);
   }

   /* 格式查询：不能做存储图像的格式带存储用途时只报单采样。 */
   result = query_sample_counts(handle, VK_FORMAT_A2B10G10R10_SINT_PACK32,
                                storage_and_sampled,
                                VK_IMAGE_CREATE_EXTENDED_USAGE_BIT, &counts);
   CHECK(result == VK_SUCCESS && counts == VK_SAMPLE_COUNT_1_BIT,
         "a format without storage image support reports only 1 sample with "
         "the storage usage");

   /* 建一张 4 倍 8x8 的 R32_UINT 存储图像，再建它的存储视图。 */
   VkDeviceMemory mem = VK_NULL_HANDLE;
   uint64_t mem_address = 0;

   result = panvk_d3d12_internal_memory_import(
      ldev, 0x30, (void *)(uintptr_t)0x40, 1u << 20, 64u << 10,
      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false, &mem, &mem_address, NULL);
   CHECK(result == VK_SUCCESS && mem != VK_NULL_HANDLE && mem_address != 0,
         "1 MiB heap memory imported for the multisampled storage image");
   if (result != VK_SUCCESS || mem == VK_NULL_HANDLE)
      return;

   const VkImageCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R32_UINT,
      .extent = {8, 8, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_4_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = storage_and_sampled | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
   };
   struct panvk_d3d12_image_info info;
   VkImage image = VK_NULL_HANDLE;
   uint64_t image_address = 0;

   result = panvk_d3d12_internal_image_query(
      ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, &info);
   CHECK(result == VK_SUCCESS && info.size > 0,
         "4x 8x8 R32_UINT storage image queried");

   result = panvk_d3d12_internal_image_create(
      ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, mem, 0, &image,
      &image_address);
   CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE &&
            image_address == mem_address,
         "4x 8x8 R32_UINT storage image created and bound");

   if (result == VK_SUCCESS && image != VK_NULL_HANDLE) {
      VkImageView view = VK_NULL_HANDLE;
      struct panvk_d3d12_image_view_descs descs;
      bool storage_built = false;

      memset(&descs, 0, sizeof(descs));
      result = panvk_d3d12_internal_image_view_create(
         ldev,
         &(const struct panvk_d3d12_image_view_params){
            .image = image,
            .format = VK_FORMAT_R32_UINT,
            .type = VK_IMAGE_VIEW_TYPE_2D,
            .aspects = VK_IMAGE_ASPECT_COLOR_BIT,
            .level_count = 1,
            .layer_count = 1,
            .components =
               {
                  .r = VK_COMPONENT_SWIZZLE_IDENTITY,
                  .g = VK_COMPONENT_SWIZZLE_IDENTITY,
                  .b = VK_COMPONENT_SWIZZLE_IDENTITY,
                  .a = VK_COMPONENT_SWIZZLE_IDENTITY,
               },
            .usage = VK_IMAGE_USAGE_STORAGE_BIT,
         },
         &view, &descs);
      CHECK(result == VK_SUCCESS && view != VK_NULL_HANDLE,
            "storage view of the 4x image created");
      for (unsigned i = 0; i < PANVK_D3D12_IMAGE_VIEW_DESC_BYTES; i++)
         storage_built = storage_built || descs.storage[i] != 0;
      CHECK(storage_built,
            "the multisampled image has a non-zero storage descriptor");
      panvk_d3d12_internal_image_view_destroy(ldev, view);
      panvk_d3d12_internal_image_destroy(ldev, image);
   }

   panvk_d3d12_internal_memory_free(ldev, mem);
}

/* 物理设备不报告某个设备扩展、却报告它的特性为真时的降级：把该扩展的报告暂时改为
 * 不报告，另建一台内部逻辑设备。期望：设备照建；扩展名单里没有这个扩展；随它的
 * 特性结构交的几项（dropped，名单序号）不启用；其余各项与第一台（first）相同。
 * 特性结构是否挂在链上在建成的设备上看不到，按"结构里的特性没有启用"核对：入口
 * 在扩展不报告时把这几项清零，挂与不挂得到的启用位相同。只改测试里物理设备的报告
 * 值，不改 PanVK；这些入口在本驱动的架构上走不到（v10 起这些扩展都报告）。 */
static void
case_extension_not_reported(struct panvk_physical_device *phys,
                            const bool first[WISHLIST_COUNT],
                            const char *ext_name, size_t ext_offset,
                            const uint32_t *dropped, uint32_t dropped_count)
{
   bool *reported =
      (bool *)((char *)&phys->vk.supported_extensions + ext_offset);
   const bool reported_before = *reported;
   bool is_dropped[WISHLIST_COUNT] = {false};
   struct panvk_device *ldev = NULL;
   char what[256];

   printf("  -- %s not reported, its features reported\n", ext_name);
   for (uint32_t d = 0; d < dropped_count; d++) {
      is_dropped[dropped[d]] = true;
      snprintf(what, sizeof(what),
               "precondition: the physical device reports %s and %s",
               ext_name, wishlist_names[dropped[d]]);
      CHECK(reported_before &&
               *wishlist_field(&phys->vk.supported_features, dropped[d]),
            what);
   }

   *reported = false;
   VkResult result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   *reported = reported_before;

   snprintf(what, sizeof(what),
            "internal logical device built when the physical device does not "
            "report %s",
            ext_name);
   CHECK(result == VK_SUCCESS && ldev != NULL, what);
   if (ldev == NULL)
      return;

   snprintf(what, sizeof(what), "%s is not in the enabled extension list",
            ext_name);
   CHECK(!*(const bool *)((const char *)&ldev->vk.enabled_extensions +
                          ext_offset),
         what);
   for (uint32_t i = 0; i < WISHLIST_COUNT; i++) {
      const bool value = *wishlist_field(&ldev->vk.enabled_features, i);

      if (is_dropped[i]) {
         snprintf(what, sizeof(what), "%s is not enabled without %s",
                  wishlist_names[i], ext_name);
         CHECK(!value, what);
      } else {
         CHECK(value == first[i], wishlist_names[i]);
      }
   }
   panvk_d3d12_internal_logical_device_destroy(ldev);
}

/* 物理设备不报告 VK_KHR_shader_maximal_reconvergence、却报告它的特性时的降级：
 * 另建一台内部逻辑设备。VK_KHR_shader_quad_control 依赖它（vk.xml 的 depends），
 * 因此两个扩展都不在扩展清单；shaderMaximalReconvergence 与 shaderQuadControl 都
 * 收成假，判定停在 6.6，条件名 shaderMaximalReconvergence；其余各项与第一台相同。
 * 只改测试里物理设备的报告值，不改 PanVK（v10 起两个扩展都报告）。 */
static void
case_quad_control_without_maximal_reconvergence(
   struct panvk_physical_device *phys, const bool first[WISHLIST_COUNT])
{
   bool *const reported =
      &phys->vk.supported_extensions.KHR_shader_maximal_reconvergence;
   const bool reported_before = *reported;
   struct panvk_device *ldev = NULL;
   struct d3d12_sm_inputs in;
   const char *unmet = NULL;
   VkResult result;

   printf("  -- VK_KHR_shader_maximal_reconvergence not reported, "
          "VK_KHR_shader_quad_control reported\n");

   CHECK(reported_before &&
            phys->vk.supported_extensions.KHR_shader_quad_control,
         "precondition: the physical device reports both extensions");
   CHECK(phys->vk.supported_features.shaderMaximalReconvergence &&
            phys->vk.supported_features.shaderQuadControl,
         "precondition: the physical device reports both features");

   *reported = false;
   result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   *reported = reported_before;

   CHECK(result == VK_SUCCESS && ldev != NULL,
         "internal logical device built when VK_KHR_shader_maximal_reconvergence "
         "is not reported");
   if (ldev == NULL)
      return;

   CHECK(!ldev->vk.enabled_extensions.KHR_shader_maximal_reconvergence &&
            !ldev->vk.enabled_extensions.KHR_shader_quad_control,
         "neither the maximal reconvergence nor the quad control extension is "
         "enabled");
   CHECK(!ldev->vk.enabled_features.shaderMaximalReconvergence &&
            !ldev->vk.enabled_features.shaderQuadControl,
         "shaderMaximalReconvergence and shaderQuadControl are not enabled");
   for (uint32_t i = 0; i < WISHLIST_COUNT; i++) {
      if (i == 90u || i == 91u) {
         CHECK(!*wishlist_field(&ldev->vk.enabled_features, i),
               wishlist_names[i]);
      } else {
         CHECK(*wishlist_field(&ldev->vk.enabled_features, i) == first[i],
               wishlist_names[i]);
      }
   }

   /* 判定：两项四元组控制相关的特性为假，停在 6.6（linear 仍在，故不是 6.5）。
    * 能力经后端表取一次，与建设备时那一份相同。 */
   {
      extern const struct d3d12_device_backend d3d12_device_backend_panvk;
      struct d3d12_device dev;
      struct d3d12_shader_caps caps;

      memset(&dev, 0, sizeof(dev));
      dev.logical_device = ldev;
      memset(&caps, 0, sizeof(caps));
      CHECK(d3d12_device_backend_panvk.shader_caps(&dev, &caps),
            "shader capabilities are read from the degraded device");
      CHECK(caps.compute_derivative_group_linear &&
               !caps.shader_maximal_reconvergence &&
               !caps.shader_quad_control,
            "the degraded device keeps the linear derivative and drops the two "
            "quad control features");
      d3d12_shader_caps_sm_inputs(&caps, &in);
      CHECK(d3d12_sm_rules_highest(&in, &unmet) ==
               D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082 &&
               unmet != NULL &&
               strcmp(unmet, "shaderMaximalReconvergence") == 0,
            "the degraded device answers shader model 6.6, capped by "
            "shaderMaximalReconvergence");
   }

   panvk_d3d12_internal_logical_device_destroy(ldev);
}

/* 物理设备不报告 VK_EXT_shader_long_vector 时的降级：把扩展与 longVector 的报告
 * 暂时改为不报告（即不支持长向量的物理设备），另建一台内部逻辑设备。期望：设备
 * 照建；扩展不在扩展清单，longVector 不启用（建设备的入口写一行原因），其余各项与
 * 第一台相同；着色器能力的 long_vector 为假、分量上限为 4；判定停在 6.8，条件名
 * longVector。只改测试里物理设备的报告值，不改 PanVK（PanVK 在各架构都报告）。 */
static void
case_long_vector_not_reported(struct panvk_physical_device *phys,
                              const bool first[WISHLIST_COUNT])
{
   bool *const ext_reported =
      &phys->vk.supported_extensions.EXT_shader_long_vector;
   bool *const feature_reported = &phys->vk.supported_features.longVector;
   const bool ext_before = *ext_reported;
   const bool feature_before = *feature_reported;
   struct panvk_device *ldev = NULL;
   VkResult result;

   printf("  -- VK_EXT_shader_long_vector not reported\n");

   CHECK(ext_before && feature_before,
         "precondition: the physical device reports VK_EXT_shader_long_vector "
         "and longVector");

   *ext_reported = false;
   *feature_reported = false;
   result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   *ext_reported = ext_before;
   *feature_reported = feature_before;

   CHECK(result == VK_SUCCESS && ldev != NULL,
         "internal logical device built when VK_EXT_shader_long_vector is not "
         "reported");
   if (ldev == NULL)
      return;

   CHECK(!ldev->vk.enabled_extensions.EXT_shader_long_vector &&
            !ldev->vk.enabled_features.longVector,
         "neither VK_EXT_shader_long_vector nor longVector is enabled");
   /* 名单的第 95 项（序号 94）是 longVector。 */
   for (uint32_t i = 0; i < WISHLIST_COUNT; i++) {
      if (i == 94u) {
         CHECK(!*wishlist_field(&ldev->vk.enabled_features, i),
               wishlist_names[i]);
      } else {
         CHECK(*wishlist_field(&ldev->vk.enabled_features, i) == first[i],
               wishlist_names[i]);
      }
   }

   {
      extern const struct d3d12_device_backend d3d12_device_backend_panvk;
      struct d3d12_device dev;
      struct d3d12_shader_caps caps;
      struct d3d12_sm_inputs in;
      const char *unmet = NULL;

      memset(&dev, 0, sizeof(dev));
      dev.logical_device = ldev;
      memset(&caps, 0, sizeof(caps));
      CHECK(d3d12_device_backend_panvk.shader_caps(&dev, &caps),
            "shader capabilities are read from the device without long "
            "vectors");
      CHECK(!caps.long_vector && caps.max_vector_components == 4,
            "the device without long vectors reports long_vector false and 4 "
            "vector components");
      d3d12_shader_caps_sm_inputs(&caps, &in);
      CHECK(d3d12_sm_rules_highest(&in, &unmet) ==
               D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108 &&
               unmet != NULL && strcmp(unmet, "longVector") == 0,
            "the device without long vectors answers shader model 6.8, capped "
            "by longVector");
   }

   panvk_d3d12_internal_logical_device_destroy(ldev);
}

int
main(void)
{
   struct panvk_instance *instance = NULL;
   struct panvk_physical_device *phys = NULL;
   VkResult result;

   d3d12_fake_kmod_init(&fk);

   printf("D12-PVK-DEV: internal instance and physical device\n");

   /* 1. 内部实例 */
   result = panvk_d3d12_internal_instance_create(&instance);
   CHECK(result == VK_SUCCESS && instance != NULL,
         "internal instance created without the loader");
   CHECK(instance != NULL && instance->vk.physical_devices.enumerate != NULL,
         "instance carries PanVK's adapter enumeration hook (never called here)");
   if (instance == NULL)
      goto out;

   /* 2. 预设 kmod 设备 */
   {
      struct pan_kmod_dev *preset = d3d12_fake_kmod_build_dev(&fk, &fk.escape_xport);

      CHECK(preset != NULL, "preset kmod device built on the fake transport");
      if (preset == NULL)
         goto out;
      CHECK(fk.escapes == D3D12_FAKE_KMOD_DEV_QUERY_ESCAPES,
            "preset device queried the kernel exactly once per DEV_QUERY type");

      result = panvk_d3d12_internal_physical_device_create(instance, preset,
                                                           &phys);
      /* 假应答全 0 → gpu_id 0 → 查不到型号。这一档的判据是"采用了预设设备"，
       * 不是建成：见文件头注。 */
      CHECK(result == VK_ERROR_INCOMPATIBLE_DRIVER && phys == NULL,
            "physical device init stopped at the GPU model lookup");
      CHECK(fk.frees == 1 && fk.freed_dev == preset,
            "preset device was taken over and destroyed by the physical device");
      CHECK(fk.escapes == D3D12_FAKE_KMOD_DEV_QUERY_ESCAPES,
            "physical device init queried the kernel through no other path");
   }

   /* 3. 不预设：与改动前相同，按 LUID 建 */
   {
      struct panvk_physical_device *dev =
         vk_zalloc(&instance->vk.alloc, sizeof(*dev), 8,
                   VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);

      CHECK(dev != NULL, "physical device object allocated for the by-LUID path");
      if (dev != NULL) {
         dev->wddm_adapter_luid = D3D12_FAKE_KMOD_ADAPTER_LUID;
         result = panvk_physical_device_init(dev, instance, NULL);
         if (result == VK_SUCCESS) {
            /* 本机有本驱动的适配器（不是 PC 的常态）：收尾后仍然算通过，说清原委 */
            printf("  skip by-LUID path built a real device on this machine\n");
            panvk_physical_device_finish(dev);
         } else {
            CHECK(result == VK_ERROR_INCOMPATIBLE_DRIVER &&
                     dev->kmod.dev == NULL,
                  "by-LUID path keeps the pre-change behaviour (no adapter on a PC)");
            CHECK(fk.frees == 1,
                  "by-LUID path did not touch the preset device");
         }
         CHECK(!dev->kmod.preset,
               "by-LUID path leaves the preset mark clear (Vulkan path unchanged)");
         vk_free(&instance->vk.alloc, dev);
      }
   }

   /* 4. out_adopted：采用之后才失败 / 参数为空 */
   {
      struct pan_kmod_dev *preset = d3d12_fake_kmod_build_dev(&fk, &fk.escape_xport);
      bool adopted = false;

      CHECK(preset != NULL, "preset kmod device built for the ownership case");
      if (preset != NULL) {
         int frees_before = fk.frees;

         result = panvk_d3d12_internal_physical_device_create_owned(
            instance, preset, &phys, &adopted);
         CHECK(result == VK_ERROR_INCOMPATIBLE_DRIVER && phys == NULL,
               "owned entry stops where the physical device stops");
         CHECK(adopted,
               "owned entry reports the kmod device as taken over");
         CHECK(fk.frees == frees_before + 1 && fk.freed_dev == preset,
               "physical device destroyed the kmod device it took over");
      }

      /* 参数为空：在建结构之前返回，预设设备没有被访问。 */
      {
         struct pan_kmod_dev *unused = d3d12_fake_kmod_build_dev(&fk, &fk.escape_xport);
         int frees_before = fk.frees;

         adopted = true;
         CHECK(unused != NULL, "preset kmod device built for the invalid case");
         if (unused != NULL) {
            result = panvk_d3d12_internal_physical_device_create_owned(
               instance, unused, NULL, &adopted);
            CHECK(result == VK_ERROR_INITIALIZATION_FAILED && !adopted,
                  "owned entry reports the kmod device as still the caller's");
            CHECK(fk.frees == frees_before,
                  "invalid arguments did not touch the preset kmod device");
            pan_kmod_dev_destroy(unused);
         }
      }
   }

   /* 启用特性的交集（纯函数）：不需要设备，放在预设设备那一组之前。 */
   case_enabled_features_intersect();

   /* 视频子表的实例：延后段的四项都装上。不需要设备。 */
   case_video_backend_items();

   /* 后端表的五个子表：真表与假表都挂上。不需要设备，放在经表走用例的各块之前。 */
   case_backend_subtables();

   /* 5. 预设的物理设备建成之后，逻辑设备沿用同一个 kmod 设备：不再按 LUID 另开
    * （判据是 kmod.dev 仍是预设那一个指针，且没有多出 DEV_QUERY 的 Escape），
    * 拆逻辑设备时不销毁它，设备最后由物理设备销毁一次。 */
   {
      struct pan_kmod_dev *preset;
      struct panvk_device *ldev = NULL;
      int escapes_before;
      /* 第一台逻辑设备的启用特性（第 2 项起）：拆掉第一台之后再建第二台时逐项
       * 比对。第 1 项 nullDescriptor 在第二台上按假报告不启用，不参与比对。 */
      bool first_features[WISHLIST_COUNT];
      bool first_features_filled = false;

      memset(first_features, 0, sizeof(first_features));
      fk.props = true;
      attach_queue_part();
      preset = d3d12_fake_kmod_build_dev(&fk, &fk.full_xport);

      CHECK(preset != NULL, "preset kmod device with real DEV_QUERY replies");
      if (preset != NULL) {
         fk.watched_dev = preset;
         fk.watched_frees = 0;
         result = panvk_d3d12_internal_physical_device_create(instance, preset,
                                                             &phys);
         CHECK(result == VK_SUCCESS && phys != NULL,
               "internal physical device built from the preset device");
         CHECK(phys != NULL && phys->kmod.preset,
               "physical device records that its kmod device is preset");
         CHECK(phys != NULL && phys->skip_disk_cache,
               "internal physical device does not open the disk cache");
         CHECK(phys != NULL && phys->vk.disk_cache == NULL,
               "internal physical device has no disk cache object");

         escapes_before = fk.escapes;
         result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
         CHECK(result == VK_SUCCESS && ldev != NULL,
               "internal logical device built on the preset kmod device");
         CHECK(ldev != NULL && ldev->kmod.dev == preset,
               "logical device took the preset kmod device instead of opening "
               "one by LUID");
         CHECK(ldev != NULL && !ldev->kmod.dev_owned,
               "logical device does not own the preset kmod device");
         CHECK(fk.escapes == escapes_before,
               "no DEV_QUERY through a second kernel device");

         /* 按 0 个队列建：第一次即建成，各队列族里一个 VkQueue 也没有（不再
          * 有改按一个计算队列重建的路径）。 */
         if (ldev != NULL) {
            uint32_t queues = 0;

            for (uint32_t f = 0; f < PANVK_QUEUE_FAMILY_COUNT; f++)
               queues += ldev->queue_families[f].queue_count;
            CHECK(queues == 0,
                  "internal logical device holds no VkQueue in any family");
         }

         /* 启用特性：设备的 enabled_features 与物理设备的报告按交集一致，
          * 名单之外的特性没有启用。 */
         case_enabled_features_on_device(phys, ldev);

         /* 绑定层级表值与 PanVK 报告的对照：同一个假 kmod 设备的物理设备上。 */
         if (phys != NULL)
            case_bind_tier_table(phys);

         /* 着色器能力：同一个内部逻辑设备上取一次，与启用表、物理设备的属性核对。 */
         if (ldev != NULL)
            case_shader_caps(phys, ldev);

         /* 后端表装出的着色器能力一项：经前端设备对象调一次。 */
         if (ldev != NULL)
            case_backend_shader_caps(ldev);

         /* 导入与打开入口交给 kmod 的驻留归属：在同一个内部逻辑设备上。 */
         if (ldev != NULL)
            case_import_residency(ldev);

         /* 后端表装出的变换反馈三项与流输出统计查询：在同一个内部逻辑设备上。 */
         if (ldev != NULL)
            case_backend_stream_output(ldev);

         /* 稀疏一节：保留缓冲与保留纹理、布局、格式属性、特性与块绑定。在队列
          * 用例之前：它自己建一条队列给绑定作同步点，用完即拆；队列用例最后一支
          * 会把内部设备标成丢失。 */
         if (ldev != NULL)
            case_sparse(ldev);

         /* 跨队列 GPU 等待：自己建两条队列，用完即拆；同样放在队列用例之前。 */
         if (ldev != NULL)
            case_queue_gpu_wait_queue(ldev);

         /* 两条直接队列各一块 poly heap：在队列用例之前。队列与同步的用例最后
          * 一支会把内部设备标成丢失（提交失败的注入），之后的提交不再成功。 */
         if (ldev != NULL)
            case_queue_poly_heaps(ldev, phys);

         /* 队列与同步的用例：在内部逻辑设备上建拆一个组、一个监视栅栏的
          * GPU 信号与 CPU 等待。放在拆逻辑设备之前。 */
         if (ldev != NULL)
            failures += d3d12_queue_panvk_cases(ldev);

         /* 呈现要的两个句柄：在同一条内部逻辑设备上建一条队列后查询，放在拆逻辑
          * 设备之前。 */
         if (ldev != NULL)
            failures += d3d12_present_panvk_cases(ldev);

         /* 命令池与命令缓冲的用例：在队列用例之后，同一个内部逻辑设备。 */
         if (ldev != NULL)
            failures += d3d12_cmd_panvk_cases(ldev);

         if (ldev != NULL)
            failures += d3d12_bind_panvk_cases(ldev);

         if (ldev != NULL)
            failures += d3d12_texture_panvk_cases(ldev);

         /* 多重采样存储图像：物理设备的报告、格式查询的采样数掩码，以及建一张
          * 4 倍图像与它的存储视图。在纹理用例之后，同一个内部逻辑设备。 */
         if (phys != NULL && ldev != NULL)
            case_multisampled_storage_image(phys, ldev);

         /* 渲染通道的用例：在纹理用例之后，同一个内部逻辑设备。 */
         if (ldev != NULL)
            failures += d3d12_draw_panvk_cases(ldev);

         /* 可选顶点缓冲格式在真实 v10 设备上的能力回答与建管线一致性：建管线会从
          * 逻辑设备内存池分配着色器块，放在重置假 kmod 分配表的队列用例之后。 */
         if (phys != NULL && ldev != NULL)
            case_optional_vertex_formats(phys, ldev);

         /* 拆第一台之前记下它的启用特性，供降级的几台比对。 */
         if (ldev != NULL) {
            for (uint32_t i = 0; i < WISHLIST_COUNT; i++) {
               first_features[i] =
                  *wishlist_field(&ldev->vk.enabled_features, i);
            }
            first_features_filled = true;
            panvk_d3d12_internal_logical_device_destroy(ldev);
         }

         /* GPU 地址的两本账：另建一台，用完即拆（D12-MEM-GVA）。 */
         if (phys != NULL)
            case_gva(phys);

         /* 物理设备报告特性为真、却不报告它所属的扩展时，逐个扩展各另建一台：
          * 扩展不进名单，随它的特性结构交的几项不启用（建设备的入口为每项写一行
          * 原因），其余各项与第一台相同。序号是名单（wishlist_field）的次序：
          * 0 nullDescriptor，79 extendedDynamicState2PatchControlPoints，
          * 85 maintenance5，86 extendedDynamicState，87 extendedDynamicState2。 */
         if (first_features_filled && phys != NULL) {
            static const uint32_t robustness2_items[] = {0};
            static const uint32_t maintenance5_items[] = {85};
            static const uint32_t eds_items[] = {86};
            static const uint32_t eds2_items[] = {79, 87};

            case_extension_not_reported(
               phys, first_features, "VK_KHR_robustness2",
               offsetof(struct vk_device_extension_table, KHR_robustness2),
               robustness2_items, ARRAY_SIZE(robustness2_items));
            case_extension_not_reported(
               phys, first_features, "VK_KHR_maintenance5",
               offsetof(struct vk_device_extension_table, KHR_maintenance5),
               maintenance5_items, ARRAY_SIZE(maintenance5_items));
            case_extension_not_reported(
               phys, first_features, "VK_EXT_extended_dynamic_state",
               offsetof(struct vk_device_extension_table,
                        EXT_extended_dynamic_state),
               eds_items, ARRAY_SIZE(eds_items));
            case_extension_not_reported(
               phys, first_features, "VK_EXT_extended_dynamic_state2",
               offsetof(struct vk_device_extension_table,
                        EXT_extended_dynamic_state2),
               eds2_items, ARRAY_SIZE(eds2_items));

            /* 四元组控制的扩展依赖最大重汇合：不报告后者时两个扩展都不启用，
             * 两项特性收成假，判定停在 6.6。 */
            case_quad_control_without_maximal_reconvergence(
               phys, first_features);

            /* 不报告长向量的扩展：longVector 不启用，判定停在 6.8。 */
            case_long_vector_not_reported(phys, first_features);
         }

         CHECK(fk.watched_frees == 0,
               "logical device teardown destroyed zero kmod devices");

         panvk_d3d12_internal_physical_device_destroy(phys);
         phys = NULL;
         CHECK(fk.watched_frees == 1,
               "physical device destroyed the shared kmod device exactly once");
      }
      fk.props = false;
   }

out:
   /* 假后端的稀疏一节：不需要设备，放在最后（它把假后端的记录清成缺省）。 */
   case_sparse_fake_backend();

   panvk_d3d12_internal_instance_destroy(instance);
   printf("RESULT %s\n", failures == 0 ? "PASS" : "FAIL");
   return failures == 0 ? 0 : 1;
}
