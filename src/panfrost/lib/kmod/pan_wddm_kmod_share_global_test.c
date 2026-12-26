/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 共享资源按全局共享句柄打开的 PC 单测（meson test，仅 x64 host）。
 *
 * 被测入口是 pan_wddm_kmod.c 的 pan_wddm_kmod_bo_import_shared_global_handle，
 * 用真的 pan_wddm_kmod.c / pan_kmod.c（链 libpankmod_lib），传输层换成下面这张
 * 假表：Query、Open、DestroyAllocation2、Unlock2 都记收到的参数并按用例回值，
 * Escape 什么都不做（DEV_QUERY 的 buf 全 0 = status 0 = 成功）。
 *
 * 覆盖：
 *   1. 句柄为 0；传输表没有全局句柄的两项——都拒绝，不调传输
 *   2. 开发板实测的两份查询结果原样输入：D3D11 建的（runtime=104）与 D3D9Ex 建的
 *      （runtime=88），各 64x64 B8G8R8A8_UNORM、行距 256、线性；调用次序
 *      Query -> Open 各一次，成功行的表面描述与 BO 大小
 *   3. Query 失败与 Open 失败：各带调用名与 NTSTATUS，失败时没有残留的资源句柄
 *   4. 逐项拒绝：分配个数不是 1、资源级私有数据为 0 或 55 字节、魔数错、Modifier
 *      为 AFBC 0x0800000000000051——原因与 NT 句柄一路同类用例相同，打开过的
 *      资源被关掉
 *   5. 成功打开后释放 BO：只关这次打开的资源，不按句柄表销毁分配，不关进程句柄
 *   6. 带键控互斥的 KMT 纹理（开发板实测的运行时私有数据原文）：按其中的两个全局
 *      句柄依次打开键控互斥与同步对象，交回并在释放时关掉；任一打开失败或传输缺
 *      入口时导入失败，已打开的句柄关掉；不带键控互斥的原文不调这两个入口；系统
 *      D3D12 运行时表外（不同生成号）时带键控互斥的原文也不调，导入成功、句柄为
 *      0；同族未核实的修订号时凭结构校验照常打开，块不合格记"块不合格"，任一次
 *      打开失败或传输缺入口时降级为不带键控互斥导入（RUNTIME_UNVERIFIED，
 *      keyed_skips 按前后差核）
 *   7. 块压缩格式的头部（开发板实测 64x64 BC1，行距 256、分配 4096）：行数按块行
 *      核分配大小
 *
 * 每次失败都要求：本次打开得到的资源句柄被关掉（不泄漏），不按句柄表销毁分配，
 * 不调 GPU 地址的入口。三块私有数据缓冲由被测代码的 err 收尾放掉；堆分配在本
 * 测试里不可观察，这一项由代码路径保证。
 * 文档：UMC-KMOD-DEV
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pan_kmod.h"
#include "pan_wddm_xport.h"
#include "rk3588gpu_wddm.h"   /* RKG_SURF_PRIV / RKG_ALLOC_PRIV2：-I driver/ */
#include "pan_wddm_rt_version.h"   /* 系统运行时的版本（单测替换） */
#include "pan_wddm_keyed_mutex_status.h"   /* 没有打开键控互斥的原因 */

/* 开发板 System32\D3D12Core.dll 的版本（ARM64X ），在运行时
 * 私有数据的版本表内：键控互斥按运行时私有数据里的两个全局句柄打开 */
static const struct pan_wddm_rt_version board_runtime = {
   .found = true,
   .ms = 0x000A0000u,
   .ls = 0x65F424F1u,
   .path = "C:\\Windows\\System32\\D3D12Core.dll",
};

/* 句柄用不可能撞上真句柄的固定值：断言只比这几个字面量 */
#define FAKE_HALLOC      0x4d20u
#define FAKE_HRESOURCE   0x3a10u

/* DXGI_FORMAT_B8G8R8A8_UNORM：开发板实测的共享纹理格式 */
#define FAKE_DXGI_FORMAT_BGRA8_UNORM  87u

/* dxgkrnl 拒绝入参时的返回码，开发板原值 */
#define FAKE_STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)

/*
 * 开发板实测的两份全局共享句柄查询结果与运行时私有数据原文。
 * D3D11 建的：
 *   share: kmt d3d11-created handle=0x400001c2 query nt=0x00000000
 *          runtime=104 total=48 resource=56 allocations=1
 * D3D9Ex 建的：
 *   share: kmt d3d9-created handle=0x40000182 query nt=0x00000000
 *          runtime=88 total=48 resource=56 allocations=1
 * 两份资源都是 64x64 B8G8R8A8_UNORM 共享纹理，行距 256、Modifier 0。
 */
#define FAKE_BOARD_D3D11_HGLOBAL  0x400001c2u
#define FAKE_BOARD_D3D9EX_HGLOBAL 0x40000182u

static const uint32_t fake_board_d3d11_runtime_priv[] = {
   /* 00000068 00000004 00000040 00000040 00000057 00000001 00000000 x8 */
   0x00000068u, 0x00000004u, 0x00000040u, 0x00000040u,
   0x00000057u, 0x00000001u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   /* 00000003 00000040 00000040 00000001 00000001 00000057 00000001
    * 00000000 00000000 00000028 00000000 00000002 */
   0x00000003u, 0x00000040u, 0x00000040u, 0x00000001u,
   0x00000001u, 0x00000057u, 0x00000001u, 0x00000000u,
   0x00000000u, 0x00000028u, 0x00000000u, 0x00000002u,
};

static const uint32_t fake_board_d3d9ex_runtime_priv[] = {
   /* 00000058 00000001 00000040 00000040 00000057 00000001 00000000 x8 */
   0x00000058u, 0x00000001u, 0x00000040u, 0x00000040u,
   0x00000057u, 0x00000001u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   /* 00000015 00000003 08000001 00000000 00000040 00000040 00000001
    * 00000000 */
   0x00000015u, 0x00000003u, 0x08000001u, 0x00000000u,
   0x00000040u, 0x00000040u, 0x00000001u, 0x00000000u,
};

