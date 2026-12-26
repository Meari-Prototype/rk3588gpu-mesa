/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 可共享分配、导出与键控互斥原语的 PC 单测（meson test，仅 x64 host）。用真的
 * pan_wddm_kmod.c / pan_kmod.c（链 libpankmod_lib），传输层换成下面这张假表：
 * 建分配、按资源销毁、ShareObjects、取得与释放键控互斥都记收到的参数、按用例
 * 回值；Escape 什么都不做（DEV_QUERY 的 buf 全 0 = status 0 = 成功）。
 *
 * 覆盖：
 *   1. NT 建法：CreateAllocation 的 Flags 整值为 0x43（CreateResource |
 *      CreateShared | NtSecuritySharing）；资源级私有数据长度与内容原样交给内核；
 *      分配级 48 字节与不共享的建法逐字节相同；NT 共享不回全局句柄；最后一次
 *      放按资源销毁（句柄表为空、hResource 为内核回的值）。
 *   2. KMT 建法：Flags 为 0x3，交回内核给的全局句柄（取开发板
 *      IDXGIResource::GetSharedHandle 的 0x400000c2）；销毁方式同上。建出的 BO
 *      登记在句柄表里：按分配句柄再导入回同一 BO、引用 2，放两次才销毁。
 *   3. 建法的拒绝：资源级私有数据为空、短于 RKG_SURF_PRIV、超过上限；内核建
 *      失败；内核没回资源句柄（已建的分配按句柄表销毁，不泄漏）。
 *   3a. 运行时私有数据：资源级私有数据带合格描述块时另交 280 字节（堆块、资源块
 *      与"按堆打开"标志），只带头部或描述块核对不过时不交；系统 D3D12 运行时表外
 *      （不同生成号）或读不到版本时也不交，分配照建，原因只写一次（按计数核）。
 *      同族未核实的修订号：本进程的比对结论为 EQUAL 且记在当前版本上时照写（与
 *      核实版本下逐字相同），还没有结论、结论记在另一个修订号上、结论为 DIFFERENT
 *      时不写；结论先到先得；核实版本下结论为 DIFFERENT 也照写。
 *   4. 导出：ShareObjects 收到 1 个对象、资源句柄、给定的 access、名字原文与
 *      安全属性指针；Attributes 恒为 0，bInheritHandle 为真时也不带 OBJ_INHERIT
 *      （导出的句柄由驱动留存，继承位只给交给应用的副本）；access 为 0 时取
 *      GENERIC_ALL；匿名导出；撞名、
 *      其它失败与传输缺入口被拒；KMT 建的 BO 与普通建法的 BO 被拒（全局句柄的分配导不出 NT 句柄）。
 *   5. 键控互斥：超时 0 / 5000 / UINT32_MAX 对应的 pTimeout（0、-50000000、
 *      NULL）；取得的 FenceValue 取开发板 km_fact 的 1；STATUS_TIMEOUT →
 *      -ETIMEDOUT；设备移除 → -ENODEV；其余失败回 -1；释放把键与新值交给内核。
 *
 * 每次拒绝都要求：不调用 ShareObjects、不留下 BO。
 * 文档：UMC-KMOD-DEV
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/macros.h"   /* MIN2 */

#include "pan_kmod.h"
#include "pan_wddm_xport.h"
#include "pan_wddm_kmod.h"
#include "rk3588gpu_wddm.h"   /* RKG_SURF_PRIV / RKG_ALLOC_PRIV2：-I driver/ */
#include "pan_wddm_shared_desc.h"   /* 资源级私有数据的长度（头部 + 描述块） */
#include "pan_wddm_rt_priv.h"       /* 运行时私有数据的格式 */
#include "pan_wddm_rt_version.h"    /* 系统运行时的版本（单测替换） */

/* 开发板 System32\D3D12Core.dll 的版本（ARM64X ），在版本表内 */
static const struct pan_wddm_rt_version board_runtime = {
   .found = true,
   .ms = 0x000A0000u,
   .ls = 0x65F424F1u,
   .path = "C:\\Windows\\System32\\D3D12Core.dll",
};

/* 句柄与返回码用开发板实测值：全局共享句柄、打开带键控互斥的资源时的资源句柄与
 * 键控互斥句柄、取得的 FenceValue 都取自 km_fact 一行
。分配句柄开发板没有单独打出，
 * 取同一类句柄的形状（0x40002c40）。 */
#define FAKE_BOARD_HGLOBAL     0x400000c2u
#define FAKE_BOARD_HRESOURCE   0x80002d80u
#define FAKE_BOARD_HALLOC      0x40002c40u
#define FAKE_BOARD_HKEYED      0x40003780u
#define FAKE_BOARD_HSYNC       0x400037c0u
#define FAKE_BOARD_FENCE_VALUE 1ull

/* 导出交回的 NT 句柄：不可能撞上真句柄的固定值，断言只比它 */
#define FAKE_EXPORTED_NT ((void *)(uintptr_t)0x00000000abcd1234ull)

/* 安全属性：指针原样交给传输（断言假传输收到同一个指针）；bInheritHandle 不影响
 * OBJECT_ATTRIBUTES.Attributes（恒为 0，不带 OBJ_INHERIT）。安全描述符只透传、
 * 不解引用，取一个固定值 */
static SECURITY_ATTRIBUTES sa_inherit = {
   .nLength = sizeof(SECURITY_ATTRIBUTES),
   .lpSecurityDescriptor = (void *)(uintptr_t)0x00000000deadbeefull,
   .bInheritHandle = TRUE,
};
static SECURITY_ATTRIBUTES sa_no_inherit = {
   .nLength = sizeof(SECURITY_ATTRIBUTES),
   .lpSecurityDescriptor = (void *)(uintptr_t)0x00000000deadbeefull,
   .bInheritHandle = FALSE,
};

/* OBJ_INHERIT 的取值 [SDK: shared/ntdef.h 的 OBJ_INHERIT 0x00000002L] */
#define FAKE_OBJ_INHERIT 0x00000002u

/* 分配大小 256 KiB：开发板 D3D11 建的 256x256 共享纹理就是这个分配大小 */
#define FAKE_BO_SIZE 0x40000ull

/* dxgkrnl 与内核对入参的两种返回码：超时与设备移除 */
#define FAKE_STATUS_TIMEOUT      ((NTSTATUS)0x00000102L)
#define FAKE_STATUS_DEVICE_REMOVED ((NTSTATUS)0xC00002B6L)
#define FAKE_STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
/* 同名对象已存在 [SDK: shared/ntstatus.h 的 STATUS_OBJECT_NAME_COLLISION] */
#define FAKE_STATUS_OBJECT_NAME_COLLISION ((NTSTATUS)0xC0000035L)

