/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-WSI-HWP

/* rk3588gpu-win：从 wsi_common_win32.cpp 拆出来的硬件呈现部分：选路原因与选路
 * 日志、呈现失败与等拷贝的日志、帧记录与帧序、会话号与 LUID、建 D3D11 设备与
 * 即时上下文、找适配器、设备级建立（wsi_win32_init_present、
 * wsi_win32_ensure_present）、合成交换链、交换链图像的共享纹理、等拷贝完成、
 * T450 分布，以及每帧的 D3D11 呈现（wsi_win32_queue_present_d3d11）。
 *
 * 由 wsi_common_win32.cpp 的建链、图像建立与释放、链的销毁、取图像与呈现调用；
 * 全屏独占（wsi_win32_fse.cpp）与表面（wsi_win32_surface.cpp）调这里的会话号、
 * LUID 与即时上下文的建立。跨文件的声明在 wsi_common_win32_private.h。 */

#include "wsi_common_win32_private.h"

/* 等拷贝完成的判定按 WaitForSingleObject 的返回值取表（wsi_common_win32_rules.h 的
 * WSI_WIN32_COPY_WAIT_WAIT_*，那个头不引 Windows 头），数值与 SDK 绑定：SDK 改
 * 了数值时在编译期失败，而不是把错的值交进判定表。 */
static_assert(WAIT_OBJECT_0 == WSI_WIN32_COPY_WAIT_WAIT_OBJECT_0,
              "the wait table writes 0 for WAIT_OBJECT_0");
static_assert(WAIT_TIMEOUT == WSI_WIN32_COPY_WAIT_WAIT_TIMEOUT,
              "the wait table writes 0x102 for WAIT_TIMEOUT");
static_assert(WAIT_FAILED == WSI_WIN32_COPY_WAIT_WAIT_FAILED,
              "the wait table writes 0xffffffff for WAIT_FAILED");

/* ---- rk3588gpu-win：硬件呈现的建立 ---------------- */

const char *
wsi_win32_present_reason_name(enum wsi_win32_present_reason reason)
{
   switch (reason) {
   case WSI_WIN32_REASON_NONE:
      return "none";
   case WSI_WIN32_REASON_FORCED_SOFTWARE:
      return "MESA_VK_WSI_DEBUG=sw forces the software path";
   case WSI_WIN32_REASON_SESSION0:
      return "session 0 cannot present";
   case WSI_WIN32_REASON_NO_DEVICE_LUID:
      return "the physical device does not report a device LUID";
   case WSI_WIN32_REASON_NO_VULKAN_IMPORT:
      return "the Vulkan driver does not import D3D11 shared textures";
   case WSI_WIN32_REASON_DXGI_FACTORY:
      return "DXGI factory creation or adapter lookup by LUID failed";
   case WSI_WIN32_REASON_DCOMP:
      return "DirectComposition device creation failed";
   case WSI_WIN32_REASON_D3D11_DEVICE:
      return "D3D11 device creation failed";
   case WSI_WIN32_REASON_WARP:
      return "the adapter gave a WARP device";
   case WSI_WIN32_REASON_COMPOSITION_SWAPCHAIN:
      return "CreateSwapChainForComposition failed";
   case WSI_WIN32_REASON_DCOMP_TARGET:
      return "DirectComposition target or visual setup failed";
   case WSI_WIN32_REASON_SHARED_TEXTURE:
      return "D3D11 shared texture creation failed";
   case WSI_WIN32_REASON_SHARED_HANDLE:
      return "shared texture NT handle creation failed";
   case WSI_WIN32_REASON_VULKAN_IMPORT:
      return "importing the NT handle into Vulkan failed";
   default:
      return "unknown";
   }
}

/* 选路结果与退回原因：每种原因第一次写全（路径、原因、那一步的返回码、会话号），
 * 之后只计数；计数到 10 与 100 的倍数时再写一行带次数，避免重复行占满日志。字符串用英文，
 * 经 ssh 传回的中文会乱码。
 *
 * Win32 WSI 各文件的日志计数器都用原子加：多个交换链可以在不同线程上同时建链、呈现与取
 * 图像。普通的 ++ 在并发时会丢计数："第 1 次写全文"的那一行可能写两遍，之后
 * 带次数的那几行可能漏写。 */
void
wsi_win32_log_route(const char *object, int32_t session_id,
                    const struct wsi_win32_present_route *route)
{
   static uint32_t counts[WSI_WIN32_REASON_COUNT];

   if (route->reason >= WSI_WIN32_REASON_COUNT)
      return;

   const uint32_t n = p_atomic_inc_return(&counts[route->reason]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: %s: present path %s, reason: %s, step result 0x%08x, "
           "session %d (this reason %u times)\n",
           object,
           route->path == WSI_WIN32_PRESENT_D3D11 ? "d3d11" : "software",
           wsi_win32_present_reason_name(route->reason),
           (uint32_t)route->step_result, session_id, (unsigned)n);
}

/* 等一次拷贝超过这个时间时写一行"仍在等待"，纳秒。取系统 TdrDelay 的缺省值
 * 2 s：GPU 真挂死时系统在这个时间前后开始超时恢复，设备随即被移除，等待按设备
 * 丢失返回；过了 2 s 设备仍未移除，说明拷贝只是在排队（例如排在长时间的计算
 * 派发之后），继续等待，这一行用于排查呈现卡顿。等待本身不设上限。 */
#define WSI_WIN32_COPY_WAIT_SLOW_NS (2000ull * 1000 * 1000)

static const char *
wsi_win32_present_fail_name(enum wsi_win32_present_fail fail)
{
   switch (fail) {
   case WSI_WIN32_PRESENT_FAIL_EVENT_QUERY:
      return "the D3D11 fence event or event query for a swapchain image is "
             "unavailable, the copy is waited for with the other one or not at "
             "all";
   case WSI_WIN32_PRESENT_FAIL_BACK_BUFFER:
      return "GetBuffer on the composition swapchain failed";
   case WSI_WIN32_PRESENT_FAIL_PRESENT:
      return "Present1 failed";
   default:
      return "unknown";
   }
}

void
wsi_win32_log_present_fail(enum wsi_win32_present_fail fail, HRESULT hr)
{
   static uint32_t counts[WSI_WIN32_PRESENT_FAIL_COUNT];

   if (fail >= WSI_WIN32_PRESENT_FAIL_COUNT)
      return;

   const uint32_t n = p_atomic_inc_return(&counts[fail]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr, "wsi: present: %s, result 0x%08x (this reason %u times)\n",
           wsi_win32_present_fail_name(fail), (uint32_t)hr, (unsigned)n);
}

/* 等拷贝完成时的三种情形各写一行：等了 WSI_WIN32_COPY_WAIT_SLOW_NS 仍未完成、
 * 应用给的截止时刻已到、设备已移除。写出交换链、图像序号、已等待的毫秒数、这次
 * 用了几轮等待、等的是哪一种（栅栏事件还是事件查询轮询）、最后一次等待或 GetData
 * 的返回值与 GetDeviceRemovedReason 的返回值，以及这次的处理。
 * 计数与写法同 wsi_win32_log_present_fail。 */
enum wsi_win32_copy_wait_note {
   WSI_WIN32_COPY_WAIT_NOTE_SLOW = 0,
   WSI_WIN32_COPY_WAIT_NOTE_TIMEOUT,
   WSI_WIN32_COPY_WAIT_NOTE_DEVICE_LOST,
   WSI_WIN32_COPY_WAIT_NOTE_COUNT,
};

/* 等的是哪一种：栅栏事件的是一次内核等待（改法见 wsi_win32_copy_wait_fence_judge），
 * 事件查询的是建不出栅栏时的退路。 */
static const char *
wsi_win32_copy_wait_how_text(bool fence_event)
{
   return fence_event ? "fence event"
                      : "event query poll";
}

static void
wsi_win32_log_copy_wait(enum wsi_win32_copy_wait_note note,
                        const struct wsi_win32_swapchain *chain,
                        uint32_t image_index, bool fence_event,
                        uint64_t elapsed_ns, uint32_t waits,
                        int32_t status, HRESULT removed_hr)
{
   static uint32_t counts[WSI_WIN32_COPY_WAIT_NOTE_COUNT];
   static const char *const what[WSI_WIN32_COPY_WAIT_NOTE_COUNT] = {
      "still pending, waiting until it completes or the device is removed",
      "not complete at the acquire timeout, returning VK_TIMEOUT or "
      "VK_NOT_READY and keeping the image idle",
      "the D3D11 device is removed, returning VK_ERROR_DEVICE_LOST",
   };

   if (note >= WSI_WIN32_COPY_WAIT_NOTE_COUNT)
      return;

   const uint32_t n = p_atomic_inc_return(&counts[note]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: present: D3D11 copy of swapchain %p image %u after %llu ms in "
           "%u %s wait(s): %s; status 0x%08x, GetDeviceRemovedReason 0x%08x "
           "(this reason %u times)\n",
           (const void *)chain, (unsigned)image_index,
           (unsigned long long)(elapsed_ns / 1000000), (unsigned)waits,
           wsi_win32_copy_wait_how_text(fence_event), what[note],
           (uint32_t)status, (uint32_t)removed_hr, (unsigned)n);
}

/* 等拷贝的每次小结：等了多久、用了几轮、等的是哪一种。
 *
 * 开发板上呈现的 CPU 时间就是这个等待的形状：栅栏事件一路一次呈现只有一轮等待，
 * 轮数大于 1 说明被事件叫醒之后值还没到（别的上下文占着 GPU）或多走了残留的一轮；
 * 写这一行是为了不上 MESA_VK_WSI_DEBUG 也能看到“呈现调用里等了多久、用了几次内核
 * 等待”（本单判据 cpu_per_frame_ms 小于 2）。只在一轮以上时与第 1、10 次、每 1000
 * 次写，正常的一帧一轮不写。 */
static void
wsi_win32_log_copy_wait_done(bool fence_event, uint64_t elapsed_ns,
                             uint32_t waits)
{
   static uint32_t sessions;
   static uint32_t multi_round;

   const uint32_t n = p_atomic_inc_return(&sessions);

   if (waits > 1)
      p_atomic_inc(&multi_round);

   if (waits <= 1 && n != 1 && n != 10 && (n % 1000) != 0)
      return;

   fprintf(stderr,
           "wsi: present: copy waited %llu us in %u %s wait(s) (wait %u, %u "
           "with more than one round)\n",
           (unsigned long long)(elapsed_ns / 1000), (unsigned)waits,
           wsi_win32_copy_wait_how_text(fence_event), (unsigned)n,
           (unsigned)multi_round);
}

