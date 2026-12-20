/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D11 互操作拷贝式影子（rusticl_d3d11.c 的 rusticl_d3d11_copy_* 与
 * rusticl_d3d11_sync_init_context）的主机单测。
 *
 * 在 WARP 设备上建不带共享标志的应用资源（形状取 CTS d3d11 组的写法：MiscFlags = 0，
 * 缓冲用 DEFAULT 与 DYNAMIC），调 rusticl_d3d11.c 的拷贝函数，再用本文件自己的 STAGING
 * 读回核对。各项：
 *   - 只有立即上下文的同步状态：设备为空时拒绝；建好后能拷，销毁后设备的引用回到初值。
 *   - CPU 暂存，缓冲：4100 字节的 DEFAULT 与 DYNAMIC 缓冲，下载等于初值；改过的主机数据
 *     上传后应用缓冲读回相同。主机缓冲小一字节时拒绝；暂存对象调 GPU 影子的拷贝时拒绝。
 *   - CPU 暂存，二维：37×13、3 mip、2 层的 RGBA8 纹理取 {mip 1, 层 1}（18×6）；15×7 的 RG8
 *     纹理（行 30 字节，Map 的行距必有填充）。下载等于该子资源的初值，上传后只有该子资源
 *     变，其余子资源不变。
 *   - CPU 暂存，三维：9×5×4、2 mip 的 R16_UINT 纹理，mip 0 与 mip 1（4×2×2）各一遍，
 *     核对层距的重排。
 *   - GPU 影子：64×32、2 mip 的 RGBA8 纹理取 mip 1（32×16）。影子按 NT 句柄由
 *     ID3D11Device1::OpenSharedResource1 打开（代替 CL 一侧）。acquire 方向的拷贝后打开的
 *     纹理等于应用的子资源；在打开的纹理上写新数据，release 方向的拷贝后应用的 mip 1 等于
 *     新数据、mip 0 不变。影子对象不给主机缓冲大小，调 CPU 暂存的拷贝时拒绝。
 *   - 拷贝对象持应用资源一份引用，销毁后引用回到初值。
 * 另打印一行诊断，只打印，不判：规范对照表与线性导入的 41 个格式在 WARP 上各建一张 4×4
 * 影子，哪些格式被运行时拒绝（开发板的用户态驱动另有一套，以开发板日志为准）。
 *
 * 机器上没有 WARP 时回 77，meson 记为跳过。
 * 文档：CMP-FEAT-D3D11
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 本文件里的 IID 用 initguid.h 定义。rusticl_d3d11.c 也这样定义，定义带 DECLSPEC_SELECTANY，
 * 链接时只留一份 */
#include <initguid.h>
#include <d3d11.h>
#include <d3d11_1.h>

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

/* COM 对象当前的引用数：加一次再放一次，Release 回的就是原数 */
#define REFS(o) ((o)->lpVtbl->AddRef(o), (o)->lpVtbl->Release(o))

static ID3D11Device *device;
static ID3D11Device1 *device1;
static ID3D11DeviceContext *context;

/* 测试数据：按位置与种子算，相邻字节与不同种子都不同 */
static void
fill(uint8_t *p, size_t n, uint32_t seed)
{
   for (size_t i = 0; i < n; i++)
      p[i] = (uint8_t)(i * 131u + seed * 29u + (i >> 7) + 1u);
}

/* 本文件自己的读回：建一份同大小的 STAGING，整份拷过来再 Map，按行搬成紧排。
 * 不用被测的 rusticl_d3d11_copy_download，两边各写一遍 */
