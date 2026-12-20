/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ShaderCache.cpp --
 *    D11-OPT：WDDM 2.2 的运行时着色器
 *    缓存会话入口，以及 panfrost 的私有缓存钩子。
 *
 *    能力类型 155 返回 RequestRuntimeShaderCache = TRUE 之后，运行时创建缓存会话
 *    并把它设为当前会话。四个入口：
 *      - CalcPrivateShaderCacheSessionSize：私有区只存运行时的会话句柄
 *        （D3DWDDM2_2DDI_HRTCACHESESSION），Set 与 Destroy 都要用它调
 *        AddRef / Release；
 *      - CreateShaderCacheSession：把运行时给的句柄存进私有区；
 *      - SetShaderCacheSession：把会话设为当前会话（NULL = 清空），换掉的旧
 *        会话 Release、新的 AddRef（UmdPolicy.h 的 ShaderCacheSetCurrent）；
 *      - DestroyShaderCacheSession：销毁的会话正是当前会话时 Release 并清空。
 *    设备销毁时由 DestroyDevice 调 ShaderCacheReleaseForDevice 收尾。
 *
 *    AddRef 的时机是"设为当前会话"而不是"创建"：运行时保证会话对象活到
 *    DestroyShaderCacheSession，私有区里的句柄在此之前一直有效；AddRef 延长的是
 *    运行时缓存的寿命，驱动只在把它作为当前会话使用期间需要。同一个会话重复
 *    设置不再加引用（否则换掉时只放一次，引用会泄漏）。2.2 的早期构建号没有
 *    AddRef / Release 两项回调，为空时只改记录。
 *
 *    缓存内容：设为当前会话时把取值、存值两个钩子与设备指针填进本设备的
 *    panfrost 屏（panfrost_screen_set_shader_cache_hooks；每个设备一个屏，钩子
 *    按屏登记，同进程的多个设备互不覆盖），panfrost 编译着色器时先用钩子取值、
 *    编译后用钩子存值。换会话、会话清空、设备销毁时先清掉本屏的钩子（等正在
 *    进行的回调结束）再动会话的引用，此后按新会话重设或不缓存，与没有运行时
 *    缓存之前的行为相同。取值回调的第二次调用失败、存值回调失败都只写
 *    限频日志，不影响编译与绘制。
 * 文档：D11-OPT-CACHE
 */

#include "Device.h"
#include "Debug.h"
#include "State.h"
#include "UmdPolicy.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
/* panfrost 的私有入口。panfrost 的 C 头没有 extern "C"，这里只声明用到的函数
 * 与回调类型（写法同 D3D9Resource.cpp 的 panfrost_resource_offer 一族）。 */
struct pipe_screen;

extern "C" void panfrost_screen_set_shader_cache_hooks(
   struct pipe_screen *pscreen, void *context,
   bool (*get)(void *context, const uint8_t *key, size_t key_len, void **data,
               size_t *size),
   bool (*put)(void *context, const uint8_t *key, size_t key_len,
               const void *data, size_t size));
#endif

/* 私有区：只存运行时的会话句柄。句柄在 Create 时给出，Set 与 Destroy 都要用
 * 它调 AddRef / Release，所以存下来；会话对象本身归运行时，驱动不释放。 */
struct ShaderCacheSessionPrivate {
   D3DWDDM2_2DDI_HRTCACHESESSION hRT;
};

/* 会话事件的关键行：前 3 次全打，之后每 1024 次一行（d3d10umd_log_slot；
 * 计数器竞争无害）。行首是入口名，后面写会话句柄与引用动作。 */
static void
SessionLog(unsigned *counter, const char *entry, const char *fmt, ...)
{
   if (!d3d10umd_log_slot(counter))
      return;

   char args[224];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(args, sizeof args, fmt, ap);
   va_end(ap);
   DebugPrintf("%s #%u: %s\n", entry, *counter, args);
}

/* 运行时回调的适配：UmdPolicy.h 的纯逻辑只认 void* 与 context，这里把设备指针
 * 当 context，转成 2.2 核心层回调的类型。回调为空（2.2 的早期构建号没有这两
 * 项）时不调用。 */
static void
CallAddRef(void *context, void *rt_session)
{
   Device *pDevice = (Device *)context;

   if (pDevice->pfnShaderCacheAddRefCb != NULL)
      pDevice->pfnShaderCacheAddRefCb(
         MAKE_D3DWDDM2_2DDI_HRTCACHESESSION(rt_session));
}

