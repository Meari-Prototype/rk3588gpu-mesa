/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * WSI 硬件呈现选路的主机单测。
 *
 * 判定是纯函数（wsi_win32_decide_present_route，声明在
 * wsi_common_win32_rules.h，经 wsi_common.h 包含），主机上不需要 D3D11 设备就能
 * 传入各种输入。这里逐个覆盖：
 *   - 强制软件路径（MESA_VK_WSI_DEBUG=sw）；
 *   - 会话 0、会话号查不到（-1）、会话 1；
 *   - 物理设备没报 LUID、驱动没挂导入回调；
 *   - 建 DXGI 工厂、建 DComp 设备、建 D3D11 设备失败（多种返回码）；
 *   - 适配器给的是 WARP；
 *   - 建合成交换链失败：会话 0 的 0x887A0022 与会话 1 的 0x80070057
 *；
 *   - 建 DComp 目标失败、建共享纹理失败、取 NT 句柄失败、Vulkan 导入失败；
 *   - 全部成功。
 *
 * 预判（wsi_win32_precheck_present_route）与建立计划（wsi_win32_present_plan_for）
 * 另有一组：预判不过时不建 D3D11 设备；DXGI 工厂与 DComp 设备只在驱动走
 * dozen 的 D3D12 路径时建。开发板原文两条按原样输入：会话 1 导入回调为空
 *、会话 0
 *。
 *
 * 返回码用 SDK 里的真常量：HRESULT 取 Win32 文档里的值，VkResult 取 vulkan_core.h
 * 的枚举（导入失败走的就是它）。
 *
 * 另加两组，输入取上 cts-wsi 的三项失败
 *：
 *   - 硬件建链失败之后的去向（wsi_win32_hw_chain_fail_next）：主机内存不足对
 *     格式表每一行、合成链与窗口链都原样交回；simulate_oom.image_format 的
 *     10 位格式在注入分配失败时返回 VK_ERROR_INITIALIZATION_FAILED；
 *   - STORAGE 用途要不要配中间图像（wsi_win32_dxgi_storage_blit）：按一致性测试
 *     image_usage 的枚举法把 WSI 报的用途全部子集传入一遍，D3D11 路线一律不配，
 *     dozen 的 DXGI 路线带 STORAGE 才配；D3D11 路线带 STORAGE 时以空的
 *     blit.image 录拷贝命令，create.image_usage 与 private_data.image_usage 崩溃。
 */
// 文档：VK-WSI-HWP

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* VK_USE_PLATFORM_WIN32_KHR 由 meson 的 c_args 传进来（与驱动同一口径） */
#include <vulkan/vulkan_core.h>

#include "vulkan/wsi/wsi_common.h"
#include "vulkan/wsi/wsi_common_win32_color.h"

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

/* 开发板与 SDK 里用到的返回码 */
#define HR_S_OK                     ((int32_t)0x00000000)
#define HR_E_FAIL                   ((int32_t)0x80004005)
#define HR_E_INVALIDARG             ((int32_t)0x80070057)
#define HR_E_OUTOFMEMORY            ((int32_t)0x8007000E)
#define HR_E_NOINTERFACE            ((int32_t)0x80004002)
#define HR_DXGI_ERROR_NOT_FOUND     ((int32_t)0x887A0002)
#define HR_DXGI_ERROR_NOT_CURRENTLY_AVAILABLE ((int32_t)0x887A0022)
#define HR_DXGI_ERROR_DEVICE_REMOVED ((int32_t)0x887A0005)

struct route_case {
   const char *name;
   bool forced_software;
   int32_t session_id;
   bool luid_valid;
   bool can_import;
   struct wsi_win32_present_steps steps;
   enum wsi_win32_present_path path;
   enum wsi_win32_present_reason reason;
   int32_t step_result;
};