static struct {
   /* 可编程的调用结果 */
   NTSTATUS create_nt, destroy_nt, share_nt, acquire_nt, release_nt;
   D3DKMT_HANDLE h_allocation, h_resource, h_global;
   void *share_out;            /* 导出成功时回给调用方的 NT 句柄 */
   uint64_t acquire_fence;     /* 取得成功时内核回的 GPU 同步对象值 */

   /* 记录：建分配 */
   unsigned create_calls;
   UINT create_device;
   uint32_t create_flags;      /* D3DKMT_CREATEALLOCATIONFLAGS 四个字节的整值 */
   const void *create_res_priv;
   uint32_t create_res_priv_size;
   uint8_t res_priv_copy[PAN_WDDM_SHARED_PRIV_MAX];
   /* 运行时私有数据：指针是否为空、长度与原文 */
   bool create_rt_ptr;
   uint32_t create_rt_size;
   uint8_t rt_priv_copy[PAN_WDDM_RT_PRIV_BYTES];
   uint32_t create_num_allocations;
   uint32_t alloc_priv_size;
   uint8_t alloc_priv[PAN_WDDM_SHARED_ALLOC_PRIV_BYTES];

   /* 记录：销毁 */
   unsigned destroy_calls;
   D3DKMT_HANDLE destroy_resource;
   UINT destroy_count;
   D3DKMT_HANDLE destroy_alloc;
   uint64_t destroy_rt;

   /* 记录：导出 */
   unsigned share_calls;
   uint32_t share_count;
   uint32_t share_object;
   uint32_t share_access;
   const uint16_t *share_name;
   const void *share_security;
   uint32_t share_attributes;   /* OBJECT_ATTRIBUTES.Attributes */

   /* 记录：键控互斥 */
   unsigned acquire_calls, release_calls;
   uint32_t km_handle;
   uint64_t km_key;
   const int64_t *km_timeout;
   int64_t km_timeout_value;
   uint64_t km_fence_in;
   uint64_t km_fence_out;
} fake;

static NTSTATUS
fake_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   (void)ctx; (void)args; (void)hcontext;
   return 0;   /* DEV_QUERY：buf 全 0 = status 0 = 成功 */
}

static NTSTATUS
fake_create_allocation2(void *ctx, D3DKMT_CREATEALLOCATION *args)
{
   (void)ctx;

   fake.create_calls++;
   fake.create_device = args->hDevice;
   /* Flags 是 32 位位域结构（没有 .Value），按四个字节读整值 */
   memcpy(&fake.create_flags, &args->Flags, sizeof(fake.create_flags));
   fake.create_num_allocations = args->NumAllocations;
   fake.create_res_priv = args->pPrivateDriverData;
   fake.create_res_priv_size = args->PrivateDriverDataSize;
   if (args->pPrivateDriverData != NULL &&
       args->PrivateDriverDataSize <= sizeof(fake.res_priv_copy))
      memcpy(fake.res_priv_copy, args->pPrivateDriverData,
             args->PrivateDriverDataSize);
   fake.create_rt_ptr = args->pPrivateRuntimeData != NULL;
   fake.create_rt_size = args->PrivateRuntimeDataSize;
   if (args->pPrivateRuntimeData != NULL &&
       args->PrivateRuntimeDataSize <= sizeof(fake.rt_priv_copy))
      memcpy(fake.rt_priv_copy, args->pPrivateRuntimeData,
             args->PrivateRuntimeDataSize);
   if (args->NumAllocations == 1 && args->pAllocationInfo2 != NULL) {
      fake.alloc_priv_size = args->pAllocationInfo2[0].PrivateDriverDataSize;
      if (args->pAllocationInfo2[0].pPrivateDriverData != NULL)
         memcpy(fake.alloc_priv, args->pAllocationInfo2[0].pPrivateDriverData,
                MIN2(fake.alloc_priv_size, (uint32_t)sizeof(fake.alloc_priv)));
   }

   if (fake.create_nt != 0)
      return fake.create_nt;

   if (args->NumAllocations == 1 && args->pAllocationInfo2 != NULL)
      args->pAllocationInfo2[0].hAllocation = fake.h_allocation;
   /* 内核只在请求了对应标志时回这两个句柄 */
   if (args->Flags.CreateResource)
      args->hResource = fake.h_resource;
   if (args->Flags.CreateShared && !args->Flags.NtSecuritySharing)
      args->hGlobalShare = fake.h_global;
   return 0;
}

static NTSTATUS
fake_destroy_allocation2(void *ctx, D3DKMT_DESTROYALLOCATION2 *args,
                         uint64_t h_rt_resource)
{
   (void)ctx;

   fake.destroy_calls++;
   fake.destroy_resource = args->hResource;
   fake.destroy_count = args->AllocationCount;
   fake.destroy_alloc = (args->phAllocationList && args->AllocationCount)
                           ? args->phAllocationList[0] : 0;
   fake.destroy_rt = h_rt_resource;
   return fake.destroy_nt;
}

static NTSTATUS
fake_share_objects(void *ctx, struct pan_wddm_share_objects_args *args)
{
   (void)ctx;

   fake.share_calls++;
   fake.share_count = args->count;
   fake.share_object = args->objects != NULL ? args->objects[0] : 0;
   fake.share_access = args->desired_access;
   fake.share_name = args->name;
   fake.share_security = args->security_attributes;
   fake.share_attributes = args->attributes;
   if (fake.share_nt != 0)
      return fake.share_nt;

   args->nt_handle = fake.share_out;
   return 0;
}

static NTSTATUS
fake_acquire_keyed_mutex2(void *ctx, struct pan_wddm_keyed_mutex_args *args)
{
   (void)ctx;

   fake.acquire_calls++;
   fake.km_handle = args->h_keyed_mutex;
   fake.km_key = args->key;
   fake.km_timeout = args->timeout_100ns;
   fake.km_timeout_value =
      args->timeout_100ns != NULL ? args->timeout_100ns[0] : 0;
   /* 成功类状态（含 STATUS_ABANDONED）同样交回 FenceValue；失败时调用方不读 */
   args->fence_value = fake.acquire_fence;
   return fake.acquire_nt;
}

static NTSTATUS
fake_release_keyed_mutex2(void *ctx, struct pan_wddm_keyed_mutex_args *args)
{
   (void)ctx;

   fake.release_calls++;
   fake.km_handle = args->h_keyed_mutex;
   fake.km_key = args->key;
   fake.km_fence_in = args->fence_value;
   return fake.release_nt;
}

/* 下面四项本次的路径不该调到（不映射、不释放、不预留 GPU 地址，也不解锁），
 * 只把表填满，避免是 NULL 时被别的路径按"入口缺席"拒绝 */
static NTSTATUS
fake_unlock2(void *ctx, D3DKMT_UNLOCK2 *args)
{
   (void)ctx; (void)args;
   return 0;
}

static NTSTATUS
fake_map_va(void *ctx, D3DDDI_MAPGPUVIRTUALADDRESS *args)
{
   (void)ctx; (void)args;
   return 0;
}