/* 窗口改尺寸：链还能用（DWM 拉伸画面），按 Vulkan 规定返回 VK_SUBOPTIMAL_KHR。
 * 写明两边的尺寸，看日志就知道该重建多大。 */
static void
wsi_win32_log_present_resize(uint32_t window_width, uint32_t window_height,
                             uint32_t chain_width, uint32_t chain_height)
{
   static uint32_t count;

   const uint32_t n = p_atomic_inc_return(&count);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: present: the window client area is %ux%u, the swapchain is "
           "%ux%u, returning VK_SUBOPTIMAL_KHR (this reason %u times)\n",
           window_width, window_height, chain_width, chain_height, (unsigned)n);
}

/* 一次 QueryPerformanceCounter 换算成微秒。帧记录里的时刻用它，与 vkswap 的
 * -trace、capprobe 的 -track 同一个时钟，三处的行可以直接按时刻对齐。读不到时
 * 返回 0，调用方写 -。 */
static uint64_t
wsi_win32_qpc_us(void)
{
   LARGE_INTEGER counter;
   LARGE_INTEGER frequency;

   if (!QueryPerformanceCounter(&counter) ||
       !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
      return 0;

   const uint64_t ticks = (uint64_t)counter.QuadPart;
   const uint64_t per_second = (uint64_t)frequency.QuadPart;

   /* 先除后乘：ticks 直接乘 1000000 会溢出 64 位 */
   return (ticks / per_second) * 1000000 +
          (ticks % per_second) * 1000000 / per_second;
}

/* 日志里的一个整数字段：没有取到时写 -（- 是这个格式里"读不到"的写法）。 */
static void
wsi_win32_number_text(char *text, size_t size, bool ok, uint32_t value)
{
   if (ok)
      snprintf(text, size, "%u", (unsigned)value);
   else
      snprintf(text, size, "-");
}

/* MESA_VK_WSI_DEBUG=frames：每帧一行，写给排查 HDR 交换链的回退式卡顿
 * （看屏台的记录与 vkswap 的 STATS 行区分不了正常与不正常）。字段与格式见
 * hw-present/reference.md 的"帧记录与帧序"。每一帧都写，900 帧约 100 KB。
 *
 * 与 vkswap -trace 的行按 qpc_us 对照：同一帧两边的时刻相差一次呈现的时长。 */
static void
wsi_win32_log_frame(const struct wsi_win32_swapchain *chain,
                    uint32_t frame_seq, uint32_t image_index,
                    uint32_t backbuffer, uint64_t copy_wait_us,
                    uint64_t present_us, HRESULT hr,
                    const struct wsi_win32_frame_order_input *record)
{
   char present_count_text[16];
   char stats_text[48];
   char qpc_text[24];

   wsi_win32_number_text(present_count_text, sizeof(present_count_text),
                         record->present_count_ok, record->present_count);

   if (record->stats_ok) {
      snprintf(stats_text, sizeof(stats_text), "%u,%u,%u",
               (unsigned)record->stats_present_count,
               (unsigned)record->stats_present_refresh_count,
               (unsigned)record->stats_sync_refresh_count);
   } else {
      snprintf(stats_text, sizeof(stats_text), "-");
   }

   const uint64_t qpc_us = wsi_win32_qpc_us();
   if (qpc_us != 0)
      snprintf(qpc_text, sizeof(qpc_text), "%llu", (unsigned long long)qpc_us);
   else
      snprintf(qpc_text, sizeof(qpc_text), "-");

   fprintf(stderr,
           "wsi: frame %u image %u backbuffer %u/%u copy_wait_us %llu "
           "present_us %llu present1 0x%08x last_present_count %s stats %s "
           "qpc_us %s\n",
           (unsigned)frame_seq, (unsigned)image_index, (unsigned)backbuffer,
           (unsigned)chain->dxgi11_buffer_count,
           (unsigned long long)copy_wait_us, (unsigned long long)present_us,
           (uint32_t)hr, present_count_text, stats_text, qpc_text);
}

/* MESA_VK_WSI_DEBUG=frames：帧序不对时另写一行，带上一帧与这一帧的记录。
 * 按 wsi_win32_frame_order_log 的次数节奏写，k 是这个判定值的累计次数。 */
static void
wsi_win32_log_frame_order(const struct wsi_win32_swapchain *chain,
                          uint32_t frame_seq,
                          const struct wsi_win32_frame_order_input *previous,
                          const struct wsi_win32_frame_order_input *current,
                          enum wsi_win32_frame_order order, uint32_t times)
{
   char previous_backbuffer[16];
   char previous_present_count[16];
   char current_present_count[16];
   char previous_stats_count[16];
   char current_stats_count[16];

   const bool has_previous = previous != NULL && previous->valid;

   wsi_win32_number_text(previous_backbuffer, sizeof(previous_backbuffer),
                         has_previous,
                         has_previous ? previous->backbuffer : 0);
   wsi_win32_number_text(previous_present_count, sizeof(previous_present_count),
                         has_previous && previous->present_count_ok,
                         has_previous ? previous->present_count : 0);
   wsi_win32_number_text(current_present_count, sizeof(current_present_count),
                         current->present_count_ok, current->present_count);
   wsi_win32_number_text(previous_stats_count, sizeof(previous_stats_count),
                         has_previous && previous->stats_ok,
                         has_previous ? previous->stats_present_count : 0);
   wsi_win32_number_text(current_stats_count, sizeof(current_stats_count),
                         current->stats_ok, current->stats_present_count);

   fprintf(stderr,
           "wsi: frame order: swapchain %p frame %u: %s (previous backbuffer "
           "%s, this backbuffer %u of %u; previous present count %s, this %s; "
           "previous stats present count %s, this %s) (this reason %u times)\n",
           (const void *)chain, (unsigned)frame_seq,
           wsi_win32_frame_order_reason(order), previous_backbuffer,
           (unsigned)current->backbuffer, (unsigned)current->buffer_count,
           previous_present_count, current_present_count, previous_stats_count,
           current_stats_count, (unsigned)times);
}

/* MESA_VK_WSI_DEBUG=copysync：进程第一次在硬件路线上等拷贝完成时写一行，
 * 说明这一行开关做了什么、它为什么只是诊断。 */
static void
wsi_win32_log_copysync(void)
{
   static uint32_t count;

   if (p_atomic_inc_return(&count) != 1)
      return;

   fprintf(stderr,
           "wsi: MESA_VK_WSI_DEBUG=copysync: every frame waits for its D3D11 "
           "copy to finish before Present1 (diagnostic; adds one CPU wait per "
           "frame)\n");
}

/* 进程所在会话号。0 是服务会话，不能呈现：开发板上首次
 * CreateSwapChainForComposition 在会话 0 返回 0x887A0022。查不到记 -1，按不能
 * 呈现处理。 */
int32_t
wsi_win32_session_id(void)
{
   DWORD session = 0;

   if (!ProcessIdToSessionId(GetCurrentProcessId(), &session))
      return -1;

   return (int32_t)session;
}

/* 物理设备报的适配器 LUID。panvk 把打包的 LUID 原样放进 deviceLUID
 * 字段。 */
bool
wsi_win32_device_luid(VkPhysicalDevice physical_device, LUID *luid)
{
   VK_FROM_HANDLE(vk_physical_device, pdevice, physical_device);

   if (!pdevice->properties.deviceLUIDValid)
      return false;

   STATIC_ASSERT(VK_LUID_SIZE == sizeof(*luid));
   memcpy(luid, pdevice->properties.deviceLUID, sizeof(*luid));

   return true;
}

typedef HRESULT(WINAPI *PFN_WIN32_CREATE_D3D11_DEVICE)(
   IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *,
   UINT, UINT, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

/* 在给定适配器上建 D3D11 设备，并判它是不是 WARP。 */
static HRESULT
wsi_win32_create_d3d11_device(IDXGIAdapter1 *adapter,
                              ID3D11Device **out_device,
                              ID3D11DeviceContext **out_context,
                              bool *out_is_warp)
{
   /* d3d11.dll 动态取：vulkan_panfrost 不链 d3d11.lib。设备建好后模块不能卸载
    * （COM 对象的虚表在模块里），所以这里不 FreeLibrary。 */
   HMODULE mod = LoadLibraryA("d3d11.dll");
   if (!mod)
      return HRESULT_FROM_WIN32(GetLastError());

   PFN_WIN32_CREATE_D3D11_DEVICE create_device =
      (PFN_WIN32_CREATE_D3D11_DEVICE)(void *)GetProcAddress(mod,
                                                           "D3D11CreateDevice");
   if (!create_device)
      return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);

   /* 功能等级只要 10_1：D3D 用户态驱动缺省报 D3D11.1 接口、功能等级 10_1，
    * 两种接口都能用。传显式适配器时驱动类型必须是 UNKNOWN。 */
   const D3D_FEATURE_LEVEL levels[] = {
      D3D_FEATURE_LEVEL_10_1,
      D3D_FEATURE_LEVEL_10_0,
   };
   D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
   HRESULT hr = create_device(adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                              D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                              ARRAY_SIZE(levels), D3D11_SDK_VERSION,
                              out_device, &level, out_context);
   if (FAILED(hr))
      return hr;

   /* WARP 判定以设备自己的适配器为准：允许列表没放行时用户态驱动给的是 WARP。
    * 查不到设备自己的适配器就判不出适配器类型，按 WARP 处理：判定不了的设备
    * 不能走硬件路径。 */
   IDXGIDevice *dxgi_device = NULL;
   hr = (*out_device)->QueryInterface(IID_PPV_ARGS(&dxgi_device));
   if (FAILED(hr)) {
      *out_is_warp = true;
      return S_OK;
   }

   IDXGIAdapter *device_adapter = NULL;
   if (SUCCEEDED(dxgi_device->GetAdapter(&device_adapter))) {
      IDXGIAdapter1 *device_adapter1 = NULL;
      bool is_warp = false;

      if (SUCCEEDED(device_adapter->QueryInterface(
             IID_PPV_ARGS(&device_adapter1)))) {
         DXGI_ADAPTER_DESC1 desc1;

         if (SUCCEEDED(device_adapter1->GetDesc1(&desc1)))
            is_warp = (desc1.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 ||
                      desc1.VendorId == 0x1414;   /* Microsoft 基本呈现适配器 */
         device_adapter1->Release();
      } else {
         DXGI_ADAPTER_DESC desc;

         if (SUCCEEDED(device_adapter->GetDesc(&desc)))
            is_warp = desc.VendorId == 0x1414;
      }

      *out_is_warp = is_warp;
      device_adapter->Release();
   } else {
      /* 同上：取不到适配器也判不出来，按 WARP 处理 */
      *out_is_warp = true;
   }
   dxgi_device->Release();

   return S_OK;
}

/* rk3588gpu-win：建等拷贝完成用的栅栏。
 *
 * ID3D11Fence 与 ID3D11DeviceContext4::Signal 在 Windows 10 1809 起才有
 * [SDK: um/d3d11_3.h 的 ID3D11Fence、um/d3d11_4.h 的 ID3D11Device5::CreateFence
 * 与 ID3D11DeviceContext4::Signal]；取不到或建不出都不算建链失败，只是等拷贝退回
 * 逐个事件查询加轮询，呈现照常。失败写一行原因（按原因计数）。 */
static void
wsi_win32_ctx_create_fence(struct wsi_win32_d3d11_ctx *ctx)
{
   if (FAILED(ctx->device->QueryInterface(IID_PPV_ARGS(&ctx->device5))) ||
       ctx->device5 == NULL) {
      wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY,
                                 E_NOINTERFACE);
      return;
   }

   if (FAILED(ctx->context->QueryInterface(IID_PPV_ARGS(&ctx->context4))) ||
       ctx->context4 == NULL) {
      wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY,
                                 E_NOINTERFACE);
      return;
   }

   const HRESULT hr = ctx->device5->CreateFence(0, D3D11_FENCE_FLAG_NONE,
                                                IID_PPV_ARGS(&ctx->fence));
   if (FAILED(hr) || ctx->fence == NULL)
      wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY, hr);
}