static void
check_case(const struct route_case *c)
{
   const struct wsi_win32_present_route route = wsi_win32_decide_present_route(
      c->forced_software, c->session_id, c->luid_valid, c->can_import, &c->steps);

   CHECK(route.path == c->path, "%s: path %d, expected %d", c->name,
         (int)route.path, (int)c->path);
   CHECK(route.reason == c->reason, "%s: reason %d, expected %d", c->name,
         (int)route.reason, (int)c->reason);
   CHECK(route.step_result == c->step_result,
         "%s: step result 0x%08x, expected 0x%08x", c->name,
         (uint32_t)route.step_result, (uint32_t)c->step_result);
}

/* 全部走通的输入：会话 1、LUID 有、导入回调有、各步 S_OK、设备不是 WARP */
static struct wsi_win32_present_steps
steps_ok(void)
{
   const struct wsi_win32_present_steps steps = { 0 };

   return steps;
}

/* 每一步都失败、设备还是 WARP：预判不过时这些都不该被报出来 */
static struct wsi_win32_present_steps
steps_all_failed(void)
{
   struct wsi_win32_present_steps steps;

   steps.dxgi_factory = HR_E_FAIL;
   steps.dcomp = HR_E_FAIL;
   steps.d3d11_device = HR_E_FAIL;
   steps.composition_swapchain = HR_DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
   steps.dcomp_target = HR_E_FAIL;
   steps.shared_texture = HR_E_OUTOFMEMORY;
   steps.shared_handle = HR_E_INVALIDARG;
   steps.vulkan_import = (int32_t)VK_ERROR_INVALID_EXTERNAL_HANDLE;
   steps.device_is_warp = true;

   return steps;
}

struct precheck_case {
   const char *name;
   bool forced_software;
   int32_t session_id;
   bool luid_valid;
   bool can_import;
   enum wsi_win32_present_reason reason;
   int32_t step_result;
};

/* 预判本身、它与完整判定一致、以及据它定的建立计划（两种驱动各一遍） */
static void
check_precheck(const struct precheck_case *c)
{
   const struct wsi_win32_present_route pre = wsi_win32_precheck_present_route(
      c->forced_software, c->session_id, c->luid_valid, c->can_import);

   /* 预判只会回软件路径：过了也要等各步建完才能定 d3d11 */
   CHECK(pre.path == WSI_WIN32_PRESENT_SOFTWARE, "%s: precheck path %d",
         c->name, (int)pre.path);
   CHECK(pre.reason == c->reason, "%s: precheck reason %d, expected %d",
         c->name, (int)pre.reason, (int)c->reason);
   CHECK(pre.step_result == c->step_result,
         "%s: precheck step result 0x%08x, expected 0x%08x", c->name,
         (uint32_t)pre.step_result, (uint32_t)c->step_result);

   /* 预判不过时，完整判定给同一个原因，后面各步再怎么失败也不报 */
   if (c->reason != WSI_WIN32_REASON_NONE) {
      const struct wsi_win32_present_steps failed = steps_all_failed();
      const struct wsi_win32_present_route route = wsi_win32_decide_present_route(
         c->forced_software, c->session_id, c->luid_valid, c->can_import,
         &failed);

      CHECK(route.reason == pre.reason && route.step_result == pre.step_result,
            "%s: decide reason %d / 0x%08x differs from precheck", c->name,
            (int)route.reason, (uint32_t)route.step_result);
   }

   /* 建立计划：本项目 Vulkan 驱动（不走 D3D12） */
   const struct wsi_win32_present_plan plan = wsi_win32_present_plan_for(
      c->forced_software, pre.reason, false);
   const bool build = pre.reason == WSI_WIN32_REASON_NONE;

   CHECK(plan.d3d11_device == build, "%s: plan d3d11_device %d, expected %d",
         c->name, (int)plan.d3d11_device, (int)build);
   CHECK(plan.dxgi_factory == build && plan.dcomp == build,
         "%s: plan factory %d dcomp %d, expected %d", c->name,
         (int)plan.dxgi_factory, (int)plan.dcomp, (int)build);

   /* 建立计划：dozen（走 D3D12）。D3D11 设备同上；工厂与 DComp 设备照上游
    * 在非强制软件路径时建 */
   const struct wsi_win32_present_plan plan12 = wsi_win32_present_plan_for(
      c->forced_software, pre.reason, true);

   CHECK(plan12.d3d11_device == build, "%s: d3d12 plan d3d11_device %d",
         c->name, (int)plan12.d3d11_device);
   CHECK(plan12.dxgi_factory == !c->forced_software &&
         plan12.dcomp == !c->forced_software,
         "%s: d3d12 plan factory %d dcomp %d", c->name,
         (int)plan12.dxgi_factory, (int)plan12.dcomp);
}