static NTSTATUS
fake_free_va(void *ctx, D3DKMT_FREEGPUVIRTUALADDRESS *args)
{
   (void)ctx; (void)args;
   return 0;
}

static NTSTATUS
fake_reserve_va(void *ctx, D3DDDI_RESERVEGPUVIRTUALADDRESS *args)
{
   (void)ctx; (void)args;
   return 0;
}

static struct pan_wddm_xport xp;

/* 分配器：pan_wddm_kmod_dev_create_with_xport 不替调用方作为最后的处理，假传输这条路由
 * 测试自己给 */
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
   xp.create_allocation2 = fake_create_allocation2;
   xp.destroy_allocation2 = fake_destroy_allocation2;
   xp.share_objects = fake_share_objects;
   xp.acquire_keyed_mutex2 = fake_acquire_keyed_mutex2;
   xp.release_keyed_mutex2 = fake_release_keyed_mutex2;
   xp.map_gpu_virtual_address = fake_map_va;
   xp.free_gpu_virtual_address = fake_free_va;
   xp.reserve_gpu_virtual_address = fake_reserve_va;
}

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 资源级私有数据：头部取开发板 D3D11 建的 256x256 共享纹理的读数
 * （pitch=1024、format=87、mips=1、array=1、samples=1），之后接一份描述块。
 * 内容只要与交给内核的逐字节相同即可，布局由打开方核。 */
static uint8_t res_priv[PAN_WDDM_SHARED_PRIV_BYTES];

static void
res_priv_fill(void)
{
   RKG_SURF_PRIV head;

   memset(&head, 0, sizeof(head));
   head.Magic = RKG_SURF_PRIV_MAGIC;
   head.Version = RKG_SURF_PRIV_VERSION;
   head.Width = 256;
   head.Height = 256;
   head.Pitch = 1024;
   head.Format = 87;   /* DXGI_FORMAT_B8G8R8A8_UNORM */
   head.MipLevels = 1;
   head.ArraySize = 1;
   head.SampleCount = 1;
   head.Modifier = 0;

   memset(res_priv, 0, sizeof(res_priv));
   memcpy(res_priv, &head, sizeof(head));
   /* 描述块留全 0：本次只核对"原样交给内核"，内容由打包函数填 */
}

/* 每个用例开始前把可编程的字段与记录清零 */
static void
fake_reset(void)
{
   memset(&fake, 0, sizeof(fake));
   fake.h_allocation = FAKE_BOARD_HALLOC;
   fake.h_resource = FAKE_BOARD_HRESOURCE;
   fake.h_global = FAKE_BOARD_HGLOBAL;
   fake.share_out = FAKE_EXPORTED_NT;
   fake.acquire_fence = FAKE_BOARD_FENCE_VALUE;
   xp_fill();
}

/* 建一块 NT 共享的分配，用完由调用方放掉 */
static struct pan_kmod_bo *
alloc_nt(struct pan_kmod_dev *dev)
{
   uint32_t global = 0xdeadbeefu;
   struct pan_kmod_bo *bo =
      pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                    (uint32_t)sizeof(res_priv), &global);

   CHECK(bo != NULL);
   CHECK(global == 0);
   return bo;
}

static void
test_alloc_nt(struct pan_kmod_dev *dev)
{
   struct pan_kmod_bo *bo;
   uint32_t global = 0xdeadbeefu;

   /* ---- 1. NT 建法 ---- */
   fake_reset();
   res_priv_fill();
   bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                      (uint32_t)sizeof(res_priv), &global);
   CHECK(bo != NULL);
   if (!bo)
      return;
   CHECK(fake.create_calls == 1);
   CHECK(fake.create_flags ==
         (0x1u /* CreateResource */ | 0x2u /* CreateShared */ |
          0x40u /* NtSecuritySharing */));
   CHECK(fake.create_num_allocations == 1);
   CHECK(fake.create_res_priv == (const void *)res_priv);
   CHECK(fake.create_res_priv_size == sizeof(res_priv));
   CHECK(memcmp(fake.res_priv_copy, res_priv, sizeof(res_priv)) == 0);
   CHECK(fake.alloc_priv_size == PAN_WDDM_SHARED_ALLOC_PRIV_BYTES);
   CHECK(bo->handle == FAKE_BOARD_HALLOC);
   CHECK(bo->size == FAKE_BO_SIZE);
   CHECK(global == 0);   /* NT 共享不回全局句柄 */

   /* 最后一次放：按资源销毁，句柄表为空 */
   pan_kmod_bo_put(bo);
   CHECK(fake.destroy_calls == 1);
   CHECK(fake.destroy_resource == FAKE_BOARD_HRESOURCE);
   CHECK(fake.destroy_count == 0);
   CHECK(fake.destroy_alloc == 0);

   /* ---- 2. KMT 建法：Flags 0x3，交回全局句柄 ---- */
   fake_reset();
   res_priv_fill();
   global = 0xdeadbeefu;
   bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, false, res_priv,
                                      (uint32_t)sizeof(res_priv), &global);
   CHECK(bo != NULL);
   CHECK(fake.create_flags == 0x3u);
   CHECK(global == FAKE_BOARD_HGLOBAL);
   /* 建出的 BO 登记在句柄表里：同一进程按分配句柄再导入时命中它、加引用，
    * 不另建第二个 BO；放掉导入的那次引用不销毁 */
   if (bo) {
      struct pan_kmod_bo *again =
         pan_kmod_bo_import_wddm(dev, bo->handle, FAKE_BO_SIZE, false, NULL, 0);

      CHECK(again == bo);
      CHECK(p_atomic_read(&bo->refcnt) == 2);
      if (again)
         pan_kmod_bo_put(again);
      CHECK(fake.destroy_calls == 0);
      pan_kmod_bo_put(bo);
   }
   CHECK(fake.destroy_calls == 1);
   CHECK(fake.destroy_resource == FAKE_BOARD_HRESOURCE);

   /* out_global_share 可为 NULL */
   fake_reset();
   bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, false, res_priv,
                                      (uint32_t)sizeof(res_priv), NULL);
   CHECK(bo != NULL);
   if (bo)
      pan_kmod_bo_put(bo);
}