/*
 * 开发板实测：D3D11 建的 256x256 B8G8R8A8_UNORM、带 SHARED_KEYEDMUTEX 的 KMT 共享
 * 纹理的运行时私有数据（104 字节）。偏移 28 为 1，偏移 32、36 是键控互斥与同步
 * 对象的全局句柄：开发板 D3DKMTOpenKeyedMutex2 按 0x40000482、
 * D3DKMTOpenSynchronizationObject 按 0x400004c2 打开成功。
 */
#define FAKE_BOARD_KEYED_GLOBAL 0x40000482u
#define FAKE_BOARD_SYNC_GLOBAL  0x400004c2u
#define FAKE_HKEYED_LOCAL       0x5b10u
#define FAKE_HSYNC_LOCAL        0x5b20u

static const uint32_t fake_board_d3d11_kmt_keyed_runtime_priv[] = {
   0x00000068u, 0x00000004u, 0x00000100u, 0x00000100u,
   0x00000057u, 0x00000001u, 0x00000000u, 0x00000001u,
   0x40000482u, 0x400004c2u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000003u, 0x00000100u,
   0x00000100u, 0x00000001u, 0x00000001u, 0x00000057u,
   0x00000001u, 0x00000000u, 0x00000000u, 0x00000028u,
   0x00000000u, 0x00000100u,
};

static struct {
   /* 可编程的调用结果 */
   NTSTATUS query_nt, open_nt;
   uint32_t num_allocations;
   uint32_t total_priv_size, res_priv_size, runtime_priv_size;
   uint32_t total_written;     /* Open 写回总缓冲的字节数；0 = 按 total_priv_size */
   D3DKMT_HANDLE h_resource, h_allocation;
   /* 回程内容：打开时填进调用方的缓冲 */
   RKG_SURF_PRIV surf;
   RKG_ALLOC_PRIV2 alloc;
   const void *runtime_priv;   /* 运行时私有数据原文，Open 原样拷进调用方的缓冲 */
   uint32_t runtime_priv_len;

   /* 记录 */
   unsigned query_calls, open_calls, destroy_calls, unlock_calls;
   unsigned keyed_destroy_calls, sync_destroy_calls;
   /* 按全局句柄打开键控互斥与同步对象：返回码、收到的全局句柄、关掉的本地句柄 */
   NTSTATUS open_keyed_nt, open_sync_nt;
   unsigned open_keyed_calls, open_sync_calls;
   uint32_t open_keyed_global, open_sync_global;
   D3DKMT_HANDLE keyed_destroyed, sync_destroyed;
   unsigned va_calls;          /* Map / Free / Reserve 三个 GPU 地址入口的调用次数 */
   uint32_t query_handle, open_handle;
   UINT query_device, open_device;
   UINT open_rt_size, open_res_size, open_total_size;
   bool open_rt_ptr, open_res_ptr, open_total_ptr;
   D3DKMT_HANDLE destroy_resource, destroy_alloc;
   UINT destroy_count;
   char order[8];
   unsigned order_len;
} fake;

static NTSTATUS
fake_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   (void)ctx; (void)args; (void)hcontext;
   return 0;   /* DEV_QUERY：buf 全 0 = status 0 = 成功 */
}

static NTSTATUS
fake_unlock2(void *ctx, D3DKMT_UNLOCK2 *args)
{
   (void)ctx; (void)args;
   fake.unlock_calls++;
   return 0;
}

/* 关句柄（按资源）与自有销毁（按句柄表）都记在同一个回调里，靠
 * AllocationCount / phAllocationList 区分 */
static NTSTATUS
fake_destroy_allocation2(void *ctx, D3DKMT_DESTROYALLOCATION2 *args,
                         uint64_t h_rt_resource)
{
   (void)ctx;
   (void)h_rt_resource;
   fake.destroy_calls++;
   fake.destroy_resource = args->hResource;
   fake.destroy_count = args->AllocationCount;
   fake.destroy_alloc = (args->phAllocationList && args->AllocationCount)
                           ? args->phAllocationList[0] : 0;
   if (fake.order_len < sizeof(fake.order))
      fake.order[fake.order_len++] = 'R';
   return 0;
}

/* 全局句柄一路不应关键控互斥与同步对象：只记次数，用于核对 */
static NTSTATUS
fake_destroy_keyed_mutex(void *ctx, D3DKMT_DESTROYKEYEDMUTEX *args)
{
   (void)ctx;
   fake.keyed_destroy_calls++;
   fake.keyed_destroyed = args->hKeyedMutex;
   return 0;
}

static NTSTATUS
fake_destroy_sync_object(void *ctx, D3DKMT_DESTROYSYNCHRONIZATIONOBJECT *args)
{
   (void)ctx;
   fake.sync_destroy_calls++;
   fake.sync_destroyed = args->hSyncObject;
   return 0;
}

static NTSTATUS
fake_open_keyed_mutex2(void *ctx, struct pan_wddm_open_shared_sync_args *args)
{
   (void)ctx;
   fake.open_keyed_calls++;
   fake.open_keyed_global = args->h_shared;
   if (fake.order_len < sizeof(fake.order))
      fake.order[fake.order_len++] = 'K';
   args->h_local = fake.open_keyed_nt == 0 ? FAKE_HKEYED_LOCAL : 0;
   return fake.open_keyed_nt;
}

static NTSTATUS
fake_open_sync_object(void *ctx, struct pan_wddm_open_shared_sync_args *args)
{
   (void)ctx;
   fake.open_sync_calls++;
   fake.open_sync_global = args->h_shared;
   if (fake.order_len < sizeof(fake.order))
      fake.order[fake.order_len++] = 'S';
   args->h_local = fake.open_sync_nt == 0 ? FAKE_HSYNC_LOCAL : 0;
   return fake.open_sync_nt;
}

/* GPU 地址的三个入口：导入与放 BO 都不该调到它们 */
static NTSTATUS
fake_map_va(void *ctx, D3DDDI_MAPGPUVIRTUALADDRESS *args)
{
   (void)ctx; (void)args;
   fake.va_calls++;
   return 0;
}