/* 硬件建链失败之后的去向。格式与色彩空间按格式表找行，sw_ok 取
 * wsi_win32_color_sw_ok，与 wsi_win32_surface_create_swapchain 同一口径 */
struct hw_fail_case {
   const char *name;
   VkResult result;
   bool window_chain;
   VkFormat format;
   VkColorSpaceKHR colorspace;
   enum wsi_win32_hw_fail_next next;
};

static void
check_hw_fail(const struct hw_fail_case *c)
{
   const int32_t row = wsi_win32_color_find(c->format, c->colorspace);

   CHECK(row >= 0, "%s: format %d / colorspace %d is not in the table", c->name,
         (int)c->format, (int)c->colorspace);

   const enum wsi_win32_hw_fail_next next = wsi_win32_hw_chain_fail_next(
      c->result, c->window_chain, wsi_win32_color_sw_ok(row));

   CHECK(next == c->next, "%s: next %d, expected %d", c->name, (int)next,
         (int)c->next);
}

static void
check_hw_fail_cases(void)
{
   /* 开发板原样：simulate_oom.image_format 的第三个格式（10 位 SDR，格式表第 2
    * 行），注入的分配失败落在硬件建链里。返回 INITIALIZATION_FAILED，一致性
    * 测试只认内存不足，判 Fail */
   check_hw_fail(&(struct hw_fail_case) {
      .name = "simulate_oom image_format 10-bit, host allocation failed",
      .result = VK_ERROR_OUT_OF_HOST_MEMORY,
      .format = VK_FORMAT_A2B10G10R10_UNORM_PACK32,
      .colorspace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
      .next = WSI_WIN32_HW_FAIL_RETURN_RESULT,
   });

   /* 8 位格式主机内存不足也不退回：软件路线同样经这组回调分配 */
   check_hw_fail(&(struct hw_fail_case) {
      .name = "8-bit, host allocation failed",
      .result = VK_ERROR_OUT_OF_HOST_MEMORY,
      .format = VK_FORMAT_B8G8R8A8_UNORM,
      .colorspace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
      .next = WSI_WIN32_HW_FAIL_RETURN_RESULT,
   });

   /* 全屏独占的窗口链：主机内存不足同样原样交回 */
   check_hw_fail(&(struct hw_fail_case) {
      .name = "window chain, host allocation failed",
      .result = VK_ERROR_OUT_OF_HOST_MEMORY,
      .window_chain = true,
      .format = VK_FORMAT_B8G8R8A8_SRGB,
      .colorspace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
      .next = WSI_WIN32_HW_FAIL_RETURN_RESULT,
   });

   /* 其余失败与当前实现一致：建共享纹理失败（wsi_win32_create_d3d11_image_mem 返回
    * OUT_OF_DEVICE_MEMORY）、取 NT 句柄失败、合成交换链失败 */
   check_hw_fail(&(struct hw_fail_case) {
      .name = "8-bit, shared texture failed",
      .result = VK_ERROR_OUT_OF_DEVICE_MEMORY,
      .format = VK_FORMAT_B8G8R8A8_UNORM,
      .colorspace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
      .next = WSI_WIN32_HW_FAIL_SOFTWARE,
   });
   check_hw_fail(&(struct hw_fail_case) {
      .name = "8-bit sRGB, NT handle failed",
      .result = VK_ERROR_INVALID_EXTERNAL_HANDLE,
      .format = VK_FORMAT_B8G8R8A8_SRGB,
      .colorspace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
      .next = WSI_WIN32_HW_FAIL_SOFTWARE,
   });
   check_hw_fail(&(struct hw_fail_case) {
      .name = "10-bit, shared texture failed",
      .result = VK_ERROR_OUT_OF_DEVICE_MEMORY,
      .format = VK_FORMAT_A2B10G10R10_UNORM_PACK32,
      .colorspace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
      .next = WSI_WIN32_HW_FAIL_INIT_FAILED,
   });
   check_hw_fail(&(struct hw_fail_case) {
      .name = "HDR10, composition swapchain failed",
      .result = VK_ERROR_INITIALIZATION_FAILED,
      .format = VK_FORMAT_A2B10G10R10_UNORM_PACK32,
      .colorspace = VK_COLOR_SPACE_HDR10_ST2084_EXT,
      .next = WSI_WIN32_HW_FAIL_INIT_FAILED,
   });
   check_hw_fail(&(struct hw_fail_case) {
      .name = "scRGB, bind rejected",
      .result = VK_ERROR_UNKNOWN,
      .format = VK_FORMAT_R16G16B16A16_SFLOAT,
      .colorspace = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT,
      .next = WSI_WIN32_HW_FAIL_INIT_FAILED,
   });
   check_hw_fail(&(struct hw_fail_case) {
      .name = "window chain 8-bit, composition swapchain failed",
      .result = VK_ERROR_INITIALIZATION_FAILED,
      .window_chain = true,
      .format = VK_FORMAT_B8G8R8A8_UNORM,
      .colorspace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
      .next = WSI_WIN32_HW_FAIL_INIT_FAILED,
   });

   /* 格式表每一行、两种链：注入的主机分配失败交到应用手里的只能是
    * VK_ERROR_OUT_OF_HOST_MEMORY（原样交回），且不退回软件路线 */
   uint32_t rows = 0;
   const struct wsi_win32_color_entry *entries = wsi_win32_color_table(&rows);

   for (uint32_t row = 0; row < rows; row++) {
      for (int window = 0; window < 2; window++) {
         const enum wsi_win32_hw_fail_next next = wsi_win32_hw_chain_fail_next(
            VK_ERROR_OUT_OF_HOST_MEMORY, window != 0,
            wsi_win32_color_sw_ok((int32_t)row));

         CHECK(next == WSI_WIN32_HW_FAIL_RETURN_RESULT,
               "host OOM, row %u (format %d), window %d: next %d", row,
               (int)entries[row].vk_format, window, (int)next);
      }
   }
}