/* 建一个即时上下文，引用计数从 1 开始（设备级那一份归 wsi 自己，每条链建链时
 * 再加一份）。ctx 是调用方先分配好的零值结构，本函数接管它；为空时在这里分配。
 * 任一步失败都放掉已建的部分（含结构本身），返回失败的那一步的返回码。 */
HRESULT
wsi_win32_ctx_create(struct wsi_win32 *wsi, IDXGIAdapter1 *adapter,
                     struct wsi_win32_d3d11_ctx *ctx,
                     struct wsi_win32_d3d11_ctx **out_ctx, bool *out_is_warp)
{
   if (ctx == NULL)
      ctx = (struct wsi_win32_d3d11_ctx *)vk_zalloc(
         wsi->alloc, sizeof(*ctx), 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (ctx == NULL)
      return E_OUTOFMEMORY;

   ctx->alloc = wsi->alloc;

   if (mtx_init(&ctx->mutex, mtx_plain) != thrd_success) {
      vk_free(wsi->alloc, ctx);
      return E_FAIL;
   }

   *out_is_warp = false;
   HRESULT hr = wsi_win32_create_d3d11_device(adapter, &ctx->device,
                                              &ctx->context, out_is_warp);
   if (FAILED(hr)) {
      /* 保持不变：建设备失败时若仍取到了对象，按上下文、设备的次序放掉 */
      if (ctx->context)
         ctx->context->Release();
      if (ctx->device)
         ctx->device->Release();
      mtx_destroy(&ctx->mutex);
      vk_free(wsi->alloc, ctx);
      return hr;
   }

   wsi_win32_ctx_create_fence(ctx);

   ctx->refs = 1;
   ctx->protected_mt = false;
   *out_ctx = ctx;
   return S_OK;
}

/* 在 DXGI 工厂里找 LUID 对得上的适配器。找不到时返回 DXGI_ERROR_NOT_FOUND，
 * 由选路把它记成 DXGI 工厂那一步的返回码。 */
HRESULT
wsi_win32_find_adapter(IDXGIFactory4 *factory, const LUID *luid,
                       IDXGIAdapter1 **out_adapter)
{
   for (UINT i = 0;; i++) {
      IDXGIAdapter1 *adapter = NULL;
      HRESULT hr = factory->EnumAdapters1(i, &adapter);

      if (FAILED(hr))
         return hr;

      DXGI_ADAPTER_DESC1 desc;
      hr = adapter->GetDesc1(&desc);
      if (FAILED(hr)) {
         adapter->Release();
         return hr;
      }

      if (memcmp(&desc.AdapterLuid, luid, sizeof(*luid)) == 0) {
         *out_adapter = adapter;
         return S_OK;
      }

      adapter->Release();
   }
}

/* 设备级建立：先预判，过了再建 DXGI 工厂、适配器、DComp 设备、D3D11 设备，
 * 然后选路。任一步失败只记进 steps，建链不因此失败：会话 0 与失败退回都要能
 * 继续用软件路径。预判不过时不建 D3D11 设备（DXGI 工厂与 DComp 设备只为 dozen
 * 的 D3D12 路径建）；MESA_VK_WSI_DEBUG=sw 时什么都不建，不变。
 *
 * 唯一的例外是即时上下文结构的分配（经实例的分配回调）：分不到时什么都不建，
 * 返回 VK_ERROR_OUT_OF_HOST_MEMORY，由调用方让这次建链失败、下次建链重做。 */
static VkResult
wsi_win32_init_present(struct wsi_win32 *wsi)
{
   struct wsi_win32_present_steps *steps = &wsi->d3d11.steps;
   const bool can_import = wsi->wsi->win32.import_image_memory_d3d11 != NULL;
   LUID luid = { 0 };

   memset(steps, 0, sizeof(*steps));
   wsi->d3d11.session_id = wsi_win32_session_id();
   wsi->d3d11.luid_valid = wsi_win32_device_luid(wsi->physical_device, &luid);

   const struct wsi_win32_present_route precheck =
      wsi_win32_precheck_present_route(wsi->wsi->sw, wsi->d3d11.session_id,
                                       wsi->d3d11.luid_valid, can_import);
   const struct wsi_win32_present_plan plan = wsi_win32_present_plan_for(
      wsi->wsi->sw, precheck.reason,
      wsi->wsi->win32.get_d3d12_command_queue != NULL);

   /* 即时上下文的结构先于任何 DXGI 对象分配：分配失败若照旧记成"建 D3D11 设备
    * 失败"，选路就判成软件并且不再重做，一次分配失败会让整个实例此后只走软件
    * 路线（simulate_oom 的第一次建链就是全部分配失败，此后 10 位格式的建链都回
    * VK_ERROR_INITIALIZATION_FAILED）。这时还没建任何对象，不用收尾。 */
   struct wsi_win32_d3d11_ctx *ctx_mem = NULL;
   if (plan.d3d11_device) {
      ctx_mem = (struct wsi_win32_d3d11_ctx *)vk_zalloc(
         wsi->alloc, sizeof(*ctx_mem), 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
      if (ctx_mem == NULL)
         return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   IDXGIAdapter1 *adapter = NULL;

   if (plan.dxgi_factory) {
      wsi->dxgi.factory = wsi_win32_shim_dxgi_get_factory(WSI_DEBUG & WSI_DEBUG_DXGI);
      steps->dxgi_factory = wsi->dxgi.factory ? S_OK : E_FAIL;

      /* 预判过了才走到 d3d11_device，那时 LUID 一定有 */
      if (wsi->dxgi.factory && plan.d3d11_device)
         steps->dxgi_factory =
            (int32_t)wsi_win32_find_adapter(wsi->dxgi.factory, &luid, &adapter);
   }

   /* DComp 设备与适配器查找分开建：dozen 的 D3D12 路径也要它，按 LUID 找
    * 不到适配器不该把它一并关掉。失败只记进 steps->dcomp，由选路定路径。 */
   if (plan.dcomp) {
      wsi->dxgi.dcomp = wsi_win32_shim_dcomp_get_device();
      steps->dcomp = wsi->dxgi.dcomp ? S_OK : E_FAIL;
   }

   /* 适配器没找到就不建上下文：选路已按 DXGI 工厂那一步退回，建了也要放掉 */
   if (plan.d3d11_device && adapter && steps->dcomp == S_OK) {
      steps->d3d11_device = (int32_t)wsi_win32_ctx_create(
         wsi, adapter, ctx_mem, &wsi->d3d11.ctx, &steps->device_is_warp);
      ctx_mem = NULL;   /* 已交给 wsi_win32_ctx_create，失败时由它放掉 */
   }

   /* 没走到建上下文（工厂、适配器或 DComp 失败）时结构没用上 */
   vk_free(wsi->alloc, ctx_mem);

   if (adapter)
      adapter->Release();

   wsi->d3d11.route = wsi_win32_decide_present_route(
      wsi->wsi->sw, wsi->d3d11.session_id, wsi->d3d11.luid_valid, can_import,
      steps);

   /* 不走 D3D11 路径就放掉这一份引用（没有链时它是最后一份，归零时放设备与
    * 上下文）。工厂与 DComp 设备留着：dozen 的 D3D12 路径还要求
    * get_d3d12_command_queue，与本路径互不相干。 */
   if (wsi->d3d11.route.path != WSI_WIN32_PRESENT_D3D11) {
      wsi_win32_ctx_unref(wsi->d3d11.ctx);
      wsi->d3d11.ctx = NULL;
   }

   wsi_win32_log_route("device", wsi->d3d11.session_id, &wsi->d3d11.route);

   return VK_SUCCESS;
}

/* 第一次建链时做一次设备级建立。放在建链而不是 wsi_device_init 里，原因有二：
 * 驱动在 wsi_device_init 返回后才挂导入回调；只做计算的进程（不建交换链）
 * 不该为呈现建 D3D11 设备，开发板那一次在枚举物理设备时就花了约 2.2 秒
 * 上下文结构分配失败时不算做过：这次建链回内存不足，下次建链重做。 */
VkResult
wsi_win32_ensure_present(struct wsi_win32 *wsi)
{
   VkResult result = VK_SUCCESS;

   mtx_lock(&wsi->present_mutex);
   if (!wsi->present_inited) {
      result = wsi_win32_init_present(wsi);
      wsi->present_inited = result == VK_SUCCESS;
   }
   mtx_unlock(&wsi->present_mutex);

   return result;
}

/* 合成交换链这一次：D3D11 设备 → CreateSwapChainForComposition。会话 0 回
 * 0x887A0022（开发板 d3d11probe -presentcaps 的结果），调用方据此退回软件路径。
 *
 * DXGI 格式取链上记下的格式表行；HDR 的两行还要在这个交换链上设置色彩空间
 * （10 位与 FP16 的缺省色彩空间都不是应用要的那个）。flags 由调用方定：先带
 * DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT 建，等待对象建不出时以 0
 * 重建（见 wsi_win32_create_composition_swapchain）。失败时把失败的那一步写进
 * *failed_step，返回的 HRESULT 由调用方记进 hw_steps->composition_swapchain。 */
static int32_t
wsi_win32_create_composition_swapchain_once(
   struct wsi_win32 *wsi, const VkSwapchainCreateInfoKHR *create_info,
   struct wsi_win32_swapchain *chain, DXGI_ALPHA_MODE alpha_mode,
   uint32_t flags, const char **failed_step)
{
   /* 行号在建链入口查过；-1 只出现在 dozen 的 DXGI 路线上，那条路线不建合成链，
    * 这里作为最后的处理采用 B8G8R8A8_UNORM */
   const struct wsi_win32_color_entry *entries = wsi_win32_color_table(NULL);
   const DXGI_FORMAT format = chain->color_row >= 0 ?
      (DXGI_FORMAT)entries[chain->color_row].dxgi_format :
      DXGI_FORMAT_B8G8R8A8_UNORM;

   const DXGI_SWAP_CHAIN_DESC1 desc = {
      create_info->imageExtent.width,
      create_info->imageExtent.height,
      format,
      FALSE,                             /* Stereo */
      { 1, 0 },                          /* SampleDesc */
      DXGI_USAGE_RENDER_TARGET_OUTPUT,   /* 每帧 CopyResource 进后备缓冲 */
      /* flip 模型至少要 2 个缓冲；Vulkan 侧的图像数不必与它相同 */
      MAX2(create_info->minImageCount, 2),
      DXGI_SCALING_STRETCH,
      DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,
      alpha_mode,
      flags,
   };

   /* 建链时 DXGI 在 D3D11 设备上建后备缓冲，与其它链的即时上下文调用互斥 */
   IDXGISwapChain1 *swapchain1 = NULL;
   wsi_win32_ctx_lock(chain->ctx);
   HRESULT hr = wsi->dxgi.factory->CreateSwapChainForComposition(
      (IUnknown *)chain->ctx->device, &desc, NULL, &swapchain1);
   wsi_win32_ctx_unlock(chain->ctx);
   if (FAILED(hr)) {
      *failed_step = "CreateSwapChainForComposition";
      return (int32_t)hr;
   }

   hr = swapchain1->QueryInterface(IID_PPV_ARGS(&chain->dxgi11));
   swapchain1->Release();
   if (FAILED(hr) || chain->dxgi11 == NULL) {
      if (SUCCEEDED(hr))
         hr = E_POINTER;
      *failed_step = "QueryInterface for IDXGISwapChain3";
      return (int32_t)hr;
   }

   chain->dxgi11_buffer_count = desc.BufferCount;

   if (chain->color_row >= 0 && wsi_win32_color_needs_set(chain->color_row)) {
      const DXGI_COLOR_SPACE_TYPE colorspace =
         (DXGI_COLOR_SPACE_TYPE)entries[chain->color_row].dxgi_colorspace;

      /* 支持位只记录，不作建链成败的依据：文档写明没有报告支持的色彩空间仍
       * 可能设置成功并显示，且支持位按窗口所在的输出判定 */
      UINT support = 0;
      HRESULT support_hr = chain->dxgi11->CheckColorSpaceSupport(colorspace,
                                                                 &support);
      if (FAILED(support_hr) ||
          (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) == 0)
         wsi_win32_log_colorspace_support(chain->color_row, support_hr, support);

      hr = chain->dxgi11->SetColorSpace1(colorspace);
      if (FAILED(hr)) {
         *failed_step = "SetColorSpace1";
         return (int32_t)hr;
      }
   }

   return (int32_t)hr;
}

/* 建合成交换链。不论是否启用呈现等待，都带帧延迟等待对象标志建链，取
 * IDXGISwapChain2、设最大延迟 N = MIN2(缓冲数, 3)（0 取 1）、取句柄，并把建链时
 * 的 N 次置位取尽（建链后信号量为 1，SetMaximumFrameLatency(N) 再加 N-1）。
 *
 * 所有合成链都带这个标志，是为了让 Present1 不在共用即时上下文的锁里阻塞：
 * 不带标志的链在 DXGI 呈现队列满时 Present1 要等一个刷新周期，同一设备上其它
 * 链的拷贝、查询与呈现跟着等；带标志的链由 wsi_win32_queue_present_d3d11 在取锁
 * 之前限流（wsi_win32_latency_throttle），Present1 只做一次不阻塞的入列。来源与
 * 限流的两项取值见 wsi_win32_comp_pacing_for：present_wait 只决定一帧完成的来源。
 *
 * 任一步失败（含带标志的 CreateSwapChainForComposition 本身）都重建为不带标志的
 * 链，不限流、来源记 FRAME_STATS，写一行原因——这条链仍然可用，只是由 DXGI 隐式
 * 限速、按帧统计完成等待。不带标志也建不成时，返回值与失败步骤和不带标志建链
 * 失败时相同，调用方退回软件路径。
 *
 * 句柄记在链上，销毁链时 CloseHandle。取到的置位数与 N 不同时写一行，不影响
 * 成败（多余的置位只会让第一帧早放行）。 */
int32_t
wsi_win32_create_composition_swapchain(
   struct wsi_win32 *wsi, const VkSwapchainCreateInfoKHR *create_info,
   struct wsi_win32_swapchain *chain, bool present_wait,
   const char **failed_step)
{
   DXGI_ALPHA_MODE alpha_mode;
   switch (create_info->compositeAlpha) {
   case VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR:
      alpha_mode = DXGI_ALPHA_MODE_IGNORE;
      break;
   case VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR:
      alpha_mode = DXGI_ALPHA_MODE_PREMULTIPLIED;
      break;
   case VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR:
      alpha_mode = DXGI_ALPHA_MODE_STRAIGHT;
      break;
   default:
      alpha_mode = DXGI_ALPHA_MODE_UNSPECIFIED;
      break;
   }

   const uint32_t buffers = MAX2(create_info->minImageCount, 2);
   const uint32_t n = wsi_win32_latency_for_buffers(buffers);
   const uint32_t waitable_flag =
      DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
   struct wsi_win32_comp_pacing pacing;
   HRESULT hr = (HRESULT)wsi_win32_create_composition_swapchain_once(
      wsi, create_info, chain, alpha_mode, waitable_flag, failed_step);

   if (hr != S_OK) {
      /* 带标志的链本身建不成：先放掉可能已经取到的接口（失败可能在
       * QueryInterface 或 SetColorSpace1 之后），再以 0 重建。不带标志也建不
       * 成时原样返回那一次的结果，与不带标志建链失败时相同（会话 0 的
       * 0x887A0022 照旧退回软件路径），不写退回的那一行。 */
      const HRESULT waitable_hr = hr;
      const char *waitable_step = *failed_step;

      if (chain->dxgi11 != NULL) {
         wsi_win32_ctx_lock(chain->ctx);
         chain->dxgi11->Release();
         chain->dxgi11 = NULL;
         wsi_win32_ctx_unlock(chain->ctx);
      }

      hr = (HRESULT)wsi_win32_create_composition_swapchain_once(
         wsi, create_info, chain, alpha_mode, 0, failed_step);
      if (hr != S_OK)
         return (int32_t)hr;

      wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_LATENCY_FALLBACK, chain,
                          waitable_step, 0, 0, 0, n, (int32_t)waitable_hr);

      pacing = wsi_win32_comp_pacing_for(present_wait, false);
      chain->pwait_source = pacing.source;
      chain->latency_throttle = pacing.throttle;
      return (int32_t)S_OK;
   }

   IDXGISwapChain2 *swapchain2 = NULL;
   HANDLE event = NULL;
   const char *step = NULL;

   hr = chain->dxgi11->QueryInterface(IID_PPV_ARGS(&swapchain2));
   if (SUCCEEDED(hr) && swapchain2 == NULL)
      hr = E_POINTER;
   if (FAILED(hr)) {
      step = "QueryInterface(IDXGISwapChain2)";
   } else if (FAILED(hr = swapchain2->SetMaximumFrameLatency(n))) {
      step = "SetMaximumFrameLatency";
   } else {
      event = swapchain2->GetFrameLatencyWaitableObject();
      if (event == NULL) {
         hr = E_POINTER;
         step = "GetFrameLatencyWaitableObject";
      }
   }

   if (swapchain2 != NULL)
      swapchain2->Release();

   if (FAILED(hr)) {
      wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_LATENCY_FALLBACK, chain, step, 0,
                          0, 0, n, (int32_t)hr);

      /* 先放掉带标志的链；同一个窗口上同时只能有一条翻转模型链，重建之前必须
       * 放掉前一条的全部引用 */
      wsi_win32_ctx_lock(chain->ctx);
      chain->dxgi11->Release();
      chain->dxgi11 = NULL;
      wsi_win32_ctx_unlock(chain->ctx);

      *failed_step = "the frame latency waitable object";
      hr = (HRESULT)wsi_win32_create_composition_swapchain_once(
         wsi, create_info, chain, alpha_mode, 0, failed_step);
      if (hr != S_OK)
         return (int32_t)hr;

      pacing = wsi_win32_comp_pacing_for(present_wait, false);
      chain->pwait_source = pacing.source;
      chain->latency_throttle = pacing.throttle;
      return (int32_t)hr;
   }

   uint32_t drained = 0;
   for (uint32_t i = 0; i < n; i++) {
      if (WaitForSingleObject(event, 0) == WAIT_OBJECT_0)
         drained++;
   }
   if (drained != n) {
      char step_text[48];

      snprintf(step_text, sizeof(step_text), "%u of %u initial signals",
               (unsigned)drained, (unsigned)n);
      wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_LATENCY_DRAIN, chain, step_text,
                          0, 0, 0, drained, 0);
   }