static NTSTATUS
fake_free_va(void *ctx, D3DKMT_FREEGPUVIRTUALADDRESS *args)
{
   (void)ctx; (void)args;
   fake.va_calls++;
   return 0;
}

static NTSTATUS
fake_reserve_va(void *ctx, D3DDDI_RESERVEGPUVIRTUALADDRESS *args)
{
   (void)ctx; (void)args;
   fake.va_calls++;
   return 0;
}

static NTSTATUS
fake_query_resource_info(void *ctx,
                         struct pan_wddm_global_resource_info *args)
{
   (void)ctx;
   fake.query_calls++;
   fake.query_handle = args->hglobal_share;
   fake.query_device = args->hdevice;
   if (fake.order_len < sizeof(fake.order))
      fake.order[fake.order_len++] = 'Q';
   if (fake.query_nt != 0)
      return fake.query_nt;
   args->runtime_priv_size = fake.runtime_priv_size;
   args->total_priv_size = fake.total_priv_size;
   args->res_priv_size = fake.res_priv_size;
   args->num_allocations = fake.num_allocations;
   return 0;
}

/*
 * 假 Open 演 dxgkrnl 的一侧：先核对入参，再把三块私有数据拷回、回填句柄。
 * 核对规则与 NT 打开相同：三块缓冲不能比资源存的短，给了长度就要给指针；
 * 不过就回开发板的 0xC000000D，什么都不写。全局句柄一路没有键控互斥的两个出参。
 */
static NTSTATUS
fake_open_resource2(void *ctx, struct pan_wddm_global_open_args *args)
{
   D3DDDI_OPENALLOCATIONINFO2 *oi = args->alloc_info;
   uint32_t written;

   (void)ctx;
   fake.open_calls++;
   fake.open_handle = args->hglobal_share;
   fake.open_device = args->hdevice;
   fake.open_rt_size = args->runtime_priv_size;
   fake.open_rt_ptr = args->runtime_priv != NULL;
   fake.open_res_size = args->res_priv_size;
   fake.open_res_ptr = args->res_priv != NULL;
   fake.open_total_size = args->total_priv_size;
   fake.open_total_ptr = args->total_priv != NULL;
   if (fake.order_len < sizeof(fake.order))
      fake.order[fake.order_len++] = 'O';
   if (fake.open_nt != 0)
      return fake.open_nt;

   if (!oi || args->runtime_priv_size < fake.runtime_priv_size ||
       args->res_priv_size < fake.res_priv_size ||
       args->total_priv_size < fake.total_priv_size ||
       (args->runtime_priv_size && !args->runtime_priv) ||
       (args->res_priv_size && !args->res_priv) ||
       (args->total_priv_size && !args->total_priv))
      return FAKE_STATUS_INVALID_PARAMETER;

   /* 运行时私有数据：原文按原样写，被测代码不解析它 */
   if (fake.runtime_priv_size)
      memcpy(args->runtime_priv, fake.runtime_priv,
             fake.runtime_priv_len < fake.runtime_priv_size
                ? fake.runtime_priv_len : fake.runtime_priv_size);

   /* 资源级：RKG_SURF_PRIV 原样拷回 */
   memcpy(args->res_priv, &fake.surf,
          fake.res_priv_size < sizeof(RKG_SURF_PRIV)
             ? fake.res_priv_size : sizeof(RKG_SURF_PRIV));

   /* 总缓冲：单分配，分得的私有数据就在开头；出参写实际长度 */
   written = fake.total_written ? fake.total_written : fake.total_priv_size;
   memcpy(args->total_priv, &fake.alloc,
          written < sizeof(RKG_ALLOC_PRIV2) ? written : sizeof(RKG_ALLOC_PRIV2));
   args->total_priv_size = written;

   oi->pPrivateDriverData = args->total_priv;
   oi->PrivateDriverDataSize = written;
   oi->hAllocation = fake.h_allocation;
   args->h_resource = fake.h_resource;
   return 0;
}

static struct pan_wddm_xport xp;

/* 分配器：pan_wddm_kmod_dev_create_with_xport 不替调用方作为最后的处理（NULL 会直接解引用，
 * 作为最后的处理在 create_from_rt 里），假传输这条路由测试自己给 */
static void *
test_zalloc(const struct pan_kmod_allocator *a, size_t size, bool transient)
{
   (void)a; (void)transient;
   return calloc(1, size);
}

static void
test_free(const struct pan_kmod_allocator *a, void *ptr)
{
   (void)a;
   free(ptr);
}

static const struct pan_kmod_allocator test_allocator = {
   .zalloc = test_zalloc,
   .free = test_free,
};

static void
xp_fill(void)
{
   memset(&xp, 0, sizeof(xp));
   xp.escape = fake_escape;
   xp.unlock2 = fake_unlock2;
   xp.destroy_allocation2 = fake_destroy_allocation2;
   xp.destroy_keyed_mutex = fake_destroy_keyed_mutex;
   xp.destroy_synchronization_object = fake_destroy_sync_object;
   xp.query_resource_info = fake_query_resource_info;
   xp.open_resource2 = fake_open_resource2;
   xp.map_gpu_virtual_address = fake_map_va;
   xp.free_gpu_virtual_address = fake_free_va;
   xp.reserve_gpu_virtual_address = fake_reserve_va;
   xp.open_keyed_mutex2 = fake_open_keyed_mutex2;
   xp.open_synchronization_object = fake_open_sync_object;
}

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/*
 * 64x64 B8G8R8A8_UNORM 共享纹理的两级私有数据。
 * 资源级：Magic/Version 按契约头，宽高 64、行距 256、格式 87、Modifier 0；
 * BindFlags 0x28 与 MiscFlags 0x2 按开发板实测的 D3D11 共享纹理填（64x64 这份
 * 资源头本身没在开发板读出来）。分配级：请求 16384 字节、对齐 0。
 */