static void
test_alloc_shared_alloc_priv(struct pan_kmod_dev *dev)
{
   struct pan_kmod_bo *bo;
   uint8_t shared_alloc[PAN_WDDM_SHARED_ALLOC_PRIV_BYTES];
   uint32_t global;

   /* 可共享建法的分配级私有数据（RKG_ALLOC_PRIV2）与不共享的建法逐字节相同 */
   fake_reset();
   res_priv_fill();
   bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                      (uint32_t)sizeof(res_priv), &global);
   CHECK(bo != NULL);
   CHECK(fake.alloc_priv_size == PAN_WDDM_SHARED_ALLOC_PRIV_BYTES);
   memcpy(shared_alloc, fake.alloc_priv, sizeof(shared_alloc));
   if (bo)
      pan_kmod_bo_put(bo);

   /* 不共享的建法走同一个入口，资源级私有数据为空、Flags 全 0 */
   fake_reset();
   bo = pan_kmod_bo_alloc(dev, NULL, FAKE_BO_SIZE, 0);
   CHECK(bo != NULL);
   CHECK(fake.create_flags == 0);
   CHECK(fake.create_res_priv == NULL && fake.create_res_priv_size == 0);
   CHECK(fake.alloc_priv_size == PAN_WDDM_SHARED_ALLOC_PRIV_BYTES);
   CHECK(memcmp(shared_alloc, fake.alloc_priv, sizeof(shared_alloc)) == 0);
   if (bo)
      pan_kmod_bo_put(bo);
   /* 不共享的分配按句柄表销毁 */
   CHECK(fake.destroy_calls == 1);
   CHECK(fake.destroy_resource == 0);
   CHECK(fake.destroy_count == 1 && fake.destroy_alloc == FAKE_BOARD_HALLOC);
}

static void
test_alloc_shared_reject(struct pan_kmod_dev *dev)
{
   struct pan_kmod_bo *bo;
   uint32_t global;

   /* 资源级私有数据为空 */
   fake_reset();
   global = 0xdeadbeefu;
   bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, NULL, 0,
                                      &global);
   CHECK(bo == NULL);
   CHECK(fake.create_calls == 0);
   CHECK(global == 0);

   /* 短于 RKG_SURF_PRIV：打开方读不到头部 */
   fake_reset();
   bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                      (uint32_t)sizeof(RKG_SURF_PRIV) - 1, NULL);
   CHECK(bo == NULL);
   CHECK(fake.create_calls == 0);

   /* 超过打开方接受的上限 */
   fake_reset();
   bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                      PAN_WDDM_SHARED_PRIV_MAX + 1, NULL);
   CHECK(bo == NULL);
   CHECK(fake.create_calls == 0);

   /* 内核建失败 */
   fake_reset();
   fake.create_nt = FAKE_STATUS_INVALID_PARAMETER;
   bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                      (uint32_t)sizeof(res_priv), NULL);
   CHECK(bo == NULL);
   CHECK(fake.create_calls == 1);
   CHECK(fake.destroy_calls == 0);

   /* 内核没回资源句柄：刚建的分配按句柄表销毁，不留给调用方 */
   fake_reset();
   fake.h_resource = 0;
   bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                      (uint32_t)sizeof(res_priv), NULL);
   CHECK(bo == NULL);
   CHECK(fake.create_calls == 1);
   CHECK(fake.destroy_calls == 1);
   CHECK(fake.destroy_count == 1);
   CHECK(fake.destroy_alloc == FAKE_BOARD_HALLOC);
}

/* 导出用的对象名：UTF-16（Windows 的 wchar_t），按规范逐字比较 */
static const uint16_t share_name[] = {
   'L', 'o', 'c', 'a', 'l', '\\', 'v', 'k', 'i', 'n', 't', 'e', 'r', 'o', 'p', 0
};

static void
test_share_nt(struct pan_kmod_dev *dev)
{
   struct pan_kmod_bo *bo, *plain;
   void *nt_handle = (void *)(uintptr_t)0x1234;
   int ret;

   /* ---- 正常导出：1 个对象、资源句柄、给定的 access、名字与安全属性 ---- */
   fake_reset();
   res_priv_fill();
   bo = alloc_nt(dev);
   if (!bo)
      return;

   ret = pan_wddm_kmod_bo_share_nt(dev, bo, &sa_inherit, share_name,
                                   0x10000000u /* GENERIC_ALL */, &nt_handle);
   CHECK(ret == 0);
   CHECK(fake.share_calls == 1);
   CHECK(fake.share_count == 1);
   CHECK(fake.share_object == FAKE_BOARD_HRESOURCE);
   CHECK(fake.share_access == 0x10000000u);
   CHECK(fake.share_name == share_name);
   CHECK(fake.share_name != NULL &&
         memcmp(fake.share_name, share_name, sizeof(share_name)) == 0);
   CHECK(fake.share_security == &sa_inherit);
   /* bInheritHandle 为真：留存的句柄仍不可继承，Attributes 不带 OBJ_INHERIT */
   CHECK(fake.share_attributes == 0);
   CHECK((fake.share_attributes & FAKE_OBJ_INHERIT) == 0);
   CHECK(nt_handle == FAKE_EXPORTED_NT);

   /* bInheritHandle 为假：Attributes 为 0，安全属性指针照传 */
   fake.share_calls = 0;
   fake.share_attributes = 0xFFFFFFFFu;
   ret = pan_wddm_kmod_bo_share_nt(dev, bo, &sa_no_inherit, share_name,
                                   0x10000000u, &nt_handle);
   CHECK(ret == 0);
   CHECK(fake.share_calls == 1);
   CHECK(fake.share_security == &sa_no_inherit);
   CHECK(fake.share_attributes == 0);

   /* access 为 0 时取 GENERIC_ALL（应用的 dwAccess 允许为 0）；pAttributes 为空时
    * Attributes 为 0（子进程不继承） */
   fake.share_calls = 0;
   fake.share_attributes = 0xFFFFFFFFu;
   nt_handle = NULL;
   ret = pan_wddm_kmod_bo_share_nt(dev, bo, NULL, share_name, 0, &nt_handle);
   CHECK(ret == 0);
   CHECK(fake.share_calls == 1);
   CHECK(fake.share_access == 0x10000000u);
   CHECK(fake.share_attributes == 0);
   CHECK(nt_handle == FAKE_EXPORTED_NT);

   /* 匿名导出：名字为空 */
   fake.share_calls = 0;
   ret = pan_wddm_kmod_bo_share_nt(dev, bo, NULL, NULL, 0x10000000u, &nt_handle);
   CHECK(ret == 0);
   CHECK(fake.share_name == NULL && fake.share_security == NULL);

   /* 撞名：同名对象已存在，系统回 STATUS_OBJECT_NAME_COLLISION，回 -1、不交句柄
    * （vkAllocateMemory 据此失败） */
   fake.share_calls = 0;
   fake.share_nt = FAKE_STATUS_OBJECT_NAME_COLLISION;
   nt_handle = (void *)(uintptr_t)0x1234;
   ret = pan_wddm_kmod_bo_share_nt(dev, bo, &sa_inherit, share_name,
                                   0x10000000u, &nt_handle);
   CHECK(ret == -1);
   CHECK(nt_handle == NULL);
   CHECK(fake.share_calls == 1);

   /* 导出失败：回 -1，不交句柄 */
   fake.share_calls = 0;
   fake.share_nt = FAKE_STATUS_INVALID_PARAMETER;
   nt_handle = (void *)(uintptr_t)0x1234;
   ret = pan_wddm_kmod_bo_share_nt(dev, bo, NULL, share_name, 0x10000000u,
                                   &nt_handle);
   CHECK(ret == -1);
   CHECK(nt_handle == NULL);
   CHECK(fake.share_calls == 1);

   /* 传输没有 ShareObjects 入口（回调传输的形态） */
   fake.share_nt = 0;
   fake.share_calls = 0;
   xp.share_objects = NULL;
   ret = pan_wddm_kmod_bo_share_nt(dev, bo, NULL, NULL, 0x10000000u, &nt_handle);
   CHECK(ret == -1);
   CHECK(fake.share_calls == 0);
   xp_fill();

   pan_kmod_bo_put(bo);

   /* ---- 拒收：KMT 建的 BO 与普通建法的 BO 导不出 NT 句柄 ---- */
   fake_reset();
   bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, false, res_priv,
                                      (uint32_t)sizeof(res_priv), NULL);
   CHECK(bo != NULL);
   fake.share_calls = 0;
   ret = pan_wddm_kmod_bo_share_nt(dev, bo, NULL, NULL, 0x10000000u, &nt_handle);
   CHECK(ret == -1);
   CHECK(fake.share_calls == 0);
   if (bo)
      pan_kmod_bo_put(bo);

   fake_reset();
   plain = pan_kmod_bo_alloc(dev, NULL, FAKE_BO_SIZE, 0);
   CHECK(plain != NULL);
   fake.share_calls = 0;
   ret = pan_wddm_kmod_bo_share_nt(dev, plain, NULL, NULL, 0x10000000u,
                                   &nt_handle);
   CHECK(ret == -1);
   CHECK(fake.share_calls == 0);
   if (plain)
      pan_kmod_bo_put(plain);

   /* 参数不合法 */
   CHECK(pan_wddm_kmod_bo_share_nt(NULL, NULL, NULL, NULL, 0, NULL) == -1);
}