   chain->latency_event = event;
   chain->latency.n = n;
   pacing = wsi_win32_comp_pacing_for(present_wait, true);
   chain->pwait_source = pacing.source;
   chain->latency_throttle = pacing.throttle;
   return (int32_t)S_OK;
}

/* 放掉自己建的 D3D11 共享纹理并置空。Vulkan 侧的 BO 不拥有这张纹理，D3D 侧最后
 * 一个引用放掉才销毁。建链中途失败时这张图像不进 base.image_count，链的销毁不
 * 会遍历它，所以失败返回前要由调用方用这个函数收尾：否则每次失败建链漏一张
 * （1080p 约 8 MB）。最后一个引用放掉时 D3D11 运行时可能要从即时上下文解除这
 * 张纹理 [推断]，因此在链的即时上下文的锁里放。 */
void
wsi_win32_image_release_texture(struct wsi_win32_swapchain *chain,
                                struct wsi_win32_image *image)
{
   if (image->d3d11.texture) {
      /* 被接管之后的旧链没有自己的即时上下文，只剩 Device 的方法可以调 */
      if (chain->ctx != NULL) {
         wsi_win32_ctx_lock(chain->ctx);
         image->d3d11.texture->Release();
         wsi_win32_ctx_unlock(chain->ctx);
      } else {
         image->d3d11.texture->Release();
      }
      image->d3d11.texture = NULL;
   }
}