static void
CallRelease(void *context, void *rt_session)
{
   Device *pDevice = (Device *)context;

   if (pDevice->pfnShaderCacheReleaseCb != NULL)
      pDevice->pfnShaderCacheReleaseCb(
         MAKE_D3DWDDM2_2DDI_HRTCACHESESSION(rt_session));
}

static d3d10umd_policy::ShaderCacheCallbacks
CallbacksFor(Device *pDevice)
{
   d3d10umd_policy::ShaderCacheCallbacks callbacks;

   callbacks.addref = CallAddRef;
   callbacks.release = CallRelease;
   callbacks.context = pDevice;
   return callbacks;
}

/* 私有区里的运行时会话句柄。私有区为空时返回 NULL：运行时按
 * CalcPrivateShaderCacheSessionSize 的大小分配，不该给空；给了就按没有会话
 * 处理，调用点写一行原因。 */
static void *
RuntimeSessionOf(D3DWDDM2_2DDI_HCACHESESSION hCacheSession)
{
   if (hCacheSession.pDrvPrivate == NULL)
      return NULL;
   return ((ShaderCacheSessionPrivate *)hCacheSession.pDrvPrivate)->hRT.handle;
}

#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
/* panfrost 的缓存键是 20 字节的 SHA1（panfrost 的
 * panfrost_shader_cache_compute_key），pPrecomputedHash 是 16 字节的结构
 * （D3DWDDM2_2DDI_SHADERCACHE_HASH），取键的前 16 字节。微软文档只要求它是
 * 用于查找的哈希值，唯一标识由 pKey 承担。 */
static D3DWDDM2_2DDI_SHADERCACHE_HASH
PrecomputedHashOf(const uint8_t *key)
{
   D3DWDDM2_2DDI_SHADERCACHE_HASH hash;

   memset(&hash, 0, sizeof hash);
   memcpy(hash.Hash, key, sizeof hash.Hash);
   return hash;
}

/* 取值：运行时缓存里没有这个键、或回调回错时返回 false，panfrost 重新编译。
 * 第一次调用只取长度（pValue 为空、长度为 0），第二次取值；运行时在缓冲区太
 * 小时返回失败，按不命中处理。 */
static bool
PanfrostCacheGet(void *context, const uint8_t *key, size_t key_len, void **data,
                 size_t *size)
{
   static unsigned log_cnt = 0;
   Device *pDevice = (Device *)context;

   if (pDevice->shader_cache.current == NULL ||
       pDevice->pfnShaderCacheGetValueCb == NULL)
      return false;

   D3DWDDM2_2DDI_SHADERCACHE_HASH hash = PrecomputedHashOf(key);
   D3DWDDM2_2DDI_HRTCACHESESSION session =
      MAKE_D3DWDDM2_2DDI_HRTCACHESESSION(pDevice->shader_cache.current);

   SIZE_T value_len = 0;
   HRESULT hr = pDevice->pfnShaderCacheGetValueCb(session, &hash, key, key_len,
                                                  NULL, &value_len);
   if (FAILED(hr) || value_len == 0) {
      SessionLog(&log_cnt, "ShaderCacheGet",
                 "object=runtime cache session=%p key=%zu bytes: no value "
                 "(hr=0x%08lx, len=%zu); the shader is compiled again",
                 pDevice->shader_cache.current, key_len, (unsigned long)hr,
                 (size_t)value_len);
      return false;
   }

   void *value = malloc(value_len);
   if (value == NULL) {
      SessionLog(&log_cnt, "ShaderCacheGet",
                 "object=value buffer=%zu bytes: out of memory; the shader is "
                 "compiled again", (size_t)value_len);
      return false;
   }

   hr = pDevice->pfnShaderCacheGetValueCb(session, &hash, key, key_len, value,
                                          &value_len);
   if (FAILED(hr) || value_len == 0) {
      SessionLog(&log_cnt, "ShaderCacheGet",
                 "object=runtime cache session=%p key=%zu bytes: the second "
                 "call failed (hr=0x%08lx, len=%zu); the shader is compiled "
                 "again", pDevice->shader_cache.current, key_len,
                 (unsigned long)hr, (size_t)value_len);
      free(value);
      return false;
   }

   *data = value;
   *size = value_len;
   return true;
}