static void
test_keyed_mutex(struct pan_kmod_dev *dev)
{
   uint64_t fence = 0;
   int ret;

   /* ---- 取得：三种超时 ---- */
   fake_reset();
   ret = pan_wddm_kmod_keyed_mutex_acquire(dev, FAKE_BOARD_HKEYED, 0, 0, &fence);
   CHECK(ret == 0);
   CHECK(fake.acquire_calls == 1);
   CHECK(fake.km_handle == FAKE_BOARD_HKEYED);
   CHECK(fake.km_key == 0);
   CHECK(fake.km_timeout != NULL && fake.km_timeout_value == 0);
   CHECK(fence == FAKE_BOARD_FENCE_VALUE);   /* 开发板 km_fact 的 FenceValue=1 */

   fake.km_timeout = NULL;
   fake.km_timeout_value = 0;
   ret = pan_wddm_kmod_keyed_mutex_acquire(dev, FAKE_BOARD_HKEYED, 0, 5000,
                                           &fence);
   CHECK(ret == 0);
   CHECK(fake.km_timeout != NULL);
   CHECK(fake.km_timeout_value == -50000000);   /* 5000 ms 换成负的 100 ns 单位 */

   fake.km_timeout = (const int64_t *)(uintptr_t)0x1;   /* 先置非空 */
   ret = pan_wddm_kmod_keyed_mutex_acquire(dev, FAKE_BOARD_HKEYED, 0, UINT32_MAX,
                                           &fence);
   CHECK(ret == 0);
   CHECK(fake.km_timeout == NULL);   /* 无限：pTimeout 传 NULL */

   /* 超时与设备移除的返回码 */
   fake.acquire_nt = FAKE_STATUS_TIMEOUT;
   ret = pan_wddm_kmod_keyed_mutex_acquire(dev, FAKE_BOARD_HKEYED, 0, 0, &fence);
   CHECK(ret == -ETIMEDOUT);

   fake.acquire_nt = FAKE_STATUS_DEVICE_REMOVED;
   ret = pan_wddm_kmod_keyed_mutex_acquire(dev, FAKE_BOARD_HKEYED, 0, 0, &fence);
   CHECK(ret == -ENODEV);

   fake.acquire_nt = FAKE_STATUS_INVALID_PARAMETER;
   ret = pan_wddm_kmod_keyed_mutex_acquire(dev, FAKE_BOARD_HKEYED, 0, 0, &fence);
   CHECK(ret == -1);

   /* 参数与入口 */
   fake.acquire_calls = 0;
   CHECK(pan_wddm_kmod_keyed_mutex_acquire(dev, 0, 0, 0, &fence) == -1);
   CHECK(fake.acquire_calls == 0);
   CHECK(pan_wddm_kmod_keyed_mutex_acquire(dev, FAKE_BOARD_HKEYED, 0, 0, NULL) ==
         -1);
   CHECK(pan_wddm_kmod_keyed_mutex_acquire(NULL, FAKE_BOARD_HKEYED, 0, 0,
                                           &fence) == -1);
   xp.acquire_keyed_mutex2 = NULL;
   CHECK(pan_wddm_kmod_keyed_mutex_acquire(dev, FAKE_BOARD_HKEYED, 0, 0, &fence) ==
         -1);
   xp_fill();

   /* ---- 释放：键与新值交给内核（取得的 FenceValue 加一） ---- */
   fake_reset();
   ret = pan_wddm_kmod_keyed_mutex_release(dev, FAKE_BOARD_HKEYED, 1,
                                           FAKE_BOARD_FENCE_VALUE + 1);
   CHECK(ret == 0);
   CHECK(fake.release_calls == 1);
   CHECK(fake.km_handle == FAKE_BOARD_HKEYED);
   CHECK(fake.km_key == 1);
   CHECK(fake.km_fence_in == FAKE_BOARD_FENCE_VALUE + 1);

   fake.release_nt = FAKE_STATUS_DEVICE_REMOVED;
   CHECK(pan_wddm_kmod_keyed_mutex_release(dev, FAKE_BOARD_HKEYED, 1, 2) ==
         -ENODEV);

   fake.release_nt = FAKE_STATUS_INVALID_PARAMETER;
   CHECK(pan_wddm_kmod_keyed_mutex_release(dev, FAKE_BOARD_HKEYED, 1, 2) == -1);

   /* ---- 持有方遗弃（开发板实测 km_abandon_fact）：遗弃前最后一次取得回 0、
    * 交回 FenceValue=3；遗弃之后取得回 0x80、交回 FenceValue=0。遗弃一段按没有
    * 取得处理：返回 -EOWNERDEAD，*out_fence 保持调用前的值 ---- */
   fake_reset();
   fake.acquire_nt = 0;
   fake.acquire_fence = 3;
   fence = 0xa5a5a5a5a5a5a5a5ull;
   ret = pan_wddm_kmod_keyed_mutex_acquire(dev, FAKE_BOARD_HKEYED, 0, 2000,
                                           &fence);
   CHECK(ret == 0);
   CHECK(fence == 3);

   fake.acquire_nt = (NTSTATUS)0x00000080u;
   fake.acquire_fence = 0;
   fence = 0xa5a5a5a5a5a5a5a5ull;
   ret = pan_wddm_kmod_keyed_mutex_acquire(dev, FAKE_BOARD_HKEYED, 0, 2000,
                                           &fence);
   CHECK(ret == -EOWNERDEAD);
   CHECK(fence == 0xa5a5a5a5a5a5a5a5ull);
   CHECK(fake.release_calls == 0);   /* 原语自己不释放 */

   /* 遗弃一段的末端 STATUS_ABANDONED_WAIT_63 */
   fake.acquire_nt = (NTSTATUS)0x000000BFu;
   fence = 0xa5a5a5a5a5a5a5a5ull;
   ret = pan_wddm_kmod_keyed_mutex_acquire(dev, FAKE_BOARD_HKEYED, 0, 2000,
                                           &fence);
   CHECK(ret == -EOWNERDEAD);
   CHECK(fence == 0xa5a5a5a5a5a5a5a5ull);

   /* ---- 两个原语对各状态的返回值（取值按 pan_wddm_keyed_mutex_status.h） ----
    * 0x80 是开发板实测：持有方遗弃后，取得交回 FenceValue=0、释放回 0x80。
    * 其余成功类状态无开发板实测，按 shared/ntstatus.h 各输入一遍。取得把遗弃
    * 一段 0x80～0xBF 视为没有取得（-EOWNERDEAD）；释放把它视为已释放，其余成功类
    * 非 0 状态视为失败（-1）。没有取得的各类不写 *out_fence */
   {
      static const struct {
         uint32_t nt;
         int acquire_ret;
         int release_ret;
      } cases[] = {
         { 0x00000000u, 0, 0 },
         { 0x00000080u, -EOWNERDEAD, 0x80 },
         { 0x000000BFu, -EOWNERDEAD, 0xBF },
         { 0x00000102u, -ETIMEDOUT, -1 },
         { 0x000000C0u, -1, -1 },
         { 0x00000101u, -1, -1 },
         { 0x00000103u, -1, -1 },
         { 0xC00002B6u, -ENODEV, -ENODEV },
         { 0xC000000Du, -1, -1 },
      };

      for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
         fake_reset();
         fake.acquire_fence = 0;   /* 开发板实测：遗弃后的取得交回 0 */
         fake.acquire_nt = (NTSTATUS)cases[i].nt;
         fence = UINT64_MAX;
         ret = pan_wddm_kmod_keyed_mutex_acquire(dev, FAKE_BOARD_HKEYED, 0, 2000,
                                                 &fence);
         if (ret != cases[i].acquire_ret)
            printf("acquire nt=0x%08x ret=%d expected=%d\n", cases[i].nt, ret,
                   cases[i].acquire_ret);
         CHECK(ret == cases[i].acquire_ret);
         /* 只有已取得交回 FenceValue；遗弃、超时与失败不写 *out_fence */
         if (cases[i].acquire_ret >= 0)
            CHECK(fence == 0);
         else
            CHECK(fence == UINT64_MAX);

         fake.release_nt = (NTSTATUS)cases[i].nt;
         ret = pan_wddm_kmod_keyed_mutex_release(dev, FAKE_BOARD_HKEYED, 0, 1);
         if (ret != cases[i].release_ret)
            printf("release nt=0x%08x ret=%d expected=%d\n", cases[i].nt, ret,
                   cases[i].release_ret);
         CHECK(ret == cases[i].release_ret);
         CHECK(fake.km_fence_in == 1);
      }
   }

   fake_reset();
   fake.release_calls = 0;
   CHECK(pan_wddm_kmod_keyed_mutex_release(dev, 0, 1, 2) == -1);
   CHECK(fake.release_calls == 0);
   xp.release_keyed_mutex2 = NULL;
   CHECK(pan_wddm_kmod_keyed_mutex_release(dev, FAKE_BOARD_HKEYED, 1, 2) == -1);
   xp_fill();
}