/* STORAGE 用途要不要配中间图像：按一致性测试 image_usage 的枚举法
 * （vktWsiSwapchainTests.cpp 的 TEST_DIMENSION_IMAGE_USAGE：flags 从 1 数到
 * supportedUsageFlags 与 maxPossibleMask 的交集，只取交集的子集） */
static void
check_storage_blit(void)
{
   /* WSI 报的 supportedUsageFlags：wsi_caps_get_image_usage 的六位，PanVK 支持
    * VK_EXT_attachment_feedback_loop_layout 时再加一位 */
   const VkImageUsageFlags supported =
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
      VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT |
      VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
   /* 一致性测试的 maxPossibleMask */
   const VkImageUsageFlags cts_mask =
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
      VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
      VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT |
      VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
   const VkImageUsageFlags valid = supported & cts_mask;
   uint32_t subsets = 0, storage_subsets = 0;

   for (uint32_t flags = 1; flags <= valid; flags++) {
      if ((flags & ~valid) != 0)
         continue;

      const bool storage = (flags & VK_IMAGE_USAGE_STORAGE_BIT) != 0;

      subsets++;
      if (storage)
         storage_subsets++;

      CHECK(!wsi_win32_dxgi_storage_blit(true, flags),
            "d3d11 route, usage 0x%x: asks for a blit image", flags);
      CHECK(wsi_win32_dxgi_storage_blit(false, flags) == storage,
            "dxgi route, usage 0x%x: blit %d, expected %d", flags,
            (int)wsi_win32_dxgi_storage_blit(false, flags), (int)storage);
   }

   /* 交集六位：63 个子集，其中 32 个带 STORAGE */
   CHECK(subsets == 63, "usage subsets %u, expected 63", subsets);
   CHECK(storage_subsets == 32, "storage subsets %u, expected 32",
         storage_subsets);

   /* 第一个带 STORAGE 的组合（flags 8，只有 STORAGE）：D3D11 路线不配 */
   CHECK(!wsi_win32_dxgi_storage_blit(true, VK_IMAGE_USAGE_STORAGE_BIT),
         "d3d11 route, STORAGE only: asks for a blit image");
}