/* 每张交换链图像是一张 D3D11 共享纹理，Vulkan 侧按它的 NT 句柄导入，按纹理的
 * 行距建线性图像（行距由 kmod 从资源私有数据取，绑定内存时用）。 */
VkResult
wsi_win32_create_d3d11_image_mem(const struct wsi_swapchain *drv_chain,
                                 const struct wsi_image_info *info,
                                 struct wsi_image *image)
{
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *)drv_chain;
   struct wsi_win32 *wsi = chain->wsi;
   struct wsi_win32_image *win32_image =
      container_of(image, struct wsi_win32_image, base);

   assert(chain->dxgi11);

   /* SHARED 与 SHARED_NTHANDLE 一起给：D3D 用户态驱动按共享资源建（线性、行距
    * 256 字节对齐、资源级与分配级私有数据），打开方核对得上
    * 格式与私有数据。
    * 格式取格式表里这一行：10 位每像素 4 字节、行距与 8 位相同，FP16 每像素
    * 8 字节、行距是它的两倍（calc-out 第四节）；导入侧按纹理的格式核对行距，
    * 格式不对时导入被拒。行 0、1 保持不变（87）。 */
   const struct wsi_win32_color_entry *entries = wsi_win32_color_table(NULL);
   const DXGI_FORMAT format = chain->color_row >= 0 ?
      (DXGI_FORMAT)entries[chain->color_row].dxgi_format :
      DXGI_FORMAT_B8G8R8A8_UNORM;
   const D3D11_TEXTURE2D_DESC desc = {
      chain->extent.width,
      chain->extent.height,
      1,                                 /* MipLevels */
      1,                                 /* ArraySize */
      format,
      { 1, 0 },                          /* SampleDesc */
      D3D11_USAGE_DEFAULT,
      D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
      0,                                 /* CPUAccessFlags */
      D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
   };

   HRESULT hr = chain->ctx->device->CreateTexture2D(&desc, NULL,
                                                   &win32_image->d3d11.texture);
   chain->hw_steps->shared_texture = (int32_t)hr;
   if (FAILED(hr) || !win32_image->d3d11.texture) {
      wsi_win32_image_release_texture(chain, win32_image);
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }

   IDXGIResource1 *resource = NULL;
   HANDLE handle = NULL;

   hr = win32_image->d3d11.texture->QueryInterface(IID_PPV_ARGS(&resource));
   if (SUCCEEDED(hr))
      hr = resource->CreateSharedHandle(
         NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, NULL,
         &handle);
   if (resource)
      resource->Release();

   chain->hw_steps->shared_handle = (int32_t)hr;
   if (FAILED(hr) || !handle) {
      wsi_win32_image_release_texture(chain, win32_image);
      return VK_ERROR_INVALID_EXTERNAL_HANDLE;
   }

   VkResult result = wsi->wsi->win32.import_image_memory_d3d11(
      chain->base.device, image->image, &info->create, handle,
      &chain->base.alloc, &image->memory);

   /* 导完就关这次取到的句柄：Vulkan 侧的 BO 自己持有打开的引用。 */
   CloseHandle(handle);

   chain->hw_steps->vulkan_import = (int32_t)result;
   if (result != VK_SUCCESS) {
      wsi_win32_image_release_texture(chain, win32_image);
      return result;
   }

   image->num_planes = 1;

   return VK_SUCCESS;
}

/* rk3588gpu-win：等这张图像上一次的 GPU 拷贝读完。
 *
 * CopyResource 是异步的：Present1 交出去之后驱动还在读这张共享纹理。拷贝提交之后
 * 紧接着在即时上下文上 Signal 了链共用的栅栏（见 wsi_win32_d3d11_ctx 的 fence），
 * 这里把这一次的值登记到本图像的事件句柄上等一次内核等待：不占 CPU，一次呈现只有
 * 一次等待。按 250/500 微秒轮询事件查询时每帧要几十次 SetWaitableTimer 加
 * WaitForSingleObject，开发板上每帧 CPU 2.899 ms、呈现调用平均 3.016 ms（判据
 * 小于 2 ms），多出来的就是这一笔。
 *
 * 拷贝与同一块 GPU 上其它上下文的作业排队执行，前面排着长时间的计算派发时等
 * 几百毫秒到数秒是正常的，因此不按等待时间判丢失：每轮按
 * wsi_win32_copy_wait_fence_judge 判，只有设备已移除（GetDeviceRemovedReason 返回
 * 失败）才返回 VK_ERROR_DEVICE_LOST。GPU 真挂死时系统在 TdrDelay 后做超时恢复并
 * 移除设备，等待随之结束。deadline_ns 是应用给的截止时刻（取图像的 timeout），
 * 到了返回 VK_TIMEOUT，copy_pending 保持为真，下次取到这张图像时再等；呈现路径传
 * OS_TIMEOUT_INFINITE。
 *
 * 算完成的依据是栅栏的完成值，不是查询的返回值：GetCompletedValue 到了这一次的值
 * 才算读完，被事件叫醒之后也复查一次，事件上残留的一次置位只多走一轮。每一轮内核
 * 等待的时长见 wsi_win32_copy_wait_fence_slice_ms：不超过 100 ms，等的是不限时
 * 时这一段只用来复查设备移除。
 * [SDK: um/d3d11_3.h 的 ID3D11Fence::GetCompletedValue 与 SetEventOnCompletion]
 *
 * 建不出栅栏（Windows 10 1809 以前的设备）时退回逐轮查事件查询：每次 GetData 只在
 * 链的即时上下文的锁里调用一次，锁外等待，等待间隔见
 * wsi_win32_copy_wait_sleep_us。两样都没有时直接跳过：这时只剩呈现前那次栅栏等待，
 * 画面不受影响。 */
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

/* 等拷贝时的短等待，只在轮询那一路用：高精度可等待计时器在第一次需要等时才建，
 * 出作用域时关掉。Sleep 的精度跟着系统计时器分辨率走（缺省约 15.6 ms），等 250
 * 微秒会变成等一整个时钟周期；高精度计时器不受影响
 * [网页: https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createwaitabletimerexw]。
 * 无法创建（系统不认这个标志）或 SetWaitableTimer 失败时退回 Sleep(1)。 */
struct wsi_win32_copy_wait_timer {
   HANDLE handle = NULL;
   bool tried = false;

   wsi_win32_copy_wait_timer() = default;
   wsi_win32_copy_wait_timer(const wsi_win32_copy_wait_timer &) = delete;
   wsi_win32_copy_wait_timer &operator=(const wsi_win32_copy_wait_timer &) = delete;

   ~wsi_win32_copy_wait_timer()
   {
      if (handle != NULL)
         CloseHandle(handle);
   }

   void wait_us(uint32_t us)
   {
      if (!tried) {
         tried = true;
         handle = CreateWaitableTimerExW(NULL, NULL,
                                         CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                         TIMER_ALL_ACCESS);
      }

      /* 负值是相对时间，单位 100 纳秒 */
      LARGE_INTEGER due;
      due.QuadPart = -(LONGLONG)us * 10;
      if (handle != NULL &&
          SetWaitableTimer(handle, &due, 0, NULL, NULL, FALSE) &&
          WaitForSingleObject(handle, INFINITE) == WAIT_OBJECT_0)
         return;

      Sleep(1);
   }
};

/* 等拷贝完成：栅栏事件一路。
 *
 * 每轮先读完成值，没到就把这一次的值登记到本图像的事件句柄上、按剩余时间等一次。
 * 登记之前 Reset 一次：上一轮截止时留下的那次登记还在，重置之后的一次置位只让这
 * 一轮多走一圈，判完成的仍是完成值。等待不在即时上下文的锁里，锁只保护 Signal 那
 * 一段（另一处）。 */
static VkResult
wsi_win32_wait_copy_done_fence(struct wsi_win32_swapchain *chain,
                               struct wsi_win32_image *image,
                               uint64_t deadline_ns)
{
   struct wsi_win32_d3d11_ctx *ctx = chain->ctx;
   const uint32_t image_index = (uint32_t)(image - chain->images);
   const uint64_t start = os_time_get_nano();
   uint32_t waits = 0;
   bool slow_logged = false;

   for (;;) {
      bool reached = ctx->fence->GetCompletedValue() >= image->d3d11.fence_value;
      uint32_t status = WSI_WIN32_COPY_WAIT_WAIT_OBJECT_0;

      if (!reached) {
         ResetEvent(image->d3d11.copy_event);

         const HRESULT hr = ctx->fence->SetEventOnCompletion(
            image->d3d11.fence_value, image->d3d11.copy_event);
         if (FAILED(hr)) {
            image->d3d11.copy_pending = false;
            wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY, hr);
            return VK_SUCCESS;
         }

         const DWORD slice_ms = wsi_win32_copy_wait_fence_slice_ms(
            os_time_get_nano(), deadline_ns);
         status =
            (uint32_t)WaitForSingleObject(image->d3d11.copy_event, slice_ms);
         waits++;
         reached = ctx->fence->GetCompletedValue() >= image->d3d11.fence_value;
      }

      /* ID3D11Device 的方法可以多线程调用，不取即时上下文的锁
       * [网页: https://learn.microsoft.com/en-us/windows/win32/direct3d11/overviews-direct3d-11-render-multi-thread-intro] */
      const HRESULT removed =
         reached ? S_OK : ctx->device->GetDeviceRemovedReason();
      const uint64_t now = os_time_get_nano();
      const uint64_t elapsed = now - start;

      switch (wsi_win32_copy_wait_fence_judge(reached, status, (int32_t)removed,
                                              now, deadline_ns)) {
      case WSI_WIN32_COPY_WAIT_DONE:
         image->d3d11.copy_pending = false;
         wsi_win32_log_copy_wait_done(true, elapsed, waits);
         return VK_SUCCESS;
      case WSI_WIN32_COPY_WAIT_QUERY_FAILED:
         image->d3d11.copy_pending = false;
         wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY,
                                    HRESULT_FROM_WIN32(GetLastError()));
         return VK_SUCCESS;
      case WSI_WIN32_COPY_WAIT_DEVICE_LOST:
         image->d3d11.copy_pending = false;
         wsi_win32_log_copy_wait(WSI_WIN32_COPY_WAIT_NOTE_DEVICE_LOST, chain,
                                 image_index, true, elapsed, waits,
                                 (int32_t)status, removed);
         return VK_ERROR_DEVICE_LOST;
      case WSI_WIN32_COPY_WAIT_TIMEOUT:
         wsi_win32_log_copy_wait(WSI_WIN32_COPY_WAIT_NOTE_TIMEOUT, chain,
                                 image_index, true, elapsed, waits,
                                 (int32_t)status, removed);
         return VK_TIMEOUT;
      case WSI_WIN32_COPY_WAIT_POLL:
      default:
         break;
      }

      if (!slow_logged && elapsed >= WSI_WIN32_COPY_WAIT_SLOW_NS) {
         wsi_win32_log_copy_wait(WSI_WIN32_COPY_WAIT_NOTE_SLOW, chain,
                                 image_index, true, elapsed, waits,
                                 (int32_t)status, removed);
         slow_logged = true;
      }
   }
}