/* 存值：运行时缓存写失败只写限频日志，编译结果仍然使用。 */
static bool
PanfrostCachePut(void *context, const uint8_t *key, size_t key_len,
                 const void *data, size_t size)
{
   static unsigned log_cnt = 0;
   Device *pDevice = (Device *)context;

   if (pDevice->shader_cache.current == NULL ||
       pDevice->pfnShaderCacheStoreValueCb == NULL)
      return false;

   D3DWDDM2_2DDI_SHADERCACHE_HASH hash = PrecomputedHashOf(key);
   D3DWDDM2_2DDI_HRTCACHESESSION session =
      MAKE_D3DWDDM2_2DDI_HRTCACHESESSION(pDevice->shader_cache.current);

   HRESULT hr = pDevice->pfnShaderCacheStoreValueCb(session, &hash, key, key_len,
                                                    data, size);
   if (FAILED(hr)) {
      SessionLog(&log_cnt, "ShaderCachePut",
                 "object=runtime cache session=%p key=%zu bytes value=%zu "
                 "bytes: the store callback failed (hr=0x%08lx); the compiled "
                 "shader is still used", pDevice->shader_cache.current, key_len,
                 size, (unsigned long)hr);
      return false;
   }

   return true;
}
#endif /* D3D10UMD_HAVE_PANFROST_OFFER */

/* 换当前会话之前先清本设备的屏的钩子。panfrost 在持本屏钩子的锁期间调取值、
 * 存值回调，清除要等正在进行的回调结束（pan_disk_cache.c），之后才放掉旧会话
 * 的引用：别的线程上正在编译的着色器不会拿着已放掉的会话调运行时回调。 */
static void
DetachPanfrostHooks(Device *pDevice)
{
#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   if (pDevice->screen != NULL)
      panfrost_screen_set_shader_cache_hooks(pDevice->screen, NULL, NULL, NULL);
#else
   (void)pDevice;
#endif
}

/* 把钩子与当前会话对齐：有会话、且运行时给了取值回调时填钩子，否则清掉。
 * 取值回调为空（2.2 的早期构建号）时缓存没有意义，按不缓存处理。钩子只设在
 * 本设备自己的屏上（每个设备一个屏，panfrost 按屏登记），不影响同进程的
 * 别的设备。 */
static void
UpdatePanfrostHooks(Device *pDevice)
{
#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   if (pDevice->screen == NULL)
      return;

   if (pDevice->shader_cache.current != NULL &&
       pDevice->pfnShaderCacheGetValueCb != NULL &&
       pDevice->pfnShaderCacheStoreValueCb != NULL) {
      panfrost_screen_set_shader_cache_hooks(pDevice->screen, pDevice,
                                             PanfrostCacheGet, PanfrostCachePut);
   } else {
      panfrost_screen_set_shader_cache_hooks(pDevice->screen, NULL, NULL, NULL);
   }
#else
   (void)pDevice;
#endif
}

SIZE_T APIENTRY
CalcPrivateShaderCacheSessionSizeWddm2_2(D3D10DDI_HDEVICE hDevice)
{
   LOG_ENTRYPOINT();

   (void)hDevice;
   return sizeof(ShaderCacheSessionPrivate);
}

void APIENTRY
CreateShaderCacheSessionWddm2_2(
   D3D10DDI_HDEVICE hDevice, D3DWDDM2_2DDI_HCACHESESSION hCacheSession,
   D3DWDDM2_2DDI_HRTCACHESESSION hRTCacheSession)
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;

   (void)hDevice;
   if (hCacheSession.pDrvPrivate == NULL) {
      SessionLog(&log_cnt, "CreateShaderCacheSession",
                 "REJECT session=%p has no private area (size %u bytes): "
                 "rtSession=%p is not recorded",
                 hCacheSession.pDrvPrivate,
                 (unsigned)sizeof(ShaderCacheSessionPrivate),
                 hRTCacheSession.handle);
      return;
   }

   ShaderCacheSessionPrivate *pSession =
      (ShaderCacheSessionPrivate *)hCacheSession.pDrvPrivate;
   pSession->hRT = hRTCacheSession;
   SessionLog(&log_cnt, "CreateShaderCacheSession",
              "session=%p rtSession=%p recorded", hCacheSession.pDrvPrivate,
              hRTCacheSession.handle);
}