static int
read_back(ID3D11Resource *res, uint32_t dimension, UINT sub, DXGI_FORMAT format, uint32_t w,
          uint32_t h, uint32_t d, uint32_t bpe, uint8_t *out)
{
   ID3D11Resource *staging = NULL;
   D3D11_MAPPED_SUBRESOURCE mapped;
   HRESULT hr;

   if (dimension == RUSTICL_D3D11_DIMENSION_BUFFER) {
      D3D11_BUFFER_DESC desc = {0};
      desc.ByteWidth = w;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      hr = device->lpVtbl->CreateBuffer(device, &desc, NULL, (ID3D11Buffer **)&staging);
   } else if (dimension == RUSTICL_D3D11_DIMENSION_TEXTURE2D) {
      D3D11_TEXTURE2D_DESC desc = {0};
      desc.Width = w;
      desc.Height = h;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = format;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      hr = device->lpVtbl->CreateTexture2D(device, &desc, NULL, (ID3D11Texture2D **)&staging);
   } else {
      D3D11_TEXTURE3D_DESC desc = {0};
      desc.Width = w;
      desc.Height = h;
      desc.Depth = d;
      desc.MipLevels = 1;
      desc.Format = format;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      hr = device->lpVtbl->CreateTexture3D(device, &desc, NULL, (ID3D11Texture3D **)&staging);
   }
   CHECK(SUCCEEDED(hr) && staging != NULL, "read back STAGING hr=0x%08lx", (unsigned long)hr);
   if (FAILED(hr) || staging == NULL)
      return -1;

   context->lpVtbl->CopySubresourceRegion(context, staging, 0, 0, 0, 0, res, sub, NULL);
   hr = context->lpVtbl->Map(context, staging, 0, D3D11_MAP_READ, 0, &mapped);
   CHECK(SUCCEEDED(hr), "read back Map hr=0x%08lx", (unsigned long)hr);
   if (FAILED(hr)) {
      staging->lpVtbl->Release(staging);
      return -1;
   }

   if (dimension == RUSTICL_D3D11_DIMENSION_BUFFER) {
      memcpy(out, mapped.pData, w);
   } else {
      size_t row = (size_t)w * bpe;
      for (uint32_t z = 0; z < d; z++)
         for (uint32_t y = 0; y < h; y++)
            memcpy(out + ((size_t)z * h + y) * row,
                   (const uint8_t *)mapped.pData + (size_t)z * mapped.DepthPitch +
                      (size_t)y * mapped.RowPitch,
                   row);
   }

   context->lpVtbl->Unmap(context, staging, 0);
   staging->lpVtbl->Release(staging);
   return 0;
}

/* 只有立即上下文的同步状态：UserSync 路径上的拷贝用它 */
static struct rusticl_d3d11_sync *
test_sync_init(ULONG *device_refs)
{
   struct rusticl_d3d11_sync *sync = (struct rusticl_d3d11_sync *)(uintptr_t)1;
   const char *reason = NULL;

   CHECK(rusticl_d3d11_sync_init_context(NULL, &sync, &reason) == -1 && sync == NULL &&
            reason != NULL,
         "NULL device accepted");

   *device_refs = REFS(device);
   reason = "unset";
   CHECK(rusticl_d3d11_sync_init_context(device, &sync, &reason) == 0 && sync != NULL &&
            reason == NULL,
         "sync_init_context failed: %s", reason != NULL ? reason : "no reason");
   return sync;
}