/* 等拷贝完成：事件查询轮询一路，建不出栅栏时的退路。判定与等待间隔同改法之前
 * （wsi_win32_copy_wait_judge 与 wsi_win32_copy_wait_sleep_us）。 */
static VkResult
wsi_win32_wait_copy_done_poll(struct wsi_win32_swapchain *chain,
                              struct wsi_win32_image *image,
                              uint64_t deadline_ns)
{
   const uint32_t image_index = (uint32_t)(image - chain->images);
   const uint64_t start = os_time_get_nano();
   uint32_t waits = 0;
   bool slow_logged = false;
   wsi_win32_copy_wait_timer timer;

   for (;;) {
      wsi_win32_ctx_lock(chain->ctx);
      const HRESULT hr =
         chain->ctx->context->GetData(image->d3d11.copy_done, NULL, 0, 0);
      wsi_win32_ctx_unlock(chain->ctx);
      waits++;

      /* ID3D11Device 的方法可以多线程调用，不取即时上下文的锁
       * [网页: https://learn.microsoft.com/en-us/windows/win32/direct3d11/overviews-direct3d-11-render-multi-thread-intro] */
      const HRESULT removed =
         hr == S_OK ? S_OK : chain->ctx->device->GetDeviceRemovedReason();
      const uint64_t now = os_time_get_nano();
      const uint64_t elapsed = now - start;

      switch (wsi_win32_copy_wait_judge((int32_t)hr, (int32_t)removed, now,
                                        deadline_ns)) {
      case WSI_WIN32_COPY_WAIT_DONE:
         image->d3d11.copy_pending = false;
         wsi_win32_log_copy_wait_done(false, elapsed, waits);
         return VK_SUCCESS;
      case WSI_WIN32_COPY_WAIT_QUERY_FAILED:
         image->d3d11.copy_pending = false;
         wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY, hr);
         return VK_SUCCESS;
      case WSI_WIN32_COPY_WAIT_DEVICE_LOST:
         image->d3d11.copy_pending = false;
         wsi_win32_log_copy_wait(WSI_WIN32_COPY_WAIT_NOTE_DEVICE_LOST, chain,
                                 image_index, false, elapsed, waits,
                                 (int32_t)hr, removed);
         return VK_ERROR_DEVICE_LOST;
      case WSI_WIN32_COPY_WAIT_TIMEOUT:
         wsi_win32_log_copy_wait(WSI_WIN32_COPY_WAIT_NOTE_TIMEOUT, chain,
                                 image_index, false, elapsed, waits,
                                 (int32_t)hr, removed);
         return VK_TIMEOUT;
      case WSI_WIN32_COPY_WAIT_POLL:
      default:
         break;
      }

      if (!slow_logged && elapsed >= WSI_WIN32_COPY_WAIT_SLOW_NS) {
         wsi_win32_log_copy_wait(WSI_WIN32_COPY_WAIT_NOTE_SLOW, chain,
                                 image_index, false, elapsed, waits,
                                 (int32_t)hr, removed);
         slow_logged = true;
      }

      timer.wait_us(wsi_win32_copy_wait_sleep_us(elapsed));
   }
}

/* 等这张图像的拷贝完成走哪一路：有栅栏、有 Signal 接口、图像有事件句柄才走栅栏
 * 事件，否则退回轮询事件查询。提交处用同一个判定——两处必须一致：提交用了 End
 * 而这里读栅栏的完成值，完成值早就过了，会把没读完的拷贝当成已完成。 */
static bool
wsi_win32_copy_wait_uses_fence(const struct wsi_win32_swapchain *chain,
                               const struct wsi_win32_image *image)
{
   return chain->ctx != NULL && chain->ctx->fence != NULL &&
          chain->ctx->context4 != NULL && image->d3d11.copy_event != NULL;
}

/* 等拷贝完成：这张图像还有一次拷贝没确认时按有栅栏与否选一路，其余直接返回。
 * 没有待确认的拷贝、或两路都建不出时返回成功：后一种只剩呈现前那次栅栏等待。 */
VkResult
wsi_win32_wait_copy_done(struct wsi_win32_swapchain *chain,
                         struct wsi_win32_image *image,
                         uint64_t deadline_ns)
{
   if (!image->d3d11.copy_pending)
      return VK_SUCCESS;

   if (wsi_win32_copy_wait_uses_fence(chain, image))
      return wsi_win32_wait_copy_done_fence(chain, image, deadline_ns);

   if (!image->d3d11.copy_done)
      return VK_SUCCESS;

   return wsi_win32_wait_copy_done_poll(chain, image, deadline_ns);
}

/* 窗口客户区与这条链的尺寸差：链还能用时返回 VK_SUBOPTIMAL_KHR。取不到客户区
 * （窗口已销毁）按失效处理。判定在 wsi_win32_present_extent_result 里，纯函数，
 * 单测直接传入。 */
static VkResult
wsi_win32_present_extent(struct wsi_win32_swapchain *chain)
{
   RECT rect = { 0, 0, 0, 0 };

   if (!chain->wnd || !GetClientRect(chain->wnd, &rect))
      return wsi_win32_present_extent_result(false, 0, 0,
                                             chain->extent.width,
                                             chain->extent.height);

   const uint32_t width = (uint32_t)MAX2(rect.right - rect.left, 0);
   const uint32_t height = (uint32_t)MAX2(rect.bottom - rect.top, 0);

   const VkResult result =
      wsi_win32_present_extent_result(true, width, height,
                                      chain->extent.width, chain->extent.height);

   if (result == VK_SUBOPTIMAL_KHR)
      wsi_win32_log_present_resize(width, height,
                                   chain->extent.width, chain->extent.height);

   return result;
}

/* MESA_VK_WSI_DEBUG=t450 的段名，下标是 wsi_win32_t450_slice。输出行里的 pres=
 * 取值，改名字要连判据与文档一起改。 */
static const char *const wsi_win32_t450_name[WSI_WIN32_T450_SLICE_COUNT] = {
   "total",     "waitfence", "copywait", "getbuf",   "lock", "copyres",
   "token",     "dcomp",     "hdr",      "present1", "framelog",
};

/* MESA_VK_WSI_DEBUG=t450：把这条链到现在为止各段的分布打一遍。每段一行，字段与
 * 探针的分段行同形，便于并列看：
 *   X-T450 pres=<段名> at=<帧数|destroy> avg_us=<f> p50_us=<f> p99_us=<f>
 *           max_us=<f> n=<n> frames=<本链呈现过的帧数>
 * 一段没有样本时整行不打（段名不出现比打出 0 更不容易被误读）。
 *
 * 打印在呈现调用之外（每 600 帧的那次在 Present1 之后、销毁那次在销毁开头），
 * 所以这一行自己的 fprintf 时间不计进任何一段。段取值见 wsi_common_win32_rules.h 的
 * wsi_win32_t450_hist 注释：均值与最大值精确，p50 与 p99 的误差不超过一格。 */
void
wsi_win32_t450_emit(const struct wsi_win32_swapchain *chain, const char *at)
{
   for (unsigned i = 0; i < WSI_WIN32_T450_SLICE_COUNT; i++) {
      const struct wsi_win32_t450_hist *h = &chain->t450[i];

      if (h->n == 0)
         continue;

      fprintf(stderr,
              "X-T450 pres=%s at=%s avg_us=%.1f p50_us=%llu p99_us=%llu "
              "max_us=%llu n=%u frames=%u\n",
              wsi_win32_t450_name[i], at, (double)h->sum_us / (double)h->n,
              (unsigned long long)wsi_win32_t450_pct(h, 50),
              (unsigned long long)wsi_win32_t450_pct(h, 99),
              (unsigned long long)h->max_us, (unsigned)h->n,
              (unsigned)chain->t450_frames);
   }

   /* 公共层那两段（节流等待、零命令缓冲的提交）按进程记一份，行里写 at=common */
   wsi_t450_common_emit();
}

/* 把上一段的结束时刻挪到此刻：一段之前的分支判断不算进这一段。 */
#define WSI_T450_RESET()                                                       \
   do {                                                                        \
      if (t450_on)                                                             \
         t450_mark = os_time_get_nano();                                       \
   } while (0)

/* 取一段的时刻并累加：只在开关打开时取钟，关着时这一段什么也不做。t450_mark 是
 * 上一段的结束时刻，由 wsi_win32_queue_present_d3d11 维护。 */
#define WSI_T450_MARK(slice)                                                   \
   do {                                                                        \
      if (t450_on) {                                                           \
         const uint64_t t450_now = os_time_get_nano();                         \
         wsi_win32_t450_add(&chain->t450[(slice)],                             \
                            (t450_now - t450_mark) / 1000);                    \
         t450_mark = t450_now;                                                 \
      }                                                                        \
   } while (0)

/* rk3588gpu-win：硬件呈现的一帧——等这张图像的 Vulkan 栅栏，把导入的共享纹理
 * CopyResource 进合成交换链的后备缓冲，再 Present1。
 * rk3588gpu-win：呈现模式定同步间隔、事件查询保护图像复用、
 * 窗口改尺寸时返回 VK_SUBOPTIMAL_KHR 或 VK_ERROR_OUT_OF_DATE_KHR。
 * 第 9 行、§3.8）。 */