static void
fake_board_64x64(void)
{
   memset(&fake.surf, 0, sizeof(fake.surf));
   fake.surf.Magic = RKG_SURF_PRIV_MAGIC;
   fake.surf.Version = RKG_SURF_PRIV_VERSION;
   fake.surf.Width = 64;
   fake.surf.Height = 64;
   fake.surf.Pitch = 256;
   fake.surf.Format = FAKE_DXGI_FORMAT_BGRA8_UNORM;
   fake.surf.BindFlags = 0x28;
   fake.surf.MiscFlags = 0x2;
   fake.surf.MipLevels = 1;
   fake.surf.ArraySize = 1;
   fake.surf.SampleCount = 1;
   fake.surf.Modifier = 0;

   memset(&fake.alloc, 0, sizeof(fake.alloc));
   fake.alloc.Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   fake.alloc.Base.Version = (uint16_t)RKG_ALLOC_PRIV_VERSION_2;
   fake.alloc.Size = 16384;
}

/* 每个用例开始前把可编程的字段与记录清零，再装默认的回程 */
static void
fake_reset(void)
{
   memset(&fake, 0, sizeof(fake));
   fake.num_allocations = 1;
   fake.total_priv_size = (uint32_t)sizeof(RKG_ALLOC_PRIV2);
   fake.res_priv_size = (uint32_t)sizeof(RKG_SURF_PRIV);
   fake.h_resource = FAKE_HRESOURCE;
   fake.h_allocation = FAKE_HALLOC;
   fake_board_64x64();
   xp_fill();
}

/* 换上一份开发板实测的查询结果：三段长度与运行时私有数据原文 */
static void
fake_board_runtime(const uint32_t *words, uint32_t n_words)
{
   fake.runtime_priv = words;
   fake.runtime_priv_len = n_words * (uint32_t)sizeof(uint32_t);
   fake.runtime_priv_size = fake.runtime_priv_len;
}