/* CPU 暂存，缓冲。CTS 的缓冲组：DEFAULT（不带 CPU 访问）与 DYNAMIC（CPU 写） */
static void
test_buffer(struct rusticl_d3d11_sync *sync, D3D11_USAGE usage, UINT cpu_access)
{
   enum { SIZE = 4100 };
   static uint8_t init[SIZE], host[SIZE], back[SIZE];
   D3D11_BUFFER_DESC desc = {0};
   D3D11_SUBRESOURCE_DATA data = {init, 0, 0};
   ID3D11Buffer *buffer = NULL;
   struct rusticl_d3d11_resource_info info;
   struct rusticl_d3d11_subresource_geom geom;
   struct rusticl_d3d11_copy *copy = NULL;
   uint32_t hresult = 0;
   HRESULT hr;

   fill(init, SIZE, 1 + (uint32_t)usage);
   desc.ByteWidth = SIZE;
   desc.Usage = usage;
   desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
   desc.CPUAccessFlags = cpu_access;
   hr = device->lpVtbl->CreateBuffer(device, &desc, &data, &buffer);
   CHECK(SUCCEEDED(hr), "usage %u CreateBuffer hr=0x%08lx", (unsigned)usage, (unsigned long)hr);
   if (FAILED(hr))
      return;

   CHECK(rusticl_d3d11_resource_desc(buffer, &info) == NULL, "buffer resource_desc");
   CHECK(info.dimension == RUSTICL_D3D11_DIMENSION_BUFFER && info.width == SIZE &&
            info.usage == (uint32_t)usage && info.misc_flags == 0,
         "buffer info: dimension %u width %u usage %u misc %#x", info.dimension, info.width,
         info.usage, info.misc_flags);
   CHECK(rusticl_d3d11_check_usage(info.usage) == NULL, "buffer usage %u rejected", info.usage);
   CHECK(rusticl_d3d11_route(info.dimension, info.misc_flags, info.mip_levels, info.array_size,
                             1) == RUSTICL_D3D11_ROUTE_CPU_STAGING,
         "buffer route");
   CHECK(rusticl_d3d11_decode_subresource(info.dimension, info.width, info.height, info.depth,
                                          info.mip_levels, info.array_size, 0, &geom) == NULL,
         "buffer decode");

   ULONG app_refs = REFS(buffer);
   const char *reason = rusticl_d3d11_copy_create_staging(device, buffer, 0, &info, &geom, 1,
                                                          &copy, &hresult);
   CHECK(reason == NULL && copy != NULL, "usage %u staging: %s hr=0x%08x", (unsigned)usage,
         reason != NULL ? reason : "", hresult);
   if (copy == NULL) {
      buffer->lpVtbl->Release(buffer);
      return;
   }
   CHECK(rusticl_d3d11_copy_host_size(copy) == SIZE, "buffer host size %llu",
         (unsigned long long)rusticl_d3d11_copy_host_size(copy));

   /* acquire：下载等于初值 */
   memset(host, 0, SIZE);
   reason = rusticl_d3d11_copy_download(sync, copy, host, SIZE, &hresult);
   CHECK(reason == NULL, "usage %u download: %s hr=0x%08x", (unsigned)usage,
         reason != NULL ? reason : "", hresult);
   CHECK(memcmp(host, init, SIZE) == 0, "usage %u download differs from the initial data",
         (unsigned)usage);

   /* 拒绝：主机缓冲小一字节；暂存对象走影子的拷贝；同步状态为空 */
   CHECK(rusticl_d3d11_copy_download(sync, copy, host, SIZE - 1, &hresult) != NULL,
         "short host buffer accepted");
   CHECK(rusticl_d3d11_copy_upload(sync, copy, NULL, SIZE, &hresult) != NULL,
         "NULL host buffer accepted");
   CHECK(rusticl_d3d11_copy_shadow_in(sync, copy) != NULL, "staging copy took shadow_in");
   CHECK(rusticl_d3d11_copy_download(NULL, copy, host, SIZE, &hresult) != NULL,
         "NULL sync accepted");

   /* release：上传后应用缓冲读回相同 */
   fill(host, SIZE, 77);
   reason = rusticl_d3d11_copy_upload(sync, copy, host, SIZE, &hresult);
   CHECK(reason == NULL, "usage %u upload: %s hr=0x%08x", (unsigned)usage,
         reason != NULL ? reason : "", hresult);
   if (read_back((ID3D11Resource *)buffer, RUSTICL_D3D11_DIMENSION_BUFFER, 0, DXGI_FORMAT_UNKNOWN,
                 SIZE, 1, 1, 1, back) == 0)
      CHECK(memcmp(back, host, SIZE) == 0, "usage %u buffer after upload differs",
            (unsigned)usage);

   rusticl_d3d11_copy_destroy(copy);
   CHECK(REFS(buffer) == app_refs, "buffer references %lu, want %lu", REFS(buffer), app_refs);
   buffer->lpVtbl->Release(buffer);
}

/* 每个子资源一块紧排的初值，按 D3D11 的子资源号排：号 = mip + 层 x mip 层数 */
struct subdata {
   uint8_t *data[16];
   uint32_t w[16], h[16], d[16];
   unsigned count;
};

static void
subdata_free(struct subdata *s)
{
   for (unsigned i = 0; i < s->count; i++)
      free(s->data[i]);
}

/* 建纹理与它全部子资源的初值。三维纹理 layers 传 1 */
static ID3D11Resource *
create_texture(uint32_t dimension, DXGI_FORMAT format, uint32_t bpe, uint32_t w, uint32_t h,
               uint32_t depth, uint32_t mips, uint32_t layers, UINT bind, UINT misc,
               struct subdata *s, uint32_t seed)
{
   D3D11_SUBRESOURCE_DATA init[16];
   ID3D11Resource *res = NULL;
   HRESULT hr;