VkResult
wsi_win32_queue_present_d3d11(struct wsi_win32_swapchain *chain,
                              struct wsi_win32_image *image,
                              uint32_t image_index, uint64_t present_id)
{
   struct wsi_win32 *wsi = chain->wsi;

   /* MESA_VK_WSI_DEBUG=t450 的分段计时：只在开关打开时取钟。t450_mark 是上一段
    * 的结束时刻，每段的取值由后面的 WSI_T450_MARK 累加；total 在函数出口按
    * t450_begin 算，所以它不是各段之和（差额是分支判断与记账）。 */
   const bool t450_on = (WSI_DEBUG & WSI_DEBUG_T450) != 0;
   const uint64_t t450_begin = t450_on ? os_time_get_nano() : 0;
   uint64_t t450_mark = t450_begin;

   /* 被接管的窗口链把 DXGI 交换链移给了新链：应用还可能呈现已经取得的图像
    * （规范允许），这一帧按链状态返回，不碰 DXGI。 */
   if (chain->dxgi11 == NULL) {
      wsi_win32_shim_set_image_idle(chain, image);
      return chain->status != VK_SUCCESS ? chain->status :
         VK_ERROR_OUT_OF_DATE_KHR;
   }

   /* wsi_common.c 只在 wsi->sw 时替各条链等栅栏（wsi_common.c），
    * 硬件路径在这里自己等：拷贝前必须确认 Vulkan 侧已经写完这张图像。 */
   if (wsi->wsi->WaitForFences(chain->base.device, 1,
                               &chain->base.fences[image_index], true,
                               ~0ull) != VK_SUCCESS)
      return VK_ERROR_DEVICE_LOST;
   WSI_T450_MARK(WSI_WIN32_T450_WAITFENCE);

   /* 拷贝读这张纹理之前，确认上一次的拷贝已经读完它。取图像时已经等过一次，
    * 这里是第二次；查询已完成时立即返回。呈现没有超时参数，等到完成或设备
    * 移除为止；设备移除时按设备丢失收尾。 */
   VkResult result =
      wsi_win32_wait_copy_done(chain, image, OS_TIMEOUT_INFINITE);
   if (result != VK_SUCCESS) {
      chain->status = result;
      wsi_win32_shim_set_image_idle(chain, image);
      return result;
   }
   WSI_T450_MARK(WSI_WIN32_T450_COPYWAIT);

   /* 带帧延迟等待对象的链（所有建成的合成链，建链退回不带标志的除外）由这里
    * 限速，与是否启用呈现等待无关：标志让 Present1 不再隐式等待，排队深度必须
    * 自己限住。放在等完上一次拷贝之后、取后备缓冲之前，也就是两次取即时上下文
    * 的锁之前，Present1 就不在锁里阻塞；不持 ctx->mutex 与 acquire_mutex。 */
   if (chain->latency_throttle) {
      result = wsi_win32_latency_throttle(chain);
      if (result != VK_SUCCESS) {
         chain->status = result;
         wsi_win32_shim_set_image_idle(chain, image);
         return result;
      }
   }

   /* 全屏独占的呈现前判定在取后备缓冲之前：没有独占或独占已被别人抢走时不调
    * Present1，图像放回空闲，这一帧返回 VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT。
    * 这个码只作为这一帧的结果，不记 chain->status（应用可以再取得独占，取图像不
    * 因这一帧丢失而失败）。判定见 wsi_win32_fse_present_check。 */
   if (chain->fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW) {
      BOOL fullscreen = FALSE;
      const HRESULT fs_hr = chain->dxgi11->GetFullscreenState(&fullscreen, NULL);
      const enum wsi_win32_fse_fullscreen state =
         FAILED(fs_hr) ? WSI_WIN32_FSE_FULLSCREEN_UNKNOWN :
         (fullscreen ? WSI_WIN32_FSE_FULLSCREEN_TRUE :
          WSI_WIN32_FSE_FULLSCREEN_FALSE);
      const bool was_acquired = chain->fse_acquired;
      const struct wsi_win32_fse_present fse_present =
         wsi_win32_fse_present_check(chain->fse_kind, was_acquired, state);

      if (fse_present.log_unknown)
         wsi_win32_log_fse(WSI_WIN32_FSE_NOTE_STATE_UNKNOWN, chain,
                           "GetFullscreenState", (int32_t)fs_hr,
                           "the state cannot be read, presenting anyway",
                           VK_SUCCESS);

      if (fse_present.clear_acquired)
         chain->fse_acquired = false;

      if (!fse_present.ok) {
         wsi_win32_log_fse(
            was_acquired ? WSI_WIN32_FSE_NOTE_MODE_LOST_BEFORE_PRESENT :
               WSI_WIN32_FSE_NOTE_MODE_LOST_NOT_ACQUIRED, chain,
            was_acquired ? "GetFullscreenState returned FALSE" :
               "the swapchain does not hold exclusive full-screen", 0,
            "the frame is not presented and the image is returned to idle",
            VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT);
         wsi_win32_shim_set_image_idle(chain, image);
         return VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT;
      }
   }

   /* 这一帧拷进哪一张由 DXGI 的当前后备缓冲序号定，与 Vulkan 图像序号无关。
    * 序号另存一份：帧记录写的是拷贝之前的取值。 */
   WSI_T450_RESET();
   const uint32_t backbuffer_index = chain->dxgi11->GetCurrentBackBufferIndex();
   ID3D11Texture2D *back_buffer = NULL;
   HRESULT hr = chain->dxgi11->GetBuffer(backbuffer_index,
                                        IID_PPV_ARGS(&back_buffer));
   if (FAILED(hr) || !back_buffer) {
      wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_BACK_BUFFER, hr);
      chain->status = VK_ERROR_OUT_OF_DATE_KHR;
      return chain->status;
   }
   WSI_T450_MARK(WSI_WIN32_T450_GETBUF);
   /* 拷贝与完成标记在同一次持锁里提交：即时上下文由所有链共用。有栅栏时标记是
    * 一个逐次加一的值（Signal），等的时候按它登记事件，一次呈现一次内核等待；没有
    * 栅栏时退回事件查询的 End。两种标记都供这张图像下次被取走之前确认拷贝读完。
    * 值只在锁里加，栅栏的完成值只会往前走到某个已提交拷贝的位置。 */
   if (t450_on) {
      /* 取锁的等待单独记一段：链路里每一步都在锁内，锁外的排队时间不该算到
       * CopyResource 或同步令牌上。 */
      const uint64_t lock_begin_ns = os_time_get_nano();

      wsi_win32_ctx_lock(chain->ctx);
      const uint64_t lock_end_ns = os_time_get_nano();

      wsi_win32_t450_add(&chain->t450[WSI_WIN32_T450_LOCK],
                         (lock_end_ns - lock_begin_ns) / 1000);
      t450_mark = lock_end_ns;
   } else {
      wsi_win32_ctx_lock(chain->ctx);
   }
   chain->ctx->context->CopyResource(back_buffer, image->d3d11.texture);
   back_buffer->Release();
   WSI_T450_MARK(WSI_WIN32_T450_COPYRES);
   if (wsi_win32_copy_wait_uses_fence(chain, image)) {
      image->d3d11.fence_value = ++chain->ctx->fence_value;
      chain->ctx->context4->Signal(chain->ctx->fence, image->d3d11.fence_value);
      image->d3d11.copy_pending = true;
   } else if (image->d3d11.copy_done) {
      chain->ctx->context->End(image->d3d11.copy_done);
      image->d3d11.copy_pending = true;
   }
   WSI_T450_MARK(WSI_WIN32_T450_TOKEN);
   wsi_win32_ctx_unlock(chain->ctx);
   /* 放锁的时间不算进下一段 */
   WSI_T450_RESET();

   /* 交帧前等拷贝：MESA_VK_WSI_DEBUG=copysync 的诊断开关，与
    * FIFO_LATEST_READY 的正常路径共用这一个等待点。开关用来在开发板上对照
    * "等拷贝完成再 Present1"之后回退是否消失（dwm 是不是读到了没写完的后备
    * 缓冲）；FIFO_LATEST_READY 靠它让 DXGI 看到的每个请求都已就绪。两处都不
    * 在即时上下文的锁里：wsi_win32_wait_copy_done 每轮只持锁查一次。 */
   if ((WSI_DEBUG & WSI_DEBUG_COPYSYNC) ||
       chain->present.sync.wait_copy_before_present) {
      const VkResult copy_result =
         wsi_win32_wait_copy_done(chain, image, OS_TIMEOUT_INFINITE);

      if (copy_result != VK_SUCCESS) {
         chain->status = copy_result;
         wsi_win32_shim_set_image_idle(chain, image);
         return copy_result;
      }
      if (WSI_DEBUG & WSI_DEBUG_COPYSYNC)
         wsi_win32_log_copysync();
   }
   /* 这一段与上面那次等拷贝同属 copywait：正常（不打卡 copysync）时它是 0 */
   WSI_T450_MARK(WSI_WIN32_T450_COPYWAIT);

   WSI_T450_RESET();
   if (chain->surface->visual && chain->surface->current_swapchain != chain) {
      chain->surface->visual->SetContent(chain->dxgi11);
      wsi->dxgi.dcomp->Commit();
      chain->surface->current_swapchain = chain;
   }
   WSI_T450_MARK(WSI_WIN32_T450_DCOMP);

   /* 呈现模式定这一帧怎么交：FIFO、FIFO_RELAXED 等垂直同步，IMMEDIATE 与
    * MAILBOX 立刻交。节奏与撕裂标志取链上按模式缓存的值（建链时定、逐帧换模式
    * 时重算）。组合交换链建的时候 Flags 不带
    * DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING（至多带帧延迟等待对象标志），所以不能
    * 传 DXGI_PRESENT_ALLOW_TEARING，否则 Present1 返回 DXGI_ERROR_INVALID_CALL。 */
   const struct wsi_win32_present_sync sync = chain->present.sync;
   const UINT sync_interval = (UINT)sync.sync_interval;
   const UINT present_flags = sync.allow_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0;
   DXGI_PRESENT_PARAMETERS params = { 0, NULL };

   /* Present1 在内部刷新并使用 D3D11 即时上下文 [推断]，同样在链的即时上下文的
    * 锁里调；不能移出锁外，否则与其它链并发使用即时上下文。建成的合成链都带帧
    * 延迟等待对象，取锁之前已经限过流，Present1 在这里只做一次不阻塞的入列；建链
    * 退回不带标志的链（只在等待对象建不出时）呈现队列已满时仍可能在这里阻塞到有
    * 空位（FIFO 下约一个刷新周期），这段时间其它链的拷贝与查询跟着等。 */
   image->state = WSI_IMAGE_QUEUED;

   /* 置位可能早于记账（Present1 返回之前这一帧已经离开 DXGI 队列），所以
    * 限流的链的键在呈现之前取好，呈现失败时退回。这一块也是没开呈现等待的限流
    * 链唯一的 presented 来源，少了它限流形同虚设。没有未完成帧时记下最近进展
    * 的时刻：停滞判定从这一帧入列开始算，不能拿上一次进展的旧时刻立即判。 */
   uint32_t latency_key = 0;
   uint64_t present_now = 0;
   if (chain->latency_throttle) {
      present_now = os_time_get_nano();
      mtx_lock(&chain->present_progress_mutex);
      const bool idle =
         wsi_win32_latency_outstanding(&chain->latency) == 0;
      latency_key = wsi_win32_latency_present(&chain->latency);
      if (idle)
         chain->last_progress_ns = present_now;
      mtx_unlock(&chain->present_progress_mutex);
   }

   if (t450_on) {
      const uint64_t lock_begin_ns = os_time_get_nano();

      wsi_win32_ctx_lock(chain->ctx);
      const uint64_t lock_end_ns = os_time_get_nano();

      wsi_win32_t450_add(&chain->t450[WSI_WIN32_T450_LOCK],
                         (lock_end_ns - lock_begin_ns) / 1000);
      t450_mark = lock_end_ns;
   } else {
      wsi_win32_ctx_lock(chain->ctx);
   }
   /* 应用给的 HDR 元数据在 Present1 之前交给 DXGI（规范：下一次呈现时生效）。
    * dirty 先清：失败不重试，避免每帧重复同一行日志。 */
   if (chain->hdr_metadata_dirty) {
      chain->hdr_metadata_dirty = false;
      wsi_win32_apply_hdr_metadata(chain);
   }
   WSI_T450_MARK(WSI_WIN32_T450_HDR);
   /* 帧记录里的 present_us 只量 Present1 这一次调用，不含转交元数据。 */
   const bool log_frames = (WSI_DEBUG & WSI_DEBUG_FRAMES) != 0;
   const uint64_t present_start_ns = log_frames ? os_time_get_nano() : 0;

   WSI_T450_RESET();
   hr = chain->dxgi11->Present1(sync_interval, present_flags, &params);
   WSI_T450_MARK(WSI_WIN32_T450_PRESENT1);
   const uint64_t present_us = log_frames ?
      (os_time_get_nano() - present_start_ns) / 1000 : 0;

   /* 判定通过之后、Present1 之前丢掉独占时 DXGI 返回 INVALID_CALL（开发板实测
    * 0x887A0001）。窗口链再取一次全屏状态：为假时按 MODE_LOST 处理，不记
    * chain->status，并在私有上下文上 ClearState 加 Flush，不让这一帧的拷贝留到
    * 下一次 ResizeBuffers 之后。 */
   bool fse_mode_lost = false;
   if (chain->fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW &&
       (int32_t)hr == (int32_t)DXGI_ERROR_INVALID_CALL) {
      BOOL fullscreen = FALSE;
      const HRESULT fs_hr = chain->dxgi11->GetFullscreenState(&fullscreen, NULL);

      if (SUCCEEDED(fs_hr) && !fullscreen) {
         fse_mode_lost = true;
         if (chain->ctx != NULL && chain->ctx->context != NULL) {
            chain->ctx->context->ClearState();
            chain->ctx->context->Flush();
         }
      }
   }

   /* FRAME_STATS 链的键是这一帧的 GetLastPresentCount（与帧统计的 PresentCount
    * 同一坐标）。在释放即时上下文的锁之前取，失败时这一帧不入列。 */
   uint32_t stats_key = 0;
   bool stats_key_ok = false;
   int32_t stats_hr = 0;
   if (chain->base.present_wait_enabled && SUCCEEDED(hr) &&
       chain->pwait_source == WSI_WIN32_PWAIT_SOURCE_FRAME_STATS) {
      UINT count = 0;

      stats_hr = (int32_t)chain->dxgi11->GetLastPresentCount(&count);
      /* 0 是“还没有成功的呈现”的取值，不能当键：按它退环会把这一帧过早判为
       * 完成。没有键时这一帧不入列，等待由停滞放行收尾。 */
      stats_key = (uint32_t)count;
      stats_key_ok = SUCCEEDED(stats_hr) && count != 0;
   }

   /* 帧记录的其余字段在同一次持锁里取：两项计数都反映调用 Present1 之后的值。
    * 取不到时记为没有，帧序核对按"不判"处理。 */
   WSI_T450_RESET();
   struct wsi_win32_frame_order_input frame = { 0 };
   if (log_frames) {
      UINT last_present_count = 0;
      DXGI_FRAME_STATISTICS frame_stats = {};

      frame.valid = true;
      frame.backbuffer = backbuffer_index;
      frame.buffer_count = chain->dxgi11_buffer_count;
      frame.present_hr = (int32_t)hr;
      frame.present_count_ok =
         SUCCEEDED(chain->dxgi11->GetLastPresentCount(&last_present_count));
      frame.present_count = (uint32_t)last_present_count;
      frame.stats_ok =
         SUCCEEDED(chain->dxgi11->GetFrameStatistics(&frame_stats));
      frame.stats_present_count = frame_stats.PresentCount;
      frame.stats_present_refresh_count = frame_stats.PresentRefreshCount;
      frame.stats_sync_refresh_count = frame_stats.SyncRefreshCount;
   }
   WSI_T450_MARK(WSI_WIN32_T450_FRAMELOG);
   wsi_win32_ctx_unlock(chain->ctx);
   WSI_T450_RESET();

   /* 帧记录与帧序：这一帧的一行，以及（判定值不是正常与第一帧时）另加一行
    * 原因。上一帧的 Present1 失败不在这里判，由帧序核对按"重新开始"处理。 */
   if (log_frames) {
      const uint32_t frame_seq = ++chain->frame_seq;

      wsi_win32_log_frame(chain, frame_seq, image_index, backbuffer_index,
                          image->d3d11.copy_wait_us, present_us, hr, &frame);

      const enum wsi_win32_frame_order order =
         wsi_win32_frame_order_judge(&chain->last_frame, &frame);

      if (order != WSI_WIN32_FRAME_ORDER_NORMAL &&
          order != WSI_WIN32_FRAME_ORDER_FIRST) {
         const uint32_t times = ++chain->frame_order_counts[order];

         if (wsi_win32_frame_order_log(times))
            wsi_win32_log_frame_order(chain, frame_seq, &chain->last_frame,
                                      &frame, order, times);
      }

      chain->last_frame = frame;
   }

   /* 返回码分三类：设备移除与重置、显存不足、其它失败（其它失败写一行原因）。
    * DXGI_STATUS_OCCLUDED 当成功。判定在纯函数里，单测直接传入。 */
   result = wsi_win32_present_result_for_hr((int32_t)hr);
   if (fse_mode_lost) {
      chain->fse_acquired = false;
      wsi_win32_log_fse(WSI_WIN32_FSE_NOTE_MODE_LOST_AFTER_PRESENT, chain,
                        "Present1 returned DXGI_ERROR_INVALID_CALL and "
                        "GetFullscreenState returned FALSE",
                        (int32_t)hr,
                        "Present1 0x887a0001 after the pre-present check passed, "
                        "the frame is not presented and the image is returned to "
                        "idle",
                        VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT);
      result = VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT;
   } else if (result == VK_ERROR_OUT_OF_HOST_MEMORY) {
      wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_PRESENT, hr);
   }

   /* 入列与记账：成功的呈现（含 OCCLUDED）把标识、键与入列时刻压进呈现环，
    * 失败的退回键、不入列。带标识的帧与不带标识的帧都计入 presented，
    * 限流的链在同一次持锁里再退回一次，收掉已经完成的这一帧。没开呈现等待的
    * 限流链只记账、不入列：环一直为空，completed 与 last_pushed 恒为 0（等待
    * 入口在这种链上的结局见 wsi_win32_pwait_off_outcome）。 */
   if (chain->base.present_wait_enabled || chain->latency_throttle) {
      mtx_lock(&chain->present_progress_mutex);

      if (chain->latency_throttle) {
         if (result == VK_SUCCESS) {
            if (chain->base.present_wait_enabled && present_id != 0) {
               wsi_win32_pwait_ring_push(&chain->ring, present_id, latency_key,
                                         present_now);
               if (present_id > chain->last_pushed)
                  chain->last_pushed = present_id;
            }

            const uint64_t done = wsi_win32_pwait_ring_retire(
               &chain->ring, chain->latency.retired);
            if (done > chain->completed)
               chain->completed = done;
         } else {
            wsi_win32_latency_unpresent(&chain->latency);
         }
      } else if (result == VK_SUCCESS) {
         const uint64_t now = os_time_get_nano();
         const bool idle =
            wsi_win32_latency_outstanding(&chain->latency) == 0;

         wsi_win32_latency_present(&chain->latency);
         if (idle)
            chain->last_progress_ns = now;

         if (present_id != 0 && stats_key_ok) {
            wsi_win32_pwait_ring_push(&chain->ring, present_id, stats_key, now);
            if (present_id > chain->last_pushed)
               chain->last_pushed = present_id;
         }
      }

      u_cnd_monotonic_broadcast(&chain->present_progress_cond);
      mtx_unlock(&chain->present_progress_mutex);

      if (chain->base.present_wait_enabled && present_id != 0 &&
          !stats_key_ok &&
          chain->pwait_source == WSI_WIN32_PWAIT_SOURCE_FRAME_STATS &&
          result == VK_SUCCESS)
         wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_STATS, chain,
                             "GetLastPresentCount", present_id, 0, 0, 0,
                             stats_hr);
   }

   /* 窗口改尺寸：链还能用（DWM 拉伸上屏），按 Vulkan 规定返回 VK_SUBOPTIMAL_KHR
    * 让应用重建；窗口已销毁时返回 VK_ERROR_OUT_OF_DATE_KHR。硬错误优先。 */
   if (result == VK_SUCCESS)
      result = wsi_win32_present_extent(chain);

   /* 硬错误留在链上，后面的取图像也跟着失败；SUBOPTIMAL 与全屏独占丢失只作为
    * 这一帧的结果，不能留在链上（丢失后应用可以再取得独占，取图像不因此失败）。 */
   if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR &&
       result != VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)
      chain->status = result;

   /* 这一帧的 total 与每 WSI_WIN32_T450_EMIT_EVERY 帧一次的快照：放在呈现调用
    * 的最后、图像放回空闲之前，快照这一行自己的 fprintf 不计进任何一段。 */
   if (t450_on) {
      char at_text[16];

      wsi_win32_t450_add(&chain->t450[WSI_WIN32_T450_TOTAL],
                         (os_time_get_nano() - t450_begin) / 1000);
      chain->t450_frames++;
      if (chain->t450_frames % WSI_WIN32_T450_EMIT_EVERY == 0) {
         snprintf(at_text, sizeof(at_text), "%u",
                  (unsigned)chain->t450_frames);
         wsi_win32_t450_emit(chain, at_text);
      }
   }

   wsi_win32_shim_set_image_idle(chain, image);

   return result;
}