int
main(void)
{
   /* MESA_VK_WSI_DEBUG=sw：不管别的是什么，一律软件路径 */
   check_case(&(struct route_case) {
      .name = "forced software",
      .forced_software = true,
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = steps_ok(),
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_FORCED_SOFTWARE,
      .step_result = 0,
   });

   /* 会话 0：开发板 CreateSwapChainForComposition 返回 0x887A0022，必须退回 */
   check_case(&(struct route_case) {
      .name = "session 0",
      .session_id = 0,
      .luid_valid = true,
      .can_import = true,
      .steps = steps_ok(),
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_SESSION0,
      .step_result = 0,
   });

   /* 会话号查不到：ProcessIdToSessionId 失败记 -1，同样按不能呈现处理 */
   check_case(&(struct route_case) {
      .name = "session unknown",
      .session_id = -1,
      .luid_valid = true,
      .can_import = true,
      .steps = steps_ok(),
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_SESSION0,
      .step_result = -1,
   });

   check_case(&(struct route_case) {
      .name = "no device luid",
      .session_id = 1,
      .luid_valid = false,
      .can_import = true,
      .steps = steps_ok(),
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_NO_DEVICE_LUID,
      .step_result = 0,
   });

   check_case(&(struct route_case) {
      .name = "no vulkan import callback",
      .session_id = 1,
      .luid_valid = true,
      .can_import = false,
      .steps = steps_ok(),
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_NO_VULKAN_IMPORT,
      .step_result = 0,
   });

   /* 建 DXGI 工厂失败、按 LUID 找不到适配器（0x887A0002） */
   check_case(&(struct route_case) {
      .name = "dxgi factory failed",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .dxgi_factory = HR_E_FAIL },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_DXGI_FACTORY,
      .step_result = HR_E_FAIL,
   });

   check_case(&(struct route_case) {
      .name = "no adapter for luid",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .dxgi_factory = HR_DXGI_ERROR_NOT_FOUND },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_DXGI_FACTORY,
      .step_result = HR_DXGI_ERROR_NOT_FOUND,
   });

   check_case(&(struct route_case) {
      .name = "dcomp failed",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .dcomp = HR_E_NOINTERFACE },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_DCOMP,
      .step_result = HR_E_NOINTERFACE,
   });

   /* 建设备失败：用户态驱动不在允许列表、适配器对不上等 */
   check_case(&(struct route_case) {
      .name = "d3d11 device failed",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .d3d11_device = HR_DXGI_ERROR_DEVICE_REMOVED },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_D3D11_DEVICE,
      .step_result = HR_DXGI_ERROR_DEVICE_REMOVED,
   });

   check_case(&(struct route_case) {
      .name = "d3d11 device out of memory",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .d3d11_device = HR_E_OUTOFMEMORY },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_D3D11_DEVICE,
      .step_result = HR_E_OUTOFMEMORY,
   });

   /* 适配器给的是 WARP：允许列表没放行时就是这样，必须退回 */
   check_case(&(struct route_case) {
      .name = "warp device",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .device_is_warp = true },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_WARP,
      .step_result = 0,
   });

   /* 建合成交换链失败：会话 0 的 0x887A0022 与会话 1 的 0x80070057（开发板） */
   check_case(&(struct route_case) {
      .name = "composition swapchain not currently available",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .composition_swapchain = HR_DXGI_ERROR_NOT_CURRENTLY_AVAILABLE },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_COMPOSITION_SWAPCHAIN,
      .step_result = HR_DXGI_ERROR_NOT_CURRENTLY_AVAILABLE,
   });

   check_case(&(struct route_case) {
      .name = "composition swapchain invalid arg",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .composition_swapchain = HR_E_INVALIDARG },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_COMPOSITION_SWAPCHAIN,
      .step_result = HR_E_INVALIDARG,
   });

   check_case(&(struct route_case) {
      .name = "dcomp target failed",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .dcomp_target = HR_E_FAIL },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_DCOMP_TARGET,
      .step_result = HR_E_FAIL,
   });

   check_case(&(struct route_case) {
      .name = "shared texture failed",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .shared_texture = HR_E_OUTOFMEMORY },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_SHARED_TEXTURE,
      .step_result = HR_E_OUTOFMEMORY,
   });

   check_case(&(struct route_case) {
      .name = "shared handle failed",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .shared_handle = HR_E_INVALIDARG },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_SHARED_HANDLE,
      .step_result = HR_E_INVALIDARG,
   });

   /* Vulkan 侧导入失败：返回的是 VkResult（导出到 int32_t 就是负值） */
   check_case(&(struct route_case) {
      .name = "vulkan import failed",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .vulkan_import = (int32_t)VK_ERROR_INVALID_EXTERNAL_HANDLE },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_VULKAN_IMPORT,
      .step_result = (int32_t)VK_ERROR_INVALID_EXTERNAL_HANDLE,
   });

   check_case(&(struct route_case) {
      .name = "vulkan import out of device memory",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .vulkan_import = (int32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_VULKAN_IMPORT,
      .step_result = (int32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY,
   });

   /* 全部成功：会话 1、设备不是 WARP、每一步都过 → 硬件呈现 */
   check_case(&(struct route_case) {
      .name = "all steps ok",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = steps_ok(),
      .path = WSI_WIN32_PRESENT_D3D11,
      .reason = WSI_WIN32_REASON_NONE,
      .step_result = 0,
   });

   /* 前面的顺序：会话 0 与强制软件都排在建设备之前，就算后面也失败也只报前面那条 */
   check_case(&(struct route_case) {
      .name = "session 0 wins over later failures",
      .session_id = 0,
      .luid_valid = true,
      .can_import = true,
      .steps = { .d3d11_device = HR_E_FAIL,
                 .composition_swapchain = HR_DXGI_ERROR_NOT_CURRENTLY_AVAILABLE },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_SESSION0,
      .step_result = 0,
   });

   check_case(&(struct route_case) {
      .name = "warp wins over swapchain failure",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .steps = { .device_is_warp = true,
                 .composition_swapchain = HR_DXGI_ERROR_NOT_CURRENTLY_AVAILABLE },
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_WARP,
      .step_result = 0,
   });

   /* 每种原因都有一句原因文字，日志里不会出现 unknown */
   for (unsigned i = 0; i < WSI_WIN32_REASON_COUNT; i++) {
      const int32_t session = (i == WSI_WIN32_REASON_SESSION0) ? 0 : 1;
      const bool forced = (i == WSI_WIN32_REASON_FORCED_SOFTWARE);
      const bool luid = (i != WSI_WIN32_REASON_NO_DEVICE_LUID);
      const bool can_import = (i != WSI_WIN32_REASON_NO_VULKAN_IMPORT);
      struct wsi_win32_present_steps steps = steps_ok();

      /* 只让这条原因触发：其余步骤都填成功 */
      switch (i) {
      case WSI_WIN32_REASON_DXGI_FACTORY:
         steps.dxgi_factory = HR_E_FAIL;
         break;
      case WSI_WIN32_REASON_DCOMP:
         steps.dcomp = HR_E_FAIL;
         break;
      case WSI_WIN32_REASON_D3D11_DEVICE:
         steps.d3d11_device = HR_E_FAIL;
         break;
      case WSI_WIN32_REASON_WARP:
         steps.device_is_warp = true;
         break;
      case WSI_WIN32_REASON_COMPOSITION_SWAPCHAIN:
         steps.composition_swapchain = HR_E_FAIL;
         break;
      case WSI_WIN32_REASON_DCOMP_TARGET:
         steps.dcomp_target = HR_E_FAIL;
         break;
      case WSI_WIN32_REASON_SHARED_TEXTURE:
         steps.shared_texture = HR_E_FAIL;
         break;
      case WSI_WIN32_REASON_SHARED_HANDLE:
         steps.shared_handle = HR_E_FAIL;
         break;
      case WSI_WIN32_REASON_VULKAN_IMPORT:
         steps.vulkan_import = (int32_t)VK_ERROR_INVALID_EXTERNAL_HANDLE;
         break;
      default:
         break;
      }

      const struct wsi_win32_present_route route = wsi_win32_decide_present_route(
         forced, session, luid, can_import, &steps);

      CHECK(route.reason == (enum wsi_win32_present_reason)i,
            "reason %u: got reason %d", i, (int)route.reason);
   }

   /* ---- 预判与建立计划 ---- */

   /* 开发板原文：会话 1 运行 vkswap，导入回调在判定时为空（判定运行在驱动挂回调
    * 之前）。预判就不过，不该建 D3D11 设备 */
   check_precheck(&(struct precheck_case) {
      .name = "board: session 1, import callback missing",
      .session_id = 1,
      .luid_valid = true,
      .can_import = false,
      .reason = WSI_WIN32_REASON_NO_VULKAN_IMPORT,
      .step_result = 0,
   });

   /* 开发板原文：vkinterop 在会话 0 */
   check_precheck(&(struct precheck_case) {
      .name = "board: session 0",
      .session_id = 0,
      .luid_valid = true,
      .can_import = true,
      .reason = WSI_WIN32_REASON_SESSION0,
      .step_result = 0,
   });

   /* 开发板原文：会话 1 设 MESA_VK_WSI_DEBUG=sw
    *  */
   check_precheck(&(struct precheck_case) {
      .name = "board: forced software in session 1",
      .forced_software = true,
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .reason = WSI_WIN32_REASON_FORCED_SOFTWARE,
      .step_result = 0,
   });

   check_precheck(&(struct precheck_case) {
      .name = "precheck: session unknown",
      .session_id = -1,
      .luid_valid = true,
      .can_import = true,
      .reason = WSI_WIN32_REASON_SESSION0,
      .step_result = -1,
   });

   check_precheck(&(struct precheck_case) {
      .name = "precheck: no device luid",
      .session_id = 1,
      .luid_valid = false,
      .can_import = true,
      .reason = WSI_WIN32_REASON_NO_DEVICE_LUID,
      .step_result = 0,
   });

   /* 四样都不过：按顺序只报强制软件路径 */
   check_precheck(&(struct precheck_case) {
      .name = "precheck: everything missing",
      .forced_software = true,
      .session_id = 0,
      .luid_valid = false,
      .can_import = false,
      .reason = WSI_WIN32_REASON_FORCED_SOFTWARE,
      .step_result = 0,
   });

   /* 开发板应有的输入：会话 1、LUID 有、导入回调已挂 → 预判过，三样都建 */
   check_precheck(&(struct precheck_case) {
      .name = "precheck: session 1 with import callback",
      .session_id = 1,
      .luid_valid = true,
      .can_import = true,
      .reason = WSI_WIN32_REASON_NONE,
      .step_result = 0,
   });

   /* 建立计划按枚举逐值传入一遍，含越界的 WSI_WIN32_REASON_COUNT：只有 NONE 建
    * D3D11 设备 */
   for (unsigned i = 0; i <= WSI_WIN32_REASON_COUNT; i++) {
      const enum wsi_win32_present_reason reason = (enum wsi_win32_present_reason)i;
      const struct wsi_win32_present_plan plan =
         wsi_win32_present_plan_for(false, reason, false);
      const struct wsi_win32_present_plan forced =
         wsi_win32_present_plan_for(true, reason, true);

      CHECK(plan.d3d11_device == (reason == WSI_WIN32_REASON_NONE),
            "plan reason %u: d3d11_device %d", i, (int)plan.d3d11_device);
      CHECK(!forced.dxgi_factory && !forced.dcomp && !forced.d3d11_device,
            "plan reason %u: forced software still builds something", i);
   }

   check_hw_fail_cases();
   check_storage_blit();

   if (failures) {
      printf("wsi_win32_route: %d check(s) failed\n", failures);
      return 1;
   }

   printf("wsi_win32_route: all checks passed\n");
   return 0;
}