   memset(s, 0, sizeof(*s));
   s->count = mips * layers;
   if (s->count > 16)
      return NULL;
   for (uint32_t l = 0; l < layers; l++) {
      for (uint32_t m = 0; m < mips; m++) {
         unsigned i = m + l * mips;
         s->w[i] = rusticl_d3d11_mip_extent(w, m);
         s->h[i] = rusticl_d3d11_mip_extent(h, m);
         s->d[i] = dimension == RUSTICL_D3D11_DIMENSION_TEXTURE3D ? rusticl_d3d11_mip_extent(depth, m)
                                                                  : 1;
         size_t n = (size_t)s->w[i] * bpe * s->h[i] * s->d[i];
         s->data[i] = (uint8_t *)malloc(n);
         if (s->data[i] == NULL)
            return NULL;
         fill(s->data[i], n, seed + i);
         init[i].pSysMem = s->data[i];
         init[i].SysMemPitch = s->w[i] * bpe;
         init[i].SysMemSlicePitch = s->w[i] * bpe * s->h[i];
      }
   }

   if (dimension == RUSTICL_D3D11_DIMENSION_TEXTURE2D) {
      D3D11_TEXTURE2D_DESC desc = {0};
      desc.Width = w;
      desc.Height = h;
      desc.MipLevels = mips;
      desc.ArraySize = layers;
      desc.Format = format;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = bind;
      desc.MiscFlags = misc;
      hr = device->lpVtbl->CreateTexture2D(device, &desc, init, (ID3D11Texture2D **)&res);
   } else {
      D3D11_TEXTURE3D_DESC desc = {0};
      desc.Width = w;
      desc.Height = h;
      desc.Depth = depth;
      desc.MipLevels = mips;
      desc.Format = format;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = bind;
      desc.MiscFlags = misc;
      hr = device->lpVtbl->CreateTexture3D(device, &desc, init, (ID3D11Texture3D **)&res);
   }
   CHECK(SUCCEEDED(hr) && res != NULL, "create texture format %u %ux%ux%u hr=0x%08lx",
         (unsigned)format, w, h, depth, (unsigned long)hr);
   return SUCCEEDED(hr) ? res : NULL;
}

/* 核对全部子资源：changed 号的那块应等于 want，其余等于初值 */
static void
check_subresources(ID3D11Resource *res, uint32_t dimension, DXGI_FORMAT format, uint32_t bpe,
                   const struct subdata *s, unsigned changed, const uint8_t *want,
                   const char *what)
{
   for (unsigned i = 0; i < s->count; i++) {
      size_t n = (size_t)s->w[i] * bpe * s->h[i] * s->d[i];
      uint8_t *back = (uint8_t *)malloc(n);
      if (back == NULL)
         continue;
      if (read_back(res, dimension, i, format, s->w[i], s->h[i], s->d[i], bpe, back) == 0) {
         const uint8_t *expect = i == changed ? want : s->data[i];
         CHECK(memcmp(back, expect, n) == 0, "%s: subresource %u %s", what, i,
               i == changed ? "does not hold the uploaded data" : "changed");
      }
      free(back);
   }
}

