/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D11 互操作同步状态（rusticl_d3d11.c 的 rusticl_d3d11_sync_* 与 rusticl_d3d11_fence_*）的
 * 主机单测。
 *
 * 先用假 COM 对象测 sync_init 的失败分支（不要 WARP），再在 WARP 设备上建真实的 D3D11 设备、
 * acquire 栅栏与几个 release 栅栏，调 rusticl_d3d11.c 的同步函数。另外的 WARP 设备按 NT 句柄
 * 打开这些栅栏，代替 CL 一侧：读 acquire 栅栏的完成值，或在自己的立即上下文上推 release
 * 栅栏的点。各项：
 *   - 失败分支的引用：acquire 栅栏取不到 NT 句柄时退回事件查询，4 代上下文与栅栏的引用都
 *     放掉，sync_destroy 之后设备与立即上下文的引用回到初值。
 *   - 设备源取 LUID：以 CL_D3D11_DEVICE_KHR 为源与以 DXGI 适配器为源取到的 LUID 相同
 *     （IID_IDXGIDevice 写错时设备源恒失败）。
 *   - acquire：rusticl_d3d11_sync_signal 之前立即上下文里排着一次清屏、之后本线程不再调
 *     D3D11，栅栏仍要在 2 秒内到点。信号若留在立即上下文的命令缓冲里，CL 一侧在 GPU 上等
 *     这一点、应用在 CL 一侧阻塞时两侧互等。
 *   - release：rusticl_d3d11_sync_wait 排在对端推点之前（CL 一侧的信号可能尚未提交），
 *     D3D11 在这一点之后的命令要等到对端推点才完成，对端推点之后 2 秒内完成。
 *   - release 之后紧接着 acquire：D3D11 先排 Wait(release) 与 Signal(acquire)，对端此后才
 *     推 release 的点。对端的信号要被收下，acquire 的点要在对端推点之后才到。
 *   - 两个队列交错 release：两个 release 栅栏各由一台对端设备代替一个 CL 队列。两队列的点
 *     交错分配，各自从 1 起单调；A 的对端一直不推点（A 的 release 被卡住）时，B 的对端推的
 *     点照样被收下、照样到点；D3D11 在 A 的点之后的命令等到 A 到点才完成。
 *   - CPU 等 acquire 栅栏：rusticl_d3d11_fence_cpu_wait 在已到的点上立即返回；在未到的点上
 *     等到另一线程稍后 Signal 才返回。
 *   - 并发取点：4 个线程同时持锁在一个栅栏上取点，点不重复、不跳号；退点只退最后一点；
 *     各栅栏的计数互不相干。
 *   - 诊断读数（release 的日志行用）：rusticl_d3d11_fence_completed 不取锁读到的完成值与对端
 *     看到的一致、空栅栏回 0；rusticl_d3d11_now_ms 与本测试按同一换算读的性能计数器一致。
 * 另写两行诊断，只打印，不判：不经本实现、直接 Signal 不 Flush 时栅栏是否到点；同一栅栏
 * 先发 5 再发 3 时完成值是多少。
 *
 * 机器上没有 WARP 或运行时不支持共享栅栏时，假对象一项照判，其余跳过；假对象一项通过时回
 * 77（meson 记为跳过）。
 * 文档：CMP-FEAT-D3D11
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 本文件里的 IID 用 initguid.h 定义。rusticl_d3d11.c 也这样定义，定义带 DECLSPEC_SELECTANY，
 * 链接时只留一份 */
#include <initguid.h>
#include <d3d11.h>
#include <d3d11_4.h>

#include "rusticl_d3d11.h"

#define SKIP_EXIT 77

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

/* 一台 WARP 设备与它的 4 代立即上下文 */
struct warp {
   ID3D11Device *device;
   ID3D11Device5 *device5;
   ID3D11DeviceContext *context;
   ID3D11DeviceContext4 *context4;
};

static int
warp_create(struct warp *w)
{
   HRESULT hr;

   memset(w, 0, sizeof(*w));
   hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0,
                          D3D11_SDK_VERSION, &w->device, NULL, &w->context);
   if (FAILED(hr)) {
      printf("SKIP: D3D11CreateDevice(WARP) failed hr=0x%08lx\n", (unsigned long)hr);
      return -1;
   }

   hr = w->device->lpVtbl->QueryInterface(w->device, &IID_ID3D11Device5,
                                          (void **)&w->device5);
   if (FAILED(hr)) {
      printf("SKIP: WARP device has no ID3D11Device5 hr=0x%08lx\n", (unsigned long)hr);
      return -1;
   }

   hr = w->context->lpVtbl->QueryInterface(w->context, &IID_ID3D11DeviceContext4,
                                           (void **)&w->context4);
   if (FAILED(hr)) {
      printf("SKIP: WARP context has no ID3D11DeviceContext4 hr=0x%08lx\n",
             (unsigned long)hr);
      return -1;
   }

   return 0;
}

static void
warp_destroy(struct warp *w)
{
   if (w->context4 != NULL)
      w->context4->lpVtbl->Release(w->context4);
   if (w->context != NULL)
      w->context->lpVtbl->Release(w->context);
   if (w->device5 != NULL)
      w->device5->lpVtbl->Release(w->device5);
   if (w->device != NULL)
      w->device->lpVtbl->Release(w->device);
}

/* 在立即上下文里排一条不冲刷的命令：清一张 64×64 渲染目标。模拟应用在 acquire 之前写
 * 纹理、自己不 Flush */
static void
queue_clear(struct warp *w, ID3D11Texture2D **tex, ID3D11RenderTargetView **rtv)
{
   D3D11_TEXTURE2D_DESC desc;
   static const float color[4] = {0.25f, 0.5f, 0.75f, 1.0f};
   HRESULT hr;

   memset(&desc, 0, sizeof(desc));
   desc.Width = 64;
   desc.Height = 64;
   desc.MipLevels = 1;
   desc.ArraySize = 1;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.Usage = D3D11_USAGE_DEFAULT;
   desc.BindFlags = D3D11_BIND_RENDER_TARGET;

   *tex = NULL;
   *rtv = NULL;
   hr = w->device->lpVtbl->CreateTexture2D(w->device, &desc, NULL, tex);
   CHECK(SUCCEEDED(hr), "CreateTexture2D hr=0x%08lx", (unsigned long)hr);
   if (FAILED(hr))
      return;

   hr = w->device->lpVtbl->CreateRenderTargetView(w->device, (ID3D11Resource *)*tex,
                                                  NULL, rtv);
   CHECK(SUCCEEDED(hr), "CreateRenderTargetView hr=0x%08lx", (unsigned long)hr);
   if (FAILED(hr))
      return;

   w->context->lpVtbl->ClearRenderTargetView(w->context, *rtv, color);
}