/*
 * 资源级私有数据带合格描述块时另写运行时私有数据。描述块取本驱动导出一块 256 KiB
 * 非专用内存时的取值（开发板实测 vk_export_to_d3d12 的分配大小 262144）：默认堆
 * 0x26、对齐 65536、覆盖整个堆的缓冲（资源标志 0x90）。只带头部、描述块全 0 时
 * 不写（上面 test_alloc_nt 的输入）。
 */
static void
test_alloc_shared_rt_priv(struct pan_kmod_dev *dev)
{
   struct pan_wddm_shared_desc desc;
   struct pan_kmod_bo *bo;
   uint32_t global = 0;

   /* 头部有效、描述块全 0：不带运行时私有数据 */
   fake_reset();
   res_priv_fill();
   bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                      (uint32_t)sizeof(res_priv), &global);
   CHECK(bo != NULL);
   CHECK(!fake.create_rt_ptr && fake.create_rt_size == 0);
   if (bo)
      pan_kmod_bo_put(bo);

   /* 合格的描述块：运行时私有数据 280 字节，堆块与资源块按描述块写 */
   memset(&desc, 0, sizeof(desc));
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   desc.size = (uint16_t)sizeof(desc);
   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
   desc.heap_byte_size = FAKE_BO_SIZE;
   desc.heap_alignment = 65536;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   desc.heap_flags = PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL;
   desc.resource_type = PAN_WDDM_SHARED_RT_BUFFER;
   desc.width = (uint32_t)FAKE_BO_SIZE;
   desc.buffer_byte_size = FAKE_BO_SIZE;
   desc.height = 1;
   desc.depth_or_array_size = 1;
   desc.mip_levels = 1;
   desc.sample_count = 1;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
   desc.resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE |
                         PAN_WDDM_SHARED_RF_UNORDERED_ACCESS;
   desc.plane_count = 1;
   CHECK(pan_wddm_shared_desc_check(&desc, sizeof(desc), FAKE_BO_SIZE, NULL,
                                    NULL, NULL));
   memset(res_priv, 0, sizeof(res_priv));
   memcpy(res_priv + PAN_WDDM_SHARED_HEAD_BYTES, &desc, sizeof(desc));

   fake_reset();
   bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                      (uint32_t)sizeof(res_priv), &global);
   CHECK(bo != NULL);
   CHECK(fake.create_rt_ptr && fake.create_rt_size == PAN_WDDM_RT_PRIV_BYTES);
   CHECK(pan_wddm_rt_get32(fake.rt_priv_copy, 0x68) == 0x48);
   CHECK(pan_wddm_rt_get32(fake.rt_priv_copy, 0x6C) == 6);
   CHECK(pan_wddm_rt_get32(fake.rt_priv_copy, 0x78) == (uint32_t)FAKE_BO_SIZE);
   CHECK(pan_wddm_rt_get32(fake.rt_priv_copy, 0xB0) == 0x68);
   CHECK(pan_wddm_rt_get32(fake.rt_priv_copy, 0x110) ==
         PAN_WDDM_RT_RES_INTERNAL_OPEN_AS_HEAP);
   /* 资源级私有数据仍原样交给内核 */
   CHECK(fake.create_res_priv_size == PAN_WDDM_SHARED_PRIV_BYTES);
   CHECK(memcmp(fake.res_priv_copy, res_priv, sizeof(res_priv)) == 0);
   if (bo)
      pan_kmod_bo_put(bo);

   /* 描述块的堆放不进分配（ByteSize 大于分配）：核对不过，不写运行时私有数据 */
   desc.heap_byte_size = FAKE_BO_SIZE * 2;
   memcpy(res_priv + PAN_WDDM_SHARED_HEAD_BYTES, &desc, sizeof(desc));
   fake_reset();
   bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                      (uint32_t)sizeof(res_priv), &global);
   CHECK(bo != NULL);
   CHECK(!fake.create_rt_ptr && fake.create_rt_size == 0);
   if (bo)
      pan_kmod_bo_put(bo);

   /* 系统运行时表外（不同生成号 10.0.26200.1）或读不到版本：同一份合格描述块不写
    * 运行时私有数据，分配照建、资源级私有数据照交；每次都计、只写一次原因行
    * （计数按前后差核） */
   {
      static const struct pan_wddm_rt_version unknown = {
         .found = true, .ms = 0x000A0000u, .ls = 0x66580001u,
         .path = "C:\\Windows\\System32\\D3D12Core.dll",
      };
      static const struct pan_wddm_rt_version unreadable = {
         .found = false, .failed_step = "GetFileVersionInfoSizeW",
         .error = 2, .path = "C:\\Windows\\System32\\D3D12Core.dll",
      };
      const struct pan_wddm_rt_version *cases[] = { &unknown, &unknown,
                                                    &unreadable };
      unsigned export0 = 99, keyed0 = 99, export_skips = 99, keyed_skips = 99;

      desc.heap_byte_size = FAKE_BO_SIZE;
      memcpy(res_priv + PAN_WDDM_SHARED_HEAD_BYTES, &desc, sizeof(desc));
      pan_wddm_kmod_rt_version_skips_for_test(&export0, &keyed0);
      CHECK(export0 == 0);
      for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
         pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM, cases[i]);
         fake_reset();
         bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true,
                                            res_priv, (uint32_t)sizeof(res_priv),
                                            &global);
         CHECK(bo != NULL);
         CHECK(fake.create_calls == 1);
         CHECK(!fake.create_rt_ptr && fake.create_rt_size == 0);
         CHECK(fake.create_res_priv_size == PAN_WDDM_SHARED_PRIV_BYTES);
         CHECK(memcmp(fake.res_priv_copy, res_priv, sizeof(res_priv)) == 0);
         if (bo)
            pan_kmod_bo_put(bo);
      }
      pan_wddm_kmod_rt_version_skips_for_test(&export_skips, &keyed_skips);
      CHECK(export_skips == export0 + ARRAY_SIZE(cases));
      CHECK(keyed_skips == keyed0);
      pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM,
                                       &board_runtime);

      /* 回到表内：照写 */
      fake_reset();
      bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                         (uint32_t)sizeof(res_priv), &global);
      CHECK(bo != NULL);
      CHECK(fake.create_rt_ptr && fake.create_rt_size == PAN_WDDM_RT_PRIV_BYTES);
      if (bo)
         pan_kmod_bo_put(bo);
   }

   /* 同族未核实的修订号（开发板版本的修订号加 1）：只有本进程的比对结论是 EQUAL、
    * 且记下结论时的系统运行时就是现在这一份，才写，写的字节与核实版本下逐字相同；
    * 还没有结论、结论是在另一个修订号上记的、结论为 DIFFERENT 时都不写，计入
    * export_skips。核实版本下结论为 DIFFERENT 也照写（结论只管同族） */
   {
      static const struct pan_wddm_rt_version same_family = {
         .found = true, .ms = 0x000A0000u, .ls = 0x65F424F2u,
         .path = "C:\\Windows\\System32\\D3D12Core.dll",
      };
      struct pan_wddm_rt_family_note note;
      unsigned char verified_rt[PAN_WDDM_RT_PRIV_BYTES];
      unsigned export0 = 99, keyed0 = 99, export_skips = 99, keyed_skips = 99;

      /* 核实版本下打包的 280 字节作对照 */
      pan_wddm_rt_family_reset_for_test();
      fake_reset();
      bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                         (uint32_t)sizeof(res_priv), &global);
      CHECK(bo != NULL);
      CHECK(fake.create_rt_ptr && fake.create_rt_size == PAN_WDDM_RT_PRIV_BYTES);
      memcpy(verified_rt, fake.rt_priv_copy, sizeof(verified_rt));
      if (bo)
         pan_kmod_bo_put(bo);

      pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM, &same_family);
      pan_wddm_kmod_rt_version_skips_for_test(&export0, &keyed0);

      /* 还没有结论（PENDING）：不写，计一次 */
      fake_reset();
      bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                         (uint32_t)sizeof(res_priv), &global);
      CHECK(bo != NULL);
      CHECK(!fake.create_rt_ptr && fake.create_rt_size == 0);
      CHECK(fake.create_res_priv_size == PAN_WDDM_SHARED_PRIV_BYTES);
      if (bo)
         pan_kmod_bo_put(bo);
      pan_wddm_kmod_rt_version_skips_for_test(&export_skips, &keyed_skips);
      CHECK(export_skips == export0 + 1);

      /* 与当前版本相同的 EQUAL：照写 280 字节，与核实版本下逐字相同 */
      memset(&note, 0, sizeof(note));
      note.verdict = PAN_WDDM_RT_FAMILY_EQUAL;
      note.ms = same_family.ms;
      note.ls = same_family.ls;
      note.compared = 40;
      strcpy(note.object, "buffer");
      CHECK(pan_wddm_rt_family_record(&note));
      /* 先到先得：已有结论时不改 */
      note.verdict = PAN_WDDM_RT_FAMILY_DIFFERENT;
      CHECK(!pan_wddm_rt_family_record(&note));
      CHECK(pan_wddm_rt_family_get().verdict == PAN_WDDM_RT_FAMILY_EQUAL);
      fake_reset();
      bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                         (uint32_t)sizeof(res_priv), &global);
      CHECK(bo != NULL);
      CHECK(fake.create_rt_ptr && fake.create_rt_size == PAN_WDDM_RT_PRIV_BYTES);
      CHECK(memcmp(fake.rt_priv_copy, verified_rt, sizeof(verified_rt)) == 0);
      if (bo)
         pan_kmod_bo_put(bo);
      pan_wddm_kmod_rt_version_skips_for_test(&export_skips, &keyed_skips);
      CHECK(export_skips == export0 + 1);

      /* 记下的是另一个修订号（x86 9278）的 EQUAL：不写 */
      pan_wddm_rt_family_reset_for_test();
      note.verdict = PAN_WDDM_RT_FAMILY_EQUAL;
      note.ls = 0x65F4243Eu;
      CHECK(pan_wddm_rt_family_record(&note));
      fake_reset();
      bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                         (uint32_t)sizeof(res_priv), &global);
      CHECK(bo != NULL);
      CHECK(!fake.create_rt_ptr && fake.create_rt_size == 0);
      if (bo)
         pan_kmod_bo_put(bo);
      pan_wddm_kmod_rt_version_skips_for_test(&export_skips, &keyed_skips);
      CHECK(export_skips == export0 + 2);

      /* reset 之后记 DIFFERENT：不写 */
      pan_wddm_rt_family_reset_for_test();
      CHECK(pan_wddm_rt_family_get().verdict == PAN_WDDM_RT_FAMILY_PENDING);
      memset(&note, 0, sizeof(note));
      note.verdict = PAN_WDDM_RT_FAMILY_DIFFERENT;
      note.ms = same_family.ms;
      note.ls = same_family.ls;
      note.compared = 40;
      note.bad_off = 0xD0;
      note.mine = 0x10000;
      note.theirs = 0x10001;
      strcpy(note.object, "buffer");
      CHECK(pan_wddm_rt_family_record(&note));
      fake_reset();
      bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                         (uint32_t)sizeof(res_priv), &global);
      CHECK(bo != NULL);
      CHECK(!fake.create_rt_ptr && fake.create_rt_size == 0);
      if (bo)
         pan_kmod_bo_put(bo);
      pan_wddm_kmod_rt_version_skips_for_test(&export_skips, &keyed_skips);
      CHECK(export_skips == export0 + 3);
      CHECK(keyed_skips == keyed0);

      /* 核实版本下，结论为 DIFFERENT 也照写 */
      pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM,
                                       &board_runtime);
      fake_reset();
      bo = pan_wddm_kmod_bo_alloc_shared(dev, FAKE_BO_SIZE, 0, true, res_priv,
                                         (uint32_t)sizeof(res_priv), &global);
      CHECK(bo != NULL);
      CHECK(fake.create_rt_ptr && fake.create_rt_size == PAN_WDDM_RT_PRIV_BYTES);
      CHECK(memcmp(fake.rt_priv_copy, verified_rt, sizeof(verified_rt)) == 0);
      if (bo)
         pan_kmod_bo_put(bo);
      pan_wddm_kmod_rt_version_skips_for_test(&export_skips, &keyed_skips);
      CHECK(export_skips == export0 + 3);

      pan_wddm_rt_family_reset_for_test();
   }

   res_priv_fill();
}