/* CPU 暂存，纹理：取一个子资源下载、核对、上传，再核对全部子资源 */
static void
test_texture_cpu(struct rusticl_d3d11_sync *sync, uint32_t dimension, DXGI_FORMAT format,
                 uint32_t bpe, uint32_t w, uint32_t h, uint32_t depth, uint32_t mips,
                 uint32_t layers, UINT sub, const char *what)
{
   struct subdata s;
   struct rusticl_d3d11_resource_info info;
   struct rusticl_d3d11_subresource_geom geom;
   struct rusticl_d3d11_copy *copy = NULL;
   uint32_t hresult = 0;
   const char *reason;

   ID3D11Resource *res = create_texture(dimension, format, bpe, w, h, depth, mips, layers,
                                        D3D11_BIND_SHADER_RESOURCE, 0, &s, 3 + sub);
   if (res == NULL) {
      subdata_free(&s);
      return;
   }

   CHECK(rusticl_d3d11_resource_desc(res, &info) == NULL, "%s: resource_desc", what);
   CHECK(info.dimension == dimension && info.mip_levels == mips &&
            info.array_size == (dimension == RUSTICL_D3D11_DIMENSION_TEXTURE2D ? layers : 1) &&
            info.dxgi_format == (uint32_t)format && info.usage == RUSTICL_D3D11_USAGE_DEFAULT,
         "%s: info dimension %u mips %u layers %u format %u usage %u", what, info.dimension,
         info.mip_levels, info.array_size, info.dxgi_format, info.usage);
   CHECK(rusticl_d3d11_decode_subresource(info.dimension, info.width, info.height, info.depth,
                                          info.mip_levels, info.array_size, sub, &geom) == NULL,
         "%s: decode", what);
   CHECK(geom.width == s.w[sub] && geom.height == s.h[sub] && geom.depth == s.d[sub],
         "%s: geometry %ux%ux%u, want %ux%ux%u", what, geom.width, geom.height, geom.depth,
         s.w[sub], s.h[sub], s.d[sub]);

   reason = rusticl_d3d11_copy_create_staging(device, res, sub, &info, &geom, bpe, &copy,
                                              &hresult);
   CHECK(reason == NULL && copy != NULL, "%s: staging: %s hr=0x%08x", what,
         reason != NULL ? reason : "", hresult);
   if (copy != NULL) {
      uint64_t size = (uint64_t)s.w[sub] * bpe * s.h[sub] * s.d[sub];
      uint8_t *host = (uint8_t *)malloc((size_t)size);

      CHECK(rusticl_d3d11_copy_host_size(copy) == size, "%s: host size %llu, want %llu", what,
            (unsigned long long)rusticl_d3d11_copy_host_size(copy), (unsigned long long)size);
      if (host != NULL) {
         memset(host, 0, (size_t)size);
         reason = rusticl_d3d11_copy_download(sync, copy, host, size, &hresult);
         CHECK(reason == NULL, "%s: download: %s hr=0x%08x", what, reason != NULL ? reason : "",
               hresult);
         CHECK(memcmp(host, s.data[sub], (size_t)size) == 0,
               "%s: download differs from subresource %u", what, sub);

         fill(host, (size_t)size, 91 + sub);
         reason = rusticl_d3d11_copy_upload(sync, copy, host, size, &hresult);
         CHECK(reason == NULL, "%s: upload: %s hr=0x%08x", what, reason != NULL ? reason : "",
               hresult);
         check_subresources(res, dimension, format, bpe, &s, sub, host, what);
         free(host);
      }
      rusticl_d3d11_copy_destroy(copy);
   }

   res->lpVtbl->Release(res);
   subdata_free(&s);
}