/* 在 timeout_ms 内轮询栅栏的完成值是否到 point；本函数不调任何 D3D11 上下文的方法 */
static int
fence_reaches(ID3D11Fence *fence, uint64_t point, unsigned timeout_ms)
{
   for (unsigned waited = 0; waited <= timeout_ms; waited += 5) {
      if (fence->lpVtbl->GetCompletedValue(fence) >= point)
         return 1;
      Sleep(5);
   }
   return 0;
}

/* 在 timeout_ms 内轮询事件查询是否完成。GetData 带 D3D11_ASYNC_GETDATA_DONOTFLUSH，
 * 轮询本身不替被测代码冲刷 */
static int
query_done(struct warp *w, ID3D11Query *query, unsigned timeout_ms)
{
   for (unsigned waited = 0; waited <= timeout_ms; waited += 5) {
      HRESULT hr = w->context->lpVtbl->GetData(w->context, (ID3D11Asynchronous *)query,
                                               NULL, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
      if (hr == S_OK)
         return 1;
      Sleep(5);
   }
   return 0;
}

/* 设备源取 LUID：rusticl_d3d11_adapter_luid 以 CL_D3D11_DEVICE_KHR 为源时经
 * QueryInterface(IID_IDXGIDevice) 问出适配器。结果要与直接以该适配器为源
 * （CL_D3D11_DXGI_ADAPTER_KHR）取到的相同。IID 写错时 QueryInterface 回
 * E_NOINTERFACE，设备源恒失败 */
static void
test_device_source_luid(struct warp *w)
{
   IDXGIDevice *dxgi_device = NULL;
   IDXGIAdapter *adapter = NULL;
   uint8_t from_device[8], from_adapter[8];
   const char *reason;
   HRESULT hr;

   memset(from_device, 0, sizeof(from_device));
   memset(from_adapter, 0xff, sizeof(from_adapter));

   reason = rusticl_d3d11_adapter_luid(RUSTICL_D3D11_SOURCE_DEVICE, w->device, from_device);
   CHECK(reason == NULL, "rusticl_d3d11_adapter_luid(CL_D3D11_DEVICE_KHR, WARP) failed: %s",
         reason != NULL ? reason : "");

   hr = w->device->lpVtbl->QueryInterface(w->device, &IID_IDXGIDevice, (void **)&dxgi_device);
   CHECK(SUCCEEDED(hr), "test's own QueryInterface(IDXGIDevice) hr=0x%08lx",
         (unsigned long)hr);
   if (FAILED(hr))
      return;

   hr = dxgi_device->lpVtbl->GetAdapter(dxgi_device, &adapter);
   dxgi_device->lpVtbl->Release(dxgi_device);
   CHECK(SUCCEEDED(hr), "IDXGIDevice::GetAdapter hr=0x%08lx", (unsigned long)hr);
   if (FAILED(hr))
      return;

   reason = rusticl_d3d11_adapter_luid(RUSTICL_D3D11_SOURCE_DXGI_ADAPTER, adapter,
                                       from_adapter);
   adapter->lpVtbl->Release(adapter);
   CHECK(reason == NULL, "rusticl_d3d11_adapter_luid(CL_D3D11_DXGI_ADAPTER_KHR) failed: %s",
         reason != NULL ? reason : "");
   CHECK(memcmp(from_device, from_adapter, sizeof(from_device)) == 0,
         "LUID from the device source differs from the adapter source");
}

/* 资源是不是上下文的设备建的：在 WARP 设备 a 上建一张纹理，a 判同一台、b 判另一台；
 * 交 a 的 5 代接口（应用可以把任一代接口交给 CL_CONTEXT_D3D11_DEVICE_KHR）同样判同一台。
 * 判定前后两台设备与纹理的引用计数不变 */
static void
test_resource_device(struct warp *a, struct warp *b)
{
   D3D11_TEXTURE2D_DESC desc;
   ID3D11Texture2D *tex = NULL;
   const char *reason;
   HRESULT hr;

   memset(&desc, 0, sizeof(desc));
   desc.Width = 16;
   desc.Height = 16;
   desc.MipLevels = 1;
   desc.ArraySize = 1;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.Usage = D3D11_USAGE_DEFAULT;
   desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

   hr = a->device->lpVtbl->CreateTexture2D(a->device, &desc, NULL, &tex);
   CHECK(SUCCEEDED(hr) && tex != NULL, "CreateTexture2D for the device check hr=0x%08lx",
         (unsigned long)hr);
   if (FAILED(hr) || tex == NULL)
      return;

   /* AddRef 再 Release 读出当前计数 */
   a->device->lpVtbl->AddRef(a->device);
   ULONG a_refs = a->device->lpVtbl->Release(a->device);
   b->device->lpVtbl->AddRef(b->device);
   ULONG b_refs = b->device->lpVtbl->Release(b->device);
   tex->lpVtbl->AddRef(tex);
   ULONG tex_refs = tex->lpVtbl->Release(tex);

   reason = rusticl_d3d11_check_resource_device(tex, a->device);
   CHECK(reason == NULL, "texture of device a rejected for device a: %s",
         reason != NULL ? reason : "");
   reason = rusticl_d3d11_check_resource_device(tex, a->device5);
   CHECK(reason == NULL, "texture of device a rejected for the ID3D11Device5 of device a: %s",
         reason != NULL ? reason : "");
   reason = rusticl_d3d11_check_resource_device(tex, b->device);
   CHECK(reason != NULL, "texture of device a accepted for device b");
   CHECK(rusticl_d3d11_check_resource_device(NULL, a->device) != NULL, "NULL resource accepted");
   CHECK(rusticl_d3d11_check_resource_device(tex, NULL) != NULL, "NULL device accepted");

   a->device->lpVtbl->AddRef(a->device);
   CHECK(a->device->lpVtbl->Release(a->device) == a_refs, "device a reference count changed");
   b->device->lpVtbl->AddRef(b->device);
   CHECK(b->device->lpVtbl->Release(b->device) == b_refs, "device b reference count changed");
   tex->lpVtbl->AddRef(tex);
   CHECK(tex->lpVtbl->Release(tex) == tex_refs, "texture reference count changed");

   tex->lpVtbl->Release(tex);
}

/* ---- 假 COM 对象：sync_init 的失败分支 ---------------------------------------------
 *
 * 真设备上建栅栏与取句柄不会失败，失败分支只能用假对象走到。假设备（按 ID3D11Device5 的
 * vtable 填，ID3D11Device 的槽位是它的前缀）、假立即上下文、假 4 代上下文与假栅栏各带一个
 * 引用计数；只填 sync_init 与 sync_destroy 会调的槽位，别的槽位为空，被调到就崩，单测随即
 * 失败。假栅栏的 CreateSharedHandle 回 E_ACCESSDENIED。 */

struct fake_obj {
   void *vtbl;
   LONG refs;
};

#define FAKE_REFS(T)                                                           \
   static ULONG STDMETHODCALLTYPE T##_fake_addref(T *self)                     \
   {                                                                           \
      return (ULONG)++((struct fake_obj *)self)->refs;                         \
   }                                                                           \
   static ULONG STDMETHODCALLTYPE T##_fake_release(T *self)                    \
   {                                                                           \
      return (ULONG)--((struct fake_obj *)self)->refs;                         \
   }

FAKE_REFS(ID3D11Device5)
FAKE_REFS(ID3D11DeviceContext)
FAKE_REFS(ID3D11DeviceContext4)
FAKE_REFS(ID3D11Fence)

static ID3D11Device5Vtbl fake_device_vtbl;
static ID3D11DeviceContextVtbl fake_context_vtbl;
static ID3D11DeviceContext4Vtbl fake_context4_vtbl;
static ID3D11FenceVtbl fake_fence_vtbl;
static struct fake_obj fake_device = {&fake_device_vtbl, 0};
static struct fake_obj fake_context = {&fake_context_vtbl, 0};
static struct fake_obj fake_context4 = {&fake_context4_vtbl, 0};
static struct fake_obj fake_fence = {&fake_fence_vtbl, 0};
static int fake_fences_created;

static HRESULT STDMETHODCALLTYPE
fake_device_qi(ID3D11Device5 *self, REFIID riid, void **out)
{
   if (IsEqualIID(riid, &IID_ID3D11Device5) || IsEqualIID(riid, &IID_ID3D11Device)) {
      ((struct fake_obj *)self)->refs++;
      *out = self;
      return S_OK;
   }
   *out = NULL;
   return E_NOINTERFACE;
}

static void STDMETHODCALLTYPE
fake_device_get_context(ID3D11Device5 *self, ID3D11DeviceContext **out)
{
   (void)self;
   /* COM 约定：交出的接口带一份引用 */
   fake_context.refs++;
   *out = (ID3D11DeviceContext *)&fake_context;
}

static HRESULT STDMETHODCALLTYPE
fake_device_create_fence(ID3D11Device5 *self, UINT64 initial, D3D11_FENCE_FLAG flags,
                         REFIID riid, void **out)
{
   (void)self;
   (void)initial;
   (void)flags;
   (void)riid;
   fake_fences_created++;
   fake_fence.refs++;
   *out = &fake_fence;
   return S_OK;
}

static HRESULT STDMETHODCALLTYPE
fake_context_qi(ID3D11DeviceContext *self, REFIID riid, void **out)
{
   (void)self;
   if (IsEqualIID(riid, &IID_ID3D11DeviceContext4)) {
      fake_context4.refs++;
      *out = &fake_context4;
      return S_OK;
   }
   *out = NULL;
   return E_NOINTERFACE;
}

static HRESULT STDMETHODCALLTYPE
fake_fence_create_shared_handle(ID3D11Fence *self, const SECURITY_ATTRIBUTES *attributes,
                                DWORD access, LPCWSTR name, HANDLE *out)
{
   (void)self;
   (void)attributes;
   (void)access;
   (void)name;
   *out = NULL;
   return E_ACCESSDENIED;
}

/* release 日志行用的两个只读函数：空栅栏的完成值回 0；rusticl_d3d11_now_ms 与本测试按同一
 * 换算（计数 x 1000 / 频率，clinterop 的 NowMs 也是这样）读的两次 QueryPerformanceCounter
 * 前后夹住它，驱动日志与测试程序的时刻因此可以直接比先后。不要 WARP */
static void
test_diag_helpers(void)
{
   LARGE_INTEGER freq, c0, c1;
   double t0, t, t1;

   CHECK(rusticl_d3d11_fence_completed(NULL) == 0, "rusticl_d3d11_fence_completed(NULL) is not 0");
   QueryPerformanceFrequency(&freq);
   QueryPerformanceCounter(&c0);
   t = rusticl_d3d11_now_ms();
   QueryPerformanceCounter(&c1);
   t0 = (double)c0.QuadPart * 1000.0 / (double)freq.QuadPart;
   t1 = (double)c1.QuadPart * 1000.0 / (double)freq.QuadPart;
   CHECK(t0 <= t && t <= t1,
         "rusticl_d3d11_now_ms returned %.6f ms, not between the test's own readings %.6f and "
         "%.6f ms on the same clock",
         t, t0, t1);
}

/* acquire 栅栏取不到 NT 句柄时 sync_init 退回事件查询：此时已取的 4 代上下文与栅栏引用都要
 * 放掉，只留事件查询要用的立即上下文与设备各一份；sync_destroy 之后全部回到初值。4 代上下文
 * 的引用漏放时，应用的立即上下文永远不会被销毁 */
static void
test_init_fallback_refs(void)
{
   struct rusticl_d3d11_sync *sync = NULL;
   void *nt_handle = (void *)1;
   const char *reason = NULL;
   uint32_t hresult = 0;
   int rc;

   fake_device_vtbl.QueryInterface = fake_device_qi;
   fake_device_vtbl.AddRef = ID3D11Device5_fake_addref;
   fake_device_vtbl.Release = ID3D11Device5_fake_release;
   fake_device_vtbl.GetImmediateContext = fake_device_get_context;
   fake_device_vtbl.CreateFence = fake_device_create_fence;
   fake_context_vtbl.QueryInterface = fake_context_qi;
   fake_context_vtbl.AddRef = ID3D11DeviceContext_fake_addref;
   fake_context_vtbl.Release = ID3D11DeviceContext_fake_release;
   fake_context4_vtbl.AddRef = ID3D11DeviceContext4_fake_addref;
   fake_context4_vtbl.Release = ID3D11DeviceContext4_fake_release;
   fake_fence_vtbl.AddRef = ID3D11Fence_fake_addref;
   fake_fence_vtbl.Release = ID3D11Fence_fake_release;
   fake_fence_vtbl.CreateSharedHandle = fake_fence_create_shared_handle;

   /* 应用自己持有的那一份 */
   fake_device.refs = 1;
   fake_context.refs = 1;
   fake_context4.refs = 0;
   fake_fence.refs = 0;
   fake_fences_created = 0;

   rc = rusticl_d3d11_sync_init(&fake_device, &sync, &nt_handle, &reason, &hresult);
   CHECK(rc == 0 && sync != NULL, "fake sync_init rc=%d", rc);
   CHECK(nt_handle == NULL, "fake sync_init handed out a handle on the fallback path");
   CHECK(fake_fences_created == 1, "fake sync_init created %d fence(s), expected 1",
         fake_fences_created);
   CHECK(reason != NULL && strcmp(reason, "ID3D11Fence::CreateSharedHandle failed") == 0,
         "fake sync_init fallback reason: %s", reason != NULL ? reason : "(none)");
   CHECK(hresult == (uint32_t)E_ACCESSDENIED, "fake sync_init hresult=0x%08x", hresult);
   CHECK(fake_context4.refs == 0,
         "after the fallback the ID3D11DeviceContext4 holds %ld reference(s) taken by "
         "sync_init, expected 0",
         (long)fake_context4.refs);
   CHECK(fake_fence.refs == 0, "after the fallback the fence holds %ld reference(s), expected 0",
         (long)fake_fence.refs);
   /* 事件查询要用的立即上下文与设备各一份 */
   CHECK(fake_context.refs == 2, "immediate context refs=%ld after the fallback, expected 2",
         (long)fake_context.refs);
   CHECK(fake_device.refs == 2, "device refs=%ld after the fallback, expected 2",
         (long)fake_device.refs);

   rusticl_d3d11_sync_destroy(sync);
   CHECK(fake_context4.refs == 0 && fake_context.refs == 1 && fake_device.refs == 1 &&
            fake_fence.refs == 0,
         "after sync_destroy: context4=%ld context=%ld device=%ld fence=%ld, expected 0 1 1 0",
         (long)fake_context4.refs, (long)fake_context.refs, (long)fake_device.refs,
         (long)fake_fence.refs);
}

/* ---- 假 COM 对象结束 ---- */

/* 对端按 NT 句柄打开本实现的一个栅栏，代替 CL 一侧导入
 * [SDK: um/d3d11_4.h 的 ID3D11Device5::OpenSharedFence] */
static ID3D11Fence *
peer_open(struct warp *peer, void *nt_handle)
{
   ID3D11Fence *fence = NULL;
   HRESULT hr = peer->device5->lpVtbl->OpenSharedFence(peer->device5, (HANDLE)nt_handle,
                                                       &IID_ID3D11Fence, (void **)&fence);

   rusticl_d3d11_close_handle((uint64_t)(uintptr_t)nt_handle);
   CHECK(SUCCEEDED(hr) && fence != NULL, "OpenSharedFence hr=0x%08lx", (unsigned long)hr);
   return SUCCEEDED(hr) ? fence : NULL;
}

/* 一个 CL 队列的 release 栅栏：本实现一侧的栅栏与对端打开的同一个栅栏 */
struct release_fence {
   struct rusticl_d3d11_fence *fence;
   ID3D11Fence *peer;
};

/* 持锁建一个 release 栅栏，对端随即打开它 */
static int
release_create(struct rusticl_d3d11_sync *sync, struct warp *peer, struct release_fence *rf)
{
   void *nt_handle = NULL;
   uint32_t hresult = 0;
   const char *reason;

   rf->fence = NULL;
   rf->peer = NULL;
   rusticl_d3d11_sync_lock(sync);
   reason = rusticl_d3d11_sync_create_release_fence(sync, &rf->fence, &nt_handle, &hresult);
   rusticl_d3d11_sync_unlock(sync);
   CHECK(reason == NULL && rf->fence != NULL && nt_handle != NULL,
         "rusticl_d3d11_sync_create_release_fence: %s hr=0x%08x",
         reason != NULL ? reason : "(no reason)", hresult);
   if (reason != NULL)
      return -1;

   rf->peer = peer_open(peer, nt_handle);
   return rf->peer != NULL ? 0 : -1;
}

static void
release_destroy(struct release_fence *rf)
{
   if (rf->peer != NULL)
      rf->peer->lpVtbl->Release(rf->peer);
   /* 单测里每个点都已推到，毁时不等 */
   CHECK(rusticl_d3d11_fence_destroy(rf->fence, 0) == 0,
         "rusticl_d3d11_fence_destroy: the last point was not reached");
}

/* 持锁在 rf 上取点并排 D3D11 的 Wait，与 release 入口的次序相同 */
static uint64_t
release_point_and_wait(struct rusticl_d3d11_sync *sync, struct release_fence *rf)
{
   uint64_t point = 0;
   uint32_t hresult = 0;
   const char *reason;
   int rc;

   rusticl_d3d11_sync_lock(sync);
   reason = rusticl_d3d11_fence_take_point(rf->fence, &point);
   CHECK(reason == NULL, "take release point: %s", reason != NULL ? reason : "");
   rc = rusticl_d3d11_sync_wait(sync, rf->fence, point, &hresult);
   CHECK(rc == 0, "rusticl_d3d11_sync_wait(%llu) rc=%d hr=0x%08x", (unsigned long long)point,
         rc, hresult);
   rusticl_d3d11_sync_unlock(sync);
   return point;
}

/* 对端代替 CL 队列在 GPU 上推点 */
static void
peer_signal(struct warp *peer, ID3D11Fence *fence, uint64_t point, const char *what)
{
   HRESULT hr = peer->context4->lpVtbl->Signal(peer->context4, fence, point);

   CHECK(SUCCEEDED(hr), "%s: the CL side signal of point %llu was refused hr=0x%08lx", what,
         (unsigned long long)point, (unsigned long)hr);
   peer->context->lpVtbl->Flush(peer->context);
}

/* release 之后紧接着 acquire，CL 一侧的信号晚于 D3D11 的 Signal 排进去：应用 release 点
 * N、随即 acquire，D3D11 的立即上下文先排 Wait(release, N)、再排 Signal(acquire, M)，CL
 * 队列工作线程此后才发 release 的点 N（这里由对端代替）。对端的信号要被系统收下，D3D11 的
 * Signal 要在对端推点之后才到。两个方向共用一个栅栏时，对端发的 N 小于已排进去的 M，被系统
 * 拒绝，D3D11 永远等在 N 上 */
static void
test_release_then_acquire(struct rusticl_d3d11_sync *sync, struct warp *peer,
                          ID3D11Fence *peer_acquire, struct release_fence *rf)
{
   uint64_t release_point, acquire_point = 0;
   uint32_t hresult = 0;
   const char *reason;
   int rc;

   release_point = release_point_and_wait(sync, rf);

   rusticl_d3d11_sync_lock(sync);
   reason = rusticl_d3d11_fence_take_point(rusticl_d3d11_sync_acquire_fence(sync),
                                           &acquire_point);
   CHECK(reason == NULL, "take acquire point: %s", reason != NULL ? reason : "");
   rc = rusticl_d3d11_sync_signal(sync, acquire_point, &hresult);
   CHECK(rc == 0, "rusticl_d3d11_sync_signal(%llu) rc=%d hr=0x%08x",
         (unsigned long long)acquire_point, rc, hresult);
   rusticl_d3d11_sync_unlock(sync);

   CHECK(!fence_reaches(peer_acquire, acquire_point, 200),
         "release then acquire: the acquire point %llu was reached before the CL side "
         "signalled the release point %llu",
         (unsigned long long)acquire_point, (unsigned long long)release_point);

   peer_signal(peer, rf->peer, release_point, "release then acquire");

   CHECK(fence_reaches(peer_acquire, acquire_point, 2000),
         "release then acquire: the acquire point %llu was not reached within 2000 ms after "
         "the CL side signalled release point %llu (acquire completed=%llu)",
         (unsigned long long)acquire_point, (unsigned long long)release_point,
         (unsigned long long)peer_acquire->lpVtbl->GetCompletedValue(peer_acquire));
}

/* 两个 CL 队列交错 release。每个队列一个 release 栅栏，各由一台对端设备代替：peer_a 是队列
 * A，peer_b 是队列 B。点交错分配：A1、B1、A2、B2，每次都排 D3D11 的 Wait。
 *
 * A 的 release 被卡住（例如等待表里有一个应用还没置位的用户事件），peer_a 先不推点。B 的
 * 点要照样被系统收下、照样到点：队列 B 的完成不依赖队列 A。D3D11 在 A 的点之后的命令要等
 * A 到点才完成，A 推点之后完成。几个队列共用一个 release 栅栏时，B 的点大于 A 的点，B 要么
 * 先等 A（应用先 clFinish(B) 再置位用户事件时永远不返回），要么先于 A 推点（随后 A 的较小
 * 点被系统拒绝） */
static void
test_two_queues(struct rusticl_d3d11_sync *sync, struct warp *app, struct warp *peer_a,
                struct warp *peer_b)
{
   struct release_fence a, b;
   uint64_t pa[2], pb[2];
   ID3D11Query *query = NULL;
   D3D11_QUERY_DESC qdesc;
   HRESULT hr;

   if (release_create(sync, peer_a, &a) != 0 || release_create(sync, peer_b, &b) != 0)
      return;

   for (unsigned i = 0; i < 2; i++) {
      pa[i] = release_point_and_wait(sync, &a);
      pb[i] = release_point_and_wait(sync, &b);
   }
   CHECK(pa[0] == 1 && pa[1] == 2 && pb[0] == 1 && pb[1] == 2,
         "two queues: interleaved points A=%llu,%llu B=%llu,%llu, expected 1,2 on each fence",
         (unsigned long long)pa[0], (unsigned long long)pa[1], (unsigned long long)pb[0],
         (unsigned long long)pb[1]);

   memset(&qdesc, 0, sizeof(qdesc));
   qdesc.Query = D3D11_QUERY_EVENT;
   hr = app->device->lpVtbl->CreateQuery(app->device, &qdesc, &query);
   CHECK(SUCCEEDED(hr), "CreateQuery hr=0x%08lx", (unsigned long)hr);
   if (FAILED(hr))
      return;
   app->context->lpVtbl->End(app->context, (ID3D11Asynchronous *)query);
   app->context->lpVtbl->Flush(app->context);

   /* A 卡住，B 推自己的两点 */
   peer_signal(peer_b, b.peer, pb[0], "two queues, B while A is stuck");
   peer_signal(peer_b, b.peer, pb[1], "two queues, B while A is stuck");
   CHECK(fence_reaches(b.peer, pb[1], 2000),
         "two queues: queue B's release point %llu was not reached within 2000 ms while "
         "queue A was stuck (B completed=%llu)",
         (unsigned long long)pb[1], (unsigned long long)b.peer->lpVtbl->GetCompletedValue(b.peer));
   CHECK(a.peer->lpVtbl->GetCompletedValue(a.peer) == 0,
         "two queues: queue A's fence moved to %llu without its own signal",
         (unsigned long long)a.peer->lpVtbl->GetCompletedValue(a.peer));
   /* 诊断读数（release 的日志行用）：本实现一侧读到的完成值与对端打开的同一个栅栏一致，
    * 不取锁也读得到；A 还在 0、B 已到 2 */
   CHECK(rusticl_d3d11_fence_completed(a.fence) == 0 &&
            rusticl_d3d11_fence_completed(b.fence) == pb[1],
         "two queues: rusticl_d3d11_fence_completed read A=%llu B=%llu, expected 0 and %llu",
         (unsigned long long)rusticl_d3d11_fence_completed(a.fence),
         (unsigned long long)rusticl_d3d11_fence_completed(b.fence), (unsigned long long)pb[1]);
   CHECK(!query_done(app, query, 200),
         "two queues: D3D11 work after the waits finished before queue A signalled");

   /* A 到点后 D3D11 的后续命令完成 */
   peer_signal(peer_a, a.peer, pa[0], "two queues, A after B");
   peer_signal(peer_a, a.peer, pa[1], "two queues, A after B");
   CHECK(query_done(app, query, 2000),
         "two queues: D3D11 work after the waits did not finish within 2000 ms after queue A "
         "signalled (A completed=%llu)",
         (unsigned long long)a.peer->lpVtbl->GetCompletedValue(a.peer));
   CHECK(rusticl_d3d11_fence_completed(a.fence) == pa[1],
         "two queues: rusticl_d3d11_fence_completed read A=%llu after its signal, expected %llu",
         (unsigned long long)rusticl_d3d11_fence_completed(a.fence), (unsigned long long)pa[1]);

   /* 两个栅栏的最后一点都已到，接手条件成立 */
   rusticl_d3d11_sync_lock(sync);
   CHECK(rusticl_d3d11_fence_idle(a.fence) && rusticl_d3d11_fence_idle(b.fence),
         "two queues: a fence whose last point was reached is not idle");
   rusticl_d3d11_sync_unlock(sync);

   query->lpVtbl->Release(query);
   release_destroy(&a);
   release_destroy(&b);
}

/* 诊断：同一个共享栅栏上先发 5、再发 3，看运行时如何处理变小的值。只打印，不判：本实现
 * 的每个栅栏只有一个信号方、点按大小排进去，不依赖这一行为 */
static void
diag_fence_rewind(struct warp *w)
{
   ID3D11Fence *fence = NULL;
   HRESULT hr5, hr3;
   HRESULT hr = w->device5->lpVtbl->CreateFence(w->device5, 0, D3D11_FENCE_FLAG_SHARED,
                                                &IID_ID3D11Fence, (void **)&fence);

   if (FAILED(hr)) {
      printf("diag: rewind skipped, CreateFence hr=0x%08lx\n", (unsigned long)hr);
      return;
   }

   hr5 = w->context4->lpVtbl->Signal(w->context4, fence, 5);
   w->context->lpVtbl->Flush(w->context);
   fence_reaches(fence, 5, 2000);
   hr3 = w->context4->lpVtbl->Signal(w->context4, fence, 3);
   w->context->lpVtbl->Flush(w->context);
   Sleep(200);
   printf("diag: Signal(5) hr=0x%08lx then Signal(3) hr=0x%08lx, completed value %llu\n",
          (unsigned long)hr5, (unsigned long)hr3,
          (unsigned long long)fence->lpVtbl->GetCompletedValue(fence));
   fence->lpVtbl->Release(fence);
}

/* 并发取点：几个线程同时持锁在同一个 release 栅栏上取点，点不许重复、不许跳号 */
#define POINT_THREADS 4
#define POINTS_PER_THREAD 5000

struct point_worker {
   struct rusticl_d3d11_sync *sync;
   struct rusticl_d3d11_fence *fence;
   uint64_t points[POINTS_PER_THREAD];
   int failures;
};

static DWORD WINAPI
point_worker_main(void *arg)
{
   struct point_worker *wk = (struct point_worker *)arg;

   for (unsigned i = 0; i < POINTS_PER_THREAD; i++) {
      rusticl_d3d11_sync_lock(wk->sync);
      if (rusticl_d3d11_fence_take_point(wk->fence, &wk->points[i]) != NULL)
         wk->failures++;
      rusticl_d3d11_sync_unlock(wk->sync);
   }
   return 0;
}

static void
test_concurrent_points(struct warp *w)
{
   static struct point_worker workers[POINT_THREADS];
   static uint8_t seen[POINT_THREADS * POINTS_PER_THREAD + 1];
   const uint64_t total = POINT_THREADS * POINTS_PER_THREAD;
   HANDLE threads[POINT_THREADS];
   struct rusticl_d3d11_sync *sync = NULL;
   struct rusticl_d3d11_fence *release = NULL, *other = NULL;
   void *nt_handle = NULL;
   const char *reason = NULL;
   uint32_t hresult = 0;
   uint64_t point = 0;
   unsigned dup = 0, bad = 0;
   int rc;

   rc = rusticl_d3d11_sync_init(w->device, &sync, &nt_handle, &reason, &hresult);
   CHECK(rc == 0 && sync != NULL, "rusticl_d3d11_sync_init (points) rc=%d", rc);
   if (rc != 0 || sync == NULL)
      return;
   rusticl_d3d11_close_handle((uint64_t)(uintptr_t)nt_handle);

   rusticl_d3d11_sync_lock(sync);
   reason = rusticl_d3d11_sync_create_release_fence(sync, &release, &nt_handle, &hresult);
   CHECK(reason == NULL, "create release fence (points): %s", reason != NULL ? reason : "");
   rusticl_d3d11_close_handle((uint64_t)(uintptr_t)nt_handle);
   reason = rusticl_d3d11_sync_create_release_fence(sync, &other, &nt_handle, &hresult);
   CHECK(reason == NULL, "create second release fence (points): %s",
         reason != NULL ? reason : "");
   rusticl_d3d11_close_handle((uint64_t)(uintptr_t)nt_handle);
   rusticl_d3d11_sync_unlock(sync);
   if (release == NULL || other == NULL) {
      rusticl_d3d11_sync_destroy(sync);
      return;
   }

   memset(seen, 0, sizeof(seen));
   for (unsigned t = 0; t < POINT_THREADS; t++) {
      workers[t].sync = sync;
      workers[t].fence = release;
      workers[t].failures = 0;
      threads[t] = CreateThread(NULL, 0, point_worker_main, &workers[t], 0, NULL);
      CHECK(threads[t] != NULL, "CreateThread %u failed", t);
   }
   for (unsigned t = 0; t < POINT_THREADS; t++) {
      if (threads[t] != NULL) {
         WaitForSingleObject(threads[t], INFINITE);
         CloseHandle(threads[t]);
      }
   }

   for (unsigned t = 0; t < POINT_THREADS; t++) {
      CHECK(workers[t].failures == 0, "thread %u: take_point failed %d time(s)", t,
            workers[t].failures);
      for (unsigned i = 0; i < POINTS_PER_THREAD; i++) {
         uint64_t p = workers[t].points[i];
         if (p == 0 || p > total)
            bad++;
         else if (seen[p]++ != 0)
            dup++;
      }
   }
   CHECK(dup == 0 && bad == 0, "concurrent points: %u duplicate(s), %u out of range", dup,
         bad);

   rusticl_d3d11_sync_lock(sync);
   /* 退点：只退最后取的那一点，退后再取得到同一点；退别的点、退到别的栅栏上都不改计数 */
   reason = rusticl_d3d11_fence_take_point(release, &point);
   CHECK(reason == NULL && point == total + 1, "take after the threads: point=%llu",
         (unsigned long long)point);
   CHECK(rusticl_d3d11_fence_return_point(release, point - 1) == -1,
         "returning a point that is not the last one was accepted");
   CHECK(rusticl_d3d11_fence_return_point(other, point) == -1,
         "returning a point on a fence that did not hand it out was accepted");
   CHECK(rusticl_d3d11_fence_return_point(release, point) == 0,
         "returning the last point failed");
   reason = rusticl_d3d11_fence_take_point(release, &point);
   CHECK(reason == NULL && point == total + 1, "take after return: point=%llu",
         (unsigned long long)point);

   /* 各栅栏的计数互不相干：一个 release 栅栏取过之后，另一个与 acquire 栅栏的第一个点仍是 1 */
   reason = rusticl_d3d11_fence_take_point(other, &point);
   CHECK(reason == NULL && point == 1, "first point on the second release fence: point=%llu",
         (unsigned long long)point);
   reason = rusticl_d3d11_fence_take_point(rusticl_d3d11_sync_acquire_fence(sync), &point);
   CHECK(reason == NULL && point == 1, "first acquire point: point=%llu",
         (unsigned long long)point);
   /* 分配过的点没有信号方：不空闲，不许交给别的队列 */
   CHECK(!rusticl_d3d11_fence_idle(release), "a fence with unsignalled points is idle");
   rusticl_d3d11_sync_unlock(sync);

   /* 毁一个点没到的栅栏：等满超时后照样放引用，回 -1 */
   CHECK(rusticl_d3d11_fence_destroy(release, 10) == -1,
         "destroying a fence whose last point was not reached did not report the timeout");
   CHECK(rusticl_d3d11_fence_destroy(other, 10) == -1,
         "destroying the second fence did not report the timeout");
   rusticl_d3d11_sync_destroy(sync);
}

/* CPU 等 acquire 栅栏：另一个线程稍后持锁 Signal（代替应用线程上的 acquire），本线程用
 * rusticl_d3d11_fence_cpu_wait 等（代替 CL 侧导入失败的设备的队列工作线程） */
#define CPU_WAIT_DELAY_MS 300

struct delayed_signal {
   struct rusticl_d3d11_sync *sync;
   uint64_t point;
   int rc;
   uint32_t hresult;
};

static DWORD WINAPI
delayed_signal_main(void *arg)
{
   struct delayed_signal *ds = (struct delayed_signal *)arg;

   Sleep(CPU_WAIT_DELAY_MS);
   rusticl_d3d11_sync_lock(ds->sync);
   ds->rc = rusticl_d3d11_sync_signal(ds->sync, ds->point, &ds->hresult);
   rusticl_d3d11_sync_unlock(ds->sync);
   return 0;
}

static void
test_acquire_cpu_wait(struct rusticl_d3d11_sync *sync, ID3D11Fence *peer_acquire)
{
   struct delayed_signal ds;
   uint32_t hresult = 0;
   const char *reason;
   void *fence;
   HANDLE thread;
   ULONGLONG start, elapsed;
   uint64_t reached;

   CHECK(rusticl_d3d11_fence_cpu_wait(NULL, 1, &hresult) != NULL,
         "rusticl_d3d11_fence_cpu_wait accepted a NULL fence");

   rusticl_d3d11_sync_lock(sync);
   fence = rusticl_d3d11_sync_acquire_fence_object(sync);
   rusticl_d3d11_sync_unlock(sync);
   CHECK(fence != NULL, "rusticl_d3d11_sync_acquire_fence_object returned NULL on the shared "
         "fence path");
   if (fence == NULL)
      return;

   /* 已到的点立即返回：不建事件、不等 */
   reached = peer_acquire->lpVtbl->GetCompletedValue(peer_acquire);
   start = GetTickCount64();
   reason = rusticl_d3d11_fence_cpu_wait(fence, reached, &hresult);
   elapsed = GetTickCount64() - start;
   CHECK(reason == NULL, "cpu wait on a reached point %llu: %s hr=0x%08x",
         (unsigned long long)reached, reason != NULL ? reason : "", hresult);
   CHECK(elapsed < 100, "cpu wait on a reached point took %llu ms",
         (unsigned long long)elapsed);

   /* 未到的点：取点后由另一线程稍后 Signal，本线程的等待要在 Signal 之后才返回 */
   memset(&ds, 0, sizeof(ds));
   ds.sync = sync;
   ds.rc = -1;
   rusticl_d3d11_sync_lock(sync);
   reason = rusticl_d3d11_fence_take_point(rusticl_d3d11_sync_acquire_fence(sync), &ds.point);
   rusticl_d3d11_sync_unlock(sync);
   CHECK(reason == NULL, "take acquire point (cpu wait): %s", reason != NULL ? reason : "");

   thread = CreateThread(NULL, 0, delayed_signal_main, &ds, 0, NULL);
   CHECK(thread != NULL, "CreateThread (cpu wait) failed");
   if (thread != NULL) {
      start = GetTickCount64();
      reason = rusticl_d3d11_fence_cpu_wait(fence, ds.point, &hresult);
      elapsed = GetTickCount64() - start;
      WaitForSingleObject(thread, INFINITE);
      CloseHandle(thread);

      CHECK(ds.rc == 0, "delayed rusticl_d3d11_sync_signal(%llu) rc=%d hr=0x%08x",
            (unsigned long long)ds.point, ds.rc, ds.hresult);
      CHECK(reason == NULL, "cpu wait on point %llu: %s hr=0x%08x",
            (unsigned long long)ds.point, reason != NULL ? reason : "", hresult);
      /* GetTickCount64 的粒度约 16 ms，下限留出余量 */
      CHECK(elapsed + 50 >= CPU_WAIT_DELAY_MS,
            "cpu wait on point %llu returned after %llu ms, before the delayed signal",
            (unsigned long long)ds.point, (unsigned long long)elapsed);
      CHECK(peer_acquire->lpVtbl->GetCompletedValue(peer_acquire) >= ds.point,
            "cpu wait returned but the peer sees completed=%llu < point %llu",
            (unsigned long long)peer_acquire->lpVtbl->GetCompletedValue(peer_acquire),
            (unsigned long long)ds.point);
   }

   rusticl_d3d11_release_object(fence);
}

int
main(void)
{
   struct warp app, peer, peer_b;
   struct rusticl_d3d11_sync *sync = NULL;
   void *nt_handle = NULL;
   const char *reason = NULL;
   uint32_t hresult = 0;
   ID3D11Fence *peer_acquire = NULL;
   struct release_fence release;
   ID3D11Query *query = NULL;
   ID3D11Texture2D *tex = NULL;
   ID3D11RenderTargetView *rtv = NULL;
   D3D11_QUERY_DESC qdesc;
   uint64_t point = 0;
   HRESULT hr;
   int rc;

   /* 不要 WARP 的两项先做，WARP 缺失时它们照判 */
   test_init_fallback_refs();
   test_diag_helpers();

   if (warp_create(&app) != 0 || warp_create(&peer) != 0 || warp_create(&peer_b) != 0)
      return failures != 0 ? 1 : SKIP_EXIT;

   test_device_source_luid(&app);
   test_resource_device(&app, &peer);

   rc = rusticl_d3d11_sync_init(app.device, &sync, &nt_handle, &reason, &hresult);
   CHECK(rc == 0 && sync != NULL, "rusticl_d3d11_sync_init rc=%d", rc);
   if (rc != 0 || sync == NULL)
      return 1;

   if (nt_handle == NULL) {
      printf("SKIP: WARP took the event query path: %s hr=0x%08x\n",
             reason != NULL ? reason : "(no reason)", hresult);
      rusticl_d3d11_sync_destroy(sync);
      return failures != 0 ? 1 : SKIP_EXIT;
   }

   peer_acquire = peer_open(&peer, nt_handle);
   if (peer_acquire == NULL || release_create(sync, &peer, &release) != 0)
      return 1;

   /* 诊断：不经本实现，另建一个共享栅栏，排一条清屏后直接 Signal、不 Flush，看运行时是否
    * 自行交出信号。只打印，不判：结论取决于 D3D11 运行时的版本 */
   {
      ID3D11Fence *raw = NULL, *raw_peer = NULL;
      ID3D11Texture2D *raw_tex = NULL;
      ID3D11RenderTargetView *raw_rtv = NULL;
      HANDLE raw_handle = NULL;

      hr = app.device5->lpVtbl->CreateFence(app.device5, 0, D3D11_FENCE_FLAG_SHARED,
                                            &IID_ID3D11Fence, (void **)&raw);
      if (SUCCEEDED(hr))
         hr = raw->lpVtbl->CreateSharedHandle(raw, NULL, GENERIC_ALL, NULL, &raw_handle);
      if (SUCCEEDED(hr))
         hr = peer.device5->lpVtbl->OpenSharedFence(peer.device5, raw_handle,
                                                    &IID_ID3D11Fence, (void **)&raw_peer);
      if (SUCCEEDED(hr)) {
         queue_clear(&app, &raw_tex, &raw_rtv);
         app.context4->lpVtbl->Signal(app.context4, raw, 1);
         printf("diag: Signal without Flush %s point 1 within 2000 ms\n",
                fence_reaches(raw_peer, 1, 2000) ? "reached" : "did NOT reach");
         /* 交出诊断排的命令，避免留到下面的用例里 */
         app.context->lpVtbl->Flush(app.context);
      } else {
         printf("diag: skipped, raw shared fence setup hr=0x%08lx\n", (unsigned long)hr);
      }

      if (raw_handle != NULL)
         CloseHandle(raw_handle);
      if (raw_rtv != NULL)
         raw_rtv->lpVtbl->Release(raw_rtv);
      if (raw_tex != NULL)
         raw_tex->lpVtbl->Release(raw_tex);
      if (raw_peer != NULL)
         raw_peer->lpVtbl->Release(raw_peer);
      if (raw != NULL)
         raw->lpVtbl->Release(raw);
   }

   /* acquire：先排一条清屏（不冲刷），再走本实现的 Signal。之后本线程不再调 D3D11 */
   queue_clear(&app, &tex, &rtv);
   rusticl_d3d11_sync_lock(sync);
   reason = rusticl_d3d11_fence_take_point(rusticl_d3d11_sync_acquire_fence(sync), &point);
   CHECK(reason == NULL && point == 1, "first acquire point: point=%llu",
         (unsigned long long)point);
   rc = rusticl_d3d11_sync_signal(sync, point, &hresult);
   rusticl_d3d11_sync_unlock(sync);
   CHECK(rc == 0, "rusticl_d3d11_sync_signal(1) rc=%d hr=0x%08x", rc, hresult);
   CHECK(fence_reaches(peer_acquire, 1, 2000),
         "acquire: fence did not reach point 1 within 2000 ms after "
         "rusticl_d3d11_sync_signal (completed=%llu); the signal stayed in the "
         "immediate context command buffer",
         (unsigned long long)peer_acquire->lpVtbl->GetCompletedValue(peer_acquire));

   /* 上下文里第二台 CL 设备导入 acquire 栅栏用的句柄另取一份：另一台设备打开后看到的是同一个
    * 栅栏（已到点 1） */
   {
      ID3D11Fence *second = NULL;
      void *second_handle = NULL;

      rusticl_d3d11_sync_lock(sync);
      reason = rusticl_d3d11_sync_acquire_handle(sync, &second_handle, &hresult);
      rusticl_d3d11_sync_unlock(sync);
      CHECK(reason == NULL && second_handle != NULL,
            "rusticl_d3d11_sync_acquire_handle: %s hr=0x%08x",
            reason != NULL ? reason : "(no reason)", hresult);
      if (second_handle != NULL)
         second = peer_open(&peer_b, second_handle);
      if (second != NULL) {
         CHECK(second->lpVtbl->GetCompletedValue(second) >= 1,
               "second acquire handle: completed=%llu, expected the same fence at point 1",
               (unsigned long long)second->lpVtbl->GetCompletedValue(second));
         second->lpVtbl->Release(second);
      }
   }

   /* release：本侧先排 Wait(1)（对端此时还没推点），再排一个事件查询并冲刷。对端推点之前
    * 查询不许完成，推点之后要完成 */
   memset(&qdesc, 0, sizeof(qdesc));
   qdesc.Query = D3D11_QUERY_EVENT;
   hr = app.device->lpVtbl->CreateQuery(app.device, &qdesc, &query);
   CHECK(SUCCEEDED(hr), "CreateQuery hr=0x%08lx", (unsigned long)hr);
   if (FAILED(hr))
      return 1;

   point = release_point_and_wait(sync, &release);
   CHECK(point == 1, "first release point: point=%llu", (unsigned long long)point);
   app.context->lpVtbl->End(app.context, (ID3D11Asynchronous *)query);
   app.context->lpVtbl->Flush(app.context);

   CHECK(!query_done(&app, query, 200),
         "release: D3D11 work after the wait finished before the peer signalled point 1");

   peer_signal(&peer, release.peer, 1, "release");

   CHECK(query_done(&app, query, 2000),
         "release: D3D11 work after the wait did not finish within 2000 ms after the "
         "peer signalled point 1 (completed=%llu)",
         (unsigned long long)release.peer->lpVtbl->GetCompletedValue(release.peer));

   test_release_then_acquire(sync, &peer, peer_acquire, &release);
   test_two_queues(sync, &app, &peer, &peer_b);
   test_acquire_cpu_wait(sync, peer_acquire);

   test_concurrent_points(&app);
   diag_fence_rewind(&peer);

   query->lpVtbl->Release(query);
   if (rtv != NULL)
      rtv->lpVtbl->Release(rtv);
   if (tex != NULL)
      tex->lpVtbl->Release(tex);
   release_destroy(&release);
   peer_acquire->lpVtbl->Release(peer_acquire);
   rusticl_d3d11_sync_destroy(sync);
   warp_destroy(&peer_b);
   warp_destroy(&peer);
   warp_destroy(&app);

   if (failures != 0) {
      printf("rusticl_d3d11_sync: %d failure(s)\n", failures);
      return 1;
   }

   printf("rusticl_d3d11_sync: all checks passed\n");
   return 0;
}