void APIENTRY
SetShaderCacheSessionWddm2_2(D3D10DDI_HDEVICE hDevice,
                             D3DWDDM2_2DDI_HCACHESESSION hCacheSession)
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   Device *pDevice = CastDevice(hDevice);
   d3d10umd_policy::ShaderCacheCallbacks callbacks = CallbacksFor(pDevice);
   void *previous = pDevice->shader_cache.current;

   /* 句柄为空（私有区为空）是运行时清空当前会话。私有区在、但里面没有运行时
    * 会话句柄，说明这个会话建的时候没记录成功（见 CreateShaderCacheSession）：
    * 写一行原因，当前会话不变。 */
   if (hCacheSession.pDrvPrivate != NULL &&
       RuntimeSessionOf(hCacheSession) == NULL) {
      SessionLog(&log_cnt, "SetShaderCacheSession",
                 "REJECT session=%p has a private area (size %u bytes) but no "
                 "runtime session handle: the current session %p is kept",
                 hCacheSession.pDrvPrivate,
                 (unsigned)sizeof(ShaderCacheSessionPrivate), previous);
      return;
   }

   void *rt_session = RuntimeSessionOf(hCacheSession);

   DetachPanfrostHooks(pDevice);
   d3d10umd_policy::ShaderCacheSetCurrent(&pDevice->shader_cache, rt_session,
                                          &callbacks);
   UpdatePanfrostHooks(pDevice);
   SessionLog(&log_cnt, "SetShaderCacheSession",
              "session=%p rtSession=%p current %p -> %p (%s; addRef=%s "
              "release=%s; panfrost cache hooks=%s)", hCacheSession.pDrvPrivate,
              rt_session, previous, pDevice->shader_cache.current,
              previous == pDevice->shader_cache.current ? "unchanged"
                                                        : "changed",
              pDevice->pfnShaderCacheAddRefCb ? "available" : "missing",
              pDevice->pfnShaderCacheReleaseCb ? "available" : "missing",
              pDevice->shader_cache.current != NULL &&
                    pDevice->pfnShaderCacheGetValueCb != NULL &&
                    pDevice->pfnShaderCacheStoreValueCb != NULL
                 ? "set"
                 : "cleared");
}

void APIENTRY
DestroyShaderCacheSessionWddm2_2(D3D10DDI_HDEVICE hDevice,
                                 D3DWDDM2_2DDI_HCACHESESSION hCacheSession)
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   Device *pDevice = CastDevice(hDevice);
   void *rt_session = RuntimeSessionOf(hCacheSession);
   d3d10umd_policy::ShaderCacheCallbacks callbacks = CallbacksFor(pDevice);
   const bool was_current =
      rt_session != NULL && pDevice->shader_cache.current == rt_session;

   DetachPanfrostHooks(pDevice);
   d3d10umd_policy::ShaderCacheForgetSession(&pDevice->shader_cache,
                                             rt_session, &callbacks);
   UpdatePanfrostHooks(pDevice);
   SessionLog(&log_cnt, "DestroyShaderCacheSession",
              "session=%p rtSession=%p (%s; release=%s)",
              hCacheSession.pDrvPrivate, rt_session,
              was_current ? "was the current session, released"
                          : "not the current session, nothing to release",
              pDevice->pfnShaderCacheReleaseCb ? "available" : "missing");
}

/* 设备销毁时调用：运行时可能不单独调 SetShaderCacheSession(NULL)，当前会话的
 * 引用要在这里放掉，panfrost 的钩子也要清掉。 */
void
ShaderCacheReleaseForDevice(Device *pDevice)
{
   /* 先清钩子再放会话的引用（DetachPanfrostHooks 的说明）；清除只作用于本设备
    * 的屏。 */
   DetachPanfrostHooks(pDevice);
   if (pDevice->shader_cache.current == NULL)
      return;

   d3d10umd_policy::ShaderCacheCallbacks callbacks = CallbacksFor(pDevice);
   void *previous = pDevice->shader_cache.current;

   d3d10umd_policy::ShaderCacheSetCurrent(&pDevice->shader_cache, NULL,
                                          &callbacks);
   DebugPrintf("%s: released the current runtime shader cache session %p "
               "(release callback %s)\n", __func__, previous,
               pDevice->pfnShaderCacheReleaseCb ? "available" : "missing");
}