/* GPU 影子：建影子、按 NT 句柄打开、两个方向各拷一次 */
static void
test_shadow(struct rusticl_d3d11_sync *sync)
{
   const DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
   const UINT sub = 1;
   struct subdata s;
   struct rusticl_d3d11_resource_info info;
   struct rusticl_d3d11_subresource_geom geom;
   struct rusticl_d3d11_copy *copy = NULL;
   uint64_t handle = 0;
   uint32_t hresult = 0;
   const char *reason;
   HRESULT hr;

   if (device1 == NULL) {
      printf("SKIP: WARP device has no ID3D11Device1, the shadow is not opened\n");
      return;
   }

   /* CTS 的二维纹理写法：SRV | RTV、MiscFlags = 0 [参考: CTS texture2d.cpp] */
   ID3D11Resource *res = create_texture(RUSTICL_D3D11_DIMENSION_TEXTURE2D, format, 4, 64, 32, 1,
                                        2, 1,
                                        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0,
                                        &s, 40);
   if (res == NULL) {
      subdata_free(&s);
      return;
   }

   CHECK(rusticl_d3d11_resource_desc(res, &info) == NULL, "shadow: resource_desc");
   /* GPU 影子缺省打开（RUSTICL_D3D11_GPU_SHADOW=0 时同一资源退回 CPU 暂存） */
   CHECK(rusticl_d3d11_route(info.dimension, info.misc_flags, info.mip_levels, info.array_size,
                             rusticl_d3d11_gpu_shadow_wanted(NULL)) == RUSTICL_D3D11_ROUTE_GPU_SHADOW,
         "shadow: route with the GPU shadow switch at default");
   CHECK(rusticl_d3d11_route(info.dimension, info.misc_flags, info.mip_levels, info.array_size,
                             0) == RUSTICL_D3D11_ROUTE_CPU_STAGING,
         "shadow: route with the GPU shadow switch off");
   CHECK(rusticl_d3d11_decode_subresource(info.dimension, info.width, info.height, info.depth,
                                          info.mip_levels, info.array_size, sub, &geom) == NULL &&
            geom.width == 32 && geom.height == 16,
         "shadow: geometry %ux%u", geom.width, geom.height);

   ULONG app_refs = REFS(res);
   reason = rusticl_d3d11_copy_create_shadow(device, res, sub, &info, &geom, &copy, &handle,
                                             &hresult);
   CHECK(reason == NULL && copy != NULL && handle != 0, "shadow: create: %s hr=0x%08x",
         reason != NULL ? reason : "", hresult);
   if (copy == NULL) {
      res->lpVtbl->Release(res);
      subdata_free(&s);
      return;
   }

   /* 影子不走主机缓冲 */
   uint8_t probe[16];
   CHECK(rusticl_d3d11_copy_host_size(copy) == 0, "shadow: host size %llu",
         (unsigned long long)rusticl_d3d11_copy_host_size(copy));
   CHECK(rusticl_d3d11_copy_download(sync, copy, probe, sizeof(probe), &hresult) != NULL,
         "shadow copy took download");
   CHECK(rusticl_d3d11_copy_shadow_in(NULL, copy) != NULL, "shadow_in with NULL sync accepted");

   /* 代替 CL 一侧：按 NT 句柄打开影子，形状是单 mip、单层的 32x16 */
   ID3D11Texture2D *opened = NULL;
   hr = device1->lpVtbl->OpenSharedResource1(device1, (HANDLE)(uintptr_t)handle,
                                             &IID_ID3D11Texture2D, (void **)&opened);
   CHECK(SUCCEEDED(hr) && opened != NULL, "shadow: OpenSharedResource1 hr=0x%08lx",
         (unsigned long)hr);
   if (opened != NULL) {
      D3D11_TEXTURE2D_DESC desc;
      uint8_t back[32 * 16 * 4];
      uint8_t write[32 * 16 * 4];

      opened->lpVtbl->GetDesc(opened, &desc);
      CHECK(desc.Width == 32 && desc.Height == 16 && desc.MipLevels == 1 && desc.ArraySize == 1 &&
               desc.Format == format &&
               (desc.MiscFlags & D3D11_RESOURCE_MISC_SHARED_NTHANDLE) != 0,
            "shadow: opened %ux%u mips %u layers %u format %u misc %#x", desc.Width,
            desc.Height, desc.MipLevels, desc.ArraySize, (unsigned)desc.Format, desc.MiscFlags);

      /* acquire：影子 ← 应用的 mip 1 */
      CHECK(rusticl_d3d11_copy_shadow_in(sync, copy) == NULL, "shadow_in");
      if (read_back((ID3D11Resource *)opened, RUSTICL_D3D11_DIMENSION_TEXTURE2D, 0, format, 32,
                    16, 1, 4, back) == 0)
         CHECK(memcmp(back, s.data[sub], sizeof(back)) == 0,
               "shadow: opened texture differs from mip 1 after shadow_in");

      /* CL 一侧写影子，release：应用的 mip 1 ← 影子；mip 0 不变 */
      fill(write, sizeof(write), 200);
      context->lpVtbl->UpdateSubresource(context, (ID3D11Resource *)opened, 0, NULL, write,
                                         32 * 4, 0);
      CHECK(rusticl_d3d11_copy_shadow_out(sync, copy) == NULL, "shadow_out");
      check_subresources(res, RUSTICL_D3D11_DIMENSION_TEXTURE2D, format, 4, &s, sub, write,
                         "shadow");
      opened->lpVtbl->Release(opened);
   }

   CloseHandle((HANDLE)(uintptr_t)handle);
   rusticl_d3d11_copy_destroy(copy);
   CHECK(REFS(res) == app_refs, "shadow: texture references %lu, want %lu", REFS(res), app_refs);
   res->lpVtbl->Release(res);
   subdata_free(&s);
}