int
main(void)
{
   struct pan_kmod_dev *dev;
   struct pan_wddm_shared_surf surf;
   struct pan_kmod_bo *bo;

   /* 系统运行时取开发板的版本，不读本机文件 */
   pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM, &board_runtime);
   fake_reset();
   dev = pan_wddm_kmod_dev_create_with_xport(&xp, NULL, 0, 0, 0, 0,
                                             &test_allocator);
   CHECK(dev != NULL);
   if (!dev) {
      printf("pan_wddm_kmod_share_global_test: FAIL (no device)\n");
      return 1;
   }

   /* ---- 1a. 句柄为 0：连 Query 都不该发 ---- */
   fake_reset();
   CHECK(!pan_wddm_kmod_bo_import_shared_global_handle(dev, 0, NULL));
   CHECK(fake.query_calls == 0 && fake.open_calls == 0 &&
         fake.destroy_calls == 0);

   /* ---- 1b. 传输表没有全局句柄的两项（回调传输的形态）：拒绝，不调传输 ---- */
   fake_reset();
   xp.query_resource_info = NULL;
   xp.open_resource2 = NULL;
   CHECK(!pan_wddm_kmod_bo_import_shared_global_handle(
            dev, FAKE_BOARD_D3D11_HGLOBAL, NULL));
   CHECK(fake.query_calls == 0 && fake.open_calls == 0 &&
         fake.destroy_calls == 0);
   xp_fill();

   /* ---- 2a. 开发板实测，D3D11 建的 64x64 共享纹理 ----
    * Query 报 runtime=104 total=48 resource=56 allocations=1；
    * 调用次序 Query -> Open 各一次，out_surf 的格式、宽高、行距与大小 */
   fake_reset();
   fake_board_runtime(fake_board_d3d11_runtime_priv,
                      (uint32_t)(sizeof(fake_board_d3d11_runtime_priv) /
                                 sizeof(fake_board_d3d11_runtime_priv[0])));
   CHECK(fake.runtime_priv_len == 104);
   memset(&surf, 0, sizeof(surf));
   bo = pan_wddm_kmod_bo_import_shared_global_handle(
      dev, FAKE_BOARD_D3D11_HGLOBAL, &surf);
   CHECK(bo != NULL);
   CHECK(fake.query_calls == 1 &&
         fake.query_handle == FAKE_BOARD_D3D11_HGLOBAL);
   CHECK(fake.open_calls == 1 && fake.open_handle == FAKE_BOARD_D3D11_HGLOBAL);
   CHECK(fake.order_len == 2 && memcmp(fake.order, "QO", 2) == 0);
   CHECK(fake.open_rt_size == 104 && fake.open_rt_ptr);
   CHECK(fake.open_res_size == 56 && fake.open_res_ptr);
   CHECK(fake.open_total_size == 48 && fake.open_total_ptr);
   CHECK(surf.width == 64 && surf.height == 64);
   CHECK(surf.pitch == 256);
   CHECK(surf.format == FAKE_DXGI_FORMAT_BGRA8_UNORM);
   CHECK(surf.bind_flags == 0x28 && surf.misc_flags == 0x2);
   CHECK(surf.size >= 16384 && surf.size == 16384);
   CHECK(surf.modifier == 0);
   if (bo) {
      CHECK(bo->handle == FAKE_HALLOC);
      CHECK(bo->size == 16384);
      CHECK((bo->flags & PAN_KMOD_BO_FLAG_IMPORTED) != 0);
   }

   /* ---- 5. 成功打开后释放 BO：只关这次打开的资源句柄，不按句柄表销毁分配，
    *      没有关闭进程句柄的调用（这一路拿到的不是进程句柄） ---- */
   pan_kmod_bo_put(bo);
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   CHECK(fake.destroy_count == 0 && fake.destroy_alloc == 0);
   CHECK(fake.keyed_destroy_calls == 0 && fake.sync_destroy_calls == 0);
   CHECK(fake.va_calls == 0 && fake.unlock_calls == 0);

   /* ---- 2b. 开发板实测，D3D9Ex 建的 64x64 共享纹理：runtime=88 ---- */
   fake_reset();
   fake_board_runtime(fake_board_d3d9ex_runtime_priv,
                      (uint32_t)(sizeof(fake_board_d3d9ex_runtime_priv) /
                                 sizeof(fake_board_d3d9ex_runtime_priv[0])));
   CHECK(fake.runtime_priv_len == 88);
   memset(&surf, 0, sizeof(surf));
   bo = pan_wddm_kmod_bo_import_shared_global_handle(
      dev, FAKE_BOARD_D3D9EX_HGLOBAL, &surf);
   CHECK(bo != NULL);
   CHECK(fake.query_calls == 1 &&
         fake.query_handle == FAKE_BOARD_D3D9EX_HGLOBAL);
   CHECK(fake.open_calls == 1 && fake.open_handle == FAKE_BOARD_D3D9EX_HGLOBAL);
   CHECK(fake.order_len == 2 && memcmp(fake.order, "QO", 2) == 0);
   CHECK(fake.open_rt_size == 88 && fake.open_rt_ptr);
   CHECK(fake.open_res_size == 56 && fake.open_total_size == 48);
   CHECK(surf.width == 64 && surf.height == 64 && surf.pitch == 256);
   CHECK(surf.format == FAKE_DXGI_FORMAT_BGRA8_UNORM);
   CHECK(surf.size == 16384 && surf.modifier == 0);
   pan_kmod_bo_put(bo);
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   CHECK(fake.destroy_count == 0);

   /* ---- 2c. 开发板实测，D3D11 建的带键控互斥的 KMT 共享纹理：按运行时私有数据
    *      里的两个全局句柄依次打开键控互斥与同步对象，两个本地句柄交回并记在 BO
    *      上，释放 BO 时各关一次 ---- */
   {
      struct pan_wddm_shared_src src = {
         .type = PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE,
         .global_handle = FAKE_BOARD_D3D11_HGLOBAL,
      };
      struct pan_wddm_shared_import imp;

      fake_reset();
      fake_board_runtime(fake_board_d3d11_kmt_keyed_runtime_priv,
                         (uint32_t)(sizeof(fake_board_d3d11_kmt_keyed_runtime_priv) /
                                    sizeof(fake_board_d3d11_kmt_keyed_runtime_priv[0])));
      CHECK(fake.runtime_priv_len == 104);
      bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                          WDDM_SHARED_PRIV_VK_IMPORT, &imp);
      CHECK(bo != NULL);
      CHECK(fake.order_len == 4 && memcmp(fake.order, "QOKS", 4) == 0);
      CHECK(fake.open_keyed_global == FAKE_BOARD_KEYED_GLOBAL);
      CHECK(fake.open_sync_global == FAKE_BOARD_SYNC_GLOBAL);
      CHECK(imp.h_keyed_mutex == FAKE_HKEYED_LOCAL);
      CHECK(imp.h_sync_object == FAKE_HSYNC_LOCAL);
      CHECK(pan_wddm_kmod_bo_keyed_mutex_skip(dev, bo) == PAN_WDDM_KM_SKIP_NONE);
      if (bo)
         pan_kmod_bo_put(bo);
      CHECK(fake.keyed_destroy_calls == 1 &&
            fake.keyed_destroyed == FAKE_HKEYED_LOCAL);
      CHECK(fake.sync_destroy_calls == 1 &&
            fake.sync_destroyed == FAKE_HSYNC_LOCAL);
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);

      /* 键控互斥打开失败：整个导入失败，关掉这次打开的资源，不关同步对象 */
      fake_reset();
      fake_board_runtime(fake_board_d3d11_kmt_keyed_runtime_priv,
                         (uint32_t)(sizeof(fake_board_d3d11_kmt_keyed_runtime_priv) /
                                    sizeof(fake_board_d3d11_kmt_keyed_runtime_priv[0])));
      fake.open_keyed_nt = FAKE_STATUS_INVALID_PARAMETER;
      CHECK(pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                           WDDM_SHARED_PRIV_VK_IMPORT,
                                           &imp) == NULL);
      CHECK(fake.open_keyed_calls == 1 && fake.open_sync_calls == 0);
      CHECK(fake.keyed_destroy_calls == 0 && fake.sync_destroy_calls == 0);
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);

      /* 同步对象打开失败：先打开的键控互斥被关掉，资源也关掉 */
      fake_reset();
      fake_board_runtime(fake_board_d3d11_kmt_keyed_runtime_priv,
                         (uint32_t)(sizeof(fake_board_d3d11_kmt_keyed_runtime_priv) /
                                    sizeof(fake_board_d3d11_kmt_keyed_runtime_priv[0])));
      fake.open_sync_nt = FAKE_STATUS_INVALID_PARAMETER;
      CHECK(pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                           WDDM_SHARED_PRIV_VK_IMPORT,
                                           &imp) == NULL);
      CHECK(fake.keyed_destroy_calls == 1 &&
            fake.keyed_destroyed == FAKE_HKEYED_LOCAL);
      CHECK(fake.sync_destroy_calls == 0);
      CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);

      /* 传输没有两个打开入口（回调传输的形态）：写原因，导入失败 */
      fake_reset();
      fake_board_runtime(fake_board_d3d11_kmt_keyed_runtime_priv,
                         (uint32_t)(sizeof(fake_board_d3d11_kmt_keyed_runtime_priv) /
                                    sizeof(fake_board_d3d11_kmt_keyed_runtime_priv[0])));
      xp.open_keyed_mutex2 = NULL;
      CHECK(pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                           WDDM_SHARED_PRIV_VK_IMPORT,
                                           &imp) == NULL);
      CHECK(fake.open_sync_calls == 0);
      CHECK(fake.destroy_calls == 1);
      xp_fill();

      /* 不带键控互斥的开发板原文（2a 的 104 字节）：不调两个打开入口 */
      fake_reset();
      fake_board_runtime(fake_board_d3d11_runtime_priv,
                         (uint32_t)(sizeof(fake_board_d3d11_runtime_priv) /
                                    sizeof(fake_board_d3d11_runtime_priv[0])));
      bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                          WDDM_SHARED_PRIV_VK_IMPORT, &imp);
      CHECK(bo != NULL);
      CHECK(fake.open_keyed_calls == 0 && fake.open_sync_calls == 0);
      CHECK(imp.h_keyed_mutex == 0 && imp.h_sync_object == 0);
      /* 资源本来不带键控互斥：没有"没打开"的原因 */
      CHECK(pan_wddm_kmod_bo_keyed_mutex_skip(dev, bo) == PAN_WDDM_KM_SKIP_NONE);
      if (bo)
         pan_kmod_bo_put(bo);
      CHECK(fake.keyed_destroy_calls == 0 && fake.sync_destroy_calls == 0);

      /* 标了键控互斥而键控互斥的全局句柄（偏移 0x20）为 0：块不合格，导入成功、
       * 不带键控互斥，BO 记下"块不合格" */
      {
         uint32_t bad[sizeof(fake_board_d3d11_kmt_keyed_runtime_priv) /
                      sizeof(fake_board_d3d11_kmt_keyed_runtime_priv[0])];

         memcpy(bad, fake_board_d3d11_kmt_keyed_runtime_priv, sizeof(bad));
         bad[0x20 / 4] = 0;
         fake_reset();
         fake_board_runtime(bad, (uint32_t)(sizeof(bad) / sizeof(bad[0])));
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, &imp);
         CHECK(bo != NULL);
         CHECK(fake.open_keyed_calls == 0 && fake.open_sync_calls == 0);
         CHECK(imp.h_keyed_mutex == 0 && imp.h_sync_object == 0);
         CHECK(pan_wddm_kmod_bo_keyed_mutex_skip(dev, bo) ==
               PAN_WDDM_KM_SKIP_MALFORMED);
         if (bo)
            pan_kmod_bo_put(bo);
      }

      /* 系统运行时表外（不同生成号 10.0.26200.1，与版本表任一行都不同族）：带键控
       * 互斥的开发板原文不按它打开，导入成功、两个句柄为 0（之后带键控互斥的提交
       * 按"没有键控互斥"拒绝）；两次导入计两次。keyed_skips 是整个进程累计的计数，
       * 按前后差断言 */
      {
         static const struct pan_wddm_rt_version unknown = {
            .found = true, .ms = 0x000A0000u, .ls = 0x66580001u,
            .path = "C:\\Windows\\System32\\D3D12Core.dll",
         };
         unsigned export0 = 99, keyed0 = 99, export_skips = 99, keyed_skips = 99;

         pan_wddm_kmod_rt_version_skips_for_test(&export0, &keyed0);
         pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM, &unknown);
         for (int i = 0; i < 2; i++) {
            fake_reset();
            fake_board_runtime(
               fake_board_d3d11_kmt_keyed_runtime_priv,
               (uint32_t)(sizeof(fake_board_d3d11_kmt_keyed_runtime_priv) /
                          sizeof(fake_board_d3d11_kmt_keyed_runtime_priv[0])));
            bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                                WDDM_SHARED_PRIV_VK_IMPORT,
                                                &imp);
            CHECK(bo != NULL);
            CHECK(fake.open_keyed_calls == 0 && fake.open_sync_calls == 0);
            CHECK(imp.h_keyed_mutex == 0 && imp.h_sync_object == 0);
            /* 提交时的拒绝行按这个原因写，不写"资源不带键控互斥" */
            CHECK(pan_wddm_kmod_bo_keyed_mutex_skip(dev, bo) ==
                  PAN_WDDM_KM_SKIP_RUNTIME_UNVERIFIED);
            if (bo)
               pan_kmod_bo_put(bo);
            CHECK(fake.keyed_destroy_calls == 0 && fake.sync_destroy_calls == 0);
         }
         pan_wddm_kmod_rt_version_skips_for_test(&export_skips, &keyed_skips);
         CHECK(keyed_skips == keyed0 + 2 && export_skips == export0);

         /* 不带键控互斥的原文不涉及版本，不计 */
         fake_reset();
         fake_board_runtime(fake_board_d3d11_runtime_priv,
                            (uint32_t)(sizeof(fake_board_d3d11_runtime_priv) /
                                       sizeof(fake_board_d3d11_runtime_priv[0])));
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, &imp);
         CHECK(bo != NULL);
         if (bo)
            pan_kmod_bo_put(bo);
         pan_wddm_kmod_rt_version_skips_for_test(&export_skips, &keyed_skips);
         CHECK(keyed_skips == keyed0 + 2);

         pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM,
                                          &board_runtime);
      }

      /* 同族未核实的修订号（开发板版本的修订号加 1）：块合格时凭结构校验按两个
       * 全局句柄打开；块不合格照"块不合格"；任一次打开失败或传输缺入口时降级为
       * 不带键控互斥导入（RUNTIME_UNVERIFIED，计入 keyed_skips），不让导入失败 */
      {
         static const struct pan_wddm_rt_version same_family = {
            .found = true, .ms = 0x000A0000u, .ls = 0x65F424F2u,
            .path = "C:\\Windows\\System32\\D3D12Core.dll",
         };
         const uint32_t n_words =
            (uint32_t)(sizeof(fake_board_d3d11_kmt_keyed_runtime_priv) /
                       sizeof(fake_board_d3d11_kmt_keyed_runtime_priv[0]));
         uint32_t bad[sizeof(fake_board_d3d11_kmt_keyed_runtime_priv) /
                      sizeof(fake_board_d3d11_kmt_keyed_runtime_priv[0])];
         unsigned export0 = 99, keyed0 = 99, export_skips = 99, keyed_skips = 99;

         pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM,
                                          &same_family);
         pan_wddm_rt_family_reset_for_test();
         pan_wddm_kmod_rt_version_skips_for_test(&export0, &keyed0);

         /* 合格原文：两个入口各调一次，句柄交回并在释放时关掉，keyed_skips 不增；
          * 两个入口（全局句柄与通用入口）各走一次 */
         fake_reset();
         fake_board_runtime(fake_board_d3d11_kmt_keyed_runtime_priv, n_words);
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, &imp);
         CHECK(bo != NULL);
         CHECK(fake.order_len == 4 && memcmp(fake.order, "QOKS", 4) == 0);
         CHECK(fake.open_keyed_global == FAKE_BOARD_KEYED_GLOBAL);
         CHECK(fake.open_sync_global == FAKE_BOARD_SYNC_GLOBAL);
         CHECK(imp.h_keyed_mutex == FAKE_HKEYED_LOCAL);
         CHECK(imp.h_sync_object == FAKE_HSYNC_LOCAL);
         CHECK(pan_wddm_kmod_bo_keyed_mutex_skip(dev, bo) == PAN_WDDM_KM_SKIP_NONE);
         if (bo)
            pan_kmod_bo_put(bo);
         CHECK(fake.keyed_destroy_calls == 1 && fake.sync_destroy_calls == 1);
         fake_reset();
         fake_board_runtime(fake_board_d3d11_kmt_keyed_runtime_priv, n_words);
         bo = pan_wddm_kmod_bo_import_shared_global_handle(
            dev, FAKE_BOARD_D3D11_HGLOBAL, &surf);
         CHECK(bo != NULL);
         CHECK(fake.open_keyed_calls == 1 && fake.open_sync_calls == 1);
         if (bo)
            pan_kmod_bo_put(bo);
         CHECK(fake.keyed_destroy_calls == 1 && fake.sync_destroy_calls == 1);
         pan_wddm_kmod_rt_version_skips_for_test(&export_skips, &keyed_skips);
         CHECK(keyed_skips == keyed0 && export_skips == export0);

         /* 偏移 0x20（键控互斥的全局句柄）置 0：块不合格，不按它打开 */
         memcpy(bad, fake_board_d3d11_kmt_keyed_runtime_priv, sizeof(bad));
         bad[0x20 / 4] = 0;
         fake_reset();
         fake_board_runtime(bad, n_words);
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, &imp);
         CHECK(bo != NULL);
         CHECK(fake.open_keyed_calls == 0 && fake.open_sync_calls == 0);
         CHECK(imp.h_keyed_mutex == 0 && imp.h_sync_object == 0);
         CHECK(pan_wddm_kmod_bo_keyed_mutex_skip(dev, bo) ==
               PAN_WDDM_KM_SKIP_MALFORMED);
         if (bo)
            pan_kmod_bo_put(bo);
         pan_wddm_kmod_rt_version_skips_for_test(&export_skips, &keyed_skips);
         CHECK(keyed_skips == keyed0);

         /* 键控互斥打开失败：导入成功、不带键控互斥，同步对象入口不调 */
         fake_reset();
         fake_board_runtime(fake_board_d3d11_kmt_keyed_runtime_priv, n_words);
         fake.open_keyed_nt = FAKE_STATUS_INVALID_PARAMETER;
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, &imp);
         CHECK(bo != NULL);
         CHECK(fake.open_keyed_calls == 1 && fake.open_sync_calls == 0);
         CHECK(imp.h_keyed_mutex == 0 && imp.h_sync_object == 0);
         CHECK(pan_wddm_kmod_bo_keyed_mutex_skip(dev, bo) ==
               PAN_WDDM_KM_SKIP_RUNTIME_UNVERIFIED);
         if (bo)
            pan_kmod_bo_put(bo);
         CHECK(fake.keyed_destroy_calls == 0 && fake.sync_destroy_calls == 0);
         CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
         pan_wddm_kmod_rt_version_skips_for_test(&export_skips, &keyed_skips);
         CHECK(keyed_skips == keyed0 + 1);

         /* 同步对象打开失败：先打开的键控互斥关一次，导入成功、不带键控互斥 */
         fake_reset();
         fake_board_runtime(fake_board_d3d11_kmt_keyed_runtime_priv, n_words);
         fake.open_sync_nt = FAKE_STATUS_INVALID_PARAMETER;
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, &imp);
         CHECK(bo != NULL);
         CHECK(fake.keyed_destroy_calls == 1 &&
               fake.keyed_destroyed == FAKE_HKEYED_LOCAL);
         CHECK(imp.h_keyed_mutex == 0 && imp.h_sync_object == 0);
         CHECK(pan_wddm_kmod_bo_keyed_mutex_skip(dev, bo) ==
               PAN_WDDM_KM_SKIP_RUNTIME_UNVERIFIED);
         if (bo)
            pan_kmod_bo_put(bo);
         CHECK(fake.keyed_destroy_calls == 1 && fake.sync_destroy_calls == 0);
         pan_wddm_kmod_rt_version_skips_for_test(&export_skips, &keyed_skips);
         CHECK(keyed_skips == keyed0 + 2);

         /* 传输没有两个打开入口：导入成功、两个入口都不调、不带键控互斥 */
         fake_reset();
         fake_board_runtime(fake_board_d3d11_kmt_keyed_runtime_priv, n_words);
         xp.open_keyed_mutex2 = NULL;
         bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                             WDDM_SHARED_PRIV_VK_IMPORT, &imp);
         CHECK(bo != NULL);
         CHECK(fake.open_keyed_calls == 0 && fake.open_sync_calls == 0);
         CHECK(imp.h_keyed_mutex == 0 && imp.h_sync_object == 0);
         CHECK(pan_wddm_kmod_bo_keyed_mutex_skip(dev, bo) ==
               PAN_WDDM_KM_SKIP_RUNTIME_UNVERIFIED);
         if (bo)
            pan_kmod_bo_put(bo);
         xp_fill();
         pan_wddm_kmod_rt_version_skips_for_test(&export_skips, &keyed_skips);
         CHECK(keyed_skips == keyed0 + 3 && export_skips == export0);

         pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM,
                                          &board_runtime);
      }
   }

   /* ---- 2d. 开发板实测，D3D11 建的 64x64 BC1_UNORM 共享纹理（格式 71）：头部
    *      行距 256、分配 4096 字节。行数按块行算，16 个块行 × 256 = 4096，收下；
    *      按像素行（64 × 256 = 16384）算会被误拒 ---- */
   fake_reset();
   fake.surf.Format = 71;
   fake.surf.Pitch = 256;
   fake.alloc.Size = 4096;
   bo = pan_wddm_kmod_bo_import_shared_global_handle(
      dev, FAKE_BOARD_D3D11_HGLOBAL, &surf);
   CHECK(bo != NULL);
   if (bo)
      pan_kmod_bo_put(bo);
   /* 高度不是 4 的倍数：64x6 的 BC1 有 2 个块行（不足一行的块行按整行算），
    * 行距 256 时需要 512 字节。分配 512 收下，511 拒绝；按截断的 1 个块行算会
    * 收下 511，按像素行算会拒绝 512 */
   fake_reset();
   fake.surf.Format = 71;
   fake.surf.Height = 6;
   fake.surf.Pitch = 256;
   fake.alloc.Size = 512;
   bo = pan_wddm_kmod_bo_import_shared_global_handle(
      dev, FAKE_BOARD_D3D11_HGLOBAL, &surf);
   CHECK(bo != NULL);
   if (bo)
      pan_kmod_bo_put(bo);
   fake_reset();
   fake.surf.Format = 71;
   fake.surf.Height = 6;
   fake.surf.Pitch = 256;
   fake.alloc.Size = 511;
   CHECK(!pan_wddm_kmod_bo_import_shared_global_handle(
            dev, FAKE_BOARD_D3D11_HGLOBAL, NULL));
   /* 同一组尺寸而格式不是块压缩格式（87）：16384 > 4096，照旧拒绝 */
   fake_reset();
   fake.surf.Pitch = 256;
   fake.alloc.Size = 4096;
   CHECK(!pan_wddm_kmod_bo_import_shared_global_handle(
            dev, FAKE_BOARD_D3D11_HGLOBAL, NULL));

   /* ---- 3a. Query 失败（开发板参数无效的原值）：不打开，没句柄要关 ---- */
   fake_reset();
   fake.query_nt = FAKE_STATUS_INVALID_PARAMETER;   /* 0xC000000D */
   CHECK(!pan_wddm_kmod_bo_import_shared_global_handle(
            dev, FAKE_BOARD_D3D11_HGLOBAL, NULL));
   CHECK(fake.query_calls == 1 && fake.open_calls == 0 &&
         fake.destroy_calls == 0);

   /* ---- 3b. Open 失败：已分配的三块缓冲由 err 收尾放掉，没有残留的资源句柄 ---- */
   fake_reset();
   fake.open_nt = (NTSTATUS)0xC0000022L;            /* STATUS_ACCESS_DENIED */
   CHECK(!pan_wddm_kmod_bo_import_shared_global_handle(
            dev, FAKE_BOARD_D3D11_HGLOBAL, NULL));
   CHECK(fake.query_calls == 1 && fake.open_calls == 1);
   CHECK(fake.destroy_calls == 0);                  /* 打开失败时 hResource 为 0 */

   /* ---- 4a. 分配个数不是 1：不打开 ---- */
   fake_reset();
   fake.num_allocations = 2;
   CHECK(!pan_wddm_kmod_bo_import_shared_global_handle(
            dev, FAKE_BOARD_D3D11_HGLOBAL, NULL));
   CHECK(fake.open_calls == 0 && fake.destroy_calls == 0);

   /* ---- 4b. 资源级私有数据为 0 与 55 字节：都在打开之前拒绝 ---- */
   fake_reset();
   fake.res_priv_size = 0;
   CHECK(!pan_wddm_kmod_bo_import_shared_global_handle(
            dev, FAKE_BOARD_D3D11_HGLOBAL, NULL));
   CHECK(fake.open_calls == 0 && fake.destroy_calls == 0);
   fake_reset();
   fake.res_priv_size = 55;
   CHECK(!pan_wddm_kmod_bo_import_shared_global_handle(
            dev, FAKE_BOARD_D3D11_HGLOBAL, NULL));
   CHECK(fake.open_calls == 0 && fake.destroy_calls == 0);

   /* ---- 4c. 魔数错：打开之后核对失败，关掉这次打开的资源 ---- */
   fake_reset();
   fake.surf.Magic = 0x12345678u;
   CHECK(!pan_wddm_kmod_bo_import_shared_global_handle(
            dev, FAKE_BOARD_D3D11_HGLOBAL, NULL));
   CHECK(fake.open_calls == 1);
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   CHECK(fake.destroy_count == 0 && fake.destroy_alloc == 0);

   /* ---- 4d. Modifier 为 AFBC 0x0800000000000051 而格式 87 不在 AFBC 表：
    *      按 NT 句柄一路同一原因拒绝，关掉这次打开的资源 ---- */
   fake_reset();
   fake.surf.Modifier = RKG_SURF_MOD_AFBC;
   CHECK(fake.surf.Format == FAKE_DXGI_FORMAT_BGRA8_UNORM);
   CHECK(!pan_wddm_kmod_bo_import_shared_global_handle(
            dev, FAKE_BOARD_D3D11_HGLOBAL, NULL));
   CHECK(fake.open_calls == 1);
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);
   CHECK(fake.destroy_count == 0);

   /* ---- 4e. 行距不是 256 的倍数：同一路的行距核对同样拒绝 ---- */
   fake_reset();
   fake.surf.Pitch = 320;
   CHECK(!pan_wddm_kmod_bo_import_shared_global_handle(
            dev, FAKE_BOARD_D3D11_HGLOBAL, NULL));
   CHECK(fake.open_calls == 1);
   CHECK(fake.destroy_calls == 1 && fake.destroy_resource == FAKE_HRESOURCE);

   /* ---- 入参检查：设备为空同样拒绝，不调传输 ---- */
   fake_reset();
   CHECK(!pan_wddm_kmod_bo_import_shared_global_handle(
            NULL, FAKE_BOARD_D3D11_HGLOBAL, NULL));
   CHECK(fake.query_calls == 0 && fake.open_calls == 0);

   pan_kmod_dev_destroy(dev);

   printf("pan_wddm_kmod_share_global_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