/* 版本读取的缓存（本机文件，不替换）：
 *   - 本进程还没有装载 D3D12Core.dll 时"本进程装载的运行时"读不到，结果不缓存；
 *     装载之后再取读到版本，之后的调用交回同一份缓存。
 *   - 系统运行时读到版本后缓存，两次调用交回同一份。
 *   - 另一种位数的系统运行时（本单测是 x64 进程，读 SysWOW64）：读到或读不到都
 *     写出步骤，不崩溃。 */
static void
test_rt_version_cache(void)
{
   const struct pan_wddm_rt_version *a, *b;
   HMODULE core;

   if (GetModuleHandleW(L"D3D12Core.dll") == NULL) {
      a = pan_wddm_rt_version_get(PAN_WDDM_RT_VERSION_LOADED);
      CHECK(!a->found && a->failed_step != NULL &&
            strcmp(a->failed_step, "GetModuleHandleW") == 0);
   }

   core = LoadLibraryW(L"D3D12Core.dll");
   if (core != NULL) {
      a = pan_wddm_rt_version_get(PAN_WDDM_RT_VERSION_LOADED);
      CHECK(a->found);
      CHECK(a->ms >> 16 == 10);
      b = pan_wddm_rt_version_get(PAN_WDDM_RT_VERSION_LOADED);
      CHECK(a == b);
      printf("rt_version: loaded %s %u.%u.%u.%u\n", a->path,
             PAN_WDDM_RT_VERSION_PARTS(a->ms, a->ls));
      /* 缓存之后卸载也不改变已读到的结果 */
      FreeLibrary(core);
   } else {
      printf("rt_version: D3D12Core.dll cannot be loaded here (gle=%lu), the "
             "loaded-runtime cache check is skipped\n",
             (unsigned long)GetLastError());
   }

   a = pan_wddm_rt_version_get(PAN_WDDM_RT_VERSION_SYSTEM);
   b = pan_wddm_rt_version_get(PAN_WDDM_RT_VERSION_SYSTEM);
   CHECK(a == b);
   if (a->found)
      printf("rt_version: system %s %u.%u.%u.%u\n", a->path,
             PAN_WDDM_RT_VERSION_PARTS(a->ms, a->ls));

   a = pan_wddm_rt_version_get(PAN_WDDM_RT_VERSION_SYSTEM_OTHER);
   CHECK(a->found || a->failed_step != NULL);
   if (a->found)
      printf("rt_version: other bitness %s %u.%u.%u.%u\n", a->path,
             PAN_WDDM_RT_VERSION_PARTS(a->ms, a->ls));
   else
      printf("rt_version: other bitness not read (%s failed, error=%lu)\n",
             a->failed_step, a->error);
}

int
main(void)
{
   struct pan_kmod_dev *dev;

   test_rt_version_cache();

   /* 系统运行时取开发板的版本，不读本机文件 */
   pan_wddm_rt_version_set_for_test(PAN_WDDM_RT_VERSION_SYSTEM, &board_runtime);
   fake_reset();
   dev = pan_wddm_kmod_dev_create_with_xport(&xp, NULL, 0, 0, 0, 0,
                                             &test_allocator);
   CHECK(dev != NULL);
   if (!dev) {
      printf("pan_wddm_kmod_share_export_test: no device\n");
      return 1;
   }

   res_priv_fill();
   test_alloc_nt(dev);
   test_alloc_shared_alloc_priv(dev);
   test_alloc_shared_reject(dev);
   test_alloc_shared_rt_priv(dev);
   test_share_nt(dev);
   test_keyed_mutex(dev);

   pan_kmod_dev_destroy(dev);

   if (fails) {
      printf("pan_wddm_kmod_share_export_test: %d check(s) failed\n", fails);
      return 1;
   }

   printf("pan_wddm_kmod_share_export_test: all checks passed\n");
   return 0;
}