/* 诊断：格式表 41 个格式各建一张 4x4 影子，只打印被拒的格式 */
static void
probe_shadow_formats(void)
{
   uint32_t count = 0;
   const struct rusticl_d3d11_format *formats = rusticl_d3d11_formats(&count);
   unsigned ok = 0;

   printf("shadow probe (WARP, not judged): refused DXGI formats:");
   for (uint32_t i = 0; i < count; i++) {
      D3D11_TEXTURE2D_DESC desc = {0};
      ID3D11Texture2D *app = NULL;
      struct rusticl_d3d11_resource_info info;
      struct rusticl_d3d11_subresource_geom geom;
      struct rusticl_d3d11_copy *copy = NULL;
      uint64_t handle = 0;
      uint32_t hresult = 0;

      desc.Width = 4;
      desc.Height = 4;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = (DXGI_FORMAT)formats[i].dxgi_format;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      if (FAILED(device->lpVtbl->CreateTexture2D(device, &desc, NULL, &app))) {
         printf(" %u(app)", formats[i].dxgi_format);
         continue;
      }
      if (rusticl_d3d11_resource_desc(app, &info) == NULL &&
          rusticl_d3d11_decode_subresource(info.dimension, info.width, info.height, info.depth,
                                           info.mip_levels, info.array_size, 0, &geom) == NULL &&
          rusticl_d3d11_copy_create_shadow(device, app, 0, &info, &geom, &copy, &handle,
                                           &hresult) == NULL) {
         ok++;
         CloseHandle((HANDLE)(uintptr_t)handle);
         rusticl_d3d11_copy_destroy(copy);
      } else {
         printf(" %u(0x%08x)", formats[i].dxgi_format, hresult);
      }
      app->lpVtbl->Release(app);
   }
   printf("; %u of %u shadows created\n", ok, count);
}

int
main(void)
{
   HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
                                  &device, NULL, &context);
   if (FAILED(hr)) {
      printf("SKIP: D3D11CreateDevice(WARP) failed hr=0x%08lx\n", (unsigned long)hr);
      return SKIP_EXIT;
   }
   if (FAILED(device->lpVtbl->QueryInterface(device, &IID_ID3D11Device1, (void **)&device1)))
      device1 = NULL;

   ULONG device_refs = 0;
   struct rusticl_d3d11_sync *sync = test_sync_init(&device_refs);
   if (sync != NULL) {
      test_buffer(sync, D3D11_USAGE_DEFAULT, 0);
      test_buffer(sync, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE);
      test_texture_cpu(sync, RUSTICL_D3D11_DIMENSION_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 37,
                       13, 1, 3, 2, 1 + 1 * 3, "2D RGBA8 mip 1 layer 1");
      test_texture_cpu(sync, RUSTICL_D3D11_DIMENSION_TEXTURE2D, DXGI_FORMAT_R8G8_UNORM, 2, 15, 7,
                       1, 1, 1, 0, "2D RG8 15x7");
      test_texture_cpu(sync, RUSTICL_D3D11_DIMENSION_TEXTURE3D, DXGI_FORMAT_R16_UINT, 2, 9, 5, 4,
                       2, 1, 0, "3D R16 mip 0");
      test_texture_cpu(sync, RUSTICL_D3D11_DIMENSION_TEXTURE3D, DXGI_FORMAT_R16_UINT, 2, 9, 5, 4,
                       2, 1, 1, "3D R16 mip 1");
      test_shadow(sync);
      probe_shadow_formats();

      rusticl_d3d11_sync_destroy(sync);
      CHECK(REFS(device) == device_refs, "device references %lu after sync_destroy, want %lu",
            REFS(device), device_refs);
   }

   if (device1 != NULL)
      device1->lpVtbl->Release(device1);
   context->lpVtbl->Release(context);
   device->lpVtbl->Release(device);

   if (failures != 0) {
      printf("rusticl_d3d11_copy: %d failure(s)\n", failures);
      return 1;
   }

   printf("rusticl_d3d11_copy: all checks passed\n");
   return 0;
}
